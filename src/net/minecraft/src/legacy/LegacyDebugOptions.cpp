#include "LegacyDebugOptions.h"

#include "LegacyGuiButton.h"
#include "LegacyOptionCheckbox.h"
#include "LegacyOptionLabel.h"
#include "LegacyMenuHints.h"
#include "LegacyUnlock60Warning.h"
#include "net/minecraft/src/Entity.h"
#include "net/minecraft/src/EntityDragon.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/Minecraft.h"
#include "net/minecraft/src/PlayerController.h"
#include "net/minecraft/src/PlayerControllerCreative.h"
#include "net/minecraft/src/PlayerControllerSP.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldInfo.h"
#include "pc/lwjgl/Keyboard.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include "dsi/DsiEarlyInit.h"
#endif

namespace
{
enum LegacyDebugButtonId
{
    BUTTON_SHOW_FPS = 700,
    BUTTON_EXTENDED_INFO = 701,
    BUTTON_SET_DAY = 702,
    BUTTON_GAME_MODE = 703,
    BUTTON_KEEP_INVENTORY = 704,
    BUTTON_KILL_ENTITIES = 705,
    BUTTON_UNLOCK_60 = 706,
    BUTTON_FILL_SEAMS = 707,
    BUTTON_SHOW_RAM = 708,
    BUTTON_DONE = 799
};

constexpr long_t TICKS_PER_DAY = 24000LL;
constexpr long_t DAY_TIME = 1000LL;
}

LegacyDebugOptions::LegacyDebugOptions(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue),
      showFpsCheckbox(nullptr), extendedInfoCheckbox(nullptr), keepInventoryCheckbox(nullptr), unlock60Checkbox(nullptr), fillSeamsButton(nullptr),
      setDayButton(nullptr), gameModeButton(nullptr), killEntitiesButton(nullptr), multiplayer(false)
{
    drawTitleLogo = false; // no logo above the cheats panel
}

void LegacyDebugOptions::initGui()
{
    configureLegacyLayout(8, true, LegacyOptionsLayoutPreset::Compact);
    {
        // No logo above this panel any more: the space the layout keeps for it
        // pushed the last rows off the bottom of the screen. Centre the panel on
        // what is left between the top edge and the hint row, same size.
        const int_t top = 4;
        const int_t bottom = legacyHintRowY(height) - 4;
        const int_t newY = top + (bottom - top - legacyLayout.panelHeight) / 2;
        if (newY >= top && newY < legacyLayout.panelY)
        {
            const int_t shift = legacyLayout.panelY - newY;
            legacyLayout.panelY -= shift;
            legacyLayout.firstRowY -= shift;
        }
    }
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;

    multiplayer = mc != nullptr && mc->isMultiplayerWorld();

#if defined(DSI_NTR_BUILD)
    // Plain DS: the row is shared with the RAM counter's switch.
    showFpsCheckbox = new LegacyOptionCheckbox(BUTTON_SHOW_FPS, x, legacyLayout.rowY(0), w / 2 - 2, h,
        "Show FPS", settings->showFps);
    showRamCheckbox = new LegacyOptionCheckbox(BUTTON_SHOW_RAM, x + w / 2 + 2, legacyLayout.rowY(0), w - (w / 2 + 2), h,
        "Show RAM", settings->showRam);
#else
    showFpsCheckbox = new LegacyOptionCheckbox(BUTTON_SHOW_FPS, x, legacyLayout.rowY(0), w, h,
        "Show FPS", settings->showFps);
#endif
    extendedInfoCheckbox = new LegacyOptionCheckbox(BUTTON_EXTENDED_INFO, x, legacyLayout.rowY(1), w, h,
        "F3 Extended Info", settings->showDebugInfo);
#if PLATFORM_DSI
    // Row 2 is the "Debug Cheats" label on the other platforms; the nine-row
    // panel does not fit the DSi's small screen, so the label gives way.
    // Unlock 60 FPS: here and in Options > Video (LegacyVideoOptions), one
    // setting behind both -- turning it on from either shows the notice
    // (LegacyUnlock60Warning) first. A Java 1.2.5 world stays at 30 FPS.
    unlock60Checkbox = new LegacyOptionCheckbox(BUTTON_UNLOCK_60, x, legacyLayout.rowY(2), w, h,
        "Unlock 60 FPS", dsiFrameUnlock60Preference() && !dsiJavaTerrain());
#endif
    setDayButton = new LegacyGuiButton(BUTTON_SET_DAY, x, legacyLayout.rowY(3), w, h, "Set Day");
    gameModeButton = new LegacyGuiButton(BUTTON_GAME_MODE, x, legacyLayout.rowY(4), w, h, "");
    keepInventoryCheckbox = new LegacyOptionCheckbox(BUTTON_KEEP_INVENTORY, x, legacyLayout.rowY(5), w, h,
        "Keep Inventory", settings->debugKeepInventory);
#if PLATFORM_DSI
    // The row is shared: there is no ninth one on this screen.
    killEntitiesButton = new LegacyGuiButton(BUTTON_KILL_ENTITIES, x, legacyLayout.rowY(6), w / 2 - 2, h, "Kill Entities");
    fillSeamsButton = new LegacyGuiButton(BUTTON_FILL_SEAMS, x + w / 2 + 2, legacyLayout.rowY(6), w - (w / 2 + 2), h,
        dsiGetEdgeFill() ? "Fill Seams: ON" : "Fill Seams: OFF");
#else
    killEntitiesButton = new LegacyGuiButton(BUTTON_KILL_ENTITIES, x, legacyLayout.rowY(6), w, h, "Kill Entities");
#endif

    setDayButton->enabled = !multiplayer;
    gameModeButton->enabled = !multiplayer;
    keepInventoryCheckbox->enabled = !multiplayer;
    killEntitiesButton->enabled = !multiplayer;

    controlList.push_back(showFpsCheckbox);
    if (showRamCheckbox != nullptr)
        controlList.push_back(showRamCheckbox);
    controlList.push_back(extendedInfoCheckbox);
    if (unlock60Checkbox != nullptr)
        controlList.push_back(unlock60Checkbox);
    controlList.push_back(setDayButton);
    controlList.push_back(gameModeButton);
    controlList.push_back(keepInventoryCheckbox);
    controlList.push_back(killEntitiesButton);
    if (fillSeamsButton != nullptr)
        controlList.push_back(fillSeamsButton);
    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x, legacyLayout.rowY(7), w, h, "Done"));

    syncControls();
}

void LegacyDebugOptions::syncControls()
{
    if (showFpsCheckbox != nullptr)
        showFpsCheckbox->setChecked(settings->showFps);
    if (showRamCheckbox != nullptr)
        showRamCheckbox->setChecked(settings->showRam);
    if (extendedInfoCheckbox != nullptr)
        extendedInfoCheckbox->setChecked(settings->showDebugInfo);
    if (keepInventoryCheckbox != nullptr)
        keepInventoryCheckbox->setChecked(settings->debugKeepInventory);
#if PLATFORM_DSI
    if (unlock60Checkbox != nullptr)
        unlock60Checkbox->setChecked(dsiFrameUnlock60Preference() && !dsiJavaTerrain());
    if (unlock60Checkbox != nullptr)
        unlock60Checkbox->enabled = dsiJavaTerrain() == 0;
#endif
    if (gameModeButton != nullptr)
    {
        const bool creative = mc != nullptr && mc->playerController != nullptr &&
            mc->playerController->isInCreativeMode();
        gameModeButton->displayString = std::string("Game Mode: ") + (creative ? "Creative" : "Survival");
    }
}

void LegacyDebugOptions::setDay()
{
    if (multiplayer || mc == nullptr || mc->theWorld == nullptr)
        return;

    const long_t time = mc->theWorld->getWorldTime();
    const long_t dayStart = time - time % TICKS_PER_DAY;
    mc->theWorld->setWorldTime(dayStart + DAY_TIME);
}

void LegacyDebugOptions::killEntities()
{
    if (multiplayer || mc == nullptr || mc->theWorld == nullptr)
        return;

    std::vector<Entity *> entities = mc->theWorld->getLoadedEntityList();
    for (Entity *entity : entities)
    {
        if (entity == nullptr || entity->isPlayer() || entity->isDead)
            continue;

        EntityDragon *dragon = dynamic_cast<EntityDragon *>(entity);
        if (dragon != nullptr)
        {
            dragon->setHealth(0);
            continue;
        }

        mc->theWorld->setEntityDead(entity);
    }
}

void LegacyDebugOptions::setCreativeMode(bool creative)
{
    if (multiplayer || mc == nullptr || mc->theWorld == nullptr || mc->thePlayer == nullptr)
        return;

    const bool alreadyCreative = mc->playerController != nullptr && mc->playerController->isInCreativeMode();
    if (alreadyCreative == creative)
        return;

    PlayerController *oldController = mc->playerController;
    mc->playerController = creative
        ? static_cast<PlayerController *>(new PlayerControllerCreative(mc))
        : static_cast<PlayerController *>(new PlayerControllerSP(mc));
    delete oldController;

    mc->playerController->onWorldChanged(mc->theWorld);
    mc->playerController->initializePlayer(mc->thePlayer);

    WorldInfo *worldInfo = mc->theWorld->getWorldInfo();
    if (worldInfo != nullptr)
        worldInfo->setGameType(creative ? 1 : 0);
}

void LegacyDebugOptions::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled)
        return;

    switch (button->id)
    {
    case BUTTON_SHOW_FPS:
        settings->showFps = !settings->showFps;
        syncControls();
        return;
    case BUTTON_SHOW_RAM:
        settings->showRam = !settings->showRam;
        syncControls();
        return;
    case BUTTON_EXTENDED_INFO:
        settings->showDebugInfo = !settings->showDebugInfo;
        syncControls();
        return;
#if PLATFORM_DSI
    case BUTTON_FILL_SEAMS:
        dsiSetEdgeFill(!dsiGetEdgeFill());
        if (fillSeamsButton != nullptr)
            fillSeamsButton->displayString = dsiGetEdgeFill() ? "Fill Seams: ON" : "Fill Seams: OFF";
        return;
    case BUTTON_UNLOCK_60:
        if (dsiJavaTerrain())
            return; // Java worlds stay at 30 FPS
        if (dsiFrameUnlock60Preference())
        {
            dsiSetFrameUnlock60(false); // off: no notice
            settings->saveOptions();
            syncControls();
        }
        else if (mc != nullptr)
            mc->displayGuiScreen(new LegacyUnlock60Warning(this, settings, backgroundMode));
        return;
#endif
    case BUTTON_SET_DAY:
        setDay();
        return;
    case BUTTON_GAME_MODE:
        setCreativeMode(mc != nullptr && mc->playerController != nullptr &&
            !mc->playerController->isInCreativeMode());
        syncControls();
        return;
    case BUTTON_KEEP_INVENTORY:
        settings->debugKeepInventory = !settings->debugKeepInventory;
        syncControls();
        return;
    case BUTTON_KILL_ENTITIES:
        killEntities();
        return;
    case BUTTON_DONE:
        returnToParent();
        return;
    default:
        return;
    }
}

void LegacyDebugOptions::keyTyped(char_t c, int_t key)
{
    if (key == lwjgl::Keyboard::KEY_F3)
    {
        mc->displayGuiScreen(nullptr);
        return;
    }
    LegacyOptionsScreen::keyTyped(c, key);
}

void LegacyDebugOptions::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
#if !PLATFORM_DSI
    legacyDrawOptionLabel(fontRenderer, "Debug Cheats", legacyLayout.contentX,
        legacyLayout.rowY(2) + (legacyLayout.rowHeight - 8) / 2);
#endif
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
