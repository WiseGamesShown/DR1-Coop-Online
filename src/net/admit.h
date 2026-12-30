// A Steam host with no SteamPeer: who gets the one partner place. Steam tells us who asks for a P2P session
// (P2PSessionRequest); the transport listens to one asker at a time, and the session's password check decides. Pure
// (a fake clock in the tests), standard library only; SteamTransport holds one under a lock (the ask comes from
// Steam's callback).
//
// - Asks wait first in, first out (a repeat ask keeps its place); one not repeated for kAskKeepMs is stale (Steam may
//   not tell us again, so an ask is kept that long). A full queue drops its oldest non-friend's ask for a new one.
//   Times are the session's clock, taken when Take first sees an ask (Steam's callback has no clock of ours).
// - Age, each Poll of the host's transport (a place taken or not): asks seen for the first time get their time, stale
//   ones go, so a friend who asked once during a long session is not the first taken after it.
// - Take: for kRejoinHoldMs after the partner who passed the check left, only he is taken, and only while he is still
//   a Steam friend (a reload's rejoin); that one take ends the hold. Otherwise the oldest fresh ask whose asker is a
//   Steam friend and not cooling down. A stranger's ask is dropped at once (counted): he never gets a session, which
//   would show him that a game is here.
// - The one taken has kAdmitMs to complete the password check (Session::Poll, AdmitExpired). One refused, or who said
//   his Hello but did not complete the check, waits kCoolMs before he is taken again (Release, AskEnd::Refused), so a
//   friend with the wrong password costs the host one check per kCoolMs and the next asker goes first. One dropped
//   before his first Hello reached us (a slow Steam route) is not cooled: his next ask queues him at the back
//   (AskEnd::Silent). One who completed it (a partner who later left) is not cooled.
#pragma once
#include <stdint.h>

namespace net {

// How the asker taken left the place (AdmitQueue::Release).
enum class AskEnd : uint8_t {
    Passed,   // he completed the password check (the rejoin hold starts)
    Refused,  // refused, or he said his Hello and did not complete the check in time: cooled kCoolMs
    Silent,   // dropped before his first Hello reached us: not cooled (his next ask queues him at the back)
};

class AdmitQueue {
public:
    static constexpr int      kAsks = 8, kCools = 8;
    static constexpr uint32_t kAskKeepMs = 60000;  // (Steam may not repeat an unanswered ask)
    static constexpr uint32_t kCoolMs = 30000;
    static constexpr uint32_t kRejoinHoldMs = 10000;  // (a guest's live reload is back within it; the host's rejoin
                                                      // window is 30 s)
    struct Stats {
        uint32_t asks = 0;       // asks from Steam (repeats included)
        uint32_t taken = 0;      // friends taken for the password check
        uint32_t strangers = 0;  // asks of non-friends dropped
        uint32_t cooled = 0;     // asks passed over while their asker was cooling down
        uint32_t stale = 0;      // asks dropped as stale
        uint32_t full = 0;       // asks lost to a full queue (kAsks waiting, all friends')
        uint32_t released = 0;   // taken ones that went without completing the check (cooled)
        uint32_t silent = 0;     // taken ones dropped before their first Hello reached us (not cooled)
    };

    // An ask (0 ids are ignored). With kAsks waiting, the oldest ask of a non-friend makes room (counted a stranger's),
    // so strangers' asks never cost a friend his; if all waiting are friends', this one is lost (counted full).
    // isFriend is asked only then.
    template <class IsFriend>
    void Ask(uint64_t id, IsFriend isFriend)
    {
        if (!id) return;
        ++stats_.asks;
        for (int i = 0; i < count_; ++i)
            if (asks_[i].id == id) {
                asks_[i].fresh = true;
                asks_[i].coolCounted = false;
                return;
            }
        if (count_ == kAsks) {
            int out = 0;
            while (out < count_ && isFriend(asks_[out].id)) ++out;
            if (out == count_) {
                ++stats_.full;
                return;
            }
            ++stats_.strangers;
            Remove(out);
        }
        asks_[count_++] = {id, 0, true, false};
    }

    // Asks seen for the first time get nowMs; those not repeated for kAskKeepMs go (counted stale).
    void Age(uint32_t nowMs)
    {
        for (int i = 0; i < count_;) {
            if (asks_[i].fresh) {  // (asked since the last look: its time starts now)
                asks_[i].fresh = false;
                asks_[i].lastMs = nowMs;
            }
            if (nowMs - asks_[i].lastMs > kAskKeepMs) {
                ++stats_.stale;
                Remove(i);
                continue;
            }
            ++i;
        }
    }

    // The next asker to check (0: none): during the rejoin hold the partner who passed (a friend still) or nobody,
    // else the oldest fresh ask of a friend who is not cooling down. Stale asks and strangers' leave the queue; a
    // cooling friend's stays (his turn comes when his cooldown ends).
    template <class IsFriend>
    uint64_t Take(uint32_t nowMs, IsFriend isFriend)
    {
        Age(nowMs);
        if (passed_ && static_cast<int32_t>(nowMs - holdUntil_) >= 0) passed_ = 0;  // (the hold is over)
        for (int i = 0; passed_ && i < count_; ++i)
            if (asks_[i].id == passed_) {  // (back within the hold: he passed, so he is not cooling)
                const uint64_t id = passed_;
                Remove(i);
                passed_ = 0;  // (this take ends the hold: from here on he is one asker among the others)
                if (!isFriend(id)) {
                    ++stats_.strangers;
                    break;
                }
                ++stats_.taken;
                return id;
            }
        if (passed_) return 0;  // (the place kept for him)
        for (int i = 0; i < count_;) {
            const Entry e = asks_[i];
            if (Cooling(e.id, nowMs)) {
                if (!e.coolCounted) ++stats_.cooled;  // (once per ask, not per look)
                asks_[i].coolCounted = true;
                ++i;
                continue;
            }
            Remove(i);
            if (!isFriend(e.id)) {
                ++stats_.strangers;
                continue;
            }
            ++stats_.taken;
            return e.id;
        }
        return 0;
    }

    // The one taken went (dropped, refused, or the session closed), as `how` says.
    void Release(uint64_t id, AskEnd how, uint32_t nowMs)
    {
        if (!id) return;
        if (how == AskEnd::Passed) {
            passed_ = id;
            holdUntil_ = nowMs + kRejoinHoldMs;
            return;
        }
        if (how == AskEnd::Silent) {
            ++stats_.silent;
            return;
        }
        ++stats_.released;
        int slot = -1;  // (his own entry, else a free or ended one, else the one that ends first)
        for (int i = 0; i < kCools && slot < 0; ++i)
            if (cools_[i].id == id) slot = i;
        for (int i = 0; i < kCools && slot < 0; ++i)
            if (!cools_[i].id || static_cast<int32_t>(nowMs - cools_[i].untilMs) >= 0) slot = i;
        if (slot < 0) {
            slot = 0;
            for (int i = 1; i < kCools; ++i)
                if (static_cast<int32_t>(cools_[i].untilMs - cools_[slot].untilMs) < 0) slot = i;
        }
        cools_[slot] = {id, nowMs + kCoolMs};
    }

    bool Cooling(uint64_t id, uint32_t nowMs) const
    {
        for (const Cool& c : cools_)
            if (c.id == id && static_cast<int32_t>(nowMs - c.untilMs) < 0) return true;
        return false;
    }
    int Waiting() const { return count_; }
    const Stats& stats() const { return stats_; }
    void Clear() { *this = AdmitQueue(); }

private:
    struct Entry {
        uint64_t id;
        uint32_t lastMs;
        bool     fresh;        // asked since Age last looked
        bool     coolCounted;  // (counted once in stats_.cooled)
    };
    struct Cool {
        uint64_t id;
        uint32_t untilMs;
    };
    void Remove(int i)
    {
        for (; i + 1 < count_; ++i) asks_[i] = asks_[i + 1];
        --count_;
    }
    Entry    asks_[kAsks] = {};
    int      count_ = 0;
    uint64_t passed_ = 0;     // the partner who passed the check and left (0: no rejoin hold)
    uint32_t holdUntil_ = 0;  // the hold's end: until then only he is taken
    Cool  cools_[kCools] = {};
    Stats stats_;
};

// How long an asker taken has to complete the password check (SessionConfig::admitMs): it covers Steam setting up the
// P2P route after the accept and the handshake over a slow link (nettest TestSteamSlowAdmit: 200 ms one way, 5% loss).
constexpr uint32_t kAdmitMs = 15000;

// The session's side: the asker taken at sinceMs has not completed the password check by nowMs within limitMs.
inline bool AdmitExpired(bool connected, uint32_t sinceMs, uint32_t nowMs, uint32_t limitMs)
{
    return !connected && nowMs - sinceMs >= limitMs;
}

// A short tag for an asker in the log (never his SteamID64): 10 bits of a hash.
inline unsigned AskerTag(uint64_t id) { return static_cast<unsigned>((id * 0x9E3779B97F4A7C15ull) >> 54); }

}  // namespace net
