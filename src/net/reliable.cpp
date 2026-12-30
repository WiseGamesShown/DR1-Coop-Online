// Session's reliable ordered channel and large transfers (see session.h).
//
// Each reliable message travels as Rel(sequence, message) and is resent after a round trip and a half until
// a RelAck covers it, waiting twice as long after each resend (up to kRelMaxWaitMs: a stalled receiver does
// not get a storm of copies), except the oldest. The receiver keeps out-of-order arrivals (up to kRelWindow ahead) and hands messages
// to the normal handlers strictly in sequence. A blob is a series of BlobChunk messages on that channel.
// Sends beyond the window wait in a queue (relQ_). A message whose receive queue is full is not consumed:
// delivery stops there, the ack does not cover it, and it is handed over once the game has taken some.
#include "session.h"

#include <string.h>

namespace net {

constexpr int kRelResendBudget = 64;    // resends per Poll
constexpr uint32_t kRelMaxWaitMs = 2000;
constexpr int kBlobChunksPerPoll = 24;  // new blob packets per Poll (about 1.6 MB/s at 60 fps)
// A blob may fill the window only up to here: the rest stays free for gameplay messages (deaths, rosters), which
// SendReliable would otherwise refuse while a save transfer waits for acks. They still arrive in order behind
// the pieces already sent.
constexpr uint32_t kRelBlobWindow = kRelWindow - 96;

static bool RelInnerAllowed(uint8_t type)
{
    return type == uint8_t(Msg::BlobChunk) || type >= uint8_t(Msg::Input);  // gameplay messages and blobs
}

void Session::ResetReliable()
{
    for (uint32_t i = 0; i < kRelWindow; ++i) relOut_[i].used = relIn_[i].used = false;
    relNextSeq_ = relOldest_ = relExpect_ = 1;
    relHeldSeq_ = 0;
    relAckDue_ = false;
    relQHead_ = relQCount_ = 0;  // (lost with the session, like everything not yet acknowledged)
    delete[] blobOut_;
    blobOut_ = nullptr;
    blobOutId_ = blobOutLen_ = blobOutSent_ = blobOutLastSeq_ = 0;
    blobInId_ = blobInTotal_ = blobInGot_ = 0;
    delete[] blobIn_;
    blobIn_ = nullptr;
    for (int i = 0; i < blobDoneCount_; ++i) delete[] blobDone_[i].data;
    blobDoneCount_ = 0;
    clock_.ResetClock();
}

static size_t EncodeRel(uint8_t* buf, size_t cap, uint32_t seq, const uint8_t* msg, size_t len)
{
    Writer w(buf, cap);
    w.u8(uint8_t(Msg::Rel));
    w.u32(seq);
    w.bytes(msg, len);
    return w.ok() ? w.size() : 0;
}

bool Session::SendReliable(const uint8_t* msg, size_t len)
{
    if (state_ != State::Connected || len == 0 || len > kMaxRelMsg || !RelInnerAllowed(msg[0])) return false;
    if (relQCount_ == 0 && relNextSeq_ - relOldest_ < kRelWindow) {
        SendRelNow(msg, len);
        return true;
    }
    if (relQCount_ == kRelQueue) {
        if (nowMs_ - relQFullLogMs_ >= 2000) {
            relQFullLogMs_ = nowMs_;
            log_("net: reliable send queue full (%u waiting for acks); message type %u DROPPED", ReliablePending(), msg[0]);
        }
        return false;
    }
    RelQueued& q = relQ_[(relQHead_ + relQCount_++) % kRelQueue];
    q.len = static_cast<uint16_t>(len);
    memcpy(q.data, msg, len);
    ++relQueuedTotal_;
    return true;
}

void Session::SendRelNow(const uint8_t* msg, size_t len)
{
    uint32_t seq = relNextSeq_++;
    RelSlot& sl = relOut_[seq % kRelWindow];
    sl.used = true;
    sl.seq = seq;
    sl.len = static_cast<uint16_t>(len);
    memcpy(sl.data, msg, len);
    sl.sentMs = nowMs_;
    sl.resends = 0;
    uint8_t buf[kMaxPayload];
    if (size_t n = EncodeRel(buf, sizeof(buf), seq, sl.data, sl.len)) SendSealed(buf, n);  // a loss is resent
}

void Session::PollReliable(uint32_t nowMs)
{
    if (state_ != State::Connected) return;
    DeliverRel(nowMs);  // (held messages, once the game has made room)
    if (state_ != State::Connected) return;
    while (relQCount_ && relNextSeq_ - relOldest_ < kRelWindow) {  // queued sends, in order, as acks free the window
        const RelQueued& q = relQ_[relQHead_];
        SendRelNow(q.data, q.len);
        relQHead_ = (relQHead_ + 1) % kRelQueue;
        --relQCount_;
    }
    // Blob pieces only behind the queued sends (in order), and only up to kRelBlobWindow.
    for (int i = 0; i < kBlobChunksPerPoll && blobOut_ && !relQCount_ && relNextSeq_ - relOldest_ < kRelBlobWindow; ++i) {
        BlobChunk c;
        c.id = blobOutId_;
        c.total = blobOutLen_;
        c.offset = blobOutSent_;
        uint32_t left = blobOutLen_ - blobOutSent_;
        c.len = static_cast<uint16_t>(left < kBlobChunk ? left : kBlobChunk);
        c.data = blobOut_ + blobOutSent_;
        uint8_t buf[kMaxRelMsg];
        Writer w(buf, sizeof(buf));
        Encode(w, c);
        if (!w.ok()) break;
        SendRelNow(buf, w.size());
        blobOutSent_ += c.len;
        if (blobOutSent_ >= blobOutLen_) {
            delete[] blobOut_;
            blobOut_ = nullptr;
            blobOutLastSeq_ = relNextSeq_ - 1;
        }
    }
    uint32_t rto = rttMs_ ? rttMs_ + rttMs_ / 2 + 30 : 200;
    if (rto < 80) rto = 80;
    if (rto > 1000) rto = 1000;
    int budget = kRelResendBudget;
    for (uint32_t q = relOldest_; q != relNextSeq_ && budget > 0; ++q) {
        RelSlot& sl = relOut_[q % kRelWindow];
        // The oldest holds up everything after it at the receiver: it alone goes again every round trip and a half.
        uint32_t wait = q == relOldest_ ? rto : rto << (sl.resends < 4 ? sl.resends : 4);
        if (wait > kRelMaxWaitMs) wait = kRelMaxWaitMs;
        if (!sl.used || nowMs - sl.sentMs < wait) continue;
        uint8_t buf[kMaxPayload];
        if (size_t n = EncodeRel(buf, sizeof(buf), sl.seq, sl.data, sl.len)) SendSealed(buf, n);
        sl.sentMs = nowMs;
        if (sl.resends < 255) ++sl.resends;
        --budget;
    }
    if (relAckDue_) {
        relAckDue_ = false;
        uint32_t bits = 0;  // bit i: sequence relExpect_ + 1 + i is here (relExpect_ itself is not)
        for (uint32_t i = 0; i < 32; ++i) {
            const RelSlot& sl = relIn_[(relExpect_ + 1 + i) % kRelWindow];
            if (sl.used && sl.seq == relExpect_ + 1 + i) bits |= 1u << i;
        }
        uint8_t buf[16];
        Writer w(buf, sizeof(buf));
        w.u8(uint8_t(Msg::RelAck));
        w.u32(relExpect_ - 1);
        w.u32(bits);
        SendSealed(buf, w.size());
    }
}

void Session::HandleRel(Reader& r, const uint8_t* payload, size_t len, uint32_t nowMs)
{
    uint32_t seq = r.u32();
    if (!r.ok() || len <= 5 || len - 5 > kMaxRelMsg) return;
    relAckDue_ = true;
    if (seq < relExpect_ && TestFault(kFaultDupDelivery) && RelInnerAllowed(payload[5]) &&
        payload[5] != uint8_t(Msg::BlobChunk)) {  // (a test fault: a duplicate handed over again)
        inRelDelivery_ = true;
        HandleSealed(payload + 5, len - 5, nowMs);
        inRelDelivery_ = false;
    }
    if (seq < relExpect_ || seq - relExpect_ >= kRelWindow) return;  // a duplicate, or beyond the window
    RelSlot& in = relIn_[seq % kRelWindow];
    if (in.used) return;
    in.used = true;
    in.seq = seq;
    in.len = static_cast<uint16_t>(len - 5);
    memcpy(in.data, payload + 5, in.len);
    DeliverRel(nowMs);
}

void Session::DeliverRel(uint32_t nowMs)
{
    for (;;) {
        RelSlot& sl = relIn_[relExpect_ % kRelWindow];
        if (!sl.used || sl.seq != relExpect_) break;
        uint8_t msg[kMaxRelMsg];
        size_t n = sl.len;
        memcpy(msg, sl.data, n);
        bool taken = true;
        if (!RelInnerAllowed(msg[0])) {
        } else if (msg[0] == uint8_t(Msg::BlobChunk)) {
            HandleBlob(msg, n);
        } else {
            inRelDelivery_ = true;
            taken = HandleSealed(msg, n, nowMs);
            inRelDelivery_ = false;
        }
        if (state_ != State::Connected) return;
        if (TestFault(kFaultDropFull)) taken = true;  // (a test fault: acknowledged, then dropped)
        if (!taken) {  // its queue is full: keep it (unacknowledged) and everything after it
            if (relHeldSeq_ != relExpect_) ++relHeld_;  // (each held message counted once, not each try)
            relHeldSeq_ = relExpect_;
            if (nowMs - relHeldLogMs_ >= 2000) {
                relHeldLogMs_ = nowMs;
                log_("net: the game has not taken its type %u messages yet (queue full); holding delivery", msg[0]);
            }
            break;
        }
        sl.used = false;
        ++relExpect_;
        relAckDue_ = true;
    }
}

void Session::HandleRelAck(Reader& r)
{
    uint32_t upTo = r.u32();
    uint32_t bits = r.u32();
    if (!r.done() || upTo >= relNextSeq_) return;  // malformed, or acknowledges something never sent
    for (uint32_t q = relOldest_; q <= upTo && q != relNextSeq_; ++q) relOut_[q % kRelWindow].used = false;
    for (uint32_t i = 0; i < 32; ++i) {
        uint32_t q = upTo + 2 + i;
        if ((bits >> i & 1) && q >= relOldest_ && q < relNextSeq_ && relOut_[q % kRelWindow].seq == q)
            relOut_[q % kRelWindow].used = false;
    }
    while (relOldest_ != relNextSeq_ && !relOut_[relOldest_ % kRelWindow].used) ++relOldest_;
    // (everything up to the last piece acknowledged: the receiver has handed over the whole transfer)
    if (blobOutLastSeq_ && relOldest_ > blobOutLastSeq_) blobOutLastSeq_ = 0;
}

bool Session::SendBlob(uint32_t id, const uint8_t* data, size_t len)
{
    if (state_ != State::Connected || BlobSending() || id == 0 || len == 0 || len > kMaxBlob) return false;
    blobOut_ = new uint8_t[len];
    memcpy(blobOut_, data, len);
    blobOutId_ = id;
    blobOutLen_ = static_cast<uint32_t>(len);
    blobOutSent_ = 0;
    return true;
}

void Session::HandleBlob(const uint8_t* msg, size_t len)
{
    Reader r(msg + 1, len - 1);
    BlobChunk c;
    if (!Decode(r, c, msg, len)) return;
    if (!blobIn_ || c.id != blobInId_ || c.total != blobInTotal_) {  // a new transfer
        if (c.offset != 0) return;
        delete[] blobIn_;  // (an unfinished one: its sender started another, so it will not finish)
        blobIn_ = new uint8_t[c.total];
        blobInId_ = c.id;
        blobInTotal_ = c.total;
        blobInGot_ = 0;
    }
    if (c.offset != blobInGot_) return;  // ordered: pieces come in sequence
    memcpy(blobIn_ + c.offset, c.data, c.len);
    blobInGot_ += c.len;
    if (blobInGot_ < blobInTotal_) return;
    if (blobDoneCount_ == kBlobDoneQueue) {  // nobody is taking them: the oldest goes
        delete[] blobDone_[0].data;
        memmove(blobDone_, blobDone_ + 1, sizeof(blobDone_[0]) * (kBlobDoneQueue - 1));
        --blobDoneCount_;
    }
    blobDone_[blobDoneCount_++] = {blobInId_, blobInTotal_, blobIn_};
    blobIn_ = nullptr;  // handed to the queue; a later piece with this id would start over (cannot happen: sent once)
}

bool Session::TakeBlob(uint32_t* id, const uint8_t** data, size_t* len)
{
    if (!blobDoneCount_) return false;
    delete[] blobTaken_;
    blobTaken_ = blobDone_[0].data;
    *id = blobDone_[0].id;
    *data = blobTaken_;
    *len = blobDone_[0].len;
    memmove(blobDone_, blobDone_ + 1, sizeof(blobDone_[0]) * (kBlobDoneQueue - 1));
    --blobDoneCount_;
    return true;
}

}  // namespace net
