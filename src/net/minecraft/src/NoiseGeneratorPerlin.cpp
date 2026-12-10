#include "NoiseGeneratorPerlin.h"

#include "MathHelper.h"
#include "platform/PlatformCompat.h"

#if PLATFORM_FLOAT_TERRAIN_NOISE
#include <cstdint>
#include <cstring>
#endif

namespace
{
int_t floorPerlinCoord(terrain_coord_real_t value)
{
#if PLATFORM_FLOAT_TERRAIN_NOISE
    return MathHelper::floor_float(value);
#else
    return MathHelper::floor_double(value);
#endif
}

#if PLATFORM_FLOAT_TERRAIN_NOISE
// grad()/getBlockMetadata() select between float operands based on bits of a
// pseudo-random hash (the low 4 bits of a permutation-table entry), so the
// branch a `? :` compiles to is essentially unpredictable on real hardware --
// worst case for the EE's simple in-order pipeline, called ~4 times per unique
// noise cell. whenSet/whenClear are returned bit-for-bit unchanged (not
// reconstructed from arithmetic), so this cannot introduce any rounding
// difference versus the branchy form it replaces.
inline float selectBits(std::uint32_t mask, float whenSet, float whenClear)
{
    std::uint32_t a, b;
    std::memcpy(&a, &whenSet, sizeof(a));
    std::memcpy(&b, &whenClear, sizeof(b));
    const std::uint32_t r = (a & mask) | (b & ~mask);
    float result;
    std::memcpy(&result, &r, sizeof(result));
    return result;
}

// 0 or 1 -> 0x00000000 or 0xFFFFFFFF, via two's-complement negation.
inline std::uint32_t maskFromBit(int_t bit)
{
    return static_cast<std::uint32_t>(-static_cast<std::int32_t>(bit));
}
#endif
}


#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN)
// Fixed-point (Q16) lattice noise for the array path. The DSi's ARM9 has no
// FPU: every float add/multiply above is a ~30-80 cycle library call, and
// this loop was most of a chunk's generation in every dimension (a Nether
// chunk ~60M instructions, an End chunk ~275 ms, 80% of it here). The
// coordinates go to Q16 once per column/run straight from the float's bits,
// the fade curve, gradients and lerps are integer, and only the final
// accumulate into the float field stays float. Same lattice, hashes and
// gradients; the result differs from the float path by float rounding only.
namespace
{
// floor(v * 65536) of a float, from its bits (no soft-float call).
inline std::int64_t floatToQ16Floor(float v)
{
    std::uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    if (exp < -17)
        return (bits >> 31) != 0u && (bits & 0x7FFFFFFFu) != 0u ? -1 : 0;
    const std::int64_t mant = static_cast<std::int64_t>((bits & 0x7FFFFFu) | 0x800000u);
    const int shift = exp - 7; // value * 2^16 = mant * 2^(exp - 23 + 16)
    std::int64_t mag;
    bool lost = false;
    if (shift >= 0)
        mag = shift >= 39 ? (static_cast<std::int64_t>(1) << 62) : (mant << shift);
    else
    {
        mag = mant >> (-shift);
        lost = (mant & ((static_cast<std::int64_t>(1) << (-shift)) - 1)) != 0;
    }
    if ((bits >> 31) != 0u)
        return lost ? -mag - 1 : -mag;
    return mag;
}

inline std::int32_t fadeQ16(std::int32_t f)
{
    // f^3 (f (6f - 15) + 10), f in [0, 65536)
    const std::int64_t t = ((static_cast<std::int64_t>(f) * (6 * f - 15 * 65536)) >> 16) + 10 * 65536;
    const std::int64_t f2 = (static_cast<std::int64_t>(f) * f) >> 16;
    const std::int64_t f3 = (f2 * f) >> 16;
    return static_cast<std::int32_t>((f3 * t) >> 16);
}

inline std::int32_t lerpQ16(std::int32_t t, std::int32_t a, std::int32_t b)
{
    return a + static_cast<std::int32_t>((static_cast<std::int64_t>(t) * (b - a)) >> 16);
}

inline std::int32_t gradQ16(int_t hash, std::int32_t x, std::int32_t y, std::int32_t z)
{
    const int_t j = hash & 0xf;
    const std::int32_t u = j >= 8 ? y : x;
    const std::int32_t v = j >= 4 ? (j != 12 && j != 14 ? z : x) : y;
    return ((j & 1) != 0 ? -u : u) + ((j & 2) != 0 ? -v : v);
}

// gradQ16() split for dsiAddDensityOctave(): the y coefficient of each of the
// 16 gradients (-1, 0 or 1); the x and z part is tabulated per lattice column
// there.
alignas(4) const std::int8_t kGradYQ16[16] = {1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1, 1, -1, 1, -1};

// lerpQ16() for dsiAddDensityOctave(). Written as lerpQ16() the compiler keeps
// a loop-invariant t sign-extended in two registers and multiplies 64 x 32
// (mul, mla, umull and the fix-ups, 8 instructions); this is the one smull.
#if defined(__arm__)
__attribute__((target("arm"), always_inline))
#endif
inline std::int32_t lerpSmullQ16(std::int32_t t, std::int32_t a, std::int32_t b)
{
#if defined(__arm__)
    std::int32_t lo, hi;
    const std::int32_t d = b - a;
    __asm__("smull %0, %1, %2, %3" : "=&r"(lo), "=&r"(hi) : "r"(t), "r"(d));
    return a + static_cast<std::int32_t>((static_cast<std::uint32_t>(lo) >> 16) | (static_cast<std::uint32_t>(hi) << 16));
#else
    return lerpQ16(t, a, b);
#endif
}

// table[h] = gx(h) * x + gz(h) * z for the 16 gradients.
inline void fillGradXZ(std::int32_t *t, std::int32_t x, std::int32_t z)
{
    t[0] = x;      t[1] = -x;     t[2] = x;      t[3] = -x;
    t[4] = x + z;  t[5] = z - x;  t[6] = x - z;  t[7] = -x - z;
    t[8] = z;      t[9] = z;      t[10] = -z;    t[11] = -z;
    t[12] = x;     t[13] = z;     t[14] = -x;    t[15] = -z;
}

// The 2D variant (getBlockMetadata()): x, z.
inline std::int32_t grad2Q16(int_t hash, std::int32_t x, std::int32_t z)
{
    const int_t j = hash & 0xf;
    const std::int32_t u = (j & 8) != 0 ? 0 : x;
    const std::int32_t v = j >= 4 ? (j != 12 && j != 14 ? z : x) : 0;
    return ((j & 1) != 0 ? -u : u) + ((j & 2) != 0 ? -v : v);
}
}
#endif

NoiseGeneratorPerlin::NoiseGeneratorPerlin()
{
    Random r;
    *this = NoiseGeneratorPerlin(r);
}

NoiseGeneratorPerlin::NoiseGeneratorPerlin(Random &random)
{
#if PLATFORM_FLOAT_TERRAIN_NOISE
    xCoord = static_cast<perlin_real_t>(random.nextDoubleFloat()) * 256.0f;
    yCoord = static_cast<perlin_real_t>(random.nextDoubleFloat()) * 256.0f;
    zCoord = static_cast<perlin_real_t>(random.nextDoubleFloat()) * 256.0f;
#else
    xCoord = random.nextDouble() * 256.0;
    yCoord = random.nextDouble() * 256.0;
    zCoord = random.nextDouble() * 256.0;
#endif
    permutations.fill(0);
    for (int_t i = 0; i < 256; i++)
        permutations[i] = static_cast<perm_t>(i);
    for (int_t j = 0; j < 256; j++)
    {
        int_t k = random.nextInt(256 - j) + j;
        int_t l = permutations[j];
        permutations[j] = permutations[k];
        permutations[k] = l;
        permutations[j + 256] = permutations[j];
    }
}

perlin_real_t NoiseGeneratorPerlin::lerp(perlin_real_t d, perlin_real_t d1, perlin_real_t d2)
{
    return d1 + d * (d2 - d1);
}

perlin_real_t NoiseGeneratorPerlin::getBlockMetadata(int_t i, perlin_real_t d, perlin_real_t d1)
{
#if PLATFORM_FLOAT_TERRAIN_NOISE
    const int_t j = i & 0xf;
    const std::uint32_t b0 = maskFromBit(j & 1);
    const std::uint32_t b1 = maskFromBit((j >> 1) & 1);
    const std::uint32_t b2 = maskFromBit((j >> 2) & 1);
    const std::uint32_t b3 = maskFromBit((j >> 3) & 1);
    const std::uint32_t below4 = ~(b2 | b3);      // j < 4
    const std::uint32_t is12or14 = b3 & b2 & ~b0;  // j == 12 or j == 14

    const float term1 = selectBits(b3, 0.0f, d);
    const float term2 = selectBits(below4, 0.0f, selectBits(is12or14, d, d1));
    const float signedTerm1 = selectBits(b0, -term1, term1);
    const float signedTerm2 = selectBits(b1, -term2, term2);
    return signedTerm1 + signedTerm2;
#else
    int_t j = i & 0xf;
    perlin_real_t d2 = (float)(1 - ((j & 8) >> 3)) * d;
    perlin_real_t d3 = j >= 4 ? (j != 12 && j != 14 ? d1 : d) : 0.0f;
    return ((j & 1) != 0 ? -d2 : d2) + ((j & 2) != 0 ? -d3 : d3);
#endif
}

perlin_real_t NoiseGeneratorPerlin::grad(int_t i, perlin_real_t d, perlin_real_t d1, perlin_real_t d2)
{
#if PLATFORM_FLOAT_TERRAIN_NOISE
    const int_t j = i & 0xf;
    const std::uint32_t b0 = maskFromBit(j & 1);
    const std::uint32_t b1 = maskFromBit((j >> 1) & 1);
    const std::uint32_t b2 = maskFromBit((j >> 2) & 1);
    const std::uint32_t b3 = maskFromBit((j >> 3) & 1);
    const std::uint32_t below4 = ~(b2 | b3);      // j < 4
    const std::uint32_t is12or14 = b3 & b2 & ~b0;  // j == 12 or j == 14

    const float u = selectBits(b3, d1, d);
    const float v = selectBits(below4, d1, selectBits(is12or14, d, d2));
    const float signedU = selectBits(b0, -u, u);
    const float signedV = selectBits(b1, -v, v);
    return signedU + signedV;
#else
    int_t j = i & 0xf;
    perlin_real_t d3 = j >= 8 ? d1 : d;
    perlin_real_t d4 = j >= 4 ? (j != 12 && j != 14 ? d2 : d) : d1;
    return ((j & 1) != 0 ? -d3 : d3) + ((j & 2) != 0 ? -d4 : d4);
#endif
}

perlin_real_t NoiseGeneratorPerlin::getDropItemId(perlin_real_t d, perlin_real_t d1)
{
    return generateNoise(d, d1, (perlin_real_t)0.0f);
}

perlin_real_t NoiseGeneratorPerlin::generateNoise(perlin_real_t d, perlin_real_t d1, perlin_real_t d2)
{
    const terrain_coord_real_t d3 = (terrain_coord_real_t)d + (terrain_coord_real_t)xCoord;
    const terrain_coord_real_t d4 = (terrain_coord_real_t)d1 + (terrain_coord_real_t)yCoord;
    const terrain_coord_real_t d5 = (terrain_coord_real_t)d2 + (terrain_coord_real_t)zCoord;
    int_t i = floorPerlinCoord(d3);
    int_t j = floorPerlinCoord(d4);
    int_t k = floorPerlinCoord(d5);
    int_t l = i & 0xff, i1 = j & 0xff, j1 = k & 0xff;
    perlin_real_t fx = (perlin_real_t)(d3 - i);
    perlin_real_t fy = (perlin_real_t)(d4 - j);
    perlin_real_t fz = (perlin_real_t)(d5 - k);
    perlin_real_t d6 = fx*fx*fx*(fx*(fx*6.0f-15.0f)+10.0f);
    perlin_real_t d7 = fy*fy*fy*(fy*(fy*6.0f-15.0f)+10.0f);
    perlin_real_t d8 = fz*fz*fz*(fz*(fz*6.0f-15.0f)+10.0f);
    int_t k1 = permutations[l] + i1;
    int_t l1 = permutations[k1] + j1;
    int_t i2 = permutations[k1+1] + j1;
    int_t j2 = permutations[l+1] + i1;
    int_t k2 = permutations[j2] + j1;
    int_t l2 = permutations[j2+1] + j1;
    return lerp(d8,
        lerp(d7,
            lerp(d6, grad(permutations[l1],fx,fy,fz), grad(permutations[k2],fx-1.0f,fy,fz)),
            lerp(d6, grad(permutations[i2],fx,fy-1.0f,fz), grad(permutations[l2],fx-1.0f,fy-1.0f,fz))),
        lerp(d7,
            lerp(d6, grad(permutations[l1+1],fx,fy,fz-1.0f), grad(permutations[k2+1],fx-1.0f,fy,fz-1.0f)),
            lerp(d6, grad(permutations[i2+1],fx,fy-1.0f,fz-1.0f), grad(permutations[l2+1],fx-1.0f,fy-1.0f,fz-1.0f))));
}

// DSi: the lattice-noise loop the terrain heightmap's octaves run through
// (the BaseTerrain stage was the 27ms step), a few KB of code whose floating-point helper calls would otherwise
// compete with it for the 8KB instruction cache. PLATFORM_FAST_CODE is
// ITCM_CODE there and nothing elsewhere; a size that does not fit is a
// link error, not a runtime fault.
#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN)
// Out of line on purpose: the ITCM has no room for it inside the hot
// getCanSpawnHere() (link error "region itcm overflowed by 1968 bytes").
// The fixed-point lattice loop of one octave; sink(index, n) takes each
// sample's Q16 noise (getCanSpawnHereFixed() and dsiAddFixedOctaveQ()).
template <class Sink>
__attribute__((always_inline)) inline void NoiseGeneratorPerlin::fixedOctaveLoop(perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
                                      int_t i, int_t j, int_t k,
                                      perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, Sink sink) const
{
    {
        const std::int64_t qx0 = floatToQ16Floor((float)d + (float)xCoord);
        const std::int64_t qy0 = floatToQ16Floor((float)d1 + (float)yCoord);
        const std::int64_t qz0 = floatToQ16Floor((float)d2 + (float)zCoord);
        const std::int64_t sx = floatToQ16Floor((float)d3);
        const std::int64_t sy = floatToQ16Floor((float)d4);
        const std::int64_t sz = floatToQ16Floor((float)d5);
        const perm_t *perm = permutations.data();
        if (j == 1)
        {
            int_t idx = 0;
            std::int64_t qx = qx0 - sx;
            for (int_t i4 = 0; i4 < i; i4++)
            {
                qx += sx; // qx0 + sx * i4, without a 64-bit multiply
                const int_t k4 = static_cast<int_t>(qx >> 16) & 0xff;
                const std::int32_t fx = static_cast<std::int32_t>(qx & 0xFFFF);
                const std::int32_t ux = fadeQ16(fx);
                std::int64_t qz = qz0 - sz;
                for (int_t l4 = 0; l4 < k; l4++)
                {
                    qz += sz;
                    const int_t l5 = static_cast<int_t>(qz >> 16) & 0xff;
                    const std::int32_t fz = static_cast<std::int32_t>(qz & 0xFFFF);
                    const std::int32_t uz = fadeQ16(fz);
                    const int_t l = perm[k4];
                    const int_t j1 = perm[l] + l5;
                    const int_t k1 = perm[k4 + 1];
                    const int_t l1 = perm[k1] + l5;
                    const std::int32_t a = lerpQ16(ux, grad2Q16(perm[j1], fx, fz), gradQ16(perm[l1], fx - 65536, 0, fz));
                    const std::int32_t b = lerpQ16(ux, gradQ16(perm[j1 + 1], fx, 0, fz - 65536),
                        gradQ16(perm[l1 + 1], fx - 65536, 0, fz - 65536));
                    sink(idx++, lerpQ16(uz, a, b));
                }
            }
            return;
        }
        int_t idx = 0;
        int_t lastY = -1;
        std::int32_t c13 = 0, c15 = 0, c16 = 0, c18 = 0;
        std::int64_t qx = qx0 - sx;
        for (int_t i5 = 0; i5 < i; i5++)
        {
            qx += sx;
            const int_t i6 = static_cast<int_t>(qx >> 16) & 0xff;
            const std::int32_t fx = static_cast<std::int32_t>(qx & 0xFFFF);
            const std::int32_t ux = fadeQ16(fx);
            std::int64_t qz = qz0 - sz;
            for (int_t j6 = 0; j6 < k; j6++)
            {
                qz += sz;
                const int_t l6 = static_cast<int_t>(qz >> 16) & 0xff;
                const std::int32_t fz = static_cast<std::int32_t>(qz & 0xFFFF);
                const std::int32_t uz = fadeQ16(fz);
                std::int64_t qy = qy0;
                for (int_t i7 = 0; i7 < j; i7++, qy += sy)
                {
                    const int_t k7 = static_cast<int_t>(qy >> 16) & 0xff;
                    const std::int32_t fy = static_cast<std::int32_t>(qy & 0xFFFF);
                    const std::int32_t uy = fadeQ16(fy);
                    if (i7 == 0 || k7 != lastY)
                    {
                        // As the float/Java loop: the eight corner gradients
                        // are taken once per y cell, with the fy of the cell's
                        // first sample, and reused for the rest of the cell.
                        lastY = k7;
                        const int_t j2 = perm[i6] + k7, k2 = perm[j2] + l6, l2 = perm[j2 + 1] + l6;
                        const int_t i3 = perm[i6 + 1] + k7, k3 = perm[i3] + l6, l3 = perm[i3 + 1] + l6;
                        c13 = lerpQ16(ux, gradQ16(perm[k2], fx, fy, fz), gradQ16(perm[k3], fx - 65536, fy, fz));
                        c15 = lerpQ16(ux, gradQ16(perm[l2], fx, fy - 65536, fz), gradQ16(perm[l3], fx - 65536, fy - 65536, fz));
                        c16 = lerpQ16(ux, gradQ16(perm[k2 + 1], fx, fy, fz - 65536), gradQ16(perm[k3 + 1], fx - 65536, fy, fz - 65536));
                        c18 = lerpQ16(ux, gradQ16(perm[l2 + 1], fx, fy - 65536, fz - 65536), gradQ16(perm[l3 + 1], fx - 65536, fy - 65536, fz - 65536));
                    }
                    const std::int32_t e13 = c13, e15 = c15, e16 = c16, e18 = c18;
                    const std::int32_t n = lerpQ16(uz, lerpQ16(uy, e13, e15), lerpQ16(uy, e16, e18));
                    sink(idx++, n);
                }
            }
        }
        return;
    }
}
#endif

__attribute__((target("arm")))
void NoiseGeneratorPerlin::getCanSpawnHereFixed(TerrainNoiseBuffer &ad, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
                                      int_t i, int_t j, int_t k,
                                      perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, perlin_real_t d6)
{
    const float ampQ = ((float)1.0f / (float)d6) * (1.0f / 65536.0f);
    terrain_noise_real_t *out = ad.data();
    fixedOctaveLoop(d, d1, d2, i, j, k, d3, d4, d5, [out, ampQ](int_t index, std::int32_t n) {
        out[index] += (terrain_noise_real_t)((float)n * ampQ);
    });
}

// The same octave added in integers: n * 2^shift into acc (Q16). See
// NoiseGeneratorOctaves::generateNoiseOctavesFloat() for why the sum, turned
// into a float once, is the float path's value exactly.
__attribute__((target("arm")))
void NoiseGeneratorPerlin::dsiAddFixedOctaveQ(std::int32_t *acc, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
                                      int_t i, int_t j, int_t k,
                                      perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, int_t shift) const
{
    fixedOctaveLoop(d, d1, d2, i, j, k, d3, d4, d5, [acc, shift](int_t index, std::int32_t n) {
        acc[index] += static_cast<std::int32_t>(static_cast<std::uint32_t>(n) << shift);
    });
}

#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN)
// The Nether/End density octave. Against getCanSpawnHereFixed() above, which
// it replaces for those two generators:
//  - the sum over the octaves is kept in integers (the float path converted,
//    scaled and added every sample of every octave in soft-float: half of the
//    instructions of a Nether chunk's noise);
//  - everything that depends on y alone -- the cell, the fraction, its fade
//    curve, where a run of samples in one cell starts -- is worked out once an
//    octave instead of once a sample (17 or 33 of them, not 425 or 297);
//  - it is called octave by octave over the whole field, so one 512-byte
//    permutation table stays in the data cache for all the columns;
//  - samples the caller will not read are skipped (mask).
// The lattice points, the gradients and the "corner gradients taken with the
// first sample of a y cell" quirk are those of the loop above.
__attribute__((target("arm")))
void NoiseGeneratorPerlin::dsiAddDensityOctave(std::int32_t *acc, int_t x0, int_t z0, int_t sizeX, int_t sizeY,
                                               int_t sizeZ, std::uint32_t scaleXQ16, std::uint32_t scaleYQ16,
                                               std::uint32_t scaleZQ16, int_t octave,
                                               const std::uint64_t *mask) const
{
    enum { kMaxY = 40 };
    if (sizeY > kMaxY)
        sizeY = kMaxY;
    const perm_t *p = permutations.data();
    const std::int64_t offX = floatToQ16Floor(static_cast<float>(xCoord));
    const std::int64_t offY = floatToQ16Floor(static_cast<float>(yCoord));
    const std::int64_t offZ = floatToQ16Floor(static_cast<float>(zCoord));

    // Per y: lattice cell, fade of the fraction, and the fraction of the first
    // sample of the run of equal cells it belongs to.
    std::uint8_t cellY[kMaxY];
    std::uint8_t runOf[kMaxY];
    std::int32_t fadeY[kMaxY];
    std::int32_t runFy[kMaxY];
    {
        int_t last = -1;
        int_t run = 0;
        std::int32_t first = 0;
        for (int_t y = 0; y < sizeY; ++y)
        {
            const std::int64_t qy = ((static_cast<std::int64_t>(y) * scaleYQ16) >> octave) + offY;
            const int_t cell = static_cast<int_t>(qy >> 16) & 0xff;
            const std::int32_t fy = static_cast<std::int32_t>(qy & 0xFFFF);
            if (y == 0 || cell != last)
            {
                last = cell;
                first = fy;
                ++run;
            }
            cellY[y] = static_cast<std::uint8_t>(cell);
            runOf[y] = static_cast<std::uint8_t>(run);
            fadeY[y] = fadeQ16(fy);
            runFy[y] = first;
        }
    }
    // n is Q16 and weighs 2^octave; acc is in 1/256.
    const int up = octave > 8 ? octave - 8 : 0;
    const int down = octave < 8 ? 8 - octave : 0;

    // A lattice cell has eight corner gradients, and at most of these octaves
    // every sample falls in a cell of its own, so the corners are the cost:
    // the branches of gradQ16() were ~25 instructions each with the spills.
    // gradQ16(h, x, y, z) is gx(h) x + gy(h) y + gz(h) z with coefficients of
    // -1, 0 or 1, and x and z are the same down a column: their part is
    // tabulated once a column for the four (x, z) corner pairs, which leaves a
    // corner two loads and a multiply-add. Same integers as gradQ16().
    struct
    {
        std::int8_t gy[16];     // kGradYQ16, next to the tables it is read with
        std::int32_t xz[4][16]; // [x corner * 2 + z corner]
    } gradStorage;
    std::memcpy(gradStorage.gy, kGradYQ16, sizeof(gradStorage.gy));
    // Through a register the compiler cannot see through: addressed from sp,
    // each table read was rebuilt from sp and a constant (four instructions
    // for the one byte of gy).
    auto *gradPtr = &gradStorage;
#if defined(__arm__)
    __asm__("" : "+r"(gradPtr));
#endif
    auto &grad = *gradPtr;
    for (int_t ix = 0; ix < sizeX; ++ix)
    {
        const std::int64_t qx = ((static_cast<std::int64_t>(x0 + ix) * scaleXQ16) >> octave) + offX;
        const int_t cx = static_cast<int_t>(qx >> 16) & 0xff;
        const std::int32_t fx = static_cast<std::int32_t>(qx & 0xFFFF);
        const std::int32_t ux = fadeQ16(fx);
        const int_t pa = p[cx];
        const int_t pb = p[cx + 1];
        for (int_t iz = 0; iz < sizeZ; ++iz)
        {
            const int_t column = ix * sizeZ + iz;
            std::uint64_t wanted = mask != nullptr ? mask[column] : ~static_cast<std::uint64_t>(0);
            if (sizeY < 64)
                wanted &= (static_cast<std::uint64_t>(1) << sizeY) - 1u;
            if (wanted == 0u)
                continue;
            std::int32_t *out = acc + column * sizeY;
            const std::int64_t qz = ((static_cast<std::int64_t>(z0 + iz) * scaleZQ16) >> octave) + offZ;
            const int_t cz = static_cast<int_t>(qz >> 16) & 0xff;
            const std::int32_t fz = static_cast<std::int32_t>(qz & 0xFFFF);
            const std::int32_t uz = fadeQ16(fz);
            fillGradXZ(grad.xz[0], fx, fz);
            fillGradXZ(grad.xz[1], fx, fz - 65536);
            fillGradXZ(grad.xz[2], fx - 65536, fz);
            fillGradXZ(grad.xz[3], fx - 65536, fz - 65536);
            int_t cachedRun = 0;
            std::int32_t c13 = 0, c15 = 0, c16 = 0, c18 = 0;
            std::uint32_t bits = static_cast<std::uint32_t>(wanted);
            const std::uint32_t bitsHigh = static_cast<std::uint32_t>(wanted >> 32);
            for (int_t y = 0; y < sizeY; ++y, bits >>= 1)
            {
                if (y == 32)
                    bits = bitsHigh;
                if ((bits & 1u) == 0u)
                    continue;
                if (runOf[y] != cachedRun)
                {
                    cachedRun = runOf[y];
                    const int_t cy = cellY[y];
                    const perm_t *pj = p + pa + cy;
                    const perm_t *pi = p + pb + cy;
                    std::int32_t fy = runFy[y];
                    const perm_t *ka = p + pj[0] + cz;
                    const perm_t *kb = p + pi[0] + cz;
                    int_t h0 = ka[0] & 0xf, h1 = kb[0] & 0xf;
                    c13 = lerpSmullQ16(ux, grad.xz[0][h0] + grad.gy[h0] * fy, grad.xz[2][h1] + grad.gy[h1] * fy);
                    h0 = ka[1] & 0xf;
                    h1 = kb[1] & 0xf;
                    c16 = lerpSmullQ16(ux, grad.xz[1][h0] + grad.gy[h0] * fy, grad.xz[3][h1] + grad.gy[h1] * fy);
                    fy -= 65536;
                    ka = p + pj[1] + cz;
                    kb = p + pi[1] + cz;
                    h0 = ka[0] & 0xf;
                    h1 = kb[0] & 0xf;
                    c15 = lerpSmullQ16(ux, grad.xz[0][h0] + grad.gy[h0] * fy, grad.xz[2][h1] + grad.gy[h1] * fy);
                    h0 = ka[1] & 0xf;
                    h1 = kb[1] & 0xf;
                    c18 = lerpSmullQ16(ux, grad.xz[1][h0] + grad.gy[h0] * fy, grad.xz[3][h1] + grad.gy[h1] * fy);
                }
                const std::int32_t uy = fadeY[y];
                const std::int32_t n =
                    lerpSmullQ16(uz, lerpSmullQ16(uy, c13, c15), lerpSmullQ16(uy, c16, c18));
                out[y] += (n * (1 << up)) >> down;
            }
        }
    }
}
#endif

#if defined(DSI_PLATFORM)
// ARM, not Thumb: the fixed-point path's 64-bit products are one smull here
// and a __muldi3 library call in Thumb code (30% of an emulated Nether chunk).
__attribute__((target("arm")))
#endif
PLATFORM_FAST_CODE void NoiseGeneratorPerlin::getCanSpawnHere(TerrainNoiseBuffer &ad, perlin_real_t d, perlin_real_t d1, perlin_real_t d2,
                                      int_t i, int_t j, int_t k,
                                      perlin_real_t d3, perlin_real_t d4, perlin_real_t d5, perlin_real_t d6)
{
#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN)
    getCanSpawnHereFixed(ad, d, d1, d2, i, j, k, d3, d4, d5, d6);
    return;
#endif
    const terrain_coord_real_t baseX = (terrain_coord_real_t)d;
    const terrain_coord_real_t baseY = (terrain_coord_real_t)d1;
    const terrain_coord_real_t baseZ = (terrain_coord_real_t)d2;
    const terrain_coord_real_t scaleX = (terrain_coord_real_t)d3;
    const terrain_coord_real_t scaleY = (terrain_coord_real_t)d4;
    const terrain_coord_real_t scaleZ = (terrain_coord_real_t)d5;
    const terrain_coord_real_t coordX = (terrain_coord_real_t)xCoord;
    const terrain_coord_real_t coordY = (terrain_coord_real_t)yCoord;
    const terrain_coord_real_t coordZ = (terrain_coord_real_t)zCoord;

    if (j == 1)
    {
        int_t j3 = 0;
        perlin_real_t amp = (perlin_real_t)1.0f / d6;
        for (int_t i4 = 0; i4 < i; i4++)
        {
            terrain_coord_real_t d14 = baseX + (terrain_coord_real_t)i4 * scaleX + coordX;
            int_t j4 = floorPerlinCoord(d14);
            int_t k4 = j4 & 0xff;
            perlin_real_t fx = (perlin_real_t)(d14 - j4);
            perlin_real_t d17 = fx*fx*fx*(fx*(fx*6.0f-15.0f)+10.0f);
            for (int_t l4 = 0; l4 < k; l4++)
            {
                terrain_coord_real_t d19 = baseZ + (terrain_coord_real_t)l4 * scaleZ + coordZ;
                int_t j5 = floorPerlinCoord(d19);
                int_t l5 = j5 & 0xff;
                perlin_real_t fz = (perlin_real_t)(d19 - j5);
                perlin_real_t d21 = fz*fz*fz*(fz*(fz*6.0f-15.0f)+10.0f);
                int_t l  = permutations[k4] + 0;
                int_t j1 = permutations[l] + l5;
                int_t k1 = permutations[k4+1] + 0;
                int_t l1 = permutations[k1] + l5;
                perlin_real_t d9 = lerp(d17, getBlockMetadata(permutations[j1],fx,fz), grad(permutations[l1],fx-1.0f,0.0f,fz));
                perlin_real_t d11 = lerp(d17, grad(permutations[j1+1],fx,0.0f,fz-1.0f), grad(permutations[l1+1],fx-1.0f,0.0f,fz-1.0f));
                ad[j3++] += (terrain_noise_real_t)(lerp(d21, d9, d11) * amp);
            }
        }
        return;
    }
    int_t i1 = 0;
    perlin_real_t amp = (perlin_real_t)1.0f / d6;
    int_t i2 = -1;
    perlin_real_t d13=0, d15=0, d16=0, d18=0;
    for (int_t i5 = 0; i5 < i; i5++)
    {
        terrain_coord_real_t d20 = baseX + (terrain_coord_real_t)i5 * scaleX + coordX;
        int_t k5 = floorPerlinCoord(d20);
        int_t i6 = k5 & 0xff;
        perlin_real_t fx = (perlin_real_t)(d20 - k5);
        perlin_real_t d22 = fx*fx*fx*(fx*(fx*6.0f-15.0f)+10.0f);
        for (int_t j6 = 0; j6 < k; j6++)
        {
            terrain_coord_real_t d24 = baseZ + (terrain_coord_real_t)j6 * scaleZ + coordZ;
            int_t k6 = floorPerlinCoord(d24);
            int_t l6 = k6 & 0xff;
            perlin_real_t fz = (perlin_real_t)(d24 - k6);
            perlin_real_t d25 = fz*fz*fz*(fz*(fz*6.0f-15.0f)+10.0f);
            for (int_t i7 = 0; i7 < j; i7++)
            {
                terrain_coord_real_t d26 = baseY + (terrain_coord_real_t)i7 * scaleY + coordY;
                int_t j7 = floorPerlinCoord(d26);
                int_t k7 = j7 & 0xff;
                perlin_real_t fy = (perlin_real_t)(d26 - j7);
                perlin_real_t d27 = fy*fy*fy*(fy*(fy*6.0f-15.0f)+10.0f);
                if (i7 == 0 || k7 != i2)
                {
                    i2 = k7;
                    int_t j2 = permutations[i6]+k7, k2=permutations[j2]+l6, l2=permutations[j2+1]+l6;
                    int_t i3 = permutations[i6+1]+k7, k3=permutations[i3]+l6, l3=permutations[i3+1]+l6;
                    d13 = lerp(d22, grad(permutations[k2],fx,fy,fz), grad(permutations[k3],fx-1.0f,fy,fz));
                    d15 = lerp(d22, grad(permutations[l2],fx,fy-1.0f,fz), grad(permutations[l3],fx-1.0f,fy-1.0f,fz));
                    d16 = lerp(d22, grad(permutations[k2+1],fx,fy,fz-1.0f), grad(permutations[k3+1],fx-1.0f,fy,fz-1.0f));
                    d18 = lerp(d22, grad(permutations[l2+1],fx,fy-1.0f,fz-1.0f), grad(permutations[l3+1],fx-1.0f,fy-1.0f,fz-1.0f));
                }
                ad[i1++] += (terrain_noise_real_t)(lerp(d25, lerp(d27,d13,d15), lerp(d27,d16,d18)) * amp);
            }
        }
    }
}
