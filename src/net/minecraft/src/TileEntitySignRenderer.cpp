#include "TileEntitySignRenderer.h"

#include "platform/RenderAPI.h"
#include "TileEntitySign.h"
#include "SignModel.h"
#include "Block.h"
#include "FontRenderer.h"
#include "ModelRenderer.h"
#include "RenderEngine.h"
#include "TileEntityRenderer.h"

TileEntitySignRenderer::TileEntitySignRenderer()
    : signModel(new SignModel())
{
}

TileEntitySignRenderer::~TileEntitySignRenderer()
{
    delete signModel;
    signModel = nullptr;
}

bool TileEntitySignRenderer::renderTileEntitySignParts(TileEntitySign *tileentitysign, double d, double d1, double d2,
    bool renderStaticPart, bool renderDynamicPart)
{
    if (tileentitysign == nullptr)
        return false;

    Block *block = tileentitysign->getBlockType();
    renderPushMatrix();
    const float f1 = 0.6666667f;
    if (block == Block::signPost)
    {
        renderTranslate((float)d + 0.5f, (float)d1 + 0.75f * f1, (float)d2 + 0.5f);
        const float f2 = (float)(tileentitysign->getBlockMetadata() * 360) / 16.0f;
        renderRotate(-f2, 0.0f, 1.0f, 0.0f);
        signModel->signStick->showModel = true;
    }
    else
    {
        const int i = tileentitysign->getBlockMetadata();
        float f3 = 0.0f;
        if (i == 2) f3 = 180.0f;
        if (i == 4) f3 = 90.0f;
        if (i == 5) f3 = -90.0f;
        renderTranslate((float)d + 0.5f, (float)d1 + 0.75f * f1, (float)d2 + 0.5f);
        renderRotate(-f3, 0.0f, 1.0f, 0.0f);
        renderTranslate(0.0f, -0.3125f, -0.4375f);
        signModel->signStick->showModel = false;
    }

    if (renderStaticPart)
    {
        // Fires once per visible sign per frame in the normal case.
        static CachedTextureId cachedSignTextureId;
        renderBindTexture(cachedSignTextureId.get(tileEntityRenderer->renderEngine, "/item/sign.png"));
        renderPushMatrix();
        renderScale(f1, -f1, -f1);
        signModel->renderStaticPart();
        renderPopMatrix();
    }

#ifdef DSI_PLATFORM
    // Sign text is up to ~60 quads a sign and unreadable on a 256x192 screen beyond a
    // few blocks: past 8 blocks only the board is drawn (server spawns are full of signs).
    if (renderDynamicPart && (d * d + d1 * d1 + d2 * d2) > 64.0)
        renderDynamicPart = false;
#endif
    if (renderDynamicPart)
    {
        FontRenderer *fontrenderer = getFontRenderer();
        if (fontrenderer != nullptr)
        {
            const float f4 = (1.0f / 60.0f) * f1;
#ifdef DSI_PLATFORM
            // 0.07 put the text 0.005 blocks off the board's face, less than
            // the DS depth buffer tells apart at a few blocks: the letters
            // flickered through the wood (tester report). 0.11: ~0.03 blocks.
            renderTranslate(0.0f, 0.5f * f1, 0.11f * f1);
#else
            renderTranslate(0.0f, 0.5f * f1, 0.07f * f1);
#endif
            renderScale(f4, -f4, f4);
            renderNormal3f(0.0f, 0.0f, -1.0f * f4);
            renderDepthMask(false);
            for (int k = 0; k < 4; k++)
            {
                std::string s = tileentitysign->signText[k];
                if (k == tileentitysign->lineBeingEdited)
                    s = "> " + s + " <";

                int_t width;
                if (tileentitysign->cachedLineValid[k] && tileentitysign->cachedRenderedLine[k] == s)
                {
                    width = tileentitysign->cachedRenderedWidth[k];
                }
                else
                {
                    width = fontrenderer->getStringWidth(s);
                    tileentitysign->cachedRenderedLine[k] = s;
                    tileentitysign->cachedRenderedWidth[k] = width;
                    tileentitysign->cachedLineValid[k] = true;
                }
                fontrenderer->drawString(s, -width / 2, k * 10 - 20, 0);
            }
            renderDepthMask(true);
        }
    }

    renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    renderPopMatrix();
    return true;
}

void TileEntitySignRenderer::renderTileEntitySignAt(TileEntitySign *tileentitysign, double d, double d1, double d2, float f)
{
    (void)f;
    (void)renderTileEntitySignParts(tileentitysign, d, d1, d2, true, true);
}

bool TileEntitySignRenderer::renderStaticPart(TileEntitySign *tileentitysign, double d, double d1, double d2)
{
    return renderTileEntitySignParts(tileentitysign, d, d1, d2, true, false);
}

void TileEntitySignRenderer::prepareStaticPart()
{
    if (signModel != nullptr)
        signModel->prepareStaticPart();
}

bool TileEntitySignRenderer::renderDynamicPart(TileEntitySign *tileentitysign, double d, double d1, double d2)
{
    return renderTileEntitySignParts(tileentitysign, d, d1, d2, false, true);
}

void TileEntitySignRenderer::renderTileEntityAt(TileEntity *tileentity, double d, double d1, double d2, float f)
{
    renderTileEntitySignAt(dynamic_cast<TileEntitySign *>(tileentity), d, d1, d2, f);
}
