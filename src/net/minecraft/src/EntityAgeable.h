#pragma once

#include "EntityCreature.h"

class NBTTagCompound;

// net.minecraft.src.EntityAgeable
class EntityAgeable : public EntityCreature
{
public:
#if PLATFORM_DSI
	// Villagers (EntityAnimal already says yes for the animals): far or idle
	// ones are ticked and drawn under the same limits as the other mobs.
	bool dsiThrottleableMob() const override { return true; }
#endif
	explicit EntityAgeable(World *world);

	int_t getGrowingAge();
	void setGrowingAge(int_t age);
	void writeEntityToNBT(NBTTagCompound *tag) override;
	void readEntityFromNBT(NBTTagCompound *tag) override;
	void onLivingUpdate() override;
	bool isChild() override;

protected:
	void entityInit() override;
};
