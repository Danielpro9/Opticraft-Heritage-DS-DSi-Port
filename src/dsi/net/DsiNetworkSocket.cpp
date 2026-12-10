#include "DsiNetworkSocket.h"

#include "dsi/arm7/DsiArm7WifiGate.h"
#include "dsi/net/DsiLocalLink.h"
#include "dsi/net/DsiSrvLookup.h"
#include "platform/Log.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <dswifi9.h>
#include <nds.h>
#include <nds/cothread.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

namespace
{

// Confirmed against ClassiCube's own NDS port (src/nds/Platform_NDS.c,
// InitNetworking()): Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE) +
// Wifi_AutoConnect() is the one-call sequence that reuses the console's own
// saved WFC settings instead of this project inventing its own WiFi setup
// screen. ClassiCube waits for association with cothread_yield_irq(), a
// cooperative-threading primitive this project has no equivalent of (see
// NetworkManager.h's own PLATFORM_DSI comment on why real threads do not
// work here); a plain swiWaitForVBlank() loop does the same "yield to the
// next vblank interrupt instead of busy-spinning the CPU" job without it.
bool g_wifiReady = false;
bool g_wifiAttempted = false;
bool g_localLinkUsed = false; // the local link initialised dswifi this session
bool g_wifiInitialized = false; // Wifi_InitDefault() done once; later starts only re-enable
bool g_wifiFailed = false;
std::string g_lastError;
unsigned g_bytesSent = 0, g_bytesReceived = 0;

// dswifi reports ASSOCSTATUS_CANNOTCONNECT transiently: a freshly enabled
// radio (the first try after boot, or after releaseWifi() on a disconnect)
// often fails one scan and then associates on the next AutoConnect. Seen in
// a DSi log: the menu's attempt failed, the join a second later worked, and
// after a server drop every reconnect said "Wi-Fi is not connected".
constexpr int kAutoConnectRetries = 3;
int g_autoConnectRetries = 0;

// True when a CANNOTCONNECT was absorbed by a fresh AutoConnect.
bool retryAutoConnect()
{
    if (g_autoConnectRetries >= kAutoConnectRetries)
        return false;
    ++g_autoConnectRetries;
    MC_LOG_WARN("network", "DSi: WiFi could not connect, retry %d/%d\n", g_autoConnectRetries,
        kAutoConnectRetries);
    Wifi_DisconnectAP();
    Wifi_AutoConnect();
    return true;
}

} // namespace

void DsiNetworkSocket::startWifi()
{
    if (g_wifiAttempted)
        return;
    if (g_localLinkUsed && !g_wifiInitialized)
    {
        g_wifiAttempted = true;
        g_wifiFailed = true;
        g_lastError = "Restart the game to play online after local";
        return;
    }
    g_wifiAttempted = true;
    g_wifiFailed = false;
    g_autoConnectRetries = 0;
    // See ensureWifiReady() below for the ARM7 gate.
    fifoSendValue32(DSI_ARM7_WIFI_REQUESTED_CHANNEL, 1);
    if (!g_wifiInitialized)
    {
        // DSi mode: the DSi's own Internet settings, connections 1-3 (open
        // and WEP, the DS ones) and 4-6 (the "advanced" ones, WPA/WPA2).
        if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE))
        {
            MC_LOG_ERROR("network", "DSi: Wifi_InitDefault failed\n");
            g_wifiFailed = true;
            return;
        }
        g_wifiInitialized = true;
    }
    else
    {
        Wifi_EnableWifi();
    }
    Wifi_AutoConnect();
}

DsiNetworkSocket::WifiState DsiNetworkSocket::wifiState()
{
    if (g_wifiReady)
        return WifiState::Connected;
    if (!g_wifiAttempted)
        return WifiState::Off;
    if (g_wifiFailed)
        return WifiState::Failed;
    const int status = Wifi_AssocStatus();
    if (status == ASSOCSTATUS_ASSOCIATED)
    {
        g_wifiReady = true;
        MC_LOG_INFO("network", "DSi: WiFi associated\n");
        return WifiState::Connected;
    }
    if (status == ASSOCSTATUS_CANNOTCONNECT)
    {
        if (retryAutoConnect())
            return WifiState::Connecting;
        g_wifiFailed = true;
        MC_LOG_ERROR("network", "DSi: WiFi cannot connect (no saved settings reach a network?)\n");
        return WifiState::Failed;
    }
    return WifiState::Connecting;
}

std::string DsiNetworkSocket::wifiStatusText()
{
    switch (wifiState())
    {
    case WifiState::Connected:
    {
        const u32 ip = Wifi_GetIP();
        char text[48];
        std::snprintf(text, sizeof(text), "Wi-Fi: connected (%u.%u.%u.%u)",
            (unsigned)(ip & 0xff), (unsigned)((ip >> 8) & 0xff), (unsigned)((ip >> 16) & 0xff),
            (unsigned)((ip >> 24) & 0xff));
        return text;
    }
    case WifiState::Connecting:
    {
        const int status = Wifi_AssocStatus();
        return status == ASSOCSTATUS_ACQUIRINGDHCP ? "Wi-Fi: getting an address..." : "Wi-Fi: connecting...";
    }
    case WifiState::Failed:
        if (g_lastError.compare(0, 7, "Restart") == 0)
            return g_lastError;
        return "Wi-Fi: no network (DSi Internet settings)";
    default:
        return "Wi-Fi: off";
    }
}

std::string DsiNetworkSocket::lastError()
{
    return g_lastError;
}

bool DsiNetworkSocket::ensureWifiReady()
{
    if (g_wifiReady)
        return true;
    if (g_wifiAttempted)
    {
        // Started by the server list (startWifi()): wait for it below. A
        // failed menu attempt is not final: power the radio down and try
        // once more from scratch (the join is what the player asked for).
        if (g_wifiFailed && g_lastError.compare(0, 7, "Restart") != 0)
            releaseWifi();
    }
    if (g_wifiAttempted)
    {
        if (g_wifiFailed)
            return false;
        constexpr int kMaxVblanks = 60 * 10 * (kAutoConnectRetries + 1);
        for (int i = 0; i < kMaxVblanks; i++)
        {
            const WifiState state = wifiState();
            if (state == WifiState::Connected)
                return true;
            if (state == WifiState::Failed)
                return false;
            cothread_yield_irq(IRQ_VBLANK);
        }
        MC_LOG_ERROR("network", "DSi: WiFi association timed out\n");
        g_lastError = "Wi-Fi did not connect in 10 s";
        return false;
    }

    if (g_localLinkUsed && !g_wifiInitialized)
    {
        g_wifiAttempted = true;
        g_wifiFailed = true;
        g_lastError = "Restart the game to play online after local";
        return false;
    }
    g_wifiAttempted = true;
    g_wifiFailed = false;
    g_autoConnectRetries = 0;

    // Tells the ARM7 side (main_arm7.c) it is now actually worth spending
    // cycles on Wifi_Update() every vblank -- see DsiArm7WifiGate.h's own
    // comment for why. Sent before Wifi_InitDefault() itself: the ARM7 side
    // only needs to know a real attempt is happening, not that it already
    // succeeded, and doing this first means there is no window where
    // Wifi_InitDefault() could already be exchanging FIFO traffic with an
    // ARM7 that is still ignoring Wifi_Update() calls.
    fifoSendValue32(DSI_ARM7_WIFI_REQUESTED_CHANNEL, 1);

    if (!g_wifiInitialized)
    {
        if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE))
        {
            MC_LOG_ERROR("network", "DSi: Wifi_InitDefault failed\n");
            g_wifiFailed = true;
            g_lastError = "Wi-Fi could not start";
            return false;
        }
        g_wifiInitialized = true;
    }
    else
    {
        Wifi_EnableWifi();
    }

    Wifi_AutoConnect();

    // 60 frames/sec * 10 sec, same ceiling ClassiCube's reference
    // implementation uses -- long enough for a real association, short
    // enough not to leave "Connecting..." on screen forever if the
    // console's saved WFC settings do not actually reach a network.
    constexpr int kMaxVblanks = 60 * 10 * (kAutoConnectRetries + 1);
    for (int i = 0; i < kMaxVblanks; i++)
    {
        const int status = Wifi_AssocStatus();
        if (status == ASSOCSTATUS_ASSOCIATED)
        {
            g_wifiReady = true;
            MC_LOG_INFO("network", "DSi: WiFi associated\n");
            return true;
        }
        if (status == ASSOCSTATUS_CANNOTCONNECT && retryAutoConnect())
        {
            cothread_yield_irq(IRQ_VBLANK);
            continue;
        }
        if (status == ASSOCSTATUS_CANNOTCONNECT)
        {
            MC_LOG_ERROR("network", "DSi: WiFi cannot connect (no saved WFC settings?)\n");
            g_wifiFailed = true;
            g_lastError = "No saved Wi-Fi network in range";
            return false;
        }
        cothread_yield_irq(IRQ_VBLANK);
    }

    MC_LOG_ERROR("network", "DSi: WiFi association timed out\n");
    return false;
}

void DsiNetworkSocket::noteLocalLinkUsed()
{
    g_localLinkUsed = true;
}

bool DsiNetworkSocket::wifiLibraryUp()
{
    return g_wifiInitialized;
}

void DsiNetworkSocket::releaseWifi()
{
    if (!g_wifiAttempted)
        return; // ensureWifiReady() never ran -- nothing to tear down

    // Wifi_DisconnectAP() drops the association; Wifi_DisableWifi() then
    // powers the WiFi hardware itself down (the ARM7 side stops needing to
    // service it at all -- see arm7/main_arm7.c's Wifi_Update() call, which
    // keeps running every vblank regardless of this call, but has nothing
    // left to do once the chip is disabled). Safe to call even if
    // association never actually completed (g_wifiReady == false but
    // g_wifiAttempted == true, e.g. a timed-out or refused connect
    // attempt): Wifi_InitDefault() still brought the hardware up in that
    // case, so it still needs to be told to shut back down.
    Wifi_DisconnectAP();
    Wifi_DisableWifi();

    g_wifiReady = false;
    g_wifiAttempted = false;
    g_wifiFailed = false;

    MC_LOG_INFO("network", "DSi: WiFi released\n");
}

bool DsiNetworkSocket::connect(const std::string &host, int port)
{
    close();

    if (host == "lan")
    {
        // Direct DS-to-DS link: no Internet Wi-Fi, no DNS, no TCP.
        if (!DsiLocalLink::streamReady())
            return false;
        fd = kLinkFd;
        remoteAddr = "lan";
        return true;
    }

    g_lastError.clear();
    if (!ensureWifiReady())
    {
        if (g_lastError.empty())
            g_lastError = "Wi-Fi is not connected";
        return false;
    }

    // Real-hardware report: a server confirmed reachable from another
    // device (same hostname, same port) always got an active TCP refusal
    // from the DSi. Root cause: that server is hosted on a shared/budget
    // provider (HolyHosting) that only exposes a non-default port through
    // an SRV record, not at the literal typed host:port -- the real
    // client-side behavior this port's Beta 1.2.5 base predates entirely
    // (see DsiSrvLookup.h's own comment). Best-effort: a server that
    // never needed this is unaffected beyond one extra bounded UDP round
    // trip before falling through to the host:port exactly as typed.
    std::string connectHost = host;
    int connectPort = port;
    std::string srvHost;
    int srvPort = 0;
    if (dsiResolveMinecraftSrv(host, srvHost, srvPort))
    {
        connectHost = srvHost;
        connectPort = srvPort;
    }

    hostent *resolved = gethostbyname(connectHost.c_str());
    if (resolved == nullptr || resolved->h_addr_list == nullptr || resolved->h_addr_list[0] == nullptr)
    {
        MC_LOG_ERROR("network", "DSi: gethostbyname(%s) failed\n", connectHost.c_str());
        if (connectHost == "localhost")
            g_lastError = "localhost is this console: use the PC's Wi-Fi IP";
        else
            g_lastError = "Unknown host " + connectHost;
        return false;
    }

    const int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if (socketFd < 0)
        return false;

    sockaddr_in target;
    std::memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_port = htons(static_cast<unsigned short>(connectPort));
    std::memcpy(&target.sin_addr, resolved->h_addr_list[0], sizeof(target.sin_addr));

    // Real-hardware report: a server confirmed reachable (same address,
    // same port) from another device got "Connection refused" from this
    // port specifically. ECONNREFUSED is a real RST from *something* at the
    // IP this resolved to -- it does not by itself say whether that IP is
    // actually the server's. Logging it (dotted-decimal, not just the
    // hostname the player typed) is what the next real-hardware log needs
    // to tell a DNS problem (dswifi9's gethostbyname() resolving to a
    // different address than the player's own PC gets for the same name --
    // its DNS server comes from the WFC AP's DHCP, which some routers hand
    // out differently to different clients) apart from a TCP-level one (the
    // right IP, but something about this console's TCP stack specifically
    // getting an active reject a normal client's connection does not).
    // Formatted by hand from the raw address bytes rather than inet_ntop():
    // this toolchain's socket support is a minimal BSD-compatible shim over
    // dswifi9 (see this class's own header comment), and this session has
    // already found more than one standard libc/POSIX symbol missing from
    // it at link time -- not worth risking on a pure diagnostic.
    const std::uint8_t *addrBytes = reinterpret_cast<const std::uint8_t *>(&target.sin_addr);
    char resolvedIp[16];
    std::snprintf(resolvedIp, sizeof(resolvedIp), "%u.%u.%u.%u",
        addrBytes[0], addrBytes[1], addrBytes[2], addrBytes[3]);
    MC_LOG_INFO("network", "DSi: %s resolved to %s\n", connectHost.c_str(), resolvedIp);

    // Deliberately still blocking for this one call -- matches every other
    // platform's NetworkManager constructor (a synchronous connect(), the
    // same "Connecting..." UX vanilla Minecraft already has). Only the
    // ongoing per-tick reads/writes after this need to be non-blocking.
    // Blocking, as before: a bounded non-blocking wait was tried, but the stack's
    // recv() reports "nothing to read" while the connection is still being set up, so
    // it could not tell connected from connecting and every join was closed at once.
    const int connectResult = ::connect(socketFd, reinterpret_cast<sockaddr *>(&target), sizeof(target));
    if (connectResult < 0)
    {
        MC_LOG_ERROR("network", "DSi: connect(%s [%s]:%d) failed: %s\n",
            connectHost.c_str(), resolvedIp, connectPort, strerror(errno));
        g_lastError = std::string(strerror(errno)) + " at " + resolvedIp + ":" + std::to_string(connectPort);
        // A private address (192.168.x.x, 10.x.x.x, 172.16-31.x.x) outside this console's
        // own network cannot be reached from it: usually the IP of a PC's virtual adapter
        // (WSL, Docker, VirtualBox) typed instead of its Wi-Fi one.
        {
            const bool isPrivate = addrBytes[0] == 10 || (addrBytes[0] == 192 && addrBytes[1] == 168) ||
                (addrBytes[0] == 172 && addrBytes[1] >= 16 && addrBytes[1] <= 31);
            struct in_addr gateway, mask, dns1, dns2;
            const struct in_addr own = Wifi_GetIPInfo(&gateway, &mask, &dns1, &dns2);
            const std::uint32_t target32 = target.sin_addr.s_addr;
            if (isPrivate && own.s_addr != 0 && (target32 & mask.s_addr) != (own.s_addr & mask.s_addr))
            {
                const std::uint8_t *o = reinterpret_cast<const std::uint8_t *>(&own);
                char text[96];
                std::snprintf(text, sizeof(text), "%s is not on the DSi's network (%u.%u.%u.x)", resolvedIp,
                    (unsigned)o[0], (unsigned)o[1], (unsigned)o[2]);
                g_lastError = text;
                MC_LOG_ERROR("network", "DSi: %s\n", text);
            }
        }
        ::closesocket(socketFd);
        return false;
    }

    // No Nagle: the login is a small packet written right after the handshake's
    // reply, and the stack must not hold it back waiting for an ACK.
    {
        int noDelay = 1;
        (void)setsockopt(socketFd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
    }
    int nonBlocking = 1;
    if (ioctl(socketFd, FIONBIO, &nonBlocking) < 0)
    {
        ::closesocket(socketFd);
        return false;
    }

    fd = socketFd;
    g_bytesSent = 0;
    g_bytesReceived = 0;
    remoteAddr = host + ":" + std::to_string(port);
    return true;
}

void DsiNetworkSocket::close()
{
    if (fd < 0)
        return;
    if (fd == kLinkFd)
    {
        // The guest leaving the session also powers the radio back down.
        fd = -1;
        DsiLocalLink::stop();
        return;
    }
    shutdown(fd, 2); // SHUT_RDWR
    closesocket(fd);
    fd = -1;
}

bool DsiNetworkSocket::recvAvailable(std::vector<byte_t> &out)
{
    if (fd < 0)
        return false;

    if (fd == kLinkFd)
    {
        byte_t linkChunk[2048];
        const std::size_t got = DsiLocalLink::streamRead(linkChunk, sizeof(linkChunk));
        if (got > 0)
            out.insert(out.end(), linkChunk, linkChunk + got);
        return DsiLocalLink::streamReady(); // false once the host is gone
    }

    // dswifi/lwIP process received frames in a cothread that only runs when
    // the main thread yields: without this the DS sends fine but never sees
    // the server's reply (stuck on "Logging in").
    cothread_yield();

    // One read's worth per poll call, not a loop-until-EWOULDBLOCK: a
    // single Minecraft packet is at most a few KB (map chunk packets, the
    // biggest kind, are already size-capped upstream), so draining more
    // than this in one call would mean one tick doing many ticks' worth of
    // recv() work -- the same per-call-budget reasoning this session's
    // chunk-load/save slicing already applies elsewhere, just sized for a
    // socket read instead of a zlib call.
    // Up to 16 KB per call (a few reads in a row): one 2 KB read per 20 Hz tick capped
    // the download at 40 KB/s and made every reply wait for the next tick.
    static byte_t chunk[4096];
    bool gotAny = false;
    for (int reads = 0; reads < 4; ++reads)
    {
        const int count = recv(fd, chunk, sizeof(chunk), 0);
        if (count > 0)
        {
            g_bytesReceived += static_cast<unsigned>(count);
            out.insert(out.end(), chunk, chunk + count);
            gotAny = true;
            if (count < static_cast<int>(sizeof(chunk)))
                break;
            continue;
        }
        if (count == 0)
        {
            // orderly close by the peer (after what it still sent)
            if (!gotAny)
                MC_LOG_WARN("network", "DSi: peer closed the TCP stream (assoc=%d)\n", Wifi_AssocStatus());
            return gotAny;
        }
        break;
    }
    if (gotAny)
        return true;

    // EWOULDBLOCK/EAGAIN: nothing available right now, not an error --
    // the normal case for a non-blocking socket polled once per tick.
    // EINTR/ENOBUFS/ENOMEM: lwIP short of buffers for a moment, try again
    // next tick instead of dropping a long session.
    const int err = errno;
    if (err == EWOULDBLOCK || err == EAGAIN || err == EINTR || err == ENOBUFS || err == ENOMEM)
        return true;
    MC_LOG_WARN("network", "DSi: recv failed errno=%d assoc=%d\n", err, Wifi_AssocStatus());
    return false;
}

bool DsiNetworkSocket::legacyPing(const std::string &host, int port, std::string &response)
{
    response.clear();
    if (wifiState() != WifiState::Connected)
    {
        g_lastError = "Wi-Fi is not connected";
        return false;
    }
    DsiNetworkSocket socket;
    if (!socket.connect(host, port))
        return false;

    // 0xFE 0x01: a 1.4+ server answers with its protocol and version, a
    // 1.2.5 one reads the 0xFE alone and answers in its own format.
    const unsigned char ping[2] = {0xFE, 0x01};
    std::size_t sent = 0;
    for (int frame = 0; frame < 120 && sent < sizeof(ping); ++frame)
    {
        const int n = send(socket.fd, ping + sent, sizeof(ping) - sent, 0);
        if (n > 0)
            sent += static_cast<std::size_t>(n);
        else if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN)
            break;
        else
            cothread_yield_irq(IRQ_VBLANK);
    }
    if (sent < sizeof(ping))
    {
        g_lastError = "Could not send the status ping";
        return false;
    }

    std::vector<byte_t> in;
    bool open = true;
    for (int frame = 0; frame < 180 && open; ++frame)
    {
        open = socket.recvAvailable(in);
        if (in.size() >= 3)
        {
            if (static_cast<unsigned char>(in[0]) != 0xFF)
                break;
            const std::size_t chars = (static_cast<std::size_t>(static_cast<unsigned char>(in[1])) << 8) |
                static_cast<unsigned char>(in[2]);
            if (in.size() >= 3 + chars * 2)
            {
                for (std::size_t i = 0; i < chars; ++i)
                {
                    const unsigned c = (static_cast<unsigned>(static_cast<unsigned char>(in[3 + i * 2])) << 8) |
                        static_cast<unsigned char>(in[4 + i * 2]);
                    if (c < 0x80)
                        response.push_back(static_cast<char>(c));
                    else if (c < 0x800)
                    {
                        response.push_back(static_cast<char>(0xC0 | (c >> 6)));
                        response.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                    }
                    else
                    {
                        response.push_back(static_cast<char>(0xE0 | (c >> 12)));
                        response.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                        response.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                    }
                }
                return true;
            }
        }
        cothread_yield_irq(IRQ_VBLANK);
    }
    g_lastError = "No status reply";
    MC_LOG_INFO("network", "DSi: status ping to %s:%d got %u bytes, no usable reply\n",
        host.c_str(), port, static_cast<unsigned>(in.size()));
    return false;
}

unsigned DsiNetworkSocket::bytesSent() { return g_bytesSent; }
unsigned DsiNetworkSocket::bytesReceived() { return g_bytesReceived; }
void DsiNetworkSocket::noteSent(unsigned n) { g_bytesSent += n; }
