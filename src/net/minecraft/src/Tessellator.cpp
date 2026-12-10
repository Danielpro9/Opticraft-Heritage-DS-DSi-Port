#include "Tessellator.h"

#include <algorithm>
#include <utility>
#include "java/Arithmetic.h"

#include "platform/Log.h"
#include "platform/PlatformTuning.h"
#include "platform/PlatformCompat.h"
#include <cstring>
#include <stdexcept>

#include "platform/RenderAPI.h"

#if defined(DSI_PLATFORM)
#include "ConnectedTextures.h"
#include "dsi/DsiEarlyInit.h"
#endif

static int32_t floatToRawIntBits(float f)
{
	int32_t result;
	std::memcpy(&result, &f, sizeof(result));
	return result;
}

#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
template <class Word>
static inline void writeFastTerrainVertex(Word *dst, int_t xBits, int_t yBits, int_t zBits,
	int_t uBits, int_t vBits, int_t color, int_t brightness)
{
	dst[0] = xBits;
	dst[1] = yBits;
	dst[2] = zBits;
	dst[3] = uBits;
	dst[4] = vBits;
	dst[5] = color;
	dst[7] = brightness;
}
#endif

// Endianness is a property of the target, not of the run, but this used to build
// a union and read it back on every setColorRGBA call -- i.e. once per colour
// change inside the chunk meshing loop, several hundred thousand times per
// section build. Resolve it at compile time.


static constexpr bool isLittleEndian()
{
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
	return __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;
#elif defined(_WIN32) || defined(__i386__) || defined(__x86_64__) || defined(_EE)
	return true;
#else
#error "Unknown byte order; Tessellator colour packing needs it explicitly."
#endif
}

bool Tessellator::convertQuadsToTriangles = PLATFORM_TESSELLATOR_CONVERT_QUADS != 0;

Tessellator Tessellator::instance(PLATFORM_TESSELLATOR_BUFFER_INTS);

Tessellator::Tessellator(int bufferSize) :
	rawBuffer(new int_t[bufferSize]()),
	bufferSize(bufferSize),
	vertexCount(0),
	textureU(0),
	textureV(0),
	brightness(0),
	color(0),
	hasColor(false),
	hasTexture(false),
	hasBrightness(false),
	hasNormals(false),
	rawBufferIndex(0),
	addedVertices(0),
	isColorDisabled(false),
	drawMode(0),
	xOffset(0),
	yOffset(0),
	zOffset(0),
	normal(0),
	isDrawing(false)
{
}

Tessellator::~Tessellator()
{
	delete[] rawBuffer;
}

void Tessellator::ensureRawBufferCapacity(int_t additionalInts)
{
	if (additionalInts <= 0 || rawBufferIndex + additionalInts <= bufferSize)
		return;

	int_t newSize = bufferSize > 0 ? bufferSize : 32;
	const int_t requiredSize = rawBufferIndex + additionalInts;
	while (newSize < requiredSize)
		newSize *= 2;

	int_t *newBuffer = new int_t[newSize];
	if (rawBufferIndex > 0)
		std::memcpy(newBuffer, rawBuffer, (size_t)rawBufferIndex * sizeof(int_t));
	delete[] rawBuffer;
	rawBuffer = newBuffer;
	bufferSize = newSize;
}

bool g_dsiSuppressTessDraw = false;

int_t Tessellator::draw()
{
	if (!isDrawing)
	{
		throw std::runtime_error("Not tesselating!");
	}
	isDrawing = false;

	if (vertexCount > 0 && !g_dsiSuppressTessDraw)
	{
		RenderInterleavedMesh mesh;
		mesh.data = rawBuffer;
		mesh.stride = 32;
		mesh.first = 0;
		mesh.count = vertexCount;
		mesh.primitive = static_cast<RenderPrimitive>((drawMode == 7 && convertQuadsToTriangles) ? 4 : drawMode);
		mesh.hasTexture = hasTexture;
		mesh.texCoordOffset = 12;
		mesh.hasColor = hasColor;
		mesh.colorOffset = 20;
		mesh.hasNormals = hasNormals;
		mesh.normalOffset = 24;
		mesh.hasBrightness = hasBrightness;
		mesh.brightnessOffset = 28;
		(void)renderDrawInterleaved(mesh);
	}

	const int_t bytesDrawn = JavaArithmetic::intMul(rawBufferIndex, 4);
	reset();
	return bytesDrawn;
}



static RenderInterleavedMesh makeTessellatorMesh(const int_t* rawBuffer, int_t vertexCount,
                                                  int_t drawMode, bool convertQuads,
                                                  bool hasTexture, bool hasColor, bool hasNormals,
                                                  bool hasBrightness)
{
    RenderInterleavedMesh mesh;
    mesh.data = rawBuffer;
    mesh.stride = 32;
    mesh.first = 0;
    mesh.count = vertexCount;
    mesh.primitive = static_cast<RenderPrimitive>((drawMode == 7 && convertQuads) ? 4 : drawMode);
    mesh.hasTexture = hasTexture;
    mesh.texCoordOffset = 12;
    mesh.hasColor = hasColor;
    mesh.colorOffset = 20;
    mesh.hasNormals = hasNormals;
    mesh.normalOffset = 24;
    mesh.hasBrightness = hasBrightness;
    mesh.brightnessOffset = 28;
    return mesh;
}

bool Tessellator::capture(RenderCapturedMesh& out, bool append)
{
    // capture() is a terminal operation, just like draw(): once a batch has
    // been started, calling capture must always consume it.  Incremental
    // terrain builders legitimately produce empty steps (air, hidden faces or
    // blocks belonging to the other render pass).  Leaving isDrawing set in
    // that case makes the next step fail with "Already tessellating!".
    if (!isDrawing)
        return false;

    bool captured = false;
    if (vertexCount > 0)
    {
        const RenderInterleavedMesh mesh = makeTessellatorMesh(rawBuffer, vertexCount, drawMode,
            convertQuadsToTriangles, hasTexture, hasColor, hasNormals, hasBrightness);
        captured = renderCaptureInterleaved(mesh, out, append);
    }

    isDrawing = false;
    reset();
    return captured;
}

#if defined(DSI_PLATFORM)
bool Tessellator::captureFastPreconverted(RenderCapturedMesh &out)
{
    if (fastPreconvertedVertexCount <= 0)
        return false;

    out.clear();
    // Not std::move: RenderCapturedMesh::raw is std::vector<std::int32_t>,
    // which this toolchain's std::int32_t resolves to `long` on, a
    // different type from int_t (plain `int`) at the template level even
    // though both are 32 bits -- vector<int> has no operator= from
    // vector<long>. assign() converts element-wise instead, same as the
    // .insert() calls that fill fastPreconvertedBuffer/dsiBuildRawBufferFast
    // from this same mesh type already do.
    out.raw.assign(fastPreconvertedData.get(), fastPreconvertedData.get() + fastPreconvertedSize);
    out.vertexCount = fastPreconvertedVertexCount;
    out.stride = 32; // 8 int_t words/vertex -- writeFastTerrainVertex()'s fixed layout
    out.primitive = RenderPrimitive::Quads;
    out.hasTexture = true;
    out.texCoordOffset = 12;
    out.hasColor = true;
    out.colorOffset = 20;
    out.hasBrightness = true;
    out.brightnessOffset = 28;
    out.hasNormals = false;
    // The whole point: every vertex here already went through
    // dsiPackFastTerrainVertex() successfully, so this mesh needs none of
    // dsiRepackCapturedMeshStep()'s stage-0 conversion -- see
    // dsiRepackStageFast's own comment (WorldRenderer.h) for how the caller
    // uses this to start that mesh's repack state at stage 1 instead of 0.
    out.positionIsV16 = true;
    out.texCoordIsT16 = true;
    // Word 6 is zero for every quad except tiled greedy merges
    // (addAxisAlignedFaceTiledDsi()), which carry their tile tag there.
    out.tileTagged = true;

    fastPreconvertedSize = 0;
    fastPreconvertedVertexCount = 0;
    return true;
}

bool Tessellator::appendFastPreconverted(std::vector<std::int32_t> &raw, int_t &vertexCount)
{
    if (fastPreconvertedVertexCount <= 0)
        return false;

    raw.insert(raw.end(), fastPreconvertedData.get(), fastPreconvertedData.get() + fastPreconvertedSize);
    vertexCount += fastPreconvertedVertexCount;
    fastPreconvertedSize = 0;
    fastPreconvertedVertexCount = 0;
    // Keep the grown array for the next step, but not an outsized one.
#if defined(DSI_NTR_BUILD)
    if (fastPreconvertedCapacity > 1024) // plain DS: 4 KB stays resident (only tiled and float-path quads come here since the direct GX emit)
#else
    if (fastPreconvertedCapacity > 32768)
#endif
    {
        fastPreconvertedData.reset();
        fastPreconvertedCapacity = 0;
    }
    return true;
}

bool Tessellator::compileFastPreconverted(RenderCapturedMesh &acc, bool cullable, int_t expectedVertices, int_t &vertexCount)
{
    if (fastPreconvertedVertexCount <= 0)
        return false;
    if (!acc.dsiPrecompiled)
        dsiFastCompileBegin(acc, cullable, expectedVertices);
    const std::int32_t *quad = fastPreconvertedData.get();
    dsiFastCompileQuads(acc, quad, fastPreconvertedVertexCount);
    vertexCount += fastPreconvertedVertexCount;
    fastPreconvertedSize = 0;
    fastPreconvertedVertexCount = 0;
#if defined(DSI_NTR_BUILD)
    if (fastPreconvertedCapacity > 1024) // plain DS: 4 KB stays resident (only tiled and float-path quads come here since the direct GX emit)
#else
    if (fastPreconvertedCapacity > 32768)
#endif
    {
        fastPreconvertedData.reset();
        fastPreconvertedCapacity = 0;
    }
    return true;
}

std::int32_t *Tessellator::appendFastQuadWords()
{
    if (fastPreconvertedSize + 32 > fastPreconvertedCapacity)
    {
#if defined(DSI_NTR_BUILD)
        const std::size_t capacity = fastPreconvertedCapacity != 0 ? fastPreconvertedCapacity * 2 : 512;
#else
        const std::size_t capacity = fastPreconvertedCapacity != 0 ? fastPreconvertedCapacity * 2 : 4096;
#endif
        std::unique_ptr<std::int32_t[]> grown(new std::int32_t[capacity]);
        if (fastPreconvertedSize != 0)
            std::memcpy(grown.get(), fastPreconvertedData.get(), fastPreconvertedSize * sizeof(std::int32_t));
        fastPreconvertedData = std::move(grown);
        fastPreconvertedCapacity = capacity;
    }
    std::int32_t *quad = fastPreconvertedData.get() + fastPreconvertedSize;
    fastPreconvertedSize += 32;
    return quad;
}
#endif

#if PLATFORM_PERSISTENT_RENDER_MESH || PLATFORM_MODEL_PERSISTENT_MESH
bool Tessellator::finishPersistentMesh(int handle)
{
    if (!isDrawing || vertexCount <= 0)
        return false;
    const RenderInterleavedMesh mesh = makeTessellatorMesh(rawBuffer, vertexCount, drawMode,
        convertQuadsToTriangles, hasTexture, hasColor, hasNormals, hasBrightness);
    if (!renderCompilePersistentMesh(handle, mesh))
        return false;
    isDrawing = false;
    reset();
    return true;
}
#endif

bool Tessellator::finishStaticMesh(RenderStaticMesh& target)
{
    if (!isDrawing)
        return false;

    bool compiled = false;
    if (vertexCount > 0)
    {
        const RenderInterleavedMesh mesh = makeTessellatorMesh(rawBuffer, vertexCount, drawMode,
            convertQuadsToTriangles, hasTexture, hasColor, hasNormals, hasBrightness);
        compiled = renderStaticMeshCompile(target, mesh);
    }

    isDrawing = false;
    reset();
    return compiled;
}


void Tessellator::cancelDrawing()
{
    if (this == &instance)
    {
        for (auto &entry : subTessellators)
            if (entry.second != nullptr && entry.second->isDrawing)
                entry.second->cancelDrawing();
    }
    if (!isDrawing)
        return;
    isDrawing = false;
    reset();
}

Tessellator *Tessellator::getSubTessellator(int_t textureId)
{
    if (textureId <= 0)
        return this;

    std::unique_ptr<Tessellator> &slot = subTessellators[textureId];
    if (!slot)
        slot.reset(new Tessellator(bufferSize));
    Tessellator *sub = slot.get();
    if (!sub->isDrawing)
        sub->startDrawing(drawMode);

    // Copy the current per-vertex state without clearing vertices already emitted
    // to this texture group during the same terrain batch.
    sub->textureU = textureU;
    sub->textureV = textureV;
    sub->brightness = brightness;
    sub->color = color;
    sub->hasColor = hasColor;
    sub->hasTexture = hasTexture;
    sub->hasBrightness = hasBrightness;
    sub->hasNormals = hasNormals;
    sub->normal = normal;
    sub->isColorDisabled = isColorDisabled;
    sub->xOffset = xOffset;
    sub->yOffset = yOffset;
    sub->zOffset = zOffset;
    return sub;
}

bool Tessellator::captureTextureGroups(std::vector<TessellatorTextureMesh> &out, bool append)
{
    if (!append)
        out.clear();

    bool success = true;
    for (auto &entry : subTessellators)
    {
        Tessellator *sub = entry.second.get();
        if (sub == nullptr || !sub->isDrawing)
            continue;

        const bool hadVertices = sub->hasPendingVertices();
        auto existing = out.end();
        if (append)
        {
            existing = std::find_if(out.begin(), out.end(), [&](const TessellatorTextureMesh &group) {
                return group.textureId == entry.first;
            });
        }

        bool captured = false;
        if (existing != out.end())
        {
            captured = sub->capture(existing->mesh, true);
        }
        else
        {
            TessellatorTextureMesh group;
            group.textureId = entry.first;
            captured = sub->capture(group.mesh);
            if (captured)
                out.push_back(std::move(group));
        }

        if (hadVertices && !captured)
            success = false;
    }
    return success;
}

void Tessellator::reset()
{
#if defined(DSI_PLATFORM)
	// One big batch (a GUI screen, a long text) grew the raw buffer to its
	// size for the rest of the session (128 KB in log aab24df7). Every 600
	// batches, a buffer four times larger than the biggest of them shrinks.
	{
		static int_t s_peakInts = 0;
		static int_t s_batches = 0;
		if (rawBufferIndex > s_peakInts)
			s_peakInts = rawBufferIndex;
#if defined(DSI_NTR_BUILD)
		// Plain DS: back to the 12 KB start size sooner (a GUI gradient left it at 32 KB
		// for the rest of the session, log 8b287ddc).
		constexpr int_t kShrinkBatches = 120;
		constexpr int_t kShrinkFloor = PLATFORM_TESSELLATOR_BUFFER_INTS;
#else
		constexpr int_t kShrinkBatches = 600;
		constexpr int_t kShrinkFloor = 8192;
#endif
		if (++s_batches >= kShrinkBatches)
		{
			if (bufferSize > kShrinkFloor && s_peakInts * 4 < bufferSize && !isDrawing)
			{
				int_t newSize = kShrinkFloor;
				while (newSize < s_peakInts * 2)
					newSize *= 2;
				delete[] rawBuffer;
				rawBuffer = new int_t[newSize];
				bufferSize = newSize;
			}
			s_peakInts = 0;
			s_batches = 0;
		}
	}
#endif
	vertexCount = 0;
	rawBufferIndex = 0;
	addedVertices = 0;
}

void Tessellator::startDrawingQuads()
{
	startDrawing(7);
}

void Tessellator::startDrawing(int i)
{
    if (this == &instance)
    {
        for (auto &entry : subTessellators)
            if (entry.second != nullptr && entry.second->isDrawing)
                entry.second->cancelDrawing();
    }
	if (isDrawing)
	{
		throw std::runtime_error("Already tesselating!");
	}
	else
	{
		isDrawing = true;
		reset();
		drawMode = i;
		hasNormals = false;
		hasColor = false;
		hasTexture = false;
		hasBrightness = false;
		isColorDisabled = false;
	}
}

void Tessellator::setTextureUV(tess_coord_t d, tess_coord_t d1)
{
	hasTexture = true;
	textureU = d;
	textureV = d1;
}

void Tessellator::setBrightness(int value)
{
	hasBrightness = true;
	brightness = value;
}

#if PLATFORM_PC_LEGACY
int_t Tessellator::packOpaqueColorLegacy(int_t red, int_t green, int_t blue)
{
	red = std::max<int_t>(0, std::min<int_t>(255, red));
	green = std::max<int_t>(0, std::min<int_t>(255, green));
	blue = std::max<int_t>(0, std::min<int_t>(255, blue));
	const uint_t redBits = static_cast<uint_t>(red);
	const uint_t greenBits = static_cast<uint_t>(green);
	const uint_t blueBits = static_cast<uint_t>(blue);
	if (isLittleEndian())
		return JavaArithmetic::intFromBits(0xff000000u | (blueBits << 16) | (greenBits << 8) | redBits);
	return JavaArithmetic::intFromBits((redBits << 24) | (greenBits << 16) | (blueBits << 8) | 0xffu);
}

bool Tessellator::setPackedFaceStateLegacy(int_t packedColor, int_t packedBrightness)
{
	if (isColorDisabled)
		return false;
	hasColor = true;
	hasBrightness = true;
	color = packedColor;
	brightness = packedBrightness;
	return true;
}
#endif

#if defined(DSI_PLATFORM)
namespace
{
// (int)(f * 255.0f) clamped to 0..255 (what setColorRGBA() keeps of it), in
// integers: the float product rounded to nearest-even then truncated, as the
// soft-float __aeabi_fmul + __aeabi_f2iz pair does (~150 instructions a
// channel on the FPU-less ARM9; the per-block path sets a colour per face,
// 8% of a village section's build in the lab). Checked equal to the float
// expression for all 2^32 inputs.
inline int dsiFloatTimes255Clamped(float f)
{
	std::uint32_t b;
	std::memcpy(&b, &f, sizeof(b));
	if (b & 0x80000000u)
		return 0; // negative or -0
	const std::uint32_t e = b >> 23;
	if (e == 0)
		return 0; // zero or denormal: below 1
	if (e >= 135)
		return (e == 255 && (b & 0x7fffffu)) ? 0 : 255; // 256 and up, inf; NaN converts to 0
	std::uint32_t p = ((b & 0x7fffffu) | 0x800000u) * 255u; // exact in 32 bits
	int s = (32 - __builtin_clz(p)) - 24;
	if (s > 0)
	{
		std::uint32_t r = p >> s;
		const std::uint32_t rem = p & ((1u << s) - 1u), half = 1u << (s - 1);
		if (rem > half || (rem == half && (r & 1u)))
			++r;
		p = r;
	}
	else
		s = 0;
	const int sh = s + static_cast<int>(e) - 150;
	if (sh >= 0)
		return sh > 8 ? 255 : ((p << sh) > 255u ? 255 : static_cast<int>(p << sh));
	if (sh <= -32)
		return 0;
	const std::uint32_t v = p >> (-sh);
	return v > 255u ? 255 : static_cast<int>(v);
}
}

void Tessellator::setColorOpaque_F(float f, float f1, float f2)
{
	setColorOpaque(dsiFloatTimes255Clamped(f), dsiFloatTimes255Clamped(f1), dsiFloatTimes255Clamped(f2));
}

void Tessellator::setColorRGBA_F(float f, float f1, float f2, float f3)
{
	setColorRGBA(dsiFloatTimes255Clamped(f), dsiFloatTimes255Clamped(f1), dsiFloatTimes255Clamped(f2),
		dsiFloatTimes255Clamped(f3));
}
#else
void Tessellator::setColorOpaque_F(float f, float f1, float f2)
{
	setColorOpaque((int)(f * 255.0f), (int)(f1 * 255.0f), (int)(f2 * 255.0f));
}

void Tessellator::setColorRGBA_F(float f, float f1, float f2, float f3)
{
	setColorRGBA((int)(f * 255.0f), (int)(f1 * 255.0f), (int)(f2 * 255.0f), (int)(f3 * 255.0f));
}
#endif

void Tessellator::setColorOpaque(int i, int j, int k)
{
	setColorRGBA(i, j, k, 255);
}

void Tessellator::setColorRGBA(int i, int j, int k, int l)
{
	if (isColorDisabled)
	{
		return;
	}
	if (i > 255)
	{
		i = 255;
	}
	if (j > 255)
	{
		j = 255;
	}
	if (k > 255)
	{
		k = 255;
	}
	if (l > 255)
	{
		l = 255;
	}
	if (i < 0)
	{
		i = 0;
	}
	if (j < 0)
	{
		j = 0;
	}
	if (k < 0)
	{
		k = 0;
	}
	if (l < 0)
	{
		l = 0;
	}
	hasColor = true;
	const uint_t red = static_cast<uint_t>(i);
	const uint_t green = static_cast<uint_t>(j);
	const uint_t blue = static_cast<uint_t>(k);
	const uint_t alpha = static_cast<uint_t>(l);
	if (isLittleEndian())
	{
		color = JavaArithmetic::intFromBits((static_cast<uint_t>(alpha) << 24) | (static_cast<uint_t>(blue) << 16) | (static_cast<uint_t>(green) << 8) | static_cast<uint_t>(red));
	}
	else
	{
		color = JavaArithmetic::intFromBits((static_cast<uint_t>(red) << 24) | (static_cast<uint_t>(green) << 16) | (static_cast<uint_t>(blue) << 8) | static_cast<uint_t>(alpha));
	}
}

void Tessellator::addVertexWithUV(tess_coord_t d, tess_coord_t d1, tess_coord_t d2, tess_coord_t d3, tess_coord_t d4)
{
	setTextureUV(d3, d4);
	addVertex(d, d1, d2);
}

#if defined(DSI_PLATFORM)
namespace
{
struct DsiFastVertexF { float x, y, z, u, v; };

// The six axis-aligned face layouts shared by every fast terrain emitter
// (addAxisAlignedUnitFaceWithPackedUVFast()'s switch below is the same tuple
// for tuple): RenderBlocks' winding, U mirrored on faces 2 and 5.
bool dsiFastFaceLayout(int_t side, float x0, float x1, float y0, float y1, float z0, float z1,
	float u0, float u1, float v0, float v1, DsiFastVertexF verts[4])
{
	switch (side)
	{
	case 0:
		verts[0] = {x0, y0, z1, u0, v1}; verts[1] = {x0, y0, z0, u0, v0};
		verts[2] = {x1, y0, z0, u1, v0}; verts[3] = {x1, y0, z1, u1, v1};
		return true;
	case 1:
		verts[0] = {x1, y1, z1, u1, v1}; verts[1] = {x1, y1, z0, u1, v0};
		verts[2] = {x0, y1, z0, u0, v0}; verts[3] = {x0, y1, z1, u0, v1};
		return true;
	case 2:
		verts[0] = {x0, y1, z0, u1, v0}; verts[1] = {x1, y1, z0, u0, v0};
		verts[2] = {x1, y0, z0, u0, v1}; verts[3] = {x0, y0, z0, u1, v1};
		return true;
	case 3:
		verts[0] = {x0, y1, z1, u0, v0}; verts[1] = {x0, y0, z1, u0, v1};
		verts[2] = {x1, y0, z1, u1, v1}; verts[3] = {x1, y1, z1, u1, v0};
		return true;
	case 4:
		verts[0] = {x0, y1, z1, u1, v0}; verts[1] = {x0, y1, z0, u0, v0};
		verts[2] = {x0, y0, z0, u0, v1}; verts[3] = {x0, y0, z1, u1, v1};
		return true;
	case 5:
		verts[0] = {x1, y0, z1, u0, v1}; verts[1] = {x1, y0, z0, u1, v1};
		verts[2] = {x1, y1, z0, u1, v0}; verts[3] = {x1, y1, z1, u0, v0};
		return true;
	default:
		return false;
	}
}
}

bool Tessellator::tryAddAxisAlignedFaceFastPreconverted(int_t side,
	float x0, float x1, float y0, float y1, float z0, float z1,
	float u0, float u1, float v0, float v1)
{
	// Same eligibility and the same six-case vertex layout as
	// addAxisAlignedUnitFaceWithPackedUVFast()'s switch below -- this
	// function exists purely to let that layout's output land in v16/t16
	// form instead of float bits, so any divergence between the two would
	// show up as a texture seam or flipped face only on whichever faces
	// happen to take this path. convertQuadsToTriangles is always false on
	// every DSi build (PLATFORM_TESSELLATOR_CONVERT_QUADS, PlatformGameTuning.h)
	// -- bailing instead of handling that split here is simpler than
	// carrying dead code for a case this platform cannot reach.
	if (!dsiTerrainFastEmit || !isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5 || convertQuadsToTriangles)
		return false;

	DsiFastVertexF verts[4];
	if (!dsiFastFaceLayout(side, x0, x1, y0, y1, z0, z1, u0, u1, v0, v1, verts))
		return false;

	const int terrainTextureId = ConnectedTextures::peekTerrainTextureId();
	std::int32_t posV16[4][3];
	std::int32_t uvT16[4][2];
	for (int i = 0; i < 4; ++i)
	{
		if (!dsiPackFastTerrainVertex(terrainTextureId, verts[i].x, verts[i].y, verts[i].z,
				verts[i].u, verts[i].v, posV16[i], uvT16[i]))
			return false; // terrain texture not resident yet -- caller falls back to float
	}

	std::int32_t *dst = appendFastQuadWords();
	for (int i = 0; i < 4; ++i)
	{
		writeFastTerrainVertex(dst, posV16[i][0], posV16[i][1], posV16[i][2],
			uvT16[i][0], uvT16[i][1], color, brightness);
		dst[6] = 0; // no tile tag (the buffer is not zero-filled when it grows)
		dst += 8;
	}
	addedVertices += 4;
	fastPreconvertedVertexCount += 4;
	return true;
}

std::int32_t Tessellator::packOpaqueColorWord(int_t red, int_t green, int_t blue)
{
	const uint_t r = static_cast<uint_t>(red < 0 ? 0 : red > 255 ? 255 : red);
	const uint_t g = static_cast<uint_t>(green < 0 ? 0 : green > 255 ? 255 : green);
	const uint_t b = static_cast<uint_t>(blue < 0 ? 0 : blue > 255 ? 255 : blue);
	if (isLittleEndian())
		return JavaArithmetic::intFromBits(0xff000000u | (b << 16) | (g << 8) | r);
	return JavaArithmetic::intFromBits((r << 24) | (g << 16) | (b << 8) | 0xffu);
}

// The translation, in sixteenths, re-derived only when the float offsets
// change (once per section build).
bool Tessellator::dsiRefreshSixteenthsOffset()
{
	const float offsets[3] = {(float)xOffset, (float)yOffset, (float)zOffset};
	std::uint32_t offsetBits[3];
	std::memcpy(offsetBits, offsets, sizeof(offsetBits));
	if (offsetBits[0] != dsiSixteenthsOffsetBits[0] || offsetBits[1] != dsiSixteenthsOffsetBits[1] ||
		offsetBits[2] != dsiSixteenthsOffsetBits[2])
	{
		dsiSixteenthsOffsetExact = true;
		for (int axis = 0; axis < 3; ++axis)
		{
			dsiSixteenthsOffsetBits[axis] = offsetBits[axis];
			const float scaled = offsets[axis] * 16.0f;
			if (!(scaled > -4194304.0f && scaled < 4194304.0f)) // |.| < 2^22
			{
				dsiSixteenthsOffsetExact = false;
				continue;
			}
			dsiSixteenthsOffset[axis] = (int_t)scaled;
			if ((float)dsiSixteenthsOffset[axis] != scaled)
				dsiSixteenthsOffsetExact = false;
		}
	}
	return dsiSixteenthsOffsetExact;
}

bool Tessellator::addTwoSidedQuadPairDsi(const std::int32_t a[4][5], const std::int32_t b[4][5])
{
	const std::int32_t (*quads[2])[5] = {a, b};
	return addTwoSidedQuadsDsi(quads, 2);
}

bool Tessellator::addTwoSidedQuadsDsi(const std::int32_t (*const *quads)[5], int count)
{
	if (!dsiTerrainFastEmit || dsiFastCompileTarget == nullptr || !dsiFastCompileCullable || !isDrawing ||
		drawMode != 7 || hasNormals || !hasColor || !hasBrightness || convertQuadsToTriangles)
		return false;
	if (!dsiRefreshSixteenthsOffset())
		return false;
	for (int q = 0; q < count; ++q)
		for (int k = 0; k < 4; ++k)
			for (int axis = 0; axis < 3; ++axis)
			{
				const std::int32_t v = quads[q][k][axis];
				if (v <= -(1 << 22) || v >= (1 << 22))
					return false;
				const std::int32_t w = v + dsiSixteenthsOffset[axis];
				if (w < -32768 || w > 32767)
					return false;
			}
	for (int q = 0; q < count; ++q)
	{
		std::int32_t *dst = appendFastQuadWords();
		for (int k = 0; k < 4; ++k)
		{
			const std::int32_t *c = quads[q][k];
			writeFastTerrainVertex(dst, c[0] + dsiSixteenthsOffset[0], c[1] + dsiSixteenthsOffset[1],
				c[2] + dsiSixteenthsOffset[2], c[3], c[4], color, brightness);
			dst[6] = (int_t)kDsiTwoSidedQuadTag;
			dst += 8;
		}
	}
	addedVertices += 4 * count;
	fastPreconvertedVertexCount += 4 * count;
	hasTexture = true;
	return true;
}

PLATFORM_NTR_HOT_CODE bool Tessellator::addAxisAlignedFaceSixteenthsDsi(int_t side, int_t x, int_t y, int_t z, int_t width, int_t height,
	std::int32_t u0, std::int32_t u1, std::int32_t v0, std::int32_t v1, std::uint32_t tileTag,
	const std::int32_t *cornerColors, const std::int32_t *cornerBrightness)
{
	// tryAddAxisAlignedFaceFastPreconverted()'s eligibility, plus the positive
	// extent addAxisAlignedFaceWithUVFast() asks for.
	if (!dsiTerrainFastEmit || !isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5 || convertQuadsToTriangles || width <= 0 || height <= 0)
		return false;

	if (!dsiRefreshSixteenthsOffset())
		return false;

	// Same extents addAxisAlignedFaceWithUVFast() derives from width/height.
	constexpr int_t kLimit = 1 << 22;
	if (x <= -kLimit || x >= kLimit || y <= -kLimit || y >= kLimit || z <= -kLimit || z >= kLimit ||
		width >= kLimit || height >= kLimit)
		return false;
	const int_t x0 = x + dsiSixteenthsOffset[0];
	const int_t y0 = y + dsiSixteenthsOffset[1];
	const int_t z0 = z + dsiSixteenthsOffset[2];
	const int_t x1 = x0 + (side <= 3 ? width : 16);
	const int_t y1 = y0 + (side >= 2 ? height : 16);
	const int_t z1 = z0 + (side <= 1 ? height : (side >= 4 ? width : 16));
	// v16 is 16-bit: outside that the float path's narrowing is not one this
	// has to match.
	auto inV16 = [](int_t value) { return value >= -32768 && value <= 32767; };
	if (!inV16(x0) || !inV16(x1) || !inV16(y0) || !inV16(y1) || !inV16(z0) || !inV16(z1))
		return false;

	// Straight to GX records when the chunk builder is compiling as it goes:
	// the 32 words below would only be read back once by the batch compile.
	// Whatever is still waiting in the batch goes first, so the records keep
	// the order the faces were emitted in (pass 1 draws in that order).
#if !defined(DSI_NO_DIRECT_EMIT)
	if (dsiFastCompileTarget != nullptr && (tileTag == 0 || dsiFastCompileTarget->dsiPrecompiled))
	{
		if (fastPreconvertedVertexCount > 0)
			drainFastToTarget();
		RenderCapturedMesh &acc = *dsiFastCompileTarget;
		if (!acc.dsiPrecompiled)
			dsiFastCompileBegin(acc, dsiFastCompileCullable, dsiFastCompileExpected);
		// A tiled face goes straight to its record only when it continues its
		// cell's tile part (no texture switch); otherwise the batch below.
		if (tileTag != 0 && !dsiFastCompileDirectTiledReady(acc, side, x0, x1, y0, y1, z0, z1, tileTag))
			goto batch;
		DsiDirectQuad q;
		q.side = side;
		q.x0 = x0; q.x1 = x1; q.y0 = y0; q.y1 = y1; q.z0 = z0; q.z1 = z1;
		q.u0 = u0; q.u1 = u1; q.v0 = v0; q.v1 = v1;
		q.color = color;
		q.brightness = brightness;
		q.colors = cornerColors;
		q.brights = cornerBrightness;
		q.tileTag = tileTag;
		dsiFastCompileDirect(acc, q);
		*dsiFastCompileCount += 4;
		addedVertices += 4;
		hasTexture = true;
		return true;
	}
batch:
#endif

	// dsiFastFaceLayout()'s six layouts, on the integer corners.
	struct Corner { std::int32_t x, y, z, u, v; };
	Corner c[4];
	switch (side)
	{
	case 0:
		c[0] = {x0, y0, z1, u0, v1}; c[1] = {x0, y0, z0, u0, v0};
		c[2] = {x1, y0, z0, u1, v0}; c[3] = {x1, y0, z1, u1, v1};
		break;
	case 1:
		c[0] = {x1, y1, z1, u1, v1}; c[1] = {x1, y1, z0, u1, v0};
		c[2] = {x0, y1, z0, u0, v0}; c[3] = {x0, y1, z1, u0, v1};
		break;
	case 2:
		c[0] = {x0, y1, z0, u1, v0}; c[1] = {x1, y1, z0, u0, v0};
		c[2] = {x1, y0, z0, u0, v1}; c[3] = {x0, y0, z0, u1, v1};
		break;
	case 3:
		c[0] = {x0, y1, z1, u0, v0}; c[1] = {x0, y0, z1, u0, v1};
		c[2] = {x1, y0, z1, u1, v1}; c[3] = {x1, y1, z1, u1, v0};
		break;
	case 4:
		c[0] = {x0, y1, z1, u1, v0}; c[1] = {x0, y1, z0, u0, v0};
		c[2] = {x0, y0, z0, u0, v1}; c[3] = {x0, y0, z1, u1, v1};
		break;
	default:
		c[0] = {x1, y0, z1, u0, v1}; c[1] = {x1, y0, z0, u1, v1};
		c[2] = {x1, y1, z0, u1, v0}; c[3] = {x1, y1, z1, u0, v0};
		break;
	}

	std::int32_t *dst = appendFastQuadWords();
	for (int i = 0; i < 4; ++i)
	{
		writeFastTerrainVertex(dst, c[i].x, c[i].y, c[i].z, c[i].u, c[i].v,
			cornerColors != nullptr ? cornerColors[i] : color,
			cornerBrightness != nullptr ? cornerBrightness[i] : brightness);
		dst[6] = (int_t)tileTag; // 0 = no tile (the buffer is not zero-filled when it grows)
		dst += 8;
	}
	addedVertices += 4;
	fastPreconvertedVertexCount += 4;
	hasTexture = true;
	return true;
}

bool Tessellator::addAxisAlignedFaceTiledSixteenthsDsi(int_t side, int_t x, int_t y, int_t z,
	int_t width, int_t height, int_t tile, const std::int32_t *cornerColors)
{
	if (!dsiTerrainFastEmit || !isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5 || convertQuadsToTriangles || width <= 0 || height <= 0)
		return false;
	std::uint32_t tag = 0;
	int texels = 0;
	if (!dsiTiledTerrainTag(ConnectedTextures::peekTerrainTextureId(), (int)tile, tag, texels))
		return false;
	// addAxisAlignedFaceTiledDsi()'s UVs: 0..width tiles across, 0..height
	// down, in t16 (16 per texel) of a tile texels wide -- width/16 tiles is
	// width * texels t16 exactly.
	const std::int32_t u1 = width * texels;
	const std::int32_t v1 = height * texels;
	if (u1 > 32767 || v1 > 32767)
		return false;
	return addAxisAlignedFaceSixteenthsDsi(side, x, y, z, width, height, 0, u1, 0, v1, tag, cornerColors);
}

bool Tessellator::addAxisAlignedFaceTiledDsi(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	tess_coord_t width, tess_coord_t height, int_t tile)
{
	if (!dsiTerrainFastEmit || !isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5 || convertQuadsToTriangles ||
		width <= (tess_coord_t)0.0f || height <= (tess_coord_t)0.0f)
		return false;

	// Same extents addAxisAlignedFaceWithUVFast() derives from width/height.
	const tess_coord_t x1 = x + ((side <= 3) ? width : (tess_coord_t)1.0f);
	const tess_coord_t y1 = y + ((side >= 2) ? height : (tess_coord_t)1.0f);
	tess_coord_t z1 = z + (tess_coord_t)1.0f;
	if (side <= 1)
		z1 = z + height;
	else if (side >= 4)
		z1 = z + width;

	// U spans the face's width and V its height in every layout, so 0..width
	// x 0..height tiles repeats the tile once per block, mirrored exactly as
	// the single-block face is.
	DsiFastVertexF verts[4];
	if (!dsiFastFaceLayout(side,
			(float)(x + xOffset), (float)(x1 + xOffset),
			(float)(y + yOffset), (float)(y1 + yOffset),
			(float)(z + zOffset), (float)(z1 + zOffset),
			0.0f, (float)width, 0.0f, (float)height, verts))
		return false;

	const int terrainTextureId = ConnectedTextures::peekTerrainTextureId();
	std::int32_t posV16[4][3];
	std::int32_t uvT16[4][2];
	std::uint32_t tag = 0;
	for (int i = 0; i < 4; ++i)
	{
		if (!dsiPackTiledTerrainVertex(terrainTextureId, (int)tile, verts[i].x, verts[i].y, verts[i].z,
				verts[i].u, verts[i].v, posV16[i], uvT16[i], tag))
			return false;
	}

	std::int32_t *dst = appendFastQuadWords();
	for (int i = 0; i < 4; ++i)
	{
		writeFastTerrainVertex(dst, posV16[i][0], posV16[i][1], posV16[i][2],
			uvT16[i][0], uvT16[i][1], color, brightness);
		dst[6] = (int_t)tag;
		dst += 8;
	}
	addedVertices += 4;
	fastPreconvertedVertexCount += 4;
	hasTexture = true;
	return true;
}
#endif

#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
bool Tessellator::addAxisAlignedFaceWithUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	tess_coord_t width, tess_coord_t height,
	tess_coord_t u0, tess_coord_t u1, tess_coord_t v0, tess_coord_t v1)
{
	if (!isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5 || width <= (tess_coord_t)0.0f || height <= (tess_coord_t)0.0f)
		return false;

	const tess_coord_t x1 = x + ((side <= 3) ? width : (tess_coord_t)1.0f);
	const tess_coord_t y1 = y + ((side >= 2) ? height : (tess_coord_t)1.0f);
	tess_coord_t z1 = z + (tess_coord_t)1.0f;
	if (side <= 1)
		z1 = z + height;
	else if (side >= 4)
		z1 = z + width;

#if defined(DSI_PLATFORM)
	if (tryAddAxisAlignedFaceFastPreconverted(side,
			(float)(x + xOffset), (float)(x1 + xOffset),
			(float)(y + yOffset), (float)(y1 + yOffset),
			(float)(z + zOffset), (float)(z1 + zOffset),
			(float)u0, (float)u1, (float)v0, (float)v1))
	{
		hasTexture = true;
		return true;
	}
#endif

	const bool expandQuads = convertQuadsToTriangles;
	ensureRawBufferCapacity(expandQuads ? 48 : 32);
	hasTexture = true;

	const int_t x0Bits = floatToRawIntBits((float)(x + xOffset));
	const int_t x1Bits = floatToRawIntBits((float)(x1 + xOffset));
	const int_t y0Bits = floatToRawIntBits((float)(y + yOffset));
	const int_t y1Bits = floatToRawIntBits((float)(y1 + yOffset));
	const int_t z0Bits = floatToRawIntBits((float)(z + zOffset));
	const int_t z1Bits = floatToRawIntBits((float)(z1 + zOffset));
	const int_t u0Bits = floatToRawIntBits((float)u0);
	const int_t u1Bits = floatToRawIntBits((float)u1);
	const int_t v0Bits = floatToRawIntBits((float)v0);
	const int_t v1Bits = floatToRawIntBits((float)v1);

	struct FastVertex
	{
		int_t x;
		int_t y;
		int_t z;
		int_t u;
		int_t v;
	};

	int_t *dst = rawBuffer + rawBufferIndex;
	auto writeVertex = [&](const FastVertex &vertex)
	{
		writeFastTerrainVertex(dst, vertex.x, vertex.y, vertex.z, vertex.u, vertex.v, color, brightness);
		dst += 8;
	};
	auto writeQuad = [&](const FastVertex &a, const FastVertex &b, const FastVertex &c, const FastVertex &d)
	{
		writeVertex(a);
		writeVertex(b);
		writeVertex(c);
		if (expandQuads)
		{
			writeVertex(a);
			writeVertex(c);
		}
		writeVertex(d);
	};

	switch (side)
	{
	case 0:
		writeQuad({x0Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z0Bits, u0Bits, v0Bits},
			{x1Bits, y0Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y0Bits, z1Bits, u1Bits, v1Bits});
		break;
	case 1:
		writeQuad({x1Bits, y1Bits, z1Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x0Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x0Bits, y1Bits, z1Bits, u0Bits, v1Bits});
		break;
	case 2:
		writeQuad({x0Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x1Bits, y0Bits, z0Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z0Bits, u1Bits, v1Bits});
		break;
	case 3:
		writeQuad({x0Bits, y1Bits, z1Bits, u0Bits, v0Bits},
			{x0Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x1Bits, y0Bits, z1Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z1Bits, u1Bits, v0Bits});
		break;
	case 4:
		writeQuad({x0Bits, y1Bits, z1Bits, u1Bits, v0Bits},
			{x0Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x0Bits, y0Bits, z0Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z1Bits, u1Bits, v1Bits});
		break;
	case 5:
		writeQuad({x1Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x1Bits, y0Bits, z0Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y1Bits, z1Bits, u0Bits, v0Bits});
		break;
	default:
		return false;
	}

	addedVertices += 4;
	vertexCount += expandQuads ? 6 : 4;
	rawBufferIndex += expandQuads ? 48 : 32;
	return true;
}

bool Tessellator::addAxisAlignedUnitFaceWithUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	tess_coord_t u0, tess_coord_t u1, tess_coord_t v0, tess_coord_t v1)
{
#if defined(DSI_PLATFORM)
	if (tryAddAxisAlignedFaceFastPreconverted(side,
			(float)(x + xOffset), (float)(x + (tess_coord_t)1.0f + xOffset),
			(float)(y + yOffset), (float)(y + (tess_coord_t)1.0f + yOffset),
			(float)(z + zOffset), (float)(z + (tess_coord_t)1.0f + zOffset),
			(float)u0, (float)u1, (float)v0, (float)v1))
	{
		hasTexture = true;
		return true;
	}
#endif
	return addAxisAlignedUnitFaceWithPackedUVFast(side, x, y, z,
		floatToRawIntBits((float)u0), floatToRawIntBits((float)u1),
		floatToRawIntBits((float)v0), floatToRawIntBits((float)v1));
}

bool Tessellator::addAxisAlignedUnitFaceWithPackedUVFast(int_t side, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	int_t u0Bits, int_t u1Bits, int_t v0Bits, int_t v1Bits)
{
	// This path writes the exact physical layout produced by four generic quad
	// vertices. Other primitive/state combinations stay on the generic writer.
	if (!isDrawing || drawMode != 7 || hasNormals || !hasColor || !hasBrightness ||
		side < 0 || side > 5)
		return false;

	const bool expandQuads = convertQuadsToTriangles;
	ensureRawBufferCapacity(expandQuads ? 48 : 32);
	hasTexture = true;

	const int_t x0Bits = floatToRawIntBits((float)(x + xOffset));
	const int_t x1Bits = floatToRawIntBits((float)(x + (tess_coord_t)1.0f + xOffset));
	const int_t y0Bits = floatToRawIntBits((float)(y + yOffset));
	const int_t y1Bits = floatToRawIntBits((float)(y + (tess_coord_t)1.0f + yOffset));
	const int_t z0Bits = floatToRawIntBits((float)(z + zOffset));
	const int_t z1Bits = floatToRawIntBits((float)(z + (tess_coord_t)1.0f + zOffset));

	struct FastVertex
	{
		int_t x;
		int_t y;
		int_t z;
		int_t u;
		int_t v;
	};

	int_t *dst = rawBuffer + rawBufferIndex;
	auto writeVertex = [&](const FastVertex &vertex)
	{
		writeFastTerrainVertex(dst, vertex.x, vertex.y, vertex.z, vertex.u, vertex.v, color, brightness);
		dst += 8;
	};
	auto writeQuad = [&](const FastVertex &a, const FastVertex &b, const FastVertex &c, const FastVertex &d)
	{
		writeVertex(a);
		writeVertex(b);
		writeVertex(c);
		if (expandQuads)
		{
			writeVertex(a);
			writeVertex(c);
		}
		writeVertex(d);
	};

	switch (side)
	{
	case 0:
		writeQuad(
			{x0Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z0Bits, u0Bits, v0Bits},
			{x1Bits, y0Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y0Bits, z1Bits, u1Bits, v1Bits});
		break;
	case 1:
		writeQuad(
			{x1Bits, y1Bits, z1Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x0Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x0Bits, y1Bits, z1Bits, u0Bits, v1Bits});
		break;
	case 2:
		writeQuad(
			{x0Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x1Bits, y0Bits, z0Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z0Bits, u1Bits, v1Bits});
		break;
	case 3:
		writeQuad(
			{x0Bits, y1Bits, z1Bits, u0Bits, v0Bits},
			{x0Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x1Bits, y0Bits, z1Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z1Bits, u1Bits, v0Bits});
		break;
	case 4:
		writeQuad(
			{x0Bits, y1Bits, z1Bits, u1Bits, v0Bits},
			{x0Bits, y1Bits, z0Bits, u0Bits, v0Bits},
			{x0Bits, y0Bits, z0Bits, u0Bits, v1Bits},
			{x0Bits, y0Bits, z1Bits, u1Bits, v1Bits});
		break;
	case 5:
		writeQuad(
			{x1Bits, y0Bits, z1Bits, u0Bits, v1Bits},
			{x1Bits, y0Bits, z0Bits, u1Bits, v1Bits},
			{x1Bits, y1Bits, z0Bits, u1Bits, v0Bits},
			{x1Bits, y1Bits, z1Bits, u0Bits, v0Bits});
		break;
	default:
		return false;
	}

	addedVertices += 4;
	vertexCount += expandQuads ? 6 : 4;
	rawBufferIndex += expandQuads ? 48 : 32;
	return true;
}

#endif

void Tessellator::addVertex(tess_coord_t d, tess_coord_t d1, tess_coord_t d2)
{
	// addedVertices only ever starts at 0 (constructor/reset) and is incremented
	// (++ or += 4), never negative, so % 4 is exactly & 3 -- no ARM9 HW divide,
	// same class as the other non-negative power-of-two div/mod fixes this
	// session (MathHelper/Chunk/FontRenderer/RenderItem/particle FX indices).
	// This is the hottest of all of them: once per vertex of every face the
	// Tessellator ever emits.
	const bool expandsQuad = drawMode == 7 && convertQuadsToTriangles && ((addedVertices + 1) & 3) == 0;
	ensureRawBufferCapacity(expandsQuad ? 24 : 8);
	addedVertices++;
	if (drawMode == 7 && convertQuadsToTriangles && (addedVertices & 3) == 0)
	{
		for (int iter = 0; iter < 2; iter++)
		{
			int j = 8 * (3 - iter);
			if (hasTexture)
			{
				rawBuffer[rawBufferIndex + 3] = rawBuffer[(rawBufferIndex - j) + 3];
				rawBuffer[rawBufferIndex + 4] = rawBuffer[(rawBufferIndex - j) + 4];
			}
			if (hasColor)
			{
				rawBuffer[rawBufferIndex + 5] = rawBuffer[(rawBufferIndex - j) + 5];
			}
			if (hasBrightness)
			{
				rawBuffer[rawBufferIndex + 7] = rawBuffer[(rawBufferIndex - j) + 7];
			}
			rawBuffer[rawBufferIndex + 0] = rawBuffer[(rawBufferIndex - j) + 0];
			rawBuffer[rawBufferIndex + 1] = rawBuffer[(rawBufferIndex - j) + 1];
			rawBuffer[rawBufferIndex + 2] = rawBuffer[(rawBufferIndex - j) + 2];
			vertexCount++;
			rawBufferIndex += 8;
		}
	}
	if (hasTexture)
	{
		rawBuffer[rawBufferIndex + 3] = floatToRawIntBits((float)textureU);
		rawBuffer[rawBufferIndex + 4] = floatToRawIntBits((float)textureV);
	}
	if (hasColor)
	{
		rawBuffer[rawBufferIndex + 5] = color;
	}
	if (hasNormals)
	{
		rawBuffer[rawBufferIndex + 6] = normal;
	}
	if (hasBrightness)
	{
		rawBuffer[rawBufferIndex + 7] = brightness;
	}
	rawBuffer[rawBufferIndex + 0] = floatToRawIntBits((float)(d + xOffset));
	rawBuffer[rawBufferIndex + 1] = floatToRawIntBits((float)(d1 + yOffset));
	rawBuffer[rawBufferIndex + 2] = floatToRawIntBits((float)(d2 + zOffset));
	rawBufferIndex += 8;
	vertexCount++;
}

void Tessellator::setColorOpaque_I(int i)
{
	int j = i >> 16 & 0xFF;
	int k = i >> 8 & 0xFF;
	int l = i & 0xFF;
	setColorOpaque(j, k, l);
}

void Tessellator::setColorRGBA_I(int i, int j)
{
	int k = i >> 16 & 0xFF;
	int l = i >> 8 & 0xFF;
	int i1 = i & 0xFF;
	setColorRGBA(k, l, i1, j);
}

void Tessellator::disableColor()
{
	isColorDisabled = true;
}

void Tessellator::setNormal(float f, float f1, float f2)
{
	if (!isDrawing)
	{
		MC_LOG_WARN("render", "Tessellator::setNormal called outside begin/end");
	}
	hasNormals = true;
	// The & 0xFF masks are vanilla's (`byte0 & 0xff | (byte1 & 0xff) << 8 | ...`)
	// and were dropped in the port. byte_t is int8_t, so without them a negative
	// component sign-extends to 0xFFFFFFxx and ORs 0xFF over the other two lanes:
	// a negative X normal could sign-extend and overwrite the Y/Z lanes.
	// Unsigned so the big-endian branch below can shift into bit 31 without
	// signed overflow; Java's int is two's-complement wrap, C++'s is UB.
	uint_t byte0 = (uint_t)((int_t)(f * 127.0f) & 0xFF);
	uint_t byte1 = (uint_t)((int_t)(f1 * 127.0f) & 0xFF);
	uint_t byte2 = (uint_t)((int_t)(f2 * 127.0f) & 0xFF);
	// This int lands in slot 6 of the vertex and is consumed as three signed
	// bytes starting at that word's lowest address (normalOffset=24), so the
	// packing has to follow the target's byte order -- exactly the reason
	// setColorRGBA already branches on it.
	//
	//   little endian   byte 0 of the word is bits 0-7    -> x in the low byte
	//   big endian      byte 0 of the word is bits 24-31  -> x in the high byte
	//
	// Vanilla only ever emitted the little-endian form. On the Broadway that was
	// read back as (high byte, z, y): X was dropped, Y took Z's value and Z took
	// Y's. Every entity normal on the Wii was wrong before wiigx ever saw it,
	// which is why fixing the backend normal reader and normalization changed
	// nothing visible -- both were correct, and both operated on garbage.
	if (isLittleEndian())
	{
		normal = (int_t)(byte0 | byte1 << 8 | byte2 << 16);
	}
	else
	{
		normal = JavaArithmetic::intFromBits((static_cast<uint_t>(static_cast<ubyte_t>(byte0)) << 24) | (static_cast<uint_t>(static_cast<ubyte_t>(byte1)) << 16) | (static_cast<uint_t>(static_cast<ubyte_t>(byte2)) << 8));
	}
}

void Tessellator::setTranslation(double d, double d1, double d2)
{
	xOffset = (tess_coord_t)d;
	yOffset = (tess_coord_t)d1;
	zOffset = (tess_coord_t)d2;
}

void Tessellator::addTranslation(float f, float f1, float f2)
{
	xOffset += f;
	yOffset += f1;
	zOffset += f2;
}

void Tessellator::setTranslationD(double d, double d1, double d2)
{
	setTranslation(d, d1, d2);
}

void Tessellator::setTranslationF(float f, float f1, float f2)
{
	addTranslation(f, f1, f2);
}
