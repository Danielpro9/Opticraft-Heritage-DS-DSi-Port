#include "ChunkProviderGenerate.h"

#include <algorithm>

#if PLATFORM_INCREMENTAL_POPULATE

#include "BiomeDecorator.h"
#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockSand.h"
#include "MapGenMineshaft.h"
#include "MapGenStronghold.h"
#include "MapGenVillage.h"
#include "SpawnerAnimals.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "WorldGenProfile.h"
#include "WorldGenDungeons.h"
#include "WorldGenLakes.h"
#include "java/Arithmetic.h"
#include "java/System.h"
#include "platform/Profiler.h"
#include "platform/Log.h"
#include "platform/PlatformTuning.h"

namespace
{
    class InstantSandGuard
    {
    public:
        InstantSandGuard() { BlockSand::fallInstantly = true; }
        ~InstantSandGuard() { BlockSand::fallInstantly = false; }
    };
}

void ChunkProviderGenerate::beginPopulateTask(int_t i, int_t j)
{
    const long long startNs = System::nanoTime();
    PopulateTask task;
    task.active = true;
    task.chunkX = i;
    task.chunkZ = j;
    task.blockX = JavaArithmetic::intMul(i, 16);
    task.blockZ = JavaArithmetic::intMul(j, 16);
    task.biome = worldObj->getWorldChunkManager()->getBiomeGenAt(JavaArithmetic::intAdd(task.blockX, 16), JavaArithmetic::intAdd(task.blockZ, 16));

    task.random.setSeed(worldObj->getRandomSeed());
    const long_t xMultiplier = (task.random.nextLong() / 2LL) * 2LL + 1LL;
    const long_t zMultiplier = (task.random.nextLong() / 2LL) * 2LL + 1LL;
    const ulong_t seedBits = static_cast<ulong_t>(static_cast<long_t>(i)) * static_cast<ulong_t>(xMultiplier)
                           + static_cast<ulong_t>(static_cast<long_t>(j)) * static_cast<ulong_t>(zMultiplier)
                           ^ static_cast<ulong_t>(worldObj->getRandomSeed());
    task.random.setSeed(JavaArithmetic::longFromBits(seedBits));
#if defined(DSI_BETA_TERRAIN)
    // Beta 1.7.3 populates by its own climate biome at the same column.
    if (useBetaTerrain && worldObj->getWorldChunkManager()->betaClimate() != nullptr)
        task.betaBiome = static_cast<std::uint8_t>(worldObj->getWorldChunkManager()->betaClimate()->biomeAt(
            JavaArithmetic::intAdd(task.blockX, 16), JavaArithmetic::intAdd(task.blockZ, 16)));
#endif
    task.totalNs = System::nanoTime() - startNs;
    populateTask = task;
}

void ChunkProviderGenerate::finishPopulateTask()
{
    if (populateTask.decorationStarted && populateTask.biome != nullptr &&
        populateTask.biome->biomeDecorator != nullptr)
    {
        populateTask.biome->biomeDecorator->finishDecoration();
    }
#if defined(PS2_RENDER_STATS) || (defined(WII_PLATFORM) && MC_LOG_LEVEL >= 2)
    platformProfilePopulatePhase(PlatformPopulatePhase::Total, populateTask.totalNs);
#endif
    populateTask.active = false;
    populateTask.decorationStarted = false;
    populateTask.stage = PopulateStage::Done;
    populateTask.index = 0;
}

bool ChunkProviderGenerate::advancePopulateTask()
{
    if (!populateTask.active)
        return true;
#if defined(DSI_BETA_TERRAIN)
    if (useBetaTerrain)
        return advanceBetaPopulateTask();
#endif

    InstantSandGuard sandGuard;
    // Java 1.2.5 worlds: Java's sine table for ore veins and structures.
    WorldGenProfile::GenerationScope generationScope;
    PopulateTask &task = populateTask;
    Random &random = task.random;
    const int_t blockX = task.blockX;
    const int_t blockZ = task.blockZ;

    for (;;)
    {
        const long long startNs = System::nanoTime();
        PlatformPopulatePhase profilePhase = PlatformPopulatePhase::Decoration;
        bool didWork = true;
#if PLATFORM_DSI
        const int dsiRanStage = static_cast<int>(task.stage);
#endif

        switch (task.stage)
        {
        case PopulateStage::Structures:
            // Previously left at the loop's default (Decoration), so this
            // stage's cost -- mineshaft/village/stronghold generation, which
            // runs unsliced and can walk the vanilla 8-chunk structure sweep
            // (MapGenStructure::sourceRange) -- was invisible in the "deco"
            // figure. Attribute it to its own bucket so the populate spike can
            // actually be diagnosed instead of guessed at.
            profilePhase = PlatformPopulatePhase::Structures;
#if PLATFORM_DSI
            if ((PLATFORM_GENERATE_MAP_FEATURES != 0 || DSI_NTR_STRONGHOLD) && mapFeaturesEnabled) // constant false on the plain DS: see DSI_STRUCTURES_ON
            {
                // A structure piece a step (MapGenStructure::
                // dsiPlaceStructuresStep()), the three generators in vanilla's
                // order; a generator with nothing in this chunk costs no step.
                MapGenStructure *const generators[3] = {mineshaftGenerator, villageGenerator, strongholdGenerator};
                bool yielded = false;
                while (task.index < 3)
                {
                    bool generated = false;
                    if (generators[task.index] == nullptr)
                    {
                        ++task.index;
                        continue;
                    }
                    if (!generators[task.index]->dsiPlaceStructuresStep(
                            worldObj, random, task.chunkX, task.chunkZ, generated))
                    {
                        yielded = true;
                        break;
                    }
                    if (task.index == 1)
                        task.villageGenerated = generated;
                    ++task.index;
                }
                if (yielded)
                    break; // same stage on the next step
                task.index = 0;
            }
            else
            {
                didWork = false;
            }
            task.stage = PopulateStage::WaterLake;
            break;
#endif
            if ((PLATFORM_GENERATE_MAP_FEATURES != 0 || DSI_NTR_STRONGHOLD) && mapFeaturesEnabled) // constant false on the plain DS: see DSI_STRUCTURES_ON
            {
                if (mineshaftGenerator != nullptr)
                    mineshaftGenerator->generateStructuresInChunk(worldObj, random, task.chunkX, task.chunkZ);
                task.villageGenerated = villageGenerator != nullptr && villageGenerator->generateStructuresInChunk(
                    worldObj, random, task.chunkX, task.chunkZ);
                strongholdGenerator->generateStructuresInChunk(worldObj, random, task.chunkX, task.chunkZ);
            }
            else
            {
                // No slice to run when the profile disables map features
                // (PLATFORM_GENERATE_MAP_FEATURES); advance to the next stage
                // without spending a populate step on an empty one.
                didWork = false;
            }
            task.stage = PopulateStage::WaterLake;
            break;

        case PopulateStage::WaterLake:
            profilePhase = PlatformPopulatePhase::Lakes;
#if PLATFORM_POPULATE_LAKES || defined(DSI_JAVA_LAKES)
            if (PLATFORM_POPULATE_LAKES || useJavaTerrain)
            {
                if (!task.villageGenerated && random.nextInt(4) == 0)
                {
                    const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockX, random.nextInt(16)), 8);
                    const int_t y = random.nextInt(128);
                    const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockZ, random.nextInt(16)), 8);
                    WorldGenLakes(Block::waterStill->blockID).generate(worldObj, random, x, y, z);
                }
                task.stage = PopulateStage::LavaLake;
            }
            else
            {
                task.stage = PopulateStage::Dungeons;
                task.index = 0;
                didWork = false;
            }
#else
            // Both lake rolls are skipped as one stage; see PLATFORM_POPULATE_LAKES.
            task.stage = PopulateStage::Dungeons;
            task.index = 0;
            didWork = false;
#endif
            break;

        case PopulateStage::LavaLake:
            profilePhase = PlatformPopulatePhase::Lakes;
            if (!task.villageGenerated && random.nextInt(8) == 0)
            {
                const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockX, random.nextInt(16)), 8);
                const int_t y = random.nextInt(random.nextInt(120) + 8);
                const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockZ, random.nextInt(16)), 8);
                if (y < 63 || random.nextInt(10) == 0)
                    WorldGenLakes(Block::lavaStill->blockID).generate(worldObj, random, x, y, z);
            }
            task.stage = PopulateStage::Dungeons;
            task.index = 0;
            break;

        case PopulateStage::Dungeons:
            profilePhase = PlatformPopulatePhase::Dungeons;
            if (task.index < PLATFORM_POPULATE_DUNGEONS)
            {
                const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockX, random.nextInt(16)), 8);
                const int_t y = random.nextInt(128);
                const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockZ, random.nextInt(16)), 8);
                WorldGenDungeons().generate(worldObj, random, x, y, z);
                ++task.index;
            }
            else
            {
                task.stage = PopulateStage::BiomeDecoration;
                task.index = 0;
                didWork = false;
            }
            break;

        case PopulateStage::BiomeDecoration:
            if (task.biome == nullptr || task.biome->biomeDecorator == nullptr)
            {
                task.stage = PopulateStage::Spawning;
                didWork = false;
                break;
            }
#if PLATFORM_CHUNK_LOCAL_DECORATION
            // Java 1.2.5 worlds decorate here, into the world, as Java does
            // (trees reach across chunk edges): the full pass below.
            if (!useJavaTerrain)
            {
            // Vegetation and ores were written into the chunk at generation
            // (ChunkProviderGenerateDecorateLocal.cpp). Only the liquid
            // springs remain here, and they run to completion in one step --
            // but that generation-side vegetation pass is now sliced
            // (decorateChunkLocalStep()) and can still be mid-run on this
            // same BiomeDecorator for another chunk of the same biome when
            // this stage is reached. beginDecoration() throws "Already
            // decorating!!" in that case, so defer instead of calling it:
            // return false (not didWork=false) to actually yield back to
            // the caller, since advancePopulateTask()'s didWork=false just
            // spins this stage again without letting the generation task
            // run and eventually free the decorator.
            if (task.biome->biomeDecorator->isDecorating())
                return false;
            task.biome->biomeDecorator->beginDecoration(worldObj, random, blockX, blockZ,
                BiomeDecorator::DecorationPass::Springs);
            try
            {
                while (!task.biome->biomeDecorator->advanceDecoration())
                {
                }
            }
            catch (...)
            {
                task.biome->biomeDecorator->finishDecoration();
                throw;
            }
            task.biome->biomeDecorator->finishDecoration();
            task.stage = PopulateStage::Spawning;
            task.index = 0;
            break;
            }
#endif
            if (!task.decorationStarted)
            {
                task.biome->biomeDecorator->beginDecoration(worldObj, random, blockX, blockZ);
                task.decorationStarted = true;
            }
            if (task.biome->biomeDecorator->advanceDecoration())
            {
                task.biome->biomeDecorator->finishDecoration();
                task.decorationStarted = false;
                task.stage = PopulateStage::BiomeDecorationExtras;
                task.index = 0;
                didWork = false;
            }
            break;

        case PopulateStage::BiomeDecorationExtras:
            // Under PLATFORM_CHUNK_LOCAL_DECORATION the extras ran at generation
            // and BiomeDecoration jumps straight to Spawning; this stage is
            // then never entered.
            if (task.biome == nullptr ||
                task.biome->advanceDecorationExtra(worldObj, random, blockX, blockZ, task.index))
            {
                task.stage = PopulateStage::Spawning;
                task.index = 0;
                didWork = false;
            }
            break;

        case PopulateStage::Spawning:
#if PLATFORM_POPULATE_WORLDGEN_ANIMALS || defined(DSI_JAVA_WORLDGEN_ANIMALS)
            if (task.biome != nullptr && (PLATFORM_POPULATE_WORLDGEN_ANIMALS || useJavaTerrain))
            {
                SpawnerAnimals::performWorldGenSpawning(
                    worldObj, task.biome, JavaArithmetic::intAdd(blockX, 8), JavaArithmetic::intAdd(blockZ, 8), 16, 16, random);
            }
#else
            didWork = false;
#endif
            task.stage = PopulateStage::Snow;
            break;

        case PopulateStage::Snow:
            profilePhase = PlatformPopulatePhase::Snow;
            if (!PLATFORM_POPULATE_SNOW_PASS)
            {
                task.stage = PopulateStage::Done;
                break;
            }
            {
                const int_t endIndex = std::min<int_t>(256, task.index + PLATFORM_POPULATE_SNOW_COLUMNS_PER_STEP);
                for (; task.index < endIndex; ++task.index)
                {
                    const int_t localX = task.index >> 4;
                    const int_t localZ = task.index & 15;
                    const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockX, 8), localX);
                    const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intAdd(blockZ, 8), localZ);
                    const int_t y = worldObj->getPrecipitationHeight(x, z);
                    bool icePlaced = false;
                    bool snowPlaced = false;
                    int notifyCalls = 0;
                    if (worldObj->isBlockHydratedDirectly(x, y - 1, z))
                    {
                        ++notifyCalls;
                        icePlaced = worldObj->setBlockWithNotify(x, y - 1, z, Block::ice->blockID);
                    }
                    if (worldObj->canSnowAt(x, y, z))
                    {
                        ++notifyCalls;
                        snowPlaced = worldObj->setBlockWithNotify(x, y, z, Block::snow->blockID);
                    }
#if defined(PS2_RENDER_STATS)
                    platformProfileSnowColumn(icePlaced, snowPlaced, notifyCalls);
#endif
                }
                if (task.index >= 256)
                {
                    task.stage = PopulateStage::Done;
                    task.index = 0;
                }
            }
            break;

        case PopulateStage::Done:
            finishPopulateTask();
            return true;
        }

        if (!didWork)
            continue;

        const long long elapsedNs = System::nanoTime() - startNs;
        task.totalNs += elapsedNs;
#if PLATFORM_DSI
        // Which populate stage is behind a "populate drain took" line: logged
        // when one step alone is a visible hitch (8 ms = half a 60 FPS frame).
        if (elapsedNs >= 8000000LL)
        {
            static const char *const kStageNames[] = {"Structures", "WaterLake", "LavaLake", "Dungeons",
                "BiomeDecoration(springs)", "BiomeDecorationExtras", "Spawning", "Snow", "Done"};
            MC_LOG_INFO("dsi", "populate stage %s at %d,%d took %lldus\n",
                dsiRanStage >= 0 && dsiRanStage < 9 ? kStageNames[dsiRanStage] : "?",
                (int)task.chunkX, (int)task.chunkZ, elapsedNs / 1000LL);
        }
#endif
#if defined(PS2_RENDER_STATS) || (defined(WII_PLATFORM) && MC_LOG_LEVEL >= 2)
        platformProfilePopulatePhase(profilePhase, elapsedNs);
#endif
        if (task.stage == PopulateStage::Done)
        {
            finishPopulateTask();
            return true;
        }
        return false;
    }
}

bool ChunkProviderGenerate::populateStep(IChunkProvider *ichunkprovider, int_t i, int_t j)
{
    (void)ichunkprovider;
    if (populateTask.active && (populateTask.chunkX != i || populateTask.chunkZ != j))
    {
        // Another chunk is asked for only once the part-way one has left the
        // queue (a neighbour unloaded as the player walked on). Refusing every
        // other chunk until that one finished stopped all decoration for the
        // rest of the session (log 667aca79: none after the spawn area). It is
        // dropped instead and decorated again from its start when it is
        // queued again; the draws repeat, so the same blocks are written.
        finishPopulateTask();
    }
    if (!populateTask.active)
        beginPopulateTask(i, j);

    return advancePopulateTask();
}

#endif // PLATFORM_INCREMENTAL_POPULATE
