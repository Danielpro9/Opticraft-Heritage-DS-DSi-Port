#include "WorldSettings.h"
#include "WorldGenProfile.h"

WorldSettings::WorldSettings(int64_t worldSeed, int_t type, bool featuresEnabled,
                             bool hardcore, WorldType *worldType, bool limited) :
	seed(worldSeed), gameType(type), mapFeaturesEnabled(featuresEnabled),
	hardcoreEnabled(hardcore), terrainType(worldType), limitedWorld(limited),
	terrainGenerator(WorldGenProfile::defaultForNewWorlds())
{
}

int64_t WorldSettings::getSeed() const
{
	return seed;
}

int_t WorldSettings::getGameType() const
{
	return gameType;
}

bool WorldSettings::getHardcoreEnabled() const
{
	return hardcoreEnabled;
}

bool WorldSettings::isMapFeaturesEnabled() const
{
	return mapFeaturesEnabled;
}

WorldType *WorldSettings::getTerrainType() const
{
	return terrainType;
}

bool WorldSettings::isLimitedWorld() const
{
	return limitedWorld;
}

int_t WorldSettings::getTerrainGenerator() const
{
	return terrainGenerator;
}

void WorldSettings::setTerrainGenerator(int_t generator)
{
	terrainGenerator = generator;
}
