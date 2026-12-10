#pragma once

#include "java/Type.h"
#include "platform/PlatformConfig.h"

#if PLATFORM_DSI

class World;
class Chunk;

// The DSi-only spread-out chunk save ChunkProvider::drainPendingSaves()
// drives, as an interface instead of a concrete McRegionChunkLoader cast.
//
// Real-hardware logs 511a7be5/49e943e9: the remaining 0.1-0.7 s hitches while
// exploring were drainPendingSaves() ("chunk drain ... save=100030-687710us"),
// one per chunk leaving the 3x3, and not one "deferred chunk save took" line
// in either log -- because this platform's worlds are Anvil
// (AnvilSaveConverter, Minecraft.cpp), the sliced path existed only on
// McRegionChunkLoader, and the drain fell back to a whole saveChunkToFile():
// NBT build, zlib deflate on the ARM9 and the region-file write, all inside
// one tick, with no background I/O thread on DSi (PLATFORM_ASYNC_FILE_IO).
// Both loaders implement this now; see McRegionChunkLoader.h for what each
// call means (the semantics are identical).
class IDsiSlicedChunkSaver
{
public:
    virtual ~IDsiSlicedChunkSaver() = default;

    virtual bool beginSlicedSave(World *world, Chunk *chunk) = 0;
    virtual bool continueSlicedSave(long_t budgetUs) = 0;
    virtual bool hasSlicedSaveTask() const = 0;
    virtual Chunk *slicedSaveChunk() const = 0;
    virtual void cancelSlicedSave() = 0;
    virtual void finishSlicedSaveNow() = 0;
    virtual Chunk *takeSlicedSaveChunk() = 0;
};

#endif // PLATFORM_DSI
