#include "BiomeCacheBlock.h"

#include "BiomeCache.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"

BiomeCacheBlock::BiomeCacheBlock(BiomeCache *cache, int_t chunkX, int_t chunkZ)
    : temperatureValues(256, 0.0f),
      rainfallValues(256, 0.0f),
      biomes(256, nullptr),
      xPosition(chunkX),
      zPosition(chunkZ),
      lastAccessTime(0),
      biomeCache(cache)
{
    WorldChunkManager *manager = biomeCache->getChunkManager();
    manager->fillBiomeCacheBlock(temperatureValues, rainfallValues, biomes,
                                 JavaArithmetic::intShl(chunkX, 4), JavaArithmetic::intShl(chunkZ, 4));
#if defined(DSI_NTR_BUILD)
    // Plain DS: nothing reads a cached block's temperature/rainfall back (only
    // its biomes), and each is 1 KB of floats per block -- ~40 KB with the
    // ~20 blocks a 3x3 area keeps cached (heap profile of log 8b287ddc).
    BiomeNoiseBuffer().swap(temperatureValues);
    BiomeNoiseBuffer().swap(rainfallValues);
#endif
}

BiomeGenBase *BiomeCacheBlock::getBiomeGenAt(int_t x, int_t z) const
{
    return biomes[static_cast<std::size_t>((x & 15) | ((z & 15) << 4))];
}
