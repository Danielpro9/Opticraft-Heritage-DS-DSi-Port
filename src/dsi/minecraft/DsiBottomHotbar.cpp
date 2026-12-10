// See DsiBottomHotbar.h for what this is and why it uses the sub 2D engine.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomHotbar.h"

#include <nds.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>

#if defined(DSI_NTR_BUILD)
#include <zlib.h>
#endif

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/minecraft/DsiBottomCanvas.h"
#include "dsi/minecraft/DsiBottomIcons.h"
#include "net/minecraft/src/TextureFX.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/IChunkProvider.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldProvider.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/Item.h"
#include "platform/PlatformCompat.h"
#include "platform/Log.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/RenderEngine.h"
#include "platform/Log.h"
#include "dsi/minecraft/DsiTouchLayoutData.h"
#include "lwjgl/Keyboard.h"

namespace
{
constexpr int kWidth = 256;
constexpr int kHeight = DSI_BOTTOM_HOTBAR_HEIGHT;
constexpr int kSlots = 9;
constexpr int kSlotSize = 28;
constexpr int kIconSize = 24;
constexpr int kStripX = (kWidth - kSlots * kSlotSize) / 2;
constexpr int kStripY = (kHeight - kSlotSize) / 2;
constexpr int kTileCols = kWidth / 8;
constexpr int kTileRows = kHeight / 8;

// Fixed palette entries; icon colours are allocated from kFirstDynamic up.
enum : std::uint8_t
{
	kTransparent = 0, // never drawn: shows the backdrop
	kPanel = 1,
	kSlotBorder = 2,
	kSlotInner = 3,
	kSelectOuter = 4,
	kSelectInner = 5,
	kText = 6,
	kTextShadow = 7,
	kBarBack = 8,
	kMapMarker = 9,
	kMapMarkerEdge = 10,
	kFirstDynamic = 16,
};

// The touch layout below the hotbar (EaglercraftDS's in-game bottom screen,
// DsiTouchLayoutData.h) keeps the top of the palette and the tiles after the
// hotbar's: its colours never move, so the hotbar redraws leave it alone.
constexpr int kLayoutPaletteBase = 256 - kDsiTouchLayoutColours;
constexpr int kLayoutFirstTile = 1 + (DSI_BOTTOM_HOTBAR_HEIGHT / 8) * (256 / 8);

// The minimap fills the layout's "Touch Zone" panel: its plain inner tiles,
// columns 1-22 and screen tile rows 5-18 (176x112 pixels), become tiles of
// their own after the layout's. One block is 2x2 pixels: 88x56 blocks around
// the player, north up. 16 surface classes x 3 slope shades sit in fixed
// palette entries just below the layout's, so hotbar redraws never move them.
constexpr int kMapTileCols = 22;
constexpr int kMapTileRows = 14;
constexpr int kMapScreenTileX = 1;
constexpr int kMapScreenTileY = 5;
constexpr int kMapW = kMapTileCols * 8;
constexpr int kMapH = kMapTileRows * 8;
constexpr int kMapBlocksW = kMapW / 2;
constexpr int kMapBlocksH = kMapH / 2;
// The bottom two tile rows of the panel show the player's X / Y / Z; the map
// above them is 96 pixels tall, centred on the player.
constexpr int kCoordTileRows = 2;
constexpr int kMapVisibleH = kMapH - kCoordTileRows * 8;
constexpr int kMapClasses = 16;
constexpr int kMapPaletteBase = kLayoutPaletteBase - kMapClasses * 3;
constexpr int kMapFirstTile = kLayoutFirstTile + kDsiTouchLayoutTiles;
static_assert(kMapFirstTile + kMapTileCols * kMapTileRows <= (23 * 2048) / 64,
	"minimap tiles must end below the map block at 46KB");

// 3x5 digits, one row per byte, bit 2 = leftmost column.
const std::uint8_t kDigits[10][5] = {
	{7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
	{7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
};

bool g_ready = false;
bool g_visible = false;
int g_bg = -1;
int g_framesSinceHud = 0;

std::uint8_t g_pixels[kHeight][kWidth];

std::uint16_t g_palette[256];
int g_paletteCount = kFirstDynamic;
// Open-addressed colour -> palette index map for one redraw (0 = empty slot;
// stored values are index + 1).
std::uint16_t g_colourKey[512];
std::uint8_t g_colourValue[512];

struct SlotSignature
{
	int itemID = -1;
	int damage = 0;
	int stackSize = 0;
};
SlotSignature g_drawn[kSlots];
int g_drawnSelected = -1;
bool g_drawnValid = false;
int g_iconRetryFrames = 0;

// Surface classes: RGB (0-255) of each; slope shades are x1.18 / x0.82 of it.
const std::uint8_t kMapClassRgb[kMapClasses][3] = {
	{18, 18, 22},    // 0 nothing / not loaded
	{46, 100, 254},  // 1 water
	{255, 85, 0},    // 2 lava
	{85, 160, 48},   // 3 grass
	{134, 96, 67},   // 4 dirt, farmland
	{128, 128, 128}, // 5 stone
	{216, 200, 136}, // 6 sand, sandstone
	{136, 130, 130}, // 7 gravel, clay
	{138, 108, 69},  // 8 wood, planks
	{42, 112, 24},   // 9 leaves, plants
	{240, 240, 240}, // 10 snow
	{160, 200, 240}, // 11 ice
	{112, 32, 32},   // 12 netherrack
	{84, 64, 51},    // 13 soul sand, obsidian
	{228, 216, 140}, // 14 glowstone
	{150, 150, 150}, // 15 anything else
};

void fillMapPalette()
{
	for (int c = 0; c < kMapClasses; ++c)
	{
		const int r = kMapClassRgb[c][0], g = kMapClassRgb[c][1], b = kMapClassRgb[c][2];
		auto clamp = [](int v) { return v > 255 ? 255 : v; };
		g_palette[kMapPaletteBase + c * 3 + 0] = RGB15(r >> 3, g >> 3, b >> 3);
		g_palette[kMapPaletteBase + c * 3 + 1] =
			RGB15(clamp(r * 118 / 100) >> 3, clamp(g * 118 / 100) >> 3, clamp(b * 118 / 100) >> 3);
		g_palette[kMapPaletteBase + c * 3 + 2] = RGB15((r * 82 / 100) >> 3, (g * 82 / 100) >> 3, (b * 82 / 100) >> 3);
	}
}

void resetPalette()
{
	g_palette[kTransparent] = RGB15(0, 0, 0);
	g_palette[kPanel] = RGB15(3, 3, 4);
	g_palette[kSlotBorder] = RGB15(15, 15, 16);
	g_palette[kSlotInner] = RGB15(7, 7, 8);
	g_palette[kSelectOuter] = RGB15(31, 31, 31);
	g_palette[kSelectInner] = RGB15(20, 20, 21);
	g_palette[kText] = RGB15(31, 31, 31);
	g_palette[kTextShadow] = RGB15(5, 5, 5);
	g_palette[kBarBack] = RGB15(0, 0, 0);
	for (int i = kBarBack + 1; i < kFirstDynamic; ++i)
		g_palette[i] = RGB15(0, 0, 0);
	g_palette[kMapMarker] = RGB15(31, 4, 4);
	g_palette[kMapMarkerEdge] = RGB15(31, 31, 31);
	for (int i = 0; i < kDsiTouchLayoutColours; ++i)
		g_palette[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	fillMapPalette();
	g_paletteCount = kFirstDynamic;
	std::memset(g_colourKey, 0, sizeof(g_colourKey));
}

// Palette index for a 15-bit colour, allocating one if there is room. When
// the 240 dynamic entries run out (they do not with nine icons in practice)
// the nearest existing colour is used.
std::uint8_t colourIndex(std::uint16_t c15)
{
	unsigned int h = (c15 * 2654435761u) >> 23; // 9 bits
	for (int probe = 0; probe < 512; ++probe)
	{
		const unsigned int slot = (h + probe) & 511u;
		if (g_colourKey[slot] == 0)
		{
			if (g_paletteCount < kMapPaletteBase)
			{
				g_palette[g_paletteCount] = c15;
				g_colourKey[slot] = static_cast<std::uint16_t>(c15 + 1);
				g_colourValue[slot] = static_cast<std::uint8_t>(g_paletteCount);
				return static_cast<std::uint8_t>(g_paletteCount++);
			}
			break;
		}
		if (g_colourKey[slot] == c15 + 1)
			return g_colourValue[slot];
	}
	int best = kFirstDynamic;
	int bestDist = 0x7fffffff;
	for (int i = kFirstDynamic; i < g_paletteCount; ++i)
	{
		const int dr = (int)(g_palette[i] & 31) - (int)(c15 & 31);
		const int dg = (int)((g_palette[i] >> 5) & 31) - (int)((c15 >> 5) & 31);
		const int db = (int)((g_palette[i] >> 10) & 31) - (int)((c15 >> 10) & 31);
		const int d = dr * dr + dg * dg + db * db;
		if (d < bestDist)
		{
			bestDist = d;
			best = i;
		}
	}
	return static_cast<std::uint8_t>(best);
}

std::uint8_t rgbIndex(int r, int g, int b)
{
	return colourIndex(static_cast<std::uint16_t>(RGB15(r >> 3, g >> 3, b >> 3)));
}

void fillRect(int x, int y, int w, int h, std::uint8_t c)
{
	for (int yy = y; yy < y + h; ++yy)
	{
		if (yy < 0 || yy >= kHeight)
			continue;
		for (int xx = x; xx < x + w; ++xx)
			if (xx >= 0 && xx < kWidth)
				g_pixels[yy][xx] = c;
	}
}

void frameRect(int x, int y, int w, int h, int thickness, std::uint8_t c)
{
	fillRect(x, y, w, thickness, c);
	fillRect(x, y + h - thickness, w, thickness, c);
	fillRect(x, y, thickness, h, c);
	fillRect(x + w - thickness, y, thickness, h, c);
}

// One icon as 15-bit colour, bit 15 set = opaque. Rebuilt only when that
// slot's item changes; composing the strip from these is integer-only, so a
// selection change (the common case: every slot tap) costs a palette map and
// an 8KB copy, not nine icon redraws.
std::uint16_t g_icons[kSlots][kIconSize * kIconSize];
struct IconSignature
{
	int itemID = -2;
	int damage = 0;
	unsigned int epoch = ~0u;
};
IconSignature g_iconSig[kSlots];

void drawDigit(int digit, int x, int y, std::uint8_t c)
{
	for (int row = 0; row < 5; ++row)
		for (int col = 0; col < 3; ++col)
			if (kDigits[digit][row] & (4 >> col))
				fillRect(x + col * 2, y + row * 2, 2, 2, c);
}

void drawCount(int count, int rightX, int bottomY)
{
	char buf[4];
	int n = 0;
	for (int v = count; v > 0 && n < 3; v /= 10)
		buf[n++] = static_cast<char>(v % 10);
	int x = rightX - n * 8 + 2;
	const int y = bottomY - 10;
	for (int i = n - 1; i >= 0; --i, x += 8)
	{
		drawDigit(buf[i], x + 1, y + 1, kTextShadow);
		drawDigit(buf[i], x, y, kText);
	}
}

void drawSlot(int slot, ItemStack *stack, int x0, int y0)
{
	const std::uint16_t *icon = g_icons[slot];
	for (int y = 0; y < kIconSize; ++y)
		for (int x = 0; x < kIconSize; ++x)
		{
			const std::uint16_t c = icon[y * kIconSize + x];
			if (c & 0x8000)
				g_pixels[y0 + y][x0 + x] = colourIndex(static_cast<std::uint16_t>(c & 0x7fff));
		}
	if (stack == nullptr)
		return;
	if (stack->isItemDamaged() && stack->getMaxDamage() > 0)
	{
		const int max = stack->getMaxDamage();
		const int used = stack->getItemDamageForDisplay();
		const int length = (kIconSize - 4) - (used * (kIconSize - 4)) / max;
		const int health = 255 - (used * 255) / max;
		fillRect(x0 + 2, y0 + kIconSize - 3, kIconSize - 4, 2, kBarBack);
		fillRect(x0 + 2, y0 + kIconSize - 3, length, 1, rgbIndex(255 - health, health, 0));
	}
	if (stack->stackSize > 1)
		drawCount(stack->stackSize, x0 + kIconSize, y0 + kIconSize);
}

void upload()
{
	// g_pixels -> 8x8 tiles in map order (tile n = row n/32, column n%32), one tile
	// at a time through a 64-byte stage so VRAM only ever sees 32-bit writes (VRAM
	// ignores 8-bit stores) without a second full-size copy of the strip in RAM.
	// Tile 0 stays blank for the rest of the 32x32 map; strip tiles are 1..128.
	volatile std::uint32_t *vram = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + 16;
	std::uint32_t stage[16];
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = 0; tx < kTileCols; ++tx)
		{
			std::uint8_t *dst = reinterpret_cast<std::uint8_t *>(stage);
			for (int y = 0; y < 8; ++y)
			{
				std::memcpy(dst, &g_pixels[ty * 8 + y][tx * 8], 8);
				dst += 8;
			}
			for (int i = 0; i < 16; ++i)
				*vram++ = stage[i];
		}
	for (int i = 0; i < 256; ++i)
		BG_PALETTE_SUB[i] = g_palette[i];
}

// Only the tile columns tx0..tx1 of the strip (a slot or two), palette included.
void uploadColumns(int tx0, int tx1)
{
	volatile std::uint32_t *base = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + 16;
	std::uint32_t stage[16];
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = tx0; tx <= tx1 && tx < kTileCols; ++tx)
		{
			std::uint8_t *dst = reinterpret_cast<std::uint8_t *>(stage);
			for (int y = 0; y < 8; ++y)
			{
				std::memcpy(dst, &g_pixels[ty * 8 + y][tx * 8], 8);
				dst += 8;
			}
			volatile std::uint32_t *vram = base + (ty * kTileCols + tx) * 16;
			for (int i = 0; i < 16; ++i)
				vram[i] = stage[i];
		}
	for (int i = 0; i < 256; ++i)
		BG_PALETTE_SUB[i] = g_palette[i];
}

bool ensureReady()
{
	if (g_ready)
		return g_bg >= 0;
	g_ready = true;

	// Bank H (32KB) is the only sub-engine background bank not taken: A-D
	// are the 3D engine's texture image banks and E its palette bank
	// (DsiEarlyVideo.cpp). Bank I right after it: 48KB in all. Tiles from
	// offset 0 (strip, touch layout, minimap: 717 tiles), the map in the last
	// 2KB block (46KB) -- with the map at 0 and the tiles at 16KB, the
	// minimap's tiles did not fit.
	vramSetBankH(VRAM_H_SUB_BG);
	vramSetBankI(VRAM_I_SUB_BG_0x06208000);
	g_bg = bgInitSub(0, BgType_Text8bpp, BgSize_T_256x256, 23, 0);
	if (g_bg < 0)
	{
		MC_LOG_WARN("dsi", "bottom hotbar: bgInitSub failed\n");
		return false;
	}
	bgSetPriority(g_bg, 0);
	// bgInitSub() may already have switched the layer on; keep it off until
	// the first strip is uploaded, so g_visible matches the hardware.
	REG_DISPCNT_SUB &= ~DISPLAY_BG0_ACTIVE;

	volatile std::uint16_t *map = bgGetMapPtr(g_bg);
	for (int i = 0; i < 32 * 32; ++i)
		map[i] = 0;
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = 0; tx < kTileCols; ++tx)
			map[ty * 32 + tx] = static_cast<std::uint16_t>(1 + ty * kTileCols + tx);
	volatile std::uint32_t *blank = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg));
	for (int i = 0; i < 16; ++i)
		blank[i] = 0;
	// The touch layout: its tiles once (palette indices offset to its range),
	// and the map rows under the hotbar strip.
	{
		volatile std::uint32_t *tiles = blank + kLayoutFirstTile * 16;
#if defined(DSI_NTR_BUILD)
		// Unpacked one 64-byte tile at a time (see kDsiTouchLayoutTileZ).
		z_stream zs;
		std::memset(&zs, 0, sizeof(zs));
		zs.next_in = const_cast<Bytef *>(kDsiTouchLayoutTileZ);
		zs.avail_in = sizeof(kDsiTouchLayoutTileZ);
		const bool zok = inflateInit2(&zs, 10) == Z_OK;
		for (int t = 0; t < kDsiTouchLayoutTiles; ++t)
		{
			std::uint8_t tile[64];
			std::memset(tile, 0, sizeof(tile));
			if (zok)
			{
				zs.next_out = tile;
				zs.avail_out = sizeof(tile);
				inflate(&zs, Z_SYNC_FLUSH);
			}
			for (int w = 0; w < 16; ++w)
			{
				const std::uint8_t *px = &tile[w * 4];
				tiles[t * 16 + w] = static_cast<std::uint32_t>(kLayoutPaletteBase + px[0]) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[1]) << 8) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[2]) << 16) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[3]) << 24);
			}
		}
		if (zok)
			inflateEnd(&zs);
		else
			MC_LOG_WARN("dsi", "bottom hotbar: layout tiles could not be unpacked\n");
#else
		for (int t = 0; t < kDsiTouchLayoutTiles; ++t)
			for (int w = 0; w < 16; ++w)
			{
				const std::uint8_t *px = &kDsiTouchLayoutTileData[t][w * 4];
				tiles[t * 16 + w] = static_cast<std::uint32_t>(kLayoutPaletteBase + px[0]) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[1]) << 8) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[2]) << 16) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[3]) << 24);
			}
#endif
		for (int ty = 0; ty < kDsiTouchLayoutRows; ++ty)
			for (int tx = 0; tx < 32; ++tx)
				map[(kDsiTouchLayoutFirstRow + ty) * 32 + tx] =
					static_cast<std::uint16_t>(kLayoutFirstTile + kDsiTouchLayoutMap[ty][tx]);
		for (int i = 0; i < kDsiTouchLayoutColours; ++i)
			BG_PALETTE_SUB[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	}
	// The minimap's tiles over the Touch Zone's inner panel, blank (class 0)
	// until its first rows are drawn.
	{
		volatile std::uint32_t *mapTiles = blank + kMapFirstTile * 16;
		const std::uint32_t fill = 0x01010101u * static_cast<std::uint32_t>(kMapPaletteBase);
		for (int i = 0; i < kMapTileCols * kMapTileRows * 16; ++i)
			mapTiles[i] = fill;
		// The map's tile entries stay the layout's own until the minimap is
		// shown (setMapTilesShown()).
		fillMapPalette();
		for (int i = 0; i < kMapClasses * 3; ++i)
			BG_PALETTE_SUB[kMapPaletteBase + i] = g_palette[kMapPaletteBase + i];
		BG_PALETTE_SUB[kMapMarker] = RGB15(31, 4, 4);
		BG_PALETTE_SUB[kMapMarkerEdge] = RGB15(31, 31, 31);
	}
	BG_PALETTE_SUB[0] = RGB15(0, 0, 0);
	MC_LOG_DEBUG("dsi", "bottom hotbar: sub BG0 on VRAM bank H ready\n");
	return true;
}

void setVisible(bool visible)
{
	if (visible == g_visible)
		return;
	g_visible = visible;
	if (visible)
		REG_DISPCNT_SUB |= DISPLAY_BG0_ACTIVE;
	else
	{
		REG_DISPCNT_SUB &= ~DISPLAY_BG0_ACTIVE;
		g_drawnValid = false;
	}
}
} // namespace


// ---------------------------------------------------------------- minimap
// What the map shows is kept per chunk, apart from the world: a chunk is read
// once when it loads (4 block rows a frame), again when its decoration lands
// and every ~8 s near the player, and what was seen stays on the map after the
// chunk unloads. The whole 88x56-block window is then composed from that
// memory in one go and uploaded in the same frame, so it changes at once
// rather than row by row. Never-seen ground is a dim checker, not black.
namespace
{
constexpr int kMapChunkSlotsX = 8, kMapChunkSlotsZ = 6; // a window spans <= 7 x 5 chunks
constexpr int kMapSlots = kMapChunkSlotsX * kMapChunkSlotsZ;
struct MapChunk
{
	int x = 0, z = 0;
	bool used = false;
	bool populated = false;
	int scanRow = 16;       // next row to read; 16 = complete
	int scanY = 0;          // player height the Nether scan started from
	unsigned scannedAt = 0; // frame counter when the last scan finished
	std::uint8_t cls[256];  // surface class, index lz << 4 | lx
	std::uint8_t hgt[256];  // surface height, 0 = unknown
};
#if defined(DSI_NTR_BUILD)
// Plain DS: the map's memory (~45 KB) exists only while the minimap is on.
struct MapStore
{
	MapChunk chunks[kMapSlots];
	alignas(4) std::uint8_t pixels[kMapH][kMapW];
};
MapStore *g_mapStore = nullptr;
#define g_mapChunks (g_mapStore->chunks)
#define g_mapPixels (g_mapStore->pixels)
#else
MapChunk g_mapChunks[kMapSlots];
alignas(4) std::uint8_t g_mapPixels[kMapH][kMapW];
#endif
std::uint8_t g_mapRowCls[kMapBlocksW + 2], g_mapRowH[kMapBlocksW + 2];
std::uint8_t g_mapPrevH[kMapBlocksW];
std::uint8_t g_blockClass[256];
bool g_blockClassReady = false;
bool g_mapHell = false;
World *g_mapWorld = nullptr;
unsigned g_mapFrame = 0;
int g_mapCentreX = 0x7fffffff, g_mapCentreZ = 0;
bool g_mapDirty = true;
// What a pending compose must redo: everything (g_mapFullDirty: a move, a new
// world, the tiles overwritten), or only the world rows [z0, z1] of chunks
// whose scan finished (the map rows they cover and the one below them, whose
// shading compares against them). Every other row is already what a full
// compose at the same centre would draw.
bool g_mapFullDirty = true;
int g_mapDirtyZ0 = 0x7fffffff, g_mapDirtyZ1 = -0x7fffffff;
int g_mapSinceCompose = 99;
int g_mapScanSlot = -1;   // chunk being read
int g_mapPickDelay = 0;
bool g_mapPickAgain = true; // a scan just finished: look for the next one now
int g_mapDrawnYaw = -1;
bool g_mapShown = false;  // the map's tiles are the ones on screen
int g_markerYaw = 0;
constexpr unsigned kMapRescanFrames = 480;
constexpr int kMapScanRowsPerFrame = 4;
constexpr int kMapComposeGap = 6;

MapChunk &mapSlot(int cx, int cz)
{
	return g_mapChunks[(cx & (kMapChunkSlotsX - 1)) + kMapChunkSlotsX * (((cz % kMapChunkSlotsZ) + kMapChunkSlotsZ) % kMapChunkSlotsZ)];
}

void buildBlockClasses()
{
	std::memset(g_blockClass, 15, sizeof(g_blockClass));
	g_blockClass[0] = 0;
	const struct { int id; int cls; } table[] = {
		{8, 1}, {9, 1}, {10, 2}, {11, 2}, {2, 3}, {3, 4}, {60, 4}, {1, 5}, {4, 5}, {7, 5}, {48, 5},
		{67, 5}, {43, 5}, {44, 5}, {98, 5}, {12, 6}, {24, 6}, {13, 7}, {82, 7}, {5, 8}, {17, 8}, {53, 8},
		{47, 8}, {54, 8}, {58, 8}, {85, 8}, {18, 9}, {31, 9}, {32, 9}, {37, 9}, {38, 9}, {81, 9},
		{83, 9}, {106, 9}, {111, 9}, {78, 10}, {80, 10}, {79, 11}, {87, 12}, {112, 12}, {113, 12},
		{114, 12}, {88, 13}, {49, 13}, {89, 14},
	};
	for (const auto &e : table)
		g_blockClass[e.id] = static_cast<std::uint8_t>(e.cls);
	g_blockClassReady = true;
}

// The block that shows from above in one column and its height (y + 1 of it);
// 0 when nothing does. Overworld/End: the heightmap's top plus a snow layer on
// it. Nether: the first block at or below the player's head (the heightmap
// there is the bedrock roof), at most 32 blocks down.
int columnSurface(Chunk *chunk, int lx, int lz, bool hell, int fromY, std::uint8_t &cls)
{
	if (!hell)
	{
		const int h = chunk->heightMap[lz << 4 | lx];
		if (h <= 0)
		{
			cls = 0;
			return 0;
		}
		int id = chunk->getBlockID(lx, h - 1, lz);
		if (h < 128 && chunk->getBlockID(lx, h, lz) == 78)
			id = 78;
		cls = g_blockClass[id & 255];
		return h;
	}
	int y = fromY + 1;
	if (y > 126)
		y = 126;
	for (int n = 0; n < 32 && y > 0; ++n, --y)
	{
		const int id = chunk->getBlockID(lx, y, lz);
		if (id != 0)
		{
			cls = g_blockClass[id & 255];
			return y + 1;
		}
	}
	cls = 0;
	return 0;
}

// The player: a red dot with a white rim at the map centre and a white tick
// toward where they face (8 directions). Laid over the tile rows under it as
// they are uploaded, so a turn re-uploads two rows and nothing is recomposed.
std::uint8_t markerPixel(int x, int y)
{
	const int dx = x - kMapW / 2, dy = y - kMapVisibleH / 2;
	if (dx >= -2 && dx <= 1 && dy >= -2 && dy <= 1)
		return (dx == -2 || dx == 1 || dy == -2 || dy == 1) ? kMapMarkerEdge : kMapMarker;
	// Yaw 0 faces south (+z, down on the map), 90 west, 180 north, 270 east.
	static const signed char kDir[8][2] = {{0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}, {1, 0}, {1, 1}};
	const int ux = kDir[g_markerYaw][0], uy = kDir[g_markerYaw][1];
	for (int step = 3; step <= 5; ++step)
	{
		const int tx = ux > 0 ? step - 1 : ux * step;
		const int ty = uy > 0 ? step - 1 : uy * step;
		if (dx == tx && dy == ty)
			return kMapMarkerEdge;
	}
	return 0;
}

// Tile rows [first, first + count) of g_mapPixels to VRAM, 32-bit writes; the
// marker's rows (pixel rows 48-63, tile rows 6-7) get it laid over.
void uploadMapTileRows(int first, int count)
{
	volatile std::uint32_t *tiles = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + kMapFirstTile * 16;
	static_assert(kMapW % 8 == 0, "map rows are read a word at a time");
	alignas(4) static std::uint8_t marked[8][kMapW];
	for (int ty = first; ty < first + count && ty < kMapTileRows; ++ty)
	{
		// The rows as they are, or (the marker's rows) a copy with it laid over.
		const std::uint8_t *src = g_mapPixels[ty * 8];
		if (ty * 8 + 8 > kMapVisibleH / 2 - 6 && ty * 8 < kMapVisibleH / 2 + 6)
		{
			std::memcpy(marked, g_mapPixels[ty * 8], sizeof(marked));
			for (int y = 0; y < 8; ++y)
				for (int x = kMapW / 2 - 6; x < kMapW / 2 + 6; ++x)
					if (const std::uint8_t m = markerPixel(x, ty * 8 + y))
						marked[y][x] = m;
			src = marked[0];
		}
		const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(src);
		for (int tx = 0; tx < kMapTileCols; ++tx)
		{
			volatile std::uint32_t *dst = tiles + (ty * kMapTileCols + tx) * 16;
			const std::uint32_t *w = words + tx * 2;
			for (int y = 0; y < 8; ++y, w += kMapW / 4)
			{
				dst[y * 2] = w[0];
				dst[y * 2 + 1] = w[1];
			}
		}
	}
}

// The Touch Zone panel as the layout draws it (its "Touch Zone" label), for
// when the minimap is off.
void setMapTilesShown(bool map)
{
	if (map == g_mapShown || g_bg < 0)
		return;
	g_mapShown = map;
	volatile std::uint16_t *tileMap = bgGetMapPtr(g_bg);
	for (int ty = 0; ty < kMapTileRows; ++ty)
		for (int tx = 0; tx < kMapTileCols; ++tx)
		{
			const int row = kMapScreenTileY + ty, col = kMapScreenTileX + tx;
			tileMap[row * 32 + col] = static_cast<std::uint16_t>(
				map ? kMapFirstTile + ty * kMapTileCols + tx
				    : kLayoutFirstTile + kDsiTouchLayoutMap[row - kDsiTouchLayoutFirstRow][col]);
		}
}

// One row of 88 block columns at world z `wz` from the chunk memory.
void sampleMapRow(int wz, int x0)
{
	const int cz = wz >> 4, lz = wz & 15;
	int c = 0;
	while (c < kMapBlocksW)
	{
		const int wx = x0 + c;
		const int cx = wx >> 4, lx = wx & 15;
		const int n = 16 - lx < kMapBlocksW - c ? 16 - lx : kMapBlocksW - c;
		const MapChunk &m = mapSlot(cx, cz);
		if (m.used && m.x == cx && m.z == cz)
		{
			std::memcpy(&g_mapRowCls[c], &m.cls[lz << 4 | lx], n);
			std::memcpy(&g_mapRowH[c], &m.hgt[lz << 4 | lx], n);
		}
		else
		{
			std::memset(&g_mapRowCls[c], 0, n);
			std::memset(&g_mapRowH[c], 0, n);
		}
		c += n;
	}
}

// Map rows (two pixels each) above the coordinate bar; the rows under it are
// drawCoordBar()'s, which every compose calls right after.
constexpr int kMapVisibleBlocksH = kMapVisibleH / 2;

// Composes map rows [first, last] of the window around (centreX, centreZ)
// into g_mapPixels; composeMap() is all of them.
void composeMapRows(int first, int last, int c0 = 0, int c1 = kMapBlocksW)
{
	const int x0 = g_mapCentreX - kMapBlocksW / 2;
	const int z0 = g_mapCentreZ - kMapVisibleH / 4;
	sampleMapRow(z0 + first - 1, x0);
	std::memcpy(g_mapPrevH, g_mapRowH, kMapBlocksW);
	for (int r = first; r <= last; ++r)
	{
		sampleMapRow(z0 + r, x0);
		std::uint16_t *line0 = reinterpret_cast<std::uint16_t *>(g_mapPixels[r * 2]);
		std::uint16_t *line1 = reinterpret_cast<std::uint16_t *>(g_mapPixels[r * 2 + 1]);
		for (int c = c0; c < c1; ++c)
		{
			const int h = g_mapRowH[c];
			int shade;
			if (h == 0)
				shade = 1 + ((x0 + c + z0 + r) & 1); // never seen: a dim checker, fixed to the world
			else
			{
				const int north = g_mapPrevH[c];
				shade = (north == 0 || h == north) ? 0 : (h > north ? 1 : 2);
			}
			const std::uint16_t px = static_cast<std::uint16_t>(kMapPaletteBase + g_mapRowCls[c] * 3 + shade);
			const std::uint16_t pair = static_cast<std::uint16_t>(px | (px << 8));
			line0[c] = pair;
			line1[c] = pair;
		}
		std::memcpy(g_mapPrevH, g_mapRowH, kMapBlocksW);
	}
}

void composeMap()
{
	composeMapRows(0, kMapVisibleBlocksH - 1);
}

// The window moved by (dx, dz) blocks: what stays in it is moved by as many
// pixels and only the blocks that came in are composed (a full compose was
// ~7 ms at 67 MHz, on every block the player crossed). Every block's pixels
// depend only on its world column and the one north of it, so the result is
// the full compose's. Returns false when nothing of the old window stays.
bool scrollMap(int dx, int dz)
{
	const int adx = dx < 0 ? -dx : dx, adz = dz < 0 ? -dz : dz;
	if (adx >= kMapBlocksW || adz >= kMapVisibleBlocksH)
		return false;
	const int sx = dx * 2, sz = dz * 2; // pixels
	const int rowBytes = kMapW - (sx < 0 ? -sx : sx);
	if (sz >= 0)
	{
		for (int y = 0; y + sz < kMapVisibleH; ++y)
			std::memmove(&g_mapPixels[y][sx < 0 ? -sx : 0], &g_mapPixels[y + sz][sx > 0 ? sx : 0], rowBytes);
	}
	else
	{
		for (int y = kMapVisibleH - 1; y + sz >= 0; --y)
			std::memmove(&g_mapPixels[y][sx < 0 ? -sx : 0], &g_mapPixels[y + sz][sx > 0 ? sx : 0], rowBytes);
	}
	g_mapCentreX += dx;
	g_mapCentreZ += dz;
	// The rows that came in (all columns), then the columns that came in.
	if (dz > 0)
		composeMapRows(kMapVisibleBlocksH - dz, kMapVisibleBlocksH - 1);
	else if (dz < 0)
		composeMapRows(0, -dz - 1);
	const int rf = dz > 0 ? 0 : -dz, rl = dz > 0 ? kMapVisibleBlocksH - 1 - dz : kMapVisibleBlocksH - 1;
	if (dx > 0 && rf <= rl)
		composeMapRows(rf, rl, kMapBlocksW - dx, kMapBlocksW);
	else if (dx < 0 && rf <= rl)
		composeMapRows(rf, rl, 0, -dx);
	return true;
}

// Reads up to kMapScanRowsPerFrame rows of the chunk being scanned.
void scanStep(Minecraft *mc, int playerY)
{
	MapChunk &m = g_mapChunks[g_mapScanSlot];
	IChunkProvider *provider = g_mapWorld->getIChunkProvider();
	Chunk *chunk = provider != nullptr ? provider->getChunkIfExists(m.x, m.z) : nullptr;
	if (chunk == nullptr || chunk->isEmpty())
	{
		g_mapScanSlot = -1;
		return;
	}
	if (m.scanRow == 0)
	{
		m.scanY = playerY;
		m.populated = chunk->isTerrainPopulated;
	}
	const int end = m.scanRow + kMapScanRowsPerFrame < 16 ? m.scanRow + kMapScanRowsPerFrame : 16;
	for (int lz = m.scanRow; lz < end; ++lz)
		for (int lx = 0; lx < 16; ++lx)
		{
			std::uint8_t cls = 0;
			m.hgt[lz << 4 | lx] = static_cast<std::uint8_t>(columnSurface(chunk, lx, lz, g_mapHell, m.scanY, cls));
			m.cls[lz << 4 | lx] = cls;
		}
	m.scanRow = end;
	if (end >= 16)
	{
		m.scannedAt = g_mapFrame;
		g_mapScanSlot = -1;
		g_mapDirty = true;
		g_mapPickAgain = true; // the next chunk is looked for at once
		if (m.z * 16 < g_mapDirtyZ0)
			g_mapDirtyZ0 = m.z * 16;
		if (m.z * 16 + 15 > g_mapDirtyZ1)
			g_mapDirtyZ1 = m.z * 16 + 15;
	}
	(void)mc;
}

// The next chunk to read: never-read first, then those whose decoration has
// landed since, then (near the player only) the stalest; nearest first.
void pickScan(int playerChunkX, int playerChunkZ, int playerY)
{
	IChunkProvider *provider = g_mapWorld->getIChunkProvider();
	if (provider == nullptr)
		return;
	const int cx0 = (g_mapCentreX - kMapBlocksW / 2) >> 4, cx1 = (g_mapCentreX + kMapBlocksW / 2 - 1) >> 4;
	const int cz0 = (g_mapCentreZ - kMapVisibleH / 4) >> 4, cz1 = (g_mapCentreZ + kMapVisibleH / 4 - 1) >> 4;
	int bestScore = 0x7fffffff;
	int bestCx = 0, bestCz = 0;
	for (int cz = cz0; cz <= cz1; ++cz)
		for (int cx = cx0; cx <= cx1; ++cx)
		{
			MapChunk &m = mapSlot(cx, cz);
			const bool mine = m.used && m.x == cx && m.z == cz;
			const int dx = cx - playerChunkX < 0 ? playerChunkX - cx : cx - playerChunkX;
			const int dz = cz - playerChunkZ < 0 ? playerChunkZ - cz : cz - playerChunkZ;
			const int dist = dx > dz ? dx : dz;
			int tier;
			Chunk *chunk = nullptr;
			if (!mine || m.scanRow < 16)
				tier = 0;
			else
			{
				chunk = provider->getChunkIfExists(cx, cz);
				if (chunk == nullptr || chunk->isEmpty())
					continue;
				if (chunk->isTerrainPopulated && !m.populated)
					tier = 1;
				else if (g_mapHell && (playerY - m.scanY > 6 || m.scanY - playerY > 6) && dist <= 1)
					tier = 2;
				else if (dist <= 1 && g_mapFrame - m.scannedAt > kMapRescanFrames)
					tier = 3;
				else
					continue;
			}
			if (tier == 0)
			{
				chunk = provider->getChunkIfExists(cx, cz);
				if (chunk == nullptr || chunk->isEmpty())
					continue;
			}
			const int score = tier * 16 + dist;
			if (score < bestScore)
			{
				bestScore = score;
				bestCx = cx;
				bestCz = cz;
			}
		}
	if (bestScore == 0x7fffffff)
		return;
	MapChunk &m = mapSlot(bestCx, bestCz);
	if (!(m.used && m.x == bestCx && m.z == bestCz))
	{
		m.used = true;
		m.x = bestCx;
		m.z = bestCz;
		std::memset(m.cls, 0, sizeof(m.cls));
		std::memset(m.hgt, 0, sizeof(m.hgt));
		m.scannedAt = 0;
	}
	m.scanRow = 0;
	g_mapScanSlot = static_cast<int>(&m - g_mapChunks);
}

// The coordinate bar: "X -123 Y 64 Z 4567" in the 3x5 font at twice its
// size, light on the panel colour, over the panel's bottom two tile rows.
int g_coordX = 0x7fffffff, g_coordY = 0, g_coordZ = 0;

const std::uint8_t *coordGlyph(char c)
{
	static const std::uint8_t kMinus[5] = {0, 0, 7, 0, 0};
	static const std::uint8_t kX[5] = {5, 5, 2, 5, 5};
	static const std::uint8_t kY[5] = {5, 5, 2, 2, 2};
	static const std::uint8_t kZ[5] = {7, 1, 2, 4, 7};
	static const std::uint8_t kColon[5] = {0, 2, 0, 2, 0};
	if (c >= '0' && c <= '9')
		return kDigits[c - '0'];
	switch (c)
	{
	case '-': return kMinus;
	case 'X': return kX;
	case 'Y': return kY;
	case 'Z': return kZ;
	case ':': return kColon;
	default: return nullptr;
	}
}

void drawCoordBar(int x, int y, int z)
{
	g_coordX = x;
	g_coordY = y;
	g_coordZ = z;
	std::memset(&g_mapPixels[kMapVisibleH][0], kPanel, sizeof(g_mapPixels[0]) * (kMapH - kMapVisibleH));
	char text[48];
	// "X: 12 Y: 64 Z: -3": the colon keeps the letter apart from the number.
	// "X:%d Y:%d Z:%d" without snprintf (newlib's formatter, on every block
	// the player crosses).
	{
		char *p = text;
		const int values[3] = {x, y, z};
		const char names[3] = {'X', 'Y', 'Z'};
		for (int i = 0; i < 3; ++i)
		{
			if (i != 0)
				*p++ = ' ';
			*p++ = names[i];
			*p++ = ':';
			long v = values[i];
			if (v < 0)
			{
				*p++ = '-';
				v = -v;
			}
			char digits[12];
			int n = 0;
			do
			{
				digits[n++] = static_cast<char>('0' + v % 10);
				v /= 10;
			} while (v != 0);
			while (n > 0)
				*p++ = digits[--n];
		}
		*p = '\0';
	}
	// Each glyph 6x10 pixels with 2 between; a space is 6, a colon 4 wide
	// plus a 2-pixel gap after it.
	const auto advance = [](char c) { return c == ' ' ? 6 : (c == ':' ? 6 : 8); };
	int width = 0;
	for (const char *c = text; *c; ++c)
		width += advance(*c);
	int penX = (kMapW - width) / 2;
	if (penX < 1)
		penX = 1;
	const int penY = kMapVisibleH + 3;
	for (const char *c = text; *c && penX < kMapW - 6; ++c)
	{
		if (*c == ' ')
		{
			penX += advance(' ');
			continue;
		}
		const std::uint8_t *glyph = coordGlyph(*c);
		// The colon's dots sit in the glyph's middle column: drawn one
		// column left so the narrow advance still centres it.
		const int glyphX = *c == ':' ? penX - 2 : penX;
		if (glyph != nullptr)
			for (int row = 0; row < 5; ++row)
				for (int col = 0; col < 3; ++col)
					if (glyph[row] & (4 >> col))
						for (int sy = 0; sy < 2; ++sy)
						{
							g_mapPixels[penY + row * 2 + sy][glyphX + col * 2] = kText;
							g_mapPixels[penY + row * 2 + sy][glyphX + col * 2 + 1] = kText;
						}
		penX += advance(*c);
	}
}

int yawOctantOf(float yaw)
{
	int deg = static_cast<int>(yaw) % 360;
	if (deg < 0)
		deg += 360;
	return ((deg + 22) / 45) & 7;
}

// Where the bottom screen's per-frame time goes (one perf line every 300
// frames): the minimap's chunk scan, compose, VRAM uploads and coordinate bar.
struct MinimapProfile
{
	std::uint64_t scanUs = 0, composeUs = 0, uploadUs = 0, coordUs = 0, totalUs = 0;
	unsigned frames = 0, composes = 0, coords = 0;
};
MinimapProfile g_mapProf;
struct MapTimer
{
	std::uint64_t &acc;
	std::uint64_t start;
	explicit MapTimer(std::uint64_t &a) : acc(a), start(PlatformCompat::getMonotonicMicros()) {}
	~MapTimer() { acc += PlatformCompat::getMonotonicMicros() - start; }
};
void minimapFrameImpl(Minecraft *mc);
void minimapFrame(Minecraft *mc)
{
	{
		MapTimer total(g_mapProf.totalUs);
		minimapFrameImpl(mc);
	}
	if (++g_mapProf.frames >= 300)
	{
		const unsigned f = g_mapProf.frames;
		MC_LOG_DEBUG("dsi.perf", "minimap us/frame total=%u scan=%u compose=%u (%u) upload=%u coord=%u (%u)\n",
			(unsigned)(g_mapProf.totalUs / f), (unsigned)(g_mapProf.scanUs / f), (unsigned)(g_mapProf.composeUs / f),
			g_mapProf.composes, (unsigned)(g_mapProf.uploadUs / f), (unsigned)(g_mapProf.coordUs / f), g_mapProf.coords);
		g_mapProf = MinimapProfile();
	}
}

void minimapFrameImpl(Minecraft *mc)
{
	if (!dsiGetMinimap())
	{
		// Off: no chunk reads, no memory, the panel as the layout draws it.
		if (g_mapShown)
		{
			setMapTilesShown(false);
#if !defined(DSI_NTR_BUILD)
			std::memset(static_cast<void *>(g_mapChunks), 0, sizeof(g_mapChunks));
#endif
			g_mapWorld = nullptr;
			g_mapScanSlot = -1;
		}
#if defined(DSI_NTR_BUILD)
		delete g_mapStore;
		g_mapStore = nullptr;
#endif
		return;
	}
#if defined(DSI_NTR_BUILD)
	if (mc->theWorld == nullptr && g_mapStore != nullptr)
	{
		// Back at the menus: the map memory goes until a world is played again.
		setMapTilesShown(false);
		delete g_mapStore;
		g_mapStore = nullptr;
		g_mapWorld = nullptr;
		g_mapScanSlot = -1;
	}
#endif
	if (mc->theWorld == nullptr || mc->thePlayer == nullptr || g_bg < 0)
		return;
#if defined(DSI_NTR_BUILD)
	if (g_mapStore == nullptr)
	{
		g_mapStore = new (std::nothrow) MapStore();
		if (g_mapStore == nullptr)
			return; // no room right now: the panel stays as the layout draws it
		g_mapWorld = nullptr; // start over: nothing seen yet
		g_mapScanSlot = -1;
		g_mapDirty = true;
		g_mapFullDirty = true;
	}
#endif
	if (!g_blockClassReady)
		buildBlockClasses();
	setMapTilesShown(true);
	++g_mapFrame;
	++g_mapSinceCompose;
	EntityPlayer *player = mc->thePlayer;
	const int px = static_cast<int>(player->posX) - (player->posX < 0 ? 1 : 0);
	const int pz = static_cast<int>(player->posZ) - (player->posZ < 0 ? 1 : 0);
	const int py = static_cast<int>(player->posY);
	g_markerYaw = yawOctantOf(player->rotationYaw);

	if (mc->theWorld != g_mapWorld)
	{
		// Another world (or dimension): nothing seen yet.
		g_mapWorld = mc->theWorld;
		g_mapHell = mc->theWorld->worldProvider != nullptr && mc->theWorld->worldProvider->isHellWorld;
		std::memset(static_cast<void *>(g_mapChunks), 0, sizeof(g_mapChunks));
		g_mapScanSlot = -1;
		g_mapCentreX = 0x7fffffff;
		g_mapDirty = true;
		g_mapFullDirty = true;
	}

	// The window follows the player (it may be one block behind between
	// composes); a chunk read in progress goes on, a new one is picked.
	const int playerChunkX = px >> 4, playerChunkZ = pz >> 4;
	if (g_mapCentreX == 0x7fffffff)
	{
		g_mapCentreX = px;
		g_mapCentreZ = pz;
	}
	{
		MapTimer t(g_mapProf.scanUs);
		if (g_mapScanSlot >= 0)
			scanStep(mc, py);
		else if (++g_mapPickDelay >= 3)
		{
			// Looking for a chunk to read walks up to 35 slots with a chunk
			// lookup each; it can only find something new when a chunk was
			// loaded or unloaded, the player entered another chunk, or (a
			// decoration landed, a near chunk went stale) after a while: a
			// full look every 30 frames covers those.
			static std::uint32_t s_lastTopology = 0;
			static int s_lastChunkX = 0x7fffffff, s_lastChunkZ = 0;
			static unsigned s_lastFullPick = 0;
			const std::uint32_t topology = mc->theWorld->getChunkTopologyVersion();
			if (g_mapPickAgain || topology != s_lastTopology || playerChunkX != s_lastChunkX ||
				playerChunkZ != s_lastChunkZ || g_mapFrame - s_lastFullPick >= 30u || topology == 0u)
			{
				g_mapPickAgain = false;
				s_lastTopology = topology;
				s_lastChunkX = playerChunkX;
				s_lastChunkZ = playerChunkZ;
				s_lastFullPick = g_mapFrame;
				g_mapPickDelay = 0;
				pickScan(playerChunkX, playerChunkZ, py);
			}
		}
	}

	const int movedX = px - g_mapCentreX, movedZ = pz - g_mapCentreZ;
	if ((movedX != 0 || movedZ != 0) && g_mapSinceCompose >= kMapComposeGap)
		g_mapDirty = true;
	if (g_mapDirty && g_mapSinceCompose >= kMapComposeGap && !g_mapFullDirty &&
		px == g_mapCentreX && pz == g_mapCentreZ)
	{
		// Same centre: only the rows of the chunks just read, and the row
		// under them, are composed and uploaded again.
		const int z0 = g_mapCentreZ - kMapVisibleH / 4;
		int first = g_mapDirtyZ0 - z0, last = g_mapDirtyZ1 - z0 + 1;
		if (first < 0)
			first = 0;
		if (last > kMapVisibleBlocksH - 1)
			last = kMapVisibleBlocksH - 1;
		++g_mapProf.composes;
		if (first <= last)
		{
			{
				MapTimer t(g_mapProf.composeUs);
				composeMapRows(first, last);
			}
			MapTimer t(g_mapProf.uploadUs);
			const int tileFirst = (first * 2) / 8, tileLast = (last * 2 + 1) / 8;
			uploadMapTileRows(tileFirst, tileLast - tileFirst + 1);
		}
		g_mapDirty = false;
		g_mapDirtyZ0 = 0x7fffffff;
		g_mapDirtyZ1 = -0x7fffffff;
		g_mapSinceCompose = 0;
		if (g_markerYaw != g_mapDrawnYaw)
		{
			g_mapDrawnYaw = g_markerYaw;
			uploadMapTileRows((kMapVisibleH / 2 - 8) / 8, 2);
		}
	}
	else if (g_mapDirty && g_mapSinceCompose >= kMapComposeGap)
	{
		++g_mapProf.composes;
		{
			MapTimer t(g_mapProf.composeUs);
			if (g_mapFullDirty || !scrollMap(px - g_mapCentreX, pz - g_mapCentreZ))
			{
				g_mapCentreX = px;
				g_mapCentreZ = pz;
				composeMap();
			}
			else if (g_mapDirtyZ0 <= g_mapDirtyZ1)
			{
				// Chunks read since the last compose: their rows, and the one
				// under them, at the new centre.
				const int z0 = g_mapCentreZ - kMapVisibleH / 4;
				int first = g_mapDirtyZ0 - z0, last = g_mapDirtyZ1 - z0 + 1;
				if (first < 0)
					first = 0;
				if (last > kMapVisibleBlocksH - 1)
					last = kMapVisibleBlocksH - 1;
				if (first <= last)
					composeMapRows(first, last);
			}
			drawCoordBar(px, py, pz);
		}
		{
			MapTimer t(g_mapProf.uploadUs);
			uploadMapTileRows(0, kMapTileRows);
		}
		g_mapDirty = false;
		g_mapFullDirty = false;
		g_mapDirtyZ0 = 0x7fffffff;
		g_mapDirtyZ1 = -0x7fffffff;
		g_mapSinceCompose = 0;
		g_mapDrawnYaw = g_markerYaw;
	}
	else if (g_markerYaw != g_mapDrawnYaw)
	{
		g_mapDrawnYaw = g_markerYaw;
		uploadMapTileRows((kMapVisibleH / 2 - 8) / 8, 2);
	}

	if (px != g_coordX || py != g_coordY || pz != g_coordZ || g_mapSinceCompose == 0)
	{
		++g_mapProf.coords;
		MapTimer t(g_mapProf.coordUs);
		drawCoordBar(px, py, pz);
		uploadMapTileRows(kMapTileRows - kCoordTileRows, kCoordTileRows);
	}
}
} // namespace

void dsiBottomHotbarReset()
{
	g_ready = false;
	g_visible = false;
	g_bg = -1;
	g_drawnValid = false;
	for (int i = 0; i < kSlots; ++i)
		g_iconSig[i].itemID = -2;
	// The tiles were overwritten: the minimap is composed again.
	g_mapDirty = true;
	g_mapFullDirty = true;
	g_mapDrawnYaw = -1;
	g_mapShown = false;
	g_mapSinceCompose = 99;
	g_coordX = 0x7fffffff;
}

void dsiBottomHotbarFrame(Minecraft *mc)
{
	// A container screen has the sub engine; the hotbar comes back when it closes.
	if (dsiBottomCanvasOwnsDisplay())
		return;
	if (mc == nullptr || mc->thePlayer == nullptr || mc->thePlayer->inventory == nullptr || !ensureReady())
		return;
	g_framesSinceHud = 0;

	InventoryPlayer *inv = mc->thePlayer->inventory;
	const unsigned int epoch = RenderEngine::textureEpoch();
	if (g_iconRetryFrames > 0 && --g_iconRetryFrames == 0)
		for (int i = 0; i < kSlots; ++i)
			g_iconSig[i].itemID = -2;

	// Icons whose item changed (or whose atlas was reloaded) are rebuilt; the
	// strip is recomposed if anything visible changed.
	bool changed = !g_drawnValid;
	const bool selectionMoved = g_drawnValid && g_drawnSelected != inv->currentItem;
	DsiIconAtlas terrain, items;
	bool atlasesLoaded = false, haveTerrain = false, haveItems = false;
	for (int i = 0; i < kSlots; ++i)
	{
		ItemStack *stack = inv->mainInventory[i];
		const int itemID = stack != nullptr ? stack->itemID : -1;
		const int damage = stack != nullptr ? stack->getItemDamage() : 0;
		const int size = stack != nullptr ? stack->stackSize : 0;
		if (g_drawn[i].itemID != itemID || g_drawn[i].damage != damage || g_drawn[i].stackSize != size)
			changed = true;
		g_drawn[i].itemID = itemID;
		g_drawn[i].damage = damage;
		g_drawn[i].stackSize = size;

		IconSignature &sig = g_iconSig[i];
		// The clock and the compass are animated tiles (TextureFX) the atlas
		// copy does not follow: drawn from the animation's own 16x16 pixels,
		// again every 4 animation ticks (they showed the atlas placeholder,
		// pink, and only changed when the inventory redrew them -- tester).
		const TextureFX *fx = nullptr;
		if (stack != nullptr && ((Item::compass != nullptr && itemID == Item::compass->shiftedIndex) ||
				(Item::pocketSundial != nullptr && itemID == Item::pocketSundial->shiftedIndex)))
			fx = mc->renderEngine->dsiItemFx(stack->getIconIndex());
		if (fx != nullptr)
		{
			const int tick = mc->renderEngine->dsiDynamicTick() >> 2;
			if (sig.itemID == itemID && sig.damage == tick && sig.epoch == epoch)
				continue;
			std::uint16_t *icon = g_icons[i];
			for (int y = 0; y < kIconSize; ++y)
				for (int x = 0; x < kIconSize; ++x)
				{
					const byte_t *p = &fx->imageData[((y * 16 / kIconSize) * 16 + x * 16 / kIconSize) * 4];
					const unsigned r = static_cast<std::uint8_t>(p[0]), g = static_cast<std::uint8_t>(p[1]),
						b = static_cast<std::uint8_t>(p[2]), a = static_cast<std::uint8_t>(p[3]);
					icon[y * kIconSize + x] = a < 128 ? 0 : static_cast<std::uint16_t>(0x8000 | RGB15(r >> 3, g >> 3, b >> 3));
				}
			sig.itemID = itemID;
			sig.damage = tick;
			sig.epoch = epoch;
			changed = true;
			continue;
		}
		if (sig.itemID == itemID && sig.damage == damage && sig.epoch == epoch)
			continue;
		if (!atlasesLoaded)
		{
			static CachedTextureId cachedTerrain;
			static CachedTextureId cachedItems;
			haveTerrain = dsiLoadIconAtlas(mc->renderEngine, cachedTerrain, "/terrain.png", terrain);
			haveItems = dsiLoadIconAtlas(mc->renderEngine, cachedItems, "/gui/items.png", items);
			atlasesLoaded = true;
		}
		dsiBuildItemIcon(g_icons[i], kIconSize, stack, haveTerrain ? &terrain : nullptr, haveItems ? &items : nullptr);
		sig.itemID = itemID;
		sig.damage = damage;
		sig.epoch = epoch;
		changed = true;
	}
	// An atlas that is not uploaded yet: try those icons again in a second
	// rather than every frame.
	if (atlasesLoaded && (!haveTerrain || !haveItems) && g_iconRetryFrames == 0)
		g_iconRetryFrames = 30;

	auto drawSlotFrame = [&](int i)
	{
		const int x = kStripX + i * kSlotSize;
		const int y = kStripY;
		fillRect(x, y, kSlotSize, kSlotSize, kSlotInner);
		if (i == inv->currentItem)
		{
			frameRect(x, y, kSlotSize, kSlotSize, 2, kSelectOuter);
			frameRect(x + 2, y + 2, kSlotSize - 4, kSlotSize - 4, 1, kSelectInner);
		}
		else
		{
			frameRect(x, y, kSlotSize, kSlotSize, 1, kSlotBorder);
		}
		drawSlot(i, inv->mainInventory[i], x + (kSlotSize - kIconSize) / 2, y + (kSlotSize - kIconSize) / 2);
	};
	if (!changed && selectionMoved && g_drawnSelected >= 0 && g_drawnSelected < kSlots &&
		inv->currentItem >= 0 && inv->currentItem < kSlots)
	{
		// Only the selection moved (sliding along the strip moves it every
		// frame): the two slots it left and reached, and only their tiles --
		// the whole strip was recomposed and uploaded each time.
		const int was = g_drawnSelected;
		drawSlotFrame(was);
		drawSlotFrame(inv->currentItem);
		g_drawnSelected = inv->currentItem;
		const int a = std::min(was, inv->currentItem), b = std::max(was, inv->currentItem);
		if (b - a <= 2)
			uploadColumns((kStripX + a * kSlotSize) / 8, (kStripX + (b + 1) * kSlotSize - 1) / 8);
		else
		{
			uploadColumns((kStripX + a * kSlotSize) / 8, (kStripX + (a + 1) * kSlotSize - 1) / 8);
			uploadColumns((kStripX + b * kSlotSize) / 8, (kStripX + (b + 1) * kSlotSize - 1) / 8);
		}
	}
	else if (selectionMoved)
		changed = true;
	if (changed)
	{
		resetPalette();
		std::memset(g_pixels, kPanel, sizeof(g_pixels));
		for (int i = 0; i < kSlots; ++i)
		{
			const int x = kStripX + i * kSlotSize;
			const int y = kStripY;
			fillRect(x, y, kSlotSize, kSlotSize, kSlotInner);
			if (i == inv->currentItem)
			{
				frameRect(x, y, kSlotSize, kSlotSize, 2, kSelectOuter);
				frameRect(x + 2, y + 2, kSlotSize - 4, kSlotSize - 4, 1, kSelectInner);
			}
			else
			{
				frameRect(x, y, kSlotSize, kSlotSize, 1, kSlotBorder);
			}
			drawSlot(i, inv->mainInventory[i], x + (kSlotSize - kIconSize) / 2, y + (kSlotSize - kIconSize) / 2);
		}
		g_drawnSelected = inv->currentItem;
		g_drawnValid = true;
		upload();
	}
	setVisible(true);
	minimapFrame(mc);
}

void dsiBottomHotbarAfterSwap()
{
	if (!g_visible)
		return;
	if (++g_framesSinceHud > 10)
		setVisible(false);
}

// The bottom screen's crafting table was touched (Minecraft::runTick()).
bool g_dsiOpenLegacyCrafting = false;

namespace
{
// A key held down for one frame by a touch button (released at the next
// dsiBottomTouchFrame()), and the crouch toggle's state.
int g_touchKeyToRelease = -1;
bool g_touchCrouch = false;
std::uint64_t g_touchJumpUntilUs = 0;
// The stylus is still down on the jump button: SPACE stays held (continuous
// jumping, as holding A) until it lifts -- dsiBottomTouchRelease().
bool g_touchJumpHeld = false;

void tapKey(int key)
{
	lwjgl::Keyboard::detail::pushKey(key, true);
	g_touchKeyToRelease = key;
}
}

void dsiBottomTouchFrame()
{
	if (g_touchKeyToRelease >= 0)
	{
		lwjgl::Keyboard::detail::pushKey(g_touchKeyToRelease, false);
		g_touchKeyToRelease = -1;
	}
	if (g_touchJumpUntilUs != 0 && !g_touchJumpHeld && PlatformCompat::getMonotonicMicros() >= g_touchJumpUntilUs)
	{
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_SPACE, false);
		g_touchJumpUntilUs = 0;
	}
	Minecraft *mc = Minecraft::getMinecraft();
	if (g_touchCrouch && (mc == nullptr || mc->currentScreen != nullptr || !g_visible))
	{
		// Leaving the world or opening a screen ends the toggled crouch.
		g_touchCrouch = false;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, false);
	}
}

void dsiBottomTouchRelease()
{
	// The minimum 150 ms still applies after a quick tap (dsiBottomTouchFrame()).
	g_touchJumpHeld = false;
}

// Zones measured on ingamesubscreen.png (EaglercraftDS's GameplayHotbar.cpp).
int dsiBottomTouchButton(int px, int py)
{
	if (!g_visible)
		return 0;
	// The right column: a 2x2 grid of 30x30 buttons (layout y + 32 on screen).
	if (py >= 32 + 24 && py <= 32 + 53)
	{
		if (px >= 192 && px <= 221)
			return 1; // pause
		if (px >= 224 && px <= 253)
			return 2; // third person
	}
	if (py >= 32 + 72 && py <= 32 + 101)
	{
		if (px >= 192 && px <= 221)
			return 3; // debug screen
		if (px >= 224 && px <= 253)
			return 8; // jump
	}
	if (py >= 162 && py <= 191)
		return 4 + px / 64; // 4 crafting, 5 inventory, 6 crouch, 7 throw
	return 0;
}

bool dsiBottomTouchPress(int px, int py)
{
	const int button = dsiBottomTouchButton(px, py);
	switch (button)
	{
	case 1: tapKey(lwjgl::Keyboard::KEY_ESCAPE); return true;
	case 2: tapKey(lwjgl::Keyboard::KEY_F5); return true;
	case 3: tapKey(lwjgl::Keyboard::KEY_F3); return true;
	case 4:
		// The crafting table: the console crafting screen (user request);
		// opened by Minecraft::runTick() on its next tick.
		g_dsiOpenLegacyCrafting = true;
		return true;
	case 5: tapKey(lwjgl::Keyboard::KEY_E); return true; // the chest: the Java inventory
	case 6:
		g_touchCrouch = !g_touchCrouch;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, g_touchCrouch);
		return true;
	case 7: tapKey(lwjgl::Keyboard::KEY_Q); return true;
	case 8:
		// Jump, as the A button: held for ~150 ms so a game tick (every 50 ms)
		// sees it whatever the frame rate.
		// Kept down while the stylus stays on the screen (g_touchJumpHeld).
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_SPACE, true);
		g_touchJumpUntilUs = PlatformCompat::getMonotonicMicros() + 150000ULL;
		g_touchJumpHeld = true;
		return true;
	default: return false;
	}
}

bool dsiBottomHotbarTouch(int px, int py)
{
	if (!g_visible || py < 0 || py >= kHeight || px < kStripX || px >= kStripX + kSlots * kSlotSize)
		return false;
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->thePlayer == nullptr || mc->thePlayer->inventory == nullptr)
		return false;
	mc->thePlayer->inventory->currentItem = (px - kStripX) / kSlotSize;
	return true;
}

#endif // DSI_PLATFORM
