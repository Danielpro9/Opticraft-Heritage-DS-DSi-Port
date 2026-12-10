#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "java/Type.h"

// DSi-only: brings up DSWiFi and owns one non-blocking TCP connection. See
// DsiPacketStream.h for why reads/writes have to stay non-blocking at all
// (no background thread to put a blocking call on), and arm7/main_arm7.c's
// own comment for why only the ARM7 CPU can drive the WiFi chip in the
// first place -- this class is the ARM9-side half of that split.
class DsiNetworkSocket
{
public:
    // Brings DSWiFi up using the DSi's own saved WFC connection settings
    // (System Settings -> Internet, same as every Nintendo WFC game --
    // there is no in-game WiFi setup UI here, same as ClassiCube's NDS
    // port) and blocks (via swiWaitForVBlank(), not a real sleep) until
    // associated or ~10 seconds pass. Safe to call before every connection
    // attempt: returns immediately once WiFi is already associated from an
    // earlier call. Returns false if association never completes.
    static bool ensureWifiReady();

    // Drops the WiFi association brought up by ensureWifiReady(), on
    // request: a singleplayer world (the overwhelmingly common case) never
    // touches this class at all, but once a multiplayer attempt has turned
    // WiFi on, it stayed on for the rest of the process -- the ARM7 side's
    // Wifi_Update() pump (arm7/main_arm7.c) keeps servicing it every vblank
    // whether or not anything is still using it. Called from
    // NetworkManager::networkShutdown(), which every disconnect path (a
    // clean quit, a connection error, the player leaving the server) and
    // ~NetworkManager() itself already funnel through, so this does not
    // need its own call site anywhere else. Safe to call even if WiFi was
    // never brought up (ensureWifiReady() never ran) or already released.
    static void releaseWifi();
    // True once the internet client brought dswifi up (with its IP stack) this session.
    // dswifi cannot be shut down and started again in the local mode after that: Wifi_Deinit
    // crashes in wifi_lwip_deinit and a second Wifi_InitDefault asserts, so the local link
    // asks the player to restart instead.
    static bool wifiLibraryUp();
    // The local link started dswifi in the local mode this session: online play cannot
    // initialise it a second time (Wifi_InitIPC asserts), so it asks for a restart.
    static void noteLocalLinkUsed();

    // Non-blocking side of ensureWifiReady(), for the online server list:
    // switches the chip on and starts connecting to the saved settings
    // (no-op when already on), and says where that stands, for the status
    // line drawn on that screen.
    static void startWifi();
    enum class WifiState { Off, Connecting, Connected, Failed };
    static WifiState wifiState();
    static std::string wifiStatusText();
    // The last connect() failure, for the "failed to connect" screen.
    static std::string lastError();
    // Bytes handed to / read from the TCP socket since the last connect()
    // (for the log line when a login gets no answer).
    static unsigned bytesSent();
    static unsigned bytesReceived();
    static void noteSent(unsigned n);

    // The server list's status ping: connects, sends 0xFE 0x01 and reads the
    // kick packet (0xFF) the server answers with, decoded to UTF-8 -- either
    // "motd\xC2\xA7online\xC2\xA7max" (1.2.5) or "\xC2\xA71\0protocol\0version\0motd\0online\0max"
    // (1.4 and later). Blocks on vblanks for at most ~3 s after the connect.
    // False (with lastError() set) when Wi-Fi is not up or nothing usable
    // came back.
    static bool legacyPing(const std::string &host, int port, std::string &response);

    // A pseudo file descriptor: "connecting" to the host name "lan" means
    // using the direct DS-to-DS link (DsiLocalLink's byte stream) instead of
    // a TCP socket. rawFd()/isOpen()/recvAvailable()/close() and
    // DsiSendStreamBuf::sendPending() all special-case it.
    static constexpr int kLinkFd = 0x4C4E4B;

    DsiNetworkSocket() = default;
    ~DsiNetworkSocket() { close(); }
    DsiNetworkSocket(const DsiNetworkSocket &) = delete;
    DsiNetworkSocket &operator=(const DsiNetworkSocket &) = delete;

    // Blocking DNS lookup + TCP connect (the one deliberately-blocking step
    // in this whole class -- matches every platform's existing
    // NetworkManager constructor contract, and vanilla Minecraft's own
    // blocking-connect-with-a-spinner UX). Flips the socket to non-blocking
    // itself once connected, before returning, so every later call here is
    // safe to poll from the main loop.
    bool connect(const std::string &host, int port);
    void close();
    bool isOpen() const { return fd >= 0; }
    int rawFd() const { return fd; }

    // Non-blocking. Appends whatever is currently available (possibly
    // nothing) to out and returns true, or returns false if the connection
    // itself is gone (a real error/orderly close, not "nothing right now").
    bool recvAvailable(std::vector<byte_t> &out);

    const std::string &remoteAddress() const { return remoteAddr; }

private:
    int fd = -1;
    std::string remoteAddr;
};
