// See DsiBottomIcons.h.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomIcons.h"

#include <nds.h>

#include <cstring>

#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/Item.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/RenderEngine.h"

namespace
{
constexpr int kMaxIcon = 24;

// Isometric cube layout, computed once per icon size: which face covers each
// icon pixel and where in that face (0-255 across each axis). Corners (for a
// 24 pixel icon): top T, left L, right R, centre C; the side faces hang
// kCubeSide pixels below. Other sizes scale all of these.
struct CubeTexel
{
	std::int8_t face = -1; // 0 top, 1 left, 2 right
	std::uint8_t s = 0;
	std::uint8_t t = 0;
};
CubeTexel g_cube[kMaxIcon][kMaxIcon];
int g_cubeSize = 0;

void buildCubeMap(int size)
{
	const float k = static_cast<float>(size) / 24.0f;
	const float Tx = 12.0f * k, Ty = 0.5f * k;
	const float Lx = 1.0f * k, Ly = 6.0f * k;
	const float Rx = 23.0f * k, Ry = 6.0f * k;
	const float Cx = 12.0f * k, Cy = 11.5f * k;
	const float kCubeSide = 12.0f * k;
	for (int y = 0; y < kMaxIcon; ++y)
		for (int x = 0; x < kMaxIcon; ++x)
			g_cube[y][x] = CubeTexel();
	for (int y = 0; y < size; ++y)
	{
		for (int x = 0; x < size; ++x)
		{
			const float px = x + 0.5f, py = y + 0.5f;
			CubeTexel &out = g_cube[y][x];
			// Top: p = L + s*(T-L) + t*(C-L).
			const float ax = Tx - Lx, ay = Ty - Ly, bx = Cx - Lx, by = Cy - Ly;
			const float det = ax * by - ay * bx;
			const float dx = px - Lx, dy = py - Ly;
			float s = (dx * by - dy * bx) / det;
			float t = (ax * dy - ay * dx) / det;
			if (s >= 0.0f && s < 1.0f && t >= 0.0f && t < 1.0f)
			{
				out.face = 0;
				out.s = static_cast<std::uint8_t>(s * 256.0f);
				out.t = static_cast<std::uint8_t>((1.0f - t) * 255.0f);
				continue;
			}
			// Left: p = L + s*(C-L) + t*(0, side). Right: p = C + s*(R-C) + t*(0, side).
			const bool left = px < Cx;
			const float ox = left ? Lx : Cx, oy = left ? Ly : Cy;
			const float ex = left ? Cx : Rx, ey = left ? Cy : Ry;
			s = (px - ox) / (ex - ox);
			t = (py - (oy + s * (ey - oy))) / kCubeSide;
			if (s >= 0.0f && s < 1.0f && t >= 0.0f && t < 1.0f)
			{
				out.face = left ? 1 : 2;
				out.s = static_cast<std::uint8_t>(s * 256.0f);
				out.t = static_cast<std::uint8_t>(t * 256.0f);
			}
		}
	}
	g_cubeSize = size;
}

// Tile texel at (s, t) in 0-255, tinted and shaded (shade 0-256), as an
// opaque 15-bit colour, or 0 if transparent.
std::uint16_t sampleTile(const DsiIconAtlas &atlas, int index, int s, int t, int tint, int shade)
{
	const int tx = (s * atlas.tile) >> 8;
	const int ty = (t * atlas.tile) >> 8;
	const int px = (index & 15) * atlas.tile + tx;
	const int py = ((index >> 4) & 15) * atlas.tile + ty;
	const std::uint16_t p = atlas.pixels.at(static_cast<std::size_t>(py) * atlas.width + px);
	if (!(p & 0x8000u))
		return 0;
	const int r = ((((p & 31) << 3) | ((p & 31) >> 2)) * ((tint >> 16) & 0xff) / 255 * shade) >> 8;
	const int g = (((((p >> 5) & 31) << 3) | (((p >> 5) & 31) >> 2)) * ((tint >> 8) & 0xff) / 255 * shade) >> 8;
	const int b = (((((p >> 10) & 31) << 3) | (((p >> 10) & 31) >> 2)) * (tint & 0xff) / 255 * shade) >> 8;
	return static_cast<std::uint16_t>(0x8000 | RGB15(r >> 3, g >> 3, b >> 3));
}

void flatIcon(std::uint16_t *icon, int size, const DsiIconAtlas &atlas, int index, int tint)
{
	for (int y = 0; y < size; ++y)
		for (int x = 0; x < size; ++x)
		{
			const std::uint16_t c = sampleTile(atlas, index, (x * 256 + 128) / size, (y * 256 + 128) / size, tint, 256);
			if (c != 0)
				icon[y * size + x] = c;
		}
}

// Full cube the way the inventory shows blocks: top, then the two sides with
// the inventory's lighting (left lighter than right).
void cubeIcon(std::uint16_t *icon, int size, const DsiIconAtlas &atlas, Block *block, int meta)
{
	if (g_cubeSize != size)
		buildCubeMap(size);
	const int tint = block->getRenderColor(meta) & 0xffffff;
	const int sideTint = block->blockID == Block::grass->blockID ? 0xffffff : tint;
	const int tex[3] = {
		block->getBlockTextureFromSideAndMetadata(1, meta),
		block->getBlockTextureFromSideAndMetadata(2, meta),
		block->getBlockTextureFromSideAndMetadata(5, meta),
	};
	const int faceTint[3] = {tint, sideTint, sideTint};
	const int faceShade[3] = {256, 205, 154};
	for (int y = 0; y < size; ++y)
		for (int x = 0; x < size; ++x)
		{
			const CubeTexel &c = g_cube[y][x];
			if (c.face < 0)
				continue;
			icon[y * size + x] = sampleTile(atlas, tex[c.face], c.s, c.t, faceTint[c.face], faceShade[c.face]);
		}
}
} // namespace

bool dsiLoadIconAtlas(RenderEngine *engine, CachedTextureId &cached, const char *path, DsiIconAtlas &out)
{
	const int id = static_cast<int>(cached.get(engine, path));
	if (id <= 0 || !dsiGetTexturePixels(id, &out.pixels))
		return false;
	out.width = out.pixels.width;
	out.height = out.pixels.height;
	out.tile = out.width / 16;
	return out.tile > 0 && out.height / 16 == out.tile;
}

void dsiBuildItemIcon(std::uint16_t *icon, int size, ItemStack *stack, const DsiIconAtlas *terrain,
	const DsiIconAtlas *items)
{
	if (size <= 0 || size > kMaxIcon)
		return;
	std::memset(icon, 0, sizeof(std::uint16_t) * size * size);
	if (stack == nullptr || !ItemStack::isValidItemID(stack->itemID))
		return;
	const int id = stack->itemID;
	const int damage = stack->getItemDamage();
	Item *item = Item::itemsList[id];
	if (item == nullptr)
		return;

	if (id < 256 && Block::blocksList[id] != nullptr && RenderBlocks::renderItemIn3d(Block::blocksList[id]->getRenderType()))
	{
		if (terrain != nullptr)
			cubeIcon(icon, size, *terrain, Block::blocksList[id], damage);
	}
	else if (item->func_46058_c())
	{
		if (items != nullptr)
			for (int pass = 0; pass <= 1; ++pass)
				flatIcon(icon, size, *items, item->func_46057_a(damage, pass), item->getColorFromDamage(damage, pass));
	}
	else
	{
		const DsiIconAtlas *atlas = id < 256 ? terrain : items;
		if (atlas != nullptr)
			flatIcon(icon, size, *atlas, stack->getIconIndex(), item->getColorFromDamage(damage, 0));
	}
}

#endif // DSI_PLATFORM
