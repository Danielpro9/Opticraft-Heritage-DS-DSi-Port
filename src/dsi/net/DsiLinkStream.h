#pragma once

// A reliable, ordered byte stream over an unreliable frame link (the DS
// wireless data frames used by DsiLocalLink). Pure logic -- no hardware, no
// allocation outside init() -- so it can be tested on a PC with a simulated
// lossy channel.
//
// Both ends are symmetric. Data goes out in frames of up to kPayload bytes,
// numbered with a 16-bit sequence; at most kWindow frames are unacknowledged
// at once. Every frame carries the sender's cumulative ACK ("next sequence I
// expect"). A frame that arrives ahead of the one expected (but inside the
// window) is kept and delivered once the gap is filled, so a lost or late frame
// costs one resend of that frame only -- the whole window used to be sent
// again, and 84% of what a console received in a real log (log 2dd01566) was
// such duplicates, airtime the radio did not have. A silent window is
// retransmitted (its oldest frame) after an RTO measured in milliseconds that
// backs off while the peer stays silent. The bytes that are waiting for an ACK
// stay in the transmit queue, which is therefore also the retransmit buffer.

#include <cstddef>
#include <cstdint>
#include <vector>

class DsiLinkStream
{
public:
    static constexpr std::size_t kPayload = 240; // small frames: little airtime, small receive slots
    static constexpr std::size_t kHeader = 8; // magic, flags, seq(2), ack(2), payload length(2)
    static constexpr std::size_t kFrameMax = kHeader + kPayload;
    static constexpr std::size_t kRadioSlack = 8; // trailing bytes the radio may append to a received frame
    static constexpr int kWindow = 8;
    static constexpr unsigned kRtoMin = 70;   // ms without progress before the first resend
    static constexpr unsigned kRtoMax = 700;  // ms, after repeated silence
    static constexpr int kDupAcks = 2;   // duplicate pure ACKs that trigger a fast resend

    // Sends one frame on the link. Returns false when the link cannot take it
    // right now (the frame is then retried on a later tick).
    typedef bool (*TxFn)(void *context, const std::uint8_t *frame, std::size_t length);

    void init(TxFn tx, void *context, std::size_t txCapacity, std::size_t rxCapacity);
    void release();
    void reset();

    // Application side.
    std::size_t write(const void *data, std::size_t length); // bytes accepted
    std::size_t txFree() const { return txCap - (txBuf.size() - txHead); }
    std::size_t txBacklog() const { return txBuf.size() - txHead; }
    std::size_t available() const { return rxBuf.size() - rxHead; }
    const std::uint8_t *peek() const { return rxBuf.data() + rxHead; }
    void consume(std::size_t count);
    std::size_t read(void *out, std::size_t length);

    // Link side.
    void onFrame(const std::uint8_t *frame, std::size_t length);
    // nowMs: any monotonic millisecond clock.
    void tick(unsigned nowMs);

    unsigned retransmits() const { return resendCount; }

    // Counters for the diagnostic log.
    struct Stats
    {
        unsigned framesIn = 0, framesOut = 0, badFrames = 0, dataBytesIn = 0, dataBytesOut = 0;
        unsigned txRefused = 0, duplicates = 0, outOfOrder = 0;
    };
    const Stats &stats() const { return counters; }
    int framesInFlight() const { return inflight; }
    std::uint16_t expectedSeq() const { return recvExpected; }
    std::uint16_t baseSeq() const { return sendBase; }

private:
    bool sendFrame(int slot, bool carriesData);
    std::size_t offsetOfSlot(int slot) const;
    void appendRx(const std::uint8_t *data, std::size_t len);
    void drainBuffered();

    TxFn txFn = nullptr;
    void *txContext = nullptr;
    std::size_t txCap = 0, rxCap = 0;

    std::vector<std::uint8_t> txBuf; // [txHead, size): unacked first, then unsent
    std::size_t txHead = 0;
    std::vector<std::uint8_t> rxBuf;
    std::size_t rxHead = 0;

    std::uint16_t sendBase = 0;    // sequence of the oldest unacked frame
    std::uint16_t recvExpected = 0;
    // Frames received ahead of the expected one, by seq % kWindow.
    std::uint8_t oooData[kWindow][kPayload];
    std::uint16_t oooLen[kWindow] = {};
    std::uint16_t oooSeq[kWindow] = {};
    bool oooHave[kWindow] = {};
    std::uint16_t lens[kWindow] = {}; // payload length per in-flight frame (ring from slotBase)
    int slotBase = 0;
    int inflight = 0;
    bool needAck = false;
    unsigned now = 0, lastProgress = 0, rto = kRtoMin;
    int dupAcks = 0;
    unsigned peerSack = 0; // bit k: the peer holds frame sendBase + k + 1 (from its ACKs)
    bool resendNow = false;
    unsigned resendCount = 0;
    Stats counters;
};
