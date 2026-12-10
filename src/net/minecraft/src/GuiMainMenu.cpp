#include "GuiMainMenu.h"
#include "platform/Log.h"
#include "platform/Diagnostics.h"
#include "platform/PlatformConfig.h"
#include "java/String.h"
#include "java/BufferedImage.h"
#include "GuiButton.h"
#include "GuiButtonLanguage.h"
#if PLATFORM_DSI
#include "dsi/minecraft/DsiBottomCanvas.h"
#include "net/minecraft/src/skin/SkinManager.h"
#endif
#include "GuiLanguage.h"
#include "GuiOptions.h"
#include "legacy/LegacyHelpOptions.h"
#include "legacy/LegacyLanguageOptions.h"
#include "legacy/LegacyTexturePackOptions.h"
#include "GuiSelectWorld.h"
#include "GuiMultiplayer.h"
#include "GuiTexturePacks.h"
#include "StringTranslate.h"
#include "Tessellator.h"
#include "MathHelper.h"
#include "FontRenderer.h"
#include "RenderEngine.h"
#include "Minecraft.h"
#include "GameSettings.h"
#include "SoundManager.h"
#include "pc/lwjgl/Keyboard.h"
#include "platform/Input.h"
#include "net/minecraft/src/legacy/LegacyMainMenu.h"
#if PLATFORM_DSI
#include "dsi/DsiEarlyInit.h"
#endif
#include "net/minecraft/src/legacy/LegacyPlayGameScreen.h"
#include "net/minecraft/src/legacy/LegacyMainMenuLayout.h"
#include "net/minecraft/src/legacy/LegacyMenuHints.h"
#include "net/minecraft/src/legacy/LegacyMenuNavigation.h"
#include "net/minecraft/src/legacy/LegacyUiAssets.h"
#include "net/minecraft/src/legacy/LegacyPanorama.h"
#include "net/minecraft/src/legacy/LegacyUiPolicy.h"
#include "net/minecraft/src/legacy/LegacySceneLayout.h"
#include "net/minecraft/src/legacy/LegacySceneState.h"
#include "GameResources.h"
#include "java/System.h"
#include "java/Random.h"
#include "platform/RenderAPI.h"
#include "platform/PlatformTuning.h"
#include "platform/ClientPlatformPolicy.h"
#ifdef PS2_PLATFORM
#include "java/Resource.h"
#endif
#include <algorithm>
#include <cstring>
#include <typeinfo>
#include <fstream>
#include <memory>
#include <vector>
#include <ctime>
#include <cmath>
#include <cstdint>
#if PLATFORM_DSI
#include "dsi/net/GuiDsiLan.h"
#endif

namespace
{
Random g_mainMenuRand;

#if PLATFORM_DSI
// Real-hardware data (ClientProfilerBackend_DSI.cpp's [dsi.perf] line) isolated
// the entire per-frame cost to EntityRenderer::updateCameraAndRender(), and
// several targeted fixes inside RenderAPI_DSI.cpp (VRAM reupload, O(1) alpha
// sample, div->mul) made no measurable difference -- meaning the actual cost
// is somewhere else in the call chain this function doesn't cover, most
// likely inside this screen's own drawScreen(). Rather than keep guessing
// blind, split drawScreen() itself into named sections the same way
// ClientProfilerBackend_DSI.cpp already reports frame/tick/render: accumulate
// nanoTime() deltas per section and log one averaged line every 20 calls
// (same window, same reasoning -- see that file's comment on why 300 was
// too slow to ever fire).
struct DsiMenuTimingWindow
{
    long_t background = 0, maxBackground = 0;
    long_t title = 0, maxTitle = 0;
    long_t splash = 0, maxSplash = 0;
    long_t hints = 0, maxHints = 0;
    long_t buttons = 0, maxButtons = 0;
    long_t hud = 0, maxHud = 0;
    int calls = 0;
} g_dsiMenuTiming;

void dsiMenuTimingAccumulate(long_t& total, long_t& maxTotal, long_t sampleNs)
{
    total += sampleNs;
    if (sampleNs > maxTotal)
        maxTotal = sampleNs;
}

void dsiMenuTimingReport()
{
    if (++g_dsiMenuTiming.calls < 20)
        return;


    g_dsiMenuTiming = DsiMenuTimingWindow{};
}
#endif // PLATFORM_DSI

int32_t javaStringHash(const std::string &value)
{
    uint32_t hash = 0;
    for (unsigned char c : value)
        hash = hash * 31u + static_cast<uint32_t>(c);
    return static_cast<int32_t>(hash);
}

void setPerspective(float_t fovY, float_t aspectRatio, float_t nearPlane, float_t farPlane)
{
#if PLATFORM_FLOAT_VERTEX_MATH
    const float_t radians = fovY * 3.14159265358979323846f / 360.0f;
    const float_t top = nearPlane * std::tan(radians);
    const float_t right = top * aspectRatio;
#else
    const double radians = static_cast<double>(fovY) * 3.14159265358979323846 / 360.0;
    const double top = static_cast<double>(nearPlane) * std::tan(radians);
    const double right = top * static_cast<double>(aspectRatio);
#endif
    renderFrustum(-right, right, -top, top, nearPlane, farPlane);
}
}

GuiMainMenu::GuiMainMenu()
    : updateCounter(0.0f)
    , splashText("missingno")
    , multiplayerButton(nullptr)
    , panoramaTimer(0)
    , viewportTexture(-1)
    , legacyPanoramaAvailable(false)
    , selectedControlIndex(-1)
    , hoveredControlIndex(-1)
{
    try
    {
        std::vector<std::string> lines;
        std::unique_ptr<std::istream> splashStream;
#ifndef PS2_PLATFORM
        splashStream = GameResources::open("/title/splashes.txt");
#else
        const char *ps2SplashPaths[] = {
            "/title/splashes.txt",
            "/assets/title/splashes.txt",
            "/minecraft/title/splashes.txt",
            "/resources/title/splashes.txt"
        };
        for (const char *path : ps2SplashPaths)
        {
            try
            {
                splashStream.reset(Resource::getResource(path));
                if (splashStream && *splashStream)
                {
                    MC_LOG_DEBUG("ps2", "splash resource loaded: %s\n", path);
                    break;
                }
            }
            catch (...)
            {
                splashStream.reset();
            }
        }
#endif

        if (splashStream && *splashStream)
        {
            std::string line;
            while (std::getline(*splashStream, line))
            {
                line = String::trimJava(line);
                if (!line.empty())
                    lines.push_back(line);
            }
        }

        if (!lines.empty())
        {
            do
            {
                splashText = lines[g_mainMenuRand.nextInt(static_cast<int_t>(lines.size()))];
            }
            while (lines.size() > 1 && javaStringHash(splashText) == 125780783);
        }
#ifdef PS2_PLATFORM
        MC_LOG_DEBUG("ps2", "splash lines=%u selected='%s'\n",
            static_cast<unsigned>(lines.size()), splashText.c_str());
#endif
    }
    catch (...)
    {
    }

    // Java draws the splash index before the logo easter-egg counter. Keeping the
    // same order keeps both values on the Java RNG stream.
    updateCounter = g_mainMenuRand.nextFloat();
}

GuiMainMenu::~GuiMainMenu()
{
    if (viewportTexture >= 0 && mc != nullptr && mc->renderEngine != nullptr)
        mc->renderEngine->deleteTexture(viewportTexture);
    viewportTexture = -1;

}

void GuiMainMenu::updateScreen()
{
    ++panoramaTimer;
    if (mc == nullptr || mc->gameSettings == nullptr || !mc->gameSettings->legacyUI)
        return;

    syncLegacySelection();
#if PLATFORM_PS2 || PLATFORM_WII || PLATFORM_DSI
    const PlatformTextInputSnapshot pad = platformTextInputSnapshot(platformMenuPad());
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    if (!dsiMenuRevealed)
    {
        if (pad.pressed != 0)
            dsiRevealMenu();
        return;
    }
#endif
    if ((pad.pressed & PLATFORM_TEXT_UP) != 0)
        moveLegacySelection(-1);
    else if ((pad.pressed & PLATFORM_TEXT_DOWN) != 0)
        moveLegacySelection(1);
#if PLATFORM_PS2
    if ((pad.pressed & PLATFORM_TEXT_TYPE) != 0)
        activateLegacySelection();
#elif PLATFORM_WII || PLATFORM_DSI
    // DSi's touch screen plays the same pointer role the Wiimote does here
    // (InputBackend_DSI.cpp's dsiUpdateMenuPointer()): while it owns menu
    // input, A/tap already activates the selection via the normal
    // mouseClicked() path, so firing activateLegacySelection() here too
    // would double-activate whatever is both keyboard-selected and under
    // the touch cursor.
    if (!platformMenuPointerActive() && (pad.pressed & PLATFORM_TEXT_TYPE) != 0)
        activateLegacySelection();
#endif
#endif
}

bool GuiMainMenu::doesGuiPauseGame()
{
    return false;
}

bool GuiMainMenu::usesSpecializedMenuNavigation() const
{
    return mc != nullptr && mc->gameSettings != nullptr && mc->gameSettings->legacyUI;
}

void GuiMainMenu::keyTyped(char_t, int_t key)
{
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    if (!dsiMenuRevealed)
    {
        dsiRevealMenu();
        return;
    }
#endif
    if (mc == nullptr || mc->gameSettings == nullptr || !mc->gameSettings->legacyUI)
        return;
#if !PLATFORM_PS2 && !PLATFORM_WII
    if (key == lwjgl::Keyboard::KEY_UP)
    {
        moveLegacySelection(-1);
        return;
    }
    if (key == lwjgl::Keyboard::KEY_DOWN)
    {
        moveLegacySelection(1);
        return;
    }
    if (key == lwjgl::Keyboard::KEY_RETURN)
        activateLegacySelection();
#endif
}

void GuiMainMenu::syncLegacySelection()
{
    if (selectedControlIndex < 0 || selectedControlIndex >= static_cast<int_t>(controlList.size()) ||
        controlList[selectedControlIndex] == nullptr || !controlList[selectedControlIndex]->enabled ||
        !controlList[selectedControlIndex]->enabled2)
    {
        selectedControlIndex = legacyFirstSelectableButton(controlList);
    }
    legacyApplyMenuSelection(controlList, hoveredControlIndex >= 0 ? -1 : selectedControlIndex);
}

void GuiMainMenu::moveLegacySelection(int_t direction)
{
    if (hoveredControlIndex >= 0)
        return;
    syncLegacySelection();
    const int_t previous = selectedControlIndex;
    selectedControlIndex = legacyNextSelectableButton(controlList, selectedControlIndex, direction);
    legacyApplyMenuSelection(controlList, selectedControlIndex);
    if (selectedControlIndex != previous && mc != nullptr && mc->sndManager != nullptr)
        mc->sndManager->playSoundFX("random.focus", 1.0f, 1.0f);
}

void GuiMainMenu::activateLegacySelection()
{
    syncLegacySelection();
    const int_t targetIndex = hoveredControlIndex >= 0 ? hoveredControlIndex : selectedControlIndex;
    if (targetIndex < 0 || targetIndex >= static_cast<int_t>(controlList.size()))
        return;
    if (mc != nullptr && mc->sndManager != nullptr)
        mc->sndManager->playSoundFX("random.action", 1.0f, 1.0f);
    actionPerformed(controlList[targetIndex]);
}

void GuiMainMenu::initGui()
{
    if (viewportTexture >= 0)
        mc->renderEngine->deleteTexture(viewportTexture);
    viewportTexture = -1;
#if PLATFORM_DSI
    // Real-hardware log evidence: Legacy UI and the vanilla (non-legacy)
    // menu each load an entirely different background asset set -- legacy/
    // panorama.png + legacy/title.png vs the six title/bg/panoramaN.png cube
    // faces + mclogo.png -- and until now nothing released whichever set
    // belonged to the OTHER mode once the player switched. Only
    // ClientPlatformPolicy_DSI.cpp's releaseWorldEntryAssets() ever dropped
    // them, and only once a world actually starts loading. A log from a
    // session that had visited both menu styles showed ~467KB of just
    // background/logo textures still resident by the time it reached the
    // "Play Game" world list -- leaving too little of the 512KB texture VRAM
    // budget for terrain.png to upload at all, which is why that screen's
    // world icons rendered blank (terrain.png fell back to the checkerboard
    // placeholder). This screen is the one place both paths are guaranteed
    // to pass through (Play Game/Options/Language all route back here
    // first), so drop the mode NOT currently selected every time it inits --
    // at most one mode's background assets are ever resident at once. The
    // active mode's own assets are left alone (no pointless release-and-
    // immediately-reload on every ordinary visit to this screen).
    if (mc->renderEngine != nullptr)
    {
        if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
        {
            for (int_t face = 0; face < 6; ++face)
                mc->renderEngine->releaseTexture("/title/bg/panorama" + std::to_string(face) + ".png");
            mc->renderEngine->releaseTexture("/title/mclogo.png");
        }
        else
        {
            mc->renderEngine->releaseTexture(legacyPanoramaResourcePath());
            mc->renderEngine->releaseTexture(legacyUiTitleResourcePath());
        }
    }
#endif
    legacyPanoramaAvailable = mc->gameSettings != nullptr && mc->gameSettings->legacyUI &&
        mc->renderEngine != nullptr && mc->renderEngine->hasResource(legacyPanoramaResourcePath());
    // DSi excluded alongside PS2/WII: RenderAPI_DSI's
    // renderCopyFramebufferToBoundTexture() always returns false (no
    // framebuffer-to-texture copy path implemented on this backend), so
    // renderSkybox()'s blur attempt below can never succeed on DSi. Leaving
    // viewportTexture >= 0 here would make renderSkybox() draw the full
    // panorama once into it, discover the copy failed, then draw the whole
    // panorama a second time as the real fallback -- twice the vertex/texture
    // work every frame the main menu is on screen, for a blur that never
    // renders. Keeping viewportTexture == -1 short-circuits straight to the
    // single-draw fallback instead, and skips allocating a 256x256 texture
    // (256KB of the 12MB heap, see DsiEarlyMemory.cpp) that would otherwise
    // sit unused for the same reason.
#if !PLATFORM_PS2 && !PLATFORM_WII && !PLATFORM_DSI
    if (!legacyPanoramaAvailable)
    {
        BufferedImage viewportImage(256, 256);
        viewportTexture = mc->renderEngine->allocateAndSetupTexture(&viewportImage);
    }
#endif

    time_t t = time(nullptr);
    struct tm *now = localtime(&t);
    if (now != nullptr)
    {
        const int month = now->tm_mon + 1;
        const int day = now->tm_mday;
        if      (month == 11 && day == 9)  splashText = "Happy birthday, ez!";
        else if (month == 6  && day == 1)  splashText = "Happy birthday, Notch!";
        else if (month == 12 && day == 24) splashText = "Merry X-mas!";
        else if (month == 1  && day == 1)  splashText = "Happy new year!";
    }

    StringTranslate *tr = StringTranslate::getInstance();
    if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
    {
        legacyCreateMainMenuButtons(controlList, multiplayerButton, width, height, mc->hideQuitButton);
#if PLATFORM_DSI && DSI_BOTTOM_MENU
        dsiLayoutBottomPanel();
#endif
        selectedControlIndex = -1;
        hoveredControlIndex = -1;
        syncLegacySelection();
#if !PLATFORM_PS2 && !PLATFORM_DSI
        if (mc->session == nullptr && multiplayerButton != nullptr)
            multiplayerButton->enabled = false;
#endif
        return;
    }

    // Vanilla's button column assumes a logical canvas at least 240px tall: the
    // 24px row stride and the fixed +72/+84 offsets for the bottom row (Options/
    // Quit/Language) both come from that floor, which ScaledResolution.cpp's
    // scale-factor search always guarantees on desktop. DSi's non-legacy GUI is
    // pinned to its native, much shorter screen instead (PLATFORM_FORCE_GUI_SCALE
    // == 1, see DsiPresentationTuning.h), so those fixed offsets run the bottom
    // row straight into the copyright/version strip drawn at (height - 10) in
    // drawScreen() -- the overlapping text reported on hardware with Legacy UI
    // off. Shrink the top gap first and only then the row stride (same give-way
    // order LegacyMainMenuLayout.cpp already uses for its own small-screen
    // budget), and only when the fixed layout would actually collide, so this is
    // a no-op on every screen tall enough for it to have fit already.
    int_t topGap = 48;
    int_t stride = 24;
    int_t y = height / 4 + topGap;
    int_t row5Y = y + 84;

    constexpr int_t ROW5_BOTTOM_MARGIN = 34; // a 20px row plus clearance above (height - 10)
    const int_t maxRow5Y = height - ROW5_BOTTOM_MARGIN;
    if (row5Y > maxRow5Y)
    {
        topGap = std::max<int_t>(16, topGap - (row5Y - maxRow5Y));
        y = height / 4 + topGap;
        row5Y = maxRow5Y;
        stride = std::max<int_t>(22, (row5Y - y) / 3);
    }
    const int_t row4Y = y + 3 * stride;
    row5Y = std::min<int_t>(row4Y + 12, maxRow5Y);

    controlList.push_back(new GuiButton(1, width / 2 - 100, y, tr->translateKey("menu.singleplayer")));
#if (!defined(DSI_NTR_BUILD) || defined(DSI_NTR_NET))
    controlList.push_back(multiplayerButton = new GuiButton(2, width / 2 - 100, y + stride, tr->translateKey("menu.multiplayer")));
#endif
#if !defined(DSI_NTR_BUILD) // no texture packs on the plain DS (4 MB)
    controlList.push_back(new GuiButton(3, width / 2 - 100, y + stride * 2, tr->translateKey("menu.mods")));
#endif

    if (mc->hideQuitButton)
    {
        controlList.push_back(new GuiButton(0, width / 2 - 100, row4Y, tr->translateKey("menu.options")));
    }
    else
    {
        controlList.push_back(new GuiButton(0, width / 2 - 100, row5Y, 98, 20, tr->translateKey("menu.options")));
        controlList.push_back(new GuiButton(4, width / 2 + 2, row5Y, 98, 20, tr->translateKey("menu.quit")));
    }

    controlList.push_back(new GuiButtonLanguage(5, width / 2 - 124, row5Y));
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    {
        // The vanilla column sits low (it was laid out under a logo on the top screen):
        // on the bottom screen it is centred, with nothing above it.
        int_t minY = 1 << 30, maxY = -1;
        for (GuiButton *button : controlList)
        {
            minY = std::min<int_t>(minY, button->yPosition);
            maxY = std::max<int_t>(maxY, button->yPosition + button->getButtonHeight());
        }
        const int_t shift = (height - (maxY - minY)) / 2 - minY;
        for (GuiButton *button : controlList)
            button->yPosition += shift;
    }
#endif
#if !PLATFORM_PS2 && !PLATFORM_DSI
    if (mc->session == nullptr && multiplayerButton != nullptr)
        multiplayerButton->enabled = false;
#endif
}

#if PLATFORM_DSI && DSI_BOTTOM_MENU
// The 3DS port's column: the shared Legacy layout's buttons grown ~30% and
// re-laid on the right of the bottom screen, centred vertically; the player
// card takes the strip that leaves on the left. Hit tests and hover read the
// buttons' own rects, so touch follows.
void GuiMainMenu::dsiLayoutBottomPanel()
{
    const int_t count = legacyMainMenuButtonCount(mc->hideQuitButton);
    const LegacyMainMenuLayout layout = legacyMainMenuLayout(width, height, count);
    const int_t columnW = std::min<int_t>(layout.buttonWidth * 13 / 10, width * 62 / 100);
    int_t columnH = layout.buttonHeight * 13 / 10;
    int_t spacing = std::max<int_t>(2, columnH / 5);
    // A short screen: shrink the rows until the column fits.
    while (columnH > 12 && count * columnH + (count - 1) * spacing > height - 8)
    {
        --columnH;
        spacing = std::max<int_t>(2, columnH / 5);
    }
    const int_t columnHeight = count * columnH + (count - 1) * spacing;
    const int_t top = (height - columnHeight) / 2;
    dsiColumnX = width - columnW - 5;
    for (std::size_t i = 0; i < controlList.size(); ++i)
        if (controlList[i] != nullptr)
            controlList[i]->setRect(dsiColumnX, top + static_cast<int_t>(i) * (columnH + spacing), columnW, columnH);
}

void GuiMainMenu::dsiRevealMenu()
{
    dsiMenuRevealed = true;
    if (mc != nullptr && mc->sndManager != nullptr)
        mc->sndManager->playSoundFX("random.click", 1.0f, 1.0f);
}

void GuiMainMenu::mouseClicked(int_t x, int_t y, int_t button)
{
    // A tap anywhere on the gated panel wakes the menu; once it is up, the
    // buttons take the click as usual.
    if (!dsiMenuRevealed)
    {
        dsiRevealMenu();
        return;
    }
    GuiScreen::mouseClicked(x, y, button);
}

// The player card: the skin from the front, 2D, in (x, y, w, h) -- a built-in
// skin's own 16x32 front picture, or head and hat, body, arms and legs cut from
// the skin texture.
void GuiMainMenu::dsiDrawSkinCard(int_t x, int_t y, int_t w, int_t h)
{
    if (mc == nullptr || mc->renderEngine == nullptr || w <= 0 || h <= 0)
        return;
    // The selection saved in options.txt is only put into SkinManager when a world's
    // player is created or the skin screen opens, so a fresh boot showed Steve.
    {
        static std::string s_appliedSkin;
        if (mc->gameSettings != nullptr && !mc->gameSettings->selectedSkin.empty() &&
            mc->gameSettings->selectedSkin != s_appliedSkin)
        {
            s_appliedSkin = mc->gameSettings->selectedSkin;
            SkinManager::setSelectedSkinId(s_appliedSkin);
        }
    }
    const SkinEntry *skin = SkinManager::getSkinById(SkinManager::getSelectedSkinId());
    std::string path;
    bool frontPicture = false;
    if (skin != nullptr && !skin->isCustom && !skin->frontPath.empty())
    {
        path = skin->frontPath;
        frontPicture = true;
    }
    else
        path = SkinManager::getActiveSkinTexture();
    static std::string s_path;
    static int_t s_id = 0;
    static unsigned s_epoch = ~0u;
    const unsigned epoch = RenderEngine::textureEpoch();
    if (s_path != path || s_epoch != epoch || s_id <= 0)
    {
        s_path = path;
        s_epoch = epoch;
        s_id = mc->renderEngine->getTexture(path);
    }
    const int_t texId = s_id;
    if (texId <= 0)
        return;
    if (frontPicture)
    {
        dsiBottomCanvasTexScaled(static_cast<int>(texId), x, y, w, h, 0, 0, 256, 256, false);
        return;
    }
    int_t tw = 64, th = 32;
    mc->renderEngine->getTextureDimensions(texId, &tw, &th);
    if (tw <= 0) tw = 64;
    if (th <= 0) th = 32;
    const bool tall = th >= 64;
    // (dx, dy, dw, dh) in the 16x32 front picture's units.
    auto part = [&](int_t dx, int_t dy, int_t dw, int_t dh, int_t tx, int_t ty, int_t tpw, int_t tph, bool mirror)
    {
        const int_t x0 = x + dx * w / 16, x1 = x + (dx + dw) * w / 16;
        const int_t y0 = y + dy * h / 32, y1 = y + (dy + dh) * h / 32;
        dsiBottomCanvasTexScaled(static_cast<int>(texId), x0, y0, x1 - x0, y1 - y0,
            static_cast<int>(tx * 256 / tw), static_cast<int>(ty * 256 / th),
            static_cast<int>(tpw * 256 / tw), static_cast<int>(tph * 256 / th), mirror);
    };
    part(4, 8, 8, 12, 20, 20, 8, 12, false);   // body
    part(0, 8, 4, 12, 44, 20, 4, 12, false);   // right arm (the viewer's left)
    if (tall)
        part(12, 8, 4, 12, 36, 52, 4, 12, false);
    else
        part(12, 8, 4, 12, 44, 20, 4, 12, true);
    part(4, 20, 4, 12, 4, 20, 4, 12, false);   // right leg
    if (tall)
        part(8, 20, 4, 12, 20, 52, 4, 12, false);
    else
        part(8, 20, 4, 12, 4, 20, 4, 12, true);
    part(4, 0, 8, 8, 8, 8, 8, 8, false);       // head
    part(4, 0, 8, 8, 40, 8, 8, 8, false);      // hat layer
}

// The 3DS port's drawTitleBottomHalf(), recorded for the bottom screen: the
// panorama behind everything, then the gate or the player card and the
// buttons. False if the canvas cannot be used (the menu then stays on the top
// screen).
bool GuiMainMenu::dsiDrawBottomPanel(int_t mouseX, int_t mouseY, float_t partialTick)
{
    if (!dsiBottomCanvasBegin(mc, width, height))
        return false;
    const bool legacyUi = mc->gameSettings != nullptr && mc->gameSettings->legacyUI;

    // The panorama, as the top screen scrolls it -- one step per texel of the
    // source, so the bitmap is redrawn twice a second rather than every frame.
    bool panoramaDrawn = false;
    if (legacyPanoramaAvailable && mc->renderEngine != nullptr)
    {
        static CachedTextureId cachedPanorama;
        const int_t texture = cachedPanorama.get(mc->renderEngine, legacyPanoramaResourcePath());
        int_t tw = 0, th = 0;
        if (texture > 0 && mc->renderEngine->getTextureDimensions(texture, &tw, &th) && tw > 0 && th > 0)
        {
            // A still picture: the bitmap is only repainted when the pointer or the
            // selection moves, and a scrolling one would repaint it every frame.
            const LegacyPanoramaUv uv = legacyPanoramaUv(width, height, tw, th, 0.4f);
            const int_t texelU = static_cast<int_t>(uv.u0 * static_cast<float_t>(tw));
            const int_t u = texelU * 256 / tw;
            const int_t v = static_cast<int_t>(uv.v0 * 256.0f);
            const int_t uw = std::max<int_t>(1, static_cast<int_t>((uv.u1 - uv.u0) * 256.0f));
            const int_t vh = std::max<int_t>(1, static_cast<int_t>((uv.v1 - uv.v0) * 256.0f));
            dsiBottomCanvasTexScaled(static_cast<int>(texture), 0, 0, width, height,
                static_cast<int>(u), static_cast<int>(v), static_cast<int>(uw), static_cast<int>(vh), false);
            panoramaDrawn = true;
        }
    }
    if (!panoramaDrawn && mc->renderEngine != nullptr)
    {
        // Legacy UI off: one face of the vanilla panorama, as a still picture.
        static CachedTextureId cachedFace;
        const int_t texture = cachedFace.get(mc->renderEngine, "/title/bg/panorama0.png");
        if (texture > 0)
        {
            dsiBottomCanvasTexScaled(static_cast<int>(texture), 0, 0, width, height, 0, 0, 256, 256, false);
            panoramaDrawn = true;
        }
    }
    if (!panoramaDrawn)
        drawRect(0, 0, width, height, static_cast<int_t>(0xff2b2f38u));

    if (!dsiMenuRevealed)
    {
        // "Press START Button": everything else stays hidden until START, A or
        // a touch wakes it.
        const std::string gate = "Press START Button";
        const int_t gateWidth = fontRenderer->getStringWidth(gate);
        drawRect(0, height / 2 - 9, width, height / 2 + 9, static_cast<int_t>(0x88000000u));
        drawString(fontRenderer, gate, (width - gateWidth) / 2, height / 2 - 4, 0xffffff);
        dsiBottomCanvasEnd();
        return true;
    }

    if (legacyUi)
    {
        // The card: the strip left of the column, 87% of it wide, twice as
        // tall as wide (smaller if the screen is short), the name above it.
        const int_t stripWidth = dsiColumnX - 8;
        int_t cardWidth = std::max<int_t>(12, stripWidth * 87 / 100);
        int_t cardHeight = cardWidth * 2;
        if (cardHeight > height - 24)
        {
            cardHeight = height - 24;
            cardWidth = cardHeight / 2;
        }
        const int_t cardX = (stripWidth - cardWidth) / 2 + 2;
        const int_t nameY = (height - cardHeight - 12) / 2;
        dsiDrawSkinCard(cardX, nameY + 12, cardWidth, cardHeight);
        const std::string name = mc->gameSettings != nullptr && !mc->gameSettings->playerName.empty()
            ? mc->gameSettings->playerName : std::string("Player");
        const int_t nameWidth = fontRenderer->getStringWidth(name);
        drawString(fontRenderer, name, std::max<int_t>(2, cardX + cardWidth / 2 - nameWidth / 2), nameY, 0xffffff);
        syncLegacySelection();
    }
    // The buttons go in the base layer without any highlight; the one under the
    // finger or the D-pad is drawn again over it in the overlay layer, so moving
    // the highlight repaints that button, not the whole bitmap (which flashed and
    // dragged).
    int_t highlight = -1;
    if (legacyUi)
        highlight = hoveredControlIndex >= 0 ? hoveredControlIndex : selectedControlIndex;
    else
        for (std::size_t i = 0; i < controlList.size(); ++i)
        {
            GuiButton *b = controlList[i];
            if (b != nullptr && mouseX >= b->xPosition && mouseX < b->xPosition + b->getButtonWidth() &&
                mouseY >= b->yPosition && mouseY < b->yPosition + b->getButtonHeight())
                highlight = static_cast<int_t>(i);
        }
    if (legacyUi)
        legacyApplyMenuSelection(controlList, -1);
    GuiScreen::drawScreen(-1000, -1000, partialTick);
    if (highlight >= 0 && highlight < static_cast<int_t>(controlList.size()) && controlList[highlight] != nullptr &&
        controlList[highlight]->enabled)
    {
        dsiBottomCanvasLayer(1);
        if (legacyUi)
            legacyApplyMenuSelection(controlList, highlight);
        controlList[highlight]->drawButton(mc, mouseX, mouseY);
        dsiBottomCanvasLayer(0);
    }
    dsiBottomCanvasEnd();
    return true;
}

namespace
{
std::string g_dsiLastSplash; // the title screen's splash, kept for the other menus' top screen
}

bool GuiMainMenu::dsiSubMenuBackdropAvailable(Minecraft *mc)
{
    if (mc == nullptr || mc->gameSettings == nullptr || mc->renderEngine == nullptr || mc->fontRenderer == nullptr)
        return false;
    // Legacy UI off: the vanilla option screens use the same split, with a still
    // panorama face and the vanilla logo.
    return !mc->gameSettings->legacyUI || mc->renderEngine->hasResource(legacyPanoramaResourcePath());
}

bool GuiMainMenu::dsiSplitMenuWanted(Minecraft *mc, GuiScreen *screen)
{
    if (screen == nullptr || mc->theWorld != nullptr || dynamic_cast<GuiMainMenu *>(screen) != nullptr ||
        !dsiSubMenuBackdropAvailable(mc))
        return false;
    // The multiplayer screens (local/online choice, server list, direct connect, LAN
    // join, connecting...) stay on the top screen, so the virtual keyboard keeps the
    // bottom one (user request).
    const char *const name = typeid(*screen).name();
    if (!mc->gameSettings->legacyUI)
    {
        // Vanilla screens: only the plain button screens, whose widgets all go through
        // the recorded drawing. Lists (worlds, packs, languages) draw their rows
        // straight to the 3D engine and stay on the top screen.
        static const char *const kVanilla[] = {"GuiOptions", "GuiVideoSettings", "GuiControls", "GuiOptiCraftOptions", "GuiBetaOptions"};
        for (const char *needle : kVanilla)
            if (std::strstr(name, needle) != nullptr)
                return true;
        return false;
    }
    static const char *const kTopOnly[] = {"Multiplayer", "GuiDsi", "Server", "Connect", "Disconnected"};
    for (const char *needle : kTopOnly)
        if (std::strstr(name, needle) != nullptr)
            return false;
    return true;
}

// The still panorama behind a menu on the bottom screen (what the title shows).
void GuiMainMenu::dsiDrawSubMenuBottomBackdrop(Minecraft *mc, int_t width, int_t height)
{
    if (!mc->gameSettings->legacyUI)
    {
        // Vanilla's dirt background, tiled and darkened as the 3D engine draws it.
        static CachedTextureId cachedDirt;
        const int_t dirt = cachedDirt.get(mc->renderEngine, "/gui/background.png");
        if (dirt > 0)
        {
            for (int_t ty = 0; ty < height; ty += 32)
                for (int_t tx = 0; tx < width; tx += 32)
                    dsiBottomCanvasTexScaled(static_cast<int>(dirt), tx, ty, 32, 32, 0, 0, 256, 256, false);
            dsiBottomCanvasFill(0, 0, width, height, 0xe0000000u);
        }
        else
            dsiBottomCanvasFill(0, 0, width, height, 0xff2b2f38u);
        return;
    }
    static CachedTextureId cachedPanorama;
    const int_t texture = cachedPanorama.get(mc->renderEngine, legacyPanoramaResourcePath());
    int_t tw = 0, th = 0;
    if (texture > 0 && mc->renderEngine->getTextureDimensions(texture, &tw, &th) && tw > 0 && th > 0)
    {
        const LegacyPanoramaUv uv = legacyPanoramaUv(width, height, tw, th, 0.4f);
        const int_t u = static_cast<int_t>(uv.u0 * static_cast<float_t>(tw)) * 256 / tw;
        const int_t v = static_cast<int_t>(uv.v0 * 256.0f);
        const int_t uw = std::max<int_t>(1, static_cast<int_t>((uv.u1 - uv.u0) * 256.0f));
        const int_t vh = std::max<int_t>(1, static_cast<int_t>((uv.v1 - uv.v0) * 256.0f));
        dsiBottomCanvasTexScaled(static_cast<int>(texture), 0, 0, width, height,
            static_cast<int>(u), static_cast<int>(v), static_cast<int>(uw), static_cast<int>(vh), false);
    }
    else
        dsiBottomCanvasFill(0, 0, width, height, 0xff2b2f38u);
}

// The title's top screen (panorama, banner, splash) for the other menus, drawn
// over whatever the screen itself put there.
void GuiMainMenu::dsiDrawSubMenuTop(Minecraft *mc, int_t width, int_t height, float_t partialTick)
{
    if (!mc->gameSettings->legacyUI)
    {
        // Vanilla: a still panorama face and the Minecraft logo, no buttons.
        Tessellator *tess = &Tessellator::instance;
        static CachedTextureId cachedFace, cachedLogo;
        renderDisable(RenderCapability::Lighting);
        renderDisable(RenderCapability::Fog);
        const int_t faceId = cachedFace.get(mc->renderEngine, "/title/bg/panorama0.png");
        if (faceId > 0)
        {
            renderBindTexture(faceId);
            renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            tess->startDrawingQuads();
            tess->setColorOpaque_I(0xffffff);
            tess->addVertexWithUV(0, height, 0.0, 0.0, 1.0);
            tess->addVertexWithUV(width, height, 0.0, 1.0, 1.0);
            tess->addVertexWithUV(width, 0, 0.0, 1.0, 0.0);
            tess->addVertexWithUV(0, 0, 0.0, 0.0, 0.0);
            tess->draw();
        }
        const int_t logoId = cachedLogo.get(mc->renderEngine, "/title/mclogo.png");
        if (logoId > 0)
        {
            renderBindTexture(logoId);
            renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            const float_t scale = static_cast<float_t>(width) < 290.0f ? (static_cast<float_t>(width) - 16.0f) / 274.0f : 1.0f;
            const float_t x0 = static_cast<float_t>(width) / 2.0f - 137.0f * scale;
            const float_t y0 = static_cast<float_t>(height) / 4.0f;
            auto piece = [&](float_t dx, int_t v)
            {
                const float_t x1 = x0 + dx * scale, x2 = x1 + 155.0f * scale;
                const float_t y1 = y0, y2 = y0 + 44.0f * scale;
                const float_t u0 = 0.0f, u1 = 155.0f / 256.0f;
                const float_t v0 = static_cast<float_t>(v) / 256.0f, v1 = static_cast<float_t>(v + 44) / 256.0f;
                tess->startDrawingQuads();
                tess->addVertexWithUV(x1, y2, 0.0, u0, v1);
                tess->addVertexWithUV(x2, y2, 0.0, u1, v1);
                tess->addVertexWithUV(x2, y1, 0.0, u1, v0);
                tess->addVertexWithUV(x1, y1, 0.0, u0, v0);
                tess->draw();
            };
            piece(0.0f, 0);
            piece(155.0f, 45);
        }
        return;
    }
    legacyDrawPanorama(mc, width, height, legacyScenePanoramaTimer(), partialTick, 0.0f);

    const LegacySceneLayout scene = legacySceneLayout(width, height);
    LegacyMainMenuLayout titleLayout{};
    titleLayout.titleY = scene.titleY + height / 10;
    titleLayout.titleMaxWidth = scene.titleMaxWidth * 11 / 10;
    titleLayout.titleMaxHeight = scene.titleMaxHeight * 11 / 10;
    LegacyUiRect rect{};
    const bool titleDrawn = legacyDrawTitleTexture(mc, titleLayout, width, 0.0f, &rect);
    if (g_dsiLastSplash.empty())
        return;

    FontRenderer *font = mc->fontRenderer;
    const float_t splashScaleRaw = 1.8f - MathHelper::abs(MathHelper::sin(
        (static_cast<float_t>(System::currentTimeMillis() % 1000LL) / 1000.0f) * 3.1415927f * 2.0f) * 0.1f);
    const float_t splashScale = 1.5f * splashScaleRaw / 1.8f;
    const int_t splashTextWidth = font->getStringWidth(g_dsiLastSplash);
    const float_t splashWidth = static_cast<float_t>(splashTextWidth) * splashScale;
    const float_t bandTop = titleDrawn ? static_cast<float_t>(rect.y + rect.height) : 74.0f;
    const float_t bandBottom = static_cast<float_t>(legacyHintRowY(height));
    const float_t centerY = (bandTop + bandBottom) * 0.5f + (bandBottom - bandTop) * 0.10f + 4.0f * splashScale;
    float_t centerX = static_cast<float_t>(width / 2);
    if (centerX + splashWidth * 0.5f > static_cast<float_t>(width - 4))
        centerX = static_cast<float_t>(width - 4) - splashWidth * 0.5f;
    if (centerX - splashWidth * 0.5f < 4.0f)
        centerX = 4.0f + splashWidth * 0.5f;
    renderPushMatrix();
    renderTranslate(centerX, centerY, 0.0f);
    renderScale(splashScale, splashScale, splashScale);
    font->drawStringWithShadow(g_dsiLastSplash, -splashTextWidth / 2, -8, 0xffff00);
    renderPopMatrix();
}
#endif

void GuiMainMenu::actionPerformed(GuiButton *button)
{
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    if (!dsiMenuRevealed)
    {
        dsiRevealMenu();
        return;
    }
#endif
    if (button->id == 0)
    {
        if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
            mc->displayGuiScreen(new LegacyHelpOptions(this, mc->gameSettings));
        else
            mc->displayGuiScreen(new GuiOptions(this, mc->gameSettings));
    }
    if (button->id == 5)
    {
        if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
            mc->displayGuiScreen(new LegacyLanguageOptions(this, mc->gameSettings));
        else
            mc->displayGuiScreen(new GuiLanguage(this, mc->gameSettings));
    }
    if (button->id == 1)
    {
        if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
            mc->displayGuiScreen(new LegacyPlayGameScreen(this));
        else
            mc->displayGuiScreen(new GuiSelectWorld(this));
    }
#if PLATFORM_DSI
    // Local (DS-to-DS wireless) or online (server list); either one switches its
    // Wi-Fi mode on only when chosen.
#if (!defined(DSI_NTR_BUILD) || defined(DSI_NTR_NET))
    if (button->id == 2) mc->displayGuiScreen(new GuiDsiMultiplayerChoice(this));
#endif
#else
    if (button->id == 2) mc->displayGuiScreen(new GuiMultiplayer(this));
#endif
#if !defined(DSI_NTR_BUILD)
    if (button->id == 3)
    {
        if (mc->gameSettings != nullptr && mc->gameSettings->legacyUI)
            mc->displayGuiScreen(new LegacyTexturePackOptions(this, mc->gameSettings));
        else
            mc->displayGuiScreen(new GuiTexturePacks(this));
    }
#endif
    if (button->id == 4) mc->shutdown();
}

void GuiMainMenu::drawPanorama(int_t, int_t, float_t partialTick, float_t aspectRatio)
{
    Tessellator *tess = &Tessellator::instance;

    renderMatrixMode(RenderMatrixMode::Projection);
    renderPushMatrix();
    renderLoadIdentity();
    setPerspective(120.0f, aspectRatio, 0.05f, 10.0f);
    renderMatrixMode(RenderMatrixMode::ModelView);
    renderPushMatrix();
    renderLoadIdentity();
    renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    renderRotate(180.0f, 1.0f, 0.0f, 0.0f);
    renderEnable(RenderCapability::Blend);
    renderDisable(RenderCapability::AlphaTest);
    renderDisable(RenderCapability::CullFace);
    renderDepthMask(false);
    renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);

    // Platform policy keeps the desktop/Wii visual accumulation while letting
    // PS2 use a much cheaper 2x2 cubemap accumulation (24 draws instead of 384).
    const int_t sampleGrid = ClientPlatformPolicy::panoramaSampleGrid();
    for (int_t sample = 0; sample < sampleGrid * sampleGrid; ++sample)
    {
        renderPushMatrix();
        const float_t offsetX = ((static_cast<float_t>(sample % sampleGrid) / sampleGrid) - 0.5f) / 64.0f;
        const float_t offsetY = ((static_cast<float_t>(sample / sampleGrid) / sampleGrid) - 0.5f) / 64.0f;
        renderTranslate(offsetX, offsetY, 0.0f);
        renderRotate(MathHelper::sin((static_cast<float_t>(panoramaTimer) + partialTick) / 400.0f) * 25.0f + 20.0f,
            1.0f, 0.0f, 0.0f);
        renderRotate(-(static_cast<float_t>(panoramaTimer) + partialTick) * 0.1f, 0.0f, 1.0f, 0.0f);

        for (int_t face = 0; face < 6; ++face)
        {
            renderPushMatrix();
            if (face == 1) renderRotate(90.0f, 0.0f, 1.0f, 0.0f);
            if (face == 2) renderRotate(180.0f, 0.0f, 1.0f, 0.0f);
            if (face == 3) renderRotate(-90.0f, 0.0f, 1.0f, 0.0f);
            if (face == 4) renderRotate(90.0f, 1.0f, 0.0f, 0.0f);
            if (face == 5) renderRotate(-90.0f, 1.0f, 0.0f, 0.0f);

            mc->renderEngine->bindTexture(mc->renderEngine->getTexture(
                "/title/bg/panorama" + std::to_string(face) + ".png"));
            tess->startDrawingQuads();
            tess->setColorRGBA_I(0xffffff, 255 / (sample + 1));
            tess->addVertexWithUV(-1.0, -1.0, 1.0, 0.0, 0.0);
            tess->addVertexWithUV(1.0, -1.0, 1.0, 1.0, 0.0);
            tess->addVertexWithUV(1.0, 1.0, 1.0, 1.0, 1.0);
            tess->addVertexWithUV(-1.0, 1.0, 1.0, 0.0, 1.0);
            tess->draw();
            renderPopMatrix();
        }

        renderPopMatrix();
        renderColorMask(true, true, true, false);
    }

    tess->setTranslation(0.0, 0.0, 0.0);
    renderColorMask(true, true, true, true);
    renderMatrixMode(RenderMatrixMode::Projection);
    renderPopMatrix();
    renderMatrixMode(RenderMatrixMode::ModelView);
    renderPopMatrix();
    renderDepthMask(true);
    renderEnable(RenderCapability::CullFace);
    renderEnable(RenderCapability::AlphaTest);
    renderEnable(RenderCapability::DepthTest);
}

void GuiMainMenu::rotateAndBlurSkybox(float_t, bool copyFramebuffer)
{
    if (viewportTexture < 0)
        return;

    mc->renderEngine->bindTexture(viewportTexture);
    if (copyFramebuffer && !renderCopyFramebufferToBoundTexture(0, 0, 256, 256))
        return;

    renderTextureParameters(true, false, false);
    renderEnable(RenderCapability::Blend);
    renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
    renderColorMask(true, true, true, false);

    Tessellator *tess = &Tessellator::instance;
    tess->startDrawingQuads();
    const int_t samples = 3;
    for (int_t i = 0; i < samples; ++i)
    {
        tess->setColorRGBA_F(1.0f, 1.0f, 1.0f, 1.0f / static_cast<float_t>(i + 1));
        const float_t offset = static_cast<float_t>(i - samples / 2) / 256.0f;
        tess->addVertexWithUV(width, height, zLevel, 0.0f + offset, 0.0f);
        tess->addVertexWithUV(width, 0, zLevel, 1.0f + offset, 0.0f);
        tess->addVertexWithUV(0, 0, zLevel, 1.0f + offset, 1.0f);
        tess->addVertexWithUV(0, height, zLevel, 0.0f + offset, 1.0f);
    }
    tess->draw();
    renderColorMask(true, true, true, true);
    renderDisable(RenderCapability::Blend);
}

void GuiMainMenu::renderSkybox(int_t mouseX, int_t mouseY, float_t partialTick)
{
    bool canBlur = viewportTexture >= 0;

    if (canBlur)
    {
        renderViewport(0, 0, 256, 256);
        drawPanorama(mouseX, mouseY, partialTick, 1.0f);
        mc->renderEngine->bindTexture(viewportTexture);
        canBlur = renderCopyFramebufferToBoundTexture(0, 0, 256, 256);
    }

    if (!canBlur)
    {
        renderViewport(0, 0, mc->displayWidth, mc->displayHeight);
        const float_t aspect = mc->displayHeight > 0
            ? static_cast<float_t>(mc->displayWidth) / static_cast<float_t>(mc->displayHeight)
            : 1.0f;
        drawPanorama(mouseX, mouseY, partialTick, aspect);
        return;
    }

    rotateAndBlurSkybox(partialTick, false);
    for (int_t i = 1; i < 8; ++i)
        rotateAndBlurSkybox(partialTick);

    renderViewport(0, 0, mc->displayWidth, mc->displayHeight);
    mc->renderEngine->bindTexture(viewportTexture);
    renderTextureParameters(true, false, false);

    Tessellator *tess = &Tessellator::instance;
    tess->startDrawingQuads();
    const float_t scale = width > height ? 120.0f / static_cast<float_t>(width)
                                         : 120.0f / static_cast<float_t>(height);
    const float_t v = static_cast<float_t>(height) * scale / 256.0f;
    const float_t u = static_cast<float_t>(width) * scale / 256.0f;
    tess->setColorRGBA_F(1.0f, 1.0f, 1.0f, 1.0f);
    tess->addVertexWithUV(0.0, height, zLevel, 0.5f - v, 0.5f + u);
    tess->addVertexWithUV(width, height, zLevel, 0.5f - v, 0.5f - u);
    tess->addVertexWithUV(width, 0.0, zLevel, 0.5f + v, 0.5f - u);
    tess->addVertexWithUV(0.0, 0.0, zLevel, 0.5f + v, 0.5f + u);
    tess->draw();
}

void GuiMainMenu::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
#if PLATFORM_DSI
    long_t dsiPhaseStart = System::nanoTime();
    {
        // Heap at the title screen once its textures are in (log line "heap
        // checkpoint"), twice: just after the first frame and a second later.
        static int s_menuFrames = 0;
        ++s_menuFrames;
        if (s_menuFrames == 2)
            platformMemoryCheckpoint("title screen, first frames");
        else if (s_menuFrames == 90)
            platformMemoryCheckpoint("title screen, settled");
    }
#endif
    const bool legacyUi = mc->gameSettings != nullptr && mc->gameSettings->legacyUI;
    hoveredControlIndex = legacyUi ? legacyHoveredSelectableButton(controlList, mouseX, mouseY) : -1;
    if (hoveredControlIndex >= 0)
        selectedControlIndex = hoveredControlIndex;
    const bool legacyPanoramaDrawn = legacyUi && legacyPanoramaAvailable &&
        legacyDrawPanorama(mc, width, height, legacyScenePanoramaTimer(), partialTick, zLevel);

    if (!legacyPanoramaDrawn)
        renderSkybox(mouseX, mouseY, partialTick);

#if PLATFORM_DSI
    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.background, g_dsiMenuTiming.maxBackground, now - dsiPhaseStart);
        dsiPhaseStart = now;
    }
#endif

    if (legacyPanoramaDrawn)
    {
        // Legacy Console uses the panorama itself as the soft background. Keep
        // only a subtle darkening layer so the menu remains readable without
        // the expensive Java cubemap blur/white wash.
        drawGradientRect(0, 0, width, height,
            static_cast<int_t>(0x18000000u), static_cast<int_t>(0x50000000u));
    }
    else
    {
#if PLATFORM_DSI
        // No white wash over the vanilla panorama on the DSi: it read as a grey film like
        // Legacy Look's gamma. Only the darkening toward the bottom stays.
        drawGradientRect(0, 0, width, height, 0x00000000, static_cast<int_t>(0x50000000u));
#else
        drawGradientRect(0, 0, width, height, static_cast<int_t>(0x80ffffffu), 0x00ffffff);
        drawGradientRect(0, 0, width, height, 0x00000000, static_cast<int_t>(0x80000000u));
#endif
    }

    LegacyUiRect legacyTitleRect{};
    bool legacyTitleDrawn = false;
    if (legacyUi)
    {
        const LegacySceneLayout scene = legacySceneLayout(width, height);
        LegacyMainMenuLayout titleLayout{};
        titleLayout.titleY = scene.titleY;
        titleLayout.titleMaxWidth = scene.titleMaxWidth;
        titleLayout.titleMaxHeight = scene.titleMaxHeight;
#if PLATFORM_DSI && DSI_BOTTOM_MENU
        // As on the 3DS: the top screen carries only banner + splash + prompt,
        // so the banner sits lower and runs a tenth larger.
        titleLayout.titleY += height / 10;
        titleLayout.titleMaxWidth = titleLayout.titleMaxWidth * 11 / 10;
        titleLayout.titleMaxHeight = titleLayout.titleMaxHeight * 11 / 10;
#endif
        legacyTitleDrawn = legacyDrawTitleTexture(mc, titleLayout, width, zLevel, &legacyTitleRect);
    }

    Tessellator *tess = &Tessellator::instance;
    if (!legacyTitleDrawn)
    {
        const int_t logoWidth = 274;
        const int_t logoY = 30;
        renderBindTexture(mc->renderEngine->getTexture("/title/mclogo.png"));
        renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);

        // Vanilla assumes a logical canvas wide enough for a 274px logo --
        // true on desktop, where ScaledResolution's scale-factor search never
        // goes below 320. DSi's non-legacy GUI is instead pinned 1:1 to its
        // native 256px-wide screen (PLATFORM_FORCE_GUI_SCALE, see
        // DsiPresentationTuning.h), narrower than the logo itself -- real
        // hardware showed it overflowing the whole screen width and
        // overlapping the Singleplayer button below it. Scale the whole draw
        // down around its own horizontal centre instead of changing the tile
        // w/h arguments below, which are also the texture-sample regions
        // drawTexturedModalRect() reads with its own hardcoded 1/256 UV scale
        // (Gui.cpp) -- resizing those would sample the wrong part of the
        // (still full-size) texture rather than just shrink it.
        const float_t logoScale = static_cast<float_t>(width) < static_cast<float_t>(logoWidth) + 16.0f
            ? (static_cast<float_t>(width) - 16.0f) / static_cast<float_t>(logoWidth)
            : 1.0f;
        renderPushMatrix();
        renderTranslate(static_cast<float_t>(width) / 2.0f, 0.0f, 0.0f);
        renderScale(logoScale, logoScale, 1.0f);
        const int_t logoX = -logoWidth / 2;

        if (updateCounter < 1.0E-4f)
        {
            drawTexturedModalRect(logoX, logoY, 0, 0, 99, 44);
            drawTexturedModalRect(logoX + 99, logoY, 129, 0, 27, 44);
            drawTexturedModalRect(logoX + 125, logoY, 126, 0, 3, 44);
            drawTexturedModalRect(logoX + 128, logoY, 99, 0, 26, 44);
            drawTexturedModalRect(logoX + 155, logoY, 0, 45, 155, 44);
        }
        else
        {
            drawTexturedModalRect(logoX, logoY, 0, 0, 155, 44);
            drawTexturedModalRect(logoX + 155, logoY, 0, 45, 155, 44);
        }
        renderPopMatrix();
    }

#if PLATFORM_DSI
    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.title, g_dsiMenuTiming.maxTitle, now - dsiPhaseStart);
        dsiPhaseStart = now;
    }
#endif

    if (cachedSplashWidthText != splashText)
    {
        cachedSplashWidthText = splashText;
        cachedSplashWidth = fontRenderer->getStringWidth(splashText);
    }

    tess->setColorOpaque_I(0xffffff);
    const float_t splashScaleRaw = 1.8f - MathHelper::abs(MathHelper::sin(
        (static_cast<float_t>(System::currentTimeMillis() % 1000LL) / 1000.0f) * 3.1415927f * 2.0f) * 0.1f);
    float_t splashScale = (splashScaleRaw * 100.0f) /
        static_cast<float_t>(cachedSplashWidth + 32);

    // The splash normalises itself to a constant width, a rule tuned against the
    // 274 px vanilla logo. The Legacy banner instead scales with the screen, so the
    // splash kept its desktop size while the banner shrank and ended up written
    // across the title: it covered 54 % of the banner at a small resolution against
    // vanilla's 43 %. Scaling it with the banner, and insetting its anchor by the
    // same factor, holds that overlap constant at every resolution.
    constexpr float_t VANILLA_LOGO_WIDTH = 274.0f;
    // Vanilla's proportion, trimmed: the Legacy banner is wide and thin, so a splash
    // sized like vanilla's reads as heavier over it than over the chunky Java logo.
    constexpr float_t SPLASH_TITLE_TRIM = 0.85f;
#ifdef PS2_PLATFORM
    constexpr float_t SPLASH_ANCHOR_INSET = 28.0f;
#else
    constexpr float_t SPLASH_ANCHOR_INSET = 34.0f;
#endif
    float_t titleFactor = 1.0f;
    if (legacyTitleDrawn && legacyTitleRect.width > 0)
    {
        titleFactor = (static_cast<float_t>(legacyTitleRect.width) / VANILLA_LOGO_WIDTH) *
            SPLASH_TITLE_TRIM;
        splashScale *= titleFactor;
    }

#if PLATFORM_DSI && DSI_BOTTOM_MENU
    // The 3DS split: the splash is a straight centred line at a fixed size,
    // in the band between the banner and the prompt row.
    splashScale = 1.5f * splashScaleRaw / 1.8f;
#endif
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    g_dsiLastSplash = splashText;
#endif
    const float_t splashWidth = static_cast<float_t>(cachedSplashWidth) * splashScale;
    float_t splashCenterX = legacyTitleDrawn
        ? static_cast<float_t>(legacyTitleRect.x + legacyTitleRect.width) - SPLASH_ANCHOR_INSET * titleFactor
        : static_cast<float_t>(width / 2 + 90);
#if PLATFORM_DSI && DSI_BOTTOM_MENU
    splashCenterX = static_cast<float_t>(width / 2);
    const float_t splashBandTop = legacyTitleDrawn
        ? static_cast<float_t>(legacyTitleRect.y + legacyTitleRect.height) : 74.0f;
    const float_t splashBandBottom = static_cast<float_t>(legacyHintRowY(height));
    const float_t splashCenterY = (splashBandTop + splashBandBottom) * 0.5f +
        (splashBandBottom - splashBandTop) * 0.10f + 4.0f * splashScale;
#else
    const float_t splashCenterY = legacyTitleDrawn
        ? static_cast<float_t>(legacyTitleRect.y + legacyTitleRect.height - 2)
        : 70.0f;
#endif
    // A narrow window would otherwise push the splash past the edge of the screen.
    if (splashCenterX + splashWidth * 0.5f > static_cast<float_t>(width - 4))
        splashCenterX = static_cast<float_t>(width - 4) - splashWidth * 0.5f;
    if (splashCenterX - splashWidth * 0.5f < 4.0f)
        splashCenterX = 4.0f + splashWidth * 0.5f;

    renderPushMatrix();
    renderTranslate(splashCenterX, splashCenterY, 0.0f);
#if !(PLATFORM_DSI && DSI_BOTTOM_MENU)
    renderRotate(-20.0f, 0.0f, 0.0f, 1.0f);
#endif
    renderScale(splashScale, splashScale, splashScale);
    fontRenderer->drawStringWithShadow(splashText, -cachedSplashWidth / 2, -8, 0xffff00);
    renderPopMatrix();

#if PLATFORM_DSI
    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.splash, g_dsiMenuTiming.maxSplash, now - dsiPhaseStart);
        dsiPhaseStart = now;
    }
#endif

#if PLATFORM_DSI && DSI_BOTTOM_MENU
    // The 3DS select prompt along the bottom of the top screen, on a
    // translucent strip, once the gate is lifted: "(A) Select", the A in a
    // ring drawn as quads.
    if (dsiMenuRevealed)
    {
        const std::string action = "Select";
        constexpr float_t GLYPH_RADIUS_OUT = 7.0f;
        constexpr float_t GLYPH_RADIUS_IN = 5.6f;
        constexpr int_t GLYPH_TEXT_GAP = 3;
        const int_t glyphSize = static_cast<int_t>(GLYPH_RADIUS_OUT * 2.0f);
        const int_t textWidth = fontRenderer->getStringWidth(action);
        const int_t rowY = legacyHintRowY(height);
        const int_t left = (width - (glyphSize + GLYPH_TEXT_GAP + textWidth)) / 2;
        const float_t glyphCenterX = static_cast<float_t>(left) + GLYPH_RADIUS_OUT;
        const float_t glyphCenterY = static_cast<float_t>(rowY) + 4.0f;
        drawRect(0, rowY - 3, width, height, static_cast<int_t>(0x88000000u));
        renderDisable(RenderCapability::Texture2D);
        tess->setColorOpaque_I(0xf0f0f0);
        tess->startDrawingQuads();
        constexpr int GLYPH_SEGMENTS = 12;
        for (int i = 0; i < GLYPH_SEGMENTS; ++i)
        {
            const float a0 = (static_cast<float>(i) * 6.2831853f) / GLYPH_SEGMENTS;
            const float a1 = (static_cast<float>(i + 1) * 6.2831853f) / GLYPH_SEGMENTS;
            const float c0 = MathHelper::cos(a0), s0v = MathHelper::sin(a0);
            const float c1 = MathHelper::cos(a1), s1v = MathHelper::sin(a1);
            tess->addVertex(glyphCenterX + c0 * GLYPH_RADIUS_OUT, glyphCenterY + s0v * GLYPH_RADIUS_OUT, zLevel);
            tess->addVertex(glyphCenterX + c1 * GLYPH_RADIUS_OUT, glyphCenterY + s1v * GLYPH_RADIUS_OUT, zLevel);
            tess->addVertex(glyphCenterX + c1 * GLYPH_RADIUS_IN, glyphCenterY + s1v * GLYPH_RADIUS_IN, zLevel);
            tess->addVertex(glyphCenterX + c0 * GLYPH_RADIUS_IN, glyphCenterY + s0v * GLYPH_RADIUS_IN, zLevel);
        }
        tess->draw();
        renderEnable(RenderCapability::Texture2D);
        fontRenderer->drawStringWithShadow("A", static_cast<int_t>(glyphCenterX) - fontRenderer->getStringWidth("A") / 2,
            rowY, 0xf0f0f0);
        fontRenderer->drawStringWithShadow(action, left + glyphSize + GLYPH_TEXT_GAP, rowY, 0xf0f0f0);
    }
#else
    if (!legacyUi)
    {
        drawString(fontRenderer, "Minecraft 1.2.5", 2, height - 10, 0xffffff);
        const std::string copyright = "Copyright Mojang AB. Do not distribute!";
        drawString(fontRenderer, copyright, width - fontRenderer->getStringWidth(copyright) - 2, height - 10, 0xffffff);
    }
    else
    {
        syncLegacySelection();
        drawLegacyMenuHints(fontRenderer, width, height, false);
    }
#endif

#if PLATFORM_DSI
    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.hints, g_dsiMenuTiming.maxHints, now - dsiPhaseStart);
        dsiPhaseStart = now;
    }
#endif

#if PLATFORM_DSI && DSI_BOTTOM_MENU
    if (!dsiDrawBottomPanel(mouseX, mouseY, partialTick))
#endif
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);

#if PLATFORM_DSI
    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.buttons, g_dsiMenuTiming.maxButtons, now - dsiPhaseStart);
        dsiPhaseStart = now;
    }

    // Real-hardware diagnostic, requested directly after several rounds of
    // reported lag in this exact screen (severe, and possibly worse after
    // the last fix) with no way to see actual numbers without pulling the
    // SD card's debug.log. mc->debug is already computed once a second by
    // Minecraft::run()'s frame-count loop regardless of which screen is
    // showing -- the same string GuiIngame's F3 overlay reads in-world --
    // just never drawn while a GuiScreen (not GuiIngame) owns the frame, so
    // it has been invisible here specifically until now. Heap usage added
    // alongside it on request, reusing the same numbers Display_dsi.cpp's
    // heartbeat already logs to debug.log every 60 frames -- just surfaced
    // on screen too now instead of only in the log.

    {
        const long_t now = System::nanoTime();
        dsiMenuTimingAccumulate(g_dsiMenuTiming.hud, g_dsiMenuTiming.maxHud, now - dsiPhaseStart);
    }
    dsiMenuTimingReport();
#endif
}
