#include "GuiParticle.h"
#include "Particle.h"
#include "RenderEngine.h"
#include "Minecraft.h"
#include "platform/RenderAPI.h"
#include "Tessellator.h"
#include "platform/PlatformConfig.h"
#if PLATFORM_DSI
#include "dsi/minecraft/DsiBottomCanvas.h"
#endif

GuiParticle::GuiParticle(Minecraft *minecraft)
	: mc(minecraft)
{
}

void GuiParticle::updateParticles()
{
	for (int_t i = 0; i < (int_t)particles.size(); i++)
	{
		Particle *p = particles[i];
		p->updateParticle();
		p->renderIntoGui(this);
		if (p->isDead)
		{
			particles.erase(particles.begin() + i);
			i--;
		}
	}
}

void GuiParticle::updateAndRender(float_t partialTick)
{
	updateParticles();
	renderParticles(partialTick);
}

void GuiParticle::renderParticles(float_t partialTick)
{
	static CachedTextureId cachedParticlesTextureId;
#if PLATFORM_DSI
	// The only sprite ever drawn from particles.png is the 8x8 at (40,0), but
	// the sheet is 256x256 = 64 KB of texture VRAM. Load just that tile
	// (8x8, 64 bytes) -- unless the bottom canvas is drawing it, which works
	// from the whole sheet's RGBA copy instead.
	const bool dsiTinySprite = !dsiBottomCanvasActive();
	if (dsiTinySprite)
		mc->renderEngine->bindTexture(cachedParticlesTextureId.get(mc->renderEngine, "%crop=40,0,8,8%/gui/particles.png"));
	else
#endif
	mc->renderEngine->bindTexture(cachedParticlesTextureId.get(mc->renderEngine, "/gui/particles.png"));
	for (int_t i = 0; i < (int_t)particles.size(); i++)
	{
		Particle *p = particles[i];
		int_t x = (int_t)((p->prevPosX + (p->posX - p->prevPosX) * partialTick) - 4.0f);
		int_t y = (int_t)((p->prevPosY + (p->posY - p->prevPosY) * partialTick) - 4.0f);
		float_t alpha  = p->prevAlpha + (p->alpha - p->prevAlpha) * partialTick;
		float_t red    = p->prevRed + (p->red - p->prevRed) * partialTick;
		float_t green  = p->prevGreen + (p->green - p->prevGreen) * partialTick;
		float_t blue   = p->prevBlue + (p->blue - p->prevBlue) * partialTick;
		renderColor4f(red, green, blue, alpha);
#if PLATFORM_DSI
		if (dsiTinySprite)
		{
			Tessellator *tess = &Tessellator::instance;
			tess->startDrawingQuads();
			tess->addVertexWithUV(x + 0, y + 8, zLevel, 0.0f, 1.0f);
			tess->addVertexWithUV(x + 8, y + 8, zLevel, 1.0f, 1.0f);
			tess->addVertexWithUV(x + 8, y + 0, zLevel, 1.0f, 0.0f);
			tess->addVertexWithUV(x + 0, y + 0, zLevel, 0.0f, 0.0f);
			tess->draw();
			continue;
		}
#endif
		drawTexturedModalRect(x, y, 40, 0, 8, 8);
	}
}
