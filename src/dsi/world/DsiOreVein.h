#pragma once

#include <cstddef>
#include <cstdint>
#if defined(__NDS__) && defined(ARM9)
#include <nds/arm9/math.h>
#endif

// Ore vein carving in 16.16 fixed point, for WorldGenMinable on the DSi.
//
// Log e05ef249 (178 generated chunks): decoration is 55 ms of a chunk's 124 ms,
// and the vein steps are ~43 of those -- coal 964 us per 16-block vein, iron
// 492, dirt 2133 (see WorldGenMinable.cpp). A vein step has no voxel work worth
// the name (a handful of cells); what it costs is ~110 soft-float operations
// (~70 cycles each on the FPU-less ARM9): three divisions, six floors, the
// interpolation, the sine, and three tables of squares. This does the same
// arithmetic in integers: coordinates relative to the chunk buffer (so they
// stay far inside 32 bits), the sine and the l/n fraction from tables built once
// per vein size with the very same float expressions the generic loop uses,
// one 32-bit division per step for 1/radius, and 64-bit products (SMULL on the
// ARM9, a few cycles) for the normalised distances.
//
// Header-only and free of game types so the host test that checks it against
// the float loop can include it unchanged.
namespace DsiOreVein
{
using std::int32_t;
using std::int64_t;
using std::uint32_t;

constexpr int kMaxBlocks = 40;

struct SizeTables
{
    int blocks = 0;
    int32_t fraction[kMaxBlocks + 1];   // l / n, Q16
    int32_t sine[kMaxBlocks + 1];       // sin(l * pi / n), Q16
    // LCG jump over the 2 * (n + 1) draws carve() makes (a vein that cannot
    // touch any stone only has to consume them): seed' = seed * jumpMul + jumpAdd.
    uint64_t jumpMul = 1;
    uint64_t jumpAdd = 0;
};

// One table per distinct vein size (clay 32, dirt 32, gravel 32, coal 16, iron
// 8, gold 8, redstone 7, diamond 7, lapis 6 ... a dozen at most). Built with
// the float expressions of the generic loop, through `sineOf` so a caller can
// pass MathHelper::sin and get the same values.
template <class SineFn>
const SizeTables *tablesFor(int blocks, SineFn sineOf)
{
    static SizeTables cache[8];
    static int used = 0;
    static int next = 0;
    for (int i = 0; i < used; ++i)
    {
        if (cache[i].blocks == blocks)
            return &cache[i];
    }
    if (blocks <= 0 || blocks > kMaxBlocks)
        return nullptr;
    SizeTables &slot = cache[used < 8 ? used++ : (next = (next + 1) & 7)];
    slot.blocks = blocks;
    {
        const uint64_t mask = (1ULL << 48) - 1ULL;
        uint64_t a = 1, c = 0;
        for (int i = 0; i < 2 * (blocks + 1); ++i)
        {
            a = (a * 0x5DEECE66DULL) & mask;
            c = (c * 0x5DEECE66DULL + 0xBULL) & mask;
        }
        slot.jumpMul = a;
        slot.jumpAdd = c;
    }
    const float inverseCount = 1.0f / static_cast<float>(blocks);
    for (int l = 0; l <= blocks; ++l)
    {
        slot.fraction[l] = static_cast<int32_t>(static_cast<float>(l) * inverseCount * 65536.0f + 0.5f);
        const float sine = sineOf((static_cast<float>(l) * 3.1415927f) / static_cast<float>(blocks));
        slot.sine[l] = static_cast<int32_t>(sine * 65536.0f + (sine < 0.0f ? -0.5f : 0.5f));
    }
    return &slot;
}

inline int32_t toQ16(float v)
{
    return static_cast<int32_t>(v * 65536.0f + (v < 0.0f ? -0.5f : 0.5f));
}

// Square of the normalised distance of cell coordinate `a` (cell centre a+0.5)
// from `centre`, scaled by `inverseRadius` (all Q16); saturates at 1.0.
// 0xFFFFFFFF / radius (radius >= 32768, so the quotient is below 2^17). On the
// DS the ARM9's divider does it (64/32 signed mode, exact for these values)
// instead of a ~60-instruction software unsigned division per carve step.
inline int32_t inverseRadius(int32_t radius)
{
#if defined(__NDS__) && defined(ARM9)
    return div64(static_cast<int64_t>(0xFFFFFFFFu), radius);
#else
    return static_cast<int32_t>(0xFFFFFFFFu / static_cast<uint32_t>(radius));
#endif
}

// |t| >= 1.0 already saturates (t * t >> 16 >= 65536), and below that t * t
// fits 32 unsigned bits: the same value without a 64-bit square.
__attribute__((always_inline)) inline int32_t squareQ16(int32_t a, int32_t centre, int32_t inverseRadius)
{
    const int32_t offset = a * 65536 + 32768 - centre;
    const int32_t t = static_cast<int32_t>((static_cast<int64_t>(offset) * inverseRadius) >> 16);
    if (t >= 65536 || t <= -65536)
        return 65536;
    const uint32_t sq = (static_cast<uint32_t>(t) * static_cast<uint32_t>(t)) >> 16;
    return sq >= 65536u ? 65536 : static_cast<int32_t>(sq);
}

// squareQ16(a, centre, inverseRadius) for a = from..to into out[0..]. The
// offset steps by exactly 65536 a cell, so t = offset * inverse >> 16 steps by
// exactly `inverse` (65536 * inverse is a multiple of 2^16): one product for
// the first cell instead of one per cell, the same values.
__attribute__((always_inline)) inline void squaresFrom(int32_t *out, int from, int to, int32_t centre, int32_t inverse)
{
    int32_t t = static_cast<int32_t>((static_cast<int64_t>(from * 65536 + 32768 - centre) * inverse) >> 16);
    for (int a = from; a <= to; ++a, t += inverse)
    {
        if (t >= 65536 || t <= -65536)
        {
            *out++ = 65536;
            continue;
        }
        const uint32_t sq = (static_cast<uint32_t>(t) * static_cast<uint32_t>(t)) >> 16;
        *out++ = sq >= 65536u ? 65536 : static_cast<int32_t>(sq);
    }
}

// squaresFrom() narrowed to the cells that can pass: |t| < 1.0 is one
// contiguous run of a (t rises by `inverse` > 0 a cell), and every cell
// outside it squares to the saturated 65536, which no sum below 65536 can
// include. Writes the run's squares to out[0..] and narrows [from, to] to it;
// false when it is empty. The cells skipped are exactly the ones the full
// table's tests rejected, so the same cells pass, in the same order.
__attribute__((always_inline)) inline bool squaresRange(int32_t *out, int &from, int &to, int32_t centre, int32_t inverse)
{
    int32_t t = static_cast<int32_t>((static_cast<int64_t>(from * 65536 + 32768 - centre) * inverse) >> 16);
    int a = from;
    while (a <= to && t <= -65536)
    {
        ++a;
        t += inverse;
    }
    from = a;
    for (; a <= to && t < 65536; ++a, t += inverse)
        *out++ = static_cast<int32_t>((static_cast<uint32_t>(t) * static_cast<uint32_t>(t)) >> 16);
    to = a - 1;
    return from <= to;
}

// Rng must provide next26() and next27(): the two draws Random::nextDoubleFloat()
// makes (26 then 27 bits), so the stream is consumed exactly as before.
//
// blocks/metadata: the chunk buffer (index = x << 11 | z << 7 | y, local x/z
// 0..15, y 0..127). (d, d1) / (d2, d3) / (d4, d5) are the vein's end points in
// the generic loop's own names, already relative to the buffer's origin in x/z.
// Replaces `from` with `ore` where the buffer holds `from`; metadata cleared.
template <class Rng, class SineFn>
bool carve(Rng &rng, uint8_t *blocks, uint8_t *metadata, int numberOfBlocks, uint8_t from, uint8_t ore,
           float d, float d1, float d2, float d3, int d4, int d5, SineFn sineOf, int yLimit = 127)
{
    const SizeTables *tables = tablesFor(numberOfBlocks, sineOf);
    if (tables == nullptr)
        return false;

    const int32_t X0 = toQ16(d), X1 = toQ16(d1);
    const int32_t Z0 = toQ16(d2), Z1 = toQ16(d3);
    const int32_t Y0 = d4 * 65536, Y1 = d5 * 65536;
    const int32_t dX = X1 - X0, dY = Y1 - Y0, dZ = Z1 - Z0;

    for (int l = 0; l <= numberOfBlocks; ++l)
    {
        const int32_t fraction = tables->fraction[l];
        const int32_t c6 = X0 + static_cast<int32_t>((static_cast<int64_t>(dX) * fraction) >> 16);
        const int32_t c7 = Y0 + static_cast<int32_t>((static_cast<int64_t>(dY) * fraction) >> 16);
        const int32_t c8 = Z0 + static_cast<int32_t>((static_cast<int64_t>(dZ) * fraction) >> 16);

        const uint32_t high = static_cast<uint32_t>(rng.next26());
        (void)rng.next27();
        // d9 = fraction * numberOfBlocks / 16, fraction = high / 2^26 -> Q16.
        const int32_t d9 = static_cast<int32_t>((static_cast<uint32_t>(high >> 10) * static_cast<uint32_t>(numberOfBlocks)) >> 4);
        // d10 = (sin + 1) * d9 + 1; the half extent is d10 / 2 on every axis.
        const int32_t d10 = static_cast<int32_t>(((static_cast<int64_t>(tables->sine[l]) + 65536) * d9) >> 16) + 65536;
        const int32_t radius = d10 >> 1;

        const int i1 = (c6 - radius) >> 16, l1 = (c6 + radius) >> 16;
        const int j1 = (c7 - radius) >> 16, i2 = (c7 + radius) >> 16;
        const int k1 = (c8 - radius) >> 16, j2 = (c8 + radius) >> 16;
        if (l1 - i1 >= 16 || i2 - j1 >= 16 || j2 - k1 >= 16)
            continue; // not reachable for veins up to kMaxBlocks; stay safe

        int xFrom = i1 > 0 ? i1 : 0, xTo = l1 < 15 ? l1 : 15;
        int zFrom = k1 > 0 ? k1 : 0, zTo = j2 < 15 ? j2 : 15;
        int yFrom = j1 > 0 ? j1 : 0, yTo = i2 < yLimit ? i2 : yLimit;
        // A step whose box lies outside the buffer (veins straddle chunk
        // edges) or wholly above the highest block writes nothing: its draws
        // are already taken.
        if (xFrom > xTo || zFrom > zTo || yFrom > yTo)
            continue;
        // Only now, for a step with cells to test: about half the steps of a
        // vein lie past the buffer's edge (veins centre 8 blocks into the
        // next chunk), and this is the ARM9 divider's ~34-cycle wait.
        const int32_t inverse = inverseRadius(radius);

        // Only the cells inside the buffer are ever looked up.
        int32_t squareX[16], squareY[16], squareZ[16];
        if (!squaresRange(squareX, xFrom, xTo, c6, inverse) || !squaresRange(squareY, yFrom, yTo, c7, inverse) ||
            !squaresRange(squareZ, zFrom, zTo, c8, inverse))
            continue;

        for (int x = xFrom; x <= xTo; ++x)
        {
            const int32_t sx = squareX[x - xFrom];
            for (int y = yFrom; y <= yTo; ++y)
            {
                const int32_t sxy = sx + squareY[y - yFrom];
                if (sxy >= 65536)
                    continue;
                std::size_t at = static_cast<std::size_t>((x << 11) | (zFrom << 7) | y);
                for (int z = zFrom; z <= zTo; ++z, at += 128)
                {
                    if (sxy + squareZ[z - zFrom] < 65536 && blocks[at] == from)
                    {
                        blocks[at] = ore;
                        metadata[at] = 0;
                    }
                }
            }
        }
    }
    return true;
}
// carve() for a vein written into the world instead of one chunk buffer (Java
// worlds decorate at populate, across chunk edges). The same fixed-point steps,
// draws and cell test; every cell inside the ellipsoid (y 0..127) is handed to
// put(x, y, z) with x/z relative to the same origin as d..d3. put does the
// "replace stone" check itself.
template <class Rng, class SineFn, class Put>
bool carveAnywhere(Rng &rng, int numberOfBlocks, float d, float d1, float d2, float d3, int d4, int d5,
                   SineFn sineOf, Put put)
{
    const SizeTables *tables = tablesFor(numberOfBlocks, sineOf);
    if (tables == nullptr)
        return false;

    const int32_t X0 = toQ16(d), X1 = toQ16(d1);
    const int32_t Z0 = toQ16(d2), Z1 = toQ16(d3);
    const int32_t Y0 = d4 * 65536, Y1 = d5 * 65536;
    const int32_t dX = X1 - X0, dY = Y1 - Y0, dZ = Z1 - Z0;

    // Consecutive steps overlap heavily (a cell is inside 2-4 of the vein's
    // spheres), and every repeat of put() fails: the cell is ore by then, or it
    // was never stone. Cells already offered are remembered in one 16-bit y mask
    // per x/z column (x, z within +-12 of the origin; y within 16 of the lowest
    // end point) and not offered again; the same blocks change, in the same order
    // of first visit. Anything outside that window is simply offered every time.
    constexpr int kWin = 12, kSide = 2 * kWin + 1;
    uint16_t seen[kSide * kSide];
    for (int i = 0; i < kSide * kSide; ++i)
        seen[i] = 0;
    const int yBase = (d4 < d5 ? d4 : d5) - 4;

    for (int l = 0; l <= numberOfBlocks; ++l)
    {
        const int32_t fraction = tables->fraction[l];
        const int32_t c6 = X0 + static_cast<int32_t>((static_cast<int64_t>(dX) * fraction) >> 16);
        const int32_t c7 = Y0 + static_cast<int32_t>((static_cast<int64_t>(dY) * fraction) >> 16);
        const int32_t c8 = Z0 + static_cast<int32_t>((static_cast<int64_t>(dZ) * fraction) >> 16);

        const uint32_t high = static_cast<uint32_t>(rng.next26());
        (void)rng.next27();
        const int32_t d9 = static_cast<int32_t>((static_cast<uint32_t>(high >> 10) * static_cast<uint32_t>(numberOfBlocks)) >> 4);
        const int32_t d10 = static_cast<int32_t>(((static_cast<int64_t>(tables->sine[l]) + 65536) * d9) >> 16) + 65536;
        const int32_t radius = d10 >> 1;

        int xFrom = (c6 - radius) >> 16, xTo = (c6 + radius) >> 16;
        int yFrom = (c7 - radius) >> 16, yTo = (c7 + radius) >> 16;
        int zFrom = (c8 - radius) >> 16, zTo = (c8 + radius) >> 16;
        if (xTo - xFrom >= 16 || yTo - yFrom >= 16 || zTo - zFrom >= 16)
            continue; // not reachable for veins up to kMaxBlocks; stay safe
        if (yFrom < 0) yFrom = 0;
        if (yTo > 127) yTo = 127;
        if (yFrom > yTo)
            continue;
        const int32_t inverse = inverseRadius(radius);

        int32_t squareX[16], squareY[16], squareZ[16];
        if (!squaresRange(squareX, xFrom, xTo, c6, inverse) || !squaresRange(squareY, yFrom, yTo, c7, inverse) ||
            !squaresRange(squareZ, zFrom, zTo, c8, inverse))
            continue;

        for (int x = xFrom; x <= xTo; ++x)
        {
            const int32_t sx = squareX[x - xFrom];
            for (int y = yFrom; y <= yTo; ++y)
            {
                const int32_t sxy = sx + squareY[y - yFrom];
                if (sxy >= 65536)
                    continue;
                const int yBit = y - yBase;
                const bool yIn = static_cast<unsigned>(yBit) < 16u && static_cast<unsigned>(x + kWin) < static_cast<unsigned>(kSide);
                for (int z = zFrom; z <= zTo; ++z)
                {
                    if (sxy + squareZ[z - zFrom] >= 65536)
                        continue;
                    if (yIn && static_cast<unsigned>(z + kWin) < static_cast<unsigned>(kSide))
                    {
                        uint16_t &column = seen[(x + kWin) * kSide + (z + kWin)];
                        const uint16_t bit = static_cast<uint16_t>(1u << yBit);
                        if (column & bit)
                            continue;
                        column |= bit;
                    }
                    put(x, y, z);
                }
            }
        }
    }
    return true;
}
} // namespace DsiOreVein
