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
// the vertical shaping, into javaField (layout (x * 5 + z) * 17 + y).
void ChunkProviderGenerate::javaShapeDensity()
{
	javaDensity->finish(javaSelector, javaLow, javaHigh);
	if (javaField.size() < static_cast<std::size_t>(kNoiseWidth * kNoiseHeight * kNoiseDepth))
		javaField.resize(static_cast<std::size_t>(kNoiseWidth * kNoiseHeight * kNoiseDepth));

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
					float weight = javaBiomeWeights[static_cast<std::size_t>(offsetX + 2 + (offsetZ + 2) * 5)] /
						(neighbor->minHeight + 2.0f);
					if (neighbor->minHeight > centerBiome->minHeight)
						weight /= 2.0f;

					averageMaxHeight += neighbor->maxHeight * weight;
					averageMinHeight += neighbor->minHeight * weight;
					totalWeight += weight;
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
			// a column (same expressions, same order: the same floats) instead
			// of once a lattice point. Divisions by powers of two are the
			// multiplications by their exact reciprocals: bit-identical, and a
			// soft-float multiply instead of a soft-float divide.
			terrain_noise_real_t minHeight = static_cast<terrain_noise_real_t>(averageMinHeight);
			const terrain_noise_real_t maxHeight = static_cast<terrain_noise_real_t>(averageMaxHeight);
			minHeight += heightNoise * static_cast<terrain_noise_real_t>(0.2f);
			minHeight = minHeight * static_cast<terrain_noise_real_t>(height) / static_cast<terrain_noise_real_t>(16.0f);
			const terrain_noise_real_t center = static_cast<terrain_noise_real_t>(height) * static_cast<terrain_noise_real_t>(0.5f) +
				minHeight * static_cast<terrain_noise_real_t>(4.0f);
			for (int_t localY = 0; localY < height; ++localY)
			{
				terrain_noise_real_t verticalOffset = (static_cast<terrain_noise_real_t>(localY) - center) *
					static_cast<terrain_noise_real_t>(12.0f) / maxHeight;
				if (verticalOffset < static_cast<terrain_noise_real_t>(0.0f))
					verticalOffset *= static_cast<terrain_noise_real_t>(4.0f);

				const terrain_noise_real_t low = javaLow[static_cast<std::size_t>(noiseIndex)] * static_cast<terrain_noise_real_t>(1.0f / 512.0f);
				const terrain_noise_real_t high = javaHigh[static_cast<std::size_t>(noiseIndex)] * static_cast<terrain_noise_real_t>(1.0f / 512.0f);
				const terrain_noise_real_t blend = (javaSelector[static_cast<std::size_t>(noiseIndex)] / static_cast<terrain_noise_real_t>(10.0f) +
					static_cast<terrain_noise_real_t>(1.0f)) * static_cast<terrain_noise_real_t>(0.5f);
				terrain_noise_real_t density;
				if (blend < static_cast<terrain_noise_real_t>(0.0f))
					density = low;
				else if (blend > static_cast<terrain_noise_real_t>(1.0f))
					density = high;
				else
					density = low + (high - low) * blend;

				density -= verticalOffset;
				if (localY > height - 4)
				{
					const terrain_noise_real_t fade = static_cast<terrain_noise_real_t>(static_cast<float>(localY - (height - 4)) / 3.0f);
					density = density * (static_cast<terrain_noise_real_t>(1.0f) - fade) + static_cast<terrain_noise_real_t>(-10.0f) * fade;
				}

				javaField[static_cast<std::size_t>(noiseIndex++)] = density;
			}
		}
	}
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
	const TerrainNoiseBuffer &field = javaField;
	const int_t firstColumn = firstCellX * kNoiseDepth;
	const int_t endColumn = std::min<int_t>(endCellX + 1, kNoiseWidth) * kNoiseDepth;
	std::int32_t q[kNoiseWidth * kNoiseDepth * kNoiseHeight];
	for (int_t i = firstColumn * kNoiseHeight; i < endColumn * kNoiseHeight; ++i)
	{
		float v = static_cast<float>(field[static_cast<std::size_t>(i)]) * 65536.0f;
		if (v > 2.0e9f) v = 2.0e9f;
		if (v < -2.0e9f) v = -2.0e9f;
		q[i] = static_cast<std::int32_t>(v);
	}
	const auto at = [&](int_t x, int_t z, int_t y) { return q[(x * kNoiseDepth + z) * kNoiseHeight + y]; };
	const bool wordAligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;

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
					const byte_t empty = y < kSeaLevel ? waterId : static_cast<byte_t>(0);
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
