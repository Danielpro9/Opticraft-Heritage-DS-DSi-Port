#pragma once
#ifdef DSI_PLATFORM

// Live-allocation profile by call site, for finding what fills the heap in a
// long session. Replaces the global operator new/delete: every allocation of
// at least kDsiHeapProfileMinBytes is remembered (address -> size, site) until
// it is freed, where a site is the call chain of the allocation as up to
// three return addresses. dsiHeapProfileReport() logs the sites holding the
// most live bytes; the addresses are resolved offline against the ROM's symbol
// list (dist/dsi/OptiCraftDsi.sym.gz, written by CI).
//
// On for the RAM work: only blocks of 512 B or more are tracked (8192
// addresses, 512 sites) -- the ones that hold the megabytes; at 128 B its
// tables filled within a minute (9700 blocks dropped in log bfa85b8c) and
// every small allocation paid a stack scan.
//
// 0 removes it completely (no operator new replacement, nothing to link).
#ifndef DSI_HEAP_PROFILE
// Plain DS: the allocator itself (the boot-code pool and the 4 KB slabs, see
// DsiHeapProfile.cpp) is always on. What DSI_NTR_HEAPDIAG adds is the site report:
// its tables are ~40 KB of the 4 MB, so the release build keeps them small (0). For a
// heap-report build use -DDSI_NTR_HEAPDIAG=1.
#if defined(DSI_NTR_BUILD)
#ifndef DSI_NTR_HEAPDIAG
#define DSI_NTR_HEAPDIAG 0
#endif
#define DSI_HEAP_PROFILE 1
#else
// DSi: off (no longer used; every allocation of 512 B or more paid a stack
// scan and a table insert for it).
#define DSI_HEAP_PROFILE 0
#endif
#endif

#if DSI_HEAP_PROFILE
// Logs the biggest live sites and the tracked totals. Call it on a slow cadence.
void dsiHeapProfileReport();
#else
inline void dsiHeapProfileReport() {}
#endif

#if DSI_HEAP_PROFILE && defined(DSI_NTR_BUILD)
// Plain DS: once the code in the "dsiboot" section (platform/BootCode.h) has run for the
// last time, turns its memory into a pool of 4 KB pages that 2-4 KB allocations (chunk
// section block ids) take first. Logs what it got. Call once, after startGame().
void dsiReclaimBootCode();
#else
inline void dsiReclaimBootCode() {}
#endif

#endif // DSI_PLATFORM
