// SPDX-License-Identifier: Zlib
//
// Copyright (C) 2005 Michael Noland (joat)
// Copyright (C) 2005 Jason Rogers (Dovoto)
// Copyright (C) 2005-2015 Dave Murphy (WinterMute)
//
// This is libnds/BlocksDS's own standard default ARM7 core (the same shape
// every devkitPro/BlocksDS NDS homebrew project starts from, and the same
// one ClassiCube's NDS port builds verbatim as its own misc/nds/main_arm7.c)
// with the Wifi_Update() pump added to the vblank handler and installWifiFIFO()
// added to bring DSWiFi online. See Makefile.game's own ARM7ELF comment for
// why this project needs its own ARM7 build at all now instead of the
// prebuilt arm7_minimal.elf it used before: that one has no DSWiFi support
// compiled in, and multiplayer needs the ARM7 side of the WiFi chip driver
// (only ARM7 can talk to the WiFi hardware on this console -- not a software
// choice). Everything else here (sound/touch/power/RTC init) is unchanged
// from the stock template; this file deliberately adds the one thing missing
// rather than writing a new ARM7 core from scratch.
//
// Also installs the chunk-save compression offload (dsiArm7ChunkCompressInit()/
// dsiArm7ChunkCompressPoll(), arm7_chunk_compress.c): this CPU is otherwise
// idle outside an active multiplayer session (no audio implemented yet),
// so it picks up the zlib deflate work RegionFile::write() would otherwise
// spend 100-700ms+ of ARM9 budget on per edited chunk -- see
// DsiArm7ChunkCompress.h for the full design.
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
#include <dswifi7.h>
#endif
#include <nds.h>

#if !defined(NDS_ORIGINAL)
#include "arm7_chunk_compress.h"
#endif
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
#include "DsiArm7WifiGate.h"
#endif

volatile bool exit_loop = false;

// Set once, the one time (if ever) the ARM9 side actually calls
// Wifi_InitDefault() -- see DsiArm7WifiGate.h's own comment for why this
// exists. Stays false for the entire run of any single-player session that
// never touches multiplayer.
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
static volatile bool wifi_requested = false;

static void onWifiRequested(uint32_t value32, void *userdata)
{
    (void)value32;
    (void)userdata;
    wifi_requested = true;
}
#endif

static void power_button_callback(void)
{
    exit_loop = true;
}

static void vblank_handler(void)
{
    inputGetAndSend();
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
    if (wifi_requested)
        Wifi_Update();
#endif
}

int main(int argc, char *argv[])
{
    enableSound();
    readUserSettings();
    ledBlink(0);
    touchInit();

    irqInit();
    irqSet(IRQ_VBLANK, vblank_handler);

    fifoInit();
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
    installWifiFIFO();
#endif
    installSoundFIFO();
    installSystemFIFO();
#if !defined(NDS_ORIGINAL)
    dsiArm7ChunkCompressInit();
#endif
#if !defined(NDS_ORIGINAL) || defined(NDS_WIFI)
    fifoSetValue32Handler(DSI_ARM7_WIFI_REQUESTED_CHANNEL, onWifiRequested, 0);
#endif

    setPowerButtonCB(power_button_callback);

    initClockIRQTimer(3);
    irqEnable(IRQ_VBLANK | IRQ_RTC);

    while (!exit_loop)
    {
        const uint16_t key_mask = KEY_SELECT | KEY_START | KEY_L | KEY_R;
        uint16_t keys_pressed = ~REG_KEYINPUT;

        if ((keys_pressed & key_mask) == key_mask)
            exit_loop = true;

        // Runs outside any interrupt context, deliberately -- see
        // arm7_chunk_compress.c's own comment on why the actual deflate
        // work is deferred here instead of running inline in the FIFO
        // message handler that latches it. A compress job can take up to
        // a couple of seconds (see DsiArm7ChunkCompress.h's own cost
        // comment); vblank-driven input/WiFi servicing is unaffected
        // either way (that runs via IRQ_VBLANK, not this loop), the only
        // cost is the power-button reset combo above being checked up to
        // that much later than usual on the rare frame a save lands on.
#if !defined(NDS_ORIGINAL)
        dsiArm7ChunkCompressPoll();
#endif

        swiWaitForVBlank();
    }

    return 0;
}
