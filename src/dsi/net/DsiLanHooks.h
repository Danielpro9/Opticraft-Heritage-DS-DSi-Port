#pragma once

// Hook points the game's own code calls so that "Open to LAN" can keep the
// entities of the consoles in one session alike (see DsiLanEntities.cpp). All
// default to "do nothing": a single-player session never sets any of them.

class Entity;
class EntityLiving;
class EntityItem;
class EntityOtherPlayerMP;

// True while this console takes its mobs and dropped items from the host:
// natural spawning is switched off so nothing appears twice.
extern bool g_dsiLanSuppressSpawns;

// An entity has just joined the world (World::entityJoinedWorld).
extern void (*g_dsiLanEntitySpawned)(Entity *entity);

// A mirrored mob (one the host owns) was hit: the call is forwarded to the
// host instead. Returns true when it was taken over.
extern bool (*g_dsiLanMirrorAttacked)(EntityLiving *target, Entity *attacker, int damage);

// The local player picked up a mirrored dropped item.
extern void (*g_dsiLanItemPickedUp)(EntityItem *item);

// The body that stands for another player in this world was hit (by a mob, or by
// this console's own player): that player has to be told. `attacker` may be null.
extern void (*g_dsiLanBodyHurt)(EntityOtherPlayerMP *body, Entity *attacker, int damage);
