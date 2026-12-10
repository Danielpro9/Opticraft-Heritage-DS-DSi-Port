#pragma once

#include <cstdarg>
#include "platform/PlatformConfig.h"

#ifndef MC_LOG_LEVEL
#define MC_LOG_LEVEL 0
#endif

// Initial value of McLog::setSyncWrites(). Defaults on for the consoles, whose
// failure mode is a hang rather than a process exit: there, an unflushed tail
// is the difference between a log that names the last thing that ran and a log
// that stops 8KB early. Desktop keeps the buffered path.
// DSi: periodic "dsi.perf" lines (frame/tick/render phase tables, GPU, DMA,
// sample profile, memory trend, chunk save/generation timings). On by default
// -- the logs are how every real-hardware problem gets found. Their SD commits
// cost 0.1-0.8 s now and then (the log's own logio line reports them); build
// with -DDSI_PERF_LOG=0 for a quiet ROM.
#ifndef DSI_PERF_LOG
#    define DSI_PERF_LOG 1
#endif

#ifndef MC_LOG_SYNC_WRITES
#  if PLATFORM_PS2 || PLATFORM_WII || PLATFORM_DSI
#    define MC_LOG_SYNC_WRITES 1
#  else
#    define MC_LOG_SYNC_WRITES 0
#  endif
#endif

// How many normal synced lines may accumulate before the log file is closed
// and reopened. A close commits the directory entry on the console filesystems,
// but doing it for every line is especially expensive on the PS2 USB/FAT path.
// Errors and warnings always commit immediately, regardless of this value.
//
// DSi used to fall through to the generic default (1: commit every single
// line) despite going through the same kind of SD/FAT path PS2's comment
// above is about. Real-hardware debug.log evidence: a world load/unload
// burst fires ~10-20 Info lines in a row (heap checkpoints, texture IDs),
// each then paying its own fclose()+fopen() on the SD card, and measured
// frame/tick spikes of 3-7 SECONDS land exactly on those bursts (see the
// RenderAPI_DSI.cpp texture-quantization log calls this same investigation
// downgraded from Warning to Info, right next to this value, for the other
// half of the same fix -- a Warning/Error always commits immediately
// regardless of this constant, so batching alone would not have helped
// those). 8 is a first estimate, not a measured optimum: it trades up to 7
// lines of pre-crash log tail (a hang's last Info line may be up to 7 lines
// stale) for roughly an 8x cut in forced commits during a load/unload
// burst. Errors and warnings are unaffected either way -- they still commit
// immediately, so the actual failure signal this project's debugging has
// relied on all session is not weakened by this.
//
// DSi 8 -> 64, now measured: in-world, the steady dsi.perf output is ~4
// Info lines/s, so 8 meant a commit roughly every 2 s. Replaying the
// commit counter over a real-hardware debug.log (328f91c8) put a commit on
// 31 of its 122 "tickphase" lines -- the one perf line written from INSIDE
// runTick(), so its commit lands in the logged "runTick took" figure -- and
// those ticks cost 0-960 ms (mean ~220 ms; worldTick and every other tick
// phase 1-2 ms), while every non-commit tickphase line but one (a genuine
// worldTick spike) was followed by an ordinary tick. 19 of the 27 >=100 ms
// in-world ticks lined up with such a commit. The other ~7 of every 8
// commits land on render-path lines and show up as frame= spikes instead.
// At that rate this is on the order of 10% of play time and most of the
// 0.5-1 s hitches, all from rewriting the same FAT/directory sectors -- the
// SD write pattern that triggers the card's long internal erase stalls.
// The crash handler logs at Error, which commits immediately and carries
// every pending line with it; only a hard hang can now lose up to 63 lines,
// and the return to the menu flushes (Minecraft::runTick()).
//
// DSi 64 -> 256, from log e7f71631: still 41 commits in one ~10 minute
// session, one every ~65 lines (the perf windows alone write ~6 lines per
// 3.4 s), each 0.31-1.04 s -- the runTick/frame spikes of 300 ms and more in
// that log (a 0.9 s frame, 0.7 s ticks) sit next to them, and they add up
// to ~25 s of stalls. At 256 a commit comes roughly every 50 s. A hard hang can
// now lose up to 255 trailing lines (about one minute of play); warnings,
// errors, the crash handler and the return to the menu still commit at once.
#ifndef MC_LOG_COMMIT_EVERY
#  if PLATFORM_PS2
#    define MC_LOG_COMMIT_EVERY 16
#  elif PLATFORM_DSI
#    define MC_LOG_COMMIT_EVERY 256
#  else
#    define MC_LOG_COMMIT_EVERY 1
#  endif
#endif

// Unified diagnostic levels for every target:
//   0 = silent
//   1 = errors/warnings/info + boot milestones
//   2 = debug/frame diagnostics
//   3 = very verbose trace
namespace McLog
{
enum class Level
{
    Error,
    Warning,
    Info,
    Debug,
    Trace
};

// Opens <directory>/debug.log once for the current run. Messages emitted before
// the filesystem/install directory is known are buffered and replayed into the
// file, so early boot diagnostics are not lost. Safe to call more than once;
// the first successful open wins.
bool openSessionFile(const char* directory);

// Explicitly flushes the file sink. Error/warning messages are flushed
// immediately; normal traffic is buffered to avoid turning debug logging into
// a per-line filesystem sync on Wii/PS2.
void flush();

// DSi/DS: writes one sector-sized piece of the waiting lines (or commits the
// file during a long idle stretch) when budgetUs allows; called from the
// frame's idle time. True when it wrote.
bool pumpFile(long budgetUs);
// A full piece is waiting.
bool pumpWaiting();

// Enables crash-oriented file commits. Normal lines are committed in batches
// selected by MC_LOG_COMMIT_EVERY; errors and warnings commit immediately.
// On PS2, per-frame trace breadcrumbs stay buffered so they do not turn the USB
// filesystem into part of the render loop. MC_LOG_SYNC_WRITES picks the initial
// value at build time.
void setSyncWrites(bool enabled);
bool syncWrites();

// How much time the file sink's commits (close + reopen, see Log.cpp) have
// cost since the last call, and how many of them there were. DSi only: a
// commit lands inside whatever operation happened to write the line that
// crossed the threshold, so its cost shows up as a random spike in
// generation steps, saves and ticks -- this says how large it is.
void takeCommitStats(unsigned& count, unsigned long long& totalUs, unsigned& maxUs);
// Slow (>= 3 ms) writes into the log file since the last call; see Log.cpp.
void takeIoStats(unsigned& count, unsigned long long& totalUs, unsigned& maxUs);


// Closes the file sink and clears the early buffer. Kept mainly for tests or a
// future soft-restart path; normal console startup does not need to call it.
void resetPlatformLog();

void write(Level level, const char* category, const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
}

#define MC_LOG_ENABLED(level) (MC_LOG_LEVEL >= (level))
#define MC_LOG_ERROR(category, ...) do { if (MC_LOG_ENABLED(1)) McLog::write(McLog::Level::Error,   category, __VA_ARGS__); } while (0)
#define MC_LOG_WARN(category, ...)  do { if (MC_LOG_ENABLED(1)) McLog::write(McLog::Level::Warning, category, __VA_ARGS__); } while (0)
#define MC_LOG_INFO(category, ...)  do { if (MC_LOG_ENABLED(1)) McLog::write(McLog::Level::Info,    category, __VA_ARGS__); } while (0)
#define MC_LOG_DEBUG(category, ...) do { if (MC_LOG_ENABLED(2)) McLog::write(McLog::Level::Debug,   category, __VA_ARGS__); } while (0)
#define MC_LOG_TRACE(category, ...) do { if (MC_LOG_ENABLED(3)) McLog::write(McLog::Level::Trace,   category, __VA_ARGS__); } while (0)

#ifndef LOGI
#define LOGI(...) MC_LOG_INFO("game", __VA_ARGS__)
#endif
#ifndef LOGW
#define LOGW(...) MC_LOG_WARN("game", __VA_ARGS__)
#endif
#ifndef LOGE
#define LOGE(...) MC_LOG_ERROR("game", __VA_ARGS__)
#endif
