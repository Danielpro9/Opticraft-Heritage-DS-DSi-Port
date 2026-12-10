#pragma once

#include <vector>

#include "IChunkProvider.h"
#include "IncrementalGenerator.h"
#include "platform/PlatformTuning.h"
#include "NoiseBuffer.h"
#include "NoiseGeneratorOctaves.h"
#include "java/Random.h"
#if PLATFORM_DSI
#include "dsi/world/DsiDensityField.h"
#endif

class BiomeGenBase;
class World;

// net.minecraft.src.ChunkProviderEnd
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
#define MC_END_INCREMENTAL_BASE , public IncrementalGenerator
#else
#define MC_END_INCREMENTAL_BASE
#endif
class ChunkProviderEnd : public IChunkProvider MC_END_INCREMENTAL_BASE
{
public:
	ChunkProviderEnd(World *world, long_t seed);

	Chunk *prepareChunk(int_t x, int_t z) override;
	Chunk *loadChunk(int_t x, int_t z) override;
	Chunk *provideChunk(int_t x, int_t z) override;
	bool chunkExists(int_t x, int_t z) override;
	void populate(IChunkProvider *provider, int_t x, int_t z) override;
	bool saveChunks(bool saveAll, IProgressUpdate *progress) override;
	bool unload100OldestChunks() override;
	bool canSave() override;
	jstring makeString() override;
	std::vector<SpawnListEntry> *getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z) override;
	ChunkPosition *findClosestStructure(World *world, const jstring &name, int_t x, int_t y, int_t z) override;

	void generateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks, const std::vector<BiomeGenBase *> &biomes);
	void replaceBlocksForBiome(int_t chunkX, int_t chunkZ, byte_t *blocks, const std::vector<BiomeGenBase *> &biomes);

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// An End chunk in one provideChunk() was ~275 ms on a DSi (log 55ef4fc6:
	// every chunk the player walked towards froze the game that long). These
	// build the same chunk in ~40 small steps: the 2D fields, the 3D noise per
	// (x,z) column and generator, the density shaping, the interpolation per
	// cell column, then the Chunk.
	bool beginGenerationTask(int_t chunkX, int_t chunkZ) override;
	bool advanceGenerationTask() override;
	void cancelGenerationTask() override;
	bool hasGenerationTask() const override { return task.active; }
	int_t generationTaskX() const override { return task.x; }
	int_t generationTaskZ() const override { return task.z; }
	const char *generationTaskStageName() const override;
	Chunk *takeGeneratedChunk() override;
#endif

private:
	Random endRNG;
	NoiseGeneratorOctaves noiseGen1;
	NoiseGeneratorOctaves noiseGen2;
	NoiseGeneratorOctaves noiseGen3;

public:
	NoiseGeneratorOctaves noiseGen4;
	NoiseGeneratorOctaves noiseGen5;

private:
	void shapeDensities(TerrainNoiseBuffer &values, int_t x, int_t z, int_t sizeX, int_t sizeY, int_t sizeZ);
	void interpolateCell(byte_t *blocks, int_t cellX, int_t cellZ, int_t cellYBegin, int_t cellYEnd);
	Chunk *buildChunk(int_t x, int_t z, std::vector<byte_t> &blocks);
	TerrainNoiseBuffer &initializeNoiseField(TerrainNoiseBuffer &values, int_t x, int_t y, int_t z,
	                                        int_t sizeX, int_t sizeY, int_t sizeZ);

	World *endWorld;
	TerrainNoiseBuffer densities;
	std::vector<BiomeGenBase *> biomesForGeneration;
	TerrainNoiseBuffer noiseData1;
	TerrainNoiseBuffer noiseData2;
	TerrainNoiseBuffer noiseData3;
	TerrainNoiseBuffer noiseData4;
	TerrainNoiseBuffer noiseData5;

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	enum EndStage { StageSeed, StageNoise2D, StageNoise3D, StageShape, StageInterp, StageReplace, StageFinish, StageDone };
	struct EndTask
	{
		bool active = false;
		int_t x = 0, z = 0;
		EndStage stage = StageSeed;
		int_t cursor = 0;
		std::vector<byte_t> blocks;
		Chunk *chunk = nullptr;
	};
	EndTask task;
	TerrainNoiseBuffer noiseSlice;
#if PLATFORM_DSI
	// The three density noises in integers (dsi/world/DsiDensityField.h).
	DsiDensityField dsiDensity;
	// The shaped 3x33x3 density lattice in 1/256 (interpolateCell()).
	std::vector<std::int32_t> dsiDensityQ;
	bool dsiDensityStep(DsiDensityField &field, int_t noiseX, int_t noiseZ, int_t &cursor);
#endif
#endif
};
