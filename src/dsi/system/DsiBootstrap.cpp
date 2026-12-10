#ifdef DSI_PLATFORM
#include "platform/Log.h"
#include "dsi/system/DsiBootstrap.h"

#include "lwjgl/Display.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiCrashHandler.h"

#include <nds.h>
#include <cstdio>

// Unlike WiiBootstrap::initialize(), this does not check for a staged data/
// tree yet: there is no asset packaging story decided for DSi (NitroFS vs.
// the SD card -- see the comment in Resources_DSI.cpp), so there is nothing
// concrete to check for and no UI screen to report it on if the check failed
// -- the real game's bottom screen is meant to stay flat black (see
// DsiEarlyVideo.cpp), which rules out the kind of text screen
// WiiBootstrap.cpp's showMissingAssetsScreen() draws. Revisit once that
// packaging exists.
#if defined(DSI_NTR_BUILD)
// Plain-DS build, boot progress on the bottom screen. A black screen with
// nothing else says only "somewhere before the game's own video" -- these lines
// say where, and the next stage's text replaces a crash with a visible pc (the
// crash handler prints on the same screen).
static void bootNote(const char *text)
{
	static bool consoleUp = false;
	if (!consoleUp)
	{
		videoSetModeSub(MODE_0_2D);
		vramSetBankC(VRAM_C_SUB_BG);
		consoleDemoInit();
		consoleUp = true;
	}
	std::printf("%s\n", text);
}
#endif

// Both builds: the DS one reads its data from the card too.
#include <sys/stat.h>
#include <string>

static bool fileExists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

// assets.pak, or a data/ tree that has at least the terrain atlas in it.
static bool dsiGameDataPresent()
{
	const std::string dir = dsiGetSaveDir();
	return fileExists(dir + "/assets.pak") ||
	       fileExists(dir + "/data/assets/terrain.png") ||
	       fileExists(dir + "/data/assets/assets/terrain.png");
}

// Plain text on the bottom screen (32 columns), English for everyone.
static void showMissingDataScreen()
{
	videoSetMode(MODE_0_2D);
	videoSetModeSub(MODE_0_2D);
	vramSetBankA(VRAM_A_MAIN_BG);
	consoleDemoInit();
	const char *dir = dsiGetSaveDir();
	std::printf("OptiCraft\n\n");
	std::printf("ERROR: game data not found\n");
	std::printf("(textures and sounds).\n\n");
#if defined(DSI_NTR_BUILD)
	std::printf("Make a folder named OptiCraft\n");
	std::printf("on the root of your SD card and\n");
	std::printf("put ONE of these inside it:\n\n");
#else
	std::printf("Make a folder named\n");
	std::printf("OptiCraftDSi (or OptiCraft)\n");
	std::printf("on the root of your SD card and\n");
	std::printf("put ONE of these inside it:\n\n");
#endif
	std::printf("  assets.pak     (one file)\n");
	std::printf("  or\n");
	std::printf("  data           (folder)\n\n");
	std::printf("Both come in the zip you got\n");
	std::printf("with the ROM. Use only one.\n\n");
	std::printf("Looked in: %.18s\n\n", dir);
	std::printf("Press any button to exit.\n");
	for (;;)
	{
		swiWaitForVBlank();
		scanKeys();
		if (keysDown() != 0)
			break;
	}
}


namespace DsiBootstrap
{

bool initialize()
{
	MC_LOG_INFO("dsi", "main() entered\n");
#if defined(DSI_NTR_BUILD)
	dsiInstallCrashHandler();
	bootNote("OptiCraft DS - starting");
#endif

	// DSi-exclusive: doubles the ARM9 clock from the DS-compatible 67.03MHz
	// to 134.06MHz (setCpuClock()'s own doc comment, nds/system.h) -- pure
	// upside for everything CPU-bound in this port (world/entity logic,
	// Tessellator vertex prep, the whole game loop other than the GPU's own
	// fixed clock), and left unclaimed until now even though the *other*
	// DSi-only bonus, the extended 12MB heap, was already being used (see
	// DsiEarlyMemory.cpp). Guarded by isDSiMode() the same way that heap
	// budget is: only DSi-enhanced (TWL) mode has this clock to unlock, and
	// whether that's actually how the .nds got launched depends on the
	// loader, not just how it was compiled (see DsiEarlyMemory.cpp's own
	// comment on this). On a plain NDS-compatible launch this is a no-op at
	// the DS-native 67MHz, same as every other DSi-only feature in this port.
#if !defined(DSI_NTR_BUILD)
	// The NTR build is the "how does this run on a plain DS" build: even when a
	// DSi launches it in DSi mode it stays at 67 MHz (and in its 4 MB memory
	// map), so what is measured on a DSi is what a DS will do.
	if (isDSiMode())
		setCpuClock(true);
#else
	if (isDSiMode())
		setCpuClock(false);
#endif

	const bool storageOk = dsiEnsureStorage();
	const bool nitroOk = dsiNitroMounted();
	(void)nitroOk;
#if defined(DSI_NTR_BUILD)
	bootNote(storageOk ? "SD card: OK" : "SD card: NO");
	bootNote(nitroOk ? "data in ROM: OK" : "data in ROM: NO");
#endif
#if defined(DSI_NTR_BUILD)
	// Plain-DS build: the game data is <save dir>/assets.pak on the card
	// (fat:/OptiCraft, or sd:/OptiCraft on a DSi), or a ROM that carries it;
	// with neither there is nothing to play with.
	const bool cardDataOk = storageOk && dsiGameDataPresent();
	if (!nitroOk && !cardDataOk)
	{
		MC_LOG_ERROR("dsi", "game data missing: card=%d rom-data=0, no %s/assets.pak\n",
			storageOk ? 1 : 0, dsiGetSaveDir());
		if (storageOk)
		{
			showMissingDataScreen();
		}
		else
		{
			videoSetMode(MODE_0_2D);
			vramSetBankA(VRAM_A_MAIN_BG);
			consoleDemoInit();
			std::printf("OptiCraft DS\n\n");
			std::printf("ERROR: the SD card could not\n");
			std::printf("be read, and the game data\n");
			std::printf("(assets.pak) lives on it.\n\n");
			std::printf("Put assets.pak in a folder\n");
			std::printf("named OptiCraft on the root\n");
			std::printf("of the card.\n\n");
			std::printf("Press any button to exit.\n");
			for (;;)
			{
				swiWaitForVBlank();
				scanKeys();
				if (keysDown() != 0)
					break;
			}
		}
		return false;
	}
	if (!storageOk)
	{
		MC_LOG_ERROR("dsi", "storage: card=0 rom-data=1\n");
		videoSetMode(MODE_0_2D);
		vramSetBankA(VRAM_A_MAIN_BG);
		consoleDemoInit();
		std::printf("OptiCraft DS\n\n");
		std::printf("No SD card: you can play, but\n");
		std::printf("worlds and the log are not\n");
		std::printf("saved.\n\n");
		std::printf("Press any button.\n");
		for (;;)
		{
			swiWaitForVBlank();
			scanKeys();
			if (keysDown() != 0)
				break;
		}
	}
#else
	if (!storageOk)
	{
		MC_LOG_ERROR("dsi", "*** no SD card -- cannot continue ***\n");
		return false;
	}
	// The DSi build reads its textures and sounds from the card: either
	// <save dir>/assets.pak or the loose <save dir>/data/ tree. Starting
	// without either gave a game with no textures at all; say what is
	// missing and where it goes instead.
	if (!nitroOk && !dsiGameDataPresent())
	{
		MC_LOG_ERROR("dsi", "game data missing: no %s/assets.pak and no %s/data\n", dsiGetSaveDir(), dsiGetSaveDir());
		showMissingDataScreen();
		return false;
	}
#endif

	MC_LOG_INFO("dsi", "save dir: %s\n", dsiGetSaveDir());

	// debug.log is open as of dsiEnsureStorage() succeeding just above, so
	// from here on a hardware exception (invalid memory access, most likely
	// cause of a session that just stops with zero warning) gets its CPU
	// state written to it instead of vanishing silently -- see
	// DsiCrashHandler.cpp for the real-hardware log that motivated this.
	dsiInstallCrashHandler();

	MC_LOG_INFO("dsi", "starting display/render...\n");
#if defined(DSI_NTR_BUILD)
	bootNote("starting video...");
#endif
	lwjgl::Display::create();
	return true;
}

void shutdown()
{
}

}
#endif
