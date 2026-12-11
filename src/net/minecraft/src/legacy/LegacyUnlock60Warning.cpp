#include "LegacyUnlock60Warning.h"

#include "LegacyGuiButton.h"
#include "LegacyOptionMetrics.h"
#include "LegacyOptionText.h"
#include "net/minecraft/src/FontRenderer.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/Minecraft.h"
#include "net/minecraft/src/StringTranslate.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include "dsi/DsiEarlyInit.h"
#endif

namespace
{
constexpr int_t BUTTON_ACCEPT = 820;
constexpr int_t BUTTON_CANCEL = 821;
constexpr int_t kRows = 8; // six for the text, Accept / Cancel, one spare
}

LegacyUnlock60Warning::LegacyUnlock60Warning(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue)
{
}

bool LegacyUnlock60Warning::spanish() const
{
    StringTranslate *tr = StringTranslate::getInstance();
    return tr != nullptr && tr->getCurrentLanguage().rfind("es_", 0) == 0;
}

void LegacyUnlock60Warning::initGui()
{
    configureLegacyLayout(kRows, true, LegacyOptionsLayoutPreset::Compact);
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;
    const bool es = spanish();
    controlList.push_back(new LegacyGuiButton(BUTTON_ACCEPT, x, legacyLayout.rowY(kRows - 1), w / 2 - 2, h,
        es ? "Aceptar" : "Accept"));
    controlList.push_back(new LegacyGuiButton(BUTTON_CANCEL, x + w / 2 + 2, legacyLayout.rowY(kRows - 1),
        w - (w / 2 + 2), h, es ? "Cancelar" : "Cancel"));
}

void LegacyUnlock60Warning::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled)
        return;
    if (button->id == BUTTON_ACCEPT)
    {
#if PLATFORM_DSI
        if (!dsiJavaTerrain())
            dsiSetFrameUnlock60(true);
#endif
        if (settings != nullptr)
            settings->saveOptions();
        returnToParent();
        return;
    }
    if (button->id == BUTTON_CANCEL)
        returnToParent();
}

void LegacyUnlock60Warning::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
    const bool es = spanish();
    const char *title = "60 FPS (experimental)";
#if defined(DSI_NTR_BUILD)
    // The original DS cannot keep 60: unlocked it only goes past 30 now and
    // then, and the terrain still loads more slowly.
    const char *body = es
        ? "Experimental. La DS original no llega a 60 FPS: con suerte pasa de 30 FPS por "
          "momentos. Los chunks y el terreno cargan más lento que a 30 FPS, así que no lo "
          "recomendamos. ¿Activarlo de todos modos?"
        : "Experimental. The original DS can't reach 60 FPS: at best it goes past 30 FPS now "
          "and then. Chunks and terrain load more slowly than at 30 FPS, so we don't "
          "recommend it. Turn it on anyway?";
#else
    const char *body = es
        ? "El modo 60 FPS es experimental y no es del todo estable. Puedes llegar a los 60 FPS, "
          "pero los chunks van a cargar bastante más lento que a 30 FPS, así que no lo recomendamos. "
          "¿Activarlo de todos modos?"
        : "60 FPS mode is experimental and not fully stable. You can reach 60 FPS, but chunks will "
          "load a lot more slowly than at 30 FPS, so we don't recommend it. Turn it on anyway?";
#endif
    const int_t x = legacyLayout.contentX + 2;
    const int_t w = legacyLayout.contentWidth - 4;
    legacyDrawOptionText(fontRenderer, title, x,
        legacyOptionTextY(legacyLayout.rowY(0), legacyLayout.rowHeight), 0xffff55);
    if (fontRenderer != nullptr)
        fontRenderer->drawSplitString(body, x, legacyLayout.rowY(1) + 2, w, 0xffffff);
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
