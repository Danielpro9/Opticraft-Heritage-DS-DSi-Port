#pragma once
#include "NoiseBuffer.h"

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <vector>

#include "IChunkProvider.h"
#include "IncrementalGenerator.h"
#include "java/Type.h"
#include "java/Random.h"
#include "java/String.h"
#include "NoiseGeneratorOctaves.h"
#include "platform/PlatformTuning.h"
#include "WorldGenProfile.h"
#if PLATFORM_CHUNK_LOCAL_DECORATION
#include "StructureBoundingBox.h"
#endif

#if PLATFORM_USE_HEIGHTMAP_TERRAIN
#include "LiteTerrainShape.h"
#endif

class World;
class Chunk;
class DsiDensityField;
class BiomeGenBase;
class MapGenBase;
class MapGenMineshaft;
class MapGenStructure;
class MapGenVillage;
class MapGenStronghold;
class IProgressUpdate;
class WorldChunkManager;

// net.minecraft.src.ChunkProviderGenerate
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
#define MC_INCREMENTAL_GENERATOR_BASE , public IncrementalGenerator
#else
#define MC_INCREMENTAL_GENERATOR_BASE
#endif
class ChunkProviderGenerate : public IChunkProvider MC_INCREMENTAL_GENERATOR_BASE
{
public:
	ChunkProviderGenerate(World *world, long_t l, bool mapFeaturesEnabled = true,
	                      bool isolatedBiomeSource = false);
	~ChunkProviderGenerate() override;

#if !PLATFORM_USE_HEIGHTMAP_TERRAIN
	void generateTerrain(int_t i, int_t j, byte_t *abyte0, BiomeGenBase **abiomegenbase, const biome_noise_real_t *ad);
#else
	// Cheap all-float 2D heightmap terrain path for weak consoles.  Drop-in
	// replacement for generateTerrain(); see ChunkProviderGenerateLite.cpp.
	void generateTerrainHeightmap(int_t i, int_t j, byte_t *abyte0);
	// generateTerrainHeightmap() in three resumable pieces, run as separate
	// incremental-generation steps (see ChunkProviderGenerateLite.cpp).
	void heightmapPrepareBiomes(int_t i, int_t j);
	void heightmapPrepareBlend(int_t i, int_t j);
	void heightmapColumns(byte_t *abyte0, int_t l0, int_t l1);
	void replaceBlocksForBiomeHeightmap(byte_t *blocks, BiomeGenBase **biomes);
#endif
	void replaceBlocksForBiome(int_t i, int_t j, byte_t *abyte0, BiomeGenBase **abiomegenbase);

	Chunk *prepareChunk(int_t i, int_t j) override;
	bool generateAsyncChunkData(int_t chunkX, int_t chunkZ, std::vector<byte_t> &data);
	Chunk *finishAsyncChunkData(int_t chunkX, int_t chunkZ, std::vector<byte_t> &data);
	Chunk *provideChunk(int_t i, int_t j) override;
	Chunk *loadChunk(int_t i, int_t j) override;

	bool    chunkExists(int_t i, int_t j) override;
	void    populate(IChunkProvider *ichunkprovider, int_t i, int_t j) override;
#if PLATFORM_INCREMENTAL_POPULATE
	bool    populateStep(IChunkProvider *ichunkprovider, int_t i, int_t j) override;
#endif
	bool    saveChunks(bool flag, IProgressUpdate *iprogressupdate) override;
	bool    unload100OldestChunks() override;
	bool    canSave() override;
	jstring makeString() override;
	std::vector<SpawnListEntry> *getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z) override;

	ChunkPosition *findClosestStructure(World *world, const jstring &name, int_t x, int_t y, int_t z) override;

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	bool beginGenerationTask(int_t chunkX, int_t chunkZ) override;
	bool advanceGenerationTask() override;
	void cancelGenerationTask() override;
	bool hasGenerationTask() const override;
	int_t generationTaskX() const override;
	int_t generationTaskZ() const override;
	// Name of the stage advanceGenerationTask() is about to run (not the one it
	// just finished); diagnostic only, for attributing per-stage cost in the
	// DSi "generation step" log.
	const char *generationTaskStageName() const override;
	Chunk *takeGeneratedChunk() override;
#endif

private:
#if !PLATFORM_USE_HEIGHTMAP_TERRAIN
	TerrainNoiseBuffer &initializeNoiseField(TerrainNoiseBuffer &ad, int_t i, int_t j, int_t k,
	                                            int_t l, int_t i1, int_t j1);
	TerrainNoiseBuffer &generateNoiseField(TerrainNoiseBuffer &ad, int_t i, int_t j, int_t k,
	                                        int_t l, int_t i1, int_t j1); // compatibility alias
#endif

#if PLATFORM_RUNTIME_JAVA_TERRAIN
	// Java 1.2.5 terrain on a build whose default is the heightmap generator
	// (WorldGenProfile::kJava; ChunkProviderGenerateJava.cpp). The 3D density
	// field is summed in integers on the DSi (dsi/world/DsiDensityField.h, as
	// the Nether's) a few octaves a step, then shaped and filled as Java does.
	// Java's seven octave noises, built from the provider's Random in Java's
	// order (noiseGen1..6, mobSpawnerNoise) -- only for Java worlds, so the
	// simplified ones keep neither the 41 KB of tables nor the draws.
	struct JavaNoise
	{
		explicit JavaNoise(Random &random, bool beta = false)
			: low(random, 16), high(random, 16), selector(random, 8),
#if defined(DSI_BETA_TERRAIN)
			  // Beta 1.7.3 draws its sand/gravel noise here, before the stone one.
			  sand(beta ? new NoiseGeneratorOctaves(random, 4) : nullptr),
#endif
			  stone(random, 4), scale(random, 10), depth(random, 16)
		{
#if defined(DSI_BETA_TERRAIN)
			// Beta reads mobSpawnerNoise (the tree count): kept there.
			if (beta)
			{
				mobSpawner.reset(new NoiseGeneratorOctaves(random, 8));
				return;
			}
#else
			(void)beta;
#endif
			// Java's mobSpawnerNoise: drawn here like Java does (same random
			// state afterwards), but never read -- not kept (~4.5 KB).
			NoiseGeneratorOctaves unusedMobSpawner(random, 8);
			(void)unusedMobSpawner;
		}
		NoiseGeneratorOctaves low;
		NoiseGeneratorOctaves high;
		NoiseGeneratorOctaves selector;
#if defined(DSI_BETA_TERRAIN)
		std::unique_ptr<NoiseGeneratorOctaves> sand;
#endif
		NoiseGeneratorOctaves stone;
		NoiseGeneratorOctaves scale;
		NoiseGeneratorOctaves depth;
#if defined(DSI_BETA_TERRAIN)
		std::unique_ptr<NoiseGeneratorOctaves> mobSpawner;
#endif
	};
	void javaPrepareTerrain(int_t chunkX, int_t chunkZ);
	void javaPrepareDepth(int_t chunkX, int_t chunkZ);
	bool javaDensityStep(int_t chunkX, int_t chunkZ, int_t &cursor);
	void javaShapeDensity();
	// javaShapeDensity()'s per-neighbour biome terms, per biome id (built on
	// first use, after javaBiomeWeights).
	struct JavaBiomeTerms { float weight, maxTimesWeight, minTimesWeight; };
	std::array<std::unique_ptr<JavaBiomeTerms[]>, 256> javaBiomeTerms;
	const JavaBiomeTerms &javaBiomeTermsFor(BiomeGenBase *biome, int_t offset, bool halved);
	void javaFillCells(byte_t *blocks, int_t firstCellX, int_t endCellX);
	void javaGenerateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks);
	void javaStoneNoise(int_t chunkX, int_t chunkZ);
#if defined(DSI_BETA_TERRAIN)
	// Beta 1.7.3 terrain (WorldGenProfile::kBeta; ChunkProviderGenerateBeta.cpp):
	// the Java pipeline above with Beta's climate-driven shaping, sea level 64,
	// Beta's surface pass and populate.
	bool useBetaTerrain = false;
	void betaPrepareTerrain(int_t chunkX, int_t chunkZ, byte_t biomeIds[256]);
	void betaPrepareDepth(int_t chunkX, int_t chunkZ);
	void betaShapeDensity();
	void betaFreezeSea(byte_t *blocks);
	void betaSurfaceNoise(int_t chunkX, int_t chunkZ);
	void betaReplaceBlocks(byte_t *blocks);
	void betaGenerateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks, byte_t biomeIds[256]);
	// The chunk's climate, [x * 16 + z] (Beta's layout).
	float betaTemperature[256] = {};
	float betaHumidity[256] = {};
	std::uint8_t betaBiome[256] = {};
	TerrainNoiseBuffer betaScale;
	TerrainNoiseBuffer betaSandNoise;
	TerrainNoiseBuffer betaGravelNoise;
#endif
#endif
	void seedChunkGeneration(int_t chunkX, int_t chunkZ);
	void generateBaseTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks, byte_t biomeIds[256]);
	// The two halves generateBaseTerrain() calls in sequence -- split out so
	// advanceGenerationTask() can yield between them. See their own comment
	// (ChunkProviderGenerate.cpp) for why this boundary and not a finer one.
	void generateBaseTerrainHeight(int_t chunkX, int_t chunkZ, byte_t *blocks);
	void generateBaseTerrainBiomeReplace(int_t chunkX, int_t chunkZ, byte_t *blocks, byte_t biomeIds[256]);
	void generateCaves(int_t chunkX, int_t chunkZ, byte_t *blocks);
	void generateRavines(int_t chunkX, int_t chunkZ, byte_t *blocks);
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// Sliced forms of the two sweeps above, for advanceGenerationTask(). Each
	// advances cursor by at most PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP
	// source columns and returns true once its sweep is complete.
	bool generateCavesStep(int_t chunkX, int_t chunkZ, byte_t *blocks, int_t &cursor);
	bool generateRavinesStep(int_t chunkX, int_t chunkZ, byte_t *blocks, int_t &cursor);
	bool generateStructuresStep(int_t chunkX, int_t chunkZ, byte_t *blocks, int_t &cursor);
#endif
	// Mineshafts, villages and strongholds in one source sweep
	// (MapGenBase::generateRangeShared); the three used to walk the same 17x17
	// columns and derive the same per-column seed independently.
	void generateStructures(int_t chunkX, int_t chunkZ, byte_t *blocks);
	int_t structureGenerators(MapGenStructure *out[3]) const;
	// Bounds the three structure caches around the chunk just generated; see
	// PLATFORM_STRUCTURE_START_RETENTION_BLOCKS.
	void trimStructureStarts(int_t chunkX, int_t chunkZ);
#if PLATFORM_CHUNK_LOCAL_DECORATION
	// Vegetation/ore decoration against the generation buffer, before the
	// Chunk exists; see ChunkProviderGenerateDecorateLocal.cpp. metadata is a
	// byte per block in the blocks layout and is cleared on first entry
	// (vegetationActive == false). Resumable: advances up to stepBudget
	// BiomeDecorator::advanceDecoration() calls and returns false if the
	// vegetation pass is still mid-chunk (caller retries next scheduled
	// call with the same arguments); returns true once the whole stage
	// (vegetation + extras) is done. random/structureBounds/vegetationActive
	// are the task's persisted state across those retries.
	bool decorateChunkLocalStep(int_t chunkX, int_t chunkZ, byte_t *blocks, byte_t *metadata,
	                            const byte_t biomeIds[256], Random &random,
	                            std::vector<StructureBoundingBox> &structureBounds,
	                            bool &vegetationActive, int_t stepBudget);
	void seedChunkDecoration(Random &random, int_t chunkX, int_t chunkZ) const;
#endif
	Chunk *buildGeneratedChunk(int_t chunkX, int_t chunkZ, const byte_t biomeIds[256],
	                           const byte_t *blocks, std::size_t blockCount,
	                           const byte_t *metadata = nullptr);
	void finishGeneratedChunkLighting(Chunk *chunk);
	WorldChunkManager *generationWorldChunkManager() const;

	// C++ constructs members in declaration order. Keep the Java RNG/noise order:
	// every NoiseGeneratorOctaves constructor consumes rand immediately.
	Random rand;
#if !PLATFORM_USE_HEIGHTMAP_TERRAIN
	// Only initializeNoiseField() and replaceBlocksForBiome() read these. The
	// heightmap path samples its own 2D noise and derives stoneNoise from it, so
	// on that profile the seven generators (64 permutation tables, ~17k Random
	// draws per world open) would be built and never touched.
	NoiseGeneratorOctaves field_912_k;
	NoiseGeneratorOctaves field_911_l;
	NoiseGeneratorOctaves field_910_m;
	NoiseGeneratorOctaves field_909_n;

public:
	NoiseGeneratorOctaves field_922_a;
	NoiseGeneratorOctaves field_921_b;
	NoiseGeneratorOctaves mobSpawnerNoise;

private:
#endif
	World *worldObj;
	// This provider builds Java 1.2.5 terrain (always, where there is no
	// simplified generator; per world on the DSi -- WorldGenProfile).
#if defined(DSI_NTR_BUILD)
	static constexpr bool useJavaTerrain = false;
#else
	bool useJavaTerrain;
#endif
#if PLATFORM_RUNTIME_JAVA_TERRAIN
	std::unique_ptr<JavaNoise> javaNoise;
	std::unique_ptr<DsiDensityField> javaDensity;
	TerrainNoiseBuffer javaDepth;   // Java's noise6, the 2D height offset
	// The shaped 5x17x5 density (Java's noiseArray) in Q16, what
	// javaFillCells() interpolates (javaShapeDensity()/betaShapeDensity()).
	std::int32_t javaFieldQ16[5 * 5 * 17] = {};
	std::vector<float> javaBiomeWeights;
#endif
	std::unique_ptr<WorldChunkManager> isolatedWorldChunkManager;
	// Structures: from the world setting on every build (the plain DS only
	// makes mineshafts, villages, strongholds: see DSI_NTR_STRONGHOLD).
	bool mapFeaturesEnabled;
	std::vector<byte_t> blocksScratch;
#if PLATFORM_CHUNK_LOCAL_DECORATION
	std::vector<byte_t> metadataScratch;
#endif

	TerrainNoiseBuffer field_4180_q;
	TerrainNoiseBuffer stoneNoise;

	MapGenBase *caveGenerator;
	MapGenBase *ravineGenerator;
	MapGenMineshaft *mineshaftGenerator;
	MapGenVillage *villageGenerator;
	MapGenStronghold *strongholdGenerator;

	std::vector<BiomeGenBase *> biomesForGeneration;
#if PLATFORM_USE_HEIGHTMAP_TERRAIN
	std::vector<BiomeGenBase *> liteBiomeHalo;
	std::vector<LiteTerrain::BiomeBlendSample> liteBiomeSamples;
	byte_t liteColumnTop[256] = {};
	byte_t liteTerrainHeight[256] = {};
#if defined(DSI_PLATFORM)
	// The column's surface-detail noise in 16.16 (heightmapColumns()):
	// replaceBlocksForBiomeHeightmap() works its dirt depth from it in integers.
	std::int32_t liteDetailQ16[256] = {};
#endif
	// The blended biome shape at the 5x5 lattice points of the chunk being
	// generated: written by heightmapPrepareBlend(), read by heightmapColumns().
	LiteTerrain::BiomeShape liteLatticeShape[5][5];
#if PLATFORM_DSI
	// liteLatticeShape in 16.16 (baseHeight, heightVariation), converted once
	// per chunk by heightmapPrepareBlend() for heightmapColumns().
	std::int32_t liteLatticeQ16[5][5][2] = {};
#endif
#endif

	TerrainNoiseBuffer field_4185_d;
	TerrainNoiseBuffer field_4184_e;
	TerrainNoiseBuffer field_4183_f;
	TerrainNoiseBuffer field_4182_g;
	TerrainNoiseBuffer field_4181_h;
	std::vector<float> biomeWeights;
#if PLATFORM_FAST_BIOME_BLEND
	std::vector<float> biomeInverseHeightDenominators;
#endif
	int_t field_914_i[32][32];

	BiomeNoiseBuffer generatedTemperatures;

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	enum class GenerationStage
	{
		BaseTerrain,
#if PLATFORM_USE_HEIGHTMAP_TERRAIN
		// BaseTerrain split in pieces small enough to share a frame with its
		// normal work -- see ChunkProviderGenerateLite.cpp.
		TerrainBlend,
		TerrainColumns,
#endif
#if PLATFORM_RUNTIME_JAVA_TERRAIN
		// Java worlds: the density octaves, then the block fill a cell row a step.
		JavaDepth,
		JavaDensity,
		JavaFill,
		// The 16x16 biome area, through the whole GenLayer chain, into the
		// biome cache, a step ahead of the surface pass that reads it.
		JavaBiomes,
#endif
		BiomeReplace,
		Caves,
		Ravines,
		Structures,
#if PLATFORM_CHUNK_LOCAL_DECORATION
		Decorate,
#endif
		BuildChunk,
		Skylight,
		Done
	};

	struct GenerationTask
	{
		bool active = false;
		int_t chunkX = 0;
		int_t chunkZ = 0;
		GenerationStage stage = GenerationStage::BaseTerrain;
		// Position within the current stage's MapGenBase source sweep. Reset when
		// a sweep stage is entered; see MapGenBase::generateRange.
		int_t sourceCursor = 0;
		std::vector<byte_t> blocks;
#if PLATFORM_CHUNK_LOCAL_DECORATION
		std::vector<byte_t> metadata;
		// Decorate-stage resume state. The vegetation pass can take many
		// advanceDecoration() calls for a single chunk (trees, grass, ores...);
		// these let decorateChunkLocalStep() pause mid-pass and continue on
		// the next scheduled call instead of running the whole pass in one
		// shot. See ChunkProviderGenerateDecorateLocal.cpp.
		bool decorateVegetationActive = false;
		Random decorateRandom{0};
		std::vector<StructureBoundingBox> decorateStructureBounds;
#endif
		byte_t biomeIds[256] = {};
		Chunk *chunk = nullptr;
	};

	GenerationTask generationTask;
#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	void ntrSyncScratch(byte_t *&blocks, byte_t *&metadata);
	void ntrReleaseSyncScratch();
#endif
	// Set by the synchronous provideChunk() while a generation task is in
	// flight: it reuses the members the first stages of a task keep their
	// results in (biomes, temperatures, stone noise, terrain height, the
	// noise preparation, the RNG), so a task caught between those stages
	// restarts from BaseTerrain instead of finishing on the other chunk's data.
	bool generationSharedStateClobbered = false;
#endif

#if PLATFORM_INCREMENTAL_POPULATE
	enum class PopulateStage
	{
		Structures,
		WaterLake,
		LavaLake,
		Dungeons,
		BiomeDecoration,
		BiomeDecorationExtras,
		Spawning,
		Snow,
		Done
	};

	struct PopulateTask
	{
		bool active = false;
		int_t chunkX = 0;
		int_t chunkZ = 0;
		int_t blockX = 0;
		int_t blockZ = 0;
		BiomeGenBase *biome = nullptr;
		bool villageGenerated = false;
		bool decorationStarted = false;
		Random random{0};
		PopulateStage stage = PopulateStage::Structures;
		int_t index = 0;
		long long totalNs = 0;
#if defined(DSI_BETA_TERRAIN)
		int_t betaStage = 0;
		int_t betaCount = 0;
		std::uint8_t betaBiome = 0;
#endif
	};

#if defined(DSI_BETA_TERRAIN)
	bool advanceBetaPopulateTask();
#endif

	void beginPopulateTask(int_t i, int_t j);
	bool advancePopulateTask();
	void finishPopulateTask();
	PopulateTask populateTask;
#endif
};
