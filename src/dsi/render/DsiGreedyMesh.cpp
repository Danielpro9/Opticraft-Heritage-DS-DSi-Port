#include "dsi/render/DsiGreedyMesh.h"

#ifdef DSI_PLATFORM

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

#include "net/minecraft/src/BiomeGenBase.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/BlockLeaves.h"
#include "net/minecraft/src/BlockMycelium.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ChunkCache.h"
#include "net/minecraft/src/Config.h"
#include "net/minecraft/src/ConnectedTextures.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "client/Minecraft.h"
#include "net/minecraft/src/Tessellator.h"
#include "dsi/render/DsiBlockRenderInfo.h"
#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/BlockFluid.h"
#include "net/minecraft/src/CustomColorizer.h"

namespace
{
// See dsi_set_greedy_max_merge_override()'s own comment (DsiGreedyMesh.h).
int g_dsiGreedyMaxMergeOverride = -1;

struct FaceKey
{
	int_t texture;
	int_t brightness;
	unsigned char red;
	unsigned char green;
	unsigned char blue;
	bool valid;
};

static bool isOpaqueBlockId(int_t id)
{
	if (id <= 0 || id >= Block::BLOCK_REGISTRY_SIZE)
		return false;

	Block *block = Block::blocksList[id];
	if (block == nullptr)
		return false;
	if (Block::staticOpaqueCubeLookupSafe[id])
		return Block::opaqueCubeLookup[id];
	return block->isOpaqueCube();
}

// Matches Ps2GreedyMesh.cpp's SectionReader::isOpaque: a position outside a
// resident chunk column counts as opaque so a section at the edge of loaded
// terrain never merges a face into an unstreamed neighbour.
static bool isOpaque(ChunkCache &cc, int_t x, int_t y, int_t z)
{
	if (y >= 0 && y < Chunk::WORLD_HEIGHT && !cc.hasResidentChunkAtBlock(x, z))
		return true;

	return isOpaqueBlockId(cc.getBlockId(x, y, z));
}

// red, green, blue and valid share one aligned word: compared as one (a's
// valid set and the words equal means b's is set too).
static_assert(offsetof(FaceKey, red) % 4 == 0 && offsetof(FaceKey, valid) == offsetof(FaceKey, red) + 3,
	"FaceKey colour/valid word");
static inline std::uint32_t faceKeyColourWord(const FaceKey &k)
{
	std::uint32_t w;
	std::memcpy(&w, &k.red, sizeof(w));
	return w;
}
static bool sameKey(const FaceKey &a, const FaceKey &b)
{
	return a.valid && a.texture == b.texture && a.brightness == b.brightness &&
	       faceKeyColourWord(a) == faceKeyColourWord(b);
}

// A section's block ids and the answers that depend only on them, read once per
// build instead of once per face direction per cell.
//
// A section build asks ChunkCache::getBlockId() for the cell itself and, for
// every non-air cell, for its neighbour: 6 face directions x 4096 cells, so
// ~25 000 cell reads plus ~one neighbour read per solid cell, ~50 000 virtual-
// free but bounds-checked, multi-indirection lookups per section -- an
// estimated 20ms+ of the ~30-40ms a section takes on this ARM9, which is also
// what a placed or broken block waits for before it shows (log 75d09a53: half
// a second to a second). The ids are read here into an 18x18x18 byte slab (the
// section plus a one-block border) and everything else reads the slab.
//
// Built when a section's build starts (face 0, first slice -- which is also
// where every restart begins, so an edit always refetches) and kept across the
// calls that finish that build. Several builds can be in flight at once, so
// there is a small pool keyed by the section's origin; a call that finds no
// slab for its section (evicted) refills one. The border cells outside any
// resident chunk are marked kNotResident, which counts as opaque exactly like
// isOpaque() above treats them. The per-id tables (greedy cube? opaque?) are
// computed with the slab so a Fancy/Better-Grass switch is seen by the next
// build, like the per-call checks they replace.
constexpr int kSlabSide = 18;
constexpr std::uint8_t kNotResident = 255;
} // namespace
// What biome colours read (the world, its loaded chunks, the renderers and the
// textures): bumped by dsi_fluid_color_context() when any of it changes.
static unsigned g_fluidColorEpoch = 1;
namespace
{
struct SectionSlab
{
	bool valid = false;
	// Filled ahead of the build's first face by dsi_greedy_prepare_section():
	// that face's own "a build starts, read the blocks again" is already done.
	bool prepared = false;
	int_t ox = 0, oy = 0, oz = 0;
	// The per-id tables' settings when the slab was filled (slabTableSignature()):
	// a later build of the same section reuses the slab only under the same ones.
	unsigned tableSignature = 0;
	// The biome colour state the tints and the grid below were worked out
	// under (g_fluidColorEpoch, smooth biomes): kept across builds of the
	// section, and shared with the sections above and below it, while both stand.
	unsigned biomeEpoch = 0;
	bool biomeSmooth = false;
	unsigned int lastUse = 0;
	alignas(4) std::uint8_t ids[kSlabSide * kSlabSide * kSlabSide];
	bool greedy[256];
	bool opaque[256];
	unsigned char cellFlags[256]; // DSI_CELL_* (DsiGreedyMesh.h)
	// Which cells can produce a face, per direction, as bit rows: a greedy cube
	// whose neighbour on that side is not opaque -- exactly makeFaceKey()'s
	// two early outs, from the same tables, so a cell outside these bits is one
	// makeFaceKey() would have rejected. Faces 0-3: [face][y][z], bit x. Faces
	// 4-5 (the slice runs along x): [face][x][y], bit z. Local section coords.
	std::uint16_t exposed[6][16][16];
	// Per face, bit s set when slice s has any exposed face (the slice walk
	// skips the others without reading their 16 rows).
	std::uint16_t sliceAny[6];
	// Biome tint per (x, z) column of the section (-1 = not computed yet); see
	// makeFaceKey().
	mutable int_t grassTint[256];
	mutable int_t foliageTint[256];
	// Biome grass/foliage colour per column of the slab ([lz][lx], the section
	// plus a one-column border), filled on the first tint a build needs: the
	// 3x3 smooth-biome average of every column then reads these instead of
	// nine biome lookups per column (an ARM-emulated profile of a surface
	// section build: ~300k of its ~1.8M instructions were those lookups).
	mutable bool biomeReady;
	mutable bool biomeUniform; // one biome over the whole grid: every tint is its colour
	mutable int_t biomeGrass[kSlabSide * kSlabSide];
	mutable int_t biomeFoliage[kSlabSide * kSlabSide];

	// Per section row (local y, z), bit x, for the per-block pass (see
	// DsiGreedySectionView): cells it has to visit in pass 0 / pass 1, and the
	// simple opaque cubes it records for the occlusion map.
	std::uint16_t rowDrawable[2][16][16];
	std::uint16_t rowSimpleOpaque[16][16];

	// Layout [ly][lz][lx] (lx fastest): the storages' own row order, so a row of
	// 16 ids is one copy.
	inline std::uint8_t at(int_t x, int_t y, int_t z) const
	{
		return ids[((y - oy + 1) * kSlabSide + (z - oz + 1)) * kSlabSide + (x - ox + 1)];
	}
};
// 2 on the 4 MB console (~16 KB of static memory per slab is half the budget
// of everything else that file keeps).
#ifdef DSI_NTR_BUILD
SectionSlab g_slabs[2];
#else
SectionSlab g_slabs[4];
#endif
unsigned int g_slabClock = 0;

// a[i] bit j -> a[j] bit i, for a 16x16 bit matrix (row i = a[i], column j =
// bit j): the usual block-swap transpose (8x8 blocks down to 1x1), with rows
// i and i + 8 sharing a 32-bit word so every step works on two rows at once.
static void transposeBits16(std::uint16_t a[16])
{
	std::uint32_t w[8];
	for (int_t i = 0; i < 8; ++i)
		w[i] = static_cast<std::uint32_t>(a[i]) | static_cast<std::uint32_t>(a[i + 8]) << 16;
	// 8x8 blocks: row i's high byte <-> row i + 8's low byte (bits 8-15 <-> 16-23).
	for (int_t i = 0; i < 8; ++i)
	{
		const std::uint32_t t = (w[i] ^ (w[i] >> 8)) & 0x0000FF00u;
		w[i] ^= t | (t << 8);
	}
	// 4x4, 2x2, 1x1 blocks: between words i and i + width (rows i/i + width
	// and their + 8 twins), bits shifted by width.
	std::uint32_t mask = 0x0F0F0F0Fu;
	for (int_t width = 4; width != 0; width >>= 1, mask ^= mask << width)
	{
		for (int_t k = 0; k < 8; k = (k + width + 1) & ~width)
		{
			const std::uint32_t t = ((w[k] >> width) ^ w[k + width]) & mask;
			w[k + width] ^= t;
			w[k] ^= t << width;
		}
	}
	for (int_t i = 0; i < 8; ++i)
	{
		a[i] = static_cast<std::uint16_t>(w[i]);
		a[i + 8] = static_cast<std::uint16_t>(w[i] >> 16);
	}
}

// Per id answers for dsi_section_buried(), refreshed when the leaves' opacity
// (graphics level) changes, the only setting isOpaqueBlockId() reads.
bool sectionBuriedImpl(ChunkCache &cc, int ox, int oy, int oz)
{
	static struct
	{
		bool valid = false;
		unsigned signature = 0;
		bool inside[256];  // opaque simple cube, no tile entity: allowed inside
		bool opaque[256];  // opaque (a neighbour's cell)
	} t;
	const unsigned signature = (Block::leaves != nullptr && static_cast<Block *>(Block::leaves)->isOpaqueCube()) ? 1u : 2u;
	if (!t.valid || t.signature != signature)
	{
		t.inside[0] = false;
		t.opaque[0] = false;
		for (int_t id = 1; id < 256; ++id)
		{
			const bool opaque = id != kNotResident && isOpaqueBlockId(id);
			t.opaque[id] = opaque;
			t.inside[id] = opaque && id < Block::BLOCK_REGISTRY_SIZE && Block::blocksList[id] != nullptr &&
				dsiGetBlockRenderInfo(id).simpleOpaqueCube && !Block::isBlockContainer[id];
		}
		t.signature = signature;
		t.valid = true;
	}

	if (oy < 16 || oy + 16 >= Chunk::WORLD_HEIGHT)
		return false; // floor/ceiling neighbours are air
	if (!cc.hasResidentChunkAtBlock(ox, oz))
		return false;
	const ExtendedBlockStorage *self = cc.getResidentBlockStorageAt(ox, oy, oz);
	if (self == nullptr || self->getIsEmpty())
		return false;
	// Packed sections too (plain DS: most sections underground are, 4 bits a
	// block): their palette answers for every cell. Only plain ones used to be
	// looked at, so on the DS no buried section was ever skipped and each went
	// through all six greedy directions to find no face.
	if (!self->allIdsIn(t.inside))
		return false;

	// Far side of each face. Layer index [y << 8 | z << 4 | x] of the
	// neighbouring storage; a missing storage in a resident chunk is air.
	for (int_t face = 0; face < 6; ++face)
	{
		int_t bx = ox, by = oy, bz = oz;
		if (face == 0) by = oy - 1;
		else if (face == 1) by = oy + 16;
		else if (face == 2) bz = oz - 1;
		else if (face == 3) bz = oz + 16;
		else if (face == 4) bx = ox - 1;
		else bx = ox + 16;
		if (face >= 2 && !cc.hasResidentChunkAtBlock(bx, bz))
			continue; // not resident: counts as opaque
		const ExtendedBlockStorage *far = cc.getResidentBlockStorageAt(bx, by, bz);
		if (far == nullptr)
			return false;
		const byte_t *fids = far->plainBlockIds();
		if (fids == nullptr)
		{
			// Packed: all-opaque palette settles it; otherwise the face's cells.
			if (far->allIdsIn(t.opaque))
				continue;
		}
		if (fids != nullptr)
		{
			// Plain ids: the face's 256 cells as 16 runs of 16 (a run is
			// contiguous on faces 0-3, every 16th byte on faces 4/5), each
			// run's flags ANDed without a branch per cell; the answer is the
			// same (every cell must be opaque), the per-cell index arithmetic
			// and test were most of this function's instructions.
			const std::uint8_t *const ids = reinterpret_cast<const std::uint8_t *>(fids);
			const bool *const op = t.opaque;
			const int_t runStep = face < 2 ? 16 : 256;
			const int_t cellStep = face < 4 ? 1 : 16;
			const std::uint8_t *run = ids + (face == 0 ? 15 << 8 : face == 2 ? 15 << 4 : face == 4 ? 15 : 0);
			for (int_t a = 0; a < 16; ++a, run += runStep)
			{
				const std::uint8_t *c = run;
				unsigned all = 1u;
				for (int_t b = 0; b < 16; b += 4, c += cellStep * 4)
					all &= static_cast<unsigned>(op[c[0]]) & static_cast<unsigned>(op[c[cellStep]]) &
						static_cast<unsigned>(op[c[cellStep * 2]]) & static_cast<unsigned>(op[c[cellStep * 3]]);
				if (all == 0u)
					return false;
			}
			continue;
		}
		for (int_t a = 0; a < 16; ++a)
		{
			for (int_t b = 0; b < 16; ++b)
			{
				int_t index;
				if (face < 2)
					index = ((face == 0 ? 15 : 0) << 8) | (a << 4) | b;       // y fixed; a = z, b = x
				else if (face < 4)
					index = (a << 8) | ((face == 2 ? 15 : 0) << 4) | b;       // z fixed; a = y, b = x
				else
					index = (a << 8) | (b << 4) | (face == 4 ? 15 : 0);       // x fixed; a = y, b = z
				const int_t id = far->idAtIndex(index);
				if (id < 0 || id > 255 || !t.opaque[id])
					return false;
			}
		}
	}
	return true;
}

// The fill's working rows, shared by every slab (one fill runs at a time; a
// fill spread over two calls is g_fillOwner's, see fillSlabPart()).
std::uint32_t rowOpaque[kSlabSide][kSlabSide];   // [ly][lz], bit lx
std::uint16_t rowCube[16][16];                    // [y][z], bit x
std::uint32_t rowFluid[2][kSlabSide][kSlabSide]; // water, lava: [ly][lz], bit lx
const std::uint8_t *g_fillIdFlags = nullptr;
// Per id, the section-row flags in 16-bit lanes: [0] greedy cube | pass-0
// drawable << 16, [1] pass-1 drawable | simple opaque cube << 16 -- a cell's
// bits land in all four rows with two shifts (fillSlabRows()).
const std::uint32_t *g_fillLaneA = nullptr;
const std::uint32_t *g_fillLaneB = nullptr;
bool g_fillAnyFluid = false;
SectionSlab *g_fillOwner = nullptr; // the slab a partial fill belongs to
int_t g_fillNextRow = 0;

// The chunks and storages a slab reads from.
struct ChunkSlot
{
	bool resident;
	const ExtendedBlockStorage *storage[3]; // below, middle, above
	const byte_t *plain[3];                 // their plain id bytes, or null
};

void resolveSlabSlots(ChunkCache &cc, int_t ox, int_t oy, int_t oz, ChunkSlot slots[3][3])
{
	// The slab covers the section plus a one-block border, so it reads from
	// the 3x3 chunks around the section and, in each, from the storage below
	// the section (the bottom border row), the section's own and the one
	// above (the top border row). Resolve those once.
	const int_t layerY[3] = {oy - 1, oy, oy + 16};
	for (int_t cxi = 0; cxi < 3; ++cxi)
	{
		for (int_t czi = 0; czi < 3; ++czi)
		{
			const int_t blockX = ox + (cxi - 1) * 16;
			const int_t blockZ = oz + (czi - 1) * 16;
			ChunkSlot &slot = slots[cxi][czi];
			slot.resident = cc.hasResidentChunkAtBlock(blockX, blockZ);
			for (int_t layer = 0; layer < 3; ++layer)
			{
				const int_t y = layerY[layer];
				slot.storage[layer] = slot.resident && y >= 0 && y < Chunk::WORLD_HEIGHT
					? cc.getResidentBlockStorageAt(blockX, y, blockZ)
					: nullptr;
				slot.plain[layer] = slot.storage[layer] != nullptr ? slot.storage[layer]->plainBlockIds() : nullptr;
			}
		}
	}
}

// The settings the per-id tables below read (fillSlabBegin()).
unsigned slabTableSignature()
{
	return (RenderBlocks::fancyGrass ? 1u : 0u) | (Config::isBetterGrass() ? 2u : 0u) |
		(Block::leaves != nullptr && static_cast<Block *>(Block::leaves)->isOpaqueCube() ? 4u : 0u);
}

// The tints and the biome grid of a slab whose section did not change: kept
// while what they read stands, else cleared (worked out again on demand).
void refreshSlabBiome(SectionSlab &slab)
{
	const bool smooth = Config::isSmoothBiomes();
	if (slab.biomeEpoch == g_fluidColorEpoch && slab.biomeSmooth == smooth)
		return;
	for (int_t i = 0; i < 256; ++i)
	{
		slab.grassTint[i] = -1;
		slab.foliageTint[i] = -1;
	}
	slab.biomeReady = false;
	slab.biomeEpoch = g_fluidColorEpoch;
	slab.biomeSmooth = smooth;
}

// Start of a fill: the slab's identity, its per-id tables.
void fillSlabBegin(SectionSlab &slab, int_t ox, int_t oy, int_t oz)
{
	slab.valid = false;
	slab.prepared = false;
	slab.ox = ox;
	slab.oy = oy;
	slab.oz = oz;
	// Tints and the biome grid depend on the column (x, z) only: a slab of the
	// section above or below, worked out under the same biome state, hands
	// them over (sections of a column are built one after another as it
	// loads; the grid was ~6% of a surface section's build).
	const bool smooth = Config::isSmoothBiomes();
	const SectionSlab *column = nullptr;
	for (const SectionSlab &other : g_slabs)
		if (&other != &slab && other.valid && other.ox == ox && other.oz == oz &&
			other.biomeEpoch == g_fluidColorEpoch && other.biomeSmooth == smooth)
			column = &other;
	if (column != nullptr)
	{
		std::memcpy(slab.grassTint, column->grassTint, sizeof(slab.grassTint));
		std::memcpy(slab.foliageTint, column->foliageTint, sizeof(slab.foliageTint));
		slab.biomeReady = column->biomeReady;
		slab.biomeUniform = column->biomeUniform;
		if (column->biomeReady)
		{
			std::memcpy(slab.biomeGrass, column->biomeGrass, sizeof(slab.biomeGrass));
			std::memcpy(slab.biomeFoliage, column->biomeFoliage, sizeof(slab.biomeFoliage));
		}
	}
	else
	{
		for (int_t i = 0; i < 256; ++i)
		{
			slab.grassTint[i] = -1;
			slab.foliageTint[i] = -1;
		}
		slab.biomeReady = false;
	}
	slab.biomeEpoch = g_fluidColorEpoch;
	slab.biomeSmooth = smooth;
	// The per-id answers below are the same for every section until a setting
	// they read changes: Fancy grass and Better Grass (dsi_is_greedy_cube()) and
	// the leaves' graphics level (their isOpaqueCube()). Working them out was
	// ~60 000 instructions a fill -- 255 ids, each a few out-of-line calls -- so
	// they are kept and refreshed when that signature changes, which is what
	// "a Fancy/Better-Grass switch is seen by the next build" needs.
	static struct IdTables
	{
		bool valid = false;
		unsigned signature = 0;
		bool greedy[256];
		bool opaque[256];
		unsigned char cellFlags[256];
		std::uint8_t idFlags[256]; // bit 0 opaque, bit 1 greedy cube
		std::uint32_t laneA[256];
		std::uint32_t laneB[256];
	} tables;
	const unsigned signature = slabTableSignature();
	slab.tableSignature = signature;
	if (!tables.valid || tables.signature != signature)
	{
		tables.greedy[0] = false;
		tables.opaque[0] = false;
		tables.cellFlags[0] = 0;
		for (int_t id = 1; id < 256; ++id)
		{
			Block *block = id < Block::BLOCK_REGISTRY_SIZE ? Block::blocksList[id] : nullptr;
			tables.greedy[id] = id != kNotResident && block != nullptr && dsi_is_greedy_cube(block);
			tables.opaque[id] = id == kNotResident || isOpaqueBlockId(id);
			unsigned char flags = 0;
			if (id == kNotResident)
				flags = DSI_CELL_NOT_RESIDENT;
			else if (block != nullptr)
			{
				flags = DSI_CELL_BLOCK;
				if (dsiGetBlockRenderInfo(id).simpleOpaqueCube)
					flags |= DSI_CELL_SIMPLE_OPAQUE;
				if (block->getRenderBlockPass() != 0)
					flags |= DSI_CELL_PASS1;
				if (tables.greedy[id])
					flags |= DSI_CELL_GREEDY;
			}
			tables.cellFlags[id] = flags;
		}
		// Per column of the slab, its opaque cells as a bit mask over ly (0..17),
		// and per column of the section its greedy cubes over y (0..15), built
		// while the ids are read. An ARM-emulated profile of section builds had
		// this function at ~60% of a build, nearly all of it in the per-cell row
		// updates and the bit-by-bit transpose that used to follow the reads.
		for (int_t id = 0; id < 256; ++id)
		{
			const unsigned char cf = tables.cellFlags[id];
			const bool notResident = (cf & DSI_CELL_NOT_RESIDENT) != 0;
			const bool isBlock = (cf & DSI_CELL_BLOCK) != 0;
			// bit 0 opaque, 1 greedy cube, 2 pass-0 drawable, 3 pass-1 drawable,
			// 4 simple opaque cube (the per-block pass's row tests, see
			// WorldRendererDsi.cpp).
			// Bits 5 and 6: water and lava (still or flowing), for the rows of
			// fluid cells no face of which can show (below).
			tables.idFlags[id] = static_cast<std::uint8_t>((tables.opaque[id] ? 1u : 0u) | (tables.greedy[id] ? 2u : 0u) |
				((notResident || (isBlock && (cf & DSI_CELL_GREEDY) == 0)) ? 4u : 0u) |
				((notResident || (isBlock && (cf & DSI_CELL_PASS1) != 0)) ? 8u : 0u) |
				((isBlock && (cf & DSI_CELL_SIMPLE_OPAQUE) != 0) ? 16u : 0u) |
				((id == 8 || id == 9) ? 32u : 0u) | ((id == 10 || id == 11) ? 64u : 0u));
		}
		for (int_t id = 0; id < 256; ++id)
		{
			const std::uint32_t f = tables.idFlags[id];
			tables.laneA[id] = ((f >> 1) & 1u) | (((f >> 2) & 1u) << 16);
			tables.laneB[id] = ((f >> 3) & 1u) | (((f >> 4) & 1u) << 16);
		}
		tables.signature = signature;
		tables.valid = true;
	}
	std::memcpy(slab.greedy, tables.greedy, sizeof(slab.greedy));
	std::memcpy(slab.opaque, tables.opaque, sizeof(slab.opaque));
	std::memcpy(slab.cellFlags, tables.cellFlags, sizeof(slab.cellFlags));
	g_fillIdFlags = tables.idFlags;
	g_fillLaneA = tables.laneA;
	g_fillLaneB = tables.laneB;
	g_fillAnyFluid = false;
}

// Slab rows [lyBegin, lyEnd) of a fill: the ids and their bit rows. With
// Verify, the ids are read the same way into a scratch row and only compared
// with the slab's (nothing is written): false at the first row that differs.
template <bool Verify>
__attribute__((always_inline)) inline bool fillSlabRowsT(SectionSlab &slab, ChunkCache &cc, int_t lyBegin, int_t lyEnd)
{
	const int_t ox = slab.ox, oy = slab.oy, oz = slab.oz;
	ChunkSlot slots[3][3]; // [x][z]: 0 = the chunk before the section, 1 = its own, 2 = after
	resolveSlabSlots(cc, ox, oy, oz, slots);

	// One cell by the general rules: outside the world air (getBlockId()
	// answers air there), not resident kNotResident, ids clamped to 254.
	auto cellId = [&](const ChunkSlot &slot, int_t layer, int_t bx, int_t wy, int_t bz, bool inWorld) -> std::uint8_t
	{
		if (!inWorld)
			return 0;
		if (!slot.resident)
			return kNotResident;
		if (slot.plain[layer] != nullptr)
		{
			const std::uint8_t raw = static_cast<std::uint8_t>(slot.plain[layer][(wy & 15) << 8 | bz << 4 | bx]);
			return raw > 254 ? 254 : raw;
		}
		if (slot.storage[layer] != nullptr)
		{
			const int_t v = slot.storage[layer]->getExtBlockID(bx, wy & 15, bz);
			return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 254 ? 254 : v));
		}
		return 0;
	};

	// Rows in the storages' own byte order ([y][z], 16 x-consecutive bytes):
	// the section's 16 middle cells of a slab row are one 16-byte copy from the
	// chunk's id bytes, the two border cells come from the neighbour chunks.
	// The per-cell answers become bit rows (bit lx): opaque cells over the
	// whole slab row, greedy cubes and the per-block pass's cell classes over
	// the section's 16. Same ids and the same answers as reading cell by cell
	// up the columns, which was ~42 instructions a cell (an ARM-emulated
	// profile: ~245k of a ~500k-instruction build of an all-stone section).
	std::uint8_t *const ids = slab.ids;
	const std::uint8_t *const idFlags = g_fillIdFlags;
	bool anyFluid = g_fillAnyFluid;
	for (int_t ly = lyBegin; ly < lyEnd; ++ly)
	{
		const int_t wy = oy - 1 + ly;
		const bool inWorld = wy >= 0 && wy < Chunk::WORLD_HEIGHT;
		const int_t layer = ly == 0 ? 0 : (ly == kSlabSide - 1 ? 2 : 1);
		const int_t rowY = (wy & 15) << 8;
		const bool sectionRow = ly >= 1 && ly <= 16;
		// The two x-border columns of this layer of the slab: cells 1..16 of
		// each come from one chunk and one storage, decoded in one call
		// (ExtendedBlockStorage::idColumnZ()) instead of 16 cellId() calls; the
		// two corner cells from the chunks diagonal to the section.
		std::uint8_t borderX[2][kSlabSide];
		for (int_t side = 0; side < 2; ++side)
		{
			const ChunkSlot *const column = slots[side * 2];
			const int_t bx = side == 0 ? 15 : 0;
			std::uint8_t *const out = borderX[side];
			out[0] = cellId(column[0], layer, bx, wy, 15, inWorld);
			out[kSlabSide - 1] = cellId(column[2], layer, bx, wy, 0, inWorld);
			const ChunkSlot &mid = column[1];
			if (!inWorld)
				std::memset(out + 1, 0, 16);
			else if (!mid.resident)
				std::memset(out + 1, kNotResident, 16);
			else if (mid.plain[layer] != nullptr)
			{
				const byte_t *const plain = mid.plain[layer] + ((wy & 15) << 8 | bx);
				for (int_t bz = 0; bz < 16; ++bz)
				{
					const std::uint8_t raw = static_cast<std::uint8_t>(plain[bz << 4]);
					out[1 + bz] = raw > 254 ? 254 : raw;
				}
			}
			else if (mid.storage[layer] != nullptr)
				mid.storage[layer]->idColumnZ(bx, wy & 15, out + 1);
			else
				std::memset(out + 1, 0, 16);
		}
		for (int_t lz = 0; lz < kSlabSide; ++lz)
		{
			const int_t czi = lz == 0 ? 0 : (lz == kSlabSide - 1 ? 2 : 1);
			const int_t bz = (oz - 1 + lz) & 15;
			alignas(4) std::uint8_t verifyRow[kSlabSide];
			std::uint8_t *const row = Verify ? verifyRow : ids + (ly * kSlabSide + lz) * kSlabSide;
			row[0] = borderX[0][lz];
			row[kSlabSide - 1] = borderX[1][lz];
			const ChunkSlot &mid = slots[1][czi];
			const byte_t *plainRow = inWorld && mid.resident && mid.plain[layer] != nullptr
				? mid.plain[layer] + (rowY | bz << 4)
				: nullptr;
#if defined(DSI_NTR_BUILD)
			// Plain DS: a section whose ids are packed (4 bits a block) hands its row over
			// decoded, so the 16-byte fast path below still applies.
			alignas(4) byte_t packedRow[16];
			bool uniformMid = false; // the 16 middle ids all equal
			bool packedUniform = false;
			if (plainRow == nullptr && inWorld && mid.resident && mid.storage[layer] != nullptr &&
				mid.storage[layer]->isPacked())
			{
				int_t uniformId = 0;
				if (mid.storage[layer]->packedRowUniform(((wy & 15) << 4) | bz, uniformId))
				{
					// One id across the row: written without decoding it.
					const std::uint8_t v = static_cast<std::uint8_t>(uniformId > 254 ? 254 : uniformId);
					// row + 1 is at an odd address (slab rows are 18 bytes): one
					// byte, seven halfwords, one byte. The plain loop compiled to
					// an out-of-line memset call per row (595 in a column).
					typedef std::uint16_t __attribute__((may_alias)) AliasU16;
					const std::uint16_t vv = static_cast<std::uint16_t>(v | v << 8);
					AliasU16 *const half = reinterpret_cast<AliasU16 *>(row + 2);
					row[1] = v;
					half[0] = vv; half[1] = vv; half[2] = vv; half[3] = vv;
					half[4] = vv; half[5] = vv; half[6] = vv;
					row[16] = v;
					uniformMid = true;
					packedUniform = true;
				}
				else
				{
					mid.storage[layer]->unpackRow(((wy & 15) << 4) | bz, packedRow);
					plainRow = packedRow;
				}
			}
#else
			bool uniformMid = false; // the 16 middle ids all equal
			const bool packedUniform = false;
#endif
			if (packedUniform)
			{
			}
			else if (plainRow != nullptr)
			{
				// The id bytes are word aligned (row offsets are multiples of 16
				// in a heap array); the slab row is not, so it is written by
				// bytes. Two out-of-line memcpy calls per row were ~55k
				// instructions a fill.
				std::uint32_t w[4];
				if ((reinterpret_cast<std::uintptr_t>(plainRow) & 3u) == 0)
				{
					const std::uint32_t *src = reinterpret_cast<const std::uint32_t *>(plainRow);
					w[0] = src[0]; w[1] = src[1]; w[2] = src[2]; w[3] = src[3];
				}
				else
				{
					for (int_t k = 0; k < 4; ++k)
						w[k] = static_cast<std::uint32_t>(static_cast<std::uint8_t>(plainRow[k * 4])) |
							static_cast<std::uint32_t>(static_cast<std::uint8_t>(plainRow[k * 4 + 1])) << 8 |
							static_cast<std::uint32_t>(static_cast<std::uint8_t>(plainRow[k * 4 + 2])) << 16 |
							static_cast<std::uint32_t>(static_cast<std::uint8_t>(plainRow[k * 4 + 3])) << 24;
				}
				uniformMid = w[0] == w[1] && w[0] == w[2] && w[0] == w[3] && w[0] == (w[0] & 0xFFu) * 0x01010101u;
				for (int_t k = 0; k < 4; ++k)
				{
					row[1 + k * 4] = static_cast<std::uint8_t>(w[k]);
					row[2 + k * 4] = static_cast<std::uint8_t>(w[k] >> 8);
					row[3 + k * 4] = static_cast<std::uint8_t>(w[k] >> 16);
					row[4 + k * 4] = static_cast<std::uint8_t>(w[k] >> 24);
				}
				// A 255 byte (never a 1.2 block id, but the clamp is the rule):
				// some byte of ~w is zero exactly when w has a 0xFF byte.
				bool has255 = false;
				for (int_t k = 0; k < 4; ++k)
				{
					const std::uint32_t inv = ~w[k];
					has255 |= ((inv - 0x01010101u) & ~inv & 0x80808080u) != 0;
				}
				if (has255)
				{
					for (int_t k = 1; k <= 16; ++k)
						if (row[k] == 255)
							row[k] = 254;
				}
			}
			else
			{
				for (int_t bx = 0; bx < 16; ++bx)
					row[1 + bx] = cellId(mid, layer, bx, wy, bz, inWorld);
				uniformMid = true;
				for (int_t k = 2; k <= 16 && uniformMid; ++k)
					uniformMid = row[k] == row[1];
			}

			if (Verify)
			{
				// Nine halfword compares (both rows are halfword aligned: slab
				// rows start at multiples of 18): the out-of-line memcmp was
				// over half of what a verify cost.
				typedef std::uint16_t __attribute__((may_alias)) AliasU16v;
				const AliasU16v *const a = reinterpret_cast<const AliasU16v *>(verifyRow);
				const AliasU16v *const b = reinterpret_cast<const AliasU16v *>(ids + (ly * kSlabSide + lz) * kSlabSide);
				const unsigned diff = (a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2]) | (a[3] ^ b[3]) | (a[4] ^ b[4]) |
					(a[5] ^ b[5]) | (a[6] ^ b[6]) | (a[7] ^ b[7]) | (a[8] ^ b[8]);
				if (diff != 0u)
					return false;
				continue;
			}
			// The row's per-cell flags as bytes, then each flag bit gathered
			// into a bit row four cells at a time: a byte holding 0 or 1 per
			// cell, times 0x01020408, lands the four cells in bits 24-27.
			// A row of one id (solid stone, open air -- most rows underground
			// and above the terrain) has every flag the same in every cell.
			const std::uint8_t first = row[0];
			if (uniformMid && row[1] == first && row[kSlabSide - 1] == first)
			{
				const std::uint32_t f = idFlags[first];
				rowOpaque[ly][lz] = (f & 1u) ? 0x3FFFFu : 0u;
				rowFluid[0][ly][lz] = (f & 32u) ? 0x3FFFFu : 0u;
				rowFluid[1][ly][lz] = (f & 64u) ? 0x3FFFFu : 0u;
				anyFluid |= (f & 96u) != 0u;
				if (sectionRow && lz >= 1 && lz <= 16)
				{
					rowCube[ly - 1][lz - 1] = (f & 2u) ? 0xFFFFu : 0u;
					slab.rowDrawable[0][ly - 1][lz - 1] = (f & 4u) ? 0xFFFFu : 0u;
					slab.rowDrawable[1][ly - 1][lz - 1] = (f & 8u) ? 0xFFFFu : 0u;
					slab.rowSimpleOpaque[ly - 1][lz - 1] = (f & 16u) ? 0xFFFFu : 0u;
				}
				continue;
			}
			// Opaque cells over the whole slab row, and whether any is a fluid;
			// for a section row, the four lane rows in the same pass (one load
			// of each id instead of two loops over the 16 middle cells).
			const bool laneRow = sectionRow && lz >= 1 && lz <= 16;
			std::uint32_t opaqueBits, anyFlags;
			{
				const std::uint32_t f0 = idFlags[row[0]], f17 = idFlags[row[kSlabSide - 1]];
				opaqueBits = (f0 & 1u) | (f17 & 1u) << (kSlabSide - 1);
				anyFlags = f0 | f17;
			}
			std::uint32_t laneBitsA = 0, laneBitsB = 0;
			if (laneRow)
			{
				const std::uint32_t *const laneA = g_fillLaneA;
				const std::uint32_t *const laneB = g_fillLaneB;
				// Unrolled (-Os never does): the loop's own count, compare and
				// branch were ~3 of the ~13 instructions a cell.
#pragma GCC unroll 16
				for (int_t lx = 1; lx <= 16; ++lx)
				{
					const std::uint8_t id = row[lx];
					const std::uint32_t f = idFlags[id];
					opaqueBits |= (f & 1u) << lx;
					anyFlags |= f;
					laneBitsA |= laneA[id] << (lx - 1);
					laneBitsB |= laneB[id] << (lx - 1);
				}
			}
			else
			{
#pragma GCC unroll 16
				for (int_t lx = 1; lx <= 16; ++lx)
				{
					const std::uint32_t f = idFlags[row[lx]];
					opaqueBits |= (f & 1u) << lx;
					anyFlags |= f;
				}
			}
			rowOpaque[ly][lz] = opaqueBits;
			if ((anyFlags & 0x60u) != 0u)
			{
				std::uint32_t water = 0, lava = 0;
				for (int_t lx = 0; lx < kSlabSide; ++lx)
				{
					const std::uint32_t f = idFlags[row[lx]];
					water |= ((f >> 5) & 1u) << lx;
					lava |= ((f >> 6) & 1u) << lx;
				}
				rowFluid[0][ly][lz] = water;
				rowFluid[1][ly][lz] = lava;
				anyFluid = true;
			}
			else
			{
				rowFluid[0][ly][lz] = 0u;
				rowFluid[1][ly][lz] = 0u;
			}
			if (laneRow)
			{
				// The section's 16 cells: two lane words carry the four rows.
				const std::uint32_t a = laneBitsA, b = laneBitsB;
				rowCube[ly - 1][lz - 1] = static_cast<std::uint16_t>(a);
				slab.rowDrawable[0][ly - 1][lz - 1] = static_cast<std::uint16_t>(a >> 16);
				slab.rowDrawable[1][ly - 1][lz - 1] = static_cast<std::uint16_t>(b);
				slab.rowSimpleOpaque[ly - 1][lz - 1] = static_cast<std::uint16_t>(b >> 16);
			}
		}
	}

	if (!Verify)
		g_fillAnyFluid = anyFluid;
	return true;
}
PLATFORM_NTR_HOT_CODE void fillSlabRows(SectionSlab &slab, ChunkCache &cc, int_t lyBegin, int_t lyEnd)
{
	fillSlabRowsT<false>(slab, cc, lyBegin, lyEnd);
}
// The verify reads stay in main RAM (ITCM is full); they are the cheap half.
__attribute__((noinline)) bool verifySlabRows(SectionSlab &slab, ChunkCache &cc, int_t lyBegin, int_t lyEnd)
{
	return fillSlabRowsT<true>(slab, cc, lyBegin, lyEnd);
}

// End of a fill, once every row is in: the rows that need their neighbours.
PLATFORM_NTR_HOT_CODE void fillSlabFinish(SectionSlab &slab, ChunkCache &cc)
{
	ChunkSlot slots[3][3];
	resolveSlabSlots(cc, slab.ox, slab.oy, slab.oz, slots);
	// Fluid cells with no face to show are taken out of the per-block pass's
	// rows: the fluid above (so no top), and the same fluid or an opaque block
	// below and on the four sides -- BlockFluid::shouldSideBeRendered() false
	// six times. That is the inside of every ocean and lava sea, and each of
	// those cells went through the pass twice (the opaque pass only to learn
	// it belongs to the other) and through the whole fluid renderer up to its
	// six face tests to draw nothing: 38 us a fluid block and 44 ms of a 73 ms
	// section over an ocean (log 13b19d9b). Same mesh: a chunk that is not
	// loaded counts as opaque in rowOpaque but reads as air to the fluid
	// renderer, so its cells are left out of the walls here.
	if (g_fillAnyFluid)
	{
		std::uint32_t loaded[3]; // per z slot: the slab row's cells in loaded chunks
		for (int_t czi = 0; czi < 3; ++czi)
			loaded[czi] = (slots[0][czi].resident ? 0x1u : 0u) | (slots[1][czi].resident ? 0x1FFFEu : 0u) |
				(slots[2][czi].resident ? 0x20000u : 0u);
		const auto wall = [&](int_t ly, int_t lz) -> std::uint32_t
		{
			return rowOpaque[ly][lz] & loaded[lz == 0 ? 0 : (lz == kSlabSide - 1 ? 2 : 1)];
		};
		for (int_t kind = 0; kind < 2; ++kind)
		{
			for (int_t y = 0; y < 16; ++y)
			{
				for (int_t z = 0; z < 16; ++z)
				{
					const std::uint32_t fluid = rowFluid[kind][y + 1][z + 1];
					if (fluid == 0u)
						continue;
					const std::uint32_t self = fluid | wall(y + 1, z + 1);
					const std::uint32_t hidden = fluid & rowFluid[kind][y + 2][z + 1] &
						(rowFluid[kind][y][z + 1] | wall(y, z + 1)) &
						(rowFluid[kind][y + 1][z] | wall(y + 1, z)) &
						(rowFluid[kind][y + 1][z + 2] | wall(y + 1, z + 2)) &
						(self << 1) & (self >> 1);
					const std::uint16_t keep = static_cast<std::uint16_t>(~(hidden >> 1));
					slab.rowDrawable[0][y][z] &= keep;
					slab.rowDrawable[1][y][z] &= keep;
				}
			}
		}
	}

	// Exposed-face rows (see SectionSlab::exposed): a cube whose neighbour on
	// that side is not opaque. Faces 0-3 ([y][z], bit x) are a row operation
	// against the neighbouring slab row; faces 4-5 ([x][y], bit z) are the
	// same against the row shifted by one cell, then transposed per y.
	std::uint32_t any0 = 0, any1 = 0, any2 = 0, any3 = 0, any4 = 0, any5 = 0;
	std::uint32_t cubeLayers = 0; // bit y: a cube somewhere in layer y
	for (int_t y = 0; y < 16; ++y)
	{
		std::uint32_t row0 = 0, row1 = 0;
		for (int_t z = 0; z < 16; ++z)
		{
			const std::uint32_t cube = rowCube[y][z];
			cubeLayers |= (cube != 0u ? 1u : 0u) << y;
			const std::uint32_t e0 = cube & ~(rowOpaque[y][z + 1] >> 1) & 0xFFFFu;
			const std::uint32_t e1 = cube & ~(rowOpaque[y + 2][z + 1] >> 1) & 0xFFFFu;
			const std::uint32_t e2 = cube & ~(rowOpaque[y + 1][z] >> 1) & 0xFFFFu;
			const std::uint32_t e3 = cube & ~(rowOpaque[y + 1][z + 2] >> 1) & 0xFFFFu;
			slab.exposed[0][y][z] = static_cast<std::uint16_t>(e0);
			slab.exposed[1][y][z] = static_cast<std::uint16_t>(e1);
			slab.exposed[2][y][z] = static_cast<std::uint16_t>(e2);
			slab.exposed[3][y][z] = static_cast<std::uint16_t>(e3);
			row0 |= e0;
			row1 |= e1;
			any2 |= (e2 != 0u ? 1u : 0u) << z; // faces 2/3: slice z
			any3 |= (e3 != 0u ? 1u : 0u) << z;
		}
		any0 |= (row0 != 0u ? 1u : 0u) << y; // faces 0/1: slice y
		any1 |= (row1 != 0u ? 1u : 0u) << y;
	}
	std::uint16_t matrix4[16];
	std::uint16_t matrix5[16];
	for (int_t y = 0; y < 16; ++y)
	{
		if (((cubeLayers >> y) & 1u) == 0u)
		{
			// No cube in the layer: no side face either, without the two
			// transposes (air above the terrain, most layers of a surface
			// section's top half).
			for (int_t x = 0; x < 16; ++x)
			{
				slab.exposed[4][x][y] = 0;
				slab.exposed[5][x][y] = 0;
			}
			continue;
		}
		for (int_t z = 0; z < 16; ++z)
		{
			const std::uint32_t cube = rowCube[y][z];
			const std::uint32_t self = rowOpaque[y + 1][z + 1];
			matrix4[z] = static_cast<std::uint16_t>(cube & ~self);
			matrix5[z] = static_cast<std::uint16_t>(cube & ~(self >> 2));
		}
		transposeBits16(matrix4);
		transposeBits16(matrix5);
		for (int_t x = 0; x < 16; ++x)
		{
			slab.exposed[4][x][y] = matrix4[x];
			slab.exposed[5][x][y] = matrix5[x];
			any4 |= (matrix4[x] != 0u ? 1u : 0u) << x; // faces 4/5: slice x
			any5 |= (matrix5[x] != 0u ? 1u : 0u) << x;
		}
	}
	slab.sliceAny[0] = static_cast<std::uint16_t>(any0);
	slab.sliceAny[1] = static_cast<std::uint16_t>(any1);
	slab.sliceAny[2] = static_cast<std::uint16_t>(any2);
	slab.sliceAny[3] = static_cast<std::uint16_t>(any3);
	slab.sliceAny[4] = static_cast<std::uint16_t>(any4);
	slab.sliceAny[5] = static_cast<std::uint16_t>(any5);
	slab.valid = true;
}

// A section built again with the same blocks -- a light-only rebuild (the
// light changed, the blocks did not), or one a mark from a neighbour asked for
// -- still holds its slab from the last build when nothing evicted it. Its ids
// are read again and compared (the cheap part of a fill); when every row is
// the same, all the slab worked out from them (bit rows, exposed faces, the
// per-block pass's rows, the fluid walls) is what a fill would work out again,
// so it stands, and with it the tints while the biome state is the same. A
// fill was ~18% of a surface section's build (ARM-emulated profile).
#ifndef DSI_SLAB_REUSE
#define DSI_SLAB_REUSE 1
#endif
} // namespace
unsigned g_slabReuses = 0;   // builds that kept their slab
unsigned g_slabRefills = 0;  // verifies that found a change
bool g_slabReuseEnabled = true; // (the emulated lab's proof turns it off)
extern unsigned g_greedyStepSerial; // dsi_greedy_new_step()
namespace
{
bool slabReusable(const SectionSlab &slab, int_t ox, int_t oy, int_t oz)
{
	return DSI_SLAB_REUSE && g_slabReuseEnabled && slab.valid && slab.ox == ox && slab.oy == oy && slab.oz == oz &&
		slab.tableSignature == slabTableSignature();
}
void slabKept(SectionSlab &slab)
{
	refreshSlabBiome(slab);
	slab.prepared = true;
	++g_slabReuses;
}

void fillSlab(SectionSlab &slab, ChunkCache &cc, int_t ox, int_t oy, int_t oz)
{
	g_fillOwner = nullptr; // the working rows are this fill's now
	if (slabReusable(slab, ox, oy, oz))
	{
		if (verifySlabRows(slab, cc, 0, kSlabSide))
		{
			slabKept(slab);
			return;
		}
		++g_slabRefills;
	}
	fillSlabBegin(slab, ox, oy, oz);
	fillSlabRows(slab, cc, 0, kSlabSide);
	fillSlabFinish(slab, cc);
	slab.prepared = true;
}

// A fill in two calls, for a build step with a deadline: half the rows each,
// the second also finishing. True once the slab is ready. A slab that may be
// kept is verified the same way, half the rows a call; a change found starts
// the fill over from its first row.
bool g_fillVerifying = false;
bool fillSlabPart(SectionSlab &slab, ChunkCache &cc, int_t ox, int_t oy, int_t oz, bool restart)
{
	if (restart || g_fillOwner != &slab || slab.ox != ox || slab.oy != oy || slab.oz != oz)
	{
		g_fillVerifying = slabReusable(slab, ox, oy, oz);
		// Not ready for the build this fill is for until it has been read
		// again or verified (see acquireSlab()).
		slab.prepared = false;
		if (!g_fillVerifying)
			fillSlabBegin(slab, ox, oy, oz);
		g_fillOwner = &slab;
		g_fillNextRow = 0;
	}
	if (g_fillVerifying)
	{
		const int_t vEnd = g_fillNextRow + kSlabSide / 2 >= kSlabSide ? kSlabSide : g_fillNextRow + kSlabSide / 2;
		if (verifySlabRows(slab, cc, g_fillNextRow, vEnd))
		{
			g_fillNextRow = vEnd;
			if (vEnd < kSlabSide)
				return false;
			g_fillVerifying = false;
			g_fillOwner = nullptr;
			slabKept(slab);
			return true;
		}
		++g_slabRefills;
		g_fillVerifying = false;
		fillSlabBegin(slab, ox, oy, oz);
		g_fillNextRow = 0;
	}
	const int_t end = g_fillNextRow + kSlabSide / 2 >= kSlabSide ? kSlabSide : g_fillNextRow + kSlabSide / 2;
	fillSlabRows(slab, cc, g_fillNextRow, end);
	g_fillNextRow = end;
	if (end < kSlabSide)
		return false;
	fillSlabFinish(slab, cc);
	g_fillOwner = nullptr;
	slab.prepared = true;
	return true;
}

// The slab for the section at (ox, oy, oz); refilled when this call starts a
// build (face 0, first slice) or no slab holds the section.
SectionSlab &acquireSlab(ChunkCache &cc, int_t ox, int_t oy, int_t oz, bool startsBuild)
{
	SectionSlab *victim = &g_slabs[0];
	for (SectionSlab &slab : g_slabs)
	{
		if (slab.valid && slab.ox == ox && slab.oy == oy && slab.oz == oz)
		{
			slab.lastUse = ++g_slabClock;
			// prepared stays set for the whole build (a new build's
			// dsi_greedy_prepare_section() clears it before reading again):
			// cleared here on first use, a first face slice cut by the step
			// deadline came back with startsBuild still true and verified the
			// whole slab once more -- every resumed step at 60 FPS (emulated
			// ARM9, 1 ms slices: +58% instructions per section, nearly all of it
			// verifySlabRows / unpackRow / idColumnZ).
			if (startsBuild && !slab.prepared)
				fillSlab(slab, cc, ox, oy, oz);
			return slab;
		}
		if (!slab.valid || slab.lastUse < victim->lastUse)
			victim = &slab;
	}
	fillSlab(*victim, cc, ox, oy, oz);
	victim->lastUse = ++g_slabClock;
	return *victim;
}

// Called once per candidate cell scanned while merging a section's greedy
// mesh -- by far the hottest sub-function in this file (dsi_greedy_mesh_face()
// itself only runs ~6 times per section build, once per face direction; this
// runs once per block cell those 6 passes walk). ITCM_CODE (see
// PLATFORM_FAST_CODE's own comment, PlatformCompat.h) only speeds up this
// function's own instruction fetches -- the virtual getBlockTexture()/
// colorMultiplier() calls it makes still run out of main RAM like always --
// but that's still every branch, multiply and the early-outs above, which is
// most of this function's body for any face that doesn't reach them.
// (Static with one call site, GCC inlines it into dsi_greedy_mesh_face(), so
// PLATFORM_FAST_CODE places no copy of it in ITCM -- nor did it in Thumb
// builds before this file moved to ARM mode.)
// The slab's biome colour grid (see SectionSlab::biomeReady).
// The biomes of the last few slab grids, by column (a byte per cell, the
// biome's id): the sections of a column, built at different times as it
// loads, share one grid, and its 324 biome lookups were ~6% of a surface
// section's build. Kept while the biome state (g_fluidColorEpoch) stands.
struct BiomeColumnMemo
{
	unsigned epoch = 0;
	int_t ox = 0, oz = 0;
	std::uint8_t ids[kSlabSide * kSlabSide];
};
#ifdef DSI_NTR_BUILD
BiomeColumnMemo g_biomeColumns[4];
#else
BiomeColumnMemo g_biomeColumns[8];
#endif
unsigned g_biomeColumnNext = 0;

static void ensureBiomeGrid(ChunkCache &cc, const SectionSlab &slab)
{
	if (slab.biomeReady)
		return;
	const BiomeColumnMemo *memo = nullptr;
	for (const BiomeColumnMemo &m : g_biomeColumns)
		if (m.epoch == g_fluidColorEpoch && m.ox == slab.ox && m.oz == slab.oz)
			memo = &m;
	BiomeColumnMemo *record = nullptr;
	if (memo == nullptr)
	{
		record = &g_biomeColumns[g_biomeColumnNext];
		g_biomeColumnNext = (g_biomeColumnNext + 1) % (sizeof(g_biomeColumns) / sizeof(g_biomeColumns[0]));
		record->epoch = 0; // until every cell is in
	}
	BiomeGenBase *last = nullptr;
	int_t grass = 0, foliage = 0;
	int_t biomesSeen = 0;
	for (int_t lz = 0; lz < kSlabSide; ++lz)
	{
		for (int_t lx = 0; lx < kSlabSide; ++lx)
		{
			BiomeGenBase *biome;
			if (memo != nullptr)
				biome = BiomeGenBase::biomeList[memo->ids[lz * kSlabSide + lx]];
			else
			{
				biome = cc.getBiomeGenForCoords(slab.ox - 1 + lx, slab.oz - 1 + lz);
				if (record != nullptr)
				{
					const int_t id = biome->biomeID;
					if (id >= 0 && id < BiomeGenBase::BIOME_REGISTRY_SIZE && id < 256 &&
						BiomeGenBase::biomeList[id] == biome)
						record->ids[lz * kSlabSide + lx] = static_cast<std::uint8_t>(id);
					else
						record = nullptr; // not one the registry gives back: not kept
				}
			}
			if (biome != last)
			{
				if (last != nullptr && biomesSeen < 2)
					biomesSeen = 2;
				else if (last == nullptr)
					biomesSeen = 1;
				last = biome;
				grass = biome->getBiomeGrassColor();
				foliage = biome->getBiomeFoliageColor();
			}
			slab.biomeGrass[lz * kSlabSide + lx] = grass;
			slab.biomeFoliage[lz * kSlabSide + lx] = foliage;
		}
	}
	slab.biomeUniform = biomesSeen == 1;
	slab.biomeReady = true;
	if (record != nullptr)
	{
		record->ox = slab.ox;
		record->oz = slab.oz;
		record->epoch = g_fluidColorEpoch;
	}
}

// BlockGrass/BlockLeaves::colorMultiplier() for section column (x, z) from the
// grid: the biome's colour, or with smooth biomes the 3x3 average with the
// same integer division (n / 9 == (n * 7282) >> 16 for every n <= 9 * 255).
static int_t biomeTint(const SectionSlab &slab, const int_t *grid, int_t x, int_t z)
{
	const int_t centre = (z + 1) * kSlabSide + (x + 1);
	if (slab.biomeUniform || !Config::isSmoothBiomes())
		return grid[centre];
	int_t red = 0, green = 0, blue = 0;
	for (int_t dz = -1; dz <= 1; ++dz)
	{
		for (int_t dx = -1; dx <= 1; ++dx)
		{
			const int_t color = grid[centre + dz * kSlabSide + dx];
			red += color >> 16 & 255;
			green += color >> 8 & 255;
			blue += color & 255;
		}
	}
	return ((red * 7282) >> 16 & 255) << 16 | ((green * 7282) >> 16 & 255) << 8 | ((blue * 7282) >> 16 & 255);
}

// Smooth Lighting for the section being built (set per call of
// dsi_greedy_mesh_face()).
bool g_dsiGreedySmooth = false;
// dsiGetLighting(), read once per dsi_greedy_mesh_face() call instead of once per face.
static bool g_dsiGreedyLighting = true;

// Always inlined into its one caller: out of line it is 2.2 KB that either
// takes ITCM from the mob tick or adds a call per cell from main RAM; an
// I-cache model of the mesh phase put inlined vs ITCM within 3% either way.
#if PLATFORM_FAST_CHUNK_BLOCK_READS
// cc.dsiFastSectionAt() for the 3 x 3 x 3 sections around the one being
// merged ([dy][dz][dx], 1 = the section itself), resolved once per
// dsi_greedy_mesh_face() call: every visible face read it for its own cell's
// metadata and its neighbour's light, bounds checks and chunk index each time.
// It answers by section only (x >> 4, y >> 4, z >> 4 and whether y is in the
// world), so one coordinate of each section gives every answer.
static const ExtendedBlockStorage *g_faceSections[3][3][3];
static void resolveFaceSections(ChunkCache &cc, int_t ox, int_t oy, int_t oz)
{
	// Once per build step and section (the cache's chunks hold still inside a step).
	static const ChunkCache *s_cc = nullptr;
	static unsigned s_serial = 0;
	static int_t s_ox = 0, s_oy = 0, s_oz = 0;
	if (s_cc == &cc && s_serial == g_greedyStepSerial && s_ox == ox && s_oy == oy && s_oz == oz)
		return;
	s_cc = &cc;
	s_serial = g_greedyStepSerial;
	s_ox = ox; s_oy = oy; s_oz = oz;
	for (int_t dy = 0; dy < 3; ++dy)
		for (int_t dz = 0; dz < 3; ++dz)
			for (int_t dx = 0; dx < 3; ++dx)
				g_faceSections[dy][dz][dx] = cc.dsiFastSectionAt(ox + (dx - 1) * 16, oy + (dy - 1) * 16, oz + (dz - 1) * 16);
}
// The section of (x, y, z), one block at most outside the slab's section.
static inline const ExtendedBlockStorage *faceSectionAt(const SectionSlab &slab, int_t x, int_t y, int_t z)
{
	return g_faceSections[(y - slab.oy + 16) >> 4][(z - slab.oz + 16) >> 4][(x - slab.ox + 16) >> 4];
}
#endif

__attribute__((always_inline)) static inline FaceKey makeFaceKey(ChunkCache &cc, const SectionSlab &slab, int_t face, int_t x, int_t y, int_t z)
{
	FaceKey key = { 0, 0, 0, 0, 0, false };
	// Only called for the slab's exposed cells (SectionSlab::exposed, built
	// from the same greedy and opaque tables): a greedy cube whose neighbour on
	// this side is not opaque, so neither test is repeated here.
	// The cell's slab index once; its neighbour on this side is a fixed
	// step from it (x 1, z kSlabSide, y kSlabSide^2) -- read below for the
	// face's light, which used to recompute the whole index.
	const int_t cellIndex = ((y - slab.oy + 1) * kSlabSide + (z - slab.oz + 1)) * kSlabSide + (x - slab.ox + 1);
	const int_t id = slab.ids[cellIndex];

	Block *block = Block::blocksList[id];

	int_t nx = x;
	int_t ny = y;
	int_t nz = z;
	int_t neighbourStep;
	switch (face)
	{
		case 0: --ny; neighbourStep = -kSlabSide * kSlabSide; break;
		case 1: ++ny; neighbourStep = kSlabSide * kSlabSide; break;
		case 2: --nz; neighbourStep = -kSlabSide; break;
		case 3: ++nz; neighbourStep = kSlabSide; break;
		case 4: --nx; neighbourStep = -1; break;
		case 5: ++nx; neighbourStep = 1; break;
		default: return key;
	}

	const DsiBlockRenderInfo &renderInfo = dsiGetBlockRenderInfo(id);
	// The cell's metadata, read once (the texture and the leaves' tint both
	// want it), from the section straight when the cache has it.
	int_t meta = -1;
	auto metaAt = [&]() -> int_t
	{
		if (meta < 0)
		{
#if PLATFORM_FAST_CHUNK_BLOCK_READS
			const ExtendedBlockStorage *section = faceSectionAt(slab, x, y, z);
			meta = section != nullptr ? section->getExtBlockMetadata(x & 15, y & 15, z & 15) : cc.getBlockMetadata(x, y, z);
#else
			meta = cc.getBlockMetadata(x, y, z);
#endif
		}
		return meta;
	};
	int_t texture = -1;
	if (renderInfo.staticTextureBySide)
	{
		texture = renderInfo.textureBySide[static_cast<std::size_t>(face)];
	}
	else if (renderInfo.defaultWorldTexture)
	{
		// Block::getBlockTexture()'s own body without its metadata read.
		texture = block->getBlockTextureFromSideAndMetadata(face, metaAt());
	}
	else
	{
		texture = block->getBlockTexture(&cc, x, y, z, face);
	}
	if (texture < 0)
		return key;

	// Grass is tinted on its top face only: RenderBlocks'
	// renderStandardBlockWithColorMultiplier() leaves a grass block's sides and
	// bottom at the plain directional shade (its `block != Block::grass`
	// branch), and Fast graphics -- the only mode dsi_is_greedy_cube() lets
	// grass in -- draws no tinted side overlay on top of them.
	const bool tinted = !renderInfo.defaultWhiteColorMultiplier &&
		(face == 1 || block != static_cast<Block *>(Block::grass));
	int_t tint = 0xffffff;
	if (tinted)
	{
		// Grass and plain oak/jungle leaves take their colour from the biome
		// under (x, z) only (BlockGrass/BlockLeaves::colorMultiplier average the
		// 3x3 columns around it when smooth biomes are on: nine biome lookups per
		// call), so one answer per column serves every face of every block of
		// that kind in it. Log 6e7b09f1: the tint calls were 26 of the 86 ms a
		// section build took. Pine/birch leaves read their metadata and answer a
		// constant, so they are not cached.
		int_t *cacheSlot = nullptr;
		if (block == static_cast<Block *>(Block::grass))
			cacheSlot = &slab.grassTint[(x - slab.ox) * 16 + (z - slab.oz)];
		else if (id == Block::leaves->blockID)
		{
			const int_t leafKind = metaAt() & 3;
			if (leafKind != 1 && leafKind != 2)
				cacheSlot = &slab.foliageTint[(x - slab.ox) * 16 + (z - slab.oz)];
		}
		if (cacheSlot != nullptr && *cacheSlot >= 0)
			tint = *cacheSlot;
		else if (cacheSlot != nullptr)
		{
			ensureBiomeGrid(cc, slab);
			tint = biomeTint(slab, block == static_cast<Block *>(Block::grass) ? slab.biomeGrass : slab.biomeFoliage,
				x - slab.ox, z - slab.oz);
			*cacheSlot = tint & 0xffffff;
		}
		else
		{
			tint = block->colorMultiplier(&cc, x, y, z);
		}
	}
	// Directional shade 0.5/1.0/0.8/0.8/0.6/0.6 as exact integer ratios: the
	// float version converted each channel to float and back on every
	// scanned cell, soft-float on this FPU-less ARM9, and truncated to the
	// same values these produce (the shade floats sit at or a hair above the
	// exact ratio, so their truncated products match the floored ones here).
	// channel * num / den per face, from a table: with den read from a table
	// the three divisions were libgcc __divsi3 calls on every face.
	static const unsigned char kShadeNum[6] = { 1, 1, 4, 4, 3, 3 };
	static const unsigned char kShadeDen[6] = { 2, 1, 5, 5, 5, 5 };
	static unsigned char shaded[6][256];
	static bool shadedReady = false;
	if (!shadedReady)
	{
		for (int_t side = 0; side < 6; ++side)
			for (int_t channel = 0; channel < 256; ++channel)
				shaded[side][channel] = static_cast<unsigned char>(channel * kShadeNum[side] / kShadeDen[side]);
		shadedReady = true;
	}
	const unsigned char *shade = shaded[face];

	key.texture = texture;
	if (g_dsiGreedySmooth)
	{
		// The smooth pass gives every face its light from its corners: a
		// read here would be thrown away.
		key.brightness = 0x00F000F0;
	}
	else if (g_dsiGreedyLighting)
	{
		// Block::getMixedBrightnessForBlock() for a greedy cube (none of them
		// overrides it): ChunkCache::getLightBrightnessForSkyBlocks()'s fast
		// branch, inline -- the neighbour's id is already in the slab, so the
		// section read, the borrow check and two virtual calls go (~18k calls
		// a 72-section bench mesh, ~100 instructions each).
		key.brightness = -1;
#if PLATFORM_FAST_CHUNK_BLOCK_READS
		const int_t neighbourId = slab.ids[cellIndex + neighbourStep];
		const ExtendedBlockStorage *section = Block::useNeighborBrightness[neighbourId] ? nullptr : faceSectionAt(slab, nx, ny, nz);
		if (section != nullptr)
		{
			const int_t sx = nx & 15, sy = ny & 15, sz = nz & 15;
			int_t blockLight = section->getExtBlocklightValue(sx, sy, sz);
			const int_t emitted = Block::lightValue[id];
			if (blockLight < emitted)
				blockLight = emitted;
			key.brightness = (section->getExtSkylightValue(sx, sy, sz) << 20) | (blockLight << 4);
		}
#endif
		if (key.brightness < 0)
			key.brightness = block->getMixedBrightnessForBlock(&cc, nx, ny, nz);
	}
	else
	{
		// Lighting off ("Lighting" option): no lightmap table exists, so the
		// brightness word never reaches a colour. Reading it cost a light
		// lookup per visible face, and faces that differed only in it (under
		// a tree, in a cave mouth) looked the same but could not merge.
		key.brightness = 0x00F000F0;
	}
	key.red = shade[(tint >> 16) & 0xff];
	key.green = shade[(tint >> 8) & 0xff];
	key.blue = shade[tint & 0xff];
	key.valid = true;
	return key;
}

static void addVertex(Tessellator &t, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	                  tess_coord_t u, tess_coord_t v)
{
	t.addVertexWithUV(x, y, z, u, v);
}

// Same atlas-tile math RenderBlocks.cpp uses for every non-merged block face
// (see e.g. its renderStandardBlockWithColorMultiplier neighbours): tile index
// -> (tileX, tileY) in 16px units, normalised against the atlas's logical
// 256x256 grid. Unlike Ps2GreedyMesh.cpp's emitQuad, u1/v1 do NOT scale with
// width/height -- see this file's header comment on why (no DS hardware
// region-repeat to tile a scaled UV span against).
static const tess_coord_t kDsiGreedyUvGuard = (tess_coord_t)0.01;

// How far a grass top face is pushed out over a neighbouring grass top, in
// blocks (never along its normal: the face stays in its plane). Real-hardware
// report: a hairline of background along the outline of merged grass areas.
// Greedy merging puts T-junctions everywhere -- the long edge of a 2- or
// 4-block quad meets the corners of the 1-block quads next to it mid-edge --
// and the DS rasterizer rounds the long edge and the short ones to different
// pixels, leaving uncovered ones between them. Overlapping the neighbour
// covers that rounding. On request it is limited to grass top faces and only
// to edges with another grass top beyond them (the caller decides, see
// dsi_greedy_mesh_face()): on a side face or at a terrain edge it showed as
// the face sticking out of its block. The overlap is coplanar, so the depth
// test keeps whichever quad was drawn first there and nothing z-fights; UVs
// are unchanged (the tile stretches by under 6.25% instead of sampling the
// next atlas tile). 1/16 is exact in the v16 vertex format. It was 5/128
// (3.9%) until real-hardware feedback on build 7fb4fc4: the hairlines were
// much rarer but still visible, most on distant ground.
static const tess_coord_t kDsiGreedySeamOverlap = (tess_coord_t)0.0625f;

// Which faces get the seam overlap, and towards what. Group 1: the top face of
// grass (atlas tile 0), mycelium (78) and end stone (175), pushed out over a
// neighbouring top of any of those. Group 2: plain stone (tile 1), top AND
// bottom (cave floors and ceilings), pushed out over neighbouring stone only.
// Nothing else -- not dirt, sand, gravel, cobblestone or ores: next to a block
// of another kind the overlap shows as the face sticking out of its block.
static int_t seamGroupOfTile(int_t tile, int_t face)
{
	if (face == 1 && (tile == 0 || tile == 78 || tile == 175))
		return 1;
	if (face <= 1 && tile == 1)
		return 2;
	return 0;
}

// The same, from the block id of a neighbour outside this section's mask.
static int_t seamGroupOfBlock(int_t id, int_t face)
{
	if (face == 1 && (id == Block::grass->blockID || id == Block::mycelium->blockID ||
			id == Block::whiteStone->blockID))
		return 1;
	if (face <= 1 && id == Block::stone->blockID)
		return 2;
	return 0;
}

// Per atlas tile, the t16 texture coordinates emitQuad()'s float path gets for
// its corners (dsiPackFastTerrainVertex() of u0/v0 and u1/v1 below), worked out
// the first time a tile is meshed and kept while the atlas id and size stay the
// same: they depend on nothing else.
struct TileUvT16
{
	std::int32_t u0, u1, v0, v1;
};
TileUvT16 g_tileUv[256];
bool g_tileUvReady[256];
int g_tileUvTexture = 0;
int g_tileUvWidth = 0;
int g_tileUvHeight = 0;

static void tileAtlasUv(int_t texture, tess_coord_t &u0, tess_coord_t &u1, tess_coord_t &v0, tess_coord_t &v1);

PLATFORM_NTR_HOT_CODE static bool tileUvT16(int textureId, int_t texture, TileUvT16 &out)
{
	int width = 0;
	int height = 0;
	if (textureId <= 0 || !dsiResidentTextureSize(textureId, width, height))
		return false;
	if (textureId != g_tileUvTexture || width != g_tileUvWidth || height != g_tileUvHeight)
	{
		for (bool &ready : g_tileUvReady)
			ready = false;
		g_tileUvTexture = textureId;
		g_tileUvWidth = width;
		g_tileUvHeight = height;
	}
	const int_t tile = texture & 0xff; // the only bits the atlas UV reads
	if (!g_tileUvReady[tile])
	{
		tess_coord_t u0, u1, v0, v1;
		tileAtlasUv(tile, u0, u1, v0, v1);
		std::int32_t position[3];
		std::int32_t low[2];
		std::int32_t high[2];
		if (!dsiPackFastTerrainVertex(textureId, 0.0f, 0.0f, 0.0f, (float)u0, (float)v0, position, low) ||
			!dsiPackFastTerrainVertex(textureId, 0.0f, 0.0f, 0.0f, (float)u1, (float)v1, position, high))
			return false;
		g_tileUv[tile] = TileUvT16{low[0], high[0], low[1], high[1]};
		g_tileUvReady[tile] = true;
	}
	out = g_tileUv[tile];
	return true;
}

// edgeOverlap: which edges to push out, by one sixteenth each (see
// kDsiGreedySeamOverlap) -- [0] -X, [1] +X, [2] -Z, [3] +Z, 1 = pushed; only
// ever non-null for grass top faces. Integers: as floats every test of them
// was a soft-float comparison call (~60k a smooth bench mesh).
PLATFORM_NTR_HOT_CODE static void emitQuad(int_t face, const FaceKey &key,
	                 int_t x, int_t y, int_t z,
	                 int_t width, int_t height, bool tiled,
	                 const int_t *edgeOverlap = nullptr)
{
	const int_t overlap[4] = {
		edgeOverlap != nullptr && face <= 1 ? edgeOverlap[0] : 0,
		edgeOverlap != nullptr && face <= 1 ? edgeOverlap[1] : 0,
		edgeOverlap != nullptr && face <= 1 ? edgeOverlap[2] : 0,
		edgeOverlap != nullptr && face <= 1 ? edgeOverlap[3] : 0};
	auto overlapF = [&overlap](int_t edge) -> tess_coord_t
	{
		return overlap[edge] != 0 ? kDsiGreedySeamOverlap : (tess_coord_t)0.0f;
	};
	// See dsiGetStackLowWater()'s own comment (DsiEarlyInit.h).
	dsiNoteStackDepth();
	Tessellator &t = Tessellator::instance;
	t.setBrightness(key.brightness & 0x00FFFFFF); // bits 24-31: the smooth-lighting corner code
	t.setColorOpaque((int_t)key.red, (int_t)key.green, (int_t)key.blue);

	// Tiled merge: the run was allowed past DSI_GREEDY_MAX_MERGE because this
	// tile has its own repeating texture (dsiEnsureTerrainTile()). If writing
	// it that way fails after all (Tessellator state the fast path does not
	// take), never stretch the tile across the whole run: emit the run as
	// the single-block faces it covers instead -- correct, just unmerged.
	if (tiled && (width > 1 || height > 1))
	{
		// Top faces carry the seam overlap (kDsiGreedySeamOverlap) like the
		// atlas path below; the tile's UV span grows with the rectangle, so
		// it stretches by under 6.25% of a block per overlapped edge.
		tess_coord_t tx = (tess_coord_t)x, tz = (tess_coord_t)z;
		tess_coord_t tw = (tess_coord_t)width, th = (tess_coord_t)height;
		// The same face on integer sixteenths first (the seam overlap is one
		// sixteenth, kDsiGreedySeamOverlap): no float or double work per vertex.
		if (t.addAxisAlignedFaceTiledSixteenthsDsi(face, x * 16 - overlap[0], y * 16, z * 16 - overlap[2],
				width * 16 + overlap[0] + overlap[1], height * 16 + overlap[2] + overlap[3], key.texture))
			return;
		if (overlap[0] | overlap[1] | overlap[2] | overlap[3])
		{
			tx -= overlapF(0);
			tw += overlapF(0) + overlapF(1);
			tz -= overlapF(2);
			th += overlapF(2) + overlapF(3);
		}
		if (t.addAxisAlignedFaceTiledDsi(face, tx, (tess_coord_t)y, tz, tw, th, key.texture))
		{
			return;
		}
		for (int_t dv = 0; dv < height; ++dv)
		{
			for (int_t du = 0; du < width; ++du)
			{
				int_t cx = x, cy = y, cz = z;
				if (face <= 1) { cx += du; cz += dv; }
				else if (face <= 3) { cx += du; cy += dv; }
				else { cz += du; cy += dv; }
				emitQuad(face, key, cx, cy, cz, 1, 1, false);
			}
		}
		return;
	}

	// The same face from integers: corners in sixteenths of a block (the seam
	// overlap is exactly one), texture coordinates from the tile's cached t16
	// values -- the words the float path below writes, without its ~60 soft-
	// float operations per face (an ARM-emulated profile of section builds:
	// dsiPackFastTerrainVertex()'s multiplies and conversions were ~8% of it).
	TileUvT16 tileUv;
	if (tileUvT16(ConnectedTextures::peekTerrainTextureId(), key.texture, tileUv))
	{
		if (t.addAxisAlignedFaceSixteenthsDsi(face, x * 16 - overlap[0], y * 16, z * 16 - overlap[2],
				width * 16 + overlap[0] + overlap[1], height * 16 + overlap[2] + overlap[3],
				tileUv.u0, tileUv.u1, tileUv.v0, tileUv.v1))
			return;
	}

	tess_coord_t u0, u1, v0, v1;
	tileAtlasUv(key.texture, u0, u1, v0, v1);

	// See kDsiGreedySeamOverlap: grass top faces only, and only towards the
	// neighbouring grass tops (edgeOverlap, worked out by the caller), so
	// nothing sticks out at a terrain edge.
	tess_coord_t fx = (tess_coord_t)x;
	tess_coord_t fy = (tess_coord_t)y;
	tess_coord_t fz = (tess_coord_t)z;
	tess_coord_t fw = (tess_coord_t)width;
	tess_coord_t fh = (tess_coord_t)height;
	if (overlap[0] | overlap[1] | overlap[2] | overlap[3])
	{
		fx -= overlapF(0);
		fw += overlapF(0) + overlapF(1);
		fz -= overlapF(2);
		fh += overlapF(2) + overlapF(3);
	}
	// Tessellator.h's addAxisAlignedFaceWithUVFast() guard now also admits
	// DSI_PLATFORM. Verified bit-for-bit against the manual per-vertex
	// switch this replaced (all 6 faces, including the U-mirroring on faces
	// 2/5): writeFastTerrainVertex() (Tessellator.cpp) writes the exact same
	// 8-word raw layout addVertex()/addVertexWithUV() do, just without the
	// per-vertex setTextureUV() call and float-state bookkeeping each of
	// those four addVertex() calls paid on this FPU-less ARM9. width/height
	// here are already each face's own X/Z, X/Y or Z/Y pair -- the same
	// parameters addAxisAlignedFaceWithUVFast() itself expects, no remapping
	// needed. Falls through to the manual path below only on a Tessellator
	// state this call doesn't support (never expected here: this file
	// always has texture/color/brightness set and no normals), so the
	// fallback costs nothing in the case that actually happens.
	if (!t.addAxisAlignedFaceWithUVFast(face, fx, fy, fz, fw, fh, u0, u1, v0, v1))
	{
		switch (face)
		{
			case 0: // Y-, width=X, height=Z
				addVertex(t, fx,      fy, fz + fh, u0, v1);
				addVertex(t, fx,      fy, fz,      u0, v0);
				addVertex(t, fx + fw, fy, fz,      u1, v0);
				addVertex(t, fx + fw, fy, fz + fh, u1, v1);
				break;
			case 1: // Y+, width=X, height=Z
				addVertex(t, fx + fw, fy + 1.0f, fz + fh, u1, v1);
				addVertex(t, fx + fw, fy + 1.0f, fz,      u1, v0);
				addVertex(t, fx,      fy + 1.0f, fz,      u0, v0);
				addVertex(t, fx,      fy + 1.0f, fz + fh, u0, v1);
				break;
			case 2: // Z-, width=X, height=Y; texture U is mirrored
				addVertex(t, fx,      fy + fh, fz, u1, v0);
				addVertex(t, fx + fw, fy + fh, fz, u0, v0);
				addVertex(t, fx + fw, fy,      fz, u0, v1);
				addVertex(t, fx,      fy,      fz, u1, v1);
				break;
			case 3: // Z+, width=X, height=Y
				addVertex(t, fx,      fy + fh, fz + 1.0f, u0, v0);
				addVertex(t, fx,      fy,      fz + 1.0f, u0, v1);
				addVertex(t, fx + fw, fy,      fz + 1.0f, u1, v1);
				addVertex(t, fx + fw, fy + fh, fz + 1.0f, u1, v0);
				break;
			case 4: // X-, width=Z, height=Y
				addVertex(t, fx, fy + fh, fz + fw, u1, v0);
				addVertex(t, fx, fy + fh, fz,      u0, v0);
				addVertex(t, fx, fy,      fz,      u0, v1);
				addVertex(t, fx, fy,      fz + fw, u1, v1);
				break;
			case 5: // X+, width=Z, height=Y; texture U is mirrored
				addVertex(t, fx + 1.0f, fy,      fz + fw, u0, v1);
				addVertex(t, fx + 1.0f, fy,      fz,      u1, v1);
				addVertex(t, fx + 1.0f, fy + fh, fz,      u1, v0);
				addVertex(t, fx + 1.0f, fy + fh, fz + fw, u0, v0);
				break;
		}
	}
}

// Same atlas-tile math RenderBlocks.cpp uses (see kDsiGreedyUvGuard above).
static void tileAtlasUv(int_t texture, tess_coord_t &u0, tess_coord_t &u1, tess_coord_t &v0, tess_coord_t &v1)
{
	const tess_coord_t atlasU = (tess_coord_t)((texture & 0xf) << 4);
	const tess_coord_t atlasV = (tess_coord_t)(texture & 0xf0);
	u0 = atlasU / 256.0f;
	v0 = atlasV / 256.0f;
	u1 = (atlasU + (tess_coord_t)16.0f - kDsiGreedyUvGuard) / 256.0f;
	v1 = (atlasV + (tess_coord_t)16.0f - kDsiGreedyUvGuard) / 256.0f;
}

// ---------------------------------------------------------------- Smooth Lighting
// Only reached with the option on: with it off the greedy pass is exactly the
// one it was before (same FaceKey, same merge loop), and nothing below runs.
// With it on, each exposed face also gets the light and shade of its four
// corners, worked out in integers the way Java's smooth lighting shades them.
// A face whose corners agree ("flat") keeps the plain path with that light
// and shade, so it merges as usual; a face with a gradient is taken out of the
// merge and written on its own with one light and colour per corner.

struct SmoothCorners
{
	int_t light[4];           // packed (sky << 20) | (block << 4); corner = v * 2 + u
	unsigned short shade[4];  // 256 = unshaded
};
// Light of the cells around the section being built (the slab's one-cell border, same layout),
// sky << 4 | block, 0xFF = not read yet: each is read once per section
// instead of once per face that needs it.
struct SmoothLightCache
{
	bool valid = false;
	int_t ox = 0, oy = 0, oz = 0;
	std::uint8_t light[kSlabSide * kSlabSide * kSlabSide];
};
SmoothLightCache g_smoothLight;

inline bool slabHasCell(const SectionSlab &s, int_t x, int_t y, int_t z)
{
	return x >= s.ox - 1 && x <= s.ox + 16 && y >= s.oy - 1 && y <= s.oy + 16 && z >= s.oz - 1 && z <= s.oz + 16;
}

// A cell's light as sky << 4 | block: the section's nibbles directly when the
// slab holds the cell and its block does not borrow its neighbours' light
// (ChunkCache::getLightBrightnessForSkyBlocks()'s fast branch, without its
// virtual calls), else that accessor.
inline std::uint8_t smoothLightRead(ChunkCache &cc, const SectionSlab &s, int_t x, int_t y, int_t z)
{
#if PLATFORM_FAST_CHUNK_BLOCK_READS
	if (slabHasCell(s, x, y, z) && !Block::useNeighborBrightness[s.at(x, y, z)])
	{
		if (const ExtendedBlockStorage *section = cc.dsiFastSectionAt(x, y, z))
		{
			const int_t sx = x & 15, sy = y & 15, sz = z & 15;
			return static_cast<std::uint8_t>((section->getExtSkylightValue(sx, sy, sz) << 4) |
			                                 section->getExtBlocklightValue(sx, sy, sz));
		}
	}
#endif
	const int_t packed = cc.getLightBrightnessForSkyBlocks(x, y, z, 0);
	return static_cast<std::uint8_t>((((packed >> 20) & 15) << 4) | ((packed >> 4) & 15));
}

// A light cache miss of computeSmoothCorners(): the cell read into its slot.
__attribute__((noinline)) unsigned smoothLightFill(ChunkCache &cc, const SectionSlab &s, std::uint8_t *slot,
	int_t x, int_t y, int_t z)
{
	const std::uint8_t l = smoothLightRead(cc, s, x, y, z);
	*slot = l;
	return l;
}


// The face of cell (x, y, z) on `face`: its four corners. Per corner the light
// is the average of the cell in front of the face and the three around that
// corner (a solid one counts as the cell in front); the shade falls with each
// solid neighbour (1.0, 0.8, 0.6; 0.4 when both sides are solid). Returns true
// when all four corners agree.
bool computeSmoothCorners(ChunkCache &cc, const SectionSlab &slab, int_t face, int_t x, int_t y, int_t z,
	                      SmoothCorners &out)
{
	int_t nx = x, ny = y, nz = z;
	int_t ux = 0, uy = 0, uz = 0, vx = 0, vy = 0, vz = 0;
	switch (face)
	{
		case 0: --ny; ux = 1; vz = 1; break;
		case 1: ++ny; ux = 1; vz = 1; break;
		case 2: --nz; ux = 1; vy = 1; break;
		case 3: ++nz; ux = 1; vy = 1; break;
		case 4: --nx; uz = 1; vy = 1; break;
		default: ++nx; uz = 1; vy = 1; break;
	}
	// Lighting off: the corner light cannot be seen (see makeFaceKey()), only
	// the shade of the solid cells around each corner. The eight cells around
	// the one in front of the face are always inside the slab (the section
	// plus its one-cell border, corners included), so they are eight table
	// reads off one index; their opacity bits pick the four corner shades
	// from a 256-entry table (2 bits a corner: 256, 205, 154, 102).
	if (!dsiGetLighting())
	{
		static std::uint8_t shadeCode[256];
		static bool shadeCodeReady = false;
		if (!shadeCodeReady)
		{
			for (int_t m = 0; m < 256; ++m)
			{
				// bit = (dv + 1) * 3 + (du + 1), skipping the centre (4).
				auto solidAt = [m](int_t du, int_t dv) -> bool
				{
					int_t bit = (dv + 1) * 3 + (du + 1);
					if (bit > 4)
						--bit;
					return ((m >> bit) & 1) != 0;
				};
				int_t code = 0;
				for (int_t cv = 0; cv < 2; ++cv)
				{
					for (int_t cu = 0; cu < 2; ++cu)
					{
						const int_t du = cu ? 1 : -1, dv = cv ? 1 : -1;
						const bool s1 = solidAt(du, 0), s2 = solidAt(0, dv), c = solidAt(du, dv);
						const int_t level = (s1 && s2) ? 3 : (s1 ? 1 : 0) + (s2 ? 1 : 0) + (c ? 1 : 0);
						code |= level << ((cv * 2 + cu) * 2);
					}
				}
				shadeCode[m] = static_cast<std::uint8_t>(code);
			}
			shadeCodeReady = true;
		}
		const int_t stepU = ux + uz * kSlabSide + uy * kSlabSide * kSlabSide;
		const int_t stepV = vx + vz * kSlabSide + vy * kSlabSide * kSlabSide;
		const std::uint8_t *centre = slab.ids +
			((ny - slab.oy + 1) * kSlabSide + (nz - slab.oz + 1)) * kSlabSide + (nx - slab.ox + 1);
		const bool *opaque = slab.opaque;
		const unsigned around =
			(opaque[centre[-stepV - stepU]] ? 1u : 0u) | (opaque[centre[-stepV]] ? 2u : 0u) |
			(opaque[centre[-stepV + stepU]] ? 4u : 0u) | (opaque[centre[-stepU]] ? 8u : 0u) |
			(opaque[centre[stepU]] ? 16u : 0u) | (opaque[centre[stepV - stepU]] ? 32u : 0u) |
			(opaque[centre[stepV]] ? 64u : 0u) | (opaque[centre[stepV + stepU]] ? 128u : 0u);
		(void)cc;
		out.light[0] = out.light[1] = out.light[2] = out.light[3] = 0x00F000F0;
		if (around == 0u)
		{
			out.shade[0] = out.shade[1] = out.shade[2] = out.shade[3] = 256;
			return true;
		}
		static const unsigned short kShadeLevel[4] = {256, 205, 154, 102};
		const unsigned code = shadeCode[around];
		out.shade[0] = kShadeLevel[code & 3u];
		out.shade[1] = kShadeLevel[(code >> 2) & 3u];
		out.shade[2] = kShadeLevel[(code >> 4) & 3u];
		out.shade[3] = kShadeLevel[(code >> 6) & 3u];
		return code == 0x00u || code == 0x55u || code == 0xAAu || code == 0xFFu;
	}
	// Lighting on: the eight cells around the one in front of the face are in
	// the slab (opacity) and in the section's light cache (one cell of
	// border), each a fixed stride off one index in both. Per corner the
	// four lights are summed with sky and block packed apart in one word
	// (sky << 8 | block: four 4-bit values cannot carry into each other).
	if (!g_smoothLight.valid || g_smoothLight.ox != slab.ox || g_smoothLight.oy != slab.oy || g_smoothLight.oz != slab.oz)
	{
		std::memset(g_smoothLight.light, 0xFF, sizeof(g_smoothLight.light));
		g_smoothLight.ox = slab.ox;
		g_smoothLight.oy = slab.oy;
		g_smoothLight.oz = slab.oz;
		g_smoothLight.valid = true;
	}
	const int_t stepU = ux + uz * kSlabSide + uy * kSlabSide * kSlabSide;
	const int_t stepV = vx + vz * kSlabSide + vy * kSlabSide * kSlabSide;
	const std::uint8_t *centre = slab.ids +
		((ny - slab.oy + 1) * kSlabSide + (nz - slab.oz + 1)) * kSlabSide + (nx - slab.ox + 1);
	// Same layout and strides as the slab: every cell read is in the section
	// or its one-cell border (see above), so the cache is slab-sized.
	std::uint8_t *const lightCentre = g_smoothLight.light + (centre - slab.ids);
	const int_t lightStepU = stepU;
	const int_t lightStepV = stepV;
	const bool *opaque = slab.opaque;
	// A neighbour's light, packed: from the cache, read on a miss (its world
	// coordinates are only worked out then).
	// The cached read is inline at every use (an out-of-line call per read,
	// its prologue and epilogue, was most of what a hit cost); only a miss
	// calls out to read the cell.
	auto packedLight = [&](int_t du, int_t dv) __attribute__((always_inline)) -> unsigned
	{
		std::uint8_t *const slot = lightCentre + du * lightStepU + dv * lightStepV;
		unsigned l = *slot;
		if (__builtin_expect(l == 0xFFu, 0))
			l = smoothLightFill(cc, slab, slot, nx + du * ux + dv * vx, ny + du * uy + dv * vy, nz + du * uz + dv * vz);
		return ((l >> 4) << 8) | (l & 15u);
	};
	const unsigned centreLight = packedLight(0, 0);
	// The eight cells around, by hand: a solid one counts as the cell in
	// front (and its light is never read).
	const bool sMM = opaque[centre[-stepV - stepU]], sM0 = opaque[centre[-stepV]], sMP = opaque[centre[-stepV + stepU]];
	const bool s0M = opaque[centre[-stepU]], s0P = opaque[centre[stepU]];
	const bool sPM = opaque[centre[stepV - stepU]], sP0 = opaque[centre[stepV]], sPP = opaque[centre[stepV + stepU]];
	// Open all round with one light (most faces in the open: the same sky
	// light everywhere): every corner is the centre's light, unshaded -- the
	// sums and shades below give exactly that.
	if (!(sMM | sM0 | sMP | s0M | s0P | sPM | sP0 | sPP) &&
		packedLight(0, -1) == centreLight && packedLight(-1, 0) == centreLight &&
		packedLight(1, 0) == centreLight && packedLight(0, 1) == centreLight &&
		packedLight(-1, -1) == centreLight && packedLight(1, -1) == centreLight &&
		packedLight(-1, 1) == centreLight && packedLight(1, 1) == centreLight)
	{
		const int_t light = static_cast<int_t>(((centreLight >> 8) << 20) | ((centreLight & 0xFFu) << 4));
		out.light[0] = out.light[1] = out.light[2] = out.light[3] = light;
		out.shade[0] = out.shade[1] = out.shade[2] = out.shade[3] = 256;
		return true;
	}
	const unsigned lM0 = sM0 ? centreLight : packedLight(0, -1);
	const unsigned l0M = s0M ? centreLight : packedLight(-1, 0);
	const unsigned l0P = s0P ? centreLight : packedLight(1, 0);
	const unsigned lP0 = sP0 ? centreLight : packedLight(0, 1);
	// A corner cell only counts when not both of its sides are solid.
	const unsigned lMM = (sMM || (sM0 && s0M)) ? centreLight : packedLight(-1, -1);
	const unsigned lMP = (sMP || (sM0 && s0P)) ? centreLight : packedLight(1, -1);
	const unsigned lPM = (sPM || (sP0 && s0M)) ? centreLight : packedLight(-1, 1);
	const unsigned lPP = (sPP || (sP0 && s0P)) ? centreLight : packedLight(1, 1);
	static const unsigned short kShade[4] = {256, 205, 154, 102};
	auto corner = [&](int_t index, bool s1, bool s2, bool c, unsigned l1, unsigned l2, unsigned lc)
	{
		const unsigned sum = centreLight + l1 + l2 + lc;
		out.light[index] = static_cast<int_t>(((sum >> 10) << 20) | (((sum & 0xFFu) >> 2) << 4));
		out.shade[index] = kShade[(s1 && s2) ? 3 : (s1 ? 1 : 0) + (s2 ? 1 : 0) + (c ? 1 : 0)];
	};
	// corner = v * 2 + u: (u side, v side, the diagonal)
	corner(0, s0M, sM0, sMM, l0M, lM0, lMM);
	corner(1, s0P, sM0, sMP, l0P, lM0, lMP);
	corner(2, s0M, sP0, sPM, l0M, lP0, lPM);
	corner(3, s0P, sP0, sPP, l0P, lP0, lPP);
	return out.light[1] == out.light[0] && out.light[2] == out.light[0] && out.light[3] == out.light[0] &&
	       out.shade[1] == out.shade[0] && out.shade[2] == out.shade[0] && out.shade[3] == out.shade[0];
}

// A face of one cell whose corners differ: four vertices, each with its own
// light and colour (the key's red/green/blue are the unshaded base). Same
// vertex order and texture mapping as emitQuad()'s manual path for 1 x 1.
// A face's four vertices in the order the integer face emitter
// (Tessellator::addAxisAlignedFaceSixteenthsDsi()) writes them, with the
// corner (v * 2 + u) each one is.
struct SmoothVtx { signed char dx, dy, dz, usel, vsel, corner; };
const SmoothVtx kVerts[6][4] = {
	{ {0, 0, 1, 0, 1, 2}, {0, 0, 0, 0, 0, 0}, {1, 0, 0, 1, 0, 1}, {1, 0, 1, 1, 1, 3} }, // Y-
	{ {1, 1, 1, 1, 1, 3}, {1, 1, 0, 1, 0, 1}, {0, 1, 0, 0, 0, 0}, {0, 1, 1, 0, 1, 2} }, // Y+
	{ {0, 1, 0, 1, 0, 2}, {1, 1, 0, 0, 0, 3}, {1, 0, 0, 0, 1, 1}, {0, 0, 0, 1, 1, 0} }, // Z-
	{ {0, 1, 1, 0, 0, 2}, {0, 0, 1, 0, 1, 0}, {1, 0, 1, 1, 1, 1}, {1, 1, 1, 1, 0, 3} }, // Z+
	{ {0, 1, 1, 1, 0, 3}, {0, 1, 0, 0, 0, 2}, {0, 0, 0, 0, 1, 0}, {0, 0, 1, 1, 1, 1} }, // X-
	{ {1, 0, 1, 0, 1, 1}, {1, 0, 0, 1, 1, 0}, {1, 1, 0, 1, 0, 2}, {1, 1, 1, 0, 0, 3} }, // X+
};

// overlap: the seam overlap of a top/bottom face, in sixteenths per edge
// ([0] -X, [1] +X, [2] -Z, [3] +Z), or nullptr.
void emitSmoothQuad(int_t face, const FaceKey &key, const SmoothCorners &sc, int_t x, int_t y, int_t z,
	                const int_t *overlap = nullptr)
{
	Tessellator &t = Tessellator::instance;
	// Integer path first: the same words the per-vertex calls below write
	// (kVerts' corner order is the one addAxisAlignedFaceSixteenthsDsi() writes
	// its four corners in), without their float conversions -- ~60 soft-float
	// operations a face. A face whose corners differ in light gets a
	// brightness word per vertex too.
	{
		TileUvT16 tileUv;
		if (tileUvT16(ConnectedTextures::peekTerrainTextureId(), key.texture, tileUv))
		{
			std::int32_t colors[4];
			std::int32_t lights[4];
			for (int_t i = 0; i < 4; ++i)
			{
				const int_t corner = kVerts[face][i].corner;
				const int_t shade = sc.shade[corner];
				colors[i] = Tessellator::packOpaqueColorWord((int_t)((key.red * shade) >> 8),
					(int_t)((key.green * shade) >> 8), (int_t)((key.blue * shade) >> 8));
				lights[i] = sc.light[corner];
			}
			const bool oneLight = sc.light[1] == sc.light[0] && sc.light[2] == sc.light[0] && sc.light[3] == sc.light[0];
			t.setBrightness(sc.light[0]);
			t.setColorOpaque((int_t)key.red, (int_t)key.green, (int_t)key.blue);
			const int_t o0 = overlap != nullptr && face <= 1 ? overlap[0] : 0;
			const int_t o1 = overlap != nullptr && face <= 1 ? overlap[1] : 0;
			const int_t o2 = overlap != nullptr && face <= 1 ? overlap[2] : 0;
			const int_t o3 = overlap != nullptr && face <= 1 ? overlap[3] : 0;
			if (t.addAxisAlignedFaceSixteenthsDsi(face, x * 16 - o0, y * 16, z * 16 - o2,
					16 + o0 + o1, 16 + o2 + o3, tileUv.u0, tileUv.u1, tileUv.v0, tileUv.v1, 0, colors,
					oneLight ? nullptr : lights))
				return;
		}
	}
	tess_coord_t u0, u1, v0, v1;
	tileAtlasUv(key.texture, u0, u1, v0, v1);
	for (int_t i = 0; i < 4; ++i)
	{
		const SmoothVtx &vt = kVerts[face][i];
		const int_t shade = sc.shade[vt.corner];
		t.setBrightness(sc.light[vt.corner]);
		t.setColorOpaque((int_t)((key.red * shade) >> 8), (int_t)((key.green * shade) >> 8),
		                 (int_t)((key.blue * shade) >> 8));
		addVertex(t, (tess_coord_t)(x + vt.dx), (tess_coord_t)(y + vt.dy), (tess_coord_t)(z + vt.dz),
		          vt.usel ? u1 : u0, vt.vsel ? v1 : v0);
	}
}

// Smooth lighting's corner code, kept in bits 24-31 of a face key's
// brightness word: 2 bits a corner (corner = v * 2 + u), 0..3 = shade 1.0,
// 0.8, 0.6, 0.4; 0 for a face whose corners all agree (its shade is then
// folded into the key's colour). Faces with the same code merge like any
// other, along u only when no corner pair differs along u, along v only when
// none differs along v -- the merged quad then interpolates exactly what the
// separate faces showed. Without this every face with a gradient was a quad
// of its own: 3-4x the quads, and the repack/compile time that scales with
// them (log 7fc7fac0: 85-140 ms per section build with smooth lighting on).
inline unsigned aoCodeOf(const FaceKey &key) { return static_cast<unsigned>(key.brightness) >> 24; }
inline bool aoMergesAlongU(unsigned code)
{
	return code == 0u || ((code & 3u) == ((code >> 2) & 3u) && ((code >> 4) & 3u) == ((code >> 6) & 3u));
}
inline bool aoMergesAlongV(unsigned code)
{
	return code == 0u || ((code & 3u) == ((code >> 4) & 3u) && ((code >> 2) & 3u) == ((code >> 6) & 3u));
}
inline unsigned aoLevelOfShade(unsigned short shade)
{
	return shade >= 256 ? 0u : shade >= 205 ? 1u : shade >= 154 ? 2u : 3u;
}

// A run of faces with the same corner code: one quad, one colour per corner.
// False when the integer emitters do not take it (the caller then writes the
// faces one by one).
bool emitAoRun(int_t face, const FaceKey &key, int_t x, int_t y, int_t z, int_t width, int_t height,
	           bool tiled, const int_t *overlap)
{
	static const unsigned short kLevelShade[4] = {256, 205, 154, 102};
	const unsigned code = aoCodeOf(key);
	Tessellator &t = Tessellator::instance;
	std::int32_t colors[4];
	for (int_t i = 0; i < 4; ++i)
	{
		const int_t shade = kLevelShade[(code >> (kVerts[face][i].corner * 2)) & 3u];
		colors[i] = Tessellator::packOpaqueColorWord((int_t)((key.red * shade) >> 8),
			(int_t)((key.green * shade) >> 8), (int_t)((key.blue * shade) >> 8));
	}
	t.setBrightness(key.brightness & 0x00FFFFFF);
	t.setColorOpaque((int_t)key.red, (int_t)key.green, (int_t)key.blue);
	const int_t o0 = overlap != nullptr && face <= 1 ? overlap[0] : 0;
	const int_t o1 = overlap != nullptr && face <= 1 ? overlap[1] : 0;
	const int_t o2 = overlap != nullptr && face <= 1 ? overlap[2] : 0;
	const int_t o3 = overlap != nullptr && face <= 1 ? overlap[3] : 0;
	if (tiled && (width > 1 || height > 1))
		return t.addAxisAlignedFaceTiledSixteenthsDsi(face, x * 16 - o0, y * 16, z * 16 - o2,
			width * 16 + o0 + o1, height * 16 + o2 + o3, key.texture, colors);
	TileUvT16 tileUv;
	if (!tileUvT16(ConnectedTextures::peekTerrainTextureId(), key.texture, tileUv))
		return false;
	return t.addAxisAlignedFaceSixteenthsDsi(face, x * 16 - o0, y * 16, z * 16 - o2,
		width * 16 + o0 + o1, height * 16 + o2 + o3, tileUv.u0, tileUv.u1, tileUv.v0, tileUv.v1, 0, colors);
}

static void faceCellCoordinates(int_t face, int_t slice, int_t u, int_t v,
	                            int_t x0, int_t y0, int_t z0,
	                            int_t &x, int_t &y, int_t &z)
{
	if (face <= 1)
	{
		x = x0 + u;
		y = y0 + slice;
		z = z0 + v;
	}
	else if (face <= 3)
	{
		x = x0 + u;
		y = y0 + v;
		z = z0 + slice;
	}
	else
	{
		x = x0 + slice;
		y = y0 + v;
		z = z0 + u;
	}
}
} // namespace

bool dsi_section_buried(ChunkCache &cc, int ox, int oy, int oz)
{
	return sectionBuriedImpl(cc, ox, oy, oz);
}

namespace
{
// A cell's id through the section view when it covers it, else the cache
// (kNotResident outside the resident chunks).
inline int_t greedyIdAt(ChunkCache &cc, const DsiGreedySectionView *view, int_t x0, int_t y0, int_t z0,
	int_t x, int_t y, int_t z)
{
	if (y < 0 || y >= Chunk::WORLD_HEIGHT)
		return 0;
	const int_t lx = x - x0, ly = y - y0, lz = z - z0;
	if (view != nullptr && lx >= -1 && lx <= 16 && ly >= -1 && ly <= 16 && lz >= -1 && lz <= 16)
		return view->ids[((ly + 1) * 18 + (lz + 1)) * 18 + (lx + 1)];
	if (!cc.hasResidentChunkAtBlock(x, z))
		return kNotResident;
	return cc.getBlockId(x, y, z);
}
}

// Build-step serial (dsi_greedy_new_step()): what the memos below computed
// stands for the rest of the step -- the world does not change inside one.
unsigned g_greedyStepSerial = 1;
void dsi_greedy_new_step()
{
	++g_greedyStepSerial;
}

// Fluid colours (the biome blend under a column) stand while nothing they read
// can have changed: the same world, the same loaded chunks (topology), the
// same renderers (an option change rebuilds them) and textures. Water that
// keeps flowing rebuilds the same sections over and over; their colours now
// come from the memo instead of nine biome lookups a column each time.
void dsi_fluid_color_context(const void *world, unsigned topology, unsigned layoutEpoch, unsigned textureEpoch)
{
	static const void *s_world = nullptr;
	static unsigned s_topology = 0, s_layout = 0, s_texture = 0;
	if (world != s_world || topology != s_topology || layoutEpoch != s_layout || textureEpoch != s_texture ||
		topology == 0u)
	{
		s_world = world;
		s_topology = topology;
		s_layout = layoutEpoch;
		s_texture = textureEpoch;
		++g_fluidColorEpoch;
	}
}

namespace
{
// dsi_water_top_mergeable() for a whole layer of a section at once, as bit
// rows (bit lx of row lz): each cell asked its 3x3 neighbours and the 3x3
// above one by one through the general id, residency and metadata reads --
// ~20 of them a water cell, twice (the per-block pass and the merge), and over
// an ocean that was nearly half of a section build (ARM-emulated profile).
// Same answers, from rows of 18 cells (the section and its border) combined
// with shifts and ANDs.
struct WaterTopMask
{
	// Kept while no block or metadata was written and the loaded chunks
	// stand: the per-block pass and the water merge of a build ask for the
	// same layers, usually in different build steps, and over an ocean the
	// rows were ~26% of a section build -- worked out twice.
	unsigned writeSerial = 0;
	unsigned epoch = 0;
	int x0 = 0, y0 = 0, z0 = 0;
	const DsiGreedySectionView *view = nullptr;
	std::uint32_t layers = 0;      // bit ly: rows[ly] worked out this step
	std::uint32_t rows[16][16];    // [ly][lz], bit lx
};
WaterTopMask g_waterTopMask;

const std::uint32_t *waterTopRows(ChunkCache &cc, const DsiGreedySectionView *view, int x0, int y0, int z0, int ly)
{
	WaterTopMask &m = g_waterTopMask;
	if (m.writeSerial != g_dsiChunkWriteSerial || m.epoch != g_fluidColorEpoch ||
		m.x0 != x0 || m.y0 != y0 || m.z0 != z0 || m.view != view)
	{
		m.writeSerial = g_dsiChunkWriteSerial;
		m.epoch = g_fluidColorEpoch;
		m.x0 = x0; m.y0 = y0; m.z0 = z0;
		m.view = view;
		m.layers = 0;
	}
	if ((m.layers >> ly) & 1u)
		return m.rows[ly];
	const int_t y = y0 + ly;
	const auto idAt = [&](int_t ax, int_t ay, int_t az) { return greedyIdAt(cc, view, x0, y0, z0, ax, ay, az); };
	const auto isWater = [](int_t id) { return id == 8 || id == 9; };
	// Residency per chunk column of the 18 x 18 border (3 x 3 chunks).
	bool resident[3][3];
	for (int_t cz = 0; cz < 3; ++cz)
		for (int_t cx = 0; cx < 3; ++cx)
			resident[cz][cx] = cc.hasResidentChunkAtBlock(x0 - 16 + cx * 16, z0 - 16 + cz * 16);
	const auto slot = [](int_t l) { return l < 0 ? 0 : (l > 15 ? 2 : 1); };
	std::uint32_t still[18];   // water, resident, metadata 0 -- at y
	std::uint32_t above[18];   // water at y + 1
	// The section view holds every cell of these rows (y - 1 .. y + 1 of the
	// 18 x 18 border): read straight from its rows when there is one.
	const bool viewRows = view != nullptr && y + 1 < Chunk::WORLD_HEIGHT;
	for (int_t lz = -1; lz <= 16; ++lz)
	{
		std::uint32_t st = 0, ab = 0;
		const int_t z = z0 + lz;
		const std::uint8_t *rowHere = viewRows ? &view->ids[((ly + 1) * 18 + (lz + 1)) * 18] : nullptr;
		const std::uint8_t *rowAbove = viewRows ? rowHere + 18 * 18 : nullptr;
		// The sixteen cells of the middle chunk column: their level-0 test as
		// one read of the row's metadata nibbles (eight bytes) instead of a
		// section lookup and a nibble read per water cell -- most of what an
		// ocean section's translucent pass spent here.
		std::uint32_t middleWater = 0;
		if (viewRows)
			for (int_t lx = 0; lx < 16; ++lx)
				if (isWater(rowHere[lx + 1]))
					middleWater |= 1u << (lx + 1);
		bool middleDone = false;
#if PLATFORM_FAST_CHUNK_BLOCK_READS
		if (middleWater != 0 && resident[slot(lz)][1])
		{
			const ExtendedBlockStorage *section = cc.dsiFastSectionAt(x0, y, z);
			if (section != nullptr)
			{
				const std::uint32_t zero = section->metadataNibbles().zeroMaskRow(y & 15, z & 15);
				if (zero != 0xFFFFFFFFu)
				{
					st |= (zero << 1) & middleWater;
					middleDone = true;
				}
			}
		}
#endif
		for (int_t lx = -1; lx <= 16; ++lx)
		{
			const int_t x = x0 + lx;
			const std::uint32_t bit = 1u << (lx + 1);
			const int_t idHere = viewRows ? rowHere[lx + 1] : idAt(x, y, z);
			if (isWater(viewRows ? rowAbove[lx + 1] : idAt(x, y + 1, z)))
				ab |= bit;
			if (middleDone && lx >= 0 && lx < 16)
				continue; // done above
			if (!isWater(idHere) || !resident[slot(lz)][slot(lx)])
				continue;
			int_t meta;
#if PLATFORM_FAST_CHUNK_BLOCK_READS
			const ExtendedBlockStorage *section = cc.dsiFastSectionAt(x, y, z);
			meta = section != nullptr ? section->getExtBlockMetadata(x & 15, y & 15, z & 15) : cc.getBlockMetadata(x, y, z);
#else
			meta = cc.getBlockMetadata(x, y, z);
#endif
			if (meta == 0)
				st |= bit;
		}
		still[lz + 1] = st;
		above[lz + 1] = ab;
	}
	const int_t iceId = Block::ice != nullptr ? Block::ice->blockID : -1;
	for (int_t lz = 0; lz < 16; ++lz)
	{
		const int_t r = lz + 1;
		const std::uint32_t v = still[r - 1] & still[r] & still[r + 1];
		const std::uint32_t all9 = v & (v << 1) & (v >> 1);
		const std::uint32_t a = above[r - 1] | above[r] | above[r + 1];
		const std::uint32_t any9 = a | (a << 1) | (a >> 1);
		std::uint32_t row = (all9 & ~any9) >> 1;
		// No top face under ice; and its bottom face must show nothing: water,
		// ice, an opaque cube or an unloaded chunk under it.
		for (std::uint32_t bits = row & 0xFFFFu; bits != 0;)
		{
			const int_t lx = __builtin_ctz(bits);
			bits &= bits - 1u;
			const int_t x = x0 + lx, z = z0 + lz;
			bool ok = idAt(x, y + 1, z) != iceId;
			if (ok)
			{
				const int_t below = idAt(x, y - 1, z);
				ok = isWater(below) || below == iceId || below == kNotResident || isOpaqueBlockId(below);
			}
			if (!ok)
				row &= ~(1u << lx);
		}
		m.rows[ly][lz] = row & 0xFFFFu;
	}
	m.layers |= 1u << ly;
	return m.rows[ly];
}

// The fluid colour of each column of the section being merged (it depends on
// x and z only: the biome blend), worked out once a step instead of per cell.
struct FluidColumnColors
{
	unsigned serial = 0;
	int x0 = 0, z0 = 0;
	Block *block = nullptr;
	std::uint32_t known[16];
	int_t color[256];
};
FluidColumnColors g_fluidColors;
}

// CustomColorizer::getFluidColor() through a per-column memo for this build
// step: a fluid's colour is the biome blend under (x, z), the same for every
// cell of the column, and the blend was up to nine biome lookups per call.
int dsi_fluid_color(Block *block, IBlockAccess *access, int x, int y, int z)
{
	struct Entry { unsigned epoch; int_t x, z; Block *block; int_t color; };
	static Entry memo[256];
	Entry &e = memo[((x & 15) << 4) | (z & 15)];
	if (e.epoch == g_fluidColorEpoch && e.x == x && e.z == z && e.block == block)
		return e.color;
	const int_t color = CustomColorizer::getFluidColor(block, access, x, y, z);
	e.epoch = g_fluidColorEpoch;
	e.x = x; e.z = z;
	e.block = block;
	e.color = color;
	return color;
}

bool dsi_water_top_mergeable(ChunkCache &cc, int x, int y, int z, const DsiGreedySectionView *view,
	int x0, int y0, int z0)
{
	{
		const int lx = x - x0, ly = y - y0, lz = z - z0;
		if ((unsigned)lx < 16u && (unsigned)ly < 16u && (unsigned)lz < 16u)
			return ((waterTopRows(cc, view, x0, y0, z0, ly)[lz] >> lx) & 1u) != 0u;
	}
	const auto idAt = [&](int_t ax, int_t ay, int_t az) { return greedyIdAt(cc, view, x0, y0, z0, ax, ay, az); };
	const auto isWater = [](int_t id) { return id == 8 || id == 9; };
	if (!isWater(idAt(x, y, z)) || !cc.hasResidentChunkAtBlock(x, z) || cc.getBlockMetadata(x, y, z) != 0)
		return false;
	for (int_t dz = -1; dz <= 1; ++dz)
		for (int_t dx = -1; dx <= 1; ++dx)
		{
			if (isWater(idAt(x + dx, y + 1, z + dz)))
				return false;
			if ((dx != 0 || dz != 0) &&
				(!isWater(idAt(x + dx, y, z + dz)) || !cc.hasResidentChunkAtBlock(x + dx, z + dz) ||
				 cc.getBlockMetadata(x + dx, y, z + dz) != 0))
				return false;
		}
	// No top face under ice (RenderBlocks::renderBlockFluids()).
	if (Block::ice != nullptr && idAt(x, y + 1, z) == Block::ice->blockID)
		return false;
	// Its bottom face shows nothing: water, ice or an opaque cube under it.
	const int_t below = idAt(x, y - 1, z);
	if (!(isWater(below) || (Block::ice != nullptr && below == Block::ice->blockID) ||
		  (below != kNotResident && isOpaqueBlockId(below)) || below == kNotResident))
		return false;
	return true;
}

bool dsi_greedy_mesh_water(ChunkCache &cc, int x0, int y0, int z0, const DsiGreedySectionView *view,
	int layerBegin, int layerEnd)
{
	if (Block::waterStill == nullptr)
		return false;
	Block *water = Block::waterStill;
	// Merge key per cell of each layer: brightness and fluid colour; -1 none.
	struct Cell { int_t brightness; int_t color; };
	const int atlas = ConnectedTextures::peekTerrainTextureId();
	const int_t texture = water->getBlockTextureFromSideAndMetadata(1, 0);
	const bool tiled = DSI_GREEDY_TILED_TEXTURES && atlas > 0 && dsiEnsureTerrainTile(atlas, (int)texture);
	const int_t maxMerge = tiled ? 16 : 1;
	// The flat top's height, as renderBlockFluidFlatTop() works it out for a
	// corner with four fluid cells, in sixteenths as the vertex format keeps
	// it (truncated, as the float path's conversion does).
	int_t top16;
	{
		const float percentAir = BlockFluid::getPercentAir(0);
		float sum = 0.0f;
		int_t cnt = 0;
		for (int_t c = 0; c < 4; ++c)
		{
			sum += percentAir * 10.0f;
			cnt += 10;
			sum += percentAir;
			cnt++;
		}
		top16 = (int_t)((1.0f - sum / (float)cnt) * 16.0f);
	}
	bool drew = false;
	for (int_t ly = layerBegin; ly < layerEnd && ly < 16; ++ly)
	{
		Cell cells[256];
		std::uint32_t validRows[16];
		bool any = false;
		const std::uint32_t *const waterTop = waterTopRows(cc, view, x0, y0, z0, ly);
		for (int_t lz = 0; lz < 16; ++lz)
		{
			std::uint32_t valid = 0;
			for (int_t lx = 0; lx < 16; ++lx)
			{
				const int_t x = x0 + lx, y = y0 + ly, z = z0 + lz;
				if (((waterTop[lz] >> lx) & 1u) == 0u)
					continue;
				// The section view can still say water where the cache no
				// longer has the chunk (unloaded between build steps): such a
				// cell has no block (crash log f4939ed4, a null vtable load).
				if (!cc.hasResidentChunkAtBlock(x, z))
					continue;
				const int_t cachedId = cc.getBlockId(x, y, z);
				if (cachedId < 0 || cachedId >= Block::BLOCK_REGISTRY_SIZE || Block::blocksList[cachedId] == nullptr)
					continue;
				Block *block = Block::blocksList[cachedId];
				cells[lz * 16 + lx].brightness = block->getMixedBrightnessForBlock(&cc, x, y, z) & 0x00FFFFFF;
				FluidColumnColors &fc = g_fluidColors;
				if (fc.serial != g_greedyStepSerial || fc.x0 != x0 || fc.z0 != z0 || fc.block != block)
				{
					fc.serial = g_greedyStepSerial;
					fc.x0 = x0; fc.z0 = z0;
					fc.block = block;
					for (std::uint32_t &k : fc.known)
						k = 0;
				}
				if (((fc.known[lz] >> lx) & 1u) == 0u)
				{
					fc.color[lz * 16 + lx] = dsi_fluid_color(block, &cc, x, y, z) & 0xFFFFFF;
					fc.known[lz] |= 1u << lx;
				}
				cells[lz * 16 + lx].color = fc.color[lz * 16 + lx];
				valid |= 1u << lx;
			}
			validRows[lz] = valid;
			any |= valid != 0;
		}
		if (!any)
			continue;
		const auto same = [&](int_t a, int_t b)
		{
			return cells[a].brightness == cells[b].brightness && cells[a].color == cells[b].color;
		};
		std::uint32_t usedRows[16] = {};
		for (int_t v = 0; v < 16; ++v)
		{
			for (std::uint32_t open = validRows[v] & ~usedRows[v]; open != 0;)
			{
				const int_t u = __builtin_ctz(open);
				const int_t first = v * 16 + u;
				int_t width = 1;
				while (width < maxMerge && u + width < 16 &&
					((validRows[v] & ~usedRows[v]) >> (u + width) & 1u) != 0 && same(first, first + width))
					++width;
				int_t height = 1;
				while (height < maxMerge && v + height < 16)
				{
					bool rowMatches = true;
					for (int_t du = 0; du < width && rowMatches; ++du)
						rowMatches = ((validRows[v + height] & ~usedRows[v + height]) >> (u + du) & 1u) != 0 &&
							same(first, (v + height) * 16 + u + du);
					if (!rowMatches)
						break;
					++height;
				}
				const std::uint32_t runBits = ((1u << width) - 1u) << u;
				for (int_t dv = 0; dv < height; ++dv)
					usedRows[v + dv] |= runBits;
				open = validRows[v] & ~usedRows[v] & ~((2u << u) - 1u);

				Tessellator &t = Tessellator::instance;
				const int_t color = cells[first].color;
				t.setBrightness(cells[first].brightness);
				t.setColorOpaque((color >> 16) & 0xff, (color >> 8) & 0xff, color & 0xff);
				const int_t x = x0 + u, y = y0 + ly, z = z0 + v;
				// Top face (side 1): its plane is y + 16 in the emitter's
				// terms, so the run starts top16 - 16 sixteenths above y.
				bool ok = false;
				if (tiled && (width > 1 || height > 1))
					ok = t.addAxisAlignedFaceTiledSixteenthsDsi(1, x * 16, y * 16 + top16 - 16, z * 16,
						width * 16, height * 16, texture);
				if (!ok)
				{
					TileUvT16 tileUv;
					if (tileUvT16(atlas, texture, tileUv))
					{
						ok = true;
						for (int_t dv = 0; dv < height && ok; ++dv)
							for (int_t du = 0; du < width && ok; ++du)
								ok = t.addAxisAlignedFaceSixteenthsDsi(1, (x + du) * 16, y * 16 + top16 - 16,
									(z + dv) * 16, 16, 16, tileUv.u0, tileUv.u1, tileUv.v0, tileUv.v1, 0, nullptr);
					}
				}
				if (!ok)
				{
					// The float path, which always takes it (the per-block
					// pass left these tops to this function).
					const float u0 = (float)((texture & 0xf) << 4) / 256.0f, v0 = (float)(texture & 0xf0) / 256.0f;
					const float u1 = u0 + 16.0f / 256.0f, v1 = v0 + 16.0f / 256.0f;
					const float fy = (float)y + (float)top16 / 16.0f;
					for (int_t dv = 0; dv < height; ++dv)
						for (int_t du = 0; du < width; ++du)
						{
							const float fx = (float)(x + du), fz = (float)(z + dv);
							t.addVertexWithUV(fx, fy, fz, u0, v0);
							t.addVertexWithUV(fx, fy, fz + 1.0f, u0, v1);
							t.addVertexWithUV(fx + 1.0f, fy, fz + 1.0f, u1, v1);
							t.addVertexWithUV(fx + 1.0f, fy, fz, u1, v0);
						}
				}
				drew = true;
			}
		}
	}
	return drew;
}

bool dsi_greedy_mesh_ice(ChunkCache &cc, int x0, int y0, int z0, const DsiGreedySectionView *view)
{
	if (Block::ice == nullptr)
		return false;
	Block *ice = Block::ice;
	const int_t iceId = ice->blockID;
	auto idAt = [&](int_t x, int_t y, int_t z) -> int_t
	{
		if (y < 0 || y >= Chunk::WORLD_HEIGHT)
			return 0;
		const int_t lx = x - x0, ly = y - y0, lz = z - z0;
		if (view != nullptr && lx >= -1 && lx <= 16 && ly >= -1 && ly <= 16 && lz >= -1 && lz <= 16)
			return view->ids[((ly + 1) * 18 + (lz + 1)) * 18 + (lx + 1)];
		if (!cc.hasResidentChunkAtBlock(x, z))
			return kNotResident;
		return cc.getBlockId(x, y, z);
	};
	// The ice cells, per row [y][z], bit x.
	std::uint16_t iceRows[16][16];
	bool anyIce = false;
	for (int_t ly = 0; ly < 16; ++ly)
		for (int_t lz = 0; lz < 16; ++lz)
		{
			std::uint16_t row = 0;
			for (int_t lx = 0; lx < 16; ++lx)
				if (idAt(x0 + lx, y0 + ly, z0 + lz) == iceId)
					row = static_cast<std::uint16_t>(row | (1u << lx));
			iceRows[ly][lz] = row;
			anyIce |= row != 0;
		}
	if (!anyIce)
		return false;

	const int atlas = ConnectedTextures::peekTerrainTextureId();
	const int_t texture = ice->getBlockTextureFromSideAndMetadata(1, 0);
	const bool tiled = DSI_GREEDY_TILED_TEXTURES && atlas > 0 && dsiEnsureTerrainTile(atlas, (int)texture);
	const int_t maxMerge = tiled ? 16 : 1;
	const bool lighting = dsiGetLighting();
	// The per-block path's directional shade (makeFaceKey()'s kShade ratios).
	static const unsigned char kShade[6] = {127, 255, 204, 204, 153, 153};
	bool drew = false;
	for (int_t face = 0; face < 6; ++face)
	{
		const int_t dx = face == 4 ? -1 : (face == 5 ? 1 : 0);
		const int_t dy = face == 0 ? -1 : (face == 1 ? 1 : 0);
		const int_t dz = face == 2 ? -1 : (face == 3 ? 1 : 0);
		for (int_t slice = 0; slice < 16; ++slice)
		{
			// Per cell (u, v) of the slice: the face's brightness, or -1.
			int_t mask[256];
			std::uint32_t validRows[16];
			bool anyFace = false;
			for (int_t v = 0; v < 16; ++v)
			{
				std::uint32_t valid = 0;
				for (int_t u = 0; u < 16; ++u)
				{
					int_t x, y, z;
					faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
					mask[v * 16 + u] = -1;
					if ((iceRows[y - y0][z - z0] >> (x - x0) & 1u) == 0)
						continue;
					const int_t nx = x + dx, ny = y + dy, nz = z + dz;
					const int_t neighbour = idAt(nx, ny, nz);
					// BlockBreakable: no face towards more ice; Block: none
					// towards an opaque cube. Outside the resident chunks
					// counts as opaque (the boundary-face cull).
					if (neighbour == iceId || neighbour == kNotResident || isOpaqueBlockId(neighbour))
						continue;
					mask[v * 16 + u] = lighting ? ice->getMixedBrightnessForBlock(&cc, nx, ny, nz) & 0x00FFFFFF
					                            : 0x00F000F0;
					valid |= 1u << u;
				}
				validRows[v] = valid;
				anyFace |= valid != 0;
			}
			if (!anyFace)
				continue;
			std::uint32_t usedRows[16] = {};
			for (int_t v = 0; v < 16; ++v)
			{
				for (std::uint32_t open = validRows[v] & ~usedRows[v]; open != 0;)
				{
					const int_t u = __builtin_ctz(open);
					const int_t key = mask[v * 16 + u];
					int_t width = 1;
					while (width < maxMerge && u + width < 16 &&
						((validRows[v] & ~usedRows[v]) >> (u + width) & 1u) != 0 && mask[v * 16 + u + width] == key)
						++width;
					int_t height = 1;
					while (height < maxMerge && v + height < 16)
					{
						bool rowMatches = true;
						for (int_t du = 0; du < width && rowMatches; ++du)
							rowMatches = ((validRows[v + height] & ~usedRows[v + height]) >> (u + du) & 1u) != 0 &&
								mask[(v + height) * 16 + u + du] == key;
						if (!rowMatches)
							break;
						++height;
					}
					const std::uint32_t runBits = ((1u << width) - 1u) << u;
					for (int_t dv = 0; dv < height; ++dv)
						usedRows[v + dv] |= runBits;
					open = validRows[v] & ~usedRows[v] & ~((2u << u) - 1u);

					FaceKey faceKey = { texture, key, kShade[face], kShade[face], kShade[face], true };
					int_t x, y, z;
					faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
					emitQuad(face, faceKey, x, y, z, width, height, tiled);
					drew = true;
				}
			}
		}
	}
	return drew;
}

bool dsi_fast_snow_layer(ChunkCache &cc, int x, int y, int z, const DsiGreedySectionView *view,
	int x0, int y0, int z0, bool skipTop)
{
	// RenderBlocks' float path was ~290 us a layer, and a snowy biome has one
	// on nearly every surface column (log 9025c4b6: 59 a section, 17 ms).
	// Same faces, shades and brightness as renderStandardBlock() without AO.
	// With Smooth Lighting on too (user request): a snowy biome's layers
	// went one by one through the AO path (5 quads and ~290 us each), the
	// polygons that ran out on servers; flat-lit like the leaves' merge.
	if (Block::snow == nullptr)
		return false;
	Block *snow = Block::snow;
	const int_t texture = snow->getBlockTextureFromSideAndMetadata(1, 0);
	TileUvT16 uv;
	if (!tileUvT16(ConnectedTextures::peekTerrainTextureId(), texture, uv))
		return false;
	const int_t ownLayers = cc.getBlockMetadata(x, y, z) & 7;
	const int_t h = (ownLayers + 1) * 2;
	const auto idAt = [&](int_t ax, int_t ay, int_t az) { return greedyIdAt(cc, view, x0, y0, z0, ax, ay, az); };
	const bool lighting = dsiGetLighting();
	static const unsigned char kShade[6] = {127, 255, 204, 204, 153, 153};
	Tessellator &t = Tessellator::instance;
	if (!skipTop)
	{
		t.setBrightness(lighting ? snow->getMixedBrightnessForBlock(&cc, x, y, z) & 0x00FFFFFF : 0x00F000F0);
		t.setColorOpaque(255, 255, 255);
		if (!t.addAxisAlignedFaceSixteenthsDsi(1, x * 16, y * 16 + h - 16, z * 16, 16, 16, uv.u0, uv.u1, uv.v0, uv.v1))
			return false;
	}
	const std::int32_t sideV0 = uv.v1 - ((uv.v1 - uv.v0) * h) / 16;
	for (int_t face = 0; face < 6; ++face)
	{
		if (face == 1)
			continue;
		const int_t nx = x + (face == 4 ? -1 : (face == 5 ? 1 : 0));
		const int_t ny = y + (face == 0 ? -1 : 0);
		const int_t nz = z + (face == 2 ? -1 : (face == 3 ? 1 : 0));
		const int_t n = idAt(nx, ny, nz);
		if (n == kNotResident || isOpaqueBlockId(n))
			continue;
		if (face != 0 && n == snow->blockID && (cc.getBlockMetadata(nx, ny, nz) & 7) >= ownLayers)
			continue;
		t.setBrightness(lighting ? snow->getMixedBrightnessForBlock(&cc, nx, ny, nz) & 0x00FFFFFF : 0x00F000F0);
		t.setColorOpaque(kShade[face], kShade[face], kShade[face]);
		if (face == 0)
			t.addAxisAlignedFaceSixteenthsDsi(0, x * 16, y * 16, z * 16, 16, 16, uv.u0, uv.u1, uv.v0, uv.v1);
		else
			t.addAxisAlignedFaceSixteenthsDsi(face, x * 16, y * 16, z * 16, 16, h, uv.u0, uv.u1, sideV0, uv.v1);
	}
	return true;
}

// Snow cells the per-block pass handed over (dsi_note_snow_top()), for the
// section it last noted them in: the merge then visits only those instead of
// all 4096 cells. One section at a time (another build stepping in between
// shows as a different origin and the merge scans instead).
namespace
{
std::uint16_t g_snowRows[16][16]; // [ly][lz] bit lx
int g_snowOrigin[3] = {0x7fffffff, 0, 0};
bool g_snowRowsValid = false;
}

void dsi_note_snow_top(int x0, int y0, int z0, int lx, int ly, int lz, bool first)
{
	if (first || g_snowOrigin[0] != x0 || g_snowOrigin[1] != y0 || g_snowOrigin[2] != z0)
	{
		if (!first)
		{
			g_snowRowsValid = false; // a note for another section: give up on the list
			g_snowOrigin[0] = 0x7fffffff;
			return;
		}
		std::memset(g_snowRows, 0, sizeof(g_snowRows));
		g_snowOrigin[0] = x0; g_snowOrigin[1] = y0; g_snowOrigin[2] = z0;
		g_snowRowsValid = true;
	}
	g_snowRows[ly & 15][lz & 15] |= (std::uint16_t)(1u << (lx & 15));
}

bool dsi_greedy_mesh_snow(ChunkCache &cc, int x0, int y0, int z0, const DsiGreedySectionView *view,
	int layerBegin, int layerEnd)
{
	const bool useRows = g_snowRowsValid && g_snowOrigin[0] == x0 && g_snowOrigin[1] == y0 && g_snowOrigin[2] == z0;
	// The noted rows stay for the remaining layers of this section (the merge
	// goes a few layers a step); given up once the last layer is done.
	if (layerEnd >= 16)
	{
		g_snowRowsValid = false;
		g_snowOrigin[0] = 0x7fffffff;
	}
	if (layerBegin < 0)
		layerBegin = 0;
	if (layerEnd > 16)
		layerEnd = 16;
	// dsi_fast_snow_layer()'s conditions: where it ran, it left the top here.
	if (Block::snow == nullptr)
		return false;
	Block *snow = Block::snow;
	const int atlas = ConnectedTextures::peekTerrainTextureId();
	const int_t texture = snow->getBlockTextureFromSideAndMetadata(1, 0);
	TileUvT16 uv;
	if (!tileUvT16(atlas, texture, uv))
		return false;
	const bool tiled = DSI_GREEDY_TILED_TEXTURES && atlas > 0 && dsiEnsureTerrainTile(atlas, (int)texture);
	// Without its repeating tile the merge stretches the atlas tile, as the
	// greedy pass does, and so stops at the same 2 x 2.
	const int_t maxMerge = tiled ? 16 : DSI_GREEDY_MAX_MERGE;
	const bool lighting = dsiGetLighting();
	const int_t snowId = snow->blockID;
	bool drew = false;
	for (int_t ly = layerBegin; ly < layerEnd; ++ly)
	{
		// Merge key per cell: layer count (the top's height) and brightness.
		std::int32_t key[256];
		std::uint32_t validRows[16];
		bool any = false;
		for (int_t lz = 0; lz < 16; ++lz)
		{
			std::uint32_t valid = 0;
			std::uint32_t candidates = useRows ? g_snowRows[ly][lz] : 0xFFFFu;
			for (; candidates != 0; candidates &= candidates - 1u)
			{
				const int_t lx = __builtin_ctz(candidates);
				const int_t x = x0 + lx, y = y0 + ly, z = z0 + lz;
				if (greedyIdAt(cc, view, x0, y0, z0, x, y, z) != snowId || !cc.hasResidentChunkAtBlock(x, z))
					continue;
				const int_t layers = cc.getBlockMetadata(x, y, z) & 7;
				const int_t light = lighting ? snow->getMixedBrightnessForBlock(&cc, x, y, z) & 0x00FFFFFF : 0x00F000F0;
				key[lz * 16 + lx] = (std::int32_t)((layers << 24) | light);
				valid |= 1u << lx;
			}
			validRows[lz] = valid;
			any |= valid != 0;
		}
		if (!any)
			continue;
		std::uint32_t usedRows[16] = {};
		for (int_t v = 0; v < 16; ++v)
		{
			for (std::uint32_t open = validRows[v] & ~usedRows[v]; open != 0;)
			{
				const int_t u = __builtin_ctz(open);
				const int_t first = v * 16 + u;
				int_t width = 1;
				while (width < maxMerge && u + width < 16 &&
					((validRows[v] & ~usedRows[v]) >> (u + width) & 1u) != 0 && key[first + width] == key[first])
					++width;
				int_t height = 1;
				while (height < maxMerge && v + height < 16)
				{
					bool rowMatches = true;
					for (int_t du = 0; du < width && rowMatches; ++du)
						rowMatches = ((validRows[v + height] & ~usedRows[v + height]) >> (u + du) & 1u) != 0 &&
							key[(v + height) * 16 + u + du] == key[first];
					if (!rowMatches)
						break;
					++height;
				}
				const std::uint32_t runBits = ((1u << width) - 1u) << u;
				for (int_t dv = 0; dv < height; ++dv)
					usedRows[v + dv] |= runBits;
				open = validRows[v] & ~usedRows[v] & ~((2u << u) - 1u);

				Tessellator &t = Tessellator::instance;
				t.setBrightness(key[first] & 0x00FFFFFF);
				t.setColorOpaque(255, 255, 255);
				const int_t h = (((key[first] >> 24) & 7) + 1) * 2;
				const int_t x = x0 + u, y = y0 + ly, z = z0 + v;
				bool ok = false;
				if (tiled && (width > 1 || height > 1))
					ok = t.addAxisAlignedFaceTiledSixteenthsDsi(1, x * 16, y * 16 + h - 16, z * 16,
						width * 16, height * 16, texture);
				else if (!tiled)
					ok = t.addAxisAlignedFaceSixteenthsDsi(1, x * 16, y * 16 + h - 16, z * 16,
						width * 16, height * 16, uv.u0, uv.u1, uv.v0, uv.v1);
				for (int_t dv = 0; dv < height && !ok; ++dv)
					for (int_t du = 0; du < width; ++du)
						t.addAxisAlignedFaceSixteenthsDsi(1, (x + du) * 16, y * 16 + h - 16, (z + dv) * 16, 16, 16,
							uv.u0, uv.u1, uv.v0, uv.v1);
				drew = true;
			}
		}
	}
	return drew;
}

void dsi_set_greedy_max_merge_override(int maxMergeOrNonPositiveForDefault)
{
	g_dsiGreedyMaxMergeOverride = maxMergeOrNonPositiveForDefault;
}

bool dsi_is_greedy_cube(Block *block)
{
	if (block == nullptr || block->blockID < 0 || block->blockID >= Block::BLOCK_REGISTRY_SIZE)
		return false;

	// Leaves (handled below): ported from upstream OptiCraft Heritage Edition's PS2 fix
	// (ps2_is_greedy_cube) -- in Fast graphics BlockLeaves::isOpaqueCube()
	// returns true (== !graphicsLevel) and already culls leaf-to-leaf faces
	// the same as any other opaque cube, so it is safe to let Fast leaves
	// through the same conservative greedy path as terrain: fewer quads and
	// faster rebuilds for dense canopies. DsiEarlyInit's GameDefaults.cpp
	// already defaults DSi to Fast graphics (fancyGraphics = false) for
	// exactly this culling behaviour, so this applies on every DSi world
	// unless the player explicitly switches to Fancy. Fancy leaves
	// (isOpaqueCube() false, translucent) still fall through to RenderBlocks
	// below, unmerged, same as before.
	if (Block::isBlockContainer[block->blockID])
		return false;

	// Grass: the most common exposed face in the game (every surface
	// column's top), and until now always left to RenderBlocks' per-block
	// float path. It only needs that path for the looks Fast graphics does
	// not draw: Fancy graphics (RenderBlocks::fancyGrass) adds a tinted side
	// overlay quad (atlas tile 38) and Better Grass swaps side textures per
	// neighbour, neither of which one FaceKey per merged run can represent.
	// In Fast graphics with Better Grass off -- this platform's defaults --
	// grass is a plain cube: an untinted side texture (3, or 68 under snow,
	// both resolved by getBlockTexture() in makeFaceKey()), a dirt bottom, and
	// a top tinted by its biome colour, which is constant across a biome with
	// Smooth Biomes off (also this platform's default) and so merges like any
	// other face. makeFaceKey() applies that tint to the top face only.
	if (block == static_cast<Block *>(Block::grass))
	{
		if (RenderBlocks::fancyGrass || Config::isBetterGrass())
			return false;
		return dsiGetBlockRenderInfo(block->blockID).simpleOpaqueCube;
	}

	if (block == static_cast<Block *>(Block::leaves))
		return block->isOpaqueCube();

	return dsiGetBlockRenderInfo(block->blockID).simpleOpaqueCube;
}

bool dsi_greedy_prepare_section(ChunkCache &cc, int sectionX, int sectionY, int sectionZ, bool restart)
{
	// The slab that holds the section (ready or half filled), else the one
	// acquireSlab() would give up.
	SectionSlab *target = nullptr;
	SectionSlab *victim = &g_slabs[0];
	for (SectionSlab &slab : g_slabs)
	{
		if ((slab.valid || g_fillOwner == &slab) && slab.ox == sectionX && slab.oy == sectionY && slab.oz == sectionZ)
		{
			target = &slab;
			break;
		}
		if (!slab.valid || slab.lastUse < victim->lastUse)
			victim = &slab;
	}
	if (target == nullptr)
	{
		target = victim;
		restart = true;
	}
	target->lastUse = ++g_slabClock;
	return fillSlabPart(*target, cc, sectionX, sectionY, sectionZ, restart);
}

bool dsi_greedy_section_view(int sectionX, int sectionY, int sectionZ, DsiGreedySectionView &out)
{
	for (const SectionSlab &slab : g_slabs)
	{
		if (slab.valid && slab.ox == sectionX && slab.oy == sectionY && slab.oz == sectionZ)
		{
			out.ids = slab.ids;
			out.greedy = slab.greedy;
			out.cellFlags = slab.cellFlags;
			out.rowDrawable = slab.rowDrawable;
			out.rowSimpleOpaque = slab.rowSimpleOpaque;
			return true;
		}
	}
	return false;
}

// A slice whose preparation stopped part-way (dsi_greedy_mesh_face()).
struct DsiGreedyResume
{
	bool active = false;
	std::uint32_t serial = 0;
	int face = 0, x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
	int stage = 0;  // 0 keys, 1 smooth corners, 2 done
	int nextV = 0;
	std::uint16_t rows[16];
	std::uint32_t validRows[16];
	std::uint32_t faceRows[16];
	std::uint32_t smoothRows[16]; // faces written on their own (gradient)
};
// In DTCM (as is the face mask below): rewritten on every slice of every
// face, they led the mesher's static data-cache misses in an emulated build
// (with the ARM946E-S's 4 KB D-cache), and DTCM never misses.
PLATFORM_FAST_RODATA static DsiGreedyResume g_greedyResume;
static SmoothCorners g_greedySmoothCorners[16 * 16];
std::uint32_t g_dsiGreedyBuildSerial = 0;
bool g_dsiGreedyPaused = false;

// dsiEnsureTerrainTile() for the runs of the greedy pass, remembering the
// tiles it said yes to until the tile cache moves to a new epoch or atlas
// (a ready tile stays ready until then): one bit test per run instead of the
// atlas lookup and its checks.
static bool greedyTileReady(int atlas, int tile)
{
	static int s_atlas = 0;
	static std::uint16_t s_epoch = 0;
	static std::uint32_t s_ready[8];
	const std::uint16_t epoch = dsiTerrainTileEpoch();
	if (atlas != s_atlas || epoch != s_epoch)
	{
		s_atlas = atlas;
		s_epoch = epoch;
		for (std::uint32_t &w : s_ready)
			w = 0;
	}
	if (tile < 0 || tile > 255)
		return dsiEnsureTerrainTile(atlas, tile);
	if ((s_ready[tile >> 5] >> (tile & 31)) & 1u)
		return true;
	if (!dsiEnsureTerrainTile(atlas, tile))
		return false;
	s_ready[tile >> 5] |= 1u << (tile & 31);
	return true;
}

PLATFORM_NTR_HOT_CODE bool dsi_greedy_mesh_face(ChunkCache &cc, int face,
	                      int x0, int y0, int z0,
	                      int x1, int y1, int z1)
{
	if (face < 0 || face >= DSI_GREEDY_FACE_COUNT)
		return false;

	const int_t sliceCount = face <= 1 ? y1 - y0 : (face <= 3 ? z1 - z0 : x1 - x0);
	const int_t uCount = face <= 3 ? x1 - x0 : z1 - z0;
	const int_t vCount = face <= 1 ? z1 - z0 : y1 - y0;
	if (sliceCount <= 0 || sliceCount > 16 || uCount <= 0 || uCount > 16 ||
	    vCount <= 0 || vCount > 16)
		return false;

	// static, not a local: ~4 KB that sat on the ARM9's 16 KB DTCM stack on
	// top of the caller's ChunkCache (~4.4 KB), on the deepest call chain in
	// the game -- see ConnectedTextures::peekTerrainTextureId() for what
	// overflowing that stack corrupted. Safe because this is never re-entered:
	// it only runs from WorldRendererDsi's build step on the main thread, and
	// nothing it calls builds a mesh. A slice only reads the entries it wrote
	// itself (validRows below), so no state carries over between calls.
	PLATFORM_FAST_RODATA static FaceKey mask[16 * 16];
	bool emittedAny = false;

	// The section's origin (sections are 16-aligned) and whether this call is
	// the first of a build: face 0, first slice of its axis.
	const int_t sectionX = (x0 >> 4) << 4;
	const int_t sectionY = (y0 >> 4) << 4;
	const int_t sectionZ = (z0 >> 4) << 4;
	const bool startsBuild = face == 0 && y0 == sectionY;
	const SectionSlab &slab = acquireSlab(cc, sectionX, sectionY, sectionZ, startsBuild);
#if PLATFORM_FAST_CHUNK_BLOCK_READS
	resolveFaceSections(cc, sectionX, sectionY, sectionZ);
#endif
	g_dsiGreedySmooth = Minecraft::isAmbientOcclusionEnabled();
	g_dsiGreedyLighting = dsiGetLighting();
#ifdef DSI_BENCH_FORCE_SMOOTH
	g_dsiGreedySmooth = true; // emulator bench only
#endif
	if (g_dsiGreedySmooth && startsBuild)
		g_smoothLight.valid = false; // a restarted build re-reads the light
	const int_t configuredMerge = g_dsiGreedyMaxMergeOverride > 0 ? g_dsiGreedyMaxMergeOverride : DSI_GREEDY_MAX_MERGE;
	const int_t maxMerge = configuredMerge < 1 ? 1 :
	                       (configuredMerge > 16 ? 16 : configuredMerge);
	// A tile with its own repeating texture can merge much further: the
	// texture repeats per block instead of stretching, so the only limit left
	// is the section face itself (see DSI_GREEDY_TILED_TEXTURES).
	const int_t tiledMerge = DSI_GREEDY_MAX_MERGE_TILED < 1 ? 1 :
	                         (DSI_GREEDY_MAX_MERGE_TILED > 16 ? 16 : DSI_GREEDY_MAX_MERGE_TILED);
	const int atlasTextureId = DSI_GREEDY_TILED_TEXTURES ? ConnectedTextures::peekTerrainTextureId() : 0;

	// Local (section-relative) origin of this call's u/v/slice ranges, to read
	// the slab's exposed-face rows.
	const int_t sliceBase = face <= 1 ? y0 - sectionY : (face <= 3 ? z0 - sectionZ : x0 - sectionX);
	const int_t uBase = face <= 3 ? x0 - sectionX : z0 - sectionZ;
	const int_t vBase = face <= 1 ? z0 - sectionZ : y0 - sectionY;
	const std::uint32_t uWindow = (uCount >= 16 ? 0xFFFFu : ((1u << uCount) - 1u)) << uBase;

	// A slice that runs out of the step's time while its keys and smooth
	// corners are worked out (the costly part: a full 16x16 plane of
	// smooth-lit faces is 4-5 ms) stops after the row it is on and goes on from
	// the next row on the next call of the same build -- nothing is emitted
	// before that part is complete, so a slice that cannot be resumed (another
	// section's build ran in between) is simply started again. The mesh is the
	// same: the smooth faces left out of the merge are emitted, in the order
	// they were found, right before the merged runs, as they were.
	// One-slice calls only (DSI_GREEDY_SLICES_PER_STEP 1, see WorldRendererDsi).
	g_dsiGreedyPaused = false;
	const bool resumable = sliceCount == 1;
	for (int_t slice = 0; slice < sliceCount; ++slice)
	{
		const int_t localSlice = sliceBase + slice;
		DsiGreedyResume &st = g_greedyResume;
		const bool resuming = resumable && st.active && st.serial == g_dsiGreedyBuildSerial &&
			st.face == face && st.x0 == x0 && st.y0 == y0 && st.z0 == z0 &&
			st.x1 == x1 && st.y1 == y1 && st.z1 == z1;
		if (!resuming)
		{
			st.active = false;
			if (((slab.sliceAny[face] >> localSlice) & 1u) == 0u)
				continue; // no exposed face anywhere in this slice
			std::uint32_t anyRow = 0;
			for (int_t v = 0; v < vCount; ++v)
			{
				const int_t localV = vBase + v;
				std::uint32_t bits;
				if (face <= 1)
					bits = slab.exposed[face][localSlice][localV];
				else if (face <= 3)
					bits = slab.exposed[face][localV][localSlice];
				else
					bits = slab.exposed[face][localSlice][localV];
				bits &= uWindow;
				st.rows[v] = static_cast<std::uint16_t>(bits >> uBase);
				anyRow |= bits;
			}
			if (anyRow == 0)
			{
				continue; // nothing in this slice can make a face
			}
			for (int_t v = 0; v < 16; ++v)
			{
				st.validRows[v] = 0;
				st.smoothRows[v] = 0;
			}
			st.stage = 0;
			st.nextV = 0;
		}
		std::uint16_t *const rows = st.rows;
		std::uint32_t *const validRows = st.validRows;
		std::uint32_t *const faceRows = st.faceRows;
		// Whether this call is out of time, checked after each row while there
		// is more of the slice's preparation left: the state is kept for the
		// next call of the same build.
		// Faces worked on since the clock was last read: it is read once
		// some 32 have been (~0.1 ms with Smooth Lighting), not after every
		// row -- reading it was 8% of this function.
		int_t cellsSinceClock = 0;
		auto pauseHere = [&](int_t stage, int_t nextV) -> bool
		{
			if (!resumable || cellsSinceClock < 32)
				return false;
			cellsSinceClock = 0;
			// A batch of emitted quads goes to its GX records now, so the
			// deadline below counts that work too.
			Tessellator::instance.drainFastToTarget(Tessellator::kDsiFastCompileBatchVertices);
			const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
#ifdef DSI_BENCH_GREEDY_PAUSE_TEST
			static unsigned s_pauseTick = 0; // emulator bench only: pause on every other row
			if ((++s_pauseTick & 1u) != 0u)
#else
			if (!dsiMeshStepExpired(dsiMeshStepStartOr(nowUs), nowUs, (std::uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
#endif
				return false;
			st.active = true;
			st.serial = g_dsiGreedyBuildSerial;
			st.face = face;
			st.x0 = x0; st.y0 = y0; st.z0 = z0;
			st.x1 = x1; st.y1 = y1; st.z1 = z1;
			st.stage = stage;
			st.nextV = nextV;
			g_dsiGreedyPaused = true;
			return true;
		};

		// Which cells of this slice hold a face (validRows: makeFaceKey() gave
		// a valid key) and which an emitted quad already covers (usedRows), as
		// bit rows. The merge walks the set bits in the order the cell scan
		// did (v, then u ascending) and reads mask[] only where validRows has
		// the bit, so mask[] needs no clearing: this used to clear and scan
		// all 256 cells of every non-empty slice -- the hottest lines of
		// this function in an ARM-emulated profile.
		std::uint32_t usedRows[16];
		for (int_t v = 0; v < 16; ++v)
			usedRows[v] = 0;
		if (st.stage == 0)
		{
			for (int_t v = st.nextV; v < vCount; ++v)
			{
				std::uint32_t bits = rows[v];
				while (bits != 0)
				{
					const int_t u = __builtin_ctz(bits);
					bits &= bits - 1u;
					int_t x, y, z;
					faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
					mask[v * 16 + u] = makeFaceKey(cc, slab, face, x, y, z);
					if (mask[v * 16 + u].valid)
						validRows[v] |= 1u << u;
					++cellsSinceClock;
				}
				if (v + 1 < vCount && pauseHere(0, v + 1))
					return emittedAny;
			}
			// Every visible face of the slice, before the smooth pass below takes
			// its own out of validRows: the seam overlap looks at these, so a
			// merged run still overlaps towards a neighbour written on its own
			// and the other way round (the gaps were back wherever the two met).
			for (int_t v = 0; v < 16; ++v)
				faceRows[v] = v < vCount ? validRows[v] : 0u;
			st.stage = 1;
			st.nextV = 0;
			if (g_dsiGreedySmooth && cellsSinceClock > 0 && pauseHere(1, 0))
				return emittedAny;
		}
		// Is cell (uu, vv) a visible top face of the given seam group?
		auto seamNeighbourAt = [&](int_t seamGroup, int_t uu, int_t vv) -> bool
		{
			if (uu >= 0 && uu < uCount && vv >= 0 && vv < vCount)
			{
				return (faceRows[vv] >> uu & 1u) != 0u &&
					seamGroupOfTile(mask[vv * 16 + uu].texture, face) == seamGroup;
			}
			int_t nx, ny, nz;
			faceCellCoordinates(face, slice, uu, vv, x0, y0, z0, nx, ny, nz);
			if (!cc.hasResidentChunkAtBlock(nx, nz))
				return false;
			const int_t id = cc.getBlockId(nx, ny, nz);
			return seamGroupOfBlock(id, face) == seamGroup &&
				!isOpaque(cc, nx, face == 1 ? ny + 1 : ny - 1, nz);
		};
		if (g_dsiGreedySmooth && st.stage == 1)
		{
			const int_t leavesId = Block::leaves != nullptr ? static_cast<Block *>(Block::leaves)->blockID : -1;
			// Smooth Lighting on: every face gets its corners. A flat one takes
			// their common light and shade and stays in the merge; one with a
			// gradient leaves it (validRows) and is written on its own, before
			// the merged runs.
			for (int_t v = st.nextV; v < vCount; ++v)
			{
				for (std::uint32_t bits = validRows[v]; bits != 0;)
				{
					const int_t u = __builtin_ctz(bits);
					bits &= bits - 1u;
					int_t x, y, z;
					faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
					FaceKey &key = mask[v * 16 + u];
					cellsSinceClock += 3; // corners cost ~3 keys
					SmoothCorners sc;
					const bool flat = computeSmoothCorners(cc, slab, face, x, y, z, sc);
					if (!flat && leavesId > 0 && cc.getBlockId(x, y, z) == leavesId)
					{
						// Leaves: one light for the face, the brightest of its
						// corners, and no shade gradient, so a crown merges
						// like any face instead of one quad a leaf face (with
						// smooth lighting on, trees went past the polygon limit
						// and vanished; the leaf texture hides the gradient).
						int_t sky = 0, blk = 0;
						for (int_t c = 0; c < 4; ++c)
						{
							const int_t sl = (sc.light[c] >> 16) & 0xFF, bl = sc.light[c] & 0xFF;
							if (sl > sky)
								sky = sl;
							if (bl > blk)
								blk = bl;
						}
						key.brightness = sky << 16 | blk;
						continue;
					}
					if (flat)
					{
						key.brightness = sc.light[0];
						if (sc.shade[0] == 256)
							continue; // open face: nothing to shade
						key.red = static_cast<unsigned char>((key.red * sc.shade[0]) >> 8);
						key.green = static_cast<unsigned char>((key.green * sc.shade[0]) >> 8);
						key.blue = static_cast<unsigned char>((key.blue * sc.shade[0]) >> 8);
					}
					else if (sc.light[1] == sc.light[0] && sc.light[2] == sc.light[0] && sc.light[3] == sc.light[0])
					{
						// One light, a shade gradient: stays in the merge with its
						// corner code (see aoCodeOf()).
						unsigned code = 0;
						for (int_t c = 0; c < 4; ++c)
							code |= aoLevelOfShade(sc.shade[c]) << (c * 2);
						key.brightness = (sc.light[0] & 0x00FFFFFF) | static_cast<int_t>(code << 24);
					}
					else
					{
						validRows[v] &= ~(1u << u);
						st.smoothRows[v] |= 1u << u;
						g_greedySmoothCorners[v * 16 + u] = sc;
					}
				}
				if (v + 1 < vCount && pauseHere(1, v + 1))
					return emittedAny;
			}
		}
		// The slice's preparation is complete: what follows runs in one go.
		st.active = false;
		st.stage = 2;
		if (g_dsiGreedySmooth)
		{
			for (int_t v = 0; v < vCount; ++v)
			{
				for (std::uint32_t bits = st.smoothRows[v]; bits != 0;)
				{
					const int_t u = __builtin_ctz(bits);
					bits &= bits - 1u;
					int_t x, y, z;
					faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
					const FaceKey &key = mask[v * 16 + u];
					int_t overlap[4] = {0, 0, 0, 0};
					const int_t seamGroup = face <= 1 ? seamGroupOfTile(key.texture, face) : 0;
					if (seamGroup != 0)
					{
						// +u/+v edges only: see the merged-run case below.
						overlap[1] = seamNeighbourAt(seamGroup, u + 1, v) ? 1 : 0;
						overlap[3] = seamNeighbourAt(seamGroup, u, v + 1) ? 1 : 0;
					}
					emitSmoothQuad(face, key, g_greedySmoothCorners[v * 16 + u], x, y, z,
						seamGroup != 0 ? overlap : nullptr);
					emittedAny = true;
				}
			}
		}
		auto openCell = [&](int_t uu, int_t vv) -> bool
		{
			return ((validRows[vv] & ~usedRows[vv]) >> uu & 1u) != 0u;
		};

		for (int_t v = 0; v < vCount; ++v)
		{
			for (std::uint32_t open = validRows[v] & ~usedRows[v]; open != 0;)
			{
				const int_t u = __builtin_ctz(open);
				const int_t first = v * 16 + u;

				const bool tiled = atlasTextureId > 0 && tiledMerge > maxMerge &&
					greedyTileReady(atlasTextureId, (int)mask[first].texture);
				const int_t runMerge = tiled ? tiledMerge : maxMerge;

				const unsigned aoCode = aoCodeOf(mask[first]);
				const int_t runMergeU = aoMergesAlongU(aoCode) ? runMerge : 1;
				const int_t runMergeV = aoMergesAlongV(aoCode) ? runMerge : 1;
				int_t width = 1;
				while (width < runMergeU && u + width < uCount)
				{
					if (!openCell(u + width, v) || !sameKey(mask[first], mask[first + width]))
						break;
					++width;
				}

				int_t height = 1;
				while (height < runMergeV && v + height < vCount)
				{
					bool rowMatches = true;
					for (int_t du = 0; du < width; ++du)
					{
						if (!openCell(u + du, v + height) ||
							!sameKey(mask[first], mask[(v + height) * 16 + u + du]))
						{
							rowMatches = false;
							break;
						}
					}
					if (!rowMatches)
						break;
					++height;
				}

				const std::uint32_t runBits = ((1u << width) - 1u) << u;
				for (int_t dv = 0; dv < height; ++dv)
					usedRows[v + dv] |= runBits;
				// The cells after this run in row v, as the scan would reach them.
				open = validRows[v] & ~usedRows[v] & ~((2u << u) - 1u);

				int_t x, y, z;
				faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
				// Seam overlap, on request: grass top faces only (atlas tile 0),
				// pushed out only on an edge where the next cell over is also
				// a visible grass top -- inside this slice's mask, or read
				// from the chunk cache across the section border.
				int_t edgeOverlap[4] = {0, 0, 0, 0};
				// Only the top faces of grass, mycelium and end stone take the
				// overlap, towards a visible top face of one of those beside
				// them (hardware report: on leaves and the like it is seen as
				// the face sticking out, and their seams are not noticeable).
				// Merged runs of any of them -- tiled or not -- have the T-
				// junctions the overlap hides.
				const int_t seamGroup = face <= 1 ? seamGroupOfTile(mask[first].texture, face) : 0;
				const bool grassTop = seamGroup != 0;
				if (grassTop)
				{
					auto grassTopAt = [&](int_t uu, int_t vv) -> bool
					{
						return seamNeighbourAt(seamGroup, uu, vv);
					};
					// Pushed out over the +u and +v neighbours only: every seam
					// between two of these faces is still covered (by the face
					// on its -u/-v side), but by one sixteenth instead of the
					// two that overlapping from both sides made -- half the
					// visible stretch (user request, log 55ef4fc6: with smooth
					// lighting most faces are single and it showed on each
					// block). One sixteenth is the vertex format's step.
					for (int_t dv = 0; dv < height && edgeOverlap[1] == 0; ++dv)
						if (grassTopAt(u + width, v + dv)) edgeOverlap[1] = 1;
					for (int_t du = 0; du < width && edgeOverlap[3] == 0; ++du)
						if (grassTopAt(u + du, v + height)) edgeOverlap[3] = 1;
				}
				if (aoCode != 0u)
				{
					if (!emitAoRun(face, mask[first], x, y, z, width, height, tiled, grassTop ? edgeOverlap : nullptr))
					{
						// Not taken by the integer emitters: the faces one by one.
						static const unsigned short kLevelShadeF[4] = {256, 205, 154, 102};
						SmoothCorners sc;
						for (int_t c = 0; c < 4; ++c)
						{
							sc.light[c] = mask[first].brightness & 0x00FFFFFF;
							sc.shade[c] = kLevelShadeF[(aoCode >> (c * 2)) & 3u];
						}
						for (int_t dv = 0; dv < height; ++dv)
							for (int_t du = 0; du < width; ++du)
							{
								int_t cx, cy, cz;
								faceCellCoordinates(face, slice, u + du, v + dv, x0, y0, z0, cx, cy, cz);
								emitSmoothQuad(face, mask[first], sc, cx, cy, cz);
							}
					}
				}
				else
					emitQuad(face, mask[first], x, y, z, width, height, tiled, grassTop ? edgeOverlap : nullptr);
				emittedAny = true;
			}
		}
	}

	return emittedAny;
}

#endif // DSI_PLATFORM
