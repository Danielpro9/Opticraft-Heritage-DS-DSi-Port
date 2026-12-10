#include <cstring>
#include "dsi/system/DsiMobDrawProfile.h"
#include "RenderLiving.h"
#include "ModelBase.h"
#include "EntityLiving.h"
#include "MathHelper.h"
#include "OpenGlHelper.h"
#include "RenderManager.h"
#include "RenderEngine.h"
#include "Tessellator.h"
#include "FontRenderer.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include <algorithm>
#include <vector>
#include "dsi/DsiEarlyInit.h"
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#include "platform/Log.h"
#include "platform/RenderAPI.h"
#endif
#if PLATFORM_OPTIFINE_RANDOM_MOBS
#include "RandomMobs.h"
#endif
#include "client/Minecraft.h"
#include "platform/RenderAPI.h"



namespace
{
    void resetLivingRenderGLState()
    {
        renderMatrixMode(RenderMatrixMode::Texture);
        renderLoadIdentity();
        renderMatrixMode(RenderMatrixMode::ModelView);

        renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
        renderDepthFunc(RenderCompare::LessEqual);
        renderDepthMask(true);
        renderEnable(RenderCapability::Texture2D);
        renderEnable(RenderCapability::AlphaTest);
        renderDisable(RenderCapability::Blend);
        renderEnable(RenderCapability::CullFace);
        renderDisable(RenderCapability::RescaleNormal);
        renderDisable(RenderCapability::Normalize);
    }
}

RenderLiving::RenderLiving(ModelBase* modelbase, float f) {
    mainModel = modelbase;
    shadowSize = f;
    renderPassModel = nullptr;
}

RenderLiving::~RenderLiving()
{
    delete mainModel;
    mainModel = nullptr;
    renderPassModel = nullptr;
}

void RenderLiving::setRenderPassModel(ModelBase* modelbase) {
    renderPassModel = modelbase;
}

void RenderLiving::doRenderLiving(EntityLiving* entityliving, double d, double d1, double d2, float f, float f1) {
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    std::uint64_t dsiMark = dsiMobDraw::g_active ? dsiMobDraw::now() : 0;
    auto dsiLap = [&](std::uint64_t& bucket) {
        if (dsiMobDraw::g_active) {
            const std::uint64_t t = dsiMobDraw::now();
            bucket += t - dsiMark;
            dsiMark = t;
        }
    };
#endif
    renderPushMatrix();
    renderDisable(RenderCapability::CullFace);
    mainModel->onGround = getSwingProgress(entityliving, f1);
    if (renderPassModel != nullptr) {
        renderPassModel->onGround = mainModel->onGround;
    }
    mainModel->isRiding = entityliving->isRiding();
    if (renderPassModel != nullptr) {
        renderPassModel->isRiding = mainModel->isRiding;
    }
    mainModel->isChild = entityliving->isChild();
    if (renderPassModel != nullptr) {
        renderPassModel->isChild = mainModel->isChild;
    }

#if PLATFORM_DSI
    bool dsiOverlay = false;
#endif
    try {
        auto interpolateRotation = [](float previous, float current, float partialTick) {
            float delta = current - previous;
            while (delta < -180.0f) {
                delta += 360.0f;
            }
            while (delta >= 180.0f) {
                delta -= 360.0f;
            }
            return previous + partialTick * delta;
        };

        float bodyYaw = interpolateRotation(entityliving->prevRenderYawOffset, entityliving->renderYawOffset, f1);
        float headYaw = interpolateRotation(entityliving->prevRotationYawHead, entityliving->rotationYawHead, f1);
        float pitch = entityliving->prevRotationPitch + (entityliving->rotationPitch - entityliving->prevRotationPitch) * f1;
        translateEntity(entityliving, d, d1, d2);
        float age = getTicksExisted(entityliving, f1);
        rotateCorpse(entityliving, age, bodyYaw, f1);
        float scale = 0.0625f;
        renderEnable(RenderCapability::RescaleNormal);
        renderScale(-1.0f, -1.0f, 1.0f);
        preRenderCallback(entityliving, f1);
        renderTranslate(0.0f, -24.0f * scale - 0.0078125f, 0.0f);
        float limbAmount = entityliving->field_705_Q + (entityliving->field_704_R - entityliving->field_705_Q) * f1;
        float limbSwing = entityliving->field_703_S - entityliving->field_704_R * (1.0f - f1);
        if (entityliving->isChild()) {
            limbSwing *= 3.0f;
        }
        if (limbAmount > 1.0f) {
            limbAmount = 1.0f;
        }

        renderEnable(RenderCapability::AlphaTest);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
        dsiLap(dsiMobDraw::g_acc.pre);
#endif
        mainModel->setLivingAnimations(entityliving, limbSwing, limbAmount, f1);
        renderModel(entityliving, limbSwing, limbAmount, age, headYaw - bodyYaw, pitch, scale);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
        dsiLap(dsiMobDraw::g_acc.model);
#endif

        for (int pass = 0; pass < 4; ++pass) {
            int passResult = shouldRenderPass(entityliving, pass, f1);
            if (passResult > 0 && renderPassModel != nullptr) {
                renderPassModel->setLivingAnimations(entityliving, limbSwing, limbAmount, f1);
                renderPassModel->render(entityliving, limbSwing, limbAmount, age, headYaw - bodyYaw, pitch, scale);

#ifndef PS2_PLATFORM
                // Enchanted armor glint, see RenderItem::renderItemIntoGUI.
                if (passResult == 15) {
                    renderArmorGlint(entityliving, limbSwing, limbAmount, age, headYaw - bodyYaw, pitch, scale, f1);
                }
#endif

                renderDisable(RenderCapability::Blend);
                renderEnable(RenderCapability::AlphaTest);
            }
        }

        renderEquippedItems(entityliving, f1);
#if PLATFORM_DSI
        // Only the hurt/death tint below reads the brightness (no renderer's
        // getColorMultiplier() uses its brightness argument), and the lookup
        // is a position floor, a chunk lookup and a light read: ~800
        // instructions a mob a frame for a value almost never used.
        const bool dsiTinted = entityliving->hurtTime > 0 || entityliving->deathTime > 0;
        float brightness = dsiTinted ? entityliving->getEntityBrightness(f1) : 1.0f;
#else
        float brightness = entityliving->getEntityBrightness(f1);
#endif
        int colorMultiplier = getColorMultiplier(entityliving, brightness, f1);

#if PLATFORM_DSI
        // The lightmap-unit switch around Texture2D only matters to the
        // overlay passes below (on this backend it is one flag plus a unit
        // variable that ends up in the same state either way); a mob with no
        // overlay -- nearly all of them -- skips the six calls.
        dsiOverlay = (colorMultiplier >> 24 & 0xff) > 0 || entityliving->hurtTime > 0 || entityliving->deathTime > 0;
        if (dsiOverlay) {
            OpenGlHelper::setActiveTexture(OpenGlHelper::lightmapTexUnit);
            renderDisable(RenderCapability::Texture2D);
            OpenGlHelper::setActiveTexture(OpenGlHelper::defaultTexUnit);
            renderHurtAndColorOverlays(entityliving, limbSwing, limbAmount, age, headYaw - bodyYaw, pitch, scale, f1,
                                       brightness, colorMultiplier);
        }
#else
        OpenGlHelper::setActiveTexture(OpenGlHelper::lightmapTexUnit);
        renderDisable(RenderCapability::Texture2D);
        OpenGlHelper::setActiveTexture(OpenGlHelper::defaultTexUnit);

        if ((colorMultiplier >> 24 & 0xff) > 0 || entityliving->hurtTime > 0 || entityliving->deathTime > 0) {
            renderHurtAndColorOverlays(entityliving, limbSwing, limbAmount, age, headYaw - bodyYaw, pitch, scale, f1,
                                       brightness, colorMultiplier);
        }
#endif

        renderDisable(RenderCapability::RescaleNormal);
    }
    catch (...) {
        // Keep renderer state recoverable even if one entity renderer fails.
    }
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    dsiLap(dsiMobDraw::g_acc.passes);
#endif

#if PLATFORM_DSI
    if (dsiOverlay) {
        OpenGlHelper::setActiveTexture(OpenGlHelper::lightmapTexUnit);
        renderEnable(RenderCapability::Texture2D);
        OpenGlHelper::setActiveTexture(OpenGlHelper::defaultTexUnit);
    } else {
        renderEnable(RenderCapability::Texture2D);
    }
#else
    OpenGlHelper::setActiveTexture(OpenGlHelper::lightmapTexUnit);
    renderEnable(RenderCapability::Texture2D);
    OpenGlHelper::setActiveTexture(OpenGlHelper::defaultTexUnit);
#endif
    renderEnable(RenderCapability::CullFace);
    renderPopMatrix();
#if PLATFORM_DSI
    // The first reset only matters to a special render that draws (a player's
    // or villager's own, or the F3 label); for every other mob it ran straight
    // into the identical second one: ~11 GL calls, three of them GX commands.
    if (drawsSpecialRender() || Minecraft::isDebugInfoEnabled()) {
        resetLivingRenderGLState();
        passSpecialRender(entityliving, d, d1, d2);
    }
    resetLivingRenderGLState();
#else
    resetLivingRenderGLState();
    passSpecialRender(entityliving, d, d1, d2);
    resetLivingRenderGLState();
#endif
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    dsiLap(dsiMobDraw::g_acc.post);
#endif
}

#ifndef PS2_PLATFORM
void RenderLiving::renderArmorGlint(EntityLiving* entityliving, float limbSwing, float limbAmount, float age,
                                    float headYawDelta, float pitch, float scale, float partialTick) {
    float glintTime = static_cast<float>(entityliving->ticksExisted) + partialTick;
    // Cached rather than looked up fresh every frame -- this runs
    // once per enchanted-armor-wearing entity rendered (including
    // the player's own armor), and loadTexture() underneath is an
    // uncached RenderEngine::getTexture() hash-map lookup every call.
    static CachedTextureId cachedGlintTextureId;
    renderBindTexture(cachedGlintTextureId.get(renderManager->renderEngine, "%blur%/misc/glint.png"));
    renderEnable(RenderCapability::Blend);
    renderColor4f(0.5f, 0.5f, 0.5f, 1.0f);
    renderDepthFunc(RenderCompare::Equal);
    renderDepthMask(false);

    for (int glintPass = 0; glintPass < 2; ++glintPass) {
        renderDisable(RenderCapability::Lighting);
        const float tint = 0.76f;
        renderColor4f(0.5f * tint, 0.25f * tint, 0.8f * tint, 1.0f);
        renderBlendFunc(RenderBlendFactor::SrcColor, RenderBlendFactor::One);
        renderMatrixMode(RenderMatrixMode::Texture);
        renderLoadIdentity();
        float offset = glintTime * (0.001f + static_cast<float>(glintPass) * 0.003f) * 20.0f;
        const float textureScale = 1.0f / 3.0f;
        renderScale(textureScale, textureScale, textureScale);
        renderRotate(30.0f - static_cast<float>(glintPass) * 60.0f, 0.0f, 0.0f, 1.0f);
        renderTranslate(0.0f, offset, 0.0f);
        renderMatrixMode(RenderMatrixMode::ModelView);
        renderPassModel->render(entityliving, limbSwing, limbAmount, age, headYawDelta, pitch, scale);
    }

    renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    renderMatrixMode(RenderMatrixMode::Texture);
    renderDepthMask(true);
    renderLoadIdentity();
    renderMatrixMode(RenderMatrixMode::ModelView);
    renderEnable(RenderCapability::Lighting);
    renderDisable(RenderCapability::Blend);
    renderDepthFunc(RenderCompare::LessEqual);
}
#else
void RenderLiving::renderArmorGlint(EntityLiving*, float, float, float, float, float, float, float) {}
#endif

void RenderLiving::renderHurtAndColorOverlays(EntityLiving* entityliving, float limbSwing, float limbAmount, float age,
                                              float headYawDelta, float pitch, float scale, float partialTick,
                                              float brightness, int colorMultiplier) {
    const float f1 = partialTick;
    renderDisable(RenderCapability::Texture2D);
    renderDisable(RenderCapability::AlphaTest);
    renderEnable(RenderCapability::Blend);
    renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
    renderDepthFunc(RenderCompare::Equal);
    if (entityliving->hurtTime > 0 || entityliving->deathTime > 0) {
        renderColor4f(brightness, 0.0f, 0.0f, 0.4f);
        mainModel->render(entityliving, limbSwing, limbAmount, age, headYawDelta, pitch, scale);
        for (int pass = 0; pass < 4; ++pass) {
            if (inheritRenderPass(entityliving, pass, f1) >= 0 && renderPassModel != nullptr) {
                renderColor4f(brightness, 0.0f, 0.0f, 0.4f);
                renderPassModel->render(entityliving, limbSwing, limbAmount, age, headYawDelta, pitch, scale);
            }
        }
    }

    if ((colorMultiplier >> 24 & 0xff) > 0) {
        float red = static_cast<float>(colorMultiplier >> 16 & 0xff) / 255.0f;
        float green = static_cast<float>(colorMultiplier >> 8 & 0xff) / 255.0f;
        float blue = static_cast<float>(colorMultiplier & 0xff) / 255.0f;
        float alpha = static_cast<float>(colorMultiplier >> 24 & 0xff) / 255.0f;
        renderColor4f(red, green, blue, alpha);
        mainModel->render(entityliving, limbSwing, limbAmount, age, headYawDelta, pitch, scale);
        for (int pass = 0; pass < 4; ++pass) {
            if (inheritRenderPass(entityliving, pass, f1) >= 0 && renderPassModel != nullptr) {
                renderColor4f(red, green, blue, alpha);
                renderPassModel->render(entityliving, limbSwing, limbAmount, age, headYawDelta, pitch, scale);
            }
        }
    }

    renderDepthFunc(RenderCompare::LessEqual);
    renderDisable(RenderCapability::Blend);
    renderEnable(RenderCapability::AlphaTest);
    renderEnable(RenderCapability::Texture2D);
}

void RenderLiving::translateEntity(EntityLiving* entityliving, double d, double d1, double d2) {
    renderTranslate((float)d, (float)d1, (float)d2);
}

void RenderLiving::rotateCorpse(EntityLiving* entityliving, float f, float f1, float f2) {
    renderRotate(180.0f - f1, 0.0f, 1.0f, 0.0f);
    if (entityliving->deathTime > 0) {
        float f3 = ((((float)entityliving->deathTime + f2) - 1.0f) / 20.0f) * 1.6f;
        f3 = MathHelper::sqrt_float(f3);
        if (f3 > 1.0f) {
            f3 = 1.0f;
        }
        renderRotate(f3 * getDeathMaxRotation(entityliving), 0.0f, 0.0f, 1.0f);
    }
}

float RenderLiving::getSwingProgress(EntityLiving* entityliving, float f) {
    return entityliving->getSwingProgress(f);
}

float RenderLiving::getTicksExisted(EntityLiving* entityliving, float f) {
    return (float)entityliving->ticksExisted + f;
}

void RenderLiving::renderEquippedItems(EntityLiving* entityliving, float f) {
}

void RenderLiving::renderModel(EntityLiving* entityliving, float f, float f1, float f2, float f3, float f4, float f5)
{
    // getEntityTexture() returns a stable string literal (every override --
    // EntityWolf, EntityOcelot, EntityVillager, the plain-literal default --
    // returns a compile-time constant address, never a dynamically built
    // pointer), but this heap-allocated a fresh std::string from it on every
    // call regardless: once per visible EntityLiving (every mob, every
    // player) every single frame. Cached by pointer identity -- comparing
    // the literal's own address is both correct and cheaper than a content
    // compare, and this renderModel() is shared across every entity of a
    // given renderer type (e.g. one RenderZombie instance renders every
    // zombie), so same-looking neighbors in the same frame hit the cache too.
    //
    // NOT stable, though, for most mobs: EntityLiving::getEntityTexture() returns
    // texture.c_str() of the entity's OWN std::string member (only the wolf,
    // ocelot and villager return literals). Keyed by that address, a mob that
    // despawned and a different mob created later at the same heap address
    // looked like the same texture: a zombie drawn with a spider's skin after
    // moving fast through a crowd of spawns and despawns. Both caches below
    // therefore compare the path's TEXT.
    static std::string cachedTextureStr;
    const char *texturePtr = entityliving->getEntityTexture();
#if PLATFORM_DSI
    // Mixed herds (pig, cow, chicken, ...) changed the path on nearly every
    // call, so the string copy below ran per mob; the DSi bind path only needs
    // it when its id cache misses.
    auto texturePath = [&]() -> const std::string & {
        if (cachedTextureStr != texturePtr)
            cachedTextureStr = texturePtr;
        return cachedTextureStr;
    };
#else
    if (cachedTextureStr != texturePtr)
        cachedTextureStr = texturePtr;
    const std::string &baseTexture = cachedTextureStr;
#endif
#if PLATFORM_DSI
#elif PLATFORM_OPTIFINE_RANDOM_MOBS
    const std::string renderTexture = RandomMobs::getTexture(entityliving, baseTexture,
        renderManager != nullptr ? renderManager->renderEngine : nullptr);
#else
    const std::string &renderTexture = baseTexture;
#endif
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    const std::uint64_t dsiBindT0 = dsiMobDraw::g_active ? dsiMobDraw::now() : 0;
#endif
#if PLATFORM_DSI
    // Mobs never have a skin URL, so the bind was always the fallback: a
    // getTexture() hash lookup of the texture path, ~45 us a mob a frame on
    // hardware. Resolved once per texture literal and texture epoch instead.
    if (entityliving->skinUrl.empty() && renderManager != nullptr && renderManager->renderEngine != nullptr)
    {
        // Keyed by the path's text (see the note at the top of this function),
        // the slot of the last hit tried first: mobs of one kind are drawn
        // together, so it is nearly always one strcmp.
        struct Slot { char path[40]; int_t id; unsigned epoch; };
        static Slot slots[8] = {};
        static unsigned nextSlot = 0;
        static unsigned lastHit = 0;
        const unsigned epoch = RenderEngine::textureEpoch();
        int_t id = -1;
        for (unsigned n = 0; n < 8; ++n)
        {
            Slot &slot = slots[(lastHit + n) & 7u];
            if (slot.epoch == epoch && slot.path[0] != '\0' && std::strcmp(slot.path, texturePtr) == 0)
            {
                id = slot.id;
                lastHit = (lastHit + n) & 7u;
                break;
            }
        }
        if (id < 0)
        {
            id = renderManager->renderEngine->getTexture(texturePath());
            if (id >= 0 && !RenderEngine::isDsiCanvasSheet(id) && std::strlen(texturePtr) < sizeof(Slot::path))
            {
                Slot &slot = slots[nextSlot++ & 7u];
                std::strcpy(slot.path, texturePtr);
                slot.id = id;
                slot.epoch = epoch;
            }
        }
        renderManager->renderEngine->bindTexture(id);
    }
    else
    {
        const bool bound = loadDownloadableImageTexture(entityliving->skinUrl, texturePath());
        (void)bound;
    }
#else
    const bool bound = loadDownloadableImageTexture(entityliving->skinUrl, renderTexture);
    (void)bound;
#endif
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    const std::uint64_t dsiPartsT0 = dsiMobDraw::g_active ? dsiMobDraw::now() : 0;
#endif
    mainModel->render(entityliving, f, f1, f2, f3, f4, f5);
#if PLATFORM_DSI && DSI_MOB_TICK_PROFILE
    if (dsiMobDraw::g_active) {
        const std::uint64_t t = dsiMobDraw::now();
        dsiMobDraw::g_acc.bind += dsiPartsT0 - dsiBindT0;
        dsiMobDraw::g_acc.parts += t - dsiPartsT0;
    }
#endif
}

int RenderLiving::inheritRenderPass(EntityLiving* entityliving, int i, float f) {
    return shouldRenderPass(entityliving, i, f);
}

int RenderLiving::shouldRenderPass(EntityLiving* entityliving, int i, float f) {
    return -1;
}

float RenderLiving::getDeathMaxRotation(EntityLiving* entityliving) {
    return 90.0f;
}

int RenderLiving::getColorMultiplier(EntityLiving* entityliving, float f, float f1) {
    return 0;
}

void RenderLiving::preRenderCallback(EntityLiving* entityliving, float f) {
}

void RenderLiving::passSpecialRender(EntityLiving* entityliving, double d, double d1, double d2) {
    if (Minecraft::isDebugInfoEnabled()) {
        renderLivingLabel(entityliving, std::to_string(entityliving->entityId), d, d1, d2, 64);
    }
}

void RenderLiving::renderLivingLabel(EntityLiving* entityliving, std::string s, double d, double d1, double d2, int i) {
    float f = entityliving->getDistanceToEntity(renderManager->livingPlayer);
#ifdef DSI_PLATFORM
    // A name tag is two glyph passes of quads: on a server full of players that
    // was a good part of the entity phase, and past ~24 blocks it is a few pixels.
    if (i > 24) {
        i = 24;
    }
#endif
    if (f > (float)i) {
        return;
    }
    FontRenderer* fontrenderer = getFontRendererFromRenderManager();
    float f1 = 1.6f;
    float f2 = (1.0f / 60.0f) * f1;
    renderPushMatrix();
    renderTranslate((float)d + 0.0f, (float)d1 + 2.3f, (float)d2);
    renderNormal3f(0.0f, 1.0f, 0.0f);
    renderRotate(-renderManager->playerViewY, 0.0f, 1.0f, 0.0f);
    renderRotate(renderManager->playerViewX, 1.0f, 0.0f, 0.0f);
    renderScale(-f2, -f2, f2);
    renderDisable(RenderCapability::Lighting);
    renderDepthMask(false);
    renderDisable(RenderCapability::DepthTest);
    renderEnable(RenderCapability::Blend);
    renderBlendFunc(RenderBlendFactor::SrcAlpha, RenderBlendFactor::OneMinusSrcAlpha);
    Tessellator* tessellator = &Tessellator::instance;
    int byte0 = 0;
    if (s == "deadmau5") {
        byte0 = -10;
    }
    renderDisable(RenderCapability::Texture2D);
    tessellator->startDrawingQuads();
    // s is fixed for this whole call -- one measurement instead of three.
    const int halfWidth = fontrenderer->getStringWidth(s) / 2;
    int j = halfWidth;
    tessellator->setColorRGBA_F(0.0f, 0.0f, 0.0f, 0.25f);
    tessellator->addVertex(-j - 1, -1 + byte0, 0.0f);
    tessellator->addVertex(-j - 1, 8 + byte0, 0.0f);
    tessellator->addVertex(j + 1, 8 + byte0, 0.0f);
    tessellator->addVertex(j + 1, -1 + byte0, 0.0f);
    tessellator->draw();
    renderEnable(RenderCapability::Texture2D);
#ifndef DSI_PLATFORM
    fontrenderer->drawString(s, -halfWidth, byte0, 0x20ffffff);
#endif
    renderEnable(RenderCapability::DepthTest);
    renderDepthMask(true);
    fontrenderer->drawString(s, -halfWidth, byte0, -1);
    renderEnable(RenderCapability::Lighting);
    renderDisable(RenderCapability::Blend);
    renderColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    renderPopMatrix();
}

void RenderLiving::doRender(Entity* entity, double d, double d1, double d2, float f, float f1) {
    doRenderLiving((EntityLiving*)entity, d, d1, d2, f, f1);
}
