#pragma once

#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <deque>
#include <utility>

#include <cstdint>

#include "platform/PlatformTuning.h"

#include "IChunkProvider.h"
#include "java/Type.h"
#include "java/String.h"

class World;
class Chunk;
class IChunkLoader;
class IProgressUpdate;
class McRegionChunkLoader;
class AnvilChunkLoader;
class ChunkGenerationScheduler;

// net.minecraft.src.ChunkProvider
class IncrementalGenerator;
class ChunkProvider : public IChunkProvider
{
public:
	ChunkProvider(World *world, IChunkLoader *ichunkloader, IChunkProvider *ichunkprovider);
	~ChunkProvider() override;

	void setCurrentChunkOver(int_t i, int_t j);
#if PLATFORM_DSI
	// Before setCurrentChunkOver(), with the player's block position.
	void dsiUpdateNetherWindow(int_t blockX, int_t blockZ);
	bool dsiWindowTrimmed() const { return (dsiWindowTrimLowX | dsiWindowTrimHighX | dsiWindowTrimLowZ | dsiWindowTrimHighZ) != 0; }
#endif
	void setChunkLoadRadius(int_t radius);
	void setChunkLoadRadiusFromRenderDistance(int_t renderDistance);
#if PLATFORM_ASYNC_CHUNK_GENERATION
	enum class ChunkRequestStatus
	{
		Accepted,
		AlreadyQueued,
		AlreadyLoaded,
		QueueFull,
		OutOfRange,
		// Data exists on disk; the worker only generates, so the caller loads
		// it on the game thread instead.
		SavedOnDisk,
		Inactive
	};

	ChunkRequestStatus requestChunkDetailed(int_t i, int_t j);
	bool requestChunk(int_t i, int_t j);
	void serviceAsyncChunkStreaming();
#endif
	bool canChunkExist(int_t i, int_t j) const;
#if defined(DSI_NTR_BUILD)
	// Plain DS, one-chunk mode (render distance "DS"): the window is the chunk
	// the player stands in, plus the chunk(s) across an edge the player is within
	// two blocks of -- otherwise the neighbour is never loaded, the edge acts as
	// a wall and the player can never leave the chunk. Called once a frame with
	// the player's block position.
	void dsiUpdateNtrEdgeWindow(int_t blockX, int_t blockZ);
	bool isNtrEdgeChunk(int_t i, int_t j) const
	{
		if (ntrEdgeX == 0 && ntrEdgeZ == 0)
			return false;
		const int_t dx = i - curChunkX;
		const int_t dz = j - curChunkZ;
		if (dx == ntrEdgeX && dz == 0 && ntrEdgeX != 0)
			return true;
		if (dz == ntrEdgeZ && dx == 0 && ntrEdgeZ != 0)
			return true;
		return dx == ntrEdgeX && dz == ntrEdgeZ && ntrEdgeX != 0 && ntrEdgeZ != 0;
	}
	int_t ntrEdgeX = 0, ntrEdgeZ = 0;
#endif
#if PLATFORM_DSI
	// Direction of travel (-1/0/1 per axis, at most one non-zero) for the
	// look-ahead row: the chunks one step past the load window straight
	// ahead may be generated before the window reaches them (see
	// canChunkExist() and EntityRenderer's prefetchNearbyChunks()). 0, 0
	// turns it off.
	void setDsiLookahead(int_t forwardX, int_t forwardZ)
	{
		dsiLookaheadX = forwardX;
		dsiLookaheadZ = forwardZ;
	}
	// The row of chunks one step past the load window in the direction of
	// travel, as wide as the window; inside the unload radius (2 against a
	// load radius of 1), so a chunk generated there early is still loaded when
	// the window reaches it. Inline: canChunkExist() asks this for every
	// coordinate outside the window, and that is a hot path.
	bool isDsiLookaheadChunk(int_t i, int_t j) const
	{
		if ((dsiLookaheadX | dsiLookaheadZ) == 0)
			return false;
		const int_t ahead = chunkLoadRadius + 1;
		if (ahead > chunkUnloadRadius)
			return false;
		const int_t dx = i - curChunkX;
		const int_t dz = j - curChunkZ;
		if (dsiLookaheadX != 0)
			return dx == dsiLookaheadX * ahead && dz >= -chunkLoadRadius && dz <= chunkLoadRadius;
		return dz == dsiLookaheadZ * ahead && dx >= -chunkLoadRadius && dx <= chunkLoadRadius;
	}
#endif
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	bool isChunkGenerationPending(int_t i, int_t j) const;
	// Per-frame slice of the incremental generator, on top of the per-tick one
	// in unload100OldestChunks(). Frames run 2-3x more often than ticks, so the
	// same per-slice budget streams a chunk in a fraction of the wall time.
	// Called by EntityRenderer::renderWorld. See PLATFORM_GENERATION_STEPS_PER_FRAME.
	void serviceFrameGeneration();
#if PLATFORM_DSI
	// The slack scheduler's generation pass (DsiVBlankSlack.cpp): runs
	// generation steps for as long as the next one is expected to fit in
	// budgetUs. pending = a task or queued chunk is waiting afterwards.
	// Returns true when at least one step ran.
	// softLimitUs: stop starting steps once this much has been used (the
	// share of the slack generation takes while meshes are waiting too).
	bool dsiServiceSlackGeneration(long_t budgetUs, long_t softLimitUs, bool &pending);
	// Decoration in the vblank slack: the nearest chunk that can be decorated
	// (its east/south neighbours loaded), within `nearChunks` of the player,
	// is decorated before more terrain is generated. True if it ran a step.
	bool dsiServiceSlackPopulate(long_t budgetUs, int_t nearChunks);
#endif
#if PLATFORM_DSI
	// Warmup-only twin of serviceFrameGeneration() that skips its real-time
	// gate. See the gate's own comment in ChunkProvider.cpp for why: that
	// gate assumes a smoothly-advancing millisecond clock to avoid stacking
	// two atomic generation steps into one rendered frame during ordinary
	// gameplay, but Minecraft.cpp's changeWorld() warmup loop is a tight
	// spin with no frame pacing of its own -- its only job is to grind
	// through as many steps as the deadline allows. Called from that loop.
	void serviceWarmupGeneration();
#endif
#endif

	bool    chunkExists(int_t i, int_t j) override;
	Chunk  *getChunkIfExists(int_t i, int_t j) override;
	Chunk  *prepareChunk(int_t i, int_t j) override;
	Chunk  *provideChunk(int_t i, int_t j) override;
	void    populate(IChunkProvider *ichunkprovider, int_t i, int_t j) override;
	bool    saveChunks(bool flag, IProgressUpdate *iprogressupdate) override;
	bool    unload100OldestChunks() override;
	bool    canSave() override;
	jstring makeString() override;
	std::vector<SpawnListEntry> *getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z) override;
	ChunkPosition *findClosestStructure(World *world, const jstring &name, int_t x, int_t y, int_t z) override;
	int_t   getLoadedChunkCount() const override { return (int_t)chunkMap.size(); }
#if PLATFORM_DSI
	// Container sizes for the memtrend log line (heap-growth diagnosis).
	void    formatMemDiag(char *out, std::size_t size) const;
#endif
	std::uint32_t getChunkTopologyVersion() const override { return chunkTopologyVersion; }
	bool isChunkPopulationPending(int_t i, int_t j) const override;
#if PLATFORM_DSI && PLATFORM_DEFERRED_POPULATE
	// Loading screen only: decorate chunk (i,j) to completion right now, if its
	// +x/+z neighbours exist. Returns true when it ends up populated.
	bool dsiPopulateNow(int_t i, int_t j);
#endif
	std::vector<Chunk *> getLoadedChunksSnapshot() const override { return chunkList; }
	void    removeEntityFromLoadedChunks(Entity *entity) override;

#if PLATFORM_DSI
	// Public (unlike drainPendingSaves()/reclaimPendingSave() below, which
	// stay implementation details): Minecraft::displayGuiScreen() calls this
	// directly whenever a pausing screen opens, since that is also the
	// moment World::tick() -- and so this queue's own per-tick drain --
	// stops running until gameplay resumes. See that call site's own
	// comment for why a screen opening is the right moment to force this.
	void flushPendingSaves();
#endif

private:
	static std::uint64_t chunkKey(int_t i, int_t j);

	Chunk *loadChunkFromFile(int_t i, int_t j, bool &readFailed);
	// The last loadChunkFromFile() failed for want of memory (not a bad
	// save): the chunk is not published and is asked for again later.
	bool lastLoadOutOfMemory = false;
	Chunk *prepareChunkInternal(int_t i, int_t j, bool deferGeneration);
	void   publishPreparedChunk(int_t i, int_t j, Chunk *chunk);
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	void   enqueueGeneration(int_t i, int_t j);
	void   cancelQueuedGeneration(int_t i, int_t j);
	bool   drainPendingGeneration(int_t stepBudget, bool &publishedChunk);
	bool   drainPendingGeneration(int_t stepBudget, long_t budgetNs, bool &publishedChunk);
	int_t  countLoadedGenerationNeighbours(int_t i, int_t j) const;
	std::deque<std::pair<int_t, int_t>>::iterator selectNextGenerationCoordinate();
#endif
	void   saveExtraChunkData(Chunk *chunk);  // func_28063_a
	void   saveChunkToFile(Chunk *chunk);     // func_28062_b
	void   unloadChunk(std::uint64_t key, Chunk *chunk);
	long_t currentWorldTime() const;
	bool   isOutsideUnloadRadius(int_t i, int_t j) const;
	void   markChunkTopologyChanged();

#if PLATFORM_DSI
	// Deferred chunk-unload save queue -- see unloadChunk()'s own comment.
	// A chunk that needs its runtime edits persisted is dropped from
	// chunkMap/chunkList immediately, same as before, but the slow part
	// (NBT serialize + zlib + SD write, and the onChunkUnload() that must
	// follow it, not precede it) is not run inline: the Chunk* goes on this
	// queue instead, and drainPendingSaves() writes one out per tick,
	// spreading the cost over several frames instead of blocking the one
	// that triggered the unload. reclaimPendingSave() is the other half --
	// handing the same still-live chunk back if the player returns before
	// its queued save lands, instead of racing it with a disk reload.
	void drainPendingSaves(int_t budget);
	Chunk *reclaimPendingSave(std::uint64_t key);
	std::deque<Chunk *> pendingSaveQueue;

	// Deferred chunk-load queue -- the load-side mirror of pendingSaveQueue
	// above. prepareChunkInternal() enqueues a coordinate here instead of
	// running McRegionChunkLoader's loadChunk() inline when the chunk's
	// region-file entry already exists (the common case for re-entering any
	// previously-visited, previously-saved terrain) and the caller tolerates
	// a blankChunk placeholder this tick; drainPendingLoads() below resumes
	// the sliced inflate and publishes the finished chunk, same per-tick
	// gating pattern as drainPendingSaves(). Keyed the same way
	// generationQueue/generationQueued are, since (unlike pendingSaveQueue)
	// there is no live Chunk object to queue yet -- just a coordinate.
	void drainPendingLoads(int_t budget, bool &publishedChunk);
	std::deque<std::pair<int_t, int_t>> loadQueue;
	std::unordered_set<std::uint64_t> loadQueued;
#endif

#if PLATFORM_DEFERRED_POPULATE
	// Deferred decoration queue (see PLATFORM_POPULATE_CHUNKS_PER_TICK). prepareChunk
	// enqueues chunks whose +neighbours exist instead of populating inline, and the
	// per-tick drain decorates a small budget off the generation frame. This also
	// removes the populate->setBlock->provideChunk->populate re-entrancy.
	Chunk *getLoadedChunk(int_t i, int_t j);
	bool   canPopulateChunk(int_t i, int_t j);
	void   enqueuePopulate(int_t i, int_t j);
	void   drainPendingPopulate(int_t budget);
	bool   populateDeferredBatch(int_t i, int_t j, int_t maxSteps, long_t deadlineNs, int_t &stepsRun);
	bool   populateDeferredStep(int_t i, int_t j);

	std::deque<std::pair<int_t, int_t>> populateQueue;
	// The queue's front chunk is part-way through its decoration (the
	// incremental populate only advances the chunk it started).
	bool populateMidChunk = false;
	std::unordered_set<std::uint64_t>   populateQueued;
#endif

#if PLATFORM_BOUNDED_WORLD || PLATFORM_ASYNC_CHUNK_GENERATION
	void   notifyChunkPublished(Chunk *chunk);
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION
	static bool acceptAsyncGenerationCoordinate(void* context, int_t i, int_t j);
	bool drainAsyncGenerationRequests(int_t budget);
	bool drainAsyncGeneratedChunks(int_t budget);
	ChunkGenerationScheduler *asyncGenerationScheduler;
	// Set when the loader is Anvil: the worker then has no region reader, and
	// requestChunkDetailed() has to keep saved chunks off its queue itself.
	AnvilChunkLoader *asyncSavedChunkProbe;
#endif
#if PLATFORM_BOUNDED_WORLD
	// Per-tick synchronous-generation budget (see PLATFORM_GENERATE_CHUNKS_PER_TICK).
	// Reset at the start of every world tick; incremented for each chunk generated.
	int_t genChunksThisTick;
#endif

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	std::deque<std::pair<int_t, int_t>> generationQueue;
	std::unordered_set<std::uint64_t>   generationQueued;
	int_t generationMoveX;
	int_t generationMoveZ;
	bool  generationCenterInitialized;
#endif

	std::unordered_set<std::uint64_t>       droppedChunksSet;
	Chunk                                *blankChunk;       // field_28064_b
	IChunkProvider                       *chunkProvider;
	// chunkProvider as an IncrementalGenerator, resolved once: the
	// dynamic_cast it replaces ran on every generation drain (an
	// ARM-emulated chunk-streaming profile: ~6% of its instructions in the
	// cast and its type_info string compares).
	IncrementalGenerator *incrementalCache = nullptr;
	bool incrementalCacheResolved = false;
	IncrementalGenerator *incrementalGenerator();
	IChunkLoader                         *chunkLoader;
	std::unordered_map<std::uint64_t, Chunk *> chunkMap;
	std::vector<Chunk *>                   chunkList;
	// Single-entry lookup cache (OptiFine-style): block access sweeps hit the same
	// chunk thousands of times in a row, so short-circuit before touching chunkMap.
	Chunk                                *lastChunk;
	int_t                                 lastChunkX;
	int_t                                 lastChunkZ;
	// canChunkExist() depends on the player's chunk and the radii only (the
	// other terms are constant per world, entity retention is off on the DSi),
	// so a lookup of the same chunk as last time can skip it while neither has
	// changed: windowEpoch counts those changes, lastChunkWindowEpoch is the
	// epoch under which lastChunk passed the check (0 = not checked).
	std::uint32_t                         windowEpoch = 1;
#if PLATFORM_DSI
	int_t                                 dsiWindowTrimLowX = 0, dsiWindowTrimHighX = 0;
	int_t                                 dsiWindowTrimLowZ = 0, dsiWindowTrimHighZ = 0;
	bool                                  dsiWindowEast = false, dsiWindowSouth = false;
#endif
	std::uint32_t                         lastChunkWindowEpoch = 0;
	std::uint32_t chunkWindowCheckedEpoch() const;
	// Four more entries of the same kind, one per chunk of any 2x2 block of
	// chunks: a loop that reads across a chunk border (a fluid flowing over
	// it, an entity standing on it, lighting) alternates between neighbours,
	// and every switch paid canChunkExist() and the front lookup again --
	// ~130 instructions a block read through World::getBlockId(), a third of
	// a lava spring's generation in an ARM-emulated profile.
	struct HotEntry
	{
		Chunk *chunk = nullptr;
		int_t x = 0;
		int_t z = 0;
		std::uint32_t windowEpoch = 0; // 0 = not checked, never matches
		std::uint32_t topology = 0;
	};
	HotEntry hotCache[4];
	void hotStore(int_t i, int_t j, Chunk *chunk);
public:
	// The chunk at (i, j) when one of the two lookup caches above still holds
	// it under the current window and set of loaded chunks, else null (ask
	// provideChunk()). Inline for World's block reads: provideChunk() is a
	// virtual call into a large function, ~40-70 instructions before its own
	// first test answers -- a third of what a block read cost.
	Chunk *cachedChunk(int_t i, int_t j)
	{
#if PLATFORM_BOUNDED_WORLD && !PLATFORM_ENTITY_CHUNK_RETENTION
		if (lastChunk != nullptr && i == lastChunkX && j == lastChunkZ && lastChunkWindowEpoch == windowEpoch)
			return lastChunk;
		const HotEntry &hot = hotCache[(i & 1) | ((j & 1) << 1)];
		if (hot.chunk != nullptr && hot.x == i && hot.z == j && hot.windowEpoch == windowEpoch &&
			hot.topology == chunkTopologyVersion)
		{
			// The next reads are most likely of this same chunk.
			lastChunk = hot.chunk;
			lastChunkX = i;
			lastChunkZ = j;
			lastChunkWindowEpoch = windowEpoch;
			return hot.chunk;
		}
#else
		(void)i;
		(void)j;
#endif
		return nullptr;
	}
private:
	// Sixteen-entry direct-mapped front for chunkMap: the one-entry cache above
	// misses whenever a loop reads across a chunk seam (a mesh build's 3x3
	// neighbourhood, lighting, an entity near a border), and each miss is a
	// software-divided hash lookup. Valid only for the topology version it
	// was filled under, so any load/unload empties it.
	struct FrontEntry
	{
		Chunk *chunk;
		int_t  x;
		int_t  z;
	};
	FrontEntry                            frontCache[16];
	std::uint32_t                         frontCacheVersion;
	Chunk                                *frontLookup(int_t i, int_t j);
	void                                  frontStore(int_t i, int_t j, Chunk *chunk);
	World                                *worldObj;         // field_28066_g
	int_t                                 curChunkX;
	int_t                                 curChunkZ;
	int_t                                 chunkLoadRadius;
#if PLATFORM_DSI
	int_t dsiLookaheadX = 0;
	int_t dsiLookaheadZ = 0;
#endif
	int_t                                 chunkUnloadRadius;
	std::uint32_t                         chunkTopologyVersion;
};
