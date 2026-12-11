#include <cstdlib>
#include "DsiLanSync.h"

#include "DsiLanEntities.h"
#include "DsiLanHooks.h"
#include "DsiLanProto.h"
#include "DsiLocalLink.h"

#include "client/Minecraft.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/DamageSource.h"
#include "net/minecraft/src/EntityOtherPlayerMP.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/GuiDisconnected.h"
#include "net/minecraft/src/GuiIngame.h"
#include "net/minecraft/src/GuiMainMenu.h"
#include "net/minecraft/src/IChunkProvider.h"
#include "net/minecraft/src/ISaveFormat.h"
#include "net/minecraft/src/IWorldAccess.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/PlayerControllerCreative.h"
#include "net/minecraft/src/PlayerControllerSP.h"
#include "net/minecraft/src/skin/SkinManager.h"
#include "net/minecraft/src/Session.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldInfo.h"
#include "net/minecraft/src/WorldProvider.h"
#include "net/minecraft/src/WorldSettings.h"
#include "net/minecraft/src/WorldType.h"
#include "platform/Log.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>
#include "dsi/system/DsiActivity.h"

#include <nds.h>
#if defined(DSI_NTR_BUILD)
extern "C" int dsiNtrFull(void);
#endif

using namespace dsilan;

namespace
{

constexpr std::uint8_t kVersion = 5;
constexpr const char *kGuestSave = "LAN_Guest";
constexpr int kPeers = DsiLocalLink::kMaxPeers; // peer index = the guest's AID on the host; 0 on a guest
constexpr int kMaxPlayers = kPeers;             // player id: 0 = host, 1.. = the guest's AID

enum class Phase
{
    Idle,
    HostAwaitHello,
    HostAwaitReady,
    GuestAwaitWelcome,
    GuestWelcomed, // the join screen builds the world
    Active,
};

// ----------------------------------------------------------------- state

constexpr std::size_t kOutSoftLimit = 3000;   // stop generating optional traffic beyond this
constexpr std::size_t kOutHardLimit = 20000;  // a peer this far behind loses block messages
constexpr std::size_t kOptLimit = 1200;       // optional traffic (mob moves, skins) waits here, not in the stream
// What the reliable stream may hold unacknowledged before the next message is
// handed to it. A full window (8 x 240 B) keeps the radio busy; more only
// puts a block edit that just happened behind seconds of mob movement.
constexpr std::size_t kWireTarget = 1920;
constexpr std::size_t kWireChunk = 480;
constexpr std::size_t kInHardLimit = 24 * 1024;
constexpr std::size_t kMaxDirty = 8192;
constexpr std::size_t kMaxPending = 6000;
constexpr int kMaxBlocksPerMessage = 64;
constexpr int kEditRadius = 3; // chunks around a guest it asks the host about

bool s_applying = false;
bool s_recording = false;

std::uint64_t packPos(int x, int y, int z)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0xFFFFFF) << 8) |
           static_cast<std::uint64_t>(y & 0xFF);
}
void unpackPos(std::uint64_t k, int &x, int &y, int &z)
{
    x = static_cast<std::int32_t>(k >> 32);
    std::int32_t zz = static_cast<std::int32_t>((k >> 8) & 0xFFFFFF);
    if (zz & 0x800000)
        zz |= ~0xFFFFFF;
    z = zz;
    y = static_cast<int>(k & 0xFF);
}
std::uint64_t chunkKey(int cx, int cz)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) | static_cast<std::uint32_t>(cz);
}

// Records the blocks the local world announces as changed. Echo of changes
// that came from a peer is suppressed with s_applying.
class BlockWatcher : public IWorldAccess
{
public:
    std::vector<std::uint64_t> dirty;

    void markBlockAndNeighborsNeedsUpdate(int_t i, int_t j, int_t k) override
    {
        if (s_applying || !s_recording || j < 0 || j > 127)
            return;
        if (dirty.size() < kMaxDirty)
            dirty.push_back(packPos(i, j, k));
    }
    void markBlockRangeNeedsUpdate(int_t, int_t, int_t, int_t, int_t, int_t) override {}
    void playSound(const jstring &, double, double, double, float, float) override {}
    void spawnParticle(const jstring &, double, double, double, double, double, double) override {}
    void obtainEntitySkin(Entity *) override {}
    void releaseEntitySkin(Entity *) override {}
    void updateAllRenderers() override {}
    void playRecord(const jstring &, int_t, int_t, int_t) override {}
    void doNothingWithTileEntity(int_t, int_t, int_t, TileEntity *) override {}
    void playAuxSFX(EntityPlayer *, int_t, int_t, int_t, int_t, int_t) override {}
};

struct Welcome
{
    std::int64_t seed = 0;
    int gameType = 0;
    bool mapFeatures = true, hardcore = false, limited = false;
    int terrainGenerator = 0; // WorldGenProfile::k*, from the welcome's flag bits 8/16
    int worldTypeIndex = 0;
    int dim = 0;
    std::int64_t time = 0;
    std::int32_t x = 0, y = 0, z = 0; // 1/32 block, feet
    int yaw = 0, pitch = 0;
    int yourId = 0;
    std::string hostName;
};

// What we know about another player, and the body that shows it.
struct RemoteState
{
    bool valid = false;
    int dim = 0;
    std::int32_t x = 0, y = 0, z = 0;
    int yaw = 0, pitch = 0;
    int flags = 0;
    int heldId = 0, heldDamage = 0;
    bool swingPending = false;
    bool dirty = false; // newer than what the entity shows
};

struct Remote
{
    bool known = false; // in the session
    std::string name = "Player";
    RemoteState rs;
    EntityOtherPlayerMP *ent = nullptr;
    World *entWorld = nullptr;
    int heldShown = -1;
    bool skinApplied = false; // the body wears the skin the player sent
};

// One per console we talk to: on the host the guests (index = AID), on a
// guest just the host (index 0).
struct Link
{
    Phase phase = Phase::Idle;
    unsigned generation = 0;
    std::string name = "Player";
    std::vector<std::uint8_t> in, out;
    std::vector<std::uint8_t> opt;  // optional traffic: sent only when `out` is empty and the stream has room
    std::vector<std::uint8_t> wire; // whole messages picked for the stream, waiting for it to take them
    // Where each player is, newest only: an old position is no use once a newer one exists.
    struct PlayerSlot
    {
        bool dirty = false;
        int sentTick = -100;
        std::uint8_t msg[24];
    };
    PlayerSlot player[8];
    bool bye = false;
    const char *reason = nullptr;
    unsigned dropped = 0; // block messages that did not fit

    struct Job { int cx, cz; unsigned bit; };
    std::deque<Job> jobs; // host: chunks whose edits this guest asked for
    struct SkinJob { int id; int off; };
    std::deque<SkinJob> skinJobs; // skins still to be sent to this console
    int sinceKeep = 0;
};

// A player's custom skin crosses the link once (a 64x32 sheet packed to 4 KB,
// in 200-byte pieces); the host passes each one on to the other guests.
struct SkinSlot
{
    bool custom = false;
    bool complete = false;
    unsigned hash = 0;
    int received = 0;
    // Allocated while a custom skin is held (4 KB each): eight fixed arrays
    // were 32 KB of the DS "net" ROM's RAM even with no LAN game.
    std::vector<std::uint8_t> data;
    std::string path; // where the renderer loads it from (custom, complete)
};

Link s_link[kPeers];
Remote s_remote[kMaxPlayers];
SkinSlot s_skin[kMaxPlayers];
bool s_ownSkinReady = false;
int s_myId = 0;
bool s_isHost = false;
std::string s_myName = "Player";
Welcome s_welcome;

World *s_liveWorld = nullptr;
BlockWatcher s_watcher;
World *s_watched = nullptr;

std::unordered_map<std::uint64_t, std::uint16_t> s_pending; // block changes for chunks not built here yet

// Guest: which nearby chunks the host has been asked about.
struct EditSync { std::uint8_t state = 0; std::uint8_t tries = 0; unsigned nextTick = 0; }; // state: 1 asked, 2 done
std::unordered_map<std::uint64_t, EditSync> s_editSync;

std::vector<std::string> s_chatOut;

bool s_arriving = false;
int s_arriveTicks = 0;

int s_tick = 0;
int s_sinceState = 0, s_sinceTime = 0;
std::int32_t s_lastX = 0, s_lastY = 0, s_lastZ = 0;
int s_lastYaw = 0, s_lastPitch = 0, s_lastFlags = -1, s_lastHeld = -1;
bool s_swingSeen = false;
bool s_swingToSend = false;
unsigned s_statBlocksOut = 0, s_statBlocksIn = 0, s_statBlocksPending = 0, s_statEditsSent = 0, s_statEditsIn = 0;

std::int32_t toFixed(double v) { return MathHelper::floor_double(v * 32.0); }
int toAngle(float degrees) { return static_cast<int>(degrees * 256.0f / 360.0f) & 0xFF; }
float fromAngle(int a) { return static_cast<float>(a) * 360.0f / 256.0f; }

int dimensionOf(World *world)
{
    return world != nullptr && world->worldProvider != nullptr ? static_cast<int>(world->worldProvider->worldType) : 0;
}

bool chunkPopulated(World *world, int cx, int cz)
{
    IChunkProvider *provider = world->getIChunkProvider();
    if (provider == nullptr || !provider->chunkExists(cx, cz))
        return false;
    Chunk *c = world->getChunkFromChunkCoords(cx, cz);
    if (c == nullptr || c->isEmptyChunk())
        return false;
#if defined(DSI_NTR_BUILD)
    // Plain DS in one-chunk mode: the +x/+z neighbours population waits for
    // are not loaded, so the chunk would never count and the host's edits
    // stayed pending for good (log 95bc902e, pending=20). Its terrain is it.
    // Guest only: a host would send its late decoration out as edits.
    if (!s_isHost && !dsiNtrFull())
        return true;
#endif
    return c->isTerrainPopulated;
}

// The chunk has its terrain (generated, not the blank placeholder). Not
// "populated": on a plain DS in one-chunk mode only the chunk the player
// stands in is loaded, and population waits for the +x/+z neighbours, so the
// chunk is never populated there -- a DS guest of a DSi host was held at the
// arrival point for the whole 60 s timeout, unable to move (log 95bc902e,
// chunks=2), and never saw the host's body. Enough to stand on and to draw a
// body in.
bool chunkTerrainReady(World *world, int cx, int cz)
{
    IChunkProvider *provider = world->getIChunkProvider();
    if (provider == nullptr || !provider->chunkExists(cx, cz))
        return false;
    Chunk *c = world->getChunkFromChunkCoords(cx, cz);
    return c != nullptr && !c->isEmptyChunk();
}

bool canQueue(const Link &l) { return l.out.size() < kOutSoftLimit; }
bool canQueueOpt(const Link &l) { return l.opt.size() < kOptLimit; }

bool linkActive(int peer) { return s_link[peer].phase == Phase::Active; }

int firstPeer() { return s_isHost ? 1 : 0; }

// Moves whole messages from the front of `from` to `to`, about maxBytes of them.
void moveMessages(std::vector<std::uint8_t> &from, std::vector<std::uint8_t> &to, std::size_t maxBytes)
{
    std::size_t pos = 0;
    while (pos + 2 <= from.size())
    {
        const std::size_t total = 2u + (static_cast<std::size_t>(from[pos]) | (static_cast<std::size_t>(from[pos + 1]) << 8));
        if (pos + total > from.size() || (pos > 0 && pos + total > maxBytes))
            break;
        pos += total;
        if (pos >= maxBytes)
            break;
    }
    if (pos == 0)
        return;
    to.insert(to.end(), from.begin(), from.begin() + static_cast<std::ptrdiff_t>(pos));
    from.erase(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(pos));
}

// Where the players are goes first (tiny, rate-limited), then block edits,
// chat and joins (`out`), then optional traffic (`opt`) -- and only while the stream is not
// already carrying about a window of data, so what just happened never waits
// behind a long queue of moves.
void flushPeer(int peer)
{
    Link &l = s_link[peer];
    for (int round = 0; round < 4; ++round)
    {
        if (l.wire.empty())
        {
            if (DsiLocalLink::streamBacklog(peer) >= kWireTarget)
                return;
            // Positions first (24 bytes each, at most 10 a second per player): a
            // long block-edit backlog must not freeze everyone's movement.
            for (int id = 0; id < 8; ++id)
            {
                Link::PlayerSlot &ps = l.player[id];
                if (ps.dirty && s_tick - ps.sentTick >= 2)
                {
                    ps.dirty = false;
                    ps.sentTick = s_tick;
                    l.wire.insert(l.wire.end(), ps.msg, ps.msg + sizeof(ps.msg));
                }
            }
            if (l.wire.empty())
            {
                if (!l.out.empty())
                    moveMessages(l.out, l.wire, kWireChunk);
                else if (!l.opt.empty())
                    moveMessages(l.opt, l.wire, kWireChunk);
            }
            if (l.wire.empty())
                return;
        }
        const std::size_t n = DsiLocalLink::streamWrite(peer, l.wire.data(), l.wire.size());
        if (n > 0)
            l.wire.erase(l.wire.begin(), l.wire.begin() + static_cast<std::ptrdiff_t>(n));
        if (!l.wire.empty())
            return; // the stream is full
    }
}

void flushAll()
{
    for (int i = firstPeer(); i < kPeers; ++i)
        if (s_link[i].phase != Phase::Idle)
            flushPeer(i);
}

// Puts a finished message on every active link except `except` (-1: none).
// Block messages must not be lost, so they go in up to the hard limit.
void broadcast(const std::vector<std::uint8_t> &msg, int except, bool essential)
{
    for (int i = firstPeer(); i < kPeers; ++i)
    {
        Link &l = s_link[i];
        if (l.phase != Phase::Active || i == except)
            continue;
        if (!essential)
        {
            if (l.opt.size() + msg.size() <= kOptLimit)
                l.opt.insert(l.opt.end(), msg.begin(), msg.end());
            continue;
        }
        if (l.out.size() + msg.size() > kOutHardLimit)
        {
            ++l.dropped;
            continue;
        }
        l.out.insert(l.out.end(), msg.begin(), msg.end());
    }
}

// A player's position/state message (24 bytes): kept as the newest one per
// player and console instead of queued, so a slow link never delivers old ones.
void queuePlayer(const std::vector<std::uint8_t> &msg, int id, int except)
{
    if (id < 0 || id >= 8 || msg.size() != sizeof(Link::PlayerSlot::msg))
        return;
    for (int i = firstPeer(); i < kPeers; ++i)
    {
        Link &l = s_link[i];
        if (l.phase != Phase::Active || i == except)
            continue;
        Link::PlayerSlot &ps = l.player[id];
        const bool swing = ps.dirty && (ps.msg[19] & 2) != 0; // a swing must not be lost to a newer message
        std::memcpy(ps.msg, msg.data(), sizeof(ps.msg));
        if (swing)
            ps.msg[19] |= 2;
        ps.dirty = true;
    }
}

// ---------------------------------------------------------- remote bodies

bool remoteAlive(const Remote &r)
{
    if (r.ent == nullptr || r.entWorld == nullptr || r.entWorld != s_liveWorld || r.ent->isDead)
        return false;
    for (Entity *e : r.entWorld->loadedEntityList)
        if (e == r.ent)
            return true;
    return false;
}

void removeBody(Remote &r)
{
    // World::setEntityDead also takes the body out of playerEntities; the
    // bare Entity::setEntityDead left a stale pointer there (host crash in
    // World::updateEntities -> EntityPlayer::getCurrentEquippedItem).
    if (r.ent != nullptr && remoteAlive(r))
        r.entWorld->setEntityDead(r.ent);
    r.ent = nullptr;
    r.entWorld = nullptr;
    r.heldShown = -1;
}

void removeAllBodies()
{
    for (Remote &r : s_remote)
        removeBody(r);
}

void detachWatcher()
{
    if (s_watched != nullptr && s_watched == s_liveWorld)
        s_watched->removeWorldAccess(&s_watcher);
    s_watched = nullptr;
    s_watcher.dirty.clear();
    s_recording = false;
}

void say(Minecraft *mc, const std::string &text)
{
    if (mc != nullptr && mc->ingameGUI != nullptr && mc->theWorld != nullptr)
        mc->ingameGUI->addChatMessage(text);
}

unsigned hashBytes(const std::uint8_t *p, std::size_t n)
{
    unsigned h = 2166136261u;
    for (std::size_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

// This console's own skin, ready to be sent (once per session).
void prepareOwnSkin()
{
    if (s_ownSkinReady || s_myId < 0 || s_myId >= kMaxPlayers)
        return;
    s_ownSkinReady = true;
    SkinSlot &me = s_skin[s_myId];
    std::vector<unsigned char> packed;
    if (SkinManager::packActiveSkinForNetwork(packed) && packed.size() == SkinManager::kNetworkSkinBytes)
    {
        me.data.assign(packed.begin(), packed.end());
        me.custom = true;
        me.hash = hashBytes(me.data.data(), packed.size());
        me.received = static_cast<int>(packed.size());
    }
    else
    {
        me.custom = false;
        me.hash = 0;
    }
    me.complete = true;
}

void queueSkinTo(int peer, int id)
{
    if (id < 0 || id >= kMaxPlayers || !s_skin[id].complete)
        return;
    Link &l = s_link[peer];
    for (const Link::SkinJob &j : l.skinJobs)
        if (j.id == id)
            return;
    l.skinJobs.push_back(Link::SkinJob{id, 0});
}

// A few pieces per tick per console, only while its queue has room.
void pumpSkins()
{
    for (int peer = firstPeer(); peer < kPeers; ++peer)
    {
        Link &l = s_link[peer];
        if (l.phase != Phase::Active)
            continue;
        int budget = 2;
        while (!l.skinJobs.empty() && budget > 0 && canQueueOpt(l))
        {
            Link::SkinJob &job = l.skinJobs.front();
            const SkinSlot &sl = s_skin[job.id];
            if (!sl.complete || (sl.custom && sl.data.size() != SkinManager::kNetworkSkinBytes))
            {
                l.skinJobs.pop_front();
                continue;
            }
            Writer w(l.opt, MSkin);
            w.u8(static_cast<std::uint32_t>(job.id));
            w.u8(sl.custom ? 1 : 0);
            w.i32(static_cast<std::int32_t>(sl.hash));
            if (!sl.custom)
            {
                w.u16(0);
                w.u8(0);
                w.finish();
                l.skinJobs.pop_front();
            }
            else
            {
                const int total = static_cast<int>(SkinManager::kNetworkSkinBytes);
                const int len = std::min(200, total - job.off);
                w.u16(static_cast<std::uint32_t>(job.off));
                w.u8(static_cast<std::uint32_t>(len));
                w.raw(sl.data.data() + job.off, static_cast<std::size_t>(len));
                w.finish();
                job.off += len;
                if (job.off >= total)
                    l.skinJobs.pop_front();
            }
            --budget;
        }
    }
}

// A body of another player in this world was hit. By a mob (host): that guest's own
// player takes it. By this console's own player: the console of the victim is told
// -- directly when we are the host, through the host when we are a guest.
void bodyHurt(EntityOtherPlayerMP *body, Entity *attacker, int damage)
{
    Minecraft *mc = Minecraft::getMinecraft();
    int target = -1;
    for (int id = 0; id < kMaxPlayers; ++id)
        if (s_remote[id].ent == body)
        {
            target = id;
            break;
        }
    if (target < 0)
        return;
    const int dmg = std::min(std::max(damage, 0), 255);
    const bool byMe = attacker != nullptr && mc != nullptr && attacker == mc->thePlayer;
    if (s_isHost)
    {
        if (target == 0 || !linkActive(target))
            return;
        Writer w(s_link[target].out, MHurt);
        w.u8(static_cast<std::uint32_t>(dmg));
        w.u8(byMe ? 0u : 255u);
        w.finish();
    }
    else if (byMe && linkActive(0))
    {
        Writer w(s_link[0].out, MPvp);
        w.u8(static_cast<std::uint32_t>(target));
        w.u8(static_cast<std::uint32_t>(dmg));
        w.finish();
    }
}

void resetLink(int peer)
{
    Link &l = s_link[peer];
    l = Link();
}

void resetSession(const char *why)
{
    bool any = false;
    for (const Link &l : s_link)
        any = any || l.phase != Phase::Idle;
    if (any)
        MC_LOG_WARN("lan", "sync: session ends (%s) blocks out=%u in=%u edits in=%u pending=%u\n", why, s_statBlocksOut,
            s_statBlocksIn, s_statEditsIn, static_cast<unsigned>(s_pending.size()));
    removeAllBodies();
    detachWatcher();
    s_pending.clear();
    s_editSync.clear();
    s_chatOut.clear();
    DsiLanEntities::guestReset();
    g_dsiLanBodyHurt = nullptr;
    for (SkinSlot &sl : s_skin)
    {
        sl.custom = sl.complete = false;
        sl.hash = 0;
        sl.received = 0;
        sl.path.clear();
        std::vector<std::uint8_t>().swap(sl.data);
    }
    s_ownSkinReady = false;
    for (int i = 0; i < kPeers; ++i)
    {
        DsiLanEntities::hostForget(i);
        resetLink(i);
    }
    for (Remote &r : s_remote)
        r = Remote();
    s_arriving = false;
}

// ---------------------------------------------------------------- sending

void writePlayerMsg(std::vector<std::uint8_t> &out, int id, int dim, std::int32_t x, std::int32_t y, std::int32_t z, int yaw,
    int pitch, int flags, int heldId, int heldDamage)
{
    Writer w(out, MPlayer);
    w.u8(static_cast<std::uint32_t>(id));
    w.u8(static_cast<std::uint32_t>(dim + 128));
    w.i32(x);
    w.i32(y);
    w.i32(z);
    w.u8(static_cast<std::uint32_t>(yaw));
    w.u8(static_cast<std::uint32_t>(pitch));
    w.u8(static_cast<std::uint32_t>(flags));
    w.u16(static_cast<std::uint32_t>(heldId));
    w.u16(static_cast<std::uint32_t>(heldDamage));
    w.finish();
}

// The nickname set in the console's own settings (plain ASCII only).
std::string consoleNickname()
{
    std::string nick;
    for (int i = 0; i < PersonalData->nameLen && i < 10; ++i)
    {
        const unsigned c = PersonalData->name[i];
        if (c >= 32 && c < 127)
            nick.push_back(static_cast<char>(c));
    }
    return nick;
}

void sendHello(Minecraft *mc)
{
    s_myName = consoleNickname();
    if (s_myName.empty())
        s_myName = (mc != nullptr && mc->session != nullptr && !mc->session->username.empty()) ? mc->session->username : "Player";
    Writer w(s_link[0].out, MHello);
    w.u8(kVersion);
    w.str(s_myName);
    w.finish();
}

void sendWelcome(Minecraft *mc, int peer)
{
    World *world = mc->theWorld;
    WorldInfo *info = world->getWorldInfo();
    int typeIndex = 0;
    for (int i = 0; i < WorldType::WORLD_TYPE_COUNT; ++i)
        if (WorldType::worldTypes[i] != nullptr && WorldType::worldTypes[i] == info->getTerrainType())
            typeIndex = i;
    EntityPlayerSP *p = mc->thePlayer;
    s_myName = p->username.empty() ? "Host" : p->username;
    Writer w(s_link[peer].out, MWelcome);
    w.u8(kVersion);
    w.i64(info->getSeed());
    w.u8(static_cast<std::uint32_t>(info->getGameType()));
    // Bits 8/16: the overworld generator (WorldGenProfile), so the guest builds
    // the host's terrain with the same one. An older host leaves them 0, the
    // simplified generator as it was.
    const int terrainGen = info->getTerrainGenerator();
    w.u8((info->isMapFeaturesEnabled() ? 1 : 0) | (info->isHardcoreModeEnabled() ? 2 : 0) | (info->isLimitedWorld() ? 4 : 0) |
         (terrainGen == 1 ? 8 : 0) | (terrainGen == 2 ? 16 : 0) | (terrainGen == 3 ? 24 : 0));
    w.u8(static_cast<std::uint32_t>(typeIndex));
    w.u8(static_cast<std::uint32_t>(dimensionOf(world) + 128));
    w.i64(world->getWorldTime());
    w.i32(toFixed(p->posX));
    w.i32(toFixed(p->boundingBox->minY));
    w.i32(toFixed(p->posZ));
    w.u8(static_cast<std::uint32_t>(toAngle(p->rotationYaw)));
    w.u8(static_cast<std::uint32_t>(toAngle(p->rotationPitch)));
    w.u8(static_cast<std::uint32_t>(peer));
    w.str(s_myName);
    w.finish();
}

void sendPlayerState(Minecraft *mc, bool force)
{
    EntityPlayerSP *p = mc->thePlayer;
    if (p == nullptr)
        return;
    bool roomSomewhere = false;
    for (int i = firstPeer(); i < kPeers; ++i)
        roomSomewhere = roomSomewhere || (linkActive(i) && canQueue(s_link[i]));
    if (!roomSomewhere)
        return;
    if (p->swingProgressInt > 0 && !s_swingSeen)
        s_swingToSend = true;
    s_swingSeen = p->swingProgressInt > 0;

    const std::int32_t x = toFixed(p->posX), y = toFixed(p->boundingBox->minY), z = toFixed(p->posZ);
    const int yaw = toAngle(p->rotationYaw), pitch = toAngle(p->rotationPitch);
    ItemStack *held = p->inventory != nullptr ? p->inventory->getCurrentItem() : nullptr;
    const int heldId = held != nullptr ? held->itemID : 0;
    const int heldDamage = held != nullptr ? held->getItemDamage() : 0;
    int flags = p->isSneaking() ? 1 : 0;
    if (s_swingToSend)
        flags |= 2;
    const int heldKey = heldId * 4096 + (heldDamage & 0xFFF);

    const bool changed = x != s_lastX || y != s_lastY || z != s_lastZ || yaw != s_lastYaw || pitch != s_lastPitch ||
                         (flags & 1) != (s_lastFlags & 1) || heldKey != s_lastHeld || (flags & 2) != 0;
    if (!changed && !force)
        return;
    s_lastX = x; s_lastY = y; s_lastZ = z; s_lastYaw = yaw; s_lastPitch = pitch; s_lastFlags = flags; s_lastHeld = heldKey;
    s_swingToSend = false;

    std::vector<std::uint8_t> msg;
    writePlayerMsg(msg, s_myId, dimensionOf(mc->theWorld), x, y, z, yaw, pitch, flags, heldId, heldDamage);
    queuePlayer(msg, s_myId, -1);
    s_sinceState = 0;
}

void sendDirtyBlocks(Minecraft *mc)
{
    World *world = mc->theWorld;
    std::vector<std::uint64_t> &dirty = s_watcher.dirty;
    if (dirty.empty())
        return;
    std::sort(dirty.begin(), dirty.end());
    dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());

    const int dim = dimensionOf(world);
    std::size_t taken = 0;
    std::vector<std::uint8_t> msg;
    while (taken < dirty.size())
    {
        msg.clear();
        std::vector<std::uint64_t> batch;
        while (taken < dirty.size() && static_cast<int>(batch.size()) < kMaxBlocksPerMessage)
        {
            const std::uint64_t key = dirty[taken++];
            int x, y, z;
            unpackPos(key, x, y, z);
            if (!chunkPopulated(world, x >> 4, z >> 4))
                continue; // still being generated: part of the terrain, not an edit
            batch.push_back(key);
        }
        if (batch.empty())
            continue;
        Writer w(msg, MBlocks);
        w.u8(static_cast<std::uint32_t>(dim + 128));
        w.u8(static_cast<std::uint32_t>(batch.size()));
        for (std::uint64_t key : batch)
        {
            int x, y, z;
            unpackPos(key, x, y, z);
            w.i32(x);
            w.i32(z);
            w.u8(static_cast<std::uint32_t>(y));
            w.u8(static_cast<std::uint32_t>(world->getBlockId(x, y, z)));
            w.u8(static_cast<std::uint32_t>(world->getBlockMetadata(x, y, z)));
            ++s_statBlocksOut;
        }
        w.finish();
        broadcast(msg, -1, true);
    }
    dirty.clear();
}

// Host: streams the edits of the chunks a guest asked about, a few per tick.
void pumpEditJobs(Minecraft *mc)
{
    World *world = mc->theWorld;
    const int dim = dimensionOf(world);
    std::vector<std::uint8_t> msg;
    for (int peer = 1; peer < kPeers; ++peer)
    {
        Link &l = s_link[peer];
        if (l.phase != Phase::Active)
            continue;
        int budget = 3; // messages per tick per guest
        while (!l.jobs.empty() && budget > 0 && canQueue(l))
        {
            Link::Job &job = l.jobs.front();
            const bool available = chunkPopulated(world, job.cx, job.cz);
            Chunk *chunk = available ? world->getChunkFromChunkCoords(job.cx, job.cz) : nullptr;
            if (chunk == nullptr || !chunk->hasEdits())
            {
                Writer w(l.out, MChunkDone);
                w.i32(job.cx);
                w.i32(job.cz);
                w.u8(available ? 1 : 0);
                w.finish();
                l.jobs.pop_front();
                continue;
            }
            msg.clear();
            Writer w(msg, MBlocks);
            w.u8(static_cast<std::uint32_t>(dim + 128));
            const std::size_t countAt = msg.size();
            w.u8(0);
            int count = 0;
            while (job.bit < 32768 && count < kMaxBlocksPerMessage)
            {
                if ((job.bit & 7) == 0 && chunk->editByte(job.bit >> 3) == 0)
                {
                    job.bit += 8;
                    continue;
                }
                const unsigned bit = job.bit++;
                if ((chunk->editByte(bit >> 3) & (1u << (bit & 7u))) == 0)
                    continue;
                const int x = job.cx * 16 + static_cast<int>(bit & 15u);
                const int z = job.cz * 16 + static_cast<int>((bit >> 4) & 15u);
                const int y = static_cast<int>(bit >> 8);
                w.i32(x);
                w.i32(z);
                w.u8(static_cast<std::uint32_t>(y));
                w.u8(static_cast<std::uint32_t>(world->getBlockId(x, y, z)));
                w.u8(static_cast<std::uint32_t>(world->getBlockMetadata(x, y, z)));
                ++count;
            }
            msg[countAt] = static_cast<std::uint8_t>(count);
            w.finish();
            if (count > 0)
            {
                l.out.insert(l.out.end(), msg.begin(), msg.end());
                s_statEditsSent += static_cast<unsigned>(count);
            }
            --budget;
            if (job.bit >= 32768)
            {
                Writer d(l.out, MChunkDone);
                d.i32(job.cx);
                d.i32(job.cz);
                d.u8(1);
                d.finish();
                l.jobs.pop_front();
            }
        }
    }
}

// Guest: asks the host about the built-before state of the chunks around it as
// they become available here.
void requestEdits(Minecraft *mc)
{
    if (s_isHost || !linkActive(0) || !canQueue(s_link[0]) || mc->thePlayer == nullptr)
        return;
    World *world = mc->theWorld;
    const int pcx = MathHelper::floor_double(mc->thePlayer->posX) >> 4;
    const int pcz = MathHelper::floor_double(mc->thePlayer->posZ) >> 4;
    if (s_editSync.size() > 1500)
        s_editSync.clear();
    int sent = 0;
    for (int ring = 0; ring <= kEditRadius && sent < 2; ++ring)
        for (int dx = -ring; dx <= ring && sent < 2; ++dx)
            for (int dz = -ring; dz <= ring && sent < 2; ++dz)
            {
                if ((dx < 0 ? -dx : dx) != ring && (dz < 0 ? -dz : dz) != ring)
                    continue;
                const int cx = pcx + dx, cz = pcz + dz;
                EditSync &st = s_editSync[chunkKey(cx, cz)];
                if (st.state == 2 || st.state == 1 || static_cast<unsigned>(s_tick) < st.nextTick)
                    continue;
                if (!chunkPopulated(world, cx, cz))
                    continue;
                Writer w(s_link[0].out, MChunkReq);
                w.i32(cx);
                w.i32(cz);
                w.finish();
                st.state = 1;
                ++sent;
            }
}

// --------------------------------------------------------------- receiving

void applyBlock(World *world, int x, int y, int z, int id, int meta)
{
    if (y < 0 || y > 127)
        return;
    s_applying = true;
    world->setBlockAndMetadataWithNotify(x, y, z, id, meta);
    s_applying = false;
    ++s_statBlocksIn;
}

void sweepPending(World *world)
{
    if (s_pending.empty())
        return;
    int budget = 48; // a few entries per tick, not the whole table
    for (auto it = s_pending.begin(); it != s_pending.end() && budget > 0;)
    {
        int x, y, z;
        unpackPos(it->first, x, y, z);
        --budget;
        if (chunkPopulated(world, x >> 4, z >> 4))
        {
            applyBlock(world, x, y, z, it->second >> 8, it->second & 0xFF);
            it = s_pending.erase(it);
        }
        else
            ++it;
    }
}

void handleBlocks(Reader &r, World *world)
{
    const int dim = static_cast<int>(r.u8()) - 128;
    const int count = static_cast<int>(r.u8());
    for (int i = 0; i < count && r.ok; ++i)
    {
        const int x = r.i32();
        const int z = r.i32();
        const int y = static_cast<int>(r.u8());
        const int id = static_cast<int>(r.u8());
        const int meta = static_cast<int>(r.u8());
        if (!r.ok || world == nullptr || dim != dimensionOf(world))
            continue;
        if (chunkPopulated(world, x >> 4, z >> 4))
        {
            s_pending.erase(packPos(x, y, z));
            applyBlock(world, x, y, z, id, meta);
        }
        else if (s_pending.size() < kMaxPending)
        {
            s_pending[packPos(x, y, z)] = static_cast<std::uint16_t>((id << 8) | (meta & 0xFF));
            ++s_statBlocksPending;
        }
    }
}

void relayRaw(std::uint8_t type, const std::uint8_t *payload, std::size_t n, int except, bool essential)
{
    std::vector<std::uint8_t> msg;
    Writer w(msg, type);
    w.raw(payload, n);
    w.finish();
    broadcast(msg, except, essential);
}

void announceJoin(int newPeer)
{
    // Tell the newcomer who is here, and everybody else about the newcomer.
    for (int id = 0; id < kMaxPlayers; ++id)
    {
        if (id == newPeer)
            continue;
        const bool present = id == 0 || linkActive(id);
        if (!present)
            continue;
        Writer w(s_link[newPeer].out, MJoin);
        w.u8(static_cast<std::uint32_t>(id));
        w.str(id == 0 ? s_myName : s_link[id].name);
        w.finish();
    }
    std::vector<std::uint8_t> msg;
    Writer w(msg, MJoin);
    w.u8(static_cast<std::uint32_t>(newPeer));
    w.str(s_link[newPeer].name);
    w.finish();
    broadcast(msg, newPeer, true);
}

void handleMessage(Minecraft *mc, int peer, std::uint8_t type, Reader &r)
{
    Link &l = s_link[peer];
    switch (type)
    {
    case MHello:
        if (l.phase == Phase::HostAwaitHello && mc->theWorld != nullptr && mc->thePlayer != nullptr)
        {
            const int version = static_cast<int>(r.u8());
            l.name = r.str();
            if (version != kVersion)
            {
                MC_LOG_WARN("lan", "sync: guest %d speaks protocol %d, expected %d\n", peer, version, kVersion);
                l.bye = true;
                l.reason = "Different game versions";
                return;
            }
            sendWelcome(mc, peer);
            l.phase = Phase::HostAwaitReady;
            MC_LOG_WARN("lan", "sync: '%s' (id %d) said hello, world described\n", l.name.c_str(), peer);
        }
        return;
    case MWelcome:
        if (l.phase == Phase::GuestAwaitWelcome)
        {
            const int version = static_cast<int>(r.u8());
            s_welcome.seed = r.i64();
            s_welcome.gameType = static_cast<int>(r.u8());
            const int bits = static_cast<int>(r.u8());
            s_welcome.mapFeatures = (bits & 1) != 0;
            s_welcome.hardcore = (bits & 2) != 0;
            s_welcome.limited = (bits & 4) != 0;
            // 8 + 16 together: Beta 1.7.3 (3).
            s_welcome.terrainGenerator = (bits & 24) == 24 ? 3 : ((bits & 8) != 0 ? 1 : ((bits & 16) != 0 ? 2 : 0));
            s_welcome.worldTypeIndex = static_cast<int>(r.u8());
            s_welcome.dim = static_cast<int>(r.u8()) - 128;
            s_welcome.time = r.i64();
            s_welcome.x = r.i32();
            s_welcome.y = r.i32();
            s_welcome.z = r.i32();
            s_welcome.yaw = static_cast<int>(r.u8());
            s_welcome.pitch = static_cast<int>(r.u8());
            s_welcome.yourId = static_cast<int>(r.u8());
            s_welcome.hostName = r.str();
            if (!r.ok || version != kVersion || s_welcome.yourId < 1 || s_welcome.yourId >= kMaxPlayers)
            {
                l.bye = true;
                l.reason = "Different game versions";
                return;
            }
#if defined(DSI_NTR_BUILD)
            if (s_welcome.terrainGenerator == 1 || s_welcome.terrainGenerator == 3)
            {
                MC_LOG_WARN("lan", "sync: '%s' hosts a Java terrain world; this DS cannot build it\n",
                    s_welcome.hostName.c_str());
                l.bye = true;
                l.reason = "Java world: a DS can't join (DSi only)";
                return;
            }
#endif
#if !defined(DSI_BETA_TERRAIN)
            if (s_welcome.terrainGenerator == 3)
            {
                l.bye = true;
                l.reason = "Beta 1.7.3 world: needs the Beta ROM";
                return;
            }
#endif
            s_myId = s_welcome.yourId;
            l.name = s_welcome.hostName;
            s_remote[0].known = true;
            s_remote[0].name = s_welcome.hostName;
            l.phase = Phase::GuestWelcomed;
            MC_LOG_WARN("lan", "sync: welcome from '%s' (seed %d, type %d, limited %d, you are #%d)\n", l.name.c_str(),
                static_cast<int>(s_welcome.seed), s_welcome.worldTypeIndex, s_welcome.limited ? 1 : 0, s_myId);
        }
        return;
    case MReady:
        if (l.phase == Phase::HostAwaitReady)
        {
            l.phase = Phase::Active;
            s_remote[peer].known = true;
            s_remote[peer].name = l.name;
            s_lastFlags = -1;
            s_sinceTime = 100000; // send the time at once
            announceJoin(peer);
            g_dsiLanBodyHurt = bodyHurt;
            // Skins: the host's own and everybody's already here go to the newcomer.
            prepareOwnSkin();
            queueSkinTo(peer, 0);
            for (int other = 1; other < kPeers; ++other)
                if (other != peer && linkActive(other))
                    queueSkinTo(peer, other);
            say(mc, l.name + " joined the game");
            MC_LOG_WARN("lan", "sync: '%s' (id %d) is in\n", l.name.c_str(), peer);
        }
        return;
    default:
        break;
    }

    if (l.phase != Phase::Active)
        return;

    switch (type)
    {
    case MPlayer:
    {
        const int sender = static_cast<int>(r.u8());
        const int id = s_isHost ? peer : sender; // a guest cannot speak for another
        RemoteState n;
        n.dim = static_cast<int>(r.u8()) - 128;
        n.x = r.i32();
        n.y = r.i32();
        n.z = r.i32();
        n.yaw = static_cast<int>(r.u8());
        n.pitch = static_cast<int>(r.u8());
        n.flags = static_cast<int>(r.u8());
        n.heldId = static_cast<int>(r.u16());
        n.heldDamage = static_cast<int>(r.u16());
        if (!r.ok || id < 0 || id >= kMaxPlayers || id == s_myId)
            return;
        Remote &rem = s_remote[id];
        n.valid = true;
        n.dirty = true;
        n.swingPending = rem.rs.swingPending || (n.flags & 2) != 0;
        rem.rs = n;
        rem.known = true;
        if (s_isHost)
        {
            std::vector<std::uint8_t> msg;
            writePlayerMsg(msg, id, n.dim, n.x, n.y, n.z, n.yaw, n.pitch, n.flags, n.heldId, n.heldDamage);
            queuePlayer(msg, id, peer);
        }
        return;
    }
    case MBlocks:
        if (s_isHost)
            relayRaw(MBlocks, r.p, r.n, peer, true);
        handleBlocks(r, mc->theWorld);
        return;
    case MChat:
    {
        const std::string text = r.str();
        if (!r.ok)
            return;
        say(mc, text);
        if (s_isHost)
            relayRaw(MChat, r.p, r.n, peer, false);
        return;
    }
    case MTime:
    {
        const std::int64_t t = r.i64();
        if (r.ok && !s_isHost && mc->theWorld != nullptr)
        {
            const std::int64_t d = t - mc->theWorld->getWorldTime();
            if (d > 100 || d < -100)
                mc->theWorld->setWorldTime(t);
        }
        return;
    }
    case MJoin:
        if (!s_isHost)
        {
            const int id = static_cast<int>(r.u8());
            const std::string name = r.str();
            if (r.ok && id >= 0 && id < kMaxPlayers && id != s_myId)
            {
                s_remote[id].known = true;
                s_remote[id].name = name;
                if (id != 0)
                    say(mc, name + " joined the game");
            }
        }
        return;
    case MLeave:
        if (!s_isHost)
        {
            const int id = static_cast<int>(r.u8());
            if (r.ok && id > 0 && id < kMaxPlayers && id != s_myId)
            {
                say(mc, s_remote[id].name + " left the game");
                removeBody(s_remote[id]);
                s_remote[id] = Remote();
            }
        }
        return;
    case MChunkReq:
        if (s_isHost)
        {
            const int cx = r.i32();
            const int cz = r.i32();
            if (r.ok && l.jobs.size() < 64)
                l.jobs.push_back(Link::Job{cx, cz, 0});
        }
        return;
    case MChunkDone:
        if (!s_isHost)
        {
            const int cx = r.i32();
            const int cz = r.i32();
            const int status = static_cast<int>(r.u8());
            if (!r.ok)
                return;
            EditSync &st = s_editSync[chunkKey(cx, cz)];
            if (status == 1)
                st.state = 2;
            else
            {
                st.state = 0;
                st.nextTick = static_cast<unsigned>(s_tick) + 300; // the host has not got it loaded: ask again later
                if (++st.tries >= 10)
                    st.state = 2;
            }
        }
        return;
    case MSync:
    case MEntSpawn:
    case MEntMove:
    case MEntGone:
    case MEntStatus:
        if (!s_isHost)
            DsiLanEntities::guestHandle(mc, type, r);
        return;
    case MHurt:
        if (!s_isHost)
        {
            const int damage = static_cast<int>(r.u8());
            const int attacker = static_cast<int>(r.u8());
            if (r.ok && damage > 0 && mc->thePlayer != nullptr)
            {
                // A player's hit pushes us away from that player's body.
                if (attacker < kMaxPlayers && attacker != s_myId && remoteAlive(s_remote[attacker]))
                    mc->thePlayer->attackEntityFrom(DamageSource::causePlayerDamage(s_remote[attacker].ent), damage);
                else
                    mc->thePlayer->attackEntityFrom(DamageSource::generic, damage);
            }
        }
        return;
    case MPvp:
        if (s_isHost)
        {
            const int target = static_cast<int>(r.u8());
            const int damage = static_cast<int>(r.u8());
            if (!r.ok || target < 0 || target >= kMaxPlayers || target == peer || damage <= 0 || damage > 60)
                return;
            if (target == 0)
            {
                if (mc->thePlayer != nullptr)
                {
                    if (remoteAlive(s_remote[peer]))
                        mc->thePlayer->attackEntityFrom(DamageSource::causePlayerDamage(s_remote[peer].ent), damage);
                    else
                        mc->thePlayer->attackEntityFrom(DamageSource::generic, damage);
                }
            }
            else if (linkActive(target))
            {
                Writer w(s_link[target].out, MHurt);
                w.u8(static_cast<std::uint32_t>(damage));
                w.u8(static_cast<std::uint32_t>(peer));
                w.finish();
            }
        }
        return;
    case MSkin:
    {
        const int sender = static_cast<int>(r.u8());
        const int flags = static_cast<int>(r.u8());
        const unsigned hash = static_cast<unsigned>(r.i32());
        const int off = static_cast<int>(r.u16());
        const int len = static_cast<int>(r.u8());
        const int id = s_isHost ? peer : sender;
        if (!r.ok || id < 0 || id >= kMaxPlayers || id == s_myId)
            return;
        SkinSlot &sl = s_skin[id];
        if ((flags & 1) == 0)
        {
            sl.custom = false;
            sl.complete = true;
            sl.hash = hash;
            sl.path.clear();
            s_remote[id].skinApplied = false;
        }
        else
        {
            if (len <= 0 || off < 0 || off + len > static_cast<int>(SkinManager::kNetworkSkinBytes) ||
                r.pos + static_cast<std::size_t>(len) > r.n)
                return;
            if (sl.complete && sl.custom && sl.hash == hash)
                return; // already have this one
            if (!sl.custom || sl.hash != hash || off == 0)
            {
                sl.custom = true;
                sl.complete = false;
                sl.hash = hash;
                sl.received = 0;
            }
            if (off != sl.received)
                return; // out of step: wait for the piece that starts at 0
            if (sl.data.size() != SkinManager::kNetworkSkinBytes)
                sl.data.assign(SkinManager::kNetworkSkinBytes, 0);
            std::memcpy(sl.data.data() + off, r.p + r.pos, static_cast<std::size_t>(len));
            sl.received += len;
            if (sl.received < static_cast<int>(SkinManager::kNetworkSkinBytes))
                return;
            sl.complete = true;
            sl.path = SkinManager::installNetworkSkin(sl.data.data(), SkinManager::kNetworkSkinBytes, hash);
            s_remote[id].skinApplied = false;
            MC_LOG_WARN("lan", "sync: skin of player %d received (%s)\n", id, sl.path.empty() ? "not saved" : sl.path.c_str());
        }
        if (s_isHost)
            for (int other = 1; other < kPeers; ++other)
                if (other != peer && linkActive(other))
                    queueSkinTo(other, id);
        return;
    }
    case MAttack:
    case MPickup:
    case MDrop:
    case MEntAsk:
        if (s_isHost)
        {
            Remote &rem = s_remote[peer];
            EntityOtherPlayerMP *body = remoteAlive(rem) ? rem.ent : nullptr;
            const bool pos = rem.rs.valid && rem.rs.dim == dimensionOf(mc->theWorld);
            DsiLanEntities::hostHandle(mc, peer, type, r, body, pos ? rem.rs.x / 32.0 : 0.0, pos ? rem.rs.z / 32.0 : 0.0);
        }
        return;
    case MBye:
        l.bye = true;
        l.reason = s_isHost ? "Guest left" : "The host closed the room";
        return;
    default:
        return; // MKeep and anything newer
    }
}

void receive(Minecraft *mc, int peer)
{
    Link &l = s_link[peer];
    std::uint8_t tmp[1024];
    for (int i = 0; i < 6; ++i)
    {
        const std::size_t n = DsiLocalLink::streamRead(peer, tmp, sizeof(tmp));
        if (n == 0)
            break;
        l.in.insert(l.in.end(), tmp, tmp + n);
    }
    if (l.in.size() > kInHardLimit)
    {
        l.in.clear();
        l.bye = true;
        l.reason = "Link overflow";
        return;
    }
    std::size_t off = 0;
    int handled = 0;
    while (l.in.size() - off >= 3 && handled < 64)
    {
        const std::size_t len = l.in[off] | (static_cast<std::size_t>(l.in[off + 1]) << 8);
        if (len < 1 || len > 4000)
        {
            l.in.clear();
            l.bye = true;
            l.reason = "Protocol error";
            return;
        }
        if (l.in.size() - off < 2 + len)
            break;
        Reader r(l.in.data() + off + 3, len - 1);
        handleMessage(mc, peer, l.in[off + 2], r);
        off += 2 + len;
        ++handled;
        if (s_link[peer].phase == Phase::Idle)
            return; // the handler ended this link
    }
    if (off > 0)
        l.in.erase(l.in.begin(), l.in.begin() + static_cast<std::ptrdiff_t>(off));
}

// ----------------------------------------------------------- remote players

void updateRemote(Minecraft *mc, int id)
{
    World *world = mc->theWorld;
    Remote &rem = s_remote[id];
    RemoteState &rs = rem.rs;
    if (!rem.known || !rs.valid || rs.dim != dimensionOf(world))
    {
        removeBody(rem);
        return;
    }
    const double x = rs.x / 32.0, y = rs.y / 32.0, z = rs.z / 32.0;
    const int cx = MathHelper::floor_double(x) >> 4, cz = MathHelper::floor_double(z) >> 4;

    if (!remoteAlive(rem))
    {
        rem.ent = nullptr;
        rem.entWorld = nullptr;
        if (!chunkTerrainReady(world, cx, cz))
            return; // out of this console's loaded area: nothing to draw yet
        rem.ent = new EntityOtherPlayerMP(world, rem.name);
        rem.ent->setPositionAndRotation(x, y + 0.1, z, fromAngle(rs.yaw), fromAngle(rs.pitch));
        rem.entWorld = world;
        world->spawnEntityInWorld(rem.ent);
        rs.dirty = true;
        rem.heldShown = -1;
        rem.skinApplied = false;
    }
    else if (!chunkTerrainReady(world, cx, cz))
    {
        // It walked out of what is loaded here: take it out before its chunk goes.
        removeBody(rem);
        return;
    }

    if (!rem.skinApplied && s_skin[id].complete)
    {
        rem.skinApplied = true;
        if (s_skin[id].custom && !s_skin[id].path.empty())
        {
            rem.ent->setSkinTexture(s_skin[id].path); // the same way the local player wears a custom skin
            rem.ent->skinUrl = "";
        }
    }

    if (rs.dirty)
    {
        rs.dirty = false;
        rem.ent->setPositionAndRotation2(x, y, z, fromAngle(rs.yaw), fromAngle(rs.pitch), 3);
        rem.ent->setSneaking((rs.flags & 1) != 0);
        const int heldKey = rs.heldId * 4096 + (rs.heldDamage & 0xFFF);
        if (heldKey != rem.heldShown)
        {
            rem.heldShown = heldKey;
            rem.ent->inventory->currentItem = 0;
            rem.ent->inventory->setInventorySlotContents(
                0, rs.heldId > 0 ? new ItemStack(rs.heldId, 1, rs.heldDamage) : nullptr);
        }
        if (rs.swingPending)
        {
            rs.swingPending = false;
            rem.ent->swingItem();
        }
    }
}

// ------------------------------------------------------------------ guest

void arrivalTick(Minecraft *mc)
{
    World *world = mc->theWorld;
    EntityPlayerSP *p = mc->thePlayer;
    if (p == nullptr)
        return;
    double x = s_welcome.x / 32.0, y = s_welcome.y / 32.0, z = s_welcome.z / 32.0;
    int cx = MathHelper::floor_double(x) >> 4, cz = MathHelper::floor_double(z) >> 4;
    ++s_arriveTicks;
    // A host far from the world spawn: the guest's own copy of that area is not
    // generated (the chunk window was set up at the spawn), so it sat frozen on
    // the loading terrain. Arrive at the spawn chunks instead.
    if (world != nullptr)
    {
        const ChunkCoordinates spawn = world->getSpawnPoint();
        const int scx = spawn.x >> 4, scz = spawn.z >> 4;
        const int far = (std::abs(cx - scx) > 8) || (std::abs(cz - scz) > 8);
        if (far)
        {
            cx = scx;
            cz = scz;
            x = spawn.x + 0.5;
            z = spawn.z + 0.5;
            if (chunkTerrainReady(world, cx, cz))
                y = static_cast<double>(world->getTopSolidOrLiquidBlock(spawn.x, spawn.z));
            else
                y = p->posY - static_cast<double>(p->yOffset) - 0.2;
        }
    }
    // y is the host's feet (boundingBox.minY); a player's posY is its eyes,
    // yOffset above them -- set as posY, the guest arrived ~1.6 blocks into
    // the ground and had to jump out of a hole (log 55ef4fc6).
    p->setPositionAndRotation(x, y + static_cast<double>(p->yOffset) + 0.2, z, fromAngle(s_welcome.yaw), fromAngle(s_welcome.pitch));
    p->motionX = p->motionY = p->motionZ = 0.0;
    // 200 ticks (10 s) at most: past that the guest is let go wherever it
    // stands rather than held in place (it was 60 s).
    if (chunkTerrainReady(world, cx, cz) || s_arriveTicks > 200)
    {
        s_arriving = false;
        MC_LOG_WARN("lan", "sync: arrived at the host after %d ticks\n", s_arriveTicks);
    }
}

void activeTick(Minecraft *mc)
{
    World *world = mc->theWorld;
    if (world == nullptr || mc->thePlayer == nullptr)
        return;
    ++s_tick;

    if (world != s_watched)
    {
        detachWatcher();
        world->addWorldAccess(&s_watcher);
        s_watched = world;
        s_recording = true;
        s_pending.clear();
        s_editSync.clear();
        removeAllBodies();
    }

    if (s_arriving)
        arrivalTick(mc);

    if (++s_sinceState >= 1)
        sendPlayerState(mc, s_sinceState >= 40);
    sendDirtyBlocks(mc);
    sweepPending(world);
    if (s_isHost)
        pumpEditJobs(mc);
    else if (!s_arriving)
        requestEdits(mc);
    pumpSkins();

    if (!s_chatOut.empty())
    {
        for (const std::string &line : s_chatOut)
        {
            std::vector<std::uint8_t> msg;
            Writer w(msg, MChat);
            w.str(line);
            w.finish();
            broadcast(msg, -1, true);
        }
        s_chatOut.clear();
    }

    if (s_isHost && ++s_sinceTime >= 200)
    {
        s_sinceTime = 0;
        std::vector<std::uint8_t> msg;
        Writer w(msg, MTime);
        w.i64(world->getWorldTime());
        w.finish();
        broadcast(msg, -1, false);
    }
    for (int i = firstPeer(); i < kPeers; ++i)
    {
        Link &l = s_link[i];
        if (l.phase == Phase::Active && ++l.sinceKeep >= 60 && canQueue(l))
        {
            l.sinceKeep = 0;
            Writer w(l.out, MKeep);
            w.finish();
        }
    }

    if (s_isHost)
    {
        EntityPlayerSP *me = mc->thePlayer;
        for (int peer = 1; peer < kPeers; ++peer)
        {
            if (!linkActive(peer))
                continue;
            const Remote &rem = s_remote[peer];
            const bool ok = rem.rs.valid && rem.rs.dim == dimensionOf(world);
            const double gx = rem.rs.x / 32.0, gz = rem.rs.z / 32.0;
            const double dx = gx - me->posX, dz = gz - me->posZ;
            const bool nearHost = ok && dx * dx + dz * dz <= 96.0 * 96.0;
            DsiLanEntities::hostTick(mc, peer, ok, gx, gz, nearHost, canQueueOpt(s_link[peer]), s_link[peer].opt, s_tick);
        }
    }
    else
    {
        DsiLanEntities::guestTick(mc);
        DsiLanEntities::guestTakeOutbox(s_link[0].out);
    }

    for (int id = 0; id < kMaxPlayers; ++id)
        if (id != s_myId)
            updateRemote(mc, id);

    if ((s_tick % 600) == 0)
    {
        unsigned dropped = 0;
        for (const Link &l : s_link)
            dropped += l.dropped;
        MC_LOG_INFO("lan", "sync: blocks out=%u in=%u queued-for-later=%u pending=%u edits-sent=%u players=%d dropped=%u\n",
            s_statBlocksOut, s_statBlocksIn, s_statBlocksPending, static_cast<unsigned>(s_pending.size()),
            s_statEditsSent, DsiLanSync::playersInSession(), dropped);
    }
}

void leaveToMenu(Minecraft *mc, const char *reason)
{
    MC_LOG_WARN("lan", "sync: leaving to the menu (%s)\n", reason);
    std::string text = reason != nullptr ? reason : "Connection lost";
    if (mc->theWorld != nullptr)
        mc->changeWorld1(nullptr); // the world hook ends the session and the link
    else
    {
        resetSession("no world");
        DsiLocalLink::stop();
    }
    mc->displayGuiScreen(new GuiDisconnected(text, "Back to the menu"));
}

// Host: a guest is gone.
void endGuest(Minecraft *mc, int peer, const char *why)
{
    Link &l = s_link[peer];
    const bool wasIn = l.phase == Phase::Active;
    const std::string name = l.name;
    MC_LOG_WARN("lan", "sync: guest %d '%s' ends (%s)\n", peer, name.c_str(), why);
    removeBody(s_remote[peer]);
    s_remote[peer] = Remote();
    DsiLanEntities::hostForget(peer);
    resetLink(peer);
    if (wasIn)
    {
        std::vector<std::uint8_t> msg;
        Writer w(msg, MLeave);
        w.u8(static_cast<std::uint32_t>(peer));
        w.finish();
        broadcast(msg, peer, true);
        say(mc, name + " left the game");
    }
}

} // namespace

// ----------------------------------------------------------------- public

void DsiLanSync::tick(Minecraft *mc)
{
    MC_ACTIVITY("LAN: syncing");
    s_liveWorld = mc != nullptr ? mc->theWorld : nullptr;
    s_isHost = DsiLocalLink::isHost();

    const bool linkState = DsiLocalLink::active() &&
                           (s_isHost ? DsiLocalLink::state() == DsiLocalLink::Hosting
                                     : DsiLocalLink::state() == DsiLocalLink::Connected);
    if (!linkState || mc == nullptr)
    {
        bool any = false;
        for (const Link &l : s_link)
            any = any || l.phase != Phase::Idle;
        if (any)
        {
            const bool guestInWorld = !s_isHost && s_link[0].phase == Phase::Active && mc != nullptr && mc->theWorld != nullptr;
            resetSession("link down");
            if (guestInWorld)
                leaveToMenu(mc, "Connection to the host lost");
        }
        return;
    }

    bool anyActive = false;
    for (int peer = firstPeer(); peer < kPeers; ++peer)
    {
        Link &l = s_link[peer];
        if (!DsiLocalLink::streamReady(peer))
        {
            if (l.phase != Phase::Idle)
            {
                if (s_isHost)
                    endGuest(mc, peer, "link down");
                else
                {
                    const bool guestInWorld = l.phase == Phase::Active && mc->theWorld != nullptr;
                    resetSession("link down");
                    if (guestInWorld)
                        leaveToMenu(mc, "Connection to the host lost");
                    return;
                }
            }
            continue;
        }
        if (l.phase != Phase::Idle && l.generation != DsiLocalLink::peerGeneration(peer))
        {
            if (s_isHost)
                endGuest(mc, peer, "new peer");
            else
                resetSession("new peer");
        }
        if (l.phase == Phase::Idle)
        {
            if (s_isHost)
            {
                if (mc->theWorld == nullptr || mc->thePlayer == nullptr)
                    continue;
                l.phase = Phase::HostAwaitHello;
            }
            else
            {
                resetLink(0);
                s_link[0].phase = Phase::GuestAwaitWelcome;
                sendHello(mc);
            }
            Link &fresh = s_link[peer];
            fresh.generation = DsiLocalLink::peerGeneration(peer);
            fresh.in.clear();
            s_tick = s_isHost ? s_tick : 0;
            s_sinceState = 0;
            if (!s_isHost)
                s_statBlocksOut = s_statBlocksIn = s_statBlocksPending = s_statEditsIn = s_statEditsSent = 0;
            MC_LOG_WARN("lan", "sync: %s link %d starts\n", s_isHost ? "host" : "guest", peer);
        }

        receive(mc, peer);
        Link &cur = s_link[peer];
        if (cur.phase == Phase::Idle)
            continue;
        if (cur.bye)
        {
            const char *why = cur.reason != nullptr ? cur.reason : "Connection ended";
            if (s_isHost)
                endGuest(mc, peer, why);
            else
            {
                resetSession(why);
                if (mc->theWorld != nullptr)
                    leaveToMenu(mc, why);
                else
                    DsiLocalLink::stopWithReason(why);
                return;
            }
            continue;
        }
        anyActive = anyActive || cur.phase == Phase::Active;
    }

    if (anyActive)
        activeTick(mc);
    flushAll();
}

void DsiLanSync::afterTick(Minecraft *mc)
{
    if (mc == nullptr || mc->theWorld == nullptr || mc->theWorld != s_watched || mc->thePlayer == nullptr)
        return;
    bool anyActive = false;
    for (int i = firstPeer(); i < kPeers; ++i)
        anyActive = anyActive || linkActive(i);
    if (!anyActive)
        return;
    sendPlayerState(mc, false);
    sendDirtyBlocks(mc);
    if (!s_isHost)
        DsiLanEntities::guestTakeOutbox(s_link[0].out);
    flushAll();
}

void DsiLanSync::frame()
{
    if (!s_isHost && s_link[0].phase == Phase::Active)
        DsiLanEntities::guestTakeOutbox(s_link[0].out);
    flushAll();
}

void DsiLanSync::onLeavingWorld(World *oldWorld, bool leaving)
{
    if (oldWorld == nullptr)
        return;
    s_liveWorld = oldWorld; // still alive until this call returns
    DsiLanEntities::guestReset();
    removeAllBodies();
    if (s_watched == oldWorld)
    {
        oldWorld->removeWorldAccess(&s_watcher);
        s_watched = nullptr;
        s_watcher.dirty.clear();
        s_recording = false;
    }
    s_pending.clear();
    s_editSync.clear();
    for (Remote &r : s_remote)
        r.rs = RemoteState();
    if (leaving)
    {
        for (int i = firstPeer(); i < kPeers; ++i)
        {
            if (s_link[i].phase == Phase::Active)
            {
                Writer w(s_link[i].out, MBye);
                w.finish();
                flushPeer(i);
            }
        }
        resetSession("left the world");
    }
}

void DsiLanSync::shutdown()
{
    for (int i = firstPeer(); i < kPeers; ++i)
    {
        if (s_link[i].phase == Phase::Active)
        {
            Writer w(s_link[i].out, MBye);
            w.finish();
            flushPeer(i);
        }
    }
    resetSession("shutdown");
}

bool DsiLanSync::welcomeReady()
{
    return !s_isHost && s_link[0].phase == Phase::GuestWelcomed;
}

void DsiLanSync::startGuestWorld(Minecraft *mc)
{
    if (s_link[0].phase != Phase::GuestWelcomed || mc == nullptr)
        return;
    ISaveFormat *fmt = mc->getSaveLoader();
    if (fmt != nullptr)
        fmt->deleteWorldDirectory(kGuestSave); // always from scratch: the host's seed decides

    WorldType *type = WorldType::DEFAULT;
    if (s_welcome.worldTypeIndex >= 0 && s_welcome.worldTypeIndex < WorldType::WORLD_TYPE_COUNT &&
        WorldType::worldTypes[s_welcome.worldTypeIndex] != nullptr)
        type = WorldType::worldTypes[s_welcome.worldTypeIndex];

    delete mc->playerController;
    if (s_welcome.gameType == 1)
        mc->playerController = new PlayerControllerCreative(mc);
    else
        mc->playerController = new PlayerControllerSP(mc);

    WorldSettings settings(s_welcome.seed, s_welcome.gameType, s_welcome.mapFeatures, s_welcome.hardcore, type,
        s_welcome.limited);
    settings.setTerrainGenerator(s_welcome.terrainGenerator);
    MC_LOG_WARN("lan", "sync: building the host's world locally\n");
    mc->startWorld(kGuestSave, "LAN game", &settings);
    mc->displayGuiScreen(nullptr);

    if (mc->theWorld == nullptr || mc->thePlayer == nullptr)
    {
        resetSession("world did not start");
        DsiLocalLink::stop();
        return;
    }

    mc->theWorld->setWorldTime(s_welcome.time);
    s_liveWorld = mc->theWorld;
    s_arriving = true;
    s_arriveTicks = 0;
    s_link[0].phase = Phase::Active;
    g_dsiLanBodyHurt = bodyHurt; // a hit on another player's body is told to the host
    prepareOwnSkin();
    queueSkinTo(0, s_myId);
    s_lastFlags = -1;
    s_sinceState = 100;
    Writer w(s_link[0].out, MReady);
    w.finish();
    flushPeer(0);
}

bool DsiLanSync::peerConnected()
{
    for (int i = firstPeer(); i < kPeers; ++i)
        if (linkActive(i))
            return true;
    return false;
}

int DsiLanSync::playersInSession()
{
    int n = 1;
    if (s_isHost)
    {
        for (int i = 1; i < kPeers; ++i)
            if (linkActive(i))
                ++n;
    }
    else if (linkActive(0))
    {
        for (int id = 0; id < kMaxPlayers; ++id)
            if (id != s_myId && s_remote[id].known)
                ++n;
    }
    return n;
}

const char *DsiLanSync::peerName()
{
    for (int i = firstPeer(); i < kPeers; ++i)
        if (linkActive(i))
            return s_link[i].name.c_str();
    return "Player";
}

void DsiLanSync::localSaid(const std::string &message)
{
    if (peerConnected() && s_chatOut.size() < 8)
        s_chatOut.push_back(message);
}
