#include <cstring>
#include <cstdint>
#include "platform/world/ChunkLocalDecorationTarget.h"

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Material.h"
#include "platform/world/StructureReservation.h"

void ChunkLocalDecorationTarget::bind(int_t chunkX, int_t chunkZ, byte_t *blockIds, byte_t *blockMetadata,
                                      const std::vector<StructureBoundingBox> *reservedStructureBounds)
{
    baseX = chunkX << 4;
    baseZ = chunkZ << 4;
    blocks = blockIds;
    suspendedBlocks = nullptr;
    metadata = blockMetadata;
    structureBounds = reservedStructureBounds;
    structureAvoidanceEnabled = false;
    cachedHighestY = -2;
    // Decoration starts from all-zero metadata. The buffer bound last time
    // (the generator reuses one) only needs the columns that were written
    // non-zero cleared again, not all 32 KB: almost every column stays 0.
    if (blockMetadata != nullptr)
    {
        if (blockMetadata == metadataTracked)
        {
            for (int_t word = 0; word < 8; ++word)
            {
                std::uint32_t bits = metadataColumnBits[word];
                while (bits != 0u)
                {
                    const int_t column = (word << 5) | __builtin_ctz(bits);
                    bits &= bits - 1u;
                    std::memset(blockMetadata + (static_cast<std::size_t>(column) << 7), 0, BUFFER_HEIGHT);
                }
            }
        }
        else
        {
            std::memset(blockMetadata, 0, BLOCK_COUNT);
        }
        std::memset(metadataColumnBits, 0, sizeof(metadataColumnBits));
    }
    metadataTracked = blockMetadata;
}

void ChunkLocalDecorationTarget::reset()
{
    blocks = nullptr;
    suspendedBlocks = nullptr;
    metadata = nullptr;
    structureBounds = nullptr;
    structureAvoidanceEnabled = false;
    cachedHighestY = -2;
}

int_t ChunkLocalDecorationTarget::highestNonAirY() const
{
    if (blocks == nullptr)
        return -1;
    if (cachedHighestY != -2)
        return cachedHighestY;
    // Each column is 128 consecutive bytes (y lowest). Top-down per column a
    // word at a time, and only down to the best y found so far. Columns are
    // 128-byte aligned, so the words are aligned whenever the buffer is.
    int_t best = -1;
    const bool aligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;
    for (int_t column = 0; column < 256; ++column)
    {
        const std::uint8_t *col = reinterpret_cast<const std::uint8_t *>(blocks) + (static_cast<std::size_t>(column) << 7);
        for (int_t y = BUFFER_HEIGHT - 4; y + 3 > best; y -= 4)
        {
            std::uint32_t w;
            if (aligned)
                w = *reinterpret_cast<const std::uint32_t *>(col + y);
            else
                std::memcpy(&w, col + y, sizeof(w));
            if (w == 0u)
                continue;
            int_t top = y + 3;
            while (col[top] == 0)
                --top;
            if (top > best)
                best = top;
            break;
        }
    }
    cachedHighestY = best;
    return best;
}

bool ChunkLocalDecorationTarget::contains(int_t x, int_t z) const
{
    return blocks != nullptr &&
           x >= baseX && x < baseX + 16 &&
           z >= baseZ && z < baseZ + 16;
}

bool ChunkLocalDecorationTarget::isStructureReserved(int_t x, int_t y, int_t z) const
{
    return structureAvoidanceEnabled && structureBounds != nullptr &&
           StructureReservation::contains(*structureBounds, x, y, z);
}

bool ChunkLocalDecorationTarget::reservationMayIntersect(int_t minX, int_t minY, int_t minZ,
                                                         int_t maxX, int_t maxY, int_t maxZ) const
{
    if (!structureAvoidanceEnabled || structureBounds == nullptr)
        return false;
    for (const StructureBoundingBox &box : *structureBounds)
    {
        if (box.maxX >= minX && box.minX <= maxX && box.maxY >= minY && box.minY <= maxY &&
            box.maxZ >= minZ && box.minZ <= maxZ)
            return true;
    }
    return false;
}

int_t ChunkLocalDecorationTarget::getBlockId(int_t x, int_t y, int_t z) const
{
    // One unsigned compare per axis replaces the four signed ones of
    // contains() plus the y test; the structure-reservation walk only runs
    // when avoidance is on (same results as before).
    const std::uint32_t lx = static_cast<std::uint32_t>(x - baseX);
    const std::uint32_t lz = static_cast<std::uint32_t>(z - baseZ);
    if (blocks == nullptr || static_cast<std::uint32_t>(y) >= static_cast<std::uint32_t>(BUFFER_HEIGHT) ||
        (lx | lz) >= 16u)
        return 0;
    if (structureAvoidanceEnabled && isStructureReserved(x, y, z))
        return Block::stone->blockID;
    return blocks[index(static_cast<int_t>(lx), y, static_cast<int_t>(lz))] & 0xff;
}

int_t ChunkLocalDecorationTarget::getBlockMetadata(int_t x, int_t y, int_t z) const
{
    if (y < 0 || y >= BUFFER_HEIGHT || !contains(x, z))
        return 0;
    return metadata[index(x - baseX, y, z - baseZ)] & 0xf;
}

bool ChunkLocalDecorationTarget::setBlock(int_t x, int_t y, int_t z, int_t blockId, int_t blockMetadata)
{
    const std::uint32_t lx = static_cast<std::uint32_t>(x - baseX);
    const std::uint32_t lz = static_cast<std::uint32_t>(z - baseZ);
    if (blocks == nullptr || static_cast<std::uint32_t>(y) >= static_cast<std::uint32_t>(BUFFER_HEIGHT) ||
        (lx | lz) >= 16u)
        return false;
    if (static_cast<std::uint32_t>(blockId) >= static_cast<std::uint32_t>(Block::BLOCK_REGISTRY_SIZE) ||
        (structureAvoidanceEnabled && isStructureReserved(x, y, z)))
        return false;
    const std::size_t at = index(static_cast<int_t>(lx), y, static_cast<int_t>(lz));
    blocks[at] = static_cast<byte_t>(blockId);
    metadata[at] = static_cast<byte_t>(blockMetadata & 0xf);
    // highestNonAirY() stays the highest block of the buffer (trees grow
    // above the terrain it was worked out from).
    if (blockId != 0 && cachedHighestY != -2 && y > cachedHighestY)
        cachedHighestY = y;
    if ((blockMetadata & 0xf) != 0)
    {
        const std::uint32_t column = lx << 4 | lz;
        metadataColumnBits[column >> 5] |= 1u << (column & 31u);
    }
    return true;
}

int_t ChunkLocalDecorationTarget::getHeightValue(int_t x, int_t z) const
{
    if (!contains(x, z))
        return 0;
    const byte_t *column = blocks + index(x - baseX, 0, z - baseZ);
    for (int_t y = BUFFER_HEIGHT - 1; y >= 0; --y)
    {
        const int_t blockId = column[y] & 0xff;
        if (blockId != 0 && Block::lightOpacity[blockId] != 0)
            return y + 1;
    }
    return 0;
}

int_t ChunkLocalDecorationTarget::getTopSolidOrLiquidBlock(int_t x, int_t z) const
{
    if (!contains(x, z))
        return -1;
    const byte_t *column = blocks + index(x - baseX, 0, z - baseZ);
    for (int_t y = BUFFER_HEIGHT - 1; y > 0; --y)
    {
        const int_t blockId = column[y] & 0xff;
        if (blockId <= 0)
            continue;
        Block *block = Block::blocksList[blockId];
        if (block != nullptr && block->blockMaterial->getIsSolid() && block->blockMaterial != Material::leaves)
            return y + 1;
    }
    return -1;
}
