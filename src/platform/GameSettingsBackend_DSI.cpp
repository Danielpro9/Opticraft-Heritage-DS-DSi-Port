#include <cstdlib>
#include "platform/GameSettingsBackend.h"

#include <algorithm>
#include <ostream>
#include <string>
#include <unordered_set>
#include <vector>
#include "net/minecraft/src/GameSettings.h"
#include "platform/PlatformTuning.h"
#include "dsi/DsiButtonMap.h"
#include "dsi/system/DsiMeshArena.h"
#include "dsi/DsiEarlyInit.h"
#include "platform/Storage.h"
#include "platform/Log.h"

#ifdef DSI_PLATFORM

// Key bindings are left at their built-in defaults: DSi input/controls are
// explicitly deferred (see InputBackend_DSI.cpp), so there is no DSi key-code
// scheme yet to assign here the way PS2's does with PS2_KEY_DPAD_UP etc.
void platformGameSettingsInitialize(GameSettings&)
{
}

void platformGameSettingsResetControlBindings(GameSettings&)
{
}

int_t platformGameSettingsDefaultChunkUpdates() { return (int_t)PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME; }
// Connected textures blend across an atlas seam using neighbouring block
// state, which costs extra texture lookups per face; off by default given
// the same texture-memory/GPU-time budget reasoning as the rest of this
// port's tuning.
//
// FIXED: this returned 0, not 3. Config::isConnectedTextures() (Config.cpp)
// checks ofConnectedTextures != 3 -- 1=Fast and 2=Fancy are the only "on"
// values, matching GameSettings.cpp's own cycle-through-options logic
// (ofConnectedTextures++, wrapping 3 back to 1) and its options-string
// display (GameSettings.cpp: only 1 and 2 print a name, everything else,
// 0 included, prints "OFF") -- so the menu already correctly displayed
// "Connected Textures: OFF" on a fresh DSi settings object while 0 != 3
// made Config::isConnectedTextures() itself return true, the opposite of
// what was displayed and clearly the opposite of this comment's own stated
// intent. This setting is never read from or written to options.txt
// (grep confirms ofConnectedTextures is only ever assigned here at
// construction and in GameSettings.cpp's own toggle handler), so unlike a
// persisted setting, correcting this default is a complete fix on its own
// -- no stale options.txt value can keep reproducing the bug.
//
// Real consequence beyond the extra per-face ConnectedTextures::
// getConnectedTexture() lookup RenderBlocks.cpp's resolveFaceTexture()
// pays for every block face regardless (cheap on its own when a resource
// pack has no CTM *.properties files to match, as OptiCraft's bundled ones
// do not): WorldRendererDsi.cpp's greedy-mesh phase and DsiWaterMerge.cpp's
// still-water merge both gate themselves on
// !Config::isConnectedTextures() (mirroring PS2's own identical
// allowOptiFineGreedyMesh guard, since a merged run's single FaceKey/tile
// cannot represent connected-texture's per-neighbour texture variation) --
// with isConnectedTextures() incorrectly true, both were silently
// disabled entirely on every DSi build up to and including this one.
int_t platformGameSettingsDefaultConnectedTextures() { return 3; }
int_t platformGameSettingsCycleRenderDistance(int_t, int_t) { return PLATFORM_DEFAULT_RENDER_DISTANCE; }
int_t platformGameSettingsClampRenderDistance(int_t) { return PLATFORM_DEFAULT_RENDER_DISTANCE; }

// PS2's equivalent clamps to [32, radius*16], which only works because its
// radius (2) makes both ends of that range the same value (32). DSi's radius
// (1, see DsiWorldTuning.h) would make that an inverted, nonsensical range
// (min 32 > max 16), so this returns the fixed distance outright instead of
// clamping towards it -- render distance is not fine-adjustable on DSi any
// more than it is on PS2, just for a different-looking reason in the code.
namespace
{
int g_dsiViewRadius = DSI_DEFAULT_VIEW_RADIUS;
// The world in view is the Nether (Minecraft::changeWorld()).
bool g_dsiNetherView = false;
// Fog off in the options (EntityRenderer::setupFog(), once a frame).
bool g_dsiFogOff = false;
// "1.5": radius 2 loaded, drawn to 24 blocks (dsiViewEdgeBlocks()).
// DSi: "1.5" at first boot (user request); a saved options.txt keeps its own.
bool g_dsiViewHalf = false; // DSi first boot: 2 chunks (user request)
// Plain DS: the "1" stop (3x3 chunks) instead of "DS" (one chunk). On by
// default (user request): the one-chunk window is what left the player in the
// void exploring and kept a LAN guest from ever counting its chunk populated.
#if defined(DSI_NTR_BUILD)
bool g_dsiNtrFull = true;
#else
bool g_dsiNtrFull = false;
#endif
#if defined(DSI_NTR_BUILD)
}
bool dsiNtrRadiusTwoFits();
namespace
{
#endif
// options.txt still carried the button map (builds before controls.txt).
bool g_dsiLegacyButtonLine = false;
int clampViewRadius(int radius)
{
	return radius < 1 ? 1 : (radius > DSI_MAX_VIEW_RADIUS ? DSI_MAX_VIEW_RADIUS : radius);
}
}

// The render distance in chunks (DsiWorldTuning.h): every PLATFORM_*_RADIUS
// the renderer grid, the chunk window and the fog read goes through this.
extern "C" int dsiNtrFull(void)
{
	return g_dsiNtrFull ? 1 : 0;
}

extern "C" int dsiViewRadius(void)
{
#if defined(DSI_NTR_BUILD)
	// Plain DS: 1, 1.5 or 2 (5x5 chunks for both of the last); one chunk in
	// the out-of-memory fallback. No Nether cap needed: 2 is the top stop.
	return g_dsiNtrFull ? g_dsiViewRadius : 1;
#else
	// The Nether at 3 is the Nether at 2 (user request): it is drawn 1.5
	// chunks out at both (RenderGlobal.cpp, dsiNetherViewDistance()), and its
	// fog hides the rest -- at 3 the 7x7 chunks around the player were all
	// generated and populated for a view that never reached them.
	if (g_dsiNetherView && g_dsiViewRadius > 2)
		return 2;
	return g_dsiViewRadius;
#endif
}

// The Nether keeps a 4x4-chunk window at radius 2 and up (ChunkProvider::
// dsiUpdateNetherWindow()); at radius 1 it is the usual 3x3.
extern "C" int dsiNetherFourByFour(void)
{
	return g_dsiNetherView && dsiViewRadius() >= 2 ? 1 : 0;
}

extern "C" void dsiSetViewInNether(int nether)
{
	g_dsiNetherView = nether != 0;
}

extern "C" void dsiSetFogOff(int off)
{
	g_dsiFogOff = off != 0;
}

extern "C" int dsiViewEdgeBlocks(void)
{
	const int radius = dsiViewRadius();
	if (g_dsiNetherView && !g_dsiFogOff)
		return radius <= 1 ? 16 : 24;
	if (g_dsiViewHalf && radius == 2)
		return 24;
	return radius * 16;
}

// Fine distance in blocks: 16 (1 chunk), 24 (1.5), 32 (2), 48 (3).
int_t platformGameSettingsClampFineRenderDistance(int_t value)
{
#if defined(DSI_NTR_BUILD)
	if (value < 12)
		return 8; // the one-chunk out-of-memory fallback
#endif
#if defined(DSI_NTR_BUILD)
	// The ROM's highest stop (net: 1 chunk, no-net: 1.5); a saved larger one
	// reads as that.
	if (value > kDsiViewStops[DSI_VIEW_STOP_COUNT - 1])
		value = kDsiViewStops[DSI_VIEW_STOP_COUNT - 1];
#endif
#if defined(DSI_NTR_BUILD)
	if (value >= 20 && value < 28)
		return 24;
#endif
	const int radius = clampViewRadius((int)((value + 8) / 16));
	return radius * 16;
}

void platformGameSettingsUpdateRenderDistanceFromFine(int_t fine, int_t&)
{
#if defined(DSI_NTR_BUILD)
	if (fine > kDsiViewStops[DSI_VIEW_STOP_COUNT - 1])
		fine = kDsiViewStops[DSI_VIEW_STOP_COUNT - 1];
	g_dsiNtrFull = fine >= 12;
	g_dsiViewHalf = fine >= 20 && fine < 28;
	g_dsiViewRadius = g_dsiViewHalf ? 2 : clampViewRadius((int)(fine / 16));
	if (!g_dsiNtrFull)
		g_dsiViewRadius = 1;
	// 1.5 and 2 keep the 5x5 chunks of radius 2 loaded: sixteen more columns
	// than 3x3 (their blocks and light, ~25-45 KB each here, and the meshes
	// of the ones in view). Checked against what is free right now; an
	// out-of-memory later steps down one stop (Minecraft::runTick()).
	if (g_dsiNtrFull && g_dsiViewRadius > 1 && !dsiNtrRadiusTwoFits())
		g_dsiViewRadius = 1, g_dsiViewHalf = false;
	return;
#endif
	// DSi: no "1.5" stop (user request); a saved 24 rounds up to 2 chunks.
	g_dsiViewHalf = false;
	g_dsiViewRadius = clampViewRadius((int)((fine + 8) / 16));
}

#if defined(DSI_NTR_BUILD)
// Free heap (ceiling minus in use) the 5x5 window needs, in KB: sixteen more
// chunk columns and the renderers and meshes they bring.
static const unsigned kDsiNtrRadiusTwoKb = 640u;
bool dsiNtrRadiusTwoFits()
{
	const unsigned ceilingKb = dsiGetHeapCeiling() / 1024u;
	const unsigned inUseKb = dsiGetHeapInUse() / 1024u;
	unsigned freeKb = ceilingKb > inUseKb ? ceilingKb - inUseKb : 0u;
	// The meshes' share of that lives in their own arena now (DsiMeshArena.h).
	freeKb += static_cast<unsigned>((dsiMeshArenaSizeBytes() - dsiMeshArenaUsedBytes()) / 1024u);
	if (freeKb >= kDsiNtrRadiusTwoKb)
		return true;
	MC_LOG_WARN("dsi", "render distance 1.5/2 needs ~%u KB free, only %u KB: staying at 1\n",
		kDsiNtrRadiusTwoKb, freeKb);
	return false;
}

// The fine distance the window really has now (a refused 1.5/2 reads 1).
int dsiNtrEffectiveFine()
{
	if (!g_dsiNtrFull)
		return 8;
	return g_dsiViewRadius > 1 ? (g_dsiViewHalf ? 24 : 32) : 16;
}
#endif

static int_t dsiViewFineBlocks()
{
#if defined(DSI_NTR_BUILD)
	if (!g_dsiNtrFull)
		return 8;
#endif
	return g_dsiViewHalf && g_dsiViewRadius == 2 ? 24 : g_dsiViewRadius * 16;
}

// Anaglyph (red/cyan) 3D needs a double render pass with per-channel colour
// masking that RenderAPI_DSI.cpp does not implement; force it off rather than
// accept a request nothing will act on.
bool platformGameSettingsAnaglyphValue(bool, bool) { return false; }

// "dsiUnlock60": the F3 menu's Unlock 60 FPS switch (LegacyDebugOptions), kept
// in options.txt like the Wii's 30 FPS lock; off (the steady 30) when absent.
bool platformGameSettingsLoadOption(GameSettings&, const std::string& key, const std::string& value)
{
	if (key == "dsiUnlock60")
	{
		// Every boot starts at 30 FPS (user request: the 60 FPS mode leaves
		// chunk loading less time); the switch is turned on in the world.
		(void)value;
		return true;
	}
	if (key == "dsiViewRadius")
	{
		g_dsiViewRadius = clampViewRadius(std::atoi(value.c_str()));
		return true;
	}
	if (key == "dsiNtrFull")
	{
		// Older builds always saved "false" here (the 3x3 window was not
		// restored at boot): ignored, so the new 3x3 default takes over once.
		(void)value;
		return true;
	}
	if (key == "dsiNtr3x3")
	{
		g_dsiNtrFull = value == "true";
		return true;
	}
	if (key == "dsiViewHalf")
	{
#if defined(DSI_NTR_BUILD)
		g_dsiViewHalf = value == "true";
#else
		(void)value; // DSi: the "1.5" stop is gone
#endif
		return true;
	}
	if (key == "dsiLighting")
	{
		dsiSetLighting(value != "false");
		return true;
	}
	if (key == "dsiShadows")
	{
		dsiSetShadows(value == "true");
		return true;
	}
	if (key == "dsiFarLod")
		return true; // the far terrain option is gone: line read and dropped
	if (key == "dsiMinimap")
	{
		dsiSetMinimap(value != "false");
		return true;
	}
	if (key == "dsiNewTextures")
		return true; // the removed "Use New Textures" option: read and dropped
	if (key == "dsiButtons")
	{
		// The button map as builds before controls.txt kept it: read once (it
		// moves to controls.txt, see platformGameSettingsFinalizeLoad()) and
		// dropped from options.txt on its next save.
		for (int button = 0; button < kDsiMapButtonCount && button < (int)value.size(); ++button)
		{
			const int action = value[button] - '0';
			if (action >= 0 && action < kDsiActionCount)
				dsiSetButtonAction(button, action);
		}
		g_dsiLegacyButtonLine = true;
		return true;
	}
	return false;
}

// ─── controls.txt ────────────────────────────────────────────────────────────
// The button map lives in its own file next to options.txt, written only by
// the Controls screen: one line per button, "<button>:<action>" with the
// names the screen shows ("A Button:Jump"), so it can also be edited by hand.
namespace
{
std::string g_dsiControlsFile;

std::string dsiTrimmed(const std::string &text)
{
	std::size_t begin = 0, end = text.size();
	while (begin < end && (text[begin] == ' ' || text[begin] == '\t'))
		++begin;
	while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
		--end;
	return text.substr(begin, end - begin);
}

bool dsiSameName(const std::string &a, const char *b)
{
	std::size_t i = 0;
	for (; i < a.size() && b[i] != '\0'; ++i)
	{
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
		if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
		if (x != y)
			return false;
	}
	return i == a.size() && b[i] == '\0';
}

bool dsiLoadControls()
{
	std::vector<unsigned char> bytes;
	if (g_dsiControlsFile.empty() || !PlatformStorage::readFile(g_dsiControlsFile, bytes))
		return false;
	const std::string text(bytes.begin(), bytes.end());
	std::size_t at = 0;
	while (at < text.size())
	{
		std::size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		const std::string line = text.substr(at, end - at);
		at = end + 1;
		const std::size_t colon = line.find(':');
		if (colon == std::string::npos)
			continue;
		const std::string buttonName = dsiTrimmed(line.substr(0, colon));
		const std::string actionName = dsiTrimmed(line.substr(colon + 1));
		for (int button = 0; button < kDsiMapButtonCount; ++button)
		{
			if (!dsiSameName(buttonName, dsiMapButtonName(button)))
				continue;
			for (int action = 0; action < kDsiActionCount; ++action)
				if (dsiSameName(actionName, dsiMapActionName(action)))
					dsiSetButtonAction(button, action);
		}
	}
	return true;
}
}

extern "C" void dsiSaveControls(void)
{
	if (g_dsiControlsFile.empty())
		return;
	std::string out;
	for (int button = 0; button < kDsiMapButtonCount; ++button)
	{
		out += dsiMapButtonName(button);
		out += ':';
		out += dsiMapActionName(dsiButtonAction(button));
		out += '\n';
	}
	if (!PlatformStorage::writeFile(g_dsiControlsFile, out.data(), out.size()))
		MC_LOG_WARN("settings", "Failed to save controls: %s\n", g_dsiControlsFile.c_str());
}

void platformGameSettingsFinalizeLoad(GameSettings& settings)
{
	{
		const std::size_t slash = settings.optionsFile.find_last_of('/');
		g_dsiControlsFile = (slash == std::string::npos ? std::string() : settings.optionsFile.substr(0, slash + 1)) +
			"controls.txt";
		// controls.txt wins over a map left in options.txt by an older build;
		// with only the latter, it is carried over into controls.txt.
		if (!dsiLoadControls() && g_dsiLegacyButtonLine)
			dsiSaveControls();
	}
	// options.txt's own ofRenderDistanceFine is clamped to 32+ by the shared
	// loader; dsiViewRadius is the value that counts here.
	settings.ofRenderDistanceFine = dsiViewFineBlocks();
	settings.ofChunkUpdates = std::max(settings.ofChunkUpdates, (int_t)PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME);
}

void platformGameSettingsSyncControllerBindings(const GameSettings&) {}
void platformGameSettingsAddKnownKeys(std::unordered_set<std::string>& keys)
{
	keys.insert("dsiUnlock60");
	keys.insert("dsiLighting");
	keys.insert("dsiViewRadius");
	keys.insert("dsiViewHalf");
	keys.insert("dsiNtrFull");
	keys.insert("dsiNtr3x3");
	keys.insert("dsiShadows");
	keys.insert("dsiMinimap");
	keys.insert("dsiFarLod");
	keys.insert("dsiButtons"); // moved to controls.txt: dropped on save
}
void platformGameSettingsWriteOptions(const GameSettings&, std::ostream& out)
{
	out << "dsiUnlock60:" << (dsiFrameUnlock60Preference() ? "true" : "false") << "\n";
	out << "dsiViewRadius:" << g_dsiViewRadius << "\n"; // the setting, not the Nether's cap
	out << "dsiNtr3x3:" << (g_dsiNtrFull ? "true" : "false") << "\n";
	out << "dsiViewHalf:" << (g_dsiViewHalf && g_dsiViewRadius == 2 ? "true" : "false") << "\n";
	out << "dsiLighting:" << (dsiGetLighting() ? "true" : "false") << "\n";
	out << "dsiShadows:" << (dsiGetShadows() ? "true" : "false") << "\n";
	out << "dsiMinimap:" << (dsiGetMinimap() ? "true" : "false") << "\n";
}

#endif // DSI_PLATFORM
