#include "BiomeGenForest.h"

#include <typeindex>

#include "platform/PlatformTuning.h"

#include "BiomeDecorator.h"
#include "EntityWolf.h"
#include "WorldGenBigTree.h"
#include "WorldGenForest.h"
#include "WorldGenTrees.h"

BiomeGenForest::BiomeGenForest()
{
    #if PLATFORM_DSI
    // Half the wolves (4 -> 2..3 a pack): DSI_WOLF_PACK_MIN/MAX.
    spawnableCreatureList.push_back(SpawnListEntry(std::type_index(typeid(EntityWolf)), 5, DSI_WOLF_PACK_MIN, DSI_WOLF_PACK_MAX));
#else
    spawnableCreatureList.push_back(SpawnListEntry(std::type_index(typeid(EntityWolf)), 5, 4, 4));
#endif
    biomeDecorator->treesPerChunk = 10;
    biomeDecorator->grassPerChunk = 2;
}

WorldGenerator *BiomeGenForest::getRandomWorldGenForTrees(Random &random)
{
    if (random.nextInt(5) == 0)
        return worldGenForest;
    if (random.nextInt(10) == 0)
        return worldGenBigTree;
    return worldGenTrees;
}
