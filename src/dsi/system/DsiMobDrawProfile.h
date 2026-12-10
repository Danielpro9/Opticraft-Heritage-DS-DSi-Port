#pragma once
#ifdef DSI_PLATFORM

#include <cstdint>

#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

// Where drawing one mob goes ("mobdraw" log line, every 200 mob draws): the
// entity render phase is ~0.9 ms a mob in the logs and its two big costs --
// GX DMA wait and the CPU path around it -- cannot be told apart from the
// phase total. Microseconds, summed per phase, averaged per mob. Off with
// DSI_MOB_TICK_PROFILE 0.
//   mgr    RenderManager::renderEntity() before the renderer runs (brightness,
//          lightmap lookup, colour)
//   pre    RenderLiving::doRenderLiving() up to the model call (matrix work,
//          limb maths)
//   model  setLivingAnimations() + renderModel() (texture bind + every part)
//   passes armour/wool passes, equipped items, hurt tint
//   post   GL state resets and the debug label
//   shadow doRenderShadowAndFire()
#if DSI_MOB_TICK_PROFILE
namespace dsiMobDraw
{
struct Acc
{
	std::uint64_t mgr = 0, pre = 0, model = 0, passes = 0, post = 0, shadow = 0, all = 0, bind = 0, parts = 0;
	std::uint32_t n = 0;
};
inline Acc g_acc;
inline bool g_active = false; // set for the living mob being drawn

inline std::uint64_t now() { return PlatformCompat::getMonotonicMicros(); }

inline void report()
{
	const std::uint64_t n = g_acc.n;
	MC_LOG_INFO("dsi", "mobdraw (%u mobs): avg us -- all=%llu mgr=%llu pre=%llu model=%llu (bind=%llu parts=%llu) passes=%llu post=%llu shadow=%llu\n",
		(unsigned)g_acc.n, (unsigned long long)(g_acc.all / n), (unsigned long long)(g_acc.mgr / n),
		(unsigned long long)(g_acc.pre / n), (unsigned long long)(g_acc.model / n),
		(unsigned long long)(g_acc.bind / n), (unsigned long long)(g_acc.parts / n),
		(unsigned long long)(g_acc.passes / n), (unsigned long long)(g_acc.post / n),
		(unsigned long long)(g_acc.shadow / n));
	g_acc = Acc{};
}
} // namespace dsiMobDraw
#endif

#endif // DSI_PLATFORM
