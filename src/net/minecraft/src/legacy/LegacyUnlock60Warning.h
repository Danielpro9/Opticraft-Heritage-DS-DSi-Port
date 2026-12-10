#pragma once

#include "LegacyOptionsScreen.h"

// The notice Video Settings shows before 60 FPS is switched on (DSi/DS):
// what it costs (chunks load much more slowly than at 30 FPS) and why it is
// not recommended. Accept turns it on; Cancel leaves it off. Switching it off
// asks nothing.
class LegacyUnlock60Warning : public LegacyOptionsScreen
{
public:
    LegacyUnlock60Warning(GuiScreen *parent, GameSettings *settings,
        LegacyOptionsBackgroundMode backgroundMode = LegacyOptionsBackgroundMode::Panorama);

    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

protected:
    void actionPerformed(GuiButton *button) override;

private:
    bool spanish() const;
};
