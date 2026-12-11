// Chunk-local decoration (PLATFORM_CHUNK_LOCAL_DECORATION).
//
// Vanilla decorates a chunk in populate(), once its three +x/+z neighbours
// exist, because decoration is centred on the 2x2 seam (every position is
// chunk origin + 8 + rand(16)) and may spill into any of the four. On console
// that means a chunk is published and meshed bare, and its trees, ores and
// plants arrive later through setBlock on a live chunk: a lighting job and a
// remesh per block, spread over ticks, visible as trees popping in.
//
// Here the same BiomeDecorator stages that only write blocks -- ores through
// cacti, plus the biome extras -- run inside generation, against the flat
// block buffer, before the Chunk exists. Passing (blockX - 8, blockZ - 8) as
// the decoration origin lands the decorator's own +8 exactly on this chunk, so
// no generator changes; World::chunkLocalDecoration answers its reads and
// writes from the buffer and clips whatever crosses the border. Structure
// placement stays in deferred populate; cached component bounds only reserve
// tree space here. Lakes, dungeons, springs and animal groups stay deferred.
//
// Trade-off: worldgen changes. Trees on a chunk border are cut at it (the
// early Pocket Edition look), veins are clipped, and the decoration RNG no
// longer shares its stream with structures and lakes. Saved chunks are
// unaffected; chunks generated from now on decorate this way.

#include "ChunkProviderGenerate.h"

#if PLATFORM_CHUNK_LOCAL_DECORATION

#include <cstring>

#include "BiomeDecorator.h"
#include "BiomeGenBase.h"
#include "MapGenStructure.h"
#include "StructureBoundingBox.h"
#include "World.h"
#include "platform/world/ChunkLocalDecorationTarget.h"
#include "java/Arithmetic.h"
#include "platform/WorldLoadTrace.h"

void ChunkProviderGenerate::seedChunkDecoration(Random &random, int_t chunkX, int_t chunkZ) const
{
	// Same derivation populate() uses for its per-chunk stream, so decoration
	// is a function of (seed, chunk) alone.
	const long_t worldSeed = worldObj->getRandomSeed();
	random.setSeed(worldSeed);
	const long_t xMultiplier = (random.nextLong() / 2LL) * 2LL + 1LL;
	const long_t zMultiplier = (random.nextLong() / 2LL) * 2LL + 1LL;
	const ulong_t seedBits =
		static_cast<ulong_t>(static_cast<long_t>(chunkX)) * static_cast<ulong_t>(xMultiplier) +
		static_cast<ulong_t>(static_cast<long_t>(chunkZ)) * static_cast<ulong_t>(zMultiplier) ^
		static_cast<ulong_t>(worldSeed);
	random.setSeed(JavaArithmetic::longFromBits(seedBits));
}

// Resumable form of the old decorateChunkLocal(): advances the vegetation
// pass by at most stepBudget BiomeDecorator::advanceDecoration() calls per
// invocation and returns false while it is still mid-chunk, so
// advanceGenerationTask() can yield between calls instead of running a
// whole chunk's vegetation (trees, grass, ores, ...) in one tick. random,
// structureBounds and vegetationActive are the caller's per-task state,
// persisted across those retries (GenerationTask::decorateRandom etc.).
//
// The decorator is per-biome, shared state (BiomeGenBase::biomeDecorator),
// and beginDecoration() throws if it is already mid-decoration elsewhere --
// see BiomeDecorator::isDecorating(). The only other caller that can be
// using it concurrently is deferred populate's springs pass
// (ChunkProviderGeneratePopulateIncremental.cpp), which defers instead of
// calling beginDecoration() while this is active. There is no other
// concurrent caller to guard against: generation tasks run one chunk at a
// time.
bool ChunkProviderGenerate::decorateChunkLocalStep(int_t chunkX, int_t chunkZ, byte_t *blocks,
	byte_t *metadata, const byte_t biomeIds[256], Random &random,
	std::vector<StructureBoundingBox> &structureBounds, bool &vegetationActive, int_t stepBudget)
{
	if (worldObj == nullptr)
		return true;

	// The chunk's own centre column, where populate() would have read the seam
	// biome at (blockX + 16, blockZ + 16).
	BiomeGenBase *biome = BiomeGenBase::biomeList[biomeIds[8 * 16 + 8] & 0xff];
	if (biome == nullptr)
		return true;

	const int_t originX = JavaArithmetic::intSub(JavaArithmetic::intMul(chunkX, 16), 8);
	const int_t originZ = JavaArithmetic::intSub(JavaArithmetic::intMul(chunkZ, 16), 8);

	if (!vegetationActive)
	{
		// First call for this chunk: set up the buffer binding and the
		// decoration RNG/structure bounds, then open the vegetation pass.
		WorldLoadTrace::step("decorate");

		// The metadata buffer is cleared by the bind below
		// (ChunkLocalDecorationTarget::bind(): only the columns written last time).
		seedChunkDecoration(random, chunkX, chunkZ);

		structureBounds.clear();
		if (mapFeaturesEnabled)
		{
			const int_t minX = JavaArithmetic::intMul(chunkX, 16);
			const int_t minZ = JavaArithmetic::intMul(chunkZ, 16);
			const StructureBoundingBox chunkBounds(
				minX, 0, minZ, JavaArithmetic::intAdd(minX, 15),
				ChunkLocalDecorationTarget::BUFFER_HEIGHT - 1, JavaArithmetic::intAdd(minZ, 15));
			MapGenStructure *generators[3];
			const int_t count = structureGenerators(generators);
			for (int_t index = 0; index < count; ++index)
				generators[index]->appendIntersectingComponentBounds(chunkBounds, structureBounds, 1);
		}

		worldObj->beginChunkLocalDecoration(chunkX, chunkZ, blocks, metadata, &structureBounds);

		if (biome->biomeDecorator == nullptr)
		{
			// No vegetation pass to run, but extras still need the buffer
			// bound (same as the normal path below); keep the binding
			// closed even if an extras generator throws.
			try
			{
				int_t extraIndex = 0;
				while (!biome->advanceDecorationExtra(worldObj, random, originX, originZ, extraIndex))
				{
				}
			}
			catch (...)
			{
				worldObj->endChunkLocalDecoration();
				throw;
			}
			worldObj->endChunkLocalDecoration();
			return true;
		}

		biome->biomeDecorator->beginDecoration(worldObj, random, originX, originZ,
			BiomeDecorator::DecorationPass::Vegetation);
		vegetationActive = true;
	}

	// The binding (beginChunkLocalDecoration) is kept across calls while
	// vegetationActive, but suspended between them: the world must answer
	// from its own chunks for everything that runs between two slices.
	worldObj->resumeChunkLocalDecoration();
	bool decoratorDone = false;
	try
	{
		for (int_t steps = 0; steps < stepBudget; ++steps)
		{
			if (biome->biomeDecorator->advanceDecoration())
			{
				decoratorDone = true;
				break;
			}
		}
	}
	catch (...)
	{
		biome->biomeDecorator->finishDecoration();
		vegetationActive = false;
		worldObj->endChunkLocalDecoration();
		throw;
	}

	if (!decoratorDone)
	{
		worldObj->suspendChunkLocalDecoration();
		return false; // still mid-vegetation; caller retries with the same task state
	}

	biome->biomeDecorator->finishDecoration();
	vegetationActive = false;

	try
	{
		int_t extraIndex = 0;
		while (!biome->advanceDecorationExtra(worldObj, random, originX, originZ, extraIndex))
		{
		}
	}
	catch (...)
	{
		worldObj->endChunkLocalDecoration();
		throw;
	}

	worldObj->endChunkLocalDecoration();
	return true;
}

#endif // PLATFORM_CHUNK_LOCAL_DECORATION
