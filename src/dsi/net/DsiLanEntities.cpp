#include "DsiLanEntities.h"

#include "DsiLanHooks.h"
#include "DsiLanProto.h"
#include "DsiLocalLink.h"

#include "client/Minecraft.h"
#include "net/minecraft/src/DamageSource.h"
#include "net/minecraft/src/Entity.h"
#include "net/minecraft/src/EntityItem.h"
#include "net/minecraft/src/EntityList.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/EntityOtherPlayerMP.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/Item.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/World.h"
#include "platform/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

// ---- the hook pointers the game's code calls (all unset by default)
bool g_dsiLanSuppressSpawns = false;
void (*g_dsiLanEntitySpawned)(Entity *) = nullptr;
bool (*g_dsiLanMirrorAttacked)(EntityLiving *, Entity *, int) = nullptr;
void (*g_dsiLanItemPickedUp)(EntityItem *) = nullptr;
void (*g_dsiLanBodyHurt)(EntityOtherPlayerMP *, Entity *, int) = nullptr;

using dsilan::Reader;
using dsilan::Writer;

namespace
{

constexpr int kPeers = DsiLocalLink::kMaxPeers;
constexpr double kTrackRadius = 28.0; // blocks around a guest whose entities it sees
constexpr std::size_t kMaxTracked = 24;
constexpr int kEntityMoveEveryTicks = 2;
constexpr double kNearRadius = 14.0; // blocks: closer than this a mob is updated every 2nd tick
constexpr int kFarMoveEveryTicks = 6;

std::int32_t toFixed(double v) { return MathHelper::floor_double(v * 32.0); }
int toAngle(float degrees) { return static_cast<int>(degrees * 256.0f / 360.0f) & 0xFF; }
float fromAngle(int a) { return static_cast<float>(a) * 360.0f / 256.0f; }

// ================================================================== host

struct Track
{
    int kind = 0; // 0 mob, 1 item
    std::int32_t x = 0, y = 0, z = 0;
    int yaw = 0, pitch = 0, head = 0;
    bool hurtSeen = false;
    bool deathSent = false;
};

std::unordered_map<int, Track> s_tracked[kPeers]; // by host entity id
bool s_hostSync[kPeers] = {};

void sendGone(std::vector<std::uint8_t> &out, int id)
{
    Writer w(out, dsilan::MEntGone);
    w.i32(id);
    w.finish();
}

void sendSync(std::vector<std::uint8_t> &out, bool on)
{
    Writer w(out, dsilan::MSync);
    w.u8(on ? 1 : 0);
    w.finish();
}

Entity *findEntity(World *world, int id)
{
    for (Entity *e : world->loadedEntityList)
        if (e != nullptr && e->entityId == id)
            return e;
    return nullptr;
}

struct Candidate
{
    Entity *e;
    double d2;
    int kind;
    int typeId;
};

// ================================================================= guest

std::unordered_map<int, Entity *> s_mirrors; // host entity id -> our look-alike
std::unordered_map<int, std::array<std::int32_t, 3>> s_lastFix; // host entity id -> last position it was told (1/32 block)
World *s_mirrorWorld = nullptr;
bool s_syncOn = false;
bool s_mirroring = false;     // we are creating a mirror: not a drop to forward
bool s_suppressDrops = false; // a mirrored mob is dying: its loot is the host's business
std::vector<std::uint8_t> s_outbox;
std::unordered_set<int> s_asked; // ids whose spawn we asked the host to repeat

// Asks the host to describe an entity again (once per id until it does).
void askAgain(int id)
{
    if (s_asked.insert(id).second)
    {
        Writer w(s_outbox, dsilan::MEntAsk);
        w.i32(id);
        w.finish();
    }
}

bool mirrorAlive(World *world, Entity *e)
{
    return e != nullptr && world != nullptr && world == s_mirrorWorld && world->isLoadedEntityPointer(e) && !e->isDead;
}

void killMirror(World *world, int id)
{
    auto it = s_mirrors.find(id);
    if (it == s_mirrors.end())
        return;
    if (mirrorAlive(world, it->second))
        it->second->setEntityDead();
    s_mirrors.erase(it);
}

void removeAllMirrors(World *world)
{
    for (auto &entry : s_mirrors)
        if (mirrorAlive(world, entry.second))
            entry.second->setEntityDead();
    s_mirrors.clear();
    s_lastFix.clear();
    s_asked.clear();
}

// The guest starts taking its entities from the host: what grew here by itself
// near the player would be a second copy.
void clearLocalEntities(Minecraft *mc)
{
    World *world = mc->theWorld;
    if (world == nullptr || mc->thePlayer == nullptr)
        return;
    int removed = 0;
    for (Entity *e : world->loadedEntityList)
    {
        if (e == nullptr || e->isDead || e->dsiLanMirrorId != 0 || e->isPlayer())
            continue;
        const double dx = e->posX - mc->thePlayer->posX, dz = e->posZ - mc->thePlayer->posZ;
        if (dx * dx + dz * dz > 96.0 * 96.0)
            continue;
        if (dynamic_cast<EntityItem *>(e) != nullptr || dynamic_cast<EntityLiving *>(e) != nullptr)
        {
            e->setEntityDead();
            ++removed;
        }
    }
    MC_LOG_WARN("lan", "entities: syncing with the host, %d local mobs/items removed\n", removed);
}

// ---- hooks ---------------------------------------------------------------

void onEntitySpawned(Entity *e)
{
    if (!s_syncOn || s_mirroring || e == nullptr || e->dsiLanMirrorId != 0)
        return;
    EntityItem *item = dynamic_cast<EntityItem *>(e);
    if (item == nullptr || item->item == nullptr)
        return;
    if (!s_suppressDrops)
    {
        // A drop made here becomes the host's item, which then comes back as a mirror.
        Writer w(s_outbox, dsilan::MDrop);
        w.u16(static_cast<std::uint32_t>(item->item->itemID));
        w.u8(static_cast<std::uint32_t>(item->item->stackSize));
        w.u16(static_cast<std::uint32_t>(item->item->getItemDamage()));
        w.i32(toFixed(item->posX));
        w.i32(toFixed(item->posY));
        w.i32(toFixed(item->posZ));
        w.u16(static_cast<std::uint32_t>(static_cast<std::int32_t>(item->motionX * 8000.0) & 0xFFFF));
        w.u16(static_cast<std::uint32_t>(static_cast<std::int32_t>(item->motionY * 8000.0) & 0xFFFF));
        w.u16(static_cast<std::uint32_t>(static_cast<std::int32_t>(item->motionZ * 8000.0) & 0xFFFF));
        w.finish();
    }
    item->setEntityDead();
}

bool onMirrorAttacked(EntityLiving *target, Entity *attacker, int damage)
{
    Minecraft *mc = Minecraft::getMinecraft();
    if (mc == nullptr || attacker == nullptr || attacker != mc->thePlayer || target->dsiLanMirrorId == 0)
        return false;
    Writer w(s_outbox, dsilan::MAttack);
    w.i32(target->dsiLanMirrorId);
    w.u8(static_cast<std::uint32_t>(std::min(std::max(damage, 0), 255)));
    w.finish();
    return true;
}

void onItemPickedUp(EntityItem *item)
{
    Writer w(s_outbox, dsilan::MPickup);
    w.i32(item->dsiLanMirrorId);
    w.finish();
    s_mirrors.erase(item->dsiLanMirrorId);
}

void installHooks()
{
    g_dsiLanEntitySpawned = onEntitySpawned;
    g_dsiLanMirrorAttacked = onMirrorAttacked;
    g_dsiLanItemPickedUp = onItemPickedUp;
}

void removeHooks()
{
    g_dsiLanEntitySpawned = nullptr;
    g_dsiLanMirrorAttacked = nullptr;
    g_dsiLanItemPickedUp = nullptr;
}

} // namespace

namespace DsiLanEntities
{

// ================================================================== host

void hostForget(int peer)
{
    s_tracked[peer].clear();
    s_hostSync[peer] = false;
}

void hostTick(Minecraft *mc, int peer, bool guestOk, double gx, double gz, bool nearHost, bool room,
    std::vector<std::uint8_t> &out, int tick)
{
    World *world = mc->theWorld;
    if (world == nullptr)
        return;
    std::unordered_map<int, Track> &tracked = s_tracked[peer];

    const bool want = guestOk && nearHost;
    if (want != s_hostSync[peer])
    {
        s_hostSync[peer] = want;
        sendSync(out, want);
        if (!want)
        {
            for (const auto &entry : tracked)
                sendGone(out, entry.first);
            tracked.clear();
        }
        MC_LOG_WARN("lan", "entities: guest %d %s\n", peer, want ? "is near: mirroring" : "left the area");
    }
    if (!want || (tick % kEntityMoveEveryTicks) != 0)
        return;

    // Who is near that guest.
    static std::vector<Candidate> cands;
    cands.clear();
    const double r2 = kTrackRadius * kTrackRadius;
    for (Entity *e : world->loadedEntityList)
    {
        if (e == nullptr || e->isDead || e->isPlayer() || e->dsiLanMirrorId != 0)
            continue;
        const double dx = e->posX - gx, dz = e->posZ - gz;
        const double d2 = dx * dx + dz * dz;
        if (d2 > r2)
            continue;
        if (dynamic_cast<EntityItem *>(e) != nullptr)
        {
            cands.push_back(Candidate{e, d2, 1, 0});
            continue;
        }
        if (dynamic_cast<EntityLiving *>(e) != nullptr)
        {
            const int type = EntityList::getEntityID(e);
            if (type > 0 && type < 256)
                cands.push_back(Candidate{e, d2, 0, type});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Candidate &a, const Candidate &b) { return a.d2 < b.d2; });
    if (cands.size() > kMaxTracked)
        cands.resize(kMaxTracked);

    static std::unordered_set<int> keep;
    keep.clear();
    for (const Candidate &c : cands)
        keep.insert(c.e->entityId);
    for (auto it = tracked.begin(); it != tracked.end();)
    {
        if (keep.count(it->first) == 0)
        {
            sendGone(out, it->first);
            it = tracked.erase(it);
        }
        else
            ++it;
    }

    for (const Candidate &c : cands)
    {
        Entity *e = c.e;
        const int id = e->entityId;
        const std::int32_t x = toFixed(e->posX), y = toFixed(e->posY), z = toFixed(e->posZ);
        const int yaw = toAngle(e->rotationYaw), pitch = toAngle(e->rotationPitch);
        EntityLiving *living = c.kind == 0 ? static_cast<EntityLiving *>(e) : nullptr;
        const int head = living != nullptr ? toAngle(living->rotationYawHead) : 0;

        auto found = tracked.find(id);
        if (found == tracked.end())
        {
            Track t;
            t.kind = c.kind;
            t.x = x; t.y = y; t.z = z; t.yaw = yaw; t.pitch = pitch; t.head = head;
            Writer w(out, dsilan::MEntSpawn);
            w.i32(id);
            w.u8(static_cast<std::uint32_t>(c.kind));
            if (c.kind == 0)
                w.u8(static_cast<std::uint32_t>(c.typeId));
            else
            {
                EntityItem *item = static_cast<EntityItem *>(e);
                if (item->item == nullptr)
                    continue;
                w.u16(static_cast<std::uint32_t>(item->item->itemID));
                w.u8(static_cast<std::uint32_t>(item->item->stackSize));
                w.u16(static_cast<std::uint32_t>(item->item->getItemDamage()));
            }
            w.i32(x);
            w.i32(y);
            w.i32(z);
            w.u8(static_cast<std::uint32_t>(yaw));
            w.u8(static_cast<std::uint32_t>(pitch));
            w.u8(static_cast<std::uint32_t>(head));
            w.finish();
            tracked[id] = t;
            continue;
        }

        Track &t = found->second;
        if (living != nullptr)
        {
            if (living->health <= 0 && !t.deathSent)
            {
                t.deathSent = true;
                Writer w(out, dsilan::MEntStatus);
                w.i32(id);
                w.u8(3);
                w.finish();
            }
            else if (living->health > 0 && living->hurtTime > 0 && !t.hurtSeen)
            {
                t.hurtSeen = true;
                Writer w(out, dsilan::MEntStatus);
                w.i32(id);
                w.u8(2);
                w.finish();
            }
            if (living->hurtTime == 0)
                t.hurtSeen = false;
            if (t.deathSent)
                continue; // the corpse stays where it fell
        }
        const bool moved = std::abs(x - t.x) >= 2 || std::abs(y - t.y) >= 2 || std::abs(z - t.z) >= 2;
        const bool turned = std::abs(yaw - t.yaw) >= 3 || std::abs(pitch - t.pitch) >= 3 || std::abs(head - t.head) >= 3;
        // Far from the guest a mob is a speck: a third of the updates do.
        if (c.d2 > kNearRadius * kNearRadius && (tick % kFarMoveEveryTicks) != 0)
            continue;
        if ((moved || turned) && room)
        {
            const int ddx = x - t.x, ddy = y - t.y, ddz = z - t.z;
            t.x = x; t.y = y; t.z = z; t.yaw = yaw; t.pitch = pitch; t.head = head;
            if (std::abs(ddx) <= 127 && std::abs(ddy) <= 127 && std::abs(ddz) <= 127)
            {
                // 13 bytes instead of 23: the guest adds the change to the last
                // position it was told (the stream is reliable and in order).
                Writer w(out, dsilan::MEntMoveD);
                w.i32(id);
                w.u8(static_cast<std::uint32_t>(ddx) & 0xFF);
                w.u8(static_cast<std::uint32_t>(ddy) & 0xFF);
                w.u8(static_cast<std::uint32_t>(ddz) & 0xFF);
                w.u8(static_cast<std::uint32_t>(yaw));
                w.u8(static_cast<std::uint32_t>(pitch));
                w.u8(static_cast<std::uint32_t>(head));
                w.finish();
            }
            else
            {
                Writer w(out, dsilan::MEntMove);
                w.i32(id);
                w.i32(x);
                w.i32(y);
                w.i32(z);
                w.u8(static_cast<std::uint32_t>(yaw));
                w.u8(static_cast<std::uint32_t>(pitch));
                w.u8(static_cast<std::uint32_t>(head));
                w.finish();
            }
        }
    }
}

void hostHandle(Minecraft *mc, int peer, std::uint8_t type, Reader &r, EntityOtherPlayerMP *body, double gx, double gz)
{
    World *world = mc->theWorld;
    if (world == nullptr)
        return;
    switch (type)
    {
    case dsilan::MAttack:
    {
        const int id = r.i32();
        const int damage = static_cast<int>(r.u8());
        if (!r.ok || damage <= 0 || damage > 60)
            return;
        EntityLiving *target = dynamic_cast<EntityLiving *>(findEntity(world, id));
        if (target == nullptr || target->isDead || target->isPlayer())
            return;
        const double dx = target->posX - gx, dz = target->posZ - gz;
        if (dx * dx + dz * dz > 24.0 * 24.0)
            return;
        if (body != nullptr)
            target->attackEntityFrom(DamageSource::causePlayerDamage(body), damage);
        else
            target->attackEntityFrom(DamageSource::generic, damage);
        return;
    }
    case dsilan::MPickup:
    {
        const int id = r.i32();
        if (!r.ok)
            return;
        EntityItem *item = dynamic_cast<EntityItem *>(findEntity(world, id));
        if (item == nullptr || item->isDead)
            return;
        const double dx = item->posX - gx, dz = item->posZ - gz;
        if (dx * dx + dz * dz > 16.0 * 16.0)
            return;
        item->setEntityDead();
        return;
    }
    case dsilan::MDrop:
    {
        const int itemId = static_cast<int>(r.u16());
        const int count = static_cast<int>(r.u8());
        const int damage = static_cast<int>(r.u16());
        const std::int32_t x = r.i32(), y = r.i32(), z = r.i32();
        const double mx = static_cast<std::int16_t>(r.u16()) / 8000.0;
        const double my = static_cast<std::int16_t>(r.u16()) / 8000.0;
        const double mz = static_cast<std::int16_t>(r.u16()) / 8000.0;
        if (!r.ok || itemId <= 0 || itemId >= Item::ITEM_LIST_SIZE || Item::itemsList[itemId] == nullptr || count < 1 ||
            count > 64)
            return;
        const double px = x / 32.0, py = y / 32.0, pz = z / 32.0;
        const double dx = px - gx, dz = pz - gz;
        if (dx * dx + dz * dz > 24.0 * 24.0)
            return;
        EntityItem *item = new EntityItem(world, px, py, pz, new ItemStack(itemId, count, damage));
        item->motionX = mx;
        item->motionY = my;
        item->motionZ = mz;
        item->delayBeforeCanPickup = 40; // its owner just threw it
        if (!world->spawnEntityInWorld(item))
            delete item;
        (void)peer;
        return;
    }
    case dsilan::MEntAsk:
    {
        const int id = r.i32();
        if (r.ok)
            s_tracked[peer].erase(id); // spawned again on the next pass
        return;
    }
    default:
        return;
    }
}

// ================================================================= guest

bool guestSyncOn()
{
    return s_syncOn;
}

void guestReset()
{
    if (s_syncOn || !s_mirrors.empty())
    {
        Minecraft *mc = Minecraft::getMinecraft();
        removeAllMirrors(mc != nullptr ? mc->theWorld : nullptr);
    }
    s_mirrors.clear();
    s_lastFix.clear();
    s_asked.clear();
    s_outbox.clear();
    s_syncOn = false;
    s_mirrorWorld = nullptr;
    g_dsiLanSuppressSpawns = false;
    removeHooks();
}

void guestTakeOutbox(std::vector<std::uint8_t> &dst)
{
    if (s_outbox.empty())
        return;
    dst.insert(dst.end(), s_outbox.begin(), s_outbox.end());
    s_outbox.clear();
}

void guestTick(Minecraft *mc)
{
    World *world = mc->theWorld;
    if (world != s_mirrorWorld)
    {
        // A new world: the old mirrors went with the old one.
        s_mirrors.clear();
        s_lastFix.clear();
        s_asked.clear();
        s_mirrorWorld = world;
    }
    for (auto it = s_mirrors.begin(); it != s_mirrors.end();)
    {
        if (world == nullptr || !world->isLoadedEntityPointer(it->second) || it->second->isDead)
            it = s_mirrors.erase(it);
        else
            ++it;
    }
    if (s_asked.size() > 64)
        s_asked.clear();
    if (s_lastFix.size() > 512)
        s_lastFix.clear(); // a move without a base position makes the host describe that entity again
}

void guestHandle(Minecraft *mc, std::uint8_t type, Reader &r)
{
    World *world = mc->theWorld;
    if (world == nullptr)
        return;
    if (world != s_mirrorWorld)
    {
        s_mirrors.clear();
        s_lastFix.clear();
        s_mirrorWorld = world;
    }
    switch (type)
    {
    case dsilan::MSync:
    {
        const bool on = r.u8() != 0;
        if (!r.ok || on == s_syncOn)
            return;
        s_syncOn = on;
        g_dsiLanSuppressSpawns = on;
        if (on)
        {
            installHooks();
            clearLocalEntities(mc);
        }
        else
            removeAllMirrors(world);
        MC_LOG_WARN("lan", "entities: mirroring the host's mobs and items is %s\n", on ? "on" : "off");
        return;
    }
    case dsilan::MEntSpawn:
    {
        const int id = r.i32();
        const int kind = static_cast<int>(r.u8());
        if (!r.ok || !s_syncOn)
            return;
        int typeId = 0, itemId = 0, count = 0, damage = 0;
        if (kind == 0)
            typeId = static_cast<int>(r.u8());
        else
        {
            itemId = static_cast<int>(r.u16());
            count = static_cast<int>(r.u8());
            damage = static_cast<int>(r.u16());
        }
        const double x = r.i32() / 32.0, y = r.i32() / 32.0, z = r.i32() / 32.0;
        const int yaw = static_cast<int>(r.u8()), pitch = static_cast<int>(r.u8()), head = static_cast<int>(r.u8());
        if (!r.ok)
            return;
        killMirror(world, id);
        s_asked.erase(id);
        s_lastFix[id] = {static_cast<std::int32_t>(x * 32.0), static_cast<std::int32_t>(y * 32.0), static_cast<std::int32_t>(z * 32.0)};
        if (kind == 0)
        {
            Entity *e = EntityList::createEntityByID(typeId, world);
            if (e == nullptr)
                return;
            EntityLiving *l = dynamic_cast<EntityLiving *>(e);
            if (l == nullptr)
            {
                delete e;
                return;
            }
            l->isMultiplayerEntity = true; // it does not think for itself
            l->dsiLanMirrorId = id;
            l->setPositionAndRotation(x, y, z, fromAngle(yaw), fromAngle(pitch));
            l->rotationYawHead = fromAngle(head);
            s_mirroring = true;
            const bool ok = world->spawnEntityInWorld(l);
            s_mirroring = false;
            if (!ok)
            {
                delete l; // its chunk is not here (yet)
                return;
            }
            s_mirrors[id] = l;
        }
        else
        {
            if (itemId <= 0 || itemId >= Item::ITEM_LIST_SIZE || Item::itemsList[itemId] == nullptr || count < 1)
                return;
            EntityItem *item = new EntityItem(world, x, y, z, new ItemStack(itemId, count, damage));
            item->dsiLanMirrorId = id;
            item->motionX = item->motionY = item->motionZ = 0.0;
            item->delayBeforeCanPickup = 10;
            s_mirroring = true;
            const bool ok = world->spawnEntityInWorld(item);
            s_mirroring = false;
            if (!ok)
            {
                delete item;
                return;
            }
            s_mirrors[id] = item;
        }
        return;
    }
    case dsilan::MEntMove:
    case dsilan::MEntMoveD:
    {
        const int id = r.i32();
        std::int32_t fx, fy, fz;
        if (type == dsilan::MEntMove)
        {
            fx = r.i32();
            fy = r.i32();
            fz = r.i32();
        }
        else
        {
            const int ddx = static_cast<std::int8_t>(r.u8());
            const int ddy = static_cast<std::int8_t>(r.u8());
            const int ddz = static_cast<std::int8_t>(r.u8());
            auto last = s_lastFix.find(id);
            if (last == s_lastFix.end())
            {
                fx = fy = fz = 0;
                if (r.ok)
                    askAgain(id); // no base position for it: have it described again
                r.ok = false;
            }
            else
            {
                fx = last->second[0] + ddx;
                fy = last->second[1] + ddy;
                fz = last->second[2] + ddz;
            }
        }
        const int yaw = static_cast<int>(r.u8()), pitch = static_cast<int>(r.u8()), head = static_cast<int>(r.u8());
        if (!r.ok || !s_syncOn)
            return;
        s_lastFix[id] = {fx, fy, fz};
        const double x = fx / 32.0, y = fy / 32.0, z = fz / 32.0;
        auto it = s_mirrors.find(id);
        if (it == s_mirrors.end() || !mirrorAlive(world, it->second))
        {
            if (it != s_mirrors.end())
                s_mirrors.erase(it);
            askAgain(id);
            return;
        }
        Entity *e = it->second;
        if (EntityLiving *l = dynamic_cast<EntityLiving *>(e))
        {
            l->setPositionAndRotation2(x, y, z, fromAngle(yaw), fromAngle(pitch), 3);
            l->rotationYawHead = fromAngle(head);
        }
        else
            e->setPosition(x, y, z);
        return;
    }
    case dsilan::MEntGone:
    {
        const int id = r.i32();
        if (r.ok)
            killMirror(world, id);
        return;
    }
    case dsilan::MEntStatus:
    {
        const int id = r.i32();
        const int status = static_cast<int>(r.u8());
        if (!r.ok)
            return;
        auto it = s_mirrors.find(id);
        if (it == s_mirrors.end() || !mirrorAlive(world, it->second))
            return;
        if (EntityLiving *l = dynamic_cast<EntityLiving *>(it->second))
        {
            s_suppressDrops = true;
            l->handleHealthUpdate(static_cast<byte_t>(status));
            s_suppressDrops = false;
        }
        return;
    }
    default:
        return;
    }
}

} // namespace DsiLanEntities
