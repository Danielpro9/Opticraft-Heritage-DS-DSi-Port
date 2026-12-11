#ifdef DSI_PLATFORM

#include <cstring>
#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/WorldRenderer.h"

#include "java/Arithmetic.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/MathHelper.h"
#include "platform/PlatformTuning.h"
#include "dsi/render/DsiSectionOcclusion.h"
#include "dsi/render/DsiDepthOcclusion.h"
#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/ClippingHelperImpl.h"
#include <algorithm>
#include "dsi/tuning/DsiWorldTuning.h"

#include <array>
#include <cstdint>

// The perf log reads these whether or not depth occlusion is built in.
unsigned g_dsiDepthMemoHits = 0;
long g_dsiDepthTested = 0, g_dsiDepthHidden = 0, g_dsiDepthOccluders = 0, g_dsiDepthPixels = 0, g_dsiDepthFrames = 0;


// PS2's section-to-section visibility graph culling (Ps2SectionVisibility.cpp/
// Ps2SectionOcclusion.cpp, RenderGlobalPs2.cpp's updatePs2SectionVisibility()),
// ported to DSi. The per-SECTION flood-fill (which of a section's 6 faces
// connect to which others through open air) lives in DsiSectionVisibility.h/
// .cpp and is built once per section at publish time (WorldRendererDsi.cpp);
// this file is the per-FRAME piece: a BFS from the camera's own section,
// through only the open connections each section's own graph already found,
// to decide which sections are even reachable this frame. A section the BFS
// never reaches -- a cave sealed behind solid rock, the far side of a hill --
// is fully hidden and gets skipped from the draw list (RenderGlobal.cpp's
// cpuOccluded check) without ever costing a draw call, on top of whatever
// frustum culling already allowed through.
//
// DSI_CPU_SECTION_OCCLUSION (DsiWorldTuning.h) gates the whole feature.
// Unmeasured whether the flood-fill's own CPU cost (new per-build work, on
// top of an already-tight ~3ms/frame build budget on an FPU-less ARM9) nets
// positive here -- see that macro's own comment for the full account. This
// is the experiment, not a confirmed win yet, same status as Wii's alpha-
// test draw-order split.
namespace
{
    constexpr int kFaceCount = DsiSectionOcclusion::kFaceCount;

    struct SectionVisibilityFrameScratch
    {
        std::array<std::array<std::int16_t, kFaceCount>, DsiSectionOcclusion::kMaxSections> neighbours{};
        std::array<std::array<std::uint8_t, kFaceCount>, DsiSectionOcclusion::kMaxSections> visibleFaces{};
        std::array<bool, DsiSectionOcclusion::kMaxSections> visible{};
    };

    SectionVisibilityFrameScratch s_sectionVisibilityFrameScratch;
    // updateDsiSectionVisibility()'s inputs as of the last walk.
    unsigned s_layoutEpoch = 0, s_graphEpoch = 0;
    int s_cameraIndex = -1, s_total = -1;
    WorldRenderer **s_renderers = nullptr;
    constexpr int kOffsetX[kFaceCount] = {0, 0, 0, 0, -1, 1};
    constexpr int kOffsetY[kFaceCount] = {-1, 1, 0, 0, 0, 0};
    constexpr int kOffsetZ[kFaceCount] = {0, 0, -1, 1, 0, 0};

    // Own copy of the same small helper PS2's and PC-legacy's equivalent
    // files each already keep privately (Ps2SectionOcclusion's caller,
    // RenderGlobalPcLegacyVisibility.cpp) rather than sharing one -- same
    // established convention this codebase already follows for this exact
    // helper.
    int positiveModulo(int value, int modulus)
    {
        const int remainder = value % modulus;
        return remainder < 0 ? remainder + modulus : remainder;
    }
}

int_t RenderGlobal::dsiRendererIndexAtSection(int_t sectionX, int_t sectionY, int_t sectionZ) const
{
    if (worldRenderers == nullptr || renderChunksWide <= 0 || renderChunksTall <= 0 || renderChunksDeep <= 0)
        return -1;

    const int_t ySlot = sectionY - verticalStartSection;
    if (ySlot < 0 || ySlot >= renderChunksTall)
        return -1;

    const int_t xSlot = positiveModulo(sectionX, renderChunksWide);
    const int_t zSlot = positiveModulo(sectionZ, renderChunksDeep);
    const int_t index = (zSlot * renderChunksTall + ySlot) * renderChunksWide + xSlot;
    WorldRenderer *renderer = worldRenderers[index];
    if (renderer == nullptr ||
        JavaArithmetic::intShr(renderer->posX, 4) != sectionX ||
        JavaArithmetic::intShr(renderer->posY, 4) != sectionY ||
        JavaArithmetic::intShr(renderer->posZ, 4) != sectionZ)
    {
        return -1;
    }
    return index;
}

void RenderGlobal::updateDsiSectionVisibility(EntityLiving *viewer)
{
#if !DSI_CPU_SECTION_OCCLUSION
    (void)viewer;
    return;
#else
    if (worldRenderers == nullptr)
        return;

    const int_t total = renderChunksWide * renderChunksTall * renderChunksDeep;
    if (total <= 0)
        return;
    for (int_t i = 0; i < total; ++i)
    {
        if (worldRenderers[i] != nullptr)
            worldRenderers[i]->dsiDepthOccluded = false;
    }

    // The DSi renderer grid is tiny by construction (18 sections). If tuning
    // ever grows it past the fixed scratch capacity, fail open rather than
    // hiding terrain.
    if (total > DsiSectionOcclusion::kMaxSections || viewer == nullptr)
    {
        for (int_t i = 0; i < total; ++i)
        {
            if (worldRenderers[i] != nullptr)
                worldRenderers[i]->dsiCpuVisible = true;
        }
        s_cameraIndex = -1; // the flags no longer hold a walk's answer
        return;
    }

    const int_t cameraSectionX = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posX), 4);
    const int_t cameraSectionY = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posY), 4);
    const int_t cameraSectionZ = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posZ), 4);
    const int_t cameraIndex = dsiRendererIndexAtSection(cameraSectionX, cameraSectionY, cameraSectionZ);
    if (cameraIndex < 0)
    {
        for (int_t i = 0; i < total; ++i)
        {
            if (worldRenderers[i] != nullptr)
                worldRenderers[i]->dsiCpuVisible = true;
        }
        s_cameraIndex = -1; // the flags no longer hold a walk's answer
        return;
    }

    auto &neighbours = s_sectionVisibilityFrameScratch.neighbours;
    auto &visibleFaces = s_sectionVisibilityFrameScratch.visibleFaces;
    auto &visible = s_sectionVisibilityFrameScratch.visible;

    // The walk depends on the renderers' positions (the neighbour table), on
    // what each section published (its face connectivity) and on the camera's
    // section -- nothing else. While none of the three changed, last frame's
    // answer is this frame's, and every dsiCpuVisible still holds it: the
    // tables (6 neighbour lookups with modulo divisions per section) and the
    // walk itself are skipped. Most frames: the player turning or standing.
    if (s_renderers != worldRenderers || s_total != total || s_layoutEpoch != g_dsiSectionLayoutEpoch)
    {
        for (int_t i = 0; i < total; ++i)
        {
            neighbours[static_cast<std::size_t>(i)].fill(-1);
            WorldRenderer *renderer = worldRenderers[i];
            if (renderer == nullptr)
                continue;
            const int_t sectionX = JavaArithmetic::intShr(renderer->posX, 4);
            const int_t sectionY = JavaArithmetic::intShr(renderer->posY, 4);
            const int_t sectionZ = JavaArithmetic::intShr(renderer->posZ, 4);
            for (int face = 0; face < kFaceCount; ++face)
            {
                neighbours[static_cast<std::size_t>(i)][static_cast<std::size_t>(face)] =
                    static_cast<std::int16_t>(dsiRendererIndexAtSection(
                        sectionX + kOffsetX[face],
                        sectionY + kOffsetY[face],
                        sectionZ + kOffsetZ[face]));
            }
        }
        s_renderers = worldRenderers;
        s_total = total;
        s_layoutEpoch = g_dsiSectionLayoutEpoch;
        s_graphEpoch = g_dsiSectionGraphEpoch - 1; // the walk must run again
    }
    if (s_graphEpoch == g_dsiSectionGraphEpoch && s_cameraIndex == cameraIndex)
    {
#if DSI_DEPTH_OCCLUSION
        updateDsiDepthOcclusion(total);
#endif
        return;
    }
    for (int_t i = 0; i < total; ++i)
    {
        WorldRenderer *renderer = worldRenderers[i];
        for (int face = 0; face < kFaceCount; ++face)
            visibleFaces[static_cast<std::size_t>(i)][static_cast<std::size_t>(face)] =
                renderer != nullptr ? renderer->dsiVisibleFacesFrom(face) : DsiSectionOcclusion::kAllFaces;
    }

    DsiSectionOcclusion::compute(total, cameraIndex, neighbours.data(), visibleFaces.data(), visible.data());
    for (int_t i = 0; i < total; ++i)
    {
        if (worldRenderers[i] != nullptr)
            worldRenderers[i]->dsiCpuVisible = visible[static_cast<std::size_t>(i)];
    }
    s_graphEpoch = g_dsiSectionGraphEpoch;
    s_cameraIndex = cameraIndex;
#if DSI_DEPTH_OCCLUSION
    updateDsiDepthOcclusion(total);
#endif
#endif
}

#if DSI_DEPTH_OCCLUSION
// Totals since the last perf line (RenderAPI_DSI.cpp prints and clears them).

// The second, finer pass over what the BFS left (DsiDepthOcclusion.h):
// sections nearest first; each is tested against the occluders drawn so
// far, and if still visible draws its own occluders for those behind it.
void RenderGlobal::updateDsiDepthOcclusion(int_t total)
{
    // Only worth its CPU when the terrain in view is heavy (caves, mines,
    // mountains -- the frames that ran out of polygons): the quads drawn last
    // frame plus those it kept from being drawn. Switching it off or on never
    // changes the picture, only what is skipped.
    static int s_depthOnFrames = 0;
    static int s_depthSkippedQuads = 0;
    const int demand = g_dsiTerrainSentQuadsLastFrame + s_depthSkippedQuads;
    if (demand >= DSI_DEPTH_OCCLUSION_MIN_QUADS)
        s_depthOnFrames = 60;
    else if (s_depthOnFrames > 0)
        --s_depthOnFrames;
    s_depthSkippedQuads = 0;
    if (s_depthOnFrames == 0)
        return;
    // A pass that keeps hiding nothing (open ground: the log had hidden=0 in
    // every window) pays its rasterising on every frame the camera turns
    // (4-5 ms) for nothing: after 20 such passes in a row it rests for 120
    // frames, then tries again. Resting only draws what it would not have
    // skipped, the picture is the same.
    static int s_emptyPasses = 0, s_restFrames = 0;
    if (s_restFrames > 0)
    {
        --s_restFrames;
        return;
    }

    double eyeX, eyeY, eyeZ;
    if (!dsiGetTerrainViewerPosition(eyeX, eyeY, eyeZ))
        return;
    const ClippingHelper *clip = ClippingHelperImpl::current();
    if (clip == nullptr)
        return;

    static std::uint32_t order[DsiSectionOcclusion::kMaxSections];
    int count = 0;
    const int_t ex = MathHelper::floor_double(eyeX), ey = MathHelper::floor_double(eyeY), ez = MathHelper::floor_double(eyeZ);
    for (int_t i = 0; i < total && count < DsiSectionOcclusion::kMaxSections; ++i)
    {
        WorldRenderer *r = worldRenderers[i];
        if (r == nullptr || !r->dsiIsInitialized() || !r->isInFrustum || !r->dsiCpuVisible)
            continue;
        const int_t dx = r->posX + 8 - ex, dy = r->posY + 8 - ey, dz = r->posZ + 8 - ez;
        const std::uint32_t d = std::min<std::uint32_t>(static_cast<std::uint32_t>(dx * dx + dy * dy + dz * dz), 0x3FFFFFu);
        order[count++] = d << 9 | static_cast<std::uint32_t>(i);
    }
    std::sort(order, order + count);

    // The pass reads only the matrices, the eye, the sections in this order
    // (which also says which are in the frustum and left by the walk) and
    // what they published (g_dsiSectionGraphEpoch moves on every publish).
    // All the same as last frame's -- the player standing still, mining,
    // in a menu over the world -- gives the same answer: it is set again
    // instead of rasterising every occluder again (~370k instructions a
    // frame in an emulated cave scene).
    struct DepthMemo
    {
        bool valid = false;
        DsiDepthOcclusion::FrameKey key;
        unsigned graphEpoch, layoutEpoch;
        int count;
        std::uint32_t order[DsiSectionOcclusion::kMaxSections];
        std::uint32_t hidden[(DsiSectionOcclusion::kMaxSections + 31) / 32];
    };
    static DepthMemo memo;
    // Compared on the fixed-point transform the pass would set up, not on
    // the float matrices: everything it reads from them (DsiDepthOcclusion's
    // FrameKey), so an equal key is the same answer bit for bit. The floats
    // themselves differ on almost every frame while standing still (view
    // bobbing settling: changes of 1e-9 and less), which kept this memo at
    // 0 hits in the log of a cave with a torch (6-7 ms a frame).
    DsiDepthOcclusion::FrameKey key;
    const bool keyOk = DsiDepthOcclusion::computeFrameKey(clip->modelviewMatrix, clip->projectionMatrix,
        eyeX, eyeY, eyeZ, key);
    if (keyOk && memo.valid && memo.count == count && memo.key == key &&
        memo.graphEpoch == g_dsiSectionGraphEpoch && memo.layoutEpoch == g_dsiSectionLayoutEpoch &&
        std::memcmp(memo.order, order, sizeof(std::uint32_t) * static_cast<std::size_t>(count)) == 0)
    {
        for (int_t i = 0; i < total && i < DsiSectionOcclusion::kMaxSections; ++i)
        {
            if ((memo.hidden[i >> 5] >> (i & 31)) & 1u)
            {
                worldRenderers[i]->dsiDepthOccluded = true;
                s_depthSkippedQuads += worldRenderers[i]->dsiLiveQuadCount();
            }
        }
        ++g_dsiDepthFrames;
        ++g_dsiDepthMemoHits;
        return;
    }
    memo.valid = false;
    if (!DsiDepthOcclusion::beginFrame(clip->modelviewMatrix, clip->projectionMatrix, eyeX, eyeY, eyeZ))
        return;
    std::memset(memo.hidden, 0, sizeof(memo.hidden));

    int budget = DSI_DEPTH_OCCLUDERS_PER_FRAME;
    for (int n = 0; n < count; ++n)
    {
        WorldRenderer *r = worldRenderers[order[n] & 511u];
        const bool drawsMesh = !r->skipRenderPass(0) || !r->skipRenderPass(1);
        if (drawsMesh && !DsiDepthOcclusion::testBoxVisible(r->posX, r->posY, r->posZ,
                r->posX + 16, r->posY + 16, r->posZ + 16))
        {
            r->dsiDepthOccluded = true;
            s_depthSkippedQuads += r->dsiLiveQuadCount();
            memo.hidden[(order[n] & 511u) >> 5] |= 1u << ((order[n] & 511u) & 31u);
            continue;
        }
        if (r->dsiOccluderCount == 0 || budget <= 0 || r->dsiOccluderOriginX != r->posX ||
            r->dsiOccluderOriginY != r->posY || r->dsiOccluderOriginZ != r->posZ)
            continue;
        if (!drawsMesh && !DsiDepthOcclusion::testBoxVisible(r->posX, r->posY, r->posZ,
                r->posX + 16, r->posY + 16, r->posZ + 16))
            continue; // a buried section behind others: its boxes add nothing
        for (int b = 0; b < r->dsiOccluderCount && budget > 0; ++b, --budget)
        {
            const std::uint32_t box = r->dsiOccluders[b];
            const int x0 = r->posX + 2 * static_cast<int>(box & 7u);
            const int y0 = r->posY + 2 * static_cast<int>(box >> 3 & 7u);
            const int z0 = r->posZ + 2 * static_cast<int>(box >> 6 & 7u);
            DsiDepthOcclusion::drawOccluder(x0, y0, z0,
                x0 + 2 * static_cast<int>((box >> 9 & 7u) + 1u),
                y0 + 2 * static_cast<int>((box >> 12 & 7u) + 1u),
                z0 + 2 * static_cast<int>((box >> 15 & 7u) + 1u));
        }
    }
    memo.key = DsiDepthOcclusion::frameKey();
    memo.graphEpoch = g_dsiSectionGraphEpoch;
    memo.layoutEpoch = g_dsiSectionLayoutEpoch;
    memo.count = count;
    std::memcpy(memo.order, order, sizeof(std::uint32_t) * static_cast<std::size_t>(count));
    memo.valid = true;
    const DsiDepthOcclusion::Stats &st = DsiDepthOcclusion::stats();
    if (st.hidden == 0)
    {
        if (++s_emptyPasses >= 20)
        {
            s_emptyPasses = 0;
            s_restFrames = 120;
        }
    }
    else
        s_emptyPasses = 0;
    g_dsiDepthTested += st.tested;
    g_dsiDepthHidden += st.hidden;
    g_dsiDepthOccluders += st.occluders;
    g_dsiDepthPixels += st.pixels;
    ++g_dsiDepthFrames;
}
#endif

#endif // DSI_PLATFORM
