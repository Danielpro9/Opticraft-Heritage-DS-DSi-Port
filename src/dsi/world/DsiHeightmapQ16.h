#pragma once

// Simplified worlds (surfaceHeightQ16, the plain DS's only generator, and
// surfaceHeightLightQ16): leave out the finest noise
// octaves for smoother terrain (fewer exposed faces to mesh and draw). Changes
// the terrain of new chunks: an existing simplified world shows a step where
// they meet the old ones. Set per build in DsiWorldTuning.h.
#ifndef DSI_SIMPLIFIED_DROP_FINE_DETAIL
#define DSI_SIMPLIFIED_DROP_FINE_DETAIL 0
#endif
#ifndef DSI_SIMPLIFIED_DROP_FINEST_CONTINENTAL
#define DSI_SIMPLIFIED_DROP_FINEST_CONTINENTAL 0
#endif

#include <cstdint>

// The lite heightmap terrain's per-column height in 16.16 fixed point, for the
// DSi (ChunkProviderGenerateLite.cpp has the float original this mirrors).
//
// Log b556c8e9 (227 chunks): TerrainColumns 17.7 ms + BaseTerrain 7.3 + part of
// TerrainBlend per generated chunk, i.e. ~69 us per column of 256 -- about 170
// soft-float operations per column (six Perlin evaluations of ~20 flops, the
// bilinear biome shape, the surface formula). The noise lattice coordinates
// are integers (block coordinate + an integer offset, scaled by powers of two),
// so the cell and the fractional part come out exactly with shifts and masks,
// and the rest is multiply-adds on Q16 values: SMULL on the ARM9, a few cycles
// each. Header-only, no game types, so the host test can include it unchanged.
namespace DsiHeightmap
{
using std::int32_t;
using std::int64_t;

struct Axis
{
    int32_t cell;     // lattice cell, 0..255
    int32_t fraction; // Q16, 0..65535
    int32_t fade;     // Q16, fade(fraction)
};

inline int32_t mulQ16(int32_t a, int32_t b)
{
    return static_cast<int32_t>((static_cast<int64_t>(a) * b) >> 16);
}

// t^3 * (t * (6t - 15) + 10), t in Q16 (0..1).
inline int32_t fadeQ16(int32_t t)
{
    const int32_t inner = mulQ16(t, 6 * t - 15 * 65536) + 10 * 65536;
    const int32_t t2 = mulQ16(t, t);
    const int32_t t3 = mulQ16(t2, t);
    return mulQ16(t3, inner);
}

inline Axis makeAxis(int32_t cell, int32_t fraction)
{
    return Axis{cell & 255, fraction, fadeQ16(fraction)};
}

// `coordinate` is the integer the float path computes as
// (float)(chunkBlock + axis) + offset before scaling.
inline void prepareAxis(int32_t coordinate, Axis (&continental)[4], Axis (&detail)[2])
{
    for (int octave = 0; octave < 4; ++octave)
    {
        const int32_t scaled = coordinate * (1 << octave); // coordinate * 2^octave / 128
        continental[octave] = makeAxis(scaled >> 7, (scaled & 127) << 9);
    }
    // coordinate / 32 + 100, then doubled: coordinate / 16 + 200.
    detail[0] = makeAxis((coordinate >> 5) + 100, (coordinate & 31) << 11);
    detail[1] = makeAxis((coordinate >> 4) + 200, (coordinate & 15) << 12);
}

// Gradient coefficients of grad2(): j -> (cx, cz) in {-1, 0, 1}.
constexpr int8_t kCoefX[8] = { 1, -1, 1, -1, 1, -1, 0, 0 };
constexpr int8_t kCoefZ[8] = { 1, 1, -1, -1, 0, 0, 1, -1 };

inline int32_t grad2Q16(int32_t hash, int32_t x, int32_t z)
{
    const int32_t j = hash & 7;
    return kCoefX[j] * x + kCoefZ[j] * z;
}

inline int32_t lerpQ16(int32_t t, int32_t a, int32_t b)
{
    return a + mulQ16(t, b - a);
}

inline int32_t perlin2Q16(const unsigned char *perm, const Axis &x, const Axis &z)
{
    const int32_t aa = perm[perm[x.cell] + z.cell];
    const int32_t ab = perm[perm[x.cell] + z.cell + 1];
    const int32_t ba = perm[perm[x.cell + 1] + z.cell];
    const int32_t bb = perm[perm[x.cell + 1] + z.cell + 1];
    const int32_t x1 = lerpQ16(x.fade, grad2Q16(aa, x.fraction, z.fraction),
                               grad2Q16(ba, x.fraction - 65536, z.fraction));
    const int32_t x2 = lerpQ16(x.fade, grad2Q16(ab, x.fraction, z.fraction - 65536),
                               grad2Q16(bb, x.fraction - 65536, z.fraction - 65536));
    return lerpQ16(z.fade, x1, x2);
}

struct Shape
{
    int32_t baseHeight;      // Q16
    int32_t heightVariation; // Q16
};

inline int32_t clampQ16(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// The surface height in Q16 from the two octave sums (continental and detail,
// both normalised, about -1..1) and the four lattice biome shapes around the
// column; fractionX/Z in Q16 (0..65535).
inline int32_t surfaceFromNoiseQ16(int32_t continental, int32_t detail,
    const Shape &s00, const Shape &s10, const Shape &s01, const Shape &s11,
    int32_t fractionX, int32_t fractionZ, int32_t baseHeight, int32_t amplitude)
{
    const int32_t w00 = mulQ16(65536 - fractionX, 65536 - fractionZ);
    const int32_t w10 = mulQ16(fractionX, 65536 - fractionZ);
    const int32_t w01 = mulQ16(65536 - fractionX, fractionZ);
    const int32_t w11 = mulQ16(fractionX, fractionZ);
    const int32_t biomeBase = static_cast<int32_t>((static_cast<int64_t>(s00.baseHeight) * w00 + static_cast<int64_t>(s10.baseHeight) * w10 +
        static_cast<int64_t>(s01.baseHeight) * w01 + static_cast<int64_t>(s11.baseHeight) * w11) >> 16);
    const int32_t biomeVar = static_cast<int32_t>((static_cast<int64_t>(s00.heightVariation) * w00 + static_cast<int64_t>(s10.heightVariation) * w10 +
        static_cast<int64_t>(s01.heightVariation) * w01 + static_cast<int64_t>(s11.heightVariation) * w11) >> 16);

    const int32_t biomeOffset = clampQ16(biomeBase * 16, -18 * 65536, 24 * 65536);
    int32_t relief = clampQ16(mulQ16(biomeVar, 49152) + 9830, 9830, 75366); // *0.75 + 0.15, [0.15, 1.15]
    if (biomeBase < 0)
        relief = mulQ16(relief, 36045); // * 0.55
    const int32_t detailAmplitude = amplitude * (7864 + mulQ16(relief, 7864)); // amp * (0.12 + relief * 0.12), Q16
    return baseHeight * 65536 + biomeOffset + amplitude * mulQ16(continental, relief) + mulQ16(detail, detailAmplitude);
}

// The two detail octaves (wavelengths 32 and 16 blocks), normalised.
inline int32_t detailQ16(const unsigned char *perm, const Axis *detailX, const Axis *detailZ)
{
    const int32_t d0 = perlin2Q16(perm, detailX[0], detailZ[0]);
    const int32_t d1 = perlin2Q16(perm, detailX[1], detailZ[1]);
    return mulQ16(d0 + (d1 >> 1), 43691); // / 1.5
}

// The three coarse continental octaves (wavelengths 128, 64 and 32 blocks),
// weighted 1, 1/2, 1/4 and not yet normalised.
inline int32_t continentalCoarseQ16(const unsigned char *perm, const Axis *continentalX, const Axis *continentalZ)
{
    const int32_t c0 = perlin2Q16(perm, continentalX[0], continentalZ[0]);
    const int32_t c1 = perlin2Q16(perm, continentalX[1], continentalZ[1]);
    const int32_t c2 = perlin2Q16(perm, continentalX[2], continentalZ[2]);
    return c0 + (c1 >> 1) + (c2 >> 2);
}

// fractionX/Z in Q16 (0..65535). Returns the surface height in Q16 and the
// normalised detail octave sum in `detailOut` (Q16, about -1..1). The terrain of
// worlds made before the "Terrain generation" option: unchanged, so their old
// and new chunks still meet without a step.
inline int32_t surfaceHeightQ16(const unsigned char *perm,
    const Axis *continentalX, const Axis *continentalZ, const Axis *detailX, const Axis *detailZ,
    const Shape &s00, const Shape &s10, const Shape &s01, const Shape &s11,
    int32_t fractionX, int32_t fractionZ, int32_t baseHeight, int32_t amplitude, int32_t &detailOut)
{
#if DSI_SIMPLIFIED_DROP_FINEST_CONTINENTAL
    const int32_t continental = mulQ16(continentalCoarseQ16(perm, continentalX, continentalZ), 37449); // / 1.75
#else
    const int32_t c3 = perlin2Q16(perm, continentalX[3], continentalZ[3]);
    const int32_t continental = mulQ16(continentalCoarseQ16(perm, continentalX, continentalZ) + (c3 >> 3), 34953); // / 1.875
#endif
#if DSI_SIMPLIFIED_DROP_FINE_DETAIL
    const int32_t detail = perlin2Q16(perm, detailX[0], detailZ[0]);
#else
    const int32_t detail = detailQ16(perm, detailX, detailZ);
#endif
    detailOut = detail;
    return surfaceFromNoiseQ16(continental, detail, s00, s10, s01, s11, fractionX, fractionZ, baseHeight, amplitude);
}

// Simplified worlds made with the option (WorldGenProfile::kSimplified): the
// three coarse continental octaves are not evaluated per column but at the
// chunk's 5x5 lattice points (every 4 blocks, shared with the neighbouring
// chunks) and interpolated in between -- their shortest wavelength is 32
// blocks, so a 4-block lattice follows them to well under a block. Only the
// finest continental octave and the two detail octaves stay per column: 768
// noise evaluations a chunk instead of 1536, and 75 at the lattice.
// coarse00..11: continentalCoarseQ16() at the cell's four lattice corners.
inline int32_t surfaceHeightLightQ16(const unsigned char *perm,
    int32_t coarse00, int32_t coarse10, int32_t coarse01, int32_t coarse11,
    const Axis &finestX, const Axis &finestZ, const Axis *detailX, const Axis *detailZ,
    const Shape &s00, const Shape &s10, const Shape &s01, const Shape &s11,
    int32_t fractionX, int32_t fractionZ, int32_t baseHeight, int32_t amplitude, int32_t &detailOut)
{
    const int32_t near = coarse00 + mulQ16(fractionX, coarse10 - coarse00);
    const int32_t far = coarse01 + mulQ16(fractionX, coarse11 - coarse01);
    const int32_t coarse = near + mulQ16(fractionZ, far - near);
#if DSI_SIMPLIFIED_DROP_FINEST_CONTINENTAL
    // Without the finest continental octave: the coarse three, normalised.
    (void)finestX; (void)finestZ;
    const int32_t continental = mulQ16(coarse, 37449); // / 1.75
#else
    const int32_t c3 = perlin2Q16(perm, finestX, finestZ);
    const int32_t continental = mulQ16(coarse + (c3 >> 3), 34953); // / 1.875
#endif
#if DSI_SIMPLIFIED_DROP_FINE_DETAIL
    // Only the 32-block detail octave (the 16-block one left out).
    const int32_t detail = perlin2Q16(perm, detailX[0], detailZ[0]);
#else
    const int32_t detail = detailQ16(perm, detailX, detailZ);
#endif
    detailOut = detail;
    return surfaceFromNoiseQ16(continental, detail, s00, s10, s01, s11, fractionX, fractionZ, baseHeight, amplitude);
}
} // namespace DsiHeightmap
