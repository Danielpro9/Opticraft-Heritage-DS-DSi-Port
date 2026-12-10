#include "dsi/system/DsiMobDrawProfile.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include "dsi/DsiEarlyInit.h"
#endif
#include "RenderManager.h"
#include "Render.h"
#include "World.h"
#include "Block.h"
#include "FontRenderer.h"
#include "RenderEngine.h"
#include "ItemRenderer.h"
#include "GameSettings.h"
#include "EntityLiving.h"
#include "EntityMob.h"
#include "EntityAnimal.h"
#include "EntityCreature.h"
#include "EntityFlying.h"
#include "EntityWaterMob.h"
#include "EntityWeatherEffect.h"
#include "Entity.h"
#include "MathHelper.h"

#include "EntitySpider.h"
#include "RenderSpider.h"
#include "EntityPig.h"
#include "RenderPig.h"
#include "ModelPig.h"
#include "EntitySheep.h"
#include "RenderSheep.h"
#include "ModelSheep2.h"
#include "ModelSheep1.h"
#include "EntityCow.h"
#include "RenderCow.h"
#include "ModelCow.h"
#include "EntityWolf.h"
#include "RenderWolf.h"
#include "ModelWolf.h"
#include "EntityOcelot.h"
#include "RenderOcelot.h"
#include "ModelOcelot.h"
#include "EntityChicken.h"
#include "RenderChicken.h"
#include "ModelChicken.h"
#include "EntityCreeper.h"
#include "RenderCreeper.h"
#include "EntitySkeleton.h"
#include "RenderBiped.h"
#include "ModelSkeleton.h"
#include "EntityZombie.h"
#include "EntityPigZombie.h"
#include "ModelZombie.h"
#include "EntitySlime.h"
#include "RenderSlime.h"
#include "ModelSlime.h"
#include "EntityPlayer.h"
#include "EntityPlayerSP.h"
#include "EntityClientPlayerMP.h"
#include "EntityOtherPlayerMP.h"
#include "RenderPlayer.h"
#include "EntityGiantZombie.h"
#include "RenderGiantZombie.h"
#include "EntityGhast.h"
#include "RenderGhast.h"
#include "EntitySquid.h"
#include "RenderSquid.h"
#include "ModelSquid.h"
#include "ModelBiped.h"
#include "EntityPainting.h"
#include "RenderPainting.h"
#include "EntityArrow.h"
#include "RenderArrow.h"
#include "EntitySnowball.h"
#include "RenderSnowball.h"
#include "EntityEgg.h"
#include "Item.h"
#include "EntityFireball.h"
#include "RenderFireball.h"
#include "EntityItem.h"
#include "RenderItem.h"
#include "EntityTNTPrimed.h"
#include "RenderTNTPrimed.h"
#include "EntityFallingSand.h"
#include "RenderFallingSand.h"
#include "EntityMinecart.h"
#include "RenderMinecart.h"
#include "EntityBoat.h"
#include "RenderBoat.h"
#if !defined(DSI_NTR_BUILD)
#include "EntityFish.h"
#include "RenderFish.h"
#endif
#include "EntityLightningBolt.h"
#include "RenderLightningBolt.h"
#include "RenderEntity.h"
#include "EntityBlaze.h"
#include "RenderBlaze.h"
#include "EntityMagmaCube.h"
#include "RenderMagmaCube.h"
#include "EntitySilverfish.h"
#include "RenderSilverfish.h"
#include "EntitySnowman.h"
#include "RenderSnowMan.h"
#include "EntityVillager.h"
#include "RenderVillager.h"
#include "EntityMooshroom.h"
#include "RenderMooshroom.h"
#include "EntityEnderCrystal.h"
#include "RenderEnderCrystal.h"
#include "EntityGolem.h"
#include "EntityAgeable.h"
#include "EntityEnderman.h"
#include "EntityIronGolem.h"
#include "EntityXPOrb.h"
#include "RenderEnderman.h"
#include "RenderIronGolem.h"
#include "RenderXPOrb.h"
#include "EntityDragonBase.h"
#include "EntityDragon.h"
#include "RenderDragon.h"
#include "EntityCaveSpider.h"
#include "EntityEnderPearl.h"
#include "EntityEnderEye.h"
#include "EntityPotion.h"
#include "EntityExpBottle.h"
#include "EntitySmallFireball.h"
#include "OpenGlHelper.h"
#include <unordered_set>
#if defined(DSI_NTR_BUILD)
#include <new>
#include "dsi/DsiEarlyInit.h"
#include "platform/Log.h"
#endif

RenderManager* RenderManager::instance = nullptr;
double RenderManager::renderPosX = 0.0;
double RenderManager::renderPosY = 0.0;
double RenderManager::renderPosZ = 0.0;

RenderManager::RenderManager() {
    instance      = this;
    renderEngine  = nullptr;
    fontRenderer  = nullptr;
    worldObj      = nullptr;
    livingPlayer  = nullptr;
    itemRenderer  = nullptr;
    options       = nullptr;
    playerViewY   = 0.0f;
    playerViewX   = 0.0f;
    field_1222_l  = 0.0;
    field_1221_m  = 0.0;
    field_1220_n  = 0.0;
    registerRenderers();
}

RenderManager::~RenderManager()
{
    std::unordered_set<Render *> uniqueRenderers;
    for (const auto &pair : entityRenderMap)
    {
        if (pair.second != nullptr)
            uniqueRenderers.insert(pair.second);
    }
    for (Render *render : uniqueRenderers)
        delete render;
    entityRenderMap.clear();
    delete itemRenderer;
    itemRenderer = nullptr;
    if (instance == this)
        instance = nullptr;
}


#if defined(DSI_NTR_BUILD)
// Plain-DS build: ~60 renderers with their models are far more than the 1.4 MB
// heap can hold up front (std::bad_alloc in startGame on a real DS, 2026-11-05).
// Each one is built the first time an entity of its class is drawn.
#define DSI_LAZY_RENDERER(T, EXPR) lazyFactory[std::type_index(typeid(T))] = [](RenderManager *m) -> Render * { (void)m; return (EXPR); }

void RenderManager::registerRenderers() {
    DSI_LAZY_RENDERER(EntitySpider, new RenderSpider());
    DSI_LAZY_RENDERER(EntityCaveSpider, new RenderSpider());
    DSI_LAZY_RENDERER(EntityPig, new RenderPig(new ModelPig(), new ModelPig(0.5f), 0.7f));
    DSI_LAZY_RENDERER(EntitySheep, new RenderSheep(new ModelSheep2(), new ModelSheep1(), 0.7f));
    DSI_LAZY_RENDERER(EntityCow, new RenderCow(new ModelCow(), 0.7f));
    DSI_LAZY_RENDERER(EntityWolf, new RenderWolf(new ModelWolf(), 0.5f));
    DSI_LAZY_RENDERER(EntityOcelot, new RenderOcelot(new ModelOcelot(), 0.4f));
    DSI_LAZY_RENDERER(EntityChicken, new RenderChicken(new ModelChicken(), 0.3f));
    DSI_LAZY_RENDERER(EntityCreeper, new RenderCreeper());
    DSI_LAZY_RENDERER(EntitySkeleton, new RenderBiped(new ModelSkeleton(), 0.5f));
    DSI_LAZY_RENDERER(EntityZombie, new RenderBiped(new ModelZombie(), 0.5f));
    DSI_LAZY_RENDERER(EntityPigZombie, m->materialize(std::type_index(typeid(EntityZombie))));
    DSI_LAZY_RENDERER(EntitySlime, new RenderSlime(new ModelSlime(16), new ModelSlime(0), 0.25f));
    DSI_LAZY_RENDERER(EntityMagmaCube, new RenderMagmaCube());
    DSI_LAZY_RENDERER(EntityBlaze, new RenderBlaze());
    DSI_LAZY_RENDERER(EntitySilverfish, new RenderSilverfish());
    DSI_LAZY_RENDERER(EntitySnowman, new RenderSnowMan());
    DSI_LAZY_RENDERER(EntityVillager, new RenderVillager());
    DSI_LAZY_RENDERER(EntityMooshroom, new RenderMooshroom(new ModelCow(), 0.7f));
    DSI_LAZY_RENDERER(EntityEnderman, new RenderEnderman());
    DSI_LAZY_RENDERER(EntityIronGolem, new RenderIronGolem());
    DSI_LAZY_RENDERER(EntityXPOrb, new RenderXPOrb());
    DSI_LAZY_RENDERER(EntityDragon, new RenderDragon());
    DSI_LAZY_RENDERER(EntityPlayer, new RenderPlayer());
    DSI_LAZY_RENDERER(EntityPlayerSP, m->materialize(std::type_index(typeid(EntityPlayer))));
#if !defined(DSI_NTR_BUILD)
    DSI_LAZY_RENDERER(EntityClientPlayerMP, m->materialize(std::type_index(typeid(EntityPlayer))));
    DSI_LAZY_RENDERER(EntityOtherPlayerMP, m->materialize(std::type_index(typeid(EntityPlayer))));
#endif
    DSI_LAZY_RENDERER(EntityGiantZombie, new RenderGiantZombie(new ModelZombie(), 0.5f, 6.0f));
    DSI_LAZY_RENDERER(EntityGhast, new RenderGhast());
    DSI_LAZY_RENDERER(EntitySquid, new RenderSquid(new ModelSquid(), 0.7f));
    DSI_LAZY_RENDERER(EntityLiving, new RenderLiving(new ModelBiped(), 0.5f));
    DSI_LAZY_RENDERER(Entity, new RenderEntity());
    DSI_LAZY_RENDERER(EntityPainting, new RenderPainting());
    DSI_LAZY_RENDERER(EntityArrow, new RenderArrow());
    DSI_LAZY_RENDERER(EntitySnowball, new RenderSnowball(Item::snowball->getIconFromDamage(0)));
    DSI_LAZY_RENDERER(EntityEnderPearl, new RenderSnowball(Item::enderPearl->getIconFromDamage(0)));
    DSI_LAZY_RENDERER(EntityEnderEye, new RenderSnowball(Item::eyeOfEnder->getIconFromDamage(0)));
    DSI_LAZY_RENDERER(EntityEgg, new RenderSnowball(Item::egg->getIconFromDamage(0)));
    DSI_LAZY_RENDERER(EntityPotion, new RenderSnowball(154));
    DSI_LAZY_RENDERER(EntityExpBottle, new RenderSnowball(Item::expBottle->getIconFromDamage(0)));
    DSI_LAZY_RENDERER(EntityFireball, new RenderFireball(2.0f));
    DSI_LAZY_RENDERER(EntitySmallFireball, new RenderFireball(0.5f));
    DSI_LAZY_RENDERER(EntityItem, new RenderItem());
    DSI_LAZY_RENDERER(EntityTNTPrimed, new RenderTNTPrimed());
    DSI_LAZY_RENDERER(EntityFallingSand, new RenderFallingSand());
    DSI_LAZY_RENDERER(EntityMinecart, new RenderMinecart());
    DSI_LAZY_RENDERER(EntityBoat, new RenderBoat());
#if !defined(DSI_NTR_BUILD)
    DSI_LAZY_RENDERER(EntityFish, new RenderFish());
#endif
    DSI_LAZY_RENDERER(EntityLightningBolt, new RenderLightningBolt());
    DSI_LAZY_RENDERER(EntityEnderCrystal, new RenderEnderCrystal());
}

bool RenderManager::lookupRenderer(std::type_index type, Render *&out) {
    lastLookupFellBack = false;
    auto it = entityRenderMap.find(type);
    if (it != entityRenderMap.end()) {
        out = it->second;
        return true;
    }
    auto f = lazyFactory.find(type);
    if (f == lazyFactory.end()) return false;
    // Never take the last of the heap for a prettier model (the v6.43 fork keeps
    // 96 KB for chunk streaming and audio): a mob that does not fit is drawn with
    // the generic humanoid renderer, and tried again the next time one is looked
    // up. Players, items and the generic renderer itself are always built.
    const bool essential = type == std::type_index(typeid(EntityPlayer)) ||
        type == std::type_index(typeid(EntityLiving)) || type == std::type_index(typeid(EntityItem)) ||
        type == std::type_index(typeid(Entity));
    const unsigned ceiling = (unsigned)dsiGetHeapCeiling();
    const unsigned committed = (unsigned)dsiGetHeapCommitted();
    // Room is what the heap can still grow by PLUS what it already holds free
    // inside (log e13e5e6a: committed 1952/2040 KB with ~400 KB free inside, and a
    // pig drawn as a humanoid for lack of a "96 KB" that was really there).
    const unsigned headroom = (ceiling > committed ? ceiling - committed : 0u) + (unsigned)dsiGetHeapFreeInside() / 2u;
    Render *r = nullptr;
    bool built = false;
    if (essential || headroom >= 96u * 1024u) {
        try {
            r = f->second(this);
            built = true;
        } catch (const std::bad_alloc &) {
            MC_LOG_WARN("ntr.mob", "renderer allocation failed, generic fallback\n");
        }
    }
    if (!built) {
        Render *generic = nullptr;
        if (type != std::type_index(typeid(EntityLiving))) lookupRenderer(std::type_index(typeid(EntityLiving)), generic);
        out = generic;
        lastLookupFellBack = true;
        return true;
    }
    entityRenderMap[type] = r;
    if (r != nullptr) r->setRenderManager(this);
    out = r;
    return true;
}

Render *RenderManager::materialize(std::type_index type) {
    Render *r = nullptr;
    lookupRenderer(type, r);
    return r;
}
#else
void RenderManager::registerRenderers() {
    entityRenderMap[std::type_index(typeid(EntitySpider))] = new RenderSpider();
    entityRenderMap[std::type_index(typeid(EntityCaveSpider))] = new RenderSpider();
    entityRenderMap[std::type_index(typeid(EntityPig))] = new RenderPig(new ModelPig(), new ModelPig(0.5f), 0.7f);
    entityRenderMap[std::type_index(typeid(EntitySheep))] = new RenderSheep(new ModelSheep2(), new ModelSheep1(), 0.7f);
    entityRenderMap[std::type_index(typeid(EntityCow))] = new RenderCow(new ModelCow(), 0.7f);
    entityRenderMap[std::type_index(typeid(EntityWolf))] = new RenderWolf(new ModelWolf(), 0.5f);
    entityRenderMap[std::type_index(typeid(EntityOcelot))] = new RenderOcelot(new ModelOcelot(), 0.4f);
    entityRenderMap[std::type_index(typeid(EntityChicken))] = new RenderChicken(new ModelChicken(), 0.3f);
    entityRenderMap[std::type_index(typeid(EntityCreeper))] = new RenderCreeper();
    entityRenderMap[std::type_index(typeid(EntitySkeleton))] = new RenderBiped(new ModelSkeleton(), 0.5f);
    Render *zombieRenderer = new RenderBiped(new ModelZombie(), 0.5f);
    entityRenderMap[std::type_index(typeid(EntityZombie))] = zombieRenderer;
    entityRenderMap[std::type_index(typeid(EntityPigZombie))] = zombieRenderer;
    entityRenderMap[std::type_index(typeid(EntitySlime))] = new RenderSlime(new ModelSlime(16), new ModelSlime(0), 0.25f);
    entityRenderMap[std::type_index(typeid(EntityMagmaCube))] = new RenderMagmaCube();
    entityRenderMap[std::type_index(typeid(EntityBlaze))] = new RenderBlaze();
    entityRenderMap[std::type_index(typeid(EntitySilverfish))] = new RenderSilverfish();
    entityRenderMap[std::type_index(typeid(EntitySnowman))] = new RenderSnowMan();
    entityRenderMap[std::type_index(typeid(EntityVillager))] = new RenderVillager();
    entityRenderMap[std::type_index(typeid(EntityMooshroom))] = new RenderMooshroom(new ModelCow(), 0.7f);
    entityRenderMap[std::type_index(typeid(EntityEnderman))] = new RenderEnderman();
    entityRenderMap[std::type_index(typeid(EntityIronGolem))] = new RenderIronGolem();
    entityRenderMap[std::type_index(typeid(EntityXPOrb))] = new RenderXPOrb();
    entityRenderMap[std::type_index(typeid(EntityDragon))] = new RenderDragon();
    RenderPlayer *renderPlayer = new RenderPlayer();
    entityRenderMap[std::type_index(typeid(EntityPlayer))]         = renderPlayer;
    entityRenderMap[std::type_index(typeid(EntityPlayerSP))]       = renderPlayer;
#if !defined(DSI_NTR_BUILD)
    entityRenderMap[std::type_index(typeid(EntityClientPlayerMP))] = renderPlayer;
    entityRenderMap[std::type_index(typeid(EntityOtherPlayerMP))]  = renderPlayer;
#endif
    entityRenderMap[std::type_index(typeid(EntityGiantZombie))] = new RenderGiantZombie(new ModelZombie(), 0.5f, 6.0f);
    entityRenderMap[std::type_index(typeid(EntityGhast))] = new RenderGhast();
    entityRenderMap[std::type_index(typeid(EntitySquid))] = new RenderSquid(new ModelSquid(), 0.7f);
    entityRenderMap[std::type_index(typeid(EntityLiving))] = new RenderLiving(new ModelBiped(), 0.5f);
    entityRenderMap[std::type_index(typeid(Entity))] = new RenderEntity();
    entityRenderMap[std::type_index(typeid(EntityPainting))] = new RenderPainting();
    entityRenderMap[std::type_index(typeid(EntityArrow))] = new RenderArrow();
    entityRenderMap[std::type_index(typeid(EntitySnowball))] = new RenderSnowball(Item::snowball->getIconFromDamage(0));
    entityRenderMap[std::type_index(typeid(EntityEnderPearl))] = new RenderSnowball(Item::enderPearl->getIconFromDamage(0));
    entityRenderMap[std::type_index(typeid(EntityEnderEye))] = new RenderSnowball(Item::eyeOfEnder->getIconFromDamage(0));
    entityRenderMap[std::type_index(typeid(EntityEgg))] = new RenderSnowball(Item::egg->getIconFromDamage(0));
    entityRenderMap[std::type_index(typeid(EntityPotion))] = new RenderSnowball(154);
    entityRenderMap[std::type_index(typeid(EntityExpBottle))] = new RenderSnowball(Item::expBottle->getIconFromDamage(0));
    entityRenderMap[std::type_index(typeid(EntityFireball))] = new RenderFireball(2.0f);
    entityRenderMap[std::type_index(typeid(EntitySmallFireball))] = new RenderFireball(0.5f);
    entityRenderMap[std::type_index(typeid(EntityItem))] = new RenderItem();
    entityRenderMap[std::type_index(typeid(EntityTNTPrimed))] = new RenderTNTPrimed();
    entityRenderMap[std::type_index(typeid(EntityFallingSand))] = new RenderFallingSand();
    entityRenderMap[std::type_index(typeid(EntityMinecart))] = new RenderMinecart();
    entityRenderMap[std::type_index(typeid(EntityBoat))] = new RenderBoat();
#if !defined(DSI_NTR_BUILD)
    entityRenderMap[std::type_index(typeid(EntityFish))] = new RenderFish();
#endif
    entityRenderMap[std::type_index(typeid(EntityLightningBolt))] = new RenderLightningBolt();
    entityRenderMap[std::type_index(typeid(EntityEnderCrystal))] = new RenderEnderCrystal();

    for (auto& pair : entityRenderMap) {
        pair.second->setRenderManager(this);
    }
}

#endif

namespace
{
std::type_index parentEntityType(std::type_index type)
{
#define PARENT_OF(Derived, Base) if (type == std::type_index(typeid(Derived))) return std::type_index(typeid(Base))
    PARENT_OF(EntityCaveSpider, EntitySpider);
    PARENT_OF(EntitySpider, EntityMob);
    PARENT_OF(EntityPig, EntityAnimal);
    PARENT_OF(EntitySheep, EntityAnimal);
    PARENT_OF(EntityCow, EntityAnimal);
    PARENT_OF(EntityWolf, EntityAnimal);
    PARENT_OF(EntityOcelot, EntityAnimal);
    PARENT_OF(EntityChicken, EntityAnimal);
    PARENT_OF(EntityCreeper, EntityMob);
    PARENT_OF(EntitySkeleton, EntityMob);
    PARENT_OF(EntityPigZombie, EntityZombie);
    PARENT_OF(EntityZombie, EntityMob);
    PARENT_OF(EntityGiantZombie, EntityMob);
    PARENT_OF(EntityMob, EntityCreature);
    PARENT_OF(EntityAnimal, EntityCreature);
    PARENT_OF(EntityWaterMob, EntityCreature);
    PARENT_OF(EntityCreature, EntityLiving);
    PARENT_OF(EntityGhast, EntityFlying);
    PARENT_OF(EntityFlying, EntityLiving);
    PARENT_OF(EntitySlime, EntityLiving);
    PARENT_OF(EntityMagmaCube, EntitySlime);
    PARENT_OF(EntityBlaze, EntityMob);
    PARENT_OF(EntitySilverfish, EntityMob);
    PARENT_OF(EntitySnowman, EntityGolem);
    PARENT_OF(EntityIronGolem, EntityGolem);
    PARENT_OF(EntityGolem, EntityCreature);
    PARENT_OF(EntityVillager, EntityAgeable);
    PARENT_OF(EntityAgeable, EntityCreature);
    PARENT_OF(EntityMooshroom, EntityCow);
    PARENT_OF(EntityEnderman, EntityMob);
    PARENT_OF(EntityDragon, EntityDragonBase);
    PARENT_OF(EntityDragonBase, EntityLiving);
    PARENT_OF(EntityXPOrb, Entity);
    PARENT_OF(EntityEnderCrystal, Entity);
    PARENT_OF(EntityPlayer, EntityLiving);
    PARENT_OF(EntitySquid, EntityWaterMob);
    PARENT_OF(EntityLiving, Entity);
    PARENT_OF(EntityPainting, Entity);
    PARENT_OF(EntityArrow, Entity);
    PARENT_OF(EntitySnowball, Entity);
    PARENT_OF(EntityEnderPearl, Entity);
    PARENT_OF(EntityEnderEye, Entity);
    PARENT_OF(EntityEgg, Entity);
    PARENT_OF(EntityPotion, Entity);
    PARENT_OF(EntityExpBottle, Entity);
    PARENT_OF(EntitySmallFireball, EntityFireball);
    PARENT_OF(EntityFireball, Entity);
    PARENT_OF(EntityItem, Entity);
    PARENT_OF(EntityTNTPrimed, Entity);
    PARENT_OF(EntityFallingSand, Entity);
    PARENT_OF(EntityMinecart, Entity);
    PARENT_OF(EntityBoat, Entity);
#if !defined(DSI_NTR_BUILD)
    PARENT_OF(EntityFish, Entity);
#endif
    PARENT_OF(EntityLightningBolt, EntityWeatherEffect);
    PARENT_OF(EntityWeatherEffect, Entity);
#undef PARENT_OF
    return std::type_index(typeid(void));
}
}

Render *RenderManager::renderForBase(std::type_index type) {
#if defined(DSI_NTR_BUILD)
    return materialize(type);
#else
    return entityRenderMap[type];
#endif
}

Render* RenderManager::getEntityClassRenderObject(std::type_index classType) {
#if defined(DSI_NTR_BUILD)
    { Render *found = nullptr; if (lookupRenderer(classType, found)) return found; }
#else
    auto it = entityRenderMap.find(classType);
    if (it != entityRenderMap.end()) return it->second;
#endif
    if (classType == std::type_index(typeid(Entity))) return nullptr;

    const std::type_index parent = parentEntityType(classType);
    if (parent == std::type_index(typeid(void))) return nullptr;
    Render *render = getEntityClassRenderObject(parent);
    if (render != nullptr) entityRenderMap[classType] = render; // Java caches inherited resolution.
    return render;
}

Render* RenderManager::getEntityRenderObject(Entity* entity) {
    if (entity == nullptr) return nullptr;
#if PLATFORM_DSI
    if (entity->dsiRenderCache != nullptr) return static_cast<Render*>(entity->dsiRenderCache);
#endif
    const std::type_index type(typeid(*entity));
#if defined(DSI_NTR_BUILD)
    {
        Render *found = nullptr;
        if (lookupRenderer(type, found)) {
            // A stand-in renderer is never remembered on the entity: the real one is
            // looked up again the next time (a pig stayed a humanoid for its life).
            if (!lastLookupFellBack) entity->dsiRenderCache = found;
            return found;
        }
    }
#else
    auto exact = entityRenderMap.find(type);
    if (exact != entityRenderMap.end()) {
#if PLATFORM_DSI
        entity->dsiRenderCache = exact->second;
#endif
        return exact->second;
    }
#endif

    // Java recursively walks the superclass chain and caches the first renderer
    // found. Reproduce that behavior for subclasses not explicitly registered.
    Render *resolved = nullptr;
#define RESOLVE_BASE(T) if (resolved == nullptr && dynamic_cast<T*>(entity) != nullptr) resolved = renderForBase(std::type_index(typeid(T)))
    RESOLVE_BASE(EntityCaveSpider);
    RESOLVE_BASE(EntitySpider);
    RESOLVE_BASE(EntityPig);
    RESOLVE_BASE(EntitySheep);
    RESOLVE_BASE(EntityCow);
    RESOLVE_BASE(EntityWolf);
    RESOLVE_BASE(EntityOcelot);
    RESOLVE_BASE(EntityChicken);
    RESOLVE_BASE(EntityCreeper);
    RESOLVE_BASE(EntitySkeleton);
    RESOLVE_BASE(EntityPigZombie);
    RESOLVE_BASE(EntityZombie);
    RESOLVE_BASE(EntitySlime);
    RESOLVE_BASE(EntityMagmaCube);
    RESOLVE_BASE(EntityBlaze);
    RESOLVE_BASE(EntitySilverfish);
    RESOLVE_BASE(EntitySnowman);
    RESOLVE_BASE(EntityIronGolem);
    RESOLVE_BASE(EntityVillager);
    RESOLVE_BASE(EntityMooshroom);
    RESOLVE_BASE(EntityEnderman);
    RESOLVE_BASE(EntityDragon);
    RESOLVE_BASE(EntityXPOrb);
    RESOLVE_BASE(EntityEnderCrystal);
    RESOLVE_BASE(EntityPlayer);
    RESOLVE_BASE(EntityGiantZombie);
    RESOLVE_BASE(EntityGhast);
    RESOLVE_BASE(EntitySquid);
    RESOLVE_BASE(EntityPainting);
    RESOLVE_BASE(EntityArrow);
    RESOLVE_BASE(EntitySnowball);
    RESOLVE_BASE(EntityEnderPearl);
    RESOLVE_BASE(EntityEnderEye);
    RESOLVE_BASE(EntityEgg);
    RESOLVE_BASE(EntityPotion);
    RESOLVE_BASE(EntityExpBottle);
    RESOLVE_BASE(EntitySmallFireball);
    RESOLVE_BASE(EntityFireball);
    RESOLVE_BASE(EntityItem);
    RESOLVE_BASE(EntityTNTPrimed);
    RESOLVE_BASE(EntityFallingSand);
    RESOLVE_BASE(EntityMinecart);
    RESOLVE_BASE(EntityBoat);
#if !defined(DSI_NTR_BUILD)
    RESOLVE_BASE(EntityFish);
#endif
    RESOLVE_BASE(EntityLightningBolt);
    RESOLVE_BASE(EntityLiving);
    RESOLVE_BASE(Entity);
#undef RESOLVE_BASE
    entityRenderMap[type] = resolved;
#if PLATFORM_DSI
    entity->dsiRenderCache = resolved;
#endif
    return resolved;
}

void RenderManager::cacheActiveRenderInfo(World* world, RenderEngine* renderengine, FontRenderer* fontrenderer, EntityLiving* entityliving, GameSettings* gamesettings, float f) {
    worldObj = world;
    renderEngine = renderengine;
    options = gamesettings;
    livingPlayer = entityliving;
    fontRenderer = fontrenderer;
    if (entityliving->isPlayerSleeping()) {
        int i = world->getBlockId(MathHelper::floor_double(entityliving->posX), MathHelper::floor_double(entityliving->posY), MathHelper::floor_double(entityliving->posZ));
        if (i == Block::blockBed->blockID) {
            int j = world->getBlockMetadata(MathHelper::floor_double(entityliving->posX), MathHelper::floor_double(entityliving->posY), MathHelper::floor_double(entityliving->posZ));
            int k = j & 3;
            playerViewY = k * 90 + 180;
            playerViewX = 0.0f;
        }
    } else {
        playerViewY = entityliving->prevRotationYaw + (entityliving->rotationYaw - entityliving->prevRotationYaw) * f;
        playerViewX = entityliving->prevRotationPitch + (entityliving->rotationPitch - entityliving->prevRotationPitch) * f;
    }
    if (gamesettings->thirdPersonView == 2) {
        playerViewY += 180.0f;
    }
    field_1222_l = entityliving->lastTickPosX + (entityliving->posX - entityliving->lastTickPosX) * (double)f;
    field_1221_m = entityliving->lastTickPosY + (entityliving->posY - entityliving->lastTickPosY) * (double)f;
    field_1220_n = entityliving->lastTickPosZ + (entityliving->posZ - entityliving->lastTickPosZ) * (double)f;
}

void RenderManager::renderEntity(Entity* entity, float f) {
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    dsiMobDraw::g_active = !entity->isPlayer() && entity->isLiving();
    const std::uint64_t dsiMobT0 = dsiMobDraw::g_active ? dsiMobDraw::now() : 0;
#endif
#if PLATFORM_DSI
    // A mob that takes turns (World.cpp, dsiSpan) moves over its whole span.
    if (entity->dsiSpan > 1)
    {
        f = (static_cast<float>(entity->dsiSince) + f) / static_cast<float>(entity->dsiSpan);
        if (f > 1.0f)
            f = 1.0f;
    }
#endif
    double d = entity->lastTickPosX + (entity->posX - entity->lastTickPosX) * (double)f;
    double d1 = entity->lastTickPosY + (entity->posY - entity->lastTickPosY) * (double)f;
    double d2 = entity->lastTickPosZ + (entity->posZ - entity->lastTickPosZ) * (double)f;
    float f1 = entity->prevRotationYaw + (entity->rotationYaw - entity->prevRotationYaw) * f;
#if PLATFORM_DSI
    // Worked out at most every DSI_ENTITY_BRIGHTNESS_REUSE_TICKS ticks of the
    // entity's own clock: the look-up is a position floor, a chunk lookup and
    // a light read (~60 us a mob a frame), and light does not change in a
    // fifth of a second. A frozen far mob keeps its last value.
    int_t brightness;
    if (entity->dsiBrightValid &&
        (static_cast<std::uint32_t>(entity->ticksExisted - entity->dsiBrightTick)) < static_cast<std::uint32_t>(DSI_ENTITY_BRIGHTNESS_REUSE_TICKS))
    {
        brightness = entity->dsiBrightValue;
    }
    else
    {
        brightness = entity->getBrightnessForRender(f);
        entity->dsiBrightValue = brightness;
        entity->dsiBrightTick = entity->ticksExisted;
        entity->dsiBrightValid = true;
    }
#else
    int_t brightness = entity->getBrightnessForRender(f);
#endif
    if (entity->isBurning())
        brightness = 0xF000F0;
    int_t lightU = brightness % 65536;
    int_t lightV = brightness / 65536;
    OpenGlHelper::setLightmapTextureCoords(OpenGlHelper::lightmapTexUnit, (float)lightU, (float)lightV);
    renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    if (dsiMobDraw::g_active)
        dsiMobDraw::g_acc.mgr += dsiMobDraw::now() - dsiMobT0;
#endif
#if PLATFORM_DSI
    dsiSetMobDrawDmaCategory(entity->isLiving());
#endif
    renderEntityWithPosYaw(entity, d - renderPosX, d1 - renderPosY, d2 - renderPosZ, f1, f);
#if PLATFORM_DSI
    dsiSetMobDrawDmaCategory(false);
#endif
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    if (dsiMobDraw::g_active)
    {
        dsiMobDraw::g_acc.all += dsiMobDraw::now() - dsiMobT0;
        dsiMobDraw::g_active = false;
        if (++dsiMobDraw::g_acc.n >= 200)
            dsiMobDraw::report();
    }
#endif
}

void RenderManager::renderEntityWithPosYaw(Entity* entity, double d, double d1, double d2, float f, float f1) {
    Render* render = getEntityRenderObject(entity);
    if (render != nullptr) {
#if PLATFORM_DSI
        // Texturing can still be off from whatever was drawn before the entity
        // pass (the previous frame's lightmap/hand teardown disables it, and
        // nothing in front of the first entity turns it back on): real-hardware
        // log 675115d2 -- the first mob drawn in a frame had tex2d=0 and came
        // out solid white (two sheep: one white, one normal; dropped items and
        // chests the same), every later one tex2d=1. Entity renderers assume it
        // is on, as on every other backend.
        renderEnable(RenderCapability::Texture2D);
#endif
        render->doRender(entity, d, d1, d2, f, f1);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
        const std::uint64_t dsiShadowT0 = dsiMobDraw::g_active ? dsiMobDraw::now() : 0;
#endif
        render->doRenderShadowAndFire(entity, d, d1, d2, f, f1);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
        if (dsiMobDraw::g_active)
            dsiMobDraw::g_acc.shadow += dsiMobDraw::now() - dsiShadowT0;
#endif
    }
}

void RenderManager::setWorld(World* world) {
    worldObj = world;
}

double RenderManager::getDistanceToCamera(double d, double d1, double d2) {
    double d3 = d - field_1222_l;
    double d4 = d1 - field_1221_m;
    double d5 = d2 - field_1220_n;
    return d3 * d3 + d4 * d4 + d5 * d5;
}

FontRenderer* RenderManager::getFontRenderer() {
    return fontRenderer;
}
