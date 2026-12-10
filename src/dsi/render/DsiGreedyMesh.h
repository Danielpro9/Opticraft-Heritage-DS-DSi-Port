#pragma once

#ifdef DSI_PLATFORM

#include "java/Type.h"

// Greedy mesher for the DSi terrain build path -- a port of the proven, already
// shipping PS2 implementation (src/ps2/render/Ps2GreedyMesh.h/.cpp), reachable
// on DSi through the very hooks src/platform/RenderTerrainAPI_DSI.cpp already
// declared but never called (renderTerrainIsGreedyCube/renderTerrainGreedyMeshFace).
//
// Merging adjacent, identically-shaded faces of full opaque cubes into one
// larger quad cuts the vertex count DSi's captured-mesh replay
// (RenderAPI_DSI.cpp's drawCapturedMeshFast/drawInterleavedMesh) has to push
// through immediate-mode GL calls every frame -- see WorldRendererDsi.cpp's own
// file banner on why that per-vertex replay cost is this platform's real
// bottleneck, same shape of problem PS2's greedy mesher was built to reduce.
//
// One deliberate deviation from PS2's version: PS2's emitQuad() scales a merged
// quad's UV span by its width/height and relies on the GS's hardware
// REGION_REPEAT wrap mode to tile the source 16x16 texture across the larger
// area. The DS 3D engine has no region-repeat equivalent (confirmed absent from
// libnds' texture-parameter API), so DsiGreedyMesh keeps every merged quad's UV
// span identical to a single unmerged tile's -- the source texture is stretched
// across the merged geometry instead of tiled. PS2_GREEDY_MAX_MERGE (and its
// DSi counterpart, DSI_GREEDY_MAX_MERGE) caps this at 2x2, so the visible cost
// is a mildly stretched texture on merged runs, never a wrong or bled-in tile.
//
// Also simplified versus PS2: no row-bitmask per-section cache
// (Ps2MeshSectionCache/ps2_prepare_greedy_section_cache) and no raw
// six-slot-layout emitter -- DSi's per-step slice budget (DSI_GREEDY_SLICES_PER_
// STEP) already bounds a single call's cost the same way PS2's own slicing
// does (see Ps2GreedyMesh.h's own comment on why slicing alone fixed PS2's
// original "whole section in one frame" spike), and DSi's build loop already
// captures through the standard Tessellator API (WorldRendererDsi.cpp's
// dsiBuildRendererStep(), not a raw slot writer), so only the Tessellator-based
// emit path is needed. Revisit the section cache if a real hardware profile
// shows the per-cell FaceKey probes themselves are the bottleneck, not just the
// vertex count they used to produce.

class Block;
class ChunkCache;

// True when this block is handled by the greedy pass and must therefore be
// skipped by the per-block RenderBlocks loop (opaque pass only).
bool dsi_is_greedy_cube(Block* block);

// User-requested LOD experiment: sections far enough to sit inside DSi's own
// fog-hidden band (WorldRendererDsi.cpp's DSI_DECORATIVE_CULL_DISTANCE_SQ --
// the same threshold the decorative-block cull already uses) can tolerate a
// coarser merge than DSI_GREEDY_MAX_MERGE allows everywhere else: fog already
// hides the extra texture stretch a wider merge run causes (DsiGreedyMesh.h's
// own banner above explains why a merged quad stretches instead of tiling),
// so trading a bit more visible stretch for fewer vertices/draw calls is a
// deliberately *free* trade here -- geometry only, no VRAM cost the way a
// second lower-quality texture would have (see this session's earlier,
// rejected texture-LOD research). Set once per dsiBuildRendererStep() call,
// consumed by every dsi_greedy_mesh_face() call that call makes; a value <= 0
// means "use DSI_GREEDY_MAX_MERGE as configured", the default.
void dsi_set_greedy_max_merge_override(int maxMergeOrNonPositiveForDefault);

// Greedy-mesh ONE face direction (0..5, matching RenderBlocks: 0=Y- 1=Y+ 2=Z-
// 3=Z+ 4=X- 5=X+) of the opaque full cubes inside [x0,x1) x [y0,y1) x [z0,z1)
// into Tessellator::instance (the caller must have started a quad batch).
// Coordinates are world block coordinates; vertices are emitted in world space
// (the section translation is applied by the caller, exactly like the per-block
// loop it replaces). Returns true if anything was emitted.
bool dsi_greedy_mesh_face(ChunkCache& cc, int face,
                          int x0, int y0, int z0,
                          int x1, int y1, int z1);

// Read-only view of the block ids the greedy pass read for a section (see
// SectionSlab, DsiGreedyMesh.cpp), for the per-block loop that follows it in
// the same build: one byte per cell instead of a ChunkCache lookup. nullptr
// when no slab holds that section (never built by the greedy pass, or evicted
// by other builds): the caller falls back to ChunkCache. Only valid for the
// build whose greedy pass just ran -- the slab is refilled when the next
// build starts.
struct DsiGreedySectionView
{
	// 18x18x18, index ((ly + 1) * 18 + (lz + 1)) * 18 + (lx + 1) for local
	// cell (lx, ly, lz); 255 = outside any resident chunk.
	const unsigned char* ids;
	// Per section row [ly][lz], bit lx: the cells the per-block loop has to
	// visit in pass 0 (not a greedy cube, or not resident) and pass 1 (a pass-1
	// block, or not resident), and the simple opaque cubes it records.
	const std::uint16_t (*rowDrawable)[16][16];
	const std::uint16_t (*rowSimpleOpaque)[16];
	// Per block id: does the greedy pass handle it (dsi_is_greedy_cube)?
	const bool* greedy;
	// Per block id, DSI_CELL_* bits: what the per-block loop does with such a
	// cell, so it can settle a whole row of them at once.
	const unsigned char* cellFlags;
};
enum
{
	DSI_CELL_BLOCK = 1,         // a registered block (not air, not the 255 marker)
	DSI_CELL_NOT_RESIDENT = 2,  // the 255 marker: the loop reads ChunkCache there
	DSI_CELL_SIMPLE_OPAQUE = 4, // dsiGetBlockRenderInfo(id).simpleOpaqueCube
	DSI_CELL_PASS1 = 8,         // getRenderBlockPass() != 0
	DSI_CELL_GREEDY = 16        // the greedy pass emits it (dsi_is_greedy_cube)
};
bool dsi_greedy_section_view(int sectionX, int sectionY, int sectionZ, DsiGreedySectionView& out);

// Reads the section's blocks for a build that is about to start, half of the
// work a call: true once it is done, and the build's first
// dsi_greedy_mesh_face() call then uses what was read instead of reading it
// all itself. restart: this is the build's first call (read from the start).
// For a build step with a deadline -- the read was 3-4 ms that the first face
// call could not be interrupted in.
bool dsi_greedy_prepare_section(ChunkCache& cc, int sectionX, int sectionY, int sectionZ, bool restart);
// The build a dsi_greedy_mesh_face() call belongs to (WorldRenderer's
// dsiBuildSerial), and whether the last call stopped part-way through its
// slice for want of time: the same slice is then to be called again.
extern std::uint32_t g_dsiGreedyBuildSerial;
extern bool g_dsiGreedyPaused;

// True when the 16x16x16 section at (ox, oy, oz) can produce no geometry at
// all: it holds 4096 blocks, every one an opaque simple cube (and not a block
// with a tile entity), and the cell on the far side of each of its six faces is
// opaque too (a chunk that is not resident counts as opaque, as everywhere in
// the mesher; the world's floor and ceiling count as air). Such a section --
// the solid rock below the caves -- has all its faces hidden, so building it
// would only run the whole pipeline to arrive at an empty mesh.
class ChunkCache;
bool dsi_section_buried(ChunkCache& cc, int ox, int oy, int oz);

// Ice, the translucent pass's only full cube, merged the way the opaque pass
// merges terrain: every visible face of the section's ice blocks as tiled runs
// of up to 16x16 instead of one quad per block face. A frozen sea is a plane
// of ice tops and bottoms: unmerged it filled the GPU's 6144 vertices with two
// chunks of view and the HUD dropped out (log 7f46048f). Flat lighting (the
// neighbour's light, the directional shade), as the per-block path draws it
// with Smooth Lighting off. view: the section's ids when the greedy pass
// still holds them (else nullptr: read from the cache). True if it drew.
bool dsi_greedy_mesh_ice(ChunkCache& cc, int x0, int y0, int z0, const DsiGreedySectionView* view);

// Still water whose top face is flat and alone: a source block with source
// water on all eight sides, no water over its 3x3, and nothing under it its
// bottom face would show against. Its top is then the same plane at the same
// height as every such neighbour's, and dsi_greedy_mesh_water() draws it in
// merged, tiled runs; the per-block pass leaves exactly these cells out. Open
// water was one quad per block (two chunks of sea filled the GPU's vertices).
// A new build step: the memos of the water merge are worked out again.
void dsi_greedy_new_step();
// What the fluid colour memo depends on, given before every build step.
void dsi_fluid_color_context(const void* world, unsigned topology, unsigned layoutEpoch, unsigned textureEpoch);
class Block;
class IBlockAccess;
// CustomColorizer::getFluidColor(), memoised per column for the build step.
int dsi_fluid_color(Block* block, IBlockAccess* access, int x, int y, int z);
bool dsi_water_top_mergeable(ChunkCache& cc, int x, int y, int z, const DsiGreedySectionView* view,
	int x0, int y0, int z0);
bool dsi_greedy_mesh_water(ChunkCache& cc, int x0, int y0, int z0, const DsiGreedySectionView* view,
	int layerBegin = 0, int layerEnd = 16);

// A snow layer drawn on integer sixteenths (flat lighting only). False: not
// drawn, take RenderBlocks' path.
// skipTop: leave the top face to dsi_greedy_mesh_snow() (drawn merged at
// the end of the opaque pass).
bool dsi_fast_snow_layer(ChunkCache& cc, int x, int y, int z, const DsiGreedySectionView* view,
	int x0, int y0, int z0, bool skipTop = false);
// The tops dsi_fast_snow_layer(skipTop) left out, merged per layer height
// and brightness: a snowy biome has a layer on nearly every surface column,
// one quad each until now (a section of them ran out the GPU's vertices).
// Layers [layerBegin, layerEnd) of the section, so a snowy section's merge
// goes a few layers a step with the deadline looked at in between.
bool dsi_greedy_mesh_snow(ChunkCache& cc, int x0, int y0, int z0, const DsiGreedySectionView* view,
	int layerBegin = 0, int layerEnd = 16);
// The per-block pass hands each such top over (first: the section's first).
void dsi_note_snow_top(int x0, int y0, int z0, int lx, int ly, int lz, bool first);

// Number of face directions dsi_greedy_mesh_face accepts.
enum { DSI_GREEDY_FACE_COUNT = 6 };

#endif // DSI_PLATFORM
