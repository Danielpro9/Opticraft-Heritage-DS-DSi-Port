#include <cstdio>
#include "platform/Log.h"
#include "DsiPacketStream.h"
#include "DsiLocalLink.h"
#include "DsiNetworkSocket.h"

#include <cerrno>

#include <sys/socket.h>
#include <nds/cothread.h>

std::streambuf::int_type DsiRecvStreamBuf::underflow()
{
    throw DsiPacketIncomplete();
}

std::streamsize DsiSendStreamBuf::xsputn(const char *s, std::streamsize n)
{
    if (n > 0)
    {
        const unsigned char *bytes = reinterpret_cast<const unsigned char *>(s);
        pending.insert(pending.end(), bytes, bytes + n);
    }
    return n;
}

std::streambuf::int_type DsiSendStreamBuf::overflow(int_type ch)
{
    if (traits_type::eq_int_type(ch, traits_type::eof()))
        return traits_type::not_eof(ch);
    pending.push_back(static_cast<unsigned char>(traits_type::to_char_type(ch)));
    return ch;
}

bool DsiSendStreamBuf::sendPending(int fd)
{
    if (fd < 0 || pending.empty())
        return true;

    if (fd == DsiNetworkSocket::kLinkFd)
    {
        const std::size_t accepted = DsiLocalLink::streamWrite(pending.data(), pending.size());
        if (accepted > 0)
            pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(accepted));
        return DsiLocalLink::streamReady();
    }

    const int sent = send(fd, pending.data(), pending.size(), 0);
    cothread_yield(); // let lwIP transmit now
    if (sent > 0)
    {
        {
            // The first bytes ever sent on a connection, in hex, so what the DS puts
            // on the wire can be read against the protocol.
            static unsigned s_loggedBytes = 0;
            if (DsiNetworkSocket::bytesSent() == 0)
                s_loggedBytes = 0;
            if (s_loggedBytes < 96)
            {
                char hex[3 * 48 + 1];
                const int n = sent < 48 ? sent : 48;
                for (int i = 0; i < n; ++i)
                    std::snprintf(hex + i * 3, 4, "%02x ", static_cast<unsigned>(pending[static_cast<std::size_t>(i)]));
                hex[n * 3] = '\0';
                MC_LOG_INFO("network", "DSi: sent %d bytes: %s\n", sent, hex);
                s_loggedBytes += static_cast<unsigned>(sent);
            }
        }
        DsiNetworkSocket::noteSent(static_cast<unsigned>(sent));
        pending.erase(pending.begin(), pending.begin() + sent);
        return true;
    }
    if (sent == 0)
        return true; // nothing accepted this call; try again next poll

    // EWOULDBLOCK/EAGAIN: the socket's send buffer is full right now, not a
    // real failure -- same "try again next poll" contract recvAvailable()
    // has on the read side.
    return errno == EWOULDBLOCK || errno == EAGAIN;
}
