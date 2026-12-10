#pragma once

// Shared ARM9<->ARM7 channel number for gating the ARM7's Wifi_Update() pump
// (main_arm7.c's vblank_handler()) behind whether the ARM9 side has actually
// ever asked for WiFi -- see DsiNetworkSocket.cpp's ensureWifiReady() for the
// ARM9-side sender and main_arm7.c for the ARM7-side handler/gate.
//
// dswifi7's own state machine is generally understood to do nothing costly
// before Wifi_InitDefault() ever runs on the ARM9 side -- the existing
// DsiArm7ChunkCompress.h comment already assumes exactly this ("DSWiFi/
// dswifi7 only does anything during an actual multiplayer session"). This
// gate does not disprove or rely on disproving that: it just removes the
// one unconditional call this project's OWN vblank_handler() adds on top of
// the stock template (Wifi_Update() itself), so a pure single-player session
// never calls into dswifi's update path at all, confirmed rather than
// assumed. Cheap to add, costs nothing if the assumption above was already
// correct, and removes any doubt if it was not.
//
// Deliberately plain, no payload: a single one-shot "WiFi was requested"
// signal, sent at most once per run (ensureWifiReady() only calls
// Wifi_InitDefault() once -- see its own g_wifiAttempted guard), so
// fifoSendValue32()/fifoSetValue32Handler() (value-only, no datamsg struct)
// is the right-sized tool here, unlike the request/response pair
// DsiArm7ChunkCompress.h needs for its own, repeating, payload-carrying job.
//
// Picked from libnds's user-reserved FIFO_USER_01..08 range (nds/fifocommon.h),
// the next free slot after DsiArm7ChunkCompress.h's own two (8, 9).
#define DSI_ARM7_WIFI_REQUESTED_CHANNEL 10 // FIFO_USER_03
