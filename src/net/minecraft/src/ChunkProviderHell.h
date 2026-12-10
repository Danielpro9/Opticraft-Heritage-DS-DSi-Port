#pragma once
#include "platform/PlatformTuning.h"
#if PLATFORM_DSI
#include "dsi/world/DsiDensityField.h"
#include "dsi/world/DsiChunkBlockLight.h"
#endif
#include "NoiseBuffer.h"

#include <vector>

#include "IChunkProvider.h"
#include "IncrementalGenerator.h"
#include "platform/PlatformTuning.h"
#include "java/Type.h"
#include "java/Random.h"
#include "java/String.h"
#include "NoiseGeneratorOctaves.h"

class BiomeGenBase;
class World;
class Chunk;
class MapGenBase;
class MapGenNetherBridge;
class IProgressUpdate;

// net.minecraft.src.ChunkProviderHell
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
#define MC_HELL_INCREMENTAL_BASE , public IncrementalGenerator
#else
#define MC_HELL_INCREMENTAL_BASE
#endif
class ChunkProviderHell : public IChunkProvider MC_HELL_INCREMENTAL_BASE
{
public:
	ChunkProviderHell(World *world, long_t l);
	~ChunkProviderHell() override;

	void generateHellTerrain(int_t i, int_t j, byte_t *abyte0);  // func_4059_a
	void replaceHellBlocks(int_t i, int_t j, byte_t *abyte0);    // func_4058_b

	Chunk *prepareChunk(int_t i, int_t j) override;
	Chunk *provideChunk(int_t i, int_t j) override;

	bool    chunkExists(int_t i, int_t j) override;
	void    populate(IChunkProvider *ichunkprovider, int_t i, int_t j) override;
#if PLATFORM_DSI
	// populate() in steps of a few milliseconds (structures, lava+fire, each
	// glowstone cluster, mushrooms), like the overworld's sliced decoration.
	bool    populateStep(IChunkProvider *ichunkprovider, int_t i, int_t j) override;
#endif
	bool    saveChunks(bool flag, IProgressUpdate *iprogressupdate) override;
	bool    unload100OldestChunks() override;
	bool    canSave() override;
	jstring makeString() override;
	std::vector<SpawnListEntry> *getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z) override;
	ChunkPosition *findClosestStructure(World *world, const jstring &name, int_t x, int_t y, int_t z) override;

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// One Nether chunk takes ~60M instructions (~0.7 s on a DSi) in a single
	// provideChunk(), 80% of it the soft-float terrain noise. These build the
	// same chunk in ~100 pieces of well under 1M instructions each: the noise
	// per (x,z) cell and generator, the interpolation per x slab, the surface
	// replacement per row block, then caves, fortresses and the Chunk itself.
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
	// Pieces of the stock generation, shared by the one-shot and sliced paths.
	void shapeNoiseField(TerrainNoiseBuffer &ad, int_t i1, int_t l, int_t j1);
	void interpolateHellTerrain(byte_t *abyte0, int_t slabBegin, int_t slabEnd, int_t layerBegin = 0, int_t layerEnd = 16);
	void replaceHellNoise(int_t i, int_t j, int_t which, int_t half = -1);
	void replaceHellColumns(int_t i, int_t j, byte_t *abyte0, int_t rowBegin, int_t rowEnd);
	Chunk *buildChunkFromBlocks(int_t i, int_t j, std::vector<byte_t> &blocks);
	ulong_t chunkSeedBits(int_t i, int_t j) const;

	TerrainNoiseBuffer &generateNoiseField(TerrainNoiseBuffer &ad, int_t i, int_t j, int_t k,
	                                        int_t l, int_t i1, int_t j1); // func_4057_a

	// C++ constructs members in declaration order. Keep the Java RNG/noise order:
	// every NoiseGeneratorOctaves constructor consumes hellRNG immediately.
	Random hellRNG;
	NoiseGeneratorOctaves field_4169_i;
	NoiseGeneratorOctaves field_4168_j;
	NoiseGeneratorOctaves field_4167_k;
	NoiseGeneratorOctaves field_4166_l;
	NoiseGeneratorOctaves field_4165_m;

public:
	NoiseGeneratorOctaves field_4177_a;
	NoiseGeneratorOctaves field_4176_b;

private:
	World *worldObj;

	TerrainNoiseBuffer field_4163_o;
	TerrainNoiseBuffer field_4162_p;
	TerrainNoiseBuffer field_4161_q;
	TerrainNoiseBuffer field_4160_r;

	MapGenBase *caveGenerator;  // field_4159_s
	MapGenNetherBridge *netherBridgeGenerator;

	std::vector<BiomeGenBase *> biomesForGeneration;
	TerrainNoiseBuffer field_4175_c;
	TerrainNoiseBuffer field_4174_d;
	TerrainNoiseBuffer field_4173_e;
	TerrainNoiseBuffer field_4172_f;
	TerrainNoiseBuffer field_4171_g;

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	enum HellStage { StageSeed, StageNoise2D, StageNoise3D, StageShape, StageInterp,
	                 StageReplaceNoise, StageReplaceColumns, StageCaves, StageBridge,
	                 StageLight, StageFinish, StageDone };
	struct HellTask
	{
		bool active = false;
		int_t x = 0, z = 0;
		HellStage stage = StageSeed;
		int_t cursor = 0;
		std::vector<byte_t> blocks;
		Chunk *chunk = nullptr;
		Random rng;     // hellRNG between replaceHellColumns() steps
		HellTask() : rng(0LL) {}
	};
	HellTask task;
	TerrainNoiseBuffer noiseSlice;
#endif
#if PLATFORM_DSI
	// The chunk's block light, flooded from its lava before the chunk exists
	// (dsi/world/DsiChunkBlockLight.h) instead of vanilla's relight crawl.
	DsiChunkBlockLight dsiBlockLight;
	// The three density noises in integers (dsi/world/DsiDensityField.h).
	DsiDensityField dsiDensity;
	// The shaped 5x17x5 density lattice in 1/256 (interpolateHellTerrain()).
	std::vector<std::int32_t> dsiDensityQ;
	bool dsiDensityStep(DsiDensityField &field, int_t noiseX, int_t noiseZ, int_t &cursor);
	struct HellPopulateTask
	{
		bool active = false;
		int_t x = 0, z = 0;
		int_t stage = 0;
		int_t index = 0;
		int_t count = 0;
		Random rng;     // hellRNG between steps: the same draws as one populate()
		HellPopulateTask() : rng(0LL) {}
	};
	HellPopulateTask popTask;
#endif
};
