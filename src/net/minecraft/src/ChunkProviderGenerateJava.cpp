// Java 1.2.5 overworld terrain on the DSi, for worlds created with "Terrain
// generation: Java 1.2.5" (WorldGenProfile::kJava). The build's default is the
// heightmap generator (ChunkProviderGenerateLite.cpp); this is the other one,
// chosen per world.
//
// Java builds the terrain from a 5x17x5 lattice of densities per chunk:
//  - a biome blend over a 10x10 biome window (min/max height of each biome),
//  - noise6, a 16-octave 2D noise that shifts the terrain up or down,
//  - three 3D noises: a selector (8 octaves) blending two 16-octave fields,
// then interpolates the lattice to blocks (stone where the density is > 0,
// water below sea level elsewhere).
//
// What is done differently, and why it keeps the same terrain:
//  - noise5 (10 octaves, scale 1.121) is computed by Java and never read: not
//    sampled here at all;
//  - the 3D noises are summed in integers by dsi/world/DsiDensityField.h, the
//    Nether's machinery, without the fields' two finest octaves (fieldSkip =
//    2, a lone surface block at most; the selector keeps all eight):
//    each field is only summed where the selector reads it (exact), lattice
//    columns a neighbouring chunk already summed are copied (exact), and the
//    top lattice layer is skipped (Java fades it to -10 with weight 1, exact);
//    integer rounding instead of double can move a single surface block where
//    a density sits within ~1/1000 of zero;
//  - the lattice is summed two octaves per generation step and the blocks are
//    filled a row of cells per step, so a chunk never costs one long frame.
// Everything that draws from the chunk's Random (the surface pass, caves,
// ravines, structures, populate) runs Java's code in Java's order.

#include "ChunkProviderGenerate.h"

#if PLATFORM_RUNTIME_JAVA_TERRAIN

#include <algorithm>
#include <cstdint>

#include "BiomeGenBase.h"
#include "Block.h"
#include "WorldChunkManager.h"
#include "dsi/world/DsiDensityField.h"
#include "java/Arithmetic.h"
#include "java/Math.h"
#include "platform/WorldLoadTrace.h"

namespace
{
constexpr int_t kCells = 4;          // 4x4 cells of 4 blocks across a chunk
constexpr int_t kNoiseWidth = kCells + 1;
constexpr int_t kNoiseHeight = 17;   // 16 cells of 8 blocks, 128 blocks
constexpr int_t kNoiseDepth = kCells + 1;
constexpr int_t kSeaLevel = 63;

// Java's lattice scales for the three 3D noises (684.412 / 80 and / 160 for the
// selector, 684.412 for both fields), times 65536 (DsiDensityScales).
const DsiDensityScales kJavaScales = {
	static_cast<std::uint32_t>(684.412 / 80.0 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 / 160.0 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5)};
} // namespace

void ChunkProviderGenerate::javaPrepareTerrain(int_t chunkX, int_t chunkZ)
{
	const int_t noiseX = JavaArithmetic::intMul(chunkX, kCells);
	const int_t noiseZ = JavaArithmetic::intMul(chunkZ, kCells);

	// Java: biomesForGeneration = getBiomesForGeneration(x * 4 - 2, z * 4 - 2, 10, 10).
	generationWorldChunkManager()->getBiomesForGeneration(
		biomesForGeneration,
		JavaArithmetic::intSub(noiseX, 2),
		JavaArithmetic::intSub(noiseZ, 2),
		kNoiseWidth + 5,
		kNoiseDepth + 5);

}

// noise6 and the density setup, the step after the biome blend.
void ChunkProviderGenerate::javaPrepareDepth(int_t chunkX, int_t chunkZ)
{
	const int_t noiseX = JavaArithmetic::intMul(chunkX, kCells);
	const int_t noiseZ = JavaArithmetic::intMul(chunkZ, kCells);

	// noise6: 16 octaves, 200 x 200, amplitude 0.5.
	javaDepth = javaNoise->depth.getBiomeGenForCoordsFloat(javaDepth, noiseX, noiseZ,
		kNoiseWidth, kNoiseDepth, 200.0f, 200.0f, 0.5f);

	// The selector and the two fields, summed by javaDensityStep(). The top
	// layer (y = 16) is faded to -10 with weight 1 by the shaping: not sampled.
	// The two finest of the fields' sixteen octaves are left out (fieldSkip
	// 2): weights 1 and 2 of 65535, a density change of about 1/170 of a
	// block's -- a lone surface block can differ, the shapes cannot -- for a
	// sixth fewer field samples. The selector keeps all eight.
	javaDensity->begin(kNoiseWidth, kNoiseHeight, kNoiseDepth, static_cast<std::uint64_t>(1) << 16, 2, 0);
	javaDensity->useColumnCache(&javaNoise->low, noiseX, noiseZ);
}

bool ChunkProviderGenerate::javaDensityStep(int_t chunkX, int_t chunkZ, int_t &cursor)
{
	return javaDensity->step(javaNoise->selector, javaNoise->low, javaNoise->high,
		JavaArithmetic::intMul(chunkX, kCells), JavaArithmetic::intMul(chunkZ, kCells), kJavaScales, cursor);
}

// Java's initializeNoiseField() after its noise sampling: the biome blend and
// the vertical shaping, into javaFieldQ16 (layout (x * 5 + z) * 17 + y).
const ChunkProviderGenerate::JavaBiomeTerms &ChunkProviderGenerate::javaBiomeTermsFor(BiomeGenBase *biome,
	int_t offset, bool halved)
{
	const int_t id = biome->biomeID & 0xff;
	std::unique_ptr<JavaBiomeTerms[]> &table = javaBiomeTerms[static_cast<std::size_t>(id)];
	if (!table)
	{
		table.reset(new JavaBiomeTerms[50]);
		for (int_t o = 0; o < 25; ++o)
		{
			for (int_t h = 0; h < 2; ++h)
			{
				float weight = javaBiomeWeights[static_cast<std::size_t>(o)] / (biome->minHeight + 2.0f);
				if (h != 0)
					weight /= 2.0f;
				JavaBiomeTerms &t = table[o * 2 + h];
				t.weight = weight;
				t.maxTimesWeight = biome->maxHeight * weight;
				t.minTimesWeight = biome->minHeight * weight;
			}
		}
	}
	return table[offset * 2 + (halved ? 1 : 0)];
}

void ChunkProviderGenerate::javaShapeDensity()
{
	const std::int32_t *const selectorSums = javaDensity->rawSums();
	const std::int32_t *const lowSums = selectorSums + javaDensity->pointCount();
	const std::int32_t *const highSums = selectorSums + javaDensity->pointCount() * 2;

	if (javaBiomeWeights.empty())
	{
		// Java: 10F / MathHelper.sqrt_float(i * i + j * j + 0.2F), sqrt_float
		// being (float)Math.sqrt -- exact here, not the gameplay approximation.
		javaBiomeWeights.resize(25);
		for (int_t offsetX = -2; offsetX <= 2; ++offsetX)
		{
			for (int_t offsetZ = -2; offsetZ <= 2; ++offsetZ)
			{
				const float distance = static_cast<float>(offsetX * offsetX + offsetZ * offsetZ) + 0.2f;
				javaBiomeWeights[static_cast<std::size_t>(offsetX + 2 + (offsetZ + 2) * 5)] =
					10.0f / static_cast<float>(JavaMath::sqrt(static_cast<double>(distance)));
			}
		}
	}

	const int_t height = kNoiseHeight;
	int_t noiseIndex = 0;
	int_t biomeNoiseIndex = 0;
	for (int_t localX = 0; localX < kNoiseWidth; ++localX)
	{
		for (int_t localZ = 0; localZ < kNoiseDepth; ++localZ)
		{
			float averageMaxHeight = 0.0f;
			float averageMinHeight = 0.0f;
			float totalWeight = 0.0f;
			BiomeGenBase *centerBiome = biomesForGeneration[
				static_cast<std::size_t>(localX + 2 + (localZ + 2) * (kNoiseWidth + 5))];

			for (int_t offsetX = -2; offsetX <= 2; ++offsetX)
			{
				for (int_t offsetZ = -2; offsetZ <= 2; ++offsetZ)
				{
					BiomeGenBase *neighbor = biomesForGeneration[
						static_cast<std::size_t>(localX + offsetX + 2 + (localZ + offsetZ + 2) * (kNoiseWidth + 5))];
					// weight, maxHeight * weight and minHeight * weight depend only on
					// the offset, the neighbour's biome and whether it is halved: the
					// same floats, worked out once per biome instead of 625 soft-float
					// divisions and 1250 multiplications a chunk.
					const JavaBiomeTerms &terms = javaBiomeTermsFor(neighbor,
						static_cast<int_t>(offsetX + 2 + (offsetZ + 2) * 5), neighbor->minHeight > centerBiome->minHeight);
					averageMaxHeight += terms.maxTimesWeight;
					averageMinHeight += terms.minTimesWeight;
					totalWeight += terms.weight;
				}
			}

			averageMaxHeight /= totalWeight;
			averageMinHeight /= totalWeight;
			averageMaxHeight = averageMaxHeight * 0.9f + 0.1f;
			averageMinHeight = (averageMinHeight * 4.0f - 1.0f) / 8.0f;

			terrain_noise_real_t heightNoise = javaDepth[static_cast<std::size_t>(biomeNoiseIndex)] / static_cast<terrain_noise_real_t>(8000.0f);
			if (heightNoise < static_cast<terrain_noise_real_t>(0.0f))
				heightNoise = -heightNoise * static_cast<terrain_noise_real_t>(0.3f);
			heightNoise = heightNoise * static_cast<terrain_noise_real_t>(3.0f) - static_cast<terrain_noise_real_t>(2.0f);
			if (heightNoise < static_cast<terrain_noise_real_t>(0.0f))
			{
				heightNoise /= static_cast<terrain_noise_real_t>(2.0f);
				if (heightNoise < static_cast<terrain_noise_real_t>(-1.0f))
					heightNoise = static_cast<terrain_noise_real_t>(-1.0f);
				heightNoise /= static_cast<terrain_noise_real_t>(1.4f);
				heightNoise /= static_cast<terrain_noise_real_t>(2.0f);
			}
			else
			{
				if (heightNoise > static_cast<terrain_noise_real_t>(1.0f))
					heightNoise = static_cast<terrain_noise_real_t>(1.0f);
				heightNoise /= static_cast<terrain_noise_real_t>(8.0f);
			}
			++biomeNoiseIndex;

			// The column's centre and height do not depend on y: worked out once
			// a column, in float as Java does (25 a chunk). The 17 lattice
			// points below are Java's formula in Q16 integers on the density
			// field's own integer sums (1/256 units), straight into the Q16
			// lattice javaFillCells() interpolates: no soft-float a point, the
			// same densities to within 1/65536 of a block's.
			terrain_noise_real_t minHeight = static_cast<terrain_noise_real_t>(averageMinHeight);
			const terrain_noise_real_t maxHeight = static_cast<terrain_noise_real_t>(averageMaxHeight);
			minHeight += heightNoise * static_cast<terrain_noise_real_t>(0.2f);
			minHeight = minHeight * static_cast<terrain_noise_real_t>(height) / static_cast<terrain_noise_real_t>(16.0f);
			const terrain_noise_real_t center = static_cast<terrain_noise_real_t>(height) * static_cast<terrain_noise_real_t>(0.5f) +
				minHeight * static_cast<terrain_noise_real_t>(4.0f);
			const std::int32_t centerQ16 = static_cast<std::int32_t>(static_cast<float>(center) * 65536.0f);
			const std::int32_t slopeQ16 = static_cast<std::int32_t>(12.0f / static_cast<float>(maxHeight) * 65536.0f);
			for (int_t localY = 0; localY < height; ++localY, ++noiseIndex)
			{
				std::int32_t offset = static_cast<std::int32_t>(
					(static_cast<std::int64_t>((localY << 16) - centerQ16) * slopeQ16) >> 16);
				if (offset < 0)
					offset *= 4;
				// low / 512 and high / 512 in Q16: sum / 256 / 512 * 65536.
				const std::int32_t sel = selectorSums[noiseIndex];
				std::int32_t density;
				if (sel < -2560)          // blend = (sel / 256 / 10 + 1) / 2 < 0
					density = lowSums[noiseIndex] >> 1;
				else if (sel > 2560)      // blend > 1
					density = highSums[noiseIndex] >> 1;
				else
				{
					const std::int32_t low = lowSums[noiseIndex] >> 1;
					const std::int32_t high = highSums[noiseIndex] >> 1;
					const std::int32_t blendQ16 = sel * 64 / 5 + 32768; // sel / 5120 + 0.5
					density = low + static_cast<std::int32_t>(
						(static_cast<std::int64_t>(high - low) * blendQ16) >> 16);
				}
				density -= offset;
				// The top three layers fade to -10: (y - 13) / 3 of the way.
				if (localY == height - 3)
					density = density * 2 / 3 - 655360 / 3;
				else if (localY == height - 2)
					density = density / 3 - 655360 * 2 / 3;
				else if (localY == height - 1)
					density = -655360;
				javaFieldQ16[noiseIndex] = density;
			}
		}
	}
	javaDensity->finishCache();
}

// Java's generateTerrain() interpolation, for the cell rows cellX in
// [firstCellX, endCellX): stone where the density is positive, water below the
// sea level, air elsewhere (the buffer comes in zeroed).
void ChunkProviderGenerate::javaFillCells(byte_t *blocks, int_t firstCellX, int_t endCellX)
{
	// Java's trilinear fill of the 5x17x5 lattice, in Q16 integers: the float
	// version was three soft-float operations a block, 32768 blocks, ~60 ms a
	// chunk (log b65d6eb3, "JavaFill" 15 ms x 4). The steps are Java's own
	// (1/8 down, 1/4 across), exact shifts here; densities stay well inside
	// +-32768. Only a density within 1/65536 of zero can land on the other
	// side of it than in float -- a lone block at most.
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	// The shaping (javaShapeDensity() / betaShapeDensity()) wrote the Q16 lattice.
	const std::int32_t *const q = javaFieldQ16;
	const auto at = [&](int_t x, int_t z, int_t y) { return q[(x * kNoiseDepth + z) * kNoiseHeight + y]; };
	const bool wordAligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;
#if defined(DSI_BETA_TERRAIN)
	// Beta 1.7.3: water up to y = 63 (sea level 64).
	const int_t seaLevel = useBetaTerrain ? kSeaLevel + 1 : kSeaLevel;
#else
	constexpr int_t seaLevel = kSeaLevel;
#endif

	for (int_t cellX = firstCellX; cellX < endCellX && cellX < kCells; ++cellX)
	{
		for (int_t cellZ = 0; cellZ < kCells; ++cellZ)
		{
			for (int_t cellY = 0; cellY < 16; ++cellY)
			{
				std::int32_t density00 = at(cellX, cellZ, cellY);
				std::int32_t density01 = at(cellX, cellZ + 1, cellY);
				std::int32_t density10 = at(cellX + 1, cellZ, cellY);
				std::int32_t density11 = at(cellX + 1, cellZ + 1, cellY);
				// Halved before the difference so it cannot overflow.
				const std::int32_t delta00 = ((at(cellX, cellZ, cellY + 1) >> 1) - (density00 >> 1)) >> 2;
				const std::int32_t delta01 = ((at(cellX, cellZ + 1, cellY + 1) >> 1) - (density01 >> 1)) >> 2;
				const std::int32_t delta10 = ((at(cellX + 1, cellZ, cellY + 1) >> 1) - (density10 >> 1)) >> 2;
				const std::int32_t delta11 = ((at(cellX + 1, cellZ + 1, cellY + 1) >> 1) - (density11 >> 1)) >> 2;

				// The cell's 4x8x4 blocks into a small buffer, [x][z][y], then
				// each of its 16 columns' 8 blocks written in one go: the
				// writes went to 16 different lines per layer (columns are
				// 128 bytes apart), a write-buffer stall each.
				alignas(4) byte_t cellBlocks[16][8];
				for (int_t subY = 0; subY < 8; ++subY)
				{
					const int_t y = cellY * 8 + subY;
					const byte_t empty = y < seaLevel ? waterId : static_cast<byte_t>(0);
					std::int32_t left = density00;
					std::int32_t right = density01;
					const std::int32_t leftDelta = ((density10 >> 1) - (density00 >> 1)) >> 1;
					const std::int32_t rightDelta = ((density11 >> 1) - (density01 >> 1)) >> 1;

					for (int_t subX = 0; subX < 4; ++subX)
					{
						const std::int32_t depthDelta = ((right >> 1) - (left >> 1)) >> 1;
						std::int32_t density = left;
						for (int_t subZ = 0; subZ < 4; ++subZ)
						{
							cellBlocks[subX * 4 + subZ][subY] = density > 0 ? stoneId : empty;
							density += depthDelta;
						}
						left += leftDelta;
						right += rightDelta;
					}

					density00 += delta00;
					density01 += delta01;
					density10 += delta10;
					density11 += delta11;
				}
				typedef std::uint32_t __attribute__((may_alias)) AliasWord;
				for (int_t c = 0; c < 16; ++c)
				{
					byte_t *const column = blocks + ((((cellX * 4) + (c >> 2)) << 11) | (((cellZ * 4) + (c & 3)) << 7) | (cellY * 8));
					if (wordAligned)
					{
						AliasWord *const dst = reinterpret_cast<AliasWord *>(column);
						const AliasWord *const src = reinterpret_cast<const AliasWord *>(cellBlocks[c]);
						dst[0] = src[0];
						dst[1] = src[1];
					}
					else
					{
						for (int_t k = 0; k < 8; ++k)
							column[k] = cellBlocks[c][k];
					}
				}
			}
		}
	}
}

void ChunkProviderGenerate::javaGenerateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks)
{
	javaPrepareTerrain(chunkX, chunkZ);
	javaPrepareDepth(chunkX, chunkZ);
	int_t cursor = 0;
	while (!javaDensityStep(chunkX, chunkZ, cursor))
	{
	}
	javaShapeDensity();
	javaFillCells(blocks, 0, kCells);
}

// Java's replaceBlocksForBiome() stone noise: 4 octaves at 1/16.
void ChunkProviderGenerate::javaStoneNoise(int_t chunkX, int_t chunkZ)
{
	constexpr terrain_coord_real_t scale = static_cast<terrain_coord_real_t>(1.0f / 32.0f);
	stoneNoise = javaNoise->stone.generateNoiseOctavesFloat(
		stoneNoise,
		static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(chunkX, 16)),
		static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(chunkZ, 16)),
		0.0f,
		16, 16, 1,
		scale * 2.0f, scale * 2.0f, scale * 2.0f);
}

#endif // PLATFORM_RUNTIME_JAVA_TERRAIN
