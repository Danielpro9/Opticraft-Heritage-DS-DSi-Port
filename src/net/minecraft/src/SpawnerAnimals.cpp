#if defined(DSI_PLATFORM)
#include "dsi/net/DsiLanHooks.h"
#include "platform/BootCode.h"
#endif
#include "SpawnerAnimals.h"
#include "java/Arithmetic.h"

#include "platform/PlatformTuning.h"
#include "platform/Log.h"

#include <functional>
#include <map>
#include <typeindex>
#include <cmath>
#include <cstdio>
#include <memory>

#include "World.h"
#include "Chunk.h"
#include "Entity.h"
#include "EntityPlayer.h"
#include "EntityLiving.h"
#include "ChunkPosition.h"
#include "ChunkCoordIntPair.h"
#include "ChunkCoordinates.h"
#include "EnumCreatureType.h"
#include "SpawnListEntry.h"
#include "BiomeGenBase.h"
#include "MathHelper.h"
#include "Material.h"
#include "BlockBed.h"
#include "PathFinder.h"
#include "PathEntity.h"
#include "PathPoint.h"

// Entity-specific headers for creatureSpecificInit
#include "EntitySpider.h"
#include "EntitySkeleton.h"
#include "EntitySheep.h"
#include "EntityZombie.h"
#include "EntityOcelot.h"
#include "EntitySlime.h"
#include "BlockGrass.h"
#include "Block.h"
#include "WorldChunkManager.h"
#include "WorldHeight.h"

// By day, monsters spawn only this many blocks or more under the top of their
// column (and out of the sky's view): caves are not empty in daylight.
#ifndef DSI_DAY_MONSTER_MIN_DEPTH
#define DSI_DAY_MONSTER_MIN_DEPTH 4
#endif

// Construct-on-first-use: avoids static init order fiasco when EntityList registers
// factories before this TU's statics are initialized.

#if PLATFORM_DSI
// True only when the mob's own getCanSpawnHere() is certain to say no at
// (x, y, z) -- the spot it would be placed at (x + 0.5, y, z + 0.5), whose
// floored coordinates are these. Never true for a spot it could accept.
//  - EntityAnimal (pig, cow, sheep, chicken, wolf, mooshroom): grass below and
//    full block light > 8 are both required.
//  - EntityMob (zombie, skeleton, creeper, spider, enderman): block light must
//    be <= rand.nextInt(8), i.e. <= 7, unless thundering (which lowers it).
static bool dsiSpotCertainlyRejects(const EnumCreatureType &type, const std::type_index &cls,
                                    World *world, int_t x, int_t y, int_t z)
{
    if (&type == &EnumCreatureType::creature)
    {
        if (cls == std::type_index(typeid(EntityOcelot)))
            return false;
        return world->getBlockId(x, y - 1, z) != Block::grass->blockID ||
               world->getFullBlockLightValue(x, y, z) <= 8;
    }
    if (&type == &EnumCreatureType::monster)
    {
        if (cls == std::type_index(typeid(EntitySlime)) || world->isThundering())
            return false;
        return world->getBlockLightValue(x, y, z) > 7;
    }
    return false;
}
#endif

static std::map<std::type_index, std::function<EntityLiving*(World*)>>& getEntityFactory()
{
    static std::map<std::type_index, std::function<EntityLiving*(World*)>> instance;
    return instance;
}

DSI_BOOT_CODE void SpawnerAnimals_registerFactory(std::type_index idx, std::function<EntityLiving*(World*)> factory)
{
    getEntityFactory()[idx] = factory;
}

JavaHashSet<ChunkCoordIntPair, SpawnerChunkHash, SpawnerChunkEqual> SpawnerAnimals::eligibleChunksForSpawning;
JavaHashSet<ChunkCoordIntPair, SpawnerChunkHash, SpawnerChunkEqual> SpawnerAnimals::interiorChunksForSpawning;

#if PLATFORM_CACHE_SPAWN_CHUNKS
namespace
{
struct SpawnChunkSelectionCache
{
    World *world = nullptr;
    int_t radius = 0;
    bool valid = false;
    std::vector<ulong_t> playerChunkKeys;
    std::vector<ChunkCoordIntPair> eligibleOrder;
};

SpawnChunkSelectionCache &spawnChunkSelectionCache()
{
    static SpawnChunkSelectionCache cache;
    return cache;
}

bool spawnChunkSelectionMatches(const SpawnChunkSelectionCache &cache, World *world, int_t radius)
{
    if (!cache.valid || cache.world != world || cache.radius != radius)
        return false;

    std::size_t playerChunkIndex = 0;
    for (EntityPlayer *player : world->playerEntities)
    {
        if (player == nullptr)
            continue;

        const int_t playerChunkX = MathHelper::floor_double(player->posX / 16.0);
        const int_t playerChunkZ = MathHelper::floor_double(player->posZ / 16.0);
        const ulong_t key = ChunkCoordIntPair::chunkXZ2Long(playerChunkX, playerChunkZ);
        if (playerChunkIndex >= cache.playerChunkKeys.size() ||
            cache.playerChunkKeys[playerChunkIndex] != key)
            return false;
        ++playerChunkIndex;
    }

    return playerChunkIndex == cache.playerChunkKeys.size();
}
}
#endif

#if PLATFORM_BOUNDED_WORLD
// True when the 3x3-block neighbourhood of column (x,z) lies entirely in
// chunks that are ALREADY generated. Every world query in the spawn path
// (isBlockNormalCube, getBlockMaterial, getCanSpawnHere's light/collision
// checks) goes through getBlockId -> provideChunk, which force-generates a
// missing chunk. On PC the whole eligible area is always loaded so this never
// triggers, but the PS2 cache is ~5x5 and the cluster spread (+-6 blocks per
// sub-attempt, cumulative) walks off it: each stray probe generated a chunk
// (hundreds of KB of transient + resident allocations) that the unloader
// evicted next tick. That generate/evict loop was the RAM burst behind the
// idle "Out of memory" (mallocUsed +350KB in seconds whenever mobSpawn ran).
static bool spawnColumnResident(World *world, int_t x, int_t z)
{
    const int_t cx0 = JavaArithmetic::intShr(JavaArithmetic::intSub(x, 1), 4);
    const int_t cx1 = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, 1), 4);
    const int_t cz0 = JavaArithmetic::intShr(JavaArithmetic::intSub(z, 1), 4);
    const int_t cz1 = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, 1), 4);
    for (int_t cx = cx0; cx <= cx1; cx++)
        for (int_t cz = cz0; cz <= cz1; cz++)
            if (!world->chunkExists(cx, cz))
                return false;
    return true;
}
#endif

ChunkPosition SpawnerAnimals::getRandomSpawningPointInChunk(World *world, int_t i, int_t j)
{
    Chunk *chunk = world->getChunkFromChunkCoords(i, j);
    int_t k = JavaArithmetic::intAdd(JavaArithmetic::intMul(i, 16), world->rand.nextInt(16));
    int_t top = chunk == nullptr ? 128 : std::max<int_t>(128, chunk->getTopFilledSegment());
    if (top <= 0)
        top = 128;
    int_t l = world->rand.nextInt(top);
    int_t i1 = JavaArithmetic::intAdd(JavaArithmetic::intMul(j, 16), world->rand.nextInt(16));
    return ChunkPosition(k, l, i1);
}


int_t SpawnerAnimals::performSpawning(World *world, bool spawnHostiles, bool spawnPeaceful)
{
#if PLATFORM_DSI
    if (g_dsiLanSuppressSpawns)
        return 0; // Open to LAN: this console's mobs come from the host
#endif
#if !PLATFORM_DSI
    if (!spawnHostiles && !spawnPeaceful)
        return 0;
#endif

#if PLATFORM_DSI
    // Two independent clocks. World.cpp used to hand this function spawnPeaceful
    // only on ticks where worldTime % 400 == 0, while the single phase counter
    // below lets one call in PLATFORM_MOB_SPAWN_INTERVAL_TICKS (8) through. 400
    // is a multiple of 8, so the two were locked together: on a world whose
    // counter was aligned the wrong way (a fresh world starts at tick 0, which
    // is one of them) a peaceful attempt never coincided with a pass, and no
    // animal ever spawned naturally -- only those made by chunk generation.
    // Hostile attempts keep the 8-tick clock; peaceful ones get their own
    // (DSI_PEACEFUL_SPAWN_INTERVAL_TICKS), with World.cpp passing spawnPeaceful
    // on every tick.
    static int_t s_spawnPhase = 0;
    static int_t s_peacefulPhase = 0;
    bool attemptHostile = false;
    bool attemptPeaceful = false;
    if (++s_spawnPhase >= (world->isDaytime() ? PLATFORM_MOB_SPAWN_INTERVAL_TICKS : DSI_NIGHT_SPAWN_INTERVAL_TICKS))
    {
        s_spawnPhase = 0;
        attemptHostile = true;
    }
    if (++s_peacefulPhase >= DSI_PEACEFUL_SPAWN_INTERVAL_TICKS)
    {
        s_peacefulPhase = 0;
        attemptPeaceful = true;
    }
    // Day: animals, and monsters only underground (caves stay dark by day,
    // as in the original game; the surface stays free of them -- see the
    // underground test in the attempt loop). Night: monsters only (user
    // request -- animals out at night took the point out of a night).
    const bool dsiDay = world->isDaytime();
    spawnHostiles = spawnHostiles && attemptHostile;
    spawnPeaceful = spawnPeaceful && attemptPeaceful && dsiDay;
    if (!spawnHostiles && !spawnPeaceful)
        return 0;
    // The global cap only gates the hostile pass here: the per-type caps below
    // already bound each kind, and a night full of zombies must not stop the
    // animals from spawning.
    if (spawnHostiles && !spawnPeaceful && world->isDaytime() &&
        world->countEntities(EnumCreatureTypeTag::monster_tag) +
        world->countEntities(EnumCreatureTypeTag::creature_tag) +
        world->countEntities(EnumCreatureTypeTag::waterCreature_tag) >= PLATFORM_MAX_LIVE_MOBS)
        return 0;
#elif PLATFORM_MOB_SPAWN_INTERVAL_TICKS > 1 || PLATFORM_MAX_LIVE_MOBS < 0x7fffffff
    int_t liveMobs = world->countEntities(EnumCreatureTypeTag::monster_tag)
                   + world->countEntities(EnumCreatureTypeTag::creature_tag)
                   + world->countEntities(EnumCreatureTypeTag::waterCreature_tag);

    static int_t s_spawnPhase = 0;
    if (++s_spawnPhase < PLATFORM_MOB_SPAWN_INTERVAL_TICKS)
        return 0;
    s_spawnPhase = 0;

    if (liveMobs >= PLATFORM_MAX_LIVE_MOBS)
        return 0;
#endif

    const int_t radius = PLATFORM_MOB_SPAWN_CHUNK_RADIUS;

    auto rebuildChunkSelection = [&](std::vector<ulong_t> *playerChunkKeys)
    {
        eligibleChunksForSpawning.clear();
        interiorChunksForSpawning.clear();
        if (playerChunkKeys != nullptr)
            playerChunkKeys->clear();

        for (EntityPlayer *player : world->playerEntities)
        {
            if (player == nullptr)
                continue;

            const int_t playerChunkX = MathHelper::floor_double(player->posX / 16.0);
            const int_t playerChunkZ = MathHelper::floor_double(player->posZ / 16.0);
            if (playerChunkKeys != nullptr)
                playerChunkKeys->push_back(ChunkCoordIntPair::chunkXZ2Long(playerChunkX, playerChunkZ));

            for (int_t dx = -radius; dx <= radius; ++dx)
            {
                for (int_t dz = -radius; dz <= radius; ++dz)
                {
                    const bool border = dx == -radius || dx == radius || dz == -radius || dz == radius;
                    const ChunkCoordIntPair pair(JavaArithmetic::intAdd(dx, playerChunkX),
                                                 JavaArithmetic::intAdd(dz, playerChunkZ));
                    eligibleChunksForSpawning.add(pair);
                    if (!border)
                        interiorChunksForSpawning.add(pair);
                }
            }
        }
    };

#if PLATFORM_CACHE_SPAWN_CHUNKS
    SpawnChunkSelectionCache &chunkSelectionCache = spawnChunkSelectionCache();
    if (!spawnChunkSelectionMatches(chunkSelectionCache, world, radius))
    {
        rebuildChunkSelection(&chunkSelectionCache.playerChunkKeys);
        std::vector<ChunkCoordIntPair> rebuiltOrder = eligibleChunksForSpawning.valuesInIterationOrder();
        chunkSelectionCache.eligibleOrder.swap(rebuiltOrder);
        chunkSelectionCache.world = world;
        chunkSelectionCache.radius = radius;
        chunkSelectionCache.valid = true;
    }
#else
    rebuildChunkSelection(nullptr);
#endif

#if PLATFORM_MOB_SPAWN_Y_BAND > 0
    // Vertical window the spawn Y is drawn from; see PS2_MOB_SPAWN_Y_BAND. It is
    // the union over all players, so a second player underground still gets
    // mobs at their own depth. The chunk selection above is cached across ticks
    // and only rebuilds when a player crosses a chunk boundary, so the band is
    // computed here instead of being folded into it.
    int_t spawnBandLow = 0;
    int_t spawnBandHigh = 0;
    bool spawnBandValid = false;
    for (EntityPlayer *player : world->playerEntities)
    {
        if (player == nullptr)
            continue;
        const int_t playerY = MathHelper::floor_double(player->posY);
        const int_t low = JavaArithmetic::intSub(playerY, PLATFORM_MOB_SPAWN_Y_BAND);
        const int_t high = JavaArithmetic::intAdd(playerY, PLATFORM_MOB_SPAWN_Y_BAND);
        spawnBandLow = spawnBandValid ? std::min(spawnBandLow, low) : low;
        spawnBandHigh = spawnBandValid ? std::max(spawnBandHigh, high) : high;
        spawnBandValid = true;
    }
    if (spawnBandValid)
    {
        if (spawnBandLow < 1)
            spawnBandLow = 1;
        if (spawnBandHigh > 127)
            spawnBandHigh = 127;
        if (spawnBandHigh < spawnBandLow)
            spawnBandValid = false;
    }
#endif

    int_t totalSpawned = 0;
    const ChunkCoordinates spawnPoint = world->getSpawnPoint();
    const EnumCreatureType *creatureTypes[] = {
        &EnumCreatureType::monster,
        &EnumCreatureType::creature,
        &EnumCreatureType::waterCreature
    };
#if PLATFORM_CACHE_SPAWN_CHUNKS
    const std::vector<ChunkCoordIntPair> &eligibleChunks = chunkSelectionCache.eligibleOrder;
#else
    const std::vector<ChunkCoordIntPair> eligibleChunks =
        eligibleChunksForSpawning.valuesInIterationOrder();
#endif

    for (const EnumCreatureType *creatureTypePtr : creatureTypes)
    {
        const EnumCreatureType &creatureType = *creatureTypePtr;
        int_t typeCap = creatureType.getMaxNumberOfCreature() * static_cast<int_t>(eligibleChunksForSpawning.size()) / 256;
#if PLATFORM_DSI
        // Vanilla's cap scales with the 17x17 chunks it spawns in; DSi spawns
        // in 3x3, which rounds the creature cap down to 0 and the monster cap
        // to 2. Give each type its own floor instead (DsiWorldTuning.h).
        {
            const int_t dsiFloor = &creatureType == &EnumCreatureType::creature ? DSI_SPAWN_CAP_CREATURE
                                 : &creatureType == &EnumCreatureType::monster  ? DSI_SPAWN_CAP_MONSTER
                                                                                 : DSI_SPAWN_CAP_WATER;
            if (typeCap < dsiFloor)
                typeCap = dsiFloor;
            // Nights: few passive animals (those already out stay), many more
            // monsters, as in the original game.
            if (!world->isDaytime())
            {
                if (&creatureType == &EnumCreatureType::creature && typeCap > DSI_NIGHT_CAP_CREATURE)
                    typeCap = DSI_NIGHT_CAP_CREATURE;
                else if (&creatureType == &EnumCreatureType::monster)
                    typeCap = DSI_NIGHT_CAP_MONSTER;
            }
        }
#endif
#if PLATFORM_DSI
        // The cap used to be tested once, here, and then every eligible chunk
        // could add a whole group on top of it: log 76b9c023 shows 53 animals
        // spawned in one stretch with 8 alive, i.e. whole herds created and
        // dropped again as the player walked. The live count is kept as groups
        // are added and the pass stops at the cap, and at a per-pass limit so
        // one pass never builds a dozen entities (AI task lists included) in
        // one tick.
        int_t dsiTypeLive = world->countEntities(creatureType.getCreatureTag());
        int_t dsiPassSpawned = 0;
        const int_t dsiPassLimit = &creatureType == &EnumCreatureType::creature ? DSI_SPAWN_MAX_PER_PASS_CREATURE
                                 : (world->isDaytime() ? DSI_SPAWN_MAX_PER_PASS_MONSTER : DSI_NIGHT_MAX_PER_PASS_MONSTER);
#endif
        if ((!creatureType.getPeacefulCreature() || spawnPeaceful) &&
            (creatureType.getPeacefulCreature() || spawnHostiles) &&
#if PLATFORM_DSI
            dsiTypeLive < typeCap)
#else
            world->countEntities(creatureType.getCreatureTag()) < typeCap + 1)
#endif
        {
            for (const ChunkCoordIntPair &chunkPos : eligibleChunks)
            {
#if !PLATFORM_DSI
                // DSi spawns in every chunk of its 3x3: the "interior" of a
                // radius of 1 is the player's own chunk alone, where the
                // minimum distance below can hardly ever be met.
                if (!interiorChunksForSpawning.contains(chunkPos))
                    continue;
#endif

                const ChunkPosition spawnPos = getRandomSpawningPointInChunk(world, chunkPos.chunkXPos, chunkPos.chunkZPos);
                const int_t baseX = spawnPos.x;
                const int_t baseZ = spawnPos.z;
#if PLATFORM_MOB_SPAWN_Y_BAND > 0
                // Redrawn rather than clamped: folding the 0..128 draw into the
                // band would pile every rejected column onto the two edge
                // heights instead of spreading over it.
                int_t baseY = spawnBandValid
                    ? spawnBandLow + world->rand.nextInt(spawnBandHigh - spawnBandLow + 1)
                    : spawnPos.y;
#else
                int_t baseY = spawnPos.y;
#endif

#if PLATFORM_BOUNDED_WORLD
                if (!spawnColumnResident(world, baseX, baseZ))
                    continue;
#endif
#if PLATFORM_DSI
                // Land animals live on the surface: a random height within +-16
                // blocks of the player is open air most of the time, and the few
                // +-1 block drifts of the attempts below never reach the ground
                // from there -- or it is inside rock. Start at the ground of
                // this column instead (monsters keep the band: caves).
                if (&creatureType == &EnumCreatureType::creature)
                    baseY = world->getTopSolidOrLiquidBlock(baseX, baseZ);
#endif
                if (world->isBlockNormalCube(baseX, baseY, baseZ) ||
                    world->getBlockMaterial(baseX, baseY, baseZ) != creatureType.getCreatureMaterial())
                    continue;

                int_t spawnedInGroup = 0;
                for (int_t attempt = 0; attempt < 3; ++attempt)
                {
                    int_t x = baseX;
                    int_t y = baseY;
                    int_t z = baseZ;
                    const int_t spread = 6;
                    SpawnListEntry *spawnEntry = nullptr;

                    for (int_t subAttempt = 0; subAttempt < 4; ++subAttempt)
                    {
                        x = world->rand.nextIntOffset(x, spread);
                        y = world->rand.nextIntOffset(y, 1);
                        z = world->rand.nextIntOffset(z, spread);

#if PLATFORM_BOUNDED_WORLD
                        if (!spawnColumnResident(world, x, z))
                            continue;
#endif
                        if (!canCreatureTypeSpawnAtLocation(creatureType, world, x, y, z))
                            continue;
#if PLATFORM_DSI
                        // By day a monster only spawns in a cave: at least
                        // DSI_DAY_MONSTER_MIN_DEPTH blocks under the top of its
                        // column and out of the sky's view (its own darkness
                        // test still applies, as at night).
                        if (dsiDay && !creatureType.getPeacefulCreature() &&
                            (y + DSI_DAY_MONSTER_MIN_DEPTH > world->getHeightValue(x, z) || world->canBlockSeeTheSky(x, y, z)))
                            continue;
#endif

                        const float spawnX = static_cast<float>(x) + 0.5f;
                        const float spawnY = static_cast<float>(y);
                        const float spawnZ = static_cast<float>(z) + 0.5f;
#if PLATFORM_DSI
                        if (world->getClosestPlayer(spawnX, spawnY, spawnZ, DSI_MOB_SPAWN_MIN_PLAYER_DISTANCE) != nullptr)
                            continue;
                        // Nearer than the fog, only where the player is not
                        // looking: mobs come into view walking, they do not
                        // appear in front of the camera. Without this they had
                        // to start past the fog, where they were never drawn
                        // and, far from the player, barely updated.
                        if (EntityPlayer *seer = world->getClosestPlayer(spawnX, spawnY, spawnZ, DSI_MOB_SPAWN_UNSEEN_DISTANCE))
                        {
                            const float yawRad = seer->rotationYaw * 0.017453292f;
                            const float lookX = -MathHelper::sin(yawRad), lookZ = MathHelper::cos(yawRad);
                            const float tx = spawnX - static_cast<float>(seer->posX);
                            const float tz = spawnZ - static_cast<float>(seer->posZ);
                            const float along = tx * lookX + tz * lookZ;
                            // In front within ~75 degrees of the view axis
                            // (the DS field of view is ~70 across).
                            if (along > 0.0f && along * along > 0.067f * (tx * tx + tz * tz))
                                continue;
                        }
#else
                        if (world->getClosestPlayer(spawnX, spawnY, spawnZ, 24.0) != nullptr)
                            continue;
#endif

                        const float dx = spawnX - static_cast<float>(spawnPoint.x);
                        const float dy = spawnY - static_cast<float>(spawnPoint.y);
                        const float dz = spawnZ - static_cast<float>(spawnPoint.z);
                        if (dx * dx + dy * dy + dz * dz < 576.0f)
                            continue;

                        if (spawnEntry == nullptr)
                        {
                            spawnEntry = world->getRandomMob(creatureType, x, y, z);
                            if (spawnEntry == nullptr)
                                break;
#if PLATFORM_DSI
                            // Variety: with a cap of a few mobs, two packs of
                            // the same kind fill it and the night looks like
                            // "only spiders". When the kind drawn is already
                            // the most common one alive, draw again (twice at
                            // most) and keep the least common of the draws.
                            // Only runs when a pack is about to spawn.
                            {
                                auto liveOf = [world](const SpawnListEntry *entry)
                                {
                                    int_t n = 0;
                                    for (Entity *e : world->loadedEntityList)
                                        if (e != nullptr && std::type_index(typeid(*e)) == entry->entityClass)
                                            ++n;
                                    return n;
                                };
                                int_t bestLive = liveOf(spawnEntry);
                                for (int_t redraw = 0; redraw < 2 && bestLive > 0; ++redraw)
                                {
                                    SpawnListEntry *other = world->getRandomMob(creatureType, x, y, z);
                                    if (other == nullptr || other == spawnEntry)
                                        continue;
                                    const int_t otherLive = liveOf(other);
                                    if (otherLive < bestLive)
                                    {
                                        spawnEntry = other;
                                        bestLive = otherLive;
                                    }
                                }
                            }
#endif
                        }

#if PLATFORM_DSI
                        // A mob used to be built (AI task lists, data watcher,
                        // pathfinder) and thrown away at every candidate spot
                        // where it could not stand -- in daylight that is every
                        // monster spot, dozens of constructions a pass (mobSpawn
                        // spikes of 13-14 ms in log a3f443ce). The conditions
                        // that are certain to fail are tested on the block first;
                        // anything that can still pass goes through the full
                        // getCanSpawnHere() exactly as before.
                        if (dsiSpotCertainlyRejects(creatureType, spawnEntry->entityClass, world, x, y, z))
                            continue;
#endif
                        const auto factory = getEntityFactory().find(spawnEntry->entityClass);
                        if (factory == getEntityFactory().end())
                            return totalSpawned;

                        EntityLiving *entity = factory->second(world);
                        if (entity == nullptr)
                            return totalSpawned;

                        entity->setLocationAndAngles(spawnX, spawnY, spawnZ,
                                                     world->rand.nextFloat() * 360.0f, 0.0f);
                        if (entity->getCanSpawnHere())
                        {
                            if (world->spawnEntityInWorld(entity))
                            {
                                ++spawnedInGroup;
#if PLATFORM_DSI
                                ++dsiTypeLive;
                                ++dsiPassSpawned;
#endif
                                creatureSpecificInit(entity, world, spawnX, spawnY, spawnZ);
#if !PLATFORM_DSI && (PLATFORM_MOB_SPAWN_INTERVAL_TICKS > 1 || PLATFORM_MAX_LIVE_MOBS < 0x7fffffff)
                                ++liveMobs;
#endif
#if PLATFORM_DSI
                                if (dsiTypeLive >= typeCap || dsiPassSpawned >= dsiPassLimit)
                                    goto dsi_type_done;
#endif
                                if (spawnedInGroup >= entity->getMaxSpawnedInChunk())
                                    goto next_chunk;
                            }
                            else
                            {
                                delete entity;
                            }
                        }
                        else
                        {
                            delete entity;
                        }

                        totalSpawned += spawnedInGroup;
#if !PLATFORM_DSI && (PLATFORM_MOB_SPAWN_INTERVAL_TICKS > 1 || PLATFORM_MAX_LIVE_MOBS < 0x7fffffff)
                        if (liveMobs >= PLATFORM_MAX_LIVE_MOBS)
                            return totalSpawned;
#endif
                    }
                }

            next_chunk:
                ;
            }
        }
#if PLATFORM_DSI
    dsi_type_done:
        ;
#endif
    }

    return totalSpawned;
}


void SpawnerAnimals::performWorldGenSpawning(World *world, BiomeGenBase *biome,
                                              int_t x, int_t z, int_t width, int_t depth,
                                              Random &random)
{
    if (world == nullptr || biome == nullptr || width <= 0 || depth <= 0)
        return;
#if PLATFORM_DSI
    if (g_dsiLanSuppressSpawns)
        return;
    // No animals with terrain generated at night (see the natural spawner):
    // the day's natural spawns fill those chunks later.
    if (!world->isDaytime())
        return;
#endif

    std::vector<SpawnListEntry> *spawnList = biome->getSpawnableList(EnumCreatureType::creature);
    if (spawnList == nullptr || spawnList->empty())
        return;

#if PLATFORM_DSI
    // More animal groups per generated chunk (DSI_WORLDGEN_ANIMAL_CHANCE): the
    // world is explored a few chunks at a time here, and at vanilla's 10% a
    // walk could pass a dozen chunks without a single herd.
    while (random.nextFloat() < DSI_WORLDGEN_ANIMAL_CHANCE)
#else
    while (random.nextFloat() < biome->getSpawningChance())
#endif
    {
        if (PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX > 0 &&
            world->countEntities(EnumCreatureTypeTag::creature_tag) >= PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX)
            return;

        int_t totalWeight = 0;
        for (const SpawnListEntry &entry : *spawnList)
            totalWeight += entry.spawnRarityRate;
        if (totalWeight <= 0)
            return;

        int_t choice = world->rand.nextInt(totalWeight);
        const SpawnListEntry *selected = &spawnList->front();
        for (const SpawnListEntry &entry : *spawnList)
        {
            choice -= entry.spawnRarityRate;
            if (choice < 0)
            {
                selected = &entry;
                break;
            }
        }

        int_t groupCount = selected->minGroupCount +
            random.nextInt(1 + selected->maxGroupCount - selected->minGroupCount);
        if (PLATFORM_WORLDGEN_ANIMAL_GROUP_MAX > 0 && groupCount > PLATFORM_WORLDGEN_ANIMAL_GROUP_MAX)
            groupCount = PLATFORM_WORLDGEN_ANIMAL_GROUP_MAX;
        int_t spawnX = x + random.nextInt(width);
        int_t spawnZ = z + random.nextInt(depth);
        const int_t originX = spawnX;
        const int_t originZ = spawnZ;

        for (int_t member = 0; member < groupCount; ++member)
        {
            bool spawned = false;
            for (int_t attempt = 0; !spawned && attempt < 4; ++attempt)
            {
                const int_t spawnY = world->getTopSolidOrLiquidBlock(spawnX, spawnZ);
                if (canCreatureTypeSpawnAtLocation(EnumCreatureType::creature, world, spawnX, spawnY, spawnZ))
                {
                    const float fx = static_cast<float>(spawnX) + 0.5f;
                    const float fy = static_cast<float>(spawnY);
                    const float fz = static_cast<float>(spawnZ) + 0.5f;
                    auto factory = getEntityFactory().find(selected->entityClass);
                    if (factory != getEntityFactory().end())
                    {
                        EntityLiving *entity = factory->second(world);
                        if (entity != nullptr)
                        {
                            entity->setLocationAndAngles(static_cast<double>(fx), static_cast<double>(fy),
                                                         static_cast<double>(fz), random.nextFloat() * 360.0f, 0.0f);
                            if (world->spawnEntityInWorld(entity))
                            {
                                creatureSpecificInit(entity, world, fx, fy, fz);
                                spawned = true;
                            }
                            else
                            {
                                delete entity;
                            }
                        }
                    }
                }

                spawnX = JavaArithmetic::intAdd(spawnX, random.nextIntDifference(5));
                spawnZ = JavaArithmetic::intAdd(spawnZ, random.nextIntDifference(5));
                while (spawnX < x || spawnX >= x + width || spawnZ < z || spawnZ >= z + depth)
                {
                    spawnX = JavaArithmetic::intAdd(originX, random.nextIntDifference(5));
                    spawnZ = JavaArithmetic::intAdd(originZ, random.nextIntDifference(5));
                }
            }
        }
    }
}

bool SpawnerAnimals::canCreatureTypeSpawnAtLocation(const EnumCreatureType &type, World *world, int_t i, int_t j, int_t k)
{
    if (type.getCreatureMaterial() == Material::water)
        return world->getBlockMaterial(i, j, k)->getIsLiquid() && !world->isBlockNormalCube(i, j + 1, k);

    const int_t blockBelow = world->getBlockId(i, j - 1, k);
    return Block::isNormalCube(blockBelow)
        && blockBelow != Block::bedrock->blockID
        && !world->isBlockNormalCube(i, j, k)
        && !world->getBlockMaterial(i, j, k)->getIsLiquid()
        && !world->isBlockNormalCube(i, j + 1, k);
}

void SpawnerAnimals::creatureSpecificInit(EntityLiving *entity, World *world, float x, float y, float z)
{
    if (dynamic_cast<EntitySpider *>(entity) != nullptr && world->rand.nextInt(100) == 0)
    {
        EntitySkeleton *skeleton = new EntitySkeleton(world);
        skeleton->setLocationAndAngles((double)x, (double)y, (double)z, entity->rotationYaw, 0.0f);
        if (world->entityJoinedWorld(skeleton))
            skeleton->mountEntity(entity);
        else
            delete skeleton;
    }
    else if (EntitySheep *sheep = dynamic_cast<EntitySheep *>(entity))
    {
        sheep->setFleeceColor(EntitySheep::getRandomFleeceColor(world->rand));
    }
    else if (dynamic_cast<EntityOcelot *>(entity) != nullptr && world->rand.nextInt(7) == 0)
    {
        for (int_t kitten = 0; kitten < 2; ++kitten)
        {
            EntityOcelot *ocelot = new EntityOcelot(world);
            ocelot->setLocationAndAngles(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z),
                                         entity->rotationYaw, 0.0f);
            ocelot->setGrowingAge(-24000);
            if (!world->spawnEntityInWorld(ocelot))
                delete ocelot;
        }
    }
}

bool SpawnerAnimals::performSleepSpawning(World *world, std::vector<EntityPlayer*> &playerList)
{
    bool spawned = false;
    Pathfinder pathfinder(world);

    static const std::type_index nightSpawnEntities[] = {
        typeid(EntitySpider),
        typeid(EntityZombie),
        typeid(EntitySkeleton)
    };
    static const int_t nightSpawnCount = 3;

    for (EntityPlayer *player : playerList)
    {
        bool foundSpawn = false;
        int_t tries = 0;

        while (tries < 20 && !foundSpawn)
        {
            int_t bx = world->rand.nextIntOffset(MathHelper::floor_double(player->posX), 32);
            int_t bz = world->rand.nextIntOffset(MathHelper::floor_double(player->posZ), 32);
            int_t by = world->rand.nextIntOffset(MathHelper::floor_double(player->posY), 16);

            if (by < 1)   by = 1;
            if (by > WorldHeight::MAX_Y) by = WorldHeight::MAX_Y;

            int_t entityIdx = world->rand.nextInt(nightSpawnCount);
            int_t sy = by;

            while (sy > 2 && !world->isBlockNormalCube(bx, sy - 1, bz))
                sy--;
            while (!canCreatureTypeSpawnAtLocation(EnumCreatureType::monster, world, bx, sy, bz) && sy < by + 16 && sy < WorldHeight::HEIGHT)
                sy++;

            if (sy >= by + 16 || sy >= WorldHeight::HEIGHT)
            {
                tries++;
                continue;
            }

            float fx = (float)bx + 0.5f;
            float fy = (float)sy;
            float fz = (float)bz + 0.5f;

            auto factIt = getEntityFactory().find(nightSpawnEntities[entityIdx]);
            if (factIt == getEntityFactory().end()) { tries++; continue; }

            EntityLiving *entity = factIt->second(world);
            if (entity == nullptr) { tries++; continue; }

            entity->setLocationAndAngles((double)fx, (double)fy, (double)fz, world->rand.nextFloat() * 360.0f, 0.0f);

            bool entityJoined = false;
            if (entity->getCanSpawnHere())
            {
                PathEntity *path = pathfinder.createEntityPathTo(entity, player, 32.0f);
                if (path != nullptr && path->getCurrentPathLength() > 1)
                {
                    PathPoint *tip = path->getFinalPathPoint();
                    if (std::abs((double)tip->xCoord - player->posX) < 1.5 &&
                        std::abs((double)tip->zCoord - player->posZ) < 1.5 &&
                        std::abs((double)tip->yCoord - player->posY) < 1.5)
                    {
                        ChunkCoordinates *bedPos = BlockBed::getNearestEmptyChunkCoordinates(
                            world,
                            MathHelper::floor_double(player->posX),
                            MathHelper::floor_double(player->posY),
                            MathHelper::floor_double(player->posZ), 1);

                        if (bedPos == nullptr)
                            bedPos = new ChunkCoordinates(bx, sy + 1, bz);

                        entity->setLocationAndAngles(
                            (float)bedPos->x + 0.5f, (float)bedPos->y, (float)bedPos->z + 0.5f, 0.0f, 0.0f);

                        entityJoined = world->entityJoinedWorld(entity);
                        if (entityJoined)
                        {
                            creatureSpecificInit(entity, world,
                                (float)bedPos->x + 0.5f, (float)bedPos->y, (float)bedPos->z + 0.5f);

                            player->wakeUpPlayer(true, false, false);
                            entity->playLivingSound();

                            spawned = true;
                            foundSpawn = true;
                        }

                        delete bedPos;
                    }
                }
                delete path;
            }

            if (!entityJoined)
            {
                delete entity;
            }

            tries++;
        }
    }

    return spawned;
}
