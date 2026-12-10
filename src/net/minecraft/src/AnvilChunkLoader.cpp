#include "platform/WorkProfiler.h"
#include "platform/ExtendedProfiler.h"
#include "AnvilChunkLoader.h"

#include <algorithm>
#include <memory>
#include <streambuf>
#include <stdexcept>
#include <utility>

#include "platform/Log.h"
#include "platform/chunks/ChunkMemoryPolicy.h"
#include "Block.h"
#include "AnvilChunkLoaderPending.h"
#include "Chunk.h"
#include "CompressedStreamTools.h"
#include "Entity.h"
#include "EntityList.h"
#include "ExtendedBlockStorage.h"
#include "IMob.h"
#include "NBTTagCompound.h"
#include "NBTTagList.h"
#include "NextTickListEntry.h"
#include "RegionFile.h"
#include "RegionFileCache.h"
#include "TileEntity.h"
#include "ThreadedFileIOBase.h"
#include "World.h"
#include "WorldHeight.h"
#include "java/Arithmetic.h"
#include "WorldInfo.h"
#include "WorldProvider.h"
#ifdef PS2_PLATFORM
#include "ps2/storage/save/Ps2SaveFileSystem.h"
#endif
#if PLATFORM_DSI
#include <cstring>
#include "dsi/system/DsiArm7Compress.h"
#include "java/System.h"
#endif

#if defined(DSI_NTR_BUILD)
#include "platform/Storage.h"
#endif


// Plain DS (4 MB): zlib's default deflate state (32 KB window, memLevel 8) is
// ~270 KB; 4 KB window / memLevel 6 is ~50 KB and still a standard zlib stream.
#if defined(DSI_NTR_BUILD)
#define DSI_DEFLATE_WBITS 12
#define DSI_DEFLATE_MEMLEVEL 6
#else
#define DSI_DEFLATE_WBITS MAX_WBITS
#define DSI_DEFLATE_MEMLEVEL 8
#endif

namespace
{
#if defined(DSI_NTR_BUILD)
// Plain-DS saves, as the OptiCraft DS fork keeps them: one file per chunk
// under ntr_chunks/, the chunk's NBT uncompressed. No zlib state, no region
// header tables, no append buffers in the 4 MB; written to .tmp and renamed,
// so a power cut mid-write leaves the previous file (or the .tmp) whole.
// Region files of a world copied over from the DSi are still read.
std::string ntrChunkPath(const std::string &worldDir, int_t x, int_t z)
{
    return PlatformStorage::join(PlatformStorage::join(worldDir, "ntr_chunks"),
        "c." + std::to_string(x) + "." + std::to_string(z));
}

bool ntrRegionExists(const std::string &worldDir, int_t x, int_t z)
{
    return PlatformStorage::exists(worldDir + "/region/r." + std::to_string(JavaArithmetic::intShr(x, 5)) + "." +
        std::to_string(JavaArithmetic::intShr(z, 5)) + ".mca");
}

bool ntrReadChunk(const std::string &worldDir, int_t x, int_t z, std::vector<byte_t> &out)
{
    const std::string path = ntrChunkPath(worldDir, x, z);
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        file = std::fopen((path + ".tmp").c_str(), "rb");
    if (file == nullptr)
        return false;
    bool ok = std::fseek(file, 0, SEEK_END) == 0;
    const long size = ok ? std::ftell(file) : -1;
    ok = ok && size > 0 && std::fseek(file, 0, SEEK_SET) == 0;
    if (ok && size > 8)
    {
        // A compressed save starts with the zlib header of a 512-byte window (0x18) and
        // ends with the raw length (4 bytes, little endian); raw NBT starts with 0x0A.
        unsigned char first = 0;
        ok = std::fread(&first, 1, 1, file) == 1 && std::fseek(file, 0, SEEK_SET) == 0;
        if (ok && first == 0x18)
        {
            unsigned char tail[4] = {0, 0, 0, 0};
            ok = std::fseek(file, size - 4, SEEK_SET) == 0 && std::fread(tail, 1, 4, file) == 4 &&
                std::fseek(file, 0, SEEK_SET) == 0;
            const unsigned long rawLen = tail[0] | (static_cast<unsigned long>(tail[1]) << 8) |
                (static_cast<unsigned long>(tail[2]) << 16) | (static_cast<unsigned long>(tail[3]) << 24);
            if (ok && (rawLen == 0 || rawLen > 512ul * 1024ul))
                ok = false;
            if (ok)
            {
                // One block of the exact size (the same one a raw file needs), the
                // compressed bytes read 1 KB at a time.
                out.resize(rawLen);
                z_stream zs;
                std::memset(&zs, 0, sizeof(zs));
                ok = inflateInit2(&zs, 9) == Z_OK;
                if (ok)
                {
                    unsigned char in[1024];
                    long left = size - 4;
                    zs.next_out = reinterpret_cast<Bytef *>(out.data());
                    zs.avail_out = static_cast<uInt>(rawLen);
                    int rc = Z_OK;
                    while (rc == Z_OK)
                    {
                        const long n = left < static_cast<long>(sizeof(in)) ? left : static_cast<long>(sizeof(in));
                        if (n <= 0 || std::fread(in, 1, static_cast<std::size_t>(n), file) != static_cast<std::size_t>(n))
                        {
                            rc = Z_DATA_ERROR;
                            break;
                        }
                        left -= n;
                        zs.next_in = in;
                        zs.avail_in = static_cast<uInt>(n);
                        rc = inflate(&zs, Z_NO_FLUSH);
                    }
                    ok = rc == Z_STREAM_END && zs.total_out == rawLen;
                    inflateEnd(&zs);
                }
            }
            std::fclose(file);
            return ok;
        }
    }
    if (ok)
    {
        out.resize(static_cast<std::size_t>(size));
        ok = std::fread(out.data(), 1, out.size(), file) == out.size();
    }
    std::fclose(file);
    return ok;
}

void ntrCommitChunk(const std::string &worldDir, int_t x, int_t z)
{
    const std::string path = ntrChunkPath(worldDir, x, z);
    PlatformStorage::removeFile(path);
    if (!PlatformStorage::renameFile(path + ".tmp", path))
        MC_LOG_WARN("chunk", "ntr save: rename failed for %d,%d\n", (int)x, (int)z);
}

void ntrWriteChunk(const std::string &worldDir, int_t x, int_t z, const byte_t *data, std::size_t size)
{
    PlatformStorage::mkdirs(PlatformStorage::join(worldDir, "ntr_chunks"));
    if (PlatformStorage::writeFile(ntrChunkPath(worldDir, x, z) + ".tmp", data, size))
        ntrCommitChunk(worldDir, x, z);
    else
        MC_LOG_WARN("chunk", "ntr save: write failed for %d,%d\n", (int)x, (int)z);
}
#endif

#if defined(DSI_NTR_BUILD)
// A DS chunk save read straight into the NBT parser: the inflate output goes
// through a 2 KB window instead of the whole raw NBT (50-90 KB) in one block.
// On a fragmented 4 MB heap that one block was what failed: "operator
// new(57058) failed" with 193 KB free in pieces, and the chunk was then
// taken for unreadable and left as a hole (logs b5c15353, b46be6b9).
class NtrChunkReadBuffer : public std::streambuf
{
public:
    NtrChunkReadBuffer(std::FILE *file, long bytes, bool compressed)
        : file(file), left(bytes), compressed(compressed)
    {
        std::memset(&zs, 0, sizeof(zs));
        if (compressed)
            ready = inflateInit2(&zs, 9) == Z_OK;
        else
            ready = true;
    }
    ~NtrChunkReadBuffer() override
    {
        if (compressed && ready)
            inflateEnd(&zs);
    }
    bool ok() const { return ready && !failed; }
    unsigned long producedBytes() const { return produced; }
    bool finished() const { return compressed ? streamEnd : left <= 0; }

protected:
    int_type underflow() override
    {
        if (gptr() < egptr())
            return traits_type::to_int_type(*gptr());
        if (!ready || failed)
            return traits_type::eof();
        std::size_t got = 0;
        if (!compressed)
        {
            const long n = left < static_cast<long>(kOut) ? left : static_cast<long>(kOut);
            if (n <= 0)
                return traits_type::eof();
            got = std::fread(s_out, 1, static_cast<std::size_t>(n), file);
            if (got != static_cast<std::size_t>(n))
                failed = true;
            left -= static_cast<long>(got);
        }
        else
        {
            if (streamEnd)
                return traits_type::eof();
            zs.next_out = reinterpret_cast<Bytef *>(s_out);
            zs.avail_out = static_cast<uInt>(kOut);
            while (zs.avail_out == kOut && !streamEnd && !failed)
            {
                if (zs.avail_in == 0)
                {
                    const long n = left < static_cast<long>(kIn) ? left : static_cast<long>(kIn);
                    if (n <= 0 || std::fread(s_in, 1, static_cast<std::size_t>(n), file) != static_cast<std::size_t>(n))
                    {
                        failed = true;
                        break;
                    }
                    left -= n;
                    zs.next_in = reinterpret_cast<Bytef *>(s_in);
                    zs.avail_in = static_cast<uInt>(n);
                }
                const int rc = inflate(&zs, Z_NO_FLUSH);
                if (rc == Z_STREAM_END)
                    streamEnd = true;
                else if (rc != Z_OK)
                    failed = true;
            }
            got = kOut - zs.avail_out;
        }
        produced += static_cast<unsigned long>(got);
        if (got == 0)
            return traits_type::eof();
        setg(s_out, s_out, s_out + got);
        return traits_type::to_int_type(*gptr());
    }

private:
    static constexpr std::size_t kIn = 1024;
    static constexpr std::size_t kOut = 2048;
    // One chunk is read at a time (the game thread): shared, not on the
    // DTCM stack.
    static char s_in[kIn];
    static char s_out[kOut];
    std::FILE *file;
    long left;
    bool compressed;
    bool ready = false;
    bool failed = false;
    bool streamEnd = false;
    unsigned long produced = 0;
    z_stream zs;
};
char NtrChunkReadBuffer::s_in[NtrChunkReadBuffer::kIn];
char NtrChunkReadBuffer::s_out[NtrChunkReadBuffer::kOut];

// The same for a chunk of a region file (.mca): its compressed sector in
// memory, inflated 2 KB at a time into the parser. The old path inflated into
// a vector that doubled 64 -> 128 -> 256 KB ("operator new(262144) failed",
// logs b46be6b9 / 75bc2aa0, and the chunk was then left as a hole).
class NtrMemInflateBuffer : public std::streambuf
{
public:
    NtrMemInflateBuffer(const byte_t *src, std::size_t len, int windowBits)
    {
        std::memset(&zs, 0, sizeof(zs));
        zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(src));
        zs.avail_in = static_cast<uInt>(len);
        ready = inflateInit2(&zs, windowBits) == Z_OK;
    }
    ~NtrMemInflateBuffer() override
    {
        if (ready)
            inflateEnd(&zs);
    }
    bool ok() const { return ready && !failed; }

protected:
    int_type underflow() override
    {
        if (gptr() < egptr())
            return traits_type::to_int_type(*gptr());
        if (!ready || failed || streamEnd)
            return traits_type::eof();
        zs.next_out = reinterpret_cast<Bytef *>(s_out);
        zs.avail_out = static_cast<uInt>(kOut);
        const int rc = inflate(&zs, Z_NO_FLUSH);
        if (rc == Z_STREAM_END)
            streamEnd = true;
        else if (rc != Z_OK)
            failed = true;
        const std::size_t got = kOut - zs.avail_out;
        if (got == 0)
            return traits_type::eof();
        setg(s_out, s_out, s_out + got);
        return traits_type::to_int_type(*gptr());
    }

private:
    static constexpr std::size_t kOut = 2048;
    static char s_out[kOut];
    bool ready = false;
    bool failed = false;
    bool streamEnd = false;
    z_stream zs;
};
char NtrMemInflateBuffer::s_out[NtrMemInflateBuffer::kOut];

// 1: read into root; 0: no such file; -1: the file is there but unreadable.
static int ntrReadChunkCompound(const std::string &worldDir, int_t x, int_t z, std::unique_ptr<NBTTagCompound> &root)
{
    const std::string path = ntrChunkPath(worldDir, x, z);
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        file = std::fopen((path + ".tmp").c_str(), "rb");
    if (file == nullptr)
        return 0;
    struct Closer { std::FILE *f; ~Closer() { std::fclose(f); } } closer{file};
    if (std::fseek(file, 0, SEEK_END) != 0)
        return -1;
    const long size = std::ftell(file);
    if (size <= 8 || std::fseek(file, 0, SEEK_SET) != 0)
        return -1;
    unsigned char first = 0;
    if (std::fread(&first, 1, 1, file) != 1 || std::fseek(file, 0, SEEK_SET) != 0)
        return -1;
    const bool compressed = first == 0x18;
    unsigned long rawLen = 0;
    long body = size;
    if (compressed)
    {
        unsigned char tail[4] = {0, 0, 0, 0};
        if (std::fseek(file, size - 4, SEEK_SET) != 0 || std::fread(tail, 1, 4, file) != 4 ||
            std::fseek(file, 0, SEEK_SET) != 0)
            return -1;
        rawLen = tail[0] | (static_cast<unsigned long>(tail[1]) << 8) |
            (static_cast<unsigned long>(tail[2]) << 16) | (static_cast<unsigned long>(tail[3]) << 24);
        if (rawLen == 0 || rawLen > 512ul * 1024ul)
            return -1;
        body = size - 4;
    }
    NtrChunkReadBuffer buffer(file, body, compressed);
    if (!buffer.ok())
        return -1;
    std::istream in(&buffer);
    root.reset(CompressedStreamTools::readCompound(in));
    if (root == nullptr || !buffer.ok() || (compressed && buffer.producedBytes() > rawLen))
    {
        root.reset();
        return -1;
    }
    return 1;
}
#endif

static bool isStorageDisabledPath(const std::string &path)
{
#ifdef PS2_PLATFORM
    return Ps2SaveFileSystem::isDisabledPath(path);
#else
    (void)path;
    return false;
#endif
}

class VectorInputBuffer : public std::streambuf
{
public:
    explicit VectorInputBuffer(std::vector<byte_t> &bytes)
    {
        char *begin = reinterpret_cast<char *>(bytes.data());
        setg(begin, begin, begin + bytes.size());
    }
};

class VectorInputStream : public std::istream
{
public:
    explicit VectorInputStream(std::vector<byte_t> &bytes)
        : std::istream(nullptr), buffer(bytes)
    {
        rdbuf(&buffer);
    }
private:
    VectorInputBuffer buffer;
};

class VectorOutputBuffer : public std::streambuf
{
public:
    explicit VectorOutputBuffer(std::vector<byte_t> &bytes) : bytes(bytes)
    {
        bytes.clear();
    }

protected:
    int_type overflow(int_type ch) override
    {
        if (traits_type::eq_int_type(ch, traits_type::eof()))
            return traits_type::not_eof(ch);
        bytes.push_back((byte_t)ch);
        return ch;
    }

    std::streamsize xsputn(const char *src, std::streamsize count) override
    {
        if (count > 0)
        {
            bytes.insert(bytes.end(), reinterpret_cast<const byte_t *>(src),
                         reinterpret_cast<const byte_t *>(src) + count);
        }
        return count;
    }

private:
    std::vector<byte_t> &bytes;
};

class VectorOutputStream : public std::ostream
{
public:
    explicit VectorOutputStream(std::vector<byte_t> &bytes)
        : std::ostream(nullptr), buffer(bytes)
    {
        rdbuf(&buffer);
    }
private:
    VectorOutputBuffer buffer;
};
}

#if PLATFORM_DSI
namespace
{
// Direct chunk NBT writer for the sliced save. writeChunkToLevel() builds a
// whole NBTTagCompound tree first: a hash-mapped compound per section, a copy
// of every 4 KB / 2 KB array into its tag, a malloc per tag and per key, and a
// UTF-16 hash of every key -- most of the ~22 ms one chunk save cost on
// hardware before its deflate even starts. This writes the same tags with the
// same values straight into the output buffer (tag order inside a compound
// differs, which NBT readers do not care about). Entities, tile entities and
// their own NBT still go through the normal tree, one small compound each.
struct DirectNbt
{
    std::vector<byte_t> &out;

    void u8(unsigned v) { out.push_back((byte_t)v); }
    void u16(unsigned v)
    {
        const byte_t b[2] = {(byte_t)(v >> 8), (byte_t)v};
        out.insert(out.end(), b, b + 2);
    }
    void u32(std::uint32_t v)
    {
        const byte_t b[4] = {(byte_t)(v >> 24), (byte_t)(v >> 16), (byte_t)(v >> 8), (byte_t)v};
        out.insert(out.end(), b, b + 4);
    }
    // Named tag header. Names here are ASCII literals: their modified UTF-8
    // is the bytes themselves.
    void head(unsigned type, const char *name)
    {
        const std::size_t n = std::strlen(name);
        u8(type);
        u16((unsigned)n);
        out.insert(out.end(), reinterpret_cast<const byte_t *>(name), reinterpret_cast<const byte_t *>(name) + n);
    }
    void tagInt(const char *name, int_t v) { head(3, name); u32((std::uint32_t)v); }
    void tagByte(const char *name, int v) { head(1, name); u8((unsigned)v & 0xffu); }
    void tagLong(const char *name, long_t v)
    {
        head(4, name);
        const std::uint64_t u = (std::uint64_t)v;
        u32((std::uint32_t)(u >> 32));
        u32((std::uint32_t)u);
    }
    void tagBytes(const char *name, const std::vector<byte_t> &v)
    {
        head(7, name);
        u32((std::uint32_t)v.size());
        out.insert(out.end(), v.begin(), v.end());
    }
    void end() { u8(0); }
};

// part < 0: the whole chunk. Otherwise (plain DS: the save streams the NBT to its file a piece
// at a time instead of holding ~100 KB of it): 0 = everything up to the Sections list head,
// 1..SECTION_COUNT = that section (nothing if it has none), SECTION_COUNT + 1 = the tail.
// Each call replaces the contents of `out`.
void writeChunkNbtDirect(Chunk *chunk, World *world, std::vector<byte_t> &out, int part = -1)
{
    // Constructed first: VectorOutputBuffer clears the vector it is given.
    // It has no put area of its own (every write lands in `out` at once), so
    // its writes and DirectNbt's interleave in order.
    VectorOutputStream stream(out);
    DirectNbt w{out};
    const bool wantHeader = part < 0 || part == 0;
    const bool wantTail = part < 0 || part == Chunk::SECTION_COUNT + 1;
    ExtendedBlockStorage **storage = chunk->getBlockStorageArray();
    if (wantHeader)
    {
    w.head(10, "");      // root compound, unnamed
    w.head(10, "Level");
    w.tagInt("xPos", chunk->xPosition);
    w.tagInt("zPos", chunk->zPosition);
    w.tagLong("LastUpdate", world->getWorldTime());
    w.head(11, "HeightMap");
    w.u32(256);
    {
        byte_t buf[256 * 4];
        for (int i = 0; i < 256; ++i)
        {
            const std::uint32_t v = (std::uint32_t)chunk->heightMap[i];
            buf[i * 4] = (byte_t)(v >> 24);
            buf[i * 4 + 1] = (byte_t)(v >> 16);
            buf[i * 4 + 2] = (byte_t)(v >> 8);
            buf[i * 4 + 3] = (byte_t)v;
        }
        out.insert(out.end(), buf, buf + sizeof(buf));
    }
    w.tagByte("TerrainPopulated", chunk->isTerrainPopulated ? 1 : 0);
    if (chunk->hasEdits())
        w.tagBytes("LanEdits", chunk->editBytes());

    int sectionCount = 0;
    for (int_t i = 0; i < Chunk::SECTION_COUNT; ++i)
        if (storage[i] != nullptr && storage[i]->func_48700_f() != 0)
            ++sectionCount;
    w.head(9, "Sections");
    w.u8(sectionCount > 0 ? 10 : 1);
    w.u32((std::uint32_t)sectionCount);
    }
    for (int_t i = 0; i < Chunk::SECTION_COUNT; ++i)
    {
        if (part >= 0 && part != (int)i + 1)
            continue;
        ExtendedBlockStorage *section = storage[i];
        if (section == nullptr || section->func_48700_f() == 0)
            continue;
        w.tagByte("Y", (byte_t)(section->getYLocation() >> 4));
        w.tagBytes("Blocks", static_cast<const ExtendedBlockStorage *>(section)->func_48692_g());
        if (const NibbleArray *add = static_cast<const ExtendedBlockStorage *>(section)->getBlockMSBArray())
            w.tagBytes("Add", add->data);
        // Written whole, without giving uniform arrays their bytes back.
        static std::vector<byte_t> s_nibbleScratch;
        w.tagBytes("Data", section->metadataNibbles().bytes(s_nibbleScratch));
        w.tagBytes("SkyLight", section->skylightNibbles().bytes(s_nibbleScratch));
        w.tagBytes("BlockLight", section->blocklightNibbles().bytes(s_nibbleScratch));
        w.end();
    }
    if (wantTail)
    {
    w.tagBytes("Biomes", chunk->getBiomeArray());

    // Entities: the same checks as writeChunkToLevel(), each one's own NBT
    // from the normal tree.
    {
        chunk->hasEntities = false;
        std::vector<std::unique_ptr<NBTTagCompound>> tags;
        for (int_t sectionIndex = 0; sectionIndex < Chunk::SECTION_COUNT; ++sectionIndex)
        {
            for (Entity *entity : chunk->entities[sectionIndex])
            {
                if (entity == nullptr)
                    continue;
                if (!world->isLoadedEntityPointer(entity))
                {
                    MC_LOG_ERROR("chunk",
                        "Skipping stale entity pointer while saving chunk %d,%d section=%d ptr=%p\n",
                        chunk->xPosition, chunk->zPosition, sectionIndex, (void *)entity);
                    continue;
                }
                if (!entity->addedToChunk || entity->chunkCoordX != chunk->xPosition ||
                    entity->chunkCoordZ != chunk->zPosition || entity->chunkCoordY != sectionIndex)
                {
                    MC_LOG_WARN("chunk",
                        "Skipping misindexed entity id=%d saveChunk=%d,%d/%d entityChunk=%d,%d/%d added=%d\n",
                        entity->entityId, chunk->xPosition, chunk->zPosition, sectionIndex,
                        entity->chunkCoordX, entity->chunkCoordZ, entity->chunkCoordY,
                        entity->addedToChunk ? 1 : 0);
                    continue;
                }
                chunk->hasEntities = true;
                std::unique_ptr<NBTTagCompound> tag(new NBTTagCompound());
                if (entity->addEntityID(tag.get()))
                    tags.push_back(std::move(tag));
            }
        }
        w.head(9, "Entities");
        w.u8(tags.empty() ? 1 : 10);
        w.u32((std::uint32_t)tags.size());
        for (const auto &tag : tags)
            tag->writeTagContents(stream);
    }
    {
        std::vector<std::unique_ptr<NBTTagCompound>> tags;
        for (const ChunkPosition &position : chunk->chunkTileEntityOrder.valuesInIterationOrder())
        {
            auto it = chunk->chunkTileEntityMap.find(position);
            if (it == chunk->chunkTileEntityMap.end() || it->second == nullptr)
                continue;
            TileEntity *tileEntity = it->second;
            if (!world->isLoadedTileEntityPointer(tileEntity))
            {
                MC_LOG_ERROR("chunk",
                    "Skipping stale tile entity pointer while saving chunk %d,%d ptr=%p\n",
                    chunk->xPosition, chunk->zPosition, (void *)tileEntity);
                continue;
            }
            if (JavaArithmetic::intShr(tileEntity->xCoord, 4) != chunk->xPosition ||
                JavaArithmetic::intShr(tileEntity->zCoord, 4) != chunk->zPosition ||
                tileEntity->yCoord < 0 || tileEntity->yCoord >= WorldHeight::HEIGHT)
            {
                MC_LOG_WARN("chunk",
                    "Skipping misindexed tile entity saveChunk=%d,%d tile=%d,%d,%d ptr=%p\n",
                    chunk->xPosition, chunk->zPosition, tileEntity->xCoord, tileEntity->yCoord,
                    tileEntity->zCoord, (void *)tileEntity);
                continue;
            }
            std::unique_ptr<NBTTagCompound> tag(new NBTTagCompound());
            tileEntity->writeToNBT(tag.get());
            tags.push_back(std::move(tag));
        }
        w.head(9, "TileEntities");
        w.u8(tags.empty() ? 1 : 10);
        w.u32((std::uint32_t)tags.size());
        for (const auto &tag : tags)
            tag->writeTagContents(stream);
    }
    {
        const std::vector<NextTickListEntry *> pending = world->getPendingBlockUpdates(chunk, false);
        int count = 0;
        for (NextTickListEntry *entry : pending)
            if (entry != nullptr)
                ++count;
        if (!pending.empty())
        {
            // Same as the tree: an all-null list is still written, empty.
            const long_t now = world->getWorldTime();
            w.head(9, "TileTicks");
            w.u8(count > 0 ? 10 : 1);
            w.u32((std::uint32_t)count);
            for (NextTickListEntry *entry : pending)
            {
                if (entry == nullptr)
                    continue;
                w.tagInt("i", entry->blockID);
                w.tagInt("x", entry->xCoord);
                w.tagInt("y", entry->yCoord);
                w.tagInt("z", entry->zCoord);
                w.tagInt("t", JavaArithmetic::longToInt(JavaArithmetic::longSub(entry->scheduledTime, now)));
                w.end();
            }
        }
    }
    w.end(); // Level
    w.end(); // root
    }
    if (!stream.good())
        throw std::runtime_error("Failed to serialize Anvil chunk");
}
}
#endif

AnvilChunkLoader::AnvilChunkLoader(const std::string &worldDir, bool readOnlyValue)
    : worldDir(worldDir), storageDisabled(isStorageDisabledPath(worldDir)), readOnly(readOnlyValue)
{
}

AnvilChunkLoader::~AnvilChunkLoader()
{
#if PLATFORM_DSI
    // Defensive only, as in McRegionChunkLoader's destructor: every normal
    // path (completion, cancelSlicedSave(), finishSlicedSaveNow()) already
    // ends the stream.
    endSlicedDeflateStream();
#endif
    ThreadedFileIOBase::threadedIOInstance.waitForFinish();
    std::lock_guard<std::mutex> guard(pendingMutex);
    for (AnvilChunkLoaderPending *pending : pendingSaves)
        delete pending;
    pendingSaves.clear();
    pendingCoordinates.clear();
}

Chunk *AnvilChunkLoader::loadChunk(World *world, int_t x, int_t z, ChunkLoadStatus *status)
{
    if (status != nullptr)
        *status = ChunkLoadStatus::Missing;

    try
    {
        const ChunkCoordIntPair position(x, z);
        std::vector<byte_t> pendingBytes;
        if (copyPendingChunkData(position, pendingBytes))
        {
            VectorInputStream pendingStream(pendingBytes);
            std::unique_ptr<NBTTagCompound> pending;
            {
                PlatformLoadWorkScope nbtWork(PlatformLoadWork::Nbt);
                pending.reset(CompressedStreamTools::readCompound(pendingStream));
            }
            return loadChunkFromCompound(world, x, z, pending.get(), status);
        }

        if (storageDisabled)
            return nullptr;

#if defined(DSI_NTR_BUILD)
        {
            std::unique_ptr<NBTTagCompound> root;
            const int read = ntrReadChunkCompound(worldDir, x, z, root);
            if (read > 0)
                return loadChunkFromCompound(world, x, z, root.get(), status);
            if (read < 0)
            {
                MC_LOG_ERROR("chunk", "Invalid DS chunk save %d,%d\n", (int)x, (int)z);
                if (status != nullptr)
                    *status = ChunkLoadStatus::ReadError;
                return nullptr;
            }
        }
        if (!ntrRegionExists(worldDir, x, z))
            return nullptr;
#endif
        std::shared_ptr<RegionFile> region = RegionFileCache::acquireRegionFile(
            worldDir, x, z, RegionFileCache::Format::Anvil, readOnly);
        RegionFile::ReadStatus readStatus = RegionFile::ReadStatus::Missing;
#if defined(DSI_NTR_BUILD)
        {
            // Plain DS: only the compressed sector is held; the parser reads
            // it through a 2 KB inflate window.
            byte_t version = 0;
            if (!region->readCompressedChunkSector(x & 31, z & 31, readScratch, version, &readStatus))
            {
                if (status != nullptr && readStatus != RegionFile::ReadStatus::Missing)
                    *status = ChunkLoadStatus::ReadError;
                return nullptr;
            }
            std::unique_ptr<NBTTagCompound> root;
            {
                NtrMemInflateBuffer inflater(readScratch.data(), readScratch.size(),
                    version == 1 ? 16 + MAX_WBITS : MAX_WBITS);
                std::istream in(&inflater);
                PlatformLoadWorkScope nbtWork(PlatformLoadWork::Nbt);
                root.reset(CompressedStreamTools::readCompound(in));
                if (!inflater.ok())
                    root.reset();
            }
            std::vector<byte_t>().swap(readScratch);
            if (root == nullptr)
            {
                if (status != nullptr)
                    *status = ChunkLoadStatus::ReadError;
                return nullptr;
            }
            return loadChunkFromCompound(world, x, z, root.get(), status);
        }
#endif
        if (!region->getChunkData(x & 31, z & 31, readScratch, &readStatus))
        {
            if (status != nullptr && readStatus != RegionFile::ReadStatus::Missing)
                *status = ChunkLoadStatus::ReadError;
            return nullptr;
        }

        VectorInputStream stream(readScratch);
        std::unique_ptr<NBTTagCompound> root;
        {
            PlatformLoadWorkScope nbtWork(PlatformLoadWork::Nbt);
            root.reset(CompressedStreamTools::readCompound(stream));
        }
#if PLATFORM_DSI
        // A chunk's NBT is ~85 KB; one odd chunk grew this to 256 KB and the
        // capacity stayed for the session (heap profile, log 7ea88ee8).
        if (readScratch.capacity() > 128u * 1024u)
            std::vector<byte_t>().swap(readScratch);
#endif
        return loadChunkFromCompound(world, x, z, root.get(), status);
    }
    catch (const std::bad_alloc &)
    {
        // Out of memory is not a bad save: the chunk is asked for again
        // later instead of being left as a hole for the session.
        MC_LOG_WARN("chunk", "Anvil chunk %d,%d: out of memory, retried later\n", x, z);
        if (status != nullptr)
            *status = ChunkLoadStatus::OutOfMemory;
        return nullptr;
    }
    catch (const std::exception &e)
    {
        MC_LOG_ERROR("chunk", "Invalid Anvil chunk %d,%d: %s\n", x, z, e.what());
        if (status != nullptr)
            *status = ChunkLoadStatus::ReadError;
        return nullptr;
    }
    catch (...)
    {
        MC_LOG_ERROR("chunk", "Invalid Anvil chunk %d,%d\n", x, z);
        if (status != nullptr)
            *status = ChunkLoadStatus::ReadError;
        return nullptr;
    }
}

bool AnvilChunkLoader::isChunkSaved(int_t x, int_t z)
{
    {
        std::lock_guard<std::mutex> guard(pendingMutex);
        if (pendingCoordinates.find(ChunkCoordIntPair(x, z)) != pendingCoordinates.end())
            return true;
    }
    if (storageDisabled)
        return false;

#if defined(DSI_NTR_BUILD)
    {
        const std::string path = ntrChunkPath(worldDir, x, z);
        if (PlatformStorage::exists(path) || PlatformStorage::exists(path + ".tmp"))
            return true;
        if (!ntrRegionExists(worldDir, x, z))
            return false;
    }
#endif
    // Same acquisition as loadChunk(), so this reads the header of the
    // RegionFile the writer updates rather than a second, stale instance.
    std::shared_ptr<RegionFile> region = RegionFileCache::acquireRegionFile(
        worldDir, x, z, RegionFileCache::Format::Anvil, readOnly);
    return region != nullptr && region->hasChunk(x & 31, z & 31);
}

Chunk *AnvilChunkLoader::loadChunkFromCompound(World *world, int_t expectedX, int_t expectedZ,
                                                NBTTagCompound *root, ChunkLoadStatus *status)
{
    PlatformLoadWorkScope decodeWork(PlatformLoadWork::ChunkDecode);
    if (root == nullptr || !root->hasKey("Level"))
        return nullptr;

    NBTTagCompound *level = root->getCompoundTag("Level");
    if (level == nullptr || !level->hasKey("Sections"))
        return nullptr;

    if (readOnly)
    {
        const int_t storedX = level->getInteger("xPos");
        const int_t storedZ = level->getInteger("zPos");
        if (storedX != expectedX || storedZ != expectedZ)
        {
            MC_LOG_WARN("chunk", "Anvil chunk %d,%d belongs to %d,%d; relocating chunk coordinates\n",
                        expectedX, expectedZ, storedX, storedZ);
            level->setInteger("xPos", expectedX);
            level->setInteger("zPos", expectedZ);
        }
    }

    Chunk *chunk = readChunkFromLevel(world, level);
    if (chunk == nullptr)
        return nullptr;

    if (!readOnly && !chunk->isAtLocation(expectedX, expectedZ))
    {
        MC_LOG_WARN("chunk", "Anvil chunk %d,%d belongs to %d,%d; relocating chunk coordinates\n",
                    expectedX, expectedZ, chunk->xPosition, chunk->zPosition);
        level->setInteger("xPos", expectedX);
        level->setInteger("zPos", expectedZ);
        delete chunk;
        chunk = readChunkFromLevel(world, level);
        if (chunk == nullptr)
        {
            if (status != nullptr)
                *status = ChunkLoadStatus::ReadError;
            return nullptr;
        }
    }

    chunk->removeUnknownBlocks();
    if (status != nullptr)
        *status = ChunkLoadStatus::Loaded;
    return chunk;
}

void AnvilChunkLoader::saveChunk(World *world, Chunk *chunk)
{
    if (world == nullptr || chunk == nullptr || storageDisabled || readOnly)
        return;

    world->checkSessionLock();

#if defined(DSI_NTR_BUILD)
    // Plain DS: written straight to its file piece by piece (header, one
    // section at a time, tail), deflated through a 2 KB buffer -- the same
    // file continueSlicedSave() writes. The whole NBT in one vector grew to
    // 85-98 KB blocks (plus the old one while it doubled) that a fragmented
    // 4 MB heap did not have: "Failed to queue Anvil chunk ... bad_alloc" for
    // every chunk saved at the pause menu, and those chunks were lost (log
    // a92621f9, DS host of a LAN game).
    if (ntrSaveChunkStreamed(world, chunk))
        return;
#endif

    try
    {
        std::unique_ptr<NBTTagCompound> root(new NBTTagCompound());
        NBTTagCompound *level = new NBTTagCompound();
        root->setTag("Level", level);
        writeChunkToLevel(chunk, world, level);

        std::vector<byte_t> serialized;
#ifdef PS2_PLATFORM
        serialized.reserve(64 * 1024);
#endif
        VectorOutputStream stream(serialized);
        CompressedStreamTools::writeCompound(root.get(), stream);
        if (!stream.good())
            throw std::runtime_error("Failed to serialize Anvil chunk");

        // Drop the NBT object graph before the save waits in the worker queue.
        // A queued chunk now owns one contiguous byte vector instead of dozens
        // of separately allocated tag/list/array objects, which matters on the
        // PS2's fragmentation-sensitive heap while terrain is streaming.
        root.reset();
        queueChunkToSave(ChunkCoordIntPair(chunk->xPosition, chunk->zPosition), std::move(serialized));
    }
    catch (const std::exception &e)
    {
        MC_LOG_ERROR("chunk", "Failed to queue Anvil chunk %d,%d: %s\n",
                     chunk->xPosition, chunk->zPosition, e.what());
    }
    catch (...)
    {
        MC_LOG_ERROR("chunk", "Failed to queue Anvil chunk %d,%d: unknown exception\n",
                     chunk->xPosition, chunk->zPosition);
    }
}

#if PLATFORM_DSI
// Sliced save -- see DsiSlicedChunkSaver.h for why this exists and
// McRegionChunkLoader.cpp's beginSlicedSave()/continueSlicedSave(), which this
// mirrors step for step; the differences are Anvil's own NBT layout
// (writeChunkToLevel(), the same one saveChunk() writes) and the .mca region
// it lands in.
#if defined(DSI_NTR_BUILD)
bool AnvilChunkLoader::ntrSaveChunkStreamed(World *world, Chunk *chunk)
{
    // A sliced save of this same chunk is under way: let it finish (it reads
    // the live chunk, so it writes the current blocks) instead of racing it
    // for the same .tmp file.
    if (slicedSave.active && slicedSave.chunk == chunk)
    {
        finishSlicedSaveNow();
        return true;
    }
    const int_t cx = chunk->xPosition, cz = chunk->zPosition;
    const std::string tmp = ntrChunkPath(worldDir, cx, cz) + ".tmp";
    PlatformStorage::mkdirs(PlatformStorage::join(worldDir, "ntr_chunks"));
    std::FILE *file = std::fopen(tmp.c_str(), "wb");
    if (file == nullptr)
        return false;
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, 1, Z_DEFLATED, 9, 1, Z_RLE) != Z_OK)
    {
        std::fclose(file);
        PlatformStorage::removeFile(tmp);
        return false;
    }
    bool failed = false;
    std::size_t rawTotal = 0;
    try
    {
        std::vector<byte_t> piece;
        piece.reserve(12 * 1024);
        byte_t out[2048];
        const int kParts = Chunk::SECTION_COUNT + 2;
        for (int part = 0; part <= kParts && !failed; ++part)
        {
            const bool finishing = part == kParts;
            if (!finishing)
            {
                writeChunkNbtDirect(chunk, world, piece, part);
                if (piece.empty())
                    continue;
                rawTotal += piece.size();
                zs.next_in = reinterpret_cast<Bytef *>(piece.data());
                zs.avail_in = static_cast<uInt>(piece.size());
            }
            else
            {
                zs.next_in = nullptr;
                zs.avail_in = 0;
            }
            for (;;)
            {
                zs.next_out = reinterpret_cast<Bytef *>(out);
                zs.avail_out = sizeof(out);
                const int rc = deflate(&zs, finishing ? Z_FINISH : Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
                {
                    failed = true;
                    break;
                }
                const std::size_t produced = sizeof(out) - zs.avail_out;
                if (produced > 0 && std::fwrite(out, 1, produced, file) != produced)
                {
                    failed = true;
                    break;
                }
                if (rc == Z_STREAM_END)
                    break;
                if (!finishing && zs.avail_in == 0 && zs.avail_out != 0)
                    break;
            }
        }
    }
    catch (...)
    {
        failed = true;
    }
    deflateEnd(&zs);
    if (!failed)
    {
        const unsigned char trailer[4] = {static_cast<unsigned char>(rawTotal & 0xff),
            static_cast<unsigned char>((rawTotal >> 8) & 0xff), static_cast<unsigned char>((rawTotal >> 16) & 0xff),
            static_cast<unsigned char>((rawTotal >> 24) & 0xff)};
        if (std::fwrite(trailer, 1, 4, file) != 4)
            failed = true;
    }
    const bool closedOk = std::fclose(file) == 0;
    if (failed || !closedOk)
    {
        PlatformStorage::removeFile(tmp);
        MC_LOG_WARN("chunk", "ntr save: streamed write failed for %d,%d\n", (int)cx, (int)cz);
        return false;
    }
    // An older copy still waiting in the write queue must not land on top.
    {
        std::lock_guard<std::mutex> guard(pendingMutex);
        const ChunkCoordIntPair position(cx, cz);
        if (pendingCoordinates.erase(position) != 0)
        {
            for (auto it = pendingSaves.begin(); it != pendingSaves.end(); ++it)
            {
                if (*it != nullptr && (*it)->chunkPosition == position)
                {
                    delete *it;
                    pendingSaves.erase(it);
                    break;
                }
            }
        }
    }
    ntrCommitChunk(worldDir, cx, cz);
    return true;
}
#endif

void AnvilChunkLoader::endSlicedDeflateStream()
{
    if (slicedSave.streamInitialized)
    {
        deflateEnd(&slicedSave.zs);
        slicedSave.streamInitialized = false;
    }
}

bool AnvilChunkLoader::startSlicedArm9Deflate()
{
    std::memset(&slicedSave.zs, 0, sizeof(slicedSave.zs));
    // Same level RegionFile::write()'s compress2() uses on this platform
    // (PLATFORM_FAST_REGION_COMPRESSION), and MAX_WBITS for the zlib wrapper
    // RegionFile::writeSector() tags as version 2 -- byte-compatible with
    // what saveChunk() would have written.
#if PLATFORM_FAST_REGION_COMPRESSION
    const int compressionLevel = Z_BEST_SPEED;
#else
    const int compressionLevel = Z_DEFAULT_COMPRESSION;
#endif
    if (deflateInit2(&slicedSave.zs, compressionLevel, Z_DEFLATED, DSI_DEFLATE_WBITS,
                          DSI_DEFLATE_MEMLEVEL, Z_DEFAULT_STRATEGY) != Z_OK)
        return false;
    slicedSave.streamInitialized = true;
    slicedSave.zs.next_in = reinterpret_cast<Bytef *>(slicedSave.rawNbt.data());
    slicedSave.zs.avail_in = static_cast<uInt>(slicedSave.rawNbt.size());
    slicedSave.compressedOut.reserve(slicedSave.rawNbt.size() / 2 + 64);
    return true;
}

bool AnvilChunkLoader::beginSlicedSave(World *world, Chunk *chunk)
{
    if (slicedSave.active || world == nullptr || chunk == nullptr || storageDisabled || readOnly)
        return false;

    try
    {
        world->checkSessionLock();

        const long_t serializeStartNs = System::nanoTime();
        // A chunk is ~50 KB of NBT: one allocation up front instead of the
        // vector doubling (and copying everything so far) as it grows. (The
        // writer's stream clears it.)
        // A 1.2.5 chunk's NBT is ~85 KB: one block of the right size instead
        // of 64 KB doubled to 128 KB.
#if defined(DSI_NTR_BUILD)
        // Plain DS: the NBT is written to its file piece by piece (header, then one
        // section at a time, then the tail) from continueSlicedSave(), so a save holds
        // ~12 KB instead of ~100 KB in one block -- on a 4 MB machine the big block was
        // often not there (log 54c99fef: 13 chunks in a row "Failed to queue ... bad_alloc"
        // and never saved). The bytes written are the same NBT.
        slicedSave.rawNbt.reserve(12 * 1024);
        writeChunkNbtDirect(chunk, world, slicedSave.rawNbt, 0);
        if (slicedSave.rawNbt.empty())
            return false;
#else
        slicedSave.rawNbt.reserve(96 * 1024);
        writeChunkNbtDirect(chunk, world, slicedSave.rawNbt);
        if (slicedSave.rawNbt.empty())
            return false;
#endif
        // Only this part still runs in one piece (it builds the whole NBT
        // tree). Logged when it would be a visible hitch on its own, so the
        // next real-hardware log says whether it needs slicing as well.
        const long_t serializeUs = (System::nanoTime() - serializeStartNs) / 1000;
        if (serializeUs >= 20000)
            MC_LOG_INFO("dsi.perf", "anvil save serialize at %d,%d took %lldus (%u bytes)\n",
                (int)chunk->xPosition, (int)chunk->zPosition, (long long)serializeUs,
                (unsigned)slicedSave.rawNbt.size());

        slicedSave.compressedOut.clear();
        slicedSave.finished = false;
        slicedSave.chunk = chunk;
        slicedSave.world = world;
        slicedSave.active = true;

#if defined(DSI_NTR_BUILD)
        PlatformStorage::mkdirs(PlatformStorage::join(worldDir, "ntr_chunks"));
        slicedSave.ntrWritten = 0;
        slicedSave.ntrPart = 0;
        slicedSave.ntrFile = std::fopen(
            (ntrChunkPath(worldDir, chunk->xPosition, chunk->zPosition) + ".tmp").c_str(), "wb");
        if (slicedSave.ntrFile == nullptr)
        {
            slicedSave.active = false;
            slicedSave.chunk = nullptr;
            slicedSave.world = nullptr;
            return false;
        }
        // Compressed on the way out: the SD costs ~40 ms a call plus ~15 ms a KB, and a raw
        // chunk is ~70 KB (log 22813cf0: 34 calls of ~70 ms each, ten FPS for seconds on every
        // saved chunk). A 512-byte window with run-length matching is a few KB of state and
        // shrinks the long runs of equal bytes (air, light, zeros) a lot. If the state cannot
        // be had the save falls back to the raw file.
        slicedSave.ntrOutLen = 0;
        slicedSave.ntrRaw = 0;
        slicedSave.ntrFinishing = false;
        slicedSave.compressedOut.clear();
        std::memset(&slicedSave.zs, 0, sizeof(slicedSave.zs));
        slicedSave.streamInitialized =
            deflateInit2(&slicedSave.zs, 1, Z_DEFLATED, 9, 1, Z_RLE) == Z_OK;
        return true;
#endif

        // The ARM7 compressor first, so the deflate leaves the ARM9 entirely;
        // it declines (false) while busy or if its link never came up, and the
        // sliced ARM9 deflate below takes the chunk instead.
        slicedSave.viaArm7 = dsiArm7BeginCompress(slicedSave.rawNbt.data(), slicedSave.rawNbt.size());
        if (slicedSave.viaArm7)
            return true;
        if (!startSlicedArm9Deflate())
        {
            slicedSave.active = false;
            slicedSave.chunk = nullptr;
            slicedSave.world = nullptr;
            return false;
        }
        return true;
    }
    catch (...)
    {
        endSlicedDeflateStream();
        slicedSave.active = false;
        slicedSave.finished = false;
        slicedSave.viaArm7 = false;
        slicedSave.chunk = nullptr;
        slicedSave.world = nullptr;
        return false;
    }
}

bool AnvilChunkLoader::pumpSlicedDeflate(long_t budgetUs)
{
    const long_t startNs = System::nanoTime();
    constexpr std::size_t kOutputChunk = 4096;
    for (;;)
    {
        const std::size_t writePos = slicedSave.compressedOut.size();
        slicedSave.compressedOut.resize(writePos + kOutputChunk);
        slicedSave.zs.next_out = reinterpret_cast<Bytef *>(slicedSave.compressedOut.data() + writePos);
        slicedSave.zs.avail_out = static_cast<uInt>(kOutputChunk);

        const int flushMode = (slicedSave.zs.avail_in == 0) ? Z_FINISH : Z_NO_FLUSH;
        const int ret = deflate(&slicedSave.zs, flushMode);

        const std::size_t produced = kOutputChunk - slicedSave.zs.avail_out;
        slicedSave.compressedOut.resize(writePos + produced);

        if (ret == Z_STREAM_END)
            return true;
        if (ret != Z_OK && ret != Z_BUF_ERROR)
        {
            MC_LOG_ERROR("chunk", "AnvilChunkLoader sliced save: deflate error %d\n", ret);
            slicedSave.compressedOut.clear();
            return true;
        }

        if (budgetUs > 0 && (System::nanoTime() - startNs) / 1000 >= budgetUs)
            return false;
    }
}

bool AnvilChunkLoader::continueSlicedSave(long_t budgetUs)
{
    if (!slicedSave.active)
        return false;
    if (slicedSave.finished)
        return true;

    try
    {
#if defined(DSI_NTR_BUILD)
        if (slicedSave.ntrFile != nullptr)
        {
            // One piece of the NBT a step: written out, then the next one serialized
            // (the part count is SECTION_COUNT + 2: header, sections, tail).
            const long_t startNs = System::nanoTime();
            bool failed = false;
            const int kParts = Chunk::SECTION_COUNT + 2;
            if (slicedSave.streamInitialized)
            {
                constexpr std::size_t kOut = 2048; // one SD write
                constexpr std::size_t kIn = 512;   // compressed per step
                z_stream &zs = slicedSave.zs;
                std::vector<byte_t> &out = slicedSave.compressedOut;
                if (out.size() != kOut)
                    out.assign(kOut, 0);
                for (;;)
                {
                    if (!slicedSave.ntrFinishing && slicedSave.ntrWritten >= slicedSave.rawNbt.size())
                    {
                        slicedSave.rawNbt.clear();
                        slicedSave.ntrWritten = 0;
                        ++slicedSave.ntrPart;
                        if (slicedSave.ntrPart >= kParts)
                            slicedSave.ntrFinishing = true;
                        else
                        {
                            writeChunkNbtDirect(slicedSave.chunk, slicedSave.world, slicedSave.rawNbt, slicedSave.ntrPart);
                            if (slicedSave.rawNbt.empty())
                                continue;
                        }
                    }
                    zs.next_out = reinterpret_cast<Bytef *>(out.data()) + slicedSave.ntrOutLen;
                    zs.avail_out = static_cast<uInt>(kOut - slicedSave.ntrOutLen);
                    std::size_t fed = 0;
                    int flush = Z_NO_FLUSH;
                    if (slicedSave.ntrFinishing)
                    {
                        zs.next_in = nullptr;
                        zs.avail_in = 0;
                        flush = Z_FINISH;
                    }
                    else
                    {
                        const std::size_t left = slicedSave.rawNbt.size() - slicedSave.ntrWritten;
                        fed = left < kIn ? left : kIn;
                        zs.next_in = reinterpret_cast<Bytef *>(slicedSave.rawNbt.data()) + slicedSave.ntrWritten;
                        zs.avail_in = static_cast<uInt>(fed);
                    }
                    const int rc = deflate(&zs, flush);
                    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
                    {
                        failed = true;
                        break;
                    }
                    const std::size_t used = fed - zs.avail_in;
                    slicedSave.ntrWritten += used;
                    slicedSave.ntrRaw += used;
                    slicedSave.ntrOutLen = kOut - zs.avail_out;
                    if (rc == Z_STREAM_END)
                    {
                        const std::size_t raw = slicedSave.ntrRaw;
                        unsigned char trailer[4] = {static_cast<unsigned char>(raw & 0xff),
                            static_cast<unsigned char>((raw >> 8) & 0xff), static_cast<unsigned char>((raw >> 16) & 0xff),
                            static_cast<unsigned char>((raw >> 24) & 0xff)};
                        if (slicedSave.ntrOutLen > 0 &&
                            std::fwrite(out.data(), 1, slicedSave.ntrOutLen, slicedSave.ntrFile) != slicedSave.ntrOutLen)
                            failed = true;
                        if (!failed && std::fwrite(trailer, 1, 4, slicedSave.ntrFile) != 4)
                            failed = true;
                        break;
                    }
                    if (slicedSave.ntrOutLen >= kOut)
                    {
                        if (std::fwrite(out.data(), 1, kOut, slicedSave.ntrFile) != kOut)
                        {
                            failed = true;
                            break;
                        }
                        slicedSave.ntrOutLen = 0;
                        return false; // one SD write a call
                    }
                    if (budgetUs > 0 && (System::nanoTime() - startNs) / 1000 >= budgetUs)
                        return false;
                }
                endSlicedDeflateStream();
                const bool closedOk = std::fclose(slicedSave.ntrFile) == 0;
                slicedSave.ntrFile = nullptr;
                if (!failed && closedOk)
                    ntrCommitChunk(worldDir, slicedSave.chunk->xPosition, slicedSave.chunk->zPosition);
                else
                {
                    MC_LOG_WARN("chunk", "ntr save: write failed for %d,%d\n",
                        (int)slicedSave.chunk->xPosition, (int)slicedSave.chunk->zPosition);
                    PlatformStorage::removeFile(ntrChunkPath(worldDir, slicedSave.chunk->xPosition,
                        slicedSave.chunk->zPosition) + ".tmp");
                }
                slicedSave.compressedOut.clear();
                slicedSave.compressedOut.shrink_to_fit();
                slicedSave.finished = true;
                return true;
            }
            // A whole section (~10 KB) in one fwrite took ~190 ms on a flash-cart SD
            // (log 9e0d9294: "chunk drain took ~180 ms ... save=" on ten ticks in a row,
            // the 2 FPS dips while exploring), whatever the 3 ms slice budget says. The
            // piece is written kNtrWriteBytes at a time, one write per call, so no tick
            // pays more than a couple of KB of SD time. Same bytes, same file.
            constexpr std::size_t kNtrWriteBytes = 2048;
            for (;;)
            {
                if (!slicedSave.rawNbt.empty())
                {
                    const std::size_t total = slicedSave.rawNbt.size();
                    const std::size_t left = total - slicedSave.ntrWritten;
                    const std::size_t n = left < kNtrWriteBytes ? left : kNtrWriteBytes;
                    if (std::fwrite(slicedSave.rawNbt.data() + slicedSave.ntrWritten, 1, n,
                            slicedSave.ntrFile) != n)
                    {
                        failed = true;
                        break;
                    }
                    slicedSave.ntrWritten += n;
                    if (slicedSave.ntrWritten < total)
                        return false; // the rest of this piece on the next call
                    slicedSave.rawNbt.clear();
                    slicedSave.ntrWritten = 0;
                    if (budgetUs > 0 && (System::nanoTime() - startNs) / 1000 >= budgetUs)
                        return false;
                }
                ++slicedSave.ntrPart;
                if (slicedSave.ntrPart >= kParts)
                    break;
                writeChunkNbtDirect(slicedSave.chunk, slicedSave.world, slicedSave.rawNbt, slicedSave.ntrPart);
                if (budgetUs > 0 && (System::nanoTime() - startNs) / 1000 >= budgetUs)
                {
                    // Keep what was serialized for the next call to write.
                    return false;
                }
            }
            const bool closed = std::fclose(slicedSave.ntrFile) == 0;
            slicedSave.ntrFile = nullptr;
            if (!failed && closed)
                ntrCommitChunk(worldDir, slicedSave.chunk->xPosition, slicedSave.chunk->zPosition);
            else
                MC_LOG_WARN("chunk", "ntr save: write failed for %d,%d\n",
                    (int)slicedSave.chunk->xPosition, (int)slicedSave.chunk->zPosition);
            slicedSave.finished = true;
            return true;
        }
#endif
        if (slicedSave.viaArm7)
        {
            // Same 4 s ceiling as McRegionChunkLoader: past it the ARM7 is
            // treated as stuck and the ARM9 deflates this chunk itself.
            constexpr std::uint64_t kArm7CompressTimeoutUs = 4'000'000;
            std::size_t compressedLength = 0;
            DsiArm7CompressResult result = dsiArm7PollCompress(compressedLength);
            while (budgetUs <= 0 && result == DsiArm7CompressResult::Pending &&
                   dsiArm7CompressElapsedUs() < kArm7CompressTimeoutUs)
            {
                result = dsiArm7PollCompress(compressedLength);
            }
            const bool timedOut = result == DsiArm7CompressResult::Pending &&
                                  dsiArm7CompressElapsedUs() >= kArm7CompressTimeoutUs;
            if (result == DsiArm7CompressResult::Pending && !timedOut)
                return false;

            slicedSave.viaArm7 = false;
            if (result == DsiArm7CompressResult::Done)
            {
                const byte_t *bytes = reinterpret_cast<const byte_t *>(dsiArm7CompressedData());
                slicedSave.compressedOut.assign(bytes, bytes + compressedLength);
                dsiArm7ReleaseCompressBuffers();
            }
            else if (dsiArm7ReleaseCompressBuffers(), !startSlicedArm9Deflate())
            {
                slicedSave.finished = true;
                return true;
            }
        }

        if (slicedSave.streamInitialized)
        {
            if (!pumpSlicedDeflate(budgetUs))
                return false;
            endSlicedDeflateStream();
        }

        if (!slicedSave.compressedOut.empty())
        {
            const long_t writeStartNs = System::nanoTime();
            std::shared_ptr<RegionFile> region = RegionFileCache::acquireRegionFile(
                worldDir, slicedSave.chunk->xPosition, slicedSave.chunk->zPosition,
                RegionFileCache::Format::Anvil);
            region->writeAlreadyCompressed(slicedSave.chunk->xPosition & 31,
                                           slicedSave.chunk->zPosition & 31,
                                           slicedSave.compressedOut.data(),
                                           slicedSave.compressedOut.size());
            // The SD write is the one step neither the ARM7 nor slicing takes
            // off this tick; logged on its own for the same reason as the
            // serialise step in beginSlicedSave().
            const long_t writeUs = (System::nanoTime() - writeStartNs) / 1000;
            if (writeUs >= 20000)
                MC_LOG_INFO("dsi", "anvil save write at %d,%d took %lldus (%u bytes compressed)\n",
                    (int)slicedSave.chunk->xPosition, (int)slicedSave.chunk->zPosition,
                    (long long)writeUs, (unsigned)slicedSave.compressedOut.size());
        }
    }
    catch (...)
    {
    }
    slicedSave.finished = true;
    return true;
}

bool AnvilChunkLoader::hasSlicedSaveTask() const
{
    return slicedSave.active;
}

Chunk *AnvilChunkLoader::slicedSaveChunk() const
{
    return slicedSave.active ? slicedSave.chunk : nullptr;
}

void AnvilChunkLoader::cancelSlicedSave()
{
    if (!slicedSave.active)
        return;
    endSlicedDeflateStream();
#if defined(DSI_NTR_BUILD)
    if (slicedSave.ntrFile != nullptr)
    {
        std::fclose(slicedSave.ntrFile);
        slicedSave.ntrFile = nullptr;
        if (slicedSave.chunk != nullptr)
            PlatformStorage::removeFile(ntrChunkPath(worldDir, slicedSave.chunk->xPosition, slicedSave.chunk->zPosition) + ".tmp");
    }
#endif
    slicedSave.active = false;
    slicedSave.finished = false;
    slicedSave.viaArm7 = false;
    slicedSave.chunk = nullptr;
    slicedSave.world = nullptr;
    std::vector<byte_t>().swap(slicedSave.rawNbt);
    std::vector<byte_t>().swap(slicedSave.compressedOut);
}

void AnvilChunkLoader::finishSlicedSaveNow()
{
    if (!slicedSave.active || slicedSave.finished)
        return;
    continueSlicedSave(0); // budgetUs <= 0: unbounded, runs to completion
}

Chunk *AnvilChunkLoader::takeSlicedSaveChunk()
{
    if (!slicedSave.active || !slicedSave.finished)
        return nullptr;
    Chunk *chunk = slicedSave.chunk;
    slicedSave.active = false;
    slicedSave.finished = false;
    slicedSave.chunk = nullptr;
    slicedSave.world = nullptr;
    // Released, not cleared: ~130 KB of NBT and ~40 KB of deflate output
    // otherwise stayed allocated between saves (heap profile, log aab24df7).
    std::vector<byte_t>().swap(slicedSave.rawNbt);
    std::vector<byte_t>().swap(slicedSave.compressedOut);
    return chunk;
}
#endif // PLATFORM_DSI

void AnvilChunkLoader::writeChunkToLevel(Chunk *chunk, World *world, NBTTagCompound *level)
{
    level->setInteger("xPos", chunk->xPosition);
    level->setInteger("zPos", chunk->zPosition);
    level->setLong("LastUpdate", world->getWorldTime());
    level->setIntArray("HeightMap", std::vector<int_t>(chunk->heightMap, chunk->heightMap + 256));
    level->setBoolean("TerrainPopulated", chunk->isTerrainPopulated);
    if (chunk->hasEdits())
        level->setByteArray("LanEdits", chunk->editBytes());

    NBTTagList *sections = new NBTTagList();
    ExtendedBlockStorage **storage = chunk->getBlockStorageArray();
    for (int_t sectionIndex = 0; sectionIndex < Chunk::SECTION_COUNT; ++sectionIndex)
    {
        ExtendedBlockStorage *section = storage[sectionIndex];
        if (section == nullptr || section->func_48700_f() == 0)
            continue;

        NBTTagCompound *tag = new NBTTagCompound();
        tag->setByte("Y", (byte_t)(section->getYLocation() >> 4));
        tag->setByteArray("Blocks", static_cast<const ExtendedBlockStorage *>(section)->func_48692_g());
        if (const NibbleArray *add = static_cast<const ExtendedBlockStorage *>(section)->getBlockMSBArray())
            tag->setByteArray("Add", add->data);
        std::vector<byte_t> nibbleScratch;
        tag->setByteArray("Data", section->metadataNibbles().bytes(nibbleScratch));
        tag->setByteArray("SkyLight", section->skylightNibbles().bytes(nibbleScratch));
        tag->setByteArray("BlockLight", section->blocklightNibbles().bytes(nibbleScratch));
        sections->appendTag(tag);
    }
    level->setTag("Sections", sections);
    level->setByteArray("Biomes", chunk->getBiomeArray());

    chunk->hasEntities = false;
    NBTTagList *entitiesTag = new NBTTagList();
    for (int_t sectionIndex = 0; sectionIndex < Chunk::SECTION_COUNT; ++sectionIndex)
    {
        for (Entity *entity : chunk->entities[sectionIndex])
        {
            if (entity == nullptr)
                continue;

            // Chunk entity buckets are non-owning indexes. Java's GC made a stale
            // reference survivable; in C++ it is a use-after-free as soon as the
            // save path calls a virtual method on it. Validate the raw address
            // against World's authoritative live list before dereferencing it.
            if (!world->isLoadedEntityPointer(entity))
            {
                MC_LOG_ERROR("chunk",
                    "Skipping stale entity pointer while saving chunk %d,%d section=%d ptr=%p\n",
                    chunk->xPosition, chunk->zPosition, sectionIndex, (void *)entity);
                continue;
            }

            // A live entity indexed in the wrong chunk/section is also evidence
            // of a stale duplicate. Serialize only the authoritative bucket.
            if (!entity->addedToChunk || entity->chunkCoordX != chunk->xPosition ||
                entity->chunkCoordZ != chunk->zPosition || entity->chunkCoordY != sectionIndex)
            {
                MC_LOG_WARN("chunk",
                    "Skipping misindexed entity id=%d saveChunk=%d,%d/%d entityChunk=%d,%d/%d added=%d\n",
                    entity->entityId, chunk->xPosition, chunk->zPosition, sectionIndex,
                    entity->chunkCoordX, entity->chunkCoordZ, entity->chunkCoordY,
                    entity->addedToChunk ? 1 : 0);
                continue;
            }

            chunk->hasEntities = true;
            NBTTagCompound *entityTag = new NBTTagCompound();
            if (entity->addEntityID(entityTag))
                entitiesTag->appendTag(entityTag);
            else
                delete entityTag;
        }
    }
    level->setTag("Entities", entitiesTag);

    NBTTagList *tileEntitiesTag = new NBTTagList();
    for (const ChunkPosition &position : chunk->chunkTileEntityOrder.valuesInIterationOrder())
    {
        auto it = chunk->chunkTileEntityMap.find(position);
        if (it == chunk->chunkTileEntityMap.end() || it->second == nullptr)
            continue;
        TileEntity *tileEntity = it->second;
        if (!world->isLoadedTileEntityPointer(tileEntity))
        {
            MC_LOG_ERROR("chunk",
                "Skipping stale tile entity pointer while saving chunk %d,%d ptr=%p\n",
                chunk->xPosition, chunk->zPosition, (void *)tileEntity);
            continue;
        }
        if (JavaArithmetic::intShr(tileEntity->xCoord, 4) != chunk->xPosition ||
            JavaArithmetic::intShr(tileEntity->zCoord, 4) != chunk->zPosition ||
            tileEntity->yCoord < 0 || tileEntity->yCoord >= WorldHeight::HEIGHT)
        {
            MC_LOG_WARN("chunk",
                "Skipping misindexed tile entity saveChunk=%d,%d tile=%d,%d,%d ptr=%p\n",
                chunk->xPosition, chunk->zPosition, tileEntity->xCoord, tileEntity->yCoord,
                tileEntity->zCoord, (void *)tileEntity);
            continue;
        }
        NBTTagCompound *tileTag = new NBTTagCompound();
        tileEntity->writeToNBT(tileTag);
        tileEntitiesTag->appendTag(tileTag);
    }
    level->setTag("TileEntities", tileEntitiesTag);

    std::vector<NextTickListEntry *> pending = world->getPendingBlockUpdates(chunk, false);
    if (!pending.empty())
    {
        const long_t now = world->getWorldTime();
        NBTTagList *ticks = new NBTTagList();
        for (NextTickListEntry *entry : pending)
        {
            if (entry == nullptr)
                continue;
            NBTTagCompound *tick = new NBTTagCompound();
            tick->setInteger("i", entry->blockID);
            tick->setInteger("x", entry->xCoord);
            tick->setInteger("y", entry->yCoord);
            tick->setInteger("z", entry->zCoord);
            tick->setInteger("t", JavaArithmetic::longToInt(JavaArithmetic::longSub(entry->scheduledTime, now)));
            ticks->appendTag(tick);
        }
        level->setTag("TileTicks", ticks);
    }
}

Chunk *AnvilChunkLoader::readChunkFromLevel(World *world, NBTTagCompound *level)
{
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    const std::uint32_t blocksStart = platformProfileRenderPhaseBegin();
#endif
    const int_t x = level->getInteger("xPos");
    const int_t z = level->getInteger("zPos");
    std::unique_ptr<Chunk> chunk(new Chunk(world, x, z));
    chunk->isTerrainPopulated = level->getBoolean("TerrainPopulated");
    {
        const std::vector<byte_t> &edits = level->getByteArrayRef("LanEdits");
        if (edits.size() == 4096)
            chunk->setEditBytes(edits);
    }

    std::vector<int_t> heightMap = level->getIntArray("HeightMap");
    if (heightMap.size() == 256)
        std::copy(heightMap.begin(), heightMap.end(), chunk->heightMap);

    NBTTagList *sections = level->getTagList("Sections");
    ExtendedBlockStorage **storage = chunk->getBlockStorageArray();
    for (int_t index = 0; index < sections->tagCount(); ++index)
    {
        NBTTagCompound *tag = dynamic_cast<NBTTagCompound *>(sections->tagAt(index));
        if (tag == nullptr)
            continue;

        const int_t sectionY = ((int_t)tag->getByte("Y")) & 0xff;
        if (sectionY < 0 || sectionY >= Chunk::SECTION_COUNT)
            continue;

        auto readSectionArray = [this, tag](const jstring &name)
        {
            return readOnly ? tag->takeByteArray(name) : tag->getByteArray(name);
        };

        std::vector<byte_t> blocks = readSectionArray("Blocks");
        std::unique_ptr<NibbleArray> add;
        if (tag->hasKey("Add"))
            add.reset(new NibbleArray(readSectionArray("Add"), 4));

        NibbleArray metadata(readSectionArray("Data"), 4);
        NibbleArray blockLight(readSectionArray("BlockLight"), 4);
        NibbleArray skyLight(readSectionArray("SkyLight"), 4);

        std::unique_ptr<ExtendedBlockStorage> section(new ExtendedBlockStorage(
            sectionY << 4, std::move(blocks), std::move(add), std::move(metadata),
            std::move(blockLight), std::move(skyLight)));
        section->func_48708_d();

        const bool hasSky = world == nullptr || world->worldProvider == nullptr || !world->worldProvider->hasNoSky;
        if (readOnly && ChunkMemoryPolicy::canDiscardEmptyAnvilSection(
                section->func_48700_f(), hasSky,
                section->getBlocklightArray().data, section->getSkylightArray().data))
        {
            delete storage[sectionY];
            storage[sectionY] = nullptr;
            continue;
        }

        delete storage[sectionY];
        storage[sectionY] = section.release();
    }

    if (level->hasKey("Biomes"))
        chunk->setBiomeArray(level->getByteArray("Biomes"));
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    platformProfileChunkDecode(blocksStart, PlatformChunkDecodeStage::Blocks);
#endif

    if (heightMap.size() != 256)
    {
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
        const std::uint32_t lightingStart = platformProfileRenderPhaseBegin();
#endif
        chunk->generateSkylightMap();
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
        platformProfileChunkDecode(lightingStart, PlatformChunkDecodeStage::Lighting);
#endif
    }

#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    const std::uint32_t entityDecodeStart = platformProfileRenderPhaseBegin();
#endif
    if (level->hasKey("Entities"))
    {
        NBTTagList *entities = level->getTagList("Entities");
        for (int_t index = 0; index < entities->tagCount(); ++index)
        {
            NBTTagCompound *tag = dynamic_cast<NBTTagCompound *>(entities->tagAt(index));
            if (tag == nullptr)
                continue;
            Entity *entity = EntityList::createEntityFromNBT(tag, world);
            if (entity == nullptr)
                continue;

            chunk->addEntity(entity);
            chunk->hasEntities = true;
        }
    }
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    platformProfileChunkDecode(entityDecodeStart, PlatformChunkDecodeStage::Entities);
    const std::uint32_t tileEntityDecodeStart = platformProfileRenderPhaseBegin();
#endif

    if (level->hasKey("TileEntities"))
    {
        NBTTagList *tileEntities = level->getTagList("TileEntities");
        for (int_t index = 0; index < tileEntities->tagCount(); ++index)
        {
            NBTTagCompound *tag = dynamic_cast<NBTTagCompound *>(tileEntities->tagAt(index));
            if (tag == nullptr)
                continue;
            TileEntity *tile = TileEntity::createAndLoadEntity(tag);
            if (tile != nullptr)
                chunk->addTileEntity(tile);
        }
    }
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    platformProfileChunkDecode(tileEntityDecodeStart, PlatformChunkDecodeStage::TileEntities);
    const std::uint32_t tileTickDecodeStart = platformProfileRenderPhaseBegin();
#endif

    if (level->hasKey("TileTicks"))
    {
        NBTTagList *ticks = level->getTagList("TileTicks");
        for (int_t index = 0; index < ticks->tagCount(); ++index)
        {
            NBTTagCompound *tag = dynamic_cast<NBTTagCompound *>(ticks->tagAt(index));
            if (tag == nullptr)
                continue;
            world->scheduleBlockUpdateFromLoad(
                tag->getInteger("x"), tag->getInteger("y"), tag->getInteger("z"),
                tag->getInteger("i"), tag->getInteger("t"));
        }
    }
#if PLATFORM_PS2 && MC_LOG_LEVEL > 2
    platformProfileChunkDecode(tileTickDecodeStart, PlatformChunkDecodeStage::TileTicks);
#endif

    return chunk.release();
}

void AnvilChunkLoader::saveExtraChunkData(World *world, Chunk *chunk)
{
    (void)world;
    (void)chunk;
}

void AnvilChunkLoader::addRandomArmor()
{
    chunkTick();
}

void AnvilChunkLoader::chunkTick()
{
}

bool AnvilChunkLoader::copyPendingChunkData(const ChunkCoordIntPair &position, std::vector<byte_t> &out)
{
    std::lock_guard<std::mutex> guard(pendingMutex);
    if (pendingCoordinates.find(position) == pendingCoordinates.end())
        return false;

    for (AnvilChunkLoaderPending *pending : pendingSaves)
    {
        if (pending != nullptr && pending->chunkPosition == position && !pending->serializedData.empty())
        {
            out = pending->serializedData;
            return true;
        }
    }
    return false;
}

void AnvilChunkLoader::queueChunkToSave(const ChunkCoordIntPair &position, std::vector<byte_t> serialized)
{
    if (serialized.empty() || storageDisabled || readOnly)
        return;

    bool queueWorker = false;
    {
        std::lock_guard<std::mutex> guard(pendingMutex);
        if (pendingCoordinates.find(position) != pendingCoordinates.end())
        {
            for (AnvilChunkLoaderPending *pending : pendingSaves)
            {
                if (pending != nullptr && pending->chunkPosition == position)
                {
                    if (pending->serializedData.capacity() >= serialized.size())
                    {
                        pending->serializedData.assign(serialized.begin(), serialized.end());
                    }
                    else
                    {
                        pending->serializedData.swap(serialized);
                    }
                    return;
                }
            }
        }

        pendingSaves.push_back(new AnvilChunkLoaderPending(position, std::move(serialized)));
        pendingCoordinates.insert(position);
        queueWorker = true;
    }

    if (queueWorker)
        ThreadedFileIOBase::threadedIOInstance.queueIO(this);
}

void AnvilChunkLoader::writePendingChunk(AnvilChunkLoaderPending *pending)
{
    if (pending == nullptr || pending->serializedData.empty() || storageDisabled || readOnly)
        return;

#if defined(DSI_NTR_BUILD)
    ntrWriteChunk(worldDir, pending->chunkPosition.chunkXPos, pending->chunkPosition.chunkZPos,
        pending->serializedData.data(), pending->serializedData.size());
    return;
#endif
    std::shared_ptr<RegionFile> region = RegionFileCache::acquireRegionFile(
        worldDir, pending->chunkPosition.chunkXPos, pending->chunkPosition.chunkZPos,
        RegionFileCache::Format::Anvil);
    region->write(pending->chunkPosition.chunkXPos & 31, pending->chunkPosition.chunkZPos & 31,
                  pending->serializedData.data(), (int_t)pending->serializedData.size());
}

bool AnvilChunkLoader::writeNextIO()
{
    AnvilChunkLoaderPending *pending = nullptr;
    {
        std::lock_guard<std::mutex> guard(pendingMutex);
        if (pendingSaves.empty())
            return false;
        pending = pendingSaves.front();
        pendingSaves.erase(pendingSaves.begin());
        if (pending != nullptr)
            pendingCoordinates.erase(pending->chunkPosition);
    }

    std::unique_ptr<AnvilChunkLoaderPending> ownedPending(pending);
    try
    {
        writePendingChunk(pending);
    }
    catch (const std::exception &e)
    {
        if (pending != nullptr)
        {
            MC_LOG_ERROR("chunk", "Failed to save queued Anvil chunk %d,%d: %s\n",
                         pending->chunkPosition.chunkXPos, pending->chunkPosition.chunkZPos, e.what());
        }
        else
        {
            MC_LOG_ERROR("chunk", "Failed to save queued Anvil chunk: %s\n", e.what());
        }
    }
    return true;
}

void AnvilChunkLoader::saveExtraData()
{
    ThreadedFileIOBase::threadedIOInstance.waitForFinish();
    RegionFileCache::clearCache();
}
