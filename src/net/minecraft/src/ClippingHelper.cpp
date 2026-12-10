#include "ClippingHelper.h"
#include "platform/PlatformConfig.h"

#include <cstdint>
#include <cstring>

namespace
{
#if PLATFORM_CONSOLE_LOW
// v > 0 for a float, from its bits: as a signed 32-bit integer a float is
// positive exactly when the value is above +0 (-0.0 and negatives are <= 0;
// a NaN pattern reads positive, matching "NaN <= 0 is false" below). On an
// FPU-less CPU each float comparison is a libgcc call; the box tests here make
// four per plane, six planes per box, for every section, cluster and entity
// culled every frame.
inline bool frustumPositive(float v)
{
	std::int32_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return bits > 0;
}
#else
inline bool frustumPositive(double v)
{
	return v > 0;
}
#endif
}

ClippingHelper::ClippingHelper()
{
	for (int i = 0; i < 16; i++)
	{
		projectionMatrix[i] = 0.0f;
		modelviewMatrix[i] = 0.0f;
		clippingMatrix[i] = 0.0f;
		for (int j = 0; j < 16; j++)
			frustum[i][j] = 0.0f;
	}
}

// A box lies entirely behind a plane exactly when the corner that maximises the
// plane equation is still behind it, so one selected corner replaces the eight
// equivalent Java tests. Preserve Java's double arithmetic by default; the
// low-CPU profile keeps the original PS2 single-precision shortcut.
bool ClippingHelper::isBoxInFrustum(double d, double d1, double d2, double d3, double d4, double d5)
{
#if PLATFORM_CONSOLE_LOW
	using frustum_real_t = float;
#else
	using frustum_real_t = double;
#endif
	const frustum_real_t minX = (frustum_real_t)d, minY = (frustum_real_t)d1, minZ = (frustum_real_t)d2;
	const frustum_real_t maxX = (frustum_real_t)d3, maxY = (frustum_real_t)d4, maxZ = (frustum_real_t)d5;

	for (int i = 0; i < 6; i++)
	{
		const frustum_real_t a = (frustum_real_t)frustum[i][0];
		const frustum_real_t b = (frustum_real_t)frustum[i][1];
		const frustum_real_t c = (frustum_real_t)frustum[i][2];

		const frustum_real_t px = frustumPositive(a) ? maxX : minX;
		const frustum_real_t py = frustumPositive(b) ? maxY : minY;
		const frustum_real_t pz = frustumPositive(c) ? maxZ : minZ;

		if (!frustumPositive(a * px + b * py + c * pz + (frustum_real_t)frustum[i][3]))
			return false;
	}
	return true;
}

// Same maximising-corner argument, plus its mirror: the box is entirely in FRONT
// of a plane exactly when the corner that MINIMISES the plane equation is still
// in front of it. Checking both corners per plane classifies the box in one pass.
//
// The planes ClippingHelperImpl builds are not normalised, which is fine here --
// only the sign of the plane equation is read, never a distance.
int ClippingHelper::classifyBox(double d, double d1, double d2, double d3, double d4, double d5)
{
#if PLATFORM_CONSOLE_LOW
	using frustum_real_t = float;
#else
	using frustum_real_t = double;
#endif
	const frustum_real_t minX = (frustum_real_t)d, minY = (frustum_real_t)d1, minZ = (frustum_real_t)d2;
	const frustum_real_t maxX = (frustum_real_t)d3, maxY = (frustum_real_t)d4, maxZ = (frustum_real_t)d5;

	bool fully = true;

	for (int i = 0; i < 6; i++)
	{
		const frustum_real_t a = (frustum_real_t)frustum[i][0];
		const frustum_real_t b = (frustum_real_t)frustum[i][1];
		const frustum_real_t c = (frustum_real_t)frustum[i][2];
		const frustum_real_t w = (frustum_real_t)frustum[i][3];

		const bool aPos = frustumPositive(a);
		const bool bPos = frustumPositive(b);
		const bool cPos = frustumPositive(c);
		const frustum_real_t px = aPos ? maxX : minX;
		const frustum_real_t py = bPos ? maxY : minY;
		const frustum_real_t pz = cPos ? maxZ : minZ;

		if (!frustumPositive(a * px + b * py + c * pz + w))
			return 0;

		// Once one plane cuts the box the answer can only be "intersecting", so
		// stop paying for the second corner.
		if (fully)
		{
			const frustum_real_t nx = aPos ? minX : maxX;
			const frustum_real_t ny = bPos ? minY : maxY;
			const frustum_real_t nz = cPos ? minZ : maxZ;

			if (!frustumPositive(a * nx + b * ny + c * nz + w))
				fully = false;
		}
	}

	return fully ? 2 : 1;
}
