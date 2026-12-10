#pragma once

#include <cstddef>
#include <vector>
#include "IBlockAccess.h"
#include "java/Type.h"
#include "platform/PlatformTuning.h"
#include "WorldHeight.h"

class World;
class Chunk;
class TileEntity;
class Material;
class ExtendedBlockStorage;
class WorldChunkManager;
class BiomeGenBase;
class EnumSkyBlock;

// net.minecraft.src.ChunkCache
//
// final: nothing derives from it, and it lets the compiler resolve this
// class's own this->getBlockId()/getBlockMetadata() calls (brightness,
// opacity, material lookups -- the mesh builder's hottest path) directly
// instead of through the vtable, and inline them within ChunkCache.cpp.
class ChunkCache final : public IBlockAccess
{
public:
	ChunkCache(World *world, int_t i, int_t j, int_t k, int_t l, int_t i1, int_t j1);
	~ChunkCache();
#if PLATFORM_FAST_CHUNK_BLOCK_READS
	// The storage section holding cell (x, y, z), or nullptr when the fast
	// bases are not resolved, y is outside the world, the cell's chunk is not
	// in the cache or it has no section there (callers then take the normal
	// accessors). For the DSi mesher's per-face light read.
	const ExtendedBlockStorage *dsiFastSectionAt(int_t x, int_t y, int_t z) const;
#endif

	int_t getBlockId(int_t i, int_t j, int_t k) override;
	bool hasResidentChunkAtBlock(int_t i, int_t k) const;
#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || PLATFORM_DSI
	const ExtendedBlockStorage *getResidentBlockStorageAt(int_t i, int_t j, int_t k) const;
#endif
	TileEntity *getBlockTileEntity(int_t i, int_t j, int_t k) override;
	int_t getLightBrightnessForSkyBlocks(int_t i, int_t j, int_t k, int_t minimumBlockLight) override;
	int_t getSkyBlockTypeBrightness(EnumSkyBlock *type, int_t i, int_t j, int_t k);
	int_t getSpecialBlockBrightness(EnumSkyBlock *type, int_t i, int_t j, int_t k);

	float getBrightness(int_t i, int_t j, int_t k, int_t l) override;
	float getLightBrightness(int_t i, int_t j, int_t k) override;
	int_t getLightValue(int_t i, int_t j, int_t k);
	int_t getLightValueExt(int_t i, int_t j, int_t k, bool flag);

	int_t getBlockMetadata(int_t i, int_t j, int_t k) override;
	Material *getBlockMaterial(int_t i, int_t j, int_t k) override;
	WorldChunkManager *getWorldChunkManager() override;

	bool isBlockOpaqueCube(int_t i, int_t j, int_t k) override;
	bool isBlockNormalCube(int_t i, int_t j, int_t k) override;
	bool isAirBlock(int_t i, int_t j, int_t k) override;
	BiomeGenBase *getBiomeGenForCoords(int_t i, int_t k) override;
	int_t getHeight() override;
	bool func_48452_a() override;

private:
	// Flat [x * chunkArrayDepth + z], not a vector of vectors.
	//
	// A ChunkCache is constructed on every chunk-mesh build step and on every
	// pathfind, and the old std::vector<std::vector<Chunk*>> cost four heap
	// allocations each time (the outer vector, the temporary inner one, and its
	// copies) on a 32MB heap that is already fragmentation-sensitive. Worse,
	// getBlockId is the hottest accessor in the port -- a section build issues
	// roughly 25k of them, since RenderBlocks probes six neighbours per block --
	// and every one of those paid a double indirection plus two bounds
	// computations to reach the pointer.
	//
	// The mesh case is 3x3 and the pathfinder's is at most 6x6, so an inline
	// array covers every real caller with no allocation at all. chunkHeap is a
	// correctness fallback only: it is used if some future caller asks for a
	// span wider than kInlineDim, and chunkArray always points at whichever
	// storage is live.
#if PLATFORM_DSI
	// Six, not eight: this object lives on the 16 KB DTCM stack (every section
	// mesh build and every pathfind), and with the fast section bases it was
	// 4.5 KB at eight (64 cells x 16 section pointers) although a mesh build
	// uses 3x3 cells and the common pathfind 5x5. Six is 2.4 KB; a wider span
	// takes the heap fallback below and stays correct. Log ed893918 had a stack
	// overflow into DTCM.
	static const int_t kInlineDim = 6;
#else
	static const int_t kInlineDim = 8;
#endif

#if PLATFORM_FAST_CHUNK_BLOCK_READS
	// Raw array bases of the resident chunks, one entry per chunkArray cell,
	// resolved once by the constructor so the accessors below can index them
	// without the Chunk vtable. See PLATFORM_FAST_CHUNK_BLOCK_READS.
	//
	// A base is null whenever the corresponding chunk is absent, an EmptyChunk
	// or not fully sized, which is precisely the set of chunks whose virtual
	// accessors already returned 0. chunkArray keeps the Chunk pointers
	// untouched, so isBlockOpaqueCube's missing-chunk rule is unaffected.
	//
	// resolveFastBases() reports false for a span wider than the inline array
	// (nothing in the game asks for one, but ChunkCache stays correct if
	// something ever does); the accessors then take the original virtual path.
	//
	// Lifetime: these alias storage a Chunk owns, so they are valid exactly as
	// long as the Chunk pointers in chunkArray already had to be -- a ChunkCache
	// is a short-lived local and chunks are only unloaded from the world tick.
	// The arrays themselves are allocated once at chunk construction and never
	// resized, so a block write cannot move them.
	bool resolveFastBases();

	bool fastBasesValid;
	// One cached section pointer per resident chunk/vertical section. This keeps
	// the low-console hot path allocation-free without retaining the obsolete
	// Beta 1.7.3 32 KB contiguous chunk layout.
	const ExtendedBlockStorage *sectionBase[kInlineDim * kInlineDim * 16];
#endif

	int_t chunkX;
	int_t chunkZ;
	int_t chunkArrayWidth;
	int_t chunkArrayDepth;
	size_t chunkCellCount;
	Chunk *chunkInline[kInlineDim * kInlineDim];
	std::vector<Chunk *> chunkHeap;
	// Inline, not out of line in ChunkCache.cpp: every block accessor calls
	// it, and without LTO (see Makefile.game) nothing could inline it there.
	size_t cellIndex(int_t localX, int_t localZ) const
	{
		return static_cast<size_t>(localX) * static_cast<size_t>(chunkArrayDepth)
			+ static_cast<size_t>(localZ);
	}

	Chunk **chunkArray;
	World *worldObj;
	bool levelsEmpty;

	// getBlockMetadata() is re-queried for the SAME (i, j, k) up to six times
	// in a row by RenderBlocks -- once per visible face -- for any block whose
	// getBlockTexture() looks at its own metadata to pick an orientation
	// (BlockFurnace, BlockDispenser, and similar directional blocks). A
	// ChunkCache is a short-lived, read-only snapshot for one mesh-build or
	// pathfind pass (see the class comment above), so nothing can write
	// through it between those calls; caching only the single most recent
	// lookup is enough to catch that run of same-coordinate calls without the
	// cost or risk of a real map.
	bool lastMetadataValid = false;
	int_t lastMetadataX = 0;
	int_t lastMetadataY = 0;
	int_t lastMetadataZ = 0;
	int_t lastMetadataValue = 0;

	// Shared branch logic between getSkyBlockTypeBrightness() and
	// getLightBrightnessForSkyBlocks(): both need the useNeighborBrightness
	// decision for the same (i, j, k), and the mesh-building caller needs it
	// twice per vertex (once for Sky, once for Block) without paying for
	// getBlockId() and the bounds/clamp work a second time. See
	// getLightBrightnessForSkyBlocks()'s comment in ChunkCache.cpp.
	int_t getSkyBlockTypeBrightnessForBlockId(EnumSkyBlock *type, int_t blockId, int_t i, int_t j, int_t k);
};

#if PLATFORM_FAST_CHUNK_BLOCK_READS
inline const ExtendedBlockStorage *ChunkCache::dsiFastSectionAt(int_t x, int_t y, int_t z) const
{
	if (!fastBasesValid || y < 0 || y >= WorldHeight::HEIGHT)
		return nullptr;
	const int_t localX = (x >> 4) - chunkX;
	const int_t localZ = (z >> 4) - chunkZ;
	if (localX < 0 || localX >= chunkArrayWidth || localZ < 0 || localZ >= chunkArrayDepth)
		return nullptr;
	return sectionBase[cellIndex(localX, localZ) * WorldHeight::SECTION_COUNT + (y >> 4)];
}
#endif
