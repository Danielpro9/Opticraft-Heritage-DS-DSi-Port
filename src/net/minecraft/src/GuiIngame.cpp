#ifndef DSI_STATUS_ROW_Y
#define DSI_STATUS_ROW_Y 44 // user's pick of the test builds (V60 _44)
#endif
#include "GuiIngame.h"
#ifdef DSI_PLATFORM
#include "dsi/minecraft/DsiTopText.h"
#endif
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include "dsi/system/DsiFramePhases.h"
#else
#define DSI_PHASE(p) ((void)0)
#endif
#include "platform/PlatformTuning.h"
#include "platform/Profiler.h"
#include "platform/Log.h"
#include "java/String.h"
#include "java/Arithmetic.h"
#include "ScaledResolution.h"
#include "EntityRenderer.h"
#include "EntityPlayerSP.h"
#include "GuiPlayerInfo.h"
#include "NetClientHandler.h"
#ifdef WII_PLATFORM
#include "NetworkManager.h"
#endif
#include "EntityClientPlayerMP.h"
#include "InventoryPlayer.h"
#include "GameSettings.h"
#include "KeyBinding.h"
#include "ItemStack.h"
#include "Block.h"
#include "BlockPortal.h"
#include "RenderEngine.h"
#include "PlayerController.h"
#include "Material.h"
#include "WorldInfo.h"
#include "WorldClient.h"
#include "Potion.h"
#include "FoodStats.h"
#include "RenderHelper.h"
#include "RenderItem.h"
#include "RenderDragon.h"
#include "EntityDragon.h"
#include "FontRenderer.h"
#include "MathHelper.h"
#include "GuiChat.h"
#include "ChatLine.h"
#include "ChatClickData.h"
#include "Tessellator.h"
#include "StringTranslate.h"
#include "Minecraft.h"
#include "legacy/LegacyControlTooltipHud.h"
#include "legacy/LegacyTipHud.h"
#include "legacy/LegacyHudLayout.h"
#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
#include "pc/render/PcLegacyHudCachePolicy.h"
#endif
#ifdef DSI_PLATFORM
#include "dsi/minecraft/DsiBottomHotbar.h"
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#include "dsi/minecraft/DsiGuiItemIconCache.h"
#endif
#if PLATFORM_PC_LEGACY
#include "GLAllocation.h"
#include "pc/tuning/PcLegacyTuning.h"
#endif
#include "java/Random.h"
#include "java/System.h"
#include "java/Runtime.h"
#include "platform/RenderAPI.h"
#include "platform/Input.h"
#include "platform/PlatformCompat.h"
#include <cmath>
#include <algorithm>
#include <cstdio>




namespace
{
	void appendTexturedModalRect(Tessellator &tessellator, float_t zLevel,
		int_t x, int_t y, int_t texX, int_t texY, int_t w, int_t h)
	{
		constexpr float_t textureScale = 1.0f / 256.0f;
		tessellator.addVertexWithUV(x, y + h, zLevel,
			static_cast<float_t>(texX) * textureScale,
			static_cast<float_t>(texY + h) * textureScale);
		tessellator.addVertexWithUV(x + w, y + h, zLevel,
			static_cast<float_t>(texX + w) * textureScale,
			static_cast<float_t>(texY + h) * textureScale);
		tessellator.addVertexWithUV(x + w, y, zLevel,
			static_cast<float_t>(texX + w) * textureScale,
			static_cast<float_t>(texY) * textureScale);
		tessellator.addVertexWithUV(x, y, zLevel,
			static_cast<float_t>(texX) * textureScale,
			static_cast<float_t>(texY) * textureScale);
	}

#if PLATFORM_PC_LEGACY || defined(PS2_PLATFORM) || defined(DSI_PLATFORM)
	PcLegacyHudStatusState makeHudStatusState(Minecraft *mc)
	{
		PcLegacyHudStatusState state{};
		state.health = mc->thePlayer->health;
		state.prevHealth = mc->thePlayer->prevHealth;
		state.armor = mc->thePlayer->getPlayerArmorValue();
		FoodStats *foodStats = mc->thePlayer->getFoodStats();
		state.foodLevel = foodStats != nullptr ? foodStats->getFoodLevel() : 20;
		state.saturationPositive = foodStats == nullptr || foodStats->getSaturationLevel() > 0.0f;
		state.air = mc->thePlayer->getAir();
		state.underwater = mc->thePlayer->isInsideOfMaterial(Material::water);
		state.poisoned = mc->thePlayer->isPotionActive(Potion::poison);
		state.hungry = mc->thePlayer->isPotionActive(Potion::hunger);
		state.hardcore = mc->theWorld != nullptr && mc->theWorld->getWorldInfo() != nullptr &&
			mc->theWorld->getWorldInfo()->isHardcoreModeEnabled();
		state.flashHearts = (mc->thePlayer->heartsLife / 3) % 2 == 1 && mc->thePlayer->heartsLife >= 10;
		state.regeneration = mc->thePlayer->isPotionActive(Potion::regeneration);
		state.xpCap = mc->thePlayer->xpBarCap();
		state.xpFilled = state.xpCap > 0 ? static_cast<int_t>(mc->thePlayer->experience * 183.0f) : 0;
		return state;
	}
#endif

	void resetOverlayGLState()
	{
		renderMatrixMode(RenderMatrixMode::Texture);
		renderLoadIdentity();
		renderMatrixMode(RenderMatrixMode::ModelView);

		renderDisable(RenderCapability::Lighting);
		renderDisable(RenderCapability::Fog);
		renderDisable(RenderCapability::CullFace);
		renderDisable(RenderCapability::RescaleNormal);

		renderEnable(RenderCapability::Texture2D);
		renderEnable(RenderCapability::AlphaTest);
		renderEnable(RenderCapability::Blend);
		renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);

		renderEnable(RenderCapability::DepthTest);
		renderDepthFunc(RenderCompare::LessEqual);
		renderDepthMask(true);
		renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	}

	void finishOverlayGLState()
	{
		renderMatrixMode(RenderMatrixMode::Texture);
		renderLoadIdentity();
		renderMatrixMode(RenderMatrixMode::ModelView);

		renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
		renderEnable(RenderCapability::Texture2D);
		renderEnable(RenderCapability::AlphaTest);
		renderDisable(RenderCapability::Blend);
		renderDepthFunc(RenderCompare::LessEqual);
		renderDepthMask(true);
		renderEnable(RenderCapability::DepthTest);
	}
}

// HSB to RGB helper (Java Color.HSBtoRGB equivalent)
static int_t hsbToRgb(float_t hue, float_t sat, float_t bri)
{
	float_t r = bri, g = bri, b = bri;
	if (sat != 0.0f)
	{
		float_t h = (hue - std::floor(hue)) * 6.0f;
		float_t f = h - std::floor(h);
		float_t p = bri * (1.0f - sat);
		float_t q = bri * (1.0f - sat * f);
		float_t t = bri * (1.0f - (sat * (1.0f - f)));
		switch ((int)h)
		{
		case 0: r = bri; g = t;   b = p;   break;
		case 1: r = q;   g = bri; b = p;   break;
		case 2: r = p;   g = bri; b = t;   break;
		case 3: r = p;   g = q;   b = bri; break;
		case 4: r = t;   g = p;   b = bri; break;
		case 5: r = bri; g = p;   b = q;   break;
		}
	}
	int_t ri = (int_t)(r * 255.0f + 0.5f);
	int_t gi = (int_t)(g * 255.0f + 0.5f);
	int_t bi = (int_t)(b * 255.0f + 0.5f);
	return 0xff000000 | (ri << 16) | (gi << 8) | bi;
}

#ifdef PS2_PLATFORM
struct Ps2HudCache
{
	RenderStaticMesh hotbar;
	RenderStaticMesh crosshair;
	RenderStaticMesh status;
	int_t hotbarWidth = -1;
	int_t hotbarHeight = -1;
	int_t hotbarItem = -1;
	int_t crosshairWidth = -1;
	int_t crosshairHeight = -1;
	int_t statusWidth = -1;
	int_t statusHeight = -1;
	bool hotbarValid = false;
	bool crosshairValid = false;
	bool statusValid = false;
	unsigned long long statusSignature = 0;
};
#endif
#ifdef DSI_PLATFORM
// DSi-only status HUD cache. Unlike Ps2HudCache above, this covers only the
// status row (hearts/food/armor/air) -- renderPlayerStatusHudGeometry() was
// re-emitting up to 30-40 independent drawTexturedModalRect() calls every
// single frame (each its own startDrawingQuads()/draw() cycle: 10 armor +
// up to 20 heart quads with flash + 10 food + up to 10 air bubbles), on the
// platform whose own per-draw-call/per-vertex cost is this whole port's
// established bottleneck. PcLegacyHudStatusState/pcLegacyCanCacheHudStatus/
// pcLegacyHudStatusSignature (PcLegacyHudCachePolicy.h) are the same
// platform-agnostic policy PS2/PC_LEGACY already use below -- caching is
// skipped automatically whenever the geometry itself needs to jitter every
// frame (low health flash, hunger shake), so this never freezes a HUD that
// is supposed to be animating.
// Hotbar frame and crosshair added alongside the status row above: same
// per-draw-call cost, much smaller win each (2->1 and 1->1 draws versus the
// status row's 30-40->1), which is why they were left for a later pass when
// the status row was first ported -- ported now since any draw-call cut
// still counts on this platform's own established bottleneck.
// Real-hardware-motivated optimization (not yet confirmed on hardware,
// pending a profiling log): this HUD cache's whole point is cutting draw
// CALLS per frame (the block comment above DsiHudCache), but each one still
// replays through RenderAPI_DSI.cpp's per-vertex float path every frame --
// the exact per-vertex cost WorldRendererDsi.cpp's terrain sections already
// stopped paying via dsiRepackCapturedMeshStep()'s v16/t16 + compiled GX
// FIFO command list (see that function's own comment). These caches never
// called it: Tessellator::finishStaticMesh() (what builds them) only ever
// calls the generic, cross-platform renderStaticMeshCompile(), which never
// repacks on any backend. dsiAdvanceMeshRepack()/DsiMeshRepackState
// (DsiCapturedMeshRepack.h, shared with ModelRenderer.cpp's entity/mob
// geometry) drive the repack across several frames for a mesh already being
// drawn every frame, which the generic one-shot compile call has no way to
// do -- call sites that want it opt in explicitly, the same way
// WorldRendererDsi.cpp already does for terrain.
struct DsiHudCache
{
	RenderStaticMesh hotbar;
	RenderStaticMesh crosshair;
	RenderStaticMesh status;
	int_t hotbarWidth = -1;
	int_t hotbarHeight = -1;
	int_t hotbarItem = -1;
	int_t crosshairWidth = -1;
	int_t crosshairHeight = -1;
	int_t statusWidth = -1;
	int_t statusHeight = -1;
	bool hotbarValid = false;
	bool crosshairValid = false;
	bool statusValid = false;
	unsigned long long statusSignature = 0;

	DsiMeshRepackState hotbarRepack;
	DsiMeshRepackState crosshairRepack;
	DsiMeshRepackState statusRepack;

	// One per hotbar slot -- see DsiGuiItemIconCache.h's own comment for the
	// real-hardware "hudItems" evidence this exists for (6ms/frame average,
	// up to 18% of a 30fps frame, just for these 9 icons redrawn from
	// scratch every frame).
	DsiCachedGuiIcon hotbarItemIcon[9];
};
#endif

RenderItem *GuiIngame::itemRenderer = new RenderItem();

GuiIngame::GuiIngame(Minecraft *minecraft)
	: mc(minecraft)
	, rand(new Random())
	, field_933_a("")
	, updateCounter(0)
	, recordPlaying("")
	, recordPlayingUpFor(0)
	, field_22065_l(false)
	, chatScroll(0)
	, isScrolled(false)
#if PLATFORM_PC_LEGACY
	, pcLegacyHudDisplayLists(0)
	, pcLegacyHudWidth(-1)
	, pcLegacyHudHeight(-1)
	, pcLegacyHotbarItem(-1)
	, pcLegacyHotbarValid(false)
	, pcLegacyCrosshairValid(false)
	, pcLegacyStatusValid(false)
	, pcLegacyStatusSignature(0)
#endif
#ifdef PS2_PLATFORM
	, ps2HudCache(new Ps2HudCache())
#endif
#ifdef DSI_PLATFORM
	, dsiHudCache(new DsiHudCache())
#endif
	, damageGuiPartialTime(0.0f)
	, prevVignetteBrightness(1.0f)
{
#ifdef PS2_PLATFORM
	renderStaticMeshCreate(ps2HudCache->hotbar);
	renderStaticMeshCreate(ps2HudCache->crosshair);
	renderStaticMeshCreate(ps2HudCache->status);
#endif
#ifdef DSI_PLATFORM
	renderStaticMeshCreate(dsiHudCache->hotbar);
	renderStaticMeshCreate(dsiHudCache->crosshair);
	renderStaticMeshCreate(dsiHudCache->status);
#endif
}

GuiIngame::~GuiIngame()
{
#if PLATFORM_PC_LEGACY
	if (pcLegacyHudDisplayLists != 0)
	{
		GLAllocation::deleteDisplayLists(pcLegacyHudDisplayLists);
		pcLegacyHudDisplayLists = 0;
	}
#endif
#ifdef PS2_PLATFORM
	if (ps2HudCache != nullptr)
	{
		renderStaticMeshDestroy(ps2HudCache->hotbar);
		renderStaticMeshDestroy(ps2HudCache->crosshair);
		renderStaticMeshDestroy(ps2HudCache->status);
		delete ps2HudCache;
		ps2HudCache = nullptr;
	}
#endif
#ifdef DSI_PLATFORM
	if (dsiHudCache != nullptr)
	{
		renderStaticMeshDestroy(dsiHudCache->hotbar);
		renderStaticMeshDestroy(dsiHudCache->crosshair);
		renderStaticMeshDestroy(dsiHudCache->status);
		delete dsiHudCache;
		dsiHudCache = nullptr;
	}
#endif
	clearChatMessages();
	delete rand;
	rand = nullptr;
}

#ifdef DSI_PLATFORM
namespace
{
// A block of HUD text captured once into a mesh and replayed by one draw per
// frame: the overlays below formatted their strings (the F3 one converts
// doubles with std::to_string) and drew every glyph through the tessellator on
// every single frame, ~1 ms the player pays just to read the frame rate.
struct DsiTextCache
{
	RenderCapturedMesh mesh;
	bool valid = false;
	std::string key;
	int font = 0;
	unsigned int epoch = 0;
	int stage = 0, cursor = 0, retries = 0;
	std::uint64_t builtUs = 0;
};

// True when the cached block must be (re)built: nothing cached yet, the font
// texture changed, the text key changed, or (refreshUs > 0) it is that old.
bool dsiTextCacheStale(const DsiTextCache &c, FontRenderer *fr, const std::string *key, long long refreshUs)
{
	if (!c.valid || c.font != fr->fontTextureName || c.epoch != RenderEngine::textureEpoch())
		return true;
	if (key != nullptr && c.key != *key)
		return true;
	return refreshUs > 0 &&
		static_cast<long long>(PlatformCompat::getMonotonicMicros() - c.builtUs) >= refreshUs;
}

// After the caller drew into a text batch (fr->beginTextBatch() ... ): stores it.
void dsiTextCacheStore(DsiTextCache &c, FontRenderer *fr, const std::string *key)
{
	c.valid = fr->captureTextBatch(c.mesh);
	c.key = key != nullptr ? *key : std::string();
	c.font = fr->fontTextureName;
	c.epoch = RenderEngine::textureEpoch();
	c.stage = c.cursor = c.retries = 0;
	c.builtUs = PlatformCompat::getMonotonicMicros();
}

// Finishes the repack (a few frames) and draws; false -> caller draws directly.
// Only for a cache that is never drawn while it is being rebuilt (see
// DsiTextOverlay below): a half-repacked mesh is a mix of float and fixed-point
// vertices and draws as garbage.
bool dsiTextCacheDraw(DsiTextCache &c, FontRenderer *fr)
{
	if (c.valid && c.stage < 2)
		(void)dsiRepackCapturedMeshStep(c.mesh, static_cast<int>(fr->fontTextureName), 256, c.stage, c.cursor, c.retries);
	return c.valid && fr->drawCapturedText(c.mesh);
}

// Two buffers: the block on screen (shown) keeps being drawn, untouched, while
// its replacement (pending) is captured and repacked over a few frames; they
// swap once the new one is complete. Rebuilding into the one cache that is also
// being drawn blanked or garbled the text for every frame of the repack, which
// is the flicker the F3 text and the FPS counter showed.
struct DsiTextOverlay
{
	DsiTextCache shown;
	DsiTextCache pending;
	bool building = false;
};

bool dsiTextOverlayCurrent(const DsiTextOverlay &o, FontRenderer *fr)
{
	return o.shown.valid && o.shown.font == fr->fontTextureName && o.shown.epoch == RenderEngine::textureEpoch();
}

// True when the caller must now draw the text into a fresh batch and hand it to
// dsiTextOverlayStore().
bool dsiTextOverlayNeedsBuild(const DsiTextOverlay &o, FontRenderer *fr, const std::string *key, long long refreshUs)
{
	if (o.building)
		return false;
	return dsiTextCacheStale(o.shown, fr, key, refreshUs);
}

void dsiTextOverlayStore(DsiTextOverlay &o, FontRenderer *fr, const std::string *key)
{
	dsiTextCacheStore(o.pending, fr, key);
	o.building = o.pending.valid;
}

// Draws the shown block; false when nothing could be drawn (caller falls back).
bool dsiTextOverlayDraw(DsiTextOverlay &o, FontRenderer *fr)
{
	if (o.building)
	{
		if (o.pending.stage < 2)
			(void)dsiRepackCapturedMeshStep(o.pending.mesh, static_cast<int>(fr->fontTextureName), 256,
				o.pending.stage, o.pending.cursor, o.pending.retries);
		if (o.pending.stage >= 2)
		{
			std::swap(o.shown, o.pending);
			o.pending.valid = false;
			o.building = false;
		}
	}
	return dsiTextOverlayCurrent(o, fr) && fr->drawCapturedText(o.shown.mesh);
}
}
#endif

void GuiIngame::renderFpsOverlay(FontRenderer *fontRenderer)
{
	if (fontRenderer == nullptr || mc == nullptr)
		return;

	std::string fpsLine = mc->debug;
	const std::size_t comma = fpsLine.find(',');
	if (comma != std::string::npos)
		fpsLine.resize(comma);
	if (fpsLine.empty())
		fpsLine = "0 fps";

#ifdef PS2_PLATFORM
	fontRenderer->drawString(fpsLine, 2, 2, 0xe0e0e0);
#elif defined(DSI_PLATFORM)
	static DsiTextOverlay fpsOverlay;
	if (dsiTextOverlayNeedsBuild(fpsOverlay, fontRenderer, &fpsLine, 0))
	{
		fontRenderer->beginTextBatch();
		fontRenderer->drawStringWithShadow(fpsLine, 2, 2, 0xffffff);
		dsiTextOverlayStore(fpsOverlay, fontRenderer, &fpsLine);
	}
	// While the new block is still being prepared the previous one stays on
	// screen; only the very first frames (nothing cached) draw directly.
	if (!dsiTextOverlayDraw(fpsOverlay, fontRenderer))
		fontRenderer->drawStringWithShadow(fpsLine, 2, 2, 0xffffff);
#else
	fontRenderer->drawStringWithShadow(fpsLine, 2, 2, 0xffffff);
#endif
}

void GuiIngame::renderDebugOverlay(FontRenderer *fontRenderer, int_t screenWidth)
{
	renderPushMatrix();
	if (Minecraft::hasPaidCheckTime > 0LL)
		renderTranslate(0.0f, 32.0f, 0.0f);

#ifdef PS2_PLATFORM
	(void)screenWidth;
	const int_t color = 0xe0e0e0;
	fontRenderer->beginTextBatch();
	fontRenderer->drawString("OptiCraft (" + mc->debug + ")", 2, 2, color);
	fontRenderer->drawString(mc->getDebugLine1(), 2, 12, color);
	fontRenderer->drawString(mc->getDebugLine2(), 2, 22, color);
	fontRenderer->drawString(mc->getDebugLine3(), 2, 32, color);

	Runtime &runtime = Runtime::getRuntime();
	const long_t maxMemory = runtime.maxMemory();
	const long_t usedMemory = runtime.totalMemory() - runtime.freeMemory();
	char performanceLine[80];
	std::snprintf(performanceLine, sizeof(performanceLine),
		"CPU:%d%% GPU:%d%% MEM:%lld/%lldMB",
		(int_t)(mc->cpuUsagePercent + 0.5f),
		(int_t)(mc->gpuUsagePercent + 0.5f),
		(long long)(usedMemory / 1024LL / 1024LL),
		(long long)(maxMemory / 1024LL / 1024LL));
	fontRenderer->drawString(performanceLine, 2, 42, color);

	char positionLine[80];
	std::snprintf(positionLine, sizeof(positionLine), "XYZ: %d %d %d",
		MathHelper::floor_double(mc->thePlayer->posX),
		MathHelper::floor_double(mc->thePlayer->posY),
		MathHelper::floor_double(mc->thePlayer->posZ));
	fontRenderer->drawString(positionLine, 2, 52, color);
	fontRenderer->endTextBatch();
#else
#ifdef DSI_PLATFORM
	// Rebuilt ten times a second (it was four: the coordinates lagged behind
	// the player). The lines are strings built from live counters; the
	// coordinates below go through an integer formatter instead of the
	// soft-float double -> text conversion that made this expensive.
	static DsiTextOverlay debugOverlay;
	// The 2D layer over the 3D picture (DsiTopText.h): no polygon per glyph
	// (the text took ~700 of the frame's 2048 and terrain went missing --
	// tester). Written again ten times a second, as the cached text was.
	bool dsiTopText = false;
	if (dsiTopTextAvailable())
	{
		extern unsigned g_dsiModelFrame; // ModelRenderer.cpp, once a frame
		static unsigned lastFrame = 0;
		static std::uint64_t lastBuildUs = 0;
		const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
		const bool fresh = lastFrame + 1 != g_dsiModelFrame && lastFrame != g_dsiModelFrame;
		lastFrame = g_dsiModelFrame;
		if (!fresh && nowUs - lastBuildUs < 100000)
		{
			dsiTopTextKeep();
			renderPopMatrix();
			return;
		}
		lastBuildUs = nowUs;
		const int_t pixelScale = screenWidth > 0 ? mc->displayWidth / screenWidth : 1;
		dsiTopTextBegin(pixelScale);
		dsiTopText = true;
	}
	if (!dsiTopText && !dsiTextOverlayNeedsBuild(debugOverlay, fontRenderer, nullptr, 100000))
	{
		if (dsiTextOverlayDraw(debugOverlay, fontRenderer))
		{
			renderPopMatrix();
			return;
		}
		if (debugOverlay.building)
		{
			// Nothing shown yet and the first block is not ready: skip the frame
			// rather than paying for a direct draw of the whole screen of text.
			renderPopMatrix();
			return;
		}
	}
	if (!dsiTopText)
		fontRenderer->beginTextBatch();
#endif
#ifdef DSI_PLATFORM
	// Console layout: the "OptiCraft (...)" title line stays, and one left-aligned column from the top edge instead of the
	// memory lines on the right running into the left ones and off the screen.
	// Text size unchanged.
	{
		int_t y = 2;
		const int_t step = 10;
		fontRenderer->drawStringWithShadow("OptiCraft (" + mc->debug + ")", 2, y, 0xffffff); y += step;
		fontRenderer->drawStringWithShadow(mc->getDebugLine1(), 2, y, 0xffffff); y += step;
		fontRenderer->drawStringWithShadow(mc->getDebugLine2(), 2, y, 0xffffff); y += step;
		fontRenderer->drawStringWithShadow(mc->getDebugLine3(), 2, y, 0xffffff); y += step;
		fontRenderer->drawStringWithShadow(mc->getDebugLine4(), 2, y, 0xffffff); y += step;
		std::string cpuGpu = "CPU: " + std::to_string((int_t)(mc->cpuUsagePercent + 0.5f)) + "% GPU: "
		    + std::to_string((int_t)(mc->gpuUsagePercent + 0.5f)) + "%";
		fontRenderer->drawStringWithShadow(cpuGpu, 2, y, 0xffffff); y += step;
		Runtime &rt = Runtime::getRuntime();
		const long_t maxMem = rt.maxMemory();
		const long_t totalMem = rt.totalMemory();
		const long_t usedMem = totalMem - rt.freeMemory();
		drawString(fontRenderer, "Used memory: " + std::to_string((usedMem * 100LL) / maxMem) + "% ("
		    + std::to_string(usedMem / 1024LL / 1024LL) + "MB) of " + std::to_string(maxMem / 1024LL / 1024LL) + "MB",
		    2, y, 0xe0e0e0); y += step;
		drawString(fontRenderer, "Allocated memory: " + std::to_string((totalMem * 100LL) / maxMem) + "% ("
		    + std::to_string(totalMem / 1024LL / 1024LL) + "MB)", 2, y, 0xe0e0e0); y += step;
		{
			// One multiply and integer text per axis (3 decimals) instead of
			// std::to_string(double)'s %f.
			auto coord = [](const char *label, double v) -> std::string
			{
				long_t scaled = static_cast<long_t>(v * 1000.0);
				const bool neg = scaled < 0;
				if (neg)
					scaled = -scaled;
				char buf[40];
				std::snprintf(buf, sizeof(buf), "%s%s%ld.%03ld", label, neg ? "-" : "", (long)(scaled / 1000),
				    (long)(scaled % 1000));
				return buf;
			};
			drawString(fontRenderer, coord("x: ", mc->thePlayer->posX), 2, y, 0xe0e0e0); y += step;
			drawString(fontRenderer, coord("y: ", mc->thePlayer->posY), 2, y, 0xe0e0e0); y += step;
			drawString(fontRenderer, coord("z: ", mc->thePlayer->posZ), 2, y, 0xe0e0e0); y += step;
		}
		drawString(fontRenderer, "f: " + std::to_string(MathHelper::floor_float((mc->thePlayer->rotationYaw * 4.0f) / 360.0f + 0.5f) & 3), 2, y, 0xe0e0e0);
	}
#else
	fontRenderer->drawStringWithShadow("OptiCraft (" + mc->debug + ")", 2, 2, 0xffffff);
	fontRenderer->drawStringWithShadow(mc->getDebugLine1(), 2, 12, 0xffffff);
	fontRenderer->drawStringWithShadow(mc->getDebugLine2(), 2, 22, 0xffffff);
	fontRenderer->drawStringWithShadow(mc->getDebugLine3(), 2, 32, 0xffffff);
	fontRenderer->drawStringWithShadow(mc->getDebugLine4(), 2, 42, 0xffffff);
	std::string cpuGpuLine = "CPU: " + std::to_string((int_t)(mc->cpuUsagePercent + 0.5f)) + "% GPU: "
	    + std::to_string((int_t)(mc->gpuUsagePercent + 0.5f)) + "%";
	fontRenderer->drawStringWithShadow(cpuGpuLine, 2, 52, 0xffffff);
	Runtime &runtime = Runtime::getRuntime();
	long_t maxMemory = runtime.maxMemory();
	long_t totalMemory = runtime.totalMemory();
	long_t freeMemory = runtime.freeMemory();
	long_t usedMemory = totalMemory - freeMemory;
	std::string memoryUsed = "Used memory: " + std::to_string((usedMemory * 100LL) / maxMemory) + "% ("
	    + std::to_string(usedMemory / 1024LL / 1024LL) + "MB) of "
	    + std::to_string(maxMemory / 1024LL / 1024LL) + "MB";
	drawString(fontRenderer, memoryUsed, screenWidth - fontRenderer->getStringWidth(memoryUsed) - 2, 2, 0xe0e0e0);
	std::string memoryAllocated = "Allocated memory: " + std::to_string((totalMemory * 100LL) / maxMemory) + "% ("
	    + std::to_string(totalMemory / 1024LL / 1024LL) + "MB)";
	drawString(fontRenderer, memoryAllocated, screenWidth - fontRenderer->getStringWidth(memoryAllocated) - 2, 12, 0xe0e0e0);
	drawString(fontRenderer, "x: " + std::to_string(mc->thePlayer->posX), 2, 64, 0xe0e0e0);
	drawString(fontRenderer, "y: " + std::to_string(mc->thePlayer->posY), 2, 72, 0xe0e0e0);
	drawString(fontRenderer, "z: " + std::to_string(mc->thePlayer->posZ), 2, 80, 0xe0e0e0);
	drawString(fontRenderer, "f: " + std::to_string(MathHelper::floor_float((mc->thePlayer->rotationYaw * 4.0f) / 360.0f + 0.5f) & 3), 2, 88, 0xe0e0e0);
#endif
#ifdef DSI_PLATFORM
	if (dsiTopText)
	{
		dsiTopTextEnd();
		renderPopMatrix();
		return;
	}
	dsiTextOverlayStore(debugOverlay, fontRenderer, nullptr);
	(void)dsiTextOverlayDraw(debugOverlay, fontRenderer);
#endif
#ifdef WII_PLATFORM
	drawString(fontRenderer, platformInputDebugLine(), 2, 96, 0xe0e0e0);
	WorldClient *multiplayerWorld = dynamic_cast<WorldClient *>(mc->theWorld);
	if (multiplayerWorld != nullptr)
	{
		char multiplayerLine[112];
		std::snprintf(multiplayerLine, sizeof(multiplayerLine),
			"MP cache:%zu %zuKB ev:%lu pr:%lu pend:%zu ov:%lu",
			multiplayerWorld->getDeferredChunkCount(),
			multiplayerWorld->getDeferredChunkBytes() / 1024u,
			(unsigned long)multiplayerWorld->getDeferredChunkEvictions(),
			(unsigned long)multiplayerWorld->getDeferredChunkPromotions(),
			multiplayerWorld->getDeferredPromotionPendingCount(),
			(unsigned long)multiplayerWorld->getDeferredChunkBudgetOverflows());
		drawString(fontRenderer, multiplayerLine, 2, 106, 0xe0e0e0);

		EntityClientPlayerMP *multiplayerPlayer = MP_PLAYER_CAST(mc->thePlayer);
		NetClientHandler *handler = multiplayerPlayer != nullptr ? multiplayerPlayer->sendQueue : nullptr;
		NetworkManager *networkManager = handler != nullptr ? handler->getNetworkManager() : nullptr;
		if (handler != nullptr && networkManager != nullptr)
		{
			char packetLine[112];
			std::snprintf(packetLine, sizeof(packetLine),
				"NET 50+:%lu 50-:%lu 51:%lu q:%zu/%zuKB",
				handler->getPreChunkLoadCount(),
				handler->getPreChunkUnloadCount(),
				handler->getMapChunkCount(),
				networkManager->getReadQueuePacketCount(),
				networkManager->getReadQueueByteLength() / 1024u);
			drawString(fontRenderer, packetLine, 2, 116, 0xe0e0e0);

			char socketLine[112];
			std::snprintf(socketLine, sizeof(socketLine),
				"TCP rx:%zuKB tx:%zuKB rd:%d wr:%d",
				networkManager->getSocketReceivedByteCount() / 1024u,
				networkManager->getSocketSentByteCount() / 1024u,
				networkManager->isReadThreadActive() ? 1 : 0,
				networkManager->isWriteThreadActive() ? 1 : 0);
			drawString(fontRenderer, socketLine, 2, 126, 0xe0e0e0);
		}
	}
#endif
#endif
	renderPopMatrix();
}

void GuiIngame::renderBossHealth()
{
	EntityDragon* dragon = RenderDragon::entityDragon;
	if (dragon == nullptr)
		return;

	RenderDragon::entityDragon = nullptr;
	FontRenderer* fontRenderer = mc->fontRenderer;
	ScaledResolution resolution(mc->gameSettings, mc->displayWidth, mc->displayHeight);
	const int_t screenWidth = resolution.getScaledWidth();
	constexpr int_t barWidth = 182;
	const int_t x = screenWidth / 2 - barWidth / 2;
	const int_t maxHealth = dragon->getMaxHealth();
	const int_t filled = maxHealth > 0
		? static_cast<int_t>(static_cast<float>(dragon->func_41010_ax()) / static_cast<float>(maxHealth) * static_cast<float>(barWidth + 1))
		: 0;
	constexpr int_t y = 12;

	drawTexturedModalRect(x, y, 0, 74, barWidth, 5);
	drawTexturedModalRect(x, y, 0, 74, barWidth, 5);
	if (filled > 0)
		drawTexturedModalRect(x, y, 0, 79, filled, 5);

	// Literal, so its measured width is a one-time compile-time-equivalent
	// constant, not something to remeasure every frame this bar is shown.
	static const std::string name = "Boss health";
	static const int_t nameHalfWidth = fontRenderer->getStringWidth(name) / 2;
	fontRenderer->drawStringWithShadow(name, screenWidth / 2 - nameHalfWidth, y - 10, 0xff00ff);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	// Cached per the same reasoning as renderGameOverlay()'s gui.png lookup
	// above: this runs every frame a boss health bar is shown.
	static CachedTextureId cachedIconsTextureId;
	renderBindTexture(cachedIconsTextureId.get(mc->renderEngine, "/gui/icons.png"));
}

void GuiIngame::renderPlayerStatusHudGeometry(int_t sw, int_t sh, Tessellator *captureTessellator)
{
	// layer 0 (the default) is an icon's "empty"/background art; layer 1+ is
	// something drawn on top of it at the exact same screen position -- the
	// xp/food bars' "filled" overlay, or (stacking up to layer 2) the health
	// row's flash-previous-health and current-health overlays, which can
	// both fire for the same heart index. On real GL hardware (PC/PS2/WII)
	// this needs nothing extra: GL_LEQUAL already accepts a same-depth
	// fragment. DS/DSi has no combined less-or-equal mode and no way to
	// disable depth testing at all (RenderAPI_DSI.cpp's renderEnable/
	// renderDisable(RenderCapability::DepthTest) are both unconditional
	// no-ops on that backend, and renderDepthFunc() only has strictly-less
	// or strictly-equal to offer -- see its own comment), so an overlay
	// drawn a moment after its own background at an identical Z cannot rely
	// on depth STATE to show through under the hardware's LESS default; it
	// needs a genuinely nearer Z instead. "Nearer" here means a LARGER
	// zLevel, not smaller: EntityRenderer.cpp's setupOverlayRendering()
	// loads an ortho projection (near=1000, far=3000) and then translates
	// the modelview by (0,0,-2000), so a vertex's view-space Z is
	// zLevel - 2000 -- increasing zLevel moves that less negative, i.e.
	// closer to the near plane, i.e. nearer the camera. (First shipped with
	// the sign backwards -- zLevel MINUS the per-layer step -- which moved
	// every overlay further away instead of nearer, so it failed the LESS
	// test exactly like the un-nudged original bug; confirmed wrong via a
	// real-hardware report of hearts/food still black after that build.)
	// The nudge is far smaller than any real zLevel gap this codebase
	// relies on for draw order elsewhere (GuiIngame.cpp itself uses
	// +-100.0f a few hundred lines down), comfortably inside the DS depth
	// buffer's precision at these ortho HUD ranges.
	auto emitRect = [&](int_t x, int_t y, int_t texX, int_t texY, int_t w, int_t h, int_t layer = 0)
	{
#if defined(DSI_PLATFORM)
		const float_t drawZLevel = zLevel + 0.1f * static_cast<float_t>(layer);
#else
		const float_t drawZLevel = zLevel;
		(void)layer;
#endif
		if (captureTessellator != nullptr)
		{
			appendTexturedModalRect(*captureTessellator, drawZLevel, x, y, texX, texY, w, h);
			return;
		}
		const float_t savedZLevel = zLevel;
		zLevel = drawZLevel;
		drawTexturedModalRect(x, y, texX, texY, w, h);
		zLevel = savedZLevel;
	};

	bool flashHearts = (mc->thePlayer->heartsLife / 3) % 2 == 1;
	if (mc->thePlayer->heartsLife < 10)
		flashHearts = false;
	const int_t health = mc->thePlayer->health;
	const int_t prevHealth = mc->thePlayer->prevHealth;
	const int_t seed = JavaArithmetic::intFromBits(static_cast<uint_t>(updateCounter) * 0x4c627u);
	rand->setSeed(static_cast<long_t>(seed));
	const int_t left = sw / 2 - 91;
	const int_t right = sw / 2 + 91;
	const int_t xpCap = mc->thePlayer->xpBarCap();
	if (xpCap > 0)
	{
		constexpr int_t XP_BAR_WIDTH = 182;
		const int_t filled = static_cast<int_t>(mc->thePlayer->experience * static_cast<float_t>(XP_BAR_WIDTH + 1));
		const int_t xpY = sh - 32 + 3;
		emitRect(left, xpY, 0, 64, XP_BAR_WIDTH, 5);
		if (filled > 0)
			emitRect(left, xpY, 0, 69, filled, 5, 1);
	}

	const int_t healthY = sh - 39;
	const int_t armorY = healthY - 10;
	const int_t armor = mc->thePlayer->getPlayerArmorValue();
	const int_t regenerationHeart = mc->thePlayer->isPotionActive(Potion::regeneration) ? updateCounter % 25 : -1;
	const bool hardcore = mc->theWorld != nullptr && mc->theWorld->getWorldInfo() != nullptr
		&& mc->theWorld->getWorldInfo()->isHardcoreModeEnabled();

	for (int_t index = 0; index < 10; ++index)
	{
		if (armor > 0)
		{
			const int_t armorX = left + index * 8;
			if (index * 2 + 1 < armor)  emitRect(armorX, armorY, 34, 9, 9, 9);
			if (index * 2 + 1 == armor) emitRect(armorX, armorY, 25, 9, 9, 9);
			if (index * 2 + 1 > armor)  emitRect(armorX, armorY, 16, 9, 9, 9);
		}

		int_t heartTextureX = 16;
		if (mc->thePlayer->isPotionActive(Potion::poison))
			heartTextureX += 36;
		const int_t flash = flashHearts ? 1 : 0;
		const int_t hx = left + index * 8;
		int_t hy = healthY;
		if (health <= 4)
			hy += rand->nextInt(2);
		if (index == regenerationHeart)
			hy -= 2;
		const int_t hardcoreRow = hardcore ? 5 : 0;

		emitRect(hx, hy, 16 + flash * 9, 9 * hardcoreRow, 9, 9);
		if (flashHearts)
		{
			if (index * 2 + 1 < prevHealth)  emitRect(hx, hy, heartTextureX + 54, 9 * hardcoreRow, 9, 9, 1);
			if (index * 2 + 1 == prevHealth) emitRect(hx, hy, heartTextureX + 63, 9 * hardcoreRow, 9, 9, 1);
		}
		if (index * 2 + 1 < health)  emitRect(hx, hy, heartTextureX + 36, 9 * hardcoreRow, 9, 9, 2);
		if (index * 2 + 1 == health) emitRect(hx, hy, heartTextureX + 45, 9 * hardcoreRow, 9, 9, 2);
	}

	FoodStats *foodStats = mc->thePlayer->getFoodStats();
	const int_t foodLevel = foodStats != nullptr ? foodStats->getFoodLevel() : 20;
	const float_t saturation = foodStats != nullptr ? foodStats->getSaturationLevel() : 5.0f;
	for (int_t index = 0; index < 10; ++index)
	{
		int_t fy = healthY;
		int_t foodTextureX = 16;
		int_t backgroundOffset = 0;
		if (mc->thePlayer->isPotionActive(Potion::hunger))
		{
			foodTextureX += 36;
			backgroundOffset = 13;
		}
		if (saturation <= 0.0f && updateCounter % (foodLevel * 3 + 1) == 0)
			fy = healthY + (rand->nextInt(3) - 1);
		const int_t fx = right - index * 8 - 9;
		emitRect(fx, fy, 16 + backgroundOffset * 9, 27, 9, 9);
		if (index * 2 + 1 < foodLevel)  emitRect(fx, fy, foodTextureX + 36, 27, 9, 9, 1);
		if (index * 2 + 1 == foodLevel) emitRect(fx, fy, foodTextureX + 45, 27, 9, 9, 1);
	}

	if (mc->thePlayer->isInsideOfMaterial(Material::water))
	{
		const int_t air = mc->thePlayer->getAir();
		const int_t full = JavaArithmetic::floatToInt(std::ceil((static_cast<float_t>(air - 2) * 10.0f) / 300.0f));
		const int_t empty = JavaArithmetic::floatToInt(std::ceil((static_cast<float_t>(air) * 10.0f) / 300.0f)) - full;
		for (int_t index = 0; index < full + empty; ++index)
		{
			const int_t ax = right - index * 8 - 9;
			if (index < full)
				emitRect(ax, armorY, 16, 18, 9, 9);
			else
				emitRect(ax, armorY, 25, 18, 9, 9);
		}
	}
}

void GuiIngame::renderPlayerStatusHudUncached(int_t sw, int_t sh)
{
	renderPlayerStatusHudGeometry(sw, sh, nullptr);
}

#if PLATFORM_PC_LEGACY
void GuiIngame::pcLegacyEnsureHudCacheLists(int_t sw, int_t sh)
{
#if PC_LEGACY_HUD_DISPLAY_LIST_CACHE
	if (pcLegacyHudDisplayLists == 0)
		pcLegacyHudDisplayLists = GLAllocation::generateDisplayLists(3);

	if (pcLegacyHudWidth != sw || pcLegacyHudHeight != sh)
	{
		pcLegacyHudWidth = sw;
		pcLegacyHudHeight = sh;
		pcLegacyHotbarValid = false;
		pcLegacyCrosshairValid = false;
		pcLegacyStatusValid = false;
	}
#else
	(void)sw;
	(void)sh;
#endif
}

void GuiIngame::pcLegacyRenderHotbarFrame(int_t sw, int_t sh, int_t currentItem)
{
#if PC_LEGACY_HUD_DISPLAY_LIST_CACHE
	pcLegacyEnsureHudCacheLists(sw, sh);
	if (pcLegacyHudDisplayLists != 0)
	{
		if (!pcLegacyHotbarValid || pcLegacyHotbarItem != currentItem)
		{
			pcLegacyHotbarItem = currentItem;
			renderBeginDisplayList(pcLegacyHudDisplayLists);
			zLevel = -90.0f;
			drawTexturedModalRect(sw / 2 - 91, sh - 22, 0, 0, 182, 22);
			drawTexturedModalRect((sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
			renderEndDisplayList();
			pcLegacyHotbarValid = true;
		}
		renderCallDisplayList(pcLegacyHudDisplayLists);
		return;
	}
#endif
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 91, sh - 22, 0, 0, 182, 22);
	drawTexturedModalRect((sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
}

void GuiIngame::pcLegacyRenderCrosshair(int_t sw, int_t sh)
{
#if PC_LEGACY_HUD_DISPLAY_LIST_CACHE
	pcLegacyEnsureHudCacheLists(sw, sh);
	if (pcLegacyHudDisplayLists != 0)
	{
		if (!pcLegacyCrosshairValid)
		{
			renderBeginDisplayList(pcLegacyHudDisplayLists + 1);
			drawTexturedModalRect(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
			renderEndDisplayList();
			pcLegacyCrosshairValid = true;
		}
		renderCallDisplayList(pcLegacyHudDisplayLists + 1);
		return;
	}
#endif
	drawTexturedModalRect(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
}

void GuiIngame::pcLegacyRenderPlayerStatusHud(int_t sw, int_t sh)
{
#if PC_LEGACY_HUD_DISPLAY_LIST_CACHE
	const PcLegacyHudStatusState state = makeHudStatusState(mc);

	if (pcLegacyCanCacheHudStatus(state))
	{
		pcLegacyEnsureHudCacheLists(sw, sh);
		const unsigned long long signature = static_cast<unsigned long long>(pcLegacyHudStatusSignature(state));
		if (pcLegacyHudDisplayLists != 0)
		{
			if (!pcLegacyStatusValid || pcLegacyStatusSignature != signature)
			{
				pcLegacyStatusSignature = signature;
				renderBeginDisplayList(pcLegacyHudDisplayLists + 2);
				renderPlayerStatusHudUncached(sw, sh);
				renderEndDisplayList();
				pcLegacyStatusValid = true;
			}
			renderCallDisplayList(pcLegacyHudDisplayLists + 2);
			return;
		}
	}
	else
	{
		pcLegacyStatusValid = false;
	}
#endif
	renderPlayerStatusHudUncached(sw, sh);
}
#endif

#ifdef PS2_PLATFORM
void GuiIngame::ps2RenderHotbarFrame(int_t sw, int_t sh, int_t currentItem)
{
	Ps2HudCache &cache = *ps2HudCache;
	const bool needsCompile = !cache.hotbarValid || cache.hotbarWidth != sw ||
		cache.hotbarHeight != sh || cache.hotbarItem != currentItem;
	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		appendTexturedModalRect(tessellator, zLevel, sw / 2 - 91, sh - 22, 0, 0, 182, 22);
		appendTexturedModalRect(tessellator, zLevel,
			(sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
		cache.hotbarValid = tessellator.finishStaticMesh(cache.hotbar);
		if (cache.hotbarValid)
		{
			cache.hotbarWidth = sw;
			cache.hotbarHeight = sh;
			cache.hotbarItem = currentItem;
		}
	}

	if (cache.hotbarValid && renderStaticMeshDraw(cache.hotbar))
		return;

	cache.hotbarValid = false;
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 91, sh - 22, 0, 0, 182, 22);
	drawTexturedModalRect((sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
}

void GuiIngame::ps2RenderCrosshair(int_t sw, int_t sh)
{
	Ps2HudCache &cache = *ps2HudCache;
	const bool needsCompile = !cache.crosshairValid || cache.crosshairWidth != sw || cache.crosshairHeight != sh;
	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		appendTexturedModalRect(tessellator, zLevel, sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
		cache.crosshairValid = tessellator.finishStaticMesh(cache.crosshair);
		if (cache.crosshairValid)
		{
			cache.crosshairWidth = sw;
			cache.crosshairHeight = sh;
		}
	}

	if (cache.crosshairValid && renderStaticMeshDraw(cache.crosshair))
		return;

	cache.crosshairValid = false;
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
}

void GuiIngame::ps2RenderPlayerStatusHud(int_t sw, int_t sh)
{
	Ps2HudCache &cache = *ps2HudCache;
	const PcLegacyHudStatusState state = makeHudStatusState(mc);
	if (!pcLegacyCanCacheHudStatus(state))
	{
		cache.statusValid = false;
		renderPlayerStatusHudUncached(sw, sh);
		return;
	}

	const unsigned long long signature = static_cast<unsigned long long>(pcLegacyHudStatusSignature(state));
	const bool needsCompile = !cache.statusValid || cache.statusWidth != sw || cache.statusHeight != sh ||
		cache.statusSignature != signature;
	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		renderPlayerStatusHudGeometry(sw, sh, &tessellator);
		cache.statusValid = tessellator.finishStaticMesh(cache.status);
		if (cache.statusValid)
		{
			cache.statusWidth = sw;
			cache.statusHeight = sh;
			cache.statusSignature = signature;
		}
	}

	if (cache.statusValid && renderStaticMeshDraw(cache.status))
		return;

	cache.statusValid = false;
	renderPlayerStatusHudUncached(sw, sh);
}
#endif
#ifdef DSI_PLATFORM
void GuiIngame::dsiRenderHotbarFrame(int_t sw, int_t sh, int_t currentItem)
{
	DsiHudCache &cache = *dsiHudCache;
	const bool needsCompile = !cache.hotbarValid || cache.hotbarWidth != sw ||
		cache.hotbarHeight != sh || cache.hotbarItem != currentItem;

	// The selected-slot highlight quad sits directly over the frame quad
	// underneath it, and used to share its exact zLevel -- fine back when
	// RenderAPI_DSI.cpp's renderDepthFunc() no-op left the hardware's LESS
	// default effectively disabled, but not with that function actually
	// driving the depth test now (see its own comment). DS/DSi has only
	// strictly-less or strictly-equal, and no way to disable depth testing
	// at all (renderEnable/renderDisable(RenderCapability::DepthTest) are
	// both unconditional no-ops on this backend), so a same-Z overlay drawn
	// a moment after its own background cannot rely on depth STATE to show
	// through -- it needs a genuinely nearer Z instead. "Nearer" means a
	// LARGER zLevel here, not smaller -- see renderPlayerStatusHudGeometry()'s
	// identical comment for the sign derivation (EntityRenderer.cpp's
	// setupOverlayRendering() translates the modelview by (0,0,-2000), so
	// increasing zLevel moves a vertex's view-space Z closer to the near
	// plane). First shipped negative, which moved the highlight further
	// away instead of nearer -- fixed alongside the same bug in
	// renderPlayerStatusHudGeometry() (real-hardware report: hearts/food
	// still black after that build). This nudge is far smaller than any
	// real zLevel gap this codebase relies on for draw order elsewhere
	// (this same file uses +-100.0f a few functions down), comfortably
	// inside the DS depth buffer's precision at these ortho HUD ranges.
	constexpr float_t kDsiOverlayZNudge = 0.1f;

	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		appendTexturedModalRect(tessellator, zLevel, sw / 2 - 91, sh - 22, 0, 0, 182, 22);
		appendTexturedModalRect(tessellator, zLevel + kDsiOverlayZNudge,
			(sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
		cache.hotbarValid = tessellator.finishStaticMesh(cache.hotbar);
		if (cache.hotbarValid)
		{
			cache.hotbarWidth = sw;
			cache.hotbarHeight = sh;
			cache.hotbarItem = currentItem;
		}
	}

	if (cache.hotbarValid)
		dsiAdvanceMeshRepack(cache.hotbarRepack, cache.hotbar, needsCompile);

	if (cache.hotbarValid && renderStaticMeshDraw(cache.hotbar))
		return;

	cache.hotbarValid = false;
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 91, sh - 22, 0, 0, 182, 22);
	zLevel += kDsiOverlayZNudge;
	drawTexturedModalRect((sw / 2 - 91 - 1) + currentItem * 20, sh - 23, 0, 22, 24, 22);
	zLevel -= kDsiOverlayZNudge;
}

void GuiIngame::dsiRenderCrosshair(int_t sw, int_t sh)
{
	DsiHudCache &cache = *dsiHudCache;
	const bool needsCompile = !cache.crosshairValid || cache.crosshairWidth != sw || cache.crosshairHeight != sh;
	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		appendTexturedModalRect(tessellator, zLevel, sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
		cache.crosshairValid = tessellator.finishStaticMesh(cache.crosshair);
		if (cache.crosshairValid)
		{
			cache.crosshairWidth = sw;
			cache.crosshairHeight = sh;
		}
	}

	if (cache.crosshairValid)
		dsiAdvanceMeshRepack(cache.crosshairRepack, cache.crosshair, needsCompile);

	if (cache.crosshairValid && renderStaticMeshDraw(cache.crosshair))
		return;

	cache.crosshairValid = false;
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
}

void GuiIngame::dsiRenderPlayerStatusHud(int_t sw, int_t sh)
{
	DsiHudCache &cache = *dsiHudCache;
	const PcLegacyHudStatusState state = makeHudStatusState(mc);

	// The same-zLevel background+overlay stacking every bar in this row does
	// (xp/heart/food) is handled inside renderPlayerStatusHudGeometry()
	// itself now -- see its own comment -- via a small per-layer Z nudge,
	// not by touching depth state here. Depth testing can't actually be
	// turned off on this backend anyway (RenderAPI_DSI.cpp's
	// renderEnable/renderDisable(RenderCapability::DepthTest) are both
	// unconditional no-ops there).
	// The animated cases (shaking hearts at low health, regeneration, the
	// food shake at zero saturation, flashing hearts) move with the HUD's
	// tick counter -- their jitter is seeded from updateCounter -- never
	// within a tick: the row is rebuilt once a tick then (20 a second), not
	// drawn from scratch every frame (1.2 ms a frame in survival, log b65d6eb3).
	//
	// Only ticks whose geometry really differs rebuild it. The jitter is a pure
	// function of updateCounter, and renderPlayerStatusHudGeometry() only draws
	// random numbers for the low-health shake (health <= 4) and on the food
	// shake's own ticks (saturation <= 0 and updateCounter % (food * 3 + 1) ==
	// 0); the regeneration bounce moves with updateCounter % 25. Every other
	// tick the row is the same rects as the last one: with saturation spent --
	// most of any survival session -- the row was rebuilt 20 times a second
	// for a shake that comes once every foodLevel * 3 + 1 ticks (hudStatus 2.5
	// ms a frame on average on the DS, log e60524a9).
	unsigned long long signature = static_cast<unsigned long long>(pcLegacyHudStatusSignature(state));
	const bool tickJitter = state.health <= 4 || state.regeneration ||
		(!state.saturationPositive && updateCounter % (state.foodLevel * 3 + 1) == 0);
	if (tickJitter)
		signature ^= (static_cast<unsigned long long>(static_cast<unsigned>(updateCounter)) + 1ull) * 0x9E3779B97F4A7C15ull;
	const bool needsCompile = !cache.statusValid || cache.statusWidth != sw || cache.statusHeight != sh ||
		cache.statusSignature != signature;
	if (needsCompile)
	{
		Tessellator &tessellator = Tessellator::instance;
		zLevel = -90.0f;
		tessellator.startDrawingQuads();
		renderPlayerStatusHudGeometry(sw, sh, &tessellator);
		cache.statusValid = tessellator.finishStaticMesh(cache.status);
		if (cache.statusValid)
		{
			cache.statusWidth = sw;
			cache.statusHeight = sh;
			cache.statusSignature = signature;
		}
	}

	if (cache.statusValid)
		dsiAdvanceMeshRepack(cache.statusRepack, cache.status, needsCompile);

	if (cache.statusValid && renderStaticMeshDraw(cache.status))
		return;

	cache.statusValid = false;
	renderPlayerStatusHudUncached(sw, sh);
}
#endif

void GuiIngame::renderGameOverlay(float_t partialTick, bool showDebug, int_t mouseX, int_t mouseY, const ScaledResolution &sr)
{
	DSI_PHASE(kDsiPhHud);
	int_t sw = sr.getScaledWidth();
	int_t sh = sr.getScaledHeight();
	FontRenderer *fr = mc->fontRenderer;

#if PLATFORM_PROFILE_RENDER_PHASES && defined(DSI_PLATFORM) && DSI_BOTTOM_SCREEN_HOTBAR
	const std::uint32_t cycHudFx = platformProfileRenderPhaseBegin();
#endif
	mc->entityRenderer->setupOverlayRendering(sr);
	resetOverlayGLState();

#ifndef DSI_PLATFORM
	// DSi: the vignette is a multiplicative blend (ZERO, ONE_MINUS_SRC_COLOR)
	// the DS 3D engine has no equivalent for -- it came out as a dark layer
	// over the whole screen as soon as Fancy graphics was switched on.
	if (Minecraft::isFancyGraphicsEnabled())
		renderVignette(mc->thePlayer->getEntityBrightness(partialTick), sw, sh);
#endif

	ItemStack *helmet = mc->thePlayer->inventory->armorItemInSlot(3);
	if (!mc->gameSettings->thirdPersonView && helmet != nullptr && helmet->itemID == Block::pumpkin->blockID)
		renderPumpkinBlur(sw, sh);

	float_t portalIntensity = mc->thePlayer->prevTimeInPortal
	    + (mc->thePlayer->timeInPortal - mc->thePlayer->prevTimeInPortal) * partialTick;
	if (!mc->thePlayer->isPotionActive(Potion::confusion) && portalIntensity > 0.0f)
		renderPortalOverlay(portalIntensity, sw, sh);

	// Las entidades pueden dejar GL_BLEND, GL_COLOR, matriz de textura o blend func
	// en un estado no apto para 2D. Reiniciar aca evita hotbar verde/transparente.
	resetOverlayGLState();

	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	// Cached rather than looked up fresh every frame -- see CachedTextureId's
	// own comment (RenderEngine.h) for why this re-resolves itself instead of
	// keeping a bare id forever. renderGameOverlay() runs every frame during
	// gameplay, so both HUD texture ids below were each paying for a
	// std::string temporary + hash-map lookup (RenderEngine::getTexture())
	// unconditionally.
	static CachedTextureId cachedGuiTextureId;
	renderBindTexture(cachedGuiTextureId.get(mc->renderEngine, "/gui/gui.png"));
	InventoryPlayer *inv = mc->thePlayer->inventory;
	const int_t hudBottomInset = mc->gameSettings->legacyUI ? legacyHudBottomInset() : 0;
	const int_t hudHeight = sh - hudBottomInset;
#if PLATFORM_PC_LEGACY
	pcLegacyRenderHotbarFrame(sw, hudHeight, inv->currentItem);
#elif defined(PS2_PLATFORM)
	ps2RenderHotbarFrame(sw, hudHeight, inv->currentItem);
#elif defined(DSI_PLATFORM)
#if DSI_BOTTOM_SCREEN_HOTBAR
	// Drawn on the bottom screen instead -- see DsiBottomHotbar.h.
	(void)inv;
#if PLATFORM_PROFILE_RENDER_PHASES
	platformProfileRenderPhaseEnd(cycHudFx, PlatformRenderPhase::HudFx);
	const std::uint32_t cycHudHotbar = platformProfileRenderPhaseBegin();
#endif
	{ DSI_PHASE(kDsiPhBottom); dsiBottomHotbarFrame(mc); }
#if PLATFORM_PROFILE_RENDER_PHASES
	platformProfileRenderPhaseEnd(cycHudHotbar, PlatformRenderPhase::HudHotbar);
	const std::uint32_t cycHudStatus = platformProfileRenderPhaseBegin();
#endif
#else
	dsiRenderHotbarFrame(sw, hudHeight, inv->currentItem);
#endif
#else
	zLevel = -90.0f;
	drawTexturedModalRect(sw / 2 - 91, hudHeight - 22, 0,  0, 182, 22);
	drawTexturedModalRect((sw / 2 - 91 - 1) + inv->currentItem * 20, hudHeight - 22 - 1, 0, 22, 24, 22);
#endif

	static CachedTextureId cachedIconsTextureId;
	renderBindTexture(cachedIconsTextureId.get(mc->renderEngine, "/gui/icons.png"));
	renderEnable(RenderCapability::Blend);
	renderBlendFunc(RenderBlendFactor::OneMinusDstColor, RenderBlendFactor::OneMinusSrcColor);
#if PLATFORM_PC_LEGACY
	pcLegacyRenderCrosshair(sw, sh);
#elif defined(PS2_PLATFORM)
	ps2RenderCrosshair(sw, sh);
#elif defined(DSI_PLATFORM)
	dsiRenderCrosshair(sw, sh);
#else
	drawTexturedModalRect(sw / 2 - 7, sh / 2 - 7, 0, 0, 16, 16);
#endif
	renderDisable(RenderCapability::Blend);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);

	renderBossHealth();

	if (mc->playerController->shouldDrawHUD())
	{
#if PLATFORM_PC_LEGACY
		pcLegacyRenderPlayerStatusHud(sw, hudHeight);
#elif defined(PS2_PLATFORM)
		ps2RenderPlayerStatusHud(sw, hudHeight);
#elif defined(DSI_PLATFORM)
#if DSI_BOTTOM_SCREEN_HOTBAR
		// Hearts/armour/food/xp sit 22px above the hotbar in vanilla's layout;
		// with the hotbar on the bottom screen that row moves down into the
		// space it left, to the bottom edge of the top screen.
		dsiRenderPlayerStatusHud(sw, hudHeight + DSI_STATUS_ROW_Y); // 22 = the hotbar's old row; more = lower
#else
		dsiRenderPlayerStatusHud(sw, hudHeight);
#endif
#else
		renderPlayerStatusHudUncached(sw, hudHeight);
#endif
	}

	renderDisable(RenderCapability::Blend);
#if PLATFORM_PROFILE_RENDER_PHASES && defined(DSI_PLATFORM) && DSI_BOTTOM_SCREEN_HOTBAR
	platformProfileRenderPhaseEnd(cycHudStatus, PlatformRenderPhase::HudStatus);
#endif
	renderEnable(RenderCapability::RescaleNormal);
#if PLATFORM_PROFILE_RENDER_PHASES
	const std::uint32_t cycHudItems = platformProfileRenderPhaseBegin();
#endif
#if PLATFORM_GUI_FORCE_DEPTH_DISABLED
	// Bracketing this loop the same way GuiContainer::drawScreen() already
	// brackets its own 3D item-icon draws (see its identical comment) is
	// CORRECT and needed on PS2/WII, where these three calls are real state
	// changes -- but confirmed by the user to make no difference on DSi for
	// the reported bug (hotbar item icons staying visible over the pause
	// menu/creative inventory drawn afterward).
	//
	// This platform's actual depth-test default is strictly less
	// (POLY_DEPTH_TEST_LESS, libnds videoGL.h bit value 0), not less-or-equal
	// as an earlier version of RenderAPI_DSI.cpp's renderDepthFunc() comment
	// incorrectly claimed -- see that function's own comment for the full
	// history. LessEqual here maps to that same hardware default (strictly
	// less), which is exactly what real depth sorting between these 3D item
	// icons' own faces needs -- unlike GuiIngame.cpp's flat 2D status-row
	// icons above (dsiRenderPlayerStatusHud()), these inventory-slot items
	// are genuine 3D models at genuinely different depths, not a same-zLevel
	// overlay trick.
	renderEnable(RenderCapability::DepthTest);
	renderDepthMask(true);
	renderDepthFunc(RenderCompare::LessEqual);
#endif
#if defined(DSI_PLATFORM) && DSI_BOTTOM_SCREEN_HOTBAR
	(void)partialTick; // the bottom-screen hotbar draws the slot items
#else
	RenderHelper::enableGUIStandardItemLighting();
	for (int_t l1 = 0; l1 < 9; l1++)
	{
		int_t ix = (sw / 2 - 90) + l1 * 20 + 2;
		int_t iy = hudHeight - 16 - 3;
		renderInventorySlot(l1, ix, iy, partialTick);
	}
	RenderHelper::disableStandardItemLighting();
#endif
#if PLATFORM_GUI_FORCE_DEPTH_DISABLED
	renderDisable(RenderCapability::DepthTest);
#endif
#if PLATFORM_PROFILE_RENDER_PHASES
	platformProfileRenderPhaseEnd(cycHudItems, PlatformRenderPhase::HudItems);
#if defined(DSI_PLATFORM)
	const std::uint32_t cycHudMisc = platformProfileRenderPhaseBegin();
#endif
#endif
	renderDisable(RenderCapability::RescaleNormal);

	if (mc->thePlayer->getSleepTimer() > 0)
	{
		renderDisable(RenderCapability::DepthTest);
		renderDisable(RenderCapability::AlphaTest);
		int_t sleepT = mc->thePlayer->getSleepTimer();
		float_t f3 = (float_t)sleepT / 100.0f;
		if (f3 > 1.0f) f3 = 1.0f - (float_t)(sleepT - 100) / 10.0f;
		int_t sleepColor = JavaArithmetic::intShl((int_t)(220.0f * f3), 24) | 0x101020;
		drawRect(0, 0, sw, sh, sleepColor);
		renderEnable(RenderCapability::AlphaTest);
		renderEnable(RenderCapability::DepthTest);
	}

	// Not under an open screen: it drew over the menus (user report).
	if (mc->playerController->func_35642_f() && mc->thePlayer->experienceLevel > 0 && mc->currentScreen == nullptr)
	{
		// experienceLevel only changes on level-up (rare); this HUD number is
		// otherwise drawn every frame XP is held, so the text + its measured
		// width are cached here instead of rebuilt/re-measured every frame.
		static int_t cachedLevel = -1;
		static std::string cachedLevelText;
		static int_t cachedLevelWidth = 0;
		if (cachedLevel != mc->thePlayer->experienceLevel)
		{
			cachedLevel = mc->thePlayer->experienceLevel;
			cachedLevelText = std::to_string(cachedLevel);
			cachedLevelWidth = fr->getStringWidth(cachedLevelText);
		}
		const std::string &level = cachedLevelText;
		const int_t color = 0x80ff20;
		const int_t x = (sw - cachedLevelWidth) / 2;
#if defined(DSI_PLATFORM) && DSI_BOTTOM_SCREEN_HOTBAR
		// The status row (and its xp bar) moved down 22px with the hotbar on
		// the bottom screen; the level number follows it.
		const int_t y = hudHeight + DSI_STATUS_ROW_Y - 39; // follows the status row
#else
		const int_t y = hudHeight - 35;
#endif
		// Drawn directly: the captured mesh drew black, out of place and over
		// an open screen (user photo, V52).
		// No depth test: the black outline at the same depth kept the green
		// out (strictly-less test), the number showed nearly black.
		renderDisable(RenderCapability::DepthTest);
		{
		fr->drawString(level, x + 1, y, 0);
		fr->drawString(level, x - 1, y, 0);
		fr->drawString(level, x, y + 1, 0);
		fr->drawString(level, x, y - 1, 0);
		// The green a step in front of its outline: the DS depth test
		// cannot be switched off and is strictly less, so at the same
		// depth the outline kept the green out (user photos).
		renderPushMatrix();
		renderTranslate(0.0f, 0.0f, 1.0f);
		fr->drawString(level, x, y, color);
		renderPopMatrix();
		}
#if !PLATFORM_GUI_FORCE_DEPTH_DISABLED
		renderEnable(RenderCapability::DepthTest);
#endif
	}

	if (mc->gameSettings->showFps && !mc->gameSettings->showDebugInfo)
		renderFpsOverlay(fr);
	if (mc->gameSettings->showDebugInfo)
		renderDebugOverlay(fr, sw);

	if (recordPlayingUpFor > 0)
	{
		float_t f2 = (float_t)recordPlayingUpFor - partialTick;
		int_t alpha = (int_t)((f2 * 256.0f) / 20.0f);
		if (alpha > 255) alpha = 255;
		if (alpha > 0)
		{
			renderPushMatrix();
			renderTranslate((float_t)(sw / 2), (float_t)(sh - 48), 0.0f);
			renderEnable(RenderCapability::Blend);
			renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
			int_t color = 0xffffff;
			if (field_22065_l)
				color = hsbToRgb(f2 / 50.0f, 0.7f, 0.6f) & 0xffffff;
			fr->drawString(recordPlaying, -recordPlayingWidth / 2, -4, JavaArithmetic::intAdd(color, JavaArithmetic::intShl(alpha, 24)));
			renderDisable(RenderCapability::Blend);
			renderPopMatrix();
		}
	}

#if PLATFORM_PROFILE_RENDER_PHASES && defined(DSI_PLATFORM)
	platformProfileRenderPhaseEnd(cycHudMisc, PlatformRenderPhase::HudMisc);
#endif
	int_t chatLines = 10;
	bool chatOpen = false;
#ifdef DSI_PLATFORM
	// Every glyph is a quad (twice with the shadow): a server's welcome text cost
	// 11-17 ms a frame, so the DSi shows fewer, shorter-lived, shadowless lines.
	chatLines = 6;
	const int_t chatLifeTicks = 140;
#else
	const int_t chatLifeTicks = 200;
#endif
	if (dynamic_cast<GuiChat *>(mc->currentScreen) != nullptr)
	{
		chatLines = 20;
		chatOpen = true;
	}

#if PLATFORM_PROFILE_RENDER_PHASES
	const std::uint32_t cycHudText = platformProfileRenderPhaseBegin();
#endif
	renderEnable(RenderCapability::Blend);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
	renderDisable(RenderCapability::AlphaTest);
	renderPushMatrix();
	// Anchored to hudHeight, not sh: the Legacy HUD lifts the hotbar and the
	// status bars by legacyHudBottomInset(), and the chat has to keep sitting
	// above them rather than on top of the hearts.
	renderTranslate(0.0f, (float_t)(hudHeight - 48), 0.0f);
#ifdef DSI_PLATFORM
	// The chat's text on the 2D layer over the 3D picture (DsiTopText.h) when
	// the debug screen is not using it: no polygon per glyph, and written
	// again only when the lines shown change (a busy server's chat was
	// ~2.5 ms of every frame, log a7833420). Its backgrounds stay 3D quads.
	bool dsiChatOnLayer = false;
	static std::uint32_t s_chatSig = 0;
	static bool s_chatShown = false;
	if (mc->gameSettings->showDebugInfo)
		s_chatShown = false; // the debug screen owns the layer and writes over it
	if (dsiTopTextAvailable() && !mc->gameSettings->showDebugInfo)
	{
		std::uint32_t sig = 2166136261u;
		auto mix = [&sig](std::uint32_t v) { sig = (sig ^ v) * 16777619u; };
		mix(static_cast<std::uint32_t>(chatScroll)); mix(chatOpen ? 1u : 0u); mix(static_cast<std::uint32_t>(hudHeight));
		int_t shownLines = 0;
		for (int_t i5 = 0; i5 + chatScroll < (int_t)chatMessageList.size() && i5 < chatLines; i5++)
		{
			ChatLine *line = chatMessageList[i5 + chatScroll];
			if (line->updateCounter >= chatLifeTicks && !chatOpen) continue;
			mix(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(line)));
			mix(static_cast<std::uint32_t>(i5));
			++shownLines;
		}
		if (shownLines > 0)
		{
			dsiChatOnLayer = true;
			if (s_chatShown && sig == s_chatSig)
				dsiTopTextKeep();
			else
			{
				const int_t pixelScale = sw > 0 ? mc->displayWidth / sw : 1;
				dsiTopTextBegin(pixelScale);
				for (int_t i5 = 0; i5 + chatScroll < (int_t)chatMessageList.size() && i5 < chatLines; i5++)
				{
					ChatLine *line = chatMessageList[i5 + chatScroll];
					if (line->updateCounter >= chatLifeTicks && !chatOpen) continue;
					fr->drawString(line->message, 2, (hudHeight - 48) - i5 * 9, 0xffffffff);
				}
				dsiTopTextEnd();
				s_chatSig = sig;
				s_chatShown = true;
			}
		}
		else
			s_chatShown = false;
	}
#endif
	for (int_t i5 = 0; i5 + chatScroll < (int_t)chatMessageList.size() && i5 < chatLines; i5++)
	{
		ChatLine *line = chatMessageList[i5 + chatScroll];
		if (line->updateCounter >= chatLifeTicks && !chatOpen) continue;
		float d = static_cast<float>(line->updateCounter) / static_cast<float>(chatLifeTicks);
		d = 1.0f - d;
		d *= 10.0f;
		if (d < 0.0f) d = 0.0f;
		if (d > 1.0f) d = 1.0f;
		d *= d;
		int_t msgAlpha = static_cast<int_t>(255.0f * d);
		if (chatOpen) msgAlpha = 255;
		if (msgAlpha > 0)
		{
			int_t cx = 2;
			int_t cy = -i5 * 9;
			drawRect(cx, cy - 1, cx + 320, cy + 8, JavaArithmetic::intShl(msgAlpha / 2, 24));
			renderEnable(RenderCapability::Blend);
#ifdef DSI_PLATFORM
			if (!dsiChatOnLayer)
				fr->drawString(line->message, cx, cy, JavaArithmetic::intAdd(0xffffff, JavaArithmetic::intShl(msgAlpha, 24)));
#else
			fr->drawStringWithShadow(line->message, cx, cy, JavaArithmetic::intAdd(0xffffff, JavaArithmetic::intShl(msgAlpha, 24)));
#endif
		}
	}
	renderPopMatrix();

	EntityClientPlayerMP *clientPlayer = MP_PLAYER_CAST(mc->thePlayer);
	if (clientPlayer != nullptr && mc->gameSettings->keyBindPlayerList->pressed && clientPlayer->sendQueue != nullptr)
	{
		NetClientHandler *handler = clientPlayer->sendQueue;
		const std::vector<GuiPlayerInfo *> &players = handler->getPlayerNames();
		const int_t maxPlayers = std::max(1, handler->currentServerMaxPlayers);
		int_t columns = 1;
		int_t rows = maxPlayers;
		while (rows > 20)
		{
			++columns;
			rows = (maxPlayers + columns - 1) / columns;
		}

		int_t columnWidth = 300 / columns;
		if (columnWidth > 150)
			columnWidth = 150;
		const int_t left = (sw - columns * columnWidth) / 2;
		const int_t top = 10;
		drawRect(left - 1, top - 1, left + columnWidth * columns, top + 9 * rows, 0x80000000);

		// Hoisted out of the per-player loop below: this was paying for a
		// std::string temporary + hash-map lookup (RenderEngine::getTexture())
		// once per listed player, every frame the player list is held open.
		static CachedTextureId cachedIconsTextureId;
		const int_t iconsTexture = cachedIconsTextureId.get(mc->renderEngine, "/gui/icons.png");

		for (int_t index = 0; index < maxPlayers; ++index)
		{
			const int_t x = left + (index % columns) * columnWidth;
			const int_t y = top + (index / columns) * 9;
			drawRect(x, y, x + columnWidth - 1, y + 8, 0x20ffffff);
			renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
			renderEnable(RenderCapability::AlphaTest);

			if (index < (int_t)players.size() && players[index] != nullptr)
			{
				GuiPlayerInfo *info = players[index];
				fr->drawStringWithShadow(info->name, x, y, 0xffffff);
				renderBindTexture(iconsTexture);
				int_t pingIcon = 0;
				if (info->responseTime < 0) pingIcon = 5;
				else if (info->responseTime < 150) pingIcon = 0;
				else if (info->responseTime < 300) pingIcon = 1;
				else if (info->responseTime < 600) pingIcon = 2;
				else if (info->responseTime < 1000) pingIcon = 3;
				else pingIcon = 4;

				zLevel += 100.0f;
				drawTexturedModalRect(x + columnWidth - 12, y, 0, 176 + pingIcon * 8, 10, 8);
				zLevel -= 100.0f;
			}
		}
	}

#if PLATFORM_PROFILE_RENDER_PHASES
	platformProfileRenderPhaseEnd(cycHudText, PlatformRenderPhase::HudText);
	const std::uint32_t cycHudHints = platformProfileRenderPhaseBegin();
#endif
#if !PLATFORM_DSI
	// DSi: the button-name strip under the hearts is not drawn -- it named
	// actions without their buttons (user request, log 55ef4fc6).
	LegacyControlTooltipHud::render(mc, sw, sh);
#endif
	LegacyTipHud::render(mc, sw, sh);
#if PLATFORM_PROFILE_RENDER_PHASES
	platformProfileRenderPhaseEnd(cycHudHints, PlatformRenderPhase::HudHints);
#endif
	finishOverlayGLState();
}

void GuiIngame::renderPumpkinBlur(int_t w, int_t h)
{
	renderDisable(RenderCapability::DepthTest);
	renderDepthMask(false);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	renderDisable(RenderCapability::AlphaTest);
	static CachedTextureId cachedPumpkinBlurTextureId;
	renderBindTexture(cachedPumpkinBlurTextureId.get(mc->renderEngine, "%blur%/misc/pumpkinblur.png"));
	Tessellator *tess = &Tessellator::instance;
	tess->startDrawingQuads();
	tess->addVertexWithUV(0, h, -90.0f, 0.0f, 1.0f);
	tess->addVertexWithUV(w, h, -90.0f, 1.0f, 1.0f);
	tess->addVertexWithUV(w, 0, -90.0f, 1.0f, 0.0f);
	tess->addVertexWithUV(0, 0, -90.0f, 0.0f, 0.0f);
	tess->draw();
	renderDepthMask(true);
	renderEnable(RenderCapability::DepthTest);
	renderEnable(RenderCapability::AlphaTest);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

void GuiIngame::renderVignette(float_t brightness, int_t w, int_t h)
{
	float_t f = 1.0f - brightness;
	if (f < 0.0f) f = 0.0f;
	if (f > 1.0f) f = 1.0f;
	prevVignetteBrightness += (f - prevVignetteBrightness) * 0.01f;
	renderDisable(RenderCapability::DepthTest);
	renderDepthMask(false);
	renderBlendFunc(RenderBlendFactor::Zero, RenderBlendFactor::OneMinusSrcColor);
	renderColor4f(prevVignetteBrightness, prevVignetteBrightness, prevVignetteBrightness, 1.0f);
	static CachedTextureId cachedVignetteTextureId;
	renderBindTexture(cachedVignetteTextureId.get(mc->renderEngine, "%blur%/misc/vignette.png"));
	Tessellator *tess = &Tessellator::instance;
	tess->startDrawingQuads();
	tess->addVertexWithUV(0, h, -90.0f, 0.0f, 1.0f);
	tess->addVertexWithUV(w, h, -90.0f, 1.0f, 1.0f);
	tess->addVertexWithUV(w, 0, -90.0f, 1.0f, 0.0f);
	tess->addVertexWithUV(0, 0, -90.0f, 0.0f, 0.0f);
	tess->draw();
	renderDepthMask(true);
	renderEnable(RenderCapability::DepthTest);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
}

void GuiIngame::renderPortalOverlay(float_t intensity, int_t w, int_t h)
{
	if (intensity < 1.0f)
	{
		intensity *= intensity;
		intensity *= intensity;
		intensity = intensity * 0.8f + 0.2f;
	}
	renderDisable(RenderCapability::AlphaTest);
	renderDisable(RenderCapability::DepthTest);
	renderDepthMask(false);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
	renderColor4f(1.0f, 1.0f, 1.0f, intensity);
	static CachedTextureId cachedTerrainTextureId;
	renderBindTexture(cachedTerrainTextureId.get(mc->renderEngine, "/terrain.png"));
	float_t u1 = (float_t)(Block::portal->blockIndexInTexture & 15)       / 16.0f;
	float_t v1 = (float_t)(Block::portal->blockIndexInTexture >> 4)       / 16.0f;
	float_t u2 = (float_t)((Block::portal->blockIndexInTexture & 15) + 1) / 16.0f;
	float_t v2 = (float_t)((Block::portal->blockIndexInTexture >> 4) + 1) / 16.0f;
	Tessellator *tess = &Tessellator::instance;
	tess->startDrawingQuads();
	tess->addVertexWithUV(0, h, -90.0f, u1, v2);
	tess->addVertexWithUV(w, h, -90.0f, u2, v2);
	tess->addVertexWithUV(w, 0, -90.0f, u2, v1);
	tess->addVertexWithUV(0, 0, -90.0f, u1, v1);
	tess->draw();
	renderDepthMask(true);
	renderEnable(RenderCapability::DepthTest);
	renderEnable(RenderCapability::AlphaTest);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

void GuiIngame::renderInventorySlot(int_t slot, int_t x, int_t y, float_t partialTick)
{
	ItemStack *stack = mc->thePlayer->inventory->mainInventory[slot];
	if (stack == nullptr) return;

	float_t animF = (float_t)stack->animationsToGo - partialTick;
	if (animF > 0.0f)
	{
		renderPushMatrix();
		float_t scale = 1.0f + animF / 5.0f;
		renderTranslate((float_t)(x + 8), (float_t)(y + 12), 0.0f);
		renderScale(1.0f / scale, (scale + 1.0f) / 2.0f, 1.0f);
		renderTranslate(-(float_t)(x + 8), -(float_t)(y + 12), 0.0f);
	}
#ifdef DSI_PLATFORM
	if (!dsiDrawCachedItemIcon(itemRenderer, mc->fontRenderer, mc->renderEngine, stack, x, y,
		dsiHudCache->hotbarItemIcon[slot]))
#endif
		itemRenderer->renderItemIntoGUI(mc->fontRenderer, mc->renderEngine, stack, x, y);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
	if (animF > 0.0f) renderPopMatrix();
	itemRenderer->renderItemOverlayIntoGUI(mc->fontRenderer, mc->renderEngine, stack, x, y);
	renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
}

void GuiIngame::updateTick()
{
	// Tips only age while they can be seen, so one queued behind a loading or
	// pause screen is not spent before the player is back in the world.
	if (mc->currentScreen == nullptr)
		LegacyTipHud::tick();
	if (recordPlayingUpFor > 0) recordPlayingUpFor--;
	updateCounter++;
	for (int_t i = 0; i < (int_t)chatMessageList.size(); i++)
		chatMessageList[i]->updateCounter++;
}

void GuiIngame::clearChatMessages()
{
	for (ChatLine *line : chatMessageList)
		delete line;
	chatMessageList.clear();
	sentMessages.clear();
	chatScroll = 0;
	isScrolled = false;
}

void GuiIngame::addChatMessage(const std::string &msg)
{
	const bool chatOpen = isChatOpen();
	jstring remaining(msg);
	bool firstLine = true;
	while (mc->fontRenderer->getStringWidth(remaining) > 320)
	{
		int_t split = 1;
		const int_t length = String::utf16Length(remaining);
		while (split < length &&
		       mc->fontRenderer->getStringWidth(String::substringUtf16(remaining, 0, split + 1)) <= 320)
			++split;

		jstring line = String::substringUtf16(remaining, 0, split);
		if (!firstLine)
			line = " " + line;
		if (chatOpen && chatScroll > 0)
		{
			isScrolled = true;
			scrollChat(1);
		}
		chatMessageList.insert(chatMessageList.begin(), new ChatLine(line));
		remaining = String::substringUtf16(remaining, split, length);
		firstLine = false;
	}

	if (!firstLine)
		remaining = " " + remaining;
	if (chatOpen && chatScroll > 0)
	{
		isScrolled = true;
		scrollChat(1);
	}
	chatMessageList.insert(chatMessageList.begin(), new ChatLine(remaining));
	while ((int_t)chatMessageList.size() > 100)
	{
		delete chatMessageList.back();
		chatMessageList.pop_back();
	}
}

void GuiIngame::resetChatScroll()
{
	chatScroll = 0;
	isScrolled = false;
}

void GuiIngame::scrollChat(int_t amount)
{
	chatScroll += amount;
	int_t maxScroll = std::max(0, (int_t)chatMessageList.size() - 20);
	if (chatScroll > maxScroll)
		chatScroll = maxScroll;
	if (chatScroll <= 0)
	{
		chatScroll = 0;
		isScrolled = false;
	}
}

bool GuiIngame::isChatOpen() const
{
	return dynamic_cast<GuiChat *>(mc->currentScreen) != nullptr;
}

ChatClickData *GuiIngame::getChatClickData(int_t rawMouseX, int_t rawMouseY)
{
	if (!isChatOpen())
		return nullptr;
	ScaledResolution scaled(mc->gameSettings, mc->displayWidth, mc->displayHeight);
	const double guiScale = scaled.getScaleFactorExact();
	int_t mouseY = static_cast<int_t>(rawMouseY / guiScale) - 40;
	int_t mouseX = static_cast<int_t>(rawMouseX / guiScale) - 3;
	if (mouseX < 0 || mouseY < 0)
		return nullptr;
	int_t visible = std::min(20, (int_t)chatMessageList.size());
	if (mouseX > 320 || mouseY >= 9 * visible)
		return nullptr;
	int_t lineIndex = mouseY / 9 + chatScroll;
	if (lineIndex < 0 || lineIndex >= (int_t)chatMessageList.size())
		return nullptr;
	return new ChatClickData(mc->fontRenderer, chatMessageList[lineIndex], mouseX, mouseY - (lineIndex - chatScroll) * 8 + lineIndex);
}

void GuiIngame::setRecordPlayingMessage(const std::string &record)
{
	recordPlaying = "Now playing: " + record;
	recordPlayingWidth = mc->fontRenderer != nullptr ? mc->fontRenderer->getStringWidth(recordPlaying) : 0;
	recordPlayingUpFor = 60;
	field_22065_l = true;
}

void GuiIngame::addChatMessageTranslate(const std::string &key)
{
	StringTranslate *tr = StringTranslate::getInstance();
	addChatMessage(tr->translateKey(key));
}
