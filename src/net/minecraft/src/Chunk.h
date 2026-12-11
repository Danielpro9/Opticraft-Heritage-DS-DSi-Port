#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <typeinfo>
#include <unordered_map>
#include <vector>

#include "platform/PlatformConfig.h"

#include "java/HashSet.h"
#include "java/Random.h"
#include "java/Type.h"
#include "ChunkPosition.h"
#include "EnumSkyBlock.h"
#include "WorldHeight.h"
#include "platform/PlatformTuning.h"
#if PLATFORM_ENTITY_QUERY_CACHE
#include "platform/world/PlatformEntityQueryCache.h"
#endif

class AxisAlignedBB;
class BlockContainer;
class ExtendedBlockStorage;
class IChunkProvider;
class BiomeGenBase;
class WorldChunkManager;
// Counts block id and metadata writes through any chunk (setBlock*/
// setBlockMetadata and the population writers): a memo of what blocks the
// mesher read stands while this has not moved (DsiGreedyMesh.cpp).
extern unsigned g_dsiChunkWriteSerial;
// Moves whenever a chunk's section pointer changes (a section created,
// cleared or replaced, or a chunk's sections freed): dsiFloodLight() keeps
// the section pointers of its 5x5 chunk window while this stands still.
extern unsigned g_chunkSectionLayoutSerial;

class ChunkCoordIntPair;
class TileEntity;
class World;
class Entity;

struct ChunkPositionHash
{
	size_t operator()(const ChunkPosition &p) const { return (size_t)(uint_t)p.hashCode(); }
};

struct ChunkPositionEqual
{
	bool operator()(const ChunkPosition &a, const ChunkPosition &b) const { return a.equals(b); }
};

// net.minecraft.src.Chunk
class Chunk
{
public:
	static constexpr int_t SECTION_COUNT = WorldHeight::SECTION_COUNT;
	static constexpr int_t SECTION_HEIGHT = WorldHeight::SECTION_HEIGHT;
	static constexpr int_t WORLD_HEIGHT = WorldHeight::HEIGHT;

	Chunk(World *world, int_t i, int_t j);
	Chunk(World *world, const std::vector<byte_t> &abyte0, int_t i, int_t j);
	// metadata, when given, is a byte per block in the same layout as blocks
	// (generator buffers carry chunk-local decoration that way); only the low
	// nibble of each entry is stored.
	Chunk(World *world, const byte_t *blocks, std::size_t blockCount, int_t i, int_t j,
	      const byte_t *metadata = nullptr);
	// The import that constructor does, a range of sections at a time (see
	// Chunk.cpp); call with 0..SECTION_COUNT in order, finish on the last.
	void importGeneratedSections(const byte_t *blocks, std::size_t blockCount, const byte_t *metadata,
	                             int_t firstSection, int_t endSection, bool finish);
	virtual ~Chunk();

	virtual bool isAtLocation(int_t i, int_t j);
	virtual int_t getHeightValue(int_t i, int_t j);
	virtual int_t getTopFilledSegment() const;
	void func_4143_d();
	ExtendedBlockStorage **getBlockStorageArray();
	ExtendedBlockStorage *const *getBlockStorageArray() const;
	// The storage of section sy (0..SECTION_COUNT-1), null if it has none:
	// getBlockStorageArray()[sy] without the call, for per-block readers.
	ExtendedBlockStorage *sectionAt(int_t sy) const { return storageArrays[sy]; }
	// Every section's uniform light/metadata arrays give up their bytes
	// (ExtendedBlockStorage::compactNibbleArrays()). Returns the bytes freed.
	int_t compactSectionNibbles();
	void setStorageArrays(ExtendedBlockStorage *const *storage, int_t count = SECTION_COUNT);
	ExtendedBlockStorage *getBlockStorage(int_t sectionY);
	const ExtendedBlockStorage *getBlockStorage(int_t sectionY) const;

	virtual void initBlockLight();
	virtual void generateHeightMap();
	virtual void generateSkylightMap();
	virtual void onChunkLoadData();

	virtual int_t getBlockLightOpacity(int_t i, int_t j, int_t k);
	virtual int_t getBlockID(int_t i, int_t j, int_t k);
	virtual bool setBlockIDWithMetadata(int_t i, int_t j, int_t k, int_t l, int_t i1);
	virtual bool setBlockID(int_t i, int_t j, int_t k, int_t l);
	bool setVegetationBlockIDWithMetadataForPopulation(int_t i, int_t j, int_t k,
	                                                   int_t blockId, int_t metadata);
	int_t flushPopulationSkylightColumns();
	bool replaceBlockIDForPopulation(int_t i, int_t j, int_t k,
	                                 int_t expectedId, int_t newId);
	virtual int_t getBlockMetadata(int_t i, int_t j, int_t k);
	virtual bool setBlockMetadata(int_t i, int_t j, int_t k, int_t l);
	std::uint32_t getBlockSectionRevision(int_t sectionY) const;

	virtual int_t getSavedLightValue(EnumSkyBlock *enumskyblock, int_t i, int_t j, int_t k);
	virtual void setLightValue(EnumSkyBlock *enumskyblock, int_t i, int_t j, int_t k, int_t l);
	virtual int_t getBlockLightValue(int_t i, int_t j, int_t k, int_t l);

	virtual void addEntity(Entity *entity);
	virtual void removeEntity(Entity *entity);
	virtual void removeEntityAtIndex(Entity *entity, int_t i);
	void removeEntityFromAllSections(Entity *entity);
	virtual bool canBlockSeeTheSky(int_t i, int_t j, int_t k);

	virtual TileEntity *getChunkBlockTileEntity(int_t i, int_t j, int_t k);
	virtual void addTileEntity(TileEntity *tileentity);
	virtual void setChunkBlockTileEntity(int_t i, int_t j, int_t k, TileEntity *tileentity);
	virtual void removeChunkBlockTileEntity(int_t i, int_t j, int_t k);

	virtual void onChunkLoad();
	virtual void onChunkUnload();
	virtual void setChunkModified();
	void markRuntimeSaveRequired();
	void clearRuntimeSaveRequired();
	bool isRuntimeSaveRequired() const;

	virtual void getEntitiesWithinAABBForEntity(Entity *entity, AxisAlignedBB *axisalignedbb, std::vector<Entity *> &list);
	virtual void getEntitiesOfTypeWithinAAAB(const std::type_info &type, AxisAlignedBB *axisalignedbb, std::vector<Entity *> &list);

	virtual bool needsSaving(bool flag);

	// Beta protocol compatibility path. The 1.2.5 protocol uses section masks and
	// func_48494_a() below; keeping this method lets the current multiplayer code
	// remain usable while Packet51 is migrated separately.
	virtual int_t setChunkData(byte_t *abyte0, int_t i, int_t j, int_t k,
	                           int_t l, int_t i1, int_t j1, int_t k1);

	// Minecraft 1.2.5 section payload loader (Packet51/52 layout). Returns false
	// when the supplied buffer is shorter than the masks require and leaves data
	// already copied into earlier sections untouched, matching stream semantics
	// while preventing out-of-bounds reads in C++.
	// The map-chunk payload read from a source a piece at a time (the read
	// fills exactly n bytes or fails): a zlib stream feeds it straight into the
	// section arrays, with no 60-160 KB inflated copy of the column.
	using MapChunkSource = bool (*)(void *ctx, byte_t *dst, std::size_t n);
	bool readMapChunkData(MapChunkSource read, void *ctx, int_t primaryBitMask, int_t addBitMask,
	                      bool includeBiomeData, std::size_t *bytesConsumed = nullptr);
	bool func_48494_a(const byte_t *bytes, std::size_t length,
	                  int_t primaryBitMask, int_t addBitMask,
	                  bool includeBiomeData, std::size_t *bytesConsumed = nullptr);

	virtual bool getAreLevelsEmpty(int_t minY, int_t maxY) const;
	void removeUnknownBlocks();
	void populateChunk(IChunkProvider *provider, IChunkProvider *generator, int_t chunkX, int_t chunkZ);
	int_t getPrecipitationHeight(int_t localX, int_t localZ);
	ChunkCoordIntPair getChunkCoordIntPair() const;
	BiomeGenBase *func_48490_a(int_t localX, int_t localZ, WorldChunkManager *manager);
	void updateSkylight();
	void resetRelightChecks();
	void enqueueRelightChecks();

	std::vector<byte_t> &getBiomeArray();
	const std::vector<byte_t> &getBiomeArray() const;
	bool setBiomeArray(std::vector<byte_t> biomeData);

	Random getRandomWithSeed(long_t l);
	virtual bool isEmpty();
	virtual bool isEmptyChunk();
	void remapBlocks();

	static bool isLit;

	bool field_50120_o;
	bool isChunkLoaded;
	World *worldObj;
	// DSi/DS: 16 bits a column (heights 0..128, -999 for "not computed"):
	// 1 KB a chunk instead of 2 KB for the pair.
#if PLATFORM_DSI
	std::int16_t precipitationHeightMap[256];
	std::int16_t heightMap[256];
#else
	int_t precipitationHeightMap[256];
	int_t heightMap[256];
#endif
	// One bit a column (was a bool each: 224 bytes a chunk back).
	std::uint32_t updateSkylightColumnBits[8];
	bool skylightColumnPending(int_t index) const { return (updateSkylightColumnBits[index >> 5] >> (index & 31)) & 1u; }
	void markSkylightColumn(int_t index) { updateSkylightColumnBits[index >> 5] |= 1u << (index & 31); }
	void clearSkylightColumn(int_t index) { updateSkylightColumnBits[index >> 5] &= ~(1u << (index & 31)); }
	const int_t xPosition;
	const int_t zPosition;
	// Bit s set while entities[s] may hold something: set by addEntity() (the
	// only place entities enter a section), cleared when a removal empties
	// the list. A stale set bit only costs the real check. Next to the
	// position the chunk lookup has just read, so an entity query skips the
	// empty chunks around it in one load instead of reading eight vectors
	// (three cache lines; 5% of a zombie's tick waited on them).
	std::uint32_t entitySectionMask = 0;
	std::unordered_map<ChunkPosition, TileEntity *, ChunkPositionHash, ChunkPositionEqual> chunkTileEntityMap;
	JavaHashSet<ChunkPosition, ChunkPositionHash, ChunkPositionEqual> chunkTileEntityOrder;
	std::vector<Entity *> entities[SECTION_COUNT];
	// Entity queries visit every chunk around the query box; most hold nothing.
	bool hasAnyEntity() const
	{
		return entitySectionMask != 0u;
	}
	void noteEntitySectionMaybeEmpty(int_t section)
	{
		if (entities[section].empty())
			entitySectionMask &= ~(1u << section);
	}
#if PLATFORM_DSI
	// World::loadedEntityEpoch at which every pointer in entities[section] was
	// last confirmed to be in the loaded list; ~0u when unverified (addEntity()).
	// Buckets only gain entries through addEntity(), so while the epoch is
	// unchanged the per-candidate isLoadedEntityPointer() check can be skipped.
	std::uint32_t entityValidEpoch[SECTION_COUNT];
	// RenderGlobal's underground cull: the lowest Y at which every column of
	// this chunk is covered by a solid (non-liquid, non-ice) block, cached
	// against the sum of blockSectionRevision (~0u: not computed yet).
	std::uint32_t dsiSurfaceKey = ~0u;
	int_t dsiMinSolidSurfaceY = -1;
#endif
#if PLATFORM_ENTITY_QUERY_CACHE
	std::uint32_t entitySectionRevision[SECTION_COUNT];
	PlatformEntityQueryCache<Entity> *entityQueryCaches[SECTION_COUNT];
#endif
	bool isTerrainPopulated;
	// Open to LAN: the blocks gameplay has changed since this chunk was
	// generated (World::setBlock*WithNotify), one bit per block
	// (x + z * 16 + y * 256), allocated on the first edit and saved with the
	// chunk. A friend joining later is told these blocks' current contents,
	// so a build made earlier is not lost on their console.
	// Gameplay edits, one bit a block (index x + z * 16 + y * 256, saved as the
	// 4096-byte "LanEdits" array), held as 512 bytes per 16-block section that
	// has an edit instead of 4 KB for the chunk at the first one.
	static const int kEditSectionBytes = 512;
	static const int kEditSections = 8; // y 0..127 (World::noteBlockEdit)
	std::unique_ptr<std::uint8_t[]> editSections[kEditSections];
	void markEdited(int x, int y, int z)
	{
		const unsigned i = static_cast<unsigned>(x + z * 16 + y * 256);
		std::unique_ptr<std::uint8_t[]> &sec = editSections[i >> 12];
		if (!sec)
			sec.reset(new std::uint8_t[kEditSectionBytes]());
		sec[(i >> 3) & 511u] = static_cast<std::uint8_t>(sec[(i >> 3) & 511u] | (1u << (i & 7u)));
	}
	bool isEditedAt(int x, int y, int z) const
	{
		const unsigned i = static_cast<unsigned>(x + z * 16 + y * 256);
		return (editByte(i >> 3) & (1u << (i & 7u))) != 0;
	}
	bool hasEdits() const
	{
		for (int_t s = 0; s < kEditSections; ++s)
			if (editSections[s])
				return true;
		return false;
	}
	// Byte `byteIndex` (0..4095) of the LanEdits array.
	unsigned editByte(unsigned byteIndex) const
	{
		const std::uint8_t *sec = editSections[byteIndex >> 9].get();
		return sec != nullptr ? sec[byteIndex & 511u] : 0u;
	}
	// The whole 4096-byte array (for the save), or empty if nothing was edited.
	std::vector<byte_t> editBytes() const
	{
		std::vector<byte_t> out;
		if (!hasEdits())
			return out;
		out.assign((size_t)(kEditSectionBytes * kEditSections), 0);
		for (int_t s = 0; s < kEditSections; ++s)
			if (editSections[s])
				std::memcpy(out.data() + s * kEditSectionBytes, editSections[s].get(), kEditSectionBytes);
		return out;
	}
	void setEditBytes(const std::vector<byte_t> &bytes)
	{
		for (int_t s = 0; s < kEditSections; ++s)
		{
			editSections[s].reset();
			const byte_t *src = bytes.data() + s * kEditSectionBytes;
			bool any = false;
			for (int k = 0; k < kEditSectionBytes && !any; ++k)
				any = src[k] != 0;
			if (!any)
				continue;
			editSections[s].reset(new std::uint8_t[kEditSectionBytes]);
			std::memcpy(editSections[s].get(), src, kEditSectionBytes);
		}
	}
	bool isModified;
	bool runtimeSaveRequired;
	// Set instead of calling generateSkylightMap() immediately when the write
	// happens inside World's population fast path (see
	// World::isPopulationFastPathChunk). One chunk decoration step can place
	// dozens of blocks above the existing heightmap (a tree's trunk and leaves,
	// almost all of them), each of which used to trigger its own full 16x16
	// column rescan; endPopulationFastPath() now collapses those into one.
	bool skylightRegenPending = false;
	bool neverSave;
	bool hasEntities;
	long_t lastSaveTime;
	long_t lastAccessTick;
	// World time at which the chunk entered ChunkProvider's pending-save queue.
	long_t pendingSaveQueuedTick = 0;
	std::uint32_t blockSectionRevision[SECTION_COUNT];
#if PLATFORM_DSI
	// Per section, the local box of blocks changed since resetChangeBoxes()
	// (min x,y,z, max x,y,z; empty while min > max). A populate marks only
	// that box dirty instead of the whole section, which -- grown by one
	// block like every mark -- also rebuilt all 26 sections around it for a
	// change in the middle (63-90% of meshing were such rebuilds, log
	// e3dc0b4b). Same sections as marking each block, as Java does.
	std::uint8_t dsiChangeBox[SECTION_COUNT][6];
	void resetChangeBoxes()
	{
		for (int_t s = 0; s < SECTION_COUNT; ++s)
		{
			dsiChangeBox[s][0] = dsiChangeBox[s][1] = dsiChangeBox[s][2] = 15;
			dsiChangeBox[s][3] = dsiChangeBox[s][4] = dsiChangeBox[s][5] = 0;
			dsiChangeBoxEmpty[s] = true;
		}
		dsiLightCols[0] = dsiLightCols[1] = 15;
		dsiLightCols[2] = dsiLightCols[3] = 0;
		dsiLightTopY = -1;
	}
	// Columns whose sky light a populate's change will regenerate
	// (flushPopulationSkylightColumns(), which marks nothing itself): x/z
	// bounds and the highest changed y. Light below that y in those columns
	// may change, so it is marked with the section's box.
	std::uint8_t dsiLightCols[4];
	int_t dsiLightTopY = -1;
	void noteLightColumn(int_t i, int_t j, int_t k)
	{
		const std::uint8_t x = static_cast<std::uint8_t>(i & 15), z = static_cast<std::uint8_t>(k & 15);
		if (x < dsiLightCols[0]) dsiLightCols[0] = x;
		if (z < dsiLightCols[1]) dsiLightCols[1] = z;
		if (x > dsiLightCols[2]) dsiLightCols[2] = x;
		if (z > dsiLightCols[3]) dsiLightCols[3] = z;
		if (j > dsiLightTopY) dsiLightTopY = j;
	}
	void noteChange(int_t i, int_t j, int_t k)
	{
		const int_t s = j >> 4;
		if (s < 0 || s >= SECTION_COUNT)
			return;
		std::uint8_t *b = dsiChangeBox[s];
		const std::uint8_t x = static_cast<std::uint8_t>(i & 15), y = static_cast<std::uint8_t>(j & 15),
			z = static_cast<std::uint8_t>(k & 15);
		dsiChangeBoxEmpty[s] = false;
		if (x < b[0]) b[0] = x;
		if (y < b[1]) b[1] = y;
		if (z < b[2]) b[2] = z;
		if (x > b[3]) b[3] = x;
		if (y > b[4]) b[4] = y;
		if (z > b[5]) b[5] = z;
	}
	void noteWholeSection(int_t s)
	{
		dsiChangeBox[s][0] = dsiChangeBox[s][1] = dsiChangeBox[s][2] = 0;
		dsiChangeBox[s][3] = dsiChangeBox[s][4] = dsiChangeBox[s][5] = 15;
		dsiChangeBoxEmpty[s] = false;
	}
	bool dsiChangeBoxEmpty[SECTION_COUNT];
#endif

private:
	ExtendedBlockStorage *ensureBlockStorage(int_t sectionY);
	void clearBlockStorage(int_t sectionY);
	void propagateSkylightOcclusion(int_t i, int_t j);

	// Chunk residency memo for one updateSkylight_do() pass.
	//
	// The gap-lighting scan asks doChunksNearChunkExist(range 16) up to five
	// times per column, and each of those walks a 3x3 chunk rectangle through the
	// provider hash -- up to ~11500 lookups for one chunk. Every rectangle it can
	// ask about lies inside this chunk's 5x5 neighbourhood, so resolve that once
	// and answer from here. Only valid for the duration of the pass; relightBlock
	// takes the same path with a null memo and queries World directly.
	struct SkylightNeighbourhood
	{
		static const int_t RADIUS = 2;
		static const int_t AXIS = RADIUS * 2 + 1;

		int_t originChunkX = 0;
		int_t originChunkZ = 0;
		bool  loaded[AXIS * AXIS] = {};
	};

	void updateSkylight_do();
	int_t skylightNeighbourHeight(int_t worldX, int_t worldZ) const;
	bool skylightNeighboursLoaded(int_t worldX, int_t worldZ,
	                              const SkylightNeighbourhood *neighbourhood) const;
	void checkSkylightNeighborHeight(int_t i, int_t j, int_t k,
	                                 const SkylightNeighbourhood *neighbourhood);
	void updateSkylightNeighborHeight(int_t i, int_t j, int_t minY, int_t maxY,
	                                  const SkylightNeighbourhood *neighbourhood);
	void relightBlock(int_t i, int_t j, int_t k);
	void generateSkylightMap(const std::uint32_t *columnMask);
	bool isValidLocalPosition(int_t x, int_t y, int_t z) const;

	ExtendedBlockStorage *storageArrays[SECTION_COUNT];
	std::vector<byte_t> blockBiomeArray;
	bool initialHeightMapReady;
	std::uint32_t populationSkylightDirty[8];
	bool isGapLightingUpdated;
	int_t queuedLightChecks;
};
