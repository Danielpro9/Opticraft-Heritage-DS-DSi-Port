#pragma once

#include <cstdint>

#include <memory>
#include <vector>

#include "NoiseBuffer.h"
#include "platform/PlatformTuning.h"
#include "java/Type.h"
#if defined(DSI_BETA_TERRAIN)
#include "dsi/world/BetaClimate.h"
#endif

class BiomeCache;
class BiomeGenBase;
class ChunkCoordIntPair;
class ChunkPosition;
class GenLayer;
class NoiseGeneratorOctaves;
class Random;
class World;
class WorldType;

// net.minecraft.src.WorldChunkManager
class WorldChunkManager
{
public:
    WorldChunkManager();
    WorldChunkManager(long_t worldSeed, WorldType *worldType);
    explicit WorldChunkManager(World *world);
    virtual ~WorldChunkManager();

    virtual std::vector<BiomeGenBase *> &getBiomesToSpawnIn();
    virtual BiomeGenBase *getBiomeGenAtChunkCoord(ChunkCoordIntPair *chunkCoord);
    virtual BiomeGenBase *getBiomeGenAt(int_t x, int_t z);
    virtual double getTemperature(int_t x, int_t z);

    virtual BiomeNoiseBuffer &getRainfall(BiomeNoiseBuffer &values,
                                           int_t x, int_t z, int_t width, int_t height);
    virtual float getTemperatureAtHeight(float temperatureValue, int_t y);
    virtual BiomeNoiseBuffer &getTemperatures(BiomeNoiseBuffer &values,
                                               int_t x, int_t z, int_t width, int_t height);

    virtual std::vector<BiomeGenBase *> &getBiomesForGeneration(std::vector<BiomeGenBase *> &values,
                                                                 int_t x, int_t z, int_t width, int_t height);
    virtual std::vector<BiomeGenBase *> &loadBlockGeneratorData(std::vector<BiomeGenBase *> &values,
                                                                 int_t x, int_t z, int_t width, int_t height);
    virtual std::vector<BiomeGenBase *> &getBiomeGenAt(std::vector<BiomeGenBase *> &values,
                                                        int_t x, int_t z, int_t width, int_t height,
                                                        bool useCache);

    virtual bool areBiomesViable(int_t x, int_t z, int_t radius,
                                  const std::vector<BiomeGenBase *> &allowedBiomes);
    virtual ChunkPosition *findBiomePosition(int_t x, int_t z, int_t radius,
                                              const std::vector<BiomeGenBase *> &allowedBiomes,
                                              Random &random);
    virtual void cleanupCache();
    std::size_t biomeCacheBlockCount() const;

    // A biome cache block's three arrays for the 16x16 area at (x, z): what
    // getTemperatures(), getRainfall() and getBiomeGenAt(..., false) give,
    // from one walk of the biome layers instead of three.
#if defined(DSI_PLATFORM)
    // Walks the biome layers for one coarse tile the area (in coarse cells)
    // needs and does not have yet: true when it did (a generation step's
    // worth of work), false when the area is ready.
    bool warmCoarseBiomeTile(int_t x, int_t z, int_t width, int_t height);
#endif
    void fillBiomeCacheBlock(BiomeNoiseBuffer &temperatures, BiomeNoiseBuffer &rainfall,
                             std::vector<BiomeGenBase *> &biomes, int_t x, int_t z);

    // Compatibility API used by Beta renderer color paths while those callers
    // are migrated to direct 1.2.5 biome temperature/rainfall lookups.
    virtual std::vector<BiomeGenBase *> &getBiomeBlock(int_t x, int_t z, int_t width, int_t height);

    BiomeNoiseBuffer temperature;
    BiomeNoiseBuffer humidity;

protected:
    static int_t checkedBiomeAreaCount(int_t width, int_t height);

    // Single point where a biome id area is produced. Every biome-derived value in
    // this class -- id, temperature, rainfall -- reads through one of these two,
    // so a replacement source only has to satisfy them. Both return GenLayer's
    // layout: index = j * width + i is the biome at (x + i, z + j).
    //
    // The coarse form backs the callers that used genBiomes (the pre-Voronoi
    // layer): generation-time biome lookups and the structure/spawn searches.
    const std::vector<int_t> &biomeIdArea(int_t x, int_t z, int_t width, int_t height);
    const std::vector<int_t> &coarseBiomeIdArea(int_t x, int_t z, int_t width, int_t height);

#if defined(DSI_BETA_TERRAIN)
    // Beta 1.7.3 worlds (WorldGenProfile::kBeta): the climate fields
    // (dsi/world/BetaClimate.h) instead of the GenLayer chain, as 1.2.5 ids.
    std::unique_ptr<BetaClimate::Source> betaSource;
    std::vector<int_t> betaBiomeIds;
    std::vector<std::uint8_t> betaScratch;
    const std::vector<int_t> &betaBiomeIdArea(int_t x, int_t z, int_t width, int_t height, int_t step);
    // The Beta biomes of the last chunks the generator worked out (it needs
    // them anyway): the biome cache reads a chunk's block back from here
    // instead of sampling the climate again.
    struct BetaChunkMemo { int_t x = 0, z = 0; bool valid = false; std::uint8_t biome[256]; };
    BetaChunkMemo betaMemo[4];
    int_t betaMemoNext = 0;
public:
    // biome: the chunk's 16x16 Beta biomes from (x, z), BetaClimate's layout.
    void betaRememberChunk(int_t x, int_t z, const std::uint8_t *biome);
    // The world's Beta climate (null outside Beta worlds).
    const BetaClimate::Source *betaClimate() const { return betaSource.get(); }
protected:
#endif
#if PLATFORM_FAST_BIOME_SOURCE
    // Off in Java 1.2.5 worlds (WorldGenProfile): the GenLayer chain is read.
    bool useFastSource = false;
    // WorldChunkManagerFast.cpp
    void initFastBiomeSource(long_t worldSeed);
    const std::vector<int_t> &fastBiomeIdArea(int_t x, int_t z, int_t width, int_t height);

    std::unique_ptr<NoiseGeneratorOctaves> fastContinentNoise;
    std::unique_ptr<NoiseGeneratorOctaves> fastTemperatureNoise;
    std::unique_ptr<NoiseGeneratorOctaves> fastHumidityNoise;
    TerrainNoiseBuffer fastContinentField;
    TerrainNoiseBuffer fastTemperatureField;
    TerrainNoiseBuffer fastHumidityField;
    std::vector<int_t> fastBiomeIds;
    std::vector<int_t> fastCoarseBiomeIds;
    // The area fastBiomeIds currently holds. A biome cache block asks for the same
    // 16x16 three times (temperature, rainfall, biomes), and the generator asks
    // for it again just before; the field is a pure function of the seed.
    int_t fastMemoX = 0, fastMemoZ = 0, fastMemoWidth = 0, fastMemoHeight = 0;
    bool fastMemoValid = false;
#endif

    std::shared_ptr<GenLayer> genBiomes;
    std::shared_ptr<GenLayer> biomeIndexLayer;

#if defined(DSI_PLATFORM)
    // The GenLayer chain's output at a position does not depend on the area it
    // is asked for (Java's own biome cache relies on it), so on the DSi the
    // chain is walked for aligned tiles, kept, and areas are cut out of them:
    // neighbouring chunks' windows overlap, and every walk pays the chain's
    // margins again. Same ids, bit for bit.
    struct BiomeTile
    {
        int_t tileX = 0, tileZ = 0;
        unsigned lastUse = 0;
        bool valid = false;
        std::vector<std::uint8_t> ids;
    };
    // 8x8 coarse cells (2x2 chunks) a tile: one tile is about one chunk's
    // old 10x10 walk, and a chunk now needs a quarter of a new one on average.
    // A village start asks areBiomesViable() once per road and house, at
    // random places up to 112 blocks from its centre (StructureVillagePieces
    // picks the next pending piece at random): 7x7 tiles and more. With 12
    // slots every call missed and walked the whole GenLayer chain again --
    // one Java village start took 1.97 s on the DSi (log 70b4d074). 81 slots
    // hold a whole village's area; the plain DS has no GenLayer terrain and
    // never fills one (only the slot headers cost memory there).
#ifdef DSI_NTR_BUILD
    static constexpr int kBiomeTileSlots = 4;
#else
    static constexpr int kBiomeTileSlots = 81;
#endif
    static constexpr int_t kCoarseTileSize = 8;
    BiomeTile coarseTiles[kBiomeTileSlots];
    unsigned biomeTileClock = 0;
    std::vector<int_t> coarseTileArea;
    const std::vector<int_t> &tiledBiomeIdArea(GenLayer &layer, BiomeTile *tiles, int_t tileSize,
                                               std::vector<int_t> &out,
                                               int_t x, int_t z, int_t width, int_t height);
#endif
    std::unique_ptr<BiomeCache> biomeCache125;
    std::vector<BiomeGenBase *> biomesToSpawnIn;
    std::vector<BiomeGenBase *> biomeBuffer;
};
