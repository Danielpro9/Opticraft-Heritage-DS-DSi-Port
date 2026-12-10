#pragma once

#include <cstdint>
#include <chrono>

#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
#include "pc/lwjgl/Mouse.h"
#include "pc/lwjgl/Display.h"
#endif
#if defined(DSI_PLATFORM)
// system_counter.h is BlocksDS's hardware-timer-backed tick counter; see
// getMonotonicMicros() below for why that matters over std::chrono on a
// toolchain this new.
#include <nds/system_counter.h>
#include "dsi/DsiMulHi.h"
// libnds' ready-made ITCM/DTCM placement attributes (ndstypes.h). The
// ARM946E-S does have small I/D caches, but ITCM/DTCM are a separate,
// smaller (32KB/16KB total, shared with the stack and whatever the runtime
// already claims) memory wired directly into the core: a fetch from there
// never competes for cache lines with anything else and never misses, unlike
// main RAM. Only worth it for something both tiny and called constantly;
// see PLATFORM_FAST_CODE/PLATFORM_FAST_RODATA's own call sites for what
// qualified. A size that doesn't fit is a build-time linker error on this
// toolchain, not a runtime corruption, so this is self-checking.
#include <nds/ndstypes.h>
#define PLATFORM_FAST_CODE   ITCM_CODE
#define PLATFORM_FAST_RODATA DTCM_BSS
#elif !defined(PS2_PLATFORM) && !defined(WII_PLATFORM)
#include <SDL.h>
#endif

#ifndef PLATFORM_FAST_CODE
#define PLATFORM_FAST_CODE
#endif
#ifndef PLATFORM_FAST_RODATA
#define PLATFORM_FAST_RODATA
#endif
// The plain DS (NTR) build is Thumb and -Os for its 4 MB, and its ITCM holds
// only ~4.7 KB (soft-float helpers, IRQ code) of 32 KB. The few loops that
// set how fast a chunk section meshes or a chunk generates go there in ARM
// state: no instruction cache misses, and ARM does the 64-bit products and
// the shifts/masks of the packing inline (Thumb-1 calls a helper per 64-bit
// multiply). The DSi builds these files in ARM already and its ITCM is full:
// nothing changes there.
// PLATFORM_NTR_HOT_CODE: ARM in ITCM (~22 KB of the ~27 KB free go to the
// mesher; a function that does not fit is a link error, not a fault).
// PLATFORM_NTR_ARM_CODE: ARM in main RAM, for the next tier.
// Mesh lab, NTR objects, six sections, same GX output (hash 3276358696):
// 9.35M -> 7.96M instructions, ~12.0M -> ~10.1M cycles with the cache model.
#if defined(DSI_PLATFORM) && defined(DSI_NTR_BUILD)
#define PLATFORM_NTR_HOT_CODE                                                               \
	__attribute__((target("arm"),                                                          \
		__section__(".itcm.text.ntrhot." __FILE__ "." LIBNDS_STRINGIFY(__LINE__)), __long_call__))
#define PLATFORM_NTR_ARM_CODE __attribute__((target("arm")))
#else
#define PLATFORM_NTR_HOT_CODE
#define PLATFORM_NTR_ARM_CODE
#endif
// ARM state on both DS and DSi builds (main RAM), for small leaf routines
// whose Thumb-1 code is long: 64-bit shifts, flag-heavy integer work.
#if defined(DSI_PLATFORM)
#define PLATFORM_DSI_ARM_CODE __attribute__((target("arm"), noinline))
#else
#define PLATFORM_DSI_ARM_CODE
#endif

#ifdef WII_PLATFORM
#include <ogc/lwp_watchdog.h>
#include <unistd.h>
#endif

#ifdef PS2_PLATFORM
#include "ps2/system/Ps2Clock.h"
#endif

// Small platform layer for code that is shared by PC and the console ports.
// Keep direct SDL calls inside this file or inside src/pc only.
namespace PlatformCompat
{
inline uint32_t getTicks()
{
#if defined(WII_PLATFORM)
    // libogc's timebase rather than std::chrono. On this toolchain the chrono
    // clocks go through newlib's gettimeofday, which is only as good as whatever
    // backend is wired up; gettime() reads the Broadway's timebase register
    // directly and is what every other libogc timing path uses.
    return static_cast<uint32_t>(ticks_to_millisecs(gettime()));
#elif defined(PS2_PLATFORM)
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
#elif defined(DSI_PLATFORM)
    // See getMonotonicMicros() below for why this reads the hardware tick
    // counter rather than std::chrono on this toolchain.
    return systemCounterTicksToMsec(static_cast<u32>(systemCounterGetTicks()));
#else
    return SDL_GetTicks();
#endif
}

// Monotonic microseconds, for measuring how long something took.
//
// Separate from getTicks() because a millisecond is too coarse to spend a
// per-frame budget against: PLATFORM_CHUNK_BUILD_BUDGET_MS is single digits, so
// a millisecond clock quantises every measurement to 0 or 1 and the budget
// either never fires or fires after one section.
//
// Separate from System::nanoTime() because that goes through
// std::chrono::high_resolution_clock, which on these toolchains is only as good
// as whatever newlib has wired to gettimeofday -- and on the PS2 it can sit at a
// constant forever (see the boot-time USABLE/DEAD probe). A budget that reads a
// dead clock silently becomes no budget at all, so the console paths read the
// hardware timer they know is alive.
//
// The PS2 branch was missing until now: the comment above claimed both consoles
// read hardware, but only the Wii did, and this fell through to std::chrono ->
// newlib -- a five-call-deep chain (see Ps2Clock.h) charged twice per renderer
// update by RenderGlobal's MeshBudget, which is measuring milliseconds.
inline uint64_t getMonotonicMicros()
{
#if defined(WII_PLATFORM)
    return static_cast<uint64_t>(ticks_to_microsecs(gettime()));
#elif defined(PS2_PLATFORM)
    return static_cast<uint64_t>(ps2_ee_micros());
#elif defined(DSI_PLATFORM)
    // systemCounterTicksToUsec() only takes a u32, which would wrap this
    // every ~2 hours of uptime; doing the same conversion
    // (nds/system_counter.h's own formula) on the full 64-bit tick count
    // instead avoids that for a value this function promises is monotonic
    // for as long as the game runs.
    //
    // ticks * 1000000 / (BUS_CLOCK / 64) as ticks + ticks * 0.9096...: the
    // 64-bit division was a libgcc __aeabi_uldivmod call (~170 instructions
    // in an ARM-emulated profile, ~10% of a section build, whose budget checks
    // read this clock a dozen times a step). The fraction is in 0.32 fixed
    // point, split over the tick count's two halves so nothing overflows:
    // within 2 us of the division over the first hours, 1e-11 relative after,
    // and still monotonic.
    static_assert(BUS_CLOCK / 64 == 523655, "tick rate the factor below is for");
    constexpr uint64_t kFractionQ32 = 3906935285ULL; // (1000000 / 523655 - 1) * 2^32
    const uint64_t ticks = systemCounterGetTicks();
#if defined(__thumb__)
    // Thumb-1 has no widening multiply, so each 64-bit product below was a
    // __muldi3 call (two per read, ~90 instructions, on a clock read by every
    // profile scope and budget check; ~10% of a mob tick in an ARM-emulated
    // run). The high word is zero for the first ~2.3 hours of uptime, and the
    // 32x32 high product comes from dsiMath::mulHiU32; the result is
    // bit-identical to the 64-bit form. ARM-mode files (the hot mesh/gen code)
    // keep the 64-bit form, where the compiler emits UMULL.
    const uint32_t high = static_cast<uint32_t>(ticks >> 32);
    const uint32_t low = static_cast<uint32_t>(ticks);
    uint64_t micros = ticks + dsiMath::mulHiU32(low, static_cast<uint32_t>(kFractionQ32));
    if (high != 0u)
        micros += static_cast<uint64_t>(high) * kFractionQ32;
    return micros;
#else
    const uint64_t high = ticks >> 32;
    const uint64_t low = ticks & 0xffffffffULL;
    return ticks + high * kFractionQ32 + ((low * kFractionQ32) >> 32);
#endif
#else
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
#endif
}

inline void delay(uint32_t ms)
{
#if defined(WII_PLATFORM)
    // Real sleep: unlike the PS2 path this one yields to libogc's scheduler, so
    // the audio and USB threads keep running while the main loop waits.
    if (ms) usleep(ms * 1000u);
#elif defined(PS2_PLATFORM)
    // The PS2 main loop is already synced by the GS flip. Do not busy-wait here.
    (void)ms;
#elif defined(DSI_PLATFORM)
    // No frame-pacing design exists yet for DSi (see the not-yet-written
    // Display/main bootstrap) to say whether the main loop is already
    // synced by something else the way PS2's is; a busy/blocking wait here
    // would just be guessed at, so this stays a no-op until that exists.
    (void)ms;
#else
    SDL_Delay(ms);
#endif
}

inline void setSmoothInputThreadPriority(bool enabled)
{
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
    // C6's Smooth Input is a JVM main-thread priority tweak. The console ports
    // have different scheduler/audio/input constraints, so changing their main
    // thread priority here would be a new platform policy rather than a faithful
    // translation of the desktop optimization.
    (void)enabled;
#else
    // Java C6 uses priority 10 normally and priority 5 with Smooth Input. SDL's
    // closest portable mapping is HIGH -> NORMAL. Cache the setting so the OS
    // priority API is touched only when the option changes, not every frame.
    static int appliedState = -1;
    const int requestedState = enabled ? 1 : 0;
    if (appliedState == requestedState)
        return;

    SDL_SetThreadPriority(enabled ? SDL_THREAD_PRIORITY_NORMAL : SDL_THREAD_PRIORITY_HIGH);
    appliedState = requestedState;
#endif
}

inline void getMouseState(int *x, int *y)
{
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
    // LWJGL Mouse::getY() is bottom-left origin. SDL_GetMouseState() is
    // top-left origin, and shared GUI code expects that here. DSi's touch
    // screen (InputBackend_DSI.cpp's dsiUpdateMenuPointer()) already
    // pre-flips into the same bottom-left convention when it pushes a touch
    // position, exactly like PS2's stick-driven cursor and Wii's IR pointer
    // do, so this one shared read applies to all three.
    if (x) *x = lwjgl::Mouse::getX();
    if (y) *y = lwjgl::Display::getHeight() - lwjgl::Mouse::getY() - 1;
#else
    SDL_GetMouseState(x, y);
#endif
}
}
