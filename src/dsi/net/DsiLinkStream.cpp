#include "DsiLinkStream.h"

#include <cstring>

void DsiLinkStream::init(TxFn tx, void *context, std::size_t txCapacity, std::size_t rxCapacity)
{
    txFn = tx;
    txContext = context;
    txCap = txCapacity;
    rxCap = rxCapacity;
    txBuf.reserve(txCapacity);
    rxBuf.reserve(rxCapacity);
    reset();
}

void DsiLinkStream::release()
{
    std::vector<std::uint8_t>().swap(txBuf);
    std::vector<std::uint8_t>().swap(rxBuf);
    txHead = rxHead = 0;
    txFn = nullptr;
}

void DsiLinkStream::reset()
{
    txBuf.clear();
    rxBuf.clear();
    txHead = rxHead = 0;
    sendBase = recvExpected = 0;
    slotBase = inflight = 0;
    needAck = false;
    now = lastProgress = 0;
    rto = kRtoMin;
    dupAcks = 0;
    resendNow = false;
    resendCount = 0;
    peerSack = 0;
    for (int i = 0; i < kWindow; ++i)
    {
        oooHave[i] = false;
        oooLen[i] = 0;
    }
    counters = Stats();
}

std::size_t DsiLinkStream::write(const void *data, std::size_t length)
{
    const std::size_t room = txFree();
    if (length > room)
        length = room;
    if (length == 0)
        return 0;
    // Compact once the acknowledged prefix gets large, so the vector never
    // grows past its reservation.
    if (txHead > 0 && txBuf.size() + length > txCap)
    {
        txBuf.erase(txBuf.begin(), txBuf.begin() + static_cast<std::ptrdiff_t>(txHead));
        txHead = 0;
    }
    const std::uint8_t *bytes = static_cast<const std::uint8_t *>(data);
    txBuf.insert(txBuf.end(), bytes, bytes + length);
    return length;
}

void DsiLinkStream::consume(std::size_t count)
{
    rxHead += count;
    if (rxHead >= rxBuf.size())
    {
        rxBuf.clear();
        rxHead = 0;
    }
    else if (rxHead > 16384)
    {
        rxBuf.erase(rxBuf.begin(), rxBuf.begin() + static_cast<std::ptrdiff_t>(rxHead));
        rxHead = 0;
    }
}

std::size_t DsiLinkStream::read(void *out, std::size_t length)
{
    const std::size_t n = length < available() ? length : available();
    if (n != 0)
    {
        std::memcpy(out, peek(), n);
        consume(n);
    }
    return n;
}

std::size_t DsiLinkStream::offsetOfSlot(int slot) const
{
    std::size_t offset = 0;
    for (int i = 0; i < slot; ++i)
        offset += lens[(slotBase + i) % kWindow];
    return offset;
}

// slot: index within the in-flight window (0 = oldest). carriesData false
// sends a bare ACK.
bool DsiLinkStream::sendFrame(int slot, bool carriesData)
{
    std::uint8_t frame[kFrameMax];
    frame[0] = 0xC8;
    // Flags: bit 0 = carries data; bits 1-7 = which of the next seven frames
    // after the one expected are already here (bit k: recvExpected + k + 1).
    unsigned have = 0;
    for (int k = 1; k < kWindow; ++k)
    {
        const std::uint16_t want = static_cast<std::uint16_t>(recvExpected + k);
        const int s = want % kWindow;
        if (oooHave[s] && oooSeq[s] == want)
            have |= 1u << (k - 1);
    }
    frame[1] = static_cast<std::uint8_t>((carriesData ? 1 : 0) | (have << 1));
    const std::uint16_t seq = static_cast<std::uint16_t>(sendBase + slot);
    frame[2] = static_cast<std::uint8_t>(seq & 0xFF);
    frame[3] = static_cast<std::uint8_t>(seq >> 8);
    frame[4] = static_cast<std::uint8_t>(recvExpected & 0xFF);
    frame[5] = static_cast<std::uint8_t>(recvExpected >> 8);
    std::size_t payload = carriesData ? lens[(slotBase + slot) % kWindow] : 0;
    frame[6] = static_cast<std::uint8_t>(payload & 0xFF);
    frame[7] = static_cast<std::uint8_t>(payload >> 8);
    std::size_t length = kHeader;
    if (carriesData)
    {
        const std::size_t len = payload;
        std::memcpy(frame + kHeader, txBuf.data() + txHead + offsetOfSlot(slot), len);
        length += len;
    }
    const bool ok = txFn != nullptr && txFn(txContext, frame, length);
    if (ok)
    {
        ++counters.framesOut;
        counters.dataBytesOut += static_cast<unsigned>(payload);
    }
    else
        ++counters.txRefused;
    return ok;
}

void DsiLinkStream::onFrame(const std::uint8_t *frame, std::size_t length)
{
    if (length < kHeader || frame[0] != 0xC8)
    {
        ++counters.badFrames;
        return;
    }
    ++counters.framesIn;
    // The radio may hand frames over with trailing bytes (the 802.11 FCS):
    // only the length the sender wrote is payload.
    const std::size_t declared = static_cast<std::size_t>(frame[6] | (frame[7] << 8));
    if (kHeader + declared > length)
    {
        ++counters.badFrames;
        return;
    }
    length = kHeader + declared;
    const std::uint16_t seq = static_cast<std::uint16_t>(frame[2] | (frame[3] << 8));
    const std::uint16_t ack = static_cast<std::uint16_t>(frame[4] | (frame[5] << 8));

    // Cumulative ACK: free every frame before `ack`.
    const std::uint16_t acked = static_cast<std::uint16_t>(ack - sendBase);
    const unsigned peerHas = frame[1] >> 1; // frames after `ack` the peer already holds
    if (acked != 0 && acked <= inflight)
    {
        std::size_t bytes = 0;
        for (int i = 0; i < acked; ++i)
            bytes += lens[(slotBase + i) % kWindow];
        txHead += bytes;
        if (txHead >= txBuf.size())
        {
            txBuf.clear();
            txHead = 0;
        }
        slotBase = (slotBase + acked) % kWindow;
        inflight -= acked;
        sendBase = ack;
        lastProgress = now;
        rto = kRtoMin;
        dupAcks = 0;
        peerSack = peerHas;
    }
    else if (acked == 0 && inflight > 0 && !(frame[1] & 1))
    {
        peerSack |= peerHas;
        // A pure ACK that repeats what we already know: the peer is seeing
        // frames out of order, i.e. one went missing.
        if (++dupAcks >= kDupAcks)
        {
            resendNow = true;
            dupAcks = 0;
        }
    }

    if (acked == 0 && (frame[1] & 1))
        peerSack |= peerHas;
    if (frame[1] & 1)
    {
        const std::size_t len = length - kHeader;
        const std::uint16_t ahead = static_cast<std::uint16_t>(seq - recvExpected);
        if (ahead == 0)
        {
            if (len != 0 && available() + len <= rxCap)
            {
                appendRx(frame + kHeader, len);
                ++recvExpected;
                drainBuffered();
            }
        }
        else if (ahead < kWindow)
        {
            // Early: keep it until the gap before it is filled.
            ++counters.outOfOrder;
            const int slot = seq % kWindow;
            if (!oooHave[slot] && len != 0 && len <= kPayload)
            {
                std::memcpy(oooData[slot], frame + kHeader, len);
                oooLen[slot] = static_cast<std::uint16_t>(len);
                oooSeq[slot] = seq;
                oooHave[slot] = true;
            }
        }
        else if (static_cast<std::uint16_t>(recvExpected - seq) < 0x8000)
            ++counters.duplicates;
        else
            ++counters.outOfOrder;
        needAck = true; // in order, duplicate or ahead: always say what we expect
    }
}

void DsiLinkStream::appendRx(const std::uint8_t *data, std::size_t len)
{
    if (rxHead > 0 && rxBuf.size() + len > rxCap)
    {
        rxBuf.erase(rxBuf.begin(), rxBuf.begin() + static_cast<std::ptrdiff_t>(rxHead));
        rxHead = 0;
    }
    rxBuf.insert(rxBuf.end(), data, data + len);
    counters.dataBytesIn += static_cast<unsigned>(len);
}

// After the expected frame arrived: deliver the ones that were waiting behind it.
void DsiLinkStream::drainBuffered()
{
    for (;;)
    {
        const int slot = recvExpected % kWindow;
        if (!oooHave[slot] || oooSeq[slot] != recvExpected)
            break;
        const std::size_t len = oooLen[slot];
        if (available() + len > rxCap)
            break;
        appendRx(oooData[slot], len);
        oooHave[slot] = false;
        ++recvExpected;
    }
}

void DsiLinkStream::tick(unsigned nowMs)
{
    now = nowMs;
    bool sent = false;

    if (inflight > 0 && (resendNow || now - lastProgress >= rto))
    {
        if (!resendNow)
            rto = rto * 2 > kRtoMax ? kRtoMax : rto * 2; // silence: back off
        resendNow = false;
        // Every frame the peer has not said it holds: the oldest one always (it is
        // the gap), and the ones after it that its ACKs did not list. What it
        // already has is not sent again.
        for (int i = 0; i < inflight; ++i)
        {
            if (i > 0 && (peerSack >> (i - 1) & 1u))
                continue;
            if (!sendFrame(i, true))
                break;
            sent = true;
        }
        ++resendCount;
        lastProgress = now;
    }

    while (inflight < kWindow)
    {
        const std::size_t unsent = txBuf.size() - txHead - offsetOfSlot(inflight);
        if (unsent == 0)
            break;
        const std::size_t len = unsent < kPayload ? unsent : kPayload;
        lens[(slotBase + inflight) % kWindow] = static_cast<std::uint16_t>(len);
        if (!sendFrame(inflight, true))
            break; // link busy: the slot is not taken, try again next tick
        if (inflight == 0)
            lastProgress = now;
        ++inflight;
        sent = true;
    }

    if (needAck && !sent)
    {
        if (sendFrame(0, false))
            needAck = false;
    }
    else if (sent)
        needAck = false; // every data frame carries the ACK
}
