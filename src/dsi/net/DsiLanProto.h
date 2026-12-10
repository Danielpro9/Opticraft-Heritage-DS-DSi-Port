#pragma once

// Wire format of the "Open to LAN" session (DsiLanSync.cpp, DsiLanEntities.cpp):
// a stream of messages, each [u16 length][u8 type][payload], little endian.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dsilan
{

enum Msg : std::uint8_t
{
    MHello = 1,   // guest -> host: version, name
    MWelcome = 2, // host -> guest: the world's parameters, where the host is, the guest's id
    MReady = 3,   // guest -> host: the guest's world is up
    MPlayer = 0x10,
    MBlocks = 0x11,
    MChat = 0x12,
    MTime = 0x13,
    MBye = 0x14,
    MKeep = 0x15,
    MJoin = 0x16,     // host -> guest: id, name (a player is in the session)
    MLeave = 0x17,    // host -> guest: id
    MChunkReq = 0x18, // guest -> host: cx, cz -- tell me what was built there
    MChunkDone = 0x19, // host -> guest: cx, cz, status (1 = sent, 0 = not available here right now)
    // Entities the host owns (mobs, dropped items), mirrored on the guests.
    MSync = 0x1A,      // host -> guest: u8 on/off (entities are mirrored / natural spawns are off)
    MEntSpawn = 0x20,  // host -> guest: i32 id, u8 kind, ... (see DsiLanEntities.cpp)
    MEntMove = 0x21,   // host -> guest
    MEntGone = 0x22,   // host -> guest: i32 id
    MEntStatus = 0x23, // host -> guest: i32 id, u8 status (2 hurt, 3 dead)
    MAttack = 0x24,    // guest -> host: i32 id, u8 damage
    MPickup = 0x25,    // guest -> host: i32 id
    MDrop = 0x26,      // guest -> host: an item the guest dropped
    MHurt = 0x27,      // host -> guest: u8 damage, u8 attacker id (255: a mob or the like)
    MEntAsk = 0x28,    // guest -> host: i32 id -- repeat that entity's spawn
    MPvp = 0x29,       // guest -> host: u8 target player id, u8 damage (one player hit another)
    MEntMoveD = 0x2B, // host -> guest: i32 id, 3 x i8 position change since the last move/spawn, 3 x u8 angles
    MSkin = 0x2A       // a player's skin, once per player: u8 id, u8 flags (1 = custom), u32 hash, u16 offset, u8 length, bytes
};

struct Writer
{
    std::vector<std::uint8_t> &b;
    std::size_t start;
    Writer(std::vector<std::uint8_t> &out, std::uint8_t type) : b(out), start(out.size())
    {
        b.push_back(0);
        b.push_back(0);
        b.push_back(type);
    }
    void u8(std::uint32_t v) { b.push_back(static_cast<std::uint8_t>(v)); }
    void u16(std::uint32_t v) { u8(v); u8(v >> 8); }
    void i32(std::int32_t v) { u16(static_cast<std::uint32_t>(v) & 0xFFFF); u16(static_cast<std::uint32_t>(v) >> 16); }
    void i64(std::int64_t v) { i32(static_cast<std::int32_t>(v & 0xFFFFFFFF)); i32(static_cast<std::int32_t>(v >> 32)); }
    void str(const std::string &s)
    {
        const std::size_t n = std::min<std::size_t>(s.size(), 60);
        u8(static_cast<std::uint32_t>(n));
        b.insert(b.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
    }
    void raw(const std::uint8_t *p, std::size_t n) { b.insert(b.end(), p, p + n); }
    void finish()
    {
        const std::size_t len = b.size() - start - 2;
        b[start] = static_cast<std::uint8_t>(len);
        b[start + 1] = static_cast<std::uint8_t>(len >> 8);
    }
};

struct Reader
{
    const std::uint8_t *p;
    std::size_t n;
    std::size_t pos = 0;
    bool ok = true;
    Reader(const std::uint8_t *data, std::size_t size) : p(data), n(size) {}
    std::uint32_t u8()
    {
        if (pos >= n) { ok = false; return 0; }
        return p[pos++];
    }
    std::uint32_t u16() { const std::uint32_t lo = u8(); return lo | (u8() << 8); }
    std::int32_t i32() { const std::uint32_t lo = u16(); return static_cast<std::int32_t>(lo | (u16() << 16)); }
    std::int64_t i64()
    {
        const std::uint32_t lo = static_cast<std::uint32_t>(i32());
        return static_cast<std::int64_t>(lo) | (static_cast<std::int64_t>(i32()) << 32);
    }
    std::string str()
    {
        const std::size_t len = u8();
        std::string s;
        for (std::size_t i = 0; i < len && ok; ++i)
            s.push_back(static_cast<char>(u8()));
        return s;
    }
};


} // namespace dsilan
