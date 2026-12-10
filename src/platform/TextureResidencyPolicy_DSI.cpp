#include "platform/TextureResidencyPolicy.h"

#ifdef DSI_PLATFORM

#include "dsi/DsiEarlyInit.h"

namespace TextureResidencyPolicy
{
// RenderAPI_DSI.cpp's DsiTexture keeps an RGBA8 CPU mirror of every texture,
// because glTexImageNtr2D() has no partial-upload path and a sub-image write
// needs the full previous image to patch (see the struct comment there).
// Only a texture that can receive sub-image writes needs it -- the dynamic
// ones (terrain/items atlases, anything a custom animation targets), and the
// bottom-screen hotbar reads those two back. A static one (fonts, gui sheets,
// mob skins, particles: 256KB for a 256x256 sheet) is dropped right after its
// upload; log e68b7599 had ~5.8MB in use with those mirrors resident.
void afterNamedTextureUpload(int texture, bool dynamicTexture)
{
	if (!dynamicTexture)
		dsiReleaseTextureCpuCopy(texture);
}
}

#endif // DSI_PLATFORM
