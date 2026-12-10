#include "BlockFlowing.h"
#include "World.h"
#include "WorldProvider.h"
#include "Material.h"
#include "Block.h"
#include "platform/PlatformTuning.h"

#include <cstdint>
#include <cstring>

BlockFlowing::BlockFlowing(int_t i, Material *material) : BlockFluid(i, material)
{
    numAdjacentSources = 0;
    for (int_t n = 0; n < 4; n++) { isOptimalFlowDirection[n] = false; flowCost[n] = 0; }
}

void BlockFlowing::getFlowDirection(World *world, int_t i, int_t j, int_t k)
{
    int_t l = world->getBlockMetadata(i, j, k);
    world->setBlockAndMetadata(i, j, k, blockID + 1, l);
#if !PLATFORM_DSI
    // Flowing -> still at the same level draws the same: the DSi mesher treats
    // 8/9 and 10/11 alike, so no section is rebuilt for it (these were most of
    // the "tick" rebuilds, 63-67% of mesh time, log d3e25856).
    world->markBlocksDirty(i, j, k, i, j, k);
    world->markBlockNeedsUpdate(i, j, k);
#endif
}

void BlockFlowing::updateTick(World *world, int_t i, int_t j, int_t k, Random &random)
{
    int_t l    = getFlowDecay(world, i, j, k);
    byte_t byte0 = 1;
    if (blockMaterial == Material::lava && !world->worldProvider->isHellWorld) byte0 = 2;
    bool flag = true;
    if (l > 0)
    {
        int_t i1 = -100;
        numAdjacentSources = 0;
        i1 = getSmallestFlowDecay(world, i - 1, j, k, i1);
        i1 = getSmallestFlowDecay(world, i + 1, j, k, i1);
        i1 = getSmallestFlowDecay(world, i, j, k - 1, i1);
        i1 = getSmallestFlowDecay(world, i, j, k + 1, i1);
        int_t j1 = i1 + byte0;
        if (j1 >= 8 || i1 < 0) j1 = -1;
        if (getFlowDecay(world, i, j + 1, k) >= 0)
        {
            int_t l1 = getFlowDecay(world, i, j + 1, k);
            j1 = (l1 >= 8) ? l1 : l1 + 8;
        }
        if (numAdjacentSources >= 2 && blockMaterial == Material::water)
        {
            if (world->getBlockMaterial(i, j - 1, k)->isSolid())
                j1 = 0;
            else if (world->getBlockMaterial(i, j - 1, k) == blockMaterial && world->getBlockMetadata(i, j, k) == 0)
                j1 = 0;
        }
        if (blockMaterial == Material::lava && l < 8 && j1 < 8 && j1 > l && random.nextInt(4) != 0)
        {
            j1 = l;
            flag = false;
        }
        if (j1 != l)
        {
            l = j1;
            if (l < 0)
                world->setBlockWithNotify(i, j, k, 0);
            else
            {
                world->setBlockMetadataWithNotify(i, j, k, l);
                world->scheduleBlockUpdate(i, j, k, blockID, tickRate());
                world->notifyBlocksOfNeighborChange(i, j, k, blockID);
            }
        }
        else if (flag)
        {
            getFlowDirection(world, i, j, k);
        }
    }
    else
    {
        getFlowDirection(world, i, j, k);
    }
    if (liquidCanDisplaceBlock(world, i, j - 1, k))
    {
        if (blockMaterial == Material::lava && world->getBlockMaterial(i, j - 1, k) == Material::water)
        {
            world->setBlockWithNotify(i, j - 1, k, Block::stone->blockID);
            triggerLavaMixEffects(world, i, j - 1, k);
            return;
        }
        if (l >= 8)
            world->setBlockAndMetadataWithNotify(i, j - 1, k, blockID, l);
        else
            world->setBlockAndMetadataWithNotify(i, j - 1, k, blockID, l + 8);
    }
    else if (l >= 0 && (l == 0 || blockBlocksFlow(world, i, j - 1, k)))
    {
        bool *aflag = getOptimalFlowDirections(world, i, j, k);
        int_t k1 = l + byte0;
        if (l >= 8) k1 = 1;
        if (k1 >= 8) return;
        if (aflag[0]) flowIntoBlock(world, i - 1, j, k, k1);
        if (aflag[1]) flowIntoBlock(world, i + 1, j, k, k1);
        if (aflag[2]) flowIntoBlock(world, i, j, k - 1, k1);
        if (aflag[3]) flowIntoBlock(world, i, j, k + 1, k1);
    }
}

void BlockFlowing::flowIntoBlock(World *world, int_t i, int_t j, int_t k, int_t l)
{
    if (liquidCanDisplaceBlock(world, i, j, k))
    {
        int_t i1 = world->getBlockId(i, j, k);
        if (i1 > 0)
        {
            if (blockMaterial == Material::lava)
                triggerLavaMixEffects(world, i, j, k);
            else
                Block::blocksList[i1]->dropBlockAsItem(world, i, j, k, world->getBlockMetadata(i, j, k));
        }
        world->setBlockAndMetadataWithNotify(i, j, k, blockID, l);
    }
}

int_t BlockFlowing::calculateFlowCost(World *world, int_t i, int_t j, int_t k, int_t l, int_t i1)
{
    int_t j1 = 1000;
    for (int_t k1 = 0; k1 < 4; k1++)
    {
        if ((k1 == 0 && i1 == 1) || (k1 == 1 && i1 == 0) || (k1 == 2 && i1 == 3) || (k1 == 3 && i1 == 2)) continue;
        int_t l1 = i, i2 = j, j2 = k;
        if (k1 == 0) l1--;
        if (k1 == 1) l1++;
        if (k1 == 2) j2--;
        if (k1 == 3) j2++;
        if (neighborRejectsFlow(world, l1, i2, j2)) continue;
        if (!blockBlocksFlow(world, l1, i2 - 1, j2)) return l;
        // Vanilla looks four blocks out for a drop to steer toward; the search
        // fans out threefold per step, so the depth sets the cost of every
        // spreading water tick (PLATFORM_FLUID_FLOW_SEARCH_DEPTH).
        if (l >= PLATFORM_FLUID_FLOW_SEARCH_DEPTH) continue;
        int_t k2 = calculateFlowCost(world, l1, i2, j2, l + 1, k1);
        if (k2 < j1) j1 = k2;
    }
    return j1;
}

#if PLATFORM_DSI
// The same four answers as the search below, from a breadth-first walk with
// the cells' two tests remembered. The original follows every non-reversing
// walk of up to PLATFORM_FLUID_FLOW_SEARCH_DEPTH steps from each of the four
// neighbours -- 40 walks' ends a direction, each cell tested again on every
// walk that passes it (two or three block reads a test): a spring's block of
// lava on a cave floor cost ~1300 reads here, and a lava spring's generation
// spent a third of its 22-140 ms in this search (ARM-emulated profile; log
// 9f0daca5 has such steps at 78 ms on average, 445 ms at worst).
// A direction's cost is the least number of steps from its neighbour cell to
// a cell the liquid can fall from, through cells that take the flow and have
// a floor: that is a shortest path, which a breadth-first walk finds testing
// each cell once. The block the liquid is in is left out of the walk; the
// original could cross it, but only on a walk of four steps ending on another
// of its neighbours with a drop below -- a direction whose own cost is then 0,
// so which costs equal the least one (all that is returned) is unchanged.
bool *BlockFlowing::getOptimalFlowDirections(World *world, int_t i, int_t j, int_t k)
{
    enum { kDepth = PLATFORM_FLUID_FLOW_SEARCH_DEPTH, kReach = kDepth + 1, kSide = 2 * kReach + 1 };
    static_assert(kDepth <= 4, "the walk through the liquid's own block is only harmless up to four steps");
    static const signed char kDx[4] = {-1, 1, 0, 0};
    static const signed char kDz[4] = {0, 0, -1, 1};
    // Per cell of the square around the block, two bits a test (0 not made,
    // 1 no, 2 yes): bits 0-1 "rejects the flow", bits 2-3 "has no floor".
    // All of it is a few hundred bytes of stack -- this runs at the bottom of
    // a spring's recursion, on the DTCM stack.
    std::uint8_t state[kSide * kSide];
    std::memset(state, 0, sizeof(state));
    const auto cell = [](int_t dx, int_t dz) { return (dz + kReach) * kSide + dx + kReach; };
    const auto rejects = [&](int_t dx, int_t dz) -> bool
    {
        std::uint8_t &bits = state[cell(dx, dz)];
        if ((bits & 3u) == 0u)
            bits |= neighborRejectsFlow(world, i + dx, j, k + dz) ? 2u : 1u;
        return (bits & 2u) != 0u;
    };
    const auto drops = [&](int_t dx, int_t dz) -> bool
    {
        std::uint8_t &bits = state[cell(dx, dz)];
        if ((bits & 12u) == 0u)
            bits |= !blockBlocksFlow(world, i + dx, j - 1, k + dz) ? 8u : 4u;
        return (bits & 8u) != 0u;
    };
    for (int_t l = 0; l < 4; l++)
    {
        flowCost[l] = 1000;
        const int_t startX = kDx[l], startZ = kDz[l];
        if (rejects(startX, startZ))
            continue;
        if (drops(startX, startZ))
        {
            flowCost[l] = 0;
            continue;
        }
        // Cells already reached on this direction's walk, a bit each.
        std::uint32_t seen[(kSide * kSide + 31) / 32] = {};
        const auto mark = [&seen](int_t index) -> bool
        {
            const std::uint32_t bit = 1u << (index & 31);
            if (seen[index >> 5] & bit)
                return false;
            seen[index >> 5] |= bit;
            return true;
        };
        mark(cell(0, 0));
        mark(cell(startX, startZ));
        // Waiting: cells fewer than kDepth steps out, that is within
        // kDepth - 1 of the start -- 2n(n+1)+1 cells for n = kDepth - 1.
        enum { kQueue = 2 * (kDepth - 1) * kDepth + 1 };
        signed char queueX[kQueue], queueZ[kQueue], queueSteps[kQueue];
        int_t head = 0, tail = 0;
        queueX[tail] = static_cast<signed char>(startX);
        queueZ[tail] = static_cast<signed char>(startZ);
        queueSteps[tail++] = 0;
        int_t cost = 1000;
        while (head < tail && cost == 1000)
        {
            const int_t x = queueX[head], z = queueZ[head], steps = queueSteps[head];
            ++head;
            for (int_t side = 0; side < 4; ++side)
            {
                const int_t nx = x + kDx[side], nz = z + kDz[side];
                if (!mark(cell(nx, nz)))
                    continue;
                if (rejects(nx, nz))
                    continue;
                if (drops(nx, nz))
                {
                    cost = steps + 1;
                    break;
                }
                if (steps + 1 < kDepth && tail < kQueue)
                {
                    queueX[tail] = static_cast<signed char>(nx);
                    queueZ[tail] = static_cast<signed char>(nz);
                    queueSteps[tail++] = static_cast<signed char>(steps + 1);
                }
            }
        }
        flowCost[l] = cost;
    }
    int_t least = flowCost[0];
    for (int_t l = 1; l < 4; l++)
        if (flowCost[l] < least) least = flowCost[l];
    for (int_t l = 0; l < 4; l++)
        isOptimalFlowDirection[l] = (flowCost[l] == least);
    return isOptimalFlowDirection;
}
#else
bool *BlockFlowing::getOptimalFlowDirections(World *world, int_t i, int_t j, int_t k)
{
    for (int_t l = 0; l < 4; l++)
    {
        flowCost[l] = 1000;
        int_t j1 = i, i2 = j, j2 = k;
        if (l == 0) j1--;
        if (l == 1) j1++;
        if (l == 2) j2--;
        if (l == 3) j2++;
        if (neighborRejectsFlow(world, j1, i2, j2)) continue;
        if (!blockBlocksFlow(world, j1, i2 - 1, j2))
            flowCost[l] = 0;
        else
            flowCost[l] = calculateFlowCost(world, j1, i2, j2, 1, l);
    }
    int_t i1 = flowCost[0];
    for (int_t k1 = 1; k1 < 4; k1++)
        if (flowCost[k1] < i1) i1 = flowCost[k1];
    for (int_t l1 = 0; l1 < 4; l1++)
        isOptimalFlowDirection[l1] = (flowCost[l1] == i1);
    return isOptimalFlowDirection;
}
#endif

bool BlockFlowing::blockBlocksFlow(World *world, int_t i, int_t j, int_t k)
{
    return blockIdBlocksFlow(world->getBlockId(i, j, k));
}

bool BlockFlowing::blockIdBlocksFlow(int_t l) const
{
#if PLATFORM_DSI
    // The answer depends on the id alone (the blocks' materials are fixed once
    // the game has started): one table read instead of five id compares
    // through pointers and two virtual calls, in the innermost test of every
    // flow search.
    static std::uint8_t s_blocks[256];
    static bool s_ready = false;
    if (s_ready && static_cast<unsigned>(l) < 256u)
        return s_blocks[l] != 0;
    if (!s_ready && Block::doorWood != nullptr && Block::reed != nullptr && Block::ladder != nullptr)
    {
        for (int_t id = 0; id < 256; ++id)
        {
            bool blocks = false;
            if (id == Block::doorWood->blockID || id == Block::doorSteel->blockID ||
                id == Block::signPost->blockID || id == Block::ladder->blockID || id == Block::reed->blockID)
                blocks = true;
            else if (id != 0 && id < Block::BLOCK_REGISTRY_SIZE && Block::blocksList[id] != nullptr)
            {
                Material *material = Block::blocksList[id]->blockMaterial;
                blocks = material == Material::portal || material->blocksMovement();
            }
            s_blocks[id] = blocks ? 1 : 0;
        }
        s_ready = true;
        if (static_cast<unsigned>(l) < 256u)
            return s_blocks[l] != 0;
    }
#endif
    if (l == Block::doorWood->blockID || l == Block::doorSteel->blockID ||
        l == Block::signPost->blockID || l == Block::ladder->blockID || l == Block::reed->blockID)
        return true;
    if (l == 0) return false;
    Material *material = Block::blocksList[l]->blockMaterial;
    return material == Material::portal || material->blocksMovement();
}

bool BlockFlowing::neighborRejectsFlow(World *world, int_t i, int_t j, int_t k)
{
    const int_t l = world->getBlockId(i, j, k);
    if (blockIdBlocksFlow(l))
        return true;
    // Air reads as Material::air through getBlockMaterial, never this liquid.
    return l != 0 && Block::blocksList[l]->blockMaterial == blockMaterial &&
           world->getBlockMetadata(i, j, k) == 0;
}

int_t BlockFlowing::getSmallestFlowDecay(World *world, int_t i, int_t j, int_t k, int_t l)
{
    int_t i1 = getFlowDecay(world, i, j, k);
    if (i1 < 0) return l;
    if (i1 == 0) numAdjacentSources++;
    if (i1 >= 8) i1 = 0;
    return (l >= 0 && i1 >= l) ? l : i1;
}

bool BlockFlowing::liquidCanDisplaceBlock(World *world, int_t i, int_t j, int_t k)
{
    Material *material = world->getBlockMaterial(i, j, k);
    if (material == blockMaterial) return false;
    if (material == Material::lava) return false;
    return !blockBlocksFlow(world, i, j, k);
}

void BlockFlowing::onBlockAdded(World *world, int_t i, int_t j, int_t k)
{
    BlockFluid::onBlockAdded(world, i, j, k);
    if (world->getBlockId(i, j, k) == blockID)
        world->scheduleBlockUpdate(i, j, k, blockID, tickRate());
}
