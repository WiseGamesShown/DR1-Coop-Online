// A slower, lossy link made from a fast one, for tests: every packet this end sends is held a set delay plus a random
// jitter, or lost. Development builds only: drcoop.cpp includes this only outside the public build ([Test] NetDelay,
// NetJitter, NetLoss and the NETLAG step), the tests and the bot include it directly; the session only knows the
// generic SessionConfig::wrapTransport hook. Standard library only.
//
// LagTransport wraps the session's transport, so everything the session sends (handshake, acks, resends, pings) goes
// through the queue as it would through a real link: the reliable layer, its resends and the round trip all see it.
// Two jitter modes. Ordered (the default): the queue is first in, first out, a packet never leaves before one sent
// earlier, as a slow link's queue does; with frequent packets the applied delay drifts toward delay + jitter (each
// waits for the one before), almost constant: it measures latency. Reorder: each packet leaves when its own time comes,
// so the delay really varies and packets may overtake each other: it measures variance (late samples, extrapolation).
// The tally reports the delay actually applied.
#pragma once
#include "transport.h"  // winsock2.h first
#include "wire.h"

#include <new>
#include <string.h>

namespace net {

class LagQueue {
public:
    // Packets held at most: the zombie sends have no cap since 12-07, and a crowd of 500 near the Franks is up to about
    // 450-600 packets a second; at the longest delay and jitter (1.5 s) that is up to 900 held.
    static constexpr int      kSlots = 1024;
    static constexpr uint32_t kMaxDelayMs = 1000, kMaxJitterMs = 500, kMaxLossPm = 500;
    enum class Fate { Now, Queued, Lost, Full };
    // Since the last TakeWindow: packets offered, held, lost to the loss draw, lost to a full queue, sent on at their
    // time, sent before it (a close: Pop with all); the delay those sent at their time were held (min / sum / max over
    // `sent`); the queue now and its peak.
    struct Window {
        uint32_t offered = 0, delayed = 0, lost = 0, full = 0, sent = 0, early = 0;
        uint32_t minMs = 0, maxMs = 0;
        uint64_t sumMs = 0;
        uint32_t queuedNow = 0, queuedMax = 0;
    };

    explicit LagQueue(uint32_t seed = 0x2545F491u) : rng_(seed ? seed : 1) {}
    ~LagQueue() { delete[] slots_; }
    LagQueue(const LagQueue&) = delete;
    LagQueue& operator=(const LagQueue&) = delete;

    // Clamped to the limits above. Held packets keep their times: in the ordered mode a lower delay or off drains
    // behind them. reorder: each packet leaves at its own time (the mode applies to the packets held too).
    void Set(uint32_t delayMs, uint32_t jitterMs, uint32_t lossPm, bool reorder = false)
    {
        delay_ = delayMs < kMaxDelayMs ? delayMs : kMaxDelayMs;
        jitter_ = jitterMs < kMaxJitterMs ? jitterMs : kMaxJitterMs;
        loss_ = lossPm < kMaxLossPm ? lossPm : kMaxLossPm;
        reorder_ = reorder;
    }
    uint32_t DelayMs() const { return delay_; }
    uint32_t JitterMs() const { return jitter_; }
    uint32_t LossPm() const { return loss_; }
    bool Reorder() const { return reorder_; }
    bool On() const { return delay_ || jitter_ || loss_; }
    int  Queued() const { return count_; }
    // The queue's memory once allocated (on the first held packet; kept until the object goes): fixed, kSlots packets.
    static constexpr size_t BytesHeld() { return kSlots * sizeof(Slot); }

    // One outgoing packet at nowMs. Now: send it at once (no delay set and nothing held, after the loss draw); Queued:
    // copied, it leaves through Pop; Lost: the loss draw; Full: kSlots are held (lost too, counted apart).
    Fate Offer(uint32_t nowMs, const PeerAddr& to, const uint8_t* data, size_t len)
    {
        ++w_.offered;
        if (!On() && !count_) return Fate::Now;
        if (loss_ && Rand() % 1000 < loss_) {
            ++w_.lost;
            return Fate::Lost;
        }
        if (!delay_ && !jitter_ && !count_) return Fate::Now;
        if (len > kMaxPacket) return Fate::Now;  // (the transport refuses it as it would anyway)
        if (span_ == kSlots || (!slots_ && !(slots_ = new (std::nothrow) Slot[kSlots]))) {
            ++w_.full;
            return Fate::Full;
        }
        Slot& s = slots_[(head_ + span_) % kSlots];
        s.due = nowMs + delay_ + (jitter_ ? Rand() % (jitter_ + 1) : 0);
        s.at = nowMs;
        s.to = to;
        s.len = static_cast<uint16_t>(len);
        s.gone = false;
        memcpy(s.bytes, data, len);
        ++span_;
        ++count_;
        ++w_.delayed;
        if (static_cast<uint32_t>(count_) > w_.queuedMax) w_.queuedMax = static_cast<uint32_t>(count_);
        return Fate::Queued;
    }

    // A held packet whose time has come at nowMs, removed; out holds kMaxPacket bytes. Ordered: only the oldest is
    // looked at, so a packet whose own time came earlier still waits for the ones sent before it. Reorder: the one due
    // first (of equal times, the one sent first). all: the oldest at once, due or not (a close: in the order sent).
    bool Pop(uint32_t nowMs, bool all, PeerAddr* to, uint8_t* out, size_t* len)
    {
        if (!count_) return false;
        int at = 0;  // (from head_, which is never a gone slot)
        if (reorder_ && !all)
            for (int i = 1; i < span_; ++i) {
                const Slot& c = slots_[(head_ + i) % kSlots];
                if (!c.gone && static_cast<int32_t>(c.due - slots_[(head_ + at) % kSlots].due) < 0) at = i;
            }
        Slot& s = slots_[(head_ + at) % kSlots];
        const bool due = static_cast<int32_t>(nowMs - s.due) >= 0;
        if (!all && !due) return false;
        *to = s.to;
        *len = s.len;
        memcpy(out, s.bytes, s.len);
        if (due) {
            const int32_t held = static_cast<int32_t>(nowMs - s.at);
            const uint32_t ms = held > 0 ? static_cast<uint32_t>(held) : 0;  // (a clock that went back)
            if (!w_.sent || ms < w_.minMs) w_.minMs = ms;
            if (ms > w_.maxMs) w_.maxMs = ms;
            w_.sumMs += ms;
            ++w_.sent;
        } else {
            ++w_.early;  // (not in the held times: they would read below the delay set)
        }
        s.gone = true;
        --count_;
        while (span_ && slots_[head_].gone) {  // (a reordered pop leaves gone slots behind the oldest)
            head_ = (head_ + 1) % kSlots;
            --span_;
        }
        return true;
    }

    Window TakeWindow()
    {
        Window w = w_;
        w.queuedNow = static_cast<uint32_t>(count_);
        w_ = Window();
        w_.queuedMax = static_cast<uint32_t>(count_);
        return w;
    }

private:
    struct Slot {
        uint32_t due, at;
        PeerAddr to;
        uint16_t len;
        bool     gone;  // sent already (reorder mode), its slot freed once the ones before it go
        uint8_t  bytes[kMaxPacket];
    };
    uint32_t Rand()
    {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return rng_;
    }

    uint32_t delay_ = 0, jitter_ = 0, loss_ = 0;
    bool     reorder_ = false;
    uint32_t rng_;
    Slot*    slots_ = nullptr;
    // A ring in the order sent: span_ slots from head_ in use, count_ of them still held (the rest gone: reorder mode).
    // At most kSlots in use: in reorder mode a slow packet keeps the slots of those that overtook it until it goes.
    int      head_ = 0, span_ = 0, count_ = 0;
    Window   w_;
};

// The NETLAG step's text after its name: <delay ms>[_<jitter ms>[_<loss per thousand>[_<mode>]]] (missing parts 0),
// each within LagQueue's limits; mode 0 = order kept, 1 = each packet at its own time (reorder). False (outputs
// untouched): anything else.
inline bool ParseLagStep(const char* s, uint32_t* delayMs, uint32_t* jitterMs, uint32_t* lossPm, bool* reorder)
{
    uint32_t v[4] = {};
    const uint32_t lim[4] = {LagQueue::kMaxDelayMs, LagQueue::kMaxJitterMs, LagQueue::kMaxLossPm, 1};
    for (int i = 0; i < 4; ++i) {
        if (*s < '0' || *s > '9') return false;
        for (; *s >= '0' && *s <= '9'; ++s) {
            v[i] = v[i] * 10 + static_cast<uint32_t>(*s - '0');
            if (v[i] > lim[i]) return false;
        }
        if (!*s) break;
        if (*s != '_' || i == 3) return false;
        ++s;
    }
    *delayMs = v[0];
    *jitterMs = v[1];
    *lossPm = v[2];
    *reorder = v[3] != 0;
    return true;
}

// The session's transport behind a LagQueue (SessionConfig::wrapTransport = LagTransport::Wrap, wrapCtx = the queue).
// The queue outlives the transport (a Restart makes a new one); held packets leave on the session's Poll (Tick) and
// all at once when the transport closes (the goodbye too), as before the link went.
class LagTransport final : public Transport {
public:
    LagTransport(LagQueue* q, Transport* inner) : q_(q), inner_(inner) {}
    ~LagTransport() override
    {
        Flush(now_, true);
        delete inner_;
    }
    static Transport* Wrap(void* ctx, Transport* inner) { return new LagTransport(static_cast<LagQueue*>(ctx), inner); }

    void Close() override
    {
        Flush(now_, true);
        inner_->Close();
    }
    void Tick(uint32_t nowMs) override
    {
        now_ = nowMs;
        ticked_ = true;
        inner_->Tick(nowMs);
        Flush(nowMs, false);
    }
    bool Send(const PeerAddr& to, const uint8_t* data, size_t len) override
    {
        if (!ticked_) return inner_->Send(to, data, len);  // (no clock yet: nothing is held before the first Poll)
        switch (q_->Offer(now_, to, data, len)) {
        case LagQueue::Fate::Now: return inner_->Send(to, data, len);
        default: return true;  // held, or lost on the way (counts as sent)
        }
    }
    int Recv(uint8_t* buf, size_t cap, PeerAddr* from) override { return inner_->Recv(buf, cap, from); }
    void Describe(const PeerAddr& a, char* out, size_t cap) const override { inner_->Describe(a, out, cap); }
    void Status(char* out, size_t cap) const override { inner_->Status(out, cap); }
    uint64_t Admitting(uint32_t* sinceMs) const override { return inner_->Admitting(sinceMs); }
    void Admitted() override { inner_->Admitted(); }
    void Silent() override { inner_->Silent(); }

private:
    void Flush(uint32_t nowMs, bool all)
    {
        PeerAddr to;
        uint8_t  b[kMaxPacket];
        size_t   n = 0;
        while (q_->Pop(nowMs, all, &to, b, &n)) inner_->Send(to, b, n);
    }

    LagQueue*  q_;
    Transport* inner_;
    uint32_t   now_ = 0;
    bool       ticked_ = false;
};

}  // namespace net
