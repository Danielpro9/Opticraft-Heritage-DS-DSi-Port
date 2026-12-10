#include "LegacyHeritageOptions.h"

#include "LegacyGuiButton.h"
#include "LegacyHeritagePolicy.h"
#include "LegacyOptionCheckbox.h"
#include "LegacyOptionText.h"
#include "LegacyOptionMetrics.h"
#include "LegacyOptionStyle.h"
#include "net/minecraft/src/EnumOptions.h"
#include "net/minecraft/src/EntityRenderer.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/GuiDeadzoneSettings.h"
#include "net/minecraft/src/GuiTextField.h"
#include "net/minecraft/src/Minecraft.h"
#include "net/minecraft/src/ScaledResolution.h"
#include "net/minecraft/src/Session.h"
#include "platform/PlatformConfig.h"
#include "platform/PlatformUserSettings.h"

#if PLATFORM_DSI
#include "net/minecraft/src/skin/GuiSkinSelector.h"
#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/RenderGlobal.h"
#include "platform/Log.h"
#endif

namespace
{
constexpr int_t BUTTON_ASPECT_RATIO = 603;
constexpr int_t BUTTON_LEGACY_UI = 604;
constexpr int_t BUTTON_LEGACY_LOOK = 605;
constexpr int_t BUTTON_ALTERNATIVE_CONTROLS = 601;
constexpr int_t BUTTON_DEADZONE = 602;
constexpr int_t BUTTON_CHANGE_SKIN = 606;
constexpr int_t BUTTON_LEGACY_CRAFTING = 607;
constexpr int_t BUTTON_AUTO_JUMP = 608;
constexpr int_t BUTTON_BUTTON_LOOK = 609;
constexpr int_t BUTTON_DONE = 600;

}

LegacyHeritageOptions::LegacyHeritageOptions(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue), nameField(nullptr), legacyUiCheckbox(nullptr),
      legacyLookCheckbox(nullptr), legacyCraftingCheckbox(nullptr), alternativeControlsCheckbox(nullptr),
      autoJumpCheckbox(nullptr)
{
}

LegacyHeritageOptions::~LegacyHeritageOptions()
{
    delete nameField;
    nameField = nullptr;
}

void LegacyHeritageOptions::initGui()
{
    int_t rowCount = 6; // player name label, player name field, Legacy UI, Legacy Look, Auto-Jump, Done
#if PLATFORM_HAS_ASPECT_RATIO_OPTION
    ++rowCount;
#endif
#ifdef WII_PLATFORM
    ++rowCount;
#endif
#if PLATFORM_HAS_CONTROLLER_CALIBRATION
    ++rowCount;
#endif
#if PLATFORM_DSI
    ++rowCount; // Change Skin -- see GuiSkinSelector.h
    ++rowCount; // Look with ABXY
    ++rowCount; // Legacy Crafting
#endif

    configureLegacyLayout(rowCount, true, LegacyOptionsLayoutPreset::Compact);
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;
    int_t row = 0;

    delete nameField;
    const int_t nameFieldInset = 2;
    nameField = new GuiTextField(this, fontRenderer, x + nameFieldInset, legacyLayout.rowY(row + 1),
        std::max<int_t>(1, w - nameFieldInset * 2), h,
        settings != nullptr ? settings->playerName : "Player");
    nameField->setMaxStringLength(16);
    nameField->setFocused(false);
    row += 2;

#if PLATFORM_HAS_ASPECT_RATIO_OPTION
    controlList.push_back(new LegacyGuiButton(BUTTON_ASPECT_RATIO, x, legacyLayout.rowY(row++), w, h,
        settings->getKeyBinding(EnumOptions::ASPECT_RATIO)));
#endif

    legacyUiCheckbox = new LegacyOptionCheckbox(BUTTON_LEGACY_UI, x, legacyLayout.rowY(row++), w, h,
        "Legacy UI", settings->legacyUI);
    controlList.push_back(legacyUiCheckbox);

    legacyLookCheckbox = new LegacyOptionCheckbox(BUTTON_LEGACY_LOOK, x, legacyLayout.rowY(row++), w, h,
        "Legacy Look", settings->legacyLook);
    controlList.push_back(legacyLookCheckbox);

    // Legacy Crafting (user request: back in the options): on, a crafting
    // table in the world opens the console crafting screen too. The bottom
    // screen keeps its two buttons either way: the crafting table opens Legacy
    // Crafting, the chest the Java inventory.
#if PLATFORM_DSI
    legacyCraftingCheckbox = new LegacyOptionCheckbox(BUTTON_LEGACY_CRAFTING, x, legacyLayout.rowY(row++), w, h,
        "Legacy Crafting", settings->legacyCrafting);
    controlList.push_back(legacyCraftingCheckbox);
#endif

    autoJumpCheckbox = new LegacyOptionCheckbox(BUTTON_AUTO_JUMP, x, legacyLayout.rowY(row++), w, h,
        "Auto-Jump", settings->autoJump);
    controlList.push_back(autoJumpCheckbox);

#if PLATFORM_DSI
    controlList.push_back(new LegacyOptionCheckbox(BUTTON_BUTTON_LOOK, x, legacyLayout.rowY(row++), w, h,
        "Look with ABXY", settings->buttonLook));
#endif

#ifdef WII_PLATFORM
    alternativeControlsCheckbox = new LegacyOptionCheckbox(BUTTON_ALTERNATIVE_CONTROLS, x,
        legacyLayout.rowY(row++), w, h, "Alternative Controls", settings->alternativeControllerLayout);
    controlList.push_back(alternativeControlsCheckbox);
#endif

#if PLATFORM_HAS_CONTROLLER_CALIBRATION
    controlList.push_back(new LegacyGuiButton(BUTTON_DEADZONE, x, legacyLayout.rowY(row++), w, h,
        "Deadzone Settings"));
#endif

#if PLATFORM_DSI
    controlList.push_back(new LegacyGuiButton(BUTTON_CHANGE_SKIN, x, legacyLayout.rowY(row++), w, h,
        "Change Skin"));
#endif

    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x, legacyLayout.rowY(row), w, h, "Done"));
}

void LegacyHeritageOptions::saveIdentity()
{
    if (settings == nullptr)
        return;
    settings->playerName = sanitizeHeritagePlayerName(nameField != nullptr ? nameField->getText() : "");
    if (mc != nullptr && mc->session != nullptr)
        mc->session->username = settings->playerName;
}

void LegacyHeritageOptions::saveAndClose()
{
    saveIdentity();
    returnToParent();
}

void LegacyHeritageOptions::updateScreen()
{
    LegacyOptionsScreen::updateScreen();
    if (nameField != nullptr)
        nameField->updateCursorCounter();
}

void LegacyHeritageOptions::onGuiClosed()
{
    if (nameField != nullptr)
        nameField->setFocused(false);
}

void LegacyHeritageOptions::keyTyped(char_t c, int_t key)
{
    if (handleLegacyNavigationKey(key))
        return;
    if (nameField != nullptr)
        nameField->textboxKeyTyped(c, key);
}

void LegacyHeritageOptions::mouseClicked(int_t x, int_t y, int_t button)
{
    GuiScreen::mouseClicked(x, y, button);
    if (nameField != nullptr)
        nameField->mouseClicked(x, y, button);
}

void LegacyHeritageOptions::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled || settings == nullptr)
        return;

#if PLATFORM_HAS_ASPECT_RATIO_OPTION
    if (button->id == BUTTON_ASPECT_RATIO)
    {
        saveIdentity();
        settings->setOptionValue(EnumOptions::ASPECT_RATIO, 1);
        ScaledResolution sr(settings, mc->displayWidth, mc->displayHeight);
        setWorldAndResolution(mc, sr.getScaledWidth(), sr.getScaledHeight());
        return;
    }
#endif

    if (button->id == BUTTON_LEGACY_UI)
    {
        const int_t previousScale = settings->guiScale;
        settings->setLegacyUiEnabled(!settings->legacyUI);
        settings->saveOptions();
        if (settings->guiScale != previousScale && mc != nullptr)
        {
            ScaledResolution sr(settings, mc->displayWidth, mc->displayHeight);
            setWorldAndResolution(mc, sr.getScaledWidth(), sr.getScaledHeight());
            return;
        }
        if (legacyUiCheckbox != nullptr)
            legacyUiCheckbox->setChecked(settings->legacyUI);
        return;
    }

    if (button->id == BUTTON_LEGACY_LOOK)
    {
        settings->legacyLook = !settings->legacyLook;
        if (legacyLookCheckbox != nullptr)
            legacyLookCheckbox->setChecked(settings->legacyLook);
        settings->saveOptions();
        if (mc != nullptr && mc->entityRenderer != nullptr)
        {
            mc->entityRenderer->updateWorldLightLevels();
            mc->entityRenderer->legacyLookChanged();
        }
        return;
    }

    if (button->id == BUTTON_BUTTON_LOOK)
    {
        settings->buttonLook = !settings->buttonLook;
        static_cast<LegacyOptionCheckbox *>(button)->setChecked(settings->buttonLook);
        settings->saveOptions();
        return;
    }

    if (button->id == BUTTON_AUTO_JUMP)
    {
        settings->autoJump = !settings->autoJump;
        if (autoJumpCheckbox != nullptr)
            autoJumpCheckbox->setChecked(settings->autoJump);
        settings->saveOptions();
        return;
    }

    if (button->id == BUTTON_LEGACY_CRAFTING)
    {
        settings->legacyCrafting = !settings->legacyCrafting;
        if (legacyCraftingCheckbox != nullptr)
            legacyCraftingCheckbox->setChecked(settings->legacyCrafting);
        settings->saveOptions();
        return;
    }

#ifdef WII_PLATFORM
    if (button->id == BUTTON_ALTERNATIVE_CONTROLS)
    {
        settings->alternativeControllerLayout = !settings->alternativeControllerLayout;
        PlatformUserSettings::setAlternativeControls(settings->alternativeControllerLayout);
        if (alternativeControlsCheckbox != nullptr)
            alternativeControlsCheckbox->setChecked(settings->alternativeControllerLayout);
        settings->saveOptions();
        return;
    }
#endif

#if PLATFORM_HAS_CONTROLLER_CALIBRATION
    if (button->id == BUTTON_DEADZONE)
    {
        saveIdentity();
        settings->saveOptions();
        mc->displayGuiScreen(new GuiDeadzoneSettings(this, settings));
        return;
    }
#endif

#if PLATFORM_DSI
    if (button->id == BUTTON_CHANGE_SKIN)
    {
        saveIdentity();
        settings->saveOptions();
        mc->displayGuiScreen(new GuiSkinSelector(this));
        return;
    }
#endif

    if (button->id == BUTTON_DONE)
    {
        saveAndClose();
        return;
    }
}

void LegacyHeritageOptions::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
    legacyDrawOptionText(fontRenderer, "Player Name", legacyLayout.contentX + 2,
        legacyOptionTextY(legacyLayout.rowY(0), legacyLayout.rowHeight), legacyOptionNormalTextColor());
    if (nameField != nullptr)
        nameField->drawTextBox();
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
