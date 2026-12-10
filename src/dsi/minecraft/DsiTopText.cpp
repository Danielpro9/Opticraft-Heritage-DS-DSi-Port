#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiTopText.h"

#include <nds.h>

#include <cstdint>
#include <cstring>
#include <memory>

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "java/BufferedImage.h"
#include "net/minecraft/src/RenderEngine.h"

namespace
{
constexpr int kW = 256, kH = 192;
constexpr int kCols = kW / 8, kRows = kH / 8;
// Each page is one 16 KB bank (F at 0x06000000, G at 0x06004000): tiles from
// its start (tile 0 stays blank), its 32x32 map in the last 2 KB.
constexpr int kPageTiles = (16 * 1024 - 2048) / 32; // 448
constexpr int kPalette = 15;                        // BG palette bank (entries 240-255)

bool g_init = false;
bool g_shown = false;   // BG1 enabled
bool g_kept = false;    // dsiTopTextKeep() this frame
bool g_writing = false;
int g_front = 0;        // page on screen
int g_scale = 1;
int g_tileCount = 0;
std::uint16_t g_cellTile[kRows][kCols];
std::uint16_t g_colours[16]; // RGB15 of palette entries 1-15
int g_colourCount = 0;

// 8x8 masks of the font's glyphs (one byte a row, bit 7 = left), worked out
// from the font texture the first time each glyph is drawn.
std::uint8_t g_mask[256][8];
std::uint8_t g_maskReady[256 / 8];
int g_maskTex = -1;
unsigned g_maskEpoch = 0;
std::unique_ptr<BufferedImage> g_decoded; // only while a text is written, when the texture has no CPU pixels

volatile std::uint16_t *pageTiles(int page) { return reinterpret_cast<volatile std::uint16_t *>(0x06000000 + page * 0x4000); }
volatile std::uint16_t *pageMap(int page) { return reinterpret_cast<volatile std::uint16_t *>(0x06000000 + page * 0x4000 + 0x3800); }

void initOnce()
{
	if (g_init)
		return;
	g_init = true;
	vramSetBankF(VRAM_F_MAIN_BG_0x06000000);
	vramSetBankG(VRAM_G_MAIN_BG_0x06004000);
	for (int p = 0; p < 2; ++p)
	{
		volatile std::uint16_t *t = pageTiles(p);
		for (int i = 0; i < 16; ++i)
			t[i] = 0; // tile 0: blank
		volatile std::uint16_t *m = pageMap(p);
		for (int i = 0; i < 32 * 32; ++i)
			m[i] = 0;
	}
}

int colourIndex(unsigned int argb)
{
	const std::uint16_t c = static_cast<std::uint16_t>(RGB15(((argb >> 16) & 0xff) >> 3, ((argb >> 8) & 0xff) >> 3, (argb & 0xff) >> 3));
	for (int i = 0; i < g_colourCount; ++i)
		if (g_colours[i] == c)
			return i + 1;
	if (g_colourCount < 15)
	{
		g_colours[g_colourCount++] = c;
		return g_colourCount;
	}
	// Out of entries: the nearest one.
	int best = 1, bestD = 1 << 30;
	for (int i = 0; i < g_colourCount; ++i)
	{
		const int dr = (g_colours[i] & 31) - (c & 31), dg = ((g_colours[i] >> 5) & 31) - ((c >> 5) & 31),
			db = ((g_colours[i] >> 10) & 31) - ((c >> 10) & 31);
		const int d = dr * dr + dg * dg + db * db;
		if (d < bestD)
		{
			bestD = d;
			best = i + 1;
		}
	}
	return best;
}

void plot(int x, int y, int index)
{
	if (static_cast<unsigned>(x) >= static_cast<unsigned>(kW) || static_cast<unsigned>(y) >= static_cast<unsigned>(kH))
		return;
	const int back = g_front ^ 1;
	std::uint16_t &tile = g_cellTile[y >> 3][x >> 3];
	if (tile == 0)
	{
		if (g_tileCount + 1 >= kPageTiles)
			return; // page full: the rest of the text is left out
		tile = static_cast<std::uint16_t>(++g_tileCount);
		volatile std::uint16_t *t = pageTiles(back) + tile * 16;
		for (int i = 0; i < 16; ++i)
			t[i] = 0;
		pageMap(back)[(y >> 3) * 32 + (x >> 3)] = static_cast<std::uint16_t>(tile | kPalette << 12);
	}
	volatile std::uint16_t *h = pageTiles(back) + tile * 16 + (y & 7) * 2 + ((x & 7) >> 2);
	const int shift = (x & 3) * 4;
	*h = static_cast<std::uint16_t>((*h & ~(0xF << shift)) | (index << shift));
}

const std::uint8_t *glyphMask(int textureId, int glyph)
{
	const unsigned epoch = RenderEngine::textureEpoch();
	if (textureId != g_maskTex || epoch != g_maskEpoch)
	{
		g_maskTex = textureId;
		g_maskEpoch = epoch;
		std::memset(g_maskReady, 0, sizeof(g_maskReady));
		g_decoded.reset();
	}
	glyph &= 255;
	std::uint8_t *mask = g_mask[glyph];
	if (g_maskReady[glyph >> 3] & (1u << (glyph & 7)))
		return mask;
	std::memset(mask, 0, 8);
	DsiTexturePixels px;
	const bool cpu = dsiGetTexturePixels(textureId, &px) && px.width >= 16;
	if (!cpu && g_decoded == nullptr)
	{
		Minecraft *mc = Minecraft::getMinecraft();
		if (mc != nullptr && mc->renderEngine != nullptr)
			g_decoded = mc->renderEngine->dsiDecodeTextureById(textureId);
	}
	const int w = cpu ? px.width : (g_decoded != nullptr ? g_decoded->getWidth() : 0);
	if (w >= 16)
	{
		// The cell's pixel at the middle of each of 8x8 parts (as the bottom
		// canvas samples glyphs).
		const int cell = w / 16;
		const int u0 = (glyph & 15) * cell, v0 = (glyph >> 4) * cell;
		const unsigned char *raw = cpu ? nullptr : g_decoded->getRawPixels();
		for (int y = 0; y < 8; ++y)
		{
			const int sy = v0 + ((2 * y + 1) * cell) / 16;
			std::uint8_t row = 0;
			for (int x = 0; x < 8; ++x)
			{
				const int sx = u0 + ((2 * x + 1) * cell) / 16;
				const std::size_t i = static_cast<std::size_t>(sy) * w + sx;
				const bool on = cpu ? (px.at(i) & 0x8000u) != 0 : raw[i * 4 + 3] >= 128;
				if (on)
					row |= static_cast<std::uint8_t>(0x80u >> x);
			}
			mask[y] = row;
		}
	}
	g_maskReady[glyph >> 3] |= static_cast<std::uint8_t>(1u << (glyph & 7));
	return mask;
}

struct TopSink final : DsiGlyphSink
{
	void glyph(int textureId, int glyph, int x, int y, unsigned int argb) override
	{
		const std::uint8_t *mask = glyphMask(textureId, glyph);
		const int index = colourIndex(argb);
		const int s = g_scale;
		for (int row = 0; row < 8; ++row)
		{
			const std::uint8_t bits = mask[row];
			if (bits == 0)
				continue;
			for (int col = 0; col < 8; ++col)
				if (bits & (0x80u >> col))
					for (int dy = 0; dy < s; ++dy)
						for (int dx = 0; dx < s; ++dx)
							plot((x + col) * s + dx, (y + row) * s + dy, index);
		}
	}
	void fill(int x0, int y0, int x1, int y1, unsigned int argb) override
	{
		const int index = colourIndex(argb);
		for (int y = y0 * g_scale; y < y1 * g_scale; ++y)
			for (int x = x0 * g_scale; x < x1 * g_scale; ++x)
				plot(x, y, index);
	}
};
TopSink g_sink;
}

bool dsiTopTextAvailable()
{
	return true;
}

void dsiTopTextBegin(int scale)
{
	initOnce();
	g_scale = scale < 1 ? 1 : scale;
	g_writing = true;
	g_colourCount = 0;
	// Clear the hidden page: its map (its tiles are cleared as they are taken).
	const int back = g_front ^ 1;
	volatile std::uint16_t *m = pageMap(back);
	for (int i = 0; i < 32 * kRows; ++i)
		m[i] = 0;
	std::memset(g_cellTile, 0, sizeof(g_cellTile));
	g_tileCount = 0;
}

void dsiTopTextEnd()
{
	if (!g_writing)
		return;
	g_writing = false;
	g_decoded.reset();
	for (int i = 0; i < 15; ++i)
		BG_PALETTE[kPalette * 16 + 1 + i] = i < g_colourCount ? g_colours[i] : 0;
	g_front ^= 1;
	REG_BG1CNT = static_cast<u16>(BG_32x32 | BG_COLOR_16 | BG_PRIORITY(0) | BG_TILE_BASE(g_front) |
		BG_MAP_BASE(g_front * 8 + 7));
	dsiTopTextKeep();
}

void dsiTopTextKeep()
{
	if (!g_init)
		return;
	g_kept = true;
	if (!g_shown)
	{
		g_shown = true;
		// Above the 3D layer (BG0).
		REG_BG0CNT = static_cast<u16>((REG_BG0CNT & ~3u) | 1u);
		REG_DISPCNT |= DISPLAY_BG1_ACTIVE;
	}
}

void dsiTopTextAfterFrame()
{
	if (g_shown && !g_kept)
	{
		g_shown = false;
		REG_DISPCNT &= ~DISPLAY_BG1_ACTIVE;
		REG_BG0CNT = static_cast<u16>(REG_BG0CNT & ~3u);
	}
	g_kept = false;
}

const unsigned char *dsiFontGlyphMask(int textureId, int glyph)
{
	return glyphMask(textureId, glyph);
}

void dsiFontGlyphMasksDone()
{
	if (!g_writing)
		g_decoded.reset();
}

DsiGlyphSink *dsiTopTextSink()
{
	return g_writing ? &g_sink : nullptr;
}

#endif
