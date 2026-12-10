#include "ExtendedBlockStorage.h"

#include <cstring>
#include <stdexcept>
#include <utility>

#include "Block.h"
#include "platform/PlatformTuning.h"

namespace
{
	constexpr int_t kCurrentBlockRegistrySize =
		(int_t)(sizeof(Block::blocksList) / sizeof(Block::blocksList[0]));
}

#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
// The inline normalizeStoredBlockId() in the header hardcodes this bound.
static_assert(Block::BLOCK_REGISTRY_SIZE == 256,
              "ExtendedBlockStorage::normalizeStoredBlockId assumes a 256-entry console registry");
#endif

static std::uint32_t s_dsiNextStorageUid = 1;

ExtendedBlockStorage::ExtendedBlockStorage(int_t yBaseIn)
	: yBase(yBaseIn)
	, blockRefCount(0)
	, tickRefCount(0)
	, blockLSBArray((size_t)BLOCK_COUNT, 0)
	, blockMSBArray(nullptr)
#if defined(DSI_PLATFORM)
	// All zero, and holding no bytes until something else is written (see
	// NibbleArray::isUniform()): 6 KB a new section did not allocate.
	, blockMetadataArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
	, blocklightArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
	, skylightArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
#else
	, blockMetadataArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
	, blocklightArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
	, skylightArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
#endif
{
	dsiUid = s_dsiNextStorageUid++;
}

int_t ExtendedBlockStorage::compactNibbleArrays()
{
	int_t uniform = 0;
	if (blockMetadataArray.compact())
		++uniform;
	else
		blockMetadataArray.compactTwoValues(); // 512 B instead of 2 KB when it holds two values
	uniform += blocklightArray.compact() ? 1 : 0;
	uniform += skylightArray.compact() ? 1 : 0;
	return uniform;
}

ExtendedBlockStorage::ExtendedBlockStorage(int_t yBaseIn, std::vector<byte_t> blockLSB,
	std::unique_ptr<NibbleArray> blockMSB, NibbleArray metadata,
	NibbleArray blocklight, NibbleArray skylight)
	: yBase(yBaseIn)
	, blockRefCount(0)
	, tickRefCount(0)
	, blockLSBArray(std::move(blockLSB))
	, blockMSBArray(std::move(blockMSB))
	, blockMetadataArray(std::move(metadata))
	, blocklightArray(std::move(blocklight))
	, skylightArray(std::move(skylight))
{
	dsiUid = s_dsiNextStorageUid++;
	validateBlockArraySize(blockLSBArray);
	if (blockMSBArray != nullptr)
		validateNibbleArraySize(*blockMSBArray);
	validateNibbleArraySize(blockMetadataArray);
	validateNibbleArraySize(blocklightArray);
	validateNibbleArraySize(skylightArray);
}

bool ExtendedBlockStorage::allIdsIn(const bool table[256]) const
{
#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
	{
		for (unsigned k = 0; k < idPaletteSize; ++k)
			if (!table[idPalette[k]])
				return false;
		return true;
	}
#endif
	if (const byte_t *ids = plainBlockIds())
	{
		// 16 cells per test, their flags ANDed without a branch each: a
		// buried section passes all 4096, and the per-cell compare and
		// branch were half of what that cost.
		const ubyte_t *c = reinterpret_cast<const ubyte_t *>(ids);
		for (int_t i = 0; i < BLOCK_COUNT; i += 16, c += 16)
		{
			unsigned all = 1u;
			for (int_t k = 0; k < 16; k += 4)
				all &= static_cast<unsigned>(table[c[k]]) & static_cast<unsigned>(table[c[k + 1]]) &
					static_cast<unsigned>(table[c[k + 2]]) & static_cast<unsigned>(table[c[k + 3]]);
			if (all == 0u)
				return false;
		}
		return true;
	}
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
	{
		const int_t id = idAtIndex(i);
		if (id < 0 || id > 255 || !table[id])
			return false;
	}
	return true;
}

#if defined(DSI_NTR_BUILD)
#include <cstdlib>
#include <new>

unsigned ExtendedBlockStorage::s_packFailures = 0;
const ubyte_t ExtendedBlockStorage::s_zeroCell[1] = {0};

namespace
{
// Smallest packLog whose cells hold `count` palette slots: 3 (no cells) for one.
int packLogFor(unsigned count)
{
	return count <= 1 ? 3 : count <= 2 ? 0 : count <= 4 ? 1 : count <= 8 ? 4 : 2;
}
// Bytes of a packed array of width lg (packLog 3 has none).
size_t packBytesFor(int lg)
{
	return lg == 4 ? (size_t)(4096 * 3 / 8) : lg < 3 ? (size_t)(4096 >> (3 - lg)) : 0u;
}
}

// Fills `out` (BLOCK_COUNT << lg >> 3 bytes) with the slot of each id.
static void packCells(ubyte_t *out, int lg, const ubyte_t *slots /* one per block */, int_t blockCount)
{
	const unsigned perByteLog = 3u - (unsigned)lg;
	const int_t perByte = 1 << perByteLog;
	for (int_t i = 0, o = 0; i < blockCount; i += perByte, ++o)
	{
		unsigned v = 0;
		for (int_t k = 0; k < perByte; ++k)
			v |= (unsigned)slots[i + k] << (k << lg);
		out[o] = (ubyte_t)v;
	}
}

// Packs 256 slots (cells base..base+255) into `out` of width lg, planar for 4.
static void packSlots(ubyte_t *out, int lg, const ubyte_t *slots, int_t base)
{
	if (lg == 4)
	{
		ubyte_t low[256], high[256];
		for (int_t k = 0; k < 256; ++k)
		{
			low[k] = (ubyte_t)(slots[k] & 3u);
			high[k] = (ubyte_t)((slots[k] >> 2) & 1u);
		}
		packCells(out + (size_t)(base >> 2), 1, low, 256);
		packCells(out + (size_t)(4096 >> 2) + (size_t)(base >> 3), 0, high, 256);
		return;
	}
	packCells(out + (size_t)(base >> (3 - lg)), lg, slots, 256);
}

bool ExtendedBlockStorage::packIds()
{
	if (packLog >= 0 || blockMSBArray != nullptr || blockLSBArray.size() != (size_t)BLOCK_COUNT)
		return false;
	ubyte_t palette[16];
	unsigned count = 0;
	ubyte_t slotOf[256];
	std::memset(slotOf, 0xff, sizeof(slotOf));
	// byte_t is int8_t: every id goes through ubyte_t before it indexes anything.
	const ubyte_t *ids = reinterpret_cast<const ubyte_t *>(blockLSBArray.data());
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
	{
		const ubyte_t id = ids[i];
		if (slotOf[id] == 0xff)
		{
			if (count == 16)
				return false;
			slotOf[id] = (ubyte_t)count;
			palette[count++] = id;
		}
	}
	const int lg = packLogFor(count);
	std::unique_ptr<ubyte_t[]> packed;
	if (lg != 3)
	{
		// 512 B, 1 KB, 1.5 KB or 2 KB, or leave the section as it is.
		packed.reset(new (std::nothrow) ubyte_t[packBytesFor(lg)]);
		if (!packed)
			return false;
		// Slots in place over a stack row-by-row would need a 4 KB temporary;
		// build them in chunks of 256 instead.
		ubyte_t slots[256];
		for (int_t base = 0; base < BLOCK_COUNT; base += 256)
		{
			for (int_t k = 0; k < 256; ++k)
				slots[k] = slotOf[ids[base + k]];
			packSlots(packed.get(), lg, slots, base);
		}
	}
	std::memcpy(idPalette, palette, count);
	for (unsigned k = count; k < 16; ++k)
		idPalette[k] = 0;
	idPaletteSize = (ubyte_t)count;
	packedIds = std::move(packed);
	setPackLog(lg);
	// Self-check before the plain bytes are let go: every row through unpackRow() and a
	// stride of cells through getExtBlockID() must read back what was packed. A section
	// that does not stays plain (and the failures are counted for the memdiag line).
	bool ok = true;
	byte_t row[16];
	for (int_t r = 0; r < BLOCK_COUNT / 16 && ok; ++r)
	{
		unpackRow(r, row);
		ok = std::memcmp(row, blockLSBArray.data() + (size_t)r * 16u, 16u) == 0;
	}
	for (int_t i = 0; i < BLOCK_COUNT && ok; i += 7)
		ok = getExtBlockID(i & 15, i >> 8, (i >> 4) & 15) == (int_t)ids[i];
	if (!ok)
	{
		packedIds.reset();
		setPackLog(-1);
		idPaletteSize = 0;
		++s_packFailures;
		return false;
	}
	std::vector<byte_t>().swap(blockLSBArray);
	return true;
}

// The palette outgrew the cells (packLog 3 -> 0 -> 1 -> 2): re-pack the same
// slots one width up. False (and nothing changed) if the bigger array cannot be had.
bool ExtendedBlockStorage::widenPacked()
{
	// 3 -> 0 -> 1 -> 4 (three bits) -> 2.
	const int lg = packLog == 3 ? 0 : packLog == 0 ? 1 : packLog == 1 ? 4 : packLog == 4 ? 2 : 5;
	if (lg > 4)
		return false;
	std::unique_ptr<ubyte_t[]> packed(new (std::nothrow) ubyte_t[packBytesFor(lg)]);
	if (!packed)
		return false;
	ubyte_t slots[256];
	for (int_t base = 0; base < BLOCK_COUNT; base += 256)
	{
		for (int_t k = 0; k < 256; ++k)
			slots[k] = (ubyte_t)packedSlotAt(base + k); // packLog 3 reads slot 0
		packSlots(packed.get(), lg, slots, base);
	}
	packedIds = std::move(packed);
	setPackLog(lg);
	return true;
}

void ExtendedBlockStorage::unpackIds()
{
	if (packLog < 0)
		return;
	std::vector<byte_t> plain((size_t)BLOCK_COUNT);
	for (int_t r = 0; r < BLOCK_COUNT / 16; ++r)
		unpackRow(r, plain.data() + (size_t)r * 16u);
	blockLSBArray = std::move(plain);
	packedIds.reset();
	setPackLog(-1);
	idPaletteSize = 0;
}

void ExtendedBlockStorage::unpackRow(int_t row, byte_t *dst16) const
{
	switch (packLog)
	{
	case 3:
		std::memset(dst16, (int)idPalette[0], 16);
		return;
	case 4:
	{
		const ubyte_t *low = packedIds.get() + (size_t)(row << 2);
		const ubyte_t *high = packedIds.get() + kPlanarHighOffset + (size_t)(row << 1);
		const unsigned h = (unsigned)high[0] | ((unsigned)high[1] << 8);
		for (int_t k = 0; k < 4; ++k)
		{
			const unsigned b = low[k];
			const unsigned hb = h >> (k * 4);
			dst16[k * 4] = (byte_t)idPalette[(b & 3u) | ((hb & 1u) << 2)];
			dst16[k * 4 + 1] = (byte_t)idPalette[((b >> 2) & 3u) | ((hb & 2u) << 1)];
			dst16[k * 4 + 2] = (byte_t)idPalette[((b >> 4) & 3u) | (hb & 4u)];
			dst16[k * 4 + 3] = (byte_t)idPalette[((b >> 6) & 3u) | ((hb >> 1) & 4u)];
		}
		return;
	}
	case 2:
	{
		const ubyte_t *src = packedIds.get() + (size_t)(row << 3);
		for (int_t k = 0; k < 8; ++k)
		{
			const unsigned b = src[k]; // unsigned: a signed byte >> 4 indexed the palette negatively
			dst16[k * 2] = (byte_t)idPalette[b & 15u];
			dst16[k * 2 + 1] = (byte_t)idPalette[(b >> 4) & 15u];
		}
		return;
	}
	case 1:
	{
		const ubyte_t *src = packedIds.get() + (size_t)(row << 2);
		for (int_t k = 0; k < 4; ++k)
		{
			const unsigned b = src[k];
			dst16[k * 4] = (byte_t)idPalette[b & 3u];
			dst16[k * 4 + 1] = (byte_t)idPalette[(b >> 2) & 3u];
			dst16[k * 4 + 2] = (byte_t)idPalette[(b >> 4) & 3u];
			dst16[k * 4 + 3] = (byte_t)idPalette[(b >> 6) & 3u];
		}
		return;
	}
	default:
	{
		const ubyte_t *src = packedIds.get() + (size_t)(row << 1);
		const byte_t p0 = (byte_t)idPalette[0], p1 = (byte_t)idPalette[1];
		for (int_t k = 0; k < 2; ++k)
		{
			const unsigned b = src[k];
			for (int_t j = 0; j < 8; ++j)
				dst16[k * 8 + j] = ((b >> j) & 1u) ? p1 : p0;
		}
		return;
	}
	}
}

const std::vector<byte_t> &ExtendedBlockStorage::readBlockIds() const
{
	if (packLog < 0)
		return blockLSBArray;
	static std::vector<byte_t> s_scratch;
	if (s_scratch.size() != (size_t)BLOCK_COUNT)
		s_scratch.assign((size_t)BLOCK_COUNT, 0);
	for (int_t r = 0; r < BLOCK_COUNT / 16; ++r)
		unpackRow(r, s_scratch.data() + (size_t)r * 16u);
	return s_scratch;
}
#endif

void ExtendedBlockStorage::setExtBlockID(int_t x, int_t y, int_t z, int_t blockId)
{
	dsiNoteWrite(x, y, z);
	blockId = normalizeStoredBlockId(blockId);
	int_t oldBlockId = getExtBlockID(x, y, z);

	if (oldBlockId == 0 && blockId != 0)
	{
		++blockRefCount;
		if (isRandomTickBlock(blockId))
			++tickRefCount;
	}
	else if (oldBlockId != 0 && blockId == 0)
	{
		--blockRefCount;
		if (isRandomTickBlock(oldBlockId))
			--tickRefCount;
	}
	else
	{
		const bool oldNeedsRandomTick = isRandomTickBlock(oldBlockId);
		const bool newNeedsRandomTick = isRandomTickBlock(blockId);
		if (oldNeedsRandomTick && !newNeedsRandomTick)
			--tickRefCount;
		else if (!oldNeedsRandomTick && newNeedsRandomTick)
			++tickRefCount;
	}

#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
	{
		// A packed section takes the write into its palette while there is
		// room, widening the cells when the new slot does not fit them.
		if (blockId <= 255)
		{
			unsigned slot = 0;
			while (slot < idPaletteSize && idPalette[slot] != (ubyte_t)blockId)
				++slot;
			bool fits = slot < idPaletteSize;
			if (!fits && idPaletteSize < 16)
			{
				const int need = packLogFor(idPaletteSize + 1u);
				fits = true;
				while (packLog != need && fits)
					fits = widenPacked();
				if (fits)
					idPalette[idPaletteSize++] = (ubyte_t)blockId;
			}
			if (fits)
			{
				if (packLog == 4)
				{
					const int_t index = getStorageIndex(x, y, z);
					ubyte_t &low = packedIds[(size_t)(index >> 2)];
					const unsigned lowShift = (unsigned)(index & 3) << 1;
					low = (ubyte_t)((low & ~(3u << lowShift)) | ((slot & 3u) << lowShift));
					ubyte_t &high = packedIds[kPlanarHighOffset + (size_t)(index >> 3)];
					const unsigned bit = 1u << (index & 7);
					high = (ubyte_t)(((slot >> 2) & 1u) ? (high | bit) : (high & ~bit));
				}
				else if (packLog < 3)
				{
					const int lg = packLog;
					const unsigned perByteLog = 3u - (unsigned)lg;
					const int_t index = getStorageIndex(x, y, z);
					ubyte_t &cell = packedIds[(size_t)(index >> perByteLog)];
					const unsigned shift = (unsigned)(index & ((1 << perByteLog) - 1)) << lg;
					const unsigned mask = ((1u << (1u << lg)) - 1u) << shift;
					cell = (ubyte_t)((cell & ~mask) | (slot << shift));
				}
				return;
			}
		}
		unpackIds();
	}
#endif
	blockLSBArray[(size_t)getStorageIndex(x, y, z)] = (byte_t)(blockId & 0xff);
	if (blockId > 255)
	{
		if (blockMSBArray == nullptr)
			createBlockMSBArray();
		blockMSBArray->set(x, y, z, (blockId & 0xf00) >> 8);
	}
	else if (blockMSBArray != nullptr)
	{
		blockMSBArray->set(x, y, z, 0);
	}
}

bool ExtendedBlockStorage::getIsEmpty() const
{
	return blockRefCount == 0;
}

bool ExtendedBlockStorage::getNeedsRandomTick() const
{
	return tickRefCount > 0;
}

int_t ExtendedBlockStorage::getYLocation() const
{
	return yBase;
}

void ExtendedBlockStorage::func_48708_d()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockRefCount = 0;
	tickRefCount = 0;

#if PLATFORM_FAST_BLOCK_COUNT_SCAN
	if (blockMSBArray == nullptr)
	{
		// Anvil stores X contiguously; avoid coordinate lookups and strided reads.
		for (byte_t &value : blockLSBArray)
		{
			const int_t blockId = value & 0xff;
			if (blockId == 0)
				continue;
			if (blockId < kCurrentBlockRegistrySize && !isKnownBlockId(blockId))
			{
				value = 0;
				continue;
			}
			++blockRefCount;
			if (isRandomTickBlock(blockId))
				++tickRefCount;
		}
		return;
	}
#endif

	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t y = 0; y < 16; ++y)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				int_t blockId = getExtBlockID(x, y, z);
				if (blockId <= 0)
					continue;

				if (blockId < kCurrentBlockRegistrySize && !isKnownBlockId(blockId))
				{
					blockLSBArray[(size_t)getStorageIndex(x, y, z)] = 0;
					if (blockMSBArray != nullptr)
						blockMSBArray->set(x, y, z, 0);
					continue;
				}

				++blockRefCount;
				if (isRandomTickBlock(blockId))
					++tickRefCount;
			}
		}
	}
}

void ExtendedBlockStorage::setBulkBlockCounts(int_t blockCount, int_t randomTickCount)
{
	if (blockCount < 0 || blockCount > BLOCK_COUNT || randomTickCount < 0 || randomTickCount > blockCount)
		throw std::invalid_argument("ExtendedBlockStorage bulk block counts are out of range");
	blockRefCount = blockCount;
	tickRefCount = randomTickCount;
}

void ExtendedBlockStorage::recalculateBlockCounts()
{
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockRefCount = 0;
	tickRefCount = 0;

	if (blockMSBArray == nullptr)
	{
		for (byte_t value : blockLSBArray)
		{
			const int_t blockId = value & 0xff;
			if (blockId == 0)
				continue;

			++blockRefCount;
			if (isRandomTickBlock(blockId))
				++tickRefCount;
		}
		return;
	}

	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t y = 0; y < 16; ++y)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				const int_t blockId = getExtBlockID(x, y, z);
				if (blockId == 0)
					continue;

				++blockRefCount;
				if (isRandomTickBlock(blockId))
					++tickRefCount;
			}
		}
	}
}

void ExtendedBlockStorage::func_48711_e()
{
}

int_t ExtendedBlockStorage::func_48700_f() const
{
	return blockRefCount;
}

std::vector<byte_t> &ExtendedBlockStorage::func_48692_g()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds(); // the caller may write the bytes
#endif
	return blockLSBArray;
}

const std::vector<byte_t> &ExtendedBlockStorage::func_48692_g() const
{
#if defined(DSI_NTR_BUILD)
	return readBlockIds();
#else
	return blockLSBArray;
#endif
}

void ExtendedBlockStorage::func_48715_h()
{
	blockMSBArray.reset();
}

NibbleArray *ExtendedBlockStorage::getBlockMSBArray()
{
	dsiNoteBulkWrite();
	return blockMSBArray.get();
}

const NibbleArray *ExtendedBlockStorage::getBlockMSBArray() const
{
	return blockMSBArray.get();
}

NibbleArray &ExtendedBlockStorage::func_48697_j()
{
	dsiNoteBulkWrite();
	// The caller may work on the bytes themselves.
	blockMetadataArray.materialize();
	return blockMetadataArray;
}

const NibbleArray &ExtendedBlockStorage::func_48697_j() const
{
	return blockMetadataArray;
}

NibbleArray &ExtendedBlockStorage::getBlocklightArray()
{
	dsiNoteBulkWrite();
	// The caller may work on the bytes themselves.
	blocklightArray.materialize();
	return blocklightArray;
}

const NibbleArray &ExtendedBlockStorage::getBlocklightArray() const
{
	return blocklightArray;
}

NibbleArray &ExtendedBlockStorage::getSkylightArray()
{
	dsiNoteBulkWrite();
	// The caller may work on the bytes themselves.
	skylightArray.materialize();
	return skylightArray;
}

const NibbleArray &ExtendedBlockStorage::getSkylightArray() const
{
	return skylightArray;
}

void ExtendedBlockStorage::setBlockLSBArray(std::vector<byte_t> bytes)
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	packedIds.reset();
	setPackLog(-1);
	idPaletteSize = 0;
#endif
	validateBlockArraySize(bytes);
	blockLSBArray = std::move(bytes);
}

void ExtendedBlockStorage::setBlockMSBArray(std::unique_ptr<NibbleArray> array)
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	if (array != nullptr)
		unpackIds();
#endif
	if (array != nullptr)
		validateNibbleArraySize(*array);
	blockMSBArray = std::move(array);
}

void ExtendedBlockStorage::setBlockMetadataArray(NibbleArray array)
{
	dsiNoteBulkWrite();
	validateNibbleArraySize(array);
	blockMetadataArray = std::move(array);
}

void ExtendedBlockStorage::setBlocklightArray(NibbleArray array)
{
	dsiNoteBulkWrite();
	validateNibbleArraySize(array);
	blocklightArray = std::move(array);
}

void ExtendedBlockStorage::setSkylightArray(NibbleArray array)
{
	dsiNoteBulkWrite();
	validateNibbleArraySize(array);
	skylightArray = std::move(array);
}

NibbleArray *ExtendedBlockStorage::createBlockMSBArray()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockMSBArray = std::make_unique<NibbleArray>(BLOCK_COUNT, NIBBLE_DEPTH_BITS);
	return blockMSBArray.get();
}

bool ExtendedBlockStorage::isRandomTickBlock(int_t blockId)
{
	return isKnownBlockId(blockId) && Block::tickOnLoad[blockId];
}

bool ExtendedBlockStorage::isKnownBlockId(int_t blockId)
{
	return blockId > 0
		&& blockId < kCurrentBlockRegistrySize
		&& Block::blocksList[blockId] != nullptr;
}

void ExtendedBlockStorage::validateBlockArraySize(const std::vector<byte_t> &bytes)
{
	if (bytes.size() != (size_t)BLOCK_COUNT)
		throw std::invalid_argument("ExtendedBlockStorage block array must contain 4096 entries");
}

void ExtendedBlockStorage::validateNibbleArraySize(const NibbleArray &array)
{
	if (array.data.size() != (size_t)(BLOCK_COUNT >> 1) && !array.isUniform() && !array.isTwoValue())
		throw std::invalid_argument("ExtendedBlockStorage nibble array must contain 2048 bytes");
}
