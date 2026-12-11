#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Generated-chunk import into one 16x16x16 section, a word at a time, for the
// DSi's Chunk(World*, const byte_t*, ...) constructor ("BuildChunk").
//
// Logs 97705aae/ed893918: the byte-per-voxel loops (whatever their order) cost
// 15-17 ms a chunk, ~30 instructions for each of the ~20k solid voxels. Here,
// per z: the 16 source columns (16 aligned bytes each) are loaded as words; the
// block and random-tick counts come from a packed table (1 + tick << 16 per
// id), four bytes per word, reusing the previous word's sum when a word repeats
// (runs of stone or dirt, most of the underground); the 16x16 byte transpose
// into the section's rows is done 4x4 in registers and stored as words.
// Metadata, mostly zero, is only looked at for columns that have some, and only
// kept under a block, as the per-voxel loop did.
//
// Header-only and free of game types so the host test that checks it against
// the per-voxel loop can include it unchanged.
namespace DsiChunkImport
{
// source: the generator's buffer (index x << 11 | z << 7 | y), 4-aligned.
// metadata: same layout or nullptr. sectionBaseY: 0, 16, ... 112.
// counts: per id, 1 + (ticks on load) << 16 (0 for air).
// sectionBlocks/sectionMeta: the section's id array (y << 8 | z << 4 | x) and
// nibble array (two per byte, low nibble = even x), both zeroed; allocated by
// `allocate` the first time a z row holds a block (it returns false if the
// section stays empty). Returns blocks + (ticks << 16).
// metaColumns: nullptr, or the columns (bit x << 4 | z) whose metadata may be
// non-zero; the others are not read (32 KB of mostly zero bytes otherwise).
template <class Allocate>
std::uint32_t importSection(const std::uint8_t *source, const std::uint8_t *metadata, int sectionBaseY,
                            const std::uint32_t counts[256], Allocate allocate,
                            const std::uint32_t *metaColumns = nullptr)
{
	std::uint8_t *sectionBlocks = nullptr;
	std::uint8_t *sectionMeta = nullptr;
	std::uint32_t acc = 0;
	std::uint32_t lastWord = 0;
	std::uint32_t lastCount = 0;
	for (int z = 0; z < 16; ++z)
	{
		std::uint32_t col[16][4];
		std::uint32_t anyBlock = 0;
		for (int x = 0; x < 16; ++x)
		{
			const void *src = __builtin_assume_aligned(
				source + (static_cast<std::size_t>(x << 11 | z << 7) + static_cast<std::size_t>(sectionBaseY)), 4);
			std::memcpy(col[x], src, 16);
			anyBlock |= col[x][0] | col[x][1] | col[x][2] | col[x][3];
		}
		if (anyBlock == 0u)
			continue; // 16 x 16 air blocks
		if (sectionBlocks == nullptr && !allocate(sectionBlocks, sectionMeta))
			return 0;

		// The block and tick counts of a word (four cells), the last one kept:
		// counted in the transpose below, four words of a block at a time.
		auto countOf = [&](std::uint32_t w) -> std::uint32_t
		{
			if (w == 0u)
				return 0u;
			if (w != lastWord)
			{
				lastWord = w;
				lastCount = counts[w & 0xffu] + counts[(w >> 8) & 0xffu] +
				            counts[(w >> 16) & 0xffu] + counts[w >> 24];
			}
			return lastCount;
		};

		for (int xb = 0; xb < 4; ++xb)
		{
			for (int rb = 0; rb < 4; ++rb)
			{
				// a..d: columns 4xb..4xb+3, rows 4rb..4rb+3 (byte k = row 4rb+k).
				// rows[k]: row 4rb+k, columns 4xb..4xb+3.
				const std::uint32_t a = col[4 * xb][rb];
				const std::uint32_t b = col[4 * xb + 1][rb];
				const std::uint32_t c = col[4 * xb + 2][rb];
				const std::uint32_t d = col[4 * xb + 3][rb];
				if ((a | b | c | d) == 0u)
					continue;
				if (a == b && a == c && a == d && a == (a & 0xffu) * 0x01010101u)
				{
					acc += countOf(a) * 4u;
					// One id in all 16 cells (a run of stone, dirt or water):
					// every row of the transpose is that same word.
					std::uint8_t *row = sectionBlocks + (((4 * rb) << 8) | (z << 4) | (4 * xb));
					std::memcpy(__builtin_assume_aligned(row, 4), &a, 4);
					std::memcpy(__builtin_assume_aligned(row + 256, 4), &a, 4);
					std::memcpy(__builtin_assume_aligned(row + 512, 4), &a, 4);
					std::memcpy(__builtin_assume_aligned(row + 768, 4), &a, 4);
					continue;
				}
				acc += countOf(a) + countOf(b) + countOf(c) + countOf(d);
				const std::uint32_t t0 = (a & 0x00ff00ffu) | ((b & 0x00ff00ffu) << 8);
				const std::uint32_t t1 = ((a >> 8) & 0x00ff00ffu) | (b & 0xff00ff00u);
				const std::uint32_t t2 = (c & 0x00ff00ffu) | ((d & 0x00ff00ffu) << 8);
				const std::uint32_t t3 = ((c >> 8) & 0x00ff00ffu) | (d & 0xff00ff00u);
				const std::uint32_t rows[4] = {
					(t0 & 0xffffu) | (t2 << 16), (t1 & 0xffffu) | (t3 << 16),
					(t0 >> 16) | (t2 & 0xffff0000u), (t1 >> 16) | (t3 & 0xffff0000u)};
				for (int k = 0; k < 4; ++k)
				{
					if (rows[k] != 0u)
						std::memcpy(__builtin_assume_aligned(sectionBlocks +
							(((4 * rb + k) << 8) | (z << 4) | (4 * xb)), 4), &rows[k], 4);
				}
			}
		}

		if (metadata != nullptr)
		{
			for (int x = 0; x < 16; ++x)
			{
				if (metaColumns != nullptr && ((metaColumns[x >> 1] >> (((x & 1) << 4) | z)) & 1u) == 0u)
					continue;
				std::uint32_t m[4];
				std::memcpy(m, __builtin_assume_aligned(
					metadata + (static_cast<std::size_t>(x << 11 | z << 7) + static_cast<std::size_t>(sectionBaseY)), 4), 16);
				if ((m[0] | m[1] | m[2] | m[3]) == 0u)
					continue;
				for (int row = 0; row < 16; ++row)
				{
					const int shift = (row & 3) << 3;
					if (((col[x][row >> 2] >> shift) & 0xffu) == 0u)
						continue;
					const unsigned value = (m[row >> 2] >> shift) & 0xfu;
					if (value == 0u)
						continue;
					const int index = (row << 8) | (z << 4) | x;
					std::uint8_t &packed = sectionMeta[index >> 1];
					packed = (index & 1) != 0
						? static_cast<std::uint8_t>((packed & 0x0fu) | (value << 4))
						: static_cast<std::uint8_t>((packed & 0xf0u) | value);
				}
			}
		}
	}
	return acc;
}

// The highest block of a column (128 bytes, 4-aligned) whose flags have bit 1
// (blocks light), or -1: the value the per-voxel loop left in the height map,
// which wrote every such block bottom-up.
inline int topLightBlocker(const std::uint8_t *column, int height, const std::uint8_t flags[256])
{
	int word = height / 4 - 1;
	// Air above the terrain, 16 bytes at a time.
	while (word >= 3)
	{
		std::uint32_t q[4];
		std::memcpy(q, __builtin_assume_aligned(column + (word - 3) * 4, 4), 16);
		if ((q[0] | q[1] | q[2] | q[3]) != 0u)
			break;
		word -= 4;
	}
	for (; word >= 0; --word)
	{
		std::uint32_t v;
		std::memcpy(&v, __builtin_assume_aligned(column + word * 4, 4), 4);
		if (v == 0u)
			continue;
		for (int k = 3; k >= 0; --k)
		{
			if (flags[(v >> (k << 3)) & 0xffu] & 2)
				return word * 4 + k;
		}
	}
	return -1;
}
} // namespace DsiChunkImport
