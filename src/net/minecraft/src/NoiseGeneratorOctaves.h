#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "NoiseBuffer.h"
#include "NoiseGenerator.h"
#include "java/Type.h"

class NoiseGeneratorPerlin;
class Random;

// net.minecraft.src.NoiseGeneratorOctaves
class NoiseGeneratorOctaves : public NoiseGenerator
{
public:
    // skipFineOctaves leaves out that many of the highest-frequency octaves when
    // sampling. Octave i contributes with weight 2^i, so the first few are the
    // cheapest to drop: the first four of sixteen are 15/65535 of the range.
    // Every octave's permutation table is still drawn from random so the seed
    // stream seen by later generators is unchanged.
    NoiseGeneratorOctaves(Random &random, int_t octaves, int_t skipFineOctaves = 0);
    ~NoiseGeneratorOctaves() override;

    TerrainNoiseBuffer &generateNoiseOctaves(TerrainNoiseBuffer &noise, double x, double y, double z,
                                             int_t sizeX, int_t sizeY, int_t sizeZ,
                                             double scaleX, double scaleY, double scaleZ);
#if PLATFORM_FLOAT_TERRAIN_NOISE
    TerrainNoiseBuffer &generateNoiseOctavesFloat(TerrainNoiseBuffer &noise, terrain_coord_real_t x, terrain_coord_real_t y, terrain_coord_real_t z,
                                                  int_t sizeX, int_t sizeY, int_t sizeZ,
                                                  terrain_coord_real_t scaleX, terrain_coord_real_t scaleY, terrain_coord_real_t scaleZ);
#endif
    TerrainNoiseBuffer &getBiomeGenForCoords(TerrainNoiseBuffer &noise, int_t x, int_t z,
                                             int_t sizeX, int_t sizeZ,
                                             double scaleX, double scaleZ, double amplitudeScale);
#if PLATFORM_FLOAT_TERRAIN_NOISE
    TerrainNoiseBuffer &getBiomeGenForCoordsFloat(TerrainNoiseBuffer &noise, int_t x, int_t z,
                                                  int_t sizeX, int_t sizeZ,
                                                  terrain_coord_real_t scaleX, terrain_coord_real_t scaleZ,
                                                  terrain_coord_real_t amplitudeScale);
#endif

#if defined(DSI_PLATFORM)
    // Integer density noise for the Nether and End terrain: adds octaves
    // [octaveBegin, octaveEnd) of this generator, each weighted 2^octave, at the
    // lattice points (x0 + ix, y, z0 + iz) into acc[(ix * sizeZ + iz) * sizeY +
    // y] in units of 1/256 (the float sum generateNoiseOctavesFloat() returns,
    // times 256). scale*Q16 are the octave-0 coordinate scales times 65536.
    // mask: one word a column, bit y set for the samples to compute; nullptr
    // for all of them. Called a few octaves at a time by the generation steps.
    void dsiAddDensityOctaves(std::int32_t *acc, int_t x0, int_t z0, int_t sizeX, int_t sizeY, int_t sizeZ,
                              std::uint32_t scaleXQ16, std::uint32_t scaleYQ16, std::uint32_t scaleZQ16,
                              int_t octaveBegin, int_t octaveEnd, const std::uint64_t *mask) const;
    int_t octaveCount() const { return octaves; }
#endif
#if defined(DSI_BETA_TERRAIN)
    // Beta 1.7.3's 2D octave sum (NoiseGeneratorOctaves.func_806_a): the sum
    // of every octave's noise at (x / 2^i, z / 2^i), times 2^i.
    float betaNoise2D(float x, float z) const;
#endif

private:
    std::vector<std::unique_ptr<NoiseGeneratorPerlin>> generatorCollection;
    int_t octaves;
    int_t firstOctave;
};
