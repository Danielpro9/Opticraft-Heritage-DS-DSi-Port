#pragma once

class Minecraft;
class ItemStack;
class EntityLiving;
class RenderBlocks;
class MapItemRenderer;
class Tessellator;

class ItemRenderer {
public:
    ItemRenderer(Minecraft* minecraft);
    ~ItemRenderer();

    void renderItem(EntityLiving* entityliving, ItemStack* itemstack);
    void renderItem(EntityLiving* entityliving, ItemStack* itemstack, int renderPass);
    void renderItemInFirstPerson(float f);
    void renderOverlays(float f);
    void updateEquippedItem();
    void resetEquippedProgress();
    void resetEquippedProgressAfterBlockPlace();
    void resetEquippedProgressAfterItemUse();

private:
    void renderItemIn2D(Tessellator* tessellator, float maxU, float minV, float minU, float maxV);
    void renderInsideOfBlock(float f, int i);
    void renderWarpedTextureOverlay(float f);
    void renderFireInFirstPerson(float f);

    Minecraft* mc;
    ItemStack* itemToRender;
    // itemToRender is only ever compared as a pointer, never dereferenced: a server
    // replaces the inventory's ItemStack objects (slot/window packets), which left it
    // dangling and the hand render read freed memory (crash in isItemEnchanted()).
    int renderedItemID = -1;
    int renderedItemDamage = 0;
    float equippedProgress;
    float prevEquippedProgress;
    RenderBlocks* renderBlocksInstance;
    MapItemRenderer* field_28131_f;
    int field_20099_f;
};
