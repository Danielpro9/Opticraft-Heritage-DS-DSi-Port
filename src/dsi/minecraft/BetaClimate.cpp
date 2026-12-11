#include "dsi/world/BetaClimate.h"

#if defined(DSI_BETA_TERRAIN)

#include "java/Random.h"

namespace BetaClimate
{
namespace
{
// NoiseGenerator2's skew and unskew factors, Q16.
constexpr std::int64_t kF2Q16 = 23987; // 0.5 * (sqrt(3) - 1) = 0.36602540
constexpr std::int32_t kG2Q16 = 13849; // (3 - sqrt(3)) / 6   = 0.21132487
// NoiseGenerator2's gradients (x, z of the 12 3D gradients).
constexpr std::int8_t kGradX[12] = {1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0};
constexpr std::int8_t kGradZ[12] = {1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1};

// BiomeGenBase.getBiome(temperature, humidity), Java's floats.
Biome biomeFor(float t, float h)
{
	h *= t;
	if (t < 0.1f)
		return Tundra;
	if (h < 0.2f)
	{
		if (t < 0.5f)
			return Tundra;
		if (t < 0.95f)
			return Savanna;
		return Desert;
	}
	if (h > 0.5f && t < 0.7f)
		return Swampland;
	if (t < 0.5f)
		return Taiga;
	if (t < 0.97f)
		return h < 0.35f ? Shrubland : Forest;
	if (h < 0.45f)
		return Plains;
	if (h < 0.9f)
		return SeasonalForest;
	return Rainforest;
}

// BiomeGenBase.biomeLookupTable: [i + j * 64] for t = i / 63, h = j / 63.
struct LookupTable
{
	std::uint8_t biome[64 * 64];
	LookupTable()
	{
		for (int i = 0; i < 64; ++i)
			for (int j = 0; j < 64; ++j)
				biome[i + j * 64] = biomeFor(static_cast<float>(i) / 63.0f, static_cast<float>(j) / 63.0f);
	}
};
const LookupTable &lookup()
{
	static const LookupTable table;
	return table;
}

// One corner's contribution, Q48: max(0, 0.5 - x^2 - z^2)^4 * (gx*x + gz*z).
// All in 32 bits but the last product (one 32x32->64 multiply): a corner with
// |x| or |z| >= 46341 (x^2 >= 2^31, over 0.5) contributes nothing, so the
// squares below each fit in 31 bits and their sum in 32; t <= 32768, so t^2
// and (t^2 >> 16)^2 fit too. The same values as the 64-bit forms.
inline std::int64_t corner(std::int32_t x, std::int32_t z, int gradient)
{
	if (x >= 46341 || x <= -46341 || z >= 46341 || z <= -46341)
		return 0;
	const std::uint32_t r2 = static_cast<std::uint32_t>(x * x) + static_cast<std::uint32_t>(z * z);
	const std::int32_t t = 32768 - static_cast<std::int32_t>(r2 >> 16);
	if (t <= 0)
		return 0;
	const std::int32_t t2q16 = (t * t) >> 16;                     // Q16
	const std::int32_t t4 = t2q16 * t2q16;                        // Q32
	const std::int32_t dot = kGradX[gradient] * x + kGradZ[gradient] * z; // Q16
	return static_cast<std::int64_t>(t4) * dot;                   // Q48
}

// Java's octave scale for octave `o` of a field: (scale / 1.5) * step^o, Q32.
// (Every scale here is under 1/6: under 2^31 in Q32.)
inline std::int32_t octaveScaleQ32(double scale, double step, int octave)
{
	double s = scale / 1.5;
	for (int o = 0; o < octave; ++o)
		s *= step;
	return static_cast<std::int32_t>(s * 4294967296.0 + 0.5);
}

struct FieldScales
{
	std::int32_t temperature[4];
	std::int32_t humidity[4];
	std::int32_t modifier[2];
	FieldScales()
	{
		// WorldChunkManager: temperature (0.025, 0.25), humidity (0.05, 1/3),
		// modifier (0.25, 1/1.7).
		for (int o = 0; o < 4; ++o)
		{
			temperature[o] = octaveScaleQ32(0.02500000037252903, 0.25, o);
			humidity[o] = octaveScaleQ32(0.05000000074505806, 0.33333333333333331, o);
		}
		for (int o = 0; o < 2; ++o)
			modifier[o] = octaveScaleQ32(0.25, 0.58823529411764708, o);
	}
};
const FieldScales &scales()
{
	static const FieldScales s;
	return s;
}

// A field at column (x, z): sum over octaves of 70 * 0.55 * 2^o * simplex,
// as Q16.
inline std::int32_t fieldQ16(const Simplex *octaves, int count, const std::int32_t *scaleQ32, int_t x, int_t z)
{
	std::int64_t acc = 0;
	for (int o = 0; o < count; ++o)
	{
		const std::int64_t xQ16 = ((static_cast<std::int64_t>(x) * scaleQ32[o]) >> 16) + octaves[o].offsetXQ16;
		const std::int64_t zQ16 = ((static_cast<std::int64_t>(z) * scaleQ32[o]) >> 16) + octaves[o].offsetZQ16;
		acc += octaves[o].sampleQ48(xQ16, zQ16) << o;
	}
	// * 70 * 0.55 = * 77 / 2, Q48 -> Q16.
	return static_cast<std::int32_t>((acc * 77) >> 33);
}
} // namespace

int biomeId1_2_5(Biome biome)
{
	static const std::uint8_t kIds[kBiomeCount] = {
		21, // Rainforest     -> jungle
		6,  // Swampland      -> swampland
		4,  // SeasonalForest -> forest
		4,  // Forest         -> forest
		1,  // Savanna        -> plains
		1,  // Shrubland      -> plains
		5,  // Taiga          -> taiga
		2,  // Desert         -> desert
		1,  // Plains         -> plains
		12, // IceDesert      -> ice plains
		12, // Tundra         -> ice plains
	};
	return biome < kBiomeCount ? kIds[biome] : 1;
}

bool sandSurface(Biome biome)
{
	return biome == Desert || biome == IceDesert;
}

void Simplex::init(Random &random)
{
	// NoiseGenerator2(Random): three offsets (the third, for 3D, unused here
	// but drawn), then the permutation.
	offsetXQ16 = static_cast<std::int64_t>(random.nextDouble() * 256.0 * 65536.0);
	offsetZQ16 = static_cast<std::int64_t>(random.nextDouble() * 256.0 * 65536.0);
	(void)random.nextDouble();
	int p[256];
	for (int i = 0; i < 256; ++i)
		p[i] = i;
	for (int j = 0; j < 256; ++j)
	{
		const int k = random.nextInt(256 - j) + j;
		const int l = p[j];
		p[j] = p[k];
		p[k] = l;
		perm[j] = static_cast<std::uint8_t>(p[j]);
		perm[j + 256] = static_cast<std::uint8_t>(p[j]);
		perm12[j] = perm12[j + 256] = static_cast<std::uint8_t>(p[j] % 12);
	}
}

std::int64_t Simplex::sampleQ48(std::int64_t xQ16, std::int64_t zQ16) const
{
	const std::int64_t skew = ((xQ16 + zQ16) * kF2Q16) >> 16;
	const std::int64_t i = (xQ16 + skew) >> 16;
	const std::int64_t j = (zQ16 + skew) >> 16;
	const std::int64_t unskew = (i + j) * kG2Q16;
	const std::int32_t x0 = static_cast<std::int32_t>(xQ16 - (i << 16) + unskew);
	const std::int32_t z0 = static_cast<std::int32_t>(zQ16 - (j << 16) + unskew);
	const int i1 = x0 > z0 ? 1 : 0;
	const int j1 = 1 - i1;
	const std::int32_t x1 = x0 - (i1 << 16) + kG2Q16;
	const std::int32_t z1 = z0 - (j1 << 16) + kG2Q16;
	const std::int32_t x2 = x0 - 65536 + 2 * kG2Q16;
	const std::int32_t z2 = z0 - 65536 + 2 * kG2Q16;
	const int ii = static_cast<int>(i) & 255;
	const int jj = static_cast<int>(j) & 255;
	const int g0 = perm12[ii + perm[jj]];
	const int g1 = perm12[ii + i1 + perm[jj + j1]];
	const int g2 = perm12[ii + 1 + perm[jj + 1]];
	return corner(x0, z0, g0) + corner(x1, z1, g1) + corner(x2, z2, g2);
}

Source::Source(long_t worldSeed)
{
	// WorldChunkManager(World): three Randoms off the seed, octaves 4, 4, 2.
	Random temperatureRandom(worldSeed * 9871LL);
	Random humidityRandom(worldSeed * 39811LL);
	Random modifierRandom(worldSeed * 0x84a59LL);
	for (Simplex &s : temperatureNoise)
		s.init(temperatureRandom);
	for (Simplex &s : humidityNoise)
		s.init(humidityRandom);
	for (Simplex &s : modifierNoise)
		s.init(modifierRandom);
	(void)lookup();
	(void)scales();
}

void Source::area(int_t x, int_t z, int_t width, int_t height, float *temperature, float *humidity,
	std::uint8_t *biome) const
{
	const FieldScales &s = scales();
	const std::uint8_t *const table = lookup().biome;
	int index = 0;
	for (int_t i = 0; i < width; ++i)
	{
		for (int_t j = 0; j < height; ++j, ++index)
		{
			const int_t cx = x + i, cz = z + j;
			// WorldChunkManager.loadBlockGeneratorData()'s post-processing, Q16.
			const std::int32_t m = fieldQ16(modifierNoise, 2, s.modifier, cx, cz);
			const std::int32_t d = static_cast<std::int32_t>((static_cast<std::int64_t>(m) * 72090) >> 16) + 32768;
			const std::int32_t traw = fieldQ16(temperatureNoise, 4, s.temperature, cx, cz);
			std::int32_t t = static_cast<std::int32_t>(
				((static_cast<std::int64_t>((static_cast<std::int64_t>(traw) * 9830 >> 16) + 45875) * 64881) >> 16) +
				((static_cast<std::int64_t>(d) * 655) >> 16));
			const std::int64_t oneMinus = 65536 - t;
			t = 65536 - static_cast<std::int32_t>((oneMinus * oneMinus) >> 16);
			if (t < 0) t = 0;
			if (t > 65536) t = 65536;
			if (temperature != nullptr)
				temperature[index] = static_cast<float>(t) * (1.0f / 65536.0f);
			if (humidity == nullptr && biome == nullptr)
				continue;
			const std::int32_t hraw = fieldQ16(humidityNoise, 4, s.humidity, cx, cz);
			std::int32_t h = static_cast<std::int32_t>(
				((static_cast<std::int64_t>((static_cast<std::int64_t>(hraw) * 9830 >> 16) + 32768) * 65405) >> 16) +
				((static_cast<std::int64_t>(d) * 131) >> 16));
			if (h < 0) h = 0;
			if (h > 65536) h = 65536;
			if (humidity != nullptr)
				humidity[index] = static_cast<float>(h) * (1.0f / 65536.0f);
			if (biome != nullptr)
				biome[index] = table[((t * 63) >> 16) + ((h * 63) >> 16) * 64];
		}
	}
}

Biome Source::biomeAt(int_t x, int_t z) const
{
	std::uint8_t b = Plains;
	area(x, z, 1, 1, nullptr, nullptr, &b);
	return static_cast<Biome>(b);
}
} // namespace BetaClimate

#endif // DSI_BETA_TERRAIN
