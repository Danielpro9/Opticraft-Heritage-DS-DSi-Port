#ifdef DSI_PLATFORM

#include "platform/RenderAPI.h"
#include "java/Arithmetic.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/tuning/DsiWorldTuning.h"

#include <array>
#include <nds.h>
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

// The dynamic light's decoded walk (RenderCapturedMesh::dsiDynSites) stops
// matching once compiledCommands is rebuilt.
static inline void dsiDropDynSites(RenderCapturedMesh& mesh)
{
#if !defined(DSI_NTR_BUILD)
	std::vector<std::uint32_t>().swap(mesh.dsiDynSites);
#else
	(void)mesh;
#endif
}

// -----------------------------------------------------------------------------
// DSi RenderAPI backend -- maps the shared GL-shaped platform/RenderAPI.h
// surface onto libnds's videoGL wrapper around the DS 3D engine.
// -----------------------------------------------------------------------------
// Confidence varies a lot across this file, and the comment on each section
// says which of these it is:
//
//   VERIFIED    -- matches a libnds function/macro read directly from
//                   blocksds/libnds source (nds/arm9/videoGL.h, nds/arm9/
//                   video.h). High confidence, but still UNTESTED: nothing in
//                   this port has run on real hardware/an emulator yet (see
//                   DsiEarlyMemory.cpp/DsiBringup.cpp for why -- this sandbox
//                   cannot reach the BlocksDS toolchain servers, only GitHub
//                   Actions can, and this file hasn't been through that build
//                   yet at the time it was written).
//   APPROXIMATED -- the DS 3D engine genuinely cannot do what desktop
//                   OpenGL/GX/GS do here (no generalised glBlendFunc, no
//                   multitexturing, a table-based fog model instead of a
//                   parametric one, a very different lighting model), so this
//                   is a deliberate, commented substitute, not an oversight.
//   ASSUMED      -- a specific behavior (like the lightmap's UV-to-index
//                   convention) inferred from how the shared engine calls
//                   this API rather than confirmed against its source line by
//                   line. Flagged so it's the first thing to check against a
//                   real screenshot once this can run.
//
// Scope cut relative to RenderAPI.h: the display-list/occlusion-query group
// (PLATFORM_PC only), the persistent-mesh group (PLATFORM_PERSISTENT_RENDER_
// MESH || PLATFORM_MODEL_PERSISTENT_MESH, both 0 for DSi -- see PlatformConfig.h),
// the native-terrain-pipeline function (PLATFORM_NATIVE_TERRAIN_PIPELINE,
// Wii-only) and renderApplyTextureQuality/renderReadPixelsRgb (both gated off
// for DSi too) are all compiled out by RenderAPI.h's own #if guards, so none
// of them are implemented here -- DSi uses the same captured/immediate mesh
// replay path PS2 uses instead of native persistent geometry.

// Quads are the DS geometry engine's native, cheapest primitive for block
// faces: one polygon and 4 vertices of the per-frame 2048-polygon / 6144-vertex
// RAM, where the same face as two triangles is 2 polygons and 6 vertices --
// half the faces per frame, 50% more vertex transforms. Every compiled
// terrain path here is built for GL_QUADS (dsiRepackCapturedMeshStep() gives
// up on anything else). Keep it that way.
static_assert(PLATFORM_TESSELLATOR_CONVERT_QUADS == 0,
	"DSi must keep terrain as native quads -- converting to triangles halves the geometry the DS can draw per frame");

// "Lighting" (video options): sky and torch light on the terrain. Off, no
// lightmap table is set and every compiled vertex keeps its own colour.
static bool g_dsiLighting = true;
// The world's light (day/night, torches, caves) is always on: there is no
// option for it any more, and options.txt's old "dsiLighting:false" is
// ignored -- players who turned it off, or never found it, played a
// fullbright world.
bool dsiGetLighting() { return true; }
void dsiSetLighting(bool enabled) { (void)enabled; g_dsiLighting = true; }
// "Entity Shadows" (video options, off by default): the cheap blob shadow
// Render::doRenderShadowAndFire() draws on DSi.
static bool g_dsiShadows = false;
bool dsiGetShadows() { return g_dsiShadows; }
void dsiSetShadows(bool enabled) { g_dsiShadows = enabled; }
static bool g_dsiMinimap = true;
bool dsiGetMinimap() { return g_dsiMinimap; }
void dsiSetMinimap(bool enabled) { g_dsiMinimap = enabled; }

// See dsi/DsiEarlyInit.h (dsiMeshStepExpired()); set by the slack scheduler.
PLATFORM_FAST_RODATA std::uint64_t g_dsiMeshStepDeadlineUs; // DTCM: read on every mesher step check
std::uint64_t g_dsiMeshStepStartUs = 0;

extern long g_dsiDepthTested, g_dsiDepthHidden, g_dsiDepthOccluders, g_dsiDepthPixels, g_dsiDepthFrames;
extern std::uint32_t g_dsiCompiledWriteSerial; // bumped on compiled-word writes, see DsiGxBurstWriter
// One 32-bit word of a captured vertex: an aligned load when the address is
// word aligned (the vertex buffers are std::int32_t-backed), memcpy
// otherwise. A std::memcpy of 4 or 8 bytes from a byte pointer is a libgcc
// call on this ARMv5 (no unaligned access for GCC to inline it with).
static inline std::uint32_t dsiLoadWord(const std::uint8_t* p)
{
	if ((reinterpret_cast<std::uintptr_t>(p) & 3u) == 0u)
		return *static_cast<const std::uint32_t*>(__builtin_assume_aligned(p, 4));
	std::uint32_t w;
	std::memcpy(&w, p, 4);
	return w;
}
namespace
{

// -----------------------------------------------------------------------------
// DMA wait diagnostic -- added to answer a real question before committing to
// a much riskier change, not a permanent feature.
// -----------------------------------------------------------------------------
// drawInterleavedMeshFast() and drawCapturedMeshFast() (further down this
// file) each kick one GX-FIFO DMA transfer and then busy-wait for it to
// finish before returning -- the CPU does nothing useful for however long
// that transfer takes, every single call. The naive fix (just stop waiting)
// was investigated and rejected: BlocksDS's own libnds glCallList() -- the
// function this file's own comments say drawCapturedMeshFast() mirrors --
// keeps the IDENTICAL busy-wait after kicking its own DMA, despite calling
// the transfer "asynchronous" in its comment, and separately documents "a
// hardware bug... when there are multiple DMA channels active" as the reason
// for the OTHER wait (the one before the kick). That is strong evidence the
// wait is load-bearing for a real hardware reason, not just caution worth
// second-guessing from a sandbox with no real DSi to test against. A safe
// version would have to overlap the wait with other CPU work instead of
// removing it outright -- a much larger restructuring, not worth attempting
// blind. This measures the actual cost first, with zero behaviour change:
// both draw functions already bracket their own wait loops; this just also
// records how long each one took, and reports a 20-frame-averaged line
// (same shape as Profiler_DSI.cpp's own renderphase line) so the next real-
// hardware debug.log gives a real number to decide with instead of a guess.
long long g_dsiDmaWaitSumUs = 0;
long long g_dsiDmaWaitMaxUs = 0;
int g_dsiDmaWaitFrames = 0;
// The part of it spent inside entity drawing (RenderManager::renderEntity):
// each model part is its own short burst, so this is what the CPU loses
// waiting on the geometry engine while mobs are drawn.
bool g_dsiDmaInMobDraw = false;
long long g_dsiMobDmaWaitSumUs = 0;
int g_dsiMobDmaBursts = 0;

void dsiRecordDmaWait(long long elapsedUs)
{
	g_dsiDmaWaitSumUs += elapsedUs;
	if (elapsedUs > g_dsiDmaWaitMaxUs)
		g_dsiDmaWaitMaxUs = elapsedUs;
	if (g_dsiDmaInMobDraw)
	{
		g_dsiMobDmaWaitSumUs += elapsedUs;
		++g_dsiMobDmaBursts;
	}
}

// Called once per frame from renderSubmitFrame() below.
void dsiReportDmaWaitIfDue()
{
	if (++g_dsiDmaWaitFrames < 300) // window: see ClientProfilerBackend_DSI.cpp
		return;
	// How long the CPU spins on the GX DMA a frame (terrain and mobs): the
	// time a reordered frame could hand to other work while the FIFO fills.
	MC_LOG_DEBUG("dsi.perf", "gxdma wait=%lldus/frame max=%lldus mobs=%lldus/frame\n",
		g_dsiDmaWaitSumUs / g_dsiDmaWaitFrames, g_dsiDmaWaitMaxUs, g_dsiMobDmaWaitSumUs / g_dsiDmaWaitFrames);
	g_dsiMobDmaWaitSumUs = 0;
	g_dsiMobDmaBursts = 0;
	g_dsiDmaWaitSumUs = 0;
	g_dsiDmaWaitMaxUs = 0;
	g_dsiDmaWaitFrames = 0;
}

// Real-hardware puzzle: Profiler_DSI.cpp's own renderphase line reports
// "opaque=" (the terrain draw pass alone) averaging 50-60ms of a ~77-100ms
// frame -- the dominant cost by far, yet drawCapturedMeshFast()'s FAST path
// above is just one DC_FlushRange + one DMA burst, already shown cheap by
// dmawait's own 100-800us/frame figure. The only other place that much time
// could go is the SLOW per-vertex fallback further below this function --
// still-float glVertex3f()/glTexCoord2f() calls, a software-float multiply
// per vertex per axis on this FPU-less ARM9 -- taken whenever a mesh is not
// yet through dsiRepackCapturedMeshStep() (DSI_MESH_REPACK_VERTICES_PER_STEP
// = 256 vertices/call, DsiWorldTuning.h) or isn't eligible at all. If
// sections rebuild/mark dirty faster than that budget ever finishes
// repacking them, most of the visible world could be stuck replaying
// through the expensive path every single frame, continuously, which would
// explain a flat 50-60ms "opaque" cost that never resolves itself. Counts
// fast-vs-slow replays and their vertex totals instead of guessing which
// theory is right -- the next real-hardware debug.log either confirms this
// (slow replays and their vertex count dominate) or rules it out cleanly.
long long g_dsiFastMeshReplays = 0, g_dsiSlowMeshReplays = 0;
long long g_dsiFastMeshVertices = 0, g_dsiSlowMeshVertices = 0;
int g_dsiMeshReplayFrames = 0;

void dsiRecordCapturedMeshReplay(bool fast, int vertexCount)
{
	if (fast)
	{
		++g_dsiFastMeshReplays;
		g_dsiFastMeshVertices += vertexCount;
	}
	else
	{
		++g_dsiSlowMeshReplays;
		g_dsiSlowMeshVertices += vertexCount;
	}
}

// Per-section cull for grouped (opaque terrain) meshes -- see DsiSectionCull
// (DsiCapturedMeshRepack.h). Armed by WorldRendererDsi.cpp around each pass-0
// section draw through dsiSetSectionCull().
bool g_sectionCullActive = false;
DsiSectionCull g_sectionCull;

// Quads of grouped meshes actually DMA'd vs skipped -- by the back-face test
// and by the cluster frustum test -- per 20-frame window: tells a real-
// hardware log how much geometry-engine work each cull is saving, instead of
// inferring it from FPS.
long long g_dsiCullQuadsDrawn = 0, g_dsiCullQuadsSkippedFace = 0, g_dsiCullQuadsSkippedFrustum = 0;

// Hardware geometry limits: the DS stores at most 2048 polygons and 6144
// vertices per frame (GFX_POLYGON_RAM_USAGE/GFX_VERTEX_RAM_USAGE); anything
// submitted past that is silently dropped, which reads on screen as holes or
// flicker, not as a slowdown. Sampled once per frame by
// dsiSampleGpuRamUsage() (Display_dsi.cpp, right before the swap resets them).
int g_dsiGpuPolysMax = 0, g_dsiGpuVertsMax = 0;
long long g_dsiGpuPolysSum = 0, g_dsiGpuVertsSum = 0;
int g_dsiGpuSamples = 0;
long long g_dsiGpuLoadSum = 0;
int g_dsiGpuLoadFrames = 0;

// Per-tile texture cache totals (defined with DsiTerrainTileCache below).
int dsiTileReadyCount();
std::size_t dsiTileVramBytes();

// Called once per frame from renderSubmitFrame() below, same cadence as
// dsiReportDmaWaitIfDue() above.
// Dynamic/daylight recolour of compiled meshes over the report window: words
// walked, time spent, frames that hit the per-frame allowance.
std::uint32_t g_dsiRelightWordsWindow = 0, g_dsiRelightUsWindow = 0, g_dsiRelightCappedFrames = 0;
void dsiReportCapturedMeshReplayIfDue()
{
	if (++g_dsiMeshReplayFrames < 300)
		return;
	MC_LOG_INFO("dsi.perf", "relight words=%u/frame time=%uus/frame capped=%u frames\n",
		(unsigned)(g_dsiRelightWordsWindow / 300u), (unsigned)(g_dsiRelightUsWindow / 300u), (unsigned)g_dsiRelightCappedFrames);
	g_dsiRelightWordsWindow = g_dsiRelightUsWindow = g_dsiRelightCappedFrames = 0;
	const int gpuSamples = g_dsiGpuSamples > 0 ? g_dsiGpuSamples : 1;
	MC_LOG_INFO("dsi.perf", "gpu polys=%ld/%d verts=%ld/%d (avg/max of 2048/6144) cull drawn=%lld face=%lld frustum=%lld quads tiles=%d/%uB shed=%d/%d\n",
		(long)(g_dsiGpuPolysSum / gpuSamples), g_dsiGpuPolysMax,
		(long)(g_dsiGpuVertsSum / gpuSamples), g_dsiGpuVertsMax,
		g_dsiCullQuadsDrawn, g_dsiCullQuadsSkippedFace, g_dsiCullQuadsSkippedFrustum,
		dsiTileReadyCount(), (unsigned)dsiTileVramBytes(), ::g_dsiTerrainSectionsShed, ::g_dsiTerrainGroupsShed);
	::g_dsiTerrainSectionsShed = 0;
	::g_dsiTerrainGroupsShed = 0;
	{
		const long frames = g_dsiDepthFrames > 0 ? g_dsiDepthFrames : 1;
		MC_LOG_DEBUG("dsi.perf", "depthocc frames=%ld tested=%ld hidden=%ld occluders=%ld px=%ld (per frame)\n",
			::g_dsiDepthFrames, ::g_dsiDepthTested / frames, g_dsiDepthHidden / frames, g_dsiDepthOccluders / frames,
			g_dsiDepthPixels / frames);
		g_dsiDepthTested = g_dsiDepthHidden = g_dsiDepthOccluders = g_dsiDepthPixels = g_dsiDepthFrames = 0;
	}
	g_dsiFastMeshReplays = 0;
	g_dsiSlowMeshReplays = 0;
	g_dsiFastMeshVertices = 0;
	g_dsiSlowMeshVertices = 0;
	g_dsiMeshReplayFrames = 0;
	g_dsiCullQuadsDrawn = 0;
	g_dsiCullQuadsSkippedFace = 0;
	g_dsiCullQuadsSkippedFrustum = 0;
	g_dsiGpuPolysMax = 0;
	g_dsiGpuVertsMax = 0;
	g_dsiGpuPolysSum = 0;
	g_dsiGpuVertsSum = 0;
	g_dsiGpuSamples = 0;
}

// -----------------------------------------------------------------------------
// Poly format shadow state -- VERIFIED mechanism, APPROXIMATED mapping
// -----------------------------------------------------------------------------
// Unlike desktop GL/GX, the DS 3D engine has no per-feature enable toggles for
// culling, lighting or shading: they are all bits of one word set together by
// glPolyFmt(). Every setter below that touches one of these fields just
// updates the shadow and marks it dirty; applyPolyFormat() re-issues glPolyFmt
// lazily, right before the next draw call, so a burst of state changes costs
// one glPolyFmt() instead of one per call.
struct PolyFormatState
{
	RenderFace cullFace = RenderFace::Back;
	bool cullEnabled = false; // DS default: nothing is culled.
	bool light0 = false;
	bool light1 = false;
	RenderShadeModel shade = RenderShadeModel::Smooth;
	std::uint8_t alpha31 = 31; // POLY_ALPHA is 5 bits (0-31); 31 = opaque.
	bool fogEnabled = false;
	// GL_BLEND, emulated per polygon: DISP3DCNT's blend bit stays on for good
	// (see dsiCommitRenderEngineState()), so "blending off" is expressed as
	// drawing the polygon opaque instead -- which is what GL draws for it.
	// false = GL's default, and what the hardware did before anything enabled
	// blending (glInit() leaves DISP3DCNT's blend bit clear).
	bool blendEnabled = false;
	// APPROXIMATED: DS opaque polygons always write depth; there is no
	// general glDepthMask() equivalent. POLY_TRANS_SET_DEPTH only affects
	// TRANSLUCENT polygons (POLY_ALPHA < 31) writing depth, which is the
	// closest available control and matches Minecraft's actual use of
	// depth-mask-off (translucent water/glass/GUI overlays).
	bool depthMaskEnabled = true;
	// POLY_DEPTH_TEST_EQUAL vs. the hardware default POLY_DEPTH_TEST_LESS
	// (bit value 0 -- see renderDepthFunc() below for the real-hardware
	// evidence this corrects). false = hardware default (strictly less).
	bool depthTestEqual = false;
	bool dirty = true;
};

PolyFormatState g_poly;

// A block of `bytes` can be had right now. Probed before a mesh buffer grows: this build
// has no exceptions, so a vector::resize that cannot get its block does not throw, it ends
// the program (log 6ddb8d86: 54888 bytes asked, 135 KB free in pieces, frozen console).
// The caller drops the quad / keeps a small buffer instead.
static __attribute__((noinline)) bool dsiHeapCanTake(std::size_t bytes)
{
	void* p = std::malloc(bytes);
	// The compiler is free to delete an unused malloc()/free() pair and to fold the
	// null test to "never null" -- which made every probe answer yes and let new(40348)
	// end the program with 255 KB free in pieces (log 49bc26d4). The asm makes the
	// block observable, so the allocation really happens.
	__asm__ __volatile__("" : "+r"(p) : : "memory");
	if (p == nullptr)
		return false;
	__asm__ __volatile__("" : : "r"(p) : "memory");
	std::free(p);
	return true;
}

// Consumed by the next renderTextureBeginUpload(): see dsiRequestMedianCutPaletteForNextUpload().
bool g_dsiNextUploadMedianCut = false;

// The POLYGON_ATTR word applyPolyFormatIfDirty() last wrote (the two-sided
// face group switches culling off and back around itself).
u32 g_dsiPolyBits = 0;

void applyPolyFormatIfDirty()
{
	if (!g_poly.dirty)
		return;
	g_poly.dirty = false;

	// Blending off draws the polygon opaque (alpha 0 stays 0: on this hardware
	// that is the wireframe mode, not "transparent", so it is left exactly as
	// the caller asked rather than turned into a solid quad).
	const std::uint8_t alpha31 = (!g_poly.blendEnabled && g_poly.alpha31 != 0) ? 31 : g_poly.alpha31;
	u32 bits = POLY_ALPHA(alpha31);
	// g_poly.shade is intentionally NOT translated into POLY_DECAL/POLY_MODULATION
	// here (an earlier version of this function did, believing POLY_DECAL was
	// "the closest DS shading mode to no interpolation"). That mapping was wrong
	// on two counts, and real-hardware evidence (reported: solid black boxes
	// behind every menu/dialog text glyph, and a general loss of PNG
	// transparency across the game) traced back to it:
	//   1. POLY_DECAL/POLY_MODULATION (POLYGON_ATTR bits 4-5, libnds's own
	//      comment literally calls the enum "shading" but it is the texture
	//      COMBINER mode -- how texture colour and vertex colour combine --
	//      not a Gouraud/flat vertex-colour-interpolation toggle. The DS 3D
	//      engine has no such toggle: vertex colours are always hardware-
	//      interpolated across a polygon, so there is nothing here for
	//      RenderShadeModel::Flat to correctly map onto.
	//   2. Decal mode's actual effect on a texture's "transparent" texels
	//      (alpha 0, e.g. GL_TEXTURE_COLOR0_TRANSPARENT's index 0, used by
	//      every paletted texture including font/default.png and font/
	//      alternate.png) is the opposite of transparent: in Decal mode, a
	//      texel with TexAlpha == 0 outputs FinalColor = VertexColor and
	//      FinalAlpha = VertexAlpha (the polygon's OWN alpha, opaque for
	//      ordinary text/UI draws) instead of Modulation mode's FinalAlpha =
	//      VertexAlpha * TexAlpha == 0. So every "transparent" pixel of a
	//      glyph's quad rendered fully OPAQUE, painted in whatever colour the
	//      draw's vertex colour happened to be -- for FontRenderer's drop-
	//      shadow pass that colour is near-black, which is exactly the
	//      reported "solid black box behind every character" (offset by the
	//      shadow pass's +1,+1 px, sized to each glyph's own quad). Gui::
	//      drawGradientRect (the menu/dialog darken overlay almost every
	//      screen draws before its own text/widgets) leaves shade set to
	//      Flat as its own post-draw state restore, so this was live for
	//      most GUI text and, by the same mechanism, for every other
	//      textured draw made while RenderGlobal.cpp/EntityRenderer.cpp/
	//      RenderHelper.cpp/TileEntityRendererPiston.cpp's own Flat/Smooth
	//      toggling left shade on Flat -- matching the broader "all PNG
	//      textures lack transparency" report too. Leaving this bit
	//      permanently unset (always POLY_MODULATION, value 0, the correct
	//      default for every textured draw in this engine) fixes both;
	//      renderShadeModel() below stays a real state setter (other
	//      platforms need it) but g_poly.shade no longer feeds glPolyFmt().
	if (g_poly.light0)
		bits |= POLY_FORMAT_LIGHT0;
	if (g_poly.light1)
		bits |= POLY_FORMAT_LIGHT1;
	if (g_poly.fogEnabled)
		bits |= POLY_FOG;

	if (g_poly.cullEnabled)
		bits |= (g_poly.cullFace == RenderFace::Front) ? POLY_CULL_FRONT : POLY_CULL_BACK;
	else
		bits |= POLY_CULL_NONE;

	if (g_poly.depthMaskEnabled)
		bits |= POLY_TRANS_SET_DEPTH;

	if (g_poly.depthTestEqual)
		bits |= POLY_DEPTH_TEST_EQUAL;

	g_dsiPolyBits = bits;
	glPolyFmt(bits);
}

void markPolyDirty() { g_poly.dirty = true; }

// -----------------------------------------------------------------------------
// Texture registry -- VERIFIED upload mechanism (glTexImageNtr2D/GL_RGBA),
// APPROXIMATED sub-image support (see renderTextureSubImageRgba below).
// -----------------------------------------------------------------------------
// glTexImageNtr2D() always replaces a texture's data wholesale; there is no
// partial/sub-rectangle upload on this hardware. Minecraft's atlas
// stitching and animated/procedural textures (lava, fire, the colormap-tinted
// leaves/water icons, ItemRenderer's dynamic icons) rely on
// renderTextureSubImageRgba() patching a region of an already-uploaded
// texture, so each texture keeps its own RGBA8 CPU-side copy here and a
// sub-image write patches that copy and re-uploads the whole thing. This
// costs real RAM (width*height*4 bytes per texture, held for the life of the
// texture) -- worth watching in DsiEarlyMemory.cpp's committed-heap number
// once real textures are loading.
// The CPU-side copy of a texture's pixels (see DsiTexture::rgba). Kept as DS
// ARGB1555, or -- once compact() finds 255 colours or fewer, which is lossless --
// as 8-bit indices into a palette (index 0 = every transparent pixel): a 256x256
// atlas is then 64 KB instead of 128 KB (and 256 KB as the RGBA8 it once was).
// Allocator of a texture's 16-bit CPU copy. Default-initialises (resize()
// leaves the words as they are) and, between dsiArgbLend() and
// dsiArgbEndLend(), hands the first allocation that fits a buffer the caller
// lent instead of asking the heap: renderTextureImageRgbaInPlace() lends the
// decoded RGBA image it converts in place, so a 256x256 sheet no longer needs
// a second 128 KB block in one piece (plain DS, log 6ca48105: "new(131072)
// failed" with 620-880 KB free in ~100 pieces, and terrain.png gave up).
// Freeing the lent buffer is a no-op; the lender owns it.
namespace
{
void* g_argbLend = nullptr;
std::size_t g_argbLendBytes = 0;
void* g_argbLent = nullptr; // the lent buffer, while a vector holds it
}
template <typename T>
struct DsiLendAllocator : std::allocator<T>
{
	template <typename U>
	struct rebind
	{
		using other = DsiLendAllocator<U>;
	};
	DsiLendAllocator() noexcept = default;
	template <typename U>
	DsiLendAllocator(const DsiLendAllocator<U>&) noexcept {}
	T* allocate(std::size_t n)
	{
		if (g_argbLend != nullptr && n * sizeof(T) <= g_argbLendBytes)
		{
			T* p = static_cast<T*>(g_argbLend);
			g_argbLent = g_argbLend;
			g_argbLend = nullptr;
			return p;
		}
		return std::allocator<T>::allocate(n);
	}
	void deallocate(T* p, std::size_t n)
	{
		if (p != nullptr && static_cast<void*>(p) == g_argbLent)
		{
			g_argbLent = nullptr;
			return;
		}
		std::allocator<T>::deallocate(p, n);
	}
	template <typename U>
	void construct(U* p) noexcept
	{
		::new (static_cast<void*>(p)) U;
	}
	template <typename U, typename... Args>
	void construct(U* p, Args&&... args)
	{
		::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
	}
};
template <typename T, typename U>
bool operator==(const DsiLendAllocator<T>&, const DsiLendAllocator<U>&) { return true; }
template <typename T, typename U>
bool operator!=(const DsiLendAllocator<T>&, const DsiLendAllocator<U>&) { return false; }
using DsiArgbVector = std::vector<std::uint16_t, DsiLendAllocator<std::uint16_t>>;

struct DsiPixelCopy
{
	DsiArgbVector argb;
	std::vector<std::uint8_t> index;
	std::vector<std::uint16_t> palette;

	bool empty() const { return argb.empty() && index.empty(); }
	bool isCompact() const { return argb.empty() && !index.empty(); }
	std::uint16_t operator[](std::size_t i) const { return argb.empty() ? palette[index[i]] : argb[i]; }
	void clear()
	{
		DsiArgbVector().swap(argb);
		std::vector<std::uint8_t>().swap(index);
		std::vector<std::uint16_t>().swap(palette);
	}
	// Back to plain ARGB1555 (a patch brought a 256th colour).
	void expand()
	{
		if (!isCompact())
			return;
		argb.resize(index.size());
		for (std::size_t i = 0; i < index.size(); ++i)
			argb[i] = palette[index[i]];
		std::vector<std::uint8_t>().swap(index);
		std::vector<std::uint16_t>().swap(palette);
	}
	// Indices + palette if the pixels have at most 255 opaque colours.
	bool compact()
	{
		if (argb.empty())
			return isCompact();
		std::vector<std::uint8_t> lut; // colour -> index (0 = not seen)
		try
		{
			lut.assign(32768, 0);
		}
		catch (const std::bad_alloc &)
		{
			return false; // no 32 KB block: the copy stays ARGB1555
		}
		std::vector<std::uint16_t> pal(1, 0);
		pal.reserve(256);
		for (std::uint16_t c : argb)
		{
			if (!(c & 0x8000u) || lut[c & 0x7fffu] != 0)
				continue;
			if (pal.size() == 256)
				return false;
			lut[c & 0x7fffu] = static_cast<std::uint8_t>(pal.size());
			pal.push_back(c);
		}
		std::vector<std::uint8_t> idx(argb.size());
		for (std::size_t i = 0; i < argb.size(); ++i)
			idx[i] = (argb[i] & 0x8000u) ? lut[argb[i] & 0x7fffu] : 0;
		index.swap(idx);
		pal.shrink_to_fit();
		palette.swap(pal);
		DsiArgbVector().swap(argb);
		return true;
	}
	void set(std::size_t i, std::uint16_t c)
	{
		if (!isCompact())
		{
			argb[i] = c;
			return;
		}
		if (!(c & 0x8000u))
		{
			index[i] = 0;
			return;
		}
		for (std::size_t p = 1; p < palette.size(); ++p)
			if (palette[p] == c)
			{
				index[i] = static_cast<std::uint8_t>(p);
				return;
			}
		if (palette.size() < 256)
		{
			index[i] = static_cast<std::uint8_t>(palette.size());
			palette.push_back(c);
			return;
		}
		expand();
		argb[i] = c;
	}
	// ARGB1555 for an upload: the copy itself, or `scratch` filled from it.
	const std::uint16_t* argbFor(std::vector<std::uint16_t>& scratch) const
	{
		if (!isCompact())
			return argb.data();
		scratch.resize(index.size());
		for (std::size_t i = 0; i < index.size(); ++i)
			scratch[i] = palette[index[i]];
		return scratch.data();
	}
};

struct DsiTexture
{
	int width = 0;
	int height = 0;
	bool blur = false;
	bool clamp = false;
	bool allocated = false;
	bool paletted = false; // Set by uploadTexture(): which VRAM format `allocated` actually used.
	// Set by renderTextureBeginUpload()'s highPrecision argument (RenderEngine.cpp
	// requests this for terrain.png/gui/items.png -- see isTileAtlasResource()):
	// skip the paletted GL_RGB256 attempt entirely and go straight to GL_RGBA.
	// Those two atlases are large, multi-material, gradient-heavy sheets that
	// routinely exceed the format's 256-colour-per-texture ceiling and were
	// getting crushed to as few as ~60 shared colours for the whole atlas
	// (tryUploadPaletted()'s quantShift loop bottoming out at shift=3) --
	// real-hardware reports described this as "all textures look flat, no
	// detail". Costs 2 bytes/pixel instead of 1 (e.g. +64KB for a 256x256
	// atlas) out of the 512KB texture-image budget; not applied to every
	// texture, just these two, so mob skins/gui.png/particles.png (which
	// already fit the exact palette) are unaffected.
	bool forceHighPrecision = false;
	// Set (via dsiRequestMedianCutPaletteForNextUpload()) for the full-size
	// terrain atlas: paletted GL_RGB256 like any other texture, but the 255
	// colours come from a median cut of the atlas's real colours and pixels
	// map to their nearest entry, instead of the uniform channel-shift
	// quantization (61 shared colours at worst) the generic paletted path
	// falls back to. See tryUploadMedianCut().
	bool medianCutPalette = false;
	// Median-cut textures only: the 8-bit index image kept between uploads (an
	// animated-tile patch re-maps only its own rectangle and re-uploads this),
	// a 15-bit colour -> index memo (0 = not mapped yet), and the dirty rect
	// of the patches since the last upload (x0 > x1 = none).
	std::vector<std::uint8_t> indexCache;
	std::vector<std::uint8_t> nearestLut;
	// Plain DS: the 32 KB nearestLut above is replaced by a 1024-entry direct-mapped memo
	// (4 KB) once the palette is built -- see medianCutResolve().
	std::vector<std::uint32_t> nearestMemo;
	int dirtyX0 = 1, dirtyY0 = 1, dirtyX1 = 0, dirtyY1 = 0;
	// Median-cut textures after their first upload: rgba holds the index
	// image the GPU has (rgba.index) and the palette mirrored with the opaque
	// bit (rgba.palette), instead of the source colours plus a second copy of
	// the indices in indexCache -- 128 KB less per 256x256 atlas. Patches are
	// mapped through nearestLut as they arrive.
	bool quantizedCopy = false;
	// Plain DS: a median-cut atlas whose index image lives only in texture VRAM
	// (its GL name; 0 = the CPU copy in rgba.index is the one to use). The CPU
	// keeps just the palette; patches are written into VRAM and readers copy
	// the rectangle they need out of it -- see dsiVramIndexRect().
	int vramName = 0;
	DsiPixelCopy rgba; // width*height, DS ARGB1555 (bit 15 = opaque) or indices + palette:
	                   // all the hardware shows (5 bits a channel, 1-bit alpha)
	// Established once by a genuine full-image upload (renderTextureImageRgba)
	// and then REUSED, not rebuilt, by every later sub-image patch
	// (renderTextureSubImageRgba) -- see the long comment on
	// tryUploadWithStablePalette() below for why rebuilding from scratch on
	// every patch was the actual cause of the reported per-tile colour
	// flicker/cycling on terrain.png. stableQuantShift < 0 means "not
	// established yet, next upload must do a full (re)build".
	std::vector<std::uint16_t> stablePalette;
	int stableQuantShift = -1;

	// Real-hardware evidence (investigated this round: reported frame-time
	// spikes tracking chunk-heavy exploration): renderTextureSubImageRgba()
	// used to re-upload this texture's ENTIRE pixel data to the GPU on every
	// single call -- unavoidable on this hardware (glTexImageNtr2D() has no
	// partial upload; see that function's own comment), but
	// RenderEngine.cpp's updateDynamicTextures() calls it once per animated
	// TextureFX targeting this texture (lava/water/fire/portal can all patch
	// terrain.png in the same tick), each a full re-conversion (RGBA555 or
	// the palette-quantization scan) and DMA of up to 128KB, when at most one
	// upload is ever needed to show the tick's final combined state. This
	// flag defers that expensive re-upload: the cheap part (patching the CPU
	// shadow copy in tex.rgba) still happens immediately in
	// renderTextureSubImageRgba(), but the actual GPU upload is done once,
	// lazily, the next time this texture is actually bound for real drawing
	// (renderBindTexture() below) -- by then every patch this tick already
	// landed in the shadow copy, so one upload there shows the same final
	// pixels N separate uploads would have, for a fraction of the cost.
	bool pendingUploadFlush = false;
};

// How many bytes of the four 128 KB texture-image banks (DsiEarlyVideo.cpp)
// this slot's current upload actually holds: 0 if nothing is allocated, else
// 1 byte/pixel for the GL_RGB256 paletted path or 2 for GL_RGBA. Exists so a
// texture-upload failure (RenderEngine.cpp's DSi-only warning) can report how
// much of the 512 KB budget was already spoken for at that moment instead of
// just the one texture's own size -- real hardware already showed a valid
// power-of-two texture (gui/items.png, 256x256) failing this way, which only
// happens when the banks are full, and guessing what filled them wastes a
// round-trip to real hardware that a number in the log line does not.
std::size_t textureVramBytes(const DsiTexture& tex)
{
	if (!tex.allocated)
		return 0;
	return static_cast<std::size_t>(tex.width) * static_cast<std::size_t>(tex.height) * (tex.paletted ? 1u : 2u);
}

std::vector<DsiTexture> g_textures; // index 0 unused (0 means "no texture" in GL)
int g_boundTexture = 0;

// -----------------------------------------------------------------------------
// GL capability toggles vs. the 3D engine's rendering registers.
// -----------------------------------------------------------------------------
// Real-hardware symptom this fixes: in-world white flashes, every second or
// so -- the HUD (hotbar, hearts, text) flashing solid white and, in the build
// with the vblank-aligned texture-upload patch, blocks briefly showing only
// their flat colour with no texture. Both are the same picture: a whole
// refresh rendered with texture mapping OFF (modulation by "no texture" leaves
// the vertex colour: white for the HUD, the shade/tint for terrain).
//
// Cause, read out of libnds and melonDS rather than guessed:
//   * libnds's glEnable()/glDisable() (nds/arm9/videoGL.h) are
//     `GFX_CONTROL |= bits` / `GFX_CONTROL &= ~bits` -- a direct write to
//     DISP3DCNT, NOT a geometry command queued in the GX FIFO in draw order.
//     glAlphaFunc() likewise writes ALPHA_TEST_REF directly.
//   * The rendering engine samples DISP3DCNT (texture/alpha-test/blend/fog
//     enables), ALPHA_TEST_REF, the fog registers and the clear colour at
//     EVERY vblank, including the ones where no new list was swapped in and
//     it just re-renders the previous one (melonDS GPU3D::VBlank(): the
//     RenderDispCnt = DispCnt latch runs whether or not FlushRequest is set).
//   * This game runs at 30 FPS, so every finished frame is shown for two
//     refreshes, and the vblank between them lands at an arbitrary point in
//     the CPU's work on the NEXT frame. renderDisable(Texture2D) cleared
//     DISP3DCNT's texture bit for every untextured draw (sky, block outline,
//     HUD rectangles, ...), so whenever that middle vblank fell inside one of
//     those draws the whole repeat refresh of the previous frame came out
//     untextured -- one 16.7ms white flash, at a rate set by how much of the
//     frame is spent with texturing off. Blend/alpha-test/fog had the same
//     race (a refresh with blending off draws water/HUD translucency opaque).
//     No texture upload is involved, which is why moving uploads to the
//     vblank (the patch) could not remove it: in-world dynTex measured 0ms.
//
// Fix: those rendering-engine registers are now set to one fixed value
// (dsiCommitRenderEngineState(), re-asserted at every swap) and never touched
// mid-frame; each toggle is expressed per polygon instead, through commands
// that ARE queued in draw order:
//   * Texture2D off -> TEXIMAGE_PARAM 0 ("no texture") for the draws made
//     while it is off (glBindTexture(0, 0); texture name 0 is never generated,
//     libnds glGenTextures() starts at 1), the real binding restored on the
//     first textured draw after it -- see dsiApplyTextureEnableForDraw().
//   * Blend off -> the polygon drawn opaque (PolyFormatState::blendEnabled).
//   * Fog -> POLYGON_ATTR's per-polygon fog bit (already driven by
//     g_poly.fogEnabled), with DISP3DCNT's fog enable left on.
//   * Alpha test -> fixed at Minecraft's own standard threshold, see
//     kDsiAlphaTestRef. Its on/off has no per-polygon equivalent, but on this
//     backend it can only ever matter for nearly invisible polygons: every
//     texture here has 1-bit alpha (GL_RGBA) or a transparent colour 0
//     (GL_RGB256), whose transparent texels are never drawn either way.
//
// The dedup ints below remain: -1 means "unknown" so the first real call for
// each always goes through; 0/1 afterwards skip redundant work.
int g_texture2DEnabled = -1;
int g_blendEnabled = -1;
// TEXIMAGE_PARAM 0 was issued for a Texture2D-off draw and the real binding
// (g_boundTexture) has not been put back since.
bool g_textureSuppressed = false;

// Minecraft's standard glAlphaFunc(GL_GREATER, 0.1f), in renderAlphaFunc()'s
// 0-31 mapping: what world rendering asks for, and what every caller that
// changes it (weather's 0.01f) restores afterwards.
constexpr int kDsiAlphaTestRef = 3;

DsiTexture* textureSlot(int name)
{
	// A name this large is not a GL texture (RenderEngine::kDsiCanvasSheetBase
	// ids are canvas-only): resizing the table to it threw std::length_error.
	if (name <= 0 || name >= 0x10000)
		return nullptr;
	if (static_cast<std::size_t>(name) >= g_textures.size())
		g_textures.resize(name + 1);
	return &g_textures[name];
}

// Texture VRAM (banks A-D) is mapped to the 3D engine, where the CPU reads
// zeros and its writes go nowhere. For the length of one copy the banks used
// for textures are put in LCDC mode, as glTexImage2D() does for an upload; the
// other banks keep their mapping. IRQs are held off so nothing runs between.
static std::uint32_t dsiTexVramUnlock()
{
	const std::uint32_t saved = VRAM_CR;
	if ((VRAM_A_CR & 0x87) == 0x83) VRAM_A_CR = VRAM_ENABLE;
	if ((VRAM_B_CR & 0x87) == 0x83) VRAM_B_CR = VRAM_ENABLE;
	if ((VRAM_C_CR & 0x87) == 0x83) VRAM_C_CR = VRAM_ENABLE;
	if ((VRAM_D_CR & 0x87) == 0x83) VRAM_D_CR = VRAM_ENABLE;
	return saved;
}

// Bumped by every write into a VRAM-only index image: DsiTexturePixels readers
// (dsiVramTexturePixel()) cache decoded blocks and drop them on a change.
static std::uint32_t g_vramIndexEpoch = 1;

// Copies a rectangle of an 8-bit texture's index image out of texture VRAM.
[[maybe_unused]] static bool dsiVramIndexRect(int name, int texWidth, int x0, int y0, int w, int h, std::uint8_t* dst)
{
	const std::uint8_t* base = static_cast<const std::uint8_t*>(glGetTexturePointer(name));
	if (base == nullptr)
		return false;
	const int ime = enterCriticalSection();
	const std::uint32_t saved = dsiTexVramUnlock();
	for (int y = 0; y < h; ++y)
	{
		const volatile std::uint8_t* row = base + static_cast<std::size_t>(y0 + y) * texWidth + x0;
		for (int x = 0; x < w; ++x)
			dst[static_cast<std::size_t>(y) * w + x] = row[x];
	}
	vramRestorePrimaryBanks(saved);
	leaveCriticalSection(ime);
	return true;
}

// Writes a rectangle into an 8-bit texture's index image in texture VRAM. VRAM
// takes no byte writes from the ARM9, so each row goes out in halfwords, with
// a read-modify-write at an odd edge.
static bool dsiVramWriteIndexRect(int name, int texWidth, int x0, int y0, int w, int h, const std::uint8_t* src)
{
	std::uint8_t* base = static_cast<std::uint8_t*>(glGetTexturePointer(name));
	if (base == nullptr)
		return false;
	const int ime = enterCriticalSection();
	const std::uint32_t saved = dsiTexVramUnlock();
	for (int y = 0; y < h; ++y)
	{
		std::uint8_t* row = base + static_cast<std::size_t>(y0 + y) * texWidth;
		const std::uint8_t* in = src + static_cast<std::size_t>(y) * w - x0;
		for (int x = x0 & ~1; x < x0 + w; x += 2)
		{
			volatile std::uint16_t* hw = reinterpret_cast<volatile std::uint16_t*>(row + x);
			const std::uint16_t old = *hw;
			const unsigned lo = x >= x0 ? in[x] : (old & 0xffu);
			const unsigned hi = x + 1 < x0 + w ? in[x + 1] : (old >> 8);
			*hw = static_cast<std::uint16_t>(lo | (hi << 8));
		}
	}
	vramRestorePrimaryBanks(saved);
	leaveCriticalSection(ime);
	++g_vramIndexEpoch;
	return true;
}

#if defined(DSI_NTR_BUILD)
// After a full (re)load of a median-cut atlas: if texture VRAM reads back as
// the index image just uploaded, drop the CPU copy of it (64 KB for 256x256).
static void dsiMoveIndexImageToVram(int name, DsiTexture& tex)
{
	if (!tex.allocated || !tex.paletted || tex.pendingUploadFlush)
		return;
	const std::size_t pixels = static_cast<std::size_t>(tex.width) * tex.height;
	if ((tex.width & 15) != 0 || (tex.height & 15) != 0)
		return;
	std::uint8_t block[16 * 16];
	const int bw = tex.width / 16, bh = tex.height / 16;
	if (tex.medianCutPalette)
	{
		if (!tex.quantizedCopy || tex.rgba.index.size() != pixels)
			return;
		// Spot-check blocks spread over the image (the corners, the middle, a
		// diagonal): a texture somewhere else than glGetTexturePointer() says, or
		// banks laid out differently, keeps the CPU copy as before.
		for (int k = 0; k < 9; ++k)
		{
			const int bx = (k == 8 ? bw / 2 : (k * 5) % bw), by = (k == 8 ? bh / 2 : (k * 7 + k / 2) % bh);
			if (!dsiVramIndexRect(name, tex.width, bx * 16, by * 16, 16, 16, block))
				return;
			for (int y = 0; y < 16; ++y)
				if (std::memcmp(block + y * 16, &tex.rgba.index[static_cast<std::size_t>(by * 16 + y) * tex.width + bx * 16], 16) != 0)
				{
					MC_LOG_WARN("dsi", "texture %d: VRAM readback differs at block %d,%d -- CPU copy kept\n", name, bx, by);
					return;
				}
		}
		std::vector<std::uint8_t>().swap(tex.rgba.index);
		std::vector<std::uint8_t>().swap(tex.indexCache);
	}
	else
	{
		// Only the median-cut atlases. Other 8-bit textures (the HUD sheets,
		// the menu panorama and title) kept in VRAM only were read back texel
		// by texel by the bottom-screen canvas, unlocking texture VRAM while
		// the 3D engine drew: buttons lost their frames and the top screen
		// showed bars (build 796ca71). Their CPU copies stay.
		return;
	}
	tex.vramName = name;
	++g_vramIndexEpoch;
	MC_LOG_DEBUG("dsi", "texture %d %dx%d: index image kept in VRAM only (-%u KB RAM)\n", name, tex.width, tex.height,
		static_cast<unsigned>(pixels / 1024));
}
#endif

// Whether a texture still has its pixels somewhere the CPU can get at them.
static inline bool dsiHasPixelCopy(const DsiTexture& tex)
{
	return !tex.rgba.empty() || tex.vramName != 0;
}

// Per-draw half of the Texture2D emulation above. Run right before every
// draw (dsiApplyDrawState()), so it also catches a real texture bound while
// texturing is off -- renderBindTexture(), an upload, renderTextureParameters()
// all go through glBindTexture(), which puts a real TEXIMAGE_PARAM back.
void dsiApplyTextureEnableForDraw()
{
	if (g_texture2DEnabled == 0)
	{
		// libnds: name 0 was never generated, so this writes TEX_FORMAT = 0 and
		// PAL_FORMAT = 0 and records "nothing bound" -- after which its own
		// dedup lets the restore below actually rebind. No-op (no FIFO write)
		// while that is already the case.
		glBindTexture(0, 0);
		g_textureSuppressed = true;
	}
	else if (g_textureSuppressed)
	{
		g_textureSuppressed = false;
		if (g_boundTexture > 0)
			glBindTexture(0, g_boundTexture);
	}
}

void dsiApplyDrawState()
{
	dsiApplyTextureEnableForDraw();
	applyPolyFormatIfDirty();
}

// RGBA8 -> DS GL_RGBA (15-bit direct colour, 1-bit alpha). Bit layout VERIFIED
// against nds/arm9/video.h's ARGB16() macro: bit15=alpha, bits0-4=R, 5-9=G,
// 10-14=B. The alpha channel only has one bit on this hardware, so anything at
// or above the halfway point becomes fully opaque and anything below becomes
// fully transparent -- there is no partial-coverage alpha in this texture
// format (translucency for a whole polygon is a separate mechanism, see
// renderColor4f/POLY_ALPHA below).
// A 5-bit channel of the ARGB1555 copy back to 8 bits (for the dither bias).
inline std::uint8_t dsiExpand5(unsigned v)
{
	return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}

void convertRgba8ToDs(const std::uint8_t* src, std::uint16_t* dst, int pixelCount)
{
	for (int i = 0; i < pixelCount; ++i)
	{
		const std::uint8_t r = src[i * 4 + 0];
		const std::uint8_t g = src[i * 4 + 1];
		const std::uint8_t b = src[i * 4 + 2];
		const std::uint8_t a = src[i * 4 + 3];
		dst[i] = static_cast<std::uint16_t>(
			((a >= 128) ? 0x8000 : 0) |
			(r >> 3) |
			((g >> 3) << 5) |
			((b >> 3) << 10));
	}
}

// Paletted (GL_RGB256) upload -- HALF the VRAM cost of GL_RGBA (1 byte per
// pixel instead of 2), tried before it below. Real-hardware data this
// session traced the remaining main-menu lag and the complete loss of 3D
// world rendering to the same root cause: the DS 3D engine's texture image
// VRAM is a hard 512 KB ceiling (DsiEarlyVideo.cpp's four 128 KB banks,
// already the hardware maximum for this data), and terrain.png/gui/items.png/
// gui/icons.png -- all confirmed exactly 256x256, a valid power-of-two size,
// so the earlier power-of-two fixes do not apply here -- are 128 KB each in
// GL_RGBA. Those three alone are 384 KB, and once font/gui.png and whatever
// else a real scene needs are also resident, gameplay's own essential
// textures were failing to fit at all, silently falling back to the same
// "never cached, retried from scratch on every bind" path already fixed for
// the menu's decorative textures -- except every failed bind here is a real
// SD decode+upload attempt in the middle of drawing a frame, not once at
// menu idle.
//
// GL_RGB256 stores one 8-bit palette index per pixel instead of a 16-bit
// colour: half the memory for any texture with 255 or fewer distinct opaque
// colours, which describes most block/item/icon pixel art (a handful of
// shades per material) even if it does not describe a photo-sourced
// panorama. Index 0 is reserved for GL_TEXTURE_COLOR0_TRANSPARENT ("this
// index is fully transparent"), the same 1-bit alpha convertRgba8ToDs()
// already uses for GL_RGBA -- no loss of transparency capability, just a
// different place the one alpha bit lives. If the source image has more
// than 255 distinct opaque colours (fails partway through the scan below),
// this returns false and the caller falls through to the existing GL_RGBA
// path unchanged -- trying this first can only help, never break a texture
// that does not fit it.
//
// O(pixel count) time: one pass building a 32768-entry (all possible RGB555
// values) direct-lookup table of "which palette index is this colour",
// rather than a linear search of the growing palette per pixel. Runs once
// per texture load (and once per animated sub-image update, same as
// convertRgba8ToDs() already does for every upload today -- not a new cost
// pattern, the same one this file already accepts), not per frame.
//
// quantShift clears that many low bits off each 5-bit RGB555 channel before
// dedup, so colours that only differ in a shade or two of anti-aliasing
// collapse onto the same palette entry: shift 0 is exact (today's original
// behaviour, unchanged for any texture that already fits in 255 colours --
// gui.png/icons.png/particles.png all measured fitting exactly, so none of
// them are affected), shift 4 leaves 2 levels per channel (8 colours total),
// which always fits and is the last resort.
enum class PalettedUploadResult { Success, ColorOverflow, SpaceExhausted };

// 4x4 Bayer ordered-dither matrix (values 0..15, i.e. sixteenths of one
// quantization step). Only used once quantShift > 0 -- a texture that fits
// the exact 255-colour palette (the common case: gui.png/icons.png/
// particles.png, and terrain.png/items.png most of the time now that the
// fire/portal re-upload waste is gone) is never touched by this, so nothing
// about the normal path changes. Once quantShift kicks in, each channel is
// rounded down to a multiple of a 2^quantShift step (see channelMask
// below); without dithering that shows up as visible banding -- flat
// colour steps instead of a smooth gradient, most noticeable exactly on the
// large gradient-heavy atlases (terrain.png/items.png) real-hardware logs
// show hitting shift 2-3 routinely. Biasing each pixel by its position in
// this fixed 4x4 pattern before truncating spreads that rounding error into
// a stipple instead of a hard edge -- same total palette size and upload
// cost (still exactly 1 byte/pixel, still one pass), just a less visually
// obvious loss.
constexpr std::uint8_t kBayer4x4[4][4] = {
	{  0,  8,  2, 10 },
	{ 12,  4, 14,  6 },
	{  3, 11,  1,  9 },
	{ 15,  7, 13,  5 },
};

PalettedUploadResult tryUploadPalettedAtDepth(int name, const DsiTexture& tex, int param,
	int quantShift, std::size_t& outColorCount, std::vector<std::uint16_t>& outPalette)
{
	const std::size_t pixelCount = static_cast<std::size_t>(tex.width) * tex.height;
	const std::uint8_t channelMask = static_cast<std::uint8_t>(~((1u << quantShift) - 1u) & 0x1Fu);
	// Size, in 8-bit channel units, of the step that quantShift will round
	// away -- the amount kBayer4x4's bias needs to cover so it can push a
	// pixel into either neighbouring palette level depending on position.
	const int ditherStep = quantShift > 0 ? (1 << (quantShift + 3)) : 0;

	// A fixed 32768-entry (64KB) table regardless of image size -- always the
	// same size, so a fresh std::vector here means a fresh malloc/free of the
	// same 64KB block every single call. tryUploadPaletted() above calls this
	// up to 5 times in a row (quantShift 0..4) for one texture load, and a
	// texture load itself happens repeatedly over a session (world entry/
	// exit, texture pack switch) -- real-hardware investigation this round
	// into why returning to the menu stays slow even after the SD-commit
	// fixes traced part of that cost to texture decode/upload work exactly
	// like this. Static and reused instead: std::fill() resets it to the
	// same -1 state a fresh vector would start at, without the allocator
	// round-trip. Not threaded (single ARM9 core, no concurrent texture
	// uploads), so a shared static is safe here.
#if defined(DSI_NTR_BUILD)
	// Plain DS: that static stayed allocated for the whole session (64 KB of a
	// 4 MB console, heap profile of log 8b287ddc). A temporary 8-bit table
	// instead (0 = not seen: index 0 is the transparent entry, never a colour).
	std::unique_ptr<std::uint8_t[]> colorToIndexMem(new (std::nothrow) std::uint8_t[32768]);
	if (!colorToIndexMem)
	{
		MC_LOG_WARN("dsi", "paletted upload: no 32 KB for the colour table, %dx%d id=%d\n", tex.width, tex.height, name);
		outColorCount = 0;
		return PalettedUploadResult::SpaceExhausted;
	}
	std::memset(colorToIndexMem.get(), 0, 32768);
	std::uint8_t* const colorToIndex = colorToIndexMem.get();
#else
	static std::vector<std::int16_t> s_dsiColorToIndex(32768, -1);
	std::fill(s_dsiColorToIndex.begin(), s_dsiColorToIndex.end(), -1);
	std::vector<std::int16_t> &colorToIndex = s_dsiColorToIndex;
#endif
	std::vector<std::uint16_t>& palette = outPalette;
	palette.clear();
	palette.reserve(256);
	palette.push_back(0); // Index 0's actual colour is irrelevant -- GL_TEXTURE_COLOR0_TRANSPARENT hides it.
	std::vector<std::uint8_t> indices(pixelCount);

	const DsiPixelCopy& src = tex.rgba;
	for (std::size_t i = 0; i < pixelCount; ++i)
	{
		if (!(src[i] & 0x8000u))
		{
			indices[i] = 0;
			continue;
		}

		std::uint8_t r8 = dsiExpand5(src[i] & 31u);
		std::uint8_t g8 = dsiExpand5((src[i] >> 5) & 31u);
		std::uint8_t b8 = dsiExpand5((src[i] >> 10) & 31u);
		if (ditherStep > 0)
		{
			const int x = static_cast<int>(i % static_cast<std::size_t>(tex.width));
			const int y = static_cast<int>(i / static_cast<std::size_t>(tex.width));
			const int bias = (kBayer4x4[y & 3][x & 3] * ditherStep) / 16;
			r8 = static_cast<std::uint8_t>(std::min(255, r8 + bias));
			g8 = static_cast<std::uint8_t>(std::min(255, g8 + bias));
			b8 = static_cast<std::uint8_t>(std::min(255, b8 + bias));
		}
		const std::uint8_t r = (r8 >> 3) & channelMask;
		const std::uint8_t g = (g8 >> 3) & channelMask;
		const std::uint8_t b = (b8 >> 3) & channelMask;
		const std::uint16_t color15 = static_cast<std::uint16_t>(r | (g << 5) | (b << 10));

#if defined(DSI_NTR_BUILD)
		std::uint8_t index = colorToIndex[color15];
		if (index == 0)
		{
			if (palette.size() >= 256)
			{
				outColorCount = palette.size();
				return PalettedUploadResult::ColorOverflow;
			}
			index = static_cast<std::uint8_t>(palette.size());
			colorToIndex[color15] = index;
			palette.push_back(color15);
		}
		indices[i] = index;
#else
		std::int16_t index = colorToIndex[color15];
		if (index < 0)
		{
			if (palette.size() >= 256)
			{
				outColorCount = palette.size();
				return PalettedUploadResult::ColorOverflow;
			}
			index = static_cast<std::int16_t>(palette.size());
			colorToIndex[color15] = index;
			palette.push_back(color15);
		}
		indices[i] = static_cast<std::uint8_t>(index);
#endif
	}

	glBindTexture(0, name);
	const int uploaded = glTexImage2D(0, 0, GL_RGB256, tex.width, tex.height, 0,
		param | GL_TEXTURE_COLOR0_TRANSPARENT, indices.data());
	outColorCount = palette.size();
	if (!uploaded)
		return PalettedUploadResult::SpaceExhausted;

	// Real-hardware investigation (still-open "no PNG has transparency" report,
	// after ruling out every upload/bind/draw-time GPU state this file
	// controls -- see the draw-time GFX_CONTROL/GFX_ALPHA_TEST diagnostic
	// above): this return value used to be discarded. libnds's own
	// glColorTableNtr() (videoGL.c) allocates from PALETTE VRAM -- banks E/F/G,
	// a separate and much smaller budget than the 512KB texture-IMAGE budget
	// (banks A-D) everything else in this file tracks -- and returns 0,
	// silently leaving NO palette bound to this texture (GFX_PAL_FORMAT left
	// at 0), if that separate budget is exhausted. Every other failure path
	// in this file already falls through to a fallback; this one was
	// reporting Success regardless, so a texture whose pixel DATA upload
	// worked but whose PALETTE upload silently failed would draw with no
	// colour lookup for any index -- including index 0, whose
	// GL_TEXTURE_COLOR0_TRANSPARENT "clear" behaviour this whole mechanism
	// depends on. Unlike the image-data VRAM above (SpaceExhausted, not
	// worth retrying at a smaller quantShift -- a coarser quantization does
	// not change that byte footprint), a coarser quantShift DOES shrink the
	// palette's own footprint here, so this reports ColorOverflow instead:
	// the same "retry at a coarser quantization" path already used when the
	// palette does not fit in 256 entries applies just as well when it does
	// not fit in palette VRAM. The warning below turns the next real-hardware
	// log into a direct answer instead of another guess.
	//
	// NOTE: this exact check was accidentally reverted by a later commit in
	// the same round that meant only to remove two unrelated diagnostics
	// (git history: added in one commit, silently dropped by the next one's
	// edit, restored here) -- keeping this note so that mistake is visible
	// in the code itself, not just buried in commit history.
	if (!glColorTableNtr(palette.size(), palette.data()))
	{
		MC_LOG_WARN("dsi", "paletted upload's colour table rejected: %dx%d, %u colours, palette VRAM (banks E/F/G) exhausted\n",
			tex.width, tex.height, (unsigned)palette.size());
		return PalettedUploadResult::ColorOverflow;
	}
#if defined(DSI_NTR_BUILD)
	// Letters come out black on the plain DS (reports since the first NTR build): what the
	// font's own palette holds and what the first opaque source pixel was, once per texture.
	if (palette.size() <= 4)
	{
		std::uint16_t firstOpaque = 0;
		for (std::size_t i = 0; i < pixelCount; ++i)
			if (tex.rgba[i] & 0x8000u)
			{
				firstOpaque = tex.rgba[i];
				break;
			}
		MC_LOG_DEBUG("dsi", "small palette id=%d %dx%d: %u entries [%04x %04x %04x] first opaque source pixel %04x\n", name, tex.width,
			tex.height, (unsigned)palette.size(), (unsigned)palette[0], (unsigned)(palette.size() > 1 ? palette[1] : 0u),
			(unsigned)(palette.size() > 2 ? palette[2] : 0u), (unsigned)firstOpaque);
	}
#endif
	return PalettedUploadResult::Success;
}

// Nearest existing palette entry by RGB555 channel distance -- used once
// tex.stablePalette is full (256 entries) and a patch introduces a colour
// that genuinely is not in it yet. Never returns index 0 (the reserved
// transparent slot): an opaque pixel landing there would render as a hole
// in the texture regardless of what colour index 0 actually stores, since
// GL_TEXTURE_COLOR0_TRANSPARENT hides it unconditionally.
int nearestPaletteIndex(const std::vector<std::uint16_t>& palette, std::uint16_t color15)
{
	if (palette.size() <= 1)
		return 0; // No real colour to match against yet; only reachable for a texture that was 100% transparent until now.

	const int r = color15 & 0x1F;
	const int g = (color15 >> 5) & 0x1F;
	const int b = (color15 >> 10) & 0x1F;
	int bestIndex = 1;
	int bestDist = INT_MAX;
	for (std::size_t i = 1; i < palette.size(); ++i)
	{
		const int pr = palette[i] & 0x1F;
		const int pg = (palette[i] >> 5) & 0x1F;
		const int pb = (palette[i] >> 10) & 0x1F;
		const int dr = r - pr, dg = g - pg, db = b - pb;
		const int dist = dr * dr + dg * dg + db * db;
		if (dist < bestDist)
		{
			bestDist = dist;
			bestIndex = static_cast<int>(i);
		}
	}
	return bestIndex;
}

// Patches indices against tex.stablePalette/tex.stableQuantShift as they
// stand -- established once by a full-image upload (see tryUploadPaletted
// below) -- instead of rebuilding the palette from this call's pixels.
//
// Real-hardware evidence this fixes: glTexImageNtr2D() has no partial
// upload (see the DsiTexture struct comment above), so every animated-tile
// sub-image patch (lava/water/fire flicker, leaf/water colormap tinting,
// any TextureFX still enabled) used to re-run the FULL establishing scan
// below on the *entire* 256x256 atlas, every single time. That scan is
// scan-order-greedy: whichever pixel reaches a given quantized colour
// bucket first wins that palette slot's stored value, and with dithering
// (kBayer4x4 above) that winning value depends on the pixel's (x, y)
// position too. So a one-tile patch changing what the scan sees first could
// silently reassign the stored colour of a palette slot shared by
// thousands of unrelated pixels elsewhere on the atlas -- e.g. a tree tile
// nowhere near the animated tile -- every time that patch ran. That matches
// a real-hardware report of tree textures visibly cycling between colours
// and textures flickering white for a frame: not a random glitch, the
// palette for the whole atlas was being non-deterministically re-derived
// on every dynamic-tile update. Keeping the palette stable once established
// removes both the per-patch full-atlas rescan (a real CPU cost paid on
// every dynamic tile update) and the colour instability in one change.
bool tryUploadWithStablePalette(int name, DsiTexture& tex, int param)
{
	const std::size_t pixelCount = static_cast<std::size_t>(tex.width) * tex.height;
	const int quantShift = tex.stableQuantShift;
	const std::uint8_t channelMask = static_cast<std::uint8_t>(~((1u << quantShift) - 1u) & 0x1Fu);
	const int ditherStep = quantShift > 0 ? (1 << (quantShift + 3)) : 0;

#if defined(DSI_NTR_BUILD)
	// Plain DS: 8-bit (32 KB, not 64), 0 = not mapped yet, and not thrown for.
	std::unique_ptr<std::uint8_t[]> colorToIndexMem(new (std::nothrow) std::uint8_t[32768]);
	if (!colorToIndexMem)
		return false;
	std::memset(colorToIndexMem.get(), 0, 32768);
	std::uint8_t* const colorToIndex = colorToIndexMem.get();
	for (std::size_t i = 1; i < tex.stablePalette.size(); ++i)
		colorToIndex[tex.stablePalette[i]] = static_cast<std::uint8_t>(i);
#else
	std::vector<std::int16_t> colorToIndex(32768, -1);
	for (std::size_t i = 0; i < tex.stablePalette.size(); ++i)
		colorToIndex[tex.stablePalette[i]] = static_cast<std::int16_t>(i);
#endif

	std::vector<std::uint8_t> indices(pixelCount);
	const DsiPixelCopy& src = tex.rgba;
	for (std::size_t i = 0; i < pixelCount; ++i)
	{
		if (!(src[i] & 0x8000u))
		{
			indices[i] = 0;
			continue;
		}

		std::uint8_t r8 = dsiExpand5(src[i] & 31u);
		std::uint8_t g8 = dsiExpand5((src[i] >> 5) & 31u);
		std::uint8_t b8 = dsiExpand5((src[i] >> 10) & 31u);
		if (ditherStep > 0)
		{
			const int x = static_cast<int>(i % static_cast<std::size_t>(tex.width));
			const int y = static_cast<int>(i / static_cast<std::size_t>(tex.width));
			const int bias = (kBayer4x4[y & 3][x & 3] * ditherStep) / 16;
			r8 = static_cast<std::uint8_t>(std::min(255, r8 + bias));
			g8 = static_cast<std::uint8_t>(std::min(255, g8 + bias));
			b8 = static_cast<std::uint8_t>(std::min(255, b8 + bias));
		}
		const std::uint8_t r = (r8 >> 3) & channelMask;
		const std::uint8_t g = (g8 >> 3) & channelMask;
		const std::uint8_t b = (b8 >> 3) & channelMask;
		const std::uint16_t color15 = static_cast<std::uint16_t>(r | (g << 5) | (b << 10));

#if defined(DSI_NTR_BUILD)
		int index = colorToIndex[color15];
		if (index == 0)
#else
		std::int16_t index = colorToIndex[color15];
		if (index < 0)
#endif
		{
			if (tex.stablePalette.size() < 256)
			{
				index = static_cast<std::int16_t>(tex.stablePalette.size());
				colorToIndex[color15] = index;
				tex.stablePalette.push_back(color15);
			}
			else
			{
				index = static_cast<std::int16_t>(nearestPaletteIndex(tex.stablePalette, color15));
			}
		}
		indices[i] = static_cast<std::uint8_t>(index);
	}

	glBindTexture(0, name);
	const int uploaded = glTexImage2D(0, 0, GL_RGB256, tex.width, tex.height, 0,
		param | GL_TEXTURE_COLOR0_TRANSPARENT, indices.data());
	if (!uploaded)
		return false;

	// See tryUploadPalettedAtDepth()'s identical check (and its note on this
	// exact fix having been accidentally reverted once already) for why this
	// return value matters: glColorTableNtr() can silently fail (palette
	// VRAM, banks E/F/G, exhausted) while leaving the texture's pixel DATA
	// upload above looking successful, previously reported as success
	// regardless.
	if (!glColorTableNtr(tex.stablePalette.size(), tex.stablePalette.data()))
	{
		MC_LOG_WARN("dsi", "stable-palette re-upload's colour table rejected: %dx%d, %u colours, palette VRAM (banks E/F/G) exhausted\n",
			tex.width, tex.height, (unsigned)tex.stablePalette.size());
		return false;
	}
	return true;
}

// The palette index a patched texel maps to. DSi: nearestLut (32 KB a texture, every
// colour memoized). Plain DS: a 1024-entry direct-mapped memo instead (an animated tile
// uses few colours); a miss looks for the exact entry, then a free slot, then the nearest.
// `mirror` also appends a new colour to rgba.palette (the quantized copy's palette).
static std::uint8_t medianCutResolve(DsiTexture& tex, std::uint16_t color, bool mirror)
{
	const bool memoMode = tex.nearestLut.size() != 32768;
	unsigned slot = 0;
	if (memoMode)
	{
		if (tex.nearestMemo.size() != 1024)
			tex.nearestMemo.assign(1024, 0);
		slot = (static_cast<unsigned>(color) * 2654435761u) >> 22;
		const std::uint32_t e = tex.nearestMemo[slot];
		if ((e & 0x80000000u) && ((e >> 8) & 0x7fffu) == color)
			return static_cast<std::uint8_t>(e & 0xffu);
	}
	else
	{
		const std::uint8_t known = tex.nearestLut[color];
		if (known != 0)
			return known;
	}
	std::uint8_t index = 0;
	if (memoMode)
	{
		for (std::size_t i = 1; i < tex.stablePalette.size(); ++i)
			if (tex.stablePalette[i] == color)
			{
				index = static_cast<std::uint8_t>(i);
				break;
			}
	}
	if (index == 0)
	{
		if (tex.stablePalette.size() < 256)
		{
			index = static_cast<std::uint8_t>(tex.stablePalette.size());
			tex.stablePalette.push_back(color); // a free slot: exact
			if (mirror)
				tex.rgba.palette.push_back(static_cast<std::uint16_t>(color | 0x8000u));
		}
		else
			index = static_cast<std::uint8_t>(nearestPaletteIndex(tex.stablePalette, color));
	}
	if (memoMode)
		tex.nearestMemo[slot] = 0x80000000u | (static_cast<std::uint32_t>(color) << 8) | index;
	else
		tex.nearestLut[color] = index;
	return index;
}

// Median-cut palette for the full-size terrain atlas (see
// DsiTexture::medianCutPalette). Index 0 is the reserved transparent entry
// (GL_TEXTURE_COLOR0_TRANSPARENT), so there are 255 real colours.
//
// A full (re)load counts the atlas's distinct RGB555 colours; if they fit in
// 255 the palette is exact, otherwise boxes of the colour space are split at
// the weighted median of their widest channel until there are 255, and each
// box becomes its weighted mean. Every colour present maps to its own box, so
// building the index image needs no nearest-colour search. A patch (an
// animated tile: water, lava, fire, portal) re-maps only its rectangle: a
// colour not seen before is matched against the palette once and memoized in
// nearestLut, so the steady state of an animation costs table lookups, and the
// whole 64KB index image is re-uploaded (the DS cannot upload a rectangle).
bool tryUploadMedianCut(int name, DsiTexture& tex, int param, bool forceRebuild)
{
	const int width = tex.width;
	const int height = tex.height;
	const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
	const DsiPixelCopy& src = tex.rgba;
	auto color15At = [&](std::size_t i) -> std::uint16_t
	{
		return static_cast<std::uint16_t>(src[i] & 0x7fffu);
	};

	const std::size_t indexImageSize = tex.quantizedCopy ? tex.rgba.index.size() : tex.indexCache.size();
	const bool rebuild = forceRebuild || tex.stablePalette.empty() || indexImageSize != pixelCount;
	if (rebuild)
	{
		std::vector<std::uint16_t> counts(32768, 0);
		for (std::size_t i = 0; i < pixelCount; ++i)
		{
			if (!(src[i] & 0x8000u))
				continue;
			std::uint16_t& n = counts[color15At(i)];
			if (n != 0xFFFF)
				++n;
		}
		struct Entry { std::uint16_t color; std::uint32_t count; };
		std::vector<Entry> entries;
		for (std::uint32_t c = 0; c < 32768; ++c)
			if (counts[c] != 0)
				entries.push_back(Entry{static_cast<std::uint16_t>(c), counts[c]});
		counts.clear();
		counts.shrink_to_fit();

#if defined(DSI_NTR_BUILD)
		std::vector<std::uint8_t> nearestLutLocal(32768, 0); // freed after the index image is built
		std::vector<std::uint8_t>& lut = nearestLutLocal;
		tex.nearestLut.clear();
		std::vector<std::uint8_t>().swap(tex.nearestLut);
		tex.nearestMemo.clear();
#else
		tex.nearestLut.assign(32768, 0);
		std::vector<std::uint8_t>& lut = tex.nearestLut;
#endif
		std::vector<std::uint16_t> palette;
		palette.push_back(0);
		if (entries.size() <= 255)
		{
			for (const Entry& e : entries)
			{
				lut[e.color] = static_cast<std::uint8_t>(palette.size());
				palette.push_back(e.color);
			}
		}
		else
		{
			struct Box { std::size_t begin, end; };
			std::vector<Box> boxes;
			boxes.push_back(Box{0, entries.size()});
			auto channel = [](std::uint16_t c, int ch) -> int { return (c >> (5 * ch)) & 31; };
			while (boxes.size() < 255)
			{
				// Split the box with the widest channel range times its weight.
				int bestBox = -1;
				std::uint64_t bestScore = 0;
				int bestChannel = 0;
				for (std::size_t b = 0; b < boxes.size(); ++b)
				{
					if (boxes[b].end - boxes[b].begin < 2)
						continue;
					int lo[3] = {31, 31, 31}, hi[3] = {0, 0, 0};
					std::uint64_t weight = 0;
					for (std::size_t k = boxes[b].begin; k < boxes[b].end; ++k)
					{
						weight += entries[k].count;
						for (int ch = 0; ch < 3; ++ch)
						{
							const int v = channel(entries[k].color, ch);
							if (v < lo[ch]) lo[ch] = v;
							if (v > hi[ch]) hi[ch] = v;
						}
					}
					for (int ch = 0; ch < 3; ++ch)
					{
						const std::uint64_t score = static_cast<std::uint64_t>(hi[ch] - lo[ch]) * (weight + 64);
						if (score > bestScore)
						{
							bestScore = score;
							bestBox = static_cast<int>(b);
							bestChannel = ch;
						}
					}
				}
				if (bestBox < 0)
					break;
				Box box = boxes[static_cast<std::size_t>(bestBox)];
				std::sort(entries.begin() + box.begin, entries.begin() + box.end,
					[&](const Entry& a, const Entry& b) { return channel(a.color, bestChannel) < channel(b.color, bestChannel); });
				std::uint64_t total = 0;
				for (std::size_t k = box.begin; k < box.end; ++k)
					total += entries[k].count;
				std::uint64_t run = 0;
				std::size_t cut = box.begin + 1;
				for (std::size_t k = box.begin; k + 1 < box.end; ++k)
				{
					run += entries[k].count;
					cut = k + 1;
					if (run * 2 >= total)
						break;
				}
				boxes[static_cast<std::size_t>(bestBox)] = Box{box.begin, cut};
				boxes.push_back(Box{cut, box.end});
			}
			for (const Box& box : boxes)
			{
				std::uint64_t total = 0, sum[3] = {0, 0, 0};
				for (std::size_t k = box.begin; k < box.end; ++k)
				{
					total += entries[k].count;
					for (int ch = 0; ch < 3; ++ch)
						sum[ch] += static_cast<std::uint64_t>(channel(entries[k].color, ch)) * entries[k].count;
				}
				const std::uint8_t index = static_cast<std::uint8_t>(palette.size());
				std::uint16_t mean = 0;
				for (int ch = 0; ch < 3; ++ch)
					mean = static_cast<std::uint16_t>(mean | (((sum[ch] + total / 2) / total) << (5 * ch)));
				palette.push_back(mean);
				for (std::size_t k = box.begin; k < box.end; ++k)
					lut[entries[k].color] = index;
			}
		}
		tex.stablePalette = std::move(palette);
		tex.stableQuantShift = 0; // exact entries/nearest mapping; see dsiAtlasPaletteIndex()
		tex.indexCache.assign(pixelCount, 0);
		for (std::size_t i = 0; i < pixelCount; ++i)
			if ((src[i] & 0x8000u))
				tex.indexCache[i] = lut[color15At(i)];
		MC_LOG_INFO("dsi", "median-cut palette: %dx%d, %u colours -> %u entries, id=%d\n",
			width, height, (unsigned)entries.size(), (unsigned)tex.stablePalette.size(), name);
	}
	else if (!tex.quantizedCopy && tex.dirtyX0 <= tex.dirtyX1 && tex.dirtyY0 <= tex.dirtyY1)
	{
		for (int y = tex.dirtyY0; y <= tex.dirtyY1 && y < height; ++y)
		{
			for (int x = tex.dirtyX0; x <= tex.dirtyX1 && x < width; ++x)
			{
				const std::size_t i = static_cast<std::size_t>(y) * width + x;
				if (!(src[i] & 0x8000u))
				{
					tex.indexCache[i] = 0;
					continue;
				}
				const std::uint8_t index = medianCutResolve(tex, color15At(i), false);
				tex.indexCache[i] = index;
			}
		}
	}
	tex.dirtyX0 = 1; tex.dirtyY0 = 1; tex.dirtyX1 = 0; tex.dirtyY1 = 0;
	if (!tex.quantizedCopy || rebuild)
	{
		// The source colours are not read again: the CPU copy becomes the
		// index image itself (see DsiTexture::quantizedCopy).
		tex.rgba.argb.clear();
		DsiArgbVector().swap(tex.rgba.argb);
		tex.rgba.index.swap(tex.indexCache);
		std::vector<std::uint8_t>().swap(tex.indexCache);
		tex.rgba.palette.assign(tex.stablePalette.size(), 0);
		for (std::size_t p = 1; p < tex.stablePalette.size(); ++p)
			tex.rgba.palette[p] = static_cast<std::uint16_t>(tex.stablePalette[p] | 0x8000u);
		tex.quantizedCopy = true;
	}

	glBindTexture(0, name);
	const int uploaded = glTexImage2D(0, 0, GL_RGB256, width, height, 0,
		param | GL_TEXTURE_COLOR0_TRANSPARENT, tex.rgba.index.data());
	if (!uploaded)
	{
		MC_LOG_WARN("dsi", "median-cut texture rejected: %dx%d, GPU out of texture VRAM space, id=%d\n", width, height, name);
		return false;
	}
	if (!glColorTableNtr(tex.stablePalette.size(), tex.stablePalette.data()))
	{
		MC_LOG_WARN("dsi", "median-cut texture's colour table rejected: %dx%d, %u colours, id=%d\n",
			width, height, (unsigned)tex.stablePalette.size(), name);
		return false;
	}
	return true;
}

// Diagnostic for the VRAM-exhaustion investigation confirmed items.png/
// inventory.png specifically overflow the exact-colour palette (256x256,
// thousands of distinct anti-aliased shades across a large item atlas) --
// that is what forced them onto the costlier GL_RGBA path, which then did
// not fit in whatever VRAM remained ("texture VRAM must be full"). Retrying
// at coarser quantization keeps them on the cheap 1 byte/pixel path instead:
// visibly flatter shading on that one texture, but a real, legible item
// icon instead of the checkerboard placeholder real hardware was showing
// before this. Bounded to 5 attempts (shift 0..4); shift 4 always fits (at
// most 8 colours), so this cannot fail here -- SpaceExhausted is the only
// early exit, since a coarser quantization does not change the byte
// footprint (still 1 byte/pixel regardless of how many of the 256 slots are
// used), only whether the colour count fits, so retrying after a genuine
// GPU-out-of-space rejection would just fail again identically.
//
// forceRebuild is true only for a genuine full-image (re)load
// (renderTextureImageRgba -- texture pack switch, first load, ...): that
// always re-establishes tex.stablePalette from scratch, since it may be
// wholly different content now. A sub-image patch (renderTextureSubImageRgba)
// passes false and reuses whatever was already established -- see
// tryUploadWithStablePalette above for why.
static bool tryUploadPalettedImpl(int name, DsiTexture& tex, int param, bool forceRebuild);

// Plain DS: the colour tables of a paletted upload are 32-64 KB taken at
// once; with the heap fragmented (log c14522e4: 153 KB free, 40 KB the
// largest block) one of them threw std::bad_alloc and the game ended in
// terminate(). The upload fails instead (it is retried like any refused one).
bool tryUploadPaletted(int name, DsiTexture& tex, int param, bool forceRebuild)
{
#if defined(DSI_NTR_BUILD)
	try
	{
		return tryUploadPalettedImpl(name, tex, param, forceRebuild);
	}
	catch (const std::bad_alloc &)
	{
		MC_LOG_WARN("dsi", "paletted upload: out of memory for its tables, %dx%d id=%d\n", tex.width, tex.height, name);
		return false;
	}
#else
	return tryUploadPalettedImpl(name, tex, param, forceRebuild);
#endif
}

static bool tryUploadPalettedImpl(int name, DsiTexture& tex, int param, bool forceRebuild)
{
	if (tex.medianCutPalette)
		return tryUploadMedianCut(name, tex, param, forceRebuild);
	if (!forceRebuild && tex.stableQuantShift >= 0)
		return tryUploadWithStablePalette(name, tex, param);

	tex.stablePalette.clear();
	tex.stableQuantShift = -1;
#if defined(DSI_NTR_BUILD)
	// Plain DS: a big texture starts at half the colour levels per channel, so
	// it fits 255 colours (the 8-bit copy: half the bytes of the 16-bit one) and
	// the heap, not just VRAM, gets the saving. Smaller textures keep full colour.
	const int firstShift = tex.width * tex.height >= 128 * 128 ? 1 : 0;
#else
	const int firstShift = 0;
#endif
	for (int quantShift = firstShift; quantShift <= 4; ++quantShift)
	{
		std::size_t colorCount = 0;
		std::vector<std::uint16_t> palette;
		const PalettedUploadResult result = tryUploadPalettedAtDepth(name, tex, param, quantShift, colorCount, palette);
		if (result == PalettedUploadResult::Success)
		{
			// Info, not Warning: this is the retry loop working as designed
			// (see this function's header comment -- bounded, self-resolving,
			// shift 4 always fits), not a failure. A Warning/Error always
			// forces Log.cpp's writeFile() to fclose()+fopen() the SD-card
			// log file immediately, regardless of MC_LOG_COMMIT_EVERY; real
			// hardware showed a texture that needed a few retries here
			// costing several of those forced commits back to back during
			// world load, measured as multi-second frame/tick spikes with
			// no named tick/render phase accounting for the time (it was
			// spent in the SD filesystem, not in game logic). Genuine
			// failures below (actually out of VRAM/palette space) keep
			// Warning, since those are rare and worth the immediate commit.
			if (quantShift > 0)
				MC_LOG_INFO("dsi", "paletted upload used colour quantization (shift=%d, %u colours) to fit: %dx%d id=%d\n",
					quantShift, (unsigned)colorCount, tex.width, tex.height, name);
			tex.stablePalette = std::move(palette);
			tex.stableQuantShift = quantShift;
			return true;
		}
		if (result == PalettedUploadResult::SpaceExhausted)
		{
			MC_LOG_INFO("dsi", "paletted upload rejected: %dx%d, %u colours, GPU out of texture VRAM space, id=%d\n",
				tex.width, tex.height, (unsigned)colorCount, name);
			return false;
		}
		// Info, not Warning -- see the Success branch's comment above: this
		// is one expected step of a bounded, self-resolving retry, not a
		// failure worth forcing an immediate SD-card log commit for.
		MC_LOG_INFO("dsi", "palette overflow at shift=%d: %dx%d texture exceeds 255 distinct opaque colours id=%d%s\n",
			quantShift, tex.width, tex.height, name, quantShift < 4 ? "; retrying with coarser colour quantization" : "");
	}
	return false; // Unreachable in practice: shift 4 always fits (at most 8 colours).
}

// Returns whether the DS GPU actually accepted this texture. glTexImage2D()
// (really glTexImageNtr2D(), see nds/arm9/videoGL.h) requires each dimension
// to be an EXACT power of two from 8 to 1024 and returns 0 -- uploading
// nothing -- for anything else (also on VRAM exhaustion). That return value
// used to be discarded here, so a real-hardware asset with, say, a
// non-power-of-two panorama.png silently uploaded nothing while every CPU-
// side book-keeping struct (DsiTexture::allocated, renderTextureIsValid())
// still reported success: the polygon still drew, just textureless, at
// whatever flat vertex colour the caller set -- solid white for
// LegacyPanorama.cpp's renderColor4f(1,1,1,1). Checking it here lets
// renderTextureImageRgba() report the failure truthfully, so RenderEngine.cpp's
// existing missing-texture fallback (the black/white checkerboard,
// createMissingTexture()) actually engages the way it already does for a
// texture that fails to *decode* -- a recognisable placeholder instead of an
// invisible, silent failure.
bool uploadTexture(int name, DsiTexture& tex, bool forceRebuildPalette)
{
	if (tex.width <= 0 || tex.height <= 0 || tex.rgba.empty())
		return false;

	int param = 0;
	if (!tex.clamp)
		param |= GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;

	if (!tex.forceHighPrecision && tryUploadPaletted(name, tex, param, forceRebuildPalette))
	{
		// libnds's glTexParameter() keeps only bits 16-28 of the texture's format
		// word and ORs `param` in -- it CLEARS bit 29, GL_TEXTURE_COLOR0_TRANSPARENT,
		// that the upload just set. Without it palette index 0 is an ordinary
		// (black) colour: every transparent texel of a paletted texture drew as an
		// opaque black box. That is the long-standing "paletted transparency does
		// not work on this hardware" that sent cursor.png, the logos and the font
		// to RGBA, and what made the terrain atlas's grass, saplings and flowers
		// black once it became paletted (log 9ff292e1).
		glTexParameter(0, param | GL_TEXTURE_COLOR0_TRANSPARENT);
		tex.paletted = true;
		return true;
	}


	glBindTexture(0, name);
	std::vector<std::uint16_t> expanded; // only for a compact copy
	const int uploaded = glTexImage2D(0, 0, GL_RGBA, tex.width, tex.height, 0, param,
		const_cast<std::uint16_t*>(tex.rgba.argbFor(expanded)));
	if (uploaded)
	{
		glTexParameter(0, param); // wrap bits already set above; kept for parity with callers that only touch params later
		tex.paletted = false;
		return true;
	}

	// Real-hardware regression this fixes: forceHighPrecision (terrain.png/
	// gui/items.png, see the DsiTexture field comment) used to mean "GL_RGBA
	// or nothing" -- fine for terrain.png, which fits, but gui/items.png
	// loads AFTER terrain.png/gui.png/font/mob skins are already resident,
	// and its own 128KB GL_RGBA request routinely lost that race by a few
	// KB ("~392KB/512KB already resident" in one real log). With no
	// fallback, that took down EVERY item icon at once -- the whole atlas
	// fell back to RenderEngine.cpp's checkerboard placeholder, which is
	// what real hardware reported as "leather and raw beef are solid white"
	// and "no item has transparency" (the checkerboard has neither the
	// right colours nor real alpha). Retrying at the paletted path here
	// costs the same quantization quality items.png already had before
	// forceHighPrecision existed -- worse than a guaranteed-fit RGBA
	// upload, but a real, recognisable, correctly-transparent icon beats a
	// checkerboard placeholder for the whole atlas.
	//
	// Diagnostic added on request: a real-hardware log (predating this repo's
	// vram= tracking, see Minecraft.cpp's memtrend line) showed a 256x256
	// texture -- almost certainly terrain.png, the only forceHighPrecision
	// atlas that size touched this early in a session -- landing on this
	// exact fallback and needing shift=3 (61 colours total) to fit its
	// palette, right at the start of gameplay. 61 colours spread across the
	// whole block atlas would show as flat, undetailed textures -- possibly
	// THE "blocks have their colour but no texture detail" report this is
	// chasing, not yet confirmed because that log predates dsiTotalTextureVramBytes()
	// being wired into the memtrend line. This makes the next log say so
	// directly: how full the 512KB texture-image budget was at the exact
	// moment terrain.png's real-quality RGBA upload lost the room it needed.
	MC_LOG_INFO("dsi", "high-precision upload failed for %dx%d, falling back to paletted; vram=%u/512KB\n",
		tex.width, tex.height, (unsigned)(dsiTotalTextureVramBytes() / 1024u));

	if (tryUploadPaletted(name, tex, param, forceRebuildPalette))
	{
		glTexParameter(0, param | GL_TEXTURE_COLOR0_TRANSPARENT); // see the first call above
		tex.paletted = true;
		return true;
	}

	tex.paletted = false;
	return false;
}

// -----------------------------------------------------------------------------
// Lightmap-as-vertex-colour -- ASSUMED UV convention.
// -----------------------------------------------------------------------------
// The DS 3D engine has exactly one texture unit -- no multitexture combiner
// stage -- unlike the Wii's GX (see RenderAPI_GX_WII.cpp, which uses real
// hardware multitexturing for this same lightmap). PS2's GS does have one but
// this backend takes the other approach PS2 could have taken too: bake the
// lightmap into the per-vertex colour instead. Minecraft's standard shading
// mode is POLY_MODULATION (texture x vertex colour, the libnds default), so
// setting the vertex colour to the looked-up lightmap colour right before each
// vertex achieves the same on-screen result as sampling a second texture and
// multiplying, at the cost of losing hardware bilinear filtering across
// lightmap texel boundaries (a soft lighting gradient becomes bands instead) --
// a real, visible quality loss worth revisiting once this can be seen running.
//
// OpenGlHelper::setLightmapTextureCoords() forwards normalized OpenGL texture
// coordinates (u, v in [0, 1]) exactly as the caller computed them for a real
// GL texture sampler; renderSetLightmapColors() is handed that same texture's
// full pixel data (count entries). This assumes the standard row-major square
// layout a 2D texture lookup implies -- index = round(v * (side-1)) * side +
// round(u * (side-1)), side = sqrt(count) -- rather than tracing the exact
// lightmap texture's dimensions through Minecraft.cpp/EntityRenderer.cpp,
// which is the first thing to check if lighting looks wrong (banded/blocky is
// expected and is the filtering loss above; discontinuous/scrambled would mean
// this indexing assumption is wrong).
std::vector<std::uint32_t> g_lightmapColors; // RGBA8, one std::uint32_t per texel
int g_lightmapUnit = -1; // OpenGL's GL_TEXTURE1_ARB-style enum for the lightmap unit, once seen
// sqrt(g_lightmapColors.size()), cached by renderSetLightmapColors() below --
// see lightmapColorAt()'s own comment for why this must not be recomputed
// there. 0 means "not a perfect square" (lightmapColorAt() no-ops on that),
// matching the old inline check's behaviour.
int g_lightmapSide = 0;
// Bumped by every renderSetLightmapColors(), so a value derived from the
// table (dsiCompiledVertexColor()'s memo) knows when it went stale.
unsigned int g_lightmapGeneration = 0;

// Looks up the baked lightmap colour at (u, v) without touching GL state.
// Split out of applyLightmapColorAt() so a caller that ALSO has a per-vertex
// tint colour (see drawInterleavedMesh's hasBrightness+hasColor combine
// below) can multiply the two together before the one glColor call this
// hardware's single texture unit gets, instead of one silently overwriting
// the other. Returns false (leaving r8/g8/b8 untouched) exactly when there is
// no lightmap data to look up, same condition applyLightmapColorAt used to
// silently no-op on.
//
// Real-hardware performance concern raised this round, and correct: this now
// runs once per vertex on every lit/tinted mesh drawn, every frame (it used
// to no-op on the very first line, back when g_lightmapColors was never
// populated on DSi at all -- see renderSetLightmapColors()'s own history).
// The integer sqrt used to be recomputed HERE, per vertex -- up to 16
// iterations of multiply-and-compare on an FPU-less ARM9, thousands of times
// a frame for a chunk-heavy scene, for a value (g_lightmapColors' size,
// always exactly 256) that never changes between one call and the next.
// Hoisted into g_lightmapSide, computed once per frame in
// renderSetLightmapColors() below instead of once per vertex here.
bool lightmapColorAt(float u, float v, std::uint8_t& r8, std::uint8_t& g8, std::uint8_t& b8)
{
	if (g_lightmapColors.empty() || g_lightmapSide <= 0)
		return false;

	const int sqrtSide = g_lightmapSide;

	auto clampIndex = [](float value, int maxIndex) -> int
	{
		if (value < 0.0f) value = 0.0f;
		if (value > 1.0f) value = 1.0f;
		const int result = static_cast<int>(value * (maxIndex) + 0.5f);
		return result < 0 ? 0 : (result > maxIndex ? maxIndex : result);
	};

	const int col = clampIndex(u, sqrtSide - 1);
	const int row = clampIndex(v, sqrtSide - 1);
	const std::uint32_t packed = g_lightmapColors[static_cast<std::size_t>(row) * sqrtSide + col];

	// 0xAARRGGBB, as EntityRenderer::updateLightmap() packs it (red and blue
	// were read swapped: torch light came out blue).
	r8 = static_cast<std::uint8_t>((packed >> 16) & 0xFF);
	g8 = static_cast<std::uint8_t>((packed >> 8) & 0xFF);
	b8 = static_cast<std::uint8_t>((packed >> 0) & 0xFF);
	return true;
}

void applyLightmapColorAt(float u, float v)
{
	std::uint8_t r8, g8, b8;
	if (!lightmapColorAt(u, v, r8, g8, b8))
		return;
	// glColor3b() takes the same 0-255 bytes lightmapColorAt() already
	// produced -- glColor3f() would mean dividing each by 255.0f here only
	// for libnds to multiply by 255 again internally to get back to the byte
	// it started from, and float division has no hardware support on this
	// ARM9 (arm946e-s+nofp): a software-float call per channel, per vertex,
	// on what was already an exact integer.
	glColor3b(r8, g8, b8);
}

// -----------------------------------------------------------------------------
// Fog. The DS fog is a 32-entry density lookup table (GFX_FOG_TABLE[0..31],
// via glFogShift()/glFogOffset()/glFogDensity()) indexed by *window-space*
// depth -- the same non-linear value the Z-buffer itself stores, since this
// project never enables W-buffering (glFlush() is always called with mode 0;
// see glFrustumf32()'s matrix in libnds for the standard OpenGL hyperbolic
// depth encoding that follows from that: ndcZ(d) = (f+n)/(f-n) - 2fn/((f-n)*d)
// for eye-distance d, near n, far f). GL's own parametric density/start/end
// is only Minecraft's side of the API; renderFogf()/renderFrustum() just
// record the latest values, and dsiApplyFogTableIfDirty() (called once both
// are known for the frame) rebuilds the table: for each of the 32 entries it
// inverts that entry's window depth back to an eye-distance and places it
// linearly between fogStart (density 0) and fogEnd (density 127), so the
// *visible* falloff matches Minecraft's own linear eye-distance fog model
// despite the table being indexed by a non-linear depth.
//
// This is a first-pass calculation, not an empirically-tuned one -- even
// BlocksDS's own fog example (examples/graphics_3d/fog) treats shift/offset/
// density as sliders to tune by eye rather than deriving them, and the
// fogStart..fogEnd span lands within roughly the last 1% of the 0-0x7FFF
// window-depth range on this project's near/far planes (a consequence of the
// hyperbolic encoding compressing distant depth), so small errors here move
// shift by a step. Expect a real-hardware visual pass to confirm placement.
// Exp/Exp2 fog (underwater, lava, the cloud layer) only ever sets Density,
// never Start/End, so those modes keep replaying whichever table a prior
// Linear setupFog() call last built rather than modelling true exp falloff.
float g_fogDensity = 1.0f;
float g_fogStart = 0.0f;
float g_fogEnd = 1.0f;
float g_fogFrustumNear = 0.0f;
float g_fogFrustumFar = 0.0f;
bool g_fogTableDirty = false;
float g_fogTableAppliedStart = -1.0f;
float g_fogTableAppliedEnd = -1.0f;
float g_fogTableAppliedNear = -1.0f;
float g_fogTableAppliedFar = -1.0f;

// Inverse of glFrustumf32()'s depth encoding: maps a window-space depth
// value (what the fog table/Z-buffer store, [0, GL_MAX_DEPTH]) back to the
// eye-space distance it represents under the given near/far planes.
float dsiWindowDepthToEyeDistance(float windowDepth, float near, float far)
{
	const float ndcZ = (windowDepth / 16383.5f) - 1.0f; // [0,0x7FFF] -> [-1,1]
	const float denom = (far - near) * (((far + near) / (far - near)) - ndcZ);
	if (denom <= 0.0001f)
		return far;
	return (2.0f * far * near) / denom;
}

// Forward direction of the same mapping: eye-space distance -> window depth.
float dsiEyeDistanceToWindowDepth(float distance, float near, float far)
{
	if (distance < near)
		distance = near;
	const float ndcZ = ((far + near) / (far - near)) - (2.0f * far * near) / ((far - near) * distance);
	float windowDepth = (ndcZ + 1.0f) * 16383.5f;
	if (windowDepth < 0.0f)
		windowDepth = 0.0f;
	if (windowDepth > (float)GL_MAX_DEPTH)
		windowDepth = (float)GL_MAX_DEPTH;
	return windowDepth;
}

// Rebuilds GFX_FOG_TABLE from g_fogStart/g_fogEnd whenever they (or the
// current frame's frustum) actually changed since the last call -- not
// every frame, so this costs nothing on the vast majority of frames where
// fog hasn't moved. See the fog comment block above for the approach.
void dsiApplyFogTableIfDirty()
{
	if (!g_fogTableDirty)
		return;
	// Frustum not established yet this frame (renderFrustum() hasn't run) --
	// wait for it rather than dividing by a degenerate near==far.
	if (g_fogFrustumNear <= 0.0f || g_fogFrustumFar <= g_fogFrustumNear)
		return;

	if (g_fogTableAppliedStart == g_fogStart && g_fogTableAppliedEnd == g_fogEnd &&
	    g_fogTableAppliedNear == g_fogFrustumNear && g_fogTableAppliedFar == g_fogFrustumFar)
	{
		g_fogTableDirty = false;
		return;
	}

	const float windowStart = dsiEyeDistanceToWindowDepth(g_fogStart, g_fogFrustumNear, g_fogFrustumFar);
	const float windowEnd = dsiEyeDistanceToWindowDepth(g_fogEnd, g_fogFrustumNear, g_fogFrustumFar);

	float span = windowEnd - windowStart;
	if (span < 32.0f)
		span = 32.0f; // avoid a degenerate table when fogEnd <= fogStart

	// Largest shift (finest resolution) whose 32-entry table still reaches
	// across the needed span -- see glFogShift()/glFogOffset() in libnds.
	// Coverage at a given shift is (0x400 >> shift) * 32, which SHRINKS as
	// shift grows -- so this must walk shift UP from the coarsest setting
	// only while the NEXT, finer level still covers the span, stopping
	// (not advancing) the moment it wouldn't. The earlier version checked
	// the CURRENT level's own coverage against span instead of the next
	// level's: since shift=0's coverage (32768) already exceeds any real
	// span here, that condition was false immediately and shift never left
	// 0 -- the coarsest possible table, one 1024-deep bucket. With the
	// fogStart..fogEnd span landing within roughly the first 1% of the
	// depth range (see the fog comment block above), that single bucket
	// swallowed the *entire* reachable depth range into table[0]'s density
	// (0, since the loop below's first entry always sits at fogStart) --
	// every real distance read back as "no fog" regardless of fogEnd,
	// which is exactly the real-hardware symptom (fog never visible at
	// any Fog setting). Confirmed by hand: for this project's near/far
	// planes the needed shift is 8 (bucket width 4), not 0.
	int shift = 0;
	while (shift < 15 && (float)((0x400 >> (shift + 1)) * 32) >= span)
		++shift;

	const int bucketWidth = 0x400 >> shift;
	int offset = (int)windowStart;
	if (offset < 0)
		offset = 0;
	if (offset > (int)GL_MAX_DEPTH)
		offset = (int)GL_MAX_DEPTH;

	glFogShift(shift);
	glFogOffset(offset);

	const float fogRange = g_fogEnd - g_fogStart;
	for (int i = 0; i < 32; ++i)
	{
		const float entryWindowDepth = (float)offset + (float)(i * bucketWidth);
		const float entryDistance = dsiWindowDepthToEyeDistance(entryWindowDepth, g_fogFrustumNear, g_fogFrustumFar);
		float factor = fogRange > 0.001f ? (entryDistance - g_fogStart) / fogRange : 1.0f;
		if (factor < 0.0f)
			factor = 0.0f;
		if (factor > 1.0f)
			factor = 1.0f;
		glFogDensity(i, (int)(factor * 127.0f + 0.5f));
	}

	g_fogTableAppliedStart = g_fogStart;
	g_fogTableAppliedEnd = g_fogEnd;
	g_fogTableAppliedNear = g_fogFrustumNear;
	g_fogTableAppliedFar = g_fogFrustumFar;
	g_fogTableDirty = false;
}

// -----------------------------------------------------------------------------
// Per-tile repeating terrain textures, for tiled greedy merges.
// -----------------------------------------------------------------------------
// The DS 3D engine can only wrap (repeat) a whole texture, never a sub-region
// of one, so a greedy-merged WxH quad textured from the terrain atlas can only
// stretch one tile across itself -- which is why DSI_GREEDY_MAX_MERGE has to
// stay at 2. Cutting each tile a merged face needs into its own small texture
// with GL_TEXTURE_WRAP_S|T lifts that: the merged quad's UVs run 0..W x 0..H
// tiles and the hardware repeats the tile once per block, which is exactly
// what the per-block path draws. The switch to a tile's texture lives inside
// the compiled record (one TEX_FORMAT command, see dsiEmitCompactQuad()), so it
// costs no CPU at draw time.
//
// Paletted atlas: the tile is cut to 8bpp indices against the atlas's own
// stable palette, with the same dither at the same atlas coordinates as
// tryUploadWithStablePalette(), so its pixels are identical to the atlas's.
// It carries no palette of its own: while terrain draws, PLTT_BASE is the
// atlas's, and the compiled record only switches TEXIMAGE_PARAM. A direct-
// colour atlas gets GL_RGBA tiles. Either way a 16px tile is 256-512 bytes of
// texture VRAM, and a world needs a few dozen.
//
// Tiles are never re-uploaded in place (that could move them in VRAM under
// compiled records pointing at the old address). If the atlas really changes
// -- texture pack switch: tile pixels differ, or the palette was rebuilt --
// the whole cache is dropped and epoch moves on: records compiled against the
// old epoch stop drawing their tile part (dsiTilePartDrawable()) and
// RenderGlobal's sweep rebuilds those sections (WorldRenderer::
// dsiHasStaleTileParts()).
struct DsiTerrainTileCache
{
	int atlasName = 0;
	int tileSize = 0;
	std::uint16_t epoch = 1;
	int name[256] = {};
	std::uint32_t format[256] = {};
	std::int8_t state[256] = {};      // 0 = not tried yet, 1 = ready, -1 = unusable
	bool paletted[256] = {};
	std::uint32_t checksum[256] = {}; // FNV-1a of the tile's RGBA8 source pixels
	// Prefix of the atlas's stable palette the paletted tiles were cut
	// against: the palette only ever grows by appending, so as long as this
	// prefix is unchanged every index a tile holds still means the same colour.
	std::size_t paletteSizeAtCut = 0;
	std::uint32_t paletteHashAtCut = 0;
	int createdThisFrame = 0;
	int readyCount = 0;
	std::size_t vramBytes = 0;
};
DsiTerrainTileCache g_tileCache;

std::uint32_t dsiFnv1a(std::uint32_t hash, const void* data, std::size_t bytes)
{
	const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
	for (std::size_t i = 0; i < bytes; ++i)
		hash = (hash ^ p[i]) * 16777619u;
	return hash;
}

std::uint32_t dsiTileChecksum(const DsiTexture& atlas, int tile, int tileSize)
{
	const int x0 = (tile & 15) * tileSize, y0 = (tile >> 4) * tileSize;
	std::uint32_t hash = 2166136261u;
#if defined(DSI_NTR_BUILD)
	if (atlas.vramName != 0)
	{
		// The same colours rgba[] would give (palette[index]), a row at a time.
		std::uint8_t row[64];
		for (int y = 0; y < tileSize && tileSize <= 64; ++y)
		{
			if (!dsiVramIndexRect(atlas.vramName, atlas.width, x0, y0 + y, tileSize, 1, row))
				return 0;
			for (int x = 0; x < tileSize; ++x)
			{
				const std::uint16_t c = atlas.rgba.palette[row[x]];
				hash = dsiFnv1a(hash, &c, sizeof(c));
			}
		}
		return hash;
	}
#endif
	for (int y = 0; y < tileSize; ++y)
		for (int x = 0; x < tileSize; ++x)
		{
			const std::uint16_t c = atlas.rgba[(std::size_t)(y0 + y) * atlas.width + x0 + x];
			hash = dsiFnv1a(hash, &c, sizeof(c));
		}
	return hash;
}

std::uint32_t dsiPalettePrefixHash(const std::vector<std::uint16_t>& palette, std::size_t count)
{
	return dsiFnv1a(2166136261u, palette.data(), std::min(count, palette.size()) * sizeof(std::uint16_t));
}

void dsiResetTileCache(bool deleteTextures)
{
	if (deleteTextures)
	{
		for (int t = 0; t < 256; ++t)
		{
			if (g_tileCache.name[t] > 0)
				glDeleteTextures(1, &g_tileCache.name[t]);
		}
	}
	const std::uint16_t nextEpoch = static_cast<std::uint16_t>(g_tileCache.epoch == 0xFFFF ? 1 : g_tileCache.epoch + 1);
	g_tileCache = DsiTerrainTileCache{};
	g_tileCache.epoch = nextEpoch;
}

// The atlas's palette index for one of its own pixels: tryUploadWithStablePalette()'s
// per-pixel mapping (same dither at the same atlas coordinates), except that a
// colour the palette lacks maps to the nearest entry instead of being appended
// -- the atlas's palette is already in VRAM and a tile has none of its own.
std::uint8_t dsiAtlasPaletteIndex(const DsiTexture& atlas, int x, int y)
{
	const std::uint16_t c = atlas.rgba[(std::size_t)y * atlas.width + x];
	if (!(c & 0x8000u))
		return 0;
	const int quantShift = atlas.stableQuantShift;
	const std::uint8_t channelMask = static_cast<std::uint8_t>(~((1u << quantShift) - 1u) & 0x1Fu);
	const int ditherStep = quantShift > 0 ? (1 << (quantShift + 3)) : 0;
	std::uint8_t r8 = dsiExpand5(c & 31u), g8 = dsiExpand5((c >> 5) & 31u), b8 = dsiExpand5((c >> 10) & 31u);
	if (ditherStep > 0)
	{
		const int bias = (kBayer4x4[y & 3][x & 3] * ditherStep) / 16;
		r8 = static_cast<std::uint8_t>(std::min(255, r8 + bias));
		g8 = static_cast<std::uint8_t>(std::min(255, g8 + bias));
		b8 = static_cast<std::uint8_t>(std::min(255, b8 + bias));
	}
	const std::uint16_t color15 = static_cast<std::uint16_t>(((r8 >> 3) & channelMask)
		| (((g8 >> 3) & channelMask) << 5) | (((b8 >> 3) & channelMask) << 10));
	for (std::size_t i = 1; i < atlas.stablePalette.size(); ++i)
	{
		if (atlas.stablePalette[i] == color15)
			return static_cast<std::uint8_t>(i);
	}
	return static_cast<std::uint8_t>(nearestPaletteIndex(atlas.stablePalette, color15));
}

bool dsiCreateTerrainTile(const DsiTexture& atlas, int tile)
{
	const int ts = g_tileCache.tileSize;
	const int x0 = (tile & 15) * ts, y0 = (tile >> 4) * ts;
	int name = 0;
	glGenTextures(1, &name);
	if (name <= 0)
		return false;

	const bool paletted = atlas.paletted && atlas.stableQuantShift >= 0 && atlas.stablePalette.size() > 1;
	const int param = GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;
	int uploaded = 0;
	glBindTexture(0, name);
	if (paletted)
	{
		std::vector<std::uint8_t> indices((std::size_t)ts * ts);
		const std::vector<std::uint8_t>& indexImage = atlas.quantizedCopy ? atlas.rgba.index : atlas.indexCache;
		const bool haveIndexImage = indexImage.size() == (std::size_t)atlas.width * atlas.height;
#if defined(DSI_NTR_BUILD)
		if (atlas.vramName != 0)
			dsiVramIndexRect(atlas.vramName, atlas.width, x0, y0, ts, ts, indices.data());
		else
#endif
		for (int y = 0; y < ts; ++y)
			for (int x = 0; x < ts; ++x)
				// A median-cut atlas keeps its index image: the tile is a copy of
				// its rectangle, identical to what the atlas draws.
				indices[(std::size_t)y * ts + x] = haveIndexImage
					? indexImage[(std::size_t)(y0 + y) * atlas.width + x0 + x]
					: dsiAtlasPaletteIndex(atlas, x0 + x, y0 + y);
		uploaded = glTexImage2D(0, 0, GL_RGB256, ts, ts, 0, param | GL_TEXTURE_COLOR0_TRANSPARENT, indices.data());
	}
	else if (atlas.vramName == 0)
	{
		std::vector<std::uint16_t> texels((std::size_t)ts * ts);
		for (int y = 0; y < ts; ++y)
			for (int x = 0; x < ts; ++x)
				texels[(std::size_t)y * ts + x] = atlas.rgba[(std::size_t)(y0 + y) * atlas.width + x0 + x];
		uploaded = glTexImage2D(0, 0, GL_RGBA, ts, ts, 0, param, texels.data());
	}
	const std::uint32_t format = uploaded ? glGetTexParameter() : 0u;
	// Put the hardware back on whatever renderBindTexture() last bound: its
	// dedup (g_boundTexture) must keep describing what is really active.
	glBindTexture(0, g_boundTexture > 0 ? g_boundTexture : 0);
	if (!uploaded || format == 0)
	{
		glDeleteTextures(1, &name);
		MC_LOG_INFO("dsi", "tile texture %d not created (%dpx, texture VRAM full?) -- merges of it stay 2x2\n", tile, ts);
		return false;
	}

	g_tileCache.name[tile] = name;
	g_tileCache.format[tile] = format;
	g_tileCache.paletted[tile] = paletted;
	g_tileCache.checksum[tile] = dsiTileChecksum(atlas, tile, ts);
	if (paletted)
	{
		g_tileCache.paletteSizeAtCut = atlas.stablePalette.size();
		g_tileCache.paletteHashAtCut = dsiPalettePrefixHash(atlas.stablePalette, g_tileCache.paletteSizeAtCut);
	}
	++g_tileCache.readyCount;
	g_tileCache.vramBytes += (std::size_t)ts * ts * (paletted ? 1u : 2u);
	return true;
}

// After a genuine full (re)load of the atlas: keep the tiles only if they
// still show exactly what the atlas now holds.
void dsiRevalidateTileCache(const DsiTexture& atlas)
{
	if (g_tileCache.readyCount == 0)
		return;
	bool keep = atlas.allocated && atlas.width == atlas.height && atlas.width / 16 == g_tileCache.tileSize;
	bool anyPaletted = false;
	for (int t = 0; t < 256 && keep; ++t)
	{
		if (g_tileCache.state[t] <= 0)
			continue;
		anyPaletted |= g_tileCache.paletted[t];
		keep = dsiTileChecksum(atlas, t, g_tileCache.tileSize) == g_tileCache.checksum[t];
	}
	if (keep && anyPaletted)
	{
		keep = atlas.paletted && atlas.stablePalette.size() >= g_tileCache.paletteSizeAtCut &&
			dsiPalettePrefixHash(atlas.stablePalette, g_tileCache.paletteSizeAtCut) == g_tileCache.paletteHashAtCut;
	}
	if (!keep)
	{
		MC_LOG_INFO("dsi", "terrain atlas changed: dropping %d tile textures, sections with tiled merges rebuild\n",
			g_tileCache.readyCount);
		dsiResetTileCache(true);
	}
}

int dsiTileReadyCount()
{
	return g_tileCache.readyCount;
}

std::size_t dsiTileVramBytes()
{
	return g_tileCache.vramBytes;
}

// For the compile: the TEX_FORMAT word of a ready tile in the given epoch.
bool dsiTileFormatForCompile(int tile, std::uint16_t epoch, std::uint32_t& format)
{
	if (tile < 0 || tile > 255 || epoch != g_tileCache.epoch || g_tileCache.state[tile] <= 0)
		return false;
	format = g_tileCache.format[tile];
	return true;
}

} // namespace

bool dsiHeapProbe(std::size_t bytes)
{
	return dsiHeapCanTake(bytes);
}

// Sum of textureVramBytes() across every currently-allocated texture: how much
// of the 512 KB texture-image budget (DsiEarlyVideo.cpp's four banks) is
// actually spoken for right now. See dsi/DsiEarlyInit.h's declaration for who
// calls this and why.
std::size_t dsiTotalTextureVramBytes()
{
	std::size_t total = g_tileCache.vramBytes;
	for (const DsiTexture& tex : g_textures)
		total += textureVramBytes(tex);
	return total;
}

// RAM held by textures' CPU-side data (pixel copy, index/LUT caches,
// palettes): the total and the four largest, for the memdiag log line.
std::size_t dsiFormatTextureRam(char *out, std::size_t capacity)
{
	if (out == nullptr || capacity == 0)
		return 0;
	struct Top { int name; std::size_t bytes; };
	Top top[4] = {};
	std::size_t total = 0;
	unsigned count = 0;
	for (std::size_t name = 1; name < g_textures.size(); ++name)
	{
		const DsiTexture &t = g_textures[name];
		const std::size_t bytes = t.rgba.argb.capacity() * sizeof(t.rgba.argb[0]) + t.rgba.index.capacity() +
			t.rgba.palette.capacity() * 2u + t.indexCache.capacity() + t.nearestLut.capacity() +
			t.nearestMemo.capacity() * 4u + t.stablePalette.capacity() * 2u;
		if (bytes == 0)
			continue;
		total += bytes;
		++count;
		for (int i = 0; i < 4; ++i)
			if (bytes > top[i].bytes)
			{
				for (int k = 3; k > i; --k)
					top[k] = top[k - 1];
				top[i] = Top{static_cast<int>(name), bytes};
				break;
			}
	}
	const int n = std::snprintf(out, capacity, "texRam=%uKB in %u (top %d:%uKB%s %d:%uKB%s %d:%uKB%s %d:%uKB%s)",
		static_cast<unsigned>(total / 1024), count,
		top[0].name, static_cast<unsigned>(top[0].bytes / 1024), g_textures.size() > static_cast<std::size_t>(top[0].name) && top[0].name && g_textures[top[0].name].allocated ? "" : "!",
		top[1].name, static_cast<unsigned>(top[1].bytes / 1024), g_textures.size() > static_cast<std::size_t>(top[1].name) && top[1].name && g_textures[top[1].name].allocated ? "" : "!",
		top[2].name, static_cast<unsigned>(top[2].bytes / 1024), g_textures.size() > static_cast<std::size_t>(top[2].name) && top[2].name && g_textures[top[2].name].allocated ? "" : "!",
		top[3].name, static_cast<unsigned>(top[3].bytes / 1024), g_textures.size() > static_cast<std::size_t>(top[3].name) && top[3].name && g_textures[top[3].name].allocated ? "" : "!");
	return n > 0 && static_cast<std::size_t>(n) < capacity ? static_cast<std::size_t>(n) : 0;
}

// Same cost query as above, for one texture name's already-resolved GL id.
// Lets RenderEngine.cpp (which only knows resource-name -> id via its own
// textureMap, not this file's internals) print a per-texture breakdown, not
// just the running total.
std::size_t dsiTextureVramBytes(int name)
{
	const DsiTexture* tex = textureSlot(name);
	return tex ? textureVramBytes(*tex) : 0;
}

// See dsi/DsiEarlyInit.h.
void dsiReleaseTextureCpuCopy(int name)
{
	DsiTexture* tex = textureSlot(name);
	// Only a texture that really is in VRAM: a failed upload keeps its pixels
	// for the retry, and one carrying a median-cut index image needs them to
	// re-map patches (those are the dynamic atlases, which never get here).
	if (tex == nullptr || !tex->allocated || tex->medianCutPalette || tex->pendingUploadFlush)
		return;
	tex->rgba.clear();
}

// See dsi/DsiEarlyInit.h. Every DsiTexture keeps its RGBA8 copy for the
// lifetime of the upload (sub-image patches are applied to it), so this is a
// plain read of what is already in RAM -- no VRAM access.
bool dsiGetTexturePixels(int name, DsiTexturePixels* out)
{
	const DsiTexture* tex = textureSlot(name);
	if (tex == nullptr || !tex->allocated || !dsiHasPixelCopy(*tex) || tex->width <= 0 || tex->height <= 0)
		return false;
	out->width = tex->width;
	out->height = tex->height;
	out->vramName = tex->vramName;
	if (tex->vramName != 0)
	{
		out->argb = nullptr;
		out->index = nullptr;
		out->palette = tex->rgba.palette.data();
		return true;
	}
	out->argb = tex->rgba.isCompact() ? nullptr : tex->rgba.argb.data();
	out->index = tex->rgba.isCompact() ? tex->rgba.index.data() : nullptr;
	out->palette = tex->rgba.isCompact() ? tex->rgba.palette.data() : nullptr;
	return true;
}

#if defined(DSI_NTR_BUILD)
// See DsiTexturePixels::at(): a texel of an atlas whose index image is only in
// VRAM. Decoded 16x16 blocks (colours, so a palette that grows later does not
// matter) are cached, two-way set associative. Every miss reads VRAM with the
// texture banks taken from the 3D engine for the copy, which the top screen
// shows as missing texels on the lines drawn meanwhile: the cache was 4 blocks,
// an inventory shows ~50 tiles, so every repaint of the bottom screen re-read
// them all (log 281b2b36: 14 fps and flicker up top while using the
// inventory). 8 blocks normally (the hotbar), 48 while a container is on the
// bottom screen (dsiVramPixelCacheSetLarge()), freed again when it closes.
namespace
{
struct VramBlock
{
	int name;
	std::int16_t bx, by;
	std::uint32_t epoch;
	std::uint32_t lastUse;
	std::uint16_t c[16 * 16];
};
VramBlock* g_vramBlocks = nullptr;
int g_vramBlockSets = 0; // two blocks per set
std::uint32_t g_vramBlockClock = 0;
VramBlock* g_vramLastBlock = nullptr;
int g_vramWantSets = 4;

void dsiVramBlockCacheAlloc()
{
	std::free(g_vramBlocks);
	g_vramLastBlock = nullptr;
	g_vramBlockSets = 0;
	g_vramBlocks = static_cast<VramBlock*>(std::malloc(sizeof(VramBlock) * 2 * g_vramWantSets));
	if (g_vramBlocks == nullptr && g_vramWantSets > 4)
	{
		g_vramWantSets = 4;
		g_vramBlocks = static_cast<VramBlock*>(std::malloc(sizeof(VramBlock) * 2 * g_vramWantSets));
	}
	if (g_vramBlocks == nullptr)
		return;
	g_vramBlockSets = g_vramWantSets;
	for (int k = 0; k < 2 * g_vramBlockSets; ++k)
	{
		g_vramBlocks[k].name = 0;
		g_vramBlocks[k].lastUse = 0;
	}
}
}

void dsiVramPixelCacheSetLarge(bool large)
{
	const int want = large ? 24 : 4;
	if (want == g_vramWantSets && (g_vramBlocks != nullptr || !large))
		return;
	g_vramWantSets = want;
	if (g_vramBlocks != nullptr || large)
		dsiVramBlockCacheAlloc();
}

std::uint16_t dsiVramTexturePixel(int name, int width, std::size_t i)
{
	if (width <= 0)
		return 0;
	const int x = static_cast<int>(i % static_cast<std::size_t>(width));
	const int y = static_cast<int>(i / static_cast<std::size_t>(width));
	const int bx = x >> 4, by = y >> 4;
	VramBlock* last = g_vramLastBlock;
	if (last != nullptr && last->name == name && last->bx == bx && last->by == by && last->epoch == g_vramIndexEpoch)
		return last->c[((y & 15) << 4) | (x & 15)];
	if (g_vramBlocks == nullptr)
	{
		dsiVramBlockCacheAlloc();
		if (g_vramBlocks == nullptr)
			return 0;
	}
	const unsigned set = (static_cast<unsigned>(name) * 31u + static_cast<unsigned>(bx) * 7u +
		static_cast<unsigned>(by) * 131u) % static_cast<unsigned>(g_vramBlockSets);
	VramBlock* way = g_vramBlocks + 2 * set;
	for (int k = 0; k < 2; ++k)
	{
		VramBlock& b = way[k];
		if (b.name == name && b.bx == bx && b.by == by && b.epoch == g_vramIndexEpoch)
		{
			b.lastUse = ++g_vramBlockClock;
			g_vramLastBlock = &b;
			return b.c[((y & 15) << 4) | (x & 15)];
		}
	}
	const DsiTexture* tex = textureSlot(name);
	if (tex == nullptr || tex->vramName != name || tex->width != width || y >= tex->height)
		return 0;
	VramBlock& b = way[0].lastUse <= way[1].lastUse ? way[0] : way[1];
	std::uint8_t idx[16 * 16];
	const int w = std::min(16, width - bx * 16), h = std::min(16, tex->height - by * 16);
	std::memset(idx, 0, sizeof(idx));
	std::uint8_t rows[16 * 16];
	if (!dsiVramIndexRect(name, width, bx * 16, by * 16, w, h, rows))
		return 0;
	for (int yy = 0; yy < h; ++yy)
		std::memcpy(idx + yy * 16, rows + yy * w, static_cast<std::size_t>(w));
	const std::vector<std::uint16_t>& pal = tex->rgba.palette;
	for (int k = 0; k < 256; ++k)
		b.c[k] = idx[k] < pal.size() ? pal[idx[k]] : 0;
	b.name = name;
	b.bx = static_cast<std::int16_t>(bx);
	b.by = static_cast<std::int16_t>(by);
	b.epoch = g_vramIndexEpoch;
	b.lastUse = ++g_vramBlockClock;
	g_vramLastBlock = &b;
	return b.c[((y & 15) << 4) | (x & 15)];
}
#endif

// See DsiCapturedMeshRepack.h's own comment for who this is for and why.
int dsiGetBoundTexture()
{
	return g_boundTexture;
}

// See dsi/DsiEarlyInit.h (and the tile-cache banner above DsiTerrainTileCache).
std::uint16_t dsiTerrainTileEpoch()
{
	return g_tileCache.epoch;
}

bool dsiEnsureTerrainTile(int atlasName, int tile)
{
#if DSI_GREEDY_TILED_TEXTURES
	if (tile < 0 || tile > 255)
		return false;
	const DsiTexture* atlas = textureSlot(atlasName);
	if (!atlas || !atlas->allocated || !dsiHasPixelCopy(*atlas) || atlas->width != atlas->height || (atlas->width & 15) != 0)
		return false;
	// One tile per 1/16th of the atlas; a valid DS texture size, and small
	// enough that a 16-block run of it (16 * tileSize texels) still fits t16.
	const int tileSize = atlas->width / 16;
	if (tileSize < 8 || tileSize > 64 || (tileSize & (tileSize - 1)) != 0)
		return false;
	if (g_tileCache.atlasName != atlasName || g_tileCache.tileSize != tileSize)
	{
		if (g_tileCache.atlasName != 0)
			dsiResetTileCache(true);
		g_tileCache.atlasName = atlasName;
		g_tileCache.tileSize = tileSize;
	}

	const std::int8_t state = g_tileCache.state[tile];
	if (state != 0)
		return state > 0 && (!g_tileCache.paletted[tile] || atlas->paletted);
	// Bounded per frame: each creation briefly remaps texture VRAM to upload,
	// and a burst of them is exactly the first frames of a new world.
	if (g_tileCache.createdThisFrame >= DSI_TERRAIN_TILE_CREATES_PER_FRAME)
		return false;
	++g_tileCache.createdThisFrame;
	g_tileCache.state[tile] = dsiCreateTerrainTile(*atlas, tile) ? 1 : -1;
	return g_tileCache.state[tile] > 0;
#else
	(void)atlasName;
	(void)tile;
	return false;
#endif
}

// See dsi/DsiEarlyInit.h.
void dsiPrewarmTerrainTiles(int atlasName, const int* tiles, int count)
{
#if DSI_GREEDY_TILED_TEXTURES
	for (int i = 0; i < count; ++i)
	{
		g_tileCache.createdThisFrame = 0; // not a frame: a loading step, no per-frame cap
		dsiEnsureTerrainTile(atlasName, tiles[i]);
	}
	g_tileCache.createdThisFrame = 0;
	MC_LOG_DEBUG("dsi", "terrain tile textures prewarmed: %d ready, %uB texture VRAM\n",
		g_tileCache.readyCount, (unsigned)g_tileCache.vramBytes);
#else
	(void)atlasName;
	(void)tiles;
	(void)count;
#endif
}

// See DsiCapturedMeshRepack.h.
void dsiSetSectionCull(const DsiSectionCull* cull)
{
	g_sectionCullActive = cull != nullptr;
	if (cull)
		g_sectionCull = *cull;
}

// See dsi/DsiEarlyInit.h. Not waiting for GFX_BUSY first: if the geometry
// engine is still chewing on the tail of the frame this reads a little low,
// which is fine for a diagnostic -- waiting here would push the swap past a
// vblank exactly on the GE-bound frames this is meant to observe.
// What the frame keeps back for everything drawn after the terrain. The DS
// drops whatever is submitted past 2048 polygons / 6144 vertices, and the
// HUD, the hand and an open menu come last -- they were what vanished when
// the terrain filled the buffers (log 55ef4fc6). The counters lag the DMA a
// little (geometry still in the FIFO is not counted yet), which the reserve
// absorbs.
namespace
{
int g_dsiGeomReservePolys = 400;
int g_dsiGeomReserveVerts = 1400;
int g_dsiGeomHudReservePolys = 260;
int g_dsiGeomHudReserveVerts = 1000;
// Terrain group guard (dsiTerrainGuardAdmit()): armed around one section's
// draw, with the limits that section may fill the buffers up to. Quads the
// terrain sent this frame, an upper bound on what the hardware stored (it
// drops back faces and off-screen polygons), so the lagging hardware
// counters are only read once this sum could reach the limit.
bool g_dsiTerrainGuardActive = false;
int g_dsiTerrainGuardPolyLimit = 2048;
int g_dsiTerrainGuardVertLimit = 6144;
int g_dsiTerrainSentQuads = 0;
// Geometry still in the FIFO / DMA is not in the counters yet.
constexpr int kDsiGuardLagQuads = 48;
}
int g_dsiTerrainSectionsShed = 0;
int g_dsiTerrainGroupsShed = 0;
int g_dsiTerrainSentQuadsLastFrame = 0;

void dsiSetGeometryReserve(int polys, int verts, int hudPolys, int hudVerts)
{
	g_dsiGeomReservePolys = polys;
	g_dsiGeomReserveVerts = verts;
	g_dsiGeomHudReservePolys = hudPolys;
	g_dsiGeomHudReserveVerts = hudVerts;
	g_dsiTerrainSentQuadsLastFrame = g_dsiTerrainSentQuads;
	g_dsiTerrainSentQuads = 0;
}

void dsiTerrainGuardBegin(bool nearViewer)
{
	// Far sections stop at the full reserve (entities, hand, HUD, menu); the
	// ring around the viewer may also use the entities' share, never the
	// HUD's: a near hole is worse than a far one, a missing HUD worse still.
	const int reserveP = nearViewer ? g_dsiGeomHudReservePolys : g_dsiGeomReservePolys;
	const int reserveV = nearViewer ? g_dsiGeomHudReserveVerts : g_dsiGeomReserveVerts;
	g_dsiTerrainGuardPolyLimit = 2048 - reserveP;
	g_dsiTerrainGuardVertLimit = 6144 - reserveV;
	g_dsiTerrainGuardActive = true;
}

void dsiTerrainGuardEnd()
{
	g_dsiTerrainGuardActive = false;
}

namespace
{
// May `quads` more terrain quads go to the geometry engine this frame?
inline bool dsiTerrainGuardAdmit(int quads)
{
	if (!g_dsiTerrainGuardActive)
		return true;
	const int sent = g_dsiTerrainSentQuads + quads;
	if (sent <= g_dsiTerrainGuardPolyLimit && sent * 4 <= g_dsiTerrainGuardVertLimit)
	{
		g_dsiTerrainSentQuads = sent;
		return true;
	}
	const int polys = (GFX_POLYGON_RAM_USAGE & 0x0FFF) + kDsiGuardLagQuads + quads;
	const int verts = (GFX_VERTEX_RAM_USAGE & 0x1FFF) + 4 * (kDsiGuardLagQuads + quads);
	if (polys > g_dsiTerrainGuardPolyLimit || verts > g_dsiTerrainGuardVertLimit)
	{
		++g_dsiTerrainGroupsShed;
		return false;
	}
	g_dsiTerrainSentQuads = sent;
	return true;
}
}

bool dsiTerrainGeometryFull()
{
	const int polys = GFX_POLYGON_RAM_USAGE & 0x0FFF;
	const int verts = GFX_VERTEX_RAM_USAGE & 0x1FFF;
	return polys >= 2048 - g_dsiGeomReservePolys || verts >= 6144 - g_dsiGeomReserveVerts;
}

void dsiSampleGpuRamUsage()
{
	const int polys = GFX_POLYGON_RAM_USAGE & 0x0FFF;
	const int verts = GFX_VERTEX_RAM_USAGE & 0x1FFF;
	g_dsiGpuPolysSum += polys;
	g_dsiGpuVertsSum += verts;
	if (polys > g_dsiGpuPolysMax)
		g_dsiGpuPolysMax = polys;
	if (verts > g_dsiGpuVertsMax)
		g_dsiGpuVertsMax = verts;
	++g_dsiGpuSamples;
	// F3's window (its own, not the 300-frame perf report's).
	const int load = polys * 6144 > verts * 2048 ? polys * 100 / 2048 : verts * 100 / 6144;
	g_dsiGpuLoadSum += load;
	++g_dsiGpuLoadFrames;
}

int dsiTakeGpuGeometryPercent()
{
	const int pct = g_dsiGpuLoadFrames > 0 ? (int)(g_dsiGpuLoadSum / g_dsiGpuLoadFrames) : 0;
	g_dsiGpuLoadSum = 0;
	g_dsiGpuLoadFrames = 0;
	return pct;
}

void dsiAdvanceMeshRepack(DsiMeshRepackState &state, RenderStaticMesh &live, bool recompiled)
{
	if (recompiled)
	{
		// live.captured is the freshly-compiled, not-yet-repacked mesh --
		// mirror it into staging to repack there, leaving `live` itself
		// alone (and still correctly drawable via the ordinary float path)
		// until the repack finishes.
		state.staging.captured = live.captured;
		state.stage = 0;
		state.cursor = 0;
		state.retryCount = 0;
	}

	if (state.stage >= 2)
		return;

	// vertexBudget 0 -> dsiRepackCapturedMeshStep() covers the whole mesh in
	// one call for whichever stage runs this frame. Fine for the small
	// meshes this is meant for (a HUD element's few dozen vertices, one
	// entity model part's handful of cube faces) -- nowhere near the
	// several-thousand-vertex terrain sections that motivated that
	// function's own per-call budget in the first place, so there is no
	// spike to budget against here. Still always at least 2 frames end to
	// end -- the function itself yields once between stages by design.
	if (dsiRepackCapturedMeshStep(state.staging.captured, dsiGetBoundTexture(), 0, state.stage, state.cursor, state.retryCount))
	{
		// Fully repacked: this is now what every later frame actually draws.
		// Moved, not copied: the copy left a second raw + command list per
		// model part in staging for good (~150 KB once night mobs appear).
		live.captured = std::move(state.staging.captured);
		state.staging.captured = RenderCapturedMesh();
	}
}

// -----------------------------------------------------------------------------
// Static / captured mesh replay -- VERIFIED per-call mapping (glBegin/
// glVertex3f/glTexCoord2f/glColor3b), still true for drawInterleavedMeshSlow()
// below: the per-vertex fallback for ONE-SHOT/dynamic meshes (GUI, particles,
// anything rebuilt most frames anyway), kept as the correctness reference and
// as the fallback drawInterleavedMeshFast() below defers to when it cannot
// safely pack a call (see that function's own eligibility checks).
//
// Both the captured/static path (dsiRepackCapturedMeshStep()/
// drawCapturedMeshFast() further below, for chunk section meshes that replay
// UNCHANGED across many frames between rebuilds) and drawInterleavedMeshFast()
// immediately below this banner (for geometry that is DIFFERENT every single
// call) now use the same underlying trick: pack every vertex's commands into
// a buffer once and replay the whole call with a single DMA into the
// geometry engine's FIFO port, instead of one glColor3b()/glTexCoord2f()/
// glNormal3f()/glVertex3f() libnds call per vertex. The saving for the
// one-shot path does NOT come from reusing the pack across frames (there is
// nothing to reuse -- the content really is different every call) -- it
// comes from replacing N separate function calls and N separate FIFO
// register writes (each a potential stall if the FIFO is momentarily full)
// with one bulk transfer the DMA controller paces on its own. See
// drawInterleavedMeshFast()'s own comment for the eligibility checks that
// keep this safe, and dsiRepackCapturedMeshStep()'s own banner for the
// original design and the real-hardware/ClassiCube validation this reuses.
// -----------------------------------------------------------------------------
namespace
{

// Every vertex position this engine submits goes through the same v16
// pre-scale dance -- see the full story where drawInterleavedMeshSlow() uses
// these below. Hoisted to file scope so renderCaptureInterleaved()'s
// capture-time conversion (below) and this function's own draw-time
// conversion (for one-shot/dynamic meshes, which have no earlier "capture"
// step to move the cost into) apply the exact same constants.
constexpr float kVertexScale = 256.0f;
constexpr float kInvVertexScale = 1.0f / kVertexScale;
// Every glScalef(kVertexScale, ...) call site below pushes this exact same
// compile-time constant, every single mesh draw in the whole engine
// (terrain, entities, GUI -- anything that reaches renderDrawCaptured() or
// this file's other interleaved-mesh draw paths). glScalef() runs
// floattof32() on it each time -- a real soft-float multiply, repeated for
// a value that was never going to change -- where glScalef32() with this
// already-fixed-point constant costs nothing at all. 256 is a whole power
// of two, so inttof32()'s `n << 12` is exact: identical resulting fixed-
// point value, computed once at compile time instead of on every draw call.
constexpr std::int32_t kVertexScaleFixed = 256 << 12;

// A Minecraft interleaved vertex is always float3 position, float2 texcoord,
// RGBA8 colour, signed-byte3 normal, in whatever subset the mesh's hasTexture/
// hasColor/hasNormals/hasBrightness flags declare -- see RenderInterleavedMesh
// in RenderAPI.h. This is the correctness reference and fallback: it walks
// that buffer and issues one glVertex3f() (plus whatever glTexCoord2f()/
// glColor3b()/glNormal3f() precede it) per vertex -- see
// drawInterleavedMeshFast() below for the packed-DMA path this now falls
// back from, and drawInterleavedMesh() (the dispatcher every other call site
// actually calls, at the end of this namespace block) for how the two are
// wired together.
bool drawInterleavedMeshSlow(const RenderInterleavedMesh& mesh)
{
	if (!mesh.data || mesh.count <= 0 || mesh.stride <= 0)
		return false;

	const std::uint8_t* base = static_cast<const std::uint8_t*>(mesh.data) + (std::size_t)mesh.first * mesh.stride;

	// The DS GPU has one alpha value per polygon batch (POLY_ALPHA, see
	// renderColor4f above), not per vertex -- there is no generalised
	// per-fragment blend the way a per-vertex alpha byte would imply. A
	// translucent Tessellator draw (GuiMainMenu's drawGradientRect vignette,
	// drawPanorama's sample cross-fade) carries its alpha in mesh.hasColor's
	// rgba[3], which the per-vertex glColor3b() call below drops on the
	// floor -- glColor3b has no alpha parameter, and nothing else in this
	// function ever reads rgba[3]. Net effect on real hardware: every such
	// draw came out fully opaque regardless of what alpha the caller asked
	// for. Average every vertex's alpha and latch that for the whole batch
	// before applyPolyFormatIfDirty() below picks it up: an approximation
	// for an actual gradient (the fade across the quad is lost, every vertex
	// renders at one flat alpha), but it turns "always opaque" into
	// "actually translucent", which is what every caller here expects and
	// previously never got. Averaging rather than sampling one vertex
	// matters concretely for drawGradientRect: its two calls for the menu
	// vignette are top-transparent/bottom-opaque and top-opaque/bottom-
	// transparent, so reading only the first vertex would render one of
	// them at alpha 0 -- effectively deleting it -- instead of the
	// in-between value the average gives both.
	//
	// Sampling first+last (not a full per-vertex scan) is enough: every
	// caller of this path is either uniform alpha across the whole mesh
	// (glyph batches -- a full menu screen's worth of text lands in one
	// draw call here, easily hundreds of vertices, all sharing FontRenderer's
	// one currentA -- and most other UI/terrain draws), where first == last
	// gives the exact value for free, or a straight linear gradient like
	// drawGradientRect's two quads, where the two endpoints alone already
	// average to the exact in-between value a full scan would compute (the
	// two middle vertices share one or the other endpoint's alpha, so they
	// add nothing a full scan wouldn't already cancel out). A full O(n) scan
	// here previously ran on every hundred-plus-vertex text batch every
	// frame on a CPU with no hardware float unit (arm946e-s+nofp) -- real,
	// measurable overhead for zero difference in the result for anything
	// this engine actually draws.
	if (mesh.hasColor)
	{
		std::uint8_t alphaFirst;
		std::memcpy(&alphaFirst, base + mesh.colorOffset + 3, sizeof(alphaFirst));
		std::uint8_t alphaLast = alphaFirst;
		if (mesh.count > 1)
			std::memcpy(&alphaLast, base + (std::size_t)(mesh.count - 1) * mesh.stride + mesh.colorOffset + 3, sizeof(alphaLast));
		const unsigned int alphaSum = static_cast<unsigned int>(alphaFirst) + static_cast<unsigned int>(alphaLast);
		const float averageAlpha = static_cast<float>(alphaSum) / (255.0f * 2.0f);
		g_poly.alpha31 = static_cast<std::uint8_t>(averageAlpha * 31.0f + 0.5f);
		markPolyDirty();
	}

	dsiApplyDrawState();

	GL_GLBEGIN_ENUM glPrimitive = GL_TRIANGLES;
	switch (mesh.primitive)
	{
		case RenderPrimitive::Triangles:
		case RenderPrimitive::TriangleStrip: // No native strip primitive is used
		case RenderPrimitive::TriangleFan:   // here; each vertex still gets emitted,
			glPrimitive = GL_TRIANGLES;       // just not connected as a strip/fan --
			break;                            // acceptable for Quads/Triangles, the
		case RenderPrimitive::Quads:          // only two primitives Minecraft's
			glPrimitive = GL_QUADS;           // Tessellator actually emits.
			break;
		default:
			return false;
	}

	// libnds's glVertex3f() converts straight to the DS vertex hardware's
	// native format: v16, a 16-bit signed 4.12 fixed-point value (see
	// floattov16() in nds/arm9/videoGL.h) that only represents roughly -8.0
	// to +7.9998 -- and the conversion happens on the raw float passed in,
	// BEFORE any modelview/projection matrix multiply (those run in much
	// wider 20.12 fixed point, in hardware, after this). Every caller of
	// this function submits vertices far outside +-8: GuiMainMenu's 2D
	// draws use screen-pixel coordinates directly (0 to 256/192, the logo
	// geometry out to 265), and nothing in the shared Tessellator/GuiScreen
	// code has ever had to think about this, because no other backend
	// (PC/PS2/Wii) has anything like it. Passed through unscaled, a
	// coordinate like this either silently wraps -- 256.0 and 192.0 are
	// both exact multiples of the v16 step (4096 units/px), so they wrap to
	// exactly 0.0 -- or lands somewhere else nonsensical. This is the real
	// hardware bug behind the DSi main menu photo: full-screen quads (the
	// darkening vignette) painting nothing, and the logo/splash text
	// collapsing into a garbled blob near the coordinate origin instead of
	// spanning the screen.
	//
	// Fix: scale every vertex down by kVertexScale before glVertex3f() sees
	// it, and push a matching glScalef(kVertexScale, ...) first, so the
	// GPU's own matrix multiply -- done in that wider fixed point, not v16
	// -- puts the geometry back where the caller meant it. kVertexScale is
	// 8x the screen's own longer dimension (256): comfortably covers every
	// 2D coordinate this engine draws (menus go out to a few hundred px at
	// most) and every chunk-local 3D vertex offset (well under 256/8 = 32
	// units) with a wide safety margin, while still leaving a v16 step of
	// 256/4096 = 1/16 unit -- far finer than this console's 256x192 screen
	// can show. Assumes GL_MODELVIEW is the active matrix mode, true for
	// every vertex-submitting draw in this engine (GL_PROJECTION is only
	// touched briefly for camera/ortho setup, never held across a
	// Tessellator draw).
	// kVertexScale/kInvVertexScale: file-scope now (see above) -- multiplying
	// by the reciprocal instead of dividing below is the same result
	// (kVertexScale is an exact power of two, so this reciprocal is exact
	// too, no precision lost), but division is one of the slower operations
	// a *hardware* FPU has, and this ARM9 (arm946e-s+nofp) has no FPU at all
	// -- every one of these was a soft-float library call, three per vertex,
	// every vertex, every draw call in the whole engine. Real cost on a menu
	// screen's text batch alone (a few hundred vertices).
	glPushMatrix();
	glScalef32(kVertexScaleFixed, kVertexScaleFixed, kVertexScaleFixed);

	// Real-hardware performance regression this fixes: wiring up the lightmap
	// (see the hasBrightness/hasColor combine below) means a real glColor3b()
	// GPU FIFO write now happens for essentially every terrain vertex --
	// before that fix, an untinted lit vertex (mesh.hasBrightness but not
	// mesh.hasColor -- most block faces: dirt, stone, wood, anything without
	// a biome tint) issued NO colour command at all, since g_lightmapColors
	// was always empty and the whole branch below was unreachable. Frame
	// times roughly tripled once every one of those vertices started writing
	// GFX_COLOR. glColor3b() itself is one cheap register write, but this
	// hardware's geometry engine processes its command FIFO asynchronously
	// and can stall the CPU on a write if that FIFO is full -- plausible
	// given the FIFO now receives one extra command per vertex across an
	// entire visible chunk radius, every frame. Many adjacent vertices in a
	// flat, uniformly-lit face share the exact same final colour (same
	// lightmap bucket, no per-vertex tint), so track the last colour this
	// draw call actually issued and skip re-sending it when the next vertex
	// computes the identical value -- redundant state changes cost real FIFO
	// bandwidth for zero visual difference.
	bool haveLastColor = false;
	std::uint8_t lastColorR = 0, lastColorG = 0, lastColorB = 0;
	auto emitColorIfChanged = [&](std::uint8_t r, std::uint8_t g, std::uint8_t b)
	{
		if (haveLastColor && r == lastColorR && g == lastColorG && b == lastColorB)
			return;
		glColor3b(r, g, b);
		lastColorR = r;
		lastColorG = g;
		lastColorB = b;
		haveLastColor = true;
	};

	glBegin(glPrimitive);
	for (int i = 0; i < mesh.count; ++i)
	{
		const std::uint8_t* vertex = base + (std::size_t)i * mesh.stride;

		// Real-hardware evidence this fixes: vanilla's block renderer (see
		// RenderBlocks.cpp) calls setBrightness() (the lightmap UV, i.e. the
		// world's actual light level at this vertex) and THEN setColorOpaque_F()
		// (the per-face shade / biome-tint / ambient-occlusion colour) for
		// essentially every face it emits -- that is the normal vanilla call
		// order, meant for a real second texture unit where the two combine by
		// GL_MODULATE hardware multiply. This backend has only one texture
		// unit, so applyLightmapColorAt() bakes the lightmap into glColor
		// instead -- but issuing that call and then unconditionally calling
		// glColor3b() again for hasColor used to make the SECOND call win,
		// discarding the lightmap colour outright. Every tinted/shaded face
		// (which is nearly all of them -- water, foliage, and every per-face
		// top/side shade) rendered at its raw tint regardless of actual light
		// level: water always "fully lit" white even at night, and every block
		// losing its day/night and torch-light darkening, matching the
		// real-hardware reports of water looking flat white and terrain
		// looking flat/undetailed. Fix: when a vertex carries both, multiply
		// the two colours together (texture x lightmap x tint, the same
		// three-way combine GL_MODULATE would have done) and issue ONE glColor
		// call with the result, instead of one silently overwriting the other.
		bool haveLightmapColor = false;
		std::uint8_t lightmapR = 255, lightmapG = 255, lightmapB = 255;
		if (mesh.hasBrightness)
		{
			// FIXED (was reading 8 bytes -- a float[2] u,v pair -- from a
			// field Tessellator only ever writes 4 bytes into): Tessellator::
			// setBrightness(int) stores World::getLightBrightnessForSkyBlocks()'s
			// packed int, (skyLight << 20) | (blockLight << 4) (see that
			// function; confirmed by Tessellator.cpp's own raw-buffer write,
			// rawBuffer[rawBufferIndex + 7] = brightness -- a single word, not
			// two), the exact same packed value vanilla OpenGL's lightmap path
			// sends via glMultiTexCoord2f(brightness & 0xffff, brightness >>
			// 16) with a texture-matrix scale of 1/256. The 8-byte read here
			// used to run 4 bytes past this field on every vertex (into the
			// next vertex's position, or -- for a mesh's last vertex -- past
			// the end of the whole captured buffer, undefined behaviour) and
			// fed lightmapColorAt() garbage u/v. Harmless in effect only
			// because PLATFORM_DSI_LIGHTMAP_ENABLED is 0 (DsiWorldTuning.h --
			// measured slower than lighting off, stays off on purpose), so
			// g_lightmapColors is always empty and lightmapColorAt() returns
			// false before ever using u/v -- fixed for correctness/robustness
			// regardless, not because anything currently reads the result.
			std::int32_t packedBrightness = 0;
			std::memcpy(&packedBrightness, vertex + mesh.brightnessOffset, sizeof(packedBrightness));
			const float lightU = static_cast<float>(packedBrightness & 0xffff) / 256.0f;
			const float lightV = static_cast<float>((packedBrightness >> 16) & 0xffff) / 256.0f;
			haveLightmapColor = lightmapColorAt(lightU, lightV, lightmapR, lightmapG, lightmapB);
		}
		if (mesh.hasColor)
		{
			std::uint8_t rgba[4];
			std::memcpy(rgba, vertex + mesh.colorOffset, sizeof(rgba));
			if (haveLightmapColor)
			{
				emitColorIfChanged(static_cast<std::uint8_t>((static_cast<int>(lightmapR) * rgba[0]) / 255),
				                   static_cast<std::uint8_t>((static_cast<int>(lightmapG) * rgba[1]) / 255),
				                   static_cast<std::uint8_t>((static_cast<int>(lightmapB) * rgba[2]) / 255));
			}
			else
			{
				emitColorIfChanged(rgba[0], rgba[1], rgba[2]);
			}
		}
		else if (haveLightmapColor)
		{
			// glColor3b(), not glColor3f(): lightmapR/G/B are already the
			// exact 0-255 bytes this needs -- see applyLightmapColorAt()'s
			// own comment for why converting to float and back is a real,
			// avoidable software-float cost on this FPU-less ARM9, paid on
			// every untinted (no mesh.hasColor) lit vertex, i.e. most block
			// faces in the world every single frame.
			emitColorIfChanged(lightmapR, lightmapG, lightmapB);
		}
		else
		{
			// Same fix as drawCapturedMeshFast()'s identical branch below --
			// see its comment for the real-hardware "black hearts" bug this
			// closes. Unreached for ordinary world terrain in practice
			// (every real block face calls setBrightness() and/or
			// setColorOpaque_F(), per this function's own comments above),
			// but present here too so nothing drawn through this path can
			// silently inherit a stale GFX_COLOR either.
			emitColorIfChanged(255, 255, 255);
		}
		if (mesh.hasNormals)
		{
			constexpr float kInvNormalScale = 1.0f / 127.0f;
			std::int8_t normal[3];
			std::memcpy(normal, vertex + mesh.normalOffset, sizeof(normal));
			glNormal3f(normal[0] * kInvNormalScale, normal[1] * kInvNormalScale, normal[2] * kInvNormalScale);
		}
		if (mesh.hasTexture)
		{
			float uv[2];
			std::memcpy(uv, vertex + mesh.texCoordOffset, sizeof(uv));
			glTexCoord2f(uv[0], uv[1]);
		}

		float position[3];
		std::memcpy(position, vertex, sizeof(position));
		if (mesh.positionShort)
		{
			// positionShort means the source buffer stores the position as a
			// compact GL_SHORT triple instead of 3 floats (see RenderAPI.h --
			// a PC vertex-buffer bandwidth optimisation, unrelated to the v16
			// hardware format discussed above). Nothing DSi-specific ever
			// creates such a mesh today (only the PC/PS2 backends set this
			// flag), so this is dead code on this backend; the memcpy above
			// always reads 3 floats. Left in so a future DSi caller that does
			// set it fails loudly (garbage values, not silently) instead of
			// this comment going stale.
		}
		glVertex3f(position[0] * kInvVertexScale, position[1] * kInvVertexScale, position[2] * kInvVertexScale);
	}
	glEnd();
	glPopMatrix(1);

	return true;
}

// Packed-DMA path for one-shot/dynamic meshes: same underlying trick as
// dsiRepackCapturedMeshStep()/drawCapturedMeshFast() (pack every vertex's
// commands into a buffer, replay with one DMA instead of N per-vertex libnds
// calls), generalised to a mesh whose hasTexture/hasNormals/hasColor/
// hasBrightness combination is only known at this call, not baked in ahead
// of time by an earlier capture step. The combination is still fixed FOR THE
// WHOLE CALL (RenderInterleavedMesh's flags are per-mesh, not per-vertex), so
// the same four-command-slot FIFO_COMMAND_PACK() header this file already
// uses for the captured path still applies -- just with COLOR and VERTEX16
// always present (drawInterleavedMeshSlow()'s own per-vertex logic always
// emits SOME colour, even a fallback white, and always emits a vertex) and
// TEX_COORD/NORMAL only when the mesh actually carries them. VERTEX16 is
// always the LAST real command in every variant: on this hardware, writing
// GFX_VERTEX16 is what finalises a vertex and submits it to the rasteriser,
// so every other attribute for that vertex must already be latched by the
// time it's written -- the same ordering dsiRepackCapturedMeshStep()'s own
// header choices already rely on.
//
// Returns false (does nothing -- caller falls back to drawInterleavedMeshSlow())
// when it cannot safely build a packed call: a primitive this backend has no
// native grouping for, a position buffer in the PC-only short-vector format
// (never produced on this backend -- see drawInterleavedMeshSlow()'s own
// comment), or a texture the mesh asks for that is not yet resident (no
// texture dimensions to convert a float UV into t16 against -- the exact
// same residency gate dsiRepackCapturedMeshStep()'s stage 0 already applies
// before committing to texCoordIsT16).
// (int)(f * 2^shift) from the float's bits: a power-of-two scale only moves
// the exponent (see JavaArithmetic::floatTimes16ToIntBits()). The per-vertex
// conversions in drawInterleavedMeshFast() were soft-float multiplies and
// conversions -- ~20 library calls a vertex for entities, items, text and
// the HUD, ~14% of all samples in a hardware profile (log 55ef4fc6).
inline std::int32_t dsiFloatBitsTimesPow2(std::uint32_t bits, unsigned shift)
{
	const std::uint32_t exponent = (bits >> 23) & 0xffu;
	if (exponent == 0u)
		return 0;
	if (exponent + shift >= 250u)
	{
		float value;
		std::memcpy(&value, &bits, sizeof(value));
		return JavaArithmetic::floatToIntBits(value * static_cast<float>(1u << shift));
	}
	return JavaArithmetic::floatBitsToIntBits(bits + (shift << 23));
}

// The lightmap cell lightmapColorAt() picks for a packed (sky << 16 | block)
// brightness word, in integers.
inline bool dsiLightmapColorPacked(std::int32_t packed, std::uint8_t& r8, std::uint8_t& g8, std::uint8_t& b8)
{
	if (g_lightmapColors.empty() || g_lightmapSide <= 0)
		return false;
	const int maxIndex = g_lightmapSide - 1;
	const int u = std::min(static_cast<int>(packed & 0xffff), 256);
	const int v = std::min(static_cast<int>((packed >> 16) & 0xffff), 256);
	const int col = (u * maxIndex + 128) >> 8;
	const int row = (v * maxIndex + 128) >> 8;
	const std::uint32_t c = g_lightmapColors[static_cast<std::size_t>(row) * g_lightmapSide + col];
	r8 = static_cast<std::uint8_t>((c >> 16) & 0xFF);
	g8 = static_cast<std::uint8_t>((c >> 8) & 0xFF);
	b8 = static_cast<std::uint8_t>(c & 0xFF);
	return true;
}

inline unsigned dsiLog2Pow2(int value)
{
	unsigned n = 0;
	while ((1 << (n + 1)) <= value)
		++n;
	return n;
}

bool drawInterleavedMeshFast(const RenderInterleavedMesh& mesh)
{
	if (!mesh.data || mesh.count <= 0 || mesh.stride <= 0)
		return false;

	if (mesh.positionShort)
		return false;

	// Safety ceiling on the reused scratch buffer below: it never shrinks
	// once grown, so without a cap, one unusually large one-shot batch (a
	// big inventory/creative grid, a long chat/credits screen, ...) would
	// permanently reserve that much memory for the rest of the session --
	// a real concern on this platform's ~12-13.5MB total heap budget (see
	// DsiWorldTuning.h's own banner). 4096 vertices x 6 words/vertex x 4
	// bytes is a 96KB worst case, comfortably small against that budget;
	// anything bigger falls back to the slow path instead of growing
	// scratch further -- correct either way, just not the faster one for
	// whatever unusually large draw call hit this.
	constexpr int kMaxFastVertices = 4096;
	if (mesh.count > kMaxFastVertices)
		return false;

	GL_GLBEGIN_ENUM glPrimitive = GL_TRIANGLES;
	switch (mesh.primitive)
	{
		case RenderPrimitive::Triangles:
		case RenderPrimitive::TriangleStrip:
		case RenderPrimitive::TriangleFan:
			glPrimitive = GL_TRIANGLES;
			break;
		case RenderPrimitive::Quads:
			glPrimitive = GL_QUADS;
			break;
		default:
			return false;
	}

	const std::uint8_t* base = static_cast<const std::uint8_t*>(mesh.data) + (std::size_t)mesh.first * mesh.stride;

	// Texture residency is a per-call question (the bound texture cannot
	// change mid-call), resolved once here -- same approach as
	// dsiRepackCapturedMeshStep()'s stage 0. A requested-but-not-yet-resident
	// texture falls back to the slow path rather than packing a UV against a
	// width/height of zero.
	const DsiTexture* boundTex = mesh.hasTexture ? textureSlot(g_boundTexture) : nullptr;
	const bool texResident = boundTex && boundTex->allocated && boundTex->width > 0 && boundTex->height > 0;
	if (mesh.hasTexture && !texResident)
		return false;
	const float texW = texResident ? static_cast<float>(boundTex->width) : 0.0f;
	const float texH = texResident ? static_cast<float>(boundTex->height) : 0.0f;
	// t16 is texels * 16; DS textures are power-of-two sized, so u * width *
	// 16 is a shift (anything else keeps the multiply).
	const bool texPow2 = texResident && (boundTex->width & (boundTex->width - 1)) == 0 &&
		(boundTex->height & (boundTex->height - 1)) == 0;
	const unsigned texShiftU = texPow2 ? dsiLog2Pow2(boundTex->width) + 4u : 0u;
	const unsigned texShiftV = texPow2 ? dsiLog2Pow2(boundTex->height) + 4u : 0u;

	// Same translucency approximation as drawInterleavedMeshSlow() -- see its
	// own comment on why first+last vertex alpha is sampled, not scanned.
	if (mesh.hasColor)
	{
		std::uint8_t alphaFirst;
		std::memcpy(&alphaFirst, base + mesh.colorOffset + 3, sizeof(alphaFirst));
		std::uint8_t alphaLast = alphaFirst;
		if (mesh.count > 1)
			std::memcpy(&alphaLast, base + (std::size_t)(mesh.count - 1) * mesh.stride + mesh.colorOffset + 3, sizeof(alphaLast));
		const unsigned int alphaSum = static_cast<unsigned int>(alphaFirst) + static_cast<unsigned int>(alphaLast);
		const float averageAlpha = static_cast<float>(alphaSum) / (255.0f * 2.0f);
		g_poly.alpha31 = static_cast<std::uint8_t>(averageAlpha * 31.0f + 0.5f);
		markPolyDirty();
	}
	dsiApplyDrawState();

	const bool wantTexCoord = mesh.hasTexture; // already proven resident above
	const bool wantNormal = mesh.hasNormals;
	const std::size_t wordsPerVertex = 2 /* header + colour */
		+ (wantTexCoord ? 1u : 0u) + (wantNormal ? 1u : 0u) + 2u /* vertex16 */;

	std::uint32_t header;
	if (wantTexCoord && wantNormal)
		header = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_NORMAL, FIFO_VERTEX16);
	else if (wantTexCoord)
		header = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_NOP);
	else if (wantNormal)
		header = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_NORMAL, FIFO_VERTEX16, FIFO_NOP);
	else
		header = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_VERTEX16, FIFO_NOP, FIFO_NOP);

	// Reused scratch buffer across calls instead of a fresh heap allocation
	// every call -- this path runs every frame for the GUI, particles, the
	// held item, the block-breaking overlay and the selection box, so a
	// malloc/free per draw would undercut the saving this exists to get.
	// Never shrinks, same growth shape as RenderCapturedMesh::compiledCommands;
	// grows at most a handful of times total (to the largest batch this
	// session ever draws) and then stays put.
	static std::vector<std::uint32_t> scratch;
	const std::size_t totalWords = (std::size_t)mesh.count * wordsPerVertex;
	if (scratch.size() < totalWords)
		scratch.resize(totalWords);
	std::uint32_t* out = scratch.data();

	for (int i = 0; i < mesh.count; ++i)
	{
		const std::uint8_t* vertex = base + (std::size_t)i * mesh.stride;

		// Identical colour/lightmap combine to drawInterleavedMeshSlow()'s own
		// per-vertex loop -- kept in sync by hand, same as that function's own
		// relationship to drawCapturedMeshFast()'s per-vertex fallback.
		std::uint8_t r = 255, g = 255, b = 255;
		bool haveLightmapColor = false;
		std::uint8_t lightmapR = 255, lightmapG = 255, lightmapB = 255;
		if (mesh.hasBrightness)
		{
			const std::int32_t packedBrightness = static_cast<std::int32_t>(dsiLoadWord(vertex + mesh.brightnessOffset));
			haveLightmapColor = dsiLightmapColorPacked(packedBrightness, lightmapR, lightmapG, lightmapB);
		}
		if (mesh.hasColor)
		{
			const std::uint32_t rgbaWord = dsiLoadWord(vertex + mesh.colorOffset);
			const std::uint8_t rgba[4] = {static_cast<std::uint8_t>(rgbaWord), static_cast<std::uint8_t>(rgbaWord >> 8),
				static_cast<std::uint8_t>(rgbaWord >> 16), static_cast<std::uint8_t>(rgbaWord >> 24)};
			if (haveLightmapColor)
			{
				r = static_cast<std::uint8_t>((static_cast<int>(lightmapR) * rgba[0]) / 255);
				g = static_cast<std::uint8_t>((static_cast<int>(lightmapG) * rgba[1]) / 255);
				b = static_cast<std::uint8_t>((static_cast<int>(lightmapB) * rgba[2]) / 255);
			}
			else
			{
				r = rgba[0]; g = rgba[1]; b = rgba[2];
			}
		}
		else if (haveLightmapColor)
		{
			r = lightmapR; g = lightmapG; b = lightmapB;
		}
		// else: r=g=b=255 (white) -- same fallback as drawInterleavedMeshSlow()'s
		// final else branch, so a mesh with neither colour nor brightness still
		// gets an explicit white command instead of inheriting whatever
		// GFX_COLOR the previous draw call happened to leave latched.

		out[0] = header;
		out[1] = static_cast<std::uint32_t>(RGB15(r >> 3, g >> 3, b >> 3));
		int outIdx = 2;
		if (wantTexCoord)
		{
			const std::uint32_t uvBits[2] = {dsiLoadWord(vertex + mesh.texCoordOffset),
				dsiLoadWord(vertex + mesh.texCoordOffset + 4)};
			if (texPow2)
			{
				out[outIdx++] = static_cast<std::uint32_t>(TEXTURE_PACK(
					static_cast<t16>(dsiFloatBitsTimesPow2(uvBits[0], texShiftU)),
					static_cast<t16>(dsiFloatBitsTimesPow2(uvBits[1], texShiftV))));
			}
			else
			{
				const float uv[2] = {__builtin_bit_cast(float, uvBits[0]), __builtin_bit_cast(float, uvBits[1])};
				out[outIdx++] = static_cast<std::uint32_t>(TEXTURE_PACK(
					static_cast<t16>(floattot16(uv[0] * texW)),
					static_cast<t16>(floattot16(uv[1] * texH))));
			}
		}
		if (wantNormal)
		{
			// floattov10(n / 127): 0x1FF at +1, else (n * 512) / 127 toward zero.
			// The 3 normal bytes sit in a word of their own (word-multiple offsets).
			const std::uint32_t normalWord = dsiLoadWord(vertex + mesh.normalOffset);
			const std::int8_t normal[3] = {static_cast<std::int8_t>(normalWord), static_cast<std::int8_t>(normalWord >> 8),
				static_cast<std::int8_t>(normalWord >> 16)};
			auto toV10 = [](int n) -> int { return n >= 127 ? 0x1FF : (n * 512) / 127; };
			out[outIdx++] = static_cast<std::uint32_t>(NORMAL_PACK(toV10(normal[0]), toV10(normal[1]), toV10(normal[2])));
		}

		// floattov16(p / 256) is (v16)(p * 16) (see dsiRepackCapturedMeshStep()).
		const std::uint32_t positionBits[3] = {dsiLoadWord(vertex), dsiLoadWord(vertex + 4), dsiLoadWord(vertex + 8)};
		const std::int32_t posV16[3] = {
			static_cast<v16>(JavaArithmetic::floatTimes16ToIntBits(positionBits[0])),
			static_cast<v16>(JavaArithmetic::floatTimes16ToIntBits(positionBits[1])),
			static_cast<v16>(JavaArithmetic::floatTimes16ToIntBits(positionBits[2])),
		};
		out[outIdx++] = (static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[1])) << 16)
		       | (static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[0])) & 0xFFFFu);
		out[outIdx++] = static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[2]));

		out += wordsPerVertex;
	}

	// CACHE COHERENCY: the loop above just wrote `scratch` through the ARM9's
	// data cache -- the DMA controller that reads it next sits on the system
	// bus and does NOT go through that cache, so without an explicit
	// flush-to-RAM here it could read stale/partial data sitting in dirty
	// cache lines instead of what was just written. This matters more here
	// than for the captured-mesh path below (whose compiledCommands buffer
	// was typically written whole frames earlier, giving the cache more
	// chances to have already evicted/written it back on its own by
	// coincidence): this buffer is read back by DMA within the same
	// function call it was written in, with nothing in between to force
	// that writeback.
	DC_FlushRange(scratch.data(), totalWords * sizeof(std::uint32_t));

	glPushMatrix();
	glScalef32(kVertexScaleFixed, kVertexScaleFixed, kVertexScaleFixed);
	glBegin(glPrimitive);
	const std::uint64_t dmaWaitStartUs = PlatformCompat::getMonotonicMicros();
	while (dmaBusy(0) || dmaBusy(1) || dmaBusy(2) || dmaBusy(3))
		;
	dmaSetParams(0, scratch.data(), (void*)&GFX_FIFO, DMA_FIFO | static_cast<std::uint32_t>(totalWords));
	while (dmaBusy(0))
		;
	dsiRecordDmaWait((long long)(PlatformCompat::getMonotonicMicros() - dmaWaitStartUs));
	glEnd();
	glPopMatrix(1);

	return true;
}

// Dispatcher every call site in the engine actually reaches (via
// renderDrawInterleaved() below): try the packed-DMA path first, fall back
// to the per-vertex path for anything drawInterleavedMeshFast() declined.
bool drawInterleavedMesh(const RenderInterleavedMesh& mesh)
{
	if (drawInterleavedMeshFast(mesh))
		return true;
	return drawInterleavedMeshSlow(mesh);
}

} // namespace

// renderStaticMeshCreate/Destroy/Compile/Draw are NOT defined here: they are
// the generic platform/RenderStaticMesh.cpp implementation (shared by every
// backend that doesn't set PLATFORM_PERSISTENT_RENDER_MESH -- DSi doesn't;
// see PlatformConfig.h). platform/RenderStaticMesh.cpp is compiled
// unconditionally by Makefile.game's SOURCEDIRS (it has no per-backend
// filename suffix, so the RenderAPI_(PC|GL|GX_WII|GS_PS2).cpp exclusion
// grep never touches it). Defining them again here previously duplicated
// those four symbols and would fail at link time with a multiple-definition
// error against RenderStaticMesh.cpp's copies -- removed rather than kept as
// a second, coincidentally-identical implementation.

bool renderDrawInterleaved(const RenderInterleavedMesh& mesh)
{
	return drawInterleavedMesh(mesh);
}

// Verbatim byte-copy of the source interleaved buffer -- deliberately NOT
// pre-converting position here (see dsiRepackCapturedMeshStep() below for
// where that actually happens and why not here). This function has two
// different callers with two different expectations of its output format,
// and only one of them wants a converted result:
//   * platform/RenderStaticMesh.cpp's renderStaticMeshCompile(), for a
//     FINISHED mesh a caller is about to start replaying every frame --
//     this is the one dsiRepackCapturedMeshStep() targets, but it does so
//     as an explicit extra step the caller takes AFTER this returns (see
//     WorldRendererDsi.cpp's dsiBuildRendererStep()), not inside here.
//   * Tessellator::capture() (Tessellator.cpp), used by
//     WorldRendererDsi.cpp's incremental chunk builder purely to pull one
//     BOUNDED STEP's worth of vertices out of the live Tessellator buffer
//     into a vector it accumulates across many steps (dsiBuildRawBuffer) --
//     then re-wraps that accumulated buffer as a fresh RenderInterleavedMesh
//     with hardcoded stride/offsets (32/12/20/28, Tessellator's own fixed
//     layout) and feeds it back through renderStaticMeshCompile(). If this
//     function pre-converted position, that reused raw buffer would already
//     be in the converted format and the hardcoded offsets/stride on the
//     second pass would misread it -- silently, since both are just
//     same-sized int32 words to memcpy. Keeping this a pure byte mirror
//     keeps both callers' existing assumptions intact.
bool renderCaptureInterleaved(const RenderInterleavedMesh& mesh, RenderCapturedMesh& out, bool append)
{
	if (!mesh.data || mesh.count <= 0 || mesh.stride <= 0)
		return false;

	if (!append)
		out.clear();

	const std::size_t bytes = (std::size_t)mesh.count * mesh.stride;
	const std::size_t words = (bytes + sizeof(std::int32_t) - 1) / sizeof(std::int32_t);
	const std::size_t oldSize = out.raw.size();
	// A quarter more, not the doubling resize() would pick: a big section's
	// build buffer (~100-200 KB) needed old + twice its size in one piece.
	const std::size_t need = oldSize + words;
	if (need > out.raw.capacity())
	{
		std::size_t grown = need + (need >> 2);
		grown = (grown + 255u) & ~static_cast<std::size_t>(255u);
		if (!dsiHeapCanTake(grown * sizeof(std::int32_t) + 256u))
		{
#if defined(DSI_NTR_BUILD)
			if (!dsiHeapCanTake(need * sizeof(std::int32_t) + 256u))
				return false;
			grown = need;
#else
			grown = need;
#endif
		}
		out.raw.reserve(grown);
	}
	// Appended by insert(): resize() zero-filled the new words before the copy
	// overwrote them (an emulated-ARM9 profile of a village: 4.9% of a
	// section build). The vertices are whole 32-bit words (every field of the
	// interleaved layout is), so the copy is the same bytes.
	{
		const std::int32_t* src = reinterpret_cast<const std::int32_t*>(
			static_cast<const std::uint8_t*>(mesh.data) + (std::size_t)mesh.first * mesh.stride);
		if ((bytes & 3u) == 0)
			out.raw.insert(out.raw.end(), src, src + words);
		else
		{
			out.raw.resize(need);
			std::memcpy(out.raw.data() + oldSize, src, bytes);
		}
	}

	out.vertexCount += mesh.count;
	out.stride = mesh.stride;
	out.primitive = mesh.primitive;
	out.positionShort = mesh.positionShort;
	out.hasTexture = mesh.hasTexture;
	out.texCoordOffset = mesh.texCoordOffset;
	out.hasColor = mesh.hasColor;
	out.colorOffset = mesh.colorOffset;
	out.hasNormals = mesh.hasNormals;
	out.normalOffset = mesh.normalOffset;
	out.hasBrightness = mesh.hasBrightness;
	out.brightnessOffset = mesh.brightnessOffset;
	// positionIsV16 deliberately left at its default (false): see the
	// function banner above and dsiRepackCapturedMeshStep() below.

	return true;
}

// Converts a captured mesh's position field from float3 to an already-GPU-
// native v16 triple, and its texcoord field from normalized float2 to t16
// texel-space, in place -- called only by WorldRendererDsi.cpp, only on a
// section's finished, about-to-be-published mesh (dsiStagingMesh[pass].captured
// right after renderStaticMeshCompile() succeeds), never on the intermediate
// per-step buffers renderCaptureInterleaved() above also serves. Safe to call
// blind: positionIsV16/texCoordIsT16 make each half idempotent, and position
// is always exactly the first 12 bytes of every vertex in this engine's
// interleaved convention (there is no separate "position offset" field
// anywhere in RenderAPI.h -- drawInterleavedMesh() itself always reads it
// from vertex+0), so this changes nothing about the mesh's stride or any
// other field's offset: 3 floats in, 3 pre-widened v16 ints out, both exactly
// 12 bytes (texcoord: 2 floats/2 t16 ints, same idea).
//
// Why this matters: floattov16()/floattot16() (nds/arm9/videoGL.h: `(v16)((n)
// * (1<<12))`) are genuine float multiplies -- soft-float on this ARM9, which
// has no FPU at all (arm946e-s+nofp) -- and drawInterleavedMesh()'s
// glVertex3f()/glTexCoord2f() do that same work (position: 3 multiplies via
// kInvVertexScale then floattov16 again inside libnds; texcoord: scaled by
// the CURRENTLY BOUND texture's width/height, libnds's videoGL.c) for EVERY
// vertex, EVERY frame a mesh is drawn. A captured terrain section's geometry
// never changes between this call and the next rebuild (a block edit, or the
// section streaming in/out of render distance) -- typically hundreds of
// frames later -- so paying both conversions once here instead of every one
// of those frames is a straight win with no behaviour change: glVertex3v16()/
// glTexCoord2t16() (libnds's own doc comment on glVertex3f(): "Float version!
// Please, use glVertex3v16() instead.") reproduce the identical GPU-side
// value the float calls would have computed fresh each time. Texcoord is only
// safe to bake in here because the caller already confirmed this mesh is
// always drawn against terrainTextureId specifically (RenderExtraTerrainMeshes'
// CTM overlays rebind a different texture per group and must stay on the
// float glTexCoord2f() path instead -- see RenderCapturedMesh::texCoordIsT16's
// own comment) -- guarded on that texture actually being resident (width/
// height known); failing safe (leaving the float path in place) rather than
// baking in a bogus 0x0 scale is worth the one check.
//
// Once both conversions are done, also pre-packs the mesh's per-vertex GX
// FIFO command stream, so replaying it every frame is a single DMA transfer
// straight into the geometry engine's command port instead of this file's own
// per-vertex libnds call sequence in drawCapturedMeshFast() below
// (glColor3b()/glTexCoord2t16()/glVertex3v16(), each a real ARM9 function
// call with its own argument packing, run vertexCount times EVERY frame a
// section is drawn). Validated two ways before writing this, not guessed:
//   (1) libnds's own headers give the exact on-the-wire format the FIFO
//       register (GFX_FIFO, nds/arm9/video.h) expects: FIFO_COMMAND_PACK()
//       (nds/arm9/videoGL.h) packs up to 4 command IDs into one header word
//       (one byte per queued command, REG2ID()'d from each command
//       register's own address), immediately followed by each command's
//       parameter words in order -- COLOR takes 1 (glColor3b()'s
//       RGB15(r>>3,g>>3,b>>3)), TEX_COORD takes 1 (glTexCoord2t16()'s
//       TEXTURE_PACK(u,v)), VERTEX16 takes 2 (glVertex3v16()'s
//       ((u32)(u16)y<<16)|(x&0xFFFF) then z), NOP takes 0 -- so one
//       COLOR+TEX_COORD+VERTEX16+NOP record is exactly 5 words: the header
//       plus those 4 real parameter words.
//   (2) ClassiCube's own shipped, working DS/DSi backend
//       (github.com/ClassiCube/ClassiCube, src/nds/Graphics_NDS.c's
//       PreprocessTexturedVertices()/DSTexturedVertex/CallDrawList())
//       independently implements this exact technique, on the exact same
//       hardware, confirming both the format above and that this is a
//       real, proven win rather than a hopeful guess -- including the
//       detail that follows: ClassiCube's CallDrawList() does NOT go
//       through libnds's own glCallList() (which expects a leading word-
//       count prefix inside the list itself, since it can't otherwise know
//       how long a caller-built list is); it DMAs the pre-packed buffer
//       straight into GFX_FIFO via dmaSetParams(..., DMA_FIFO | wordCount),
//       passing the already-known word count directly instead of paying
//       for a prefix word this call site never needs. drawCapturedMeshFast()
//       below mirrors that exact DMA call, not glCallList().
//
// Build-time counterpart to dsiRepackCapturedMeshStep()'s stage 0 below --
// same conversion (kInvVertexScale/floattov16/floattot16, same texture-
// residency gate), callable before a vertex is ever captured instead of
// only after. Tessellator.cpp's fast axis-aligned face emitters use this
// (via the dsi/DsiEarlyInit.h declaration, the usual cross-platform-code-
// calls-a-DSi-only-free-function precedent this file already has several
// of -- dsiTextureVramBytes() chief among them) so an eligible quad can be
// written already-converted, skipping stage 0 -- and the one scheduler
// call it still costs even when every per-vertex branch inside it is a
// no-op -- entirely for that quad's vertices.
bool dsiResidentTextureSize(int textureId, int& width, int& height)
{
	const DsiTexture* tex = textureSlot(textureId);
	if (!tex || !tex->allocated || tex->width <= 0 || tex->height <= 0)
		return false;
	width = tex->width;
	height = tex->height;
	return true;
}

bool dsiPackFastTerrainVertex(int terrainTextureId, float x, float y, float z, float u, float v,
	std::int32_t outPosV16[3], std::int32_t outUvT16[2])
{
	const DsiTexture* terrainTex = textureSlot(terrainTextureId);
	const bool texResident = terrainTex && terrainTex->allocated && terrainTex->width > 0 && terrainTex->height > 0;
	if (!texResident)
		return false;

	outPosV16[0] = floattov16(x * kInvVertexScale);
	outPosV16[1] = floattov16(y * kInvVertexScale);
	outPosV16[2] = floattov16(z * kInvVertexScale);
	outUvT16[0] = floattot16(u * static_cast<float>(terrainTex->width));
	outUvT16[1] = floattot16(v * static_cast<float>(terrainTex->height));
	return true;
}

// Tiled counterpart of dsiPackFastTerrainVertex(): same v16 position, but the
// UV is in TILES of tile's own repeating texture (dsiEnsureTerrainTile()),
// converted to that texture's t16 texel space -- a run of W blocks spans
// 0..W tiles and the hardware repeats the tile once per block. Fails (caller
// falls back to unmerged faces) unless that tile texture is ready.
//
// outTag is what the vertex's word 6 must hold (RenderCapturedMesh::
// tileTagged): the tile plus the cache epoch it was emitted under, so the
// compile can tell a quad whose tile texture has since been dropped.
bool dsiPackTiledTerrainVertex(int atlasName, int tile, float x, float y, float z, float uTiles, float vTiles,
	std::int32_t outPosV16[3], std::int32_t outUvT16[2], std::uint32_t& outTag)
{
	if (tile < 0 || tile > 255 || g_tileCache.atlasName != atlasName || g_tileCache.state[tile] <= 0)
		return false;
	outTag = (static_cast<std::uint32_t>(g_tileCache.epoch) << 16) | static_cast<std::uint32_t>(tile + 1);
	const float texels = static_cast<float>(g_tileCache.tileSize);
	outPosV16[0] = floattov16(x * kInvVertexScale);
	outPosV16[1] = floattov16(y * kInvVertexScale);
	outPosV16[2] = floattov16(z * kInvVertexScale);
	outUvT16[0] = floattot16(uTiles * texels);
	outUvT16[1] = floattot16(vTiles * texels);
	return true;
}

bool dsiTiledTerrainTag(int atlasName, int tile, std::uint32_t& outTag, int& outTexels)
{
	if (tile < 0 || tile > 255 || g_tileCache.atlasName != atlasName || g_tileCache.state[tile] <= 0)
		return false;
	outTag = (static_cast<std::uint32_t>(g_tileCache.epoch) << 16) | static_cast<std::uint32_t>(tile + 1);
	outTexels = static_cast<int>(g_tileCache.tileSize);
	return true;
}

namespace
{

using DsiGroups = DsiCompiledGroups;
constexpr int kDsiFaceOther = 6;     // not axis-aligned: always drawn, culled by the GPU
constexpr int kDsiFaceTwoSided = 7;  // two-sided quads (kDsiTwoSidedQuadTag): drawn with culling off
static_assert(DsiGroups::kFaceCount == 8, "face groups: 6 axis faces, other, two-sided");
// Half a section (8 blocks) in v16 units: the cluster split point per axis.
constexpr std::int32_t kDsiClusterSplitV16 = 8 * 16;

// Face of one quad from its 4 v16 positions: 0/1 = +X/-X, 2/3 = +Y/-Y,
// 4/5 = +Z/-Z (face >> 1 is the axis, odd means the negative direction),
// kDsiFaceOther for anything not exactly axis-aligned. outPlane receives the
// plane coordinate along that axis.
//
// Same classification as PS2's ps2_mesh_sort_faces() (Ps2MeshSort.cpp), just
// on integers: the outward normal is (p1-p0)x(p2-p0) -- Minecraft winds every
// face so that this points away from the block (verified there against
// RenderBlocks::renderTopFace/renderBottomFace), and it is the same winding
// the GPU's POLY_CULL_BACK keys on, so "points away from the eye" here means
// exactly "the GPU would have culled it". The visibility test that consumes
// this is pure geometry. A quad only gets an axis face when the other two
// normal components are exactly zero AND all four corners share the plane
// coordinate -- v16 positions are exact integers for every block-aligned
// face, so anything that fails this (crossed plants, torches' slanted faces,
// a non-planar lava surface, a degenerate first triangle) lands in the
// "other" face, which is always drawn: misclassifying can only cost a skip,
// never drop a visible face. 64-bit products: positions are 16-bit values
// widened to int32, so a product of two differences can exceed int32 in
// principle even though section-local terrain never gets close.
PLATFORM_NTR_ARM_CODE int dsiClassifyQuadFace(const std::int32_t p[4][3], std::int32_t& outPlane)
{
	// A face needs all four corners on one plane coordinate; for those the
	// other two components of the normal are zero by construction and the
	// remaining one is the 2D cross product of the first two edges -- the
	// same answer as the full cross product, from two 32x32->64 products
	// instead of six. A quad that shares a coordinate on no axis is "other".
	for (int axis = 0; axis < 3; ++axis)
	{
		const std::int32_t plane = p[0][axis];
		if (p[1][axis] != plane || p[2][axis] != plane || p[3][axis] != plane)
			continue;
		// The other two axes, in cyclic order (x: y z, y: z x, z: x y), so the
		// sign matches the (p1-p0)x(p2-p0) component along this axis.
		const int u = axis == 2 ? 0 : axis + 1;
		const int v = u == 2 ? 0 : u + 1;
		const std::int64_t normal =
			static_cast<std::int64_t>(p[1][u] - p[0][u]) * static_cast<std::int64_t>(p[2][v] - p[0][v]) -
			static_cast<std::int64_t>(p[1][v] - p[0][v]) * static_cast<std::int64_t>(p[2][u] - p[0][u]);
		if (normal == 0)
			return kDsiFaceOther;
		outPlane = plane;
		return axis * 2 + (normal > 0 ? 0 : 1);
	}
	return kDsiFaceOther;
}

// The GX COLOR word one vertex compiles to: the texture x lightmap x tint
// combine drawCapturedMeshFast()'s per-vertex fallback does at draw time (see
// that loop's comments for why each branch exists), shared by both compile
// formats so they cannot drift apart. A vertex with neither colour nor
// lightmap compiles to explicit white, never to "whatever GFX_COLOR held".
// count words of a captured vertex. The buffer is std::int32_t-backed and the
// stride and field offsets are word multiples, so these are aligned loads --
// std::memcpy from a byte pointer is a libgcc memcpy call on this ARMv5 (no
// unaligned access to inline it with): ~850k calls, 12% of the instructions of
// a 72-section build in an ARM-emulated profile. memcpy stays the fallback for
// a pointer that is not word-aligned after all.
inline void dsiLoadVertexWords(std::int32_t* out, const std::uint8_t* field, int count)
{
	if ((reinterpret_cast<std::uintptr_t>(field) & 3u) == 0u)
	{
		const std::int32_t* words = static_cast<const std::int32_t*>(__builtin_assume_aligned(field, 4));
		for (int i = 0; i < count; ++i)
			out[i] = words[i];
	}
	else
	{
		std::memcpy(out, field, static_cast<std::size_t>(count) * sizeof(std::int32_t));
	}
}

std::uint32_t dsiCompiledVertexColorUncached(const RenderCapturedMesh& mesh, const std::uint8_t* vertex);

// The colour word a compiled vertex gets is a function of its brightness word,
// its colour word and the lightmap table, and consecutive vertices nearly
// always share both words (every vertex of a terrain quad does): the last
// answer is kept, keyed on those words, the mesh's field layout and the
// lightmap generation, instead of redoing the soft-float lightmap lookup and
// three divisions per vertex.
// Day and night without rebuilding meshes (log 2d4032ef: the lightmap was
// pinned to daylight because its colours are baked into compiled terrain,
// so nights looked like noon). GX's COLOR parameter only uses bits 0-14;
// a lit compiled colour carries in bits 15-22 the lightmap cell it was
// looked up in (sky << 4 | block) and in bits 23-31 its unlit base colour,
// as 1 + an index into this palette (0 = untagged). When the table moves
// with the time of day, dsiRelightCompiledMesh() walks a mesh's command
// words and recomputes each tagged colour from those two -- a few
// instructions per colour, where a rebuild was ~75 ms per section.
constexpr unsigned kDsiBasePaletteSize = 511;
std::uint32_t g_dsiBasePalette[kDsiBasePaletteSize]; // 0x00RRGGBB
std::uint16_t g_dsiBasePaletteHash[1024];             // palette index + 1, 0 = empty
unsigned g_dsiBasePaletteCount = 0;

// The tag (1 + palette index) of an unlit colour, 0 once the palette is full.
inline unsigned dsiBasePaletteTag(std::uint32_t rgb)
{
	unsigned slot = (rgb * 2654435761u) >> 22;
	for (unsigned probe = 0; probe < 1024u; ++probe, slot = (slot + 1u) & 1023u)
	{
		const unsigned entry = g_dsiBasePaletteHash[slot];
		if (entry == 0u)
		{
			if (g_dsiBasePaletteCount >= kDsiBasePaletteSize)
				return 0u;
			g_dsiBasePalette[g_dsiBasePaletteCount] = rgb;
			g_dsiBasePaletteHash[slot] = static_cast<std::uint16_t>(++g_dsiBasePaletteCount);
			return g_dsiBasePaletteCount;
		}
		if (g_dsiBasePalette[entry - 1u] == rgb)
			return entry;
	}
	return 0u;
}

inline std::uint32_t dsiLitColor15(std::uint32_t lm, unsigned r8, unsigned g8, unsigned b8)
{
	// The table is 0xAARRGGBB (EntityRenderer::updateLightmap()).
	const unsigned lr = (lm >> 16) & 0xFFu, lg = (lm >> 8) & 0xFFu, lb = lm & 0xFFu;
	const unsigned r = (lr * r8 + 255u) >> 8;
	const unsigned g = (lg * g8 + 255u) >> 8;
	const unsigned b = (lb * b8 + 255u) >> 8;
	return static_cast<std::uint32_t>(RGB15(r >> 3, g >> 3, b >> 3));
}

std::uint32_t dsiCompiledColorWords(const std::uint8_t rgba[4], bool hasBrightness, std::int32_t packed);

std::uint32_t dsiCompiledVertexColor(const RenderCapturedMesh& mesh, const std::uint8_t* vertex)
{
	std::uint8_t rgba[4] = {255, 255, 255, 255};
	if (mesh.hasColor)
	{
		const std::uint32_t w = dsiLoadWord(vertex + mesh.colorOffset);
		rgba[0] = static_cast<std::uint8_t>(w);
		rgba[1] = static_cast<std::uint8_t>(w >> 8);
		rgba[2] = static_cast<std::uint8_t>(w >> 16);
		rgba[3] = static_cast<std::uint8_t>(w >> 24);
	}
	const std::int32_t packed = mesh.hasBrightness ? static_cast<std::int32_t>(dsiLoadWord(vertex + mesh.brightnessOffset)) : 0;
	return dsiCompiledColorWords(rgba, mesh.hasBrightness, packed);
}

// The same answer from the words themselves (the direct emitter has no
// vertex to point at).
std::uint32_t dsiCompiledColorWords(const std::uint8_t rgba[4], bool hasBrightness, std::int32_t packed)
{
	if (!hasBrightness || g_lightmapSide != 16)
	{
		// Lighting off (no lightmap table): the vertex's own colour, five bits
		// a channel -- nothing to look up.
		return static_cast<std::uint32_t>(RGB15(rgba[0] >> 3, rgba[1] >> 3, rgba[2] >> 3));
	}
	// Lighting on: the 16x16 table entry for the packed (sky << 20) |
	// (block << 4) word, in integers -- the same cell lightmapColorAt()
	// picks with two soft-float conversions and a float multiply per axis.
	// Neighbouring vertices mostly repeat the last one's colour and light:
	// one remembered answer skips the palette hash probe and the combine.
	static std::uint32_t s_lastRgb = 0xFFFFFFFFu;
	static std::int32_t s_lastPacked = 0;
	static std::uint32_t s_lastGen = 0;
	static std::uint32_t s_lastColor = 0;
	const std::uint32_t rgbKey = (static_cast<std::uint32_t>(rgba[0]) << 16) |
		(static_cast<std::uint32_t>(rgba[1]) << 8) | rgba[2];
	if (rgbKey == s_lastRgb && packed == s_lastPacked && s_lastGen == g_lightmapGeneration)
		return s_lastColor;
	int col = (((packed & 0xffff) * 15) + 128) >> 8;
	int row = ((((packed >> 16) & 0xffff) * 15) + 128) >> 8;
	if (col > 15) col = 15;
	if (row > 15) row = 15;
	const unsigned cell = static_cast<unsigned>(row) * 16u + static_cast<unsigned>(col);
	const std::uint32_t lm = g_lightmapColors[cell];
	const unsigned tag = dsiBasePaletteTag(rgbKey);
	const std::uint32_t color = dsiLitColor15(lm, rgba[0], rgba[1], rgba[2]) | (cell << 15) | (tag << 23);
	s_lastRgb = rgbKey;
	s_lastPacked = packed;
	s_lastGen = g_lightmapGeneration;
	s_lastColor = color;
	return color;
}

// Recolours a compiled mesh's tagged COLOR words against the current
// lightmap (see dsiBasePaletteTag()). The words are packed GX records --
// a header of four command ids, then each command's parameters -- walked
// with the parameter counts of the commands the compiler writes; anything
// else stops the walk (the mesh keeps its colours). Returns the words
// walked.
std::uint32_t dsiRelightCompiledMesh(RenderCapturedMesh& mesh)
{
	++g_dsiCompiledWriteSerial;
	mesh.dsiLightGen = g_lightmapGeneration;
	if (g_lightmapSide != 16)
		return 0;
	std::uint32_t* const words = mesh.compiledCommands.data();
	const std::uint32_t count = static_cast<std::uint32_t>(mesh.compiledCommands.size());
	const std::uint32_t* const table = g_lightmapColors.data();
	// Neighbouring COLOR words mostly repeat one base colour and light cell
	// (a merged face's corners, a run of faces in one light): the last
	// tag+cell's colour is reused instead of recomputed (same value).
	std::uint32_t lastKey = 0xFFFFFFFFu, lastColor = 0;
	std::uint32_t i = 0;
	while (i < count)
	{
		const std::uint32_t header = words[i++];
		for (unsigned k = 0; k < 4u; ++k)
		{
			const unsigned id = (header >> (8u * k)) & 0xFFu;
			switch (id)
			{
				case 0x00: // NOP
				case 0x41: // END
					break;
				case 0x20: // COLOR
				{
					if (i >= count)
						return i;
					const std::uint32_t word = words[i];
					const unsigned tag = word >> 23;
					if (tag != 0u && tag <= g_dsiBasePaletteCount)
					{
						const std::uint32_t key = word >> 15;
						if (key != lastKey)
						{
							const unsigned cell = key & 0xFFu;
							const std::uint32_t rgb = g_dsiBasePalette[tag - 1u];
							lastColor = dsiLitColor15(table[cell], (rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
							lastKey = key;
						}
						words[i] = lastColor | (word & 0xFFFF8000u);
					}
					++i;
					break;
				}
				case 0x23: // VTX_16
					i += 2;
					break;
				case 0x21: case 0x22: case 0x24: case 0x25: case 0x26: case 0x27: case 0x28:
				case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x40:
					i += 1;
					break;
				default:
					return i;
			}
		}
	}
	return i;
}

// Dynamic lights (Video option, off by default). Nothing in the world's
// light changes: the compiled terrain meshes near the light are recoloured in
// place, each corner from its distance to the light (the light grades across
// a merged face: with the option on every corner carries its own COLOR,
// g_dsiDynLightCompile), the same walk the daylight recolour does.
bool g_dsiDynLightCompile = false;
// Whether the section being built lies where the light can reach it (plus
// one section of margin): only there do its quads get a colour per corner.
// Elsewhere a quad keeps one colour (smaller mesh, less GX data every frame,
// faster build); if the light comes near later, it still lights per face
// until the section is rebuilt, as sections built before the light was held.
bool g_dsiDynSectionInReach = true;
inline bool dsiDynCompileOn() { return g_dsiDynLightCompile && g_dsiDynSectionInReach; }
std::uint32_t g_dsiDynLightKey = 0;       // 0: no dynamic light this frame
std::int32_t g_dsiDynLightX = 0, g_dsiDynLightY = 0, g_dsiDynLightZ = 0, g_dsiDynLightLevel = 0;
std::int32_t g_dsiDrawOriginX = 0, g_dsiDrawOriginY = 0, g_dsiDrawOriginZ = 0;
bool g_dsiDrawOriginValid = false;

namespace
{
// The key a mesh drawn at the current origin should carry: the light's, when
// its section lies within the light's reach, else 0.
inline std::uint32_t dsiDynKeyForDraw()
{
	if (g_dsiDynLightKey == 0 || !g_dsiDrawOriginValid)
		return 0;
	const std::int32_t L = g_dsiDynLightLevel;
	auto axisGap = [](std::int32_t p, std::int32_t lo) -> std::int32_t
	{
		return p < lo ? lo - p : (p > lo + 16 ? p - (lo + 16) : 0);
	};
	const std::int32_t gap = axisGap(g_dsiDynLightX, g_dsiDrawOriginX) + axisGap(g_dsiDynLightY, g_dsiDrawOriginY) +
		axisGap(g_dsiDynLightZ, g_dsiDrawOriginZ);
	return gap < L - 1 ? g_dsiDynLightKey : 0u; // as far as it raises a corner by one level
}

inline std::int32_t dsiSext10(std::uint32_t v)
{
	return static_cast<std::int32_t>(v << 22) >> 22;
}
}

// dsiRelightCompiledMesh() plus the dynamic light: the walk keeps the current
// vertex position (section-local, 1/16 block) and gives each COLOR word the
// light at the vertex it precedes. dynKey 0: the light is gone from here.
//
// Cost (user request: as little as possible, the plain DS included): a light
// that only moved rewalks just the clusters (8 a mesh, DsiCompiledGroups) it
// reaches now or had reached, not the whole mesh; a mesh it never reaches is
// not walked at all (dsiDynKeyForDraw()); per vertex it is three
// subtractions, three absolute values and a table read.
namespace
{
struct DsiDynWalk
{
	std::int32_t lx, ly, lz, L;
	const std::uint32_t* table;
};

// Walks [begin, end) -- a group's words: whole records, each opening with a
// full VTX_16 position before any partial vertex command.
std::uint32_t dsiDynWalkRange(std::uint32_t* words, std::uint32_t begin, std::uint32_t end, const DsiDynWalk& w,
	bool rewriteAll)
{
	std::int32_t px = 0, py = 0, pz = 0;
	std::uint32_t colorAt = 0xFFFFFFFFu;
	std::uint32_t lastKey = 0xFFFFFFFFu, lastColor = 0; // see dsiRelightCompiledMesh()
	std::uint32_t i = begin;
	while (i < end)
	{
		const std::uint32_t header = words[i++];
		for (unsigned k = 0; k < 4u; ++k)
		{
			const unsigned id = (header >> (8u * k)) & 0xFFu;
			bool vertex = false;
			switch (id)
			{
				case 0x00: case 0x41:
					break;
				case 0x20: // COLOR: coloured once its vertex is known
					colorAt = i++;
					break;
				case 0x23: // VTX_16
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					py = static_cast<std::int16_t>(words[i] >> 16);
					pz = static_cast<std::int16_t>(words[i + 1] & 0xFFFFu);
					i += 2;
					vertex = true;
					break;
				case 0x24: // VTX_10
					px = dsiSext10(words[i]) << 6;
					py = dsiSext10(words[i] >> 10) << 6;
					pz = dsiSext10(words[i] >> 20) << 6;
					++i;
					vertex = true;
					break;
				case 0x25: // VTX_XY
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					py = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x26: // VTX_XZ
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					pz = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x27: // VTX_YZ
					py = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					pz = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x28: // VTX_DIFF (1/8 of a v16 unit)
					px += dsiSext10(words[i]) >> 3;
					py += dsiSext10(words[i] >> 10) >> 3;
					pz += dsiSext10(words[i] >> 20) >> 3;
					++i;
					vertex = true;
					break;
				case 0x21: case 0x22: case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x40:
					++i;
					break;
				default:
					return i - begin;
			}
			if (vertex && colorAt != 0xFFFFFFFFu)
			{
				const std::uint32_t word = words[colorAt];
				const unsigned tag = word >> 23;
				if (tag != 0u && tag <= g_dsiBasePaletteCount)
				{
					unsigned cell = (word >> 15) & 0xFFu;
					const std::int32_t dx = px - w.lx, dy = py - w.ly, dz = pz - w.lz;
					const std::int32_t dyn = w.L -
						(((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) + (dz < 0 ? -dz : dz) + 8) >> 4);
					if (dyn > static_cast<std::int32_t>(cell & 15u))
						cell = (cell & 0xF0u) | static_cast<unsigned>(dyn);
					else if (!rewriteAll)
					{
						// Out of the light's reach in a cluster it had not lit:
						// the word already holds its own light.
						colorAt = 0xFFFFFFFFu;
						continue;
					}
					const std::uint32_t key = tag << 8 | cell;
					if (key != lastKey)
					{
						const std::uint32_t rgb = g_dsiBasePalette[tag - 1u];
						lastColor = dsiLitColor15(w.table[cell], (rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
						lastKey = key;
					}
					words[colorAt] = lastColor | (word & 0xFFFF8000u);
				}
				colorAt = 0xFFFFFFFFu;
			}
		}
	}
	return i - begin;
}

// dsiDynWalkRange()'s decode of [begin, end), kept: for each COLOR word that
// gets a colour, its index and the position of the vertex it is coloured at
// (the same vertex the walk uses -- the first after it; a COLOR overwritten by
// another before any vertex is never coloured and is left out). Three words a
// site: index, x | y << 16, z.
void dsiDynCollectSites(const std::uint32_t* words, std::uint32_t begin, std::uint32_t end, std::vector<std::uint32_t>& sites)
{
	std::int32_t px = 0, py = 0, pz = 0;
	std::uint32_t colorAt = 0xFFFFFFFFu;
	std::uint32_t i = begin;
	while (i < end)
	{
		const std::uint32_t header = words[i++];
		for (unsigned k = 0; k < 4u; ++k)
		{
			const unsigned id = (header >> (8u * k)) & 0xFFu;
			bool vertex = false;
			switch (id)
			{
				case 0x00: case 0x41:
					break;
				case 0x20:
					colorAt = i++;
					break;
				case 0x23:
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					py = static_cast<std::int16_t>(words[i] >> 16);
					pz = static_cast<std::int16_t>(words[i + 1] & 0xFFFFu);
					i += 2;
					vertex = true;
					break;
				case 0x24:
					px = dsiSext10(words[i]) << 6;
					py = dsiSext10(words[i] >> 10) << 6;
					pz = dsiSext10(words[i] >> 20) << 6;
					++i;
					vertex = true;
					break;
				case 0x25:
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					py = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x26:
					px = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					pz = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x27:
					py = static_cast<std::int16_t>(words[i] & 0xFFFFu);
					pz = static_cast<std::int16_t>(words[i] >> 16);
					++i;
					vertex = true;
					break;
				case 0x28:
					px += dsiSext10(words[i]) >> 3;
					py += dsiSext10(words[i] >> 10) >> 3;
					pz += dsiSext10(words[i] >> 20) >> 3;
					++i;
					vertex = true;
					break;
				case 0x21: case 0x22: case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x40:
					++i;
					break;
				default:
					return;
			}
			if (vertex && colorAt != 0xFFFFFFFFu)
			{
				sites.push_back(colorAt);
				sites.push_back((static_cast<std::uint32_t>(px) & 0xFFFFu) | (static_cast<std::uint32_t>(py) << 16));
				sites.push_back(static_cast<std::uint32_t>(pz));
				colorAt = 0xFFFFFFFFu;
			}
		}
	}
}

// dsiDynWalkRange() over the kept sites [first, last) of one group: the same
// colour for every site, without decoding the commands again.
void dsiDynWalkSites(std::uint32_t* words, const std::uint32_t* sites, std::uint32_t first, std::uint32_t last,
	const DsiDynWalk& w, bool rewriteAll)
{
	std::uint32_t lastKey = 0xFFFFFFFFu, lastColor = 0;
	for (std::uint32_t s = first; s < last; ++s)
	{
		const std::uint32_t* site = sites + s * 3u;
		const std::uint32_t at = site[0];
		const std::uint32_t word = words[at];
		const unsigned tag = word >> 23;
		if (tag == 0u || tag > g_dsiBasePaletteCount)
			continue;
		unsigned cell = (word >> 15) & 0xFFu;
		const std::int32_t dx = static_cast<std::int16_t>(site[1] & 0xFFFFu) - w.lx;
		const std::int32_t dy = static_cast<std::int16_t>(site[1] >> 16) - w.ly;
		const std::int32_t dz = static_cast<std::int32_t>(site[2]) - w.lz;
		const std::int32_t dyn = w.L - (((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) + (dz < 0 ? -dz : dz) + 8) >> 4);
		if (dyn > static_cast<std::int32_t>(cell & 15u))
			cell = (cell & 0xF0u) | static_cast<unsigned>(dyn);
		else if (!rewriteAll)
			continue;
		const std::uint32_t key = tag << 8 | cell;
		if (key != lastKey)
		{
			const std::uint32_t rgb = g_dsiBasePalette[tag - 1u];
			lastColor = dsiLitColor15(w.table[cell], (rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
			lastKey = key;
		}
		words[at] = lastColor | (word & 0xFFFF8000u);
	}
}

// Clusters (bit c) whose quads lie within the light's reach.
std::uint8_t dsiDynClustersInReach(const DsiCompiledGroups& t, const DsiDynWalk& w)
{
	const std::int32_t reach = (w.L - 1) * 16 + 8;
	auto gap = [](std::int32_t p, std::int32_t lo, std::int32_t hi) -> std::int32_t
	{
		return p < lo ? lo - p : (p > hi ? p - hi : 0);
	};
	std::uint8_t mask = 0;
	for (int c = 0; c < DsiCompiledGroups::kClusterCount; ++c)
	{
		if (t.clusterMin[c][0] > t.clusterMax[c][0])
			continue;
		const std::int32_t d = gap(w.lx, t.clusterMin[c][0], t.clusterMax[c][0]) +
			gap(w.ly, t.clusterMin[c][1], t.clusterMax[c][1]) + gap(w.lz, t.clusterMin[c][2], t.clusterMax[c][2]);
		if (d < reach)
			mask |= static_cast<std::uint8_t>(1u << c);
	}
	return mask;
}
}

std::uint32_t dsiRelightCompiledMeshDyn(RenderCapturedMesh& mesh, std::uint32_t dynKey)
{
	const bool daylightMoved = mesh.dsiLightGen != g_lightmapGeneration;
	if (dynKey == 0 && (daylightMoved || mesh.dsiGroups.empty() || mesh.dsiDynLitClusters == 0xFFu))
	{
		// No light here any more (or the daylight moved too): the plain
		// recolour, which also takes back what the light had lit.
		const std::uint32_t walked = dsiRelightCompiledMesh(mesh);
		mesh.dsiDynKey = 0;
		mesh.dsiDynLitClusters = 0;
		return walked;
	}
	++g_dsiCompiledWriteSerial;
	mesh.dsiLightGen = g_lightmapGeneration;
	mesh.dsiDynKey = dynKey;
	if (g_lightmapSide != 16)
		return 0;
	DsiDynWalk w;
	w.lx = (g_dsiDynLightX - g_dsiDrawOriginX) * 16 + 8;
	w.ly = (g_dsiDynLightY - g_dsiDrawOriginY) * 16 + 8;
	w.lz = (g_dsiDynLightZ - g_dsiDrawOriginZ) * 16 + 8;
	w.L = dynKey != 0 ? g_dsiDynLightLevel : 0; // 0: every corner back to its own light
	w.table = g_lightmapColors.data();
	std::uint32_t* const words = mesh.compiledCommands.data();
	const std::uint32_t count = static_cast<std::uint32_t>(mesh.compiledCommands.size());
	if (daylightMoved || mesh.dsiGroups.empty())
	{
		mesh.dsiDynLitClusters = 0xFFu;
		return dsiDynWalkRange(words, 0, count, w, true);
	}
	// Only the light moved: the clusters it reaches now, and those it had lit.
	const DsiCompiledGroups& t = mesh.dsiGroups[0];
	const std::uint8_t reach = dynKey != 0 ? dsiDynClustersInReach(t, w) : 0;
	const std::uint8_t litBefore = mesh.dsiDynLitClusters;
	const std::uint8_t todo = static_cast<std::uint8_t>(reach | litBefore);
	mesh.dsiDynLitClusters = reach;
	if (todo == 0u)
		return 0;
	// The decoded walk, built on the first visit (one ordinary walk) and
	// reused while the light moves. Its result per site is the walk's.
#if defined(DSI_NTR_BUILD)
	// Plain DS: the decoding walk (per-face colours, few words a quad).
	{
		std::uint32_t walked = 0;
		std::uint32_t begin = 0;
		for (int g = 0; g < DsiCompiledGroups::kGroupCount; ++g)
		{
			const std::uint32_t end = t.endWord[g];
			const int cluster = (g % DsiCompiledGroups::kCellCount) % DsiCompiledGroups::kClusterCount;
			if (end > begin && end <= count && ((todo >> cluster) & 1u))
				walked += dsiDynWalkRange(words, begin, end, w, ((litBefore >> cluster) & 1u) != 0u);
			begin = end;
		}
		return walked;
	}
#else
	constexpr std::uint32_t kHead = DsiCompiledGroups::kGroupCount + 1;
	if (mesh.dsiDynSites.empty())
	{
		std::vector<std::uint32_t>& sites = mesh.dsiDynSites;
		sites.reserve(kHead + static_cast<std::size_t>(count) * 3u / 2u + 3u);
		sites.resize(kHead);
		std::uint32_t groupBegin = 0;
		for (int g = 0; g < DsiCompiledGroups::kGroupCount; ++g)
		{
			sites[g] = static_cast<std::uint32_t>((sites.size() - kHead) / 3u);
			const std::uint32_t end = t.endWord[g];
			if (end > groupBegin && end <= count)
				dsiDynCollectSites(words, groupBegin, end, sites);
			groupBegin = end;
		}
		sites[DsiCompiledGroups::kGroupCount] = static_cast<std::uint32_t>((sites.size() - kHead) / 3u);
	}
	const std::uint32_t* head = mesh.dsiDynSites.data();
	const std::uint32_t* sites = head + kHead;
	std::uint32_t walked = 0;
	std::uint32_t begin = 0;
	for (int g = 0; g < DsiCompiledGroups::kGroupCount; ++g)
	{
		const std::uint32_t end = t.endWord[g];
		const int cluster = (g % DsiCompiledGroups::kCellCount) % DsiCompiledGroups::kClusterCount;
		if (end > begin && end <= count && ((todo >> cluster) & 1u))
		{
			dsiDynWalkSites(words, sites, head[g], head[g + 1], w, ((litBefore >> cluster) & 1u) != 0u);
			walked += end - begin; // what the decoding walk counted: the same pacing per frame
		}
		begin = end;
	}
	// The light has left this mesh: its sites go until it comes back.
	if (dynKey == 0)
		dsiDropDynSites(mesh);
	return walked;
#endif
}

std::uint32_t dsiCompiledVertexColorUncached(const RenderCapturedMesh& mesh, const std::uint8_t* vertex)
{
	return dsiCompiledVertexColor(mesh, vertex);
}

// drawCapturedMeshFast()'s first+last-vertex alpha approximation (see
// drawInterleavedMeshSlow()'s comment for why not a full scan), evaluated
// once when the mesh compiles instead of on every replay.
std::uint8_t dsiCompiledMeshAlpha31(const RenderCapturedMesh& mesh)
{
	if (mesh.dsiPrecompiled && mesh.hasColor && mesh.vertexCount > 0)
	{
		const float averageAlpha = static_cast<float>(mesh.dsiPreAlphaFirst + mesh.dsiPreAlphaLast) / (255.0f * 2.0f);
		return static_cast<std::uint8_t>(averageAlpha * 31.0f + 0.5f);
	}
	if (!mesh.hasColor || mesh.raw.empty() || mesh.vertexCount <= 0)
		return 31;
	const std::uint8_t* base = reinterpret_cast<const std::uint8_t*>(mesh.raw.data());
	const unsigned int alphaFirst = base[mesh.colorOffset + 3];
	const unsigned int alphaLast = base[(std::size_t)(mesh.vertexCount - 1) * mesh.stride + mesh.colorOffset + 3];
	const float averageAlpha = static_cast<float>(alphaFirst + alphaLast) / (255.0f * 2.0f);
	return static_cast<std::uint8_t>(averageAlpha * 31.0f + 0.5f);
}

// Where one quad goes in the compact layout.
// No member initializers: one is declared per quad in both compile sweeps,
// and with them every declaration was a library memset call; dsiInspectQuad()
// sets every field.
struct DsiQuadInfo
{
	int group;               // DsiCompiledGroups group index
	int cell;                // face * kClusterCount + cluster
	int face;
	int cluster;
	std::int32_t plane;
	std::int32_t lo[3], hi[3];
	std::uint16_t tileTag;   // tile + 1 for a per-tile textured quad (part 1), else 0
	std::uint32_t tileFormat;
	bool drop;
};

// Word 6 of a tile-tagged vertex (RenderCapturedMesh::tileTagged):
// (tile-cache epoch << 16) | (tile + 1), written by the tiled emitter
// (Tessellator::addAxisAlignedFaceTiledDsi() via dsiPackTiledTerrainVertex()).
constexpr int kDsiTileTagOffset = 24;

// Field layout of a captured quad, as compile-time constants for the fast
// terrain stream (Tessellator::writeFastTerrainVertex(): 8 words a vertex --
// x y z as v16, u v as t16, colour, tile tag, brightness; dsiFastCompileBegin()
// sets exactly these) and read from the mesh otherwise. The quad compilers
// below are instantiated for both: the fast one folds every offset and flag
// and skips the alignment checks (its buffer is an int32 array).
template <bool kFast> inline std::size_t dsiStride(const RenderCapturedMesh& m) { return kFast ? 32u : static_cast<std::size_t>(m.stride); }
template <bool kFast> inline int dsiTexOff(const RenderCapturedMesh& m) { return kFast ? 12 : m.texCoordOffset; }
template <bool kFast> inline int dsiColorOff(const RenderCapturedMesh& m) { return kFast ? 20 : m.colorOffset; }
template <bool kFast> inline int dsiBrightOff(const RenderCapturedMesh& m) { return kFast ? 28 : m.brightnessOffset; }
template <bool kFast> inline bool dsiHasColor(const RenderCapturedMesh& m) { return kFast ? true : m.hasColor; }
template <bool kFast> inline bool dsiHasBright(const RenderCapturedMesh& m) { return kFast ? true : m.hasBrightness; }
template <bool kFast> inline bool dsiTileTagged(const RenderCapturedMesh& m) { return kFast ? true : m.tileTagged; }
template <bool kFast> inline void dsiLoadWords(std::int32_t* out, const std::uint8_t* field, int count)
{
	if (kFast)
	{
		const std::int32_t* words = static_cast<const std::int32_t*>(__builtin_assume_aligned(field, 4));
		for (int i = 0; i < count; ++i)
			out[i] = words[i];
	}
	else
	{
		dsiLoadVertexWords(out, field, count);
	}
}

template <bool kFast>
void dsiInspectQuad(const RenderCapturedMesh& mesh, const std::uint8_t* quad, bool cullable, std::uint16_t tileEpoch,
	DsiQuadInfo& info)
{
	info.face = kDsiFaceOther;
	info.cluster = 0;
	info.plane = 0;
	info.tileTag = 0;
	info.tileFormat = 0;
	info.drop = false;
	std::int32_t p[4][3];
	for (int corner = 0; corner < 4; ++corner)
		dsiLoadWords<kFast>(p[corner], quad + (std::size_t)corner * dsiStride<kFast>(mesh), 3);
	for (int axis = 0; axis < 3; ++axis)
	{
		info.lo[axis] = std::min(std::min(p[0][axis], p[1][axis]), std::min(p[2][axis], p[3][axis]));
		info.hi[axis] = std::max(std::max(p[0][axis], p[1][axis]), std::max(p[2][axis], p[3][axis]));
	}

	if (cullable)
	{
		info.face = dsiClassifyQuadFace(p, info.plane);
		info.cluster = (info.lo[0] >= kDsiClusterSplitV16 ? 1 : 0)
			| (info.lo[1] >= kDsiClusterSplitV16 ? 2 : 0)
			| (info.lo[2] >= kDsiClusterSplitV16 ? 4 : 0);
	}
	info.cell = info.face * DsiGroups::kClusterCount + info.cluster;

	if (dsiTileTagged<kFast>(mesh))
	{
		std::int32_t tagWord = 0;
		dsiLoadWords<kFast>(&tagWord, quad + kDsiTileTagOffset, 1);
		const std::uint32_t tag = static_cast<std::uint32_t>(tagWord);
		if (tag == kDsiTwoSidedQuadTag)
		{
			// Only emitted into cullable builds; anywhere else it would be
			// drawn culled from one side, so it stays an ordinary quad there.
			if (cullable)
			{
				info.face = kDsiFaceTwoSided;
				info.cell = info.face * DsiGroups::kClusterCount + info.cluster;
			}
		}
		else if (tag != 0)
		{
			// Depends only on the tag and the epoch the compile snapshotted,
			// never on the cache's live state, so both sweeps decide alike: a
			// quad emitted under an older epoch is dropped by both (its tile
			// texture may be gone), and the table remembers to get rebuilt.
			info.tileTag = static_cast<std::uint16_t>(tag & 0xFFFFu);
			if ((tag >> 16) != tileEpoch || !dsiTileFormatForCompile(info.tileTag - 1, tileEpoch, info.tileFormat))
				info.drop = true;
		}
	}
	info.group = (info.tileTag != 0 ? DsiGroups::kCellCount : 0) + info.cell;
}

// Longest record dsiEmitCompactQuad() can write: TEX_FORMAT and BEGIN, then per
// corner COLOR, TEX_COORD and a two-word VERTEX16 -- 14 commands (4 headers)
// and 2 + 4 * 4 parameter words, 22 in all.
constexpr std::uint32_t kDsiMaxQuadRecordWords = 24;

// One quad as a self-contained, packed GX command record:
//   [TEX_FORMAT tile, BEGIN_VTXS quads]  only when texFormat != 0
//   COLOR, TEX_COORD, VTX_16              vertex 0 -- full state, so a DMA
//                                         burst may start at any record
//   [COLOR], TEX_COORD, VTX_XY/XZ/YZ      vertices 1-3
// A COLOR is only re-sent when it changed from the previous vertex, and a
// vertex that shares a coordinate with the previous one (every vertex of an
// axis-aligned face does) goes as a one-word VTX_XY/XZ/YZ instead of the
// two-word VTX_16: an axis-aligned, flat-lit quad is 13 words instead of the
// legacy format's 20. Commands are packed four per header word with NOPs
// only as trailing padding of the record's last header.
//
// out == nullptr only measures, which is how the classification sweep sizes
// every group exactly before the compile writes it.
// The record dsiEmitCompactQuad() writes for the shape nearly every merged
// terrain quad has -- no texture switch, one colour on all four corners, and
// each corner after the first sharing a coordinate with the one before it --
// without building the command list and packing it back out:
//   COLOR TEX_COORD VTX_16 TEX_COORD | VTX TEX_COORD VTX TEX_COORD | VTX
// in three header words, 13 words in all. False for anything else (the
// general encoder then writes it, to the same words).
template <bool kFast>
bool dsiEmitFlatQuad(const RenderCapturedMesh& mesh, const std::uint8_t* quad, std::uint32_t* out)
{
	if (!kFast && ((reinterpret_cast<std::uintptr_t>(quad) | static_cast<std::uintptr_t>(dsiStride<kFast>(mesh)) |
		static_cast<std::uintptr_t>(dsiTexOff<kFast>(mesh)) | static_cast<std::uintptr_t>(dsiBrightOff<kFast>(mesh)) |
		static_cast<std::uintptr_t>(dsiColorOff<kFast>(mesh))) & 3u) != 0u)
		return false;

	const std::size_t strideWords = static_cast<std::size_t>(dsiStride<kFast>(mesh)) >> 2;
	const std::int32_t* corner[4];
	corner[0] = reinterpret_cast<const std::int32_t*>(quad);
	for (int k = 1; k < 4; ++k)
		corner[k] = corner[k - 1] + strideWords;

	// One colour for the quad: the same raw brightness and colour words on
	// every corner (their compiled colours are then equal too).
	const std::size_t brightnessWord = static_cast<std::size_t>(dsiBrightOff<kFast>(mesh)) >> 2;
	const std::size_t colorWord = static_cast<std::size_t>(dsiColorOff<kFast>(mesh)) >> 2;
	(void)brightnessWord;
	for (int k = 1; k < 4; ++k)
	{
		if ((g_lightmapSide != 0 && dsiHasBright<kFast>(mesh) && corner[k][brightnessWord] != corner[0][brightnessWord]) ||
			(dsiHasColor<kFast>(mesh) && corner[k][colorWord] != corner[0][colorWord]))
			return false;
	}

	std::uint32_t vertexCommand[4] = {0u, 0u, 0u, 0u};
	std::uint32_t vertexWord[4] = {0u, 0u, 0u, 0u};
	for (int k = 1; k < 4; ++k)
	{
		const std::int32_t* pos = corner[k];
		const std::int32_t* prev = corner[k - 1];
		const std::uint32_t x = static_cast<std::uint16_t>(pos[0]);
		const std::uint32_t y = static_cast<std::uint16_t>(pos[1]);
		const std::uint32_t z = static_cast<std::uint16_t>(pos[2]);
		if (pos[2] == prev[2])
		{
			vertexCommand[k] = FIFO_VERTEX_XY;
			vertexWord[k] = x | (y << 16);
		}
		else if (pos[1] == prev[1])
		{
			vertexCommand[k] = FIFO_VERTEX_XZ;
			vertexWord[k] = x | (z << 16);
		}
		else if (pos[0] == prev[0])
		{
			vertexCommand[k] = FIFO_VERTEX_YZ;
			vertexWord[k] = y | (z << 16);
		}
		else
		{
			return false;
		}
	}

	const std::size_t texWord = static_cast<std::size_t>(dsiTexOff<kFast>(mesh)) >> 2;
	std::uint32_t uv[4];
	for (int k = 0; k < 4; ++k)
		uv[k] = static_cast<std::uint32_t>(TEXTURE_PACK(static_cast<t16>(corner[k][texWord]), static_cast<t16>(corner[k][texWord + 1])));

	const std::uint32_t x0 = static_cast<std::uint16_t>(corner[0][0]);
	const std::uint32_t y0 = static_cast<std::uint16_t>(corner[0][1]);
	const std::uint32_t z0 = static_cast<std::uint16_t>(corner[0][2]);
	out[0] = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_TEX_COORD);
	out[1] = dsiCompiledVertexColor(mesh, quad);
	out[2] = uv[0];
	out[3] = x0 | (y0 << 16);
	out[4] = z0;
	out[5] = uv[1];
	out[6] = FIFO_COMMAND_PACK(vertexCommand[1], FIFO_TEX_COORD, vertexCommand[2], FIFO_TEX_COORD);
	out[7] = vertexWord[1];
	out[8] = uv[2];
	out[9] = vertexWord[2];
	out[10] = uv[3];
	out[11] = FIFO_COMMAND_PACK(vertexCommand[3], 0, 0, 0);
	out[12] = vertexWord[3];
	return true;
}

// Every other word-aligned quad (smooth lighting's corner colours, a tile
// switch in front): the same record the general encoder below writes, built
// straight from the corner words. The general one, with its per-command
// bookkeeping, was ~3x the cost of the flat path per quad, and with smooth
// lighting on most quads went through it (an ARM-emulated section build:
// 700k of its 2.3M instructions). Returns the words written, 0 = not taken.
template <bool kFast>
std::uint32_t dsiEmitAlignedQuad(const RenderCapturedMesh& mesh, const std::uint8_t* quad, std::uint32_t texFormat,
	std::uint32_t* out)
{
	if (!kFast && ((reinterpret_cast<std::uintptr_t>(quad) | static_cast<std::uintptr_t>(dsiStride<kFast>(mesh)) |
		static_cast<std::uintptr_t>(dsiTexOff<kFast>(mesh)) | static_cast<std::uintptr_t>(dsiColorOff<kFast>(mesh))) & 3u) != 0u)
		return 0;
	const std::size_t strideWords = static_cast<std::size_t>(dsiStride<kFast>(mesh)) >> 2;
	const std::size_t texWord = static_cast<std::size_t>(dsiTexOff<kFast>(mesh)) >> 2;
	// Written in one pass: a header word is opened every fourth command and
	// each command's parameters follow it directly. The open header is built
	// in a register and stored when the next one opens (and at the end):
	// or-ing each command id into memory was a load and a store per command,
	// ~17% of this function in an ARM-emulated smooth-lighting build.
	std::uint32_t words = 0;
	std::uint32_t headerAt = 0;
	std::uint32_t header = 0;
	unsigned inHeader = 4;
	bool headerOpen = false;
	auto command = [&](std::uint32_t id)
	{
		if (inHeader == 4)
		{
			if (headerOpen)
				out[headerAt] = header;
			headerOpen = true;
			headerAt = words++;
			header = 0;
			inHeader = 0;
		}
		header |= id << (8u * inHeader);
		++inHeader;
	};
	if (texFormat != 0)
	{
		command(FIFO_TEX_FORMAT);
		out[words++] = texFormat;
		command(FIFO_BEGIN);
		out[words++] = GL_QUADS;
	}
	const std::int32_t* corner = reinterpret_cast<const std::int32_t*>(quad);
	const std::int32_t* prev = corner;
	std::uint32_t prevColor = 0;
	for (int k = 0; k < 4; ++k, prev = corner, corner += strideWords)
	{
		const std::uint32_t color = dsiCompiledVertexColor(mesh, reinterpret_cast<const std::uint8_t*>(corner));
		if (k == 0 || color != prevColor)
		{
			command(FIFO_COLOR);
			out[words++] = color;
		}
		prevColor = color;
		command(FIFO_TEX_COORD);
		out[words++] = static_cast<std::uint32_t>(TEXTURE_PACK(static_cast<t16>(corner[texWord]), static_cast<t16>(corner[texWord + 1])));
		const std::uint32_t x = static_cast<std::uint16_t>(corner[0]);
		const std::uint32_t y = static_cast<std::uint16_t>(corner[1]);
		const std::uint32_t z = static_cast<std::uint16_t>(corner[2]);
		if (k > 0 && corner[2] == prev[2])
		{
			command(FIFO_VERTEX_XY);
			out[words++] = x | (y << 16);
		}
		else if (k > 0 && corner[1] == prev[1])
		{
			command(FIFO_VERTEX_XZ);
			out[words++] = x | (z << 16);
		}
		else if (k > 0 && corner[0] == prev[0])
		{
			command(FIFO_VERTEX_YZ);
			out[words++] = y | (z << 16);
		}
		else
		{
			command(FIFO_VERTEX16);
			out[words++] = x | (y << 16);
			out[words++] = z;
		}
	}
	if (headerOpen)
		out[headerAt] = header;
	return words;
}

template <bool kFast>
std::uint32_t dsiEmitCompactQuad(const RenderCapturedMesh& mesh, const std::uint8_t* quad, std::uint32_t texFormat,
	std::uint32_t* out)
{
	if (texFormat == 0 && out != nullptr && !dsiDynCompileOn() && dsiEmitFlatQuad<kFast>(mesh, quad, out))
		return 13;
	if (out != nullptr && !dsiDynCompileOn())
	{
		const std::uint32_t words = dsiEmitAlignedQuad<kFast>(mesh, quad, texFormat, out);
		if (words != 0)
			return words;
	}
	std::uint8_t cmd[16];
	std::uint8_t cmdParams[16];
	std::uint32_t params[24];
	int cmdCount = 0;
	int paramCount = 0;
	auto push = [&](std::uint8_t id, int count, std::uint32_t first, std::uint32_t second)
	{
		cmd[cmdCount] = id;
		cmdParams[cmdCount] = static_cast<std::uint8_t>(count);
		++cmdCount;
		if (count > 0)
			params[paramCount++] = first;
		if (count > 1)
			params[paramCount++] = second;
	};

	if (texFormat != 0)
	{
		// Re-opening the vertex list after the texture switch makes the new
		// TEXIMAGE_PARAM apply from this quad on regardless of when the
		// hardware latches it; the previous quad was complete, so nothing is
		// cut short, and POLYGON_ATTR is re-latched unchanged.
		push(FIFO_TEX_FORMAT, 1, texFormat, 0);
		push(FIFO_BEGIN, 1, GL_QUADS, 0);
	}

	std::int32_t prev[3] = {};
	std::uint32_t prevColor = 0;
	for (int corner = 0; corner < 4; ++corner)
	{
		const std::uint8_t* vertex = quad + (std::size_t)corner * dsiStride<kFast>(mesh);
		const std::uint32_t color = dsiCompiledVertexColor(mesh, vertex);
		if (corner == 0 || color != prevColor || dsiDynCompileOn())
			push(FIFO_COLOR, 1, color, 0);

		std::int32_t uvT16[2];
		dsiLoadVertexWords(uvT16, vertex + dsiTexOff<kFast>(mesh), 2);
		push(FIFO_TEX_COORD, 1, static_cast<std::uint32_t>(TEXTURE_PACK(static_cast<t16>(uvT16[0]), static_cast<t16>(uvT16[1]))), 0);

		std::int32_t pos[3];
		dsiLoadVertexWords(pos, vertex, 3);
		const std::uint32_t x = static_cast<std::uint16_t>(pos[0]);
		const std::uint32_t y = static_cast<std::uint16_t>(pos[1]);
		const std::uint32_t z = static_cast<std::uint16_t>(pos[2]);
		if (corner > 0 && pos[2] == prev[2])
			push(FIFO_VERTEX_XY, 1, x | (y << 16), 0);
		else if (corner > 0 && pos[1] == prev[1])
			push(FIFO_VERTEX_XZ, 1, x | (z << 16), 0);
		else if (corner > 0 && pos[0] == prev[0])
			push(FIFO_VERTEX_YZ, 1, y | (z << 16), 0);
		else
			push(FIFO_VERTEX16, 2, x | (y << 16), z);

		prev[0] = pos[0];
		prev[1] = pos[1];
		prev[2] = pos[2];
		prevColor = color;
	}

	// One header word per four commands, plus every parameter word.
	if (!out)
		return static_cast<std::uint32_t>((cmdCount + 3) / 4 + paramCount);
	std::uint32_t words = 0;
	int param = 0;
	for (int first = 0; first < cmdCount; first += 4)
	{
		const int inHeader = std::min(4, cmdCount - first);
		std::uint32_t header = 0;
		for (int k = 0; k < inHeader; ++k)
			header |= static_cast<std::uint32_t>(cmd[first + k]) << (8 * k);
		out[words++] = header;
		for (int k = 0; k < inHeader; ++k)
		{
			// 0, 1 or 2 words, spelled out: as a loop GCC turns this into a
			// library memcpy call per command.
			const int count = cmdParams[first + k];
			if (count > 0)
				out[words++] = params[param++];
			if (count > 1)
				out[words++] = params[param++];
		}
	}
	return words;
}

// The TEX_FORMAT a per-tile quad must open with, or 0: only the first quad of
// each part-1 cell and every change of tile within it switch -- each cell can
// start a DMA burst, so it never relies on the texture a previous cell left.
// Both sweeps call this in the same order, so they emit the same switches.
std::uint32_t dsiTileSwitch(DsiGroups& table, const DsiQuadInfo& info)
{
	if (info.tileTag == 0 || table.lastTile[info.cell] == info.tileTag)
		return 0;
	table.lastTile[info.cell] = info.tileTag;
	return info.tileFormat;
}

// Stage 1 for every quad mesh without normals (see dsiRepackCapturedMeshStep()).
// Records are variable-length, so cursor runs over the mesh twice:
// [0, vertexCount) classifies every quad, writes its finished record to
// mesh.compileRecords in quad order and adds its length to its group, giving
// each group its exact size; [vertexCount, 2*vertexCount) moves each record to
// its group's running position. Both sweeps are time-budgeted and resume on a
// quad boundary. (The second sweep used to classify and encode every quad
// again to get the same words; moving them is a fraction of that.)
// cullable = opaque terrain: split into face/cluster cells for the draw-time
// cull. Otherwise every quad lands in one cell and, unless a tile part had to
// be kept apart, the table is dropped -- a plain undivided run, as before.
constexpr std::uint16_t kDsiQuadDropped = 0xFFFFu;


// Grows a compile buffer keeping only its first `used` words, with one memcpy.
// vector::reserve() moves the elements one at a time through the custom
// allocator's construct() (a loop of ~6 instructions a word, plus a miss per
// line on both sides): in an emulated NTR build it was ~4% of a section.
static void dsiGrowWords(RenderWordVector& v, std::size_t used, std::size_t newSize)
{
	RenderWordVector grown;
	grown.resize(newSize); // RenderNoInitAllocator: not cleared
	if (used > 0)
		std::memcpy(grown.data(), v.data(), used * sizeof(std::uint32_t));
	v.swap(grown);
}

// Vertices of the sections compiled lately (a slow running average): the first
// size a new section's buffers start at, instead of 64 quads grown +50% at a
// time to its real size (terrain streaming in is all first builds).
static int s_dsiTypicalFastVertices = 0;

// One quad of the first sweep: classified, its record written to
// compileRecords (or marked dropped) and its group sized. Shared by the
// compile's own first sweep and dsiFastCompileQuad(), which runs it as each
// quad is emitted.
// Main RAM (ARM), not ITCM: the emitted terrain quads now compile through
// dsiFastCompileDirect(); this only sees tiled and float-path quads and the
// slow meshes' compile.
template <bool kFast>
PLATFORM_NTR_ARM_CODE inline void dsiCompileOneQuad(RenderCapturedMesh& mesh, DsiGroups& table, const std::uint8_t* quad)
{
	DsiQuadInfo info;
	dsiInspectQuad<kFast>(mesh, quad, table.cullable, table.tileEpoch, info);
	table.droppedTiles |= info.drop;
	if (!info.drop)
	{
		if (mesh.compileRecords.size() < (std::size_t)mesh.compileRecordEnd + kDsiMaxQuadRecordWords)
		{
#if defined(DSI_NTR_BUILD)
			// +50% (not x2) and only if the block exists: otherwise this quad is left out.
			const std::size_t grown = mesh.compileRecords.size() + mesh.compileRecords.size() / 2u + kDsiMaxQuadRecordWords;
			if (!dsiHeapCanTake(grown * sizeof(std::uint32_t) + 256u))
			{
				// Still one meta entry per quad: the write sweep walks them in step
				// with the quads, and a missing one shifted every later quad onto
				// stale bytes -- a garbage group, a memcpy far outside the heap
				// (data abort in the tutorial world with the heap tight). The
				// section is built again later (droppedTiles).
				mesh.compileQuadMeta.push_back(kDsiQuadDropped);
				table.droppedTiles = true;
				return;
			}
			// Exactly this size (resize() alone could double the capacity, more
			// than was just checked for: log 8b287ddc, new(24024) still failed).
			dsiGrowWords(mesh.compileRecords, mesh.compileRecordEnd, grown);
#else
			dsiGrowWords(mesh.compileRecords, mesh.compileRecordEnd,
				mesh.compileRecords.size() * 2u + kDsiMaxQuadRecordWords);
#endif
		}
		const std::uint32_t words = dsiEmitCompactQuad<kFast>(mesh, quad, dsiTileSwitch(table, info),
			mesh.compileRecords.data() + mesh.compileRecordEnd);
		mesh.compileRecordEnd += words;
		mesh.compileQuadMeta.push_back(static_cast<std::uint16_t>((info.group << 8) | words));
		table.endWord[info.group] += words;
		if (info.face < kDsiFaceOther)
		{
			table.planeMin[info.cell] = static_cast<std::int16_t>(std::min<std::int32_t>(table.planeMin[info.cell], info.plane));
			table.planeMax[info.cell] = static_cast<std::int16_t>(std::max<std::int32_t>(table.planeMax[info.cell], info.plane));
		}
		for (int axis = 0; axis < 3; ++axis)
		{
			table.clusterMin[info.cluster][axis] = static_cast<std::int16_t>(std::min<std::int32_t>(table.clusterMin[info.cluster][axis], info.lo[axis]));
			table.clusterMax[info.cluster][axis] = static_cast<std::int16_t>(std::max<std::int32_t>(table.clusterMax[info.cluster][axis], info.hi[axis]));
		}
	}
	else
	{
		mesh.compileQuadMeta.push_back(kDsiQuadDropped);
	}
}

// End of the first sweep: sizes -> each group's first word (the write sweep
// advances these one record at a time, so they finish as each group's end
// word), and the command list at its final size.
inline void dsiCompileSizeGroups(RenderCapturedMesh& mesh, DsiGroups& table)
{
	++g_dsiCompiledWriteSerial;
	std::uint32_t running = 0;
	for (int g = 0; g < DsiGroups::kGroupCount; ++g)
	{
		const std::uint32_t words = table.endWord[g];
		table.endWord[g] = running;
		running += words;
	}
	mesh.compiledCommands.clear();
	dsiDropDynSites(mesh);
#if defined(DSI_NTR_BUILD)
	const std::size_t finalBytes = RenderNoInitAllocator<std::uint32_t>::roundedBytes(
		static_cast<std::size_t>(running) * sizeof(std::uint32_t));
	if (!dsiMeshArenaCanTake(finalBytes) && !dsiHeapCanTake(finalBytes + 256u))
	{
		// No block for the final list (log 03064703: new(68104) with 213 KB free in
		// pieces): leave this mesh empty and have the section built again later.
		std::memset(table.endWord, 0, sizeof(table.endWord));
		table.aborted = true;
		table.droppedTiles = true;
		return;
	}
#endif
	mesh.compiledCommands.resize(running);
	dsiDropDynSites(mesh);
}

// A fresh group table: empty cells and clusters, the tile epoch the compile
// snapshots.
inline void dsiCompileInitTable(RenderCapturedMesh& mesh, bool cullable)
{
	mesh.dsiGroups.assign(1, DsiGroups{});
	DsiGroups& init = mesh.dsiGroups[0];
	std::memset(&init, 0, sizeof(init));
	for (int cell = 0; cell < DsiGroups::kCellCount; ++cell)
	{
		init.planeMin[cell] = INT16_MAX;
		init.planeMax[cell] = INT16_MIN;
	}
	for (int c = 0; c < DsiGroups::kClusterCount; ++c)
	{
		for (int axis = 0; axis < 3; ++axis)
		{
			init.clusterMin[c][axis] = INT16_MAX;
			init.clusterMax[c][axis] = INT16_MIN;
		}
	}
	init.cullable = cullable;
	init.tileEpoch = dsiTerrainTileEpoch();
}

bool dsiCompileCompactStep(RenderCapturedMesh& mesh, int vertexBudget, int& stage, int& cursor, bool cullable)
{
	++g_dsiCompiledWriteSerial;
	const int vertexCount = mesh.vertexCount;
	const std::uint8_t* raw = reinterpret_cast<const std::uint8_t*>(mesh.raw.data());
	const int quadSpan = (vertexBudget + 3) & ~3;

	// The per-tile textures this compile may reference must stay the same set
	// from the first sweep to the last write: if the cache moved to a new
	// epoch meanwhile, start over against the new one.
	// A mesh compiled as it was emitted has no copy to start over from: its
	// records stand, and a tile part from an older epoch is simply not drawn
	// (dsiTilePartDrawable()) until the section is rebuilt
	// (WorldRenderer::dsiHasStaleTileParts()).
	if (cursor != 0 && !mesh.dsiPrecompiled &&
		(mesh.dsiGroups.empty() || mesh.dsiGroups[0].tileEpoch != dsiTerrainTileEpoch()))
		cursor = 0;

	if (cursor == 0)
	{
		mesh.compiledCommands.clear();
		dsiDropDynSites(mesh);
		mesh.compileQuadMeta.clear();
		mesh.compileRecordPos = 0;
		mesh.compileRecordEnd = 0;
		// A quad record is 13 words when flat-lit and axis aligned; the sweep
		// writes straight into this and grows it only when a run of dearer
		// quads outgrows the guess.
		mesh.compileRecords.clear();
#if defined(DSI_NTR_BUILD)
		{
			std::size_t want = (std::size_t)(vertexCount >> 2) * 13u + kDsiMaxQuadRecordWords;
			if (!dsiHeapCanTake(want * sizeof(std::uint32_t) + 256u))
				want = kDsiMaxQuadRecordWords * 8u; // grows (or drops quads) as it fills
			mesh.compileRecords.resize(want);
		}
#else
		mesh.compileRecords.resize((std::size_t)(vertexCount >> 2) * 13u + kDsiMaxQuadRecordWords);
#endif
		mesh.compileQuadMeta.reserve((std::size_t)(vertexCount >> 2));
		dsiCompileInitTable(mesh, cullable);
	}
	DsiGroups& table = mesh.dsiGroups[0];
	const std::uint64_t stepStartUs = dsiMeshStepStartOr(PlatformCompat::getMonotonicMicros());
	auto outOfTime = [&](int quadIndex)
	{
		if (PLATFORM_CHUNK_BUILD_STEP_US <= 0 || (quadIndex & 3) != 3)
			return false;
		const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
		return dsiMeshStepExpired(stepStartUs, nowUs, (std::uint64_t)PLATFORM_CHUNK_BUILD_STEP_US);
	};

	if (cursor < vertexCount)
	{
		const int end = std::min(vertexCount, cursor + quadSpan);
		int stoppedAt = end;
		for (int v = cursor; v < end; v += 4)
		{
			dsiCompileOneQuad<false>(mesh, table, raw + (std::size_t)v * mesh.stride);
			if (outOfTime(v >> 2))
			{
				stoppedAt = v + 4;
				break;
			}
		}
		cursor = stoppedAt;
		if (cursor < vertexCount)
			return false;

		dsiCompileSizeGroups(mesh, table);
		// Yield between the sweeps, the same way stage 0 yields before stage
		// 1: keeps one call's cost to one sweep's budget.
		return false;
	}

	std::uint32_t* const out = mesh.compiledCommands.data();
	const std::uint32_t* record = mesh.compileRecords.data() + mesh.compileRecordPos;
	const int first = cursor - vertexCount;
	const int end = std::min(vertexCount, first + quadSpan);
	int stoppedAt = end;
	// Consecutive records of one group (the emitters work a face direction
	// and a slice at a time, so most runs are long) move as one memcpy
	// instead of word by word, and the clock is read every 32 quads: this
	// sweep only copies.
	int runGroup = -1;
	const std::uint32_t* runSrc = record;
	std::uint32_t runWords = 0;
	auto flushRun = [&]()
	{
		if (runWords != 0 && !table.aborted)
		{
			std::memcpy(out + table.endWord[runGroup], runSrc, runWords * sizeof(std::uint32_t));
			table.endWord[runGroup] += runWords;
		}
		runWords = 0;
	};
	for (int v = first; v < end; v += 4)
	{
		const std::uint16_t meta = mesh.compileQuadMeta[(std::size_t)(v >> 2)];
		if (meta != kDsiQuadDropped)
		{
			const std::uint32_t words = meta & 0xFFu;
			const int group = meta >> 8;
			if (group != runGroup)
			{
				flushRun();
				runGroup = group;
				runSrc = record;
			}
			runWords += words;
			record += words;
		}
		if (((v >> 2) & 31) == 31 && PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
			dsiMeshStepExpired(stepStartUs, PlatformCompat::getMonotonicMicros(), (std::uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
		{
			stoppedAt = v + 4;
			break;
		}
	}
	flushRun();
	mesh.compileRecordPos = static_cast<std::uint32_t>(record - mesh.compileRecords.data());
	cursor = vertexCount + stoppedAt;
	if (stoppedAt < vertexCount)
		return false;

	RenderWordVector().swap(mesh.compileRecords);
	std::vector<std::uint16_t>().swap(mesh.compileQuadMeta);
	mesh.compiledAlpha31 = dsiCompiledMeshAlpha31(mesh);
	table.hasTilePart = table.endWord[DsiGroups::kGroupCount - 1] > table.endWord[DsiGroups::kCellCount - 1];
	if (!table.cullable && !table.hasTilePart && !table.droppedTiles)
		mesh.dsiGroups.clear();
	stage = 2;
	cursor = 0;
	return true;
}

} // namespace

// Outside the anonymous namespace: called from the game (DsiEarlyInit.h).
void dsiSetDynamicLight(bool compilePerCorner, bool active, int x, int y, int z, int level)
{
	g_dsiDynLightCompile = compilePerCorner;
	if (!active || level <= 0)
	{
		g_dsiDynLightKey = 0;
		return;
	}
	g_dsiDynLightX = x;
	g_dsiDynLightY = y;
	g_dsiDynLightZ = z;
	g_dsiDynLightLevel = level > 15 ? 15 : level;
	std::uint32_t key = static_cast<std::uint32_t>(x) * 73856093u ^ static_cast<std::uint32_t>(y) * 19349663u ^
		static_cast<std::uint32_t>(z) * 83492791u ^ static_cast<std::uint32_t>(level) * 2654435761u;
	g_dsiDynLightKey = key | 1u;
}

void dsiDynCompileSection(bool inStep, int x0, int y0, int z0)
{
	if (!inStep || !g_dsiDynLightCompile || g_dsiDynLightKey == 0)
	{
		g_dsiDynSectionInReach = true;
		return;
	}
	auto axisGap = [](int p, int lo) { return p < lo ? lo - p : (p > lo + 16 ? p - (lo + 16) : 0); };
	const int gap = axisGap(g_dsiDynLightX, x0) + axisGap(g_dsiDynLightY, y0) + axisGap(g_dsiDynLightZ, z0);
	g_dsiDynSectionInReach = gap < g_dsiDynLightLevel - 1 + 16;
}

void dsiSetDrawOrigin(int x, int y, int z)
{
	g_dsiDrawOriginX = x;
	g_dsiDrawOriginY = y;
	g_dsiDrawOriginZ = z;
	g_dsiDrawOriginValid = true;
}

void dsiClearDrawOrigin()
{
	g_dsiDrawOriginValid = false;
}


void dsiFastCompileBegin(RenderCapturedMesh& acc, bool cullable, int expectedVertices)
{
	acc.clear();
	acc.stride = 32;
	acc.primitive = RenderPrimitive::Quads;
	acc.hasTexture = true;
	acc.texCoordOffset = 12;
	acc.hasColor = true;
	acc.colorOffset = 20;
	acc.hasBrightness = true;
	acc.brightnessOffset = 28;
	acc.positionIsV16 = true;
	acc.texCoordIsT16 = true;
	acc.tileTagged = true;
	acc.dsiPrecompiled = true;
	acc.dsiLightGen = g_lightmapGeneration;
	acc.dsiDynKey = 0; // compiled without the dynamic light
	acc.dsiDynLitClusters = 0;
	if (expectedVertices <= 0)
		expectedVertices = s_dsiTypicalFastVertices;
	const std::size_t quads = expectedVertices > 0 ? (std::size_t)(expectedVertices >> 2) : 64u;
#if defined(DSI_NTR_BUILD)
	{
		std::size_t want = quads * 13u + kDsiMaxQuadRecordWords;
		if (!dsiHeapCanTake(want * sizeof(std::uint32_t) + 256u))
			want = kDsiMaxQuadRecordWords * 8u;
		acc.compileRecords.resize(want);
	}
#else
	acc.compileRecords.resize(quads * 13u + kDsiMaxQuadRecordWords);
#endif
	acc.compileQuadMeta.reserve(quads);
	dsiCompileInitTable(acc, cullable);
}

PLATFORM_NTR_ARM_CODE void dsiFastCompileQuad(RenderCapturedMesh& acc, const std::int32_t* quadWords)
{
	// Colours are looked up against the lightmap of the moment; a mesh whose
	// quads saw more than one is recoloured when first drawn (any stale
	// generation is, dsiRelightCompiledMesh() works from the tags alone).
	if (acc.vertexCount == 0)
	{
		acc.dsiLightGen = g_lightmapGeneration;
		acc.dsiDynKey = 0; // compiled without the dynamic light
		acc.dsiDynLitClusters = 0;
	}
	else if (acc.dsiLightGen != g_lightmapGeneration)
		acc.dsiLightGen = g_lightmapGeneration - 1u;
	const std::uint8_t* quad = reinterpret_cast<const std::uint8_t*>(quadWords);
	if (acc.vertexCount == 0)
		acc.dsiPreAlphaFirst = quad[acc.colorOffset + 3];
	acc.dsiPreAlphaLast = quad[3 * 32 + acc.colorOffset + 3];
	dsiCompileOneQuad<true>(acc, acc.dsiGroups[0], quad);
	acc.vertexCount += 4;
}

// The whole batch in one ARM call (the cold path now: see dsiCompileOneQuad()). noinline: with LTO the per-quad function
// above was inlined into Tessellator::compileFastPreconverted() and lost its
// ITCM section -- ~11% of an NTR section build ran as Thumb from main RAM.
__attribute__((noinline)) PLATFORM_NTR_ARM_CODE void dsiFastCompileQuads(RenderCapturedMesh& acc,
	const std::int32_t* quadWords, int vertexCount)
{
	for (int v = 0; v < vertexCount; v += 4, quadWords += 32)
		dsiFastCompileQuad(acc, quadWords);
}

namespace
{
// The GX vertex command each corner after the first gets for a side's corner
// order (dsiEmitFlatQuad()'s rule: z shared -> XY, else y -> XZ, else x ->
// YZ), fixed per side since width and height are positive: every layout
// keeps z or y from the corner before, so YZ never comes up. (GX command
// ids: FIFO_VERTEX_XY/XZ = 0x25/0x26, GFX_VERTEX_XY at 0x04000494; the libnds
// macros are not constant expressions.)
constexpr std::uint8_t kVtxXY = 0x25, kVtxXZ = 0x26;
constexpr std::uint8_t kDirectVtxCmd[6][3] = {
	{kVtxXZ, kVtxXY, kVtxXZ},
	{kVtxXZ, kVtxXY, kVtxXZ},
	{kVtxXY, kVtxXY, kVtxXY},
	{kVtxXY, kVtxXY, kVtxXY},
	{kVtxXZ, kVtxXY, kVtxXZ},
	{kVtxXZ, kVtxXY, kVtxXZ},
};
// dsiClassifyQuadFace()'s answer per side, worked out once from a real quad
// (-1 = not yet).
std::int8_t g_directSideFace[6] = {-1, -1, -1, -1, -1, -1};

} // namespace

// The compiled colour of one (colour, brightness) word pair; the last pair
// is remembered here too, ahead of dsiCompiledColorWords()'s own memo (a
// whole run of faces shares it, and this skips the call and byte unpack).
inline std::uint32_t dsiDirectColor(std::int32_t cw, std::int32_t bw)
{
	static std::int32_t s_cw = 0, s_bw = 0;
	static std::uint32_t s_gen = 0xFFFFFFFFu, s_side = 0xFFFFFFFFu, s_col = 0;
	if (cw == s_cw && bw == s_bw && s_gen == g_lightmapGeneration && s_side == (std::uint32_t)g_lightmapSide)
		return s_col;
	std::uint8_t rgba[4];
	std::memcpy(rgba, &cw, 4);
	s_col = dsiCompiledColorWords(rgba, true, bw);
	s_cw = cw;
	s_bw = bw;
	s_gen = g_lightmapGeneration;
	s_side = (std::uint32_t)g_lightmapSide;
	return s_col;
}

inline std::uint32_t dsiPack16(std::int32_t a, std::int32_t b)
{
	return static_cast<std::uint32_t>(static_cast<std::uint16_t>(a)) |
		(static_cast<std::uint32_t>(static_cast<std::uint16_t>(b)) << 16);
}

PLATFORM_NTR_HOT_CODE void dsiFastCompileDirect(RenderCapturedMesh& acc, const DsiDirectQuad& q)
{
	const int side = q.side;
	const std::int32_t x0 = q.x0, x1 = q.x1, y0 = q.y0, y1 = q.y1, z0 = q.z0, z1 = q.z1;

	// Colours: one compiled word per corner.
	std::uint32_t col[4];
	std::uint8_t alphaFirst, alphaLast;
	bool flat;
	if (q.colors == nullptr && q.brights == nullptr)
	{
		col[0] = dsiDirectColor(q.color, q.brightness);
		col[1] = col[2] = col[3] = col[0];
		alphaFirst = alphaLast = static_cast<std::uint8_t>(static_cast<std::uint32_t>(q.color) >> 24);
		flat = !dsiDynCompileOn(); // per-corner colours for the dynamic light
	}
	else
	{
		for (int k = 0; k < 4; ++k)
			col[k] = dsiDirectColor(q.colors != nullptr ? q.colors[k] : q.color,
				q.brights != nullptr ? q.brights[k] : q.brightness);
		alphaFirst = static_cast<std::uint8_t>(static_cast<std::uint32_t>(q.colors != nullptr ? q.colors[0] : q.color) >> 24);
		alphaLast = static_cast<std::uint8_t>(static_cast<std::uint32_t>(q.colors != nullptr ? q.colors[3] : q.color) >> 24);
		flat = !dsiDynCompileOn() && col[1] == col[0] && col[2] == col[0] && col[3] == col[0];
	}

	// dsiFastCompileQuad()'s bookkeeping.
	if (acc.vertexCount == 0)
	{
		acc.dsiLightGen = g_lightmapGeneration;
		acc.dsiDynKey = 0; // compiled without the dynamic light
		acc.dsiDynLitClusters = 0;
		acc.dsiPreAlphaFirst = alphaFirst;
	}
	else if (acc.dsiLightGen != g_lightmapGeneration)
	{
		acc.dsiLightGen = g_lightmapGeneration - 1u;
	}
	acc.dsiPreAlphaLast = alphaLast;
	acc.vertexCount += 4;

	// dsiCompileOneQuad()'s record buffer growth.
	if (acc.compileRecords.size() < (std::size_t)acc.compileRecordEnd + kDsiMaxQuadRecordWords)
	{
#if defined(DSI_NTR_BUILD)
		const std::size_t grown = acc.compileRecords.size() + acc.compileRecords.size() / 2u + kDsiMaxQuadRecordWords;
		if (!dsiHeapCanTake(grown * sizeof(std::uint32_t) + 256u))
		{
			// One meta entry per quad, always (see dsiCompileOneQuad()).
			acc.compileQuadMeta.push_back(kDsiQuadDropped);
			acc.dsiGroups[0].droppedTiles = true;
			return;
		}
		dsiGrowWords(acc.compileRecords, acc.compileRecordEnd, grown);
#else
		dsiGrowWords(acc.compileRecords, acc.compileRecordEnd,
			acc.compileRecords.size() * 2u + kDsiMaxQuadRecordWords);
#endif
	}
	std::uint32_t* const out = acc.compileRecords.data() + acc.compileRecordEnd;

	// The four texcoord words a face can use.
	const std::uint32_t uv00 = dsiPack16(q.u0, q.v0), uv01 = dsiPack16(q.u0, q.v1);
	const std::uint32_t uv10 = dsiPack16(q.u1, q.v0), uv11 = dsiPack16(q.u1, q.v1);

	// Tessellator::addAxisAlignedFaceSixteenthsDsi()'s six corner layouts,
	// as the words dsiEmitFlatQuad() makes of them: corner 0's VTX_16 pair,
	// then each later corner's one-word VTX_XY/XZ (kDirectVtxCmd), and the
	// four texcoords. The plane and bounds come with the layout.
	std::uint32_t v0xy, v0z, w1, w2, w3, t0, t1, t2, t3;
	std::int32_t plane;
	std::int32_t lo[3] = {x0, y0, z0};
	std::int32_t hi[3] = {x1, y1, z1};
	switch (side)
	{
	case 0: // (x0,y0,z1) (x0,y0,z0) (x1,y0,z0) (x1,y0,z1)
		v0xy = dsiPack16(x0, y0); v0z = static_cast<std::uint16_t>(z1);
		w1 = dsiPack16(x0, z0); w2 = dsiPack16(x1, y0); w3 = dsiPack16(x1, z1);
		t0 = uv01; t1 = uv00; t2 = uv10; t3 = uv11;
		plane = y0; lo[1] = hi[1] = y0;
		break;
	case 1: // (x1,y1,z1) (x1,y1,z0) (x0,y1,z0) (x0,y1,z1)
		v0xy = dsiPack16(x1, y1); v0z = static_cast<std::uint16_t>(z1);
		w1 = dsiPack16(x1, z0); w2 = dsiPack16(x0, y1); w3 = dsiPack16(x0, z1);
		t0 = uv11; t1 = uv10; t2 = uv00; t3 = uv01;
		plane = y1; lo[1] = hi[1] = y1;
		break;
	case 2: // (x0,y1,z0) (x1,y1,z0) (x1,y0,z0) (x0,y0,z0)
		v0xy = dsiPack16(x0, y1); v0z = static_cast<std::uint16_t>(z0);
		w1 = dsiPack16(x1, y1); w2 = dsiPack16(x1, y0); w3 = dsiPack16(x0, y0);
		t0 = uv10; t1 = uv00; t2 = uv01; t3 = uv11;
		plane = z0; lo[2] = hi[2] = z0;
		break;
	case 3: // (x0,y1,z1) (x0,y0,z1) (x1,y0,z1) (x1,y1,z1)
		v0xy = dsiPack16(x0, y1); v0z = static_cast<std::uint16_t>(z1);
		w1 = dsiPack16(x0, y0); w2 = dsiPack16(x1, y0); w3 = dsiPack16(x1, y1);
		t0 = uv00; t1 = uv01; t2 = uv11; t3 = uv10;
		plane = z1; lo[2] = hi[2] = z1;
		break;
	case 4: // (x0,y1,z1) (x0,y1,z0) (x0,y0,z0) (x0,y0,z1)
		v0xy = dsiPack16(x0, y1); v0z = static_cast<std::uint16_t>(z1);
		w1 = dsiPack16(x0, z0); w2 = dsiPack16(x0, y0); w3 = dsiPack16(x0, z1);
		t0 = uv10; t1 = uv00; t2 = uv01; t3 = uv11;
		plane = x0; lo[0] = hi[0] = x0;
		break;
	default: // (x1,y0,z1) (x1,y0,z0) (x1,y1,z0) (x1,y1,z1)
		v0xy = dsiPack16(x1, y0); v0z = static_cast<std::uint16_t>(z1);
		w1 = dsiPack16(x1, z0); w2 = dsiPack16(x1, y1); w3 = dsiPack16(x1, z1);
		t0 = uv01; t1 = uv11; t2 = uv10; t3 = uv00;
		plane = x1; lo[0] = hi[0] = x1;
		break;
	}
	const std::uint8_t* cmd = kDirectVtxCmd[side];

	std::uint32_t words;
	if (flat)
	{
		// dsiEmitFlatQuad()'s 13 words.
		out[0] = FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_TEX_COORD);
		out[1] = col[0];
		out[2] = t0;
		out[3] = v0xy;
		out[4] = v0z;
		out[5] = t1;
		out[6] = FIFO_COMMAND_PACK(cmd[0], FIFO_TEX_COORD, cmd[1], FIFO_TEX_COORD);
		out[7] = w1;
		out[8] = t2;
		out[9] = w2;
		out[10] = t3;
		out[11] = FIFO_COMMAND_PACK(cmd[2], 0, 0, 0);
		out[12] = w3;
		words = 13;
	}
	else
	{
		// dsiEmitAlignedQuad() without a texture switch: a COLOR wherever the
		// compiled colour changes, then TEX_COORD and the vertex.
		const std::uint32_t tex[4] = {t0, t1, t2, t3};
		const std::uint32_t vtx[4] = {0u, w1, w2, w3};
		std::uint32_t headerAt = 0, header = 0;
		unsigned inHeader = 4;
		bool headerOpen = false;
		words = 0;
		auto command = [&](std::uint32_t id)
		{
			if (inHeader == 4)
			{
				if (headerOpen)
					out[headerAt] = header;
				headerOpen = true;
				headerAt = words++;
				header = 0;
				inHeader = 0;
			}
			header |= id << (8u * inHeader);
			++inHeader;
		};
		for (int k = 0; k < 4; ++k)
		{
			if (k == 0 || col[k] != col[k - 1] || dsiDynCompileOn())
			{
				command(FIFO_COLOR);
				out[words++] = col[k];
			}
			command(FIFO_TEX_COORD);
			out[words++] = tex[k];
			if (k == 0)
			{
				command(FIFO_VERTEX16);
				out[words++] = v0xy;
				out[words++] = v0z;
			}
			else
			{
				command(cmd[k - 1]);
				out[words++] = vtx[k];
			}
		}
		if (headerOpen)
			out[headerAt] = header;
	}
	acc.compileRecordEnd += words;

	// dsiInspectQuad()'s face, cluster and cell for these corners.
	DsiGroups& table = acc.dsiGroups[0];
	int face = kDsiFaceOther;
	int cluster = 0;
	if (table.cullable)
	{
		face = g_directSideFace[side];
		if (face < 0)
		{
			// Classified once per side from a real quad of it.
			std::int32_t pc[4][3];
			auto unpack = [](std::uint32_t w, std::int32_t& a, std::int32_t& b)
			{
				a = static_cast<std::int16_t>(w & 0xFFFFu);
				b = static_cast<std::int16_t>(w >> 16);
			};
			unpack(v0xy, pc[0][0], pc[0][1]);
			pc[0][2] = static_cast<std::int16_t>(v0z);
			const std::uint32_t wk[3] = {w1, w2, w3};
			for (int k = 1; k < 4; ++k)
			{
				pc[k][0] = pc[k - 1][0]; pc[k][1] = pc[k - 1][1]; pc[k][2] = pc[k - 1][2];
				if (cmd[k - 1] == kVtxXY)
					unpack(wk[k - 1], pc[k][0], pc[k][1]);
				else
					unpack(wk[k - 1], pc[k][0], pc[k][2]);
			}
			std::int32_t ignored = 0;
			face = dsiClassifyQuadFace(pc, ignored);
			g_directSideFace[side] = static_cast<std::int8_t>(face);
		}
		cluster = (lo[0] >= kDsiClusterSplitV16 ? 1 : 0) | (lo[1] >= kDsiClusterSplitV16 ? 2 : 0) |
			(lo[2] >= kDsiClusterSplitV16 ? 4 : 0);
	}
	const int cell = face * DsiGroups::kClusterCount + cluster;
	// A tiled face continues its cell's tile part (dsiFastCompileDirectTiledReady()).
	const int group = q.tileTag != 0 ? DsiGroups::kCellCount + cell : cell;
	acc.compileQuadMeta.push_back(static_cast<std::uint16_t>((group << 8) | words));
	table.endWord[group] += words;
	if (face < kDsiFaceOther)
	{
		if (plane < table.planeMin[cell]) table.planeMin[cell] = static_cast<std::int16_t>(plane);
		if (plane > table.planeMax[cell]) table.planeMax[cell] = static_cast<std::int16_t>(plane);
	}
	std::int16_t* cmin = table.clusterMin[cluster];
	std::int16_t* cmax = table.clusterMax[cluster];
	for (int axis = 0; axis < 3; ++axis)
	{
		if (lo[axis] < cmin[axis]) cmin[axis] = static_cast<std::int16_t>(lo[axis]);
		if (hi[axis] > cmax[axis]) cmax[axis] = static_cast<std::int16_t>(hi[axis]);
	}
}

bool dsiFastCompileDirectTiledReady(RenderCapturedMesh& acc, int side, std::int32_t x0, std::int32_t x1,
	std::int32_t y0, std::int32_t y1, std::int32_t z0, std::int32_t z1, std::uint32_t tag)
{
	if (tag == 0 || tag == kDsiTwoSidedQuadTag || acc.dsiGroups.empty())
		return false;
	const DsiGroups& table = acc.dsiGroups[0];
	if ((tag >> 16) != table.tileEpoch)
		return false; // dropped by the batch path, with its bookkeeping
	int face = kDsiFaceOther;
	int cluster = 0;
	if (table.cullable)
	{
		face = g_directSideFace[side];
		if (face < 0)
			return false; // classified from the first untiled quad of that side
		// dsiFastCompileDirect()'s bounds: the plane coordinate on its own side.
		const std::int32_t lx = side == 5 ? x1 : x0, ly = side == 1 ? y1 : y0, lz = side == 3 ? z1 : z0;
		cluster = (lx >= kDsiClusterSplitV16 ? 1 : 0) | (ly >= kDsiClusterSplitV16 ? 2 : 0) |
			(lz >= kDsiClusterSplitV16 ? 4 : 0);
	}
	const int cell = face * DsiGroups::kClusterCount + cluster;
	// dsiTileSwitch(): no switch exactly when the cell's last tile is this one.
	return table.lastTile[cell] == static_cast<std::uint16_t>(tag & 0xFFFFu);
}

void dsiFastCompileSeal(RenderCapturedMesh& acc, int& stage, int& cursor)
{
	if (acc.vertexCount > 0)
	{
		// 3/4 old + 1/4 new, capped (one huge section must not make every
		// later small one reserve its size).
		int v = acc.vertexCount > 6000 ? 6000 : acc.vertexCount;
		s_dsiTypicalFastVertices = s_dsiTypicalFastVertices == 0 ? v : (s_dsiTypicalFastVertices * 3 + v) >> 2;
	}
	if (acc.dsiGroups.empty())
	{
		stage = 2;
		cursor = 0;
		return;
	}
	dsiCompileSizeGroups(acc, acc.dsiGroups[0]);
	acc.compileRecordPos = 0;
	stage = 1;
	cursor = acc.vertexCount; // the write sweep
}

// Fixed 5-word-per-vertex layout, one self-contained command header per
// vertex (matching ClassiCube's DSTexturedVertex struct, NOT this file's own
// emitColorIfChanged() run-length colour dedup in drawCapturedMeshFast()
// below): a per-vertex header must stand alone for a blind DMA replay to
// work, so a redundant GFX_COLOR word between two same-coloured vertices
// costs one packed word, not a function call -- cheap next to the per-vertex
// call overhead this removes. Only ever built for a mesh already fully
// converted to v16 position + t16 texcoord, with no normals (this path never
// emits a NORMAL command) and GL_QUADS primitives (this port's only
// captured-mesh shape).
//
// Budgeted and resumable across several calls (see
// DsiCapturedMeshRepack.h's own comment on this function for the full why --
// real-hardware evidence of a single-call "build" spike as high as 172ms when
// this used to run as one unconditional pass over a whole section's mesh --
// and the safety argument for calling it on a staging, unpublished mesh
// only): stage 0 does the position+texcoord conversion above, merged into one
// per-vertex pass (a given vertex's own conversion never depends on any
// other vertex, so nothing is lost combining them); stage 1 does the FIFO
// command compile above. The per-vertex colour/lightmap-combine logic in
// stage 1 below is kept in sync by hand with drawCapturedMeshFast()'s own
// identical loop (same existing precedent this file already follows for that
// pair) -- see that copy's own comments for why each branch exists.
PLATFORM_NTR_ARM_CODE bool dsiRepackCapturedMeshStep(RenderCapturedMesh& mesh, int terrainTextureId, int vertexBudget,
	int& stage, int& cursor, int& retryCount, bool groupFaces)
{
	++g_dsiCompiledWriteSerial;
	if (mesh.empty())
	{
		stage = 2;
		cursor = 0;
		return true;
	}
	if (stage >= 2)
		return true;
	if (vertexBudget <= 0)
		vertexBudget = mesh.vertexCount;

	std::uint8_t* raw = reinterpret_cast<std::uint8_t*>(mesh.raw.data());

	// Already converted by its writer (the chunk builder's pre-converted
	// stream): nothing for stage 0 to do -- go straight on to the compile
	// rather than walking every vertex and spending a step on it.
	if (stage == 0 && mesh.positionIsV16 && (!mesh.hasTexture || mesh.texCoordIsT16))
	{
		stage = 1;
		cursor = 0;
	}

	if (stage == 0)
	{
		// Texture residency is a per-mesh question, not a per-vertex one --
		// resolved once here, outside the per-vertex loop below.
		const DsiTexture* terrainTex = mesh.hasTexture ? textureSlot(terrainTextureId) : nullptr;
		const bool texResident = terrainTex && terrainTex->allocated && terrainTex->width > 0 && terrainTex->height > 0;
		const float texW = texResident ? static_cast<float>(terrainTex->width) : 0.0f;
		const float texH = texResident ? static_cast<float>(terrainTex->height) : 0.0f;
		const float texW16 = texW * 16.0f;
		const float texH16 = texH * 16.0f;

		const int endVertex = std::min(mesh.vertexCount, cursor + vertexBudget);
		// Elapsed-time early exit, same shape and granularity as the per-block
		// build loop's own PLATFORM_CHUNK_BUILD_STEP_US check
		// (WorldRendererDsi.cpp): vertexBudget alone bounded this call's
		// WORK, never its WALL-CLOCK TIME, which is exactly the gap a
		// real-hardware "build" spike as high as 172ms exposed before any
		// budget existed here at all (see this function's own banner). A
		// section with a lot of visible geometry can still have more
		// vertices than vertexBudget covers in time, not just in count.
		const std::uint64_t repackStepStartUs = dsiMeshStepStartOr(PlatformCompat::getMonotonicMicros());
		int stoppedAt = endVertex;
		int checked = 0;
		for (int i = cursor; i < endVertex; ++i)
		{
			std::uint8_t* vertex = raw + (std::size_t)i * mesh.stride;

			// floattov16(p * kInvVertexScale) is (v16)(p * 16): both scalings are
			// powers of two, so the result is the truncation of p * 16, taken
			// here from the exponent instead of two soft-float multiplies and a
			// conversion per component. The vertex is word aligned (stride and
			// offsets are word multiples), so plain word accesses replace the
			// memcpy calls.
			std::uint32_t* words = reinterpret_cast<std::uint32_t*>(vertex);
			const bool aligned = (reinterpret_cast<std::uintptr_t>(vertex) & 3u) == 0u &&
				(static_cast<unsigned>(mesh.texCoordOffset) & 3u) == 0u;
			if (!mesh.positionIsV16)
			{
				if (aligned)
				{
					for (int axis = 0; axis < 3; ++axis)
						words[axis] = static_cast<std::uint32_t>(static_cast<std::int32_t>(
							static_cast<v16>(JavaArithmetic::floatTimes16ToIntBits(words[axis]))));
				}
				else
				{
					float position[3];
					std::memcpy(position, vertex, sizeof(position));
					const std::int32_t posV16[3] = {
						floattov16(position[0] * kInvVertexScale),
						floattov16(position[1] * kInvVertexScale),
						floattov16(position[2] * kInvVertexScale),
					};
					std::memcpy(vertex, posV16, sizeof(posV16));
				}
			}

			if (mesh.hasTexture && texResident && !mesh.texCoordIsT16)
			{
				if (aligned)
				{
					// (uv * texW) * 16 == uv * (texW * 16): power-of-two scaling
					// commutes with the rounding of the multiply.
					std::uint32_t* uvWords = words + (static_cast<unsigned>(mesh.texCoordOffset) >> 2);
					const float u = __builtin_bit_cast(float, uvWords[0]);
					const float v = __builtin_bit_cast(float, uvWords[1]);
					uvWords[0] = static_cast<std::uint32_t>(static_cast<std::int32_t>(
						static_cast<t16>(JavaArithmetic::floatToIntBits(u * texW16))));
					uvWords[1] = static_cast<std::uint32_t>(static_cast<std::int32_t>(
						static_cast<t16>(JavaArithmetic::floatToIntBits(v * texH16))));
				}
				else
				{
					float uv[2];
					std::memcpy(uv, vertex + mesh.texCoordOffset, sizeof(uv));
					const std::int32_t uvT16[2] = {
						floattot16(uv[0] * texW),
						floattot16(uv[1] * texH),
					};
					std::memcpy(vertex + mesh.texCoordOffset, uvT16, sizeof(uvT16));
				}
			}

			if (PLATFORM_CHUNK_BUILD_STEP_US > 0 && ((++checked) & 15) == 0)
			{
				const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
				if (dsiMeshStepExpired(repackStepStartUs, nowUs, (std::uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
				{
					stoppedAt = i + 1;
					break;
				}
			}
		}
		cursor = stoppedAt;
		if (cursor < mesh.vertexCount)
			return false;

		mesh.positionIsV16 = true;
		if (mesh.hasTexture && texResident)
			mesh.texCoordIsT16 = true;
		// Texture not resident yet: fail safe -- texCoordIsT16 stays false,
		// this build's mesh keeps the (already v16-position) float-texcoord
		// draw path, and the next rebuild this section gets tries the
		// conversion again from scratch.
		stage = 1;
		cursor = 0;
		// Yield here rather than falling through to stage 1 in the same
		// call: keeps this call's added cost bounded to one stage's own
		// vertexBudget, the same shape as the per-block loop's own budget
		// above.
		return false;
	}

	// stage == 1: compile the GX FIFO command stream. A non-quad primitive
	// is a permanent, structural limitation (this compiled format has no
	// representation for anything else) -- give up for good, same as always.
	if (mesh.primitive != RenderPrimitive::Quads || !mesh.positionIsV16)
	{
		mesh.compiledCommands.clear();
		dsiDropDynSites(mesh);
		stage = 2;
		cursor = 0;
		return true;
	}

	// A textured mesh whose texture simply was not resident yet when stage 0
	// ran above is a DIFFERENT, transient case -- retry instead of giving up
	// immediately, but BOUNDED this time (DSI_MESH_REPACK_MAX_RETRIES -- see
	// its own comment, DsiWorldTuning.h, for the real-hardware regression an
	// earlier, uncapped version of this retry caused: a mesh whose texture
	// never became resident never finished repacking, which meant it never
	// published at all -- not slow, invisible, forever). Retrying a bounded
	// number of times keeps the self-heal for the common case (texture shows
	// up within the next frame or two) while guaranteeing this always
	// eventually reaches stage 2 one way or another, same as the simpler
	// give-up-immediately version always did.
	if (!mesh.texCoordIsT16)
	{
		if (!mesh.hasTexture || retryCount >= DSI_MESH_REPACK_MAX_RETRIES)
		{
			// No texture to ever become resident, or already retried as many
			// times as this is willing to -- give up exactly like a non-quad
			// primitive does.
			mesh.compiledCommands.clear();
			dsiDropDynSites(mesh);
			stage = 2;
			cursor = 0;
			return true;
		}
		++retryCount;
		stage = 0;
		cursor = 0;
		return false;
	}
	retryCount = 0;

	// Every quad mesh without normals -- terrain sections, the HUD caches,
	// clouds -- compiles to compact self-contained quad records
	// (dsiCompileCompactStep()); groupFaces additionally splits opaque
	// terrain into DsiCompiledGroups' face/cluster cells for the draw-time
	// cull. Meshes with normals keep the legacy fixed-size records below.
	if (cursor == 0)
	{
		mesh.dsiLightGen = g_lightmapGeneration;
		mesh.dsiDynKey = 0; // compiled without the dynamic light
		mesh.dsiDynLitClusters = 0;
	}
	if (!mesh.hasNormals && (mesh.vertexCount & 3) == 0)
		return dsiCompileCompactStep(mesh, vertexBudget, stage, cursor, groupFaces);

	// Entity/mob model meshes (ModelRenderer's cube-based ModelBox/TexturedQuad
	// geometry, cached the same "replay this many frames unchanged" way
	// terrain sections and the HUD caches are -- see ModelRenderer.cpp's own
	// PLATFORM_MODEL_IMMEDIATE comment) carry per-vertex normals; terrain
	// never does (block faces get their shading from hasBrightness/hasColor
	// instead, never from a GL normal -- confirmed by RenderBlocks.cpp never
	// calling setNormal()), so this branch is unreached for every terrain
	// mesh today and changes nothing about that already-shipped path. Six
	// words/vertex instead of five: NORMAL joins COLOR/TEX_COORD/VERTEX16 as
	// a fourth real packed command (replacing the no-normal record's FIFO_NOP
	// pad), still exactly filling FIFO_COMMAND_PACK's 4-command header, plus
	// its own one parameter word.
	const std::size_t wordsPerVertex = mesh.hasNormals ? 6 : 5;
	const std::uint32_t kHeader = mesh.hasNormals
		? FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_NORMAL, FIFO_VERTEX16)
		: FIFO_COMMAND_PACK(FIFO_COLOR, FIFO_TEX_COORD, FIFO_VERTEX16, FIFO_NOP);
	const int endVertex = std::min(mesh.vertexCount, cursor + vertexBudget);

	if (cursor == 0)
	{
		mesh.compiledCommands.assign((std::size_t)mesh.vertexCount * wordsPerVertex, 0u);
		dsiDropDynSites(mesh);
		mesh.dsiGroups.clear();
	}
	std::uint32_t* out = mesh.compiledCommands.data() + (std::size_t)cursor * wordsPerVertex;

	// Same elapsed-time early exit as stage 0 above -- this per-vertex loop
	// does more work per vertex (lightmap/color blend plus the FIFO bit-pack),
	// so it is at least as exposed to the "vertexBudget bounds count, not
	// time" gap that caused the original unbudgeted-repack spike.
	const std::uint64_t repackStepStartUs = dsiMeshStepStartOr(PlatformCompat::getMonotonicMicros());
	int stoppedAt = endVertex;
	int checked = 0;
	for (int i = cursor; i < endVertex; ++i)
	{
		const std::uint8_t* vertex = raw + (std::size_t)i * mesh.stride;

		std::uint8_t r = 255, g = 255, b = 255;
		bool haveLightmapColor = false;
		std::uint8_t lightmapR = 255, lightmapG = 255, lightmapB = 255;
		if (mesh.hasBrightness)
		{
			std::int32_t packedBrightness = 0;
			std::memcpy(&packedBrightness, vertex + mesh.brightnessOffset, sizeof(packedBrightness));
			const float lightU = static_cast<float>(packedBrightness & 0xffff) / 256.0f;
			const float lightV = static_cast<float>((packedBrightness >> 16) & 0xffff) / 256.0f;
			haveLightmapColor = lightmapColorAt(lightU, lightV, lightmapR, lightmapG, lightmapB);
		}
		if (mesh.hasColor)
		{
			std::uint8_t rgba[4];
			std::memcpy(rgba, vertex + mesh.colorOffset, sizeof(rgba));
			if (haveLightmapColor)
			{
				r = static_cast<std::uint8_t>((static_cast<int>(lightmapR) * rgba[0]) / 255);
				g = static_cast<std::uint8_t>((static_cast<int>(lightmapG) * rgba[1]) / 255);
				b = static_cast<std::uint8_t>((static_cast<int>(lightmapB) * rgba[2]) / 255);
			}
			else
			{
				r = rgba[0]; g = rgba[1]; b = rgba[2];
			}
		}
		else if (haveLightmapColor)
		{
			r = lightmapR; g = lightmapG; b = lightmapB;
		}

		std::int32_t uvT16[2];
		std::memcpy(uvT16, vertex + mesh.texCoordOffset, sizeof(uvT16));
		std::int32_t posV16[3];
		std::memcpy(posV16, vertex, sizeof(posV16));

		out[0] = kHeader;
		out[1] = static_cast<std::uint32_t>(RGB15(r >> 3, g >> 3, b >> 3));
		out[2] = static_cast<std::uint32_t>(TEXTURE_PACK(static_cast<t16>(uvT16[0]), static_cast<t16>(uvT16[1])));
		int outIdx = 3;
		if (mesh.hasNormals)
		{
			// Same int8 -> float -> v10 path glNormal3f() does at draw time
			// in the per-vertex fallback below (and in drawInterleavedMesh()
			// above) -- matched here bit-for-bit (not a shortcut from int8
			// straight to v10) so a mesh that becomes eligible for this fast
			// path shades identically to one that does not.
			constexpr float kInvNormalScale = 1.0f / 127.0f;
			std::int8_t normal[3];
			std::memcpy(normal, vertex + mesh.normalOffset, sizeof(normal));
			out[outIdx++] = static_cast<std::uint32_t>(NORMAL_PACK(
				floattov10(normal[0] * kInvNormalScale),
				floattov10(normal[1] * kInvNormalScale),
				floattov10(normal[2] * kInvNormalScale)));
		}
		out[outIdx++] = (static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[1])) << 16)
		       | (static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[0])) & 0xFFFFu);
		out[outIdx++] = static_cast<std::uint32_t>(static_cast<std::uint16_t>(posV16[2]));
		out += wordsPerVertex;

		if (PLATFORM_CHUNK_BUILD_STEP_US > 0 && ((++checked) & 15) == 0)
		{
			const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
			if (dsiMeshStepExpired(repackStepStartUs, nowUs, (std::uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
			{
				stoppedAt = i + 1;
				break;
			}
		}
	}
	cursor = stoppedAt;
	if (cursor < mesh.vertexCount)
		return false;

	mesh.compiledAlpha31 = dsiCompiledMeshAlpha31(mesh);
	stage = 2;
	cursor = 0;
	return true;
}

// Bumped by everything that writes compiled GX words (the compile steps, the
// relight, a mesh copy). The DMA replay cleans the data cache only when it
// moved since the last clean: published terrain is never written again, and
// walking every 32-byte line of every burst (DC_FlushRange, 1000-2800 lines
// a section) each frame was work for nothing.
std::uint32_t g_dsiCompiledWriteSerial = 1;
void RenderCapturedMesh::DsiCompiledWriteMark::bump() { ++g_dsiCompiledWriteSerial; }

namespace
{
std::uint32_t s_dsiCleanSerial = 0;

// One BEGIN_VTXS block fed by one or more DMA bursts of compiled records
// straight into the GX FIFO -- the same DMA call ClassiCube's CallDrawList()
// (src/nds/Graphics_NDS.c) makes, i.e. libnds's glCallList() minus the
// list-length prefix word this call site never needs.
//
// The busy-waits are load-bearing: the "all channels idle" one before each
// kick works around the documented multi-channel DMA hardware bug libnds's
// own glCallList() guards against, and the one after it keeps any later
// direct GX register write (glEnd(), the next section's matrix commands)
// from landing in the middle of a packed command's parameter words.
//
// CACHE COHERENCY: the DMA reads main RAM behind the ARM9's data cache, so
// every burst is flushed first -- compiledCommands may still sit in dirty
// lines from the compile or from a mesh copy one call earlier.
//
// The DMA-wait diagnostic is taken once per block (first kick to last
// completion, flushes included) rather than per burst, so a grouped mesh's
// several bursts do not pay for several 64-bit clock conversions each.
struct DsiGxBurstWriter
{
	explicit DsiGxBurstWriter(GL_GLBEGIN_ENUM primitive) : primitive(primitive) {}

	void send(const std::uint32_t* words, std::uint32_t count)
	{
		if (count == 0)
			return;
		if (!begun)
		{
			glBegin(primitive);
			begun = true;
			startUs = PlatformCompat::getMonotonicMicros();
		}
		// The ARM946E-S data cache is 4 KB: a range flush walks every 32-byte
		// line of the range (a compiled terrain section is 30-90 KB, ~1000-
		// 2800 lines) although at most 128 can be cached, while DC_FlushAll()
		// cleans those 128 directly and covers any range. It also evicts
		// whatever else was cached, which this code then reloads, so it only
		// pays off well past 4 KB; 16 KB keeps a margin on that refill cost.
		// Flushed after the all-channels-idle wait: a whole-cache clean writes
		// back lines outside this buffer too, so no other ARM9 DMA may be
		// mid-transfer underneath them.
		while (dmaBusy(0) || dmaBusy(1) || dmaBusy(2) || dmaBusy(3))
			;
		// Every compiled word still dirty in the cache was written after the
		// last clean (g_dsiCompiledWriteSerial moved): one whole-cache clean
		// then, none otherwise.
		if (s_dsiCleanSerial != g_dsiCompiledWriteSerial)
		{
			DC_FlushAll();
			s_dsiCleanSerial = g_dsiCompiledWriteSerial;
		}
		// Not waited for here: the CPU goes on with the next run's cull
		// test while the DMA feeds the FIFO. The next send() waits at its
		// top, and end() before the next command the CPU writes (glEnd()).
		dmaSetParams(0, words, (void*)&GFX_FIFO, DMA_FIFO | count);
#if defined(DSI_AB_LEGACY)
		while (dmaBusy(0)) // A/B test build: the DMA waited for, as before
			;
#endif
		++bursts;
	}

	void end()
	{
		if (!begun)
			return;
		while (dmaBusy(0))
			;
		glEnd();
		begun = false;
		dsiRecordDmaWait((long long)(PlatformCompat::getMonotonicMicros() - startUs));
	}

	GL_GLBEGIN_ENUM primitive;
	bool begun = false;
	int bursts = 0;
	std::uint64_t startUs = 0;
};

// Whether part 1 of a grouped mesh (per-tile texture switches) can be
// replayed: its TEX_FORMAT words point at tile textures that must still exist.
bool dsiTilePartDrawable(const DsiGroups& table)
{
	return table.tileEpoch == g_tileCache.epoch;
}

// Cluster c of a grouped mesh against the armed section frustum: the AABB
// corner that maximises each plane must stay above -frustumMargin. 32-bit
// arithmetic is exact here: |plane coefficient| <= 4137 (unit normal, 1.02
// length slack, x 4096), |coordinate| <= 32768 (int16, empty clusters hold
// INT16_MAX) and |planeD| <= 2^30 (clamped by the caller), so the sum stays
// below 1.48e9 < 2^31. Was 64-bit: two-register multiplies and compares on
// the ARM9 for 48 plane tests a section.
bool dsiClusterInFrustum(const DsiGroups& table, int c)
{
	const DsiSectionCull& cull = g_sectionCull;
	const std::int16_t* lo = table.clusterMin[c];
	const std::int16_t* hi = table.clusterMax[c];
	const std::int32_t limit = -cull.frustumMargin;
	for (int i = 0; i < 6; ++i)
	{
		const std::int32_t a = cull.planeA[i], b = cull.planeB[i], cc = cull.planeC[i];
		const std::int32_t value = a * (a > 0 ? hi[0] : lo[0]) + b * (b > 0 ? hi[1] : lo[1]) +
			cc * (cc > 0 ? hi[2] : lo[2]) + cull.planeD[i];
		if (value < limit)
			return false;
	}
	return true;
}

// Puts the real binding back on the hardware after compiled records switched
// TEXIMAGE_PARAM behind libnds's back (the per-tile part of a grouped mesh).
// libnds glBindTexture() returns early when the name is already its "active"
// texture, and its bookkeeping never saw those raw TEX_FORMAT writes -- so a
// plain glBindTexture(0, g_boundTexture) was a no-op and the geometry engine
// kept the LAST TILE's texture for everything drawn after the terrain until
// something happened to bind another name: water, held items and hotbar
// icons showed an uncoloured grass tile (real-hardware photos of build
// 57b7383). Binding name 0 first clears libnds's record (and TEX_FORMAT/
// PAL_FORMAT), so the second call really writes the atlas's format and
// palette again. Nothing is drawn in between.
void dsiReissueBoundTexture()
{
	if (g_boundTexture <= 0 || g_textureSuppressed)
		return;
	glBindTexture(0, 0);
	glBindTexture(0, g_boundTexture);
}

// Replays a grouped mesh (DsiCompiledGroups): every group whose cluster is
// outside the armed frustum, or whose faces all point away from the armed
// eye, is skipped before its DMA; contiguous kept groups go as one burst.
// Part 0 (atlas quads) first, then part 1 (per-tile quads, which carry their
// own TEX_FORMAT switches), after which the atlas binding is re-issued
// directly (dsiReissueBoundTexture()) -- renderBindTexture()'s dedup still
// believes the atlas is bound.
// Returns the number of quads sent.
int dsiDrawCompiledGroups(const RenderCapturedMesh& mesh, DsiGxBurstWriter& burst)
{
	const DsiGroups& table = mesh.dsiGroups[0];
	const std::uint32_t* words = mesh.compiledCommands.data();
	const bool cull = table.cullable && g_sectionCullActive;

	// The groups holding words, per part, worked out once per mesh: the loop
	// below used to step through all 2 x 64 groups of both meshes of every
	// section every frame, most of them empty.
	if (table.dsiNonEmptyTotal != table.endWord[DsiGroups::kGroupCount - 1])
	{
		std::uint64_t mask[2] = {0u, 0u};
		std::uint32_t begin = 0;
		for (int g = 0; g < DsiGroups::kGroupCount; ++g)
		{
			if (table.endWord[g] > begin)
				mask[g / DsiGroups::kCellCount] |= std::uint64_t{1} << (g % DsiGroups::kCellCount);
			begin = table.endWord[g];
		}
		table.dsiNonEmpty[0] = mask[0];
		table.dsiNonEmpty[1] = mask[1];
		table.dsiNonEmptyTotal = table.endWord[DsiGroups::kGroupCount - 1];
	}
	// Frustum tests only for the clusters a kept group can be in.
	unsigned usedClusters = 0;
	{
		const std::uint64_t any = table.dsiNonEmpty[0] | table.dsiNonEmpty[1];
		for (int f = 0; f < DsiGroups::kFaceCount; ++f)
			usedClusters |= static_cast<unsigned>(any >> (f * DsiGroups::kClusterCount)) & 0xFFu;
	}
	bool clusterVisible[DsiGroups::kClusterCount];
	for (int c = 0; c < DsiGroups::kClusterCount; ++c)
		clusterVisible[c] = !cull || !g_sectionCull.frustum || ((usedClusters >> c) & 1u) == 0u ||
			dsiClusterInFrustum(table, c);

	int sentQuads = 0;
	bool twoSidedOn = false;
	for (int part = 0; part < 2; ++part)
	{
		if (part == 1 && !(table.hasTilePart && dsiTilePartDrawable(table)))
			break;
		const int burstsBefore = burst.bursts;
		std::uint32_t runBegin = 0, runEnd = 0;
		bool runOpen = false;
		// Two 32-bit halves: a 64-bit count-trailing-zeros is a libgcc call.
		for (int half = 0; half < 2; ++half)
		for (std::uint32_t pending = static_cast<std::uint32_t>(table.dsiNonEmpty[part] >> (half * 32));
		     pending != 0u; pending &= pending - 1u)
		{
			const int cell = half * 32 + __builtin_ctz(pending);
			const int g = part * DsiGroups::kCellCount + cell;
			const std::uint32_t groupBegin = g == 0 ? 0u : table.endWord[g - 1];
			const std::uint32_t groupEnd = table.endWord[g];
			{
				const int face = cell / DsiGroups::kClusterCount;
				const bool inFrustum = clusterVisible[cell % DsiGroups::kClusterCount];
				bool facing = true;
				if (cull && inFrustum && g_sectionCull.faceCull && face < kDsiFaceOther)
				{
					// The cell's faces lie in planes [planeMin, planeMax] along
					// axis face>>1. A +direction face is front-facing only from
					// the + side of its plane, so the cell is invisible once the
					// eye (widened by the margin) is not past its lowest plane;
					// mirrored for -direction faces.
					const int axis = face >> 1;
					facing = (face & 1) == 0
						? g_sectionCull.eye[axis] + g_sectionCull.eyeMargin > table.planeMin[cell]
						: g_sectionCull.eye[axis] - g_sectionCull.eyeMargin < table.planeMax[cell];
				}

				const int groupQuadsEst = static_cast<int>((groupEnd - groupBegin) / 13u);
				const bool admitted = !(inFrustum && facing) || dsiTerrainGuardAdmit(groupQuadsEst);
				if (inFrustum && facing && admitted && face == kDsiFaceTwoSided && !twoSidedOn)
				{
					// The two-sided groups come last in part 0: what is queued
					// goes first, then culling is turned off for the next
					// BEGIN (POLYGON_ATTR latches there) and put back after.
					if (runOpen)
						burst.send(words + runBegin, runEnd - runBegin);
					runOpen = false;
					burst.end();
					GFX_POLY_FORMAT = g_dsiPolyBits | POLY_CULL_NONE;
					twoSidedOn = true;
				}
				if (inFrustum && facing && admitted)
				{
					if (runOpen && runEnd == groupBegin)
					{
						runEnd = groupEnd;
					}
					else
					{
						if (runOpen)
							burst.send(words + runBegin, runEnd - runBegin);
						runBegin = groupBegin;
						runEnd = groupEnd;
						runOpen = true;
					}
					// Quads approximated from the group's words (a flat-lit
					// record is 13): the per-group counts were only for this
					// and the perf line, 256 bytes a section mesh.
					const int groupQuads = groupQuadsEst;
					sentQuads += groupQuads;
					if (cull)
						g_dsiCullQuadsDrawn += groupQuads;
				}
				else if (!inFrustum)
				{
					g_dsiCullQuadsSkippedFrustum += static_cast<int>((groupEnd - groupBegin) / 13u);
				}
				else
				{
					g_dsiCullQuadsSkippedFace += static_cast<int>((groupEnd - groupBegin) / 13u);
				}
			}
		}
		if (runOpen)
			burst.send(words + runBegin, runEnd - runBegin);
		if (twoSidedOn)
		{
			burst.end();
			GFX_POLY_FORMAT = g_dsiPolyBits;
			twoSidedOn = false;
		}

		if (part == 1 && burst.bursts != burstsBefore)
		{
			burst.end();
			dsiReissueBoundTexture();
		}
	}
	return sentQuads;
}

// Draw-time counterpart of drawInterleavedMesh() above, for captured meshes:
// identical per-vertex colour/lightmap/normal/texcoord handling (kept in
// sync by hand -- the two diverge only in how position reaches the GPU).
// mesh.positionIsV16 tells this which of two sources drove the capture: a
// section dsiRepackCapturedMeshStep() already converted (take the pre-
// converted v16 triple straight off the buffer, glVertex3v16(), no
// per-frame float math), or anything else that goes through the generic
// RenderStaticMesh path without that extra step -- RenderGlobal.cpp's sky/
// star meshes, GuiIngame.cpp's HUD caches -- which still carries plain
// float position and needs the same conversion drawInterleavedMesh() does.
// The common case on its own, small enough to sit in ITCM (itcm_hot.txt): a
// compiled quad mesh with no cull groups -- every entity-model part, drawn a
// dozen times a frame per mob. Same operations, in the same order, as the
// start of drawCapturedMeshFast() and its compiled branch below.
__attribute__((noinline)) bool dsiDrawCompiledQuadsSimple(const RenderCapturedMesh& mesh)
{
	if (mesh.hasColor)
	{
		g_poly.alpha31 = mesh.compiledAlpha31;
		markPolyDirty();
	}

	dsiApplyDrawState();

	glPushMatrix();
	glScalef32(kVertexScaleFixed, kVertexScaleFixed, kVertexScaleFixed);

	DsiGxBurstWriter burst(GL_QUADS);
	burst.send(mesh.compiledCommands.data(), static_cast<std::uint32_t>(mesh.compiledCommands.size()));
	burst.end();
	glPopMatrix(1);
	dsiRecordCapturedMeshReplay(true, mesh.vertexCount);
	return true;
}

// dsiRelightCompiledMesh()'s per-frame allowance (reset by renderSubmitFrame()).
constexpr std::uint32_t kDsiRelightWordsPerFrame = 8192; // ~1 ms a frame at most (was 16384)
std::uint32_t g_dsiRelightWordsThisFrame = 0;

__attribute__((noinline)) bool drawCapturedMeshFast(const RenderCapturedMesh& mesh)
{
	if (mesh.empty())
		return false;

	const std::uint8_t* base = reinterpret_cast<const std::uint8_t*>(mesh.raw.data());

	// Two one-shot diagnostics that used to live here -- the original "terrain
	// has no texture pattern at all" check, and the grass/leaves grey-tint
	// brightness-decoding investigation -- were removed once both bugs they
	// were chasing were confirmed fixed by the user on real hardware. See git
	// history if either investigation is needed again.

	// Same translucency approximation as drawInterleavedMesh() -- see its
	// own comment on why first+last vertex alpha is sampled, not scanned. A
	// compiled mesh carries it precomputed (compiledAlpha31): it may already
	// have released raw.
	if (mesh.hasColor)
	{
		if (!mesh.compiledCommands.empty())
		{
			g_poly.alpha31 = mesh.compiledAlpha31;
		}
		else
		{
			std::uint8_t alphaFirst;
			std::memcpy(&alphaFirst, base + mesh.colorOffset + 3, sizeof(alphaFirst));
			std::uint8_t alphaLast = alphaFirst;
			if (mesh.vertexCount > 1)
				std::memcpy(&alphaLast, base + (std::size_t)(mesh.vertexCount - 1) * mesh.stride + mesh.colorOffset + 3, sizeof(alphaLast));
			const unsigned int alphaSum = static_cast<unsigned int>(alphaFirst) + static_cast<unsigned int>(alphaLast);
			const float averageAlpha = static_cast<float>(alphaSum) / (255.0f * 2.0f);
			g_poly.alpha31 = static_cast<std::uint8_t>(averageAlpha * 31.0f + 0.5f);
		}
		markPolyDirty();
	}

	dsiApplyDrawState();

	GL_GLBEGIN_ENUM glPrimitive = GL_TRIANGLES;
	switch (mesh.primitive)
	{
		case RenderPrimitive::Triangles:
		case RenderPrimitive::TriangleStrip:
		case RenderPrimitive::TriangleFan:
			glPrimitive = GL_TRIANGLES;
			break;
		case RenderPrimitive::Quads:
			glPrimitive = GL_QUADS;
			break;
		default:
			return false;
	}

	glPushMatrix();
	glScalef32(kVertexScaleFixed, kVertexScaleFixed, kVertexScaleFixed);

	if (!mesh.compiledCommands.empty())
	{
		// The daylight moved since this mesh was compiled, or the dynamic
		// light it should carry changed: recolour it (a bounded number of
		// words a frame; the rest catch up over the next frames).
		const std::uint32_t dynKey = dsiDynKeyForDraw();
		if ((mesh.dsiLightGen != g_lightmapGeneration || mesh.dsiDynKey != dynKey) &&
			g_dsiRelightWordsThisFrame < kDsiRelightWordsPerFrame)
		{
			const std::uint64_t relightStartUs = PlatformCompat::getMonotonicMicros();
			g_dsiRelightWordsThisFrame += dsiRelightCompiledMeshDyn(const_cast<RenderCapturedMesh&>(mesh), dynKey);
			g_dsiRelightUsWindow += static_cast<std::uint32_t>(PlatformCompat::getMonotonicMicros() - relightStartUs);
		}
	}
	if (!mesh.compiledCommands.empty())
	{
		// Fast path: dsiRepackCapturedMeshStep() (see its own banner comment
		// above) already compiled this mesh into packed GX command records
		// once, back when it was repacked -- replay them by DMA straight into
		// the geometry engine's FIFO port (DsiGxBurstWriter) instead of the
		// per-vertex libnds call loop below, which still handles every mesh
		// that is not compiled (yet). A grouped mesh (opaque terrain) is
		// replayed group by group so the armed section cull can drop what
		// the camera cannot see; anything else is one burst.
		DsiGxBurstWriter burst(glPrimitive);
		int sentVertices = mesh.vertexCount;
		if (mesh.dsiGroups.empty())
		{
			if (!dsiTerrainGuardAdmit(mesh.vertexCount / 4))
			{
				glPopMatrix(1);
				return false;
			}
			burst.send(mesh.compiledCommands.data(), static_cast<std::uint32_t>(mesh.compiledCommands.size()));
		}
		else
			sentVertices = 4 * dsiDrawCompiledGroups(mesh, burst);
		burst.end();
		glPopMatrix(1);
		dsiRecordCapturedMeshReplay(true, sentVertices);
		return true;
	}

	bool haveLastColor = false;
	std::uint8_t lastColorR = 0, lastColorG = 0, lastColorB = 0;
	auto emitColorIfChanged = [&](std::uint8_t r, std::uint8_t g, std::uint8_t b)
	{
		if (haveLastColor && r == lastColorR && g == lastColorG && b == lastColorB)
			return;
		glColor3b(r, g, b);
		lastColorR = r;
		lastColorG = g;
		lastColorB = b;
		haveLastColor = true;
	};

	const bool positionIsV16 = mesh.positionIsV16;
	const bool texCoordIsT16 = mesh.texCoordIsT16;

	// A repacked mesh (v16 positions: an entity model part, drawn every
	// frame against the same texture) keeps the words glTexCoord2f() and
	// glNormal3f() would compute per vertex -- soft-float multiplies and
	// double compares (floattov10's 0.998 test), ~60% of an ARM-emulated
	// Ender Dragon model render -- worked out once for the bound texture's
	// size: the same float expressions, so the same words.
	const std::uint32_t* vertexCache = nullptr;
	if (positionIsV16 && !texCoordIsT16 && mesh.hasTexture)
	{
		const std::uint32_t texFormat = glGetTexParameter();
		if (texFormat != 0u)
		{
			const std::uint32_t key = 0x80000000u | ((texFormat >> 20) & 0x3fu);
			RenderCapturedMesh& cached = const_cast<RenderCapturedMesh&>(mesh);
			const std::size_t words = static_cast<std::size_t>(mesh.vertexCount) * 2u;
			if (cached.dsiVertexCacheKey != key || cached.dsiVertexCache.size() != words)
			{
				const float texWidth = static_cast<float>(8 << ((texFormat >> 20) & 7u));
				const float texHeight = static_cast<float>(8 << ((texFormat >> 23) & 7u));
				cached.dsiVertexCache.resize(words);
				for (int i = 0; i < mesh.vertexCount; ++i)
				{
					const std::uint8_t* vertex = base + (std::size_t)i * mesh.stride;
					float uv[2];
					std::memcpy(uv, vertex + mesh.texCoordOffset, sizeof(uv));
					const std::uint32_t tu = static_cast<std::uint32_t>(static_cast<int>((texWidth * uv[0]) * 16.0f)) & 0xffffu;
					const std::uint32_t tv = static_cast<std::uint32_t>(static_cast<int>((texHeight * uv[1]) * 16.0f));
					std::uint32_t normalWord = 0u;
					if (mesh.hasNormals)
					{
						constexpr float kInvNormalScale = 1.0f / 127.0f;
						std::int8_t normal[3];
						std::memcpy(normal, vertex + mesh.normalOffset, sizeof(normal));
						const float nx = normal[0] * kInvNormalScale, ny = normal[1] * kInvNormalScale,
							nz = normal[2] * kInvNormalScale;
						normalWord = NORMAL_PACK(floattov10(nx), floattov10(ny), floattov10(nz));
					}
					cached.dsiVertexCache[2u * i] = tu | (tv << 16);
					cached.dsiVertexCache[2u * i + 1u] = normalWord;
				}
				cached.dsiVertexCacheKey = key;
			}
			vertexCache = cached.dsiVertexCache.data();
		}
	}

	glBegin(glPrimitive);
	for (int i = 0; i < mesh.vertexCount; ++i)
	{
		const std::uint8_t* vertex = base + (std::size_t)i * mesh.stride;

		bool haveLightmapColor = false;
		std::uint8_t lightmapR = 255, lightmapG = 255, lightmapB = 255;
		if (mesh.hasBrightness)
		{
			// See drawInterleavedMesh()'s identical block above for the full
			// explanation: this field is Tessellator's single packed
			// (skyLight << 20) | (blockLight << 4) int, not a float[2] u,v
			// pair -- reading 8 bytes here used to run past this field (into
			// the next vertex, or past the buffer's end for a mesh's last
			// vertex).
			std::int32_t packedBrightness = 0;
			std::memcpy(&packedBrightness, vertex + mesh.brightnessOffset, sizeof(packedBrightness));
			const float lightU = static_cast<float>(packedBrightness & 0xffff) / 256.0f;
			const float lightV = static_cast<float>((packedBrightness >> 16) & 0xffff) / 256.0f;
			haveLightmapColor = lightmapColorAt(lightU, lightV, lightmapR, lightmapG, lightmapB);
		}
		if (mesh.hasColor)
		{
			std::uint8_t rgba[4];
			std::memcpy(rgba, vertex + mesh.colorOffset, sizeof(rgba));
			if (haveLightmapColor)
			{
				emitColorIfChanged(static_cast<std::uint8_t>((static_cast<int>(lightmapR) * rgba[0]) / 255),
				                   static_cast<std::uint8_t>((static_cast<int>(lightmapG) * rgba[1]) / 255),
				                   static_cast<std::uint8_t>((static_cast<int>(lightmapB) * rgba[2]) / 255));
			}
			else
			{
				emitColorIfChanged(rgba[0], rgba[1], rgba[2]);
			}
		}
		else if (haveLightmapColor)
		{
			emitColorIfChanged(lightmapR, lightmapG, lightmapB);
		}
		else
		{
			// FIXED: a mesh with neither per-vertex colour nor a lightmap
			// value (mesh.hasColor and haveLightmapColor both false -- e.g.
			// GuiIngame.cpp's renderPlayerStatusHudGeometry(), which emits
			// hearts/food/armor icons via addVertexWithUV() alone and never
			// calls setColorOpaque()/setBrightness()) used to leave this
			// branch entirely unreached: no glColor3b() call at all, so
			// GFX_COLOR simply kept whatever value the previous, unrelated
			// draw call last set it to. This engine always runs in
			// POLY_MODULATION (applyPolyFormatIfDirty() above never sets
			// POLY_DECAL -- see its own comment), where
			// FinalColor = TexColor * VertexColor: if that inherited colour
			// happened to be dark or black (a plausible leftover from the
			// world's own terrain draw call immediately preceding the HUD
			// overlay pass), an otherwise-correct red heart/food icon
			// (icons.png's pixel data confirmed correct via this port's own
			// per-rect opacity scan) rendered solid black regardless of its
			// real texture colour -- the exact "hearts render black" report.
			// Vanilla OpenGL's own default vertex colour when glColor is
			// never called is opaque white (a no-op multiplier), so default
			// to that explicitly here instead of silently inheriting
			// whatever colour happens to still be resident from an earlier,
			// unrelated draw.
			emitColorIfChanged(255, 255, 255);
		}
		if (vertexCache != nullptr)
		{
			if (mesh.hasNormals)
				glNormal(vertexCache[2 * i + 1]);
			GFX_TEX_COORD = vertexCache[2 * i];
		}
		else if (mesh.hasNormals)
		{
			constexpr float kInvNormalScale = 1.0f / 127.0f;
			std::int8_t normal[3];
			std::memcpy(normal, vertex + mesh.normalOffset, sizeof(normal));
			glNormal3f(normal[0] * kInvNormalScale, normal[1] * kInvNormalScale, normal[2] * kInvNormalScale);
		}
		if (mesh.hasTexture && vertexCache == nullptr)
		{
			if (texCoordIsT16)
			{
				std::int32_t uvT16[2];
				std::memcpy(uvT16, vertex + mesh.texCoordOffset, sizeof(uvT16));
				glTexCoord2t16(static_cast<t16>(uvT16[0]), static_cast<t16>(uvT16[1]));
			}
			else
			{
				float uv[2];
				std::memcpy(uv, vertex + mesh.texCoordOffset, sizeof(uv));
				glTexCoord2f(uv[0], uv[1]);
			}
		}

		if (positionIsV16)
		{
			std::int32_t posV16[3];
			std::memcpy(posV16, vertex, sizeof(posV16));
			glVertex3v16(static_cast<v16>(posV16[0]), static_cast<v16>(posV16[1]), static_cast<v16>(posV16[2]));
		}
		else
		{
			float position[3];
			std::memcpy(position, vertex, sizeof(position));
			glVertex3f(position[0] * kInvVertexScale, position[1] * kInvVertexScale, position[2] * kInvVertexScale);
		}
	}
	glEnd();
	glPopMatrix(1);

	dsiRecordCapturedMeshReplay(false, mesh.vertexCount);
	return true;
}

} // namespace

bool renderDrawCaptured(const RenderCapturedMesh& mesh)
{
	// A compiled, ungrouped quad mesh (an entity-model part) takes the short
	// path; everything else the full function.
	if (mesh.primitive == RenderPrimitive::Quads && !mesh.compiledCommands.empty() && mesh.dsiGroups.empty())
		return dsiDrawCompiledQuadsSimple(mesh);
	return drawCapturedMeshFast(mesh);
}

// -----------------------------------------------------------------------------
// State -- VERIFIED unless noted.
// -----------------------------------------------------------------------------

void renderEnable(RenderCapability capability)
{
	switch (capability)
	{
		// Texture2D/AlphaTest/Blend/Fog never touch DISP3DCNT here: it is
		// re-latched by the rendering engine at every vblank, so writing it
		// mid-frame repaints whole refreshes -- see the "GL capability toggles
		// vs. the 3D engine's rendering registers" block above.
		case RenderCapability::Texture2D:
			g_texture2DEnabled = 1; // the real binding comes back on the next draw
			break;
		case RenderCapability::AlphaTest:
			break; // fixed on, at kDsiAlphaTestRef
		case RenderCapability::Blend:
			if (g_blendEnabled == 1) break;
			g_blendEnabled = 1;
			g_poly.blendEnabled = true;
			markPolyDirty();
			break;
		case RenderCapability::Fog:
			g_poly.fogEnabled = true;
			markPolyDirty();
			break;
		case RenderCapability::CullFace:  g_poly.cullEnabled = true; markPolyDirty(); break;
		case RenderCapability::Light0:    g_poly.light0 = true; markPolyDirty(); break;
		case RenderCapability::Light1:    g_poly.light1 = true; markPolyDirty(); break;
		// APPROXIMATED: DS has no ColorMaterial/DepthTest-disable/Normalize/
		// RescaleNormal/PolygonOffsetFill/Lighting-as-a-toggle equivalents.
		// Lighting itself is implied by Light0/Light1 being on; the rest are
		// safe no-ops on this hardware (DepthTest is always on for opaque
		// polygons -- see renderDepthMask for the closest available control).
		default: break;
	}
}

bool dsiPolyFogEnabled() { return g_poly.fogEnabled; }

void renderDisable(RenderCapability capability)
{
	switch (capability)
	{
		// See renderEnable(): per-polygon state only, never DISP3DCNT.
		case RenderCapability::Texture2D:
			g_texture2DEnabled = 0; // TEXIMAGE_PARAM 0 from the next draw on
			break;
		case RenderCapability::AlphaTest:
			break; // fixed on, at kDsiAlphaTestRef
		case RenderCapability::Blend:
			if (g_blendEnabled == 0) break;
			g_blendEnabled = 0;
			g_poly.blendEnabled = false;
			markPolyDirty();
			break;
		case RenderCapability::Fog:
			g_poly.fogEnabled = false;
			markPolyDirty();
			break;
		case RenderCapability::CullFace:  g_poly.cullEnabled = false; markPolyDirty(); break;
		case RenderCapability::Light0:    g_poly.light0 = false; markPolyDirty(); break;
		case RenderCapability::Light1:    g_poly.light1 = false; markPolyDirty(); break;
		default: break;
	}
}

// APPROXIMATED: the DS 3D engine has no generalised src/dst blend-factor
// pipeline, only "this polygon has alpha N" (POLY_ALPHA, applied through
// renderColor4f below) plus the GL_BLEND on/off toggle above. Minecraft only
// ever calls this with (SrcAlpha, OneMinusSrcAlpha) or (SrcAlpha,
// OneMinusSrcAlpha)-equivalent pairs for normal translucency, which is exactly
// what POLY_ALPHA already does, so the factors themselves are intentionally
// ignored rather than rejected.
void renderBlendFunc(RenderBlendFactor source, RenderBlendFactor destination)
{
	(void)source;
	(void)destination;
}

void renderDepthMask(bool enabled)
{
	g_poly.depthMaskEnabled = enabled;
	markPolyDirty();
}

// FIXED, then found to have over-corrected into a worse real-hardware bug --
// see the second half of this comment for the actual current behaviour.
//
// This used to be an unconditional no-op on the claim that "DS depth
// comparison is fixed at less-or-equal" -- checked against libnds's own
// videoGL.h, that is wrong: POLY_DEPTH_TEST_LESS (strictly less) is bit
// value 0, the hardware DEFAULT, and POLY_DEPTH_TEST_EQUAL is a separate,
// opt-in glPolyFmt bit -- there is no combined less-or-equal mode on this
// GPU at all, only these two.
//
// The first fix treated BOTH RenderCompare::Equal and RenderCompare::LessEqual
// as "turn POLY_DEPTH_TEST_EQUAL on". That is correct for Equal -- every call
// site that passes it (RenderLiving.cpp's armor glint, RenderDragon.cpp,
// ItemRenderer.cpp's glint pass) is deliberately asking for "accept only a
// fragment at the exact same depth as what's already there" and always pairs
// it with a LessEqual call right after to switch back. It is NOT correct for
// LessEqual on its own: that value is this codebase's overwhelmingly common
// BASELINE depth mode -- Minecraft.cpp's one-time startup call
// (renderEnable(DepthTest); renderDepthFunc(RenderCompare::LessEqual);,
// mirroring vanilla's GL11.glDepthFunc(GL_LEQUAL)), GuiIngame.cpp's
// resetOverlayGLState()/finishOverlayGLState() bracketing the entire HUD
// pass, GuiContainer.cpp's 3D item-icon depth sort, and every "switch back
// to normal" call after an explicit Equal pass -- none of which mean "stay
// in same-depth-only mode". Mapping LessEqual to POLY_DEPTH_TEST_EQUAL put
// the hardware in strict-equal mode for virtually the whole game, including
// the very first polygon drawn after any depth clear (which needs its depth
// to exactly equal GL_MAX_DEPTH, the clear value, to pass at all -- normal
// geometry never does). Real-hardware symptom: the OptiCraft splash/logo
// screens still displayed (LegacyStartup::run() draws them BEFORE
// Minecraft.cpp's startup block ever calls renderDepthFunc(), so depth test
// wasn't yet in its broken state for them), then the screen went solid black
// the moment the main menu tried to draw -- the panorama and every UI
// element failed this impossible-to-satisfy equal-depth test and never
// reached the colour/blend stage, while the CPU-side game loop kept ticking
// normally (nothing crashed; every fragment was just silently discarded).
//
// Fixed again: only Equal now drives POLY_DEPTH_TEST_EQUAL. LessEqual goes
// back to the hardware default (strictly less), the same behaviour this
// function had before it did anything at all. This reintroduces the
// original, narrower "hearts/food/xp/armor overlay at identical zLevel"
// invisibility this function was first written to fix -- GuiIngame.cpp's
// status-row draws rely on the ambient LessEqual mode alone (no explicit
// Equal bracket) to accept their same-depth overlay quads, and DSi bakes
// that whole row into one static mesh/one draw call, so it cannot toggle
// depth mode mid-draw the way RenderLiving.cpp etc. do around their own
// Equal passes. That narrower, purely cosmetic regression is fixed
// separately and locally in GuiIngame.cpp's dsiRenderPlayerStatusHud()/
// dsiRenderHotbarFrame() (depth test disabled for just those two draws --
// flat same-Z 2D icon rows have no real occlusion to resolve, so correct
// compositing only ever needed submission order plus alpha blending, not
// depth testing at all) rather than reintroducing this function's
// catastrophic whole-scene failure mode to chase it.
void renderDepthFunc(RenderCompare compare)
{
	const bool wantEqual = compare == RenderCompare::Equal;
	if (wantEqual == g_poly.depthTestEqual)
		return;
	g_poly.depthTestEqual = wantEqual;
	markPolyDirty();
}

void renderAlphaFunc(RenderCompare, float reference)
{
	// glAlphaFunc() takes a single 0-31 threshold and always compares as
	// "greater than"; RenderCompare's function is ignored because Minecraft
	// only ever requests alpha-greater-than-threshold (leaf/glass cutouts).
	//
	// ALPHA_TEST_REF is a rendering-engine register re-latched at every vblank
	// (see the "GL capability toggles vs. the 3D engine's rendering registers"
	// block), so the per-call threshold is no longer written: the register
	// stays at kDsiAlphaTestRef, dsiCommitRenderEngineState(). The callers
	// asking for something else (weather's 0.01f, a fading dragon) differ from
	// it only for polygons whose own alpha is at most 3/31.
	(void)reference;
}

void renderCullFace(RenderFace face)
{
	g_poly.cullFace = face; // FrontAndBack has no DS equivalent; treated as Back.
	markPolyDirty();
}

// APPROXIMATED: DS has no per-channel colour write mask; always writes all
// four. Minecraft only ever disables all four together (never a partial
// mask), so this degrades to "do nothing" rather than "wrong".
void renderColorMask(bool, bool, bool, bool)
{
}

// Defined below, near renderTextureSubImageRgba() (the deferred-upload
// mechanism it belongs to); forward-declared here so this function can call
// it. See DsiTexture::pendingUploadFlush's comment for why this exists.
//
// NOTE: this declaration must stay at file (external-linkage) scope, same as
// the real definition below -- it was originally placed a few hundred lines
// up, inside the first anonymous namespace, which gave IT internal linkage
// while the definition below (outside any anonymous namespace) has external
// linkage; two distinct symbols with the same name, so the call below bound
// to the (never-defined) internal one and the real definition went unused --
// caught by the DsiBringup.nds link step: "undefined reference to
// `(anonymous namespace)::dsiFlushPendingUpload(...)'".
void dsiFlushPendingUpload(int name, DsiTexture& tex);

// Real cost this avoids: WorldRendererDsi.cpp rebinds /terrain.png after
// every rendered section (its own comment: "Terrain state assumes /terrain.png
// is still bound after each section") -- up to ~18 times a frame for DSi's
// whole resident world, virtually always re-binding the SAME already-bound
// texture. Every one of those was an unconditional glBindTexture() -- a real
// GX-FIFO command write -- for no state change at all. Wii's equivalent path
// already skips this (WiiNativeDraw.cpp's loadTextureIfNeeded(), a memcmp
// against the last-loaded texture object); DSi never had the analogous
// guard. renderDeleteTextures() above keeps g_boundTexture from going stale
// across a delete-then-reuse-the-same-id cycle, so this comparison alone is
// enough to know whether the hardware is already showing this exact texture.
void renderBindTexture(int texture)
{
	if (texture >= 0x10000)
		return; // a canvas-only sheet id, never a GL name
	const bool alreadyBound = texture > 0 && texture == g_boundTexture;
	g_boundTexture = texture;
	if (texture > 0 && !alreadyBound)
		glBindTexture(0, texture);

	// See DsiTexture::pendingUploadFlush's comment: a sub-image patch
	// (renderTextureSubImageRgba() above) only updates the CPU-side shadow
	// copy and marks this flag, deferring the real GPU re-upload to here --
	// the next time this exact texture is actually bound for drawing, which
	// naturally coalesces every patch a tick made into the one re-upload
	// that is ever visibly needed, and skips the re-upload entirely on a
	// tick where the patched texture (e.g. gui/items.png, only relevant
	// while an inventory-style screen is open) is never bound for drawing
	// at all.
	DsiTexture* tex = textureSlot(texture);
	if (tex && tex->pendingUploadFlush)
	{
		tex->pendingUploadFlush = false;
		dsiFlushPendingUpload(texture, *tex);
	}
}

// Writes the bound texture's real format to the hardware again. Raw TEX_FORMAT writes
// elsewhere (compiled tile records, glyph paths) leave libnds believing a texture is
// still active, so a plain bind is skipped and a button is drawn with the font's or a
// terrain tile's format (the garbled labels on menus after a world).
void renderReissueBoundTexture()
{
	if (g_boundTexture <= 0 || g_textureSuppressed)
		return;
	glBindTexture(0, 0);
	glBindTexture(0, g_boundTexture);
}

void renderSetActiveTextureUnit(int textureUnit)
{
	// DS has one texture unit; remembered only so renderSetMultiTextureCoord
	// can tell the lightmap unit apart from the block-texture unit.
	g_lightmapUnit = (textureUnit != 0x84C0) ? textureUnit : -1;
}

void renderSetClientActiveTextureUnit(int)
{
}

// See the "Lightmap-as-vertex-colour" block above.
void renderSetMultiTextureCoord(int textureUnit, float u, float v)
{
	if (textureUnit == g_lightmapUnit || g_lightmapUnit == -1)
		applyLightmapColorAt(u, v);
}

void renderSetLightmapColors(const std::uint32_t* colors, int count)
{
	++g_lightmapGeneration;
	if (!colors || count <= 0)
	{
		g_lightmapColors.clear();
		g_lightmapSide = 0;
		return;
	}
	g_lightmapColors.assign(colors, colors + count);

	// Computed once here (once per frame -- see updateLightmap()'s call site)
	// instead of once per vertex in lightmapColorAt(), which is what this
	// value exists to avoid. count is always 256 in practice (EntityRenderer.cpp's
	// updateLightmap() hardcodes a 256-entry table), so this loop runs at
	// most 16 times a frame, not 16 times per vertex.
	int side = 0;
	while ((side + 1) * (side + 1) <= count)
		++side;
	g_lightmapSide = (side * side == count) ? side : 0;
}

// The colour/normal setters run dozens of times a frame (every setupFog() --
// 7-8 a frame -- every entity part, the HUD), almost always with the same
// arguments as the previous call, and each conversion is soft-float on this
// FPU-less ARM9: glNormal3f()'s floattov10 even compares against the double
// 0.998 (float -> double, a double compare and a float multiply per axis).
// Each setter keeps its last input bits and the packed register value they
// gave; the GX write itself still happens every call, since compiled meshes
// change the current colour behind these functions' backs.
namespace
{
inline std::uint32_t dsiFloatBits(float f)
{
	std::uint32_t bits;
	std::memcpy(&bits, &f, sizeof(bits));
	return bits;
}

struct DsiPackedColor
{
	std::uint32_t r = 0xffffffffu, g = 0xffffffffu, b = 0xffffffffu; // a NaN pattern no caller passes
	std::uint32_t packed = 0;

	std::uint32_t get(float red, float green, float blue)
	{
		const std::uint32_t br = dsiFloatBits(red), bg = dsiFloatBits(green), bb = dsiFloatBits(blue);
		if (br != r || bg != g || bb != b)
		{
			r = br;
			g = bg;
			b = bb;
			// Exactly glColor3f(): glColor3b((uint8_t)(c * 255), ...).
			packed = (u32)RGB15(((uint8_t)(red * 255)) >> 3, ((uint8_t)(green * 255)) >> 3,
				((uint8_t)(blue * 255)) >> 3);
		}
		return packed;
	}
};
DsiPackedColor g_dsiColorMemo;
}

void renderColor4f(float r, float g, float b, float a)
{
	static std::uint32_t s_alphaBits = 0xffffffffu;
	static std::uint8_t s_alpha31 = 31;
	const std::uint32_t ba = dsiFloatBits(a);
	if (ba != s_alphaBits)
	{
		s_alphaBits = ba;
		s_alpha31 = static_cast<std::uint8_t>(a * 31.0f + 0.5f);
	}
	g_poly.alpha31 = s_alpha31;
	markPolyDirty();
	GFX_COLOR = g_dsiColorMemo.get(r, g, b);
}

void renderColor3f(float r, float g, float b)
{
	GFX_COLOR = g_dsiColorMemo.get(r, g, b);
}

void renderNormal3f(float x, float y, float z)
{
	static std::uint32_t s_x = 0xffffffffu, s_y = 0xffffffffu, s_z = 0xffffffffu;
	static u32 s_packed = 0;
	const std::uint32_t bx = dsiFloatBits(x), by = dsiFloatBits(y), bz = dsiFloatBits(z);
	if (bx != s_x || by != s_y || bz != s_z)
	{
		s_x = bx;
		s_y = by;
		s_z = bz;
		s_packed = NORMAL_PACK(floattov10(x), floattov10(y), floattov10(z)); // exactly glNormal3f()
	}
	GFX_NORMAL = s_packed;
}

void renderGenerateTextures(int count, int* textures)
{
	glGenTextures(count, textures);
	for (int i = 0; i < count; ++i)
		if (DsiTexture* tex = textureSlot(textures[i]))
			*tex = DsiTexture{};
}

void renderDeleteTextures(int count, const int* textures)
{
	std::vector<int> mutableCopy(textures, textures + count);
	glDeleteTextures(count, mutableCopy.data());
	for (int i = 0; i < count; ++i)
	{
		if (textures[i] > 0 && static_cast<std::size_t>(textures[i]) < g_textures.size())
			g_textures[textures[i]] = DsiTexture{};
		// A deleted name can be handed back out by a later glGenTextures()
		// (mob-skin eviction -- releaseTexturesWithPrefix() -- does exactly
		// this: delete now, lazily re-upload a DIFFERENT image under the
		// same reused id later). renderBindTexture()'s own dedup guard below
		// compares against this value; leaving it pointing at a deleted id
		// would make that guard wrongly skip the real glBindTexture() call
		// the first time that reused id is bound again, rendering with
		// whatever texture the hardware still happened to have loaded.
		if (textures[i] > 0 && textures[i] == g_boundTexture)
			g_boundTexture = 0;
		// Tile textures were cut from this atlas; whatever is uploaded under
		// a reused name later is not what they show.
		if (textures[i] > 0 && textures[i] == g_tileCache.atlasName)
			dsiResetTileCache(true);
	}
}

// The actual GPU re-upload half of a sub-image patch -- see DsiTexture::
// pendingUploadFlush's own comment for why this is now separated from the
// cheap CPU-side patch below and deferred to the texture's next real bind
// instead of running once per renderTextureSubImageRgba() call.
void dsiFlushPendingUpload(int name, DsiTexture& tex)
{
	// Real-hardware evidence (the vram= diagnostic added alongside this):
	// once VRAM pressure first forces a forceHighPrecision texture
	// (terrain.png) onto the paletted fallback, it never gets room back --
	// "high-precision upload failed for 256x256... vram=484/512KB" fired on
	// every single tick's water/lava/fire animation patch for the rest of a
	// whole session, hundreds of times in a row, the number never moving.
	// uploadTexture() tries the RGBA path first unconditionally for a
	// forceHighPrecision texture on every call regardless of whether the
	// exact same attempt failed a tick ago -- a wasted, doomed
	// glTexImage2D() call every tick with zero chance of succeeding while
	// nothing frees VRAM in between, before falling through to the exact
	// same tryUploadPaletted() call this reaches directly below anyway.
	// Skip straight to it once a texture is already resident as paletted: a
	// full reload (renderTextureImageRgba() -- a texture pack switch, the
	// resource's first load) still gets a fresh RGBA attempt from scratch,
	// this only stops a patch from re-litigating a fit that just failed a
	// moment ago for no reason it would not fail again this moment too.
	if (tex.paletted)
	{
		int param = 0;
		if (!tex.clamp)
			param |= GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;
		// forceRebuild=false: reuses tex's already-established stable
		// palette (tryUploadWithStablePalette()) instead of re-deriving it
		// from this patch alone -- same reasoning uploadTexture()'s own
		// call below already documented, just reached without the doomed
		// RGBA attempt in front of it.
		tex.allocated = tryUploadPaletted(name, tex, param, false);
		return;
	}

	// Same dimensions as the already-successful initial upload, so this can't
	// newly fail the power-of-two check -- but propagate honestly anyway
	// rather than assume, in case VRAM pressure is what fails it this time.
	// forceRebuildPalette=false: reuse tex's already-established stable
	// palette instead of re-deriving it from this patch alone -- see
	// tryUploadWithStablePalette()'s comment for why.
	tex.allocated = uploadTexture(name, tex, false);
}

// A patched texel of a quantized median-cut copy: its palette index, as the
// dirty-rect re-map in tryUploadMedianCut() would give it.
static std::uint8_t dsiQuantizedIndex(DsiTexture& tex, std::uint16_t c)
{
	if (!(c & 0x8000u))
		return 0;
	return medianCutResolve(tex, static_cast<std::uint16_t>(c & 0x7fffu), true);
}

#if !defined(DSI_NTR_BUILD)
// DSi: an animation patch (water, lava, fire, portal, compass, clock) of a
// median-cut atlas whose palette did not change is written straight into its
// index image in texture VRAM, right after the next vblank (as the plain DS
// does, and as EaglercraftDS animates its cells). The old way re-uploaded the
// whole 256x256 atlas and re-allocated its palette on every animation tick:
// 64 KB a tick, and the texture and palette VRAM reshuffled under every other
// texture all session long.
namespace
{
struct DsiVramPatch
{
	int name;
	std::int16_t x, y, w, h;
};
std::vector<DsiVramPatch> g_vramPatches;
}

void dsiFlushVramPatches()
{
	if (g_vramPatches.empty())
		return;
	std::vector<std::uint8_t> rect;
	for (const DsiVramPatch &p : g_vramPatches)
	{
		DsiTexture* tex = textureSlot(p.name);
		if (tex == nullptr || !tex->allocated || !tex->quantizedCopy || tex->pendingUploadFlush ||
			tex->rgba.index.size() != static_cast<std::size_t>(tex->width) * tex->height)
			continue;
		rect.resize(static_cast<std::size_t>(p.w) * p.h);
		for (int row = 0; row < p.h; ++row)
			std::memcpy(&rect[static_cast<std::size_t>(row) * p.w],
				&tex->rgba.index[static_cast<std::size_t>(p.y + row) * tex->width + p.x], p.w);
		if (!dsiVramWriteIndexRect(p.name, tex->width, p.x, p.y, p.w, p.h, rect.data()))
			tex->pendingUploadFlush = true; // no pointer: the old full re-upload
	}
	g_vramPatches.clear();
}
#endif

void renderTextureSubImageRgba(int level, int x, int y, int width, int height, const void* pixels)
{
	// Mip levels other than 0 are not tracked in the CPU-side shadow copy yet
	// (see the struct comment); only the base level can be patched correctly.
	if (level != 0)
		return;

	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex || !tex->allocated || !dsiHasPixelCopy(*tex))
		return;

#if defined(DSI_NTR_BUILD)
	if (tex->vramName != 0 && !tex->medianCutPalette) // (no longer happens: see dsiMoveIndexImageToVram())
	{
		// A plain 8-bit texture moved to VRAM (dsiMoveIndexImageToVram()) that
		// gets patched after all: its indices come back from VRAM and the
		// patch takes the ordinary path below.
		const std::size_t pixels = static_cast<std::size_t>(tex->width) * tex->height;
		std::vector<std::uint8_t> back(pixels);
		if (!dsiVramIndexRect(tex->vramName, tex->width, 0, 0, tex->width, tex->height, back.data()))
			return;
		tex->rgba.index.swap(back);
		tex->vramName = 0;
		++g_vramIndexEpoch;
	}
	if (tex->vramName != 0)
	{
		// The index image is only in VRAM: map the patch to palette indices
		// and write just its rectangle there (no 64 KB re-upload either).
		if (x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > tex->width || y + height > tex->height)
			return;
		const std::size_t paletteBefore = tex->stablePalette.size();
		std::vector<std::uint8_t> idx(static_cast<std::size_t>(width) * height);
		for (int row = 0; row < height; ++row)
		{
			const std::uint8_t* srcRow = static_cast<const std::uint8_t*>(pixels) + (std::size_t)row * width * 4;
			std::uint16_t converted[256];
			for (int done = 0; done < width; done += 256)
			{
				const int n = width - done < 256 ? width - done : 256;
				convertRgba8ToDs(srcRow + (std::size_t)done * 4, converted, n);
				for (int k = 0; k < n; ++k)
					idx[(std::size_t)row * width + done + k] = dsiQuantizedIndex(*tex, converted[k]);
			}
		}
		dsiVramWriteIndexRect(tex->vramName, tex->width, x, y, width, height, idx.data());
		if (tex->stablePalette.size() != paletteBefore)
		{
			// A colour took a free palette slot: the table in palette VRAM gains it.
			glBindTexture(0, g_boundTexture);
			glColorTableNtr(tex->stablePalette.size(), tex->stablePalette.data());
		}
		return;
	}
#endif

#if !defined(DSI_NTR_BUILD)
	const std::size_t dsiPaletteBefore = tex->stablePalette.size();
#endif
	for (int row = 0; row < height; ++row)
	{
		const std::uint8_t* srcRow = static_cast<const std::uint8_t*>(pixels) + (std::size_t)row * width * 4;
		std::uint16_t converted[256];
		for (int done = 0; done < width; done += 256)
		{
			const int n = width - done < 256 ? width - done : 256;
			convertRgba8ToDs(srcRow + (std::size_t)done * 4, converted, n);
			const std::size_t base = (std::size_t)(y + row) * tex->width + x + done;
			if (tex->quantizedCopy)
			{
				for (int k = 0; k < n; ++k)
					tex->rgba.index[base + k] = dsiQuantizedIndex(*tex, converted[k]);
				continue;
			}
			for (int k = 0; k < n; ++k)
				tex->rgba.set(base + k, converted[k]);
		}
	}

#if !defined(DSI_NTR_BUILD)
	if (tex->medianCutPalette && tex->quantizedCopy && !tex->pendingUploadFlush &&
		tex->stablePalette.size() == dsiPaletteBefore && x >= 0 && y >= 0 &&
		x + width <= tex->width && y + height <= tex->height && glGetTexturePointer(g_boundTexture) != nullptr)
	{
		g_vramPatches.push_back({g_boundTexture, static_cast<std::int16_t>(x), static_cast<std::int16_t>(y),
			static_cast<std::int16_t>(width), static_cast<std::int16_t>(height)});
		return;
	}
#endif
	if (tex->medianCutPalette)
	{
		// Only this rectangle needs re-mapping to palette indices.
		if (tex->dirtyX0 > tex->dirtyX1)
		{
			tex->dirtyX0 = x; tex->dirtyY0 = y; tex->dirtyX1 = x + width - 1; tex->dirtyY1 = y + height - 1;
		}
		else
		{
			if (x < tex->dirtyX0) tex->dirtyX0 = x;
			if (y < tex->dirtyY0) tex->dirtyY0 = y;
			if (x + width - 1 > tex->dirtyX1) tex->dirtyX1 = x + width - 1;
			if (y + height - 1 > tex->dirtyY1) tex->dirtyY1 = y + height - 1;
		}
	}

	// Defer the expensive GPU re-upload to this texture's next real bind
	// (renderBindTexture() below) instead of doing it here -- see
	// DsiTexture::pendingUploadFlush's comment for the real-hardware cost
	// this batches away when several TextureFX patch the same texture
	// (typically terrain.png) within one updateDynamicTextures() tick.
	tex->pendingUploadFlush = true;
}

// The part of a full (re)load after the pixels are in tex->rgba.argb: upload,
// compact the CPU copy, keep the tile cache valid.
static void renderTextureFinishFullLoad(DsiTexture* tex, int width, int height)
{
	// A genuine full reload always uploads immediately below, so any pending
	// deferred patch upload (DsiTexture::pendingUploadFlush) this content
	// replaces is moot -- clear it rather than leave a stale flag that would
	// otherwise cost one redundant (harmless, but wasted) re-upload at this
	// texture's next bind.
	tex->pendingUploadFlush = false;
	// See uploadTexture()'s own comment: a real hardware upload can fail
	// (most likely a non-power-of-two source image) where the old code here
	// always reported success. renderTextureIsValid() reads this flag, and
	// RenderEngine.cpp's caller treats "invalid" the same as "failed to
	// decode" -- binding the checkerboard placeholder instead of leaving a
	// textureless polygon at its flat vertex colour.
	// forceRebuildPalette=true: this is a genuine full-image (re)load, so the
	// old stable palette (if any -- e.g. a texture pack switch reusing this
	// same GL texture name) may not apply to this content at all.
	tex->allocated = uploadTexture(g_boundTexture, *tex, true);
	// The CPU copy as indices + palette when that is lossless (255 colours or
	// fewer): half of ARGB1555. Big atlases are logged with the outcome.
	{
		const bool compact = tex->rgba.compact();
		if (width * height >= 128 * 128)
			MC_LOG_DEBUG("dsi", "texture %d %dx%d CPU copy: %s, %u KB\n", g_boundTexture, width, height,
				compact ? "8-bit + palette" : "ARGB1555 (>255 colours)",
				(unsigned)((compact ? (std::size_t)width * height + tex->rgba.palette.size() * 2
				                    : (std::size_t)width * height * 2) / 1024));
	}
	if (g_boundTexture == g_tileCache.atlasName)
		dsiRevalidateTileCache(*tex);
#if defined(DSI_NTR_BUILD) && !defined(DSI_EMU_NOVRAM)
	dsiMoveIndexImageToVram(g_boundTexture, *tex);
#endif
}

void renderTextureImageRgba(int level, int width, int height, const void* pixels)
{
	if (level != 0)
		return; // See the mip-level note above.

	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex)
		return;

	tex->width = width;
	tex->height = height;
	tex->rgba.clear();
	tex->quantizedCopy = false;
	tex->vramName = 0;
	tex->rgba.argb.resize((std::size_t)width * height);
	convertRgba8ToDs(static_cast<const std::uint8_t*>(pixels), tex->rgba.argb.data(), width * height);
	renderTextureFinishFullLoad(tex, width, height);
}

// The level-0 image converted in the caller's own RGBA buffer, which is lent to
// the 16-bit copy for the length of the load (see DsiLendAllocator): no second
// block of width*height*2 bytes. The buffer's contents are the 16-bit image
// afterwards; the caller must be done with it (RenderEngine::setupTexture()
// only does this for a freshly decoded image with no mipmaps). A copy that is
// still the lent buffer when the load is over (a texture kept as ARGB1555) is
// moved to its own block, or dropped if there is none: VRAM has the texture.
void renderTextureImageRgbaInPlace(int width, int height, void* pixels)
{
	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex)
		return;
	tex->width = width;
	tex->height = height;
	tex->rgba.clear();
	tex->quantizedCopy = false;
	tex->vramName = 0;
	const std::size_t count = (std::size_t)width * height;
	g_argbLend = pixels;
	g_argbLendBytes = count * 4u;
	tex->rgba.argb.resize(count);
	g_argbLend = nullptr;
	g_argbLendBytes = 0;
	// dst[i] (2 bytes at 2i) never overtakes src (4 bytes at 4i): in place is safe.
	convertRgba8ToDs(static_cast<const std::uint8_t*>(pixels), tex->rgba.argb.data(), (int)count);
	renderTextureFinishFullLoad(tex, width, height);
	if (g_argbLent != nullptr && static_cast<void*>(tex->rgba.argb.data()) == g_argbLent)
	{
		try
		{
			DsiArgbVector own(tex->rgba.argb.begin(), tex->rgba.argb.end());
			tex->rgba.argb.swap(own);
		}
		catch (...)
		{
			MC_LOG_WARN("dsi", "texture %d %dx%d: no block for its 16-bit CPU copy, kept in VRAM only\n",
				g_boundTexture, width, height);
			DsiArgbVector().swap(tex->rgba.argb);
		}
	}
	g_argbLent = nullptr;
}

#if defined(DSI_NTR_BUILD)
static std::array<std::uint8_t, 512> g_rowsPalMap;
#endif

// Streaming load of a texture whose RGBA image is never held: the caller feeds
// scanlines and they are converted straight into the 16-bit CPU copy (128 KB for
// a 256x256 sheet, against 256 KB for the image and then another 128 KB).
void renderTextureImageBeginRows(int width, int height)
{
	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex)
		return;
	tex->width = width;
	tex->height = height;
	tex->rgba.clear();
	tex->quantizedCopy = false;
	tex->vramName = 0;
#if defined(DSI_NTR_BUILD)
	// Plain DS: the rows go straight into the 8-bit copy (64 KB for a 256x256
	// sheet) while they have at most 255 colours -- what compact() makes of the
	// 16-bit one afterwards, same indices in the same order -- and the 16-bit
	// copy (128 KB in one block) is only built if a 256th colour turns up. After
	// a server session the heap had 779 KB free but no 128 KB block, and the
	// HUD sheet's reload on the way back to the menu ended the game
	// (log 84980a34: new(131072) in this function).
	g_rowsPalMap.fill(0);
	try
	{
		tex->rgba.index.resize((std::size_t)width * height);
		tex->rgba.palette.assign(1, 0);
		tex->rgba.palette.reserve(256);
		return;
	}
	catch (const std::bad_alloc &)
	{
		tex->rgba.clear();
	}
#endif
	tex->rgba.argb.resize((std::size_t)width * height);
}

void renderTextureImageRow(int y, const void* rgbaRow, int width)
{
	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex || y < 0 || y >= tex->height || width != tex->width)
		return;
#if defined(DSI_NTR_BUILD)
	if (tex->rgba.isCompact())
	{
		std::uint16_t row[256];
		if (width > 256)
			return;
		convertRgba8ToDs(static_cast<const std::uint8_t*>(rgbaRow), row, width);
		std::uint8_t* out = tex->rgba.index.data() + (std::size_t)y * width;
		std::vector<std::uint16_t>& pal = tex->rgba.palette;
		for (int x = 0; x < width; ++x)
		{
			const std::uint16_t c = row[x];
			if (!(c & 0x8000u))
			{
				out[x] = 0;
				continue;
			}
			// Open-addressed colour -> index table (512 slots for <= 255 colours).
			unsigned h = ((c & 0x7fffu) * 40503u >> 7) & 511u;
			for (;;)
			{
				const std::uint8_t e = g_rowsPalMap[h];
				if (e == 0)
				{
					if (pal.size() == 256)
					{
						// A 256th colour: back to ARGB1555, as compact() would leave it.
						tex->rgba.expand();
						convertRgba8ToDs(static_cast<const std::uint8_t*>(rgbaRow),
							tex->rgba.argb.data() + (std::size_t)y * width, width);
						return;
					}
					g_rowsPalMap[h] = static_cast<std::uint8_t>(pal.size());
					out[x] = static_cast<std::uint8_t>(pal.size());
					pal.push_back(c);
					break;
				}
				if (pal[e] == c)
				{
					out[x] = e;
					break;
				}
				h = (h + 1) & 511u;
			}
		}
		return;
	}
#endif
	convertRgba8ToDs(static_cast<const std::uint8_t*>(rgbaRow), tex->rgba.argb.data() + (std::size_t)y * width, width);
}

void renderTextureImageEndRows(int width, int height)
{
	DsiTexture* tex = textureSlot(g_boundTexture);
	if (!tex)
		return;
	renderTextureFinishFullLoad(tex, width, height);
}

// Real-hardware symptom this fixes: once the panorama texture upload above
// started actually succeeding, the main menu collapsed to roughly one
// redraw every few seconds, with a white line visibly "climbing" the
// screen as each one happened. legacyDrawPanorama() calls this every
// single frame with the same fixed arguments (true, false, true) purely to
// (re-)apply wrap/clamp -- but this used to call the full uploadTexture()
// (CPU RGBA->DS pixel-format conversion over every pixel, then a real
// glTexImage2D VRAM DMA of the whole texture) on every one of those calls.
// While the panorama upload was still silently failing (before the fix
// above), that cost nothing: glTexImageNtr2D() rejects a non-power-of-two
// size in its first few instructions, before touching VRAM. Once it
// started succeeding, "every frame" became "one full texture reupload to
// VRAM every frame" -- for a background image, not a 2-frame animated
// tile -- which is exactly the kind of sustained VRAM bus traffic that
// would visibly race the display controller's own scanout of that same
// VRAM bank, matching the reported "line climbing the screen" artifact.
//
// Wrap mode is a texture FORMAT FLAG (GL_TEXTURE_WRAP_S/T, set via
// glTexParameter() below), not pixel data -- libnds's glTexParameter()
// (nds/arm9/video/videoGL.c) just ORs a few bits into the active texture's
// already-uploaded format register, no VRAM write at all. So re-applying
// wrap mode every frame never needed a reupload in the first place; it
// only reupload-ed because uploadTexture() bundled both operations
// together. "blur" is tracked in DsiTexture but never turned into a GPU
// parameter bit anywhere in this file (bilinear filtering isn't wired up
// on this backend yet), so there is nothing to reapply for it here either.
void renderTextureParameters(bool blur, bool, bool clamp)
{
	if (DsiTexture* tex = textureSlot(g_boundTexture))
	{
		tex->blur = blur;
		tex->clamp = clamp;
		if (tex->allocated)
		{
			int param = 0;
			if (!tex->clamp)
				param |= GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;
			glBindTexture(0, g_boundTexture);
			// A paletted texture keeps its index-0 transparency (see uploadTexture()).
			glTexParameter(0, tex->paletted ? (param | GL_TEXTURE_COLOR0_TRANSPARENT) : param);
		}
	}
}

int renderGetMaxAnisotropy() { return 1; } // No anisotropic filtering on this hardware.
int renderGetMaxSamples() { return 1; }    // No MSAA on this hardware.

bool renderTextureBeginUpload(int texture, int width, int height, int, bool blur, bool clamp, bool, bool highPrecision)
{
	renderBindTexture(texture);
	DsiTexture* tex = textureSlot(texture);
	if (!tex)
		return false;
	tex->width = width;
	tex->height = height;
	tex->blur = blur;
	tex->clamp = clamp;
	tex->forceHighPrecision = highPrecision;
	tex->medianCutPalette = g_dsiNextUploadMedianCut;
	g_dsiNextUploadMedianCut = false;
	tex->indexCache.clear();
	tex->nearestLut.clear();
	tex->nearestMemo.clear();
	tex->stablePalette.clear();
	tex->stableQuantShift = -1;
	tex->quantizedCopy = false;
	return true;
}

// See dsi/DsiEarlyInit.h.
void dsiRequestMedianCutPaletteForNextUpload()
{
	g_dsiNextUploadMedianCut = true;
}

bool renderTextureIsValid(int texture)
{
	DsiTexture* tex = textureSlot(texture);
	return tex && tex->allocated;
}

void renderResetResources()
{
	glResetTextures();
	dsiResetTileCache(false); // glResetTextures() already freed them
	g_textures.clear();
	g_boundTexture = 0;
	g_textureSuppressed = false;
	// glResetTextures() also zeroes DISP3DCNT (libnds videoGL.c: "reset the
	// control bits"), texture mapping included; put the fixed state back now
	// rather than leave it off until the next swap.
	dsiCommitRenderEngineState();
}

// See dsi/DsiEarlyInit.h, and the "GL capability toggles vs. the 3D engine's
// rendering registers" block for why these are fixed instead of following
// renderEnable()/renderDisable()/renderAlphaFunc(). Only the four enable bits
// this backend owns are touched: DISP3DCNT's fog shift (bits 8-11, written by
// dsiApplyFogTableIfDirty() through glFogShift()) and everything else are left
// as they are. Writing the same value every swap is harmless; it only makes
// any other writer (glInit(), glResetTextures()) self-correcting.
// Anti-aliasing as a seam filler ("Fill Seams" in the debug options, off by
// default). With it on the rasteriser draws every polygon edge instead of
// leaving the right/bottom ones to the neighbour, which is what leaves one-
// pixel gaps where a merged face meets smaller ones (their shared edge is
// cut at different pixels). No CPU cost: one bit of DISP3DCNT.
static bool g_dsiEdgeFill = true; // on by default (user request, log 2d4032ef)
bool dsiGetEdgeFill() { return g_dsiEdgeFill; }
void dsiSetEdgeFill(bool enabled) { g_dsiEdgeFill = enabled; }

void dsiCommitRenderEngineState()
{
	GFX_CONTROL |= GL_TEXTURE_2D | GL_ALPHA_TEST | GL_BLEND | GL_FOG;
	if (g_dsiEdgeFill)
		GFX_CONTROL |= GL_ANTIALIAS;
	else
		GFX_CONTROL &= ~GL_ANTIALIAS;
	GFX_ALPHA_TEST = kDsiAlphaTestRef;
}

// See the fog comment block above: Start/End drive the real hardware table;
// Density is recorded but only used by the Exp/Exp2 callers' colour (the
// table itself isn't rebuilt from it -- see that comment for why).
void renderFogf(RenderFogParameter parameter, float value)
{
	switch (parameter)
	{
		case RenderFogParameter::Density:
			g_fogDensity = value;
			break;
		case RenderFogParameter::Start:
			if (g_fogStart != value)
			{
				g_fogStart = value;
				g_fogTableDirty = true;
			}
			break;
		case RenderFogParameter::End:
			if (g_fogEnd != value)
			{
				g_fogEnd = value;
				g_fogTableDirty = true;
			}
			break;
		default: break;
	}
	dsiApplyFogTableIfDirty();
}

void renderFogi(RenderFogParameter, RenderFogMode)
{
	// DS fog has no exp/exp2/linear mode switch -- it is whatever shape the
	// density table encodes. See the fog comment block above.
}

void renderFogColor(const float* values)
{
	// Same memo as renderColor4f() (see there): setupFog() passes the same fog
	// colour 7-8 times a frame.
	static std::uint32_t s_bits[3] = {0xffffffffu, 0xffffffffu, 0xffffffffu};
	static std::uint8_t s_channels[3] = {0, 0, 0};
	for (int i = 0; i < 3; ++i)
	{
		const std::uint32_t bits = dsiFloatBits(values[i]);
		if (bits != s_bits[i])
		{
			s_bits[i] = bits;
			float v = values[i];
			if (v < 0.0f) v = 0.0f;
			if (v > 1.0f) v = 1.0f;
			s_channels[i] = static_cast<std::uint8_t>(v * 31.0f + 0.5f);
		}
	}
	glFogColor(s_channels[0], s_channels[1], s_channels[2], 31);
}

// APPROXIMATED: DS lighting is direction-only (no positional/attenuated
// lights) and takes one packed colour per light, not separate ambient/
// diffuse/specular terms -- see the glLight() doc in videoGL.h. Diffuse is
// forwarded as that colour since it is the dominant visual term for the flat-
// shaded blocky lighting Minecraft's console ports already use elsewhere;
// ambient/specular/position are accepted but not separately representable.
void renderLightfv(int lightIndex, RenderLightParameter parameter, const float* values)
{
	if (lightIndex != 0 && lightIndex != 1)
		return;

	if (parameter == RenderLightParameter::Diffuse)
	{
		const rgb color = RGB15(
			static_cast<int>(values[0] * 31.0f),
			static_cast<int>(values[1] * 31.0f),
			static_cast<int>(values[2] * 31.0f));
		// Same dedup shape as renderColorMaterial()'s own glMaterialf guard
		// just above: this function's only caller, RenderHelper::
		// enableStandardItemLighting(), passes the same cached, lazily-
		// computed light0Diffuse/light1Diffuse every single time it runs
		// (at least once a frame for as long as anything lit is on screen),
		// and nothing else anywhere in this codebase ever calls this with a
		// different colour for either light index. A real glLight() past
		// the first call per index is pure repetition.
		static rgb s_dsiLastLightColor[2] = {0xFFFFu, 0xFFFFu}; // sentinel: no valid RGB15 is all-1s
		if (s_dsiLastLightColor[lightIndex] == color)
			return;
		s_dsiLastLightColor[lightIndex] = color;
		// Direction defaults to "straight down" until a Position update
		// supplies a real one; good enough for a first pass on top-down
		// block lighting.
		glLight(lightIndex, color, 0, floattov10(-1.0f), 0);
	}
}

void renderLightModelAmbient(const float*)
{
	// No global ambient term on this hardware's fixed lighting model.
}

void renderColorMaterial(RenderFace, RenderColorMaterialMode mode)
{
	// DS materials are set with glMaterialf() per material type, not toggled
	// on/off per face the way desktop GL_COLOR_MATERIAL is, so this was left
	// a no-op rather than a guess -- but that no-op had a real consequence
	// this round's real-hardware report traced down: glMaterialf() is never
	// called ANYWHERE else in this codebase either, and libnds's own
	// glMaterialf() (videoGL.c) only ever writes GFX_DIFFUSE_AMBIENT /
	// GFX_SPECULAR_EMISSION when called -- its static diffuse_ambient/
	// specular_emission locals both start at 0, and the hardware register is
	// left untouched (at the GPU's own true zero) otherwise. RenderHelper.cpp's
	// enableStandardItemLighting() -- shared by every entity (RenderLiving),
	// the held item (ItemRenderer), and every GUI item/block icon
	// (GuiContainer/GuiInventory/GuiEnchantment/...) -- turns Light0/Light1 on
	// and calls exactly this function expecting it to establish SOME usable
	// material, the role glColorMaterial(..., GL_AMBIENT_AND_DIFFUSE) plays on
	// desktop. Left a pure no-op, material diffuse AND ambient stayed at zero
	// for the whole session: Emission (also never set) + Ambient_light*0 +
	// Diffuse_light*0*max(N.L,0) = 0,0,0 regardless of the light colours
	// RenderHelper.cpp computes or the vertex/texture colour underneath --
	// every lit draw this mechanism touches came out solid black. Matches
	// exactly: mobs in-world, the held item, and GUI item/block icons all
	// share this one lighting path, and nothing else that draws (terrain,
	// particles, text) ever enables Light0/Light1 at all.
	//
	// Fix: set the material to white on the one mode this engine actually
	// uses this way (AmbientAndDiffuse). White makes the material a no-op
	// multiplier -- the closest this hardware has to "let the light colour
	// and vertex/texture colour through unscaled", not pixel-identical to
	// desktop's per-vertex-colour-tracking GL_COLOR_MATERIAL, but turns
	// "always black" into actually shaded and visible, which is what every
	// caller here needs. RenderColorMaterialMode::Ambient (EntityRenderer.cpp's
	// fogMode==999 lava/suffocation overlay) does not enable Light0/Light1 at
	// all, so it is left alone rather than guessed at.
	//
	// Same dedup shape as g_boundTexture/g_texture2DEnabled/g_blendEnabled
	// above: RenderHelper::enableStandardItemLighting() -- the only caller
	// that ever reaches this with AmbientAndDiffuse -- runs at least once a
	// frame for as long as anything lit is on screen (world entities, the
	// held item, an open inventory/container/enchanting/stats/achievements
	// screen), every single one issuing this exact same white value with no
	// other call anywhere in this codebase ever writing a different one. A
	// real glMaterialf() past the first call is pure repetition.
	static bool s_dsiMaterialIsWhite = false;
	if (mode == RenderColorMaterialMode::AmbientAndDiffuse && !s_dsiMaterialIsWhite)
	{
		glMaterialf(GL_AMBIENT_AND_DIFFUSE, RGB15(31, 31, 31));
		s_dsiMaterialIsWhite = true;
	}
}

void renderShadeModel(RenderShadeModel model)
{
	g_poly.shade = model;
	markPolyDirty();
}

void renderClear(unsigned int mask)
{
	// libnds clears both colour and depth every frame as part of the render
	// pipeline itself (there is no separate "clear now" call); RenderClearMask
	// bits are accepted for API parity but the actual clearing happens via
	// renderClearColor()/renderClearDepth() below, applied at the next
	// glFlush(). Reject nothing: a caller clearing only Depth or only Color on
	// this hardware still gets both, which is a behavior difference worth
	// knowing about once something visible needs just one of them cleared.
	//
	// CONFIRMED real-hardware consequence (traced this round): EntityRenderer.cpp
	// calls renderClear(Depth) between drawing the world/HUD and drawing the
	// current GuiScreen, on every other backend genuinely resetting the depth
	// buffer there so the screen is never occluded by that same frame's 3D
	// geometry. On this backend that call does nothing -- the whole frame's
	// world+HUD+screen geometry shares ONE depth buffer pass, cleared only
	// once, at the next glFlush(). There is no cheap mid-frame "clear now" on
	// this GPU (the rear-plane/clear values apply once, at frame start) -- a
	// real fix would need a manual full-viewport depth-only quad draw here
	// (write depth, disable colour write) instead of trusting this no-op.
	//
	// GuiIngame.cpp's hotbar item icons staying visible over the pause menu/
	// creative inventory drawn afterward was SUSPECTED to be exactly this
	// (icons write depth with the test on, never cleared, screen's own redraw
	// fails against it) -- but bracketing the icon loop with renderEnable/
	// renderDisable(DepthTest) the way GuiContainer.cpp does for the same
	// class of draw was confirmed by the user to change nothing, and tracing
	// why found renderEnable/renderDisable(DepthTest) and renderDepthFunc()
	// are BOTH unconditional no-ops on this backend (opaque polygons always
	// depth-test at a fixed less-or-equal comparison; see those functions'
	// own comments) -- so DepthTest was never actually toggled by that fix in
	// the first place, on or off. This no-op clear is still real and still
	// worth knowing about for whatever the actual mechanism turns out to be,
	// but is NOT confirmed to be that mechanism for the hotbar case
	// specifically; see GuiIngame.cpp's own comment for the current best lead
	// (a Z-value mismatch between the icon's 3D geometry and the screen's
	// flat 2D overlay, not a depth-STATE leak).
	(void)mask;
}

void renderFinishGpu()
{
	// glFlush() below is already the synchronization point (it waits for
	// vblank); nothing extra to force here.
}

// Per-frame hook for DsiFramePhases.cpp (renderSubmitFrame() is not called on
// this platform's frame path).
void dsiGxDmaReportFrame()
{
	dsiReportDmaWaitIfDue();
}

void renderSubmitFrame()
{
	// See RenderAPI.h's own doc comment on this function: DS has no
	// asynchronous present to kick off early, so this is a no-op and the
	// caller's own swap (glFlush()) remains the real synchronization point.
	// Called exactly once per frame, which is why the DMA-wait diagnostic's
	// own 20-frame-averaged report (see this file's top-of-file comment on
	// g_dsiDmaWaitSumUs) is flushed from here.
	dsiReportDmaWaitIfDue();
	dsiReportCapturedMeshReplayIfDue();
	g_tileCache.createdThisFrame = 0;
	g_dsiRelightWordsWindow += g_dsiRelightWordsThisFrame;
	if (g_dsiRelightWordsThisFrame >= kDsiRelightWordsPerFrame)
		++g_dsiRelightCappedFrames;
	g_dsiRelightWordsThisFrame = 0;
}

// ASSUMED (real-hardware report: in-world sky renders solid black instead of
// the expected day-sky blue; needs confirmation like everything else tagged
// ASSUMED in this file). Root cause traced by reading, not by a hardware
// probe -- not yet independently confirmed by a real-hardware A/B test.
//
// This backend's caller (EntityRenderer.cpp's updateFogColor(), shared,
// vanilla, cross-platform code -- not DSi-specific) calls this every frame
// as `renderClearColor(fogColorRed, fogColorGreen, fogColorBlue, 0.0f)`:
// alpha is ALWAYS 0. On every other backend that is harmless -- clear-colour
// alpha is not part of what ends up on screen, since each of those is
// either a single-layer framebuffer or otherwise ignores it. It is NOT
// harmless here: glClearColor()'s alpha sets the DS 3D engine's REAR-PLANE
// alpha (GFX_CLEAR_COLOR, nds/arm9/video.h), and the rear plane is what the
// hardware shows wherever no polygon was actually drawn -- exactly the open
// sky above the world once render distance is >=2 and RenderGlobal::
// renderSky()'s dome mesh is skipped (see that function's own
// `renderDistance < 2` gate; DSi inherits PS2's PLATFORM_DEFAULT_RENDER_
// DISTANCE=3, so that dome is never drawn on this platform -- the "sky" the
// player sees the rest of the time really is just this rear plane). Engine
// A composites that alpha against whatever 2D background layer sits behind
// the 3D layer, and dsiEnsureEarlyVideo() (DsiEarlyVideo.cpp) never sets one
// up for the top/main screen (MODE_0_3D, no bgInit() call) -- the exact same
// "nothing to composite against" gap that same file's own comment already
// documents for why the BOTTOM screen reads flat black. An alpha-0 rear
// plane compositing against nothing very plausibly falls through to that
// same hardware black, regardless of what colour was requested -- matching
// the report exactly (grass/trees/water still show correctly, since those
// are real opaque polygons with their own alpha, untouched by this).
//
// dsiEnsureEarlyVideo()'s own one-time startup clear
// (`glClearColor(0, 0, 0, 31)`) already uses a real alpha (31, opaque) for
// exactly this reason, which is what this fix makes every frame's clear
// consistent with: DSi's rear plane has nothing behind it to ever
// legitimately blend with, so it should always be fully opaque regardless
// of what alpha a cross-platform caller happens to pass in.
void renderClearColor(float r, float g, float b, float a)
{
	(void)a;
	const auto toChannel = [](float v) -> std::uint8_t
	{
		if (v < 0.0f) v = 0.0f;
		if (v > 1.0f) v = 1.0f;
		return static_cast<std::uint8_t>(v * 31.0f + 0.5f);
	};
	glClearColor(toChannel(r), toChannel(g), toChannel(b), 31);
}

void renderClearDepth(double depth)
{
	if (depth < 0.0) depth = 0.0;
	if (depth > 1.0) depth = 1.0;
	glClearDepth(static_cast<fixed12d3>(depth * GL_MAX_DEPTH));
}

void renderPolygonOffset(float, float)
{
	// No polygon-offset-fill equivalent on this hardware's rasterizer.
}

void renderLineWidth(float)
{
	// DS lines are always 1 pixel wide; no width control exists.
}

void renderViewport(int x, int y, int width, int height)
{
	glViewport(static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y),
	           static_cast<std::uint8_t>(x + width - 1), static_cast<std::uint8_t>(y + height - 1));
}

void renderGetViewport(int* values)
{
	// glGetInt(GL_GET_VIEWPORT, ...) is a wider libnds call libnds exposes
	// for GFX_VIEWPORT read-back; not wired up because nothing in the shared
	// engine currently calls renderGetViewport() outside of screenshot code
	// this backend does not implement (PLATFORM_FRAMEBUFFER_READBACK is 0 for
	// DSi -- see PlatformConfig.h). Returns 0s rather than uninitialised
	// memory if that changes.
	values[0] = values[1] = values[2] = values[3] = 0;
}

// (float)v / 4096.0f -- the int to float conversion rounds to nearest even,
// the scale by 2^-12 is exact -- built from the bits: a libgcc __floatsisf and
// __mulsf3 per element otherwise. Checked equal on 2^32 inputs.
float dsiF32ToFloatExact(int v)
{
	if (v == 0)
		return 0.0f;
	const std::uint32_t sign = v < 0 ? 0x80000000u : 0u;
	const std::uint32_t a = v < 0 ? 0u - static_cast<std::uint32_t>(v) : static_cast<std::uint32_t>(v);
	const int msb = 31 - __builtin_clz(a);
	std::uint32_t exponent = static_cast<std::uint32_t>(msb + 127 - 12);
	std::uint32_t mantissa;
	if (msb <= 23)
		mantissa = a << (23 - msb);
	else
	{
		const int shift = msb - 23;
		const std::uint32_t rest = a & ((1u << shift) - 1u);
		const std::uint32_t half = 1u << (shift - 1);
		mantissa = a >> shift;
		if (rest > half || (rest == half && (mantissa & 1u) != 0u))
		{
			++mantissa;
			if (mantissa == (1u << 24))
			{
				mantissa >>= 1;
				++exponent;
			}
		}
	}
	const std::uint32_t bits = sign | exponent << 23 | (mantissa & 0x7FFFFFu);
	float out;
	std::memcpy(&out, &bits, sizeof(out));
	return out;
}

void renderGetMatrix(RenderMatrixQuery query, float* values)
{
	GL_GET_ENUM which = GL_GET_MATRIX_POSITION;
	switch (query)
	{
		case RenderMatrixQuery::ModelView:  which = GL_GET_MATRIX_POSITION; break;
		case RenderMatrixQuery::Projection: which = GL_GET_MATRIX_PROJECTION; break;
		case RenderMatrixQuery::Texture:    which = GL_GET_MATRIX_POSITION; break; // No texture-matrix readback on this hardware.
	}
	int fixed[16];
	glGetFixed(which, fixed);
	// A frame reads the same two matrices six times (ActiveRenderInfo, and
	// ClippingHelperImpl from EntityRenderer and from Frustrum's constructor):
	// the floats of the last read of each are handed back while the fixed
	// values are the same, and converted (exactly, from the bits) otherwise.
	const int slot = query == RenderMatrixQuery::Projection ? 1 : 0;
	static int s_fixed[2][16];
	static float s_float[2][16];
	static bool s_valid[2] = {false, false};
	bool same = s_valid[slot];
	for (int i = 0; i < 16 && same; ++i)
		same = fixed[i] == s_fixed[slot][i];
	if (same)
	{
		std::memcpy(values, s_float[slot], sizeof(s_float[slot]));
		return;
	}
	for (int i = 0; i < 16; ++i)
		values[i] = dsiF32ToFloatExact(fixed[i]); // (float)fixed / 4096, bit for bit
	std::memcpy(s_fixed[slot], fixed, sizeof(fixed));
	std::memcpy(s_float[slot], values, sizeof(s_float[slot]));
	s_valid[slot] = true;
}

const unsigned char* renderGetString(RenderStringQuery query)
{
	switch (query)
	{
		case RenderStringQuery::Vendor:   return reinterpret_cast<const unsigned char*>("Nintendo");
		case RenderStringQuery::Renderer: return reinterpret_cast<const unsigned char*>("DS/DSi 3D engine (BlocksDS libnds)");
		case RenderStringQuery::Version:  return reinterpret_cast<const unsigned char*>("1.0 DSi");
		case RenderStringQuery::Extensions: return reinterpret_cast<const unsigned char*>("");
	}
	return reinterpret_cast<const unsigned char*>("");
}

bool renderSupportsFeature(RenderFeature feature)
{
	switch (feature)
	{
		// Real-hardware bug found this round, likely contributing to the
		// "blocks show a flat colour, no texture detail" reports: this used
		// to claim Mipmaps support because glTexImageNtr2D() (the libnds
		// function) CAN take mip levels -- but nothing in this file actually
		// wires that up. renderTextureBeginUpload()'s nativeMaxLevel argument
		// is unnamed/ignored, uploadTexture()'s glTexImage2D() calls never
		// set any mip-count bit in their param, and renderTextureImageRgba()
		// explicitly drops every call with level != 0. Claiming support here
		// is what made Config::getMipmapLevel() return a real nonzero level
		// at all: DSi has no PLATFORM_DEFAULT_MIPMAP_LEVEL override of its
		// own (see PlatformGameTuning.h's `#if PLATFORM_PS2 || PLATFORM_DSI`
		// block), so it silently inherited PS2's default of 2 -- a value
		// that only makes sense on PS2's real native mip-level upload path.
		// On DSi that default did two things, both bad: RenderEngine.cpp
		// spent real CPU building a 2-level downsampled mip chain for
		// terrain.png/gui/items.png on every load, for levels this backend
		// then throws away unread (wasted work, not what the user asked to
		// optimize but exactly that kind of cost); and it left the DS GPU's
		// texture object configured with size/format bytes computed off an
		// unfulfilled multi-level expectation instead of the single flat
		// level this backend actually uploads, which is the kind of
		// mismatch that produces wrong/flat-looking sampled colour, not
		// missing geometry or a crash -- consistent with what was reported.
		// Reporting no support here makes Config::getMipmapLevel() return 0
		// on DSi regardless of the inherited default, the honest answer
		// until mip levels are genuinely uploaded here.
		case RenderFeature::Mipmaps: return false;
		default: return false; // No fancy fog distance, occlusion queries, anisotropic filtering or MSAA.
	}
}

unsigned int renderGetError()
{
	return 0; // libnds's GL wrapper has no glGetError()-equivalent to forward.
}

void renderFogHint(RenderHintMode)
{
	// No fastest/nicest fog quality switch on this hardware.
}

// Front depth slice (dsiSetFrontDepthSlice, dsi/DsiEarlyInit.h). The DS has no
// mid-frame depth clear, so the held item, the HUD and the pause menu were
// depth-tested against the world drawn earlier in the same frame: a block
// right in front of the camera hid them. While this is on, every projection
// matrix that is started from "identity" starts from S instead, with
//   z' = z/4 + (1/4 - 1) w
// i.e. clip depth -1..1 maps to -1..-0.5 after the divide by w: everything
// drawn afterwards lands in the nearest quarter of the depth range, in front of
// anything the world wrote except a block within ~1.3x the near plane of the
// eye, and keeps its own ordering inside that quarter (8192 levels of the 15-bit
// buffer). The matrix stack multiplies on the right, so S stays the leftmost
// factor of whatever frustum/ortho the caller applies next.
static bool g_dsiFrontDepthSlice = false;
static RenderMatrixMode g_dsiMatrixMode = RenderMatrixMode::ModelView;

void dsiSetFrontDepthSlice(bool on)
{
	g_dsiFrontDepthSlice = on;
}

void renderMatrixMode(RenderMatrixMode mode)
{
	g_dsiMatrixMode = mode;
	switch (mode)
	{
		case RenderMatrixMode::ModelView:  glMatrixMode(GL_MODELVIEW); break;
		case RenderMatrixMode::Projection: glMatrixMode(GL_PROJECTION); break;
		case RenderMatrixMode::Texture:    glMatrixMode(GL_TEXTURE); break;
	}
}

void renderLoadIdentity()
{
	if (g_dsiFrontDepthSlice && g_dsiMatrixMode == RenderMatrixMode::Projection)
	{
		static const m4x4 kFrontSlice = {{
			4096, 0, 0, 0,
			0, 4096, 0, 0,
			0, 0, 1024, 0,
			0, 0, 1024 - 4096, 4096 }};
		glLoadMatrix4x4(&kFrontSlice);
		return;
	}
	glLoadIdentity();
}
// Push/pop balance of the shared engine's matrix calls, per matrix mode, and
// the GX matrix stack error flag, checked once a frame (dsiCheckMatrixStacks()):
// one unpaired push a frame fills the 31-deep model-view stack within a second,
// after which every push and pop fails and models land anywhere (or nowhere)
// until the console is restarted -- the flag is sticky, so it outlives a world.
static int g_dsiPushDepth[3] = {0, 0, 0};
void renderPushMatrix()
{
	++g_dsiPushDepth[static_cast<int>(g_dsiMatrixMode)];
	glPushMatrix();
}

void dsiCheckMatrixStacks()
{
	const bool stackError = (GFX_STATUS & GFX_STATUS_MATRIX_STACK_ERROR) != 0;
	if (!stackError && g_dsiPushDepth[0] == 0 && g_dsiPushDepth[1] == 0 && g_dsiPushDepth[2] == 0)
		return;
	static unsigned reports = 0;
	if (reports < 16)
	{
		++reports;
		MC_LOG_WARN("dsi", "matrix stacks unbalanced at frame end: modelview %+d projection %+d texture %+d%s -- reset\n",
			g_dsiPushDepth[0], g_dsiPushDepth[1], g_dsiPushDepth[2], stackError ? ", GX stack error flag set" : "");
	}
	glResetMatrixStack();
	GFX_STATUS |= GFX_STATUS_MATRIX_STACK_ERROR; // acknowledge (write 1 clears)
	g_dsiPushDepth[0] = g_dsiPushDepth[1] = g_dsiPushDepth[2] = 0;
	renderMatrixMode(g_dsiMatrixMode);
}
// glPopMatrix() takes a count (how many matrices to pop); RenderAPI.h's
// renderPopMatrix() always pops exactly one, matching every call site in the
// shared engine, which always pairs one renderPushMatrix() with one
// renderPopMatrix().
void renderPopMatrix()
{
	--g_dsiPushDepth[static_cast<int>(g_dsiMatrixMode)];
	glPopMatrix(1);
}
// float -> 20.12 fixed point (floattof32(): (int)(v * 4096)) from the bit
// pattern: the scale by 4096 is a power of two, so the product is exact and
// truncating the shifted mantissa is the same value the soft-float multiply
// and float->int conversion produced (two libgcc calls, ~80 instructions, per
// component of every translate and scale). Clamped where (int) would overflow.
namespace
{
inline std::int32_t dsiFloatBitsToFixed(std::uint32_t bits, int extraShift)
{
	const int exponent = static_cast<int>((bits >> 23) & 0xFFu);
	if (exponent == 0)
		return 0; // zero, or a denormal far below 1/4096
	const std::uint32_t mantissa = (bits & 0x7FFFFFu) | 0x800000u;
	const int shift = exponent - 127 - 23 + extraShift;
	std::int32_t magnitude;
	if (shift >= 0)
		magnitude = shift > 7 ? 0x7FFFFFFF : static_cast<std::int32_t>(mantissa << shift);
	else
		magnitude = shift <= -24 ? 0 : static_cast<std::int32_t>(mantissa >> -shift);
	return (bits >> 31) ? -magnitude : magnitude;
}
inline std::int32_t dsiFloatToF32(float v)
{
	return dsiFloatBitsToFixed(dsiFloatBits(v), 12);
}
// (int)(v * k) for a constant k given as k * 2^16 (up to 2^24): the mantissa
// times k in one 32x32->64 multiply (UMULL; this file builds in ARM mode).
// Within one unit of the float expression's truncation.
inline std::int32_t dsiFloatTimesQ16(float v, std::uint32_t kQ16)
{
	const std::uint32_t bits = dsiFloatBits(v);
	const int exponent = static_cast<int>((bits >> 23) & 0xFFu);
	if (exponent == 0)
		return 0;
	const std::uint64_t product = static_cast<std::uint64_t>((bits & 0x7FFFFFu) | 0x800000u) * kQ16;
	const int shift = exponent - 127 - 23 - 16;
	std::int32_t magnitude;
	if (shift >= 0)
		magnitude = shift > 15 ? 0x7FFFFFFF : static_cast<std::int32_t>(product << shift);
	else
		magnitude = shift <= -63 ? 0 : static_cast<std::int32_t>(product >> -shift);
	return (bits >> 31) ? -magnitude : magnitude;
}
// Degrees -> the 32768-per-turn angle glRotate*i() takes: 32768 / 360 in Q16.
constexpr std::uint32_t kDsiDegreesToAngleQ16 = 5965232u;
// Radians -> the same: 32768 / (2 pi) in Q16.
constexpr std::uint32_t kDsiRadiansToAngleQ16 = 341782638u;
}

void renderTranslate(float x, float y, float z)
{
	glTranslatef32(dsiFloatToF32(x), dsiFloatToF32(y), dsiFloatToF32(z));
}

// See this function's own declaration comment (dsi/DsiEarlyInit.h) for why
// this exists instead of just calling renderTranslate() above with the
// coordinates cast to float: inttof32() is a plain shift, floattof32() (what
// glTranslatef() runs internally) is a real soft-float multiply.
void dsiRenderTranslateInt(int x, int y, int z)
{
	glTranslatef32(inttof32(x), inttof32(y), inttof32(z));
}
// glRotatef() converts the angle in DOUBLE precision (angle * 32768 / 360.0,
// a double literal: float->double, double multiply and divide, double->int),
// converts the axis with three float multiplies, normalizes it with the
// hardware divider and square root, and builds the general axis-angle matrix
// with a dozen fixed-point multiplies. Every rotation the game issues -- each
// model part of each mob, every frame -- is about a unit axis, for which that
// matrix is exactly glRotateXi()/Yi()/Zi()'s (same libnds sinLerp()/cosLerp(),
// same element order). A zero angle is the identity and is skipped.
void renderRotate(float angle, float x, float y, float z)
{
	// Every test on the bit patterns: float compares are libgcc calls here,
	// and the conversion of the angle is the integer multiply above.
	const std::uint32_t angleBits = dsiFloatBits(angle);
	if ((angleBits << 1) == 0u)
		return;
	const int a = dsiFloatTimesQ16(angle, kDsiDegreesToAngleQ16);
	const std::uint32_t bx = dsiFloatBits(x), by = dsiFloatBits(y), bz = dsiFloatBits(z);
	const bool xZero = (bx << 1) == 0u, yZero = (by << 1) == 0u, zZero = (bz << 1) == 0u;
	constexpr std::uint32_t kOne = 0x3F800000u; // 1.0f; with the sign bit, -1.0f
	if (yZero && zZero && (bx & 0x7FFFFFFFu) == kOne)
	{
		glRotateXi((bx >> 31) ? -a : a);
		return;
	}
	if (xZero && zZero && (by & 0x7FFFFFFFu) == kOne)
	{
		glRotateYi((by >> 31) ? -a : a);
		return;
	}
	if (xZero && yZero && (bz & 0x7FFFFFFFu) == kOne)
	{
		glRotateZi((bz >> 31) ? -a : a);
		return;
	}
	glRotatef32i(a, dsiFloatToF32(x), dsiFloatToF32(y), dsiFloatToF32(z));
}

// A model part's own transform (ModelRenderer::render()): translate to its
// rotation point times the model scale, then Z, Y, X rotations by its angles in
// radians, all from the bit patterns -- the same matrix the float path builds
// through renderTranslate()/renderRotate() with ~20 libgcc float calls a part.
// translateBack: undo the translate afterwards (the no-rotation case, which
// draws in between -- see the caller) instead of rotating.
void dsiRenderModelPartTransform(float pointX, float pointY, float pointZ, float scale,
	float angleX, float angleY, float angleZ)
{
	const std::uint32_t scaleBits = dsiFloatBits(scale);
	// A power-of-two scale (the models' 1/16) is an exponent offset; anything
	// else goes through the integer multiply.
	if ((scaleBits & 0x7FFFFFu) == 0u && (scaleBits >> 31) == 0u && ((scaleBits >> 23) & 0xFFu) != 0u)
	{
		const int extra = 12 + static_cast<int>((scaleBits >> 23) & 0xFFu) - 127;
		glTranslatef32(dsiFloatBitsToFixed(dsiFloatBits(pointX), extra),
		               dsiFloatBitsToFixed(dsiFloatBits(pointY), extra),
		               dsiFloatBitsToFixed(dsiFloatBits(pointZ), extra));
	}
	else
	{
		glTranslatef32(floattof32(pointX * scale), floattof32(pointY * scale), floattof32(pointZ * scale));
	}
	if ((dsiFloatBits(angleZ) << 1) != 0u)
		glRotateZi(dsiFloatTimesQ16(angleZ, kDsiRadiansToAngleQ16));
	if ((dsiFloatBits(angleY) << 1) != 0u)
		glRotateYi(dsiFloatTimesQ16(angleY, kDsiRadiansToAngleQ16));
	if ((dsiFloatBits(angleX) << 1) != 0u)
		glRotateXi(dsiFloatTimesQ16(angleX, kDsiRadiansToAngleQ16));
}

void renderScale(float x, float y, float z)
{
	glScalef32(dsiFloatToF32(x), dsiFloatToF32(y), dsiFloatToF32(z));
}
void renderScaleDouble(double x, double y, double z)
{
	glScalef(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
}
void renderFrustum(double left, double right, double bottom, double top, double nearValue, double farValue)
{
	glFrustumf32(floattof32((float)left), floattof32((float)right), floattof32((float)bottom),
	             floattof32((float)top), floattof32((float)nearValue), floattof32((float)farValue));

	const float nearF = (float)nearValue;
	const float farF = (float)farValue;
	if (g_fogFrustumNear != nearF || g_fogFrustumFar != farF)
	{
		g_fogFrustumNear = nearF;
		g_fogFrustumFar = farF;
		g_fogTableDirty = true;
	}
	dsiApplyFogTableIfDirty();
}
void renderOrtho(double left, double right, double bottom, double top, double nearValue, double farValue)
{
	glOrthof32(floattof32((float)left), floattof32((float)right), floattof32((float)bottom),
	           floattof32((float)top), floattof32((float)nearValue), floattof32((float)farValue));
}

bool renderCopyFramebufferToBoundTexture(int, int, int, int)
{
	// No framebuffer-to-texture copy path implemented yet; nothing in the
	// shared engine calls this unless a backend advertises support for it
	// through renderSupportsFeature(), which this one does not.
	return false;
}

void renderSetLegacyPresentationGamma(bool enabled)
{
	// Legacy Look's screen-wide grade (Wii: GX copy gamma; PS2: a LUT). On
	// the DS the main engine's colour special effect does it in hardware, at
	// scan-out and for free: "brighten" on BG0 -- the 3D layer -- with
	// EVY = 3/16 lifts every channel by (31 - c) * 3/16, close to Legacy4J's
	// pow(c, 0.8) curve through the mid-tones (0.5 -> 0.59 vs 0.57) and
	// the highlights. Before this only the 16 light levels were graded,
	// which changes nothing in full daylight (user report: no visible
	// effect).
	static int s_state = -1;
	const int state = enabled ? 1 : 0;
	if (state == s_state)
		return;
	s_state = state;
	if (enabled)
	{
		REG_BLDCNT = BLEND_FADE_WHITE | BLEND_SRC_BG0;
		REG_BLDY = 2; // 2/16 towards white: 3 read too grey (log 55ef4fc6)
	}
	else
	{
		REG_BLDCNT = 0;
		REG_BLDY = 0;
	}
}

// Marks the entity-drawing window for the dmawait log line (dsi/DsiEarlyInit.h).
void dsiSetMobDrawDmaCategory(bool inMobDraw)
{
	g_dsiDmaInMobDraw = inMobDraw;
}

#endif // DSI_PLATFORM

#ifdef DSI_LAB_HOOKS
// ARM-emulated lab only (never in a game build): a texture slot that reads as
// uploaded (resident, width x height) without any VRAM behind it.
void dsiLabMakeTextureResident(int id, int width, int height)
{
	DsiTexture *tex = textureSlot(id);
	if (tex == nullptr)
		return;
	tex->allocated = true;
	tex->width = width;
	tex->height = height;
}

// ARM-emulated lab only (never in a game build): the draw path's dynamic-light
// recolour of one mesh, with the current light.
std::uint32_t dsiLabRelightDyn(RenderCapturedMesh& mesh)
{
	return dsiRelightCompiledMeshDyn(mesh, g_dsiDynLightKey);
}
#endif
