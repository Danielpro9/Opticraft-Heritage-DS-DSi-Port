#include "platform/Profiler.h"
#include "platform/WorkProfiler.h"

#ifdef DSI_PLATFORM

#include "platform/PlatformCompat.h"
#include "platform/Log.h"
#include <cstring>
#include <cstdio>

// Named tick phases and (as of 2026-09-28) render phases are wired up; the
// rest are still no-ops. Wii's/PS2's equivalents accumulate more of this into
// an on-screen/logged performance window (see ClientProfilerBackend_WII.cpp);
// the extra pieces there (present-slip detection, GX/EE-specific swap
// timing) have no DSi equivalent to measure yet and are not worth adding
// blind.
std::uint32_t platformProfileRenderPhaseBegin()
{
	return static_cast<std::uint32_t>(PlatformCompat::getMonotonicMicros());
}

namespace
{
// Render-phase breakdown (see Profiler.h's PlatformRenderPhase), same
// accumulate-and-report-periodically shape as the tick-phase table below.
// Added to chase dsi.perf's flat ~36ms "render" figure, which (unlike
// "tick", broken down by the tickphase line below) had no further
// attribution -- see PlatformConfig.h's PLATFORM_PROFILE_RENDER_PHASES
// comment for why turning this on is expected to be cheap.
//
// PlatformRenderPhase::Frustum is used as the once-per-frame counter rather
// than Sky: EntityRenderer.cpp only brackets Sky when renderDistance < 2,
// which DSi's default of 3 never satisfies, while Frustum's bracket
// (clipRenderersByFrustrum) is unconditional every frame.
constexpr int kRenderPhaseSlots = 34; // PlatformRenderPhase's enum count
constexpr const char* const kRenderPhaseNames[kRenderPhaseSlots] = {
	"sky", "frustum", "build", "opaque", "ents", "transl", "hand", "hud",
	"entDraw", "tileDraw", "hudItems", "hudText", "hudHints", "screen",
	"setup", "particles", "select", "weather",
	"frameGen", "mouseOver", "lightmap", "capSleep", "fogColor", "camera", "fogSetup",
	"hudFx", "hudHotbar", "hudStatus", "entPrep", "entLoop", "hudMisc",
	"pace", "slack", "swapWait"
};
long long g_renderPhaseSumUs[kRenderPhaseSlots] = {};
long long g_renderPhaseMaxUs[kRenderPhaseSlots] = {};
int g_renderFrameCount = 0;

void reportRenderPhasesIfDue()
{
	// Window: 100 frames, see ClientProfilerBackend_DSI.cpp.
	if (g_renderFrameCount < 300)
		return;

	// 22 phases at up to ~20 chars each; 256 would cut the tail off.
	char line[960];
	int len = 0;
	for (int i = 0; i < kRenderPhaseSlots && len < (int)sizeof(line) - 32; ++i)
	{
		if (g_renderPhaseSumUs[i] == 0 && g_renderPhaseMaxUs[i] == 0)
			continue;
		// Average in tenths of a millisecond: whole milliseconds truncated every
		// phase by up to 1ms, so ~20 phases of 0.5ms each summed to 10ms less
		// than the measured render time (log 0b226e9c: phases 14ms of 21).
		const long avgTenths = (long)(g_renderPhaseSumUs[i] / g_renderFrameCount / 100LL);
		len += std::snprintf(line + len, sizeof(line) - len, " %s=%ld.%ld/%ldms",
			kRenderPhaseNames[i], avgTenths / 10, avgTenths % 10,
			(long)(g_renderPhaseMaxUs[i] / 1000LL));
	}
	MC_LOG_INFO("dsi.perf", "renderphase%s\n", line);

	for (int i = 0; i < kRenderPhaseSlots; ++i)
	{
		g_renderPhaseSumUs[i] = 0;
		g_renderPhaseMaxUs[i] = 0;
	}
	g_renderFrameCount = 0;
}
}

void platformProfileRenderPhaseEnd(std::uint32_t start, PlatformRenderPhase phase)
{
	const int index = static_cast<int>(phase);
	if (index < 0 || index >= kRenderPhaseSlots)
		return;
	const std::uint32_t now = static_cast<std::uint32_t>(PlatformCompat::getMonotonicMicros());
	const long long elapsedUs = (long long)(now - start);
	g_renderPhaseSumUs[index] += elapsedUs;
	if (elapsedUs > g_renderPhaseMaxUs[index])
		g_renderPhaseMaxUs[index] = elapsedUs;
	if (phase == PlatformRenderPhase::Frustum)
		++g_renderFrameCount;
	reportRenderPhasesIfDue();
}

namespace
{
// Real-hardware data (GuiMainMenu.cpp's own [dsi.perf] section timing, added
// to chase the render-side cost) showed the title-texture reupload fix
// dropped "render" from ~2s/frame to a few hundred ms -- and the very next
// test showed "tick" had become the new dominant cost instead, at up to
// several seconds a frame, with no breakdown of what inside Minecraft::
// runTick() is spending it. Minecraft.cpp already calls
// ClientProfiler::tickPhase(name, ns) once per named phase every tick
// ("stats", "mouseOver", "dynTex", ...) -- this was just discarding it. Same
// window-and-report shape as ClientProfilerBackend_DSI.cpp's frame/tick/
// render line and GuiMainMenu.cpp's menu-section line: accumulate per name,
// log one averaged line every 20 ticks (using "stats" as the once-per-tick
// marker -- it is the first call runTick() makes, unconditionally, every
// single tick).
// 16 was full in-world before runTick() even reached its last phases:
// Minecraft.cpp's own plus World.cpp's entity/tick sub-phases register 16
// distinct names first, so "stats", "joinChunks", "randomDisplay" and
// "effects" were silently dropped from every in-world tickphase line.
constexpr int kTickPhaseSlots = 32;
constexpr int kTickPhaseNameChars = 16;
struct DsiTickPhase
{
	char name[kTickPhaseNameChars] = {};
	long long sumNs = 0;
	long long maxNs = 0;
};
DsiTickPhase g_tickPhases[kTickPhaseSlots];
int g_tickPhaseCount = 0;
int g_tickCount = 0;

void recordTickPhaseSample(const char* name, long long ns)
{
	for (int i = 0; i < g_tickPhaseCount; ++i)
	{
		DsiTickPhase& slot = g_tickPhases[i];
		if (std::strncmp(slot.name, name, kTickPhaseNameChars - 1) == 0)
		{
			slot.sumNs += ns;
			if (ns > slot.maxNs) slot.maxNs = ns;
			return;
		}
	}
	if (g_tickPhaseCount >= kTickPhaseSlots)
		return;
	DsiTickPhase& slot = g_tickPhases[g_tickPhaseCount++];
	std::strncpy(slot.name, name, kTickPhaseNameChars - 1);
	slot.name[kTickPhaseNameChars - 1] = '\0';
	slot.sumNs = ns;
	slot.maxNs = ns;
}

void reportTickPhasesIfDue()
{
	// Window: 100 ticks, see ClientProfilerBackend_DSI.cpp.
	if (g_tickCount < 300)
		return;

	// Below McLog::write()'s 768-byte message buffer, so the line is never
	// cut there either.
	char line[720];
	int len = 0;
	for (int i = 0; i < g_tickPhaseCount && len < (int)sizeof(line) - 40; ++i)
	{
		const DsiTickPhase& slot = g_tickPhases[i];
		const long avgTenths = (long)(slot.sumNs / g_tickCount / 100000LL); // tenths of a ms
		len += std::snprintf(line + len, sizeof(line) - len, " %s=%ld.%ld/%ldms",
			slot.name, avgTenths / 10, avgTenths % 10, (long)(slot.maxNs / 1000000LL));
	}
	MC_LOG_DEBUG("dsi.perf", "tickphase%s\n", line);

	for (int i = 0; i < g_tickPhaseCount; ++i)
		g_tickPhases[i] = DsiTickPhase{};
	g_tickPhaseCount = 0;
	g_tickCount = 0;
}
}

void platformProfileTickPhase(const char* name, long long ns)
{
	if (name == nullptr)
		return;
	if (ns < 0)
		ns = 0;
	if (std::strcmp(name, "stats") == 0)
		++g_tickCount;
	recordTickPhaseSample(name, ns);
	reportTickPhasesIfDue();
}
void platformProfileChunkBuild(long long, int) {}
void platformProfileChunkMeshPass(int, long long, int) {}
void platformProfileSnowColumn(bool, bool, int) {}
void platformProfilePopulatePhase(PlatformPopulatePhase, long long) {}
void platformProfileChunkLoad(long long) {}
void platformProfilePopulate(long long) {}
void platformProfileGenerate(long long) {}
void platformProfileMesh(long long) {}
void platformProfileUnloadSave(long long) {}
void platformProfileTickUpdates(long long) {}
void platformProfileTickQueue(long long) {}
void platformProfileMobSpawn(long long) {}
void platformProfileSaveWorldInfo(long long) {}
void platformProfileMapStorage(long long) {}
void platformProfileChunkEvict(long long) {}

// BiomeDecorator::advanceDecoration()'s per-stage timing (see WorkProfiler.h).
#if DSI_PERF_LOG
namespace
{
struct DecorSlot
{
	const char *stage = nullptr;
	unsigned long long us = 0;
	unsigned calls = 0;
	unsigned maxUs = 0;
};
constexpr int kDecorSlots = 40;
DecorSlot s_decorSlots[kDecorSlots];
int s_decorSlotCount = 0;
}

void platformProfileDecorWork(std::uint32_t start, const char *stage)
{
	// Stop the clock before the slot search so it is not charged to the stage.
	const std::uint32_t elapsed = platformProfileRenderPhaseBegin() - start;
	if (stage == nullptr)
		return;
	DecorSlot *slot = nullptr;
	for (int i = 0; i < s_decorSlotCount; ++i)
	{
		if (s_decorSlots[i].stage == stage)
		{
			slot = &s_decorSlots[i];
			break;
		}
	}
	if (slot == nullptr)
	{
		if (s_decorSlotCount == kDecorSlots)
			return;
		slot = &s_decorSlots[s_decorSlotCount++];
		slot->stage = stage;
	}
	slot->us += elapsed;
	++slot->calls;
	if (elapsed > slot->maxUs)
		slot->maxUs = elapsed;
}

std::size_t platformDecorWorkTakeSummary(char *out, std::size_t capacity)
{
	if (out == nullptr || capacity < 2)
		return 0;
	std::size_t length = 0;
	out[0] = '\0';
	for (int rank = 0; rank < 5; ++rank)
	{
		int best = -1;
		for (int i = 0; i < s_decorSlotCount; ++i)
		{
			if (s_decorSlots[i].calls != 0 && (best < 0 || s_decorSlots[i].us > s_decorSlots[best].us))
				best = i;
		}
		if (best < 0)
			break;
		const DecorSlot &slot = s_decorSlots[best];
		const int written = std::snprintf(out + length, capacity - length, "%s%s=%llu/%u(max %u)",
			rank == 0 ? " decor: " : " ", slot.stage, slot.us, slot.calls, slot.maxUs);
		if (written < 0 || static_cast<std::size_t>(written) >= capacity - length)
			break;
		length += static_cast<std::size_t>(written);
		s_decorSlots[best].calls = 0; // taken for this summary; fully cleared below
	}
	for (int i = 0; i < s_decorSlotCount; ++i)
	{
		s_decorSlots[i].us = 0;
		s_decorSlots[i].calls = 0;
		s_decorSlots[i].maxUs = 0;
	}
	return length;
}

#endif // DSI_PERF_LOG
#endif // DSI_PLATFORM
