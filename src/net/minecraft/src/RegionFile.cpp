#include "platform/WorkProfiler.h"
#include "RegionFile.h"
#include "platform/Log.h"
#include "java/Arithmetic.h"
#include "platform/PlatformConfig.h"

#include <cstring>
#include <ctime>
#include <limits>
#include <stdexcept>
#include <cstdio>
#include <zlib.h>
#if PLATFORM_REGION_WHOLE_FILE_BUFFER
#include "platform/Storage.h"
#endif
#if PLATFORM_DSI
#include "java/System.h"
#endif

// Zeros for the sectors a new file or a grown header is filled with: 16 writes of a
// 256-byte zero block instead of a 4 KB table of zeros kept in the image.
namespace
{
const byte_t kZeroBlock[256] = {};

template <class Stream>
void writeZeroSectors(Stream &f, int sectors)
{
    for (int i = 0; i < sectors * 16; ++i)
        f.write(reinterpret_cast<const char *>(kZeroBlock), sizeof(kZeroBlock));
}
} // namespace

// std::iostream so the same helpers work with a native random-access file or
// the whole-file in-memory backing selected by the storage capability.
template <typename Stream>
static void writeInt32BE(Stream &f, int_t v)
{
    const std::uint32_t bits = static_cast<std::uint32_t>(v);
    byte_t b[4];
    b[0] = JavaArithmetic::byteFromBits(static_cast<ubyte_t>(bits >> 24));
    b[1] = JavaArithmetic::byteFromBits(static_cast<ubyte_t>(bits >> 16));
    b[2] = JavaArithmetic::byteFromBits(static_cast<ubyte_t>(bits >> 8));
    b[3] = JavaArithmetic::byteFromBits(static_cast<ubyte_t>(bits));
    f.write(reinterpret_cast<char *>(b), 4);
}

template <typename Stream>
static int_t readInt32BE(Stream &f)
{
    byte_t b[4] = {};
    f.read(reinterpret_cast<char *>(b), 4);
    if (f.gcount() != 4)
        throw std::runtime_error("Unexpected end of region file");
    const std::uint32_t bits = (static_cast<std::uint32_t>(static_cast<unsigned char>(b[0])) << 24)
                             | (static_cast<std::uint32_t>(static_cast<unsigned char>(b[1])) << 16)
                             | (static_cast<std::uint32_t>(static_cast<unsigned char>(b[2])) << 8)
                             | static_cast<std::uint32_t>(static_cast<unsigned char>(b[3]));
    return JavaArithmetic::intFromBits(bits);
}

template <typename Stream>
static void writeByte(Stream &f, byte_t b)
{
    f.write((char*)&b, 1);
}

template <typename Stream>
static byte_t readByte(Stream &f)
{
    byte_t b = 0;
    f.read((char*)&b, 1);
    if (f.gcount() != 1)
        throw std::runtime_error("Unexpected end of region file");
    return b;
}

template <typename Stream>
static long_t fileLength(Stream &f)
{
    f.clear();
    auto pos = f.tellg();
    f.seekg(0, std::ios::end);
    const auto end = f.tellg();
    if (end < 0)
        throw std::runtime_error("Unable to determine region file length");
    long_t len = static_cast<long_t>(end);
    f.clear();
    f.seekg(pos);
    return len;
}

// Streaming inflate into a bounded, gradually grown buffer. The old code
// committed a flat 1MB vector per chunk read; on the PS2's 32MB heap that
// single spike could exhaust the heap mid-frame. A beta chunk's raw NBT is
// ~85KB, so the caps below stay generous. windowBits selects the container:
// 16+MAX_WBITS = gzip (version 1 chunks), MAX_WBITS = zlib (version 2).
static bool inflateChunkData(const byte_t *src, size_t srcLen, int windowBits,
                             std::vector<byte_t> &out)
{
    PlatformLoadWorkScope inflateWork(PlatformLoadWork::Inflate);
#if PLATFORM_SMALL_REGION_SCRATCH
    const size_t maxOut   = 1024 * 1024;
    const size_t startOut = 64 * 1024;
#else
    const size_t maxOut   = 1024 * 1024;
    const size_t startOut = 256 * 1024;
#endif
    out.clear();
    out.resize(startOut);

    z_stream zs{};
    if (inflateInit2(&zs, windowBits) != Z_OK)
        return false;

    zs.next_in  = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
    zs.avail_in = (uInt)srcLen;

    for (;;)
    {
        zs.next_out  = reinterpret_cast<Bytef*>(out.data() + zs.total_out);
        zs.avail_out = (uInt)(out.size() - (size_t)zs.total_out);
        int status = inflate(&zs, Z_NO_FLUSH);
        if (status == Z_STREAM_END)
            break;
        // Only a full output buffer justifies growing; anything else (corrupt
        // sector, truncated input, over-cap chunk) fails instead of returning
        // partially inflated data.
        const bool outFull = (status == Z_OK || status == Z_BUF_ERROR) && zs.avail_out == 0;
        if (!outFull || out.size() >= maxOut)
        {
            inflateEnd(&zs);
            out.clear();
            return false;
        }
        size_t next = out.size() * 2;
        if (next > maxOut)
            next = maxOut;
        out.resize(next);
    }

    out.resize((size_t)zs.total_out);
    inflateEnd(&zs);
    return true;
}

RegionFile::RegionFile(const std::string &path, bool readOnlyValue) :
    filePath(path),
    sizeDelta(0),
    readOnly(readOnlyValue)
{
    PlatformLoadWorkScope regionWork(PlatformLoadWork::RegionOpen);
    memset(offsets, 0, sizeof(offsets));
    memset(timestamps, 0, sizeof(timestamps));
    memset(entryValid, 0, sizeof(entryValid));

    try
    {
#if PLATFORM_REGION_WHOLE_FILE_BUFFER
#  if PLATFORM_REGION_RANDOM_ACCESS
        const bool existingRegion = dataFile.open(path);
        if (!existingRegion && readOnly)
            throw std::runtime_error("Unable to open read-only region file");
#  else
        std::vector<unsigned char> existing;
        if (!PlatformStorage::readFile(path, existing) && readOnly)
            throw std::runtime_error("Unable to open read-only region file");
        dataFile.replaceBuffer(std::move(existing));
#  endif
        dataFile.seekg(0);
        dataFile.seekp(0);
#else
        if (readOnly)
            dataFile.open(path, std::ios::in | std::ios::binary);
        else
        {
            dataFile.open(path, std::ios::in | std::ios::out | std::ios::binary);
            if (!dataFile.is_open())
                dataFile.open(path, std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc);
        }
        if (!dataFile.is_open())
            throw std::runtime_error("Unable to open region file");
#endif

        long_t headerLength = fileLength(dataFile);
        if (headerLength < 8192)
        {
            if (readOnly)
                throw std::runtime_error("Read-only region file header is incomplete");
            dataFile.clear();
            if (headerLength < 4096)
            {
                dataFile.seekp(0);
                writeZeroSectors(dataFile, 1);
                writeZeroSectors(dataFile, 1);
                sizeDelta = JavaArithmetic::intAdd(sizeDelta, static_cast<int_t>(8192 - headerLength));
                headerLength = 8192;
            }
            else
            {
                dataFile.seekp(0, std::ios::end);
            }
            while (headerLength < 8192)
            {
                writeZeroSectors(dataFile, 1);
                headerLength += 4096;
                sizeDelta = JavaArithmetic::intAdd(sizeDelta, 4096);
            }
            if (!dataFile)
                throw std::runtime_error("Unable to initialize region file header");
            dataFile.flush();
        }

        // Pad to 4096-byte boundary
        long_t len = fileLength(dataFile);
        if ((len & 4095) != 0)
        {
            if (readOnly)
                throw std::runtime_error("Read-only region file is not sector aligned");
            dataFile.seekp(0, std::ios::end);
            int pad = (int)(4096 - (len & 4095));
            for (int i = 0; i < pad; i++)
                writeByte(dataFile, 0);
            dataFile.flush();
        }

        int sectorCount = (int)(fileLength(dataFile) / 4096);
        if (sectorCount < 2)
            throw std::runtime_error("Region file header is incomplete");
        sectorFree.assign(sectorCount, true);
        sectorOwner.assign(sectorCount, -1);
        sectorFree[0] = false; // offset table sector
        sectorFree[1] = false; // timestamp table sector
        sectorOwner[0] = -2;  // header / never allocatable
        sectorOwner[1] = -2;

        // Read and validate the offset table.
        //
        // A region entry owns a contiguous run of sectors.  The old port only
        // checked that each run ended inside the file, then marked it used.
        // If an already-corrupt .mcr contained two entries for the same sector,
        // both entries looked valid.  Saving either chunk later freed the run
        // before allocating its replacement, making the still-live entry point
        // at storage which could be given to another chunk.  The result on the
        // next load is the familiar "wrong location; relocating" message --
        // and, worse, it spreads the corruption on every save.
        //
        // Keep the first valid owner in physical/header order. Invalid entries
        // remain in the header so a read is reported as an error rather than as
        // a missing chunk. This prevents the provider from regenerating and
        // later overwriting data that may still be recoverable externally.
        dataFile.seekg(0);
        for (int i = 0; i < 1024; i++)
        {
            int_t v = readInt32BE(dataFile);
            offsets[i] = v;
            if (v == 0)
                continue;

            int start  = v >> 8;
            int length = v & 0xff;
            bool valid = start >= 2 && length > 0 &&
                         start + length <= (int)sectorFree.size();
            if (valid)
            {
                for (int s = 0; s < length; s++)
                {
                    if (sectorOwner[start + s] != -1)
                    {
                        valid = false;
                        break;
                    }
                }
            }

            if (!valid)
            {
                entryValid[i] = false;
                MC_LOG_WARN("chunk", "[region] invalid/overlapping sector entry %d in %s; preserving chunk data\n",
                            i, filePath.c_str());

                // Do not let later saves reuse the in-range portion of an
                // invalid entry.  Even though we cannot trust it enough to
                // load, those bytes may still be recoverable.  A successful
                // rewrite of this header entry will point elsewhere; after the
                // region is reopened these stale sectors become free normally.
                if (length > 0)
                {
                    int reserveStart = start < 2 ? 2 : start;
                    int reserveEnd = start + length;
                    if (reserveEnd > (int)sectorFree.size())
                        reserveEnd = (int)sectorFree.size();
                    if (reserveStart < 0)
                        reserveStart = 0;
                    for (int s = reserveStart; s < reserveEnd; s++)
                    {
                        sectorFree[s] = false;
                        if (sectorOwner[s] == -1)
                            sectorOwner[s] = -2;
                    }
                }
                continue;
            }

            entryValid[i] = true;
            for (int s = 0; s < length; s++)
            {
                sectorOwner[start + s] = i;
                sectorFree[start + s] = false;
            }
        }

        // Read timestamp table
        for (int i = 0; i < 1024; i++)
            timestamps[i] = readInt32BE(dataFile);

    }
    catch (...)
    {
        // Silently continue (matching Java behavior)
    }
}

RegionFile::~RegionFile()
{
    close();
}

int_t RegionFile::getSizeDelta()
{
    std::lock_guard<std::mutex> lock(mtx);
    int_t d = sizeDelta;
    sizeDelta = 0;
    return d;
}

bool RegionFile::outOfBounds(int_t x, int_t z)
{
    return x < 0 || x >= 32 || z < 0 || z >= 32;
}

int_t RegionFile::getOffset(int_t x, int_t z)
{
    return offsets[x + z * 32];
}

void RegionFile::setOffset(int_t x, int_t z, int_t value)
{
    offsets[x + z * 32] = value;
#if PLATFORM_DSI
    // See pendingHeaderUpdates (RegionFile.h): deferred to flushHeaderLocked().
    ++pendingHeaderUpdates;
#else
    dataFile.clear();
    dataFile.seekp((x + z * 32) * 4);
    writeInt32BE(dataFile, value);
#endif
}

#if PLATFORM_DSI
void RegionFile::flushPendingHeader()
{
    std::lock_guard<std::mutex> lock(mtx);
    flushHeaderLocked();
}

// Real-hardware logs 54293f98/83c6c902/ab9a0d9c: "anvil save write" stayed at
// 320-560ms per chunk even after the data went out as one sector-aligned
// write. Each save still touched the card in separate places -- the chunk's
// sectors, then sector 0 of the region file for its 4-byte offset entry --
// and an SD card pays its worst latency for small scattered writes. The
// offset table is now written whole, once per kDsiHeaderFlushEvery saves.
void RegionFile::flushHeaderLocked()
{
    // Data before the header that points at it -- see appendBuffer.
    flushAppendLocked();
    if (pendingHeaderUpdates == 0 && pendingFreeSectors.empty())
        return;
    byte_t table[4096];
    for (int_t i = 0; i < 1024; ++i)
    {
        table[i * 4 + 0] = static_cast<byte_t>((offsets[i] >> 24) & 0xff);
        table[i * 4 + 1] = static_cast<byte_t>((offsets[i] >> 16) & 0xff);
        table[i * 4 + 2] = static_cast<byte_t>((offsets[i] >> 8) & 0xff);
        table[i * 4 + 3] = static_cast<byte_t>(offsets[i] & 0xff);
    }
    dataFile.clear();
    dataFile.seekp(0);
    dataFile.write(reinterpret_cast<const char *>(table), 4096);
    if (!dataFile)
        return; // keep the old sectors reserved; retried on the next flush
    // The header on disk now points at the new runs: the old ones may be reused.
    for (const std::pair<int_t, int_t> &entry : pendingFreeSectors)
    {
        const int_t sector = entry.first;
        if (sector >= 2 && sector < (int_t)sectorOwner.size() && sectorOwner[sector] == entry.second)
        {
            sectorOwner[sector] = -1;
            sectorFree[sector] = true;
        }
    }
    pendingFreeSectors.clear();
    pendingHeaderUpdates = 0;
}
#endif

void RegionFile::setTimestamp(int_t x, int_t z, int_t value)
{
    timestamps[x + z * 32] = value;
#if PLATFORM_DSI
    // See timestampsDirty (RegionFile.h): one 4-byte write here was a seek
    // plus a read-modify-write of a whole SD sector on every chunk save.
    timestampsDirty = true;
#else
    dataFile.clear();
    dataFile.seekp(4096 + (x + z * 32) * 4);
    writeInt32BE(dataFile, value);
#endif
}

bool RegionFile::hasChunk(int_t x, int_t z)
{
    std::lock_guard<std::mutex> lock(mtx);
    if (outOfBounds(x, z)) return false;
    return getOffset(x, z) != 0;
}

// Returns raw (inflated) chunk bytes, or empty on failure
bool RegionFile::getChunkData(int_t x, int_t z, std::vector<byte_t> &out,
                              ReadStatus *status)
{
    std::lock_guard<std::mutex> lock(mtx);
    out.clear();

    const auto fail = [status](ReadStatus failure)
    {
        if (status != nullptr)
            *status = failure;
        return false;
    };

    if (outOfBounds(x, z)) return fail(ReadStatus::InvalidCoordinates);

    const int_t entryIndex = x + z * 32;
    int_t offset = getOffset(x, z);
    if (offset == 0) return fail(ReadStatus::Missing);

    // A non-zero offset is not necessarily readable.  The constructor marks
    // out-of-range/overlapping header entries invalid; never follow one into
    // another chunk's sectors.
    if (!entryValid[entryIndex])
        return fail(ReadStatus::InvalidSector);

    int_t sectorStart  = offset >> 8;
    int_t sectorLength = offset & 0xff;

    if (sectorStart < 2 || sectorLength <= 0)
        return fail(ReadStatus::InvalidSector);
    if (sectorStart + sectorLength > (int_t)sectorFree.size())
        return fail(ReadStatus::InvalidSector);

    // Re-check ownership as a cheap invariant guard.  This catches an internal
    // allocator bookkeeping bug before it can turn into a wrong-chunk read.
    for (int_t s = 0; s < sectorLength; s++)
    {
        if (sectorOwner[sectorStart + s] != entryIndex)
            return fail(ReadStatus::InvalidSector);
    }
#if PLATFORM_DSI
    // Sectors saved moments ago may still be only in memory -- see appendBuffer.
    flushAppendIfOverlapsLocked(sectorStart, sectorLength);
#endif

    try
    {
#if PLATFORM_REGION_RANDOM_ACCESS
        const std::size_t sectorBytes = static_cast<std::size_t>(sectorLength) * 4096u;
        ioScratch.resize(sectorBytes);
        dataFile.clear();
        dataFile.seekg(static_cast<long_t>(JavaArithmetic::intMul(sectorStart, 4096)));
        {
            PlatformLoadWorkScope readWork(PlatformLoadWork::RegionRead);
            dataFile.read(reinterpret_cast<char*>(ioScratch.data()), static_cast<std::streamsize>(sectorBytes));
        }
        if (!dataFile || dataFile.gcount() != static_cast<std::streamsize>(sectorBytes))
            return fail(ReadStatus::TruncatedData);

        const unsigned char *sectorData = reinterpret_cast<const unsigned char*>(ioScratch.data());
        const std::uint32_t lengthBits = (static_cast<std::uint32_t>(sectorData[0]) << 24)
                                       | (static_cast<std::uint32_t>(sectorData[1]) << 16)
                                       | (static_cast<std::uint32_t>(sectorData[2]) << 8)
                                       | static_cast<std::uint32_t>(sectorData[3]);
        const int_t dataLength = JavaArithmetic::intFromBits(lengthBits);
        if (dataLength <= 0 || dataLength > 4096 * sectorLength)
            return fail(ReadStatus::InvalidLength);
        if (static_cast<std::size_t>(dataLength) + 4u > sectorBytes)
            return fail(ReadStatus::TruncatedData);

        const byte_t version = static_cast<byte_t>(sectorData[4]);
        const byte_t *compressedData = ioScratch.data() + 5;
        const std::size_t compressedLength = static_cast<std::size_t>(dataLength) - 1u;
#else
        dataFile.clear();
        dataFile.seekg(static_cast<long_t>(JavaArithmetic::intMul(sectorStart, 4096)));
        int_t dataLength = readInt32BE(dataFile);
        if (dataLength <= 0 || dataLength > 4096 * sectorLength)
            return fail(ReadStatus::InvalidLength);

        byte_t version = readByte(dataFile);

        ioScratch.resize((size_t)dataLength - 1u);
        dataFile.read((char*)ioScratch.data(), dataLength - 1);
        if (!dataFile || dataFile.gcount() != dataLength - 1)
            return fail(ReadStatus::TruncatedData);
        const byte_t *compressedData = ioScratch.data();
        const std::size_t compressedLength = ioScratch.size();
#endif

        if (version == 1)
        {
            // GZIP
            if (!inflateChunkData(compressedData, compressedLength, 16 + MAX_WBITS, out))
                return fail(ReadStatus::DecompressionFailed);
        }
        else if (version == 2)
        {
            // Deflate (zlib)
            if (!inflateChunkData(compressedData, compressedLength, MAX_WBITS, out))
                return fail(ReadStatus::DecompressionFailed);
        }
        else
        {
            return fail(ReadStatus::UnsupportedCompression);
        }

        if (status != nullptr)
            *status = ReadStatus::Success;
        return true;
    }
    catch (...)
    {
        out.clear();
        return fail(ReadStatus::IoError);
    }
    out.clear();
    return fail(ReadStatus::IoError);
}

// Deliberately NOT a refactor of getChunkData() above (same sector-locate-and-
// read prefix, duplicated instead of shared): getChunkData() is still used
// as-is by every other caller/platform, including ones that may genuinely
// run this under real concurrency (PS2/Wii's ThreadedFileIOBase), and this
// method exists only for ChunkProvider's DSi-only sliced chunk-load path
// (see its own comment) to run inflate() itself in budgeted slices instead
// of here. Duplicating this prefix costs a few dozen lines; reusing it would
// mean either locking twice (getChunkData calling this, a second lock
// acquisition after this one already released it -- a window where a
// concurrent write() could invalidate the sector between the two) or
// restructuring getChunkData()'s own locking for a caller it does not have
// yet on any other platform.
bool RegionFile::readCompressedChunkSector(int_t x, int_t z, std::vector<byte_t> &compressedOut,
                                            byte_t &versionOut, ReadStatus *status)
{
    std::lock_guard<std::mutex> lock(mtx);
    compressedOut.clear();
    versionOut = 0;

    const auto fail = [status](ReadStatus failure)
    {
        if (status != nullptr)
            *status = failure;
        return false;
    };

    if (outOfBounds(x, z)) return fail(ReadStatus::InvalidCoordinates);

    const int_t entryIndex = x + z * 32;
    int_t offset = getOffset(x, z);
    if (offset == 0) return fail(ReadStatus::Missing);

    if (!entryValid[entryIndex])
        return fail(ReadStatus::InvalidSector);

    int_t sectorStart  = offset >> 8;
    int_t sectorLength = offset & 0xff;

    if (sectorStart < 2 || sectorLength <= 0)
        return fail(ReadStatus::InvalidSector);
    if (sectorStart + sectorLength > (int_t)sectorFree.size())
        return fail(ReadStatus::InvalidSector);

    for (int_t s = 0; s < sectorLength; s++)
    {
        if (sectorOwner[sectorStart + s] != entryIndex)
            return fail(ReadStatus::InvalidSector);
    }
#if PLATFORM_DSI
    // Sectors saved moments ago may still be only in memory -- see appendBuffer.
    flushAppendIfOverlapsLocked(sectorStart, sectorLength);
#endif

    try
    {
#if PLATFORM_REGION_RANDOM_ACCESS
        const std::size_t sectorBytes = static_cast<std::size_t>(sectorLength) * 4096u;
        ioScratch.resize(sectorBytes);
        dataFile.clear();
        dataFile.seekg(static_cast<long_t>(JavaArithmetic::intMul(sectorStart, 4096)));
        {
            PlatformLoadWorkScope readWork(PlatformLoadWork::RegionRead);
            dataFile.read(reinterpret_cast<char*>(ioScratch.data()), static_cast<std::streamsize>(sectorBytes));
        }
        if (!dataFile || dataFile.gcount() != static_cast<std::streamsize>(sectorBytes))
            return fail(ReadStatus::TruncatedData);

        const unsigned char *sectorData = reinterpret_cast<const unsigned char*>(ioScratch.data());
        const std::uint32_t lengthBits = (static_cast<std::uint32_t>(sectorData[0]) << 24)
                                       | (static_cast<std::uint32_t>(sectorData[1]) << 16)
                                       | (static_cast<std::uint32_t>(sectorData[2]) << 8)
                                       | static_cast<std::uint32_t>(sectorData[3]);
        const int_t dataLength = JavaArithmetic::intFromBits(lengthBits);
        if (dataLength <= 0 || dataLength > 4096 * sectorLength)
            return fail(ReadStatus::InvalidLength);
        if (static_cast<std::size_t>(dataLength) + 4u > sectorBytes)
            return fail(ReadStatus::TruncatedData);

        const byte_t version = static_cast<byte_t>(sectorData[4]);
        const byte_t *compressedData = ioScratch.data() + 5;
        const std::size_t compressedLength = static_cast<std::size_t>(dataLength) - 1u;
#else
        dataFile.clear();
        dataFile.seekg(static_cast<long_t>(JavaArithmetic::intMul(sectorStart, 4096)));
        int_t dataLength = readInt32BE(dataFile);
        if (dataLength <= 0 || dataLength > 4096 * sectorLength)
            return fail(ReadStatus::InvalidLength);

        byte_t version = readByte(dataFile);

        ioScratch.resize((size_t)dataLength - 1u);
        dataFile.read((char*)ioScratch.data(), dataLength - 1);
        if (!dataFile || dataFile.gcount() != dataLength - 1)
            return fail(ReadStatus::TruncatedData);
        const byte_t *compressedData = ioScratch.data();
        const std::size_t compressedLength = ioScratch.size();
#endif

        if (version != 1 && version != 2)
            return fail(ReadStatus::UnsupportedCompression);

        compressedOut.assign(compressedData, compressedData + compressedLength);
        versionOut = version;
        if (status != nullptr)
            *status = ReadStatus::Success;
        return true;
    }
    catch (...)
    {
        compressedOut.clear();
        return fail(ReadStatus::IoError);
    }
}

void RegionFile::write(int_t x, int_t z, const byte_t *rawData, int_t rawLength)
{
    std::lock_guard<std::mutex> lock(mtx);
    if (readOnly)
        return;

    try
    {
        if (outOfBounds(x, z) || rawData == nullptr || rawLength <= 0)
            return;

        // Compress with zlib deflate.
        uLongf compLen = compressBound((uLong)rawLength);
        if (compLen > static_cast<uLongf>(std::numeric_limits<std::size_t>::max()))
            return;
        ioScratch.resize(static_cast<std::size_t>(compLen));
        // Console chunk writes run synchronously inside a world tick, so the
        // deflate level is frame time, not disk space. Level 1 is several times
        // faster than level 6 for roughly 10-15% larger sectors, which the
        // region format absorbs in sector rounding anyway. Both levels produce
        // ordinary zlib streams, so saves stay readable by every other build.
#if PLATFORM_FAST_REGION_COMPRESSION
        const int compressionLevel = Z_BEST_SPEED;
#else
        const int compressionLevel = Z_DEFAULT_COMPRESSION;
#endif
#if defined(DSI_NTR_BUILD)
        // 4 KB window / memLevel 6: ~50 KB of deflate state instead of ~270 KB.
        int status;
        {
            z_stream zs;
            std::memset(&zs, 0, sizeof(zs));
            status = deflateInit2(&zs, compressionLevel, Z_DEFLATED, 12, 6, Z_DEFAULT_STRATEGY);
            if (status == Z_OK)
            {
                zs.next_in = reinterpret_cast<Bytef *>(const_cast<byte_t *>(rawData));
                zs.avail_in = (uInt)rawLength;
                zs.next_out = reinterpret_cast<Bytef *>(ioScratch.data());
                zs.avail_out = (uInt)compLen;
                status = deflate(&zs, Z_FINISH);
                compLen = zs.total_out;
                deflateEnd(&zs);
                status = status == Z_STREAM_END ? Z_OK : Z_BUF_ERROR;
            }
        }
#else
        int status = compress2(reinterpret_cast<Bytef *>(ioScratch.data()), &compLen,
                               reinterpret_cast<const Bytef *>(rawData),
                               (uLong)rawLength, compressionLevel);
#endif
        if (status != Z_OK)
            return;

        if (compLen > static_cast<uLongf>(std::numeric_limits<std::size_t>::max()))
            return;
        ioScratch.resize(static_cast<std::size_t>(compLen));
        writeCompressedSectorsLocked(x, z, ioScratch.data(), ioScratch.size());
    }
    catch (...)
    {
        // Keep the previous header/allocation whenever possible.  Most writes
        // above are copy-on-write specifically so an exception does not free the
        // only known-good sector run.
    }
}

void RegionFile::writeAlreadyCompressed(int_t x, int_t z, const byte_t *compressedData,
                                         std::size_t compressedLength)
{
    std::lock_guard<std::mutex> lock(mtx);
    if (readOnly)
        return;

    try
    {
        if (outOfBounds(x, z) || compressedData == nullptr || compressedLength == 0)
            return;
        // Caller (ChunkProvider's sliced save path) already ran deflate() to
        // completion itself, in budget-sized slices across several real ticks
        // instead of one compress2() call blocking a single tick for the
        // whole thing. From here on this is exactly write()'s own sector
        // allocation and file write, unchanged -- that part was never the
        // slow one (it is a single buffered write, not a CPU-bound loop) and
        // stays a single atomic step same as before.
        writeCompressedSectorsLocked(x, z, compressedData, compressedLength);
    }
    catch (...)
    {
        // Same reasoning as write()'s own catch: copy-on-write below means an
        // exception here leaves the previous header/allocation intact.
    }
}

void RegionFile::writeCompressedSectorsLocked(int_t x, int_t z, const byte_t *compressedData,
                                                std::size_t compressedBytes)
{
    try
    {
        if (compressedBytes > std::numeric_limits<std::size_t>::max() - 5u)
            return;

        const std::size_t sectorNeededSize = (compressedBytes + 5u) / 4096u + 1u;
        if (sectorNeededSize >= 256u)
            return;
        const int_t sectorNeeded = static_cast<int_t>(sectorNeededSize);

#if PLATFORM_REGION_RANDOM_ACCESS
        if (!dataFile.materializeForWrite())
            return;
#endif

        const int_t entryIndex = x + z * 32;
        const int_t existingOffset = getOffset(x, z);
        const int_t existingSector = existingOffset >> 8;
        const int_t existingLength = existingOffset & 0xff;

        // Trust an old allocation only if the constructor validated the header
        // AND every sector is still owned by this exact chunk entry.
        bool existingOwned = existingOffset != 0 && entryValid[entryIndex] &&
                             existingSector >= 2 && existingLength > 0 &&
                             existingSector + existingLength <= (int_t)sectorOwner.size();
        if (existingOwned)
        {
            for (int_t i = 0; i < existingLength; i++)
            {
                if (sectorOwner[existingSector + i] != entryIndex)
                {
                    existingOwned = false;
                    break;
                }
            }
        }

        if (existingOffset != 0 && !existingOwned)
        {
            // Never free or overwrite sectors from an invalid/overlapping entry.
            // They may belong to another valid chunk.  Allocate fresh storage
            // below and repair only this header slot.
            MC_LOG_INFO("chunk", "[region] rewriting unsafe entry %d (%d,%d) in %s using fresh sectors\n",
                        entryIndex, x, z, filePath.c_str());
            entryValid[entryIndex] = false;
        }

#if PLATFORM_DSI
        const long_t dsiWriteStartNs = System::nanoTime();
        bool dsiGrew = false;
#endif
        if (existingOwned && existingLength == sectorNeeded)
        {
            // Same-size rewrite is safe in place because ownership is proven.
            writeSector(existingSector, compressedData, (int_t)compressedBytes);
        }
        else
        {
            // Copy-on-write for resized chunks.  Crucially, do NOT free the old
            // run before the replacement has been written and published in the
            // header.  If an I/O failure happens midway, the old header/data pair
            // is still intact instead of pointing at sectors already reused by
            // another chunk.
            int_t runStart = -1;
            int_t runLen = 0;
            for (int_t i = 2; i < (int_t)sectorFree.size(); i++)
            {
                if (sectorFree[i])
                {
                    if (runLen == 0)
                        runStart = i;
                    ++runLen;
                    if (runLen >= sectorNeeded)
                        break;
                }
                else
                {
                    runLen = 0;
                    runStart = -1;
                }
            }

            if (runLen < sectorNeeded)
            {
                // Grow the file.  Keep sectorOwner exactly in sync with
                // sectorFree so later ownership checks remain reliable.
                runStart = (int_t)sectorFree.size();
#if PLATFORM_DSI
                dsiGrew = true;
#endif
#if !PLATFORM_DSI
                // DSi skips the zero fill: writeSector() below writes the
                // whole padded run at exactly the old end of the file, which
                // extends it by the same sectors in one write instead of two.
                dataFile.clear();
                dataFile.seekp(0, std::ios::end);
#endif
                for (int_t i = 0; i < sectorNeeded; i++)
                {
#if !PLATFORM_DSI
                    writeZeroSectors(dataFile, 1);
#endif
                    sectorFree.push_back(false);
                    sectorOwner.push_back(entryIndex);
                }
                sizeDelta = JavaArithmetic::intAdd(sizeDelta, JavaArithmetic::intMul(4096, sectorNeeded));
            }

            // Write the replacement before changing the on-disk header.
            writeSector(runStart, compressedData, (int_t)compressedBytes, runLen < sectorNeeded);
            if (!dataFile)
            {
                // The old allocation is still untouched/published.  For a grown
                // run the appended sectors simply remain unreachable garbage and
                // will be reclaimed on next open if the stream recovers.
                return;
            }

            // If the run came from existing free space, claim it now.
            if (runLen >= sectorNeeded)
            {
                for (int_t i = 0; i < sectorNeeded; i++)
                {
                    sectorFree[runStart + i] = false;
                    sectorOwner[runStart + i] = entryIndex;
                }
            }

            setOffset(x, z, JavaArithmetic::intShl(runStart, 8) | sectorNeeded);
            if (!dataFile)
                return;
            entryValid[entryIndex] = true;

            // Only after the new header is published may the previous allocation
            // become reusable, and only sectors proven to belong to this entry.
            if (existingOwned)
            {
                for (int_t i = 0; i < existingLength; i++)
                {
                    const int_t s = existingSector + i;
                    if (s >= 2 && s < (int_t)sectorOwner.size() &&
                        sectorOwner[s] == entryIndex)
                    {
#if PLATFORM_DSI
                        // The on-disk header still points here until
                        // flushHeaderLocked(); keep it reserved until then.
                        // Owner -2 ("referenced by a header entry") keeps the
                        // ownership check above from treating it as this
                        // chunk's current run.
                        sectorOwner[s] = -2;
                        pendingFreeSectors.emplace_back(s, -2);
#else
                        sectorOwner[s] = -1;
                        sectorFree[s] = true;
#endif
                    }
                }
            }
        }

        setTimestamp(x, z, JavaArithmetic::longToInt(static_cast<long_t>(time(nullptr))));
        if (!dataFile)
            return;

        dirty = true;
#if PLATFORM_REGION_WHOLE_FILE_BUFFER
        flushed = false;
#endif
#if PLATFORM_DSI
        const long_t dsiDataDoneNs = System::nanoTime();
        // Each flush rewrites sector 0 of the region file, which an SD card
        // takes 33 ms to 1 s for (log e1b3a3fe), whatever the number of
        // entries it carries. 32 saves between flushes instead of 8: a quarter
        // as many of those stalls during play; menus flush the rest
        // (flushPendingHeader()). A power loss without quitting through the
        // menu reverts at most the last 32 saved chunks to their previous
        // saved state; nothing is ever corrupted (see pendingFreeSectors).
        constexpr int kDsiHeaderFlushEvery = 32;
        const bool dsiFlushHeader = pendingHeaderUpdates >= kDsiHeaderFlushEvery;
        if (dsiFlushHeader)
            flushHeaderLocked();
        const long_t dsiDataUs = (dsiDataDoneNs - dsiWriteStartNs) / 1000;
        const long_t dsiHeaderUs = (System::nanoTime() - dsiDataDoneNs) / 1000;
        if (dsiDataUs + dsiHeaderUs >= 20000)
            MC_LOG_INFO("dsi", "region write %d,%d: data=%lldus (%d sectors%s) header=%lldus%s\n",
                (int)x, (int)z, (long long)dsiDataUs, (int)sectorNeeded, dsiGrew ? ", grew file" : "",
                (long long)dsiHeaderUs, dsiFlushHeader ? " (flushed)" : "");
#endif
        // Do not flush on every chunk write during gameplay. The close()/
        // RegionFileCache::clearCache() path still flushes on save-all/exit, while
        // avoiding a disk-sync spike for every incremental chunk eviction.
    }
    catch (...)
    {
        // Keep the previous header/allocation whenever possible.  Most writes
        // above are copy-on-write specifically so an exception does not free the
        // only known-good sector run.
    }
}

void RegionFile::writeSector(int_t sectorNum, const byte_t *data, int_t length, bool appendsToEnd)
{
#if PLATFORM_DSI
    // One write of whole 4 KiB sectors -- the 5-byte chunk header, the data
    // and the zero padding to the end of the last sector -- instead of three
    // writes ending mid-sector. Real-hardware logs 54293f98/83c6c902:
    // "anvil save write" took 320-420ms for 1.7-3KB of compressed chunk. A
    // write that covers whole card sectors needs no read-modify-write of a
    // partially written one, and growing the file this way allocates its
    // clusters once (the grow path no longer zero-fills first). The padding
    // is what the zero fill used to leave there, so the file is identical.
    // Same sector count writeCompressedSectorsLocked() allocated (its
    // formula, including the extra sector when length + 5 is an exact
    // multiple of 4096), so a grown file ends exactly where sectorFree says.
    const std::size_t total = ((static_cast<std::size_t>(length) + 5u) / 4096u + 1u) * 4096u;
    sectorScratch.assign(total, 0);
    sectorScratch[0] = static_cast<byte_t>(((length + 1) >> 24) & 0xff);
    sectorScratch[1] = static_cast<byte_t>(((length + 1) >> 16) & 0xff);
    sectorScratch[2] = static_cast<byte_t>(((length + 1) >> 8) & 0xff);
    sectorScratch[3] = static_cast<byte_t>((length + 1) & 0xff);
    sectorScratch[4] = 2; // version 2 = zlib deflate
    std::memcpy(sectorScratch.data() + 5, data, static_cast<std::size_t>(length));

    // See appendBuffer (RegionFile.h): runs that grow the file are batched.
    // 12 sectors (~48 KB) a batch: half the RAM each open region could pin
    // for the cost of one SD write per ~12 saves instead of ~24.
    constexpr int_t kDsiAppendFlushSectors = 12;
    const int_t sectors = static_cast<int_t>(total / 4096u);
    if (appendsToEnd)
    {
        if (appendSectors > 0 && sectorNum != appendStartSector + appendSectors)
            flushAppendLocked(); // not contiguous (cannot happen; stay correct anyway)
        if (appendSectors == 0)
        {
            appendStartSector = sectorNum;
            // One block per batch (released again by flushAppendLocked()), not
            // a doubling 4 KB..128 KB growth that leaves holes in the heap.
            appendBuffer.reserve(static_cast<std::size_t>(kDsiAppendFlushSectors) * 4096u + total);
        }
        appendBuffer.insert(appendBuffer.end(), sectorScratch.begin(), sectorScratch.end());
        appendSectors += sectors;
        if (appendSectors >= kDsiAppendFlushSectors)
            flushAppendLocked();
        return;
    }
    if (appendSectors > 0)
    {
        if (sectorNum >= appendStartSector && sectorNum + sectors <= appendStartSector + appendSectors)
        {
            // A rewrite of a chunk saved moments ago: still only in memory.
            std::memcpy(appendBuffer.data() + static_cast<std::size_t>(sectorNum - appendStartSector) * 4096u,
                sectorScratch.data(), total);
            return;
        }
        flushAppendIfOverlapsLocked(sectorNum, sectors);
    }
    dataFile.clear();
    dataFile.seekp(static_cast<long_t>(JavaArithmetic::intMul(sectorNum, 4096)));
    dataFile.write(reinterpret_cast<const char *>(sectorScratch.data()), static_cast<std::streamsize>(total));
#else
    (void)appendsToEnd;
    dataFile.clear();
    dataFile.seekp(static_cast<long_t>(JavaArithmetic::intMul(sectorNum, 4096)));
    writeInt32BE(dataFile, length + 1);
    writeByte(dataFile, 2); // version 2 = zlib deflate
    dataFile.write((char*)data, length);
#endif
}

#if PLATFORM_DSI
std::vector<byte_t> &RegionFile::sharedIoScratch()
{
    static std::vector<byte_t> buffer;
    return buffer;
}

std::vector<byte_t> &RegionFile::sharedSectorScratch()
{
    static std::vector<byte_t> buffer;
    return buffer;
}

// See appendBuffer (RegionFile.h). Caller holds mtx (or is close()).
void RegionFile::flushAppendLocked()
{
    if (appendSectors == 0)
        return;
    const long_t startNs = System::nanoTime();
    dataFile.clear();
    dataFile.seekp(static_cast<long_t>(JavaArithmetic::intMul(appendStartSector, 4096)));
    dataFile.write(reinterpret_cast<const char *>(appendBuffer.data()), static_cast<std::streamsize>(appendBuffer.size()));
    const bool ok = static_cast<bool>(dataFile);
    const long_t us = (System::nanoTime() - startNs) / 1000;
    if (us >= 20000 || !ok)
        MC_LOG_INFO("dsi.perf", "region append flush: %d sectors from %d took %lldus%s\n", (int)appendSectors,
            (int)appendStartSector, (long long)us, ok ? "" : " (FAILED)");
    // Released, not cleared: up to 24 sectors (~128 KB of capacity) would
    // otherwise stay allocated for as long as the region is open, in every
    // open region -- the heap kept growing as the player crossed regions.
    std::vector<byte_t>().swap(appendBuffer);
    appendSectors = 0;
}

void RegionFile::flushAppendIfOverlapsLocked(int_t sector, int_t count)
{
    if (appendSectors == 0)
        return;
    if (sector < appendStartSector + appendSectors && sector + count > appendStartSector)
        flushAppendLocked();
}
#endif

void RegionFile::close()
{
#if PLATFORM_REGION_WHOLE_FILE_BUFFER
    // Write the whole in-memory region back through PlatformStorage.
    std::lock_guard<std::mutex> lock(mtx);
    if (flushed)
        return;
    if (!dirty)
    {
        flushed = true;
        MC_LOG_DEBUG("save", "region %s clean, skip write-back\n", filePath.c_str());
        return;
    }

    dataFile.flush();
    if (dataFile.size() == 0)
    {
        MC_LOG_ERROR("save", "region %s flush failed: empty backing buffer\n", filePath.c_str());
        return;
    }

    const bool ok = PlatformStorage::writeFile(filePath, dataFile.data(), dataFile.size());
    MC_LOG_DEBUG("save", "region %s flush %s, %u bytes\n",
           filePath.c_str(), ok ? "OK" : "FAIL", (unsigned)dataFile.size());
    if (!ok)
        return;

    dirty = false;
    flushed = true;
#else
    if (dataFile.is_open())
    {
#if PLATFORM_DSI
        if (!readOnly)
        {
            flushAppendLocked();
            flushHeaderLocked();
        }
        // See timestampsDirty (RegionFile.h): the deferred timestamp table.
        if (!readOnly && timestampsDirty)
        {
            byte_t table[4096];
            for (int_t i = 0; i < 1024; ++i)
            {
                table[i * 4 + 0] = static_cast<byte_t>((timestamps[i] >> 24) & 0xff);
                table[i * 4 + 1] = static_cast<byte_t>((timestamps[i] >> 16) & 0xff);
                table[i * 4 + 2] = static_cast<byte_t>((timestamps[i] >> 8) & 0xff);
                table[i * 4 + 3] = static_cast<byte_t>(timestamps[i] & 0xff);
            }
            dataFile.clear();
            dataFile.seekp(4096);
            dataFile.write(reinterpret_cast<const char *>(table), 4096);
            timestampsDirty = false;
        }
#endif
        if (!readOnly)
            dataFile.flush();
        dataFile.close();
    }
#endif
}
