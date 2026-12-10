#ifdef DSI_PLATFORM

#include "dsi/system/DsiSampleProfiler.h"

#if DSI_SAMPLE_PROFILER

#include <nds.h>

#include <cstdint>
#include <cstring>

#include "platform/Log.h"
#include "dsi/system/DsiCrashHandler.h"

// Top of the IRQ-mode stack (BlocksDS linker script). The BIOS IRQ stub pushes
// {r0-r3, r12, lr} there before jumping to libnds' dispatcher, and libnds does
// not nest interrupts (it clears IME around a handler), so the interrupted
// instruction's lr + 4 is always the word right below this address.
extern "C" char __sp_irq[];

// DsiSampleProfilerIrq.s: the registered handler; calls dsiSampleIrq() with a
// pointer to the interrupted code's own lr.
extern "C" void dsiSampleIrqEntry();
extern "C" void dsiSampleIrq(const std::uint32_t *interruptedLr);

// Ends of the two blocks of leaf helpers the compiler calls into: libgcc's
// integer division and soft-float routines, and the memcpy/memset family. A
// sample inside one is charged to the caller as well (lr), so "2% __mulsf3"
// says who multiplies.
extern "C" void __aeabi_uidiv();
extern "C" void __aeabi_fmul();
extern "C" void __aeabi_fdiv();
extern "C" void __aeabi_f2iz();
extern "C" void __aeabi_cfcmple();
extern "C" void __aeabi_memset();

namespace
{
constexpr int kTimer = 3; // 2 is libnds' system counter; 0, 1 and 3 are unused
constexpr unsigned kBucketShift = 7;  // 128-byte buckets: most functions land in a handful
constexpr unsigned kPcBuckets = 4096; // power of two
constexpr unsigned kCallerBuckets = 1024;
constexpr unsigned kProbe = 8;
constexpr int kPcLines = 48; // every line is an SD write: 140 of them were a 0.2-0.5 s stall per report (log 3953964e)
constexpr int kCallerLines = 16;

struct Table
{
	std::uint32_t key[kPcBuckets]; // address >> shift, + 1; 0 = empty
	std::uint16_t count[kPcBuckets];
};

Table g_pc;
std::uint32_t g_callerKey[kCallerBuckets]; // caller address >> 5, + 1
std::uint16_t g_callerCount[kCallerBuckets];
volatile std::uint32_t g_samples = 0;
volatile std::uint32_t g_dropped = 0;
volatile std::uint32_t g_helperSamples = 0;
std::uint32_t g_helperLo = 0, g_helperHi = 0;
std::uint32_t g_memLo = 0, g_memHi = 0;
bool g_started = false;

inline bool insert(std::uint32_t *keys, std::uint16_t *counts, unsigned size, std::uint32_t key)
{
	std::uint32_t slot = (key * 2654435761u) >> 20;
	for (unsigned i = 0; i < kProbe; ++i)
	{
		slot &= size - 1u;
		const std::uint32_t k = keys[slot];
		if (k == key)
		{
			if (counts[slot] != 0xffffu)
				++counts[slot];
			return true;
		}
		if (k == 0u)
		{
			keys[slot] = key;
			counts[slot] = 1;
			return true;
		}
		++slot;
	}
	return false;
}

void report(const std::uint32_t *srcKeys, const std::uint16_t *srcCounts, unsigned size, int lines,
	unsigned shift, const char *tag)
{
	static std::uint32_t keys[kPcBuckets];
	static std::uint16_t counts[kPcBuckets];
	std::memcpy(keys, srcKeys, size * sizeof(std::uint32_t));
	std::memcpy(counts, srcCounts, size * sizeof(std::uint16_t));
	for (int line = 0; line < lines; ++line)
	{
		unsigned best = size;
		for (unsigned i = 0; i < size; ++i)
			if (keys[i] != 0u && (best == size || counts[i] > counts[best]))
				best = i;
		if (best == size || counts[best] < 2)
			break;
		MC_LOG_INFO("dsi.perf", "%s %08lx %u\n", tag, (unsigned long)((keys[best] - 1u) << shift), (unsigned)counts[best]);
		keys[best] = 0;
	}
}
} // namespace

// Hang watchdog. The main loop bumps g_dsiProgress once per presented frame
// (Display_dsi.cpp heartbeat); this 1 kHz IRQ checks it once a second. When it
// stands still for kStallStart seconds the interrupted pc/lr are recorded each
// second, and if it is still stuck after kStallDump seconds they are written to
// the log from here (the only place that still runs in a real hang -- log 6e135d7e
// ended with no CRASH line, so it was not a CPU exception). A stall that ends by
// itself is reported by the main loop through dsiHangReportIfAny().
extern "C" volatile std::uint32_t g_dsiProgress;
volatile std::uint32_t g_dsiProgress = 0;

namespace
{
constexpr unsigned kStallStart = 4;
constexpr unsigned kStallDump = 9;
// Long enough that a slow world load (up to ~8 s so far) never trips it.
constexpr unsigned kStallScreen = 20;
bool g_wdScreened = false;
constexpr unsigned kStallSlots = kStallDump - kStallStart + 1;
std::uint32_t g_wdMs = 0, g_wdLast = 0, g_wdStall = 0, g_wdMaxStall = 0;
std::uint32_t g_wdPc[kStallSlots], g_wdLr[kStallSlots];
bool g_wdDumped = false;

void wdLogSlots(const char *what, unsigned seconds)
{
	MC_LOG_ERROR("dsi", "*** %s: no frame for %us ***\n", what, seconds);
	for (unsigned i = 0; i < kStallSlots; ++i)
		if (g_wdPc[i] != 0u)
			MC_LOG_ERROR("dsi", "  stall t=%us pc=%08lx lr=%08lx\n", kStallStart + i,
				(unsigned long)g_wdPc[i], (unsigned long)g_wdLr[i]);
}
} // namespace

extern "C" void dsiSampleIrq(const std::uint32_t *interruptedLr)
{
	const std::uint32_t pc = *reinterpret_cast<volatile std::uint32_t *>(__sp_irq - 4) - 4u;
	if (++g_wdMs >= 1000u)
	{
		g_wdMs = 0;
		const std::uint32_t now = g_dsiProgress;
		if (now != g_wdLast)
		{
			g_wdLast = now;
			g_wdStall = 0;
		}
		else
		{
			++g_wdStall;
			if (g_wdStall > g_wdMaxStall)
				g_wdMaxStall = g_wdStall;
			if (g_wdStall >= kStallStart && g_wdStall <= kStallDump)
			{
				g_wdPc[g_wdStall - kStallStart] = pc;
				g_wdLr[g_wdStall - kStallStart] = *interruptedLr & ~1u;
			}
			// Nothing here may log or draw: this is the timer interrupt, and the log
			// (snprintf, FILE locks) and the console both reach thread-local storage,
			// which libnds refuses from an interrupt with "Using TLS from IRQ" -- a slow
			// Wi-Fi start (no frames for 9 s) turned into a crash screen that way. The
			// stall slots above are logged by dsiHangReportIfAny() once the main loop
			// draws a frame again.
			g_wdDumped = true;
			g_wdScreened = true;
		}
	}
#if DSI_PERF_LOG && DSI_SAMPLE_PROFILE_LOG
	++g_samples;
	if (!insert(g_pc.key, g_pc.count, kPcBuckets, (pc >> kBucketShift) + 1u))
		++g_dropped;
	if ((pc >= g_helperLo && pc < g_helperHi) || (pc >= g_memLo && pc < g_memHi))
	{
		++g_helperSamples;
		const std::uint32_t caller = *interruptedLr & ~1u;
		insert(g_callerKey, g_callerCount, kCallerBuckets, (caller >> 5) + 1u);
	}
#endif
}

void dsiHangReportIfAny()
{
	// Called from the main loop right after it made progress again: a stall of
	// kStallStart seconds or more that ended on its own (a long load, a slow
	// save) is still worth one line, with the places it was seen in.
	if (g_wdMaxStall < kStallStart)
		return;
	const unsigned seconds = g_wdMaxStall;
	g_wdMaxStall = 0;
	g_wdDumped = false;
	wdLogSlots("STALL ended", seconds);
	for (unsigned i = 0; i < kStallSlots; ++i)
		g_wdPc[i] = g_wdLr[i] = 0;
}

void dsiSampleProfilerStop()
{
	irqDisable(IRQ_TIMER(kTimer));
	timerStop(kTimer);
	g_started = true; // never started again
}

void dsiSampleProfilerTick()
{
	if (!g_started)
	{
		const std::uint32_t helpers[] = {
			reinterpret_cast<std::uint32_t>(&__aeabi_uidiv), reinterpret_cast<std::uint32_t>(&__aeabi_fmul),
			reinterpret_cast<std::uint32_t>(&__aeabi_fdiv), reinterpret_cast<std::uint32_t>(&__aeabi_f2iz),
			reinterpret_cast<std::uint32_t>(&__aeabi_cfcmple)};
		g_helperLo = 0xffffffffu;
		for (std::uint32_t a : helpers)
		{
			a &= ~1u;
			if (a < g_helperLo) g_helperLo = a;
			if (a + 0x200u > g_helperHi) g_helperHi = a + 0x200u;
		}
		const std::uint32_t memA = reinterpret_cast<std::uint32_t>(&__aeabi_memset) & ~1u;
		const std::uint32_t memB = reinterpret_cast<std::uint32_t>(&std::memcpy) & ~1u;
		g_memLo = memA < memB ? memA : memB;
		g_memHi = (memA < memB ? memB : memA) + 0x100u;
		std::memset(&g_pc, 0, sizeof(g_pc));
		std::memset(g_callerKey, 0, sizeof(g_callerKey));
		std::memset(g_callerCount, 0, sizeof(g_callerCount));
		timerStart(kTimer, ClockDivider_64, TIMER_FREQ_64(1000), dsiSampleIrqEntry);
		g_started = true;
		MC_LOG_INFO("dsi", "sample profiler on: 1000 Hz, %u-byte buckets, helpers %08lx-%08lx mem %08lx-%08lx\n",
			1u << kBucketShift, (unsigned long)g_helperLo, (unsigned long)g_helperHi,
			(unsigned long)g_memLo, (unsigned long)g_memHi);
		return;
	}

#if !(DSI_PERF_LOG && DSI_SAMPLE_PROFILE_LOG)
	// Only the hang watchdog runs; the 4096-bucket snapshot and the sort below
	// were a ~10 ms stall every report for lines nobody reads.
	return;
#endif
	// Snapshot and reset with the timer IRQ masked, so no sample lands halfway.
	static Table pcCopy;
	static std::uint32_t callerKey[kCallerBuckets];
	static std::uint16_t callerCount[kCallerBuckets];
	irqDisable(IRQ_TIMER(kTimer));
	std::memcpy(&pcCopy, &g_pc, sizeof(pcCopy));
	std::memcpy(callerKey, g_callerKey, sizeof(callerKey));
	std::memcpy(callerCount, g_callerCount, sizeof(callerCount));
	const std::uint32_t samples = g_samples, dropped = g_dropped, helperSamples = g_helperSamples;
	std::memset(&g_pc, 0, sizeof(g_pc));
	std::memset(g_callerKey, 0, sizeof(g_callerKey));
	std::memset(g_callerCount, 0, sizeof(g_callerCount));
	g_samples = 0;
	g_dropped = 0;
	g_helperSamples = 0;
	irqEnable(IRQ_TIMER(kTimer));

	MC_LOG_INFO("dsi.perf", "sampleprof2 samples=%lu dropped=%lu helpers=%lu\n", (unsigned long)samples,
		(unsigned long)dropped, (unsigned long)helperSamples);
	report(pcCopy.key, pcCopy.count, kPcBuckets, kPcLines, kBucketShift, "sp");
	report(callerKey, callerCount, kCallerBuckets, kCallerLines, 5, "sc");
}

#endif // DSI_SAMPLE_PROFILER
#endif // DSI_PLATFORM
