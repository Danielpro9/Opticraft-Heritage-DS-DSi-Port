// Beta 1.7.3 overworld terrain on the DSi, for worlds created with "Terrain
// generation: Beta 1.7.3" (WorldGenProfile::kBeta, DSI_BETA_TERRAIN builds).
//
// Beta's generator is the Java 1.2.5 one's ancestor: the same 5x17x5 density
// lattice from the same three 3D noises (a selector blending two 16-octave
// fields, at the same scales), interpolated to blocks the same way. What
// differs is around it, and that is what this file adds:
//  - the shaping: no biome blend; the 2D "scale" noise (10 octaves, 1.121)
//    and "depth" noise (16 octaves, 200) are weighed by the climate
//    (temperature x humidity at the lattice column, BetaClimate.h);
//  - sea level 64, and the sea's top layer freezes where the climate is
//    below 0.5;
//  - the surface pass: sand and gravel beaches from two more noises, deserts
//    all sand, three draws a column;
//  - no ravines, villages, mineshafts or strongholds;
//  - populate: Beta's own list in Beta's order (lakes, 8 dungeons, clay,
//    ores, trees counted from mobSpawnerNoise, plants, 50 water and 20 lava
//    springs, the climate's snow).
// The density sums, the block fill and the caves are the Java 1.2.5 path's
// (ChunkProviderGenerateJava.cpp: integer octave sums, the column cache,
// Q16 fill); everything that draws from a Random does it in Beta's order.

#include "ChunkProviderGenerate.h"

#if defined(DSI_BETA_TERRAIN) && PLATFORM_RUNTIME_JAVA_TERRAIN

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "Block.h"
#include "BlockDeadBush.h"
#include "BlockFlower.h"
#include "BlockGrass.h"
#include "BlockSand.h"
#include "BlockTallGrass.h"
#include "Material.h"
#include "MapGenStronghold.h"
#include "MathHelper.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "WorldGenBigTree.h"
#include "WorldGenCactus.h"
#include "WorldGenDeadBush.h"
#include "WorldGenDungeons.h"
#include "WorldGenFlowers.h"
#include "WorldGenForest.h"
#include "WorldGenLakes.h"
#include "WorldGenLiquids.h"
#include "WorldGenMinable.h"
#include "WorldGenPumpkin.h"
#include "WorldGenReed.h"
#include "WorldGenTaiga1.h"
#include "WorldGenTaiga2.h"
#include "WorldGenTallGrass.h"
#include "WorldGenTrees.h"
#include "dsi/world/BetaClimate.h"
#include "dsi/world/DsiDensityField.h"
#include "java/Arithmetic.h"
#include "platform/PlatformTuning.h"

namespace
{
constexpr int_t kCells = 4;
constexpr int_t kNoiseWidth = kCells + 1;
constexpr int_t kNoiseHeight = 17;
constexpr int_t kNoiseDepth = kCells + 1;
constexpr int_t kSeaLevel = 64;

using BetaClimate::Biome;

// Beta's WorldGenClay: a WorldGenMinable-shaped blob, started in water,
// turning sand into clay. (1.2.5's is a disk; Beta's is this.)
bool betaClay(World *world, Random &random, int_t i, int_t j, int_t k, int_t size)
{
	if (world->getBlockMaterial(i, j, k) != Material::water)
		return false;
	const byte_t clayId = static_cast<byte_t>(Block::blockClay->blockID);
	const int_t sandId = Block::sand->blockID;
	const float f = random.nextFloat() * 3.141593f;
	const float s = MathHelper::sin(f) * static_cast<float>(size) / 8.0f;
	const float c = MathHelper::cos(f) * static_cast<float>(size) / 8.0f;
	const double x0 = static_cast<float>(i + 8) + s;
	const double x1 = static_cast<float>(i + 8) - s;
	const double z0 = static_cast<float>(k + 8) + c;
	const double z1 = static_cast<float>(k + 8) - c;
	const double y0 = j + random.nextInt(3) + 2;
	const double y1 = j + random.nextInt(3) + 2;
	for (int_t l = 0; l <= size; ++l)
	{
		const double cx = x0 + (x1 - x0) * l / size;
		const double cy = y0 + (y1 - y0) * l / size;
		const double cz = z0 + (z1 - z0) * l / size;
		const double spread = random.nextDouble() * size / 16.0;
		const double radius = (MathHelper::sin(static_cast<float>(l) * 3.141593f / static_cast<float>(size)) + 1.0f) * spread + 1.0;
		const double half = radius / 2.0;
		const int_t minX = MathHelper::floor_double(cx - half), maxX = MathHelper::floor_double(cx + half);
		const int_t minY = MathHelper::floor_double(cy - half), maxY = MathHelper::floor_double(cy + half);
		const int_t minZ = MathHelper::floor_double(cz - half), maxZ = MathHelper::floor_double(cz + half);
		const double inv = 1.0 / half;
		for (int_t x = minX; x <= maxX; ++x)
		{
			const double dx = (x + 0.5 - cx) * inv;
			for (int_t y = minY; y <= maxY; ++y)
			{
				const double dy = (y + 0.5 - cy) * inv;
				for (int_t z = minZ; z <= maxZ; ++z)
				{
					const double dz = (z + 0.5 - cz) * inv;
					if (dx * dx + dy * dy + dz * dz >= 1.0)
						continue;
					if (world->getBlockId(x, y, z) == sandId)
						world->setBlock(x, y, z, clayId);
				}
			}
		}
	}
	return true;
}

// The bedrock draws above y = 4 (values unused) as one LCG jump of n steps
// (n <= 127 a column) instead of n steps. nextInt(5) redraws on about one
// draw in 7 * 10^8; the jump does not see that, so once in ~23000 chunks one
// column's draws can run one step off (its bedrock and sandstone pattern).
struct BedrockJumps
{
	ulong_t mul[128];
	ulong_t add[128];
	BedrockJumps()
	{
		for (unsigned n = 0; n < 128; ++n)
			Random::lcgJump(n, mul[n], add[n]);
	}
};
const BedrockJumps &bedrockJumps()
{
	static const BedrockJumps jumps;
	return jumps;
}
inline void skipBedrockDraws(Random &random, int_t count)
{
	if (count <= 0)
		return;
	if (count > 127)
	{
		random.skipNextInt5(count);
		return;
	}
	const BedrockJumps &j = bedrockJumps();
	random.advance(j.mul[count], j.add[count]);
}

class InstantSand
{
public:
	InstantSand() { BlockSand::fallInstantly = true; }
	~InstantSand() { BlockSand::fallInstantly = false; }
};
} // namespace

// The chunk's climate (temperature, humidity, Beta biome of every column), and
// its 1.2.5 biome ids for the Chunk.
void ChunkProviderGenerate::betaPrepareTerrain(int_t chunkX, int_t chunkZ, byte_t biomeIds[256])
{
	WorldChunkManager *manager = generationWorldChunkManager();
	const int_t x0 = JavaArithmetic::intMul(chunkX, 16);
	const int_t z0 = JavaArithmetic::intMul(chunkZ, 16);
	manager->betaClimate()->area(x0, z0, 16, 16, betaTemperature, betaHumidity, betaBiome);
	manager->betaRememberChunk(x0, z0, betaBiome);
	for (int_t x = 0; x < 16; ++x)
		for (int_t z = 0; z < 16; ++z)
			biomeIds[z * 16 + x] = static_cast<byte_t>(BetaClimate::biomeId1_2_5(
				static_cast<Biome>(betaBiome[x * 16 + z])));
}

// Java's depth noise and the density setup (javaPrepareDepth()), plus Beta's
// scale noise: 10 octaves, 1.121 x 1.121, amplitude 0.5.
void ChunkProviderGenerate::betaPrepareDepth(int_t chunkX, int_t chunkZ)
{
	javaPrepareDepth(chunkX, chunkZ);
	betaScale = javaNoise->scale.getBiomeGenForCoordsFloat(betaScale,
		JavaArithmetic::intMul(chunkX, kCells), JavaArithmetic::intMul(chunkZ, kCells),
		kNoiseWidth, kNoiseDepth, 1.121f, 1.121f, 0.5f);
}

// Beta's generateNoiseField() after its noise sampling, in integers: the
// density field's sums (1/256 units) shaped straight into javaFieldQ16, the
// Q16 lattice javaFillCells() interpolates (layout (x * 5 + z) * 17 + y). The
// per-column terms (climate, scale and depth noise: 25 a chunk) stay in float
// as Java computes them; the 425 lattice points are Java's formula in Q16 --
// the same densities to within 1/65536 of a block's.
void ChunkProviderGenerate::betaShapeDensity()
{
	const std::int32_t *const selector = javaDensity->rawSums();
	const int_t points = javaDensity->pointCount();
	const std::int32_t *const lowSums = selector + points;
	const std::int32_t *const highSums = selector + points * 2;

	int_t noiseIndex = 0;
	int_t columnIndex = 0;
	for (int_t localX = 0; localX < kNoiseWidth; ++localX)
	{
		for (int_t localZ = 0; localZ < kNoiseDepth; ++localZ, ++columnIndex)
		{
			// The climate at the lattice column's block (16 / 5 = 3 apart, +1).
			const int_t climate = (localX * 3 + 1) * 16 + (localZ * 3 + 1);
			const float temperature = betaTemperature[climate];
			float dryness = 1.0f - betaHumidity[climate] * temperature;
			dryness *= dryness;
			dryness *= dryness;
			dryness = 1.0f - dryness;

			float scale = (static_cast<float>(betaScale[static_cast<std::size_t>(columnIndex)]) + 256.0f) *
				(1.0f / 512.0f) * dryness;
			if (scale > 1.0f)
				scale = 1.0f;
			float depth = static_cast<float>(javaDepth[static_cast<std::size_t>(columnIndex)]) * (1.0f / 8000.0f);
			if (depth < 0.0f)
				depth = -depth * 0.3f;
			depth = depth * 3.0f - 2.0f;
			if (depth < 0.0f)
			{
				depth *= 0.5f;
				if (depth < -1.0f)
					depth = -1.0f;
				depth /= 1.4f;
				depth *= 0.5f;
				scale = 0.0f;
			}
			else
			{
				if (depth > 1.0f)
					depth = 1.0f;
				depth *= 0.125f;
			}
			if (scale < 0.0f)
				scale = 0.0f;
			scale += 0.5f;
			depth = depth * static_cast<float>(kNoiseHeight) * (1.0f / 16.0f);
			// The column's centre and (y - centre) * 12 / scale's slope, Q16.
			const std::int32_t centerQ16 = static_cast<std::int32_t>(
				(static_cast<float>(kNoiseHeight) * 0.5f + depth * 4.0f) * 65536.0f);
			const std::int32_t slopeQ16 = static_cast<std::int32_t>(12.0f / scale * 65536.0f);

			for (int_t localY = 0; localY < kNoiseHeight; ++localY, ++noiseIndex)
			{
				std::int32_t offset = static_cast<std::int32_t>(
					(static_cast<std::int64_t>((localY << 16) - centerQ16) * slopeQ16) >> 16);
				if (offset < 0)
					offset *= 4;
				// low / 512 and high / 512 in Q16: sum / 256 / 512 * 65536.
				const std::int32_t s = selector[noiseIndex];
				std::int32_t density;
				if (s < -2560)          // blend = (s / 256 / 10 + 1) / 2 < 0
					density = lowSums[noiseIndex] >> 1;
				else if (s > 2560)      // blend > 1
					density = highSums[noiseIndex] >> 1;
				else
				{
					const std::int32_t low = lowSums[noiseIndex] >> 1;
					const std::int32_t high = highSums[noiseIndex] >> 1;
					const std::int32_t blendQ16 = s * 64 / 5 + 32768; // s / 5120 + 0.5
					density = low + static_cast<std::int32_t>(
						(static_cast<std::int64_t>(high - low) * blendQ16) >> 16);
				}
				density -= offset;
				// The top three layers fade to -10: (y - 13) / 3 of the way.
				if (localY == kNoiseHeight - 3)
					density = density * 2 / 3 - 655360 / 3;
				else if (localY == kNoiseHeight - 2)
					density = density / 3 - 655360 * 2 / 3;
				else if (localY == kNoiseHeight - 1)
					density = -655360;
				javaFieldQ16[noiseIndex] = density;
			}
		}
	}
	javaDensity->finishCache();
}

// Beta's fill puts ice instead of water at y = 63 where the column's
// temperature is below 0.5 (the fill itself, sea level 64, is javaFillCells()).
void ChunkProviderGenerate::betaFreezeSea(byte_t *blocks)
{
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	const byte_t iceId = static_cast<byte_t>(Block::ice->blockID);
	for (int_t column = 0; column < 256; ++column)
	{
		if (betaTemperature[column] >= 0.5f)
			continue;
		byte_t &top = blocks[(column << 7) | (kSeaLevel - 1)];
		if (top == waterId)
			top = iceId;
	}
}

// Beta's replaceBlocksForBiome() noises: sand (4 octaves, 1/32 across x and
// z), gravel (the same generator, x/z plane at y = 109.0134) and stone.
void ChunkProviderGenerate::betaSurfaceNoise(int_t chunkX, int_t chunkZ)
{
	constexpr float scale = 1.0f / 32.0f;
	const float x = static_cast<float>(JavaArithmetic::intMul(chunkX, 16));
	const float z = static_cast<float>(JavaArithmetic::intMul(chunkZ, 16));
	betaSandNoise = javaNoise->sand->generateNoiseOctavesFloat(betaSandNoise, x, z, 0.0f,
		16, 16, 1, scale, scale, 1.0f);
	betaGravelNoise = javaNoise->sand->generateNoiseOctavesFloat(betaGravelNoise, x, 109.0134f, z,
		16, 1, 16, scale, 1.0f, scale);
	javaStoneNoise(chunkX, chunkZ);
}

// Beta's replaceBlocksForBiome() columns. Draws, per column in Beta's order
// (z outer, x inner): sand, gravel, depth (nextDouble each), then the bedrock
// draw of every y and the sandstone depths -- the bedrock draws above y = 4
// counted and skipped in bulk as in replaceBlocksForBiome() (same stream).
void ChunkProviderGenerate::betaReplaceBlocks(byte_t *blocks)
{
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t sandId = static_cast<byte_t>(Block::sand->blockID);
	const byte_t gravelId = static_cast<byte_t>(Block::gravel->blockID);
	const byte_t sandstoneId = static_cast<byte_t>(Block::sandStone->blockID);
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	const byte_t bedrockId = static_cast<byte_t>(Block::bedrock->blockID);
	const byte_t grassId = static_cast<byte_t>(Block::grass->blockID);
	const byte_t dirtId = static_cast<byte_t>(Block::dirt->blockID);
	const bool wordAligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;

	for (int_t z = 0; z < 16; ++z)
	{
		for (int_t x = 0; x < 16; ++x)
		{
			const int_t column = x * 16 + z;
			const bool sandy = static_cast<float>(betaSandNoise[static_cast<std::size_t>(column)]) +
				rand.nextDoubleFloat() * 0.2f > 0.0f;
			const bool gravelly = static_cast<float>(betaGravelNoise[static_cast<std::size_t>(column)]) +
				rand.nextDoubleFloat() * 0.2f > 3.0f;
			const int_t depth = JavaArithmetic::floatToInt(
				static_cast<float>(stoneNoise[static_cast<std::size_t>(column)]) / 3.0f + 3.0f +
				rand.nextDoubleFloat() * 0.25f);
			const bool desert = BetaClimate::sandSurface(static_cast<Biome>(betaBiome[column]));
			const byte_t biomeTop = desert ? sandId : grassId;
			const byte_t biomeFiller = desert ? sandId : dirtId;
			byte_t top = biomeTop;
			byte_t filler = biomeFiller;
			int_t remaining = -1;
			byte_t *const columnBlocks = blocks + column * 128;

			// The air above the column's highest block: only bedrock draws.
			int_t skipped = 0;
			int_t startY = 127;
			if (wordAligned)
			{
				const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(columnBlocks);
				int_t word = 31;
				while (word >= 0 && words[word] == 0u)
					--word;
				startY = word < 0 ? 0 : word * 4 + 3;
				skipped = startY >= 5 ? 127 - startY : 123;
				if (startY < 5)
					startY = 4;
			}
			for (int_t y = startY; y >= 0; --y)
			{
				// Done with the surface: nothing changes down to the next air.
				if (remaining == 0 && y >= 5 && columnBlocks[y] != 0)
				{
					int_t next = y;
					while (next >= 5 && columnBlocks[next] != 0)
						--next;
					skipped += y - next;
					y = next + 1;
					continue;
				}
				if (y >= 5)
					++skipped;
				else
				{
					skipBedrockDraws(rand, skipped);
					skipped = 0;
					if (y <= rand.nextInt5Inline())
					{
						columnBlocks[y] = bedrockId;
						continue;
					}
				}
				const byte_t block = columnBlocks[y];
				if (block == 0)
				{
					remaining = -1;
					continue;
				}
				if (block != stoneId)
					continue;
				if (remaining == -1)
				{
					if (depth <= 0)
					{
						top = 0;
						filler = stoneId;
					}
					else if (y >= kSeaLevel - 4 && y <= kSeaLevel + 1)
					{
						top = biomeTop;
						filler = biomeFiller;
						if (gravelly)
						{
							top = 0;
							filler = gravelId;
						}
						if (sandy)
						{
							top = sandId;
							filler = sandId;
						}
					}
					if (y < kSeaLevel && top == 0)
						top = waterId;
					remaining = depth;
					columnBlocks[y] = y >= kSeaLevel - 1 ? top : filler;
				}
				else if (remaining > 0)
				{
					--remaining;
					columnBlocks[y] = filler;
					if (remaining == 0 && filler == sandId)
					{
						skipBedrockDraws(rand, skipped);
						skipped = 0;
						remaining = rand.nextInt(4);
						filler = sandstoneId;
					}
				}
			}
		}
	}
}

void ChunkProviderGenerate::betaGenerateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks, byte_t biomeIds[256])
{
	betaPrepareTerrain(chunkX, chunkZ, biomeIds);
	betaPrepareDepth(chunkX, chunkZ);
	int_t cursor = 0;
	while (!javaDensityStep(chunkX, chunkZ, cursor))
	{
	}
	betaShapeDensity();
	javaFillCells(blocks, 0, kCells);
	betaFreezeSea(blocks);
}

#if PLATFORM_INCREMENTAL_POPULATE
namespace
{
enum BetaPopulateStage
{
	// Strongholds first, as Java places its structures before the lakes
	// (a piece a step); nothing is drawn in chunks without one.
	kStrongholds,
	kWaterLake,
	kLavaLake,
	kDungeons,
	kMinerals,
	kTreeCount,
	kTrees,
	kFlowers,
	kReedsCactus,
	kWaterSprings,
	kLavaSprings,
	kSnow,
	kDone
};

// The one tree generator Beta's biome picks (getRandomWorldGenForTrees()).
WorldGenerator &betaTreeFor(Biome biome, Random &random)
{
	static WorldGenTrees trees;
	static WorldGenBigTree bigTree;
	static WorldGenForest birch;
	static WorldGenTaiga1 taiga1;
	static WorldGenTaiga2 taiga2;
	switch (biome)
	{
	case BetaClimate::Forest:
		if (random.nextInt(5) == 0)
			return birch;
		if (random.nextInt(3) == 0)
			return bigTree;
		return trees;
	case BetaClimate::Rainforest:
		if (random.nextInt(3) == 0)
			return bigTree;
		return trees;
	case BetaClimate::Taiga:
		if (random.nextInt(3) == 0)
			return taiga1;
		return taiga2;
	default:
		if (random.nextInt(10) == 0)
			return bigTree;
		return trees;
	}
}

float s_snowTemperature[256];
} // namespace

// Beta's populate(), a piece a step (each a few ms at most): the draws are
// Beta's, in Beta's order, from the task's Random.
bool ChunkProviderGenerate::advanceBetaPopulateTask()
{
	InstantSand instantSand;
	WorldGenProfile::GenerationScope generationScope;
	PopulateTask &task = populateTask;
	Random &random = task.random;
	World *const world = worldObj;
	const int_t k = task.blockX;
	const int_t l = task.blockZ;
	const Biome biome = static_cast<Biome>(task.betaBiome);
	const auto at = [](int_t base, int_t offset) { return JavaArithmetic::intAdd(base, offset); };

	switch (task.betaStage)
	{
	case kStrongholds:
		if (strongholdGenerator != nullptr && mapFeaturesEnabled)
		{
			bool generated = false;
			if (!strongholdGenerator->dsiPlaceStructuresStep(world, random, task.chunkX, task.chunkZ, generated))
				break; // the next piece on the next step
			task.betaStage = kWaterLake;
			break;
		}
		// No structures: straight on to the lakes, no step spent.
		task.betaStage = kWaterLake;
		[[fallthrough]];
	case kWaterLake:
		if (random.nextInt(4) == 0)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			WorldGenLakes(Block::waterStill->blockID).generate(world, random, x, y, z);
		}
		task.betaStage = kLavaLake;
		break;
	case kLavaLake:
		if (random.nextInt(8) == 0)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(random.nextInt(120) + 8);
			const int_t z = at(l, random.nextInt(16) + 8);
			if (y < 64 || random.nextInt(10) == 0)
				WorldGenLakes(Block::lavaStill->blockID).generate(world, random, x, y, z);
		}
		task.betaStage = kDungeons;
		task.index = 0;
		break;
	case kDungeons:
	{
		const int_t x = at(k, random.nextInt(16) + 8);
		const int_t y = random.nextInt(128);
		const int_t z = at(l, random.nextInt(16) + 8);
		WorldGenDungeons().generate(world, random, x, y, z);
		if (++task.index >= 8)
		{
			task.betaStage = kMinerals;
			task.index = 0;
		}
		break;
	}
	case kMinerals:
	{
		// Clay, dirt, gravel, coal, iron, gold, redstone, diamond + lapis: a
		// group a step. {count, y range, block, size}.
		struct Group { int_t count, yRange, size; };
		static const Group kGroups[8] = {
			{10, 128, 32}, {20, 128, 32}, {10, 128, 32}, {20, 128, 16},
			{20, 64, 8}, {2, 32, 8}, {8, 16, 7}, {1, 16, 7}};
		const int_t group = task.index;
		const int_t blockIds[8] = {0, Block::dirt->blockID, Block::gravel->blockID, Block::oreCoal->blockID,
			Block::oreIron->blockID, Block::oreGold->blockID, Block::oreRedstone->blockID, Block::oreDiamond->blockID};
		const Group &g = kGroups[group];
		for (int_t n = 0; n < g.count; ++n)
		{
			const int_t x = at(k, random.nextInt(16));
			const int_t y = random.nextInt(g.yRange);
			const int_t z = at(l, random.nextInt(16));
			if (group == 0)
				betaClay(world, random, x, y, z, g.size);
			else
				WorldGenMinable(blockIds[group], g.size).generate(world, random, x, y, z);
		}
		if (group == 7)
		{
			const int_t x = at(k, random.nextInt(16));
			const int_t y = random.nextInt(16) + random.nextInt(16);
			const int_t z = at(l, random.nextInt(16));
			WorldGenMinable(Block::oreLapis->blockID, 6).generate(world, random, x, y, z);
			task.betaStage = kTreeCount;
			task.index = 0;
		}
		else
			++task.index;
		break;
	}
	case kTreeCount:
	{
		const float noise = javaNoise->mobSpawner->betaNoise2D(static_cast<float>(k) * 0.5f, static_cast<float>(l) * 0.5f);
		const int_t base = JavaArithmetic::floatToInt((noise / 8.0f + random.nextDoubleFloat() * 4.0f + 4.0f) / 3.0f);
		int_t count = 0;
		if (random.nextInt(10) == 0)
			++count;
		switch (biome)
		{
		case BetaClimate::Forest:
		case BetaClimate::Rainforest:
		case BetaClimate::Taiga:
			count += base + 5;
			break;
		case BetaClimate::SeasonalForest:
			count += base + 2;
			break;
		case BetaClimate::Desert:
		case BetaClimate::Tundra:
		case BetaClimate::Plains:
			count -= 20;
			break;
		default:
			break;
		}
		task.betaCount = count;
		task.index = 0;
		task.betaStage = count > 0 ? kTrees : kFlowers;
		break;
	}
	case kTrees:
	{
		const int_t x = at(k, random.nextInt(16) + 8);
		const int_t z = at(l, random.nextInt(16) + 8);
		WorldGenerator &tree = betaTreeFor(biome, random);
		tree.setScale(1.0, 1.0, 1.0);
		tree.generate(world, random, x, world->getHeightValue(x, z), z);
		if (++task.index >= task.betaCount)
		{
			task.index = 0;
			task.betaStage = kFlowers;
		}
		break;
	}
	case kFlowers:
	{
		int_t yellow = 0, grass = 0;
		switch (biome)
		{
		case BetaClimate::Forest: yellow = 2; grass = 2; break;
		case BetaClimate::SeasonalForest: yellow = 4; grass = 2; break;
		case BetaClimate::Taiga: yellow = 2; grass = 1; break;
		case BetaClimate::Plains: yellow = 3; grass = 10; break;
		case BetaClimate::Rainforest: grass = 10; break;
		default: break;
		}
		for (int_t n = 0; n < yellow; ++n)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			WorldGenFlowers(Block::plantYellow->blockID).generate(world, random, x, y, z);
		}
		for (int_t n = 0; n < grass; ++n)
		{
			int_t meta = 1;
			if (biome == BetaClimate::Rainforest && random.nextInt(3) != 0)
				meta = 2;
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			WorldGenTallGrass(Block::tallGrass->blockID, meta).generate(world, random, x, y, z);
		}
		if (biome == BetaClimate::Desert)
		{
			for (int_t n = 0; n < 2; ++n)
			{
				const int_t x = at(k, random.nextInt(16) + 8);
				const int_t y = random.nextInt(128);
				const int_t z = at(l, random.nextInt(16) + 8);
				WorldGenDeadBush(Block::deadBush->blockID).generate(world, random, x, y, z);
			}
		}
		const int_t chances[3] = {2, 4, 8};
		const int_t plants[3] = {Block::plantRed->blockID, Block::mushroomBrown->blockID, Block::mushroomRed->blockID};
		for (int_t p = 0; p < 3; ++p)
		{
			if (random.nextInt(chances[p]) != 0)
				continue;
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			WorldGenFlowers(plants[p]).generate(world, random, x, y, z);
		}
		task.betaStage = kReedsCactus;
		break;
	}
	case kReedsCactus:
	{
		WorldGenReed reed;
		for (int_t n = 0; n < 10; ++n)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			reed.generate(world, random, x, y, z);
		}
		if (random.nextInt(32) == 0)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(128);
			const int_t z = at(l, random.nextInt(16) + 8);
			WorldGenPumpkin().generate(world, random, x, y, z);
		}
		if (biome == BetaClimate::Desert)
		{
			WorldGenCactus cactus;
			for (int_t n = 0; n < 10; ++n)
			{
				const int_t x = at(k, random.nextInt(16) + 8);
				const int_t y = random.nextInt(128);
				const int_t z = at(l, random.nextInt(16) + 8);
				cactus.generate(world, random, x, y, z);
			}
		}
		task.betaStage = kWaterSprings;
		task.index = 0;
		break;
	}
	case kWaterSprings:
	{
		WorldGenLiquids spring(Block::waterMoving->blockID);
		const int_t end = std::min<int_t>(50, task.index + 10);
		for (; task.index < end; ++task.index)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(random.nextInt(120) + 8);
			const int_t z = at(l, random.nextInt(16) + 8);
			spring.generate(world, random, x, y, z);
		}
		if (task.index >= 50)
		{
			task.index = 0;
			task.betaStage = kLavaSprings;
		}
		break;
	}
	case kLavaSprings:
	{
		WorldGenLiquids spring(Block::lavaMoving->blockID);
		const int_t end = std::min<int_t>(20, task.index + 10);
		for (; task.index < end; ++task.index)
		{
			const int_t x = at(k, random.nextInt(16) + 8);
			const int_t y = random.nextInt(random.nextInt(random.nextInt(112) + 8) + 8);
			const int_t z = at(l, random.nextInt(16) + 8);
			spring.generate(world, random, x, y, z);
		}
		if (task.index >= 20)
		{
			task.index = 0;
			task.betaStage = kSnow;
		}
		break;
	}
	case kSnow:
	{
		// Snow where the climate's temperature, lowered 0.3 for every 64
		// blocks above y = 64, is below 0.5 (no draws).
		if (task.index == 0)
		{
			const BetaClimate::Source *climate = world->getWorldChunkManager()->betaClimate();
			climate->area(at(k, 8), at(l, 8), 16, 16, s_snowTemperature, nullptr, nullptr);
		}
		const int_t snowId = Block::snow->blockID;
		const int_t end = std::min<int_t>(256, task.index + PLATFORM_POPULATE_SNOW_COLUMNS_PER_STEP);
		for (; task.index < end; ++task.index)
		{
			const int_t i = task.index >> 4;
			const int_t j = task.index & 15;
			const int_t x = at(k, 8 + i);
			const int_t z = at(l, 8 + j);
			const int_t top = world->findTopSolidBlock(x, z);
			const float t = s_snowTemperature[task.index] - static_cast<float>(top - 64) * (0.3f / 64.0f);
			if (t >= 0.5f || top <= 0 || top >= 128 || !world->isAirBlock(x, top, z))
				continue;
			Material *below = world->getBlockMaterial(x, top - 1, z);
			if (below->getIsSolid() && below != Material::ice)
				world->setBlockWithNotify(x, top, z, snowId);
		}
		if (task.index >= 256)
		{
			task.index = 0;
			task.betaStage = kDone;
		}
		break;
	}
	default:
		break;
	}

	if (task.betaStage == kDone)
	{
		finishPopulateTask();
		return true;
	}
	return false;
}
#endif // PLATFORM_INCREMENTAL_POPULATE

#endif // DSI_BETA_TERRAIN && PLATFORM_RUNTIME_JAVA_TERRAIN
