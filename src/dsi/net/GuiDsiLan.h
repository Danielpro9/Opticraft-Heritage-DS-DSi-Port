#pragma once

// "Open to LAN" screens for the direct DS-to-DS wireless link (see
// DsiLocalLink.h). The host opens the first from the pause menu; the guest
// opens the second from the main menu's Multiplayer button.

#include "net/minecraft/src/GuiScreen.h"

class GuiButton;

// What the main menu's Multiplayer button opens on the DSi: direct DS-to-DS
// wireless (no router) or the usual server list over the console's own Wi-Fi.
class GuiDsiMultiplayerChoice : public GuiScreen
{
public:
    explicit GuiDsiMultiplayerChoice(GuiScreen *parentScreen);
    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;
    bool doesGuiPauseGame() override { return false; }

protected:
    void keyTyped(char_t c, int_t key) override;
    void actionPerformed(GuiButton *button) override;

private:
    GuiScreen *parent;
};

class GuiDsiLanHost : public GuiScreen
{
public:
    explicit GuiDsiLanHost(GuiScreen *parentScreen);
    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;
    bool doesGuiPauseGame() override { return false; }

protected:
    void keyTyped(char_t c, int_t key) override;
    void actionPerformed(GuiButton *button) override;

private:
    GuiScreen *parent;
};

class GuiDsiLanJoin : public GuiScreen
{
public:
    explicit GuiDsiLanJoin(GuiScreen *parentScreen);
    void initGui() override;
    void updateScreen() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;
    bool doesGuiPauseGame() override { return false; }

protected:
    void keyTyped(char_t c, int_t key) override;
    void actionPerformed(GuiButton *button) override;

private:
    static constexpr int kHostButtons = 4;
    GuiScreen *parent;
    GuiButton *hostButtons[kHostButtons] = {};
    bool connecting = false;
};
