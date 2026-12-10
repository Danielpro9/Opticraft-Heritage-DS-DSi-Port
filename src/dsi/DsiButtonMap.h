#pragma once

// Which game action each of the console's free buttons performs (the Controls
// screen, saved in controls.txt next to options.txt). Start (pause), B (back, and
// the hotbar/chat chords with the D-pad) and the D-pad itself (movement) keep
// their roles: menus and the on-screen keyboard are built on them.

#ifdef DSI_PLATFORM

enum DsiMapButton
{
	kDsiMapA = 0,
	kDsiMapX,
	kDsiMapY,
	kDsiMapL,
	kDsiMapR,
	kDsiMapSelect,
	kDsiMapButtonCount
};

enum DsiMapAction
{
	kDsiActNone = 0,
	kDsiActJump,
	kDsiActSneak,
	kDsiActInventory,
	kDsiActBreak,       // attack / break block
	kDsiActPlace,       // use item / place block
	kDsiActDrop,
	kDsiActChat,
	kDsiActDebug,       // F3
	kDsiActThirdPerson, // F5
	kDsiActionCount
};

int dsiButtonAction(int button);
void dsiSetButtonAction(int button, int action);
void dsiResetButtonActions();
const char *dsiMapButtonName(int button);
const char *dsiMapActionName(int action);
// Writes controls.txt (GameSettingsBackend_DSI.cpp); the Controls screen only.
extern "C" void dsiSaveControls(void);

#endif // DSI_PLATFORM
