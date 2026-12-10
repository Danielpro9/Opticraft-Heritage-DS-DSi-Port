#pragma once
#ifdef DSI_PLATFORM

#include <cstdint>
#include "dsi/DsiEarlyInit.h"

class ItemStack;
class RenderEngine;
class CachedTextureId;

// Item icons drawn in software for the bottom-screen UI (the hotbar and the
// container canvas): a flat sprite for items, an isometric cube for blocks,
// sampled from the RGBA copies RenderAPI_DSI.cpp keeps of terrain.png and
// gui/items.png. Shared so both draw the same icons.

struct DsiIconAtlas
{
	DsiTexturePixels pixels; // ARGB1555 or palette (see DsiEarlyInit.h)
	int width = 0;
	int height = 0;
	int tile = 0; // texels per tile (width / 16)
};

// The atlas behind `path`, if it is uploaded and still has its RGBA copy.
bool dsiLoadIconAtlas(RenderEngine *engine, CachedTextureId &cached, const char *path, DsiIconAtlas &out);

// Fills out[size * size] with 15-bit colours, bit 15 set = opaque, for
// `stack` (an empty icon for null/invalid stacks). Either atlas may be null.
void dsiBuildItemIcon(std::uint16_t *out, int size, ItemStack *stack, const DsiIconAtlas *terrain,
	const DsiIconAtlas *items);

#endif // DSI_PLATFORM
