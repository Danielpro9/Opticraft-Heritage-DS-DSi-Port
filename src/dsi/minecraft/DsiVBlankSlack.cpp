// Vblank-slack mesh building for DSi.
//
// Every frame ends in Display_dsi.cpp's swapBuffers() with glFlush(0) +
// swiWaitForVBlank(): the 3D engine only swaps on a vblank, so whatever is
// left of the current ~16.7ms display period once the CPU has finished its
// frame is spent idling in that wait. At this port's frame times that is,
// on average, half a display period (~8ms) of every frame -- comparable to
// or larger than the whole per-frame mesh budget the renderer gets inside
// the frame (PLATFORM_CHUNK_BUILD_BUDGET_MS, 3ms).
//
// This spends that idle time on the one job that only needs the CPU and is
// always behind: RenderGlobal's chunk-mesh scheduler (section builds,
// repacks, the urgent lane for blocks the player just broke or placed). It
// runs after glFlush(), when the frame's geometry is already queued, and
// touches neither the GX FIFO nor DMA -- it only builds meshes in RAM -- so
// it cannot delay the swap. The only way it can cost a frame is by still
// running when the vblank arrives (swiWaitForVBlank() then waits for the
// NEXT one), which is what DSI_VBLANK_SLACK_MIN_US/GUARD_US bound:
// RenderGlobal::dsiUpdateRenderersWithin() caps the whole call (urgent lane
// included) at the slack minus the guard, and a single scheduler step is
// itself bounded by PLATFORM_CHUNK_BUILD_STEP_US. The 60-frame
// "vblankslack" dsi.perf line counts any overrun, so a real-hardware log
// says directly whether the guard is wide enough.
//
// dsiPaceFrameBeforeFlush() below adds 30 FPS pacing on the same hook.
//
// Only armed for the main game loop's own swap (Minecraft.cpp), never for
// loading screens/startup presentation, which also call Display::update()
// but run while RenderGlobal may be mid world change.
#ifdef DSI_PLATFORM

#include <nds.h>

#include "client/Minecraft.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/ChunkProvider.h"
#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/World.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"
#include "dsi/DsiEarlyInit.h"

extern const char *g_dsiMeshStepPhase; // WorldRendererDsi.cpp

namespace
{
// Decaying maximum of how far past its deadline a mesh call ran.
unsigned g_dsiMeshTailUs = 1000;
unsigned g_dsiMeshTailMaxUs = 0; // for the perf line
}

namespace
{
bool g_dsiSlackArmed = false;

long long g_dsiSlackUsedUs = 0;
int g_dsiSlackWorkCalls = 0;
int g_dsiSlackOverruns = 0;
int g_dsiSlackFrames = 0;
int g_dsiPacedFrames = 0;
int g_dsiFrames60 = 0;
int g_dsiPaceRaises = 0;
int g_dsiPaceDrops = 0;
bool g_dsiPace60 = false;
bool g_dsiUnlock60 = false;
unsigned g_dsiPaceHistory = 0; // bit per frame, newest in bit 0: 1 = bad
int g_dsiPaceCalmFrames = 0;
// Frames whose slack ran past the vblank and that went straight on instead of
// waiting for the next one; game ticks run ahead in the slack.
int g_dsiNoWaitFrames = 0;
// This frame's tick time (dsiNoteFrameTickUs()) and a decaying maximum of the
// frame's work without it -- render and the rest -- to the flush.
long g_dsiFrameTickUs = 0;
long g_dsiRenderWorkEstUs = 12000;
// Frames by CPU work time (to the flush): <8 ms, <12, <16.7 (one period), <33, more.
int g_dsiWorkBuckets[5] = {};

// When the last swiWaitForVBlank() returned, i.e. (to within interrupt
// latency) when the vblank the previous frame was presented on started.
std::uint64_t g_dsiLastVBlankUs = 0;
// When the CPU started the current frame: that return, or -- when the slack
// ran past the vblank and the frame went straight on -- the end of the slack.
std::uint64_t g_dsiFrameStartUs = 0;
// 263 lines x 63.56us: one display period at 59.83Hz.
constexpr long kDsiVBlankPeriodUs = 16716;

// Microseconds until the next vblank starts (scanline 192). The DS scans 263
// lines per frame, 192 visible; one line is 355 dots x 6 cycles at
// 33.513982MHz = 63.56us. Already inside vblank (line >= 192) means the swap
// glFlush() just requested lands on the NEXT vblank, a whole period away.
long dsiMicrosUntilVBlank()
{
	const int line = REG_VCOUNT;
	const int linesLeft = line < 192 ? 192 - line : 263 - line + 192;
	return (long)linesLeft * 6356L / 100L;
}

// Microseconds since the most recent vblank started (from REG_VCOUNT alone).
long dsiMicrosSinceVBlankStart()
{
	const int line = REG_VCOUNT;
	return (long)((line + 263 - 192) % 263) * 6356L / 100L;
}

void dsiReportVBlankSlackIfDue()
{
	if (++g_dsiSlackFrames < 300)
		return;
	MC_LOG_INFO("dsi.perf", "vblankslack used=%ldus/frame workCalls=%d frames=%d overruns=%d nowait=%d paced30=%d fps60frames=%d raises=%d drops=%d work<8ms=%d <12=%d <16.7=%d <33=%d more=%d tail=%u/%uus renderEst=%ldus\n",
		(long)(g_dsiSlackUsedUs / g_dsiSlackFrames), g_dsiSlackWorkCalls, g_dsiSlackFrames, g_dsiSlackOverruns,
		g_dsiNoWaitFrames,
		g_dsiPacedFrames, g_dsiFrames60, g_dsiPaceRaises, g_dsiPaceDrops,
		g_dsiWorkBuckets[0], g_dsiWorkBuckets[1], g_dsiWorkBuckets[2], g_dsiWorkBuckets[3], g_dsiWorkBuckets[4],
		g_dsiMeshTailUs, g_dsiMeshTailMaxUs, g_dsiRenderWorkEstUs);
	g_dsiNoWaitFrames = 0;
	g_dsiMeshTailMaxUs = 0;
	{
		unsigned ioN = 0, commitN = 0, ioMax = 0, commitMax = 0;
		unsigned long long ioUs = 0, commitUs = 0;
		McLog::takeIoStats(ioN, ioUs, ioMax);
		McLog::takeCommitStats(commitN, commitUs, commitMax);
		// What writing this very log costs: if these are large, hitches in the
		// frame lines of the same window are the log, not the game.
		if (ioN != 0 || commitN != 0)
			MC_LOG_INFO("dsi.perf", "log io: %u forced writes (max %uus), %u commits (%lluus, max %uus)\n",
				ioN, ioMax, commitN, commitUs, commitMax);
	}
	for (int &bucket : g_dsiWorkBuckets)
		bucket = 0;
	g_dsiFrames60 = 0;
	g_dsiPaceRaises = 0;
	g_dsiPaceDrops = 0;
	g_dsiSlackUsedUs = 0;
	g_dsiSlackWorkCalls = 0;
	g_dsiSlackOverruns = 0;
	g_dsiSlackFrames = 0;
	g_dsiPacedFrames = 0;
}
}

// Time the CPU spends blocked in swiWaitForVBlank() (frame pacing and the
// swap): the only real idle time of a frame. F3's CPU share is the rest.
namespace
{
std::uint64_t g_dsiIdleWaitUs = 0;
void dsiIdleWaitForVBlank()
{
	const std::uint64_t t0 = PlatformCompat::getMonotonicMicros();
	swiWaitForVBlank();
	g_dsiIdleWaitUs += PlatformCompat::getMonotonicMicros() - t0;
}
}

std::uint64_t dsiIdleWaitTotalUs() { return g_dsiIdleWaitUs; }

void dsiArmVBlankSlackWork(bool armed)
{
	g_dsiSlackArmed = armed;
}

// The scheduler's state for the older entry points; see dsi/DsiEarlyInit.h.
namespace
{
std::uint64_t g_dsiSlackSeenUs = 0;        // last call of the scheduler
std::uint64_t g_dsiGenWaitingSinceUs = 0;  // generation pending and not run since (0 = not waiting)
std::uint64_t g_dsiMeshWaitingSinceUs = 0; // same for mesh builds
std::uint64_t g_dsiLightWaitingSinceUs = 0; // same for the lighting queue

void noteWaiting(std::uint64_t &since, bool ran, bool pending)
{
	if (ran || !pending)
		since = 0;
	else if (since == 0)
		since = PlatformCompat::getMonotonicMicros();
}

void noteTail(unsigned &tail, unsigned overUs)
{
	if (overUs > 12000u)
		overUs = 12000u; // an SD write inside the call says nothing about the job
	if (overUs > g_dsiMeshTailMaxUs)
		g_dsiMeshTailMaxUs = overUs;
	const unsigned decayed = tail - (tail >> 5);
	tail = overUs + 300u > decayed ? overUs + 300u : decayed;
	if (tail < 300u)
		tail = 300u;
}

bool waitedTooLong(std::uint64_t since)
{
	return since != 0 && PlatformCompat::getMonotonicMicros() - since >= (std::uint64_t)DSI_SLACK_STARVE_US;
}
}

bool dsiSlackSchedulerServing()
{
#if DSI_VBLANK_SLACK_MESH_BUILD
	return g_dsiSlackSeenUs != 0 && PlatformCompat::getMonotonicMicros() - g_dsiSlackSeenUs < 100000ULL;
#else
	return false;
#endif
}

void dsiSlackNoteGeneration(bool ran, bool pending) { noteWaiting(g_dsiGenWaitingSinceUs, ran, pending); }
void dsiSlackNoteMesh(bool ran, bool pending) { noteWaiting(g_dsiMeshWaitingSinceUs, ran, pending); }
bool dsiSlackGenerationStarved() { return waitedTooLong(g_dsiGenWaitingSinceUs); }
bool dsiSlackMeshStarved() { return waitedTooLong(g_dsiMeshWaitingSinceUs); }
void dsiSlackNoteLighting(bool ran, bool pending) { noteWaiting(g_dsiLightWaitingSinceUs, ran, pending); }
bool dsiSlackLightingStarved() { return waitedTooLong(g_dsiLightWaitingSinceUs); }

void dsiNoteFrameTickUs(long tickUs)
{
	g_dsiFrameTickUs = tickUs;
}

long dsiMicrosUntilVBlankNow()
{
	return dsiMicrosUntilVBlank();
}

// Time updateRenderers() spent choosing what to build (RenderGlobal.cpp).
std::uint32_t g_dsiMeshSelectUs = 0;

void dsiRunVBlankSlackWork()
{
#if DSI_VBLANK_SLACK_MESH_BUILD
	if (!g_dsiSlackArmed)
		return;

	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->theWorld == nullptr || mc->renderGlobal == nullptr || mc->renderViewEntity == nullptr)
		return;

	// Everything that only needs the CPU -- terrain generation and mesh
	// building -- runs here, between the frame being queued and the vblank it
	// is shown on, with that vblank as a hard deadline: generation only starts
	// a step it expects to finish in time, and a mesh step stops at the
	// deadline (g_dsiMeshStepDeadlineUs). The frame itself carries none of it,
	// so its length is what the game and the renderer need and nothing else.
	// The debug log's waiting lines, one sector at a time (McLog::pumpFile()):
	// written from here, not from whichever line filled a buffer mid-frame.
	if (McLog::pumpWaiting())
	{
		const long logSlack = dsiMicrosUntilVBlank() - DSI_VBLANK_SLACK_GUARD_US;
		McLog::pumpFile(logSlack);
	}
	const uint64_t startUs = PlatformCompat::getMonotonicMicros();
	g_dsiSlackSeenUs = startUs;
	const long slackAtStart = dsiMicrosUntilVBlank();

	if (mc->theWorld == nullptr || mc->renderGlobal == nullptr || mc->renderViewEntity == nullptr)
		return;
	// The mobs' part of the next game tick, when that tick runs at the start of
	// the next frame (Minecraft::dsiTickMobsAhead()). The game tick itself
	// stays where the timer puts it: taken ahead whole it left the render
	// interpolating back from a partial tick below zero, and the player's
	// motion, view bob and landings shook (log 97f835a0). Not chunk work: it
	// is taken off the next frame's tick, where it pushed one frame in three
	// past the period.
	if (slackAtStart > DSI_VBLANK_SLACK_GUARD_US + 1500L)
		mc->dsiTickMobsAhead(slackAtStart,
			startUs + (std::uint64_t)(slackAtStart - DSI_VBLANK_SLACK_GUARD_US - 1000L));
	// Generation, meshes and lighting stop at the vblank: they get the slack
	// and nothing more (user rule: the chunk work is made cheaper, never given
	// more time).
	// With 60 FPS unlocked a slack that runs past the vblank costs a whole
	// frame (log a2445e3b: 36 frames in 300): it ends 2 ms earlier there.
	const long slackUsable = slackAtStart; // the 60 FPS 2 ms margin slowed chunk loading (user report)
	const uint64_t slackEndUs = startUs + (uint64_t)(slackUsable > 0 ? slackUsable : 0);

	// The lighting queue, before generation and meshes: its result is what
	// the meshes are built from, and the frame no longer waits on it.
	{
		World *world = mc->theWorld;
		const bool lightPending = world->getPendingLightingUpdateCount() > 0;
		bool lightRan = false;
		const long lightLeftUs = (long)(slackEndUs - PlatformCompat::getMonotonicMicros()) - DSI_VBLANK_SLACK_GUARD_US;
		if (lightPending && lightLeftUs >= DSI_VBLANK_SLACK_MIN_US)
		{
			world->dsiUpdatingLightingWithin(lightLeftUs);
			lightRan = true;
		}
		dsiSlackNoteLighting(lightRan, world->getPendingLightingUpdateCount() > 0);
	}

	const long budgetUs = (long)(slackEndUs - PlatformCompat::getMonotonicMicros()) - DSI_VBLANK_SLACK_GUARD_US;
	ChunkProvider *provider = dynamic_cast<ChunkProvider *>(mc->theWorld->getIChunkProvider());
	if (budgetUs < DSI_VBLANK_SLACK_MIN_US)
	{
		// No room before this vblank: say what is waiting, so the frame's own
		// budgets take over if that goes on (see dsiSlack*Starved()).
		if (provider != nullptr)
		{
			bool genPending = false;
			provider->dsiServiceSlackGeneration(0, 0, genPending);
			dsiSlackNoteGeneration(false, genPending);
		}
		dsiSlackNoteMesh(false, mc->renderGlobal->dsiHasRendererUpdatesQueued());
		return;
	}

	const uint64_t deadlineUs = PlatformCompat::getMonotonicMicros() + (uint64_t)budgetUs;
	auto leftUs = [&]() -> long
	{
		const uint64_t nowUs = PlatformCompat::getMonotonicMicros();
		return nowUs >= deadlineUs ? 0L : (long)(deadlineUs - nowUs);
	};
	bool genRan = false, genPending = false, meshRan = false, meshIdle = false;
	long meshUs = 0; // time the mesh calls of this pass took
	// Generation steps are few and large (a terrain or cave step is 6-8 ms),
	// mesh steps many and small. Generation goes first on every other pass at
	// least -- with the whole slack to fit a step into, but starting no
	// further step once it has used DSI_SLACK_GENERATION_SHARE_PCT of it while
	// meshes are waiting -- then the meshes, then generation again with
	// whatever is left.
	static int s_passesSinceGeneration = 1;
	const bool meshWaiting = mc->renderGlobal->dsiHasRendererUpdatesQueued();
	// A block the player placed or broke: its section gets the whole slack
	// until it is published. Generation's share used to halve it, and a
	// smooth-lit section is ~75 ms of work: placed blocks showed up 0.4-2.8 s
	// late (log 2d4032ef).
	const bool urgentWaiting = meshWaiting && mc->renderGlobal->dsiHasUrgentRendererUpdate();
#if defined(DSI_NTR_BUILD)
	// Plain DS (user request): the meshes first. While sections wait,
	// generation goes first one pass in three with 30% of the slack; the
	// meshes get the rest, and generation what they leave over.
	constexpr int kGenEveryPasses = 2;
	constexpr long kGenSharePct = 30;
#else
	constexpr int kGenEveryPasses = 1;
	// 60 FPS: 30% instead of 40% while sections wait (user request: ~0.5 ms
	// of the ~4.5 ms slack from generation to the meshes; generation got
	// ~17% cheaper with the structure source window, so it keeps its pace).
	const long kGenSharePct = dsiGetFrameUnlock60() ? 30L : (long)DSI_SLACK_GENERATION_SHARE_PCT;
#endif
	if (provider != nullptr && !urgentWaiting && (!meshWaiting || s_passesSinceGeneration >= kGenEveryPasses))
	{
		const long share = meshWaiting ? budgetUs * kGenSharePct / 100 : budgetUs;
		// A decoratable chunk near the player before more terrain (see
		// dsiServiceSlackPopulate()): out of the same share, its last step
		// may run past the deadline by one feature, hence the margin.
		bool popRan = false;
		if (share - DSI_SLACK_POPULATE_MARGIN_US >= 2000L)
			popRan = provider->dsiServiceSlackPopulate(share - DSI_SLACK_POPULATE_MARGIN_US, DSI_SLACK_POPULATE_NEAR_CHUNKS);
		const long genBudget = leftUs();
		const long genShare = share - (budgetUs - genBudget);
		if (genShare > 0)
			genRan = provider->dsiServiceSlackGeneration(genBudget, genShare, genPending);
		else
			provider->dsiServiceSlackGeneration(0, 0, genPending);
		genRan = genRan || popRan;
	}
	else if (provider != nullptr)
	{
		provider->dsiServiceSlackGeneration(0, 0, genPending); // only asks what is waiting
	}
	for (int call = 0; call < DSI_VBLANK_SLACK_MAX_CALLS && !meshIdle; ++call)
	{
		// A mesh step stops at the deadline, but the start of one (a new
		// section: chunk cache, slab, tables) and the end of one (a mesh
		// handed over, a pass compiled) cannot be cut. g_dsiMeshTailUs is how
		// far past the deadline the calls have been running lately; no step
		// is started that close to the deadline (log 7fc7fac0: a third of
		// the frames missed their vblank with a fixed 2 ms guard).
		const long available = leftUs();
		const long left = available - (long)g_dsiMeshTailUs;
		if (left < DSI_VBLANK_SLACK_MIN_US)
		{
			// Kept out by the tail estimate alone: let it come down. It only
			// moved when a mesh call ran, so after a few long calls (log
			// 13b19d9b: 8-11 ms for minutes over an ocean, with ~5 ms of slack
			// a frame) no call was started here again, the estimate stayed
			// where it was, and every section was built by the frame's own
			// fallback after DSI_SLACK_STARVE_US -- 25-40 ms inside a frame.
			if (call == 0 && available >= DSI_VBLANK_SLACK_MIN_US && meshWaiting)
			{
				g_dsiMeshTailUs -= g_dsiMeshTailUs >> 3;
				if (g_dsiMeshTailUs < 300u)
					g_dsiMeshTailUs = 300u;
			}
			break;
		}
		std::uint32_t unitsBefore[DSI_MESH_PROFILE_UNITS];
		dsiMeshProfileUnits(unitsBefore);
		const std::uint32_t selectBefore = g_dsiMeshSelectUs;
		g_dsiMeshStepDeadlineUs = deadlineUs;
		const uint64_t meshCallStartUs = PlatformCompat::getMonotonicMicros();
		meshIdle = mc->renderGlobal->dsiUpdateRenderersWithin(mc->renderViewEntity, left);
		g_dsiMeshStepDeadlineUs = 0;
		meshRan = true;
		const uint64_t endUs = PlatformCompat::getMonotonicMicros();
		meshUs += (long)(endUs - meshCallStartUs);
		const unsigned overUs = endUs > deadlineUs ? (unsigned)(endUs - deadlineUs) : 0u;
		noteTail(g_dsiMeshTailUs, overUs);
		// Which part of a build step cannot be cut short (the first 40 of a
		// session: enough to name it, not enough to weigh on the log).
		if (overUs >= 4000u)
		{
			static int s_logged = 0;
			if (s_logged < 40)
			{
				++s_logged;
				// Where the call's time went, by part of the build step.
				std::uint32_t units[DSI_MESH_PROFILE_UNITS];
				dsiMeshProfileUnits(units);
				for (int i = 0; i < DSI_MESH_PROFILE_UNITS; ++i)
					units[i] -= unitsBefore[i];
				unsigned profiled = g_dsiMeshSelectUs - selectBefore;
				for (int i = 0; i < DSI_MESH_PROFILE_UNITS; ++i)
					profiled += units[i];
				const unsigned callUs = (unsigned)(endUs - meshCallStartUs);
				MC_LOG_INFO("dsi.perf", "mesh call ran %uus past its deadline (%ldus given): select=%u setup=%u prep=%u greedy=%u blocks=%u capture=%u repack=%u publish=%u unprofiled=%u, last in %s\n",
					overUs, left, (unsigned)(g_dsiMeshSelectUs - selectBefore), (unsigned)units[0], (unsigned)units[1], (unsigned)units[2], (unsigned)units[3],
					(unsigned)units[4], (unsigned)units[5], (unsigned)units[6], callUs > profiled ? callUs - profiled : 0u, g_dsiMeshStepPhase);
			}
		}
	}
	if (provider != nullptr && genPending && !genRan && !urgentWaiting)
	{
		const long left = leftUs();
		bool stillPending = false;
		if (provider->dsiServiceSlackGeneration(left, left, stillPending))
			genRan = true;
		genPending = stillPending;
	}
	s_passesSinceGeneration = genRan ? 0 : s_passesSinceGeneration + 1;
	dsiSlackNoteGeneration(genRan, genPending);
	// With 60 FPS unlocked the slack is ~1 ms a frame (log 298b5060: 760 us of
	// meshing a frame, ~2 sections a second): a sliver like that does not
	// count as served, so the frame's own budget builds alongside it while
	// sections wait -- the frame rate gives way while terrain loads, as at 30.
	const bool meshServed = meshRan && (!dsiGetFrameUnlock60() || meshUs >= 1500L);
	dsiSlackNoteMesh(meshServed, !meshIdle && mc->renderGlobal->dsiHasRendererUpdatesQueued());

	// A long idle stretch left over: the log's remainder and its commit.
	McLog::pumpFile(dsiMicrosUntilVBlank() - DSI_VBLANK_SLACK_GUARD_US);
	const uint64_t usedUs = PlatformCompat::getMonotonicMicros() - startUs;
	g_dsiSlackUsedUs += (long long)usedUs;
	++g_dsiSlackWorkCalls;
	if ((long long)usedUs >= (long long)slackAtStart)
		++g_dsiSlackOverruns;
#endif
}

// 30 FPS frame pacing. The swap only ever happens on a vblank, so a frame
// that is ready early -- before the vblank after the one its predecessor went
// up on -- would be presented after a single display period: a 60 FPS step
// followed by the slower ones, the uneven 60/30/20 alternation that reads as
// stutter even at a decent average. Holding such a frame until that next
// vblank has passed makes every frame stay up at least two periods: a steady
// 30 when the game keeps up, and never slower than it would have been. The
// wait itself is spent on the chunk-mesh scheduler like the post-flush one.
//
// "Has a vblank started since the last one we returned from?" is answered by
// subtracting the time since the most recent vblank start (REG_VCOUNT, exact)
// from the time since that return and rounding to whole periods, so the
// interrupt latency behind the timestamp can never be mistaken for a period.
extern "C" int dsiJavaTerrain(void);

// Java 1.2.5 worlds are always held to 30 FPS: the extra time their generation and meshing
// need per frame does not fit in a 60 FPS frame, and the option is not offered there.
// g_dsiUnlock60 stays what the player chose (it is saved), it just does not apply.
bool dsiGetFrameUnlock60()
{
#if defined(DSI_FPS_PROBE)
	return true; // test build: no frame cap (user request)
#endif
	return g_dsiUnlock60 && !dsiJavaTerrain(); // the plain DS offers it again (user request)
}

bool dsiFrameUnlock60Preference()
{
	return g_dsiUnlock60;
}

#if defined(DSI_FPS_PROBE)
// Test build (user request): what the CPU could do without the 60 Hz screen.
// The display swaps once a vblank, so no more than 60 frames a second can be
// shown; this is the frame rate the frame's CPU work alone would allow.
static long long g_dsiProbeWorkUs = 0;
static int g_dsiProbeFrames = 0;
int dsiProbePotentialFps()
{
	const int fps = g_dsiProbeWorkUs > 0 ? (int)((long long)g_dsiProbeFrames * 1000000LL / g_dsiProbeWorkUs) : 0;
	g_dsiProbeWorkUs = 0;
	g_dsiProbeFrames = 0;
	return fps;
}
#endif

extern "C" int dsiFrameLimited30(void)
{
	return dsiGetFrameUnlock60() ? 0 : 1;
}

void dsiSetFrameUnlock60(bool unlocked)
{
	g_dsiUnlock60 = unlocked;
}

void dsiPaceFrameBeforeFlush()
{
#if DSI_FRAME_PACING_30FPS
	if (!g_dsiSlackArmed || g_dsiLastVBlankUs == 0)
		return;
	{
		// How long this frame's CPU work took, from the vblank it started on to
		// here (the flush): the share that fits one display period decides
		// whether a frame can go up on the next vblank.
		const long long workUs = (long long)(PlatformCompat::getMonotonicMicros() -
			(g_dsiFrameStartUs != 0 ? g_dsiFrameStartUs : g_dsiLastVBlankUs));
#if defined(DSI_FPS_PROBE)
		g_dsiProbeWorkUs += workUs;
		++g_dsiProbeFrames;
#endif
		++g_dsiWorkBuckets[workUs < 8000 ? 0 : workUs < 12000 ? 1 : workUs < kDsiVBlankPeriodUs ? 2 : workUs < 2 * kDsiVBlankPeriodUs ? 3 : 4];
		// What a frame costs without its game tick: how much of the next
		// period a tick run ahead in this slack may take (see the slack).
		long renderUs = (long)workUs - g_dsiFrameTickUs;
		if (renderUs < 0)
			renderUs = 0;
		if (renderUs > 2 * kDsiVBlankPeriodUs)
			renderUs = 2 * kDsiVBlankPeriodUs; // a menu or a load, not a game frame
		g_dsiRenderWorkEstUs = renderUs > g_dsiRenderWorkEstUs ? renderUs
			: g_dsiRenderWorkEstUs - ((g_dsiRenderWorkEstUs - renderUs) >> 4);
		g_dsiFrameTickUs = 0;
	}
	if (dsiGetFrameUnlock60())
	{
		++g_dsiFrames60;
		return; // unlocked from the F3 menu: no hold, the swap lands on the next vblank
	}
	const long long sinceReturnUs = (long long)(PlatformCompat::getMonotonicMicros() - g_dsiLastVBlankUs);
	const long long periods = (sinceReturnUs - dsiMicrosSinceVBlankStart() + kDsiVBlankPeriodUs / 2) / kDsiVBlankPeriodUs;
#if DSI_FRAME_PACING_ADAPTIVE
	{
		const bool bad = periods > 0 || sinceReturnUs > DSI_PACE_BUDGET_US;
		g_dsiPaceHistory = (g_dsiPaceHistory << 1) | (bad ? 1u : 0u);
		if (g_dsiPace60)
		{
			if (__builtin_popcount(g_dsiPaceHistory & 0xFFFFu) >= DSI_PACE_DROP_BAD_FRAMES)
			{
				g_dsiPace60 = false;
				g_dsiPaceCalmFrames = 0;
				++g_dsiPaceDrops;
			}
		}
		else
		{
			g_dsiPaceCalmFrames = bad ? 0 : g_dsiPaceCalmFrames + 1;
			if (g_dsiPaceCalmFrames >= DSI_PACE_RAISE_CALM_FRAMES)
			{
				g_dsiPace60 = true;
				g_dsiPaceHistory = 0;
				++g_dsiPaceRaises;
			}
		}
		if (g_dsiPace60)
		{
			++g_dsiFrames60;
			return; // no hold: the swap lands on the very next vblank
		}
	}
#endif
	if (periods > 0)
		return;
	dsiRunVBlankSlackWork();
	dsiIdleWaitForVBlank();
	++g_dsiPacedFrames;
#endif
}

void dsiWaitForSwapVBlank(std::uint64_t flushUs, long untilVBlankUs)
{
#if defined(DSI_FPS_PROBE)
	// Test build: the next frame starts at once, without waiting for the refresh.
	(void)flushUs;
	(void)untilVBlankUs;
	g_dsiLastVBlankUs = PlatformCompat::getMonotonicMicros();
	g_dsiFrameStartUs = g_dsiLastVBlankUs;
	return;
#endif
	// The swap was queued for the vblank untilVBlankUs after the flush (the
	// GPU swaps on its own). If the slack work has run past it, that frame is
	// up and the next one can start now: swiWaitForVBlank() would wait for
	// the vblank after, a whole period with nothing to do -- each slack
	// overrun cost a frame (15-32 in 300 while chunks loaded, log 2e74e6a8).
	// The margin covers the line granularity of REG_VCOUNT.
	const std::uint64_t vblankUs = flushUs + (std::uint64_t)(untilVBlankUs > 0 ? untilVBlankUs : 0);
	const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
	if (untilVBlankUs > 0 && nowUs >= vblankUs + 150u)
	{
		++g_dsiNoWaitFrames;
		g_dsiLastVBlankUs = vblankUs;
		g_dsiFrameStartUs = nowUs;
		if (g_dsiSlackArmed)
			dsiReportVBlankSlackIfDue();
		return;
	}
	dsiIdleWaitForVBlank();
	dsiNoteVBlank();
}

void dsiNoteVBlank()
{
	g_dsiLastVBlankUs = PlatformCompat::getMonotonicMicros();
	g_dsiFrameStartUs = g_dsiLastVBlankUs;
	if (g_dsiSlackArmed)
		dsiReportVBlankSlackIfDue();
}

#endif // DSI_PLATFORM
