#include "ColorizerGrass.h"

#include "platform/PlatformConfig.h"

// Fallback grass tint used when /misc/grasscolor.png cannot be decoded (e.g. on
// PS2 where the colormap PNG may not load). Without it getGrassColor() would
// index an all-zero buffer and every grass block would render black.
static const int_t GRASS_FALLBACK_COLOR = 0x79c05a;

#if PLATFORM_DSI
// The colormap is a smooth gradient, so it is kept at 64x64 (each entry the
// average of a 4x4 block of the 256x256 image: 16 KB instead of 256 KB, a few
// colour steps of difference at most). Lookups keep the 256x256 coordinates.
static constexpr int_t GRASS_TABLE_SIZE = 64 * 64;
std::vector<int_t> ColorizerGrass::grassBuffer(GRASS_TABLE_SIZE, GRASS_FALLBACK_COLOR);

static inline int_t grassTableIndex(int_t index256)
{
	return ((index256 >> 10) << 6) | ((index256 & 0xff) >> 2);
}

void ColorizerGrass::setGrassBiomeColorizer(const std::vector<int_t> &ai)
{
	if (ai.size() != 0x10000)
	{
		grassBuffer.assign(GRASS_TABLE_SIZE, GRASS_FALLBACK_COLOR);
		return;
	}
	for (int_t by = 0; by < 64; ++by)
		for (int_t bx = 0; bx < 64; ++bx)
		{
			int_t r = 0, g = 0, b = 0;
			for (int_t y = 0; y < 4; ++y)
				for (int_t x = 0; x < 4; ++x)
				{
					const int_t c = ai[((by * 4 + y) << 8) | (bx * 4 + x)];
					r += (c >> 16) & 0xff;
					g += (c >> 8) & 0xff;
					b += c & 0xff;
				}
			grassBuffer[(by << 6) | bx] = ((r >> 4) << 16) | ((g >> 4) << 8) | (b >> 4);
		}
}

int_t ColorizerGrass::getGrassColor(double d, double d1)
{
	d1 *= d;
	int_t i = (int_t)((1.0 - d) * 255.0);
	int_t j = (int_t)((1.0 - d1) * 255.0);
	return grassBuffer[grassTableIndex(j << 8 | i)];
}

int_t ColorizerGrass::getGrassColorByIndex(int_t index)
{
	return grassBuffer[grassTableIndex(index)];
}
#else
std::vector<int_t> ColorizerGrass::grassBuffer(0x10000, GRASS_FALLBACK_COLOR);

void ColorizerGrass::setGrassBiomeColorizer(const std::vector<int_t> &ai)
{
	// Only accept a full 256x256 colormap. readTextureImageData() silently
	// returns the (small) missing-texture buffer on failure, which would make
	// getGrassColor() read out of bounds and produce black/garbage colors.
	if (ai.size() == 0x10000)
		grassBuffer = ai;
	else
		grassBuffer.assign(0x10000, GRASS_FALLBACK_COLOR);
}

int_t ColorizerGrass::getGrassColor(double d, double d1)
{
	d1 *= d;
	int_t i = (int_t)((1.0 - d) * 255.0);
	int_t j = (int_t)((1.0 - d1) * 255.0);
	return grassBuffer[j << 8 | i];
}

int_t ColorizerGrass::getGrassColorByIndex(int_t index)
{
	return grassBuffer[index];
}
#endif
