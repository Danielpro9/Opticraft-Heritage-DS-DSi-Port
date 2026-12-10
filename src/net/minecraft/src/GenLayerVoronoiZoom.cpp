#include "GenLayerVoronoiZoom.h"

#include "IntCache.h"
#include "java/Arithmetic.h"
#include "platform/PlatformTuning.h"
#include "WorldGenProfile.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace
{
#if PLATFORM_FLOAT_BIOME_NOISE
using ProfileVoronoiReal = float;
#else
using ProfileVoronoiReal = double;
#endif
}

GenLayerVoronoiZoom::GenLayerVoronoiZoom(long_t seed, Ptr parentLayer) : GenLayer(seed)
{
    parent = std::move(parentLayer);
}

GenLayer::IntArray &GenLayerVoronoiZoom::getInts(int_t x, int_t z, int_t width, int_t height)
{
    x = JavaArithmetic::intSub(x, 2);
    z = JavaArithmetic::intSub(z, 2);
    constexpr int_t zoomBits = 2;
    constexpr int_t zoom = 1 << zoomBits;
    const int_t parentX = JavaArithmetic::intShr(x, zoomBits);
    const int_t parentZ = JavaArithmetic::intShr(z, zoomBits);
    const int_t parentWidth = JavaArithmetic::intAdd(JavaArithmetic::intShr(width, zoomBits), 3);
    const int_t parentHeight = JavaArithmetic::intAdd(JavaArithmetic::intShr(height, zoomBits), 3);
    const IntArray &source = parent->getInts(parentX, parentZ, parentWidth, parentHeight);
    const int_t expandedWidth = JavaArithmetic::intShl(parentWidth, zoomBits);
    const int_t expandedHeight = JavaArithmetic::intShl(parentHeight, zoomBits);
    IntArray &expanded = IntCache::getIntCache(JavaArithmetic::intMul(expandedWidth, expandedHeight));

    // The jittered cell centres in Java's double, or in float where the build
    // profile rounds biome noise in float -- except in Java 1.2.5 worlds
    // (WorldGenProfile), whose biome edges must fall where Java puts them.
    auto expand = [&](auto realTag)
    {
        using VoronoiReal = decltype(realTag);
        for (int_t parentRow = 0; parentRow < parentHeight - 1; ++parentRow)
        {
            int_t topLeftBiome = source[parentRow * parentWidth];
            int_t bottomLeftBiome = source[(parentRow + 1) * parentWidth];

            for (int_t parentColumn = 0; parentColumn < parentWidth - 1; ++parentColumn)
            {
                constexpr VoronoiReal inverseJitterRange = static_cast<VoronoiReal>(1.0 / 1024.0);
                constexpr VoronoiReal spread = static_cast<VoronoiReal>(zoom) * static_cast<VoronoiReal>(0.9);

                initChunkSeed(static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(parentColumn, parentX), zoomBits)),
                              static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(parentRow, parentZ), zoomBits)));
                const VoronoiReal topLeftX = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread;
                const VoronoiReal topLeftZ = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread;

                initChunkSeed(static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(JavaArithmetic::intAdd(parentColumn, parentX), 1), zoomBits)),
                              static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(parentRow, parentZ), zoomBits)));
                const VoronoiReal topRightX = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread + static_cast<VoronoiReal>(zoom);
                const VoronoiReal topRightZ = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread;

                initChunkSeed(static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(parentColumn, parentX), zoomBits)),
                              static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(JavaArithmetic::intAdd(parentRow, parentZ), 1), zoomBits)));
                const VoronoiReal bottomLeftX = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread;
                const VoronoiReal bottomLeftZ = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread + static_cast<VoronoiReal>(zoom);

                initChunkSeed(static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(JavaArithmetic::intAdd(parentColumn, parentX), 1), zoomBits)),
                              static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(JavaArithmetic::intAdd(parentRow, parentZ), 1), zoomBits)));
                const VoronoiReal bottomRightX = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread + static_cast<VoronoiReal>(zoom);
                const VoronoiReal bottomRightZ = (static_cast<VoronoiReal>(nextInt(1024)) * inverseJitterRange - static_cast<VoronoiReal>(0.5)) * spread + static_cast<VoronoiReal>(zoom);

                const int_t topRightBiome = source[parentColumn + 1 + parentRow * parentWidth];
                const int_t bottomRightBiome = source[parentColumn + 1 + (parentRow + 1) * parentWidth];

                for (int_t localZ = 0; localZ < zoom; ++localZ)
                {
                    int_t outputIndex = ((parentRow << zoomBits) + localZ) * expandedWidth + (parentColumn << zoomBits);
                    for (int_t localX = 0; localX < zoom; ++localX)
                    {
                        const VoronoiReal dTopLeft = (localZ - topLeftZ) * (localZ - topLeftZ) + (localX - topLeftX) * (localX - topLeftX);
                        const VoronoiReal dTopRight = (localZ - topRightZ) * (localZ - topRightZ) + (localX - topRightX) * (localX - topRightX);
                        const VoronoiReal dBottomLeft = (localZ - bottomLeftZ) * (localZ - bottomLeftZ) + (localX - bottomLeftX) * (localX - bottomLeftX);
                        const VoronoiReal dBottomRight = (localZ - bottomRightZ) * (localZ - bottomRightZ) + (localX - bottomRightX) * (localX - bottomRightX);

                        if (dTopLeft < dTopRight && dTopLeft < dBottomLeft && dTopLeft < dBottomRight)
                            expanded[outputIndex++] = topLeftBiome;
                        else if (dTopRight < dTopLeft && dTopRight < dBottomLeft && dTopRight < dBottomRight)
                            expanded[outputIndex++] = topRightBiome;
                        else if (dBottomLeft < dTopLeft && dBottomLeft < dTopRight && dBottomLeft < dBottomRight)
                            expanded[outputIndex++] = bottomLeftBiome;
                        else
                            expanded[outputIndex++] = bottomRightBiome;
                    }
                }

                topLeftBiome = topRightBiome;
                bottomLeftBiome = bottomRightBiome;
            }
        }
    };
    // Java 1.2.5 worlds: Java's doubles, computed exactly in integers. A cell
    // centre is ((r / 1024) - 0.5) * 3.6 blocks from its corner (r from
    // nextInt(1024)); in units of 1/2560 block that is (r - 512) * 9, a
    // corner 4 blocks over is 10240 and a pixel 2560, so every squared
    // distance is an exact int (under 2^29) instead of eight soft-float
    // double operations. Each corner's jitter depends on the corner alone
    // (its own initChunkSeed), so it is drawn once for the area instead of
    // once for each of the four cells around it. Only a distance tie that
    // Java's rounded doubles happen to break can come out differently.
    auto expandJava = [&]()
    {
        const int_t cornerCount = JavaArithmetic::intMul(parentWidth, parentHeight);
        static std::vector<std::int32_t> jitter;
        if (jitter.size() < static_cast<std::size_t>(cornerCount) * 2u)
            jitter.resize(static_cast<std::size_t>(cornerCount) * 2u);
        // A cell whose four corners hold one biome is that biome whatever the
        // jitter (every pixel picks one of them): only the corners of the
        // other cells draw theirs (a corner's draws are its own -- its seed
        // is set from it alone), most of a uniform area draws none.
        static std::vector<std::uint8_t> cornerNeeded;
        if (cornerNeeded.size() < static_cast<std::size_t>(cornerCount))
            cornerNeeded.resize(static_cast<std::size_t>(cornerCount));
        std::fill(cornerNeeded.begin(), cornerNeeded.begin() + cornerCount, std::uint8_t{0});
        for (int_t parentRow = 0; parentRow < parentHeight - 1; ++parentRow)
        {
            for (int_t parentColumn = 0; parentColumn < parentWidth - 1; ++parentColumn)
            {
                const int_t c = parentColumn + parentRow * parentWidth;
                const int_t b = source[c];
                if (source[c + 1] != b || source[c + parentWidth] != b || source[c + parentWidth + 1] != b)
                {
                    cornerNeeded[c] = 1;
                    cornerNeeded[c + 1] = 1;
                    cornerNeeded[c + parentWidth] = 1;
                    cornerNeeded[c + parentWidth + 1] = 1;
                }
            }
        }
        for (int_t row = 0; row < parentHeight; ++row)
        {
            for (int_t column = 0; column < parentWidth; ++column)
            {
                if (cornerNeeded[row * parentWidth + column] == 0)
                    continue;
                initChunkSeed(static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(column, parentX), zoomBits)),
                              static_cast<long_t>(JavaArithmetic::intShl(JavaArithmetic::intAdd(row, parentZ), zoomBits)));
                const std::int32_t jx = (static_cast<std::int32_t>(nextInt(1024)) - 512) * 9;
                const std::int32_t jz = (static_cast<std::int32_t>(nextInt(1024)) - 512) * 9;
                const std::size_t c = static_cast<std::size_t>(row * parentWidth + column) * 2u;
                jitter[c] = jx;
                jitter[c + 1] = jz;
            }
        }
        constexpr std::int32_t kBlock = 2560;
        constexpr std::int32_t kCorner = kBlock * zoom;
        for (int_t parentRow = 0; parentRow < parentHeight - 1; ++parentRow)
        {
            for (int_t parentColumn = 0; parentColumn < parentWidth - 1; ++parentColumn)
            {
                const std::size_t tl = static_cast<std::size_t>(parentRow * parentWidth + parentColumn) * 2u;
                const std::size_t bl = tl + static_cast<std::size_t>(parentWidth) * 2u;
                const std::int32_t topLeftX = jitter[tl], topLeftZ = jitter[tl + 1];
                const std::int32_t topRightX = jitter[tl + 2] + kCorner, topRightZ = jitter[tl + 3];
                const std::int32_t bottomLeftX = jitter[bl], bottomLeftZ = jitter[bl + 1] + kCorner;
                const std::int32_t bottomRightX = jitter[bl + 2] + kCorner, bottomRightZ = jitter[bl + 3] + kCorner;

                const int_t topLeftBiome = source[parentColumn + parentRow * parentWidth];
                const int_t topRightBiome = source[parentColumn + 1 + parentRow * parentWidth];
                const int_t bottomLeftBiome = source[parentColumn + (parentRow + 1) * parentWidth];
                const int_t bottomRightBiome = source[parentColumn + 1 + (parentRow + 1) * parentWidth];
                if (topLeftBiome == topRightBiome && topLeftBiome == bottomLeftBiome && topLeftBiome == bottomRightBiome)
                {
                    for (int_t localZ = 0; localZ < zoom; ++localZ)
                    {
                        int_t outputIndex = ((parentRow << zoomBits) + localZ) * expandedWidth + (parentColumn << zoomBits);
                        for (int_t localX = 0; localX < zoom; ++localX)
                            expanded[outputIndex++] = topLeftBiome;
                    }
                    continue;
                }

                for (int_t localZ = 0; localZ < zoom; ++localZ)
                {
                    const std::int32_t pz = localZ * kBlock;
                    const std::int32_t zTL = (pz - topLeftZ) * (pz - topLeftZ);
                    const std::int32_t zTR = (pz - topRightZ) * (pz - topRightZ);
                    const std::int32_t zBL = (pz - bottomLeftZ) * (pz - bottomLeftZ);
                    const std::int32_t zBR = (pz - bottomRightZ) * (pz - bottomRightZ);
                    int_t outputIndex = ((parentRow << zoomBits) + localZ) * expandedWidth + (parentColumn << zoomBits);
                    for (int_t localX = 0; localX < zoom; ++localX)
                    {
                        const std::int32_t px = localX * kBlock;
                        const std::int32_t dTopLeft = zTL + (px - topLeftX) * (px - topLeftX);
                        const std::int32_t dTopRight = zTR + (px - topRightX) * (px - topRightX);
                        const std::int32_t dBottomLeft = zBL + (px - bottomLeftX) * (px - bottomLeftX);
                        const std::int32_t dBottomRight = zBR + (px - bottomRightX) * (px - bottomRightX);

                        if (dTopLeft < dTopRight && dTopLeft < dBottomLeft && dTopLeft < dBottomRight)
                            expanded[outputIndex++] = topLeftBiome;
                        else if (dTopRight < dTopLeft && dTopRight < dBottomLeft && dTopRight < dBottomRight)
                            expanded[outputIndex++] = topRightBiome;
                        else if (dBottomLeft < dTopLeft && dBottomLeft < dTopRight && dBottomLeft < dBottomRight)
                            expanded[outputIndex++] = bottomLeftBiome;
                        else
                            expanded[outputIndex++] = bottomRightBiome;
                    }
                }
            }
        }
    };
    if (WorldGenProfile::javaTerrain())
        expandJava();
    else
        expand(ProfileVoronoiReal{});

    IntArray &result = IntCache::getIntCache(IntCache::checkedAreaSize(width, height));
    for (int_t row = 0; row < height; ++row)
    {
        const int_t sourceIndex = (row + (z & (zoom - 1))) * expandedWidth + (x & (zoom - 1));
        std::copy_n(expanded.begin() + sourceIndex, width, result.begin() + row * width);
    }
    return result;
}
