#pragma once

// The 3D density noise of the Nether and End terrain generators, in integers.
//
// Both build their terrain from three octave noises sampled on a coarse
// lattice (5x17x5 a Nether chunk, 3x33x3 an End chunk): a selector (8 octaves)
// and two 16-octave fields the selector blends between -- below a blend of 0
// only the "low" field is read, above 1 only the "high" one. The float path
// (NoiseGeneratorOctaves::generateNoiseOctavesFloat) computed all 40 octaves at
// every point: ~105 ms of a Nether chunk and ~55 ms of an End chunk on a DSi
// (logs 086e9592, 83c24977), more than half of each.
//
// Here:
//  - the selector is computed first, and each 16-octave field only where the
//    selector reads it (a point reads one of the two almost everywhere);
//  - samples the shaping pass overwrites whatever the noise says (the Nether's
//    top layer, the End's second one) are left out;
//  - the DSI_DENSITY_SKIP_FINE_OCTAVES finest octaves of the two 16-octave
//    fields are left out, as the Wii build does for the overworld
//    (WII_TERRAIN_DENSITY_SKIP_FINE_OCTAVES): together they weigh at most
//    63/512 = 0.12 of a density unit, and they are the costliest ones (every
//    sample falls in a new lattice cell);
//  - so are the DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES finest of the selector
//    (3/255 of its range with 2, the Wii's WII_TERRAIN_SELECT_SKIP_FINE_OCTAVES value: the
//    blend moves by at most 0.075, and only where the two fields are mixed);
//  - the octave sums are kept in integers (NoiseGeneratorPerlin::
//    dsiAddDensityOctave) and converted to float once.
// The terrain keeps its shape; single blocks at a surface can differ from the
// float path's (the dropped octaves, and integer instead of float rounding).

#ifdef DSI_PLATFORM

#include <cstdint>
#include <vector>

#include "java/Type.h"
#include "net/minecraft/src/NoiseBuffer.h"
#include "net/minecraft/src/NoiseGeneratorOctaves.h"
#include "dsi/tuning/DsiWorldTuning.h"

struct DsiDensityScales
{
	// Octave-0 lattice scales times 65536: selector x/z, selector y, fields x/z, fields y.
	std::uint32_t selectorXZ, selectorY, fieldXZ, fieldY;
};

class DsiDensityField
{
public:
	// skipY: bit y set for the lattice layers whose noise is never read.
	// fieldSkip/selectorSkip: how many of the finest octaves are left out (the
	// Nether's and the End's DSI_DENSITY_* trade-off; 0 for Java 1.2.5 worlds,
	// whose overworld keeps every octave).
	void begin(int_t sizeX_, int_t sizeY_, int_t sizeZ_, std::uint64_t skipY,
	           int_t fieldSkip_ = DSI_DENSITY_SKIP_FINE_OCTAVES,
	           int_t selectorSkip_ = DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES)
	{
		fieldSkip = fieldSkip_;
		selectorSkip = selectorSkip_;
		sizeX = sizeX_;
		sizeY = sizeY_;
		sizeZ = sizeZ_;
		columns = sizeX * sizeZ;
		points = columns * sizeY;
		acc.assign(static_cast<std::size_t>(points) * 3u, 0);
		const std::uint64_t all = (sizeY >= 64 ? ~static_cast<std::uint64_t>(0)
		                                       : ((static_cast<std::uint64_t>(1) << sizeY) - 1u)) & ~skipY;
		mask.assign(static_cast<std::size_t>(columns) * 3u, all);
		cacheTag = nullptr;
		cachedColumns = 0;
	}

	// Lattice columns are shared by neighbouring chunks (a Nether chunk's
	// x = 4 column is the next one's x = 0), and a column's sums depend only
	// on where it is (dsiAddDensityOctave() works each sample out from its
	// absolute lattice position; which samples it skips depends on that
	// column's own selector): a column a neighbour already has is copied
	// instead of computed. Call right after begin() with the lattice origin and
	// a tag for the generator set (the cache is cleared with a new world).
	void useColumnCache(const void *tag, int_t x0, int_t z0)
	{
		cacheTag = tag;
		originX = x0;
		originZ = z0;
		if (tag == nullptr || sizeY > kCacheMaxY)
			return;
		ColumnCache &cache = columnCache();
		for (int_t ix = 0; ix < sizeX; ++ix)
			for (int_t iz = 0; iz < sizeZ; ++iz)
			{
				const CachedColumn *hit = cache.find(tag, x0 + ix, z0 + iz, sizeY);
				if (hit == nullptr)
					continue;
				const int_t c = ix * sizeZ + iz;
				for (int f = 0; f < 3; ++f)
					for (int_t y = 0; y < sizeY; ++y)
						acc[static_cast<std::size_t>(points * f + c * sizeY + y)] = hit->sums[f * kCacheMaxY + y];
				// Nothing left to add here: the selector's mask off, so the
				// field masks built from it are off too.
				mask[static_cast<std::size_t>(c)] = 0;
				++cachedColumns;
			}
	}
	int_t cachedColumnCount() const { return cachedColumns; }
	// A new world (new seeds): nothing kept may be reused.
	static void clearColumnCache() { columnCache().clear(); }

	// Steps: the selector two octaves at a time, then each field two octaves at
	// a time. Returns true once the three sums are complete.
	int_t stepCount() const { return selectorSteps() + 2 * fieldSteps(); }

	bool step(const NoiseGeneratorOctaves &selector, const NoiseGeneratorOctaves &low,
	          const NoiseGeneratorOctaves &high, int_t x0, int_t z0, const DsiDensityScales &scales, int_t &cursor)
	{
		std::int32_t *selAcc = acc.data();
		if (cursor < selectorSteps())
		{
			const int_t first = selectorSkip + cursor * 2;
			selector.dsiAddDensityOctaves(selAcc, x0, z0, sizeX, sizeY, sizeZ, scales.selectorXZ, scales.selectorY,
			                              scales.selectorXZ, first, first + 2 > 8 ? 8 : first + 2, mask.data());
			if (cursor == selectorSteps() - 1)
				buildFieldMasks();
		}
		else
		{
			const int_t index = cursor - selectorSteps();
			const bool isHigh = index >= fieldSteps();
			const int_t first = fieldSkip + (isHigh ? index - fieldSteps() : index) * 2;
			const NoiseGeneratorOctaves &generator = isHigh ? high : low;
			generator.dsiAddDensityOctaves(selAcc + points * (isHigh ? 2 : 1), x0, z0, sizeX, sizeY, sizeZ,
			                               scales.fieldXZ, scales.fieldY, scales.fieldXZ, first,
			                               first + 2 > 16 ? 16 : first + 2,
			                               mask.data() + columns * (isHigh ? 2 : 1));
		}
		return ++cursor >= stepCount();
	}

	// The three sums as the float fields the shaping pass reads (layout
	// (x * sizeZ + z) * sizeY + y, as generateNoiseOctavesFloat() fills them).
	void finish(TerrainNoiseBuffer &selectorOut, TerrainNoiseBuffer &lowOut, TerrainNoiseBuffer &highOut) const
	{
		TerrainNoiseBuffer *outs[3] = {&selectorOut, &lowOut, &highOut};
		for (int f = 0; f < 3; ++f)
		{
			TerrainNoiseBuffer &out = *outs[f];
			if (out.size() != static_cast<std::size_t>(points))
				out.resize(static_cast<std::size_t>(points));
			const std::int32_t *src = acc.data() + points * f;
			for (int_t n = 0; n < points; ++n)
				out[n] = static_cast<terrain_noise_real_t>(static_cast<float>(src[n]) * (1.0f / 256.0f));
		}
		finishCache();
	}

	// The sums in integers (1/256 units), for a shaping pass that stays in
	// integers: selector, low, high, each `points` long, same layout. A
	// field's sum is only complete where the selector reads it (see
	// buildFieldMasks()). Call finishCache() once done with them.
	const std::int32_t *rawSums() const { return acc.data(); }
	int_t pointCount() const { return points; }

	// Keeps the finished columns for a neighbouring chunk (finish() does it).
	void finishCache() const
	{
		if (cacheTag != nullptr && sizeY <= kCacheMaxY)
		{
			ColumnCache &cache = columnCache();
			for (int_t ix = 0; ix < sizeX; ++ix)
				for (int_t iz = 0; iz < sizeZ; ++iz)
				{
					CachedColumn &slot = cache.slotFor(cacheTag, originX + ix, originZ + iz, sizeY);
					const int_t c = ix * sizeZ + iz;
					for (int f = 0; f < 3; ++f)
						for (int_t y = 0; y < sizeY; ++y)
							slot.sums[f * kCacheMaxY + y] = acc[static_cast<std::size_t>(points * f + c * sizeY + y)];
				}
		}
	}

private:
	int_t selectorSteps() const { return (8 - selectorSkip + 1) / 2; } // the selector's 8 octaves, two a step
	int_t fieldSteps() const { return (16 - fieldSkip + 1) / 2; }

	// blend = (selector / 10 + 1) / 2: below 0 (selector < -10) the shaping pass
	// takes the low field alone, above 1 (selector > 10) the high one. One count
	// (1/256) of margin either way covers the float conversion.
	void buildFieldMasks()
	{
		const std::int32_t *selAcc = acc.data();
		for (int_t c = 0; c < columns; ++c)
		{
			const std::uint64_t valid = mask[c];
			std::uint64_t lowBits = 0, highBits = 0;
			for (int_t y = 0; y < sizeY; ++y)
			{
				const std::int32_t s = selAcc[c * sizeY + y];
				if (s <= 10 * 256 + 1)
					lowBits |= static_cast<std::uint64_t>(1) << y;
				if (s >= -10 * 256 - 1)
					highBits |= static_cast<std::uint64_t>(1) << y;
			}
			mask[columns + c] = lowBits & valid;
			mask[columns * 2 + c] = highBits & valid;
		}
	}

	int_t sizeX = 0, sizeY = 0, sizeZ = 0, columns = 0, points = 0;
	int_t fieldSkip = DSI_DENSITY_SKIP_FINE_OCTAVES;
	int_t selectorSkip = DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES;
	std::vector<std::int32_t> acc;    // selector, low, high
	std::vector<std::uint64_t> mask;  // per column: selector, low, high
	const void *cacheTag = nullptr;
	int_t originX = 0, originZ = 0, cachedColumns = 0;

	enum { kCacheMaxY = 17, kCacheSlots = 48 };
	struct CachedColumn
	{
		const void *tag;
		int_t x, z, sizeY;
		std::int32_t sums[3 * kCacheMaxY];
	};
	// The most recent kCacheSlots columns finished, replaced in turn: a
	// chunk's neighbours are generated close in time, which is all it needs.
	struct ColumnCache
	{
		std::vector<CachedColumn> slots;
		std::size_t next = 0;
		void clear() { slots.clear(); next = 0; }
		const CachedColumn *find(const void *tag, int_t x, int_t z, int_t sizeY) const
		{
			for (const CachedColumn &c : slots)
				if (c.x == x && c.z == z && c.tag == tag && c.sizeY == sizeY)
					return &c;
			return nullptr;
		}
		CachedColumn &slotFor(const void *tag, int_t x, int_t z, int_t sizeY)
		{
			for (CachedColumn &c : slots)
				if (c.x == x && c.z == z && c.tag == tag && c.sizeY == sizeY)
					return c;
			CachedColumn *slot;
			if (slots.size() < kCacheSlots)
			{
				slots.push_back(CachedColumn{});
				slot = &slots.back();
			}
			else
			{
				slot = &slots[next];
				next = (next + 1) % kCacheSlots;
			}
			CachedColumn &c = *slot;
			c.tag = tag;
			c.x = x;
			c.z = z;
			c.sizeY = sizeY;
			return c;
		}
	};
	static ColumnCache &columnCache()
	{
		static ColumnCache cache;
		return cache;
	}
};

#endif // DSI_PLATFORM
