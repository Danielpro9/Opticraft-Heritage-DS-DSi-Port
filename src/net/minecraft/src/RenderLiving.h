#ifndef RENDERLIVING_H
#define RENDERLIVING_H

#include "Render.h"

class ModelBase;
class EntityLiving;
class FontRenderer;

class RenderLiving : public Render {
public:
    RenderLiving(ModelBase* modelbase, float f);
    ~RenderLiving() override;

    void setRenderPassModel(ModelBase* modelbase);

    virtual void doRenderLiving(EntityLiving* entityliving, double d, double d1, double d2, float f, float f1);

    virtual void doRender(Entity* entity, double d, double d1, double d2, float f, float f1) override;

protected:
    virtual void translateEntity(EntityLiving* entityliving, double d, double d1, double d2);
    virtual void rotateCorpse(EntityLiving* entityliving, float f, float f1, float f2);
    float getSwingProgress(EntityLiving* entityliving, float f);
    virtual float getTicksExisted(EntityLiving* entityliving, float f);
    virtual void renderEquippedItems(EntityLiving* entityliving, float f);
    virtual void renderModel(EntityLiving* entityliving, float f, float f1, float f2, float f3, float f4, float f5);
    virtual int inheritRenderPass(EntityLiving* entityliving, int i, float f);
    virtual int shouldRenderPass(EntityLiving* entityliving, int i, float f);
    virtual float getDeathMaxRotation(EntityLiving* entityliving);
    virtual int getColorMultiplier(EntityLiving* entityliving, float f, float f1);
    virtual void preRenderCallback(EntityLiving* entityliving, float f);
    virtual void passSpecialRender(EntityLiving* entityliving, double d, double d1, double d2);
    // True for a renderer whose passSpecialRender() draws something of its
    // own (RenderPlayer, RenderVillager); the base one only draws the F3
    // entity-id label. doRenderLiving() resets the GL state before it only
    // when something is going to draw.
    virtual bool drawsSpecialRender() const { return false; }
    void renderLivingLabel(EntityLiving* entityliving, std::string s, double d, double d1, double d2, int i);

    // The rare parts of doRenderLiving(): kept out of line so the common path
    // (a mob with no armour glint, not hurt) is a small, dense run of code
    // the 8 KB instruction cache can hold between mobs.
    void renderArmorGlint(EntityLiving* entityliving, float limbSwing, float limbAmount, float age,
                          float headYawDelta, float pitch, float scale, float partialTick);
    void renderHurtAndColorOverlays(EntityLiving* entityliving, float limbSwing, float limbAmount, float age,
                                    float headYawDelta, float pitch, float scale, float partialTick,
                                    float brightness, int colorMultiplier);

    ModelBase* mainModel;
    ModelBase* renderPassModel;
};

#endif
