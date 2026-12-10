#pragma once
#include "NoiseBuffer.h"

#include <vector>
#include <cstdint>

#include <array>
#include "NoiseGenerator.h"
#include "java/Random.h"
#include "java/Type.h"
#include "platform/PlatformConfig.h"

#if PLATFORM_FLOAT_TERRAIN_NOISE
using perlin_real_t = float;
#else
using perlin_real_t = double;
#endif

// net.minecraft.src.NoiseGeneratorPerlin
class NoiseGeneratorPerlin : public NoiseGenerator
{
public:
	NoiseGeneratorPerlin();
	NoiseGeneratorPerlin(Random &random);

	perlin_real_t generateNoise(perlin_real_t d, perlin_real_t d1, perlin_real_t d2);
	// Java uses double throughout this math. Keep the low-CPU float shortcut
	// isolated so normal PC/Wii profiles preserve vanilla precision.
	perlin_real_t lerp(perlin_real_t d, perlin_real_t d1, perlin_real_t d2);
	perlin_real_t getBlockMetadata(int_t i, perlin_real_t d, perlin_real_t d1);
	perlin_real_t grad(int_t i, perlin_real_t d, perlin_real_t d1, perlin_real_t d2);
	perlin_real_t getDropItemId(perlin_real_t d, perlin_real_t d1);
#if defined(DSI_PLATFORM)
	// One octave of a Nether/End density field, in integers: adds this
	// generator's noise at the lattice points (x0 + ix, y, z0 + iz) -- scaled
	// by scale*Q16 / 2^octave like NoiseGeneratorOctaves does -- times 2^octave
	// into acc[(ix * sizeZ + iz) * sizeY + y], in units of 1/256. mask (one
	// word a column, bit y) leaves out the samples nobody will read; nullptr
	// takes them all. See NoiseGeneratorOctaves::dsiAddDensityOctaves().
	void dsiAddDensityOctave(std::int32_t *acc, int_t x0, int_t z0, int_t sizeX, int_t sizeY, int_t sizeZ,
	                         std::uint32_t scaleXQ16, std::uint32_t scaleYQ16, std::uint32_t scaleZQ16,
	                         int_t octave, const std::uint64_t *mask) const;
	void getCanSpawnHereFixed(TerrainNoiseBuffer &ad, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
	                int_t i, int_t j, int_t k,
	                perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, perlin_real_t d6);
	// getCanSpawnHereFixed() with each sample's Q16 noise times 2^shift added
	// to acc[] in integers (NoiseGeneratorOctaves::generateNoiseOctavesFloat()).
	void dsiAddFixedOctaveQ(std::int32_t *acc, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
	                int_t i, int_t j, int_t k,
	                perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, int_t shift) const;
private:
	template <class Sink>
	void fixedOctaveLoop(perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
	                int_t i, int_t j, int_t k,
	                perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, Sink sink) const;
public:
#endif
	void getCanSpawnHere(TerrainNoiseBuffer &ad, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
	                int_t i, int_t j, int_t k,
	                perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, perlin_real_t d6);

	perlin_real_t xCoord;
	perlin_real_t yCoord;
	perlin_real_t zCoord;

private:
#if defined(DSI_PLATFORM)
	// Bytes: the values are 0..255, and a 2 KB table of ints is half of the
	// ARM9's 4 KB data cache -- every octave of every column walked a
	// different one.
	using perm_t = std::uint8_t;
#else
	using perm_t = int_t;
#endif
	std::array<perm_t, 512> permutations;
};
