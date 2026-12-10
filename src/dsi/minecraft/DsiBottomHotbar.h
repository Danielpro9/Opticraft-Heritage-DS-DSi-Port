#pragma once
#ifdef DSI_PLATFORM

class Minecraft;

// 1: the hotbar lives on the bottom screen and GuiIngame stops drawing it
// (frame and item icons) on the top one. 0: the old top-screen hotbar.
#ifndef DSI_BOTTOM_SCREEN_HOTBAR
#define DSI_BOTTOM_SCREEN_HOTBAR 1
#endif

// The hotbar, drawn on the BOTTOM screen with the sub 2D engine instead of on
// the top screen with the 3D engine.
//
// The 3D engine can only feed one screen; showing 3D on both means display
// capture and alternating frames, i.e. half the frame rate on each. The sub
// 2D engine is otherwise idle (DsiEarlyVideo.cpp leaves it blank) and has
// VRAM of its own that the 3D engine never uses: bank H (32KB) becomes its
// background memory. So the hotbar is drawn in software into an 8bpp tiled
// background -- item icons sampled from the RGBA copies RenderAPI_DSI.cpp
// already keeps of terrain.png/gui/items.png, full cubes as a small
// isometric drawing -- and redrawn only when a slot or the selection
// changes. That also takes the hotbar frame and its nine 3D item icons off
// the top screen's polygon and CPU budget.
//
// Layout: one 256x32 strip at the top of the bottom screen, nine 28x28 slots
// with 24x24 icons (an 8-texel tile at 3x: the halved atlases stay crisp
// pixel art), so it reads clearly and is easy to hit with a finger.

constexpr int DSI_BOTTOM_HOTBAR_HEIGHT = 32;

// Called once per in-game HUD frame (GuiIngame::renderGameOverlay()). Shows
// the strip and redraws it if anything it depends on changed.
void dsiBottomHotbarFrame(Minecraft *mc);

// Called once per swap (Display_dsi.cpp). Hides the strip once the HUD has
// stopped calling dsiBottomHotbarFrame() -- back at the main menu, a loading
// screen -- so it never shows a stale hotbar outside a world.
void dsiBottomHotbarAfterSwap();

// Forgets everything drawn so far and sets the sub engine up again at the
// next dsiBottomHotbarFrame(): for when something else (DsiBottomCanvas.cpp)
// has used the sub engine's video memory in the meantime.
void dsiBottomHotbarReset();

// Touch handler (InputBackend_DSI.cpp), gameplay only: a touch at (px, py)
// on the bottom screen that lands on the strip selects that slot. Returns
// true if the touch was the hotbar's, so the camera-drag handler ignores it.
bool dsiBottomHotbarTouch(int px, int py);

// The rest of the bottom screen in a world: EaglercraftDS's touch layout
// (pause, third person, debug screen; crafting, inventory, crouch toggle,
// throw). A touch-down on one of its buttons acts and returns true; the
// camera only takes touches that start elsewhere.
bool dsiBottomTouchPress(int px, int py);
// Once per frame before input: releases a key a button held for one frame.
void dsiBottomTouchFrame();
// The stylus lifted (or a menu took the touch screen): ends a held jump.
void dsiBottomTouchRelease();

#endif // DSI_PLATFORM
