#pragma once

#include "LegacyOptionsScreen.h"

class GuiButton;

// The texture pack list in the legacy menu style (LegacyLanguageOptions'
// layout): "Default" and every folder or .zip in <game folder>/texturepacks.
// Choosing one applies it at once.
class LegacyTexturePackOptions : public LegacyOptionsScreen
{
public:
    LegacyTexturePackOptions(GuiScreen *parent, GameSettings *settings,
        LegacyOptionsBackgroundMode backgroundMode = LegacyOptionsBackgroundMode::Panorama);

    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

protected:
    void actionPerformed(GuiButton *button) override;

private:
    void rebuildButtons();
    int_t pageCount() const;

    int_t currentPage;
    int_t visibleRows;
};
