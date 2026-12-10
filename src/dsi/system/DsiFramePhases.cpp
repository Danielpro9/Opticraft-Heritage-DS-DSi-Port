#include "dsi/system/DsiFramePhases.h"

#include <cstdint>
#include <malloc.h>
#include <nds.h>

#include "platform/Log.h"
#include "client/Minecraft.h"
#include "net/minecraft/src/EntityLiving.h"

unsigned g_dsiLightMarksSkipped = 0;
unsigned g_dsiLightMarks = 0;

// Other files' counters this line reports (and clears).
extern unsigned g_slabReuses, g_slabRefills;  // DsiGreedyMesh.cpp
extern unsigned g_dsiOpacityKept;             // WorldRendererDsi.cpp
extern unsigned g_dsiFluidOnlyBuilds;         // WorldRendererDsi.cpp
extern unsigned g_dsiDepthMemoHits;           // RenderGlobalDsi.cpp
extern unsigned g_dsiBuildsSkipped;          // WorldRendererDsi.cpp

// -----------------------------------------------------------------------------
// Simulated slow CPU (DSI_SLOW_CPU_SIM=N, N = percent of the CPU to keep, e.g.
// 25 for a 16.78 MHz ARM9): a timer interrupt every millisecond spins for the
// rest of that millisecond, so the game keeps N% of the CPU while the 3D engine,
// DMA, memory and the ARM7 run at their real speed -- the "same console with a
// slower ARM9" case. Approximate: the interrupt costs a little cache, and the
// vblank interrupt can wait up to the spin's length.
// -----------------------------------------------------------------------------
#if defined(DSI_SLOW_CPU_SIM) && DSI_SLOW_CPU_SIM > 0 && DSI_SLOW_CPU_SIM < 100
namespace
{
constexpr int kSlowTimer = 0; // 2 is libnds' system counter, 3 the sample profiler
constexpr std::uint32_t kPeriodTicks = BUS_CLOCK / 1000; // 1 ms at divider 1
constexpr std::uint32_t kSpinTicks = kPeriodTicks * (100 - DSI_SLOW_CPU_SIM) / 100;
void dsiSlowCpuIrq()
{
	const std::uint16_t start = static_cast<std::uint16_t>(0x10000u - kPeriodTicks);
	for (;;)
	{
		const std::uint16_t now = TIMER_DATA(kSlowTimer);
		// The counter restarts from the reload value every period: elapsed since
		// this period began (a wrap past the end means the period is over).
		const std::uint32_t elapsed = static_cast<std::uint16_t>(now - start);
		if (elapsed >= kSpinTicks || now < start)
			break;
	}
}
bool g_slowStarted = false;
void dsiSlowCpuStartOnce()
{
	if (g_slowStarted)
		return;
	g_slowStarted = true;
	timerStart(kSlowTimer, ClockDivider_1, static_cast<u16>(0x10000u - kPeriodTicks), dsiSlowCpuIrq);
	MC_LOG_INFO("dsi.perf", "slow CPU simulation: %d%% of the ARM9 kept (1 ms period)\n", DSI_SLOW_CPU_SIM);
}
}
#define DSI_SLOW_CPU_START() dsiSlowCpuStartOnce()
#else
#define DSI_SLOW_CPU_START() ((void)0)
#endif

#if DSI_FRAME_PHASES
namespace
{
int g_current = kDsiPhOther;
std::uint64_t g_since = 0;      // system counter when the current phase was entered
std::uint64_t g_frameStart = 0;
std::uint64_t g_acc[kDsiPhCount];
// The frame being measured, then added to the still or the turning totals:
// a frame whose camera turned (yaw or pitch moved since the last frame) is
// "turning" -- testers see the frame rate drop while the camera moves.
std::uint64_t g_frame[kDsiPhCount];
std::uint64_t g_accTurn[kDsiPhCount];
std::uint64_t g_worstFrame = 0;
int g_frames = 0, g_turnFrames = 0;
float g_lastYaw = 0.0f, g_lastPitch = 0.0f;

inline std::uint64_t now() { return systemCounterGetTicks(); }

inline void charge(std::uint64_t t)
{
	g_frame[g_current] += t - g_since;
	g_since = t;
}

const char *const kNames[kDsiPhCount] = {"other", "tick", "world", "ents", "render", "sky", "mesh", "terrain0",
	"entities", "particles", "terrain1", "weather", "clouds", "hand", "hud", "bottom", "swap", "world3d", "visibility", "screen", "pick", "framegen", "frustum", "window", "camera", "select"};

inline unsigned toUs(std::uint64_t ticks, int frames)
{
	// BUS_CLOCK / 64 ticks a second.
	return static_cast<unsigned>(ticks * 64u * 1000000u / BUS_CLOCK / static_cast<unsigned>(frames));
}
}

void dsiPhaseEnter(int phase, int &saved)
{
	charge(now());
	saved = g_current;
	g_current = phase;
}

void dsiPhaseLeave(int saved)
{
	charge(now());
	g_current = saved;
}

void dsiGxDmaReportFrame(); // RenderAPI_DSI.cpp

void dsiPhaseFrameEnd()
{
	dsiGxDmaReportFrame();
	DSI_SLOW_CPU_START();
	const std::uint64_t t = now();
	charge(t);
	if (g_frameStart != 0 && t - g_frameStart > g_worstFrame)
		g_worstFrame = t - g_frameStart;
	g_frameStart = t;
	bool turning = false;
	if (Minecraft *mc = Minecraft::getMinecraft())
		if (EntityLiving *v = mc->renderViewEntity)
		{
			turning = v->rotationYaw != g_lastYaw || v->rotationPitch != g_lastPitch;
			g_lastYaw = v->rotationYaw;
			g_lastPitch = v->rotationPitch;
		}
	std::uint64_t *into = turning ? g_accTurn : g_acc;
	for (int p = 0; p < kDsiPhCount; ++p)
	{
		into[p] += g_frame[p];
		g_frame[p] = 0;
	}
	if (turning)
		++g_turnFrames;
	if (++g_frames < 600)
		return;

	// Still frames and turning frames, each its own average.
	for (int pass = 0; pass < 2; ++pass)
	{
		const std::uint64_t *acc = pass == 0 ? g_acc : g_accTurn;
		const int frames = pass == 0 ? g_frames - g_turnFrames : g_turnFrames;
		if (frames <= 0)
			continue;
		char line[384];
		int n = 0;
		std::uint64_t total = 0;
		for (int p = 0; p < kDsiPhCount; ++p)
		{
			total += acc[p];
			const unsigned us = toUs(acc[p], frames);
			if (us != 0 && n < static_cast<int>(sizeof(line)) - 24)
				n += snprintf(line + n, sizeof(line) - n, " %s=%u", kNames[p], us);
		}
		if (pass == 0)
			MC_LOG_INFO("dsi.perf", "phases us/frame (still, %d frames):%s | total=%u worst=%u\n", frames, line,
				toUs(total, frames), toUs(g_worstFrame, 1));
		else
			MC_LOG_INFO("dsi.perf", "phases us/frame (camera turning, %d frames):%s | total=%u\n", frames, line,
				toUs(total, frames));
	}

	struct mallinfo mi = mallinfo();
	MC_LOG_INFO("dsi.perf", "mesh: rebuilds skipped (inputs unchanged)=%u, slab kept=%u refilled=%u, vis kept=%u, transl-only=%u, depth memo=%u/%d frames, "
		"light marks=%u (+%u unchanged, skipped) | heap inUse=%uKB free=%uKB arena=%uKB\n",
		g_dsiBuildsSkipped, g_slabReuses, g_slabRefills, g_dsiOpacityKept, g_dsiFluidOnlyBuilds, g_dsiDepthMemoHits, g_frames,
		g_dsiLightMarks, g_dsiLightMarksSkipped, static_cast<unsigned>(mi.uordblks / 1024),
		static_cast<unsigned>(mi.fordblks / 1024), static_cast<unsigned>(mi.arena / 1024));
	g_dsiBuildsSkipped = g_slabReuses = g_slabRefills = g_dsiOpacityKept = g_dsiDepthMemoHits = 0;
	g_dsiLightMarks = g_dsiLightMarksSkipped = 0;

	for (int p = 0; p < kDsiPhCount; ++p)
		g_acc[p] = g_accTurn[p] = 0;
	g_worstFrame = 0;
	g_frames = g_turnFrames = 0;
}
#endif
