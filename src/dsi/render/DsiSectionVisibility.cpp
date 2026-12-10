#include "dsi/render/DsiSectionVisibility.h"

#include <array>

namespace
{
    // PS2's own original threshold (Ps2SectionVisibility.cpp), unmeasured
    // against DSi specifically -- borrowed as the first estimate rather than
    // inventing a new number from nothing, same convention this codebase's
    // other ported tuning knobs already follow (see e.g.
    // PLATFORM_STRUCTURE_SOURCE_COLUMNS_PER_STEP's own comment,
    // DsiWorldTuning.h). Below this many opaque cells out of 4096, the
    // section is sparse enough that the flood-fill below is assumed not
    // worth running at all -- just report every face open and skip straight
    // to the cheap case.
    constexpr int kVisibilityShortcutOpaqueCount = 256;

    // One row = the 16 cells along x at a fixed (y, z); row index (y << 4) | z,
    // so a cell's local index (y << 8) | (z << 4) | x is row * 16 + x and a
    // row is one 16-bit slice of opaqueBits.
    constexpr int kRowCount = DsiSectionVisibility::kSectionSize * DsiSectionVisibility::kSectionSize;
    constexpr std::uint32_t kRowMask = 0xFFFFu;

    // The flood-fill works on whole rows instead of single cells: PS2's
    // per-cell BFS (what this file first ported) compiles to ~200 Thumb
    // instructions per open cell for the ARM946E-S -- an estimated several
    // milliseconds for a section near the surface, in one go, at publish
    // time -- which no per-step build budget or the vblank-slack guard
    // (DSI_VBLANK_SLACK_GUARD_US) accounts for. A row expands 16 cells per
    // step with a handful of ALU ops. Same components, same result.
    struct VisibilityScratch
    {
        std::array<std::uint16_t, kRowCount> air{};
        std::array<std::uint16_t, kRowCount> reached{};
        std::array<std::uint16_t, kRowCount> pending{};
        std::array<std::uint8_t, kRowCount> stack{};
        std::array<bool, kRowCount> queued{};
    };

    VisibilityScratch s_visibilityScratch;

    std::uint16_t opaqueRow(const std::array<std::uint64_t, DsiSectionVisibility::kWordCount> &opaqueBits, int row)
    {
        const std::uint64_t word = opaqueBits[static_cast<std::size_t>(row >> 2)];
        const std::uint32_t half = (row & 2) != 0 ? static_cast<std::uint32_t>(word >> 32) : static_cast<std::uint32_t>(word);
        return static_cast<std::uint16_t>((row & 1) != 0 ? half >> 16 : half & kRowMask);
    }

    // Every cell of `air` connected along the row to a seed in `seeds`
    // (seeds must be a subset of air): occluded fills toward the high and the
    // low end, 1 + 2 + 4 + 8 = 15 cells each way in four shifts.
    std::uint32_t fillRow(std::uint32_t seeds, std::uint32_t air)
    {
        std::uint32_t up = seeds;
        std::uint32_t upPass = air;
        up |= upPass & (up << 1); upPass &= upPass << 1;
        up |= upPass & (up << 2); upPass &= upPass << 2;
        up |= upPass & (up << 4); upPass &= upPass << 4;
        up |= upPass & (up << 8);

        std::uint32_t down = seeds;
        std::uint32_t downPass = air;
        down |= downPass & (down >> 1); downPass &= downPass >> 1;
        down |= downPass & (down >> 2); downPass &= downPass >> 2;
        down |= downPass & (down >> 4); downPass &= downPass >> 4;
        down |= downPass & (down >> 8);

        return (up | down) & kRowMask;
    }

    // Cells of a row on the section boundary: the whole row at y or z = 0/15,
    // otherwise just its two ends (x = 0 and x = 15).
    std::uint32_t boundaryCells(int row)
    {
        const int y = row >> 4;
        const int z = row & 15;
        return (y == 0 || y == 15 || z == 0 || z == 15) ? kRowMask : 0x8001u;
    }

    std::uint8_t boundaryFaces(int row, std::uint32_t cells)
    {
        const int y = row >> 4;
        const int z = row & 15;
        std::uint8_t faces = 0;
        if (y == 0) faces |= 1u << DsiSectionVisibility::Down;
        if (y == 15) faces |= 1u << DsiSectionVisibility::Up;
        if (z == 0) faces |= 1u << DsiSectionVisibility::North;
        if (z == 15) faces |= 1u << DsiSectionVisibility::South;
        if ((cells & 0x0001u) != 0) faces |= 1u << DsiSectionVisibility::West;
        if ((cells & 0x8000u) != 0) faces |= 1u << DsiSectionVisibility::East;
        return faces;
    }
}

DsiSectionVisibility::DsiSectionVisibility()
{
    setAllVisible();
}

void DsiSectionVisibility::build(
    const std::array<std::uint64_t, kWordCount> &opaqueBits, int opaqueCount)
{
    visibleByFace.fill(0);

    if (opaqueCount <= 0 || opaqueCount < kVisibilityShortcutOpaqueCount)
    {
        setAllVisible();
        return;
    }
    if (opaqueCount >= kCellCount)
        return;

    auto &air = s_visibilityScratch.air;
    auto &reached = s_visibilityScratch.reached;
    auto &pending = s_visibilityScratch.pending;
    auto &stack = s_visibilityScratch.stack;
    auto &queued = s_visibilityScratch.queued;
    for (int row = 0; row < kRowCount; ++row)
        air[static_cast<std::size_t>(row)] = static_cast<std::uint16_t>(~opaqueRow(opaqueBits, row) & kRowMask);
    reached.fill(0);
    pending.fill(0);
    queued.fill(false);

    // Seed one component from each still-unreached open boundary cell, in the
    // same order the per-cell version scanned them (the result does not
    // depend on it: components are disjoint and only OR into visibleByFace).
    for (int seedRow = 0; seedRow < kRowCount; ++seedRow)
    {
        for (;;)
        {
            const std::uint32_t candidates = air[static_cast<std::size_t>(seedRow)] &
                boundaryCells(seedRow) & ~static_cast<std::uint32_t>(reached[static_cast<std::size_t>(seedRow)]);
            if (candidates == 0)
                break;

            std::uint8_t componentFaces = 0;
            int stackSize = 0;
            pending[static_cast<std::size_t>(seedRow)] = static_cast<std::uint16_t>(candidates & (0u - candidates));
            queued[static_cast<std::size_t>(seedRow)] = true;
            stack[static_cast<std::size_t>(stackSize++)] = static_cast<std::uint8_t>(seedRow);

            while (stackSize > 0)
            {
                const int row = stack[static_cast<std::size_t>(--stackSize)];
                queued[static_cast<std::size_t>(row)] = false;
                const std::uint32_t seeds = pending[static_cast<std::size_t>(row)];
                pending[static_cast<std::size_t>(row)] = 0;

                // A run is only ever reached whole, so the fill is either all
                // new or all already reached.
                const std::uint32_t cells = fillRow(seeds, air[static_cast<std::size_t>(row)]) &
                    ~static_cast<std::uint32_t>(reached[static_cast<std::size_t>(row)]);
                if (cells == 0)
                    continue;
                reached[static_cast<std::size_t>(row)] = static_cast<std::uint16_t>(reached[static_cast<std::size_t>(row)] | cells);
                componentFaces |= boundaryFaces(row, cells);

                const int y = row >> 4;
                const int z = row & 15;
                const int neighbours[4] = { row - 16, row + 16, row - 1, row + 1 };
                const bool valid[4] = { y > 0, y < 15, z > 0, z < 15 };
                for (int side = 0; side < 4; ++side)
                {
                    if (!valid[side])
                        continue;
                    const std::size_t next = static_cast<std::size_t>(neighbours[side]);
                    const std::uint32_t spread = cells & air[next] & ~static_cast<std::uint32_t>(reached[next]);
                    if (spread == 0)
                        continue;
                    pending[next] = static_cast<std::uint16_t>(pending[next] | spread);
                    if (!queued[next])
                    {
                        queued[next] = true;
                        stack[static_cast<std::size_t>(stackSize++)] = static_cast<std::uint8_t>(next);
                    }
                }
            }

            setComponentVisible(componentFaces);
        }
    }
}

std::uint8_t DsiSectionVisibility::visibleFacesFrom(int face) const
{
    if (face < 0 || face >= kFaceCount)
        return kAllFaces;
    return visibleByFace[static_cast<std::size_t>(face)];
}

void DsiSectionVisibility::setAllVisible()
{
    visibleByFace.fill(kAllFaces);
}

void DsiSectionVisibility::setComponentVisible(std::uint8_t faces)
{
    for (int face = 0; face < kFaceCount; ++face)
    {
        if ((faces & (1u << face)) != 0)
            visibleByFace[static_cast<std::size_t>(face)] |= faces;
    }
}
