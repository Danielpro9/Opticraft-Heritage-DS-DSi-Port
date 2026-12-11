#include "WorldGenFlowers.h"
#include "java/Arithmetic.h"

#include "Block.h"
#include "BlockFlower.h"
#include "World.h"
#include "platform/world/ChunkLocalDecorationTarget.h"
#include "platform/PlatformTuning.h"

WorldGenFlowers::WorldGenFlowers(int_t i)
{
	plantBlockId = i;
}

bool WorldGenFlowers::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
	// plantBlockId is fixed for the generator's lifetime; the cast was inside
	// the loop, once per attempt.
	BlockFlower *flower = dynamic_cast<BlockFlower *>(Block::blocksList[plantBlockId]);
#if PLATFORM_DSI
	// Every try is within 7 blocks of the chunk's centre (inside the
	// decoration's chunks) and 3 of j: when even the lowest block a try could
	// stand on is above all their terrain (populationFootprintTopY()), it is
	// air, where no flower or mushroom stays. Only the draws are taken, as
	// the loop below takes them (j is a random height: often in the sky).
	// Decorating one chunk's buffer, its highest block is the bound
	// (populationFootprintTopY() only knows the world's chunks).
	const ChunkLocalDecorationTarget *localTarget = world->chunkLocalDecorationTarget();
	// A reserved structure cell reads as stone: then the buffer's highest
	// block is not the highest a try can stand on.
	const int_t terrainTop = localTarget == nullptr ? world->populationFootprintTopY()
		: (localTarget->readsReservedCells() ? WorldHeight::MAX_Y : localTarget->highestNonAirY());
	if (JavaArithmetic::intSub(j, 4) > terrainTop)
	{
		for (int_t l = 0; l < PLATFORM_FLOWER_PLACEMENT_ATTEMPTS; l++)
		{
			random.nextIntOffset(i, 8);
			random.nextIntOffset(j, 4);
			random.nextIntOffset(k, 8);
		}
		return true;
	}
#endif
	for (int_t l = 0; l < PLATFORM_FLOWER_PLACEMENT_ATTEMPTS; l++)
	{
		int_t i1 = random.nextIntOffset(i, 8);
		int_t j1 = random.nextIntOffset(j, 4);
		int_t k1 = random.nextIntOffset(k, 8);
		if (world->isAirBlock(i1, j1, k1) && flower && flower->canBlockStay(world, i1, j1, k1))
			world->setBlock(i1, j1, k1, plantBlockId);
	}
	return true;
}
