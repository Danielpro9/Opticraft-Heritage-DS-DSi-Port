#include "Chunk.h"
#include "WorldGenProfile.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/world/DsiChunkImport.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <typeinfo>
#include <utility>

#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"
#include "platform/WorldLoadTrace.h"
#include "java/Arithmetic.h"
#include "AxisAlignedBB.h"
#include "Block.h"
#include "BlockContainer.h"
#include "ChunkBlockMap.h"
#include "ChunkCoordIntPair.h"
#include "BiomeGenBase.h"
#include "WorldChunkManager.h"
#include "ExtendedBlockStorage.h"
#include "IChunkProvider.h"
#include "Material.h"
#include "MathHelper.h"
#include "TileEntity.h"
#include "World.h"
#include "WorldProvider.h"
#include "Entity.h"
#if PLATFORM_DSI
#endif

bool Chunk::isLit = false;

namespace
{
	inline bool validBlockId(int_t blockId)
	{
		return blockId >= 0 && blockId < Block::BLOCK_REGISTRY_SIZE;
	}

	inline int_t localColumnIndex(int_t x, int_t z)
	{
		return z << 4 | x;
	}

	inline int_t clampSectionIndex(int_t section)
	{
		if (section < 0)
			return 0;
		if (section >= Chunk::SECTION_COUNT)
			return Chunk::SECTION_COUNT - 1;
		return section;
	}

	inline bool skylightColumnSelected(const std::uint32_t *columnMask, int_t columnIndex)
	{
		return columnMask == nullptr ||
		       (columnMask[columnIndex >> 5] & (1u << (columnIndex & 31))) != 0u;
	}
}

Chunk::Chunk(World *world, int_t i, int_t j)
	: field_50120_o(false)
	, isChunkLoaded(false)
	, worldObj(world)
	, xPosition(i)
	, zPosition(j)
	, isTerrainPopulated(false)
	, isModified(false)
	, runtimeSaveRequired(false)
	, neverSave(false)
	, hasEntities(false)
	, lastSaveTime(0LL)
	, lastAccessTick(0LL)
	, blockBiomeArray(256u, (byte_t)0xff)
	, initialHeightMapReady(false)
	, isGapLightingUpdated(false)
	, queuedLightChecks(4096)
{
	std::fill(storageArrays, storageArrays + SECTION_COUNT, nullptr);
	std::fill(precipitationHeightMap, precipitationHeightMap + 256, -999);
	std::fill(updateSkylightColumnBits, updateSkylightColumnBits + 8, 0u);
	std::fill(heightMap, heightMap + 256, 0);
	std::fill(populationSkylightDirty, populationSkylightDirty + 8, 0u);
	std::fill(blockSectionRevision, blockSectionRevision + SECTION_COUNT, 0u);
#if PLATFORM_DSI
	resetChangeBoxes();
	std::fill(entityValidEpoch, entityValidEpoch + SECTION_COUNT, 0xffffffffu);
#endif
#if PLATFORM_ENTITY_QUERY_CACHE
	std::fill(entitySectionRevision, entitySectionRevision + SECTION_COUNT, 0u);
	std::fill(entityQueryCaches, entityQueryCaches + SECTION_COUNT, nullptr);
#endif
}

Chunk::Chunk(World *world, const std::vector<byte_t> &abyte0, int_t i, int_t j)
	: Chunk(world, abyte0.data(), abyte0.size(), i, j)
{
}

#if PLATFORM_DSI
namespace
{
unsigned long long g_dsiBuildChunkFillUs = 0;
unsigned long long g_dsiBuildChunkCountUs = 0;
unsigned long long g_dsiBuildChunkHeightUs = 0;
unsigned long long g_dsiBuildChunkAllocUs = 0; // ensureBlockStorage(): the section's vectors
unsigned g_dsiBuildChunkAllocs = 0;
unsigned g_dsiBuildChunkCount = 0;
}

// See dsi/DsiEarlyInit.h.
std::size_t dsiTakeChunkBuildBreakdown(char *out, std::size_t capacity)
{
	if (out == nullptr || capacity < 2 || g_dsiBuildChunkCount == 0)
		return 0;
	const int written = std::snprintf(out, capacity,
		" build(%u chunks): fill=%lluus (of which alloc=%lluus x%u) counts=%lluus height=%lluus",
		g_dsiBuildChunkCount, g_dsiBuildChunkFillUs, g_dsiBuildChunkAllocUs, g_dsiBuildChunkAllocs,
		g_dsiBuildChunkCountUs, g_dsiBuildChunkHeightUs);
	g_dsiBuildChunkFillUs = g_dsiBuildChunkCountUs = g_dsiBuildChunkHeightUs = 0;
	g_dsiBuildChunkAllocUs = 0;
	g_dsiBuildChunkAllocs = 0;
	g_dsiBuildChunkCount = 0;
	return written > 0 && static_cast<std::size_t>(written) < capacity ? static_cast<std::size_t>(written) : 0;
}
#endif

Chunk::Chunk(World *world, const byte_t *blocks, std::size_t blockCount, int_t i, int_t j,
             const byte_t *metadata)
	: Chunk(world, i, j)
{
	importGeneratedSections(blocks, blockCount, metadata, 0, SECTION_COUNT, true);
}

// The generated-chunk import above, for sections [firstSection, endSection);
// finish = this call covers the last of them (heightmap and stats). Called in
// pieces by the incremental generator on DSi, where the whole import as one
// step (~9 ms) never fitted the time left before a vblank at 60 FPS.
// The plain DS builds this file in Thumb, where the transpose's 64-bit
// arithmetic is a library call per operation (8 __aeabi_lmul call sites in
// this one function); it is the BuildChunk stage, ~12 ms a chunk there. ARM
// for this function alone (the rest of Chunk.cpp stays Thumb for size).
#if defined(DSI_NTR_BUILD)
__attribute__((target("arm")))
#endif
void Chunk::importGeneratedSections(const byte_t *blocks, std::size_t blockCount, const byte_t *metadata,
                                    int_t firstSection, int_t endSection, bool finish)
{
	WORLD_LOAD_STAGE("Chunk fill");
#if PLATFORM_DSI
	dsiNoteStackDepth("chunk");
#endif
	const int_t sourceHeight = std::min<int_t>((int_t)(blockCount / 256u), WORLD_HEIGHT);
	std::vector<byte_t> *sectionBlocks[SECTION_COUNT] = {};
	NibbleArray *sectionMetadata[SECTION_COUNT] = {};
#if PLATFORM_BULK_GENERATED_CHUNK_IMPORT
	int_t importedBlockCounts[SECTION_COUNT] = {};
	int_t importedRandomTickCounts[SECTION_COUNT] = {};
#endif

	// Tiled by destination section.
	//
	// The two layouts disagree: the generator's buffer is column-major
	// (x << 11 | z << 7 | y, so a column is 128 contiguous bytes) while a section
	// stores (y << 8 | z << 4 | x, so stepping Y jumps 256 bytes). Walking whole
	// columns therefore reads perfectly and writes 32768 scattered bytes spread
	// over all eight sections -- a 32 KB working set against the R5900's 8 KB data
	// cache, so essentially every write misses to main memory.
	//
	// Swapping the loops alone just moves the miss to the read side. Tiling fixes
	// both: one section's block array is 4 KB, so it stays resident while the 16 Y
	// values of every column are written into it, and each column still reads its
	// 16 source bytes contiguously.
	//
	// Order is unchanged in every way that matters. Sections are visited bottom-up
	// and Y ascends within one, so heightMap still ends on the highest opaque
	// block of each column, and the two imported counters are sums.
#if PLATFORM_DSI
	const unsigned long long dsiFillStartUs = PlatformCompat::getMonotonicMicros();
#endif
#if PLATFORM_DSI
	// DSi: the same walk with the per-voxel work cut down -- log e7e9c666 has
	// this constructor ("BuildChunk") at 17.5 ms per generated chunk, one
	// atomic step, ~70 cycles for each of the 32768 voxels. The id -> (counts
	// for random ticks, is opaque) answers come from one 256-entry table built
	// once instead of four lookups with their range checks, the section's block
	// array is written through its raw pointer, and each column is read from
	// its own 128-byte run. Same visiting order, same writes, same counters.
	static byte_t s_importFlags[256]; // bit 0 random tick on load, bit 1 blocks light, bit 2 non-air
	// Per id: 1 (a block) + (random tick on load) << 16, so one add counts
	// both, and four of them a whole word.
	static std::uint32_t s_importCounts[256];
	static bool s_importFlagsReady = false;
	if (!s_importFlagsReady)
	{
		for (int_t id = 1; id < 256; ++id)
		{
			byte_t flags = 4; // any non-air id (the block count)
			if (id < Block::BLOCK_REGISTRY_SIZE && Block::blocksList[id] != nullptr && Block::tickOnLoad[id])
				flags |= 1;
			if (validBlockId(id) && Block::lightOpacity[id] != 0)
				flags |= 2;
			s_importFlags[id] = flags;
			s_importCounts[id] = 1u | (static_cast<std::uint32_t>(flags & 1) << 16);
		}
		s_importFlagsReady = true;
	}
	const bool wholeColumns = blockCount >= static_cast<std::size_t>(16 * 16 * 128);
	// The word path below loads 16-byte column runs as words: whole columns and
	// 4-aligned buffers (the generator's are heap vectors).
	const bool wordAligned = wholeColumns &&
		(reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u &&
		(metadata == nullptr || (reinterpret_cast<std::uintptr_t>(metadata) & 3u) == 0u);
	// Log b556c8e9 (build b125825): the import loop itself is the BuildChunk
	// cost -- fill=16.1 ms of 15.9 ms per chunk, counts and height map ~0. It is
	// memory-bound: source index is x << 11 | z << 7 | y (a column is 128
	// contiguous bytes), destination (y & 15) << 8 | z << 4 | x. The loop used
	// to walk x outermost, so for every (x, z) column the 16 destination bytes
	// landed 256 bytes apart in 16 different cache lines, over a 4 KB section
	// array in a 4 KB data cache -- nearly every write a miss to main RAM
	// (~65 cycles per voxel). Now z is outermost: for one z the destination
	// touches 16 rows (one per y plane, 16 bytes each, two z rows to a 32-byte
	// line), all of which stay cached while x runs across them, and each source
	// column (16 aligned bytes) is read once, as four words -- an all-air
	// column, most of the world above ground, costs four loads and a compare.
	// Chunk-local decoration knows which columns it wrote non-zero metadata
	// to (ChunkLocalDecorationTarget::metadataColumns()): the word path reads
	// only those, and none at all when there are none.
	const std::uint32_t *metaColumns = metadata != nullptr && worldObj != nullptr
		? worldObj->chunkLocalMetadataColumns(metadata) : nullptr;
	const std::uint8_t *wordMetadata = reinterpret_cast<const std::uint8_t *>(metadata);
	if (metaColumns != nullptr)
	{
		std::uint32_t any = 0;
		for (int_t word = 0; word < 8; ++word)
			any |= metaColumns[word];
		if (any == 0u)
			wordMetadata = nullptr;
	}
	for (int_t sectionIndex = firstSection; sectionIndex < endSection; ++sectionIndex)
	{
		const int_t sectionBaseY = sectionIndex << 4;
		if (sectionBaseY >= sourceHeight)
			break;
		const int_t sectionTopY = std::min(sectionBaseY + 16, sourceHeight);
		const int_t sectionRows = sectionTopY - sectionBaseY;
		byte_t *sectionData = nullptr;
		NibbleArray *sectionMeta = nullptr;
		int_t blockTotal = 0;
		int_t tickTotal = 0;

		// Freshly allocated sections (ensureBlockStorage()) keep their metadata
		// as NIBBLE_DEPTH_BITS = 4 nibbles, index y << 8 | z << 4 | x.
		static_assert(ExtendedBlockStorage::NIBBLE_DEPTH_BITS == 4, "metadata row layout");
		if (wordAligned && sectionRows == 16)
		{
			// See dsi/world/DsiChunkImport.h.
			const std::uint32_t acc = DsiChunkImport::importSection(
				reinterpret_cast<const std::uint8_t *>(blocks), wordMetadata,
				sectionBaseY, s_importCounts,
				[&](std::uint8_t *&ids, std::uint8_t *&nibbles)
				{
					const unsigned long long allocStartUs = PlatformCompat::getMonotonicMicros();
					ExtendedBlockStorage *storage = ensureBlockStorage(sectionIndex);
					sectionData = storage->func_48692_g().data();
					sectionMeta = &storage->func_48697_j();
					ids = reinterpret_cast<std::uint8_t *>(sectionData);
					nibbles = reinterpret_cast<std::uint8_t *>(sectionMeta->data.data());
					g_dsiBuildChunkAllocUs += PlatformCompat::getMonotonicMicros() - allocStartUs;
					++g_dsiBuildChunkAllocs;
					return true;
				}, metaColumns);
			blockTotal = static_cast<int_t>(acc & 0xffffu);
			tickTotal = static_cast<int_t>(acc >> 16);
		}
		else
		{
		for (int_t z = 0; z < 16; ++z)
		{
			for (int_t x = 0; x < 16; ++x)
			{
				const std::size_t columnBase = static_cast<std::size_t>(x << 11 | z << 7);
				if (!wholeColumns && columnBase + static_cast<std::size_t>(sectionBaseY) >= blockCount)
					continue;
				const byte_t *column = blocks + columnBase + sectionBaseY;
				if (sectionRows == 16 && wholeColumns)
				{
					std::uint32_t words[4];
					std::memcpy(words, column, 16);
					if ((words[0] | words[1] | words[2] | words[3]) == 0u)
						continue; // 16 air blocks
				}
				for (int_t row = 0; row < sectionRows; ++row)
				{
					const byte_t blockId = column[row];
					if (blockId == 0)
						continue;
					if (!wholeColumns && columnBase + static_cast<std::size_t>(sectionBaseY + row) >= blockCount)
						continue;
					const byte_t flags = s_importFlags[blockId & 0xff];
					++blockTotal;
					tickTotal += flags & 1;
#if PLATFORM_PRECOMPUTE_INITIAL_HEIGHTMAP
					if (flags & 2)
						heightMap[localColumnIndex(x, z)] = sectionBaseY + row + 1;
#endif
					if (sectionData == nullptr)
					{
						const unsigned long long allocStartUs = PlatformCompat::getMonotonicMicros();
						ExtendedBlockStorage *storage = ensureBlockStorage(sectionIndex);
						sectionData = storage->func_48692_g().data();
						sectionMeta = &storage->func_48697_j();
						g_dsiBuildChunkAllocUs += PlatformCompat::getMonotonicMicros() - allocStartUs;
						++g_dsiBuildChunkAllocs;
					}
					sectionData[(row << 8) | (z << 4) | x] = blockId;
					if (metadata != nullptr)
					{
						const byte_t blockMeta = metadata[columnBase + static_cast<std::size_t>(sectionBaseY + row)] & 0xf;
						if (blockMeta != 0)
							sectionMeta->set(x, row, z, blockMeta);
					}
				}
			}
		}
		}
#if PLATFORM_BULK_GENERATED_CHUNK_IMPORT
		importedBlockCounts[sectionIndex] = blockTotal;
		importedRandomTickCounts[sectionIndex] = tickTotal;
#else
		(void)blockTotal;
		(void)tickTotal;
#endif
	}
#if PLATFORM_PRECOMPUTE_INITIAL_HEIGHTMAP
	if (wordAligned && finish)
	{
		// The word path does not track heights; see topLightBlocker().
		for (int_t z = 0; z < 16; ++z)
		{
			for (int_t x = 0; x < 16; ++x)
			{
				const int top = DsiChunkImport::topLightBlocker(
					reinterpret_cast<const std::uint8_t *>(blocks) + static_cast<std::size_t>(x << 11 | z << 7),
					sourceHeight, reinterpret_cast<const std::uint8_t *>(s_importFlags));
				if (top >= 0)
					heightMap[localColumnIndex(x, z)] = top + 1;
			}
		}
	}
#endif
	(void)sectionBlocks;
	(void)sectionMetadata;
	const unsigned long long dsiFillEndUs = PlatformCompat::getMonotonicMicros();
#else
	for (int_t sectionIndex = firstSection; sectionIndex < endSection; ++sectionIndex)
	{
		const int_t sectionBaseY = sectionIndex << 4;
		if (sectionBaseY >= sourceHeight)
			break;
		const int_t sectionTopY = std::min(sectionBaseY + 16, sourceHeight);

		for (int_t x = 0; x < 16; ++x)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				for (int_t y = sectionBaseY; y < sectionTopY; ++y)
				{
					const std::size_t sourceIndex = static_cast<std::size_t>(x << 11 | z << 7 | y);
					if (sourceIndex >= blockCount)
						continue;

					const byte_t blockId = blocks[sourceIndex];
					if ((blockId & 0xff) == 0)
						continue;

					const int_t blockValue = blockId & 0xff;
#if PLATFORM_BULK_GENERATED_CHUNK_IMPORT
					++importedBlockCounts[sectionIndex];
					if (blockValue > 0 && blockValue < Block::BLOCK_REGISTRY_SIZE &&
					    Block::blocksList[blockValue] != nullptr && Block::tickOnLoad[blockValue])
					{
						++importedRandomTickCounts[sectionIndex];
					}
#endif

#if PLATFORM_PRECOMPUTE_INITIAL_HEIGHTMAP
					if (validBlockId(blockValue) && Block::lightOpacity[blockValue] != 0)
						heightMap[localColumnIndex(x, z)] = y + 1;
#endif

					std::vector<byte_t> *&sectionData = sectionBlocks[sectionIndex];
					if (sectionData == nullptr)
					{
						ExtendedBlockStorage *storage = ensureBlockStorage(sectionIndex);
						sectionData = &storage->func_48692_g();
						sectionMetadata[sectionIndex] = &storage->func_48697_j();
					}

					const std::size_t storageIndex = static_cast<std::size_t>(
						((y & 15) << 8) | (z << 4) | x);
					(*sectionData)[storageIndex] = blockId;
					if (metadata != nullptr && (metadata[sourceIndex] & 0xf) != 0)
						sectionMetadata[sectionIndex]->set(x, y & 15, z, metadata[sourceIndex] & 0xf);
				}
			}
		}
	}

#endif

	for (int_t section = firstSection; section < endSection; ++section)
	{
		if (storageArrays[section] == nullptr)
			continue;
#if PLATFORM_BULK_GENERATED_CHUNK_IMPORT
		storageArrays[section]->setBulkBlockCounts(
			importedBlockCounts[section], importedRandomTickCounts[section]);
#else
		storageArrays[section]->recalculateBlockCounts();
#endif
	}

#if PLATFORM_DSI
	const unsigned long long dsiCountEndUs = PlatformCompat::getMonotonicMicros();
#endif
#if PLATFORM_PRECOMPUTE_INITIAL_HEIGHTMAP
	if (!finish)
	{
#if PLATFORM_DSI
		g_dsiBuildChunkFillUs += dsiFillEndUs - dsiFillStartUs;
		g_dsiBuildChunkCountUs += dsiCountEndUs - dsiFillEndUs;
#endif
		return;
	}
	const int_t scanTop = std::min(getTopFilledSegment() + 15, WORLD_HEIGHT - 1);
	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t columnIndex = localColumnIndex(x, z);
			if (heightMap[columnIndex] != scanTop + 1)
				continue;

			heightMap[columnIndex] = 0;
			for (int_t y = scanTop - 1; y >= 0; --y)
			{
				if (getBlockLightOpacity(x, y, z) == 0)
					continue;
				heightMap[columnIndex] = y + 1;
				break;
			}
		}
	}
	initialHeightMapReady = true;
#endif
#if PLATFORM_DSI
	{
		const unsigned long long dsiEndUs = PlatformCompat::getMonotonicMicros();
		g_dsiBuildChunkFillUs += dsiFillEndUs - dsiFillStartUs;
		g_dsiBuildChunkCountUs += dsiCountEndUs - dsiFillEndUs;
		g_dsiBuildChunkHeightUs += dsiEndUs - dsiCountEndUs;
		++g_dsiBuildChunkCount;
	}
#endif
}

Chunk::~Chunk()
{
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
#if PLATFORM_ENTITY_QUERY_CACHE
		delete entityQueryCaches[section];
		entityQueryCaches[section] = nullptr;
#endif
		delete storageArrays[section];
		storageArrays[section] = nullptr;
	}
	++g_chunkSectionLayoutSerial;
}

bool Chunk::isAtLocation(int_t i, int_t j)
{
	return i == xPosition && j == zPosition;
}

int_t Chunk::getHeightValue(int_t i, int_t j)
{
	return heightMap[j << 4 | i];
}

int_t Chunk::getTopFilledSegment() const
{
	for (int_t section = SECTION_COUNT - 1; section >= 0; --section)
	{
		if (storageArrays[section] != nullptr)
			return storageArrays[section]->getYLocation();
	}
	return 0;
}

void Chunk::func_4143_d()
{
    // Intentionally empty in Minecraft 1.2.5.
}

int_t Chunk::compactSectionNibbles()
{
	int_t freed = 0;
	for (int_t s = 0; s < SECTION_COUNT; ++s)
	{
		ExtendedBlockStorage *section = storageArrays[s];
		if (section == nullptr)
			continue;
		const int_t before = (section->metadataNibbles().isUniform() ? 1 : 0) +
			(section->blocklightNibbles().isUniform() ? 1 : 0) + (section->skylightNibbles().isUniform() ? 1 : 0);
		freed += (section->compactNibbleArrays() - before) * (ExtendedBlockStorage::BLOCK_COUNT >> 1);
#if defined(DSI_NTR_BUILD) && !defined(DSI_NO_PACK_IDS)
		// Plain DS: a section of <= 16 ids keeps them at 0/1/2/4 bits a block.
		// (Build T: unpackRow() shifted a signed byte -- fixed, and packIds() now checks itself.)
		if (section->packIds())
			freed += ExtendedBlockStorage::BLOCK_COUNT - (int_t)section->packedIdBytes();
#endif
	}
	return freed;
}

ExtendedBlockStorage **Chunk::getBlockStorageArray()
{
	return storageArrays;
}

ExtendedBlockStorage *const *Chunk::getBlockStorageArray() const
{
	return storageArrays;
}

void Chunk::setStorageArrays(ExtendedBlockStorage *const *storage, int_t count)
{
    // Java replaces the section-array reference.  The C++ chunk owns individual
    // section objects, so transfer the supplied pointers while avoiding deletes
    // when a caller passes the chunk's current array back to itself.
    ExtendedBlockStorage *incoming[SECTION_COUNT] = {};
    const int_t limit = std::max<int_t>(0, std::min<int_t>(count, SECTION_COUNT));
    for (int_t section = 0; section < limit; ++section)
        incoming[section] = storage != nullptr ? storage[section] : nullptr;

    for (int_t section = 0; section < SECTION_COUNT; ++section)
    {
        if (storageArrays[section] != incoming[section])
            delete storageArrays[section];
        storageArrays[section] = incoming[section];
        ++blockSectionRevision[section];
        ++g_chunkSectionLayoutSerial;
#if PLATFORM_DSI
        noteWholeSection(section);
#endif
    }
}

ExtendedBlockStorage *Chunk::getBlockStorage(int_t sectionY)
{
	return sectionY >= 0 && sectionY < SECTION_COUNT ? storageArrays[sectionY] : nullptr;
}

const ExtendedBlockStorage *Chunk::getBlockStorage(int_t sectionY) const
{
	return sectionY >= 0 && sectionY < SECTION_COUNT ? storageArrays[sectionY] : nullptr;
}

ExtendedBlockStorage *Chunk::ensureBlockStorage(int_t sectionY)
{
	if (sectionY < 0 || sectionY >= SECTION_COUNT)
		return nullptr;
	if (storageArrays[sectionY] == nullptr)
	{
		storageArrays[sectionY] = new ExtendedBlockStorage(sectionY << 4);
		++g_chunkSectionLayoutSerial;
	}
	return storageArrays[sectionY];
}

void Chunk::clearBlockStorage(int_t sectionY)
{
	if (sectionY < 0 || sectionY >= SECTION_COUNT)
		return;
	delete storageArrays[sectionY];
	storageArrays[sectionY] = nullptr;
	++blockSectionRevision[sectionY];
	++g_chunkSectionLayoutSerial;
#if PLATFORM_DSI
	noteWholeSection(sectionY);
#endif
}

bool Chunk::isValidLocalPosition(int_t x, int_t y, int_t z) const
{
	return x >= 0 && x < 16 && y >= WorldHeight::MIN_Y && y < WORLD_HEIGHT && z >= 0 && z < 16;
}

void Chunk::initBlockLight()
{
}

void Chunk::generateHeightMap()
{
	const int_t top = getTopFilledSegment();
	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			precipitationHeightMap[x + (z << 4)] = -999;
			heightMap[z << 4 | x] = 0;
			for (int_t y = std::min(top + 15, WORLD_HEIGHT - 1); y > 0; --y)
			{
				const int_t blockId = getBlockID(x, y - 1, z);
				if (validBlockId(blockId) && Block::lightOpacity[blockId] != 0)
				{
					heightMap[z << 4 | x] = y;
					break;
				}
			}
		}
	}
	isModified = true;
}

void Chunk::generateSkylightMap()
{
	generateSkylightMap(nullptr);
}

PLATFORM_NTR_ARM_CODE void Chunk::generateSkylightMap(const std::uint32_t *columnMask)
{
	WORLD_LOAD_STAGE("generateSkylightMap");
	WorldLoadTrace::step("columns");
	const int_t top = getTopFilledSegment();
	const int_t scanTop = std::min(top + 15, WORLD_HEIGHT - 1);
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
	bool initialSkylightDirty[SECTION_COUNT] = {};
#endif
	const bool hasSky = worldObj != nullptr && worldObj->worldProvider != nullptr
		&& !worldObj->worldProvider->hasNoSky;

#if PLATFORM_PRECOMPUTE_INITIAL_HEIGHTMAP
	// Y-major skylight fill.
	//
	// Same values as the column-major form below, written in a different order.
	// The reason is the nibble index: ExtendedBlockStorage addresses skylight as
	// (y << 8 | z << 4 | x), so x is in the low bits and stepping Y jumps 256
	// nibbles -- 128 bytes. Walking a column therefore touches a different cache
	// line on every block, and this loop writes roughly 7700 of them per chunk
	// against the R5900's 8 KB data cache, so nearly all of them miss to main
	// memory. Walking a Y layer instead makes each layer 128 contiguous bytes and
	// a whole section's skylight 2 KB, which stays resident.
	//
	// Cost is 256 bytes of stack for the per-column running light value, which is
	// the state the column-major form kept in a register.
	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t columnIndex = z << 4 | x;
			if (!skylightColumnSelected(columnMask, columnIndex))
				continue;
			precipitationHeightMap[x + (z << 4)] = -999;

			if (columnMask != nullptr || !initialHeightMapReady)
			{
				heightMap[columnIndex] = 0;
				for (int_t y = scanTop; y > 0; --y)
				{
					if (getBlockLightOpacity(x, y - 1, z) != 0)
					{
						heightMap[columnIndex] = y;
						break;
					}
				}
			}
		}
	}

	if (hasSky && scanTop > 0)
	{
		// Clamped at 0 rather than allowed to go negative. Every phase below is
		// gated on light > 0 and none of them can raise it again, so a column that
		// reaches 0 is finished either way.
		byte_t columnLight[256] = {};
		// The column-major form stopped descending a column the moment its light
		// reached 0. Y-major has to track that across columns to keep the same
		// early exit, otherwise it would keep sweeping layers that write nothing.
		int_t liveColumns = 0;
		std::uint8_t liveList[256];
		int_t liveCount = 0;
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
		// Below scanTop and at or above every selected column's height, each
		// selected column is in phase 2 (open sky): the same light written on
		// every layer. Such a layer is one masked 128-byte nibble write
		// instead of 256 per-column passes -- the bulk of the air above the
		// terrain in a generated chunk.
		int_t openSkyFrom = 0;
		for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
		{
			if (skylightColumnSelected(columnMask, columnIndex) && heightMap[columnIndex] > openSkyFrom)
				openSkyFrom = heightMap[columnIndex];
		}
		typedef std::uint32_t __attribute__((may_alias)) SkyWord;
		SkyWord openValue[32];
		SkyWord openMask[32];
		bool openLayerReady = false;
		bool openLayerAny = false;
#if defined(DSI_NTR_BUILD)
		// The mixed layers below openSkyFrom (see the per-layer branch).
		bool mixedReady = false;
		SkyWord p2ValueWords[32];
		SkyWord p2MaskWords[32];
		std::uint8_t *const p2Value = reinterpret_cast<std::uint8_t *>(p2ValueWords);
		std::uint8_t *const p2Mask = reinterpret_cast<std::uint8_t *>(p2MaskWords);
		std::uint8_t p2Order[256];
		int_t p2Count = 0, p2Next = 0;
		std::uint8_t p3List[256];
		int_t p3Count = 0;
#endif
#endif

		for (int_t y = scanTop; y > 0; --y)
		{
			ExtendedBlockStorage *section = storageArrays[y >> 4];
			bool wroteLayer = false;
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
			if (y < scanTop && y >= openSkyFrom)
			{
				if (!openLayerReady)
				{
					std::uint8_t value[128] = {};
					std::uint8_t mask[128] = {};
					for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
					{
						const int_t light = columnLight[columnIndex];
						if (light <= 0 || !skylightColumnSelected(columnMask, columnIndex))
							continue;
						// columnIndex = z << 4 | x; the layer's nibble index is the same.
						const int_t shift = (columnIndex & 1) << 2;
						value[columnIndex >> 1] |= static_cast<std::uint8_t>(light << shift);
						mask[columnIndex >> 1] |= static_cast<std::uint8_t>(0xF << shift);
						openLayerAny = true;
					}
					std::memcpy(openValue, value, sizeof(value));
					std::memcpy(openMask, mask, sizeof(mask));
					openLayerReady = true;
				}
				if (openLayerAny && section != nullptr)
				{
					// A uniform array (no bytes yet) takes the per-nibble path,
					// which materialises it only if a value actually differs.
					const NibbleArray &skyView = section->skylightNibbles();
					if (!skyView.data.empty() && skyView.data.size() == 2048u)
					{
						NibbleArray &sky = section->getSkylightArray();
						SkyWord *layer = reinterpret_cast<SkyWord *>(sky.data.data() + ((y & 15) << 7));
						for (int_t w = 0; w < 32; ++w)
							layer[w] = (layer[w] & ~openMask[w]) | openValue[w];
					}
					else
					{
						for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
						{
							const int_t light = columnLight[columnIndex];
							if (light > 0 && skylightColumnSelected(columnMask, columnIndex))
								section->setExtSkylightValue(columnIndex & 15, y & 15, columnIndex >> 4, light);
						}
					}
					initialSkylightDirty[y >> 4] = true;
				}
				continue;
			}
#endif

			// Below scanTop only columns whose light is still above 0 can write
			// anything (every phase is gated on light > 0 and none raises it), so
			// those layers visit the live list -- ascending column index, the
			// order of the full z/x sweep -- instead of all 256 columns.
			// getBlockLightOpacity() of this layer's cells: the layer's section
			// is already at hand (y is in range and x/z local), so no bounds
			// checks or section lookup per cell.
			auto layerOpacity = [section, y](int_t x, int_t z) __attribute__((always_inline)) -> int_t
			{
				if (section == nullptr)
					return 0;
				const int_t id = section->getExtBlockID(x, y & 15, z);
				return validBlockId(id) ? Block::lightOpacity[id] : 0;
			};
			auto skyColumn = [&](const int_t columnIndex) __attribute__((always_inline))
			{
				const int_t x = columnIndex & 15;
				const int_t z = columnIndex >> 4;
				const int_t columnHeight = heightMap[columnIndex];
				int_t light = columnLight[columnIndex];

				// Phase 1: the topmost scanned block seeds the column.
				if (y == scanTop)
				{
					light = 15 - layerOpacity(x, z);
					if (light < 0)
						light = 0;
					columnLight[columnIndex] = (byte_t)light;
					if (light > 0)
						++liveColumns;
					// Only a value that changes dirties the section (an unchanged one
					// re-marked it and its neighbours for a rebuild that drew the same).
					if (light > 0 && section != nullptr && section->getExtSkylightValue(x, scanTop & 15, z) != light)
					{
						section->setExtSkylightValue(x, scanTop & 15, z, light);
						wroteLayer = true;
#if !PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
						worldObj->markBlockAsNeedsUpdate(JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), x), scanTop, JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), z));
#endif
					}
					// A column whose top block is opaque puts heightMap at
					// scanTop + 1, and the original ran its attenuating pass
					// over scanTop as well. Fall through to phase 3 for it.
					if (y > columnHeight - 1)
						return;
				}
				else if (y >= columnHeight)
				{
					// Phase 2: open sky above the column's own terrain. The
					// value does not change, so nothing is recomputed here.
					if (light > 0 && section != nullptr && section->getExtSkylightValue(x, y & 15, z) != light)
					{
						section->setExtSkylightValue(x, y & 15, z, light);
						wroteLayer = true;
#if !PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
						worldObj->markBlockAsNeedsUpdate(JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), x), y, JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), z));
#endif
					}
					return;
				}

				// Phase 3: below the column's terrain, attenuate per block.
				if (light <= 0)
					return;
				light -= layerOpacity(x, z);
				if (light < 0)
					light = 0;
				columnLight[columnIndex] = (byte_t)light;
				if (light <= 0)
					--liveColumns;
				if (light > 0 && section != nullptr && section->getExtSkylightValue(x, y & 15, z) != light)
				{
					section->setExtSkylightValue(x, y & 15, z, light);
					wroteLayer = true;
#if !PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
					worldObj->markBlockAsNeedsUpdate(JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), x), y, JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), z));
#endif
				}
			};
			if (y == scanTop)
			{
				for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
				{
					if (!skylightColumnSelected(columnMask, columnIndex))
						continue;
					skyColumn(columnIndex);
					if (columnLight[columnIndex] > 0)
						liveList[liveCount++] = static_cast<std::uint8_t>(columnIndex);
				}
			}
			else
			{
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
				// Phase 2 (open sky above the column's own terrain) only
				// writes the column's unchanging light: on a section whose
				// skylight bytes exist, all such cells of the layer go in as
				// masked words, the same values, the section's write count
				// raised once per nibble that changes (as the per-cell sets
				// did). The phase 3 cells take the per-cell path.
				bool layerWords = false;
				if (section != nullptr)
				{
					const NibbleArray &skyView = section->skylightNibbles();
					layerWords = !skyView.data.empty() && skyView.data.size() == 2048u;
				}
				SkyWord phase2ValueWords[32];
				SkyWord phase2MaskWords[32];
				bool phase2Any = false;
				if (layerWords)
				{
					for (int_t w = 0; w < 32; ++w)
						phase2ValueWords[w] = phase2MaskWords[w] = 0u;
				}
#endif
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES && defined(DSI_NTR_BUILD)
				// The live columns still in open sky (y >= their height) keep
				// their light from layer to layer: their nibbles are kept as
				// words (p2Value/p2Mask), and each leaves them, for the per-cell
				// list (p3List), on the first layer below its height -- the
				// columns sorted by height, highest first. Per layer only the
				// columns under their terrain are visited one by one.
				if (!mixedReady)
				{
					mixedReady = true;
					for (int_t w = 0; w < 32; ++w)
						p2ValueWords[w] = p2MaskWords[w] = 0u;
					// Counting sort of the open-sky columns by height, descending.
					std::uint16_t byHeight[130] = {};
					for (int_t i = 0; i < liveCount; ++i)
					{
						const int_t columnIndex = liveList[i];
						if (y >= heightMap[columnIndex])
							++byHeight[heightMap[columnIndex]];
						else
							p3List[p3Count++] = static_cast<std::uint8_t>(columnIndex);
					}
					std::uint16_t start[130];
					std::uint16_t at = 0;
					for (int_t h = 129; h >= 0; --h)
					{
						start[h] = at;
						at = static_cast<std::uint16_t>(at + byHeight[h]);
					}
					for (int_t i = 0; i < liveCount; ++i)
					{
						const int_t columnIndex = liveList[i];
						if (y < heightMap[columnIndex])
							continue;
						p2Order[start[heightMap[columnIndex]]++] = static_cast<std::uint8_t>(columnIndex);
						const int_t shift = (columnIndex & 1) << 2;
						p2Value[columnIndex >> 1] |= static_cast<std::uint8_t>(columnLight[columnIndex] << shift);
						p2Mask[columnIndex >> 1] |= static_cast<std::uint8_t>(0xF << shift);
					}
					p2Count = at;
					p2Next = 0;
				}
				// Columns whose terrain starts at this layer go per cell.
				while (p2Next < p2Count && heightMap[p2Order[p2Next]] > y)
				{
					const int_t columnIndex = p2Order[p2Next++];
					const int_t shift = (columnIndex & 1) << 2;
					p2Value[columnIndex >> 1] &= static_cast<std::uint8_t>(~(0xF << shift));
					p2Mask[columnIndex >> 1] &= static_cast<std::uint8_t>(~(0xF << shift));
					p3List[p3Count++] = static_cast<std::uint8_t>(columnIndex);
				}
				{
					int_t kept = 0;
					for (int_t i = 0; i < p3Count; ++i)
					{
						const int_t columnIndex = p3List[i];
						skyColumn(columnIndex);
						if (columnLight[columnIndex] > 0)
							p3List[kept++] = static_cast<std::uint8_t>(columnIndex);
					}
					p3Count = kept;
				}
				if (p2Next < p2Count)
				{
					if (layerWords)
					{
						for (int_t w = 0; w < 32; ++w)
						{
							phase2ValueWords[w] = p2ValueWords[w];
							phase2MaskWords[w] = p2MaskWords[w];
						}
						phase2Any = true;
					}
					else
					{
						for (int_t i = p2Next; i < p2Count; ++i)
							skyColumn(p2Order[i]);
					}
				}
#else
				int_t kept = 0;
				for (int_t i = 0; i < liveCount; ++i)
				{
					const int_t columnIndex = liveList[i];
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
					if (layerWords && y >= heightMap[columnIndex])
					{
						// Live columns have light > 0; phase 2 leaves it as is.
						std::uint8_t *const phase2Value = reinterpret_cast<std::uint8_t *>(phase2ValueWords);
						std::uint8_t *const phase2Mask = reinterpret_cast<std::uint8_t *>(phase2MaskWords);
						const int_t shift = (columnIndex & 1) << 2;
						phase2Value[columnIndex >> 1] |= static_cast<std::uint8_t>(columnLight[columnIndex] << shift);
						phase2Mask[columnIndex >> 1] |= static_cast<std::uint8_t>(0xF << shift);
						phase2Any = true;
						liveList[kept++] = static_cast<std::uint8_t>(columnIndex);
						continue;
					}
#endif
					skyColumn(columnIndex);
					if (columnLight[columnIndex] > 0)
						liveList[kept++] = static_cast<std::uint8_t>(columnIndex);
				}
				liveCount = kept;
#endif
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
				if (phase2Any)
				{
					// section->skylightNibbles() is the same array; written in
					// place without getSkylightArray()'s bulk-write bump.
					SkyWord *layer = reinterpret_cast<SkyWord *>(const_cast<byte_t *>(
						section->skylightNibbles().data.data()) + ((y & 15) << 7));
					std::uint32_t changedNibbles = 0;
					for (int_t w = 0; w < 32; ++w)
					{
						const SkyWord before = layer[w];
						const SkyWord after = (before & ~phase2MaskWords[w]) | phase2ValueWords[w];
						SkyWord diff = before ^ after;
						if (diff == 0u)
							continue;
						layer[w] = after;
						diff |= diff >> 1;
						diff |= diff >> 2;
						diff &= 0x11111111u;
						changedNibbles += static_cast<std::uint32_t>(__builtin_popcount(diff));
					}
					if (changedNibbles != 0u)
					{
						section->dsiWriteSerial += changedNibbles;
						wroteLayer = true;
					}
				}
#endif
			}

#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
			if (wroteLayer)
				initialSkylightDirty[y >> 4] = true;
#else
			(void)wroteLayer;
#endif

			if (liveColumns <= 0)
				break;
		}
	}

	initialHeightMapReady = false;
#else
	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t columnIndex = z << 4 | x;
			if (!skylightColumnSelected(columnMask, columnIndex))
				continue;
			precipitationHeightMap[x + (z << 4)] = -999;

			{
				heightMap[columnIndex] = 0;
				for (int_t y = scanTop; y > 0; --y)
				{
					if (getBlockLightOpacity(x, y - 1, z) != 0)
					{
						heightMap[columnIndex] = y;
						break;
					}
				}
			}

			if (!hasSky)
				continue;

			int_t light = 15;
			for (int_t lightY = scanTop; lightY > 0 && light > 0; --lightY)
			{
				light -= getBlockLightOpacity(x, lightY, z);
				if (light <= 0)
					continue;
				ExtendedBlockStorage *section = storageArrays[lightY >> 4];
				if (section != nullptr)
				{
					section->setExtSkylightValue(x, lightY & 15, z, light);
#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
					initialSkylightDirty[lightY >> 4] = true;
#else
					worldObj->markBlockAsNeedsUpdate(JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), x), lightY, JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), z));
#endif
				}
			}
		}
	}
#endif

#if PLATFORM_BATCH_INITIAL_SKYLIGHT_RENDER_UPDATES
	WorldLoadTrace::step("markBlocksDirty");
	if (worldObj != nullptr)
	{
		const int_t worldX0 = JavaArithmetic::intShl(xPosition, 4);
		const int_t worldZ0 = JavaArithmetic::intShl(zPosition, 4);
		for (int_t sectionIndex = 0; sectionIndex < SECTION_COUNT; ++sectionIndex)
		{
			if (!initialSkylightDirty[sectionIndex])
				continue;
			const int_t minY = sectionIndex << 4;
			const int_t maxY = std::min(minY + 15, WORLD_HEIGHT - 1);
			worldObj->markBlocksDirty(worldX0, minY, worldZ0, worldX0 + 15, maxY, worldZ0 + 15);
		}
	}
#endif

	WorldLoadTrace::step("propagateOcclusion");
	isModified = true;
#if PLATFORM_SEED_GAP_LIGHTING_ON_RELIGHT || PLATFORM_RUNTIME_JAVA_TERRAIN
	// Java 1.2.5 worlds have overhangs lit only from the side: seed the gap
	// pass the heightmap generator's worlds can do without.
	if (PLATFORM_SEED_GAP_LIGHTING_ON_RELIGHT || WorldGenProfile::javaTerrain())
	{
	if (columnMask == nullptr)
	{
		std::fill(updateSkylightColumnBits, updateSkylightColumnBits + 8, 0xFFFFFFFFu);
	}
	else
	{
		for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
		{
			if (skylightColumnSelected(columnMask, columnIndex))
				markSkylightColumn(columnIndex);
		}
	}
	isGapLightingUpdated = true;
	}
#endif
}

void Chunk::onChunkLoadData()
{
}

void Chunk::propagateSkylightOcclusion(int_t i, int_t j)
{
	markSkylightColumn(i + j * 16);
	isGapLightingUpdated = true;
}

int_t Chunk::skylightNeighbourHeight(int_t worldX, int_t worldZ) const
{
	// Same value World::getHeightValue produces, without the two provider hash
	// lookups it spends resolving a column this chunk already owns. The world
	// border guard is reproduced because World applies it before the lookup; the
	// residency guard it applies next is implied here, since updateSkylight_do
	// only runs once this chunk's own neighbourhood is known to be loaded.
	if (worldX >= -30000000 && worldZ >= -30000000 && worldX < 30000000 && worldZ < 30000000
		&& JavaArithmetic::intShr(worldX, 4) == xPosition
		&& JavaArithmetic::intShr(worldZ, 4) == zPosition)
	{
		return heightMap[(worldZ & 15) << 4 | (worldX & 15)];
	}
	return worldObj != nullptr ? worldObj->getHeightValue(worldX, worldZ) : 0;
}

bool Chunk::skylightNeighboursLoaded(int_t worldX, int_t worldZ,
                                     const SkylightNeighbourhood *neighbourhood) const
{
	if (worldObj == nullptr)
		return false;
	if (neighbourhood == nullptr)
		return worldObj->doChunksNearChunkExist(worldX, 0, worldZ, 16);

	// The rectangle World::checkChunksExist walks for range 16. Its Y guard is
	// unconditionally satisfied at y == 0, so only the horizontal span matters.
	const int_t minChunkX = JavaArithmetic::intShr(JavaArithmetic::intSub(worldX, 16), 4);
	const int_t maxChunkX = JavaArithmetic::intShr(JavaArithmetic::intAdd(worldX, 16), 4);
	const int_t minChunkZ = JavaArithmetic::intShr(JavaArithmetic::intSub(worldZ, 16), 4);
	const int_t maxChunkZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(worldZ, 16), 4);

	for (int_t chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
	{
		for (int_t chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
		{
			const int_t dx = JavaArithmetic::intSub(chunkX, neighbourhood->originChunkX);
			const int_t dz = JavaArithmetic::intSub(chunkZ, neighbourhood->originChunkZ);
			const bool inMemo = dx >= -SkylightNeighbourhood::RADIUS && dx <= SkylightNeighbourhood::RADIUS
				&& dz >= -SkylightNeighbourhood::RADIUS && dz <= SkylightNeighbourhood::RADIUS;
			// Outside the memoised window the answer is still authoritative, just
			// uncached. The scan cannot reach here from this chunk's own columns, so
			// this is a correctness guard rather than a hot path.
			const bool loaded = inMemo
				? neighbourhood->loaded[(dz + SkylightNeighbourhood::RADIUS) * SkylightNeighbourhood::AXIS
				                        + (dx + SkylightNeighbourhood::RADIUS)]
				: worldObj->chunkExists(chunkX, chunkZ);
			if (!loaded)
				return false;
		}
	}
	return true;
}

void Chunk::updateSkylight_do()
{
	if (worldObj == nullptr || !worldObj->doChunksNearChunkExist(JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), 8), 0, JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), 8), 16))
		return;

	// Resolved once for the whole pass. Nothing below can load or drop a chunk --
	// World::getHeightValue refuses to generate and scheduleLightingUpdate only
	// enqueues -- so these answers stay valid until the scan ends.
	SkylightNeighbourhood neighbourhood;
	neighbourhood.originChunkX = xPosition;
	neighbourhood.originChunkZ = zPosition;
	for (int_t dz = -SkylightNeighbourhood::RADIUS; dz <= SkylightNeighbourhood::RADIUS; ++dz)
	{
		for (int_t dx = -SkylightNeighbourhood::RADIUS; dx <= SkylightNeighbourhood::RADIUS; ++dx)
		{
			const int_t slot = (dz + SkylightNeighbourhood::RADIUS) * SkylightNeighbourhood::AXIS
			                 + (dx + SkylightNeighbourhood::RADIUS);
			neighbourhood.loaded[slot] = worldObj->chunkExists(
				JavaArithmetic::intAdd(xPosition, dx), JavaArithmetic::intAdd(zPosition, dz));
		}
	}

	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t index = x + z * 16;
			if (!skylightColumnPending(index))
				continue;
			clearSkylightColumn(index);

			const int_t height = getHeightValue(x, z);
			const int_t worldX = JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), x);
			const int_t worldZ = JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), z);
			int_t neighborHeight = skylightNeighbourHeight(worldX - 1, worldZ);
			neighborHeight = std::min(neighborHeight, skylightNeighbourHeight(worldX + 1, worldZ));
			neighborHeight = std::min(neighborHeight, skylightNeighbourHeight(worldX, worldZ - 1));
			neighborHeight = std::min(neighborHeight, skylightNeighbourHeight(worldX, worldZ + 1));

			checkSkylightNeighborHeight(worldX, worldZ, neighborHeight, &neighbourhood);
			checkSkylightNeighborHeight(worldX - 1, worldZ, height, &neighbourhood);
			checkSkylightNeighborHeight(worldX + 1, worldZ, height, &neighbourhood);
			checkSkylightNeighborHeight(worldX, worldZ - 1, height, &neighbourhood);
			checkSkylightNeighborHeight(worldX, worldZ + 1, height, &neighbourhood);
		}
	}
	isGapLightingUpdated = false;
}

void Chunk::checkSkylightNeighborHeight(int_t i, int_t j, int_t k,
                                        const SkylightNeighbourhood *neighbourhood)
{
	if (worldObj == nullptr)
		return;
	const int_t height = skylightNeighbourHeight(i, j);
	if (height > k)
		updateSkylightNeighborHeight(i, j, k, height + 1, neighbourhood);
	else if (height < k)
		updateSkylightNeighborHeight(i, j, height, k + 1, neighbourhood);
}

void Chunk::updateSkylightNeighborHeight(int_t i, int_t j, int_t minY, int_t maxY,
                                         const SkylightNeighbourhood *neighbourhood)
{
	if (worldObj == nullptr || maxY <= minY || !skylightNeighboursLoaded(i, j, neighbourhood))
		return;
	minY = std::max(minY, WorldHeight::MIN_Y);
	maxY = std::min(maxY, WORLD_HEIGHT);
	if (maxY <= minY)
		return;
	worldObj->scheduleLightingUpdate(EnumSkyBlock::Sky, i, minY, j, i, maxY - 1, j);
	isModified = true;
}

void Chunk::relightBlock(int_t i, int_t j, int_t k)
{
	const int_t columnIndex = k << 4 | i;
	const int_t oldHeight = heightMap[columnIndex];
	int_t newHeight = std::max(j, oldHeight);
	while (newHeight > 0 && getBlockLightOpacity(i, newHeight - 1, k) == 0)
		--newHeight;
	if (newHeight == oldHeight)
		return;

	if (worldObj != nullptr)
		worldObj->markBlocksDirtyVertical(i, k, newHeight, oldHeight);
	heightMap[columnIndex] = newHeight;

	const int_t worldX = JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), i);
	const int_t worldZ = JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), k);
	if (worldObj != nullptr && worldObj->worldProvider != nullptr && !worldObj->worldProvider->hasNoSky)
	{
		// markBlocksDirtyVertical() above already dirtied every renderer section
		// touching [newHeight, oldHeight] in one call (it buckets by 16-block
		// renderer sections, so a single call there covers each touched section
		// exactly once regardless of the height delta). The two loops below
		// only need to write the actual skylight values -- re-marking each
		// individual Y here was hitting the very same renderer sections again,
		// once per Y instead of once per section.
		if (newHeight < oldHeight)
		{
			for (int_t y = newHeight; y < oldHeight; ++y)
			{
				ExtendedBlockStorage *section = storageArrays[y >> 4];
				if (section != nullptr)
					section->setExtSkylightValue(i, y & 15, k, 15);
			}
		}
		else
		{
			for (int_t y = oldHeight; y < newHeight; ++y)
			{
				ExtendedBlockStorage *section = storageArrays[y >> 4];
				if (section != nullptr)
					section->setExtSkylightValue(i, y & 15, k, 0);
			}
		}

		int_t light = 15;
		int_t scanY = newHeight;
		while (scanY > 0 && light > 0)
		{
			--scanY;
			int_t opacity = getBlockLightOpacity(i, scanY, k);
			if (opacity == 0)
				opacity = 1;
			light = std::max(0, light - opacity);
			ExtendedBlockStorage *section = storageArrays[scanY >> 4];
			if (section != nullptr)
				section->setExtSkylightValue(i, scanY & 15, k, light);
		}

		const int_t low = std::min(oldHeight, newHeight);
		const int_t high = std::max(oldHeight, newHeight);
		updateSkylightNeighborHeight(worldX - 1, worldZ, low, high, nullptr);
		updateSkylightNeighborHeight(worldX + 1, worldZ, low, high, nullptr);
		updateSkylightNeighborHeight(worldX, worldZ - 1, low, high, nullptr);
		updateSkylightNeighborHeight(worldX, worldZ + 1, low, high, nullptr);
		updateSkylightNeighborHeight(worldX, worldZ, low, high, nullptr);
	}
	isModified = true;
}

int_t Chunk::getBlockLightOpacity(int_t i, int_t j, int_t k)
{
	const int_t blockId = getBlockID(i, j, k);
	return validBlockId(blockId) ? Block::lightOpacity[blockId] : 0;
}

int_t Chunk::getBlockID(int_t i, int_t j, int_t k)
{
	if (!isValidLocalPosition(i, j, k))
		return 0;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	return section != nullptr ? section->getExtBlockID(i, j & 15, k) : 0;
}

int_t Chunk::getBlockMetadata(int_t i, int_t j, int_t k)
{
	if (!isValidLocalPosition(i, j, k))
		return 0;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	return section != nullptr ? section->getExtBlockMetadata(i, j & 15, k) : 0;
}

// Bumped by every block id or metadata write through a chunk (see Chunk.h).
unsigned g_dsiChunkWriteSerial = 1;
unsigned g_chunkSectionLayoutSerial = 1;

bool Chunk::setBlockID(int_t i, int_t j, int_t k, int_t l)
{
	return setBlockIDWithMetadata(i, j, k, l, 0);
}

bool Chunk::setBlockIDWithMetadata(int_t i, int_t j, int_t k, int_t l, int_t i1)
{
	++g_dsiChunkWriteSerial;
	if (!isValidLocalPosition(i, j, k) || !validBlockId(l))
		return false;

	const int_t columnIndex = localColumnIndex(i, k);
	if (j >= precipitationHeightMap[columnIndex] - 1)
		precipitationHeightMap[columnIndex] = -999;

	const int_t oldHeight = heightMap[columnIndex];
	// isValidLocalPosition(i, j, k) already succeeded above, so the old id/
	// metadata can be read through one section lookup instead of going
	// through getBlockID()/getBlockMetadata(), which would each redo that
	// same validity check and their own separate storageArrays[j >> 4] fetch
	// (a third one right below, at the section-creation check) for values
	// this function needs anyway.
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	const int_t oldId = section != nullptr ? section->getExtBlockID(i, j & 15, k) : 0;
	if (oldId == l)
	{
		const int_t oldMetadata = section != nullptr ? section->getExtBlockMetadata(i, j & 15, k) : 0;
		if (oldMetadata == i1)
			return false;
	}

	bool createdAboveHeight = false;
	if (section == nullptr)
	{
		if (l == 0)
			return false;
		section = ensureBlockStorage(j >> 4);
		createdAboveHeight = j >= oldHeight;
	}

	section->setExtBlockID(i, j & 15, k, l);
	const int_t worldX = JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), i);
	const int_t worldZ = JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), k);

	if (oldId != 0 && validBlockId(oldId) && Block::blocksList[oldId] != nullptr)
	{
		if (worldObj != nullptr && !worldObj->multiplayerWorld)
			Block::blocksList[oldId]->onBlockRemoval(worldObj, worldX, j, worldZ);
		else if (oldId != l && Block::isBlockContainer[oldId] && worldObj != nullptr)
			worldObj->removeBlockTileEntity(worldX, j, worldZ);
	}

	if (section->getExtBlockID(i, j & 15, k) != l)
		return false;

	section->setExtBlockMetadata(i, j & 15, k, i1);
	// Same opacity and same emission: the height map and both light fields are
	// what they were (stone to ore, dirt to sand, water to ice, air to a snow
	// layer). The relight and two queued light updates per block were most of
	// what populate's ore veins, sand disks and snow pass cost.
	const bool lightUnchanged = !createdAboveHeight && validBlockId(oldId) &&
		Block::lightOpacity[oldId] == Block::lightOpacity[l] && Block::lightValue[oldId] == Block::lightValue[l];
	if (createdAboveHeight)
	{
		// Deferred to endPopulationFastPath() when this write is part of the
		// active population step: see Chunk.h's skylightRegenPending for why.
		if (worldObj != nullptr && worldObj->isPopulationFastPathChunk(this))
			skylightRegenPending = true;
		else
			generateSkylightMap();
	}
	else if (!lightUnchanged)
	{
		if (Block::lightOpacity[l] > 0)
		{
			if (j >= oldHeight)
				relightBlock(i, j + 1, k);
		}
		else if (j == oldHeight - 1)
		{
			relightBlock(i, j, k);
		}
		propagateSkylightOcclusion(i, k);
	}

	if (worldObj != nullptr && !lightUnchanged)
	{
		worldObj->scheduleLightingUpdate(EnumSkyBlock::Block, worldX, j, worldZ, worldX, j, worldZ);
		if (!worldObj->worldProvider->hasNoSky)
			worldObj->scheduleLightingUpdate(EnumSkyBlock::Sky, worldX, j, worldZ, worldX, j, worldZ);
	}

	if (l != 0 && Block::blocksList[l] != nullptr)
	{
		if (worldObj != nullptr && !worldObj->multiplayerWorld)
			Block::blocksList[l]->onBlockAdded(worldObj, worldX, j, worldZ);

		if (Block::isBlockContainer[l] && worldObj != nullptr)
		{
			TileEntity *tileEntity = getChunkBlockTileEntity(i, j, k);
			if (tileEntity == nullptr)
			{
				BlockContainer *container = dynamic_cast<BlockContainer *>(Block::blocksList[l]);
				if (container != nullptr)
				{
					tileEntity = container->getBlockEntity();
					worldObj->setBlockTileEntity(worldX, j, worldZ, tileEntity);
				}
			}

			if (tileEntity != nullptr)
				tileEntity->updateContainingBlockInfo();
		}
	}
	else if (oldId > 0 && validBlockId(oldId) && Block::isBlockContainer[oldId])
	{
		TileEntity *tileEntity = getChunkBlockTileEntity(i, j, k);
		if (tileEntity != nullptr)
			tileEntity->updateContainingBlockInfo();
	}

	++blockSectionRevision[j >> 4];
#if PLATFORM_DSI
	noteChange(i, j, k);
#endif
	isModified = true;
#if PLATFORM_SAVE_RUNTIME_CHUNK_EDITS_ON_UNLOAD
	if (worldObj == nullptr || !worldObj->isPopulationFastPathChunk(this))
		markRuntimeSaveRequired();
#endif
	return true;
}

bool Chunk::setVegetationBlockIDWithMetadataForPopulation(int_t i, int_t j, int_t k,
	                                                       int_t blockId, int_t metadata)
{
	++g_dsiChunkWriteSerial;
	if (!isValidLocalPosition(i, j, k) || !validBlockId(blockId))
		return false;

	if (worldObj == nullptr || !worldObj->isPopulationFastPathChunk(this))
		return setBlockIDWithMetadata(i, j, k, blockId, metadata);

	const int_t oldId = getBlockID(i, j, k);
	const int_t oldMetadata = getBlockMetadata(i, j, k);
	if (oldId == blockId && oldMetadata == metadata)
		return false;

	const bool safeOldBlock = oldId == 0;
	if (!safeOldBlock)
		return setBlockIDWithMetadata(i, j, k, blockId, metadata);

	ExtendedBlockStorage *section = storageArrays[j >> 4];
	if (section == nullptr)
	{
		if (blockId == 0)
			return false;
		section = ensureBlockStorage(j >> 4);
		if (section == nullptr)
			return false;
	}

	const int_t columnIndex = localColumnIndex(i, k);
	precipitationHeightMap[columnIndex] = -999;
	section->setExtBlockID(i, j & 15, k, blockId);
	section->setExtBlockMetadata(i, j & 15, k, metadata);

	const bool changesLight = Block::lightOpacity[oldId] != Block::lightOpacity[blockId] ||
	                          Block::lightValue[oldId] != Block::lightValue[blockId];
	if (changesLight)
	{
		if (Block::lightOpacity[blockId] > 0 && j >= heightMap[columnIndex])
			heightMap[columnIndex] = j + 1;
		populationSkylightDirty[columnIndex >> 5] |= 1u << (columnIndex & 31);
		skylightRegenPending = true;
#if PLATFORM_DSI
		noteLightColumn(i, j, k);
#endif
	}
	++blockSectionRevision[j >> 4];
#if PLATFORM_DSI
	noteChange(i, j, k);
#endif
	isModified = true;
	return true;
}

int_t Chunk::flushPopulationSkylightColumns()
{
	if (!skylightRegenPending)
		return 0;

	int_t dirtyColumns = 0;
	for (int_t columnIndex = 0; columnIndex < 256; ++columnIndex)
	{
		if (skylightColumnSelected(populationSkylightDirty, columnIndex))
			++dirtyColumns;
	}

	if (dirtyColumns > 0)
		generateSkylightMap(populationSkylightDirty);

	std::fill(populationSkylightDirty, populationSkylightDirty + 8, 0u);
	skylightRegenPending = false;
	return dirtyColumns;
}

bool Chunk::replaceBlockIDForPopulation(int_t i, int_t j, int_t k,
	                                    int_t expectedId, int_t newId)
{
	++g_dsiChunkWriteSerial;
	if (!isValidLocalPosition(i, j, k) || !validBlockId(newId) || expectedId == newId)
		return false;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	if (section == nullptr || section->getExtBlockID(i, j & 15, k) != expectedId)
		return false;
	section->setExtBlockID(i, j & 15, k, newId);
	section->setExtBlockMetadata(i, j & 15, k, 0);
	++blockSectionRevision[j >> 4];
#if PLATFORM_DSI
	noteChange(i, j, k);
#endif
	isModified = true;
	return true;
}

bool Chunk::setBlockMetadata(int_t i, int_t j, int_t k, int_t l)
{
	++g_dsiChunkWriteSerial;
	if (!isValidLocalPosition(i, j, k))
		return false;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	if (section == nullptr)
		return false;
	const int_t oldMetadata = section->getExtBlockMetadata(i, j & 15, k);
	if (oldMetadata == l)
		return false;

	section->setExtBlockMetadata(i, j & 15, k, l);
	++blockSectionRevision[j >> 4];
#if PLATFORM_DSI
	noteChange(i, j, k);
#endif
	isModified = true;
#if PLATFORM_SAVE_RUNTIME_CHUNK_EDITS_ON_UNLOAD
	if (worldObj == nullptr || !worldObj->isPopulationFastPathChunk(this))
		markRuntimeSaveRequired();
#endif

	const int_t blockId = section->getExtBlockID(i, j & 15, k);
	if (blockId > 0 && validBlockId(blockId) && Block::isBlockContainer[blockId])
	{
		TileEntity *tileEntity = getChunkBlockTileEntity(i, j, k);
		if (tileEntity != nullptr)
		{
			tileEntity->updateContainingBlockInfo();
			tileEntity->blockMetadata = l;
		}
	}
	return true;
}

std::uint32_t Chunk::getBlockSectionRevision(int_t sectionY) const
{
	return sectionY >= 0 && sectionY < SECTION_COUNT ? blockSectionRevision[sectionY] : 0u;
}

// Plain DS: ARM in ITCM -- the light read of the mesher and of the light updates.
PLATFORM_NTR_HOT_CODE int_t Chunk::getSavedLightValue(EnumSkyBlock *enumskyblock, int_t i, int_t j, int_t k)
{
	if (!isValidLocalPosition(i, j, k))
		return enumskyblock != nullptr ? enumskyblock->defaultLightValue : 0;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	if (section == nullptr)
		return enumskyblock != nullptr ? enumskyblock->defaultLightValue : 0;
	if (enumskyblock == EnumSkyBlock::Sky)
		return section->getExtSkylightValue(i, j & 15, k);
	if (enumskyblock == EnumSkyBlock::Block)
		return section->getExtBlocklightValue(i, j & 15, k);
	return enumskyblock != nullptr ? enumskyblock->defaultLightValue : 0;
}

void Chunk::setLightValue(EnumSkyBlock *enumskyblock, int_t i, int_t j, int_t k, int_t l)
{
	if (!isValidLocalPosition(i, j, k) || enumskyblock == nullptr)
		return;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	if (section == nullptr)
	{
		section = ensureBlockStorage(j >> 4);
		generateSkylightMap();
	}
	if (section == nullptr)
		return;

	isModified = true;
	if (enumskyblock == EnumSkyBlock::Sky)
	{
		if (worldObj == nullptr || worldObj->worldProvider == nullptr || !worldObj->worldProvider->hasNoSky)
			section->setExtSkylightValue(i, j & 15, k, l);
	}
	else if (enumskyblock == EnumSkyBlock::Block)
	{
		section->setExtBlocklightValue(i, j & 15, k, l);
	}
}

int_t Chunk::getBlockLightValue(int_t i, int_t j, int_t k, int_t l)
{
	if (!isValidLocalPosition(i, j, k))
		return 0;
	ExtendedBlockStorage *section = storageArrays[j >> 4];
	const bool hasSky = worldObj == nullptr || worldObj->worldProvider == nullptr || !worldObj->worldProvider->hasNoSky;
	if (section == nullptr)
		return hasSky && l < EnumSkyBlock::Sky->defaultLightValue ? EnumSkyBlock::Sky->defaultLightValue - l : 0;

	int_t skyLight = hasSky ? section->getExtSkylightValue(i, j & 15, k) : 0;
	if (skyLight > 0)
		isLit = true;
	skyLight -= l;
	const int_t blockLight = section->getExtBlocklightValue(i, j & 15, k);
	return std::max(blockLight, skyLight);
}

#if PLATFORM_DSI
// Set once a boat or minecart has been added to any chunk this session, and
// never cleared: until then no entity has a collision box (only those two
// override getBoundingBox()/getCollisionBox()), so World::collectCollisionSweep
// skips its entity scan. Conservative -- it only ever turns the skip off.
bool g_dsiCollidableEntitySeen = false;
#endif

void Chunk::addEntity(Entity *entity)
{
	if (entity == nullptr)
		return;

	// Java's GC tolerates duplicate references much better than C++ ownership does.
	// A stale duplicate in another vertical entity bucket becomes a dangling pointer
	// after World::destroyEntity() frees the object, and chunk saving later
	// dereferences every bucket. Scrub this chunk before inserting the authoritative
	// entry so vertical moves/reloads cannot leave a second copy behind.
	removeEntityFromAllSections(entity);
	hasEntities = true;
	const int_t chunkX = MathHelper::floor_double(entity->posX * 0.0625);
	const int_t chunkZ = MathHelper::floor_double(entity->posZ * 0.0625);
	if (chunkX != xPosition || chunkZ != zPosition)
		MC_LOG_INFO("chunk", "Wrong entity location for chunk (%d,%d): entity belongs to (%d,%d)\n", xPosition, zPosition, chunkX, chunkZ);

	int_t section = clampSectionIndex(MathHelper::floor_double(entity->posY * 0.0625));
#if PLATFORM_DSI
	if (entity->dsiHasCollisionBox())
		g_dsiCollidableEntitySeen = true;
#endif
	entity->addedToChunk = true;
	entity->chunkCoordX = xPosition;
	entity->chunkCoordY = section;
	entity->chunkCoordZ = zPosition;
	entities[section].push_back(entity);
	entitySectionMask |= 1u << section;
#if PLATFORM_DSI
	entityValidEpoch[section] = 0xffffffffu;
#endif
#if PLATFORM_ENTITY_QUERY_CACHE
	++entitySectionRevision[section];
#endif
}

void Chunk::removeEntity(Entity *entity)
{
	if (entity == nullptr)
		return;
	removeEntityAtIndex(entity, entity->chunkCoordY);
}

void Chunk::removeEntityAtIndex(Entity *entity, int_t i)
{
	if (entity == nullptr)
		return;
	i = clampSectionIndex(i);
	auto &list = entities[i];
	const std::size_t oldSize = list.size();
	list.erase(std::remove(list.begin(), list.end(), entity), list.end());
	noteEntitySectionMaybeEmpty(i);
#if PLATFORM_ENTITY_QUERY_CACHE
	if (list.size() != oldSize)
		++entitySectionRevision[i];
#endif
}

void Chunk::removeEntityFromAllSections(Entity *entity)
{
	if (entity == nullptr)
		return;

	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		auto &list = entities[section];
		const std::size_t oldSize = list.size();
		list.erase(std::remove(list.begin(), list.end(), entity), list.end());
		noteEntitySectionMaybeEmpty(section);
#if PLATFORM_ENTITY_QUERY_CACHE
		if (list.size() != oldSize)
			++entitySectionRevision[section];
#endif
	}
}

bool Chunk::canBlockSeeTheSky(int_t i, int_t j, int_t k)
{
	if (i < 0 || i >= 16 || k < 0 || k >= 16)
		return false;
	return j >= heightMap[k << 4 | i];
}

TileEntity *Chunk::getChunkBlockTileEntity(int_t i, int_t j, int_t k)
{
	if (!isValidLocalPosition(i, j, k))
		return nullptr;
	ChunkPosition chunkposition(i, j, k);
	auto it = chunkTileEntityMap.find(chunkposition);
	TileEntity *tileentity = (it != chunkTileEntityMap.end()) ? it->second : nullptr;
	if (tileentity == nullptr)
	{
		const int_t blockId = getBlockID(i, j, k);
		if (!validBlockId(blockId) || blockId <= 0 || !Block::isBlockContainer[blockId] || Block::blocksList[blockId] == nullptr)
			return nullptr;
		BlockContainer *blockcontainer = dynamic_cast<BlockContainer *>(Block::blocksList[blockId]);
		if (blockcontainer == nullptr || worldObj == nullptr)
			return nullptr;

		// Minecraft 1.2.5 creates the missing tile entity directly here. Calling
		// onBlockAdded() is not equivalent: subclasses may perform neighbour or
		// structure side effects when a block is placed, and a lazy tile-entity
		// lookup must not replay those effects.
		tileentity = blockcontainer->getBlockEntity();
		worldObj->setBlockTileEntity(
			JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), i),
			j,
			JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), k),
			tileentity);

		it = chunkTileEntityMap.find(chunkposition);
		tileentity = (it != chunkTileEntityMap.end()) ? it->second : nullptr;
		if (tileentity == nullptr)
		{
			tileentity = worldObj->getPendingTileEntity(
				JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), i), j,
				JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), k));
			if (tileentity != nullptr)
				setChunkBlockTileEntity(i, j, k, tileentity);
		}
	}
	if (tileentity != nullptr && tileentity->isInvalid())
	{
		chunkTileEntityMap.erase(chunkposition);
		chunkTileEntityOrder.remove(chunkposition);
		return nullptr;
	}
	return tileentity;
}

void Chunk::addTileEntity(TileEntity *tileentity)
{
	if (tileentity == nullptr)
		return;
	const int_t i = JavaArithmetic::intSub(tileentity->xCoord, JavaArithmetic::intMul(xPosition, 16));
	const int_t j = tileentity->yCoord;
	const int_t k = JavaArithmetic::intSub(tileentity->zCoord, JavaArithmetic::intMul(zPosition, 16));
	setChunkBlockTileEntity(i, j, k, tileentity);
	if (isChunkLoaded && worldObj != nullptr &&
	    std::find(worldObj->loadedTileEntityList.begin(), worldObj->loadedTileEntityList.end(), tileentity) ==
	        worldObj->loadedTileEntityList.end())
	{
		worldObj->loadedTileEntityList.push_back(tileentity);
	}
}

void Chunk::setChunkBlockTileEntity(int_t i, int_t j, int_t k, TileEntity *tileentity)
{
	if (tileentity == nullptr || !isValidLocalPosition(i, j, k))
		return;
	ChunkPosition chunkposition(i, j, k);
	tileentity->worldObj = worldObj;
	tileentity->xCoord = JavaArithmetic::intAdd(JavaArithmetic::intMul(xPosition, 16), i);
	tileentity->yCoord = j;
	tileentity->zCoord = JavaArithmetic::intAdd(JavaArithmetic::intMul(zPosition, 16), k);
	const int_t blockId = getBlockID(i, j, k);
	if (!validBlockId(blockId) || blockId == 0 || Block::blocksList[blockId] == nullptr || !Block::isBlockContainer[blockId])
	{
		MC_LOG_INFO("chunk", "Attempted to place a tile entity where there was no entity tile!\n");
		return;
	}

	auto oldIt = chunkTileEntityMap.find(chunkposition);
	if (oldIt != chunkTileEntityMap.end() && oldIt->second != nullptr && oldIt->second != tileentity)
	{
		TileEntity *oldTileEntity = oldIt->second;
		if (worldObj != nullptr)
		{
			worldObj->closeContainersUsing(oldTileEntity);
			worldObj->detachTileEntityForChunkUnload(oldTileEntity);
		}
		oldTileEntity->invalidate();
		delete oldTileEntity;
	}

	tileentity->validate();
	chunkTileEntityOrder.add(chunkposition);
	chunkTileEntityMap[chunkposition] = tileentity;
}

void Chunk::removeChunkBlockTileEntity(int_t i, int_t j, int_t k)
{
	if (!isValidLocalPosition(i, j, k))
		return;
	ChunkPosition chunkposition(i, j, k);
	if (!isChunkLoaded)
		return;
	auto it = chunkTileEntityMap.find(chunkposition);
	if (it == chunkTileEntityMap.end())
		return;
	TileEntity *tileentity = it->second;
	chunkTileEntityMap.erase(it);
	chunkTileEntityOrder.remove(chunkposition);
	if (tileentity != nullptr)
	{
		if (worldObj != nullptr)
			worldObj->notifyTileEntityRenderersRemoved(tileentity);
		tileentity->invalidate();
	}
}

void Chunk::onChunkLoad()
{
	isChunkLoaded = true;
	if (worldObj == nullptr)
		return;
	std::vector<TileEntity *> tileEntities;
	tileEntities.reserve(chunkTileEntityMap.size());
	for (const ChunkPosition &position : chunkTileEntityOrder.valuesInIterationOrder())
	{
		auto it = chunkTileEntityMap.find(position);
		if (it != chunkTileEntityMap.end())
			tileEntities.push_back(it->second);
	}
	worldObj->addLoadedTileEntities(tileEntities);
	for (int_t i = 0; i < SECTION_COUNT; ++i)
		worldObj->addLoadedEntities(entities[i]);
}

void Chunk::onChunkUnload()
{
	field_50120_o = false;
	isChunkLoaded = false;
	std::vector<TileEntity *> tileEntitiesToDelete;
	tileEntitiesToDelete.reserve(chunkTileEntityMap.size());
	for (const ChunkPosition &position : chunkTileEntityOrder.valuesInIterationOrder())
	{
		auto it = chunkTileEntityMap.find(position);
		if (it == chunkTileEntityMap.end())
			continue;
		TileEntity *tileEntity = it->second;
		if (tileEntity == nullptr)
			continue;
		if (worldObj != nullptr)
		{
			worldObj->closeContainersUsing(tileEntity);
			worldObj->detachTileEntityForChunkUnload(tileEntity);
		}
		tileEntity->invalidate();
		tileEntitiesToDelete.push_back(tileEntity);
	}
	chunkTileEntityMap.clear();
	chunkTileEntityOrder.clear();
	for (TileEntity *tileEntity : tileEntitiesToDelete)
		delete tileEntity;

	if (worldObj != nullptr)
	{
		for (int_t i = 0; i < SECTION_COUNT; ++i)
			worldObj->unloadEntities(entities[i]);
	}
}

void Chunk::setChunkModified()
{
	isModified = true;
}

void Chunk::markRuntimeSaveRequired()
{
	runtimeSaveRequired = true;
}

void Chunk::clearRuntimeSaveRequired()
{
	runtimeSaveRequired = false;
}

bool Chunk::isRuntimeSaveRequired() const
{
	return runtimeSaveRequired;
}

void Chunk::getEntitiesWithinAABBForEntity(Entity *entity, AxisAlignedBB *axisalignedbb, std::vector<Entity *> &list)
{
	if (axisalignedbb == nullptr || !hasAnyEntity())
		return;
	int_t minSection = MathHelper::floor_double((axisalignedbb->minY - 2.0) * 0.0625);
	int_t maxSection = MathHelper::floor_double((axisalignedbb->maxY + 2.0) * 0.0625);
	minSection = clampSectionIndex(minSection);
	maxSection = clampSectionIndex(maxSection);
	if (maxSection < minSection)
		return;
	for (int_t section = minSection; section <= maxSection; ++section)
	{
		if (((entitySectionMask >> section) & 1u) == 0u)
			continue; // nothing in it (see entitySectionMask)
		auto &sectionEntities = entities[section];
#if PLATFORM_DSI
		const std::uint32_t worldEpoch = worldObj != nullptr ? worldObj->getLoadedEntityEpoch() : 0xffffffffu;
		const bool bucketTrusted = entityValidEpoch[section] == worldEpoch;
#else
		const bool bucketTrusted = false;
#endif
		for (auto it = sectionEntities.begin(); it != sectionEntities.end();)
		{
			Entity *candidate = *it;

			// Chunk buckets are non-owning. If World no longer tracks this raw
			// address, dereferencing it can be a use-after-free during collision
			// queries. Purge the stale index entry before touching candidate.
			if (candidate == nullptr || worldObj == nullptr || (!bucketTrusted && !worldObj->isLoadedEntityPointer(candidate)))
			{
				if (candidate != nullptr)
				{
					MC_LOG_ERROR("chunk",
					    "Purging stale entity pointer during AABB query chunk=%d,%d section=%d ptr=%p\n",
					    xPosition, zPosition, section, (void *)candidate);
				}
				it = sectionEntities.erase(it);
				continue;
			}

			++it;
			if (candidate == entity || candidate->boundingBox == nullptr ||
			    !candidate->boundingBox->intersectsWith(axisalignedbb))
			{
				continue;
			}

			list.push_back(candidate);
			const std::vector<Entity *> parts = candidate->getParts();
			for (Entity *part : parts)
			{
				if (part != nullptr && part != entity && part->boundingBox != nullptr &&
				    part->boundingBox->intersectsWith(axisalignedbb))
				{
					list.push_back(part);
				}
			}
		}
#if PLATFORM_DSI
		entityValidEpoch[section] = worldEpoch;
#endif
	}
}

void Chunk::getEntitiesOfTypeWithinAAAB(const std::type_info &type, AxisAlignedBB *axisalignedbb, std::vector<Entity *> &list)
{
	if (axisalignedbb == nullptr || !hasAnyEntity())
		return;
	int_t minSection = clampSectionIndex(MathHelper::floor_double((axisalignedbb->minY - 2.0) * 0.0625));
	int_t maxSection = clampSectionIndex(MathHelper::floor_double((axisalignedbb->maxY + 2.0) * 0.0625));
	if (maxSection < minSection)
		return;
	for (int_t section = minSection; section <= maxSection; ++section)
	{
		if (((entitySectionMask >> section) & 1u) == 0u)
			continue; // nothing in it (see entitySectionMask)
		auto &sectionEntities = entities[section];
#if PLATFORM_ENTITY_QUERY_CACHE
		if (entityQueryCaches[section] == nullptr)
			entityQueryCaches[section] = new PlatformEntityQueryCache<Entity>();

		std::vector<Entity *> staleEntities;
		auto predicate = [&](Entity *candidate, const std::type_info &queryType) {
			if (candidate == nullptr || worldObj == nullptr || !worldObj->isLoadedEntityPointer(candidate))
			{
				if (candidate != nullptr)
				{
					MC_LOG_ERROR("chunk",
					    "Purging stale entity pointer during typed AABB cache build chunk=%d,%d section=%d ptr=%p\n",
					    xPosition, zPosition, section, (void *)candidate);
				}
				staleEntities.push_back(candidate);
				return false;
			}
			return candidate->isAssignableTo(queryType);
		};

		const std::vector<Entity *> *candidates = &entityQueryCaches[section]->getOrBuild(
			type, entitySectionRevision[section], sectionEntities, predicate);
		if (!staleEntities.empty())
		{
			const std::size_t oldSize = sectionEntities.size();
			for (Entity *stale : staleEntities)
				sectionEntities.erase(std::remove(sectionEntities.begin(), sectionEntities.end(), stale), sectionEntities.end());
			if (sectionEntities.size() != oldSize)
				++entitySectionRevision[section];
			staleEntities.clear();
			candidates = &entityQueryCaches[section]->getOrBuild(
				type, entitySectionRevision[section], sectionEntities, predicate);
		}

		for (Entity *candidate : *candidates)
		{
			if (candidate == nullptr || worldObj == nullptr || !worldObj->isLoadedEntityPointer(candidate))
			{
				if (candidate != nullptr)
				{
					MC_LOG_ERROR("chunk",
					    "Purging stale entity pointer during typed AABB cache query chunk=%d,%d section=%d ptr=%p\n",
					    xPosition, zPosition, section, (void *)candidate);
				}
				const std::size_t oldSize = sectionEntities.size();
				sectionEntities.erase(std::remove(sectionEntities.begin(), sectionEntities.end(), candidate), sectionEntities.end());
				if (sectionEntities.size() != oldSize)
					++entitySectionRevision[section];
				continue;
			}
			if (candidate->boundingBox != nullptr && candidate->boundingBox->intersectsWith(axisalignedbb))
				list.push_back(candidate);
		}
#else
#if PLATFORM_DSI
		const std::uint32_t worldEpoch = worldObj != nullptr ? worldObj->getLoadedEntityEpoch() : 0xffffffffu;
		const bool bucketTrusted = entityValidEpoch[section] == worldEpoch;
#else
		const bool bucketTrusted = false;
#endif
		for (auto it = sectionEntities.begin(); it != sectionEntities.end();)
		{
			Entity *candidate = *it;
			if (candidate == nullptr || worldObj == nullptr || (!bucketTrusted && !worldObj->isLoadedEntityPointer(candidate)))
			{
				if (candidate != nullptr)
				{
					MC_LOG_ERROR("chunk",
					    "Purging stale entity pointer during AABB query chunk=%d,%d section=%d ptr=%p\n",
					    xPosition, zPosition, section, (void *)candidate);
				}
				it = sectionEntities.erase(it);
				continue;
			}

			++it;
			if (candidate->isAssignableTo(type) && candidate->boundingBox != nullptr &&
			    candidate->boundingBox->intersectsWith(axisalignedbb))
			{
				list.push_back(candidate);
			}
		}
#if PLATFORM_DSI
		entityValidEpoch[section] = worldEpoch;
#endif
#endif
	}
}

bool Chunk::needsSaving(bool flag)
{
	if (neverSave)
		return false;
	if (flag)
	{
		if (hasEntities && worldObj != nullptr && worldObj->getWorldTime() != lastSaveTime)
			return true;
	}
	else if (hasEntities && worldObj != nullptr && worldObj->getWorldTime() >= lastSaveTime + 600LL)
	{
		return true;
	}
	return isModified;
}

int_t Chunk::setChunkData(byte_t *abyte0, int_t i, int_t j, int_t k,
	                     int_t l, int_t i1, int_t j1, int_t k1)
{
	if (abyte0 == nullptr)
		return k1;
	const int_t minX = std::max(0, i);
	const int_t minY = std::max(0, j);
	const int_t minZ = std::max(0, k);
	const int_t maxX = std::min(16, l);
	const int_t maxY = std::min(WORLD_HEIGHT, i1);
	const int_t maxZ = std::min(16, j1);
	if (maxX <= minX || maxY <= minY || maxZ <= minZ)
		return k1;

	for (int_t x = minX; x < maxX; ++x)
	{
		for (int_t z = minZ; z < maxZ; ++z)
		{
			for (int_t y = minY; y < maxY; ++y)
			{
				const int_t blockId = abyte0[k1++] & 0xff;
				if (blockId != 0)
					ensureBlockStorage(y >> 4)->setExtBlockID(x, y & 15, z, blockId);
				else if (storageArrays[y >> 4] != nullptr)
					storageArrays[y >> 4]->setExtBlockID(x, y & 15, z, 0);
			}
		}
	}

	const int_t height = maxY - minY;
	const int_t packedPerColumn = height / 2;
	auto loadNibblePlane = [&](int plane)
	{
		for (int_t x = minX; x < maxX; ++x)
		{
			for (int_t z = minZ; z < maxZ; ++z)
			{
				for (int_t n = 0; n < packedPerColumn; ++n)
				{
					const byte_t packed = abyte0[k1++];
					const int_t y0 = minY + n * 2;
					const int_t y1Value = y0 + 1;
					ExtendedBlockStorage *s0 = ensureBlockStorage(y0 >> 4);
					if (s0 != nullptr)
					{
						const int_t v0 = packed & 0xf;
						if (plane == 0) s0->setExtBlockMetadata(x, y0 & 15, z, v0);
						else if (plane == 1) s0->setExtBlocklightValue(x, y0 & 15, z, v0);
						else s0->setExtSkylightValue(x, y0 & 15, z, v0);
					}
					if (y1Value < maxY)
					{
						ExtendedBlockStorage *s1 = ensureBlockStorage(y1Value >> 4);
						if (s1 != nullptr)
						{
							const int_t v1 = (packed >> 4) & 0xf;
							if (plane == 0) s1->setExtBlockMetadata(x, y1Value & 15, z, v1);
							else if (plane == 1) s1->setExtBlocklightValue(x, y1Value & 15, z, v1);
							else s1->setExtSkylightValue(x, y1Value & 15, z, v1);
						}
					}
				}
			}
		}
	};

	loadNibblePlane(0);
	loadNibblePlane(1);
	loadNibblePlane(2);
	for (int_t section = minY >> 4; section <= (maxY - 1) >> 4; ++section)
	{
		if (storageArrays[section] != nullptr)
			storageArrays[section]->func_48708_d();
		++blockSectionRevision[section];
	}
	generateHeightMap();
	return k1;
}

bool Chunk::func_48494_a(const byte_t *bytes, std::size_t length,
	                    int_t primaryBitMask, int_t addBitMask,
	                    bool includeBiomeData, std::size_t *bytesConsumed)
{
	if (bytesConsumed != nullptr)
		*bytesConsumed = 0u;
	if (bytes == nullptr)
		return false;

	std::size_t required = 0u;
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if ((primaryBitMask & (1 << section)) != 0)
			required += 4096u;
	}
	for (int plane = 0; plane < 3; ++plane)
	{
		for (int_t section = 0; section < SECTION_COUNT; ++section)
		{
			if ((primaryBitMask & (1 << section)) != 0)
				required += 2048u;
		}
	}
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if ((addBitMask & (1 << section)) != 0)
			required += 2048u;
	}
	if (includeBiomeData)
		required += 256u;
	if (length < required)
		return false;

	struct Mem { const byte_t *p; std::size_t left; };
	Mem mem{bytes, length};
	return readMapChunkData([](void *ctx, byte_t *dst, std::size_t n) -> bool
	{
		Mem *m = static_cast<Mem *>(ctx);
		if (m->left < n)
			return false;
		std::memcpy(dst, m->p, n);
		m->p += n;
		m->left -= n;
		return true;
	}, &mem, primaryBitMask, addBitMask, includeBiomeData, bytesConsumed);
}

bool Chunk::readMapChunkData(MapChunkSource read, void *ctx, int_t primaryBitMask, int_t addBitMask,
                             bool includeBiomeData, std::size_t *bytesConsumed)
{
	if (bytesConsumed != nullptr)
		*bytesConsumed = 0u;
	if (read == nullptr)
		return false;
	std::size_t offset = 0u;
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if ((primaryBitMask & (1 << section)) != 0)
		{
			ExtendedBlockStorage *storage = ensureBlockStorage(section);
			std::vector<byte_t> &lsb = storage->func_48692_g();
			if (!read(ctx, lsb.data(), lsb.size()))
				return false;
			offset += lsb.size();
		}
		else if (includeBiomeData)
		{
			clearBlockStorage(section);
		}
	}

	auto copyNibblePlane = [&](int plane) -> bool
	{
		for (int_t section = 0; section < SECTION_COUNT; ++section)
		{
			if ((primaryBitMask & (1 << section)) == 0)
				continue;
			ExtendedBlockStorage *storage = storageArrays[section];
			NibbleArray *array = nullptr;
			if (plane == 0) array = &storage->func_48697_j();
			else if (plane == 1) array = &storage->getBlocklightArray();
			else array = &storage->getSkylightArray();
			if (!read(ctx, array->data.data(), array->data.size()))
				return false;
			offset += array->data.size();
		}
		return true;
	};
	if (!copyNibblePlane(0) || !copyNibblePlane(1) || !copyNibblePlane(2))
		return false;

	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if ((addBitMask & (1 << section)) != 0)
		{
			ExtendedBlockStorage *storage = storageArrays[section];
			if (storage == nullptr)
			{
				static byte_t skip[2048];
				if (!read(ctx, skip, sizeof(skip)))
					return false;
				offset += 2048u;
				continue;
			}
			NibbleArray *array = storage->getBlockMSBArray();
			if (array == nullptr)
				array = storage->createBlockMSBArray();
			if (!read(ctx, array->data.data(), array->data.size()))
				return false;
			offset += array->data.size();
		}
		else if (includeBiomeData && storageArrays[section] != nullptr && storageArrays[section]->getBlockMSBArray() != nullptr)
		{
			storageArrays[section]->func_48715_h();
		}
	}

	if (includeBiomeData)
	{
		if (!read(ctx, blockBiomeArray.data(), blockBiomeArray.size()))
			return false;
		offset += blockBiomeArray.size();
	}

	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if (storageArrays[section] != nullptr && (primaryBitMask & (1 << section)) != 0)
		{
			storageArrays[section]->func_48708_d();
			++blockSectionRevision[section];
		}
	}
	generateHeightMap();
	for (auto &entry : chunkTileEntityMap)
	{
		if (entry.second != nullptr)
			entry.second->updateContainingBlockInfo();
	}
	if (bytesConsumed != nullptr)
		*bytesConsumed = offset;
	return true;
}

bool Chunk::getAreLevelsEmpty(int_t minY, int_t maxY) const
{
	minY = std::max(minY, 0);
	maxY = std::min(maxY, WORLD_HEIGHT - 1);
	if (maxY < minY)
		return true;
	for (int_t y = minY; y <= maxY; y += SECTION_HEIGHT)
	{
		const ExtendedBlockStorage *section = storageArrays[y >> 4];
		if (section != nullptr && !section->getIsEmpty())
			return false;
	}
	return true;
}

void Chunk::removeUnknownBlocks()
{
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		if (storageArrays[section] != nullptr)
			storageArrays[section]->func_48711_e();
	}
}

void Chunk::populateChunk(IChunkProvider *provider, IChunkProvider *generator, int_t chunkX, int_t chunkZ)
{
	if (provider == nullptr || generator == nullptr)
		return;
	const int_t east = JavaArithmetic::intAdd(chunkX, 1);
	const int_t west = JavaArithmetic::intSub(chunkX, 1);
	const int_t south = JavaArithmetic::intAdd(chunkZ, 1);
	const int_t north = JavaArithmetic::intSub(chunkZ, 1);
	if (!isTerrainPopulated && provider->chunkExists(east, south) && provider->chunkExists(chunkX, south) && provider->chunkExists(east, chunkZ))
		provider->populate(generator, chunkX, chunkZ);
	if (provider->chunkExists(west, chunkZ) && !provider->provideChunk(west, chunkZ)->isTerrainPopulated && provider->chunkExists(west, south) && provider->chunkExists(chunkX, south))
		provider->populate(generator, west, chunkZ);
	if (provider->chunkExists(chunkX, north) && !provider->provideChunk(chunkX, north)->isTerrainPopulated && provider->chunkExists(east, north) && provider->chunkExists(east, chunkZ))
		provider->populate(generator, chunkX, north);
	if (provider->chunkExists(west, north) && !provider->provideChunk(west, north)->isTerrainPopulated && provider->chunkExists(chunkX, north) && provider->chunkExists(west, chunkZ))
		provider->populate(generator, west, north);
}

int_t Chunk::getPrecipitationHeight(int_t localX, int_t localZ)
{
	if (localX < 0 || localX >= 16 || localZ < 0 || localZ >= 16)
		return -1;
	const int_t index = localX | localZ << 4;
	int_t result = precipitationHeightMap[index];
	if (result != -999)
		return result;

	int_t y = std::min(getTopFilledSegment() + 15, WORLD_HEIGHT - 1);
	result = -1;
	while (y > 0 && result == -1)
	{
		const int_t blockId = getBlockID(localX, y, localZ);
		Material *material = blockId == 0 || !validBlockId(blockId) || Block::blocksList[blockId] == nullptr
			? Material::air
			: Block::blocksList[blockId]->blockMaterial;
		if (material != nullptr && !material->getIsSolid() && !material->getIsLiquid())
			--y;
		else
			result = y + 1;
	}
	precipitationHeightMap[index] = result;
	return result;
}

ChunkCoordIntPair Chunk::getChunkCoordIntPair() const
{
	return ChunkCoordIntPair(xPosition, zPosition);
}

BiomeGenBase *Chunk::func_48490_a(int_t localX, int_t localZ, WorldChunkManager *manager)
{
	if (localX < 0 || localX >= 16 || localZ < 0 || localZ >= 16)
		return BiomeGenBase::plains;

	const std::size_t index = (std::size_t)(localZ << 4 | localX);
	int_t biomeId = blockBiomeArray[index] & 0xff;
	if (biomeId == 0xff && manager != nullptr)
	{
		BiomeGenBase *biome = manager->getBiomeGenAt(JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), localX),
		                                             JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), localZ));
		if (biome != nullptr)
		{
			biomeId = biome->biomeID;
			blockBiomeArray[index] = (byte_t)(biomeId & 0xff);
		}
	}

	if (biomeId >= 0 && biomeId < BiomeGenBase::BIOME_REGISTRY_SIZE && BiomeGenBase::biomeList[biomeId] != nullptr)
		return BiomeGenBase::biomeList[biomeId];
	return BiomeGenBase::plains;
}

void Chunk::updateSkylight()
{
	if (isGapLightingUpdated && worldObj != nullptr && worldObj->worldProvider != nullptr && !worldObj->worldProvider->hasNoSky)
		updateSkylight_do();
}

void Chunk::resetRelightChecks()
{
	queuedLightChecks = 0;
}

void Chunk::enqueueRelightChecks()
{
	if (worldObj == nullptr)
		return;
	for (int_t iteration = 0; iteration < 8; ++iteration)
	{
		if (queuedLightChecks >= 4096)
			return;
		const int_t section = queuedLightChecks & 15;
		const int_t localX = (queuedLightChecks >> 4) & 15;
		const int_t localZ = queuedLightChecks >> 8;
		++queuedLightChecks;
		const int_t worldX = JavaArithmetic::intAdd(JavaArithmetic::intShl(xPosition, 4), localX);
		const int_t worldZ = JavaArithmetic::intAdd(JavaArithmetic::intShl(zPosition, 4), localZ);

		for (int_t localY = 0; localY < 16; ++localY)
		{
			const int_t worldY = (section << 4) + localY;
			const ExtendedBlockStorage *storage = storageArrays[section];
			const bool shouldCheck =
				(storage == nullptr && (localY == 0 || localY == 15 || localX == 0 || localX == 15 || localZ == 0 || localZ == 15)) ||
				(storage != nullptr && storage->getExtBlockID(localX, localY, localZ) == 0);
			if (!shouldCheck)
				continue;

			const int offsets[6][3] = {
				{0, -1, 0}, {0, 1, 0}, {-1, 0, 0},
				{1, 0, 0}, {0, 0, -1}, {0, 0, 1}
			};
			for (int n = 0; n < 6; ++n)
			{
				const int_t nx = JavaArithmetic::intAdd(worldX, offsets[n][0]);
				const int_t ny = JavaArithmetic::intAdd(worldY, offsets[n][1]);
				const int_t nz = JavaArithmetic::intAdd(worldZ, offsets[n][2]);
				const int_t blockId = worldObj->getBlockId(nx, ny, nz);
				if (validBlockId(blockId) && Block::lightValue[blockId] > 0)
					worldObj->scheduleLightingUpdate(EnumSkyBlock::Block, nx, ny, nz, nx, ny, nz);
			}
			worldObj->scheduleLightingUpdate(EnumSkyBlock::Block, worldX, worldY, worldZ, worldX, worldY, worldZ);
			if (worldObj->worldProvider != nullptr && !worldObj->worldProvider->hasNoSky)
				worldObj->scheduleLightingUpdate(EnumSkyBlock::Sky, worldX, worldY, worldZ, worldX, worldY, worldZ);
		}
	}
}

std::vector<byte_t> &Chunk::getBiomeArray()
{
	return blockBiomeArray;
}

const std::vector<byte_t> &Chunk::getBiomeArray() const
{
	return blockBiomeArray;
}

bool Chunk::setBiomeArray(std::vector<byte_t> biomeData)
{
	if (biomeData.size() != 256u)
		return false;
	blockBiomeArray = std::move(biomeData);
	isModified = true;
	return true;
}

Random Chunk::getRandomWithSeed(long_t l)
{
	const int_t xSquared = JavaArithmetic::intFromBits(static_cast<uint_t>(xPosition) * static_cast<uint_t>(xPosition));
	const int_t xSquaredTerm = JavaArithmetic::intFromBits(static_cast<uint_t>(xSquared) * 4987142u);
	const int_t xTerm = JavaArithmetic::intFromBits(static_cast<uint_t>(xPosition) * 5947611u);
	const int_t zSquared = JavaArithmetic::intFromBits(static_cast<uint_t>(zPosition) * static_cast<uint_t>(zPosition));
	const int_t zTerm = JavaArithmetic::intFromBits(static_cast<uint_t>(zPosition) * 389711u);

	ulong_t seedBits = static_cast<ulong_t>(worldObj != nullptr ? worldObj->getRandomSeed() : 0LL);
	seedBits += static_cast<ulong_t>(static_cast<long_t>(xSquaredTerm));
	seedBits += static_cast<ulong_t>(static_cast<long_t>(xTerm));
	seedBits += static_cast<ulong_t>(static_cast<long_t>(zSquared)) * 4392871ULL;
	seedBits += static_cast<ulong_t>(static_cast<long_t>(zTerm));
	seedBits ^= static_cast<ulong_t>(l);
	return Random(JavaArithmetic::longFromBits(seedBits));
}

bool Chunk::isEmpty()
{
	return false;
}

bool Chunk::isEmptyChunk()
{
	return isEmpty();
}

void Chunk::remapBlocks()
{
	for (int_t section = 0; section < SECTION_COUNT; ++section)
	{
		ExtendedBlockStorage *storage = storageArrays[section];
		if (storage == nullptr)
			continue;
		std::vector<byte_t> &blocks = storage->func_48692_g();
		ChunkBlockMap::remapBlockArray(blocks.data(), (int_t)blocks.size());
		storage->func_48708_d();
		++blockSectionRevision[section];
	}
}
