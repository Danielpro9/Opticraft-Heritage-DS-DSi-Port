#include "WorldGenTallGrass.h"

#include "Block.h"
#include "BlockFlower.h"
#include "BlockLeaves.h"
#include "World.h"
#include "platform/world/ChunkLocalDecorationTarget.h"
#include "platform/PlatformTuning.h"

WorldGenTallGrass::WorldGenTallGrass(int_t i, int_t j)
{
	field_28060_a = i;
	field_28059_b = j;
}

bool WorldGenTallGrass::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
	BlockFlower *flower = dynamic_cast<BlockFlower *>(Block::blocksList[field_28060_a]);
#if PLATFORM_DSI
	// Decorating one chunk's buffer: everything above its highest block is
	// air, which the descent below steps through one lookup at a time.
	if (const ChunkLocalDecorationTarget *localTarget = world->chunkLocalDecorationTarget())
	{
		const int_t top = localTarget->highestNonAirY();
		if (j > top && top >= 0 && !localTarget->readsReservedCells())
			j = top;
	}
#endif
	for (int_t l = 0; ((l = world->getBlockId(i, j, k)) == 0 || l == Block::leaves->blockID) && j > 0; j--)
	{
	}
	for (int_t i1 = 0; i1 < PLATFORM_TALL_GRASS_PLACEMENT_ATTEMPTS; i1++)
	{
		int_t j1 = random.nextIntOffset(i, 8);
		int_t k1 = random.nextIntOffset(j, 4);
		int_t l1 = random.nextIntOffset(k, 8);
		if (world->isAirBlock(j1, k1, l1) && flower && flower->canBlockStay(world, j1, k1, l1))
			setBlockAndMetadata(world, j1, k1, l1, field_28060_a, field_28059_b);
	}
	return true;
}
