#include "platform/Log.h"

#include <cstdio>
#include <cstdarg>
#include <cstring>

#if PLATFORM_WII
extern "C" void wiiPlatformLogWrite(const char* line);
#endif

#ifdef DSI_PLATFORM
#include <nds.h>
#include <unistd.h>
#endif

namespace
{
const char* levelName(McLog::Level level)
{
    switch (level)
    {
        case McLog::Level::Error:   return "E";
        case McLog::Level::Warning: return "W";
        case McLog::Level::Info:    return "I";
        case McLog::Level::Debug:   return "D";
        case McLog::Level::Trace:   return "T";
    }
    return "?";
}

#if MC_LOG_LEVEL > 0
FILE* g_logFile = nullptr;
#if defined(DSI_NTR_BUILD)
alignas(64) char g_fileBuffer[4096];
alignas(64) char g_earlyLog[4096];
#else
alignas(64) char g_fileBuffer[8192];
alignas(64) char g_earlyLog[16384];
#endif
std::size_t g_earlyLogSize = 0;
bool g_earlyLogTruncated = false;
#ifdef DSI_PLATFORM
// The lines wait in g_fileBuffer (RAM) and go to the card in sector-sized
// pieces from the frame's idle time before the vblank (McLog::pumpFile()):
// a FILE buffer filling up, or a commit every 256 lines, wrote to the SD card
// from wherever the line came from -- 50-540 ms stalls inside mesh steps and
// frames (log f9e050b1). Errors and warnings still go out at once.
alignas(32) char g_fileIo[512];
std::size_t g_pending = 0;
#endif

void appendEarly(const char* line)
{
#if defined(PS2_REMOTE_DEBUG) && PLATFORM_PS2
    (void)line;
    return;
#else
    if (!line || g_logFile)
        return;

    const std::size_t len = std::strlen(line);
    const std::size_t room = sizeof(g_earlyLog) - g_earlyLogSize;
    if (len <= room)
    {
        std::memcpy(g_earlyLog + g_earlyLogSize, line, len);
        g_earlyLogSize += len;
    }
    else
    {
        g_earlyLogTruncated = true;
    }
#endif
}

bool g_syncWrites = MC_LOG_SYNC_WRITES != 0;
char g_logPath[512] = {};
int g_sinceCommit = 0;

// Reopen the file so the filesystem records what has been written.
//
// fflush() only pushes the FILE buffer down to write(), and on the consoles that
// is where it stops being enough: usbhdfsd and libfat update the directory
// entry -- including the file LENGTH -- when the file is closed, not on every
// write. A run that hangs never closes anything, so the host sees a debug.log of
// zero bytes no matter how much was flushed into it. That is the difference
// between "the log is empty" and "the log was never written", and they look
// identical from the PC.
//
// Closing and reopening in append mode commits the directory entry. It is not
// free, so it is amortised over MC_LOG_COMMIT_EVERY lines, and forced for the
// errors and warnings that matter most.
// Writes into the file that took long enough to be felt (the FILE buffer is
// 8 KB: the write that overflows it goes to the SD card, whose latency is tens
// to hundreds of ms): count, total and worst, reported with the other perf
// lines (takeIoStats()).
unsigned g_slowIoCount = 0;
unsigned long long g_slowIoTotalUs = 0;
unsigned g_slowIoMaxUs = 0;
unsigned g_commitCount = 0;
unsigned long long g_commitTotalUs = 0;
unsigned g_commitMaxUs = 0;

void commitFile()
{
    if (!g_logFile || !g_logPath[0])
        return;

#ifdef DSI_PLATFORM
    if (g_pending > 0)
    {
        std::fwrite(g_fileBuffer, 1, g_pending, g_logFile);
        g_pending = 0;
    }
    const unsigned long long startTicks = systemCounterGetTicks();
#endif
    std::fflush(g_logFile);
#ifdef DSI_PLATFORM
    // fsync updates the directory entry and the FAT in place; closing and
    // reopening the file did the same plus a path lookup, and cost 200-550 ms
    // in the middle of a frame (log 52eef065). Only if the filesystem refuses
    // does it fall back to the old way.
    if (::fsync(fileno(g_logFile)) == 0)
    {
        g_sinceCommit = 0;
        const unsigned long long us = ((systemCounterGetTicks() - startTicks) * 1000000ULL) / (BUS_CLOCK / 64);
        ++g_commitCount;
        g_commitTotalUs += us;
        if (us > g_commitMaxUs)
            g_commitMaxUs = static_cast<unsigned>(us);
        return;
    }
#endif
    std::fclose(g_logFile);
    g_sinceCommit = 0;

    g_logFile = std::fopen(g_logPath, "a");
    if (g_logFile)
#ifdef DSI_PLATFORM
        std::setvbuf(g_logFile, g_fileIo, _IOFBF, sizeof(g_fileIo));
#else
        std::setvbuf(g_logFile, g_fileBuffer, _IOFBF, sizeof(g_fileBuffer));
#endif
#ifdef DSI_PLATFORM
    const unsigned long long us = ((systemCounterGetTicks() - startTicks) * 1000000ULL) / (BUS_CLOCK / 64);
    ++g_commitCount;
    g_commitTotalUs += us;
    if (us > g_commitMaxUs)
        g_commitMaxUs = static_cast<unsigned>(us);
#endif
}

bool isHighFrequencyTrace(McLog::Level level, const char* category)
{
#if PLATFORM_PS2
    return level == McLog::Level::Trace && category && std::strcmp(category, "frame") == 0;
#else
    (void)level;
    (void)category;
    return false;
#endif
}

bool shouldWriteConsole(McLog::Level level, const char* category)
{
#if defined(PS2_REMOTE_DEBUG) && PLATFORM_PS2
    return !isHighFrequencyTrace(level, category);
#else
    (void)level;
    (void)category;
    return true;
#endif
}

void writeFile(const char* line, McLog::Level level, const char* category)
{
    if (!g_logFile || !line)
        return;

#ifdef DSI_PLATFORM
    {
        const std::size_t len = std::strlen(line);
        if (g_pending + len > sizeof(g_fileBuffer))
        {
            // Full (the idle time has not kept up): out now, as before.
            const unsigned long long putStart = systemCounterGetTicks();
            std::fwrite(g_fileBuffer, 1, g_pending, g_logFile);
            g_pending = 0;
            std::fflush(g_logFile);
            const unsigned long long putUs = ((systemCounterGetTicks() - putStart) * 1000000ULL) / (BUS_CLOCK / 64);
            ++g_slowIoCount;
            g_slowIoTotalUs += putUs;
            if (putUs > g_slowIoMaxUs)
                g_slowIoMaxUs = static_cast<unsigned>(putUs);
        }
        if (len > sizeof(g_fileBuffer))
            std::fputs(line, g_logFile);
        else
        {
            std::memcpy(g_fileBuffer + g_pending, line, len);
            g_pending += len;
        }
    }
#else
    std::fputs(line, g_logFile);
#endif

    const bool urgent = level == McLog::Level::Error || level == McLog::Level::Warning;
    if (urgent)
    {
        commitFile();
        return;
    }

    if (!g_syncWrites || isHighFrequencyTrace(level, category))
        return;

#ifdef DSI_PLATFORM
    // Committed from McLog::pumpFile() once the lines are out; only a long
    // run without idle time commits here.
    ++g_sinceCommit; // committed by errors, warnings and McLog::flush() only
#else
    if (++g_sinceCommit >= MC_LOG_COMMIT_EVERY)
        commitFile();
#endif
}
#endif
}

void McLog::takeIoStats(unsigned& count, unsigned long long& totalUs, unsigned& maxUs)
{
#if MC_LOG_LEVEL > 0
    count = g_slowIoCount;
    totalUs = g_slowIoTotalUs;
    maxUs = g_slowIoMaxUs;
    g_slowIoCount = 0;
    g_slowIoTotalUs = 0;
    g_slowIoMaxUs = 0;
#else
    count = 0;
    totalUs = 0;
    maxUs = 0;
#endif
}

void McLog::takeCommitStats(unsigned& count, unsigned long long& totalUs, unsigned& maxUs)
{
#if MC_LOG_LEVEL > 0
    count = g_commitCount;
    totalUs = g_commitTotalUs;
    maxUs = g_commitMaxUs;
    g_commitCount = 0;
    g_commitTotalUs = 0;
    g_commitMaxUs = 0;
#else
    count = 0;
    totalUs = 0;
    maxUs = 0;
#endif
}

bool McLog::openSessionFile(const char* directory)
{
#if MC_LOG_LEVEL > 0
#if defined(PS2_REMOTE_DEBUG) && PLATFORM_PS2
    (void)directory;
    g_earlyLogSize = 0;
    g_earlyLogTruncated = false;
    g_syncWrites = false;
    std::fprintf(stdout,
                 "[MC][I][log] PS2 remote stdout-only level=%d build=%s %s\n",
                 (int)MC_LOG_LEVEL, __DATE__, __TIME__);
    std::fflush(stdout);
    return true;
#endif
    if (g_logFile)
        return true;
    if (!directory || !*directory)
        return false;

    char path[512];
    const std::size_t len = std::strlen(directory);
    const bool hasSeparator = len > 0 && (directory[len - 1] == '/' || directory[len - 1] == '\\' || directory[len - 1] == ':');
    std::snprintf(path, sizeof(path), hasSeparator ? "%sdebug.log" : "%s/debug.log", directory);

    FILE* file = std::fopen(path, "w");
    if (!file)
        return false;

    g_logFile = file;
#ifdef DSI_PLATFORM
    std::setvbuf(g_logFile, g_fileIo, _IOFBF, sizeof(g_fileIo));
    g_pending = 0;
#else
    std::setvbuf(g_logFile, g_fileBuffer, _IOFBF, sizeof(g_fileBuffer));
#endif
    // Retained so commitFile() can reopen the same file in append mode.
    std::snprintf(g_logPath, sizeof(g_logPath), "%s", path);
    g_sinceCommit = 0;

    if (g_earlyLogSize > 0)
        std::fwrite(g_earlyLog, 1, g_earlyLogSize, g_logFile);
    if (g_earlyLogTruncated)
        std::fputs("[MC][W][log] early log buffer was truncated\n", g_logFile);

    g_earlyLogSize = 0;
    g_earlyLogTruncated = false;

    // Record the sink's own configuration first. Reading a truncated log is
    // guesswork without knowing which level was compiled in and whether the
    // tail can be trusted to be complete.
    //
    // build/commit are here to answer a question that costs a whole test cycle
    // otherwise: is the ELF on the card actually the one that was just built?
    // Nothing else in the log distinguishes them -- console boots are
    // deterministic enough (the splash line included, since Random() is seeded
    // from a clock that does not advance on this hardware) that two runs of
    // different binaries can produce byte-identical output up to the point
    // where they diverge. __DATE__/__TIME__ are this file's compile time, so
    // they move whenever Log.h or Log.cpp changes; commit prints
    // MC_LOG_COMMIT_EVERY, which is what decides how many trailing lines a hang
    // may swallow and therefore how far the last line can be trusted.
    char opened[640];
    std::snprintf(opened, sizeof(opened),
                  "[MC][I][log] file=%s level=%d sync=%d commit=%d build=%s %s\n",
                  path, (int)MC_LOG_LEVEL, g_syncWrites ? 1 : 0,
                  (int)MC_LOG_COMMIT_EVERY, __DATE__, __TIME__);
    std::fputs(opened, g_logFile);
    std::fflush(g_logFile);
    // Commit straight away: a debug.log that exists with this one line in it
    // proves the sink reached the device, which is the first thing to rule out
    // when a run produces no diagnostics at all.
    if (g_syncWrites)
        commitFile();

#if PLATFORM_WII
    wiiPlatformLogWrite(opened);
#elif !defined(DSI_NTR_BUILD)
    std::fputs(opened, stdout);
    std::fflush(stdout);
#endif
    return true;
#else
    (void)directory;
    return false;
#endif
}

bool McLog::pumpFile(long budgetUs)
{
#if MC_LOG_LEVEL > 0 && defined(DSI_PLATFORM)
    if (!g_logFile)
        return false;
    // One 512-byte piece a call while there is a full one waiting (a single
    // sector write), then the commit once everything is out. budgetUs: what
    // the caller can spare; a piece is only started with 3 ms of it left.
    bool wrote = false;
    if (budgetUs >= 3000 && g_pending >= sizeof(g_fileIo))
    {
        std::fwrite(g_fileBuffer, 1, sizeof(g_fileIo), g_logFile);
        std::fflush(g_logFile);
        g_pending -= sizeof(g_fileIo);
        std::memmove(g_fileBuffer, g_fileBuffer + sizeof(g_fileIo), g_pending);
        wrote = true;
    }
    // No commit (fsync) from here: it rewrites the FAT and the directory
    // entry, 20-350 ms on these cards whatever the idle time (log cde044f7).
    // Errors and warnings commit, and so do McLog::flush() and closing.
    return wrote;
#else
    (void)budgetUs;
    return false;
#endif
}

bool McLog::pumpWaiting()
{
#if MC_LOG_LEVEL > 0 && defined(DSI_PLATFORM)
    return g_logFile != nullptr && g_pending >= sizeof(g_fileIo);
#else
    return false;
#endif
}

void McLog::flush()
{
#if MC_LOG_LEVEL > 0
    if (g_logFile)
        commitFile();
#endif
}

void McLog::setSyncWrites(bool enabled)
{
#if MC_LOG_LEVEL > 0
    g_syncWrites = enabled;
    if (enabled && g_logFile)
        std::fflush(g_logFile);
#else
    (void)enabled;
#endif
}

bool McLog::syncWrites()
{
#if MC_LOG_LEVEL > 0
    return g_syncWrites;
#else
    return false;
#endif
}

void McLog::resetPlatformLog()
{
#if MC_LOG_LEVEL > 0
    if (g_logFile)
    {
#ifdef DSI_PLATFORM
        if (g_pending > 0)
            std::fwrite(g_fileBuffer, 1, g_pending, g_logFile);
        g_pending = 0;
#endif
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    g_logPath[0] = '\0';
    g_sinceCommit = 0;
    g_earlyLogSize = 0;
    g_earlyLogTruncated = false;
#endif
}

void McLog::write(Level level, const char* category, const char* fmt, ...)
{
#if MC_LOG_LEVEL > 0
#if defined(DSI_PLATFORM) && !DSI_PERF_LOG
    // Periodic performance lines can be compiled out with DSI_PERF_LOG=0: the
    // SD writes they cause are occasional 0.1-0.8 s stalls on real hardware.
    if (level == Level::Info && category != nullptr && category[0] == 'd' &&
        std::strcmp(category, "dsi.perf") == 0)
        return;
#endif
    char message[768];
    va_list ap;
    va_start(ap, fmt);
    ::vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);

    const char* safeCategory = category ? category : "game";
    char line[896];
    ::snprintf(line, sizeof(line), "[MC][%s][%s] %s", levelName(level), safeCategory, message);

    if (g_logFile)
        writeFile(line, level, safeCategory);
    else
        appendEarly(line);

#if PLATFORM_WII
    wiiPlatformLogWrite(line);
#elif defined(DSI_NTR_BUILD)
    // Plain DS: stdout is the boot console, whose text map sits inside the
    // bottom screen's bitmap once the game takes that screen over -- a warning
    // printed later wrote tile numbers over its last rows (photo of 2026-11-18).
#else
    if (shouldWriteConsole(level, safeCategory))
    {
        ::fputs(line, stdout);
        ::fflush(stdout);
    }
#endif
#else
    (void)level;
    (void)category;
    (void)fmt;
#endif
}
