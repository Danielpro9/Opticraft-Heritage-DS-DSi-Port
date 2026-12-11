#pragma once

#include "java/Type.h"
#include "java/String.h"
#include "java/Random.h"
#include <typeinfo>
#include <vector>
#include <cstdint>

#include "platform/PlatformConfig.h"
#include "platform/PlatformTuning.h"

#include "AxisAlignedBB.h"  // boundingBox is owned inline (by value)

class DataWatcher;
class World;
class Material;
class Vec3D;
class NBTTagCompound;
class NBTTagList;
class ItemStack;
class EntityItem;
class EntityPlayer;
class EntityLightningBolt;
class EntityLiving;
class DamageSource;

// net.minecraft.src.Entity
class Entity
{
public:
	Entity(World *world);
	virtual ~Entity();
#ifdef DSI_PLATFORM
	// True for an Entity that has been constructed and not yet destroyed: World's destructor
	// skips a dangling pointer left in one of its lists instead of deleting it twice.
	static bool dsiIsLive(const Entity *entity);
#endif

protected:
	virtual void entityInit() = 0;

	// Java calls entityInit() from the Entity constructor (virtual dispatch reaches the
	// subclass override). C++ can't virtual-dispatch from a base constructor, so each concrete
	// entity constructor must call ensureEntityInit() as its FIRST statement instead. The guard
	// makes it idempotent for delegating/multiple constructors (avoids DataWatcher duplicate-id).
	bool entityInitialized = false; // not in Java
	void ensureEntityInit()
	{
		if (!entityInitialized)
		{
			entityInitialized = true;
			entityInit();
		}
	}

public:
	DataWatcher *getDataWatcher();

	bool equals(Entity *obj);
	virtual bool isEntityEqual(Entity *entity);
	int_t hashCode();

protected:
	virtual void preparePlayerToSpawn();

public:
	virtual void setEntityDead();
	virtual void setDead() { setEntityDead(); }

protected:
	virtual void setSize(float f, float f1);
	void setRotation(float f, float f1);

public:
	virtual void setPosition(double d, double d1, double d2);
	void setAngles(float f, float f1);

	virtual void onUpdate();
	virtual void onEntityUpdate();

protected:
	virtual void setOnFireFromLava();
	virtual void kill();

public:
	bool isOffsetPositionInLiquid(double d, double d1, double d2);
	virtual void moveEntity(double d, double d1, double d2);

protected:
	virtual void playStepSound(int_t x, int_t y, int_t z, int_t blockId);
	virtual bool canTriggerWalking();
	virtual void updateFallState(double d, bool flag);

public:
	virtual AxisAlignedBB *getBoundingBox();

protected:
	virtual void dealFireDamage(int_t i);
	virtual void fall(float f);

public:
	bool isWet();
	void setFire(int_t seconds);
	void extinguish();
	virtual bool isInWater();
	virtual bool handleWaterMovement();
	bool isInsideOfMaterial(Material *material);
	virtual float getEyeHeight();
	virtual bool handleLavaMovement();
	void moveFlying(float f, float f1, float f2);
	virtual int_t getBrightnessForRender(float partialTick);
	virtual float getEntityBrightness(float f);
	virtual float getBrightness(float f) { return getEntityBrightness(f); }
	int_t getAir() const;
	void setAir(int_t value);
	virtual void setInWeb();
	void setWorld(World *world);
	void setPositionAndRotation(double d, double d1, double d2, float f, float f1);
	void setLocationAndAngles(double d, double d1, double d2, float f, float f1);
	void turnEntity(float yaw, float pitch);
	float getDistanceToEntity(Entity *entity);
	double getDistanceSq(double d, double d1, double d2);
	double getDistance(double d, double d1, double d2);
	double getDistanceSqToEntity(Entity *entity);
	virtual void onCollideWithPlayer(EntityPlayer *entityplayer);
	virtual void applyEntityCollision(Entity *entity);
	virtual void addVelocity(double d, double d1, double d2);

protected:
	void setBeenAttacked();

public:
	virtual bool attackEntityFrom(Entity *entity, int_t i);
	virtual bool attackEntityFrom(const DamageSource &source, int_t damage);
	virtual bool canBeCollidedWith();
	virtual bool canAttackWithItem();
	virtual bool canBePushed();
	virtual void addToPlayerScore(Entity *entity, int_t i);
	virtual bool isInRangeToRenderVec3D(Vec3D *vec3d);
	virtual bool isInRangeToRenderDist(double d);
	virtual const char *getEntityTexture();
	virtual const char *getTexture();
	virtual std::vector<Entity *> getParts() const;
	bool isImmuneToFire() const;

	bool addEntityID(NBTTagCompound *nbttagcompound);
	void writeToNBT(NBTTagCompound *nbttagcompound);
	void readFromNBT(NBTTagCompound *nbttagcompound);

protected:
	jstring getEntityString();
	virtual void readEntityFromNBT(NBTTagCompound *nbttagcompound) = 0;
	virtual void writeEntityToNBT(NBTTagCompound *nbttagcompound) = 0;

	NBTTagList *newDoubleNBTList(const double *ad, int_t count);
	NBTTagList *newFloatNBTList(const float *af, int_t count);

public:
	virtual float getShadowSize();
	EntityItem *dropItem(int_t i, int_t j);
	EntityItem *dropItemWithOffset(int_t i, int_t j, float f);
	EntityItem *entityDropItem(ItemStack *itemstack, float f);
	virtual bool isEntityAlive();
	virtual bool isEntityInsideOpaqueBlock();
	virtual bool interact(EntityPlayer *entityplayer);
	virtual AxisAlignedBB *getCollisionBox(Entity *entity);
	virtual void updateRidden();
	virtual void updateRiderPosition();
	virtual double getYOffset();
	virtual double getMountedYOffset();
	void mountEntity(Entity *entity);
	virtual void setPositionAndRotation2(double d, double d1, double d2, float f, float f1, int_t i);
	virtual float getCollisionBorderSize();
	virtual Vec3D *getLookVec();
	virtual void setInPortal();
	virtual void setVelocity(double d, double d1, double d2);
	virtual void handleHealthUpdate(byte_t byte0);
	virtual void func_48079_f(float yaw) {}
	virtual void performHurtAnimation();
	virtual void updateCloak();
	virtual void outfitWithItem(int_t i, int_t j, int_t k);
	virtual bool isBurning();
	bool isRiding();
	virtual bool isSneaking();
	void setSneaking(bool value);
	bool isSprinting();
	virtual void setSprinting(bool value);
	bool isEating();
	void setEating(bool value);

protected:
	bool getEntityFlag(int_t i);
	void setEntityFlag(int_t i, bool flag);
	bool getFlag(int_t i) { return getEntityFlag(i); }
	void setFlag(int_t i, bool value) { setEntityFlag(i, value); }

public:
	virtual void onStruckByLightning(EntityLightningBolt *entitylightningbolt);
	virtual void onKillEntity(EntityLiving *entityliving);

	// O(1) instanceof replacements – no RTTI needed
	virtual bool isLiving()   const { return false; }
	virtual bool isPlayer()   const { return false; }
	virtual bool isMob()      const { return false; }
	virtual bool isAnimal()   const { return false; }
	virtual bool isWaterMob() const { return false; }
	bool isAssignableTo(const std::type_info &type) const;
	// Concrete-type identity; each leaf class sets CLASS_ID and overrides this
	virtual int_t getEntityClassID() const { return 0; }
	virtual int_t getChunkRetentionRadius() const { return -1; }

#if PLATFORM_CACHE_ENTITY_CHUNK_EXISTENCE
	bool getCachedChunkExistence(int_t minChunkX, int_t minChunkZ, int_t maxChunkX, int_t maxChunkZ,
		std::uint32_t topologyVersion, bool &result) const
	{
		if (!chunkExistenceCacheValid || chunkExistenceCacheMinChunkX != minChunkX ||
			chunkExistenceCacheMinChunkZ != minChunkZ || chunkExistenceCacheMaxChunkX != maxChunkX ||
			chunkExistenceCacheMaxChunkZ != maxChunkZ || chunkExistenceCacheTopologyVersion != topologyVersion)
		{
			return false;
		}
		result = chunkExistenceCacheResult;
		return true;
	}

	void cacheChunkExistence(int_t minChunkX, int_t minChunkZ, int_t maxChunkX, int_t maxChunkZ,
		std::uint32_t topologyVersion, bool result)
	{
		chunkExistenceCacheMinChunkX = minChunkX;
		chunkExistenceCacheMinChunkZ = minChunkZ;
		chunkExistenceCacheMaxChunkX = maxChunkX;
		chunkExistenceCacheMaxChunkZ = maxChunkZ;
		chunkExistenceCacheTopologyVersion = topologyVersion;
		chunkExistenceCacheResult = result;
		chunkExistenceCacheValid = true;
	}

	void invalidateChunkExistenceCache()
	{
		chunkExistenceCacheValid = false;
	}
#endif

protected:
	virtual bool pushOutOfBlocks(double d, double d1, double d2);

private:
	static int_t nextEntityID;

public:
	int_t entityId;
	// Open to LAN: the host's entity id when this body is a mirror of an entity
	// the host owns (dropped item, mob); 0 for everything else.
	int_t dsiLanMirrorId = 0;
	double renderDistanceWeight;
	bool preventEntitySpawning;
	Entity *riddenByEntity;
	Entity *ridingEntity;
	World *worldObj;
	double prevPosX;
	double prevPosY;
	double prevPosZ;
	double posX;
	double posY;
	double posZ;
	double motionX;
	double motionY;
	double motionZ;
	float rotationYaw;
	float rotationPitch;
	float prevRotationYaw;
	float prevRotationPitch;
	// Owned inline: no per-entity heap allocation. boundingBox points at this and
	// keeps the existing AxisAlignedBB* API working for all call sites.
	AxisAlignedBB boundingBoxStorage;
	AxisAlignedBB *const boundingBox;
	bool onGround;
	bool isCollidedHorizontally;
	bool isCollidedVertically;
	bool isCollided;
	bool isAirBorne;
	bool beenAttacked;
	bool velocityChanged;
	bool isInWeb;
	bool field_9293_aM;
	bool isDead;
	float yOffset;
	float width;
	float height;
	float prevDistanceWalkedModified;
	float distanceWalkedModified;
	float fallDistance;
private:
	int_t nextStepDistance;
public:
	double lastTickPosX;
	double lastTickPosY;
	double lastTickPosZ;
	float ySize;
	float stepHeight;
	bool noClip;
	float entityCollisionReduction;
protected:
	Random rand;
public:
	int_t ticksExisted;
#if PLATFORM_DSI
	// isEntityInsideOpaqueBlock(): the block coordinates of the last position.
	std::uint32_t dsiOpaqueMemoKey[8] = {};
	int_t dsiOpaqueMemoBlocks[6] = {};
	bool dsiOpaqueMemoValid = false;
	// handleLavaMovement() answer for the box it was last asked about.
	int_t lavaMemoTick = -1;
	bool lavaMemoResult = false;
	double lavaMemoBox[6] = {};
#endif
	int_t fireResistance;
	int_t fire;
protected:
	int_t maxAir;
	bool inWater;
#if PLATFORM_DSI
	// Set by EntityLiving::onLivingUpdate() on a tick it skipped the physics of
	// a mob standing still (DSI_IDLE_MOB_PHYSICS_INTERVAL); the per-tick block
	// probes in onEntityUpdate() (water, suffocation, air) are skipped on the
	// same ticks.
	bool dsiIdleSleeping = false;
	bool dsiIdleProbeSkippable() const
	{
		return dsiIdleSleeping && (ticksExisted + entityId) % DSI_IDLE_MOB_PHYSICS_INTERVAL != 0;
	}
#endif
public:
#if PLATFORM_DSI
	// True for mobs that may be updated at a lower rate while far from the
	// player (World::updateEntityWithOptionalForce(), DSI_MOB_FAR_BLOCKS).
	virtual bool dsiThrottleableMob() const { return false; }
	// The Ender Dragon: drawn wherever it is (RenderGlobal), and frozen while
	// it is outside the chunks the player sees (World::updateEntityWithOptionalForce).
	virtual bool dsiBossOutsideViewFreeze() const { return false; }
	// World::dsiTickEntitiesAhead(): the update this entity already had for
	// the world's entity tick of this number (it is not updated again then).
	std::uint32_t dsiTickedAheadFor = 0;
	// A mob updated one tick in dsiSpan (the crowd's turns, World::
	// updateEntityWithOptionalForce()): dsiSince ticks have passed since its
	// last update. The renderer spreads the move of that update over the
	// span (RenderManager::renderEntity()), and the update moves it the
	// span's worth of ticks (EntityLiving::moveEntityWithHeading()), so it
	// walks at its real speed and smoothly instead of one step then a stop.
	std::uint8_t dsiSpan = 1;
	std::uint8_t dsiSince = 0;
	// One game tick of burning for a mob whose update was skipped by the
	// throttling above: the fire counter (and its 1 damage a second) only ever
	// advanced inside the mob's own update, so a mob set alight and then skipped
	// kept burning many times longer than the 8 seconds it is meant to (and a
	// mob frozen out of range burned until the player came back).
	void dsiTickFireWhileSkipped();
	// True for the only entities with a collision box other entities collide
	// with (boats, minecarts); see World::collectCollisionSweep.
	virtual bool dsiHasCollisionBox() const { return false; }
	// Render* RenderManager::getEntityRenderObject() resolved for this entity (its
	// class never changes and the manager lives for the whole run): skips a
	// type_index hash of the mangled class name on every draw.
	void *dsiRenderCache = nullptr;
	// Last brightness the renderer worked out for this entity, reused for a
	// few ticks (RenderManager::renderEntity()).
	int_t dsiBrightValue = 0;
	int_t dsiBrightTick = 0;
	bool dsiBrightValid = false;
#endif
	int_t heartsLife;
	int_t air;
private:
	bool isFirstUpdate;
public:
	jstring skinUrl;
	jstring cloakUrl;
protected:
	bool immuneToFire;
	DataWatcher *dataWatcher;
public:
	float entityBrightness;
private:
	double entityRiderPitchDelta;
	double entityRiderYawDelta;
public:
	bool addedToChunk;
	int_t chunkCoordX;
	int_t chunkCoordY;
	int_t chunkCoordZ;
	int_t serverPosX;
	int_t serverPosY;
	int_t serverPosZ;
	bool ignoreFrustumCheck;
#if PLATFORM_CACHE_ENTITY_CHUNK_EXISTENCE
private:
	int_t chunkExistenceCacheMinChunkX;
	int_t chunkExistenceCacheMinChunkZ;
	int_t chunkExistenceCacheMaxChunkX;
	int_t chunkExistenceCacheMaxChunkZ;
	std::uint32_t chunkExistenceCacheTopologyVersion;
	bool chunkExistenceCacheResult;
	bool chunkExistenceCacheValid;
#endif
};
