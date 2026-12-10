#include "dsi/render/DsiWaterMerge.h"

#ifdef DSI_PLATFORM

#include <cmath>
#include <cstring>

#include "platform/PlatformTuning.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/ChunkCache.h"
#include "platform/Log.h"

namespace
{
	constexpr unsigned kStride = 8; // words/vertex: x,y,z,u,v,color,<unused>,brightness
	constexpr unsigned kQuad = kStride * 4;

	// The bit pattern of the float n, for n = 0..17.
	struct SmallIntBits
	{
		std::int32_t bits[18];
		SmallIntBits()
		{
			for (int n = 0; n <= 17; ++n)
			{
				const float f = (float)n;
				std::memcpy(&bits[n], &f, sizeof(f));
			}
		}
	};
	const SmallIntBits kIntBits;

	// The whole number 0..15 a float's bits hold, or -1 (not a whole number,
	// negative, or out of that range): integer work only -- the soft-float
	// comparisons and floor() this replaces were most of a scan's cost.
	inline int smallIntOfBits(std::int32_t b)
	{
		if (b == 0)
			return 0;
		const std::uint32_t u = static_cast<std::uint32_t>(b);
		const int e = static_cast<int>((u >> 23) & 0xFFu) - 127;
		if ((u & 0x80000000u) != 0u || e < 0 || e > 3)
			return -1;
		const std::uint32_t m = u & 0x7FFFFFu;
		if ((m & ((1u << (23 - e)) - 1u)) != 0u)
			return -1;
		return static_cast<int>((0x800000u | m) >> (23 - e));
	}

	// 0 = eligible shape+material, 1 = wrong shape (not this function's quad
	// to touch), 2 = right shape, wrong material (do not merge, but still a
	// safe barrier -- matches ps2MergeWaterTops's own reason split).
	// uvBits[0] = {u0, u0 + span}, uvBits[1] = {v0, v0 + span}, as bits.
	int classifyQuad(const std::int32_t *p, const std::int32_t (&uvBits)[2][2],
	                  ChunkCache &cc, int_t originX, int_t originY, int_t originZ, int_t fluidId)
	{
		// The cheap rejections first, on the raw words: a fluid top has one
		// height, one colour and one light at all four corners (a crossed
		// plant, a torch or a flowing surface fails here).
		for (unsigned i = 1; i < 4; ++i)
		{
			const std::int32_t *a = p + i * kStride;
			if (a[1] != p[1] || a[5] != p[5] || a[7] != p[7])
				return 1;
		}
		// x and z whole numbers 0..15; y strictly between 0 and 16 and not a
		// whole number: still fluid's vertex Y is j+fluidHeight with
		// fluidHeight < 1.0, so a whole-number Y is not a fluid top face.
		const int xi = smallIntOfBits(p[0]);
		const int zi = smallIntOfBits(p[2]);
		const std::int32_t yb = p[1];
		if (xi < 0 || zi < 0 || yb <= 0 || yb >= kIntBits.bits[16] || smallIntOfBits(yb) >= 0)
			return 1;
		// floor(y): the integer part of a positive float below 16.
		const std::uint32_t yu = static_cast<std::uint32_t>(yb);
		const int ye = static_cast<int>((yu >> 23) & 0xFFu) - 127;
		const int yFloor = ye < 0 ? 0 : static_cast<int>((0x800000u | (yu & 0x7FFFFFu)) >> (23 - ye));

		static const int cdx[4] = { 0, 0, 1, 1 };
		static const int cdz[4] = { 0, 1, 1, 0 };
		for (unsigned i = 0; i < 4; ++i)
		{
			const std::int32_t *a = p + i * kStride;
			if (a[0] != kIntBits.bits[xi + cdx[i]] ||
				a[2] != kIntBits.bits[zi + cdz[i]] ||
				a[3] != uvBits[0][cdx[i]] ||
				a[4] != uvBits[1][cdz[i]])
				return 1;
		}
		const int_t wy = originY + yFloor;
		const int_t wx = originX + xi;
		const int_t wz = originZ + zi;
		if (cc.getBlockId(wx, wy, wz) != fluidId ||
			cc.getBlockMetadata(wx, wy, wz) != 0)
			return 2;
		return 0;
	}
}

unsigned dsi_merge_water_top_pairs(std::vector<std::int32_t> &raw, int_t tile,
                                    ChunkCache &cc,
                                    int_t originX, int_t originY, int_t originZ,
                                    int_t fluidId, std::size_t startWord)
{
	if (tile < 0 || tile > 255 || raw.size() <= startWord || (raw.size() - startWord) % kQuad != 0)
		return 0;
	if (fluidId <= 0)
		return 0;

	const float u0 = (float)((tile & 0xf) << 4) / 256.0f;
	const float v0 = (float)(tile & 0xf0) / 256.0f;
	constexpr float span = 16.0f / 256.0f;
	std::int32_t uvBits[2][2];
	{
		const float uv[2][2] = {{u0 + 0.0f * span, u0 + 1.0f * span}, {v0 + 0.0f * span, v0 + 1.0f * span}};
		std::memcpy(uvBits, uv, sizeof(uvBits));
	}
	const int_t configuredMerge = DSI_GREEDY_MAX_MERGE;
	const bool allowPairs = configuredMerge >= 2;

	unsigned merged = 0;
	std::size_t out = startWord, in = startWord;
	while (in < raw.size())
	{
		const int reason = classifyQuad(raw.data() + in, uvBits, cc, originX, originY, originZ, fluidId);
		if (reason != 0)
		{
			if (out != in)
				std::memmove(raw.data() + out, raw.data() + in, kQuad * sizeof(std::int32_t));
			out += kQuad;
			in += kQuad;
			continue;
		}

		// Run of consecutive eligible same-height/color/brightness quads,
		// indexed onto a 16x16 local-cell grid so adjacency can be found
		// without re-scanning ChunkCache. Bounded to 256 cells == one section
		// layer, matching ps2MergeWaterTops's own bound.
		short cells[256];
		for (short &cell : cells)
			cell = -1;
		bool consumed[256] = {};
		unsigned count = 0;
		const int_t height = raw[in + 1];
		const int_t color = raw[in + 5];
		const int_t brightness = raw[in + 7];
		while (count < 256 && in + count * kQuad < raw.size())
		{
			const std::int32_t *p = raw.data() + in + count * kQuad;
			if (count &&
				(p[1] != height || p[5] != color || p[7] != brightness ||
				 classifyQuad(p, uvBits, cc, originX, originY, originZ, fluidId) != 0))
				break;
			const unsigned cellX = (unsigned)smallIntOfBits(p[0]); // whole 0..15 (classifyQuad())
			const unsigned cellZ = (unsigned)smallIntOfBits(p[2]);
			const unsigned cell = cellX + 16u * cellZ;
			if (cells[cell] >= 0)
				break; // duplicate/overlapping surface: barrier, matches PS2's own rule
			cells[cell] = (short)(count++);
		}

		for (unsigned q = 0; q < count; ++q)
		{
			if (consumed[q])
				continue;
			std::int32_t *p = raw.data() + in + q * kQuad;
			const int x = smallIntOfBits(p[0]);
			const int z = smallIntOfBits(p[2]);
			auto available = [&](int cx, int cz) -> int
			{
				if (cx >= 16 || cz >= 16)
					return -1;
				const int n = cells[cx + 16 * cz];
				return (n > (int)q && !consumed[n]) ? n : -1;
			};
			const int right = available(x + 1, z);
			const int below = available(x, z + 1);
			const int diagonal = available(x + 1, z + 1);
			int width = 1, depth = 1;
			if (allowPairs && right >= 0 && below >= 0 && diagonal >= 0)
			{
				consumed[right] = consumed[below] = consumed[diagonal] = true;
				width = depth = 2;
				merged += 3;
			}
			else if (allowPairs && right >= 0)
			{
				consumed[right] = true;
				width = 2;
				merged += 1;
			}
			else if (allowPairs && below >= 0)
			{
				consumed[below] = true;
				depth = 2;
				merged += 1;
			}

			if (width == 2 || depth == 2)
			{
				// Geometry stretches to cover the merged footprint; UV is left
				// untouched (still the single source tile's rect) -- see this
				// file's header comment on why (no DS hardware region-repeat).
				static const int cdx[4] = { 0, 0, 1, 1 };
				static const int cdz[4] = { 0, 1, 1, 0 };
				for (unsigned i = 0; i < 4; ++i)
				{
					std::int32_t *vtx = p + i * kStride;
					vtx[0] = kIntBits.bits[x + cdx[i] * width];
					vtx[2] = kIntBits.bits[z + cdz[i] * depth];
				}
			}

			if (raw.data() + out != p)
				std::memmove(raw.data() + out, p, kQuad * sizeof(std::int32_t));
			out += kQuad;
		}
		in += count * kQuad;
	}

	raw.resize(out);
	if (merged != 0)
	{
		MC_LOG_DEBUG("dsi", "water merge: pairs/squares removed=%u\n", merged);
	}
	return merged;
}

#endif // DSI_PLATFORM
