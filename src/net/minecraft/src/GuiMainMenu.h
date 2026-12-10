#pragma once

#include "GuiScreen.h"
#include <string>

class GuiButton;

// net.minecraft.src.GuiMainMenu
class GuiMainMenu : public GuiScreen
{
public:
    GuiMainMenu();
    ~GuiMainMenu() override;

    void updateScreen() override;
    bool doesGuiPauseGame() override;

protected:
    bool usesSpecializedMenuNavigation() const override;
    void keyTyped(char_t c, int_t key) override;

public:
    void initGui() override;

protected:
    void actionPerformed(GuiButton *button) override;

public:
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

public:
#if defined(DSI_PLATFORM)
#ifndef DSI_BOTTOM_MENU
#define DSI_BOTTOM_MENU 1
#endif
#if DSI_BOTTOM_MENU
    // The other menu screens (options, worlds, servers...) in the same split: the
    // panorama, banner and splash on the top screen, the screen itself on the
    // bottom one (EntityRenderer calls these around its drawScreen()).
    static bool dsiSubMenuBackdropAvailable(Minecraft *mc);
    static bool dsiSplitMenuWanted(Minecraft *mc, GuiScreen *screen);
    static void dsiDrawSubMenuBottomBackdrop(Minecraft *mc, int_t width, int_t height);
    static void dsiDrawSubMenuTop(Minecraft *mc, int_t width, int_t height, float_t partialTick);
#endif
#endif
private:
    void drawPanorama(int_t mouseX, int_t mouseY, float_t partialTick, float_t aspectRatio);
    void rotateAndBlurSkybox(float_t partialTick, bool copyFramebuffer = true);
    void renderSkybox(int_t mouseX, int_t mouseY, float_t partialTick);
    void syncLegacySelection();
    void moveLegacySelection(int_t direction);
    void activateLegacySelection();
#ifdef DSI_PLATFORM
#ifndef DSI_BOTTOM_MENU
#define DSI_BOTTOM_MENU 1
#endif
#if DSI_BOTTOM_MENU
    // The 3DS port's dual-screen title, on the DSi: logo, splash and the select
    // prompt on the top screen; the panorama, the player card and the button
    // column on the bottom one (DsiBottomCanvas), behind a "Press START" gate.
    void dsiLayoutBottomPanel();
    bool dsiDrawBottomPanel(int_t mouseX, int_t mouseY, float_t partialTick);
    void dsiDrawSkinCard(int_t x, int_t y, int_t w, int_t h);
    void dsiRevealMenu();
    void mouseClicked(int_t x, int_t y, int_t button) override;
    bool dsiMenuRevealed = false;
    int_t dsiColumnX = 0;
#endif
#endif

    float_t updateCounter;
    std::string splashText;
    // splashText is picked once (constructor, or a date-based special
    // message) and never changes per frame, but drawScreen() used to
    // re-measure it three separate times every frame (twice directly, once
    // inside drawCenteredString()) via FontRenderer::getStringWidth() -- which
    // heap-allocates a UTF-16 std::vector and scans it per character every
    // call. Cached the same way GuiButton.h's own cachedWidthString is.
    std::string cachedSplashWidthText;
    int_t cachedSplashWidth = 0;
    GuiButton *multiplayerButton;
    int_t panoramaTimer;
    int_t viewportTexture;
    bool legacyPanoramaAvailable;
    int_t selectedControlIndex;
    int_t hoveredControlIndex;
};
