#pragma once

#include "java/Type.h"

class WorldType;

// net.minecraft.src.WorldSettings
class WorldSettings
{
public:
	WorldSettings(int64_t seed, int_t gameType, bool mapFeaturesEnabled,
	              bool hardcoreEnabled, WorldType *terrainType, bool limitedWorld = false);

	int64_t getSeed() const;
	int_t getGameType() const;
	bool getHardcoreEnabled() const;
	bool isMapFeaturesEnabled() const;
	WorldType *getTerrainType() const;
	bool isLimitedWorld() const;
	// Overworld generator, WorldGenProfile::k* (GuiCreateWorld's "Terrain
	// generation"; a LAN guest takes the host's).
	int_t getTerrainGenerator() const;
	void setTerrainGenerator(int_t generator);

private:
	int64_t seed;
	int_t gameType;
	bool mapFeaturesEnabled;
	bool hardcoreEnabled;
	WorldType *terrainType;
	bool limitedWorld;
	int_t terrainGenerator;
};
