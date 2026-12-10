// See DsiBottomCanvas.h for what this is and why it uses the sub 2D engine.
#ifdef DSI_PLATFORM

#include <algorithm>
#include "dsi/minecraft/DsiBottomCanvas.h"

#if DSI_BOTTOM_SCREEN_INVENTORY

#include <nds.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/minecraft/DsiBottomHotbar.h"
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#include "dsi/minecraft/DsiBottomIcons.h"
#include "java/BufferedImage.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderEngine.h"
#include "platform/Log.h"

#ifdef DSI_CANVAS_TEST
// Test seam (the emulator bench that exercises the rasteriser with synthetic
// sheets): hardware registers are not touched, the bitmap and palette land in
// these arrays, and textures come from these hooks.
namespace dsi_canvas_test
{
std::uint16_t vram[256 * 192 / 2];
std::uint16_t palette[256];
int bound = 0;
int basePasses = 0;
int overlayPasses = 0;
std::unique_ptr<BufferedImage> (*decode)(int) = nullptr;
bool (*atlas)(int which, DsiIconAtlas &out) = nullptr; // 0 terrain, 1 items
} // namespace dsi_canvas_test
#endif

namespace
{
constexpr int kW = 256;
constexpr int kH = 192;
constexpr int kMaxCommands = 4096;
// Palette entries the overlay layer may allocate beyond what the base used.
constexpr int kOverlayColours = 24;
// Colours the overlay layer may add to the palette map during one repaint
// (new entries and nearest-colour answers), forgotten before the next one.
constexpr int kOverlayMemo = 256;
// Icons are cached for up to 16x16 pixels: a GUI item is 16 logical pixels.
constexpr int kMaxIcon = 16;
#if defined(DSI_NTR_BUILD)
constexpr int kIconCacheSize = 32; // plain DS: 4 MB (~530 bytes an entry)
#else
constexpr int kIconCacheSize = 96;
#endif

enum CommandType : std::uint8_t
{
	kFill,
	kGradient,
	kTex,
	kGlyph,
	kItem,
};

struct Command
{
	std::uint8_t type;
	std::uint8_t layer;
	std::int16_t x, y, w, h; // logical GUI coordinates
	std::int16_t u, v;       // texture offset (texels), or glyph index in u
	std::int32_t tex;
	std::uint32_t c0, c1;
	std::int32_t itemId;
	std::int16_t damage, count;
	ItemStack *stack; // not hashed; only used before the frame ends
};

struct Box
{
	int x0, y0, x1, y1; // pixels, empty when x1 <= x0
	bool empty() const { return x1 <= x0 || y1 <= y0; }
};

Box unionBox(const Box &a, const Box &b)
{
	if (a.empty())
		return b;
	if (b.empty())
		return a;
	return Box{a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1,
		a.y1 > b.y1 ? a.y1 : b.y1};
}

// A texture sampled by the rasteriser: an RGBA8 copy RenderAPI keeps (terrain,
// items), or a decoded GUI sheet as a palette of up to 255 colours (index 0
// transparent).
struct SheetView
{
	DsiTexturePixels tex;                 // a texture's kept copy (tex.width > 0)
	const std::uint8_t *idx = nullptr;
	const std::uint16_t *pal = nullptr;
	int w = 0, h = 0;
};

struct Sheet
{
	int tex = -1;
	unsigned int epoch = ~0u;
	unsigned int lastUse = 0;
	bool failed = false;
	int w = 0, h = 0;
	std::vector<std::uint8_t> idx;
	std::uint16_t pal[256];
};

struct IconEntry
{
	int itemId = -1;
	int damage = 0;
	int size = 0;
	unsigned int epoch = ~0u;
	std::uint16_t px[kMaxIcon * kMaxIcon];
};

struct Atlases
{
	DsiIconAtlas terrain, items;
	bool haveTerrain = false, haveItems = false;
	bool loaded = false;
};

#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
#define DSI_CANVAS_ONE_BITMAP 1
#else
#define DSI_CANVAS_ONE_BITMAP 0
#endif

struct Canvas
{
	Minecraft *mc = nullptr;
	bool active = false;
	bool hardwareOn = false;
	bool parked = false; // DSi: closed but kept (its decoded sheets with it)
	bool shown = false;
	bool forceBase = false;
	int idleFrames = 0;
	int retryCountdown = 0;
	int layer = 0;
	int originX = 0, originY = 0;
	int guiW = kW, guiH = kH;
	std::int32_t scaleX = 65536, scaleY = 65536; // 16.16 pixels per logical unit
	unsigned int clock = 0;

	std::vector<Command> cmds;
	std::uint32_t hash[2] = {0, 0};
	std::uint32_t lastHash[2] = {0, 1};
	Box lastOverlay = {0, 0, 0, 0};
	bool incomplete = false;

	std::uint8_t base[kH][kW];
#if DSI_CANVAS_ONE_BITMAP
	// Plain DS: no second 48 KB bitmap. The overlay is drawn over `base`
	// itself and taken off again by redrawing the base commands inside the
	// box it covered (see dsiBottomCanvasEnd()). Every screen opened asked a
	// fragmented 4 MB heap for this whole struct at once; the "net" ROM ran
	// out of memory opening an inventory (logs be14837b, 5a24b19a).
	std::uint8_t (&display)[kH][kW] = base;
#else
	std::uint8_t display[kH][kW];
#endif
#if defined(DSI_NTR_BUILD)
	// 15-bit colour -> palette index, as a hash (linear probing): a screen
	// uses a few hundred colours, and the 32 KB direct table was a third of
	// the block this canvas needs at once (log 683f6a7f: "out of memory"
	// opening the inventory with 108 KB the largest free block).
	static constexpr int kIdxSlots = 2048;
	std::uint16_t idxKey[kIdxSlots]; // 0xffff: empty
	std::uint8_t idxVal[kIdxSlots];
	int idxUsed = 0;
#else
	std::uint8_t idxOf[32768]; // 15-bit colour -> palette index (0 = none yet)
#endif
	std::uint16_t pal[256];
	int palCount = 1;
	int baseCount = 1;
	std::uint16_t overlayColours[kOverlayMemo];
	std::uint8_t coarseBase[512];    // nearest-colour answers per coarse cell (0 = none)
	std::uint8_t coarseOverlay[512];
	int overlayColourCount = 0;
	bool inOverlay = false;
	bool palDirty = true;

	// Eight, not four: a menu on this screen (panorama, gui.png and the legacy button,
	// slider and tick-box sprites) uses more distinct sheets than four, and with four
	// each frame evicted and decoded a PNG again -- seconds a frame.
	Sheet sheets[8];
	Atlases atlases;
	int preparedTex = -1;
	unsigned int preparedEpoch = ~0u;
	std::vector<IconEntry> icons;
};

Canvas *g_c = nullptr;

constexpr std::uint16_t kBackdrop = static_cast<std::uint16_t>(RGB15(2, 2, 3));

std::uint32_t mixWord(std::uint32_t h, std::uint32_t v)
{
	return (h ^ v) * 16777619u;
}

std::int32_t px(const Canvas &c, int logicalX)
{
	return (static_cast<std::int32_t>(logicalX) * c.scaleX + 0x8000) >> 16;
}

std::int32_t py(const Canvas &c, int logicalY)
{
	return (static_cast<std::int32_t>(logicalY) * c.scaleY + 0x8000) >> 16;
}

int clampi(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

// --- palette ---------------------------------------------------------------

#if defined(DSI_NTR_BUILD)
inline unsigned idxHash(std::uint16_t c15)
{
	return (c15 * 40503u >> 5) & (Canvas::kIdxSlots - 1);
}
inline std::uint8_t idxGet(const Canvas &c, std::uint16_t c15)
{
	for (unsigned i = idxHash(c15);; i = (i + 1) & (Canvas::kIdxSlots - 1))
	{
		const std::uint16_t k = c.idxKey[i];
		if (k == c15)
			return c.idxVal[i];
		if (k == 0xffff)
			return 0;
	}
}
inline void idxSet(Canvas &c, std::uint16_t c15, std::uint8_t v)
{
	unsigned i = idxHash(c15);
	for (;; i = (i + 1) & (Canvas::kIdxSlots - 1))
	{
		if (c.idxKey[i] == c15)
		{
			c.idxVal[i] = v;
			return;
		}
		if (c.idxKey[i] == 0xffff)
			break;
	}
	if (c.idxUsed >= Canvas::kIdxSlots * 3 / 4)
		return; // full: the colour is looked up the slow way each time
	c.idxKey[i] = c15;
	c.idxVal[i] = v;
	++c.idxUsed;
}
inline void idxErase(Canvas &c, std::uint16_t c15)
{
	constexpr unsigned mask = Canvas::kIdxSlots - 1;
	unsigned i = idxHash(c15);
	for (;; i = (i + 1) & mask)
	{
		if (c.idxKey[i] == 0xffff)
			return;
		if (c.idxKey[i] == c15)
			break;
	}
	// Backward-shift deletion: the entries after it that probed past it move up.
	for (unsigned j = i;;)
	{
		j = (j + 1) & mask;
		if (c.idxKey[j] == 0xffff)
			break;
		const unsigned k = idxHash(c.idxKey[j]);
		if (((j - k) & mask) >= ((j - i) & mask))
		{
			c.idxKey[i] = c.idxKey[j];
			c.idxVal[i] = c.idxVal[j];
			i = j;
		}
	}
	c.idxKey[i] = 0xffff;
	--c.idxUsed;
}
inline void idxClear(Canvas &c)
{
	std::memset(c.idxKey, 0xff, sizeof(c.idxKey));
	c.idxUsed = 0;
}
#else
inline std::uint8_t idxGet(const Canvas &c, std::uint16_t c15) { return c.idxOf[c15]; }
inline void idxSet(Canvas &c, std::uint16_t c15, std::uint8_t v) { c.idxOf[c15] = v; }
inline void idxErase(Canvas &c, std::uint16_t c15) { c.idxOf[c15] = 0; }
inline void idxClear(Canvas &c) { std::memset(c.idxOf, 0, sizeof(c.idxOf)); }
#endif

std::uint8_t paletteIndexSlow(Canvas &c, std::uint16_t c15)
{
	const int limit = c.inOverlay ? 256 : 256 - kOverlayColours;
	if (c.palCount < limit)
	{
		const int index = c.palCount++;
		c.pal[index] = c15;
		c.palDirty = true;
		idxSet(c, c15, static_cast<std::uint8_t>(index));
		if (c.inOverlay && c.overlayColourCount < kOverlayMemo)
			c.overlayColours[c.overlayColourCount++] = c15;
		return static_cast<std::uint8_t>(index);
	}
	// Full: the nearest colour already there. Answers are shared by all colours
	// in the same coarse (3 bits a channel) cell, so a screen of many similar
	// but distinct colours does the search once per cell, not once per colour.
	const int key = ((c15 & 31) >> 2) | ((((c15 >> 5) & 31) >> 2) << 3) | ((((c15 >> 10) & 31) >> 2) << 6);
	std::uint8_t *cache = c.inOverlay ? c.coarseOverlay : c.coarseBase;
	int best = cache[key];
	if (best == 0 && c.inOverlay)
		best = c.coarseBase[key];
	if (best == 0)
	{
		int bestDist = 0x7fffffff;
		const int r = c15 & 31, g = (c15 >> 5) & 31, b = (c15 >> 10) & 31;
		for (int i = 1; i < c.palCount; ++i)
		{
			const int dr = (c.pal[i] & 31) - r;
			const int dg = ((c.pal[i] >> 5) & 31) - g;
			const int db = ((c.pal[i] >> 10) & 31) - b;
			const int d = dr * dr + dg * dg + db * db;
			if (d < bestDist)
			{
				bestDist = d;
				best = i;
			}
		}
		cache[key] = static_cast<std::uint8_t>(best);
	}
	// Remembered for the colour itself too; for the overlay listed so the next
	// repaint forgets it again.
	if (!c.inOverlay)
	{
		idxSet(c, c15, static_cast<std::uint8_t>(best));
	}
	else if (c.overlayColourCount < kOverlayMemo)
	{
		idxSet(c, c15, static_cast<std::uint8_t>(best));
		c.overlayColours[c.overlayColourCount++] = c15;
	}
	return static_cast<std::uint8_t>(best);
}

inline std::uint8_t paletteIndex(Canvas &c, std::uint16_t c15)
{
	c15 &= 0x7fff;
	const std::uint8_t known = idxGet(c, c15);
	return known != 0 ? known : paletteIndexSlow(c, c15);
}

void resetPalette(Canvas &c)
{
	idxClear(c);
	std::memset(c.coarseBase, 0, sizeof(c.coarseBase));
	std::memset(c.coarseOverlay, 0, sizeof(c.coarseOverlay));
	c.palCount = 1;
	c.pal[0] = kBackdrop;
	c.overlayColourCount = 0;
	c.inOverlay = false;
	c.palDirty = true;
}

// Forgets what the previous overlay repaint added to the palette map.
void resetOverlayPalette(Canvas &c)
{
	for (int i = 0; i < c.overlayColourCount; ++i)
		idxErase(c, c.overlayColours[i]);
	c.overlayColourCount = 0;
	std::memset(c.coarseOverlay, 0, sizeof(c.coarseOverlay));
	c.palCount = c.baseCount;
	c.palDirty = true;
}

std::uint16_t rgb8(int r, int g, int b)
{
	return static_cast<std::uint16_t>(RGB15(clampi(r, 0, 255) >> 3, clampi(g, 0, 255) >> 3, clampi(b, 0, 255) >> 3));
}

// --- sheets ----------------------------------------------------------------

// A photographic sheet (the menu panorama) does not fit 255 colours under the plain
// bit masks below, and the coarsest mask (2 bits a channel) turns it into 64 flat
// tones. This one keeps the 200 most used colours of a 4-bit-a-channel histogram, at
// their average, and maps every pixel to the nearest of them.
bool popularityPalette(const std::uint8_t *src, int w, int h, Sheet &sheet)
{
	constexpr int kMaxColours = 216; // the canvas keeps 232 for the base layer: leave room for the buttons
	std::vector<std::uint32_t> count(4096, 0), sumR(4096, 0), sumG(4096, 0), sumB(4096, 0);
	for (int i = 0; i < w * h; ++i)
	{
		const std::uint8_t *p = src + i * 4;
		if (p[3] < 128)
			continue;
		const int bin = ((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4);
		++count[bin];
		sumR[bin] += p[0];
		sumG[bin] += p[1];
		sumB[bin] += p[2];
	}
	std::vector<int> bins;
	for (int b = 0; b < 4096; ++b)
		if (count[b] != 0)
			bins.push_back(b);
	if (bins.empty())
		return false;
	if (static_cast<int>(bins.size()) > kMaxColours)
	{
		std::nth_element(bins.begin(), bins.begin() + kMaxColours, bins.end(),
			[&](int a, int b) { return count[a] > count[b]; });
	}
	const int colours = static_cast<int>(bins.size()) < kMaxColours ? static_cast<int>(bins.size()) : kMaxColours;
	int pr[kMaxColours], pg[kMaxColours], pb[kMaxColours];
	for (int c = 0; c < colours; ++c)
	{
		const int b = bins[c];
		pr[c] = static_cast<int>(sumR[b] / count[b]);
		pg[c] = static_cast<int>(sumG[b] / count[b]);
		pb[c] = static_cast<int>(sumB[b] / count[b]);
		sheet.pal[c + 1] = rgb8(pr[c], pg[c], pb[c]);
	}
	// Every pixel goes to the nearest palette colour after a 4x4 ordered dither,
	// so the smooth sky and clouds keep their gradients instead of banding.
	// Answers are cached per 5-bit-a-channel colour (0 = not yet searched).
	std::vector<std::uint8_t> lut(32768, 0);
	static const int kBayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
		{
			const std::uint8_t *p = src + (y * w + x) * 4;
			if (p[3] < 128)
			{
				sheet.idx[y * w + x] = 0;
				continue;
			}
			const int d = (kBayer[(y & 3) * 4 + (x & 3)] - 8) / 2; // about +-4 of 255
			const int r = clampi(p[0] + d, 0, 255), g = clampi(p[1] + d, 0, 255), bl = clampi(p[2] + d, 0, 255);
			const int key = ((r >> 3) << 10) | ((g >> 3) << 5) | (bl >> 3);
			std::uint8_t best = lut[key];
			if (best == 0)
			{
				const int qr = (r & 0xf8) | 4, qg = (g & 0xf8) | 4, qb = (bl & 0xf8) | 4;
				int bestDist = 0x7fffffff;
				for (int c = 0; c < colours; ++c)
				{
					const int dr = pr[c] - qr, dg = pg[c] - qg, db = pb[c] - qb;
					const int dist = dr * dr * 3 + dg * dg * 4 + db * db * 2;
					if (dist < bestDist)
					{
						bestDist = dist;
						best = static_cast<std::uint8_t>(c + 1);
					}
				}
				lut[key] = best;
			}
			sheet.idx[y * w + x] = best;
		}
	sheet.pal[0] = 0;
	sheet.w = w;
	sheet.h = h;
	return true;
}

bool paletteImage(const BufferedImage &image, Sheet &sheet)
{
	const int w = image.getWidth();
	const int h = image.getHeight();
	if (w <= 0 || h <= 0 || w > 512 || h > 512)
		return false;
	const std::uint8_t *src = image.getRawPixels();
	sheet.idx.assign(static_cast<std::size_t>(w) * h, 0);
	static const std::uint16_t kMasks[3] = {0x7fff, 0x7bde, 0x739c};
	for (std::uint16_t mask : kMasks)
	{
		// static, not locals: 3 KB that would sit on the 16 KB DTCM stack.
		static std::uint16_t key[1024];
		static std::uint8_t val[1024];
		std::memset(key, 0, sizeof(key));
		int count = 1;
		bool overflow = false;
		for (int i = 0; i < w * h && !overflow; ++i)
		{
			const std::uint8_t *p = src + i * 4;
			if (p[3] < 128)
			{
				sheet.idx[i] = 0;
				continue;
			}
			const std::uint16_t c15 = static_cast<std::uint16_t>(RGB15(p[0] >> 3, p[1] >> 3, p[2] >> 3)) & mask;
			unsigned int slot = (c15 * 2654435761u) >> 22;
			for (;;)
			{
				if (key[slot] == 0)
				{
					if (count >= 256)
					{
						overflow = true;
						break;
					}
					key[slot] = static_cast<std::uint16_t>(c15 + 1);
					val[slot] = static_cast<std::uint8_t>(count);
					sheet.pal[count] = c15;
					sheet.idx[i] = static_cast<std::uint8_t>(count++);
					break;
				}
				if (key[slot] == c15 + 1)
				{
					sheet.idx[i] = val[slot];
					break;
				}
				slot = (slot + 1) & 1023u;
			}
		}
		if (!overflow)
		{
			sheet.pal[0] = 0;
			sheet.w = w;
			sheet.h = h;
			return true;
		}
	}
	return popularityPalette(src, w, h, sheet);
}

#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
// Plain DS: the GUI sheet straight from the PNG's scanlines to palette indices.
// paletteImage() above needs the whole decoded image first -- 256 KB for a
// 256x256 sheet, on a heap that has ~40 KB free once the title screen is up
// (log 96583440: "operator new(65536) failed" with that decode alive).
struct RowQuant
{
	Sheet *sheet;
	std::uint16_t mask;
	std::uint16_t *key;
	std::uint8_t *val;
	int count;
	bool overflow;
};

bool quantRow(void *user, int y, const unsigned char *rgba, int w, int h)
{
	RowQuant &q = *static_cast<RowQuant *>(user);
	if (y == 0)
	{
		if (w <= 0 || h <= 0 || w > 512 || h > 512)
			return false;
		// vector::assign would abort (no exceptions on this build) when the block is
		// not there; probe first and decline instead.
		// operator new, not malloc: on this build they are different heaps,
		// and the malloc probe passed right before vector::assign ran out
		// (log 5a24b19a, "operator new(65536) failed" opening a screen).
		void *probe = ::operator new(static_cast<std::size_t>(w) * h, std::nothrow);
		if (probe == nullptr)
			return false;
		::operator delete(probe);
		q.sheet->idx.assign(static_cast<std::size_t>(w) * h, 0);
		q.sheet->w = w;
		q.sheet->h = h;
	}
	std::uint8_t *dst = q.sheet->idx.data() + static_cast<std::size_t>(y) * w;
	for (int x = 0; x < w; ++x)
	{
		const unsigned char *p = rgba + x * 4;
		if (p[3] < 128)
		{
			dst[x] = 0;
			continue;
		}
		const std::uint16_t c15 = static_cast<std::uint16_t>(RGB15(p[0] >> 3, p[1] >> 3, p[2] >> 3)) & q.mask;
		unsigned int slot = (c15 * 2654435761u) >> 22;
		for (;;)
		{
			if (q.key[slot] == 0)
			{
				if (q.count >= 256)
				{
					q.overflow = true;
					return false;
				}
				q.key[slot] = static_cast<std::uint16_t>(c15 + 1);
				q.val[slot] = static_cast<std::uint8_t>(q.count);
				q.sheet->pal[q.count] = c15;
				dst[x] = static_cast<std::uint8_t>(q.count++);
				break;
			}
			if (q.key[slot] == c15 + 1)
			{
				dst[x] = q.val[slot];
				break;
			}
			slot = (slot + 1) & 1023u;
		}
	}
	return true;
}

// True when the sheet fit in 255 colours at one of the three precisions
// paletteImage() tries; false means "use the full-image path".
bool paletteImageRows(Canvas &c, int texId, Sheet &sheet)
{
	// The last masks keep 3/3/2 and 2/3/2 bits: at most 256 and 128 colours, so it fits in nearly every
	// sheet and the 256 KB full-image path below never runs on 4 MB (log de29605b: its
	// operator new(262144) froze the console when the survival inventory opened).
	static const std::uint16_t kMasks[5] = {0x7fff, 0x7bde, 0x739c, 0x639c, 0x6398};
	static std::uint16_t key[1024];
	static std::uint8_t val[1024];
	for (std::uint16_t mask : kMasks)
	{
		std::memset(key, 0, sizeof(key));
		RowQuant q{&sheet, mask, key, val, 1, false};
		if (c.mc->renderEngine->dsiDecodeTextureRowsById(texId, quantRow, &q))
		{
			sheet.pal[0] = 0;
			return true;
		}
		if (!q.overflow)
			return false;
	}
	return false;
}
#endif

// The sheet behind `texId` as the rasteriser samples it: the RGBA copy RenderAPI
// keeps, or a sheet prepareSheet() decoded earlier. Never decodes (see there).
bool sheetView(Canvas &c, int texId, SheetView &view)
{
	DsiTexturePixels pixels;
	if (texId < 0x10000 && dsiGetTexturePixels(texId, &pixels))
	{
		view.tex = pixels;
		view.idx = nullptr;
		view.pal = nullptr;
		view.w = pixels.width;
		view.h = pixels.height;
		return true;
	}
	const unsigned int epoch = RenderEngine::textureEpoch();
	for (Sheet &s : c.sheets)
	{
		if (s.tex == texId && s.epoch == epoch)
		{
			if (s.failed)
				return false;
			s.lastUse = c.clock;
			view.tex = DsiTexturePixels{};
			view.idx = s.idx.data();
			view.pal = s.pal;
			view.w = s.w;
			view.h = s.h;
			return true;
		}
	}
	return false;
}

// Decodes a GUI sheet from the resource pack into a palette image, if nothing
// holds it yet. Called while the screen records its commands, never from the
// rasteriser: the ARM9 stack is the 16 KB DTCM with the SIN_TABLE/Block tables
// at its bottom (~8 KB of real headroom), stb_image's inflate needs ~6 KB of it,
// and End() -> runCommands -> drawTex -> decode sat 1.5 KB deeper than the
// ordinary texture-load path, which is the one depth known to fit.
void prepareSheet(Canvas &c, int texId)
{
	DsiTexturePixels pixels;
	if (texId < 0x10000 && dsiGetTexturePixels(texId, &pixels))
		return;
	const unsigned int epoch = RenderEngine::textureEpoch();
	Sheet *free = nullptr;
	for (Sheet &s : c.sheets)
	{
		if (s.tex == texId && s.epoch == epoch)
		{
			s.lastUse = c.clock;
			return;
		}
		if (free == nullptr || s.lastUse < free->lastUse)
			free = &s;
		else if (s.lastUse == free->lastUse && s.tex < 0)
			free = &s;
	}
	// Static GUI sheets keep no CPU copy once they are in texture VRAM, and only
	// the pixels' palette is kept here.
	free->tex = texId;
	free->epoch = epoch;
	free->lastUse = c.clock;
	free->failed = true;
	std::vector<std::uint8_t>().swap(free->idx);
	if (c.mc == nullptr || c.mc->renderEngine == nullptr)
		return;
#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
	if (paletteImageRows(c, texId, *free))
	{
		free->failed = false;
		MC_LOG_DEBUG("dsi", "bottom canvas: decoded texture %d (%dx%d) by rows\n", texId, free->w, free->h);
		return;
	}
#endif
#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
	// No full-image fallback on plain DS: a sheet the rows path cannot hold stays
	// blank instead of asking a fragmented 4 MB heap for 256 KB (which aborts).
	MC_LOG_WARN("dsi", "bottom canvas: texture %d skipped (rows path failed)\n", texId);
	return;
#endif
#ifdef DSI_CANVAS_TEST
	std::unique_ptr<BufferedImage> image = dsi_canvas_test::decode != nullptr ? dsi_canvas_test::decode(texId) : nullptr;
#else
	std::unique_ptr<BufferedImage> image = c.mc->renderEngine->dsiDecodeTextureById(texId);
#endif
	if (image == nullptr || !paletteImage(*image, *free))
	{
		MC_LOG_WARN("dsi", "bottom canvas: texture %d could not be read\n", texId);
		return;
	}
	free->failed = false;
	MC_LOG_DEBUG("dsi", "bottom canvas: decoded texture %d (%dx%d)\n", texId, free->w, free->h);
}

// --- rasteriser ------------------------------------------------------------

// Where a command lands in pixels, not clipped to the screen (a creative
// inventory's panel starts above it).
Box rawBox(const Canvas &c, const Command &cmd)
{
	int x0, y0, x1, y1;
	if (cmd.type == kItem)
	{
		x0 = px(c, cmd.x);
		y0 = py(c, cmd.y);
		x1 = x0 + clampi(px(c, 16) - px(c, 0), 1, kMaxIcon);
		y1 = y0 + clampi(py(c, 16) - py(c, 0), 1, kMaxIcon);
	}
	else
	{
		x0 = px(c, cmd.x);
		y0 = py(c, cmd.y);
		x1 = px(c, cmd.x + cmd.w);
		y1 = py(c, cmd.y + cmd.h);
		if (x1 <= x0 && cmd.w > 0)
			x1 = x0 + 1;
		if (y1 <= y0 && cmd.h > 0)
			y1 = y0 + 1;
	}
	return Box{x0, y0, x1, y1};
}

Box pixelBox(const Canvas &c, const Command &cmd)
{
	const Box b = rawBox(c, cmd);
	return Box{clampi(b.x0, 0, kW), clampi(b.y0, 0, kH), clampi(b.x1, 0, kW), clampi(b.y1, 0, kH)};
}

// The palette index for `r,g,b` laid over destination pixels at `alpha`:
// computed once per destination index (there are at most 256) and kept in
// `lut` (0 = not yet).
std::uint8_t blendedIndex(Canvas &c, std::uint8_t *lut, std::uint8_t dst, int r, int g, int b, int alpha)
{
	std::uint8_t v = lut[dst];
	if (v != 0)
		return v;
	const std::uint16_t d = c.pal[dst];
	const int dr = (d & 31) << 3, dg = ((d >> 5) & 31) << 3, db = ((d >> 10) & 31) << 3;
	v = paletteIndex(c, rgb8(dr + (r - dr) * alpha / 255, dg + (g - dg) * alpha / 255, db + (b - db) * alpha / 255));
	lut[dst] = v;
	return v;
}

void drawFill(Canvas &c, std::uint8_t (*surface)[kW], const Command &cmd, const Box &clip)
{
	const Box b = rawBox(c, cmd);
	const int x0 = b.x0 > clip.x0 ? b.x0 : clip.x0;
	const int x1 = b.x1 < clip.x1 ? b.x1 : clip.x1;
	const int y0 = b.y0 > clip.y0 ? b.y0 : clip.y0;
	const int y1 = b.y1 < clip.y1 ? b.y1 : clip.y1;
	if (x1 <= x0)
		return;
	const int rows = b.y1 - b.y0;
	std::uint8_t lut[256];
	std::uint32_t lastColour = 0;
	bool haveLut = false;
	for (int y = y0; y < y1; ++y)
	{
		std::uint32_t colour = cmd.c0;
		if (cmd.type == kGradient && rows > 1)
		{
			const int t = ((y - b.y0) * 255) / (rows - 1);
			std::uint32_t out = 0;
			for (int shift = 0; shift < 32; shift += 8)
			{
				const int a = (cmd.c0 >> shift) & 0xff;
				const int d = (cmd.c1 >> shift) & 0xff;
				out |= static_cast<std::uint32_t>(a + (d - a) * t / 255) << shift;
			}
			colour = out;
		}
		const int alpha = static_cast<int>(colour >> 24) & 0xff;
		const int r = (colour >> 16) & 0xff, g = (colour >> 8) & 0xff, bl = colour & 0xff;
		if (alpha >= 255)
		{
			std::memset(&surface[y][x0], paletteIndex(c, rgb8(r, g, bl)), x1 - x0);
			continue;
		}
		if (alpha <= 0)
			continue;
		if (!haveLut || colour != lastColour)
		{
			std::memset(lut, 0, sizeof(lut));
			haveLut = true;
			lastColour = colour;
		}
		std::uint8_t *row = &surface[y][x0];
		for (int x = x0; x < x1; ++x, ++row)
			*row = blendedIndex(c, lut, *row, r, g, bl, alpha);
	}
}

void drawTex(Canvas &c, std::uint8_t (*surface)[kW], const Command &cmd, const Box &clip)
{
	dsiNoteStackDepth("canvas");
	SheetView view;
	if (!sheetView(c, cmd.tex, view))
	{
		c.incomplete = true;
		return;
	}
	const bool glyph = cmd.type == kGlyph;
	// Texture coordinates are in 1/256 of the sheet for the GUI sheets, and the
	// font sheet is a 16x16 grid of glyph cells.
	int srcU, srcV, srcW, srcH, destW, destH;
	if (glyph)
	{
		const int cell = view.w / 16;
		srcU = (cmd.u & 15) * cell;
		srcV = ((cmd.u >> 4) & 15) * cell;
		srcW = srcH = cell;
		destW = destH = 8;
	}
	else
	{
		srcU = cmd.u;
		srcV = cmd.v;
		srcW = cmd.w;
		srcH = cmd.h;
		destW = cmd.w;
		destH = cmd.h;
		if (cmd.c1 != 0) // dsiBottomCanvasTexScaled(): the source size is its own
		{
			srcW = static_cast<int>(cmd.c1 >> 16);
			srcH = static_cast<int>(cmd.c1 & 0xffffu);
		}
	}
	if (destW <= 0 || destH <= 0)
		return;
	Command rect = cmd;
	rect.w = static_cast<std::int16_t>(destW);
	rect.h = static_cast<std::int16_t>(destH);
	const Box b = rawBox(c, rect);
	const int bw = b.x1 - b.x0 > 0 ? b.x1 - b.x0 : 1;
	const int bh = b.y1 - b.y0 > 0 ? b.y1 - b.y0 : 1;
	const int x0 = b.x0 > clip.x0 ? b.x0 : clip.x0;
	const int x1 = b.x1 < clip.x1 ? b.x1 : clip.x1;
	const int y0 = b.y0 > clip.y0 ? b.y0 : clip.y0;
	const int y1 = b.y1 < clip.y1 ? b.y1 : clip.y1;
	if (x1 <= x0 || y1 <= y0)
		return;
	const int tintR = (cmd.c0 >> 16) & 0xff, tintG = (cmd.c0 >> 8) & 0xff, tintB = cmd.c0 & 0xff;
	const int tintA = static_cast<int>(cmd.c0 >> 24) & 0xff;
	const int alpha = glyph ? (tintA == 0 ? 255 : tintA) : 255;

	// Source column of every destination column, worked out once.
	std::int16_t column[kW];
	for (int x = x0; x < x1; ++x)
	{
		int sx = ((2 * (x - b.x0) + 1) * srcW) / (2 * bw);
		sx = (!glyph && (cmd.c0 & 1u) != 0 && cmd.c1 != 0) ? srcU + srcW - 1 - sx : srcU + sx; // c0 bit 0: mirrored
		column[x - x0] = static_cast<std::int16_t>(glyph ? sx : (sx * view.w) >> 8);
	}
	const int maxX = view.w - 1;
	const int maxY = view.h - 1;
	// A sheet palette entry -> canvas palette index (0 = not worked out yet).
	std::uint8_t remap[256];
	std::memset(remap, 0, sizeof(remap));
	std::uint8_t blendLut[256];
	std::memset(blendLut, 0, sizeof(blendLut));
	for (int y = y0; y < y1; ++y)
	{
		const int sy = srcV + ((2 * (y - b.y0) + 1) * srcH) / (2 * bh);
		const int ty = clampi(glyph ? sy : (sy * view.h) >> 8, 0, maxY);
		std::uint8_t *dst = &surface[y][x0];
		if (view.idx != nullptr)
		{
			const std::uint8_t *srcRow = view.idx + static_cast<std::size_t>(ty) * view.w;
			for (int x = x0; x < x1; ++x, ++dst)
			{
				const int tx = clampi(column[x - x0], 0, maxX);
				const std::uint8_t i = srcRow[tx];
				if (i == 0)
					continue;
				std::uint8_t out = remap[i];
				if (out == 0)
				{
					const std::uint16_t c15 = view.pal[i];
					int r = (c15 & 31) << 3, g = ((c15 >> 5) & 31) << 3, bl = ((c15 >> 10) & 31) << 3;
					if (glyph)
					{
						r = r * tintR / 255;
						g = g * tintG / 255;
						bl = bl * tintB / 255;
					}
					out = paletteIndex(c, rgb8(r, g, bl));
					remap[i] = out;
				}
				if (alpha >= 255)
				{
					*dst = out;
				}
				else
				{
					const std::uint16_t d = c.pal[out];
					*dst = blendedIndex(c, blendLut, *dst, (d & 31) << 3, ((d >> 5) & 31) << 3, ((d >> 10) & 31) << 3, alpha);
				}
			}
		}
		else
		{
			for (int x = x0; x < x1; ++x, ++dst)
			{
				const int tx = clampi(column[x - x0], 0, maxX);
				const std::uint16_t p = view.tex.at(static_cast<std::size_t>(ty) * view.w + tx);
				if (!(p & 0x8000u))
					continue;
				int r = ((p & 31) << 3) | ((p & 31) >> 2);
				int g = (((p >> 5) & 31) << 3) | (((p >> 5) & 31) >> 2);
				int bl = (((p >> 10) & 31) << 3) | (((p >> 10) & 31) >> 2);
				if (glyph)
				{
					r = r * tintR / 255;
					g = g * tintG / 255;
					bl = bl * tintB / 255;
				}
				*dst = paletteIndex(c, rgb8(r, g, bl));
			}
		}
	}
}

const std::uint16_t *iconFor(Canvas &c, const Command &cmd, int size, const DsiIconAtlas *terrain,
	const DsiIconAtlas *items)
{
	const unsigned int epoch = RenderEngine::textureEpoch();
	for (IconEntry &e : c.icons)
		if (e.itemId == cmd.itemId && e.damage == cmd.damage && e.size == size && e.epoch == epoch)
			return e.px;
	IconEntry *slot;
	bool grow = static_cast<int>(c.icons.size()) < kIconCacheSize;
	if (grow && c.icons.size() == c.icons.capacity())
	{
		// Grown only when the heap has the block: a doubling to 32 entries
		// (16.9 KB) ran out on the plain DS (log be14837b) and aborted the
		// game. Without it the cache just stops growing.
		std::size_t want = c.icons.empty() ? 8u : c.icons.capacity() * 2u;
		if (want > static_cast<std::size_t>(kIconCacheSize))
			want = static_cast<std::size_t>(kIconCacheSize);
		void *probe = ::operator new(want * sizeof(IconEntry), std::nothrow);
		if (probe != nullptr)
		{
			::operator delete(probe);
			c.icons.reserve(want);
		}
		else
			grow = false;
	}
	if (grow)
	{
		c.icons.emplace_back();
		slot = &c.icons.back();
	}
	else if (!c.icons.empty())
	{
		slot = &c.icons[c.clock % c.icons.size()];
	}
	else
	{
		static IconEntry s_scratch; // no cache at all: built again each time
		slot = &s_scratch;
	}
	slot->itemId = cmd.itemId;
	slot->damage = cmd.damage;
	slot->size = size;
	slot->epoch = epoch;
	dsiBuildItemIcon(slot->px, size, cmd.stack, terrain, items);
	return slot->px;
}

void drawItem(Canvas &c, std::uint8_t (*surface)[kW], const Command &cmd, const Box &clip,
	const DsiIconAtlas *terrain, const DsiIconAtlas *items)
{
	if (cmd.stack == nullptr)
		return;
	const int size = clampi(px(c, 16) - px(c, 0), 1, kMaxIcon);
	const std::uint16_t *icon = iconFor(c, cmd, size, terrain, items);
	const int x0 = px(c, cmd.x), y0 = py(c, cmd.y);
	for (int y = 0; y < size; ++y)
	{
		const int dy = y0 + y;
		if (dy < clip.y0 || dy >= clip.y1)
			continue;
		for (int x = 0; x < size; ++x)
		{
			const int dx = x0 + x;
			if (dx < clip.x0 || dx >= clip.x1)
				continue;
			const std::uint16_t v = icon[y * size + x];
			if (!(v & 0x8000))
				continue;
			// 4 bits per channel, so a screen of different icons shares colours.
			const std::uint16_t r4 = (v & 31) & 0x1e, g4 = ((v >> 5) & 31) & 0x1e, b4 = ((v >> 10) & 31) & 0x1e;
			surface[dy][dx] = paletteIndex(c, static_cast<std::uint16_t>(r4 | (r4 >> 4) | ((g4 | (g4 >> 4)) << 5) |
				((b4 | (b4 >> 4)) << 10)));
		}
	}
}

void runCommands(Canvas &c, std::uint8_t (*surface)[kW], int layer, const Box &clip)
{
	const Atlases &atlases = c.atlases;
	for (const Command &cmd : c.cmds)
	{
		if (cmd.layer != layer)
			continue;
		const Box b = pixelBox(c, cmd);
		if (b.x1 <= clip.x0 || b.x0 >= clip.x1 || b.y1 <= clip.y0 || b.y0 >= clip.y1)
			continue;
		switch (cmd.type)
		{
		case kFill:
		case kGradient:
			drawFill(c, surface, cmd, clip);
			break;
		case kTex:
		case kGlyph:
			drawTex(c, surface, cmd, clip);
			break;
		case kItem:
			drawItem(c, surface, cmd, clip, atlases.haveTerrain ? &atlases.terrain : nullptr,
				atlases.haveItems ? &atlases.items : nullptr);
			break;
		}
	}
}

// --- hardware --------------------------------------------------------------

volatile std::uint16_t *bitmapVram()
{
#ifdef DSI_CANVAS_TEST
	return dsi_canvas_test::vram;
#else
	return reinterpret_cast<volatile std::uint16_t *>(0x06200000);
#endif
}

void uploadPalette(Canvas &c)
{
	if (!c.palDirty)
		return;
#ifdef DSI_CANVAS_TEST
	std::uint16_t *dstPalette = dsi_canvas_test::palette;
#else
	std::uint16_t *dstPalette = BG_PALETTE_SUB;
#endif
	for (int i = 0; i < 256; ++i)
		dstPalette[i] = i < c.palCount ? c.pal[i] : 0;
	dstPalette[0] = kBackdrop;
	c.palDirty = false;
}

void uploadRect(Canvas &c, const Box &box)
{
	if (box.empty())
		return;
	const int x0 = box.x0 & ~1;
	const int x1 = (box.x1 + 1) & ~1;
	volatile std::uint16_t *vram = bitmapVram();
	for (int y = box.y0; y < box.y1; ++y)
	{
		const std::uint8_t *row = c.display[y];
		volatile std::uint16_t *dst = vram + (y * kW + x0) / 2;
		for (int x = x0; x < x1; x += 2)
			*dst++ = static_cast<std::uint16_t>(row[x] | (row[x + 1] << 8));
	}
}

void enterHardware(Canvas &c)
{
	if (c.hardwareOn)
		return;
#ifdef DSI_CANVAS_TEST
	c.hardwareOn = true;
	return;
#endif
	// Banks H (32 KB) and I (16 KB) are the sub engine's background memory
	// (DsiEarlyVideo.cpp leaves them free): 48 KB is exactly 256x192 bytes.
	vramSetBankH(VRAM_H_SUB_BG);
	vramSetBankI(VRAM_I_SUB_BG_0x06208000);
	REG_BG2CNT_SUB = BG_BMP8_256x256 | BG_BMP_BASE(0) | BG_PRIORITY(0);
	REG_BG2PA_SUB = 256;
	REG_BG2PB_SUB = 0;
	REG_BG2PC_SUB = 0;
	REG_BG2PD_SUB = 256;
	REG_BG2X_SUB = 0;
	REG_BG2Y_SUB = 0;
	c.hardwareOn = true;
}

void showHardware(Canvas &c)
{
	if (c.shown)
		return;
#ifndef DSI_CANVAS_TEST
	videoSetModeSub(MODE_5_2D | DISPLAY_BG2_ACTIVE);
#endif
	c.shown = true;
}

void release()
{
	if (g_c == nullptr)
		return;
#ifndef DSI_CANVAS_TEST
	if (g_c->shown)
		videoSetModeSub(MODE_0_2D);
#endif
#if !defined(DSI_NTR_BUILD)
	// DSi: kept, hidden. Freed, every screen opened decoded its textures
	// again (128x128 font, 256x256 sheets): the 1-2 s frames of log 5c9b2e0b
	// came with each inventory or chat opened. It is repainted whole when it
	// comes back (the hotbar uses its VRAM meanwhile).
	g_c->parked = true;
	g_c->shown = false;
	g_c->hardwareOn = false;
	g_c->lastHash[0] = 0;
	g_c->lastHash[1] = 1;
	g_c->forceBase = true;
	g_c->palDirty = true;
	dsiBottomHotbarReset();
	return;
#endif
	delete g_c;
	g_c = nullptr;
#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
	dsiVramPixelCacheSetLarge(false);
#endif
	// The hotbar's tiles lived in the memory the bitmap just overwrote.
	dsiBottomHotbarReset();
	MC_LOG_INFO("dsi", "bottom canvas: released stackLow=0x%08lx\n", dsiGetStackLowWater());
	// No commit here: an fsync is 20-350 ms, and this is every inventory close.
}

Box commandOverlayBox(const Canvas &c)
{
	Box box = {0, 0, 0, 0};
	for (const Command &cmd : c.cmds)
		if (cmd.layer == 1)
			box = unionBox(box, pixelBox(c, cmd));
	return box;
}

// Everything that may decode or upload a texture happens here, while the screen
// records (see prepareSheet), so the rasteriser itself never goes deep.
void ensureSheet(Canvas &c, int texId)
{
	const unsigned int epoch = RenderEngine::textureEpoch();
	if (c.preparedTex == texId && c.preparedEpoch == epoch)
		return;
	prepareSheet(c, texId);
	c.preparedTex = texId;
	c.preparedEpoch = epoch;
}

void ensureAtlases(Canvas &c)
{
	Atlases &atlases = c.atlases;
	if (atlases.loaded)
		return;
#ifdef DSI_CANVAS_TEST
	atlases.haveTerrain = dsi_canvas_test::atlas != nullptr && dsi_canvas_test::atlas(0, atlases.terrain);
	atlases.haveItems = dsi_canvas_test::atlas != nullptr && dsi_canvas_test::atlas(1, atlases.items);
#else
	static CachedTextureId cachedTerrain;
	static CachedTextureId cachedItems;
	atlases.haveTerrain = dsiLoadIconAtlas(c.mc->renderEngine, cachedTerrain, "/terrain.png", atlases.terrain);
	atlases.haveItems = dsiLoadIconAtlas(c.mc->renderEngine, cachedItems, "/gui/items.png", atlases.items);
#endif
	atlases.loaded = true;
	if (!atlases.haveTerrain || !atlases.haveItems)
		c.incomplete = true;
}

void record(const Command &cmd)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active || static_cast<int>(c->cmds.size()) >= kMaxCommands)
		return;
	Command stored = cmd;
	stored.layer = static_cast<std::uint8_t>(c->layer);
	stored.x = static_cast<std::int16_t>(stored.x + c->originX);
	stored.y = static_cast<std::int16_t>(stored.y + c->originY);
	c->cmds.push_back(stored);
	std::uint32_t &h = c->hash[c->layer];
	h = mixWord(h, (static_cast<std::uint32_t>(stored.type) << 8) | stored.layer);
	h = mixWord(h, (static_cast<std::uint32_t>(static_cast<std::uint16_t>(stored.x)) << 16) |
		static_cast<std::uint16_t>(stored.y));
	h = mixWord(h, (static_cast<std::uint32_t>(static_cast<std::uint16_t>(stored.w)) << 16) |
		static_cast<std::uint16_t>(stored.h));
	h = mixWord(h, (static_cast<std::uint32_t>(static_cast<std::uint16_t>(stored.u)) << 16) |
		static_cast<std::uint16_t>(stored.v));
	h = mixWord(h, static_cast<std::uint32_t>(stored.tex));
	h = mixWord(h, stored.c0);
	h = mixWord(h, stored.c1);
	h = mixWord(h, static_cast<std::uint32_t>(stored.itemId));
	h = mixWord(h, (static_cast<std::uint32_t>(static_cast<std::uint16_t>(stored.damage)) << 16) |
		static_cast<std::uint16_t>(stored.count));
}

Command blank(CommandType type)
{
	Command c;
	std::memset(&c, 0, sizeof(c));
	c.type = type;
	return c;
}

// A full-screen dim (drawDefaultBackground): the bitmap is its own backdrop.
bool coversScreen(const Canvas &c, int x1, int y1, int x2, int y2)
{
	return x1 <= 0 && y1 <= 0 && x2 >= c.guiW && y2 >= c.guiH;
}
} // namespace

bool dsiBottomCanvasBegin(Minecraft *mc, int guiWidth, int guiHeight)
{
	if (mc == nullptr || mc->renderEngine == nullptr || guiWidth <= 0 || guiHeight <= 0)
		return false;
	if (g_c == nullptr)
	{
		g_c = new (std::nothrow) Canvas();
		if (g_c == nullptr)
		{
			MC_LOG_WARN("dsi", "bottom canvas: out of memory\n");
			return false;
		}
#if defined(DSI_NTR_BUILD)
		g_c->cmds.reserve(192); // 40 bytes a command; grows if a screen needs more
#else
		g_c->cmds.reserve(768);
#endif
		resetPalette(*g_c);
#if defined(DSI_NTR_BUILD) && !defined(DSI_CANVAS_TEST)
		// Room for every icon a container shows, read from VRAM once.
		dsiVramPixelCacheSetLarge(true);
#endif
		MC_LOG_DEBUG("dsi", "bottom canvas: on (%dx%d gui)\n", guiWidth, guiHeight);
		// No commit (fsync, 20-350 ms) on every inventory open: errors commit.
	}
	Canvas &c = *g_c;
	c.parked = false;
	c.mc = mc;
	c.active = true;
	c.idleFrames = 0;
	c.layer = 0;
	c.originX = 0;
	c.originY = 0;
	c.cmds.clear();
	c.hash[0] = 2166136261u ^ static_cast<std::uint32_t>(guiWidth * 1000 + guiHeight) ^ RenderEngine::textureEpoch();
	c.hash[1] = 2166136261u;
	c.guiW = guiWidth;
	c.guiH = guiHeight;
	c.scaleX = static_cast<std::int32_t>((static_cast<std::int64_t>(kW) << 16) / guiWidth);
	c.scaleY = static_cast<std::int32_t>((static_cast<std::int64_t>(kH) << 16) / guiHeight);
	c.incomplete = false;
	c.atlases = Atlases();
#ifndef DSI_CANVAS_TEST
	RenderEngine::dsiCanvasResetBound();
#endif
	++c.clock;
	return true;
}

bool dsiBottomCanvasActive()
{
	return g_c != nullptr && g_c->active;
}

bool dsiBottomCanvasOwnsDisplay()
{
	return g_c != nullptr && !g_c->parked;
}

void dsiBottomCanvasLayer(int layer)
{
	if (g_c != nullptr)
		g_c->layer = layer != 0 ? 1 : 0;
}

void dsiBottomCanvasSetOrigin(int x, int y)
{
	if (g_c != nullptr)
	{
		g_c->originX = x;
		g_c->originY = y;
	}
}

void dsiBottomCanvasFill(int x1, int y1, int x2, int y2, unsigned int argb)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active)
		return;
	if (x2 < x1)
		std::swap(x1, x2);
	if (y2 < y1)
		std::swap(y1, y2);
	if (coversScreen(*c, x1, y1, x2, y2) && (argb >> 24) < 255)
		return;
	Command cmd = blank(kFill);
	cmd.x = static_cast<std::int16_t>(x1);
	cmd.y = static_cast<std::int16_t>(y1);
	cmd.w = static_cast<std::int16_t>(x2 - x1);
	cmd.h = static_cast<std::int16_t>(y2 - y1);
	cmd.c0 = argb;
	record(cmd);
}

void dsiBottomCanvasGradient(int x1, int y1, int x2, int y2, unsigned int argbTop, unsigned int argbBottom)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active)
		return;
	if (x2 < x1)
		std::swap(x1, x2);
	if (y2 < y1)
		std::swap(y1, y2);
	if (coversScreen(*c, x1, y1, x2, y2) && ((argbTop >> 24) < 255 || (argbBottom >> 24) < 255))
		return;
	Command cmd = blank(kGradient);
	cmd.x = static_cast<std::int16_t>(x1);
	cmd.y = static_cast<std::int16_t>(y1);
	cmd.w = static_cast<std::int16_t>(x2 - x1);
	cmd.h = static_cast<std::int16_t>(y2 - y1);
	cmd.c0 = argbTop;
	cmd.c1 = argbBottom;
	record(cmd);
}

void dsiBottomCanvasTexRect(int x, int y, int u, int v, int w, int h)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active || w <= 0 || h <= 0)
		return;
#ifdef DSI_CANVAS_TEST
	const int tex = dsi_canvas_test::bound;
#else
	// A sheet that was never uploaded (RenderEngine::kDsiCanvasSheetBase) or the
	// texture the 3D engine has bound.
	const int sheet = RenderEngine::dsiCanvasBoundSheet();
	const int tex = sheet > 0 ? sheet : dsiGetBoundTexture();
#endif
	if (tex <= 0)
		return;
	ensureSheet(*c, tex);
	Command cmd = blank(kTex);
	cmd.x = static_cast<std::int16_t>(x);
	cmd.y = static_cast<std::int16_t>(y);
	cmd.w = static_cast<std::int16_t>(w);
	cmd.h = static_cast<std::int16_t>(h);
	cmd.u = static_cast<std::int16_t>(u);
	cmd.v = static_cast<std::int16_t>(v);
	cmd.tex = tex;
	cmd.c0 = 0xffffffffu;
	record(cmd);
}

void dsiBottomCanvasTexScaled(int texId, int x, int y, int w, int h, int u, int v, int srcW, int srcH, bool mirror)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active || w <= 0 || h <= 0 || srcW <= 0 || srcH <= 0 || texId <= 0)
		return;
	ensureSheet(*c, texId);
	Command cmd = blank(kTex);
	cmd.x = static_cast<std::int16_t>(x);
	cmd.y = static_cast<std::int16_t>(y);
	cmd.w = static_cast<std::int16_t>(w);
	cmd.h = static_cast<std::int16_t>(h);
	cmd.u = static_cast<std::int16_t>(u);
	cmd.v = static_cast<std::int16_t>(v);
	cmd.tex = texId;
	cmd.c0 = mirror ? 1u : 0u;
	cmd.c1 = (static_cast<std::uint32_t>(srcW) << 16) | static_cast<std::uint32_t>(srcH);
	record(cmd);
}

void dsiBottomCanvasTexScaledBound(int x, int y, int w, int h, int u, int v, int srcW, int srcH)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active)
		return;
#ifdef DSI_CANVAS_TEST
	const int tex = dsi_canvas_test::bound;
#else
	const int sheet = RenderEngine::dsiCanvasBoundSheet();
	const int tex = sheet > 0 ? sheet : dsiGetBoundTexture();
#endif
	dsiBottomCanvasTexScaled(tex, x, y, w, h, u, v, srcW, srcH, false);
}

void dsiBottomCanvasGlyph(int textureId, int glyph, int x, int y, unsigned int argb)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active || textureId <= 0)
		return;
	ensureSheet(*c, textureId);
	Command cmd = blank(kGlyph);
	cmd.x = static_cast<std::int16_t>(x);
	cmd.y = static_cast<std::int16_t>(y);
	cmd.w = 8;
	cmd.h = 8;
	cmd.u = static_cast<std::int16_t>(glyph);
	cmd.tex = textureId;
	cmd.c0 = argb;
	record(cmd);
}

void dsiBottomCanvasItem(ItemStack *stack, int x, int y)
{
	Canvas *c = g_c;
	if (c == nullptr || !c->active || stack == nullptr || !ItemStack::isValidItemID(stack->itemID))
		return;
	ensureAtlases(*c);
	Command cmd = blank(kItem);
	cmd.x = static_cast<std::int16_t>(x);
	cmd.y = static_cast<std::int16_t>(y);
	cmd.w = 16;
	cmd.h = 16;
	cmd.itemId = stack->itemID;
	cmd.damage = static_cast<std::int16_t>(stack->getItemDamage());
	cmd.count = static_cast<std::int16_t>(stack->stackSize);
	cmd.stack = stack;
	record(cmd);
}

void dsiBottomCanvasEnd()
{
	Canvas *cp = g_c;
	if (cp == nullptr || !cp->active)
		return;
	Canvas &c = *cp;
	c.active = false;

	if (c.retryCountdown > 0 && --c.retryCountdown == 0)
		c.forceBase = true;
	const bool baseChanged = c.forceBase || !c.shown || c.hash[0] != c.lastHash[0];
	const bool overlayChanged = c.hash[1] != c.lastHash[1];
	if (!baseChanged && !overlayChanged)
		return;

	enterHardware(c);
	const Box screen = {0, 0, kW, kH};
	const Box overlayBox = commandOverlayBox(c);
	Box dirty;
	if (baseChanged)
	{
#ifdef DSI_CANVAS_TEST
		++dsi_canvas_test::basePasses;
#endif
		resetPalette(c);
		std::memset(c.base, 1, sizeof(c.base)); // index 1 is added below as the backdrop
		c.palCount = 1;
		c.pal[c.palCount++] = kBackdrop;
		idxSet(c, kBackdrop, 1);
		c.forceBase = false;
		runCommands(c, c.base, 0, screen);
		c.baseCount = c.palCount;
		c.inOverlay = true;
#if !DSI_CANVAS_ONE_BITMAP
		std::memcpy(c.display, c.base, sizeof(c.base));
#endif
		runCommands(c, c.display, 1, screen);
		c.inOverlay = false;
		dirty = screen;
		c.lastHash[0] = c.hash[0];
		if (c.incomplete)
			c.retryCountdown = 20;
	}
	else
	{
#ifdef DSI_CANVAS_TEST
		++dsi_canvas_test::overlayPasses;
#endif
		dirty = unionBox(c.lastOverlay, overlayBox);
		dirty.x0 = clampi(dirty.x0, 0, kW);
		dirty.x1 = clampi(dirty.x1, 0, kW);
		dirty.y0 = clampi(dirty.y0, 0, kH);
		dirty.y1 = clampi(dirty.y1, 0, kH);
#if DSI_CANVAS_ONE_BITMAP
		// The base under the old and new overlay, drawn again: the backdrop,
		// then the base commands clipped to the box. Their colours are all in
		// the palette map already (the full base pass put them there), so the
		// same indices come out.
		resetOverlayPalette(c);
		if (!dirty.empty())
		{
			for (int y = dirty.y0; y < dirty.y1; ++y)
				std::memset(&c.base[y][dirty.x0], 1, dirty.x1 - dirty.x0);
			runCommands(c, c.base, 0, dirty);
		}
#else
		for (int y = dirty.y0; y < dirty.y1; ++y)
			std::memcpy(&c.display[y][dirty.x0], &c.base[y][dirty.x0], dirty.x1 - dirty.x0);
		resetOverlayPalette(c);
#endif
		c.inOverlay = true;
		runCommands(c, c.display, 1, dirty);
		c.inOverlay = false;
	}
	c.lastHash[1] = c.hash[1];
	c.lastOverlay = overlayBox;
	// Icons built while an atlas was missing are empty; do not keep them.
	if (c.incomplete)
		c.icons.clear();
	uploadPalette(c);
	uploadRect(c, dirty);
	showHardware(c);
}

void dsiBottomCanvasAfterSwap()
{
	if (g_c == nullptr)
		return;
	if (!g_c->active && !g_c->parked && ++g_c->idleFrames > 3)
		release();
}

#endif // DSI_BOTTOM_SCREEN_INVENTORY
#endif // DSI_PLATFORM
