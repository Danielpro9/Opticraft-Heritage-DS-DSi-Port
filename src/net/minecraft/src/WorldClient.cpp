#include "TileEntitySign.h"
#include "WorldClient.h"
#include "platform/PlatformConfig.h"
#include "WorldSettings.h"
#include "WorldInfo.h"
#include "java/Arithmetic.h"

#include "Chunk.h"
#include "ChunkCoordinates.h"
#include "ChunkCoordIntPair.h"
#include "ChunkProviderClient.h"
#include "Entity.h"
#include "EntityArrow.h"
#include "EntityClientPlayerMP.h"
#include "EntityPlayer.h"
#include "IWorldAccess.h"
#include "MCHash.h"
#include "Minecraft.h"
#include "NetClientHandler.h"
#include "Packet255KickDisconnect.h"
#include "SaveHandlerMP.h"
#include "WorldBlockPositionType.h"
#include "WorldInfo.h"
#include "WorldProvider.h"
#include "WorldHeight.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <zlib.h>
#include <cstring>
#include <new>
#include "ExtendedBlockStorage.h"
#include "NibbleArray.h"
#include "platform/PlatformTuning.h"

#ifndef PLATFORM_MP_TRIM_RADIUS
#define PLATFORM_MP_TRIM_RADIUS PLATFORM_CHUNK_UNLOAD_RADIUS
#endif


namespace
{
bool isActiveClientEntity(Entity *entity)
{
    Minecraft *minecraft = Minecraft::getMinecraft();
    return minecraft != nullptr &&
           (static_cast<void *>(minecraft->thePlayer) == static_cast<void *>(entity) ||
            static_cast<void *>(minecraft->renderViewEntity) == static_cast<void *>(entity));
}

long_t getChunkDistance(int_t chunkX, int_t chunkZ, int_t centerX, int_t centerZ)
{
    const long_t dx = std::abs(static_cast<long_t>(chunkX) - static_cast<long_t>(centerX));
    const long_t dz = std::abs(static_cast<long_t>(chunkZ) - static_cast<long_t>(centerZ));
    return std::max(dx, dz);
}

}

int_t WorldClientEntityHash::operator()(Entity *entity) const
{
	return entity != nullptr ? entity->hashCode() : 0;
}

bool WorldClientEntityEqual::operator()(Entity *lhs, Entity *rhs) const
{
	return lhs == rhs || (lhs != nullptr && rhs != nullptr && lhs->equals(rhs));
}

WorldClient::WorldClient(NetClientHandler *queue, long_t seed, int_t dimension)
	: World(new SaveHandlerMP(), "MpServer", WorldProvider::getProviderForDimension(dimension), seed),
	  sendQueue(queue), clientChunkProvider(nullptr), entityHash(new MCHash())
{
	ChunkCoordinates spawn(8, 64, 8); // stack: setSpawnPoint only copies x/y/z, the Java ptr was GC'd
	setSpawnPoint(&spawn);
	setMapStorage(queue->getMapStorage());

	// World's ctor already ran chunkProvider = getChunkProvider(), but a virtual
	// call from the base ctor dispatches to World::getChunkProvider (the
	// WorldClient vtable isn't active yet), so it built a plain ChunkProvider and
	// left clientChunkProvider null -> doPreChunk crashed. Redo it here, where the
	// override resolves correctly, and discard the base provider. (Base-ctor
	// virtual gotcha.)
	delete chunkProvider;
	chunkProvider = getChunkProvider();
}

WorldClient::WorldClient(NetClientHandler *queue, const WorldSettings &settings, int_t dimension, int_t difficulty)
	: WorldClient(queue, settings.getSeed(), dimension)
{
	difficultySetting = difficulty;
	if (worldInfo != nullptr)
		worldInfo->setTerrainType(settings.getTerrainType());
}

WorldClient::~WorldClient()
{
	for (WorldBlockPositionType *change : pendingBlockChanges)
		delete change;

	// Network entities waiting for a chunk are intentionally detached from
	// World::loadedEntityList. Reattach their ownership before the base World
	// destructor builds its deduplicated delete set, otherwise a disconnect
	// while a chunk is absent would leak those allocations.
	for (Entity *entity : knownEntities.valuesInIterationOrder())
	{
		if (entity != nullptr &&
		    std::find(loadedEntityList.begin(), loadedEntityList.end(), entity) == loadedEntityList.end())
		{
			loadedEntityList.push_back(entity);
			trackLoadedEntityPointer(entity);
		}
	}

	delete entityHash;
}

void WorldClient::tick()
{
	setWorldTime(JavaArithmetic::longAdd(getWorldTime(), 1LL));
	int_t light = calculateSkylightSubtracted(1.0f);
	if (light != skylightSubtracted)
	{
		skylightSubtracted = light;
#if !PLATFORM_DSI
		// DSi recolours its compiled meshes in place (see World::tick()).
		for (IWorldAccess *access : worldAccesses) access->updateAllRenderers();
#endif
	}

	std::vector<Entity *> spawnCandidates = entitySpawnQueue.valuesInIterationOrder();
	if (spawnCandidates.size() > 10)
		spawnCandidates.resize(10);
	for (Entity *entity : spawnCandidates)
	{
		// Java removes iterator().next() before attempting the spawn. A failed
		// WorldClient::spawnEntityInWorld call then re-adds the entity, moving it
		// to the current HashSet bucket head and preserving the vanilla retry order.
		entitySpawnQueue.remove(entity);

		const bool loaded = std::find(loadedEntityList.begin(), loadedEntityList.end(), entity) != loadedEntityList.end();
		if (!loaded)
			entityJoinedWorld(entity);
		else if (!entity->addedToChunk)
		{
			const int_t chunkX = MathHelper::floor_double(entity->posX / 16.0);
			const int_t chunkZ = MathHelper::floor_double(entity->posZ / 16.0);
			if (chunkExists(chunkX, chunkZ))
				getChunkFromChunkCoords(chunkX, chunkZ)->addEntity(entity);
			else
				entitySpawnQueue.add(entity);
		}
	}

#if PLATFORM_WII
	Minecraft *minecraft = Minecraft::getMinecraft();
	if (minecraft != nullptr && minecraft->thePlayer != nullptr && minecraft->thePlayer->worldObj == this)
	{
		EntityClientPlayerMP *player = dynamic_cast<EntityClientPlayerMP *>(minecraft->thePlayer);
		if (player != nullptr)
			player->flushMotionUpdatesForWorldTick();
	}
#endif

	sendQueue->processReadPackets();
#if PLATFORM_MP_DEFERRED_CHUNKS
	promoteDeferredChunks();
	trimClientChunkCache();
#endif
	for (auto it = pendingBlockChanges.begin(); it != pendingBlockChanges.end();)
	{
		WorldBlockPositionType *change = *it;
		if (--change->field_1206_d == 0)
		{
			World::setBlockAndMetadata(change->field_1202_a, change->field_1201_b, change->field_1207_c,
			                           change->field_1205_e, change->field_1204_f);
			World::markBlockNeedsUpdate(change->field_1202_a, change->field_1201_b, change->field_1207_c);
			delete change;
			it = pendingBlockChanges.erase(it);
		}
		else ++it;
	}

	if (clientChunkProvider != nullptr)
		clientChunkProvider->unload100OldestChunks();
	updateBlocksAndPlayCaveSounds();
}

void WorldClient::invalidateBlockReceiveRegion(int_t minX, int_t minY, int_t minZ,
	                                            int_t maxX, int_t maxY, int_t maxZ)
{
	for (auto it = pendingBlockChanges.begin(); it != pendingBlockChanges.end();)
	{
		WorldBlockPositionType *change = *it;
		if (change->field_1202_a >= minX && change->field_1201_b >= minY && change->field_1207_c >= minZ &&
		    change->field_1202_a <= maxX && change->field_1201_b <= maxY && change->field_1207_c <= maxZ)
		{
			delete change;
			it = pendingBlockChanges.erase(it);
		}
		else ++it;
	}
}

IChunkProvider *WorldClient::getChunkProvider()
{
	clientChunkProvider = new ChunkProviderClient(this);
	return clientChunkProvider;
}

void WorldClient::setSpawnLocation() { ChunkCoordinates spawn(8, 64, 8); setSpawnPoint(&spawn); }
void WorldClient::updateBlocksAndPlayCaveSounds()
{
	func_48461_r();
#if PLATFORM_CACHE_RANDOM_TICK_CHUNKS
	const std::vector<ChunkCoordIntPair> &tickOrder = positionsToUpdateOrder;
#else
	const std::vector<ChunkCoordIntPair> tickOrder = positionsToUpdate.valuesInIterationOrder();
#endif
	for (const ChunkCoordIntPair &pair : tickOrder)
	{
#if PLATFORM_BOUNDED_WORLD
		if (clientChunkProvider == nullptr || !clientChunkProvider->chunkExists(pair.chunkXPos, pair.chunkZPos))
			continue;
#endif
		Chunk *chunk = getChunkFromChunkCoords(pair.chunkXPos, pair.chunkZPos);
		func_48458_a(JavaArithmetic::intMul(pair.chunkXPos, 16), JavaArithmetic::intMul(pair.chunkZPos, 16), chunk);
	}
}
void WorldClient::scheduleBlockUpdate(int_t, int_t, int_t, int_t, int_t) {}
bool WorldClient::TickUpdates(bool) { return false; }

void WorldClient::doPreChunk(int_t chunkX, int_t chunkZ, bool load)
{
	if (load)
	{
#if PLATFORM_MP_DEFERRED_CHUNKS
		// A stock Beta server sends a 21x21 (441 chunk) window. The Wii renderer
		// only needs its bounded cache, so never materialize the distant columns.
		if (!shouldKeepChunk(chunkX, chunkZ))
			return;
#endif
		clientChunkProvider->prepareChunk(chunkX, chunkZ);
	}
	else
	{
		forgetDeferredChunk(chunkX, chunkZ);
		clientChunkProvider->unloadChunk(chunkX, chunkZ);
		markBlocksDirty(JavaArithmetic::intMul(chunkX, 16), 0, JavaArithmetic::intMul(chunkZ, 16), JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkX, 16), 15), WorldHeight::HEIGHT, JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkZ, 16), 15));
	}
}

void WorldClient::cacheCompressedChunk(int_t chunkX, int_t chunkZ, bool includeInitialize,
    int_t primaryMask, int_t addMask, std::vector<byte_t> compressed)
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    constexpr std::size_t MAX_DEFERRED_CHUNKS = PLATFORM_MP_MAX_DEFERRED_CHUNKS;
    constexpr std::size_t MAX_SECTION_UPDATES = 16;
    const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(chunkX, chunkZ);
    auto existing = deferredChunks.find(key);
    if (!includeInitialize && existing == deferredChunks.end() &&
        deferredChunks.size() >= MAX_DEFERRED_CHUNKS)
        return;

    DeferredChunk &entry = deferredChunks[key];
    entry.chunkX = chunkX;
    entry.chunkZ = chunkZ;

    if (includeInitialize)
    {
        deferredChunkBytes -= entry.compressed.size();
        for (const DeferredMapUpdate &update : entry.sectionUpdates)
            deferredChunkBytes -= update.compressed.size();
        deferredBlockChangeCount -= entry.changes.size();

        entry.primaryMask = primaryMask;
        entry.addMask = addMask;
        entry.compressed = std::move(compressed);
        entry.sectionUpdates.clear();
        entry.changes.clear();
        entry.signs.clear(); // the server sends the chunk's signs again after it
        deferredChunkBytes += entry.compressed.size();
    }
    else if (!entry.compressed.empty())
    {
        if (entry.sectionUpdates.size() >= MAX_SECTION_UPDATES)
        {
            deferredChunkBytes -= entry.sectionUpdates.front().compressed.size();
            entry.sectionUpdates.erase(entry.sectionUpdates.begin());
        }
        entry.sectionUpdates.push_back({primaryMask, addMask, std::move(compressed)});
        deferredChunkBytes += entry.sectionUpdates.back().compressed.size();
    }

    entry.stamp = ++deferredChunkStamp;
    enforceDeferredChunkBudget();
#else
    (void)chunkX; (void)chunkZ; (void)includeInitialize;
    (void)primaryMask; (void)addMask; (void)compressed;
#endif
}

void WorldClient::deferBlockChange(int_t x, int_t y, int_t z, int_t blockId, int_t metadata)
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    constexpr std::size_t MAX_DEFERRED_CHUNKS = PLATFORM_MP_MAX_DEFERRED_CHUNKS;
    constexpr std::size_t MAX_CHANGES_PER_CHUNK = PLATFORM_MP_MAX_CHANGES_PER_CHUNK;
    constexpr std::size_t MAX_DEFERRED_CHANGES = PLATFORM_MP_MAX_DEFERRED_CHANGES;
    const int_t chunkX = JavaArithmetic::intShr(x, 4);
    const int_t chunkZ = JavaArithmetic::intShr(z, 4);
    const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(chunkX, chunkZ);
    auto existing = deferredChunks.find(key);
    if (existing == deferredChunks.end() && deferredChunks.size() >= MAX_DEFERRED_CHUNKS)
        return;
    DeferredChunk &entry = deferredChunks[key];
    entry.chunkX = chunkX;
    entry.chunkZ = chunkZ;
    for (DeferredBlockChange &change : entry.changes)
    {
        if (change.x == x && change.y == y && change.z == z)
        {
            change.blockId = blockId;
            change.metadata = metadata;
            entry.stamp = ++deferredChunkStamp;
            return;
        }
    }
    if (entry.changes.size() >= MAX_CHANGES_PER_CHUNK ||
        deferredBlockChangeCount >= MAX_DEFERRED_CHANGES)
        return;
    entry.changes.push_back({x, y, z, blockId, metadata});
    ++deferredBlockChangeCount;
    entry.stamp = ++deferredChunkStamp;
#else
    (void)x; (void)y; (void)z; (void)blockId; (void)metadata;
#endif
}

void WorldClient::rememberSignText(int_t x, int_t y, int_t z, const jstring lines[4])
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    auto it = deferredChunks.find(ChunkCoordIntPair::chunkXZ2Long(JavaArithmetic::intShr(x, 4), JavaArithmetic::intShr(z, 4)));
    if (it == deferredChunks.end())
        return;
    std::vector<DeferredChunk::Sign> &signs = it->second.signs;
    DeferredChunk::Sign *slot = nullptr;
    for (DeferredChunk::Sign &sign : signs)
        if (sign.x == x && sign.y == y && sign.z == z)
            slot = &sign;
    if (slot == nullptr)
    {
        if (signs.size() >= 64)
            return;
        signs.push_back(DeferredChunk::Sign{x, y, z, {}});
        slot = &signs.back();
    }
    for (int k = 0; k < 4; ++k)
        slot->lines[k] = lines[k];
#else
    (void)x; (void)y; (void)z; (void)lines;
#endif
}

void WorldClient::forgetDeferredChunk(int_t chunkX, int_t chunkZ)
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(chunkX, chunkZ);
    auto it = deferredChunks.find(key);
    if (it == deferredChunks.end())
        return;
    deferredChunkBytes -= it->second.compressed.size();
    for (const DeferredMapUpdate &update : it->second.sectionUpdates)
        deferredChunkBytes -= update.compressed.size();
    deferredBlockChangeCount -= it->second.changes.size();
    deferredChunks.erase(it);
    enforceDeferredChunkBudget();
#else
    (void)chunkX; (void)chunkZ;
#endif
}

void WorldClient::enforceDeferredChunkBudget()
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    bool overBudget = deferredChunkBytes > PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES;
#if defined(PLATFORM_MP_EVICT_OVER_BUDGET)
    // Drop the farthest columns until the payloads fit (never one the player
    // is about to stand in: those are materialised, not here).
    if (overBudget && !playerEntities.empty() && playerEntities[0] != nullptr)
    {
        const EntityPlayer *player = playerEntities[0];
        const int_t cx = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posX)), 4);
        const int_t cz = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posZ)), 4);
        while (deferredChunkBytes > PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES && !deferredChunks.empty())
        {
            auto far = deferredChunks.end();
            long_t farDist = -1;
            for (auto it = deferredChunks.begin(); it != deferredChunks.end(); ++it)
            {
                const long_t d = getChunkDistance(it->second.chunkX, it->second.chunkZ, cx, cz);
                if (d > farDist)
                {
                    farDist = d;
                    far = it;
                }
            }
            if (far == deferredChunks.end() || farDist <= PLATFORM_MP_TRIM_RADIUS)
                break;
            deferredChunkBytes -= far->second.compressed.size();
            for (const DeferredMapUpdate &update : far->second.sectionUpdates)
                deferredChunkBytes -= update.compressed.size();
            deferredBlockChangeCount -= far->second.changes.size();
            deferredChunks.erase(far);
        }
        overBudget = deferredChunkBytes > PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES;
    }
#endif
    if (overBudget && !deferredChunkBudgetExceeded)
        ++deferredChunkBudgetOverflows;
    deferredChunkBudgetExceeded = overBudget;
#endif
}

std::size_t WorldClient::getDeferredPromotionPendingCount() const
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    if (playerEntities.empty() || playerEntities[0] == nullptr || clientChunkProvider == nullptr)
        return 0;
    std::size_t count = 0;
    for (const auto &pair : deferredChunks)
    {
        const DeferredChunk &entry = pair.second;
        if (!entry.compressed.empty() && shouldKeepChunk(entry.chunkX, entry.chunkZ) &&
            !clientChunkProvider->hasChunk(entry.chunkX, entry.chunkZ))
            ++count;
    }
    return count;
#else
    return 0;
#endif
}

void WorldClient::prioritizePlayerChunk(int_t chunkX, int_t chunkZ)
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    if (clientChunkProvider == nullptr || clientChunkProvider->hasChunk(chunkX, chunkZ))
        return;
    promoteDeferredChunk(chunkX, chunkZ);
#else
    (void)chunkX;
    (void)chunkZ;
#endif
}

bool WorldClient::promoteDeferredChunk(int_t chunkX, int_t chunkZ)
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    if (clientChunkProvider == nullptr || clientChunkProvider->hasChunk(chunkX, chunkZ))
        return false;

    const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(chunkX, chunkZ);
    auto it = deferredChunks.find(key);
    if (it == deferredChunks.end() || it->second.compressed.empty())
        return false;

    DeferredChunk &entry = it->second;
    Chunk *chunk = clientChunkProvider->prepareChunk(entry.chunkX, entry.chunkZ);
    if (chunk == nullptr || !inflateIntoChunk(chunk, entry.compressed, entry.primaryMask, entry.addMask, true))
    {
        forgetDeferredChunk(entry.chunkX, entry.chunkZ);
        ++deferredChunkCorruptions;
        return false;
    }

    for (const DeferredMapUpdate &update : entry.sectionUpdates)
    {
        if (!inflateIntoChunk(chunk, update.compressed, update.primaryMask, update.addMask, false))
        {
            forgetDeferredChunk(entry.chunkX, entry.chunkZ);
            ++deferredChunkCorruptions;
            return false;
        }
    }

    const int_t minX = JavaArithmetic::intShl(entry.chunkX, 4);
    const int_t minZ = JavaArithmetic::intShl(entry.chunkZ, 4);
    const int_t maxX = JavaArithmetic::intAdd(minX, 15);
    const int_t maxZ = JavaArithmetic::intAdd(minZ, 15);
    invalidateBlockReceiveRegion(minX, 0, minZ, maxX, WorldHeight::HEIGHT, maxZ);
    markBlocksDirty(minX, 0, minZ, maxX, WorldHeight::HEIGHT, maxZ);
    for (const DeferredBlockChange &change : entry.changes)
        setBlockAndMetadataAndInvalidate(change.x, change.y, change.z,
                                         change.blockId, change.metadata);
    for (const DeferredChunk::Sign &sign : entry.signs)
    {
        TileEntitySign *te = dynamic_cast<TileEntitySign *>(getBlockTileEntity(sign.x, sign.y, sign.z));
        if (te != nullptr)
        {
            for (int k = 0; k < 4; ++k)
                te->signText[k] = sign.lines[k];
            te->onInventoryChanged();
        }
    }
    entry.stamp = ++deferredChunkStamp;
    ++deferredChunkPromotions;
    return true;
#else
    (void)chunkX;
    (void)chunkZ;
    return false;
#endif
}

void WorldClient::promoteDeferredChunks()
{
#if PLATFORM_MP_DEFERRED_CHUNKS
    if (playerEntities.empty() || playerEntities[0] == nullptr || clientChunkProvider == nullptr)
        return;
    const int_t centerX = JavaArithmetic::intShr(MathHelper::floor_double(playerEntities[0]->posX), 4);
    const int_t centerZ = JavaArithmetic::intShr(MathHelper::floor_double(playerEntities[0]->posZ), 4);

    for (int_t promoted = 0; promoted < PLATFORM_MP_CHUNK_PROMOTIONS_PER_TICK; ++promoted)
    {
        auto best = deferredChunks.end();
        long_t bestDistance = std::numeric_limits<long_t>::max();
        ulong_t bestStamp = std::numeric_limits<ulong_t>::max();
        for (auto it = deferredChunks.begin(); it != deferredChunks.end(); ++it)
        {
            const DeferredChunk &candidate = it->second;
            if (candidate.compressed.empty() ||
                !shouldKeepChunk(candidate.chunkX, candidate.chunkZ) ||
                clientChunkProvider->hasChunk(candidate.chunkX, candidate.chunkZ))
                continue;
            const long_t distance = getChunkDistance(candidate.chunkX, candidate.chunkZ, centerX, centerZ);
            if (distance < bestDistance ||
                (distance == bestDistance && candidate.stamp < bestStamp))
            {
                best = it;
                bestDistance = distance;
                bestStamp = candidate.stamp;
            }
        }
        if (best == deferredChunks.end())
            break;

        const int_t chunkX = best->second.chunkX;
        const int_t chunkZ = best->second.chunkZ;
        if (!promoteDeferredChunk(chunkX, chunkZ) &&
            deferredChunks.find(ChunkCoordIntPair::chunkXZ2Long(chunkX, chunkZ)) != deferredChunks.end())
            break;
    }
#endif
}

bool WorldClient::shouldKeepChunk(int_t chunkX, int_t chunkZ) const
{
#if PLATFORM_MP_DEFERRED_CHUNKS
	if (playerEntities.empty() || playerEntities[0] == nullptr)
		return false;
	const EntityPlayer *player = playerEntities[0];
	const int_t centerX = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posX)), 4);
	const int_t centerZ = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posZ)), 4);
	return getChunkDistance(chunkX, chunkZ, centerX, centerZ) <= PLATFORM_MP_TRIM_RADIUS;
#else
	(void)chunkX;
	(void)chunkZ;
	return true;
#endif
}


#if PLATFORM_MP_DEFERRED_CHUNKS
namespace
{
// Deflates a column in the map-chunk payload layout Chunk::func_48494_a()
// reads (ids, metadata, block light, sky light, the high id nibbles, biomes),
// fed a section plane at a time from the per-block readers: packed DS
// sections are not unpacked and no 80 KB raw copy is made.
struct StashDeflater
{
    z_stream zs;
    std::vector<byte_t> &out;
    bool ok;
    explicit StashDeflater(std::vector<byte_t> &o) : out(o)
    {
        std::memset(&zs, 0, sizeof(zs));
        // Small window and memLevel (the DS chunk saves use the same): a few KB of state.
        ok = deflateInit2(&zs, 1, Z_DEFLATED, 9, 1, Z_RLE) == Z_OK;
        out.clear();
    }
    ~StashDeflater() { if (ok) deflateEnd(&zs); }
    void feed(const byte_t *data, std::size_t n, bool finish)
    {
        if (!ok)
            return;
        zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(data));
        zs.avail_in = static_cast<uInt>(n);
        for (;;)
        {
            if (out.size() - zs.total_out < 1024)
                out.resize(out.size() + 4096);
            zs.next_out = reinterpret_cast<Bytef *>(out.data() + zs.total_out);
            zs.avail_out = static_cast<uInt>(out.size() - zs.total_out);
            const int rc = deflate(&zs, finish ? Z_FINISH : Z_NO_FLUSH);
            if (rc == Z_STREAM_END)
                break;
            if (rc != Z_OK && rc != Z_BUF_ERROR)
            {
                ok = false;
                return;
            }
            if (!finish && zs.avail_in == 0)
                break;
        }
        if (finish)
            out.resize(zs.total_out);
    }
};
}

bool WorldClient::stashChunkCompressed(Chunk *chunk)
{
    if (chunk == nullptr)
        return false;
    ExtendedBlockStorage *const *storage = static_cast<const Chunk *>(chunk)->getBlockStorageArray();
    int_t primaryMask = 0, addMask = 0;
    for (int_t s = 0; s < Chunk::SECTION_COUNT; ++s)
        if (storage[s] != nullptr)
        {
            primaryMask |= 1 << s;
            if (static_cast<const ExtendedBlockStorage *>(storage[s])->getBlockMSBArray() != nullptr)
                addMask |= 1 << s;
        }
    std::vector<byte_t> compressed;
    try
    {
        StashDeflater def(compressed);
        static byte_t buf[4096];
        for (int_t s = 0; s < Chunk::SECTION_COUNT && def.ok; ++s)
        {
            if ((primaryMask & (1 << s)) == 0)
                continue;
            const ExtendedBlockStorage *st = storage[s];
            for (int i = 0; i < 4096; ++i)
                buf[i] = static_cast<byte_t>(st->getExtBlockID(i & 15, i >> 8, (i >> 4) & 15) & 255);
            def.feed(buf, 4096, false);
        }
        for (int plane = 0; plane < 3 && def.ok; ++plane)
            for (int_t s = 0; s < Chunk::SECTION_COUNT && def.ok; ++s)
            {
                if ((primaryMask & (1 << s)) == 0)
                    continue;
                const ExtendedBlockStorage *st = storage[s];
                for (int i = 0; i < 4096; i += 2)
                {
                    const int x0 = i & 15, y = i >> 8, z = (i >> 4) & 15;
                    int lo, hi;
                    if (plane == 0)
                    {
                        lo = st->getExtBlockMetadata(x0, y, z);
                        hi = st->getExtBlockMetadata(x0 + 1, y, z);
                    }
                    else if (plane == 1)
                    {
                        lo = st->getExtBlocklightValue(x0, y, z);
                        hi = st->getExtBlocklightValue(x0 + 1, y, z);
                    }
                    else
                    {
                        lo = st->getExtSkylightValue(x0, y, z);
                        hi = st->getExtSkylightValue(x0 + 1, y, z);
                    }
                    buf[i >> 1] = static_cast<byte_t>((lo & 15) | ((hi & 15) << 4));
                }
                def.feed(buf, 2048, false);
            }
        for (int_t s = 0; s < Chunk::SECTION_COUNT && def.ok; ++s)
        {
            if ((addMask & (1 << s)) == 0)
                continue;
            const NibbleArray *msb = static_cast<const ExtendedBlockStorage *>(storage[s])->getBlockMSBArray();
            for (int i = 0; i < 4096; i += 2)
            {
                const int x0 = i & 15, y = i >> 8, z = (i >> 4) & 15;
                buf[i >> 1] = static_cast<byte_t>((msb->get(x0, y, z) & 15) | ((msb->get(x0 + 1, y, z) & 15) << 4));
            }
            def.feed(buf, 2048, false);
        }
        const std::vector<byte_t> &biomes = static_cast<const Chunk *>(chunk)->getBiomeArray();
        def.feed(biomes.data(), biomes.size(), true);
        if (!def.ok)
            return false;
    }
    catch (const std::bad_alloc &)
    {
        return false;
    }
    std::vector<byte_t>(compressed).swap(compressed); // exact size
    cacheCompressedChunk(chunk->xPosition, chunk->zPosition, true, primaryMask, addMask, std::move(compressed));
    // Its signs' text (the server sends it with the column only).
    for (const auto &entry : chunk->chunkTileEntityMap)
    {
        TileEntitySign *sign = dynamic_cast<TileEntitySign *>(entry.second);
        if (sign != nullptr)
            rememberSignText(sign->xCoord, sign->yCoord, sign->zCoord, sign->signText);
    }
    return true;
}
#else
bool WorldClient::stashChunkCompressed(Chunk *) { return false; }
#endif


bool WorldClient::inflateIntoChunk(Chunk *chunk, const std::vector<byte_t> &compressed,
                                   int_t primaryMask, int_t addMask, bool includeInitialize)
{
    if (chunk == nullptr || compressed.empty())
        return false;
    struct Src
    {
        z_stream zs;
        bool ended;
    };
    Src src;
    std::memset(&src.zs, 0, sizeof(src.zs));
    src.ended = false;
    src.zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(compressed.data()));
    src.zs.avail_in = static_cast<uInt>(compressed.size());
    if (inflateInit(&src.zs) != Z_OK)
        return false;
    const bool ok = chunk->readMapChunkData([](void *ctx, byte_t *dst, std::size_t n) -> bool
    {
        Src *s = static_cast<Src *>(ctx);
        s->zs.next_out = reinterpret_cast<Bytef *>(dst);
        s->zs.avail_out = static_cast<uInt>(n);
        while (s->zs.avail_out > 0)
        {
            if (s->ended)
                return false;
            const int rc = inflate(&s->zs, Z_NO_FLUSH);
            if (rc == Z_STREAM_END)
                s->ended = true;
            else if (rc != Z_OK)
                return false;
        }
        return true;
    }, &src, primaryMask, addMask, includeInitialize);
    inflateEnd(&src.zs);
    return ok;
}

void WorldClient::trimClientChunkCache()
{
#if PLATFORM_MP_DEFERRED_CHUNKS
	if (playerEntities.empty() || playerEntities[0] == nullptr || clientChunkProvider == nullptr)
		return;
	const EntityPlayer *player = playerEntities[0];
	const int_t centerX = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posX)), 4);
	const int_t centerZ = JavaArithmetic::intShr(JavaArithmetic::doubleToInt(std::floor(player->posZ)), 4);
	// Columns leaving the window are kept compressed (the server never sends
	// a column twice): walking back promotes them again instead of a hole.
	// One column is deflated a tick (a few ms each on the DS): the rest wait
	// resident for their turn and the unload runs once all are stashed.
	const int_t radius = PLATFORM_MP_TRIM_RADIUS;
	bool stashedOne = false;
	bool waiting = false;
	for (Chunk *chunk : clientChunkProvider->getLoadedChunksSnapshot())
	{
		if (chunk == nullptr || chunk->isEmptyChunk() ||
			getChunkDistance(chunk->xPosition, chunk->zPosition, centerX, centerZ) <= radius)
			continue;
		const auto it = deferredChunks.find(ChunkCoordIntPair::chunkXZ2Long(chunk->xPosition, chunk->zPosition));
		if (it != deferredChunks.end() && !it->second.compressed.empty())
			continue; // already stashed
		if (stashedOne)
		{
			waiting = true;
			break;
		}
		stashedOne = true;
		stashChunkCompressed(chunk);
	}
	if (!waiting)
		clientChunkProvider->unloadOutsideRadius(centerX, centerZ, radius);
#endif
}

bool WorldClient::entityJoinedWorld(Entity *entity)
{
	bool added = World::entityJoinedWorld(entity);
	knownEntities.add(entity);
	if (!added) entitySpawnQueue.add(entity);
	return added;
}

void WorldClient::setEntityDead(Entity *entity)
{
	World::setEntityDead(entity);
	knownEntities.remove(entity);
}

void WorldClient::unloadEntities(const std::vector<Entity *> &list)
{
	// Java WorldClient keeps live network entities strongly referenced in
	// entityList/entitySpawnQueue when their chunk unloads. World::unloadEntities
	// cannot be used for those objects in C++ because World::updateEntities owns
	// and destroys entries queued there. Preserve them explicitly and detach them
	// from the active-tick list until their chunk becomes available again.
	std::vector<Entity *> destroyOnUnload;
	for (Entity *entity : list)
	{
		if (entity == nullptr)
			continue;

		auto loadedIt = std::find(loadedEntityList.begin(), loadedEntityList.end(), entity);
		if (loadedIt == loadedEntityList.end())
			continue;

		// The local player remains an active client object even if the server
		// unloads the column under it. Keep ticking it, but detach its chunk link.
		if (isActiveClientEntity(entity))
		{
			entity->addedToChunk = false;
			if (knownEntities.contains(entity))
				entitySpawnQueue.add(entity);
			continue;
		}

		if (!entity->isDead && knownEntities.contains(entity))
		{
			loadedEntityList.erase(loadedIt);
			untrackLoadedEntityPointer(entity);
			entityCountsDirty = true;
			entity->addedToChunk = false;
			releaseEntitySkin(entity);
			continue;
		}

		destroyOnUnload.push_back(entity);
	}

	if (!destroyOnUnload.empty())
		World::unloadEntities(destroyOnUnload);
}

void WorldClient::obtainEntitySkin(Entity *entity)
{
	World::obtainEntitySkin(entity);
	entitySpawnQueue.remove(entity);
}

void WorldClient::releaseEntitySkin(Entity *entity)
{
	World::releaseEntitySkin(entity);
	if (!knownEntities.contains(entity))
		return;

	// Java only requeues live entities. Dead ones are removed from entityList
	// instead of being resurrected on the next client tick.
	if (!entity->isDead)
		entitySpawnQueue.add(entity);
	else
	{
		entitySpawnQueue.remove(entity);
		knownEntities.remove(entity);
	}
}

void WorldClient::onEntityRemoved(Entity *entity)
{
	World::onEntityRemoved(entity);
	// World is about to `delete entity`. Drop every non-owning reference so the next
	// tick()'s entitySpawnQueue flush can't dereference freed memory. Must run after
	// releaseEntitySkin (which re-inserts dying entities into entitySpawnQueue) and
	// right before the delete. Java never needed this: entities were GC-managed, so a
	// stale pointer in the queue was still a live object.
	for (Entity *candidate : knownEntities.valuesInIterationOrder())
	{
		if (candidate == nullptr || candidate == entity ||
		    candidate->getEntityClassID() != EntityArrow::CLASS_ID)
			continue;
		EntityArrow *arrow = static_cast<EntityArrow *>(candidate);
		if (arrow->owner == entity)
			arrow->owner = nullptr;
	}

	entitySpawnQueue.remove(entity);
	knownEntities.remove(entity);
	if (static_cast<Entity *>(entityHash->lookup(entity->entityId)) == entity)
		entityHash->removeObject(entity->entityId);
}

void WorldClient::addEntityToWorld(int_t entityId, Entity *entity)
{
	if (Entity *oldEntity = getEntityByID(entityId)) setEntityDead(oldEntity);

	// Entity::hashCode() is the mutable entityId. Java can leave a HashSet entry
	// in the old bucket when this network ID replaces the constructor-assigned ID;
	// C++ also uses this set to retain ownership, so keep the key stable before add.
	entity->entityId = entityId;
	knownEntities.add(entity);
	if (!entityJoinedWorld(entity)) entitySpawnQueue.add(entity);
	entityHash->addKey(entityId, entity);
}

Entity *WorldClient::getEntityByID(int_t entityId)
{
	return static_cast<Entity *>(entityHash->lookup(entityId));
}

Entity *WorldClient::removeEntityFromWorld(int_t entityId)
{
	Entity *entity = static_cast<Entity *>(entityHash->removeObject(entityId));
	if (entity != nullptr)
	{
		knownEntities.remove(entity);
		setEntityDead(entity);
	}
	return entity;
}

bool WorldClient::setBlockMetadata(int_t x, int_t y, int_t z, int_t metadata)
{
	int_t oldId = getBlockId(x, y, z), oldMetadata = getBlockMetadata(x, y, z);
	if (!World::setBlockMetadata(x, y, z, metadata)) return false;
	pendingBlockChanges.push_back(new WorldBlockPositionType(this, x, y, z, oldId, oldMetadata));
	return true;
}

bool WorldClient::setBlockAndMetadata(int_t x, int_t y, int_t z, int_t blockId, int_t metadata)
{
	int_t oldId = getBlockId(x, y, z), oldMetadata = getBlockMetadata(x, y, z);
	if (!World::setBlockAndMetadata(x, y, z, blockId, metadata)) return false;
	pendingBlockChanges.push_back(new WorldBlockPositionType(this, x, y, z, oldId, oldMetadata));
	return true;
}

bool WorldClient::setBlock(int_t x, int_t y, int_t z, int_t blockId)
{
	int_t oldId = getBlockId(x, y, z), oldMetadata = getBlockMetadata(x, y, z);
	if (!World::setBlock(x, y, z, blockId)) return false;
	pendingBlockChanges.push_back(new WorldBlockPositionType(this, x, y, z, oldId, oldMetadata));
	return true;
}

bool WorldClient::setBlockAndMetadataAndInvalidate(int_t x, int_t y, int_t z, int_t blockId, int_t metadata)
{
	invalidateBlockReceiveRegion(x, y, z, x, y, z);
	if (!World::setBlockAndMetadata(x, y, z, blockId, metadata)) return false;
	notifyBlockChange(x, y, z, blockId);
	return true;
}

void WorldClient::sendQuittingDisconnectingPacket()
{
	sendQueue->sendPacketAndFlush(new Packet255KickDisconnect("Quitting"));
}

void WorldClient::updateWeather()
{
	if (worldProvider->hasNoSky) return;
	if (field_27172_i > 0)
		--field_27172_i;
	prevRainingStrength = rainingStrength;
	rainingStrength = worldInfo->getRaining()
		? (float)((double)rainingStrength + 0.01)
		: (float)((double)rainingStrength - 0.01);
	if (rainingStrength < 0.0f) rainingStrength = 0.0f;
    if (rainingStrength > 1.0f) rainingStrength = 1.0f;
	prevThunderingStrength = thunderingStrength;
	thunderingStrength = worldInfo->getThundering()
		? (float)((double)thunderingStrength + 0.01)
		: (float)((double)thunderingStrength - 0.01);
	if (thunderingStrength < 0.0f) thunderingStrength = 0.0f;
    if (thunderingStrength > 1.0f) thunderingStrength = 1.0f;
}
