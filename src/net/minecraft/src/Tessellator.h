#pragma once

#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "java/Type.h"
#include "platform/RenderAPI.h"
#include "platform/PlatformTuning.h"

// Scalar the geometry emitters use for vertex positions and texture
// coordinates. The vertex buffer has always stored both as 32-bit floats, so on
// a CPU without a double FPU the double intermediates are pure software cost;
// PLATFORM_FLOAT_VERTEX_MATH drops them. See the knob in Ps2Tuning.h for the
// precision range that trade accepts.
#if PLATFORM_FLOAT_VERTEX_MATH
typedef float tess_coord_t;
#else
typedef double tess_coord_t;
#endif


struct TessellatorTextureMesh
{
	int_t textureId = 0;
	RenderCapturedMesh mesh;
};

// net.minecraft.src.Tessellator
// Set while a menu is recorded on the bottom screen: the screen's own direct draws are dropped.
extern bool g_dsiSuppressTessDraw;

class Tessellator
{
public:
	static bool convertQuadsToTriangles;

	static Tessellator instance;

	Tessellator(int bufferSize);
	~Tessellator();

	int_t draw();
	void startDrawingQuads();
	void startDrawing(int mode);
	void setTextureUV(tess_coord_t u, tess_coord_t v);
	void setBrightness(int value);
	void setColorOpaque_F(float r, float g, float b);
	void setColorRGBA_F(float r, float g, float b, float a);
	void setColorOpaque(int r, int g, int b);
	void setColorRGBA(int r, int g, int b, int a);
	void addVertexWithUV(tess_coord_t x, tess_coord_t y, tess_coord_t z, tess_coord_t u, tess_coord_t v);
#if PLATFORM_PC_LEGACY
	static int_t packOpaqueColorLegacy(int_t red, int_t green, int_t blue);
	bool setPackedFaceStateLegacy(int_t packedColor, int_t packedBrightness);
#endif
#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
	// DSi-eligible too: writes the exact same 8-word-per-vertex
	// raw layout addVertex()/addVertexWithUV() already produce (position,
	// texcoord, color, brightness -- see writeFastTerrainVertex()'s own
	// comment, Tessellator.cpp), just without the per-vertex setTextureUV()/
	// addVertex() call overhead and float retained-state bookkeeping. Verified
	// vertex-for-vertex against DsiGreedyMesh.cpp's own emitQuad() (all 6
	// face directions, including the U-mirroring on faces 2/5) before this
	// guard was widened: bit-identical output for every face.
	bool addAxisAlignedFaceWithUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
		tess_coord_t width, tess_coord_t height,
		tess_coord_t u0, tess_coord_t u1, tess_coord_t v0, tess_coord_t v1);
	bool addAxisAlignedUnitFaceWithUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
		tess_coord_t u0, tess_coord_t u1, tess_coord_t v0, tess_coord_t v1);
	bool addAxisAlignedUnitFaceWithPackedUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
		int_t u0Bits, int_t u1Bits, int_t v0Bits, int_t v1Bits);
#endif
#if defined(DSI_PLATFORM)
	// Companion to the fast-path emitters above: captures whichever of this
	// batch's vertices were written already-converted to the DS GPU's v16/t16
	// fixed-point format (see dsiPackFastTerrainVertex(), RenderAPI_DSI.cpp)
	// as their OWN RenderCapturedMesh, separate from capture()'s normal
	// float-format output. Returns false (out left untouched) if none of this
	// batch's vertices qualified -- see addAxisAlignedUnitFaceWithPackedUVFast()'s
	// own comment (Tessellator.cpp) for when that happens (chiefly: the
	// terrain texture was not resident yet at build time).
	bool captureFastPreconverted(RenderCapturedMesh &out);
	// captureFastPreconverted()'s vertices appended straight to a build buffer
	// (and its vertex count) without the intermediate mesh copy. False when
	// there are none.
	bool appendFastPreconverted(std::vector<std::int32_t> &raw, int_t &vertexCount);
	// The same vertices compiled straight into GX quad records as they are
	// handed over (dsiFastCompileQuad()), while they are still in the cache:
	// the build keeps no copy of them and the repack starts at the write
	// sweep. The first call on an empty accumulator opens it.
	bool compileFastPreconverted(RenderCapturedMesh &acc, bool cullable, int_t expectedVertices, int_t &vertexCount);
	// Where drainFastToTarget() compiles to: set by the chunk builder for the
	// span of one build step, null otherwise. Long emitters (the greedy
	// mesher) drain before each clock check so the deadline sees the
	// compile's cost along with their own.
	RenderCapturedMesh *dsiFastCompileTarget = nullptr;
	int_t *dsiFastCompileCount = nullptr;
	int_t dsiFastCompileExpected = 0;
	bool dsiFastCompileCullable = false;
	// Only once at least minVertices are waiting: the compile and the
	// emitters each fill most of the 8 KB instruction cache, so compiling a
	// quad at a time between emitted quads reloaded both over and over (a
	// cache model of the ARM9: +17% cycles against compiling afterwards).
	// A batch of 128 quads keeps each loop warm while bounding the work done
	// past a deadline check.
	void drainFastToTarget(int_t minVertices = 0)
	{
		if (dsiFastCompileTarget != nullptr && fastPreconvertedVertexCount > minVertices)
			compileFastPreconverted(*dsiFastCompileTarget, dsiFastCompileCullable,
				dsiFastCompileExpected, *dsiFastCompileCount);
	}
#if defined(DSI_NTR_BUILD)
	// Plain DS: only tiled and float-path quads still pass through the batch
	// (the rest compile as emitted), and a small batch keeps it inside the
	// 4 KB the stream keeps between builds.
	static constexpr int_t kDsiFastCompileBatchVertices = 96;
#else
	static constexpr int_t kDsiFastCompileBatchVertices = 512;
#endif
	// Tiled greedy merge (DsiGreedyMesh.cpp): the same face layout as
	// addAxisAlignedFaceWithUVFast(), written straight into the pre-converted
	// stream, but textured from atlas tile `tile`'s own repeating texture --
	// UVs run 0..width x 0..height tiles, so the tile repeats once per block
	// instead of stretching -- and tagged in the vertex's otherwise unused
	// normal word for the compile (see dsiPackTiledTerrainVertex(),
	// dsi/DsiEarlyInit.h). False, nothing written, unless that tile's texture
	// is ready and this batch matches the fast path's own eligibility.
	bool addAxisAlignedFaceTiledDsi(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
		tess_coord_t width, tess_coord_t height, int_t tile);
	// Integer twin of addAxisAlignedFaceWithUVFast() for a face whose corners
	// all sit on 1/16-block steps (DsiGreedyMesh.cpp's merged faces): x/y/z and
	// width/height in sixteenths of a block, before the translation, and the
	// texture coordinates already in t16 (what dsiPackFastTerrainVertex()
	// makes of u0/u1/v0/v1). Writes the same words into the pre-converted
	// stream as the float path, whose position conversions are exact for such
	// corners (every step is a multiple of 1/16 well inside a float's 24 bits:
	// the sums, the 1/256 vertex scale and the 4096 v16 scale), without its
	// soft-float work. False, nothing written, wherever that path would not
	// take the face either, or the corners are outside the range that holds.
	bool addAxisAlignedFaceSixteenthsDsi(int_t side, int_t x, int_t y, int_t z, int_t width, int_t height,
		std::int32_t u0, std::int32_t u1, std::int32_t v0, std::int32_t v1, std::uint32_t tileTag = 0,
		const std::int32_t *cornerColors = nullptr, const std::int32_t *cornerBrightness = nullptr);
	// Two quads written once each into the pre-converted stream, tagged
	// two-sided (kDsiTwoSidedQuadTag): a crossed plant's two planes, drawn with
	// culling off instead of a second, reversed copy of each (half the
	// polygons and vertices). Corners as x, y, z (sixteenths of a block,
	// before the translation), u, v (t16), in the order the float path writes
	// a plane's front quad. Both or neither: false, nothing written, unless
	// the chunk builder is compiling a cullable (opaque) pass as it emits.
	bool addTwoSidedQuadPairDsi(const std::int32_t a[4][5], const std::int32_t b[4][5]);
	// Any number of quads (corners as above), each drawn two-sided.
	bool addTwoSidedQuadsDsi(const std::int32_t (*const *quads)[5], int count);
	// The colour word setColorOpaque() stores, for cornerColors above: one per
	// written vertex, in the order the face's four corners are written
	// (cornerBrightness likewise: a brightness word per vertex, as
	// setBrightness() takes it, in place of the current one).
	static std::int32_t packOpaqueColorWord(int_t red, int_t green, int_t blue);
	// The colour and brightness words the next face would get, and whether
	// addAxisAlignedFaceSixteenthsDsi() would take a face now (its state
	// checks, not the corner range): RenderBlocks' face merge queues faces
	// and writes them later with these.
	std::int32_t dsiCurrentColorWord() const { return color; }
	std::int32_t dsiCurrentBrightness() const { return brightness; }
	bool dsiSixteenthsReady() const
	{
		return dsiTerrainFastEmit && isDrawing && drawMode == 7 && !hasNormals && hasColor && hasBrightness &&
			!convertQuadsToTriangles;
	}
	// The translation now, in sixteenths (false when not a whole number of
	// them): what addAxisAlignedFaceSixteenthsDsi() adds to its corners.
	bool dsiSixteenthsOffsetNow(std::int32_t out[3])
	{
		// The bits of the float offsets as dsiRefreshSixteenthsOffset() keys
		// them: equal (the usual case, once per section) needs no call.
		const float offsets[3] = {(float)xOffset, (float)yOffset, (float)zOffset};
		std::uint32_t bits[3];
		std::memcpy(bits, offsets, sizeof(bits));
		if (((bits[0] ^ dsiSixteenthsOffsetBits[0]) | (bits[1] ^ dsiSixteenthsOffsetBits[1]) |
				(bits[2] ^ dsiSixteenthsOffsetBits[2])) != 0u)
		{
			if (!dsiRefreshSixteenthsOffset())
				return false;
		}
		else if (!dsiSixteenthsOffsetExact)
			return false;
		out[0] = dsiSixteenthsOffset[0]; out[1] = dsiSixteenthsOffset[1]; out[2] = dsiSixteenthsOffset[2];
		return true;
	}
	// addAxisAlignedFaceTiledDsi() on integer corners in sixteenths of a block
	// (the greedy mesher's merged faces, seam overlap included): the same
	// words, from the same tile texture, without the float/double work --
	// every value it computes is an exact integer in v16/t16 units. False,
	// nothing written, wherever addAxisAlignedFaceTiledDsi() would refuse.
	bool addAxisAlignedFaceTiledSixteenthsDsi(int_t side, int_t x, int_t y, int_t z, int_t width, int_t height,
		int_t tile, const std::int32_t *cornerColors = nullptr);
	// Only WorldRendererDsi.cpp's chunk builder drains the pre-converted
	// stream (captureFastPreconverted()). Every other RenderBlocks user that
	// meets the fast-face eligibility -- renderBlockFallingSand() (brightness
	// + colour, no normals, full cube), moving piston blocks, ... -- would
	// have its faces diverted into that stream instead of its own draw, and
	// leaked into whichever section builds next. The builder sets this for
	// exactly the span between its startDrawingQuads() and
	// captureFastPreconverted(); everywhere else the fast emitters fall back
	// to the ordinary float path.
	bool dsiTerrainFastEmit = false;
#endif
	void addVertex(tess_coord_t x, tess_coord_t y, tess_coord_t z);
	void setColorOpaque_I(int color);
	void setColorRGBA_I(int color, int alpha);
	void disableColor();
	void setNormal(float x, float y, float z);
	void setTranslation(double x, double y, double z);
	void addTranslation(float x, float y, float z);
	void setTranslationD(double x, double y, double z);
	void setTranslationF(float x, float y, float z);

	// Consume the currently-open batch without exposing backend-specific mesh types.
	bool capture(RenderCapturedMesh& out, bool append = false);
#if PLATFORM_PERSISTENT_RENDER_MESH || PLATFORM_MODEL_PERSISTENT_MESH
	bool finishPersistentMesh(int handle);
#endif
	bool finishStaticMesh(RenderStaticMesh& mesh);
	void cancelDrawing();

	// OptiFine CTM uses one tessellator stream per atlas. The streams keep the
	// same vertex state/translation as the primary batch and are drained by the
	// terrain builder, keeping texture grouping above GL/GX/GS.
	Tessellator *getSubTessellator(int_t textureId);
	bool captureTextureGroups(std::vector<TessellatorTextureMesh> &out, bool append = false);
	bool hasPendingVertices() const { return isDrawing && vertexCount > 0; }
	bool hasTranslation() const { return xOffset != 0 || yOffset != 0 || zOffset != 0; }

private:
	void reset();
	void ensureRawBufferCapacity(int_t additionalInts);
#if defined(DSI_PLATFORM)
	// Shared by addAxisAlignedFaceWithUVFast() and
	// addAxisAlignedUnitFaceWithUVFast(): tries to write this face's 4
	// vertices directly into fastPreconvertedBuffer, already converted to
	// v16/t16 (see dsiPackFastTerrainVertex(), dsi/DsiEarlyInit.h), instead
	// of the float format capture()'s normal output still uses. Returns
	// false (buffer untouched) if the terrain texture is not resident yet,
	// or if this batch's state does not match the fast path's own
	// eligibility checks -- the caller falls back to its existing float
	// emission in that case, unchanged.
	bool tryAddAxisAlignedFaceFastPreconverted(int_t side,
		float x0, float x1, float y0, float y1, float z0, float z1,
		float u0, float u1, float v0, float v1);
#endif

	int_t* rawBuffer;
	int_t bufferSize;
#if defined(DSI_PLATFORM)
	// Parallel output stream for captureFastPreconverted(): vertices the fast
	// axis-aligned face emitters above wrote directly in the DS GPU's v16/t16
	// fixed-point format (position+texcoord already converted, same stride/
	// layout writeFastTerrainVertex() always uses), kept apart from rawBuffer
	// because capture()'s normal output is still float and the two cannot
	// share one RenderCapturedMesh (positionIsV16/texCoordIsT16 are whole-mesh
	// flags). std::vector, not a manually-grown int_t* like rawBuffer: this
	// path is DSi-only and far colder than the main per-vertex hot path, so
	// automatic growth is one less manual-capacity class to get wrong for a
	// stream that did not exist before.
	//
	// A plain grown array rather than a vector: a vector zero-filled the 32
	// words of every quad it grew by (a library call plus a memset, ~220
	// instructions a quad) only for the writer to overwrite them, and every
	// capture freed it and the next step grew it again from empty.
	std::unique_ptr<std::int32_t[]> fastPreconvertedData;
	std::size_t fastPreconvertedSize = 0;
	std::size_t fastPreconvertedCapacity = 0;
	std::int32_t *appendFastQuadWords();
	int_t fastPreconvertedVertexCount = 0;
	// The translation in sixteenths of a block, for the float offsets it was
	// worked out from (bit patterns), when it is a whole number of them.
	// Brings dsiSixteenthsOffset up to date; false when it is not exact.
	bool dsiRefreshSixteenthsOffset();
	std::uint32_t dsiSixteenthsOffsetBits[3] = {0u, 0u, 0u};
	int_t dsiSixteenthsOffset[3] = {0, 0, 0};
	bool dsiSixteenthsOffsetExact = true;
#endif

	int_t vertexCount;
	tess_coord_t textureU;
	tess_coord_t textureV;
	int_t brightness;
	int_t color;
	bool hasColor;
	bool hasTexture;
	bool hasBrightness;
	bool hasNormals;
	int_t rawBufferIndex;
	int_t addedVertices;
	bool isColorDisabled;
	int_t drawMode;
	// setTranslationD keeps its double signature: every caller passes a negated
	// world position and only this class needs to know at what precision the
	// offset is finally applied.
	tess_coord_t xOffset;
	tess_coord_t yOffset;
	tess_coord_t zOffset;
	int_t normal;
	bool isDrawing;
	std::map<int_t, std::unique_ptr<Tessellator>> subTessellators;
};
