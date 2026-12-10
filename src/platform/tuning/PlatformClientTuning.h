#pragma once

// -----------------------------------------------------------------------------
// Client lifecycle policies
// -----------------------------------------------------------------------------
// These describe behavior, not hardware APIs. Minecraft.cpp should consume these
// neutral names rather than branching on Wii/PS2 directly.
#if PLATFORM_PS2 || PLATFORM_DSI
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             PS2_LOAD_TERRAIN_MIN_MS
// DSi briefly got its own value here (8000, up from PS2's 2500) via this same
// ternary -- raising it DID finally take effect (a dsi/tuning/*.h #undef+
// #define override of this macro never had, see the include-order note this
// paragraph replaces: PlatformDsiTuning.h runs before this file, so a plain
// #define reached here for both PS2 and DSI always wins). But three
// real-hardware debug.log comparisons at 8000 all told the same story: the
// warmup window itself got more productive (0/18 -> 3/18 -> 11/18 sections
// built), yet the catch-up runTick immediately after "warmup capped" did NOT
// shrink to match -- 6.97s (at 2500, 0/18) -> 14.47s (at 8000, 3/18) ->
// 12.97s (at 8000, 11/18). Total time-to-playable (warmup + catch-up) went
// from ~9.5s to ~21-22s: roughly DOUBLE, not better, confirming the catch-up
// cost is dominated by something that does not scale down with less
// remaining backlog (first-time texture loads/VRAM setup for the transition
// out of the loading screen are the leading suspect, still unconfirmed) --
// spending more real time in a longer warmup does not buy back that fixed
// cost, it just adds its own wait on top. Reverted to PS2's plain 2500 for
// both platforms: the shortest warmup measured is also the shortest total
// wait measured. If this is revisited, profile the catch-up tick itself
// (nothing within it is currently instrumented) before raising this again --
// raising the deadline alone has now made total wait worse twice in a row.
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          PS2_LOAD_TERRAIN_WARMUP_MS
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          4
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             0
// DSi: the portal trip must NOT run inside the player's own update. Taken from
// there (as on PS2) it deletes the old world while World::updateEntities() of
// that very world is still on the stack, and the loop carries on over freed
// memory -- a data abort on the next entity (log 2dd01566: pc in
// World::updateEntities right after "portal: dimension -1 loaded"). It "worked"
// until something else (the LAN buffers) reused the freed block.
#  if PLATFORM_DSI
#    define PLATFORM_DEFER_PORTAL_TRANSITION        1
#  else
#    define PLATFORM_DEFER_PORTAL_TRANSITION        0
#  endif
#elif PLATFORM_WII
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             PLATFORM_WII_LOAD_MIN_MS
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          PLATFORM_WII_LOAD_WARMUP_MS
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          0
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             0
#  define PLATFORM_DEFER_PORTAL_TRANSITION          1
#else
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             0
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          0
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          0
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             1
#  define PLATFORM_DEFER_PORTAL_TRANSITION          0
#endif

#if PLATFORM_PS2 || PLATFORM_DSI
// DSi takes the PS2 branch here too: no real thread backend exists for it
// (see platform/Thread.cpp -- DSi has no LWP-style thread API the way Wii
// does), and this "keep a background thread alive doing nothing" hack is a
// Windows timer-resolution workaround that is meaningless on a console
// regardless. PLATFORM_CLIENT_PAID_CHECK/SYNC_STATS_ON_GUI_CHANGE are
// account/network features neither PS2 nor an offline DSi cartridge needs.
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          0
#  define PLATFORM_CLIENT_PAID_CHECK                 0
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          0
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          0
#  define PLATFORM_RETURN_TO_MENU_ON_OOM             0
// DSi: the old world (its loaded chunks and section meshes, ~6 MB of a 12.8 MB
// heap) is released before the destination dimension is generated, as on the
// Wii; keeping both through the Nether's chunk generation is what leaves the
// loading screen with no memory to work in.
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   (PLATFORM_DSI ? 1 : 0)
#elif PLATFORM_WII
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          0
#  define PLATFORM_CLIENT_PAID_CHECK                 0
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          0
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          1
#  if WII_OOM_ERROR_SCREEN
#    define PLATFORM_RETURN_TO_MENU_ON_OOM           0
#  else
#    define PLATFORM_RETURN_TO_MENU_ON_OOM           1
#  endif
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   1
#else
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          1
#  ifdef NO_NETWORK
#    define PLATFORM_CLIENT_PAID_CHECK               0
#  else
#    define PLATFORM_CLIENT_PAID_CHECK               1
#  endif
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          1
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          1
#  define PLATFORM_RETURN_TO_MENU_ON_OOM             0
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   0
#endif
