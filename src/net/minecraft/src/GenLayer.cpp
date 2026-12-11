#include "GenLayer.h"

#include <cstdint>

#include "GenLayerAddIsland.h"
#include "GenLayerAddMushroomIsland.h"
#include "GenLayerAddSnow.h"
#include "GenLayerBiome.h"
#include "GenLayerFuzzyZoom.h"
#include "GenLayerHills.h"
#include "GenLayerIsland.h"
#include "GenLayerRiver.h"
#include "GenLayerRiverInit.h"
#include "GenLayerRiverMix.h"
#include "GenLayerShore.h"
#include "GenLayerSmooth.h"
#include "GenLayerSwampRivers.h"
#include "GenLayerVoronoiZoom.h"
#include "GenLayerZoom.h"
#include "WorldType.h"
#include "java/Arithmetic.h"

namespace
{
constexpr long_t GEN_LAYER_MULTIPLIER = 6364136223846793005LL;
constexpr long_t GEN_LAYER_ADDEND = 1442695040888963407LL;
}

long_t GenLayer::mixSeed(long_t seed, long_t addend)
{
    const long_t multiplied = JavaArithmetic::longMul(seed, GEN_LAYER_MULTIPLIER);
    const long_t factor = JavaArithmetic::longAdd(multiplied, GEN_LAYER_ADDEND);
    return JavaArithmetic::longAdd(JavaArithmetic::longMul(seed, factor), addend);
}

GenLayer::GenLayer(long_t seed)
    : worldGenSeed(0),
      chunkSeed(0),
      baseSeed(seed)
{
    baseSeed = mixSeed(baseSeed, seed);
    baseSeed = mixSeed(baseSeed, seed);
    baseSeed = mixSeed(baseSeed, seed);
}

void GenLayer::initWorldGenSeed(long_t worldSeedValue)
{
    worldGenSeed = worldSeedValue;
    if (parent)
        parent->initWorldGenSeed(worldSeedValue);

    worldGenSeed = mixSeed(worldGenSeed, baseSeed);
    worldGenSeed = mixSeed(worldGenSeed, baseSeed);
    worldGenSeed = mixSeed(worldGenSeed, baseSeed);
    chunkSeedBase = mixSeed(worldGenSeed, 0);
}

void GenLayer::computeChunkSeed()
{
    seedPending = false;
    const long_t x = pendingX, z = pendingZ;
    // mixSeed(worldGenSeed, x) == mixSeed(worldGenSeed, 0) + x: its products
    // depend on the layer's seed only, so they are taken once per world.
    chunkSeed = JavaArithmetic::longAdd(chunkSeedBase, x);
    chunkSeed = mixSeedInline(chunkSeed, z);
    chunkSeed = mixSeedInline(chunkSeed, x);
    chunkSeed = mixSeedInline(chunkSeed, z);
}

#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)
int_t GenLayer::nextIntSlow(int_t bound)
#else
int_t GenLayer::nextInt(int_t bound)
#endif
{
    if (seedPending)
        computeChunkSeed();
    const long_t shifted = JavaArithmetic::longShr(chunkSeed, 24);
#if defined(DSI_PLATFORM)
    // Java's (int)(shifted % bound), made non-negative, is shifted mod bound.
    // shifted is a 40-bit value; the 64-bit `%` was a library division on the
    // ARM9 (no divide instruction) for every random number of every biome
    // layer cell. A power of two is a mask; any other bound below 2^16 is
    // reduced from the two 32-bit halves of |shifted| with 32-bit remainders.
    int_t value;
    if (bound > 0 && (bound & (bound - 1)) == 0)
    {
        value = static_cast<int_t>(static_cast<std::uint32_t>(static_cast<ulong_t>(shifted)) &
                                   static_cast<std::uint32_t>(bound - 1));
    }
    else if (bound > 0 && bound < (1 << 24))
    {
        const std::uint32_t b = static_cast<std::uint32_t>(bound);
        const bool negative = shifted < 0;
        const ulong_t magnitude = negative ? static_cast<ulong_t>(-shifted) : static_cast<ulong_t>(shifted);
        // shifted is chunkSeed >> 24: |shifted| <= 2^39, so hi <= 128 and
        // hi * (2^32 mod b) + (lo mod b) < 2^32 for any b below 2^24 -- two
        // 32-bit remainders (was five), with 2^32 mod b kept per bound.
        const std::uint32_t hi = static_cast<std::uint32_t>(magnitude >> 32);
        const std::uint32_t lo = static_cast<std::uint32_t>(magnitude);
        static std::uint32_t cachedBound = 0, cachedPow32 = 0, cachedRecip = 0;
        if (b != cachedBound)
        {
            // 2^32 mod b, as ((2^32 - 1) mod b + 1) mod b.
            cachedPow32 = (0xFFFFFFFFu % b + 1u) % b;
            cachedRecip = 0xFFFFFFFFu / b;
            cachedBound = b;
        }
        // a mod b by the reciprocal: q = (a * floor((2^32 - 1) / b)) >> 32
        // is floor(a / b) or one less, so a - q * b is the remainder or the
        // remainder plus b -- one multiply-high and a compare instead of a
        // library division (two of them per draw were a quarter of a Java
        // world's biome layers).
        const std::uint32_t recip = cachedRecip;
        auto mod = [b, recip](std::uint32_t a) -> std::uint32_t
        {
            const std::uint32_t q = static_cast<std::uint32_t>((static_cast<std::uint64_t>(a) * recip) >> 32);
            std::uint32_t rem = a - q * b;
            if (rem >= b)
                rem -= b;
            return rem;
        };
        const std::uint32_t loMod = mod(lo);
        const std::uint32_t r = hi != 0u ? mod(hi * cachedPow32 + loMod) : loMod;
        value = static_cast<int_t>(negative && r != 0u ? b - r : r);
    }
    else
    {
        value = static_cast<int_t>(shifted % static_cast<long_t>(bound));
        if (value < 0)
            value += bound;
    }
#else
    int_t value = static_cast<int_t>(shifted % static_cast<long_t>(bound));
    if (value < 0)
        value += bound;
#endif

    chunkSeed = mixSeed(chunkSeed, worldGenSeed);
    return value;
}

std::array<GenLayer::Ptr, 3> GenLayer::func_48425_a(long_t worldSeed, WorldType *worldType)
{
    Ptr layer = std::make_shared<GenLayerIsland>(1LL);
    layer = std::make_shared<GenLayerFuzzyZoom>(2000LL, layer);
    layer = std::make_shared<GenLayerAddIsland>(1LL, layer);
    layer = std::make_shared<GenLayerZoom>(2001LL, layer);
    layer = std::make_shared<GenLayerAddIsland>(2LL, layer);
    layer = std::make_shared<GenLayerAddSnow>(2LL, layer);
    layer = std::make_shared<GenLayerZoom>(2002LL, layer);
    layer = std::make_shared<GenLayerAddIsland>(3LL, layer);
    layer = std::make_shared<GenLayerZoom>(2003LL, layer);
    layer = std::make_shared<GenLayerAddIsland>(4LL, layer);
    Ptr mushroomLayer = std::make_shared<GenLayerAddMushroomIsland>(5LL, layer);

    constexpr int_t biomeSize = 4;

    Ptr riverLayer = GenLayerZoom::func_35515_a(1000LL, mushroomLayer, 0);
    riverLayer = std::make_shared<GenLayerRiverInit>(100LL, riverLayer);
    riverLayer = GenLayerZoom::func_35515_a(1000LL, riverLayer, biomeSize + 2);
    riverLayer = std::make_shared<GenLayerRiver>(1LL, riverLayer);
    riverLayer = std::make_shared<GenLayerSmooth>(1000LL, riverLayer);

    Ptr biomeLayer = GenLayerZoom::func_35515_a(1000LL, mushroomLayer, 0);
    biomeLayer = std::make_shared<GenLayerBiome>(200LL, biomeLayer, worldType);
    biomeLayer = GenLayerZoom::func_35515_a(1000LL, biomeLayer, 2);
    biomeLayer = std::make_shared<GenLayerHills>(1000LL, biomeLayer);

    for (int_t i = 0; i < biomeSize; ++i)
    {
        biomeLayer = std::make_shared<GenLayerZoom>(1000LL + i, biomeLayer);
        if (i == 0)
            biomeLayer = std::make_shared<GenLayerAddIsland>(3LL, biomeLayer);
        if (i == 1)
            biomeLayer = std::make_shared<GenLayerShore>(1000LL, biomeLayer);
        if (i == 1)
            biomeLayer = std::make_shared<GenLayerSwampRivers>(1000LL, biomeLayer);
    }

    biomeLayer = std::make_shared<GenLayerSmooth>(1000LL, biomeLayer);
    Ptr riverMix = std::make_shared<GenLayerRiverMix>(100LL, biomeLayer, riverLayer);
    Ptr voronoi = std::make_shared<GenLayerVoronoiZoom>(10LL, riverMix);
    riverMix->initWorldGenSeed(worldSeed);
    voronoi->initWorldGenSeed(worldSeed);

    return {riverMix, voronoi, riverMix};
}
