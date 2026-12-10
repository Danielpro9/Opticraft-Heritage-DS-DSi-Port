#include "DsiLocalLink.h"
#include "DsiLinkStream.h"
#include "DsiNetworkSocket.h"

#include "dsi/arm7/DsiArm7WifiGate.h"
#include "platform/Log.h"

#include <cstring>

#include "java/System.h"

#include <dswifi9.h>
#include <nds.h>
#if defined(DSI_PLATFORM)
#include "dsi/system/DsiActivity.h"
#endif

// Internal to dswifi9 (not in dswifi9.h) but exported by the library.
extern "C" void Wifi_Update(void);

namespace
{

// Identifies this game's hosts among everything else that beacons nearby.
// Official DS games use 0x0040yyyy; this is just another value of that form.
constexpr std::uint32_t kGameId = 0x0040C0DEu;
constexpr const char *kSsid = "OptiCraft";
constexpr int kChannel = 6;

// Sizes handed to Wifi_MultiplayerHostMode()/ClientMode() for the CMD/REPLY
// transfers. They are unused (everything rides on plain data frames, whose
// size is unrestricted) but the calls require a value.
constexpr std::size_t kHostPacketSize = 8;
constexpr std::size_t kClientPacketSize = 8;

// One reliable stream per attached console. Small: everything that crosses
// is short messages (see DsiLanSync); the application throttles itself.
constexpr std::size_t kStreamTx = 12 * 1024;
constexpr std::size_t kStreamRx = 12 * 1024;

// The radio can stay "associated" for a long time after the other console has
// frozen or been switched off. No frame at all for this long means it is gone.
constexpr unsigned kSilenceMs = 90 * 1000; // a console may spend a long while building the world

struct Peer
{
    DsiLinkStream stream;
    bool up = false;
    bool timedOut = false;
    unsigned generation = 0; // counts up every time this peer attaches
    unsigned lastRxMs = 0;
};
// Host: indexed by AID (1..kMaxClients). Guest: only index 0 (the host).
Peer s_peer[DsiLocalLink::kMaxPeers];
unsigned s_lastPumpMs = 0;
int s_statPeer = 0;

DsiLocalLink::State s_state = DsiLocalLink::Off;
bool s_isHost = false;
int s_frames = 0;       // frames spent in the current state
int s_scanFrames = 0;
bool s_radioUp = false; // Wifi_InitDefault() succeeded and Wifi_Deinit() has not run
const char *s_failure = "";

DsiLocalLink::HostEntry s_hosts[DsiLocalLink::kMaxHosts];
Wifi_AccessPoint s_hostAp[DsiLocalLink::kMaxHosts];
int s_hostCount = 0;

// Frames received by the packet handlers, queued here for pumpStream(). The
// handlers run when Wifi_Update() does, which is on the main thread (see
// drainRadio()).
#if defined(DSI_NTR_BUILD)
constexpr int kRingSlots = 8; // plain DS: no LAN menu (NO_NETWORK), 15 KB back
#else
constexpr int kRingSlots = 64; // ~17 KB; a console busy generating terrain can go half a second between pumps
#endif
struct RxSlot
{
    std::uint16_t len;
    std::uint8_t aid; // sender (host side); 0 on a guest
    std::uint8_t data[DsiLinkStream::kFrameMax + DsiLinkStream::kRadioSlack + 2];
};
RxSlot s_ring[kRingSlots];
volatile std::uint8_t s_ringHead = 0; // next slot to write
volatile std::uint8_t s_ringTail = 0; // next slot to read

// Diagnostic counters (the log line in pumpStream()).
volatile unsigned s_syncCalls = 0;
volatile bool s_syncPending = false;

// The stock library is built with lwIP: there, FIFO syncs from the ARM7 only
// wake a cothread (wifi_update_thread) that Wifi_InitDefault() creates ONLY
// when the IP stack is initialised -- which WIFI_LOCAL_ONLY skips. Nothing
// would ever process received frames, so Wifi_Update() has to be driven from
// here. NOT from this handler: it runs in the FIFO interrupt, on the small
// interrupt stack, with the main thread free to be inside the library's own
// transmit calls at the same time. The handler only notes that the ARM7 has
// something; drainRadio() does the work on the main thread.
void wifiSyncHandler(u32 value, void *)
{
    (void)value;
    ++s_syncCalls;
    s_syncPending = true;
}

void drainRadio()
{
    if (!Wifi_CheckInit())
        return;
    int rounds = 0;
    do
    {
        s_syncPending = false;
        Wifi_Update(); // handles up to ~20 frames per call
    } while (s_syncPending && ++rounds < 4);
}

volatile unsigned s_rxIrqFrames = 0, s_rxIrqRejected = 0, s_rxIrqRingFull = 0, s_rxIrqLastLen = 0;
unsigned s_txOk = 0, s_txFail = 0, s_logPhase = 0, s_logLines = 0;

void ringPushFromPacket(int aid, int base, int len)
{
    ++s_rxIrqFrames;
    s_rxIrqLastLen = static_cast<unsigned>(len);
    if (len < static_cast<int>(DsiLinkStream::kHeader) ||
        len > static_cast<int>(DsiLinkStream::kFrameMax + DsiLinkStream::kRadioSlack) ||
        aid < 0 || aid >= DsiLocalLink::kMaxPeers)
    {
        ++s_rxIrqRejected;
        return;
    }
    const std::uint8_t next = static_cast<std::uint8_t>((s_ringHead + 1) % kRingSlots);
    if (next == s_ringTail)
    {
        ++s_rxIrqRingFull; // the stream layer re-requests whatever was lost
        return;
    }
    RxSlot &slot = s_ring[s_ringHead];
    Wifi_RxRawReadPacket(static_cast<u32>(base), static_cast<u32>((len + 1) & ~1), slot.data);
    slot.len = static_cast<std::uint16_t>(len);
    slot.aid = static_cast<std::uint8_t>(aid);
    s_ringHead = next;
}

void onFromHost(Wifi_MPPacketType type, int base, int len)
{
    if (type == WIFI_MPTYPE_DATA)
        ringPushFromPacket(0, base, len);
}

void onFromClient(Wifi_MPPacketType type, int aid, int base, int len)
{
    if (type == WIFI_MPTYPE_DATA)
        ringPushFromPacket(aid, base, len);
}

void setState(DsiLocalLink::State state)
{
    s_state = state;
    s_frames = 0;
}

void fail(const char *why)
{
    MC_LOG_ERROR("lan", "link failed: %s\n", why);
    s_failure = why;
    setState(DsiLocalLink::Failed);
}

void resetRing()
{
    s_ringHead = 0;
    s_ringTail = 0;
}

// UTF-16LE beacon name -> plain ASCII (anything else becomes '?').
void asciiName(const u16 *src, int count, char *dst, int cap)
{
    int n = 0;
    for (int i = 0; i < count && n < cap - 1; ++i)
    {
        const u16 c = src[i];
        if (c == 0)
            break;
        dst[n++] = (c >= 32 && c < 127) ? static_cast<char>(c) : '?';
    }
    dst[n] = '\0';
}

void refreshHosts()
{
    int count = Wifi_GetNumAP();
    if (count < 0)
        count = 0;
    int kept = 0;
    for (int i = 0; i < count && kept < DsiLocalLink::kMaxHosts; ++i)
    {
        Wifi_AccessPoint ap;
        if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK)
            continue;
        if (ap.nintendo.game_id != kGameId)
            continue;
        DsiLocalLink::HostEntry &entry = s_hosts[kept];
        asciiName(ap.nintendo.name, ap.nintendo.name_len, entry.name, sizeof(entry.name));
        if (entry.name[0] == '\0')
            std::strncpy(entry.name, "Nintendo DS", sizeof(entry.name));
        std::strncpy(entry.ssid, ap.ssid, sizeof(entry.ssid) - 1);
        entry.ssid[sizeof(entry.ssid) - 1] = '\0';
        entry.players = ap.nintendo.players_current;
        entry.maxPlayers = ap.nintendo.players_max;
        entry.open = ap.nintendo.allows_connections != 0;
        entry.rssi = ap.rssi;
        s_hostAp[kept] = ap;
        ++kept;
    }
    s_hostCount = kept;
}

// Brings the chip up in DS-compatible local multiplayer mode. Blocks for the
// few frames the ARM7 needs to answer; called from tick() only after the
// "Activating Wi-Fi" screen has been drawn at least once.
const char *s_initError = nullptr;

bool initRadio()
{
    s_initError = nullptr;
    if (DsiNetworkSocket::wifiLibraryUp())
    {
        // Online play already started the Wi-Fi library this session; it cannot go back
        // to the local mode (Wifi_Deinit crashes, a second init asserts).
        s_initError = "Restart the game to play locally after online";
        return false;
    }
    // The ARM7 only services the chip once it has been told it is wanted
    // (see DsiArm7WifiGate.h).
    fifoSendValue32(DSI_ARM7_WIFI_REQUESTED_CHANNEL, 1);

    if (Wifi_CheckInit())
    {
        // An earlier session (or the internet client) left the library up.
        Wifi_DisableWifi();
        swiWaitForVBlank();
        swiWaitForVBlank();
        Wifi_Deinit();
    }

    // Local multiplayer only works in DS-compatible mode, and not needing the
    // IP stack saves over 100 KB of RAM.
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_LOCAL_ONLY | WIFI_DS_MODE_ONLY))
        return false;
    fifoSetValue32Handler(FIFO_DSWIFI, wifiSyncHandler, 0);
    DsiNetworkSocket::noteLocalLinkUsed();
    s_radioUp = true;
    return true;
}

// DsiLinkStream's transmit hook: one frame to the peer whose index is in `context`.
bool linkTx(void *context, const std::uint8_t *frame, std::size_t length)
{
    const int peer = static_cast<int>(reinterpret_cast<std::uintptr_t>(context));
    bool ok;
    if (s_isHost)
        ok = Wifi_MultiplayerHostToClientDataTxFrame(peer, frame, length) >= 0;
    else
        ok = Wifi_MultiplayerClientToHostDataTxFrame(frame, length) >= 0;
    if (ok)
        ++s_txOk;
    else
        ++s_txFail;
    return ok;
}

void peersReset()
{
    for (Peer &p : s_peer)
    {
        p.stream.release();
        p.up = false;
        p.timedOut = false;
    }
    s_statPeer = 0;
}

} // namespace

void DsiLocalLink::startHost()
{
    if (s_state != Off)
        return;
    s_isHost = true;
    s_failure = "";
    resetRing();
    peersReset();
    MC_LOG_INFO("lan", "host: activating Wi-Fi\n");
    setState(RadioStarting);
}

void DsiLocalLink::startGuest()
{
    if (s_state != Off)
        return;
    s_isHost = false;
    s_failure = "";
    s_hostCount = 0;
    resetRing();
    peersReset();
    MC_LOG_INFO("lan", "guest: activating Wi-Fi\n");
    setState(RadioStarting);
}

void DsiLocalLink::stop()
{
    if (s_state == Off)
        return;
    MC_LOG_INFO("lan", "link stopping\n");
    if (s_radioUp)
    {
        Wifi_IdleMode();
        Wifi_DisableWifi();
        swiWaitForVBlank();
        swiWaitForVBlank();
        Wifi_Deinit();
        s_radioUp = false;
    }
    s_hostCount = 0;
    resetRing();
    peersReset();
    setState(Off);
}

namespace
{
// Moves received frames into the stream, and runs its sender/retransmit
// logic, while a peer is attached.
unsigned nowMs()
{
    return static_cast<unsigned>(System::nanoTime() / 1000000LL);
}

void peerAttach(int index, unsigned now)
{
    Peer &p = s_peer[index];
    p.stream.init(linkTx, reinterpret_cast<void *>(static_cast<std::uintptr_t>(index)), kStreamTx, kStreamRx);
    p.lastRxMs = now;
    p.up = true;
    ++p.generation;
    MC_LOG_WARN("lan", "stream up (peer %d, #%u)\n", index, p.generation);
}

void peerDetach(int index, const char *why)
{
    Peer &p = s_peer[index];
    p.up = false;
    p.stream.release();
    MC_LOG_WARN("lan", "stream down (peer %d: %s)\n", index, why);
}

void pumpStream()
{
    MC_ACTIVITY("LAN: radio");
    drainRadio();
    const unsigned now = nowMs();
    s_lastPumpMs = now;

    // Which consoles are attached right now.
    std::uint32_t present = 0;
    if (s_isHost)
    {
        if (s_state == DsiLocalLink::Hosting)
            present = static_cast<std::uint32_t>(Wifi_MultiplayerGetClientMask());
    }
    else if (s_state == DsiLocalLink::Connected)
        present = 1u;
    for (int i = 0; i < DsiLocalLink::kMaxPeers; ++i)
    {
        Peer &p = s_peer[i];
        const bool here = (present & (1u << i)) != 0 && (s_isHost ? i >= 1 : i == 0);
        if (here && !p.up && !p.timedOut)
        {
            peerAttach(i, now);
            s_logPhase = 0;
            s_logLines = 0;
            s_txOk = s_txFail = 0;
            s_rxIrqFrames = s_rxIrqRejected = s_rxIrqRingFull = 0;
        }
        else if (!here && p.up)
            peerDetach(i, "left");
        if (!here)
            p.timedOut = false;
    }

    while (s_ringTail != s_ringHead)
    {
        const RxSlot &slot = s_ring[s_ringTail];
        Peer &p = s_peer[slot.aid];
        if (p.up)
        {
            p.lastRxMs = now;
            p.stream.onFrame(slot.data, slot.len);
        }
        s_ringTail = static_cast<std::uint8_t>((s_ringTail + 1) % kRingSlots);
    }

    for (int i = 0; i < DsiLocalLink::kMaxPeers; ++i)
    {
        Peer &p = s_peer[i];
        if (!p.up)
            continue;
        if (now - p.lastRxMs > kSilenceMs)
        {
            p.timedOut = true;
            peerDetach(i, "silent");
            continue;
        }
        p.stream.tick(now);
    }

    // One diagnostic line every ~2 s while somebody is attached (one peer per
    // line, taking turns): which direction carries frames, and what the stream
    // layer makes of them. Info level (a Warning commits the log to the SD card
    // at once, a hitch of up to a second), except every 4th line so that a
    // console that freezes still leaves a recent trace behind.
    if (s_logLines < 600 && ++s_logPhase >= 120)
    {
        for (int k = 0; k < DsiLocalLink::kMaxPeers; ++k)
        {
            const int i = (s_statPeer + 1 + k) % DsiLocalLink::kMaxPeers;
            if (!s_peer[i].up)
                continue;
            s_statPeer = i;
            s_logPhase = 0;
            const bool urgent = (++s_logLines % 4) == 0; // about every 8-10 s: the log must reach the SD before a freeze
            DsiLinkStream &st0 = s_peer[i].stream;
            const DsiLinkStream::Stats &st = st0.stats();
            McLog::write(urgent ? McLog::Level::Warning : McLog::Level::Info, "lan",
                "stats %s[%d]: sync=%u radioTx ok=%u fail=%u | radioRx irq=%u rej=%u ringFull=%u lastLen=%u | "
                "stream in=%u/%uB out=%u/%uB bad=%u dup=%u ooo=%u refused=%u rexmit=%u inflight=%d backlog=%u exp=%u base=%u\n",
                s_isHost ? "host" : "guest", i, s_syncCalls, s_txOk, s_txFail, s_rxIrqFrames, s_rxIrqRejected,
                s_rxIrqRingFull, s_rxIrqLastLen, st.framesIn, st.dataBytesIn, st.framesOut, st.dataBytesOut,
                st.badFrames, st.duplicates, st.outOfOrder, st.txRefused, st0.retransmits(), st0.framesInFlight(),
                (unsigned)st0.txBacklog(), (unsigned)st0.expectedSeq(), (unsigned)st0.baseSeq());
            break;
        }
    }
}
} // namespace

void DsiLocalLink::tick()
{
    tickState();
    pumpStream();
}

// Transport only (no world access): called from inside long jobs so that
// acknowledgements and retransmissions keep flowing, and the receive ring does
// not overflow, while the game thread is busy generating terrain.
void DsiLocalLink::service()
{
    if (s_state == Off || s_state == Failed || peerMask() == 0)
        return;
    if (nowMs() - s_lastPumpMs < 4)
        return;
    pumpStream();
}

void DsiLocalLink::tickState()
{
    if (s_state == Off || s_state == Failed)
        return;
    ++s_frames;

    switch (s_state)
    {
    case RadioStarting:
        // Give the screen a few frames to show "Activating Wi-Fi chip module"
        // before the (blocking) hardware bring-up.
        if (s_frames < 4)
            return;
        if (!initRadio())
        {
            fail(s_initError != nullptr ? s_initError : "Could not start the Wi-Fi chip");
            return;
        }
        if (s_isHost)
        {
            if (Wifi_MultiplayerHostMode(kMaxClients, kHostPacketSize, kClientPacketSize) != 0)
            {
                fail("Host mode refused");
                return;
            }
            Wifi_MultiplayerFromClientSetPacketHandler(onFromClient);
            setState(HostStarting);
        }
        else
        {
            if (Wifi_MultiplayerClientMode(kClientPacketSize) != 0)
            {
                fail("Client mode refused");
                return;
            }
            Wifi_MultiplayerFromHostSetPacketHandler(onFromHost);
            setState(GuestStarting);
        }
        return;

    case HostStarting:
        if (!Wifi_LibraryModeReady())
        {
            if (s_frames > 60 * 8)
                fail("Wi-Fi chip did not enter host mode");
            return;
        }
        Wifi_SetChannel(kChannel);
        Wifi_MultiplayerAllowNewClients(true);
        if (Wifi_BeaconStart(kSsid, kGameId) < 0)
        {
            fail("Could not start the beacon");
            return;
        }
        MC_LOG_INFO("lan", "host: beacon started (channel %d)\n", kChannel);
        setState(Hosting);
        return;

    case Hosting:
        return;

    case GuestStarting:
        if (!Wifi_LibraryModeReady())
        {
            if (s_frames > 60 * 8)
                fail("Wi-Fi chip did not enter client mode");
            return;
        }
        Wifi_ScanMode();
        s_scanFrames = 0;
        MC_LOG_INFO("lan", "guest: scanning\n");
        setState(Scanning);
        return;

    case Scanning:
        if (++s_scanFrames >= 20)
        {
            s_scanFrames = 0;
            refreshHosts();
        }
        return;

    case Joining:
    {
        const int status = Wifi_AssocStatus();
        if (status == ASSOCSTATUS_ASSOCIATED)
        {
            MC_LOG_INFO("lan", "guest: joined host\n");
            setState(Connected);
            return;
        }
        if (status == ASSOCSTATUS_CANNOTCONNECT || s_frames > 60 * 20)
        {
            MC_LOG_WARN("lan", "guest: join failed (status %d)\n", status);
            s_failure = "Could not join that host";
            // Back to the list: client mode must be re-entered to scan again.
            Wifi_MultiplayerClientMode(kClientPacketSize);
            setState(GuestStarting);
        }
        return;
    }

    case Connected:
        if (Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED)
        {
            if (s_frames > 60)
            {
                MC_LOG_WARN("lan", "guest: connection to host lost\n");
                s_failure = "Connection to the host was lost";
                Wifi_MultiplayerClientMode(kClientPacketSize);
                setState(GuestStarting);
            }
        }
        else
            s_frames = 0;
        return;

    default:
        return;
    }
}

DsiLocalLink::State DsiLocalLink::state()
{
    return s_state;
}

bool DsiLocalLink::isHost()
{
    return s_isHost;
}

void DsiLocalLink::stopWithReason(const char *why)
{
    stop();
    s_failure = why != nullptr ? why : "";
    setState(Failed);
}

const char *DsiLocalLink::failureText()
{
    return s_failure;
}

int DsiLocalLink::peerCount()
{
    if (s_isHost)
        return s_state == Hosting ? Wifi_MultiplayerGetNumClients() : 0;
    return s_state == Connected ? 1 : 0;
}

int DsiLocalLink::hostCount()
{
    return s_state == Scanning ? s_hostCount : 0;
}

bool DsiLocalLink::hostEntryAt(int index, HostEntry &out)
{
    if (s_state != Scanning || index < 0 || index >= s_hostCount)
        return false;
    out = s_hosts[index];
    return true;
}

bool DsiLocalLink::joinHost(int index)
{
    if (s_state != Scanning || index < 0 || index >= s_hostCount || !s_hosts[index].open)
        return false;
    s_failure = "";
    MC_LOG_INFO("lan", "guest: joining '%s'\n", s_hosts[index].ssid);
    Wifi_ConnectOpenAP(&s_hostAp[index]);
    setState(Joining);
    return true;
}

unsigned DsiLocalLink::peerMask()
{
    unsigned mask = 0;
    for (int i = 0; i < kMaxPeers; ++i)
        if (s_peer[i].up)
            mask |= 1u << i;
    return mask;
}

bool DsiLocalLink::streamReady(int peer)
{
    return peer >= 0 && peer < kMaxPeers && s_peer[peer].up;
}

std::size_t DsiLocalLink::streamWrite(int peer, const void *data, std::size_t length)
{
    return streamReady(peer) ? s_peer[peer].stream.write(data, length) : 0;
}

std::size_t DsiLocalLink::streamRead(int peer, void *out, std::size_t length)
{
    return streamReady(peer) ? s_peer[peer].stream.read(out, length) : 0;
}

std::size_t DsiLocalLink::streamFree(int peer)
{
    return streamReady(peer) ? s_peer[peer].stream.txFree() : 0;
}

std::size_t DsiLocalLink::streamBacklog(int peer)
{
    return streamReady(peer) ? s_peer[peer].stream.txBacklog() : 0;
}

unsigned DsiLocalLink::peerGeneration(int peer)
{
    return peer >= 0 && peer < kMaxPeers ? s_peer[peer].generation : 0;
}
