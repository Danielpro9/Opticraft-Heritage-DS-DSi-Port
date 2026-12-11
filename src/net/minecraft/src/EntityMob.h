#pragma once

#include "EntityCreature.h"
#include "IMob.h"

class World;
class Entity;
class NBTTagCompound;
class DamageSource;

// net.minecraft.src.EntityMob
class EntityMob : public EntityCreature, public IMob
{
public:
#if PLATFORM_DSI
	bool dsiThrottleableMob() const override { return true; }
#endif

	explicit EntityMob(World *world);

	bool isMob() const override { return true; }
	void onLivingUpdate() override;
	void onUpdate() override;
	bool attackEntityFrom(Entity *entity, int_t damage) override;
	bool attackEntityFrom(const DamageSource &source, int_t damage) override;
	bool attackEntityAsMob(Entity *target) override;
	void writeEntityToNBT(NBTTagCompound *tag) override { EntityCreature::writeEntityToNBT(tag); }
	void readEntityFromNBT(NBTTagCompound *tag) override { EntityCreature::readEntityFromNBT(tag); }
	bool getCanSpawnHere() override;

protected:
	Entity *findPlayerToAttack() override;
	void attackEntity(Entity *entity, float distance) override;
	float getBlockPathWeight(int_t x, int_t y, int_t z) override;
	virtual bool isValidLightLevel();

#if PLATFORM_DSI
	// The brightness a subclass's onLivingUpdate() read just before calling
	// EntityMob::onLivingUpdate() (zombie/skeleton sun check): the same call
	// on the same position with nothing in between that moves the mob or
	// changes the light, so it is used instead of reading it again.
	float dsiBrightnessNow = 0.0f;
	bool dsiBrightnessNowValid = false;
#endif

	int_t attackStrength;
};
