#pragma once

#include "TextureFX.h"

// net.minecraft.src.TexturePortalFX
class TexturePortalFX : public TextureFX
{
public:
	TexturePortalFX();

	void onTick() override;
	bool isAnimationEnabled() const override;

private:
	int_t portalTickCounter;
	// R, G, B per texel: alpha always equals blue (both f * 100 + 155), so
	// the frames take 24 KB instead of 32 KB.
	byte_t portalTextureData[32][768];
};
