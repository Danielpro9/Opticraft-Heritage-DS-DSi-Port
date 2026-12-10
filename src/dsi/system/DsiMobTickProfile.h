#pragma once
#ifdef DSI_PLATFORM

#include <cstdint>

#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

// Shared timers for the "mobtick" log line (EntityLiving.cpp): `active` is set
// while a mob that is not the player is being updated, and the scopes add to
// the accumulators only then. sweep: the block collision sweeps inside
// Entity::moveEntity(); aiTasks/aiNav/aiHelpers: the three parts of
// EntityLiving::updateAITasks(). Off with DSI_MOB_TICK_PROFILE 0.
#if DSI_MOB_TICK_PROFILE
namespace dsiMobTick
{
inline bool active = false;
inline std::uint64_t sweepUs = 0, aiTasksUs = 0, aiNavUs = 0, aiHelpersUs = 0;

struct Scope
{
	std::uint64_t &acc;
	std::uint64_t start;
	bool on;
	explicit Scope(std::uint64_t &a)
		: acc(a), start(active ? PlatformCompat::getMonotonicMicros() : 0), on(active) {}
	~Scope()
	{
		if (on)
			acc += PlatformCompat::getMonotonicMicros() - start;
	}
};
} // namespace dsiMobTick
#endif

#endif // DSI_PLATFORM
