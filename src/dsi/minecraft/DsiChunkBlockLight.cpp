#ifdef DSI_PLATFORM

#include "dsi/world/DsiChunkBlockLight.h"

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/EnumSkyBlock.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/NibbleArray.h"

namespace
{
// What a cell takes off the light entering it: its opacity, at least 1.
std::uint8_t g_opacity[256];
// Its own emission.
std::uint8_t g_emission[256];
// Four ids of a column that cannot emit: air, and netherrack (most of a
// Nether chunk), read as one word.
std::uint32_t g_darkWord = 0u;
bool g_tablesReady = false;
typedef std::uint32_t __attribute__((__may_alias__)) IdWord;

void buildTables()
{
	for (int id = 0; id < 256; ++id)
	{
		int opacity = id < Block::BLOCK_REGISTRY_SIZE ? Block::lightOpacity[id] : 255;
		if (opacity < 1) opacity = 1;
		if (opacity > 15) opacity = 15;
		g_opacity[id] = static_cast<std::uint8_t>(opacity);
		int emission = id < Block::BLOCK_REGISTRY_SIZE ? Block::lightValue[id] : 0;
		if (emission < 0) emission = 0;
		if (emission > 15) emission = 15;
		g_emission[id] = static_cast<std::uint8_t>(emission);
	}
	g_darkWord = 0x01010101u * static_cast<std::uint32_t>(Block::netherrack->blockID & 0xff);
	g_tablesReady = true;
}
}

void DsiChunkBlockLight::begin()
{
	if (!g_tablesReady)
		buildTables();
	light.assign(32768u, 0);
	for (std::vector<std::uint16_t> &cells : level)
		cells.clear();
	scanColumn = 0;
	current = 15;
	cursor = 0;
	sectionLit = 0;
}

void DsiChunkBlockLight::release()
{
	std::vector<std::uint8_t>().swap(light);
	for (std::vector<std::uint16_t> &cells : level)
		std::vector<std::uint16_t>().swap(cells);
}

#if defined(__arm__)
__attribute__((target("arm")))
#endif
bool DsiChunkBlockLight::step(const byte_t *blocks, int_t cellBudget)
{
	const std::uint8_t *const ids = reinterpret_cast<const std::uint8_t *>(blocks);
	std::uint8_t *const lightAt = light.data();

	// The emitters, a column at a time.
	while (scanColumn < 256)
	{
		if (cellBudget <= 0)
			return false;
		cellBudget -= 8;
		const int_t x = scanColumn >> 4;
		const int_t z = scanColumn & 15;
		const std::uint8_t *column = ids + (scanColumn << 7);
		const bool wordAligned = (reinterpret_cast<std::uintptr_t>(column) & 3u) == 0u;
		for (int_t y = 0; y < 128; ++y)
		{
			if (wordAligned && (y & 3) == 0)
			{
				const std::uint32_t word = *reinterpret_cast<const IdWord *>(column + y);
				if (word == 0u || word == g_darkWord)
				{
					y += 3;
					continue;
				}
			}
			const int_t emission = g_emission[column[y]];
			if (emission == 0)
				continue;
			const int_t cell = y << 8 | z << 4 | x;
			lightAt[cell] = static_cast<std::uint8_t>(emission);
			sectionLit |= 1u << (y >> 4);
			// Queued only when a neighbour can take light from it (opacity
			// below its emission): the flood would find nothing to raise
			// around it. In the Nether that is the lava sea -- thousands of
			// lava cells a chunk between lava and netherrack, each read with
			// its six neighbours for nothing (HellLight, 8 ms a chunk in
			// log 97f835a0).
			const auto passes = [&](const std::uint8_t *at) __attribute__((always_inline)) {
				return g_opacity[*at] < emission;
			};
			if ((y < 127 && passes(column + y + 1)) || (y > 0 && passes(column + y - 1)) ||
				(z < 15 && passes(column + 128 + y)) || (z > 0 && passes(column - 128 + y)) ||
				(x < 15 && passes(column + 2048 + y)) || (x > 0 && passes(column - 2048 + y)))
				level[emission].push_back(static_cast<std::uint16_t>(cell));
		}
		++scanColumn;
	}

	while (current >= 2)
	{
		// A reference would go stale: a level only ever pushes to lower ones,
		// never to itself, so this vector does not move while it is read.
		const std::vector<std::uint16_t> &cells = level[current];
		const std::size_t count = cells.size();
		const std::uint16_t *const list = cells.data();
		while (cursor < count)
		{
			if (cellBudget-- <= 0)
				return false;
			const int_t cell = list[cursor++];
			if (lightAt[cell] != current)
				continue; // raised since by a brighter neighbour
			const int_t x = cell & 15;
			const int_t z = (cell >> 4) & 15;
			const int_t y = cell >> 8;
			const int_t block = x << 11 | z << 7 | y;
			const auto reach = [&](int_t neighbourCell, int_t neighbourBlock) __attribute__((always_inline))
			{
				const int_t value = current - g_opacity[ids[neighbourBlock]];
				if (value > lightAt[neighbourCell])
				{
					lightAt[neighbourCell] = static_cast<std::uint8_t>(value);
					level[value].push_back(static_cast<std::uint16_t>(neighbourCell));
					sectionLit |= 1u << (neighbourCell >> 12);
				}
			};
			if (y > 0) reach(cell - 256, block - 1);
			if (y < 127) reach(cell + 256, block + 1);
			if (z > 0) reach(cell - 16, block - 128);
			if (z < 15) reach(cell + 16, block + 128);
			if (x > 0) reach(cell - 1, block - 2048);
			if (x < 15) reach(cell + 1, block + 2048);
		}
		--current;
		cursor = 0;
	}
	return true;
}

void DsiChunkBlockLight::apply(Chunk *chunk) const
{
	if (chunk == nullptr || light.size() != 32768u)
		return;
	for (int_t s = 0; s < 8; ++s)
	{
		if ((sectionLit >> s & 1u) == 0u)
			continue;
		const std::uint8_t *slab = light.data() + (s << 12);
		ExtendedBlockStorage *section = chunk->getBlockStorageArray()[s];
		if (section == nullptr)
		{
			// An all-air slab with light in it: the first lit cell makes the
			// chunk create the section, the rest is written below.
			for (int_t n = 0; n < 4096; ++n)
			{
				if (slab[n] == 0)
					continue;
				chunk->setLightValue(EnumSkyBlock::Block, n & 15, (s << 4) + (n >> 8), (n >> 4) & 15, slab[n]);
				break;
			}
			section = chunk->getBlockStorageArray()[s];
			if (section == nullptr)
				continue;
		}
		std::vector<byte_t> &nibbles = section->getBlocklightArray().data;
		if (nibbles.size() != 2048u)
			continue;
		std::uint8_t *out = reinterpret_cast<std::uint8_t *>(nibbles.data());
		for (int_t n = 0; n < 2048; ++n)
			out[n] = static_cast<std::uint8_t>(slab[n * 2] | (slab[n * 2 + 1] << 4));
	}
}

#endif // DSI_PLATFORM
