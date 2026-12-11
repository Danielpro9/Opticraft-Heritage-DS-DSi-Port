#include "WorldGenMinable.h"

#include <cstddef>
#include <cstdint>

#include "Block.h"
#include "Chunk.h"
#include "MathHelper.h"
#include "World.h"
#include "java/Arithmetic.h"
#include "java/Random.h"
#include "dsi/world/DsiOreVein.h"
#include "platform/PlatformTuning.h"

namespace
{
// The vein tables (DsiOreVein::tablesFor()) are cached per sine type: one
// type for the chunk-local carve and one for the carve into the world (the
// Java table is active only there), instead of one 2.8 KB cache per call
// site -- four on every build, the plain DS's included.
struct LocalVeinSine
{
	float operator()(float v) const { return MathHelper::sin(v); }
};
struct WorldVeinSine
{
	float operator()(float v) const { return MathHelper::sin(v); }
};
}

WorldGenMinable::WorldGenMinable(int_t i, int_t j)
{
	minableBlockId = i;
	numberOfBlocks = j;
}

// Vein placement is the dominant cost of chunk decoration on console, and it is
// dominated in turn by the arithmetic type rather than by the block writes: the
// EE has no hardware double FPU, so every `double` below is software-emulated.
// One populate() runs ~92 veins (10 clay + 20 dirt + 10 gravel + 20 coal +
// 20 iron + 2 gold + 8 redstone + 1 diamond + 1 lapis), each sweeping a ~5^3
// box for 33 steps with several doubles per cell — a few million emulated ops,
// which is the 400-500 ms "chunkUnload" (= drainPendingPopulate -> populate)
// spike in the [PS2][FRAME] log.
//
// Every one of those values feeds either a comparison against 1.0 (the ellipsoid
// test) or a floor(), so float carries ample precision. This is the same trade
// PS2_FLOAT_BIOME_NOISE already makes for the biome field. The RNG call sequence
// is preserved exactly — same calls, same order, same consumed state — so vein
// *placement* still follows the seed; only the vein's rounded shape can differ
// by a block against the double path. Set PLATFORM_FLOAT_ORE_VEINS to 0 to fall
// back to the exact double arithmetic.
#if PLATFORM_FLOAT_ORE_VEINS
typedef float  gen_real_t;
#define GEN_FLOOR(v) MathHelper::floor_float(v)
#else
typedef double gen_real_t;
#define GEN_FLOOR(v) MathHelper::floor_double(v)
#endif

// Literals must carry the working type. Writing a bare `1.0` next to a float
// promotes the whole comparison back to double, which is exactly the emulated
// arithmetic this is trying to avoid.
#define GEN_R(lit) ((gen_real_t)(lit))

bool WorldGenMinable::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
	float f = random.nextFloat() * 3.1415927f;
	gen_real_t d = (float)JavaArithmetic::intAdd(i, 8) + (MathHelper::sin(f) * (float)numberOfBlocks) / 8.0f;
	gen_real_t d1 = (float)JavaArithmetic::intAdd(i, 8) - (MathHelper::sin(f) * (float)numberOfBlocks) / 8.0f;
	gen_real_t d2 = (float)JavaArithmetic::intAdd(k, 8) + (MathHelper::cos(f) * (float)numberOfBlocks) / 8.0f;
	gen_real_t d3 = (float)JavaArithmetic::intAdd(k, 8) - (MathHelper::cos(f) * (float)numberOfBlocks) / 8.0f;
	const int_t d4Int = JavaArithmetic::intSub(JavaArithmetic::intAdd(j, random.nextInt(3)), 2);
	const int_t d5Int = JavaArithmetic::intSub(JavaArithmetic::intAdd(j, random.nextInt(3)), 2);
	gen_real_t d4 = d4Int;
	gen_real_t d5 = d5Int;
	// Block::stone is a fixed pointer; the original re-read blockID through it on
	// every voxel test.
	const int_t stoneId = Block::stone->blockID;
#if PLATFORM_DSI && PLATFORM_FLOAT_ORE_VEINS
	// DSi, decorating into the generator's own buffer (always, in game): the
	// whole vein in 16.16 fixed point straight into that buffer -- see
	// dsi/world/DsiOreVein.h for the why and the host check against the float
	// loop below (193 of 5.4M ore blocks differ, all on a vein's rounded edge).
	// Same random draws in the same order. A vein near a reserved structure
	// takes the generic per-block path.
	if (const ChunkLocalDecorationTarget *target = world->chunkLocalDecorationTarget())
	{
		ChunkLocalDecorationTarget::RawWindow window;
		if (target->rawWindow(window) && minableBlockId > 0 && minableBlockId < 256 && minableBlockId != stoneId &&
			numberOfBlocks > 0 && numberOfBlocks <= DsiOreVein::kMaxBlocks)
		{
			const int_t relI = JavaArithmetic::intSub(JavaArithmetic::intAdd(i, 8), window.baseX);
			const int_t relK = JavaArithmetic::intSub(JavaArithmetic::intAdd(k, 8), window.baseZ);
			const float spreadX = (MathHelper::sin(f) * (float)numberOfBlocks) / 8.0f;
			const float spreadZ = (MathHelper::cos(f) * (float)numberOfBlocks) / 8.0f;
			const float x0 = (float)relI + spreadX, x1 = (float)relI - spreadX;
			const float z0 = (float)relK + spreadZ, z1 = (float)relK - spreadZ;
			// Bounding box of the whole vein (radius never exceeds 3 blocks) in
			// world coordinates, for the structure reservation test.
			const int_t boxMinX = GEN_FLOOR(x0 < x1 ? x0 : x1) - 3 + window.baseX;
			const int_t boxMaxX = GEN_FLOOR(x0 < x1 ? x1 : x0) + 3 + window.baseX;
			const int_t boxMinZ = GEN_FLOOR(z0 < z1 ? z0 : z1) - 3 + window.baseZ;
			const int_t boxMaxZ = GEN_FLOOR(z0 < z1 ? z1 : z0) + 3 + window.baseZ;
			const int_t boxMinY = (d4Int < d5Int ? d4Int : d5Int) - 3;
			const int_t boxMaxY = (d4Int < d5Int ? d5Int : d4Int) + 3;
			// A vein lying wholly above the highest block of the chunk (about a
			// third of the dirt, gravel and coal veins: y is uniform over 0..127
			// and the surface sits near 64-80) replaces nothing -- the radius
			// never exceeds 3, so no step reaches below boxMinY. Its 2 draws a
			// step are skipped with one LCG jump instead of 33 carve steps:
			// same random state afterwards, same blocks.
			if (boxMinY > target->highestNonAirY())
			{
				if (const DsiOreVein::SizeTables *tables = DsiOreVein::tablesFor(numberOfBlocks,
						LocalVeinSine{}))
				{
					random.advance(tables->jumpMul, tables->jumpAdd);
					return true;
				}
			}
			if (!target->reservationMayIntersect(boxMinX, boxMinY, boxMinZ, boxMaxX, boxMaxY, boxMaxZ))
			{
				struct Draws
				{
					Random &random;
					uint32_t next26() { return static_cast<uint32_t>(random.nextInline(26)); }
					uint32_t next27() { return static_cast<uint32_t>(random.nextInline(27)); }
				} draws{random};
				if (DsiOreVein::carve(draws, reinterpret_cast<uint8_t *>(window.blocks),
						reinterpret_cast<uint8_t *>(window.metadata), numberOfBlocks,
						static_cast<uint8_t>(stoneId), static_cast<uint8_t>(minableBlockId),
						x0, x1, z0, z1, d4Int, d5Int, LocalVeinSine{},
						// Nothing above the highest block can be stone.
						target->highestNonAirY() < 127 ? target->highestNonAirY() : 127))
					return true;
			}
		}
	}
	// Java worlds decorate into the world at populate (veins cross chunk
	// edges): the same fixed-point vein, cells handed to the world one by one.
	// Dirt and gravel veins were ~50 ms a chunk each on soft-float (log
	// d3e25856, "decor: Dirt=1627698/356 Gravel=1464278/172" over 32 chunks).
	if (minableBlockId > 0 && numberOfBlocks > 0 && numberOfBlocks <= DsiOreVein::kMaxBlocks)
	{
		const int_t baseX = JavaArithmetic::intAdd(i, 8);
		const int_t baseZ = JavaArithmetic::intAdd(k, 8);
		const float spreadX = (MathHelper::sin(f) * (float)numberOfBlocks) / 8.0f;
		const float spreadZ = (MathHelper::cos(f) * (float)numberOfBlocks) / 8.0f;
		struct Draws
		{
			Random &random;
			uint32_t next26() { return static_cast<uint32_t>(random.nextInline(26)); }
			uint32_t next27() { return static_cast<uint32_t>(random.nextInline(27)); }
		} draws{random};
		// A vein wholly above every block of the footprint (dirt, gravel and
		// coal veins take y anywhere in 0..127, the surface is near 64-80)
		// replaces nothing -- a sphere's radius never exceeds 3 -- so its
		// draws are skipped with one LCG jump: same random state, same blocks.
		if ((d4Int < d5Int ? d4Int : d5Int) - 3 > world->populationFootprintTopY())
		{
			if (const DsiOreVein::SizeTables *tables = DsiOreVein::tablesFor(numberOfBlocks,
					WorldVeinSine{}))
			{
				random.advance(tables->jumpMul, tables->jumpAdd);
				return true;
			}
		}
		const int_t ore = minableBlockId;
		// The direct-write test is the same for every cell of the vein: taken
		// once here instead of per cell (the per-cell call was a fifth of
		// populating a Java chunk, ARM-emulated profile). Cells carved by
		// several of the vein's spheres are tried again and fail on the id.
		bool falling = false;
		const bool direct = world->populationDirectReplace(stoneId, ore, falling);
		Block *const oreBlock = Block::blocksList[ore];
		if (DsiOreVein::carveAnywhere(draws, numberOfBlocks, spreadX, -spreadX, spreadZ, -spreadZ, d4Int, d5Int,
				WorldVeinSine{},
				[&](int x, int y, int z) {
					const int_t wx = baseX + x, wz = baseZ + z;
					if (direct)
					{
						if (Chunk *chunk = world->populationFastChunkAt(wx, wz))
						{
							if (chunk->replaceBlockIDForPopulation(wx & 15, y, wz & 15, stoneId, ore) && falling &&
								oreBlock != nullptr)
								oreBlock->onBlockAdded(world, wx, y, wz);
							return;
						}
					}
					world->replaceBlockForPopulation(wx, y, wz, stoneId, ore);
				}))
			return true;
	}
#endif
#if PLATFORM_FLOAT_ORE_VEINS
	const gen_real_t inverseBlockCount = GEN_R(1.0) / static_cast<gen_real_t>(numberOfBlocks);
#endif
	for (int_t l = 0; l <= numberOfBlocks; l++)
	{
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t blockFraction = static_cast<gen_real_t>(l) * inverseBlockCount;
		gen_real_t d6 = d + (d1 - d) * blockFraction;
		gen_real_t d7 = d4 + (d5 - d4) * blockFraction;
		gen_real_t d8 = d2 + (d3 - d2) * blockFraction;
#else
		gen_real_t d6 = d + ((d1 - d) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
		gen_real_t d7 = d4 + ((d5 - d4) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
		gen_real_t d8 = d2 + ((d3 - d2) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
#endif
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t d9 = (static_cast<gen_real_t>(random.nextDoubleFloat()) *
			static_cast<gen_real_t>(numberOfBlocks)) / GEN_R(16.0);
#else
		const gen_real_t d9 = (static_cast<gen_real_t>(random.nextDouble()) *
			static_cast<gen_real_t>(numberOfBlocks)) / GEN_R(16.0);
#endif
		// d10 and d11 were two spellings of one expression, so they were always
		// equal; evaluating it once drops a sin() and a multiply per step.
		gen_real_t d10 = (gen_real_t)(MathHelper::sin(((float)l * 3.1415927f) / (float)numberOfBlocks) + 1.0f) * d9 + GEN_R(1.0);
		gen_real_t d11 = d10;
		// The half-extents are loop-invariant across the three nested voxel
		// loops, which recomputed `d10 / 2.0` for every single cell. Hoisting is
		// bit-identical (same expression, same operands), it just stops the
		// divide from running ~4000 times per vein instead of once per step.
		const gen_real_t r10 = d10 / GEN_R(2.0);
		const gen_real_t r11 = d11 / GEN_R(2.0);
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t inverseR10 = GEN_R(1.0) / r10;
		const gen_real_t inverseR11 = GEN_R(1.0) / r11;
#endif
		int_t i1 = GEN_FLOOR(d6 - r10);
		int_t j1 = GEN_FLOOR(d7 - r11);
		int_t k1 = GEN_FLOOR(d8 - r10);
		int_t l1 = GEN_FLOOR(d6 + r10);
		int_t i2 = GEN_FLOOR(d7 + r11);
		int_t j2 = GEN_FLOOR(d8 + r10);
		for (int_t k2 = i1; k2 <= l1; k2++)
		{
#if PLATFORM_FLOAT_ORE_VEINS
			gen_real_t d12 = (((gen_real_t)k2 + GEN_R(0.5)) - d6) * inverseR10;
#else
			gen_real_t d12 = (((gen_real_t)k2 + GEN_R(0.5)) - d6) / r10;
#endif
			// The original recomputed d12*d12 up to three times per voxel and
			// d13*d13 twice; the partial sums are the same value each time.
			gen_real_t sx = d12 * d12;
			if (sx >= GEN_R(1.0))
				continue;
			for (int_t l2 = j1; l2 <= i2; l2++)
			{
#if PLATFORM_FLOAT_ORE_VEINS
				gen_real_t d13 = (((gen_real_t)l2 + GEN_R(0.5)) - d7) * inverseR11;
#else
				gen_real_t d13 = (((gen_real_t)l2 + GEN_R(0.5)) - d7) / r11;
#endif
				gen_real_t sxy = sx + d13 * d13;
				if (sxy >= GEN_R(1.0))
					continue;
				for (int_t i3 = k1; i3 <= j2; i3++)
				{
#if PLATFORM_FLOAT_ORE_VEINS
					gen_real_t d14 = (((gen_real_t)i3 + GEN_R(0.5)) - d8) * inverseR10;
#else
					gen_real_t d14 = (((gen_real_t)i3 + GEN_R(0.5)) - d8) / r10;
#endif
					if (sxy + d14 * d14 < GEN_R(1.0))
						world->replaceBlockForPopulation(k2, l2, i3,
						                                 stoneId, minableBlockId);
				}
			}
		}
	}
	return true;
}
