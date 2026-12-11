#include "MapGenCaves.h"

#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockGrass.h"
#include "MathHelper.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"
#include <cstring>

extern "C" int dsiJavaTerrain(void);
// Java and new simplified worlds carve caves in fixed point (WorldGenProfile.cpp).
extern "C" int dsiFixedCaves(void);
#if PLATFORM_DSI
#include "dsi/world/DsiExactFloat.h"
#endif

#include <cmath>
#include <limits>

namespace
{
#if PLATFORM_DSI
// Four block ids read at once from a 4-aligned column.
typedef std::uint32_t __attribute__((__may_alias__)) CaveColumnWord;
#endif
using CaveReal = MapGenCaveReal;
constexpr float PI_F = 3.14159265358979323846f;

#if PLATFORM_FLOAT_CAVE_GENERATION
static inline int_t caveFloor(CaveReal value)
{
    return MathHelper::floor_float(value);
}
#else
static inline int_t caveFloor(CaveReal value)
{
    return MathHelper::floor_double(value);
}
#endif

template <typename T>
static inline CaveReal caveReal(T value)
{
    return static_cast<CaveReal>(value);
}
}

// The water scan of a node's box (minY..maxY, its x/z sides read in full):
// true when the box holds water, and the node carves nothing.
static bool caveBoxHasWater(const byte_t blocks[], int_t minX, int_t maxX, int_t minY, int_t maxY,
                            int_t minZ, int_t maxZ)
{
    bool hitWater = false;
#if PLATFORM_DSI
    // The water scan of the generic loop below reads, per column of the box,
    // every y in [minY - 1, maxY + 1] (kept inside 0..127) on the box's sides
    // and only y = maxY + 1 and y = minY - 1 inside it. Same set, read a word
    // at a time on the sides (about half of a node's carve before this, in an
    // ARM-emulated profile). Water is ids 8 and 9: (id | 1) == 9.
    static_assert(sizeof(byte_t) == 1, "byte columns");
    const int_t scanLow = minY - 1 > 0 ? minY - 1 : 0;
    const int_t scanHigh = maxY + 1 < 127 ? maxY + 1 : 127;
    const bool wordAligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u &&
        Block::waterMoving->blockID == 8 && Block::waterStill->blockID == 9;
    if (wordAligned && scanLow <= scanHigh)
    {
        const int_t firstWord = scanLow >> 2;
        const int_t lastWord = scanHigh >> 2;
        const std::uint32_t belowLow = 0x01010101u & ((1u << ((scanLow & 3) * 8)) - 1u);
        const std::uint32_t aboveHigh = (scanHigh & 3) == 3 ? 0u :
            0x01010101u & ~((1u << (((scanHigh & 3) + 1) * 8)) - 1u);
        for (int_t localX = minX; !hitWater && localX < maxX; ++localX)
        {
            const bool sideX = localX == minX || localX == maxX - 1;
            for (int_t localZ = minZ; localZ < maxZ; ++localZ)
            {
                const byte_t *column = blocks + (localX * 16 + localZ) * 128;
                if (sideX || localZ == minZ || localZ == maxZ - 1)
                {
                    const CaveColumnWord *words = reinterpret_cast<const CaveColumnWord *>(column);
                    // A zero byte where the id is 8 or 9; bytes outside the
                    // scanned span are forced nonzero.
                    int_t word = firstWord;
                    std::uint32_t marked = ((words[word] | 0x01010101u) ^ 0x09090909u) | belowLow;
                    while (word < lastWord)
                    {
                        if (((marked - 0x01010101u) & ~marked & 0x80808080u) != 0u)
                            break;
                        ++word;
                        marked = (words[word] | 0x01010101u) ^ 0x09090909u;
                    }
                    if (word == lastWord)
                        marked |= aboveHigh;
                    hitWater = ((marked - 0x01010101u) & ~marked & 0x80808080u) != 0u;
                }
                else
                {
                    hitWater = (static_cast<std::uint8_t>(column[maxY + 1]) | 1u) == 9u ||
                        (static_cast<std::uint8_t>(column[minY - 1]) | 1u) == 9u;
                }
                if (hitWater)
                    break;
            }
        }
    }
    else if (!wordAligned)
#endif
    for (int_t localX = minX; !hitWater && localX < maxX; ++localX)
    {
        for (int_t localZ = minZ; !hitWater && localZ < maxZ; ++localZ)
        {
            for (int_t localY = maxY + 1; !hitWater && localY >= minY - 1; --localY)
            {
                const int_t index = (localX * 16 + localZ) * 128 + localY;
                if (localY >= 0 && localY < 128)
                {
                    if (blocks[index] == Block::waterMoving->blockID ||
                        blocks[index] == Block::waterStill->blockID)
                    {
                        hitWater = true;
                    }

                    if (localY != minY - 1 && localX != minX && localX != maxX - 1 &&
                        localZ != minZ && localZ != maxZ - 1)
                    {
                        localY = minY;
                    }
                }
            }
        }
    }

    return hitWater;
}

MapGenCaves::MapGenCaves()
{
}

// One node's carve into the target chunk: the water scan of its box, then the
// ellipsoid. False when the box holds water (nothing carved), which the node
// loops treat as `continue`.
bool MapGenCaves::carveCaveNode(int_t chunkX, int_t chunkZ, byte_t blocks[], CaveReal x, CaveReal y,
                                CaveReal z, CaveReal horizontalRadius, CaveReal verticalRadius)
{
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
#if PLATFORM_DSI
    // The same six floors, settled from the exact real sums where they can be
    // (DsiExactFloat::floorOfSum) instead of six soft-float sums per node.
    const auto floorSum = [](CaveReal a, CaveReal b) -> int_t {
        std::int32_t settled;
        if (DsiExactFloat::floorOfSum(static_cast<float>(a), static_cast<float>(b), settled))
            return settled;
        return caveFloor(a + b);
    };
    int_t minX = JavaArithmetic::intSub(
        JavaArithmetic::intSub(floorSum(x, -horizontalRadius), chunkBlockX), 1);
    int_t maxX = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(floorSum(x, horizontalRadius), chunkBlockX), 1);
    int_t minY = JavaArithmetic::intSub(floorSum(y, -verticalRadius), 1);
    int_t maxY = JavaArithmetic::intAdd(floorSum(y, verticalRadius), 1);
    int_t minZ = JavaArithmetic::intSub(
        JavaArithmetic::intSub(floorSum(z, -horizontalRadius), chunkBlockZ), 1);
    int_t maxZ = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(floorSum(z, horizontalRadius), chunkBlockZ), 1);
#else
    int_t minX = JavaArithmetic::intSub(
        JavaArithmetic::intSub(caveFloor(x - horizontalRadius), chunkBlockX), 1);
    int_t maxX = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(caveFloor(x + horizontalRadius), chunkBlockX), 1);
    int_t minY = JavaArithmetic::intSub(caveFloor(y - verticalRadius), 1);
    int_t maxY = JavaArithmetic::intAdd(caveFloor(y + verticalRadius), 1);
    int_t minZ = JavaArithmetic::intSub(
        JavaArithmetic::intSub(caveFloor(z - horizontalRadius), chunkBlockZ), 1);
    int_t maxZ = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(caveFloor(z + horizontalRadius), chunkBlockZ), 1);
#endif

    if (minX < 0) minX = 0;
    if (maxX > 16) maxX = 16;
    if (minY < 1) minY = 1;
    if (maxY > 120) maxY = 120;
    if (minZ < 0) minZ = 0;
    if (maxZ > 16) maxZ = 16;

    if (caveBoxHasWater(blocks, minX, maxX, minY, maxY, minZ, maxZ))
        return false;

#if PLATFORM_DSI
    // Same voxels as the generic loop below, found with one sqrt per
    // (x, z) column instead of a division and three multiplications per
    // voxel -- soft-float on this CPU, which made one cave node 20-35 ms
    // (log e68b7599: "generation step (Caves)" 19 times, avg 26 ms).
    // For a column with x/z terms nx2/nz2, a voxel is inside when
    // (y' - y)^2 / verticalRadius^2 < 1 - nx2 - nz2 and y' - y > -0.7 *
    // verticalRadius (y' = the voxel centre), so the voxels of the column
    // are one contiguous run. Checked against the generic loop on 200k
    // random spheres over mixed stone/dirt/grass columns: identical
    // except for 6 voxels in 3 of them, all on the sphere's exact
    // boundary (float rounding of the same test).
    const CaveReal inverseHorizontalRadius = caveReal(1.0) / horizontalRadius;
    const CaveReal flatBottom = y - verticalRadius * caveReal(0.7);
    // The z term of each column only depends on localZ: worked out once per
    // node instead of once per column (same expression, same values). With the
    // compares and the square root on DsiExactFloat (exact integer forms of the
    // same IEEE operations), the per-column soft-float work is about half of
    // what it was -- carving was ~60% of a cave sweep in an ARM-emulated
    // profile.
    CaveReal normalizedZSquared[16];
    for (int_t localZ = minZ; localZ < maxZ; ++localZ)
    {
        const CaveReal normalizedZ =
            (DsiExactFloat::halfPastInt(JavaArithmetic::intAdd(localZ, chunkBlockZ)) - z) *
            inverseHorizontalRadius;
        normalizedZSquared[localZ] = normalizedZ * normalizedZ;
    }
    // The run ends of a column are floor(fl(fl(y + hh) - 0.5)) and
    // floor(fl(fl(y - hh) - 0.5)) + 1 (hh = fl(s * verticalRadius), s the
    // column's rounded square root), with the bottom one raised to the flat
    // floor's. Each rounding moves a value under 256 by at most 2^-17, so the
    // float result is within 3 * 2^-17 of the exact real y +- s *
    // verticalRadius - 0.5; that real is worked out in 32.32 fixed point from
    // the float bits (error under 2^-31), and whenever it is at least 2^-14
    // away from an integer its floor is the float expression's floor. Only
    // columns closer than that to an integer run the soft-float expressions.
    // floor(fl(max(a, b) - 0.5)) is max(floor(fl(a - 0.5)), floor(fl(b -
    // 0.5))), the operations being monotonic, so the flat floor's part is a
    // per-node constant.
    const bool fixedPointColumns =
        (DsiExactFloat::bitsOf(static_cast<float>(y)) & 0x7fffffffu) < 0x43000000u && // |y| < 128
        static_cast<std::int32_t>(DsiExactFloat::bitsOf(static_cast<float>(verticalRadius))) > 0 &&
        DsiExactFloat::bitsOf(static_cast<float>(verticalRadius)) < 0x42800000u; // 0 < vr < 64
    const std::int64_t yQ32 = DsiExactFloat::toQ32(static_cast<float>(y));
    constexpr std::int64_t kHalfQ32 = std::int64_t(1) << 31;
    constexpr std::uint32_t kFloorMargin = 1u << 18; // 2^-14
    const int_t flatBottomY = caveFloor(flatBottom - caveReal(0.5));
    const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
    const byte_t dirtId = static_cast<byte_t>(Block::dirt->blockID);
    const byte_t grassId = static_cast<byte_t>(Block::grass->blockID);
    for (int_t localX = minX; localX < maxX; ++localX)
    {
        const CaveReal normalizedX =
            (DsiExactFloat::halfPastInt(JavaArithmetic::intAdd(localX, chunkBlockX)) - x) *
            inverseHorizontalRadius;
        const CaveReal normalizedXSquared = normalizedX * normalizedX;
        // `1 - nx2 - nz2` evaluates left to right: (1 - nx2) first.
        const CaveReal oneMinusX = caveReal(1.0) - normalizedXSquared;

        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const CaveReal remaining = oneMinusX - normalizedZSquared[localZ];
            if (DsiExactFloat::lessOrEqualZero(remaining))
                continue;

            const float root = DsiExactFloat::sqrtPositive(static_cast<float>(remaining));
            int_t topY;
            int_t bottomY;
            bool settled = false;
            if (fixedPointColumns)
            {
                const std::int64_t extent = DsiExactFloat::productQ32(root, static_cast<float>(verticalRadius));
                const std::int64_t top = yQ32 + extent - kHalfQ32;
                const std::int64_t low = yQ32 - extent - kHalfQ32;
                if (static_cast<std::uint32_t>(top) - kFloorMargin <= 0xffffffffu - 2u * kFloorMargin &&
                    static_cast<std::uint32_t>(low) - kFloorMargin <= 0xffffffffu - 2u * kFloorMargin)
                {
                    topY = static_cast<int_t>(top >> 32);
                    const int_t lowY = static_cast<int_t>(low >> 32);
                    bottomY = (lowY > flatBottomY ? lowY : flatBottomY) + 1;
                    settled = true;
                }
            }
            if (!settled)
            {
                const CaveReal halfHeight = static_cast<CaveReal>(root) * verticalRadius;
                CaveReal bottom = y - halfHeight;
                if (DsiExactFloat::less(bottom, flatBottom))
                    bottom = flatBottom;
                topY = caveFloor(y + halfHeight - caveReal(0.5));
                bottomY = JavaArithmetic::intAdd(caveFloor(bottom - caveReal(0.5)), 1);
            }
            if (topY > maxY - 1)
                topY = maxY - 1;
            if (bottomY < minY)
                bottomY = minY;
            if (topY < bottomY)
                continue;

            // The generic loop reads one block above the voxel it tests
            // (its index starts at maxY while localY starts at maxY - 1);
            // kept as it is so the carved shape does not move.
            int_t index = (localX * 16 + localZ) * 128 + topY + 1;
            bool removedGrass = false;
            for (int_t localY = topY; localY >= bottomY; --localY)
            {
                const byte_t blockId = blocks[index];
                if (blockId == grassId)
                    removedGrass = true;

                if (blockId == stoneId || blockId == dirtId || blockId == grassId)
                {
                    if (localY < 10)
                    {
                        blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                    }
                    else
                    {
                        blocks[index] = 0;
                        if (removedGrass && blocks[index - 1] == Block::dirt->blockID)
                        {
                            BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                JavaArithmetic::intAdd(localX, chunkBlockX),
                                JavaArithmetic::intAdd(localZ, chunkBlockZ));
                            blocks[index - 1] = biome != nullptr ? biome->topBlock :
                                static_cast<byte_t>(Block::grass->blockID);
                        }
                    }
                }
                --index;
            }
        }
    }
#else
    for (int_t localX = minX; localX < maxX; ++localX)
    {
        const CaveReal normalizedX =
            (caveReal(JavaArithmetic::intAdd(localX, chunkBlockX)) +
             caveReal(0.5) - x) / horizontalRadius;
        const CaveReal normalizedXSquared = normalizedX * normalizedX;

        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const CaveReal normalizedZ =
                (caveReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) +
                 caveReal(0.5) - z) / horizontalRadius;
            const CaveReal normalizedZSquared = normalizedZ * normalizedZ;
            int_t index = (localX * 16 + localZ) * 128 + maxY;
            bool removedGrass = false;

            if (normalizedXSquared + normalizedZSquared >= caveReal(1.0))
                continue;

            for (int_t localY = maxY - 1; localY >= minY; --localY)
            {
                const CaveReal normalizedY = (caveReal(localY) + caveReal(0.5) - y) / verticalRadius;
                if (normalizedY > caveReal(-0.7) &&
                    normalizedXSquared + normalizedY * normalizedY +
                        normalizedZSquared < caveReal(1.0))
                {
                    const byte_t blockId = blocks[index];
                    if (blockId == Block::grass->blockID)
                        removedGrass = true;

                    if (blockId == Block::stone->blockID || blockId == Block::dirt->blockID ||
                        blockId == Block::grass->blockID)
                    {
                        if (localY < 10)
                        {
                            blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                        }
                        else
                        {
                            blocks[index] = 0;
                            if (removedGrass && blocks[index - 1] == Block::dirt->blockID)
                            {
                                BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                    JavaArithmetic::intAdd(localX, chunkBlockX),
                                    JavaArithmetic::intAdd(localZ, chunkBlockZ));
                                blocks[index - 1] = biome != nullptr ? biome->topBlock :
                                    static_cast<byte_t>(Block::grass->blockID);
                            }
                        }
                    }
                }
                --index;
            }
        }
    }

#endif
    return true;
}

void MapGenCaves::generateLargeCaveNode(long_t seed, int_t chunkX, int_t chunkZ,
                                        byte_t blocks[], CaveReal x, CaveReal y, CaveReal z)
{
    generateCaveNode(seed, chunkX, chunkZ, blocks, x, y, z,
                     1.0f + rand.nextFloat() * 6.0f, 0.0f, 0.0f,
                     -1, -1, caveReal(0.5));
}

void MapGenCaves::generateCaveNode(long_t seed, int_t chunkX, int_t chunkZ,
                                   byte_t blocks[], CaveReal x, CaveReal y, CaveReal z,
                                   float width, float yaw, float pitch, int_t startStep,
                                   int_t endStep, CaveReal verticalScale)
{
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const CaveReal chunkCenterX = caveReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const CaveReal chunkCenterZ = caveReal(JavaArithmetic::intAdd(chunkBlockZ, 8));
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    Random nodeRandom(seed);

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, nodeRandom.nextInt(maxSteps / 4));
    }

    bool isLargeNode = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        isLargeNode = true;
    }

    const int_t branchStep = nodeRandom.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = nodeRandom.nextInt(6) == 0;

    for (; startStep < endStep; ++startStep)
    {
        const CaveReal horizontalRadius = caveReal(1.5) + caveReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        const CaveReal verticalRadius = horizontalRadius * verticalScale;
        const float cosPitch = MathHelper::cos(pitch);
        const float sinPitch = MathHelper::sin(pitch);
        x += caveReal(MathHelper::cos(yaw) * cosPitch);
        y += caveReal(sinPitch);
        z += caveReal(MathHelper::sin(yaw) * cosPitch);

        pitch *= gentlePitch ? 0.92f : 0.7f;
        pitch += pitchVelocity * 0.1f;
        yaw += yawVelocity * 0.1f;
        pitchVelocity *= 0.9f;
        yawVelocity *= 0.75f;
        pitchVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 2.0f;
        yawVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 4.0f;

        if (!isLargeNode && startStep == branchStep && width > 1.0f && endStep > 0)
        {
            const long_t leftSeed = nodeRandom.nextLong();
            const float leftWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            generateCaveNode(leftSeed, chunkX, chunkZ, blocks, x, y, z,
                             leftWidth, yaw - PI_F * 0.5f, pitch / 3.0f,
                             startStep, endStep, caveReal(1.0));

            const long_t rightSeed = nodeRandom.nextLong();
            const float rightWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            generateCaveNode(rightSeed, chunkX, chunkZ, blocks, x, y, z,
                             rightWidth, yaw + PI_F * 0.5f, pitch / 3.0f,
                             startStep, endStep, caveReal(1.0));
            return;
        }

        if (!isLargeNode && nodeRandom.nextInt(4) == 0)
            continue;

        const CaveReal dx = x - chunkCenterX;
        const CaveReal dz = z - chunkCenterZ;
        const CaveReal remaining = caveReal(endStep - startStep);
        const CaveReal maxDistance = caveReal(width + 2.0f + 16.0f);
        if (dx * dx + dz * dz - remaining * remaining > maxDistance * maxDistance)
            return;

        if (x < chunkCenterX - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            z < chunkCenterZ - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            x > chunkCenterX + caveReal(16.0) + horizontalRadius * caveReal(2.0) ||
            z > chunkCenterZ + caveReal(16.0) + horizontalRadius * caveReal(2.0))
            continue;

        if (!carveCaveNode(chunkX, chunkZ, blocks, x, y, z, horizontalRadius, verticalRadius))
            continue;

        if (isLargeNode)
            break;
    }
}

void MapGenCaves::generateChunk(World *, int_t sourceChunkX, int_t sourceChunkZ,
                                int_t targetChunkX, int_t targetChunkZ, byte_t blocks[])
{
    int_t caveCount = rand.nextInt(rand.nextInt(rand.nextInt(40) + 1) + 1);
    if (rand.nextInt(PLATFORM_CAVE_RARITY) != 0)
        caveCount = 0;

    for (int_t caveIndex = 0; caveIndex < caveCount; ++caveIndex)
    {
        const CaveReal x = caveReal(JavaArithmetic::intAdd(
            JavaArithmetic::intMul(sourceChunkX, 16), rand.nextInt(16)));
        const CaveReal y = caveReal(rand.nextInt(rand.nextInt(120) + 8));
        const CaveReal z = caveReal(JavaArithmetic::intAdd(
            JavaArithmetic::intMul(sourceChunkZ, 16), rand.nextInt(16)));

        int_t nodeCount = 1;
        if (rand.nextInt(4) == 0)
        {
            const long_t largeSeed = rand.nextLong();
            if (planOnly)
            {
                // generateLargeCaveNode()'s own argument draw, taken here in
                // the same place in the sequence.
                const float largeWidth = 1.0f + rand.nextFloat() * 6.0f;
                pendingJobs.push_back(CaveJob{largeSeed, x, y, z, largeWidth, 0.0f, 0.0f,
                                              -1, -1, caveReal(0.5)});
            }
            else
            {
                generateLargeCaveNode(largeSeed, targetChunkX, targetChunkZ, blocks, x, y, z);
            }
            nodeCount += rand.nextInt(4);
        }

        for (int_t node = 0; node < nodeCount; ++node)
        {
            const float yaw = rand.nextFloat() * PI_F * 2.0f;
            const float pitch = (rand.nextFloat() - 0.5f) * 2.0f / 8.0f;
			const float widthBase = rand.nextFloat();
			float width = widthBase * 2.0f + rand.nextFloat();
            if (rand.nextInt(10) == 0)
                width *= rand.nextFloat() * rand.nextFloat() * 3.0f + 1.0f;

            const long_t seed = rand.nextLong();
            if (planOnly)
            {
                pendingJobs.push_back(CaveJob{seed, x, y, z, width, yaw, pitch, 0, 0, caveReal(1.0)});
                continue;
            }
            generateCaveNode(seed, targetChunkX, targetChunkZ, blocks, x, y, z,
                             width, yaw, pitch, 0, 0, caveReal(1.0));
        }
    }
}

#if PLATFORM_DSI
// Same walk as generateCaveNode() below with every target-dependent step
// removed: no reach test, no node box test, no carve. Draws, values and the
// order of everything else are copied from it, so each node record holds the
// exact x/y/z/radii that call computes for that step.
std::uint32_t MapGenCaves::recordCaveNode(CaveSourceRecord &record, long_t seed,
                                          CaveReal x, CaveReal y, CaveReal z,
                                          float width, float yaw, float pitch, int_t startStep,
                                          int_t endStep, CaveReal verticalScale)
{
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    Random nodeRandom(seed);

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, nodeRandom.nextInt(maxSteps / 4));
    }

    bool isLargeNode = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        isLargeNode = true;
    }

    const int_t branchStep = nodeRandom.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = nodeRandom.nextInt(6) == 0;

    const std::uint32_t index = static_cast<std::uint32_t>(record.segments.size());
    CaveSegmentRecord segment{};
    segment.width = width;
    segment.verticalScale = verticalScale;
    segment.largeNode = isLargeNode;
    segment.hasChildren = false;
    segment.firstNode = static_cast<std::uint32_t>(record.nodes.size());
    record.segments.push_back(segment);

    bool branched = false;
    long_t leftSeed = 0;
    long_t rightSeed = 0;
    float leftWidth = 0.0f;
    float rightWidth = 0.0f;
    // Per step, against generateCaveNode()'s expressions: the radii are only
    // worked out for a step that records a node (a quarter of the steps of a
    // small tunnel record none), sin and cos of one angle share their table
    // multiply, and the "* 2.0f" / "* 4.0f" of the velocity draws go into the
    // draw's exponent. Same values, fewer soft-float calls.
    const float pitchDecay = gentlePitch ? 0.92f : 0.7f;
    for (; startStep < endStep; ++startStep)
    {
        float sinPitch, cosPitch, sinYaw, cosYaw;
        MathHelper::sinCos(pitch, sinPitch, cosPitch);
        MathHelper::sinCos(yaw, sinYaw, cosYaw);
        x += caveReal(cosYaw * cosPitch);
        y += caveReal(sinPitch);
        z += caveReal(sinYaw * cosPitch);

        pitch *= pitchDecay;
        pitch += pitchVelocity * 0.1f;
        yaw += yawVelocity * 0.1f;
        pitchVelocity *= 0.9f;
        yawVelocity *= 0.75f;
        pitchVelocity += nodeRandom.nextFloatDifferenceTimesNextFloatPow2(1);
        yawVelocity += nodeRandom.nextFloatDifferenceTimesNextFloatPow2(2);

        if (!isLargeNode && startStep == branchStep && width > 1.0f && endStep > 0)
        {
            leftSeed = nodeRandom.nextLong();
            leftWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            rightSeed = nodeRandom.nextLong();
            rightWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            branched = true;
            break;
        }

        if (!isLargeNode && nodeRandom.nextInt(4) == 0)
            continue;

        const CaveReal horizontalRadius = caveReal(1.5) + caveReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        const int_t originX = JavaArithmetic::intMul(record.sourceX, 16);
        const int_t originZ = JavaArithmetic::intMul(record.sourceZ, 16);
        record.nodes.push_back(CaveNodeRecord{x, y, z, horizontalRadius,
                                              static_cast<std::int16_t>(JavaArithmetic::intSub(endStep, startStep)),
                                              static_cast<std::int16_t>(JavaArithmetic::floorFloatBits(x) - originX),
                                              static_cast<std::int16_t>(JavaArithmetic::floorFloatBits(z) - originZ),
                                              static_cast<std::int16_t>(JavaArithmetic::floorFloatBits(horizontalRadius * caveReal(2.0)))});
    }

    record.segments[index].nodeCount =
        static_cast<std::uint32_t>(record.nodes.size()) - record.segments[index].firstNode;
    if (branched)
    {
        record.segments[index].hasChildren = true;
        recordCaveNode(record, leftSeed, x, y, z, leftWidth, yaw - PI_F * 0.5f, pitch / 3.0f,
                       startStep, endStep, caveReal(1.0));
        recordCaveNode(record, rightSeed, x, y, z, rightWidth, yaw + PI_F * 0.5f, pitch / 3.0f,
                       startStep, endStep, caveReal(1.0));
    }
    record.segments[index].subtreeEnd = static_cast<std::uint32_t>(record.segments.size());
    return index;
}

namespace
{
// Exact float of v / 65536 for |v| < 2^63 (rounded toward zero below 2^-126
// does not occur: cave values are blocks).
inline float q16ToFloat(std::int64_t v)
{
    if (v == 0)
        return 0.0f;
    const bool negative = v < 0;
    std::uint64_t m = negative ? static_cast<std::uint64_t>(-v) : static_cast<std::uint64_t>(v);
    const int top = 63 - __builtin_clzll(m);           // highest set bit
    int exponent = top - 16;                            // value = m * 2^-16
    std::uint32_t mantissa;
    if (top > 23)
    {
        const int drop = top - 23;
        const std::uint64_t half = std::uint64_t(1) << (drop - 1);
        const std::uint64_t rest = m & ((std::uint64_t(1) << drop) - 1u);
        std::uint64_t kept = m >> drop;
        // Round to nearest, ties to even, as an int-to-float conversion does.
        if (rest > half || (rest == half && (kept & 1u) != 0u))
        {
            ++kept;
            if (kept >> 24)
            {
                kept >>= 1;
                ++exponent;
            }
        }
        mantissa = static_cast<std::uint32_t>(kept);
    }
    else
        mantissa = static_cast<std::uint32_t>(m << (23 - top));
    const std::uint32_t bits = (negative ? 0x80000000u : 0u) |
        (static_cast<std::uint32_t>(exponent + 127) << 23) | (mantissa & 0x7fffffu);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// floatToInt(angle * 10430.378f) for an angle in Q16 radians: the sine table
// index (Java's MathHelper), with 10430.378 * 2^16 = 683565253.
inline int_t sineIndexOfQ16(std::int32_t angle)
{
    return static_cast<int_t>((static_cast<std::int64_t>(angle) * 683565253LL) >> 32);
}

// sin(index * 2pi / 65536) in Q16 from a 1 KB quarter-wave table, linearly
// interpolated every 64 indices: within one Q16 unit of the sine everywhere
// (the curvature error over a step is ~5e-6), a dozen integer instructions
// instead of the float table's lookup and bit conversion.
std::int32_t g_caveSine[258];
bool g_caveSineReady = false;

void prepareCaveSine()
{
    for (int i = 0; i < 258; ++i)
        g_caveSine[i] = static_cast<std::int32_t>(std::sin(i * (3.14159265358979323846 / 512.0)) * 65536.0 + 0.5);
    g_caveSineReady = true;
}

inline std::int32_t caveSinQ16(int_t index)
{
    index &= 0xffff;
    const int_t quadrant = index >> 14;
    int_t j = index & 0x3fff;
    if (quadrant & 1)
        j = 0x4000 - j;
    const int_t i = j >> 6;
    const std::int32_t a = g_caveSine[i];
    const std::int32_t v = a + (((g_caveSine[i + 1] - a) * (j & 63)) >> 6);
    return quadrant >= 2 ? -v : v;
}

inline std::int32_t mulQ16(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>((static_cast<std::int64_t>(a) * b) >> 16);
}

inline std::int32_t floatToQ16(float f)
{
    return static_cast<std::int32_t>(f * 65536.0f);
}
} // namespace

// carveCaveNode() for fixed-point worlds, all integer: positions and radius in
// Q16, x/z relative to the target chunk's block origin. The same box, water
// scan, ellipsoid test (|dy| < verticalScale * sqrt(r^2 - dx^2 - dz^2) per
// column, above the flat floor at -0.7 * vertical radius) and block rules as
// the float carve; only the rounding of the boundary differs.
bool MapGenCaves::carveCaveNodeQ16(int_t chunkX, int_t chunkZ, byte_t blocks[], std::int32_t x,
                                   std::int32_t y, std::int32_t z, std::int32_t horizontalRadius,
                                   std::int32_t verticalScale)
{
    const std::int32_t verticalRadius = mulQ16(horizontalRadius, verticalScale);
    int_t minX = ((x - horizontalRadius) >> 16) - 1;
    int_t maxX = ((x + horizontalRadius) >> 16) + 1;
    int_t minY = ((y - verticalRadius) >> 16) - 1;
    int_t maxY = ((y + verticalRadius) >> 16) + 1;
    int_t minZ = ((z - horizontalRadius) >> 16) - 1;
    int_t maxZ = ((z + horizontalRadius) >> 16) + 1;
    if (minX < 0) minX = 0;
    if (maxX > 16) maxX = 16;
    if (minY < 1) minY = 1;
    if (maxY > 120) maxY = 120;
    if (minZ < 0) minZ = 0;
    if (maxZ > 16) maxZ = 16;
    if (minX >= maxX || minZ >= maxZ || minY >= maxY)
        return true;

    if (caveBoxHasWater(blocks, minX, maxX, minY, maxY, minZ, maxZ))
        return false;

    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    // Squares in Q16 from Q8 distances: radii stay under 128 blocks.
    const std::int32_t radius8 = horizontalRadius >> 8;
    const std::int32_t radiusSquared = radius8 * radius8;
    std::int32_t zSquared[16];
    for (int_t localZ = minZ; localZ < maxZ; ++localZ)
    {
        const std::int32_t dz8 = ((localZ << 16) + 32768 - z) >> 8;
        zSquared[localZ] = dz8 * dz8;
    }
    const int_t flatBottomY = (y - mulQ16(verticalRadius, 45875) - 32768) >> 16; // 0.7
    const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
    const byte_t dirtId = static_cast<byte_t>(Block::dirt->blockID);
    const byte_t grassId = static_cast<byte_t>(Block::grass->blockID);
    const byte_t lavaId = static_cast<byte_t>(Block::lavaMoving->blockID);
    for (int_t localX = minX; localX < maxX; ++localX)
    {
        const std::int32_t dx8 = ((localX << 16) + 32768 - x) >> 8;
        const std::int32_t rowRemaining = radiusSquared - dx8 * dx8;
        if (rowRemaining <= 0)
            continue;
        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const std::int32_t remaining = rowRemaining - zSquared[localZ];
            if (remaining <= 0)
                continue;
            // sqrt(remaining / 2^16 blocks^2) in Q16.
            const std::int32_t root = static_cast<std::int32_t>(
                DsiExactFloat::isqrt64(static_cast<std::uint64_t>(remaining) << 16));
            const std::int32_t extent = mulQ16(root, verticalScale);
            int_t topY = (y + extent - 32768) >> 16;
            const int_t lowY = (y - extent - 32768) >> 16;
            int_t bottomY = (lowY > flatBottomY ? lowY : flatBottomY) + 1;
            if (topY > maxY - 1)
                topY = maxY - 1;
            if (bottomY < minY)
                bottomY = minY;
            if (topY < bottomY)
                continue;

            // One block above the voxel tested, as the float carve (and Java).
            int_t index = (localX * 16 + localZ) * 128 + topY + 1;
            bool removedGrass = false;
            for (int_t localY = topY; localY >= bottomY; --localY, --index)
            {
                const byte_t blockId = blocks[index];
                if (blockId == grassId)
                    removedGrass = true;
                if (blockId != stoneId && blockId != dirtId && blockId != grassId)
                    continue;
                if (localY < 10)
                {
                    blocks[index] = lavaId;
                    continue;
                }
                blocks[index] = 0;
                if (removedGrass && blocks[index - 1] == dirtId)
                {
                    BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                        JavaArithmetic::intAdd(localX, chunkBlockX),
                        JavaArithmetic::intAdd(localZ, chunkBlockZ));
                    blocks[index - 1] = biome != nullptr ? biome->topBlock : grassId;
                }
            }
        }
    }
    return true;
}
template <class Emit>
bool MapGenCaves::walkCaveSegmentFixed(long_t seed, std::int32_t x, std::int32_t y, std::int32_t z, float width,
                                       std::int32_t yaw, std::int32_t pitch, int_t startStep, int_t endStep,
                                       bool &isLargeNode, CaveFixedBranch &branch, const Emit &emit)
{
    if (!g_caveSineReady)
        prepareCaveSine();
    std::int32_t yawVelocity = 0;
    std::int32_t pitchVelocity = 0;
    Random nodeRandom(seed);

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, nodeRandom.nextInt(maxSteps / 4));
    }

    isLargeNode = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        isLargeNode = true;
    }

    const int_t branchStep = nodeRandom.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = nodeRandom.nextInt(6) == 0;

    const std::int32_t pitchDecay = gentlePitch ? 60293 : 45875; // 0.92, 0.7
    // step * 32768 / endStep (the radius sine's index) as a multiply by a
    // reciprocal taken once: the division per recorded node was a tenth of
    // the walk (ARM-emulated profile).
    const std::uint32_t radiusStepScale = endStep > 0 ? 0x80000000u / static_cast<std::uint32_t>(endStep) : 0u;
    const std::int32_t widthQ16 = floatToQ16(width);
    for (; startStep < endStep; ++startStep)
    {
        const int_t pitchIndex = sineIndexOfQ16(pitch);
        const int_t yawIndex = sineIndexOfQ16(yaw);
        const std::int32_t sinPitch = caveSinQ16(pitchIndex);
        const std::int32_t cosPitch = caveSinQ16(pitchIndex + 16384);
        const std::int32_t sinYaw = caveSinQ16(yawIndex);
        const std::int32_t cosYaw = caveSinQ16(yawIndex + 16384);
        x += mulQ16(cosYaw, cosPitch);
        y += sinPitch;
        z += mulQ16(sinYaw, cosPitch);

        pitch = mulQ16(pitch, pitchDecay);
        pitch += mulQ16(pitchVelocity, 6554); // * 0.1
        yaw += mulQ16(yawVelocity, 6554);
        pitchVelocity = mulQ16(pitchVelocity, 58982); // * 0.9
        yawVelocity = mulQ16(yawVelocity, 49152);     // * 0.75
        {
            // (nextFloat() - nextFloat()) * nextFloat() * 2, then * 4: the
            // three 24-bit draws, in Java's order, as one integer product.
            const std::int32_t a = nodeRandom.nextInline(24);
            const std::int32_t b = nodeRandom.nextInline(24);
            const std::int64_t c = nodeRandom.nextInline(24);
            pitchVelocity += static_cast<std::int32_t>((static_cast<std::int64_t>(a - b) * c) >> 31);
        }
        {
            const std::int32_t a = nodeRandom.nextInline(24);
            const std::int32_t b = nodeRandom.nextInline(24);
            const std::int64_t c = nodeRandom.nextInline(24);
            yawVelocity += static_cast<std::int32_t>((static_cast<std::int64_t>(a - b) * c) >> 30);
        }

        if (!isLargeNode && startStep == branchStep && width > 1.0f && endStep > 0)
        {
            branch.leftSeed = nodeRandom.nextLong();
            branch.leftWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            branch.rightSeed = nodeRandom.nextLong();
            branch.rightWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            branch.x = x;
            branch.y = y;
            branch.z = z;
            branch.yaw = yaw;
            branch.pitch = pitch;
            branch.step = startStep;
            branch.endStep = endStep;
            return true;
        }

        // nextInt(4): a power of two, (4 * next(31)) >> 31 = next(31) >> 29.
        if (!isLargeNode && (nodeRandom.nextInline(31) >> 29) == 0)
            continue;

        // 1.5 + sin(step * pi / endStep) * width; pi is index 32768.
        const std::int32_t sine = caveSinQ16(
            static_cast<int_t>((static_cast<std::uint64_t>(startStep) * radiusStepScale) >> 16));
        const std::int32_t radiusQ16 = 98304 + mulQ16(sine, widthQ16);
        CaveNodeRecord node;
        node.xq = x; // relative to the source column's origin
        node.yq = y;
        node.zq = z;
        node.radiusQ = radiusQ16;
        node.remaining = static_cast<std::int16_t>(JavaArithmetic::intSub(endStep, startStep));
        node.relBlockX = static_cast<std::int16_t>(x >> 16);
        node.relBlockZ = static_cast<std::int16_t>(z >> 16);
        node.twiceRadius = static_cast<std::int16_t>(radiusQ16 >> 15);
        emit(node);
    }
    return false;
}

std::uint32_t MapGenCaves::recordCaveNodeFixed(CaveSourceRecord &record, long_t seed,
                                               std::int32_t x, std::int32_t y, std::int32_t z,
                                               float width, std::int32_t yaw, std::int32_t pitch,
                                               int_t startStep, int_t endStep, CaveReal verticalScale)
{
    const std::uint32_t index = static_cast<std::uint32_t>(record.segments.size());
    CaveSegmentRecord segment{};
    segment.width = width;
    segment.verticalScale = verticalScale;
    segment.widthQ16 = floatToQ16(width);
    segment.verticalScaleQ16 = floatToQ16(verticalScale);
    segment.hasChildren = false;
    segment.firstNode = 0;
    segment.seed = seed;
    segment.startX = x;
    segment.startY = y;
    segment.startZ = z;
    segment.startYaw = yaw;
    segment.startPitch = pitch;
    segment.startStep = static_cast<std::int16_t>(startStep);
    segment.endStep = static_cast<std::int16_t>(endStep);

    // The nodes are walked here only for their count and the segment's own
    // bounds (the same integer box continueSourceRecord() used to take from
    // stored nodes): x lies in [blockX, blockX + 1) and 2 * radius in
    // [twiceRadius, twiceRadius + 1], plus an 8-block margin.
    const int_t originX = JavaArithmetic::intMul(record.sourceX, 16);
    const int_t originZ = JavaArithmetic::intMul(record.sourceZ, 16);
    int_t minX = std::numeric_limits<int_t>::max();
    int_t maxX = std::numeric_limits<int_t>::min();
    int_t minZ = std::numeric_limits<int_t>::max();
    int_t maxZ = std::numeric_limits<int_t>::min();
    std::uint32_t nodeCount = 0;
    bool isLargeNode = false;
    CaveFixedBranch branch{};
    const bool branched = walkCaveSegmentFixed(seed, x, y, z, width, yaw, pitch, startStep, endStep, isLargeNode,
        branch, [&](const CaveNodeRecord &node) {
            ++nodeCount;
            const int_t reach = node.twiceRadius + 1 + 8;
            const int_t blockX = originX + node.relBlockX;
            const int_t blockZ = originZ + node.relBlockZ;
            if (blockX - reach < minX) minX = blockX - reach;
            if (blockX + 1 + reach > maxX) maxX = blockX + 1 + reach;
            if (blockZ - reach < minZ) minZ = blockZ - reach;
            if (blockZ + 1 + reach > maxZ) maxZ = blockZ + 1 + reach;
        });
    segment.largeNode = isLargeNode;
    segment.nodeCount = nodeCount;
    segment.ownMinX = minX;
    segment.ownMaxX = maxX;
    segment.ownMinZ = minZ;
    segment.ownMaxZ = maxZ;
    record.segments.push_back(segment);

    if (branched)
    {
        record.segments[index].hasChildren = true;
        recordCaveNodeFixed(record, branch.leftSeed, branch.x, branch.y, branch.z, branch.leftWidth,
                            branch.yaw - 102944, branch.pitch / 3, branch.step, branch.endStep, caveReal(1.0));
        recordCaveNodeFixed(record, branch.rightSeed, branch.x, branch.y, branch.z, branch.rightWidth,
                            branch.yaw + 102944, branch.pitch / 3, branch.step, branch.endStep, caveReal(1.0));
    }
    record.segments[index].subtreeEnd = static_cast<std::uint32_t>(record.segments.size());
    return index;
}

int MapGenCaves::findRecordSlot(int_t sourceX, int_t sourceZ) const
{
    // Open-addressed (x, z) -> slot index over the 64 records: a sweep asks
    // for 289 columns a chunk at Java's radius, and the linear scan of all
    // 64 records for each was a sixth of a cave sweep (ARM-emulated profile).
    std::uint32_t h = recordHash(sourceX, sourceZ);
    for (int probe = 0; probe < kRecordIndexSize; ++probe, h = (h + 1u) & (kRecordIndexSize - 1u))
    {
        const int slot = recordIndex[h];
        if (slot < 0)
            return -1;
        const CaveSourceRecord &record = sourceRecords[slot];
        if (record.valid && record.sourceX == sourceX && record.sourceZ == sourceZ)
            return slot;
    }
    return -1;
}

void MapGenCaves::rebuildRecordIndex()
{
    for (int i = 0; i < kRecordIndexSize; ++i)
        recordIndex[i] = -1;
    for (int i = 0; i < kCaveSourceRecords; ++i)
    {
        if (!sourceRecords[i].valid)
            continue;
        std::uint32_t h = recordHash(sourceRecords[i].sourceX, sourceRecords[i].sourceZ);
        while (recordIndex[h] >= 0)
            h = (h + 1u) & (kRecordIndexSize - 1u);
        recordIndex[h] = static_cast<std::int8_t>(i);
    }
}

int MapGenCaves::sourceRecordFor(World *world, int_t sourceX, int_t sourceZ, long_t worldSeed)
{
    ++recordClock;
    int victim = -1;
    if (!recordIndexValid)
    {
        rebuildRecordIndex();
        recordIndexValid = true;
    }
    if (const int found = findRecordSlot(sourceX, sourceZ); found >= 0)
    {
        CaveSourceRecord &record = sourceRecords[found];
        {
            record.lastUse = recordClock;
            record.sweep = sweepId;
            return found;
        }
    }
    // Plan the column first: most have no tunnel at all (14 in 15 in Java's
    // caves), and those are answered from the scratch record without touching
    // the cache -- caching them pushed recorded tunnel systems out and made
    // every sweep re-index the cache.
    if (emptyColumns.size() != kEmptyColumns || emptyColumnsSeed != worldSeed)
    {
        emptyColumns.assign(kEmptyColumns, EmptyColumn{INT32_MIN, INT32_MIN});
        emptyColumnsSeed = worldSeed;
    }
    EmptyColumn &emptySlot = emptyColumns[static_cast<std::uint32_t>(sourceX * 73856093 ^ sourceZ * 19349663) &
        static_cast<std::uint32_t>(kEmptyColumns - 1)];
    const bool knownEmpty = emptySlot.x == sourceX && emptySlot.z == sourceZ;
    pendingJobs.clear();
    if (!knownEmpty)
    {
        planOnly = true;
        rand.setSeed(sourceSeed(sourceX, sourceZ, worldSeed));
        generateChunk(world, sourceX, sourceZ, sourceX, sourceZ, nullptr);
        planOnly = false;
        if (pendingJobs.empty())
            emptySlot = EmptyColumn{sourceX, sourceZ};
    }
    if (pendingJobs.empty())
    {
        CaveSourceRecord &scratch = sourceRecords[kCaveSourceRecords];
        scratch.sourceX = sourceX;
        scratch.sourceZ = sourceZ;
        scratch.valid = false; // not a cache entry
        scratch.complete = true;
        scratch.nextRoot = 0;
        scratch.roots.clear();
        scratch.segments.clear();
        scratch.nodes.clear();
        scratch.plannedRoots.clear();
        return kCaveSourceRecords;
    }

    // A free slot, else the least recently used one this sweep has not
    // planned from (its jobs may still be waiting to be replayed).
    for (int i = 0; i < kCaveSourceRecords; ++i)
    {
        const CaveSourceRecord &record = sourceRecords[i];
        if (!record.valid)
        {
            victim = i;
            break;
        }
        if (record.sweep == sweepId)
            continue;
        if (victim < 0 || record.lastUse < sourceRecords[victim].lastUse)
            victim = i;
    }
    if (victim < 0)
    {
        // Every slot pinned by the current batch (a batch larger than
        // kCaveSourceRecords columns): take the least recently used anyway.
        victim = 0;
        for (int i = 1; i < kCaveSourceRecords; ++i)
            if (sourceRecords[i].lastUse < sourceRecords[victim].lastUse)
                victim = i;
    }

    CaveSourceRecord &record = sourceRecords[victim];
    // Release the slot's storage instead of clear(): a slot that once held a
    // large cave system would keep that capacity for the rest of the session
    // (64 slots at their historical peak was ~2.5 MB of a 12.6 MB heap).
    // (freeRecord() does not touch pendingJobs: the plan above survives.)
    freeRecord(record);
    record.sourceX = sourceX;
    record.sourceZ = sourceZ;
    record.valid = true;
    record.lastUse = recordClock;
    record.sweep = sweepId;
    // The slot changed columns: re-index (64 entries; only on a miss).
    rebuildRecordIndex();
    recordIndexValid = true;

    // The column's draws were taken above, exactly as a sweep takes them
    // (generateChunk() in plan mode only queues its tunnels).
    record.plannedRoots.swap(pendingJobs);
    pendingJobs.clear();
    record.nextRoot = 0;
    record.complete = false;
    return victim;
}

void MapGenCaves::freeRecord(CaveSourceRecord &record)
{
    cachedNodes -= std::min(cachedNodes, recordWeight(record));
    std::vector<CaveSegmentRecord>().swap(record.segments);
    std::vector<CaveNodeRecord>().swap(record.nodes);
    std::vector<std::uint32_t>().swap(record.roots);
    std::vector<CaveJob>().swap(record.plannedRoots);
    record.nextRoot = 0;
    record.complete = false;
    record.valid = false;
    recordIndexValid = false;
}

void MapGenCaves::trimRecords(const CaveSourceRecord *keep)
{
    while (cachedNodes > kCaveMaxCachedNodes)
    {
        int victim = -1;
        for (int i = 0; i < kCaveSourceRecords; ++i)
        {
            const CaveSourceRecord &record = sourceRecords[i];
            if (!record.valid || &record == keep || record.sweep == sweepId || recordWeight(record) == 0)
                continue;
            if (victim < 0 || record.lastUse < sourceRecords[victim].lastUse)
                victim = i;
        }
        if (victim < 0)
            return; // everything left is needed by the batch being replayed
        freeRecord(sourceRecords[victim]);
    }
}

template <class OverBudget>
bool MapGenCaves::continueSourceRecord(CaveSourceRecord &record, const OverBudget &overBudget)
{
    if (record.complete)
        return true;
    while (record.nextRoot < record.plannedRoots.size())
    {
        const CaveJob &job = record.plannedRoots[record.nextRoot++];
        if (fixedNodes)
        {
            const float relX = static_cast<float>(job.x) - static_cast<float>(JavaArithmetic::intMul(record.sourceX, 16));
            const float relZ = static_cast<float>(job.z) - static_cast<float>(JavaArithmetic::intMul(record.sourceZ, 16));
            record.roots.push_back(recordCaveNodeFixed(record, job.seed, floatToQ16(relX),
                                                       floatToQ16(static_cast<float>(job.y)), floatToQ16(relZ),
                                                       job.width, floatToQ16(job.yaw), floatToQ16(job.pitch),
                                                       job.startStep, job.endStep, job.verticalScale));
        }
        else
            record.roots.push_back(recordCaveNode(record, job.seed, job.x, job.y, job.z, job.width,
                                                  job.yaw, job.pitch, job.startStep, job.endStep,
                                                  job.verticalScale));
        if (record.nextRoot < record.plannedRoots.size() && overBudget())
            return false;
    }
    std::vector<CaveJob>().swap(record.plannedRoots);
    record.nextRoot = 0;

    // Subtree bounds, children (stored after their parent) first. Integer:
    // x lies in [blockX, blockX + 1) and 2 * radius in [twiceRadius,
    // twiceRadius + 1], plus an 8-block margin.
    for (std::size_t i = record.segments.size(); i-- > 0;)
    {
        CaveSegmentRecord &segment = record.segments[i];
        int_t minX = std::numeric_limits<int_t>::max();
        int_t maxX = std::numeric_limits<int_t>::min();
        int_t minZ = std::numeric_limits<int_t>::max();
        int_t maxZ = std::numeric_limits<int_t>::min();
        const int_t originX = JavaArithmetic::intMul(record.sourceX, 16);
        const int_t originZ = JavaArithmetic::intMul(record.sourceZ, 16);
        if (fixedNodes)
        {
            minX = segment.ownMinX;
            maxX = segment.ownMaxX;
            minZ = segment.ownMinZ;
            maxZ = segment.ownMaxZ;
        }
        for (std::uint32_t n = 0; !fixedNodes && n < segment.nodeCount; ++n)
        {
            const CaveNodeRecord &node = record.nodes[segment.firstNode + n];
            const int_t reach = node.twiceRadius + 1 + 8;
            const int_t blockX = originX + node.relBlockX;
            const int_t blockZ = originZ + node.relBlockZ;
            if (blockX - reach < minX) minX = blockX - reach;
            if (blockX + 1 + reach > maxX) maxX = blockX + 1 + reach;
            if (blockZ - reach < minZ) minZ = blockZ - reach;
            if (blockZ + 1 + reach > maxZ) maxZ = blockZ + 1 + reach;
        }
        segment.ownMinX = minX;
        segment.ownMaxX = maxX;
        segment.ownMinZ = minZ;
        segment.ownMaxZ = maxZ;
        if (segment.hasChildren)
        {
            const std::uint32_t children[2] = {static_cast<std::uint32_t>(i + 1),
                                               record.segments[i + 1].subtreeEnd};
            for (std::uint32_t child : children)
            {
                const CaveSegmentRecord &c = record.segments[child];
                if (c.minX < minX) minX = c.minX;
                if (c.maxX > maxX) maxX = c.maxX;
                if (c.minZ < minZ) minZ = c.minZ;
                if (c.maxZ > maxZ) maxZ = c.maxZ;
            }
        }
        segment.minX = minX;
        segment.maxX = maxX;
        segment.minZ = minZ;
        segment.maxZ = maxZ;
    }
    // Vectors grow by doubling; the record is complete now.
    record.segments.shrink_to_fit();
    record.nodes.shrink_to_fit();
    record.roots.shrink_to_fit();
    record.complete = true;
    cachedNodes += recordWeight(record);
    trimRecords(&record);
    return true;
}

// generateCaveNode()'s target-dependent half, over a recorded segment: the
// same reach test (stop, children included), node box test (skip), carve
// (skip on water) and large-node stop, in the same order on the same values.
// The plain DS keeps only a few walks (its 4 MB); the DSi keeps the dozens a
// cave system spread over the loaded area has.
#if defined(DSI_NTR_BUILD)
#define DSI_CAVE_WALK_CACHE 8
#elif defined(DSI_PLATFORM)
#define DSI_CAVE_WALK_CACHE 64
#else
#define DSI_CAVE_WALK_CACHE 64
#endif

const MapGenCaves::CaveNodeRecord *MapGenCaves::walkedNodes(const CaveSegmentRecord &segment)
{
    std::int32_t widthBits;
    std::memcpy(&widthBits, &segment.width, sizeof(widthBits));
    if (walkCache.size() != DSI_CAVE_WALK_CACHE)
        walkCache.resize(DSI_CAVE_WALK_CACHE);
    CaveWalkCacheEntry *slot = nullptr;
    for (CaveWalkCacheEntry &e : walkCache)
    {
        if (e.valid && e.seed == segment.seed && e.startX == segment.startX && e.startY == segment.startY &&
            e.startZ == segment.startZ && e.startYaw == segment.startYaw && e.startPitch == segment.startPitch &&
            e.widthBits == widthBits && e.startStep == segment.startStep && e.endStep == segment.endStep)
        {
            e.lastUse = ++walkCacheClock;
            return e.nodes.data();
        }
        if (slot == nullptr || !e.valid || (slot->valid && e.lastUse < slot->lastUse))
            slot = &e;
    }
    slot->valid = false;
    slot->nodes.clear();
    bool isLargeNode = false;
    CaveFixedBranch branch;
    std::vector<CaveNodeRecord> &out = slot->nodes;
    walkCaveSegmentFixed(segment.seed, segment.startX, segment.startY, segment.startZ, segment.width,
        segment.startYaw, segment.startPitch, segment.startStep, segment.endStep, isLargeNode, branch,
        [&out](const CaveNodeRecord &node) { out.push_back(node); });
    slot->seed = segment.seed;
    slot->startX = segment.startX;
    slot->startY = segment.startY;
    slot->startZ = segment.startZ;
    slot->startYaw = segment.startYaw;
    slot->startPitch = segment.startPitch;
    slot->widthBits = widthBits;
    slot->startStep = segment.startStep;
    slot->endStep = segment.endStep;
    slot->valid = true;
    slot->lastUse = ++walkCacheClock;
    return out.data();
}

template <class OverBudget>
MapGenCaves::CaveSegmentReplay MapGenCaves::replayCaveSegment(
    const CaveSourceRecord &record, std::uint32_t segmentIndex, std::uint32_t &firstNode,
    int_t chunkX, int_t chunkZ, byte_t blocks[], const OverBudget &overBudget)
{
    const CaveSegmentRecord &segment = record.segments[segmentIndex];
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const CaveReal chunkCenterX = caveReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const CaveReal chunkCenterZ = caveReal(JavaArithmetic::intAdd(chunkBlockZ, 8));

    const int_t centerX = JavaArithmetic::intAdd(chunkBlockX, 8);
    const int_t centerZ = JavaArithmetic::intAdd(chunkBlockZ, 8);

    // No node of this subtree can pass the box test below for this target, so
    // none carves; what it would stop or skip does not matter.
    if (segment.maxX < centerX - 16 || segment.minX > centerX + 16 ||
        segment.maxZ < centerZ - 16 || segment.minZ > centerZ + 16)
        return CaveSegmentReplay::Stopped;
    // None of this segment's own nodes can carve here: with fixed-point
    // records, skip straight to its children (they make their own tests).
    if (fixedNodes &&
        (segment.ownMaxX < centerX - 16 || segment.ownMinX > centerX + 16 ||
         segment.ownMaxZ < centerZ - 16 || segment.ownMinZ > centerZ + 16))
        return CaveSegmentReplay::Finished;

    const CaveReal maxDistance = fixedNodes ? caveReal(0.0) : caveReal(segment.width + 2.0f + 16.0f);
    // maxDistance is in [reachFloor, reachFloor + 1).
    const int_t reachFloor = fixedNodes ? (segment.widthQ16 >> 16) + 18 : JavaArithmetic::floorFloatBits(maxDistance);
    const int_t reachLowSquared = reachFloor * reachFloor;
    const int_t reachHighSquared = (reachFloor + 1) * (reachFloor + 1);
    const int_t originX = JavaArithmetic::intMul(record.sourceX, 16);
    const int_t originZ = JavaArithmetic::intMul(record.sourceZ, 16);
    const CaveReal verticalScale = segment.verticalScale;
    // Fixed-point records: node x/z relative to the source origin, moved to
    // the target chunk's origin; the reach in Q16, squared in Q32.
    const std::int32_t offsetX = (originX - chunkBlockX) << 16;
    const std::int32_t offsetZ = (originZ - chunkBlockZ) << 16;
    const std::int64_t maxDistanceQ16 = static_cast<std::int64_t>(segment.widthQ16) + (18 << 16);
    const std::int64_t maxDistanceSquaredQ32 = fixedNodes ? maxDistanceQ16 * maxDistanceQ16 : 0;
    const CaveNodeRecord *nodes = nullptr;
    if (fixedNodes)
        nodes = walkedNodes(segment);
    else
    {
        nodes = record.nodes.data() + segment.firstNode;
    }
    for (std::uint32_t n = firstNode; n < segment.nodeCount; ++n)
    {
        const CaveNodeRecord &rec = nodes[n];
        struct
        {
            int_t blockX, blockZ, twiceRadius, remaining;
        } const node = {originX + rec.relBlockX, originZ + rec.relBlockZ, rec.twiceRadius, rec.remaining};
        const CaveReal x = rec.x;
        const CaveReal z = rec.z;
        const CaveReal horizontalRadius = rec.horizontalRadius;

        // Both tests below are first settled with integers when the node is
        // clearly on one side (x is in [blockX, blockX + 1), 2 * radius in
        // [twiceRadius, twiceRadius + 1]; margins of a block and of one unit
        // of squared distance cover the float rounding of the exact forms),
        // and only near a threshold evaluated in float exactly as before. An
        // ARM-emulated profile had these per-node tests at ~9% of a sweep.
        const int_t remaining = node.remaining;
        const int_t dxLow = node.blockX - centerX; // dx in [dxLow, dxLow + 1)
        const int_t dzLow = node.blockZ - centerZ;
        const int_t adxMin = dxLow >= 0 ? dxLow : (dxLow + 1 <= 0 ? -(dxLow + 1) : 0);
        const int_t adzMin = dzLow >= 0 ? dzLow : (dzLow + 1 <= 0 ? -(dzLow + 1) : 0);
        const int_t adxMax = dxLow >= 0 ? dxLow + 1 : -dxLow;
        const int_t adzMax = dzLow >= 0 ? dzLow + 1 : -dzLow;
        const int_t distanceMin = adxMin * adxMin + adzMin * adzMin - remaining * remaining;
        const int_t distanceMax = adxMax * adxMax + adzMax * adzMax - remaining * remaining;
        if (distanceMin > reachHighSquared + 1)
            return CaveSegmentReplay::Stopped;
        if (distanceMax >= reachLowSquared - 1 && fixedNodes)
        {
            const std::int64_t dx = rec.xq + offsetX - (8 << 16);
            const std::int64_t dz = rec.zq + offsetZ - (8 << 16);
            const std::int64_t steps = static_cast<std::int64_t>(remaining) << 16;
            if (dx * dx + dz * dz - steps * steps > maxDistanceSquaredQ32)
                return CaveSegmentReplay::Stopped;
        }
        else if (distanceMax >= reachLowSquared - 1)
        {
            const CaveReal dx = x - chunkCenterX;
            const CaveReal dz = z - chunkCenterZ;
            const CaveReal remainingReal = caveReal(remaining);
            if (dx * dx + dz * dz - remainingReal * remainingReal > maxDistance * maxDistance)
                return CaveSegmentReplay::Stopped;
        }

        const int_t radiusLow = node.twiceRadius;
        const int_t radiusHigh = node.twiceRadius + 1;
        const bool outside =
            node.blockX + 2 + radiusHigh < centerX - 16 || node.blockZ + 2 + radiusHigh < centerZ - 16 ||
            node.blockX - 1 > centerX + 16 + radiusHigh || node.blockZ - 1 > centerZ + 16 + radiusHigh;
        if (outside)
            continue;
        const bool inside =
            node.blockX - 1 >= centerX - 16 - radiusLow && node.blockZ - 1 >= centerZ - 16 - radiusLow &&
            node.blockX + 2 <= centerX + 16 + radiusLow && node.blockZ + 2 <= centerZ + 16 + radiusLow;
        if (!inside && fixedNodes)
        {
            const std::int32_t lx = rec.xq + offsetX;
            const std::int32_t lz = rec.zq + offsetZ;
            const std::int32_t span = rec.radiusQ * 2;
            if (lx < -(8 << 16) - span || lz < -(8 << 16) - span ||
                lx > (24 << 16) + span || lz > (24 << 16) + span)
                continue;
        }
        else if (!inside &&
            (x < chunkCenterX - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
             z < chunkCenterZ - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
             x > chunkCenterX + caveReal(16.0) + horizontalRadius * caveReal(2.0) ||
             z > chunkCenterZ + caveReal(16.0) + horizontalRadius * caveReal(2.0)))
            continue;

        const bool carved = fixedNodes
            ? carveCaveNodeQ16(chunkX, chunkZ, blocks, rec.xq + offsetX, rec.yq, rec.zq + offsetZ,
                               rec.radiusQ, segment.verticalScaleQ16)
            : carveCaveNode(chunkX, chunkZ, blocks, x, rec.y, z, horizontalRadius, horizontalRadius * verticalScale);
        if (carved && segment.largeNode)
            return CaveSegmentReplay::Stopped;
        if (overBudget())
        {
            firstNode = n + 1;
            return CaveSegmentReplay::Paused;
        }
    }

    // On to the children, if any: they follow this segment in pre-order.
    return CaveSegmentReplay::Finished;
}

bool MapGenCaves::generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                     int_t &cursor, int_t sourceBudget, long long budgetUs)
{
    const long_t worldSeed = prepareSourceSeeding(world);
    const bool fixed = dsiFixedCaves() != 0;
    if (!recordsSeedValid || recordsSeed != worldSeed || fixed != fixedNodes)
    {
        fixedNodes = fixed;
        for (CaveSourceRecord &record : sourceRecords)
            freeRecord(record);
        cachedNodes = 0;
        recordsSeedValid = true;
        recordsSeed = worldSeed;
    }

    const int_t axis = JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceRange, 2), 1);
    const int_t columnCount = JavaArithmetic::intMul(axis, axis);
    const int_t minSourceX = JavaArithmetic::intSub(chunkX, sourceRange);
    const int_t minSourceZ = JavaArithmetic::intSub(chunkZ, sourceRange);

    if (cursor <= 0)
    {
        // A fresh sweep (also a restarted one): drop any jobs of an abandoned one.
        cursor = 0;
        replayJobs.clear();
        nextJob = 0;
        replayJobActive = false;
        ++sweepId;
    }

    // Plan and replay in order until the budget is spent. The budget is
    // checked after every source column planned and every node carved, and a
    // job stopped mid-way resumes at its next node on the next call: one
    // wide tunnel used to be carved in one go (single cave steps of 20-76 ms
    // in log 97705aae). Whatever is done within one call, at least one source
    // column is planned or one node replayed, so every call makes progress.
    const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
    const auto overBudget = [startUs, budgetUs]() {
        return budgetUs > 0 &&
            static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs;
    };
    for (;;)
    {
        if (nextJob >= replayJobs.size())
        {
            if (cursor >= columnCount || overBudget())
                break;
            // Records are pinned only while the batch planned below still has
            // jobs to replay (sourceRecordFor() keeps this batch's records):
            // pinning a whole sweep held 289 columns at Java's radius of 8,
            // more than the kCaveSourceRecords slots there are.
            ++sweepId;
            replayJobs.clear();
            nextJob = 0;
            replayJobActive = false;
            int_t planned = 0;
            while (cursor < columnCount && (sourceBudget <= 0 || planned < sourceBudget))
            {
                const int_t sourceX = JavaArithmetic::intAdd(minSourceX, cursor / axis);
                const int_t sourceZ = JavaArithmetic::intAdd(minSourceZ, cursor % axis);
                const int source = sourceRecordFor(world, sourceX, sourceZ, worldSeed);
                if (!continueSourceRecord(sourceRecords[source], overBudget))
                    break; // this column again (it resumes) on the next call
                for (std::uint32_t root : sourceRecords[source].roots)
                    replayJobs.push_back(CaveReplayJob{static_cast<std::uint16_t>(source), root});
                cursor = JavaArithmetic::intAdd(cursor, 1);
                planned = JavaArithmetic::intAdd(planned, 1);
                if (overBudget())
                    break;
            }
            continue;
        }

        const CaveReplayJob &job = replayJobs[nextJob];
        const CaveSourceRecord &record = sourceRecords[job.source];
        if (!replayJobActive)
        {
            replaySegment = job.root;
            replayNode = 0;
            replayJobActive = true;
        }
        // Segments are stored in pre-order, so a job is the index range
        // [root, root's subtreeEnd): a finished segment goes on to the next
        // index (its first child, or what follows it), one that stopped
        // early skips its subtree.
        const std::uint32_t end = record.segments[job.root].subtreeEnd;
        bool paused = false;
        while (replaySegment < end)
        {
            const CaveSegmentReplay outcome =
                replayCaveSegment(record, replaySegment, replayNode, chunkX, chunkZ, blocks, overBudget);
            if (outcome == CaveSegmentReplay::Paused)
            {
                paused = true;
                break;
            }
            replaySegment = outcome == CaveSegmentReplay::Finished ? replaySegment + 1 :
                record.segments[replaySegment].subtreeEnd;
            replayNode = 0;
        }
        if (paused)
            break;
        replayJobActive = false;
        ++nextJob;
        if (overBudget())
            break;
    }

    const bool done = cursor >= columnCount && nextJob >= replayJobs.size();
    if (done)
    {
        replayJobs.clear();
        nextJob = 0;
        replayJobActive = false;
    }
    return done;
}
#else
bool MapGenCaves::generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                     int_t &cursor, int_t sourceBudget, long long budgetUs)
{
    const long_t worldSeed = prepareSourceSeeding(world);
    const int_t axis = JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceRange, 2), 1);
    const int_t columnCount = JavaArithmetic::intMul(axis, axis);
    const int_t minSourceX = JavaArithmetic::intSub(chunkX, sourceRange);
    const int_t minSourceZ = JavaArithmetic::intSub(chunkZ, sourceRange);

    if (cursor <= 0)
    {
        // A fresh sweep (also a restarted one): drop any jobs of an abandoned one.
        cursor = 0;
        pendingJobs.clear();
        nextJob = 0;
    }

    // Plan source columns until there is something to carve. Planning is only
    // the random draws -- microseconds -- so a column without caves (most of
    // them) costs nothing worth yielding for.
    while (nextJob >= pendingJobs.size() && cursor < columnCount)
    {
        pendingJobs.clear();
        nextJob = 0;
        planOnly = true;
        int_t planned = 0;
        while (cursor < columnCount && (sourceBudget <= 0 || planned < sourceBudget))
        {
            const int_t sourceX = JavaArithmetic::intAdd(minSourceX, cursor / axis);
            const int_t sourceZ = JavaArithmetic::intAdd(minSourceZ, cursor % axis);
            rand.setSeed(sourceSeed(sourceX, sourceZ, worldSeed));
            generateChunk(world, sourceX, sourceZ, chunkX, chunkZ, blocks);
            cursor = JavaArithmetic::intAdd(cursor, 1);
            planned = JavaArithmetic::intAdd(planned, 1);
        }
        planOnly = false;
    }

    // Carve jobs in order until the budget is spent; always at least one.
    const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
    while (nextJob < pendingJobs.size())
    {
        const CaveJob &job = pendingJobs[nextJob++];
        generateCaveNode(job.seed, chunkX, chunkZ, blocks, job.x, job.y, job.z, job.width,
                         job.yaw, job.pitch, job.startStep, job.endStep, job.verticalScale);
        if (budgetUs > 0 &&
            static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs)
            break;
    }

    const bool done = cursor >= columnCount && nextJob >= pendingJobs.size();
    if (done)
    {
        pendingJobs.clear();
        nextJob = 0;
    }
    return done;
}
#endif
