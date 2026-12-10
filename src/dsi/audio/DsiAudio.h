#pragma once
#ifdef DSI_PLATFORM

// DSi/DS hooks of the sound system (platform/audio/SoundManager_DSI.cpp).

// Once per swap (Display_dsi.cpp): refills the music stream.
void dsiAudioFrame();

#endif // DSI_PLATFORM
