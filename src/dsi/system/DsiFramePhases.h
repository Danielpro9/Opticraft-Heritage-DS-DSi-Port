#pragma once

// Where a frame's time goes, by phase, on real hardware: one log line every
// ~600 frames with the average microseconds a frame each phase took (its own
// time only: a phase opened inside another is not counted in the outer one)
// and the worst frame's total. Off-line profiles in the emulated lab measure
// single functions; this is the whole frame as the console runs it.
//
// Cheap enough to stay in every build: a scope is two reads of libnds' system
// counter (BUS_CLOCK / 64, ~1.9 us) and a few adds.

#ifndef DSI_FRAME_PHASES
#define DSI_FRAME_PHASES 1
#endif

enum DsiFramePhase
{
	kDsiPhOther = 0,   // anything not inside a named phase
	kDsiPhTick,        // Minecraft::runTick() outside the parts below
	kDsiPhTickWorld,   // World::tick(): block ticks, weather, lighting queue, chunk work
	kDsiPhTickEntities,// World::updateEntities()
	kDsiPhRender,      // the render outside the parts below (camera, fog, setup)
	kDsiPhSky,
	kDsiPhMeshUpdate,  // RenderGlobal::updateRenderers() (section builds in the frame)
	kDsiPhTerrain0,    // opaque terrain
	kDsiPhEntities,    // entities and tile entities
	kDsiPhParticles,
	kDsiPhTerrain1,    // translucent terrain
	kDsiPhWeather,     // rain / snow
	kDsiPhClouds,
	kDsiPhHand,
	kDsiPhHud,         // GuiIngame (top screen)
	kDsiPhBottom,      // bottom screen hotbar / minimap
	kDsiPhSwap,        // Display::update(): vblank wait (and slack-time mesh work)
	kDsiPhRenderWorld, // EntityRenderer::renderWorld() outside the parts above
	kDsiPhVisibility,  // the section visibility walk and depth occlusion
	kDsiPhScreen,      // an open GUI screen's drawScreen()
	kDsiPhPick,        // EntityRenderer::getMouseOver(): the block and entity under the crosshair
	kDsiPhFrameGen,    // chunk generation done in the frame (serviceFrameGeneration)
	kDsiPhFrustum,     // frustum planes and the sections' frustum tests
	kDsiPhWindow,      // chunk window, async streaming, prefetch (renderWorld)
	kDsiPhCamera,      // fog colour, camera transform, fog setup
	kDsiPhSelect,      // block breaking overlay and selection box
	kDsiPhCount
};

#if DSI_FRAME_PHASES
void dsiPhaseEnter(int phase, int &saved);
void dsiPhaseLeave(int saved);
// Once a frame (ClientProfilerBackend::frameEnd()); logs every ~600 frames.
void dsiPhaseFrameEnd();

struct DsiPhaseScope
{
	int saved;
	explicit DsiPhaseScope(int phase) { dsiPhaseEnter(phase, saved); }
	~DsiPhaseScope() { dsiPhaseLeave(saved); }
	DsiPhaseScope(const DsiPhaseScope &) = delete;
	DsiPhaseScope &operator=(const DsiPhaseScope &) = delete;
};
#define DSI_PHASE_CAT2(a, b) a##b
#define DSI_PHASE_CAT(a, b) DSI_PHASE_CAT2(a, b)
#define DSI_PHASE(p) DsiPhaseScope DSI_PHASE_CAT(dsiPhaseScope_, __LINE__)(p)
// A phase left before the end of its scope.
struct DsiPhaseScopeOpt
{
	int saved;
	bool open = true;
	explicit DsiPhaseScopeOpt(int phase) { dsiPhaseEnter(phase, saved); }
	void leave() { if (open) { open = false; dsiPhaseLeave(saved); } }
	~DsiPhaseScopeOpt() { leave(); }
	DsiPhaseScopeOpt(const DsiPhaseScopeOpt &) = delete;
	DsiPhaseScopeOpt &operator=(const DsiPhaseScopeOpt &) = delete;
};
#else
struct DsiPhaseScopeOpt { explicit DsiPhaseScopeOpt(int) {} void leave() {} };
inline void dsiPhaseFrameEnd() {}
#define DSI_PHASE(p) ((void)0)
#endif

// Counters other files bump and the phase line prints (and clears).
extern unsigned g_dsiLightMarksSkipped; // setLightValue() with the value it already had
extern unsigned g_dsiLightMarks;        // setLightValue() calls that changed a value
