#pragma once

#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "ChunkCoordIntPair.h"
#include "IChunkLoader.h"
#include "IThreadedFileIO.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include <cstdio>
#include <zlib.h>
#include "DsiSlicedChunkSaver.h"
#endif

class AnvilChunkLoaderPending;
class NBTTagCompound;

// net.minecraft.src.AnvilChunkLoader
class AnvilChunkLoader : public IChunkLoader, public IThreadedFileIO
#if PLATFORM_DSI
    , public IDsiSlicedChunkSaver
#endif
{
public:
    explicit AnvilChunkLoader(const std::string &worldDir, bool readOnly = false);
    ~AnvilChunkLoader() override;

    Chunk *loadChunk(World *world, int_t x, int_t z,
                     ChunkLoadStatus *status = nullptr) override;
    // Whether loadChunk() would find data for this chunk: queued for writing
    // or already in its region file. Lets the streaming provider hand only
    // genuinely new terrain to the generation worker, which has no loader of
    // its own and would otherwise generate over a saved chunk.
    bool isChunkSaved(int_t x, int_t z);
    void saveChunk(World *world, Chunk *chunk) override;
    void saveExtraChunkData(World *world, Chunk *chunk) override;
    void addRandomArmor() override;
    void chunkTick() override;
    void saveExtraData() override;
    bool writeNextIO() override;

#if PLATFORM_DSI
    // IDsiSlicedChunkSaver: the same spread-out save McRegionChunkLoader has
    // (see DsiSlicedChunkSaver.h for why Anvil needs it on this platform).
    // beginSlicedSave() builds and serialises the NBT; continueSlicedSave()
    // waits on the ARM7 compressor or, if it declined, deflates on the ARM9
    // for up to budgetUs per call, and writes the result to the .mca region
    // once done. saveChunk() above stays the synchronous path every other
    // caller (full world saves, the "Saving world" screen) keeps using.
    bool beginSlicedSave(World *world, Chunk *chunk) override;
    bool continueSlicedSave(long_t budgetUs) override;
    bool hasSlicedSaveTask() const override;
    Chunk *slicedSaveChunk() const override;
    void cancelSlicedSave() override;
    void finishSlicedSaveNow() override;
    Chunk *takeSlicedSaveChunk() override;
#endif

private:
    Chunk *loadChunkFromCompound(World *world, int_t expectedX, int_t expectedZ,
                                 NBTTagCompound *root, ChunkLoadStatus *status);
    Chunk *readChunkFromLevel(World *world, NBTTagCompound *level);
    void writeChunkToLevel(Chunk *chunk, World *world, NBTTagCompound *level);
    void queueChunkToSave(const ChunkCoordIntPair &position, std::vector<byte_t> serialized);
    void writePendingChunk(AnvilChunkLoaderPending *pending);
    bool copyPendingChunkData(const ChunkCoordIntPair &position, std::vector<byte_t> &out);

    std::string worldDir;
    bool storageDisabled;
    bool readOnly;
    std::vector<byte_t> readScratch;
    std::vector<byte_t> writeScratch;

#if PLATFORM_DSI
    struct SlicedSaveTask
    {
        bool active = false;
        bool finished = false;
        bool streamInitialized = false;
        bool viaArm7 = false;
        World *world = nullptr;
        Chunk *chunk = nullptr;
        std::vector<byte_t> rawNbt;
        std::vector<byte_t> compressedOut;
        z_stream zs{};
        // Plain-DS build: the NBT goes to its own file uncompressed, a few KB
        // a slice (AnvilChunkLoader.cpp, ntrChunkPath()).
        std::FILE *ntrFile = nullptr;
        std::size_t ntrWritten = 0;
        // Compressed save (see continueSlicedSave): bytes waiting in compressedOut,
        // raw bytes fed so far (stored as the file's trailer) and the finishing flag.
        std::size_t ntrOutLen = 0;
        std::size_t ntrRaw = 0;
        bool ntrFinishing = false;
        // Next piece of the chunk's NBT to serialize and write (writeChunkNbtDirect's `part`).
        int ntrPart = 0;
    };
    SlicedSaveTask slicedSave;

#if defined(DSI_NTR_BUILD)
    bool ntrSaveChunkStreamed(World *world, Chunk *chunk);
#endif
    void endSlicedDeflateStream();
    bool startSlicedArm9Deflate();
    bool pumpSlicedDeflate(long_t budgetUs);
#endif

    std::vector<AnvilChunkLoaderPending *> pendingSaves;
    std::unordered_set<ChunkCoordIntPair, ChunkCoordIntPairValueHash, ChunkCoordIntPairValueEqual> pendingCoordinates;
    std::mutex pendingMutex;
};
