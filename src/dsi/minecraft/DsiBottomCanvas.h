#pragma once
#ifdef DSI_PLATFORM

// 1: container screens (survival inventory, crafting table, chests, furnace,
// dispenser, brewing stand, creative inventory) are drawn on the BOTTOM screen
// with the sub 2D engine, and the top screen keeps showing the world. 0: they
// are drawn on the top screen as before.
#ifndef DSI_BOTTOM_SCREEN_INVENTORY
#define DSI_BOTTOM_SCREEN_INVENTORY 1
#endif

class Minecraft;
class ItemStack;
class GuiScreen;

#if DSI_BOTTOM_SCREEN_INVENTORY

// The bottom screen as a 256x192 8-bit bitmap (sub BG2 on VRAM banks H+I,
// sub display mode 5), filled in software from a list of GUI primitives.
//
// A container screen draws itself exactly as it always did, through Gui::
// drawRect/drawGradientRect/drawTexturedModalRect, FontRenderer and
// RenderItem. While dsiBottomCanvasBegin() .. End() brackets its drawScreen(),
// each of those records its call here instead of issuing GL, so the top screen
// shows only the world. Nothing is rasterised if the recorded calls are the
// same as last frame's; commands issued after dsiBottomCanvasLayer(1) (slot
// highlight, the stack held by the pointer, the tooltip, the pointer) form a
// second layer that is repainted on its own, over just the area it covers.
// Input needs nothing new: the touch screen is already the menu pointer in the
// same 256x192 coordinates the screen's logic uses.

// Starts recording one container screen's frame. guiWidth/guiHeight are its
// logical size (256x192, or 320x240 where it zooms out to fit). False when the
// canvas cannot be used; the caller then draws as usual.
bool dsiBottomCanvasBegin(Minecraft *mc, int guiWidth, int guiHeight);
bool dsiBottomCanvasActive();
// 0: base layer, 1: overlay layer.
void dsiBottomCanvasLayer(int layer);
// What the screen's GL translate does: later primitives are offset by (x, y).
void dsiBottomCanvasSetOrigin(int x, int y);
// Rasterises what changed and shows it.
void dsiBottomCanvasEnd();
// Once per swap (Display_dsi.cpp): gives the screen back to the hotbar once no
// container has drawn for a few frames.
void dsiBottomCanvasAfterSwap();
// True from the first Begin() until the screen is given back; the hotbar
// stands down meanwhile.
bool dsiBottomCanvasOwnsDisplay();

void dsiBottomCanvasFill(int x1, int y1, int x2, int y2, unsigned int argb);
void dsiBottomCanvasGradient(int x1, int y1, int x2, int y2, unsigned int argbTop, unsigned int argbBottom);
// Gui::drawTexturedModalRect on whatever texture is bound.
void dsiBottomCanvasTexRect(int x, int y, int u, int v, int w, int h);
// A part of texture `texId` scaled onto (x, y, w, h): u, v, srcW, srcH in 1/256 of
// the sheet (any texture size), nearest neighbour, transparent texels skipped,
// optionally mirrored left to right.
void dsiBottomCanvasTexScaled(int texId, int x, int y, int w, int h, int u, int v, int srcW, int srcH, bool mirror);
// The same with whatever texture is bound (a GUI sheet drawn as a stretched quad).
void dsiBottomCanvasTexScaledBound(int x, int y, int w, int h, int u, int v, int srcW, int srcH);
// One 8x8 cell of the font sheet `textureId` at (x, y), tinted.
void dsiBottomCanvasGlyph(int textureId, int glyph, int x, int y, unsigned int argb);
void dsiBottomCanvasItem(ItemStack *stack, int x, int y);

#else

inline bool dsiBottomCanvasBegin(Minecraft *, int, int) { return false; }
inline bool dsiBottomCanvasActive() { return false; }
inline void dsiBottomCanvasLayer(int) {}
inline void dsiBottomCanvasSetOrigin(int, int) {}
inline void dsiBottomCanvasEnd() {}
inline void dsiBottomCanvasAfterSwap() {}
inline bool dsiBottomCanvasOwnsDisplay() { return false; }
inline void dsiBottomCanvasFill(int, int, int, int, unsigned int) {}
inline void dsiBottomCanvasGradient(int, int, int, int, unsigned int, unsigned int) {}
inline void dsiBottomCanvasTexRect(int, int, int, int, int, int) {}
inline void dsiBottomCanvasTexScaled(int, int, int, int, int, int, int, int, int, bool) {}
inline void dsiBottomCanvasTexScaledBound(int, int, int, int, int, int, int, int) {}
inline void dsiBottomCanvasGlyph(int, int, int, int, unsigned int) {}
inline void dsiBottomCanvasItem(ItemStack *, int, int) {}

#endif

#endif // DSI_PLATFORM
