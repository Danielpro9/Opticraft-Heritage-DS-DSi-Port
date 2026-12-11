#pragma once


// Central DSi-only chunk streaming/cache knobs.
//
// Included from platform/PlatformTuning.h AFTER the desktop baseline table, and
// only when PLATFORM_DSI is set. This is an override file, not a third copy of
// the ~60-knob table: it only touches the subset that decides how many chunks
// stay resident and how aggressively they get written out to the SD card and
// freed. The much larger group of render/mesh-timing knobs (PLATFORM_MESH_BUDGET,
// PLATFORM_CHUNK_BUILD_BUDGET_MS, PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME,
// ...) is deliberately left on the desktop defaults for now -- tuning those needs
// real frame-time measurements on device/in an emulator, which nothing in this
// repo can produce yet. Revisit once src/dsi/Makefile actually links (see the
// bring-up notes in DsiEarlyMemory.cpp/DsiBringup.cpp).
//
// The budget these numbers are sized against, and why they are tighter than PS2
// ------------------------------------------------------------------------------
// DsiEarlyMemory.cpp enforces a 12 MB heap ceiling total (code, textures, GL
// state, entities, the Java-side object heap -- everything, not just chunks).
// PS2's own comment in ps2/tuning/Ps2CoreTuning.h records a MEASURED number for
// its chunk cache: radius 2 with 3 vertical sections (25 columns x 3 = 75
// renderer slots) cost ~8 MB BY ITSELF, out of a 32 MB total budget. Even
// against DSi's larger 12 MB (raised from an initial 8, see DsiEarlyMemory.cpp)
// that is most of the whole-game allowance for chunks alone, so this file still
// does not copy PS2's radius as-is.
//
// It reuses PS2's eviction-rate constants (which are already the tightest in
// the table and are not a function of how much RAM the console has, just how
// much I/O stall per tick is tolerable), but not its radius/vertical-count
// values. The radius/vertical-count numbers below are a first estimate, NOT a
// measurement: scaled from PS2's one real data point by slot count --
// (1 chunk radius, 3x3=9 columns) x (2 vertical sections) = 18 slots, against
// PS2's 75 -- i.e. roughly a quarter of PS2's ~8 MB, call it ~2 MB, leaving
// comfortable headroom in the 12 MB budget for everything else. That headroom
// is exactly why radius 2 (PS2's own value) is the first thing worth trying
// once there is a real measured run to check it against -- see the corresponding
// comment in DsiEarlyMemory.cpp -- rather than guessing it up front.

#if PLATFORM_DSI
// Time budgets that depend on the world and the frame rate (log 64159b80 / fe3857c5):
// what the player sees while moving is the chunk MESH, so the build budget is raised;
// generation and decoration keep (or are given back) their old time. A Java 1.2.5 world is
// always held to 30 FPS (dsiGetFrameUnlock60() answers false there), which is what pays
// for the extra time per frame. dsiJavaTerrain(): WorldGenProfile.cpp;
// dsiFrameLimited30(): DsiVBlankSlack.cpp.
#ifdef __cplusplus
extern "C" {
#endif
int dsiJavaTerrain(void);
int dsiFrameLimited30(void);
#ifdef __cplusplus
}
#endif
// DSI_BUDGET(java, simplified at 30 FPS, simplified at 60 FPS)
#define DSI_BUDGET(javaValue, simplified30, simplified60) \
	(dsiJavaTerrain() ? (javaValue) : (dsiFrameLimited30() ? (simplified30) : (simplified60)))
#define PLATFORM_BOUNDED_WORLD 1

// 3x3 columns rendered/cached around the player, 2 vertical sections centred on
// them. This is a genuinely short view distance -- shorter than PS2's already
// short 5x5 -- and is the direct, visible cost of an 8 MB total budget rather
// than PS2's 32 MB. If a real run shows headroom, raising this to PS2's radius 2
// is the first knob to try, one step at a time, watching the enforced heap
// ceiling in DsiEarlyMemory.cpp as the fitness function.
// Render distance slider (video options, "Render Distance: 1-4"): the radius
// is a runtime value now (dsiViewRadius(), GameSettingsBackend_DSI.cpp),
// the way the Wii version's slider works. Only the horizontal extent grows:
// the renderer grid stays PLATFORM_VERTICAL_CHUNK_COUNT sections tall around
// the player, so caves below that band are never meshed. Capped at 3: at 4
// the GPU's ~2048-polygon budget overflowed and geometry dropped out
// (user report); the plain-DS build stays at 1.
#ifdef __cplusplus
extern "C"
#endif
int dsiViewRadius(void);
#ifdef __cplusplus
extern "C"
#endif
void dsiSetViewInNether(int nether);
// Fog switched off in the options: the Nether is then drawn to its whole
// radius instead of the 24 blocks its own fog would have hidden the rest of.
#ifdef __cplusplus
extern "C"
#endif
void dsiSetFogOff(int off);
// How far around the viewer terrain is drawn and meshed, in blocks: the
// radius's own edge, or 24 at "1.5" (radius 2 loaded, drawn 1.5 chunks out)
// and in the Nether at radius 2-3. GameSettingsBackend_DSI.cpp.
#ifdef __cplusplus
extern "C"
#endif
int dsiViewEdgeBlocks(void);
#if defined(DSI_NTR_BUILD)
#define DSI_MAX_VIEW_RADIUS                      2
#else
#define DSI_MAX_VIEW_RADIUS                      3 // DSi: 3 at most (user request: at 4 the GPU ran out of polygons)
#endif
#if defined(DSI_NTR_BUILD)
#define DSI_DEFAULT_VIEW_RADIUS                  1 // first boot; 2-3 by hand (log 55ef4fc6)
#else
#define DSI_DEFAULT_VIEW_RADIUS                  2 // DSi first boot: 2 chunks (user request); a saved options.txt wins
#endif
// The render distance slider's stops, in blocks: 1, 1.5, 2 and 3 chunks.
#if defined(DSI_NTR_BUILD)
// Plain DS: the DSi's stops 1, 1.5 and 2 (user request; the one-chunk "DS"
// stop left the menu). 8 = one chunk survives only as the out-of-memory
// fallback. GameSettingsBackend_DSI.cpp.
#if defined(DSI_NTR_NET)
// Net ROM: one chunk only (user request: the Wi-Fi stack's RAM).
#define DSI_VIEW_STOP_COUNT                      1
static const int kDsiViewStops[DSI_VIEW_STOP_COUNT] = {16};
#else
// No-net ROM: up to 1.5 (user request: 2 cost too much RAM).
#define DSI_VIEW_STOP_COUNT                      2
static const int kDsiViewStops[DSI_VIEW_STOP_COUNT] = {16, 24};
#endif
#ifdef __cplusplus
extern "C"
#endif
int dsiNtrFull(void); // 0 only in the one-chunk out-of-memory fallback
#else
// DSi: 1, 2 and 3 chunks (user request: "1.5" left the DSi menu).
#define DSI_VIEW_STOP_COUNT                      3
static const int kDsiViewStops[DSI_VIEW_STOP_COUNT] = {16, 32, 48};
#endif
#undef  PLATFORM_VISIBLE_CHUNK_RADIUS
#define PLATFORM_VISIBLE_CHUNK_RADIUS            (dsiViewRadius())
#undef  PLATFORM_VERTICAL_CHUNK_COUNT
#define PLATFORM_VERTICAL_CHUNK_COUNT            2
#undef  PLATFORM_CENTER_VERTICAL_RENDERERS
#define PLATFORM_CENTER_VERTICAL_RENDERERS       1

// PLATFORM_RANDOM_TICK_CHUNK_RADIUS/MOB_SPAWN_CHUNK_RADIUS do NOT inherit the
// PLATFORM_VISIBLE_CHUNK_RADIUS override two lines up: PlatformGameTuning.h
// aliases both to PS2_RANDOM_TICK_CHUNK_RADIUS/PS2_MOB_SPAWN_CHUNK_RADIUS
// (Ps2WorldTuning.h), which are themselves #define'd as the PS2-specific
// PS2_VISIBLE_CHUNK_RADIUS macro (=2, Ps2CoreTuning.h) -- a different token
// than the generic PLATFORM_VISIBLE_CHUNK_RADIUS this file overrides above,
// so DSi's radius-1 override never reaches these two. World::
// updateBlocksAndPlayCaveSounds() (World.cpp) builds its random-tick chunk
// set from this radius every tick: at 2, that is a 5x5=25-chunk set even
// though only DSi's real ~9 resident chunks (radius 1) exist, inflating
// randomTickScale's denominator and concentrating PLATFORM_RANDOM_BLOCK_
// TICKS_PER_CHUNK's per-visit attempts into bursts instead of spreading them
// evenly -- the same shape of tick-time variance/spike this file's own
// PLATFORM_MAX_SCHEDULED_TICK_UPDATES comment already documents chasing.
// Referencing PLATFORM_VISIBLE_CHUNK_RADIUS (not a literal 1) so this stays
// correct automatically if that radius is ever raised.
// Kept at 1 whatever the render distance: random block ticks and mob
// spawning around the player cost CPU per chunk, and a farther view does not
// need either.
#undef  PLATFORM_RANDOM_TICK_CHUNK_RADIUS
#define PLATFORM_RANDOM_TICK_CHUNK_RADIUS        1
#undef  PLATFORM_MOB_SPAWN_CHUNK_RADIUS
#define PLATFORM_MOB_SPAWN_CHUNK_RADIUS          1

// World::func_48461_r()'s ambient self-heal probe (one random block near a
// random player, checked every tick in vanilla, "so local lighting changes
// do not wait for an unrelated block update") only marks anything dirty when
// MetadataChunkBlock::updateLight() finds the light value actually changed
// (World.cpp's own "if (currentLight == newLight) continue;") -- it is
// usually a no-op. But on the rare tick it is not, this platform pays for
// that single stray light value the same way it pays for any other lighting
// change: a FULL WorldRenderer rebuild (every block re-walked, greedy mesh
// redone, v16/t16 repacked from scratch) for that whole section, because
// vertex brightness is baked in at build time, not looked up from a
// separately-updatable lightmap the way PC's multitexture path does it.
// Real-hardware evidence (meshreplay/memtrend diagnostics, a fully idle,
// already-loaded 4-chunk flat world with no player edits, no chunks loading,
// no entities beyond the player): rebuilds= still climbed roughly once every
// 1-2 seconds, matching this probe's own rare-hit rate (not vanilla's 20/sec
// attempt rate -- most attempts are the no-op case above) far better than
// any other candidate this session ruled out (restarts stayed 0, chunks
// stayed flat, no streaming was happening).
//
// This is vanilla's own intentional correctness mechanism, not a DSi bug, so
// it is throttled rather than removed: still self-heals within a fraction of
// a second (every 4th tick = 5 attempts/sec), just no longer spends a full,
// expensive rebuild on every single stray tick's worth of (usually
// nonexistent) drift. Purely a cadence change -- real edits (breaking a
// block, placing a torch) go through World::scheduleLightingUpdate() from
// setBlock() directly, never through this probe, so this cannot delay an
// actual player-visible lighting response.
#undef  PLATFORM_AMBIENT_RELIGHT_PROBE_INTERVAL_TICKS
#define PLATFORM_AMBIENT_RELIGHT_PROBE_INTERVAL_TICKS 4

// Same shape of gap as the two radii just above, caught the same way (grep
// every PLATFORM_* this file does not already override, then check what it
// actually aliases to): PlatformGameTuning.h's PLATFORM_PS2||PLATFORM_DSI
// branch sets PLATFORM_VISIBLE_CHUNK_DIAMETER = PS2_VISIBLE_CHUNK_DIAMETER,
// a PS2-only token already baked to (PS2_VISIBLE_CHUNK_RADIUS*2+1) = 5 in
// Ps2CoreTuning.h -- a completely different expression from the generic
// PLATFORM_PC_LEGACY branch's own (PLATFORM_VISIBLE_CHUNK_RADIUS*2+1), so
// DSi's radius-1 override four lines up never reaches this one either.
// RenderGlobal.cpp's initRenderers() uses this diameter directly as
// renderChunksWide/renderChunksDeep and `new WorldRenderer(...)`-allocates
// one real object per grid cell (renderChunksWide*renderChunksTall*
// renderChunksDeep): at the inherited 5, that is a 5x2x5=50-renderer grid
// for a platform whose actual loaded chunk count this file's own radius
// override caps at ~9 (radius 1, i.e. a 3x3 chunk footprint) -- roughly 2.8x
// more WorldRenderer objects than DSi's world can ever populate, each one
// still paying a frustum test, a distance calculation and an update-queue
// check every single frame for the rest of the session, for a slot that
// can structurally never hold a chunk. Re-deriving from
// PLATFORM_VISIBLE_CHUNK_RADIUS (already overridden above) instead of the
// PS2-only token gives the correct 3, matching this file's own ~9-chunk
// footprint everywhere else already assumes.
#undef  PLATFORM_VISIBLE_CHUNK_DIAMETER
#define PLATFORM_VISIBLE_CHUNK_DIAMETER          (PLATFORM_VISIBLE_CHUNK_RADIUS * 2 + 1)

// Streaming window equal to the visible radius (PS2 settled on the same choice
// for the same reason -- see the "Back at radius 2 for memory" note in
// Ps2CoreTuning.h): a bigger cache radius buys lead time for prefetching, but
// every extra ring is columns resident in RAM, and RAM is what is missing here.
// Unload radius keeps PS2's one-larger hysteresis margin so crossing a chunk
// border does not immediately delete/reload the column just left.
#undef  PLATFORM_CHUNK_CACHE_RADIUS
#define PLATFORM_CHUNK_CACHE_RADIUS              (dsiViewRadius())
#undef  PLATFORM_CHUNK_UNLOAD_RADIUS
#define PLATFORM_CHUNK_UNLOAD_RADIUS             (dsiViewRadius() + 1)
#undef  PLATFORM_CHUNK_MAP_RESERVE
#define PLATFORM_CHUNK_MAP_RESERVE               16

// Online worlds: a 1.2.5 server streams a 17x17 (289 columns) window and the
// protocol cannot ask for a column again, so keeping every one resident ran the
// 12 MB heap out (std::bad_alloc, worst in the Nether where the columns hold
// more distinct blocks). Same scheme the Wii uses: only the columns inside the
// unload radius are materialised, the rest stay as their original zlib payload
// (a few KB each) and are inflated when the player gets close.
#undef  PLATFORM_MP_DEFERRED_CHUNKS
#define PLATFORM_MP_DEFERRED_CHUNKS              1
#undef  PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES
#define PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES (3u * 1024u * 1024u)
#undef  PLATFORM_MP_CHUNK_PROMOTIONS_PER_TICK
#define PLATFORM_MP_CHUNK_PROMOTIONS_PER_TICK    2
#undef  PLATFORM_MP_MAX_DEFERRED_CHUNKS
#define PLATFORM_MP_MAX_DEFERRED_CHUNKS          400u
#undef  PLATFORM_MP_MAX_CHANGES_PER_CHUNK
#define PLATFORM_MP_MAX_CHANGES_PER_CHUNK        64u
#undef  PLATFORM_MP_MAX_DEFERRED_CHANGES
#define PLATFORM_MP_MAX_DEFERRED_CHANGES         1024u
#if defined(DSI_NTR_BUILD)
// Plain DS: the server's 17x17 window as compressed payloads is 1-2 MB, the
// whole heap (logs d7089956/84980a34: bad_alloc a few seconds after joining).
// Materialise only the view square, keep at most ~384 KB compressed and drop
// the farthest columns past that (the server sends them again when the
// player leaves and re-enters its window); one promotion a tick keeps the
// inflate+light work of a new column off consecutive frames.
#undef  PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES
#define PLATFORM_MP_COMPRESSED_CHUNK_CACHE_BYTES (384u * 1024u)
#undef  PLATFORM_MP_MAX_DEFERRED_CHUNKS
#define PLATFORM_MP_MAX_DEFERRED_CHUNKS          96u
#undef  PLATFORM_MP_MAX_DEFERRED_CHANGES
#define PLATFORM_MP_MAX_DEFERRED_CHANGES         256u
#undef  PLATFORM_MP_CHUNK_PROMOTIONS_PER_TICK
#define PLATFORM_MP_CHUNK_PROMOTIONS_PER_TICK    1
#define PLATFORM_MP_EVICT_OVER_BUDGET            1
#define PLATFORM_MP_TRIM_RADIUS                  (dsiViewRadius())
#else
#define PLATFORM_MP_TRIM_RADIUS                  PLATFORM_CHUNK_UNLOAD_RADIUS
#endif

// Initial vertex buffer of the global Tessellator (and of every per-texture
// sub-tessellator, which copies its parent's size), in ints. The PS2 value was
// 256 KB each, resident for the whole session; the buffer doubles on demand
// (Tessellator::ensureRawBufferCapacity()), and terrain meshes are built in
// the chunk builder's own buffers, so 64 KB is plenty for GUI and item draws.
#undef  PLATFORM_TESSELLATOR_BUFFER_INTS
#define PLATFORM_TESSELLATOR_BUFFER_INTS         0x4000

// EntityLiving::shouldRunEntityDecisionAI() (EntityLiving.cpp) throttles a
// mob's expensive per-tick AI/pathfinding decisions based on distance from
// the nearest player: full rate inside PLATFORM_ENTITY_AI_NEAR_RADIUS_BLOCKS,
// PLATFORM_ENTITY_AI_MID_TICK_DIVISOR inside FAR_RADIUS, and the much
// cheaper FAR_TICK_DIVISOR beyond it. PlatformGameTuning.h aliases these to
// PS2's values (16/40 blocks) unmodified for DSi, but PS2 sized that 40-block
// far threshold against ITS OWN chunk footprint: PS2_CHUNK_CACHE_RADIUS=2 /
// PS2_CHUNK_UNLOAD_RADIUS=3 (32/48-block radii, Ps2CoreTuning.h), so a mob
// actually reaches PS2's far bucket before its chunk unloads. DSi's own
// radii just above are half of PS2's (cache 1 / unload 2, i.e. 16/32
// blocks): a DSi mob's chunk unloads well before it could ever cross PS2's
// 40-block far threshold, so PLATFORM_ENTITY_AI_FAR_TICK_DIVISOR -- the
// biggest AI-cost cut this mechanism offers -- was structurally unreachable
// on DSi, and the far/near split was rarely enough separated from a mob's
// max possible distance to do much either. Halved in step with DSi's own
// halved cache/unload radii above, the same proportion PS2's own thresholds
// keep against its radii, so a mob near DSi's unload boundary now actually
// reaches the cheapest tick rate instead of every mob in a loaded chunk
// always paying full AI cost. Same reasoning as this file's other numbers:
// derived from the radius ratio already established above, not a measured
// frame-time run -- revisit if a real profile suggests otherwise.
//
// (Reapplied: a CI workflow bug -- git reset --soft racing a mid-build
// source push, fixed in a later commit -- silently deleted this whole block
// once already; see that fix's own commit for the full account.)
#undef  PLATFORM_ENTITY_AI_NEAR_RADIUS_BLOCKS
#define PLATFORM_ENTITY_AI_NEAR_RADIUS_BLOCKS    8.0f
#undef  PLATFORM_ENTITY_AI_FAR_RADIUS_BLOCKS
#define PLATFORM_ENTITY_AI_FAR_RADIUS_BLOCKS     20.0f

// Same class of gap as the AI radii just above, found the same way (checked
// every PLATFORM_* distance this fork inherits from PS2 unmodified against
// DSi's own much smaller world): RenderGlobal.cpp's entity distance cull
// (PLATFORM_LIMIT_ENTITY_RENDER_DISTANCE, already on) was still using PS2's
// own PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS=20.0f verbatim -- LARGER than
// DSi's own fog-matched terrain cutoff (PLATFORM_VISIBLE_CHUNK_RADIUS*16 =
// 16 blocks, dsiSectionBeyondFog()'s own cull distance above), so a mob
// between 16 and 20 blocks out paid full render cost (3D model, texture,
// animation) in a band DSi's own terrain was already not drawing past.
// EntityLiving::shouldRunEntityDecisionAI()'s PLATFORM_ENTITY_PUSH_COLLISION_
// RADIUS_BLOCKS has the identical shape of problem: PS2's 24.0f, also
// unmodified, also larger than DSi's loaded-chunk footprint has any business
// reaching. Halved for both, the same ratio -- and the same "derived from
// PS2's own ratio against its radii, not a frame-time measurement" caveat --
// as the AI radii immediately above, not a fresh rationale per value.
// Raised from 10 to 16 on request: mobs popped in only a few blocks away
// while exploring. 16 is the fog-matched terrain distance itself, so nothing
// is drawn beyond what the terrain shows.
#undef  PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS
#define PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS     20.0f // was 16: mobs at the fog edge were never drawn
#undef  PLATFORM_ENTITY_PUSH_COLLISION_RADIUS_BLOCKS
#define PLATFORM_ENTITY_PUSH_COLLISION_RADIUS_BLOCKS 8.0f

// Same class of gap as the two radii just above, missed by that same audit
// because it lives in RenderSheep.cpp instead of RenderGlobal.cpp/
// EntityLiving.cpp: PLATFORM_SHEEP_WOOL_LOD_DISTANCE_SQ (PlatformGameTuning.h)
// still carries PS2's own 256.0f (16 blocks) completely unmodified. DSi's own
// PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS above already stops rendering any
// entity -- sheep included -- past 10 blocks, which is LESS than the 16
// blocks this LOD needs to ever trigger: no unsheared sheep DSi actually
// renders can ever be far enough for renderSheepFurPass()'s own distance
// check to return true, so the wool layer never skips and this LOD has been
// silent dead code on this platform the whole time, costing an extra
// texture bind + render pass for every visible sheep regardless of
// distance. 6 blocks (36.0f) sits inside the 10-block render cutoff with
// room either side, so sheep do cross it while still otherwise visible --
// unmeasured against a real frame-time log, same as every other distance
// knob in this file derived from a ratio rather than a measurement.
#undef  PLATFORM_SHEEP_WOOL_LOD_DISTANCE_SQ
#define PLATFORM_SHEEP_WOOL_LOD_DISTANCE_SQ       36.0f

// Real-hardware report: placing or breaking a block causes a noticeable,
// ugly hitch. Same class of gap as the three distance radii above, but this
// one makes things worse in the OPPOSITE direction -- not dead code, but
// code that now fires on EVERY player edit instead of only nearby ones.
// RenderGlobal.cpp's markRendererUpdateFromBlockChange(): a player-placed/
// broken block within PLATFORM_URGENT_MESH_DISTANCE_SQ of the viewer marks
// that section's renderer urgentRebuild=true, which jumps the queue and
// runs inside its own dedicated PLATFORM_URGENT_MESH_BUDGET_MS/
// PLATFORM_URGENT_MESH_STEP_CAP allowance -- all three still PS2's own
// unmodified values (32 blocks, 32ms, 96 steps). DSi's entire visible world
// is only PLATFORM_VISIBLE_CHUNK_RADIUS*16 = 16 blocks across, well inside
// that 32-block radius, so unlike the sheep-wool/entity-radius gaps above
// (where the inherited value was too LARGE to ever trigger), this one is
// too LARGE in the other direction: every single player edit anywhere in
// the loaded world qualifies as "urgent," not just ones genuinely close to
// the player the way PS2's much bigger view distance intended. And once
// urgent, the section pays a flat 32ms dedicated budget on top of whatever
// else that frame already costs -- real logs this session show whole
// frames completing in 12-20ms at steady state, so a single urgent rebuild
// can cost MORE than an entire ordinary frame by itself, landing as exactly
// the hitch reported.
//
// Distance halved to match the same ratio PLATFORM_ENTITY_RENDER_RADIUS_
// BLOCKS above already used against PS2's own radius (still generous
// against a 16-block world, but keeps a "far edge of the loaded area"
// edit from claiming the same priority as one right next to the player).
// Budget and step cap cut to a quarter: DSi's ARM9 has no hardware FPU at
// all (a bigger gap than PS2's EE than raw clock speed alone suggests,
// see this file's other FPU-gap knobs), and the edited section's build
// budget, needsUpdate loop, and normal per-frame budget all still apply
// underneath this -- the goal is bounding the worst case, not eliminating
// the responsiveness player edits are supposed to get.
#undef  PLATFORM_URGENT_MESH_DISTANCE_SQ
#define PLATFORM_URGENT_MESH_DISTANCE_SQ          256.0f
// Back to nearly the original 8ms / 24 steps (a trial of 20ms / 48 made a placed
// block appear sooner but cost a visible frame drop at every edit: log
// 675115d2 shows the lane using 10-23ms of a frame per edit). What an edit
// waits for is now mostly made smaller by cheaper section builds (block ids read
// once per build, DsiGreedyMesh.cpp) rather than by giving it more time per
// frame. Back to the original 8 ms / 24 steps: the 10 ms / 28 "a little above"
// trial cost ~2 FPS on every block placed (real-hardware report, log 52eef065).
#undef  PLATFORM_URGENT_MESH_BUDGET_MS
#define PLATFORM_URGENT_MESH_BUDGET_MS            8
#undef  PLATFORM_URGENT_MESH_STEP_CAP
#define PLATFORM_URGENT_MESH_STEP_CAP             24

// Used by WorldRendererDsi.cpp's decorative-only distance cull (grass/
// flowers/crops -- the purely decorative crossed-quad render types) to skip
// baking their geometry into a section's mesh once DSi's own short-range
// fog has mostly obscured them anyway. Deliberately NOT dsiSectionBeyondFog()'s
// own full render-edge distance (PLATFORM_VISIBLE_CHUNK_RADIUS*16, 16 blocks
// at this platform's default radius=1) -- that one already drops a whole
// section once nothing in it could show at all; this is a smaller distance
// matched to where EntityRenderer.cpp's own PLATFORM_CONSOLE_LOW fog formula
// (fogEnd*0.55f) puts the START of the fog ramp, since decoration already
// looks indistinct well before the edge where terrain itself finally fades
// out. Not kept in exact sync with that formula's live Config::isFogOff()/
// effectiveFar-dependent value (this header has no access to live game
// state) -- a fixed ratio of the same PLATFORM_VISIBLE_CHUNK_RADIUS*16 base
// distance is close enough for a geometry-thinning heuristic, not a visual
// correctness requirement the way the fog table itself is.
// Per-block decoration cull (tall grass, flowers, saplings, crops beyond
// DSI_DECORATIVE_CULL_DISTANCE_SQ are left out of a section's mesh): off on
// request. The distance is measured once, when the section is built, so
// walking towards it showed nothing until that section happened to be
// rebuilt -- tall grass "appearing out of nowhere" a few blocks away, worst
// when moving fast. The far-section greedy LOD that shares the same
// distance stays as it is.
#define DSI_DECORATION_DISTANCE_CULL              0

#undef  DSI_DECORATIVE_CULL_DISTANCE_SQ
#define DSI_DECORATIVE_CULL_DISTANCE_SQ ((PLATFORM_VISIBLE_CHUNK_RADIUS * 16.0f * 0.55f) * (PLATFORM_VISIBLE_CHUNK_RADIUS * 16.0f * 0.55f))
// Crops in a section whose nearest point is farther than this from the eye
// are meshed as two crossed planes instead of four (RenderBlocks::
// renderBlockCrops()); the section is rebuilt in full when the eye comes
// back within ~0.77 of it (WorldRenderer::drawCapturedTerrain()).
#define DSI_CROP_LOD_DISTANCE_SQ (20.0f * 20.0f)

// Eviction rate: reused from PS2 as-is. These bound how many chunks unload
// (write to SD + free) per tick, not how much RAM the cache holds, so they do
// not scale with the smaller radius above -- they exist to keep a save-to-SD
// burst out of a single frame regardless of cache size. PS2_MIN_UNUSED_TICKS_
// BEFORE_UNLOAD is halved from PS2's 60: DSi's cache is already a third the
// size, so a stale column needs to leave sooner to keep the resident set small,
// at the cost of writing to the SD card somewhat more often. Unverified without
// a measured SD write latency -- raise it if that turns out to matter.
#undef  PLATFORM_MAX_CHUNK_UNLOADS_PER_TICK
#define PLATFORM_MAX_CHUNK_UNLOADS_PER_TICK      1
#undef  PLATFORM_EMERGENCY_CHUNK_UNLOADS_PER_TICK
#define PLATFORM_EMERGENCY_CHUNK_UNLOADS_PER_TICK 2
#undef  PLATFORM_MIN_UNUSED_TICKS_BEFORE_UNLOAD
#define PLATFORM_MIN_UNUSED_TICKS_BEFORE_UNLOAD  30

// Two more region-file knobs (RegionFile.cpp) that were PS2/Wii-only
// (PlatformConfig.h's #ifndef defaults) and had never been evaluated for
// DSi, found while chasing the same unload-save cost the comment just above
// already flags as real but unmeasured. Both fire on exactly the call path
// above: a gameplay-edited chunk's synchronous unload save.
//
// PLATFORM_FAST_REGION_COMPRESSION: RegionFile::write()'s own comment says
// it plainly -- "console chunk writes run synchronously inside a world
// tick, so the deflate level is frame time, not disk space." Z_BEST_SPEED
// (zlib level 1) is several times faster to compute than the
// Z_DEFAULT_COMPRESSION (level 6) DSi was defaulting to, for sectors only
// 10-15% larger -- space the region format absorbs for free in its 4KB
// sector rounding anyway, per that same comment. DSi's ARM9 has no FPU and
// is weaker than either console this was already proven safe on, so the
// CPU-time case for the cheaper level is at least as strong here.
#undef  PLATFORM_FAST_REGION_COMPRESSION
#define PLATFORM_FAST_REGION_COMPRESSION         1
// PLATFORM_SMALL_REGION_SCRATCH: inflateChunkData()'s own comment says a
// Beta chunk's raw NBT is ~85KB, yet the default starting scratch buffer
// for decompressing one on load is 256KB (PS2 already dropped to 64KB,
// growing on demand only if a chunk genuinely needs more, up to the same
// 1MB cap either way). DSi's heap ceiling (~13.5MB committed, observed) is
// smaller than PS2's 32MB this 256KB default was deemed safe for, so the
// transient over-allocation this causes on every single chunk load is
// proportionally far more expensive here, for no benefit: the buffer still
// grows past 64KB on request for the rare chunk that needs it.
#undef  PLATFORM_SMALL_REGION_SCRATCH
#define PLATFORM_SMALL_REGION_SCRATCH             1

// PLATFORM_CHUNK_SAVE_SLICE_US: per-call CPU budget for
// McRegionChunkLoader::continueSlicedSave()'s deflate loop (ChunkProvider.cpp's
// drainPendingSaves()). Real-hardware evidence: the single compress2() call
// this replaces measured 100-700ms+ for one chunk, all of it this same
// deflate work done in one uninterruptible call instead of several of these
// slices. 3000us matches PLATFORM_CHUNK_BUILD_STEP_US's own reasoning (this
// file's mesh-build-step budget) -- same weak, FPU-less ARM9, same "a few ms
// is cheap enough not to be its own visible hitch, however many of these a
// save needs" logic. Gated by PLATFORM_DSI at the call site, not a generic
// cross-platform knob: PS2/Wii use AnvilChunkLoader's real threaded worker
// for this (ThreadedFileIOBase), so they never reach this code path at all.
#undef  PLATFORM_CHUNK_SAVE_SLICE_US
#define PLATFORM_CHUNK_SAVE_SLICE_US              3000

// PLATFORM_CHUNK_LOAD_SLICE_US: load-side mirror of PLATFORM_CHUNK_SAVE_SLICE_US
// above, for McRegionChunkLoader::continueSlicedLoad()'s inflate loop
// (ChunkProvider.cpp's drainPendingLoads()). Same reasoning: the single
// inflate() call this replaces is the same cost class as the deflate call on
// the save side (100-700ms+ for one chunk), all of it CPU time on this same
// FPU-less ARM9. Unlike a save, which only runs when a chunk unloads dirty, a
// deferred load can be waiting on the very path the player is currently
// walking, so it keeps the same 3ms slice rather than a larger one -- staying
// a non-hitch is worth it even if walking back into fully-explored terrain
// takes a few more ticks to finish streaming in.
#undef  PLATFORM_CHUNK_LOAD_SLICE_US
#define PLATFORM_CHUNK_LOAD_SLICE_US              3000

// A third PS2-only knob found in the same sweep, this time a genuine
// unbounded-growth bug rather than an unmeasured trade-off: RenderEngine.cpp's
// shouldCacheDecodedTexturePixels() defaults (its #else branch, active
// whenever this is 0) to "cache every decoded texture's raw ARGB pixel
// vector, forever" -- field_28151_c (readTextureImageData()'s cache) is
// never cleared and never bounded without this flag. That cache exists for
// exactly one real reuse (compass and watch both decode gui/items.png while
// building their TextureFX), but as shipped to DSi it was also permanently
// retaining every colormap (misc/grasscolor.png, foliagecolor.png,
// watercolor.png), every font, and any custom color table ever decoded
// through this path -- a second, CPU-heap-side copy of each on top of
// whatever RenderEngine's own GPU-texture-VRAM tracking already holds,
// same "never released, only grows for the life of the process" shape as
// the /gui/particles.png-and-friends fix earlier this session, just on the
// ~13.5MB heap budget instead of the 512KB VRAM one. Enabling this bounds
// the cache to the one resource that actually benefits (gui/items.png) and
// restores the clear-before-insert this flag also gates, so every other
// decode is a one-shot read exactly as it already is on PC/vanilla.
#undef  PLATFORM_BOUNDED_DECODED_TEXTURE_CACHE
#define PLATFORM_BOUNDED_DECODED_TEXTURE_CACHE    1

// Fourth find in the same sweep: World::getClosestPlayer() (World.cpp) has a
// PS2-only fast path for the common single-player case -- skip the generic
// playerEntities vector scan entirely and go straight to index 0 with float
// (not double) distance math, already proven safe there. DSi is just as
// single-local-player as PS2 (PLATFORM_FLOAT_ENTITY_AI_MATH is already
// shared with PS2 via PlatformGameTuning.h's PS2||DSi branch, so the float
// math half of this was already active -- only the outer flag that lets the
// fast path trigger at all was missing). This is on the mob-AI hot path
// (every hostile/passive mob's target-seeking tick calls it), the exact
// kind of per-entity-per-tick cost this session has repeatedly found worth
// trimming on this hardware. Zero behaviour change when there is exactly
// one player, which this platform always has: the generic loop it replaces
// computes the identical result for a one-element vector, just through a
// vector iteration and double-precision arithmetic instead of a direct
// index and float arithmetic.
#undef  PLATFORM_SINGLE_LOCAL_PLAYER
#define PLATFORM_SINGLE_LOCAL_PLAYER              1

// Read-only worlds (prebuilt maps) never need to keep a dirty chunk resident
// for a later save, so they can use a faster unload throttle than a normal
// world -- same values PS2 uses, since this is again about I/O-stall shape, not
// the radius.
#undef  PLATFORM_READ_ONLY_CHUNK_CACHE_RADIUS
#define PLATFORM_READ_ONLY_CHUNK_CACHE_RADIUS              PLATFORM_CHUNK_CACHE_RADIUS
#undef  PLATFORM_READ_ONLY_CHUNK_UNLOAD_RADIUS
#define PLATFORM_READ_ONLY_CHUNK_UNLOAD_RADIUS             PLATFORM_CHUNK_UNLOAD_RADIUS
#undef  PLATFORM_READ_ONLY_MAX_CHUNK_UNLOADS_PER_TICK
#define PLATFORM_READ_ONLY_MAX_CHUNK_UNLOADS_PER_TICK      4
#undef  PLATFORM_READ_ONLY_MIN_UNUSED_TICKS_BEFORE_UNLOAD
#define PLATFORM_READ_ONLY_MIN_UNUSED_TICKS_BEFORE_UNLOAD  10

// The End dimension eagerly generates every chunk within
// PLATFORM_END_RESIDENT_CHUNK_RADIUS in one synchronous pass on arrival
// (World::isChunkResident() never lets those columns unload -- ChunkProvider.cpp)
// and keeps them ALL resident for the whole visit, not just the normal cache
// radius above. PS2 sizes this at radius 5 (121 columns) against its own
// comment's "~3-3.5 MB out of ~14.5 MB free" measurement -- a real number for
// PS2's 32 MB total budget, not DSi's. DSi's entire NORMAL chunk cache
// (radius 1, 9 columns) is deliberately budgeted at only ~2 MB out of this
// file's own 12-13.5 MB total heap ceiling (see the file banner); inheriting
// PS2's End radius unmodified would eagerly generate 121 columns -- over 13x
// DSi's entire normal chunk-cache footprint -- against a heap roughly a
// third the size PS2 sized 121 columns against. Disabled outright (-1, the
// same sentinel PC's own default branch in PlatformGameTuning.h already
// uses -- World::isChunkResident() treats any negative radius as "nothing is
// forced resident") rather than picked as a smaller-but-still-eager number:
// unmeasured on real DSi hardware (nobody has visited the End on this port
// yet), so the conservative choice is to let it stream like every other
// dimension instead of guessing a radius that might still be too large.
#undef  PLATFORM_END_RESIDENT_CHUNK_RADIUS
#define PLATFORM_END_RESIDENT_CHUNK_RADIUS       -1

// New-world preload: one chunk each way (16 blocks), half of PS2's 32 -- the
// preload window should not be bigger than the cache radius it is filling.
#undef  PLATFORM_PRELOAD_RADIUS_BLOCKS
#define PLATFORM_PRELOAD_RADIUS_BLOCKS           16
// Chunk prefetch while walking: on for the DSi (user decision), off on the
// plain DS (DsOriginal block below).
#undef  PLATFORM_ENABLE_CHUNK_PREFETCH
#define PLATFORM_ENABLE_CHUNK_PREFETCH           1

// Vanilla will not tick an entity unless a 32-block area around it is loaded.
// With a 3x3 chunk cache that guard can starve the local player's own ticking
// (see the identical PS2 comment in Ps2CoreTuning.h -- same cause, same fix):
// only require the entity's own chunk to be loaded.
#undef  PLATFORM_PLAYER_UPDATE_CHUNK_RANGE_BLOCKS
#define PLATFORM_PLAYER_UPDATE_CHUNK_RANGE_BLOCKS 0

// SD card write latency through BlocksDS's FatFs has not been measured yet on
// this port. Default to PS2's conservative answer (no background autosave,
// explicit save only) rather than guessing that a microSD card is "obviously
// fast enough" -- if a measured run shows the incremental save path is cheap
// here, this is the knob to flip back on.
#undef  PLATFORM_DISABLE_RUNTIME_AUTOSAVE
#define PLATFORM_DISABLE_RUNTIME_AUTOSAVE        1
#undef  PLATFORM_SKIP_NEW_WORLD_FULL_SAVE
#define PLATFORM_SKIP_NEW_WORLD_FULL_SAVE        1
#undef  PLATFORM_INCREMENTAL_CHUNK_SAVE_LIMIT
#define PLATFORM_INCREMENTAL_CHUNK_SAVE_LIMIT    2

// Real-hardware log evidence: a world-exit frame took 4313ms, with ~2.5s of
// that unaccounted for by anything previously instrumented. Traced to
// Minecraft::changeWorld()'s synchronous oldWorld->saveWorldIndirectly() call,
// which blocks on ChunkProvider::saveChunks(flag=true, ...) before theWorld is
// even swapped. That full exit save has always cost this much -- what's new
// here is making it visible. saveChunks()'s progress-bar update only fires
// every PLATFORM_SAVE_PROGRESS_UPDATE_INTERVAL chunks saved; vanilla's value
// of 10 never fires on DSi, since a DSi world rarely has 10 dirty chunks to
// save on exit, leaving the loading screen frozen with no feedback for the
// whole save. LoadingScreenRenderer::setLoadingProgress() already
// self-throttles its actual screen presents to once per 100ms internally, so
// calling it after every single chunk here is always safe -- it just lets
// the (rare, small) cases that do have enough dirty chunks actually redraw.
#undef  PLATFORM_SAVE_PROGRESS_UPDATE_INTERVAL
#define PLATFORM_SAVE_PROGRESS_UPDATE_INTERVAL   1

// Real-hardware evidence (reported: 80-190ms "worldTick" spikes, worst right
// after a burst of chunks streams in): World::TickUpdates() drains its
// scheduledTickTreeSet (fluid spread, leaf decay, redstone, crop growth) in
// one synchronous call, capped only at vanilla's own 1000 entries with no
// time bound beyond that count -- see Ps2WorldTuning.h's
// PS2_MAX_SCHEDULED_TICK_UPDATES for the full explanation, kept at vanilla's
// 1000 there since PS2 has real headroom for it. A newly streamed-in DSi
// chunk with active water/lava/crops can schedule far more than this
// console's own per-tick budget can absorb in one call, all due the same
// world tick. 100 is a first estimate (a tenth of vanilla's cap, the same
// conservative-first-measurement shape as PS2_RANDOM_TICK_CHUNKS_PER_TICK's
// own round-robin fix for the analogous updateBlocksAndPlayCaveSounds spike)
// -- not yet measured against a real chunk-load-heavy session; the backlog
// simply continues over more world ticks rather than being dropped, so this
// trades tick-processing latency (fluids/redstone catching up a few ticks
// later under heavy load) for removing the synchronous stall.
#undef  PLATFORM_MAX_SCHEDULED_TICK_UPDATES
#define PLATFORM_MAX_SCHEDULED_TICK_UPDATES      100

// The other half of the fix above, same real-hardware shape as
// PLATFORM_LIGHTING_BUDGET_US (World::updatingLighting(), PlatformGameTuning.h):
// a real-hardware log taken AFTER the 100-entry cap above still showed
// "worldTick" spikes of 174/327/361/821ms -- worse than the 80-190ms the cap
// was sized against, not better. The cap bounds how many scheduled ticks
// World::TickUpdates() drains per call, but never how long each one takes:
// every one of those 100 runs an arbitrary Block::updateTick(), and fluid
// flow / redstone propagation are exactly the kind of call whose cost swings
// by an order of magnitude with what it actually touches (same reasoning
// PS2_LIGHTING_BUDGET_US's own comment gives for lighting jobs) -- a run of
// chunks with active water or a redstone contraption can make 100 of those
// average several ms each instead of the usual fraction of one.
//
// 3000us (3ms) adds a wall-clock ceiling on top of the existing count cap:
// TickUpdates() now stops and returns as soon as EITHER limit is hit,
// exactly like updatingLighting() already does with its own budget. Not a
// correctness risk: an entry not reached this call is simply still in
// scheduledTickTreeSet for the next world tick, the same "catches up a few
// ticks later instead of stalling" trade the 100-entry cap above already
// made, just with a bound that actually tracks wall-clock time instead of
// hoping a fixed count stays cheap. First estimate, same as every other
// unmeasured budget in this file -- revisit once a real-hardware log with
// this change confirms "worldTick" no longer spikes past a few ms.
#undef  PLATFORM_TICK_UPDATES_BUDGET_US
#define PLATFORM_TICK_UPDATES_BUDGET_US          3000

// Ambient world particles (torch flame, lava drip, portal sparkle, ...):
// World::randomDisplayUpdates() probes PLATFORM_RANDOM_DISPLAY_PROBES nearby
// block positions every tick (6 RNG draws + a block lookup each) purely to
// decide whether to spawn one of these. PS2 already cut this from vanilla's
// 1000 probes to 250 (see the "347 ms slowTick=randomDisplay spike" comment
// in Ps2WorldTuning.h) but left the feature itself on, and DSi inherited
// that 250-probe value wholesale. Real-hardware reports from this port
// (also on Wii, which has more headroom than either of these) still show
// randomDisplay costing 110+ ms a tick even at 250 probes -- user-reported,
// specifically noticeable while falling through the world (the still-open
// fall-through-the-floor bug this session is chasing), on hardware with by
// far the least CPU/memory budget of the three. PLATFORM_SKIP_WORLD_PARTICLES
// already exists for exactly this: World::randomDisplayUpdates() returns
// immediately when it is set, skipping the probe loop entirely rather than
// running it and discarding every result. DSi-only: PS2/Wii keep whatever
// ambient particle density they already have, since this is not a change
// either of those platforms asked for.
#undef  PLATFORM_SKIP_WORLD_PARTICLES
#define PLATFORM_SKIP_WORLD_PARTICLES             1

// Toggle for day/night/torch lighting (EntityRenderer.cpp's updateLightmap()
// -> renderSetLightmapColors(), consumed per-vertex by RenderAPI_DSI.cpp's
// drawInterleavedMesh()). Real-hardware A/B test, both with
// emitColorIfChanged()'s redundant-colour dedup in place: lighting on was
// still noticeably slower than lighting off, not just "a bit off" -- off
// stays the default until a further optimization pass (greedy meshing,
// fewer draw calls, ...) closes more of that gap. Flip to 1 to re-test; the
// EntityRenderer.cpp/RenderAPI_DSI.cpp wiring itself is unaffected either
// way. See EntityRenderer.cpp's
// `defined(PS2_PLATFORM) || (defined(DSI_PLATFORM) && PLATFORM_DSI_LIGHTMAP_ENABLED)`
// guard, the only place this is read.
// Off again (0): with it on (fixed-daylight table) the real-hardware test of
// build d3b8eb1 showed black patches (stale light in some chunks), torch light
// spreading a few blocks at a time, and a slower game. Lighting stays off
// until the light engine itself is made fast and complete enough for it.
#undef  PLATFORM_DSI_LIGHTMAP_ENABLED
#define PLATFORM_DSI_LIGHTMAP_ENABLED              0

// Greedy meshing (src/dsi/render/DsiGreedyMesh.cpp): PLATFORM_ENABLE_GREEDY_MESH
// is already 1 here via PlatformGameTuning.h's PLATFORM_PS2||PLATFORM_DSI branch
// (PS2_ENABLE_GREEDY_MESH) -- these two are DSi's own counterparts to PS2's
// PS2_GREEDY_MAX_MERGE/PS2_GREEDY_SLICES_PER_STEP (Ps2MeshTuning.h), not aliased
// through the generic PLATFORM_ table because nothing else reads them.
//
// DSI_GREEDY_MAX_MERGE matches PS2's own value (2, not the algorithm's 16-wide
// ceiling): DsiGreedyMesh.cpp's merged-quad UV span does not scale with
// width/height (see its header comment -- DS has no hardware region-repeat to
// tile a scaled span against), so a merged quad's single source tile is
// stretched across the merged area instead of tiled. Capping merges at 2x2
// bounds that stretch to something unnoticeable rather than letting a long
// flat run (a 16-wide floor, say) stretch one 16px tile across 16 blocks.
#undef  DSI_GREEDY_MAX_MERGE
#define DSI_GREEDY_MAX_MERGE                     2

// User-requested LOD experiment (see dsi_set_greedy_max_merge_override()'s
// own comment, DsiGreedyMesh.h): a wider merge cap used ONLY for sections
// sitting inside DSi's own fog-hidden band, where the extra texture stretch
// this allows is already hard to make out. 4 is a first, deliberately
// conservative guess, matching the same "2 is unnoticeable, go further only
// where something already hides it" reasoning that set the unconditional
// cap above -- unmeasured on real hardware, same as every other first-guess
// knob in this file.
#undef  DSI_GREEDY_MAX_MERGE_FAR
#define DSI_GREEDY_MAX_MERGE_FAR                 4

// DSI_GREEDY_SLICES_PER_STEP: how many of a face direction's up-to-16 planes
// the greedy sub-phase scans in one dsiBuildRendererStep() call before
// returning to let the rest of the frame run. Half of PS2's 4 -- DSi's ARM9 has
// no hardware FPU at all (PS2's EE does), the same reasoning DsiWorldTuning.h's
// own banner gives for every other budget in this file being tighter than
// PS2's, and this is unmeasured on real hardware yet (see that banner): a
// smaller slice keeps the worst case per-step cost bounded while there is
// still no frame-time measurement to size it against directly.
//
// 2 -> 1: the greedy loop now stops once PLATFORM_CHUNK_BUILD_STEP_US is
// spent (see WorldRendererDsi.cpp), but only between batches, so a batch is
// the granularity of that bound. One 16x16 slice per batch keeps a single
// batch inside DSI_VBLANK_SLACK_GUARD_US; DSI_GREEDY_BATCHES_PER_CALL below
// doubles to keep the same 12-slice ceiling per call when slices are cheap.
#undef  DSI_GREEDY_SLICES_PER_STEP
#define DSI_GREEDY_SLICES_PER_STEP               1

// DSI_GREEDY_BATCHES_PER_CALL: how many DSI_GREEDY_SLICES_PER_STEP-sized
// batches WorldRendererDsi.cpp's dsiBuildRendererStep() runs back-to-back in
// ONE call before yielding, instead of exactly one. Real-hardware evidence
// (see that call site's own comment): at 1 batch/call, a section's whole
// 6-face greedy phase needed 48 separate calls -- 48 frames -- to finish,
// and PLATFORM_CHUNK_BUILD_STEP_US (the elapsed-time budget that would
// otherwise cap a call's cost) is 0 for DSi, inherited from PS2 unmodified,
// so nothing was actually bounding how long that window could stretch. A
// world never sits still that long without SOMETHING marking a section
// dirty (fluid flow, a scheduled tick), and dsiResetBuildState() discards a
// build's entire progress -- greedy phase included -- on any such interrupt,
// so sections were restarting before they ever finished: confirmed via
// memtrend's rebuilds= counter climbing tens of times a second while
// chunks/entities/heap stayed completely flat.
//
// 6 batches/call cuts the frames-to-finish by the same factor (48 -> 8),
// without jumping straight to "the whole phase in one call", which risks
// reproducing the single-frame spike slicing was introduced to avoid in the
// first place (see Ps2GreedyMesh.h's own account of that exact problem on
// PS2 -- whose EE has no FPU gap to DSi's ARM9 at all, this platform's
// weakest link). Unmeasured against real per-step timing, same as
// DSI_GREEDY_SLICES_PER_STEP itself; revisit both together once a real
// build-time profile exists.
//
// 6 -> 12 with DSI_GREEDY_SLICES_PER_STEP 2 -> 1: the same 12-slice ceiling
// per call, now only an upper bound -- PLATFORM_CHUNK_BUILD_STEP_US (3 ms,
// no longer 0 on DSi) is what normally ends the call.
//
// 12 -> 96 (the whole 6 x 16-slice phase): log 286189b2 had 30-110 build
// steps per section at ~130-160 us of fixed cost each (setup, chunk cache and
// RenderBlocks prep, tessellator capture) -- 4-14 ms of a 34-73 ms section.
// Slices with no exposed face cost almost nothing, so the call count was
// mostly overhead; PLATFORM_CHUNK_BUILD_STEP_US still ends a call after 3 ms.
#undef  DSI_GREEDY_BATCHES_PER_CALL
#define DSI_GREEDY_BATCHES_PER_CALL              96

// EMERGENCY KILL SWITCH, real-hardware evidence: Config::isConnectedTextures()
// defaulted to true on DSi for this whole session (GameSettingsBackend_DSI.cpp
// returned 0, not 3, from platformGameSettingsDefaultConnectedTextures() --
// now fixed), and WorldRendererDsi.cpp's dsiAllowGreedyMesh gates the whole
// greedy phase on !isConnectedTextures(). That means the greedy-mesh code
// path in DsiGreedyMesh.cpp had NEVER ACTUALLY EXECUTED on real hardware
// before the default fix landed -- every earlier "greedy mesh" build this
// session ran the plain per-block path the whole time.
//
// The very first real-hardware run with the default fix applied (user debug
// log, same session) showed a catastrophic steady-state regression: render
// time pinned at ~212-240ms EVERY frame (not a spike -- min and max nearly
// identical across a long, otherwise-idle stretch with rebuilds= frozen, i.e.
// no rebuilding in flight, just steady replay cost), matching the user's own
// "4 fps" report almost exactly (1000/213 =~ 4.7 fps). That is far worse than
// this platform's established non-greedy baseline (~130-165ms/frame render
// under comparable load, from this same session's earlier logs).
//
// ROOT-CAUSED: not a replay-cost regression at all, and not a bug in
// DsiGreedyMesh.cpp's algorithm (which really is sound -- bounded 16x16
// mask, no double-render against the per-block loop's skip check, same
// capture/repack/replay path as ordinary terrain, all independently
// re-confirmed while chasing this). The real bug was a step-accounting gap
// in WorldRendererDsi.cpp's dsiBuildRendererStep(): the greedy branch did
// real, non-trivial work (up to DSI_GREEDY_BATCHES_PER_CALL batches of
// DSI_GREEDY_SLICES_PER_STEP mask slices each call) but never incremented
// `processed`, the one signal dsiStepDidWork -- and therefore
// RenderGlobal.cpp's MeshBudget::run(), via lastTerrainBuildStepDidWork()
// -- uses to decide whether a call's real measured wall-clock cost counts
// toward the per-frame build budget (PLATFORM_CHUNK_BUILD_BUDGET_MS, ~6ms)
// and the per-frame update-count cap (~10). Every greedy-only call looked
// like "did nothing" to the scheduler, so neither cap ever tripped: up to
// PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME (32) sections mid-greedy-
// build could each get a full, uncapped greedy call in the SAME frame,
// with zero budget enforcement -- exactly the "render time pinned at a
// scene-independent constant, rebuilds frozen" signature the original
// report described (it depends on how many sections are mid-build, not
// what's actually visible), not a per-vertex replay problem. Fixed by
// charging `processed += dsiGreedyBatchesThisCall` at the end of the
// greedy branch, restoring the same accounting the per-block loop's own
// `++processed` already gives the scheduler.
//
// Re-enabled. Needs a real-hardware frame-time confirmation like every
// other fix in this file -- if it regresses again, the restarts=/rebuilds=
// memtrend counters (Minecraft.cpp) and a per-frame "greedy calls this
// frame" count are the next diagnostic to reach for before assuming the
// algorithm itself is at fault again.
#undef  DSI_GREEDY_MESH_RUNTIME_ENABLED
#define DSI_GREEDY_MESH_RUNTIME_ENABLED           1

// Ported from upstream OptiCraft Heritage Edition's PS2 fix (Ps2MeshTuning.h's
// PS2_RAIN_SPLASH_PARTICLES_PER_TICK/PS2_ENTITY_FIRE_MAX_LAYERS/
// PS2_ENTITY_FIRE_LAYER_STEP), which this fork's own PS2 code predates and
// therefore never had either -- these are DSi's own counterparts, not
// aliased through the generic PLATFORM_ table because nothing else reads
// them, same reasoning as DSI_GREEDY_MAX_MERGE above.
//
// EntityRenderer::addRainParticles() still runs vanilla's full 100-attempt
// ground-splash burst every tick even with the rain/snow curtains themselves
// already skipped (PLATFORM_SKIP_WORLD_PARTICLES only covers ambient
// randomDisplayUpdates() particles, a separate system) -- each attempt that
// lands can spawn an EntityRainFX with its own lifetime, alpha-tested quad,
// and Tessellator vertex work. Originally reused PS2's own measured value
// (4/tick). Upstream later found even that 4/tick could "keep effects around
// 3-4 ms/tick" and push its GPU queue past 80% on real PS2 hardware, and
// tightened its own PS2_RAIN_SPLASH_PARTICLES_PER_TICK to 2/tick (upstream
// commit 6456969, "perf(ps2) tighten world particle budget" -- not ported to
// this fork's own Ps2MeshTuning.h, since PS2 isn't this fork's target and
// that file is otherwise untouched here; only the DSi-relevant reasoning is
// applied below). Following the same reasoning here: DSi's ARM9 has no FPU
// at all, strictly weaker than PS2's EE
// for this same per-particle float work, so if 4/tick was too much on PS2 it
// is not obviously safe on DSi either. This is an EXTRAPOLATION from PS2's
// measurement, not a DSi-hardware confirmation of its own -- flag for
// real-hardware re-measurement (does rain near open water still feel smooth
// at 2/tick, and did it actually help) rather than treating 2 as settled.
#define DSI_RAIN_SPLASH_PARTICLES_PER_TICK       2

// The other half of that same upstream commit (6456969, "perf(ps2) tighten
// world particle budget") that the comment above never ported: besides the
// rain-splash rate it also cut PS2_MAX_PARTICLES_PER_LAYER from 256 to 128
// (EffectRenderer.cpp's hard cap on how many particles -- block-break smoke,
// splashes, bubbles, everything in EffectRenderer's own layers -- can exist
// at once before new ones stop spawning), citing real PS2 hardware evidence
// of a saturated particle workload costing 3-4 ms/tick and pushing its GS
// queue past 80% even once chunk rebuilding had stopped. Unlike the
// rain-splash constant, PLATFORM_MAX_PARTICLES_PER_LAYER already is read
// through the generic PLATFORM_ table (EffectRenderer.cpp), and DSi was
// still inheriting PS2's PRE-fix 256 wholesale (PlatformGameTuning.h's
// PLATFORM_PS2||PLATFORM_DSI alias block, unconditionally) -- this was
// simply missed when the rain-splash half was ported, not a deliberate
// choice to keep the looser cap. Matching PS2's own now-tightened value
// here, same "DSi's ARM9 has no FPU at all, extrapolating from PS2's own
// measurement on stronger hardware" reasoning as DSI_RAIN_SPLASH_PARTICLES_
// PER_TICK above -- flag for the same real-hardware re-confirmation.
#undef  PLATFORM_MAX_PARTICLES_PER_LAYER
#define PLATFORM_MAX_PARTICLES_PER_LAYER         128

// Render::renderEntityOnFire() draws a stack of heavily overlapping fire
// billboards -- vanilla's 0.45 step produces about five layers per burning
// mob. Same reasoning and same values as PS2's fix: three broader-spaced
// layers keep the silhouette covered while cutting fill-rate and generic
// Tessellator vertex work for every burning entity on screen.
#define DSI_ENTITY_FIRE_MAX_LAYERS                3
#define DSI_ENTITY_FIRE_LAYER_STEP                0.70f

// How many vertices WorldRendererDsi.cpp's dsiRepackCapturedMeshStep() phase
// converts/compiles per dsiBuildRendererStep() call. Real-hardware evidence
// (renderphase log's "build" column): converting a whole finished section's
// mesh to the DS GPU's v16/t16 fixed-point layout and compiling its GX FIFO
// command stream in one unconditional, unbudgeted shot -- as this used to run
// the instant a pass's block loop finished -- spiked a single call as high as
// 172ms on a section with enough visible geometry, because
// PLATFORM_CHUNK_BUILD_BLOCKS_PER_STEP (512) only ever bounded the per-block
// loop before it, never this repack work, and PLATFORM_CHUNK_BUILD_STEP_US
// (the elapsed-time budget that would otherwise have caught it) is 0 for DSi,
// inherited from PS2 unmodified.
//
// Real-hardware evidence this was too conservative: a dedicated diagnostic
// (RenderAPI_DSI.cpp's "meshreplay" line, added once the "opaque" render-
// phase cost itself was traced here) measured the SLOW, uncompiled replay
// path -- taken by any mesh still mid-repack, still-float glVertex3f()/
// glTexCoord2f() calls, the exact per-vertex soft-float cost this budget
// exists to bound -- carrying up to ~9900 vertices in a SINGLE FRAME,
// repeatedly, not just at world load. At 256 vertices/call and at least two
// calls needed per mesh regardless of size (dsiRepackCapturedMeshStep()'s
// own comment: position/texcoord and command-compile are always separate
// calls), a section's repack could take many more frames to finish than
// this platform's own mesh-dirty rate (lighting floods chief among the
// causes already documented in this file) allows before the next rebuild
// restarts it from scratch -- so most of the visible world stayed stuck on
// the expensive path continuously instead of the "a few more frames" the
// original comment expected.
//
// 256 was a first estimate, not a measurement (see this file's own banner):
// each vertex here costs a handful of soft-float multiplies on this FPU-less
// ARM9 (floattov16()/floattot16()), roughly the same per-unit cost as a
// block in the per-block loop above, which already tolerates up to
// PLATFORM_CHUNK_BUILD_BLOCKS_PER_STEP=512 per call under its own 3ms
// PLATFORM_CHUNK_BUILD_STEP_US cap. Quadrupled to 1024 -- closer to that
// loop's own scale instead of half of it, while this repack loop still has
// no time-based cap of its own to fall back on if that proves too much in
// one call; a smaller, safer step up than jumping straight to "whole mesh
// in one call" with no real-hardware number yet to size that against.
// Revisit (together with PLATFORM_CHUNK_BUILD_STEP_US/_BUDGET_MS above) once
// a real-hardware log with THIS change shows whether meshreplay's slow-path
// vertex count actually drops, or whether the remaining gap is rebuild
// frequency (the lighting-flood fixes above) rather than repack throughput.
#define DSI_MESH_REPACK_VERTICES_PER_STEP         1024

// Caps how many times dsiRepackCapturedMeshStep()'s stage 1 will bounce a
// mesh back to stage 0 to re-check texture residency before giving up for
// good (same terminal "draw the slow float path forever for this build"
// outcome a non-quad primitive already gets). Real-hardware regression this
// exists to prevent: an earlier version of this retry had NO cap at all --
// if a mesh's texture simply never became resident (confirmed on a brand
// new world, where several textures load in a burst right as the first
// sections start building, occasionally evicting one that was already
// resident a moment earlier), that mesh's dsiRepackCapturedMeshStep() call
// never returned true, which meant WorldRendererDsi.cpp's publish step
// (the staging-to-live mesh swap) never ran for that section -- not "slow",
// genuinely invisible, forever, while collision/movement kept working fine
// since those read the World's block data directly, never the mesh. Capped
// retry keeps the self-heal this was added for (a texture that becomes
// resident within a few frames, the common case) while guaranteeing forward
// progress -- the mesh always reaches stage 2 one way or another within a
// bounded number of calls, same as the original uncapped-give-up version
// always did. 4 chosen the same way every other first-estimate knob in this
// file is: generous enough that the ordinary "texture shows up next frame or
// two" case never hits it, small enough that the worst case is still only a
// handful of frames before falling back, not forever.
#define DSI_MESH_REPACK_MAX_RETRIES                4

// The repack spike above and the greedy-mesh regression DSI_GREEDY_MESH_
// RUNTIME_ENABLED's own comment describes both trace back to the same root
// cause: PLATFORM_CHUNK_BUILD_STEP_US, the ONE generic elapsed-time check
// dsiBuildRendererStep() already has wired in (its per-block loop's own
// `if ((processed & 15) == 0 && PLATFORM_CHUNK_BUILD_STEP_US > 0) { ... break
// ...}`, WorldRendererDsi.cpp), is 0 here -- inherited from PS2 unmodified --
// which makes that check a permanent no-op. Both regressions needed their own
// specific, narrowly-targeted budget (DSI_MESH_REPACK_VERTICES_PER_STEP
// above, DSI_GREEDY_BATCHES_PER_CALL) because the one mechanism meant to
// catch an overlong call generically was never actually doing anything.
//
// Upstream has since enabled this same budget for PS2 itself (PS2_CHUNK_
// BUILD_STEP_US, 0 -> 4000, PS2_CHUNK_BUILD_TIME_CHECK_BLOCKS 32): a
// real-hardware log walking around open water showed the build phase
// averaging 6-10 ms/frame but individual chunk-build samples still reaching
// 22-27 ms, coinciding with a 20-25 FPS oscillation -- on the EE, which
// unlike DSi's ARM9 has a real FPU. Not ported to this fork's own
// Ps2MeshTuning.h (PS2 isn't this fork's target, same reasoning as every
// other upstream PS2 commit this file cites); only the DSi-relevant value
// below.
//
// This is a GENERIC safety net, not a replacement for the two specific
// fixes above: unlike those, it catches any call that overruns for ANY
// reason, including ones not yet profiled. 3000us (3ms, tighter than PS2's
// 4ms for the same weaker-CPU reasoning as every other unmeasured knob in
// this file) with DSi's own existing 16-block check granularity (finer than
// PS2's new 32-block one, so no PLATFORM_CHUNK_BUILD_TIME_CHECK_BLOCKS
// override is needed here) -- a first estimate, flagged like every other
// knob in this file for real-hardware re-measurement once a frame-time log
// exists to size it against directly.
#undef  PLATFORM_CHUNK_BUILD_STEP_US
#define PLATFORM_CHUNK_BUILD_STEP_US               3000

// The other half of the same real-hardware finding above: upstream also
// tightened PS2_CHUNK_BUILD_BUDGET_MS, the shared PER-FRAME ceiling on total
// mesh-build time across however many dsiBuildRendererStep() calls
// RenderGlobal::updateRenderers() makes that frame (checked between calls,
// not inside one -- PLATFORM_CHUNK_BUILD_STEP_US above is the per-call
// bound), from 6 to 4, citing the same open-water profiling run. DSi was
// still inheriting the pre-fix 6 wholesale (this file's own banner
// originally left every render/mesh-timing knob on the desktop/PS2 default
// "until real frame-time measurements exist" -- several now do, this file's
// own growing set of real-hardware-cited fixes above among them). 3, not
// matching PS2's new 4, for the same weaker-ARM9 reasoning as every other
// unmeasured knob here -- but not lower: PLATFORM_CHUNK_BUILD_STEP_US above
// already needs up to 3ms for one call's own sub-budget, and a per-frame
// ceiling below what a single call is allowed to spend would leave calls
// unable to use their own granted time.
// Raised 3 -> 5 ms while the game is held to 30 FPS (Java worlds always, simplified worlds
// when the 60 FPS option is off) so sections reach the screen sooner while moving; the
// unlocked-60 simplified mode keeps its 3 ms (and RenderGlobal halves it again there).
#undef  PLATFORM_CHUNK_BUILD_BUDGET_MS
#define PLATFORM_CHUNK_BUILD_BUDGET_MS              DSI_BUDGET(5, 5, 4) // 60 FPS: between the old 3 and 5 (user request; halved per frame at 60)

// The other knob this same scheduler leans on, also still PS2's unmodified
// default (32): how many dirty/building WorldRenderers RenderGlobal.cpp's
// updateRenderers() even CONSIDERS in a frame, before the budget/count caps
// above get a say. rendererUpdateCandidates is partial_sort()ed by priority
// (urgentRebuild, then in-progress, then frustum/distance) but only its
// first PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME entries are ever
// looked at again that frame -- anything past that position is skipped
// entirely this frame, however much of PLATFORM_CHUNK_BUILD_BUDGET_MS/
// PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME is still unspent.
//
// Real-hardware evidence (debug.log, active exploration): meshreplay's
// SLOW-path replay count/vertex total (see DSI_MESH_REPACK_VERTICES_PER_STEP's
// own comment for what that diagnostic measures) stayed pinned at 60-150
// meshes / 70,000-200,000 vertices per 20-frame window continuously, not
// just at world load, with "opaque" render cost tracking it almost exactly
// (24ms when slow dipped to 60, 48-60ms when it climbed back to 100-150) --
// yet the "build" column (actual repack/convert work) measured only
// 8-20ms/20 frames, an order of magnitude less. With PLATFORM_VISIBLE_
// CHUNK_RADIUS=1 (9 columns typically, observed growing to 15-16 during
// streaming) and this engine's 16-block-tall WorldRenderer sections (up to
// 8 per column), the realistic in-view candidate pool is in the 70-130
// range -- comfortably past the inherited cap of 32, meaning a real chunk
// of concurrently mid-build sections was silently excluded from the
// scheduler's sorted window every single frame, independent of whether
// time/count budget was actually exhausted.
//
// This alone was not the whole gap -- see dsiBuildRendererStep()'s own
// repack-loop comment (WorldRendererDsi.cpp) for the other half: repack-only
// calls never charged dsiStepDidWork, so they never tripped exhausted()
// either, which (before that fix) meant every call that DID make it past
// this cap was already "free" against the budget. Raising this cap is safe
// specifically because that other fix now makes PLATFORM_CHUNK_BUILD_
// BUDGET_MS/PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME the real, enforced
// ceiling on total per-frame cost regardless of how many candidates this
// macro admits to the sorted window -- this number only controls how many
// DISTINCT sections get a chance to spend that budget, not how much total
// work happens. Doubled rather than raised to the full ~130 worst case,
// same incremental-step-not-the-whole-jump reasoning as every other budget
// in this file (e.g. DSI_GREEDY_BATCHES_PER_CALL's 48->8, not 48->1); revisit
// together with the two caps above once a real-hardware log with both fixes
// shows whether the slow-path backlog actually drains now.
//
// That revisit happened: a later real-hardware debug.log (active exploration,
// chunks staying 9-16 the whole session) still showed meshreplay's slow-path
// replay count oscillating 40-103 every 20-frame window for the ENTIRE log,
// never trending toward 0 -- including several windows (slow=100, 100, 103)
// where the active-builder count this log implies already exceeds this
// macro's 64-candidate window outright, meaning some already-in-progress
// repacks were not even considered for a call slot that frame, let alone
// granted one. fast=220/4160v stayed exactly constant the whole log (the
// steady-state resident renderer count once fully converted), confirming the
// slow-path backlog is a genuinely separate, non-draining population, not
// noise. Doubled to 128 -- comfortably above the peak 103 observed plus
// margin for the rest of this platform's ~220-renderer universe to be
// mid-transition at once during a heavier flood -- same reasoning as every
// other doubling in this file: PLATFORM_CHUNK_BUILD_BUDGET_MS's wall-clock
// ceiling (not this count) is the real per-frame cost safety net, so widening
// how many candidates get CONSIDERED cannot by itself raise per-frame cost,
// only let more of them actually compete for the call budget below.
//
// REVERTED: that reasoning missed the actual mechanism. PLATFORM_CHUNK_
// BUILD_BUDGET_MS bounds how much the scheduler spends per frame, but it does
// NOT bound how many DISTINCT sections that time gets spread across -- widening
// the candidate pool (and the call cap below) just means more sections start
// competing for the same fixed 3ms, so each one gets a smaller share and takes
// LONGER to finish, growing the "currently mid-repack" population instead of
// draining it. Real-hardware confirmation, same debug.log comparison
// methodology as every other knob here: the very next log, with 128/48 in
// place, showed meshreplay's slow-path vertex count averaging 88,446/window
// (peak 213,396) versus the PRIOR build's (64/24) 67,110 average (peak
// 141,280) -- roughly 30-50% WORSE, not better, and the user's own real-time
// impression matched ("el rendimiento está peor que antes"). Reverted to 64:
// admission should not outrun the wall-clock budget that actually gates
// progress. The real lever for draining this backlog, if it needs revisiting
// again, is PLATFORM_CHUNK_BUILD_BUDGET_MS itself (raising the clock), not
// how many candidates are allowed to queue behind it.
#undef  PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME
#define PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME 64

// Sections mid-build at once (RenderGlobal::updateRenderers()): each build
// keeps its block slab, chunk cache and paused greedy slice warm instead of
// a round robin over every queued section evicting them on every step.
#define DSI_MAX_CONCURRENT_BUILDS                 2

// Follow-up to the dsiStepDidWork fix above (WorldRendererDsi.cpp's repack-
// loop comment): that fix was necessary -- repack-only calls now correctly
// cost against the scheduler's budget instead of being invisible to it --
// but it also means repack calls now COMPETE with block-walk calls for the
// same shared counters this macro caps: PLATFORM_MAX_RENDERER_UPDATES_PER_
// FRAME (still PS2's unmodified 10) and PLATFORM_CHUNK_BUILD_BUDGET_MS
// (3ms, already DSi-tuned above). Real-hardware re-confirmation after both
// fixes landed: meshreplay's slow-path vertex count improved (a measured
// ~4 FPS gain) but still plateaus for long stretches at the same static
// count instead of draining toward zero -- consistent with the 10-call
// ceiling now being spent on a mix of repack AND block-walk work per
// frame, where before this same file's accounting gap let repack calls
// through for free. PLATFORM_CHUNK_BUILD_BUDGET_MS's wall-clock ceiling
// (the real safety net against per-frame cost, same reasoning as the
// candidate-cap comment above) is unaffected by raising this -- a call
// that is cheap still only has to wait for 3ms of total cost to accrue,
// not for a fixed call count, so this number mostly decides how many
// cheap calls can run before that clock (not a cost budget of its own)
// runs out. Matched to PLATFORM_URGENT_MESH_STEP_CAP (24) just above,
// since both already share the same "how many budgeted steps fit in one
// frame" shape and DSi already settled that number for the urgent lane.
// Revisit together with the candidate cap once a real-hardware log with
// THIS change shows whether the backlog drains instead of plateauing.
//
// That revisit happened too -- see the candidate cap's own comment just
// above for the log this is sized against (slow-path replay count pinned
// at 40-103, never draining, for the whole session). Doubled to 48,
// matching the candidate cap's own doubling: the wall-clock ceiling
// (PLATFORM_CHUNK_BUILD_BUDGET_MS, 3ms) stays the real limit on how much a
// frame can spend regardless of this number, same reasoning as the first
// 10->24 raise's own comment -- this only decides how many of the now-wider
// 128-candidate pool actually get a call before that clock (or the pool)
// runs out, so raising it is safe by the same argument that justified 24.
//
// REVERTED -- see the candidate cap's own comment just above for the real-
// hardware regression this caused (slow-path backlog 30-50% WORSE, not
// better) and why: this count and the candidate cap only decide how many
// sections COMPETE for PLATFORM_CHUNK_BUILD_BUDGET_MS's fixed 3ms, they do
// not add more of that clock. Admitting more competitors just spreads the
// same fixed time thinner across more in-progress sections, so each one
// takes longer to finish. Back to 24.
#undef  PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME
#define PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME    24

// Real-hardware evidence (two debug.log comparisons, one from before a round
// of GUI/render caching work and one from after -- both showing the same
// pattern, so this isn't something that round introduced): memtrend's
// rebuilds= counter climbs continuously through a whole play session (12->1061
// in one log, 11->463 in another) while getLoadedChunkCount() stays flat at
// 9-16 the entire time -- the same handful of already-built sections getting
// fully rebuilt over and over. dsiGetTotalBuildRestarts() (an interrupted,
// discarded-and-restarted build, DSI_GREEDY_BATCHES_PER_CALL's fix above
// already addresses the worst of that class) only accounts for ~13-15% of
// that total in both logs, so most of it is something else: full rebuilds
// that DID complete, immediately followed by another one for the same
// section.
//
// Root cause: World::updatingLighting() (World.cpp) runs once per rendered
// frame and drains only PLATFORM_LIGHTING_UPDATES_PER_FRAME (128, inherited
// from PS2) jobs from lightingToUpdate before returning -- but a chunk newly
// streamed in at this platform's tiny PLATFORM_VISIBLE_CHUNK_RADIUS=1 edge
// schedules thousands of lighting jobs at once (its own comment: "fed
// heavily when chunks arrive... thousands of jobs at a time"), so draining
// one such flood takes dozens of frames. Each frame's LightingDirtyRegions
// batch (World.cpp) flushed at the end of that SAME frame's call -- so every
// one of those dozens of frames re-marked whichever already-built neighbor
// section the flood was currently touching, and since a DSi incremental
// build (with DSI_GREEDY_BATCHES_PER_CALL=6 above) often finishes well
// inside that many frames, the section would complete, get marked dirty
// again by the still-draining flood, and rebuild again -- repeatedly, from
// one streamed-in border chunk.
//
// This does not risk stale/incorrect lighting: World.h's markDirtyFromLighting()
// (vs. markDirty()) already coalesces rather than restarting an in-progress
// build for exactly this kind of mark (RenderGlobal.cpp's
// isMarkingFromLighting() branch), and the final flush once the queue
// actually empties is unconditional regardless of this window -- widening the
// window only delays a mid-flood section's visual light update by up to this
// many extra frames, it never drops one. 4 is a first estimate (unmeasured on
// real hardware, same as this file's other knobs -- see its own banner):
// small enough to keep that extra staleness imperceptible even at this
// platform's low framerate, while still cutting the number of separate
// rebuild cycles during a flood by roughly the same factor. Revisit once a
// real-hardware log with this change confirms rebuilds= climbing much more
// slowly relative to getLoadedChunkCount() staying flat.
//
// That revisit happened: a later real-hardware log (chunks=12 the entire
// session -- player stayed near one streaming edge instead of walking past
// it) showed rebuilds=12->93+ and restarts=0->17 still climbing continuously
// at 4, with frame time dominated by the opaque replay pass growing in step
// (54ms -> 140ms+) as each restart/rebuild re-submits that section's geometry.
// 4 frames was not enough to get ahead of a sustained flood (thousands of
// jobs queued at once, draining PLATFORM_LIGHTING_UPDATES_PER_FRAME=128 at a
// time -- dozens of calls per flood regardless of this window). Doubled to 8:
// still bounded, non-regressive staleness (the final flush once the queue
// actually empties is unconditional, per this function's own comment --
// World::updatingLighting() in World.cpp -- so this only changes how many
// extra frames a mid-flood section's visible light can lag behind, never
// whether it catches up), and at this platform's ~7-14fps, 8 frames is still
// well under a second.
//
// That revisit happened too: a real-hardware log at 8 (chunks=12->15, the
// player walking rather than standing still at one edge -- a lighter flood
// than the stationary case that motivated 4->8, but a sustained one) still
// showed rebuilds=9->53 (restarts stayed flat at 0 throughout, confirming
// the interrupted-build class DSI_GREEDY_BATCHES_PER_CALL's fix already
// handles is fully gone -- what is left is entirely the complete-then-
// immediately-redo class this knob targets) and the opaque replay pass
// growing in step, 11ms -> 72ms worst-case, over a session short enough
// that a user report of "~3 fps worse than before" traced back to this log
// specifically. Same shape as the 4->93+ case that justified 4->8, just
// less extreme because this session's flood was smaller -- not yet "ahead
// of the flood" the way restarts=0 suggests the interrupted-build side now
// is. Doubled again to 16, same reasoning as the first doubling (bounded,
// non-regressive staleness, well under a second even at this platform's
// framerate): if a real-hardware log at 16 still shows rebuilds climbing
// this fast relative to a flat/near-flat chunk count, the bottleneck is the
// flood's drain rate (PLATFORM_LIGHTING_UPDATES_PER_FRAME=128, inherited
// from PS2 and never tuned for DSi -- see this knob's own comment above)
// and not this window, and that is the next knob to revisit instead of
// widening this one further.
#undef  PLATFORM_LIGHTING_DIRTY_FLUSH_INTERVAL_FRAMES
#define PLATFORM_LIGHTING_DIRTY_FLUSH_INTERVAL_FRAMES 16

// The next knob named above: PLATFORM_LIGHTING_UPDATES_PER_FRAME (128) and
// PLATFORM_LIGHTING_BUDGET_US (2500) are both still PS2's own values
// (PlatformGameTuning.h aliases DSi to them), and PS2 has a real FPU --
// neither was ever re-measured for DSi specifically. World::updatingLighting()
// (World.cpp) drains lightingToUpdate until EITHER the job count above or
// this wall-clock budget is hit, whichever comes first, so whichever of the
// two is actually the binding constraint on DSi's slower CPU is unverified:
// if 128 jobs already take longer than 2500us here, the count is irrelevant
// dead weight and only the budget matters; if 128 jobs finish well under
// 2500us, the reverse is true. Doubling both together covers either case
// without needing to profile which one binds first, at a cost
// (PLATFORM_LIGHTING_BUDGET_US's new 4000us ceiling) that is still a small
// fraction of a frame even at this platform's own worst-case flood frame
// times (70-140ms, per the flush-interval comments above) -- PENDING
// real-hardware confirmation via a debug.log showing whether rebuilds= now
// climbs much more slowly relative to getLoadedChunkCount() staying flat,
// same signal the flush-interval tuning above was judged against.
#undef  PLATFORM_LIGHTING_UPDATES_PER_FRAME
#define PLATFORM_LIGHTING_UPDATES_PER_FRAME     256
#undef  PLATFORM_LIGHTING_BUDGET_US
#define PLATFORM_LIGHTING_BUDGET_US             4000

// CORRECTNESS FIX, not a performance tuning value: PLATFORM_SAVE_RUNTIME_
// CHUNK_EDITS_ON_UNLOAD defaults to PLATFORM_PS2 only (PlatformConfig.h), and
// ChunkProviderLoadOrGenerate::unloadChunk()/ChunkProvider::unloadChunk()'s
// alternate save path is gated on `!PLATFORM_CONSOLE_LOW`, which DSi also
// fails (PLATFORM_CONSOLE_LOW is on for DSi too -- see PlatformGameTuning.h's
// own banner). Neither branch compiled for DSi, so unloadChunk() has never
// saved an edited chunk before deleting it: any block break/place, container
// content change, etc. in a chunk that streams out of this platform's tiny
// cache (PLATFORM_CHUNK_CACHE_RADIUS=1, PLATFORM_CHUNK_UNLOAD_RADIUS=2 below
// -- chunks stream in/out constantly just from ordinary walking) was silently
// lost unless an explicit full-world save happened to run first. The
// producer side of this same flag (Chunk::setBlockIDWithMetadata/
// setBlockMetadata's markRuntimeSaveRequired() calls, Chunk.cpp) was already
// present and correctly excludes world-gen population
// (isPopulationFastPathChunk), just never wired up to anything that read it
// on this platform -- turning this on requires no other change; it re-enables
// an already-implemented, already-shipping-on-PS2 code path.
//
// Trade-off: DSi has no background I/O thread (PLATFORM_ASYNC_FILE_IO is off
// for DSi), so this save runs synchronously, inline, at the moment an edited
// chunk unloads -- a real stall on the SD card exactly during ordinary
// exploration, not just during an explicit "Saving..." screen. That is the
// same calling convention every other DSi save already uses (nothing here
// introduces a new threading assumption), and losing player progress
// silently is a worse failure mode than an occasional save-stall, so this is
// the right trade -- but it's a real, user-visible behavior change worth
// watching for in the next real-hardware test (a brief hitch right as you
// walk away from an edited area).
#undef  PLATFORM_SAVE_RUNTIME_CHUNK_EDITS_ON_UNLOAD
#define PLATFORM_SAVE_RUNTIME_CHUNK_EDITS_ON_UNLOAD 1

// Real-hardware evidence (this session's own investigation, see
// PlatformConfig.h's PLATFORM_CAN_SEE_CACHE_TICKS comment for the mechanism):
// an actively-chasing/attacking hostile mob (zombie, skeleton, creeper) pays
// a full World::rayTraceBlocks() block-march plus two heap-allocated Vec3D
// every single tick via EntitySenses::clearSensingCache() wiping its cache
// before PLATFORM_THROTTLE_ENTITY_AI's shouldRunEntityDecisionAI() check ever
// runs -- and that throttle doesn't apply to an already-active task anyway,
// so it fires hardest exactly when several hostile mobs are near the player
// (combat), the worst possible moment on this weak ARM9. 5 ticks (a quarter
// of a second at the intended 20 TPS) is comfortably inside the existing
// tolerance windows this was checked against: EntityAITarget allows up to 60
// ticks of "not seen" before giving up a target, and EntityAIArrowAttack only
// needs its seeTime counter to cross a threshold of 20 -- a few ticks of
// cached sight-check staleness can only delay reacting to a sight change by
// that same handful of ticks, well short of either. Unmeasured against a
// real multi-mob-combat frame-time log, same as this file's other knobs (see
// its own banner); revisit once one exists.
#undef  PLATFORM_CAN_SEE_CACHE_TICKS
#define PLATFORM_CAN_SEE_CACHE_TICKS 5

// Real-hardware evidence, finally captured: the per-generation-step timing
// diagnostic added earlier this session (ChunkProvider::drainPendingGeneration(),
// logs any single generateRange() call -- caves or ravines sweeping
// PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP source columns in one atomic,
// uninterruptible call -- that takes 20ms or more) just reported back from a
// real exploration session: 101 such steps in five minutes, several over
// 200ms (242044us and 229382us the two worst), summing to over 10 SECONDS of
// wall-clock time spent inside atomic generation steps alone -- squarely
// matching the reported "performance drops hard once a lot of terrain is
// loaded" symptom, and confirming the hypothesis that diagnostic was added
// to test: Ps2WorldTuning.h's own comment on PS2_GENERATION_SOURCE_COLUMNS_
// PER_STEP already explains why -- PLATFORM_GENERATION_BUDGET_US can only
// interrupt the generator BETWEEN steps, so a step's own cost sets the floor
// no budget can lower, and "lower [the columns-per-step count] if the frame
// log still shows generation spikes at a small budget" is exactly what this
// does. Columns per step bounds how many carving columns (the source columns
// that pass their rarity roll and carve a whole cave/ravine tunnel in one
// go -- most do not and return almost immediately) can land in a single
// step, not a step's own per-carve cost -- it cannot make one successful
// carve itself cheaper, only limit how many can stack into one atomic unit.
// PS2's EE can apparently absorb several stacked carves inside its 16-column
// slice without the budget check noticing; this hardware's FPU-less, far
// slower ARM9 clearly cannot. A straight 4x cut (matching the kind of ratio
// this session's other DSi-specific halvings already assume between this
// hardware and PS2's) turns the radius-3 sweep's 4 PS2-sized steps into 13
// smaller ones: the same total carving work, but at most a quarter as many
// carves can land in any single atomic step, so the wall-clock-budget check
// between steps gets roughly 4x as many chances to actually interrupt a long
// run, as it already does for every other generation stage. Does not change
// what gets generated -- same columns, same rolls, same seed -- only how
// finely the work is sliced.
//
// FOLLOW-UP: the 4x cut above was not enough. A later real-hardware
// debug.log (the one that confirmed the structure-sweep and spawn-point
// fixes) still showed individual "generation step (Caves)" lines at
// 133311us, 141518us, 158633us and 217440us -- the same 130-220ms range
// the 4x cut was meant to shrink, meaning several of the 4 columns in one
// slice are still passing their rarity roll and stacking their carves
// together often enough to matter. generateRangeShared() (MapGenBase.cpp)
// makes the mechanism explicit: this budget is exactly "how many source
// columns get checked, and carved if they hit, before the step returns" --
// at 4, up to 4 hits can land in one atomic call. Cutting to 1 means at
// most a single successful carve can ever land in one step; the wall-
// clock budget between steps can then interrupt after every individual
// carve instead of after a run of up to 4, which is the only remaining
// lever here short of giving MapGenCaves/MapGenRavine their own internal
// cursor (a much larger change). Still does not change what gets
// generated -- same columns, same rolls, same seed, just one at a time.
//
// REVERTED: the next real-hardware debug.log, taken specifically to check
// whether this cut to 1 actually lowered the worst case, showed individual
// "generation step (Caves)" lines STILL reaching 180584us and 163438us --
// essentially the same 130-220ms ceiling as the 4x cut above, not the
// roughly-4x-lower number this change was supposed to produce. That rules
// out "several columns stacking together" as the dominant cost (cutting to
// 1 would have fixed exactly that) and confirms the alternative this
// comment already named: a SINGLE successful carve can itself cost up to
// ~180ms, so no columns-per-step number can bound the worst case -- only
// giving MapGenCaves/MapGenRavine their own internal cursor would. Meanwhile
// cutting to 1 still quadrupled the number of separate atomic calls needed
// to sweep the same radius-3 area (49 one-column steps instead of 13
// four-column ones), each paying its own call/reseed/logging overhead for
// no measured benefit. Reverted to 4.
#undef  PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP
#define PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP 4

// The structure-placement sweep's own separate per-step column count --
// same "atomic step sets the floor, budget only interrupts between steps"
// mechanism as PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP just above, but
// a DIFFERENT macro (ChunkProviderGenerate::generateStructuresStep() ->
// MapGenBase::generateRangeShared(), not the cave/ravine sweep), and never
// looked at even after the cave/ravine one was: still PS2's unmodified 289
// (Ps2WorldTuning.h), the full radius this engine's mineshaft/village/
// stronghold sweep covers in one shot. Real debug.log evidence from this
// same session: "generation step (Structures) at X,Y took 96617us" --
// a single, un-sliced ~97ms stall per chunk, the same shape the cave fix
// above already fixed for Caves/Ravines specifically, just for a sweep
// that comment never mentioned.
//
// Most of the 289 columns reject immediately on biome/spacing checks the
// same way most cave source columns fail their rarity roll -- this bounds
// how many can land in one atomic step, not any single placement's own
// cost (a village or stronghold actually placed is still exactly as
// expensive once it happens; this only limits how many such placements,
// or failed-but-checked candidates, can stack into one call before the
// budget between steps gets a chance to interrupt). 16 borrows PS2's own
// already-chosen cave/ravine granularity as the first estimate here too,
// rather than inventing a new number from nothing -- a known-reasonable
// per-step size in this codebase's own history, not a guess pulled from
// thin air, pending the same kind of real-hardware re-measurement that
// number itself got above.
#undef  PLATFORM_STRUCTURE_SOURCE_COLUMNS_PER_STEP
#define PLATFORM_STRUCTURE_SOURCE_COLUMNS_PER_STEP 16

// Per-call budget for the newly-sliced Decorate stage
// (ChunkProviderGenerate::decorateChunkLocalStep(), called from
// advanceGenerationTask()'s GenerationStage::Decorate case). Vegetation
// decoration (trees, grass, flowers, ores, ...) used to run as one
// unsliced while(!advanceDecoration()){} loop for the whole chunk --
// exactly the same "one atomic call can eat the whole frame budget" shape
// the cave/ravine/structure sweeps above were already cut down for, just
// never addressed for Decorate because BiomeDecorator is shared per-biome
// state that throws if beginDecoration() is called while already active
// (see BiomeDecorator::isDecorating()) -- slicing it needed that hazard
// closed off first (the populate-side springs pass now defers instead of
// colliding; see ChunkProviderGeneratePopulateIncremental.cpp's
// PopulateStage::BiomeDecoration case).
//
// advanceDecoration() steps through BiomeDecorator::DecorationStage one
// enum value at a time (Dirt, Gravel, Coal, ..., TreeSetup, Trees, ...,
// Cacti) and each individual stage call's own cost varies hugely -- a
// single Trees stage call can place a whole tree's blocks, the ore/flower/
// grass stages each place a handful of count-per-chunk features. 16
// borrows the same first-estimate convention as
// PLATFORM_STRUCTURE_SOURCE_COLUMNS_PER_STEP just above: a known-reasonable
// per-step granularity already used elsewhere in this file, not a guess
// pulled from nothing, pending real-hardware re-measurement like every
// other knob here.
//
// That re-measurement happened: a real-hardware debug.log (active
// exploration, not just world load) logged 95 separate "generation step
// (Decorate)" calls averaging 41,340us, ranging 27,080-46,344us -- every
// single one, including chunks whose vegetation finished in fewer than 16
// iterations (no second call needed), not just the ones that hit the cap.
// Comparing the two-call chunks (this budget's slicing actually resuming
// mid-vegetation) is what pins down the shape: a resumed call that still
// needed close to a full second 16-iteration batch cost about the same
// ~40-44us as the first; a resumed call whose REMAINING work was smaller
// cost proportionally less (~27,000-29,000us) -- cost tracks iterations
// actually executed, not a fixed per-call floor (setup -- memset,
// seedChunkDecoration, the structure-bounds scan -- only runs on a chunk's
// first call, confirmed cheap by those shorter second calls). At roughly
// 2.5-2.75us per iteration, 16 of them is a ~40ms stall landing on
// whichever single frame that scheduler call falls in -- squarely in
// "visible stutter" territory, and it happens on ~every newly-explored
// chunk's first Decorate call, not just occasionally. Halved to 8: same
// per-iteration cost, half the worst-case single-call stall (~20-22ms
// estimated), roughly double the calls needed per chunk to finish --
// exactly the trade slicing exists for, pending a real-hardware log with
// THIS change to confirm the estimate.
//
// Confirmed it, and the estimate was low: debug.log b0fe6c9d logged 75
// "generation step (Decorate)" calls at 8, averaging 33 ms (max 35 ms) --
// about 4 ms per iteration, not 2.5-2.75, and still a whole 30 fps frame
// (33 ms) stacked on top of the frame it lands in, on every newly explored
// chunk. Halved again to 4: ~17 ms per call by that same measured rate,
// about twice the calls to finish a chunk. Per-iteration cost is unchanged,
// so the total decoration time is the same; only the worst single frame
// shrinks.
//
// And again at 4: debug.logs 511a7be5/49e943e9 logged 121 Decorate calls
// averaging 20-21 ms (max 24) -- ~5 ms per iteration, still most of a 33 ms
// frame on every newly explored chunk, on top of the frame it lands in. 2:
// ~10-11 ms per call at that rate, small enough to sit inside a frame's
// slack instead of doubling it. Same total work, twice the calls again.
#undef  PLATFORM_DECORATE_VEGETATION_STEPS_PER_CALL
#define PLATFORM_DECORATE_VEGETATION_STEPS_PER_CALL 2

// Real-hardware report, still open at the time of writing: the screen
// flashes white, most often while turning the camera or moving but also
// (less often) while standing still. RenderGlobal.cpp's own
// clipRenderersByFrustrum() already carries a diagnostic (added earlier
// this session, not yet acted on) counting how many of this platform's up
// to 18 sections flip from rejected to accepted IN THE SAME FRAME --
// hypothesis being that a burst of newly-visible sections means a burst of
// drawCapturedTerrain() draw calls in that one frame, widening the window
// for a CPU/GPU race against Display_dsi.cpp's single swiWaitForVBlank per
// frame. A real-hardware log (this session's own) confirms the diagnostic
// fires constantly through ordinary play -- 23 times over one ~340-second
// session, spaced roughly every 10-20 seconds, with 3-10 sections revealing
// at once -- not just at world load, so this is a real, continuous
// condition during normal play, not a rare edge case. It also explains the
// "still happens standing still, just less often" half of the report: a
// section can newly enter frustum either because the camera turned INTO
// it, or because it only just finished its first mesh build and already
// sat inside a frustum that did not move -- streaming/world-gen keeps
// completing builds in the background regardless of camera movement, just
// at a lower rate than a camera turn can reveal sections.
//
// DSI_MAX_FRUSTUM_REVEALS_PER_FRAME bounds how many NEW reveals (false->true
// transitions) RenderGlobal::clipRenderersByFrustrum() commits to in one
// frame; the rest simply keep their current (false) isInFrustum for this
// frame and get retried next frame, same as any other rejected section
// already is every frame regardless (see that function's own WII/DSI
// comment). This is deliberately NOT a cap on how many sections render
// total, and never touches a section that is ALREADY isInFrustum==true:
// an already-visible section is still retested every frame so it can be
// correctly hidden the moment it turns out of view -- skipping that would
// leave stale terrain rendered forever, the opposite of what this is for.
// The only user-visible cost is a newly-visible section taking up to a few
// extra frames (a few tens of ms at this platform's frame times) to start
// drawing after crossing into view, never missing/stale terrain.
//
// 2 is a first, deliberately conservative guess -- most ordinary frames in
// the real log above reveal 0-2 sections already (the diagnostic only logs
// at 3+, "notable"), so this cap should not touch steady-state viewing at
// all and only smooths the rarer bursts the diagnostic actually caught.
// Unmeasured whether this is enough to close the real-hardware race (that
// needs a new log with this change to confirm the flash correlates with --
// and hopefully stops correlating with -- the reveals>=3 log line), so
// treat this as the experiment the diagnostic comment called for, not a
// confirmed fix yet.
#define DSI_MAX_FRUSTUM_REVEALS_PER_FRAME 2

// DSI_MAX_COLD_TEXTURE_LOADS_PER_FRAME (a per-frame cap on how many brand-
// new texture names getTexture() pays the full decode+upload cost for, same
// shape as DSI_MAX_FRUSTUM_REVEALS_PER_FRAME above) was tried and reverted.
// It was meant to close a real-hardware white-flash report loosely
// associated with mob spawns, but never got to confirm that fix: three
// consecutive real-hardware builds each surfaced the same underlying flaw
// in a different place first -- deferring a cold load to "next frame" only
// recovers once something else happens to call getTexture() for that exact
// name again, which is not guaranteed soon for every texture, and several
// legitimate bursts (the startup asset preload, and entering a world, each
// measured loading 5-10 textures within what the hardware treats as one or
// two real frames) blew straight through the cap regardless of which
// function reset its counter. Each fix attempt (resetting from
// clipRenderersByFrustrum(), then updateCameraAndRender(), then
// lwjgl::Display::swapBuffers()) turned a stuck counter into checkerboard
// placeholders stuck on-screen for an unbounded time -- the title screen
// first, then the HUD/hotbar/hearts/XP-bar/player-skin textures -- never
// confirmed to actually stop the original white flash in exchange. Reverted
// rather than risk a fourth regression chasing an unconfirmed fix; revisit
// with a real retry queue (actively drained every frame, not dependent on
// an incidental re-request) if the white-flash report needs another pass.
// See RenderEngine.cpp's g_dsiLastColdTextureLoadUs/g_dsiColdTextureLoadBurst
// comment for that original report and its own diagnostic, left in place.

// World-generation stall budgets: still PS2's unmodified defaults
// (PS2_GENERATION_*, Ps2WorldTuning.h). ChunkProvider::drainPendingGeneration()
// checks its wall-clock budget (the second argument below, this macro's own
// value in ns) only BETWEEN calls to advanceGenerationTask() -- Ps2WorldTuning.h's
// own PS2_GENERATION_SOURCE_COLUMNS_PER_STEP comment names this exactly:
// "a step that is internally atomic sets the floor [on stall length]... no
// budget can bring it below that." This file's own ChunkProvider.cpp
// diagnostic (the "generation step (%s) at %d,%d took %lldus" line real
// logs show, MC_LOG_INFO at >=20000us) already confirms Decorate/Structures
// are exactly that: single atomic advanceGenerationTask() calls running
// 70-100ms+ each on real DSi hardware, not sliced the way Caves/Ravines are
// by source column.
//
// Tightening the budgets below does NOT shrink any individual atomic step --
// an un-sliceable 90ms Decorate call still costs 90ms, floor unchanged. What
// it DOES bound is how many such atomic steps can chain back-to-back inside
// ONE drainPendingGeneration() call before the step-count ceiling
// (PLATFORM_GENERATION_STEPS_PER_TICK/_PER_FRAME) cuts the loop off, same as
// the wall-clock ceiling already does between steps for the stages that ARE
// sliceable. PS2's own 16 steps/tick, 8 steps/frame assumed its EE could
// absorb several atomic worst cases back-to-back in one call; this ARM9 has
// no FPU and already needed tighter per-call ceilings than PS2 everywhere
// else in this file for the identical reason. Halved across all four
// (matching PLATFORM_CHUNK_BUILD_BUDGET_MS's own PS2-6ms-to-DSi-3ms ratio,
// the most directly analogous existing knob: also a wall-clock ceiling on a
// world-streaming drain's worst-case per-call cost) -- reduces how many
// atomic stalls can stack in one tick/frame slice without claiming to fix
// the per-step floor itself. Actually shrinking that floor needs
// Decorate/Structures sliced into resumable sub-steps the way Caves/Ravines
// already are, a larger, separate change not attempted here.
//
// Untested on real hardware -- flagged for the same debug.log
// re-confirmation as every other knob in this file; the generation-step
// log line above already gives exactly the signal to check (do the longest
// single-step stalls get less frequent back-to-back, even though their own
// individual duration cannot change).
// Java worlds (always 30 FPS): between the old 2000/1500 us and the 3500/2500 trial, plus
// half a millisecond for decoration (it shares this queue), since a tree step alone is
// 10-30 ms and a Java chunk stood bare for seconds before filling in. Simplified worlds:
// the original values at 60 FPS; at 30 FPS more time for terrain generation. The plain DS
// (NTR) keeps the original generation time -- it already fills in fast enough there --
// and gets its extra time in the mesh budget instead.
#undef  PLATFORM_GENERATION_STEPS_PER_TICK
#undef  PLATFORM_GENERATION_BUDGET_US
#undef  PLATFORM_GENERATION_STEPS_PER_FRAME
#undef  PLATFORM_GENERATION_FRAME_BUDGET_US
#if defined(DSI_NTR_BUILD)
#define PLATFORM_GENERATION_STEPS_PER_TICK       8
#define PLATFORM_GENERATION_BUDGET_US            2000
#define PLATFORM_GENERATION_STEPS_PER_FRAME      4
#define PLATFORM_GENERATION_FRAME_BUDGET_US      1500
#else
#define PLATFORM_GENERATION_STEPS_PER_TICK       DSI_BUDGET(10, 10, 8)
#define PLATFORM_GENERATION_BUDGET_US            DSI_BUDGET(3250, 2750, 2000)
#define PLATFORM_GENERATION_STEPS_PER_FRAME      DSI_BUDGET(5, 5, 4)
#define PLATFORM_GENERATION_FRAME_BUDGET_US      DSI_BUDGET(2250, 2000, 1500)
#endif

// PLATFORM_LOAD_TERRAIN_WARMUP_MS: still PS2's unmodified 2500 (Ps2MeshTuning.h).
// Minecraft.cpp's changeWorld() warmup loop spins on this deadline trying to
// generate+mesh the spawn area's pendingRendererUpdateCount() sections BEFORE
// the loading screen goes away -- and its own inline comment already
// predicted exactly this platform's failure mode in detail (a section cannot
// mesh before its chunk generates, nothing drove the incremental generator
// during the loading screen before an earlier fix in this same loop, "not
// yet confirmed on real hardware"). This debug.log is that confirmation,
// and it is still failing even with that earlier fix applied: "warmup
// capped: built 0/18 sections in 2500ms", immediately followed by a single
// 6968894us (6.97 SECOND) runTick as the very next line -- every section
// generate()+mesh() call the warmup loop was supposed to absorb landing on
// the first real gameplay tick instead, uncapped, because by that point
// "warmup capped" has already ended and nothing continues drip-feeding it a
// budget the way an ordinary frame does going forward.
//
// 2500ms was never enough for DSi to begin with: BaseTerrain (~27ms) +
// Decorate (~75ms) alone is already ~100ms per chunk before Caves/Structures/
// BuildChunk/Skylight even run, for every one of the pendingRendererUpdateCount()
// sections PLATFORM_VISIBLE_CHUNK_RADIUS=1 queues at world entry (9-18 in
// these logs) -- and that is on top of the SAME per-frame generation/build
// budgets this file already tightened for steady gameplay (deliberately
// small so an ordinary frame never stalls), which this loop reuses one
// iteration at a time instead of getting a bigger one-shot allowance of its
// own. Raising the deadline does not make any single chunk cheaper -- it
// gives the existing, unchanged per-iteration budgets roughly 3x more
// iterations to actually finish the spawn area before falling through,
// trading a longer (but already progress-bar-labelled "loading...") wait
// for the alternative this log shows: the exact same total work, unlabelled,
// dumped onto the first frame of actual gameplay as what looks like the game
// hanging. PLATFORM_LOAD_TERRAIN_MIN_MS (the floor, 1200ms) is untouched --
// only the ceiling moves.
//
// CORRECTION, PART 1 (mechanism): this #undef/#define here never actually
// took effect. This file (via PlatformDsiTuning.h) is included BEFORE
// platform/tuning/PlatformClientTuning.h in PlatformTuning.h's include
// order, and that file's own later, unconditional
// "#define PLATFORM_LOAD_TERRAIN_WARMUP_MS PS2_LOAD_TERRAIN_WARMUP_MS"
// (reached for PLATFORM_PS2 || PLATFORM_DSI) silently overwrote whatever
// was set here, with no compiler warning. Confirmed on real hardware: the
// next debug.log after shipping this override still read "warmup capped:
// built 0/18 sections in 2500ms" verbatim -- the value never moved off
// PS2's default.
//
// CORRECTION, PART 2 (the number itself): once the mechanism was fixed (the
// value briefly lived in PlatformClientTuning.h as a PLATFORM_DSI ternary,
// 8000 for DSi), real hardware proved the premise below wrong too. Three
// debug.log comparisons all showed the catch-up runTick right after "warmup
// capped" NOT shrinking to match a more productive warmup -- 6.97s (2500ms,
// 0/18 built) -> 14.47s (8000ms, 3/18) -> 12.97s (8000ms, 11/18) -- so total
// time-to-playable roughly DOUBLED instead of improving. See
// PlatformClientTuning.h's own comment on this macro (the actual definition
// site now) for the full writeup; it has been reverted back to PS2's plain
// 2500 for both platforms. Left this whole paragraph and the one above it
// here rather than deleting them: the diagnosis of WHY 2500ms alone stalls
// gameplay is still correct, it is "raise the deadline" specifically that
// turned out not to be the fix.

// DSI_CPU_SECTION_OCCLUSION gates PS2's section-to-section visibility graph
// culling (Ps2SectionVisibility.cpp/Ps2SectionOcclusion.cpp), ported to
// DSi's own build pipeline and renderer grid -- see RenderGlobalDsi.cpp's
// own banner comment and WorldRenderer.h's dsiBuildOpaqueBits/
// dsiVisibleFacesFrom comments for the full mechanism. Skips drawing (not
// building: RenderGlobal.cpp's cpuOccluded check is draw-list only) a
// section the camera cannot actually reach through open air this frame
// (sealed-off caves, the far side of a hill), on top of whatever frustum
// culling already lets through.
//
// This is a DEDICATED macro, not a reuse of PS2's own shared
// PLATFORM_CPU_SECTION_OCCLUSION: that one defaults to 0 everywhere except
// PS2 (PlatformGameTuning.h), and giving DSi its own name means this can be
// flipped off independently -- same "emergency kill switch" precedent
// DSI_GREEDY_MESH_RUNTIME_ENABLED already set above -- without touching
// PS2's own setting or PLATFORM_CPU_SECTION_OCCLUSION's shared default.
//
// Unmeasured whether this nets positive on real hardware: the flood-fill
// (DsiSectionVisibility::build(), one unbudgeted call at publish time) is
// new CPU work added to every qualifying section's build -- now a row-wise
// fill, 16 cells per step, since PS2's per-cell BFS works out (from its
// ARM9 code) to several ms per surface section -- on top of an already-tight
// ~3ms/frame build budget on an FPU-less ARM9 -- PS2's own version runs on
// a CPU clocked over 2x higher with none of this fork's FPU gap, so "cheap
// there" does not by itself mean "cheap here" (the same lesson
// PLATFORM_GENERATION_SOURCE_COLUMNS_PER_STEP's own history, just above in
// this file, already learned the hard way for a different atomic-step
// cost). Enabled (1) to actually gather that real-hardware evidence --
// the next debug.log's renderphase build=/opaque= numbers, and whether
// rebuilds=/chunksUpdated stay sane, say whether the saved draw calls are
// worth the added build cost. Flip to 0 and nothing else changes if that
// evidence says no.
// DSI_NO_EXTRA_CULLING=1 (the "NoCull" comparison build): every culling the
// port adds on top of the game's own section frustum test is off -- this
// occlusion graph, the depth occlusion below, the per-face and per-cluster
// group culling. Same picture, only the cost differs.
#ifndef DSI_NO_EXTRA_CULLING
#define DSI_NO_EXTRA_CULLING 0
#endif
#undef  DSI_CPU_SECTION_OCCLUSION
#if DSI_NO_EXTRA_CULLING
#define DSI_CPU_SECTION_OCCLUSION 0
#else
#define DSI_CPU_SECTION_OCCLUSION 1
#endif

// A section whose only marks since its last build are air/water changes
// (World::dsiMarkFluidOnly) rebuilds its translucent pass alone and keeps the
// published opaque one: water is air to every opaque-pass block. Rebuilds
// marked by world ticks were about half of all rebuilds, mostly flowing
// water, and the opaque pass is ~90% of a build. 0 = always both passes.
#define DSI_FLUID_ONLY_REBUILD 1
// A build whose opacity map is the one already published (by a 64-bit digest)
// keeps its visibility graph and occluders (WorldRendererDsi.cpp, publish).
// A rebuild whose inputs (the 27 sections' ids, metadata and light, the
// viewer's distance class) are the published mesh's is skipped.
#ifndef DSI_SKIP_UNCHANGED_REBUILDS
#define DSI_SKIP_UNCHANGED_REBUILDS 1
#endif
#ifndef DSI_KEEP_SAME_OPACITY
#define DSI_KEEP_SAME_OPACITY 1
#endif

// The per-block pass reads the clock every this many cells (settled rows
// count one): a cell can cost up to a few hundred microseconds.
#define DSI_BLOCK_CELLS_PER_CLOCK 4

// Software depth-based occlusion culling of terrain sections
// (DsiDepthOcclusion.h): a 128x96 8-bit CPU depth buffer filled, nearest
// section first, with boxes of solid opaque cubes; a section whose whole
// screen rectangle lies behind them is not drawn this frame. Conservative
// both ways (never hides anything visible). Needs the opacity map above.
#define DSI_DEPTH_OCCLUSION (DSI_CPU_SECTION_OCCLUSION)
// Occluder boxes drawn per frame at most (nearest sections first).
#if defined(DSI_NTR_BUILD)
#define DSI_DEPTH_OCCLUDERS_PER_FRAME 160
#else
#define DSI_DEPTH_OCCLUDERS_PER_FRAME 320
#endif
// Runs only while the terrain in view asks for this many quads or more (the
// last frame's, plus what the test itself kept back), then for 60 more
// frames: open surface terrain stays well under it and pays nothing.
#define DSI_DEPTH_OCCLUSION_MIN_QUADS 700

// Per-section culling for compiled terrain display lists (pass 0 only).
// dsiRepackCapturedMeshStep() lays each opaque section's GX command stream
// out as runs per outward face direction (+X,-X,+Y,-Y,+Z,-Z, other) and
// 2x2x2 cluster of the section (DsiCompiledGroups, platform/RenderAPI.h);
// drawCapturedMeshFast() skips every run whose faces all point away from the
// camera -- the same faces the GPU's own POLY_CULL_BACK would discard -- and,
// with DSI_CLUSTER_FRUSTUM_CULL, every run whose cluster lies outside the
// view frustum, both rejected BEFORE they are DMA'd into the GX FIFO and
// transformed by the geometry engine, which is where their cost actually
// lands (the CPU busy-waits on that DMA). The face test is the scheme PS2
// ships (PLATFORM_FACE_BUCKET_CULL, Ps2MeshSort.cpp), classified from the
// already-v16 positions here. 0 turns all per-section culling off.
#define DSI_TERRAIN_FACE_CULL                     1 // its draw-time test obeys DSI_NO_EXTRA_CULLING

// The cluster frustum half of the above: the section-level test only ever
// keeps or drops a whole 16x16x16 section, so the column the player stands
// in is always replayed whole, half of it behind the camera. The planes are
// the frame's own ClippingHelper ones, converted to fixed point once per pass
// and offset per section in integers (no soft-float per cluster). The margin
// absorbs that conversion's rounding many times over.
#define DSI_CLUSTER_FRUSTUM_CULL                  (!DSI_NO_EXTRA_CULLING)
#define DSI_CLUSTER_FRUSTUM_MARGIN_BLOCKS         1.0f

// Tiled greedy meshing. DSI_GREEDY_MAX_MERGE stays at 2 because a merged quad
// textured from the atlas can only stretch one tile (the DS cannot repeat a
// sub-region of a texture). With this on, each atlas tile a merged face needs
// gets its own small GL_TEXTURE_WRAP texture (RenderAPI_DSI.cpp's
// DsiTerrainTileCache, a few hundred bytes of texture VRAM each), the merged
// quad switches to it inside its compiled record, and the greedy pass merges
// up to DSI_GREEDY_MAX_MERGE_TILED blocks per axis with the tile repeated once
// per block -- what the per-block path draws, at a fraction of the quads on
// flat ground, walls and cave surfaces. Unlike PS2 (whose software clipper
// is why PS2_GREEDY_MAX_MERGE stays 2), the DS geometry engine clips in
// hardware, so large quads near the camera are fine. A tile whose texture
// cannot be created (VRAM full) silently keeps the old 2x2 behaviour.
//
// 1: with the terrain atlas now at its real 16x16 tiles a merged quad that
// stretches one tile over 2 blocks is an 8x8-texel texture again, so the 16x16
// detail would be lost on every merged face; the repeating tile textures keep it.
// Turned on once compiled terrain ran on hardware on its own ("meshreplay
// fast=" in the thousands of vertices, log 675115d2) -- the condition this was
// held back for. The tile textures are cut in a loading step
// (dsiPrewarmTerrainTiles()) rather than inside the chunk builder; any tile not
// cut then (wool colours, ...) is still created on demand, at most
// DSI_TERRAIN_TILE_CREATES_PER_FRAME a frame. 0 goes back to 2x2 merges.
#define DSI_GREEDY_TILED_TEXTURES                 1
#define DSI_GREEDY_MAX_MERGE_TILED                16
#define DSI_TERRAIN_TILE_CREATES_PER_FRAME        8

// How far (blocks) the real camera may sit from the interpolated
// renderViewEntity position the cull test uses. First person: view bobbing
// (<0.1), orientCamera()'s 0.1 pull-back and the sleeping offset (0.3) all fit
// in 1.0. Third person: orientCamera() pulls the camera up to 4 blocks back
// along the view vector, so this has to cover that whole arc -- same
// reasoning as PS2_FACE_CULL_EYE_MARGIN (4.0), plus the first-person slack.
#define DSI_FACE_CULL_EYE_MARGIN_FIRST_PERSON     1.0f
#define DSI_FACE_CULL_EYE_MARGIN_THIRD_PERSON     4.5f

// Vblank-slack mesh building (dsi/minecraft/DsiVBlankSlack.cpp): the time
// between glFlush() and the vblank the swap waits on -- on average half a
// display period, ~8ms, at this port's frame times -- goes to the chunk-mesh
// scheduler instead of idling in swiWaitForVBlank(). Adds build throughput
// (fewer frames of pop-in after streaming, faster block-edit rebuilds through
// the urgent lane) without lengthening the frame, as long as it stops before
// the vblank: only starts when at least MIN_US remain, caps each scheduler
// call at (remaining - GUARD_US), and GUARD_US covers one more
// PLATFORM_CHUNK_BUILD_STEP_US (3ms) step overrunning the cap plus margin.
// The 60-frame "vblankslack" dsi.perf line reports overruns; if they show up,
// widen GUARD_US before anything else. 0 disables it entirely.
#define DSI_VBLANK_SLACK_MESH_BUILD               1
// 8000 -> 1000 and the guard below 7000 -> 2000 (log 3953964e): with the
// guard at 7 ms a frame that left 9 ms before the vblank used 2 of them and
// idled through the rest, and the in-frame budgets (3 ms of meshing, 1.5-2 ms
// of generation in the frame and in the tick) made up for it by lengthening
// the frame -- every frame with a tick in it went past one display period
// (7.4 ms of render + 8.6 ms of tick + 3.9 ms of meshing). The scheduler now
// owns both jobs (dsiRunVBlankSlackWork()), a mesh step stops at the deadline
// it is given and a generation step only starts when its stage's recent cost
// fits, so the guard only has to cover the gap between two time checks.
#define DSI_VBLANK_SLACK_MIN_US                   1000
// Generation's share of one slack pass while mesh builds are waiting too.
#define DSI_SLACK_GENERATION_SHARE_PCT            40
// Nether/End density noise (dsi/world/DsiDensityField.h): the finest octaves of
// the two 16-octave fields that are left out. Octave i weighs 2^i / 512 of a
// density unit, so seven of them are at most 127/512 = 0.25 (the Wii build drops
// four from the overworld's fields).
#ifndef DSI_DENSITY_SKIP_FINE_OCTAVES
#define DSI_DENSITY_SKIP_FINE_OCTAVES             7
#endif
// The same for the 8-octave selector that blends the two fields: the Wii
// build's value for the overworld (WII_TERRAIN_SELECT_SKIP_FINE_OCTAVES).
#ifndef DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES
#define DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES    2
#endif
// How long generation or meshing may be left waiting by the scheduler (no
// slack at all, or a step that never fits it) before the frame's and the
// tick's own budgets run it the old way.
#define DSI_SLACK_STARVE_US                       120000
// 5000 -> 7000: real-hardware log ab9a0d9c averaged 3.1 overruns per 60
// frames (each one a frame shown for an extra display period, i.e. a visible
// stutter) against 5.1ms of slack used per frame; 2ms more margin per call
// costs a little build throughput and buys back those missed vblanks.
// Tried 5000 (log 9e2e9c26): overruns went from ~8.5 to 29 per 300 frames and
// the median frame from 35.1 to 37.3 ms -- more slack building costs frames.
// A step deadline that cut build steps at the slack's end was tried with it
// and removed too: shorter steps pay the ~130 us per-step setup more often,
// and chunks loaded visibly slower (build ae03d1f).
#define DSI_VBLANK_SLACK_GUARD_US                 2000

// Soft-dirty settling for sections that already show a mesh (RenderGlobal::
// updateRenderers(), DSi branch). A non-player change -- light spreading out
// of a freshly generated chunk, flowing water, a neighbour's decoration --
// keeps re-dirtying the same sections for a while; each mark used to cost a
// full rebuild (~37 ms of CPU, log e1b3a3fe: 3904 section builds in 8 minutes
// for an 18-section grid, ~30% of the session). Such a section now waits
// until no new soft mark has arrived for SETTLE_US, but never longer than
// MAX_WAIT_US after the first, so one rebuild takes in the whole cascade.
// This is less work, not a bigger budget: nothing gets more time. Player
// edits are urgent and never wait; sections with no mesh yet never wait.
// 0 turns the settling off.
// Plain DS (log fe3857c5, 3x3): 78% of all mesh time went to re-meshing sections that were
// already drawn, 58-84 of ~106 of them because of light. They wait longer there (the player's
// own section 0.6 s up to 3 s, the ring around it three times that), so the budget goes to
// sections the player cannot see yet. A neighbour's light catches up a little later.
#if defined(DSI_NTR_BUILD)
#define DSI_SOFT_REBUILD_SETTLE_US                600000
#define DSI_SOFT_REBUILD_MAX_WAIT_US              3000000
#else
#define DSI_SOFT_REBUILD_SETTLE_US                250000
#define DSI_SOFT_REBUILD_MAX_WAIT_US              1000000
#endif

// Mob spawning (SpawnerAnimals.cpp). DSi inherited PS2's cap of 4 live mobs,
// and vanilla's per-type caps (scaled by the 17x17 chunks it spawns in) round
// down to 0 animals and 2 monsters over DSi's 3x3, while the 24-block minimum
// distance left almost nowhere to spawn: exploring found few animals, nearly
// all of them from chunk generation. Each type gets its own cap here, every
// chunk of the 3x3 can spawn, at least DSI_MOB_SPAWN_MIN_PLAYER_DISTANCE
// blocks from the player (the fog distance, so mobs do not appear in plain
// view), and a generated chunk gets an animal group with
// DSI_WORLDGEN_ANIMAL_CHANCE instead of vanilla's 10%.
#undef  PLATFORM_MAX_LIVE_MOBS
#define PLATFORM_MAX_LIVE_MOBS                    21 // was 20: a little more life (user request, +5%)
// A* path searches were unbounded on the DSi (the generic defaults are
// 0x7fffffff): in an ARM-emulated run, six wander searches were 9.6% of all
// mob tick instructions -- about 520k instructions (several ms) each, ~5.6k per
// expanded node. One search a tick, at most DSI_PATHFIND_MAX_NODES nodes; a
// search that hits the cap returns its best partial path and the mob retries.
#undef  PLATFORM_PATHFIND_BUDGET_PER_TICK
#define PLATFORM_PATHFIND_BUDGET_PER_TICK         1
#undef  PLATFORM_PATHFIND_MAX_NODES
#define PLATFORM_PATHFIND_MAX_NODES               48
#undef  PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX
#define PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX         10
#define DSI_SPAWN_CAP_CREATURE                    14 // was 12 (user request: mobs more common)
#define DSI_SPAWN_CAP_MONSTER                     10 // was 8
#define DSI_SPAWN_CAP_WATER                       2
#define DSI_MOB_SPAWN_MIN_PLAYER_DISTANCE         10.0 // was 16: past the 16-block draw radius, mobs were spawned unseen
// Closer than this a mob only spawns out of the player's view (SpawnerAnimals.cpp).
#define DSI_MOB_SPAWN_UNSEEN_DISTANCE             24.0
#define DSI_WORLDGEN_ANIMAL_CHANCE                0.3f

// A living mob standing still on the ground runs its full physics (collision
// sweep, lava/ladder probes, entity pushes) only once every this many ticks;
// see EntityLiving::onLivingUpdate(). 1 turns it off.
#define DSI_IDLE_MOB_PHYSICS_INTERVAL             4

// A mob asleep (see DSI_IDLE_MOB_PHYSICS_INTERVAL) farther than this from the
// player also skips its AI task lists on the sleeping ticks. Nearer ones keep
// them every tick: they are the ones in view, looking at the player.
#define DSI_IDLE_AI_NEAR_BLOCKS                   10.0f

// Animals and monsters farther than DSI_MOB_FAR_BLOCKS from the player are
// updated only one tick in DSI_MOB_FAR_TICK_DIVISOR (staggered by entity id):
// they are past the 16-block render radius and the fog, nobody sees them, and
// a mob in log 76b9c023 costs ~850 us a tick. They walk at that fraction of
// their speed until the player comes within range, then at full speed.
#define DSI_MOB_FAR_BLOCKS                        20.0f // = the draw radius: what is drawn moves at full rate
// Beyond this they are not updated at all (between FAR and FREEZE: one tick in
// DSI_MOB_FAR_TICK_DIVISOR).
#define DSI_MOB_FREEZE_BLOCKS                     28.0f
// Near mobs updated per tick, at most. More than this near the player and they
// take turns (each one tick in ceil(count / this)); fewer, and nothing changes.
// A mob taking turns now walks its whole turn's distance and is drawn moving
// over it (World.cpp dsiSpan), and a mob's tick and draw got cheaper (model
// vertex cache, box material scan): 10 a tick, was 6 (mobs looked slow in
// crowds -- user report).
#define DSI_MOB_NEAR_UPDATES_PER_TICK             10
// Living entities are drawn out to this radius when few are in view; the
// radius shrinks (to DSI_ENTITY_RENDER_RADIUS_MIN) while more than
// DSI_MOB_DRAWN_MAX are being drawn, and grows back when fewer are.
#define DSI_MOB_DRAWN_MAX                         10
// Hard limit on living mobs drawn in one frame, whatever the radius: a crowd
// of 100+ around the player (log 649d7539, up to 148 entities) still drew ~17
// mobs at ~0.83 ms each, 15 ms of the frame.
#define DSI_MOB_DRAW_HARD_MAX                     12
#define DSI_ENTITY_RENDER_RADIUS_MIN              7.0f
// Chests, signs and other tile entities are drawn out to this many blocks, and
// only in front of the camera (they were drawn to 64 blocks, all around).
#define DSI_TILE_ENTITY_RANGE_BLOCKS              30.0f
#define DSI_MOB_FAR_TICK_DIVISOR                  4

// Entity brightness for rendering is reused for this many ticks per entity
// (RenderManager::renderEntity()): ~60 us a mob a frame went to looking it up.
#define DSI_ENTITY_BRIGHTNESS_REUSE_TICKS         4

// Peaceful (animal) spawn attempts every this many ticks (100 = 5 s), on their
// own clock; vanilla's every-400-ticks was both too slow for a 3x3 chunk area
// and locked to the 8-tick hostile clock (SpawnerAnimals.cpp).
#define DSI_PEACEFUL_SPAWN_INTERVAL_TICKS         60 // was 95: animals more common (user request)

// At most this many mobs of a kind added by one spawner pass, and the largest
// group one chunk gets (vanilla: 4, wolves 8). Spawning builds each entity with
// its AI task lists in one tick, and every extra animal costs ~1.7 ms of CPU a
// frame (tick + draw, log 76b9c023): smaller steps, same fill-up over seconds.
#define DSI_SPAWN_MAX_PER_PASS_CREATURE           3
#define DSI_SPAWN_MAX_PER_PASS_MONSTER            2
#define DSI_MAX_SPAWNED_IN_CHUNK                  3
#define DSI_WOLF_MAX_SPAWNED_IN_CHUNK             3

// Biome spawn weights (vanilla: sheep 12, pig 10, chicken 10, cow 8): fewer
// sheep, more pigs and cows. Wolf packs 4 -> 2..3.
#define DSI_SPAWN_WEIGHT_SHEEP                    3
#define DSI_SPAWN_WEIGHT_PIG                      18
#define DSI_SPAWN_WEIGHT_CHICKEN                  4
#define DSI_SPAWN_WEIGHT_COW                      18
// Hostile weights: zombies and skeletons most, the rest rarer (vanilla 10 each).
// Skeletons were rarer than creepers, but zombies and skeletons burn at dawn while
// creepers stay, so creepers piled up: zombie = skeleton > creeper = spider.
#define DSI_SPAWN_WEIGHT_ZOMBIE                   14
#define DSI_SPAWN_WEIGHT_SKELETON                 14
#define DSI_SPAWN_WEIGHT_CREEPER                  12
#define DSI_SPAWN_WEIGHT_SPIDER                   12
#define DSI_SPAWN_WEIGHT_SLIME                    4
#define DSI_SPAWN_WEIGHT_ENDERMAN                 3
// At night (World::isDaytime() false): at most this many passive animals (the
// ones already out stay), a larger monster cap, bigger monster groups, and a
// hostile spawn attempt every NIGHT_SPAWN_INTERVAL ticks instead of 8.
#define DSI_NIGHT_CAP_CREATURE                    0
// 13 -> 16 and 3 -> 4 a pass: nights were often empty (user request, +20-25%).
#define DSI_NIGHT_CAP_MONSTER                     16
#define DSI_NIGHT_MAX_PER_PASS_MONSTER            4
#define DSI_NIGHT_SPAWN_INTERVAL_TICKS            4
#define DSI_WOLF_PACK_MIN                         2
#define DSI_WOLF_PACK_MAX                         3

// "mobtick" log line: average microseconds per mob update, by phase
// (EntityLiving.cpp). 0 removes the timer reads.
#define DSI_MOB_TICK_PROFILE                      0

// Container-screen backgrounds (inventory, crafting, furnace, chest, ...) are
// halved to 128x128 (RenderEngine.cpp, dsiIsDownscalableGuiBackground) because
// at 256x256 paletted (64KB) they once failed to upload with 470-535KB of the
// 512KB resident. Halving averages 2x2 texels, which wrecks the 1-pixel slot
// borders into a grid of X-shaped artefacts, and the halved inventory.png
// then needs colour quantization to fit a 256-colour palette (log 75d09a53:
// "128x128 texture exceeds 255 distinct opaque colours"). Measured in-game
// residency is ~372-376KB, so these load at their real size whenever the
// total after loading stays under this many KB, and are halved otherwise.
#define DSI_GUI_BACKGROUND_FULL_RES_MAX_TOTAL_KB  448

// GUI depth order. DepthTest cannot be turned off on this GPU (see
// RenderAPI_DSI.cpp renderEnable), and 2D GUI geometry sits at z = 0 while a
// 3D item cube (RenderItem::drawItemIntoGui) spans about -2..+16 around the
// slot, so it covered everything drawn after it at z = 0: stack counts, the
// slot highlight, tooltips. On this backend the cube is squashed in depth to
// DSI_GUI_CUBE_Z_SCALE (a pure view-space squash: x/y are untouched) and
// centred a little in front of the panel; what is drawn after items sits in
// front of it: stack counts and bars at DSI_GUI_OVERLAY_Z, the slot highlight
// above them, a tooltip above that.
#define DSI_GUI_CUBE_Z                            3.0f
#define DSI_GUI_CUBE_Z_SCALE                      1.0f
#define DSI_GUI_OVERLAY_Z                         8.0f
#define DSI_GUI_HIGHLIGHT_Z                       12.0f
#define DSI_GUI_TOOLTIP_Z                         40.0f

// Terrain atlas at its real 16x16 tiles (256x256) instead of the 8x8 halving
// (128x128 RGBA, 32KB). As 16-bit RGBA that is 128KB, which the ~372KB resident
// in game cannot take; as an 8-bit texture with a 255-colour median-cut
// palette it is 64KB (+32KB over the halved one). See tryUploadMedianCut()
// (RenderAPI_DSI.cpp): animated tiles (water, lava, fire, portal) re-map only
// their own rectangle and re-upload the 64KB index image. Terrain
// pixel art has few enough colours for that to look right; if the atlas has
// 255 or fewer distinct colours the palette is exact.
//
// Used only if no more than DSI_TERRAIN_FULL_RES_MAX_RESIDENT_KB are resident
// when terrain.png loads (world entry, after the menu textures are released):
// otherwise the halved RGBA atlas is used, as before. Costs +192KB of RAM for
// the CPU-side copy of the atlas (also used by the bottom-screen hotbar icons).
// Set to 0 to go back to the halved atlas.
#define DSI_TERRAIN_FULL_RES                      1
#define DSI_TERRAIN_FULL_RES_MAX_RESIDENT_KB      330

// The item atlas (gui/items.png: tools, armour, food, 2D items) at its real
// 16x16 icons, same technique as the terrain atlas above: 64KB median-cut
// paletted instead of the halved 128x128 RGBA (32KB), whose icons came out
// squashed to 8x8 (hardware report). +32KB of VRAM and about +290KB of RAM
// (CPU copy 256KB instead of 64KB, plus the 64KB index image and the 32KB
// colour memo tryUploadMedianCut() keeps). Used only if the
// VRAM resident when it loads plus its 64KB stays within
// DSI_ITEMS_FULL_RES_MAX_TOTAL_KB; otherwise, or if the upload fails, the
// halved atlas is used. 0 = always halved.
#define DSI_ITEMS_FULL_RES                        1
#define DSI_ITEMS_FULL_RES_MAX_TOTAL_KB           420
#define DSI_VBLANK_SLACK_MAX_CALLS                4

// 30 FPS frame pacing (dsiPaceFrameBeforeFlush(), DsiVBlankSlack.cpp): a frame
// that is ready before the vblank after its predecessor's is held until that
// vblank, so frames never alternate between one and two display periods
// (60/30 judder) -- a steady 30 when the game keeps up. Never makes a frame
// later than it would otherwise be presented; the held time builds meshes.
// Only the main loop's swaps are paced, never loading screens.
#define DSI_FRAME_PACING_30FPS                    1
// Adaptive 60/30: the 30 FPS hold above is skipped (frames go up on every
// vblank, 60 FPS) while the game keeps up, and comes back as soon as it does
// not. Log 649d7539 had a quiet frame at ~13 ms of render + ~5 ms of tick (the
// tick runs on one frame in three), so only frames with nothing to load or
// build fit a 16.7 ms period; everything else stays at the steady 30.
//  - a frame is "bad" if a vblank passed before it was ready, or it took more
//    than DSI_PACE_BUDGET_US from the previous return to the pacing call;
//  - 30 -> 60 after DSI_PACE_RAISE_CALM_FRAMES frames in a row that were not
//    bad (1.5 s at 30 FPS);
//  - 60 -> 30 once DSI_PACE_DROP_BAD_FRAMES of the last 16 frames were bad.
// 0 keeps the fixed 30 FPS hold.
#define DSI_FRAME_PACING_ADAPTIVE                 0
#define DSI_PACE_BUDGET_US                        15000
#define DSI_PACE_RAISE_CALM_FRAMES                45
#define DSI_PACE_DROP_BAD_FRAMES                  3

// ---------------------------------------------------------------------------
// NTR build (OptiCraftDs.nds: a plain DS, or a DSi started in DS mode -- 4 MB of
// RAM, ARM9 at 67 MHz). Built by CI with NTR_COMPAT=1 -Os -DDSI_NTR_BUILD=1.
// Only where the DSi build has a choice that costs memory or cycles the DS does
// not have; the view distance is NOT touched (3x3 chunks is already the
// smallest this engine streams). DSi-mode builds are unaffected.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Overworld generator chosen per world (WorldGenProfile.h, "Terrain generation"
// in Create New World). Java 1.2.5 worlds take Java's own populate counts, cave
// radius, ravines, lakes and spawn animals; simplified worlds keep the PS2
// profile values (Ps2WorldTuning.h, PS2_FAST_WORLDGEN) they always had.
// dsiJavaTerrain() is one global read (WorldGenProfile.cpp).
#ifdef __cplusplus
extern "C"
#endif
int dsiJavaTerrain(void);
#define DSI_WORLDGEN(javaValue, simplifiedValue) (dsiJavaTerrain() ? (javaValue) : (simplifiedValue))
// The source sweep is fixed when the cave/ravine generators are built, which
// happens after the world's generator is known (World's constructors).
#define PLATFORM_CAVE_SOURCE_RADIUS_RUNTIME       1
#undef  PLATFORM_CAVE_SOURCE_RADIUS
#define PLATFORM_CAVE_SOURCE_RADIUS               DSI_WORLDGEN(8, PS2_CAVE_SOURCE_RADIUS)
#undef  PLATFORM_POPULATE_WATER_SPRINGS
#if defined(DSI_NTR_BUILD)
// Plain DS (user choice): half the simplified profile's wall springs, 2 water
// and 1 lava a chunk -- each opens a flow of block updates during decoration.
#define PLATFORM_POPULATE_WATER_SPRINGS           DSI_WORLDGEN(50, 2)
#undef  PLATFORM_POPULATE_LAVA_SPRINGS
#define PLATFORM_POPULATE_LAVA_SPRINGS            DSI_WORLDGEN(20, 1)
#else
#define PLATFORM_POPULATE_WATER_SPRINGS           DSI_WORLDGEN(50, PS2_POPULATE_WATER_SPRINGS)
#undef  PLATFORM_POPULATE_LAVA_SPRINGS
#define PLATFORM_POPULATE_LAVA_SPRINGS            DSI_WORLDGEN(20, PS2_POPULATE_LAVA_SPRINGS)
#endif
#undef  PLATFORM_POPULATE_DUNGEONS
#define PLATFORM_POPULATE_DUNGEONS                DSI_WORLDGEN(8, PS2_POPULATE_DUNGEONS)
#undef  PLATFORM_FLOWER_PLACEMENT_ATTEMPTS
#define PLATFORM_FLOWER_PLACEMENT_ATTEMPTS        DSI_WORLDGEN(64, PS2_FLOWER_PLACEMENT_ATTEMPTS)
#undef  PLATFORM_TALL_GRASS_PLACEMENT_ATTEMPTS
#define PLATFORM_TALL_GRASS_PLACEMENT_ATTEMPTS    DSI_WORLDGEN(128, PS2_TALL_GRASS_PLACEMENT_ATTEMPTS)
#undef  PLATFORM_POPULATE_TREES_PER_CHUNK_MAX
#define PLATFORM_POPULATE_TREES_PER_CHUNK_MAX     DSI_WORLDGEN(-1, PS2_POPULATE_TREES_PER_CHUNK_MAX)
#undef  PLATFORM_POPULATE_GRASS_PER_CHUNK_MAX
#define PLATFORM_POPULATE_GRASS_PER_CHUNK_MAX     DSI_WORLDGEN(-1, PS2_POPULATE_GRASS_PER_CHUNK_MAX)
#undef  PLATFORM_POPULATE_JUNGLE_HUGE_TREES
#define PLATFORM_POPULATE_JUNGLE_HUGE_TREES       DSI_WORLDGEN(1, PS2_POPULATE_JUNGLE_HUGE_TREES)
#undef  PLATFORM_POPULATE_JUNGLE_VINES
#define PLATFORM_POPULATE_JUNGLE_VINES            DSI_WORLDGEN(50, PS2_POPULATE_JUNGLE_VINES)
#undef  PLATFORM_POPULATE_DIRT_VEINS
#define PLATFORM_POPULATE_DIRT_VEINS              DSI_WORLDGEN(20, PS2_POPULATE_DIRT_VEINS)
#undef  PLATFORM_POPULATE_GRAVEL_VEINS
#define PLATFORM_POPULATE_GRAVEL_VEINS            DSI_WORLDGEN(10, PS2_POPULATE_GRAVEL_VEINS)
#undef  PLATFORM_POPULATE_SNOW_PASS
#define PLATFORM_POPULATE_SNOW_PASS               DSI_WORLDGEN(1, PS2_POPULATE_SNOW_PASS)
// The snow pass (Java 1.2.5 worlds) ran all 256 columns in one step: about
// 100 ms in a snowy chunk (log bd981759), each placement relighting. 16
// columns a step, the same blocks in the same order.
#undef  PLATFORM_POPULATE_SNOW_COLUMNS_PER_STEP
#define PLATFORM_POPULATE_SNOW_COLUMNS_PER_STEP   16
// These were #if switches; the generator reads them with if () on the DSi
// (ChunkProviderGenerate*.cpp): lakes, the animals spawned with a chunk,
// ravines, and decorating trees/ores into the generation buffer (simplified)
// instead of into the world at populate (Java, where trees cross chunk edges).
#define DSI_JAVA_LAKES                            1
#define DSI_JAVA_WORLDGEN_ANIMALS                 1
#define DSI_JAVA_RAVINES                          1
#define DSI_JAVA_POPULATE_DECORATION              1

#ifdef DSI_NTR_BUILD
// Memory first. The OptiCraft DS v6.43 fork ran in this same 4 MB with these
// values (its ARM9 image was ~2.35 MB, which left a ~1.6 MB heap); they are
// taken from its DsOriginalTuning.h and raised again one step at a time once a
// log of this build says how much heap is left.
//
// ONE chunk column resident (the player's), as in the OptiCraft DS fork: with
// 1.3 MB of heap, the menu alone using ~0.8 MB and a world needing a 256 KB
// texture-decode peak, a 3x3 area (~0.4 MB of chunk data) does not fit. Raised
// again, one step at a time, once a log of this build shows the headroom.
// Terrain and item atlases at their real 16x16 tiles (256x256, 8-bit median-cut palette as
// on the DSi) instead of the 8x8 halving. Costs about +90 KB of RAM once loaded and a ~500 KB
// peak while terrain.png loads. 0 = halved 128x128 atlases.
#define DSI_NTR_FULL_ATLAS                        1
#undef  PLATFORM_VISIBLE_CHUNK_DIAMETER
#define PLATFORM_VISIBLE_CHUNK_DIAMETER           (dsiNtrFull() ? dsiViewRadius() * 2 + 1 : 1)
#undef  PLATFORM_CHUNK_CACHE_RADIUS
#define PLATFORM_CHUNK_CACHE_RADIUS               (dsiNtrFull() ? dsiViewRadius() : 0)
#undef  PLATFORM_CHUNK_UNLOAD_RADIUS
#define PLATFORM_CHUNK_UNLOAD_RADIUS              (dsiNtrFull() ? dsiViewRadius() + 1 : 0)
#undef  PLATFORM_CHUNK_MAP_RESERVE
#define PLATFORM_CHUNK_MAP_RESERVE                (dsiNtrFull() ? (dsiViewRadius() > 1 ? 30 : 12) : 2)
#undef  PLATFORM_READ_ONLY_CHUNK_CACHE_RADIUS
#define PLATFORM_READ_ONLY_CHUNK_CACHE_RADIUS     (dsiNtrFull() ? dsiViewRadius() : 0)
#undef  PLATFORM_READ_ONLY_CHUNK_UNLOAD_RADIUS
#define PLATFORM_READ_ONLY_CHUNK_UNLOAD_RADIUS    (dsiNtrFull() ? dsiViewRadius() + 1 : 0)
#undef  PLATFORM_RANDOM_TICK_CHUNK_RADIUS
#define PLATFORM_RANDOM_TICK_CHUNK_RADIUS         (dsiNtrFull() ? 1 : 0)
#undef  PLATFORM_MOB_SPAWN_CHUNK_RADIUS
#define PLATFORM_MOB_SPAWN_CHUNK_RADIUS           (dsiNtrFull() ? 1 : 0)
#undef  PLATFORM_PRELOAD_RADIUS_BLOCKS
#define PLATFORM_PRELOAD_RADIUS_BLOCKS            0
// No prefetch on the plain DS (user decision): chunks load when the window
// reaches them, and loading itself has to be fast instead.
#undef  PLATFORM_ENABLE_CHUNK_PREFETCH
#define PLATFORM_ENABLE_CHUNK_PREFETCH            0
#undef  PLATFORM_MIN_UNUSED_TICKS_BEFORE_UNLOAD
#define PLATFORM_MIN_UNUSED_TICKS_BEFORE_UNLOAD   0
#undef  PLATFORM_MAX_CHUNK_UNLOADS_PER_TICK
#define PLATFORM_MAX_CHUNK_UNLOADS_PER_TICK       2
#undef  PLATFORM_EMERGENCY_CHUNK_UNLOADS_PER_TICK
#define PLATFORM_EMERGENCY_CHUNK_UNLOADS_PER_TICK 2
#undef  PLATFORM_BOUNDED_DECODED_TEXTURE_CACHE
#define PLATFORM_BOUNDED_DECODED_TEXTURE_CACHE    1
// 3072 ints (12 KB) initial tessellator buffers; they grow when a batch needs it.
#undef  PLATFORM_TESSELLATOR_BUFFER_INTS
#define PLATFORM_TESSELLATOR_BUFFER_INTS          3072
// Lighting backlog: 28 bytes a job, and the vector doubles while it grows.
#undef  PLATFORM_LIGHTING_QUEUE_HARD_CAP
#define PLATFORM_LIGHTING_QUEUE_HARD_CAP          768
// Fewer entities and particles.
#undef  PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS
#define PLATFORM_ENTITY_RENDER_RADIUS_BLOCKS      20.0f
#undef  PLATFORM_MAX_PARTICLES_PER_LAYER
#define PLATFORM_MAX_PARTICLES_PER_LAYER          4
#undef  PLATFORM_SKIP_WORLD_PARTICLES
#define PLATFORM_SKIP_WORLD_PARTICLES             1
// Mobs were a rare sight on the plain DS (user report: one or two animals a
// session): 2 alive in all and 1 monster. Still capped for the 4 MB: 5 alive
// by day (4 animals, 2 monsters), 4 monsters at night, two added a pass.
// Log 281b2b36: still none seen -- they spawned at 14+ blocks and were
// drawn only to 14. 8 alive now (6 animals by day, 4 monsters), spawning from
// 8 blocks out of view (DSI_MOB_SPAWN_UNSEEN_DISTANCE), drawn to 20.
#undef  PLATFORM_MAX_LIVE_MOBS
#define PLATFORM_MAX_LIVE_MOBS                    8
#undef  DSI_SPAWN_CAP_CREATURE
#define DSI_SPAWN_CAP_CREATURE                    6
#undef  DSI_SPAWN_CAP_MONSTER
#define DSI_SPAWN_CAP_MONSTER                     4
#undef  DSI_SPAWN_MAX_PER_PASS_CREATURE
#define DSI_SPAWN_MAX_PER_PASS_CREATURE           2
#undef  DSI_SPAWN_MAX_PER_PASS_MONSTER
#define DSI_SPAWN_MAX_PER_PASS_MONSTER            2
// The "DS" stop loads one chunk and spawns in it alone, where no cell is 16
// blocks from a player standing in it: nothing ever spawned there. 8 blocks
// at that stop, 14 at "1" (3x3, the fog is nearer than the DSi's).
#undef  DSI_MOB_SPAWN_MIN_PLAYER_DISTANCE
#define DSI_MOB_SPAWN_MIN_PLAYER_DISTANCE         8.0
// Mobs drawn at once: the DSi's limits minus two (user request: 3/4 left
// mobs blinking out as soon as a handful were around). The render radius
// still shrinks towards DSI_ENTITY_RENDER_RADIUS_MIN while more than
// DSI_MOB_DRAWN_MAX are in view.
#undef  DSI_MOB_DRAWN_MAX
#define DSI_MOB_DRAWN_MAX                         8
#undef  DSI_MOB_DRAW_HARD_MAX
#define DSI_MOB_DRAW_HARD_MAX                     10
// One section at a time on the plain DS: two block slabs, one paused greedy slice.
#undef  DSI_MAX_CONCURRENT_BUILDS
#define DSI_MAX_CONCURRENT_BUILDS                 1
#undef  DSI_TILE_ENTITY_RANGE_BLOCKS
#define DSI_TILE_ENTITY_RANGE_BLOCKS              20.0f
#undef  DSI_MOB_NEAR_UPDATES_PER_TICK
#define DSI_MOB_NEAR_UPDATES_PER_TICK             4 // was 2: crowds walked at a half or a third of their speed
#undef  DSI_NIGHT_CAP_MONSTER
#define DSI_NIGHT_CAP_MONSTER                     6
#undef  DSI_NIGHT_CAP_CREATURE
#define DSI_NIGHT_CAP_CREATURE                    2
#undef  DSI_NIGHT_MAX_PER_PASS_MONSTER
#define DSI_NIGHT_MAX_PER_PASS_MONSTER            2
#undef  PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX
#define PLATFORM_WORLDGEN_ANIMAL_LIVE_MAX         4
// 67 MHz: no caves, ravines, structures, dungeons or lakes in new terrain
// (heightmap, trees, ores and the rest of the decoration stay).
#undef  PLATFORM_SKIP_CAVE_GENERATION
#define PLATFORM_SKIP_CAVE_GENERATION             1
#undef  PLATFORM_SKIP_RAVINE_GENERATION
#define PLATFORM_SKIP_RAVINE_GENERATION           1
#undef  PLATFORM_GENERATE_MAP_FEATURES
#define PLATFORM_GENERATE_MAP_FEATURES            0
// Plain DS: strongholds only (user request, Eye of Ender). Mineshafts and
// villages stay out. ~25-45 KB of code and ~9 KB + a few KB per stronghold in heap.
#define DSI_NTR_STRONGHOLD                        1
// Structure starts further than this from the player are dropped and found
// again from the seed when needed (the Wii keeps 320 too). Without it the
// starts of every village, mine and stronghold seen stayed in the heap.
#undef  PLATFORM_STRUCTURE_START_RETENTION_BLOCKS
#define PLATFORM_STRUCTURE_START_RETENTION_BLOCKS 320
#undef  PLATFORM_POPULATE_DUNGEONS
#define PLATFORM_POPULATE_DUNGEONS                0
#undef  PLATFORM_POPULATE_LAKES
#define PLATFORM_POPULATE_LAKES                   0
#undef  PLATFORM_POPULATE_WORLDGEN_ANIMALS
#define PLATFORM_POPULATE_WORLDGEN_ANIMALS        0
#endif // DSI_NTR_BUILD

#endif // PLATFORM_DSI

#ifndef DSI_NTR_STRONGHOLD
#define DSI_NTR_STRONGHOLD 0 // plain DS sets 1 above (its own block)
#endif


// Ravines: off on the DSi too, for now (user request), so both consoles
// generate the same terrain: mineshafts, villages and strongholds only.
#if !defined(DSI_NTR_BUILD)
#undef  PLATFORM_SKIP_RAVINE_GENERATION
#define PLATFORM_SKIP_RAVINE_GENERATION           1
#endif
