#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "MapGenBase.h"
#include "StructureBoundingBox.h"
#include "java/Type.h"
#include "java/HashSet.h"
#include "platform/PlatformConfig.h"

class ChunkPosition;
class StructureStart;
class World;

// net.minecraft.src.MapGenStructure
class MapGenStructure : public MapGenBase
{
public:
	MapGenStructure();
	~MapGenStructure() override;

	bool generateStructuresInChunk(World *world, Random &random, int_t chunkX, int_t chunkZ);
#if PLATFORM_DSI
	// generateStructuresInChunk() one structure piece a call: the same pieces
	// in the same order on the same random sequence. Whole, a chunk crossed
	// by a mineshaft or a fortress was one 10-46 ms populate step (log
	// 13b19d9b: 67 of them while walking over one mineshaft), i.e. one to
	// three frames lost for every such chunk. Returns true once every piece
	// that reaches the chunk has been placed; `generated` is then what
	// generateStructuresInChunk() would have returned.
	bool dsiPlaceStructuresStep(World *world, Random &random, int_t chunkX, int_t chunkZ, bool &generated);
#endif
	bool isInsideStructure(int_t x, int_t y, int_t z) const;
	void appendIntersectingComponentBounds(const StructureBoundingBox &area,
	                                      std::vector<StructureBoundingBox> &out,
	                                      int_t horizontalPadding = 0) const;
	ChunkPosition *getNearestInstance(World *world, int_t x, int_t y, int_t z);

	// Drops every cached StructureStart whose bounding box lies entirely outside
	// the given block range. A start is a pure function of the seed and its
	// source chunk, so the next source sweep that reaches that chunk rebuilds it.
	// No-op while generateStructuresInChunk() is on the stack, because that loop
	// holds raw pointers into coordMap (see the snapshot comment there).
	void trimStructureStarts(int_t minBlockX, int_t minBlockZ, int_t maxBlockX, int_t maxBlockZ);

protected:
	void generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
	                   int_t targetChunkX, int_t targetChunkZ, byte_t blocks[]) override;
	bool sourceNeedsGeneration(int_t sourceChunkX, int_t sourceChunkZ) override;
	virtual std::vector<ChunkPosition *> getStructureCoordinates();
	virtual bool projectDecorationReservationToAreaHeight() const { return false; }
	virtual bool canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ) = 0;
	virtual StructureStart *getStructureStart(int_t chunkX, int_t chunkZ) = 0;

	struct StructureKeyHash
	{
		std::uint32_t operator()(ulong_t value) const
		{
			// java.lang.Long.hashCode(): (int)(value ^ (value >>> 32)).
			return static_cast<std::uint32_t>(value ^ (value >> 32));
		}
	};

	struct StructureKeyEqual
	{
		bool operator()(ulong_t lhs, ulong_t rhs) const { return lhs == rhs; }
	};

	std::unordered_map<ulong_t, StructureStart *> coordMap;
	JavaHashSet<ulong_t, StructureKeyHash, StructureKeyEqual> coordOrder;

private:
#if defined(DSI_NTR_BUILD)
	// Plain DS: 256 entries (2 KB) per generator instead of 1024 (8 KB); a miss
	// only costs the search again, the results are the same.
	static constexpr std::size_t NEGATIVE_SOURCE_CACHE_SIZE = 256;
#else
	static constexpr std::size_t NEGATIVE_SOURCE_CACHE_SIZE = 1024;
#endif
	static constexpr std::size_t NEGATIVE_SOURCE_CACHE_WAYS = 4;
	static constexpr std::size_t NEGATIVE_SOURCE_CACHE_SET_COUNT =
		NEGATIVE_SOURCE_CACHE_SIZE / NEGATIVE_SOURCE_CACHE_WAYS;
	static constexpr std::size_t NEGATIVE_SOURCE_CACHE_VALID_WORDS = NEGATIVE_SOURCE_CACHE_SIZE / 32;

	// Known negatives of a 64x64-chunk window around the chunks being
	// generated, one bit each: a sweep asks about 17x17 sources for each of
	// three generators per chunk, and the set-associative lookup below was
	// ~180 cycles a question (an emulated-ARM9 profile: 12% of a chunk's
	// generation). Misses fall back to it; it keeps what the window drops.
	static constexpr int_t SOURCE_WINDOW = 64;
	std::array<std::uint32_t, SOURCE_WINDOW * SOURCE_WINDOW / 32> sourceWindowBits{};
	int_t sourceWindowX = 0, sourceWindowZ = 0;
	bool sourceWindowValid = false;
public:
	void focusSourceWindow(int_t chunkX, int_t chunkZ) override;
private:
	std::size_t negativeSourceCacheSet(ulong_t key) const;
	bool isNegativeSourceCached(ulong_t key) const;
	bool isNegativeSourceCachedSlow(ulong_t key) const;
	void cacheNegativeSource(ulong_t key);

	std::array<ulong_t, NEGATIVE_SOURCE_CACHE_SIZE> negativeSourceCache{};
	std::array<std::uint32_t, NEGATIVE_SOURCE_CACHE_VALID_WORDS> negativeSourceCacheValid{};
	std::array<std::uint8_t, NEGATIVE_SOURCE_CACHE_SET_COUNT> negativeSourceCacheNextWay{};

	// The key sourceNeedsGeneration() last answered "needs generation" for
	// (see generateChunk()).
	ulong_t confirmedSourceKey = 0;
	bool confirmedSourceValid = false;

	// Depth of generateStructuresInChunk() calls in progress; guards trimStructureStarts().
	int_t structureIterationDepth = 0;
#if PLATFORM_DSI
	struct DsiPlacement
	{
		bool active = false;
		int_t chunkX = 0, chunkZ = 0;
		std::vector<ulong_t> keys; // the starts, as generateStructuresInChunk() snapshots them
		std::size_t keyIndex = 0;
		std::size_t componentIndex = 0;
		bool generated = false;
		int_t foreignCalls = 0; // other chunks asked for since this one's last step
	};
	DsiPlacement dsiPlacement;
#endif
};
