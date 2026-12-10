#include "LegacyTexturePackOptions.h"

#include <algorithm>
#include <string>
#include <vector>

#include "LegacyGuiButton.h"
#include "net/minecraft/src/FontRenderer.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/Minecraft.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/TexturePackBase.h"
#include "net/minecraft/src/TexturePackList.h"
#include "platform/Log.h"

namespace
{
constexpr int_t PACK_ROW_BASE = 500;
constexpr int_t BUTTON_PREVIOUS = 590;
constexpr int_t BUTTON_NEXT = 591;
constexpr int_t BUTTON_DONE = 599;
}

LegacyTexturePackOptions::LegacyTexturePackOptions(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue), currentPage(0), visibleRows(6)
{
}

int_t LegacyTexturePackOptions::pageCount() const
{
    const int_t count = mc != nullptr && mc->texturePackList != nullptr
        ? static_cast<int_t>(mc->texturePackList->getAvailableTexturePacks().size()) : 1;
    return std::max<int_t>(1, (count + visibleRows - 1) / visibleRows);
}

void LegacyTexturePackOptions::initGui()
{
    // Two of the rows are the pager and Done.
    visibleRows = std::max<int_t>(3, std::min<int_t>(8,
        legacyOptionsMaxRows(width, height, LegacyOptionsLayoutPreset::Wide) - 2));
    // Picks up packs copied to the card since the list was last read, and
    // makes the texturepacks folder if it is not there.
    if (mc != nullptr && mc->texturePackList != nullptr)
    {
        mc->texturePackList->updateAvailableTexturePacks();
        const auto &packs = mc->texturePackList->getAvailableTexturePacks();
        TexturePackBase *selected = mc->texturePackList->getSelectedTexturePack();
        for (std::size_t index = 0; index < packs.size(); ++index)
            if (packs[index] == selected)
                currentPage = static_cast<int_t>(index) / visibleRows;
    }
    currentPage = std::max<int_t>(0, std::min<int_t>(currentPage, pageCount() - 1));
    configureLegacyLayout(visibleRows + 2, true, LegacyOptionsLayoutPreset::Wide);
    rebuildButtons();
}

void LegacyTexturePackOptions::rebuildButtons()
{
    controlList.clear();
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;

    if (mc != nullptr && mc->texturePackList != nullptr)
    {
        const auto &packs = mc->texturePackList->getAvailableTexturePacks();
        TexturePackBase *selected = mc->texturePackList->getSelectedTexturePack();
        for (int_t row = 0; row < visibleRows; ++row)
        {
            const std::size_t index = static_cast<std::size_t>(currentPage * visibleRows + row);
            if (index >= packs.size())
                break;
            std::string label = packs[index]->texturePackFileName;
            if (label.empty())
                label = "Default";
            if (packs[index] == selected)
                label = "> " + label;
            if (fontRenderer != nullptr)
                label = fontRenderer->trimStringToWidth(label, w - 8);
            controlList.push_back(new LegacyGuiButton(PACK_ROW_BASE + row, x, legacyLayout.rowY(row), w, h, label));
        }
    }

    const int_t navY = legacyLayout.rowY(visibleRows);
    const int_t gap = 2;
    const int_t halfWidth = (w - gap) / 2;
    LegacyGuiButton *previous = new LegacyGuiButton(BUTTON_PREVIOUS, x, navY, halfWidth, h, "Previous");
    LegacyGuiButton *next = new LegacyGuiButton(BUTTON_NEXT, x + halfWidth + gap, navY, w - halfWidth - gap, h, "Next");
    previous->enabled = currentPage > 0;
    next->enabled = currentPage + 1 < pageCount();
    controlList.push_back(previous);
    controlList.push_back(next);
    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x, legacyLayout.rowY(visibleRows + 1), w, h, "Done"));
}

void LegacyTexturePackOptions::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled || mc == nullptr)
        return;

    if (button->id >= PACK_ROW_BASE && button->id < PACK_ROW_BASE + visibleRows && mc->texturePackList != nullptr)
    {
        const auto &packs = mc->texturePackList->getAvailableTexturePacks();
        const std::size_t index = static_cast<std::size_t>(currentPage * visibleRows + (button->id - PACK_ROW_BASE));
        if (index < packs.size() && mc->texturePackList->setTexturePack(packs[index]))
        {
            MC_LOG_INFO("game", "texture pack: '%s'\n", std::string(packs[index]->texturePackFileName).c_str());
            if (mc->renderEngine != nullptr)
            {
                // Every named texture is dropped; each comes back from the new
                // pack the next time it is bound, through the same size and
                // colour reduction as on a first load (the path a world exit
                // already takes for its textures).
                mc->renderEngine->releaseTexturesWithPrefix(std::string(), std::string());
            }
            mc->refreshResources();
            // Section meshes were built against the old atlas.
            if (mc->theWorld != nullptr && mc->renderGlobal != nullptr)
                mc->renderGlobal->loadRenderers();
        }
        rebuildButtons();
        return;
    }

    if (button->id == BUTTON_PREVIOUS)
    {
        currentPage = std::max<int_t>(0, currentPage - 1);
        rebuildButtons();
        return;
    }
    if (button->id == BUTTON_NEXT)
    {
        currentPage = std::min<int_t>(pageCount() - 1, currentPage + 1);
        rebuildButtons();
        return;
    }
    if (button->id == BUTTON_DONE)
    {
        returnToParent();
        return;
    }
}

void LegacyTexturePackOptions::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
