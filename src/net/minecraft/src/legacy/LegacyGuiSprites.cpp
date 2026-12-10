#include "LegacyGuiSprites.h"

#include "net/minecraft/src/Tessellator.h"
#ifdef DSI_PLATFORM
#include "dsi/minecraft/DsiBottomCanvas.h"
#include "client/Minecraft.h"
#include "net/minecraft/src/RenderEngine.h"
#endif

namespace
{
// Source rows of the widget art inside /gui/gui.png.
constexpr int_t BUTTON_SOURCE_WIDTH = 200;
constexpr int_t BUTTON_SOURCE_HEIGHT = 20;
constexpr int_t BUTTON_SOURCE_Y = 46;
constexpr int_t SLIDER_KNOB_SOURCE_Y = 66;
constexpr int_t SLIDER_KNOB_SOURCE_WIDTH = 4;
}

void legacyDrawGuiAtlasRect(int_t x, int_t y, int_t width, int_t height, int_t texX, int_t texY,
    int_t sourceWidth, int_t sourceHeight, float_t zLevel)
{
#ifdef DSI_PLATFORM
    // On the bottom screen (DsiBottomCanvas.h) the quad is recorded instead of
    // drawn: drawn, it landed on the top screen with whatever texture the
    // canvas had left bound (the font sheet's glyphs over the title).
    if (dsiBottomCanvasActive())
    {
        // The widget sheet by name: the canvas's "bound" texture is whatever
        // sheet the text before it used (the font's), not the GL binding the
        // caller made.
        static CachedTextureId cachedGui;
        Minecraft *mc = Minecraft::getMinecraft();
        const int_t gui = mc != nullptr ? cachedGui.get(mc->renderEngine, "/gui/gui.png") : 0;
        if (gui > 0)
            dsiBottomCanvasTexScaled(static_cast<int>(gui), x, y, width, height, texX, texY, sourceWidth, sourceHeight, false);
        return;
    }
#endif
    constexpr float_t INV_ATLAS = 1.0f / 256.0f;
    const float_t u0 = static_cast<float_t>(texX) * INV_ATLAS;
    const float_t u1 = static_cast<float_t>(texX + sourceWidth) * INV_ATLAS;
    const float_t v0 = static_cast<float_t>(texY) * INV_ATLAS;
    const float_t v1 = static_cast<float_t>(texY + sourceHeight) * INV_ATLAS;
    Tessellator *tess = &Tessellator::instance;
    tess->startDrawingQuads();
    tess->addVertexWithUV(x, y + height, zLevel, u0, v1);
    tess->addVertexWithUV(x + width, y + height, zLevel, u1, v1);
    tess->addVertexWithUV(x + width, y, zLevel, u1, v0);
    tess->addVertexWithUV(x, y, zLevel, u0, v0);
    tess->draw();
}

void legacyDrawVanillaButtonBase(int_t x, int_t y, int_t width, int_t height, int_t state,
    float_t zLevel)
{
    const int_t leftWidth = width / 2;
    const int_t rightWidth = width - leftWidth;
    const int_t texY = BUTTON_SOURCE_Y + state * BUTTON_SOURCE_HEIGHT;
    legacyDrawGuiAtlasRect(x, y, leftWidth, height, 0, texY, leftWidth, BUTTON_SOURCE_HEIGHT, zLevel);
    legacyDrawGuiAtlasRect(x + leftWidth, y, rightWidth, height, BUTTON_SOURCE_WIDTH - rightWidth,
        texY, rightWidth, BUTTON_SOURCE_HEIGHT, zLevel);
}

void legacyDrawVanillaSliderKnob(int_t x, int_t y, int_t width, int_t height, float_t zLevel)
{
    const int_t leftWidth = width / 2;
    const int_t rightWidth = width - leftWidth;
    legacyDrawGuiAtlasRect(x, y, leftWidth, height, 0, SLIDER_KNOB_SOURCE_Y,
        SLIDER_KNOB_SOURCE_WIDTH, BUTTON_SOURCE_HEIGHT, zLevel);
    legacyDrawGuiAtlasRect(x + leftWidth, y, rightWidth, height, 196, SLIDER_KNOB_SOURCE_Y,
        SLIDER_KNOB_SOURCE_WIDTH, BUTTON_SOURCE_HEIGHT, zLevel);
}
