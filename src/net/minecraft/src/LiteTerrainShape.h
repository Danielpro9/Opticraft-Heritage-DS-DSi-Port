#pragma once

#include <cstdint>
#include <cstring>

namespace LiteTerrain
{
struct BiomeShape
{
	float baseHeight;
	float heightVariation;
};

struct BiomeBlendSample
{
	BiomeShape shape;
	float inverseWeightDenominator;
};

inline float clamp(float value, float minimum, float maximum)
{
	if (value < minimum)
		return minimum;
	if (value > maximum)
		return maximum;
	return value;
}

inline BiomeBlendSample makeBiomeBlendSample(const BiomeShape &shape)
{
	const float denominator = clamp(shape.baseHeight + 2.0f, 0.25f, 4.0f);
	return BiomeBlendSample{shape, 1.0f / denominator};
}

template <typename Getter>
BiomeShape blendBiomeShape(int centerX, int centerZ, Getter getBiomeSample)
{
	static constexpr float kernel[25] = {
		1.0f, 2.0f, 3.0f, 2.0f, 1.0f,
		2.0f, 4.0f, 6.0f, 4.0f, 2.0f,
		3.0f, 6.0f, 9.0f, 6.0f, 3.0f,
		2.0f, 4.0f, 6.0f, 4.0f, 2.0f,
		1.0f, 2.0f, 3.0f, 2.0f, 1.0f
	};

	const BiomeBlendSample &centerSample = getBiomeSample(centerX, centerZ);
	const BiomeShape center = centerSample.shape;

	// Inside a biome every one of the 25 samples is the centre's, bit for bit,
	// and the weighted sum below then depends on that sample alone: the
	// result is kept per sample (a few biomes meet in one chunk at most) and
	// reused instead of 150 float operations per lattice point.
	auto sampleBits = [](const BiomeBlendSample &sample, std::uint32_t (&bits)[3])
	{
		// bit_cast, not memcpy: GCC made the 4-byte memcpy a libgcc call on
		// the ARMv5 (~2000 a chunk, ~2% of generating one).
		bits[0] = __builtin_bit_cast(std::uint32_t, sample.shape.baseHeight);
		bits[1] = __builtin_bit_cast(std::uint32_t, sample.shape.heightVariation);
		bits[2] = __builtin_bit_cast(std::uint32_t, sample.inverseWeightDenominator);
	};
	std::uint32_t key[3];
	sampleBits(centerSample, key);
	bool uniform = true;
	for (int offsetZ = -2; offsetZ <= 2 && uniform; ++offsetZ)
	{
		for (int offsetX = -2; offsetX <= 2; ++offsetX)
		{
			std::uint32_t bits[3];
			sampleBits(getBiomeSample(centerX + offsetX, centerZ + offsetZ), bits);
			if (bits[0] != key[0] || bits[1] != key[1] || bits[2] != key[2])
			{
				uniform = false;
				break;
			}
		}
	}
	struct UniformResult
	{
		std::uint32_t key[3];
		BiomeShape shape;
		bool valid;
	};
	static UniformResult uniformCache[4] = {};
	static unsigned uniformNext = 0;
	if (uniform)
	{
		for (const UniformResult &entry : uniformCache)
		{
			if (entry.valid && entry.key[0] == key[0] && entry.key[1] == key[1] && entry.key[2] == key[2])
				return entry.shape;
		}
	}

	float baseHeight = 0.0f;
	float heightVariation = 0.0f;
	float totalWeight = 0.0f;

	for (int offsetZ = -2; offsetZ <= 2; ++offsetZ)
	{
		for (int offsetX = -2; offsetX <= 2; ++offsetX)
		{
			const BiomeBlendSample &neighbor = getBiomeSample(centerX + offsetX, centerZ + offsetZ);
			const int kernelIndex = (offsetZ + 2) * 5 + offsetX + 2;
			float weight = kernel[kernelIndex] * neighbor.inverseWeightDenominator;
			if (neighbor.shape.baseHeight > center.baseHeight)
				weight *= 0.5f;

			baseHeight += neighbor.shape.baseHeight * weight;
			heightVariation += neighbor.shape.heightVariation * weight;
			totalWeight += weight;
		}
	}

	const BiomeShape result = totalWeight <= 0.0f ? center
		: BiomeShape{baseHeight / totalWeight, heightVariation / totalWeight};
	if (uniform)
	{
		UniformResult &entry = uniformCache[uniformNext++ & 3u];
		entry.key[0] = key[0];
		entry.key[1] = key[1];
		entry.key[2] = key[2];
		entry.shape = result;
		entry.valid = true;
	}
	return result;
}

// Interpolates four lattice-point blends for a column inside the cell they
// span. fractionX/fractionZ are the column's offsets across the cell in 0..1.
inline BiomeShape bilinearBiomeShape(const BiomeShape &shape00, const BiomeShape &shape10,
	const BiomeShape &shape01, const BiomeShape &shape11, float fractionX, float fractionZ)
{
	const float weight00 = (1.0f - fractionX) * (1.0f - fractionZ);
	const float weight10 = fractionX * (1.0f - fractionZ);
	const float weight01 = (1.0f - fractionX) * fractionZ;
	const float weight11 = fractionX * fractionZ;
	return BiomeShape{
		shape00.baseHeight * weight00 + shape10.baseHeight * weight10 +
			shape01.baseHeight * weight01 + shape11.baseHeight * weight11,
		shape00.heightVariation * weight00 + shape10.heightVariation * weight10 +
			shape01.heightVariation * weight01 + shape11.heightVariation * weight11};
}

inline float surfaceHeight(float baseHeight, float amplitude, float continentalNoise,
	float detailNoise, const BiomeShape &biome)
{
	const float biomeOffset = clamp(biome.baseHeight * 16.0f, -18.0f, 24.0f);
	float relief = clamp(biome.heightVariation * 0.75f + 0.15f, 0.15f, 1.15f);
	if (biome.baseHeight < 0.0f)
		relief *= 0.55f;

	const float detailAmplitude = amplitude * (0.12f + relief * 0.12f);
	return baseHeight + biomeOffset + continentalNoise * amplitude * relief +
		detailNoise * detailAmplitude;
}
}
