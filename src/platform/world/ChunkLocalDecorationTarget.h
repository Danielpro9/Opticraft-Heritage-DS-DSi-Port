#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "java/Type.h"
#include "net/minecraft/src/StructureBoundingBox.h"

// Block access for decorating a chunk that does not exist yet.
//
// With PLATFORM_CHUNK_LOCAL_DECORATION the vegetation and ore passes of
// BiomeDecorator run inside chunk generation, against the generator's flat
// block buffer, instead of in the deferred 2x2 populate against live chunks.
// While a target is bound, World routes its block reads and writes here:
// reads outside the chunk answer air, writes outside it are dropped, so a
// tree on the border is clipped the way early Pocket Edition clipped them,
// and nothing ever touches the chunk provider. Nothing is lit or meshed per
// block; the chunk gets its skylight once, after decoration, like any other
// generated chunk.
//
// Buffer layout is the generator's: index = (x << 11 | z << 7 | y), one byte
// per block for ids and one for metadata. The buffer is 128 blocks tall (the
// Beta column layout ChunkProviderGenerate still emits), NOT WorldHeight::HEIGHT:
// with y >= 128 the OR would fold y's bit 7 onto z's bit 0 and every write
// would land in an odd column. Everything above BUFFER_HEIGHT is air here.
class ChunkLocalDecorationTarget
{
public:
    static constexpr int_t BUFFER_HEIGHT = 128;
    static constexpr std::size_t BLOCK_COUNT = 16 * 16 * BUFFER_HEIGHT;

    bool isActive() const { return blocks != nullptr; }
    void bind(int_t chunkX, int_t chunkZ, byte_t *blockIds, byte_t *blockMetadata,
              const std::vector<StructureBoundingBox> *structureBounds = nullptr);
    void reset();
    // A decoration pass sliced over several ticks keeps its binding, but the
    // buffer must only answer while a slice runs: left active in between, every
    // world read of that tick (an arrow checking the block it is stuck in, a
    // mob's sky check, the player's water test, falling sand) got this chunk's
    // scratch buffer instead of the world -- air everywhere outside it.
    void suspend()
    {
        if (blocks != nullptr)
        {
            suspendedBlocks = blocks;
            blocks = nullptr;
        }
    }
    void resume()
    {
        if (suspendedBlocks != nullptr)
        {
            blocks = suspendedBlocks;
            suspendedBlocks = nullptr;
        }
    }
    void setStructureAvoidanceEnabled(bool enabled) { structureAvoidanceEnabled = enabled; }

    bool contains(int_t x, int_t z) const;

    int_t getBlockId(int_t x, int_t y, int_t z) const;
    int_t getBlockMetadata(int_t x, int_t y, int_t z) const;
    // False when the position lies outside the chunk (write dropped).
    bool setBlock(int_t x, int_t y, int_t z, int_t blockId, int_t metadata);

    // Direct access for generators hot enough that the per-block calls above
    // dominate their cost (WorldGenMinable's ore veins: ~70 of a chunk's ~80 ms
    // of decoration on DSi, log e7e9c666). The buffer, its layout index() and
    // its world origin; valid only while bound. A caller writing through it
    // must first ask reservationMayIntersect() for the box it will touch and
    // take the per-block path when that is true.
    struct RawWindow
    {
        byte_t *blocks = nullptr;
        byte_t *metadata = nullptr;
        int_t baseX = 0;
        int_t baseZ = 0;
    };
    bool rawWindow(RawWindow &out) const
    {
        if (blocks == nullptr)
            return false;
        out.blocks = blocks;
        out.metadata = metadata;
        out.baseX = baseX;
        out.baseZ = baseZ;
        return true;
    }
    // True when structure avoidance is on and a reserved box overlaps the
    // inclusive world-space box given.
    bool reservationMayIntersect(int_t minX, int_t minY, int_t minZ, int_t maxX, int_t maxY, int_t maxZ) const;

    // Chunk::getHeightValue equivalent: one above the highest block with a
    // non-zero light opacity, 0 for an empty column. Outside the chunk: 0.
    int_t getHeightValue(int_t x, int_t z) const;
    // World::getTopSolidOrLiquidBlock equivalent: one above the highest block
    // whose material is solid and not leaves. Outside the chunk: -1.
    int_t getTopSolidOrLiquidBlock(int_t x, int_t z) const;
    // Upper bound for the highest stone in the buffer: the highest y holding
    // any non-air block, -1 for an empty buffer. Worked out on the first call
    // after bind() and kept up to date by setBlock() (raised by any block
    // placed above it; never lowered, so it stays an upper bound). Ore veins
    // only ever replace stone, so one lying entirely above this changes
    // nothing.
    int_t highestNonAirY() const;
    // Whether a read can answer "stone" for air (a reserved structure cell,
    // see setStructureAvoidanceEnabled()): highestNonAirY() is then not the
    // highest block a read can see.
    bool readsReservedCells() const
    {
        return structureAvoidanceEnabled && structureBounds != nullptr && !structureBounds->empty();
    }

    // The columns (bit localX << 4 | localZ) of `buffer` that may hold
    // non-zero metadata: bind() clears the metadata buffer it is given, and
    // only setBlock() writes non-zero values into it (the ore veins' raw
    // writes store 0). nullptr when `buffer` is not the one last bound; the
    // caller must then treat every column as possibly non-zero. Kept across
    // reset(), so the chunk import after decoration can use it.
    const std::uint32_t *metadataColumns(const byte_t *buffer) const
    {
        return buffer != nullptr && buffer == metadataTracked ? metadataColumnBits : nullptr;
    }

private:
    std::size_t index(int_t localX, int_t y, int_t localZ) const
    {
        return static_cast<std::size_t>(localX << 11 | localZ << 7 | y);
    }

    int_t baseX = 0;
    int_t baseZ = 0;
    byte_t *blocks = nullptr;
    byte_t *suspendedBlocks = nullptr;
    bool isStructureReserved(int_t x, int_t y, int_t z) const;

    mutable int_t cachedHighestY = -2;
    byte_t *metadata = nullptr;
    const std::vector<StructureBoundingBox> *structureBounds = nullptr;
    bool structureAvoidanceEnabled = false;
    std::uint32_t metadataColumnBits[8] = {};
    const byte_t *metadataTracked = nullptr;
};
