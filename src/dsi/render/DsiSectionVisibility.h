#pragma once

#include <array>
#include <cstdint>

// Per-section (16x16x16 block) open-air connectivity graph: which of a
// section's 6 faces can see which others without passing through solid
// (simpleOpaqueCube) terrain. Ported from PS2's Ps2SectionVisibility
// (src/ps2/render/Ps2SectionVisibility.h) -- the algorithm itself is pure
// integer/bitwise work (array indexing, shifts, a BFS queue), nothing
// PS2-specific, so this is the same flood-fill, just its own copy under
// dsi/ following this codebase's existing convention of each platform
// keeping its own copy of this kind of small utility rather than reaching
// across to another platform's directory (see DsiBlockRenderInfo.h vs
// Ps2BlockRenderInfo.h for the same precedent).
//
// Built once per section build, from dsiBuildOpaqueBits/dsiBuildOpaqueCount
// (WorldRenderer.h/.cpp's own comments on those fields explain how a DSi
// section's build loop populates them, including the one real difference
// from PS2's version: DSi's greedy-mesh phase and per-block loop are
// interleaved across multiple build calls rather than PS2's mutually
// exclusive early-return branches, so the opaque-bit check has to sit
// where it sees every cell regardless of which path ends up emitting that
// cell's geometry). Consumed by RenderGlobal::updateDsiSectionVisibility()'s
// per-frame BFS (DsiSectionOcclusion.h) to decide which sections the camera
// can actually reach through open air this frame.
class DsiSectionVisibility
{
public:
    static constexpr int kSectionSize = 16;
    static constexpr int kCellCount = kSectionSize * kSectionSize * kSectionSize;
    static constexpr int kWordCount = kCellCount / 64;
    static constexpr int kFaceCount = 6;
    static constexpr std::uint8_t kAllFaces = (1u << kFaceCount) - 1u;

    enum Face : int
    {
        Down = 0,
        Up = 1,
        North = 2,
        South = 3,
        West = 4,
        East = 5
    };

    DsiSectionVisibility();

    void build(const std::array<std::uint64_t, kWordCount> &opaqueBits, int opaqueCount);
    std::uint8_t visibleFacesFrom(int face) const;

private:
    void setAllVisible();
    void setComponentVisible(std::uint8_t faces);

    std::array<std::uint8_t, kFaceCount> visibleByFace{};
};
