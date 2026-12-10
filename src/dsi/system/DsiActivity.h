#pragma once

// "What was the game doing?" breadcrumb for the error screen: a pointer to a
// string literal, stored in a global. Cheap enough to set in hot paths (one
// store). The crash handler and the hang watchdog (DsiCrashHandler.cpp,
// DsiSampleProfiler.cpp) show it on the bottom screen, so a freeze or a crash
// says where it happened instead of just stopping.
#if defined(DSI_PLATFORM)
extern const char *volatile g_dsiActivity;
#define MC_ACTIVITY(text) (g_dsiActivity = (text))
#else
#define MC_ACTIVITY(text) ((void)0)
#endif
