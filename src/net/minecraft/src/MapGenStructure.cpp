#include "MapGenStructure.h"
#include <typeinfo>
#include "platform/Log.h"

#include <cmath>
#include <limits>

#include "ChunkCoordIntPair.h"
#include "ChunkPosition.h"
#include "StructureBoundingBox.h"
#include "StructureComponent.h"
#include "StructureStart.h"
#include "World.h"
#include "platform/world/StructureReservation.h"
#include "platform/PlatformCompat.h"
#include "java/Arithmetic.h"

namespace
{
	double getJavaStructureDistance(const ChunkPosition &position, int_t x, int_t y, int_t z)
	{
		const int_t dx = JavaArithmetic::intSub(position.x, x);
		const int_t dy = JavaArithmetic::intSub(position.y, y);
		const int_t dz = JavaArithmetic::intSub(position.z, z);
		const int_t mixed = JavaArithmetic::intMul(JavaArithmetic::intMul(dx, dy), dy);
		const int_t horizontal = JavaArithmetic::intMul(dz, dz);
		return static_cast<double>(JavaArithmetic::intAdd(JavaArithmetic::intAdd(dx, mixed), horizontal));
	}

	struct IterationScope
	{
		explicit IterationScope(int_t &depth) : depth_(depth) { ++depth_; }
		~IterationScope() { --depth_; }
		IterationScope(const IterationScope &) = delete;
		IterationScope &operator=(const IterationScope &) = delete;
	private:
		int_t &depth_;
	};
}

MapGenStructure::MapGenStructure()
{
	// Structures use the vanilla 8-chunk source sweep even when cave generation
	// uses a reduced platform radius.
	sourceRange = 8;
}

MapGenStructure::~MapGenStructure()
{
	for (auto &entry : coordMap)
		delete entry.second;
}

std::size_t MapGenStructure::negativeSourceCacheSet(ulong_t key) const
{
	const std::uint32_t chunkX = static_cast<std::uint32_t>(key);
	const std::uint32_t chunkZ = static_cast<std::uint32_t>(key >> 32);
	std::uint32_t hash = chunkX * 73428767u ^ chunkZ * 912931u;
	hash ^= hash >> 16;
	return static_cast<std::size_t>(hash) & (NEGATIVE_SOURCE_CACHE_SET_COUNT - 1);
}

void MapGenStructure::focusSourceWindow(int_t chunkX, int_t chunkZ)
{
	const int_t reach = sourceRange + 1;
	if (sourceWindowValid && chunkX - reach >= sourceWindowX && chunkX + reach < sourceWindowX + SOURCE_WINDOW &&
		chunkZ - reach >= sourceWindowZ && chunkZ + reach < sourceWindowZ + SOURCE_WINDOW)
		return;
	sourceWindowX = chunkX - SOURCE_WINDOW / 2;
	sourceWindowZ = chunkZ - SOURCE_WINDOW / 2;
	sourceWindowBits.fill(0u);
	sourceWindowValid = true;
}

bool MapGenStructure::isNegativeSourceCached(ulong_t key) const
{
	const int_t wx = static_cast<int_t>(static_cast<std::uint32_t>(key)) - sourceWindowX;
	const int_t wz = static_cast<int_t>(static_cast<std::uint32_t>(key >> 32)) - sourceWindowZ;
	const bool inWindow = sourceWindowValid && static_cast<std::uint32_t>(wx) < static_cast<std::uint32_t>(SOURCE_WINDOW) &&
		static_cast<std::uint32_t>(wz) < static_cast<std::uint32_t>(SOURCE_WINDOW);
	const std::uint32_t bit = inWindow ? static_cast<std::uint32_t>(wz * SOURCE_WINDOW + wx) : 0u;
	if (inWindow && ((sourceWindowBits[bit >> 5] >> (bit & 31)) & 1u))
		return true;
	if (!isNegativeSourceCachedSlow(key))
		return false;
	if (inWindow)
		const_cast<MapGenStructure *>(this)->sourceWindowBits[bit >> 5] |= 1u << (bit & 31);
	return true;
}

bool MapGenStructure::isNegativeSourceCachedSlow(ulong_t key) const
{
	const std::size_t set = negativeSourceCacheSet(key);
	const std::size_t firstSlot = set * NEGATIVE_SOURCE_CACHE_WAYS;
	for (std::size_t way = 0; way < NEGATIVE_SOURCE_CACHE_WAYS; ++way)
	{
		const std::size_t slot = firstSlot + way;
		const std::uint32_t mask = 1u << (slot & 31);
		if ((negativeSourceCacheValid[slot >> 5] & mask) != 0 &&
			negativeSourceCache[slot] == key)
		{
			return true;
		}
	}
	return false;
}

void MapGenStructure::cacheNegativeSource(ulong_t key)
{
	{
		const int_t wx = static_cast<int_t>(static_cast<std::uint32_t>(key)) - sourceWindowX;
		const int_t wz = static_cast<int_t>(static_cast<std::uint32_t>(key >> 32)) - sourceWindowZ;
		if (sourceWindowValid && static_cast<std::uint32_t>(wx) < static_cast<std::uint32_t>(SOURCE_WINDOW) &&
			static_cast<std::uint32_t>(wz) < static_cast<std::uint32_t>(SOURCE_WINDOW))
		{
			const std::uint32_t bit = static_cast<std::uint32_t>(wz * SOURCE_WINDOW + wx);
			sourceWindowBits[bit >> 5] |= 1u << (bit & 31);
		}
	}
	const std::size_t set = negativeSourceCacheSet(key);
	const std::size_t firstSlot = set * NEGATIVE_SOURCE_CACHE_WAYS;
	std::size_t slot = firstSlot;

	for (std::size_t way = 0; way < NEGATIVE_SOURCE_CACHE_WAYS; ++way)
	{
		const std::size_t candidate = firstSlot + way;
		const std::uint32_t mask = 1u << (candidate & 31);
		if ((negativeSourceCacheValid[candidate >> 5] & mask) == 0)
		{
			slot = candidate;
			negativeSourceCache[slot] = key;
			negativeSourceCacheValid[slot >> 5] |= mask;
			return;
		}
	}

	const std::size_t way = negativeSourceCacheNextWay[set] & (NEGATIVE_SOURCE_CACHE_WAYS - 1);
	negativeSourceCacheNextWay[set] = static_cast<std::uint8_t>((way + 1) & (NEGATIVE_SOURCE_CACHE_WAYS - 1));
	slot = firstSlot + way;
	negativeSourceCache[slot] = key;
}

bool MapGenStructure::sourceNeedsGeneration(int_t sourceChunkX, int_t sourceChunkZ)
{
	const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(sourceChunkX, sourceChunkZ);
	// Negative cache first: a key is in at most one of the two, nearly every
	// column of a sweep is a cached negative, and the set lookup is a few word
	// compares while the hash map lookup hashes and divides by the bucket count
	// (a library division on the ARM9). A shared sweep asks this for all three
	// generators of 17x17 source columns per generated chunk.
	// An empty map answers without hashing (a 64-bit modulo, a library call).
	const bool needs = !isNegativeSourceCached(key) && (coordMap.empty() || coordMap.find(key) == coordMap.end());
	// generateChunk() follows at once for this key (MapGenBase's shared
	// sweep): it need not ask the two caches again.
	confirmedSourceKey = key;
	confirmedSourceValid = needs;
	return needs;
}

void MapGenStructure::generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
                                    int_t, int_t, byte_t *)
{
	const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(sourceChunkX, sourceChunkZ);
	const bool confirmed = confirmedSourceValid && confirmedSourceKey == key;
	confirmedSourceValid = false;
	if (!confirmed && (isNegativeSourceCached(key) || (!coordMap.empty() && coordMap.find(key) != coordMap.end())))
		return;

	rand.nextInt();
	if (canSpawnStructureAtCoords(sourceChunkX, sourceChunkZ))
	{
		coordMap.emplace(key, getStructureStart(sourceChunkX, sourceChunkZ));
		coordOrder.add(key);
	}
	else
	{
		cacheNegativeSource(key);
	}
}

bool MapGenStructure::generateStructuresInChunk(World *world, Random &random,
                                                int_t chunkX, int_t chunkZ)
{
	const int_t minX = JavaArithmetic::intAdd(JavaArithmetic::intShl(chunkX, 4), 8);
	const int_t minZ = JavaArithmetic::intAdd(JavaArithmetic::intShl(chunkZ, 4), 8);
	const int_t maxX = JavaArithmetic::intAdd(minX, 15);
	const int_t maxZ = JavaArithmetic::intAdd(minZ, 15);
	const StructureBoundingBox chunkBounds(minX, minZ, maxX, maxZ);
	bool generated = false;

	// generateStructure() places blocks and measures ground level, which loads
	// neighbouring chunks; a chunk that is not resident yet is generated on the spot,
	// and ChunkProviderGenerate::provideChunk runs this generator's own source sweep,
	// re-entering generateChunk() and inserting into coordMap. A rehash then
	// invalidates the iterator held here. Java only risked a
	// ConcurrentModificationException; in C++ it is a use-after-free, so iterate over a
	// snapshot. Entries are only ever added to coordMap, never erased before teardown,
	// so a snapshotted pointer stays valid for the whole loop.
	const std::vector<ulong_t> structureKeys = coordOrder.valuesInIterationOrder();
	const IterationScope iterationScope(structureIterationDepth);
	for (ulong_t key : structureKeys)
	{
		auto it = coordMap.find(key);
		StructureStart *start = it != coordMap.end() ? it->second : nullptr;
		if (start != nullptr && start->isSizeableStructure() && start->getBoundingBox() != nullptr &&
		    start->getBoundingBox()->intersectsWith(minX, minZ, maxX, maxZ))
		{
			start->generateStructure(world, random, chunkBounds);
			generated = true;
		}
	}
	return generated;
}

#if PLATFORM_DSI
bool MapGenStructure::dsiPlaceStructuresStep(World *world, Random &random, int_t chunkX, int_t chunkZ,
                                             bool &generated)
{
	DsiPlacement &p = dsiPlacement;
	if (p.active && (p.chunkX != chunkX || p.chunkZ != chunkZ))
	{
		// Another chunk while one is part-way (a whole populate() from
		// outside the stepped drain): that one in one go, ours is kept --
		// unless ours has not been stepped for 64 such calls: its chunk is
		// gone, and holding structureIterationDepth for it would keep
		// trimStructureStarts() from ever freeing a start again.
		if (++p.foreignCalls < 64)
		{
			generated = generateStructuresInChunk(world, random, chunkX, chunkZ);
			return true;
		}
		--structureIterationDepth;
		p.active = false;
	}
	p.foreignCalls = 0;
	if (!p.active)
	{
		p.active = true;
		p.chunkX = chunkX;
		p.chunkZ = chunkZ;
		p.keys = coordOrder.valuesInIterationOrder();
		p.keyIndex = 0;
		p.componentIndex = 0;
		p.generated = false;
		// Held until the last piece: trimStructureStarts() must not free a
		// start between two steps.
		++structureIterationDepth;
	}

	const int_t minX = JavaArithmetic::intAdd(JavaArithmetic::intShl(chunkX, 4), 8);
	const int_t minZ = JavaArithmetic::intAdd(JavaArithmetic::intShl(chunkZ, 4), 8);
	const int_t maxX = JavaArithmetic::intAdd(minX, 15);
	const int_t maxZ = JavaArithmetic::intAdd(minZ, 15);
	const StructureBoundingBox chunkBounds(minX, minZ, maxX, maxZ);
	// Pieces go on in one step while this step has spent under
	// kStepBudgetUs: a village's roads and small houses are a fraction of a
	// millisecond each, and one piece a step left its houses appearing one by
	// one, each step re-marking the sections for another rebuild (log
	// 2985a28e: 43 structure steps of 8-44 ms). A single dear piece still
	// takes its step alone.
	constexpr std::uint64_t kStepBudgetUs = 5000;
	const std::uint64_t stepStartUs = PlatformCompat::getMonotonicMicros();

	while (p.keyIndex < p.keys.size())
	{
		auto it = coordMap.find(p.keys[p.keyIndex]);
		StructureStart *start = it != coordMap.end() ? it->second : nullptr;
		if (start != nullptr && start->isSizeableStructure() && start->getBoundingBox() != nullptr &&
		    start->getBoundingBox()->intersectsWith(minX, minZ, maxX, maxZ))
		{
			p.generated = true;
			// StructureStart::generateStructure(), stopping after each piece
			// that was actually placed.
			std::vector<StructureComponent *> &components = start->getComponents();
			while (p.componentIndex < components.size())
			{
				StructureComponent *component = components[p.componentIndex];
				if (component == nullptr || component->getBoundingBox() == nullptr ||
				    !component->getBoundingBox()->intersectsWith(chunkBounds))
				{
					++p.componentIndex;
					continue;
				}
				const std::uint64_t pieceStartUs = PlatformCompat::getMonotonicMicros();
				const bool pieceKept = component->addComponentParts(world, random, chunkBounds);
				{
					// Which piece type is behind a long structure step (village houses,
					// wells, fields...): logged when one piece alone takes 6 ms or more.
					const std::uint64_t pieceUs = PlatformCompat::getMonotonicMicros() - pieceStartUs;
					if (pieceUs >= 6000)
						MC_LOG_INFO("dsi", "structure piece %s took %lluus at chunk %d,%d\n",
							typeid(*component).name(), static_cast<unsigned long long>(pieceUs),
							static_cast<int>(chunkX), static_cast<int>(chunkZ));
				}
				if (!pieceKept)
				{
					delete component;
					components.erase(components.begin() + static_cast<std::ptrdiff_t>(p.componentIndex));
				}
				else
				{
					++p.componentIndex;
				}
				if (PlatformCompat::getMonotonicMicros() - stepStartUs >= kStepBudgetUs)
					return false;
			}
		}
		++p.keyIndex;
		p.componentIndex = 0;
	}

	--structureIterationDepth;
	p.active = false;
	std::vector<ulong_t>().swap(p.keys);
	generated = p.generated;
	return true;
}
#endif

void MapGenStructure::trimStructureStarts(int_t minBlockX, int_t minBlockZ, int_t maxBlockX, int_t maxBlockZ)
{
	if (structureIterationDepth > 0)
		return;

	for (auto it = coordMap.begin(); it != coordMap.end(); )
	{
		StructureStart *start = it->second;
		const bool retained = start != nullptr && start->getBoundingBox() != nullptr &&
		    start->getBoundingBox()->intersectsWith(minBlockX, minBlockZ, maxBlockX, maxBlockZ);
		if (retained)
		{
			++it;
			continue;
		}

		coordOrder.remove(it->first);
		delete start;
		it = coordMap.erase(it);
	}
}

void MapGenStructure::appendIntersectingComponentBounds(
	const StructureBoundingBox &area, std::vector<StructureBoundingBox> &out,
	int_t horizontalPadding) const
{
	const bool projectToAreaHeight = projectDecorationReservationToAreaHeight();
	const int_t queryMinX = JavaArithmetic::intSub(area.minX, horizontalPadding);
	const int_t queryMinZ = JavaArithmetic::intSub(area.minZ, horizontalPadding);
	const int_t queryMaxX = JavaArithmetic::intAdd(area.maxX, horizontalPadding);
	const int_t queryMaxZ = JavaArithmetic::intAdd(area.maxZ, horizontalPadding);

	for (const auto &entry : coordMap)
	{
		StructureStart *start = entry.second;
		if (start == nullptr || !start->isSizeableStructure() || start->getBoundingBox() == nullptr ||
		    !start->getBoundingBox()->intersectsWith(queryMinX, queryMinZ, queryMaxX, queryMaxZ))
		{
			continue;
		}

		for (StructureComponent *component : start->getComponents())
		{
			StructureBoundingBox *componentBounds =
				component != nullptr ? component->getBoundingBox() : nullptr;
			if (componentBounds == nullptr)
				continue;

			const StructureBoundingBox reservedBounds = StructureReservation::makeBounds(
				*componentBounds, area, projectToAreaHeight, horizontalPadding);
			if (reservedBounds.intersectsWith(area))
				out.push_back(reservedBounds);
		}
	}
}

bool MapGenStructure::isInsideStructure(int_t x, int_t y, int_t z) const
{
	const std::vector<ulong_t> structureKeys = coordOrder.valuesInIterationOrder();
	for (ulong_t key : structureKeys)
	{
		auto it = coordMap.find(key);
		StructureStart *start = it != coordMap.end() ? it->second : nullptr;
		if (start == nullptr || !start->isSizeableStructure() || start->getBoundingBox() == nullptr ||
		    !start->getBoundingBox()->intersectsWith(x, z, x, z))
			continue;

		for (StructureComponent *component : start->getComponents())
		{
			if (component != nullptr && component->getBoundingBox() != nullptr &&
			    component->getBoundingBox()->isVecInside(x, y, z))
				return true;
		}
	}
	return false;
}

ChunkPosition *MapGenStructure::getNearestInstance(World *world, int_t x, int_t y, int_t z)
{
	worldObj = world;
	rand.setSeed(world->getRandomSeed());
	const long_t xMultiplier = rand.nextLong();
	const long_t zMultiplier = rand.nextLong();
	const long_t xSeed = JavaArithmetic::longMul(static_cast<long_t>(JavaArithmetic::intShr(x, 4)), xMultiplier);
	const long_t zSeed = JavaArithmetic::longMul(static_cast<long_t>(JavaArithmetic::intShr(z, 4)), zMultiplier);
	const ulong_t seedBits = static_cast<ulong_t>(xSeed) ^ static_cast<ulong_t>(zSeed) ^
	                         static_cast<ulong_t>(world->getRandomSeed());
	rand.setSeed(JavaArithmetic::longFromBits(seedBits));
	generateChunk(world, JavaArithmetic::intShr(x, 4), JavaArithmetic::intShr(z, 4), 0, 0, nullptr);

	double bestDistance = std::numeric_limits<double>::max();
	ChunkPosition *best = nullptr;
	const std::vector<ulong_t> structureKeys = coordOrder.valuesInIterationOrder();
	for (ulong_t key : structureKeys)
	{
		auto it = coordMap.find(key);
		StructureStart *start = it != coordMap.end() ? it->second : nullptr;
		if (start == nullptr || !start->isSizeableStructure() || start->getComponents().empty())
			continue;

		ChunkPosition *position = start->getComponents().front()->getCenter();
		if (position == nullptr)
			continue;
		const double distance = getJavaStructureDistance(*position, x, y, z);
		if (distance < bestDistance)
		{
			delete best;
			bestDistance = distance;
			best = position;
		}
		else
		{
			delete position;
		}
	}

	if (best != nullptr)
		return best;

	std::vector<ChunkPosition *> coordinates = getStructureCoordinates();
	for (ChunkPosition *position : coordinates)
	{
		if (position == nullptr)
			continue;
		const double distance = getJavaStructureDistance(*position, x, y, z);
		if (distance < bestDistance)
		{
			delete best;
			bestDistance = distance;
			best = new ChunkPosition(*position);
		}
		delete position;
	}
	return best;
}

std::vector<ChunkPosition *> MapGenStructure::getStructureCoordinates()
{
	return {};
}
