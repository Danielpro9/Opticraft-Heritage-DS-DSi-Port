#pragma once

#ifdef DSI_PLATFORM

// Text drawn on the top screen by the 2D engine instead of the 3D one: a
// 16-colour tile layer (main BG1, VRAM banks F and G, which nothing else
// maps) over the 3D picture. Every glyph the 3D engine draws is a polygon
// (two with the shadow), and the debug screen's ~350 characters took ~700 of
// the console's 2048 a frame, so terrain went missing behind it (tester).
// Here they cost no polygon at all.
//
// Two pages: a new text is written into the hidden one and shown when done,
// so the visible one is never half written.

class FontRenderer;

// Whether the layer can be used (the main engine runs the 3D mode).
bool dsiTopTextAvailable();

// Starts a new text: everything FontRenderer draws until dsiTopTextEnd()
// goes to the layer (the GUI pixel scale is `scale` screen pixels).
void dsiTopTextBegin(int scale);
// Shows the text written since dsiTopTextBegin().
void dsiTopTextEnd();
// The text stays shown this frame (call every frame it should be visible;
// a frame without the call hides the layer).
void dsiTopTextKeep();
// Once a frame, after the frame (ClientProfilerBackend_DSI.cpp).
void dsiTopTextAfterFrame();

// FontRenderer's sink while a text is being written (nullptr otherwise).
struct DsiGlyphSink
{
	virtual void glyph(int textureId, int glyph, int x, int y, unsigned int argb) = 0;
	virtual void fill(int x0, int y0, int x1, int y1, unsigned int argb) = 0;
protected:
	~DsiGlyphSink() = default;
};
DsiGlyphSink *dsiTopTextSink();

// The font's glyph as an 8x8 mask (a byte a row, bit 7 = left), from the font
// texture; dsiFontGlyphMasksDone() frees what was decoded to read it.
const unsigned char *dsiFontGlyphMask(int textureId, int glyph);
void dsiFontGlyphMasksDone();

#endif
