#include "WorldChunkManager.h"

#include "BiomeCache.h"
#include "BiomeGenBase.h"
#include "ChunkCoordIntPair.h"
#include "ChunkPosition.h"
#include "GenLayer.h"
#include "IntCache.h"
// Complete type required here: the unique_ptr members of the fast biome source are
// destroyed by this file's ~WorldChunkManager.
#include "NoiseGeneratorOctaves.h"
#include "World.h"
#include "WorldInfo.h"
#include "WorldType.h"
#include "WorldGenProfile.h"
#include "java/Arithmetic.h"
#include "java/Random.h"

#include <algorithm>
#include <typeinfo>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace
{
bool containsBiome(const std::vector<BiomeGenBase *> &biomes, BiomeGenBase *biome)
{
    return std::find(biomes.begin(), biomes.end(), biome) != biomes.end();
}

// Which biome ids (as biomeFromId() maps them) are in the list, one bit
// each: the per-cell test of the area searches below was a std::find over
// the list (strongholds allow a dozen biomes) for every cell.
struct AllowedBiomeIds
{
    std::uint32_t bits[8] = {};
    bool outOfRangeAllowed = false; // out-of-range ids map to the ocean (biomeFromId())
    explicit AllowedBiomeIds(const std::vector<BiomeGenBase *> &allowed)
    {
        // Ids with no biome registered also map to the ocean: worked out once.
        static std::uint32_t s_unregistered[8];
        static bool s_unregisteredReady = false;
        if (!s_unregisteredReady)
        {
            for (int_t id = 0; id < 256; ++id)
                if (BiomeGenBase::biomeList[id] == nullptr)
                    s_unregistered[id >> 5] |= 1u << (id & 31);
            s_unregisteredReady = true;
        }
        for (BiomeGenBase *biome : allowed)
        {
            if (biome == nullptr)
                continue;
            const int_t id = biome->biomeID;
            if (id >= 0 && id < 256 && BiomeGenBase::biomeList[id] == biome)
                bits[id >> 5] |= 1u << (id & 31);
            if (biome == BiomeGenBase::ocean)
            {
                outOfRangeAllowed = true;
                for (int w = 0; w < 8; ++w)
                    bits[w] |= s_unregistered[w];
            }
        }
    }
    bool has(int_t id) const
    {
        return (id >= 0 && id < 256) ? ((bits[id >> 5] >> (id & 31)) & 1u) != 0u : outOfRangeAllowed;
    }
};

BiomeGenBase *biomeFromId(int_t id)
{
    if (id < 0 || id >= BiomeGenBase::BIOME_REGISTRY_SIZE || BiomeGenBase::biomeList[id] == nullptr)
        return BiomeGenBase::ocean;
    return BiomeGenBase::biomeList[id];
}

void requireLayerArea(const GenLayer::IntArray &ids, int_t count)
{
    if (ids.size() < static_cast<std::size_t>(count))
        throw std::length_error("WorldChunkManager: GenLayer returned undersized biome area");
}
}

WorldChunkManager::WorldChunkManager()
    : biomeCache125(std::make_unique<BiomeCache>(this))
{
    biomesToSpawnIn = {
        BiomeGenBase::forest,
        BiomeGenBase::plains,
        BiomeGenBase::taiga,
        BiomeGenBase::taigaHills,
        BiomeGenBase::forestHills,
        BiomeGenBase::jungle,
        BiomeGenBase::jungleHills
    };
}

WorldChunkManager::WorldChunkManager(long_t worldSeed, WorldType *worldType)
    : WorldChunkManager()
{
    if (worldType == nullptr)
        worldType = WorldType::DEFAULT;
    const std::array<GenLayer::Ptr, 3> layers = GenLayer::func_48425_a(worldSeed, worldType);
    genBiomes = layers[0];
    biomeIndexLayer = layers[1];
#if PLATFORM_FAST_BIOME_SOURCE
    // The chain above is still constructed: findBiomePosition and the world-type
    // plumbing read it, and leaving it in place keeps the flag a one-line switch.
    // It is simply no longer walked per chunk -- except in Java 1.2.5 worlds
    // (WorldGenProfile), whose biomes are the GenLayer field itself.
    useFastSource = !WorldGenProfile::javaTerrain();
    if (useFastSource)
        initFastBiomeSource(worldSeed);
#endif
#if defined(DSI_BETA_TERRAIN)
    if (WorldGenProfile::betaTerrain())
        betaSource.reset(new BetaClimate::Source(worldSeed));
#endif
}

#if defined(DSI_BETA_TERRAIN)
// The climate biomes of the area as 1.2.5 ids, GenLayer's layout (index
// j * width + i for (x + i, z + j)); step 4 for the coarse (quarter) scale.
const std::vector<int_t> &WorldChunkManager::betaBiomeIdArea(int_t x, int_t z, int_t width, int_t height, int_t step)
{
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    betaBiomeIds.resize(count);
    if (step == 1)
    {
        betaScratch.resize(count);
        const BetaChunkMemo *memo = nullptr;
        if (width == 16 && height == 16)
            for (const BetaChunkMemo &m : betaMemo)
                if (m.valid && m.x == x && m.z == z)
                    memo = &m;
        if (memo != nullptr)
            std::copy(memo->biome, memo->biome + 256, betaScratch.begin());
        else
            betaSource->area(x, z, width, height, nullptr, nullptr, betaScratch.data());
        for (int_t i = 0; i < width; ++i)
            for (int_t j = 0; j < height; ++j)
                betaBiomeIds[static_cast<std::size_t>(j * width + i)] = BetaClimate::biomeId1_2_5(
                    static_cast<BetaClimate::Biome>(betaScratch[static_cast<std::size_t>(i * height + j)]));
    }
    else
    {
        for (int_t i = 0; i < width; ++i)
            for (int_t j = 0; j < height; ++j)
                betaBiomeIds[static_cast<std::size_t>(j * width + i)] = BetaClimate::biomeId1_2_5(
                    betaSource->biomeAt((x + i) * step, (z + j) * step));
    }
    return betaBiomeIds;
}

void WorldChunkManager::betaRememberChunk(int_t x, int_t z, const std::uint8_t *biome)
{
    BetaChunkMemo &m = betaMemo[betaMemoNext];
    betaMemoNext = (betaMemoNext + 1) & 3;
    m.x = x;
    m.z = z;
    std::copy(biome, biome + 256, m.biome);
    m.valid = true;
}
#endif

const std::vector<int_t> &WorldChunkManager::biomeIdArea(int_t x, int_t z, int_t width, int_t height)
{
#if defined(DSI_BETA_TERRAIN)
    if (betaSource)
        return betaBiomeIdArea(x, z, width, height, 1);
#endif
#if PLATFORM_FAST_BIOME_SOURCE
    if (useFastSource)
        return fastBiomeIdArea(x, z, width, height);
#endif
    return biomeIndexLayer->getInts(x, z, width, height);
}

const std::vector<int_t> &WorldChunkManager::coarseBiomeIdArea(int_t x, int_t z, int_t width, int_t height)
{
#if defined(DSI_BETA_TERRAIN)
    if (betaSource)
        return betaBiomeIdArea(x, z, width, height, 4);
#endif
#if PLATFORM_FAST_BIOME_SOURCE
    // The noise field has no separate coarse level, and giving the two different
    // sources would let decoration disagree with the terrain it decorates.
    if (useFastSource)
        return fastBiomeIdArea(x, z, width, height);
#endif
#if defined(DSI_PLATFORM)
    return tiledBiomeIdArea(*genBiomes, coarseTiles, kCoarseTileSize, coarseTileArea, x, z, width, height);
#else
    return genBiomes->getInts(x, z, width, height);
#endif
}

#if defined(DSI_PLATFORM)
bool WorldChunkManager::warmCoarseBiomeTile(int_t x, int_t z, int_t width, int_t height)
{
#if defined(DSI_BETA_TERRAIN)
    if (betaSource)
        return false;
#endif
#if PLATFORM_FAST_BIOME_SOURCE
    if (useFastSource)
        return false;
#endif
    if (!genBiomes)
        return false;
    const int_t firstTileX = JavaArithmetic::intShr(x, 3);
    const int_t firstTileZ = JavaArithmetic::intShr(z, 3);
    const int_t lastTileX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, width - 1), 3);
    const int_t lastTileZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, height - 1), 3);
    for (int_t tileZ = firstTileZ; tileZ <= lastTileZ; ++tileZ)
        for (int_t tileX = firstTileX; tileX <= lastTileX; ++tileX)
        {
            bool present = false;
            for (const BiomeTile &tile : coarseTiles)
                present |= tile.valid && tile.tileX == tileX && tile.tileZ == tileZ;
            if (!present)
            {
                // Fills exactly that tile (a one-cell area inside it).
                tiledBiomeIdArea(*genBiomes, coarseTiles, kCoarseTileSize, coarseTileArea,
                                 JavaArithmetic::intShl(tileX, 3), JavaArithmetic::intShl(tileZ, 3), 1, 1);
                return true;
            }
        }
    return false;
}

const std::vector<int_t> &WorldChunkManager::tiledBiomeIdArea(GenLayer &layer, BiomeTile *tiles, int_t tileSize,
                                                              std::vector<int_t> &out,
                                                              int_t x, int_t z, int_t width, int_t height)
{
    const int_t count = checkedBiomeAreaCount(width, height);
    if (out.size() < static_cast<std::size_t>(count))
        out.resize(static_cast<std::size_t>(count));
    const int_t shift = tileSize == 8 ? 3 : (tileSize == 16 ? 4 : 5);
    const int_t mask = tileSize - 1;
    const int_t firstTileX = JavaArithmetic::intShr(x, shift);
    const int_t firstTileZ = JavaArithmetic::intShr(z, shift);
    const int_t lastTileX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, width - 1), shift);
    const int_t lastTileZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, height - 1), shift);
    for (int_t tileZ = firstTileZ; tileZ <= lastTileZ; ++tileZ)
    {
        for (int_t tileX = firstTileX; tileX <= lastTileX; ++tileX)
        {
            BiomeTile *tile = nullptr;
            for (int i = 0; i < kBiomeTileSlots; ++i)
                if (tiles[i].valid && tiles[i].tileX == tileX && tiles[i].tileZ == tileZ)
                    tile = &tiles[i];
            if (tile == nullptr)
            {
                tile = &tiles[0];
                for (int i = 0; i < kBiomeTileSlots; ++i)
                {
                    if (!tiles[i].valid) { tile = &tiles[i]; break; }
                    if (tiles[i].lastUse < tile->lastUse) tile = &tiles[i];
                }
                IntCache::resetIntCache();
                const std::vector<int_t> &ids = layer.getInts(JavaArithmetic::intShl(tileX, shift),
                                                               JavaArithmetic::intShl(tileZ, shift), tileSize, tileSize);
                requireLayerArea(ids, tileSize * tileSize);
                tile->ids.resize(static_cast<std::size_t>(tileSize * tileSize));
                for (int_t i = 0; i < tileSize * tileSize; ++i)
                    tile->ids[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(ids[static_cast<std::size_t>(i)]);
                tile->tileX = tileX;
                tile->tileZ = tileZ;
                tile->valid = true;
            }
            tile->lastUse = ++biomeTileClock;

            // The part of the requested area inside this tile.
            const int_t tileOriginX = JavaArithmetic::intShl(tileX, shift);
            const int_t tileOriginZ = JavaArithmetic::intShl(tileZ, shift);
            const int_t fromX = std::max(x, tileOriginX);
            const int_t toX = std::min(JavaArithmetic::intAdd(x, width), JavaArithmetic::intAdd(tileOriginX, tileSize));
            const int_t fromZ = std::max(z, tileOriginZ);
            const int_t toZ = std::min(JavaArithmetic::intAdd(z, height), JavaArithmetic::intAdd(tileOriginZ, tileSize));
            for (int_t wz = fromZ; wz < toZ; ++wz)
            {
                const std::uint8_t *src = tile->ids.data() + ((wz & mask) << shift) + (fromX & mask);
                int_t *dst = out.data() + (wz - z) * width + (fromX - x);
                for (int_t n = 0; n < toX - fromX; ++n)
                    dst[n] = src[n];
            }
        }
    }
    return out;
}
#endif

WorldChunkManager::WorldChunkManager(World *world)
    : WorldChunkManager(world->getRandomSeed(),
                        world->getWorldInfo() != nullptr ? world->getWorldInfo()->getTerrainType() : WorldType::DEFAULT)
{
}

WorldChunkManager::~WorldChunkManager() = default;


int_t WorldChunkManager::checkedBiomeAreaCount(int_t width, int_t height)
{
    if (width < 0 || height < 0)
        throw std::length_error("WorldChunkManager: negative biome area dimension");

    const std::uint64_t area = static_cast<std::uint64_t>(width) *
                               static_cast<std::uint64_t>(height);
    if (area > static_cast<std::uint64_t>(std::numeric_limits<int_t>::max()))
        throw std::length_error("WorldChunkManager: biome area exceeds Java array range");
    return static_cast<int_t>(area);
}

std::vector<BiomeGenBase *> &WorldChunkManager::getBiomesToSpawnIn()
{
    return biomesToSpawnIn;
}

BiomeGenBase *WorldChunkManager::getBiomeGenAtChunkCoord(ChunkCoordIntPair *chunkCoord)
{
    const int_t x = JavaArithmetic::intShl(chunkCoord->chunkXPos, 4);
    const int_t z = JavaArithmetic::intShl(chunkCoord->chunkZPos, 4);
    return getBiomeGenAt(x, z);
}

BiomeGenBase *WorldChunkManager::getBiomeGenAt(int_t x, int_t z)
{
    if (!biomeIndexLayer)
        return BiomeGenBase::plains;
    return biomeCache125->getBiomeGenAt(x, z);
}

double WorldChunkManager::getTemperature(int_t x, int_t z)
{
    return static_cast<double>(getBiomeGenAt(x, z)->getFloatTemperature());
}

BiomeNoiseBuffer &WorldChunkManager::getRainfall(BiomeNoiseBuffer &values,
                                                  int_t x, int_t z, int_t width, int_t height)
{
    IntCache::resetIntCache();
    const int_t count = checkedBiomeAreaCount(width, height);
    if (values.size() < static_cast<std::size_t>(count))
        values.resize(static_cast<std::size_t>(count));

    if (!biomeIndexLayer)
    {
        std::fill(values.begin(), values.begin() + count, static_cast<biome_noise_real_t>(0.5f));
        return values;
    }

    const std::vector<int_t> &ids = biomeIdArea(x, z, width, height);
    requireLayerArea(ids, count);
    constexpr biome_noise_real_t inverseBiomeFixedPoint = static_cast<biome_noise_real_t>(1.0f / 65536.0f);
    for (int_t i = 0; i < count; ++i)
    {
        biome_noise_real_t rainfall = static_cast<biome_noise_real_t>(biomeFromId(ids[i])->getIntRainfall()) * inverseBiomeFixedPoint;
        if (rainfall > 1.0f)
            rainfall = 1.0f;
        values[i] = rainfall;
    }
    return values;
}

float WorldChunkManager::getTemperatureAtHeight(float temperatureValue, int_t)
{
    return temperatureValue;
}

BiomeNoiseBuffer &WorldChunkManager::getTemperatures(BiomeNoiseBuffer &values,
                                                      int_t x, int_t z, int_t width, int_t height)
{
    IntCache::resetIntCache();
    const int_t count = checkedBiomeAreaCount(width, height);
    if (values.size() < static_cast<std::size_t>(count))
        values.resize(static_cast<std::size_t>(count));

    if (!biomeIndexLayer)
    {
        std::fill(values.begin(), values.begin() + count, static_cast<biome_noise_real_t>(0.5f));
        return values;
    }

    const std::vector<int_t> &ids = biomeIdArea(x, z, width, height);
    requireLayerArea(ids, count);
    constexpr biome_noise_real_t inverseBiomeFixedPoint = static_cast<biome_noise_real_t>(1.0f / 65536.0f);
    for (int_t i = 0; i < count; ++i)
    {
        biome_noise_real_t temp = static_cast<biome_noise_real_t>(biomeFromId(ids[i])->getIntTemperature()) * inverseBiomeFixedPoint;
        if (temp > 1.0f)
            temp = 1.0f;
        values[i] = temp;
    }
    return values;
}

std::vector<BiomeGenBase *> &WorldChunkManager::getBiomesForGeneration(std::vector<BiomeGenBase *> &values,
                                                                        int_t x, int_t z,
                                                                        int_t width, int_t height)
{
    IntCache::resetIntCache();
    const int_t count = checkedBiomeAreaCount(width, height);
    if (values.size() < static_cast<std::size_t>(count))
        values.resize(static_cast<std::size_t>(count));

    if (!genBiomes)
    {
        std::fill(values.begin(), values.begin() + count, BiomeGenBase::plains);
        return values;
    }

    const std::vector<int_t> &ids = coarseBiomeIdArea(x, z, width, height);
    requireLayerArea(ids, count);
    for (int_t i = 0; i < count; ++i)
        values[i] = biomeFromId(ids[i]);
    return values;
}

std::vector<BiomeGenBase *> &WorldChunkManager::loadBlockGeneratorData(std::vector<BiomeGenBase *> &values,
                                                                        int_t x, int_t z,
                                                                        int_t width, int_t height)
{
    const int_t count = checkedBiomeAreaCount(width, height);
    if (values.size() < static_cast<std::size_t>(count))
        values.resize(static_cast<std::size_t>(count));
    getBiomeGenAt(values, x, z, width, height, true);
    return values;
}

std::vector<BiomeGenBase *> &WorldChunkManager::getBiomeGenAt(std::vector<BiomeGenBase *> &values,
                                                               int_t x, int_t z,
                                                               int_t width, int_t height,
                                                               bool useCache)
{
    IntCache::resetIntCache();
    const int_t count = checkedBiomeAreaCount(width, height);
    if (values.size() < static_cast<std::size_t>(count))
        values.resize(static_cast<std::size_t>(count));

    if (!biomeIndexLayer)
    {
        std::fill(values.begin(), values.begin() + count, BiomeGenBase::plains);
        return values;
    }

    if (useCache && width == 16 && height == 16 && (x & 15) == 0 && (z & 15) == 0)
    {
        const std::vector<BiomeGenBase *> &cached = biomeCache125->getCachedBiomes(x, z);
        if (cached.size() < static_cast<std::size_t>(count))
            throw std::length_error("WorldChunkManager: cached biome area is undersized");
        std::copy_n(cached.begin(), count, values.begin());
        return values;
    }

    const std::vector<int_t> &ids = biomeIdArea(x, z, width, height);
    requireLayerArea(ids, count);
    for (int_t i = 0; i < count; ++i)
        values[i] = biomeFromId(ids[i]);
    return values;
}

bool WorldChunkManager::areBiomesViable(int_t x, int_t z, int_t radius,
                                         const std::vector<BiomeGenBase *> &allowedBiomes)
{
    IntCache::resetIntCache();
    const int_t minX = JavaArithmetic::intShr(JavaArithmetic::intSub(x, radius), 2);
    const int_t minZ = JavaArithmetic::intShr(JavaArithmetic::intSub(z, radius), 2);
    const int_t maxX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, radius), 2);
    const int_t maxZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, radius), 2);
    const int_t width = JavaArithmetic::intAdd(JavaArithmetic::intSub(maxX, minX), 1);
    const int_t height = JavaArithmetic::intAdd(JavaArithmetic::intSub(maxZ, minZ), 1);

    const int_t count = checkedBiomeAreaCount(width, height);
    const std::vector<int_t> &ids = coarseBiomeIdArea(minX, minZ, width, height);
    requireLayerArea(ids, count);
    const AllowedBiomeIds allowed(allowedBiomes);
    for (int_t i = 0; i < count; ++i)
        if (!allowed.has(ids[i]))
            return false;
    return true;
}

ChunkPosition *WorldChunkManager::findBiomePosition(int_t x, int_t z, int_t radius,
                                                     const std::vector<BiomeGenBase *> &allowedBiomes,
                                                     Random &random)
{
    IntCache::resetIntCache();
    const int_t minX = JavaArithmetic::intShr(JavaArithmetic::intSub(x, radius), 2);
    const int_t minZ = JavaArithmetic::intShr(JavaArithmetic::intSub(z, radius), 2);
    const int_t maxX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, radius), 2);
    const int_t maxZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, radius), 2);
    const int_t width = JavaArithmetic::intAdd(JavaArithmetic::intSub(maxX, minX), 1);
    const int_t height = JavaArithmetic::intAdd(JavaArithmetic::intSub(maxZ, minZ), 1);
    const int_t count = checkedBiomeAreaCount(width, height);
    const std::vector<int_t> &ids = coarseBiomeIdArea(minX, minZ, width, height);
    requireLayerArea(ids, count);

    ChunkPosition *position = nullptr;
    int_t matches = 0;
    const AllowedBiomeIds allowed(allowedBiomes);
    // index % width and index / width kept as running counters (a library
    // division each on the ARM9).
    int_t column = 0, row = 0;
    for (int_t index = 0; index < count; ++index)
    {
        if (allowed.has(ids[index]) && (position == nullptr || random.nextInt(JavaArithmetic::intAdd(matches, 1)) == 0))
        {
            const int_t blockX = JavaArithmetic::intShl(JavaArithmetic::intAdd(minX, column), 2);
            const int_t blockZ = JavaArithmetic::intShl(JavaArithmetic::intAdd(minZ, row), 2);
            delete position;
            position = new ChunkPosition(blockX, 0, blockZ);
            matches = JavaArithmetic::intAdd(matches, 1);
        }
        if (++column == width)
        {
            column = 0;
            ++row;
        }
    }
    return position;
}

void WorldChunkManager::fillBiomeCacheBlock(BiomeNoiseBuffer &temperatures, BiomeNoiseBuffer &rainfall,
                                            std::vector<BiomeGenBase *> &biomes, int_t x, int_t z)
{
    constexpr int_t kCount = 256;
    // A subclass (the Nether's) answers the three with its own overrides.
    if (typeid(*this) != typeid(WorldChunkManager) || !biomeIndexLayer)
    {
        getTemperatures(temperatures, x, z, 16, 16);
        getRainfall(rainfall, x, z, 16, 16);
        getBiomeGenAt(biomes, x, z, 16, 16, false);
        return;
    }

    // The three used to walk the biome layers once each over the same area.
    // The layers are deterministic per position, so one walk gives every
    // value they gave -- in a Java 1.2.5 world, where the walk is the whole
    // GenLayer chain down to the Voronoi zoom, that walk was most of a
    // chunk's 115-125 ms "BiomeReplace" step (log bd981759).
    IntCache::resetIntCache();
    const std::vector<int_t> &ids = biomeIdArea(x, z, 16, 16);
    requireLayerArea(ids, kCount);
    if (temperatures.size() < static_cast<std::size_t>(kCount))
        temperatures.resize(kCount);
    if (rainfall.size() < static_cast<std::size_t>(kCount))
        rainfall.resize(kCount);
    if (biomes.size() < static_cast<std::size_t>(kCount))
        biomes.resize(kCount);
    constexpr biome_noise_real_t inverseBiomeFixedPoint = static_cast<biome_noise_real_t>(1.0f / 65536.0f);
    for (int_t i = 0; i < kCount; ++i)
    {
        BiomeGenBase *biome = biomeFromId(ids[i]);
        biome_noise_real_t temp = static_cast<biome_noise_real_t>(biome->getIntTemperature()) * inverseBiomeFixedPoint;
        if (temp > 1.0f)
            temp = 1.0f;
        temperatures[i] = temp;
        biome_noise_real_t rain = static_cast<biome_noise_real_t>(biome->getIntRainfall()) * inverseBiomeFixedPoint;
        if (rain > 1.0f)
            rain = 1.0f;
        rainfall[i] = rain;
        biomes[i] = biome;
    }
}

std::size_t WorldChunkManager::biomeCacheBlockCount() const
{
    return biomeCache125 != nullptr ? biomeCache125->blockCount() : 0u;
}

void WorldChunkManager::cleanupCache()
{
    biomeCache125->cleanupCache();
}

std::vector<BiomeGenBase *> &WorldChunkManager::getBiomeBlock(int_t x, int_t z, int_t width, int_t height)
{
    const int_t count = checkedBiomeAreaCount(width, height);
    if (biomeBuffer.size() < static_cast<std::size_t>(count))
        biomeBuffer.resize(static_cast<std::size_t>(count));
    getBiomeGenAt(biomeBuffer, x, z, width, height, true);

    getTemperatures(temperature, x, z, width, height);
    getRainfall(humidity, x, z, width, height);
    return biomeBuffer;
}
