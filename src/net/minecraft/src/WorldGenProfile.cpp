#include "WorldGenProfile.h"

#include "MathHelper.h"
#include "WorldInfo.h"
#include "platform/Log.h"

namespace
{
#if PLATFORM_RUNTIME_JAVA_TERRAIN
int g_terrainGenerator = WorldGenProfile::kSimplifiedLegacy;
#endif
int g_scopeDepth = 0;
} // namespace

namespace WorldGenProfile
{
#if !defined(DSI_NTR_BUILD)
int terrainGenerator()
{
#if PLATFORM_RUNTIME_JAVA_TERRAIN
	return g_terrainGenerator;
#else
	return PLATFORM_USE_HEIGHTMAP_TERRAIN ? kSimplifiedLegacy : kJava;
#endif
}

bool javaTerrain()
{
	return terrainGenerator() == kJava;
}
#endif

void setTerrainGenerator(int generator)
{
#if defined(DSI_NTR_BUILD)
	// Plain DS: always the simplified generator, whatever a save says (a Java world
	// would otherwise build Java's 256 KB sine table); see WorldGenProfile.h.
	(void)generator;
#elif PLATFORM_RUNTIME_JAVA_TERRAIN
	if (generator != kJava && generator != kSimplified)
		generator = kSimplifiedLegacy;
	if (generator != g_terrainGenerator)
		MC_LOG_INFO("worldgen", "overworld generator: %s\n",
			generator == kJava ? "Java 1.2.5" : (generator == kSimplified ? "simplified" : "simplified (legacy)"));
	g_terrainGenerator = generator;
	// Java worlds steer caves, ravines and ore veins by Java's sine table; build
	// it now, on the loading screen, rather than in the first generation step.
	if (generator == kJava)
		MathHelper::prepareJavaSinTable();
#else
	(void)generator;
#endif
}

void applyWorldInfo(const WorldInfo *info, int_t dimension)
{
	if (info == nullptr)
		return;
	const int generator = info->getTerrainGenerator();
	setTerrainGenerator(dimension != 0 && generator == kJava ? kSimplified : generator);
}

GenerationScope::GenerationScope()
	: active(javaTerrain())
{
	if (active && g_scopeDepth++ == 0)
		MathHelper::setJavaSinTable(true);
}

GenerationScope::~GenerationScope()
{
	if (active && --g_scopeDepth == 0)
		MathHelper::setJavaSinTable(false);
}
} // namespace WorldGenProfile

#if PLATFORM_RUNTIME_JAVA_TERRAIN
// Read by the tuning macros (dsi/tuning/DsiWorldTuning.h) that differ between
// the two generators: populate counts, cave radius, ravines, lakes.
extern "C" int dsiJavaTerrain(void)
{
	return g_terrainGenerator == WorldGenProfile::kJava ? 1 : 0;
}

// MapGenCaves: every world but the legacy simplified ones carves its caves in
// fixed point (faster, a block off Java's float shapes here and there).
extern "C" int dsiFixedCaves(void)
{
	return g_terrainGenerator != WorldGenProfile::kSimplifiedLegacy ? 1 : 0;
}
#endif
