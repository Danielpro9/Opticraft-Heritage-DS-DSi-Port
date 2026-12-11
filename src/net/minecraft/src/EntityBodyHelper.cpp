#include "EntityBodyHelper.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "EntityLiving.h"

EntityBodyHelper::EntityBodyHelper(EntityLiving *entity)
	: entity(entity), rotationTickCounter(0), prevHeadYaw(0.0f)
{
}

void EntityBodyHelper::updateRenderAngles()
{
	if (entity == nullptr)
		return;
#if PLATFORM_DSI
	// A mob that has not moved since the last tick (most of an idle herd)
	// has dx = dz = 0 exactly: the four soft-float double operations of the
	// test below can only answer false for it.
	typedef std::uint32_t __attribute__((may_alias)) Word;
	const Word *px = reinterpret_cast<const Word *>(&entity->posX);
	const Word *ppx = reinterpret_cast<const Word *>(&entity->prevPosX);
	const Word *pz = reinterpret_cast<const Word *>(&entity->posZ);
	const Word *ppz = reinterpret_cast<const Word *>(&entity->prevPosZ);
	const bool dsiStill = ((px[0] ^ ppx[0]) | (px[1] ^ ppx[1]) | (pz[0] ^ ppz[0]) | (pz[1] ^ ppz[1])) == 0u;
	if (!dsiStill &&
		(entity->posX - entity->prevPosX) * (entity->posX - entity->prevPosX) +
		(entity->posZ - entity->prevPosZ) * (entity->posZ - entity->prevPosZ) > static_cast<double>(2.5000003e-7f))
#else
	double dx = entity->posX - entity->prevPosX;
	double dz = entity->posZ - entity->prevPosZ;
	if (dx * dx + dz * dz > static_cast<double>(2.5000003e-7f))
#endif
	{
		entity->renderYawOffset = entity->rotationYaw;
		entity->rotationYawHead = computeAngleWithBound(entity->renderYawOffset, entity->rotationYawHead, 75.0f);
		prevHeadYaw = entity->rotationYawHead;
		rotationTickCounter = 0;
		return;
	}

	float maxChange = 75.0f;
	if (std::fabs(entity->rotationYawHead - prevHeadYaw) > 15.0f)
	{
		rotationTickCounter = 0;
		prevHeadYaw = entity->rotationYawHead;
	}
	else
	{
		++rotationTickCounter;
		if (rotationTickCounter > 10)
			maxChange = std::max(1.0f - (float)(rotationTickCounter - 10) / 10.0f, 0.0f) * 75.0f;
	}
	entity->renderYawOffset = computeAngleWithBound(entity->rotationYawHead, entity->renderYawOffset, maxChange);
}

float EntityBodyHelper::computeAngleWithBound(float target, float current, float maxChange) const
{
	float delta;
	for (delta = target - current; delta < -180.0f; delta += 360.0f) {}
	while (delta >= 180.0f) delta -= 360.0f;
	if (delta < -maxChange) delta = -maxChange;
	if (delta >= maxChange) delta = maxChange;
	return target - delta;
}
