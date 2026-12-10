#include "GuiDsiLan.h"

#include "DsiLanSync.h"
#include "DsiLocalLink.h"
#include "DsiNetworkSocket.h"

#include "net/minecraft/src/FontRenderer.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/GuiMultiplayer.h"
#include "net/minecraft/src/Session.h"
#include "net/minecraft/src/Minecraft.h"
#include "pc/lwjgl/Keyboard.h"

#include <cstdio>

// ------------------------------------------------------- local / online

GuiDsiMultiplayerChoice::GuiDsiMultiplayerChoice(GuiScreen *parentScreen)
    : parent(parentScreen)
{
}

void GuiDsiMultiplayerChoice::initGui()
{
    // Back from the online list: the Wi-Fi it switched on goes off again
    // (and is free for the local mode).
    DsiNetworkSocket::releaseWifi();
    controlList.clear();
    controlList.push_back(new GuiButton(1, width / 2 - 110, 54, 220, 20, "Local multiplayer (experimental)"));
    controlList.push_back(new GuiButton(2, width / 2 - 110, 98, 220, 20, "Online multiplayer (experimental)"));
    controlList.push_back(new GuiButton(0, width / 2 - 100, height - 26, 200, 20, "Back"));
}

void GuiDsiMultiplayerChoice::actionPerformed(GuiButton *button)
{
    if (button->id == 1)
        mc->displayGuiScreen(new GuiDsiLanJoin(this)); // switches the local Wi-Fi mode on
    else if (button->id == 2)
    {
        // The usual server list. It talks through the DSi's own Wi-Fi settings
        // (the chip is only switched on once a server is chosen).
        if (mc->session == nullptr)
            mc->session = new Session("Player", "");
        mc->displayGuiScreen(new GuiMultiplayer(this));
    }
    else if (button->id == 0)
        mc->displayGuiScreen(parent);
}

void GuiDsiMultiplayerChoice::keyTyped(char_t, int_t key)
{
    if (key == lwjgl::Keyboard::KEY_ESCAPE)
        mc->displayGuiScreen(parent);
}

void GuiDsiMultiplayerChoice::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawDefaultBackground();
    drawCenteredString(fontRenderer, "Multiplayer", width / 2, 12, 0xFFFFFF);
    drawCenteredString(fontRenderer, "Nearby DS consoles, no router needed", width / 2, 78, 0xAAAAAA);
    drawCenteredString(fontRenderer, "1.2.5 servers, over this DSi's Internet settings", width / 2, 122, 0xAAAAAA);
    drawCenteredString(fontRenderer, "Both are experimental and may be unstable", width / 2, 142, 0xFFAA55);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}

// ---------------------------------------------------------------- host

GuiDsiLanHost::GuiDsiLanHost(GuiScreen *parentScreen)
    : parent(parentScreen)
{
    DsiLocalLink::startHost(); // no-op when already hosting
}

void GuiDsiLanHost::initGui()
{
    controlList.clear();
    controlList.push_back(new GuiButton(1, width / 2 - 100, height - 50, 200, 20, "Back to game"));
    controlList.push_back(new GuiButton(0, width / 2 - 100, height - 26, 200, 20, "Stop hosting"));
}

void GuiDsiLanHost::actionPerformed(GuiButton *button)
{
    if (button->id == 0)
    {
        DsiLanSync::shutdown();
        DsiLocalLink::stop();
    }
    // Back to game keeps the room open.
    mc->displayGuiScreen(nullptr);
    mc->setIngameFocus();
}

void GuiDsiLanHost::keyTyped(char_t, int_t key)
{
    if (key == lwjgl::Keyboard::KEY_ESCAPE)
    {
        mc->displayGuiScreen(nullptr);
        mc->setIngameFocus();
    }
}

void GuiDsiLanHost::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawDefaultBackground();
    drawCenteredString(fontRenderer, "Open to LAN", width / 2, 12, 0xFFFFFF);

    char line[64];
    switch (DsiLocalLink::state())
    {
    case DsiLocalLink::RadioStarting:
        drawCenteredString(fontRenderer, "Activating Wi-Fi chip module...", width / 2, 34, 0xFFFF55);
        break;
    case DsiLocalLink::HostStarting:
        drawCenteredString(fontRenderer, "Starting the room...", width / 2, 34, 0xFFFF55);
        break;
    case DsiLocalLink::Hosting:
        drawCenteredString(fontRenderer, "Room open - friends can join from Multiplayer", width / 2, 34, 0x55FF55);
        std::snprintf(line, sizeof(line), "Players: %d / %d", 1 + DsiLocalLink::peerCount(),
            1 + DsiLocalLink::kMaxClients);
        drawCenteredString(fontRenderer, line, width / 2, 50, 0xFFFFFF);
        if (DsiLanSync::peerConnected())
        {
            if (DsiLanSync::playersInSession() > 2)
                std::snprintf(line, sizeof(line), "%d players are in your world", DsiLanSync::playersInSession());
            else
                std::snprintf(line, sizeof(line), "%s is playing with you", DsiLanSync::peerName());
            drawCenteredString(fontRenderer, line, width / 2, 64, 0xAAFFAA);
        }
        break;
    case DsiLocalLink::Failed:
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, 34, 0xFF5555);
        drawCenteredString(fontRenderer, "Stop hosting and try again", width / 2, 46, 0xAAAAAA);
        break;
    default:
        break;
    }
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}

// --------------------------------------------------------------- guest

GuiDsiLanJoin::GuiDsiLanJoin(GuiScreen *parentScreen)
    : parent(parentScreen)
{
    DsiLocalLink::startGuest();
}

void GuiDsiLanJoin::initGui()
{
    controlList.clear();
    for (int i = 0; i < kHostButtons; ++i)
    {
        hostButtons[i] = new GuiButton(10 + i, width / 2 - 100, 44 + i * 22, 200, 20, "");
        hostButtons[i]->enabled2 = false;
        controlList.push_back(hostButtons[i]);
    }
    controlList.push_back(new GuiButton(0, width / 2 - 100, height - 26, 200, 20, "Cancel"));
}

void GuiDsiLanJoin::actionPerformed(GuiButton *button)
{
    if (button->id == 0)
    {
        DsiLocalLink::stop();
        mc->displayGuiScreen(parent);
    }
    else if (button->id >= 10 && button->id < 10 + kHostButtons)
    {
        DsiLocalLink::joinHost(button->id - 10);
    }
}

void GuiDsiLanJoin::keyTyped(char_t, int_t key)
{
    if (key == lwjgl::Keyboard::KEY_ESCAPE)
    {
        DsiLocalLink::stop();
        mc->displayGuiScreen(parent);
    }
}

void GuiDsiLanJoin::updateScreen()
{
    // The host described its world: build it here from the same seed (the
    // terrain is generated on this console, nothing but edits crosses the link).
    if (!connecting && DsiLanSync::welcomeReady())
    {
        connecting = true;
        DsiLanSync::startGuestWorld(mc);
        return;
    }

    const bool scanning = DsiLocalLink::state() == DsiLocalLink::Scanning;
    for (int i = 0; i < kHostButtons; ++i)
    {
        DsiLocalLink::HostEntry entry;
        if (scanning && hostButtons[i] != nullptr && DsiLocalLink::hostEntryAt(i, entry))
        {
            char label[64];
            std::snprintf(label, sizeof(label), "%s  (%d/%d)", entry.name, entry.players, entry.maxPlayers);
            hostButtons[i]->displayString = label;
            hostButtons[i]->enabled = entry.open;
            hostButtons[i]->enabled2 = true;
        }
        else if (hostButtons[i] != nullptr)
            hostButtons[i]->enabled2 = false;
    }
}

void GuiDsiLanJoin::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawDefaultBackground();
    drawCenteredString(fontRenderer, "Join a nearby game", width / 2, 12, 0xFFFFFF);

    switch (DsiLocalLink::state())
    {
    case DsiLocalLink::RadioStarting:
    case DsiLocalLink::GuestStarting:
        drawCenteredString(fontRenderer, "Activating Wi-Fi chip module...", width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Scanning:
        drawCenteredString(fontRenderer,
            DsiLocalLink::hostCount() > 0 ? "Tap a game to join" : "Looking for nearby games...",
            width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Joining:
        drawCenteredString(fontRenderer, "Joining...", width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Connected:
        drawCenteredString(fontRenderer, "Connected - asking the host about its world...", width / 2, 30, 0x55FF55);
        break;
    case DsiLocalLink::Failed:
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, 30, 0xFF5555);
        break;
    default:
        break;
    }
    if (DsiLocalLink::state() == DsiLocalLink::Scanning && DsiLocalLink::failureText()[0] != '\0')
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, height - 44, 0xFF8888);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
