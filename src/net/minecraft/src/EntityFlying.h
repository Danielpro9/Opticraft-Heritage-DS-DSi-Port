#pragma once

#include "EntityLiving.h"

class World;

// net.minecraft.src.EntityFlying
class EntityFlying : public EntityLiving
{
public:
#if PLATFORM_DSI
	// Ghasts: same far/idle tick and draw limits as the other mobs.
	bool dsiThrottleableMob() const override { return true; }
#endif
	EntityFlying(World *world) : EntityLiving(world) {}

protected:
	void fall(float f) override {}

public:
	void moveEntityWithHeading(float f, float f1) override;
	bool isOnLadder() override { return false; }
};
