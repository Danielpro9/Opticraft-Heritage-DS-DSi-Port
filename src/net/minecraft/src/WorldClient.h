#pragma once

#include "World.h"
#include "java/HashSet.h"
#include <unordered_map>
#include <vector>

class ChunkProviderClient;
class MCHash;
class NetClientHandler;
class WorldBlockPositionType;
class WorldSettings;

struct WorldClientEntityHash
{
	int_t operator()(Entity *entity) const;
};

struct WorldClientEntityEqual
{
	bool operator()(Entity *lhs, Entity *rhs) const;
};

class WorldClient : public World
{
public:
	// Inflates a map-chunk payload straight into the column's section arrays
	// (no inflated copy of the whole payload: 60-200 KB in one piece).
	static bool inflateIntoChunk(Chunk *chunk, const std::vector<byte_t> &compressed,
	                             int_t primaryMask, int_t addMask, bool includeInitialize);
	WorldClient(NetClientHandler *sendQueue, long_t seed, int_t dimension);
	WorldClient(NetClientHandler *sendQueue, const WorldSettings &settings, int_t dimension, int_t difficulty);
	~WorldClient() override;

	void tick() override;
	void invalidateBlockReceiveRegion(int_t minX, int_t minY, int_t minZ,
	                                  int_t maxX, int_t maxY, int_t maxZ);
	void setSpawnLocation() override;
	void scheduleBlockUpdate(int_t x, int_t y, int_t z, int_t blockId, int_t delay) override;
	bool TickUpdates(bool force) override;
	void doPreChunk(int_t chunkX, int_t chunkZ, bool load);
	bool shouldKeepChunk(int_t chunkX, int_t chunkZ) const;
	void cacheCompressedChunk(int_t chunkX, int_t chunkZ, bool includeInitialize,
	                          int_t primaryMask, int_t addMask,
	                          std::vector<byte_t> compressed);
	void deferBlockChange(int_t x, int_t y, int_t z, int_t blockId, int_t metadata);
	// A sign's text from the server (Packet130), kept with the chunk's cached
	// copy so a chunk dropped outside the client's radius and promoted again
	// from that copy gets it back (the server sends it once, with the chunk).
	void rememberSignText(int_t x, int_t y, int_t z, const jstring lines[4]);
	void prioritizePlayerChunk(int_t chunkX, int_t chunkZ);
	std::size_t getDeferredChunkCount() const { return deferredChunks.size(); }
	std::size_t getDeferredChunkBytes() const { return deferredChunkBytes; }
	ulong_t getDeferredChunkEvictions() const { return deferredChunkEvictions; }
	ulong_t getDeferredChunkBudgetOverflows() const { return deferredChunkBudgetOverflows; }
	std::size_t getDeferredPromotionPendingCount() const;
	ulong_t getDeferredChunkPromotions() const { return deferredChunkPromotions; }
	ulong_t getDeferredChunkCorruptions() const { return deferredChunkCorruptions; }
	bool entityJoinedWorld(Entity *entity) override;
	void setEntityDead(Entity *entity) override;
	void unloadEntities(const std::vector<Entity *> &list) override;
	void addEntityToWorld(int_t entityId, Entity *entity);
	Entity *getEntityByID(int_t entityId);
	Entity *removeEntityFromWorld(int_t entityId);
	bool setBlockMetadata(int_t x, int_t y, int_t z, int_t metadata) override;
	bool setBlockAndMetadata(int_t x, int_t y, int_t z, int_t blockId, int_t metadata) override;
	bool setBlock(int_t x, int_t y, int_t z, int_t blockId) override;
	bool setBlockAndMetadataAndInvalidate(int_t x, int_t y, int_t z, int_t blockId, int_t metadata);
	void sendQuittingDisconnectingPacket() override;
	void setRainStrength(float strength) { rainingStrength = strength; }

protected:
	IChunkProvider *getChunkProvider() override;
	void updateBlocksAndPlayCaveSounds() override;
	void obtainEntitySkin(Entity *entity) override;
	void releaseEntitySkin(Entity *entity) override;
	void onEntityRemoved(Entity *entity) override;
	void updateWeather() override;

private:
	void trimClientChunkCache();
	// A column leaving the client's window is kept as a compressed map-chunk
	// payload (the server will not send it again): see trimClientChunkCache().
	bool stashChunkCompressed(Chunk *chunk);
	void promoteDeferredChunks();
	bool promoteDeferredChunk(int_t chunkX, int_t chunkZ);
	void enforceDeferredChunkBudget();
	void forgetDeferredChunk(int_t chunkX, int_t chunkZ);

	struct DeferredBlockChange
	{
		int_t x, y, z, blockId, metadata;
	};
	struct DeferredMapUpdate
	{
		int_t primaryMask = 0, addMask = 0;
		std::vector<byte_t> compressed;
	};
	struct DeferredChunk
	{
		int_t chunkX = 0, chunkZ = 0;
		int_t primaryMask = 0, addMask = 0;
		std::vector<byte_t> compressed;
		std::vector<DeferredMapUpdate> sectionUpdates;
		std::vector<DeferredBlockChange> changes;
		struct Sign { int_t x, y, z; jstring lines[4]; };
		std::vector<Sign> signs;
		ulong_t stamp = 0;
	};
	std::unordered_map<ulong_t, DeferredChunk> deferredChunks;
	std::size_t deferredChunkBytes = 0;
	std::size_t deferredBlockChangeCount = 0;
	ulong_t deferredChunkStamp = 0;
	ulong_t deferredChunkEvictions = 0;
	ulong_t deferredChunkBudgetOverflows = 0;
	bool deferredChunkBudgetExceeded = false;
	ulong_t deferredChunkPromotions = 0;
	ulong_t deferredChunkCorruptions = 0;
	std::vector<WorldBlockPositionType *> pendingBlockChanges;
	NetClientHandler *sendQueue;
	ChunkProviderClient *clientChunkProvider;
	MCHash *entityHash;
	JavaHashSet<Entity *, WorldClientEntityHash, WorldClientEntityEqual> knownEntities;
	JavaHashSet<Entity *, WorldClientEntityHash, WorldClientEntityEqual> entitySpawnQueue;
};
