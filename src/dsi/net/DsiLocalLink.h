#pragma once

// DSi/DS direct wireless link ("Open to LAN"): two consoles talk to each other
// with no router, exactly like the official DS multiplayer games -- one
// console is the host (an access point announcing itself with a Nintendo
// beacon), the other scans for hosts and joins. Built on DSWiFi's local
// multiplayer mode (dswifi9.h, "Local multiplayer utilities").
//
// The chip stays completely off until startHost()/startGuest() is called, and
// goes back off (Wifi_Deinit) in stop(): a single-player session never pays
// for it.
//
// Everything here is polled from the main thread (tick(), once per frame; the
// radio itself is driven by the ARM7). The packet handlers DSWiFi calls run
// inside an interrupt, so they only copy bytes into a small ring buffer --
// no allocation, no printing, no locking.
//
// On top of the raw frames sits DsiLinkStream, a reliable ordered byte stream;
// the game talks the normal multiplayer protocol over it.

#include <cstddef>
#include <cstdint>

class DsiLocalLink
{
public:
    enum State
    {
        Off,
        RadioStarting,   // "Activating Wi-Fi chip module"
        HostStarting,    // switching the chip to host mode / starting the beacon
        Hosting,         // beacon on, accepting players
        GuestStarting,   // switching the chip to client mode
        Scanning,        // looking for hosts
        Joining,         // associating with the chosen host
        Connected,       // guest: associated with the host
        Failed           // see failureText()
    };

    static constexpr int kMaxHosts = 6;
    static constexpr int kMaxClients = 7;      // 8 players in total
    static constexpr int kMaxPeers = kMaxClients + 1; // peer index: host side = the guest's AID (1..7), guest side = 0 (the host)
    static constexpr int kMaxMessage = 80;     // (unused now; kept for the lobby screens)

    struct HostEntry
    {
        char name[24];
        char ssid[33];
        std::uint8_t players;
        std::uint8_t maxPlayers;
        bool open; // accepts new players right now
        std::int16_t rssi;
    };

    static void startHost();
    static void startGuest();
    static void stop();
    // stop(), then Failed with this text on the join screen (a refused join).
    static void stopWithReason(const char *why);
    static void tick();
    // Cheap, rate-limited transport pump for long-running loops (see .cpp).
    static void service();

    static State state();
    static bool active() { return state() != Off; }
    static bool isHost();
    static const char *failureText();

    // Host: number of connected guests. Guest: 1 while connected.
    static int peerCount();

    // Guest only: hosts currently in range (refreshed by tick()).
    static int hostCount();
    static bool hostEntryAt(int index, HostEntry &out);
    static bool joinHost(int index);

    // One reliable byte stream per attached console (valid while it is up).
    // Host: peer = the guest's AID (1..kMaxClients). Guest: peer 0 is the host.
    // The overloads without a peer are the guest's stream to the host.
    static unsigned peerMask();                       // bit i set: peer i's stream is up
    static bool streamReady(int peer = 0);
    static std::size_t streamWrite(int peer, const void *data, std::size_t length);
    static std::size_t streamRead(int peer, void *out, std::size_t length);
    static std::size_t streamFree(int peer);          // bytes the send queue can still take
    static std::size_t streamBacklog(int peer);       // bytes queued and not yet acknowledged
    // Counts up every time that peer (re)attaches: lets the host tell a fresh
    // guest from the one it was already serving.
    static unsigned peerGeneration(int peer);
    static std::size_t streamWrite(const void *data, std::size_t length) { return streamWrite(0, data, length); }
    static std::size_t streamRead(void *out, std::size_t length) { return streamRead(0, out, length); }
    static std::size_t streamFree() { return streamFree(0); }
    static std::size_t streamBacklog() { return streamBacklog(0); }
    static unsigned peerGeneration() { return peerGeneration(0); }

private:
    static void tickState();
};
