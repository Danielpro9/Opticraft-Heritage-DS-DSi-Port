#pragma once

#include <cstdint>

enum class PlatformRenderPhase
{
    Sky = 0,
    Frustum,
    Build,
    Opaque,
    Entities,
    Translucent,
    Hand,
    Hud,
    // Appended, not inserted: PS2's static_cast dispatch (Profiler_PS2.cpp ->
    // ps2_perf_add_render_phase) indexes this enum directly, so reordering the
    // values above would silently relabel their samples. Both are sub-phases of
    // Entities, not siblings of it; see Ps2RenderPhase.h. Wii and PC implement
    // platformProfileRenderPhaseEnd as a no-op and ignore them.
    EntityDraw,
    TileEntityDraw,
    // Sub-phases of Hud, on the same terms as the two above: nested inside it,
    // not siblings. Hud minus all three is the frame/crosshair/status setup.
    HudItems,
    HudText,
    HudHints,
    // A sibling of Hud, not a sub-phase: mc->currentScreen->drawScreen() (any
    // open GUI screen -- pause menu, inventory, creative, options, ...), which
    // was previously invisible in the renderphase breakdown entirely on DSI
    // (its own PLATFORM_PROFILE_RENDER_PHASES wrap was missing), leaving a real
    // per-frame cost unaccounted for whenever a screen was open. Appended, not
    // inserted, per this enum's own rule above.
    GuiScreen,
    // Appended for the same reason as the pairs above (PS2 indexes the enum
    // and ignores values past its own table). The parts of
    // EntityRenderer::renderWorld() no phase measured: on DSi "render" ran
    // ~10 ms above the sum of every phase above (debug.log b0fe6c9d: ~23.7 ms
    // against ~12-14 ms). Setup is viewport/fog colour/clear/camera transform/
    // clipping matrices; Weather is rain/snow plus clouds.
    Setup,
    Particles,
    Selection,
    Weather,
    // Same rule. The four above all measured ~0 ms in debug.logs 511a7be5/
    // 49e943e9 while "render" still ran ~12 ms above every phase's sum, so
    // the remaining candidates around renderWorld(): the render-path
    // generation step (ChunkProvider::serviceFrameGeneration()), the
    // per-frame block raytrace (getMouseOver()), the lightmap update, and the
    // "Power saver" limitFramerate sleep -- DSi's default (GameDefaults.cpp:
    // limitFramerate = 2) -- timed with std::chrono, which java/System.cpp
    // documents as unreliable on this hardware.
    FrameGeneration,
    MouseOver,
    Lightmap,
    FrameCapSleep,
    FogColor,   // EntityRenderer::updateFogColor()
    Camera,     // setupCameraTransform() + ActiveRenderInfo::updateRenderInfo()
    FogSetup,   // every setupFog() call of the frame, summed
    // Sub-phases of Hud (log 75d09a53: Hud ran 5.9ms a frame, of which only
    // HudHints=1.2 was attributed). HudFx: everything before the hotbar
    // (vignette, pumpkin, portal overlay, state resets); HudHotbar:
    // dsiBottomHotbarFrame(); HudStatus: crosshair, boss bar and the
    // hearts/food/armour/xp row.
    HudFx,
    HudHotbar,
    HudStatus,
    // DSi only (the other backends size their tables to the values above):
    // EntityPrep: renderEntities() before its entity loop; EntityLoop: that
    // loop with its draws (EntityDraw is nested in it); HudMisc: the HUD from
    // the hotbar items to the chat -- sleep tint, XP number, FPS/F3 overlays.
    EntityPrep,
    EntityLoop,
    HudMisc,
    // DSi, the swap (Display::swapBuffers()), after the frame's own work:
    // Pace -- the 30 FPS pacing wait before the flush; Slack -- sections
    // meshed in the time left before the vblank; SwapWait -- the rest of the
    // wait for that vblank. None of them is rendering: they say how much of
    // "render" is idle or meshing, and so how far the frame's real work is
    // from 16.7 ms.
    Pace,
    Slack,
    SwapWait,
};

enum class PlatformPopulatePhase
{
    Total = 0,
    Lakes,
    Dungeons,
    Fillers,
    Ores,
    Decoration,
    Springs,
    Snow,
    // Appended, not inserted: PS2's static_cast dispatch (Profiler_PS2.cpp) and
    // Wii's (Profiler_WII.cpp, bounds-checked at 8) both index this enum
    // directly, so reordering existing values would silently relabel their
    // samples. Wii ignores this one (its bound check is `< 8`); it was never
    // wired to a distinct bucket there either, so nothing regresses.
    Structures
};

std::uint32_t platformProfileRenderPhaseBegin();
void platformProfileRenderPhaseEnd(std::uint32_t start, PlatformRenderPhase phase);
void platformProfileTickPhase(const char* name, long long ns);
void platformProfileChunkBuild(long long ns, int vertices);
void platformProfileChunkMeshPass(int pass, long long ns, int vertices);
void platformProfileSnowColumn(bool icePlaced, bool snowPlaced, int notifyCalls);
void platformProfilePopulatePhase(PlatformPopulatePhase phase, long long ns);

void platformProfileChunkLoad(long long ns);
void platformProfilePopulate(long long ns);
void platformProfileGenerate(long long ns);
void platformProfileMesh(long long ns);
void platformProfileUnloadSave(long long ns);
void platformProfileTickUpdates(long long ns);
void platformProfileTickQueue(long long size);
void platformProfileMobSpawn(long long ns);
void platformProfileSaveWorldInfo(long long ns);
void platformProfileMapStorage(long long ns);
void platformProfileChunkEvict(long long ns);
