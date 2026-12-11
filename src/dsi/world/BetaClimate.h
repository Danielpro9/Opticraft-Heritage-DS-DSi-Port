#pragma once

// Beta 1.7.3's climate biome source, for worlds generated with "Terrain
// generation: Beta 1.7.3" (WorldGenProfile::kBeta, DSI_BETA_TERRAIN builds).
//
// Beta picks a column's biome from two smooth fields, temperature and
// humidity, each a few octaves of 2D simplex noise (NoiseGeneratorOctaves2)
// nudged by a third "modifier" field, through a 64x64 lookup table. The
// fields also shape the terrain (generateNoiseField), freeze the sea and
// drive the snow pass.
//
// Java computes them in double. Here the simplex sums run in fixed point
// (Q16 positions, 64-bit corner products): no soft-float in the inner loop,
// ~10 octave samples a column. The permutation tables and offsets are drawn
// from the same Randoms in the same order as Java, so the fields are Java's
// to within the fixed-point rounding (well under 1/1000 of a field's range:
// a biome edge can move by a block where a value sits on a table boundary).
//
// The Beta biomes themselves do not exist in Java 1.2.5's biome list (saves,
// grass colours, mob spawns and rain all speak 1.2.5 biome ids), so each one
// is also given the 1.2.5 biome closest to it for those (biomeId1_2_5()).

#if defined(DSI_BETA_TERRAIN)

#include <cstdint>

#include "java/Type.h"

class Random;

namespace BetaClimate
{
// Beta 1.7.3's overworld biomes (BiomeGenBase.getBiome()).
enum Biome : std::uint8_t
{
	Rainforest,
	Swampland,
	SeasonalForest,
	Forest,
	Savanna,
	Shrubland,
	Taiga,
	Desert,
	Plains,
	IceDesert,
	Tundra,
	kBiomeCount
};

// The 1.2.5 biome id a Beta biome is saved and drawn as.
int biomeId1_2_5(Biome biome);
// Beta's surface blocks: sand on deserts, grass over dirt elsewhere.
bool sandSurface(Biome biome);

// One octave of Beta's 2D simplex noise (NoiseGenerator2).
struct Simplex
{
	void init(Random &random);
	// Java's sample at (x, z) (already scaled, offsets added), Q48, before
	// the 70x scale.
	std::int64_t sampleQ48(std::int64_t xQ16, std::int64_t zQ16) const;

	std::int64_t offsetXQ16 = 0;
	std::int64_t offsetZQ16 = 0;
	std::uint8_t perm[512] = {};
	// perm[i] % 12, the gradient index (no division per sample).
	std::uint8_t perm12[512] = {};
};

// The three fields for one world seed.
class Source
{
public:
	explicit Source(long_t worldSeed);

	// temperature, humidity (0..1, Java's post-processed values) and the Beta
	// biome of the width x height columns from (x, z), layout [i * height + j]
	// for column (x + i, z + j) -- Java's loadBlockGeneratorData() layout.
	// humidity/biome may be null (getTemperatures()).
	void area(int_t x, int_t z, int_t width, int_t height, float *temperature, float *humidity,
		std::uint8_t *biome) const;
	// The biome of one column.
	Biome biomeAt(int_t x, int_t z) const;

private:
	Simplex temperatureNoise[4];
	Simplex humidityNoise[4];
	Simplex modifierNoise[2];
};
} // namespace BetaClimate

#endif // DSI_BETA_TERRAIN
