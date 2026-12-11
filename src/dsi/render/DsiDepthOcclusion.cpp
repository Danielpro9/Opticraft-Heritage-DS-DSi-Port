#include "dsi/render/DsiDepthOcclusion.h"

#include <algorithm>
#include <cstring>

#if defined(DSI_PLATFORM) && !defined(DSI_DEPTH_OCCLUSION_HOST_TEST)
#include <nds/arm9/math.h>
#define DSI_DO_DIV32(n, d) div32((n), (d))
#else
#define DSI_DO_DIV32(n, d) ((n) / (d))
#endif

// See DsiDepthOcclusion.h. Fixed-point conventions used below:
//   view coordinates  Q12 blocks (int32), camera looking down -Z (depth = -z)
//   screen coordinates Q4 pixels of the kWidth x kHeight buffer, y down
//   depth codes       whole blocks, 0..126, 127 = nothing drawn there; 7 bits
//                     so four of them test and update as one 32-bit word
namespace DsiDepthOcclusion
{
namespace
{
	constexpr int W = kWidth;
	constexpr int H = kHeight;
	// A corner nearer than this (Q12, 1/8 block) is at or behind the near
	// plane: a candidate touching it is visible, an occluder is skipped.
	constexpr std::int32_t kNear = 512;
	// Sub-pixel guard on the inner (fully covered) span of an occluder, on
	// top of the exact coverage test: absorbs the rounding of the
	// projection (well under 0.1 px).
	constexpr std::int32_t kInnerGuardQ4 = 4;
	// |x/z| or |y/z| beyond this (Q16) does not fit the screen math.
	constexpr std::int32_t kMaxRatioQ16 = 8 << 16;
	// Boxes (and halves of boxes) transformed for drawing per frame at most.
#if defined(DSI_NTR_BUILD) && DSI_NTR_BUILD
	constexpr int kPartsPerFrame = 200;
#else
	constexpr int kPartsPerFrame = 400;
#endif
	int g_partBudget = 0;

	alignas(4) std::uint8_t g_depth[W * H];
	static_assert(W % 4 == 0, "rows are processed a word at a time");
	constexpr std::uint32_t kOnes = 0x01010101u;
	constexpr std::uint32_t kHighs = 0x80808080u;
	constexpr int kEmpty = 127;

	// Frame transform: view = R * (p - base) + T, all Q12.
	std::int32_t g_r[3][3];
	std::int32_t g_t[3];
	int g_baseX = 0, g_baseY = 0, g_baseZ = 0;
	std::int32_t g_kx = 0, g_ky = 0; // Q4 pixels per unit of x/z, y/z
	bool g_valid = false;

	Stats g_stats;

	struct Corners
	{
		std::int32_t vx[8], vy[8], z[8];
		std::int32_t sx[8], sy[8];
		std::int32_t zMin, zMax;
	};

	// The 8 corners of [min, max] in view space; corner bit 1 = x max,
	// bit 2 = y max, bit 4 = z max. Built by adding the three edge vectors,
	// so 9 multiplies a box, not 72.
	inline void transformBox(int minX, int minY, int minZ, int maxX, int maxY, int maxZ, Corners &c)
	{
		const std::int32_t ix = minX - g_baseX, iy = minY - g_baseY, iz = minZ - g_baseZ;
		const std::int32_t sx = maxX - minX, sy = maxY - minY, sz = maxZ - minZ;
		const std::int32_t ox = g_r[0][0] * ix + g_r[0][1] * iy + g_r[0][2] * iz + g_t[0];
		const std::int32_t oy = g_r[1][0] * ix + g_r[1][1] * iy + g_r[1][2] * iz + g_t[1];
		const std::int32_t oz = g_r[2][0] * ix + g_r[2][1] * iy + g_r[2][2] * iz + g_t[2];
		const std::int32_t exx = g_r[0][0] * sx, exy = g_r[1][0] * sx, exz = g_r[2][0] * sx;
		const std::int32_t eyx = g_r[0][1] * sy, eyy = g_r[1][1] * sy, eyz = g_r[2][1] * sy;
		const std::int32_t ezx = g_r[0][2] * sz, ezy = g_r[1][2] * sz, ezz = g_r[2][2] * sz;
		c.vx[0] = ox;              c.vy[0] = oy;              c.z[0] = -oz;
		c.vx[1] = ox + exx;        c.vy[1] = oy + exy;        c.z[1] = -(oz + exz);
		c.vx[2] = ox + eyx;        c.vy[2] = oy + eyy;        c.z[2] = -(oz + eyz);
		c.vx[3] = c.vx[1] + eyx;   c.vy[3] = c.vy[1] + eyy;   c.z[3] = c.z[1] - eyz;
		for (int k = 0; k < 4; ++k)
		{
			c.vx[k + 4] = c.vx[k] + ezx;
			c.vy[k + 4] = c.vy[k] + ezy;
			c.z[k + 4] = c.z[k] - ezz;
		}
		std::int32_t zMin = c.z[0], zMax = c.z[0];
		for (int k = 1; k < 8; ++k)
		{
			if (c.z[k] < zMin) zMin = c.z[k];
			if (c.z[k] > zMax) zMax = c.z[k];
		}
		c.zMin = zMin;
		c.zMax = zMax;
	}

	// Screen position of corner k (z >= kNear). False when it is too far off
	// to the side for the fixed-point math; clamped there.
	inline bool project(Corners &c, int k)
	{
		const std::int32_t zq10 = c.z[k] >> 2;
		const std::int32_t invz = DSI_DO_DIV32(static_cast<std::int32_t>(1 << 30), zq10);
		std::int64_t rx = (static_cast<std::int64_t>(c.vx[k]) * invz) >> 16;
		std::int64_t ry = (static_cast<std::int64_t>(c.vy[k]) * invz) >> 16;
		bool inRange = true;
		if (rx > kMaxRatioQ16) { rx = kMaxRatioQ16; inRange = false; }
		if (rx < -kMaxRatioQ16) { rx = -kMaxRatioQ16; inRange = false; }
		if (ry > kMaxRatioQ16) { ry = kMaxRatioQ16; inRange = false; }
		if (ry < -kMaxRatioQ16) { ry = -kMaxRatioQ16; inRange = false; }
		c.sx[k] = (W * 8) + ((static_cast<std::int32_t>(rx) * g_kx) >> 16);
		c.sy[k] = (H * 8) - ((static_cast<std::int32_t>(ry) * g_ky) >> 16);
		return inRange;
	}

	// All 8 corners (every z >= kNear), as project() each. On the console the
	// hardware divider runs the next corner's division while this one's
	// multiplies and clamps run, instead of the CPU waiting out each
	// division in turn: the same quotients, so the same screen positions.
	// Returns whether every corner was in range.
	inline bool projectAll(Corners &c)
	{
#if defined(DSI_PLATFORM) && !defined(DSI_DEPTH_OCCLUSION_HOST_TEST)
		bool all = true;
		div32_asynch(static_cast<std::int32_t>(1 << 30), c.z[0] >> 2);
		for (int k = 0; k < 8; ++k)
		{
			const std::int32_t invz = div32_result();
			if (k < 7)
				div32_asynch(static_cast<std::int32_t>(1 << 30), c.z[k + 1] >> 2);
			std::int64_t rx = (static_cast<std::int64_t>(c.vx[k]) * invz) >> 16;
			std::int64_t ry = (static_cast<std::int64_t>(c.vy[k]) * invz) >> 16;
			if (rx > kMaxRatioQ16) { rx = kMaxRatioQ16; all = false; }
			if (rx < -kMaxRatioQ16) { rx = -kMaxRatioQ16; all = false; }
			if (ry > kMaxRatioQ16) { ry = kMaxRatioQ16; all = false; }
			if (ry < -kMaxRatioQ16) { ry = -kMaxRatioQ16; all = false; }
			c.sx[k] = (W * 8) + ((static_cast<std::int32_t>(rx) * g_kx) >> 16);
			c.sy[k] = (H * 8) - ((static_cast<std::int32_t>(ry) * g_ky) >> 16);
		}
		return all;
#else
		bool all = true;
		for (int k = 0; k < 8; ++k)
			all = project(c, k) && all;
		return all;
#endif
	}

	// Depth error of the Q12 rotation over the distance, plus a fixed 1/8.
	inline std::int32_t depthSlack(std::int32_t z)
	{
		return 512 + (z >> 9);
	}

	inline int floorDiv16(std::int32_t v) { return v >> 4; }
	inline int ceilDiv16(std::int32_t v) { return (v + 15) >> 4; }

	// Per scanline LINE (y = line * 16 in Q4, lines 0..H): the occluder's
	// exact horizontal extent there.
	std::int32_t g_left[H + 1];
	std::int32_t g_right[H + 1];
}

Stats &stats()
{
	return g_stats;
}

const std::uint8_t *depthBuffer()
{
	return g_depth;
}

int occluderDepthCode(double viewDistance)
{
	const std::int32_t z = static_cast<std::int32_t>(viewDistance * 4096.0);
	const std::int32_t code = (z + depthSlack(z) + 4095) >> 12;
	return code > kEmpty ? kEmpty : code;
}

namespace
{
// Even bits of a byte gathered into a nibble (bit 2k -> bit k).
struct EvenBitsTable
{
	std::uint8_t v[256];
	EvenBitsTable()
	{
		for (int i = 0; i < 256; ++i)
			v[i] = static_cast<std::uint8_t>((i & 1) | (i >> 1 & 2) | (i >> 2 & 4) | (i >> 3 & 8));
	}
};
const EvenBitsTable g_evenBits;
}

int buildOccluders(const std::uint64_t *bits, std::uint32_t *out)
{
	// A buried or all-stone section: one box, and the scan below would find
	// exactly that box (every cell solid, the seed at 0,0,0 grows to 8x8x8).
	{
		std::uint64_t all = ~std::uint64_t{0};
		for (int i = 0; i < 64; ++i)
			all &= bits[i];
		if (all == ~std::uint64_t{0})
		{
			out[0] = packBox(0, 0, 0, 8, 8, 8);
			return 1;
		}
	}
	// 2x2x2-block cells that are solid opaque cubes: cell[y][z] bit x. A
	// 64-bit word holds rows z..z+3 of one y; cell row cz takes rows 2cz and
	// 2cz+1, both in the same word (2cz and 2cz+1 never straddle a word).
	std::uint8_t cell[8][8];
	for (int cy = 0; cy < 8; ++cy)
	{
		const std::uint64_t *w0 = bits + ((cy * 2) << 2);
		const std::uint64_t *w1 = bits + ((cy * 2 + 1) << 2);
		for (int cz = 0; cz < 8; ++cz)
		{
			const int z = cz * 2;
			const int word = z >> 2, shift = (z & 3) * 16;
			const std::uint32_t r0 = static_cast<std::uint32_t>(w0[word] >> shift);
			const std::uint32_t r1 = static_cast<std::uint32_t>(w1[word] >> shift);
			// rows (y, z), (y, z+1) are the low and high 16 bits of r0; same for y+1 in r1.
			std::uint32_t a = r0 & (r0 >> 16) & r1 & (r1 >> 16) & 0xFFFFu;
			a &= a >> 1;
			cell[cy][cz] = static_cast<std::uint8_t>(g_evenBits.v[a & 0xFFu] | g_evenBits.v[(a >> 8) & 0xFFu] << 4);
		}
	}

	auto solidRow = [&](int y, int z) -> std::uint8_t
	{
		return (y < 0 || y > 7 || z < 0 || z > 7) ? 0 : cell[y][z];
	};

	std::uint8_t claimed[8][8];
	std::memset(claimed, 0, sizeof(claimed));
	struct Box { std::uint32_t packed; int volume; };
	Box boxes[96];
	int count = 0;

	for (int y = 0; y < 8 && count < 96; ++y)
	{
		for (int z = 0; z < 8 && count < 96; ++z)
		{
			const std::uint8_t row = cell[y][z];
			if (row == 0)
				continue;
			// Exposed: a face toward a non-solid cell (or the section edge,
			// whose other side is unknown here). Cells buried on all six
			// sides are covered by the exposed ones around them.
			const std::uint8_t inner = static_cast<std::uint8_t>(
				row & (row << 1) & (row >> 1) & 0x7E &
				solidRow(y - 1, z) & solidRow(y + 1, z) & solidRow(y, z - 1) & solidRow(y, z + 1));
			std::uint8_t seeds = static_cast<std::uint8_t>(row & ~inner & ~claimed[y][z]);
			while (seeds != 0 && count < 96)
			{
				const int x0 = __builtin_ctz(seeds);
				int x1 = x0;
				while (x1 + 1 < 8 && (row >> (x1 + 1) & 1))
					++x1;
				const std::uint8_t mask = static_cast<std::uint8_t>(((1u << (x1 + 1)) - 1u) & ~((1u << x0) - 1u));
				int z1 = z;
				while (z1 + 1 < 8 && (cell[y][z1 + 1] & mask) == mask)
					++z1;
				int y1 = y;
				while (y1 + 1 < 8)
				{
					bool all = true;
					for (int zz = z; zz <= z1 && all; ++zz)
						all = (cell[y1 + 1][zz] & mask) == mask;
					if (!all)
						break;
					++y1;
				}
				for (int yy = y; yy <= y1; ++yy)
					for (int zz = z; zz <= z1; ++zz)
						claimed[yy][zz] |= mask;
				const int sx = x1 - x0 + 1, sy = y1 - y + 1, sz = z1 - z + 1;
				boxes[count].packed = packBox(x0, y, z, sx, sy, sz);
				boxes[count].volume = sx * sy * sz;
				++count;
				seeds = static_cast<std::uint8_t>(seeds & ~claimed[y][z]);
			}
		}
	}

	std::sort(boxes, boxes + count, [](const Box &a, const Box &b) { return a.volume > b.volume; });
	const int n = std::min(count, kMaxOccludersPerSection);
	for (int i = 0; i < n; ++i)
		out[i] = boxes[i].packed;
	return n;
}

bool computeFrameKey(const float *mv, const float *proj, double eyeX, double eyeY, double eyeZ, FrameKey &key)
{
	// A plain symmetric perspective (gluPerspective): anything else -- an
	// off-centre or orthographic projection -- and nothing is culled.
	if (!(proj[11] < -0.99f && proj[11] > -1.01f) || proj[15] > 0.01f || proj[15] < -0.01f ||
		proj[8] > 0.001f || proj[8] < -0.001f || proj[9] > 0.001f || proj[9] < -0.001f ||
		!(proj[0] > 0.1f && proj[0] < 4.0f) || !(proj[5] > 0.1f && proj[5] < 4.0f))
		return false;
	// A rotation (plus translation): rows of unit length, no projection part.
	for (int a = 0; a < 3; ++a)
	{
		const float l = mv[a] * mv[a] + mv[4 + a] * mv[4 + a] + mv[8 + a] * mv[8 + a];
		if (!(l > 0.98f && l < 1.02f))
			return false;
	}
	if (mv[3] != 0.0f || mv[7] != 0.0f || mv[11] != 0.0f)
		return false;

	key.base[0] = static_cast<int>(eyeX >= 0.0 ? eyeX : eyeX - 1.0);
	key.base[1] = static_cast<int>(eyeY >= 0.0 ? eyeY : eyeY - 1.0);
	key.base[2] = static_cast<int>(eyeZ >= 0.0 ? eyeZ : eyeZ - 1.0);
	const float dx = static_cast<float>(static_cast<double>(key.base[0]) - eyeX);
	const float dy = static_cast<float>(static_cast<double>(key.base[1]) - eyeY);
	const float dz = static_cast<float>(static_cast<double>(key.base[2]) - eyeZ);
	for (int a = 0; a < 3; ++a)
	{
		const float r0 = mv[a], r1 = mv[4 + a], r2 = mv[8 + a];
		key.r[a * 3 + 0] = static_cast<std::int32_t>(r0 * 4096.0f + (r0 >= 0.0f ? 0.5f : -0.5f));
		key.r[a * 3 + 1] = static_cast<std::int32_t>(r1 * 4096.0f + (r1 >= 0.0f ? 0.5f : -0.5f));
		key.r[a * 3 + 2] = static_cast<std::int32_t>(r2 * 4096.0f + (r2 >= 0.0f ? 0.5f : -0.5f));
		const float t = mv[12 + a] + r0 * dx + r1 * dy + r2 * dz;
		if (!(t > -64.0f && t < 64.0f))
			return false;
		key.t[a] = static_cast<std::int32_t>(t * 4096.0f);
	}
	key.kx = static_cast<std::int32_t>(proj[0] * (W * 8));
	key.ky = static_cast<std::int32_t>(proj[5] * (H * 8));
	return true;
}

bool FrameKey::operator==(const FrameKey &o) const
{
	for (int i = 0; i < 9; ++i)
		if (r[i] != o.r[i])
			return false;
	return t[0] == o.t[0] && t[1] == o.t[1] && t[2] == o.t[2] && base[0] == o.base[0] &&
		base[1] == o.base[1] && base[2] == o.base[2] && kx == o.kx && ky == o.ky;
}

namespace
{
FrameKey g_key;
}

const FrameKey &frameKey()
{
	return g_key;
}

bool beginFrame(const float *mv, const float *proj, double eyeX, double eyeY, double eyeZ)
{
	g_valid = false;
	g_stats = Stats();
	if (!computeFrameKey(mv, proj, eyeX, eyeY, eyeZ, g_key))
		return false;
	g_baseX = g_key.base[0];
	g_baseY = g_key.base[1];
	g_baseZ = g_key.base[2];
	for (int a = 0; a < 3; ++a)
	{
		g_r[a][0] = g_key.r[a * 3 + 0];
		g_r[a][1] = g_key.r[a * 3 + 1];
		g_r[a][2] = g_key.r[a * 3 + 2];
		g_t[a] = g_key.t[a];
	}
	g_partBudget = kPartsPerFrame;
	g_kx = g_key.kx;
	g_ky = g_key.ky;
	std::memset(g_depth, kEmpty, sizeof(g_depth));
	g_valid = true;
	return true;
}

bool testBoxVisible(int minX, int minY, int minZ, int maxX, int maxY, int maxZ)
{
	if (!g_valid)
		return true;
	// Section boxes up to a few hundred blocks away keep the Q12 sums in
	// range; anything farther is simply left visible.
	if (minX - g_baseX < -1024 || maxX - g_baseX > 1024 || minY - g_baseY < -1024 || maxY - g_baseY > 1024 ||
		minZ - g_baseZ < -1024 || maxZ - g_baseZ > 1024)
		return true;
	++g_stats.tested;
	Corners c;
	transformBox(minX, minY, minZ, maxX, maxY, maxZ, c);
	if (c.zMin < kNear)
		return true;
	std::int32_t x0 = 0x7FFFFFFF, x1 = -0x7FFFFFFF, y0 = 0x7FFFFFFF, y1 = -0x7FFFFFFF;
	projectAll(c); // clamped corners only widen the rectangle's reach to the screen edge
	for (int k = 0; k < 8; ++k)
	{
		x0 = std::min(x0, c.sx[k]);
		x1 = std::max(x1, c.sx[k]);
		y0 = std::min(y0, c.sy[k]);
		y1 = std::max(y1, c.sy[k]);
	}
	// Every pixel the box's screen rectangle touches, one more on each side.
	int px0 = floorDiv16(x0) - 1, px1 = floorDiv16(x1) + 1;
	int py0 = floorDiv16(y0) - 1, py1 = floorDiv16(y1) + 1;
	if (px1 < 0 || px0 >= W || py1 < 0 || py0 >= H)
		return true; // off the buffer: the frustum test decides
	px0 = std::max(px0, 0);
	py0 = std::max(py0, 0);
	px1 = std::min(px1, W - 1);
	py1 = std::min(py1, H - 1);

	std::int32_t nearZ = c.zMin - depthSlack(c.zMin);
	if (nearZ < 0)
		nearZ = 0;
	int code = nearZ >> 12;
	if (code > kEmpty - 1)
		code = kEmpty - 1;
	// A byte b of a word is > code exactly when b + (127 - code) carries
	// into its high bit (all bytes <= 127, so no carry crosses bytes).
	const std::uint32_t addend = static_cast<std::uint32_t>(kEmpty - code) * kOnes;
	const std::uint8_t nearCode = static_cast<std::uint8_t>(code);
	const int w0 = (px0 + 3) >> 2, w1 = (px1 + 1) >> 2; // whole words [w0, w1)
	for (int y = py0; y <= py1; ++y)
	{
		const std::uint8_t *row = g_depth + y * W;
		// Nothing in front of the box's nearest point somewhere: visible.
		if (w0 < w1)
		{
			for (int x = px0; x < (w0 << 2); ++x)
				if (row[x] > nearCode)
					return true;
			const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(row);
			for (int w = w0; w < w1; ++w)
				if (((words[w] + addend) & kHighs) != 0)
					return true;
			for (int x = w1 << 2; x <= px1; ++x)
				if (row[x] > nearCode)
					return true;
		}
		else
		{
			for (int x = px0; x <= px1; ++x)
				if (row[x] > nearCode)
					return true;
		}
	}
	++g_stats.hidden;
	return false;
}

namespace
{
// All 8 corners beyond one side of the view (behind the eye, or past the
// left/right/top/bottom edge of the buffer's cone): nothing of the box can
// reach the buffer.
inline bool outsideView(const Corners &c)
{
	if (c.zMax < kNear)
		return true;
	unsigned all = 15u;
	for (int k = 0; k < 8 && all != 0; ++k)
	{
		// |x| * kx > z * (W * 8) <=> beyond the side edge (Q4 half widths).
		const std::int64_t xs = static_cast<std::int64_t>(c.vx[k]) * g_kx;
		const std::int64_t ys = static_cast<std::int64_t>(c.vy[k]) * g_ky;
		const std::int64_t zx = static_cast<std::int64_t>(c.z[k]) * (W * 8);
		const std::int64_t zy = static_cast<std::int64_t>(c.z[k]) * (H * 8);
		unsigned out = 0;
		if (xs > zx) out |= 1u;
		if (-xs > zx) out |= 2u;
		if (ys > zy) out |= 4u;
		if (-ys > zy) out |= 8u;
		all &= out;
	}
	return all != 0;
}


void drawOccluderPart(int minX, int minY, int minZ, int maxX, int maxY, int maxZ, int splits)
{
	if (--g_partBudget < 0)
		return;
	++g_stats.parts;
	Corners c;
	transformBox(minX, minY, minZ, maxX, maxY, maxZ, c);
	if (outsideView(c))
		return;
	// One depth for the whole box (its farthest) is weak for a box that is
	// deep in view, and a box through the near plane cannot be drawn at all:
	// halve it along its longest side and draw the halves instead.
	const int ex = maxX - minX, ey = maxY - minY, ez = maxZ - minZ;
	const int longest = std::max(ex, std::max(ey, ez));
	if (splits > 0 && longest >= 2 &&
		(c.zMin < kNear || (splits > 2 && c.zMin < (16 << 12) && (c.zMax - c.zMin) > c.zMin)))
	{
		if (longest == ex)
		{
			const int m = minX + ex / 2;
			drawOccluderPart(minX, minY, minZ, m, maxY, maxZ, splits - 1);
			drawOccluderPart(m, minY, minZ, maxX, maxY, maxZ, splits - 1);
		}
		else if (longest == ey)
		{
			const int m = minY + ey / 2;
			drawOccluderPart(minX, minY, minZ, maxX, m, maxZ, splits - 1);
			drawOccluderPart(minX, m, minZ, maxX, maxY, maxZ, splits - 1);
		}
		else
		{
			const int m = minZ + ez / 2;
			drawOccluderPart(minX, minY, minZ, maxX, maxY, m, splits - 1);
			drawOccluderPart(minX, minY, m, maxX, maxY, maxZ, splits - 1);
		}
		return;
	}
	if (c.zMin < kNear)
		return;
	const std::int32_t farZ = c.zMax + depthSlack(c.zMax);
	const int code = (farZ + 4095) >> 12;
	if (code >= kEmpty)
		return;
	if (!projectAll(c))
		return; // clamped corners would bend the outline: skip it
	std::int32_t yMin = 0x7FFFFFFF, yMax = -0x7FFFFFFF;
	for (int k = 0; k < 8; ++k)
	{
		yMin = std::min(yMin, c.sy[k]);
		yMax = std::max(yMax, c.sy[k]);
	}
	int line0 = ceilDiv16(yMin), line1 = floorDiv16(yMax);
	line0 = std::max(line0, 0);
	line1 = std::min(line1, H);
	if (line1 - line0 < 1)
		return; // covers no whole pixel row
	for (int l = line0; l <= line1; ++l)
	{
		g_left[l] = 0x7FFFFFFF;
		g_right[l] = -0x7FFFFFFF;
	}

	// The outline of a projected box is made of projected box edges, and
	// every other projected edge lies inside it: on each scan line, the
	// extremes over all 12 edges are exactly the outline's span.
	for (int k = 0; k < 8; ++k)
	{
		for (int bit = 1; bit < 8; bit <<= 1)
		{
			if (k & bit)
				continue;
			int a = k, b = k | bit;
			if (c.sy[a] > c.sy[b])
				std::swap(a, b);
			const std::int32_t ya = c.sy[a], yb = c.sy[b], xa = c.sx[a], xb = c.sx[b];
			int l0 = std::max(ceilDiv16(ya), line0);
			int l1 = std::min(floorDiv16(yb), line1);
			if (l0 > l1)
				continue;
			if (yb == ya)
			{
				// Horizontal edge lying on a line.
				g_left[l0] = std::min(g_left[l0], std::min(xa, xb));
				g_right[l0] = std::max(g_right[l0], std::max(xa, xb));
				continue;
			}
			const std::int32_t dyTotal = yb - ya;
			const std::int32_t slope = DSI_DO_DIV32((xb - xa) * 4096, dyTotal); // Q12 per Q4 y
			g_stats.edgeLines += l1 - l0 + 1;
			for (int l = l0; l <= l1; ++l)
			{
				const std::int32_t x = xa + ((slope * (l * 16 - ya)) >> 12);
				if (x < g_left[l]) g_left[l] = x;
				if (x > g_right[l]) g_right[l] = x;
			}
		}
	}

	// Pixel row r lies between lines r and r + 1. Its fully covered part is
	// the intersection of the spans on both lines (the outline is convex, so
	// its left side is extreme at one of the two lines over the whole row,
	// and so is its right side), less the guard.
	++g_stats.occluders;
	const std::uint8_t depthCode = static_cast<std::uint8_t>(code);
	const std::uint32_t fillWord = static_cast<std::uint32_t>(code) * kOnes;
	const std::uint32_t fillAddend = static_cast<std::uint32_t>(kEmpty - code) * kOnes;
	for (int r = line0; r < line1; ++r)
	{
		if (r >= H)
			break;
		const std::int32_t lo = std::max(g_left[r], g_left[r + 1]) + kInnerGuardQ4;
		const std::int32_t hi = std::min(g_right[r], g_right[r + 1]) - kInnerGuardQ4;
		int p0 = ceilDiv16(lo);
		int p1 = floorDiv16(hi) - 1;
		if (p0 < 0) p0 = 0;
		if (p1 > W - 1) p1 = W - 1;
		if (p1 < p0)
			continue;
		g_stats.pixels += p1 - p0 + 1;
		std::uint8_t *row = g_depth + r * W;
		const int w0 = (p0 + 3) >> 2, w1 = (p1 + 1) >> 2;
		if (w0 >= w1)
		{
			for (int x = p0; x <= p1; ++x)
				if (row[x] > depthCode)
					row[x] = depthCode;
			continue;
		}
		for (int x = p0; x < (w0 << 2); ++x)
			if (row[x] > depthCode)
				row[x] = depthCode;
		// Per-byte min against the box's code, four bytes at a time: the
		// high bit of (b + 127 - code) marks the bytes above it.
		std::uint32_t *words = reinterpret_cast<std::uint32_t *>(row);
		for (int w = w0; w < w1; ++w)
		{
			const std::uint32_t v = words[w];
			const std::uint32_t above = (v + fillAddend) & kHighs;
			if (above == kHighs)
				words[w] = fillWord;
			else if (above != 0)
			{
				const std::uint32_t m = (above >> 7) * 0xFFu;
				words[w] = (v & ~m) | (fillWord & m);
			}
		}
		for (int x = w1 << 2; x <= p1; ++x)
			if (row[x] > depthCode)
				row[x] = depthCode;
	}
}
}

bool boxInView(int minX, int minY, int minZ, int maxX, int maxY, int maxZ)
{
	if (!g_valid)
		return true;
	Corners c;
	transformBox(minX, minY, minZ, maxX, maxY, maxZ, c);
	return !outsideView(c);
}

void drawOccluder(int minX, int minY, int minZ, int maxX, int maxY, int maxZ)
{
	if (!g_valid)
		return;
	if (minX - g_baseX < -1024 || maxX - g_baseX > 1024 || minY - g_baseY < -1024 || maxY - g_baseY > 1024 ||
		minZ - g_baseZ < -1024 || maxZ - g_baseZ > 1024)
		return;
	drawOccluderPart(minX, minY, minZ, maxX, maxY, maxZ, 4);
}
}
