#pragma once
#ifdef DSI_PLATFORM

#include <cstdint>

// Statistical CPU profile from real hardware: timer 3 interrupts ~1000 times a
// second and records where the ARM9 was (the return address the BIOS IRQ stub
// saved at the top of the IRQ stack), in 32-byte buckets. The ARM-emulated
// profiles count instructions only and miss memory waits -- a section build
// the emulator puts at ~6 ms measures 38-57 ms on the console -- so this is
// what says where the frame time really goes. Cost: one short IRQ per
// millisecond, ~0.1% of the CPU.
//
// dsiSampleProfilerTick(): call on a slow cadence (the memtrend line); the
// first call starts the timer, every later one logs the hottest buckets of the
// window since the previous call and starts a new one. Addresses resolve
// offline against dist/dsi/OptiCraftDsi.sym.gz.
#ifndef DSI_SAMPLE_PROFILER
// Off by default (48 KB of buffers on the DSi): -DDSI_SAMPLE_PROFILER=1 for a
// profiling build.
#define DSI_SAMPLE_PROFILER 0
#endif

// The "sp"/"sc" lines themselves: off -- the per-millisecond bucket inserts
// and the report's sort for lines no log reading uses any more (the timer
// stays on for the hang watchdog). 1 brings them back.
// Back on for the 16.78 MHz work: the per-frame CPU outside the mesher needs
// the console's own numbers (the emulated lab cannot run a whole frame).
#ifndef DSI_SAMPLE_PROFILE_LOG
#define DSI_SAMPLE_PROFILE_LOG 1
#endif

#if DSI_SAMPLE_PROFILER
void dsiSampleProfilerTick();
// Hang watchdog (see DsiSampleProfiler.cpp): the frame loop bumps the counter,
// the profiler's IRQ notices when it stops.
extern "C" volatile std::uint32_t g_dsiProgress;
void dsiHangReportIfAny();
inline void dsiHangKick() { g_dsiProgress = g_dsiProgress + 1u; }
// Stops the 1 kHz timer IRQ for good (game exit): it must not fire into a
// loader that has replaced this program in memory.
void dsiSampleProfilerStop();
#else
inline void dsiSampleProfilerStop() {}
inline void dsiSampleProfilerTick() {}
inline void dsiHangReportIfAny() {}
inline void dsiHangKick() {}
#endif

#endif // DSI_PLATFORM
