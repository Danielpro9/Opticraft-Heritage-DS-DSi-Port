#include "platform/Diagnostics.h"

#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiHeapProfile.h"
#include <cstring>

// No last-bad-alloc capture exists yet for DSi (WiiHeap.h's equivalent tracks
// the source line of the allocation that returned null); nothing calls
// platformCaptureBadAlloc() to populate one, so this always reports "none".
const char* platformOomDiagnosticLine(int index)
{
	(void)index;
	return nullptr;
}

void platformMemoryCheckpoint(const char* tag)
{
	// inUse/freeInside: see dsiGetHeapInUse() (DsiEarlyInit.h) -- committed
	// alone cannot tell freed-but-pinned memory from memory still held.
	// +N ms since the previous checkpoint: the world-load checkpoints are the
	// only timeline a load has (log 675115d2: one tick of 66s with nothing to
	// say where it went).
	static unsigned long long s_lastUs = 0;
	const unsigned long long nowUs = PlatformCompat::getMonotonicMicros();
	const unsigned long long sinceMs = s_lastUs == 0 ? 0 : (nowUs - s_lastUs) / 1000ULL;
	s_lastUs = nowUs;
	MC_LOG_INFO("dsi", "heap checkpoint (%s) +%llums: %u KB committed / %u KB ceiling, inUse=%u KB freeInside=%u KB in %u blocks\n",
	            tag ? tag : "?", sinceMs,
	            (unsigned)(dsiGetHeapCommitted() / 1024u),
	            (unsigned)(dsiGetHeapCeiling() / 1024u),
	            (unsigned)(dsiGetHeapInUse() / 1024u),
	            (unsigned)(dsiGetHeapFreeInside() / 1024u),
	            (unsigned)dsiGetHeapFreeBlocks());
#if defined(DSI_NTR_BUILD)
	if (tag != nullptr && (std::strcmp(tag, "startGame RenderEngine") == 0 || std::strcmp(tag, "startGame end") == 0 ||
		 std::strcmp(tag, "worldload end") == 0))
		dsiHeapProfileReport();
#endif
}

void platformHardwareCheckpoint(const char* tag)
{
	(void)tag;
}

long platformHeapFreeKb()
{
	const long ceiling = (long)(dsiGetHeapCeiling() / 1024u);
	const long committed = (long)(dsiGetHeapCommitted() / 1024u);
	return ceiling - committed;
}

void platformCaptureBadAlloc()
{
	// See platformOomDiagnosticLine() above -- nothing to capture into yet.
#if defined(DSI_NTR_BUILD)
	dsiHeapProfileReport();
#endif
}

#endif // DSI_PLATFORM
