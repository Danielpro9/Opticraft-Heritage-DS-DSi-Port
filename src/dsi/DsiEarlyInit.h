#pragma once
#ifdef DSI_PLATFORM

#include <cstddef>
#include <cstdint>
#include <nds/ndstypes.h>

// Brings up video (top screen 3D via the libnds GL wrapper, bottom screen flat
// black), at most once. Safe to call again. See DsiEarlyVideo.cpp for what
// "flat black" means in terms of VRAM banks and display power.
void dsiEnsureEarlyVideo();

// Upper bound of the malloc heap right now, in bytes. Built against
// dsi_arm9.specs (see src/dsi/Makefile) and launched DSi-enhanced, this is the
// enforced 12 MB budget from DsiEarlyMemory.cpp (reduceHeapSize() caps it there
// even though the DSi genuinely has 16 MB -- see that file for why it is 12 and
// not the full 16). Built/launched as plain NDS-compatible instead, it is the
// natural ~3.5-4 MB ceiling.
u32 dsiGetHeapCeiling();

// Bytes currently committed to the malloc heap (getHeapEnd() - getHeapStart()).
//
// This is the heap's TOP, not what is in use: it only drops when the block at
// the very top is freed, so anything still allocated above freed memory pins
// it -- see dsiGetHeapInUse().
u32 dsiGetHeapCommitted();

// Bytes the allocator has actually handed out and not had back (mallinfo()
// uordblks), and the free bytes sitting inside the committed range (fordblks)
// with the number of pieces they are in. All three are 0 if the C library
// does not provide mallinfo() (weak reference, so the link never depends on
// it). committed - inUse is memory that is free but cannot be returned
// because something above it is still live: the "RAM stays at 9 MB after
// leaving a world" reading every back-to-menu checkpoint showed.
u32 dsiGetHeapInUse();
u32 dsiGetHeapFreeInside();
u32 dsiGetHeapFreeBlocks();
// Largest single block malloc() can still return (4 KB steps; ~10 probes).
u32 dsiLargestFreeBlock();

// Mounts the DSi's SD card and creates the save directory, at most once. Safe
// and cheap to call again; the first call does the work. Returns whether the
// card mounted and the save directory exists.
bool dsiEnsureStorage();

// NTR (plain DS) build only: whether the ROM's own NitroFS mounted, i.e. the
// game data embedded in the .nds is reachable ("nitro:/assets.pak"). Always
// false in the DSi build, which reads its data from the SD card.
bool dsiNitroMounted();

// Where world saves (and therefore streamed-out chunk region files -- see
// DsiWorldTuning.h) live: "sd:/OptiCraft". Always returns a usable path, even
// when nothing mounted, so callers get a path that fails to open rather than a
// null pointer to check. Calls dsiEnsureStorage() for you.
const char* dsiGetSaveDir();

// Reads the touch screen and, while a drag is in progress and no menu is
// open, pushes this frame's raw pixel delta into lwjgl::Mouse (the same
// pushMotion() dsiUpdateMenuPointer() below uses for the menu cursor) so
// EntityRenderer.cpp's ordinary PC-style mouse-look path drives the camera
// from it -- see InputBackend_DSI.cpp's own comment on this function for why
// a direct pixel delta replaced the earlier fixed-anchor "virtual stick"
// scheme (real-hardware feedback: holding a small offset from an anchor
// point turned the camera at a slow, laggy rate instead of tracking the
// finger the way a drag naturally suggests it should -- ClassiCube's own DS
// port turned out to use exactly this direct-delta model too, once the
// search widened from Window_NDS.c to the generic Camera.c/Input.c layer
// its touch events actually feed).
//
// inMenu (computed the same way dsiPushGameplayKeyEvents()'s own caller
// does, see Display_dsi.cpp) suppresses this while a screen is open, so a
// menu drag does not also feed the gameplay camera through the same
// lwjgl::Mouse motion staging dsiUpdateMenuPointer() is using that frame for
// the cursor.
//
// Must run exactly once per frame -- Display_dsi.cpp's processMessages() is
// the one call site, same place scanKeys() already runs once per frame for
// the same reason (see that function's own comment). Calling this more than
// once a frame, or from platformGamepadSnapshot() itself, would push the
// same touch sample's delta twice.
void dsiUpdateTouchCameraDelta(bool inMenu);

// Turns the L/R/A/X/Y/hotbar-chord action buttons into the same
// lwjgl::Keyboard/Mouse events a real keyboard/mouse press would queue (see
// InputBackend_DSI.cpp's header comment for the full button scheme). Must
// run once a frame, same place and for the same reason as
// dsiUpdateTouchCameraDelta() above. inMenu (computed the same way
// dsiUpdateMenuPointer()'s own caller does, see Display_dsi.cpp) suppresses
// L/R's world place/break synthesis specifically while a screen is open, so
// they can double as ContainerSlotNavigator.cpp's dedicated place-one/drop
// container actions instead without the two meanings firing at once.
void dsiPushGameplayKeyEvents(bool inMenu);

// Feeds the touch screen into lwjgl::Mouse as an absolute-position pointer
// while a GuiScreen is open (inMenu), the same role the Wiimote IR pointer
// plays on Wii (see WiiPointer.cpp) -- touching the bottom screen moves a
// cursor drawn on the top screen, since DSi's GUI canvas is the same native
// 256x192 as the touch screen's own pixel space (DsiPresentationTuning.h),
// no scaling needed.
//
// Tap-to-click, not click-on-touch: dragging across the screen only
// repositions the cursor. The click itself fires on release (at wherever
// the finger lifted), or on an A press while the pointer owns input (at
// the cursor's current position) -- real-hardware request, so lining the
// cursor up over something doesn't activate it before the player meant to.
//
// Also owns the pointer-vs-D-pad handoff platformMenuPointerActive()
// reports: touching claims pointer ownership and it stays claimed after
// release (the cursor keeps showing at the last touched position, not
// wherever a stale touchRead() sample after release would land -- another
// real-hardware request), until a D-pad direction or B hands it back to
// the pad, mirroring Wii's "aim to use the cursor, press a direction to go
// back to navigation" behaviour (see GuiScreen.cpp's
// menuPointerInputSuppressed() comment). A does not hand ownership back --
// it is a pointer action in its own right, not navigation.
//
// Call with inMenu=false does nothing but reset that ownership state, so a
// fresh GuiScreen never inherits a previous one's pointer/pad ownership.
// Must run once a frame, same place and for the same reason as
// dsiUpdateTouchCameraDelta() above -- Display_dsi.cpp's processMessages()
// is the one call site.
void dsiUpdateMenuPointer(bool inMenu);
// Keeps a screen's D-pad/A/B presses until a game tick has read them (menus
// read their input in the 20 Hz tick, a press can land on a frame without
// one). Latch once per frame after scanKeys(); clear once at the end of every
// tick.
void dsiLatchMenuEdges(bool inMenu);
void dsiClearMenuEdges();
// True while the stylus is down on a menu screen. A touch only moves the menu
// pointer and clicks on release, so a drag (the creative inventory's scroll
// bar) has to ask for the held state itself.
bool dsiMenuTouchHeld();

// Bytes of the 512 KB texture-image VRAM budget (four 128 KB banks, see
// DsiEarlyVideo.cpp) currently spoken for by successfully-uploaded textures.
// Defined in RenderAPI_DSI.cpp; RenderEngine.cpp calls this from its DSi-only
// upload-failure warning so that log line reports the real budget state
// instead of just the one texture that failed -- see that call site's own
// comment for the real-hardware case (a valid power-of-two texture failing
// to upload, which can only mean the banks were already full) that made a
// guess not good enough here.
std::size_t dsiTotalTextureVramBytes();
// "texRam=..KB in N (top id:KB ...)": textures' CPU-side bytes (memdiag log; "!" = not in VRAM).
std::size_t dsiFormatTextureRam(char *out, std::size_t capacity);

// Same cost query, for one already-resolved GL texture id. 0 if `name` holds
// nothing right now. See dsiTotalTextureVramBytes() above for the budget this
// is measured against.
std::size_t dsiTextureVramBytes(int name);

// Cumulative count of every WorldRenderer::dsiBuildRendererStep() call across
// the whole process that finished a section's build and published it (the
// chunksUpdated++ right before dsiResetBuildState() at the end of that
// function -- see WorldRendererDsi.cpp). One real completed rebuild, not one
// incremental step. Surfaced on Minecraft.cpp's memtrend line so a report of
// "performance is bad even standing still, nothing streaming in" can show
// whether this keeps climbing while getLoadedChunkCount() stays flat --
// which would mean the same already-loaded chunk(s) are being rebuilt over
// and over rather than replayed cheaply, instead of guessing at the cause.
unsigned int dsiGetTotalRendererRebuilds();

// Converts one terrain vertex's position+texcoord to the DS GPU's native
// v16/t16 fixed-point format, the exact same conversion
// dsiRepackCapturedMeshStep()'s stage 0 (RenderAPI_DSI.cpp) performs on a
// captured mesh -- just usable at BUILD time, before capture, instead of
// only afterward. Tessellator.cpp's fast axis-aligned face emitters call
// this so an eligible quad can skip stage 0 (and the one extra scheduler
// call it costs just to walk an already-converted mesh doing nothing --
// see dsiRepackStageFast's own comment, WorldRenderer.h) entirely, going
// straight to stage 1 (FIFO compile) the first time it is ever repacked.
//
// Returns false (outPosV16/outUvT16 left untouched; caller must fall back
// to the ordinary float path) when terrainTextureId is not resident yet --
// the one case dsiRepackCapturedMeshStep()'s own stage 0 also falls back
// on (texCoordIsT16 stays false, texture-not-ready retry). That case is
// rare past the first few seconds of a world (terrain.png loads once and
// stays resident -- confirmed from real-hardware debug.log texture-churn
// evidence this session, unlike mob textures, which do evict/reload), but
// always possible, so this is never assumed to succeed.
bool dsiPackFastTerrainVertex(int terrainTextureId, float x, float y, float z, float u, float v,
	std::int32_t outPosV16[3], std::int32_t outUvT16[2]);

// The size dsiPackFastTerrainVertex() scales texture coordinates by, under the
// same residency test (false when it would fail); for callers that cache what
// it returns per texture.
bool dsiResidentTextureSize(int textureId, int& width, int& height);

// Cumulative count of every time WorldRenderer::markDirty() discarded an
// ACTIVE build's progress (WorldRenderer.cpp's DSI branch: dsiBuildActive
// true and isChunkPopulationPendingForRendering() false, so it calls
// dsiResetBuildState() instead of coalescing) -- an ordinary gameplay tick
// (flowing water/lava, a growing crop, redstone, any markDirty() while a
// section is still incrementally building) landing mid-build, not a
// section being recycled/torn down (dsiResetBuildState() has other,
// unrelated callers this does NOT count -- see its own call sites). Only
// ever increments, never reflects a completed build (dsiGetTotalRenderer
// Rebuilds() above is that counter). Exists to test a specific hypothesis:
// that this coalescing gap (present, identically, in PS2's and Wii's own
// markDirty() branches too -- not a DSi-only oversight) costs disproportion-
// ately more on DSi's much weaker ARM9 every time it fires, since each
// restart re-does a section's entire scanned-so-far build cost from zero.
// Surfaced on Minecraft.cpp's memtrend line next to rebuilds=: if this
// climbs quickly while rebuilds= stays flat/low, sections are being
// interrupted and restarted far more than they ever finish -- the
// mechanism a real-hardware test needs to confirm or rule out before
// deciding whether to loosen this coalescing condition for DSi specifically
// (PS2/Wii apparently don't need it, likely because their faster CPUs make
// a wasted restart cheap enough not to matter).
unsigned int dsiGetTotalBuildRestarts();

// Called only from WorldRenderer.cpp's markDirty() DSI branch, the one call
// site this counter measures -- see dsiGetTotalBuildRestarts()'s own
// comment just above for what "a restart" means here and why.
void dsiRecordBuildRestart();

// Stack low-water mark for the chunk builder: the lowest stack address (the
// ARM9 stack grows down) dsiNoteStackDepth() has seen, 0 before its first
// call. Probed from the greedy mesher's per-quad emit, the deepest point of
// the deepest call chain in the game (ChunkCache and RenderBlocks live in
// the frames above it). Surfaced on the memtrend line as stackLow= next to
// sinTable=, the address of the DTCM table a stack overflow corrupted (see
// ConnectedTextures::peekTerrainTextureId()), so a real-hardware log shows
// how much headroom is actually left instead of an estimate.
// `site` names the probe that set the current low-water mark (memtrend's
// stackSite=): the greedy emit is the deepest mesh path, the pathfinder and the
// chunk constructor are the other deep ones.
void dsiNoteStackDepth(const char *site = nullptr);
const char *dsiGetStackLowSite();
unsigned long dsiGetStackLowWater();

// Per-section translate for the terrain draw hot path (WorldRendererDsi.cpp's
// drawCapturedTerrain()/renderExtraTerrainMeshes(), called once per visible
// section per pass, every frame). x/y/z are always whole block coordinates
// (WorldRenderer::posXClip/Y/Z, already int) -- RenderAPI.h's generic
// renderTranslate(float,float,float) would still have been correct here, but
// only after this call site itself cast them to float, and libnds's own
// glTranslatef() comment says to prefer glTranslatef32() instead: it takes
// the float path only to immediately run floattof32() on each argument,
// paying a soft-float multiply per axis on this FPU-less ARM9 that inttof32()
// (nds/arm9/math.h, a plain `n << 12`) never needs in the first place since
// the value was already a whole int. Same "skip the float round-trip when
// the data was never fractional to begin with" reasoning as this file's own
// v16/t16 vertex/texcoord conversions -- just applied to the per-section
// matrix translate instead of per-vertex data. Declared here rather than
// platform/RenderAPI.h (same precedent as dsiTotalTextureVramBytes() above:
// DSi-only, so it stays out of the other five backends' renderTranslate()
// implementations that would otherwise all need a trivial do-nothing
// override purely to keep linking) and defined in RenderAPI_DSI.cpp, where
// the matching glPushMatrix()/glTranslatef()/glPopMatrix() wrappers already
// live.
void dsiRenderTranslateInt(int x, int y, int z);

// Reads the 3D engine's polygon/vertex RAM counters (hardware ceilings: 2048
// polygons, 6144 vertices per frame -- geometry past them is silently
// dropped) into RenderAPI_DSI.cpp's 20-frame "gpu" dsi.perf line. Called by
// Display_dsi.cpp's swapBuffers() right before glFlush(), the last moment
// they still describe the frame being presented (the swap resets them).
void dsiSampleGpuRamUsage();
// Geometry kept back for what is drawn after the terrain (entities, hand,
// HUD, an open screen): set once per frame by the game, read by
// dsiTerrainGeometryFull() before each far terrain section.
void dsiSetGeometryReserve(int polys, int verts, int hudPolys, int hudVerts);
// Dynamic lights (RenderAPI_DSI.cpp): the light this frame (world block,
// level 0-15), and whether new meshes carry a colour per corner for it.
void dsiSetDynamicLight(bool compilePerCorner, bool active, int x, int y, int z, int level);
// The world origin of the section mesh about to be drawn (its vertices are
// local to it), cleared after.
void dsiSetDrawOrigin(int x, int y, int z);
// Section builds: quads get per-corner dynamic-light colours only in a section
// the light can reach (x0..z0 its corner); inStep false ends the build step.
void dsiDynCompileSection(bool inStep, int x0, int y0, int z0);
void dsiClearDrawOrigin();
// Arms the per-group terrain guard for one section's draw (see
// RenderAPI_DSI.cpp): nearViewer sections may use all but the HUD's share.
void dsiTerrainGuardBegin(bool nearViewer);
void dsiTerrainGuardEnd();
bool dsiTerrainGeometryFull();
extern int g_dsiTerrainSectionsShed;
extern int g_dsiTerrainGroupsShed;
// Terrain quads the last frame sent to the geometry engine (upper bound).
extern int g_dsiTerrainSentQuadsLastFrame;
// Set by RenderGlobal around a markDirty() that comes from a world tick, not
// the player: a build under way then finishes before building again.
extern bool g_dsiDirtyFromWorldTick;

// Puts the 3D rendering engine's own registers -- DISP3DCNT's texture/alpha-
// test/blend/fog enables and ALPHA_TEST_REF -- at the one fixed value this
// backend uses. The engine re-reads them at EVERY vblank, including the
// in-between ones of a 30 FPS frame where it re-renders the previous list, so
// a mid-frame glEnable()/glDisable() repainted whole refreshes (the in-world
// white flash); RenderAPI_DSI.cpp now expresses those toggles per polygon and
// never writes these mid-frame. Called by Display_dsi.cpp's swapBuffers()
// right before glFlush(), and after renderResetResources().
void dsiCommitRenderEngineState();

// A read-only view of the pixels RenderAPI_DSI.cpp keeps in RAM for an
// uploaded texture: either DS ARGB1555 (argb, width*height, bit 15 = opaque,
// red in the low bits) or, for a texture of at most 255 colours, 8-bit indices
// into a palette of such colours (index 0 = transparent). at() reads either.
#if defined(DSI_NTR_BUILD)
// A texel of a texture whose index image is kept only in texture VRAM (plain DS:
// the terrain and item atlases). Reads through a small cache of decoded blocks.
std::uint16_t dsiVramTexturePixel(int name, int width, std::size_t i);
// Cache size: 48 decoded blocks while a container is on the bottom screen, 8 otherwise.
void dsiVramPixelCacheSetLarge(bool large);
#endif

struct DsiTexturePixels
{
	const std::uint16_t* argb = nullptr;
	const std::uint8_t* index = nullptr;
	const std::uint16_t* palette = nullptr;
	int width = 0;
	int height = 0;
	int vramName = 0; // plain DS: != 0 when argb and index are both null (see dsiVramTexturePixel())
	std::uint16_t at(std::size_t i) const
	{
		if (argb != nullptr)
			return argb[i];
#if defined(DSI_NTR_BUILD)
		if (index == nullptr)
			return dsiVramTexturePixel(vramName, width, i);
#endif
		return palette[index[i]];
	}
};

// The pixels of an uploaded texture (see DsiTexturePixels), for CPU-side consumers such as the bottom-
// screen hotbar (DsiBottomHotbar.cpp), which draws item icons with the sub 2D
// engine and so cannot sample the 3D engine's texture VRAM. false if the name
// has no uploaded texture. The pointer is valid until that texture is
// re-uploaded or deleted.
bool dsiGetTexturePixels(int name, DsiTexturePixels* out);

// The next texture upload (renderTextureBeginUpload() ... renderTextureImageRgba())
// gets a median-cut 255-colour palette and a kept index image instead of the
// generic paletted path's channel-shift quantization -- for the full-size
// terrain atlas (RenderEngine.cpp, DSI_TERRAIN_FULL_RES). One-shot.
void dsiRequestMedianCutPaletteForNextUpload();

// Frees the CPU-side RGBA8 mirror (width*height*4 bytes) of an uploaded texture
// that nothing will patch or read back: every DsiTexture keeps one so a
// sub-image write can re-upload, which static textures (fonts, gui sheets,
// mob skins, the particle sheet) never need. A later sub-image write to it
// is a no-op, dsiGetTextureRgba() reports it as unavailable. Called through
// TextureResidencyPolicy for textures RenderEngine does not treat as dynamic.
void dsiReleaseTextureCpuCopy(int name);

// Chunk.cpp: where the Chunk constructor's time went since the last call (the
// "BuildChunk" generation stage, 16 ms per chunk in log e05ef249) -- the block
// import loop, the per-section counts, the initial height map -- as text for
// the "generation stages" line; clears the totals. Returns the length written.
std::size_t dsiTakeChunkBuildBreakdown(char *out, std::size_t capacity);

// Cuts the per-tile repeating textures (dsiEnsureTerrainTile()) for `tiles` out
// of the terrain atlas `atlasName` right now, without the per-frame creation cap:
// for a loading step, so the common cube textures exist before the first chunk
// builds instead of being created inside the chunk builder (mid-frame texture
// VRAM writes). No-op unless DSI_GREEDY_TILED_TEXTURES.
void dsiPrewarmTerrainTiles(int atlasName, const int* tiles, int count);

// The interpolated eye position the opaque terrain pass is drawn from,
// published by RenderTerrainAPI_DSI.cpp's renderTerrainSetViewerPosition()
// (RenderGlobal::renderSortedRenderers() calls it before submitting any
// section). WorldRendererDsi.cpp keeps it, together with the third-person-
// aware margin (DSI_FACE_CULL_EYE_MARGIN_*), to arm the per-section face
// cull -- see dsiSetCapturedMeshFaceCull() (DsiCapturedMeshRepack.h).
void dsiSetTerrainViewerPosition(double x, double y, double z);
bool dsiGetTerrainViewerPosition(double &x, double &y, double &z);
int dsiSectionBoxInFrustum(int minX, int minY, int minZ, int maxX, int maxY, int maxZ);

// Vblank-slack mesh building (dsi/minecraft/DsiVBlankSlack.cpp): spends the
// time between glFlush() and the vblank the swap waits for on RenderGlobal's
// chunk-mesh scheduler. dsiArmVBlankSlackWork(true/false) brackets the main
// game loop's own Display::update() (Minecraft.cpp) so loading screens never
// trigger it; dsiRunVBlankSlackWork() is called by Display_dsi.cpp's
// swapBuffers() right after glFlush() and does nothing unless armed.
// "Fill Seams" (debug options): hardware anti-aliasing, which also makes the
// rasteriser draw every polygon edge. See dsiCommitRenderEngineState().
bool dsiGetEdgeFill();
// "Lighting" (video options; saved as dsiLighting): light values on the
// terrain and entities. A change needs every section rebuilt.
bool dsiGetLighting();
void dsiSetLighting(bool enabled);
// "Entity Shadows" (video options; saved as dsiShadows).
bool dsiGetShadows();
void dsiSetShadows(bool enabled);
// The bottom-screen minimap (DsiBottomHotbar.cpp): off, it reads no chunks, draws
// nothing and keeps no memory of the map.
bool dsiGetMinimap();
void dsiSetMinimap(bool enabled);
void dsiSetEdgeFill(bool enabled);
void dsiArmVBlankSlackWork(bool armed);
void dsiRunVBlankSlackWork();
// The slack scheduler's contract with the two older entry points (the frame's
// own mesh budget and the tick/frame generation drains). While the scheduler
// is being called every frame it does that work itself, after the frame is
// queued and only until the vblank; the older entry points then stand down,
// and step back in for whatever has been left waiting too long (a step that
// never fits the slack, frames with no slack at all).
//  - dsiSlackSchedulerServing(): called within the last ~100 ms.
//  - dsiSlackNoteGeneration()/dsiSlackNoteMesh(ran, pending): the scheduler
//    reports each pass; "pending and did not run" starts a waiting clock.
//  - dsiSlackGenerationStarved()/dsiSlackMeshStarved(): that clock passed
//    DSI_SLACK_STARVE_US.
bool dsiSlackSchedulerServing();
void dsiSlackNoteGeneration(bool ran, bool pending);
void dsiSlackNoteMesh(bool ran, bool pending);
bool dsiSlackGenerationStarved();
// Slack-time decoration (DsiVBlankSlack.cpp): chunks within this many chunks
// of the player are decorated before more terrain is generated; the margin is
// kept back from the share for the last decoration step's overrun.
#ifndef DSI_SLACK_POPULATE_NEAR_CHUNKS
#define DSI_SLACK_POPULATE_NEAR_CHUNKS 2
#endif
#ifndef DSI_SLACK_POPULATE_MARGIN_US
#define DSI_SLACK_POPULATE_MARGIN_US 1500L
#endif
bool dsiSlackMeshStarved();
// The moment the current slack pass must be over (monotonic microseconds, 0 =
// no deadline): every mesh-build step also stops there, so a step started
// near the end of the slack cannot run into the vblank.
extern std::uint64_t g_dsiMeshStepDeadlineUs;
// When the chunk-mesh build step in progress started (0 = no step is running):
// the repack at the end of a step counts its time from here, not from its own
// start, so "the last blocks of a pass, then the repack" is one step's time and
// not two (2.4 ms + 3 ms in an emulated run).
extern std::uint64_t g_dsiMeshStepStartUs;
inline std::uint64_t dsiMeshStepStartOr(std::uint64_t nowUs)
{
	return g_dsiMeshStepStartUs != 0 ? g_dsiMeshStepStartUs : nowUs;
}
// Microseconds spent so far in each part of the chunk-mesh build step: setup,
// prep, greedy, blocks, capture, repack, publish (WorldRendererDsi.cpp).
#define DSI_MESH_PROFILE_UNITS 7
void dsiMeshProfileUnits(std::uint32_t out[DSI_MESH_PROFILE_UNITS]);
inline bool dsiMeshStepExpired(std::uint64_t stepStartUs, std::uint64_t nowUs, std::uint64_t stepLimitUs)
{
	if (nowUs > stepStartUs && nowUs - stepStartUs >= stepLimitUs)
		return true;
	return g_dsiMeshStepDeadlineUs != 0 && nowUs >= g_dsiMeshStepDeadlineUs;
}
// 30 FPS pacing on the same armed swaps (DSI_FRAME_PACING_30FPS): called
// before glFlush(), holds a frame that is ready early until the vblank after
// the previous frame's has passed. dsiNoteVBlank() timestamps every return
// from swiWaitForVBlank() for it.
void dsiPaceFrameBeforeFlush();
void dsiNoteVBlank();
// Running total of the time spent blocked waiting for a vblank (pacing and
// swap), in microseconds: F3 takes the frame's CPU share as everything else.
std::uint64_t dsiIdleWaitTotalUs();
// The 3D engine's load over the frames since the last call: the larger of
// polygon RAM (of 2048) and vertex RAM (of 6144) used per frame, in percent.
int dsiTakeGpuGeometryPercent();
// After the flush and the slack work: waits for the vblank the swap was queued
// for, unless it has already begun (the slack ran past it). Waiting then would
// idle a whole display period for a frame that is already up.
void dsiWaitForSwapVBlank(std::uint64_t flushUs, long untilVBlankUs);
// Microseconds until the next vblank starts, from REG_VCOUNT.
long dsiMicrosUntilVBlankNow();
// The game loop's own tick time this frame (Minecraft.cpp), so the slack can
// tell the frame's render work apart from it.
void dsiNoteFrameTickUs(long tickUs);
// The slack also settles the lighting queue (World::updatingLighting());
// the frame's own call stands down while it does, and steps back in when it
// has waited too long (as the other two entry points above).
void dsiSlackNoteLighting(bool ran, bool pending);
bool dsiSlackLightingStarved();
// Runtime switch (F3 menu, "Unlock 60 FPS"): on skips the 30 FPS hold, so frames
// go up on every vblank they are ready for (up to 60 FPS). Off by default; not
// saved, a fresh boot is back at the steady 30.
// A model part's translate (rotation point x scale) and Z/Y/X rotations in
// radians, without libgcc float calls (RenderAPI_DSI.cpp); ModelRenderer.
void dsiRenderModelPartTransform(float pointX, float pointY, float pointZ, float scale,
	float angleX, float angleY, float angleZ);
// Marks the entity-drawing window for the dmawait log line (RenderAPI_DSI.cpp):
// the burst waits inside it are also summed on their own.
void dsiSetMobDrawDmaCategory(bool inMobDraw);
// While on, projection matrices start in the nearest quarter of the depth range
// (RenderAPI_DSI.cpp): the held item and the HUD/menus are drawn in front of the
// world already in the depth buffer instead of being hidden by it.
void dsiSetFrontDepthSlice(bool on);

bool dsiGetFrameUnlock60();
// The player's own choice, kept while a Java world forces 30 FPS (dsiGetFrameUnlock60() answers false there).
bool dsiFrameUnlock60Preference();
void dsiSetFrameUnlock60(bool unlocked);

// Per-tile repeating terrain textures for tiled greedy merges (implemented in
// RenderAPI_DSI.cpp next to DsiTerrainTileCache, whose banner explains why the
// DS needs them: it can only repeat a whole texture, never an atlas region).
// dsiEnsureTerrainTile(): true once atlas tile `tile` has its own wrapping
// texture -- creates it on first use, at most DSI_TERRAIN_TILE_CREATES_PER_FRAME
// per frame; false means "merge this tile the old 2x2 way". dsiPackTiledTerrainVertex():
// a vertex for such a quad (UVs in tiles of that texture) plus the word-6 tag
// the compile reads. dsiTerrainTileEpoch(): moves on whenever the cache is
// dropped (the atlas really changed), invalidating compiled tile parts.
bool dsiEnsureTerrainTile(int atlasName, int tile);
bool dsiPackTiledTerrainVertex(int atlasName, int tile, float x, float y, float z, float uTiles, float vTiles,
	std::int32_t outPosV16[3], std::int32_t outUvT16[2], std::uint32_t& outTag);
std::uint16_t dsiTerrainTileEpoch();
// dsiPackTiledTerrainVertex()'s readiness test and word-6 tag, plus the tile
// texture's size in texels, without converting any vertex.
bool dsiTiledTerrainTag(int atlasName, int tile, std::uint32_t& outTag, int& outTexels);

#endif // DSI_PLATFORM
