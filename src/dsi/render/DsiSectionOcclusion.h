#pragma once

#include <array>
#include <cstdint>

// Cross-section BFS from the camera's own section, walking only through the
// open-air connections each section's own DsiSectionVisibility::build() call
// already found. A section the BFS never reaches is fully hidden behind
// solid terrain from the camera's current position and gets skipped from
// the draw list this frame (RenderGlobal.cpp's cpuOccluded check). Ported
// from PS2's Ps2SectionOcclusion (src/ps2/render/Ps2SectionOcclusion.h/.cpp)
// -- same algorithm, pure integer BFS over a tiny fixed-size renderer grid,
// nothing PS2-specific to adapt beyond the grid's own size.
//
// kMaxSections is sized for DSi's own grid (PLATFORM_VISIBLE_CHUNK_RADIUS=1,
// PLATFORM_VERTICAL_CHUNK_COUNT=2 -> 3x2x3 = 18 renderers, DsiWorldTuning.h),
// not PS2's 75-section one -- 32 leaves a little headroom over the current
// 18 without carrying PS2's much larger (128) scratch arrays for a grid
// this much smaller.
namespace DsiSectionOcclusion
{
    static constexpr int kFaceCount = 6;
    // Up to radius 4: 9 x 9 columns x 2 sections.
    static constexpr int kMaxSections = 9 * 9 * 2;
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

    void compute(int sectionCount,
        int cameraIndex,
        const std::array<std::int16_t, kFaceCount> *neighbours,
        const std::array<std::uint8_t, kFaceCount> *visibleFaces,
        bool *outVisible);
}
