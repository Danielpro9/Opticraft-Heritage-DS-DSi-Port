#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include "java/Type.h"

#include "platform/RenderTerrainAPI.h"
#include "platform/PlatformConfig.h"
#include "Tessellator.h"
#ifdef DSI_PLATFORM
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#endif

class World;
class TileEntity;
class ICamera;
class Entity;
class AxisAlignedBB;
#if PLATFORM_PC_LEGACY
struct PcLegacyTerrainStaging;
#endif

// net.minecraft.src.WorldRenderer
#ifdef DSI_PLATFORM
// Bumped whenever a section renderer is created, destroyed or moved (layout)
// and, in addition, whenever one publishes new face connectivity (graph):
// RenderGlobal::updateDsiSectionVisibility() reuses its neighbour table and
// its walk result while neither changed (same inputs, same answer).
extern unsigned g_dsiSectionLayoutEpoch;
extern unsigned g_dsiSectionGraphEpoch;
#endif

class WorldRenderer
{
public:
#if PLATFORM_DSI
	// RAM held by this renderer's published meshes (RenderGlobal::dsiMeshRamBytes()).
	std::size_t dsiMeshRamBytes() const;
#endif
	WorldRenderer(World *world, std::vector<TileEntity *> *tileEntities, int_t posX, int_t posY, int_t posZ, int_t size, int_t glListId);
	~WorldRenderer();

	void setPosition(int_t x, int_t y, int_t z);
	void updateInFrustrum(ICamera *icamera);
	void updateRenderer();
	void markDirty();
#ifdef WII_PLATFORM
	// Wii mesh-cache eviction. Returns true only if this renderer was holding
	// recorded terrain geometry that has now been released.
	bool releaseDisplayListsForCache();

	// Whether releaseDisplayListsForCache() would free anything, without the
	// side effects of calling it. The eviction scan has to ask before it picks a
	// victim, because it keeps only the farthest candidate and gives up when
	// that one turns out to have nothing to release.
	//
	// Stricter than releaseDisplayListsForCache()'s own guard by the
	// isInitialized term: a renderer that has never been meshed has both
	// _skipRenderPass entries still false from the constructor, so it reads as
	// holding geometry and releasing it only marks it dirty again. That is a
	// rebuild of an empty distant section bought with an eviction slot and no
	// memory returned. setDontDraw() wants that clearing behaviour and keeps
	// calling releaseDisplayListsForCache() directly, so its guard is unchanged.
	bool holdsRecordedTerrain() const;
#endif
#if PLATFORM_PC
	void callOcclusionQueryList();
	int_t getGLCallListForPass(int_t pass);
#endif
#if defined(WII_PLATFORM) || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
	void renderExtraTerrainMeshes(int_t pass);
#endif
#ifdef DSI_PLATFORM
	// Draws this section's already-captured terrain mesh for one pass (the
	// generic RenderStaticMesh path -- see platform/RenderStaticMesh.cpp --
	// since the DS 3D engine has neither OpenGL display lists nor a native
	// terrain pipeline like Wii's GX one). Applies the same posXClip/Y/Z
	// chunk-local translate PC bakes into its display list and Wii applies in
	// renderExtraTerrainMeshes(); RenderList::render() (src/dsi/minecraft/
	// RenderList.cpp) has already applied the coarser origin-to-viewer
	// translate around every renderer in its batch, exactly as it does for PC
	// and Wii. Returns false (and draws nothing) when the section is out of
	// frustum, was never built, or this pass has no geometry.
	bool drawCapturedTerrain(int_t pass);
	// Called a few renderers at a time by RenderGlobal's periodic sweep
	// (dsiSweepStuckTerrainRetries()), not every renderer every frame --
	// see dsiLiveRetryState's own comment (below, private section) for why
	// this exists and why it is safe to call on a section whose mesh is
	// being drawn every frame. A cheap no-op on a renderer with nothing
	// stuck to retry.
	void dsiRetryStuckLiveMesh();
	// Whether this section's mesh for that pass can contain texels an alpha
	// test would reject (leaves, glass panes, ...), as reported by
	// RenderBlocks::usedAlphaTestedTexture while it was built -- same signal
	// Wii's own terrainPassNeedsAlphaTest() (WorldRendererWii.cpp) already
	// reads, just ported to DSi's own build/publish fields (dsiBuildNeeds
	// AlphaTest/dsiPassNeedsAlphaTest, private section below) since DSi's
	// build pipeline is its own, separate from Wii's. False means every
	// quad in this pass is fully opaque with nothing to alpha-test, which is
	// what lets dsi/minecraft/RenderList.cpp draw it before the alpha-tested
	// sections: their solid geometry lands in the depth buffer first, so the
	// GPU's ordinary depth test can reject already-hidden fragments in the
	// alpha-tested group behind them. Conservative: an unbuilt or
	// out-of-range pass answers true (same as Wii's own comment says).
	bool terrainPassNeedsAlphaTest(int_t pass) const;
	// PS2's section-to-section visibility graph culling
	// (Ps2SectionVisibility.cpp/Ps2SectionOcclusion.cpp), ported to DSi --
	// see RenderGlobal::updateDsiSectionVisibility()'s own comment for the
	// per-frame BFS this feeds, and dsiBuildOpaqueBits's own comment
	// (private section, below) for how the per-section flood-fill this
	// answers from gets its input. Which of this section's 6 faces connect
	// to which others through open air, as dsiPublishedVisibility[entryFace]
	// (a bitmask of exit faces) already has it from the last build's
	// DsiSectionVisibility::build() call. Out-of-range answers "every exit
	// open" (all 6 bits set) -- same fail-open default Ps2SectionOcclusion's
	// own kAllFaces default uses, so an unbuilt/edge-case section can never
	// wrongly occlude a neighbour.
	std::uint8_t dsiVisibleFacesFrom(int_t face) const;
	// Whether RenderGlobal::updateDsiSectionVisibility()'s last BFS from the
	// camera's own section reached this one through open air. Starts true
	// (fail open, same as PS2's ps2CpuVisible) so a renderer that has never
	// been visited by that BFS -- not yet built, or DSI_CPU_SECTION_OCCLUSION
	// off -- is never wrongly culled.
	bool dsiCpuVisible = true;
	// This frame's software depth test (DsiDepthOcclusion, run right after
	// that BFS) found solid terrain in front of all of this section. Draw
	// only: the rebuild scheduler keeps reading dsiCpuVisible.
	bool dsiDepthOccluded = false;
	bool dsiIsInitialized() const { return isInitialized; }
	// Quads of the published opaque + translucent meshes (both paths).
	int dsiLiveQuadCount() const;
	// Occluder boxes of solid opaque cubes from the last publish
	// (DsiDepthOcclusion::buildOccluders()), valid for the section origin
	// they were built at. malloc'd, exactly dsiOccluderCount entries.
	std::uint32_t *dsiOccluders = nullptr;
	std::uint8_t dsiOccluderCount = 0;
	int dsiOccluderOriginX = 0, dsiOccluderOriginY = 0, dsiOccluderOriginZ = 0;
	// The opacity map dsiPublishedVisibility and the occluders were built
	// from, as a 64-bit digest (with its cell count), and how many occluders
	// that build found: a build whose map is the same (a light-only rebuild,
	// a torch or flower placed) keeps both instead of working them out again.
	// A tile entity being freed (RenderGlobal::doNothingWithTileEntity()): out
	// of the list a build under way collected too.
	void dsiForgetBuildTileEntity(TileEntity *te);
	// Everything a build reads from the world (the ids, metadata and light of
	// the 3x3x3 sections around it, by ExtendedBlockStorage::dsiUid/
	// dsiWriteSerial) and how the viewer's distance enters it, as of the start
	// of the build that made the published mesh: a build whose inputs are the
	// same would make the same mesh, so it is skipped (dsiBuildRendererStep()).
	std::uint32_t dsiInputDigest[2] = {0u, 0u};
	bool dsiInputDigestValid = false;
	std::uint32_t dsiBuildInputDigest[2] = {0u, 0u};
	int dsiBuildCamClass = 0;  // -1 until the build's first step, 0 = the viewer's distance mattered
	int dsiInputCamClass = 0;
	bool dsiDigestPrecomputed = false; // dsiBuildInputDigest already holds this build's
	void dsiComputeInputDigest(std::uint32_t out[2]) const;
	void dsiForgetInputs() { dsiInputDigestValid = false; }
	std::uint32_t dsiOpacityDigest[2] = {0u, 0u};
	bool dsiOpacityDigestValid = false;
	std::uint8_t dsiOpacityOccluders = 0;
	// True when this section's published opaque meshes reference per-tile
	// textures that no longer exist (the tile cache moved to a new epoch) or
	// had to leave tiled quads out: the same sweep then queues a rebuild.
	bool dsiHasStaleTileParts() const;
#endif
#if defined(WII_PLATFORM) || defined(PS2_PLATFORM) || defined(DSI_PLATFORM) || PLATFORM_PC_LEGACY
	bool isTerrainBuildInProgress() const;
#ifdef PS2_PLATFORM
	// Drops an in-flight build and returns its staging lease. The renderer
	// stays dirty and restarts from scratch on a later scheduler step.
	void abandonTerrainBuild();
#endif
	// A dirty mark caused by a light value change. With
	// PLATFORM_COALESCE_MESH_REBUILDS an active build keeps going and is
	// rebuilt once more after it completes, instead of restarting on every
	// frame of a light propagation (a torch is several frames of them).
	void markDirtyFromLighting();
	// Set by RenderGlobal for a block change next to the player; the scheduler
	// runs these ahead of streaming work and to completion.
	bool urgentRebuild = false;
#ifdef DSI_PLATFORM
	// World::DsiMark* bits: why this section was marked since its last build
	// started, and what the build under way answers (rebuild causes line).
	std::uint8_t dsiDirtyReasons = 0;
	// When a world tick (grass, leaves, water...) first dirtied it: such
	// rebuilds away from the player are batched (RenderGlobal::updateRenderers()).
	std::uint64_t dsiTickMarkUs = 0;
	std::uint8_t dsiBuildReasons = 0;
#endif
#ifdef DSI_PLATFORM
	// RenderGlobal's "underground beyond the near ring" test (radius 2-3):
	// the lowest surface of this column's chunk and its four neighbours,
	// refreshed when chunks load/unload or every few seconds. -1 = unknown.
	int_t dsiMinSurfaceY = -1;
	std::uint32_t dsiSurfaceTopology = 0;
	unsigned dsiSurfaceFrame = 0;
#endif
#if (PLATFORM_PS2 && MC_LOG_LEVEL >= 2) || PLATFORM_DSI
	// Monotonic microseconds at the edit that set urgentRebuild; the urgent lane
	// logs the edit-to-publish latency against it.
	uint64_t urgentMarkUs = 0;
#endif
#if PLATFORM_DSI
	// Soft (non-player) dirty marks since this section's last build started,
	// in monotonic microseconds; 0 = none. A section that already shows a
	// mesh waits for them to settle before it is rebuilt (the DSi branch of
	// RenderGlobal::updateRenderers(), DSI_SOFT_REBUILD_SETTLE_US): light
	// spreading out of a freshly generated chunk re-dirties the same sections
	// frame after frame, and every one of those marks used to cost a whole
	// ~37 ms rebuild.
	uint64_t dsiFirstSoftMarkUs = 0;
	// A section already on screen whose chunk still gets decorated by its
	// neighbours: its rebuilds wait for that (RenderGlobal.cpp,
	// dsiRebuildAwaitsDecoration()). Its first build never waits.
	uint64_t dsiDecorationHoldSinceUs = 0;
	unsigned dsiDecorationCheckFrame = 0;
	bool dsiDecorationSettled = false;
	uint64_t dsiLastSoftMarkUs = 0;
	// Outside the vertical band around the player's feet (RenderGlobal.cpp,
	// dsiOutsideYBand()): not drawn. Kept with hysteresis.
	bool dsiYBandHidden = false;
#endif
#if PLATFORM_PS2 && MC_LOG_LEVEL >= 2
	// Times an active (partial) build was discarded; the urgent-lane log reads
	// the delta to tell a restarted build from a slow one.
	unsigned int ps2BuildRestarts = 0;
#endif
	bool lastTerrainBuildStepDidWork() const;
#ifdef DSI_PLATFORM
	// True while this section waits for a source chunk and no chunk has been
	// loaded or unloaded since it asked (see dsiWaitTopology): a build step
	// would return at once.
	bool dsiWaitsForChunks(std::uint32_t topology) const { return topology != 0u && dsiWaitTopology == topology; }
#endif
#if PLATFORM_PC_LEGACY || PLATFORM_PS2 || PLATFORM_WII || PLATFORM_DSI
	bool hasPublishedTerrain() const { return isInitialized; }
#endif
#if PLATFORM_PC_LEGACY
	std::uint8_t pcLegacyVisibleFacesFrom(int_t face) const;
	bool pcLegacyCpuVisible = true;
#endif
#endif
#ifdef PS2_PLATFORM
	bool terrainSourcesReady() const;
	bool needsRebuildForPublishedChunk(int_t chunkX, int_t chunkZ) const;
	// The renderer whose completed build currently owns the single publish
	// pipeline (face sort + VU0 pack), or null. Another completed section
	// waits at publish until it is released; the urgent lane in
	// RenderGlobal::updateRenderers steps the owner first so an edit is not
	// held behind a streaming section's pack.
	static WorldRenderer *ps2PublishOwnerRenderer();
	std::uint8_t ps2VisibleFacesFrom(int_t face) const;
	bool ps2CpuVisible = true;
#endif
#ifdef WII_PLATFORM
	int_t getTerrainHandleForPass(int_t pass) const;

	// Whether this section's mesh for that pass can contain texels the alpha
	// test rejects, as reported by RenderBlocks while it was built. False means
	// the pass may run with the alpha test off, which is what lets GX reject
	// fragments against Z before texturing them. Conservative: an unbuilt or
	// out-of-range pass answers true.
	bool terrainPassNeedsAlphaTest(int_t pass) const;
#endif

#ifdef PS2_PLATFORM
	void renderPassImmediate(int_t pass);
	void renderPassCached(int_t pass);
	// Interpolated eye position for this terrain pass, in world coordinates. It
	// feeds both face-bucket culling and the section-to-camera translation. The
	// native backend also snapshots projection*modelview here once, before the
	// visible-section loop, so individual chunks never touch the GL matrix stack.
	static void setTerrainViewerPosition(double x, double y, double z);

	// True when the last completed build step actually meshed blocks. False
	// means it returned early on the generation gate (a source chunk is still
	// missing), which costs almost nothing and must not consume a slot of the
	// per-frame meshing budget. See RenderGlobal::updateRenderers.
	// Bytes this renderer holds for mesh storage, counting CAPACITY rather than
	// size: setDontDraw() and the completion swap both deliberately retain
	// capacity to avoid re-allocating on a heap that fragments, so capacity is
	// what the allocator is really keeping out of circulation.
	size_t terrainMeshRamBytes() const;

	// Adds this renderer's four owned buckets to out; does not clear it, so a
	// caller can accumulate over the grid. The summed figure could not answer
	// the question it was added for -- it tracked the whole of the arena's
	// growth without saying whether that was geometry (scales with vertex
	// count) or face-group ranges (scale with atlas fragmentation).
	// RenderTerrainMeshRam::stagingPool is pool-wide and is filled by
	// RenderGlobal, never here.
	void addTerrainMeshRam(RenderTerrainMeshRam &out) const;
	static size_t sharedOpaquePublishScratchRamBytes();

	// Release retained capacity that belongs to a renderer with no published
	// terrain. This never touches an active build or a visible live mesh.
	size_t trimPs2UnusedMeshCapacity();

	// Drop the published mesh of an off-screen renderer selected by RenderGlobal's
	// global mesh budget. The renderer stays at the same world position and is
	// marked dirty so it can rebuild when it becomes relevant again.
	size_t releasePs2PublishedMeshForBudget();
#endif

	bool skipAllRenderPasses();
	bool skipRenderPass(int_t pass);
	float distanceToEntitySquared(Entity *entity);
	void setDontDraw();
	void detachFromWorld();
	void cleanup();

	static int_t chunksUpdated;

	// Public fields matching Java
	World *worldObj;
	bool needsUpdate;
	bool queuedForUpdate = false;
	bool isChunkLit;
#if PLATFORM_PC
	bool isWaitingOnOcclusionQuery;
#endif
	bool isVisible;
	bool isInFrustum;
#if PLATFORM_PC || PLATFORM_PS2
	// Stronger than isInFrustum: PS2 uses it for its clip fast path and desktop
	// Fancy Occlusion uses it to avoid querying boxes that cross a frustum plane.
	bool isFullyInFrustum;
#endif
#if PLATFORM_PC
	bool isVisibleFromPosition;
	double visibleFromX;
	double visibleFromY;
	double visibleFromZ;
	int_t glOcclusionQuery;
#endif
	int_t chunkIndex;

	int_t posX;
	int_t posY;
	int_t posZ;
	int_t sizeWidth;
	int_t sizeHeight;
	int_t sizeDepth;

	// Center positions (posX + size/2) for distance calc
	int_t posXPlus;
	int_t posYPlus;
	int_t posZPlus;

	// Clip positions (i & 0x3ff)
	int_t posXClip;
	int_t posYClip;
	int_t posZClip;

	// Offsets (i - posXClip) — used by RenderGlobal for translation
	int_t posXMinus;
	int_t posYMinus;
	int_t posZMinus;

	AxisAlignedBB *rendererBoundingBox;

	// Tile entities with special renderers collected during updateRenderer()
	std::vector<TileEntity *> tileEntityRenderers;
#if PLATFORM_PC_LEGACY
	std::vector<TileEntity *> pcLegacyStaticTileEntityRenderers;
#endif

private:
#if PLATFORM_PC
	int_t glRenderList;
	bool needsOcclusionBoxUpdate;
	void updateOcclusionBox();
#endif
#if defined(WII_PLATFORM) || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
	// OptiFine CTM atlases are kept as backend-neutral captured meshes. The
	// normal terrain mesh remains on /terrain.png; these groups are replayed
	// after it with their own texture binding.
	std::vector<TessellatorTextureMesh> extraTextureMeshes[2];
#endif
#ifdef WII_PLATFORM
	// Native GX geometry uses an opaque handle namespace independent from
	// OpenGL display-list names. Two handles are live and two are staging so a
	// rebuild can publish atomically without touching the currently visible mesh.
	RenderTerrainChunkHandles terrainChunkHandles;

	// Published alongside terrainChunkHandles.live, and staged next to the mesh
	// it describes so the two can never disagree about the same geometry.
	bool wiiPassNeedsAlphaTest[2];
	bool wiiBuildNeedsAlphaTest[2];

	// Incremental Wii mesh build state. CPU-side vertices accumulate over bounded
	// block steps while the currently published GX lists remain visible. Staging
	// lists are compiled only after a whole pass is complete and swapped atomically.
	std::vector<int_t> wiiBuildRawBuffer[2];
	std::vector<TessellatorTextureMesh> wiiBuildExtraTextureMeshes[2];
	int_t wiiBuildVertexCount[2];
	bool wiiBuildHasTexture[2];
	bool wiiBuildHasColor[2];
	bool wiiBuildHasBrightness[2];
	bool wiiBuildDrew[2];
	bool wiiBuildActive;
	// Snapshot of the ChunkCache source columns used by the staging mesh. If a
	// streamed neighbour appears or disappears between incremental steps, the
	// partial mesh must restart instead of mixing both source states.
	unsigned int wiiBuildSourceAvailability;
	bool wiiBuildSourceAvailabilityValid;
	int_t wiiBuildPass;
	int_t wiiBuildCursor;
	bool wiiBuildHasPass1;
	bool wiiBuildChunkLit;
	bool wiiBuildDirtyDuringBuild;
	bool wiiStepDidWork;
	std::vector<TileEntity *> wiiBuildTileEntityRenderers;

	void wiiResetBuildState();
	void wiiBeginBuildState();
	bool wiiBuildRendererStep(int_t blockBudget);
#endif
	bool isInitialized;
	bool _skipRenderPass[2];
#ifdef PS2_PLATFORM
	std::vector<int_t> ps2RawBuffer[2];
	int_t ps2VertexCount[2];
	int_t ps2DrawMode[2];
	bool ps2HasTexture[2];
	bool ps2HasColor[2];
	bool ps2HasNormals[2];

	// Incremental PS2 mesh build state.  Active cache remains visible while the
	// staging buffers are filled over multiple frames.
	//
	// The staging pair is leased from terrain staging pool rather than owned here:
	// only a renderer with a build in progress needs one, and the grid is far
	// larger than the number of concurrent builds. ps2BuildStagingSlot is
	// RENDER_TERRAIN_STAGING_INVALID_SLOT whenever no build is active, and every path
	// that abandons a build must return the slot or terrain streaming stalls
	// for good. ps2BuildBuffers() is null exactly when no slot is held, so a
	// missing lease faults at the use site instead of corrupting another
	// renderer's staging mesh.
	int ps2BuildStagingSlot;
	std::vector<int_t> *ps2BuildBuffers() const;
	std::vector<TessellatorTextureMesh> ps2BuildExtraTextureMeshes[2];
	int_t ps2BuildVertexCount[2];
	int_t ps2BuildDrawMode[2];
	bool ps2BuildHasTexture[2];
	bool ps2BuildHasColor[2];
	bool ps2BuildHasNormals[2];
	bool ps2BuildDrew[2];
	bool ps2BuildActive;
	// Bitset of the 2x2--3x3 ChunkCache source columns that existed when the
	// current staging mesh began. A change invalidates only this active build.
	unsigned int ps2BuildSourceAvailability;
	bool ps2BuildSourceAvailabilityValid;
	unsigned int ps2MissingNeighbourMask;
	int_t ps2BuildPass;
	int_t ps2BuildCursor;
	// Which greedy face direction the opaque pass will sweep next, 0..6.
	// PS2_GREEDY_FACE_COUNT means the greedy stage of this build is finished and
	// the per-block loop owns the remaining budget.
	int_t ps2BuildGreedyFace;
	// First unprocessed plane (0..15) inside ps2BuildGreedyFace. Greedy merging
	// never crosses face planes, so this can time-slice a direction exactly.
	int_t ps2BuildGreedySlice;
	std::vector<TileEntity *> ps2BuildTileEntityRenderers;

	// Atlas-tile / face-direction / spatial-cluster ranges of the live opaque
	// mesh, produced by ps2_mesh_sort_faces at build completion. Only pass 0 is
	// reordered; pass 1 is blended and needs its original back-to-front order.
	RenderTerrainBackendCache ps2TerrainCache;

	// Set during the pass-0 sweep when any block in the section renders in pass
	// 1. When it stays false the pass-1 sweep is skipped entirely instead of
	// walking all 4096 blocks to emit nothing -- which is what the FRAME log's
	// "terrain pass1 withGeom=0" meant it was doing on every section.
	bool ps2BuildHasPass1;
	bool ps2BuildDirtyDuringBuild;
	std::array<std::uint64_t, 64> ps2BuildOpaqueBits;
	int_t ps2BuildOpaqueCount;
	std::uint8_t ps2PublishedVisibility[6];

	// See lastTerrainBuildStepDidWork().
	bool ps2StepDidWork;

	void ps2ResetBuildState();
	// False when the staging pool is full. The caller must not treat the build
	// as started in that case; it retries on a later frame.
	bool ps2BeginBuildState();
	bool ps2BuildRendererStep(int_t blockBudget);
#endif
#ifdef DSI_PLATFORM
	// DSi terrain build state. Incremental like Wii's/PS2's (see
	// PLATFORM_CHUNK_BUILD_BLOCKS_PER_STEP -- DsiWorldTuning.h/PlatformGameTuning.h
	// deliberately fold DSi into PS2's per-frame chunk-build budget, not the
	// desktop's single-shot one), but there is no native GX/VU/VRAM-handle path
	// to publish into: the compiled mesh per pass is the generic captured-RAM
	// RenderStaticMesh (platform/RenderStaticMesh.cpp), the same mechanism
	// RenderGlobal already uses for the sky/star meshes. "Incremental" here
	// means only "resumed across several updateRenderer() calls on the single
	// main thread" -- src/dsi/compat's <thread>/<mutex> shims are not real
	// threads, and nothing here spawns one; this is cooperative resumption
	// exactly like WII_PLATFORM's build state below, not background work.
	//
	// dsiLiveMesh is what drawCapturedTerrain() replays every frame.
	// dsiStagingMesh is compiled per pass as that pass's block loop finishes,
	// but only swapped into dsiLiveMesh once BOTH passes of a build are done
	// (see the end of dsiBuildRendererStep()), so a section either shows its
	// old mesh whole or its new mesh whole -- never a mix of an updated pass 0
	// against a stale pass 1.
	RenderStaticMesh dsiLiveMesh[2];

	// Second, parallel mesh per pass for terrain-fast-path quads
	// (Tessellator::addAxisAlignedUnitFaceWithUVFast() and friends) that were
	// already resident-texture-checked and converted to the DS GPU's v16/t16
	// fixed-point format at BUILD time (Tessellator::captureFastPreconverted(),
	// RenderAPI_DSI.cpp's dsiPackFastTerrainVertex()) instead of staying in
	// float form for a later repack pass to convert. Kept separate from
	// dsiLiveMesh/dsiStagingMesh rather than merged into them because
	// positionIsV16/texCoordIsT16 are whole-mesh flags: a section's ordinary
	// per-block/decoration geometry (crossed grass, AO-enabled faces, a
	// non-resident-texture fallback, ...) still needs the float path and the
	// full repack, so it cannot share one buffer with content that is
	// unconditionally already-converted. Drawn as an extra pass right after
	// the normal mesh in drawCapturedTerrain(), under the same section-local
	// transform. See dsiRepackStageFast's own comment for why this mesh
	// starts repack at stage 1, not 0.
	RenderStaticMesh dsiLiveMeshFast[2];
	int_t dsiBuildVertexCountFast[2];
	// The fast stream of the pass being built, compiled to GX records as it
	// is emitted (Tessellator::compileFastPreconverted()); moved into
	// dsiStagingMeshFast[] when the pass ends.

	int_t dsiBuildVertexCount[2];
	bool dsiBuildHasTexture[2];
	bool dsiBuildHasColor[2];
	bool dsiBuildHasBrightness[2];
	// Accumulated across every dsiBuildRendererStep() call this pass's build
	// touches (RenderBlocks is reconstructed fresh each call, so this has to
	// be OR'd in before each one goes out of scope -- same reason Wii's own
	// wiiBuildNeedsAlphaTest accumulates the same way). Copied into
	// dsiPassNeedsAlphaTest[p] at publish time; see that field's own comment.
	bool dsiBuildNeedsAlphaTest[2];
	// What terrainPassNeedsAlphaTest(pass) (public section, above) actually
	// reads -- the published pass's own answer, stable while dsiLiveMesh[p]
	// is what's being drawn, unlike dsiBuildNeedsAlphaTest above which is
	// mid-build scratch state.
	bool dsiPassNeedsAlphaTest[2];
	bool dsiBuildDrew[2];
	bool dsiBuildActive;
	// Unique per started build (a global counter): the key under which the one
	// shared ChunkCache stays valid across this build's steps.
	std::uint32_t dsiBuildSerial = 0;
	// Snapshot of the ChunkCache source columns the active staging mesh was
	// built against -- see the identical field on WII_PLATFORM above for why.
	unsigned int dsiBuildSourceAvailability;
	// The source chunk columns (3 x 3 around the section, bit (cx - x0) * 3 +
	// (cz - z0) from dsiMissingSourceX0/Z0) that were not loaded when the live
	// mesh was published: its faces against them were left out (an unloaded
	// chunk reads as opaque), so when one of them is published the section is
	// built again (RenderGlobal::dsiChunkPublished()) -- otherwise the wall
	// stayed open onto the caves behind it until something else rebuilt it.
public:
	unsigned int dsiMissingSources = 0u;
	int dsiMissingSourceX0 = 0;
	int dsiMissingSourceZ0 = 0;
private:
	bool dsiBuildSourceAvailabilityValid;
	// Chunk topology version (ChunkProvider::markChunkTopologyChanged()) the
	// source-chunk check of this build last ran against: while it is the
	// same, no chunk was loaded or unloaded, so the check's nine lookups give
	// the same answer and dsiBuildRendererStep() skips them.
	std::uint32_t dsiSetupTopology = 0;
	// Topology version at which the last step found a source chunk missing
	// and asked for it: until a chunk is loaded or unloaded the answer cannot
	// change, so the step returns at once instead of re-checking (a waiting
	// section was re-polled every frame by the scheduler, uncharged).
	std::uint32_t dsiWaitTopology = 0;
	// Crops in this section's mesh were built as their far form (two crossed
	// planes, RenderBlocks::renderBlockCrops()); drawCapturedTerrain() asks
	// for a rebuild once the viewer comes near.
	bool dsiCropLod = false;
	int_t dsiBuildPass;
	int_t dsiBuildCursor;
	// Two-pass opaque block loop (dsiBuildRendererStep()): cells drawn by a
	// render type other than the plain cube are listed (type << 16 | cell)
	// while the section is walked, then drawn type by type, so each shape's
	// code runs in one go (the ARM9's 8 KB instruction cache held none of
	// them across a mixed row). dsiDeferredPos: how many are drawn.
	std::vector<std::uint32_t> dsiDeferredCells;
	std::uint32_t dsiDeferredPos = 0;
	bool dsiDeferredSorted = false;
	// Which greedy face direction the opaque pass will sweep next, 0..6.
	// DSI_GREEDY_FACE_COUNT means the greedy stage of this build is finished
	// and the per-block loop owns the remaining budget. Mirrors PS2's
	// ps2BuildGreedyFace/ps2BuildGreedySlice above -- see DsiGreedyMesh.h for
	// why DSi's version has no section-cache/raw-layout counterpart to those.
	int_t dsiBuildGreedyFace;
	// First unprocessed plane (0..15) inside dsiBuildGreedyFace. Greedy merging
	// never crosses face planes, so this can time-slice a direction exactly.
	int_t dsiBuildGreedySlice;
	// The greedy pass's read of the section's blocks, made ahead of its first
	// face over one or two steps (dsi_greedy_prepare_section()).
	bool dsiBuildSlabStarted = false;
	bool dsiBuildSlabReady = false;
	// This build's only marks were air/water changes (World::DsiMarkFluid):
	// the translucent pass is built again and the published opaque pass, its
	// tile entities, crop form and opacity graph stay as they are.
	bool dsiBuildFluidOnly = false;
	bool dsiBuildHasPass1;
	// Pass 0 met ice: pass 1 meshes it whole at its end (dsi_greedy_mesh_ice()).
	bool dsiBuildHasIce = false;
	// Pass 0 left snow-layer tops for dsi_greedy_mesh_snow() at its end
	// (done once dsiBuildWaterLayer, unused in pass 0, reads 16).
	bool dsiBuildHasSnow = false;
	// Water tops merged at pass 1's end, a few layers a step: the next layer
	// to do (0 before the ice, 16 when done).
	int_t dsiBuildWaterLayer = 0;
	bool dsiBuildChunkLit;
	bool dsiBuildDirtyDuringBuild;
	// See lastTerrainBuildStepDidWork().
	bool dsiStepDidWork;
	std::vector<TileEntity *> dsiBuildTileEntityRenderers;

	// Ported from PS2's ps2BuildOpaqueBits/ps2BuildOpaqueCount (above, that
	// platform's own section) -- one bit per section-local cell (16x16x16 =
	// 4096 cells, 64 bits/word = 64 words), set for every cell holding a
	// dsiGetBlockRenderInfo(id).simpleOpaqueCube block, accumulated across
	// however many dsiBuildRendererStep() calls pass 0's per-block loop needs
	// (see that loop's own comment on where this gets set, WorldRendererDsi.cpp
	// -- placed BEFORE the greedy-pass skip-continue so it sees every opaque
	// cell regardless of whether greedy or the per-block path ends up
	// emitting that cell's actual geometry; PS2's own equivalent tracking
	// does not have this concern the same way since its greedy phase is a
	// separate early-return branch that never reaches its per-block loop at
	// all while active, not an interleaved skip). Reset to all-zero in
	// dsiResetBuildState() (same function PS2's own ps2ResetBuildState()
	// resets its own copy in), not per call -- this has to survive across
	// every call the pass 0 per-block sweep takes.
	// Feeds DsiSectionVisibility::build() at publish time, below.
	int_t dsiBuildOpaqueCount;
	// This section's own per-face visibility graph (DsiSectionVisibility::
	// build()'s output), published once this build finishes -- see
	// dsiVisibleFacesFrom()'s own comment (public section, above) for what
	// it means and RenderGlobal::updateDsiSectionVisibility() for the BFS
	// that consumes it every frame.
	std::uint8_t dsiPublishedVisibility[6];

	// Resumable/budgeted repack state, per pass -- see dsiRepackCapturedMeshStep()'s
	// own comment (RenderAPI_DSI.cpp) for the full why. 0 = converting position/
	// texcoord, 1 = compiling the GX FIFO command stream, 2 = done for this
	// build. dsiRepackCursor is the next unprocessed vertex index within the
	// current stage. Plain int, not int_t: pure internal bookkeeping, never a
	// Java-semantic value, and RenderAPI_DSI.cpp (a different translation unit)
	// takes these by reference without pulling in java/Type.h.
	int dsiRepackStage[2];
	int dsiRepackCursor[2];
	// How many times stage 1 has bounced this pass back to stage 0 waiting
	// for its texture to become resident -- see dsiRepackCapturedMeshStep()'s
	// own comment for why this is bounded rather than retried forever.
	int dsiRepackRetryCount[2];

	// Repack state for dsiStagingMeshFast/dsiLiveMeshFast, same meaning as
	// the three above but started at stage 1 (FIFO compile), never 0: its
	// mesh is published with positionIsV16/texCoordIsT16 already true, so
	// stage 0 (the float->fixed conversion dsiRepackCapturedMeshStep()'s
	// stage-0 loop performs) has nothing left to do for it -- skipping
	// straight to stage 1 saves the one scheduler call that stage 0 would
	// otherwise still cost just walking an all-no-op loop and yielding. 2
	// (not 0) is the correct resting state for an empty-this-build fast
	// mesh, same reasoning dsiRepackStage's own mesh.empty() check uses.
	int dsiRepackStageFast[2];
	int dsiRepackCursorFast[2];
	int dsiRepackRetryCountFast[2];

	// dsiRepackCapturedMeshStep() gives up on a mesh's texcoord conversion
	// after DSI_MESH_REPACK_MAX_RETRIES failed attempts (texture still not
	// resident), leaving positionIsV16 true but texCoordIsT16 permanently
	// false -- that mesh then replays via the slow float path forever,
	// since nothing else ever revisits an already-published dsiLiveMesh.
	// Real-hardware evidence this actually happens and matters: a debug.log
	// left running idle for a very long time (no new rebuilds at all) still
	// showed a fixed, never-draining 280 slow replays / 235,920 vertices
	// every 20-frame window and a pinned 74ms "opaque" cost, confirming a
	// handful of sections get stuck this way (most likely during the
	// initial load burst's texture-residency contention) and simply never
	// get a second chance while nothing else rebuilds them.
	//
	// dsiRetryStuckLiveMesh() (RenderGlobal's periodic sweep calls this a
	// few renderers at a time, not every renderer every frame) gives a
	// stuck dsiLiveMesh[p] a bounded second attempt WITHOUT the "never
	// draws a partially-repacked mesh" rule's own hazard: it repacks a
	// hidden copy (dsiLiveRetryState[p].staging), exactly like
	// dsiBuildRendererStep() already does for a fresh build's dsiStagingMesh,
	// and only overwrites dsiLiveMesh[p] once that copy's own repack fully
	// finishes (success or gives up again) -- dsiLiveMesh[p] itself is
	// never touched while a frame could still be drawing it.
	// Only while a retry runs (dsiRetryStuckLiveMesh()); null otherwise.
	std::unique_ptr<DsiMeshRepackState[]> dsiLiveRetryPtr;
	// Everything a section build needs only while it runs -- the staging
	// meshes, the build buffers, the fast-stream accumulator, the opacity map
	// -- in one block allocated when a build starts and freed when it
	// publishes or resets (dsiResetBuildState()). They were members, ~1.8 KB
	// a renderer: 72 renderers on the plain DS (130 KB) and 200 on a DSi at
	// distance 2 (360 KB) held them for the few sections ever building at
	// once. The old names stay as macros in the files that use them
	// (WorldRendererDsiScratch.h).
	struct DsiBuildScratch
	{
		RenderStaticMesh stagingMesh[2];
		RenderStaticMesh stagingMeshFast[2];
		std::vector<std::int32_t> rawBufferFast[2];
		RenderCapturedMesh fastAcc[2];
		std::vector<std::int32_t> rawBuffer[2];
		std::vector<TessellatorTextureMesh> extraTextureMeshes[2];
		std::array<std::uint64_t, 64> opaqueBits{};
	};
	std::unique_ptr<DsiBuildScratch> dsiScratchPtr;
	DsiBuildScratch &dsiScratch()
	{
		if (!dsiScratchPtr)
			dsiScratchPtr.reset(new DsiBuildScratch());
		return *dsiScratchPtr;
	}
	void dsiReleaseScratch();

	void dsiResetBuildState();
	void dsiBeginBuildState();
	bool dsiBuildRendererStep(int_t blockBudget);
#endif

	static void eraseAllTileEntityRefs(std::vector<TileEntity *> *list, TileEntity *te);
	static void pushUniqueTileEntityRef(std::vector<TileEntity *> *list, TileEntity *te);
	void removeTileEntityRenderersFromGlobalList();
#if PLATFORM_PC_LEGACY
	bool pcLegacyBuildActive;
	unsigned int pcLegacyBuildSourceAvailability;
	bool pcLegacyBuildSourceAvailabilityValid;
	int_t pcLegacyBuildPass;
	int_t pcLegacyBuildCursor;
	bool pcLegacyBuildHasPass1;
	bool pcLegacyBuildChunkLit;
	bool pcLegacyStepDidWork;
	bool pcLegacyBuildDirtyDuringBuild;
	std::uint8_t pcLegacyPublishedVisibility[6];

	void pcLegacyResetBuildState();
	bool pcLegacyBeginBuildState();
	bool pcLegacyBuildRendererStep(int_t blockBudget);
	void pcLegacyPublishBuild(PcLegacyTerrainStaging &staging);
#endif
	std::vector<TileEntity *> *tileEntities;
};
