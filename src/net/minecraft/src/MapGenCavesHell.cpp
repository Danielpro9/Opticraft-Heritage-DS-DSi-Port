#include "MapGenCavesHell.h"
#include "java/Arithmetic.h"

#include <cmath>
#include "World.h"
#include "Block.h"
#include "MathHelper.h"
#include "BlockGrass.h"

namespace
{
using CaveHellReal = MapGenCavesHellReal;

#if PLATFORM_FLOAT_CAVE_GENERATION
static inline int_t caveHellFloor(CaveHellReal value)
{
    return MathHelper::floor_float(value);
}
#else
static inline int_t caveHellFloor(CaveHellReal value)
{
    return MathHelper::floor_double(value);
}
#endif

template <typename T>
static inline CaveHellReal caveHellReal(T value)
{
    return static_cast<CaveHellReal>(value);
}
}

MapGenCavesHell::MapGenCavesHell()
{
}

void MapGenCavesHell::generateCaveNode(int_t i, int_t j, byte_t abyte0[], CaveHellReal x, CaveHellReal y, CaveHellReal z)
{
    generateCaveRoom(i, j, abyte0, x, y, z,
        1.0f + rand.nextFloat() * 6.0f, 0.0f, 0.0f, -1, -1, caveHellReal(0.5));
}

void MapGenCavesHell::generateCaveRoom(int_t i, int_t j, byte_t abyte0[], CaveHellReal x, CaveHellReal y, CaveHellReal z,
    float width, float yaw, float pitch, int_t startStep, int_t endStep, CaveHellReal verticalScale)
{
    const int_t chunkBlockX = JavaArithmetic::intMul(i, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(j, 16);
    const CaveHellReal centerX = caveHellReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const CaveHellReal centerZ = caveHellReal(JavaArithmetic::intAdd(chunkBlockZ, 8));
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    Random random(rand.nextLong());

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, random.nextInt(maxSteps / 4));
    }

    bool singleBranch = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        singleBranch = true;
    }

    const int_t branchStep = random.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = random.nextInt(6) == 0;

    for (; startStep < endStep; ++startStep)
    {
        const float radiusOffset = MathHelper::sin((static_cast<float>(startStep) * 3.1415927f) / static_cast<float>(endStep)) * width * 1.0f;
        const CaveHellReal radius = caveHellReal(1.5) + caveHellReal(radiusOffset);
        const CaveHellReal verticalRadius = radius * verticalScale;
        const float cosPitch = MathHelper::cos(pitch);
        const float sinPitch = MathHelper::sin(pitch);
        x += caveHellReal(MathHelper::cos(yaw) * cosPitch);
        y += caveHellReal(sinPitch);
        z += caveHellReal(MathHelper::sin(yaw) * cosPitch);

        pitch *= gentlePitch ? 0.92f : 0.7f;
        pitch += pitchVelocity * 0.1f;
        yaw += yawVelocity * 0.1f;
        pitchVelocity *= 0.9f;
        yawVelocity *= 0.75f;
        pitchVelocity += random.nextFloatDifferenceTimesNextFloat() * 2.0f;
        yawVelocity += random.nextFloatDifferenceTimesNextFloat() * 4.0f;

        if (!singleBranch && startStep == branchStep && width > 1.0f)
        {
            generateCaveRoom(i, j, abyte0, x, y, z,
                random.nextFloat() * 0.5f + 0.5f, yaw - 1.5707964f, pitch / 3.0f,
                startStep, endStep, caveHellReal(1.0));
            generateCaveRoom(i, j, abyte0, x, y, z,
                random.nextFloat() * 0.5f + 0.5f, yaw + 1.5707964f, pitch / 3.0f,
                startStep, endStep, caveHellReal(1.0));
            return;
        }

        if (!singleBranch && random.nextInt(4) == 0)
            continue;

        const CaveHellReal deltaX = x - centerX;
        const CaveHellReal deltaZ = z - centerZ;
        const CaveHellReal remaining = caveHellReal(endStep - startStep);
        const CaveHellReal maxReach = caveHellReal(width + 2.0f + 16.0f);
        if ((deltaX * deltaX + deltaZ * deltaZ) - remaining * remaining > maxReach * maxReach)
            return;

        if (x < centerX - caveHellReal(16.0) - radius * caveHellReal(2.0) ||
            z < centerZ - caveHellReal(16.0) - radius * caveHellReal(2.0) ||
            x > centerX + caveHellReal(16.0) + radius * caveHellReal(2.0) ||
            z > centerZ + caveHellReal(16.0) + radius * caveHellReal(2.0))
            continue;

        int_t minX = JavaArithmetic::intSub(JavaArithmetic::intSub(caveHellFloor(x - radius), chunkBlockX), 1);
        int_t maxX = JavaArithmetic::intAdd(JavaArithmetic::intSub(caveHellFloor(x + radius), chunkBlockX), 1);
        int_t minY = JavaArithmetic::intSub(caveHellFloor(y - verticalRadius), 1);
        int_t maxY = JavaArithmetic::intAdd(caveHellFloor(y + verticalRadius), 1);
        int_t minZ = JavaArithmetic::intSub(JavaArithmetic::intSub(caveHellFloor(z - radius), chunkBlockZ), 1);
        int_t maxZ = JavaArithmetic::intAdd(JavaArithmetic::intSub(caveHellFloor(z + radius), chunkBlockZ), 1);

        if (minX < 0) minX = 0;
        if (maxX > 16) maxX = 16;
        if (minY < 1) minY = 1;
        if (maxY > 120) maxY = 120;
        if (minZ < 0) minZ = 0;
        if (maxZ > 16) maxZ = 16;

        bool foundLava = false;
        for (int_t localX = minX; !foundLava && localX < maxX; ++localX)
        {
            for (int_t localZ = minZ; !foundLava && localZ < maxZ; ++localZ)
            {
                for (int_t blockY = maxY + 1; !foundLava && blockY >= minY - 1; --blockY)
                {
                    const int_t index = (localX * 16 + localZ) * 128 + blockY;
                    if (blockY < 0 || blockY >= 128)
                        continue;
                    if (abyte0[index] == Block::lavaMoving->blockID || abyte0[index] == Block::lavaStill->blockID)
                        foundLava = true;
                    if (blockY != minY - 1 && localX != minX && localX != maxX - 1 && localZ != minZ && localZ != maxZ - 1)
                        blockY = minY;
                }
            }
        }

        if (foundLava)
            continue;

#if PLATFORM_FLOAT_CAVE_GENERATION
        const CaveHellReal inverseRadius = caveHellReal(1.0) / radius;
        const CaveHellReal inverseVerticalRadius = caveHellReal(1.0) / verticalRadius;
#endif
        for (int_t localX = minX; localX < maxX; ++localX)
        {
#if PLATFORM_FLOAT_CAVE_GENERATION
            const CaveHellReal normalizedX = (caveHellReal(JavaArithmetic::intAdd(localX, chunkBlockX)) + caveHellReal(0.5) - x) * inverseRadius;
#else
            const CaveHellReal normalizedX = (caveHellReal(JavaArithmetic::intAdd(localX, chunkBlockX)) + caveHellReal(0.5) - x) / radius;
#endif
            const CaveHellReal normalizedXSq = normalizedX * normalizedX;
            for (int_t localZ = minZ; localZ < maxZ; ++localZ)
            {
#if PLATFORM_FLOAT_CAVE_GENERATION
                const CaveHellReal normalizedZ = (caveHellReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) + caveHellReal(0.5) - z) * inverseRadius;
#else
                const CaveHellReal normalizedZ = (caveHellReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) + caveHellReal(0.5) - z) / radius;
#endif
#if PLATFORM_FLOAT_CAVE_GENERATION
                const CaveHellReal horizontalSq = normalizedXSq + normalizedZ * normalizedZ;
#endif
#if PLATFORM_DSI && PLATFORM_FLOAT_CAVE_GENERATION
                // The voxels carved in a column are one run: normalizedY falls
                // monotonically with blockY and every operation of the test is
                // monotonic, so start at the voxel nearest the centre (smallest
                // |normalizedY|, inside if any voxel is) and walk out each way
                // until the test fails -- the same test on the same voxels as
                // the full loop below, without evaluating the ones above and
                // below the run.
                {
                    const auto inside = [&](int_t blockY) -> bool {
                        const CaveHellReal normalizedY = (caveHellReal(blockY) + caveHellReal(0.5) - y) * inverseVerticalRadius;
                        return normalizedY > caveHellReal(-0.7) && horizontalSq + normalizedY * normalizedY < caveHellReal(1.0);
                    };
                    int_t centre = caveHellFloor(y);
                    if (centre > maxY - 1) centre = maxY - 1;
                    if (centre < minY) centre = minY;
                    if (minY > maxY - 1 || !inside(centre))
                        continue;
                    int_t top = centre;
                    while (top + 1 <= maxY - 1 && inside(top + 1))
                        ++top;
                    int_t bottom = centre;
                    while (bottom - 1 >= minY && inside(bottom - 1))
                        --bottom;
                    // The full loop's index runs one above the voxel tested.
                    byte_t *column = abyte0 + (localX * 16 + localZ) * 128 + 1;
                    const byte_t netherrackId = static_cast<byte_t>(Block::netherrack->blockID);
                    const byte_t dirtId = static_cast<byte_t>(Block::dirt->blockID);
                    const byte_t grassId = static_cast<byte_t>(Block::grass->blockID);
                    for (int_t blockY = top; blockY >= bottom; --blockY)
                    {
                        const byte_t blockId = column[blockY];
                        if (blockId == netherrackId || blockId == dirtId || blockId == grassId)
                            column[blockY] = 0;
                    }
                    continue;
                }
#endif
                int_t index = (localX * 16 + localZ) * 128 + maxY;
                for (int_t blockY = maxY - 1; blockY >= minY; --blockY)
                {
#if PLATFORM_FLOAT_CAVE_GENERATION
                    const CaveHellReal normalizedY = (caveHellReal(blockY) + caveHellReal(0.5) - y) * inverseVerticalRadius;
                    const bool insideCave = horizontalSq + normalizedY * normalizedY < caveHellReal(1.0);
#else
                    const CaveHellReal normalizedY = (caveHellReal(blockY) + caveHellReal(0.5) - y) / verticalRadius;
                    const bool insideCave = normalizedX * normalizedX + normalizedY * normalizedY + normalizedZ * normalizedZ < caveHellReal(1.0);
#endif
                    if (normalizedY > caveHellReal(-0.7) && insideCave)
                    {
                        const byte_t blockId = abyte0[index];
                        if (blockId == Block::netherrack->blockID || blockId == Block::dirt->blockID || blockId == Block::grass->blockID)
                            abyte0[index] = 0;
                    }
                    --index;
                }
            }
        }

        if (singleBranch)
            break;
    }
}

#if PLATFORM_DSI
namespace
{
// sin(i * pi / 512) * 16384, i = 0..256: a quarter wave, 1024 steps a turn.
const std::int16_t kCaveSinQ14[257] = {
    0, 101, 201, 302, 402, 503, 603, 704, 804, 904, 1005, 1105, 1205, 1306, 1406, 1506,
    1606, 1706, 1806, 1906, 2006, 2105, 2205, 2305, 2404, 2503, 2603, 2702, 2801, 2900, 2999, 3098,
    3196, 3295, 3393, 3492, 3590, 3688, 3786, 3883, 3981, 4078, 4176, 4273, 4370, 4467, 4563, 4660,
    4756, 4852, 4948, 5044, 5139, 5235, 5330, 5425, 5520, 5614, 5708, 5803, 5897, 5990, 6084, 6177,
    6270, 6363, 6455, 6547, 6639, 6731, 6823, 6914, 7005, 7096, 7186, 7276, 7366, 7456, 7545, 7635,
    7723, 7812, 7900, 7988, 8076, 8163, 8250, 8337, 8423, 8509, 8595, 8680, 8765, 8850, 8935, 9019,
    9102, 9186, 9269, 9352, 9434, 9516, 9598, 9679, 9760, 9841, 9921, 10001, 10080, 10159, 10238, 10316,
    10394, 10471, 10549, 10625, 10702, 10778, 10853, 10928, 11003, 11077, 11151, 11224, 11297, 11370, 11442, 11514,
    11585, 11656, 11727, 11797, 11866, 11935, 12004, 12072, 12140, 12207, 12274, 12340, 12406, 12472, 12537, 12601,
    12665, 12729, 12792, 12854, 12916, 12978, 13039, 13100, 13160, 13219, 13279, 13337, 13395, 13453, 13510, 13567,
    13623, 13678, 13733, 13788, 13842, 13896, 13949, 14001, 14053, 14104, 14155, 14206, 14256, 14305, 14354, 14402,
    14449, 14497, 14543, 14589, 14635, 14680, 14724, 14768, 14811, 14854, 14896, 14937, 14978, 15019, 15059, 15098,
    15137, 15175, 15213, 15250, 15286, 15322, 15357, 15392, 15426, 15460, 15493, 15525, 15557, 15588, 15619, 15649,
    15679, 15707, 15736, 15763, 15791, 15817, 15843, 15868, 15893, 15917, 15941, 15964, 15986, 16008, 16029, 16049,
    16069, 16088, 16107, 16125, 16143, 16160, 16176, 16192, 16207, 16221, 16235, 16248, 16261, 16273, 16284, 16295,
    16305, 16315, 16324, 16332, 16340, 16347, 16353, 16359, 16364, 16369, 16373, 16376, 16379, 16381, 16383, 16384,
    16384,
};

// sin of an angle in radians * 65536, as Q14.
inline std::int32_t caveSinQ14(std::int32_t angleQ16)
{
    // 1024 / (2 pi * 65536) * 2^32
    const std::int32_t index = static_cast<std::int32_t>((static_cast<std::int64_t>(angleQ16) * 10680707LL) >> 32);
    const int i = index & 0xff;
    switch ((index >> 8) & 3)
    {
    case 0: return kCaveSinQ14[i];
    case 1: return kCaveSinQ14[256 - i];
    case 2: return -kCaveSinQ14[i];
    default: return -kCaveSinQ14[256 - i];
    }
}

inline std::int32_t caveCosQ14(std::int32_t angleQ16)
{
    return caveSinQ14(angleQ16 + 102944); // + pi / 2
}

inline std::int32_t caveMulQ16(std::int32_t a, std::int32_t factorQ16)
{
    return static_cast<std::int32_t>((static_cast<std::int64_t>(a) * factorQ16) >> 16);
}

// (nextFloat() - nextFloat()) * nextFloat() * 2^scaleBits, as Q16.
inline std::int32_t caveRandomTurn(Random &random, int scaleBits)
{
    const std::int32_t a = random.next(24);
    const std::int32_t b = random.next(24);
    const std::int32_t c = random.next(24);
    return static_cast<std::int32_t>((static_cast<std::int64_t>(a - b) * c) >> (32 - scaleBits));
}
}

// generateCaveRoom() without a target chunk, in integers: the same draws in
// the same order and the same path, every carved step kept as a node. The
// float walk was ~2000 instructions a step in soft-float calls (five table
// sines behind int-to-float conversions, the turns, the random floats), and a
// column with several systems was the longest single generation step of a
// Nether chunk. Positions are Q16 blocks from the source column's corner,
// angles Q16 radians, the sines a 1024-step table.
#if defined(__arm__)
__attribute__((target("arm")))
#endif
void MapGenCavesHell::dsiRecordRoom(std::vector<DsiCaveNode> &nodes, std::int32_t x, std::int32_t y, std::int32_t z,
    std::int32_t width, std::int32_t yaw, std::int32_t pitch, int_t startStep, int_t endStep, int verticalShift)
{
    std::int32_t yawVelocity = 0;
    std::int32_t pitchVelocity = 0;
    Random random(rand.nextLong());

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, random.nextInt(maxSteps / 4));
    }

    bool singleBranch = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        singleBranch = true;
    }

    const int_t branchStep = random.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = random.nextInt(6) == 0;
    const std::int32_t stepAngle = 205887 / endStep; // pi / endStep
    const std::int32_t pitchKeep = gentlePitch ? 60293 : 45875; // 0.92, 0.7

    for (; startStep < endStep; ++startStep)
    {
        // 1.5 + sin(step * pi / endStep) * width
        const std::int32_t radius = 98304 + ((caveSinQ14(startStep * stepAngle) * (width >> 2)) >> 12);
        const std::int32_t cosPitch = caveCosQ14(pitch);
        x += (caveCosQ14(yaw) * cosPitch) >> 12;
        y += caveSinQ14(pitch) << 2;
        z += (caveSinQ14(yaw) * cosPitch) >> 12;

        pitch = caveMulQ16(pitch, pitchKeep);
        pitch += caveMulQ16(pitchVelocity, 6554); // * 0.1
        yaw += caveMulQ16(yawVelocity, 6554);
        pitchVelocity = caveMulQ16(pitchVelocity, 58982); // * 0.9
        yawVelocity -= yawVelocity >> 2;                  // * 0.75
        pitchVelocity += caveRandomTurn(random, 1);
        yawVelocity += caveRandomTurn(random, 2);

        if (!singleBranch && startStep == branchStep && width > 65536)
        {
            const std::int32_t leftWidth = (random.next(24) >> 9) + 32768; // nextFloat() * 0.5 + 0.5
            dsiRecordRoom(nodes, x, y, z, leftWidth, yaw - 102944, pitch / 3, startStep, endStep, 0);
            const std::int32_t rightWidth = (random.next(24) >> 9) + 32768;
            dsiRecordRoom(nodes, x, y, z, rightWidth, yaw + 102944, pitch / 3, startStep, endStep, 0);
            return;
        }

        if (!singleBranch && random.nextInt(4) == 0)
            continue;

        DsiCaveNode node;
        node.x = x >> 6;
        node.y = y >> 6;
        node.z = z >> 6;
        node.radius = static_cast<std::int16_t>(radius >> 6);
        node.vertical = static_cast<std::int16_t>(radius >> (6 + verticalShift));
        nodes.push_back(node);

        if (singleBranch)
            break;
    }
}

// The record of a source column: found, or walked now from `rand`, which the
// sweep has just seeded for this column (MapGenBase::generateRange()).
MapGenCavesHell::DsiCaveSource &MapGenCavesHell::dsiSourceFor(int_t sourceX, int_t sourceZ)
{
    // Another world: its columns hold other caves.
    const long_t worldSeed = cachedWorldSeed;
    if (!dsiSourcesSeedValid || dsiSourcesSeed != worldSeed)
    {
        for (DsiCaveSource &source : dsiSources)
        {
            source.valid = false;
            std::vector<DsiCaveNode>().swap(source.nodes);
        }
        dsiSourcesSeedValid = true;
        dsiSourcesSeed = worldSeed;
    }

    DsiCaveSource *victim = &dsiSources[0];
    for (DsiCaveSource &source : dsiSources)
    {
        if (source.valid && source.sourceX == sourceX && source.sourceZ == sourceZ)
        {
            source.lastUse = ++dsiSourceClock;
            return source;
        }
        if (!source.valid ? victim->valid : (victim->valid && source.lastUse < victim->lastUse))
            victim = &source;
    }

    DsiCaveSource &source = *victim;
    source.valid = true;
    source.sourceX = sourceX;
    source.sourceZ = sourceZ;
    source.lastUse = ++dsiSourceClock;
    // Not clear(): a slot that held a large system would keep its storage.
    std::vector<DsiCaveNode>().swap(source.nodes);

    int_t count = rand.nextInt(rand.nextInt(rand.nextInt(10) + 1) + 1);
    if (rand.nextInt(5) != 0)
        count = 0;
    for (int_t n = 0; n < count; n++)
    {
        const std::int32_t x = rand.nextInt(16) << 16;
        const std::int32_t y = rand.nextInt(128) << 16;
        const std::int32_t z = rand.nextInt(16) << 16;
        int_t tunnels = 1;
        if (rand.nextInt(4) == 0)
        {
            const std::int32_t width = 65536 + ((rand.next(24) * 6) >> 8); // 1 + nextFloat() * 6
            dsiRecordRoom(source.nodes, x, y, z, width, 0, 0, -1, -1, 1);
            tunnels += rand.nextInt(4);
        }
        for (int_t t = 0; t < tunnels; t++)
        {
            // nextFloat() * 2 pi; (nextFloat() - 0.5) * 2 / 8; (nextFloat() * 2 + nextFloat()) * 2
            const std::int32_t yaw = static_cast<std::int32_t>((static_cast<std::int64_t>(rand.next(24)) * 411775) >> 24);
            const std::int32_t pitch = (rand.next(24) - 8388608) >> 10;
            const std::int32_t first = rand.next(24);
            const std::int32_t second = rand.next(24);
            const std::int32_t width = (first * 2 + second) >> 7;
            dsiRecordRoom(source.nodes, x, y, z, width, yaw, pitch, 0, 0, 1);
        }
    }
    return source;
}

// Carves the nodes of one source column that reach the target chunk. Same
// box, same lava test and same ellipsoid as generateCaveRoom(), in integers:
// with d = voxel centre - node centre (1/1024 block), a voxel is carved when
// dy > -0.7 vr and dx^2/r^2 + dy^2/vr^2 + dz^2/r^2 < 1, i.e.
// dy^2 r^2 < (r^2 - dx^2 - dz^2) vr^2. The voxels of a column are one run
// around the centre, so the test walks out from there until it fails.
void MapGenCavesHell::dsiReplay(const DsiCaveSource &source, int_t chunkX, int_t chunkZ, byte_t blocks[])
{
    // The target's corner in the source column's frame, where the nodes are.
    const int_t chunkBlockX = (chunkX - source.sourceX) * 16;
    const int_t chunkBlockZ = (chunkZ - source.sourceZ) * 16;
    const byte_t rock = static_cast<byte_t>(Block::netherrack->blockID);
    const byte_t dirt = static_cast<byte_t>(Block::dirt->blockID);
    const byte_t grass = static_cast<byte_t>(Block::grass->blockID);
    const byte_t lavaMoving = static_cast<byte_t>(Block::lavaMoving->blockID);
    const byte_t lavaStill = static_cast<byte_t>(Block::lavaStill->blockID);
    for (const DsiCaveNode &node : source.nodes)
    {
        int_t minX = ((node.x - node.radius) >> 10) - chunkBlockX - 1;
        int_t maxX = ((node.x + node.radius) >> 10) - chunkBlockX + 1;
        if (minX < 0) minX = 0;
        if (maxX > 16) maxX = 16;
        if (minX >= maxX)
            continue;
        int_t minZ = ((node.z - node.radius) >> 10) - chunkBlockZ - 1;
        int_t maxZ = ((node.z + node.radius) >> 10) - chunkBlockZ + 1;
        if (minZ < 0) minZ = 0;
        if (maxZ > 16) maxZ = 16;
        if (minZ >= maxZ)
            continue;
        int_t minY = ((node.y - node.vertical) >> 10) - 1;
        int_t maxY = ((node.y + node.vertical) >> 10) + 1;
        if (minY < 1) minY = 1;
        if (maxY > 120) maxY = 120;

        bool foundLava = false;
        for (int_t localX = minX; !foundLava && localX < maxX; ++localX)
        {
            for (int_t localZ = minZ; !foundLava && localZ < maxZ; ++localZ)
            {
                const byte_t *column = blocks + (localX * 16 + localZ) * 128;
                for (int_t blockY = maxY + 1; !foundLava && blockY >= minY - 1; --blockY)
                {
                    if (blockY < 0 || blockY >= 128)
                        continue;
                    if (column[blockY] == lavaMoving || column[blockY] == lavaStill)
                        foundLava = true;
                    if (blockY != minY - 1 && localX != minX && localX != maxX - 1 && localZ != minZ && localZ != maxZ - 1)
                        blockY = minY;
                }
            }
        }
        if (foundLava || minY > maxY - 1)
            continue;

        const std::int32_t r2 = static_cast<std::int32_t>(node.radius) * node.radius;
        const std::int32_t vr2 = static_cast<std::int32_t>(node.vertical) * node.vertical;
        // dy > -0.7 vr, as dy * 10 > -7 vr.
        const std::int32_t floorTimes10 = -7 * static_cast<std::int32_t>(node.vertical);
        int_t centre = node.y >> 10;
        if (centre > maxY - 1) centre = maxY - 1;
        if (centre < minY) centre = minY;
        for (int_t localX = minX; localX < maxX; ++localX)
        {
            const std::int32_t dx = (localX + chunkBlockX) * 1024 + 512 - node.x;
            const std::int32_t dx2 = dx * dx;
            for (int_t localZ = minZ; localZ < maxZ; ++localZ)
            {
                const std::int32_t dz = (localZ + chunkBlockZ) * 1024 + 512 - node.z;
                const std::int32_t rest = r2 - dx2 - dz * dz;
                if (rest <= 0)
                    continue;
                const std::int64_t limit = static_cast<std::int64_t>(rest) * vr2;
                const auto inside = [&](int_t blockY) -> bool {
                    const std::int32_t dy = blockY * 1024 + 512 - node.y;
                    return dy * 10 > floorTimes10 &&
                        static_cast<std::int64_t>(dy * dy) * r2 < limit;
                };
                if (!inside(centre))
                    continue;
                int_t top = centre;
                while (top + 1 <= maxY - 1 && inside(top + 1))
                    ++top;
                int_t bottom = centre;
                while (bottom - 1 >= minY && inside(bottom - 1))
                    --bottom;
                // As the float loop: the block written is the one above the
                // voxel tested.
                byte_t *column = blocks + (localX * 16 + localZ) * 128 + 1;
                for (int_t blockY = top; blockY >= bottom; --blockY)
                {
                    const byte_t blockId = column[blockY];
                    if (blockId == rock || blockId == dirt || blockId == grass)
                        column[blockY] = 0;
                }
            }
        }
    }
}
#endif

void MapGenCavesHell::generateChunk(World *world, int_t i, int_t j, int_t k, int_t l, byte_t abyte0[])
{
#if PLATFORM_DSI
	(void)world;
	dsiReplay(dsiSourceFor(i, j), k, l, abyte0);
	return;
#endif
	int_t i1 = rand.nextInt(rand.nextInt(rand.nextInt(10) + 1) + 1);
	if (rand.nextInt(5) != 0)
		i1 = 0;

	for (int_t j1 = 0; j1 < i1; j1++)
	{
		const CaveHellReal d = caveHellReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(i, 16), rand.nextInt(16)));
		const CaveHellReal d1 = caveHellReal(rand.nextInt(128));
		const CaveHellReal d2 = caveHellReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(j, 16), rand.nextInt(16)));
		int_t k1 = 1;
		if (rand.nextInt(4) == 0)
		{
			generateCaveNode(k, l, abyte0, d, d1, d2);
			k1 += rand.nextInt(4);
		}
		for (int_t l1 = 0; l1 < k1; l1++)
		{
			float f = rand.nextFloat() * 3.1415927f * 2.0f;
			float f1 = ((rand.nextFloat() - 0.5f) * 2.0f) / 8.0f;
			const float f2First = rand.nextFloat();
			const float f2Second = rand.nextFloat();
			float f2 = f2First * 2.0f + f2Second;
			generateCaveRoom(k, l, abyte0, d, d1, d2, f2 * 2.0f, f, f1, 0, 0, caveHellReal(0.5));
		}
	}
}
