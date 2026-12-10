#include "ColorizerFoliage.h"

#include "platform/PlatformConfig.h"

// Fallback foliage tint (matches getFoliageColorBasic) used when
// /misc/foliagecolor.png cannot be decoded. Without it getFoliageColor() would
// index an all-zero buffer and oak leaves would render black.
static const int_t FOLIAGE_FALLBACK_COLOR = 0x48b518;

#if PLATFORM_DSI
// 64x64 average of the 256x256 colormap; see ColorizerGrass.cpp.
static constexpr int_t FOLIAGE_TABLE_SIZE = 64 * 64;
std::vector<int_t> ColorizerFoliage::foliageBuffer(FOLIAGE_TABLE_SIZE, FOLIAGE_FALLBACK_COLOR);

static inline int_t foliageTableIndex(int_t index256)
{
	return ((index256 >> 10) << 6) | ((index256 & 0xff) >> 2);
}

void ColorizerFoliage::setFoliageBiomeColorizer(const std::vector<int_t> &ai)
{
	if (ai.size() != 0x10000)
	{
		foliageBuffer.assign(FOLIAGE_TABLE_SIZE, FOLIAGE_FALLBACK_COLOR);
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
			foliageBuffer[(by << 6) | bx] = ((r >> 4) << 16) | ((g >> 4) << 8) | (b >> 4);
		}
}

int_t ColorizerFoliage::getFoliageColor(double d, double d1)
{
	d1 *= d;
	int_t i = (int_t)((1.0 - d) * 255.0);
	int_t j = (int_t)((1.0 - d1) * 255.0);
	return foliageBuffer[foliageTableIndex(j << 8 | i)];
}

int_t ColorizerFoliage::getFoliageColorByIndex(int_t index)
{
	return foliageBuffer[foliageTableIndex(index)];
}
#else
std::vector<int_t> ColorizerFoliage::foliageBuffer(0x10000, FOLIAGE_FALLBACK_COLOR);

void ColorizerFoliage::setFoliageBiomeColorizer(const std::vector<int_t> &ai)
{
	// Only accept a full 256x256 colormap; see ColorizerGrass for rationale.
	if (ai.size() == 0x10000)
		foliageBuffer = ai;
	else
		foliageBuffer.assign(0x10000, FOLIAGE_FALLBACK_COLOR);
}

int_t ColorizerFoliage::getFoliageColor(double d, double d1)
{
	d1 *= d;
	int_t i = (int_t)((1.0 - d) * 255.0);
	int_t j = (int_t)((1.0 - d1) * 255.0);
	return foliageBuffer[j << 8 | i];
}

int_t ColorizerFoliage::getFoliageColorByIndex(int_t index)
{
	return foliageBuffer[index];
}
#endif

int_t ColorizerFoliage::getFoliageColorPine()
{
	return 0x619961;
}

int_t ColorizerFoliage::getFoliageColorBirch()
{
	return 0x80a755;
}

int_t ColorizerFoliage::getFoliageColorBasic()
{
	return 0x48b518;
}

int_t ColorizerFoliage::getSpawnDelay()
{
	return getFoliageColorBasic();
}
