#include "platform/Log.h"
#include <new>
#include "ChunkProvider.h"
#include "NibbleArray.h"
#include "ExtendedBlockStorage.h"
#include "platform/WorkProfiler.h"
#include "dsi/DsiEarlyInit.h"
#include "platform/PlatformCompat.h"

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <sstream>

#include "World.h"
#include "WorldProvider.h"
#include "Chunk.h"
#include "EmptyChunk.h"
#include "IChunkLoader.h"
#include "IProgressUpdate.h"
#include "ThreadedFileIOBase.h"
#include "ChunkCoordIntPair.h"
#include "ChunkProviderLoadOrGenerate.h"
#include "ChunkProviderGenerate.h"
#include "IncrementalGenerator.h"
#if PLATFORM_DSI
#include "dsi/net/DsiLocalLink.h"
#endif
#include "McRegionChunkLoader.h"
#if PLATFORM_DSI
#include "DsiSlicedChunkSaver.h"
#endif
#include "AnvilChunkLoader.h"
#include "java/Arithmetic.h"
#include "java/String.h"
#include "java/System.h"
#include "platform/PlatformTuning.h"
#include "platform/WorldLoadTrace.h"
#include "platform/chunks/ChunkGenerationScheduler.h"
#include "platform/chunks/ChunkMemoryPolicy.h"
#include "platform/world/StreamingFrameBudget.h"
#include "ISaveHandler.h"

#include "platform/Profiler.h"
#include "dsi/system/DsiActivity.h"
#include "dsi/tuning/DsiWorldTuning.h"

namespace
{
	int_t clampInt(int_t value, int_t minValue, int_t maxValue)
	{
		if (value < minValue) return minValue;
		if (value > maxValue) return maxValue;
		return value;
	}

	// Only the unbounded (desktop) path uses this; PLATFORM_BOUNDED_WORLD takes
	// both radii straight from the tuning table instead of deriving one.
	const int_t CACHE_RADIUS_MARGIN = 4;


#if PLATFORM_DEFERRED_POPULATE
	const int_t POPULATION_FOOTPRINT_AXIS = 2;
	const int_t POPULATION_SECTION_COUNT = 8;
#endif
}

ChunkProvider::ChunkProvider(World *world, IChunkLoader *ichunkloader, IChunkProvider *ichunkprovider)
#if PLATFORM_ASYNC_CHUNK_GENERATION
	: asyncGenerationScheduler(nullptr)
	, droppedChunksSet()
#else
	: droppedChunksSet()
#endif
	, blankChunk(nullptr)
	, chunkProvider(ichunkprovider)
	, chunkLoader(ichunkloader)
	, chunkMap()
	, chunkList()
	, lastChunk(nullptr)
	, lastChunkX(0)
	, lastChunkZ(0)
	, frontCache()
	, frontCacheVersion(0)
	, worldObj(world)
	, curChunkX(0)
	, curChunkZ(0)
	, chunkLoadRadius(15)
	, chunkUnloadRadius(15)
	, chunkTopologyVersion(1)
{
	blankChunk = new EmptyChunk(world, std::vector<byte_t>(32768, 0), 0, 0);
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	generationMoveX = 0;
	generationMoveZ = 0;
	generationCenterInitialized = false;
#endif
#if PLATFORM_BOUNDED_WORLD
	{
		// A resident region (the End) sits on top of the sliding window.
		std::size_t reserve = PLATFORM_CHUNK_MAP_RESERVE;
		const int_t residentRadius = world != nullptr && world->worldProvider != nullptr
			? world->worldProvider->getResidentChunkRadius() : -1;
		if (residentRadius >= 0)
			reserve += static_cast<std::size_t>(residentRadius * 2 + 1) * (residentRadius * 2 + 1);
		chunkMap.reserve(reserve);
		chunkList.reserve(reserve);
	}
	genChunksThisTick = 0;
	setChunkLoadRadius(PLATFORM_CHUNK_CACHE_RADIUS);
#else
	chunkMap.reserve(256);
	chunkList.reserve(256);
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION
	asyncGenerationScheduler = nullptr;
	asyncSavedChunkProbe = nullptr;
	McRegionChunkLoader *asyncRegionLoader = dynamic_cast<McRegionChunkLoader *>(ichunkloader);
	AnvilChunkLoader *asyncAnvilLoader = dynamic_cast<AnvilChunkLoader *>(ichunkloader);
	// The worker reads region files only through McRegionChunkLoader. With the
	// Anvil loader it runs generation alone (a nullptr region loader), and
	// requestChunkDetailed() checks the save first so nothing on disk is ever
	// handed to it. Release worlds are Anvil, so without this branch the
	// worker never existed and every chunk generated on the game thread.
	if (dynamic_cast<ChunkProviderGenerate *>(chunkProvider) != nullptr && worldObj != nullptr &&
	    (asyncRegionLoader != nullptr || asyncAnvilLoader != nullptr))
	{
		asyncSavedChunkProbe = asyncRegionLoader == nullptr ? asyncAnvilLoader : nullptr;
#if PLATFORM_PC_LEGACY || PLATFORM_WII
		// The worker only builds terrain/cave buffers. Structure discovery,
		// decoration, Chunk construction, lighting and publication stay on the
		// game thread: the per-biome BiomeDecorator and the chunk-local
		// decoration scope on World are shared state, and a worker running
		// provideChunk() to completion raced the game thread's own decoration
		// ("Already decorating!!" on Wii).
		asyncGenerationScheduler = new ChunkGenerationScheduler(
			new ChunkProviderGenerate(
				worldObj, worldObj->getRandomSeed(), false,
				PLATFORM_ASYNC_ISOLATED_BIOME_SOURCE != 0),
			asyncRegionLoader, worldObj);
#else
		asyncGenerationScheduler = new ChunkGenerationScheduler(
			new ChunkProviderGenerate(worldObj, worldObj->getRandomSeed()),
			asyncRegionLoader, worldObj);
#endif
		if (!asyncGenerationScheduler->start())
		{
			delete asyncGenerationScheduler;
			asyncGenerationScheduler = nullptr;
			asyncSavedChunkProbe = nullptr;
		}
	}
#endif
}

ChunkProvider::~ChunkProvider()
{
#if PLATFORM_DSI
	// Last-resort net: normally empty by now (saveChunks() already flushes
	// this queue on every exit/autosave path that can reach a destructor),
	// but chunkLoader is about to be deleted below, so any stragglers must be
	// written out (or at least attempted) while it is still valid rather than
	// silently dropped.
	flushPendingSaves();
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION
	delete asyncGenerationScheduler;
	asyncGenerationScheduler = nullptr;
#endif
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	if (IncrementalGenerator *generator = incrementalGenerator())
		generator->cancelGenerationTask();
	generationQueue.clear();
	generationQueued.clear();
#endif
	std::unordered_set<Chunk *> uniqueChunks;
	uniqueChunks.reserve(chunkMap.size());
	for (auto &entry : chunkMap)
	{
		Chunk *chunk = entry.second;
		if (chunk != nullptr && chunk != blankChunk)
			uniqueChunks.insert(chunk);
	}

	for (Chunk *chunk : uniqueChunks)
		delete chunk;

	chunkMap.clear();
	chunkList.clear();
	droppedChunksSet.clear();

	delete blankChunk;
	delete chunkLoader;
	delete chunkProvider;

	blankChunk = nullptr;
	chunkLoader = nullptr;
	chunkProvider = nullptr;
	worldObj = nullptr;
}

std::uint64_t ChunkProvider::chunkKey(int_t i, int_t j)
{
	return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(i)) << 32)
	     | static_cast<std::uint32_t>(j);
}

void ChunkProvider::markChunkTopologyChanged()
{
	++chunkTopologyVersion;
	if (chunkTopologyVersion == 0)
		++chunkTopologyVersion;
}

std::uint32_t ChunkProvider::chunkWindowCheckedEpoch() const
{
#if PLATFORM_BOUNDED_WORLD && !PLATFORM_ENTITY_CHUNK_RETENTION
	return (worldObj != nullptr && !worldObj->findingSpawnPoint) ? windowEpoch : 0u;
#else
	return 0u;
#endif
}

void ChunkProvider::hotStore(int_t i, int_t j, Chunk *chunk)
{
	HotEntry &entry = hotCache[(i & 1) | ((j & 1) << 1)];
	entry.chunk = chunk;
	entry.x = i;
	entry.z = j;
	entry.windowEpoch = chunkWindowCheckedEpoch();
	entry.topology = chunkTopologyVersion;
}

Chunk *ChunkProvider::frontLookup(int_t i, int_t j)
{
	if (frontCacheVersion != chunkTopologyVersion)
	{
		for (FrontEntry &entry : frontCache)
			entry.chunk = nullptr;
		frontCacheVersion = chunkTopologyVersion;
		return nullptr;
	}
	const FrontEntry &entry = frontCache[static_cast<std::uint32_t>(i + j * 5) & 15u];
	return entry.chunk != nullptr && entry.x == i && entry.z == j ? entry.chunk : nullptr;
}

void ChunkProvider::frontStore(int_t i, int_t j, Chunk *chunk)
{
	if (chunk == nullptr)
		return;
	if (frontCacheVersion != chunkTopologyVersion)
	{
		for (FrontEntry &entry : frontCache)
			entry.chunk = nullptr;
		frontCacheVersion = chunkTopologyVersion;
	}
	FrontEntry &entry = frontCache[static_cast<std::uint32_t>(i + j * 5) & 15u];
	entry.chunk = chunk;
	entry.x = i;
	entry.z = j;
}

#if PLATFORM_DSI
extern "C" int dsiNetherFourByFour(void);

// The Nether at radius 2 keeps a 4x4-chunk window instead of 5x5 (user
// request: the 5x5 one was a third more chunks to generate, populate and
// mesh for a fog-limited 24-block view). An even width cannot be centred on
// a chunk, so the window takes the extra chunk on the side of the chunk the
// player stands in: x 0-7 keeps two chunks west and one east, 8-15 the
// opposite -- either way at least 24 blocks of loaded terrain in every
// direction. The 6..9 band keeps the last choice, so walking along the middle
// of a chunk does not flip the window back and forth; stepping into the next
// chunk lands on the same window (15 -> 0 swaps both the chunk and the side).
void ChunkProvider::dsiUpdateNetherWindow(int_t blockX, int_t blockZ)
{
	int_t lowX = 0, highX = 0, lowZ = 0, highZ = 0;
	if (dsiNetherFourByFour() && chunkLoadRadius == 2)
	{
		const int_t lx = blockX & 15, lz = blockZ & 15;
		if (lx >= 10)
			dsiWindowEast = true;
		else if (lx <= 5)
			dsiWindowEast = false;
		if (lz >= 10)
			dsiWindowSouth = true;
		else if (lz <= 5)
			dsiWindowSouth = false;
		lowX = dsiWindowEast ? 1 : 0;
		highX = 1 - lowX;
		lowZ = dsiWindowSouth ? 1 : 0;
		highZ = 1 - lowZ;
	}
	if (lowX != dsiWindowTrimLowX || highX != dsiWindowTrimHighX || lowZ != dsiWindowTrimLowZ || highZ != dsiWindowTrimHighZ)
	{
		dsiWindowTrimLowX = lowX;
		dsiWindowTrimHighX = highX;
		dsiWindowTrimLowZ = lowZ;
		dsiWindowTrimHighZ = highZ;
		++windowEpoch;
	}
}
#endif

#if defined(DSI_NTR_BUILD)
void ChunkProvider::dsiUpdateNtrEdgeWindow(int_t blockX, int_t blockZ)
{
	int_t ex = 0, ez = 0;
	if (!dsiNtrFull())
	{
		const int_t lx = blockX & 15, lz = blockZ & 15;
		ex = lx < 2 ? -1 : (lx >= 14 ? 1 : 0);
		ez = lz < 2 ? -1 : (lz >= 14 ? 1 : 0);
	}
	if (ex != ntrEdgeX || ez != ntrEdgeZ)
	{
		ntrEdgeX = ex;
		ntrEdgeZ = ez;
		++windowEpoch;
	}
}
#endif

void ChunkProvider::setCurrentChunkOver(int_t i, int_t j)
{
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	if (generationCenterInitialized)
	{
		const int_t deltaX = JavaArithmetic::intSub(i, curChunkX);
		const int_t deltaZ = JavaArithmetic::intSub(j, curChunkZ);
		if (deltaX != 0 || deltaZ != 0)
		{
			generationMoveX = deltaX > 0 ? 1 : (deltaX < 0 ? -1 : 0);
			generationMoveZ = deltaZ > 0 ? 1 : (deltaZ < 0 ? -1 : 0);
		}
	}
	else
	{
		generationMoveX = 0;
		generationMoveZ = 0;
		generationCenterInitialized = true;
	}
#endif
	if (curChunkX != i || curChunkZ != j)
		++windowEpoch;
	curChunkX = i;
	curChunkZ = j;

	// Propagate the player-centred unload origin to the inner provider. Without
	// this the inner ChunkProviderLoadOrGenerate keeps curChunkX/Z at its initial
	// (spawn) value, so its distance-based unload100OldestChunks() never evicts the
	// chunks it generates around the moving player -- they accumulate and leak RAM
	// as you walk (the 32 MB "OOM after ~30 s of moving"). Both cache tiers must be
	// centred on the player. dynamic_cast because setCurrentChunkOver is not on the
	// IChunkProvider interface.
	if (ChunkProviderLoadOrGenerate *inner = dynamic_cast<ChunkProviderLoadOrGenerate *>(chunkProvider))
		inner->setCurrentChunkOver(i, j);
	else if (ChunkProvider *inner2 = dynamic_cast<ChunkProvider *>(chunkProvider))
		inner2->setCurrentChunkOver(i, j);
}

#if PLATFORM_BOUNDED_WORLD || PLATFORM_ASYNC_CHUNK_GENERATION
void ChunkProvider::notifyChunkPublished(Chunk *chunk)
{
	if (worldObj == nullptr || chunk == nullptr || chunk == blankChunk)
		return;
#if PLATFORM_DSI
	// Generated or loaded, its light is settled: uniform arrays let go of
	// their bytes (more than half of a chunk's RAM, NibbleArray::isUniform()).
	chunk->compactSectionNibbles();
#endif

	// A console renderer at the edge of the sliding world cache is allowed to
	// build against EmptyChunk for source chunks outside the current load radius.
	// If that chunk later becomes resident, its completed empty column is stale.
	// Chunk publication is the authoritative transition, so invalidate that
	// column here. Use the interior range because RenderGlobal expands dirty
	// ranges by one block; this reaches the chunk bounds without rebuilding all
	// eight horizontal neighbours for every streamed chunk. Active neighbouring
	// builds detect source availability changes themselves in WorldRenderer.
	const int_t minX = JavaArithmetic::intMul(chunk->xPosition, 16);
	const int_t minZ = JavaArithmetic::intMul(chunk->zPosition, 16);
#if PLATFORM_DSI
	worldObj->dsiMarkReason = World::DsiMarkPublish;
#endif
	worldObj->markBlocksDirty(minX + 1, 1, minZ + 1,
	                          minX + 14, 126, minZ + 14);
#if PLATFORM_DSI
	worldObj->dsiMarkReason = 0;
#endif
#if PLATFORM_PS2 || PLATFORM_DSI
	worldObj->notifyChunkPublishedForRender(chunk->xPosition, chunk->zPosition);
#endif
}
#endif

void ChunkProvider::setChunkLoadRadius(int_t radius)
{
	// Use a slightly larger RAM cache than the strict visible radius.  This avoids
	// unloading/reloading the same chunks when the player moves a few blocks,
	// without going back to the old fixed 1024-slot cache.
#if PLATFORM_BOUNDED_WORLD
	(void)radius;
	ISaveHandler *saveHandler = worldObj != nullptr ? worldObj->getSaveHandler() : nullptr;
	const ChunkMemoryPolicy::RetentionPolicy policy =
		ChunkMemoryPolicy::retentionPolicy(saveHandler != nullptr && saveHandler->isReadOnly());
	// Called every tick and every frame with the same radii: the lookup caches
	// checked under the current window (lastChunk, hotCache) stay valid unless
	// they really changed.
	if (chunkLoadRadius != policy.loadRadius || chunkUnloadRadius != policy.unloadRadius)
		++windowEpoch;
	chunkLoadRadius = policy.loadRadius;
	chunkUnloadRadius = policy.unloadRadius;
#elif PLATFORM_PC_LEGACY
	(void)radius;
	chunkLoadRadius = PLATFORM_CHUNK_CACHE_RADIUS;
	chunkUnloadRadius = PLATFORM_CHUNK_UNLOAD_RADIUS;
	++windowEpoch;
#else
	chunkLoadRadius = clampInt(radius, 2, 15);
	chunkUnloadRadius = clampInt(chunkLoadRadius + CACHE_RADIUS_MARGIN, chunkLoadRadius, 15);
	++windowEpoch;
#endif
}

void ChunkProvider::setChunkLoadRadiusFromRenderDistance(int_t renderDistance)
{
#if PLATFORM_BOUNDED_WORLD || PLATFORM_PC_LEGACY
	(void)renderDistance;
	setChunkLoadRadius(0);
#else
	renderDistance &= 3;
	int_t blocks = 64 << (3 - renderDistance);
	if (blocks > 400)
		blocks = 400;

	const int_t renderChunksWide = blocks / 16 + 1;
	setChunkLoadRadius(renderChunksWide / 2 + 2);
#endif
}

bool ChunkProvider::canChunkExist(int_t i, int_t j) const
{
	// Ported from upstream OptiCraft Heritage Edition's finite "Classic
	// 256x256" world-size option (WorldInfo::isLimitedWorld(), set from
	// GuiCreateWorld/LegacyCreateWorldScreen's world-size toggle): a hard,
	// absolute +-8 chunk (256x256 block) border, layered on top of this
	// fork's own sliding chunk-cache-window logic below -- a chunk inside
	// the current streaming window is still rejected if it falls outside
	// the world's finite border. Unrelated to, and does not replace,
	// PLATFORM_BOUNDED_WORLD (this fork's own DSi/PS2 chunk-cache-window
	// mechanism, active on every world regardless of size); a name
	// collision between the two is coincidental.
	if (worldObj != nullptr && worldObj->isLimitedWorld())
	{
		if (i < -8 || i > 7 || j < -8 || j > 7)
			return false;
	}
	int_t minX = JavaArithmetic::intSub(curChunkX, chunkLoadRadius);
	int_t minZ = JavaArithmetic::intSub(curChunkZ, chunkLoadRadius);
	int_t maxX = JavaArithmetic::intAdd(curChunkX, chunkLoadRadius);
	int_t maxZ = JavaArithmetic::intAdd(curChunkZ, chunkLoadRadius);
#if PLATFORM_DSI
	// The Nether at radius 2: 4x4 chunks, not 5x5 (dsiUpdateNetherWindow()).
	minX += dsiWindowTrimLowX;
	maxX -= dsiWindowTrimHighX;
	minZ += dsiWindowTrimLowZ;
	maxZ -= dsiWindowTrimHighZ;
#endif
	if (i >= minX && j >= minZ && i <= maxX && j <= maxZ)
		return true;
#if defined(DSI_NTR_BUILD)
	if (isNtrEdgeChunk(i, j))
		return true;
#endif
#if PLATFORM_DSI
	if (!dsiWindowTrimmed() && isDsiLookaheadChunk(i, j))
		return true;
#endif
	if (worldObj != nullptr && worldObj->isChunkResident(i, j))
		return true;
#if PLATFORM_ENTITY_CHUNK_RETENTION
	return worldObj != nullptr && worldObj->isChunkRetainedByEntity(i, j);
#else
	return false;
#endif
}


long_t ChunkProvider::currentWorldTime() const
{
	return worldObj != nullptr ? worldObj->getWorldTime() : 0LL;
}

bool ChunkProvider::isOutsideUnloadRadius(int_t i, int_t j) const
{
	if (worldObj != nullptr && worldObj->isChunkResident(i, j))
		return false;
#if defined(DSI_NTR_BUILD)
	if (isNtrEdgeChunk(i, j))
		return false;
#endif
#if PLATFORM_ENTITY_CHUNK_RETENTION
	if (worldObj != nullptr && worldObj->isChunkRetainedByEntity(i, j))
		return false;
#endif
	const long_t dx = static_cast<long_t>(i) - static_cast<long_t>(curChunkX);
	const long_t dz = static_cast<long_t>(j) - static_cast<long_t>(curChunkZ);
	const long_t radius = static_cast<long_t>(chunkUnloadRadius);
	return dx < -radius || dz < -radius || dx > radius || dz > radius;
}

bool ChunkProvider::chunkExists(int_t i, int_t j)
{
	if (frontLookup(i, j) != nullptr)
		return true;
	auto it = chunkMap.find(chunkKey(i, j));
	if (it == chunkMap.end())
		return false;
	frontStore(i, j, it->second);
	return true;
}

Chunk *ChunkProvider::getChunkIfExists(int_t i, int_t j)
{
	Chunk *chunk = frontLookup(i, j);
	if (chunk == nullptr)
	{
		const std::uint64_t key = chunkKey(i, j);
		auto it = chunkMap.find(key);
		if (it == chunkMap.end())
		{
#if PLATFORM_DSI
			// See reclaimPendingSave()'s own comment: a chunk whose deferred
			// unload-save has not landed yet is not in chunkMap, but it is also
			// not gone -- hand the same live object back instead of reporting
			// "does not exist".
			if (Chunk *reclaimed = reclaimPendingSave(key))
				return reclaimed;
#endif
			return nullptr;
		}
		chunk = it->second;
		frontStore(i, j, chunk);
	}

#if PLATFORM_BOUNDED_WORLD
	if (worldObj != nullptr && !worldObj->findingSpawnPoint && !canChunkExist(i, j))
		return blankChunk;
#endif
	if (lastChunk != nullptr && i == lastChunkX && j == lastChunkZ)
		return lastChunk;

	if (chunk != nullptr)
		chunk->lastAccessTick = currentWorldTime();
	if (chunk != nullptr && chunk != blankChunk)
	{
		lastChunk = chunk;
		lastChunkWindowEpoch = chunkWindowCheckedEpoch();
		lastChunkX = i;
		lastChunkZ = j;
	}
	return chunk;
}

#if PLATFORM_ASYNC_CHUNK_GENERATION
ChunkProvider::ChunkRequestStatus ChunkProvider::requestChunkDetailed(int_t i, int_t j)
{
	if (asyncGenerationScheduler == nullptr || !asyncGenerationScheduler->active())
		return ChunkRequestStatus::Inactive;
	if (worldObj != nullptr && !worldObj->findingSpawnPoint && !canChunkExist(i, j))
		return ChunkRequestStatus::OutOfRange;
	if (chunkMap.count(chunkKey(i, j)) != 0)
		return ChunkRequestStatus::AlreadyLoaded;
	if (asyncSavedChunkProbe != nullptr && asyncSavedChunkProbe->isChunkSaved(i, j))
		return ChunkRequestStatus::SavedOnDisk;

	switch (asyncGenerationScheduler->requestDetailed(i, j, PLATFORM_ASYNC_GENERATION_QUEUE_LIMIT))
	{
	case ChunkGenerationScheduler::RequestStatus::Accepted:
		return ChunkRequestStatus::Accepted;
	case ChunkGenerationScheduler::RequestStatus::AlreadyQueued:
		return ChunkRequestStatus::AlreadyQueued;
	case ChunkGenerationScheduler::RequestStatus::QueueFull:
		return ChunkRequestStatus::QueueFull;
	case ChunkGenerationScheduler::RequestStatus::Inactive:
	default:
		return ChunkRequestStatus::Inactive;
	}
}

bool ChunkProvider::requestChunk(int_t i, int_t j)
{
	return requestChunkDetailed(i, j) == ChunkRequestStatus::Accepted;
}

void ChunkProvider::serviceAsyncChunkStreaming()
{
	if (asyncGenerationScheduler == nullptr || !asyncGenerationScheduler->active())
		return;

	asyncGenerationScheduler->setFocus(curChunkX, curChunkZ);
	if (PLATFORM_ASYNC_GENERATION_PUBLISH_PER_FRAME > 0)
		drainAsyncGeneratedChunks(PLATFORM_ASYNC_GENERATION_PUBLISH_PER_FRAME);
	if (PLATFORM_ASYNC_GENERATION_REQUESTS_PER_FRAME > 0)
		drainAsyncGenerationRequests(PLATFORM_ASYNC_GENERATION_REQUESTS_PER_FRAME);
}

bool ChunkProvider::acceptAsyncGenerationCoordinate(void* context, int_t i, int_t j)
{
	ChunkProvider* self = static_cast<ChunkProvider*>(context);
	if (self == nullptr)
		return false;
	if (self->chunkMap.count(chunkKey(i, j)) != 0)
		return false;
	return self->worldObj == nullptr || self->worldObj->findingSpawnPoint || self->canChunkExist(i, j);
}

bool ChunkProvider::drainAsyncGenerationRequests(int_t budget)
{
	return asyncGenerationScheduler != nullptr &&
		asyncGenerationScheduler->dispatch(budget, &ChunkProvider::acceptAsyncGenerationCoordinate, this);
}

bool ChunkProvider::drainAsyncGeneratedChunks(int_t budget)
{
	if (asyncGenerationScheduler == nullptr || budget <= 0)
		return false;

	bool published = false;
	for (int_t n = 0; n < budget; ++n)
	{
		ChunkGenerationScheduler::Result result;
		if (!asyncGenerationScheduler->popResult(result))
			break;

		const std::uint64_t key = chunkKey(result.x, result.z);
		const bool wanted = chunkMap.count(key) == 0
			&& (worldObj == nullptr || worldObj->findingSpawnPoint || canChunkExist(result.x, result.z));

		Chunk *chunk = nullptr;
		if (wanted)
		{
			switch (result.kind)
			{
			case ChunkGenerationScheduler::ResultKind::LoadedData:
			{
				McRegionChunkLoader* regionLoader = dynamic_cast<McRegionChunkLoader*>(chunkLoader);
				if (regionLoader != nullptr)
				{
					ChunkLoadStatus loadStatus = ChunkLoadStatus::ReadError;
					chunk = regionLoader->loadChunkFromData(worldObj, result.x, result.z, result.data, &loadStatus);
					if (chunk != nullptr)
						chunk->lastSaveTime = currentWorldTime();
					else if (loadStatus == ChunkLoadStatus::ReadError)
						chunk = blankChunk;
				}
				break;
			}
			case ChunkGenerationScheduler::ResultKind::LoadedChunk:
				chunk = result.chunk;
				result.chunk = nullptr;
				McRegionChunkLoader::attachChunkEntities(worldObj, chunk, result.nbt.get());
				chunk->lastSaveTime = currentWorldTime();
				break;
			case ChunkGenerationScheduler::ResultKind::GeneratedData:
			{
				ChunkProviderGenerate *generator = dynamic_cast<ChunkProviderGenerate *>(chunkProvider);
				if (generator != nullptr)
					chunk = generator->finishAsyncChunkData(result.x, result.z, result.data);
				break;
			}
			case ChunkGenerationScheduler::ResultKind::Generated:
				chunk = result.chunk;
				result.chunk = nullptr;
				break;
			case ChunkGenerationScheduler::ResultKind::ReadError:
				chunk = blankChunk;
				break;
			}
		}

		if (chunk != nullptr)
		{
			published = true;
			chunkMap[key] = chunk;
			markChunkTopologyChanged();
			chunkList.push_back(chunk);
			chunk->lastAccessTick = currentWorldTime();
			if (chunk != blankChunk)
			{
				chunk->onChunkLoadData();
				chunk->onChunkLoad();
				notifyChunkPublished(chunk);
#if PLATFORM_DEFERRED_POPULATE
				const int_t westX = JavaArithmetic::intSub(result.x, 1);
				const int_t northZ = JavaArithmetic::intSub(result.z, 1);
				enqueuePopulate(result.x, result.z);
				enqueuePopulate(westX, result.z);
				enqueuePopulate(result.x, northZ);
				enqueuePopulate(westX, northZ);
#endif
			}
		}

		delete result.chunk;
		asyncGenerationScheduler->complete(result.x, result.z);
	}
	return published;
}
#endif

void ChunkProvider::publishPreparedChunk(int_t i, int_t j, Chunk *chunk)
{
	if (chunk == nullptr)
		return;

	const std::uint64_t key = chunkKey(i, j);
	chunkMap[key] = chunk;
	markChunkTopologyChanged();
	chunkList.push_back(chunk);
	chunk->lastAccessTick = currentWorldTime();
	chunk->onChunkLoadData();
	chunk->onChunkLoad();

#if PLATFORM_BOUNDED_WORLD
	if (chunk != blankChunk)
		notifyChunkPublished(chunk);
#endif

	if (chunk == blankChunk)
		return;

	const int_t eastX = JavaArithmetic::intAdd(i, 1);
	const int_t westX = JavaArithmetic::intSub(i, 1);
	const int_t southZ = JavaArithmetic::intAdd(j, 1);
	const int_t northZ = JavaArithmetic::intSub(j, 1);
#if PLATFORM_DEFERRED_POPULATE
	const bool deferPopulate =
#if PLATFORM_PC_LEGACY
		worldObj == nullptr || !worldObj->findingSpawnPoint;
#else
		true;
#endif
	if (deferPopulate)
	{
		enqueuePopulate(i, j);
		enqueuePopulate(westX, j);
		enqueuePopulate(i, northZ);
		enqueuePopulate(westX, northZ);
		return;
	}
#endif

	if (!chunk->isTerrainPopulated
		&& chunkExists(eastX, southZ)
		&& chunkExists(i, southZ)
		&& chunkExists(eastX, j))
	{
		populate(this, i, j);
	}
	if (chunkExists(westX, j) && !provideChunk(westX, j)->isTerrainPopulated
		&& chunkExists(westX, southZ)
		&& chunkExists(i, southZ)
		&& chunkExists(westX, j))
	{
		populate(this, westX, j);
	}
	if (chunkExists(i, northZ) && !provideChunk(i, northZ)->isTerrainPopulated
		&& chunkExists(eastX, northZ)
		&& chunkExists(i, northZ)
		&& chunkExists(eastX, j))
	{
		populate(this, i, northZ);
	}
	if (chunkExists(westX, northZ) && !provideChunk(westX, northZ)->isTerrainPopulated
		&& chunkExists(westX, northZ)
		&& chunkExists(i, northZ)
		&& chunkExists(westX, j))
	{
		populate(this, westX, northZ);
	}
}

Chunk *ChunkProvider::prepareChunk(int_t i, int_t j)
{
	return prepareChunkInternal(i, j, false);
}

Chunk *ChunkProvider::prepareChunkInternal(int_t i, int_t j, bool deferGeneration)
{
#if !PLATFORM_INCREMENTAL_CHUNK_GENERATION
	(void)deferGeneration;
#endif
#if PLATFORM_BOUNDED_WORLD
	if (worldObj != nullptr && !worldObj->findingSpawnPoint && !canChunkExist(i, j))
		return blankChunk;
#endif
	const std::uint64_t key = chunkKey(i, j);
	droppedChunksSet.erase(key);

	auto it = chunkMap.find(key);
	Chunk *chunk = (it != chunkMap.end()) ? it->second : nullptr;
	if (chunk != nullptr)
	{
		chunk->lastAccessTick = currentWorldTime();
		return chunk;
	}

#if PLATFORM_DSI
	// Load-side mirror of the generation deferral further down this function:
	// loadChunkFromFile() below runs McRegionChunkLoader::loadChunk()'s single
	// atomic decompress+NBT-parse+build, the same cost class save-side
	// slicing already addressed (100-700ms+ per chunk on real hardware), but
	// unconditionally -- for EVERY chunk request whose region-file entry
	// exists, not just new terrain. That is the overwhelmingly common case
	// once a save exists: walking back into anything already explored this
	// session. Only defer when the caller already tolerates a blankChunk
	// placeholder this tick (deferGeneration -- the same contract the
	// generation branch below relies on) and only once per coordinate
	// (loadQueued dedup, mirroring generationQueued); a request for a chunk
	// already mid-load just re-returns the placeholder instead of queuing a
	// second task on top of it. Checked with a header-only existence probe
	// (hasChunkOnDisk(), not a real read) so a chunk that has never been
	// saved still falls through to the generation path below exactly as
	// before.
	if (deferGeneration && loadQueued.count(key) == 0)
	{
		McRegionChunkLoader *mcLoader = dynamic_cast<McRegionChunkLoader *>(chunkLoader);
		if (mcLoader != nullptr && mcLoader->hasChunkOnDisk(i, j))
		{
			loadQueued.insert(key);
			loadQueue.emplace_back(i, j);
			return blankChunk;
		}
	}
#endif
	WORLD_LOAD_STAGE("prepareChunk");
	bool readFailed = false;
#if PLATFORM_PROFILE_STREAMING
	const long_t chunkLoadStartNs = System::nanoTime();
#endif
	WorldLoadTrace::step("loadChunkFromFile");
	chunk = loadChunkFromFile(i, j, readFailed);
#if PLATFORM_PROFILE_STREAMING
	platformProfileChunkLoad(System::nanoTime() - chunkLoadStartNs);
#endif
	// Out of memory while reading: neither a hole for the session nor a new
	// chunk generated over the saved one -- not published, asked for again.
	if (chunk == nullptr && lastLoadOutOfMemory)
		return blankChunk;
	if (chunk == nullptr && readFailed)
	{
		MC_LOG_ERROR("chunk", "ChunkProvider: refusing to regenerate unreadable chunk %d,%d\n", i, j);
		chunk = blankChunk;
	}
	else if (chunk == nullptr)
	{
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
		if (deferGeneration)
		{
			enqueueGeneration(i, j);
			return blankChunk;
		}
#endif
		if (chunkProvider == nullptr)
		{
			chunk = blankChunk;
		}
		else
		{
#if PLATFORM_PROFILE_STREAMING
			const long_t generateStartNs = System::nanoTime();
#endif
			WorldLoadTrace::step("generate");
			chunk = chunkProvider->provideChunk(i, j);
#if PLATFORM_PROFILE_STREAMING
			platformProfileGenerate(System::nanoTime() - generateStartNs);
#endif
		}
	}
	if (chunk == nullptr)
		chunk = blankChunk;

	publishPreparedChunk(i, j, chunk);
	return chunk;
}

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
void ChunkProvider::enqueueGeneration(int_t i, int_t j)
{
	const std::uint64_t key = chunkKey(i, j);
	if (generationQueued.insert(key).second)
		generationQueue.emplace_back(i, j);
}

void ChunkProvider::cancelQueuedGeneration(int_t i, int_t j)
{
	const std::uint64_t key = chunkKey(i, j);
	generationQueued.erase(key);
	generationQueue.erase(
		std::remove_if(generationQueue.begin(), generationQueue.end(),
			[i, j](const std::pair<int_t, int_t> &coord)
			{
				return coord.first == i && coord.second == j;
			}),
		generationQueue.end());

	IncrementalGenerator *generator = incrementalGenerator();
	if (generator != nullptr && generator->hasGenerationTask()
		&& generator->generationTaskX() == i && generator->generationTaskZ() == j)
	{
		generator->cancelGenerationTask();
	}
}

int_t ChunkProvider::countLoadedGenerationNeighbours(int_t i, int_t j) const
{
	int_t loaded = 0;
	for (int_t dx = -1; dx <= 1; ++dx)
	{
		for (int_t dz = -1; dz <= 1; ++dz)
		{
			if (dx == 0 && dz == 0)
				continue;

			const int_t neighbourX = JavaArithmetic::intAdd(i, dx);
			const int_t neighbourZ = JavaArithmetic::intAdd(j, dz);
			auto it = chunkMap.find(chunkKey(neighbourX, neighbourZ));
			if (it != chunkMap.end() && it->second != nullptr && it->second != blankChunk)
				++loaded;
		}
	}
	return loaded;
}

std::deque<std::pair<int_t, int_t>>::iterator ChunkProvider::selectNextGenerationCoordinate()
{
	auto best = generationQueue.begin();
	if (best == generationQueue.end())
		return best;

	auto chebyshevDistance = [this](const std::pair<int_t, int_t> &coord)
	{
		long_t dx = static_cast<long_t>(coord.first) - static_cast<long_t>(curChunkX);
		long_t dz = static_cast<long_t>(coord.second) - static_cast<long_t>(curChunkZ);
		if (dx < 0) dx = -dx;
		if (dz < 0) dz = -dz;
		return dx > dz ? dx : dz;
	};

	auto movementAlignment = [this](const std::pair<int_t, int_t> &coord)
	{
		const long_t dx = static_cast<long_t>(coord.first) - static_cast<long_t>(curChunkX);
		const long_t dz = static_cast<long_t>(coord.second) - static_cast<long_t>(curChunkZ);
		return dx * static_cast<long_t>(generationMoveX)
		     + dz * static_cast<long_t>(generationMoveZ);
	};

	long_t bestDistance = chebyshevDistance(*best);
	for (auto it = generationQueue.begin() + 1; it != generationQueue.end(); ++it)
	{
		const long_t distance = chebyshevDistance(*it);
		if (distance < bestDistance)
		{
			best = it;
			bestDistance = distance;
		}
	}

	int_t bestNeighbours = countLoadedGenerationNeighbours(best->first, best->second);
	long_t bestAlignment = movementAlignment(*best);
	for (auto it = generationQueue.begin(); it != generationQueue.end(); ++it)
	{
		if (it == best || chebyshevDistance(*it) != bestDistance)
			continue;

		const int_t neighbours = countLoadedGenerationNeighbours(it->first, it->second);
		if (neighbours < bestNeighbours)
			continue;

		const long_t alignment = movementAlignment(*it);
		if (neighbours > bestNeighbours || alignment > bestAlignment)
		{
			best = it;
			bestNeighbours = neighbours;
			bestAlignment = alignment;
		}
	}

	return best;
}

bool ChunkProvider::drainPendingGeneration(int_t stepBudget, bool &publishedChunk)
{
	return drainPendingGeneration(stepBudget,
		static_cast<long_t>(PLATFORM_GENERATION_BUDGET_US) * 1000LL, publishedChunk);
}

#if PLATFORM_DSI
// Shared with unload100OldestChunks()'s own generation-drain gate below --
// see that gate's comment for the full real-hardware evidence. This static
// used to be local to unload100OldestChunks() (the once-per-WORLD-TICK
// drain), but serviceFrameGeneration() is a SECOND, independent call site
// for the exact same atomic generation step, invoked once per RENDERED
// FRAME from EntityRenderer's camera/render setup (EntityRenderer.cpp,
// chunkProviderMap->serviceFrameGeneration()) with no real-time throttling
// of its own -- only its own per-call step/time ceilings, which (same as
// the tick-side drain) a single atomic step already blows through, so they
// bound "how many steps in this one call" (always 1 in practice), never
// "how often this call happens". A real-hardware debug.log caught both
// firing in the same visible frame: "generation step (BaseTerrain) ...
// 26838us" immediately followed by "generation step (Caves) ... 141518us"
// with no runTick line between them, then one runTick reporting ~147ms --
// the tick-side and frame-side drains each contributing one atomic step to
// a SINGLE rendered frame, stacking costs neither one's own budget knows
// about. Sharing this timestamp means whichever of the two call sites runs
// first in a given ~50ms window claims it, and the other sees its own gate
// closed -- at most one atomic generation step lands per real tick
// interval, from either source, instead of up to one from each.
// ... and that shared timestamp is now a duty-cycle gate instead of a fixed
// 50ms interval. With every step a single 26-135ms atomic call, 50ms between
// them was the only way to keep a chunk's generation from running back to
// back; now that BaseTerrain is split into ~4ms pieces (ChunkProviderGenerate
// Lite.cpp) a flat 50ms would stretch one chunk's six terrain steps over 300ms
// for no reason. After a call that ran for T, the next may start once
// max(kGenerationMinGapUs, 1.5 * T) has passed: generation uses at most a third
// of the time, small steps follow each other every other frame, and a big
// step (a cave carve) still earns itself a proportionally long pause.
static unsigned long long s_generationNextAllowedUs = 0;
static constexpr unsigned long long kGenerationMinGapUs = 6000;

static bool dsiGenerationGateOpen()
{
	// The slack scheduler (dsiServiceSlackGeneration()) runs generation after
	// the frame is queued, in time the console would spend waiting for the
	// vblank. While it is doing so the tick and the render path leave
	// generation to it -- a 2 ms drain inside a tick is what pushed tick
	// frames past one display period (log 3953964e: 7.4 ms of fixed render +
	// 8.6 ms of tick) -- and only step in for work it has left waiting.
	if (dsiSlackSchedulerServing() && !dsiSlackGenerationStarved())
		return false;
	return PlatformCompat::getMonotonicMicros() >= s_generationNextAllowedUs;
}

// What one step of each generation stage has cost lately (a slowly decaying
// maximum), so the slack pass can tell whether the next step fits what is
// left before the vblank. Keyed on the stage-name pointer; the first step of
// a new task is kept apart (no stage to ask yet).
namespace
{
struct DsiStageCost { const char *name; unsigned us; };
DsiStageCost g_dsiStageCost[12];
unsigned g_dsiNewTaskCostUs = 7000;

unsigned dsiStageCostUs(const char *name)
{
	for (const DsiStageCost &entry : g_dsiStageCost)
	{
		if (entry.name == name)
			return entry.us;
		if (entry.name == nullptr)
			break;
	}
	return 3000;
}

void dsiNoteStageCost(const char *name, unsigned us)
{
	for (DsiStageCost &entry : g_dsiStageCost)
	{
		if (entry.name == nullptr)
		{
			entry.name = name;
			entry.us = us;
			return;
		}
		if (entry.name == name)
		{
			const unsigned decayed = entry.us - (entry.us >> 4);
			entry.us = us > decayed ? us : decayed;
			return;
		}
	}
}
}

bool ChunkProvider::dsiServiceSlackPopulate(long_t budgetUs, int_t nearChunks)
{
#if PLATFORM_DEFERRED_POPULATE && PLATFORM_POPULATE_CHUNKS_PER_TICK > 0
	// Log 8fd94995 / user report: chunks showed bare terrain for seconds and
	// then their trees and snow. Decoration only ran in the tick, at most
	// 4 ms there and less while terrain was being published, while the slack
	// went to generating the next ring. A chunk that is ready and on screen
	// now comes first: same decoration, only sooner.
	if (populateQueue.empty() || budgetUs < 2000 || !generationCenterInitialized)
		return false;
	std::size_t pick = 0;
	if (!populateMidChunk)
	{
		long_t bestDistance = -1;
		for (std::size_t q = 0; q < populateQueue.size(); ++q)
		{
			const int_t qx = populateQueue[q].first, qz = populateQueue[q].second;
			const long_t dx = qx - curChunkX, dz = qz - curChunkZ;
			if (dx > nearChunks || dx < -nearChunks || dz > nearChunks || dz < -nearChunks)
				continue;
			if (!canPopulateChunk(qx, qz))
				continue;
			const long_t distance = dx * dx + dz * dz;
			if (bestDistance < 0 || distance < bestDistance)
			{
				bestDistance = distance;
				pick = q;
			}
		}
		if (bestDistance < 0)
			return false;
		if (pick != 0)
			std::swap(populateQueue[0], populateQueue[pick]);
	}
	const std::pair<int_t, int_t> coord = populateQueue.front();
	const std::uint64_t key = chunkKey(coord.first, coord.second);
	if (!canPopulateChunk(coord.first, coord.second))
	{
		populateQueue.pop_front();
		populateQueued.erase(key);
		populateMidChunk = false;
		return false;
	}
	const long_t deadlineNs = System::nanoTime() + (long_t)budgetUs * 1000LL;
	int_t stepsRun = 0;
	const bool complete = populateDeferredBatch(coord.first, coord.second, 1 << 20, deadlineNs, stepsRun);
	populateMidChunk = !complete;
	if (complete)
	{
		populateQueue.pop_front();
		populateQueued.erase(key);
	}
	return stepsRun > 0;
#else
	(void)budgetUs;
	(void)nearChunks;
	return false;
#endif
}

bool ChunkProvider::dsiServiceSlackGeneration(long_t budgetUs, long_t softLimitUs, bool &pending)
{
	pending = false;
	IncrementalGenerator *generator = incrementalGenerator();
	if (generator == nullptr)
		return false;
	bool ran = false;
	const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
	for (;;)
	{
		const bool hasTask = generator->hasGenerationTask();
		if (!hasTask && generationQueue.empty())
			break;
		const unsigned long long nowUs = PlatformCompat::getMonotonicMicros();
		const long_t leftUs = budgetUs - static_cast<long_t>(nowUs - startUs);
		if (ran && static_cast<long_t>(nowUs - startUs) >= softLimitUs)
		{
			pending = true;
			break;
		}
		const char *stage = hasTask ? generator->generationTaskStageName() : nullptr;
		const unsigned expectUs = hasTask ? dsiStageCostUs(stage) : g_dsiNewTaskCostUs;
		if (leftUs < static_cast<long_t>(expectUs) + static_cast<long_t>(expectUs >> 3))
		{
			pending = true;
			break;
		}
		bool publishedChunk = false;
		const bool worked = drainPendingGeneration(1, 1000000000LL, publishedChunk);
		// (Clamped: a step that happened to write a log line took an SD stall
		// with it, which says nothing about the stage.)
		unsigned usedUs = static_cast<unsigned>(PlatformCompat::getMonotonicMicros() - nowUs);
		if (usedUs > 12000u)
			usedUs = 12000u;
		if (hasTask)
			dsiNoteStageCost(stage, usedUs);
		else
		{
			const unsigned decayed = g_dsiNewTaskCostUs - (g_dsiNewTaskCostUs >> 4);
			g_dsiNewTaskCostUs = usedUs > decayed ? usedUs : decayed;
		}
		if (!worked)
		{
			pending = generator->hasGenerationTask() || !generationQueue.empty();
			break;
		}
		ran = true;
	}
	return ran;
}

static void dsiGenerationGateClose(unsigned long long startUs)
{
	const unsigned long long endUs = PlatformCompat::getMonotonicMicros();
	const unsigned long long usedUs = endUs - startUs;
	// 2T -> 1.5T and an 8 -> 6ms floor: log 675115d2 -- chunks still load slowly
	// (the player waits at the edge of the loaded area) now that the steps are
	// small enough (terrain ~4ms, caves ~6ms) not to be seen as hitches. Generation
	// takes up to 40% of the time instead of a third.
	const unsigned long long gapUs = usedUs * 3 / 2;
	s_generationNextAllowedUs = endUs + (gapUs > kGenerationMinGapUs ? gapUs : kGenerationMinGapUs);
}
#endif

void ChunkProvider::serviceFrameGeneration()
{
	if (PLATFORM_GENERATION_STEPS_PER_FRAME <= 0)
		return;
	bool publishedChunk = false;
#if PLATFORM_DSI
	if (!dsiGenerationGateOpen())
		return;
	const unsigned long long frameGenStartUs = PlatformCompat::getMonotonicMicros();
#endif
	drainPendingGeneration(PLATFORM_GENERATION_STEPS_PER_FRAME,
		static_cast<long_t>(PLATFORM_GENERATION_FRAME_BUDGET_US) * 1000LL, publishedChunk);
#if PLATFORM_DSI
	dsiGenerationGateClose(frameGenStartUs);
#endif
}

#if PLATFORM_DSI
void ChunkProvider::serviceWarmupGeneration()
{
	// Deliberately does NOT share serviceFrameGeneration()'s generation gate (dsiGenerationGateOpen())
	// gate. That gate assumes calls arrive roughly once per rendered frame
	// (~16-33ms apart); Minecraft.cpp's changeWorld() warmup loop instead
	// calls this once per iteration of a tight spin with no frame pacing at
	// all, so the gate's 50ms floor -- backed by System::currentTimeMillis(),
	// which java/System.cpp's own comment already documents as DSi hardware-
	// tick-backed and capable of sitting "stuck for a stretch of real time
	// and then jumping" -- does not degrade gracefully to "roughly one step
	// per 50ms" here the way it does for a real frame cadence. It degrades to
	// however long the clock happens to sit stuck, with the spin loop burning
	// the warmup deadline doing nothing in between. Real-hardware regression
	// this caused: sharing the gate with the warmup loop dropped a 2500ms-
	// deadline debug.log's "built 0/18 sections" + a 6.97s catch-up runTick to
	// an 8000ms-deadline log's "built 3/18 sections" + a 14.47s catch-up
	// runTick -- worse on both counts despite the longer deadline, because
	// the loop could no longer spend its allotted time on steps as fast as
	// each one completed. This twin restores that: same per-call step/time
	// ceiling as serviceFrameGeneration() (a single atomic step already
	// exceeds either), just without an extra real-time floor on top.
	if (PLATFORM_GENERATION_STEPS_PER_FRAME <= 0)
		return;
	bool publishedChunk = false;
	drainPendingGeneration(PLATFORM_GENERATION_STEPS_PER_FRAME,
		static_cast<long_t>(PLATFORM_GENERATION_FRAME_BUDGET_US) * 1000LL, publishedChunk);
}
#endif

IncrementalGenerator *ChunkProvider::incrementalGenerator()
{
	if (!incrementalCacheResolved)
	{
		incrementalCache = dynamic_cast<IncrementalGenerator *>(chunkProvider);
		incrementalCacheResolved = true;
	}
	return incrementalCache;
}

bool ChunkProvider::drainPendingGeneration(int_t stepBudget, long_t budgetNs, bool &publishedChunk)
{
	// publishedChunk reports the subset of the work below that actually adds a
	// chunk to chunkMap, which is a different question from the return value.
	// See the decoration gate in unload100OldestChunks().
	publishedChunk = false;
	if (stepBudget <= 0)
		return false;

	IncrementalGenerator *generator = incrementalGenerator();
	if (generator == nullptr)
		return false;

	bool didWork = false;
	int_t steps = 0;
	// Both slices (tick and frame) come through here, so the shared frame
	// allowance is applied once, in one place.
	PlatformStreamingFrameBudgetScope frameBudgetScope;
	// 32-bit division (budgets are a few ms; 1e9 is "unbounded"): the 64-bit
	// one was a libgcc __aeabi_ldivmod call on every drain.
	{
		const std::int32_t budgetUs32 = budgetNs >= 2000000000LL ? 2000000 : static_cast<std::int32_t>(budgetNs) / 1000;
		budgetNs = PlatformStreamingFrameBudget::clampUs(budgetUs32) * 1000LL;
	}
	const long_t budgetStartNs = budgetNs > 0 ? System::nanoTime() : 0;

	while (steps < stepBudget)
	{
#if PLATFORM_DSI
		MC_ACTIVITY("generating terrain");
		// Open to LAN: keep acknowledging the other console between steps.
		DsiLocalLink::service();
#endif
		if (!generator->hasGenerationTask())
		{
			bool started = false;
			while (!generationQueue.empty())
			{
				auto coordIt = selectNextGenerationCoordinate();
				if (coordIt == generationQueue.end())
					break;
				const std::pair<int_t, int_t> coord = *coordIt;
				generationQueue.erase(coordIt);
				const std::uint64_t key = chunkKey(coord.first, coord.second);
				if (generationQueued.count(key) == 0)
					continue;

				const bool wanted = chunkMap.count(key) == 0
					&& (worldObj == nullptr || worldObj->findingSpawnPoint
						|| canChunkExist(coord.first, coord.second));
				if (!wanted)
				{
					generationQueued.erase(key);
					continue;
				}

				started = generator->beginGenerationTask(coord.first, coord.second);
				if (started)
					break;
				generationQueue.emplace_back(coord);
				return didWork;
			}
			if (!started)
				break;
		}

		const int_t taskX = generator->generationTaskX();
		const int_t taskZ = generator->generationTaskZ();
		const std::uint64_t key = chunkKey(taskX, taskZ);
		bool wanted = chunkMap.count(key) == 0
			&& (worldObj == nullptr || worldObj->findingSpawnPoint || canChunkExist(taskX, taskZ));
		if (!wanted)
		{
			generator->cancelGenerationTask();
			generationQueued.erase(key);
			continue;
		}

#if PLATFORM_DSI
		// Diagnostic only, not a fix: chasing an uninstrumented "worldTick"
		// spike (up to 467ms in a real-hardware log) that TickUpdates()'s own
		// wall-clock budget cannot explain and this session's chunk-unload-
		// save diagnostic (ChunkProvider::unloadChunk()) never fired for in
		// that same log -- ruling out the only two previously-suspected
		// causes. Ps2WorldTuning.h's own PS2_GENERATION_SOURCE_COLUMNS_PER_
		// STEP comment already names the remaining structural gap: the
		// per-call wall-clock budget below (PLATFORM_GENERATION_BUDGET_US)
		// "can only stop the generator BETWEEN steps... a step that is
		// internally atomic sets the floor." Caves/Ravines are sliced by
		// source column, but "one [column] that passes carves a WHOLE
		// TUNNEL" in that one still-atomic step regardless -- cheap enough
		// to not need further attention on PS2's EE, not necessarily on an
		// FPU-less ARM9. One nanoTime() pair around the single call this
		// session's other wall-clock budgets already treat as the smallest
		// unit says definitively whether this is where the spike's time
		// goes, and roughly how much of it, without guessing further.
#if DSI_PERF_LOG
		const long_t dsiStepStartNs = System::nanoTime();
#endif
		// Captured before advanceGenerationTask() runs: the task's stage field
		// is advanced to the NEXT stage once the current one finishes, so this
		// is "which stage just ran", not "which stage runs next".
		const char *dsiStepStageName = generator->generationTaskStageName();
		(void)dsiStepStageName;
#endif
		if (!generator->advanceGenerationTask())
			break;
#if PLATFORM_DSI && DSI_PERF_LOG
		// Per-step stage timing (a 64-bit division and a table walk per step:
		// ~8% of an emulated walk's generation) only when the lines are logged.
		{
			const long_t dsiStepUs = static_cast<std::int32_t>(System::nanoTime() - dsiStepStartNs) / 1000;
			// Per-stage totals, one summary line every 48 steps: which stage a
			// chunk's generation actually spends its time in (the lines below
			// only name the steps over 20 ms, which hides a stage made of many
			// medium ones -- the question log e68b7599 could not answer).
			{
				struct StageTotal { const char *name; unsigned long long us; unsigned steps; unsigned long long maxUs; };
				static StageTotal totals[12];
				static unsigned totalSteps = 0;
				StageTotal *slot = nullptr;
				for (StageTotal &entry : totals)
				{
					if (entry.name == dsiStepStageName || entry.name == nullptr)
					{
						slot = &entry;
						break;
					}
				}
				if (slot != nullptr)
				{
					slot->name = dsiStepStageName;
					slot->us += static_cast<unsigned long long>(dsiStepUs);
					++slot->steps;
					if (static_cast<unsigned long long>(dsiStepUs) > slot->maxUs)
						slot->maxUs = static_cast<unsigned long long>(dsiStepUs);
				}
				if (++totalSteps >= 768)
				{
					// static: keeps ~700 bytes off the 16KB DTCM stack on this path.
					static char text[704];
					int len = 0;
					text[0] = '\0';
					for (StageTotal &entry : totals)
					{
						if (entry.name == nullptr || len >= static_cast<int>(sizeof(text)) - 48)
							continue;
						len += std::snprintf(text + len, sizeof(text) - static_cast<std::size_t>(len), " %s=%lluus/%u(max %llu)",
							entry.name, entry.us, entry.steps, entry.maxUs);
						entry = StageTotal{};
					}
					if (len < static_cast<int>(sizeof(text)) - 200)
					{
						len += static_cast<int>(platformDecorWorkTakeSummary(text + len, sizeof(text) - static_cast<std::size_t>(len)));
						if (len < static_cast<int>(sizeof(text)) - 100)
							len += static_cast<int>(dsiTakeChunkBuildBreakdown(text + len, sizeof(text) - static_cast<std::size_t>(len)));
					}
					MC_LOG_INFO("dsi.perf", "generation stages (768 steps):%s\n", text);
					totalSteps = 0;
				}
			}
			if (dsiStepUs >= 20000)
				MC_LOG_INFO("dsi.perf", "generation step (%s) at %d,%d took %lldus\n",
					dsiStepStageName, (int)taskX, (int)taskZ, (long long)dsiStepUs);
		}
#endif
		didWork = true;
		++steps;

		Chunk *completed = generator->takeGeneratedChunk();
		if (completed != nullptr)
		{
			generationQueued.erase(key);
			const bool stillWanted = chunkMap.count(key) == 0
				&& (worldObj == nullptr || worldObj->findingSpawnPoint || canChunkExist(taskX, taskZ));
			if (stillWanted)
			{
				publishPreparedChunk(taskX, taskZ, completed);
				publishedChunk = true;
			}
			else
			{
				delete completed;
			}
		}

		if (budgetNs > 0 && System::nanoTime() - budgetStartNs >= budgetNs)
			break;
	}
	return didWork;
}


bool ChunkProvider::isChunkGenerationPending(int_t i, int_t j) const
{
	return generationQueued.count(chunkKey(i, j)) != 0;
}
#endif

Chunk *ChunkProvider::provideChunk(int_t i, int_t j)
{
#if PLATFORM_BOUNDED_WORLD && !PLATFORM_ENTITY_CHUNK_RETENTION
	// Same chunk as last time and nothing canChunkExist() reads has changed since
	// it passed: skip the check (this runs for every block read an entity makes).
	// The last chunk, or one of its neighbours, checked under this same window
	// and still loaded (see hotCache).
	if (Chunk *cached = cachedChunk(i, j))
		return cached;
#endif
#if PLATFORM_BOUNDED_WORLD
	if (worldObj != nullptr && !worldObj->findingSpawnPoint && !canChunkExist(i, j))
		return blankChunk;
#endif
	// Fast path: same chunk as the previous lookup. Skips the chunkMap hash
	// lookup entirely and, same as before, does not bother updating the access
	// timestamp here -- a chunk only reached through this path is the one the
	// player is standing in, always inside the unload radius regardless of how
	// stale lastAccessTick is. Last-access tracking lives on the Chunk itself
	// now (see Chunk::lastAccessTick), not a side map keyed by chunk coordinate.
	if (lastChunk != nullptr && i == lastChunkX && j == lastChunkZ)
		return lastChunk;

	if (Chunk *front = frontLookup(i, j))
	{
		front->lastAccessTick = currentWorldTime();
		if (front != blankChunk)
		{
			lastChunk  = front;
			lastChunkWindowEpoch = chunkWindowCheckedEpoch();
			lastChunkX = i;
			lastChunkZ = j;
			hotStore(i, j, front);
		}
		return front;
	}

	const std::uint64_t key = chunkKey(i, j);
	auto it = chunkMap.find(key);
	if (it == chunkMap.end())
	{
#if PLATFORM_DSI
		// See reclaimPendingSave()'s own comment: a chunk whose deferred
		// unload-save has not landed yet is not in chunkMap, but it is also
		// not gone -- hand the same live object back instead of regenerating
		// or reloading the last-saved (pre-edit) copy from disk underneath
		// the write this queue still owes it.
		if (Chunk *reclaimed = reclaimPendingSave(key))
			return reclaimed;
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION && PLATFORM_PC_LEGACY
		if (worldObj == nullptr || !worldObj->findingSpawnPoint)
		{
			long_t dcx = static_cast<long_t>(i) - static_cast<long_t>(curChunkX);
			long_t dcz = static_cast<long_t>(j) - static_cast<long_t>(curChunkZ);
			if (dcx < 0) dcx = -dcx;
			if (dcz < 0) dcz = -dcz;
			const long_t cheb = dcx > dcz ? dcx : dcz;
			const bool critical = cheb <= PLATFORM_GENERATE_SYNC_RADIUS;
			if (!critical && asyncGenerationScheduler != nullptr && asyncGenerationScheduler->active())
			{
				const ChunkRequestStatus requestStatus = requestChunkDetailed(i, j);
				if (requestStatus == ChunkRequestStatus::Accepted ||
					requestStatus == ChunkRequestStatus::AlreadyQueued ||
					requestStatus == ChunkRequestStatus::QueueFull)
					return blankChunk;
			}
		}
#endif
#if PLATFORM_BOUNDED_WORLD && PLATFORM_GENERATE_CHUNKS_PER_TICK > 0
		if (worldObj == nullptr || !worldObj->findingSpawnPoint)
		{
			long_t dcx = static_cast<long_t>(i) - static_cast<long_t>(curChunkX);
			long_t dcz = static_cast<long_t>(j) - static_cast<long_t>(curChunkZ);
			if (dcx < 0) dcx = -dcx;
			if (dcz < 0) dcz = -dcz;
			const long_t cheb = dcx > dcz ? dcx : dcz;
			bool critical = cheb <= PLATFORM_GENERATE_SYNC_RADIUS;
#if PLATFORM_ENTITY_CHUNK_RETENTION
			critical = critical || (worldObj != nullptr && worldObj->isChunkRequiredByRetainedEntity(i, j));
#endif
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
			IncrementalGenerator *incGen = incrementalGenerator();
			if (incGen != nullptr)
			{
				if (critical)
				{
					cancelQueuedGeneration(i, j);
				}
				else
				{
					if (generationQueued.count(key) != 0)
						return blankChunk;
					return prepareChunkInternal(i, j, true);
				}
			}
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION
			// Non-critical terrain can be queued on a low-priority generation service.
			// Minecraft keeps rendering the current frame until the completed chunk is
			// published on a later tick.
			if (!critical && asyncGenerationScheduler != nullptr && asyncGenerationScheduler->active())
			{
				const ChunkRequestStatus requestStatus = requestChunkDetailed(i, j);
				if (requestStatus == ChunkRequestStatus::Accepted ||
					requestStatus == ChunkRequestStatus::AlreadyQueued)
					return blankChunk;
			}
#endif
			if (!critical && genChunksThisTick >= PLATFORM_GENERATE_CHUNKS_PER_TICK)
				return blankChunk;
			genChunksThisTick++;
		}
#endif
#if PLATFORM_DSI
		// Diagnostic only, not a fix: this is the synchronous, atomic, non-
		// incremental fallback -- prepareChunk() can run a whole chunk's
		// generation (or disk load) in one uninterruptible call, same cost
		// class as the pre-incremental-generation code path, completely
		// outside the generationTask/drainPendingGeneration budget that the
		// catch-up-tick throttle (unload100OldestChunks()'s own comment)
		// already covers. Reached whenever the caller needs this chunk RIGHT
		// NOW -- PLATFORM_GENERATE_SYNC_RADIUS's "critical" exemption above
		// for the player's own chunk, or (PLATFORM_BOUNDED_WORLD off, or
		// PLATFORM_INCREMENTAL_CHUNK_GENERATION's own branch not taken) a
		// platform/config combination that never defers at all. Suspected
		// contributor to multi-second stalls right after a fresh world load
		// that the generation-step diagnostic doesn't explain (no matching
		// "generation step" line nearby) -- this measures whether that
		// suspicion is correct and how expensive it actually is.
		const long_t dsiSyncProvideStartNs = System::nanoTime();
#endif
		Chunk *dsiSyncProvideResult = prepareChunk(i, j);
#if PLATFORM_DSI
		{
			const long_t dsiSyncProvideUs = (System::nanoTime() - dsiSyncProvideStartNs) / 1000;
			if (dsiSyncProvideUs >= 20000)
				MC_LOG_INFO("dsi", "synchronous provideChunk at %d,%d took %lldus\n",
					(int)i, (int)j, (long long)dsiSyncProvideUs);
		}
#endif
		return dsiSyncProvideResult;
	}

	if (it->second != nullptr)
		it->second->lastAccessTick = currentWorldTime();
	if (it->second != nullptr && it->second != blankChunk)
	{
		lastChunk  = it->second;
		lastChunkWindowEpoch = chunkWindowCheckedEpoch();
		lastChunkX = i;
		lastChunkZ = j;
		hotStore(i, j, it->second);
	}
	frontStore(i, j, it->second);
	return it->second;
}

Chunk *ChunkProvider::loadChunkFromFile(int_t i, int_t j, bool &readFailed)
{
	readFailed = false;
	lastLoadOutOfMemory = false;
	if (chunkLoader == nullptr) return nullptr;
	try
	{
		ChunkLoadStatus status = ChunkLoadStatus::Missing;
		Chunk *chunk = chunkLoader->loadChunk(worldObj, i, j, &status);
		readFailed = status == ChunkLoadStatus::ReadError;
		lastLoadOutOfMemory = status == ChunkLoadStatus::OutOfMemory;
		if (chunk != nullptr)
			chunk->lastSaveTime = worldObj->getWorldTime();
		return chunk;
	}
	catch (const std::bad_alloc &)
	{
		lastLoadOutOfMemory = true;
		MC_LOG_WARN("chunk", "ChunkProvider::loadChunkFromFile - out of memory at %d,%d, retried later\n", i, j);
		return nullptr;
	}
	catch (...)
	{
		readFailed = true;
		MC_LOG_ERROR("chunk", "ChunkProvider::loadChunkFromFile - exception loading %d,%d\n", i, j);
	}
	return nullptr;
}

void ChunkProvider::saveExtraChunkData(Chunk *chunk)
{
	if (chunkLoader == nullptr || chunk == nullptr || chunk == blankChunk) return;
	try
	{
		chunkLoader->saveExtraChunkData(worldObj, chunk);
	}
	catch (...)
	{
		MC_LOG_ERROR("chunk", "ChunkProvider::saveExtraChunkData - exception\n");
	}
}

void ChunkProvider::saveChunkToFile(Chunk *chunk)
{
	if (chunkLoader == nullptr || chunk == nullptr || chunk == blankChunk) return;
	try
	{
		chunk->lastSaveTime = worldObj->getWorldTime();
		chunkLoader->saveChunk(worldObj, chunk);
	}
	catch (...)
	{
		MC_LOG_ERROR("chunk", "ChunkProvider::saveChunkToFile - exception\n");
	}
}

void ChunkProvider::unloadChunk(std::uint64_t key, Chunk *chunk)
{
	(void)key; // no longer needed: last-access tracking moved onto Chunk itself
	if (chunk == nullptr || chunk == blankChunk)
		return;

	// Drop the single-entry cache if it points at the chunk being freed.
	if (lastChunk == chunk)
		lastChunk = nullptr;
	for (HotEntry &entry : hotCache)
		if (entry.chunk == chunk)
			entry.chunk = nullptr;

#if PLATFORM_SAVE_RUNTIME_CHUNK_EDITS_ON_UNLOAD
	// PS2 serializes only gameplay-edited chunks here. Generated/lighting-only
	// dirtiness stays memory-only so walking does not create continuous writes.
	if (!chunk->neverSave && chunk->isRuntimeSaveRequired())
	{
#if PLATFORM_PROFILE_STREAMING
		const long_t unloadSaveStartNs = System::nanoTime();
#endif
#if PLATFORM_DSI
		// Real-hardware evidence (the diagnostic right below this comment,
		// added to measure exactly this call): this synchronous NBT-serialize
		// -plus-SD-write averaged 262ms and peaked at 805ms across a real
		// exploration session, with up to three landing back-to-back in one
		// tick during an emergency chunk-unload burst (ChunkMemoryPolicy's
		// PLATFORM_EMERGENCY_CHUNK_UNLOADS_PER_TICK) -- 2.2 seconds of
		// straight blocking in one observed case. Region-file fragmentation
		// was ruled out (a freshly-created world showed the same cost).
		// Deferring the write itself (below) rather than lowering the
		// emergency limit keeps that limit's actual job -- bounding how many
		// chunks sit fully resident in chunkMap/chunkList -- intact.
		//
		// Deliberately NOT calling chunk->onChunkUnload() here before queuing
		// it, unlike the old inline save below -- that call deletes the
		// chunk's own TileEntity objects (chests, furnaces, ...), and the
		// vanilla order was always save-first-then-unload specifically so
		// their NBT gets written before they are destroyed. Queuing the
		// now-detached-from-chunkMap Chunk* as-is keeps that same order, just
		// with "later" instead of "immediately" between the two; onChunkUnload()
		// runs in drainPendingSaves()/flushPendingSaves(), right after the
		// deferred save actually happens, same relative order as before.
		//
		// The caller (unload100OldestChunks()) erases this chunk from
		// chunkMap/chunkList unconditionally right after this function
		// returns, exactly as it always did -- so if the player walks back
		// into this exact position before the queued save lands, provideChunk()
		// /getChunkIfExists() would otherwise find nothing and reload the
		// last-saved (pre-edit) copy from disk, racing the pending write and
		// silently losing whichever edit loses that race. reclaimPendingSave()
		// (called from both of those on a chunkMap miss) checks this queue
		// first and hands the same still-live Chunk* back instead, which
		// cancels the now-unnecessary deferred save by construction (the
		// reclaimed chunk simply unloads and re-queues normally, next time,
		// if it is still dirty then).
		chunk->pendingSaveQueuedTick = currentWorldTime();
		pendingSaveQueue.push_back(chunk);
		// Absolute cap, not expected to matter in practice (see
		// drainPendingSaves()'s own per-tick rate vs. how rarely a dirty
		// chunk unloads in the real-hardware logs this was measured against):
		// if something pathological ever outpaces the drain, fall back to the
		// old inline cost for the overflow rather than let queued Chunk
		// objects grow the heap without bound.
		constexpr std::size_t PENDING_SAVE_QUEUE_HARD_CAP = 16;
		while (pendingSaveQueue.size() > PENDING_SAVE_QUEUE_HARD_CAP)
		{
			Chunk *overflow = pendingSaveQueue.front();
			pendingSaveQueue.pop_front();
			saveChunkToFile(overflow);
			overflow->isModified = false;
			overflow->clearRuntimeSaveRequired();
			saveExtraChunkData(overflow);
			overflow->onChunkUnload();
			delete overflow;
		}
		return;
#else
		saveChunkToFile(chunk);
		chunk->isModified = false;
		chunk->clearRuntimeSaveRequired();
		saveExtraChunkData(chunk);
#if PLATFORM_PROFILE_STREAMING
		platformProfileUnloadSave(System::nanoTime() - unloadSaveStartNs);
#endif
#endif
	}
#elif !PLATFORM_CONSOLE_LOW
	// Unloading must not force a disk write for clean chunks. The v10 cache
	// optimization saved every chunk on eviction, which caused heavy IO spikes
	// while walking. Save only chunks that Java would consider dirty/stale.
	if (!chunk->neverSave && chunk->needsSaving(false))
	{
#if PLATFORM_PROFILE_STREAMING
		const long_t unloadSaveStartNs = System::nanoTime();
#endif
		saveChunkToFile(chunk);
		chunk->isModified = false;
		chunk->clearRuntimeSaveRequired();
		saveExtraChunkData(chunk);
#if PLATFORM_PROFILE_STREAMING
		platformProfileUnloadSave(System::nanoTime() - unloadSaveStartNs);
#endif
	}
#endif

	chunk->onChunkUnload();
	delete chunk;
}

#if PLATFORM_DSI
void ChunkProvider::formatMemDiag(char *out, std::size_t size) const
{
	// Bytes the loaded chunks' sections hold, by array: what a RAM cut on
	// chunk storage has to go after.
	std::size_t sections = 0, idBytes = 0, metaBytes = 0, blockLightBytes = 0, skyLightBytes = 0, uniformArrays = 0;
	std::size_t uniformIds = 0, smallPalette = 0, plainIds = 0, packedSections = 0;
	std::size_t packedByWidth[5] = {}; // packed sections at 0, 1, 2, 3, 4 bits a block
	for (const Chunk *chunk : chunkList)
	{
		if (chunk == nullptr)
			continue;
		for (int_t sy = 0; sy < Chunk::SECTION_COUNT; ++sy)
		{
			const ExtendedBlockStorage *section = chunk->sectionAt(sy);
			if (section == nullptr)
				continue;
			++sections;
#if defined(DSI_NTR_BUILD)
			if (section->isPacked())
			{
				const std::size_t b = section->packedIdBytes();
				idBytes += b;
				++packedSections;
				++packedByWidth[b == 0 ? 0 : b <= 512 ? 1 : b <= 1024 ? 2 : b <= 1536 ? 3 : 4];
			}
			else
#endif
			idBytes += section->func_48692_g().capacity();
			if (const byte_t *ids = section->plainBlockIds())
			{
				// What compressing the id array could win: sections of one id, and
				// of at most 16 ids (a 4-bit palette halves them).
				++plainIds;
				std::uint32_t seen[8] = {};
				unsigned distinct = 0;
				for (int_t i = 0; i < ExtendedBlockStorage::BLOCK_COUNT && distinct <= 16; ++i)
				{
					const unsigned id = ids[i];
					if (!(seen[id >> 5] & (1u << (id & 31))))
					{
						seen[id >> 5] |= 1u << (id & 31);
						++distinct;
					}
				}
				if (distinct == 1)
					++uniformIds;
				else if (distinct <= 16)
					++smallPalette;
			}
			const NibbleArray &meta = section->func_48697_j();
			const NibbleArray &blockLight = section->getBlocklightArray();
			const NibbleArray &skyLight = section->getSkylightArray();
			metaBytes += meta.data.capacity() + meta.twoBits.capacity();
			blockLightBytes += blockLight.data.capacity();
			skyLightBytes += skyLight.data.capacity();
			uniformArrays += (meta.isUniform() ? 1u : 0u) + (blockLight.isUniform() ? 1u : 0u) + (skyLight.isUniform() ? 1u : 0u);
		}
	}
	std::snprintf(out, size, "chunkMap=%u list=%u saveQ=%u loadQ=%u popQ=%u genQ=%u dropped=%u sections=%u ids=%uKB meta=%uKB blight=%uKB sky=%uKB uniform=%u idUniform=%u idPal16=%u idPlain=%u idPacked=%u(b0=%u b1=%u b2=%u b3=%u b4=%u) idPackFail=%u",
		(unsigned)chunkMap.size(), (unsigned)chunkList.size(), (unsigned)pendingSaveQueue.size(),
		(unsigned)loadQueue.size(), (unsigned)populateQueue.size(), (unsigned)generationQueue.size(),
		(unsigned)droppedChunksSet.size(), (unsigned)sections, (unsigned)(idBytes / 1024u),
		(unsigned)(metaBytes / 1024u), (unsigned)(blockLightBytes / 1024u), (unsigned)(skyLightBytes / 1024u),
		(unsigned)uniformArrays, (unsigned)uniformIds, (unsigned)smallPalette, (unsigned)plainIds, (unsigned)packedSections,
		(unsigned)packedByWidth[0], (unsigned)packedByWidth[1], (unsigned)packedByWidth[2], (unsigned)packedByWidth[3], (unsigned)packedByWidth[4],
#if defined(DSI_NTR_BUILD)
		(unsigned)ExtendedBlockStorage::s_packFailures
#else
		0u
#endif
		);
}

// Writes out at most `budget` queued chunks (same 1/tick this platform
// already ran unload-saves at before they were deferred -- see
// PLATFORM_MAX_CHUNK_UNLOADS_PER_TICK -- so this does not raise the SD
// commit rate, only decouples it from the exact tick a dirty chunk crossed
// the unload radius). Called once per tick from unload100OldestChunks()
// regardless of whether that tick unloaded anything new, so a backlog from
// an emergency burst keeps draining on quiet ticks too.
void ChunkProvider::drainPendingSaves(int_t budget)
{
	// Sliced path: McRegionChunkLoader::beginSlicedSave()/continueSlicedSave()
	// spread one chunk's zlib deflate across however many of these calls it
	// takes (each already gated to roughly once per real 50ms by the caller
	// below), instead of the single atomic saveChunkToFile() call measured
	// 100-700ms+ for one chunk on real hardware. See that method's own
	// comment for why only the compression loop needs slicing -- NBT
	// building and the final sector write both stay single atomic steps.
	IDsiSlicedChunkSaver *mcLoader = dynamic_cast<IDsiSlicedChunkSaver *>(chunkLoader);
	//
	// Through IDsiSlicedChunkSaver, not a McRegionChunkLoader cast: this
	// platform's worlds are Anvil, so that cast always failed and every unload
	// save took the whole-chunk fallback below (DsiSlicedChunkSaver.h has the
	// real-hardware evidence). The same goes for flushPendingSaves() and
	// reclaimPendingSave() below.
	if (mcLoader == nullptr)
	{
		// No sliced saver for this loader (defensive only -- McRegion and
		// Anvil both implement it): fall back to the old whole-chunk save
		// rather than do nothing.
		for (int_t i = 0; i < budget && !pendingSaveQueue.empty(); ++i)
		{
			Chunk *chunk = pendingSaveQueue.front();
			pendingSaveQueue.pop_front();
			saveChunkToFile(chunk);
			chunk->isModified = false;
			chunk->clearRuntimeSaveRequired();
			saveExtraChunkData(chunk);
			chunk->onChunkUnload();
			delete chunk;
		}
		return;
	}

	static long_t s_sliceStartNs = 0;
	static int_t s_sliceCalls = 0;
	if (!mcLoader->hasSlicedSaveTask())
	{
		if (pendingSaveQueue.empty())
			return;
		Chunk *chunk = pendingSaveQueue.front();
		// A chunk that has just left the loaded set is often wanted again within
		// a second or two (the edge of the loaded area while exploring, villagers
		// walking across a chunk border), and beginSlicedSave() builds the whole
		// NBT tree in one piece -- ~24 ms for a village chunk -- only for
		// reclaimPendingSave() to throw the work away. Give a short queue a couple
		// of seconds before starting; a long one drains at once.
		constexpr long_t kSaveStartDelayTicks = 40;
		if (pendingSaveQueue.size() <= 4 &&
			JavaArithmetic::longSub(currentWorldTime(), chunk->pendingSaveQueuedTick) < kSaveStartDelayTicks)
			return;
		pendingSaveQueue.pop_front();
#if defined(DSI_NTR_BUILD)
		{
			// A save writes its NBT piece by piece (AnvilChunkLoader::beginSlicedSave): it
			// needs ~12-20 KB in one block. If even that is not there, put the chunk back and
			// try again later (up to 8 waiting) instead of losing it.
			void *a = std::malloc(20u * 1024u);
			const bool roomForSave = a != nullptr;
			std::free(a);
			if (!roomForSave && pendingSaveQueue.size() < 8)
			{
				chunk->pendingSaveQueuedTick = currentWorldTime();
				pendingSaveQueue.push_back(chunk);
				return;
			}
		}
#endif
		if (!mcLoader->beginSlicedSave(worldObj, chunk))
		{
			// NBT build/serialize itself failed (not compression) -- fall
			// back to the old whole-chunk path for just this one chunk
			// rather than lose the edit.
			saveChunkToFile(chunk);
			chunk->isModified = false;
			chunk->clearRuntimeSaveRequired();
			saveExtraChunkData(chunk);
			chunk->onChunkUnload();
			delete chunk;
			return;
		}
		s_sliceStartNs = System::nanoTime();
		s_sliceCalls = 0;
	}

	++s_sliceCalls;
	if (!mcLoader->continueSlicedSave(PLATFORM_CHUNK_SAVE_SLICE_US))
		return; // more compression left; next gated call picks up where this left off

	Chunk *chunk = mcLoader->takeSlicedSaveChunk();
	if (chunk == nullptr)
		return;
	chunk->isModified = false;
	chunk->clearRuntimeSaveRequired();
	saveExtraChunkData(chunk);
	chunk->onChunkUnload();
	delete chunk;
}

// Load-side mirror of drainPendingSaves() above: McRegionChunkLoader::
// beginSlicedLoad()/continueSlicedLoad() spread one chunk's zlib inflate
// across however many of these calls it takes (gated by the caller below to
// roughly once per real 50ms, same as the save side), instead of the single
// atomic loadChunkFromFile() call this replaces for any chunk whose
// region-file entry exists. publishedChunk reports whether this call added a
// chunk to chunkMap, mirroring drainPendingGeneration()'s own out-param (see
// its comment on the deferred-populate decoration gate in
// unload100OldestChunks() -- the same distinction applies here).
void ChunkProvider::drainPendingLoads(int_t budget, bool &publishedChunk)
{
	publishedChunk = false;
	McRegionChunkLoader *mcLoader = dynamic_cast<McRegionChunkLoader *>(chunkLoader);
	if (mcLoader == nullptr)
	{
		// Not McRegion (shouldn't happen on this platform -- defensive only):
		// fall back to loading synchronously rather than leave coordinates
		// stuck in the queue forever.
		for (int_t i = 0; i < budget && !loadQueue.empty(); ++i)
		{
			const std::pair<int_t, int_t> coord = loadQueue.front();
			loadQueue.pop_front();
			loadQueued.erase(chunkKey(coord.first, coord.second));
			if (chunkMap.count(chunkKey(coord.first, coord.second)) != 0)
				continue;
			prepareChunkInternal(coord.first, coord.second, false);
			publishedChunk = true;
		}
		return;
	}

	static long_t s_sliceStartNs = 0;
	static int_t s_sliceCalls = 0;
	if (!mcLoader->hasSlicedLoadTask())
	{
		bool started = false;
		while (!loadQueue.empty())
		{
			const std::pair<int_t, int_t> coord = loadQueue.front();
			loadQueue.pop_front();
			const std::uint64_t key = chunkKey(coord.first, coord.second);
			loadQueued.erase(key);

			// Re-check "still wanted" before spending any inflate work on it --
			// the player may have moved away, or the chunk may have been
			// published some other way (e.g. reclaimed from a pending save),
			// since this coordinate was queued. Same check
			// drainPendingGeneration() runs before starting a generation task.
			const bool wanted = chunkMap.count(key) == 0
				&& (worldObj == nullptr || worldObj->findingSpawnPoint
					|| canChunkExist(coord.first, coord.second));
			if (!wanted)
				continue;

			if (mcLoader->beginSlicedLoad(coord.first, coord.second))
			{
				started = true;
				break;
			}

			// Region entry vanished/corrupted between enqueue and now (rare
			// race, e.g. the region file was rewritten by a save in between):
			// fall back to the normal synchronous path for just this one
			// coordinate, same generate-or-blank outcome prepareChunkInternal()
			// would have produced had it never been deferred.
			prepareChunkInternal(coord.first, coord.second, false);
			publishedChunk = true;
		}
		if (!started)
			return;

		s_sliceStartNs = System::nanoTime();
		s_sliceCalls = 0;
	}

	++s_sliceCalls;
	if (!mcLoader->continueSlicedLoad(PLATFORM_CHUNK_LOAD_SLICE_US))
		return; // more inflate left; next gated call picks up where this left off

	const int_t loadedX = mcLoader->slicedLoadTaskX();
	const int_t loadedZ = mcLoader->slicedLoadTaskZ();
	const std::uint64_t key = chunkKey(loadedX, loadedZ);

	ChunkLoadStatus loadStatus = ChunkLoadStatus::Missing;
	Chunk *chunk = mcLoader->takeSlicedLoadChunk(worldObj, &loadStatus);

	const bool stillWanted = chunkMap.count(key) == 0
		&& (worldObj == nullptr || worldObj->findingSpawnPoint || canChunkExist(loadedX, loadedZ));

	if (chunk != nullptr)
	{
		if (!stillWanted)
		{
			delete chunk;
			return;
		}
		chunk->lastSaveTime = worldObj->getWorldTime();
		MC_LOG_INFO("dsi", "deferred chunk load at %d,%d took %lldus over %d slice(s) (queue depth now %u)\n",
			(int)loadedX, (int)loadedZ,
			(long long)((System::nanoTime() - s_sliceStartNs) / 1000), (int)s_sliceCalls,
			(unsigned)loadQueue.size());
		publishPreparedChunk(loadedX, loadedZ, chunk);
		publishedChunk = true;
		return;
	}

	// hasChunkOnDisk() was true when this was queued, so a null chunk here
	// means the region entry was corrupt/truncated by the time it was read --
	// the same outcome prepareChunkInternal()'s own readFailed branch caches
	// as blankChunk so the position is not retried every tick, not "chunk
	// never existed" (that case can't reach this function: see
	// prepareChunkInternal()'s hasChunkOnDisk() gate on enqueue).
	if (stillWanted && loadStatus == ChunkLoadStatus::ReadError)
	{
		MC_LOG_ERROR("chunk", "ChunkProvider: refusing to regenerate unreadable chunk %d,%d (deferred load)\n",
			(int)loadedX, (int)loadedZ);
		publishPreparedChunk(loadedX, loadedZ, blankChunk);
		publishedChunk = true;
	}
}

// Full/exit saves (World::saveChunks(true, ...), the "Saving world" screen)
// walk chunkList for dirty chunks -- but a chunk in this queue was already
// removed from chunkList the moment it was queued, so without this it would
// be silently skipped and the pending edit lost on quit. Called
// unconditionally at the top of ChunkProvider::saveChunks() regardless of
// the full/autosave flag, and again from the destructor as a last-resort net
// if the provider is torn down some other way.
void ChunkProvider::flushPendingSaves()
{
	// Finish an in-flight sliced save right now rather than lose it or leave
	// a half-written deflate stream hanging -- "done right now" is already
	// the expected cost of a full/exit save (the "Saving world" screen).
	if (IDsiSlicedChunkSaver *mcLoader = dynamic_cast<IDsiSlicedChunkSaver *>(chunkLoader))
	{
		if (mcLoader->hasSlicedSaveTask())
		{
			mcLoader->finishSlicedSaveNow();
			if (Chunk *chunk = mcLoader->takeSlicedSaveChunk())
			{
				chunk->isModified = false;
				chunk->clearRuntimeSaveRequired();
				saveExtraChunkData(chunk);
				chunk->onChunkUnload();
				delete chunk;
			}
		}
	}
	while (!pendingSaveQueue.empty())
	{
		Chunk *chunk = pendingSaveQueue.front();
		pendingSaveQueue.pop_front();
		saveChunkToFile(chunk);
		chunk->isModified = false;
		chunk->clearRuntimeSaveRequired();
		saveExtraChunkData(chunk);
		chunk->onChunkUnload();
		delete chunk;
	}
}

// Called from provideChunk()/getChunkIfExists() on a chunkMap miss, before
// either falls through to loading/regenerating from disk. See the comment in
// unloadChunk() on why: the queued chunk is still the live, fully up to date
// object (its deferred save just has not reached the SD card yet), so handing
// it straight back -- same as a normal chunkMap hit -- is both cheaper than a
// disk round trip and the only way to not race that pending write with
// whatever the player does next. The queue is small (capped at 16, typically
// far less), so a linear scan here costs nothing next to the disk read this
// replaces.
Chunk *ChunkProvider::reclaimPendingSave(std::uint64_t key)
{
	// The chunk mid-sliced-save is not in pendingSaveQueue any more (it was
	// popped when beginSlicedSave() started), but it is exactly as reclaimable
	// as one still sitting in the queue: same live, up-to-date object, just
	// not written to the SD card yet. Abandon the in-flight compression (no
	// partial data was ever written -- see continueSlicedSave()'s own
	// comment) and hand it back; it re-queues normally next time it unloads,
	// if still dirty then.
	if (IDsiSlicedChunkSaver *mcLoader = dynamic_cast<IDsiSlicedChunkSaver *>(chunkLoader))
	{
		if (Chunk *active = mcLoader->slicedSaveChunk())
		{
			if (chunkKey(active->xPosition, active->zPosition) == key)
			{
				mcLoader->cancelSlicedSave();
				// Wanted again right after being unloaded: count it as used now, or
				// the unload pass (same chunk, still outside the radius, last access
				// long ago) sends it straight back to the queue and the save starts
				// over -- a 53 KB village chunk re-serialised every few ticks.
				active->lastAccessTick = currentWorldTime();
				chunkMap[key] = active;
				chunkList.push_back(active);
				markChunkTopologyChanged();
				return active;
			}
		}
	}
	for (auto it = pendingSaveQueue.begin(); it != pendingSaveQueue.end(); ++it)
	{
		Chunk *chunk = *it;
		if (chunk == nullptr || chunkKey(chunk->xPosition, chunk->zPosition) != key)
			continue;
		pendingSaveQueue.erase(it);
		chunk->lastAccessTick = currentWorldTime();
		chunkMap[key] = chunk;
		chunkList.push_back(chunk);
		markChunkTopologyChanged();
		return chunk;
	}
	return nullptr;
}
#endif

bool ChunkProvider::isChunkPopulationPending(int_t i, int_t j) const
{
#if PLATFORM_DEFERRED_POPULATE
	return populateQueued.find(chunkKey(i, j)) != populateQueued.end();
#else
	(void)i;
	(void)j;
	return false;
#endif
}

void ChunkProvider::populate(IChunkProvider *ichunkprovider, int_t i, int_t j)
{
#if PLATFORM_DEFERRED_POPULATE
	while (!populateDeferredStep(i, j))
	{
	}
#else
	Chunk *chunk = provideChunk(i, j);
	if (chunk != nullptr && chunk != blankChunk && !chunk->isTerrainPopulated)
	{
		chunk->isTerrainPopulated = true;
		if (chunkProvider != nullptr)
		{
			chunkProvider->populate(ichunkprovider, i, j);
			chunk->setChunkModified();
		}
	}
#endif
}

#if PLATFORM_DEFERRED_POPULATE
bool ChunkProvider::populateDeferredBatch(int_t i, int_t j, int_t maxSteps, long_t deadlineNs, int_t &stepsRun)
{
	stepsRun = 0;
	Chunk *chunk = provideChunk(i, j);
	if (chunk == nullptr || chunk == blankChunk || chunk->isTerrainPopulated)
		return true;
	if (chunkProvider == nullptr)
	{
		chunk->isTerrainPopulated = true;
		stepsRun = 1;
		return true;
	}

	Chunk *populationChunks[POPULATION_FOOTPRINT_AXIS * POPULATION_FOOTPRINT_AXIS] = {};
	std::uint32_t before[POPULATION_FOOTPRINT_AXIS * POPULATION_FOOTPRINT_AXIS]
	                    [POPULATION_SECTION_COUNT] = {};
	for (int_t dz = 0; dz < POPULATION_FOOTPRINT_AXIS; ++dz)
	{
		for (int_t dx = 0; dx < POPULATION_FOOTPRINT_AXIS; ++dx)
		{
			const int_t footprintIndex = dz * POPULATION_FOOTPRINT_AXIS + dx;
			Chunk *footprintChunk = getLoadedChunk(JavaArithmetic::intAdd(i, dx), JavaArithmetic::intAdd(j, dz));
			populationChunks[footprintIndex] = footprintChunk;
			for (int_t sectionY = 0; sectionY < POPULATION_SECTION_COUNT; ++sectionY)
			{
				before[footprintIndex][sectionY] = footprintChunk != nullptr
					? footprintChunk->getBlockSectionRevision(sectionY)
					: 0u;
			}
#if PLATFORM_DSI
			if (footprintChunk != nullptr && footprintChunk != blankChunk)
				footprintChunk->resetChangeBoxes();
#endif
		}
	}

	if (worldObj != nullptr)
		worldObj->beginPopulationFastPath(i, j);

	bool complete = false;
	try
	{
		while (stepsRun < maxSteps && !complete)
		{
			complete = chunkProvider->populateStep(this, i, j);
			++stepsRun;
			if (deadlineNs > 0 && System::nanoTime() >= deadlineNs)
				break;
		}
	}
	catch (...)
	{
		if (worldObj != nullptr)
			worldObj->endPopulationFastPath();
		throw;
	}

	if (worldObj != nullptr)
		worldObj->endPopulationFastPath();

	if (worldObj != nullptr)
	{
#if PLATFORM_DSI
		worldObj->dsiMarkReason = World::DsiMarkPopulate;
#endif
		for (int_t footprintIndex = 0;
			 footprintIndex < POPULATION_FOOTPRINT_AXIS * POPULATION_FOOTPRINT_AXIS;
			 ++footprintIndex)
		{
			Chunk *footprintChunk = populationChunks[footprintIndex];
			if (footprintChunk == nullptr || footprintChunk == blankChunk)
				continue;

			for (int_t sectionY = 0; sectionY < POPULATION_SECTION_COUNT; ++sectionY)
			{
				if (before[footprintIndex][sectionY] ==
					footprintChunk->getBlockSectionRevision(sectionY))
					continue;

				const int_t minX = JavaArithmetic::intMul(footprintChunk->xPosition, 16);
				const int_t minY = sectionY << 4;
				const int_t minZ = JavaArithmetic::intMul(footprintChunk->zPosition, 16);
#if PLATFORM_DSI
				// Only the blocks that changed (Chunk::dsiChangeBox).
				if (!footprintChunk->dsiChangeBoxEmpty[sectionY])
				{
					const std::uint8_t *box = footprintChunk->dsiChangeBox[sectionY];
					int_t x0 = box[0], y0 = box[1], z0 = box[2], x1 = box[3], y1 = box[4], z1 = box[5];
					// Sky light regenerated under a change (a tree's shade):
					// those columns, from the section's floor up to the
					// highest change in it, as the whole-section mark covered.
					if (footprintChunk->dsiLightTopY >= minY)
					{
						const std::uint8_t *cols = footprintChunk->dsiLightCols;
						x0 = std::min<int_t>(x0, cols[0]);
						z0 = std::min<int_t>(z0, cols[1]);
						x1 = std::max<int_t>(x1, cols[2]);
						z1 = std::max<int_t>(z1, cols[3]);
						y0 = 0;
						y1 = std::max<int_t>(y1, std::min<int_t>(15, footprintChunk->dsiLightTopY - minY));
					}
					worldObj->markBlocksDirty(minX + x0, minY + y0, minZ + z0,
					                          minX + x1, minY + y1, minZ + z1);
					continue;
				}
#endif
				worldObj->markBlocksDirty(minX, minY, minZ,
				                          JavaArithmetic::intAdd(minX, 15), minY + 15,
				                          JavaArithmetic::intAdd(minZ, 15));
			}
		}
#if PLATFORM_DSI
		worldObj->dsiMarkReason = 0;
#endif
	}

	if (complete)
	{
		chunk->isTerrainPopulated = true;
		chunk->setChunkModified();
#if PLATFORM_DSI
		// Decoration wrote into this chunk and the three east/south of it:
		// what it gave bytes to and left uniform lets them go again.
		for (Chunk *footprintChunk : populationChunks)
			if (footprintChunk != nullptr && footprintChunk != blankChunk)
				footprintChunk->compactSectionNibbles();
#endif
	}
	return complete;
}

#if PLATFORM_DSI
bool ChunkProvider::dsiPopulateNow(int_t i, int_t j)
{
	for (int_t guard = 0; guard < 4096 && canPopulateChunk(i, j); ++guard)
	{
		int_t stepsRun = 0;
		if (populateDeferredBatch(i, j, 64, 0, stepsRun))
			break;
	}
	Chunk *c = getLoadedChunk(i, j);
	return c != nullptr && c != blankChunk && c->isTerrainPopulated;
}
#endif

bool ChunkProvider::populateDeferredStep(int_t i, int_t j)
{
	int_t stepsRun = 0;
	return populateDeferredBatch(i, j, 1, 0, stepsRun);
}

Chunk *ChunkProvider::getLoadedChunk(int_t i, int_t j)
{
	auto it = chunkMap.find(chunkKey(i, j));
	return it != chunkMap.end() ? it->second : nullptr;
}

bool ChunkProvider::canPopulateChunk(int_t i, int_t j)
{
	// Read straight from the map -- never call provideChunk() here, or the gate
	// would force-generate the very neighbours we are only meant to test for.
	Chunk *c = getLoadedChunk(i, j);
	if (c == nullptr || c == blankChunk || c->isTerrainPopulated)
		return false;
	// Decoration writes up to +8 blocks into the +x/+z neighbours, so they (and
	// the diagonal) must already exist. Same invariant the inline path enforced.
	const int_t eastX = JavaArithmetic::intAdd(i, 1);
	const int_t southZ = JavaArithmetic::intAdd(j, 1);
	return chunkExists(eastX, j)
		&& chunkExists(i, southZ)
		&& chunkExists(eastX, southZ);
}

void ChunkProvider::enqueuePopulate(int_t i, int_t j)
{
#if PLATFORM_POPULATE_CHUNKS_PER_TICK <= 0
	// Deferred decoration is disabled on this platform; do not let the queue grow
	// (drainPendingPopulate never runs, so entries would accumulate forever).
	(void)i; (void)j;
	return;
#else
	Chunk *c = getLoadedChunk(i, j);
	if (c == nullptr || c == blankChunk || c->isTerrainPopulated)
		return;
	const std::uint64_t key = chunkKey(i, j);
	if (populateQueued.insert(key).second)
		populateQueue.emplace_back(i, j);
#endif
}

void ChunkProvider::drainPendingPopulate(int_t budget)
{
	if (budget <= 0)
		return;
	// Bound the scan to the current queue length so dropping not-yet-ready entries
	// cannot spin. A dropped chunk is re-enqueued when its last missing neighbour
	// is generated (that prepareChunk enqueues this chunk as one of its four).
	int_t scan = (int_t)populateQueue.size();
	int_t steps = 0;
#if PLATFORM_POPULATE_BUDGET_US > 0
	PlatformStreamingFrameBudgetScope frameBudgetScope;
	const long_t budgetStartNs = System::nanoTime();
	const long_t budgetNs =
		PlatformStreamingFrameBudget::clampUs((long_t)PLATFORM_POPULATE_BUDGET_US) * 1000LL;
	const long_t deadlineNs = budgetStartNs + budgetNs;
#else
	const long_t deadlineNs = 0;
#endif
#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// Nearest chunk first: the queue is in enqueue order, so chunks the player
	// had walked away from were decorated before the ones around him.
	if (!populateMidChunk && populateQueue.size() > 1 && generationCenterInitialized)
	{
		std::size_t best = 0;
		long_t bestDistance = -1;
		for (std::size_t q = 0; q < populateQueue.size(); ++q)
		{
			const long_t dx = populateQueue[q].first - curChunkX;
			const long_t dz = populateQueue[q].second - curChunkZ;
			const long_t distance = dx * dx + dz * dz;
			if (bestDistance < 0 || distance < bestDistance)
			{
				bestDistance = distance;
				best = q;
			}
		}
		if (best != 0)
			std::swap(populateQueue[0], populateQueue[best]);
	}
#endif
	while (steps < budget && scan-- > 0 && !populateQueue.empty())
	{
		const std::pair<int_t, int_t> coord = populateQueue.front();
		populateQueue.pop_front();
		const std::uint64_t key = chunkKey(coord.first, coord.second);

		// Keep the key registered while the step runs. Population writes dirty
		// render sections before populateDeferredStep() returns, and the Legacy
		// renderer uses this set to coalesce those mutations instead of restarting
		// an active staging mesh. It also prevents recursive enqueue attempts from
		// creating a duplicate queue entry for the chunk currently being processed.
		if (!canPopulateChunk(coord.first, coord.second))
		{
			populateQueued.erase(key);
			populateMidChunk = false; // the part-way chunk is always the front one
			continue;
		}

		int_t batchSteps = 0;
		const bool complete = populateDeferredBatch(
			coord.first, coord.second, budget - steps, deadlineNs, batchSteps);
		steps += batchSteps;
		populateMidChunk = !complete;
		if (!complete)
		{
			populateQueue.emplace_front(coord);
			scan++;
		}
		else
		{
			populateQueued.erase(key);
		}
#if PLATFORM_POPULATE_BUDGET_US > 0
		if (System::nanoTime() - budgetStartNs >= budgetNs)
			break;
#endif
		if (!complete)
			continue;
	}
}
#endif

bool ChunkProvider::saveChunks(bool flag, IProgressUpdate *iprogressupdate)
{
	// Chunk persistence is region-file backed. Runtime autosaves call this with
	// flag=false from inside World::tick(), so keep that path deliberately small:
	// compressing and writing a large dirty batch synchronously produces a visible
	// libfat stall. Full/menu saves still drain every dirty chunk and flush the
	// RegionFile cache through saveExtraData() below.
#if PLATFORM_DSI
	// A chunk queued by unloadChunk()'s deferred save (see that function's own
	// comment) was already removed from chunkMap/chunkList, so the chunkList
	// sweep below would never see it -- without this, a pending edit could be
	// silently dropped if the world saves (autosave or exit) before the
	// per-tick drain gets to it. Periodic autosave only runs every
	// PLATFORM_AUTOSAVE_PERIOD_TICKS ticks (minutes apart, not every tick),
	// and the queue is normally near-empty by then anyway from the steady
	// 1/tick drain, so this is a rare, small cost, not a reintroduction of
	// the stall this whole mechanism exists to avoid.
	flushPendingSaves();
#endif
	int_t saved = 0;
	int_t totalToSave = 0;
	if (iprogressupdate != nullptr)
	{
		for (Chunk *chunk : chunkList)
		{
			if (chunk != nullptr && chunk != blankChunk && chunk->needsSaving(flag))
				totalToSave++;
		}
	}

	int_t progress = 0;
	for (Chunk *chunk : chunkList)
	{
		if (chunk == nullptr || chunk == blankChunk) continue;
		if (flag && !chunk->neverSave)
			saveExtraChunkData(chunk);
		if (!chunk->needsSaving(flag))
			continue;
		saveChunkToFile(chunk);
		chunk->isModified = false;
		chunk->clearRuntimeSaveRequired();
		++saved;

		// Java can let the threaded writer queue grow because the desktop JVM has
		// a large GC heap.  In this C++ port every queued chunk owns a complete NBT
		// tree until the writer consumes it.  A new-world full save can otherwise
		// retain hundreds of chunk NBT trees at once and exhaust/fragment the heap
		// while the loading screen says "Saving chunks".  Drain in bounded batches
		// without changing which chunks are saved or the on-disk format.
		if (flag && (saved % std::max<int_t>(1, PLATFORM_INCREMENTAL_CHUNK_SAVE_LIMIT)) == 0)
			ThreadedFileIOBase::threadedIOInstance.waitForFinish();

		// Release 1.2.5 uses 24 here. Platform tuning may lower the batch on
		// storage-constrained consoles without changing desktop/parity behavior.
		if (saved == PLATFORM_INCREMENTAL_CHUNK_SAVE_LIMIT && !flag)
			return false;
		if (iprogressupdate != nullptr && totalToSave > 0 &&
		    ++progress % PLATFORM_SAVE_PROGRESS_UPDATE_INTERVAL == 0)
			iprogressupdate->setLoadingProgress((progress * 100) / totalToSave);
	}
	if (flag)
	{
		if (chunkLoader == nullptr) return true;
		chunkLoader->saveExtraData();
	}
	return true;
}

bool ChunkProvider::unload100OldestChunks()
{
#if PLATFORM_DSI
	// Breakdown of this call, logged only when the whole call is slow. Real-
	// hardware log b0fe6c9d: World::tick's "chunkDrain" phase (this call)
	// reached 829-1077 ms in single ticks, often three ticks in a row as the
	// player crossed a chunk border, while every sub-cost this function
	// already logs stayed silent -- no generation step, populate drain,
	// deferred load or deferred save over its own 20 ms threshold. Lap times
	// say which block the time is actually in instead of guessing again.
	const long_t dsiDrainStartNs = System::nanoTime();
	long_t dsiDrainMarkNs = dsiDrainStartNs;
	long_t dsiDrainGenNs = 0, dsiDrainLoadNs = 0, dsiDrainPopulateNs = 0;
	long_t dsiDrainUnloadNs = 0, dsiDrainSaveNs = 0, dsiDrainTailNs = 0;
	auto dsiDrainLap = [&](long_t &into)
	{
		const long_t nowNs = System::nanoTime();
		into += nowNs - dsiDrainMarkNs;
		dsiDrainMarkNs = nowNs;
	};
#endif
#if PLATFORM_DEFERRED_POPULATE
	bool publishedThisTick = false;
#endif
#if PLATFORM_BOUNDED_WORLD
	// Per-tick hook (World::tick calls this once). Refill the synchronous-generation
	// budget for the new tick. Deferred decoration has its own feature gate below
	// so unbounded low-end desktop profiles can reuse it without adopting the
	// console chunk-cache policy.
	genChunksThisTick = 0;
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
#if PLATFORM_PROFILE_STREAMING
	const long_t generationStartNs = System::nanoTime();
#endif
	bool incrementalPublishedChunk = false;
#if PLATFORM_DSI
	// This function runs once per WORLD TICK, and Minecraft.cpp's runTick() can
	// run up to 10 of those back-to-back in one rendered frame to catch up after
	// a stall (Timer.cpp clamps elapsedTicks to 10) -- the same situation
	// drainPendingSaves() below already guards against for chunk saves. Without
	// this gate, each catch-up tick calls drainPendingGeneration() in turn, and
	// PlatformStreamingFrameBudget's clampUs() guarantees at least one step per
	// call even once the shared per-frame allowance is exhausted (see its own
	// comment) -- so a burst of catch-up ticks forces one atomic generation step
	// per tick regardless of budget. A single atomic step (BaseTerrain, Decorate
	// or Skylight; see ChunkProviderGenerate::advanceGenerationTask) measured
	// 20-143ms on real hardware, so 10 of those forced into one rendered frame
	// is 0.2-1.4s on its own, on top of whatever the stall that caused the
	// catch-up already cost. Real-hardware evidence: a debug.log frame of
	// tick=358/6506ms right after a preloadWorld() warmup cap left 17/18
	// sections unbuilt and dumped them into the first post-load catch-up burst.
	// Capping to roughly one drain per real tick interval (50ms) means a
	// catch-up burst still drains the generation queue, just no faster than a
	// single real frame could have anyway -- same shape as drainPendingSaves().
	//
	// The generation gate (dsiGenerationGateOpen()) is shared with serviceFrameGeneration()'s own
	// gate (see that static's own comment, just above its definition) so the
	// two independent per-frame/per-tick call sites for this same atomic step
	// cannot both land in one visible frame.
	const bool allowGenerationDrainThisTick = dsiGenerationGateOpen();
	const unsigned long long tickGenStartUs = PlatformCompat::getMonotonicMicros();
	const bool incrementalGenerationWorked = allowGenerationDrainThisTick &&
		drainPendingGeneration(PLATFORM_GENERATION_STEPS_PER_TICK, incrementalPublishedChunk);
	if (allowGenerationDrainThisTick)
		dsiGenerationGateClose(tickGenStartUs);
#else
	const bool incrementalGenerationWorked =
		drainPendingGeneration(PLATFORM_GENERATION_STEPS_PER_TICK, incrementalPublishedChunk);
#endif
#if PLATFORM_PROFILE_STREAMING
	if (incrementalGenerationWorked)
		platformProfileGenerate(System::nanoTime() - generationStartNs);
#endif
#if PLATFORM_DSI
	dsiDrainLap(dsiDrainGenNs);
#endif
#if PLATFORM_DEFERRED_POPULATE
	// Advancing a stage does NOT reduce the decoration budget, publishing does
	// -- the same rule the async block below documents at length, applied to the
	// incremental generator.
	//
	// drainPendingGeneration() reports work for any advanced stage, and a chunk
	// takes five to eight of them (ChunkProviderGenerate::advanceGenerationTask).
	// While the player explores the generation queue is never empty, so gating on
	// the old flag closed this branch on essentially every tick: decoration did
	// not slow down, it stopped, and chunks stayed terrain-complete and bare for
	// as long as the walk lasted.
	//
	// Publishing is the tick that actually adds the column to chunkMap and builds
	// its skylight, so that one decorates on the reduced budget instead. Every
	// other generation tick now pays at most one extra PLATFORM_POPULATE_BUDGET_US.
	publishedThisTick = incrementalPublishedChunk;
#endif
#endif
#endif
#if PLATFORM_DSI
	// Load-side mirror of the generation drain gate just above, same real-
	// hardware catch-up-tick multiplication risk (see that gate's own
	// comment): cap to roughly one drain per real tick interval (50ms) so a
	// burst of catch-up ticks after a stall can't force several inflate
	// slices into one rendered frame. Placed alongside generation's own gate
	// (rather than down by drainPendingSaves()'s, later in this function)
	// so a load that completes this tick can still count toward
	// publishedThisTick below -- it adds a column to chunkMap and rebuilds
	// its skylight exactly like a generation publish does, same cost the
	// deferred-populate budget reduction is meant to absorb.
	static long_t s_lastLoadDrainMs = 0;
	const long_t loadNowMs = System::currentTimeMillis();
	bool loadPublishedChunk = false;
	if (loadNowMs - s_lastLoadDrainMs >= 50)
	{
		s_lastLoadDrainMs = loadNowMs;
		// Budget only matters for the defensive non-McRegion fallback inside
		// drainPendingLoads() -- the normal sliced path paces itself via this
		// 50ms gate instead, same as drainPendingSaves().
		drainPendingLoads(4, loadPublishedChunk);
	}
	dsiDrainLap(dsiDrainLoadNs);
#if PLATFORM_DEFERRED_POPULATE
	publishedThisTick = publishedThisTick || loadPublishedChunk;
#endif
#endif
#if PLATFORM_ASYNC_CHUNK_GENERATION
	const bool asyncPublishedChunk = drainAsyncGeneratedChunks(PLATFORM_ASYNC_GENERATION_PUBLISH_PER_TICK);
	// Dispatching does NOT reduce the decoration budget, publishing does.
	//
	// ChunkGenerationScheduler::dispatch() moves a coordinate from the pending
	// queue to the worker's queue under a mutex and returns; the generation
	// itself runs on ChunkGenerationScheduler::runWorker(). Letting dispatch close
	// this gate costs the whole decoration budget of every tick that
	// queued a request -- while the player explores, nearly all of them. The
	// decorator is one feature per step (see BiomeDecorator's stage machine), so
	// starving it does not slow decoration down, it stops it: chunks stayed
	// terrain-complete and undecorated for as long as the player kept walking.
	// Trees are what you notice, because they sit late in that order, after the
	// ores, clay and sand that are underground or unremarkable.
	//
	// Publishing is a real generation frame -- drainAsyncGeneratedChunks() is
	// what adds the ~80 KB column to chunkMap and regenerates its skylight -- so
	// that one decorates on PLATFORM_POPULATE_STEPS_AFTER_PUBLISH instead of the
	// full budget. It is a smaller share, not a stand-down: once the worker is
	// fed at its queue limit a result is ready on nearly every tick, and a gate
	// that closes on every publish is a gate that never opens.
	drainAsyncGenerationRequests(PLATFORM_ASYNC_GENERATION_REQUESTS_PER_TICK);
#if PLATFORM_DEFERRED_POPULATE
	publishedThisTick = publishedThisTick || asyncPublishedChunk;
#endif
#endif

#if PLATFORM_DEFERRED_POPULATE
	{
#if PLATFORM_DSI
		// A tick that published a column used to stand decoration down
		// entirely; exploring publishes on nearly every tick, so chunks past
		// the spawn area stayed undecorated (no trees, snow or lily pads, log
		// aab24df7: 19 of 20 loaded chunks waiting). It now decorates on what
		// the frame's shared streaming allowance still has, never beyond it.
		const long_t dsiLeftUs = PlatformStreamingFrameBudget::leftUs();
		const int_t populateSteps = !publishedThisTick ? PLATFORM_POPULATE_STEPS_PER_TICK
			: (dsiLeftUs < 0 || dsiLeftUs >= 2000) ? PLATFORM_POPULATE_STEPS_PER_TICK / 2 : 0;
#else
		const int_t populateSteps = publishedThisTick
			? PLATFORM_POPULATE_STEPS_AFTER_PUBLISH
			: PLATFORM_POPULATE_STEPS_PER_TICK;
#endif
#if PLATFORM_PROFILE_STREAMING
		const long_t populateStartNs = System::nanoTime();
#endif
#if PLATFORM_DSI
		// Diagnostic only, not a fix: with the catch-up-tick generation drain
		// now gated (see unload100OldestChunks()'s own drainPendingGeneration
		// call above), a real-hardware log still showed a single tick costing
		// ~7s with no "generation step" line anywhere nearby. drainPendingPopulate()
		// is the other unsliced-feeling per-tick drain this function runs --
		// structures/lakes/dungeons/springs/animal groups via populateDeferredBatch()
		// -- and has zero DSi timing instrumentation today, unlike generation.
		// Same nanoTime() pair and 20ms threshold as that diagnostic, to find out
		// whether this is where the still-unexplained time goes.
		const long_t dsiPopulateStartNs = System::nanoTime();
#endif
		// A budget of 0 returns immediately, which is what the platforms that
		// keep PLATFORM_POPULATE_STEPS_AFTER_PUBLISH at 0 rely on.
		drainPendingPopulate(populateSteps);
#if PLATFORM_DSI
		{
			const long_t dsiPopulateUs = (System::nanoTime() - dsiPopulateStartNs) / 1000;
			if (dsiPopulateUs >= 20000)
				MC_LOG_INFO("dsi", "populate drain took %lldus\n", (long long)dsiPopulateUs);
		}
#endif
#if PLATFORM_PROFILE_STREAMING
		platformProfilePopulate(System::nanoTime() - populateStartNs);
#endif
	}
#endif
#if PLATFORM_DSI
	dsiDrainLap(dsiDrainPopulateNs);
#endif

#if PLATFORM_PROFILE_STREAMING
	const long_t chunkEvictStartNs = System::nanoTime();
#endif
	int_t unloaded = 0;
	ISaveHandler *saveHandler = worldObj != nullptr ? worldObj->getSaveHandler() : nullptr;
	const ChunkMemoryPolicy::RetentionPolicy retentionPolicy =
		ChunkMemoryPolicy::retentionPolicy(saveHandler != nullptr && saveHandler->isReadOnly());

	// Old explicit drop queue, kept for compatibility with the decompiled layout.
	while (!droppedChunksSet.empty() && unloaded < retentionPolicy.maxUnloadsPerTick)
	{
		std::uint64_t key = *droppedChunksSet.begin();
		droppedChunksSet.erase(droppedChunksSet.begin());

		auto it = chunkMap.find(key);
		if (it == chunkMap.end())
			continue;

		Chunk *chunk = it->second;
		unloadChunk(key, chunk);
		chunkMap.erase(it);
		markChunkTopologyChanged();
		chunkList.erase(std::remove(chunkList.begin(), chunkList.end(), chunk), chunkList.end());
		unloaded++;
	}

	// Real distance-based unload: the previous port never inserted into
	// droppedChunksSet, so chunks stayed in memory forever. This keeps the visible
	// radius plus margin, and removes only chunks that are already outside it.
	//
	// EMERGENCY UNLOAD: if the resident chunk map has grown well past what the
	// unload radius should ever hold, ignore MAX_UNLOADS_PER_TICK and the time
	// gate and drain out-of-radius chunks at an accelerated bounded rate. Without this, a burst
	// that gets chunks into the map faster than 8/tick can drain them (e.g. a
	// stall or a hitch during initial load bunching several ticks' worth of
	// requests together) lets the map grow without bound until the heap is
	// exhausted -- this mirrors the equivalent fix in
	// ChunkProviderLoadOrGenerate::unload100OldestChunks; both cache tiers need
	// it since ChunkProvider is the one actually in the World::getChunkProvider()
	// path.
	const size_t maxResidentChunks = (size_t)((chunkUnloadRadius * 2 + 1) * (chunkUnloadRadius * 2 + 1));
	// chunksOutsideRadius only matters when chunkMap is already over budget (the
	// `emergency` check below is short-circuited by size otherwise) -- the full
	// scan over every resident chunk to compute it is skipped in the common
	// case instead of running unconditionally every tick.
	size_t chunksOutsideRadius = 0;
	if (chunkMap.size() > maxResidentChunks)
	{
		for (const auto &entry : chunkMap)
		{
			Chunk *chunk = entry.second;
			if (chunk != nullptr && chunk != blankChunk
				&& isOutsideUnloadRadius(chunk->xPosition, chunk->zPosition))
			{
				chunksOutsideRadius++;
			}
		}
	}
	const bool emergency = chunkMap.size() > maxResidentChunks && chunksOutsideRadius > 0;
	const int_t unloadLimit = ChunkMemoryPolicy::unloadLimit(retentionPolicy, emergency);

	const long_t now = currentWorldTime();
	for (auto it = chunkMap.begin(); it != chunkMap.end() && unloaded < unloadLimit; )
	{
		Chunk *chunk = it->second;
		if (chunk == nullptr)
		{
			it = chunkMap.erase(it);
			markChunkTopologyChanged();
			chunkList.erase(std::remove(chunkList.begin(), chunkList.end(), chunk), chunkList.end());
			continue;
		}
		if (chunk == blankChunk)
		{
			// Real-hardware evidence (2026-09-24): a chunk whose region-file entry
			// is corrupt gets prepareChunkInternal()'s readFailed branch, which
			// logs "refusing to regenerate unreadable chunk" and caches blankChunk
			// at that key specifically so the position is never retried -- see its
			// own comment. This loop used to erase EVERY blankChunk entry
			// unconditionally, every single tick, regardless of distance or the
			// unload budget above (no isOutsideUnloadRadius check, doesn't even
			// count toward `unloaded`). For a position inside the load radius --
			// exactly where a corrupt chunk near the player or spawn sits -- that
			// silently undid the caching the very same tick it was written:
			// next tick's chunk request found nothing in chunkMap, re-ran the
			// full failed load, and re-logged the error, forever. A real-hardware
			// log showed this exact cycle: the same handful of positions logging
			// "refusing to regenerate" every tick, which (with sync=1/commit=1
			// logging forcing a blocking SD write per line) is also a real,
			// self-inflicted performance cost. blankChunk's own xPosition/
			// zPosition are not meaningful here -- it is one shared sentinel
			// object reused at every failed/placeholder position, not a real
			// per-chunk object -- so decode the key this entry actually lives at
			// instead, and keep the same distance gate real chunks use: still
			// prune it immediately once it drifts outside the unload radius
			// (unbounded growth stays bounded, same as before), but stop wiping
			// it every tick while it is still near the player.
			const int_t entryX = static_cast<int_t>(static_cast<std::int32_t>(it->first >> 32));
			const int_t entryZ = static_cast<int_t>(static_cast<std::int32_t>(it->first & 0xffffffffu));
			if (!isOutsideUnloadRadius(entryX, entryZ))
			{
				++it;
				continue;
			}
			it = chunkMap.erase(it);
			markChunkTopologyChanged();
			chunkList.erase(std::remove(chunkList.begin(), chunkList.end(), chunk), chunkList.end());
			if (chunksOutsideRadius > 0)
				chunksOutsideRadius--;
			continue;
		}

		const long_t lastAccess = chunk->lastAccessTick;

		if (isOutsideUnloadRadius(chunk->xPosition, chunk->zPosition)
			&& (emergency || JavaArithmetic::longSub(now, lastAccess) >= retentionPolicy.minUnusedTicksBeforeUnload))
		{
			unloadChunk(it->first, chunk);
			it = chunkMap.erase(it);
			markChunkTopologyChanged();
			chunkList.erase(std::remove(chunkList.begin(), chunkList.end(), chunk), chunkList.end());
			unloaded++;
			if (chunksOutsideRadius > 0)
				chunksOutsideRadius--;
			if (emergency && chunksOutsideRadius == 0)
				break;
		}
		else
		{
			++it;
		}
	}

#if PLATFORM_PROFILE_STREAMING
	platformProfileChunkEvict(System::nanoTime() - chunkEvictStartNs);
#endif
#if PLATFORM_DSI
	// Same rate unload-saves already ran at before they were deferred (see
	// unloadChunk()); called every tick regardless of whether this tick
	// unloaded anything, so a backlog left over from an emergency burst
	// keeps draining on the quiet ticks that follow it.
	//
	// Gated to real wall-clock time, not just "once per call", because this
	// is called once per WORLD TICK and Minecraft.cpp's runTick() can run
	// several of those back-to-back in a single rendered frame to catch up
	// after a stall (timer->elapsedTicks > 1) -- exactly the kind of stall
	// a slow world load or a burst of generation steps already causes on
	// this platform. Real-hardware evidence (a debug.log taken right after
	// a ~6.8s world-entry stall): three "deferred chunk save" lines back to
	// back with no frame boundary between them, 148-504ms each, because all
	// three catch-up ticks' worth of drainPendingSaves(1) landed in the one
	// real frame that ran them. That defeats the entire point of deferring
	// these saves in the first place -- the queue was still spreading them
	// out one PER TICK, just not one per RENDERED FRAME, which is what
	// actually matters for not freezing the display. Capping to roughly one
	// drain per real tick interval (50ms, vanilla's 20 ticks/sec) means a
	// catch-up burst still drains the backlog, just no faster than a single
	// real frame could have anyway -- same total time to empty the queue,
	// no multi-save pileup within one visible frame.
	dsiDrainLap(dsiDrainUnloadNs);
	static long_t s_lastDrainMs = 0;
	const long_t nowMs = System::currentTimeMillis();
	if (nowMs - s_lastDrainMs >= 50)
	{
		drainPendingSaves(retentionPolicy.maxUnloadsPerTick);
		s_lastDrainMs = nowMs;
	}
	dsiDrainLap(dsiDrainSaveNs);
#endif
	if (chunkLoader != nullptr)
		chunkLoader->chunkTick();

	const bool childUnloaded = chunkProvider != nullptr && chunkProvider->unload100OldestChunks();
#if PLATFORM_DSI
	dsiDrainLap(dsiDrainTailNs);
	{
		const long_t dsiDrainTotalUs = (System::nanoTime() - dsiDrainStartNs) / 1000;
		if (dsiDrainTotalUs >= 100000)
			MC_LOG_INFO("dsi", "chunk drain took %lldus: gen=%lld load=%lld populate=%lld unload=%lld(%d chunks) save=%lld tail=%lld us, chunks=%u genQueue=%u\n",
				(long long)dsiDrainTotalUs,
				(long long)(dsiDrainGenNs / 1000), (long long)(dsiDrainLoadNs / 1000),
				(long long)(dsiDrainPopulateNs / 1000), (long long)(dsiDrainUnloadNs / 1000), (int)unloaded,
				(long long)(dsiDrainSaveNs / 1000), (long long)(dsiDrainTailNs / 1000),
				(unsigned)chunkMap.size(), (unsigned)generationQueue.size());
	}
#endif
	return unloaded > 0 || childUnloaded;
}

bool ChunkProvider::canSave()
{
	return true;
}

jstring ChunkProvider::makeString()
{
	jstring result = "ServerChunkCache: " + String::fromInt((int_t)chunkMap.size())
		+ " Radius: " + String::fromInt(chunkLoadRadius)
		+ " UnloadRadius: " + String::fromInt(chunkUnloadRadius)
		+ " Drop: " + String::fromInt((int_t)droppedChunksSet.size());
#if PLATFORM_ASYNC_CHUNK_GENERATION
	if (asyncGenerationScheduler != nullptr)
	{
		int_t pending = 0, completed = 0;
		asyncGenerationScheduler->queueSizes(pending, completed);
		result += " GenQ: " + String::fromInt(pending)
		       + " GenDone: " + String::fromInt(completed);
	}
#endif
	return result;
}

std::vector<SpawnListEntry> *ChunkProvider::getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z)
{
	return chunkProvider != nullptr ? chunkProvider->getPossibleCreatures(type, x, y, z) : nullptr;
}

ChunkPosition *ChunkProvider::findClosestStructure(World *world, const jstring &name, int_t x, int_t y, int_t z)
{
	return chunkProvider != nullptr ? chunkProvider->findClosestStructure(world, name, x, y, z) : nullptr;
}

void ChunkProvider::removeEntityFromLoadedChunks(Entity *entity)
{
	for (const auto &entry : chunkMap)
	{
		Chunk *chunk = entry.second;
		if (chunk != nullptr && chunk != blankChunk)
			chunk->removeEntityFromAllSections(entity);
	}
}
