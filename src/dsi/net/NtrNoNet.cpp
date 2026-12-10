// Plain DS (DSI_NTR_BUILD): the LAN/Wi-Fi code is not in the 4 MB image
// (Makefile.game leaves src/dsi/net/Dsi*.cpp out). The calls the shared game
// code still makes land here and do nothing; no menu reaches the network.
#if defined(DSI_NTR_BUILD) && !defined(DSI_NTR_NET)

#include "dsi/net/DsiLanHooks.h"
#include "dsi/net/DsiLanSync.h"
#include "dsi/net/DsiLocalLink.h"
#include "dsi/net/DsiNetworkSocket.h"
#include "dsi/net/DsiPacketStream.h"

bool g_dsiLanSuppressSpawns = false;
void (*g_dsiLanEntitySpawned)(Entity *) = nullptr;
bool (*g_dsiLanMirrorAttacked)(EntityLiving *, Entity *, int) = nullptr;
void (*g_dsiLanItemPickedUp)(EntityItem *) = nullptr;
void (*g_dsiLanBodyHurt)(EntityOtherPlayerMP *, Entity *, int) = nullptr;

void DsiLocalLink::stop() {}
void DsiLocalLink::tick() {}
void DsiLocalLink::service() {}
DsiLocalLink::State DsiLocalLink::state() { return Off; }
bool DsiLocalLink::isHost() { return false; }
int DsiLocalLink::peerCount() { return 0; }

void DsiLanSync::tick(Minecraft *) {}
void DsiLanSync::afterTick(Minecraft *) {}
void DsiLanSync::frame() {}
void DsiLanSync::onLeavingWorld(World *, bool) {}
bool DsiLanSync::peerConnected() { return false; }
void DsiLanSync::localSaid(const std::string &) {}

bool DsiNetworkSocket::connect(const std::string &, int) { return false; }
void DsiNetworkSocket::close() {}
bool DsiNetworkSocket::recvAvailable(std::vector<byte_t> &) { return false; }
void DsiNetworkSocket::releaseWifi() {}
std::string DsiNetworkSocket::lastError() { return "no network on this build"; }
unsigned DsiNetworkSocket::bytesSent() { return 0; }
unsigned DsiNetworkSocket::bytesReceived() { return 0; }

DsiRecvStreamBuf::int_type DsiRecvStreamBuf::underflow() { return traits_type::eof(); }
std::streamsize DsiSendStreamBuf::xsputn(const char *, std::streamsize n) { return n; }
DsiSendStreamBuf::int_type DsiSendStreamBuf::overflow(int_type ch) { return ch; }
bool DsiSendStreamBuf::sendPending(int) { return false; }

#endif
