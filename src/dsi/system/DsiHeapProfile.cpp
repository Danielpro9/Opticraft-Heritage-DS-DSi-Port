#ifdef DSI_PLATFORM
#include "DsiHeapProfile.h"

#if DSI_HEAP_PROFILE

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#if defined(DSI_NTR_BUILD)
#include <malloc.h>
#endif
#include <cstring>
#include <new>

#include "platform/Log.h"
#include "dsi/DsiEarlyInit.h"

#if defined(DSI_NTR_BUILD)
extern volatile bool g_dsiNtrOutOfMemory;
#endif

namespace
{
#if defined(DSI_NTR_BUILD)
// Plain DS: only blocks of 1 KB and up, small tables (~8 KB of .bss against 60 KB
// before). The big consumers are what is hunted here, and every KB of the heap
// counts; the out-of-memory report with the caller stays.
constexpr std::size_t kMinBytes = 1024;
// Blocks from kSampleMin up to kMinBytes are sampled: one in eight is tracked and counts
// for eight (the object registries -- blocks, items, recipes, strings, maps -- are
// thousands of small blocks no exact table could hold on a 4 MB machine).
// Release builds track the >= 1 KB blocks only: the sampled tier put a 96-word
// stack scan in one of eight of the game's countless small allocations.
constexpr std::size_t kSampleMin = DSI_NTR_HEAPDIAG ? 48 : 0;
constexpr std::uint32_t kSampleWeight = DSI_NTR_HEAPDIAG ? 8 : 1;
// Site tables: full size only in a heap-report build (DSI_NTR_HEAPDIAG=1). Otherwise
// they stay small and a full table just counts what it dropped (dropped=...).
constexpr std::uint32_t kTableSize = DSI_NTR_HEAPDIAG ? 2048u : 128u;
constexpr std::uint32_t kSiteCount = DSI_NTR_HEAPDIAG ? 1024u : 32u;
constexpr int kReportRanks = DSI_NTR_HEAPDIAG ? 48 : 12;
#else
constexpr std::size_t kMinBytes = 512; // the blocks that hold the megabytes; small ones pay nothing
// Smaller than before (8192 / 2048: ~150 KB of tables): RAM for the game
// matters more now than a complete site report.
constexpr std::uint32_t kTableSize = 2048;  // power of two
constexpr std::uint32_t kSiteCount = 512;   // power of two
constexpr int kReportRanks = 16;
constexpr std::size_t kSampleMin = 0;
constexpr std::uint32_t kSampleWeight = 1;
#endif
constexpr unsigned kStackWords = 96;

struct Site
{
	std::uint32_t chain[3];
	std::uint32_t bytes;
	std::uint32_t count;
};

void *g_keys[kTableSize];
std::uint32_t g_sizes[kTableSize];
std::uint16_t g_siteOf[kTableSize];
Site g_sites[kSiteCount];
std::uint32_t g_liveBytes = 0;
std::uint32_t g_liveCount = 0;
std::uint32_t g_dropped = 0;
std::uint32_t g_droppedSites = 0; // of those: no free call-site slot
bool g_busy = false;
// Live bytes and blocks per size class of every operator new block from the
// main heap (malloc_usable_size: <=16, 32, ... 16K, more): where the heap
// goes when most of it is in blocks too small for the site table.
constexpr int kSizeClasses = 12;
std::uint32_t g_classBytes[kSizeClasses];
std::uint32_t g_classCount[kSizeClasses];
inline int sizeClassOf(std::size_t usable)
{
	int c = 0;
	std::size_t limit = 16;
	while (c < kSizeClasses - 1 && usable > limit)
	{
		limit <<= 1;
		++c;
	}
	return c;
}
inline void classAdd(void *p)
{
	const std::size_t usable = malloc_usable_size(p);
	const int c = sizeClassOf(usable);
	g_classBytes[c] += static_cast<std::uint32_t>(usable);
	++g_classCount[c];
}
inline void classRemove(void *p)
{
	const std::size_t usable = malloc_usable_size(p);
	const int c = sizeClassOf(usable);
	g_classBytes[c] -= static_cast<std::uint32_t>(usable);
	--g_classCount[c];
}
// How many tracked blocks hash to each of these buckets: operator delete of a
// block that was never tracked (nearly all of them) stops here instead of
// probing the table.
constexpr std::uint32_t kFilterSize = kTableSize * 8u < 16384u ? kTableSize * 8u : 16384u; // hashPointer() has 14 bits
std::uint8_t g_maybeTracked[kFilterSize];
// Keys in the table: kept under 3/4 of it, so a probe always ends on an empty
// slot (a full table made forget()'s backward shift loop forever).
std::uint32_t g_tableUsed = 0;

#if defined(DSI_NTR_BUILD)
// The boot-code page pool (see dsiReclaimBootCode()).
constexpr std::size_t kPoolPage = 4096;
constexpr unsigned kPoolMaxPages = 64;
unsigned char *g_poolBase = nullptr;
unsigned g_poolPages = 0;
std::uint32_t g_poolFree[kPoolMaxPages / 32] = {};
unsigned g_poolUsed = 0;
unsigned g_poolPeak = 0;

inline bool inPool(const void *p)
{
	const unsigned char *c = static_cast<const unsigned char *>(p);
	return g_poolPages != 0 && c >= g_poolBase && c < g_poolBase + g_poolPages * kPoolPage;
}

void *poolTake()
{
	for (unsigned w = 0; w < (g_poolPages + 31u) / 32u; ++w)
	{
		if (g_poolFree[w] == 0)
			continue;
		const unsigned bit = static_cast<unsigned>(__builtin_ctz(g_poolFree[w]));
		g_poolFree[w] &= ~(1u << bit);
		if (++g_poolUsed > g_poolPeak)
			g_poolPeak = g_poolUsed;
		return g_poolBase + (w * 32u + bit) * kPoolPage;
	}
	return nullptr;
}

void poolGive(void *p)
{
	const unsigned page = static_cast<unsigned>((static_cast<unsigned char *>(p) - g_poolBase) / kPoolPage);
	g_poolFree[page / 32u] |= 1u << (page % 32u);
	--g_poolUsed;
}

// Slabs: when the boot-code pool is full, 3.5-4 KB blocks (the chunk sections' id
// arrays are exactly 4 KB, ~100 of them) come from 16 KB slabs of four pages kept
// together in the heap, so freeing a section leaves a hole the next section fills
// instead of a 4 KB crack among the small blocks (log e13e5e6a: 1952 KB committed
// for 1565 KB in use). A slab with every page free goes back to the heap, so a
// world exit gives it all back to the menu.
constexpr unsigned kSlabPages = 4;
constexpr unsigned kMaxSlabs = 64;
constexpr std::uintptr_t kRamBase = 0x02000000u;
constexpr unsigned kRamPages = 1024; // 4 MB of main RAM in 4 KB pages
unsigned char *g_slabBase[kMaxSlabs] = {};
std::uint8_t g_slabFree[kMaxSlabs] = {};         // bit per page: free
std::uint8_t g_pageSlab[kRamPages] = {};         // 4 KB page of RAM -> slab index + 1
unsigned g_slabsLive = 0;
unsigned g_slabPagesUsed = 0;
unsigned g_slabPagesPeak = 0;

inline bool slabPageIndex(const void *p, unsigned &idx)
{
	const std::uintptr_t a = reinterpret_cast<std::uintptr_t>(p);
	if (a < kRamBase || (a & (kPoolPage - 1u)) != 0u)
		return false;
	idx = static_cast<unsigned>((a - kRamBase) / kPoolPage);
	return idx < kRamPages && g_pageSlab[idx] != 0u;
}

void *slabTake()
{
	for (unsigned s = 0; s < kMaxSlabs; ++s)
	{
		if (g_slabBase[s] == nullptr || g_slabFree[s] == 0u)
			continue;
		const unsigned bit = static_cast<unsigned>(__builtin_ctz(g_slabFree[s]));
		g_slabFree[s] = static_cast<std::uint8_t>(g_slabFree[s] & ~(1u << bit));
		if (++g_slabPagesUsed > g_slabPagesPeak)
			g_slabPagesPeak = g_slabPagesUsed;
		return g_slabBase[s] + bit * kPoolPage;
	}
	// A new slab: 4 KB aligned, so a page's slab is found from its address alone.
	unsigned freeSlot = kMaxSlabs;
	for (unsigned s = 0; s < kMaxSlabs; ++s)
		if (g_slabBase[s] == nullptr)
		{
			freeSlot = s;
			break;
		}
	if (freeSlot == kMaxSlabs)
		return nullptr;
	unsigned char *base = static_cast<unsigned char *>(memalign(kPoolPage, kSlabPages * kPoolPage));
	if (base == nullptr)
		return nullptr;
	const std::uintptr_t a = reinterpret_cast<std::uintptr_t>(base);
	if (a < kRamBase || (a - kRamBase) / kPoolPage + kSlabPages > kRamPages)
	{
		std::free(base); // outside the RAM the map covers: not worth tracking
		return nullptr;
	}
	g_slabBase[freeSlot] = base;
	g_slabFree[freeSlot] = static_cast<std::uint8_t>(((1u << kSlabPages) - 1u) & ~1u);
	const unsigned first = static_cast<unsigned>((a - kRamBase) / kPoolPage);
	for (unsigned i = 0; i < kSlabPages; ++i)
		g_pageSlab[first + i] = static_cast<std::uint8_t>(freeSlot + 1u);
	++g_slabsLive;
	if (++g_slabPagesUsed > g_slabPagesPeak)
		g_slabPagesPeak = g_slabPagesUsed;
	return base;
}

void slabGive(void *p, unsigned idx)
{
	const unsigned s = static_cast<unsigned>(g_pageSlab[idx]) - 1u;
	const unsigned bit = static_cast<unsigned>((static_cast<unsigned char *>(p) - g_slabBase[s]) / kPoolPage);
	g_slabFree[s] = static_cast<std::uint8_t>(g_slabFree[s] | (1u << bit));
	--g_slabPagesUsed;
	if (g_slabFree[s] == ((1u << kSlabPages) - 1u))
	{
		const unsigned first = static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(g_slabBase[s]) - kRamBase) / kPoolPage);
		for (unsigned i = 0; i < kSlabPages; ++i)
			g_pageSlab[first + i] = 0u;
		std::free(g_slabBase[s]);
		g_slabBase[s] = nullptr;
		g_slabFree[s] = 0u;
		--g_slabsLive;
	}
}
#endif

inline std::uint32_t hashPointer(const void *p)
{
	return (static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p)) >> 3) * 2654435761u >> 18;
}

// A word that is the address an earlier BL/BLX would return to: the halfword
// (Thumb, odd address) or word (ARM) just before it is a call instruction.
extern "C" char __text_start[];
extern "C" char __text_end[];
extern "C" char __dtcm_top[];

bool looksLikeReturnAddress(std::uint32_t w)
{
	const std::uint32_t lo = reinterpret_cast<std::uintptr_t>(__text_start) + 4u;
	const std::uint32_t hi = reinterpret_cast<std::uintptr_t>(__text_end);
	if (w >= lo && w < hi)
	{
		if (w & 1u)
		{
			const std::uint16_t before = *reinterpret_cast<const std::uint16_t *>(w - 3u);
			return (before & 0xF800u) == 0xF800u || (before & 0xF800u) == 0xE800u || (before & 0xFF87u) == 0x4780u;
		}
		if (w & 3u)
			return false;
		const std::uint32_t before = *reinterpret_cast<const std::uint32_t *>(w - 4u);
		return (before & 0x0F000000u) == 0x0B000000u || (before & 0x0FFFFFF0u) == 0x012FFF30u;
	}
	return false;
}

std::uint16_t siteFor(std::uint32_t first, const std::uint32_t *frame)
{
	std::uint32_t chain[3] = {first, 0, 0};
	unsigned found = 1;
	// Never read past the top of the stack (DTCM ends right after it).
	unsigned limit = kStackWords;
	const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(__dtcm_top);
	const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(frame);
	if (at < top && (top - at) / 4u < limit)
		limit = static_cast<unsigned>((top - at) / 4u);
	else if (at >= top || at < top - 0x4000u)
		limit = 0; // not on the DTCM stack: keep only the direct caller
	for (unsigned i = 0; i < limit && found < 3; ++i)
	{
		const std::uint32_t w = frame[i];
		if (w != first && looksLikeReturnAddress(w))
			chain[found++] = w;
	}
	std::uint32_t h = (chain[0] * 2654435761u) ^ (chain[1] * 40503u) ^ (chain[2] * 2246822519u);
	std::uint32_t reuse = 0xffffu;
	for (std::uint32_t probe = 0; probe < kSiteCount; ++probe)
	{
		const std::uint32_t slot = (h + probe) & (kSiteCount - 1u);
		Site &s = g_sites[slot];
		if (s.chain[0] == 0)
		{
			s.chain[0] = chain[0];
			s.chain[1] = chain[1];
			s.chain[2] = chain[2];
			return static_cast<std::uint16_t>(slot);
		}
		if (s.chain[0] == chain[0] && s.chain[1] == chain[1] && s.chain[2] == chain[2])
			return static_cast<std::uint16_t>(slot);
		if (s.count == 0u && reuse == 0xffffu)
			reuse = slot;
	}
	// Table full: a site with nothing live any more (a transient allocation
	// site) takes the new chain, so the live consumers of a long session still
	// get a slot (log a1e82771: 26094 blocks dropped for want of one, the
	// growth they held unattributed).
	if (reuse != 0xffffu)
	{
		Site &s = g_sites[reuse];
		s.chain[0] = chain[0];
		s.chain[1] = chain[1];
		s.chain[2] = chain[2];
		s.bytes = 0;
	}
	return static_cast<std::uint16_t>(reuse);
}

void record(void *p, std::size_t n, std::uint32_t lr, const std::uint32_t *frame, std::uint32_t weight)
{
	if (g_busy)
		return;
	g_busy = true;
	std::uint32_t i = hashPointer(p) & (kTableSize - 1u);
	std::uint32_t probes = 0;
	while (g_keys[i] != nullptr && probes < 64u)
	{
		i = (i + 1u) & (kTableSize - 1u);
		++probes;
	}
	if (g_tableUsed >= kTableSize / 4u * 3u)
	{
		++g_dropped;
		g_busy = false;
		return;
	}
	const std::uint16_t site = siteFor(lr, frame);
	if (g_keys[i] != nullptr || site == 0xffffu)
	{
		++g_dropped;
		if (site == 0xffffu)
			++g_droppedSites;
		g_busy = false;
		return;
	}
	g_keys[i] = p;
	++g_tableUsed;
	{
		std::uint8_t &f = g_maybeTracked[hashPointer(p) & (kFilterSize - 1u)];
		if (f != 255u)
			++f; // a full bucket stays "maybe" for good
	}
	g_sizes[i] = static_cast<std::uint32_t>(n);
	g_siteOf[i] = static_cast<std::uint16_t>(site | (weight > 1u ? 0x8000u : 0u));
	g_sites[site].bytes += static_cast<std::uint32_t>(n) * weight;
	g_sites[site].count += weight;
	g_liveBytes += static_cast<std::uint32_t>(n) * weight;
	g_liveCount += weight;
	g_busy = false;
}

void forget(void *p)
{
	std::uint8_t &filter = g_maybeTracked[hashPointer(p) & (kFilterSize - 1u)];
	if (filter == 0u)
		return;
	std::uint32_t i = hashPointer(p) & (kTableSize - 1u);
	bool found = false;
	for (std::uint32_t probes = 0; probes <= 64u; ++probes)
	{
		if (g_keys[i] == nullptr)
			return;
		if (g_keys[i] == p)
		{
			found = true;
			break;
		}
		i = (i + 1u) & (kTableSize - 1u);
	}
	if (!found)
		return;
	if (filter != 255u)
		--filter;
	const std::uint32_t weight = (g_siteOf[i] & 0x8000u) ? kSampleWeight : 1u;
	Site &s = g_sites[g_siteOf[i] & 0x7fffu];
	s.bytes -= g_sizes[i] * weight;
	s.count -= weight;
	g_liveBytes -= g_sizes[i] * weight;
	g_liveCount -= weight;
	// Backward-shift deletion keeps every probe chain unbroken.
	std::uint32_t hole = i;
	std::uint32_t j = i;
	for (;;)
	{
		j = (j + 1u) & (kTableSize - 1u);
		if (g_keys[j] == nullptr)
			break;
		const std::uint32_t home = hashPointer(g_keys[j]) & (kTableSize - 1u);
		// Move j into the hole if its home is cyclically not in (hole, j].
		const bool inRange = hole <= j ? (home > hole && home <= j) : (home > hole || home <= j);
		if (inRange)
			continue;
		g_keys[hole] = g_keys[j];
		g_sizes[hole] = g_sizes[j];
		g_siteOf[hole] = g_siteOf[j];
		hole = j;
	}
	g_keys[hole] = nullptr;
	--g_tableUsed;
}

inline void *allocate(std::size_t n, bool mayThrow, std::uint32_t lr, const std::uint32_t *frame)
{
#if defined(DSI_NTR_BUILD)
	// 2-4 KB blocks (chunk section ids are exactly 4 KB) from the boot-code pool first:
	// memory nothing else could use, and they stay out of the main heap's holes.
	if (n > 2048u && n <= kPoolPage && g_poolPages != 0)
		if (void *page = poolTake())
		{
			record(page, n, lr, frame, 1u);
			return page;
		}
	// Then a 16 KB slab page (exactly the section id arrays' size class).
	if (n >= 3584u && n <= kPoolPage)
		if (void *page = slabTake())
		{
			record(page, n, lr, frame, 1u);
			return page;
		}
#endif
	void *p = std::malloc(n != 0 ? n : 1);
	if (p != nullptr)
		classAdd(p);
	if (p == nullptr)
	{
		if (mayThrow)
		{
			// The throw usually cannot be caught on the plain DS: most
			// translation units there are built without unwind tables, so it
			// ends in abort() and the console powers off (log 27e5ebef). Leave
			// the evidence in the log first.
			static unsigned reports = 0;
			if (reports < 16u)
			{
				// Who asked: the direct caller and up to two more return addresses
				// found on the stack (same scheme as siteFor()), for the ROM's symbols.
				std::uint32_t chain[3] = {lr, 0, 0};
				unsigned found = 1;
				{
					unsigned limit = kStackWords;
					const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(__dtcm_top);
					const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(frame);
					if (at < top && (top - at) / 4u < limit)
						limit = static_cast<unsigned>((top - at) / 4u);
					else if (at >= top || at < top - 0x4000u)
						limit = 0;
					for (unsigned i = 0; i < limit && found < 3; ++i)
					{
						const std::uint32_t w = frame[i];
						if (w != lr && looksLikeReturnAddress(w))
							chain[found++] = w;
					}
				}
				MC_LOG_ERROR("dsi", "out of memory: operator new(%u) failed, heap inUse=%u KB freeInside=%u KB, caller %08x %08x %08x\n",
					(unsigned)n, (unsigned)(dsiGetHeapInUse() / 1024u), (unsigned)(dsiGetHeapFreeInside() / 1024u),
					(unsigned)chain[0], (unsigned)chain[1], (unsigned)chain[2]);
				if (reports++ == 0u)
					dsiHeapProfileReport();
			}
#if defined(DSI_NTR_BUILD)
			g_dsiNtrOutOfMemory = true;
#endif
			throw std::bad_alloc();
		}
		return nullptr;
	}
	if (n >= kMinBytes)
		record(p, n, lr, frame, 1u);
	else if (kSampleMin != 0 && n >= kSampleMin && (hashPointer(p) & 7u) == 0u)
		record(p, n, lr, frame, kSampleWeight);
	return p;
}
} // namespace

#if defined(DSI_NTR_BUILD)
// Set by a failed operator new; the next tick drops the 3x3 window to one
// chunk (Minecraft::runTick()) to give the memory back before the next one.
volatile bool g_dsiNtrOutOfMemory = false;
#endif

void *operator new(std::size_t n)
{
	return allocate(n, true, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new[](std::size_t n)
{
	return allocate(n, true, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new(std::size_t n, const std::nothrow_t &) noexcept
{
	return allocate(n, false, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new[](std::size_t n, const std::nothrow_t &) noexcept
{
	return allocate(n, false, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void operator delete(void *p) noexcept
{
	if (p == nullptr)
		return;
	forget(p);
#if defined(DSI_NTR_BUILD)
	if (inPool(p))
	{
		poolGive(p);
		return;
	}
	{
		unsigned slabIdx;
		if (slabPageIndex(p, slabIdx))
		{
			slabGive(p, slabIdx);
			return;
		}
	}
#endif
	classRemove(p);
	std::free(p);
}

#if defined(DSI_NTR_BUILD)
extern "C" char __start_dsiboot[] __attribute__((weak));
extern "C" char __stop_dsiboot[] __attribute__((weak));

void dsiReclaimBootCode()
{
	if (g_poolPages != 0 || __start_dsiboot == nullptr || __stop_dsiboot == nullptr)
		return;
	std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(__start_dsiboot);
	const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(__stop_dsiboot);
	const std::size_t codeBytes = end > begin ? end - begin : 0;
	begin = (begin + 31u) & ~static_cast<std::uintptr_t>(31u);
	unsigned pages = end > begin ? static_cast<unsigned>((end - begin) / kPoolPage) : 0u;
	if (pages > kPoolMaxPages)
		pages = kPoolMaxPages;
	g_poolBase = reinterpret_cast<unsigned char *>(begin);
	for (unsigned i = 0; i < pages; ++i)
		g_poolFree[i / 32u] |= 1u << (i % 32u);
	g_poolPages = pages;
	MC_LOG_INFO("dsi", "boot code reclaimed: %u KB of start-up code -> %u pages of 4 KB (%u KB) for chunk sections\n",
		(unsigned)(codeBytes / 1024u), pages, (unsigned)(pages * kPoolPage / 1024u));
}
#endif

void operator delete[](void *p) noexcept
{
	operator delete(p);
}

void operator delete(void *p, const std::nothrow_t &) noexcept
{
	operator delete(p);
}

void operator delete[](void *p, const std::nothrow_t &) noexcept
{
	operator delete(p);
}

void operator delete(void *p, std::size_t) noexcept
{
	operator delete(p);
}

void operator delete[](void *p, std::size_t) noexcept
{
	operator delete(p);
}

void dsiHeapProfileReport()
{
	MC_LOG_INFO("dsi", "heapprof tracked=%uKB in %u blocks (>=%u B exact, %u..%u B sampled x%u) untracked-blocks-dropped=%u (no site slot: %u)\n",
		(unsigned)(g_liveBytes / 1024u), (unsigned)g_liveCount, (unsigned)kMinBytes, (unsigned)kSampleMin,
		(unsigned)kMinBytes, (unsigned)kSampleWeight, (unsigned)g_dropped,
		(unsigned)g_droppedSites);
#if defined(DSI_NTR_BUILD)
	if (g_poolPages != 0)
		MC_LOG_INFO("dsi", "bootpool %u/%u pages in use (peak %u)\n", g_poolUsed, g_poolPages, g_poolPeak);
	MC_LOG_INFO("dsi", "slabs %u live, %u pages in use (peak %u)\n", g_slabsLive, g_slabPagesUsed, g_slabPagesPeak);
#endif
	{
		char line[256];
		int len = std::snprintf(line, sizeof(line), "heapsizes");
		static const char *const kNames[kSizeClasses] = {"16", "32", "64", "128", "256", "512", "1K", "2K", "4K", "8K", "16K", "more"};
		for (int c = 0; c < kSizeClasses && len > 0 && len < static_cast<int>(sizeof(line)) - 24; ++c)
			len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), " %s:%uKB/%u", kNames[c],
				(unsigned)(g_classBytes[c] / 1024u), (unsigned)g_classCount[c]);
		MC_LOG_INFO("dsi", "%s\n", line);
	}
	// Static: the 16 KB DTCM stack has no room for 2 KB of flags.
	static bool printed[kSiteCount];
	std::memset(printed, 0, sizeof(printed));
	for (int rank = 0; rank < kReportRanks; ++rank)
	{
		int best = -1;
		for (std::uint32_t i = 0; i < kSiteCount; ++i)
			if (!printed[i] && g_sites[i].chain[0] != 0 && g_sites[i].bytes != 0 &&
				(best < 0 || g_sites[i].bytes > g_sites[best].bytes))
				best = static_cast<int>(i);
		if (best < 0)
			break;
		printed[best] = true;
		const Site &s = g_sites[best];
		MC_LOG_INFO("dsi", "heapsite %uB x%u %08x %08x %08x\n", (unsigned)s.bytes, (unsigned)s.count,
			(unsigned)s.chain[0], (unsigned)s.chain[1], (unsigned)s.chain[2]);
	}
}

#endif // DSI_HEAP_PROFILE
#endif // DSI_PLATFORM
