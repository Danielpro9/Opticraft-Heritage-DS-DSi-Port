#include "WorldGenReed.h"

#include "Block.h"
#include "Material.h"
#include "World.h"
#include "platform/world/ChunkLocalDecorationTarget.h"
#include "java/Arithmetic.h"
#include "platform/PlatformTuning.h"

bool WorldGenReed::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
#if PLATFORM_DSI
	// Decorating one chunk's buffer: a try places reed only next to water one
	// block down, and the buffer's water lies at or below its highest block,
	// highestNonAirY() (everything outside the buffer reads as air). Above it
	// no try can place anything: the 20 tries' draws -- nextIntOffset(.., 4)
	// is two nextInt(4), one step each -- are one LCG jump of 80 steps.
	// (populationFootprintTopY() below only knows the world's chunks.)
	if (const ChunkLocalDecorationTarget *target = world->chunkLocalDecorationTarget())
	{
		if (JavaArithmetic::intSub(j, 1) > target->highestNonAirY())
		{
			static ulong_t s_jumpMul = 0, s_jumpAdd = 0;
			if (s_jumpMul == 0)
				Random::lcgJump(80, s_jumpMul, s_jumpAdd);
			random.advance(s_jumpMul, s_jumpAdd);
			return true;
		}
	}
	// Above all the terrain of the decoration's chunks (populationFootprintTopY():
	// every try lands within 3 blocks of the chunk's centre, inside them), the
	// block under each try is air, never water: no try places anything. Only
	// its draws are taken, two each, as the loop below would (half the
	// decoration's tries pick such a height; each paid five block lookups).
	if (JavaArithmetic::intSub(j, 1) > world->populationFootprintTopY())
	{
		for (int_t l = 0; l < 20; l++)
		{
			random.nextIntOffset(i, 4);
			random.nextIntOffset(k, 4);
		}
		return true;
	}
#endif
	for (int_t l = 0; l < 20; l++)
	{
		int_t i1 = random.nextIntOffset(i, 4);
		int_t j1 = j;
		int_t k1 = random.nextIntOffset(k, 4);
		const int_t belowY = JavaArithmetic::intSub(j1, 1);
		if (!world->isAirBlock(i1, j1, k1) ||
		    world->getBlockMaterial(JavaArithmetic::intSub(i1, 1), belowY, k1) != Material::water &&
		    world->getBlockMaterial(JavaArithmetic::intAdd(i1, 1), belowY, k1) != Material::water &&
		    world->getBlockMaterial(i1, belowY, JavaArithmetic::intSub(k1, 1)) != Material::water &&
		    world->getBlockMaterial(i1, belowY, JavaArithmetic::intAdd(k1, 1)) != Material::water)
			continue;
		int_t l1 = 2 + random.nextInt(random.nextInt(3) + 1);
		for (int_t i2 = 0; i2 < l1; i2++)
		{
			const int_t blockY = JavaArithmetic::intAdd(j1, i2);
			if (Block::reed->canBlockStay(world, i1, blockY, k1))
				world->setBlock(i1, blockY, k1, Block::reed->blockID);
		}
	}
	return true;
}
