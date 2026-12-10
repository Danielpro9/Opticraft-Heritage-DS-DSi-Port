#include "RenderEnderCrystal.h"

#include "EntityEnderCrystal.h"
#include "MathHelper.h"
#include "ModelEnderCrystal.h"
#include "platform/RenderAPI.h"

RenderEnderCrystal::RenderEnderCrystal() : crystalModel(new ModelEnderCrystal(0.0f))
{
#if defined(DSI_PLATFORM)
    // No shadow blob under the End crystals (same as dropped items): one more
    // quad and the ground reads under each of the ten pillars every frame.
    shadowSize = 0.0f;
#else
    shadowSize = 0.5f;
#endif
}

RenderEnderCrystal::~RenderEnderCrystal()
{
    delete crystalModel;
}

void RenderEnderCrystal::doRender(Entity* entity, double x, double y, double z, float yaw, float partialTick)
{
    EntityEnderCrystal* crystal = static_cast<EntityEnderCrystal*>(entity);
    const float rotation = static_cast<float>(crystal->innerRotation) + partialTick;
    renderPushMatrix();
    renderTranslate(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    static CachedTextureId cachedCrystalTextureId;
    renderBindTexture(cachedCrystalTextureId.get(renderManager->renderEngine, "/mob/enderdragon/crystal.png"));
    float bob = MathHelper::sin(rotation * 0.2f) / 2.0f + 0.5f;
    bob += bob * bob;
    crystalModel->renderCrystal(rotation * 3.0f, bob * 0.2f, 1.0f / 16.0f);
    renderPopMatrix();
}
