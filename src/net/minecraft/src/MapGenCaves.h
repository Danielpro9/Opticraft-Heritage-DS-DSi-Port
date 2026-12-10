#pragma once

#include <cstdint>
#include <vector>

#include "MapGenBase.h"
#include "platform/PlatformTuning.h"

#if PLATFORM_FLOAT_CAVE_GENERATION
using MapGenCaveReal = float;
#else
using MapGenCaveReal = double;
#endif

// net.minecraft.src.MapGenCaves
class MapGenCaves : public MapGenBase
{
public:
    MapGenCaves();

    // Time-sliced sweep: the random draws that decide where caves start and
    // how they go are taken a few source columns at a time and turned into a
    // list of tunnel jobs; the jobs, which are where the milliseconds go (a
    // single call used to run 25-146ms on a DSi), are then carved one at a
    // time until about budgetUs has passed. The draws and the carving order
    // are exactly the ones generateRange() makes -- a tunnel only reads its
    // own Random(seed) and writes blocks[], never the shared rand -- so the
    // result is bit-identical. A call with cursor == 0 starts over.
    bool generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                            int_t &cursor, int_t sourceBudget, long long budgetUs) override;

protected:
    void generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
                       int_t targetChunkX, int_t targetChunkZ, byte_t blocks[]) override;

private:
    struct CaveJob
    {
        long_t seed;
        MapGenCaveReal x, y, z;
        float width, yaw, pitch;
        int_t startStep, endStep;
        MapGenCaveReal verticalScale;
    };
    // While true, generateChunk() queues its tunnels in pendingJobs instead of
    // carving them (see generateRangeTimed()).
    bool planOnly = false;
    std::vector<CaveJob> pendingJobs;
    std::size_t nextJob = 0;

    bool carveCaveNode(int_t chunkX, int_t chunkZ, byte_t blocks[], MapGenCaveReal x, MapGenCaveReal y,
                       MapGenCaveReal z, MapGenCaveReal horizontalRadius, MapGenCaveReal verticalRadius);

#if PLATFORM_DSI
    // Recorded tunnels. A tunnel's path (positions, radii, branches) depends
    // only on its own Random(seed) and starting values, never on the chunk it
    // is carved into: generateCaveNode() reads the target only to stop early
    // (the "cannot reach this chunk any more" test), to skip nodes outside it
    // and to carve. Every target chunk used to walk the whole path of every
    // tunnel of all (2 * sourceRange + 1)^2 source columns around it again --
    // the soft-float sin/cos/velocity steps and three Random draws per node,
    // the bulk of the ~23 ms "Caves" costs per chunk in log 4eaaaf12 -- although
    // neighbouring targets share almost all of their source columns. Each
    // source column's tunnels are now walked once, kept as node records, and
    // replayed per target with exactly the same per-node tests, in the same
    // order, on the same values: the carved blocks are identical.
    // 24 bytes (was 36): the vertical radius is the horizontal one times the
    // segment's verticalScale, the same float product the walk computes, and
    // the integer bounds fit 16 bits (x/z relative to the source column).
    struct CaveNodeRecord
    {
        // Float worlds (kSimplifiedLegacy): absolute x/y/z and the radius.
        // Fixed-point worlds (fixedNodes): Q16 integers instead -- x/z
        // relative to the source column's block origin, y absolute.
        union { MapGenCaveReal x; std::int32_t xq; };
        union { MapGenCaveReal y; std::int32_t yq; };
        union { MapGenCaveReal z; std::int32_t zq; };
        union { MapGenCaveReal horizontalRadius; std::int32_t radiusQ; };
        std::int16_t remaining; // endStep - step, for the reach test (< 128)
        // floor(x), floor(z) minus the source column's block origin, and
        // floor(2 * horizontalRadius): integer bounds that settle the reach
        // and box tests without float work unless a node is within a block
        // of either threshold (see replayCaveSegment()).
        std::int16_t relBlockX, relBlockZ, twiceRadius;
    };
    // One generateCaveNode() call: its non-skipped nodes, then (if it reached
    // its branch step) its two children, stored right after it in pre-order.
    struct CaveSegmentRecord
    {
        float width;
        MapGenCaveReal verticalScale;
        std::int32_t widthQ16;          // fixedNodes only
        std::int32_t verticalScaleQ16;  // fixedNodes only
        bool largeNode;
        bool hasChildren;
        std::uint32_t firstNode;
        std::uint32_t nodeCount;
        std::uint32_t subtreeEnd; // one past the last segment of this subtree
        // Where any node of the subtree could carve: x/z +- 2 * radius, plus
        // a margin, so a target outside it skips the whole subtree.
        int_t minX, maxX, minZ, maxZ;
        // The same for this segment's own nodes only (fixedNodes: a target
        // outside it skips the node loop and goes on to the children).
        int_t ownMinX, ownMaxX, ownMinZ, ownMaxZ;
        // fixedNodes: the walk's inputs. Its nodes are not stored but walked
        // again from these when a target reaches the segment (the walk is
        // integer and reads only its own Random, so it repeats exactly).
        long_t seed;
        std::int32_t startX, startY, startZ, startYaw, startPitch;
        std::int16_t startStep, endStep;
    };
    struct CaveSourceRecord
    {
        int_t sourceX = 0;
        int_t sourceZ = 0;
        bool valid = false;
        unsigned lastUse = 0;
        unsigned sweep = 0;
        std::vector<CaveSegmentRecord> segments;
        std::vector<CaveNodeRecord> nodes;
        std::vector<std::uint32_t> roots;
        // Recording is resumable: a column with dozens of tunnels used to be
        // walked in one go (single "Caves" steps of 40-48 ms). The column's
        // root tunnels are planned first, then recorded one at a time within
        // the step budget; replay starts once the record is complete.
        bool complete = false;
        std::vector<CaveJob> plannedRoots;
        std::uint32_t nextRoot = 0;
    };
    struct CaveReplayJob
    {
        std::uint16_t source;
        std::uint32_t root;
    };
    static constexpr int kCaveSourceRecords = 96;
    // Nodes kept over all records at most (24 bytes each): past it, the least
    // recently used records not needed by the batch being replayed are freed.
    // A fixed-point segment (~100 bytes, no nodes) counts as kSegmentWeight.
    // A Java sweep needs ~25000 nodes: at this cap node records were freed
    // and walked again for nearly every chunk (half of all Java generation
    // instructions, ARM-emulated profile).
    static constexpr std::size_t kCaveMaxCachedNodes = 16384;
    static constexpr std::size_t kSegmentWeight = 8;
    std::size_t cachedNodes = 0;
    std::size_t recordWeight(const CaveSourceRecord &record) const
    {
        return fixedNodes ? record.segments.size() * kSegmentWeight : record.nodes.size();
    }
    void freeRecord(CaveSourceRecord &record);
    static constexpr int kRecordIndexSize = 256;
    std::int8_t recordIndex[kRecordIndexSize] = {};
    bool recordIndexValid = false;
    static std::uint32_t recordHash(int_t x, int_t z)
    {
        return (static_cast<std::uint32_t>(x) * 0x9E3779B1u ^ static_cast<std::uint32_t>(z) * 0x85EBCA77u) >> 24;
    }
    int findRecordSlot(int_t sourceX, int_t sourceZ) const;
    void rebuildRecordIndex();
    void trimRecords(const CaveSourceRecord *keep);
    // One past the cache: the scratch record a column without tunnels is
    // planned into (never cached, never indexed).
    CaveSourceRecord sourceRecords[kCaveSourceRecords + 1];
    // Columns planned and found to have no tunnel (14 in 15), direct-mapped by
    // position: each target chunk asks the 17x17 columns around it, so every
    // empty column was planned again (a Random seeded and drawn) for each of
    // the up to 289 targets in its reach. Cleared when the world seed changes.
    struct EmptyColumn { std::int32_t x, z; };
#if defined(DSI_NTR_BUILD)
    static constexpr int kEmptyColumns = 256;
#else
    static constexpr int kEmptyColumns = 1024;
#endif
    std::vector<EmptyColumn> emptyColumns;
    long_t emptyColumnsSeed = 0;
    unsigned recordClock = 0;
    unsigned sweepId = 0;
    bool recordsSeedValid = false;
    long_t recordsSeed = 0;
    std::vector<CaveReplayJob> replayJobs;

    int sourceRecordFor(World *world, int_t sourceX, int_t sourceZ, long_t worldSeed);
    // Records the column's tunnels until done or overBudget(); true when the
    // record is complete (it always records at least one tunnel per call).
    template <class OverBudget>
    bool continueSourceRecord(CaveSourceRecord &record, const OverBudget &overBudget);
    // recordCaveNode() for Java 1.2.5 worlds: the same walk (every Random draw
    // in the same order: lengths, branches, skipped nodes and widths are the
    // same) with position, angles and velocities in Q16 integers instead of
    // soft-float, ~18 float operations and two sinCos a step.
    std::uint32_t recordCaveNodeFixed(CaveSourceRecord &record, long_t seed,
                                      std::int32_t x, std::int32_t y, std::int32_t z,
                                      float width, std::int32_t yaw, std::int32_t pitch,
                                      int_t startStep, int_t endStep, MapGenCaveReal verticalScale);
    // The walk itself: emit(node) for each non-skipped node; on reaching the
    // branch step it fills branch and returns true (children are not walked).
    struct CaveFixedBranch
    {
        long_t leftSeed, rightSeed;
        float leftWidth, rightWidth;
        std::int32_t x, y, z, yaw, pitch;
        int_t step, endStep;
    };
    template <class Emit>
    bool walkCaveSegmentFixed(long_t seed, std::int32_t x, std::int32_t y, std::int32_t z, float width,
                              std::int32_t yaw, std::int32_t pitch, int_t startStep, int_t endStep,
                              bool &isLargeNode, CaveFixedBranch &branch, const Emit &emit);
    std::vector<CaveNodeRecord> walkScratch;
    // Nodes of recently walked fixed-point segments: one segment is replayed
    // for every target chunk it can reach and again on every resume of a
    // paused replay, and each replay walked it again (six 24-bit draws and a
    // sine a step) -- ~20% of a cave-heavy Java chunk's generation in an
    // emulated DSi profile. Keyed by every input of the walk, so a hit is the
    // walk's own output.
    struct CaveWalkCacheEntry
    {
        bool valid = false;
        unsigned lastUse = 0;
        long_t seed = 0;
        std::int32_t startX = 0, startY = 0, startZ = 0, startYaw = 0, startPitch = 0;
        std::int32_t widthBits = 0;
        std::int16_t startStep = 0, endStep = 0;
        std::vector<CaveNodeRecord> nodes;
    };
    std::vector<CaveWalkCacheEntry> walkCache;
    unsigned walkCacheClock = 0;
    const CaveNodeRecord *walkedNodes(const CaveSegmentRecord &segment);
    std::uint32_t recordCaveNode(CaveSourceRecord &record, long_t seed,
                                 MapGenCaveReal x, MapGenCaveReal y, MapGenCaveReal z,
                                 float width, float yaw, float pitch, int_t startStep,
                                 int_t endStep, MapGenCaveReal verticalScale);
    // Java and new simplified worlds: the walk, the replay tests and the carve
    // all in Q16 integers (no soft-float at all); legacy simplified worlds
    // keep the float path so their old and new chunks still meet.
    bool fixedNodes = false;
    // carveCaveNode() in Q16: x/z relative to the target chunk's block origin.
    bool carveCaveNodeQ16(int_t chunkX, int_t chunkZ, byte_t blocks[], std::int32_t x, std::int32_t y,
                          std::int32_t z, std::int32_t horizontalRadius, std::int32_t verticalScale);
    // How a segment's replay ended: all its nodes went through (its children,
    // stored right after it, come next), it stopped early or was skipped (its
    // subtree is skipped), or the budget ran out after a node.
    enum class CaveSegmentReplay
    {
        Finished,
        Stopped,
        Paused
    };
    // Replays the segment from its node firstNode on; when Paused, firstNode
    // is where to resume.
    template <class OverBudget>
    CaveSegmentReplay replayCaveSegment(const CaveSourceRecord &record, std::uint32_t segment,
                                        std::uint32_t &firstNode, int_t chunkX, int_t chunkZ,
                                        byte_t blocks[], const OverBudget &overBudget);
    // Where the job replayJobs[nextJob] stopped, when replayJobActive.
    bool replayJobActive = false;
    std::uint32_t replaySegment = 0;
    std::uint32_t replayNode = 0;
#endif

    void generateLargeCaveNode(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                               MapGenCaveReal x, MapGenCaveReal y, MapGenCaveReal z);
    void generateCaveNode(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                          MapGenCaveReal x, MapGenCaveReal y, MapGenCaveReal z,
                          float width, float yaw, float pitch, int_t startStep,
                          int_t endStep, MapGenCaveReal verticalScale);
};
