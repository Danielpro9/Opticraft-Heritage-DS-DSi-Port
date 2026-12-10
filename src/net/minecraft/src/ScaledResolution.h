#pragma once

#include "java/Type.h"

class GameSettings;

// net.minecraft.src.ScaledResolution
class ScaledResolution
{
public:
	ScaledResolution(GameSettings *gamesettings, int_t i, int_t j);

	// DSi: a screen taller than the 192-pixel display (the double chest is
	// 222) asks for a smaller GUI while it is open: every ScaledResolution
	// built meanwhile gets a canvas 1/zoom times bigger (0.8 -> 320x240) that
	// the ortho projection and the pointer mapping both scale back onto the
	// 256x192 screen, so nothing else has to know. 1.0 = normal. Reset by the
	// screen that set it when it closes.
	static void setGuiZoom(double zoom);

	int_t getScaledWidth() const;
	int_t getScaledHeight() const;
	double getScaleFactorExact() const;

private:
	int_t scaledWidth;
	int_t scaledHeight;

public:
	double field_25121_a;
	double field_25120_b;
	int_t scaleFactor;

private:
	double exactScaleFactor;
};
