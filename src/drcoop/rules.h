// Small game-side rules of drcoop.cpp that read no game memory, so tests/nettest.cpp checks them offline.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace rules {

inline bool SeqAfter(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) > 0; }

// Guest: an item event since the connect that the host's item layout may predate (the host's applied here, our own
// sent), with the area it happened in (area coordinates overlap: one from another area must not match).
struct ItemTail {
    uint32_t    seq;
    const void* item;  // a drop: the item lying here (only compared, never read)
    uint16_t    id;
    uint16_t    area;
    bool        pickup;
    float       pos[3];
};

// A pickup after the layout's snapshot (`after`) in the layout's area that took this entry's item: same id, within 3 m.
inline bool TailTook(const ItemTail& t, uint16_t area, uint32_t after, uint16_t id, const float pos[3])
{
    if (!t.pickup || t.area != area || t.id != id || !SeqAfter(t.seq, after)) return false;
    const float dx = t.pos[0] - pos[0], dy = t.pos[1] - pos[1], dz = t.pos[2] - pos[2];
    return dx * dx + dy * dy + dz * dz <= 300.0f * 300.0f;
}

// A drop after the snapshot in the layout's area that placed this item (the layout lacks it).
inline bool TailPlaced(const ItemTail& t, uint16_t area, uint32_t after, const void* item)
{
    return !t.pickup && t.area == area && t.item == item && SeqAfter(t.seq, after);
}

// Area-load physics: the game makes an area's laid-out items with a physics body in item action 2 (0x1400CC680: body
// start 0x140180930, then action 2), which drops them to rest; one still for 15 frames goes to action 0 (0x140176310)
// and keeps its body (+0x1240) there. Each game settles them by its own physics, so nested carts and other touching
// items come to rest apart. The host's layout snapshot waits from kLayoutSendMs after the load until none of the items
// it sends is still in action 2, at most until kLayoutSettleMaxMs (zombies keep kicking some).
constexpr uint32_t kLayoutSendMs = 3000, kLayoutSettleMaxMs = 6000;
inline bool LayoutSnapshotDue(uint32_t sinceLoadMs, int falling)
{
    return sinceLoadMs >= kLayoutSendMs && (falling == 0 || sinceLoadMs >= kLayoutSettleMaxMs);
}

// Guest: what the layout does to our copy matched to a host entry (same id, within 50 cm, or within 10 m: `wide`).
// Off = over kLayoutShiftCm away, `wide`, or turned more than about 5 degrees (|q.q'| below kLayoutTurnDot, both from the
// drawn matrix rows). A copy with a physics body (+0x1240) is placed by that body, which wins over a write of +0x40
// (11-22 test), so a pushed kind's (`pushable`: carts 2 / 0xA6, the mower 0x46) that is off, or still falling here
// (action 2), is written there and its body rebuilt there (Rebody: the game's rebuild 0x14017F7D0, which removes the
// body and builds a still one at +0x40 / +0x50: the same item, solid as before). Other off copies are written in place
// (Write; for a small body item that write may not hold, as before: moving every bottle at each load would be a storm
// of pops for nothing a player plays with). A busy copy (an item event or a watch of ours tells its place) is left alone.
enum class LayoutFix : uint8_t { Leave, Write, Rebody };
constexpr float kLayoutShiftCm = 5.0f, kLayoutTurnDot = 0.99905f;  // (cos 2.5 degrees: a turn of 5 degrees)
inline float QuatAbsDot(const float* a, const float* b)
{
    const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    return d < 0.0f ? -d : d;
}
// A fault in the body rebuild (RebodyItem) is caught only while the frame thread does not own the physics manager's
// lock: caught inside it (here or by a handler further up), the lock would stay ours and the next job thread's add or
// remove would hang the game, so the filter ends the game instead.
inline bool CatchRebodyFault(bool physicsLockOurs) { return !physicsLockOurs; }
inline LayoutFix LayoutFixFor(bool busy, bool pushable, bool body, bool falling, bool wide, float dist2, float absDot)
{
    if (busy) return LayoutFix::Leave;
    const bool off = wide || dist2 > kLayoutShiftCm * kLayoutShiftCm || absDot < kLayoutTurnDot;
    if (pushable && body) return off || falling ? LayoutFix::Rebody : LayoutFix::Leave;
    return off ? LayoutFix::Write : LayoutFix::Leave;
}

// Guest: our answer to the host's ring `ring` of call `index` counts while the host's latest state is that ring still
// ringing (state 2). Once the host has moved on (answered, stopped, a newer ring) it is dropped, not retried.
inline bool CallAnswerLive(bool haveHost, uint8_t hostState, uint8_t hostIndex, uint32_t hostRing, uint8_t index,
                           uint32_t ring)
{
    return haveHost && hostState == 2 && hostIndex == index && hostRing == ring;
}

// The transceiver: how the answering game's call left state 3 (sSCQManager 0x14009BF10), sent to the partner with the
// state 0 (CallState.cut). Heard (the call record's +0x04 flag, set by the text's last page): a full call. Unheard with
// +0x9F set: the game's cut-off (the answering Frank lost +0x2380 0x10, or the text broke off); the call rings again
// first, opening with "Don't cut me off". Unheard with +0x9F clear: ended otherwise (its done flag without the heard one).
enum : uint8_t { kCallNoCut = 0, kCallCutOff = 1, kCallEndedUnheard = 2 };
inline uint8_t CallEnd(uint8_t before, uint8_t after, bool cutOffByte, bool heard)
{
    if (before != 3 || after == 3 || heard) return kCallNoCut;
    return cutOffByte ? kCallCutOff : kCallEndedUnheard;
}
// Guest: our cut-off of ring `ring` goes while the host's latest state is that ring ringing or in the call.
inline bool CallCutLive(bool haveHost, uint8_t hostState, uint8_t hostIndex, uint32_t hostRing, uint8_t index, uint32_t ring)
{
    return haveHost && (hostState == 2 || hostState == 3) && hostIndex == index && hostRing == ring;
}
// The game that did not answer (passive) breaks its copy of the call off when the answerer's game ended it unheard: its
// copy plays (state 3) the same call of the same ring. Only the answerer's end counts (the owner, 11-21).
inline bool BreakPassiveCall(bool passive, uint8_t state, uint8_t index, uint32_t ring, uint8_t endIndex,
                             uint32_t endRing, uint8_t end)
{
    return passive && state == 3 && end != kCallNoCut && index == endIndex && ring == endRing;
}
// Guest: the host's ring of a call is put into our game (state 2) only where our own update can play it. A type-2 call
// (record +0x12 == 2) rings only in its own area (+0x11, table 0x140CBE1F0: a map number); in state 2 elsewhere our
// update sets its done flag and ends the ring (0x14009C349-0x14009C389, the map number of 0x14005FB80). The host's ring
// can name our old area for a moment (its state goes stale while it loads), and a done flag set that way stays ours
// alone: from then on each mirrored ring of that call ended in our game at once and its answer never played here (test
// 36, call 4 in s600: 20:01:44-20:05:36).
inline bool MirrorCallRings(uint8_t type, uint16_t callMap, uint16_t ourMap) { return type != 2 || callMap == ourMap; }

// Host after a live reload: the partner reconnected while a rejoin was possible (windowOpen: our area unchanged, in
// time). Its first state decides: back in our loaded area = a rejoin (no snapshot, no pull); no state yet = wait, up
// to 5 s (a wait that wrapped below 0, from a stamp a ms ahead, counts as none); anything else = a fresh join.
enum class Rejoin { Wait, Same, Fresh };
inline Rejoin DecideRejoin(bool haveState, uint16_t stateArea, bool stateLoaded, uint16_t ourArea, bool windowOpen,
                           uint32_t waitedMs)
{
    if (!haveState) return static_cast<int32_t>(waitedMs) < 5000 ? Rejoin::Wait : Rejoin::Fresh;
    return windowOpen && stateLoaded && stateArea == ourArea ? Rejoin::Same : Rejoin::Fresh;
}

// Live reload: a 10-bit tag of the partner's address, kept in the handoff, so that only the same partner's reconnect
// is a rejoin. kAnyPeerTag: no tag (an older core filled the handoff): any partner, the first state decides.
constexpr uint32_t kAnyPeerTag = 0xFFFFFFFF;
inline uint32_t PeerTag(uint64_t id) { return static_cast<uint32_t>((id * 0x9E3779B97F4A7C15ull) >> 54); }
inline bool RejoinPeer(uint32_t tag, uint64_t id) { return tag == kAnyPeerTag || PeerTag(id) == tag; }

// Guest, reconnected after a dead link into the world it held: is the host's new snapshot that world a little later?
// Only after an outage of up to a minute (longer: too much story may have passed; a reload is asked for), and when
// the snapshot's game clock lies between ours at the reconnect, less a game minute, and ours plus what the outage,
// the 10 s timeout before it showed (15 s allowed) and a game minute add (360 clock units a second). Another save, or
// the same one loaded again, is outside that.
inline bool SameWorldLater(uint32_t ourClockAtReconnect, uint32_t snapshotClock, uint32_t goneMs)
{
    if (goneMs > 60000) return false;
    const uint64_t lo = ourClockAtReconnect > 1800 ? ourClockAtReconnect - 1800 : 0;
    const uint64_t hi = static_cast<uint64_t>(ourClockAtReconnect) + (static_cast<uint64_t>(goneMs) + 15000) * 360 / 1000 + 1800;
    return snapshotClock >= lo && snapshotClock <= hi;
}
// Guest, the same reconnect: a host save older than that window (its clock below ours at the reconnect less a game
// minute) does not use the reconnect up. A host in a scene or an area change when the link returns sends the save it
// loaded at once and its snapshot of the moment once it plays (WantJoinStart); the old one took the "not the same world"
// way, and the snapshot after it was no longer taken for the reconnect's (11-23 review: the kept queen gives were
// dropped). It waits for that snapshot within the reconnect's minute (`sinceReconnectMs`), after an outage the same
// window allows (`goneMs`); past it, it is taken as any save arriving in a game.
constexpr uint32_t kReconnectSameWorldMs = 60000;
inline bool ReconnectSaveWaits(uint32_t ourClockAtReconnect, uint32_t saveClock, uint32_t goneMs, uint32_t sinceReconnectMs)
{
    return goneMs <= kReconnectSameWorldMs && sinceReconnectMs < kReconnectSameWorldMs &&
           static_cast<uint64_t>(saveClock) + 1800 < ourClockAtReconnect;
}

// [Test] The game task modes where a key the host asked for may be pressed on the test guest (drcoop.cpp's
// HostKeysAllowed): the title (255, 0), loading (1), area setup (2), gameplay (3), an area change (4) and story events
// (7). Never the game-over menu (18) or the end screens (0xE, 0xF: save prompts and the save list). -1: no game task.
constexpr bool HostKeyMode(int mode) { return mode == 255 || (mode >= 0 && mode <= 4) || mode == 7; }

// Classes seen at least twice in `classes` (n entries) that `want` accepts and `dups` lacks are added to `dups` (up to
// cap; `want` is asked once per such class). Returns how many were added (the newest at the end of `dups`).
template <class Want>
inline int NoteDuplicates(const void* const* classes, int n, const void** dups, int* dupN, int cap, Want want)
{
    const int before = *dupN;
    for (int i = 0; i < n && *dupN < cap; ++i) {
        bool seen = false;
        for (int k = 0; k < i && !seen; ++k) seen = classes[k] == classes[i];
        for (int k = 0; k < *dupN && !seen; ++k) seen = dups[k] == classes[i];
        if (seen) continue;
        for (int j = i + 1; j < n; ++j)
            if (classes[j] == classes[i]) {
                if (want(classes[i])) dups[(*dupN)++] = classes[i];
                break;
            }
    }
    return *dupN - before;
}

// [Test] One autopilot key in sPad's arrays (now +0x1B4D8, before +0x1B8D8), shown as the game shows a real key. The
// input job polls keyboard and mouse about 30 times a second ([0x141944D51] = 0 on a polled frame) and leaves both
// arrays alone in between, so a real press reads as pressed from its poll to the next one. The reads gated on a
// polled frame (talk 0x1401EE2DC, the camera 0x1401EE64C, three mode-1 swings at 0x1401DA30D, 0x1401DAF93,
// 0x1401DD667) see it only there; a one-frame edge on a skipped frame was never seen by them.
struct InjectedKey {
    bool now = false, before = false;
    void Frame(bool want, bool polled)  // once a frame: the wanted state is taken at a poll only
    {
        if (!polled) return;
        before = now;
        now = want;
    }
    bool Busy() const { return now || before; }  // something of ours still shows
};

// [Test] The input job's poll cadence (0x1400ADD00): a step of [0x14115D740] (1.0 = a 30 Hz frame; 1.0 always while
// [0x141CF2A98] is set) is added each frame and a poll is due once the total reaches 1, which starts it again at 0.
// Kept by the autopilot while the game window is in the background, where the job polls nothing.
struct PollClock {
    float acc = 0.0f;
    bool Frame(float step)  // true: this frame polls
    {
        acc += step;
        if (acc < 1.0f) return false;
        acc = 0.0f;
        return true;
    }
};

// --- frame-rate independence: times kept in milliseconds, not in frames (fps audit 11-19) ---

// A steady send rate checked once a frame: true when a send is due. `last` is the last send's time on the rate's own
// grid: it moves on by the period, not to the frame's time, so the rate holds at any frame rate (with "last = now" the
// period was a whole number of frames: a 33 ms gate sent every second frame at 31 fps, about 15 Hz, and a 50 ms one
// every third frame at 45-60 fps). It is never left more than half a period behind: after a stall or an idle spell one
// send goes now and the next half a period on, never a burst.
inline bool SendDue(uint32_t& last, uint32_t now, uint32_t periodMs)
{
    if (now - last < periodMs) return false;
    last += periodMs;
    if (static_cast<int32_t>(now - last) > static_cast<int32_t>(periodMs / 2)) last = now - periodMs / 2;
    return true;
}

// A costly look at the world repeated every periodMs, checked once a frame, and at once when `force` (a frame count
// made CutscenePlaying's stand-in scan 0.5 s apart at 30 fps and 62 ms at 240).
struct EveryMs {
    uint32_t last = 0;
    bool     ran = false;
    bool Due(uint32_t now, uint32_t periodMs, bool force)
    {
        if (ran && !force && now - last < periodMs) return false;
        ran = true;
        last = now;
        return true;
    }
};

// Windows that were frame counts, in ms. The waits on the game take the longest the count lasted at 30 fps (a claim
// 10 frames, a psychopath's 40, his hitstop 30, the leave 3); the host's hit reaction the 60 fps value its note gives
// (30 frames); P2's respawn 90 / 30 frames the 144 fps value the owner plays with (625 / 208 ms: P2 shows up as soon
// at every frame rate; at 60 fps it had been 1.5 s, at 30 fps 3 s). Nothing in the game needs ready frames before
// P2's spawn: a partner arriving while our Frank is ready gets P2 at once (NetFrame's `want`), and CountDown takes at
// most 100 ms a frame, so 625 ms is still at least 7 frames of our Frank ready. At 144-240 fps the counts had shrunk to
// a fifth.
constexpr uint32_t kClaimWaitMs = 350;       // host: a zombie claim waits this long for the zombie's own hit record
constexpr uint32_t kUnitClaimWaitMs = 1300;  // ... a psychopath's
constexpr uint32_t kHitstopWaitMs = 1000;    // ... or his hitstop (then it lands all the same)
constexpr uint32_t kHostHitTakeMs = 500;     // guest: the host's hit written into our Frank's record, taken or dropped
constexpr uint32_t kHostHitWaitMs = 170;     // ... waiting behind our own game's pending hit (5 frames: 35 ms at 144 fps)
constexpr uint32_t kLeaveMs = 100;           // after a get-out our Frank's update stays ours (the press's polls)
constexpr uint32_t kRespawnMs = 625, kRespawnAgainMs = 208;  // P2: after a new player object / a missing P2
inline bool ClaimWaitOver(bool unit, uint32_t waitedMs) { return waitedMs >= (unit ? kUnitClaimWaitMs : kClaimWaitMs); }
inline bool HitstopHoldsClaim(float hitstop, uint32_t waitedMs) { return hitstop > 0.0f && waitedMs < kHitstopWaitMs; }

// A wait counted over the frames it applies to only (P2's respawn: frames our Frank is ready), each taking its frame
// time off. True when it runs out.
inline bool CountDown(uint32_t& leftMs, uint32_t frameMs)
{
    if (frameMs >= leftMs) {
        leftMs = 0;
        return true;
    }
    leftMs -= frameMs;
    return false;
}

// The partner's buttons replayed on P2, a frame at a time (PartnerInputNow). A frame uses the reports up to our render
// time and gives P2 the newest one's buttons plus every press among them (a tap between two frames still shows), but
// it stops before a report that presses again a button let go of in those reports: the button is owed a release,
// shown up until P2's pad has shown it up at a poll (PolledPad: a button changes only on a polled frame), and the
// press again goes after that. Taking them all at once merged quick presses at 30 fps (frames 33 ms apart, the
// partner's polls 28-44 ms): P2 swung fewer times than the partner clicked. A release P2's pad has not shown at a poll
// yet is owed too, also when no report pressed again in that frame (a report a frame at 45 fps and up: a one-poll
// release fell between two of P2's polls, review-fps finding 2). Only the buttons P2
// replays (`replayed`) wait; once the oldest report waiting is kButtonLagMs behind our render time (presses faster than
// P2's pad can show them, at a low frame rate) every report is used at once, as before, so P2 never falls behind.
constexpr uint32_t kButtonLagMs = 100;  // (over a 20 fps frame, a report's 16 ms and a poll)
struct ButtonReplay {
    uint64_t shown = 0;  // the buttons P2 got last frame
    uint64_t owed = 0;   // up until a poll shows them up; no press of them before
    uint64_t padShown = 0, padSince = 0;  // P2's pad as PolledPad keeps it (64 buttons: the QTE ids are 0x23-0x26)
    // reports: the buttons of the reports not used yet, oldest first, up to our render time; last: the buttons of the
    // newest report used before; behindMs: our render time less the first report's. polled: this frame is a polled
    // frame. Returns how many reports this frame uses; *out: P2's buttons this frame. dropped: a frame P2's update does
    // not run: every report is used, the presses are used up unplayed.
    int Frame(const uint64_t* reports, int n, uint64_t last, uint32_t behindMs, uint64_t replayed, bool polled,
              uint64_t* out, bool dropped = false)
    {
        const bool all = dropped || behindMs > kButtonLagMs;
        uint64_t pressed = 0, released = 0, prev = shown, again = 0;
        int used = 0;
        for (; used < n; ++used) {
            const uint64_t a = reports[used];
            if (!all && (a & (owed | released) & replayed)) {
                again = a & released & replayed;
                break;
            }
            released |= prev & ~a;
            pressed |= a;
            prev = last = a;
        }
        *out = (last | pressed) & ~(all ? 0 : owed);
        owed = all ? 0 : owed | (*out & released & replayed) | again;
        shown = *out;
        if (dropped) return used;  // (P2's pad is not given them)
        padSince |= *out;
        if (polled) {
            padShown = *out | (padSince & ~padShown);
            padSince = 0;
            owed &= padShown;  // (shown up at this poll: paid)
        }
        // A replayed button P2's pad still shows down at its last poll but P2 no longer has is owed its release too, so
        // a press again waits for a poll to show it up (with a report a frame, 45 fps and up, the release and the press
        // again never shared a frame, and a one-poll release falling between two of P2's polls merged two clicks).
        // Paid only at a poll, as above.
        if (!all) owed |= padShown & ~*out & replayed;
        return used;
    }
};

// The partner's camera for P2's update at our render time (P2CameraLend), as his sticks are replayed then: between
// the two reports around it, the yaw (radians, -pi..pi) the short way round; the oldest before them, the newest after
// (never guessed ahead). Until 11-19 the newest report's camera, a render delay ahead of the sticks, stepping at the
// state rate (15-30 Hz).
struct CamSample {
    uint32_t t;
    float    eye[3], at[3], pitch, yaw;
};
inline float LerpAngle(float a, float b, float f)
{
    const float pi = 3.14159265f;
    float d = b - a;
    while (d > pi) d -= 2.0f * pi;
    while (d < -pi) d += 2.0f * pi;
    float r = a + d * f;
    while (r > pi) r -= 2.0f * pi;
    while (r < -pi) r += 2.0f * pi;
    return r;
}
inline bool CamAt(const CamSample* s, int n, uint32_t rt, CamSample* out)  // s: oldest first
{
    if (n <= 0) return false;
    int b = 0;
    while (b < n && static_cast<int32_t>(rt - s[b].t) >= 0) ++b;  // the first one after rt
    if (b == 0 || b == n) {
        *out = s[b == 0 ? 0 : n - 1];
        return true;
    }
    const CamSample& p = s[b - 1];
    const CamSample& q = s[b];
    const float f = static_cast<float>(static_cast<int32_t>(rt - p.t)) / static_cast<float>(static_cast<int32_t>(q.t - p.t));
    out->t = rt;
    for (int k = 0; k < 3; ++k) {
        out->eye[k] = p.eye[k] + (q.eye[k] - p.eye[k]) * f;
        out->at[k] = p.at[k] + (q.at[k] - p.at[k]) * f;
    }
    out->pitch = p.pitch + (q.pitch - p.pitch) * f;
    out->yaw = LerpAngle(p.yaw, q.yaw, f);
    return true;
}

// P2's virtual pad buttons (its pad slot +0x3FC On, +0x400 before, +0x404 pressed, +0x408 released, +0x40C changed),
// kept as the game's pad reader 0x1406530C0 keeps a pad's: it writes the sticks every frame, then returns at
// [0x141944D51] before the buttons, so they change only on a polled frame and a press shows from its poll to the next,
// where the polled-frame reads see it. A button held at any frame since the last poll and not shown yet shows at the
// poll (a press the partner made and let go between two polls shows once: PartnerInputNow hands each press over once).
struct PolledPad {
    uint32_t shown = 0, before = 0, since = 0;
    void Frame(uint32_t on, bool polled)
    {
        since |= on;
        if (!polled) return;
        before = shown;
        shown = on | (since & ~before);
        since = 0;
    }
    uint32_t Pressed() const { return shown & ~before; }
    uint32_t Released() const { return before & ~shown; }
    void Hide(uint32_t bits)  // up at once, with no edge and no press left for the next poll
    {
        shown &= ~bits;
        before &= ~bits;
        since &= ~bits;
    }
};

// The mouse wheel's polled lZ (120 a notch). Over remote desktop it is the wheel's running total, not its movement since
// the last poll (11-08). A nonzero value unchanged for 15 polls (half a second; a moving wheel never repeats that long)
// marks a running total; from then on each poll's value is replaced by its change: 1-3 notches, else none (the poll
// zeroing it, or the total coming back). A reading equal to the one written is skipped (not polled again, or zeroed):
// the next one catches up. Feed returns true when *lz was replaced.
struct WheelReader {
    int32_t last = 0, written = 0;
    int     sameRun = 0;
    bool    total = false;
    bool Feed(int32_t* lz)
    {
        if (total && *lz == written) return false;
        if (!total) {
            sameRun = *lz && *lz == last ? sameRun + 1 : 0;
            last = *lz;
            if (sameRun < 15) return false;
            total = true;
        }
        const int32_t d = *lz - last;
        last = *lz;
        const int32_t a = d < 0 ? -d : d;
        const int k = (a + 60) / 120;
        written = k >= 1 && k <= 3 ? d : 0;
        *lz = written;
        return true;
    }
};

// The counting wheel (KeyFix=2, the default since 11-19): each polled notch becomes one item step, shown to the game
// one at a time (drcoop.cpp's WheelCount). Poll: one poll's lZ (120 a notch; a running total is its change by now,
// WheelReader), counted only in `play`: at most 3 notches a poll, none for over 8 (a running total not yet seen as one,
// 11-08). A value repeated poll after poll is a fast scroll once the mouse is known to report movement (`moves`: a local
// session, or a reading back to 0 after one that was not); until then it counts for 3 polls at most (over remote
// desktop a held running total repeats until WheelReader knows it: its first notch counted every poll). A notch the
// other way cancels a waiting one. At most kWheelQueueMax wait; Drop forgets them (the switch was refused: no ghost
// switches later).
constexpr int kWheelQueueMax = 12;
struct WheelQueue {
    int     queue = 0;    // waiting: + up, - down
    int32_t last = 0;
    int     sameRun = 0;
    bool    moves = false;
    int     over = 0;     // notches a full queue turned away (for the log)
    int Poll(int32_t lz, bool play)
    {
        if (last && !lz) moves = true;
        sameRun = lz && lz == last ? sameRun + 1 : 0;
        last = lz;
        const int32_t a = lz < 0 ? -lz : lz;
        const int k = (a + 60) / 120;
        if (!play || !lz || k > 8 || (!moves && sameRun > 0 && (a > 120 || sameRun >= 3))) return 0;
        const int n = (k < 1 ? 1 : k > 3 ? 3 : k) * (lz > 0 ? 1 : -1);
        const int want = queue + n;
        queue = want > kWheelQueueMax ? kWheelQueueMax : want < -kWheelQueueMax ? -kWheelQueueMax : want;
        over += want - queue < 0 ? queue - want : want - queue;
        return n;
    }
    int Next()  // the next notch to show: +1 up, -1 down, 0 none
    {
        if (!queue) return 0;
        const int s = queue > 0 ? 1 : -1;
        queue -= s;
        return s;
    }
    void Drop() { queue = 0; }
};
// A shown notch the game has not switched on after kWheelSwitchMs is refused (one item only, aiming, mid-swing): 350 ms
// at every frame rate (it was 20 frames: 139 ms at 144 fps, where a notch during a swing or an aim's start was
// refused, 333 ms at 60, 667 ms at 30). A refusal drops that notch only; a second one in a row drops the notches still
// waiting too (the game takes none for now: none of them may switch later as a surprise). (Dropping them all on the
// first refusal lost a fast scroll's later notches at 144 fps: "if i do it too fast it's not reading every click".)
constexpr uint32_t kWheelSwitchMs = 350;
inline bool WheelRefused(uint32_t pressedMs) { return pressedMs > kWheelSwitchMs; }
inline bool WheelDropsWaiting(int refusalsInRow) { return refusalsInRow >= 2; }

// Pilot bridge: the partner's footsteps, so a driven Frank can follow where the partner walked (ground a Frank can
// cross: no walls in the way) instead of a straight line at them. Positions are flat (x, z) in cm. Leader() drops
// a crumb each metre the partner moves (the oldest is lost when all 64 are in use; a jump of over 10 m, as after a
// door or a warp, starts the trail again). Follower() forgets the crumbs up to the latest one the follower stands
// within 1.5 m of, and all of them when the partner is within 3 m. Next() is where to walk: the oldest crumb left,
// else the partner.
struct Trail {
    static constexpr int kMax = 64;
    float x[kMax] = {}, z[kMax] = {};
    int   first = 0, count = 0;
    float px = 0, pz = 0;  // the partner now
    bool  have = false;

    void Clear() { first = count = 0, have = false; }
    void Leader(float lx, float lz)
    {
        if (have) {
            const float jx = lx - px, jz = lz - pz;
            if (jx * jx + jz * jz > 1000.0f * 1000.0f) Clear();
        }
        px = lx, pz = lz, have = true;
        if (count) {
            const int last = (first + count - 1) % kMax;
            const float dx = lx - x[last], dz = lz - z[last];
            if (dx * dx + dz * dz < 100.0f * 100.0f) return;
        }
        if (count == kMax) first = (first + 1) % kMax, --count;
        const int at = (first + count) % kMax;
        x[at] = lx, z[at] = lz, ++count;
    }
    void Follower(float fx, float fz)
    {
        if (!have) return;
        const float tx = px - fx, tz = pz - fz;
        if (tx * tx + tz * tz < 300.0f * 300.0f) {
            first = count = 0;
            return;
        }
        for (int k = count - 1; k >= 0; --k) {
            const int at = (first + k) % kMax;
            const float dx = x[at] - fx, dz = z[at] - fz;
            if (dx * dx + dz * dz < 150.0f * 150.0f) {
                first = (first + k + 1) % kMax, count -= k + 1;
                return;
            }
        }
    }
    bool Next(float* nx, float* nz) const
    {
        if (!have) return false;
        *nx = count ? x[first] : px;
        *nz = count ? z[first] : pz;
        return true;
    }
};

// The partner's off-screen marker (drcoop.cpp, partner marker section): whether P2's entry goes in the HUD's follower
// list and the vital / max its record carries. The HUD draws the box only while vital > 0 and colours it by
// vital * 1000 / max (> 0.7 white, > 0.4 yellow, else red): a downed partner carries 1 vital (red).
struct MarkerIn {
    bool    connected, fresh;  // a session; the partner's last state under 2 s old
    bool    sameArea, inPlay;  // the partner's area is ours; our game task is in gameplay (mode 3)
    bool    cutscene;          // a cutscene here or in the partner's game
    bool    restrained;        // the partner's Frank is hidden here (Day 5 handcuffs)
    bool    downed, dead;
    int32_t vital, vitalMax;   // the partner's state
};
struct MarkerOut {
    bool        show;
    int32_t     vital, max;
    const char* why;  // when not shown
};
inline MarkerOut PartnerMarker(const MarkerIn& in)
{
    MarkerOut o = {false, 0, in.vitalMax > 0 ? in.vitalMax : 1, nullptr};
    o.why = !in.connected ? "no partner" : !in.fresh ? "no recent state" : !in.sameArea ? "another area"
            : !in.inPlay ? "not in play" : in.cutscene ? "cutscene" : in.restrained ? "handcuffed" : in.dead ? "dead"
            : nullptr;
    if (o.why) return o;
    o.vital = in.downed ? 1 : in.vital < 0 ? 0 : in.vital;
    if (o.vital > o.max) o.vital = o.max;
    if (o.vital <= 0) {
        o.why = "no vital";
        o.vital = 0;
        return o;
    }
    o.show = true;
    return o;
}

// The partner's name and life bar over his Frank (drcoop.cpp, head bar section): the game's own survivor bar. The
// marker's rules decide when it shows (PartnerMarker). The HUD fills it by vital * 1000 / max (0x14032AA60), so vital is
// clamped to 0..max (over the max would draw past the frame); max 0 = unknown, and a living partner shows full; no
// vital = no bar (the game lists no survivor at 0). Down, it stays so he is easy to find and revive (the owner, 12-02: "it
// would be nice if the healthbar stayed above frank's head even if he was downed"): empty (1 vital, as the marker's
// red box carries; of kHeadBarDownMax when no max is known), still under his name (the owner, 12-02: "It should still be
// just their name"), and seen through cover whatever [Coop] HeadBar says (`down`).
constexpr int32_t     kHeadBarDownMax = 1000;
struct HeadBarOut {
    bool        show;
    int32_t     vital, max;  // what goes into the HUD's bar list (max >= 1)
    uint16_t    fill;        // 0..1000, as the bar is drawn
    const char* why;         // when not shown
    bool        down;        // shown for a downed partner
};
inline HeadBarOut HeadBar(const MarkerIn& in)
{
    HeadBarOut o = {false, 0, 1, 0, nullptr, false};
    const MarkerOut m = PartnerMarker(in);
    if (!m.show && m.why && strcmp(m.why, "no vital") != 0) {
        o.why = m.why;
        return o;
    }
    if (in.downed) {
        o.max = in.vitalMax > 1 ? in.vitalMax : kHeadBarDownMax;
        o.vital = 1;
        o.fill = static_cast<uint16_t>(static_cast<int64_t>(o.vital) * 1000 / o.max);
        o.show = o.down = true;
        return o;
    }
    const int32_t vital = in.vital < 0 ? 0 : in.vital;
    const int32_t max = in.vitalMax > 0 ? in.vitalMax : vital;
    if (vital <= 0 || max <= 0) {
        o.why = "no vital";
        return o;
    }
    o.max = max;
    o.vital = vital > max ? max : vital;
    o.fill = static_cast<uint16_t>(static_cast<int64_t>(o.vital) * 1000 / o.max);
    o.show = true;
    return o;
}
// The bar passes the HUD's sight test (shown through cover) with [Coop] HeadBar=1, or while he is down.
inline bool HeadBarThroughCover(int headBarSetting, bool down) { return headBarSetting == 1 || down; }

// The name over the partner's Frank. On the wire (PlayerStats.name): printable ASCII only, leading spaces dropped, at
// most kNameWireMax - 1 characters, NUL-padded. Which name (PickWireName): the sender's [Coop] Name= when anything of it
// is left, else on the Steam transport his Steam display name (NameForWireUtf8: its accented and non-Latin letters are
// multi-byte, so they all go), else none. Over his Frank (HeadBarName): only the characters the game's letters can show
// (`shown`, harvested from the HUD's message file), cut off after kHeadBarNameMax characters, spaces at either end
// trimmed; nothing left (or no name sent) shows "Partner".
constexpr size_t kNameWireMax = 16, kHeadBarNameMax = 8;
inline void NameForWire(const wchar_t* ini, char out[kNameWireMax])
{
    memset(out, 0, kNameWireMax);
    size_t n = 0;
    for (size_t i = 0; ini && ini[i] && n + 1 < kNameWireMax; ++i) {
        const wchar_t c = ini[i];
        if (c < 0x20 || c > 0x7E || (c == L' ' && n == 0)) continue;
        out[n++] = static_cast<char>(c);
    }
}
inline void NameForWireUtf8(const char* s, char out[kNameWireMax])
{
    memset(out, 0, kNameWireMax);
    size_t n = 0;
    for (size_t i = 0; s && s[i] && n + 1 < kNameWireMax; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c > 0x7E || (c == ' ' && n == 0)) continue;
        out[n++] = static_cast<char>(c);
    }
}
// ini: the ini's name in wire form; steam: the Steam name in wire form, or null (not the Steam transport, or not known).
inline void PickWireName(const char ini[kNameWireMax], const char* steam, char out[kNameWireMax])
{
    const char* from = ini && ini[0] ? ini : steam && steam[0] ? steam : nullptr;
    memset(out, 0, kNameWireMax);
    if (from) memcpy(out, from, kNameWireMax - 1);
}
// The HUD's message file (messys) holds the name's message (0x3C2) where we know it: as many strings as the game's own
// file has in each of its seven languages, a text at 0 ("Examine") and nothing in the messages around ours.
constexpr uint32_t kHudMessages = 1410;
inline bool NameFileKnown(uint32_t count, bool firstHasText, bool aroundEmpty)
{
    return count == kHudMessages && firstHasText && aroundEmpty;
}
inline void HeadBarName(const char* wire, size_t wireLen, const bool shown[128], char out[kHeadBarNameMax + 1])
{
    size_t n = 0;
    for (size_t i = 0; wire && i < wireLen && wire[i] && n < kHeadBarNameMax; ++i) {
        const unsigned char c = static_cast<unsigned char>(wire[i]);
        if (c < 0x20 || c > 0x7E || !shown[c] || (c == ' ' && n == 0)) continue;
        out[n++] = static_cast<char>(c);
    }
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
    if (n) return;
    for (const char* p = "Partner"; *p; ++p)
        if (shown[static_cast<unsigned char>(*p)]) out[n++] = *p;
    out[n] = 0;
}

// Host: the key one sound of the partner's dropped melee hits is deduplicated on (drcoop.cpp's FreshPartnerHit, one
// per key in 400 ms). A dropped hit leaves no mark, so the callback comes back each frame the swing touches a zombie.
// The hand-item callback 0x140189AC0 closes its one-hit-per-swing gate (+0x372F) only on a passed hit: keyed on the
// item, one sound per swing, unless the attack is multi-hit (attack data +0x20 bit 16). The rest key on the zombie.
enum class MeleePath { Body, HandItem, Hold };
inline const void* MeleeSoundKey(MeleePath path, uint32_t flags, const void* zombie, const void* item)
{
    return path == MeleePath::HandItem && !(flags & 0x10000) ? item : zombie;
}

// The hand-item callback's sound cooldown (0x140189AC0): items 0x32 and 0x07 sound only once +0x2FD0 (counted up,
// zeroed when one plays) reaches 30, item 0x46 once it passes 30. Every other item always sounds.
inline bool ItemSoundReady(uint16_t id, float sinceLast)
{
    if (id == 0x46) return sinceLast > 30.0f;
    if (id == 0x32 || id == 0x07) return sinceLast >= 30.0f;
    return true;
}

// A model's joint table: [+0xF4] joints of 0xA0 bytes at [+0xF8] (a joint's position at +0x90). The bytes it spans,
// or SIZE_MAX for a count no model has (over 1024: what a deleted item's memory can read as), which never reads.
constexpr size_t kJointBytes = 0xA0;
inline size_t JointTableBytes(uint32_t count)
{
    return count > 1024 ? SIZE_MAX : static_cast<size_t>(count) * kJointBytes;
}

// Guest: our Frank leaving the world within 1.5 s after Cletus's hold (kind 0x16) replayed here ended on its own: in the
// fall action (mode 0 action 9) and over 150 cm below where the hold began (`dropCm`, that height less his). 11-12 the
// shove left him 1.5-1.9 m across, behind the shop's back wall at the same height, falling; the shop has no 1.5 m drop,
// so a shove arc, a jump or a step down there is never taken for it (drcoop.cpp's PutBackFromHold puts him back where it
// began). Other kinds carry or drop a Frank on purpose (the cultists' 0x1B, Larry's hook 0xB): never.
constexpr int      kHoldKindGunshop = 0x16;
constexpr uint32_t kHoldFallWatchMs = 1500;
inline bool PutBackAfterHold(int kind, uint8_t mode, uint8_t action, uint32_t msSinceEnd, float dropCm)
{
    return kind == kHoldKindGunshop && mode == 0 && action == 9 && msSinceEnd <= kHoldFallWatchMs && dropCm > 150.0f;
}

inline int CountBits(uint32_t v)
{
    int n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

// Guest: one frame of a zombie copy's cut parts (dismemberment; joints 0-22). want: the host's mask at the shown sample;
// shown: the mask our last write put on this copy (known: there was one); drift: the copy's own +0x11F4 is no longer
// what that write left (its game cut it); driftYoung: that drift is under 1.5 s old. The host re-simulates the same
// hold, so its mask usually brings that cut a round trip later: put back at once, the limb came back and was then cut
// again with a second flying part. hidden: the copy's +0x11F8 (joints cut, or below a cut). The joints the host cut
// since `shown` that the copy still has are cut with the game's effect when effects are allowed, at most *budget a
// frame (counted down; the rest wait: left out of `apply` until a later frame). A first write, a repair and a copy
// without effects write the mask outright. The caller skips a planned cut that an earlier one this frame hid.
struct PartsPlan {
    bool     write;  // reset the copy's masks and cut `apply` (then it is the one shown)
    uint32_t gib;    // joints to cut with the game's effect first, lowest first
    uint32_t apply;
};
inline PartsPlan PlanParts(uint32_t want, uint32_t shown, bool known, bool drift, bool driftYoung, uint32_t hidden,
                           bool effects, int* budget)
{
    want &= 0x007FFFFF;
    PartsPlan p = {false, 0, want};
    if (known && want == shown && (!drift || driftYoung)) return p;
    p.write = true;
    const uint32_t added = known && effects ? want & ~shown & ~hidden : 0;
    for (int j = 0; j < 23; ++j) {
        const uint32_t b = 1u << j;
        if (!(added & b)) continue;
        if (*budget > 0) {
            p.gib |= b;
            --*budget;
        } else {
            p.apply &= ~b;
        }
    }
    return p;
}

// Guest: the host's cut parts at a copy's shown sample (out: *parts), or false while they are not known. A sample knows
// them once this life's class entry (without parts: none) or its parts came. A shown sample from before that is covered
// by a newer one that says none, since a life's cuts only grow: the copy is known uncut a delay sooner, and a cut
// right after it plays with the game's effect instead of being the copy's silent first write.
inline bool PartsAtShown(bool shownHas, uint32_t shownParts, bool newestHas, uint32_t newestParts, uint32_t* parts)
{
    if (shownHas) {
        *parts = shownParts;
        return true;
    }
    if (newestHas && newestParts == 0) {
        *parts = 0;
        return true;
    }
    return false;
}

// Bursts (protocol 62). Host: a zombie life's burst joints (cut with no flying piece) after a pass that took the Sever
// records `taken` for it. A record counts only for a joint cut since the parts last sent (sent): its Sever ran just now,
// so a record left from another zombie at a reused address, or for a joint already cut, marks nothing. They stay while
// cut (a life's cuts only grow; a mask that loses a joint drops it).
inline uint32_t BurstJoints(uint32_t kept, uint32_t parts, uint32_t sent, uint32_t taken)
{
    parts &= 0x007FFFFF;
    return (kept | (taken & ~sent)) & parts;
}
// Guest: of the joints to cut with the game's effect (gib), those the host's game burst: by the shown sample's burst
// joints or the newest one's (which only grow with the cuts, so a newer sample knows as much).
inline uint32_t BurstAmong(uint32_t gib, bool shownHas, uint32_t shownBurst, bool newestHas, uint32_t newestBurst)
{
    return gib & ((shownHas ? shownBurst : 0) | (newestHas ? newestBurst : 0));
}
// Guest: the copy's joints a burst of `joint` reads (jointCount = +0xF4): the head burst reads joints 10 and 11 without a
// check (0x14027D7D0, the effects around it); a limb burst reads its own joint.
inline bool BurstFits(uint32_t joint, uint32_t jointCount)
{
    return joint == 9 ? jointCount > 11 : joint < jointCount;
}

// Cut in half (dismemberment phase 2). Host: a call of CutInHalf recorded for an id goes with that id's end (ZombieGone)
// when it belongs to the same life (gen) and is under kHalfWaitMs old; the zombie leaves the list a frame or so after
// the call. A call's record is taken for an id only while it is under kHalfRecMs old and of this area visit (the id
// passes that take them run at 20 Hz, or once a second with no zombie listed).
constexpr uint32_t kHalfWaitMs = 3000, kHalfRecMs = 2500;
inline bool HalfGoesWithEnd(uint8_t cutGen, uint32_t cutMs, uint8_t endGen, uint32_t now)
{
    return cutGen == endGen && static_cast<int32_t>(now - cutMs) < static_cast<int32_t>(kHalfWaitMs);
}
inline bool HalfRecordFresh(uint16_t recVisit, uint32_t recMs, uint16_t visit, uint32_t now)
{
    return recVisit == visit && static_cast<int32_t>(now - recMs) <= static_cast<int32_t>(kHalfRecMs);
}
// A pending cut whose id's block now holds another life by the census (its birth differs; 0 = not known): that life
// kept the id (a birth the spawner did not mark), so the cut is not its.
inline bool HalfLifeChanged(uint32_t cutBorn, uint32_t bornNow) { return cutBorn && bornNow && cutBorn != bornNow; }
// Pending cuts (P: id, gen, ms): one of this life of id waits for its end.
template <class P> inline bool HalfWaitingFor(const P* pend, int n, uint16_t id, uint8_t gen)
{
    for (int q = 0; q < n; ++q)
        if (pend[q].id == id && pend[q].gen == gen) return true;
    return false;
}
// At the end of the life gen of id: every pending cut of id leaves the list; the first that goes with the end is *out
// (true), the others count in *stale.
template <class P>
inline bool TakeHalfOf(P* pend, int* n, uint16_t id, uint8_t gen, uint32_t now, P* out, uint32_t* stale)
{
    bool got = false;
    for (int q = 0; q < *n;) {
        if (pend[q].id != id) {
            ++q;
            continue;
        }
        const P p = pend[q];
        pend[q] = pend[--*n];
        if (!got && HalfGoesWithEnd(p.gen, p.ms, gen, now)) {
            *out = p;
            got = true;
        } else {
            ++*stale;
        }
    }
    return got;
}

// Guest: what the copy of a host life that ended cut in half gets. copy: ours, set up, drawn, with a model and cuttable
// (+0x138A clear); goreOn: here (CutInHalf makes nothing with gore off). At most *budget a frame (counted down); the
// rest are removed as before.
enum class HalvesAt : uint8_t { Shown, NoCopy, GoreOff, Budget };
inline HalvesAt PlanHalves(bool copy, bool goreOn, int* budget)
{
    if (!copy) return HalvesAt::NoCopy;
    if (!goreOn) return HalvesAt::GoreOff;
    if (*budget <= 0) return HalvesAt::Budget;
    --*budget;
    return HalvesAt::Shown;
}

// Host: the partner's hits on the Overtime tank (uOmbb), taken as the tank's own hit step 0x1401B0CE0 takes one: vital
// loses dmg (kept in 0..max), part A dmgA and part B dmgB (kept at 0 or more); a part's latches are set at 0 (gone) and
// under 50,000. True when this took vital from 1 or more to under 1: the fight's end (the step's own test sets 0x51D).
struct TankParts {
    int32_t vital, max, partA, partB;  // +0x12EC, +0x12E8, +0x15A4, +0x15A8
    uint8_t latch[4];  // +0x15AD part A gone, +0x15AE part B gone, +0x15AF part A under 50,000, +0x15B0 part B under 50,000
};
inline bool TankTakeHits(TankParts& t, int32_t dmg, int32_t dmgA, int32_t dmgB)
{
    const bool alive = t.vital >= 1;
    int32_t* part[2] = {&t.partA, &t.partB};
    const int32_t lose[2] = {dmgA, dmgB};
    for (int k = 0; k < 2; ++k) {
        if (lose[k] <= 0) continue;
        const int64_t v = static_cast<int64_t>(*part[k]) - lose[k];
        *part[k] = v < 0 ? 0 : static_cast<int32_t>(v);
        if (*part[k] == 0) t.latch[k] = 1;
        if (*part[k] < 50000) t.latch[2 + k] = 1;
    }
    if (dmg > 0) {
        int64_t v = static_cast<int64_t>(t.vital) - dmg;
        if (v > t.max) v = t.max;
        t.vital = v < 0 ? 0 : static_cast<int32_t>(v);
    }
    return alive && t.vital < 1;
}

// Our Frank's death in the arena jeep, latched: it goes ahead at once, never a downed state, and is shared (the partner
// dies too: SendDeadFlag, JeepDeathTell); mode 6 then goes to the game-over screen (no Frank-down retry at stage 820/830
// without flag 0x189 or 0x541: DeathWaitsForHost's note). Set when he is dying (dead, vital 0 or a death action) with the
// jeep bit on; held while he is dying or the game task is not in play (mode 3), since the death's mode 6 clears the jeep
// bit at once. Off once he lives again in play (a retry, were one to run). (A new player object clears it too: the
// caller.)
inline bool JeepDeathLatch(bool latched, bool inJeep, bool dying, uint8_t gtMode)
{
    return dying ? latched || inJeep : latched && gtMode != 3;
}

// Trigger-row functions a guest runs itself when it starts one of the host's story events (HostStartsFrame). The game's
// trigger scan runs a row's function and then asks for the row's event; a guest starts the host's events with
// RequestEvent alone, so what a row's function does never happens in its game. Listed are the rows whose function
// changes something nothing else brings over (the event's own steps, the flag relay, the clock and stage syncs):
// - C48, event 0x90 (evm60: the tank beaten) 0x14030E970: sMain+0x203B0 |= 0x800 (the next Frank made starts with no
//   items, and that clears it: 0x140335BFD) and &= ~0x80000 (out of the arena jeep). Without it the guest's Frank was
//   made after the scene with the jeep bit still on, so the player update ran only its frozen jeep branch: no actions,
//   hidden, ATTACK off. On 11-19 none of his punches started, so none reached Brock.
// Not listed: C67 (0x7E: the clock and the area it asks for come with the host's start), C47 (0x88: clears the
// Frank's parent and game task +0x1F4; no difference seen on the guest).
struct GuestRowFn {
    uint16_t    event;
    uintptr_t   fn;         // the row's function (static VA), called with the game task like the trigger scan does
    uint32_t    setBits;    // what it does to sMain+0x203B0
    uint32_t    clearBits;
    const char* row;
};
constexpr GuestRowFn kGuestRowFns[] = {
    {0x90, 0x14030E970, 0x800, 0x80000, "C48"},
};

inline const GuestRowFn* GuestRowFnFor(uint32_t event)
{
    for (const GuestRowFn& r : kGuestRowFns)
        if (r.event == event) return &r;
    return nullptr;
}

// The story bits a row's function leaves (it only sets and clears, so running it twice is harmless: a guest whose own
// row fired first, its ask refused, runs it again at the host's start).
inline uint32_t RowStoryBitsAfter(const GuestRowFn& r, uint32_t bits) { return (bits | r.setBits) & ~r.clearBits; }

// --- story events in co-op: who starts what (drcoop.cpp RequestEventCore, HostAsksFrame) ---
// A story event our own game asks for (RequestEvent; not our replay of the host's start, not without a session).
// guestAsks: the guest has the host's state and plays (game task mode 3). hostOnly: one only the host's own game starts
// (an ending, the Overtime tank's end, Isabela's tenth queen).
enum class EventRoute : uint8_t {
    Shared,    // host: started here and sent; the guest plays it as the host's
    Ask,       // guest in play: sent to the host, not started here (the host's start comes back)
    HostOnly,  // guest in play: neither started here nor sent (the host's own trigger starts it)
    Down,      // a Frank-down event (game task mode 6): each game's own, never sent
    Twin,      // guest out of play (an area's load, a chain as a scene ends): started here as the host's same scene
};
inline EventRoute RouteEvent(bool host, uint8_t mode, bool guestAsks, bool hostOnly)
{
    if (mode == 6) return EventRoute::Down;
    if (host) return EventRoute::Shared;
    if (!guestAsks) return EventRoute::Twin;
    return hostOnly ? EventRoute::HostOnly : EventRoute::Ask;
}
// RequestEvent (0x140306330) reads mpPlayer: it refuses the event while his vital +0x12EC is 0 (0x1403063C9) and saves
// his place and turn as the event's return spot (gt+0x8AC0 / +0x8AD0, 0x14030641E), which the event's end copies to the
// arrival point (0x1403058D9, 0x140306853, 0x14030994B). A character's host-run update runs with mpPlayer swapped
// (UpdateHostUnits); of the characters only Kent asks for events in his own update (uEm45: 0x70 at 0x14022CA50, 0x76
// at 0x140231E45; the others come from the game task, zones, doors and the results). So an ask made inside such an
// update (`swapOn`, on the thread that made the swap, with mpPlayer `mpNow` not our Frank `ours`) runs with our Frank
// put back, as in single player: not refused for P2's vital, no return to P2's spot (review-v013f finding 10).
inline bool EventAsksAsOurs(bool swapOn, bool swapThread, const void* mpNow, const void* ours)
{
    return swapOn && swapThread && ours && mpNow != ours;
}

// Host: when a partner's ask starts. A character's line in our game (its wait action 0x1402AF2C0: a talk with either
// Frank, a survivor's call) shows on an NPC channel, and the line's `$` codes set flags 0x880 + n as the channel lays
// its page out (0x140083AF0); story triggers act on those flags. 11-19 (results 62, 73): Isabela's supplies line
// (message 0x83; with all eight taken it sets 0x88C and 0x88D and shows no text) also showed on the guest, whose copy
// set both at once, so the guest's trigger C62 asked for event 0x83 first. The host started that ask 49 ms after its
// own line came up, before the line had set anything, and the event's area change ended the line: the host's game
// never had 0x88D, so it never chained to 0x84 (C63/C64 and their row functions), which the guest then played alone.
// So an ask waits while our line is up and kAfterLineMs after it: our own trigger then starts the event (its row
// function runs here) and the ask is dropped as ours, or the ask starts with our line's flags set. At most
// kAskHoldMaxMs from its first arrival (the host drops an ask 15 s after the partner's latest, or after the hold ends). A
// zone's ask never waits: its event is one only the partner's Frank reached (the guest walked into the zone; AskFromZone).
constexpr uint32_t kLineLeadMs = 500;      // a line counts as up this long after its call (until its channel shows it)
constexpr uint32_t kAfterLineMs = 1000;    // asks wait this long after our line was last up
constexpr uint32_t kAskHoldMaxMs = 12000;  // the longest an ask waits for our line
struct NpcLineWatch {
    uint32_t calledMs;  // our game's latest line call (0: none)
    uint32_t upMs;      // the last frame that line was up (0: never)
};
// One frame: onChannel = that line is the one its channel shows now. True while it is up.
inline bool NpcLineFrame(NpcLineWatch& w, bool onChannel, uint32_t now)
{
    const bool up = onChannel || (w.calledMs && now - w.calledMs < kLineLeadMs);
    if (up) w.upMs = now ? now : 1;
    return up;
}
enum class AskStep : uint8_t {
    Start,      // start it now (once our game can take an event)
    Drop,       // ours: our game started it in the last 60 s or plays it now; not started again
    HoldLine,   // our line is up
    HoldAfter,  // our line was up less than kAfterLineMs ago
};
// zone: the ask carries a zone's story flags. ours: as above. sinceFirstMs: since the ask first came.
inline AskStep HostAskStep(bool zone, bool ours, uint32_t sinceFirstMs, const NpcLineWatch& w, bool lineUp,
                           uint32_t now)
{
    if (ours) return AskStep::Drop;
    if (zone || sinceFirstMs >= kAskHoldMaxMs) return AskStep::Start;
    if (lineUp) return AskStep::HoldLine;
    if (w.upMs && now - w.upMs < kAfterLineMs) return AskStep::HoldAfter;
    return AskStep::Start;
}
// Host: the time an ask's 15 s life counts from (the partner's latest arrival, `lastMs`). Once our line has held it
// (`heldBefore`), now while the hold lasts (its life stands still, also while our game can take no event) and now on
// the frame it ends (15 s from there). Bounded: no hold past kAskHoldMaxMs from its first arrival. (11-19 review and
// timing review finding 2: refreshed only where it started, after the age check and the blocked return, the ask was
// dropped unstarted 15 s after its last arrival while our game was blocked.)
inline bool AskHeld(AskStep s) { return s == AskStep::HoldLine || s == AskStep::HoldAfter; }
inline uint32_t AskLifeFrom(uint32_t lastMs, bool heldBefore, AskStep step, uint32_t now)
{
    return heldBefore || AskHeld(step) ? now : lastMs;
}
// Whether a partner's ask is a zone's: by its zone bit (protocol 61: the guest's zone hits, with or without story
// flags), or by the story flags only a zone's ask carries. 11-19 review: decided by the flags alone, a zone whose flags
// were all set already (or that sets none) asked as a plain ask and was held for our NPC line up to 12 s.
inline bool AskFromZone(bool zoneBit, int nflags) { return zoneBit || nflags > 0; }
// Which of the partner's waiting asks starts now (`step(k)` for each of the n in order): the oldest one not held. A held
// ask no longer holds the ones behind it (a zone's ask waited behind a held trigger ask, which only index 0 could leave).
// -1: none.
template <class Step> inline int FirstAskToStart(int n, Step step)
{
    for (int k = 0; k < n; ++k)
        if (step(k) == AskStep::Start) return k;
    return -1;
}

// Guest: a flag our game set or cleared with one of the host's NPC lines on screen (our replay of the host's line; its
// `$` codes, 0x1400849DD / 0x1400849E4) is the host's line's to set in the host's own game. 11-19 (results 77): our
// copy of Isabela's supplies line set 0x88C and 0x88D at once; reported 2 s later, 0x88C started the host's 0x83 while
// its own line had set nothing yet, and 0x88D came in the scene's load and was lost. So such a change waits
// kHostLineFlagWaitMs for the host's bank to bring it (its line runs out and sets it), and only then goes as our own
// change (a host line cut before it set the flag still reaches the host, late, as before). lineMs: when a host line
// last wrote the flag here (0: never), lineValue: what it wrote; have: the flag now; seenMs: when the relay saw it.
constexpr uint32_t kLineFlagSeenMs = 60000;      // a change seen this long after the line wrote it is still the line's
constexpr uint32_t kHostLineFlagWaitMs = 20000;  // longer than the host's hold of our ask (kAskHoldMaxMs, + 1 s)
inline bool FromHostLine(uint32_t lineMs, bool lineValue, bool have, uint32_t seenMs)
{
    const int32_t d = static_cast<int32_t>(seenMs - lineMs);
    return lineMs && lineValue == have && d >= -1000 && d <= static_cast<int32_t>(kLineFlagSeenMs);
}
inline bool HostLineFlagWaits(uint32_t seenMs, uint32_t now) { return now - seenMs < kHostLineFlagWaitMs; }

// Overtime's eight supplies (uOm21c, uOm222_1, uOm223 .. uOm228: updates 0x14019CF40, 0x14019EC60, 0x14019EF90 ..
// 0x1401A0B30) each count themselves once into the game task's message variable 0xFE (gt+0x848E; the variables are
// gt+0x8390, 0x400 bytes, saved with the game task: 0x140200C20) the first time the update sees the supply's "taken"
// flag with its "counted" flag (0x1B0-0x1B7) clear, and set that flag. Isabela's line 0x83 at stages 500-649 (voicemessage
// 0x83) picks its branch by that variable (control 0x2E: gt[0x8390 + arg] == value, else on to the next '/' code,
// 0x14007E93F): with 8 it sets 0x88C and 0x88D on one page with no text (C62 then starts 0x83 and, after it, C63 or C64
// starts 0x84); with 0-7 it shows a text page and then sets 0x88C alone (0x83 only). The variable is each game's own (no
// message variable is synced) while the counted flags went through the flag bank and the relay, so a counted flag that
// reached a game before its own supply counted itself left that game's count short for good. 11-19: the host's own line
// set 0x88C alone 3.6 s after it came up (results 79), and in the 04:22 run had set nothing 2 s after it came up while its
// eight supplies marked themselves delivered (0x1C6-0x1CD), which only counted ones do (each counted flag's only setter
// is its supply's update: flags.md). So its count read under 8 (only branch 8 sets 0x88D, at once); the guest's replay
// set both at once (branch 8). The guest played 0x84 alone and the host only once the guest's relayed 0x88D came. The
// count itself was not read (research: message variables). The counted flags are each game's own.
inline bool SupplyCountedFlag(int i) { return i >= 0x1B0 && i <= 0x1B7; }
// The flags each game keeps as its own, never relayed nor taken from the partner (drcoop.cpp LocalFlag, `door`: one of
// its door flags): the escort scene's 11, the time card's 4, Case 5-2's "Isabela is near" 0x1AC, the trigger tables'
// per-visit one-shots 0xD00-0xD1F, the supplies' counted flags (each game counts its own supplies), each player's own
// progress (PlayerOwnFlag) and the flags each area setup derives from its own game (AreaSetupFlag).
constexpr int kLocalEscortScene = 11, kLocalTimeCard = 4, kLocalIsabelaNear = 0x1AC;
// Each player's own progress (notes/reference/flags.md scope P): unlocks 0x860-0x87F (CONTENTS_KEY), achievements
// 0xB00-0xB3F and the photo rating's subjects 0xB80-0xBFF (SetFlag(0xB80 + id) after a special shot, 0x1400229D4).
// Kept with the character in the save merge (savemerge.cpp kCharacter); taken from the host they showed the host's.
// Not the play-time and ending achievements 0xB21, 0xB22, 0xB30-0xB32 (SharedAchievementFlag): their setters 0x1402000D0
// (the host's clock and counters) and 0x1402092C0 (the ending) unlock the Steam achievement when the flag is clear, so
// a guest's own clear flag under the host's clock would earn one its play did not; they stay shared, as before.
inline bool SharedAchievementFlag(int i) { return i == 0xB21 || i == 0xB22 || (i >= 0xB30 && i <= 0xB32); }
inline bool PlayerOwnFlag(int i)
{
    return (i >= 0x860 && i < 0x880) || (i >= 0xB00 && i < 0xB40 && !SharedAchievementFlag(i)) ||
           (i >= 0xB80 && i < 0xC00);
}
// Flags 0xA52-0xA7F: each area setup (0x1402031A0 -> 0x1403387A0) clears them (word 82 bits 18-31, word 83) and sets
// them again from its own game: 0xA40 / 0xA60 + the id of each entry its main Frank holds (game task +0xA8: +0x6538 and
// the +0x655C list, +0x647C of them) and each survivor record's +0x74 (class 2 ids to 0xA40+, others to 0xA60+). Test 57:
// the host's setup set 2648 (0xA58) and the guest's did not; the guest's relay sent its 0 every 10 s, the host ignored
// it for 120 s after each of its own changes, then applied it, and its game set it again (86 sends, 6 applies). Each
// game's own, as its setup derives them.
inline bool AreaSetupFlag(int i) { return i >= 0xA52 && i < 0xA80; }
inline bool LocalFlagOf(int i, bool door)
{
    return i == kLocalEscortScene || i == kLocalTimeCard || i == kLocalIsabelaNear || door ||
           (i >= 0xD00 && i < 0xD20) || SupplyCountedFlag(i) || PlayerOwnFlag(i) || AreaSetupFlag(i);
}

// The tutorial flags that switch a player's abilities on (sMain+0x20F10 holds flags 0x5C0-0x5DF). The player update
// 0x1401F5950 clears the four off switches each frame, then sets one for each of these flags that is clear: 0x5C3 (bit 8)
// -> +0x13C8 INTERACT, 0x5C4 (0x10) -> +0x13CB the camera, 0x5C5 (0x20) -> +0x13C9 ATTACK and AIM (the aim chooser
// 0x1401E9C6E reads it too), 0x5CD (0x2000) -> +0x13CA CALL (its reads 0x1401E2075, 0x1401EC173, 0x1401EC2C8). A 72-hour
// game sets them in its opening (events 00 evm02_0, 02 and 03 place) and at the first survivor's join (uNpc::Join
// 0x14011E064, which runs in the host's game only); both presets set all four. No other tutorial flag is an off switch:
// the others are notice triggers, 0x5CE (0x1401EE0E9) only lets the selector start a scripted move, 0x5D9 enables the
// radio calls (sSCQManager, the host's). Test 63: in the host's Infinity game the guest, who came in through his own new
// game, had 0x5C5 and 0x5CD clear and could not attack or aim; the host's bank never changed them (its previous world had
// them set too), and the guest takes only the host's changes. So these follow the host's bank whole: the guest takes the
// host's value from every bank, in both directions, and his own game's changes are never sent (the host's decide).
inline bool AbilityGateFlag(int i) { return i == 0x5C3 || i == 0x5C4 || i == 0x5C5 || i == 0x5CD; }
inline const char* AbilityGateName(int i)
{
    return i == 0x5C3 ? "INTERACT" : i == 0x5C4 ? "camera" : i == 0x5C5 ? "ATTACK and AIM" : i == 0x5CD ? "CALL" : "?";
}
// Whether the guest's ApplyFlags compares flag i with the host's bank: every flag of the first bank, then only the bits
// the host changed since its last bank, and an ability gate on every bank.
inline bool HostBankCompares(bool haveHost, bool hostChanged, bool abilityGate)
{
    return !haveHost || hostChanged || abilityGate;
}
// An ability gate forced back to the host's value is logged at most once per kGateLineMs per flag (review-v013y C: a
// scene of ours that clears one would otherwise be re-forced and logged on every bank, 10 a second); the write itself
// is never held back. `lastMs` is that flag's last line (0: none yet).
constexpr uint32_t kGateLineMs = 5000;
inline bool GateLineDue(uint32_t& lastMs, uint32_t now)
{
    if (lastMs && now - lastMs < kGateLineMs) return false;
    lastMs = now ? now : 1;
    return true;
}

// --- the story setup's rows: the host's game decides which story characters an area's setup makes (v013n task 1) ---
// The area setup (game task mode 2, step 6: 0x140203573) runs the story walker 0x14030F890 (one call, 0x1402035EF) before
// the zombie population. Unless sMain+0x20E1C bit 4 is set or [sMain+0x20DB8] is a record whose +0x12EC is 0, it walks
// table 0x140D704E0 (21 rows of 0x38 bytes, ended by +0 == 0xFFFF): a row runs when it is not a mode-7 row in gameplay,
// its +8 check (0x14005F9E0, must give 1) and its +4 check (0x14009A580) pass where set, its three +0x10 flags are set,
// its three +0x1C flags clear and its +0xC area is ours (0: any). It then calls its action (+0x30, with the game task in
// rcx only: rdx / r8 / r9 hold leftovers, and none of the 14 actions reads them, rbx, rdi or its home space before
// writing them; B12-B15's 0x14030CB00 reads no argument, B16-B20's 0x14030D8E0 tests its own five flag pairs)
// and, for an event row (+0 neither -1 nor 0), starts that story event (0x140306330) when the action said yes. The
// actions make Isabela (B0, uEm56), the Overtime tank and jeep (B1, B9, B12-B20), Kent for his photo challenge (B6,
// uEm45), Brock (B10, uEm41), the cars of B11, ... Each sets a per-visit flag of its own (Kent's 0xD01); the load clears
// 0xD00-0xFFF at mode 1 step 0 (0x1401FEA3E: 0x1402029D0 kind 1) unless flag 0xD is set (an area change of event 7, 8
// or 0x21, 0x1401FE90C). The guest walked with its own flags at its own time (its load often goes first, the host's
// flags of the same visit come later, the per-visit ones are each game's own: syncing them blocked the guest's Kent,
// 11-01), so it made Kents, Isabelas and tanks the host did not (the owner saw two Kents and one only he fought) and
// missed some the host made. Now the host's game runs its own walker, unchanged, and observes it: each row's action slot
// (+0x30, all 21 set) holds a pass-through (drcoop.cpp StoryRowAction) that notes its row while our hook is inside the
// walker, and the walker calls an action exactly when its row passed every check (0x14030FA14), so the rows noted are
// the rows it ran. The host's latest walk goes in its WorldTick with its area, its age and whether it is its current
// setup (no load since). A guest whose setup finds the host's current walk of its area fresh (StoryHostWalkFresh) runs
// exactly those rows, with the walker's own action and event steps (drcoop.cpp StoryWalk); otherwise the game's own
// walker runs, as with the mod off, alone, faulted or as the host (StoryWalkerFor).
struct StoryRow {
    uint32_t mode;      // +0: 0xFFFFFFFF an action alone, 0xFFFF the end, else a story event the action may start
    uint32_t evt;       // +4: a check through 0x14009A580 (its low byte; 0: none)
    uint32_t c8;        // +8: a check through 0x14005F9E0 that must give 1 (0: none)
    uint32_t area;      // +0xC: the area (0: any)
    uint32_t need[3];   // +0x10: flags that must be set (0: none)
    uint32_t block[3];  // +0x1C: flags that must be clear (0: none)
};
constexpr int kStoryRowsMax = 32;  // (21 rows: bits of a u32)
// The flag part of a row's test (`bank`: the flag bank, flag N = bit N & 7 of byte N / 8, `bankBits` its size; a flag past
// it reads clear) and its area.
inline bool StoryRowFlagsPass(const StoryRow& r, const uint8_t* bank, uint32_t bankBits, uint32_t area)
{
    auto flag = [&](uint32_t f) { return f < bankBits && ((bank[f >> 3] >> (f & 7)) & 1); };
    for (uint32_t f : r.need)
        if (f && !flag(f)) return false;
    for (uint32_t f : r.block)
        if (f && flag(f)) return false;
    return !r.area || r.area == area;
}
// The row's own checks before its flags: a mode-7 row skips gameplay (`gtMode` 3); `c8Ok` / `evtOk` the game's answers
// (asked only when the row sets them).
inline bool StoryRowChecksPass(const StoryRow& r, uint8_t gtMode, bool c8Ok, bool evtOk)
{
    if (r.mode == 7 && gtMode == 3) return false;
    return (!r.c8 || c8Ok) && (!r.evt || evtOk);
}
// After the action (`fnSaid`: its answer, the whole eax, `test eax,eax` at 0x14030FA27; an action-only row ignores it):
// whether the row's event starts. B12 (0x9E) is the table's only event row, and its action 0x14030CB00 has one exit,
// `xor eax,eax` (0x14030CB7B): the walker never starts 0x9E, so neither game does and no "event started" is carried.
inline bool StoryRowStartsEvent(uint32_t mode, bool hasFn, bool fnSaid)
{
    return mode + 1 > 1 && (!hasFn || fnSaid);
}
// Whether any of the table's `n` rows (up to its 0xFFFF end) can run in `area` (+0xC: 0 is any). Table B has rows only
// for areas 200, 300, 30B, 400, 500, 501, 503, 600, 700 and B03: elsewhere (the roof 0x11F too) no walk makes anyone.
inline bool StoryAreaHasRows(const StoryRow* rows, int n, uint32_t area)
{
    for (int k = 0; k < n && rows[k].mode != 0xFFFF; ++k)
        if (!rows[k].area || rows[k].area == area) return true;
    return false;
}
// Guest: the host's latest walk is its current setup (no load since) and of our area (`serial` 0: none yet).
inline bool StoryHostWalkHere(bool current, uint16_t serial, uint16_t hostArea, uint16_t area)
{
    return current && serial && hostArea == area;
}
// ... and of our visit: under kStoryRowsFreshMs old at our step 6 (its age in its WorldTick plus the time since that
// tick: it grows while ticks are lost or stop) and not one an earlier setup of ours already ran. An older walk was made
// before we came (a join in gameplay, a late follower, our own reload after a game over): its rows would bring back a
// fight finished since (Isabela B0, Kent B6, Brock B10, the tank rows), so our own walker runs on the synced flags.
constexpr uint32_t kStoryRowsFreshMs = 10000;
inline bool StoryHostWalkFresh(uint32_t ageMs, uint16_t serial, uint16_t usedSerial)
{
    return ageMs < kStoryRowsFreshMs && serial != usedSerial;
}
// A walk's age now: `ageMs` when last noted at `atMs` plus the time since (a clock behind atMs adds nothing), capped
// (kStorySetupAgeCapMs: the wire's net::kMaxSetupAgeMs).
constexpr uint32_t kStorySetupAgeCapMs = 86400000;
inline uint32_t StorySetupAge(uint32_t now, uint32_t ageMs, uint32_t atMs)
{
    const int32_t since = static_cast<int32_t>(now - atMs);
    const uint64_t age = static_cast<uint64_t>(ageMs) + (since > 0 ? static_cast<uint32_t>(since) : 0u);
    return age < kStorySetupAgeCapMs ? static_cast<uint32_t>(age) : kStorySetupAgeCapMs;
}
// Host, each frame: its walk ages only while its world runs; a frame its loading barrier, load hold or a pause (its
// own or the partner's) holds the world adds nothing (a slower guest reaching step 6 while the host waits for him is
// still of the host's visit).
inline void StorySetupAgeStep(uint32_t& ageMs, uint32_t& atMs, uint32_t now, bool held)
{
    if (!held) ageMs = StorySetupAge(now, ageMs, atMs);
    atMs = now;
}
// Guest, at its setup's step 6: `areaHasRows` (StoryAreaHasRows), `followFirst` (the barrier's BarrierFollowFirst: we
// pass through to the host's exit), `hostHere` / `hostFresh` (above), whether the host is on its way here (`coming`: the
// loading barrier's Coming or Intro) or here (`loaded`: Loaded, and `loadedMs` since the barrier first read it: its tick
// with that walk is at most a second away). A wait sits inside the loading barrier (its text, its Esc way out: the only
// end while the host comes, as at step 7; a time limit would run our walk before the host's arrives, 11-01); none where
// it buys nothing.
enum class StoryRowsUse : uint8_t { Host, Wait, Own };
constexpr uint32_t kStoryRowsHereWaitMs = 3000;
inline StoryRowsUse StoryRowsStep(bool connected, bool areaHasRows, bool followFirst, bool hostHere, bool hostFresh,
                                  bool coming, bool loaded, uint32_t loadedMs)
{
    if (!connected || !areaHasRows || followFirst) return StoryRowsUse::Own;
    if (hostHere) return hostFresh ? StoryRowsUse::Host : StoryRowsUse::Own;
    if (coming) return StoryRowsUse::Wait;
    return loaded && loadedMs < kStoryRowsHereWaitMs ? StoryRowsUse::Wait : StoryRowsUse::Own;
}
// The Loaded count: from the first frame the barrier reads Loaded (`since` 0: not yet); it ends with the wait (since = 0).
inline uint32_t StoryLoadedMs(uint32_t& since, bool loaded, uint32_t now)
{
    if (loaded && !since) {
        since = now ? now : 1;
        return 0;
    }
    return since ? now - since : 0;
}
// Which walk the setup's step 6 runs: the game's own walker, unless we are a guest (not faulted) whose step 6 chose the
// host's walk of this very area (`hostOfArea`); then StoryWalk runs exactly its rows.
enum class StoryWalker : uint8_t { Original, HostRows };
inline StoryWalker StoryWalkerFor(bool dead, bool guest, StoryRowsUse use, bool hostOfArea)
{
    return !dead && guest && use == StoryRowsUse::Host && hostOfArea ? StoryWalker::HostRows : StoryWalker::Original;
}
// StoryWalk's rows: the host's (`forced`) run whatever our own walker's opening test (`ownWalkRuns`: sMain+0x20E1C bit 4,
// the +0x20DB8 record) says, as the host's walk already passed its own; the rows our own flags pass (`ownPass`, for the
// log) count only where our walker would walk.
struct StoryWalkRows { uint32_t run, own; };
inline StoryWalkRows StoryWalkPlan(uint32_t forced, uint32_t ownPass, bool ownWalkRuns)
{
    return {forced, ownWalkRuns ? ownPass : 0u};
}
// Host: its walk stays its current setup until its game task leaves the area (a load, an area change, the title, a game
// over, a new game, an unload).
inline bool StorySetupEnds(uint8_t mode, bool unloading)
{
    return unloading || mode == 0 || mode == 1 || mode == 4 || mode == 8 || mode == 10 || mode == 18 || mode == 255;
}
// "0 6 12" for the rows set in `rows` ("none" for 0).
inline void StoryRowsText(uint32_t rows, char* out, size_t cap)
{
    size_t n = 0;
    if (cap) out[0] = 0;
    for (int k = 0; k < kStoryRowsMax && cap; ++k)
        if (rows >> k & 1) {
            const int w = snprintf(out + n, cap - n, "%s%d", n ? " " : "", k);
            if (w < 0 || static_cast<size_t>(w) >= cap - n) break;
            n += static_cast<size_t>(w);
        }
    if (!n && cap) snprintf(out, cap, "none");
}

// --- a survivor held by one Frank (item 44; drcoop.cpp HolderOf, NoteFrankActions, UpdateHostUnits) ---
// A survivor a Frank holds by the hand or carries (in one hold group with him) follows him until let go: another
// Frank's call skips it (until 0.13 the call took it and its AI, run with mpPlayer swapped to the caller, pulled it to
// him: the teleport), and while held its leader is its holder whatever the last call said. `holder` / `caller` /
// `leader`: 0 our Frank, 1 the partner's, -1 none.
// A character a Frank asked to talk to (TalkRequest 0x14011CE80: npc +0x13D0 the Frank, +0x13DC kind 2 talk / 8 give)
// runs its update on the host with that Frank as mpPlayer (task 6b, test 49: the guest's press on Isabela left P2's
// request, "its talker <P2>", and nothing started in 105 s while the host's own press worked at once). In single player
// the asker is always mpPlayer; its FSM's talk check (PlayerTalkEx 0x1402C4C20) reads only the request and the
// character's free flags ([+0x1D48]+0x50, its vtbl+0x298), which its own update sets. `requestBy`: the Frank in the
// request now (-1 none); `lastBy` / `sinceLastMs`: the last one seen; it keeps running as him for kTalkerRunsMs.
constexpr uint32_t kTalkerRunsMs = 1000;
inline int TalkerRunsAs(int requestBy, int lastBy, uint32_t sinceLastMs)
{
    if (requestBy >= 0) return requestBy;
    return lastBy >= 0 && sinceLastMs < kTalkerRunsMs ? lastBy : -1;
}
// The Frank a character's host-run update runs as: the talker (TalkerRunsAs) unless a Frank holds it, else the one
// chosen before (`chosen`: its leader, which is its holder while held, or EnemyTargetFor's). Review-v013g F2: a talk or
// give request by the other Frank on a hand-held survivor must not turn its hand pose to him (item 44 again).
inline int HostRunAs(int holder, int talker, int chosen) { return talker >= 0 && holder < 0 ? talker : chosen; }
inline bool CallSkipsHeld(int holder, int caller) { return holder >= 0 && holder != caller; }
inline int LeaderWhileHeld(int holder, int leader) { return holder >= 0 ? holder : leader; }
// Who holds survivor u (HolderOf): `carryFrank`, the Frank in a carry group with it (kinds 8 / 9, IsCarryKind: the
// survivor's own hug 0x12 or catch 0x13 is no hold), else `handFrank`, the Frank whose hand it holds (HandHoldStep). A
// rescued survivor (state 3 and on: calls skip it) has none.
inline int SurvivorHolder(int state, int carryFrank, int handFrank = -1)
{
    if (state >= 3) return -1;
    return carryFrank >= 0 ? carryFrank : handFrank;
}
// The hand hold (item 44, v013f; from the exe). A Frank's selector, in his own update, picks his offer from the list
// of characters offering one (0x1401F49B0, called at 0x140134064: sSMManager +0x40 / +0x48, entries {unit, kind}): so
// either Frank can be offered a survivor's hand (kind 3), leader or not. His INTERACT on it (0x1401EBE89: kind 3 ->
// 0x1401EC022) leaves a request on the survivor naming HIM (TalkRequest 0x14011CE80: +0x13D0 the Frank, +0x13DC 3,
// +0x13D8 the hand: 1 while his +0x18B8 is free, else 0) and, when 0x1402AD0E0 finds mpPlayer's hand point (0x140131BA0)
// in reach, starts his action 0x15. The survivor's own brain then runs command 0x15 (+0x1650) and its hand pose
// (0x140146370, from 0x140115EB0) reaches every frame for mpPlayer's hand point (+0x18C0, or +0x18D0 with +0x1688 set)
// and writes itself into mpPlayer's hand slot (+0x18B0 / +0x18B8, 0x14014677F; the player's update clears the slots at
// its end, 0x140132A1F). On the host its update runs with its LEADER as mpPlayer (UpdateHostUnits), so after the
// other Frank's call the survivor reached for the caller's hand: the teleport of item 44, and the slot named the
// caller (review-v013d finding 1). Now the Frank in the kind-3 request holds its hand (`requestBy`, 0 / 1, -1 none):
// from his request until the hand is taken (command 0x15, `handCommand`) or kHandAskMs pass, and while command 0x15
// runs. Its holder is its leader meanwhile (LeaderWhileHeld: mpPlayer is he, from the update that takes the request
// on), the other Frank's call skips it (CallSkipsHeld), and he stays its leader after the hold.
// The hand is held (HandHeld) while command 0x15 runs with +0x1684 set: the command's init (0x14029DD70) places the
// survivor at mpPlayer's hand point and sets +0x1684 (0x14029DEFE) when its reach test passes; the hand pose runs only
// while +0x1684 is set (0x140115ED4) and clears it when it fails (0x140115F6F, the let-go); every other command's init
// clears it (0x14029B984 and the rest). So a let-go ends the hold even if +0x1650 kept 0x15 (review-v013g F5: the old
// `rno <= 1` is not what the pose reads). The uNpc update (0x14011BEA0) clears the request at its end (0x14011C64A);
// one is left only by an update that returned early (0x14011C027, 0x14011C050) or did not run, and such a request is
// no new ask (`left`, HandRequestLeft; review F3). An ask while the hand is held is ignored (F4). The ask's time
// counts only the steps it was stepped (at most kHandStepMs each), so a pause does not end it (F3).
constexpr uint32_t kHandAskMs = 1500, kHandStepMs = 100;
constexpr uint32_t kCmdHand = 0x15;
inline bool HandHeld(uint32_t command, uint8_t handOn) { return command == kCmdHand && handOn != 0; }
// Review v013h finding 11: a request left untaken after its ask ran out (or one ignored while the hand was held) is no
// hold, but the survivor's update may still take it once its early return ends. So for each update while it stands
// (`relit`) its Frank is the holder again (the update runs with him as mpPlayer, and a take keeps him, as a fresh ask's
// does); an update that leaves it standing ends that again (HandRequestLeft), so between updates it holds nothing.
struct HandHold {
    int8_t   who = -1;   // the Frank who asked for / holds the hand, -1 none
    int8_t   left = -1;  // the request its last update left untaken (-1 none)
    bool     held = false;
    bool     relit = false;  // `who` is a left request's, for this update only
    uint32_t askMs = 0;   // the ask's time so far (stepped)
    uint32_t lastMs = 0;  // the last step
};
inline int HandHoldStep(HandHold* h, int requestBy, bool handHeld, uint32_t now)
{
    const uint32_t step = h->lastMs ? (now - h->lastMs < kHandStepMs ? now - h->lastMs : kHandStepMs) : 0;
    h->lastMs = now ? now : 1;
    const bool fresh = requestBy >= 0 && requestBy != h->left;  // (not the one its last update left)
    if (fresh && !(h->held && handHeld)) {  // (a new ask; none while the hand is held)
        h->who = static_cast<int8_t>(requestBy);
        h->held = false;
        h->askMs = 0;
    }
    if (h->who >= 0) {
        if (handHeld) {
            h->held = true;
            return h->who;
        }
        if (!h->held && (h->askMs += step) < kHandAskMs) return h->who;  // (asked; the hand not taken yet)
        h->who = -1;  // (let go, or the ask came to nothing)
        h->held = false;
        h->askMs = 0;
    }
    if (requestBy < 0 || handHeld) return -1;
    h->who = static_cast<int8_t>(requestBy);  // (a left request still standing: this update's, finding 11)
    h->relit = true;
    h->askMs = 0;
    return h->who;
}
// After the survivor's update: the request it left (-1: taken, as a full update does). A relit request still left is
// no hold again (finding 11); one taken keeps its Frank as a fresh ask's does.
inline void HandRequestLeft(HandHold* h, int requestAfter)
{
    if (h->relit && requestAfter >= 0 && !h->held) h->who = -1;
    h->relit = false;
    h->left = static_cast<int8_t>(requestAfter);
}
// A memo with no hold and no request left: its slot is free.
inline bool HandMemoFree(const HandHold& h) { return h.who < 0 && h.left < 0; }
// Keeps the entries of list[0..n) that are among listed[0..ln) (order not kept): the new count. (Host: the survivors
// SurvivorAskHook noted, pruned of units no longer listed, as PhotoMirrorPrune does: a new unit at a dead one's address
// got its shadow, review-v013c F2.)
template <typename T, typename U>
inline int KeepListed(T* list, int n, const U* listed, int ln)
{
    for (int i = 0; i < n;) {
        bool there = false;
        for (int j = 0; j < ln && !there; ++j) there = list[i] == listed[j];
        if (there) ++i;
        else list[i] = list[--n];
    }
    return n;
}

// --- the guest's survivors-rescued scene (drcoop.cpp EscortFrame, EscortStartHook; item 38) ---
// Our own game's start (area setup step 6, on +0xE5 from our own arrival pass) is skipped while connected: the scene
// plays only for the host's (net::EscortScene), in its area, once a survivor rescued in the host's table (state 3,
// the scene's subjects) stands here as a unit; with none its camera held on an empty room for seconds (12-05: a story
// cutscene had handed the survivors in, our arrival pass still set +0xE5). Still setting the area up (mode 2, step 6
// not yet run), our own setup starts it (AtSetup: +0xE5); kEscortWaitMs after the host's start it is dropped.
enum class EscortStep : uint8_t { Wait, AtSetup, Start, Drop };
constexpr uint32_t kEscortWaitMs = 30000;
inline EscortStep EscortStepFor(bool ourArea, uint8_t mode, uint8_t step, bool hudUp, int rescuedHere,
                                 uint32_t waitedMs)
{
    if (waitedMs > kEscortWaitMs) return EscortStep::Drop;
    if (!ourArea || rescuedHere <= 0) return EscortStep::Wait;
    if (mode == 2 && step <= 6) return EscortStep::AtSetup;
    return mode == 3 && hudUp ? EscortStep::Start : EscortStep::Wait;
}
// Guest, our own area setup's start (EscortStartHook, +0xE5): only the host's scene, in its area, with a rescued
// survivor here (EscortStepFor's conditions); else skipped, and EscortFrame starts it later (review-v013c F3).
inline bool EscortSetupStarts(bool hostScene, bool sameArea, int rescuedHere)
{
    return hostScene && sameArea && rescuedHere > 0;
}

// --- limits on what the partner's messages make here ---
// The game's model list (sSMManager +0x40A8, counted at +0x40A0) has room for 2053 and no check: one more is written
// past the manager. Copies of the partner's things are made only while this much of it is free (the game's own fills and
// spawns take the rest).
constexpr uint32_t kModelListRoom = 2053, kModelListKept = 53;
inline bool ModelRoomFor(uint32_t listed) { return listed + kModelListKept < kModelListRoom; }
// The partner's lying items and queens: up to kBurst at once (a load's held reports, a blast in a store) and
// kPerSecond for good, many times what two players and their zombies drop.
struct MakeBudget {
    static constexpr uint32_t kBurst = 256, kPerSecond = 8;
    uint32_t used = 0;    // of the burst, in 1/1000
    uint32_t lastMs = 0;
    bool Take(uint32_t nowMs)
    {
        const uint32_t since = nowMs - lastMs;  // (a clock step back reads as a long time: the budget is whole again)
        lastMs = nowMs;
        const uint32_t back = since > 60000 ? kBurst * 1000 : since * kPerSecond;
        used = used > back ? used - back : 0;
        if (used + 1000 > kBurst * 1000) return false;
        used += 1000;
        return true;
    }
};
// Animation time from a sample at `t` to `rt`, for the frame it has reached by now. Bounded: the game counts a frame down
// by the motion's length until it fits, so a sample half the clock away would keep it counting.
constexpr int32_t kAnimAheadMaxMs = 10000;
inline float AnimAheadMs(uint32_t rt, uint32_t t)
{
    const int32_t ms = static_cast<int32_t>(rt - t);
    return static_cast<float>(ms > kAnimAheadMaxMs ? kAnimAheadMaxMs : ms < -kAnimAheadMaxMs ? -kAnimAheadMaxMs : ms);
}
// Whether a zombie's or enemy's copy may be given the host's state `rno` (mode, action, step, from the low byte up): the
// class runs its action by table[mode][action] with no check once it thinks on its own again (the host stopped sending,
// or the link ended). The numbers are the tables' sizes (notes/reference/enemies.md section 3; every state in 300 logs
// is inside them); kAnyAction: that mode has one handler and reads no action. Mode 3 is a hold, by its kind: the
// holder's side has 28 and none for 7, 0x12 and 0x13. A class not listed (vehicles, uEm5a) is taken as sent.
constexpr uint8_t kAnyAction = 0xFF;
struct ActionTables {
    const char* cls;
    uint8_t     n[3];     // actions of modes 0, 1, 2
    bool        ownHold;  // mode 3 is a handler of its own
};
constexpr uint8_t kZombieActions[] = {22, 9, 24};
constexpr ActionTables kEnemyActions[] = {
    {"uEm40", {kAnyAction, kAnyAction, 12}, false}, {"uEm41", {9, 12, 6}, false},  {"uEm43", {10, 5, 5}, false},
    {"uEm44", {17, 6, 5}, false},                   {"uEm45", {11, 11, 7}, false}, {"uEm46", {9, 2, kAnyAction}, true},
    {"uEm47", {13, 3, 12}, false},                  {"uEm48", {12, 10, 6}, false}, {"uEm49", {8, 8, 4}, false},
    {"uEm4a", {13, 15, 6}, false},                  {"uEm4b", {11, 15, 8}, false}, {"uEm4d", {28, 7, 10}, false},
    {"uEm4e", {10, 4, 3}, false},                   {"uEm4f", {11, 6, 9}, false},  {"uEm53", {kAnyAction, kAnyAction, 12}, false},
    {"uEm54", {9, 9, 4}, false},                    {"uEm55", {kAnyAction, kAnyAction, 2}, false}, {"uEm56", {2, 1, 3}, true},
};
inline bool HolderKind(uint8_t kind) { return kind < 28 && kind != 7 && kind != 0x12 && kind != 0x13; }
inline bool ActionInTable(const uint8_t (&n)[3], bool ownHold, uint32_t rno)
{
    const uint8_t mode = static_cast<uint8_t>(rno), action = static_cast<uint8_t>(rno >> 8);
    if (mode < 3) return n[mode] == kAnyAction || action < n[mode];
    return mode == 3 && (ownHold || HolderKind(action));
}
inline bool ZombieRnoOk(uint32_t rno)
{
    if (static_cast<uint8_t>(rno) == 4) return static_cast<uint8_t>(rno >> 8) < 4;
    return ActionInTable(kZombieActions, false, rno);
}
inline bool EnemyRnoOk(const char* cls, uint32_t rno)
{
    for (const ActionTables& t : kEnemyActions)
        if (cls && strcmp(t.cls, cls) == 0) return ActionInTable(t.n, t.ownHold, rno);
    return true;
}
// How many steps story event `id` has: the table's ids point at runs of 0x80-byte steps that lie one after another, so a
// run ends where the next one begins; the last id points past the steps and has none.
inline uint32_t EventStepCount(const uintptr_t* table, uint32_t ids, uint32_t id, size_t stepSize)
{
    if (id >= ids) return 0;
    uintptr_t next = 0;
    for (uint32_t k = 0; k < ids; ++k)
        if (table[k] > table[id] && (!next || table[k] < next)) next = table[k];
    return next ? static_cast<uint32_t>((next - table[id]) / stepSize) : 0;
}

// --- a record the host's survivor table has and ours lacks (drcoop.cpp ApplySurvivors; test 57, 12-10) ---
// A character's init 0x140116A60 (called by 61 survivor and story classes' inits) makes its sNpcManager record
// (0x14008AFE0) when the table has none of its class; from then on each area load spawns it from that record (arrival
// pass 0x14008FB70 -> 0x140090640) and its init reads the record's bits (+0x50). Isabela (uNpc83) calls it only when
// made with mGameFlowNo 680 (+0x2F40, 0x1402E373E), in the area load at stage 680: the host's reload of 0x401 had it,
// the guest's same reload ran a second before the host's stage 680 reached it and made the stage-670 Isabela with no
// record, and none of its later loads made her (50 records on the host, 49 on the guest). The guest makes the host's
// record its table lacks with the game's maker and the host's fields: in a world of the host's (not while our game loads
// one), for a class its game has (a class name cut at 8 characters names none). Guarded (review-2 finding 3): only a
// character's class ("uNpc"), in gameplay (mode 3, the area not unloading, no area change of ours open: a made record's
// area and place would skip PassWindow's keeps), each name at most once per world of ours, and none once a make went
// wrong in this session (HostRecordMade).
struct HostRecordAsk {
    bool ours, classHere, npcClass, gameplay, passOpen, madeThisWorld, makerOff, worldLoading, hostLeftWorld;
};
inline bool MakeHostRecord(const HostRecordAsk& a)
{
    return !a.ours && a.classHere && a.npcClass && a.gameplay && !a.passOpen && !a.madeThisWorld && !a.makerOff &&
           !a.worldLoading && !a.hostLeftWorld;
}
// The maker's call checked (0x14008AFE0 returns the record it appended at +0x58[count] and counts it at +0x48; null
// when its allocation failed): the count grew by exactly one, that new entry is the record returned, and its name
// (+0x08) is the host's. Any other outcome: nothing is written into it and no record is made again this session.
inline bool HostRecordMade(uint32_t countBefore, uint32_t countAfter, bool newEntryIsRecord, bool nameMatches)
{
    return countAfter == countBefore + 1 && newEntryIsRecord && nameMatches;
}

// --- the security-room requests: the host's game judges them (drcoop.cpp "survivor requests"; items 31-33, 47) ---
// The six timed requests (scoop table 0x140CBD220 category 0x80, the only ones): 0x60 Kindell's Betrayal, 0x61
// Ronald's Appetite, 0x63 Floyd the Sommelier, 0x64 Simone (a handgun), 0x65 Paul's Present, 0x66 Cheryl's Request.
// Each is open while its bit (id - 0x60) of sNpcManager +0xF8 is set (setters 0x140212930..0x140212AC0) and done when
// its giver's talk calls 0x1400908B0 (10000 PP, then banner kind 8, bit cleared). Only 0x60 / 0x61 fail with a banner
// (kind 4) and their group leaving (state 11): when Frank leaves the security room with the bit set (0x14008A4F0) or at
// the window end (0x1400907B0, a no-op for the other four). The tracker sets the scoop's end flag (+0x18) at the window
// end; banner kind 8 sets the end and won (+0x1C) flags.
constexpr uint8_t kRequestBits = 0x7B;  // (bit 2, id 0x62: no such request)
inline bool RequestId(int id) { return id >= 0x60 && id <= 0x66 && id != 0x62; }
inline bool RequestFailBanner(int id) { return id == 0x60 || id == 0x61; }
// Guest: our manager's +0xF8 with the host's open requests (RequestsFrame): its request bits the host's, every other
// bit ours. (+0xF8 is a dword in the exe: mov 0x14009027A, and 0x1400909E7 / 0x140090827, cmp 0x14008A4F8.)
inline uint32_t RequestsMerged(uint32_t ours, uint32_t hosts)
{
    return (ours & ~static_cast<uint32_t>(kRequestBits)) | (hosts & kRequestBits);
}
inline const char* RequestName(int id)
{
    switch (id) {
    case 0x60: return "Kindell's Betrayal";
    case 0x61: return "Ronald's Appetite";
    case 0x63: return "Floyd the Sommelier";
    case 0x64: return "Simone's handgun";
    case 0x65: return "Paul's Present";
    case 0x66: return "Cheryl's Request";
    default: return "not a request";
    }
}
// A request scoop's end or won flag (0x365 0x366 0x37A-0x37D, 0x9A5 0x9A6 0x9B9-0x9BC): the host's verdict. The guest's
// own tracker sets the end flag by itself at the window end, also while the host's Frank, in the security room, holds
// Kindell's and Ronald's open (their windows stop there): never reported to the host, never taken from the guest.
inline bool RequestScoopFlag(int i)
{
    return i == 0x365 || i == 0x366 || (i >= 0x37A && i <= 0x37D) ||  // (end)
           i == 0x9A5 || i == 0x9A6 || (i >= 0x9B9 && i <= 0x9BC);    // (won)
}
// A psychopath's death flag (0x501-0x51F, 0x57C / 0x57D: set by his own death code, enemies.md section 2.2; the rows of
// table D ask for his defeat event on it): the host's. A guest's copy never sets one (its Think is skipped, the four
// classes with their own Think call too), so ours is from an enemy of our own game's (12-05: our own Kent's 0x50C went
// to the host after his defeat had started there): never reported, never taken from the guest.
inline bool DefeatFlag(int i) { return (i >= 0x501 && i <= 0x51F) || i == 0x57C || i == 0x57D; }
// A story event a psychopath's death asks for: the events of story table D (D0-D17, notes/reference/events.md), each row
// needing his death flag: Carlito's 0x0A (D0: +0x502), 0x11 (D1: +0x503), 0x85 (D3 / D4: +0x501 or 0x506) and 0x26 (D7:
// +0x504), Steven's 0x16 (D2: +0x507), Isabela's 0x1B (D5: +0x508), Larry's 0x2D (D8: +0x505) and 0x72 (D9: +0x51B), the
// Overtime ending 0x86 (D10: +0x51E), Kent, Cliff, Cletus, Sean, Adam, Jo and Paul defeated (0x46-0x4C, D11-D17). Only
// the host's game starts one: the guest never asks for it, and the host drops a partner's ask for it. Not D6's 0x1C
// (Isabela's stage 1240): row C7 asks for it with no death flag (+0x11D !0x11F,0x11E), so it is not only a defeat's.
inline bool DefeatEvent(uint32_t id)
{
    return id == 0x0A || id == 0x11 || id == 0x16 || id == 0x1B || id == 0x26 || id == 0x2D ||
           (id >= 0x46 && id <= 0x4C) || id == 0x72 || id == 0x85 || id == 0x86;
}
// A psychopath's scene (events.md: the evb encounters 0x36-0x43, Kent's photo events 0x70-0x76 and 0x9F, the defeats
// above). Only the host's game starts one by its own clock, scoop, rows or units (12-05: the guest's row C46 asked for
// Kent's 0x71 before the host's; Kent's own update asks for 0x70 and 0x76 at 0x14022CA50 / 0x140231E45): the guest's
// game asks for one only from a zone its Frank stands in (`zone`: HitActionHook's ask) or while the host's Frank is in
// no area of ours (below), and never for a defeat. The host's start comes to the guest as every start does.
// Sean's 0x3A and Cletus's 0x42 are also asked for by a door object our Frank uses (uOm137 0x140199F20, uOm11d
// 0x1401946B0), never by a row or a clock: theirs are his own, as a zone's (review).
inline bool PsychoEvent(uint32_t id)
{
    if (id == 0x3A || id == 0x42) return false;
    return (id >= 0x36 && id <= 0x43) || (id >= 0x70 && id <= 0x76) || id == 0x9F || DefeatEvent(id);
}
// Review v013h, finding 4: the host's game starts a row's, clock's or unit's scene only while its own Frank stands in
// that area (rows C45 / C46 test the area, Kent's timer is his unit's). With the host's Frank not loaded in our area
// (`hostHere` false), our game's ask goes to the host as before 479c2f4: the host's game starts it for both (its Frank is
// taken to the scene's place, as with any of the partner's asks), so the scene's story flags are set in the host's game
// and reach ours as its others do; ours sets none of its own. Never released: a defeat (its death flag is the host's
// enemy's), Kent's setup 0x73 (no area change: it plays where the host's Frank is) and his grade chain 0x74-0x76 (graded
// with the host's photo numbers, KentGradeAnswer).
inline bool KentGradeChain(uint32_t id) { return id >= 0x73 && id <= 0x76; }
inline bool PsychoAskHostOnly(uint32_t id, bool zone, bool hostHere)
{
    if (DefeatEvent(id) || (!zone && KentGradeChain(id))) return true;
    return !zone && hostHere && PsychoEvent(id);
}

// The host's survivor banners (net::SurvivorNotice) the guest's HUD shows too: 1 joined, 2 died, 9 left us (turned on
// the Franks: the defection, item 65), 4 / 8 a request failed / done. Kinds 3, 5-7 are never sent.
inline bool NoticeReplayed(int kind) { return kind == 1 || kind == 2 || kind == 4 || kind == 8 || kind == 9; }

// --- one-time PP bonuses, Dead Rising 2 style (the owner 12-03: one object in the host's world, both players paid) ---
// The 14 mall-object award sites (AddPP category 5; notes/reference/photos.md section 8): each pays one bonus of its
// kind or, for six kinds, the kind's all-done award (made just before the last one's own award).
enum class BonusKind : uint8_t { Treadmill, Microwave, Rack, Sandbag, Dish, Stove, Servbot, Ride };
struct BonusSite {
    uint64_t  site;
    BonusKind kind;
    bool      all;
};
constexpr BonusSite kBonusSites[] = {
    {0x140171A86, BonusKind::Treadmill, true}, {0x140171AA7, BonusKind::Treadmill, false},
    {0x14019377B, BonusKind::Microwave, true}, {0x14019379C, BonusKind::Microwave, false},
    {0x140194A16, BonusKind::Ride, false},     {0x1401971AE, BonusKind::Rack, true},
    {0x1401971D0, BonusKind::Rack, false},     {0x14019750A, BonusKind::Servbot, false},
    {0x140198D65, BonusKind::Sandbag, true},   {0x140198D86, BonusKind::Sandbag, false},
    {0x14019A32F, BonusKind::Dish, true},      {0x14019A351, BonusKind::Dish, false},
    {0x14019C8DF, BonusKind::Stove, true},     {0x14019C900, BonusKind::Stove, false},
};
inline const BonusSite* BonusSiteAt(uint64_t site)
{
    for (const BonusSite& s : kBonusSites)
        if (s.site == site) return &s;
    return nullptr;
}
// The done flag a kind's object sets before its award (treadmills 0x7C6-0x7CB by the table 0x1411BEAF0, microwaves
// 0x781 + n, stoves 0x791 + n, the racks' stage-table flags, the Servbot head's 0x7CC, sandbags 0x7CD-0x7D0).
inline bool BonusFlagOfKind(BonusKind k, int f)
{
    switch (k) {
    case BonusKind::Treadmill: return f >= 0x7C6 && f <= 0x7CB;
    case BonusKind::Microwave: return f >= 0x781 && f <= 0x789;
    case BonusKind::Stove: return f >= 0x791 && f <= 0x795;
    case BonusKind::Rack: return f == 0x7C1 || f == 0x7C2 || f == 0x7C4 || f == 0x7C5;
    case BonusKind::Servbot: return f == 0x7CC;
    case BonusKind::Sandbag: return f >= 0x7CD && f <= 0x7D0;
    default: return false;
    }
}
// A bonus's key (net::BonusPaid): its done flag, a dish 0x1000 + its bit (0-17, the save word +0x64A0), the ride 0x1100
// (+0x64A4 bit 15), a kind's all-done award 0x1200 + kind; -1 when the award cannot be told apart (`flag`: the flag its
// function set last on this thread, `dish`: the dish bit newly set, -1 none).
constexpr int kBonusDishKey = 0x1000, kBonusRideKey = 0x1100, kBonusAllKey = 0x1200, kBonusDishes = 18;
inline int BonusKey(const BonusSite& s, int flag, int dish)
{
    if (s.all) return kBonusAllKey + static_cast<int>(s.kind);
    if (s.kind == BonusKind::Ride) return kBonusRideKey;
    if (s.kind == BonusKind::Dish) return dish >= 0 && dish < kBonusDishes ? kBonusDishKey + dish : -1;
    return BonusFlagOfKind(s.kind, flag) ? flag : -1;
}
// What a key sets in the receiver's world before its award: a flag (>= 0), else -1 (dish / ride / all-done).
inline int BonusKeyFlag(int key) { return key >= 0x781 && key <= 0x7D1 ? key : -1; }
inline int BonusKeyDish(int key) { return key >= kBonusDishKey && key < kBonusDishKey + kBonusDishes ? key - kBonusDishKey : -1; }
inline bool BonusKeyValid(int key)
{
    if (BonusKeyFlag(key) >= 0) {
        for (int k = 0; k <= static_cast<int>(BonusKind::Servbot); ++k)
            if (BonusFlagOfKind(static_cast<BonusKind>(k), key)) return true;
        return false;
    }
    return BonusKeyDish(key) >= 0 || key == kBonusRideKey || (key >= kBonusAllKey && key <= kBonusAllKey + 5);
}
// What the game pays for a key (its award site's own arguments, r8d and r9d, category 5): 2,000 for one treadmill,
// microwave, rack, sandbag or stove, 1,000 for one dish, 10,000 for the Servbot head, the ride and each all-done award;
// banners 0x105-0x117. -1 for a key that is not a bonus. The partner's award is paid from here, never from its message.
inline int32_t BonusAmountOf(int key)
{
    if (!BonusKeyValid(key)) return -1;
    if (key == 0x7CC || key == kBonusRideKey || key >= kBonusAllKey) return 10000;
    return BonusKeyDish(key) >= 0 ? 1000 : 2000;
}
inline int32_t BonusBannerOf(int key)
{
    // By BonusKind (treadmill, microwave, rack, sandbag, dish, stove, Servbot head): one of a kind, a kind's all-done.
    constexpr int32_t kOne[] = {0x116, 0x105, 0x109, 0x10D, 0x10B, 0x107, 0x10F};
    constexpr int32_t kAll[] = {0x117, 0x106, 0x10A, 0x10E, 0x10C, 0x108};
    if (!BonusKeyValid(key)) return -1;
    if (key >= kBonusAllKey) return kAll[key - kBonusAllKey];
    if (key == kBonusRideKey) return 0x110;
    if (BonusKeyDish(key) >= 0) return kOne[static_cast<int>(BonusKind::Dish)];
    for (int k = 0; k <= static_cast<int>(BonusKind::Servbot); ++k)
        if (BonusFlagOfKind(static_cast<BonusKind>(k), key)) return kOne[k];
    return -1;
}
// The partner's BonusPaid is refused (nothing set, nothing paid) unless its key is a bonus and its amount and banner
// are the ones our game pays for that key.
inline bool BonusPaidMatches(int key, int32_t amount, uint32_t banner)
{
    return BonusAmountOf(key) > 0 && amount == BonusAmountOf(key) && static_cast<int64_t>(banner) == BonusBannerOf(key);
}
// The bonuses our Frank was paid for in this world (our game's awards and the partner's), each once: reset at every
// load (a reload's flags are its save's again).
struct BonusBook {
    uint16_t keys[64];
    int      n = 0;
    bool Has(int key) const
    {
        for (int i = 0; i < n; ++i)
            if (keys[i] == key) return true;
        return false;
    }
    void Add(int key)
    {
        if (key >= 0 && !Has(key) && n < 64) keys[n++] = static_cast<uint16_t>(key);
    }
};
// Our game's own award: paid and told (a bonus not yet ours), held back (the partner's message paid us for it
// already: both games saw the same completion) or paid untold (not told apart, as the base game).
enum class BonusOwn : uint8_t { PayAndTell, Held, PayUntold };
inline BonusOwn BonusOwnAward(const BonusBook& b, int key)
{
    return key < 0 ? BonusOwn::PayUntold : b.Has(key) ? BonusOwn::Held : BonusOwn::PayAndTell;
}
// The partner's award: paid here unless our Frank already has it (our game's own, or an earlier message).
inline bool BonusPartnerPays(const BonusBook& b, int key) { return BonusKeyValid(key) && !b.Has(key); }
// Our awards' messages on their way to the partner (review-round3b F2), in order. One the session refused while the link
// holds (its send queue was full) goes again next frame, ahead of later ones, as survivor PP does; one refused with the
// link down, or one that cannot be encoded, is lost, as an award made while unlinked is. Bounded: a full outbox drops
// its oldest. Cleared at a load and when the link is lost (the partner's book is another world's by then).
template <class M, int N> struct BonusOutbox {
    M   m[N];
    int n = 0;
    bool Push(const M& x)  // false: the oldest was dropped to make room
    {
        const bool room = n < N;
        if (!room) Pop();
        m[n++] = x;
        return room;
    }
    void Pop()
    {
        if (n <= 0) return;
        for (int i = 1; i < n; ++i) m[i - 1] = m[i];
        --n;
    }
    void Clear() { n = 0; }
};
enum class BonusSend : uint8_t { Told, Again, Lost };
inline BonusSend BonusSendResult(bool encoded, bool accepted, bool linkUp)
{
    return encoded && accepted ? BonusSend::Told : encoded && linkUp ? BonusSend::Again : BonusSend::Lost;
}
// The partner's award as it arrives (taken every frame: one left in the session would hold the reliable channel):
// paid in plain gameplay, kept a while through a scene, a pause or an area change, dropped at our title, a load or our
// game over (mode 0 / 255 / 8 / 18, or no gameplay yet since a load): a world we are not in, whose bonuses come with its
// flags, unpaid (a guest who joins later gets nothing for them).
enum class BonusArrival : uint8_t { Pay, Keep, Drop };
inline BonusArrival BonusArrivalFor(uint8_t mode, bool worldLoading, bool unloading)
{
    if (worldLoading || mode == 0 || mode == 255 || mode == 8 || mode == 18) return BonusArrival::Drop;
    return mode == 3 && !unloading ? BonusArrival::Pay : BonusArrival::Keep;
}
// The partner's awards kept so far are dropped, unpaid, when the link is lost and whenever a frame's arrivals would be
// dropped (our title, a load, a game over), linked or not: a world that comes after never pays them.
inline bool BonusKeptDropped(bool linked, BonusArrival a) { return !linked || a == BonusArrival::Drop; }
// P2's hits never break a sandbag here: its flag goes on any destroying hit but its PP only to mpPlayer, so a P2
// replayed break locked the bonus away unpaid (0.10). The partner's break pays in his game and reaches ours by message.
inline bool P2SandbagHitDropped(bool byP2, bool sandbag) { return byP2 && sandbag; }
// Sandbags synced (the owner 12-03: "them breaking should be synced up"): a bag that breaks in either game, whoever broke
// it, breaks in the other too. The game whose bag broke tells (SandbagBreak): one of its bags seen whole is now broken
// (+0x142C) and was not broken here for the partner. The receiver breaks its own bag of that area, found by the anchor
// +0x1410 within kSandbagMatchCm, through its state (+0x12EC = 0, +0x142C = 1): the bag's post-update 0x140198690
// fades it out and turns its hit shapes off, and its hit handler 0x140198A50 skips a broken bag, so the copy sets no
// flag and pays no PP (the PP is BonusPaid's). The burst and sound of the break are not played there.
constexpr float kSandbagMatchCm = 100.0f;
inline bool SandbagTells(bool wasBroken, bool broken, bool brokenForPartner)
{
    return !wasBroken && broken && !brokenForPartner;
}
inline bool SandbagSame(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz <= kSandbagMatchCm * kSandbagMatchCm;
}
inline float SandbagDist(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
// Which of our bags within kSandbagMatchCm is the partner's (review-round3c F1: the first one found could be a
// neighbor's): the nearest; a whole one wins over a broken one only when it is at most kSandbagPreferWholeCm farther
// (the same bag's anchor is the same placement in both games, so a clearly nearer broken bag is his: "ours was broken
// already", not a neighbor broken in its place).
constexpr float kSandbagPreferWholeCm = 25.0f;
inline bool SandbagPickBetter(float dist, bool broken, float bestDist, bool bestBroken)
{
    if (broken != bestBroken && fabsf(dist - bestDist) <= kSandbagPreferWholeCm) return !broken;
    return dist < bestDist;
}
// The partner's break as it arrives: broken here too, ours broken already, kept (our game not in plain gameplay: a
// pause, a scene, a menu in the same area), or dropped (an earlier host area visit's, or no such bag in our area).
enum class SandbagApply : uint8_t { Break, Already, Keep, Stale, NotHere };
inline SandbagApply SandbagApplyFor(bool inPlay, bool stale, bool sameArea, bool found, bool broken)
{
    if (stale) return SandbagApply::Stale;
    if (!sameArea) return SandbagApply::NotHere;
    if (!inPlay) return SandbagApply::Keep;
    if (!found) return SandbagApply::NotHere;
    return broken ? SandbagApply::Already : SandbagApply::Break;
}
// A kept break (review-round3c F2), each frame: applied (SandbagApplyFor again) once plain gameplay is back in the
// same area visit of ours; dropped when the link is lost, our game left that area visit (another area, a load, a
// reload) or play has not come back within kSandbagKeepMs. At most kSandbagKeepMax wait (the oldest goes first).
constexpr uint32_t kSandbagKeepMs = 30000;
constexpr int      kSandbagKeepMax = 8;
enum class SandbagKept : uint8_t { Wait, Apply, LinkLost, OtherVisit, TooLate };
inline SandbagKept SandbagKeptStep(bool linked, bool sameVisit, bool inPlay, uint32_t keptMs)
{
    if (!linked) return SandbagKept::LinkLost;
    if (!sameVisit) return SandbagKept::OtherVisit;
    if (inPlay) return SandbagKept::Apply;
    return keptMs >= kSandbagKeepMs ? SandbagKept::TooLate : SandbagKept::Wait;
}

// The flag that marks a photo hit object's subject photographed (IsPhotographed 0x14014DD40): 0xB80 + the low 12 bits
// of its mScoopId, for ids below 0x80; else -1 (none: never counts as photographed).
inline int PhotoSubjectFlag(uint16_t scoopId)
{
    const int id = scoopId & 0xFFF;
    return id < 0x80 ? 0xB80 + id : -1;
}
// A guest's psychopath copy's photo hit flags +0x136C[i] (bit 0 active, bit 1 a special moment, bit 2 the Weekly Photo
// cue) from the host's snapshot bits (UnitSnap photo: bit 0 the host's bit 1, bit 1 the host's cue). Each copy's own
// update picks the photo kind at its end (0x14014AC70): 14 while bit 1 is set (0x14014B220, before the toggle
// 0x140148A10 that clears bit 1 once the subject is photographed in that game), then sets or clears bit 2 from that
// game's own Weekly Photo Magazine (0x14014AC10). So bit 1 is the host's moment only where our game has not
// photographed the subject (`takenHere`: our own flag 0xB80 + id; the host's handlers check the host's): written
// regardless, a guest that had shot it got the Special again in every photo until the host shot it too. Bits 0 and 2
// stay the copy's own.
inline uint8_t CopyHitFlags(uint8_t own, uint8_t hostBits, bool takenHere)
{
    const bool special = (hostBits & 1) != 0 && !takenHere;
    return static_cast<uint8_t>((own & ~2u) | (special ? 2u : 0u));
}
// Host: the special moments of subjects the host has photographed, for the guest. A psychopath's mode handlers write
// bit 1 of its hit flags as "not photographed" (IsPhotographed 0x14014DD40, then `or 2` / `and 0xFD`), some each frame
// of a step, some once at a step's start with a clear at its end, so a subject the host has shot never shows its moment
// and the guest's copy never got it either. The mirror runs the host's behaviour (Think) as if the subject were not
// photographed and puts the host's own bits back before anything else reads them: before Think the bits get back the
// unphotographed game's (`shadow`; Gate), the handlers' asks answer "not photographed" (Ask; uEm46's toggle the same),
// and at the tail's kind pick (0x14014B220, the first reader after Think, for each hit) the bit becomes the new shadow
// and is cleared again where the mod set it (`pending`; Pick). Between the pick and the next Think the host's bits are
// the unmodded game's (live = shadow && !photographed: each write is "not photographed" or a clear). Masks: bit k = hit k.
struct PhotoMirror {
    uint8_t shadow = 0;   // the unphotographed game's bit 1 per hit, as of the last pick
    uint8_t pending = 0;  // hits whose bit 1 in memory is the mod's (to clear at the pick)
};
// Before Think: the live bits (bit k = hit k's bit 1) to write back; a hit set here that the game had clear is the mod's.
// Only hits whose subject the host has photographed (`photographed`) get it back: for the others the live bit is the
// unphotographed game's already, and a clear the game made outside Think (a hit, a mode change) must stand.
inline uint8_t PhotoMirrorGate(PhotoMirror& m, uint8_t live, uint8_t photographed)
{
    m.pending = static_cast<uint8_t>(m.shadow & photographed & ~live & 0xF);
    return static_cast<uint8_t>((live | m.pending) & 0xF);
}
// A handler's IsPhotographed ask during Think: the answer it gets (always "not photographed"); the bit it then sets is
// the mod's when the subject is in fact photographed.
inline bool PhotoMirrorAsk(PhotoMirror& m, int hit, bool photographed)
{
    if (hit < 0 || hit > 3) return photographed;
    const uint8_t b = static_cast<uint8_t>(1u << hit);
    m.pending = static_cast<uint8_t>(photographed ? m.pending | b : m.pending & ~b);
    return false;
}
// The tail's kind pick for a hit: its bit 1 now (`live`) is the new shadow; returns the bit the host's game keeps.
inline bool PhotoMirrorPick(PhotoMirror& m, int hit, bool live)
{
    if (hit < 0 || hit > 3) return live;
    const uint8_t b = static_cast<uint8_t>(1u << hit);
    const bool mine = (m.pending & b) != 0;
    m.shadow = static_cast<uint8_t>(live ? m.shadow | b : m.shadow & ~b);
    m.pending = static_cast<uint8_t>(m.pending & ~b);
    return live && !mine;
}
// The special-moment bit the host sends for a hit: its own, or the unphotographed game's (the guest applies it only
// where its own game has not photographed the subject: CopyHitFlags).
inline bool PhotoMomentSent(bool live, bool shadow) { return live || shadow; }
// A survivor's special moment (uNpc; items 21 / 22): the init of each of its actions sets hit 0's bit 1 once, when the
// action is a special one (its +0x90 is 1) and the subject is not photographed in that game, else clears it (18 sites,
// 0x14029B9B0 .. 0x1402D38EB, all IsPhotographed(unit, 0)); the next action's init clears it. Host: the moment of a
// survivor our game has photographed, kept as a shadow for the guest: from the init that found it photographed
// (`askedShot`, hit 0) or from the update whose tail toggle cleared a live bit by our photo (`photographed` hits whose
// bit went off in the same action), until its action changes (`action`: rno & 0xFFFF, mode and action) or after
// kSurvivorShadowMaxMs (moments run 0.45-3 s). Returns the shadow (bit k = hit k).
constexpr uint32_t kSurvivorShadowMaxMs = 10000;
struct SurvivorMoment {
    uint8_t  live = 0, shadow = 0;
    uint16_t action = 0;
    uint32_t since = 0;
};
inline uint8_t SurvivorShadowStep(SurvivorMoment& m, uint8_t live, uint16_t action, uint8_t photographed,
                                  bool askedShot, uint32_t now)
{
    live = static_cast<uint8_t>(live & 0xF);
    if (askedShot) {
        m.shadow = 1;
        m.since = now;
    } else if (action != m.action) {
        m.shadow = 0;
    }
    const uint8_t cut = static_cast<uint8_t>(m.live & ~live & photographed & 0xF);
    if (cut && action == m.action) {
        if (!m.shadow) m.since = now;
        m.shadow = static_cast<uint8_t>(m.shadow | cut);
    }
    if (m.shadow && now - m.since >= kSurvivorShadowMaxMs) m.shadow = 0;
    m.live = live;
    m.action = action;
    return m.shadow;
}
// Guest: a survivor copy keeps the host's moment (UnitSnap photo bit 2k) a little past the host's end, for a photo
// taken as it ends: 2 x the 50 ms unit snapshot period (one lost) + one 30 fps frame (the copy's tail latches the kind
// a frame later), rounded up. `lastOn[k]`: when hit k last had the host's bit (0: not lately). Never past our own
// photographed flag or our photo's freeze (CopyHitFlagsNow still decides).
constexpr uint32_t kSurvivorMomentHoldMs = 150;
inline uint8_t SurvivorHeldBits(uint8_t hostPhoto, uint32_t (&lastOn)[4], uint32_t now)
{
    uint8_t out = hostPhoto;
    for (int k = 0; k < 4; ++k) {
        const uint8_t b = static_cast<uint8_t>(1u << (2 * k));
        if (hostPhoto & b) lastOn[k] = now ? now : 1;
        else if (lastOn[k] && now - lastOn[k] < kSurvivorMomentHoldMs) out = static_cast<uint8_t>(out | b);
        else lastOn[k] = 0;
    }
    return out;
}
// Guest: the copy's hit flags while our own photo freezes our world (uPhoto step 1 to its unfreeze, PhotoHoldNow).
// Frozen, the copy's update does not run, so its kind (+0x1374, latched by its last tail) stays the one
// at the shutter, while the host's world runs on until our pause reaches it and its snapshots keep coming. The rating
// collects the flags byte with that kind after the flash (0x140148A50 from 0x1400226FE) and its step 3 sets the subject's
// photographed flag 0xB80 + id only for an entry with bit 1: a moment the host started after our shutter marked a normal
// photo as the Special taken (our Special for it lost for good), one it ended scored the Special without the flag (a
// second one later). In single play nothing writes the flags in the freeze: they stay as they were at the shutter.
inline uint8_t CopyHitFlagsNow(uint8_t own, uint8_t hostBits, bool takenHere, bool ourShotFrozen)
{
    return ourShotFrozen ? own : CopyHitFlags(own, hostBits, takenHere);
}
// Whether our photo's freeze holds the copies (CopyHitFlagsNow's ourShotFrozen): while our photo froze the world and the
// game's freeze stops the copies' updates (`freezeBit`: !EnemyUpdateSteps; sMain+0x203B8 0x4000000 is in the photo's
// mask 0x7FFD5F50), so a photo cut off before its unfreeze holds nothing once the world runs again. Not through an area
// load. With no sMain to read: the old bound, kPhotoHoldFallbackMs after the freeze.
constexpr uint32_t kPhotoHoldFallbackMs = 8000;
inline bool PhotoHoldNow(bool ourPhotoFroze, bool haveMain, bool freezeBit, uint32_t sinceFreezeMs, bool unloading)
{
    if (!ourPhotoFroze || unloading) return false;
    return haveMain ? freezeBit : sinceFreezeMs < kPhotoHoldFallbackMs;
}
// Our own photo against a hold of our world (drcoop.cpp PauseFrame, PhotoWatchFrame). uPhoto's step 6 (0x140127579)
// skips its unfreeze (0x7FFD5F50, level 1), its ClearFlag(15) (the HUD) and its sTaskManager request while play bit
// 0x8000 is set, and the hold sets that bit: two shutters 0.1 s apart (12-05, 17:28) left both worlds frozen with no
// HUD for good. So while our own photo is on (our freeze, or uPhoto in its shot state 2) the hold waits: no 0x8000,
// no freeze of its own; a hold already on lifts. At most kPhotoMaxMs: normal photos run 2.6-3.7 s from the freeze to
// the unfreeze. Two photos at once (the tie): each runs in its own game, the host's and the guest's alike; each world
// holds for the partner's only after its own has ended (for what is left of it, if anything).
constexpr uint32_t kPhotoMaxMs = 6000;
inline bool PhotoDefersHold(bool froze, bool shooting, uint32_t busyMs)
{
    return (froze || shooting) && busyMs < kPhotoMaxMs;
}
// PauseFrame's hold this frame: `wanted` (the partner paused, the host gone, the load hold, the story-fail hold, in
// gameplay), none while a pop-up of ours waits to open, none while our own photo is on (PhotoDefersHold).
inline bool HoldNow(bool wanted, bool popupOpening, bool photoDefers)
{
    return wanted && !popupOpening && !photoDefers;
}
// A hold that lifts for our own photo keeps its level-1 0x400 only when our photo's freeze holds it too (0x7FFD5F50
// has that bit, and its step 6 clears it); a photo that never froze (story flag 10, or one before its step 1) would
// leave it set for good, and the combined 0x400 stops our pause machine (review 2, C2).
inline bool HoldLiftKeepsLevel1(bool photoDefers, bool photoFroze) { return photoDefers && photoFroze; }
// The watchdog over our photo's freeze: once the freeze has outlived its photo (uPhoto no longer in its shot state,
// over kPhotoMaxMs since the freeze, or an area load or our title since it), we undo it as step 6 does. Only where
// that cannot end another system's freeze (canRelease: gameplay, no cutscene, no area unloading, our menu closed): a
// photo cut off by a story event is released once the event is over (12-05, 00:55: event 4c).
enum class PhotoRelease : uint8_t { None, Idle, Overtime, AreaLoad };
inline PhotoRelease PhotoReleaseDue(bool froze, bool shooting, uint32_t sinceFreezeMs, bool loadSince, bool canRelease)
{
    if (!froze || !canRelease) return PhotoRelease::None;
    if (loadSince) return PhotoRelease::AreaLoad;
    if (!shooting) return PhotoRelease::Idle;
    return sinceFreezeMs >= kPhotoMaxMs ? PhotoRelease::Overtime : PhotoRelease::None;
}
// A subject's special-moment hits (bit k = hit k) from one look to the next: started (none before), ended (none now),
// or neither. The logs' moment lines on both sides (drcoop.cpp HostMomentNote, CopyMomentNote).
enum class MomentEdge : uint8_t { None, Start, End };
inline MomentEdge MomentChange(uint8_t before, uint8_t now)
{
    if (!(before & 0xF) && (now & 0xF)) return MomentEdge::Start;
    if ((before & 0xF) && !(now & 0xF)) return MomentEdge::End;
    return MomentEdge::None;
}
// The photo kind a rating entry gives a special moment (0x14014B220's 14, mSpecial).
constexpr uint8_t kPhotoKindSpecial = 14;
// Kent's photo challenge (uEm45's update 0x14022CEC0 calls 0x140231DA0 before the shared enemy update, outside the
// behaviour gate): in a frame a photo was taken (flag 1) it scores the LOCAL last photo of Kent and, on a pass, puts
// Kent in his accept state, says his lines and freezes the game for the story fight (0x14022BBD0, DefeatFreeze
// 0x140208CD0); on a fail, his lines. Only the host's photo decides (the owner, 11-25: one player's photo passing and the
// other's failing would desync the games): a guest's copy of Kent skips the check in a photo frame. Other frames (his
// call-outs, the late event's ask, which goes to the host) run as before.
inline bool KentChecksPhoto(bool guestCopy, bool photoFrame) { return !(guestCopy && photoFrame); }
// Kent's photo grade (event 0x74 em45set2; drcoop.cpp KentScoreHook, KentGradeFrame): the mode-7 step of kind 10
// (gt+0x8318, dispatcher 0x1403015D0) is 0x140305A20, phase gt+0x39 = 3, substate gt+0x3A. The player hands Kent a
// photo from the album (substate 3 opens it on a button press, 4 takes the pick, 5-7 his line and a fade), then the step
// asks for 0x75 (score >= 500 and genre 3) or else 0x76 from the album record under the picture viewer's cursor
// (`[0x1419468D8]` +0x4E; the record's score +0x2C, genre +0x28, read by 0x1400947D0 at 0x140305FC3 and 0x140305FD6's
// 0x140094790, the getters' only calls; each record is written as its photo is taken, 0x140127258). An empty album
// (substate 0 -> 1) starts 0x76 by itself (0x140305B0F-0x140305C8D, no RequestEvent, no getter). Each game runs the step
// from its own album; only the host's photo decides (the owner, 11-25: "P2 doesn't have to do anything"), so the host sends
// its final numbers (KentGrade, protocol 72: as its step reads them for its decision, or 0 / 0 when its album is empty)
// and the guest's step waits for them (GradeStepHook on the dispatcher's E9 at 0x140301621, KentGradeStepAct): it is
// held at substate 0 (its album shows, phase 1's doing, but no photo can be handed in), then goes on from substate 6 (the fade) to 7, whose two getter calls
// answer with the host's numbers (KentGradeAnswer): both games ask for the same event.
constexpr uint16_t kKentGradeEvent = 0x74;
constexpr uint32_t kKentGradeKind = 10;
constexpr uint8_t  kKentGradePhase = 3, kKentGradeEmptyAlbum = 1;
constexpr uint32_t kKentPassScore = 500;
constexpr uint8_t  kKentPassGenre = 3;
inline bool KentInGradeStep(uint8_t mode, uint32_t eventId, uint32_t kind, uint8_t phase)
{
    return mode == 7 && eventId == kKentGradeEvent && kind == kKentGradeKind && phase == kKentGradePhase;
}
// The event the step asks for with these numbers (the getters' compare: unsigned score, genre zero-extended).
inline uint16_t KentGradeResult(uint32_t score, uint8_t genre)
{
    return score >= kKentPassScore && genre == kKentPassGenre ? 0x75 : 0x76;
}
// One grading's numbers. event: the seq of the host's StoryEvent that started its 0x74 (0: none).
struct KentGradeNumbers {
    uint32_t event = 0;
    uint32_t score = 0;
    uint8_t  genre = 0;
    bool     final = false;  // the host's step read them for its decision, or its album is empty (0x76 at once)
};
inline bool KentGradeFinal(bool readForDecision, uint8_t substate)
{
    return readForDecision || substate == kKentGradeEmptyAlbum;
}
// Host, each frame of its grade step and at its decision: send `now` after `sent` (newest wins on the guest). Only for a
// 0x74 whose start went out (now.event), once per change, and once more when the numbers become final.
inline bool KentGradeSendNow(const KentGradeNumbers& sent, const KentGradeNumbers& now)
{
    if (now.event == 0) return false;
    return sent.event != now.event || sent.score != now.score || sent.genre != now.genre || (now.final && !sent.final);
}
// Guest: the host start our game took last (its StoryEvent seq) marks the 0x74 we play as the host's; any other start
// ends that (a later 0x74 comes with its own seq, so numbers of an older one are never used for it).
inline uint32_t KentPlayingAfterStart(uint16_t id, uint32_t seq) { return id == kKentGradeEvent ? seq : 0; }
// Guest: our grade step answers with the host's numbers only as a connected guest in the 0x74 started from the host's
// StoryEvent `playing`, with the host's FINAL numbers for that same 0x74 here (`carry`); else with our own (today's
// game): none came yet (a join, a lost order), only not-final ones (an older build's host), a 0x74 of our own, or
// numbers of an older 0x74.
inline bool KentGradeFromHost(bool guest, bool connected, uint32_t playing, const KentGradeNumbers& carry)
{
    return guest && connected && playing != 0 && carry.event == playing && carry.final;
}
// Guest: forget the host's numbers and the 0x74 we play: the session ended, or our game left its world (title, load).
inline bool KentGradeForget(bool connected, bool titleOrLoad) { return !connected || titleOrLoad; }
// Guest: the pair our step's two getter calls answer with, chosen once (at the score call, which always comes first) so
// the score and the genre never come from different sources.
struct KentAnswer {
    uint32_t score;
    uint8_t  genre;
    bool     fromHost;
};
inline KentAnswer KentGradeAnswer(bool guest, bool connected, uint32_t playing, const KentGradeNumbers& carry,
                                  uint32_t ownScore, uint8_t ownGenre)
{
    if (KentGradeFromHost(guest, connected, playing, carry)) return {carry.score, carry.genre, true};
    return {ownScore, ownGenre, false};
}
// Guest: what the grade step does this frame (GradeStepHook). Original: the game's own step (the host, single play, not
// connected, not the host's 0x74, or another phase). Hold: the step does not run (only its per-frame prologue byte is
// set): no pick, no Kent line; the host's final numbers have not come. Release: they have: the step goes on from
// substate 6 (KentReleaseSubstate) and decides with them. The hold has no time limit (the owner, 11-26: "he can wait
// for forever"; the host's own wait for its player's pick has none either). The ways out need no rule of their own: a
// disconnect or a forget (title, load, session end) ends `connected` or `playing`, and a host start of 0x75 / 0x76
// waiting here gives the numbers of that result (KentNumbersForResult).
constexpr uint8_t  kKentDecideFrom = 6;  // substate 6 starts the fade, 7 decides (0x140305EE4, 0x140305F39)
enum class KentStepAct : uint8_t { Original, Hold, Release };
inline KentStepAct KentGradeStepAct(bool guest, bool connected, bool hooked, uint32_t eventId, uint8_t phase,
                                    uint32_t playing, const KentGradeNumbers& carry)
{
    if (!guest || !connected || !hooked || eventId != kKentGradeEvent || phase != kKentGradePhase || playing == 0)
        return KentStepAct::Original;
    if (KentGradeFromHost(guest, connected, playing, carry)) return KentStepAct::Release;
    return KentStepAct::Hold;
}
// The substate a released step goes on from: 6, or where it already is past that (a later frame of the same release).
inline uint8_t KentReleaseSubstate(uint8_t substate) { return substate < kKentDecideFrom ? kKentDecideFrom : substate; }
// Guest valve: a host start of a grade result waits here while our step is held (its final numbers lost or never sent):
// final numbers for `playing` that give that same result; none for any other event.
inline KentGradeNumbers KentNumbersForResult(uint16_t id, uint32_t playing)
{
    KentGradeNumbers n;
    if (playing == 0 || (id != 0x75 && id != 0x76)) return n;
    n.event = playing;
    n.final = true;
    if (id == 0x75) {
        n.score = kKentPassScore;
        n.genre = kKentPassGenre;
    }
    return n;
}
// The eight supplies by their counted flag (supply k counts with 0x1B0 + k), each with the taken and delivered flag its
// own update tests and sets (flags.md; the decompile pairs Blender 14019EC60, First Aid Kit 14019CF40, Perfume Bottle
// 1401A0530 as here: timing-fixes m3-m5). (Until 11-19 the research line paired taken 0x817 + k with counted 0x1B0 + k:
// its bits were not one supply each.)
struct Supply {
    const char* name;
    uint16_t    taken, counted, delivered;
};
constexpr Supply kSupplies[8] = {
    {"Blender", 0x81F, 0x1B0, 0x1C6},         {"Coffee Filters", 0x818, 0x1B1, 0x1C8},
    {"Magnifying Glass", 0x819, 0x1B2, 0x1C9}, {"Camp Stove", 0x81A, 0x1B3, 0x1CA},
    {"Developing Solution", 0x81B, 0x1B4, 0x1CB}, {"Perfume Bottle", 0x81C, 0x1B5, 0x1CC},
    {"Cold Spray", 0x81D, 0x1B6, 0x1CD},      {"First Aid Kit", 0x817, 0x1B7, 0x1C7},
};
// A world saved before the counted flags were each game's own can hold all eight counted with a count short (a relayed
// counted flag stopped that game's own supply from counting): its line 0x83 then never takes branch 8. Before the line
// is queued in such a game the count is raised to 8: only with all eight taken AND all eight counted (no supply counts
// itself again after that: each update adds 1 only while its counted flag is clear), and only upward.
constexpr uint16_t kSuppliesLine = 0x83;
inline bool SupplyCountRepair(uint16_t line, uint8_t takenMask, uint8_t countedMask, uint8_t count)
{
    return line == kSuppliesLine && takenMask == 0xFF && countedMask == 0xFF && count < 8;
}

// Host: a partner's flag change (FlagSet, the guest's relay) applies only in plain gameplay (game task mode 3). 11-19
// (results 77): 2188 came while we played and was applied, and its trigger started event 0x83 in the next frame; 2189,
// sent 1 ms after it, was taken in the scene's load and dropped with no line, so we missed the chain to 0x84 for
// 92 s. A change that comes outside gameplay is kept and applied once we play again in the same world (keptWorld ==
// world: our count of HostExitsWorld steps); dropped, with a line, when our world ended or after kPartnerFlagKeepMs.
// It also waits for a fresh state of the partner's (partnerFresh: under 2 s old): with none, its area test would drop
// it, and a partner in a load or a scene with no Frank sends none for a while.
constexpr uint32_t kPartnerFlagKeepMs = 300000;
enum class PartnerFlag : uint8_t { Apply, Keep, DropWorld, DropOld };
inline PartnerFlag PartnerFlagStep(uint8_t mode, bool partnerFresh, uint32_t keptWorld, uint32_t world, uint32_t ageMs)
{
    if (keptWorld != world) return PartnerFlag::DropWorld;
    if (ageMs > kPartnerFlagKeepMs) return PartnerFlag::DropOld;
    return mode == 3 && partnerFresh ? PartnerFlag::Apply : PartnerFlag::Keep;
}

// The game's ending screens: game task mode 14 (the epilogue text and the unlock notices), 15 (results) and 16 (staff
// roll). The mod's overlay shows only what is about the connection there (a failed link, connecting, the host gone);
// its partner panel, revive prompt, status lines and notices stay off (11-19: the guest's staff roll ended on a screen
// with "Partner 100% 1 m" over it).
inline bool EndingScreen(uint8_t gtMode) { return gtMode == 14 || gtMode == 15 || gtMode == 16; }
enum class OverlayLine : uint8_t { Connection, Other };
inline bool OverlayLineShown(uint8_t gtMode, OverlayLine kind)
{
    return kind == OverlayLine::Connection || !EndingScreen(gtMode);
}

// A zombie's Frank (+0x1658) is set once, by the enemy ctor 0x140278720 from mpPlayer (0x1402788C2): one built while
// there is no player object has none, one built just before the old player was deleted keeps a freed one, and its Think
// reads it unchecked (0x140285F48, 0x140285914, 0x140285B1D). Only our Frank or P2 is kept; anything else becomes our
// Frank, or with no Frank of ours the Think is skipped. (Pointers are only compared.)
enum class ZTarget { Keep, Ours, SkipThink };
inline ZTarget CheckZombieTarget(const void* target, const void* p1, const void* p2)
{
    if (target && (target == p1 || target == p2)) return ZTarget::Keep;
    return p1 ? ZTarget::Ours : ZTarget::SkipThink;
}

// --- host enemies the guest's screen does not show (items 17 and 54; v013n task 2) ---
// A host zombie or unit near the guest's Frank (the host's place for it within kUnseenNearCm of him, as the guest has
// it) that his game shows no copy of where it acts (no copy, a hidden one, or one over kUnseenOffCm from the host's
// place) is "unseen": the guest lists the nearest kMaxUnseen in its PlayerState (protocol 78). While that list is fresh
// the host's game neither lets such a zombie go after P2 (its Frank becomes the host's own: ZombieOffP2) nor lets any
// hit of such an enemy land on P2 (dropped at the hit filter, so no damage, reaction or grab hit reaches the guest's
// Frank). On the host's screen the zombie turns to the host's Frank, and a unit's swings and rounds pass through P2.
constexpr float    kUnseenNearCm = 600.0f;
constexpr float    kUnseenOffCm = 300.0f;
constexpr uint32_t kUnseenFreshMs = 1000;  // the partner's states come at 30 Hz: a list older than this is not used
// Guest: `nearD2` the host's place to our Frank, `copy` / `drawn` our copy and whether it is drawn, `offD2` its
// distance to the host's place (squared, cm).
inline bool HostEnemyUnseen(float nearD2, bool copy, bool drawn, float offD2)
{
    return nearD2 <= kUnseenNearCm * kUnseenNearCm && (!copy || !drawn || offD2 > kUnseenOffCm * kUnseenOffCm);
}
// An entry of the list: the host's id, units with bit 15.
constexpr uint16_t kUnseenUnit = 0x8000;
inline uint16_t UnseenEntry(bool unit, uint16_t id)
{
    return static_cast<uint16_t>((unit ? kUnseenUnit : 0) | (id & 0x7FFF));
}
// Host: the partner's list is used while fresh and connected.
inline bool UnseenListUsed(bool connected, bool haveState, uint32_t ageMs)
{
    return connected && haveState && ageMs < kUnseenFreshMs;
}
// Host, before a zombie's Think: one going after P2 that the partner's screen does not show goes after our Frank, unless
// it holds him (`holding`: rno 3, its grab: TargetZombies leaves those alone too; a turn would bite or pull toward the
// wrong Frank).
inline bool ZombieOffP2(bool targetIsP2, bool unseen, bool haveP1, bool holding)
{
    return targetIsP2 && unseen && haveP1 && !holding;
}
// Guest: a track is a candidate for the list only while it is a live enemy of the host's: still on the host's roster
// (`hostGone` clear), its vital above 0 where known (`vitalKnown`), a sample within kUnseenTrackMs (a track is cleared
// only at an area change: a culled zombie's lingers), and not a survivor (`survivor`: an escortable class). Otherwise
// corpses, culled zombies and survivors fill the nearest kMaxUnseen and a live unseen zombie in a dense fight is left out.
constexpr uint32_t kUnseenTrackMs = 2000;
inline bool UnseenCandidate(bool hostGone, bool vitalKnown, int32_t vital, uint32_t sinceSampleMs, bool survivor)
{
    return !hostGone && !(vitalKnown && vital <= 0) && sinceSampleMs < kUnseenTrackMs && !survivor;
}

// An on/off ini value in words or as a number: "true", "yes", "on" or a non-zero number is on; "false", "no", "off" or
// 0 is off (any case, spaces ignored); anything else, or no value, is `def`.
inline bool IniOn(const wchar_t* text, bool def)
{
    char s[8] = {};
    size_t n = 0;
    for (size_t i = 0; text && text[i]; ++i) {
        const wchar_t c = text[i];
        if (c == L' ' || c == L'\t') continue;
        if (n + 1 >= sizeof(s) || c > 0x7E) return def;
        s[n++] = static_cast<char>(c >= L'A' && c <= L'Z' ? c + 32 : c);
    }
    if (!strcmp(s, "true") || !strcmp(s, "yes") || !strcmp(s, "on")) return true;
    if (!strcmp(s, "false") || !strcmp(s, "no") || !strcmp(s, "off")) return false;
    if (!n) return def;
    bool on = false;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return def;
        on = on || s[i] != '0';
    }
    return on;
}

// --- the on-screen ping (drcoop.cpp PingFrame; the owner, 12-02: "a visible ping ... toggled on and off with the home
// button", both roles, off by default: [Coop] ShowPing) ---
// The readout (PingReadoutFrame) takes the session's own round-trip samples (Session::LastRoundTripMs and its count;
// the session's timing, RoundTripMs and the clock, is untouched) into a moving average (a third of each new sample),
// shown once a second, rounded: "Ping 125 ms", with ", loss 2.5%" when the stream's last loss report (the guest's own
// count of the host's stream; on the host the guest's report of it) is under kPingLossFreshMs old and not 0, and
// "Ping --" while nothing was taken since it was shown. Not connected: nothing. Its colour: white up to kPingWarnMs,
// then amber, and red over kPingBadMs.
// A stall is not latency (review of 12-02, finding 1): while either game holds (ours out of play, unloading or a frame
// over kPingStallMs; his state older than kPingStallMs, or his area not loaded) our pings wait, and their pongs then
// come all at once, each as late as the stall. So nothing is taken while held and for kPingSettleMs after; of several
// pongs read in one frame only the newest ping's answer counts (the session keeps the last); and a sample over three
// times the average and kPingSpikeMs more is held back until kPingSpikeAgree in a row say the same (then it is taken
// as the average outright: a real change).
constexpr uint32_t kPingUpdateMs = 1000, kPingLossFreshMs = 5000, kPingWarnMs = 200, kPingBadMs = 350;
constexpr uint32_t kPingStallMs = 250, kPingSettleMs = 2000, kPingSpikeMs = 100;
constexpr uint8_t  kPingSpikeAgree = 3;
constexpr uint32_t kPingWhite = 0xFFFFFF, kPingAmber = 0xFFC040, kPingRed = 0xFF5050;
inline float PingAverage(float avg, uint32_t sampleMs)
{
    const float s = static_cast<float>(sampleMs);
    return avg < 0.0f ? s : avg + (s - avg) / 3.0f;  // (avg < 0: none yet)
}
inline uint32_t PingColor(uint32_t ms) { return ms > kPingBadMs ? kPingRed : ms > kPingWarnMs ? kPingAmber : kPingWhite; }
struct PingReadout {
    float    avg = -1.0f;        // (< 0: nothing taken)
    uint32_t seq = 0;            // the session's sample count last seen
    bool     seqKnown = false;
    uint8_t  spikes = 0;         // high samples in a row held back
    bool     settling = false;   // a hold ended: nothing taken until settleUntil
    uint32_t settleUntil = 0;
};
enum class PingTake : uint8_t { None, Held, Settling, Spike, Taken };
// Shown again (or connected again): the next new sample starts the average (the settle after a hold is kept).
inline void PingReadoutReset(PingReadout& r)
{
    r.avg = -1.0f;
    r.seqKnown = false;
    r.spikes = 0;
}
inline PingTake PingReadoutFrame(PingReadout& r, uint32_t now, bool held, uint32_t seq, uint32_t sampleMs)
{
    const bool fresh = r.seqKnown && seq != r.seq;  // (several new ones: sampleMs is the newest's)
    r.seq = seq;
    r.seqKnown = true;
    if (held) {
        r.settling = true;
        r.settleUntil = now + kPingSettleMs;
        return fresh ? PingTake::Held : PingTake::None;
    }
    if (!fresh) return PingTake::None;
    if (r.settling && static_cast<int32_t>(now - r.settleUntil) < 0) return PingTake::Settling;
    r.settling = false;
    const float s = static_cast<float>(sampleMs);
    if (r.avg >= 0.0f && s > 3.0f * r.avg && s > r.avg + static_cast<float>(kPingSpikeMs)) {
        if (++r.spikes < kPingSpikeAgree) return PingTake::Spike;
        r.spikes = 0;
        r.avg = s;  // (they agree: a real change)
        return PingTake::Taken;
    }
    r.spikes = 0;
    r.avg = PingAverage(r.avg, sampleMs);
    return PingTake::Taken;
}
// Either game holds (PingReadoutFrame's `held`).
inline bool PingHeld(bool ourInPlay, bool ourUnloading, uint32_t ourFrameGapMs, uint32_t hisStateAgeMs, bool hisLoaded)
{
    return !ourInPlay || ourUnloading || ourFrameGapMs > kPingStallMs || hisStateAgeMs > kPingStallMs || !hisLoaded;
}
// The ping box shows where the partner box does, the pause menu included: toggled on, connected, our game in play
// (no title, load screen or cutscene). HOME is read only with co-op on, our window in front and no Steam overlay up.
inline bool PingBoxShown(bool on, bool connected, bool inPlay, bool cutscene) { return on && connected && inPlay && !cutscene; }
inline bool PingKeyRead(bool coopOn, bool focused, bool steamOverlayUp) { return coopOn && focused && !steamOverlayUp; }

// Console= (default 0): DeadRisingEx toggles its console on the game window's WM_KEYDOWN of VK_OEM_3 (the ` key). With
// Console=0 and DeadRisingEx.dll loaded, that key's WM_KEYDOWN / WM_KEYUP and the '`' / '~' WM_CHAR are turned into
// WM_NULL before they are dispatched (ConsoleKeyHook), the Steam overlay up or not (review ini012 F7: a key pressed in
// it could otherwise open the console, and then not close it). Not known: whether the overlay reads its text from these
// messages; if it does, ` and ~ cannot be typed into it while Console=0.
constexpr uint32_t kMsgKeyDown = 0x100, kMsgKeyUp = 0x101, kMsgChar = 0x102;  // WM_KEYDOWN, WM_KEYUP, WM_CHAR
constexpr uint64_t kVkConsole = 0xC0;                                          // VK_OEM_3
inline bool ConsoleKeySwallowed(bool consoleOn, bool dreLoaded, uint32_t msg, uint64_t wParam)
{
    if (consoleOn || !dreLoaded) return false;
    if (msg == kMsgKeyDown || msg == kMsgKeyUp) return wParam == kVkConsole;
    return msg == kMsgChar && (wParam == '`' || wParam == '~');
}

// A path beside the game into out (cch units): the folder of gamePath (up to and with its last '\'), then sub, then
// "\" name suffix when name is given (sub, name and suffix may be null). false, out empty: no '\' in gamePath, or the
// path would not fit (never a cut path, and never the CRT's stop on an overflowing swprintf_s / wcscpy_s).
inline bool PathBeside(wchar_t* out, size_t cch, const wchar_t* gamePath, const wchar_t* sub, const char* name,
                       const char* suffix)
{
    if (!out || !cch) return false;
    out[0] = 0;
    const wchar_t* slash = gamePath ? wcsrchr(gamePath, L'\\') : nullptr;
    if (!slash) return false;
    size_t n = 0;
    bool fits = true;
    auto put = [&](wchar_t c) {
        if (n + 1 >= cch) fits = false;
        else out[n++] = c;
    };
    for (const wchar_t* p = gamePath; p <= slash; ++p) put(*p);
    for (const wchar_t* p = sub; p && *p; ++p) put(*p);
    if (name) {
        put(L'\\');
        for (const char* p = name; *p; ++p) put(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
        for (const char* p = suffix; p && *p; ++p) put(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
    }
    out[fits ? n : 0] = 0;
    return fits;
}

// Save backups (the owner's README, SAVES; review ini012 F2/F3). One rule per slot: a plain copy named exactly like the
// save (DRCoop-backups\DeadRising_0N_Main, BackupName: as Steam keeps it in userdata\<account>\427190\remote) is made
// ONCE, whenever it is missing and the slot's save is there: at each start for every slot (BackupsAtStart), and before a
// guest's merged save rewrites the slot (SaveCharacter). It is never replaced. The read asks for exactly a Main file
// (drcoop.cpp ReadWholeMain); a reader that returns more is TooBig (no cut copy); a short read gives no copy. A failure is logged and tried
// again at the next start (or the guest's next save), never each frame.
inline void BackupName(char* out, size_t n, int slot) { snprintf(out, n, "DeadRising_%02d_Main", slot); }
inline bool PlainCopyDue(bool copyExists, bool saveExists) { return saveExists && !copyExists; }
enum class CopyRead { Whole, TooBig, Short };
inline CopyRead PlainCopyRead(int32_t got, uint32_t mainSize)
{
    if (got > 0 && static_cast<uint32_t>(got) > mainSize) return CopyRead::TooBig;
    return got > 0 && static_cast<uint32_t>(got) == mainSize ? CopyRead::Whole : CopyRead::Short;
}
// The write through `fs` (the file layer: Win32 in drcoop.cpp, a fake in nettest): Exists(path), Write(path, data, size)
// = bytes written (the file made new or emptied first), RenameNew(from, to) = never over an existing file,
// Remove(path). All bytes go to the temporary name first; it is renamed to the final name only when every byte went in;
// a failed or short write, or a refused rename, removes the temporary file. Nothing else is touched.
enum class CopyWrite { Written, Exists, WriteFailed, RenameFailed };
template <class Fs>
CopyWrite WritePlainCopy(Fs& fs, const wchar_t* dest, const wchar_t* tmp, const void* data, size_t size)
{
    if (fs.Exists(dest)) return CopyWrite::Exists;
    if (fs.Write(tmp, data, size) != size) {
        fs.Remove(tmp);
        return CopyWrite::WriteFailed;
    }
    if (!fs.RenameNew(tmp, dest)) {
        fs.Remove(tmp);
        return fs.Exists(dest) ? CopyWrite::Exists : CopyWrite::RenameFailed;  // (another writer's copy won)
    }
    return CopyWrite::Written;
}
// The DRCoop-backups folder goes again only when this run made it and nothing was written into it (RemoveDirectory
// itself refuses a folder that is not empty).
inline bool BackupFolderGoes(bool madeThisRun, int written) { return madeThisRun && written == 0; }
// Time-stamped copies (SaveBackups=1, default 0): of the file each save of a slot's Main replaces, the game's own save
// (FileWriteHook) or a guest's merge (SaveCharacter).
inline bool StampedCopyDue(bool saveBackups, bool mainSave) { return saveBackups && mainSave; }
// A guest's merged save. SaveBackups=1: written only with the time-stamped copy of the file it replaces kept (as
// before). SaveBackups=0: always written: the plain copy is the backup, made at a start or just before this save, and
// a slot that has none is told on screen (kSaveBackupFailedLine), not refused (the owner, 12-04).
inline bool GuestSaveWrites(bool saveBackups, bool stampedCopy, bool /*plainCopy*/) { return saveBackups ? stampedCopy : true; }
// "Save Backup Failed" (the owner's wording): a slot's plain copy could not be made, at a start (some of the slots
// due stayed without one) or before a guest's save. Shown once a start and at each such save.
constexpr const char* kSaveBackupFailedLine = "Save Backup Failed";
constexpr uint32_t kSaveBackupFailedMs = 12000;
// The save hooks did not go in (InstallSaveGate): a guest's save here is the game's own, the host's story over his. He
// is told as he joins and at each start of a world with the host, and not refused (the owner, 12-23).
constexpr const char* kSaveGateFailedLine = "Warning: your saves are not protected this session.\n"
                                            "Saving can put the host's story over your own";
constexpr uint32_t kSaveGateFailedMs = 20000;
inline bool SaveGateWarns(bool client, bool connected, bool gateReady) { return client && connected && !gateReady; }
inline bool SaveBackupFailedAtStart(int due, int copied) { return copied < due; }
inline void PingText(char* out, size_t n, bool connected, bool haveRtt, uint32_t ms, uint32_t lossPm, bool lossFresh)
{
    if (!n) return;
    out[0] = 0;
    if (!connected) return;
    if (!haveRtt) {
        snprintf(out, n, "Ping --");
        return;
    }
    if (lossFresh && lossPm > 0)
        snprintf(out, n, "Ping %u ms, loss %u.%u%%", ms, lossPm / 10, lossPm % 10);
    else
        snprintf(out, n, "Ping %u ms", ms);
}

// Guest: a copy of a host zombie is created only with the area object there and not unloading, and our Frank set up.
// In an area change the area object is gone (state -1) a second before the area number changes, so the host's samples
// of the old area still matched and copies were built with mpPlayer null (11-11 crash at 0x1402852D8).
inline bool ZombieCopyMayBeCreated(bool areaObject, bool unloading, bool playerReady)
{
    return areaObject && !unloading && playerReady;
}

// Guest: the layer-0 frame of a zombie copy dead in the host's game (its shown state's vital <= 0). A motion's last pose
// is frame end - 1: the key sampler (0x1406AD560, every track kind) blends a frame past it toward the motion's FIRST key
// (the next key is key 0 unless frame + 1 < end), and the host's death and reaction actions stop at end - 1 (0x1402822F0
// and its twins: frame = end - 1, frozen). Until 11-19 the copy held end - 0.5: half the fall's last pose (lying) and
// half its first (still standing), so a corpse sat tilted until two of the host's once-a-second states showed its frame
// standing still and the copy took the host's end - 1 (the owner, 11-19: "they still sit at an angle for a second before
// they lay flat"). DeathLastFrame: that last pose's frame. CorpseFrame: hold (speed 0) at `frame` once the copy is at
// its last pose, or when the host's frame stood still (stalled: the host's frame, never past the last pose).
inline float DeathLastFrame(float end) { return end > 1.0f ? end - 1.0f : 0.0f; }
struct CorpseHold {
    bool  hold;
    float frame;
};
inline CorpseHold CorpseFrame(bool stalled, float frame, float end, float hostFrame)
{
    const float last = DeathLastFrame(end);
    if (stalled) return {true, hostFrame > last ? last : hostFrame < 0.0f ? 0.0f : hostFrame};
    if (end > 1.0f && frame >= last) return {true, last};
    return {false, frame};
}

// Guest: a host unit's vital as its samples keep it (int16; the track keeps the full one): clamped both ways, so a boss
// overkilled below -32768 stays dead here instead of wrapping to a living vital.
inline int16_t ClampVital16(int32_t v) { return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

// Guest: what the host's states show of a unit's layer-0 animation (the unit copies; DriveUnits). The reference state is
// the last one taken. A state of the same motion whose frame came round below the reference's: a loop (not a death that
// ends there); one 200 ms or more of the host's running time later (ranMs, from the reference): taken, and dead with the
// same frame, it stood still (a held last pose). A new motion starts both over; a state no newer than the reference
// is left out.
struct HostAnim {
    bool     have, stalled, looped;
    uint16_t motion;
    uint32_t t;
    float    frame;
};
inline void WatchHostAnim(HostAnim& w, uint32_t t, uint16_t motion, float frame, bool dead, uint32_t ranMs)
{
    if (w.have && static_cast<int32_t>(t - w.t) <= 0) return;  // (an older state: the render time stepped back)
    if (!w.have || motion != w.motion) {
        w = {true, false, false, motion, t, frame};
        return;
    }
    if (frame < w.frame - 0.5f) {
        w.looped = true;
        w.stalled = false;
    } else if (ranMs >= 200) {
        w.stalled = dead && fabsf(frame - w.frame) < 0.5f;
        if (w.stalled) w.looped = false;
    } else {
        return;  // (too soon to tell a held pose: the reference stays)
    }
    w.t = t;
    w.frame = frame;
}

// Guest: a unit copy's layer 0 each frame after its motion was set to the host's (psychopaths and the other enemy units:
// a copy runs no behaviour of its own to hold a pose). Dead in the host's game: the game's hold flag 4 on, held at its
// last pose or at the host's frame once that stood still (CorpseFrame), else steered toward the host's frame but never
// back nor past the last pose. Living again, or dead on a motion that comes round in the host's game (a kneeling
// "defeated" loop): the flag and the speed this hold set are given back and it is steered as a living unit. A new
// motion needs no undo (SetMotion: flags 0, speed 1).
enum class HoldFlag : uint8_t { Leave, Set, Clear };
struct UnitPose {
    HoldFlag flag;
    bool     setFrame;
    float    frame;
    bool     setSpeed;
    float    speed;
    bool     held;  // the hold is ours now
};
inline UnitPose UnitCopyPose(bool dead, const HostAnim& host, bool newMotion, bool wasHeld, float frame, float end,
                             float want, float hostFrame, float speed)
{
    const bool death = dead && !host.looped;
    UnitPose p = {death ? HoldFlag::Set : HoldFlag::Leave, false, frame, false, speed, death};
    if (newMotion) return p;
    if (death) {
        if (end <= 1.0f) return p;
        const CorpseHold c = CorpseFrame(host.stalled, frame, end, hostFrame);
        if (c.hold) {
            p.setFrame = p.setSpeed = true;
            p.frame = c.frame;
            p.speed = 0.0f;
            return p;
        }
        const float last = DeathLastFrame(end);
        if (want > last) want = last;
        if (want - frame > 8.0f) {
            p.setFrame = true;
            p.frame = want;
        }
        return p;
    }
    if (wasHeld) {  // (ours to give back: a copy runs nothing else that sets them)
        p.flag = HoldFlag::Clear;
        if (speed == 0.0f) {
            p.setSpeed = true;
            p.speed = 1.0f;
        }
    }
    if (fabsf(frame - want) > 8.0f) {
        p.setFrame = true;
        p.frame = want;
    }
    return p;
}

// Guest: a unit copy whose death DriveUnits holds (UnitCopyPose's `dead`): the enemies' (a copy runs no behaviour of its
// own) and the mercenaries' (uNpc70, an NPC class whose brain runs on the copy). Unheld, a mercenary copy's death
// motion ran with the loop flag, and the corpse flickered between lying flat and kneeling (driven test 14, 11-24); a
// likely second cause is its own brain, which never takes the killing hit here, setting its own combat motions. Other
// NPCs (survivors) keep their brain's own dying steps from the host's rno: not held.
inline bool CopyHoldsDeath(bool enemy, bool mercenary, int32_t hostVital) { return hostVital <= 0 && (enemy || mercenary); }

// --- a mercenary copy's pose on the guest (uNpc70; drcoop.cpp DriveUnits, PosedMotionBack) ---
// the owner, 11-26 01:33, guest: "The mercenaries are still a little twitchy ... lifting and lowering their arms really
// quickly". A mercenary copy keeps its own brain (an NPC class), and DriveUnits gives it only the host's layer-0 motion
// and frame, set with SetMotion flag 0 (a loop). Two faults follow, both in layer 0 (1 counted in the guest's log, 2 by
// reading: it needs a motion the host holds at one frame, which the line's `holds` will show or not):
//   1. Its own update sets another layer-0 motion (the brain's motion request 0x14028CC20 sets up to four layers from
//      its motion table): that frame was drawn with it, and the next frame's SetMotion blended the host's back in
//      over 8 frames from the sample's frame (guest 01:30:35-01:31:20: 9 to 57 such frames every 5 s while they fired).
//      A living copy's layer 0 is now put back before it is drawn, as a corpse's is (MercKeepsHostMotion).
//   2. A motion the host holds at one frame (a stance that stops at its last pose) runs on here: it comes round to
//      its first frames, is set back to the host's frame extrapolated past the hold, and comes round again, so the pose
//      sweeps from the motion's end to its start with every host state (10 a second). While the host's frame stands
//      still across the two states around the shown time (HostFrameStill), a living copy holds that frame at speed 0
//      (MercCopyHold); the hold ends with the first state whose frame or motion differs, so a copy never keeps a
//      pose the host has left, and the fire cue (the rifle's bits, UnitFireAfterUpdate) never waits for a pose.
// Its upper layers stay its own brain's (the snapshot carries layer 0 only): their changes are counted
// (MercPoseCount::upper) for the 10 s line, every one of them: a ceiling on what its brain shows, not a count of
// wrong poses.
inline bool MercKeepsHostMotion(bool mercenary, bool dead) { return mercenary && !dead; }
constexpr uint32_t kHostStillMs = 50;  // (two states of one snapshot time say nothing)
inline bool HostFrameStill(uint16_t motionA, float frameA, uint16_t motionB, float frameB, uint32_t apartMs)
{
    return motionA == motionB && motionA != 0xFFFF && apartMs >= kHostStillMs && fabsf(frameA - frameB) < 0.05f;
}
struct LiveHold {
    bool  held;      // the copy holds the host's frame now
    bool  setFrame;
    float frame;
    bool  setSpeed;
    float speed;
    bool  leftover;  // the speed given back was not this track's hold's (below)
};
// frame / speed: the copy's layer 0 after UnitCopyPose; hostFrame: the frame the host holds; end: the motion's length.
// The speed goes back whenever a living copy on the host's motion (DriveUnits has just set or found it) stands at
// speed 0 while the host's frame moves: nothing else leaves it there. That is this track's own hold ending (wasHeld),
// or a hold left on the copy by a track that was dropped while it held (the host's states stopped, the id went to
// another unit, the host loaded the area again) and bound again on the same motion, where no SetMotion renews the
// speed (review 11-26 F2: the copy stood at speed 0 and its frame was set in jumps of over 8).
inline LiveHold MercCopyHold(bool liveMerc, bool hostStill, bool wasHeld, float frame, float hostFrame, float end,
                             float speed)
{
    LiveHold h = {false, false, frame, false, speed};
    if (!liveMerc) return h;  // (a dead copy's hold is UnitCopyPose's)
    if (hostStill) {
        const float last = DeathLastFrame(end);
        const float at = end > 1.0f && hostFrame > last ? last : hostFrame < 0.0f ? 0.0f : hostFrame;
        h.held = true;
        h.setFrame = frame != at;
        h.frame = at;
        h.setSpeed = speed != 0.0f;
        h.speed = 0.0f;
        return h;
    }
    if (speed == 0.0f) {
        h.setSpeed = true;
        h.speed = 1.0f;
        h.leftover = !wasHeld;
    }
    return h;
}
// A track dropped while its copy holds (no host state for kDrivenMs): the speed goes back with it, to a copy still
// listed, or the copy stands at its held frame until its own brain sets a motion (review 11-26 F2).
inline bool HoldSpeedBackAtDrop(bool liveHold, bool copyListed, float speed)
{
    return liveHold && copyListed && speed == 0.0f;
}
// The second motion step of a put-back (drcoop.cpp UnitPoseHook: 0x1406B19F0 again, before the skeleton build) binds
// pending motions, samples every layer (0x1406BC390) and then steps every layer's time (0x1406BAE00, or 0x1406BB300
// when sMain+0x54 is 0): [unit+0xF0] layers of 0x150 bytes, each step writing its layer's +0x10C (end flag), +0x110
// and +0x128 (blend timer and weight), +0x11C (frame), +0x140 / +0x170 (a loop's carry), +0x1F0-+0x1FC (motion
// events), +0x248 (and +0x240 / +0x24C in 0x1406BB300). Only layer 0 was put back; the upper layers, the copy's own
// brain's (its arms), had their step in the update already and would get a second one (review 11-26 F1). So their
// blocks +0x108..+0x250 are copied before the step and written back after it: every field either step writes, as it
// was. A layer with a motion still pending (flags +0x10C bit 1) is left to the step: it has had none yet.
constexpr size_t   kStepLayerCount = 0xF0, kStepLayerStride = 0x150, kStepLayerFlags = 0x10C;
constexpr size_t   kStepKeepFrom = 0x108, kStepKeepTo = 0x250;
constexpr uint16_t kStepLayerPending = 2;
constexpr uint32_t kStepUpperMax = 7;
struct UpperLayers {
    uint32_t n;
    uint8_t  layer[kStepUpperMax];
    uint8_t  bytes[kStepUpperMax][kStepKeepTo - kStepKeepFrom];
};
inline void SaveUpperLayers(const uint8_t* unit, UpperLayers& s)
{
    uint32_t layers;
    memcpy(&layers, unit + kStepLayerCount, sizeof(layers));
    s.n = 0;
    for (uint32_t k = 1; k < layers && s.n < kStepUpperMax; ++k) {
        const uint8_t* at = unit + k * kStepLayerStride;
        uint16_t flags;
        memcpy(&flags, at + kStepLayerFlags, sizeof(flags));
        if (flags & kStepLayerPending) continue;
        s.layer[s.n] = static_cast<uint8_t>(k);
        memcpy(s.bytes[s.n], at + kStepKeepFrom, kStepKeepTo - kStepKeepFrom);
        ++s.n;
    }
}
inline void RestoreUpperLayers(uint8_t* unit, const UpperLayers& s)
{
    for (uint32_t i = 0; i < s.n && i < kStepUpperMax; ++i)
        memcpy(unit + s.layer[i] * kStepLayerStride + kStepKeepFrom, s.bytes[i], kStepKeepTo - kStepKeepFrom);
}
// A frame set that shows: UnitCopyPose sets a copy's frame to the host's when they are over 8 frames apart, and the
// host's frame is extrapolated without coming round, so every loop of a motion sets the copy from just past its start
// to just past its end, the same pose. Only a set over kSetShownFrames round the loop is a jump on the screen.
constexpr float kSetShownFrames = 3.0f;
inline bool FrameSetShows(float from, float to, float end)
{
    float d = fabsf(to - from);
    if (end > 1.0f) {
        d = fmodf(d, end);
        if (d > end - d) d = end - d;
    }
    return d > kSetShownFrames;
}
// One mercenary copy's pose events since the last line, and the line's sums. Shown: what still shows as a change of
// pose not the host's (its frame set outright where that shows: FrameSetShows; an upper layer its own brain changed);
// kept off the screen: what this build corrects before the copy is drawn (its own layer-0 motion put back, a held
// frame's begin).
struct MercPoseCount {
    uint32_t backs, holds, heldFrames, sets, upper, hostMotions;
};
inline uint32_t PoseSwitchesShown(const MercPoseCount& c) { return c.sets + c.upper; }
inline uint32_t PoseSwitchesKeptOff(const MercPoseCount& c) { return c.backs + c.holds; }
struct MercPoseLine {
    uint32_t      copies, shown, shownMost, keptOff, keptOffMost;
    MercPoseCount sum;
};
inline void AddMercPose(MercPoseLine& l, const MercPoseCount& c)
{
    ++l.copies;
    const uint32_t shown = PoseSwitchesShown(c), kept = PoseSwitchesKeptOff(c);
    l.shown += shown;
    l.keptOff += kept;
    if (shown > l.shownMost) l.shownMost = shown;
    if (kept > l.keptOffMost) l.keptOffMost = kept;
    l.sum.backs += c.backs;
    l.sum.holds += c.holds;
    l.sum.heldFrames += c.heldFrames;
    l.sum.sets += c.sets;
    l.sum.upper += c.upper;
    l.sum.hostMotions += c.hostMotions;
}

// Host research: what the game's damage step 0x14014CDF0 does with a unit's slot-0 hit (decompiled 11-24; the uNpc
// update calls it with its second argument 0 from 0x14011CA40). victimAttr: unit +0x12E4 (a mercenary's constructor
// 0x1402E1010 sets 0x1A20); playerHit: the record's attacker +0x70 is null or has +0x12E4 bit 0 (a uPlayer: P1, or P2
// for a claim); shape: unit +0xDB8 (the shape hit); flags: record +0x60; infinity: sMain+0x20E1C & 4.
// - Full: the record's damage (no armor here, or a melee hit, or a shape other than 0).
// - Blocked: armored (bit 9) and a ranged hit (flags & 0x780000000) on shape 0 from a player: damage 0, block effect,
//   record +0x8C = 1 and flag bits 31/33/34 cleared (so the reaction's bit-33 instant kill cannot follow).
// - Scaled: the same hit on a unit with bit 2 but not bit 9: damage times the float at 0x140C696F0.
// - NpcFloor: another unit's hit (the mercenaries' own rounds on each other): never below vital 1, none at vital 1
//   (times the float at 0x140FEB5CC when the attacker's +0x12E4 bit 1 is set).
// Host (HitFxFrame): a victim's hit record with nothing in it (contact and normal, all eight lanes, and the effect 0). Not
// sent, as before, but booked as empty: the contact made relative to the victim read as minus his position and was
// logged as "out of range: contact" (driven test 14, host 07:01:32).
inline bool HitRecordEmpty(const float* contact, const float* normal, int32_t effect)
{
    for (int k = 0; k < 4; ++k)
        if (contact[k] != 0.0f || normal[k] != 0.0f) return false;
    return effect == 0;
}

enum class NpcHitRule : uint8_t { Full, Blocked, Scaled, NpcFloor };
inline NpcHitRule NpcHitRuleFor(uint32_t victimAttr, bool playerHit, int32_t shape, uint64_t flags, bool infinity)
{
    if (infinity || !(victimAttr & 0x204) || (victimAttr & 0x480)) return NpcHitRule::Full;
    if (!playerHit) return NpcHitRule::NpcFloor;
    if (shape != 0 || !(flags & 0x780000000ull)) return NpcHitRule::Full;
    return (victimAttr & 0x200) ? NpcHitRule::Blocked : NpcHitRule::Scaled;
}
inline const char* NpcHitRuleName(NpcHitRule r)
{
    switch (r) {
    case NpcHitRule::Blocked: return "blocked by armor (0)";
    case NpcHitRule::Scaled: return "ranged, scaled";
    case NpcHitRule::NpcFloor: return "a unit's hit: floored at vital 1";
    default: return "full";
    }
}

// Psychopath classes (and the mercenaries, an NPC class: the last entry's notes) whose hits are claimed (HitClaim target
// kClaimUnit), matched by exact class (the DTI's static VA;
// the hit filter may run off the main thread). In each, every hit shape is in cHit slot 0, rebuilt and switched on by
// the post-update slot vtbl+0x1C8 (which also clears +0xDB0 and the record's damage every frame), and slot 0's record is
// applied by the class's Think (vtbl+0x1C0) through vtbl+0x110 (0x14014CDF0; the cultists' own 0x1402243D0) and its
// reaction vtbl+0x1E0. Each reader of the record was decompiled (2026-11-12): with +0x70 = P2 (never null) and +0x68
// null, the only unchecked item read is Larry's (flag NoStuckItem). drcoop.cpp "hit claims" has the per-class notes.
struct ClaimedClass {
    uintptr_t   dti;    // static VA
    const char* name;   // class and who, for the log
    uint8_t     flags;  // kClaimNoStuckItem, kClaimKillerMp
    uint16_t    gate;   // a pointer field the host's unit needs set for a claim to land (0: none)
    uint16_t    area;   // the only area the class is claimed in (0: every area; ClaimedIndexIn)
};
// The reaction reads the record's item (+0x68) unchecked for the stuck-item reactions 0xC/0xD (Larry: 0x1402490D8,
// 0x14024910E): a claim names no item, so those record bits are cleared (net::ZombieClaimFlags).
constexpr uint8_t kClaimNoStuckItem = 1;
// The kill counts (+0x138B, KillPP) only when the record's attacker is mpPlayer (the cultists: 0x14022438F,
// 0x140224581): the host runs the unit's update with the Frank its record names as mpPlayer (drcoop.cpp KillerOf).
constexpr uint8_t kClaimKillerMp = 2;
// A copy bound to none of the host's units takes no hit of its own either (ClaimUnitHit drops it): the tank's drones,
// whose unbound copies are only a launch not yet bound or an extra the guest removes (DroneCopyStep). A hit there
// killed the copy in our game alone, while the host's drone flew on with no copy left to show it.
constexpr uint8_t kClaimDropUnbound = 4;
// ... only while connected: with no link our own game runs the drones, and their hits land here (review 11-24). And only
// in the tank arena (`arena`): a patrol helicopter of the same class bound to none (the host not sending our area, an
// extra of ours) is one of the area's own and takes our hits as before (12-01).
inline bool DropsUnboundHit(uint8_t classFlags, bool connected, bool arena)
{
    return connected && arena && (classFlags & kClaimDropUnbound);
}
// ... in our area `area` (drcoop.cpp ClaimUnitHit asks this; the arena is 0xB03, kHeliArenaArea below).
inline bool DropsUnboundHitIn(uint8_t classFlags, bool connected, uint16_t area)
{
    return DropsUnboundHit(classFlags, connected, area == 0xB03);
}
constexpr ClaimedClass kClaimedClasses[] = {
    {0x141952EC0, "uEm53 Carlito", 0, 0},  // Food Court
    {0x141952820, "uEm45 Kent", 0, 0},
    {0x141952538, "uEm40 soldier", 0, 0},
    {0x141952618, "uEm41 Brock", 0, 0},
    {0x141952688, "uEm43 cultist", kClaimKillerMp, 0},
    {0x141952760, "uEm44 Sean", 0, 0},
    {0x141952890, "uEm46 Cliff", 0, 0},
    {0x141952958, "uEm47 Paul", 0, 0},
    {0x1419529B8, "uEm48 Adam", 0, 0},
    {0x141952A30, "uEm49 Larry", kClaimNoStuckItem, 0},
    {0x141952AE8, "uEm4a Steven", 0, 0},
    {0x141952BF8, "uEm4b Jo", 0, 0},
    {0x141952CB8, "uEm4d convict", 0, 0x13F8},  // its jeep: its shapes are on only with one (0x140258B70)
    {0x141952D20, "uEm4e Hall", 0, 0},
    {0x141952DC8, "uEm4f Cletus", 0, 0},
    {0x141952F80, "uEm54 Carlito", 0, 0},  // Entrance Plaza
    {0x1419530D0, "uEm55 Carlito", 0, 0},  // the tunnels' truck
    {0x141953138, "uEm56 Isabela", 0, 0},  // on the motorcycle
    // The Overtime tank's drones. No Think: its update 0x140277250 (vtbl+0x30, run on the guest's copies too) applies
    // slot 0's record itself (vtbl+0x100 tests +0xDB0, +0x110 0x14014CDF0 the damage, +0x118 0x14014CA70 the reaction;
    // neither reads +0x68 or +0x70), then clears +0xDB0 and rebuilds slot 0 (0x140277520). ClaimUnitHit runs before
    // that update and clears +0xDB0, so a copy takes no hit of its own. At vital < 1 it only compares +0x70 with
    // mpPlayer (0x14027743E) for its 500 PP (+0x1877, paid at 0x140277E9A): a claim names P2 and the host's update runs
    // with the nearer Frank as mpPlayer, so no flag; the jeep gun's own rounds name the jeep there, which never pays.
    // Since 12-01 in every area: the patrol helicopters (Day 5 and Overtime North Plaza, the same class) too. Before,
    // a guest's hit there hurt only its copy, whose update then died at vital < 1 in our game alone (vital 10); now the
    // host's game takes the hit and the copy dies when the host's does (drcoop.cpp PatrolHeliCopies).
    {0x1419531B8, "uEm5a drone", kClaimDropUnbound, 0, 0},  // (its log name kept, the arena's)
    // The special forces mercenaries (an NPC class; Overtime tunnels, Day 5 North Plaza). Its update is uNpc's
    // 0x14011BEA0 (vtbl+0x30 jumps there), which runs on the guest's copies too (an NPC keeps its brain) and applies
    // slot 0's record in vtbl+0x1C8 0x14011CA40: +0x100 tests +0xDB0, +0x110 0x14014CDF0 the damage (+0x70's +0x12E4
    // unchecked; a uPlayer sets the kill mark +0x138B), +0x118 0x14014CA70, then +0x1F0 0x1402E15E0: the reaction
    // 0x14011D610 copies +0x70 to +0x1398 and reads it unchecked (a claim's P2, never null). No reader of +0x68. The
    // death check 0x1402E1340 pays its 5,000 on +0x138B or a uPlayer at +0x1398 (P2 is one): no flag, no gate.
    // ClaimUnitHit clears +0xDB0 before that update, so a copy takes no hit of its own.
    {0x141956970, "uNpc70 mercenary", 0, 0},
};
constexpr int kClaimedClassN = static_cast<int>(sizeof(kClaimedClasses) / sizeof(kClaimedClasses[0]));

// The table index of a class (its DTI's static VA), or -1.
inline int ClaimedIndex(uintptr_t dti)
{
    for (int i = 0; i < kClaimedClassN; ++i)
        if (kClaimedClasses[i].dti == dti) return i;
    return -1;
}
// ... and only where the class is claimed (its area field, 0 for all): every claim decision, both roles, asks this.
inline int ClaimedIndexIn(uintptr_t dti, uint16_t area)
{
    const int i = ClaimedIndex(dti);
    return i >= 0 && (!kClaimedClasses[i].area || kClaimedClasses[i].area == area) ? i : -1;
}

// Guest, the Overtime arena (InArenaJeep): whether a hit is our Frank's own though it does not name him. A round of the
// jeep's gun (item 0x109, held by the arena jeep uOmd0) names the holder, the jeep, as attacker (attack shape owner
// +0x18, record +0x70) and the round, a uOmShellHammerMG, as its object (attack data +0x58, record +0x68): tank-6a
// facts section 5. Our jeep is the only uOmd0 here; a hit by the jeep's own body (no round) stays the jeep's, as the
// host's jeep makes the same one. The [Test] GUN2FIRE probe's rounds from the partner's gun pass too (same holder), and
// the partner's rounds here (protocol 67: `partnerRound`, a tagged shell, PartnerRoundFilter) never do.
inline bool ArenaRoundIsOurs(bool inArena, bool byArenaJeep, bool objIsMgRound, bool partnerRound)
{
    return inArena && byArenaJeep && objIsMgRound && !partnerRound;
}

// The record flags a claim is written with: the guest's, less the stuck-item bits (wire.h kClaimStuckItemBits) for a
// class whose reaction reads the record's item unchecked (kClaimNoStuckItem).
inline uint64_t ClaimFlagsFor(uint8_t classFlags, uint64_t flags, uint64_t stuckItemBits)
{
    return (classFlags & kClaimNoStuckItem) ? flags & ~stuckItemBits : flags;
}

// --- the Overtime tank's drones on the guest (arena 0xB03; drcoop.cpp DroneCopiesFrame) ---
// The guest's drones are copies of the host's, one for one: each of the host's launches is cued and launched here, its
// copy bound to the host's drone (DriveUnits) and placed at its pose. A copy's own hits are claims (kClaimDropUnbound).
// Until 11-23 nothing ended a copy: the drone's death is its update's state 3 (+0x1874, set only by its own hit step at
// vital < 1, 0x14027741F), which a copy never takes, so a copy whose host drone was shot hovered on at vital 0; once the
// host's drone was deleted its track lapsed (kDrivenMs) and the copy flew on unbound, by its own AI, or was bound again
// by a later drone of the host's (live uEm5a: host 8, guest 28 to 35; the owner: "one client that destroys the drones, it
// doesn't show up on the other"). Now (the removals only while the host's unit snapshots come for our area and visit,
// hostSending):
// - a bound copy dies the game's own death when the host's drone is dead (its vital <= 0): state 3 written as the hit
//   step writes it (a dword: sub-state, +0x1876 and the PP mark +0x1877 cleared, so no 500 PP here): it falls, bursts
//   and deletes itself after 30 steps (0x140277E00), as the host's does;
// - a bound copy whose host drone is no longer sent (kDroneGoneMs) while alive is removed (move state 3; no death
//   shown, as the host's left without one);
// - a copy bound to none of the host's drones for kDroneUnboundMs is an extra and is removed;
// - a copy that is dying is left to its death, and is never bound again (no "vital 10 (was 0)" comeback).
// Without the host's snapshots (no link, the host loading) nothing is removed: the game runs the drones until they come.
constexpr uint32_t kDroneSnapFreshMs = 200;  // the host's unit snapshots come at 20 Hz: one within this is "sending"
constexpr uint32_t kDroneGoneMs = 400;       // a drone of the host's not in its snapshots this long is gone
constexpr uint32_t kDroneUnboundMs = 1000;   // a launch is bound within ~100 ms of the host's state of its twin
enum class DroneCopy : uint8_t { Keep, Die, Remove };
struct DroneCopyIn {
    bool     bound;        // a track of the host's drones plays it
    bool     hostDead;     // ... whose newest state has vital <= 0
    uint32_t hostAgeMs;    // ... and whose newest state came this long ago
    bool     dying;        // its own death runs (+0x1874 == 3)
    bool     hostSending;  // the host's unit snapshots come for our area and visit
    uint32_t unboundMs;    // (unbound) how long it has been bound to none
};
inline DroneCopy DroneCopyStep(const DroneCopyIn& in)
{
    if (in.dying) return DroneCopy::Keep;
    if (in.bound && in.hostDead) return DroneCopy::Die;  // (whatever came since: its last word was its death)
    if (!in.hostSending) return DroneCopy::Keep;
    if (in.bound) return in.hostAgeMs >= kDroneGoneMs ? DroneCopy::Remove : DroneCopy::Keep;
    return in.unboundMs >= kDroneUnboundMs ? DroneCopy::Remove : DroneCopy::Keep;
}
// A patrol helicopter's copy (uEm5a outside the arena: one of the area's own, bound by its index) only dies with the
// host's: the drone step with no removal (it is no launch of ours to take back: a host helicopter not sent, or ours
// bound to none, flies on by its own route as before).
inline DroneCopy PatrolHeliCopyStep(bool bound, bool hostDead, bool dying)
{
    return DroneCopyStep({bound, hostDead, 0, dying, false, 0});
}
// Whether a track of the host's drones may bind one of our drones: its newest state is fresh and alive, and ours is not
// dying. A dead track binds nothing: once its copy had deleted itself, the dead drone's track (still fresh, vital 0)
// took the next free drone, usually the launch for its replacement, and the next frame killed it (review 11-24). A
// drone of the host's shot before it was bound leaves its twin unbound: an extra, removed after kDroneUnboundMs.
inline bool DroneBinds(uint32_t hostAgeMs, bool hostDead, bool oursDying)
{
    return hostAgeMs < kDroneGoneMs && !hostDead && !oursDying;
}
// A drone of the host's that has had no copy here for kDroneRefillMs (a late join, a cue lost or dropped) gets one: our
// tank launches it (as a cue does) when we show fewer live drones than the host has, at most one each kDroneRefillMs.
constexpr uint32_t kDroneRefillMs = 1000;
inline bool DroneRefillDue(uint32_t unmatchedMs, int hostLive, int oursLive, uint32_t sinceLastMs)
{
    return unmatchedMs >= kDroneRefillMs && oursLive < hostLive && sinceLastMs >= kDroneRefillMs;
}

// --- the guest's own enemies (queue items 54, 56, 46; drcoop.cpp GuestOnlyUnitsFrame) ---
// The guest's game spawns enemies by itself (an area's mercenary waves by its own Frank and random numbers, a
// psychopath's setup row as its area loads), and a unit of its own that no host unit binds ran its own brain: 12-06
// "mercenaries in the grocery store that don't exist in P1's game"; 12-05 the guest's own Kent (the host had none yet)
// died to the guest's Frank in the guest's game alone: its death set 0x50C, the guest's row D11 (+50C !14C) asked for
// event 0x46 (Kent defeated, 30000 PP) and the host started it for both (guest 01:19:11, host 19:19:12), and the flag
// went to the host as the guest's change at 01:19:36. Only the host's game decides which enemies exist. While
// connected, a listed unit of these classes bound to none of the host's units:
// - takes no hit and deals none, from its first frame (the hit filter);
// - is parked once the host's unit snapshots (an empty one when it lists none) have come for our area and visit for
//   kParkHostMs, and it has been bound to none all that time for kParkUnboundMs (the host's units bind the frame their
//   first sample comes, at 20 Hz: 20 rounds without it): out of play (ParkedAttr: not drawn, not updated), its Think
//   skipped as a copy's (EnemyThinkGate), a mercenary's rounds dropped as a copy's (CopyRoundDrops). A host unit of its
//   class binds a parked one as any free one, and it is drawn and updated again;
// - never while it holds a Frank (a hold group); outside gameplay one parked stays so until the game shows it (a
//   scene's actor), and none is parked anew;
// - none of this while the host's list is partial or the host is silent (kUnitsPartialHoldMs, kGuestAloneMs).
// Not these: survivors and hostages (uNpc), vehicles, the helicopter uEm5a (the drones' own path), uEm11, the truck's
// Carlito uEm55 and Isabela on her bike uEm56 (vehicle-tied, not checked).
constexpr uint32_t kGuestOnlyClasses[] = {
    0x1956970,  // uNpc70 mercenary
    0x1952538,  // uEm40 soldier
    0x1952618,  // uEm41 Brock
    0x1952688,  // uEm43 cultist
    0x1952760,  // uEm44 Sean
    0x1952820,  // uEm45 Kent
    0x1952890,  // uEm46 Cliff
    0x1952958,  // uEm47 Paul
    0x19529B8,  // uEm48 Adam
    0x1952A30,  // uEm49 Larry
    0x1952AE8,  // uEm4a Steven
    0x1952BF8,  // uEm4b Jo
    0x1952CB8,  // uEm4d convict
    0x1952D20,  // uEm4e Hall
    0x1952DC8,  // uEm4f Cletus
    0x1952EC0,  // uEm53 Carlito (Food Court)
    0x1952F80,  // uEm54 Carlito (Entrance Plaza)
};
constexpr int kGuestOnlyClassN = static_cast<int>(sizeof(kGuestOnlyClasses) / sizeof(kGuestOnlyClasses[0]));
inline int GuestOnlyClassIndex(uint32_t dtiRva)
{
    for (int k = 0; k < kGuestOnlyClassN; ++k)
        if (kGuestOnlyClasses[k] == dtiRva) return k;
    return -1;
}
constexpr uint32_t kParkHostMs = 1000, kParkUnboundMs = 1000;
constexpr uint32_t kParkFrameMaxMs = 100;  // (a frame counts at most this much toward either: a hitch is no second)
// Review v013h, finding 3: a host unit its snapshots leave out (the 64-unit list cap, no id, an entry out of range) has
// no host unit to bind our copy of it, which was then parked: hidden where it had run visibly before. The host says so
// (UnitSnap leftWhy, every packet of that tick) and, for kUnitsPartialHoldMs after the last such packet (a lost packet,
// a unit dropped now and then, a unit sent again binding), the guest parks and guards none of its own.
// Review v013k F4: 2 s let a list near 64 blink our enemies (shown 2 s, guarded 1 s, parked again): held 10 s.
constexpr uint32_t kUnitsPartialHoldMs = 10000;
// Finding 2: with no host snapshot for our area and visit for kGuestAloneMs (the host elsewhere, loading, at the title,
// in a scene; counted from our area's start and the link's), the guest is alone there: its own enemies run as their
// own, hits and all, until the snapshots come again (then guarded, and parked after kParkHostMs as at the start).
constexpr uint32_t kGuestAloneMs = 5000;
enum class GuestOnly : uint8_t { None, Guarded, Parked };
// `hostSendingMs`: the time the host's snapshots have come in our area (frames with one within kDroneSnapFreshMs);
// `unboundMs`: the time the unit has been bound to none in those frames. A gap in the snapshots pauses both, it does
// not start them over, and lets no parked unit go (review: a 200 ms hitch showed every parked unit for a second): a
// parked one (`wasParked`) goes back only when a host unit binds it, it takes a Frank in a hold, the game shows it
// outside gameplay (below), the link ends, the host's list is partial (`partial`: rules::UnitsPartial) or the host is silent for kGuestAloneMs
// (`hostSilentMs`: rules::SilenceStep).
// Finding 6: outside gameplay (a scene of ours, our Frank down in mode 6) a parked unit stays parked, its bits no longer
// cleared each frame; it is given back only once the game itself sets one of them (`shown`: a scene showing its actor).
// One not parked yet is only guarded there, as before.
inline GuestOnly GuestOnlyStep(bool connected, int classIndex, bool bound, bool gameplay, bool inHold, bool wasParked,
                               uint32_t hostSendingMs, uint32_t unboundMs, bool partial, uint32_t hostSilentMs,
                               bool shown = false)
{
    if (!connected || classIndex < 0 || bound) return GuestOnly::None;
    if (partial || hostSilentMs >= kGuestAloneMs) return GuestOnly::None;
    if (inHold) return GuestOnly::Guarded;
    if (!gameplay) return wasParked && !shown ? GuestOnly::Parked : GuestOnly::Guarded;
    if (wasParked) return GuestOnly::Parked;
    return hostSendingMs >= kParkHostMs && unboundMs >= kParkUnboundMs ? GuestOnly::Parked : GuestOnly::Guarded;
}
// One frame of those times: `frameMs` (capped at kParkFrameMaxMs) added while the host's snapshots come, else none.
inline uint32_t ParkTimeStep(uint32_t ms, bool sending, uint32_t frameMs)
{
    return sending ? ms + (frameMs < kParkFrameMaxMs ? frameMs : kParkFrameMaxMs) : ms;
}
// The host's silence: frames with no fresh snapshot add (capped as ParkTimeStep's), a fresh one starts it over. Only
// frames of our gameplay count (`ourPlay`; finding 6): the host sends no unit snapshot outside its own gameplay, so a
// scene both games play longer than kGuestAloneMs let every parked unit go. A scene of ours pauses it.
inline uint32_t SilenceStep(uint32_t ms, bool sending, uint32_t frameMs, bool ourPlay)
{
    if (sending) return 0;
    return ourPlay ? ms + (frameMs < kParkFrameMaxMs ? frameMs : kParkFrameMaxMs) : ms;
}
// Guest: the host's list partial now: a partial packet came `sinceMs` ago (`any`: one came this area and visit).
inline bool UnitsPartial(bool any, uint32_t sinceMs) { return any && sinceMs < kUnitsPartialHoldMs; }
// Guest (GuestOnlyGiveBackMissing): a parked unit no longer held this frame (`listed`: in the new entries) is given
// back while it is a live unit (review v013k F2).
inline bool ParkedLeftOutGoesBack(bool parked, bool listed, bool live) { return parked && !listed && live; }
// Host: one unit of its list left out of this tick's snapshots (`why` a net::kUnitsLeft* bit). Only the guest-parked
// classes count (`guestClass`, GuestOnlyClassIndex; a survivor or vehicle left out parks nothing there), and a full
// list always (`guestClass` ignored: what lies past it is not known).
inline void UnitsLeftNote(uint8_t* left, uint8_t* leftWhy, uint8_t why, int guestClass, bool listFull)
{
    if (!listFull && guestClass < 0) return;
    *leftWhy = static_cast<uint8_t>(*leftWhy | why);
    if (!listFull && *left < 255) ++*left;
}
// Finding 1: a parked unit is out of play. Its attr update bit (10) and draw bit (11) are cleared each frame it is
// parked: the unit loop (0x140630834) runs its update only with bit 10, so its brain, motions, sounds, fire, grabs and
// Think all stop; the hit system ignores attacks from a unit without it; the character registry's searches
// (0x14009F100 and its five siblings, 0x140090A80 ... 0x14009EFE0: Frank's lock-on 0x1401D94D3, the psychopaths' and
// soldiers' target searches) skip it. Its hand item (a mercenary's rifle, a unit of its own) the same way. Given back:
// each bit set at the park is set again; one the game set since (a scene showing its actor) stays.
constexpr uint32_t kParkAttrBits = (1u << 10) | (1u << 11);
inline uint32_t ParkedAttr(uint32_t attr) { return attr & ~kParkAttrBits; }
inline uint32_t UnparkedAttr(uint32_t attr, uint32_t atPark) { return attr | (atPark & kParkAttrBits); }
constexpr float kParkedNearCm = 200.0f;  // (a parked unit this near our Frank: a dev line, a push or block to watch for)
inline bool ParkedNear(float dist2) { return dist2 < kParkedNearCm * kParkedNearCm; }

// Host: whether a claim may land on a claimed psychopath now, as the game's own hit could. No hit lands while sMain
// +0x203B0 bit 31 is set (the hit filter 0x140011700 refuses every hit) or +0x203AC bit 3 (the hit system is off,
// 0x140011A55: a defeat freeze), nor while he holds a Frank (behaviour mode 3), nor without his class's gate field (a
// convict's shapes are on only on his jeep, +0x13F8: 0x140258B70).
enum class ClaimGate : uint8_t { Ok, NoHits, Holding, NoGateField };
inline ClaimGate UnitClaimGate(uint32_t storyBits, uint32_t playBits, uint8_t mode, uint16_t gate, bool gateSet)
{
    if ((storyBits & 0x80000000u) || (playBits & 8)) return ClaimGate::NoHits;
    if (mode == 3) return ClaimGate::Holding;
    if (gate && !gateSet) return ClaimGate::NoGateField;
    return ClaimGate::Ok;
}

// Host: a class's pointer field that holds a Frank (the DTI's static VA, the offset).
struct TargetField {
    uintptr_t dti;
    size_t    off;
};
// Units that keep an explicit Frank target field, found by scanning for pointers to the player (Day 5: soldiers uNpc70
// at +0x16B0 (attack) and +0x17A8 (move), their uEm5a units at +0x16A0), and psychopaths that copy mpPlayer into a field
// once (first-frame setup, constructor or first react) and aim by it, so the host-run's mpPlayer swap never reached them
// (10-28 mapping, notes/reference/enemies.md): Brock +0x1480 (0x1402208E5), Kent +0x1580 (react 0x14022C8EA), Cletus
// +0x13F8 (react 0x14025F0D8; his gun-shop hold holds that Frank), Isabela +0x1400 (ctor 0x1402752E2) and the military
// helicopter uEm50 +0x1480 (0x14026414F, 0x14026470B). Moved to the Frank the unit's update runs for (TargetOthers:
// rules::EnemyTargetFor).
// Cliff +0x13E8 (whom he goes for and may grab) is written every frame by his vtbl+0x38, a step outside the swap: it was
// always our Frank, and he stood still beside a partner fighting him alone (12-29).
// The convicts' jeep uVehicleOm9a +0x3690: its target (rules::JeepEngages below).
constexpr uintptr_t kJeepDti = 0x141950A78;  // uVehicleOm9a
constexpr TargetField kTargetFields[] = {
    {0x141956970 /*uNpc70*/, 0x16B0}, {0x141956970 /*uNpc70*/, 0x17A8}, {0x1419531B8 /*uEm5a*/, 0x16A0},
    {0x141952618 /*uEm41*/, 0x1480},  {0x141952820 /*uEm45*/, 0x1580},  {0x141952DC8 /*uEm4f*/, 0x13F8},
    {0x141953138 /*uEm56*/, 0x1400},  {0x141952E48 /*uEm50*/, 0x1480},  {0x141952890 /*uEm46*/, 0x13E8},
    {kJeepDti, 0x3690}};

// --- the convicts' jeep goes after either Frank (host; drcoop.cpp JeepHostAim) ---
// The jeep (uVehicleOm9a) drives and fires by its own move as a vehicle, never host-run. Its target choice 0x1401D3D30
// keeps a mode at +0x36FC: 0 none yet, 1 a Frank, 2 the nearest uNpc (0x1401D1DF0). In modes 0 and 2 it takes mpPlayer
// as its target +0x3690 once he is within kJeepSeeFrankCm (0x1401D1E70, 0x140C6DBF4) and goes to mode 1, which nothing
// leaves (only the constructor 0x1401CF580 writes +0x36FC and +0x3690 otherwise). Its drive goal +0x3650 (target plus
// an offset, each frame in modes 1 and 2) and its gun AI 0x1401D0430 (aim +0x3670) read only +0x3690. So the host gives
// it the Frank rules::EnemyTargetFor chooses for it: TargetOthers writes +0x3690 while it holds a Frank (kTargetFields),
// and while it holds none (modes 0 and 2) either Frank within kJeepSeeFrankCm engages it: +0x3690 = the chosen Frank,
// then mode 1 and +0x36D4 = 1, as 0x1401D3D30 does for mpPlayer. With either Frank in reach, not only mpPlayer, the
// rule is the same for both.
constexpr float kJeepSeeFrankCm = 2000.0f;
inline bool JeepEngages(uint8_t mode, float dist0, float dist1)
{
    return (mode == 0 || mode == 2) && (dist0 < kJeepSeeFrankCm || dist1 < kJeepSeeFrankCm);  // (NaN: no)
}
// Fields that hold a Frank but are no targeting rule: only put back to P1 when P2 goes (UntargetP2). uNpc70 +0x1398
// and +0x1F10 (seen holding a Frank, notes/recon.md). The psychopaths' reactions that take the hit record's attacker
// (+0x70, P2 for a claim or P2's own hit) as their target: Kent +0x13E0 (0x140230680), the cultists +0x1778 (Think
// 0x140223E36), Jo +0x1608 (0x1402545D0), the Halls +0x16A0 (0x14025C1E0), Cletus +0x13E8 (0x140260B00) and Carlito in
// the Entrance Plaza +0x1608 / +0x1610 (0x140270C60); their actions read them later. And the fields their updates
// write from mpPlayer, which the host-run swap makes P2 while one is after P2 (enemies.md section 2.5; each write
// checked in the exe 11-12): the cultists +0x14F8 (0x140224C2D; called through at vtbl +0x188 in 0x140224BC0), Sean
// +0x1528 (0x14022A2F9, decide 0x14022AF1C), Paul +0x1408 (decide 0x14023EB97), Larry
// +0x1448 (0x140249C2F), Jo +0x15E8 (decide 0x140255524), the Halls +0x1698 (0x14025D7AE) and Carlito in the Entrance
// Plaza +0x15F8 (0x140271ED6).
constexpr TargetField kFrankRefFields[] = {
    {0x141956970 /*uNpc70*/, 0x1398}, {0x141956970 /*uNpc70*/, 0x1F10}, {0x141952820 /*uEm45*/, 0x13E0},
    {0x141952688 /*uEm43*/, 0x1778},  {0x141952BF8 /*uEm4b*/, 0x1608},  {0x141952D20 /*uEm4e*/, 0x16A0},
    {0x141952DC8 /*uEm4f*/, 0x13E8},  {0x141952F80 /*uEm54*/, 0x1608},  {0x141952F80 /*uEm54*/, 0x1610},
    {0x141952688 /*uEm43*/, 0x14F8},  {0x141952760 /*uEm44*/, 0x1528},
    {0x141952958 /*uEm47*/, 0x1408},  {0x141952A30 /*uEm49*/, 0x1448},  {0x141952BF8 /*uEm4b*/, 0x15E8},
    {0x141952D20 /*uEm4e*/, 0x1698},  {0x141952F80 /*uEm54*/, 0x15F8}};
constexpr uintptr_t kNpc70Dti = 0x141956970;  // the special forces mercenaries (an NPC class, claimed: kClaimedClasses)
// Classes whose kill PP the game pays per kill (KillPP 0x140109620: the cultists 500, each convict 3,000, each Hall
// 15,000) or in their death check (the soldiers' 5,000), routed to the Frank who hit last (KillPPHook).
constexpr uintptr_t kPerKillPPClasses[] = {0x141952688 /*uEm43*/, 0x141952CB8 /*uEm4d*/, 0x141952D20 /*uEm4e*/, kNpc70Dti};

// The log's claim counts by class: "uEm53 Carlito 3, uEm45 Kent 1" in table order (classes with none left out), "none"
// when all are 0. Cut after the last entry that fits (", ..." marks the cut; always NUL-terminated). Returns the length.
inline int ClaimCounts(char* out, size_t cap, const uint32_t (&counts)[kClaimedClassN])
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    size_t len = 0;
    bool any = false;
    for (int i = 0; i < kClaimedClassN; ++i) {
        if (!counts[i]) continue;
        any = true;
        char entry[64];
        const int n = snprintf(entry, sizeof(entry), "%s%s %u", len ? ", " : "", kClaimedClasses[i].name, counts[i]);
        if (n <= 0) continue;
        bool after = false;  // (room for the cut mark only when another entry follows)
        for (int j = i + 1; j < kClaimedClassN && !after; ++j) after = counts[j] != 0;
        if (len + static_cast<size_t>(n) + 1 + (after ? strlen(", ...") : 0) > cap) {
            const char* more = len ? ", ..." : "...";
            if (len + strlen(more) < cap) {
                memcpy(out + len, more, strlen(more) + 1);
                len += strlen(more);
            }
            return static_cast<int>(len);
        }
        memcpy(out + len, entry, static_cast<size_t>(n) + 1);
        len += static_cast<size_t>(n);
    }
    if (!any && cap > 4) {
        memcpy(out, "none", 5);
        len = 4;
    }
    return static_cast<int>(len);
}

// --- which Frank a non-zombie enemy goes after (host: UpdateHostUnits, TargetOthers) ---
// Nearer or the bigger threat, the same for both Franks: a Frank who damaged the unit lately counts as nearer than he
// is (his distance minus a bonus that fades from kAimThreatBonus to 0 over kAimThreatFadeMs), and the unit goes after
// the smaller of these. A switch needs the other Frank kAimHysteresis nearer than the current one, and none comes within
// kAimMinHoldMs of the last. A unit whose Frank is down goes to the other at once if he stands (both down: it keeps
// its own); one holding a Frank, or whose Frank is held, keeps him. The numbers are the owner's to tune (cm, ms).
constexpr float    kAimThreatBonus = 800.0f;  // 8 m nearer right after his hit
constexpr uint32_t kAimThreatFadeMs = 6000;   // ... fading linearly to 0 over 6 s
constexpr float    kAimHysteresis = 300.0f;   // 3 m: against flip-flopping
constexpr uint32_t kAimMinHoldMs = 1500;      // no new switch within 1.5 s of the last
constexpr uint32_t kAimNoHit = 0xFFFFFFFFu;   // a hit age: no hit by that Frank on record

enum class AimWhy : uint8_t { Kept, First, Nearer, Threat, Down };  // (Down: its Frank went down)
struct AimInput {
    float    dist[2];       // each Frank's distance to the unit (0 ours, 1 the partner's)
    bool     down[2];       // that Frank may not be chosen (down or dead)
    uint32_t hitAgeMs[2];   // since that Frank last damaged this unit (kAimNoHit: never)
    int8_t   cur;           // the Frank it goes after now (0, 1; -1: a new unit)
    uint32_t sinceSwitchMs; // since its last switch (or its first choice)
    bool     holding;       // it holds a Frank, or its Frank is held
    bool     tieToSecond;   // a new unit with both exactly equal: the second Frank (a bit of the unit's own address)
};
struct AimChoice {
    int8_t who;  // 0 or 1
    AimWhy why;
};

inline float AimThreat(uint32_t ageMs)
{
    return ageMs >= kAimThreatFadeMs ? 0.0f
                                     : kAimThreatBonus * (1.0f - static_cast<float>(ageMs) / static_cast<float>(kAimThreatFadeMs));
}

inline AimChoice EnemyTargetFor(const AimInput& in)
{
    const float e[2] = {in.dist[0] - AimThreat(in.hitAgeMs[0]), in.dist[1] - AimThreat(in.hitAgeMs[1])};
    if (in.cur != 0 && in.cur != 1) {
        if (in.down[0] != in.down[1]) return {static_cast<int8_t>(in.down[0] ? 1 : 0), AimWhy::First};
        if (e[0] < e[1]) return {0, AimWhy::First};
        if (e[1] < e[0]) return {1, AimWhy::First};
        return {static_cast<int8_t>(in.tieToSecond ? 1 : 0), AimWhy::First};  // (equal, or NaN)
    }
    const int cur = in.cur, other = 1 - cur;
    if (in.down[cur] && !in.down[other]) return {static_cast<int8_t>(other), AimWhy::Down};
    if (in.down[other] || in.holding || in.sinceSwitchMs < kAimMinHoldMs) return {in.cur, AimWhy::Kept};
    if (!(e[other] < e[cur] - kAimHysteresis)) return {in.cur, AimWhy::Kept};  // (NaN: kept)
    // Nearer when the real distances alone would have switched it; else the hits did.
    return {static_cast<int8_t>(other), in.dist[other] < in.dist[cur] - kAimHysteresis ? AimWhy::Nearer : AimWhy::Threat};
}

// The 10 s log's counts for one class: unit-updates that went after each Frank, and switches by why.
struct AimClassCount {
    uint32_t ups[2];
    uint32_t nearer, threat, down;
};
// The claimed classes in table order, then "other": the unclaimed ones (Day 5's helicopters, survivors no Frank leads),
// then the convicts' jeep (JeepEngages; its choices per frame, as a unit's per update).
constexpr int kAimOtherClass = kClaimedClassN, kAimJeepClass = kClaimedClassN + 1;
constexpr int kAimClassN = kClaimedClassN + 2;
inline const char* AimClassName(int i)
{
    return i < kClaimedClassN ? kClaimedClasses[i].name : i == kAimJeepClass ? "uVehicleOm9a jeep" : "other";
}

// "uNpc70 mercenary 412/388 (1 nearer, 2 threat, 0 down)" per class with any update, in table order; "none" when
// none had any. Cut after the last entry that fits (", ..." marks the cut; always NUL-terminated). Returns the length.
inline int AimCounts(char* out, size_t cap, const AimClassCount (&counts)[kAimClassN])
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    size_t len = 0;
    bool any = false;
    auto used = [&](int i) { return counts[i].ups[0] || counts[i].ups[1] || counts[i].nearer || counts[i].threat || counts[i].down; };
    for (int i = 0; i < kAimClassN; ++i) {
        if (!used(i)) continue;
        any = true;
        const AimClassCount& c = counts[i];
        char entry[112];
        const int n = snprintf(entry, sizeof(entry), "%s%s %u/%u (%u nearer, %u threat, %u down)", len ? ", " : "",
                               AimClassName(i), c.ups[0], c.ups[1], c.nearer,
                               c.threat, c.down);
        if (n <= 0) continue;
        bool after = false;
        for (int j = i + 1; j < kAimClassN && !after; ++j) after = used(j);
        if (len + static_cast<size_t>(n) + 1 + (after ? strlen(", ...") : 0) > cap) {
            const char* more = len ? ", ..." : "...";
            if (len + strlen(more) < cap) {
                memcpy(out + len, more, strlen(more) + 1);
                len += strlen(more);
            }
            return static_cast<int>(len);
        }
        memcpy(out + len, entry, static_cast<size_t>(n) + 1);
        len += static_cast<size_t>(n);
    }
    if (!any && cap > 4) {
        memcpy(out, "none", 5);
        len = 4;
    }
    return static_cast<int>(len);
}

// --- vehicles (protocol 55) ---
// Rotations as the game keeps them at +0x50: x, y, z, w (identity 0, 0, 0, 1), applied as q v q*.
inline void QuatMul(const float* a, const float* b, float* out)
{
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

// The bicycle's (uVehicleOm9d) Havok body for the pose it is shown at. Its game shows it 30 cm above its body along its
// own up axis and pitched 8 degrees more (0x1401D6B10; the pitch of yaw, pitch, lean in that order, so about the level
// axis across it); the other vehicle classes are shown at their body's pose. A copy whose body was put at the shown pose
// stood 30 cm in the air, nose up (12-29).
constexpr float kBicycleLift = 30.0f, kBicyclePitch = 0.13962635f;
inline void BicycleBody(const float* pos, const float* quat, float* bodyPos, float* bodyQuat)
{
    const float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
    bodyPos[0] = pos[0] - kBicycleLift * 2.0f * (x * y - w * z);
    bodyPos[1] = pos[1] - kBicycleLift * (1.0f - 2.0f * (x * x + z * z));
    bodyPos[2] = pos[2] - kBicycleLift * 2.0f * (y * z + w * x);
    const float yaw = atan2f(2.0f * (x * z + w * y), 1.0f - 2.0f * (x * x + y * y)), s = -sinf(kBicyclePitch * 0.5f);
    const float back[4] = {s * cosf(yaw), 0.0f, -s * sinf(yaw), cosf(kBicyclePitch * 0.5f)};
    QuatMul(back, quat, bodyQuat);
}

// q scaled to length 1 (identity for a zero or broken one).
inline void QuatNorm(float* q)
{
    const float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(n > 1.0e-6f && n < 1.0e6f)) {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
        return;
    }
    for (int i = 0; i < 4; ++i) q[i] /= n;
}

inline void QuatRotate(const float* q, const float* v, float* out)
{
    const float p[4] = {v[0], v[1], v[2], 0.0f};
    const float c[4] = {-q[0], -q[1], -q[2], q[3]};
    float t[4], r[4];
    QuatMul(q, p, t);
    QuatMul(t, c, r);
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

// A rider's pose in his vehicle's frame (the sender) and back in the world from a vehicle's pose (the receiver, at its
// copy): RideWorld(v, RideLocal(v, x)) == x for the same vehicle pose, whatever the convention of the game's rotations.
inline void RideLocal(const float* vehPos, const float* vehQuat, const float* pos, const float* quat, float* lpos,
                      float* lquat)
{
    float vq[4] = {vehQuat[0], vehQuat[1], vehQuat[2], vehQuat[3]};
    QuatNorm(vq);
    const float inv[4] = {-vq[0], -vq[1], -vq[2], vq[3]};
    const float d[3] = {pos[0] - vehPos[0], pos[1] - vehPos[1], pos[2] - vehPos[2]};
    QuatRotate(inv, d, lpos);
    QuatMul(inv, quat, lquat);
    QuatNorm(lquat);
}
inline void RideWorld(const float* vehPos, const float* vehQuat, const float* lpos, const float* lquat, float* pos,
                      float* quat)
{
    float vq[4] = {vehQuat[0], vehQuat[1], vehQuat[2], vehQuat[3]};
    QuatNorm(vq);
    float d[3];
    QuatRotate(vq, lpos, d);
    for (int i = 0; i < 3; ++i) pos[i] = vehPos[i] + d[i];
    QuatMul(vq, lquat, quat);
    QuatNorm(quat);
}

// Guest: a convict the host has on his jeep sits on our copy of it. The host's convict (alive or dead) is put in his
// seat by his own Think (0x140259000 ends in 0x140258090: seats 0 and 1 from the jeep's pose, seat 2, the gunner, from
// its turret joint 12; a driver or passenger who dies falls off: +0x13E0 bit 8, 0x140256F00 / 0x140257160), so the
// host's samples of the two agree. Our copies are placed from their own samples, which is the same while the host's
// jeep is drawn here from its samples too; but once our Frank drives the jeep, our game moves it and its convicts
// stay on the host's samples, 120 ms and a round trip behind (the owner, 11-24: the dead convict in the back "flying and
// lagging behind the car"). So a rider within kJeepRiderCm of the host's jeep at the same render time keeps that
// offset in the jeep's frame from our jeep's pose here (rules::RideLocal / RideWorld). False: farther (fallen off,
// thrown), left on its samples.
constexpr float kJeepRiderCm = 350.0f;
inline bool RiderOnCopy(const float* hostVehPos, const float* hostVehQuat, const float* riderPos, const float* riderQuat,
                        const float* herePos, const float* hereQuat, float* outPos, float* outQuat)
{
    for (int i = 0; i < 4; ++i)  // (our jeep's pose: a broken one seats nobody)
        if (!(hereQuat[i] >= -1.01f && hereQuat[i] <= 1.01f) || (i < 3 && !(fabsf(herePos[i]) < 1.0e7f))) return false;
    float lpos[3], lquat[4];
    RideLocal(hostVehPos, hostVehQuat, riderPos, riderQuat, lpos, lquat);
    if (!(lpos[0] * lpos[0] + lpos[1] * lpos[1] + lpos[2] * lpos[2] < kJeepRiderCm * kJeepRiderCm)) return false;
    RideWorld(herePos, hereQuat, lpos, lquat, outPos, outQuat);
    return true;
}
// ... and only one that rides with it: his offset in the jeep's frame now and kJeepRiderCheckMs before (both host
// samples) within kJeepRiderSlipCm. A body that fell off beside the jeep (a dead driver or passenger, +0x13E0 bit 8)
// drifts in that frame once the jeep moves, or while it falls; a seated one (the gunner's turret stands still once he is
// dead; all three are dead before a Frank can drive it, 0x1401D1ED0) does not. A still jeep with a body beside it seats
// that body until either moves.
// A convict dead in the host's game stays on the jeep only as its gunner (seat 2 has no fall-off bit); a dead driver or
// passenger is where he fell (his samples).
inline bool JeepSeatsRider(bool hostDead, bool gunner) { return !hostDead || gunner; }
constexpr uint32_t kJeepRiderCheckMs = 150;
constexpr float    kJeepRiderSlipCm = 40.0f;
inline bool RiderStill(const float* vehPosA, const float* vehQuatA, const float* riderA, const float* vehPosB,
                       const float* vehQuatB, const float* riderB)
{
    const float unit[4] = {0, 0, 0, 1};
    float a[3], b[3], qa[4], qb[4];
    RideLocal(vehPosA, vehQuatA, riderA, unit, a, qa);
    RideLocal(vehPosB, vehQuatB, riderB, unit, b, qb);
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < kJeepRiderSlipCm * kJeepRiderSlipCm;  // (NaN: no)
}

// --- a vehicle copy's wheels and engine follow its placements ---
// A copy (the host's vehicle on the guest, DriveUnits; ours the partner drives on the host, PlaceHeld) is placed each
// frame, so its Havok chassis has no speed. Its move reads the speed the Havok step left (the instance's vt+0x70, |chassis
// velocity| x 3.6 km/h) into one field, copies it at its start into another that vt+0x1D8 returns, and sets the engine's
// rpm target from that (0x1401C4930: speed / max +0x30F0 x 1024, the sound 0x1400B6080 each frame); the wheels turn by
// the spin angle Havok integrates from the chassis velocity (0x1405BC828). So the copy idles with still wheels. The
// fields per class (the Havok step's speed, and its copy at the move's start), by DTI; 0: not a vehicle with these.
struct RollFields {
    uint16_t havokKmh, moveKmh;
};
inline RollFields RollFieldsOf(uintptr_t dti)
{
    switch (dti) {
    case 0x141950910:  // uVehicleOm09, the small car
    case 0x141950998:  // uVehicleOm98, the sedan
    case 0x141950A00:  // uVehicleOm99, the truck
    case 0x141950AF8:  // uVehicleOm9b, the motorbike
    case 0x141950B70:  // uVehicleOm9d, the bicycle
        return {0x3048, 0x304C};
    case 0x141950A78:  // uVehicleOm9a, the convicts' jeep
        return {0x36A4, 0x36A8};
    default:  // (the arena jeep uOmd0, the tank uOmbb, Isabela's bike uOm9b: uOm classes without these)
        return {0, 0};
    }
}
// The copy's speed from its own placements: the signed step along its forward (body-local +z: the seats behind the
// driver sit at -z, objects.md), smoothed. A step over kRollJumpCm in one placement (a bind, a snap, an area change) or
// after a gap over kRollGapMs gives no speed and starts again from rest; under kRollMinKmh the copy is left as the game
// runs it (a parked car stays silent with still wheels).
constexpr float    kRollJumpCm = 600.0f;
constexpr uint32_t kRollGapMs = 250;
constexpr float    kRollBlend = 0.25f;
constexpr float    kRollMinKmh = 1.0f;
constexpr float    kRollKmhPerCms = 0.036f;
struct RollState {
    bool     have;
    float    pos[3];
    uint32_t ms;
    float    cms;  // smoothed signed speed along forward, cm/s
};
// The class's max speed (+0x30F0: 90 car, 70 jeep, 60 truck), or 120 when the field is not a plausible one.
inline float RollMaxKmh(float field) { return field >= 10.0f && field <= 300.0f ? field : 120.0f; }
// One placement at nowMs. Returns the signed distance (cm) the wheels roll for it, clamped to the max speed; 0 for the
// first, a jump, a gap or a broken pose. Two placements in one millisecond: the second waits for the next.
inline float RollStep(RollState& s, const float* pos, const float* quat, uint32_t nowMs, float maxKmh)
{
    const uint32_t dt = nowMs - s.ms;
    if (s.have && dt == 0) return 0.0f;
    float step = 0.0f;
    bool moved = false;
    if (s.have && dt <= kRollGapMs) {
        float q[4] = {quat[0], quat[1], quat[2], quat[3]}, fwd[3];
        const float z[3] = {0.0f, 0.0f, 1.0f};
        QuatNorm(q);
        QuatRotate(q, z, fwd);
        const float d[3] = {pos[0] - s.pos[0], pos[1] - s.pos[1], pos[2] - s.pos[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < kRollJumpCm * kRollJumpCm) {  // (NaN: no)
            const float maxCm = maxKmh / kRollKmhPerCms * static_cast<float>(dt) / 1000.0f;
            step = d[0] * fwd[0] + d[1] * fwd[1] + d[2] * fwd[2];
            step = step > maxCm ? maxCm : step < -maxCm ? -maxCm : step;
            s.cms += (step * 1000.0f / static_cast<float>(dt) - s.cms) * kRollBlend;
            moved = true;
        }
    }
    if (!moved) {
        step = 0.0f;
        s.cms = 0.0f;
    }
    s.have = true;
    memcpy(s.pos, pos, sizeof(s.pos));
    s.ms = nowMs;
    return step;
}
// The engine's speed (km/h, unsigned as Havok's) from the smoothed speed, at most the class's max.
inline float RollKmh(float cms, float maxKmh)
{
    const float kmh = fabsf(cms) * kRollKmhPerCms;
    return !(kmh >= 0.0f) ? 0.0f : kmh < maxKmh ? kmh : maxKmh;
}
inline bool RollFeeds(float kmh) { return kmh >= kRollMinKmh; }
// A wheel's spin angle after rolling stepCm on a wheel of radiusM metres, kept within +-1000 pi as Havok keeps it
// (0x1405BC57A). A broken radius or step leaves it.
constexpr float kHavokSpinWrap = 3141.5927f;
inline float WheelSpin(float angle, float stepCm, float radiusM)
{
    if (!(radiusM >= 0.05f && radiusM <= 3.0f) || !(fabsf(stepCm) < kRollJumpCm) || !(fabsf(angle) < 1.0e5f))
        return angle;
    float a = angle + stepCm / 100.0f / radiusM;
    if (a > kHavokSpinWrap) a -= kHavokSpinWrap;
    else if (a < -kHavokSpinWrap) a += kHavokSpinWrap;
    return a;
}
// A copy's wreck engine stop. Each move whose vital is under 1 runs the wreck step (0x1401C48E0 for the four cars; the
// bikes inline at 0x1401D4BDD and 0x1401D6D8E), which stops the engine's sound bank (vt+0x218: the sound manager's vt+0x90
// on +0x10A0) only while the byte +0x3295 is 0, then sets it; nothing clears it (those six instructions are its only
// users). A copy's vital is the owner's, written before its move, but this game's own hits on it inside the move (the hit
// step 0x1401C43F0) can take it to 0 there: that wreck spent the one stop, the next frame's owner vital revived the engine
// loop (0x1400B6080 each move), and the owner's real wreck later stopped nothing (11-26: the guest's car kept revving on
// the host). So around a placed copy's move while the owner has it whole, the byte reads "stopped" (a wreck here makes
// no stop) and is 0 after it (armed); once the owner's vital is under 1 the game's own step stops it once.
inline bool CopyWreckStopHeld(bool placedCopy, int32_t ownerVital) { return placedCopy && ownerVital > 0; }
// The byte to write around a held copy's move: before 1, after 0; -1 (not held): left as the game has it.
inline int CopyWreckStopByte(bool held, bool before) { return !held ? -1 : before ? 1 : 0; }

// --- P2's update and our Frank's ride ---
// The game task's ride type ([sMain+0x20DC0]+0x1F4: 1-4 the car handler 0x1401E86D3.., 2-6 the vehicles' own get-ins,
// 0x1401C7B64 .. 0x1401D854A; 7 an item ride, 0x1401955DF) is one per game: our Frank's. The player selector 0x1401EDF60
// starts an item's attack (the chooser 0x1401E9C30, 0x1401EE1AF) and a jump (0x1401EE8A7) only while it is 0 or 7, so
// while our Frank rode, P2 started none of the partner's swings or jumps (11-26 host: our Frank on the motorbike from
// 01:03:22, all 15 of the guest's Small Chainsaw swings in that time followed as poses, with no hits or swing sounds of
// P2's own). In the partner's game the type is his own ride's, which is none while his presses move P2: so P2's update
// runs with none, and ours is put back after it. Kept as it is: 0, and 7 (both gates pass; the motion sound events
// 0x1400B18F0 tell 7 apart).
constexpr uint32_t kRideTypeItem = 7;
inline bool P2LendsNoRide(uint32_t ourRideType) { return ourRideType != 0 && ourRideType != kRideTypeItem; }

// Host, HitFilterHook (item 57): a vehicle the partner rode counts as his for its hits on P2 until kRideLeftGraceMs after
// his state stopped naming it. 12-06 the guest got off the bicycle and the host's bike, given back to the host's game,
// rolled into P2 40-60 ms later: damage 250 and a knockdown sent to the guest. `sinceLeftMs` wraps to a large value
// when no get-out was seen.
constexpr uint32_t kRideLeftGraceMs = 1500;
inline bool RideLeftHitIsHis(bool byLeftRide, uint32_t sinceLeftMs) { return byLeftRide && sinceLeftMs < kRideLeftGraceMs; }

// --- the Overtime jeep's second gun (protocol 64) ---
// A joint's world rotation from its matrix rows (+0x60 x axis, +0x70 y, +0x80 z: where its own axes point) as the
// quaternion at +0x50 keeps one: QuatRotate(q, axis i's unit vector) = row i. Rows that are not quite a rotation give
// the nearest one this way finds; broken ones give the identity (QuatNorm).
inline void QuatFromAxes(const float* x, const float* y, const float* z, float* q)
{
    // m[row][col], column c = axis c: the matrix that turns local vectors into world ones.
    const float m00 = x[0], m10 = x[1], m20 = x[2], m01 = y[0], m11 = y[1], m21 = y[2], m02 = z[0], m12 = z[1], m22 = z[2];
    const float tr = m00 + m11 + m22;
    if (tr > 0.0f) {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = sqrtf(fmaxf(1.0f + m00 - m11 - m22, 1.0e-12f)) * 2.0f;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = sqrtf(fmaxf(1.0f + m11 - m00 - m22, 1.0e-12f)) * 2.0f;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        const float s = sqrtf(fmaxf(1.0f + m22 - m00 - m11, 1.0e-12f)) * 2.0f;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
    QuatNorm(q);
}

// An item's drawn rotation from its world matrix rows (+0xB0 x axis, +0xC0 y, +0xD0 z; the game's own release rebuilds
// +0x50 from these rows, so a body item's +0x50 may lag them: unverified), the rows scaled to length 1 first. False (and
// the identity) for rows that are no rotation.
inline bool ItemRowsQuat(const float* x, const float* y, const float* z, float* q)
{
    float r[3][3];
    const float* in[3] = {x, y, z};
    for (int i = 0; i < 3; ++i) {
        const float n = sqrtf(in[i][0] * in[i][0] + in[i][1] * in[i][1] + in[i][2] * in[i][2]);
        if (!(n > 1.0e-3f && n < 1.0e3f)) {
            q[0] = q[1] = q[2] = 0.0f;
            q[3] = 1.0f;
            return false;
        }
        for (int k = 0; k < 3; ++k) r[i][k] = in[i][k] / n;
    }
    QuatFromAxes(r[0], r[1], r[2], q);
    return true;
}

// The rotation a container's content is made with at its maker's rest report (SpillFallFrame's re-make): the reported
// one, unless that is the plain upright rotation the rest reports carried before 11-24 (a mannequin's piece then
// stood up where it was re-made) and our own copy's rotation is known: then ours, which lies as it fell here.
inline void SpillRemakeQuat(const float* reported, const float* own, bool ownOk, float* out)
{
    const bool upright = fabsf(reported[0]) < 1.0e-6f && fabsf(reported[1]) < 1.0e-6f && fabsf(reported[2]) < 1.0e-6f &&
                         fabsf(reported[3] - 1.0f) < 1.0e-6f;
    const float* q = upright && ownOk ? own : reported;
    for (int i = 0; i < 4; ++i) out[i] = q[i];
}

// The gunner's gun in his jeep's frame (the sender: from the jeep's joint 0 and the gun's joint 14 world rotations).
inline void GunInJeep(const float* jeepQuat, const float* gunQuat, float* local)
{
    float jq[4] = {jeepQuat[0], jeepQuat[1], jeepQuat[2], jeepQuat[3]};
    QuatNorm(jq);
    const float inv[4] = {-jq[0], -jq[1], -jq[2], jq[3]};
    QuatMul(inv, gunQuat, local);
    QuatNorm(local);
}

// Where the partner's gun is drawn on our jeep (the receiver): at our gun's spot moved by `offset` in our jeep's frame
// (x its side, y up), turned in our jeep as his is in his. Our gun stays where the game puts it.
constexpr float kSecondGunOffset[3] = {80.0f, 15.0f, 0.0f};  // cm: beside ours (the owner, 11-22: "to the side of P1")
inline void SecondGunPose(const float* jeepQuat, const float* ourGunPos, const float* partnerLocal, const float* offset,
                          float* pos, float* quat)
{
    float jq[4] = {jeepQuat[0], jeepQuat[1], jeepQuat[2], jeepQuat[3]};
    QuatNorm(jq);
    float d[3];
    QuatRotate(jq, offset, d);
    for (int i = 0; i < 3; ++i) pos[i] = ourGunPos[i] + d[i];
    QuatMul(jq, partnerLocal, quat);
    QuatNorm(quat);
}

// The jeep's joints are read before the unit loop moves it on (OnFrame): one frame late. The gun is drawn one frame's
// travel ahead (the last frame's, at most kSecondGunLeadMax: a rail that jumps is not followed by a far guess).
constexpr float kSecondGunLeadMax = 200.0f;  // cm
inline void SecondGunLead(const float* now, const float* before, float* lead)
{
    float d[3] = {now[0] - before[0], now[1] - before[1], now[2] - before[2]};
    const float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(n <= kSecondGunLeadMax)) d[0] = d[1] = d[2] = 0.0f;
    for (int i = 0; i < 3; ++i) lead[i] = d[i];
}

// What becomes of the partner's gun this frame. It is drawn while our Frank mans our jeep's gun (story bit 0x80000) and
// the partner's gunner state is fresh and from our area, outside scenes and loads. A gun the game removed (not live) is
// made again.
enum class SecondGun : uint8_t { None, Make, Keep, Remove };
struct SecondGunIn {
    bool arena;         // our story bit 0x80000 (our Frank on our jeep's gun)
    bool jeepLive;      // our uOmd0 found, move state 2
    bool partnerFresh;  // his TankGun within kSecondGunFreshMs
    bool partnerHere;   // ... from our area
    bool sceneOrLoad;   // a cutscene plays or our area unloads
    bool haveLive;      // our second gun exists and is live
};
constexpr uint32_t kSecondGunFreshMs = 500;
inline SecondGun SecondGunStep(const SecondGunIn& in)
{
    const bool want = in.arena && in.jeepLive && in.partnerFresh && in.partnerHere && !in.sceneOrLoad;
    if (want) return in.haveLive ? SecondGun::Keep : SecondGun::Make;
    return in.haveLive ? SecondGun::Remove : SecondGun::None;
}

// The arena jeep and tank under the partner's pause. The hold (PauseFrame) sets the game's freeze masks, which their
// moves never read, so the guest's battle ran on through the host's 31 s pause (11-22: its Frank was shot mid-hold
// and its soldiers came ~25 s before the host's). Their update bit (attr bit 10) is cleared while the hold is ours,
// left to our own menu while it is up (it clears and sets the bit itself), and put back once the hold ends (anyHeld:
// the hold cleared some unit's bit). `ending`: the mod stops running (a hot reload's teardown, or its own fault): the
// bits go back now whatever the pause, as nothing would give them back later.
enum class ArenaHold : uint8_t { Leave, Hold, Release };
inline ArenaHold ArenaHoldStep(bool partnerFreeze, bool ourMenu, bool anyHeld, bool ending = false)
{
    if (ending) return anyHeld ? ArenaHold::Release : ArenaHold::Leave;
    if (ourMenu) return ArenaHold::Leave;
    if (partnerFreeze) return ArenaHold::Hold;
    return anyHeld ? ArenaHold::Release : ArenaHold::Leave;
}
// What the hold stops: the jeep and tank, and in the arena every drone (uEm5a), missile (uOm233) and shell (uOmShell
// and its kinds) in flight, which read no freeze mask either (11-23: the host's drones flew on through the guest's
// pause, and a hit that landed on the held jeep lost its attacker before the hold ended: the jeep's hit step read the
// freed attacker's vtable, 0x1401B4972, and the host crashed).
enum class ArenaKind : uint8_t { None, Jeep, Tank, Drone, Missile, Shell };
// The jeep's or tank's hold waits while its hit is pending (+0xDB0): its step takes the hit this frame, its attacker
// still live. After kArenaPendingDefer frames of waiting it holds anyway (ArenaPendingKept drops what goes stale).
constexpr int kArenaPendingDefer = 8;
// Whether a unit found on a line is held this frame (its update bit cleared): live (move state 2) with its bit set; a
// drone, missile or shell only in the arena; the jeep or tank not while its hit is pending, `deferred` frames so far.
inline bool ArenaHoldTake(ArenaKind k, int moveState, bool bitSet, bool inArena, uint32_t pending, int deferred)
{
    if (k == ArenaKind::None || moveState != 2 || !bitSet) return false;
    if (k != ArenaKind::Jeep && k != ArenaKind::Tank) return inArena;
    return !pending || deferred >= kArenaPendingDefer;
}
// After the hold, a held unit still on its line gets its bit back when it is still there to run (move state 1 or 2)
// and nothing has set the bit since (our menu's close sets it on every unit of a frozen line itself).
inline bool ArenaBitBack(bool held, int moveState, bool bitSet)
{
    return held && (moveState == 1 || moveState == 2) && !bitSet;
}
// The pending hit bits (+0xDB0) a held jeep or tank keeps: those whose record its step reads is there and its attacker
// (record +0x68) still on a line. The jeep's step reads slot 0 whatever the bit (0x1401B4910) and calls the attacker's
// vtable; the tank's reads slot n for bit n, unchecked (0x1401B0CE0). slotOk bit s: slot s's record is there with a
// live attacker. Dropped bits are a hit lost; a kept stale one is a crash.
inline uint32_t ArenaPendingKept(bool jeep, uint32_t pending, uint8_t slotOk)
{
    if (jeep) return (slotOk & 1) ? pending : 0;
    return pending & slotOk;
}
// A pending hit's attacker counts as live (ArenaPendingKept's slotOk) only on a line and not in move state 4: the unit
// loop takes state 3 to 4 and a state-4 unit to unlinked and deleted, one step a pass, during its per-line scan and
// before that line's jobs run, so a state-4 attacker can be freed in the very pass that runs the held unit's step.
inline bool ArenaAttackerLive(bool onLine, int moveState) { return onLine && moveState != 4; }
// The units the hold cleared the bit of, compared only with units found on a line (a freed one is never read). 64:
// the partner's rounds here (protocol 67) add up to about 10 shells in flight to the jeep, tank, 8 drones, missiles
// and our own shells.
constexpr int kArenaHeldMax = 64;
struct ArenaHeldList {
    const void* u[kArenaHeldMax];
    int         n;
    bool Has(const void* p) const
    {
        for (int i = 0; i < n; ++i)
            if (u[i] == p) return true;
        return false;
    }
    // In the list (already or now); false: the list is full and it is not held.
    bool Add(const void* p)
    {
        if (Has(p)) return true;
        if (n == kArenaHeldMax) return false;
        u[n++] = p;
        return true;
    }
    void Clear() { n = 0; }
};

// --- the Overtime tank's rail (protocol 66, tank design steps 2-3) ---
// Each game's tank and jeep play one motion each in slot 0 (+0x108 id 0, +0x11C frame, +0x120 length 1800, +0x124
// speed): 30 frames a game second at speed 1.0. The host samples frame and speed in each unit's move just before its
// advance (0x1406B19F0) with its own clock; the guest compares its own, sampled at the same point, with the host's run
// on by the sample's age in the host's running time.
struct TankRailSample {
    float    frame, speed;
    uint16_t motion;
    uint32_t stamp;  // the sampler's clock (ms) when read; 0: none
};
constexpr float    kRailFramesPerSecond = 30.0f;  // per unit of speed
constexpr uint32_t kRailSampleFreshMs = 300;      // a sample older than this at send time is not sent

// Host: the stamp TankState carries and the jeep's lag behind it, from the stored samples (never the send time: the
// samples are a frame and up to 50 ms older than the send). valid: both samples fresh at `sendNow` and the jeep's no
// more than 255 ms before the tank's (both come from one frame: the jeep's line 3 runs before the tank's line 5).
struct TankRailStampOut {
    uint32_t time;
    uint8_t  jeepLagMs;
    bool     valid;
};
inline TankRailStampOut TankRailStamp(const TankRailSample& tank, const TankRailSample& jeep, uint32_t sendNow)
{
    TankRailStampOut o = {tank.stamp, 0, false};
    if (!tank.stamp || !jeep.stamp) return o;
    const int32_t tankAge = static_cast<int32_t>(sendNow - tank.stamp), jeepAge = static_cast<int32_t>(sendNow - jeep.stamp);
    const int32_t lag = static_cast<int32_t>(tank.stamp - jeep.stamp);
    if (tankAge < -50 || tankAge > static_cast<int32_t>(kRailSampleFreshMs) || jeepAge < -50 ||
        jeepAge > static_cast<int32_t>(kRailSampleFreshMs) || lag < 0 || lag > 255)
        return o;
    o.jeepLagMs = static_cast<uint8_t>(lag);
    o.valid = true;
    return o;
}

// Guest: whether a TankState is newer than the last one taken (time and visit of that one; `have` false: none yet). A
// later visit is taken whatever its time (a new tank); an earlier visit is dropped; in the same visit only a later time
// (by serial arithmetic: the host's clock wraps every 49 days). An equal time is the same state again.
enum class TankOrder : uint8_t { Newer, Older, OtherVisit, Resync };
inline TankOrder TankStateNewer(bool have, uint32_t lastTime, uint16_t lastVisit, uint32_t time, uint16_t visit)
{
    if (!have) return TankOrder::Newer;
    const int16_t dv = static_cast<int16_t>(static_cast<uint16_t>(visit - lastVisit));
    if (dv > 0) return TankOrder::Newer;
    if (dv < 0) return TankOrder::OtherVisit;
    return static_cast<int32_t>(time - lastTime) > 0 ? TankOrder::Newer : TankOrder::Older;
}
// The guard's state, and a state taken through it: Newer (or Resync) becomes the last one. A single time that jumped
// ahead would make every later real state older for good: after kTankResyncRun older ones in a row the next is taken
// again (Resync). A reordered state or two, or a few of a held host's repeated stamp, never come near it.
constexpr int kTankResyncRun = 20;
struct TankOrderState {
    bool     have;
    uint32_t time;
    uint16_t visit;
    uint8_t  olderRun;  // older ones in a row
};
inline TankOrder TankStateTake(TankOrderState& s, uint32_t time, uint16_t visit)
{
    TankOrder o = TankStateNewer(s.have, s.time, s.visit, time, visit);
    if (o == TankOrder::Older && ++s.olderRun >= kTankResyncRun) o = TankOrder::Resync;
    if (o == TankOrder::Newer || o == TankOrder::Resync) {
        s.have = true;
        s.time = time;
        s.visit = visit;
        s.olderRun = 0;
    }
    return o;
}

// The host's frame `host` (speed `hostSpeed`) run on by `ageS` seconds of its running time, wrapped into [0, len). NaN
// when it cannot be: a bad number, len <= 0, a speed outside (0, 8], an age over 1 s.
constexpr float kRailMaxAgeS = 1.0f;
inline float RailTarget(float host, float hostSpeed, float ageS, float len)
{
    if (!(len > 0.0f && len < 1.0e6f) || !(host >= 0.0f && host < 1.0e6f) || !(hostSpeed > 0.0f && hostSpeed <= 8.0f) ||
        !(ageS <= kRailMaxAgeS) || !(ageS > -1.0e6f))
        return NAN;
    if (ageS < 0.0f) ageS = 0.0f;  // (a clock estimate a little ahead)
    float t = fmodf(host + kRailFramesPerSecond * hostSpeed * ageS, len);
    if (t < 0.0f) t += len;
    if (!(t < len)) t = 0.0f;  // (rounding)
    return t;
}
// The target minus ours, the short way round the loop (len): positive when ours is behind. NaN as RailTarget, or ours bad.
inline float RailErr(float ours, float host, float hostSpeed, float ageS, float len)
{
    const float t = RailTarget(host, hostSpeed, ageS, len);
    if (t != t || !(ours >= 0.0f && ours < 1.0e6f)) return NAN;
    float e = t - fmodf(ours, len);
    if (e > len * 0.5f) e -= len;
    else if (e < -len * 0.5f) e += len;
    return e;
}

// Guest, before its unit's advance: the speed (and maybe the frame) that takes ours onto the host's frame run on by
// the sample's age (RailTarget). The error is counted the short way round the loop. All relative to the host's speed:
//   under 0.5 frames: the host's speed (one 30 fps frame step is about 1 frame: quantization);
//   up to 15: hostSpeed x (1 + err / 30), within hostSpeed x [0.8, 1.2] (time constant 1 / hostSpeed s);
//   up to 300: hostSpeed x 1.5 when behind, x 0.5 when ahead: speed only, the frame is never written;
//   over 300, or `forceSet` (the link back after 5 s without the host) beyond 15: the frame is set outright to the
//   target, wrapped into [0, len), at the host's speed.
// The speed stays within [0.05, 8]. steer false: nothing to steer to (bad input or a sample over 1 s old): leave it.
// Below 31 fps the game runs slower than real time (its frame time is clamped to 1/31 s): the +-20% band holds the
// error under 3 frames down to about 26 fps; down to about 21 fps the x1.5 band holds it near 15; below that it grows
// until a set (documented, not fought).
struct RailOut {
    bool  steer;
    float speed;
    bool  set;
    float frame;
    float err;
};
constexpr float kRailDeadBand = 0.5f, kRailNear = 15.0f, kRailFar = 300.0f;
inline RailOut RailSteer(float ours, float host, float hostSpeed, float ageS, float len, bool forceSet)
{
    RailOut o = {false, 0.0f, false, 0.0f, NAN};
    const float target = RailTarget(host, hostSpeed, ageS, len);
    const float err = RailErr(ours, host, hostSpeed, ageS, len);
    if (target != target || err != err) return o;
    o.steer = true;
    o.err = err;
    const float a = fabsf(err);
    float v = hostSpeed;
    if (a > kRailFar || (forceSet && a > kRailNear)) {
        o.set = true;
        o.frame = target;
    } else if (a < kRailDeadBand) {
        v = hostSpeed;
    } else if (a <= kRailNear) {
        v = fminf(hostSpeed * 1.2f, fmaxf(hostSpeed * 0.8f, hostSpeed * (1.0f + err / 30.0f)));
    } else {
        v = hostSpeed * (err > 0.0f ? 1.5f : 0.5f);
    }
    o.speed = fminf(8.0f, fmaxf(0.05f, v));
    return o;
}

// Whether the guest steers its rail now: connected, the host's state with its rail (kTankRailValid, this visit), its
// sample no more than 1 s old in the host's running time, and the fight not over (the host's tank beaten: its dead
// bit or vital 0; our 0x51D from its flags).
inline bool RailAuthority(bool connected, bool haveRail, int32_t ageMs, bool hostDead, int32_t hostVital, bool ourEnd)
{
    return connected && haveRail && ageMs <= 1000 && !hostDead && hostVital > 0 && !ourEnd;
}

// --- the Overtime tank's attacks (protocol 66, tank design step 4) ---
// The tank's move calls its attack chooser 0x1401B0AE0 right before the main gun 0x1401B1450 (only `mov rcx, rbx`
// between): the chooser counts +0x1468 / +0x146C down, draws the game's random generator and may write one start:
// main gun +0x145C = 1 if it is 0, missiles +0x1460 = 1 or drones +0x1464 = 1 (those two whatever they were). The host
// cues what its chooser started and what its main gun did; the guest's chooser runs (its counters stay live for the day
// authority goes) but its starts are put back, and the host's cues are made instead.
struct TankStarts {
    int32_t main, missiles, drones;  // +0x145C, +0x1460, +0x1464
};
constexpr uint8_t kTankPickMain = 1, kTankPickMissiles = 2, kTankPickDrones = 4;
// Host: the starts its chooser made, from the three states before and after the call. A missile or drone start is a 1
// that was not there (the chooser writes them over a busy state too: a restart counts).
inline uint8_t TankPicksFromStates(const TankStarts& before, const TankStarts& after)
{
    uint8_t p = 0;
    if (before.main == 0 && after.main == 1) p |= kTankPickMain;
    if (after.missiles == 1 && before.missiles != 1) p |= kTankPickMissiles;
    if (after.drones == 1 && before.drones != 1) p |= kTankPickDrones;
    return p;
}
// Host: the main gun's moment between two frames (its state at the chooser, before the main gun ran, then at the next
// frame's): its aim timer ran out (3 -> 4, the shell next frame) or its body hits passed 6 (3 -> 0xC, the flinch).
enum class TankMainMoment : uint8_t { None, Fire, Cancel };
inline TankMainMoment TankMainWatch(int32_t prev, int32_t cur)
{
    if (prev != 3) return TankMainMoment::None;
    return cur == 4 ? TankMainMoment::Fire : cur == 0xC ? TankMainMoment::Cancel : TankMainMoment::None;
}
// Guest: the starts its own chooser made (as picks); with authority the three states are put back as before the call.
inline uint8_t TankOwnPicks(const TankStarts& before, TankStarts& after, bool authority)
{
    const uint8_t p = static_cast<uint8_t>((before.main != after.main ? kTankPickMain : 0) |
                                           (before.missiles != after.missiles ? kTankPickMissiles : 0) |
                                           (before.drones != after.drones ? kTankPickDrones : 0));
    if (authority) after = before;
    return p;
}
// Guest: the host decides the attacks while the link is up and it was heard within 5 s of our running time (the game's
// frame time in the tank's move: a hold or a pause does not count). Only a lost link or a longer silence gives our own
// tank its own picks back (a 1 s rule let the guest's chooser start attacks after every pause).
constexpr uint32_t kTankSilenceMs = 5000;
inline bool TankAuthority(bool connected, float silenceRunningMs) { return connected && silenceRunningMs <= kTankSilenceMs; }
// Guest: whether a host TankState counts as the host being heard for TankAuthority (its silence starts afresh): only
// one with the rail, of this visit of ours. The host sends the rail only while its tank hooks run; after a fault there
// it still sends its vital, cues nothing, and its tank attacks by itself: then 5 s without the rail give ours back.
inline bool TankHostHeard(bool railValid, bool thisVisit) { return railValid && thisVisit; }

// Guest: the host's cues, admitted on the main thread (TankCueCheck), queued for the tank's move (TankCueQueue, under
// g_tankLock), and made there (TankCueApply, then TankCueFrame each frame).
enum TankDrop : uint8_t {
    kTankDropLate,         // a start or launch older than 1.5 s of the host's running time
    kTankDropOld,          // its seq not after the last one's (a duplicate, or out of order)
    kTankDropBusy,         // a main gun start that waited for our main gun 3 s (or found two waiting)
    kTankDropVisit,        // another area visit, or not in play here
    kTankDropNoUnit,       // no live arena tank here
    kTankDropNoAuthority,  // our tank's own AI decides now (the link lost, or the host silent 5 s)
    kTankDropState,        // a fire or cancel for an attack not ours to finish (not in states 1-3, another serial)
    kTankDropFull,         // the queue of 16 was full: the oldest went
    kTankDropCleared,      // cleared: the visit ended, the fight ended, the area unloads, the session ended
    kTankDropReasons
};
constexpr int32_t kTankCueLateMs = 1500;
struct TankCue {
    uint32_t seq;
    uint8_t  kind, arg, serial;
    int32_t  ageMs;  // its age in the host's running time when it came (for the log)
};
struct TankCueAdmit {
    bool     haveSeq;
    uint32_t lastSeq;
    uint16_t visit;   // the host's visit of the last admitted
    uint8_t  oldRun;  // cues dropped as old in a row
};
// A cue that came now: -1 to queue it, else the drop reason. `current`: its visit is the host's current one here and we
// are in play. Late starts and launches are dropped (a drone 4 s late, or five at once after an outage, is worse than
// none); a fire or cancel is judged by our main gun's state when it is made. A new visit starts the seq afresh, and so
// does the kTankResyncRun-th old cue in a row (a seq that jumped ahead once would drop every later cue).
inline int TankCueCheck(TankCueAdmit& a, uint32_t seq, uint16_t visit, bool current, uint8_t kind, int32_t ageMs)
{
    if (!current) return kTankDropVisit;
    if (!a.haveSeq || visit != a.visit) {
        a.haveSeq = false;
        a.visit = visit;
        a.oldRun = 0;
    }
    if (a.haveSeq && static_cast<int32_t>(seq - a.lastSeq) <= 0 && ++a.oldRun < kTankResyncRun) return kTankDropOld;
    a.oldRun = 0;
    a.haveSeq = true;
    a.lastSeq = seq;
    const bool timed = kind != 3 && kind != 4;  // (not MainFire / MainCancel)
    if (timed && ageMs > kTankCueLateMs) return kTankDropLate;
    return -1;
}
constexpr int kTankCueQueue = 16;
struct TankCueQueue {
    TankCue q[kTankCueQueue];
    int     head, count;
    // Adds a cue; false when the queue was full and its oldest went.
    bool Push(const TankCue& c)
    {
        bool kept = true;
        if (count == kTankCueQueue) {
            head = (head + 1) % kTankCueQueue;
            --count;
            kept = false;
        }
        q[(head + count) % kTankCueQueue] = c;
        ++count;
        return kept;
    }
    bool Pop(TankCue* out)
    {
        if (!count) return false;
        *out = q[head];
        head = (head + 1) % kTankCueQueue;
        --count;
        return true;
    }
    void Clear() { head = count = 0; }
};

// The tank's attack fields the cues write (the hook reads them before, writes back what changed).
struct TankAttackFields {
    int32_t main, missiles, drones;  // +0x145C, +0x1460, +0x1464
    float   timer;                   // +0x15B8: the main gun's aim timer (state 3 counts it down, < 0: state 4, the shell)
    int32_t bodyHits;                // +0x15A0: 7 or more in state 3 makes the game's own flinch (0xC, its cleanup run)
};
// What the cues started on our main gun: the attack (by the host's serial), a start waiting for our gun to be idle, a
// fire or cancel waiting for state 3. Only the tank's own move touches it.
constexpr int   kTankPendMax = 2;
constexpr float kTankPendMs = 3000.0f;
struct TankMainGuest {
    uint8_t serial;                   // the host's attack our gun runs now (0: none of the host's)
    uint8_t fireLatch, cancelLatch;   // serials of a fire / cancel waiting for state 3
    TankCue pend[kTankPendMax];       // main gun starts waiting for state 0, oldest first
    float   pendMs[kTankPendMax];     // ... running time they waited
    int     pendCount;
};
enum class TankCueOutcome : uint8_t { Applied, Latched, Pending, Launch, Dropped };
// One cue onto our tank (authority on). Launch: the caller launches a drone itself (0x1401B2C20(tank, c.arg)).
inline TankCueOutcome TankCueApply(TankMainGuest& g, TankAttackFields& f, const TankCue& c, uint8_t* why)
{
    *why = kTankDropReasons;
    switch (c.kind) {
    case 0:  // MainStart: as the chooser does, only on an idle gun; else it waits
        if (f.main == 0 && g.pendCount == 0) {
            f.main = 1;
            g.serial = c.serial;
            g.fireLatch = g.cancelLatch = 0;
            return TankCueOutcome::Applied;
        }
        if (g.pendCount < kTankPendMax) {
            g.pend[g.pendCount] = c;
            g.pendMs[g.pendCount] = 0.0f;
            ++g.pendCount;
            return TankCueOutcome::Pending;
        }
        *why = kTankDropBusy;
        return TankCueOutcome::Dropped;
    case 1:  // Missiles and DronesStart: written whatever the state, as the chooser writes them
        f.missiles = 1;
        return TankCueOutcome::Applied;
    case 2:
        f.drones = 1;
        return TankCueOutcome::Applied;
    case 5:
        return TankCueOutcome::Launch;
    case 3:
    case 4: {
        const bool fire = c.kind == 3;
        if (c.serial == g.serial && g.serial && f.main == 3) {
            if (fire) f.timer = -1.0f;  // (the shell next frame)
            else f.bodyHits = 7;        // (the game's own flinch and cleanup)
            return TankCueOutcome::Applied;
        }
        bool waiting = c.serial == g.serial && g.serial && (f.main == 1 || f.main == 2);
        for (int i = 0; i < g.pendCount; ++i) waiting = waiting || g.pend[i].serial == c.serial;
        if (waiting) {
            (fire ? g.fireLatch : g.cancelLatch) = c.serial;
            return TankCueOutcome::Latched;
        }
        *why = kTankDropState;
        return TankCueOutcome::Dropped;
    }
    default:
        *why = kTankDropState;
        return TankCueOutcome::Dropped;
    }
}
// Each frame after the cues (authority on), `ms` of running time later: a waiting start begins once our gun is idle (or
// goes after 3 s), a latched fire or cancel lands the frame our gun is in state 3 for its attack. Counts what it applied.
struct TankFrameOut {
    uint8_t started, fired, cancelled, droppedBusy;
};
inline TankFrameOut TankCueFrame(TankMainGuest& g, TankAttackFields& f, float ms)
{
    TankFrameOut o = {0, 0, 0, 0};
    for (int i = 0; i < g.pendCount; ++i) g.pendMs[i] += ms;
    while (g.pendCount && g.pendMs[0] > kTankPendMs) {  // (the oldest first; a later one waited less)
        for (int i = 1; i < g.pendCount; ++i) g.pend[i - 1] = g.pend[i], g.pendMs[i - 1] = g.pendMs[i];
        --g.pendCount;
        ++o.droppedBusy;
    }
    if (g.pendCount && f.main == 0) {
        f.main = 1;
        g.serial = g.pend[0].serial;
        if (g.fireLatch != g.serial) g.fireLatch = 0;
        if (g.cancelLatch != g.serial) g.cancelLatch = 0;
        for (int i = 1; i < g.pendCount; ++i) g.pend[i - 1] = g.pend[i], g.pendMs[i - 1] = g.pendMs[i];
        --g.pendCount;
        ++o.started;
    }
    if (f.main == 3 && g.serial) {
        if (g.cancelLatch == g.serial) {
            f.bodyHits = 7;
            g.cancelLatch = g.fireLatch = 0;
            ++o.cancelled;
        } else if (g.fireLatch == g.serial) {
            f.timer = -1.0f;
            g.fireLatch = 0;
            ++o.fired;
        }
    }
    return o;
}

// A frame's cues on our tank (the tank's move, after its chooser): each made with authority (TankCueApply), else
// dropped (kTankDropNoAuthority: our own AI decides); then the waits (TankCueFrame). The caller launches one drone per
// launchArg (0x1401B2C20(tank, arg)): one per DroneLaunch cue, none without authority.
struct TankRunOut {
    TankCueOutcome outcome[kTankCueQueue];
    uint8_t        why[kTankCueQueue];
    int32_t        stateBefore[kTankCueQueue];  // our main gun's state before each cue
    uint8_t        launchArg[kTankCueQueue];
    int            launches;
    TankFrameOut   frame;
};
// Without authority the waits go too (a start or a fire / cancel held from before would start or end an attack the host
// made long ago, once authority came back), and so does the host's attack serial: our own AI runs our gun now.
inline void TankCuesRun(TankMainGuest& g, TankAttackFields& f, const TankCue* cues, int n, bool authority, float ms,
                        TankRunOut& o)
{
    memset(&o, 0, sizeof(o));
    if (n > kTankCueQueue) n = kTankCueQueue;
    if (!authority) {
        o.frame.droppedBusy = static_cast<uint8_t>(g.pendCount);
        g.pendCount = 0;
        g.fireLatch = g.cancelLatch = 0;
        g.serial = 0;
    }
    for (int i = 0; i < n; ++i) {
        o.stateBefore[i] = f.main;
        if (!authority) {
            o.outcome[i] = TankCueOutcome::Dropped;
            o.why[i] = kTankDropNoAuthority;
            continue;
        }
        o.outcome[i] = TankCueApply(g, f, cues[i], &o.why[i]);
        if (o.outcome[i] == TankCueOutcome::Launch) o.launchArg[o.launches++] = cues[i].arg;
    }
    if (authority) o.frame = TankCueFrame(g, f, ms);
}

// |error| statistics over a stretch: a histogram of 0.25-frame bins up to 64 frames (beyond: the last bin) and the max.
struct RailStats {
    static constexpr int kBins = 257;
    uint32_t bins[kBins];
    uint32_t n;
    float    max;
    void Clear() { memset(this, 0, sizeof(*this)); }
    void Add(float err)
    {
        const float a = fabsf(err);
        if (a != a) return;
        int b = static_cast<int>(a * 4.0f);
        if (b >= kBins || b < 0) b = kBins - 1;
        ++bins[b];
        ++n;
        if (a > max) max = a;
    }
    // The upper edge of the bin the p-th fraction (0..1) of the samples lies in (at most the max); 0 with none.
    float Percentile(float p) const
    {
        if (!n) return 0.0f;
        const uint32_t want = static_cast<uint32_t>(ceilf(p * static_cast<float>(n)));
        uint32_t seen = 0;
        for (int b = 0; b < kBins - 1; ++b) {
            seen += bins[b];
            if (seen >= (want ? want : 1)) return fminf((static_cast<float>(b) + 1.0f) * 0.25f, max);
        }
        return max;
    }
};

// [Test] TANKAIM<ms>[_<target>] (drcoop.cpp TankAimStep): our jeep gun points at our tank for that long, so a driven run
// can land the gunner's hits (the bridge cannot aim it). The ms follow the name: 1 to 7 digits, cut to kTankAimMaxMs;
// then optionally `_` and one digit, the point aimed at (TankAimTarget: 0 or none the automatic choice, 1 part A, 2 part
// B, 3 the body, 4 the armour alone: a joint-1 armour capsule clear of the damaging shapes), into `target`. 0: not that
// form (no digits, anything else after them, or 0 ms).
enum class TankAimTarget : uint8_t { Auto = 0, PartA = 1, PartB = 2, Body = 3, Armour = 4 };
constexpr uint32_t kTankAimMaxMs = 60000;
inline uint32_t TankAimMs(const char* step, TankAimTarget* target = nullptr)
{
    static const char kName[] = "TANKAIM";
    if (!step) return 0;
    for (int i = 0; i < 7; ++i) {
        const char c = step[i] >= 'a' && step[i] <= 'z' ? static_cast<char>(step[i] - 'a' + 'A') : step[i];
        if (c != kName[i]) return 0;
    }
    uint32_t ms = 0;
    int digits = 0;
    const char* p = step + 7;
    for (; *p && *p != '_'; ++p, ++digits) {
        if (*p < '0' || *p > '9' || digits >= 7) return 0;
        ms = ms * 10 + static_cast<uint32_t>(*p - '0');
    }
    if (!digits || !ms) return 0;
    TankAimTarget t = TankAimTarget::Auto;
    if (*p == '_') {
        if (p[1] < '0' || p[1] > '4' || p[2]) return 0;
        t = static_cast<TankAimTarget>(p[1] - '0');
    }
    if (target) *target = t;
    return ms > kTankAimMaxMs ? kTankAimMaxMs : ms;
}

// The Overtime tank's hit shapes. Its hit step 0x1401B0CE0 places them each frame (0x140012440 per capsule, on the
// joint's matrix) from the table at 0x1411CFE00: 14 entries of 0x30 bytes, {slot u16, joint u16, radius f32, the two
// capsule ends f32x4 in that joint's frame}; the 14th is empty. A hit sets pending bit 1 << slot (the builder
// 0x1400118F0, its record +0xA8), and the step takes one record a frame: slot 2 before 1 before 0, else 3. Slot 0 is the
// body (on joint 5), 1 part A, 2 part B, 3 the armour (the hull and the turret: 10 capsules). Only slots 0-2 cost it
// vital (its `cl & 7`); a hit on the armour alone plays the hit's sound and effect and costs nothing, as in the game
// alone. (That the radius is a capsule's radius in cm is read from the call, not from the shape code.)
struct TankShape {
    uint8_t slot, joint;
    float   radius;
    float   a[3], b[3];
};
constexpr TankShape kTankShapes[] = {
    {3, 0, 94.0f, {-180.0f, 30.0f, 450.0f}, {-180.0f, 30.0f, -415.0f}},
    {3, 0, 94.0f, {180.0f, 30.0f, 450.0f}, {180.0f, 30.0f, -415.0f}},
    {3, 0, 94.0f, {-80.0f, 30.0f, 450.0f}, {-80.0f, 30.0f, -415.0f}},
    {3, 0, 94.0f, {80.0f, 30.0f, 450.0f}, {80.0f, 30.0f, -415.0f}},
    {3, 1, 62.0f, {-140.0f, 60.0f, 175.0f}, {-140.0f, 60.0f, -415.0f}},
    {3, 1, 35.0f, {140.0f, 60.0f, 175.0f}, {140.0f, 60.0f, -415.0f}},
    {3, 1, 62.0f, {-60.0f, 60.0f, 175.0f}, {-60.0f, 60.0f, -415.0f}},
    {3, 1, 35.0f, {60.0f, 60.0f, 175.0f}, {60.0f, 60.0f, -415.0f}},
    {3, 1, 51.0f, {225.0f, 65.0f, -57.0f}, {225.0f, 65.0f, -149.0f}},
    {3, 1, 51.0f, {-225.0f, 65.0f, -57.0f}, {-225.0f, 65.0f, -149.0f}},
    {0, 5, 50.0f, {0.0f, 31.0f, 12.0f}, {0.0f, 31.0f, 0.0f}},
    {1, 0, 50.0f, {190.0f, 120.0f, 600.0f}, {190.0f, 120.0f, 390.0f}},
    {2, 0, 50.0f, {-190.0f, 120.0f, 600.0f}, {-190.0f, 120.0f, 390.0f}},
};
constexpr uint8_t kTankArmourSlot = 3;
static_assert(kTankShapes[10].slot == 0 && kTankShapes[11].slot == 1 && kTankShapes[12].slot == 2,
              "TankAimPoint takes the body and the two parts by their places in kTankShapes");
// The slot the tank's hit step takes from its pending bits (+0xDB0), as 0x1401B0D05..0x1401B0D46 picks it: bit 4 (slot
// 2) before 2 (1) before 1 (0), else 3; -1 with no bit of 0xF (the step takes none).
inline int TankStepSlot(uint32_t pending)
{
    if (!(pending & 0xF)) return -1;
    return pending & 4 ? 2 : pending & 2 ? 1 : pending & 1 ? 0 : 3;
}

// A point of a joint in world space: `rows` its world matrix (x, y, z rows and the position: 16 floats, the game's
// row-vector form x*row0 + y*row1 + z*row2 + row3), `local` in its frame.
inline void TankJointPoint(const float* rows, const float* local, float* out)
{
    for (int i = 0; i < 3; ++i)
        out[i] = local[0] * rows[i] + local[1] * rows[4 + i] + local[2] * rows[8 + i] + rows[12 + i];
}
// The shortest distance between the segments p-q and r-s.
inline float SegmentDistance(const float* p, const float* q, const float* r, const float* s)
{
    float d1[3], d2[3], w[3];
    for (int i = 0; i < 3; ++i) {
        d1[i] = q[i] - p[i];
        d2[i] = s[i] - r[i];
        w[i] = p[i] - r[i];
    }
    auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
    auto clamp01 = [](float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; };
    const float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, w);
    float sc = 0.0f, tc = 0.0f;
    if (a <= 1.0e-6f && e > 1.0e-6f) {
        tc = clamp01(f / e);
    } else if (a > 1.0e-6f) {
        const float c = dot(d1, w);
        if (e <= 1.0e-6f) {
            sc = clamp01(-c / a);
        } else {
            const float b = dot(d1, d2), den = a * e - b * b;
            sc = den > 1.0e-6f ? clamp01((b * f - c * e) / den) : 0.0f;
            tc = (b * sc + f) / e;
            if (tc < 0.0f) {
                tc = 0.0f;
                sc = clamp01(-c / a);
            } else if (tc > 1.0f) {
                tc = 1.0f;
                sc = clamp01((b - c) / a);
            }
        }
    }
    float g = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float x = p[i] + d1[i] * sc - (r[i] + d2[i] * tc);
        g += x * x;
    }
    return sqrtf(g);
}
// TANKAIM's aim point on our tank. As first built it aimed at joint 0, which lies inside the armour (slot 3), and on the
// 11-23 driven test the guest's 87 shots took no hit the step counts (the host's 61 took 18, all part B): most likely
// all armour, which the research of then did not show. Now a damaging shape whose line from the gun misses the armour's
// capsules (`clear`): automatically the nearer intact part (A or B; a part at 0 vital is gone) by its front end, then the
// other, then the body; or the one `want` names (TankAimMs's target). The line is tested up to the shape's surface (its
// radius short of the point). None clear: the first candidate all the same (`clear` false).
// Armour (to see an armour hit cost nothing; joint 0 as first aimed at still hit the parts, findings 11-24 8a): the
// middle of the first armour capsule on joint 1 whose shell path, from the gun through that point and on for
// kTankShellReach (a shell may fly on through the armour), meets no shape of slots 0-2 (a part at 0 vital counted as
// there: whether its shape still takes hits is not known); `clear` then means that. Inferred, not read: that a shot is
// booked to the shapes along its path, so a path clear of slots 0-2 can set only the armour's bit.
// `joints[j]`: joint j's rows (TankJointPoint), null when not built; shapes on a missing joint are skipped. Inferred, not
// read: that +z is the tank's front (the parts sit at its +z end, beyond the hull) and the capsule test itself.
struct TankAimOut {
    float   at[3];
    uint8_t slot;   // the shape aimed at (0 body, 1 part A, 2 part B, 3 the armour)
    bool    clear;  // its line from the gun misses every armour capsule (the armour aim: every shape of slots 0-2)
    bool    ok;     // false: no joint for it (nothing to aim at)
};
// How far past the armour aim point its shell path is tested (cm): beyond every shape of kTankShapes (all within about
// 7 m of their joints).
constexpr float kTankShellReach = 3000.0f;
// Whether the line gun-to-end meets a shape: of the armour (`armour`), else of the damaging slots 0-2.
inline bool TankLineMeets(const float* gun, const float* end, bool armour, const float* const joints[6])
{
    for (const TankShape& s : kTankShapes) {
        if ((s.slot == kTankArmourSlot) != armour || s.radius <= 0.0f || s.joint > 5 || !joints[s.joint]) continue;
        float a[3], b[3];
        TankJointPoint(joints[s.joint], s.a, a);
        TankJointPoint(joints[s.joint], s.b, b);
        if (SegmentDistance(gun, end, a, b) < s.radius) return true;
    }
    return false;
}
inline bool TankLineClear(const float* gun, const float* at, float shortBy, const float* const joints[6])
{
    float d[3] = {at[0] - gun[0], at[1] - gun[1], at[2] - gun[2]};
    const float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(n > shortBy)) return false;
    const float end[3] = {at[0] - d[0] / n * shortBy, at[1] - d[1] / n * shortBy, at[2] - d[2] / n * shortBy};
    return !TankLineMeets(gun, end, true, joints);
}
inline TankAimOut TankAimPoint(const float* gun, const float* const joints[6], bool aIntact, bool bIntact,
                               TankAimTarget want)
{
    TankAimOut o = {{0.0f, 0.0f, 0.0f}, kTankArmourSlot, false, false};
    if (want == TankAimTarget::Armour) {
        if (!joints[1]) return o;
        for (const TankShape& s : kTankShapes) {
            if (s.slot != kTankArmourSlot || s.joint != 1) continue;
            const float mid[3] = {(s.a[0] + s.b[0]) / 2, (s.a[1] + s.b[1]) / 2, (s.a[2] + s.b[2]) / 2};
            float at[3], end[3];
            TankJointPoint(joints[1], mid, at);
            const float d[3] = {at[0] - gun[0], at[1] - gun[1], at[2] - gun[2]};
            const float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            for (int i = 0; i < 3; ++i) end[i] = n > 0.0f ? at[i] + d[i] / n * kTankShellReach : at[i];
            const bool clear = !TankLineMeets(gun, end, false, joints);
            if (!o.ok || clear) {
                memcpy(o.at, at, sizeof(o.at));
                o.clear = clear;
                o.ok = true;
            }
            if (clear) break;
        }
        return o;
    }
    // the candidates in order: (slot, the local point aimed at)
    const TankShape& partA = kTankShapes[11];
    const TankShape& partB = kTankShapes[12];
    const TankShape& body = kTankShapes[10];
    const float bodyMid[3] = {(body.a[0] + body.b[0]) / 2, (body.a[1] + body.b[1]) / 2, (body.a[2] + body.b[2]) / 2};
    const TankShape* order[3] = {nullptr, nullptr, nullptr};
    int n = 0;
    if (want == TankAimTarget::PartA) order[n++] = &partA;
    else if (want == TankAimTarget::PartB) order[n++] = &partB;
    else if (want == TankAimTarget::Body) order[n++] = &body;
    else {
        float pa[3], pb[3];
        const bool haveA = aIntact && joints[0], haveB = bIntact && joints[0];
        if (joints[0]) {
            TankJointPoint(joints[0], partA.a, pa);
            TankJointPoint(joints[0], partB.a, pb);
        }
        auto d2 = [gun](const float* x) {
            const float dx = x[0] - gun[0], dy = x[1] - gun[1], dz = x[2] - gun[2];
            return dx * dx + dy * dy + dz * dz;
        };
        const bool aFirst = haveA && (!haveB || d2(pa) <= d2(pb));
        if (aFirst) order[n++] = &partA;
        if (haveB) order[n++] = &partB;
        if (haveA && !aFirst) order[n++] = &partA;
        order[n++] = &body;
    }
    bool first = true;
    for (int k = 0; k < n; ++k) {
        const TankShape& s = *order[k];
        if (!joints[s.joint]) continue;
        float at[3];
        TankJointPoint(joints[s.joint], s.slot == 0 ? bodyMid : s.a, at);
        const bool clear = TankLineClear(gun, at, s.radius, joints);
        if (first || clear) {
            memcpy(o.at, at, sizeof(o.at));
            o.slot = s.slot;
            o.clear = clear;
            o.ok = true;
            first = false;
        }
        if (clear) break;
    }
    return o;
}

// The jeep gun's aim (uOmd0 +0x13E0 pitch, +0x13E4 yaw, radians) that turns its joint 14's +z axis from `gun` toward
// `target` (world, cm), for TANKAIM. The gun pose 0x1401B4D90 builds joint 14's world rotation from the two (Euler x, y
// through 0x14061C280, whose +z axis comes out as (cos p sin y, -sin p, cos p cos y): read by emulating its code). That
// the barrel is that +z axis is inferred; the tank research line logs how far the axis is off our tank. Kept within the
// game's own aim limits (0x1401B5100): pitch +-40 degrees, yaw within 60 degrees of the heading of the jeep root's -z
// axis (`rootZ`: its joint 0's z row; atan2(z.x, z.z) + pi, through 0x140018A30 and 0x14005A740). False, with both left
// as they are, for a target within 1 cm of the gun or anything not finite.
constexpr float kJeepGunPitchMax = 0.69813170f, kJeepGunYawRange = 1.04719755f;
inline bool JeepGunAim(const float* gun, const float* target, const float* rootZ, float* pitch, float* yaw)
{
    constexpr float kPi = 3.14159265f;
    const float dx = target[0] - gun[0], dy = target[1] - gun[1], dz = target[2] - gun[2];
    const float flat = sqrtf(dx * dx + dz * dz);
    const float center = atan2f(rootZ[0], rootZ[2]) + kPi;
    if (!(flat + fabsf(dy) >= 1.0f && flat + fabsf(dy) < 1.0e9f) || !(fabsf(center) < 10.0f)) return false;
    float p = atan2f(-dy, flat);
    p = p > kJeepGunPitchMax ? kJeepGunPitchMax : p < -kJeepGunPitchMax ? -kJeepGunPitchMax : p;
    float off = atan2f(dx, dz) - center;  // (-3 pi .. pi)
    while (off > kPi) off -= 2.0f * kPi;
    while (off < -kPi) off += 2.0f * kPi;
    off = off > kJeepGunYawRange ? kJeepGunYawRange : off < -kJeepGunYawRange ? -kJeepGunYawRange : off;
    *pitch = p;
    *yaw = center + off;
    return true;
}

// The angle in degrees between `axis` and the line from `from` to `to` (TANKAIM's check: the gun's +z against our tank);
// -1 when the axis has no length, the two points are under 1 cm apart, or anything is not finite.
inline float AimOffDeg(const float* axis, const float* from, const float* to)
{
    const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const float na = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    const float nd = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(na > 1.0e-3f && na < 1.0e6f) || !(nd >= 1.0f && nd < 1.0e9f)) return -1.0f;
    float c = (axis[0] * d[0] + axis[1] * d[1] + axis[2] * d[2]) / (na * nd);
    c = c > 1.0f ? 1.0f : c < -1.0f ? -1.0f : c;
    return acosf(c) * 57.2957795f;
}

// [Test] GUN2FIRE<n> (drcoop.cpp Gun2FireStep): the partner's second jeep gun fires n rounds here, a probe for the tank
// design's build A (step 6b). The rounds follow the name: 1 or 2 digits and nothing else, cut to kGun2FireMaxRounds. 0:
// not that form (no digits, anything after them, or 0 rounds).
constexpr uint32_t kGun2FireMaxRounds = 20;
inline uint32_t Gun2FireRounds(const char* step)
{
    static const char kName[] = "GUN2FIRE";
    if (!step) return 0;
    for (int i = 0; i < 8; ++i) {
        const char c = step[i] >= 'a' && step[i] <= 'z' ? static_cast<char>(step[i] - 'a' + 'A') : step[i];
        if (c != kName[i]) return 0;
    }
    uint32_t n = 0;
    int digits = 0;
    for (const char* p = step + 8; *p; ++p, ++digits) {
        if (*p < '0' || *p > '9' || digits >= 2) return 0;
        n = n * 10 + static_cast<uint32_t>(*p - '0');
    }
    if (!digits || !n) return 0;
    return n > kGun2FireMaxRounds ? kGun2FireMaxRounds : n;
}

// The jeep gun's own round spacing (its fire 0x1401B4C80): a round is due while the countdown `left` is at or below 0,
// which then gains `interval` (4.0 at 0x140FE36CC); after that the countdown loses the frame's step (0x14115D740: 1.0
// at 30 fps, 0.5 at 60) while above 0. A step that is not in (0, 10] counts as 1.0.
inline bool Gun2RoundDue(float* left, float step, float interval)
{
    if (!(step > 0.0f && step <= 10.0f)) step = 1.0f;
    if (!(*left > -1.0e6f && *left < 1.0e6f)) *left = 0.0f;  // (not finite: due now)
    const bool due = !(*left > 0.0f);
    if (due) *left += interval;
    if (*left > 0.0f) *left -= step;
    return due;
}

// Whether a holder (+0x2F88) can be set on the gun for one round, and why not. The shell's launch step (0x1401BAE30)
// reads the holder's joint 8 when its joint count +0xF4 is above 8, from its joint data +0xF8 with no null test (a
// null +0xF8 reads 0x590), and below that it reads address 0 (0x1401BAE52): either faults. The fire function's mode 2
// with bit 0x80 reads the gun's own joint 0 with no null test (0x140182A39, 0x140182B0F), so the gun needs a joint and
// its data too. A holder with +0x12E4 bit 0 counts as a player (0x14018CB80: our pad rumbles, the shots counter and
// the ammo). With no sound bank +0x1090 the fire sound's call (0x1400B5A50) gets null, a path not read: not tried.
// The item move's steps (mode +0x24 0, sub-step +0x25: run table 0x1411BFD90) that read the holder are 1 (the held
// step: its +0x1218, and the item's +0x2FA0 hand matrix, 0x140179D42), 15 and 16 (its position, 0x140179EE5,
// 0x14017AA7F); a gun in one of them, or in another mode, gets no holder (Gun2StepReadsHolder).
inline bool Gun2StepReadsHolder(uint8_t mode, uint8_t subStep)
{
    return mode != 0 || subStep == 1 || subStep == 15 || subStep == 16;
}
enum class Gun2Block : uint8_t { None, HolderGone, HolderJoints, HolderPlayer, GunJoints, GunStep, NoSoundBank, HolderSet };
struct Gun2GuardIn {
    bool     holderLive;       // the holder is our live arena jeep (move state 2), its fields readable
    uint32_t holderJoints;     // its +0xF4
    bool     holderJointData;  // its +0xF8 not null
    uint32_t holderFlags;      // its +0x12E4
    uint32_t gunJoints;        // the gun's +0xF4
    bool     gunJointData;     // the gun's +0xF8 not null
    bool     gunStepFree;      // !Gun2StepReadsHolder(the gun's +0x24, +0x25)
    bool     soundBank;        // the gun's +0x1090 not null
    bool     gunHolderFree;    // the gun's +0x2F88 is null (no holder of the game's or of an earlier round)
};
inline Gun2Block Gun2Guard(const Gun2GuardIn& in)
{
    if (!in.holderLive) return Gun2Block::HolderGone;
    if (in.holderJoints <= 8 || !in.holderJointData) return Gun2Block::HolderJoints;
    if (in.holderFlags & 1) return Gun2Block::HolderPlayer;
    if (!in.gunJoints || !in.gunJointData) return Gun2Block::GunJoints;
    if (!in.gunStepFree) return Gun2Block::GunStep;
    if (!in.soundBank) return Gun2Block::NoSoundBank;
    if (!in.gunHolderFree) return Gun2Block::HolderSet;
    return Gun2Block::None;
}
// A hold (our pause or menu, the partner's hold) in a written round's frame (stage 1: holder and fire mode 2 set) ends
// the probe and puts the gun back first: SecondGunFrame runs after it in the same frame and may delete the gun, whose
// delete path reads the holder. In stage 0 or 2 nothing of ours is on the gun, so the hold just waits.
inline bool Gun2HoldEndsRound(int stage, bool held) { return held && stage == 1; }

// --- The partner's gun fires here (protocol 67, tank design 2.2 build A; drcoop.cpp PartnerFireFrame) ---
// Each game counts its own jeep gun's shots (TankGun.shots, u16, it wraps): one each time the jeep's fire timer +0x1400,
// read once a frame before the unit loop, rises from 0 or below to above 0. The jeep's fire 0x1401B4C80 adds 4.0 to it
// only when it fires (0x1401B4D18), at most once a frame, and it fires only from 0 or below, so every shot shows as one
// rise and nothing else does.
inline bool GunShotRise(float before, float now) { return now > 0.0f && !(before > 0.0f); }

// The other game fires the second gun once for each new shot in his count, at the gun's own interval (PartnerShotDue),
// from a queue of at most kPartnerShotQueue. A count more than kPartnerShotJump on from the last one taken (states lost,
// a reconnect while his count went on) is a new base, not fired: at his 7.5 shots a second (4.0 frame steps
// apart), 4 is the most the 500 ms a state stays fresh (kSecondGunFreshMs) can hold. Shots that come while his gun does
// not fire here (PartnerFireWhy) only move the base on, so none of them is fired later in a burst. A count behind the
// base (0x8000 or more back, modulo 2^16: a state the network reordered, the session keeps the newest received) is
// ignored; kPartnerShotOlderRun of them in a row (his counter started again below the base) are a new base.
constexpr uint16_t kPartnerShotJump = 4;
constexpr uint8_t  kPartnerShotQueue = 8;
constexpr uint8_t  kPartnerShotOlderRun = 8;  // (400 ms of his 20 Hz states)
struct PartnerShots {
    uint16_t base;      // his count last taken
    bool     have;      // ... a count taken since the last reset
    uint8_t  queued;    // his shots to fire here
    uint8_t  older;     // counts behind the base in a row
    float    left;      // the countdown to the next one (PartnerShotDue)
    uint32_t newBases;  // (for the log: counts taken as a new base past the first, and shots never fired)
    uint32_t dropped;
};
// His states stopped (or the session or visit ended): the next count is a new base; the queue goes.
inline void PartnerShotsReset(PartnerShots& s)
{
    s.dropped += s.queued;
    s.queued = 0;
    s.older = 0;
    s.have = false;
}
// Takes his newest count; `fire`: his gun fires here now. Returns the shots queued by it.
inline uint32_t PartnerShotsTake(PartnerShots& s, uint16_t count, bool fire)
{
    if (!s.have) {
        s.have = true;
        s.base = count;
        s.older = 0;
        return 0;
    }
    const uint16_t d = static_cast<uint16_t>(count - s.base);
    if (d >= 0x8000) {  // (behind the base: reordered, or his counter started again)
        if (++s.older < kPartnerShotOlderRun) return 0;
        s.older = 0;
        s.base = count;
        ++s.newBases;
        return 0;
    }
    s.older = 0;
    s.base = count;
    if (!d) return 0;
    if (d > kPartnerShotJump) {  // (how many were his is not known: none counted as dropped)
        ++s.newBases;
        return 0;
    }
    if (!fire) {
        s.dropped += d;
        return 0;
    }
    const uint32_t room = static_cast<uint32_t>(kPartnerShotQueue - s.queued);
    const uint32_t add = d < room ? d : room;
    s.queued = static_cast<uint8_t>(s.queued + add);
    s.dropped += d - add;
    return add;
}
// One frame's countdown, as the jeep spaces its own shots (Gun2RoundDue): a queued shot fires while `left` is at or
// below 0, which then gains `interval` (4.0 at 0x140FE36CC); after that `left` loses the frame's step (0x14115D740)
// while above 0. True: a shot fires this frame. A step that is not in (0, 10] counts as 1.0.
inline bool PartnerShotDue(PartnerShots& s, float step, float interval)
{
    if (!(step > 0.0f && step <= 10.0f)) step = 1.0f;
    if (!(s.left > -1.0e6f && s.left < 1.0e6f)) s.left = 0.0f;  // (not finite: due now)
    const bool due = s.queued && !(s.left > 0.0f);
    if (due) {
        --s.queued;
        s.left += interval;
    }
    if (s.left > 0.0f) s.left -= step;
    return due;
}
// Why his gun does not fire here this frame (None: it does). The first that applies, in this order: the tank hooks
// went off after a fault, no partner link, no fresh state of his gun in our area (the base goes: PartnerShotsReset),
// his gun not drawn here (SecondGunLive), the fight is over (0x51D, or the host's tank beaten), our world held (our
// menu or pause, his hold: the countdown stands still with it), the [Test] GUN2FIRE probe runs on the gun.
enum class PartnerFireStop : uint8_t { None, HooksOff, NoLink, Stale, NoGun, FightOver, Held, Probe };
struct PartnerFireIn {
    bool hooksOff, connected, fresh, gunLive, fightOver, held, probe;
};
inline PartnerFireStop PartnerFireWhy(const PartnerFireIn& in)
{
    if (in.hooksOff) return PartnerFireStop::HooksOff;
    if (!in.connected) return PartnerFireStop::NoLink;
    if (!in.fresh) return PartnerFireStop::Stale;
    if (!in.gunLive) return PartnerFireStop::NoGun;
    if (in.fightOver) return PartnerFireStop::FightOver;
    if (in.held) return PartnerFireStop::Held;
    if (in.probe) return PartnerFireStop::Probe;
    return PartnerFireStop::None;
}

// --- The host's mercenaries fire on the guest's screen (protocol 68; drcoop.cpp UnitFireScan, UnitFireDue,
// UnitFireAfterUpdate) ---
// A mercenary's round is made by its rifle's item update from the fire bits its brain's weapon step (0x1402B2970) set on
// the rifle (+0x2F48) in the holder's update: 0x40 fire mode 2 (the bit reader 0x140188370 turns it into +0x307C = 2),
// with 0x800000 aim at +0x2EC0 or 0x80 aim along the rifle's joint 0. 0x20 is fire mode 1 (a player's shot).
constexpr uint32_t kFireBitHip      = 0x20;
constexpr uint32_t kFireBitMode2    = 0x40;
constexpr uint32_t kFireAimJoint0   = 0x80;
constexpr uint32_t kFireAimPoint    = 0x800000;
constexpr uint32_t kCopyFireBits    = kFireBitHip | kFireBitMode2 | kFireAimJoint0 | kFireAimPoint;
constexpr uint32_t kUnitFireSendMs  = 50;      // the host's UnitFire: at most 20 a second
constexpr uint8_t  kUnitFireRepeats = 3;       // ... a unit's entry goes in this many more sends after its last round
constexpr float    kMercShotInterval = 1.0f;   // frame steps between two of a copy's queued rounds (the weapon step fires
                                               // once its +0x1260 passes 1.0, adding the frame's step each frame)
constexpr float    kUnitFireFarCm   = 3000.0f; // an aim along the round's flight: this far out from its start
constexpr float    kUnitFireReachCm = 1.0e6f;  // net::kUnitFireReach
constexpr int      kUnitFireBox     = 16;      // net::kUnitFireMax
constexpr int      kUnitFireIds     = 256;     // net::kMaxUnitId

// Guest, right after a mercenary copy's own update (HostRunHook): the rifle's fire bits with the copy's own shot taken
// out (its brain shoots at our Frank on its own: the host's game decides its rounds), `own` set when the brain had fired.
// With `cue` (a round of the host's mercenary is due) the bits the weapon step writes for an aimed round go in instead,
// with the host's aim point at +0x2EC0. Other bits (0x100, the gun's other requests) are kept.
inline uint32_t CopyFireBits(uint32_t bits, bool cue, bool* own)
{
    *own = (bits & (kFireBitHip | kFireBitMode2)) != 0;
    bits &= ~kCopyFireBits;
    return cue ? bits | kFireBitMode2 | kFireAimPoint : bits;
}

// Host: where a mercenary's round was aimed, for the guest's copy to aim its round there, from the new shell (start
// +0x13F0, velocity +0xFA0 = 500 cm a frame step toward the aim) and the rifle's aim point +0x2EC0 (not cleared by the
// item update). The point when the round flew toward it (within about 5.7 degrees, 50 cm out or more: the 0x800000 aim);
// else a point kUnitFireFarCm along its flight (the 0x80 aim along the rifle, or a stale point). A velocity under 1 cm
// or not finite: the rifle's point if usable, else none. false: no aim within net::kUnitFireReach.
inline bool UnitFireAim(const float start[3], const float vel[3], const float gunAim[3], float out[3])
{
    auto finite = [](const float* v) {
        for (int i = 0; i < 3; ++i)
            if (!(v[i] >= -kUnitFireReachCm && v[i] <= kUnitFireReachCm)) return false;
        return true;
    };
    const bool gunOk = finite(gunAim);
    const float speed = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
    if (!finite(start) || !(speed >= 1.0f && speed < 1.0e6f)) {
        if (!gunOk) return false;
        memcpy(out, gunAim, 12);
        return true;
    }
    const float dir[3] = {vel[0] / speed, vel[1] / speed, vel[2] / speed};
    if (gunOk) {
        const float to[3] = {gunAim[0] - start[0], gunAim[1] - start[1], gunAim[2] - start[2]};
        const float len = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        if (len >= 50.0f && to[0] * dir[0] + to[1] * dir[1] + to[2] * dir[2] >= 0.995f * len) {
            memcpy(out, gunAim, 12);
            return true;
        }
    }
    for (int i = 0; i < 3; ++i) out[i] = start[i] + dir[i] * kUnitFireFarCm;
    return finite(out);
}

// Host: each synced unit's rounds so far (by unit id, its generation: a new life counts from 0) and how many more sends
// its entry goes in. Take fills one message: up to kUnitFireBox entries, from where the last full one stopped (round
// robin: more shooters than fit all get their turn), each pending entry's send count lowered.
struct UnitFireBook {
    uint16_t shots[kUnitFireIds];
    uint8_t  gen[kUnitFireIds];
    uint8_t  pending[kUnitFireIds];  // sends left
    float    aim[kUnitFireIds][3];
    uint16_t next;                   // where the next Take starts
    uint32_t waited;                 // (for the log: entries left for a later send by a full message)
    void Shot(uint16_t id, uint8_t g, const float* a)
    {
        if (id == 0 || id >= kUnitFireIds) return;
        if (gen[id] != g) {
            gen[id] = g;
            shots[id] = 0;
        }
        ++shots[id];
        memcpy(aim[id], a, sizeof(aim[id]));
        pending[id] = static_cast<uint8_t>(1 + kUnitFireRepeats);
    }
    struct Entry {
        uint16_t id, shots;
        uint8_t  gen;
        float    aim[3];
    };
    int Take(Entry* out)
    {
        int n = 0;
        uint16_t id = next ? next : 1;
        for (int k = 1; k < kUnitFireIds; ++k, id = static_cast<uint16_t>(id + 1 < kUnitFireIds ? id + 1 : 1)) {
            if (!pending[id]) continue;
            if (n == kUnitFireBox) {
                ++waited;
                continue;
            }
            out[n++] = {id, shots[id], gen[id], {aim[id][0], aim[id][1], aim[id][2]}};
            --pending[id];
            next = static_cast<uint16_t>(id + 1 < kUnitFireIds ? id + 1 : 1);
        }
        return n;
    }
    void Clear()  // (a new area visit or no partner: the counts go on, nothing more is sent for the old one)
    {
        memset(pending, 0, sizeof(pending));
    }
};

// Guest: a unit id's queue starts over for each new life of the id (its copy bound, or the generation changed): the
// first count heard is the base and fires nothing (rounds the host's unit fired before our copy was bound are not
// fired late); the rounds after it fire. What was queued for the last life goes as dropped.
inline void UnitShotsStart(PartnerShots& s)
{
    s.dropped += s.queued;
    s.queued = 0;
    s.older = 0;
    s.left = 0.0f;
    s.have = false;
}

// Guest: why a host mercenary's or convicts' jeep's rounds are not fired by its copy here (None: they are), the first
// that applies: no copy of that id bound here, the copy is of another class (`merc`: a mercenary, jeep or Carlito
// copy) or generation, not placed this frame (no fresh host pose), its gun not ready (`rifle`: a Machinegun rifle uOma8 live in a
// mercenary's hand; a jeep's turret joint and live gunner), dead (`corpse`: a mercenary's held corpse; a jeep or its
// gunner dead in the host's game), our world held (menu, pause: the queue goes, as the partner's gun does).
enum class UnitFireStop : uint8_t { None, NoCopy, NotMerc, NotPlaced, NoRifle, Dead, Held, Count };
struct UnitFireIn {
    bool bound, sameGen, merc, placed, rifle, corpse, held;
};
inline UnitFireStop UnitFireWhy(const UnitFireIn& in)
{
    if (!in.bound) return UnitFireStop::NoCopy;
    if (!in.merc || !in.sameGen) return UnitFireStop::NotMerc;
    if (!in.placed) return UnitFireStop::NotPlaced;
    if (!in.rifle) return UnitFireStop::NoRifle;
    if (in.corpse) return UnitFireStop::Dead;
    if (in.held) return UnitFireStop::Held;
    return UnitFireStop::None;
}

// Guest: a mercenary copy's frame with no Machinegun rifle in its hand counts as one "not holding the rifle" only while
// the host's unit lives: a dead one drops its rifle with its death (its corpse holds none for the rest of the visit).
inline bool CopyNoRifleCounts(bool rifle, int32_t hostVital) { return !rifle && hostVital > 0; }

// Guest: a gun copy that fires no more of the host's rounds (its queue goes): a mercenary copy once its corpse is held
// (`corpse`); a psychopath's copy (`psycho`: Carlito uEm53 and the others of drcoop.cpp kPsychoGuns; no corpse hold,
// its Think is skipped, so nothing else marks it) once the host's vital for it is 0 or less.
inline bool CopyGunDead(bool psycho, bool corpse, int32_t hostVital) { return psycho ? hostVital <= 0 : corpse; }

// --- The psychopaths' guns on the guest's screen (protocol 70 kept: the same UnitFire; drcoop.cpp UnitFireHost,
// UnitFireDue, UnitFireAfterUpdate) ---
// Each one's init (vt+0x28) puts the gun item in his hand +0x1230 (0x140075430: holder +0x2F88 = him) on the guest's
// copy too; his fire step (under Think, skipped on the copy) sets its +0x2F48 |= 0x40 | 0x800000 with his aim at
// +0x2EC0; the gun's item update 0x140178140 runs its bit reader (vt+0x1D0: 0x40 = fire mode 2) and its fire
// (vt+0x1E8), which makes `shellVtbl` shells from the holder's joint 20 (start +0x13F0 written, holder +0x13E0 = him)
// toward +0x2EC0 from the gun's joint 0 (both read with no null check: drcoop.cpp CopyRifle). The fire lowers the ammo
// +0x2E2C (0x14018CB80) only for a holder with +0x12E4 bit 1, and the update clears +0x2F48 at its end: a copy's gun
// is never empty. Read in the exe 11-25 (the Food Court Carlito 11-24):
// - uEm53 Carlito, Food Court: item 0xE1 uOm8b, fire 0x140184680, uOmShellP90.
// - uEm4f Cletus: Shotgun 0x3C uOm54 (bit reader 0x140188090, fire 0x140182D80): 9 uOmShellShotgun pellets in one
//   update, each pellet's +0x13D9 = the gun's +0x2FE4, which his fire step sets to 1 (`set2FE4`).
// - uEm45 Kent: Handgun 0x4B uOm79 (made by 0x14022C0A0 from his init 0x1402317D0; bit reader 0x140188370, fire
//   0x1401837D0), uOmShellHandgun. His fire action (0x14022DCD0) also sets the gun's +0x3726 while it runs (an item
//   slot shared by every item, 0x14017FC50, reads it): not on the copy.
// - uEm4e the Halls (three units, one gun each): Sniper Rifle 0x87 uOma9_1 (made in their init 0x14025C730; bit reader
//   0x140188400, fire 0x140186230), uOmShellSniperRifle; their fire action 0x14025AC20 sets the bits.
// - uEm4b Jo: Handgun 0x4B uOm79 as Kent's (her init 0x1402549B0; fire steps 0x140250F20, 0x140251490), so her rounds
//   come in Kent's row's scan. Her Stun Gun 0x48 (+0x15F8: every bare 0x20 / 0x40 she sets is on it) makes no shell and
//   is not carried.
// - uEm54 Carlito, Entrance Plaza: Antimaterial Rifle 0xBA uOma5 (his init 0x140271200; bit reader 0x140188370, fire
//   0x140184E40), uOmShellBulletGun (type 0xD: the shell type table 0x1411D1D40 gives it the sniper round's flags, no
//   blast of its own, so its hits are the shell's); his fire steps 0x14026EE90 / 0x14026EF50 also set +0x2FE4 = 1. His
//   grenades (+0x1618) are UnitThrow's.
// Players, police, survivors and other psychopaths hold the same guns: only a holder of exactly a row's class books.
struct PsychoGun {
    uintptr_t   dti, gunVtbl, shellVtbl;
    const char* name;
    bool        pellets;  // a shot is several shells of one update (ShotGroups)
    bool        set2FE4;  // the fire step sets the gun's +0x2FE4 = 1
};
constexpr PsychoGun kPsychoGuns[] = {
    {0x141952EC0, 0x140CADF88, 0x140CE4698, "uEm53", false, false},
    {0x141952DC8, 0x140CA7C08, 0x140CE3978, "uEm4f", true, true},
    {0x141952820, 0x140CA7958, 0x140CE33D8, "uEm45", false, false},
    {0x141952D20, 0x140CAE238, 0x140CE3B58, "uEm4e", false, false},
    {0x141952BF8, 0x140CA7958, 0x140CE33D8, "uEm4b", false, false},
    {0x141952F80, 0x140CAE4E8, 0x140CE44B8, "uEm54", false, true},
};
constexpr int kPsychoGunCount = static_cast<int>(sizeof(kPsychoGuns) / sizeof(kPsychoGuns[0]));
// 1 + the row of class `dti` (an exe address: the runtime one minus the module's shift), or 0.
inline uint8_t PsychoGunRow(uintptr_t dti)
{
    for (int i = 0; i < kPsychoGunCount; ++i)
        if (kPsychoGuns[i].dti == dti) return static_cast<uint8_t>(i + 1);
    return 0;
}
// Row r's set scans its shell class: the first row with that shell (the handgun's is shared).
inline bool PsychoScansShell(int r)
{
    for (int k = 0; k < r; ++k)
        if (kPsychoGuns[k].shellVtbl == kPsychoGuns[r].shellVtbl) return false;
    return true;
}
// Host: a shell of scanned row r's class books for its holder's row (1 + row, 0: not a psychopath) only when that
// row's gun makes this shell class.
inline bool PsychoShellBooks(uint8_t holderRow, int r)
{
    return holderRow && holderRow <= kPsychoGunCount && kPsychoGuns[holderRow - 1].shellVtbl == kPsychoGuns[r].shellVtbl;
}

// Host: one scan's new shells of one shell class, grouped by holder in scan order: `first` gets each holder's first
// index, `shots` its shots. A shotgun's fire (0x140182D80, mode 2) makes all of a shot's pellets in one item update and
// the scan covers one unit loop, so a holder's pellets in one scan are one shot (`pellets`); any other gun's shells are
// one shot each. Returns the groups (at most n).
inline int ShotGroups(const void* const* holders, int n, bool pellets, int* first, uint16_t* shots)
{
    int groups = 0;
    for (int i = 0; i < n; ++i) {
        int g = 0;
        while (g < groups && holders[first[g]] != holders[i]) ++g;
        if (g == groups) {
            first[groups] = i;
            shots[groups++] = 1;
        } else if (!pellets) {
            ++shots[g];
        }
    }
    return groups;
}

// The log's per-class counts: "uEm53 3, uEm4f 0" for each of the k classes in order. false: it did not fit in `size`
// (out ends where it stopped).
inline bool ClassCounts(char* out, size_t size, const char* const* names, const uint32_t* counts, int k)
{
    if (!size) return false;
    out[0] = 0;
    size_t len = 0;
    for (int i = 0; i < k; ++i) {
        const int w = snprintf(out + len, size - len, "%s%s %u", i ? ", " : "", names[i], counts[i]);
        if (w < 0 || static_cast<size_t>(w) >= size - len) {
            out[len] = 0;
            return false;
        }
        len += static_cast<size_t>(w);
    }
    return true;
}

// --- The host's Carlitos' grenades on the guest's screen (protocol 70: UnitThrow; drcoop.cpp UnitThrowHost,
// UnitThrowGuest) ---
// The grenade is item 0x1D (uOm23, vtable 0x140CB2828), its holder +0x2F88 the thrower. uEm53's grenade step
// 0x140266C50 makes it through 0x14026C1B0 into his hand slot +0x17F0; 0x14026D7C0 lets it go (0x140075100) and clears
// the slot (uEm54: 0x140270FE0 / 0x140271150 with +0x1618; uEm55: 0x140273B30 / 0x140273C50 with +0x13E8, the same
// way: drcoop.cpp kGrenadeSlot). Its held step's vt+0x1D8 0x140071720 sets the fuse +0x3380 for a uEm53, uEm54 or uEm55 holder (90 frame
// steps for uEm53) and the item update's vt+0x1E8 0x14006E2C0 counts it down; at 0 it blows: the holder cleared, effect
// 0xE at +0x40, attack shape +0x2F58 = 0x10 (the blast's hits), sound 6 from the grenade's own bank +0x1090, +0x3731 =
// 1. With +0x3731 set the state step (vt+0x298 0x140178020) takes its end path, so the scan before the next unit loop
// sees the blown grenade (once).
constexpr int   kGrenadeBlastFx   = 0xE;   // the blast's effect: 0x1400A1FA0(mgr, 0xE, 0, 0, &pos, 0, 0, 10, 0, -1, -1)
constexpr int   kThrowWatch       = 8;     // grenades (and dynamite) the host follows at once
constexpr float kThrowFuseNearEnd = 3.0f;  // frame steps: a grenade that leaves the line unseen this near its end blew
// The cultists' dynamite (drcoop.cpp DynamiteHost): its blast's effect (0x14006EEE1: 0x1400A1FA0(mgr, 7, item, ...)),
// played here at the host's place as the grenade's is. Each look at a followed one: blown (+0x3731) is its blast; its
// fuse moving down is a lit one; gone from line 9 lit and within kThrowFuseNearEnd of its end also blew (it can go in
// the pass after its blast); gone otherwise (put away, a load) is forgotten.
constexpr int kDynamiteBlastFx = 7;
enum class DynamiteSays { Follow, Blast, Forget };
inline DynamiteSays DynamiteLook(bool seen, bool blown, float fuse, float* lastFuse, bool* lit)
{
    if (seen && blown) return DynamiteSays::Blast;
    if (seen) {
        if (fuse < *lastFuse) *lit = true;
        *lastFuse = fuse;
        return DynamiteSays::Follow;
    }
    return *lit && *lastFuse <= kThrowFuseNearEnd ? DynamiteSays::Blast : DynamiteSays::Forget;
}

// Host: one followed grenade's phase, what one scan's look at it reports (kThrowSays* bits) and the look.
enum : uint8_t { kThrowHeld = 0, kThrowFlying = 1, kThrowDone = 2 };
constexpr uint8_t kThrowSaysRelease = 1, kThrowSaysBlast = 2, kThrowSaysGone = 4, kThrowSaysLost = 8;
struct ThrowLook {
    bool  seen;       // still that grenade: on line 9, a uOm23, its holder the thrower or null (the state step clears
                      // it when the holder is in neither move state 1 nor 2: 0x140178053)
    bool  slotKnown;  // the thrower's hand slot is known (uEm53 +0x17F0) and he is still that synced unit
    bool  inHand;     // ... and the slot holds this grenade
    bool  blasted;    // +0x3731 set
    float fuse;       // +0x3380 (frame steps)
};
// Each scan: a grenade seen blown reports its blast (Done). Held, out of a known hand slot: its release (Flying); with
// no known slot (the thrower no longer that synced unit) it stays Held to its blast, no release reported. Done and
// seen with no blast flag: another grenade now at that address (Gone: found again as a new one). Not seen before Done: Gone, its blast reported at its
// last look when its last fuse was within kThrowFuseNearEnd of the end, else Lost (no blast shown). `lastFuse` keeps
// the last seen fuse above 0 (start it as NaN; NaN or past the bound: never "near").
inline uint8_t ThrowStep(uint8_t& phase, float& lastFuse, const ThrowLook& l)
{
    if (!l.seen) {
        if (phase == kThrowDone) return kThrowSaysGone;
        phase = kThrowDone;
        const bool nearEnd = lastFuse > -1.0e6f && lastFuse <= kThrowFuseNearEnd;  // (false for NaN)
        return static_cast<uint8_t>(kThrowSaysGone | (nearEnd ? kThrowSaysBlast : kThrowSaysLost));
    }
    if (phase == kThrowDone) return l.blasted ? 0 : kThrowSaysGone;
    if (l.fuse > 0.0f) lastFuse = l.fuse;  // (a held fuse read as 0 never makes a vanished grenade "near its end")
    if (l.blasted) {
        phase = kThrowDone;
        return kThrowSaysBlast;
    }
    if (phase == kThrowHeld && l.slotKnown && !l.inHand) {
        phase = kThrowFlying;
        return kThrowSaysRelease;
    }
    return 0;
}

// Host: the grenade watch runs only with an area set up and not unloading. Between an area's unload and the next one's
// setup the visit has already moved on while line 9 can still hold the old area's grenades: a watch wiped by the
// unload would find one in flight again and report its release a second time.
inline bool ThrowWatchActive(bool unloading, bool areaPresent) { return !unloading && areaPresent; }

// --- Larry's carcass (queue item 51: "P2 didn't see The Butcher boss pick up the pig carcass and throw it") ---
// Larry (uEm49) finds the nearest hanging carcass (uOm40, a world object: 0x140249220 keeps it at +0x1588), takes it on
// his joint 0x14 (0x140249340: +0x1590 = it, then the attach 0x1401A4860: its +0x28 parent, +0x30 joint, +0x40 the
// offset; refused while it has a parent or its +0x13D0 is set) and lets it go through 0x1401A4770 (its +0x13D0 = 1: it
// is never taken again): thrown at his Frank (0x140248CD2: direction his joint 6 minus the carcass, speed 0.5, then its
// +0x13DC = 1, which keeps its attack shapes, hit slot 1, on while it moves fast: 0x1401A44CC) or dropped (0x140248D00
// and his death's 0x140248F1E: direction (0, 1, 0), +0x13DC = 0). All of it runs in his Think, which a guest's copy
// skips, so the guest saw none of it. The host reports the attach (`key`: where the carcass hung), the release (the
// throw's own arguments) and where it came to rest (UnitThrow kThrowCarcass). The guest's copy takes the carcass that
// hangs at the key by the game's attach step, throws it with the host's arguments, its +0x13DC cleared (its attack
// shapes off: the host's hit, relayed as PartnerHit, decides), and puts it where the host's came to rest.
constexpr float    kCarcassKeyCm = 150.0f;    // the guest's carcass within this of where the host's hung
constexpr float    kCarcassStillCm = 1.0f;    // at rest: moved under this a frame ...
constexpr uint32_t kCarcassStillMs = 300;     // ... for this long
constexpr uint32_t kCarcassRestMaxMs = 10000; // or this long after its release (a carcass that never settles)
constexpr uint32_t kCarcassPlaceMs = 3000;    // guest: the host's rest is applied when ours rests, or this long after
inline bool CarcassRests(uint32_t sinceReleaseMs, uint32_t stillMs)
{
    return stillMs >= kCarcassStillMs || sinceReleaseMs >= kCarcassRestMaxMs;
}
// Guest: one of our carcasses can be the host's: hanging free (no parent), never let go (+0x13D0 0), near the key.
inline bool CarcassKeyFits(float dist2, bool parented, bool thrown)
{
    return !parented && !thrown && dist2 <= kCarcassKeyCm * kCarcassKeyCm;
}
// Host: the attach's key (review v013h finding 9). Where it hung: `seen`, its +0x40 while his found carcass hung free
// (null: found and taken in one frame, so never seen as his); else `lastFrame`, where it hung free the frame before
// (the host's table of hanging carcasses, null if not in it). After the attach its +0x40 is the offset from Larry's
// joint (0x1401A4860: (88, 178, 4) cm), and its world place +0xE0 (0x14063EE10 builds +0xB0-+0xE0 from the parent's
// matrix) is in his hand once its update ran after his, near 2 m off: never a key. Neither (a Larry first listed
// carrying one): null, none is sent (the guest might take a neighbor).
inline const float* CarcassAttachKey(const float* seen, const float* lastFrame) { return seen ? seen : lastFrame; }
inline bool CarcassPlaceNow(uint32_t oursStillMs, uint32_t waitedMs)
{
    return oursStillMs >= kCarcassStillMs || waitedMs >= kCarcassPlaceMs;
}
// One frame's still time: grows while it moved under kCarcassStillCm since the last frame, else starts over. Only
// frames the world stepped count (`stepped`: not frozen by a photo or a pause, sMain+0x203B8), at most 100 ms each: a
// carcass in mid-air through a freeze is not at rest (review).
inline uint32_t CarcassFrameMs(bool stepped, uint32_t frameMs)
{
    return !stepped ? 0 : frameMs < 100 ? frameMs : 100;
}
inline uint32_t CarcassStillStep(uint32_t stillMs, float movedCm, bool stepped, uint32_t frameMs)
{
    if (!stepped) return stillMs;
    return movedCm < kCarcassStillCm ? stillMs + CarcassFrameMs(true, frameMs) : 0;
}

// Guest: why a host throw event is not shown here (None: it is): of another visit than the host's one current here,
// the host's last state in another area than ours (we left: its place is not in our world), our area loading.
enum class ThrowShowStop : uint8_t { None, OtherVisit, OtherArea, Loading, Count };
inline ThrowShowStop ThrowShowWhy(bool sameVisit, bool hostHere, bool loading)
{
    if (!sameVisit) return ThrowShowStop::OtherVisit;
    if (!hostHere) return ThrowShowStop::OtherArea;
    if (loading) return ThrowShowStop::Loading;
    return ThrowShowStop::None;
}

// A release's launch on the wire (UnitThrow vel). The game's flight start 0x1401801B0 hands the body start 0x140180930
// the item's +0xFA0 and +0x2F60; the body start uses only +0xFA0's direction (its speed is the item's own, body table
// 0x141217360 +0x54, times 100 or 25 by +0x2F6C bit 0x40, times +0x2F60; the flight's step 0 0x140179720 first
// multiplies +0x2F60 by the power +0x2F64). So the host sends the unit direction of +0xFA0 times +0x2F60 * +0x2F64
// (ThrowLaunchPack; false and 0 for a zero, NaN or huge direction or a scale outside (0, kThrowMaxScale]), and the
// guest takes them apart again (ThrowLaunchUnpack: the direction with w = 0, the scale; false: no flight shown).
constexpr float kThrowMaxScale = 1000.0f;
inline bool ThrowLaunchPack(const float fa0[3], float scale, float out[3])
{
    const float l2 = fa0[0] * fa0[0] + fa0[1] * fa0[1] + fa0[2] * fa0[2];
    const bool ok = l2 > 1.0e-12f && l2 < 1.0e30f && scale > 0.0f && scale <= kThrowMaxScale;  // (false for NaN)
    const float k = ok ? scale / sqrtf(l2) : 0.0f;
    for (int i = 0; i < 3; ++i) out[i] = ok ? fa0[i] * k : 0.0f;
    return ok;
}
inline bool ThrowLaunchUnpack(const float vel[3], float dir[4], float* scale)
{
    const float l2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
    const float l = sqrtf(l2);
    const bool ok = l2 > 1.0e-12f && l <= kThrowMaxScale * 1.001f;  // (false for NaN)
    for (int i = 0; i < 3; ++i) dir[i] = ok ? vel[i] / l : 0.0f;
    dir[3] = 0.0f;
    *scale = ok ? l : 0.0f;
    return ok;
}
// Guest: a release whose launch is exactly 0 is a grenade let go with no throw (the 11-25 test's three: +0x2F60 0 at
// the release, the blast 9-15 cm from the hand and about 140 cm lower): its show grenade is made with no launch and
// falls from the hand. A launch the host refused (NaN, out of range) also arrives as 0 and shows the same way.
inline bool ThrowReleaseDrops(const float vel[3]) { return vel[0] == 0.0f && vel[1] == 0.0f && vel[2] == 0.0f; }
// Guest: how a release's show grenade starts (MakeShowGrenade calls only this): Flight with the unpacked direction and
// scale, Drop with both 0 (it falls from the hand), None for any other refused launch (no show grenade).
enum class ThrowShowStart : uint8_t { None, Flight, Drop };
inline ThrowShowStart ThrowShowLaunch(const float vel[3], float dir[4], float* scale)
{
    if (ThrowLaunchUnpack(vel, dir, scale)) return ThrowShowStart::Flight;  // (else dir and scale are 0)
    return ThrowReleaseDrops(vel) ? ThrowShowStart::Drop : ThrowShowStart::None;
}

// Host: a grenade's phase when the watch first finds it. Its maker writes the uEm53's hand slot in the same call that
// creates it and sets its holder (0x14026C1B0 after 0x140075470), so one found out of a known slot was already let go
// (a watch wiped inside the visit, finding it in flight again): Flying, so its release is never reported twice.
inline uint8_t ThrowFirstPhase(bool slotKnown, bool inHand) { return slotKnown && !inHand ? kThrowFlying : kThrowHeld; }

// Guest: a show grenade (the host's grenade's flight drawn by a real uOm23 here) is removed at the host's blast report
// or, failing that, kThrowShowLateMs after its fuse would have run out (kThrowStepsPerSec frame steps a second; a fuse
// outside (0, net kThrowMaxFuse] counts as kThrowShowFallbackSteps: only the fallback, so erring long).
constexpr float    kThrowStepsPerSec = 30.0f;
constexpr float    kThrowShowFallbackSteps = 600.0f;
constexpr uint32_t kThrowShowLateMs = 1000;
inline uint32_t ThrowShowMs(float fuse)
{
    const float steps = fuse > 0.0f && fuse <= kThrowShowFallbackSteps ? fuse : kThrowShowFallbackSteps;
    return static_cast<uint32_t>(steps * 1000.0f / kThrowStepsPerSec) + kThrowShowLateMs;
}
// Guest: a kept show grenade is still the object it was made as: on the object line, a grenade by its class, with no
// holder (+0x2F88: the item create leaves it null and nothing takes a show grenade; a grenade made at a freed one's
// address by a Frank or a Carlito has its holder from its making on), and made in this area visit. After an area change
// or such a reuse another object can sit at its address: such an entry is forgotten, never written to or removed.
// The "no holder" part of it: a holder counts against an entry only once the mod has held its fuse (fuseHeld). Before
// that the fuse is still the grenade's own (about 149 steps), and an entry forgotten then would leave a live grenade
// whose hits are no longer dropped; later a forgotten one stays a dud.
inline bool ShowGrenadeUnheld(bool fuseHeld, bool hasHolder) { return !fuseHeld || !hasHolder; }
inline bool ShowGrenadeCurrent(bool onLine, bool grenadeClass, bool unheld, uint16_t madeVisit, uint16_t visit,
                               uint16_t madeArea, uint16_t area)
{
    return onLine && grenadeClass && unheld && madeVisit == visit && madeArea == area;
}

// Guest: at most kThrowShowPerFrame host throw events are shown a frame; the rest stay in the session's queue for the
// next frame (none dropped: a full queue holds the reliable channel).
constexpr int kThrowShowPerFrame = 4;
inline bool ThrowTakeMore(int shownThisFrame) { return shownThisFrame < kThrowShowPerFrame; }

// --- Adam's balloon on the guest's copy (no wire change: the copy's synced rno and motion; drcoop.cpp BalloonFrame) ---
// uEm48's mode 1 action 6 (0x140240630, a Think handler: skipped for the guest's copies) blows a balloon from its
// motion's event bits (+0x1F0): bit 10 makes it (0x14023FAE0: item 0x83, class vtable 0x140CB3858, model om00fb, into
// +0x1580 with Adam as its holder +0x2F88, a random colour +0x1264 of 1, 2 or 4), bit 13 starts the blowing (the item's
// +0x138C = 0x13, the rate 0.015), each call grows it (scale +0x15B8 += rate x the frame step while below 2.5: the item's
// +0x60..+0x68 and its hold offset +0xFC8 = 10 x scale + 35) and bit 11 lets it go (0x140243CE0: +0x2F48 0x4000, thrown
// from his facing; +0x1580 cleared). Entering the action sets the scale to 1 and the rate to 0. It bursts in the item's
// break (vt+0x250 0x140070D10: effect 0x2F, sound 0x1C, attack shape 0x10), which the host tells as an ItemBreak (protocol
// 51); a hit on Adam drops a held balloon (vt+0x1E0 0x140243E10 calls the let-go 0x14023FE70 first). The guest's copy
// plays the host's rno and motion, so the same bits come from its own motion: the guest runs those steps itself.
constexpr uint32_t kBalloonMakeBit = 1u << 10, kBalloonLetGoBit = 1u << 11, kBalloonBlowBit = 1u << 13;
constexpr uint8_t  kBalloonMode = 1, kBalloonAction = 6;
constexpr float    kBalloonStartScale = 1.0f;
constexpr float    kBalloonMaxScale = 2.5f;     // 0x140C64FB4
constexpr float    kBalloonRate = 0.015f;       // 0x3C75C28F at 0x14024080B
constexpr float    kBalloonHoldPerScale = 10.0f, kBalloonHoldBase = 35.0f;  // 0x140C64FD8, 0x140CDF718
// How the host's Adam left the blow with the balloon still in his hand (BalloonLeftHow). His hit handler (vt+0x1E0
// 0x140243E10) lets it go first (0x14023FE70) and then sets mode 2 action 0, 2 or 5 (his death), mode 2 action 1 for a
// hit by an item 0x83 (his own balloon burst on him), mode 1 action 9 (a guard) or mode 0 action 8; the action's own end
// (bit 11 threw it before) goes to the next pick (0x1402447A0: mode 0 or 1, never 2, mode 1 action 9 among them); his
// check 0x140240240 breaks off any action for mode 0 action 9 or mode 2 action 4 with no let-go (his balloon stays in his
// hand and the next blow's maker takes it again). The snapshot has his rno and vital, nothing of the balloon.
enum : uint8_t {
    kLeftHit = 0,  // hit or dead: the hit's let-go drops it at his hand
    kLeftBurst,    // hit by a balloon: ours bursts in his hand (a held balloon's burst is never told: not loose)
    kLeftEnded,    // the blow ran to its end: his balloon was thrown at bit 11, ours is thrown now
    kLeftKept,     // broken off with no let-go: ours stays in his hand
};
inline uint8_t BalloonLeftHow(uint8_t mode, uint8_t action, bool hurt)
{
    if (mode == 2 && action == 1) return kLeftBurst;
    if (hurt || (mode == 2 && action != 4)) return kLeftHit;
    if ((mode == 2 && action == 4) || (mode == 0 && action == 9)) return kLeftKept;
    return kLeftEnded;
}
// Each look while a balloon stays in his hand outside the blow: at leaving the blow (`leftNow`) as BalloonLeftHow says;
// after a break-off only a hit changes it (no later state of his throws it: only bit 11 of a blow does).
inline uint8_t BalloonLeftNow(uint8_t was, bool leftNow, uint8_t mode, uint8_t action, bool hurt)
{
    const uint8_t now = BalloonLeftHow(mode, action, hurt);
    if (leftNow) return now;
    return was == kLeftKept && (now == kLeftHit || now == kLeftBurst) ? now : was;
}
// The host's blow started again in the same rno (a blow that follows another: the handler's step 0 runs and moves on
// within one call): a fresh state of the blow's motion, newer than the last one taken, whose frame came back below it.
// Its motion never comes round inside one blow: the motion runner 0x14010A9D0 ends the action at the motion's end flag
// (+0x10C bit 0), and the next pick's step 0 sets the motion again (0x14010AC60), so the first blow ran past bit 11.
struct BalloonHostBlow {
    bool     have;
    uint16_t motion;
    uint32_t t;
    float    frame;
};
inline bool BalloonHostRestart(BalloonHostBlow& w, uint32_t t, uint16_t motion, float frame)
{
    if (w.have && static_cast<int32_t>(t - w.t) <= 0) return false;  // (not newer: the render time stepped back)
    const bool again = w.have && motion == w.motion && frame < w.frame - 0.5f;
    w = {true, motion, t, frame};
    return again;
}
// One frame's look at a copy of Adam (before the unit loop: its motion bits are its last update's). The fields after
// newMotion came with the 12-02 review; each one's zero is the behavior before it.
struct BalloonLook {
    bool     blowing;  // its rno (the host's) is mode 1 action 6
    bool     entered;  // ... and was not last frame
    uint32_t bits;     // its +0x1F0
    bool     holding;  // its +0x1580 is the balloon made here
    bool     slotFree; // its +0x1580 is null
    bool     made;     // a balloon was made here in this blow
    bool     newMotion;  // its layer-0 motion is not the one of the last look (DriveUnits set the host's new one)
    bool     stale;    // no update of the copy ran since the bits were last used, or none runs this frame (our world
                       // is frozen: a photo, a pause): none count, as the handler takes each update's bits once
    bool     frozen;   // its update does not run this frame: no growth
    bool     sameBlow; // the host's blow has not started again since our make: no re-arm (a frame set here can replay
                       // bit 10 inside one blow)
    bool     restarted;  // ... it started again at this look (BalloonHostRestart): his balloon was thrown at its end
    bool     noJoints; // the balloon in hand has had no update yet: no joints (+0xF4 / +0xF8), which the let-go reads
    uint8_t  due;      // the kBalloonLetGo or kBalloonDrop a kBalloonLater result left waiting
    uint8_t  left;     // how the host's Adam left the blow (BalloonLeftNow)
};
enum : uint8_t {
    kBalloonReset = 1,   // scale 1, rate 0 (the action's step 0)
    kBalloonMake = 2,    // the game's maker on the copy (from scale 1, rate 0: step 0 comes first in every blow)
    kBalloonGrow = 4,    // grow and place it (BalloonGrow)
    kBalloonBlow = 8,    // start the blowing
    kBalloonLetGo = 16,  // the game's let-go on the copy
    kBalloonDrop = 32,   // the host's Adam left the blow with it in his hand by a hit (kLeftHit, kLeftBurst): the game's
                         // hit let-go on the copy (kLeftBurst: ours bursts there instead)
    kBalloonRearm = 64,  // bit 10 seen clear with no balloon in hand: the next bit 10 makes one again
    kBalloonLater = 128, // the LetGo or Drop of this result waits: the balloon has no joints yet (made at this look or not
                         // yet updated); the caller keeps it in `due` for the next look
};
// In the handler's order: make, grow, blow, let go. One balloon a blow: frames the copy's motion skips may show bits 10
// and 11 together, never a second make before bit 10 is seen clear after the host's blow started again (the rno stays
// for a blow that follows another). A look right after a motion change has the old motion's bits (the copy's update has
// not run the new one): none count. A copy no longer blowing that still holds the balloon goes as BalloonLeftNow says.
// The let-go reads the balloon's joint 0, made at its first update (vt+0x28 0x14017F860 builds the model from the path the
// constructor 0x14006D710 left at +0x2FB8; its own 0x14014D1A0 call passes no path): never in the look that made it.
inline uint8_t BalloonStep(const BalloonLook& l)
{
    uint8_t a = l.entered ? kBalloonReset : 0;
    uint8_t go = l.due;
    if (!l.blowing) {
        if (!l.holding) return a;
        if (!go) go = l.left == kLeftEnded ? kBalloonLetGo : l.left == kLeftKept ? 0 : kBalloonDrop;
        if (go) a = static_cast<uint8_t>(a | go | (l.noJoints ? kBalloonLater : 0));
        return a;
    }
    const uint32_t bits = l.newMotion || l.stale ? 0 : l.bits;
    const bool make = (bits & kBalloonMakeBit) && l.slotFree && !l.made;
    if (make) a |= kBalloonMake;
    if (!make && !l.holding) {
        if (l.made && !l.sameBlow && !(bits & kBalloonMakeBit)) a |= kBalloonRearm;
        return a;
    }
    if (!l.frozen) a |= kBalloonGrow;
    if (bits & kBalloonBlowBit) a |= kBalloonBlow;
    if ((bits & kBalloonLetGoBit) || (l.restarted && l.holding)) go = kBalloonLetGo;  // (a throw before a waiting drop)
    if (go) a = static_cast<uint8_t>(a | go | (make || l.noJoints ? kBalloonLater : 0));
    return a;
}
// The caller's bookkeeping of a BalloonStep result, after its make: a kBalloonLater's LetGo or Drop waits in `due` (only
// with a balloon in hand: a make that failed leaves none to throw the next one), the rest runs now; a LetGo or Drop that
// runs now ends the wait.
struct BalloonAfter {
    uint8_t act, due;
};
inline BalloonAfter BalloonDue(uint8_t act, uint8_t due, bool haveItem)
{
    constexpr uint8_t go = kBalloonLetGo | kBalloonDrop;
    if (act & kBalloonLater)
        return {static_cast<uint8_t>(act & ~(go | kBalloonLater)), static_cast<uint8_t>(haveItem ? act & go : 0)};
    return {act, static_cast<uint8_t>(haveItem && !(act & go) ? due : 0)};
}
// A grow step as the handler's (0x140240743-0x1402407C1): only below the top and with a rate; the step may pass the top.
inline bool BalloonGrow(float& scale, float rate, float step)
{
    if (!(scale < kBalloonMaxScale) || !(rate > 0.0f)) return false;
    scale += rate * step;
    return true;
}
inline float BalloonHold(float scale) { return scale * kBalloonHoldPerScale + kBalloonHoldBase; }
// Guest: a balloon made here (held or let go) deals and takes no hit (the host's game decides both), and is kept for
// that until it leaves the object line, the area visit changes, or kBalloonKeepMs after its let-go. Its flight (item
// mode 0 action 0xB, 0x140178290, started by the let-go's throw 0x140071660 / 0x140071910) has no end: a third of a
// second straight out from his facing, then it turns (+0x3010 toward pi/2) and flies on at 50 cm a 30 Hz frame; only a
// hit bursts it (attack shape 0x91). Its twin on the host bursts as it reaches a Frank (12-01: within 13 ms of its hit),
// so the host's report comes within about a second; one thrown here that no report or burst of its own ended in 10 s
// is far off: it is removed (BalloonFateNow). One dropped by a hit lies or falls as any item: only forgotten.
constexpr uint32_t kBalloonKeepMs = 10000;
inline bool BalloonKept(bool onLine, bool sameVisit, bool letGo, uint32_t sinceLetGoMs)
{
    return onLine && sameVisit && (!letGo || sinceLetGoMs < kBalloonKeepMs);
}
enum class BalloonFate : uint8_t { Keep, Forget, Kill };
// `done`: it burst (by its own break here or a report's break order; an order that never took leaves it flying, and it
// is removed); `inHand`: a unit holds it again (a copy no longer driven: its own code owns it).
inline BalloonFate BalloonFateNow(bool onLine, bool sameVisit, bool letGo, uint32_t sinceLetGoMs, bool thrown, bool done,
                                  bool inHand)
{
    if (BalloonKept(onLine, sameVisit, letGo, sinceLetGoMs)) return BalloonFate::Keep;
    if (!onLine || !sameVisit) return BalloonFate::Forget;
    return thrown && !done && !inHand ? BalloonFate::Kill : BalloonFate::Forget;
}
// Guest: the host's report of a balloon burst (ItemBreak of item 0x83, ApplyItemBreak) goes to one balloon made here,
// each balloon taking at most one report. The guest shows the host's world about 130 ms late and the report comes about
// 60 ms after the burst, so a short flight's report often arrives while ours is still in his hand: the report waits
// kBalloonWaitMs for one to be let go. Our own burst (no damage here) can take a report only when none of ours is
// flying or held: a report then is more likely the next balloon's (12-02 review F4). Candidates: ours loose (let go,
// not breaking), held, or burst here in the last kBalloonBurstMatchMs; distances to the reported spot. A loose one
// takes the report only when it is the nearest of ours loose and held: with a held one nearer, the report is that
// balloon's (burst right after its release on the host) and waits, then goes as with none flying, so an older one
// still flying does not take it (psycho review round 2, F-A).
constexpr uint32_t kBalloonWaitMs = 500, kBalloonBurstMatchMs = 3000;
enum : uint8_t { kTwinLoose, kTwinHeld, kTwinBurst };
struct BalloonCandidate {
    float   dist2;
    uint8_t kind;
};
enum class BalloonTwin : uint8_t { Break, BrokeHere, Wait, None };
inline BalloonTwin PickBalloonTwin(const BalloonCandidate* c, int n, bool waitOver, int* pick)
{
    int loose = -1, held = -1, burst = -1;
    for (int i = 0; i < n; ++i) {
        if (c[i].kind == kTwinLoose && (loose < 0 || c[i].dist2 < c[loose].dist2)) loose = i;
        if (c[i].kind == kTwinHeld && (held < 0 || c[i].dist2 < c[held].dist2)) held = i;
        if (c[i].kind == kTwinBurst && (burst < 0 || c[i].dist2 < c[burst].dist2)) burst = i;
    }
    *pick = -1;
    if (loose >= 0 && (held < 0 || c[loose].dist2 <= c[held].dist2)) {
        *pick = loose;
        return BalloonTwin::Break;
    }
    if (!waitOver && held >= 0) return BalloonTwin::Wait;
    if (burst >= 0) {
        *pick = burst;
        return BalloonTwin::BrokeHere;
    }
    return waitOver ? BalloonTwin::None : BalloonTwin::Wait;
}
// Whether the enemy update 0x140109C30 runs its motion step and tail this frame, from sMain's +0x203AC, +0x203B0 and
// +0x203B8: with +0x203B0 0x4000000 (set only by the game task's state 0xC, 0x140204350) and +0x203AC 0x1000000 clear,
// the step and tail run without Think (0x140109C57); else +0x203B8 0x4000000 makes it return at once (0x140109C89), no
// Think, no step, no tail. sMain rebuilds +0x203B8 once a frame as the OR of the freeze levels (0x1400B7410), not inside
// a unit's update, so our frame (inside the unit loop) reads what the copies' updates test this frame. A photo freezes
// with 0x7FFD5F50 (level 1), a pause with 0x7FFD5740 (level 2): both have the bit.
inline bool EnemyUpdateSteps(uint32_t main203AC, uint32_t main203B0, uint32_t main203B8)
{
    if (!(main203AC & 0x1000000u) && (main203B0 & 0x4000000u)) return true;
    return !(main203B8 & 0x4000000u);
}
// Guest: what a copy's motion step this frame and the bits of the last one mean for its balloon (EnemyUpdateSteps).
// `ranBefore`: the update after the last look ran; `unread` is kept across frames.
struct BalloonUpdates {
    bool stale, frozen;
};
inline BalloonUpdates BalloonUpdateLook(bool& unread, bool ranBefore, bool runsNow, bool newMotion)
{
    unread = (unread || ranBefore) && !newMotion;
    const BalloonUpdates u = {!unread || !runsNow, !runsNow};
    if (!u.stale) unread = false;
    return u;
}

// --- The convicts' jeep gun on the guest's screen (protocol 68, no wire change: the jeep's own unit id; drcoop.cpp
// UnitFireHost, UnitFireDue, JeepFireAfterMove) ---
// The jeep uVehicleOm9a fires, not its gun object uVehicleOm9aMg (that only follows joint 14 and offers the take). Its
// move's gun AI 0x1401D0430 (gunner +0x3460 alive, no Frank driving) starts a burst (0x1401D1540: +0x36F0 = 1, +0x36C8 =
// 0) and sets the muzzle +0x35F0 and velocity +0x3600 from the turret's joint 14; its late pass (vt+0x38 0x1401D3BB0,
// from sUnit vt+0x48 0x140630B50 once a frame, as the moves are from vt+0x30) fires 0x1401D1640: in state 1 a
// uOmShellHammerMG (holder the jeep) at +0x35F0 with +0x3600, flash 0xB on joint 14, sound 0x17, ++ +0x36C8, state 2
// with its timer +0x36CC at 0. In state 2 each late pass adds the frame's step to the timer and, once it reaches 3.0
// (0x140FE36C8), sets state 1, which fires in the next pass: rounds ceil(3.0 / step) + 1 passes apart, 4.0 frame steps
// at 30 fps and 3.5 at 60 fps. 5 rounds a burst (count > 4 in state 2: state 0). The fire leaves the shell's start
// +0x13F0 unwritten, so the host counts rounds from +0x36C8, not from new shells.
constexpr float    kJeepShotTimer    = 3.0f;    // the state-2 timer's end (0x140FE36C8), in frame steps
constexpr uint32_t kJeepBurst        = 5;       // rounds a burst
constexpr float    kJeepRoundSpeed   = 500.0f;  // cm a frame step (the gun AI's velocity, 500 along joint 14's z)

// Host: rounds a jeep fired since the last look from its burst count +0x36C8 (written only by the burst start, 0, and the
// fire, +1): above the last count, the difference; below it, a new burst's count so far. The first look is the base
// (none); more than a burst is not a count (none).
inline uint32_t JeepRoundsNew(bool have, uint32_t last, uint32_t now)
{
    if (!have) return 0;
    const uint32_t d = now >= last ? now - last : now;
    return d <= kJeepBurst ? d : 0;
}

// Guest: one frame of a jeep copy's queue at its burst's own spacing (PartnerShotDue's countdown carries its remainder,
// the game's timer does not): a queued round fires once `left` is at or below 0, which then starts over at
// kJeepShotTimer (not added: no carry) and loses the frame's step on each later frame. Rounds are ceil(3.0 / step) + 1
// frames apart: 7 at 60 fps, 4 at 30 fps. A step that is not in (0, 10] counts as 1.0. True: a round fires this frame.
inline bool JeepShotDue(PartnerShots& s, float step)
{
    if (!(step > 0.0f && step <= 10.0f)) step = 1.0f;
    if (!(s.left > -1.0e6f && s.left < 1.0e6f)) s.left = 0.0f;  // (not finite: due now)
    if (s.queued && !(s.left > 0.0f)) {
        --s.queued;
        s.left = kJeepShotTimer;
        return true;
    }
    if (s.left > 0.0f) s.left -= step;
    return false;
}

// Guest: the velocity of a round a jeep copy fires for the host's: from its muzzle toward the host's aim point, at the
// copy's own round speed (|own| within [1, 1e4] cm a frame step, else kJeepRoundSpeed). false: no direction (the aim
// within 1 cm of the muzzle, or either not finite).
inline bool JeepRoundVel(const float muzzle[3], const float aim[3], const float own[3], float out[3])
{
    float to[3], len2 = 0.0f, own2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (!(muzzle[i] >= -kUnitFireReachCm && muzzle[i] <= kUnitFireReachCm) ||
            !(aim[i] >= -kUnitFireReachCm && aim[i] <= kUnitFireReachCm))
            return false;
        to[i] = aim[i] - muzzle[i];
        len2 += to[i] * to[i];
        own2 += own[i] * own[i];
    }
    if (!(len2 >= 1.0f)) return false;
    const float speed = own2 >= 1.0f && own2 <= 1.0e8f ? sqrtf(own2) : kJeepRoundSpeed;
    const float k = speed / sqrtf(len2);
    for (int i = 0; i < 3; ++i) out[i] = to[i] * k;
    return true;
}

// --- The patrol helicopters' gun (uEm5a) on the guest's screen (protocol 76 kept: the same UnitFire; drcoop.cpp
// UnitFireHost, UnitFireDue, HeliFireAfterUpdate, UnitFireGuestScan) ---
// Read in the exe 11-26, not run in a game. Its update 0x140277250 (no Think) runs its state machine 0x140277990 once
// per frame step (+0x17DC); states +0x1874 0 (0x140277A60), 1 (0x140277600), 2 (0x140277890), 3 its death
// (0x140277E00); +0x1878 is last update's state. States 1 and 2 call the fire step 0x140278230: while its pause +0x1880
// is above 0 it counts it down and fires nothing; else (with +0x1878 not 2) 0x1402771C0 must find its target +0x16A0
// (joint 10) in range +0x1798/+0x179C and in sight, then a gap +0x1890 counts down, and with rounds +0x188C left it
// fires one: a uOmShellHandgun (vtable 0x140CE33D8, GetDTI 0x141950320; ctor 0x140181840, line 9) at joint 0's local
// point (+0x40), velocity along joint 0's z (+0xFA0), holder +0x13E0 = the helicopter, flash 9 (0x1400A3F00) and
// sound 0x17 (0x1400B5A50); +0x13F0 (the other guns' start) is never written. 3 rounds a burst (+0x1888, the ctor's),
// 4 steps apart (the gap 3), then a pause of +0x1884 (0x3C) steps. The tank arena's drones are the same class.
constexpr uintptr_t kHeliDti        = 0x1419531B8;  // uEm5a
constexpr uintptr_t kHeliShellVtbl  = 0x140CE33D8;  // uOmShellHandgun (Kent's row scans it)
constexpr uint16_t  kHeliArenaArea  = 0xB03;        // the tank arena: its drones keep their own fire and copies
constexpr float     kHeliShotInterval = 4.0f;       // frame steps between two rounds of a burst
constexpr int32_t   kHeliFireHold   = 2;            // the pause a copy gets before each update (it counts 1 a step)

// Both roles: a helicopter's rounds go through UnitFire in every area but the tank arena.
inline bool HeliFireSynced(uint16_t area) { return area != kHeliArenaArea; }

// Host: what a new shell of scanned row r's class books as, for a holder of row `holderRow` (PsychoShellBooks) or a
// helicopter (`heli`: of class uEm5a) in `area`: a psychopath's shot, a helicopter's round, or another class's.
enum class ShellBook : uint8_t { Other, Psycho, Heli };
inline ShellBook HandShellBook(uint8_t holderRow, bool heli, int r, uint16_t area)
{
    if (PsychoShellBooks(holderRow, r)) return ShellBook::Psycho;
    if (heli && r >= 0 && r < kPsychoGunCount && kPsychoGuns[r].shellVtbl == kHeliShellVtbl && HeliFireSynced(area))
        return ShellBook::Heli;
    return ShellBook::Other;
}

// Guest: a helicopter copy's gun is there: it has joint 0 (the fire step reads +0xF8's first block with no null check).
inline bool HeliHasGun(uint32_t joints, bool jointData) { return joints >= 1 && jointData; }
// Guest: a helicopter copy fires no more of the host's rounds: in its death state 3, or the host's helicopter dead.
inline bool HeliCopyDead(uint8_t state, int32_t hostVital) { return state == 3 || hostVital <= 0; }

// Guest, before a helicopter copy's update: its pause held at kHeliFireHold or more, so its own fire step fires nothing
// (its own target is our Frank: the host's game decides its rounds). A pause it set itself (a burst's end) is kept.
inline int32_t HeliHeldPause(int32_t pause) { return pause >= kHeliFireHold ? pause : kHeliFireHold; }

// Guest, after its update: its own fire step ran while held (the pause went down: one step's count).
inline bool HeliOwnFireHeld(int32_t before, int32_t after) { return after < before; }

// --- A patrol helicopter's kill PP (500, AddPP at 0x140277E9A in its death state 0x140277E00) to its killer (review
// 1201a N3; drcoop.cpp HeliDeathHook, SurvivorPPHook) ---
// The death state pays when +0x1877 is set, which its hit step sets only when the killing record's attacker +0x70 is
// mpPlayer (0x14027743E): on the host the update runs with the Frank it is after as mpPlayer, so a kill by the other
// Frank paid nothing, and a guest's kill (a claim names P2) paid the host if anyone. Outside the arena the host now
// finds a Frank's hit waiting in a helicopter's record (KillerOf, as for the cultists, but with no mpPlayer swap: its
// chase reads mpPlayer), notes that Frank as its last hitter, sets the pay mark after an update that killed it
// (HeliKillMark), and routes the award: its own Frank's kill is paid here only, the partner's in the partner's game
// only (the PPAward message the soldiers' kills use). The guest's copies never pay (their death
// is written with +0x1877 cleared, and the guest's SurvivorPPHook leaves awards to the host). The arena's drones keep
// the game's own behavior: paid in the host's game alone when its compare passes.
inline bool KillerMpFor(uint8_t classFlags, bool patrolHeli) { return (classFlags & kClaimKillerMp) || patrolHeli; }
// A unit whose kill goes to the Frank who hit it last: a per-kill class or a patrol helicopter.
inline bool KillRouted(bool perKillClass, bool patrolHeli) { return perKillClass || patrolHeli; }
// Host: a patrol helicopter's update that went into its death state 3 with a Frank's hit waiting (KillerOf) was that
// Frank's kill: its pay mark +0x1877 is set after the update (the hit step cleared it, mpPlayer being its own target).
inline bool HeliKillMark(uint8_t stateBefore, uint8_t stateAfter) { return stateBefore != 3 && stateAfter == 3; }
// [Test] Research (host): a hit waiting in a helicopter's (uEm5a's) slot-0 record as its host-run update starts that no
// Frank made: its attacker is neither Frank nor an item in a Frank's hand (the partner's claims name P2), so another
// unit's round, a blast or no attacker at all (12-01: three patrol helicopters died with no Frank involved).
// drcoop.cpp HeliHitResearch logs who it was.
inline bool HeliHitByOther(bool heli, bool hitWaiting, bool byFrank, bool byFrankItem)
{
    return heli && hitWaiting && !byFrank && !byFrankItem;
}
// The death state's award route (SurvivorPPHook's t_ppRoute): 0 the game's own (not a linked host: paid here, or on
// the guest left to the host's award), 1 our Frank's (paid here only), 2 the partner's (paid in his game only). An
// arena drone is 1, as its award was never shared; a patrol helicopter goes by who hit it last (`lastHit` 2: the
// partner; anything else: ours).
inline int HeliKillRoute(bool linkedHost, bool patrolHeli, uint8_t lastHit)
{
    if (!linkedHost) return 0;
    if (!patrolHeli) return 1;
    return lastHit == 2 ? 2 : 1;
}

// Guest: a helicopter copy's frame with nothing queued still counts its countdown down (as PartnerShotDue does while
// above 0), so a round queued after a gap fires the frame it is due, not a burst's spacing later (review 1126h M1).
// A step that is not in (0, 10] counts as 1.0.
inline void HeliShotIdle(PartnerShots& s, float step)
{
    if (!(step > 0.0f && step <= 10.0f)) step = 1.0f;
    if (!s.queued && s.left > 0.0f) s.left -= step;
}

// Guest (HitFilterHook, any thread): a round (an attack whose data +0x58 is a uOmShell) whose holder, the attack shape's
// owner (+0x18 = shell +0x13E0), is one of our mercenary or Carlito (uEm53, `holderMercCopy` too) copies or convicts'
// jeep copies (uVehicleOm9a, the holder of
// its gun's rounds; never the tank arena's jeep uOmd0) of the host's units deals nothing here to anyone: the copy's own
// rounds and the ones it fires for the host's (UnitFireAfterUpdate, JeepFireAfterMove). The host's game decides every hit of its
// mercenaries (relayed to our Frank as PartnerHit); the round flies on to the wall behind, where its impact shows.
inline bool CopyRoundDrops(bool guestLinked, bool holderMercCopy, bool holderJeepCopy, bool shell)
{
    return guestLinked && (holderMercCopy || holderJeepCopy) && shell;
}

// His rounds here are tagged at launch (PartnerFireAfterLoop, the top of the frame after the write: each new
// uOmShellHammerMG at the second gun's muzzle). A new shell has no attack shape before its first walk in the unit loop
// (move state 1: 0x140630826 calls vtbl+0x28, the shell's 0x1401BBE90, which sets it up), and the items' line runs its
// updates as jobs after its walk, so a shell made there is first walked in the next frame's loop, after OnFrame: the tag
// is on before the round can hit anything. A tag names the shell and its start +0x13F0 (written once, at launch), so a
// freed shell's block that the game reuses for a round of ours (its start our muzzle, 80 cm away) is never taken for
// his. A tag stays while its shell is on the items' line (PartnerTagsPrune, each frame): a round the arena's pause hold
// stops in flight (ArenaHoldFrame) is still his when the hold ends, however long it was. A round lives 1.3 s at most
// (200 m at 500 cm a 30 Hz frame) and his gun does not fire while our world is held, so 32 tags never lose a live one.
constexpr int kGunTags = 32;  // (4 s of his 7.5 rounds a second)
struct GunTags {
    struct Tag {
        const void* shell;  // (compared only; null: a free tag)
        float       start[3];
    };
    Tag t[kGunTags];
    int next;
    // His round: this shell with this start.
    bool Has(const void* shell, const float* start) const
    {
        for (const Tag& g : t)
            if (g.shell && g.shell == shell && !memcmp(g.start, start, sizeof(g.start))) return true;
        return false;
    }
    // A tag of this shell, its start not compared (a pointer from a note, never read).
    bool HasShell(const void* shell) const
    {
        for (const Tag& g : t)
            if (g.shell && g.shell == shell) return true;
        return false;
    }
    // Tags it in the next slot (the oldest tag goes); one already tagged with the same start keeps its one tag.
    // True: a new tag.
    bool Add(const void* shell, const float* start)
    {
        if (!shell || Has(shell, start)) return false;
        Tag& g = t[next];
        next = (next + 1) % kGunTags;
        g.shell = shell;
        memcpy(g.start, start, sizeof(g.start));
        return true;
    }
    int Count() const
    {
        int n = 0;
        for (const Tag& g : t) n += g.shell != nullptr;
        return n;
    }
    // The prune: tag k stays only where alive[k] (its shell still on the line with its start). Returns the tags left.
    int KeepOnly(const bool* alive)
    {
        for (int k = 0; k < kGunTags; ++k)
            if (!alive[k]) t[k].shell = nullptr;
        return Count();
    }
    void Clear() { memset(this, 0, sizeof(*this)); }
};

// A hit of his round here (a tagged shell as the attack data's +0x58), both roles, any victim: his game counted it
// (TankHit from the guest, the host's own tank), so it is dropped: no record, so no damage here, no pending bits on our
// tank (its step and its flinch count), no claim or note for a drone (ArenaRoundIsOurs is false for it). One pass is
// kept: the shell's own pick (its hit callback 0x1401BA1A0 calls the filter at 0x1401BA1C0) on our arena tank runs the
// game's filter, which has nothing to set off there (the tank's victim shapes have no callback: +0xB0 left null by
// 0x140011D80), so the round picks the tank and its unit-hit step 0x1401BC100 ends it there as a round ends: that step's
// hit pass (0x140011660, its filter at 0x140011680) is dropped, and the step goes on whatever it returned (no impact
// effect for a uOmShellHammerMG: it plays one only for RockBuster, WaterGun and Spit shells), then the shell dies. What
// else his round meets (a drone; a missile, whose victim callback 0x1401A25F0 would mark it shot down; a zombie, a
// Frank) it flies through: his game decides those.
// Whose a new shell with our jeep as holder is (PartnerFireAfterLoop, the frame after his round's write): the nearer of
// the two muzzles its start +0x13F0 is at, the second gun's or our own gun's (80 cm apart, rules::kSecondGunOffset),
// within kShellMuzzleReach (half that spacing). The fire function took the muzzle from the gun's joints at fire time and
// the scan reads them after the loop, so a small difference never leaves his round untagged (it would deal damage here
// a second time), and his muzzle drawn near ours never takes our round for his. A distance below 0: that muzzle is not
// known. Neither: an older shell, or one too far from both.
constexpr float kShellMuzzleReach = 40.0f;  // cm
enum class ShellOwner : uint8_t { Neither, His, Ours };
inline ShellOwner ShellOwnerOf(float toSecond, float toOurs)
{
    const bool second = toSecond >= 0.0f && toSecond <= kShellMuzzleReach;  // (false for NaN)
    const bool ours = toOurs >= 0.0f && toOurs <= kShellMuzzleReach;
    if (second && (!ours || toSecond < toOurs)) return ShellOwner::His;
    if (ours) return ShellOwner::Ours;
    return ShellOwner::Neither;
}

enum class PartnerRoundHit : uint8_t { NotHis, Drop, PickOurTank };
inline PartnerRoundHit PartnerRoundFilter(bool hisRound, bool pickPass, bool victimOurTank)
{
    if (!hisRound) return PartnerRoundHit::NotHis;
    return pickPass && victimOurTank ? PartnerRoundHit::PickOurTank : PartnerRoundHit::Drop;
}

// --- The tank's hits seen on both screens (protocol 67, tank design step 7; drcoop.cpp TankFxFrame) ---
// The tank's hit step 0x1401B0CE0, for pending bits P = +0xDB0 & 0xF: the record of slot 2 for bit 4, else 1 for bit
// 2, else 0 for bit 1, else 3 (bit 8, the armor: no damage) (TankHitSlotOf); sound 0x28 from the tank's bank +0x1090
// at the record's +0x10 (0x1400B5A50), then effect 0x34 there (0x1400A1F40), or 0x36 for the armor and for a
// body-only hit while +0x15AC is set (TankFxEffect). A part's latch rising (+0x15AD..+0x15B0) picks 0x34 for that hit,
// which a part's hit has anyway: the step plays no effect of its own for it (the destruction stages follow the parts'
// values: +0x1268 / +0x126C, rebuilt each step). A dropped hit (rules::PartnerRoundFilter) leaves no record, so none of
// this plays for the partner's rounds here: each game sends its own rounds' hits on its tank (where in the tank's joint
// 0 frame, and the kind), and the other game plays the step's sound and effect at that spot on its own tank.
constexpr uint8_t kTankFxBody = 0, kTankFxBodyFlag = 1, kTankFxPartA = 2, kTankFxPartB = 3, kTankFxArmor = 4,
                  kTankFxKinds = 5;  // (net::kTankFxKinds: the wire's)
constexpr int     kTankFxSound = 0x28;
constexpr float   kTankFxReach = 2000.0f;  // cm from the tank's joint 0 on each axis (net::kTankFxReach)
inline int TankHitSlotOf(uint32_t pending)
{
    return (pending & 4) ? 2 : (pending & 2) ? 1 : (pending & 1) ? 0 : (pending & 8) ? 3 : -1;
}
// The kind of the step's hit for pending bits P (`flag`: the tank's +0x15AC); kTankFxKinds for none.
inline uint8_t TankFxKindOf(uint32_t pending, bool flag)
{
    if (pending & 4) return kTankFxPartB;
    if (pending & 2) return kTankFxPartA;
    if (pending & 1) return flag ? kTankFxBodyFlag : kTankFxBody;
    if (pending & 8) return kTankFxArmor;
    return kTankFxKinds;
}
inline int TankFxEffect(uint8_t kind) { return kind == kTankFxBodyFlag || kind == kTankFxArmor ? 0x36 : 0x34; }

// A point in a joint's frame and back. The joint's world matrix rows (floats): x +0, y +4, z +8, position +12; a world
// point is l.x * x + l.y * y + l.z * z + position, so l comes from the rows' inverse (exact for a scaled joint too).
// False for rows with no inverse.
inline bool PointToJoint(const float* m, const float* world, float* local)
{
    const float* x = m;
    const float* y = m + 4;
    const float* z = m + 8;
    const float d[3] = {world[0] - m[12], world[1] - m[13], world[2] - m[14]};
    auto cross = [](const float* a, const float* b, float* out) {
        out[0] = a[1] * b[2] - a[2] * b[1];
        out[1] = a[2] * b[0] - a[0] * b[2];
        out[2] = a[0] * b[1] - a[1] * b[0];
    };
    auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float yz[3], zx[3], xy[3];
    cross(y, z, yz);
    cross(z, x, zx);
    cross(x, y, xy);
    const float det = dot(x, yz);
    if (!(fabsf(det) > 1.0e-9f) || !(fabsf(det) < 1.0e30f)) return false;
    local[0] = dot(yz, d) / det;
    local[1] = dot(zx, d) / det;
    local[2] = dot(xy, d) / det;
    return true;
}
inline void PointFromJoint(const float* m, const float* local, float* world)
{
    for (int i = 0; i < 3; ++i) world[i] = local[0] * m[i] + local[1] * m[4 + i] + local[2] * m[8 + i] + m[12 + i];
}
inline bool TankFxInReach(const float* local)
{
    for (int i = 0; i < 3; ++i)
        if (!(local[i] >= -kTankFxReach && local[i] <= kTankFxReach)) return false;
    return true;
}

// The sender's hits (TankHitStepHook, in the tank's move) wait in a box for the main thread's 20 Hz send (TankFxFrame);
// a hit that finds it full is counted lost. kTankFxBox is net::kTankFxMax, one message's worth.
constexpr int kTankFxBox = 16;
struct TankFxBox {
    struct Hit {
        float   pos[3];
        uint8_t kind;
    };
    Hit      hit[kTankFxBox];
    int      n;
    uint32_t lost;
    bool Add(const float* pos, uint8_t kind)
    {
        if (n >= kTankFxBox) {
            ++lost;
            return false;
        }
        memcpy(hit[n].pos, pos, sizeof(hit[n].pos));
        hit[n].kind = kind;
        ++n;
        return true;
    }
    int Take(Hit* out)  // all of them, oldest first; the box is empty after
    {
        const int k = n;
        memcpy(out, hit, sizeof(Hit) * static_cast<size_t>(k));
        n = 0;
        return k;
    }
};

// Whether his hits play on our tank now (None: they do): his message of this area visit, our tank live (move state
// 2), no scene and our world not held (his hits on a held tank would play on a tank standing still).
enum class TankFxDrop : uint8_t { None, Visit, NoTank, Scene, Held, Count };
inline TankFxDrop TankFxPlayWhy(bool visitOk, bool tankLive, bool scene, bool held)
{
    if (!visitOk) return TankFxDrop::Visit;
    if (!tankLive) return TankFxDrop::NoTank;
    if (scene) return TankFxDrop::Scene;
    if (held) return TankFxDrop::Held;
    return TankFxDrop::None;
}

// P2 is drawn outside scenes, while the partner is not restrained, and not on the Overtime jeep's gun (ours or his:
// the game draws no Frank there, and a gunner Frank stands hidden at the arena's world origin, half a kilometre from
// the fight; his gun is drawn on our jeep instead).
inline bool P2Drawn(bool cutscene, bool partnerRestrained, bool onArenaGun)
{
    return !cutscene && !partnerRestrained && !onArenaGun;
}
// Item 61: the partner's Frank stays drawn (and still: his update stops with the scene or the unload) until the screen's
// fade-out is complete, as our own Frank does. The screen fade (sFade): +0x3C 1 a fade-out (0x1400630A0), its colour's
// alpha +0x3B rising to 0xFF (0x140062FC0); a fade-in clears +0x3C. A scene hides P2 once no fade-out is running, and
// from then to the scene's end (a fade-out inside the scene shows him no more).
enum class ScreenFade : uint8_t { None, FadingOut, Black };
inline ScreenFade ScreenFadeOf(uint8_t direction, uint8_t alpha)
{
    if (direction != 1) return ScreenFade::None;
    return alpha == 0xFF ? ScreenFade::Black : ScreenFade::FadingOut;
}
// An area change removes P2 (the unload would wait for him) once the fade-out the change starts (0x1401FE2BD: 30
// ticks) is black, or our own Frank's object goes (game task mode 4 step 6), or after kP2RemoveWaitMs at most; a scene
// hides him after that long too (a fade-out that never reaches black: sFade's update stops with no +0x48).
constexpr uint32_t kP2RemoveWaitMs = 1000;
inline bool SceneHideStep(bool* hidden, bool scene, ScreenFade fade, uint32_t sinceSceneMs)
{
    if (!scene) *hidden = false;
    else if (fade != ScreenFade::FadingOut || sinceSceneMs >= kP2RemoveWaitMs) *hidden = true;
    return *hidden;
}
// A door's area change, from the exe and test 47 (item 61): game task mode 4 (0x1401FE190). Step 0, the press's frame,
// starts the 30-tick fade-out (0x1401FE2BD, unless the screen is black already) and freezes the move lines
// (0x7FFD5F50, 0x1400852F0); steps 1-2 unload the area (cAreaControl state 3-4); step 3 deletes the area object (flow
// "area object state -1": AreaUnloading reads false from here, which until now removed P2 at once: "the unload ended
// with P2 still here", 13 times a PC); step 5 tears the area down (0x1401FE5CD: 0x140204CB0, 0x140204850, ...), and
// our own Frank's object is gone at step 6, 40-130 ms after the press, while the fade is still 1-3 % dark (black only
// about 1 s later, step 7). From then the screen shows its last frame (test 47 c2: the guest's own Frank in the shot
// taken 43 ms after his object went). So P2's body cannot outlive the teardown as the screen goes black: in an area
// change it stays until the step before it (kAreaChangeTeardownStep - 1), fade or not, then goes with a full unit-loop
// pass before the teardown. Anything else that leaves (an unload with no area change) keeps the old rule: black, no
// fade, our own Frank gone, or kP2RemoveWaitMs.
// (v013f, from the exe) What frees the Franks is not step 5's teardown: 0x140204CB0 and 0x140204850 only release the
// game task's resources (0x140631150 on +0x95C0 / +0x8E70). Step 3's handler (0x1401FE5AF) sets the step to 4 and calls
// 0x14020AA40(task, 0), which marks every unit of the move lines 0 and 2-0x1D in move state 1-2 without attr bit 13
// (0x140630620) for deletion: the player's line 3 among them, so P2 (line 3, bit 13 clear, as both Franks' spawn lines
// show) with our own Frank, P2's costume pieces (line 7) and helpers (line 9) with theirs. The unit loop frees them two
// passes later, in one pass, before the teardown runs (test 49: our Frank's object gone at the step-6 frame). So the
// game's own sweep takes P2 in the frame whose step reads 4, before our removal could (MoveState is 3 by then), and he
// is drawn exactly as long as our own Frank. Our removal at step 4 stays as the fallback for a P2 the sweep did not take:
// marked then, he is freed in the same pass as our Frank. Black, our Frank gone and the 1 s limit stay as before.
constexpr uint8_t kAreaChangeMode = 4, kAreaChangeTeardownStep = 5;
inline bool P2RemovalDue(ScreenFade fade, bool ourFrankGone, uint32_t sinceLeaveMs, bool areaChange = false,
                         uint8_t changeStep = 0)
{
    if (ourFrankGone || sinceLeaveMs >= kP2RemoveWaitMs || fade == ScreenFade::Black) return true;
    if (areaChange) return changeStep + 1 >= kAreaChangeTeardownStep;
    return fade != ScreenFade::FadingOut;
}
// Who took P2 out while leaving (marked for deletion, move state 3 or more): our removal (RemoveP2 marked this P2) or
// the game's own sweep (an area change's step 3 above). None while he is live.
enum class P2TakenBy : uint8_t { None, Ours, Game };
inline P2TakenBy P2TakenOut(uint8_t moveState, bool markedByUs)
{
    if (moveState < 3) return P2TakenBy::None;
    return markedByUs ? P2TakenBy::Ours : P2TakenBy::Game;
}
// [Dev] An area change's proof (item 61, review-v013e finding 2): the unit-loop pass (frame) P2's object was freed in
// against our own Frank's. The same pass: P2 was drawn exactly as long as our Frank. Before: P2 vanished first (the
// symptom). After: P2 outlived our Frank, with no margin before the teardown. -1: not seen.
enum class ChangeFreeOrder : uint8_t { NotSeen, SamePass, P2First, P2After };
inline ChangeFreeOrder ChangeFreeOrderOf(int64_t p2FreedFrame, int64_t ownFreedFrame)
{
    if (p2FreedFrame < 0 || ownFreedFrame < 0) return ChangeFreeOrder::NotSeen;
    if (p2FreedFrame == ownFreedFrame) return ChangeFreeOrder::SamePass;
    return p2FreedFrame < ownFreedFrame ? ChangeFreeOrder::P2First : ChangeFreeOrder::P2After;
}
// Around the body's wait (review-3 finding 2): at the unload's first frame what points at P2 lets go (LetGo: his hold
// group, marker, zombie targets, hand item); an unload that ends with P2 still here removes him then (RemoveNow).
enum class P2UnloadStep : uint8_t { None, LetGo, RemoveNow };
inline P2UnloadStep P2UnloadStepFor(bool unloading, bool wasUnloading, bool p2Here)
{
    if (!p2Here || unloading == wasUnloading) return P2UnloadStep::None;
    return unloading ? P2UnloadStep::LetGo : P2UnloadStep::RemoveNow;
}

// Both Franks got on the same vehicle inside the latency window (each game's offer check saw the other's state too
// late): the host's Frank keeps it; the guest's gets out.
inline bool KeepsContestedRide(bool host) { return host; }

// Guest, after its Frank got out of one of the host's vehicles: its copy stays at our last pose until the host's samples
// show the vehicle there (within 1 m; they carried our own poses back a round trip late), or for at most 1.5 s.
inline bool HandbackDone(const float* ourLast, const float* hostNewest, uint32_t heldMs)
{
    const float dx = ourLast[0] - hostNewest[0], dy = ourLast[1] - hostNewest[1], dz = ourLast[2] - hostNewest[2];
    return heldMs >= 1500 || dx * dx + dy * dy + dz * dz <= 100.0f * 100.0f;
}

// Host, the unit snapshot: one entry as the guest's decoder takes it (it drops the whole message over one bad entry,
// so the sender checks each: frame finite and >= 0, position finite, rotation within +-1.01; 1e6 = wire kMaxCoord).
// A vehicle's copy takes pose and vital only, so its layer-0 frame is sent as 0 when out of range and a finite rotation
// is normalized. The ride handlers set the vehicle's motion 0 at every get-in and get-out (0x1401E8797, 0x1401E8CFE);
// from then on the jeep went unsent except right after each of them (11-22: unbound on the guest while the host drove,
// and after). Other units keep the strict check. `field` names what was fixed or dropped (null for a plain send).
enum class UnitEntryFix : uint8_t { Send, Fixed, Drop };
struct UnitEntryVerdict {
    UnitEntryFix fix;
    const char*  field;
};
inline bool WireFinite(float f) { return f == f && f <= 1.0e6f && f >= -1.0e6f; }
inline UnitEntryVerdict CheckUnitEntry(bool vehicle, const float* pos, float* frame, float* quat)
{
    for (int i = 0; i < 3; ++i)
        if (!WireFinite(pos[i])) return {UnitEntryFix::Drop, "position"};
    bool quatOk = true, quatFinite = true;
    for (int i = 0; i < 4; ++i) {
        quatOk = quatOk && quat[i] == quat[i] && quat[i] <= 1.01f && quat[i] >= -1.01f;
        quatFinite = quatFinite && WireFinite(quat[i]);
    }
    const float n2 = quatFinite ? quat[0] * quat[0] + quat[1] * quat[1] + quat[2] * quat[2] + quat[3] * quat[3] : 0.0f;
    if (!quatOk && (!vehicle || !(n2 > 1.0e-6f))) return {UnitEntryFix::Drop, "rotation"};
    const bool frameOk = WireFinite(*frame) && *frame >= 0.0f;
    if (!frameOk && !vehicle) return {UnitEntryFix::Drop, "frame"};
    if (!quatOk) QuatNorm(quat);
    if (!frameOk) *frame = 0.0f;
    if (frameOk && quatOk) return {UnitEntryFix::Send, nullptr};
    return {UnitEntryFix::Fixed, !frameOk && !quatOk ? "frame and rotation" : !frameOk ? "frame" : "rotation"};
}

// The partner's fresh state names a ride (the host's unit id) that resolves to no vehicle of ours (a lost binding, a
// late snapshot): our vehicle this close to P2 (who stands where he sits) is taken to be his. It is not offered to our
// Frank; our Frank leaves it only on stronger evidence (GuessForcesOut). Only a vehicle with no host id
// here can be the unknown one: one bound to an id (our Frank's own ride beside him) never is.
constexpr float kUnresolvedRideReach = 500.0f;  // cm
inline bool PartnerRideGuess(bool partnerRides, bool resolved, bool hasHostId, float d2ToP2)
{
    return partnerRides && !resolved && !hasHostId && d2ToP2 <= kUnresolvedRideReach * kUnresolvedRideReach;
}

// Guest: the guess alone (a vehicle near him) only keeps our Frank from being offered it. It puts him out of a vehicle
// he already drives (rules::KeepsContestedRide: the host's game keeps it) only when it is surely the partner's:
// - the host's last snapshot of the partner's ride id named our vehicle's class (`classMatch`);
// - the partner sits in our vehicle where he sits in his (his ride pose, PlayerState.ridePos, against his place in
//   our vehicle's frame: within kGuessSeatCm);
// - he got on before our Frank did (`heFirstMs` > 0: by that much).
constexpr float kGuessSeatCm = 150.0f;
inline bool GuessForcesOut(bool classMatch, float seatDist2, int32_t heFirstMs)
{
    return classMatch && seatDist2 <= kGuessSeatCm * kGuessSeatCm && heFirstMs > 0;
}

// Guest: a contested ride (the partner's Frank drove the vehicle ours sits in) is over once the partner's fresh state
// shows him elsewhere: in another area, riding nothing, or riding another vehicle. A gap in his states (`recent`
// false) is not an end: his late get-out frames moved the host's jeep 10 m on 11-22.
inline bool ContestOver(bool recent, bool otherArea, bool ridesOurs)
{
    return recent && (otherArea || !ridesOurs);
}

// Guest: whether our Frank's drive of one of the host's vehicles is sent (the host's game then moves it to our states)
// this frame. Never for a ride the partner's Frank was on while ours sat in it (contested: the host keeps it and its
// copy follows the host again), and a drive does not begin in the get-out step 5 (11-22: the guest's Frank lost a
// contest; once the host got out, his get-out frames sent the copy's stale pose and the host's jeep moved 10 m to it).
inline bool GuestDriveSends(bool contested, bool sentBefore, uint8_t step)
{
    return !contested && (sentBefore || step != 5);
}

// Our Frank at a door of the partner's vehicle (the passenger seat's get-out point, or the driver's): within `reach`
// (flat) and `up` (height) of it.
inline bool AtDoor(const float* me, const float* door, float reach, float up)
{
    const float dx = me[0] - door[0], dz = me[2] - door[2];
    return dx * dx + dz * dz <= reach * reach && fabsf(me[1] - door[1]) <= up;
}

// The partner's Frank took the convicts' jeep's mounted gun (uVehicleOm9aMg; 0x1401E4F20 kills it with 0x1401BD650 and
// hands him a new Heavy Machine Gun, item 0x109): the gun of ours nearest to where his was, within `reach`, is taken
// here too. -1: none near. Untaken live guns only are passed in.
constexpr uint16_t kJeepGunItem = 0x109;
constexpr float    kJeepGunReach = 1500.0f;  // cm, the unit binding's reach: the two games' jeeps can stand apart
inline int NearestGun(const float (*guns)[3], int n, const float* at, float reach)
{
    int best = -1;
    float bestD = reach * reach;
    for (int i = 0; i < n; ++i) {
        const float dx = guns[i][0] - at[0], dy = guns[i][1] - at[1], dz = guns[i][2] - at[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d <= bestD) {
            bestD = d;
            best = i;
        }
    }
    return best;
}

// Which of our untaken guns goes for the partner's take: with his jeep bound here by its host unit id (`jeepKnown`),
// only a gun riding that jeep (`onJeep`), none if it has none left (never another jeep's, which can stand within
// `reach`); else the nearest within `reach`.
inline int PartnersJeepGun(const float (*guns)[3], const bool* onJeep, int n, const float* at, bool jeepKnown,
                           float reach)
{
    if (!jeepKnown) return NearestGun(guns, n, at, reach);
    for (int i = 0; i < n; ++i)
        if (onJeep[i]) return i;
    return -1;
}

// A vehicle carried through an exit (game task +0x1F4, 0x140208F10): its class (name, DTI static VA) and the model
// archive the area load asks for it (0x14020ACC0).
struct CarryClass {
    const char* cls;
    uintptr_t   dti;
    const char* archive;
};
constexpr CarryClass kCarryClasses[] = {
    {"uVehicleOm98", 0x141950998, "arc\\rom\\om\\om0098\\om0098"}, {"uVehicleOm09", 0x141950910, "arc\\rom\\om\\om0009\\om0009"},
    {"uVehicleOm99", 0x141950A00, "arc\\rom\\om\\om0099\\om0099"}, {"uVehicleOm9a", 0x141950A78, "arc\\rom\\om\\om009a\\om009a"},
    {"uVehicleOm9b", 0x141950AF8, "arc\\rom\\om\\om009b\\om009b"}, {"uVehicleOm9d", 0x141950B70, "arc\\rom\\om\\om009d\\om009d"},
};
inline const CarryClass* CarryOf(uint32_t type)  // null for 0 (none) or an unknown type
{
    return type >= 1 && type <= sizeof(kCarryClasses) / sizeof(kCarryClasses[0]) ? &kCarryClasses[type - 1] : nullptr;
}

// The areas a carried vehicle may come into (0x1402090A0, at the new area's load: elsewhere the bit and +0x1F4 are
// cleared and nothing is made): the cars and the truck and jeep 0x600 and 0x700; the motorbike 0x300, 0x400, 0x501, 0x600,
// 0x700 and 0xA00; the bicycle 0x100, 0x200 and 0x503.
inline bool CarryAllowed(uint32_t type, uint16_t area)
{
    if (type >= 1 && type <= 4) return area == 0x600 || area == 0x700;
    if (type == 5)
        return area == 0x300 || area == 0x400 || area == 0x501 || area == 0x600 || area == 0x700 || area == 0xA00;
    if (type == 6) return area == 0x100 || area == 0x200 || area == 0x503;
    return false;
}

// How the follower's game gives the partner his carried vehicle (CarryFrame). The units on both sides pair up by class
// (the unit sync makes none), so a vehicle of his class standing here already is no copy of his: a parked one is in his
// game too, and taking it would leave one of his without a copy here. Only the one our game made for him on this visit
// (`madeHere`: still on a move line, of his class, and on the guest his ride or playing no host unit) has no counterpart
// once he drove it out and back while our game stayed (or his exit came twice): it is his again (HisAlready: he drives
// it now; TakeMade: left where it stands for the unit sync to bind and place), never a second one made, unless our own
// Frank drives it. On a want that came while we were already there
// (`alreadyThere`: we walked in, he drove in) our Frank may stand on the spot itself (the exit's arrival): it waits until he
// is off it (CarrySpotTaken), except for a re-seat, which puts him into it. A follower always arrives on that spot as the
// game puts a driver there, and the vehicle is placed at the partner's pose once bound, so a follow never waits.
// Another vehicle of ours on the spot (`vehicleOnSpot`: a parked one, a layout's) holds it too: made there, two bodies
// would stand in one place (11-23 review, finding 6). A spot so held, by our Frank or a vehicle, gives the vehicle the
// place of the partner's Frank instead (MakeAtPartner: `partner`, his pose while his state shows him in a ride in our
// area, else null), once that is clear of both (`vehicleOnPartner`; our Frank, unless he is to be re-seated): he drove it
// there, and the binding (15 m) and the unit sync take it from him. So the wait ends once he drives off, not only once our
// Frank steps off (the review: no limit while our Frank stood on the spot, the car absent for him).
constexpr float kCarrySpotCm = 300.0f, kCarrySpotDyCm = 300.0f;
inline bool CarrySpotTaken(const float* frank, const float* spot)
{
    const float dx = frank[0] - spot[0], dz = frank[2] - spot[2], dy = frank[1] - spot[1];
    return dx * dx + dz * dz < kCarrySpotCm * kCarrySpotCm && dy > -kCarrySpotDyCm && dy < kCarrySpotDyCm;
}
enum class CarryPick : uint8_t { Make, Wait, TakeMade, HisAlready, MakeAtPartner };
struct CarryCase {
    bool         madeHere;          // the vehicle our game made for him on this visit is still here, of his class
    bool         oursRidesMade;     // ... and our Frank drives it
    bool         partnerRidesMade;  // ... and he drives it
    bool         alreadyThere;      // the want came while we were in that area already
    bool         reseatPending;     // our Frank is to sit in it (rules::ReseatWaits)
    const float* ours;              // our Frank (null: not known)
    const float* spot;              // where it is made
    bool         vehicleOnSpot;     // another vehicle of ours stands on the spot (CarrySpotTaken)
    const float* partner;           // the partner's Frank in a ride in our area (null: not)
    bool         vehicleOnPartner;  // another vehicle of ours stands on his place
    bool         vehicleWaitOver;   // a vehicle alone has held the spot kCarryVehicleWaitMs of our play
    bool         ourRideOnSpot;     // ... and it is the one our Frank rides (both drove through: never made into it)
};
// Whether the partner's Frank's place is his carried vehicle's (CarryCase.partner). The guest knows it: his state names
// the host's vehicle he drives (`rideNamed`). The host's own vehicle for him is the one being made, so it has only his
// mode 0 action 37 (`useAction`), which any machine use shares (a save bench): there his place counts only within
// kCarryPartnerReachCm of the arrival spot, across. A drive-off from the arrival is checked within a few frames of
// clearing our Frank's 3 m (about 25 cm a frame at 54 km/h), well inside it, and 15 m is the reach in which the
// partner's game binds its vehicle to the one we make (the unit sync's made-vehicle pick), so a car made farther from
// the arrival would not be taken as his drive-in's anyway (11-23 review, finding 4).
constexpr float kCarryPartnerReachCm = 1500.0f;
inline bool CarryPartnerPlace(bool rideNamed, bool useAction, const float* partner, const float* spot)
{
    if (rideNamed) return true;
    if (!useAction || !partner || !spot) return false;
    const float dx = partner[0] - spot[0], dz = partner[2] - spot[2];
    return dx * dx + dz * dz < kCarryPartnerReachCm * kCarryPartnerReachCm;
}
// Our last exit's sends (NetFrame): fresh, for kExitFreshMs from it, every 100 ms; after that only the host resends it,
// once a second (late joiners), and not one within an area (a story event a late joiner would replay). A follow is never
// fresh (the partner sent that exit), but one our Frank drove a vehicle through (`sinceCarryMs`: since that follow;
// ~0u none) goes out like a fresh exit for as long, with the vehicle: its game made none, so he arrived without it
// whenever the partner led (11-23 driven test 8: the guest led on foot, the host drove after it). Only such a send
// carries the vehicle (`carry`): a late joiner's follow makes none.
constexpr uint32_t kExitFreshMs = 2000;
struct ExitSend {
    bool due;    // send it this frame
    bool carry;  // with its vehicle
};
inline ExitSend ExitSendStep(bool host, bool crossArea, uint32_t sinceExitMs, uint32_t sinceCarryMs, uint32_t sinceSentMs)
{
    const bool fresh = sinceExitMs < kExitFreshMs || sinceCarryMs < kExitFreshMs;
    const uint32_t gap = fresh ? 100u : 1000u;
    return {(fresh || (host && crossArea)) && sinceSentMs >= gap, fresh};
}
// A spot held by a vehicle alone, with no place of his to take (he got out, or no fresh ride state): after this much
// of our play it is made on the spot all the same, as before 11-23, rather than never.
constexpr uint32_t kCarryVehicleWaitMs = 5000;
inline CarryPick CarryPickOf(const CarryCase& c)
{
    if (c.madeHere && !c.oursRidesMade) return c.partnerRidesMade ? CarryPick::HisAlready : CarryPick::TakeMade;
    const bool frankOnSpot = c.alreadyThere && !c.reseatPending && c.ours && CarrySpotTaken(c.ours, c.spot);
    if (!frankOnSpot && !c.vehicleOnSpot) return CarryPick::Make;
    if (c.partner && !c.vehicleOnPartner && !(!c.reseatPending && c.ours && CarrySpotTaken(c.ours, c.partner)))
        return CarryPick::MakeAtPartner;
    if (!frankOnSpot && c.vehicleWaitOver && !c.ourRideOnSpot) return CarryPick::Make;
    return CarryPick::Wait;
}
// Guest, DriveUnits: whether (and in which pass, 1 or 2; 0 never) an unbound host vehicle track takes one of our two
// drive-in vehicles of its class within 15 m: `ours`, the one our Frank drove in, or `made`, the one we made for the
// host's. When both Franks drove through (item 52), the host's own ride (`hostDrives`: his fresh state names that id,
// driver's seat) is the made one's only, never ours: our Frank's vehicle would follow the host's. Any other track takes
// ours first, then the made one (he got out of it before the binding, as before).
inline int CarryBindPass(bool ours, bool made, bool hostDrives)
{
    if (hostDrives) return made ? 1 : 0;
    return ours ? 1 : made ? 2 : 0;
}
// The fallback after those passes (slot index, then nearest of the class) takes our own ride for a host track only
// while the host drives no vehicle that track could be: not his own ride, nor while his fresh state shows him in a
// vehicle (mode 0 action 37) it does not name yet (a frame's gap). Two of one class through one exit (two bikes): the
// host's ride track found the made one not there yet and fell back on ours (review-3 finding 1). Beyond 15 m the
// fallback is what binds the host's copy of our vehicle to it, so never an unconditional exclusion.
// The host in a vehicle his state does not name yet (mode 0 action 37 with no ride id) counts as his ride only for
// kUnnamedRideMs after that first showed (review-v013d finding 5: action 37 is also a save bench or a blender, which
// would hold our ride's binding for as long as he uses it).
constexpr uint32_t kUnnamedRideMs = 300;
inline bool UnnamedRideCounts(bool unnamedNow, uint32_t sinceFirstMs) { return unnamedNow && sinceFirstMs < kUnnamedRideMs; }
// When the unnamed episode began (0: none now). Asked only for an unbound vehicle track, so an episode whose last ask
// is over kUnnamedGapMs old ended unseen (a bench or a blender earlier): a new one begins now (review-v013e finding 5).
constexpr uint32_t kUnnamedGapMs = 200;
inline uint32_t UnnamedRideFirst(uint32_t firstMs, uint32_t lastAskMs, bool unnamedNow, uint32_t now)
{
    if (!unnamedNow) return 0;
    if (!firstMs || now - lastAskMs > kUnnamedGapMs) return now ? now : 1;
    return firstMs;
}
inline bool CarryFallbackTakes(bool isOurRide, bool hostDrivesThis, bool hostRidesUnnamed)
{
    return !isOurRide || (!hostDrivesThis && !hostRidesUnnamed);
}

// A wait that counts only its frames in play (`runs`): the load and the loading barrier's hold, which has no time limit,
// or a scene or menu do not use it up. Each running frame adds its time since the last running one (this frame's `now`);
// the time run so far.
struct PlayWait {
    uint32_t lastMs = 0;  // the last running frame's now (0: it stood still)
    uint32_t ranMs = 0;
};
inline uint32_t PlayWaitStep(PlayWait& w, bool runs, uint32_t now)
{
    if (!runs) {
        w.lastMs = 0;
        return w.ranMs;
    }
    if (w.lastMs) w.ranMs += now - w.lastMs;
    w.lastMs = now ? now : 1;
    return w.ranMs;
}

// Guest: the host's world ended at `hostEndMs` (0 = not seen) and our own world began at `worldMs` (our first gameplay
// after a load; 0 = not known, as after a hot reload): true when that end fell within our world.
inline bool HostEndedInOurWorld(uint32_t hostEndMs, uint32_t worldMs)
{
    return hostEndMs && (!worldMs || static_cast<int32_t>(hostEndMs - worldMs) >= 0);
}
// Guest, as a game over begins (its own or the host's) with a host save in hand: kept for LOAD GAME only if it came after
// the host's latest game over or exit (`hostOverMs`: its game task went to 18, 8 or 255) and that fell within our world:
// it is then the host's newer world (a load, or its game as it plays on). Else it is the save our ending world began
// from, and is dropped. No time window: 11-18 the guest's own game over came 5.3 min after the host's (its pop-ups were
// held open), past the 5 min the old rule allowed, and the host's new save was dropped.
inline bool KeepSaveAtGameOver(uint32_t savedMs, uint32_t hostOverMs, uint32_t worldMs)
{
    return HostEndedInOurWorld(hostOverMs, worldMs) && static_cast<int32_t>(savedMs - hostOverMs) > 0;
}
// Guest: when "Please wait for host to reload a save" shows, once the host's save we held was dropped as a game
// over began (`dropped`: that frame; `over`: our game-over menu or the host's is up). At our own menu (`ours`): then, if
// the host's world ended in ours or it left it (`hostGone`). In play as the host's game over began: owed until that game
// over is a death's (`hostDied`: HostDied, ours ends with it), never at its story-fail menu, where our world holds with
// its own line and its RETURN TO GAME goes on (11-22 third review: told "Game over" while still in play); no longer owed
// once neither game over is up. At our own menu with the host still playing it is owed too when our death is one the
// host's game shares (`shared`: our arena jeep death, which goes to its menu at once and is told to the host,
// JeepDeathTell): shown once the host's game over shows as a death, as when the host's came first.
inline bool GameOverNotice(bool& owed, bool dropped, bool ours, bool hostGone, bool over, bool hostDied,
                           bool shared = false)
{
    if (dropped) owed = !ours || shared;
    else if (!over) owed = false;
    const bool show = (dropped && ours && hostGone) || (owed && hostDied);
    if (show) owed = false;
    return show;
}
// Guest at its game-over menu with no save of the host's: it asks for the host's game as it is now (its state says
// "title", so the host sends a snapshot) only when the host's game over or exit fell within our world (`hostEnded`,
// rules::HostEndedInOurWorld: the host is in play in a newer world, or went on after its RETURN TO GAME), never for a
// death of our own alone (coop-rules: the guest can only quit then), and once the host has played on, unpaused, for 2 s
// with a live story or 20 s with a failed one. Not while the host's world is another than the one we were in (`hostLeft`:
// its next load sends its save anyway).
inline bool AskHostGame(bool haveSave, bool hostEnded, bool hostLeft, uint32_t hostPlainMs, uint32_t hostStage)
{
    return !haveSave && hostEnded && !hostLeft && hostPlainMs >= (hostStage < 1000 ? 2000u : 20000u);
}
// Guest whose world the host has left (a load or its title): how long in plain gameplay before it goes back to its title.
// With its own story failed (stage >= 1000 or the game-over bit) its game-over menu may still come, whose SAVE STATUS
// AND QUIT keeps the guest's status (its LOAD GAME saves nothing since 11-23).
inline uint32_t LeaveOldWorldMs(bool storyFailed) { return storyFailed ? 20000u : 1500u; }
// Guest: our game goes from its game-over menu straight back into play (game task 18 -> 3: its story-fail menu's RETURN
// TO GAME, step 9 at 0x14020759D) after the host's world ended within ours (`hostEnded`: rules::HostEndedInOurWorld of
// its last exit, a load or its title): the world we go on in is one the host no longer has, so we leave it as if the
// host had left while we played (g_hostLeftWorld; 11-22 second review: both at story-fail menus, the host's LOAD GAME,
// ours RETURN TO GAME: an old or hybrid world with the host's bank applied). Never a load's way (18 -> 8), and never with
// the host still in our world (its RETURN TO GAME is no exit: we play on together), nor after a rejoin or any load of
// ours (a newer world: an exit of the host's from before it does not count).
inline bool GuestBackInEndedWorld(uint8_t was, uint8_t now, bool hostEnded) { return was == 18 && now == 3 && hostEnded; }

// The partner's death that ends our game too (drcoop.cpp DownedFrame; the owner, 11-22: one death is a game over for both,
// wherever he died): his dead flag on a state that follows one showing him alive in the world. A dead flag with no
// such state before it is no death of the life we see: the first states after his title, a load or a rejoin still
// carry the old Frank's flags (11-22 18:38: the host's game ended 20 ms after "the partner rejoined our game"), and
// so may the first ones of a link. `have`: a state of his at all; `title`: it is his title or game-over menu state.
struct PeerDeath {
    bool alive = false;  // his last state in the world showed him not dead
};
inline bool PeerDeathStep(PeerDeath& s, bool have, bool title, bool dead)
{
    if (!have || title) {
        s.alive = false;
        return false;
    }
    const bool died = dead && s.alive;
    s.alive = !dead;
    return died;
}

// The host's game-over screen (its game task mode 18, 0x140206120) as its WorldTicks show it, by the screen's step (game
// task +0x39): 0 its fade-in (about 3.3 s after a death, 1 s after a story fail in the 11-17 to 11-22 logs), then 1 after a
// death (LOAD GAME, SAVE STATUS AND QUIT) or 2 after a story fail (story bit 0x200 set as the fade ends, 0x14020658A). Only
// step 2's menu has RETURN TO GAME (step 8, set at 0x140206F63, clears bit 0x200 at 0x1402074D7; step 9 goes back to
// gameplay at 0x14020759D): the same world goes on. Kept for the spell at mode 18: the slot list (3), the load (5) and the
// quits (4, 10) say nothing new.
enum class HostOver : uint8_t { None, Unknown, Death, StoryFail };
inline HostOver HostOverStep(HostOver was, uint8_t mode, uint8_t step)
{
    if (mode != 18) return HostOver::None;
    if (step == 1) return HostOver::Death;
    if (step == 2 || step == 8 || step == 9) return HostOver::StoryFail;
    return was == HostOver::None ? HostOver::Unknown : was;
}
// Guest: the host's game over is a death's: its menu at step 1, or its state flagged dead while the step is not known yet
// (the fade-in). Never its story-fail menu.
inline bool HostDied(HostOver over, bool hostFlaggedDead)
{
    return over == HostOver::Death || (over == HostOver::Unknown && hostFlaggedDead);
}
// Guest dead online, waiting for the host's game (drcoop.cpp g_waitHost: the host's death follows ours): what ends the
// wait in our death. The host gone; the host's death (HostDied: never its story-fail menu, whose RETURN TO GAME goes on
// in the same world; 11-22 review: any game task mode 18 ended it); or no follow of the host's for kWaitHostMs (its game
// did not go on), counted from our death (`since`: Dead's stamp) and never while the host sits at its story-fail menu
// (`hostStoryFail`: HostOver::StoryFail), which starts the count over as it leaves. 11-22 second review: that menu counted,
// so a host that sat there 30 s ended our game alone; the host keeps our death meanwhile (SharedDeathFrame) and its
// RETURN TO GAME ends its game with ours, while its LOAD GAME or title takes us out of its world (g_hostLeftWorld).
constexpr uint32_t kWaitHostMs = 30000;
enum class WaitHostEnd : uint8_t { Wait, HostGone, HostDied, NoGoOn };
inline WaitHostEnd WaitHostStep(uint32_t& since, bool connected, bool hostDied, bool hostStoryFail, bool followPending,
                                uint32_t now)
{
    if (!connected) return WaitHostEnd::HostGone;
    if (hostDied) return WaitHostEnd::HostDied;
    if (hostStoryFail || !since) {
        since = now ? now : 1;
        return WaitHostEnd::Wait;
    }
    const uint32_t waited = static_cast<int32_t>(now - since) > 0 ? now - since : 0;
    return waited > kWaitHostMs && !followPending ? WaitHostEnd::NoGoOn : WaitHostEnd::Wait;
}
// Guest: the host died (HostDied) while our Frank plays on in its world, a death of the host's we saw no rise of (we came
// in after it: a rejoin, a load): ours ends too, so the host loads first and our LOAD GAME follows (the owner, 11-22: "I can
// see that P2's game is still going while P1 is dead. It shouldn't be like that ever ... when one dies, both of them die.
// then P1 reloads his save first. Then p2 can load"). `oursEnding`: our death already runs or waits for the host's, or our
// own game is at its game-over screen or a Frank-down event (game task 18 or 6: our own story-fail menu among them). After
// kHostOverGraceMs of it in our play (`inPlay`), counted from the first such frame (11-22 review: a `now | 1` stamp read in
// the same frame wrapped to 4 billion ms on even milliseconds, and the grace never ran).
constexpr uint32_t kHostOverGraceMs = 1500;
struct GuestEnd {
    bool     on = false;
    uint32_t since = 0;
};
inline bool GuestEndsWithHost(GuestEnd& s, bool client, bool connected, bool hostDied, bool oursEnding, bool inPlay,
                              uint32_t now)
{
    if (!client || !connected || !hostDied || oursEnding || !inPlay) {
        s.on = false;
        return false;
    }
    if (!s.on) {
        s.on = true;
        s.since = now;
    }
    if (now - s.since < kHostOverGraceMs) return false;
    s.on = false;
    return true;
}

// The partner's death that ends ours too (PeerDeathStep), kept until our Frank is in play (DownedFrame): it waits
// through a door's load, a scene or a stand-in, and through his game-over menu's title state (his game can reach its menu
// first). 11-22 review: it was dropped at our next player object, and the guest then ended alone, which the owner forbids. It
// is no death of the life we play, and not kept, when our own death already runs or waits (`oursEnding`: on the Day 5
// capture our death made his game's Dead, whose flag came back as a fresh death), our game task is at a load, the title,
// our game-over screen or a Frank-down event (OurLifeEnds: 10-26, a death seen while we loaded killed our next game), our
// arena jeep death runs (`jeep`), or the link is gone. The host's game-over screen ends no life by itself (`host`): at its
// own death's `oursEnding` drops his, and every way out of that menu is a load or the title (8, 0, 255), but its
// story-fail menu has RETURN TO GAME, after which his death ends our game too (11-22 second review: a guest that died
// while the host sat at that menu ended alone). The guest's story-fail menu still drops the host's death: our game ends
// with the host's anyway (GuestEndsWithHost) once we are back in play. A kept death waits out our game-over screen (18)
// whatever `inPlay` says: our Frank may read ready there (MoveState 2, no unload), and the death then ran at the host's
// story-fail menu at once (11-22 third review). Dropped too once he is at his title (`quit`: a title state with no
// rejoin ask or hold, kRejoinAsk / kRejoinHold, which his game-over menu sends while our world goes on): he left the
// game, and there is no game over of both to have (11-22 third review: a dead guest that quit to its title while the
// host sat at its story-fail menu still ended the host's game at its RETURN TO GAME). (His menu's ask for our game,
// AskHostGame, also sends none, but only while we play plainly, where his death was spent at once.)
inline bool OurLifeEnds(uint8_t mode, bool host)
{
    return mode == 8 || mode == 0 || mode == 255 || (mode == 18 && !host) || mode == 6;
}
enum class SharedDeathStep : uint8_t { None, Die, Dropped };
struct SharedDeath {
    PeerDeath peer;
    bool      pending = false;  // his death, waiting for our Frank to be in play
};
inline SharedDeathStep SharedDeathFrame(SharedDeath& s, bool connected, bool have, bool title, bool quit, bool dead,
                                        bool oursEnding, uint8_t ourMode, bool jeep, bool inPlay, bool host)
{
    const bool died = PeerDeathStep(s.peer, connected && have, title, dead);
    const bool notOurs = !connected || quit || oursEnding || jeep || OurLifeEnds(ourMode, host);
    if (died && !notOurs) s.pending = true;
    if (s.pending && notOurs) {
        s.pending = false;
        return SharedDeathStep::Dropped;
    }
    if (!s.pending || !inPlay || ourMode == 18) return SharedDeathStep::None;
    s.pending = false;
    return SharedDeathStep::Die;
}

// A death on the Overtime arena jeep is a shared death (tank design 2.5, the owner's rule of 11-22: one death is a game over
// for both). The death itself goes ahead at once (JeepDeathLatch: nobody can feed a Frank on the jeep): mode 6, whose
// step 0 sends the game to its game-over screen (game task 18) at stage 820 and 830 unless flag 0x189 or 0x541 is set
// (0x140205565: 11-22, mode 6 then 18 28 ms later), so no Frank-down retry runs. The partner learns of it from our
// state's dead flag and dies too (SharedDeathFrame); the host loads first and the guest's LOAD GAME joins its save.
//
// A death of our Frank online (drcoop.cpp Dead): a guest's waits for the host's outcome (g_waitHost: the host's own death,
// or its story going on, as in the Day 5 capture), except on the arena jeep (`arenaJeep`: story bit 0x80000), where the
// host's outcome is its game over: ours goes ahead at once. Without that a guest handed the host's jeep death (its dead
// flag, from mode 6) before the host's game-over tick waited, went down, and its jeep death latch then skipped the wait
// that would have ended it: alive in its jeep while the host sat at its menu.
inline bool DeathWaitsForHost(bool client, bool connected, bool arenaJeep) { return client && connected && !arenaJeep; }
// The dead flag (kStateDead) on our in-world states: our death runs (`bledOut`: Die) or waits for the host's
// (`waitHost`), or our arena jeep death is latched and our game task is in it (`ourMode` 6, the death, or 18, its
// game-over screen). Not on the death's first frame (mode 3: the partner's game sees it a frame later), and never once
// our game task has left those modes for a load (8) or the title (0, 255): a dead flag from the old world must not end
// the partner's new one (11-22: a rejoin's first states still flagged dead ended the host's game).
inline bool SendDeadFlag(bool bledOut, bool waitHost, bool jeepDeath, uint8_t ourMode)
{
    return bledOut || waitHost || (jeepDeath && (ourMode == 6 || ourMode == 18));
}
// An in-world state goes out only with a vital in range (NetFrame; the receiver refuses the rest too). Our Frank's own,
// as read: a death's 0 goes out (AddVital 0x1401F45F0 floors it at 0), so a jeep death is seen with its vital and its
// dead flag (until the tank work its vital was kept at 1 or more, and the partner's game never saw it).
inline bool StateVitalSent(int32_t vital, int32_t vitalMax) { return vitalMax > 0 && vital >= 0 && vital <= vitalMax; }
// Our arena jeep death told to the partner. It reaches our game-over screen about 28 ms after the death, where a guest's
// state turns into a title state (its rejoin ask or AskHostGame): that ends the partner's view of our life without a
// death (PeerDeathStep resets at a title state), and his game would play on. So from our game task's first frame at 6 or
// 18 with the death latched, our in-world states go on, flagged dead (SendDeadFlag), and the title state (and a guest's
// rejoin ask) waits (Telling): at least kJeepTellMinMs, until the partner's state shows his game ending too
// (`partnerEnding`: his dead flag, or the host's game task at 6 or 18; Told), kJeepTellMaxMs at most (Unanswered: the two
// games disagree, and the rejoin ask is the old way back). Ended at once without a link (Gone) or once our game task
// leaves 6 and 18 (a load, the title: Left). Nothing before the latch or after it clears (a new player object): no state
// of this survives the death it tells of. `now`: the frame's one clock read.
constexpr uint32_t kJeepTellMinMs = 1000, kJeepTellMaxMs = 3000;
enum class JeepTell : uint8_t { None, Telling, Told, Unanswered, Gone, Left };
struct JeepTellState {
    JeepTell step = JeepTell::None;
    uint32_t since = 0;  // our game task's first frame at 6 or 18 with the death latched
};
inline JeepTell JeepDeathTell(JeepTellState& s, bool latched, uint8_t ourMode, bool connected, bool partnerEnding,
                              uint32_t now)
{
    if (!latched) {
        s = JeepTellState();
        return JeepTell::None;
    }
    const bool dying = ourMode == 6 || ourMode == 18;
    if (s.step == JeepTell::None) {
        if (!dying) return JeepTell::None;  // (the death's own frame, before mode 6)
        s.step = JeepTell::Telling;         // (Gone below at once without a link)
        s.since = now;
    }
    if (s.step != JeepTell::Telling) return s.step;
    const uint32_t ran = now - s.since;
    if (!connected) s.step = JeepTell::Gone;
    else if (!dying) s.step = JeepTell::Left;
    else if (ran >= kJeepTellMinMs && partnerEnding) s.step = JeepTell::Told;
    else if (ran >= kJeepTellMaxMs) s.step = JeepTell::Unanswered;
    return s.step;
}
// Guest at its game-over menu after its jeep death: its rejoin ask (GuestRejoin, for a host that plays on) waits while
// the death is told, and once told while the host's game still shows it ending (`partnerEnding`, as JeepDeathTell reads
// it): that host has no game to rejoin, and its game-over tick can come after its dead flag (a lost tick: a second
// more). A host that plays on after all (its own retry with flag 0x189: its states alive again) lets the ask go on, as
// after an unanswered tell; one that loads or quits ended its world in ours, which ends the ask anyway (hostEnded).
inline bool JeepTellHoldsRejoin(JeepTell step, bool partnerEnding)
{
    return step == JeepTell::Telling || (step == JeepTell::Told && partnerEnding);
}

// The partner is in our game's world (any area, loading or following, a scene): connected, a state of his that is not his
// title or game-over menu's (a title state), not lost (`lost`: the host's PartnerLostByState, a silence of 30 s outside a
// scene), and for a guest a host that has not left our world (`hostLeft`: g_hostLeftWorld, its title or a load's unload).
inline bool PartnerInWorld(bool connected, bool haveState, bool title, bool lost, bool hostLeft)
{
    return connected && haveState && !title && !lost && !hostLeft;
}
// A Frank at 0 vital who cannot be fed dies at once (the game's own death goes ahead); otherwise he is downed for
// kBleedOutMs. Decided by the partner's state, not by P2 (never-apart plan step 3, 11-22): P2 is removed as soon as his
// state names another area and comes back only after a load, so a Frank downed while a follow was pending, or in his first
// moments after a door, died at once ("no partner here"), which is now a game over for both. A partner in our world in
// any area is enough: the follow and the regroup bring the two together. Never when we bled out already, or he is down too.
inline bool NoRescue(bool partnerInWorld, bool bledOut, bool partnerDown)
{
    return bledOut || partnerDown || !partnerInWorld;
}
// Host: held at its first gameplay after its LOAD GAME or a new world (never-apart step 6, Q3: until 11-22 the host
// roamed alone while the guest picked a slot) while a partner who was in the world we left (`partnerInWorld` as our game
// task left it: `worldExit`, HostExitsWorld) joins this one. Our save goes to him first: the hold starts once the snapshot
// step has run in plain gameplay (`snapshotDue` false: it needs unpaused play) and a save of ours goes out (`haveSave`;
// with none he cannot join, and nothing is held). Then our world holds as for his pause until his fresh state shows him
// loaded in our area (`partnerHere`) after a state away from any world (`partnerAway`: his title or game-over menu, or not
// loaded: a state of his old world in our area number is not him here). A disconnect, or Esc held 3 s (`escHeld`), ends
// it too. A partner at his title or menu as we left (a rejoin, a drop-in join) is not waited for (Q4); the regroup brings
// him once he is in.
// The NEW GAME intro (rules::PartnerInIntro, the owner 11-23) arms it too: while we are on our first visit to the roof our
// intro placed us on (`introRoof`, IntroArrival) and the partner plays his intro (`partnerIntro`), also after a drop-in
// join (a guest whose title opened once our save was here, and who picked NEW GAME) and also once we play there. It ends
// as above; any end on that visit spends the intro's arming (`introDone`, kept until the next world), so Esc held 3 s is
// not undone by the next frame, and so does an intro wait at our loading barrier that ended on this visit
// (`introSpent`, drcoop.cpp g_introWaitSpent: its Esc, his arrival or his leaving). One the intro armed also ends when he
// leaves our world (`partnerInWorld` false: his title, as the loading barrier's intro wait does; Left).
struct LoadHold {
    bool armed = false;    // our world ended with him in it, or his intro armed it
    bool holding = false;
    bool away = false;     // his state left any world since
    bool intro = false;    // armed by his intro (not by our world's end)
    bool introDone = false;  // the intro's arming was spent in this world
};
enum class LoadHoldStep : uint8_t { None, Start, Holding, Arrived, NoSave, Gone, Esc, Left };
inline LoadHoldStep LoadHoldFrame(LoadHold& h, bool worldExit, bool partnerInWorld, bool connected, bool inPlay,
                                  bool snapshotDue, bool haveSave, bool partnerHere, bool partnerAway, bool escHeld,
                                  bool introRoof = false, bool partnerIntro = false, bool introSpent = false)
{
    if (worldExit) {
        h = LoadHold();
        h.armed = connected && partnerInWorld;
        return LoadHoldStep::None;
    }
    if (!h.armed && introRoof && partnerIntro && connected && !h.introDone && !introSpent) {
        h.armed = h.away = h.intro = true;  // (his intro is away from any area)
    }
    if (!h.armed) return LoadHoldStep::None;
    if (partnerAway) h.away = true;
    const bool was = h.holding, arrived = h.away && partnerHere, left = h.intro && !partnerInWorld;
    const bool spent = h.introDone || introRoof;  // (an end on the intro's roof visit)
    if (!connected || arrived || left || (was && escHeld)) {
        h = LoadHold();
        h.introDone = spent;
        if (!was) return LoadHoldStep::None;
        return !connected ? LoadHoldStep::Gone : arrived ? LoadHoldStep::Arrived : left ? LoadHoldStep::Left : LoadHoldStep::Esc;
    }
    if (was) return LoadHoldStep::Holding;
    if (!inPlay || snapshotDue) return LoadHoldStep::None;
    if (!haveSave) {
        h = LoadHold();
        h.introDone = spent;
        return LoadHoldStep::NoSave;
    }
    h.holding = true;
    return LoadHoldStep::Start;
}
// While our Frank waits for the partner (at the loading barrier, or with a follow of his exit pending) nothing may hurt him
// (conductor, 11-22): a loss of vital in that time is given back. The barrier holds the NPC and zombie lines, and a follow
// waits only under a menu, a pause, a scene or a load, so no source of damage is known there: this is the guard should one
// show. A loss to 0 is the downed rule's (NoRescue: the partner is in our world, so 60 s, never dead at once).
// `kept`: the vital kept (-1: not waiting). Returns the vital to set, or -1 to leave it.
// Waiting: at the barrier (`atBarrier`: area setup step 7, our Frank's unit in play or not: 11-22 review, the guard ran
// only in play), or with a follow of his exit pending while we are in play (`inPlay`; it waits only under a menu or pop-up,
// a held world, a scene, a load or an area change of ours, so never in ordinary play); never for a Frank down or dead
// (`down`: downed, bled out, waiting for the host, the arena jeep's death).
inline bool ShieldWaits(bool atBarrier, bool followPending, bool inPlay, bool down)
{
    return (atBarrier || (followPending && inPlay)) && !down;
}
inline int32_t ShieldVital(int32_t& kept, bool waiting, int32_t vital)
{
    if (!waiting) {
        kept = -1;
        return -1;
    }
    if (kept < 0 || vital >= kept) {
        kept = vital;
        return -1;
    }
    return vital > 0 ? kept : -1;
}
// The bleed-out clock of a downed Frank stands still while he is out of play (a door's load, a scene's stand-ins: he stays
// down through them, DownedThroughDoor), as it does for a held world: the time out of play is given back at his first
// frame in play again (the ms returned). `since`: when he left play (0 = in play). Without it a scene longer than his time
// left ended in a death, a game over for both.
inline uint32_t DownedOutOfPlay(uint32_t& since, bool downed, bool inPlay, uint32_t now)
{
    if (downed && !inPlay) {
        if (!since) since = now ? now : 1;
        return 0;
    }
    if (!since) return 0;
    const uint32_t add = downed ? now - since : 0;
    since = 0;
    return add;
}
// A downed Frank stays down through a door or a follow (a new player object with no load, title or game over on the way:
// `worldLeft`), so the partner can still feed him there; until 11-22 the new player object stood him up with 1 vital.
inline bool DownedThroughDoor(bool downed, bool bledOut, bool waitHost, bool worldLeft)
{
    return downed && !bledOut && !waitHost && !worldLeft;
}

// Guest at its own game-over menu (`menuShown`: OverMenuShown, no slot list open) while the host's game is at its game-over
// screen: a save of the host's we hold came before that game over (its next one goes out once its next load plays), so it
// is dropped and LOAD GAME waits (RefuseLoadGame). 11-22 review: a rejoin snapshot held as the host died was loaded again
// and again into a world whose host was dead.
inline bool HostSaveStaleAtOurMenu(bool menuShown, uint8_t hostMode) { return menuShown && hostMode == 18; }

// Rejoin (the owner, 11-22; replaces coop-rules' "a guest whose game ends alone can only quit"): a guest at its own game-over
// menu while the host plays on in the world it was in comes back into the host's game as it is then, by LOAD GAME (any
// slot), with its own character. Its state is a title state the whole time (no Frank: the host's barrier, scenes and
// skips go on without it), with PlayerState.rejoin saying what it wants. A game over that the host's own game over or
// exit shares (`hostEnded`, rules::HostEndedInOurWorld) keeps the older flow (AskHostGame, the host's next load), as does
// a host that left our world (`hostLeft`).
enum class RejoinState : uint8_t { None = 0, Ask = 1, Hold = 2 };  // (the wire's 0, kRejoinAsk, kRejoinHold)
inline RejoinState GuestRejoin(bool atOurMenu, bool connected, bool hostEnded, bool hostLeft, bool haveSave)
{
    if (!atOurMenu || !connected || hostEnded || hostLeft) return RejoinState::None;
    return haveSave ? RejoinState::Hold : RejoinState::Ask;
}
// Host: whether our game can be taken for a partner now (TakeSnapshot, which the partner's game then loads as a save).
// Only in plain gameplay (`mode` 3) with no scene (`scene`: game task 7, a stand-in, the Day 5 capture), not paused,
// not in a section a save never starts in, and with our Frank up (a downed host may be about to end the world). The
// sections: Brock's arena 0xB03 (no save point; the game enters it only through events 0x88 and 0x90, which set up the
// tank fight and the jeep; a death there is a game over, shared since tank step 1, and those events come back as mode 6's
// retry only with flag 0x189 or 0x541) and the event stages 0x800-0x8FF (cutscene sets).
// The rest, the tunnels b00-b02 (save points there) included, loads from a save as from a door.
enum class RejoinHold : uint8_t { None, NotInPlay, Paused, Section, Down };
inline bool RejoinSection(uint16_t area) { return area == 0xB03 || (area >= 0x800 && area <= 0x8FF); }
inline RejoinHold HostRejoinHold(uint8_t mode, bool scene, bool paused, bool down, uint16_t area)
{
    if (mode != 3 || scene) return RejoinHold::NotInPlay;
    if (paused) return RejoinHold::Paused;
    if (RejoinSection(area)) return RejoinHold::Section;
    if (down) return RejoinHold::Down;
    return RejoinHold::None;
}
// The partner is settled in another area of our world: a fresh state (`fresh`), his area loaded (kStateLoaded), not in
// a scene, not dead, an area number (not his title), and not ours.
inline bool SettledElsewhere(bool inWorld, bool fresh, bool loaded, bool scene, bool dead, uint16_t area, uint16_t ours)
{
    return inWorld && fresh && loaded && !scene && !dead && area < 0x1000 && area != ours;
}
// Host: a partner settled elsewhere (SettledElsewhere) for kRegroupMs while we play in our area is pulled here (JoinPull:
// beside our Frank), at most once per kRegroupEveryMs (never-apart step 4, 11-22: 6 s until then). Not while an exit of
// ours goes out fresh (the pull would take its place: the partner follows that one), nor with an exit of his pending here
// (we follow it), nor into or out of a section a Frank enters only through its events (RejoinSection: Brock's arena and
// the event stages; the tank battle is its own work).
constexpr uint32_t kRegroupMs = 1500, kRegroupEveryMs = 10000;
inline bool RegroupDue(bool settledElsewhere, uint32_t apartMs, uint32_t sinceLastMs, bool weInPlay, bool freshOwnExit,
                       bool followPending, uint16_t ourArea, uint16_t partnerArea)
{
    return settledElsewhere && apartMs >= kRegroupMs && sinceLastMs >= kRegroupEveryMs && weInPlay && !freshOwnExit &&
           !followPending && !RejoinSection(ourArea) && !RejoinSection(partnerArea);
}
// Guest: the host settled elsewhere for kCatchUpMs while we are in play with nothing on the way (`followPending`: an exit
// of the host's waiting here; an area request of ours is no play): we go to it, beside the host (never-apart step 4: two
// doors taken at once, a story event only one game played, an exit the host never got; the host's world decides, Q5).
// Settled in its game (`hostMode`, `hostStep`: its WorldTick, HostSettledMode): its gameplay (3), or held at its own
// loading barrier (2 at the area's setup step 7, the only step of mode 2 whose state reads loaded; 11-22 second review:
// any step of mode 2 counted, so a state from before a door's load, still under 2 s old, took us to the area the host
// was leaving). 11-22 review: only 3 counted, so a host that its
// story event moved, held at its barrier for us while our twin of that event was blocked, waited until Esc. A story start
// of the host's waiting here (`hostStartWaits`: our twin of its event) holds the catch-up: it takes us there with its
// scene, the catch-up without it (the start is then dropped: its scene is skipped here). Held until the start has waited
// kCatchUpStartWaitMs while our follow could go (`startFreeMs`, rules::StartFreeMs, from the newest start's arrival: no
// menu, pop-up, held world or pause hold of ours, which block the
// start and the follow alike, so going earlier would only lose the scene; then the start waits on a refusal of our
// game's, or our Frank). 10 s: as long as the host's barrier waits before its screen offers Esc held 3 s (drcoop.cpp
// kBarrierEscHintMs), so a start only a little late still plays, and one that does not come no longer holds the host
// on black for the start's 120 s life.
// Not while the host is in the area that an exit of ours sent to it left, until the host's state has shown that exit's
// target (`hostFollowsOurs`: it follows the exit, whatever its age; a story event's or a load's area change is never
// sent, so it never holds the catch-up), nor into or out of a section (RejoinSection).
constexpr uint32_t kCatchUpMs = 2000, kCatchUpStartWaitMs = 10000;
inline bool HostSettledMode(uint8_t hostMode, uint8_t hostStep) { return hostMode == 3 || (hostMode == 2 && hostStep == 7); }
inline bool GuestCatchUp(bool settledElsewhere, uint8_t hostMode, uint8_t hostStep, uint32_t forMs, bool weInPlay,
                         bool followPending, bool hostStartWaits, uint32_t startFreeMs, bool hostFollowsOurs,
                         uint16_t hostArea, uint16_t ourArea)
{
    return settledElsewhere && HostSettledMode(hostMode, hostStep) && forMs >= kCatchUpMs && weInPlay && !followPending &&
           (!hostStartWaits || startFreeMs >= kCatchUpStartWaitMs) && !hostFollowsOurs && !RejoinSection(hostArea) &&
           !RejoinSection(ourArea);
}
// Guest: how long the host starts waiting here (`waits`) have had our follow free to go (`free`: in play, no menu,
// pop-up, held world or partner's pause hold; 11-22 second review: the pause hold blocks the start but not the follow,
// so a 10 s host pause dropped it), counted from the newest start's arrival (`joined`: a count of host starts taken in;
// a start that joins the list gets its own 10 s). `now` is the frame's own clock read (a second read wrapped, 11-22).
struct StartFree {
    uint32_t since = 0;   // 0 = not counting
    uint32_t joined = 0;  // `joined` as the count began
};
inline uint32_t StartFreeMs(StartFree& s, bool waits, bool free, uint32_t joined, uint32_t now)
{
    if (!waits || !free) {
        s.since = 0;
        return 0;
    }
    if (!s.since || joined != s.joined) {
        s.since = now ? now : 1;
        s.joined = joined;
    }
    return static_cast<int32_t>(now - s.since) > 0 ? now - s.since : 0;
}
// Host: a partner that asks to rejoin (a fresh title state with Ask) gets a snapshot at the next moment HostRejoinHold
// allows, one at a time: not while our save is still going out (`sending`), and at most one every kRejoinSnapMs (its
// title state says it holds the save only up to a second after the blob is in).
constexpr uint32_t kRejoinSnapMs = 10000;
inline bool RejoinSnapDue(bool asked, bool sending, uint32_t sinceLastMs) { return asked && !sending && sinceLastMs >= kRejoinSnapMs; }
// Guest holding the host's game at its menu (a rejoin save): it no longer shows that game as it is once the host's world
// ended (`hostMode` 18, 8 or 255) or the host plays in another area than the save's (`sameArea` false, from a fresh state
// of the host's in an area, `hostInArea`; a save whose area name was not read, `saveKnown` false, counts only the world's
// end). Then it is dropped and asked for again. Never while our slot list is open or our load runs (`listOpen`): a load
// from the list reads the save.
inline bool RejoinSaveStale(bool listOpen, bool saveKnown, bool hostFresh, bool hostInArea, bool sameArea, uint8_t hostMode)
{
    if (listOpen) return false;
    if (hostMode == 18 || hostMode == 8 || hostMode == 255) return true;
    return saveKnown && hostFresh && hostInArea && !sameArea;
}
inline const char* RejoinHoldWhy(RejoinHold h)
{
    return h == RejoinHold::NotInPlay ? "not in plain gameplay (a scene, a load or a menu)"
           : h == RejoinHold::Paused  ? "paused"
           : h == RejoinHold::Section ? "in a section a save never starts in (Brock's arena or an event stage)"
           : h == RejoinHold::Down    ? "our Frank is down"
                                      : "ready";
}
// Our game-over menu's step (game task +0x39, 0x140206120): 0 its fade-in, 1 the menu (2 after a story fail), 3 LOAD
// GAME's slot list, 5 the load picked there (11-22 host log: 3, 5, then game task 8 a second later), 4 SAVE STATUS AND
// QUIT, 10 QUIT WITHOUT SAVING. Shown: the menu itself, no list open and no load under way (a held save may go stale
// only then). Loading: the list or the load from it (a rejoin save there is what our next world starts from).
inline bool OverMenuShown(uint8_t step) { return step <= 2; }
inline bool OverMenuLoading(uint8_t step) { return step == 3 || step == 5; }
// Guest at its game-over menu, connected, with no save of the host's here: LOAD GAME (step 3 of game task +0x39) goes
// back to the menu before its slot list opens (sub-step +0x3A 0 or 1; sub-step 1 opens the list, 0x1402058E0), as the
// list's own cancel does (sub-step 4: step 1, or 2 after a story fail; sub-step 0). The list would show no slots
// (OwnSlotsHidden), and is assumed to read its slots only as it opens. The press saves nothing (the owner, 11-23: no forced
// guest save at a game over).
inline bool RefuseLoadGame(bool client, bool haveSave, uint8_t step, uint8_t sub)
{
    return client && !haveSave && step == 3 && sub <= 1;
}
// The story-fail screen is one screen for both games (the owner, 11-22: "the story failed screen should also be synced"): the
// host's choice at its menu is the guest's too. The guest follows it from the host's WorldTicks (`over`: HostOverStep,
// `hostMode`): AtMenu while the host's story-fail menu is up (its slot list and load among it); Returned once the host
// went from there straight back to play (18 -> 3: its RETURN TO GAME, the same world; any other mode first is taken for
// a load, also a RETURN TO GAME whose mode 3 tick was skipped, which HostTickExitsWorld counts as no exit: a guest in
// play then plays on, one at its own menu rejoins by LOAD GAME); None again at the host's next
// game-over screen of any kind, its load or title (8, 0, 255), the end of our world (`ourWorldEnds`: our game task at 8,
// 0 or 255), our own way back to play from our menu (`weReturned`: ours 18 -> 3), or kStoryFailFollowMs of our plain play
// since the host returned (`playedMs`): a menu of ours coming later is another story fail's, and waits (its own spell).
// (Our game normally shows its own story-fail menu: it runs its case timers on the host's clock and timer, ApplyWorld,
// and reaches the end first by the lead it is given; a pop-up or our hold keeps it from it for a while.)
constexpr uint32_t kStoryFailFollowMs = 20000;
enum class HostFail : uint8_t { None, AtMenu, Returned };
inline HostFail HostFailStep(HostFail was, HostOver over, uint8_t hostMode, bool ourWorldEnds, bool weReturned,
                             uint32_t playedMs)
{
    if (ourWorldEnds) return HostFail::None;
    if (over == HostOver::StoryFail) return HostFail::AtMenu;
    if (over != HostOver::None || hostMode == 8 || hostMode == 0 || hostMode == 255) return HostFail::None;
    if (was == HostFail::AtMenu) return hostMode == 3 ? HostFail::Returned : HostFail::None;  // (18 -> 4: a load)
    if (was == HostFail::Returned && (weReturned || playedMs >= kStoryFailFollowMs)) return HostFail::None;
    return was;
}
// Guest in play (game task 3) while the host sits at its story-fail menu: our world holds as for the host's pause
// (PauseFrame), so ours does not play on while the host chooses. Not once the host's world is not ours (`hostLeft`).
inline bool StoryFailHold(bool client, bool connected, HostFail host, bool hostLeft)
{
    return client && connected && host == HostFail::AtMenu && !hostLeft;
}
// Guest at its own story-fail menu (game task 18, `step` +0x39 2, `sub` +0x3A; 0x140206120: the choice at sub 1,
// 0x140206F49, writes step 3 LOAD GAME, 8 RETURN TO GAME or 4 SAVE STATUS AND QUIT), connected: RETURN TO GAME is the
// host's to pick. Once the host has returned (HostFail::Returned) our menu is driven to it (Return: step 8, sub 0, as
// its own choice writes it); our own pick of it before then goes back to the menu (Refuse: step 2, sub 0, as
// RefuseLoadGame does), so the guest waits for the host's choice there, also when the host's game shows no such menu at
// all. LOAD GAME is held by RefuseLoadGame until the host's save is here (its load, or its game for a rejoin); SAVE
// STATUS AND QUIT stays ours. Disconnected, the menu is ours again (Own).
enum class OurFailMenu : uint8_t { Own, Wait, Return, Refuse };
inline OurFailMenu OurFailMenuStep(bool client, bool connected, uint8_t step, uint8_t sub, HostFail host)
{
    if (!client || !connected) return OurFailMenu::Own;
    if (host == HostFail::Returned) return step == 2 && sub == 1 ? OurFailMenu::Return : OurFailMenu::Own;
    if (step == 8) return OurFailMenu::Refuse;
    return step == 2 ? OurFailMenu::Wait : OurFailMenu::Own;
}
// Guest, at its first gameplay after a rejoin's load: placed beside the host (with full vital) once the host's fresh state
// shows it in our area and up, within kRejoinPlaceMs; later, or the host elsewhere, the host's regroup brings us.
constexpr uint32_t kRejoinPlaceMs = 15000;
enum class RejoinPlace : uint8_t { Wait, Place, GiveUp };
inline RejoinPlace RejoinPlaceStep(uint32_t sinceMs, bool hostHere, bool hostDead)
{
    if (sinceMs >= kRejoinPlaceMs) return RejoinPlace::GiveUp;
    return hostHere && !hostDead ? RejoinPlace::Place : RejoinPlace::Wait;
}
// The host's game task mode change that ends the world the guest is in: 8 (unload: a load or the title) or 255 (its
// title), or leaving its game-over menu (18) for anything but gameplay (a load whose mode 8 tick did not reach us).
// Not 18 itself: after a story fail its menu offers RETURN TO GAME (18 -> 3, the same world).
inline bool HostExitsWorld(uint8_t was, uint8_t now)
{
    return now != was && (now == 8 || now == 255 || (was == 18 && now != 3));
}
// The same for the host's WorldTicks as the guest takes them (`wasStep`: the step of the tick before, game task +0x39),
// which can skip one: the session keeps only the newest tick of a frame, and a tick can be lost. Its RETURN TO GAME then
// reads 18 -> 4 or 7 (a door or a scene right after it), and was counted as a load (11-22 third review: the guest went
// to its title while the host played on). The game-over screen (0x140206120) leaves its world only by mode 8, from step
// 5 (LOAD GAME's pick 3 -> 5, 0x140207179; QUIT WITHOUT SAVING 10 -> 5, 0x140206B80) or 6 (SAVE STATUS AND QUIT 4 -> 6,
// 0x1402071DF), and goes back to play only from step 9 (8 -> 9 -> mode 3, 0x14020759D). So after a tick at its
// story-fail menu (2) or its RETURN TO GAME (8, 9) only 8, 255 or 0 is an exit; a load from the menu shows steps 3 and
// 5 first, each sent as it comes and step 3 again each second while the slot list is open.
inline bool HostTickExitsWorld(uint8_t was, uint8_t wasStep, uint8_t now)
{
    const bool returning = was == 18 && (wasStep == 2 || wasStep == 8 || wasStep == 9);
    return HostExitsWorld(was, now) && (!returning || now == 8 || now == 255 || now == 0);
}
// Host: our own world as a count of HostExitsWorld steps of our game task mode (`world`, every frame, with or without a
// partner), and that count at our last gameplay frame (`played`). Between our exit from a world and our first gameplay in
// the next, world != played: nothing the partner sends then belongs to our next world (its own next world begins after
// ours: it loads our save, which goes out once we play). It starts between worlds (none played yet). 11-19 review: a
// partner flag that came between our exit and our next gameplay was kept under the new world's number and applied there;
// a queen give queued during our game over was applied to the save we loaded next (3 given -> 9).
struct HostWorld {
    uint32_t world = 1, played = 0;
    uint8_t  mode = 255;
};
inline void HostWorldFrame(HostWorld& w, uint8_t mode)
{
    if (HostExitsWorld(w.mode, mode)) ++w.world;
    w.mode = mode;
    if (mode == 3) w.played = w.world;
}
inline bool HostBetweenWorlds(const HostWorld& w) { return w.world != w.played; }
// Host: a partner's flag change as it arrives (PartnerFlagStep for one kept): one that comes between our worlds is the
// old world's and is dropped at once (DropWorld); otherwise it is the world's we are in, applied or kept under its number.
inline PartnerFlag PartnerFlagArrives(uint8_t mode, bool partnerFresh, const HostWorld& w)
{
    return HostBetweenWorlds(w) ? PartnerFlag::DropWorld : PartnerFlagStep(mode, partnerFresh, w.world, w.world, 0);
}
// An ending's screens, which carry no Frank: the staff roll (game task 16), the results (15) and the screen after the
// Overtime ending (14).
inline bool EndingScreen(int mode) { return mode == 14 || mode == 15 || mode == 16; }
// Host: a partner still connected whose states stopped for 30 s has left our world (its game sends none: hung, or a long
// load), and its next load starts from our game as it is then. Not when its last state was in a scene (`lastInScene`,
// kStateCutscene: its game then shows an ending's screens, or loads on from the scene), nor while our own game is at an
// ending's screens (our game cannot be taken as it is there: the save we loaded long ago would go). 11-18, Ending C's
// results and Ending A's staff roll: 30 s in, we sent that old save and the guest showed "The host loaded a save".
inline bool PartnerLostByState(bool haveState, uint32_t silentMs, bool lastInScene, int ourMode)
{
    return haveState && silentMs >= 30000 && !lastInScene && !EndingScreen(ourMode);
}
// Guest: what a host save that arrives in our game asks of the player (not at our title or game-over menu, nor a rejoin
// or a reconnect's same world). `leave`: the host left our world for it; `afterGap`: it came after a long link gap. At our
// own ending's screens with no exit of the host's seen it is no load of the host's (the host took our silence there for a
// lost partner): nothing to reload.
// Nor when the save is the world we play (`sameWorld`, HostSaveIsOurWorld): 12-06 at Ending A -> Overtime the host's game
// read its save slot as a load does (a shared start) while the guest followed it into Overtime in the same world, and
// the guest was told to reload (item 55).
enum class HostSaveNote : uint8_t { Leave, AfterGap, Reload, None };
inline HostSaveNote HostSaveNotice(bool leave, bool afterGap, int ourMode, bool sameWorld)
{
    if (leave) return HostSaveNote::Leave;
    if (afterGap) return HostSaveNote::AfterGap;
    return EndingScreen(ourMode) || sameWorld ? HostSaveNote::None : HostSaveNote::Reload;
}
// The host's save is the world we play: its area is ours (the save's 4-character area name, `sameArea`) and its clock
// (1/30 s, +360 a real second) is within kSaveSameClock of ours either way (the save's way here and a load's seconds).
constexpr uint32_t kSaveSameClock = 10800;  // 6 game minutes = 30 real seconds
inline bool HostSaveIsOurWorld(bool sameArea, uint32_t saveClock, uint32_t ourClock)
{
    const uint32_t d = saveClock > ourClock ? saveClock - ourClock : ourClock - saveClock;
    return sameArea && d <= kSaveSameClock;
}
// Guest, the same case: the host left our world for that save (`leave` above) when an exit of its fell in our world
// (`hostExitMs`, HostTickExitsWorld), or, as a backstop, when its game over did (`hostOverMs`: its game task went to 18,
// 8 or 255). The backstop catches an exit whose ticks were lost (18 at its menu or RETURN TO GAME, then a mode other than
// 3, 8, 255 or 0: HostTickExitsWorld cannot call that an exit; 11-23 review, finding 3), which let the host's new clock
// and stage land in our old world. A story fail's RETURN TO GAME stays in the same world, and the save the host sends
// on a join is no load: not after a long link gap (`afterGap`: its own notice asks for a reload already) nor at our
// ending's screens (HostSaveNotice: no load of the host's). Nor once the host was seen back in play from that game over
// (`hostReturnMs`: HostFailStep became Returned; 0 none): its next save in that world sent us to the title (review of
// 11-23, finding 2). A game over after the return counts again.
inline bool HostSaveLeavesWorld(uint32_t hostExitMs, uint32_t hostOverMs, uint32_t hostReturnMs, uint32_t worldMs,
                                bool afterGap, int ourMode)
{
    if (HostEndedInOurWorld(hostExitMs, worldMs)) return true;
    const bool returned = hostReturnMs && hostOverMs && static_cast<int32_t>(hostReturnMs - hostOverMs) >= 0;
    return !afterGap && !EndingScreen(ourMode) && !returned && HostEndedInOurWorld(hostOverMs, worldMs);
}

// The loading barrier (drcoop.cpp HoldForPartner) at step 7 of our area's setup: what the partner's latest state means.
// `inWorld`: the partner is in our world (PartnerInWorld: not at his title or game-over menu, not lost, a guest's host
// still in our world); his last state counts however old (never-apart step 1, 11-22: a state over 2 s old gave None,
// and his states stop while his own area loads, so a slow load ended the wait after about 2 s with him still on his way).
// `from`: the area this load left, the area number when our unload began
// (0xFFFF: none yet); a reload of the area itself (an event's placement reload, 0x401 -> 0x401) leaves from == area, so the
// area we came from before it is not waited on (11-18: the guest's own event reloaded 0x401 and it held 30 s for a host
// playing on in 0x400). `byLoad`: our area came from a save load (game task mode 4 straight after 8, 18, 0 or 255).
enum class Barrier : uint8_t {
    None,       // nothing to wait for: the partner is elsewhere, down for good, or not in our world
    Loaded,     // the partner is in this area and has loaded it
    Coming,     // wait: the partner is in this area and still loading, or in the area this load left (a door's follower)
    AfterLoad,  // no wait: the partner is in the area we left (a host: or in ours, of the world we left), but our area
                // came from a save load (it loads our save first, which goes out once we play: 11-18 every game-over
                // LOAD GAME held the host's new world 30 s)
    Reloaded,   // no wait: our area was reloaded in place (not by a save load) and the partner is in another one
    OwnEvent,   // no wait: a story event only our game plays moved us, and the partner plays on in the area we left
    Intro,      // wait: our NEW GAME's intro placed us on the roof and the partner still plays his (IntroArrival)
};
// The NEW GAME helicopter intro is not synced (the owner, 11-23): each game plays the prologue, event 0 (the helicopter
// photo ride and the landing, about 5 minutes; steps clock, evm01, the photo function step, evm02_1, evm02_2, clock,
// then its placement on the roof, area 0x11F), on its own. All that time its game has no area loaded (CurrentArea
// 0xFFFF, the 11-01 guest log), so the states it sends (the cutscene state, no Frank) name area 0 (the debug Scroll
// Test Room, never played) with kStateCutscene and without kStateLoaded. The first time a Frank stands on the roof
// that way (`areaEvent`: the event behind our area change, WatchExits) while the partner is still in his intro, he
// waits for him (Barrier::Intro at the loading barrier; the host's load hold in play, LoadHoldFrame's `introRoof`), with
// "Waiting for partner to finish intro..." (on-screen text 80), the usual timer and Esc held 3 s as the way out.
constexpr uint16_t kIntroEvent = 0, kIntroRoof = 0x11F;
inline bool IntroArrival(uint16_t areaEvent, uint16_t area) { return areaEvent == kIntroEvent && area == kIntroRoof; }
// Guest: the host's start of the intro is never played in our game (12-01 guest log, 21:18:04: the guest loaded the
// host's roof save and the host's queued start then ran the whole intro again in that world, over its 12:00 clock and
// story stage); our own NEW GAME plays ours. Its twin match stays (a twin of ours drops it as played).
inline bool HostStartPlaysHere(uint16_t id) { return id != kIntroEvent; }
// Guest: the host's save that comes while our own NEW GAME intro runs (`ownIntro`: our game asked for the intro, and
// `worldLoading`: no gameplay since our title) is judged at our first gameplay, on the roof, where our area and clock
// can be compared with it (HostSaveIsOurWorld); in the intro our game has no area, and it read as another world
// ("reload any slot to match it").
inline bool HostSaveWaitsForOurIntro(bool ownIntro, bool worldLoading) { return ownIntro && worldLoading; }
inline bool PartnerInIntro(bool inWorld, bool scene, bool loaded, uint16_t peerArea)
{
    return inWorld && scene && !loaded && peerArea == 0;
}
// `ownEvent`: our area change was a story event's that the partner's game does not play (WatchExits: the guest's own
// start outside gameplay that no host start has matched, a Frank-down event, one never sent). Such an event's start
// loads its end area and plays the scene there, and the barrier runs at its end placement's setup: a partner in the area
// we left is coming only while it plays a scene itself (`peerScene`, kStateCutscene: its game plays an event too). 11-18
// and 11-19: the guest's 0x84 alone ended with "waiting for the partner (in area 400)" for the full 30 s while the host
// played on there. An event both games play (the host's start, our twin a host start matched) waits as for a door.
// (Since 11-22 a guest that such an event moved goes back to the host once it plays there: GuestCatchUp; the host's world
// decides, never-apart Q5.)
// "Only ours" is known only once no host start has matched our twin for kOwnEventGraceMs since we started it
// (`ownEventUnmatchedMs`): until then it waits as for a door (the host's start of the same scene can be on its way: its
// trigger row waits on a flag, a line, a blocked moment), and the wait ends as soon as that time is up unmatched.
// `host`: ours is the host's game. After its own save load no state of the partner's can be of this world yet (our save
// goes out once we play, and his LOAD GAME waits for it), so a partner in our area number is in the world we left too:
// no wait at all (11-22 review: a guest at its story-fail menu in that area number, its state not loaded, held the host's
// black screen with no time limit while the guest's LOAD GAME waited for the host's save). A guest's save load is the
// host's save, the host already plays: a host here and not loaded is loading this area, and is waited for.
// The loading barrier's intro wait, for the host's load hold (LoadHoldFrame's `introSpent`): once a wait that read
// Intro at any frame has ended, whatever ended it (his arrival, Esc held 3 s, his leaving our world, the setup left), the
// intro does not hold us again on that roof visit. Each barrier frame gives whether the barrier still waits after it and
// whether it read Intro; a new area request or a new world clears it (IntroWaitMark{}).
struct IntroWaitMark {
    bool seen = false;   // the wait under way read Intro
    bool spent = false;  // such a wait ended on this visit
};
inline void IntroWaitStep(IntroWaitMark& m, bool waiting, bool intro)
{
    if (waiting && intro) m.seen = true;
    if (!waiting && m.seen) {
        m.seen = false;
        m.spent = true;
    }
}
// `introArrival`: our area is the NEW GAME's roof, placed there by our own intro (IntroArrival). A partner still in his
// intro (PartnerInIntro: a scene with no area) is waited for (Intro) before any other reading of his state; one at his
// title is not in our world (None), and one on the roof is Loaded there as for a door.
constexpr uint32_t kOwnEventGraceMs = 3000;
inline Barrier LoadBarrier(bool inWorld, bool loaded, bool dead, uint16_t area, uint16_t peerArea, uint16_t from, bool byLoad,
                           bool ownEvent = false, bool peerScene = false, uint32_t ownEventUnmatchedMs = 0xFFFFFFFFu,
                           bool host = false, bool introArrival = false)
{
    if (!inWorld) return Barrier::None;
    if (introArrival && PartnerInIntro(inWorld, peerScene, loaded, peerArea)) return Barrier::Intro;
    const bool there = peerArea == area;
    if (host && byLoad) return there || peerArea == from ? Barrier::AfterLoad : Barrier::None;
    if (there && loaded) return Barrier::Loaded;
    if (!there && from == area) return byLoad ? Barrier::None : Barrier::Reloaded;
    const bool left = !there && peerArea == from;  // (in the area this load left)
    if (left && byLoad) return Barrier::AfterLoad;
    if (left && ownEvent && !peerScene && ownEventUnmatchedMs >= kOwnEventGraceMs) return Barrier::OwnEvent;
    if (dead) return Barrier::None;
    return there || left ? Barrier::Coming : Barrier::None;
}
// At the barrier, an exit of the partner's pending that our game takes (a guest takes the host's from any area, and its
// pulls; a host only one from the area it is in, TryFollowExit) to another area than this one: we do not wait for him
// here, since our follow takes us to him. The host's exit wins two taken at once (never-apart step 5): the area starts
// with its NPC and zombie lines still held, and the follow goes on its first frame of play.
inline bool BarrierFollowFirst(bool host, bool pending, uint16_t fromArea, uint16_t toArea, uint16_t here)
{
    return pending && toArea != here && (!host || fromArea == here);
}
// The wait at the barrier has no time limit while the partner is coming (never-apart step 1, 11-22; until then it gave up
// after 30 s and played the area alone). It ends when he has loaded here, when he is not coming (elsewhere, dead, not in
// our world: his title or game-over menu, lost, gone), at a story event only ours (OwnEvent), or when Esc was held 3 s
// (`escHeld`, HostGoneEscHeld's count: the way out of a partner's game that never comes; we go on without him and the
// regroup brings him). "Lost" is the host's alone (PartnerInWorld's `lost`: the guest's states stopped for 30 s outside
// a scene), so a hung but connected guest holds the host's barrier 30 s; a guest's barrier waits for a hung host until
// Esc or a disconnect. A partner still in his NEW GAME intro (Intro) is waited for the same way: the wait ends when he is
// on the roof (Loaded), not in our world (NotComing), or by Esc.
enum class BarrierEnd : uint8_t { Wait, Loaded, OwnEvent, NotComing, Esc };
inline BarrierEnd BarrierWaitStep(Barrier b, bool escHeld)
{
    if (b == Barrier::Loaded) return BarrierEnd::Loaded;
    if (b == Barrier::OwnEvent) return BarrierEnd::OwnEvent;
    if (b != Barrier::Coming && b != Barrier::Intro) return BarrierEnd::NotComing;
    return escHeld ? BarrierEnd::Esc : BarrierEnd::Wait;
}

// Guest (RelayFlags): a change our own game made to a flag is news for the host unless the flag is never the host's
// (`local`: our own scene, time card or door; `hostDecides`: the host's tank's), a notice or case page shown here
// (`notice`), a story event's that the host's events set in both games (`eventFlag`: not one of the Frank-down event our
// own game played), or one that changes too often to sync (`transient`).
inline bool OwnFlagNews(bool local, bool hostDecides, bool notice, bool eventFlag, bool transient)
{
    return !local && !hostDecides && !notice && !eventFlag && !transient;
}
// Guest (RelayFlags): our own change that is news stays pending until the host's bank has it. Seen while together with
// the host (`apartMs` 0) it goes (after 2 s, again every 10 s). Seen while apart (`apartMs`, a nonzero stamp: the host in
// another area or not in play, its states stale or not come yet) it waits up to kApartFlagMs for us to be `together`,
// then goes as one seen together. 5 s: the host's ordinary area change keeps us apart about 1.2 s (game task 4/1/2:
// 1.10-1.21 s in the 11-18 logs), its state may name its old area 2 s more (the age limit), and a guest that follows it
// through a door loads about 1.2 s itself (the host's barrier waits for it); a guest that stays apart longer is in its own
// area's business. Only once we have been together in this world (`beenTogether`): before that our game runs its own
// story (a load before the host's pull, our own New Game intro). Never into another world (the 11-09 bug: our old world's
// flags reached the host's new one): dropped as soon as the host left our world (`hostLeft`) or our world is not the one
// it was seen in (`world` against `worldNow`: when our first gameplay after a load began), seen apart or together.
// Since 11-22 the two Franks are apart only for the loading seconds (never-apart: the barrier, the follow, the regroup
// and the guest's catch-up), so RelayFlags logs a DropApart as an anomaly.
constexpr uint32_t kApartFlagMs = 5000;
enum class OwnFlag : uint8_t { Go, Wait, DropHostLeft, DropOtherWorld, DropNotYet, DropApart };
inline OwnFlag OwnFlagFate(uint32_t apartMs, uint32_t world, uint32_t worldNow, bool hostLeft, bool together,
                           bool beenTogether, uint32_t now)
{
    if (hostLeft) return OwnFlag::DropHostLeft;
    if (world != worldNow) return OwnFlag::DropOtherWorld;
    if (!apartMs) return OwnFlag::Go;
    if (!beenTogether) return OwnFlag::DropNotYet;
    if (now - apartMs > kApartFlagMs) return OwnFlag::DropApart;
    return together ? OwnFlag::Go : OwnFlag::Wait;
}
inline const char* OwnFlagDropWhy(OwnFlag f)  // (null: not a drop)
{
    switch (f) {
    case OwnFlag::DropHostLeft: return "the host left our world";
    case OwnFlag::DropOtherWorld: return "our game is in another world now";
    case OwnFlag::DropNotYet: return "not together with the host in this world yet";
    case OwnFlag::DropApart: return "not together with the host within 5 s";
    default: return nullptr;
    }
}
// Guest (ApplyFlags): the host's bank folds only the bits it sets into RelayFlags' baseline when RelayFlags scanned our
// bank in the frame before this one (`scanFrame`, 0 = it did not: a load, a scene, a menu, our Frank not ready), so the
// baseline holds every change of our game but its one update since; else the whole bank is copied (after a load or a
// scene). By frame, not time: an area change took 1.10-1.21 s in the 11-18 logs, about the 1000 ms window used before
// (b4903d4), and a frame over 1 s turned the fold off.
inline bool FoldHostBank(bool haveHost, bool atPopulate, uint64_t scanFrame, uint64_t frame)
{
    return haveHost && !atPopulate && scanFrame && scanFrame + 1 == frame;
}
// Guest (ApplyFlags after a fold): our own game's changes since RelayFlags' last scan that it will take for news: bits
// where our bank (`mine`) differs from the baseline (`base`) and from the host's bank (`host`: the same value is none
// for the host), whose change is news (`news(i)`, rules::OwnFlagNews). How many; `*first` the lowest (-1: none).
template <class News>
inline int OwnNewsKept(const uint8_t* mine, const uint8_t* base, const uint8_t* host, int bits, News news, int* first)
{
    int n = 0;
    *first = -1;
    for (int i = 0; i < bits; ++i) {
        const int b = i >> 3, k = i & 7;
        if (!(((mine[b] ^ base[b]) >> k) & 1) || !(((mine[b] ^ host[b]) >> k) & 1) || !news(i)) continue;
        if (!n++) *first = i;
    }
    return n;
}

// An item that left our Frank's hand and that another unit points at (WatchOwnDrop's holder check): it holds the item
// only in its hand slot +0x1230 (off::HeldItem), where the one logged trade put it ("gave item 45 to uNpc83 at
// +0x1230", twice) and where a zombie holds one (ZombieHeldItem). Every other field is no hold. The logged ones were all
// on zombies and all after a hit: +0x1150..+0x116F (four hit-source slots 0x14014B520 scans for the item among its
// attackers; seen on zombies only), +0x1638 (that scan's result, kept by the zombie update after the hit), +0x16D0 and
// +0xDD8 (unverified: items 4 and 101); 11-24: the let-go lawnmower was booked "given to uEm00 (+0x1638)" and the
// guest never heard of the put-down. The other fields the game stores a unit's items in (+0x13E8, +0x1578, +0x1580,
// +0x17F0: psychopaths' callers of 0x140075470) hold items that unit made itself, never one from a Frank's hand.
constexpr size_t kUnitHandField = 0x1230;
inline bool ItemHoldField(size_t field) { return field == kUnitHandField; }
// A Frank's behaviour state (rno) before his hand is emptied by us: an item action (mode 1: a swing, an aim, a use)
// reads the hand's joints with no check, so he stands first (mode 0 action 0 step 0); any other state is kept.
inline uint32_t RnoForEmptyHand(uint32_t rno) { return (rno & 0xFF) == 1 ? 0 : rno; }

// The items a Frank pushes (lawnmower 0x46 in weapon action 0x2F; shopping carts 2 and 0xA6 in 0x30): the push lets
// go of them only into the world (its step 4, 0x1401F74E0 -> the release 0x140075100), never into another's hand,
// so leaving the hand from that action (mode 1: a weapon action) is a put-down.
inline bool PushedItem(uint16_t item, uint8_t mode, uint8_t action)
{
    return mode == 1 && ((item == 0x46 && action == 0x2F) || ((item == 0x02 || item == 0xA6) && action == 0x30));
}

// An item that left our Frank's hand went into the world for certain (WatchOwnDrop looks for no holder then): from a
// push, his rno (mode, action) at the last run or now (its step 4 empties the hand), or in a throw the release hook saw
// (0x1401F7670 hands it to the world's release 0x140075100; 11-24 15:37:46 the carried mower thrown was booked "given").
inline bool OwnLetGoIntoWorld(uint16_t item, uint8_t lastMode, uint8_t lastAction, uint8_t mode, uint8_t action,
                              bool thrown)
{
    return thrown || PushedItem(item, lastMode, lastAction) || PushedItem(item, mode, action);
}
// Another item leaves our Frank's hand while an earlier dropped one is still watched to rest (WatchOwnDrop keeps one):
// the earlier one's drop is told now, where it is, or it never would be (11-26 00:35:37: the guest dropped three items
// 0.8 s apart, only the last was told, and the host's game never had the other two). Not for the same item again, nor
// one no longer loose in the world (picked up again, put away, broken, in P2's hand), nor a thrown one still watched
// (it may be in the air: told as a drop there, the partner's copy would be put at that mid-air place).
inline bool OwnDropToldEarly(bool watching, bool sameItem, bool loose, bool thrown)
{
    return watching && !sameItem && loose && !thrown;
}

// The push's hold check 0x1401DF820 (step 1 of 0x1401DFEA0 / 0x1401E03A0 calls it with 2; the mower adds 1): a point
// of the item, (0, y, z) through its world matrix, against one of the Frank, within 30 cm (0x140C64FF4), else step 1
// lets go to step 4. The mower: item (0, 120, -120), Frank (0, 120, 60); a cart: item (0, 65, -70) (0x140CE9098,
// 0x140CB5374), Frank (0, 130, 50) (0x140CBF498, 0x140FE3680). Across, both agree with the step's own placing: the
// Frank at the item plus (0, 0, d) turned by the item's yaw (0x1401DF650; d -180 cm for the mower, 0x140CEB13C, -120
// for a cart, 0x140D04E70). Up, the mower's points match at the Frank's height; the cart's ask its place 65 cm above
// the Frank's (unverified: inferred from these points and from carts lying at y 45-74 where the floor height is not
// known).
struct PushHold {
    float itemY, itemZ, frankY, frankZ;
};
constexpr PushHold kMowerHold = {120.0f, -120.0f, 120.0f, 60.0f}, kCartHold = {65.0f, -70.0f, 130.0f, 50.0f};

// Where P2's copy of the partner's pushed item goes (drcoop.cpp PlaceP2Push): the place the hold check wants, with P2's
// yaw: (0, frankY - itemY, frankZ - itemZ) from P2 turned by its yaw. `pos` gets x y z and w 1 (as a spawn's), `euler`
// the turn (0, yaw, 0, 0) that 0x14063EB90 makes the item's +0x50 from.
inline void PushCopyPlace(const float* p2Pos, float yaw, const PushHold& h, float* pos, float* euler)
{
    const float ahead = h.frankZ - h.itemZ;
    pos[0] = p2Pos[0] + sinf(yaw) * ahead;
    pos[1] = p2Pos[1] + (h.frankY - h.itemY);
    pos[2] = p2Pos[2] + cosf(yaw) * ahead;
    pos[3] = 1.0f;
    euler[0] = euler[2] = euler[3] = 0.0f;
    euler[1] = yaw;
}

// An item a Frank pushes (any action).
inline bool PushItemId(uint16_t item) { return item == 0x46 || item == 0x02 || item == 0xA6; }

// An item a zombie holds in its hand (+0x1230), the ones the zombie copies' kept-item path covers (CopyLostKept,
// ZombieFallTwinReach, the let-go of a lost one): every item the zombie code puts there (the item give 0x140075470 from
// the setups: uEm02's Nightstick 0x8B and Handgun 0x4B at 0x140213FFF / 0x140214077, uEm03's Hunting Knife 0x4C at
// 0x14021432C, uEm09's Propane Tank 0x4D at 0x140214CAE, uEm0a's Shopping Cart 0x02 at 0x1402152A8; the Hunk of Meat
// 0x101 at 0x14027EA06) and the pushed items a zombie takes from the world (ZombieTookFromWorld). Any of them leaves a
// copy's hand when the game's own code forces the copy into a new state (a bump by our Frank: its let-go 0x14027D9D0),
// not only a cart (12-05 00:45: the copy's own tank lay, and the host's let-go made a second one here).
inline bool ZombieKeptItem(uint16_t item)
{
    return PushItemId(item) || item == 0x4B || item == 0x8B || item == 0x4C || item == 0x4D || item == 0x101;
}

// A cart or mower that a partner's drop report or the item layout makes here is made as the area loader makes one
// (0x1400CC680: body start 0x140180930, then action 2, which drops it to rest by its physics and keeps the body in
// action 0). The game's spawn 0x140075540 sets +0x2F48 0x10000, which puts it in action 0xC with no body; grabbed
// there it goes to the hand state (0x140177290 -> action 1, which never enters the cart's push state 0x10), and the
// push's hold check (0x1401DF820) lets go in its first frame (test 27, 15:13:18: a copy his drop placed). Without a
// Havok memory router on the frame thread, or after a body rebuild fault (the same builders): the spawn, as before.
inline bool MakeAsLoaded(uint16_t item, bool havokRouter, bool rebuildFaulted)
{
    return PushItemId(item) && havokRouter && !rebuildFaulted;
}

// P2 is put in step 1 of the push only once its copy is drawn where the hold check wants it (PlaceP2Push's miss: the
// item's world matrix place, which only the item's own update moves to the placing), or after 300 ms anyway. The hold
// check reads that world matrix in P2's update, which runs before the item's: 11-24 (guest, 22:16:47 the mower, 22:29:50
// a cart) P2's first push update let go at once, stowed the copy into our world (and took our next inventory record for
// the cart) and P2 stood with an empty hand; SyncP2Item then gave a second copy, and the first lay where the push began.
// That the hold check made that let-go is unverified (the second entries, 22:16:47.764 and 22:29:50.888, held without
// this wait; a replayed press is the other candidate): P2PushCopyStray removes such a copy either way.
constexpr float    kPushHoldReach = 30.0f;  // (0x140C64FF4)
constexpr uint32_t kPushEntryWaitMs = 300;
inline bool PushEntryReady(float missCm, uint32_t waitedMs)
{
    return missCm <= kPushHoldReach || waitedMs >= kPushEntryWaitMs;
}

// P2's copy of the partner's pushed item is never an item of our world (his pickup removed our copy; his drop report
// places the one at rest): once it is out of P2's hand (P2's own push let go into the world, a hit), and neither in our
// Frank's hand nor in a throw P2 made (ThrowP2Copy: the twin his drop report moves), it goes. Only in the area visit
// the copy was marked in (PushMarkCurrent): after a load the address may hold a real mower or cart of the new area.
inline bool PushMarkCurrent(uint16_t markArea, uint16_t markVisit, uint16_t area, uint16_t visit)
{
    return markArea == area && markVisit == visit;
}
// The mark is forgotten at an area's unload or a new area number (WatchOwnDrop), not in a frame with no player object
// (a scene, our Frank rebuilt): P2 may still hold the marked copy then, and a copy that leaves P2's hand afterwards
// must still be found a stray. RemoveP2 forgets it too.
inline bool PushMarkForgotten(bool unloading, bool areaChanged) { return unloading || areaChanged; }
inline bool P2PushCopyStray(bool live, bool markCurrent, bool inP2Hand, bool inOurHand, bool p2Throw)
{
    return live && markCurrent && !inP2Hand && !inOurHand && !p2Throw;
}

// The partner's pickup takes our nearest lying copy within this reach of where his lay (RemoveLyingItem): 3 m, or 10 m
// for an item a Frank pushes, which a push knocks meters off in one game only (11-24 22:17:54, host: the mower 353 cm
// off was left alone, and the partner's let-go then made a second one here). Not while our Frank holds one of that id:
// both took the same item, and the nearest lying one is another.
inline float PickupTwinReach(uint16_t item, bool ourHandHasIt)
{
    return PushItemId(item) && !ourHandHasIt ? 1000.0f : 300.0f;
}

// Host (ZombieDropFrame): a zombie seen last frame whose hand slot +0x1230 now names a pushed item (a cart, the mower)
// took it out of the world: zombies get no such item from their setup, which hands items over before a zombie's first
// update. Its later let-go was told as a drop only, so the guest made a new cart and kept its own copy where it lay
// (11-26 01:28:01, :02, :25: three carts "placed here", none removed). Its drop is now told as a knock is: the drop where
// it rests, then a pickup where it lay (the guest's RemoveLyingItem takes its own copy within PickupTwinReach, 10 m, and
// spares the copy the drop just made, LyingTwinBeats).
inline bool ZombieTookFromWorld(bool sameZombie, bool handChanged, uint16_t item)
{
    return sameZombie && handChanged && PushItemId(item);
}

// Host (ZombieDropFrame): the game's zombies pick lying Hunks of Meat 0x101 up. A zombie whose target +0x16D0 is one
// (0x14027A0C0) and in reach, with an empty hand, sets it as +0x1630 (0x140282F7E-0x140282FAF); its react 0x14027EBA0
// then takes it into the hand (0x14027D730: +0x1230 = the item, holder +0x2F88 set by 0x140074570). We told the meat as
// a drop where it lay and said nothing of the take; the guest gave its copy of the taker a new meat by the hand sync and
// kept its own lying (test 41, 12-03: 24 / 30 / 37 / 53 / 57 guest-only lying meats at the dumps, after 24 / 30 / 35 /
// 53 / 56 takes in the host's log). Now each such take goes to the partner as a pickup at once (ZombieTakeTell). A
// pushed item keeps its own path (ZombieTookFromWorld: its pickup after its drop).
inline bool ZombieTakeTold(bool sameZombie, bool handChanged, uint16_t item)
{
    return sameZombie && handChanged && !PushItemId(item);
}
// The told drop a take of `item` (an address, compared only) ends: the newest of our item events naming it in `area`
// after `after` (the area visit's start), if that is a drop (its index in `ring`, the newest 64 of `n` events);
// kTailNone if none; kTailToldGone if the newest is a pickup (told gone already).
constexpr int kTailNone = -1, kTailToldGone = -2;
inline int TailToldDrop(const ItemTail* ring, uint32_t n, const void* item, uint16_t area, uint32_t after)
{
    for (uint32_t k = 0; item && k < 64 && k < n; ++k) {
        const uint32_t j = (n - 1 - k) % 64;
        const ItemTail& t = ring[j];
        if (t.item != item || t.area != area || !SeqAfter(t.seq, after)) continue;
        return t.pickup ? kTailToldGone : static_cast<int>(j);
    }
    return kTailNone;
}
// Where the take's pickup goes: told lying (`told`, TailToldDrop) there; told gone already, nothing (a second pickup
// would take another copy within 3 m); one still falling from a let-go or throw that was never told (`falling`: the
// guest's fall copy goes as an orphan, ZombieFallOrphan), nothing; else a meat that lay untold here (it lay at the
// partner's connect and came in the item layout, his own drop placed it, or its drop left the newest 64 events): where
// it is at the take.
enum class TakeTell : uint8_t { None, AtTold, AtPlace };
constexpr uint16_t kZombieBaitItem = 0x101;  // the Hunk of Meat: the one item zombies take from the world
inline TakeTell ZombieTakeTell(int told, bool falling, uint16_t item)
{
    if (told >= 0) return TakeTell::AtTold;
    if (told == kTailToldGone || falling) return TakeTell::None;
    return item == kZombieBaitItem ? TakeTell::AtPlace : TakeTell::None;
}

// A world item our push knocked (KnockFrame, the pusher's game; the partner's copy of the pushed one has no physics and
// passes through his copy of it, 11-24 22:30 a cart): told as a pickup where it lay and a drop where it rests, once it
// is over 50 cm from where it lay and has lain still (5 cm) for 600 ms, or 5 s after it began to move.
// The pusher's game moves it (how the pushed cart's push reaches the other's body is not read). On the partner's
// screen P2's copy has no body (the hand state) and nothing moves his copy
// until the report, so it is also told early, once, as it starts to move (KnockEarly): over 50 cm on while still on
// the ground it lay on (within 20 cm up or down: a copy made in the air would hang there, it lies still), from where it
// is then. After an early tell the rest report goes once it lies still over kKnockSettleCm from that place (the
// partner's copy lies there), else nothing more is told.
constexpr float    kKnockMoved = 50.0f, kKnockWatchReach = 400.0f;
constexpr float    kKnockEarlyCm = 50.0f, kKnockEarlyRiseCm = 20.0f, kKnockSettleCm = 10.0f;
constexpr uint32_t kKnockStillMs = 600, kKnockMovingMs = 5000;
inline float KnockRestMovedCm(bool toldEarly) { return toldEarly ? kKnockSettleCm : kKnockMoved; }
inline bool KnockDue(float movedCm, uint32_t stillMs, uint32_t movingMs, bool toldEarly)
{
    return movedCm > KnockRestMovedCm(toldEarly) && (stillMs >= kKnockStillMs || movingMs >= kKnockMovingMs);
}
inline bool KnockEarly(bool toldEarly, float movedCm, float riseCm)
{
    return !toldEarly && movedCm > kKnockEarlyCm && riseCm >= -kKnockEarlyRiseCm && riseCm <= kKnockEarlyRiseCm;
}
// Host (RestWatchFrame, protocol 75 ItemMoved): a pushed kind lying loose that no event tells (its zombies shoved it, a
// hit moved it) goes to the guest once it rests (lain still within 5 cm for kKnockStillMs; a crowd that keeps shoving
// it is told when it lets it lie, not while it moves) over kRestTellCm from where the guest was last told it lies, or
// turned over 10 degrees from that (|q.q'| below kRestTellDot, the drawn rows), at most once per kRestTellGapMs per item.
// Never while it still drops to rest by its physics (item action 2). One the watch took up after its table had been
// full (`unseeded`: its place may never have been told) is told once at rest wherever it lies.
constexpr float    kRestTellCm = 20.0f, kRestTellDot = 0.99619f;  // (cos 5 degrees: a turn of 10 degrees)
constexpr uint32_t kRestTellGapMs = 3000;
inline bool RestTellDue(float movedCm, float absDot, uint32_t stillMs, uint32_t sinceTellMs, bool settling,
                        bool unseeded)
{
    const bool off = unseeded || movedCm > kRestTellCm || absDot < kRestTellDot;
    return off && !settling && stillMs >= kKnockStillMs && sinceTellMs >= kRestTellGapMs;
}
// Host: a watched item stirred since the scan that last saw it stir (its stillness starts again): moved over 5 cm or
// turned over 2 degrees, so a cart tipping over in place is told once it lies, not mid-fall.
constexpr float kRestStillCm = 5.0f, kRestStillDot = 0.99985f;  // (cos 1 degree: a turn of 2 degrees)
inline bool RestStirred(float movedCm, float absDot) { return movedCm > kRestStillCm || absDot < kRestStillDot; }
// Guest: which of our copies of the id an ItemMoved moves, in two passes as the layout matches: the nearest within
// kRestNearCm of where the host last told it lies (`from`); only with none there, the nearest to `from` or to where it
// rests now (`to`: our own physics may have moved ours alike), within kRestMatchCm; -1: none. So a cart plowed into a
// neighbor's old place moves its own copy, not the neighbor's. A copy that is busy (in a hand, pushed, under an item
// event or a watch of ours) is still picked, and then left alone, so the move never falls to another cart nearby.
constexpr float kRestNearCm = 50.0f, kRestMatchCm = 1000.0f;
inline int RestCopyPick(const float* d2From, const float* d2To, int n)
{
    int best = -1;
    float bestD = kRestNearCm * kRestNearCm;
    for (int i = 0; i < n; ++i)
        if (d2From[i] < bestD) {
            bestD = d2From[i];
            best = i;
        }
    if (best >= 0) return best;
    bestD = kRestMatchCm * kRestMatchCm;
    for (int i = 0; i < n; ++i) {
        const float d = d2From[i] < d2To[i] ? d2From[i] : d2To[i];
        if (d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return best;
}

// Protocol 76, the puncher's game decides a hit on a cart or mower: P2's hits (the partner's replayed swings, shots and
// thrown copies, HitFilterHook's `attacker` P2) never reach a pushed kind here, in either game, while linked: each game
// hit its copy apart (test 28: the host's punch missed its own cart while P2's replay threw the guest's 25-69 cm). The
// clause is HitFilterHook's `p2OnCart`; each copy's durability then counts only its own Frank's hits.

// Our own Frank's hits on carts and mowers (NoteOwnCartHit, OwnHitFrame; the caller holds its lock around Note, Recent
// and Intake, which the hit filter and the frame share). Note: one note per item, which keeps where the item lay at
// the first hit not yet taken in (a new item takes a free note, else the oldest). Intake: each note goes into the
// item's watch (one there: only its hit time is renewed, so a combo of hits before the rest is told once, from where
// it lay before the first) or into a free watch (from the note's place), and is freed; with no free watch it is kept
// for the next intake. A watch ends (Forget) when it told, gave up or another path tells the item; a later hit then
// starts a new one from where the item lies then. Recent: the host's "our Frank hit it" (its notes are never taken).
// Item pointers are only compared.
struct OwnHitNote {
    const void* item;
    uint32_t    ms;
    float       from[3], fromQuat[4];
};
struct OwnHitWatchEntry {
    const void* item;
    uint32_t    hitMs, stillSince;
    float       from[3], fromQuat[4], last[3], lastQuat[4];
};
template <int Notes, int Watches> struct OwnHitBook {
    OwnHitNote       note[Notes];
    OwnHitWatchEntry watch[Watches];
    void Note(const void* item, uint32_t now, const float* pos, const float* quat)
    {
        if (!item) return;
        OwnHitNote* slot = nullptr;
        for (OwnHitNote& n : note)
            if (!slot && n.item == item) slot = &n;
        for (OwnHitNote& n : note)  // (else the first free note, else the oldest)
            if (!slot && !n.item) slot = &n;
        if (!slot) {
            slot = &note[0];
            for (OwnHitNote& n : note)
                if (now - n.ms > now - slot->ms) slot = &n;
        }
        if (slot->item != item) {
            slot->item = item;
            for (int k = 0; k < 3; ++k) slot->from[k] = pos[k];
            for (int k = 0; k < 4; ++k) slot->fromQuat[k] = quat[k];
        }
        slot->ms = now ? now : 1;
    }
    bool Recent(const void* item, uint32_t now, uint32_t windowMs) const
    {
        for (const OwnHitNote& n : note)
            if (item && n.item == item && now - n.ms < windowMs) return true;
        return false;
    }
    OwnHitWatchEntry* Watch(const void* item)
    {
        for (OwnHitWatchEntry& w : watch)
            if (item && w.item == item) return &w;
        return nullptr;
    }
    void Intake()
    {
        for (OwnHitNote& n : note) {
            if (!n.item) continue;
            if (OwnHitWatchEntry* w = Watch(n.item)) {
                w->hitMs = n.ms;
                n.item = nullptr;
                continue;
            }
            OwnHitWatchEntry* spare = nullptr;
            for (OwnHitWatchEntry& w : watch)
                if (!w.item && !spare) spare = &w;
            if (!spare) continue;  // (kept for the next intake)
            spare->item = n.item;
            spare->hitMs = spare->stillSince = n.ms;
            for (int k = 0; k < 3; ++k) spare->from[k] = spare->last[k] = n.from[k];
            for (int k = 0; k < 4; ++k) spare->fromQuat[k] = spare->lastQuat[k] = n.fromQuat[k];
            n.item = nullptr;
        }
    }
    void Forget(const void* item)
    {
        if (OwnHitWatchEntry* w = Watch(item)) w->item = nullptr;
    }
    void ClearNotes()
    {
        for (OwnHitNote& n : note) n.item = nullptr;
    }
    void ClearWatches()
    {
        for (OwnHitWatchEntry& w : watch) w.item = nullptr;
    }
};
// Guest (OwnHitFrame): a cart or mower our own Frank's hit registered on is watched from where it lay at the hit. Once
// it lies still (RestStirred, kKnockStillMs; not dropping to rest by its physics) over kRestTellCm or 10 degrees from
// there it is told to the host as ItemMoved (Tell); still nearer than that, nothing (Forget). One still moving
// kOwnHitWatchMs after the last hit is let go too (Forget): the host's own watch or the next layout tells it.
enum class OwnHitRest : uint8_t { Wait, Tell, Forget };
// The watch ends when the item is no longer loose or another path tells its place (`busy`: the caller leaves our own
// drop watch out, as it reports nothing more; review 1126g L3): a punch soon after our own drop is the newer cause and
// is told.
inline bool OwnHitWatchEnds(bool loose, bool busy) { return !loose || busy; }
constexpr uint32_t kOwnHitWatchMs = 10000;
inline OwnHitRest OwnHitRestFor(float movedCm, float absDot, uint32_t stillMs, uint32_t sinceHitMs, bool settling)
{
    if (!settling && stillMs >= kKnockStillMs)
        return movedCm > kRestTellCm || absDot < kRestTellDot ? OwnHitRest::Tell : OwnHitRest::Forget;
    return sinceHitMs >= kOwnHitWatchMs ? OwnHitRest::Forget : OwnHitRest::Wait;
}
// Host: the guest's ItemMoved (its own Frank's hit moved its copy) is applied unless our own copy moves too: our own
// Frank hit it within kOwnHitRecentMs, or our rest watch has an untold move of it pending (still stirring, or lying
// away from where the guest was last told). Then our rest is told instead, once (the host's tell wins).
constexpr uint32_t kOwnHitRecentMs = 3000;
inline bool PartnerTellApplies(bool ourHitRecent, bool ourMovePending) { return !ourHitRecent && !ourMovePending; }
// Host: the guest's tell crossed one of ours (one round trip wide): we told this cart within kTellCrossMs and the
// guest's `from` lies over kRestTellCm from where we told it, so it was made before ours reached the guest. Ours stands
// (the guest applies it and ends its watch); the guest's is not applied.
constexpr uint32_t kTellCrossMs = 2000;
inline bool TellsCrossed(bool weTold, uint32_t sinceOurTellMs, float fromOffCm)
{
    return weTold && sinceOurTellMs < kTellCrossMs && fromOffCm > kRestTellCm;
}
// Host (review 1126g L2): carts whose copy was held or busy when the guest's own-hit tell came (I30, left alone),
// with where the guest's copy lies (its tell's rest). Note: one entry per item (its time and place renewed), else a
// free one, else the oldest. Pending: the item's entry while it waits (the rest watch tells our rest once the copy is
// loose, free and still, from the guest's place, so the guest's pick finds the punched copy and not a nearer twin;
// review 1201b P2), else null; entries older than kTellBackMs go first (the next layout tells those). It stays
// pending while our copy is busy. Take: true once for a pending item, which frees it (after that tell). Pointers
// compared only.
constexpr uint32_t kTellBackMs = 60000;
struct TellBackNote {
    const void* item;
    uint32_t    ms;
    float       pos[3], quat[4];
};
template <int N> struct TellBackBook {
    TellBackNote e[N];
    void Note(const void* item, uint32_t now, const float* pos, const float* quat)
    {
        if (!item) return;
        TellBackNote* slot = nullptr;
        for (TellBackNote& t : e)
            if (!slot && t.item == item) slot = &t;
        for (TellBackNote& t : e)  // (else the first free entry, else the oldest)
            if (!slot && !t.item) slot = &t;
        if (!slot) {
            slot = &e[0];
            for (TellBackNote& t : e)
                if (now - t.ms > now - slot->ms) slot = &t;
        }
        slot->item = item;
        slot->ms = now;
        for (int k = 0; k < 3; ++k) slot->pos[k] = pos[k];
        for (int k = 0; k < 4; ++k) slot->quat[k] = quat[k];
    }
    TellBackNote* Pending(const void* item, uint32_t now)
    {
        for (TellBackNote& t : e)
            if (t.item && now - t.ms >= kTellBackMs) t.item = nullptr;
        for (TellBackNote& t : e)
            if (item && t.item == item) return &t;
        return nullptr;
    }
    bool Take(const void* item, uint32_t now)
    {
        TellBackNote* t = Pending(item, now);
        if (t) t->item = nullptr;
        return t != nullptr;
    }
    void Clear()
    {
        for (TellBackNote& t : e) t.item = nullptr;
    }
};

// Only an item no other path tells the rest of (KnockTold: our drop in flight, a container's content, a break, a
// zombie's or enemy's let-go, P2's throw): a mowed zombie's weapon falls within reach, and its own drop report and
// a knock report would make two on the partner's screen.
inline bool KnockWatchable(bool toldElsewhere) { return !toldElsewhere; }
// A knock report is sent drop first (where it rests; only a position the receiver's Decode takes), then the pickup
// (where it lay) only once the drop went: a refused second send leaves the partner two (the layout resend corrects
// them), never zero. The watch moves on to where it rests once the drop went; a refused drop is tried again.
inline bool KnockSendsDrop(bool restFinite) { return restFinite; }
inline bool KnockSendsPickup(bool restFinite, bool dropSent) { return restFinite && dropSent; }

// The pushed item's own sound and moving parts, which its push state runs each update (the item state machine
// 0x140178020): the mower's (0, 0xF) calls 0x140181920 (engine level +0x3000 up from bit 0x100, the blade joint 1 spun
// with 0x20, the wheel joints 3 and 4 turned by how far they moved, sounds 0xB / 0xC from its bank +0x1090, effect 0x12)
// and the cart's (0, 0x10) 0x140177E20 with a rattle level: 300 while it turns (+0x2F48 0x40 / 0x80), else 100 times
// its ride level +0x3000 (6.8 while the step sets 0x20, 0x1401E065D, then down 0.5 a 30 Hz frame, 0x140C64A1C), else 0
// (sound 0xC; 0 stops it). P2's copy sits in the hand state (0, 1), so the
// partner heard and saw none of it (11-24). PlaceP2Push's caller runs them on P2's copy after P2's update (whose push
// step set those bits). The mower's call also sets +0x2F48 0x400, which keeps the item's attack shape on
// (0x14018B4A3, in 0x14018B410): it is put back as it was, so the copy hits as before.
constexpr uint32_t kItemPushTurns = 0xC0, kItemAttackKept = 0x400;
constexpr uint32_t kItemCartRide = 0x20;
inline float CartRideStep(float ride, uint32_t flags, float frameStep)
{
    if (flags & kItemCartRide) return 6.8f;
    ride -= frameStep * 0.5f;
    return ride > 0.0f ? ride : 0.0f;
}
inline int CartRattleLevel(uint32_t flags, float ride)
{
    return (flags & kItemPushTurns) ? 300 : static_cast<int>(ride * 100.0f);
}
inline uint32_t PushRunFlagsBack(uint32_t before, uint32_t after)
{
    return (after & ~kItemAttackKept) | (before & kItemAttackKept);
}

// The hold check's distance for an item and a Frank, each at a place turned by a yaw.
inline float PushHoldGap(const float* itemPos, float itemYaw, const float* frankPos, float frankYaw, const PushHold& h)
{
    const float a[3] = {itemPos[0] + sinf(itemYaw) * h.itemZ, itemPos[1] + h.itemY, itemPos[2] + cosf(itemYaw) * h.itemZ};
    const float b[3] = {frankPos[0] + sinf(frankYaw) * h.frankZ, frankPos[1] + h.frankY,
                        frankPos[2] + cosf(frankYaw) * h.frankZ};
    return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// The survivors with leaders and a door tow (drcoop.cpp, survivors follow their leader): the classes with an
// npcXX_EscortEnd movement set, and Isabela's three survivor forms, which follow a Frank with none: 2b hurt in Case 5-2
// (carried or supported to the security room), 2c and 2d (Overtime). Not 2a (Brad) nor uEvNpc83 (Isabela in Case 5-1's
// hold: an event model, no uNpc and no survivor record).
inline bool EscortableClassName(const char* name)
{
    static const char* kEscortable[] = {"00", "01", "02", "03", "04", "05", "06", "07", "08", "09", "0a", "0b", "0c",
        "0d", "0e", "0f", "10", "11", "12", "13", "14", "15", "16", "17", "18", "19", "1a", "1b", "1c", "1d", "1e", "1f",
        "20", "21", "2b", "2c", "2d", "40", "42", "44", "45", "46", "4c", "4d", "4e", "4f", "50", "52", "54", "56", "57",
        "59", "5a"};
    if (!name || strncmp(name, "uNpc", 4) != 0 || strlen(name) != 6) return false;
    for (const char* id : kEscortable)
        if ((name[4] | 0x20) == id[0] && (name[5] | 0x20) == id[1]) return true;
    return false;
}

// Case 5-2's flag 0x1AC (event 0x21 evm32_a: the roof zones hits200 #12/#16/#19 need it and 0x123), as uNpc2b's late
// update writes it each frame (vtbl+0x38 0x1402DD6F0: cleared, then set while she lives, the area is the roof 0x217 and
// mpPlayer is within 4 m of her on the ground, 160000 at 0x140CB5364).
constexpr uint16_t kIsabelaRoof = 0x217;
inline bool IsabelaNear(int32_t vital, uint32_t area, float dx, float dz)
{
    return vital > 0 && area == kIsabelaRoof && dx * dx + dz * dz <= 160000.0f;
}

// The passenger seats (protocol 57). The cars, the truck and the convicts' jeep seat survivors beside the driver: the
// car's get-in (0x1401C4D80) gathers following uNpc units within +0x325C (500 cm) into the vehicle's riders (+0x3160,
// count +0x3264, at most +0x3260 of them) and the driver's late update (uPlayer vtbl+0x38, 0x140133C70) puts rider i at
// seat i of the table at +0x3268 (the Havok body's frame, as the driver's mPlOffset +0x2DF0), turned with the body. The
// get-out (0x1401C4B20) stands each one +0x3270[i] cm from his seat at +0x3278[i] degrees (a ray stops him 50 cm short of
// a wall). The tables (ctors 0x1401C56C0, 0x1401C7DC0, 0x1401CA3D0, 0x1401CF580); the truck's seat is its +0x1218 == 0
// entry (0x1401C46A0), the seated one. A Frank sits in the seat motion of his own drive (entry 2 of the ride handler's
// table for the type, 0x1411D8AD0 + type * 0x28): the survivors' motions 0x18020-0x18024 (0x14123EB10) are not his.
// The motorbike (item 48, the owner's D3) seats nobody in the game: its handler (offer kind 0xC, 0x1401E7CB0) has no
// gather, and its +0x3260 / +0x3264 stay the 0 of the base ctor (0x1401BD92B, 0x1401BD932; the riders' only writer is the
// car's get-in 0x1401C4D80, called only by the car handler 0x1401E8620). Its row is the mod's own pillion seat behind the
// rider: type 4 (its ctor 0x1401D3F89), the rider's mPlOffset (0, -34, -34) (0x1401D3FB0), the plain riding pose 0x4D4
// (entry 0 of the bike handler's table 0x1411D89C0: 0x1401E8440 with the stick at rest; the game has no pose for a second
// rider), and a seat 40 cm behind the rider and 6 cm up (an estimate from the model's look, not from the exe). Its rider
// gets off by motion 0x4B5; the pillion gets off to the -x side (angle 180, as the cars' passengers), 100 cm out.
struct SeatClass {
    const char* cls;
    uintptr_t   dti;
    uint8_t     type;        // +0x2F68
    uint8_t     seats;       // +0x3260
    float       seat[4][3];  // +0x3268
    float       outDist[4];  // +0x3270
    float       outAngle[4]; // +0x3278 (degrees)
    float       driver[3];   // +0x2DF0 mPlOffset (the vehicle's own field is read first)
    uint16_t    motion;      // Frank's seated motion
    float       halfWidth;   // the body's half width and half length about the unit's origin (cm; estimates from the
    float       halfLength;  // seats, outDist and the models' look, not read from the exe: SeatBoardNear's box)
    bool        survivors;   // the game seats survivors in it (the car handler): its +0x3264 counts them (SeatRiders)
};
constexpr SeatClass kSeatClasses[] = {
    {"uVehicleOm09", 0x141950910, 0, 3, {{-35.0f, -85.0f, -16.0f}, {25.0f, -85.0f, -86.0f}, {-25.0f, -85.0f, -86.0f}},
     {150.0f, 150.0f, 150.0f}, {180.0f, -180.0f, 180.0f}, {37.5f, -90.0f, -12.0f}, 0x47C,
     90.0f, 230.0f, true},
    {"uVehicleOm98", 0x141950998, 1, 4,
     {{-35.0f, -90.0f, 10.0f}, {-45.0f, -90.0f, -70.0f}, {45.0f, -90.0f, -70.0f}, {0.0f, -90.0f, -70.0f}},
     {150.0f, 150.0f, 150.0f, 200.0f}, {180.0f, -180.0f, 180.0f, 180.0f}, {35.0f, -87.0f, 10.0f}, 0x485,
     100.0f, 250.0f, true},
    {"uVehicleOm9a", 0x141950A78, 2, 1, {{-74.0f, -55.0f, 15.0f}}, {150.0f}, {180.0f}, {75.0f, -45.0f, 20.0f}, 0x4D1,
     100.0f, 220.0f, true},
    {"uVehicleOm99", 0x141950A00, 3, 1, {{-40.0f, -80.0f, 18.0f}}, {150.0f}, {180.0f}, {42.0f, -90.0f, 9.0f}, 0x4D8,
     125.0f, 350.0f, true},
    {"uVehicleOm9b", 0x141950AF8, 4, 1, {{0.0f, -28.0f, -74.0f}}, {100.0f}, {180.0f}, {0.0f, -34.0f, -34.0f}, 0x4D4,
     45.0f, 110.0f, false},
};
constexpr uint8_t kMaxSeatRiders = 9;  // the riders array's entries (+0x3160 .. +0x3238, 0x18 each)
// The drivable classes with no seat (the owner's item 48: "ignoring like the skateboards and the bicycle"): the bicycle
// uVehicleOm9d (offer kind 0xD), the skateboard (an item: mode 1 action 39) and the shopping cart uVehicleOm02 (no offer
// site: an item pushed on foot). The jeep's gun uVehicleOm9aMg (kind 0x11) and uOm123 (0x12) are guns, not seats.
inline const SeatClass* SeatClassOf(uintptr_t dti)  // null: no passenger seat (the bicycle and the rest)
{
    for (const SeatClass& k : kSeatClasses)
        if (k.dti == dti) return &k;
    return nullptr;
}
// The survivors seated in the driver's vehicle by its +0x3264 (`raw`), for his state's rideRiders: 0 for a class the
// game seats nobody in (the motorbike: the pillion is seat 0), else clamped to the riders array.
inline uint8_t SeatRiders(const SeatClass& k, int32_t raw)
{
    if (!k.survivors || raw < 0) return 0;
    return static_cast<uint8_t>(raw > kMaxSeatRiders ? kMaxSeatRiders : raw);
}
// The get-in prompt's message, as the vehicles' own prompt picks it (0x1401C1FB0: type +0x2F68 below 4 "Get in" 0x78,
// else "Ride" 0x7B, of the item text).
constexpr uint16_t kSeatMsgGetIn = 0x78, kSeatMsgRide = 0x7B;
inline uint16_t SeatPromptMsg(uint8_t type) { return type < 4 ? kSeatMsgGetIn : kSeatMsgRide; }

// The seat a Frank takes: the first one past the survivors seated in the driver's game (`riders`, his vehicle's
// +0x3264: they sit in seats 0 .. riders - 1), -1 when they fill it.
inline int FreeSeat(const SeatClass& k, uint32_t riders)
{
    return riders < k.seats ? static_cast<int>(riders) : -1;
}

// Boarding the partner's vehicle (items 48 / 49; the owner's D3, 12-08: "it should pretty much be as easy as it is to
// get in the driver seat"). Until 0.13 the prompt needed our Frank within 250 cm of one door point (the seat's get-out
// point or the driver's) and standing still (mode 0 action 0: walking is action 3, running 4), so a moving car or a
// Frank on the move never got it. Now: our Frank (`local`: his place in the vehicle's frame, +z ahead) within
// kBoardReachCm of the body (a box of the class's half width and half length about the unit's origin), any side, and
// within kBoardUpCm of its height; the box stretched along the vehicle's travel by `leadCm` (where the moving vehicle
// is by now in the driver's game: BoardLeadCm). The driver's game shows him in the seat from the seat's place in the
// vehicle's frame, so a moving vehicle seats him as a still one does.
constexpr float    kBoardReachCm = 300.0f, kBoardUpCm = 250.0f;
constexpr uint32_t kBoardLeadMs = 135;      // the copy's delay behind the driver's game (the smart buffer's usual)
constexpr float    kBoardMaxLeadCm = 600.0f;
inline float BoardLeadCm(float speedAheadCms)
{
    const float lead = speedAheadCms * static_cast<float>(kBoardLeadMs) / 1000.0f;
    return lead > kBoardMaxLeadCm ? kBoardMaxLeadCm : lead < -kBoardMaxLeadCm ? -kBoardMaxLeadCm : lead;
}
// INTERACT near the partner's vehicle goes to the game's own target when it has one (review-v013d finding 3; until
// then the boarding took the press from everything within its box). Our Frank's offer bits (player +0x237C, as the
// last frame's updates left them: the player's update clears the dword at its end, 0x140132A34): 0x20 the selector's
// offer (a talk, a give, a hand to hold), 0x400 an item in reach (the item's update, 0x1401744CC; the item at +0x1878),
// 0x800 a machine or vehicle (OfferTarget 0x1401F52E8; the object at +0x1880: the partner's vehicle itself does not
// count, another one's driver door does); `useZone`: sAreaHit has a live use record (a door, a save bench, a rack).
constexpr uint32_t kOfferTalk = 0x20, kOfferItem = 0x400, kOfferMachine = 0x800;
// The offers our Frank's update will read (review-v013e finding 7): those units set before his update (seen at its
// entry, PlayerUpdateHook) and those set since it (seen now). At OnFrame only the second half is left, as his update
// cleared the dword at its end; the first half counts when taken at his last update (this frame's or the last).
inline uint32_t OffersSeen(uint32_t atUpdate, uint32_t updateFrame, uint32_t frame, uint32_t now)
{
    return (frame - updateFrame <= 1 ? atUpdate : 0u) | now;
}
// `pickup`: the floor item in his reach (driven test 51, 12-08: an item 50 cm from him, 2 m from the car, and E boarded
// 5 of 5 with offers 4000000 / 4080000). An item on the floor is not an offer of its own: his update finds the nearest
// pickable one (sItemCtrl 0x1400747A0 at 0x140132267) into the pickup target +0x1858 and sets +0x237C bit 0x1, which
// the same update clears at its end (0x140132A34), so neither latch sees the bit; the target stays, and the selector of
// his next update takes it on INTERACT (0x1401EE38C: action 12, 0x1401F0820, which takes +0x1858 as +0x1860).
inline bool GameTargetWins(uint32_t offers, bool machineIsPartnerRide, bool useZone, bool pickup = false)
{
    if (pickup) return true;
    if (offers & (kOfferTalk | kOfferItem)) return true;
    if ((offers & kOfferMachine) && !machineIsPartnerRide) return true;
    return useZone;
}
inline bool SeatBoardNear(const float* local, float halfWidth, float halfLength, float leadCm)
{
    const float front = halfLength + (leadCm > 0.0f ? leadCm : 0.0f);
    const float back = -halfLength + (leadCm < 0.0f ? leadCm : 0.0f);
    const float ax = fabsf(local[0]);
    const float dx = ax > halfWidth ? ax - halfWidth : 0.0f;
    const float dz = local[2] > front ? local[2] - front : local[2] < back ? back - local[2] : 0.0f;
    return dx * dx + dz * dz <= kBoardReachCm * kBoardReachCm && fabsf(local[1]) <= kBoardUpCm;
}
// Our Frank's own action allows boarding: standing, walking or running (mode 0 actions 0, 3, 4, 5; the idle fidgets 43,
// 44), with an item in hand or not (holding one, a large one too, is mode 0: actions.md). Not a jump, a fall, an
// attack, a reaction, a hold, or mode 1 action 39, the skateboard's ride (review-v013d finding 2: he would board with
// the board still his hand item).
inline bool SeatBoardPose(uint8_t mode, uint8_t action)
{
    return mode == 0 && (action == 0 || action == 3 || action == 4 || action == 5 || action == 43 || action == 44);
}

// The passenger's pose in the vehicle's frame (its +0x40/+0x50, which the Franks' ride poses use), anchored to the
// driver's: the seats and mPlOffset are in the Havok body's frame, so the driver's measured pose (`drvPos`, `drvQuat`
// in the vehicle's frame) carries the body's offset from the unit to the seat. No driver pose: the table's offset.
inline void PassengerLocal(const float* drvPos, const float* drvQuat, const float* drvOffset, const float* seat,
                           float* lpos, float* lquat)
{
    if (!drvPos || !drvQuat) {
        memcpy(lpos, seat, 12);
        lquat[0] = lquat[1] = lquat[2] = 0.0f;
        lquat[3] = 1.0f;
        return;
    }
    float q[4] = {drvQuat[0], drvQuat[1], drvQuat[2], drvQuat[3]};
    QuatNorm(q);
    const float d[3] = {seat[0] - drvOffset[0], seat[1] - drvOffset[1], seat[2] - drvOffset[2]};
    float r[3];
    QuatRotate(q, d, r);
    for (int i = 0; i < 3; ++i) lpos[i] = drvPos[i] + r[i];
    memcpy(lquat, q, 16);
}

// Where the get-out stands a rider (0x1401C4B20): `dist` cm from his seat at `angleDeg` about the vehicle's up axis
// from its side (the game's (cos a, 0, -sin a) turned by the yaw: every table angle is +-180, the seat's own side -x),
// at the seat's height. The ray against walls is the caller's (GetOutRay).
inline void GetOutPoint(const float* seatWorld, const float* vehQuat, float dist, float angleDeg, float* out)
{
    const float a = angleDeg * 0.0174532925f;
    const float local[3] = {cosf(a), 0.0f, -sinf(a)};
    float q[4] = {vehQuat[0], vehQuat[1], vehQuat[2], vehQuat[3]};
    QuatNorm(q);
    float w[3];
    QuatRotate(q, local, w);
    const float n = sqrtf(w[0] * w[0] + w[2] * w[2]);
    const float dx = n > 1e-4f ? w[0] / n : 1.0f, dz = n > 1e-4f ? w[2] / n : 0.0f;
    out[0] = seatWorld[0] + dx * dist;
    out[1] = seatWorld[1];
    out[2] = seatWorld[2] + dz * dist;
}

// The get-out ray's hit (`hit`, between `from` the seat and `to` the stand point): 50 cm back toward the seat, at the
// seat's height, as 0x1401C4CEC does.
inline void GetOutBackOff(const float* from, const float* to, const float* hit, float* out)
{
    float d[3] = {from[0] - to[0], from[1] - to[1], from[2] - to[2]};
    const float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (float& v : d) v = n > 1e-4f ? v / n : 0.0f;
    out[0] = hit[0] + d[0] * 50.0f;
    out[1] = from[1];
    out[2] = hit[2] + d[2] * 50.0f;
}

// A rotation's facing alone (its turn about the up axis): the get-out stands a rider up (0x1401C4BC5 zeroes his other
// two angles).
inline void UprightQuat(const float* q, float* out)
{
    float n[4] = {q[0], q[1], q[2], q[3]};
    QuatNorm(n);
    const float ahead[3] = {0.0f, 0.0f, 1.0f};
    float f[3];
    QuatRotate(n, ahead, f);
    const float yaw = (fabsf(f[0]) > 1e-6f || fabsf(f[2]) > 1e-6f) ? atan2f(f[0], f[2]) : 0.0f;
    out[0] = out[2] = 0.0f;
    out[1] = sinf(yaw * 0.5f);
    out[3] = cosf(yaw * 0.5f);
}

// A press acts once: after it the button must be seen up before the next one counts (the poll shows a press for more
// than one frame, and the press that seated him would get him out again).
struct PressGate {
    bool armed = true;
    bool Take(bool pressed, bool held)
    {
        if (!held && !pressed) armed = true;
        if (!pressed || !armed) return false;
        armed = false;
        return true;
    }
    void Used() { armed = false; }
};

// The INTERACT press that fed the downed partner (FeedFrame) is that press's only use: from that frame until the key is
// seen up, our game is shown no press of it (no save point, door, talk, pick-up or get-in acts on it; 11-23 driven test 7:
// one E fed the guest and opened the Security Room's save dialog), and the partner is not sent it. `fedNow`: the feed took
// the press this frame; `held`: INTERACT is down (IsOn). A press after the release is the player's again.
inline bool FeedPressHidden(bool hiding, bool fedNow, bool held) { return fedNow || (hiding && held); }
// The food that fed him is used up (taken from our hand and deleted, as a break empties the hand) once our Frank is in
// mode 0 (`mode`: his +0x24) with it still in hand, in a ready frame (`ready`: playerReady; no unload frame's hand):
// mode 1's item actions read the hand's joints unchecked (CheckHand).
// Not by a pressed drop key: the one autopilot key may be taken (11-23, both driven feeds kept the food).
inline bool FeedUsesUp(bool ready, bool fed, bool stillHeld, uint8_t mode) { return ready && fed && stillHeld && mode == 0; }

// Why a seated Frank gets out (null: he stays), in the order checked. `same`: the partner's state still names this
// vehicle as its driver.
struct SeatCheck {
    bool live, areaUp, inPlay, notArena, vehicleHere, vehicleWhole, partnerDrives, same, oursFree, partnerUp, notHeld,
        pressed;
    bool driverLeaving;  // DriverTakesUs: his exit, carrying this vehicle, waits for our follow
};
// The partner's exit we are to follow (its AreaChange waits: TryFollowExit) takes the vehicle our Frank sits in: from
// our area to another, carrying a vehicle of his seat's class (AreaChange.carry). He stays in the seat until our follow
// begins: the driver's states stop with his area change, and the seat would end as "the driver got out" whenever our
// follow waits (our own menu or pop-up), with no re-seat after it.
inline bool DriverTakesUs(bool exitPending, uint16_t from, uint16_t to, uint16_t here, uint8_t carry, const char* seatCls)
{
    const CarryClass* k = CarryOf(carry);
    return exitPending && k && seatCls && from == here && to != here && strcmp(k->cls, seatCls) == 0;
}
// Our Frank's seat ended with our area change: he sits again in the new area only if the partner's vehicle comes too
// (our follow carries a vehicle of his seat's class into the area we load). Why not (null: it comes): then both arrive on
// foot and nothing waits for it.
inline const char* ReseatWaits(uint8_t carry, uint16_t carryArea, uint16_t goingTo, const char* seatCls)
{
    const CarryClass* k = CarryOf(carry);
    if (!k || carryArea != goingTo) return "no vehicle comes through with us";
    if (!seatCls || strcmp(k->cls, seatCls) != 0) return "the vehicle that comes is another class";
    if (!CarryAllowed(carry, goingTo)) return "the partner's vehicle does not come into that area";
    return nullptr;
}
// Our follow of the partner's exit carries a vehicle, but our seat ended just before it as "the driver got out" (his
// states stopped with his area change before his exit reached us: a stall of a second or more): he sits again all the
// same, in a vehicle of that class, within kReseatAfterMs of that end.
constexpr uint32_t kReseatAfterMs = 3000;
inline bool ReseatAfterSeatEnd(bool endedByDriver, uint32_t sinceEndMs, uint8_t carry, const char* seatCls)
{
    const CarryClass* k = CarryOf(carry);
    return endedByDriver && sinceEndMs <= kReseatAfterMs && k && seatCls && strcmp(k->cls, seatCls) == 0;
}
// A re-seat armed at our follow of the driver's exit while our seat still ran (ReseatAtFollow: a seat that then ends for
// any reason on the way still gets it) is for that exit's area (`armedFor`; kReseatAnyArea: one armed as the seat ended
// with the area change). Only there does it take a vehicle or seat him (ReseatHere), and it lapses once kReseatAfterMs of
// our play went by elsewhere (the follow did not happen; the load and the barrier's hold are not play).
constexpr uint16_t kReseatAnyArea = 0xFFFF;
inline bool ReseatHere(uint16_t armedFor, uint16_t here) { return armedFor == kReseatAnyArea || armedFor == here; }
inline bool ReseatLapses(uint16_t armedFor, uint16_t here, uint32_t playedMs)
{
    return !ReseatHere(armedFor, here) && playedMs > kReseatAfterMs;
}
inline const char* SeatEnd(const SeatCheck& c)
{
    if (!c.areaUp) return "an area change";
    if (!c.inPlay) return "a scene or a menu";
    if (!c.notArena) return "the Overtime arena";
    if (!c.live) return "no partner in play here";
    if (!c.vehicleHere) return "the vehicle is gone";
    if (!c.vehicleWhole) return "the vehicle is wrecked";
    if ((!c.partnerDrives || !c.same) && !c.driverLeaving) return "the driver got out";
    if (!c.oursFree) return "our Frank is down";
    if (!c.partnerUp) return "the partner is down";
    if (!c.notHeld) return "our Frank is held";
    if (c.pressed) return "the get-out press";
    return nullptr;
}
// A re-seat still pending as the seat ends (`pending`: one armed at our follow of the driver's exit, ReseatAtFollow) stays
// for whatever ends the seat on the way, except our Frank's own get-out: he chose to walk (11-23 review, finding 5: a press
// in the frames after the arming still sat him down again in the new area, and the pending re-seat, up to kReseatMs of
// play within 20 m, put him back in when the partner drove by).
inline bool ReseatKept(bool pending, const SeatCheck& c)
{
    SeatCheck stays = c;
    stays.pressed = false;
    return pending && !(c.pressed && !SeatEnd(stays));
}
// ... and his get-out press after that, while it is pending (`pressRose`: INTERACT went down this frame, IsOn's rising
// edge, read every frame). Once our follow begins the area's unload stops our press reads (PassengerFrame reads one
// only in live play) and ends the seat as "an area change"; the re-seat then sits him down in the new area's first
// frames of play, once the carried vehicle is made (driven test 8: about 70 ms in). A press anywhere between was lost
// and he was put back (11-23: presses 3 and 10 ms after the follow). So the whole span from the arming to the re-seat
// is the press's window; after the re-seat the seat's own get-out takes it (its press gate wants the key seen up). The
// plain ride-along, with no press, still sits him down again.
inline bool ReseatKeptOnPress(bool pending, bool pressRose) { return pending && !pressRose; }

// Infinity Mode's hunger, as the player update runs it for every uPlayer, P2 included (0x1401320FD-0x140132161, only
// with sMain+0x20E1C & 4): the frame's step [0x14115D740] goes into +0x1508; once that is over 2.0 (0x140C64FA8) the
// Frank loses 1 vital (AddVital(-1), 0x14013214C) and it loses 3.0 (0x140FE36C8). The step is 30 x the frame's measured
// time (QueryPerformanceCounter, 0x14003BCE0), at most 30 / 31 (below 31 fps the whole game slows), or a fixed 1.0 a
// frame in the game's 30 fps mode (config DISPLAY Framerate 0: sMain+0x20240). So a Frank starves by 1 vital each 3.0 of
// steps, 0.1 s of game time: 10 a second at any frame rate (test 63: the host 10.0 a second at 143 fps, the guest's own
// share 10.0 at 43 fps). Returns the vital lost (0 or 1).
constexpr size_t kHungerAcc = 0x1508;  // uPlayer: float, the hunger's step total
constexpr float  kHungerOver = 2.0f, kHungerCost = 3.0f;
inline int InfinityHungerStep(float& acc, float step)
{
    acc += step;
    if (!(acc > kHungerOver)) return 0;
    acc -= kHungerCost;
    return 1;
}
// The partner's puppet (P2) starves in our game too, and on the host that loss went to the guest as damage on top of his
// own game's hunger (test 63: 20 a second). Each Frank's hunger is his own game's, so P2's total is held at this each
// frame and on its spawn: far below the threshold, so even frames we miss never reach it (over 9 hours of steps). Only
// in Infinity Mode (PuppetHungerHeld: the game mode's bit 2, as the hunger itself): in any other mode +0x1508 is left
// as the game has it (review-v013y B).
constexpr float    kPuppetHungerHold = -1.0e6f;
constexpr uint32_t kGameModeInfinity = 4;  // sMain+0x20E1C (drcoop.cpp kMainGameMode)
inline bool PuppetHungerHeld(uint32_t gameMode) { return (gameMode & kGameModeInfinity) != 0; }

// The guest's way into a host's Infinity game (test 63, item 73): every slot of his reads as the host's save, an
// Infinity start, and the title offered no CONTINUE for it (its slot state +0xA0 is not 1, 0x14020CEA8; why: not read)
// and no Infinity entry (his own unlocks go into the merge, inferred), so his only way in is NEW GAME 72 HOUR MODE: his own new game and its intro
// (event kIntroEvent), while the host holds its world ("Waiting for partner to finish intro..."; 188 s until his Space
// skipped it). His own intro with the host in Infinity Mode (`hostGameMode`, the mode word of the host's world ticks;
// `hostModeKnown`: one came since the session began and the host plays) is skipped by the game's own skip: every skip
// check of its scene steps (drcoop.cpp kSkipChecks: GetButtonPressed of the skip action) answers yes, as his Space did.
// A 72-hour or Overtime host keeps D4 (both play the intro); an intro the host's start injected never plays here
// (HostStartPlaysHere).
inline bool OwnIntroSkipped(bool guestLinked, bool inScene, uint32_t eventId, bool ownIntro, bool hostModeKnown,
                            uint32_t hostGameMode)
{
    return guestLinked && inScene && eventId == kIntroEvent && ownIntro && hostModeKnown &&
           (hostGameMode & kGameModeInfinity) != 0;
}

// Guest: the host's damage to our Frank (P2 there) as one ledger of its running total. Each PartnerHit says the total
// after it; PlayerHit (10 Hz, unreliable) says the total now. What a hit cost arrives with its PartnerHit; a part of the
// total that no PartnerHit has covered after kHostHitGraceMs (lost, late, or damage outside the hit path) is taken
// directly. `seen` only grows, so nothing is taken twice.
constexpr uint32_t kHostHitGraceMs = 1500;
// The grace on a link: two round trips and 200 ms, from 300 ms to kHostHitGraceMs (a lethal blow outside the hit path
// waited the full 1.5 s).
inline uint32_t HostHitGrace(uint32_t rttMs)
{
    const uint32_t g = rttMs * 2 + 200;
    return g < 300 ? 300 : g > kHostHitGraceMs ? kHostHitGraceMs : g;
}
struct HostHitLedger {
    uint32_t session = 0;
    uint32_t seen = 0;      // the host's total accounted for here
    uint32_t lagTotal = 0;  // a total PlayerHit showed ahead of `seen` ...
    uint32_t lagSince = 0;  // ... since then (0 = none)
    // A PartnerHit: vital still owed here (this hit's cost, plus any older part not taken yet).
    uint32_t Event(uint32_t sess, uint32_t total, uint32_t loss)
    {
        if (sess != session) {  // (a new session: what came before this hit is not ours)
            session = sess;
            seen = total > loss ? total - loss : 0;
            lagSince = 0;
        }
        const uint32_t owed = total > seen ? total - seen : 0;
        if (total > seen) seen = total;
        if (lagSince && seen >= lagTotal) lagSince = 0;
        return owed;
    }
    // A PlayerHit at `now` (a nonzero clock): vital to take directly (a part of the total no PartnerHit covered in time).
    uint32_t Total(uint32_t sess, uint32_t total, uint32_t now, uint32_t graceMs = kHostHitGraceMs)
    {
        if (sess != session) {  // (the baseline: as before protocol 56)
            session = sess;
            seen = total;
            lagSince = 0;
            return 0;
        }
        if (lagSince && seen >= lagTotal) lagSince = 0;
        if (total <= seen) return 0;
        if (!lagSince) {
            lagSince = now ? now : 1;
            lagTotal = total;
            return 0;
        }
        if (now - lagSince < graceMs) return 0;
        const uint32_t take = lagTotal - seen;
        seen = lagTotal;
        lagSince = 0;
        return take;
    }
};

// The side a hit came from, as the game classes it for a Frank (0x14014C670 writes record +0x90): `facing` is the
// victim's forward on the ground (x, z: (0, 0, 1) turned by his yaw, 0x140019020), `dir` the hit's direction (+0x40).
// 0 from the front (dir against the facing, past cos 135 deg: 0x140CD95A4), 1 from behind (along it, within cos 45 deg:
// 0x140C64F8C), else 2 or 3 by the sign of the cross product's y (dir x facing). -1: no facing.
inline int HitSide(const float* facing, const float* dir)
{
    const float n = sqrtf(facing[0] * facing[0] + facing[1] * facing[1]);
    if (!(n > 1e-4f)) return -1;
    const float fx = facing[0] / n, fz = facing[1] / n;
    const float dot = fx * dir[0] + fz * dir[2];
    if (dot < cosf(2.3561945f)) return 0;
    if (dot > cosf(0.7853982f)) return 1;
    return dir[0] * fz - dir[2] * fx > 0.0f ? 3 : 2;
}

// The partner's throws P2 does not play: weapon actions 5, 17, 32, 45 are skipped on P2 (P2GateHook) and ThrowP2Copy
// throws P2's copy at his release. The AIM and ATTACK that made the throw (aim held, attack to let go) then reached P2's
// empty hand and started a spit or a stance there (11-22 driven test: P2 in mode 1 action 30 with an empty hand, its hand
// joint 121 cm out, while the partner was in 17 / 5). While he throws (`inThrow`), and kThrowSwallowMs after P2's copy
// flew (`afterThrow`), those buttons are kept from P2 until let go; at once again when his state shows a mode-1 action
// P2 plays (`partnerUses`: his game took them for it, a stance, a spit). In the window after the throw a new press is
// his next item's once his hand holds one (`handReady`: another item in his newest state, or a shot of his since the
// throw; 11-22 review: a hip-gun press there was kept and its shot forced late); one already kept stays kept.
constexpr uint32_t kThrowSwallowMs = 500;
constexpr uint64_t kThrowButtons = (1ull << 8) | (1ull << 0xA);  // AIM_WEAPON, ATTACK
inline bool ThrowSkippedOnP2(uint8_t mode, uint8_t action)
{
    return mode == 1 && (action == 5 || action == 17 || action == 32 || action == 45);
}
// `partnerUses`: his game took the buttons for another mode-1 action, as P2 is shown him (the render-time sample; his
// newest state without one). Not at his newest alone: it runs a render delay ahead of P2's replay, and the buttons let
// go there started his spit after a throw on P2 50-90 ms before the shown sample did (11-22: every "P2 mode 1 action 30
// ...; the partner's mode 1 action 17" line). Never while his newest is in a throw (a swing chained into a throw aim:
// shown still the swing, the aim's AIM kept).
inline bool ThrowButtonsUsed(bool shown, uint32_t shownRno, bool newest, uint32_t newestRno)
{
    if (newest && ThrowSkippedOnP2(static_cast<uint8_t>(newestRno), static_cast<uint8_t>(newestRno >> 8))) return false;
    if (!shown && !newest) return false;
    const uint32_t rno = shown ? shownRno : newestRno;
    return (rno & 0xFF) == 1 && !ThrowSkippedOnP2(1, static_cast<uint8_t>(rno >> 8));
}
struct ThrowSwallow {
    uint64_t swallowed = 0;
};
inline uint64_t ThrowSwallowFrame(ThrowSwallow& s, uint64_t actions, bool inThrow, bool afterThrow, bool partnerUses,
                                  bool handReady)
{
    if (partnerUses) s.swallowed = 0;
    else if (inThrow || (afterThrow && !handReady)) s.swallowed |= actions & kThrowButtons;
    s.swallowed &= actions;
    return actions & ~s.swallowed;
}

// The hand items whose stand and ready steps fire from the hip: the cases of 0x1401F3210 (stand) and 0x1401F23D0 (mode 0
// action 2) that copy the gun's shot data and run its shot step, the same list the recoil countdown 0x1401F6720 serves.
inline bool HipGun(uint16_t id)
{
    switch (id) {
    case 0x1E: case 0x3A: case 0x3C: case 0x4B: case 0x52: case 0x6A: case 0x72: case 0x86: case 0x87: case 0x9D: case 0xFA:
        return true;
    default:
        return false;
    }
}

// Mode-0 actions whose step 0 copies the hand gun's shot data (rate +0x2278 from its record +0x34, shot motions +0x15D6 /
// +0x15D8): the stand handler 0x1401F3210 (actions 0, 28, 29, 32, 38, 39 in table 0x1411DAD70) through 0x1401EF890, and
// action 2 (0x1401F23D0) through 0x1401EF770. Nothing else writes the rate.
inline bool ShotDataAction(uint8_t mode, uint8_t action)
{
    if (mode != 0) return false;
    switch (action) {
    case 0: case 2: case 28: case 29: case 32: case 38: case 39: return true;
    default: return false;
    }
}

// P2's hand just changed (another item object). The hand-over (GiveHeldItem 0x1401F5180) clears the rate, the recoil and the
// held-fire latch (UpdateHold 0x140132C40 zeroes +0x2174..+0x2333); our own Frank's switch then ends and his stand step 0
// copies the new gun's rate, but P2 is handed its item in place, so a P2 already past step 0 kept rate 0 and fired at every
// replayed press. Its step goes back to 0 then, and the game's own step sets the gun's data.
inline bool RefreshShotData(uint8_t mode, uint8_t action, uint8_t step, uint16_t handId)
{
    return HipGun(handId) && ShotDataAction(mode, action) && step != 0;
}

// The partner's shots new in a state (PlayerState.shots: aimed and hip, wrapping), at most kMaxShotsPending; none before a
// first count is known, or from an older state.
constexpr uint32_t kMaxShotsPending = 8;
inline uint32_t NewShots(bool known, uint16_t seen, uint16_t now)
{
    const int16_t d = static_cast<int16_t>(static_cast<uint16_t>(now - seen));
    if (!known || d <= 0) return 0;
    return static_cast<uint32_t>(d) < kMaxShotsPending ? static_cast<uint32_t>(d) : kMaxShotsPending;
}

// The partner's shots for P2 to fire (aimed or hip: one queue, whichever of P2's shot steps comes first fires it), each at
// the partner's clock of the state that told of it. P2 replays his pad a render delay late, so a shot is due once that
// replay reaches its time (P2's own check then sees the replayed ATTACK), and gone kShotDueMs after.
constexpr uint32_t kShotDueMs = 600, kShotForceMs = 150;  // gone after / P2's check said no that long: fired anyway
// P2's own yes counts this long before its shot's time: the replayed press (a semi-automatic gun's only yes) shows up to
// a state interval before the state that told of the shot (11-17 review: every such shot was forced, 150-250 ms late).
constexpr uint32_t kShotEarlyMs = 60;
// Each shot carries the hand item of the state that told of it (PlayerState.heldItem): one told with another item than
// P2 holds when it would fire is dropped (DropOtherItem), not fired from P2's new item (11-22 review, finding 5: a shot
// left from before a switch forced one from the next item). P2's hand follows his newest state, a render delay ahead of
// the shots' times, so a shot told just before his switch is dropped too. A shot told with no item in his hand (0xFFFF:
// a gun let go of in the frame of its last shot) is kept for whatever P2 holds.
// Protocol 71: each shot also keeps its serial (his count's value for it: `newest` is the state's count, the count new
// shots end there), so P2's shells of that shot take his rays for it (ShotRayStore). When more are told than fit, the
// first of them are kept, each with its own serial.
struct ShotQueue {
    uint32_t t[kMaxShotsPending] = {};
    uint16_t item[kMaxShotsPending] = {};
    uint16_t serial[kMaxShotsPending] = {};
    uint32_t n = 0;
    void Add(uint32_t count, uint32_t at, uint16_t hand, uint16_t newest = 0)
    {
        for (uint32_t i = 0; i < count && n < kMaxShotsPending; ++i) {
            t[n] = at;
            serial[n] = static_cast<uint16_t>(newest - (count - 1 - i));
            item[n++] = hand;
        }
    }
    uint16_t Front() const { return n ? serial[0] : 0; }  // (the next shot's serial; 0 with none)
    uint16_t FrontItem() const { return n ? item[0] : 0xFFFF; }  // (its hand item in his state; none: 0xFFFF)
    // Only shots P2 could fire now (due, or within kShotEarlyMs for its own yes) are compared: P2's hand change can lag
    // his newest state (SyncP2Item's 500 ms between changes, the empty hand first out of mode 1).
    uint32_t DropOtherItem(uint16_t hand, uint32_t rt)  // (the ones dropped: count)
    {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (item[i] == hand || item[i] == 0xFFFF || static_cast<int32_t>(rt + kShotEarlyMs - t[i]) < 0) {
                t[kept] = t[i];
                serial[kept] = serial[i];
                item[kept++] = item[i];
            }
        const uint32_t k = n - kept;
        n = kept;
        return k;
    }
    bool Due(uint32_t rt) const { return n && static_cast<int32_t>(rt - t[0]) >= 0; }
    bool DueForOwn(uint32_t rt) const { return Due(rt + kShotEarlyMs); }  // (P2's own yes takes it a little early)
    uint32_t Age(uint32_t rt) const { return Due(rt) ? rt - t[0] : 0; }
    void Pop()
    {
        if (!n) return;
        for (uint32_t i = 1; i < n; ++i) {
            t[i - 1] = t[i];
            serial[i - 1] = serial[i];
            item[i - 1] = item[i];
        }
        --n;
    }
    uint32_t Expire(uint32_t rt)  // (the ones gone: count)
    {
        uint32_t k = 0;
        while (n && static_cast<int32_t>(rt - t[0]) > static_cast<int32_t>(kShotDueMs)) {
            Pop();
            ++k;
        }
        return k;
    }
};

// P2's hip shot steps (drcoop.cpp HipShotGate), at each update P2 stands or moves with a hip-fire gun. `own`: P2's own
// fire check said yes this update (+0x155A); `canForce`: the gun could fire now (no recoil or hand block, ammo, a model).
//   Fire:   P2's own yes with a shot due: kept, the step fires it.
//   Refuse: P2's own yes with none due: +0x155A cleared, so no shot and no recoil. Nothing is used up, so a held-fire gun,
//           whose check says yes every frame while ATTACK is held, is refused the same way each frame.
//   Force:  a due shot P2's check did not take: fired once it has waited kShotForceMs, or at once when P2's own yes was
//           refused within kShotLateMs before (its press showed more than kShotEarlyMs ahead of the state).
//   Pass:   nothing to do (no shot due, or the gun cannot fire yet).
// Only Fire and Force use a shot up.
constexpr uint32_t kShotLateMs = 250;
enum class ShotCall : uint8_t { Pass, Fire, Refuse, Force };
struct HipShotGate {
    uint32_t refusedAt = 0;  // P2's replay time at its last refused yes
    bool     refused = false;
};
inline ShotCall HipShot(ShotQueue& q, HipShotGate& g, bool own, uint32_t rt, bool canForce)
{
    if (own) {
        if (q.DueForOwn(rt)) {
            q.Pop();
            g.refused = false;
            return ShotCall::Fire;
        }
        g.refused = true;
        g.refusedAt = rt;
        return ShotCall::Refuse;
    }
    if (!canForce || !q.Due(rt)) return ShotCall::Pass;
    const bool pressedEarly = g.refused && rt - g.refusedAt <= kShotLateMs;
    if (q.Age(rt) < kShotForceMs && !pressedEarly) return ShotCall::Pass;
    q.Pop();
    g.refused = false;
    return ShotCall::Force;
}

// --- start parity (animation pass step 1: measurement only) ---
// Action starts of P2 (its own unit, each frame, at P2's replay time) are matched one to one against the starts of the
// partner's Frank (each of his states, at the state's time), both on the partner's clock, within kStartWindowMs and per
// class. P2 starts with no partner start are "extra" (P2 did something his game did not), partner starts with no P2 start
// "missing".
constexpr uint32_t kStartWindowMs = 250;
enum StartClass : uint8_t {
    kStShot,    // shots fired, aimed (weapon action 38's yes) and hip (a hip shot step with +0x155A set); the
                // partner's from PlayerState.shots
    kStStance,  // mode 1 action 38: a gun's aimed stance
    kStSwing,   // the other mode-1 actions (swings, combos, item uses not listed here)
    kStJump,    // mode 0 jumps 16, 17: the JUMP press (GetButtonPressed(9) at 0x1401EE8B6 / 0x1401EEA21)
    kStFall,    // mode 0 falls 9, 0x1B: no button; the chooser's in-air picks (0x1401EDFBB, 0x1401EE031)
    kStThrow,   // mode 1 throws / let-go 5, 17, 32, 45
    kStSpit,    // mode 1 action 30
    kStItem,    // mode 0 hand changes 14, 20, 31, 42
    kStHeld,    // mode 3, any hold kind (zombie grabs, psychopath holds, grapples, carries)
    kStReact,   // mode 2 but the hard landing (hits, knockdowns, staggers, deaths)
    kStLand,    // mode 2 action 19: a hard landing (motion 0x205 and the fall damage check)
    kStOther1,  // mode 1: grapples 14 / 29, eating 27, queen jar 28, 37, skateboard 39, take while holding 47 / 48
    kStClasses,
    kStNone = 0xFF
};
constexpr uint8_t kHardLandingAction = 19;
inline uint8_t StartClassOf(uint8_t mode, uint8_t action)
{
    switch (mode) {
    case 0:
        if (action == 16 || action == 17) return kStJump;
        if (action == 9 || action == 0x1B) return kStFall;
        if (action == 14 || action == 20 || action == 31 || action == 42) return kStItem;
        return kStNone;
    case 1:
        switch (action) {
        case 38: return kStStance;
        case 5: case 17: case 32: case 45: return kStThrow;
        case 30: return kStSpit;
        case 14: case 27: case 28: case 29: case 37: case 39: case 47: case 48: return kStOther1;
        default: return kStSwing;
        }
    case 2: return action == kHardLandingAction ? kStLand : kStReact;
    case 3: return kStHeld;
    default: return kStNone;
    }
}
// A start's (mode, action), for the "his starts P2 neither ran nor followed" ids.
inline uint16_t StartId(uint8_t mode, uint8_t action) { return static_cast<uint16_t>(mode << 8 | action); }
// The starts the start ring keeps (step 6a): every counted class but the shots, which PlayerState.shots counts at their
// own hooks (no (mode, action) is of class kStShot), with an action the wire can carry (net::kStartActions).
constexpr uint8_t kStartActions = 64;
inline bool StartInRing(uint8_t mode, uint8_t action)
{
    return action < kStartActions && StartClassOf(mode, action) != kStNone;
}
// What the ring tells of a start (net::StartEntry.flags): a re-pick of the action he was in (its step back to 0); a
// state diff of the sender's own states showed it (the start parity line's partner side saw it); only a mode runner
// look saw it, as it ended within its update (an update entry / exit diff misses it); it ended before it was told.
constexpr uint8_t kStartRepick = 1, kStartShown = 2, kStartInside = 4, kStartEnded = 8, kStartFlags = 0x0F;

// A Frank's sampled action state: rno mode, action (mode 3: the hold kind), step.
struct ActState {
    uint8_t mode, action, step;
    bool    valid;
};
// The class of the action that started between two samples, or kStNone. A start is a new (mode, action), or the same
// one with its step gone back (re-entered). Not seen: the same single-step action re-entered between two samples (its
// step stays 1), and an action that began and ended between two samples. Nothing starts from an invalid sample.
inline uint8_t ActionStart(const ActState& prev, const ActState& cur)
{
    if (!prev.valid || !cur.valid) return kStNone;
    if (cur.mode == prev.mode && cur.action == prev.action && cur.step >= prev.step) return kStNone;
    return StartClassOf(cur.mode, cur.action);
}
// The start the counters book from two samples (NotePartnerStarts, FollowParityStep): ActionStart, less a hold's step
// loop (mode 3, the same kind, its step gone back to a value other than 0), which is one hold, not a start each time
// (11-24: Brock's hold looped about every 1.6 s; his ring told 1 held start, the follow's diff booked 46). A step back
// to 0 stays a start (a re-pick, as ObserveStart tells it). OwnStartsFill's shown flag keeps ActionStart.
inline uint8_t CountedStart(const ActState& prev, const ActState& cur)
{
    if (prev.valid && cur.valid && cur.mode == 3 && prev.mode == 3 && cur.action == prev.action && cur.step != 0)
        return kStNone;
    return ActionStart(prev, cur);
}

// The start parity line's windows (drcoop.cpp StartParityFrame): `lenMs` long on the host's clock (`hostClock`: the
// host, or a guest that knows the host's; else our own). Log: the window index moved on the same clock. Skip: the first
// window, or the clock changed (the guest learned the host's, or lost it): the index jumped, so that partial window's
// counts are dropped unlogged and a window starts afresh.
enum class WindowStep { Same, Log, Skip };
struct ParityWindow {
    bool     started;
    bool     hostClock;
    uint32_t index;
};
inline WindowStep ParityWindowStep(ParityWindow& w, bool hostClock, uint32_t clockNow, uint32_t lenMs)
{
    const uint32_t index = clockNow / lenMs;
    if (!w.started || w.hostClock != hostClock) {
        w = {true, hostClock, index};
        return WindowStep::Skip;
    }
    if (index == w.index) return WindowStep::Same;
    w.index = index;
    return WindowStep::Log;
}

// His starts P2 neither ran nor followed (the missing), counted by (mode, action) id: the first kMissedIds ids seen,
// the rest together.
constexpr int kMissedIds = 16;
struct MissedId {
    uint16_t id;
    uint32_t n;
};
// The by-serial matcher's lag (P2's start minus his, matched pairs): 10 ms bins from -kStartWindowMs to +kStartWindowMs.
constexpr int kLagBins = static_cast<int>(2 * kStartWindowMs / 10 + 1);
struct StartCounts {
    uint32_t matched[kStClasses];
    uint32_t extra[kStClasses];     // P2 starts with no partner start within the window
    uint32_t missing[kStClasses];   // partner starts with no P2 start within the window
    uint32_t followed[kStClasses];  // of the matched, those whose P2 start was P2 following him (his own state shown)
    uint32_t extraFollowed[kStClasses];  // of the extra, those P2 showed by following him
    MissedId missedIds[kMissedIds];
    uint32_t missedOther;                // missing starts past the first kMissedIds ids
    // preferId only (the start serials line): pairs of another (mode, action); of the missing, those no state of his
    // showed, his re-picks, those only a runner look saw (net::StartEntry.flags); the pairs' lag
    uint32_t otherAction, missingUnshown, missingRepick, missingInside;
    uint32_t lag[kLagBins];
    void Missed(uint16_t id)
    {
        for (MissedId& m : missedIds) {
            if (m.n && m.id != id) continue;
            m.id = id;
            ++m.n;
            return;
        }
        ++missedOther;
    }
    // The `k` most missed ids, most first (ties: the first seen); returns how many there are.
    int TopMissed(MissedId* out, int k) const
    {
        int n = 0;
        bool used[kMissedIds] = {};
        while (n < k) {
            int best = -1;
            for (int i = 0; i < kMissedIds; ++i)
                if (missedIds[i].n && !used[i] && (best < 0 || missedIds[i].n > missedIds[best].n)) best = i;
            if (best < 0) break;
            used[best] = true;
            out[n++] = missedIds[best];
        }
        return n;
    }
};

// P2's starts are not counted in the first kSpawnSkipMs after P2 was made (11-22: the host's P2 entered 0.14 within
// 60 ms of each "spawned P2", 10 item extras that were the spawn's own hand-over); nor his, which P2 could not have run.
constexpr uint32_t kSpawnSkipMs = 500;
inline bool ParityPastSpawn(bool spawned, uint32_t sinceSpawnMs) { return !spawned || sinceSpawnMs >= kSpawnSkipMs; }

// The matcher's clock while P2 waits to follow him (the host's 250 ms for a reaction or hold): no later than a window
// past the time of the state it waits on, so his start there is not settled as missing before P2's follow start,
// stamped with that time, comes.
inline uint32_t ParityClock(uint32_t clock, bool waiting, uint32_t sinceT)
{
    const uint32_t hold = sinceT + kStartWindowMs;
    return waiting && static_cast<int32_t>(clock - hold) > 0 ? hold : clock;
}

// The one-to-one matcher. Add() takes each side's starts in about time order (sorted on insert); Resolve(clock) settles
// every start whose window ended before `clock` (the older of the two sides' clocks: then all its candidates are in),
// earliest first, each against the earliest unmatched start of the same class on the other side within the window.
// A P2 start `follow`: P2 followed his pose (step 3) and was posed with it, so it shows his state, and matches as any
// other (rules::FollowParityStep).
// preferId (the start serials line, step 6a; off for the start parity line): among the starts of the class within the
// window, the earliest of the same (mode, action) first, else the earliest; a pair of two ids counts as another
// action. It also counts the pairs' lag and his missing starts by their ring flags.
struct StartMatcher {
    enum Side : int { kP2 = 0, kPartner = 1 };
    static constexpr uint32_t kCap = 64;
    struct Entry {
        uint32_t t;
        uint8_t  cls;
        bool     follow;
        uint16_t id;     // (mode, action): StartId
        uint8_t  flags;  // his, by serial: net::StartEntry.flags (kStartShown ...)
    };
    Entry       pend[2][kCap];
    uint32_t    n[2] = {0, 0};
    StartCounts counts = {};
    bool        preferId = false;

    void Add(int side, uint32_t t, uint8_t cls, bool follow = false, uint16_t id = 0xFFFF, uint8_t flags = 0)
    {
        if (cls >= kStClasses) return;
        while (n[side] == kCap) SettleFirst();  // (full: the oldest starts are settled early, until this side has room)
        Entry* e = pend[side];
        uint32_t i = n[side]++;
        while (i && static_cast<int32_t>(e[i - 1].t - t) > 0) {
            e[i] = e[i - 1];
            --i;
        }
        e[i] = {t, cls, follow, id, flags};
    }
    void Resolve(uint32_t clock)
    {
        for (;;) {
            const int s = First();
            if (s < 0 || static_cast<int32_t>(clock - pend[s][0].t) <= static_cast<int32_t>(kStartWindowMs)) return;
            SettleFirst();
        }
    }
    void Discard() { n[0] = n[1] = 0; }  // (P2 gone, area change, link down: nothing pending is counted)
    StartCounts Take()
    {
        const StartCounts c = counts;
        counts = {};
        return c;
    }

  private:
    int First() const
    {
        if (!n[0]) return n[1] ? 1 : -1;
        if (!n[1]) return 0;
        return static_cast<int32_t>(pend[1][0].t - pend[0][0].t) < 0 ? 1 : 0;
    }
    void Remove(int side, uint32_t i)
    {
        for (uint32_t k = i + 1; k < n[side]; ++k) pend[side][k - 1] = pend[side][k];
        --n[side];
    }
    void SettleFirst()
    {
        const int s = First();
        if (s < 0) return;
        const Entry e = pend[s][0];
        Remove(s, 0);
        const int o = 1 - s;
        int pick = -1;
        for (uint32_t k = 0; k < n[o]; ++k) {
            const int32_t d = static_cast<int32_t>(pend[o][k].t - e.t);
            if (d > static_cast<int32_t>(kStartWindowMs)) break;
            if (pend[o][k].cls != e.cls || d < -static_cast<int32_t>(kStartWindowMs)) continue;
            if (pick < 0) pick = static_cast<int>(k);
            if (!preferId || pend[o][k].id == e.id) {
                pick = static_cast<int>(k);
                break;
            }
        }
        if (pick >= 0) {
            const Entry m = pend[o][pick];
            if (e.follow || m.follow) ++counts.followed[e.cls];
            if (preferId) {
                if (m.id != e.id) ++counts.otherAction;
                const int32_t lag = static_cast<int32_t>(s == kP2 ? e.t - m.t : m.t - e.t);  // (P2's minus his)
                ++counts.lag[(lag + static_cast<int32_t>(kStartWindowMs)) / 10];
            }
            Remove(o, static_cast<uint32_t>(pick));
            ++counts.matched[e.cls];
            return;
        }
        if (s == kP2) {
            ++counts.extra[e.cls];
            if (e.follow) ++counts.extraFollowed[e.cls];
        } else {
            ++counts.missing[e.cls];
            counts.Missed(e.id);
            if (preferId) {
                counts.missingUnshown += (e.flags & kStartShown) == 0;
                counts.missingRepick += (e.flags & kStartRepick) != 0;
                counts.missingInside += (e.flags & kStartInside) != 0;
            }
        }
    }
};

// The lag (ms, 10 ms steps: a bin's low end) below which `pct` percent of the pairs lie; false with no pairs.
inline bool LagPercentile(const uint32_t (&bins)[kLagBins], uint32_t pct, int32_t* ms)
{
    uint64_t total = 0;
    for (uint32_t b : bins) total += b;
    if (!total) return false;
    const uint64_t want = (total * pct + 99) / 100;  // (at least one pair)
    uint64_t sum = 0;
    for (int b = 0; b < kLagBins; ++b) {
        sum += bins[b];
        if (sum >= want) {
            *ms = b * 10 - static_cast<int32_t>(kStartWindowMs);
            return true;
        }
    }
    *ms = static_cast<int32_t>(kStartWindowMs);
    return true;
}

// --- the start ring and parity by serial (animation step 6a: measurement only) ---
// A diff of his states misses a re-pick of the action he is in and a start that begins and ends between two states:
// the chooser 0x1401EDF60 writes the whole rno with step 0 on every pick, and the dispatcher 0x140131D10 runs the
// mode runner (slots 0x1411B5E50-68, whose only reads are its two calls) which runs the action's handler at once, so
// step 0 can be gone within one update. Each Frank's rno is looked at on each runner's entry and exit (drcoop.cpp
// ModeRunnerHook) and on his update's entry and exit; the sender's starts of the last second ride in every state with
// a serial each (StartRing, net::PlayerState.starts), and the receiver matches them one to one against P2's starts
// (StartIntake, a StartMatcher with preferId: the start serials line).

// One look at a Frank's rno against the last. A start: a new (mode, action) the ring keeps (StartInRing), or the same
// one with its step back at 0 from another (a re-pick). A step gone back to another value is none. The first look
// after a reset only primes.
struct StartObs {
    bool    primed = false;
    uint8_t mode = 0, action = 0, step = 0;
};
enum class StartSeen : uint8_t { None, Changed, Start, Repick };  // (Changed: another (mode, action), not a start)
inline StartSeen ObserveStart(StartObs& o, uint32_t rno)
{
    const uint8_t mode = static_cast<uint8_t>(rno), action = static_cast<uint8_t>(rno >> 8),
                  step = static_cast<uint8_t>(rno >> 16);
    const StartObs was = o;
    o.primed = true;
    o.mode = mode;
    o.action = action;
    o.step = step;
    if (!was.primed) return StartSeen::None;
    if (mode != was.mode || action != was.action) return StartInRing(mode, action) ? StartSeen::Start : StartSeen::Changed;
    return step == 0 && was.step != 0 && StartInRing(mode, action) ? StartSeen::Repick : StartSeen::None;
}

// One Frank's starts, one update at a time: looks at the update's entry (kLookUpdateIn: the holds and the mod's own
// writes made between updates), each runner's entry and exit, and the update's exit, in that order. A start's motion is
// layer 0's at the first exit look its action still runs at (its handler set it there); one that ended within its
// update is ended, with its length, and inside when a runner look saw it (an update entry / exit diff does not).
// StartUpdateEnd gives the update's starts at its exit (the sender's job thread: one lock, only with starts).
enum StartLookAt : uint8_t { kLookUpdateIn, kLookRunnerIn, kLookRunnerOut, kLookUpdateOut };
constexpr uint32_t kStartsPerUpdate = 4;
constexpr uint8_t  kStartAtRunner = 0x80;  // (FrankStarts only: seen at a runner look)
struct StartRec {
    uint32_t id;       // the watch's count: the start before it is id - 1
    uint32_t t;        // when (ms, nonzero)
    uint32_t len;      // with kStartEnded: how long it ran
    uint32_t prevEnd;  // when start id - 1 ended if before this one began (0: as this one began, or told already)
    uint16_t motion;   // layer 0 (0xFFFF: none seen)
    uint16_t item;     // the hand item (0xFFFF: none)
    uint8_t  mode, action, flags;
};
struct StartLookInfo {
    uint32_t t;
    uint16_t motion, item;
};
struct FrankStarts {
    StartObs obs;
    uint32_t nextId = 1;
    uint32_t openId = 0, openT = 0;      // the newest start while its action runs (0: none) ...
    bool     openHere = false;           // ... one of this update's (held[n - 1])
    bool     motionDue = false;          // held[n - 1] waits for an exit look
    uint32_t endedId = 0, endedT = 0;    // the last earlier update's start that ended (kept for the next one's prevEnd)
    bool     endedTold = false;          // ... given by StartUpdateEnd already
    StartRec held[kStartsPerUpdate];
    uint32_t n = 0;
    uint32_t over = 0;                   // starts past kStartsPerUpdate in one update (not told)
};
// `info` (called only when a start or an end is seen, or a motion is due): the time, layer 0's motion, the hand item.
template <class Info> inline void StartLook(FrankStarts& w, StartLookAt at, uint32_t rno, Info info)
{
    const StartSeen seen = ObserveStart(w.obs, rno);
    const bool exitLook = at == kLookRunnerOut || at == kLookUpdateOut;
    if (seen == StartSeen::None) {
        if (w.motionDue && exitLook) {
            w.held[w.n - 1].motion = info().motion;
            w.motionDue = false;
        }
        return;
    }
    const StartLookInfo now = info();
    if (w.openId) {  // (the start running ends here)
        if (w.openHere) {
            StartRec& r = w.held[w.n - 1];
            r.flags |= kStartEnded;
            r.len = now.t - r.t;
        } else {
            w.endedId = w.openId;
            w.endedT = now.t;
            w.endedTold = false;
        }
        w.openId = 0;
        w.openHere = w.motionDue = false;
    }
    if (seen == StartSeen::Changed) return;
    const uint32_t id = w.nextId++;
    if (w.n == kStartsPerUpdate) {
        ++w.over;
        return;
    }
    StartRec& r = w.held[w.n++];
    r = StartRec{};
    r.id = id;
    r.t = now.t;
    r.mode = w.obs.mode;
    r.action = w.obs.action;
    r.flags = static_cast<uint8_t>((seen == StartSeen::Repick ? kStartRepick : 0) |
                                   (at == kLookRunnerIn || at == kLookRunnerOut ? kStartAtRunner : 0));
    r.item = now.item;
    r.motion = exitLook ? now.motion : 0xFFFF;
    if (w.endedId && w.endedId == id - 1) r.prevEnd = w.endedT;
    w.motionDue = !exitLook;
    w.openId = id;
    w.openT = now.t;
    w.openHere = true;
}
// After the update's exit look: its starts, oldest first (at most kStartsPerUpdate), ended / inside settled; the one
// still running stays open. `endId` / `endT`: an earlier update's start that ended in this update and that no start of
// it tells (prevEnd), else 0.
// A fresh look (another Frank, the watch off a while, a flush): nothing starts from the next look; the ids go on.
inline void StartReprime(FrankStarts& w)
{
    const uint32_t next = w.nextId;
    w = FrankStarts();
    w.nextId = next;
}
inline uint32_t StartUpdateEnd(FrankStarts& w, StartRec* out, uint32_t* endId, uint32_t* endT)
{
    *endId = *endT = 0;
    if (w.endedId && !w.endedTold) {
        w.endedTold = true;
        if (!(w.n && w.held[0].id == w.endedId + 1)) {
            *endId = w.endedId;
            *endT = w.endedT;
        }
    }
    const uint32_t k = w.n;
    for (uint32_t i = 0; i < k; ++i) {
        StartRec r = w.held[i];
        if ((r.flags & kStartEnded) && (r.flags & kStartAtRunner)) r.flags |= kStartInside;
        r.flags &= kStartFlags;
        out[i] = r;
    }
    w.n = 0;
    w.openHere = w.motionDue = false;
    return k;
}

// Our edge presses (NetFrame's input: the cause ids), for a start's cause: those pressed within kStartCauseMs before it.
// The cause ids are rules::kFollowEdgeButtons but the camera reset 0x15 (no Frank action starts on it): one bit each.
constexpr uint32_t kStartCauseMs = 150;
constexpr uint8_t  kStartCauseIds[8] = {6, 7, 9, 0xA, 0xB, 0xD, 0x12, 0x13};
inline uint8_t StartCauseBits(uint64_t edges)
{
    uint8_t bits = 0;
    for (int k = 0; k < 8; ++k)
        if ((edges >> kStartCauseIds[k]) & 1) bits |= static_cast<uint8_t>(1u << k);
    return bits;
}
struct PressHistory {
    static constexpr uint32_t kCap = 16;
    uint32_t t[kCap] = {};
    uint8_t  bits[kCap] = {};
    uint32_t head = 0, n = 0;  // (the newest kCap frames that pressed any)
    void Note(uint32_t at, uint8_t b)
    {
        if (!b) return;
        t[head] = at;
        bits[head] = b;
        head = (head + 1) % kCap;
        if (n < kCap) ++n;
    }
    uint8_t Cause(uint32_t start) const
    {
        uint8_t c = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t k = (head + kCap - 1 - i) % kCap;
            const int32_t before = static_cast<int32_t>(start - t[k]);
            if (before >= 0 && before <= static_cast<int32_t>(kStartCauseMs)) c |= bits[k];
        }
        return c;
    }
};

// The sender's ring (NetFrame, main thread): its Frank's newest kStartRingCap starts no older than kStartRingMs, oldest
// first, each with a serial (seq: the newest given, wrapping). Entries leave only from the old end (expired, pushed
// out) or all at once (Flush: our area or Frank changed), so the ring is always a run of serials ending at seq; every
// state carries all of it (StartTold). Counted: the entries made, those told (in a state sent: MarkSent) by flag, and
// those never told (pushed out, expired, flushed).
constexpr uint32_t kStartRingCap = 8, kStartRingMs = 1000;
struct StartTold {  // (net::StartEntry's fields)
    uint8_t  mode, action, cause, flags;
    uint16_t item, motion, ageMs, lenMs;
};
struct StartRing {
    struct Entry {
        StartRec rec;
        uint8_t  cause;
        bool     sent;
    };
    Entry    e[kStartRingCap];
    uint32_t n = 0;
    uint8_t  seq = 0;
    struct Counts {
        uint32_t made, told, toldUnshown, toldRepick, toldInside;  // made; told (in a state sent), by flag
        uint32_t pushedUnsent, expiredUnsent, flushedUnsent;       // never told
    };
    Counts   c = {};
    // A start of the watch, in order: start id - 1 ended by its prevEnd, or as this one began.
    void Push(const StartRec& r, uint8_t cause)
    {
        if (n && e[n - 1].rec.id == r.id - 1) End(r.id - 1, r.prevEnd ? r.prevEnd : r.t);
        if (n == kStartRingCap) {
            c.pushedUnsent += !e[0].sent;
            Drop(1);
        }
        e[n++] = {r, cause, false};
        ++seq;
        ++c.made;
    }
    void End(uint32_t id, uint32_t at)  // (start `id` ended at `at`, if still kept and running)
    {
        for (uint32_t i = 0; i < n; ++i) {
            StartRec& r = e[i].rec;
            if (r.id != id || (r.flags & kStartEnded)) continue;
            r.flags |= kStartEnded;
            r.len = static_cast<int32_t>(at - r.t) > 0 ? at - r.t : 0;
        }
    }
    // The newest unsent start of this (mode, action): the state about to be sent shows it (ActionStart against the
    // last one sent).
    void Shown(uint8_t mode, uint8_t action)
    {
        for (uint32_t i = n; i-- > 0;) {
            if (e[i].sent) return;
            if (e[i].rec.mode == mode && e[i].rec.action == action) {
                e[i].rec.flags |= kStartShown;
                return;
            }
        }
    }
    void Expire(uint32_t now)
    {
        uint32_t k = 0;
        while (k < n && static_cast<int32_t>(now - e[k].rec.t) > static_cast<int32_t>(kStartRingMs)) {
            c.expiredUnsent += !e[k].sent;
            ++k;
        }
        Drop(k);
    }
    void Flush()
    {
        for (uint32_t i = 0; i < n; ++i) c.flushedUnsent += !e[i].sent;
        n = 0;
    }
    // The ring as a state tells it at `now` (after Expire), oldest first.
    uint32_t Told(uint32_t now, StartTold* out) const
    {
        for (uint32_t i = 0; i < n; ++i) {
            const StartRec& r = e[i].rec;
            const int32_t age = static_cast<int32_t>(now - r.t);
            const uint16_t ageMs =
                static_cast<uint16_t>(age < 0 ? 0 : age > static_cast<int32_t>(kStartRingMs) ? kStartRingMs : age);
            const uint16_t lenMs =
                static_cast<uint16_t>((r.flags & kStartEnded) ? (r.len < ageMs ? r.len : ageMs) : 0);  // (never past its age)
            out[i] = {r.mode, r.action, e[i].cause, static_cast<uint8_t>(r.flags & kStartFlags), r.item, r.motion, ageMs,
                      lenMs};
        }
        return n;
    }
    // The state that told it went out: each entry told for the first time is counted, by its flags then.
    void MarkSent()
    {
        for (uint32_t i = 0; i < n; ++i) {
            if (e[i].sent) continue;
            e[i].sent = true;
            const uint8_t f = e[i].rec.flags;
            ++c.told;
            c.toldUnshown += (f & kStartShown) == 0;
            c.toldRepick += (f & kStartRepick) != 0;
            c.toldInside += (f & kStartInside) != 0;
        }
    }

  private:
    void Drop(uint32_t k)
    {
        for (uint32_t i = k; i < n; ++i) e[i - k] = e[i];
        n -= k;
    }
};

// The receiver's intake of a state's ring (NetFrame, after the stale states are dropped: times only go up). d = the
// serials since the last state taken (startSeq - have, mod 256): 0 is a duplicate; the newest min(d, count) entries
// are new and the rest of d lost (pushed out, flushed, or every copy lost on the way); d of 128 or more within 1 s is
// the sender's count going back (ignored, counted), after more than 1 s a resync (whatever is told is taken, losses
// unknown). Reset by a link change and by a title state; the first state after it (and a resync) takes none of his
// starts at or within 2 s before the newest taken (`ages`: each entry's), so a reconnect takes none twice.
constexpr uint32_t kStartBackMs = 1000;
struct StartIntake {
    bool     synced = false;
    uint8_t  have = 0;
    uint32_t lastT = 0;
    bool     tookAny = false;  // the newest start taken, on his clock (kept by Reset)
    uint32_t tookT = 0;
    void Reset() { synced = false; }
};
struct StartIntakeOut {
    uint32_t take = 0;  // the newest `take` entries are new
    uint32_t lost = 0;
    bool     back = false, resync = false;
};
inline StartIntakeOut StartIntakeStep(StartIntake& s, uint8_t seq, uint32_t count, uint32_t t, const uint16_t* ages)
{
    StartIntakeOut o;
    const bool first = !s.synced;
    if (first) {
        s.synced = true;
        o.take = count;
    } else {
        const uint8_t d = static_cast<uint8_t>(seq - s.have);
        if (d >= 128) {
            if (t - s.lastT <= kStartBackMs) {
                o.back = true;
                return o;
            }
            o.resync = true;
            o.take = count;
        } else {
            o.take = d < count ? d : count;
            o.lost = d - o.take;
        }
    }
    s.have = seq;
    s.lastT = t;
    if ((first || o.resync) && s.tookAny)
        while (o.take) {
            const int32_t behind = static_cast<int32_t>(s.tookT - (t - ages[count - o.take]));
            if (behind < 0 || behind > static_cast<int32_t>(2 * kStartBackMs)) break;
            --o.take;
        }
    if (o.take) {
        s.tookAny = true;
        s.tookT = t - ages[count - 1];
    }
    return o;
}
// A start of his that came after the by-serial matcher's clock had passed its window's end (it would settle at once,
// with P2's starts of its window partly settled): not compared.
inline bool StartLate(uint32_t clock, uint32_t t)
{
    return static_cast<int32_t>(clock - t) > static_cast<int32_t>(kStartWindowMs);
}

// Host: P2's reaction to a hit it took here ends once the partner's Frank is out of a reaction and their game has acted
// on our newest hit (`acked`), or, without that answer, after max(1.5 s, round trip + 1 s).
inline bool P2ReactionOver(bool partnerReacting, bool acked, uint32_t sinceMs, uint32_t rttMs)
{
    if (partnerReacting) return false;
    if (acked) return true;
    const uint32_t bound = rttMs + 1000 > 1500 ? rttMs + 1000 : 1500;
    return sinceMs >= bound;
}

// Isabela's wasp queens (Overtime, story stage 680; protocol 58). Her count is her FSM's situation number
// (npc83_motion680): 1 after her "bring me some adult queens" talk, +1 at the start of each give's reaction (2..10 after
// 1..9 given), 11 after the tenth (whose last step sets flag 0x1A9).
constexpr uint32_t kQueenStage = 680;
constexpr int32_t  kQueenTalked = 1, kQueenDone = 11, kQueensWanted = 10;
inline int32_t QueensGiven(int32_t situation)
{
    return situation <= kQueenTalked ? 0 : situation >= kQueenDone ? kQueensWanted : situation - 1;
}
// A give in our game: her number went up by exactly one, to 2..11 (0 -> 1 is her first talk, no give).
inline bool QueenGiveSeen(int32_t before, int32_t now)
{
    return before >= 0 && now == before + 1 && now > kQueenTalked && now <= kQueenDone;
}
// The partner's give (`theirs`: her number in its game after it) on ours: one more than ours and at least the partner's
// (ours behind: no first talk here), at most 11. Two gives at once from the same number count twice.
inline int32_t QueenAfterPartnerGive(int32_t ours, int32_t theirs)
{
    int32_t v = (ours < 0 ? 0 : ours > kQueenDone ? kQueenDone : ours) + 1;
    if (theirs > v) v = theirs;
    return v > kQueenDone ? kQueenDone : v;
}
// Guest: the host's number replaces ours only once the host has handled our last give (`hostAck` is the seq of the last
// one it took; 0 sent since we connected: nothing pending) and no give of ours waits to be sent again (`giveOwed`: the
// session refused it; 11-23). Sequence numbers wrap.
inline bool QueenStateApplies(uint32_t ourLastGive, uint32_t hostAck, bool giveOwed)
{
    return !giveOwed && (ourLastGive == 0 || static_cast<int32_t>(hostAck - ourLastGive) >= 0);
}
// Guest: a give of ours the host had not acked when the link dropped (the session's queues and acks start afresh with
// the next one, so a give waiting in the host's game through a scene or a load was lost and the host's first state set
// our count back: 11-23 review, finding 2). Kept over the drop and sent again in order once the reconnect is known to be
// into our world (`sameWorld`: the host's save after it is that world a little later, SameWorldLater) and the host's
// count after it is known (`hostSituation`, its newest state; -1 none yet): sent if that count is below the give's
// (`giveSituation`, her number after it in our game), skipped if not (the host counted it before the drop and its ack was
// lost; counts never fall within a world). Dropped once that world is not ours (`worldGone`: the host left it, we load,
// or the reconnect found no held world). Meanwhile the host's states wait (QueenStateApplies' `giveOwed`). Not told
// apart: a lost give whose number the host's count reached anyway with its own gives (skipped: lost, as before).
enum class QueenKept : uint8_t { Wait, Send, Skip, Drop };
inline QueenKept QueenKeptStep(bool worldGone, bool sameWorld, int32_t hostSituation, int32_t giveSituation)
{
    if (worldGone) return QueenKept::Drop;
    if (!sameWorld || hostSituation < 0) return QueenKept::Wait;
    return hostSituation >= giveSituation ? QueenKept::Skip : QueenKept::Send;
}
// Guest: the first host state after our give (it covers it) brings Isabela's count below ours: the host dropped our give
// after we were told "You gave Isabela a queen". Since 11-23 only its world's end can do that (QueenWaitStep), and
// that world is left by both: logged as an anomaly, no notice. (Equal or more: it counted, or the partner's came on top.)
inline bool QueenGiveUntold(int ourCount, int hostCount) { return hostCount < ourCount; }
// Guest: Isabela offers a Give only in her state s01_11, reached from s01_10, which follows her first talk s01_00. Talks
// are the host's (TalkRequestHook), so our copy never ran s01_00 and stood in her start state s00_00 (a talk offer) with
// any count (test 62). While linked as a guest, with the host's count 1-10 (`hostCount`, her number in its newest state:
// that talk done there, not all ten given), our copy in s00_00 and no change pending in its brain, it moves to s01_10
// (drcoop.cpp QueenCopyFrame).
inline bool QueenCopyCatchesUp(bool guestLinked, int32_t hostCount, bool copyAtStart, bool brainIdle)
{
    return guestLinked && hostCount >= kQueenTalked && hostCount < kQueenDone && copyAtStart && brainIdle;
}
// A name table entry's text (drcoop.cpp GameName): the entry's +8 holds a pointer to the string, whose text starts at its
// +8 (the callers of 0x1400922F0: 0x140287AAF-0x140287AB7). Null for none.
inline const char* NameEntryText(const uint8_t* entry)
{
    const uint8_t* s = entry ? *reinterpret_cast<const uint8_t* const*>(entry + 8) : nullptr;
    return s ? reinterpret_cast<const char*>(s + 8) : nullptr;
}
// Why our copy does or does not move (QueenCopyFrame logs each reason once a visit; test 65 ended with none of its lines).
// `flow` is her +0x2F40: the story stage her init ran at (0x1402E3795 writes 0x2A8 = 680, the stage her Give needs, as
// her stage-680 brain is built only then, 0x1402E32A8); a copy made while our stage was still 670 (test 65: flow 0x29E,
// made 0.6 s before 680 reached us) has no stage-680 brain in this visit. `brain`: her cFSMBrain found; `atStart`: its
// state is s00_00 (by its name); `idle`: no change pending in it.
enum class QueenCopy : uint8_t { Move, NotLinked, NoTalkYet, AllGiven, OldFlow, NoBrain, PastStart, Busy };
inline QueenCopy QueenCopyStep(bool guestLinked, int32_t hostCount, uint32_t flow, bool brain, bool atStart, bool idle)
{
    if (!guestLinked) return QueenCopy::NotLinked;
    if (hostCount < kQueenTalked) return QueenCopy::NoTalkYet;
    if (hostCount >= kQueenDone) return QueenCopy::AllGiven;
    if (flow != kQueenStage) return QueenCopy::OldFlow;
    if (!brain) return QueenCopy::NoBrain;
    if (!atStart) return QueenCopy::PastStart;
    if (!QueenCopyCatchesUp(guestLinked, hostCount, atStart, idle)) return QueenCopy::Busy;
    return QueenCopy::Move;
}
inline const char* QueenCopyWhy(QueenCopy c)
{
    switch (c) {
    case QueenCopy::NotLinked: return "she is not linked to the host's Isabela";
    case QueenCopy::NoTalkYet: return "the host has not had its first talk with her";
    case QueenCopy::AllGiven: return "the host's Isabela has all ten";
    case QueenCopy::OldFlow: return "she was set up before story stage 680 reached us (no stage-680 brain in this visit)";
    case QueenCopy::NoBrain: return "her stage-680 brain was not found";
    case QueenCopy::PastStart: return "her brain is past s00_00";
    case QueenCopy::Busy: return "a change is pending in her brain";
    default: return nullptr;
    }
}
// A partner's QueenCount waiting in our queue (drcoop.cpp g_queenIn) whose world is still ours (QueenMessageKept: a
// world that ended or changed drops it, as both reload and the save's count is the truth). the owner, 11-23: a queen that
// does not count in the host's game "just shouldn't be a thing": no time limit (it was 60 s), so a give waits through
// our pause, scenes, area changes and the same world's game-over menu until our game can count it (`inPlay`: gameplay at
// the queen stage with her unit or record), and after our own give in flight (`ownInFlight`, QueenGiveInFlight: our
// order first). Dropped, with no notice, only when it cannot matter: the story has moved past the queen stage (`stage`
// above kQueenStage and below a story fail's 1000: her count was complete; 0 = not known, waits), or, for a give, she
// has her tenth already (`situation`, ours: nothing more to count).
enum class QueenWait : uint8_t { Wait, Apply, Drop };
inline QueenWait QueenWaitStep(bool give, bool inPlay, bool ownInFlight, uint32_t stage, int32_t situation)
{
    if (stage > kQueenStage && stage < 1000) return QueenWait::Drop;
    if (!inPlay || ownInFlight) return QueenWait::Wait;
    return give && situation >= kQueenDone ? QueenWait::Drop : QueenWait::Apply;
}
// The partner's QueenCounts that can wait at once (g_queenIn). Host: only gives come from the guest, and its game makes
// at most ten between two of our states it takes (her number 1 -> 11, QueenGiveSeen; our state replaces its number only
// once we handled all of them, QueenStateApplies). Guest: the host's gives (ten at most) and its newest state (a newer
// one replaces it). So this many never fill; a full queue is an anomaly.
constexpr int kQueenQueue = 16;
// A partner's QueenCount (a give or a state) is the world's it was made in. Host: kept only if it came while we were in
// a world (not HostBetweenWorlds) and that world still runs (`madeWorld`, HostWorld::world when it came); one dropped is
// a give we handled (acked, so the guest takes our count again). Guest: none while the host has left our world
// (`hostLeft`) or while our game is on its way into a world (`loading`): the host's next state, every 3 s, sets ours.
inline bool QueenMessageKept(bool host, const HostWorld& w, uint32_t madeWorld, bool hostLeft, bool loading)
{
    return host ? !HostBetweenWorlds(w) && madeWorld == w.world : !hostLeft && !loading;
}
// The Isabela we watched before a gap in gameplay at stage 680 (a menu or a scene: her unit alive, the game task not 3)
// is the same one after it only within the same area visit (`visit`, TrackArea's count of area loads): after an area
// change her unit was rebuilt at the old address, and a partner's give applied to her record meanwhile was taken for our
// own give and sent back, one queen counted twice (11-19 review).
inline bool QueenGapCounts(const void* unit, const void* gapUnit, uint16_t visit, uint16_t gapVisit)
{
    return unit && unit == gapUnit && visit == gapVisit;
}
// Our own give in flight: our Frank handed her a queen (she holds the jar his hand let go, compared by pointer) and her
// number has not moved since, for at most kQueenGiveFlightMs. Her reaction sets her number outright (Special0n_00,
// 0x1402AFA10), so a partner's give or the host's state applied between our hand-over and that set was overwritten and
// our give never seen (11-19 review: two queens, one counted). Those wait meanwhile.
constexpr uint32_t kQueenGiveFlightMs = 5000;
inline bool QueenGiveInFlight(bool sheHoldsOurs, int32_t situationThen, int32_t situationNow, uint32_t sinceMs)
{
    return sheHoldsOurs && situationNow == situationThen && sinceMs < kQueenGiveFlightMs;
}
// Host: her number moved by a queen P2 handed her (the partner's give, performed here): P2 is her talker, or she holds
// the jar P2's give handed over, or that give is under kQueenGiveFlightMs old; never while our own give is in flight.
// (Her update clears the talker at the end of each pass, 0x14011C64A, so by the time her number moves it is mostly null.)
inline bool QueenGiveByP2(bool talkerIsP2, bool holdsP2Jar, uint32_t sinceP2GiveMs, bool ownGiveInFlight)
{
    return !ownGiveInFlight && (talkerIsP2 || holdsP2Jar || sinceP2GiveMs < kQueenGiveFlightMs);
}

// A wasp queen's burst (decompiled 11-19). The Queen jar (item 0x45, uOm71_1) breaking runs its break callback
// 0x140070860 (vtbl+0x250), which lets a queen (uOm71) out at the jar (0x140074EB0 -> 0x1401A7460: mode 3, +0x1420 = the
// Frank whose burst it is, +0x1410 = the range from the jar data's +0xD4). Its attack sphere grows to that range and
// stings every uZombie with +0x16EC == 2 (its head on; a carrier's is 1) with record flag bit 60, damage 0. The chooser
// 0x14014CA70 makes that reaction 0xE, whose react (0x14027BE70) pops the head and calls the death 0x14027CF50 with the
// queen's +0x1420 as the killer, only when the record's attacker is a uOm71.
constexpr uint64_t kQueenStingFlag = 0x1000000000000000ull;
constexpr uint16_t kQueenJarItem = 0x45;
inline bool QueenSting(uint64_t recordFlags) { return (recordFlags & kQueenStingFlag) != 0; }
// A range sent in ItemBreak.arm is used only as a positive finite value (the jar data's own, not read statically yet:
// no tighter bound is known; 1e6 only keeps out garbage).
inline bool QueenRangeOk(float r) { return r == r && r > 0.0f && r <= 1.0e6f; }
// The jar whose break is our own Frank's queen burst, told to the partner: a Queen jar that no partner's order broke and
// that was in our Frank's hand at the last frame (a release, weapon action 28, breaks it in the frame it leaves the hand)
// or is still flying from his throw. A jar lying in the area goes as an ordinary item break (each game's own copy breaks);
// P2's never breaks here (its throws and its release, weapon actions 17 and 28, are skipped).
inline bool OwnQueenBurst(uint16_t item, bool ordered, bool inHandLastFrame, bool ourThrowInFlight)
{
    return item == kQueenJarItem && !ordered && (inHandLastFrame || ourThrowInFlight);
}

// A DRCoop version mismatch on screen, on both sides (the handshake's Deny(Version), net::Session): a client whose
// connection failed on it, at its title and for kVersionLineMs after the refusal (a Steam join refused in a game of
// its own; not over the whole game he then plays alone), and a host for kVersionLineMs after it last refused a
// well-formed Hello of another DRCoop build for it (net::HelloWellFormed). The host's line starts again at most once
// per kVersionLineGapMs: stray packets cannot keep it on screen.
constexpr const char* kVersionMismatchLine =
    "Your partner has a different version of DR1 Coop: both need the same version";
constexpr uint32_t kVersionLineMs = 20000;
constexpr uint32_t kVersionLineGapMs = 60000;
inline bool VersionMismatchShown(bool clientFailedOnVersion, bool clientAtTitle, uint32_t sinceClientFailMs,
                                 bool hostRefused, uint32_t sinceRefusalMs)
{
    return (clientFailedOnVersion && (clientAtTitle || sinceClientFailMs < kVersionLineMs)) ||
           (hostRefused && sinceRefusalMs < kVersionLineMs);
}
// The same for a join that failed for another reason (the password, the game build, the address): a guest's at his title and
// for kVersionLineMs after it. A host's (its port is taken) stays: nobody can join him until he restarts.
inline bool FailLineShown(bool guest, bool guestAtTitle, uint32_t sinceFailMs)
{
    return !guest || guestAtTitle || sinceFailMs < kVersionLineMs;
}
// The guest's title wait (the owner, 11-01): its input is held at its title until it is connected and the host's save is
// here. A join that failed for good (`joinRefused`: another DRCoop version or game build, the password, no password, an
// address that does not resolve, no Steam) ends the wait: that session never knocks again (a new one starts only when
// our game restarts, or through Steam's Join Game), so his own title menus answer: he can quit or play alone (a guest
// never connected keeps his own slots and saves).
// `hostIntro` (HostIntroWindow): the host plays its NEW GAME intro, so the title answers for our own NEW GAME.
inline bool TitleInputHeld(bool atTitle, bool connected, bool haveHostSave, bool joinRefused, bool hostIntro = false)
{
    return atTitle && !(connected && (haveHostSave || hostIntro)) && !joinRefused;
}
// The title wait's own line: none after a failed join (its own line says why) or with no password (its own line
// says why), else waiting for a Steam join (a Steam guest with no SteamPeer: kSteamJoinLine), connecting, receiving the
// host's save, the host's NEW GAME intro (HostIntro: pick 72 HOUR MODE), waiting for the host to load one, or "Host Save
// Loaded".
enum class TitleWaitLine : uint8_t { None, Connecting, SaveLoaded, Receiving, Waiting, SteamJoin, HostIntro };
inline TitleWaitLine TitleWaitLineFor(bool connected, bool joinRefused, bool haveHostSave, bool receiving,
                                      bool waitSteamJoin = false, bool noPassword = false, bool hostIntro = false)
{
    if (!connected)
        return joinRefused || noPassword ? TitleWaitLine::None
               : waitSteamJoin           ? TitleWaitLine::SteamJoin
                                         : TitleWaitLine::Connecting;
    if (haveHostSave) return TitleWaitLine::SaveLoaded;
    return receiving ? TitleWaitLine::Receiving : hostIntro ? TitleWaitLine::HostIntro : TitleWaitLine::Waiting;
}
// The host's NEW GAME intro, for both (queue item 62, the owner's D4, 12-08: "whoever skips or gets there first is
// waiting paused on the roof until the other player is done with the intro"). Until 0.13 the guest's title opened only
// once the host's save was here, and a new game sends that from the roof after the host's whole intro. Now the host's
// start of the intro opens it: the intro event (kIntroEvent) is asked for only by a new game (game task mode 10's
// 0x1402098A6, for 72 Hour Mode: sMain+0x20E1C bit 0), and the host's game sends that start to us (its route is Shared).
// The latch (`started`) is set by that start and ends with the host's next title (255), quit (8), game over (18) or play
// (3: the roof after its intro; its save follows at once and opens the title the old way); the window is it, connected,
// with no host save yet. While it is open the guest's own slots stay listed (OwnSlotsHidden: the title's NEW GAME of a
// slot with a save carries its level and costume, recon.md 10-07; with a save the slot's menu is CONTINUE, 72 HOUR
// MODE, ...: 0x14020CEA8, step 0x0C CONTINUE, 0x0B a new game of that mode), so he plays his own intro with his Frank.
// A start sets the latch whatever mode the host last told (review v013k F5: that mode may be stale, the title's 255 or
// the reset's 3, and it refused the window); the next mode it tells ends it at 255, 8, 18 or 3.
inline bool HostIntroStep(bool started, bool startCame, bool connected, uint8_t hostMode)
{
    if (!connected) return false;
    if (startCame) return true;
    if (hostMode == 255 || hostMode == 8 || hostMode == 18 || hostMode == 3) return false;
    return started;
}
inline bool HostIntroWindow(bool connected, bool haveHostSave, bool started)
{
    return connected && !haveHostSave && started;
}
// Our own CONTINUE in that window loads our own campaign while connected (the owner, 10-26: never its own campaign while
// connected): at our first gameplay of a world that did not begin with our NEW GAME intro (`introArrival`:
// IntroArrival) and whose last save read was our own file (`ownRead`: not the host's save the read hook serves), a
// connected guest goes back to its title (loading wrote nothing).
inline bool OwnWorldRefused(bool client, bool connected, bool introArrival, bool ownRead)
{
    return client && connected && !introArrival && ownRead;
}
// A guest whose host is gone plays on alone from its own save (LOAD GAME at its game-over menu, or its title once a join
// was refused): that world's saves are its own campaign's, written whole again instead of the character only. Judged once,
// at the world's first gameplay; the next connect blocks them again.
inline bool OwnWorldSaves(bool client, bool connected, bool ownRead) { return client && !connected && ownRead; }
// Guest: what a slot gives for the host's save. Its own file there but unreadable is no empty slot: a level 1 Frank from
// it could be merged over the real one by a later save, so the slot shows as none until it can be read.
enum class SlotGives : uint8_t { Merged, Fresh, Nothing };
inline SlotGives GuestSlotGives(bool ownDecoded, bool ownThere)
{
    return ownDecoded ? SlotGives::Merged : ownThere ? SlotGives::Nothing : SlotGives::Fresh;
}
inline bool VersionLineStarts(bool shownBefore, uint32_t sinceShownMs)
{
    return !shownBefore || sinceShownMs >= kVersionLineGapMs;
}

// Loose queens, first grab wins (protocol 77, QueenTake). A loose queen (parent 0, move state 1-2, mode 0 or 1, not
// taken) wanders on her own game's RNG once she is loose, so each game keeps where it first saw her loose (her home:
// the carrier's death spot, where the guest's copy of a host zombie dies too, or her layout spot). The twin of a
// partner's take is the loose queen whose home is nearest his (within kQueenHomeReach); only where no home can be
// compared (either is unknown) the one nearest where his was at the take (within kQueenPlaceReach). A home match
// always ranks before a place match. -1: none.
constexpr float    kQueenHomeReach = 150.0f;
constexpr float    kQueenPlaceReach = 400.0f;
constexpr uint32_t kQueenTwinWaitMs = 2000;   // a take with no twin loose here waits this long (her copy's carrier dying)
constexpr uint32_t kQueenOwnTakeMs = 10000;   // our own take still counts in a tie this long
constexpr uint32_t kQueenHoldMs = 30000;      // a take for an area or visit we are not in yet waits this long (item events')
constexpr uint32_t kQueenSendRetryMs = 10000; // a take or refusal the session refused is offered again this long
struct QueenCandidate {
    bool  homeKnown;
    float homeD2;   // squared distance from the told home (homeKnown)
    float placeD2;  // ... from the told place
};
inline int QueenTwinPick(const QueenCandidate* c, int n, bool toldHome)
{
    int best = -1;
    bool bestByHome = false;
    float bestD = 0.0f;
    for (int i = 0; i < n; ++i) {
        const bool byHome = toldHome && c[i].homeKnown;
        const float d = byHome ? c[i].homeD2 : c[i].placeD2;
        const float reach = byHome ? kQueenHomeReach : kQueenPlaceReach;
        if (!(d <= reach * reach)) continue;  // (and NaN)
        if (best < 0 || (byHome && !bestByHome) || (byHome == bestByHome && d < bestD)) {
            best = i;
            bestByHome = byHome;
            bestD = d;
        }
    }
    return best;
}
// Two takes were of one queen (a twin pair) only when both games knew where she came loose and those homes are within
// kQueenHomeReach. A place, or a home only one game knew, decides no tie: a rare extra jar is better than taking a
// rightful one away.
inline bool QueenSameQueen(bool homeA, bool homeB, float homeD2)
{
    return homeA && homeB && homeD2 <= kQueenHomeReach * kQueenHomeReach;  // (NaN: no)
}
// Whether one of our own takes crossed the partner's: made after the newest of ours he had handled when he took
// (`seen`, wrapping serials), in the same area, of the same queen (QueenSameQueen) and at most kQueenOwnTakeMs before
// his take came.
inline bool QueenTakesCross(uint32_t ownSeq, uint32_t seen, bool sameArea, bool sameQueen, uint32_t ownAgeMs)
{
    return sameArea && sameQueen && ownAgeMs < kQueenOwnTakeMs && static_cast<int32_t>(ownSeq - seen) > 0;
}
// When the receiver handles the partner's take (the item events' rule): Later while our area is loading, or while it
// is not his area and visit yet (we are loading toward it), for up to kQueenHoldMs; Stale once that area visit is over
// (another visit of the area: her twin is not ours to remove); Elsewhere when the wait ran out; else Now.
enum class QueenTakeWhen : uint8_t { Now, Later, Stale, Elsewhere };
inline QueenTakeWhen QueenTakeWhenFor(bool areaUp, bool stale, bool here, uint32_t heldMs)
{
    if (stale) return QueenTakeWhen::Stale;
    if (areaUp && here) return QueenTakeWhen::Now;
    return heldMs < kQueenHoldMs ? QueenTakeWhen::Later : QueenTakeWhen::Elsewhere;
}
// What the receiver does with the partner's take now (QueenTakeWhen::Now). RemoveTwin: ours is loose here, he took her
// first. Crossed (both took within the round trip): the host refuses his (Refuse: the host's Frank keeps her), the
// guest leaves it to the host (HostDecides: its refusal of our take follows; the take is marked tied with his).
// Wait: no twin loose yet (one may come loose in a moment; `waitedMs` counts from when the take could first be
// applied here). NoneHere: a queen of his game only, or a twin whose let-go spot was more than kQueenHomeReach from his.
enum class QueenTakeStep : uint8_t { RemoveTwin, Refuse, HostDecides, Wait, NoneHere };
inline QueenTakeStep QueenTakeStepFor(bool host, bool twin, bool crossed, uint32_t waitedMs)
{
    if (twin) return QueenTakeStep::RemoveTwin;
    if (crossed) return host ? QueenTakeStep::Refuse : QueenTakeStep::HostDecides;
    return waitedMs >= kQueenTwinWaitMs ? QueenTakeStep::NoneHere : QueenTakeStep::Wait;
}
// Guest: the host's refusal of our take stands only when our game found the same tie: our take is still open and was
// marked tied (HostDecides) with the host take the refusal names. If our game removed its twin of that host take
// instead (it was another queen of ours) or found none, our jar stays.
inline bool QueenRefusalHonored(bool ownOpen, uint32_t tiedWith, uint32_t hostTake)
{
    return ownOpen && tiedWith != 0 && tiedWith == hostTake;
}

// Guest: the jar a take of ours put in our Frank's hand, followed until it goes back or cannot. Items carry no identity
// once stowed (an inventory record is a copy of the item's 0x24-byte state, +0x2E20; the item is deleted), so the jar
// is followed by its pointer while it is in the hand, then by its state: InHand (the give's item, by pointer), Among
// (stowed or switched: one of our items, hand or record, has its exact state, and no item with that state has left our
// Frank since), Gone (one did: thrown, let out, given, put down, eaten by an action; which of equal ones went cannot
// be told, so it counts as this jar and nothing goes back). `like` = our items (hand + records) with its state.
// The game has 16 inventory slots from sItemCtrl +0x11F0 (its ctor 0x1400680E0 clears 0x240 bytes, the save gather
// 0x140337610 copies 16), then 0x24 bytes that are no slot (+0x1430), then the count byte +0x1454. kInvRecords is
// that span in records, 17: the count byte sits at record 17 (drcoop.cpp InvRecords pins it with a static_assert and
// the take-back writes the count there), so it stays 17. Counts are clamped to it; the game's own fit its 16 slots.
constexpr size_t kInvRecordSize = 0x24;
constexpr int    kInvRecords = 17;
enum class QueenJar : uint8_t { InHand, Among, Gone };
inline int InvLikeCount(const uint8_t* recs, int n, const uint8_t* hand, const uint8_t* state)
{
    int like = hand && memcmp(hand, state, kInvRecordSize) == 0 ? 1 : 0;
    for (int i = 0; i < n; ++i) like += memcmp(recs + i * kInvRecordSize, state, kInvRecordSize) == 0;
    return like;
}
// The record of item `id` that is new since the last frame (a state more times in `now` than in `prev`), when exactly
// one distinct state is: where our jar went when it left the hand with its state changed. -1: none or ambiguous.
inline int InvNewRecord(const uint8_t* prev, int prevN, const uint8_t* now, int nowN, uint16_t id)
{
    int found = -1;
    for (int i = 0; i < nowN; ++i) {
        const uint8_t* r = now + i * kInvRecordSize;
        uint16_t rid;
        memcpy(&rid, r, sizeof(rid));
        if (rid != id || InvLikeCount(now, nowN, nullptr, r) <= InvLikeCount(prev, prevN, nullptr, r)) continue;
        if (found >= 0 && memcmp(now + found * kInvRecordSize, r, kInvRecordSize) != 0) return -1;
        if (found < 0) found = i;
    }
    return found;
}
// One frame of the jar: unchanged in a frame whose hand and items cannot be trusted (`ready` false: our area loading,
// a cutscene); still in the hand by pointer; else among our items when as many have its state as last frame
// (`likeNow` >= `likeLast`); else (InHand only) adopted under a new state when it left the hand into a record whose
// state changed on the way (`newRecord`); else gone.
inline QueenJar QueenJarStep(QueenJar was, bool ready, bool inHand, int likeNow, int likeLast, bool newRecord)
{
    if (was == QueenJar::Gone || !ready) return was;
    if (was == QueenJar::InHand && inHand) return QueenJar::InHand;
    if (likeNow > 0 && likeNow >= likeLast) return QueenJar::Among;
    return was == QueenJar::InHand && newRecord ? QueenJar::Among : QueenJar::Gone;
}
// Removes inventory record k of n (the game's own removals take only the first or the last): the ones after it move
// down, the freed last one is cleared whole (the game's take-first 0x14007C1C0 moves slots 1-15 down and clears only
// slot 15's id; stricter here). False for a k out of range.
inline bool InvRemoveRecord(uint8_t* recs, int* n, int k)
{
    if (k < 0 || k >= *n || *n > kInvRecords) return false;
    memmove(recs + k * kInvRecordSize, recs + (k + 1) * kInvRecordSize, (*n - 1 - k) * kInvRecordSize);
    memset(recs + (*n - 1) * kInvRecordSize, 0, kInvRecordSize);
    --*n;
    return true;
}
// Guest, the host's refusal honored: the jar goes back as soon as it can, with no time limit. GiveUp: our Frank left
// that area visit (or the connection ended: QueenTakeReset). Gone: it left him since the catch (it stays his). A jar in
// the hand (the give's, or an item with its state) is emptied as the feed's used-up food is, in a mode-0 frame (`idle`:
// not in a cutscene, knockdown or other mode; mode 1's item actions read the hand unchecked); a stowed one's record is
// removed in any frame with the area up (`ready`).
enum class QueenGiveBack : uint8_t { FromHand, FromRecord, Wait, Gone, GiveUp };
inline QueenGiveBack QueenGiveBackFor(bool sameVisit, QueenJar jar, bool recordMatch, bool handMatch, bool ready,
                                      bool idle)
{
    if (!sameVisit) return QueenGiveBack::GiveUp;
    if (jar == QueenJar::Gone) return QueenGiveBack::Gone;
    if (!ready) return QueenGiveBack::Wait;
    if (jar == QueenJar::Among && recordMatch) return QueenGiveBack::FromRecord;
    if (jar == QueenJar::InHand || handMatch) return idle ? QueenGiveBack::FromHand : QueenGiveBack::Wait;
    return QueenGiveBack::Gone;  // (Among, yet no item with its state: not ours to find)
}
// A sting's death (decompiled 11-24): react's reaction 0xE (0x14027BE70) writes rno 2/8-2/12 by posture (the only
// writes of those actions). Each action's motion event lets the larva (the green worms, a uOm72 made by 0x14027DC40 at
// a joint) out of the head and moves on a step: action 8 (0x140281520) at joint 8 into step 2; actions 10, 11, 12
// (0x140281700, 0x140281260, 0x140281CD0) at joint 9 into step 2; action 9 (0x1402819C0, a wait and a second motion
// first) at joint 9 into step 3. The joint whose larva is out at this rno, or kNoLarva.
constexpr uint32_t kNoLarva = 0xFFFFFFFFu;
inline uint32_t QueenLarvaJoint(uint32_t rno)
{
    const uint32_t mode = rno & 0xFF, action = rno >> 8 & 0xFF, step = rno >> 16 & 0xFF;
    if (mode != 2 || action < 8 || action > 12 || step < (action == 9 ? 3u : 2u)) return kNoLarva;
    return action == 8 ? 8u : 9u;
}
// Guest: a zombie copy (its Think, which runs those actions, is skipped) shows the larva when the host's rno written to
// it passes that event: once a copy (shown), and only from a known rno before it (a copy first seen past it, a corpse
// or a late bind, shows none).
inline bool QueenLarvaDue(bool shown, bool prevKnown, uint32_t prevRno, uint32_t rno)
{
    return !shown && prevKnown && QueenLarvaJoint(prevRno) == kNoLarva && QueenLarvaJoint(rno) != kNoLarva;
}
// Guest: the larva is made only at a joint that lies on its copy, within 3 m of the copy's own position. A copy that
// was never in view has no placed joints (zeros, or an old pose elsewhere), and the larva's ground queries would start
// from there.
constexpr float kLarvaJointReach = 300.0f;
inline bool LarvaJointOnCopy(const float* joint, const float* copy)
{
    const float dx = joint[0] - copy[0], dy = joint[1] - copy[1], dz = joint[2] - copy[2];
    return dx * dx + dy * dy + dz * dz <= kLarvaJointReach * kLarvaJointReach;  // (false for a NaN or an infinity)
}
constexpr int kLarvaeAFrame = 8;  // larvae made in one frame (each a new unit with its setup and an effect); the rest wait
// Guest: the larva's effect 0x20 and sound 2. The game plays them for a zombie ranked among the 20 nearest (+0x16C0 <
// 20), a rank each game measures from its own Frank: the host's came out next to his Frank, while on the guest most
// copies ranked past 20 from ours (11-24 22:25: 7 of 11 shown without). Here: every larva whose copy lies within 30 m
// of our Frank (none without our Frank in play).
constexpr float kLarvaFxReach = 3000.0f;
inline bool LarvaEffectHere(const float* copy, const float* ourFrank)
{
    if (!ourFrank) return false;
    const float dx = copy[0] - ourFrank[0], dy = copy[1] - ourFrank[1], dz = copy[2] - ourFrank[2];
    return dx * dx + dy * dy + dz * dz <= kLarvaFxReach * kLarvaFxReach;
}
// The glowing larvae (11-24, the owner: "on P2's, they weren't the glowing ones"): a zombie with +0x1640 set (its
// doubled vital, rolled by 0x14027DE60 at its setup and on the host's Think once the clock +0x198 passes 0x46DCA0 (43
// times the hour step 0x1A5E0) or with +0x20E1C bit 4, with the chance 0x1412398E0 by +0x1B5: 1.0 to 0; which of the two
// let the 11-24 day-1 23:46 rolls happen, and whether the guest's copies got the flag then, is not known) makes a larva with +0x13DC (0x14027DD4B), whose setup turns its model's
// mLightMapScale +0xD30 (the uModel property at 0x1406B118D) to 25 times (0.25, 1, 0, w) (0x1401A9BC9: a green glow;
// w is stack garbage there) and builds a leap at a Frank with an attack shape (three hits, +0x13F0). The guest's larva is
// made without the flag (no shape: it could start a hit claim), so its glow is written after its setup: for a copy whose
// own +0x1640 is set (its setup's roll at the same clock and chance; the host's zombie's flag is not sent). `w` keeps
// the model's own fourth lane.
inline bool LarvaGlows(uint8_t copyStrong) { return copyStrong != 0; }
inline void LarvaGlowScale(float w, float* out)
{
    out[0] = 25.0f * 0.25f;
    out[1] = 25.0f;
    out[2] = 0.0f;
    out[3] = w;
}

// Containers (decompiled 11-21): the break callback vtbl+0x250 of six item classes makes items with the game's random
// numbers (sMain+0x203F4) through sItemCtrl's create 0x140075680: Garbage Can 0x05 (0x14006FBD0: one id or none from
// table 0x141189E60 by +0x12D0), Handbag 0x11 (0x14006FD90: Gems 0x16 with a random count), Toolbox 0x76 (0x1400709E0:
// 1-3 of item 0xF4), Mannequins 0x53 / 0x59 (0x1400700B0 / 0x140070260: their five limbs, then +0x3731 = 1) and the
// Cardboard Box 0xB5 (0x140070410: one id or none from table 0x141189EE0). One game makes the contents and sends them as
// drops; the other makes none (its callback is not run). The maker: our Frank's own container (thrown and still flying,
// or broken in his hand), since the partner's game has no copy there (P2 never throws); never P2's (the partner's game
// makes those); otherwise the host's game (a container lying in the area, however it broke). A break by the partner's
// order is ours to fill only on the host (a guest's claim); a show of the partner's own throw or hand break never.
inline bool ContainerMakesContents(bool host, bool ourThrowOrHand, bool p2ThrowOrHand, bool partnerShow)
{
    if (partnerShow || p2ThrowOrHand) return false;
    return ourThrowOrHand || host;
}

// The six container classes (drcoop.cpp ContainerBreakHook hooks their vtbl+0x250). Checked 11-22 in DeadRising.exe:
// each vtbl's +0x250 holds its callback, and that class's NewInstance writes the vtbl (uOm22d, uOm05, uOm13, uOmc9,
// uOm206, uOm20c); the class's item id is from the area layouts (notes/reference/objects.md section 11). The box, can,
// handbag and toolbox callbacks return 0 (`xor eax,eax`); the mannequins' end `mov eax,1; mov [rdi+3731h],al`
// (0x14007023D, 0x1400703ED): no fade, and the next move deletes them (setsGone).
struct ContainerClass {
    uintptr_t   vtbl, callback;
    uint16_t    id;  // its item id
    const char* name;
    bool        setsGone;
};
constexpr ContainerClass kContainers[] = {
    {0x140C928F8, 0x140070410, 0xB5, "Cardboard Box", false}, {0x140C92648, 0x14006FBD0, 0x05, "Garbage Can", false},
    {0x140C908B8, 0x14006FD90, 0x11, "Handbag", false},       {0x140CA3E18, 0x1400709E0, 0x76, "Toolbox", false},
    {0x140CAA708, 0x1400700B0, 0x53, "Mannequin 0x53", true}, {0x140CAB728, 0x140070260, 0x59, "Mannequin 0x59", true}};
constexpr uintptr_t kContainerVtbls[] = {kContainers[0].vtbl, kContainers[1].vtbl, kContainers[2].vtbl,
                                         kContainers[3].vtbl, kContainers[4].vtbl, kContainers[5].vtbl};
static_assert(sizeof(kContainerVtbls) / sizeof(kContainerVtbls[0]) == sizeof(kContainers) / sizeof(kContainers[0]),
              "one vtbl per container class");
inline bool ContainerId(uint16_t id)
{
    for (const ContainerClass& c : kContainers)
        if (c.id == id) return true;
    return false;
}

// The partner's break report against what lies here (drcoop.cpp ApplyItemBreak): a break here in the last 3 s (it
// already shows) or a copy that is not breaking, the nearest within kBreakMatchRange (a tie: the one listed first, our
// breaks before our copies). A container that finds neither looks again out to kContainerMatchRange (the item layout's
// reach at an area load: the two games' boxes drift apart as they are kicked about), never at P2's thrown copy. So its
// real twin breaks and its contents are made once, by the host, whichever game broke first: the guest's claim breaks
// the host's own (no copy is made for it), and the host's break breaks the guest's (never claimed later). -1: none.
constexpr float kBreakMatchRange = 300.0f, kContainerMatchRange = 1000.0f;
struct BreakCandidate {
    float dist2;    // to the reported spot, squared
    bool  p2Throw;  // P2's copy still in the throw made here
};
inline int PickBreakTwin(const BreakCandidate* c, int n, bool container)
{
    int best = -1;
    for (int i = 0; i < n; ++i)
        if (c[i].dist2 < kBreakMatchRange * kBreakMatchRange && (best < 0 || c[i].dist2 < c[best].dist2)) best = i;
    if (best >= 0 || !container) return best;
    for (int i = 0; i < n; ++i)
        if (!c[i].p2Throw && c[i].dist2 < kContainerMatchRange * kContainerMatchRange &&
            (best < 0 || c[i].dist2 < c[best].dist2))
            best = i;
    return best;
}

// ContainerBreakHook in a connected game: the game's callback runs when this game makes the contents; otherwise it is
// skipped and the hook returns what the callback would have: 0, or 1 with +0x3731 set (a class that setsGone).
enum class ContainerCall { Run, Skip, SkipGone };
inline ContainerCall ContainerBreakCall(bool makes, bool setsGone)
{
    if (makes) return ContainerCall::Run;
    return setsGone ? ContainerCall::SkipGone : ContainerCall::Skip;
}
inline uint64_t ContainerSkipReturn(ContainerCall c) { return c == ContainerCall::SkipGone ? 1 : 0; }

// What an item's break (step 0 of the break action, ItemBreakActionHook) is, from what the hook knows of it:
// - ownThrow: our Frank's item still in his throw (WatchOwnDrop); ownHandNow / p2HandNow: in that Frank's hand at the
//   main frame's last look; ownHandLeft / p2HandLeft: it left that hand in the last second; inHand: +0x2F48 0x800
//   (broken in a hand: its break action may run a frame after the hand changed, so the "left" rings count then only);
// - p2Throw: P2's copy still in the throw this game made for it (ThrowP2Copy);
// - sharedContainer: a container lying or hung in the area, on no Frank; freeTank / loose: as the break sync means them.
// Ours to show (the partner has no copy where it broke): any item in our throw, a container in our hand. P2's to note
// only (the partner's game shows it): its throw, a container in its hand. Skipped (not told as an area break): those,
// items broken in a hand, and anything not lying in the area.
// 11-26: any other item of ours broken in our Frank's hand (a pushed mower worn out, a bat) is a show too (ourHand): the
// partner's P2 holds its copy, which breaks there as his did (ShowPartnerBreak); before, it was told nowhere and P2's
// copy just went with his next hand item. Not an armed item (a Propane Tank's blast keeps its own sharing).
struct BreakFacts {
    bool container, ordered, ownThrow, ownHandNow, ownHandLeft, inHand, p2Throw, p2HandNow, p2HandLeft;
    bool sharedContainer, freeTank, loose;
    bool armed = false;
};
struct BreakKind {
    bool ourContainer, p2Container, ourShow, p2Note, skip;
    bool ourHand;
};
inline BreakKind ClassifyBreak(const BreakFacts& f)
{
    BreakKind k = {};
    const bool ownThrow = !f.ordered && f.ownThrow;
    k.ourContainer = f.container && !f.ordered && (ownThrow || f.ownHandNow || (f.inHand && f.ownHandLeft));
    k.p2Container = f.container && !f.ordered && !k.ourContainer &&
                    (f.p2Throw || f.p2HandNow || (f.inHand && f.p2HandLeft));
    k.ourHand = !f.container && !f.armed && !f.ordered && !ownThrow && f.inHand && (f.ownHandNow || f.ownHandLeft);
    k.ourShow = ownThrow || k.ourContainer || k.ourHand;
    k.p2Note = !f.ordered && !k.ourShow && (k.p2Container || f.p2Throw);
    k.skip = f.container ? !f.sharedContainer || f.inHand || k.ourContainer || k.p2Container
                         : (!f.freeTank && (!f.loose || f.inHand)) || f.ownThrow || f.p2Throw;
    return k;
}

// Which item of ours a partner's drop report (ItemDrop: his Frank's drop or throw at rest, a container's contents, the
// host's zombie's fallen hand item) is the twin of, among the live items of that id here; -1 = none: a copy is made.
// Only a known twin is taken: P2's copy of his throw (ThrowP2Copy) at any distance (it may bounce further or still fly),
// else the item our zombie copy let go when the host's did (ZombieHandFrame) within `range` of the spot. Any other item
// of the id is never taken: a Toolbox's three Saw Blades arrive as three drops a few cm apart, and each must stay (11-22
// review: the second moved the first), as must the area's own items lying near a drop.
// One hung on anything (+0x28: a Frank stowed or holds it, a zombie took it) since its throw or fall is no twin: the
// drop would write world coordinates into its parent-relative place (11-22 review).
// After P2's throws come P2's put-down copies (PartnerPutDown), also at any distance: each is the twin of one put-down of
// his, so a report never leaves one lying beside the copy it makes.
struct DropCandidate {
    float dist2;       // to the reported spot, squared
    bool  p2Throw;     // P2's copy still in the throw made here
    bool  zombieFall;  // what our zombie copy let go of, not yet matched
    bool  hung = false;
    bool  p2PutDown = false;  // P2's copy put down here, waiting for his report
    bool  unitFall = false;   // (zombieFall too) an enemy copy's fall (UnitFallRecent): the narrower UnitFallTwinReach
};
// The reach of a zombie or enemy copy's fall to the reported spot (PickDropTwin's `range`): 10 m for an item a zombie
// holds (ZombieKeptItem), else 300 cm. One its copy lost earlier lies where the copy was then, and the host's zombie may
// let go meters on. A cart rolls on after the let-go's random throw (0x14027D9D0, each game's own random numbers) and a
// fight or a blast shoves it in one game only, so a copy's fallen cart can lie meters from the host's and the guest made
// a second one (12-01 17:17:25: the copy dropped its own, 0.5 s later the host's report was "placed here"; why it was
// not taken is not in that log). Every fall record is a copy's item let go at a let-go of the host's, so the wider
// reach takes no item of the area's own.
inline float ZombieFallTwinReach(uint16_t item) { return ZombieKeptItem(item) ? 1000.0f : 300.0f; }
// Guest (ZombieHandFrame): a zombie copy's hand item (ZombieKeptItem: a cart or mower, a tank, a gun ...) that left its
// hand between two looks of ours and not by our own steps (the game's code: a hit on the copy, a bump, the item's own
// update), still a live item, is kept for the host's let-go of that zombie (HandStep then does nothing: the copy's hand
// is already empty, and no fall record existed, so the host's report made a second one). `live`: listed, alive, a uItem.
inline bool CopyLostKept(bool live, uint16_t item) { return live && ZombieKeptItem(item); }
// At the host's let-go, that kept item is the fall record the host's drop report takes, if it is still live with the
// id the copy held, loose, and no other path places it.
inline bool LostTwinUsable(bool live, bool sameId, bool loose, bool busy) { return live && sameId && loose && !busy; }
// A kept lost cart counts only in the area visit it was lost in (an address of another visit names another item) and
// for kLostCartMs: a drop report that comes before the copy shows its let-go, or after the copy was removed, finds it
// too (the report names no zombie, so the nearest within ZombieFallTwinReach).
constexpr uint32_t kLostCartMs = 120000;
inline bool LostEntryCurrent(bool sameVisit, uint32_t ageMs) { return sameVisit && ageMs < kLostCartMs; }
// A kept lost cart as ZombieHandFrame reads it: `live` (listed, alive, a uItem), `sameId` (the id the copy held), `loose`
// (drcoop.cpp LooseItem), `hung` (out in the world but still hung on a unit: +0x28 set, no Frank's or zombie's hand),
// `busy` (another path tells its place).
struct LostFacts {
    bool live, sameId, loose, hung, busy;
};
// At the host's let-go of its zombie, and on each frame after while it waits: usable (LostTwinUsable) = the fall record
// his drop report takes; still hung where it left the copy's hand = kept and judged again each frame for kLostHungMs;
// else forgotten. The game's own let-go empties the copy's hand at once and clears the cart's +0x28 only in a later
// update (test 35, 12-02, guest: "hung on a unit" when the hand emptied, loose a frame later); when the host's let-go
// came in that same frame the entry was dropped as "in a hand or hung" and his report made a second cart (2 of 5).
enum class LostStep : uint8_t { Twin, Wait, Forget };
constexpr uint32_t kLostHungMs = 10000;
inline LostStep LostLetGoStep(const LostFacts& f, uint32_t sinceLetGoMs)
{
    if (LostTwinUsable(f.live, f.sameId, f.loose, f.busy)) return LostStep::Twin;
    return f.live && f.sameId && f.hung && !f.busy && sinceLetGoMs < kLostHungMs ? LostStep::Wait : LostStep::Forget;
}
// A drop report of the host's that finds a kept lost cart within the reach still hung: it is no twin to move (the place
// written would be parent-relative), so it goes and his is made at the spot (no second cart).
inline bool LostReportHung(const LostFacts& f) { return f.live && f.sameId && f.hung && !f.busy; }
// The kept lost carts (guest, ZombieHandFrame; main thread): one per host zombie id, of one area visit.
struct LostCarts {
    struct Entry {
        uintptr_t item;     // 0: none (or taken)
        uint16_t  zid, id, visit;
        uint32_t  at;       // when it left the copy's hand
        uint32_t  letGoAt;  // the host's let-go found it still hung (0: not yet): judged again each frame (Recheck)
        bool      taken;    // a drop report took it (the let-go then says so)
        bool      doubt;    // the host went unheard since (LostSweepStep: never swept then)
    };
    // 64 (16 until 12-07): every bumped weapon, tank or meat of a copy is kept now too, for up to 2 minutes; a crowd
    // filled 16 and evicted entries still waiting for their let-go (review 2, D1).
    static constexpr int kN = 64;
    Entry e[kN] = {};
    void Clear()
    {
        for (Entry& x : e) x = {};
    }
    bool Current(const Entry& x, uint16_t visit, uint32_t now) const
    {
        return LostEntryCurrent(x.visit == visit, now - x.at);
    }
    // Its cart left the copy's hand: kept (its zombie's older one replaced, one waiting after a let-go never; no free
    // entry: the oldest goes).
    void Note(uint16_t zid, uintptr_t item, uint16_t id, uint16_t visit, uint32_t now)
    {
        Entry* w = nullptr;
        for (Entry& x : e)
            if (x.zid == zid && (x.item || x.taken) && !x.letGoAt) w = &x;
        for (Entry& x : e)
            if (!w && !x.item && !x.taken) w = &x;
        if (!w) {
            w = &e[0];
            for (Entry& x : e)
                if (now - x.at > now - w->at) w = &x;
        }
        *w = {item, zid, id, visit, now, 0, false, false};
    }
    // The entry the host's let-go of zombie `zid` judges (not one whose let-go was judged already).
    Entry* Of(uint16_t zid, uint16_t visit, uint32_t now)
    {
        for (Entry& x : e)
            if ((x.item || x.taken) && !x.letGoAt && x.zid == zid && Current(x, visit, now)) return &x;
        return nullptr;
    }
    // Kept, for a drop report that names no zombie (PlacePartnerDrop): before the let-go, or waiting after it.
    bool Waiting(uintptr_t item, uint16_t visit, uint32_t now) const
    {
        for (const Entry& x : e)
            if (item && x.item == item && Current(x, visit, now)) return true;
        return false;
    }
    void Taken(uintptr_t item)  // (once: no second report takes it; one past its let-go is done with)
    {
        for (Entry& x : e)
            if (item && x.item == item) {
                if (x.letGoAt) {
                    x = {};
                    continue;
                }
                x.item = 0;
                x.taken = true;
            }
    }
    // The host's let-go: Twin (the caller makes the fall record) and Forget clear the entry; Wait keeps it.
    LostStep LetGo(Entry& x, const LostFacts& f, uint32_t now)
    {
        const LostStep s = LostLetGoStep(f, 0);
        if (s == LostStep::Wait) x.letGoAt = now ? now : 1;
        else x = {};
        return s;
    }
    // A later frame, for an entry waiting after its let-go.
    LostStep Recheck(Entry& x, const LostFacts& f, uint32_t now)
    {
        const LostStep s = LostLetGoStep(f, now - x.letGoAt);
        if (s != LostStep::Wait) x = {};
        return s;
    }
};
// unitRange: an enemy copy's fall's reach (DropCandidate::unitFall); range otherwise.
inline int PickDropTwin(const DropCandidate* c, int n, float range, float unitRange)
{
    int best = -1;
    for (int i = 0; i < n; ++i)
        if (c[i].p2Throw && !c[i].hung && (best < 0 || c[i].dist2 < c[best].dist2)) best = i;
    if (best >= 0) return best;
    for (int i = 0; i < n; ++i)
        if (c[i].p2PutDown && !c[i].hung && (best < 0 || c[i].dist2 < c[best].dist2)) best = i;
    if (best >= 0) return best;
    for (int i = 0; i < n; ++i) {
        const float r = c[i].unitFall ? unitRange : range;
        if (c[i].zombieFall && !c[i].hung && c[i].dist2 <= r * r && (best < 0 || c[i].dist2 < c[best].dist2)) best = i;
    }
    return best;
}
inline int PickDropTwin(const DropCandidate* c, int n, float range) { return PickDropTwin(c, n, range, range); }

// An enemy copy's fall's reach to the reported spot: 300 cm, 10 m for a pushed item, as before 12-07. The wider reach
// of the items zombies hold (ZombieFallTwinReach) is for a zombie copy's lost item only (review 2, D4: a cultist's
// knife 0x4C must not take a fall 10 m off).
inline float UnitFallTwinReach(uint16_t item) { return PushItemId(item) ? 1000.0f : 300.0f; }
// The twin of a partner's drop report of item `item` (PlacePartnerDrop's call): PickDropTwin with that item's fall reach.
inline int PickDropTwinFor(const DropCandidate* c, int n, uint16_t item)
{
    return PickDropTwin(c, n, ZombieFallTwinReach(item), UnitFallTwinReach(item));
}


// The partner's put-down on the watcher's screen (drcoop.cpp PutDownFrame). A Frank's drop is player mode 0 action 13
// (0x1401F2290): step 0 plays the put-down motion (0x404 for most items, table 0x1411DA678), step 1 waits for the
// motion's event (+0x1F0 bit 2), then the let-go 0x1401F74E0 releases the hand item into the world (0x140075100 from the
// Frank's place 100 cm up, his yaw; hand +0x1230 / +0x15CC cleared, 0x140132C40) and 0x1401F54B0 takes the next record
// into the hand. Until 11-26 the watcher deleted P2's copy as soon as the partner's newest state (a render delay ahead of
// the P2 shown) named another item, or 1.5 s after an empty hand, and placed a new item at his drop report (sent once
// his item lay still 600 ms): the item left P2's hand early and appeared on the ground a second later.
// A put-down is read from his states: the state before held `prevHeld` in mode 0 action 13, the new one names another
// item (or none), both in our area, at most kPutDownGapMs apart (a longer gap may hide a switch after an interrupted
// drop). The previous state, not the new one: a large item's drop (motion 0x432) ends the action in the release's own
// frame, and a switch out of a new drop of the next item must not count. Same id next: no change seen, nothing done.
constexpr uint8_t  kDropAction = 13;
constexpr uint32_t kPutDownGapMs = 250;
inline bool PartnerPutDown(bool prevKnown, uint16_t prevHeld, uint32_t prevRno, uint16_t newHeld, bool sameArea,
                           uint32_t gapMs)
{
    return prevKnown && prevHeld != 0xFFFF && newHeld != prevHeld && (prevRno & 0xFF) == 0 &&
           ((prevRno >> 8) & 0xFF) == kDropAction && sameArea && gapMs <= kPutDownGapMs;
}
// Same id next (two bats: his hand goes 4 -> 4, test 26 11:53:43): the id never changes, and the step byte stays 1
// through the let-go (0x1401F2350 waits on the motion event, lets go, takes the next record, and ends the action only
// with the motion), so his states alone cannot show it. The sender counts its let-gos into the world in a put-down
// (OwnPutDownLetGo: its hand item object left the hand while it was or is in mode 0 action 13, not thrown;
// PlayerState.putDowns, protocol 74); the receiver takes an advance of that count with the same id held before and after
// and the state before in action 13 as the put-down (the other id cases stay PartnerPutDown's: never both). The count
// moves only with a let-go: a stack's count, a reload or a swap to a same-id item outside action 13 never does.
inline bool OwnPutDownLetGo(uint8_t lastMode, uint8_t lastAction, uint8_t mode, uint8_t action, bool thrown)
{
    return !thrown && ((lastMode == 0 && lastAction == kDropAction) || (mode == 0 && action == kDropAction));
}
inline bool PartnerPutDownSameId(bool prevKnown, uint16_t prevHeld, uint32_t prevRno, uint8_t prevPutDowns,
                                 uint16_t newHeld, uint8_t newPutDowns, bool sameArea, uint32_t gapMs)
{
    return prevKnown && prevHeld != 0xFFFF && newHeld == prevHeld && newPutDowns != prevPutDowns &&
           (prevRno & 0xFF) == 0 && ((prevRno >> 8) & 0xFF) == kDropAction && sameArea && gapMs <= kPutDownGapMs;
}
// P2's copy is released (the same let-go on P2, its hand copy kept until then) once the P2 shown has reached the
// partner's state that first had the hand empty: shownMs (his clock P2 is shown at) at or past hisMs. With no shown
// sample by kPutDownWaitMs it is given up and P2's copy goes as before (deleted; his report places the item).
constexpr uint32_t kPutDownWaitMs = 600;
enum class PutDownGo : uint8_t { Wait, Release, GiveUp };
inline PutDownGo PutDownStep(bool shown, uint32_t shownMs, uint32_t hisMs, uint32_t waitedMs)
{
    if (shown && static_cast<int32_t>(shownMs - hisMs) >= 0) return PutDownGo::Release;
    return waitedMs >= kPutDownWaitMs ? PutDownGo::GiveUp : PutDownGo::Wait;
}
// His drop report against P2's put-down copy (PickDropTwin chose it): kept where it lies within kPutDownKeepCm, else
// removed and made exactly there (a body item cannot be moved by writing its place). The let-go puts the item at the
// hand as drawn (the item's hand state 0x140176F94: +0xE0, clipped from the start +0x2EF0 by 0x14018AD30), so both copies
// land alike only when P2's hand is posed as his (FollowSkips: the put-down 13 is followed). Test 25 (11-26, 14
// put-downs, before that follow) found them 51-92 cm apart and every one was made again: a hop of that size about a
// second after it landed. Kept up to 100 cm: every later lookup by place reaches further (the partner's pickup and
// RemoveLyingItem 300 cm, a break twin kBreakMatchRange 300 cm, a zombie fall's twin 300 cm, the layout's move 10 m with
// no copy made or lost); only the layout's "in place" (50 cm) and a knock's spare of a just-placed copy (kKnockMoved)
// are nearer. The spare would leave a kept copy lying at his pickup, so a kept copy is never noted as just placed
// (PlacePartnerDrop). Other twins (P2's throw, a zombie copy's fall) keep the 5 cm limit.
constexpr float kPutDownKeepCm = 100.0f;
inline bool DropTwinKept(bool p2PutDown, float dist2)
{
    const float cm = p2PutDown ? kPutDownKeepCm : 5.0f;
    return dist2 <= cm * cm;
}
// A put-down copy that no report of his took (not picked up by our Frank either) is removed after kPutDownOrphanMs: he
// reports a drop by 5 s after his hand let go (WatchOwnDrop), so none by then means his game booked no drop (it broke as
// it left his hand, it went to a holder, his area changed first), and before 11-26 our game had no item then either. A
// report after that places one as any drop.
constexpr uint32_t kPutDownOrphanMs = 8000;
inline bool PutDownOrphan(bool taken, uint32_t ageMs) { return !taken && ageMs >= kPutDownOrphanMs; }

// P2's hand item left P2's hand by the game's own code and still lies loose in our world (drcoop.cpp NoteP2OwnLetGo):
// 0x1401F7470 lets a large item go into the world (and takes our next inventory record into P2's hand) as a hold
// begins on P2 (the mode-3 entry 0x1401E9690: a zombie's grab) or a hit reaction starts (the mode-2 entry, 0x1401E4734).
// Nothing of ours knew it, so the partner's drop report of the same item made a second one (12-01 16:34:25, the heavy
// machine gun 0x109: "P2's item: 14 -> 109" in the grab's frame, then "placed here"). `live`: listed, alive, the same
// id; `loose`: in nobody's hand, hung on nothing; `ours`: a path of ours put it there or deals with it (P2's put-down or
// throw copy, P2's pushed copy, breaking); `held`: another unit's hand slot names it (a give). Kept, it waits for his
// report as a put-down copy does (PickDropTwin, DropTwinKept, PutDownOrphan); with no free slot it goes (his report then
// places his). The let-go (0x1401F74E0 -> 0x140075100) writes nothing of the item's +0x28, so one not loose yet is
// looked at again each frame for kP2LetGoWaitMs; one still hung by then (stowed: hung on P2) is left.
constexpr uint32_t kP2LetGoWaitMs = 1000;
// What makes an item that left P2's hand ours to leave alone (`ours` below): P2's put-down entry, a break (running, or
// flagged in the hand: +0x2F48 0x800, its action may start a frame later), P2's throw copy, P2's pushed copy, any path
// that tells or places it (ItemPlaceBusy: our drop in flight or watched, a container's content, a zombie or enemy
// copy's fall, a copy a partner's drop just placed, our push's knock watch), or an address that may be another item's
// by now (our put-away deleted it this frame or the last, or the item there has no model yet: made this frame).
struct P2LetGoPaths {
    bool tracked, breaking, brokeInHand, p2Throw, pushCopy, placeBusy, reused;
};
inline bool P2LetGoOurs(const P2LetGoPaths& p)
{
    return p.tracked || p.breaking || p.brokeInHand || p.p2Throw || p.pushCopy || p.placeBusy || p.reused;
}
// Our inventory's records written for P2 (drcoop.cpp TakeNextHook, StowWith): blocked for P2 outside its own update,
// whose writes RunP2Update puts back already (12-01 16:34:25: a zombie's hold on P2 took our next record, item 14, into
// P2's hand from the zombie's update). Our own Frank's, and P2's inside its update, pass as they are.
inline bool P2InvWriteBlocked(bool forP2, bool inP2Update) { return forP2 && !inP2Update; }
// Which path a blocked write came by, from its call site (an RVA): the take-next in the large-item let-go 0x1401F7470
// (a hold or a hit reaction beginning on P2), another take-next, the stow in the item swap 0x1401F7CE0 (an NPC's give),
// another stow.
enum class InvPath : uint8_t { TakeLargeLetGo, TakeOther, StowSwap, StowOther };
constexpr int kInvPaths = 4;
constexpr uint32_t kTakeInLargeLetGo = 0x1F74AC, kStowInSwap = 0x1F7D15;
inline InvPath InvGuardPath(uint32_t siteRva, bool stow)
{
    if (stow) return siteRva == kStowInSwap ? InvPath::StowSwap : InvPath::StowOther;
    return siteRva == kTakeInLargeLetGo ? InvPath::TakeLargeLetGo : InvPath::TakeOther;
}
// The development build's inventory line: at most every 10 s, and only when the count or the first records changed.
constexpr uint32_t kInvTallyMs = 10000;
inline bool InvTallyDue(bool changed, uint32_t sinceMs) { return changed && sinceMs >= kInvTallyMs; }

// --- the pad's rumble (report 4 of 12-01: the guest's pad shook for the host's Frank) ---
// The game's rumble request 0x14002C890(kind) names no player: it sets the envelope (table 0x14115C740) of the pad that
// last gave input (GetLastInputSocket 0x140652610; pad +0x33C / +0x39C, sent by XInputSetState in 0x140656890). P2 is
// a player of the game's, so its swings, shots, hits taken and holds asked for our pad's rumble too, inside P2's update
// (the input swap points the last socket at pad slot 1, XInput user 0, and keeps only the button state) and outside it
// (hit callbacks, items, enemies on the job threads). Each of its 28 calls is taken but the options menu's two and the
// arena jeep's two (ours alone); the caller's register named at the site (a `mov r8, reg` stub) gives the request's
// subject, and a request whose subject is P2 never reaches our pad.
enum class RumbleReg : uint8_t { Rbx, Rbp, Rsi, Rdi };
constexpr int kRumbleRegs = 4;
enum class RumbleSubject : uint8_t {
    Frank,      // the register is the Frank (the swing or move's own, or the one hit)
    ItemHolder, // an item: its holder +0x2F88
    ShapeUnit,  // a hit callback's victim shape: [[reg+0x20]+0xA0]
    RecordUnit, // a hit record: its unit +8 (Brock's: his cached target +0x1480)
    HoldGroup,  // a hold group: unit A +0x28 and unit B +0x30
};
enum class RumblePath : uint8_t { P2Hand, P2Hit, P2Move, HitOnP2, EnemyOnP2, HoldWithP2, ItemHitOnP2 };
constexpr int kRumblePaths = 7;
struct RumbleSite {
    uint64_t      va;  // the call of 0x14002C890
    RumbleReg     reg;
    RumbleSubject subject;
    RumblePath    path;
    bool          victimR9;  // also its victim unit (rdi there) in r9: a hit on P2 by an item P2 does not hold
};                           // (RumblePath::ItemHitOnP2)
constexpr RumbleSite kRumbleSites[] = {
    {0x14006E923, RumbleReg::Rbx, RumbleSubject::ItemHolder, RumblePath::P2Hand},  // uOm39 extinguisher spray
    {0x14018B908, RumbleReg::Rbx, RumbleSubject::ItemHolder, RumblePath::P2Hand},  // an item's swing contact 0x14018B410
    {0x14018CBBB, RumbleReg::Rbx, RumbleSubject::ItemHolder, RumblePath::P2Hand},  // a use of a player's item 0x14018CB80
    // the hand-item hit callback 0x140189AC0: its item (rbx = [shape+0x58], held or thrown), its victim rdi = [rcx+0x18]
    {0x140189D4C, RumbleReg::Rbx, RumbleSubject::ItemHolder, RumblePath::P2Hit, true},
    {0x140189D6D, RumbleReg::Rbx, RumbleSubject::ItemHolder, RumblePath::P2Hit, true},
    {0x1401F47AC, RumbleReg::Rdi, RumbleSubject::Frank, RumblePath::P2Hit},  // body hit callback 0x1401F4720: the attacker
    {0x1401DC18C, RumbleReg::Rdi, RumbleSubject::Frank, RumblePath::P2Move},  // mode 1 actions 24/26 0x1401DBB70
    {0x1401E6253, RumbleReg::Rbx, RumbleSubject::Frank, RumblePath::P2Move},  // mode 2 action 0x1401E5D50
    {0x1401E66BE, RumbleReg::Rbx, RumbleSubject::Frank, RumblePath::P2Move},
    {0x1401F0584, RumbleReg::Rdi, RumbleSubject::Frank, RumblePath::P2Move},  // mode 0 action 25 0x1401F01F0
    {0x1401EF161, RumbleReg::Rbx, RumbleSubject::Frank, RumblePath::P2Move},  // fall damage 0x1401EF140
    {0x1401E460A, RumbleReg::Rbx, RumbleSubject::Frank, RumblePath::HitOnP2},  // the hit taker 0x1401E45B0
    {0x14021E774, RumbleReg::Rdi, RumbleSubject::RecordUnit, RumblePath::EnemyOnP2},  // Brock uEm41 0x14021E520
    {0x14024583D, RumbleReg::Rbx, RumbleSubject::ShapeUnit, RumblePath::EnemyOnP2},   // Larry uEm49's hit 0x1402457E0
    {0x140278C60, RumbleReg::Rbp, RumbleSubject::ShapeUnit, RumblePath::EnemyOnP2},   // uZombie's hit 0x140278B80
    {0x1402F0A59, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupFaceCrasher
    {0x1402F4535, RumbleReg::Rsi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupMobZombie
    {0x1402F495F, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},
    {0x1402F82D2, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupNeckSlash
    {0x1402FD0E5, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupSickleCut
    {0x1402FD829, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupSleeper
    {0x1402FDA45, RumbleReg::Rdi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},
    {0x1402FE3A5, RumbleReg::Rsi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},  // cHoldGroupViscerachop
    {0x1402FE40E, RumbleReg::Rsi, RumbleSubject::HoldGroup, RumblePath::HoldWithP2},
};
constexpr int kRumbleSiteCount = static_cast<int>(sizeof(kRumbleSites) / sizeof(kRumbleSites[0]));
inline const RumbleSite* RumbleSiteAt(uint64_t va)
{
    for (const RumbleSite& s : kRumbleSites)
        if (s.va == va) return &s;
    return nullptr;
}
// The stub's `mov r8, reg` (REX.W + 89 /r).
inline void RumbleMovR8(RumbleReg r, uint8_t out[3])
{
    static const uint8_t modrm[] = {0xD8, 0xE8, 0xF0, 0xF8};  // rbx, rbp, rsi, rdi into r8
    out[0] = 0x49;
    out[1] = 0x89;
    out[2] = modrm[static_cast<int>(r)];
}
// The second stub move of a victimR9 site: `mov r9, rdi`.
constexpr uint8_t kRumbleMovR9Rdi[3] = {0x49, 0x89, 0xF9};
// A request whose subject (one unit, or a hold group's two) is P2 is dropped; null, our Frank and the rest pass.
inline bool RumbleDrop(const void* p2, const void* a, const void* b = nullptr)
{
    return p2 && (a == p2 || b == p2);
}
// The path a request is dropped by (-1: it goes to the game): its subject P2 (the site's path), or, at a victimR9 site,
// its victim P2 (ItemHitOnP2). A friendly hit (our Frank's item on P2) never reaches the call: the hit filter drops it.
inline int RumbleDropPath(const RumbleSite& site, const void* p2, const void* a, const void* b, const void* victim)
{
    if (RumbleDrop(p2, a, b)) return static_cast<int>(site.path);
    if (site.victimR9 && RumbleDrop(p2, victim)) return static_cast<int>(RumblePath::ItemHitOnP2);
    return -1;
}
enum class P2LetGo : uint8_t { Wait, Ignore, Keep, Remove };
inline P2LetGo P2OwnLetGo(bool live, bool loose, bool ours, bool held, bool slotFree, uint32_t ageMs)
{
    if (!live || ours || held || ageMs >= kP2LetGoWaitMs) return P2LetGo::Ignore;  // (never past its window)
    if (!loose) return P2LetGo::Wait;
    return slotFree ? P2LetGo::Keep : P2LetGo::Remove;
}

// His hand item left his hand outside the actions that hand items over (mode 0: 7 carry, 12 pick up, 13 drop, 14
// switch, 20 take out, 24 special move, 25 clothes, 30 receive, 31 equip next, 37 machine, 40 give, 42 stow): it may
// have broken there (0x140130FC0 in his player update: durability or uses at 0, +0x2F48 0x800, hand emptied by
// 0x1401F8150, the next item taken out), and his show of that break (kBreakShow, ClassifyBreak ourHand) comes as an
// item event a frame or two after the state that already names his next item. P2's copy then stays in P2's hand up to
// kHandBreakWaitMs (SyncP2Item, P2PushLetGo) so the show breaks that copy instead of a new one made for it. Thrown,
// eaten or let go otherwise: it goes as before, that much later.
constexpr uint32_t kHandBreakWaitMs = 300;
inline bool HandOverAction(uint8_t action)
{
    switch (action) {
    case 7: case 12: case 13: case 14: case 20: case 24: case 25: case 30: case 31: case 37: case 40: case 42:
        return true;
    default:
        return false;
    }
}
inline bool HandBreakHold(bool prevKnown, uint16_t prevHeld, uint32_t prevRno, uint16_t newHeld, bool sameArea)
{
    const bool handOver = (prevRno & 0xFF) == 0 && HandOverAction(static_cast<uint8_t>(prevRno >> 8));
    return prevKnown && prevHeld != 0xFFFF && newHeld != prevHeld && sameArea && !handOver;
}

// Container contents (protocol 64). The maker tells each content item where its break callback made it (its start):
// the four item callbacks at once (they give it its physics body there, 0x140180930 with no launch speed), a mannequin
// limb once its own update has kicked it (+0x2F4C bit 2: 0x14017FAC6, a random direction from the maker's numbers) or
// kSpillKickWaitMs after the break without one (the copy then kicks its own).
constexpr uint32_t kSpillKickWaitMs = 300;
inline bool SpillStartReady(bool limb, bool kickSeen, uint32_t ageMs)
{
    return !limb || kickSeen || ageMs >= kSpillKickWaitMs;
}

// The maker's rest report of a content item against the copy that fell here from its start (matched by the start's
// id only: a Toolbox's three blades lie a few cm apart). Its copy:
// - not here (no start was applied): Place, as any drop;
// - picked up by our Frank while it fell (his pickup went to the maker): Skip, nothing is placed;
// - made but not live yet (move state < 2 until its first update: a start and its rest report can be applied in one
//   frame, after an area load held them): Wait, up to kSpillSettleWaitMs;
// - gone otherwise or no longer lying loose: Place;
// - still moving: Wait, until still kSpillStillMs or kSpillSettleWaitMs after the report;
// - at rest within kSpillSettleCm of the maker's spot: Keep (no pop); else Replace (a body item cannot be moved by
//   writing its place: it is removed and one made at the spot, as PlacePartnerDrop does for twins).
// kSpillSettleCm: both copies start at the same place and turn with no launch speed, so they land a few cm apart unless
// something here differs; 25 cm is about one item's size, well inside the item layout's "in place" match (50 cm, so a
// later layout keeps it) and the pickup match (3 m, so either Frank's pickup still finds the pair).
constexpr float    kSpillSettleCm = 25.0f;
constexpr uint32_t kSpillStillMs = 400, kSpillSettleWaitMs = 2000;
enum class SpillSettle : uint8_t { Place, Skip, Wait, Keep, Replace };
struct SpillCopyFacts {
    bool     found;    // a copy of that start fell here
    bool     taken;    // our Frank picked it up
    bool     lying;    // live, loose, not breaking
    uint32_t stillMs;  // how long it has not moved (over 5 cm)
    uint32_t sinceReportMs;
    float    dist2;    // to the maker's rest spot, squared
    bool     young = false;  // listed, not live yet (so not lying)
};
inline SpillSettle DecideSpillSettle(const SpillCopyFacts& f)
{
    if (!f.found) return SpillSettle::Place;
    if (f.taken) return SpillSettle::Skip;
    if (!f.lying) return f.young && f.sinceReportMs < kSpillSettleWaitMs ? SpillSettle::Wait : SpillSettle::Place;
    if (f.stillMs < kSpillStillMs && f.sinceReportMs < kSpillSettleWaitMs) return SpillSettle::Wait;
    return f.dist2 <= kSpillSettleCm * kSpillSettleCm ? SpillSettle::Keep : SpillSettle::Replace;
}

// The falling copies' table (drcoop.cpp g_spillFalls): an entry is free only with neither an item nor a start. A full
// table makes no copy (-1): the maker's rest report then places the item as any drop, so it is never in two copies.
inline int FreeSpillSlot(const bool* hasItem, const bool* hasStart, int n)
{
    for (int i = 0; i < n; ++i)
        if (!hasItem[i] && !hasStart[i]) return i;
    return -1;
}

// Container contents' start ids paired with an item after the falling copy's entry is over (settled, or never made), so
// a later ItemPickup naming that start (net::ItemPickup.start) takes exactly that item. `item` 0: no item of it here (a
// copy our Frank took, or none made). Kept `ms`; a full ring drops its oldest (a pickup then falls back to the nearest).
template <int N> struct SpillPairs {
    struct Entry {
        uint32_t  start;  // 0: free
        uint16_t  area;
        uintptr_t item;
        uint32_t  at;
    };
    Entry e[N] = {};
    uint32_t ms;
    explicit SpillPairs(uint32_t lifeMs) : ms(lifeMs) {}
    bool Live(const Entry& x, uint32_t now) const { return x.start && now - x.at < ms; }
    void Add(uint32_t start, uint16_t area, uintptr_t item, uint32_t now)
    {
        if (!start) return;
        Entry* slot = nullptr;
        for (Entry& x : e)
            if (x.start == start && x.area == area) slot = &x;
        for (Entry& x : e)
            if (!slot && !Live(x, now)) slot = &x;
        if (!slot) {
            slot = &e[0];
            for (Entry& x : e)
                if (now - x.at > now - slot->at) slot = &x;
        }
        *slot = {start, area, item, now};
    }
    const Entry* Find(uint32_t start, uint16_t area, uint32_t now) const
    {
        for (const Entry& x : e)
            if (start && x.start == start && x.area == area && Live(x, now)) return &x;
        return nullptr;
    }
    const Entry* FindItem(uintptr_t item, uint16_t area, uint32_t now) const
    {
        for (const Entry& x : e)
            if (item && x.item == item && x.area == area && Live(x, now)) return &x;
        return nullptr;
    }
    void Drop(uint32_t start, uint16_t area)
    {
        for (Entry& x : e)
            if (x.start == start && x.area == area) x = {};
    }
    void Clear()
    {
        for (Entry& x : e) x = {};
    }
};
// The maker keeps its own longer than the copy's game: a pickup the partner names with our start finds our item.
constexpr uint32_t kSpillPairTheirsMs = 15000, kSpillPairOursMs = 20000;

// A partner's ItemPickup that names a container content's start (protocol 64), and what it takes here:
// - Nearest: no start, or one we know nothing of (not in this area's copies or pairs): the nearest lying copy, as before;
// - Nothing: we know that start and nothing of it lies here (our Frank holds it, or no copy was made, or it went);
// - Copy: our falling copy of the partner's item; CopyLater: that copy is not live yet (removed once it is);
// - Item: the item paired with it (a settled copy, or our own content item the partner took his copy of).
enum class PickupPair : uint8_t { Nearest, Nothing, Copy, CopyLater, Item };
struct PickupPairFacts {
    uint32_t start;      // 0: none named
    bool     ours;       // the start is our own report (we made the item); else the partner's
    bool     entry;      // the partner's: our falling copy's entry for it
    bool     entryTaken; // ... our Frank picked that copy up
    bool     entryYoung; // ... made, not live yet
    bool     waiting;    // ours: our content item still waiting for its rest report
    bool     waitFree;   // ... and in nobody's hand
    bool     pair;       // a pair for it (either side)
    bool     pairLying;  // ... whose item still lies here
};
inline PickupPair DecidePickupPair(const PickupPairFacts& f)
{
    if (!f.start) return PickupPair::Nearest;
    if (!f.ours && f.entry) return f.entryTaken ? PickupPair::Nothing : f.entryYoung ? PickupPair::CopyLater : PickupPair::Copy;
    if (f.ours && f.waiting) return f.waitFree ? PickupPair::Item : PickupPair::Nothing;
    if (f.pair) return f.pairLying ? PickupPair::Item : PickupPair::Nothing;
    return PickupPair::Nearest;
}

// The nearest same-id item lying within `reach` for a pickup that names no start: never a copy still falling here (its
// own start pairs it; taking it severed that pairing and its rest report then made a second item), nor a copy the
// partner's drop placed here within kDropSpareMs that lies over kKnockMoved from the pickup: a knock report is a drop
// where the item rests, then a pickup where it lay (KnockSendsPickup), and with our copy at the old place gone or moved
// that pickup would take the copy its own drop just made. A drop and a pickup of the same item still pair (centimeters
// apart). -1: none.
constexpr uint32_t kDropSpareMs = 1000;
struct LyingCandidate {
    float dist2;
    bool  falling;
    bool  justPlaced;  // the partner's drop placed it here within kDropSpareMs (PlacePartnerDrop)
};
inline bool LyingTwinBeats(const LyingCandidate& c, float bestDist2)  // (bestDist2: the best so far, or the reach)
{
    return !c.falling && !(c.justPlaced && c.dist2 > kKnockMoved * kKnockMoved) && c.dist2 < bestDist2;
}
inline int PickLyingTwin(const LyingCandidate* c, int n, float reach)
{
    int best = -1;
    float bestD = reach * reach * 1.000001f;  // (one at the reach counts)
    for (int i = 0; i < n; ++i)
        if (LyingTwinBeats(c[i], bestD)) {
            bestD = c[i].dist2;
            best = i;
        }
    return best;
}
// A thrown item's launch (0x1401893D0, run in the item's own update as its flight starts): toward the point 1000 m out
// along the camera controller's view (its eye +0x130 plus the unit direction to its look-at +0x120 times 100000), from
// the item's place, 80 long, then turned R_y(yaw) R_x(-lift) R_y(-yaw) with yaw = atan2(x, z) (the elevation raised by
// `lift`: 0 in the generic hand-item throw 0x140176C20, 0.07 at some classes' own throw sites) into +0xFA0, w 0. The
// controller is ours, so P2's copy launched along our view (11-22: zero there outside our own aim, so no flight at
// all); drcoop.cpp ThrowAimHook gives P2's copy the partner's view through this. False: no direction (eye at the
// look-at, the item at the point, or not finite).
constexpr float kThrowAimReach = 100000.0f, kThrowLaunchSpeed = 80.0f;
inline bool ThrowLaunch(const float eye[3], const float at[3], const float from[3], float lift, float out[4])
{
    float d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
    const float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(dl > 1.0e-3f) || !(dl < 1.0e30f)) return false;
    float v[3];
    for (int k = 0; k < 3; ++k) v[k] = eye[k] + d[k] / dl * kThrowAimReach - from[k];
    const float vl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(vl > 1.0e-3f) || !(vl < 1.0e30f)) return false;
    for (float& c : v) c *= kThrowLaunchSpeed / vl;
    const float yaw = atan2f(v[0], v[2]);
    const float s1 = sinf(-yaw), c1 = cosf(-yaw), s2 = sinf(-lift), c2 = cosf(-lift), s3 = sinf(yaw), c3 = cosf(yaw);
    const float r1[3] = {v[0] * c1 + v[2] * s1, v[1], -v[0] * s1 + v[2] * c1};
    const float r2[3] = {r1[0], r1[1] * c2 - r1[2] * s2, r1[1] * s2 + r1[2] * c2};
    out[0] = r2[0] * c3 + r2[2] * s3;
    out[1] = r2[1];
    out[2] = -r2[0] * s3 + r2[2] * c3;
    out[3] = 0.0f;
    for (int k = 0; k < 3; ++k)
        if (!(out[k] == out[k]) || !(fabsf(out[k]) < 1.0e30f)) return false;
    return true;
}
// A received throw's start, used only near P2 (the release starts at the thrower, 0x1401F7670): 15 m.
constexpr float kThrowStartRange = 1500.0f;
inline bool ThrowStartNearP2(float dist2) { return dist2 == dist2 && dist2 <= kThrowStartRange * kThrowStartRange; }

// An aimed shot's ray (0x14018AA50, called by each gun's fire function in fire mode 1, in the item's own update): the
// direction is the camera controller's look-at less its eye (+0x120 - +0x130), the start the point on that ray as far
// from the eye as the gun's joint 0 is. The controller is ours, so P2's aimed shots started on OUR view's ray (by our
// Frank: the shotgun's 9 pellets, 11-24) and flew along it. drcoop.cpp AimRayHook feeds this the partner's view instead.
// Out: start w 1, direction w 0 (the controller's 4th lanes are unset). False: no ray (eye at the look-at, not finite).
inline bool AimShotRay(const float eye[3], const float at[3], const float gun[3], float start[4], float dir[4])
{
    const float d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
    const float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const float g[3] = {gun[0] - eye[0], gun[1] - eye[1], gun[2] - eye[2]};
    const float gl = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    if (!(dl > 1.0e-3f) || !(dl < 1.0e30f) || !(gl < 1.0e30f)) return false;
    for (int k = 0; k < 3; ++k) {
        start[k] = eye[k] + d[k] / dl * gl;
        dir[k] = d[k];
        if (!(start[k] == start[k]) || !(fabsf(start[k]) < 1.0e30f)) return false;
    }
    start[3] = 1.0f;
    dir[3] = 0.0f;
    return true;
}

// Whose view an aimed shot's ray takes (AimRayHook): the game's own (our controller) for every gun but P2's; P2's takes
// the partner's view sampled this frame or the last (P2CameraLend; the item fires after P2's update); without one, the
// gun's own barrel (its joint 0 +z from its joint 0), never our view.
enum class AimRayFrom : uint8_t { Game, PartnerView, GunBarrel };
inline AimRayFrom AimRaySource(bool p2Gun, bool network, bool viewKnown, uint64_t viewFrame, uint64_t frame)
{
    if (!p2Gun || !network) return AimRayFrom::Game;
    return viewKnown && frame >= viewFrame && frame - viewFrame <= 1 ? AimRayFrom::PartnerView : AimRayFrom::GunBarrel;
}
// [Test] AIMAT (drcoop.cpp AimAtShot): the target's place the runner published is used for our aimed shot's ray only
// when it is from this frame or the last, as the partner's view above (a stopped step's place dies with its frame).
inline bool AimAtFresh(bool known, uint64_t atFrame, uint64_t frame)
{
    return known && frame >= atFrame && frame - atFrame <= 1;
}

// Whether P2's items that read the camera controller inline (the Water Gun's aimed stream 0x140182220, the golf club's
// aimed ball 0x140188C70) are handed the fake controller holding the partner's view (drcoop.cpp AimFakeFrame): only
// while AimRaySource gives his view, both points finite and apart. Apart guards the golf club's division by
// |look-at - eye| (0x140188D56). The Water Gun divides by |look-at - muzzle| (0x140182412..0x140182438) and the golf
// club then by |aim point - holder| (0x140188DB9..DDF): neither is guarded, as in the game for our own Frank. Otherwise they read our own controller, as before (no barrel here: the fake is one per frame, and a club has none).
inline bool AimFakeOn(bool network, bool viewKnown, uint64_t viewFrame, uint64_t frame, const float eye[3],
                      const float at[3])
{
    if (AimRaySource(true, network, viewKnown, viewFrame, frame) != AimRayFrom::PartnerView) return false;
    float l2 = 0.0f;
    for (int k = 0; k < 3; ++k) {
        if (!(fabsf(eye[k]) < 1.0e30f) || !(fabsf(at[k]) < 1.0e30f)) return false;
        l2 += (at[k] - eye[k]) * (at[k] - eye[k]);
    }
    return l2 > 1.0f;  // (over 1 cm)
}

// --- shot rays (protocol 71: the same bullet holes on both screens) ---
// A shell's bullet hole is where its own swept ray meets the world (start +0x40, flight +0xFA0: the shell's move
// 0x1401BAD70 and world sweep 0x1401BAA30). drcoop.cpp ShellLaunchHook (the shell's first move, 0x1401BAF3E) records our
// Frank's shells' rays per shot and gives P2's shells of the same shot the partner's: hip and aimed fire, every pellet.
// Index: the shell's place in its shot, in the order the game launched them (the shotgun's 9 pellets).
constexpr uint32_t kShotRayRingCap = 16;   // our Frank's newest shells kept for the states
constexpr uint32_t kShotRaysSent = 12;     // a state carries at most this many (net::kMaxShotRays)
constexpr uint32_t kShotRayKeepMs = 1000;  // and none older (a shot not fired 600 ms past its time is gone: kShotDueMs)
constexpr uint8_t  kShotRayPellets = 16;   // a shot's shells past this many are not recorded (net::kMaxShotRayIndex)
constexpr uint32_t kShotRayStoreCap = 32;  // the partner's rays kept here
struct ShotRayRec {
    uint16_t serial;
    uint8_t  index;
    bool     aimed;  // +0x1412: the shell's range is the aimed one
    float    start[3], flight[3];
    uint32_t t;      // ours: when it launched (the ring's age)
};

// Our Frank's shells' rays, oldest first. A shell of the same shot as the newest one takes the next index; a new shot
// starts at 0. A full ring drops its oldest.
struct ShotRayRing {
    ShotRayRec r[kShotRayRingCap] = {};
    uint32_t   n = 0;
    uint32_t   overPellets = 0;  // shells past kShotRayPellets in one shot (not recorded)
    bool Add(uint16_t serial, bool aimed, const float start[3], const float flight[3], uint32_t now)
    {
        const bool same = n && r[n - 1].serial == serial;
        const uint32_t index = same ? r[n - 1].index + 1u : 0u;
        if (index >= kShotRayPellets) {
            ++overPellets;
            return false;
        }
        if (n == kShotRayRingCap) {
            for (uint32_t i = 1; i < n; ++i) r[i - 1] = r[i];
            --n;
        }
        ShotRayRec& e = r[n++];
        e.serial = serial;
        e.index = static_cast<uint8_t>(index);
        e.aimed = aimed;
        for (int k = 0; k < 3; ++k) {
            e.start[k] = start[k];
            e.flight[k] = flight[k];
        }
        e.t = now;
        return true;
    }
    // The rays a state tells now: the newest `max` no older than kShotRayKeepMs, oldest first.
    uint32_t Told(uint32_t now, ShotRayRec* out, uint32_t max) const
    {
        uint32_t first = n;
        while (first > 0 && n - first < max && now - r[first - 1].t <= kShotRayKeepMs) --first;
        for (uint32_t i = first; i < n; ++i) out[i - first] = r[i];
        return n - first;
    }
};

// A shot stamped in the unit pass (g_frame) it was fired in: ours when his count rose (with his hand item then: a gun
// can leave the hand in the frame of its last shot), P2's when it fires one of the partner's. The gun fires in line 9
// after both Franks' line 3, so its shells first move in that pass, or in the next one when line 9 runs as jobs (the
// shells are appended after the pass walked the line) or the gun was the line's last unit (0x140630790 reads the next
// unit before the move). `next`: the index P2's next shell of that shot takes.
constexpr uint32_t kShotStamps = 4;
struct ShotStamp {
    uint16_t serial;
    uint16_t item;
    uint64_t frame;
    uint8_t  next;
};
struct ShotStamps {
    ShotStamp s[kShotStamps] = {};
    uint32_t  n = 0;
    void Add(uint16_t serial, uint16_t item, uint64_t frame)
    {
        if (n == kShotStamps) {
            for (uint32_t i = 1; i < n; ++i) s[i - 1] = s[i];
            --n;
        }
        s[n++] = {serial, item, frame, 0};
    }
    // The shot a shell first moving in pass `frame` came from: with line 9 run as jobs, the newest one fired the pass
    // before; else the newest fired in this pass, or without one the pass before. Null: none (shots in two passes
    // running: the second one's wins; a gun that was the line's last unit then gives its shell the next shot's).
    ShotStamp* For(uint64_t frame, bool jobs)
    {
        for (int pass = jobs ? 1 : 0; pass <= 1; ++pass)
            for (uint32_t i = n; i-- > 0;)
                if (s[i].frame + static_cast<uint64_t>(pass) == frame) return &s[i];
        return nullptr;
    }
};

// Our Frank's shell at its first move is recorded only in network mode, for a shot of his (ShotStamps::For) whose hand
// item is the shell's type's gun (the shell type table's item: not the spit, a thrown item or a mounted gun).
inline bool ShotRayCapture(bool ownShell, bool network, const ShotStamp* shot, uint16_t shellGun)
{
    return ownShell && network && shot && shot->item == shellGun;
}

// The partner's rays as his states bring them: each new (serial, index) is kept, a repeat (the next state's copy) is
// not; when full, the oldest kept one makes room.
struct ShotRayStore {
    ShotRayRec r[kShotRayStoreCap] = {};
    uint32_t   n = 0, next = 0;
    const ShotRayRec* Find(uint16_t serial, uint8_t index) const
    {
        for (uint32_t i = 0; i < n; ++i)
            if (r[i].serial == serial && r[i].index == index) return &r[i];
        return nullptr;
    }
    uint32_t Intake(const ShotRayRec* in, uint32_t count)  // (the new ones: count)
    {
        uint32_t added = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (Find(in[i].serial, in[i].index)) continue;
            if (n < kShotRayStoreCap) r[n++] = in[i];
            else {
                r[next] = in[i];
                next = (next + 1) % kShotRayStoreCap;
            }
            ++added;
        }
        return added;
    }
};

// P2's shell at its first move: Game for any other shell, offline, or one whose type's gun is not the stamped shot's
// hand item (another shell source of P2's in that pass, as the spit: left as the game made it, no index used); Reported
// when it came from a shot of the partner's P2 fired (AimFireCheck, HipShotGate stamp it with his hand item:
// ShotStamps::For) and his ray for this shell of it is here; else Missing (the game's ray stays: the partner's view or
// P2's own pose and facing). A stamp item 0xFFFF (his hand empty in the state that told the shot: the gun left it in the
// frame of its last shot, while his own stamp kept the gun and recorded its rays) matches any gun.
enum class ShotRayUse : uint8_t { Game, Reported, Missing };
inline ShotRayUse ShotRayFor(bool p2Shell, bool network, const ShotStamp* shot, uint16_t shellGun, bool found)
{
    if (!p2Shell || !network || (shot && shot->item != 0xFFFF && shot->item != shellGun)) return ShotRayUse::Game;
    return shot && found ? ShotRayUse::Reported : ShotRayUse::Missing;
}

// Whether a loose item's break goes to the partner: never one an order made (it is the partner's) or one that is not ours
// to tell (skip). The host tells every other break; the guest claims its own Frank's hits, and a container of its own
// watched drop (a thrown one that broke after it came to rest: the host's copy lies where the drop report put it).
inline bool BreakTold(bool host, bool skip, bool ordered, bool ownHit, bool ourWatchedContainer)
{
    return !skip && !ordered && (host || ownHit || ourWatchedContainer);
}

// Survivor carries (decompiled 11-19). The interact handler (0x1401EC013) and Frank's action 7 (0x1401F0EB7, the
// re-carry after a door pass) begin a hold group of kind 8 (PiggyBack, on his back) or 9 (GiveShoulder, an arm over
// his shoulder) with an injured survivor (sHoldCtrl Begin: unit A the Frank, unit B the survivor). PiggyBack's group
// update (vtbl+0x28, 0x1402FA100) first sets both units' rno to mode 3 with action 8 and starts at phase 0 (the
// pick-up), or at phase 1 when +0xD0 is set (action 7 sets it: already on his back); then it drops a unit whose rno is
// no longer at mode 3 and ends with it. The phase (+0x11: 0 pick up, 1/4 stand, 2 walk, 3 run, 5 put down) picks both
// units' motions: the Frank's in his mode-3 handler (8: 0x1402F9820, 9: 0x1402F27D0), the survivor's in its own (8:
// 0x1402F9CE0, 9: 0x1402F2C60), which also sets its position and yaw to the Frank's while his motion moves; finding no
// group of its own it lets go and goes back to mode 0 (its own walking). GiveShoulder's update (0x1402F2F40) is the
// same with action 9. Both take the Frank handler's events (+0x38) in phase 1-5: 3 stand (phase 1), 4 walk (2), 5 run
// (3), 6 phase 4, 7 put down (5, set on his put-down press, player +0x2380 bit 10), 0x17 done (the put-down's end).
constexpr uint8_t kCarryPiggyBack = 8, kCarryShoulder = 9;
inline uint8_t CarryKindOfRno(uint32_t rno)
{
    const uint8_t mode = static_cast<uint8_t>(rno), kind = static_cast<uint8_t>(rno >> 8);
    return mode == 3 && (kind == kCarryPiggyBack || kind == kCarryShoulder) ? kind : 0;
}
inline bool IsCarryKind(int32_t kind) { return kind == kCarryPiggyBack || kind == kCarryShoulder; }
// P2 carries in our game exactly while the partner's Frank carries in his own (his state's rno), so the survivor is
// carried on both screens (its own game's carry is the one its presses made). Begin once he has carried kCarryBeginMs
// (P2's own start from his replayed press comes first when it comes) and P2 is in no group, not within kCarryRestMs of
// P2's last carry ending here (a hit dropped it; the partner's drop follows); let go once he has not carried for
// kCarryEndMs and P2's carry is that old too (P2's own put-down from his press usually comes first; a carry P2 has just
// begun waits for his state to show his own).
constexpr uint32_t kCarryBeginMs = 300, kCarryEndMs = 500, kCarryRestMs = 1500;
constexpr float    kCarryReachCm = 300.0f;  // the survivor P2 takes lies at most this far from P2
enum class CarryMirror : uint8_t { Keep, Begin, Release };
// (The guest, given the copy by the host's id, begins at once with no rest: beginAfterMs = restMs = 0. endAfterMs:
// CarryEndAfterMs. Never a Begin while the partner's Frank plays his put-down: it would be picked up and dropped.)
inline CarryMirror MirrorCarry(uint8_t partnerKind, uint32_t partnerSteadyMs, uint8_t p2CarryKind, uint32_t p2CarryAgeMs,
                               bool p2OtherHold, uint32_t sinceP2CarryEndedMs, uint32_t beginAfterMs = kCarryBeginMs,
                               uint32_t restMs = kCarryRestMs, uint32_t endAfterMs = kCarryEndMs,
                               bool partnerPuttingDown = false)
{
    if (partnerKind && !p2CarryKind && !p2OtherHold && !partnerPuttingDown && partnerSteadyMs >= beginAfterMs &&
        sinceP2CarryEndedMs >= restMs)
        return CarryMirror::Begin;
    if (!partnerKind && p2CarryKind && partnerSteadyMs >= kCarryEndMs && p2CarryAgeMs >= endAfterMs)
        return CarryMirror::Release;
    return CarryMirror::Keep;
}
// How old P2's carry must be before the mirror lets it go for want of the partner's: 500 ms for one the mirror began, or
// one his state has shown since; 3.5 s for one P2's own replayed press began before his state showed his (11-19: the
// host's P2 led the guest's own carry by 3.3 s and 1.2 s, and 500 ms dropped those, then took them up again).
constexpr uint32_t kCarryPressGraceMs = 3500;
inline uint32_t CarryEndAfterMs(bool mirrorBegan, bool partnerShowedIt)
{
    return mirrorBegan || partnerShowedIt ? kCarryEndMs : kCarryPressGraceMs;
}
// P2's carry ends here when its world stops playing (a scene or a load: the scene places the survivor itself) or the
// partner's state is 2 s old or from another area (nothing then says he still carries), except while a door pass to
// the partner is pending or under way here (his exit from our area not followed yet, our area request before its
// unload): he went through a door carrying it and loads (he sends no state meanwhile), and the door pass that follows
// him takes along only a survivor P2 still holds (the escort snapshot; a follow can wait for a menu).
constexpr uint32_t kCarryStaleMs = 2000;
inline bool CarryLapses(bool inPlay, uint32_t partnerStateAgeMs, bool partnerHere, bool doorPassPending = false)
{
    return !inPlay || (!doorPassPending && (!partnerHere || partnerStateAgeMs >= kCarryStaleMs));
}
// A hold that keeps a hit's reaction off a Frank (the mod's replayed holds: the hold decides): mode 3 but not a carry.
// A hit on a carrying Frank is his game's own to play (the mode-3 check 0x1401E9500 takes it and ends the carry, as the
// partner's P2 does in the other game).
inline bool HoldBlocksHit(uint32_t rno) { return static_cast<uint8_t>(rno) == 3 && !CarryKindOfRno(rno); }
// A hold that places the Frank itself (a zombie's grab, a replayed psychopath hold), so P2 takes no pose from the
// partner's states meanwhile: the same holds. A carry's Frank walks by his own stick and is placed like any walker.
inline bool PinnedByHold(uint32_t rno) { return static_cast<uint8_t>(rno) == 3 && !CarryKindOfRno(rno); }
// P2 plays the pick-up only while the partner's Frank plays his (phase 0's motion: 0xCD on the back, 0x98 to the
// shoulder); later, or after a door pass (the game's own re-carry starts at phase 1), the survivor goes straight on
// (+0xD0, as action 7 sets it).
constexpr uint16_t kPickUpMotionBack = 0xCD, kPickUpMotionShoulder = 0x98;
inline bool CarrySkipsPickUp(uint8_t kind, uint16_t partnerMotion)
{
    return !(kind == kCarryPiggyBack && partnerMotion == kPickUpMotionBack) &&
           !(kind == kCarryShoulder && partnerMotion == kPickUpMotionShoulder);
}
// P2 puts the survivor down with the partner: once his Frank plays the put-down (phase 5's motion: 0xCE from the back,
// 0x99 from the shoulder) while P2's group of that kind runs (state 1) in phase 1-4, P2's goes to phase 5 as the
// group's update does on event 7 (both units play their put-down; the group ends itself at its end).
constexpr uint16_t kPutDownMotionBack = 0xCE, kPutDownMotionShoulder = 0x99;
constexpr uint8_t  kCarryPhasePutDown = 5;
inline bool IsPutDownMotion(uint8_t kind, uint16_t motion)
{
    return (kind == kCarryPiggyBack && motion == kPutDownMotionBack) ||
           (kind == kCarryShoulder && motion == kPutDownMotionShoulder);
}
inline bool MirrorPutDown(uint8_t partnerKind, uint16_t partnerMotion, uint8_t p2CarryKind, uint8_t groupState,
                          uint8_t groupPhase)
{
    return IsPutDownMotion(partnerKind, partnerMotion) && partnerKind == p2CarryKind && groupState == 1 &&
           groupPhase >= 1 && groupPhase < kCarryPhasePutDown;
}
// The carry a survivor offers a Frank: his talk target's kind (player +0x1898, written by his own selector 0x1401F49B0)
// 4 is a back (hold 8), 5 a shoulder (hold 9), as the interact handler starts them (0x1401EBFF7 / 0x1401EBFE7).
inline uint8_t CarryKindOfOffer(int32_t offerKind)
{
    return offerKind == 4 ? kCarryPiggyBack : offerKind == 5 ? kCarryShoulder : 0;
}
// Guest: P2's own replayed INTERACT never begins a carry; the mirror begins it at once from the host's state (it names
// our copy), so P2 carries with the host's Frank, not before him (11-22 guest 12:59:42.623: P2's own press began it
// 0.74 s early). The offer the interact handler 0x1401EBC20 acts on is the one P2's draw left (the selector 0x1401F49B0
// runs from the player draw 0x140134030, vtbl+0x40, after the update), so the offer before P2's update is the one its
// press would take: a carry offer (a kind 4 / 5 with a target, +0x1890) hides INTERACT from P2. Not while P2 carries
// (mode 3): the press then is no begin. Only for an offered survivor the mirror can begin with, our copy bound to a
// host unit: one not bound yet (just after a door pass or a load) is never named to us, so P2's own press is the only
// begin there is, as before.
// The host's P2 keeps its own (MirrorCarry waits for it first).
inline bool HideP2CarryPress(bool host, uint8_t p2Mode, int32_t p2OfferKind, bool p2OfferTarget, bool p2OfferBound)
{
    return !host && p2Mode != 3 && p2OfferTarget && p2OfferBound && CarryKindOfOffer(p2OfferKind) != 0;
}
// A survivor record (sNpcManager, +0x44) that may be carried: not joined yet (-1 no record, 0, 1) or following (2, and
// 8 as the door pass also takes it: 0x14008F290 "+0x44 2 or 8"); never rescued (3, 4) or held by the story (7, 9, 11, 12).
inline bool CarryableSurvivorState(int state) { return state <= 2 || state == 8; }
// Protocol 61: why P2 does not take up the survivor the partner's state names (PlayerState.carryId, the host's unit
// id: on the host our unit, on the guest our copy bound to it, whose record state the guest passes as -1, the host's
// game having judged it); null = it takes it. Within 6 m of P2 (it was beside the partner's Frank when his game took it
// up; farther would pull the survivor across the area onto P2's back).
constexpr float kCarryNamedReachCm = 600.0f;
inline const char* NamedCarryRefusal(bool found, bool inGroup, int32_t vital, int survivorState, float distCm)
{
    if (!found) return "no survivor here has that id";
    if (inGroup) return "it is in another hold group here (our Frank's, or a scene's)";
    if (vital <= 0) return "it is dead here";
    if (!CarryableSurvivorState(survivorState)) return "it is rescued or held by the story here";
    if (distCm > kCarryNamedReachCm) return "it is over 6 m from P2 here";
    return nullptr;
}
// P2 lets go of its carry for the one the partner's state names only when that one was found here and is another:
// an id that does not resolve (freed for a pass, not bound yet, a new generation) says nothing about P2's.
inline bool DropForNamedCarry(bool p2Carries, bool namedFound, bool namedIsP2s)
{
    return p2Carries && namedFound && !namedIsP2s;
}
// Host, when the partner's state names no survivor (his game has no id for it yet: a copy not bound): only the one the
// game offers P2 for that carry (P2's own selector), never one in a group, dead, rescued or story-held, or beyond
// kCarryReachCm.
inline bool HostCarryCandidate(bool offeredForThisKind, bool inGroup, int32_t vital, int survivorState, float distCm)
{
    return offeredForThisKind && !inGroup && vital > 0 && CarryableSurvivorState(survivorState) &&
           distCm <= kCarryReachCm;
}
// Guest: our Frank's carry of a copy the host's game never took up (its state of the survivor shows no carry of that
// kind: the host refused it, dead / story-held / held by the host's Frank / out of reach, or its P2 is not there) ends
// after kCarryUnmatchedMs of GuestCarryClockRuns (which waits for the host's P2 to come back after an area change),
// instead of our Frank carrying a copy its survivor is not on.
constexpr uint32_t kCarryUnmatchedMs = 5000;
inline bool GuestCarryUnmatched(uint32_t ourCarryMs, uint32_t hostNotCarriedMs)
{
    return ourCarryMs >= kCarryUnmatchedMs && hostNotCarriedMs >= kCarryUnmatchedMs;
}
// Guest: whether that clock runs this frame (it stands still otherwise: both ages are held at 0). It runs while the
// host plays on, loaded, in another area with no door pass between us under way (nobody there takes the survivor up:
// the bound applies), and while the host is here, loaded, with its unit snapshots flowing, once its P2 has had time to
// come back (kCarryHostSettleMs: P2's respawn after the host's Frank, two retries, the mirror's begin wait). It
// stands still out of play, while the host is silent or loading (a slow load must not cut the carry), while a door
// pass is pending (our exit waits for the host's follow, or the host's exit for ours), and while the host is here
// but its units do not flow (unless that lasts kCarryHostNoUnitsMs: it then has no unit to show).
constexpr uint32_t kCarryHostFreshMs = 1000;    // the host's state and its unit snapshots at most this old
constexpr uint32_t kCarryHostSettleMs = 3000;
static_assert(kCarryHostSettleMs >= kRespawnMs + 2 * kRespawnAgainMs + kCarryBeginMs, "P2's return after a load");
constexpr uint32_t kCarryHostNoUnitsMs = 10000;
inline bool GuestCarryClockRuns(bool inPlay, bool doorPassPending, uint32_t hostStateAgeMs, bool hostLoaded,
                                bool hostHere, uint32_t hostHereMs, uint32_t hostUnitsAgeMs)
{
    if (!inPlay || doorPassPending || hostStateAgeMs >= kCarryHostFreshMs || !hostLoaded) return false;
    if (!hostHere) return true;
    if (hostHereMs < kCarryHostSettleMs) return false;
    return hostUnitsAgeMs < kCarryHostFreshMs || hostHereMs >= kCarryHostNoUnitsMs;
}
// Guest, the unit drive's writes into a survivor copy: none but its vital while a carry group here holds it (the group
// places and poses it); its pose and vital only while the host's state of it is a carry (mode 3, kind 8/9) and no
// group here holds it (its handler 0x1402F9CE0 would find no group, let go and walk, and the next frame's rno would put
// it in mode 3 again: the 11-19 "walking inside the carrier"); otherwise all of it (pose, vital, rno, motion).
enum class CopyDrive : uint8_t { All, PoseOnly, VitalOnly };
inline CopyDrive DriveCarriedCopy(bool inCarryGroupHere, uint32_t hostRno)
{
    if (inCarryGroupHere) return CopyDrive::VitalOnly;
    return CarryKindOfRno(hostRno) ? CopyDrive::PoseOnly : CopyDrive::All;
}

// --- a survivor's catch of a Frank (hold kind 0x13 NpcCatchPl), as the guest shows the host's ---
// The survivor scripts' CatchPlayer action (run 0x14029C880, init 0x14029C960: registered once for every uNpc class)
// begins the hold with mpPlayer as unit A and the survivor as unit B (0x14029C936). The group's update 0x1402F8BD0
// sets both to rno mode 3 action 0x13 and pins the Frank where he stood (+0xE0); the survivor's hold callback
// 0x1402F8720 puts her at his position, turned to him. Phase 0: he plays 0x22B, she loops 0x111 (the cling) while her
// script's line runs (0x1402AE320) or until he shakes her off (player +0x1427, only when her action record's +0xB0
// is 1); phase 1: he plays 0x202, she plays 0x112 once (SetMotion flag 4), and its end ends the hold.
// The guest never has that group: no hold is begun on P2 there, and the action record her handlers read unchecked
// (npc +0x15D8: 0x1402F8932, 0x1402F8A70, 0x1402F8B1C) is written only by the action's init, which the copy's script
// has not run. Her copy runs its own brain, and the host's rno written into it each frame sent her mode-3 handler
// 0x1402F89E0 down its no-group exit: mode 0 again and the brain reset 0x14011C8AB, every frame (the carry's fault,
// DriveCarriedCopy). So while the host's state of a survivor copy is that hold and no group here holds it, the copy
// is Posed: placed, its vital, the host's layer-0 motion and frame, but its own rno; and its layer 0 goes back to the
// host's motion before it is drawn whenever its own update changed it (CopyMotionBack). P2 beside it follows the
// partner's held motions (FollowHeldKind).
constexpr uint8_t  kCatchHoldKind = 0x13;
constexpr uint16_t kCatchClingMotion = 0x111, kCatchLetGoMotion = 0x112;
inline bool CatchRno(uint32_t rno)
{
    return static_cast<uint8_t>(rno) == 3 && static_cast<uint8_t>(rno >> 8) == kCatchHoldKind;
}
enum class CaughtDrive : uint8_t { All, Posed };
inline CaughtDrive DriveCatchingCopy(bool survivor, bool inGroupHere, uint32_t hostRno)
{
    return survivor && !inGroupHere && CatchRno(hostRno) ? CaughtDrive::Posed : CaughtDrive::All;
}
// SetMotion's flags for her motion, as her handler passes them: the let-go holds its last pose (4), the cling loops.
inline int CatchMotionFlags(uint16_t motion) { return motion == kCatchLetGoMotion ? 4 : 0; }

// --- a zombie's hold on a survivor (kind 0x1A NpcZombie: the zombie eating her), as the guest shows the host's ---
// A zombie's action 1/5 (0x140280800) begins it with itself as unit A and its survivor target (+0x1668) as unit B; the
// group's update 0x1402F9580 sets both to rno mode 3 action 0x1A. Her handler (0x1411B3700[0x1A] = 0x1402F9410) plays
// 0x581 (+0x1218 == 1) or 0x201 with SetMotion flag 4 (held at its last pose) and her cries; with no group it takes its
// exit: mode 0, +0x11EC 3.0, and 0x14011C7E0 resets her brain. The guest never has that group: HoldBegin 0x140067A10
// refuses a unit with vital below 1, and a zombie copy's survivor target is written only by its behaviour (0x1402854A1
// to 0x140285FFB, run from Think, which copies skip). So the host's rno 3/0x1A written into her copy each frame sent her
// down that exit every frame. Report 1 of 12-01 (a dead survivor twitching upright under a zombie; 93 to 119 cm of the
// copies' own movement put back each 5 s window) is taken to be that (a guess: the host's rno of the corpse, and what
// her mode-0 update then did to her pose, are not logged; the development build's survivor research lines show both).
// Dead there (hostVital <= 0), she is posed as the catch's survivor is: placed, the host's layer-0 motion and frame,
// her own rno. Alive there she is driven as before (a living survivor's sync is unchanged).
constexpr uint8_t kEatenHoldKind = 0x1A;
inline bool EatenRno(uint32_t rno)
{
    return static_cast<uint8_t>(rno) == 3 && static_cast<uint8_t>(rno >> 8) == kEatenHoldKind;
}
inline CaughtDrive DriveHeldCopy(bool survivor, bool inGroupHere, uint32_t hostRno, int32_t hostVital)
{
    if (DriveCatchingCopy(survivor, inGroupHere, hostRno) == CaughtDrive::Posed) return CaughtDrive::Posed;
    return survivor && !inGroupHere && EatenRno(hostRno) && hostVital <= 0 ? CaughtDrive::Posed : CaughtDrive::All;
}
// The SetMotion flags a posed survivor's motion is given, as her handler passes them: the eaten motions hold (4).
inline int PosedMotionFlags(uint32_t hostRno, uint16_t motion) { return EatenRno(hostRno) ? 4 : CatchMotionFlags(motion); }
// A posed copy's layer 0 is put back when its own update left another motion on it (0xFFFF: the host shows none).
inline bool CopyMotionBack(bool posed, uint16_t copyMotion, uint16_t hostMotion)
{
    return posed && hostMotion != 0xFFFF && copyMotion != hostMotion;
}
// A posed copy's frame follows the host's closely: its own update may not advance the motion it was given (a put-back
// after its update restarts the step), so it is set to the host's frame beyond kPosedFrameSlack, not the 8 frames a
// copy that plays its motion itself is given.
constexpr float kPosedFrameSlack = 2.0f;
inline bool PosedFrameSet(float frame, float want) { return fabsf(frame - want) > kPosedFrameSlack; }
// The host's frame for a posed copy: never past the last pose of a motion that stops there (flag 4: DeathLastFrame).
inline float PosedFrame(float want, float end, bool stopsAtEnd)
{
    const float last = DeathLastFrame(end);
    return stopsAtEnd && want > last ? last : want;
}
// The frame a put-back after the copy's update gives it: the one DriveUnits left, advanced as the update's own motion
// step would have (speed x 30 x the frame's time, 0x1406B19F0), a loop coming round at its end.
inline float PosedFrameAfterStep(float frame, float speed, float step30, float end, bool stopsAtEnd)
{
    float f = frame + speed * step30;
    if (!stopsAtEnd && end > 1.0f && f >= end) f -= end;
    return PosedFrame(f, end, stopsAtEnd);
}

// --- P2 follows the partner's pose (drcoop.cpp FollowFrame, FollowPark, FollowPose; animation pass step 3) ---
// P2 runs its own update on the partner's replayed presses, and that can not play a state of his that P2 has no way
// into here: on the guest no grab is ever begun on P2 and no hit reaction on it was seen (through the host's grabs P2
// stood in mode 0, ran, jumped and aimed: 11-21 23:41:55; a zombie copy's hit could still land on P2 there, and P2's
// own reaction then wins), and in either game P2 skips by design the actions that would
// change its hand or our camera, where it stood idle under his forced motion layers (11-22: the 120 cm hand lines with
// P2 at 00010000 while he threw). Then P2 FOLLOWS him: none of his input is replayed (buttons hidden, sticks zeroed), P2
// is parked in mode 0 action 0, whose handler waits (as in a seat), and its layers 0-2 take his with their frames.
//   React:   he is in a hit reaction, knockdown or stagger (mode 2), or a death action while his flags show neither
//            downed nor dead (with them SyncPuppetDown lays P2 down itself; without them P2 stood up after 1.5 s and fell
//            again every 2.2 s for two minutes: host 13:31:58-13:33:58, his rno 2.25 after the tank fight's game over).
//   Held:    a zombie holds him (mode 3, kind 3 MobZombie), a survivor catches him (0x13 NpcCatchPl) or a psychopath
//            holds him (kPsychoHoldKinds: on the guest no hold is begun on P2, so through Brock's Sleeper on the host's
//            Frank P2 ran and jumped beside Brock's copy, 11-23 22:35:27). Not his own moves, carries, rides, the fence
//            or the pull-up (P2 runs those itself). On the host a psychopath's hold is never followed: its hold on P2
//            is native (P2 in mode 3: barred below), and the guest's Frank shows that kind only as the replay of it,
//            whose tail after the host's let-go would pose the freed P2 back into the hold (FollowIn::host).
//   Skipped: an action P2 never runs: the gates (P2GateHook) but 37 (machines, vehicles: the seat), the pickup 12,
//            the put-down 13 (ITEM_DROP never replays: P2 stood in its idle while he crouched, its layer 0 took his 0x404
//            only ~240 ms on, about 40 ms before P2 let go of its copy, so the copy fell from a standing hand 50-90 cm from
//            where his lay: test 25, 11-26 07:32:30.296 / .534 / .584 on the guest), the clothes pose 25 and the button
//            press 36 (0x1401EFEE0, the automatic doors' and elevators' press
//            0x1401ECC30: AutoDoorFrame presses the partner's door here itself; P2 walked on through his ~0.7 s press,
//            guest 12:38:12.5, 12:53:07.9).
// Never while P2 is in a reaction or hold of its own (mode 2 or 3: the host's own grabs, hits and holds on P2, which
// stay native), while his state says downed, dead, restrained or in a scene, or while P2 is driven otherwise (its seat
// or his ride, the mower / cart push, the radio hold, the camera pose). A reaction or a hold must show for `debounceMs`
// where P2 has its own (the host: P2's reaction ends at his newest state, a render delay before the shown one ends; 0 on
// the guest, where none was seen); a skipped action follows at once. It ends at once when the shown state is one P2
// runs, or any of the above. A frame with no sample of his to show (a layer-0 motion 0xFFFF, a failed placement) is no
// such end: for up to kFollowGapGraceMs the follow, or a debounce wait, holds over it (11-22 review: on the guest a
// one-frame gap ended the follow, P2's idle restarted from step 0 and the next frame parked it again, a visible pop).
struct GatedAction {
    uint8_t mode, action;
};
// The actions P2GateHook ends at once on P2, in its table's order (drcoop.cpp kP2Gates: a static_assert keeps them one
// list): mode 0 (table 0x1411DAD70) 14, 21, 30, 31, 37, 20, 42; mode 1 (weapon table 0x1411D7860) 5, 17, 32, 45, 28.
constexpr GatedAction kP2GatedActions[] = {{0, 14}, {0, 21}, {0, 30}, {0, 31}, {0, 37}, {0, 20},
                                           {0, 42}, {1, 5},  {1, 17}, {1, 32}, {1, 45}, {1, 28}};
inline bool P2Gated(uint8_t mode, uint8_t action)
{
    for (const GatedAction& g : kP2GatedActions)
        if (g.mode == mode && g.action == action) return true;
    return false;
}
constexpr uint8_t kPickupActionIdx = 12, kClothesPoseIdx = 25, kButtonPressIdx = 36, kMachineActionIdx = 37;
inline bool FollowSkips(uint8_t mode, uint8_t action)
{
    if (mode == 0 && action == kMachineActionIdx) return false;
    if (mode == 0 && (action == kPickupActionIdx || action == kDropAction || action == kClothesPoseIdx ||
                      action == kButtonPressIdx))
        return true;
    return P2Gated(mode, action);
}
// The psychopaths' holds on a Frank (enemies.md 2.4): Larry's meat hook 0xB, Jo's 0xC / 0xD, Cliff's 0x11, Brock's
// 0x15, Cletus's 0x16, the cultists' 0x18 (bomber) and 0x1B (carrying him off). One list for both directions: the host
// replays these on the guest's Frank (drcoop.cpp HostGrabFrame), and P2 follows a Frank held in one (FollowHeldKind).
// Their Frank-side handlers (table 0x1411D8E10) set his motions only from banks 1, 2, 4 and 6 (Larry 0x637-0x63C,
// Jo 0x472-0x480 and 0x2F3-0x655, Cliff 0x242 / 0x243 / 0x691, Brock 0x600-0x604, Cletus 0x282 / 0x285, the cultists
// 0x201 / 0x232 / 0x62F / 0x61E), and every uPlayer's setup 0x1401334B0 loads banks 0-4 and 6: P2 can take them.
// Not here: 0x17 (uEm10 holds a survivor, no Frank-side handler), 0x6 (his own zombie climb, P2 runs it), 0x12 / 0x1A.
constexpr uint8_t kPsychoHoldKinds[] = {0xB, 0xC, 0xD, 0x11, 0x15, 0x16, 0x18, 0x1B};
inline bool PsychoHoldKind(int kind)
{
    for (uint8_t k : kPsychoHoldKinds)
        if (k == kind) return true;
    return false;
}
// Whether the guest may start a psychopath's hold the host names: the group's code writes fields of the holder's own class
// and of a Frank with no check, so a hold runs only with the class and the unit order of the game's own starts of it
// (HoldBegin's sites: 0xB 0x140246874, 0xD 0x1402535F8, 0x11 0x140235B1D, 0x15 0x14021C752 / 0x14021C8E9,
// 0x16 0x14025FBEC, 0x18 0x1402219C7, 0x1B 0x140222AF8). 0xC never: Jo's start of it (0x1402533B4) holds her captive.
struct PsychoHoldStart {
    uint8_t     kind;
    const char* holder;
    bool        frankFirst;
};
constexpr PsychoHoldStart kPsychoHoldStarts[] = {{0xB, "uEm49", false}, {0xD, "uEm4b", true},  {0x11, "uEm46", false},
                                                 {0x15, "uEm41", true}, {0x16, "uEm4f", true}, {0x18, "uEm43", true},
                                                 {0x1B, "uEm43", true}};
inline bool PsychoHoldStarts(int kind, const char* holder, bool frankFirst)
{
    for (const PsychoHoldStart& s : kPsychoHoldStarts)
        if (s.kind == kind) return holder && strcmp(s.holder, holder) == 0 && s.frankFirst == frankFirst;
    return false;
}
// Held: a zombie (3 MobZombie), a survivor's catch (0x13 NpcCatchPl) or a psychopath's hold (P2, parked, takes his held
// motions where he is: the holder's copy plays its side of the hold from the host's snapshot).
inline bool FollowHeldKind(uint8_t kind) { return kind == 0x03 || kind == 0x13 || PsychoHoldKind(kind); }
constexpr bool FollowDeathAction(uint8_t action) { return action == 0x15 || action == 0x16 || action == 0x19; }  // (kDeathActions)

// --- a zombie hold's escape, played in both games (item 45; protocol 78 Grab state 3, drcoop.cpp HostEscapeTake) ---
// The mob hold (cHoldGroupMobZombie, update 0x1402F66A0) escapes in one of two ways. In its hug phases (1, 2 and 12)
// the Frank side (0x1402F4B9E) asks 0x1402F64F0 at an animation step: from behind once the struggle passed (outcome
// +0x170 = 1: 0x1402F7F20 sets kind 7, or 8 with the grab meter empty), from the front by a skill (player +0x14A0 bits
// 2 / 4 / 3 with 3 stick turns: kinds 0, 2, 3 / 4) or once the struggle passed (0x1402F7F70: 1 with the meter over
// 1500, 5 at 1-1500, 6 empty). A yes writes the kind to +0x168 and raises event 4 (+0x38), and the update starts the escape
// phase: kind 2 -> 9, 6 / 8 -> 8, else 7 (0x1402F69BE). In the bite phases (4, 5: the meter was empty) a passed
// stage raises event 8 (0x1402F4F16) and phase 0xA follows (0x1402F6CFA). The zombie side (0x1402F5790) picks its
// reaction by the phase and, in 7 / 8, by +0x168 (table 0x1402F6384), and leaves the group at its end; event 0x17 ends
// the group. The host's own group never escapes (its struggle timer is held and P2 has no stick), so until 0.13 the
// guest's escape reached it only as "broke free", after the guest's animation, and its zombie was just released where
// it stood (test 46: 11 cm from P2 for 3 s). Now the guest sends the escape it entered and the host's update starts
// it in the route its own group is in (EscapeEvent). The escape as sent (`state` +0x10 / `phase` +0x11 of the guest's
// group, `kind` +0x168): the kind in 7-9, kEscapeBites in 0xA, else -1 (none yet).
constexpr int kEscapeBites = 9;  // (net::kGrabEscapeBites)
inline int EscapeEntered(uint8_t state, uint8_t phase, int32_t kind)
{
    if (state != 1) return -1;
    if (phase >= 7 && phase <= 9) return kind >= 0 && kind <= 8 ? kind : -1;
    return phase == 0xA ? kEscapeBites : -1;
}
// The event that starts escape `escape` in the host's group in its state / phase now, in whichever route that group is
// in (review-v013e finding 1): 4 in a hug phase (1, 2, 12: 0x1402F6953, 0x1402F6A9E), 8 in a bite phase (4, 5:
// 0x1402F6BC2, 0x1402F6C32), else 0 (not in this phase). The two games' routes can differ: the hug turns to the bites
// when the held Frank's grab meter (+0x2384, refilled by 1 a frame) is empty, and the host refills P2's at its own
// frame rate, so a later grab can be the bites in the guest's game and the hug in the host's (or the reverse).
inline int EscapeEvent(int escape, uint8_t state, uint8_t phase)
{
    if (state != 1 || escape < 0 || escape > kEscapeBites) return 0;
    if (phase == 1 || phase == 2 || phase == 12) return 4;
    return phase == 4 || phase == 5 ? 8 : 0;
}
// The hug's kind (+0x168) that event 4 takes for escape `escape`: the guest's own kind, or for the guest's bite stage
// the passed struggle with an empty meter (as the bites follow an empty meter): 8 from behind (0x1402F7F20), 6 from the
// front (0x1402F7F70). Either runs escape phase 8 (0x1402F69D5).
inline int EscapeHugKind(int escape, bool behind)
{
    if (escape == kEscapeBites) return behind ? 8 : 6;
    return escape;
}
// The writes that start escape `escape` in the host's mob hold group `g` (the Frank side's, 0x1402F64F0 / 0x1402F4F16):
// in a hug phase the kind (+0x168) and event 4, in a bite phase the passed stage (+0x170 = 1) and event 8. The branch
// (+0x160, nonzero from behind) picks the hug kind for a bite-stage escape. Returns the event, 0 (nothing written) when
// the group is in no phase that takes one.
constexpr size_t kGroupState = 0x10, kGroupPhase = 0x11, kGroupEvent = 0x38, kGroupBehind = 0x160, kGroupKind = 0x168,
                 kGroupOutcome = 0x170;
inline int EscapeStart(uint8_t* g, int escape)
{
    const int ev = EscapeEvent(escape, g[kGroupState], g[kGroupPhase]);
    if (ev == 4)
        *reinterpret_cast<int32_t*>(g + kGroupKind) =
            EscapeHugKind(escape, *reinterpret_cast<const int32_t*>(g + kGroupBehind) != 0);
    else if (ev == 8)
        *reinterpret_cast<int32_t*>(g + kGroupOutcome) = 1;
    if (ev) *reinterpret_cast<int32_t*>(g + kGroupEvent) = ev;
    return ev;
}
// The phase that escape runs in.
inline uint8_t EscapePhase(int escape)
{
    if (escape == kEscapeBites) return 0xA;
    return escape == 2 ? 9 : escape == 6 || escape == 8 ? 8 : 7;
}
// Escape kinds a branch has (0x1402F6517: from behind only 0x1402F7F20's 7 / 8; from the front 0-6); the bite stage
// either.
inline bool EscapeFitsBranch(int escape, bool behind)
{
    if (escape == kEscapeBites) return true;
    return behind ? escape == 7 || escape == 8 : escape >= 0 && escape <= 6;
}
// Host: the guest's escape is played on the hold on P2 only when that hold is the replayed zombie's (`replayed`, kind 3
// and not a psychopath's), of the zombie the guest names, still answered (not timed out), with P2 the held unit (A),
// and the kind fits the host's branch. Else nothing changes: the "broke free" that follows lets go as before.
enum class EscapeRefusal : uint8_t { None, NotReplayed, OtherZombie, TimedOut, NotHeld, Branch };
inline EscapeRefusal EscapeRefused(bool replayed, bool sameZombie, bool timedOut, bool p2Held, int escape, bool behind)
{
    if (!replayed) return EscapeRefusal::NotReplayed;
    if (!sameZombie) return EscapeRefusal::OtherZombie;
    if (timedOut) return EscapeRefusal::TimedOut;
    if (!p2Held) return EscapeRefusal::NotHeld;
    return EscapeFitsBranch(escape, behind) ? EscapeRefusal::None : EscapeRefusal::Branch;
}
// The grab meter (player +0x2384) the escape took from the Frank in the guest's game, taken from P2 too (AddGrabMeter
// 0x1401F4680), so the next hold takes the same branch in both games (+0x178: meter empty): -300 for a skill
// (0x1402F6559), -(1 + joined zombies +0xF8) * 300 for a passed struggle (0x1402F7F20, 0x1402F7F70), none for the bites.
// The join count is the group's own, read raw: the game keeps it at most 3 (three join slots +0xD0, 0x1402F7270), so it
// is taken as 0-3 (review-v013e finding 6).
constexpr int32_t kHoldJoinMax = 3;
inline int EscapeMeterCost(int escape, int32_t joined)
{
    joined = joined < 0 ? 0 : joined > kHoldJoinMax ? kHoldJoinMax : joined;
    if (escape == 0 || escape == 2 || escape == 3 || escape == 4) return -300;
    if (escape == 1 || (escape >= 5 && escape <= 8)) return (-1 - joined) * 300;
    return 0;
}
// A wanted escape the host's group has not taken in this long (not in a phase that takes it) is dropped; the
// guest's "broke free" then lets go as before.
constexpr uint32_t kEscapeWaitMs = 1500;
// Host, on the guest's "broke free": let P2 go now, unless P2's escape runs here (the group ends itself on event 0x17,
// as the guest's did); then only once it has run kEscapeEndMs past that word.
constexpr uint32_t kEscapeEndMs = 3000;
inline bool BreakFreeReleases(bool escapeRunning, uint32_t sinceBreakFree)
{
    return !escapeRunning || sinceBreakFree >= kEscapeEndMs;
}

// The edge id a start of his took a press of, which P2 can not have had if it was pressed while P2 followed him (the
// edge is kept until let go): JUMP (9) for the jumps 0.16 / 0.17, ATTACK (0xA) for the mode-1 swings (class kStSwing
// but 1.0, the item's ready pose, entered without a press). 0: none (the stance 38 rides AIM, held; the spit, throws
// and the other item uses are not P2's to take over).
constexpr uint64_t kJumpEdge = 1ull << 9, kAttackEdge = 1ull << 0xA;
inline uint64_t PressStartEdge(uint8_t mode, uint8_t action)
{
    if (mode == 0 && (action == 16 || action == 17)) return kJumpEdge;
    if (mode == 1 && action != 0 && StartClassOf(1, action) == kStSwing) return kAttackEdge;
    return 0;
}
// A start of his that took a press of his (step 6b's gate, from the ring's cause): a press-start edge (PressStartEdge),
// or a stance, throw, spit, hand change or other mode-1 item use. Not the falls, reactions, holds or hard landings.
inline bool StartPressed(uint8_t mode, uint8_t action)
{
    if (PressStartEdge(mode, action)) return true;
    switch (StartClassOf(mode, action)) {
    case kStStance: case kStThrow: case kStSpit: case kStItem: case kStOther1: return true;
    default: return false;
    }
}

// A Frank's airborne actions: mode 0 9, 16, 17, 0x1B (falls and jumps), mode 1 2, 31, 40, 42, 43 (the attacks in the
// air: the pre-handlers 0x1401D9540 / 0x1401D9570 of 2 / 42 and the step handlers of 31 / 40 / 43, 0x1401DCEAE,
// 0x1401DD54C, 0x1401DF468, land them on the ground state); the landings 6, 10, 11; the falls.
inline bool AirborneAction(uint8_t mode, uint8_t action)
{
    if (mode == 0) return action == 9 || action == 16 || action == 17 || action == 0x1B;
    if (mode == 1) return action == 2 || action == 31 || action == 40 || action == 42 || action == 43;
    return false;
}
inline bool LandingAction(uint8_t mode, uint8_t action) { return mode == 0 && (action == 6 || action == 10 || action == 11); }
inline bool FallAction(uint8_t mode, uint8_t action) { return mode == 0 && (action == 9 || action == 0x1B); }

// Chain (step 4): a follow of his reaction or a hold on him would end into a start of his that took a press P2 was kept
// from (the edge still held, rules::PressStartEdge): a jump or a swing straight out of a knockdown. P2 can not start it
// (11-22 guest 12:58:55.6-12:59:09.8: P2 restarted its stand, the pose lifted it into the air, it fell; 5 jumps and 4
// jump attacks missing), so it follows on through it, posed with his motions, while his state stays airborne or in a
// mode-1 action (a jump attack, a combo), until it is a locomotion, an idle, a landing, the ready pose 1.0, the aim
// stance 1.38 (AIM held: P2 aims itself, the shots' tickets fire from there) or the spit 1.30. Not out of a skipped
// action (a throw's spit and stance are P2's own). Every bar of FollowBarred ends it.
inline bool FollowChainGoesOn(uint8_t mode, uint8_t action)
{
    return AirborneAction(mode, action) || (mode == 1 && action != 0 && action != 38 && action != 30);
}

// Ring (step 6b): a start of his that P2's own update did not make, told by his start ring (RingStep), while the sample
// P2 is shown at still shows that action; after it, a chain as for the press-starts.
enum class Follow : uint8_t { None, React, Held, Skipped, Chain, Ring };
constexpr int      kFollowReasons = 5;  // (React, Held, Skipped, Chain, Ring: index = reason - 1)
constexpr uint32_t kFollowHostDebounceMs = 250, kFollowGapGraceMs = 100;
// A death action of his is followed only once shown kFollowDeathWaitMs with his flags clear, in both roles: at a revive
// his newest state clears the downed flag a render delay before the sample P2 is shown leaves the death action, and a
// follow then laid the stood-up P2 down again for that long (a pop at each revive).
constexpr uint32_t kFollowDeathWaitMs = 500;
struct FollowIn {
    bool     ok;            // P2 live and fed: linked, his state fresh, P2 placed in the world, no scene here
    bool     shown;         // the render-time sample is valid with a layer-0 motion (mode and action are read only then)
    uint8_t  mode, action;  // he, as P2 is shown him (the render-time sample's rno; mode 3: action = the hold kind)
    bool     down;          // his state: downed, dead, restrained or in a scene
    uint8_t  p2Mode;        // P2's own mode
    // P2 driven otherwise: in its seat in our copy of his vehicle, he rides one (his presses steer it), the mower /
    // cart push, the radio hold, the camera pose (his watch or viewfinder, or P2's pose of it not yet over)
    bool     seat, ride, push, radio, camera;
    uint32_t debounceMs;
    uint64_t swallowed;     // his edge ids kept from P2 since the follow (FollowSwallow::swallowed, last frame's)
    bool     host;          // we host: a psychopath's hold on him is our own hold on P2 replayed in his game (not followed)
    bool     ring;          // a start of his P2 missed is to be followed (RingStep): his (ringMode, ringAction)
    uint8_t  ringMode, ringAction;
};
inline bool FollowDriven(const FollowIn& in) { return in.seat || in.ride || in.push || in.radio || in.camera; }
// What ends a follow at once, a sample or not.
inline bool FollowBarred(const FollowIn& in)
{
    return !in.ok || in.down || FollowDriven(in) || in.p2Mode == 2 || in.p2Mode == 3;
}
inline Follow FollowWant(const FollowIn& in)
{
    if (FollowBarred(in) || !in.shown) return Follow::None;
    if (in.mode == 2) return Follow::React;  // (a death action too: `down` has barred the one his flags show)
    if (in.mode == 3)
        return FollowHeldKind(in.action) && !(in.host && PsychoHoldKind(in.action)) ? Follow::Held : Follow::None;
    if (FollowSkips(in.mode, in.action)) return Follow::Skipped;
    return in.ring && in.mode == in.ringMode && in.action == in.ringAction ? Follow::Ring : Follow::None;
}
// Whether a follow of `was` goes on as a chain where FollowWant wants none (see FollowChainGoesOn). A ring follow goes
// on the same way once his state has left the action it followed.
inline bool FollowChains(Follow was, const FollowIn& in)
{
    if (FollowBarred(in) || !in.shown) return false;
    if (was == Follow::Chain || was == Follow::Ring) return FollowChainGoesOn(in.mode, in.action);
    return (was == Follow::React || was == Follow::Held) && (PressStartEdge(in.mode, in.action) & in.swallowed) != 0;
}
struct FollowState {
    Follow   reason = Follow::None;  // what P2 follows now
    Follow   waitFor = Follow::None; // a reaction or hold shown, its debounce running
    uint32_t sinceMs = 0;            // our clock, when the state P2 follows (or waits on) began showing
    uint32_t sinceT = 0;             // the time of his state it began with (his clock: the start parity's stamp)
    uint32_t shownMs = 0;            // our clock, the last frame with a sample of his while following or waiting
    bool     gapHeld = false;        // this frame was held over a gap in his samples
};
// The "P2 follow" line keeps its labels as before step 6b (his reactions, holds, actions P2 skips, his press-starts out
// of them): a ring follow, the chain it goes on into, its begin and that going on are the "start follow" line's. One
// frame of the follow (`was` -> `is`); `fromRing`: the follow under way began as a ring follow (kept across frames).
// `msIndex`: the reason whose time `was`'s frame adds to (-1: none, or the ring's: `ring`), `start` / `chain`: a follow
// begun / a chain gone on into, for that line.
struct FollowLineStep {
    int  msIndex = -1;
    bool ring = false, start = false, chain = false;
};
inline FollowLineStep FollowLineOf(Follow was, Follow is, bool& fromRing)
{
    FollowLineStep o;
    if (was != Follow::None) {
        if (was == Follow::Ring || (was == Follow::Chain && fromRing)) o.ring = true;
        else o.msIndex = static_cast<int>(was) - 1;
    }
    o.start = is != Follow::None && was == Follow::None && is != Follow::Ring;
    o.chain = is == Follow::Chain && was != Follow::Chain && was != Follow::None && was != Follow::Ring;
    if (is == Follow::Ring) fromRing = true;
    else if (is != Follow::Chain) fromRing = false;  // (a chain keeps where it came from: a reaction's frame cleared it)
    return o;
}
// One frame (`now` our clock, `t` the time of his state P2 is shown at): what P2 follows now.
inline Follow FollowStep(FollowState& s, const FollowIn& in, uint32_t now, uint32_t t)
{
    s.gapHeld = false;
    if (!in.shown && !FollowBarred(in) && (s.reason != Follow::None || s.waitFor != Follow::None) &&
        now - s.shownMs <= kFollowGapGraceMs) {
        s.gapHeld = true;
        return s.reason;  // (a wait runs on: its time still counts from when his state began showing)
    }
    Follow want = FollowWant(in);
    if (want == Follow::None && FollowChains(s.reason, in)) want = Follow::Chain;
    if (want == Follow::None) {
        s = FollowState();
        return Follow::None;
    }
    s.shownMs = now;
    if (s.reason == Follow::None) {
        if (s.waitFor != want) {
            s.waitFor = want;
            s.sinceMs = now;
            s.sinceT = t;
        }
        const uint32_t wait = in.mode == 2 && FollowDeathAction(in.action) && in.debounceMs < kFollowDeathWaitMs
                                  ? kFollowDeathWaitMs
                                  : in.debounceMs;
        // (a skipped action, and a ring follow, which RingStep began kRingWaitMs after his start: at once)
        if (want != Follow::Skipped && want != Follow::Ring && now - s.sinceMs < wait) return Follow::None;
    }
    s.reason = want;
    s.waitFor = Follow::None;
    return want;
}
// The buttons while P2 follows and after: none while it follows; after it, the edge ids still down from then (a press
// starts something: zcheck::kOwnPlayEdge) stay kept from P2 until let go, as his own game saw no new press of them,
// while the level ids (AIM, the moves, the special move) go on, as his game reads them again (AIM held through a
// reaction aims again after it).
constexpr uint64_t kFollowEdgeButtons = (1ull << 6) | (1ull << 7) | (1ull << 9) | (1ull << 0xA) | (1ull << 0xB) |
                                        (1ull << 0xD) | (1ull << 0x12) | (1ull << 0x13) | (1ull << 0x15);
struct FollowSwallow {
    uint64_t swallowed = 0;
};
inline uint64_t FollowSwallowFrame(FollowSwallow& s, uint64_t actions, bool following)
{
    if (following) s.swallowed |= actions & kFollowEdgeButtons;
    s.swallowed &= actions;
    return following ? 0 : actions & ~s.swallowed;
}

// --- his start ring followed (drcoop.cpp RingFrame; animation step 6b) ---
// P2 runs most of his actions itself from his replayed presses, and where P2's own state differs when a press comes its
// game refuses it or takes another action (the real play of 11-23, the guest showing the host's Frank: 24 of his 144
// starts missing, P2 still in its own swing or the ready pose 1.0 at his JUMP or ATTACK, falling or in a hold of its
// own; logs-1123). His start ring tells each start of his (StartIntake), shown by a state or not, so P2 can follow one
// it did not make: kRingWaitMs after his start (render clock) with no start of P2's of its class within the window
// (kStartWindowMs) and P2 not in that action itself, while the sample P2 is shown at still shows the action, P2 is
// parked and posed with his motions (Follow::Ring) and on through what chains on from it (FollowChainGoesOn). Kept to the
// classes P2 runs itself and a pose shows whole (RingFollows: swings, jumps, falls): not the stance and the shots, the
// throws, spit, hand changes and other mode-1 uses (P2's own, or an action P2 skips, already followed). A start whose
// action the sample shows over by then (another action of his, after his start) is skipped and counted, not shown late;
// one P2 cannot follow (FollowBarred, a gun in either hand, a shot of his due) waits until kRingDecideMs and is missing.
// His reactions, holds and hard landings are the follow's own (FollowWant): one P2 did not show is told apart the same
// way at kRingSettleMs (the host's follow waits kFollowHostDebounceMs for them), and one shown while a follow showed that
// very action (a re-pick of his reaction: the follow's pose takes his frames) counts as followed, credited at kRingWaitMs
// so the start serials line's matcher pairs it before it settles. P2's own grounded swing with no swing of his within
// the window around it, once his states up to its window's end are here, is ended early (stood up, as a follow's park
// does) when that is safe (RingIn::canCut: P2 still in it, on the ground, not following or driven, no gun, under
// kRingCutMaxMs into it, no mode-1 action of his under way); otherwise left and counted.
constexpr uint32_t kRingWaitMs = 100, kRingDecideMs = 200, kRingSettleMs = kStartWindowMs + 100, kRingCutMaxMs = 300;
static_assert(kRingWaitMs < kRingDecideMs && kRingDecideMs < kStartWindowMs,
              "a ring follow or credit begins before the start serials matcher settles his start");
inline bool RingFollows(uint8_t cls) { return cls == kStSwing || cls == kStJump || cls == kStFall; }
// Why P2's own swing he did not make was left, not stood up (RingFollow::Counts::leftWhy; measurement only): canCut false
// as P2 follows, is barred from a follow, has a gun in either hand or a shot of his due, or is off the ground; his mode-1
// action under way; within kRingGapMs of a sample gap; P2 no longer in that swing; an airborne swing; over kRingCutMaxMs
// into it; another swing cut this frame. Each condition that failed counts, so one swing can count under several.
enum RingLeftWhy : uint8_t {
    kLeftFollowing, kLeftBarred, kLeftGun, kLeftOffGround, kLeftMode1, kLeftGap, kLeftNotIn, kLeftAirborne, kLeftOld,
    kLeftCutOn, kRingLeftWhy
};
struct RingFollow {
    static constexpr uint32_t kCap = 32;
    struct His {  // his start waiting for its decision
        uint32_t t;
        uint8_t  cls, mode, action;
        bool     seenShown;     // a frame since t showed it (the sample P2 was shown at, from a state after t)
        bool     seenFollowed;  // ... while P2 followed (the follow's pose showed it)
    };
    struct Start {  // a recent start (his, or P2's on the render clock)
        uint32_t t;
        uint8_t  cls, mode, action;
        bool     own;      // P2's: its own update's (not a follow's pose)
        bool     decided;  // P2's own: looked at for the cut
        bool     used;     // P2's: it made a start of his (one each)
    };
    His      his[kCap];
    uint32_t nHis = 0;
    Start    hisRecent[kCap], p2[kCap];
    uint32_t nRecent = 0, nP2 = 0;
    struct Counts {
        uint32_t made[kStClasses], followed[kStClasses], over[kStClasses], missing[kStClasses];
        uint32_t credited;  // of the followed, those a follow already on showed
        uint32_t begun;     // ring follows begun
        uint32_t cut, left; // P2's own swings he did not make: ended early, left
        uint32_t dropped;   // his starts settled early as missing (the list full)
        uint32_t leftWhy[kRingLeftWhy];  // ... of the left, why (RingLeftWhy)
    };
    Counts c = {};
    void Reset()  // (P2 not live: what waits is not counted; the counts stay)
    {
        nHis = nRecent = nP2 = 0;
    }
    Counts Take()
    {
        const Counts k = c;
        c = {};
        return k;
    }
};
inline void RingPush(RingFollow::Start* list, uint32_t& n, const RingFollow::Start& s)
{
    if (n == RingFollow::kCap) {
        for (uint32_t i = 1; i < n; ++i) list[i - 1] = list[i];
        --n;
    }
    list[n++] = s;
}
// A start of his, as the receiver takes it from his ring (compared: P2 live, our area; StartIntake's new entries).
inline void RingHisStart(RingFollow& r, uint32_t t, uint8_t mode, uint8_t action)
{
    const uint8_t cls = StartClassOf(mode, action);
    if (cls >= kStClasses) return;
    RingPush(r.hisRecent, r.nRecent, {t, cls, mode, action, false, false, false});
    if (r.nHis == RingFollow::kCap) {  // (full: the oldest is settled now)
        ++r.c.missing[r.his[0].cls];
        ++r.c.dropped;
        for (uint32_t i = 1; i < r.nHis; ++i) r.his[i - 1] = r.his[i];
        --r.nHis;
    }
    r.his[r.nHis++] = {t, cls, mode, action, false, false};
}
// A start of P2's: its own update's (`own`), or his start posed on P2 by a follow (stamped as the start serials do).
inline void RingP2Start(RingFollow& r, uint32_t t, uint8_t cls, uint8_t mode, uint8_t action, bool own)
{
    if (cls >= kStClasses) return;
    RingPush(r.p2, r.nP2, {t, cls, mode, action, own, false, false});
}
struct RingIn {
    uint32_t rt;             // the render time P2 is shown at (his clock)
    bool     shown;          // the sample P2 is shown at has a state (FollowIn::shown)
    uint32_t shownT;         // ... the time of that state of his
    uint8_t  mode, action;   // ... its (mode, action)
    uint8_t  p2Mode, p2Action;  // P2's own state
    bool     following;      // P2 follows him now (any reason)
    bool     canFollow;      // a ring follow may begin now (not FollowBarred, no gun in either hand, no shot of his due)
    uint32_t hisNewestT;     // his newest state's time: his starts are known up to it
    bool     hisMode1;       // his newest or shown state is a mode-1 action (no cut: his swing may be under way)
    bool     canCut;         // P2 may be stood up now (on the ground, not following or driven, no gun in hand)
    // Our ms since his ring last lost entries, went back, resynced or came late (none: 0xFFFFFFFF): for kRingGapMs after
    // it a swing of his may be missing from our lists, so P2's swing with none of his near is left, not stood up.
    uint32_t sinceGapMs = 0xFFFFFFFFu;
    // What made canCut false, for the left counters only (the cut itself reads canCut): FollowBarred, a gun in either
    // hand or a shot of his due, P2 off the ground.
    bool barred = false, gun = false, offGround = false;
};
constexpr uint32_t kRingGapMs = kStartRingMs + kStartWindowMs;  // (his ring's second and the window: 1.25 s)
struct RingOut {
    bool     follow = false;  // begin a ring follow of his (mode, action)
    uint8_t  mode = 0, action = 0;
    bool     cut = false;     // stand P2 up out of its own swing now
    uint32_t nCredit = 0;     // his starts credited to a follow this frame (the caller pairs them for the matcher)
    struct Credit {
        uint32_t t;
        uint8_t  cls, mode, action;
    } credit[4];
};
inline bool RingNear(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) <= static_cast<int32_t>(kStartWindowMs) &&
                                                      static_cast<int32_t>(b - a) <= static_cast<int32_t>(kStartWindowMs); }
inline bool RingPast(uint32_t rt, uint32_t t, uint32_t ms) { return static_cast<int32_t>(rt - t) >= static_cast<int32_t>(ms); }
inline RingOut RingStep(RingFollow& r, const RingIn& in)
{
    RingOut out;
    for (uint32_t i = 0; i < r.nHis;) {
        RingFollow::His& e = r.his[i];
        const bool reached = RingPast(in.rt, e.t, 0);
        const bool shownNow = in.shown && RingPast(in.shownT, e.t, 0) && in.mode == e.mode && in.action == e.action;
        if (reached && shownNow) {
            e.seenShown = true;
            if (in.following) e.seenFollowed = true;
        }
        bool made = false;  // (a start of P2's of the class within the window, each for one of his; or P2 in it itself)
        for (uint32_t k = 0; k < r.nP2 && !made; ++k)
            if (!r.p2[k].used && r.p2[k].cls == e.cls && RingNear(r.p2[k].t, e.t)) made = r.p2[k].used = true;
        if (!made) made = reached && in.p2Mode == e.mode && in.p2Action == e.action && !in.following;
        enum { Wait, Made, Followed, Over, Missing } fate = Wait;
        if (made) {
            fate = Made;
        } else if (RingPast(in.rt, e.t, kRingWaitMs)) {
            if (e.seenFollowed) {
                fate = Followed;
                ++r.c.credited;
                if (out.nCredit < 4) out.credit[out.nCredit++] = {e.t, e.cls, e.mode, e.action};
            } else if (RingFollows(e.cls)) {
                // (shown while following was credited above: here P2 does not follow)
                if (shownNow && in.canFollow && !out.follow) {
                    fate = Followed;
                    ++r.c.begun;
                    out.follow = true;
                    out.mode = e.mode;
                    out.action = e.action;
                } else if (!shownNow && in.shown && RingPast(in.shownT, e.t, 0)) {
                    fate = Over;  // (the sample, after his start, shows another action: his is over at our render)
                } else if (RingPast(in.rt, e.t, kRingDecideMs)) {
                    fate = e.seenShown ? Missing : Over;
                }
            } else if (RingPast(in.rt, e.t, kRingSettleMs)) {
                fate = e.seenShown ? Missing : Over;
            }
        }
        if (fate == Wait) {
            ++i;
            continue;
        }
        uint32_t* to = fate == Made ? r.c.made : fate == Followed ? r.c.followed : fate == Over ? r.c.over : r.c.missing;
        ++to[e.cls];
        for (uint32_t k = i + 1; k < r.nHis; ++k) r.his[k - 1] = r.his[k];
        --r.nHis;
    }
    // P2's own swings he did not make, once his starts are known past their window.
    for (uint32_t i = 0; i < r.nP2; ++i) {
        RingFollow::Start& s = r.p2[i];
        if (s.decided || !s.own || s.cls != kStSwing || !RingPast(in.hisNewestT, s.t, kStartWindowMs)) continue;
        s.decided = true;
        bool his = false;
        for (uint32_t k = 0; k < r.nRecent && !his; ++k) his = r.hisRecent[k].cls == kStSwing && RingNear(r.hisRecent[k].t, s.t);
        if (his) continue;
        const bool safe = in.canCut && !in.hisMode1 && in.sinceGapMs >= kRingGapMs && !out.cut && in.p2Mode == s.mode &&
                          in.p2Action == s.action &&
                          !AirborneAction(s.mode, s.action) && !RingPast(in.rt, s.t, kRingCutMaxMs + 1);
        if (safe) {
            out.cut = true;
            ++r.c.cut;
        } else {
            ++r.c.left;
            uint32_t* why = r.c.leftWhy;
            if (!in.canCut) {
                why[kLeftFollowing] += in.following;
                why[kLeftBarred] += in.barred;
                why[kLeftGun] += in.gun;
                why[kLeftOffGround] += in.offGround;
            }
            why[kLeftMode1] += in.hisMode1;
            why[kLeftGap] += in.sinceGapMs < kRingGapMs;
            why[kLeftNotIn] += !(in.p2Mode == s.mode && in.p2Action == s.action);
            why[kLeftAirborne] += AirborneAction(s.mode, s.action);
            why[kLeftOld] += RingPast(in.rt, s.t, kRingCutMaxMs + 1);
            why[kLeftCutOn] += out.cut;
        }
    }
    // (what is older than his whole ring and its window is let go)
    const uint32_t keep = kStartRingMs + kStartWindowMs;
    auto expire = [&](RingFollow::Start* list, uint32_t& n) {
        uint32_t k = 0;
        while (k < n && RingPast(in.rt, list[k].t, keep + 1)) ++k;
        for (uint32_t j = k; j < n; ++j) list[j - k] = list[j];
        n -= k;
    };
    expire(r.hisRecent, r.nRecent);
    expire(r.p2, r.nP2);
    return out;
}
// A Frank's ground state (player +0x145B), written by the ground check 0x140132F30 (its one call 0x140132497, after the
// action dispatch 0x140131D10 and the motion step, before the pose slot vtbl+0x58): 1 on the ground (0x140132F58,
// 0x14013305A, 0x1401333E0), 4 in the air (0x14013318A: no ground under the move, 0x1401333CB). The chooser
// 0x1401EDF60 starts the fall 0.9 on its request bit 0x40 and 0.0x1B on 0x800 only with it at 4 (0x1401EDFC1,
// 0x1401EDFFA). Other values (2, 8, 0x10, 0x20, 0x40) belong to special actions (ladders, rides) and are left alone.
constexpr uint8_t kGroundOn = 1, kGroundAir = 4;

// --- P2's hand against his (drcoop.cpp SyncP2Item, measurement) ---
// His item changes (his newest state's hand), P2's hand changes, his items P2 never held (his next change came first:
// SyncP2Item changes at most every 500 ms), and how long P2 took to hold his item.
struct HandParity {
    uint16_t wanted = 0xFFFF, have = 0xFFFF;
    bool     started = false;
    bool     pending = false;  // his newest item is not in P2's hand yet
    uint32_t since = 0;        // when that change of his was first seen
    uint32_t his = 0, p2 = 0, skipped = 0, reached = 0, lagSum = 0, lagMax = 0;
    void Frame(uint16_t w, uint16_t h, uint32_t now)
    {
        if (!started) {  // (the first look: both as they are, nothing counted)
            started = true;
            wanted = w;
            have = h;
            pending = w != h;
            since = now;
            return;
        }
        if (w != wanted) {
            ++his;
            if (pending) ++skipped;
            wanted = w;
            pending = true;
            since = now;
        }
        if (h != have) {
            ++p2;
            have = h;
        }
        if (pending && h == w) {
            pending = false;
            ++reached;
            const uint32_t lag = now - since;
            lagSum += lag;
            if (lag > lagMax) lagMax = lag;
        }
    }
    void Take()  // (the counts start again; what is pending stays)
    {
        his = p2 = skipped = reached = lagSum = lagMax = 0;
    }
};

// The start parity while P2 follows him (drcoop.cpp StartParityFrame), one call per live frame. Two things can start:
//  - his state as P2 is shown it: the sample FollowFrame decided on, not the one placed later in the frame (that one
//    can already show his next state, which P2 then starts itself: the 11-22 "spit 2/1/1/0" and "stance 2/1/1/0" right
//    after a throw were that next state counted once as followed and once as P2's own). It counts as P2's start only
//    once FollowPose has put his motion on P2's layer 0 (`posed`); one never posed before the follow ends is dropped,
//    so his start shows as missing.
//  - P2's own unit, which should sit in the park (mode 0 action 0). Its starts count as before, following or not, so
//    one made while parked (a leak) is extra unless his game started the same. A reaction or hold of P2's own (mode 2
//    / 3) is the follow's designed end, not a leak.
// Health, while following and not `exempt` (the push or radio yield, a sample gap held over) nor in P2's own reaction
// or hold: frames P2 is off its park, frames it is not posed with his motion.
struct FollowParity {
    ActState ownPrev = {}, shownPrev = {};
    bool     wasFollowing = false;
    uint8_t  pendCls = kStNone;  // his start P2 follows, not posed on P2 yet
    uint32_t pendT = 0;
    uint16_t pendId = 0xFFFF;    // ... its (mode, action): StartId
};
struct FollowParityIn {
    bool     follow;  // P2 follows him this frame (FollowFrame's decision)
    bool     began;   // ... and the follow began this frame
    bool     posed;   // FollowPose left his motion on P2's layer 0
    bool     exempt;
    ActState own;     // P2's own state after its update
    ActState shown;   // his state FollowFrame decided on
    uint32_t t;       // the render time P2 is shown at
    uint32_t sinceT;  // the time of his state the follow began with
};
struct FollowParityOut {
    uint8_t  ownCls = kStNone;     // a start of P2's own unit (stamp: t)
    uint8_t  followCls = kStNone;  // his start P2 showed by following, posed (stamp: followT)
    uint32_t followT = 0;
    uint16_t followId = 0xFFFF;    // ... its (mode, action) (the start serials line pairs by it)
    bool     leak = false;     // ownCls made while following, outside a reaction or hold of P2's own
    bool     offPark = false;  // following: P2's own state is not the park
    bool     unposed = false;  // following: his motion not on P2's layer 0 after FollowPose
    bool     dropped = false;  // a start of his that P2 followed was never posed
};
inline FollowParityOut FollowParityStep(FollowParity& s, const FollowParityIn& in)
{
    FollowParityOut out;
    const ActState ownPrev = s.ownPrev;
    out.ownCls = CountedStart(ownPrev, in.own);
    s.ownPrev = in.own;
    if (!in.follow) {
        out.dropped = s.pendCls != kStNone;
        s.pendCls = kStNone;
        s.wasFollowing = false;
        return out;
    }
    // (the follow's first frame: his state against P2's own before it, as P2 went from that to his)
    const uint8_t cls = CountedStart(s.wasFollowing ? s.shownPrev : ownPrev, in.shown);
    s.shownPrev = in.shown;
    if (cls != kStNone) {
        out.dropped = s.pendCls != kStNone;
        s.pendCls = cls;
        s.pendT = in.began && !s.wasFollowing ? in.sinceT : in.t;
        s.pendId = StartId(in.shown.mode, in.shown.action);
    }
    s.wasFollowing = true;
    if (in.posed && s.pendCls != kStNone) {
        out.followCls = s.pendCls;
        out.followT = s.pendT;
        out.followId = s.pendId;
        s.pendCls = kStNone;
    }
    const bool ownHold = in.own.valid && (in.own.mode == 2 || in.own.mode == 3);
    out.leak = out.ownCls != kStNone && !ownHold;
    if (!in.exempt && !ownHold) {
        out.offPark = in.own.valid && !(in.own.mode == 0 && in.own.action == 0);
        out.unposed = !in.posed;
    }
    return out;
}

// --- P2's falls (drcoop.cpp P2GroundFrame, before P2's update; animation pass step 2) ---
// P2 is placed on his path every frame, and its own ground check (on P2's own motion step from that place, before the
// pose goes in) read "in the air" where his game did not: stairs, curbs, a carry's put-down, a grab's release, a warp
// (11-22: of the host's 47 extra "jumps" 46 were the fall 0.9, of the guest's 15 all; a 1-2 frame fall and a landing).
// The chooser reads the ground state left by the previous update's check, so it is set before P2's update as his shown
// sample says, and P2 falls only with him:
//   Ground (4 -> 1): P2 in a grounded mode-0 action, a grounded mode-1 action (the mode-1 pre-handlers, 0x1401D8FC0 and
//            the others of table 0x1411D76D0, ask the helper 0x1401EC760 for the fall with bit 0x40, which starts 0.9 at
//            ground 4: 0x1401EC7C4), or carrying (mode 3 kind 8 / 9: the carry's pre-handler 0x1401E94E0 asks for falls
//            too, and its fall dropped the survivor: guest 12:58:28.651), when P2MayFall says no. Not the airborne
//            mode-1 attacks, 39 (the skateboard: its own jumps), 47 / 48 (the mower / cart push).
//   Air (1 -> 4): P2 in its own fall (9, 0x1B) while he is airborne: it lands with him, not where its own check finds
//            ground under the placed pose first (11-22: P2 landed, then fell again while he still fell, 10 times).
//   Keep: P2's own jumps (16, 17) and airborne attacks (AirborneAction), every other mode, other ground values, and
//            (P2MayFall) no fresh sample of his.
// Airborne, as he is shown: AirborneAction. His own falls shorter than a sample show only as
// their landing (the host's Frank went 0.9 -> 0.10 in 17 ms at a curb and at each put-down, 12:57:08.606 / 09.338): a
// landing of his (6, 10, 11) lets P2 fall while P2 has not landed itself, so P2 lands with his landing too. Never while
// P2 follows him (parked: its fall was a re-park). No height rule: a drop per frame depends on the frame rate and a
// warp is the largest one.
struct P2GroundIn {
    uint8_t ground;            // P2's +0x145B
    uint8_t p2Mode, p2Action;  // P2's own state (mode 3: the hold kind)
    bool    following;         // P2 follows him this frame (parked)
    bool    shown;             // a fresh sample of his to show (mode and action are read only then)
    uint8_t mode, action;      // he, as P2 is shown him
    uint32_t airHeldMs;        // how long Air has held P2 up in this airborne stretch of his
};
// The longest Air holds P2 in its fall through one airborne stretch of his (his jumps and drops in the mall last under
// 2 s): past it P2 lands by its own check, so a fall of his with no end (a void) cannot keep P2 falling, its fall speed
// at the cap and its hard-landing count running.
constexpr uint32_t kP2AirHoldMaxMs = 3000;
inline bool P2MayFall(const P2GroundIn& in)
{
    if (in.following) return false;
    if (!in.shown) return true;  // (nothing of his to go by: P2's own check, as before)
    if (AirborneAction(in.mode, in.action)) return true;
    return LandingAction(in.mode, in.action) && !LandingAction(in.p2Mode, in.p2Action);
}
enum class P2Ground : uint8_t { Keep, Ground, Air };
// P2's states whose handlers start a fall on ground 4 by themselves (the ones the rule sets back to the ground).
inline bool P2GroundPicksFall(const P2GroundIn& in)
{
    if (in.p2Mode == 0) return !AirborneAction(0, in.p2Action);
    if (in.p2Mode == 1)
        return !AirborneAction(1, in.p2Action) && in.p2Action != 39 && in.p2Action != 47 && in.p2Action != 48;
    return in.p2Mode == 3 && IsCarryKind(in.p2Action);
}
inline P2Ground P2GroundStep(const P2GroundIn& in)
{
    if (in.ground == kGroundOn)
        return !in.following && in.shown && FallAction(in.p2Mode, in.p2Action) && AirborneAction(in.mode, in.action) &&
                       in.airHeldMs < kP2AirHoldMaxMs
                   ? P2Ground::Air
                   : P2Ground::Keep;
    if (in.ground != kGroundAir) return P2Ground::Keep;
    return P2GroundPicksFall(in) && !P2MayFall(in) ? P2Ground::Ground : P2Ground::Keep;
}
// A ground of 4 kept only by his landing (a fall of his shorter than a sample): P2 falls and lands with his landing, a
// fall start his sampled states never show, so the start parity counts it extra (the "P2 ground" line counts these).
inline bool P2FallsOnHisLanding(const P2GroundIn& in)
{
    return in.ground == kGroundAir && P2GroundPicksFall(in) && !in.following && in.shown &&
           !AirborneAction(in.mode, in.action) && P2MayFall(in);
}

// --- hits on P2 that his game did not take (drcoop.cpp HitFilterHook, TakeHitHook, P2TakeHit; animation pass step 3) ---
// Guest: the host's game hits the host's Frank and decides his reactions; P2 shows them by following him (FollowStep,
// React) and his vital comes with his state. A hit on P2 here (a zombie copy's attack shape where the host's zombie
// attacked, another unit's, a blast) played a reaction of P2's own on top, and P2 in a reaction of its own bars the
// follow (11-22: 8 such on the guest, 12:57:20-12:59:02). So no hit on P2 lands here: the filter drops those of world
// units and the host's vehicle copies, as it does for our Frank (no record, no effect), and the hit taker the rest, as in
// a passenger seat (Drop).
// Host: P2's hits are the partner's damage (PartnerHit) and its reactions are ended early (EndP2Reaction). While the
// partner is downed or dead, his vital is 0, or P2 lies in a death action, a hit is relayed as before but plays no
// reaction (NoReaction: its reaction undone, the caller told none): it knocked the downed P2 out of its pose and
// SyncPuppetDown's ForceDown put it back, a fall at every soldier's shot (11-22: host 12:57:24, 13:27:05-06). A P2
// held (mode 3: a zombie's grab, a hold) is left to its hold, as before.
enum class P2Hit : uint8_t { Take, Drop, NoReaction };
inline P2Hit HitOnP2(bool host, bool partnerDown, bool partnerVitalZero, bool p2InDeath, bool p2Held)
{
    if (!host) return P2Hit::Drop;
    return !p2Held && (partnerDown || partnerVitalZero || p2InDeath) ? P2Hit::NoReaction : P2Hit::Take;
}
// The guest's filter: the attackers whose hits on our Frank it drops (the host relays them) are dropped on P2 too.
inline bool GuestFilterDropsOnP2(bool byWorldUnit, bool byVehicleCopy) { return byWorldUnit || byVehicleCopy; }

// --- P2's layer 0 (drcoop.cpp MatchPartnerMotion) ---
// His layer-0 motion is not put on P2 while P2 runs an item action (mode 1) of its own that he, as P2 shows him, is not
// in: the motion belongs to his action, and over P2's it pulled the arms (11-21 23:41:44: his throw 0x179 on P2's gun
// stance; 11-22: his throw's 0x181 on P2's spit, which began a frame before the shown sample's). P2's own action plays
// its own motion; MatchPartnerMotion corrects it again once both run the same action or P2 is back in mode 0. Bounded:
// once P2 has run such an action of its own for kOwnActionMotionMs (an own stance or item action that outlived his: 11-22
// review, finding 4), layer 0 is corrected to his as before the rule (MatchPartnerMotion's switch, its rests when P2's
// update puts its motion back). The action itself is not ended: ending it from outside skips its own end (sounds, item
// uses), and the correction needs no game call outside RunP2Update's put-backs. The upper layers stay P2's own (its
// item action animates them, rules::UpperLayerStep).
constexpr uint32_t kOwnActionMotionMs = 500;
struct OwnActionWait {
    uint32_t since = 0;  // our clock (never 0) since P2 runs an item action of its own he is not in; 0: it does not
};
inline bool MotionLeftToOwnAction(OwnActionWait& w, uint8_t p2Mode, uint8_t p2Action, uint8_t mode, uint8_t action,
                                  uint32_t now)
{
    if (p2Mode != 1 || (mode == 1 && action == p2Action)) {
        w.since = 0;
        return false;
    }
    if (!w.since) w.since = now ? now : 1;
    return static_cast<int32_t>(now - w.since) < static_cast<int32_t>(kOwnActionMotionMs);  // (since may be now + 1)
}

// --- P2's upper-body layers 1 and 2 (drcoop.cpp MatchPartnerUpper) ---
// want: the partner's layer; have: P2's; mine: what we last put there, while P2 still plays it (0xFFFF: none of ours).
// P2 in an item action (mode 1): its own stance animates the arms (11-19 22:13, its aim layer a5 was cleared to match
// the partner's lowered gun), so nothing goes on; a layer of ours comes off only once the partner has left his item
// actions (partnerItem false: no stance of his to share an id with P2's), else it would fight P2's update. A layer of
// ours the partner no longer plays: off, whatever else P2 runs (11-21 23:54: 0x17a stayed on P2 over a second after his
// throw because both stood in the same action, 00010000, and that gate skipped the clear). His layer goes on only over
// his body motion (body) and while P2 runs another action than his (sameAction: P2's own update animates the upper
// body then, e.g. a lent-camera aim; 10-27 stretched arms).
enum class UpperStep : uint8_t { Keep, Clear, Switch };
inline UpperStep UpperLayerStep(bool itemAction, bool partnerItem, bool sameAction, bool body, uint16_t want,
                                uint16_t have, uint16_t mine)
{
    const bool ours = have != 0xFFFF && have == mine;
    if (want == have) return UpperStep::Keep;
    if (itemAction) return !partnerItem && ours ? UpperStep::Clear : UpperStep::Keep;
    if (body && !sameAction) return UpperStep::Switch;
    return ours ? UpperStep::Clear : UpperStep::Keep;
}
// P2's hand emptied by SyncP2Item (the partner's report), not by a hand action of P2's own: those end in the game's
// reset 0x140132AE0, which takes layers 1 and 2 off (SetMotion 0xFFFF, blend 10), but the put-away writes only the hand
// fields. A large item's hold pose stayed on P2's upper layers until its next movement motion re-picked them (report 2
// of 12-01: the partner answered the radio with the Mannequin 0x53 in hand, his game let go of it, and P2 stood the
// whole call in the radio idle d9 with its arms out; MatchPartnerUpper leaves a layer it did not set while P2 runs his
// action, rules::UpperLayerStep). So P2 standing in mode 0 gets the same clear for a layer that is not the partner's
// upper motion now; never while it follows him, sits in his vehicle or is held (those layers are another's).
inline bool HandLayerClear(uint8_t p2Mode, bool following, bool seated, uint16_t have, bool partnerKnown,
                           uint16_t partnerUpper)
{
    if (p2Mode != 0 || following || seated || have == 0xFFFF) return false;
    return !(partnerKnown && have == partnerUpper);
}
// What we last put on one of P2's upper layers. It is ours once P2 has been seen playing it (SetMotion's id is not
// assumed readable before P2's next update) and forgotten once anything else is seen there after that (P2's own update
// replaced it). Returns true when it was forgotten. (P2's own update setting the very same id can't be told apart.)
struct UpperMine {
    uint16_t id = 0xFFFF;
    bool     seen = false;
};
inline void UpperMineSet(UpperMine& m, uint16_t id)
{
    m.id = id;
    m.seen = false;
}
inline bool UpperMineWatch(UpperMine& m, uint16_t have)
{
    if (have == m.id) {
        m.seen = true;
        return false;
    }
    if (!m.seen) return false;
    m.id = 0xFFFF;
    m.seen = false;
    return true;
}
// One change per layer every kUpperFixMs (P2's own update clearing one must not make it flap), except his layer going on
// right after our own clear while the layer still holds none (a body match a frame after the clear: 11-22 review).
constexpr uint32_t kUpperFixMs = 250;
inline bool UpperWaits(uint32_t sinceFixMs, bool lastWasClear, uint16_t have)
{
    return sinceFixMs < kUpperFixMs && !(lastWasClear && have == 0xFFFF);
}

// --- P2 on the radio (drcoop.cpp "the partner on the radio") ---
// The partner's Frank holds the receiver to his ear while his game plays the call he answered: on the radio his idle
// plays d9 (table 0x1411DA5EC) and action 2 db (0x1411DA68C) and nothing else; off it, neither. P2 is put in the same
// hold while our game plays that call (callLive: the passive call in state 3, or kRadioCallGraceMs after it, for the
// two games' skew) and the partner, as P2 shows him (mode, action, layer-0 motion), is on the radio: it starts at his
// first radio motion and ends after kRadioOffMs once he stands (action 0 or 2) on another motion (the call's end in his
// game) or is in an action no Frank on the radio can be in (RadioEndsAction); at once when he leaves mode 0 (a hit, an
// attack: only the mode-0 check 0x1401EF2C0 keeps +0x2380 0x10, so his game cuts the call off then too), his state is
// not usable (partnerOk), or he cut the call off (RadioHoldCut: no grace). Every other mode-0 action keeps the hold
// (the radio walk, action 5, plays plain locomotion motions; jump-press idle 1, landings, the idle family).
constexpr uint16_t kRadioIdleMotion = 0xD9, kRadioActMotion = 0xDB;
constexpr uint32_t kRadioOffMs = 250, kRadioCallGraceMs = 3000;
// Mode-0 actions that end a call or cannot happen on one, from the selector 0x1401EDF60 with +0x2380 0x10 set: its
// walk and run bits (8, 0x10) are folded into the idle bit, so actions 3 / 4 are never picked; the item switch (14),
// survivors' call (21), door (36) and machine / vehicle (37) clear 0x10 as they start; the special move (24) clears it
// in its handler (0x1401F2F53).
inline bool RadioEndsAction(uint8_t action)
{
    return action == 3 || action == 4 || action == 14 || action == 21 || action == 24 || action == 36 || action == 37;
}
struct RadioHold {
    bool     on = false;
    uint32_t callMs = 0;    // when our game last played the partner's call (0 = not since the last end)
    uint32_t offSince = 0;  // he stands on a non-radio motion since (0 = not)
};
inline bool IsRadioMotion(uint16_t motion) { return motion == kRadioIdleMotion || motion == kRadioActMotion; }
inline bool RadioHoldStep(RadioHold& h, bool callLive, bool partnerOk, uint32_t rno, uint16_t motion, uint32_t now)
{
    if (callLive) h.callMs = now ? now : 1;
    const bool callRecent = callLive || (h.on && h.callMs && now - h.callMs < kRadioCallGraceMs);
    const uint8_t mode = static_cast<uint8_t>(rno & 0xFF), action = static_cast<uint8_t>(rno >> 8 & 0xFF);
    if (!callRecent || !partnerOk || mode != 0) {
        h.on = false;
        h.offSince = 0;
        if (!callRecent) h.callMs = 0;
        return false;
    }
    if (IsRadioMotion(motion)) {
        h.on = true;
        h.offSince = 0;
        return true;
    }
    if (!h.on) return false;
    if (action != 0 && action != 2 && !RadioEndsAction(action)) {  // (e.g. the radio walk: plain locomotion motions)
        h.offSince = 0;
        return true;
    }
    if (!h.offSince) h.offSince = now ? now : 1;
    if (now - h.offSince < kRadioOffMs) return true;
    h.on = false;
    h.offSince = 0;
    return false;
}
// The partner cut his call off: P2 lets go at once, with no grace for his receiver motions still showing.
inline void RadioHoldCut(RadioHold& h)
{
    h.on = false;
    h.offSince = 0;
    h.callMs = 0;
}
// His answer (the selector 0x1401EDF60, USE_WALKIE_TALKIE with +0x237C 0x80000) lets a large hand item (kind 2,
// 0x1401DFE70) go into his world by the let-go 0x1401F74E0 (no take-next), and in test 35 his upper layers were off in
// that same frame (e8 f2 ffff -> 8e ffff ffff): his game is never on the radio with a large item. P2 never runs that
// answer, so P2 kept the copy until SyncP2Item's put-away 1.5 s on, and while held on the radio its idle (0x1401F4E80
// with the radio record 0x1411DA5EC: d9, upper 431 for a kind-2 hand item) put 431 on layer 1: both arms stretched to
// the ceiling (12-02 17:06:17, 17:13:18). Each held frame, before P2's update: a large item in P2's hand that his hand
// no longer holds leaves it, released into our world as his answer did when P2's copy can be (model built, not
// breaking, a put-down entry free: his drop report takes it as the twin), else put away. Put away too when his hand
// shows another item: no drop report of this one comes, and a released copy would lie there until P2PutDownSweep
// (review of fix35, F3). While his hand still holds it nothing is done (a stale state: SyncP2Item would give it back).
enum class RadioHand : uint8_t { Keep, Release, PutAway };
inline RadioHand RadioHandStep(bool large, uint16_t p2Item, uint16_t hisItem, bool releasable)
{
    if (!large || p2Item == 0xFFFF || hisItem == p2Item) return RadioHand::Keep;
    return releasable && hisItem == 0xFFFF ? RadioHand::Release : RadioHand::PutAway;
}
// After it, P2's upper layers follow his on the radio: his shown ones both off and P2's not, P2 standing in mode 0, not
// following him (FollowPose's layers) nor seated: the game's action end (exit 0x140130F90, reset 0x140132AE0: layers 1
// and 2 off with blend 10 and their weights +0x268 / +0x3B8 zeroed) runs on P2 as his answer's end did, at most once in
// kRadioResetMs.
constexpr uint32_t kRadioResetMs = 500;
inline bool RadioLayerReset(uint8_t p2Mode, bool following, bool seated, bool hisKnown, uint16_t his1, uint16_t his2,
                            uint16_t p2Upper1, uint16_t p2Upper2, uint32_t sinceResetMs)
{
    return p2Mode == 0 && !following && !seated && hisKnown && his1 == 0xFFFF && his2 == 0xFFFF &&
           (p2Upper1 != 0xFFFF || p2Upper2 != 0xFFFF) && sinceResetMs >= kRadioResetMs;
}
// [Test] Research (development build): P2's layers on the radio every kRadioLayerLogMs while P2 is held on it and for
// kRadioLayerTailMs after, the first look at once.
constexpr uint32_t kRadioLayerLogMs = 250, kRadioLayerTailMs = 1000;
struct RadioLayerLog {
    bool     wasOn = false, tail = false;
    uint32_t offAt = 0, last = 0;
    bool Due(bool on, uint32_t now)
    {
        if (on && !wasOn) last = 0;  // (a new hold: at once)
        if (!on && wasOn) {
            tail = true;
            offAt = now;
        }
        wasOn = on;
        if (!on && (!tail || now - offAt > kRadioLayerTailMs)) {
            tail = false;
            return false;
        }
        if (last && now - last < kRadioLayerLogMs) return false;
        last = now ? now : 1;
        return true;
    }
};
// [Test] Research (development build): our game took the partner's answer, he shows a radio motion for over
// kRadioMissMs and P2's hold has not started: one line per answer naming the false gate (test 36: four answers, no
// hold). Not after kRadioMissWindowMs (the call is over), nor once a hold started.
constexpr uint32_t kRadioMissMs = 300, kRadioMissWindowMs = 10000;
struct RadioMiss {
    uint32_t answerMs = 0;    // our game took his answer (0 = none pending)
    uint32_t radioSince = 0;  // he shows a radio motion since (0 = not)
    void Answered(uint32_t now)
    {
        answerMs = now ? now : 1;
        radioSince = 0;
    }
    bool Due(bool held, bool hisRadio, uint32_t now)
    {
        if (!answerMs) return false;
        if (held || now - answerMs > kRadioMissWindowMs) {
            answerMs = radioSince = 0;
            return false;
        }
        if (!hisRadio) {
            radioSince = 0;
            return false;
        }
        if (!radioSince) radioSince = now ? now : 1;
        if (now - radioSince <= kRadioMissMs) return false;
        answerMs = radioSince = 0;
        return true;
    }
};

// --- the survivors' waypoint, one at a time (drcoop.cpp WaypointFrame) ---
// Each game makes only its own Frank's waypoint and stamps it once, on the host's clock (PlayerState.wpAt); a plain
// "follow me" call with survivors following is stamped the same way (callAt; 0 = none). Both games then decide with the
// same two stamps, so they agree on which one stands: a waypoint stands unless the other Frank's is newer (equal stamps:
// the host's Frank's stands) or the other Frank called after it.
inline bool WaypointStands(uint32_t at, bool setterIsHost, uint32_t otherAt, uint32_t otherCallAt)
{
    if (!at) return false;
    if (otherAt) {
        const int32_t d = static_cast<int32_t>(at - otherAt);
        if (d < 0 || (d == 0 && !setterIsHost)) return false;
    }
    return !(otherCallAt && static_cast<int32_t>(otherCallAt - at) > 0);
}

// The marker P2 should show for the partner's waypoint: his (stamp, make count) while it stands, else none (0). A
// change of key means a new marker at his new point.
inline uint64_t PartnerWaypointKey(uint32_t theirAt, uint8_t theirSeq, bool partnerIsHost, uint32_t ourAt, uint32_t ourCallAt)
{
    if (!WaypointStands(theirAt, partnerIsHost, ourAt, ourCallAt)) return 0;
    return (static_cast<uint64_t>(theirAt) << 8 | theirSeq) | (1ull << 40);
}

// Our own Frank's waypoint stamp. One press can make a marker on each frame until the game's next input poll: a make
// within kWaypointBurstMs of the previous one keeps the press's first stamp, also after that waypoint lost to the other
// Frank's and was ended (OwnWaypointEnd), so the rest of a losing press loses too instead of stamping itself newer.
constexpr uint32_t kWaypointBurstMs = 150;
struct OwnWaypointClock {
    uint32_t at = 0;          // the standing waypoint's stamp (the host's clock; 0 = none)
    uint32_t pressAt = 0;     // the last make's stamp, kept when the waypoint ends
    uint32_t lastMakeMs = 0;  // (our clock)
};
inline uint32_t OwnWaypointMake(OwnWaypointClock& c, uint32_t nowMs, uint32_t hostNow)
{
    c.at = c.pressAt && nowMs - c.lastMakeMs < kWaypointBurstMs ? c.pressAt : (hostNow ? hostNow : 1);
    c.pressAt = c.at;
    c.lastMakeMs = nowMs ? nowMs : 1;
    return c.at;
}
inline void OwnWaypointEnd(OwnWaypointClock& c) { c.at = 0; }

// --- guest: a lost host (drcoop.cpp HostGoneFrame) ---
// The wait for a lost host is over once our game has left the held world: at its title (game task mode 255 or 0) or
// on the way there (8). A later connect is then a fresh join, not a return to the held world.
inline bool HostGoneWaitOver(uint8_t gtMode) { return gtMode == 255 || gtMode == 0 || gtMode == 8; }

// The way out of the hold when our pause menu does not open: Esc held kHostGoneEscHoldMs while the hold is on and our
// menu is not up returns to the title. `since`: when the hold began (0 = not held).
constexpr uint32_t kHostGoneEscHoldMs = 3000;
// The hold, for that count: offered (a guest waiting for a lost host, in gameplay, no menu, no cutscene) and the world
// held, or lifted only for our menu's open attempt (the Esc press that starts the count makes it; a refused menu brings
// the hold back 600 ms later): the count runs on from the first frame Esc was down.
inline bool HostGoneEscHolding(bool offered, bool frozen, bool menuLift) { return offered && (frozen || menuLift); }
inline bool HostGoneEscHeld(uint32_t& since, bool holding, bool escDown, uint32_t now)
{
    if (!holding || !escDown) {
        since = 0;
        return false;
    }
    if (!since) since = now ? now : 1;
    if (now - since < kHostGoneEscHoldMs) return false;
    since = 0;
    return true;
}

// --- [Test] the companion closes a shared pop-up once the host closed his (drcoop.cpp CompanionFrame) ---
// The host's state says paused while any screen of his is up (his game task's pause byte, or a photo). Ours (a case
// file list or page, any shared pop-up) is closed once the host had his up while ours was, or ours is his queued here
// (fromHost), and his fresh state has said "not paused" for kCompanionScreenAfterMs since. Never while he still has his
// up, and never on a stale state.
constexpr uint32_t kCompanionScreenAfterMs = 300, kCompanionStateFreshMs = 1000;
struct CompanionScreen {
    bool     open = false;
    bool     hostHad = false;     // the host had a screen up since ours opened (or ours is his)
    uint32_t hostClosedSince = 0;
};
inline bool CompanionScreenStep(CompanionScreen& s, bool oursOpen, bool fromHost, bool hostPaused, uint32_t stateAgeMs,
                                uint32_t now)
{
    if (!oursOpen) {
        s = CompanionScreen();
        return false;
    }
    if (!s.open) {
        s.open = true;
        s.hostClosedSince = 0;
    }
    s.hostHad = s.hostHad || fromHost;  // (known from our open on: the screen sync may tell it a frame later)
    if (stateAgeMs >= kCompanionStateFreshMs || hostPaused) {
        if (hostPaused && stateAgeMs < kCompanionStateFreshMs) s.hostHad = true;
        s.hostClosedSince = 0;
        return false;
    }
    if (!s.hostHad) return false;
    if (!s.hostClosedSince) s.hostClosedSince = now ? now : 1;
    return now - s.hostClosedSince >= kCompanionScreenAfterMs;
}

// Guest: a hit effect of the host's Frank (HitFx) waiting for its copy. It plays once the copy is shown at or past the
// host's moment of the hit (`shownMinusHit`: the copy's render time minus the hit's host time), or once it has waited
// kHitFxWaitMs (late, it still shows); with no copy of the victim by then it is dropped.
constexpr uint32_t kHitFxWaitMs = 1000;
enum class FxDue { Wait, Play, Drop };
inline FxDue HitFxDue(bool haveCopy, int32_t shownMinusHit, uint32_t waitedMs)
{
    const bool over = waitedMs >= kHitFxWaitMs;
    if (!haveCopy) return over ? FxDue::Drop : FxDue::Wait;
    return shownMinusHit >= 0 || over ? FxDue::Play : FxDue::Wait;
}

// Guest: what a zombie copy's hand (+0x1230) needs to match the host's zombie at the shown sample (protocol 62).
// `known`: this copy was matched before and `shown` is what it was then made to hold; `want` the host's item there;
// `have` the copy's now (kNoHand: none). A copy first seen is made to match outright (its setup drew its own: a Hunk of
// Meat comes from each game's random numbers); later only a change on the host acts: a let-go drops the copy's item
// the game's way, so it falls where the host's fell. A copy that lost its item some other way is left so.
constexpr uint16_t kNoHand = 0xFFFF;
enum class HandAct { None, Give, Remove, Swap, Drop };
inline HandAct HandStep(bool known, uint16_t shown, uint16_t want, uint16_t have)
{
    if ((known && want == shown) || have == want) return HandAct::None;
    if (known && want == kNoHand) return have == shown ? HandAct::Drop : HandAct::None;
    if (want == kNoHand) return HandAct::Remove;
    return have == kNoHand ? HandAct::Give : HandAct::Swap;
}

// --- a synced enemy's hand item on the guest's copy (protocol 78 UnitEntry flags / hand; drcoop.cpp UnitHandSend,
// UnitCopyHandFrame; queue items 16, 29) ---
// A psychopath's or cultist's hand +0x1230 holds what its own brain gave it (the cultists' knife 0x4C from 0x1402210F0
// and dynamite 0xA9 from 0x140221050, Kent's Handgun 0x4B from 0x14022C0A0, Cliff's Machete 0xBD at 0x1402381AC, Steven's
// Shotgun 0x3C at 0x14024D9F8); the guest's copies skip that brain (EnemyThinkGate), so they kept what their setup gave.
// The host sends the hand when it changes and once a second (UnitHandDue); the guest makes its copy hold the same
// (HandStep, as a zombie copy's) through the class's own maker (a leaf taking the unit: its joint and offsets are the
// game's), and empties it by removal (no fall: the host's drop report places a dropped one). Covered: the rows below. A
// class whose guns other code reads (kPsychoGuns: CopyRifle, rules.h PsychoGun) is never emptied.
constexpr uint32_t kUnitHandRefreshMs = 1000;
inline bool UnitHandDue(bool sentBefore, uint16_t sent, bool sentOn, bool sentProp, uint16_t hand, bool on, bool prop,
                        uint32_t sinceMs)
{
    return !sentBefore || sent != hand || sentOn != on || sentProp != prop || sinceMs >= kUnitHandRefreshMs;
}
struct UnitHandRow {
    uint32_t  cls;        // DTI RVA
    uint16_t  item;
    uintptr_t maker;      // the class's own: (unit) -> the item, given only when the hand is empty; 0: none (HandPose)
    bool      removable;  // the copy's hand may be emptied
};
constexpr uint32_t    kUnitHandCultist = 0x1952688, kUnitHandKent = 0x1952820, kUnitHandCliff = 0x1952890;  // uEm43/45/46
constexpr uint32_t    kUnitHandIsabela = 0x1953138;                                                   // uEm56
constexpr uint16_t    kDynamiteItem = 0xA9, kMacheteItem = 0xBD;
constexpr UnitHandRow kUnitHandRows[] = {
    {kUnitHandCultist, 0x4C, 0x1402210F0, true},          // the knife
    {kUnitHandCultist, kDynamiteItem, 0x140221050, true},  // the dynamite (uOm6c)
    {kUnitHandKent, 0x4B, 0x14022C0A0, false},             // the Handgun (kPsychoGuns: never emptied)
    {kUnitHandCliff, kMacheteItem, 0, true},               // the Machete (HandPose: no leaf maker)
    {kUnitHandIsabela, 0x4B, 0x140275390, false},          // the Handgun (give only, as Kent's)
};
// Isabela on her motorcycle (uEm56): her init (0x1402763D0) gives her nothing; her Handgun 0x4B comes from the leaf
// 0x140275390 (only into an empty hand: 0x140075430, +0x136A 1, offset +0xFC0 (5, 5, 5), turn +0xFD0 (0, 0.24, 0)),
// called from her action 0x1402757B0 (vtbl+0x1F8's table 0x1412396F8, under her Think): a copy never made it. Given
// only: no let-go of hers was looked for, so the copy's is never emptied.
// The other psychopaths' hand items need no row (task 2 of v013l): each copy's own init makes them, and nothing of
// theirs outside the init writes the hand mid-fight: Sean (uEm44, the init 0x14022A020; his dtor 0x1402264B0), the
// convicts (uEm4d, 0x140259810 only), Carlito (uEm53 0x14026D090, his vtbl+0x38 0x14026D670 too; uEm54 0x140271200),
// and the gun classes of kPsychoGuns (the Halls 0x14025C730, dtor 0x14025A2D0; Jo's let-go 0x140250680 (both her guns)
// comes from her actions under Think; the Halls' 0x14025A470 and Cletus's 0x14025FCD0 have no direct caller, taken to
// be their deaths, not traced). Not covered: Adam's chainsaws (+0x1570 /
// +0x1578, made at 0x140245361 / 0x1402453B8, let go by 0x140244360 from his hit reaction vtbl+0x1E0 0x140243E10) and
// Larry's cleaver (+0x1560 from 0x1402459E0, let go at 0x140245C99) are fields of their own, not the hand; Jo's Stun
// Gun (+0x15F8) and Cletus's Wine (+0x13E0, 0x14025E8D0) are off-hand items; a dead gun psychopath's copy keeps its gun
// (kPsychoGuns: never emptied).
// A hand item the class's code makes mid-function (no leaf to call), made the same way (drcoop.cpp HandMakeAsInit): the
// general held-item maker 0x140075430(sItemCtrl [0x1419462A0], unit, id) (the item's held bit +0x2F48 |= 1, holder
// +0x2F88 = the unit), stored in the hand +0x1230, then the init's own hold fields, as the bits the exe writes. Cliff
// (uEm46): his init (vtbl+0x28 0x140238100) makes the Machete at 0x1402381AC unless sMain+0x20EF8 bit 0x2000 (then he is
// set down dead), with +0x136A = 1, offset +0xFC0 (0.39, 0, 1.39) (0x1402381CD, 0x1402381D8) and turn +0xFD0 (-pi/2, 0,
// pi/2) (0x1402381E9-0x1402381F9). His death state (0x140237A10) throws it into the world (0x1402374C0, only while
// +0x1230 holds it; holder and hand cleared); nothing else of his writes the hand (his ctor clears it, 0x14023260B). So a
// copy whose own init ran holds one already (HandStep: nothing to do); the row gives one to a copy without, and empties
// the copy's hand when the host's Cliff let go (his death: the host's drop report places the thrown one), so the copy's
// own death throw finds none and none is left twice.
constexpr size_t kHandPoseFlag = 0x136A, kHandPoseOffset = 0xFC0, kHandPoseTurn = 0xFD0;
struct HandPose {
    uint32_t cls;
    uint16_t item;
    uint8_t  flag;        // +0x136A
    uint32_t offset[3];   // +0xFC0 (f32 bits)
    uint32_t turn[3];     // +0xFD0 (f32 bits)
};
constexpr HandPose kHandPoses[] = {
    {kUnitHandCliff, kMacheteItem, 1, {0x3EC7AE14, 0, 0x3FB1EB85}, {0xBFC90FDC, 0, 0x3FC90FDC}},
};
inline const HandPose* HandPoseOf(uint32_t cls, uint16_t item)
{
    for (const HandPose& p : kHandPoses)
        if (p.cls == cls && p.item == item) return &p;
    return nullptr;
}
inline const UnitHandRow* UnitHandRowOf(uint32_t cls, uint16_t item)
{
    for (const UnitHandRow& r : kUnitHandRows)
        if (r.cls == cls && r.item == item) return &r;
    return nullptr;
}
inline bool UnitHandClass(uint32_t cls)
{
    for (const UnitHandRow& r : kUnitHandRows)
        if (r.cls == cls) return true;
    return false;
}
inline bool UnitHandRemovable(uint32_t cls)
{
    for (const UnitHandRow& r : kUnitHandRows)
        if (r.cls == cls) return r.removable;
    return false;
}
// --- where a copy's hand item is held, and its prop (protocol 78 kUnitHandOn, kUnitPropOn; drcoop.cpp
// UnitCopyHolderFrame; queue item 16) ---
// Steven (uEm4a) makes his Shotgun 0x3C at his init (0x14024D9F8) and hangs it on his cart (+0x1538, made at
// 0x14024D980), its holder the cart (REMOVE_SHOTGUN 0x14024CFA0: holder = cart, joint +0x138C 0xFF, +0x136A 1, his
// +0x15BC &= ~8); the cart is on his hands (SET_CART 0x14024D420: its parent +0x28 = him, joint +0x30 0x12, +0x15BC |=
// 0x10). His draw (0x14024AC50) lets the cart go where it stands (step 0, 0x1401A5D60 as REMOVE_CART 0x14024CF60: parent
// cleared, +0x15BC &= ~0x10), then at its motion's event takes the gun (SET_SHOTGUN 0x14024D4D0, from 0x14024ACEE:
// holder = him, joint 0x14, +0x136A 0, offset and turn 0, +0x15BC |= 0x2008); his put-back (0x14024AD60, 0x14024F840)
// does the reverse. All of it is his Think's (vtbl+0x1C0 0x14024CE20, which calls vtbl+0x1B0 / 0x1D8 / 0x1E0 too),
// which his copies skip (EnemyThinkGate): the copy kept the gun on the cart and the cart on its hands, so the host's
// aiming motion held up the cart (queue item 16). His update's own readers (0x14024C5C0 the cart's place, vtbl+0x210
// 0x14024D540 the sound from the gun with +0x15BC bit 8, else the cart) write none of it. The host sends where its
// gun is held and whether its cart is on him; the copy is made the same through these leaves, by level each frame.
// Not carried: his layer-1 motions (0x14024D020 from 0x14024F840) and a let-go cart's moves.
struct HolderRow {
    uint32_t  cls;              // DTI RVA
    uint16_t  item;             // the hand item whose holder is switched
    uintptr_t inHand, offHand;  // the class's own leaves (unit): the item's holder the unit / its prop
    size_t    prop;             // the unit's field with its prop
    uintptr_t propOn, propOff;  // the class's own leaves (unit): the prop on the unit / let go where it is
};
constexpr uint32_t  kUnitHandSteven = 0x1952AE8;  // uEm4a
constexpr size_t    kPropParent = 0x28;           // a model's parent (the prop is on the unit: this is the unit)
constexpr HolderRow kHolderRows[] = {
    {kUnitHandSteven, 0x3C, 0x14024D4D0, 0x14024CFA0, 0x1538, 0x14024D420, 0x14024CF60},
};
inline const HolderRow* HolderRowOf(uint32_t cls)
{
    for (const HolderRow& r : kHolderRows)
        if (r.cls == cls) return &r;
    return nullptr;
}
// What copy `r` does this frame (bits, run in this order: the prop let go, the item off the hand, the item in the hand,
// the prop on). `want*`: the host's shown sample; `have*`: the copy's now (its hand's item, whether that item's holder is
// the copy, whether it has a prop and the prop is on it). The item's holder is switched only while both hands hold the
// row's item (a death's let-go or a swap is UnitCopyHandFrame's), and onto the prop only when the copy has one.
constexpr uint8_t kHolderPropOff = 1, kHolderOffHand = 2, kHolderInHand = 4, kHolderPropOn = 8;
inline uint8_t HolderPlan(const HolderRow& r, uint16_t want, bool wantOn, bool wantProp, uint16_t have, bool haveOn,
                          bool haveProp, bool havePropOn)
{
    uint8_t act = 0;
    if (want == r.item && have == r.item && wantOn != haveOn && (wantOn || haveProp))
        act |= wantOn ? kHolderInHand : kHolderOffHand;
    if (haveProp && wantProp != havePropOn) act |= wantProp ? kHolderPropOn : kHolderPropOff;
    return act;
}
// What copy `cls` does to show the host's `want` (HandStep's act; a let-go is a removal: the drop report places it).
enum class UnitHandDo { None, Give, Remove, Swap, NotCovered };
inline UnitHandDo UnitHandPlan(uint32_t cls, bool known, uint16_t shown, uint16_t want, uint16_t have)
{
    const HandAct a = HandStep(known, shown, want, have);
    if (a == HandAct::None) return UnitHandDo::None;
    const bool give = want != kNoHand && UnitHandRowOf(cls, want), removable = UnitHandRemovable(cls);
    if (a == HandAct::Give) return give ? UnitHandDo::Give : UnitHandDo::NotCovered;
    if (a == HandAct::Swap) return give && removable ? UnitHandDo::Swap : UnitHandDo::NotCovered;
    return removable ? UnitHandDo::Remove : UnitHandDo::NotCovered;  // (Remove, Drop)
}
// One frame of a copy's hand (drcoop.cpp UnitCopyHandFrame): the plan, with what the copy was last matched to (`m`)
// recorded whenever it acted or already shows the host's item (review v013g: a copy whose own step made the dynamite
// the host holds acted on nothing, so the host's blast, the hand empty there, was never a removal and the copy kept
// its dynamite). A copy in a hold group here (a psychopath hold the guest took, GuestTakeUnitHold: its hold group runs
// with it) keeps no dynamite: the guest's cHoldGroupCultBomber (0x1402EE4C0) must have none to blow; holds ran so
// before (the copies seldom had one).
struct UnitHandMemo {
    bool     known = false;
    uint16_t shown = kNoHand;
};
inline UnitHandDo UnitHandFrameStep(UnitHandMemo* m, uint32_t cls, uint16_t want, uint16_t have, bool inHold)
{
    if (inHold && want == kDynamiteItem) want = kNoHand;
    const UnitHandDo act = UnitHandPlan(cls, m->known, m->shown, want, have);
    if (act != UnitHandDo::None || have == want) {
        m->known = true;
        m->shown = want;
    }
    return act;
}
// A dynamite in a copy's hand never blows here: its blast step (vt+0x1E8 0x14006EE60) blows once its fuse +0x3380 is
// 0 or less and counts it down by 1.0 otherwise; held at kShowFuse each frame (as the show grenades' is), it cannot.
// The host's blast comes as a UnitThrow, its damage as the host's PartnerHit.
constexpr float kDynamiteHeldFuse = 1.0e9f;

// Guest: the host's drop report of item `id` found no twin here (drcoop.cpp TakeLateZombieItem). A copy shown far
// behind the host may still show the hand the host's zombie has emptied: matched before (`known`, `shown` == id), the
// newest sample let go (`newestHasHand`, `newest` != id), and it still holds id (`have`). True: its item goes now
// without falling (the drop just placed is the one). `shown` stays id, so HandStep does nothing at the older samples
// (want id, as shown) nor at the let-go (want none, have none); the given item's hang check is dropped. (11-22 review:
// with `shown` set to none, the older samples gave the item back and the let-go dropped a second one.)
struct HandMatch {
    bool     known;
    uint16_t shown;
    uint32_t givenMs;
};
inline bool LateHandTake(HandMatch& m, bool newestHasHand, uint16_t newest, uint16_t have, uint16_t id)
{
    if (!m.known || m.shown != id || !newestHasHand || newest == id || have != id) return false;
    m.givenMs = 0;
    return true;
}

// --- the host-run enemies' drops (drcoop.cpp UnitDropWatch, UnitHandFrame, TakeLateUnitItem) ---
// Their hand is +0x1230 too (a uSnatcherModel field). The mercenaries uNpc70 get theirs from the uNpc give
// (0x14011F2D6: item [+0x1FAC], 0x86 in the Overtime tunnels) and let go of it in the uNpc let-go 0x14011A3E0 (the item
// release 0x140075100 our Frank's drops use too; called by the motion-event handler 0x14011D050 once vital is 0); uEm40
// gets its 0x86 in its setup (0x1402196D0); the cultists their knife 0x4C (0x140221113), which their put-away
// 0x1402212E0 and dtor remove (0x140074EA0) rather than drop. The psychopaths keep their weapons in fields of their own
// (Larry's cleaver +0x1560 from 0x1402459E0; Adam's +0x1570 / +0x1578, 0x140245120), and Kent's Handgun (0x14022C0CA),
// Cliff's Machete (0x1402381B1) and Steven's Shotgun (0x14024D9FD) are in their hand +0x1230 but they are no drop class
// (corrected v013g: this said Larry +0x1570 / +0x1578, Cliff +0x1508, Kent +0x1580). The host sends what one
// of these lets go of as a drop once it lies still, as a zombie's; on the guest a copy's own let-go (a mercenary copy
// runs its own brain, so at the host's rno its death's let-go fires or not) is the twin the report moves, a dead copy
// still holding the item gives it up without a fall when the report finds no twin, and a copy's own drop that no report
// took within kUnitFallOrphanMs goes: the host's unit dropped none (11-23: a mercenary's gun 0x86 was on one PC only
// in 2 of 3 pick-ups, the nearest other 410 m away).
constexpr uint32_t kUnitDropClasses[] = {0x1956970 /*uNpc70*/, 0x1952538 /*uEm40*/, 0x1952688 /*uEm43*/};  // DTI RVAs
inline bool UnitDropClass(uint32_t dtiRva)
{
    for (uint32_t c : kUnitDropClasses)
        if (c == dtiRva) return true;
    return false;
}
constexpr uint32_t kUnitFallOrphanMs = 12000;  // (the host reports within about 5 s of its let-go: still 0.6 s, 5 s at most)
// ... and only if the host was heard all along (connected, its PlayerState within kUnitFallHeardMs every frame since the
// let-go): a report lost to a link outage must not cost the guest an item the host still has lying (review 11-24). The
// guest cannot see a report the host never made (its 16 drop waits full); then the copy's item still goes.
constexpr uint32_t kUnitFallHeardMs = 1000;
inline bool UnitFallOrphan(uint32_t ageMs, bool inAHand, bool hostHeardAllAlong)
{
    return !inAHand && hostHeardAllAlong && ageMs >= kUnitFallOrphanMs;
}
// Guest (ZombieFallOrphanFrame): our zombie copy's item that fell at the host's let-go (g_zombieFalls) and that no drop
// report took goes the same way: the host's item never came to rest (another zombie caught it falling, ZombieTakeTold),
// or its report was never made. Not a pushed item (the lost-cart path keeps those), and not while our Frank is within
// kFallOrphanSpareCm (he may be reaching for it; it goes once he is away or holds it, then it is his).
constexpr float kFallOrphanSpareCm = 200.0f;
inline bool ZombieFallOrphan(uint32_t ageMs, uint16_t item, bool inAHand, bool hostHeardAllAlong, float ourFrankCm)
{
    return !PushItemId(item) && ourFrankCm > kFallOrphanSpareCm && UnitFallOrphan(ageMs, inAHand, hostHeardAllAlong);
}
// Guest (LostSweepFrame): a kept lost item (LostCarts) whose host zombie never let go in kLostCartMs (the host's still
// holds its own, or it left the area) is the guest's only: it goes, as a fall no report took goes (ZombieFallOrphan),
// unless a player may want it: in a hand or hung on anyone (not `loose`), busy with another path, a pushed item (the
// lost-cart path keeps those, as before), the host unheard since it was kept, or our Frank within kFallOrphanSpareCm
// (kept until he is away; once he holds it, it is his and forgotten).
enum class LostSweep : uint8_t { Keep, Forget, Go };
inline LostSweep LostSweepStep(uint32_t ageMs, uint16_t item, bool live, bool loose, bool busy, bool hostHeardAllAlong,
                               float ourFrankCm)
{
    if (ageMs < kLostCartMs) return LostSweep::Keep;
    if (!live || !loose || busy || PushItemId(item) || !hostHeardAllAlong) return LostSweep::Forget;
    return ourFrankCm > kFallOrphanSpareCm ? LostSweep::Go : LostSweep::Keep;
}
// Each frame's look at such a fall record, from the let-go's own frame on: gone, in a hand (a Frank's or a zombie's) or
// hung on a Frank (his inventory; the pickup paths tell the host), it is forgotten; else it is kept for the host's drop
// report (PickDropTwin) and goes as an orphan by ZombieFallOrphan. Hung on another unit (+0x28) is no hand: the game's
// let-go empties the copy's hand at once and clears the item's +0x28 only in a later update (LostLetGoStep). Test 42
// (12-04): that look forgot every record in its let-go frame, so each drop report found no twin and placed a second meat
// ("placed here", 17 of 17), and no orphan ever went.
enum class FallHold : uint8_t { None, UnitHung, FrankHand, FrankHung, ZombieHand };
enum class FallStep : uint8_t { Keep, Forget, Go };
inline FallStep ZombieFallStep(bool live, FallHold hold, uint32_t ageMs, uint16_t item, bool hostHeardAllAlong,
                               float ourFrankCm)
{
    if (!live || (hold != FallHold::None && hold != FallHold::UnitHung)) return FallStep::Forget;
    return ZombieFallOrphan(ageMs, item, false, hostHeardAllAlong, ourFrankCm) ? FallStep::Go : FallStep::Keep;
}
// The host's watch of those enemies' hands starts over with a new area or a new visit of the same one (a death and
// Continue reloads it: a hand pointer from before could name a lying item at a reused address, 11-24).
inline bool UnitDropWatchStale(uint16_t area, uint16_t lastArea, uint16_t visit, uint16_t lastVisit)
{
    return area != lastArea || visit != lastVisit;
}
constexpr float kLateUnitHandCm = 1000.0f;     // a copy to where the host's item came to rest
inline bool LateUnitHandTake(bool copyDead, uint16_t have, uint16_t id, float dist2)
{
    return copyDead && id != kNoHand && have == id && dist2 <= kLateUnitHandCm * kLateUnitHandCm;
}

// --- automatic doors (drcoop.cpp AutoDoorFrame; protocol 64) ---
// uAutoDoor (uOm146: warehouse 14 <-> rooftop 15 and the tunnel elevators 38-47; uOm12a: Al Fresca 48). State +0x24 /
// step +0x25 (table 0x1411BED10): 0 shut (step 0 sets its shut flag, step 1 waits, step 2 counts 30 ticks after the
// press, then clears the flag), 1 opening, 2 open, 3 closing. Shut step 1 opens on +0x13E0 != 0, which only the button
// press 0x1401ECC30 (Frank's door action 36, motion 0x40B) writes, or, on a proximity door (+0x13F9 = 1, uOm12a), on
// +0x13D8 = the unit in its zone, which its move 0x1401739A0 fills from mpPlayer alone. So the partner's Frank (P2)
// opens nothing here: each press is sent, the receiver presses its own door. Doors 14/15 never close (open is final
// until the area unloads); a tunnel door closes when its pair (the other floor, +0x13FA) clears its shut flag, which
// follows from the replayed opens; a proximity door closes when nobody is in its zone (held open locally for P2).
enum class AutoPhase : uint8_t { Setup, Ready, Pressed, Opening, Open, Closing };
inline AutoPhase AutoPhaseOf(uint8_t state, uint8_t step)
{
    if (state == 0) return step == 0 ? AutoPhase::Setup : step == 1 ? AutoPhase::Ready : AutoPhase::Pressed;
    return state == 1 ? AutoPhase::Opening : state == 2 ? AutoPhase::Open : AutoPhase::Closing;
}
inline bool AutoPhaseOpen(AutoPhase p) { return p == AutoPhase::Pressed || p == AutoPhase::Opening || p == AutoPhase::Open; }
// Sender, a door seen before (`last`) and now: an open our game began that we did not replay for the partner. Proximity
// doors are never sent (each game opens its own for whoever is near).
inline bool AutoDoorOpenedHere(bool seenBefore, AutoPhase last, AutoPhase now, bool proximity, bool replayed)
{
    return seenBefore && !proximity && !replayed && (last == AutoPhase::Setup || last == AutoPhase::Ready) &&
           AutoPhaseOpen(now);
}
// Sender: the partner just arrived (loaded) in our area: our open doors are sent so his match (doors start shut).
inline bool AutoDoorReportAtArrival(bool partnerHere, bool partnerWasHere, AutoPhase now, bool proximity)
{
    return partnerHere && !partnerWasHere && !proximity && AutoPhaseOpen(now);
}
// Receiver, each frame for one press or open from the partner. `found`: its door (area and number) is here and live.
// A press lost at shut step 0 (the move clears +0x13E0 every frame) is pressed again after kAutoRepressMs, at most
// kAutoMaxPresses times. `pairOursMs`: ms since our own Frank opened this door's pair (the other floor), ~0u never:
// on the host a pair of ours opened within kAutoPairTieMs wins over the guest's press (both floors pressed at once
// would leave each game with the other floor open), so the press is dropped; the guest takes the host's, which closes
// its own. The window is about a round trip: a press of the other floor a second later is a real call and is taken.
constexpr uint32_t kAutoPressLimitMs = 3000, kAutoArrivalLimitMs = 10000, kAutoRepressMs = 250, kAutoPairTieMs = 1000;
constexpr int      kAutoMaxPresses = 3;
enum class AutoAct : uint8_t { Wait, Press, Done, Expired, Yield };
struct AutoIn {
    bool      found;
    AutoPhase phase;
    bool      proximity;
    uint32_t  ageMs;        // since it came
    uint32_t  limitMs;      // kAutoPressLimitMs (a press) or kAutoArrivalLimitMs (an open at our arrival)
    int       presses;      // presses made for it so far
    uint32_t  sincePressMs; // since the last of them
    bool      host;         // we are the host
    uint32_t  pairOursMs;
    bool      pressPending; // the door's +0x13E0 is still set: its move has not run since a press (a held world)
    bool      canPress;     // a live presser (P2, else our Frank)
};
// A press the door's move has not taken yet waits (no repress, no expiry before kAutoPendingLimitMs): a paused or
// loading world opens the door when it runs again.
constexpr uint32_t kAutoPendingLimitMs = 60000;
inline AutoAct AutoDoorApply(const AutoIn& in)
{
    if (!in.found) return in.ageMs > in.limitMs ? AutoAct::Expired : AutoAct::Wait;
    if (in.proximity || AutoPhaseOpen(in.phase)) return AutoAct::Done;
    if (in.host && in.presses == 0 && in.pairOursMs < kAutoPairTieMs) return AutoAct::Yield;
    if (in.presses > 0 && in.pressPending) return in.ageMs > kAutoPendingLimitMs ? AutoAct::Expired : AutoAct::Wait;
    if (in.ageMs > in.limitMs || in.presses >= kAutoMaxPresses) return AutoAct::Expired;
    if (in.phase != AutoPhase::Ready || !in.canPress) return AutoAct::Wait;  // (its first frame, or closing: shut soon)
    return in.presses == 0 || in.sincePressMs >= kAutoRepressMs ? AutoAct::Press : AutoAct::Wait;
}
// Our game, a proximity door: P2 in its zone (the game's own test 0x140173790) holds it as mpPlayer would, when no one
// is set yet. Never on a button door: its +0x38 (0x140174490) offers itself to the unit at +0x13D8 (door action 36).
inline bool AutoDoorHoldForP2(bool proximity, bool p2InZone, bool zoneUnitSet)
{
    return proximity && p2InZone && !zoneUnitSet;
}


// --- the door rule's ways out (drcoop.cpp DoorUseHook, ForEachExit) ---
// An exit record as the hit check (0x14005B640) and ForEachExit list it: its group live (state <= 1), the exit bit
// 0x100 (+0x70), a non-zero arrival point (+0x6D0; survivor routing and some placement records carry 0x100 with none).
inline bool ExitRecordLive(uint32_t groupState, bool exitBit, const float* arrive)
{
    return groupState <= 1 && exitBit && (arrive[0] != 0.0f || arrive[1] != 0.0f || arrive[2] != 0.0f);
}
// The hit record a use runs, found as the game's 0x14005E8C0 finds it (drcoop.cpp CurrentHitRecord): sAreaHit +0x4C
// names group g (high 16 bits) and index i; the group must exist (g below the group count +0x38, and below 64 here),
// have a resource, a state that is not 2 and equals +0x50, and i below the resource's record count.
inline bool HitRecordFound(uint32_t g, uint32_t groups, uint32_t groupState, uint32_t currentState, bool resource,
                           uint32_t i, uint32_t records)
{
    return g < groups && g < 64 && groupState != 2 && groupState == currentState && resource && i < records;
}
// Our Frank's use action (UseHit 0x14005E620) on sAreaHit: a way out the door rule may hold. UseHit runs a hit
// record only in hit mode 0 (+0x48; 0x14005E8C0), and only the one HitRecordFound finds; mode 1 (0x14005E800) runs a
// state-2 group's object resource instead: a pickup (12-05: the antique shop's battle axe read as "a way out" through
// a record of 0x780 bytes laid over that resource, ACT TYPE 0xA547060C; which mode its use ran in was not logged).
// found: that record exists. The game's exit call (0x14005AAA0 at 0x14005EA04) reads the exit bit and nothing of the
// ACT TYPE, so neither does this (DoorUseHook logs an ACT TYPE over 3 on an exit). An sAreaHit we cannot read is held
// as a way out (fail closed); a use the game runs on no hit record is none.
inline bool UseIsWayOut(bool hitRead, uint32_t hitMode, bool found, uint32_t groupState, bool exitBit,
                        const float* arrive)
{
    if (!hitRead) return true;
    return hitMode == 0 && found && ExitRecordLive(groupState, exitBit, arrive);
}

// --- the blender (uOm222, protocol 69) ---
// The game's ingredient list (0x1411CC9F0, 46 ids, ends at 0) and its juice table (0x1411CC1A0, 46 x 46 bytes, read
// as [min index][max index]: only the upper triangle is ever read; one digit per byte here), copied from the exe.
// drcoop.cpp compares both with the game's memory before it installs the blender hooks.
constexpr uint16_t kBlenderIds[46] = {
    0xDA, 0xD8, 0xD9, 0xD7, 0xEE, 0xED, 0x139, 0x91, 0xD0, 0xD1, 0xD3, 0xD4,
    0xD2, 0xD5, 0xEB, 0x2A, 0x2B, 0x8F, 0xE5, 0xEF, 0x138, 0x26, 0x6E, 0x6F,
    0x71, 0xE6, 0xD6, 0xDE, 0xDB, 0xDC, 0xDD, 0xF0, 0xE7, 0xE8, 0xE9, 0xEA,
    0x8C, 0x70, 0x2C, 0x130, 0x131, 0x132, 0x133, 0x134, 0x12E, 0x12F,
};
constexpr const char* kBlenderMatrix[46] = {
    "5555511455566635357555173537515552551225554254", "0555511455566635357555173537515552551225554254",
    "0055511455566635357555173537515552551225554254", "0005511455566635357555173537515552551225554254",
    "0000511455566635357555173537515552551225554254", "0000022474766634622111127477225242441221111112",
    "0000001474766634642111177477225242441221111112", "0000000444744432444444174447115144441224432443",
    "0000000074777737377111177477225242771226277776", "0000000004744432477444174447115144441224432443",
    "0000000000777737327111127477225242771226277776", "0000000000066637677111177467715742441222626565",
    "0000000000006637677111177467715742441222626565", "0000000000000637677444177467715742441222626565",
    "0000000000000033333444173133777744441223736237", "0000000000000007327227124137223237331226277776",
    "0000000000000000333277174133223233331223736237", "0000000000000000077277174137223247771226277776",
    "0000000000000000007777137177222242771226277776", "0000000000000000000447117157111742441224432443",
    "0000000000000000000042127157111742441224432443", "0000000000000000000004177747111742441224432443",
    "0000000000000000000000177777227242771221111112", "0000000000000000000000077773222242771226277776",
    "0000000000000000000000003733777742441223736237", "0000000000000000000000000333113142441223736237",
    "0000000000000000000000000033773742471223736237", "0000000000000000000000000007111142441226277776",
    "0000000000000000000000000000111142771221111112", "0000000000000000000000000000011142421221111112",
    "0000000000000000000000000000001122221221111112", "0000000000000000000000000000000142771221111112",
    "0000000000000000000000000000000044441224432443", "0000000000000000000000000000000004442224432443",
    "0000000000000000000000000000000000441224432443", "0000000000000000000000000000000000041224432443",
    "0000000000000000000000000000000000001221111112", "0000000000000000000000000000000000000222222222",
    "0000000000000000000000000000000000000022222222", "0000000000000000000000000000000000000003747337",
    "0000000000000000000000000000000000000000435743", "0000000000000000000000000000000000000000054554",
    "0000000000000000000000000000000000000000006565", "0000000000000000000000000000000000000000000776",
    "0000000000000000000000000000000000000000000012", "0000000000000000000000000000000000000000000001",
};
constexpr uint16_t kBlenderJuiceFirst = 0x12E;  // juice ids 0x12E..0x134
constexpr uint16_t kBlenderJuiceLast  = 0x134;
constexpr int      kBlenderSlotsCount = 46;

// An item id's index in the ingredient list, or -1 (not an ingredient). As the put 0x14019E300: the last match counts
// (the ids are unique).
inline int BlenderIngredient(uint16_t id)
{
    int found = -1;
    for (int i = 0; i < kBlenderSlotsCount; ++i)
        if (id && kBlenderIds[i] == id) found = i;
    return found;
}
// The juice for one table byte, as 0x14019E771: u16 (byte - 1); past 6 (a 0 byte) gives 1 (0x12F).
inline uint16_t BlenderCellJuice(uint8_t cell)
{
    const uint16_t v = static_cast<uint16_t>(cell - 1);
    return static_cast<uint16_t>(kBlenderJuiceFirst + (v > 6 ? 1 : v));
}
// The juice two slot indices make (either order), or 0 when either is not an index (no juice: the game would read
// far past its table).
inline uint16_t BlenderJuice(int a, int b)
{
    if (a < 0 || b < 0 || a >= kBlenderSlotsCount || b >= kBlenderSlotsCount) return 0;
    const int lo = a < b ? a : b, hi = a < b ? b : a;
    return BlenderCellJuice(static_cast<uint8_t>(kBlenderMatrix[lo][hi] - '0'));
}
inline uint16_t BlenderJuiceOf(uint16_t idA, uint16_t idB)  // by item ids
{
    return BlenderJuice(BlenderIngredient(idA), BlenderIngredient(idB));
}

// The put 0x14019E300 never checks the second slot or the phase (the game only offers an idle blender). With the
// partner's puts written in, ours may come after one: a put is taken only while idle (phase 0) with a free slot.
inline bool BlenderPutAllowed(int s0, int s1, int phase)
{
    return phase == 0 && (s0 < 0 || s1 < 0);
}
struct BlenderSlots {
    bool ok;     // false: refused (not an ingredient, mixing, or full); s0 / s1 unchanged
    int  s0, s1;
};
// A put of ingredient `index` into slots s0 / s1 in phase `phase`, as the game's put (the first free slot from s0).
inline BlenderSlots BlenderApply(int s0, int s1, int phase, int index)
{
    if (index < 0 || index >= kBlenderSlotsCount || !BlenderPutAllowed(s0, s1, phase)) return {false, s0, s1};
    if (s0 < 0) return {true, index, s1};
    return {true, s0, index};
}
// The put's Overtime branch (game task +0x150 in 500..600 and flag 0x81F, sMain +0x20F58 bit 31, clear): it takes no
// ingredient, sets the flag and ends the blender itself (the Overtime Blender is taken). The hook leaves it alone.
inline bool BlenderOvertimeBranch(uint32_t bank20F58, int32_t task150)
{
    return (bank20F58 & 0x80000000u) == 0 && static_cast<uint32_t>(task150 - 500) <= 100;
}

// Guest: the host's reply to our last put at a blender, read once. It is the first state whose ack covers that put
// (the host sends it right after it took or refused our ingredient, before its blender moves; its acks never go
// down), so later states (the end of its mix, its own next put) do not change the decision. When our put completed a
// pair here (`putPaired`: the other slot was set before it), a reply with exactly one ingredient means the host's
// blender held none before ours (it was made anew, or ours held one it never had): the host's game makes no juice
// from our pair (hostPairs false). A full or mixing reply, or an empty one (its mix of that pair is already over),
// means the host's game makes it. A first put (nothing paired here) leaves the mix to come to the host: its states
// bring the pair.
struct PutReply {
    bool decided;    // the reply to myLastPut came
    bool hostPairs;  // (once decided) the host's game makes the juice of the mix that put is in
};
inline void NotePutReply(PutReply& d, uint32_t myLastPut, uint32_t ackPut, int s0, int s1, bool putPaired)
{
    if (d.decided || myLastPut == 0 || SeqAfter(myLastPut, ackPut)) return;
    d.decided = true;
    d.hostPairs = !putPaired || (s0 >= 0) == (s1 >= 0);
}

// Guest, at its blender's juice moment: the host makes the juice once its game has the pair. Skipped when a host state
// for this blender has come (haveState, hostHas) that handled our last put there (ackPut not older than myLastPut; 0:
// we put none) and its reply to that put shows the host's game pairs it (hostPairs, NotePutReply): when the host
// refused our ingredient its pair is another, and making ours would use the shared one twice. Made here (and sent to
// the host as our juice) without that state (the host has no such blender, or has not had our put yet), and when the
// host's reply held only our ingredient (its game never mixes this pair). A mirrored host mix (no put of ours) is
// always the host's.
inline bool GuestSkipsJuice(bool haveState, bool hostHas, uint32_t ackPut, uint32_t myLastPut, bool hostPairs)
{
    return haveState && hostHas && !SeqAfter(myLastPut, ackPut) && (myLastPut == 0 || hostPairs);
}
// Guest: our last put at a blender stops counting against the host's states once our mix there is over (its juice
// made or skipped at our juice moment `putAtJuice`, still our last put there): a host whose blender was made anew
// counts its acks from 0 again, and every state of it would read as older than that put.
inline bool ForgetPutAfterJuice(uint32_t myLastPut, uint32_t putAtJuice)
{
    return myLastPut != 0 && myLastPut == putAtJuice;
}
// Guest: a host state from a later host area visit than our last put there (its visit known when we sent it): the
// host's blender of that visit is gone, and our put with it.
inline bool HostVisitAfterPut(bool putVisitKnown, uint16_t putVisit, uint16_t stateVisit)
{
    return putVisitKnown && static_cast<int16_t>(static_cast<uint16_t>(putVisit - stateVisit)) < 0;
}

// Guest: what a host state does to our blender. Its slots go in only while ours is idle (phase 0): phase 3 indexes the
// juice table with both slots, so a -1 written while mixing would read far past it (a crash). While ours mixes the
// state is kept (Record) and looked at again once idle. A state that has not handled our last put there is older than
// our slots (Ignore). A host that is mixing is shown only from its first phase, as it arrives (`fresh`): a kept one, or
// one from later in its mix, would start a whole mix here after the host's (its idle state brings the slots after).
// A state saying the host's blender is gone (hostHas 0: HostLeaveTells) never writes slots.
enum class HostSlots : uint8_t { Apply, Record, Ignore };
inline HostSlots ApplyHostSlots(int localPhase, int hostPhase, bool fresh, uint32_t ackPut, uint32_t myLastPut,
                                bool hostHas)
{
    if (!hostHas || SeqAfter(myLastPut, ackPut)) return HostSlots::Ignore;
    if (localPhase != 0) return HostSlots::Record;
    if (hostPhase == 0 || (hostPhase == 1 && fresh)) return HostSlots::Apply;
    return HostSlots::Ignore;
}

// Host: its blenders are polled every kBlenderPollMs, so a put or mix start of its own reaches the guest sooner (a
// guest put in that window is refused and lost). The blenders found by a walk of the unit lines are used again until
// kBlenderRescanMs has passed, while our area visit is the same and no unload has begun (a blender lives as long as
// its area); each one's vtable and move state are checked before it is read.
constexpr uint32_t kBlenderPollMs = 60, kBlenderRescanMs = 1000;
inline bool BlenderCacheFresh(bool have, uint16_t cacheVisit, uint16_t visit, bool unloading, uint32_t now,
                              uint32_t scannedMs)
{
    return have && cacheVisit == visit && !unloading && now - scannedMs < kBlenderRescanMs;
}
// Guest: the host took our put (its reply shows our ingredient in an idle blender). A reply that mixes, or a full one
// without our ingredient, means it refused ours: the game here already took it from our Frank's hand, so it is lost.
// (A refused put whose ingredient the host's blender happens to hold already reads as taken.)
inline bool HostTookPut(int index, int s0, int s1, int phase)
{
    return index >= 0 && phase == 0 && (s0 == index || s1 == index);
}

// Host, leaving an area visit: the guest hears that our blender is gone (a state with hostHas 0) only when the last
// state we sent showed a mix whose juice our game has not made: that mix dies with the area, so the guest's own mix
// makes the juice (GuestSkipsJuice). An idle one has nothing to give.
inline bool HostLeaveTells(bool sent, int sentPhase, bool juiceMade)
{
    return sent && sentPhase != 0 && !juiceMade;
}
// Guest, after our blender skipped its juice for the host's: a host state settles it. Idle or a new mix (phase 0 / 1)
// means the host's mix ended (its juice made: the skip was right); a "gone" state means that mix died with the host's
// area and no juice came of it anywhere (Lost: logged); a later phase of its mix leaves it open.
enum class SkipCheck : uint8_t { Open, Settled, Lost };
inline SkipCheck CheckSkip(bool hostHas, int hostPhase)
{
    if (!hostHas) return hostPhase != 0 ? SkipCheck::Lost : SkipCheck::Settled;
    return hostPhase <= 1 ? SkipCheck::Settled : SkipCheck::Open;
}

// Host: a blender's state goes to the guest when it differs from the last one sent (its slots, its phase, or the
// guest's put it handled: a reply the session refused goes again at the next poll), and before any once it is not
// empty or has handled a put.
inline bool BlenderStateDue(bool sent, int sentS0, int sentS1, int sentPhase, uint32_t sentAck, int s0, int s1,
                            int phase, uint32_t ackPut)
{
    if (!sent) return s0 >= 0 || s1 >= 0 || phase != 0 || ackPut != 0;
    return sentS0 != s0 || sentS1 != s1 || sentPhase != phase || sentAck != ackPut;
}

// Which of `n` appliances (their +0x40) is the one at `at`: the nearest within `reach` cm on x / z (y is ignored: a
// blender shakes in y while it mixes), or -1. Colby's two blenders stand 3.7 m apart.
constexpr float kApplianceReach = 50.0f;
inline int MatchAppliance(const float (*cands)[3], int n, const float* at, float reach)
{
    int best = -1;
    float bestD = reach * reach;
    for (int i = 0; i < n; ++i) {
        const float dx = cands[i][0] - at[0], dz = cands[i][2] - at[2];
        const float d = dx * dx + dz * dz;
        if (d <= bestD) {
            best = i;
            bestD = d;
        }
    }
    return best;
}
// Where the blender stands that made a juice at `juice` (0x14019E79C's position: the blender's +0x40 with y + 20, and
// x + 30 in Al Fresca, area 0x900).
constexpr uint16_t kAlFrescaArea = 0x900;
inline void BlenderOfJuice(uint16_t area, const float* juice, float* out)
{
    out[0] = juice[0] - (area == kAlFrescaArea ? 30.0f : 0.0f);
    out[1] = juice[1] - 20.0f;
    out[2] = juice[2];
}
// --- the microwave (uOm10c) and the stove (uOm1f), protocol 73 ---
// The microwave takes one food (0x6D Microwave Pizza, 0x6E Uncooked Pizza, 0x2A Raw Meat: put 0x140192C50) and its
// mode 4 (0x140193510) makes one product placed inside (0x6F Golden Brown Pizza, 0x2B Well Done Steak; 0: no food).
inline uint16_t MicrowaveProduct(uint16_t food)
{
    return food == 0x6D || food == 0x6E ? 0x6F : food == 0x2A ? 0x2B : 0;
}
inline bool MicrowaveProductId(uint16_t id) { return id == 0x6F || id == 0x2B; }

// The partner's food can be shown in our microwave (its door cycle and cook run here, making nothing) only while ours
// is idle: mode 0 (+0x24), no food (+0x13D0) and no product pointer (+0x1400).
inline bool MicrowaveShows(int mode, bool food, bool product) { return mode == 0 && !food && !product; }

// Our Frank's put (0x140192C50 takes any held food, whatever the microwave does) is refused while ours shows the
// partner's cook: his food came first, and ours stays in the hand. With a partner it is also refused in an idle
// microwave (mode 0): the press starts mode 1 (the use 0x140192EA0) and the put's motion event comes during it, so an
// idle one at the put had its cycle ended under our Frank (a show's start and that press in one frame), and food put
// in then would never cook (the next press sends a microwave with food to mode 6, which only empties it).
inline bool MicrowavePutAllowed(bool showing, bool partner, int mode) { return !showing && !(partner && mode == 0); }

// Guest: what the host's reply to our put says (net::ApplianceState of a microwave: s0 its food's index or -1, `whose`
// 0 the host's own Frank's / 1 ours, shown there / -1 none, and its mode). Shown: the host's microwave runs our cook
// for show. Refused: the host's holds its own Frank's food and has not made its product (modes 1..3): one microwave
// cooks one food, the host's. NotShown: the host's is busy with an older cook or an open door; ours cooks on.
enum class MicrowaveAnswer : uint8_t { Shown, Refused, NotShown };
inline MicrowaveAnswer MicrowaveReply(int s0, int whose, int hostMode, int myFood)
{
    if (whose == 1 && s0 >= 0 && s0 == myFood) return MicrowaveAnswer::Shown;
    if (whose == 0 && s0 >= 0 && hostMode >= 1 && hostMode <= 3) return MicrowaveAnswer::Refused;
    return MicrowaveAnswer::NotShown;
}
// Guest, refused: our food comes back out as a lying item and ours only shows the host's cook from then on, while our
// game has not made its product (our own food inside, no product pointer, modes 1..4: mode 4 makes it once its door
// is open). Later than that, ours keeps its product: two foods gave two products.
inline bool MicrowaveYields(MicrowaveAnswer a, bool food, bool showing, bool product, int mode)
{
    return a == MicrowaveAnswer::Refused && food && !showing && !product && mode >= 1 && mode <= 4;
}
// Guest: a host state that tells of the host's own Frank's put (its own food, product not made): shown here.
inline bool MicrowaveAnnounces(int s0, int whose, int hostMode)
{
    return whose == 0 && s0 >= 0 && hostMode >= 1 && hostMode <= 3;
}

// A microwave showing the partner's cook waits in mode 5 (door open) for his product's copy (a lying product within
// kMicrowaveProductReach of it): Taken once a copy seen there is gone (either Frank took it), NoProduct when none came
// within kMicrowaveProductWaitMs of the door opening. Both let the door close. Aborted: back in mode 0 with the show
// never let go (the game's use 0x140192EA0 sends a microwave with food straight to mode 6).
constexpr uint32_t kMicrowaveProductWaitMs = 3000;
constexpr float    kMicrowaveProductReach = 120.0f;
enum class ShowEnd : uint8_t { Wait, Taken, NoProduct, Aborted };
inline ShowEnd MicrowaveShowEnd(int mode, bool seen, bool here, uint32_t openMs)
{
    if (mode == 0) return ShowEnd::Aborted;  // (a show is started in mode 1 and let go in mode 5: idle is no show)
    if (mode != 5 || here) return ShowEnd::Wait;
    if (seen) return ShowEnd::Taken;
    return openMs >= kMicrowaveProductWaitMs ? ShowEnd::NoProduct : ShowEnd::Wait;
}
// A product our own microwave made is told to the partner once it is a live item: a new item is in the unit lines and
// live only a frame or two after it was made, and a drop told is watched (one not live would be reported gone). It
// waits while it is not live yet (not in the lines, or move state 1), and is given up when it is gone (`gone`: our
// area changed, or it is in the lines dead or as another item) or after kMicrowaveTellWaitMs.
constexpr uint32_t kMicrowaveTellWaitMs = 2000;
inline bool MicrowaveTellWaits(bool gone, bool live, uint32_t waitedMs)
{
    return !gone && !live && waitedMs < kMicrowaveTellWaitMs;
}
// The partner left the area (or the session ended) while ours still showed his cook and no product of his lies here:
// his microwave went with his area before it made one, so ours makes it (modes 1..4: before mode 4's door is open).
inline bool MicrowaveShowCooksHere(int mode, bool partnerGone, bool productHere)
{
    return mode >= 1 && mode <= 4 && partnerGone && !productHere;
}
// The partner is gone from our area for that rule: the session ended, or a state of his no older than
// kPartnerAreaFreshMs names another area. Not his "loaded" flag (it drops while his area and its microwave still stand:
// a save screen, a game task of his own), and not a silence of his states (a stall is no leave): either would make his
// product here while his own game makes it too.
constexpr uint32_t kPartnerAreaFreshMs = 2000;
inline bool MicrowavePartnerGone(bool connected, bool haveState, uint32_t stateAgeMs, bool sameArea)
{
    return !connected || (haveState && stateAgeMs < kPartnerAreaFreshMs && !sameArea);
}

// The stove heats the Frying Pan (0x33) it holds (+0x13D0; its update 0x14019C7B0 marks the pan each frame, and the pan
// turns hot after 120 frames). The partner's pan put on his stove arrives as a plain drop at the stove's place: our
// stove takes its copy, so it heats here too, when ours is free (no pan, offer on: +0x13DC).
constexpr uint16_t kFryingPanItem = 0x33;
inline bool StoveTakesPan(uint16_t item, bool hasPan, bool offered) { return item == kFryingPanItem && !hasPan && offered; }
// A pan or a product an appliance still points at that is no longer a unit (the partner's pickup removed it here:
// move state 3): the pointer is cleared before the appliance's update reads it. A new item (move state 1, as the
// microwave's product in its first frames) is alive, as the microwave's own check takes it (0x140193A52: 1 or 2).
inline bool ApplianceItemGone(bool pointer, int moveState) { return pointer && moveState != 1 && moveState != 2; }
// The partner's pan copy waits for a stove while it is new (not in the unit lines, or not yet a live placed item), up to
// kPanWaitMs; it is given up when it is gone (in the lines dead or as another item) or our area visit changed.
constexpr uint32_t kPanWaitMs = 2000;
enum class PanStep : uint8_t { Wait, Take, GiveUp };
inline PanStep PanWaitStep(bool sameVisit, bool gone, bool livePlaced, uint32_t waitedMs)
{
    if (!sameVisit || gone) return PanStep::GiveUp;
    if (livePlaced) return PanStep::Take;
    return waitedMs > kPanWaitMs ? PanStep::GiveUp : PanStep::Wait;
}
// What a showing microwave's mode shows, for the log (one line per mode it goes through).
inline const char* MicrowaveModeName(int mode)
{
    switch (mode) {
    case 0: return "idle";
    case 1: return "the door opens";
    case 2: return "the door closes";
    case 3: return "it cooks";
    case 4: return "cooked: the door opens";
    case 5: return "the door is open";
    case 6: return "the door closes for good";
    default: return "unknown";
    }
}

// The partner's content start whose copy the game launches itself instead of our still physics start (MakeSpillCopy):
// a blender's juice (ids kBlenderJuiceFirst..kBlenderJuiceLast; only a blender makes one) told as a plain start
// (`falls`: net::kDropFalls). The maker's juice gets +0x2F48 0x80000 after its create (0x14019E7AD); its first-frame
// setup (0x14017F860) calls class slot 62 (0x140188830, at 0x14017F9CD), which with no holder (+0x1240) builds its
// body moving along (0, 2, 1) turned by the item's yaw (read from its +0x50), spin (1, 0, 1), scale 0.3 (0x140180210
// called at 0x140188920). No random part: a copy with that flag and the maker's start rotation flies the same way.
inline bool SpillCopyLaunches(bool falls, uint16_t id)
{
    return falls && id >= kBlenderJuiceFirst && id <= kBlenderJuiceLast;
}

// The Steam overlay (GameOverlayActivated_t, callback 331): the game's handler 0x1400AB6F0 sets sMain+0x7C, the
// system pause the unit loop, hold groups and more skip on, and pauses the sound. In co-op (role Host or Client, the owner
// 11-26: "when we're running our mod") its opening is not passed on: the world and the sound run on, and our input is
// held instead (SteamOverlayInputFrame). Its closing always goes to the game (a solo player who opened it and became a
// client under it gets the game's own pause cleared). `kSteamOverlayNeedsPartner` true would keep the game's pause
// while no partner is connected (a host alone sending the invite).
constexpr bool kSteamOverlayNeedsPartner = false;
inline bool SteamOverlayKeepsRunning(bool opened, bool coop, bool connected, bool modOff)
{
    return opened && coop && !modOff && (connected || !kSteamOverlayNeedsPartner);
}
// Our input while an overlay we kept running is up: every key, button and click is dropped after sPad's poll (so
// nothing typed into the overlay reaches Frank), and after its close until all are up (a key still down then would
// read as a new press: Esc would open the pause menu), at most kSteamOverlayReleaseMs.
constexpr uint32_t kSteamOverlayReleaseMs = 2000;
struct SteamOverlayInput {
    bool     held;      // an opening we kept running: input dropped
    bool     closed;    // ... and it has closed since
    uint32_t closedMs;
};
inline void SteamOverlayInputOpened(SteamOverlayInput& s)
{
    s.held = true;
    s.closed = false;
}
inline void SteamOverlayInputClosed(SteamOverlayInput& s, uint32_t now)
{
    if (!s.held || s.closed) return;
    s.closed = true;
    s.closedMs = now;
}
// Each sPad update: true drops its input. `anyDown`: a key, mouse button or pad button down in it; `polled`: the game
// read the keyboard this frame (in front, and not one of the frames 0x140655C50 skips at more than 30 fps, which keep
// our wipe of the frame before: all up there says nothing).
inline bool SteamOverlayInputFrame(SteamOverlayInput& s, bool polled, bool anyDown, uint32_t now)
{
    if (!s.held) return false;
    if (s.closed && ((polled && !anyDown) || now - s.closedMs >= kSteamOverlayReleaseMs)) {
        s = {};
        return false;
    }
    return true;
}

// --- [Test] the world dump (DUMP / DUMP_<tag>: drcoop.cpp WorldDumpStep; tools\worlddiff.py compares two) ---
constexpr size_t kDumpTagMax = 24;  // a tag's characters at most
// The step (any case): DUMP, or DUMP_<tag> with the tag's letters, digits and '-' kept (others dropped), kDumpTagMax at
// most. false: not the step (another character after DUMP, or a tag with nothing left).
inline bool DumpStep(const char* step, char tag[kDumpTagMax + 1])
{
    if (!step || !tag) return false;
    tag[0] = 0;
    for (const char* name = "DUMP"; *name; ++step, ++name)
        if ((*step & ~0x20) != *name) return false;
    if (!*step) return true;
    if (*step != '_') return false;
    size_t len = 0;
    for (++step; *step && len < kDumpTagMax; ++step)
        if ((*step >= 'a' && *step <= 'z') || (*step >= 'A' && *step <= 'Z') || (*step >= '0' && *step <= '9') ||
            *step == '-')
            tag[len++] = *step;
    tag[len] = 0;
    return len > 0;
}
// DRCoopDump[-<tag>]-<host|guest>.json: the two PCs' dumps of one tag sort together. false: it did not fit in `n`.
inline bool DumpFileName(char* out, size_t n, const char* tag, bool guest)
{
    const bool tagged = tag && tag[0];
    const int len = snprintf(out, n, "DRCoopDump%s%s-%s.json", tagged ? "-" : "", tagged ? tag : "", guest ? "guest" : "host");
    return len > 0 && size_t(len) < n;
}
// A Frank as both games' dumps name him: our own Frank (`ours`) or the partner's copy, in the guest's game or the host's.
inline const char* DumpFrank(bool guest, bool ours) { return ours != guest ? "host" : "guest"; }

// --- [Test] AIMAT: our Frank's aimed shots at a unit (drcoop.cpp AimAtStep, AimRayHook) ---
// AIMAT<class>[_<ms>] (the nearest live unit of that class, exact name) or AIMAT_ID<host unit id>[_<ms>]: the aim key
// held ms (800-10000, 3000 when none), ATTACK tapped 600 ms in and every 800 ms after. false: not one of the forms.
struct AimAtRequest {
    char     cls[24];  // empty for AIMAT_ID
    uint16_t id;       // 0 for AIMAT<class>
    uint32_t ms;
};
constexpr uint32_t kAimAtDefaultMs = 3000, kAimAtMinMs = 800, kAimAtMaxMs = 10000;
inline bool ParseAimAt(const char* step, AimAtRequest* r)
{
    if (!step || !r) return false;
    *r = {};
    for (const char* name = "AIMAT"; *name; ++step, ++name)
        if ((*step & ~0x20) != *name) return false;
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const char* sep = strchr(step, '_');
    const char* tail = nullptr;  // (the ms after the target)
    if (sep == step && (sep[1] & ~0x20) == 'I' && (sep[2] & ~0x20) == 'D') {  // AIMAT_ID<n>[_<ms>]
        char* end = nullptr;
        const unsigned long id = digit(sep[3]) ? strtoul(sep + 3, &end, 10) : 0;
        if (id < 1 || id > 0xFFFF || (*end && *end != '_')) return false;
        r->id = static_cast<uint16_t>(id);
        tail = *end ? end + 1 : nullptr;
    } else {  // AIMAT<class>[_<ms>]
        const size_t len = sep ? static_cast<size_t>(sep - step) : strlen(step);
        if (!len || len >= sizeof(r->cls)) return false;
        for (size_t k = 0; k < len; ++k)
            if (!((step[k] >= 'a' && step[k] <= 'z') || (step[k] >= 'A' && step[k] <= 'Z') || digit(step[k])))
                return false;
        memcpy(r->cls, step, len);
        tail = sep ? sep + 1 : nullptr;
    }
    r->ms = kAimAtDefaultMs;
    if (tail) {
        if (!digit(*tail)) return false;
        char* end = nullptr;
        const unsigned long ms = strtoul(tail, &end, 10);
        if (end == tail || *end) return false;
        r->ms = ms < kAimAtMinMs ? kAimAtMinMs : ms > kAimAtMaxMs ? kAimAtMaxMs : static_cast<uint32_t>(ms);
    }
    return true;
}
// The aimed shot's ray AIMAT gives our gun (AimRayHook): from the gun's joint 0 straight at the target point (AimShotRay
// with the muzzle as the eye and the target as the look-at). false: no ray (the muzzle at the target, not finite).
inline bool AimAtRay(const float muzzle[3], const float target[3], float start[4], float dir[4])
{
    return AimShotRay(muzzle, target, muzzle, start, dir);
}
// Why AIMAT's target no longer is (drcoop.cpp AimAtFrame, each frame): gone from the unit lists, another class in its
// block (the unit died and its memory went to another), or its vital 0 or less. None: aim on.
enum class AimAtEnd : uint8_t { None, Gone, Replaced, Dead };
inline AimAtEnd AimAtTargetEnd(bool listed, bool sameClass, int32_t vital)
{
    return !listed ? AimAtEnd::Gone : !sameClass ? AimAtEnd::Replaced : vital <= 0 ? AimAtEnd::Dead : AimAtEnd::None;
}
// Degrees above the horizontal of a direction (y up); 0 for a zero one.
inline float AimAtElevation(const float dir[3])
{
    const float h = sqrtf(dir[0] * dir[0] + dir[2] * dir[2]);
    return h > 0.0f || dir[1] != 0.0f ? atan2f(dir[1], h) * 57.29578f : 0.0f;
}

// --- fair zombies (host with a partner; drcoop.cpp "fair zombies") ---
// The cull 0x14027E050 removes a zombie over 50 m from the host camera (+0x1614, written by the sort's 0x14027D080) and
// outside the 110-degree cone of its +0x1658 Frank, which TargetZombies moves to the nearer Frank. The cull hook and
// the spawn check use the same rule, so the respawn never places a zombie the cull removes as soon as it has appeared.
constexpr float kFairCullDist = 5000.0f;   // the cull's far test (0x140D02928)
constexpr float kFairNearKeep = 999.0f;    // within 50 m of the partner or in their view: passes far and space tests
constexpr float kFairConeKeep = 4999.0f;   // in front of a Frank: passes the far test; the space-off test (10 m) stays
constexpr float kFairFeet = 500.0f, kFairNearCam = 3000.0f;  // no spawn this close to the partner's Frank / camera
constexpr float kFairApart = 6000.0f;      // Franks farther apart than this get refill calls of their own
constexpr float kFairNearCount = 5000.0f;  // "near a Frank" for the refill balance (refills land 30-50 m from a camera)
constexpr float kFairNearShow = 3000.0f;   // ... and the tallies' closer ring
constexpr int   kFairShortBy = 4;          // that many fewer zombies near a Frank: every other respawn call is his
constexpr float kFairSpawnHalfAngle = 1.5708f;  // the spawn check's cone: the cull's 110 degrees (1.92 rad) less 20
constexpr uint32_t kFairPauseCalls = 10;   // calls for a Frank in a 5 s window that placed under 1 point near him per
constexpr uint32_t kFairCallsPerNear = 10; // ... 10 calls, while the other calls placed some: none for him ...
constexpr uint32_t kFairPauseMs = 30000;   // ... this long

// The distance the cull check sees (ZombieDespawnHook): own = +0x1614 (the host camera's), toP2 = to the partner's
// Frank. inView(): the zombie is in the partner's view (kept); otherCone(): it is inside the cone of a Frank that is
// not its +0x1658 one (the check asks only that one's). Never more than own; both asked only when they matter.
template <class InView, class OtherCone>
inline float FairCullDist(float own, float toP2, InView inView, OtherCone otherCone)
{
    float use = toP2 < own ? toP2 : own;  // (NaN toP2: own)
    if (toP2 > kFairNearKeep && use > kFairNearKeep && (toP2 < kFairCullDist || inView())) use = kFairNearKeep;
    if (use > kFairCullDist && otherCone()) use = kFairConeKeep;
    return use;
}

// May the respawn place a zombie here (FairSpawnOkBody)? The partner's feet and camera, the partner's view; then the
// cull's own test as FairCullDist makes it, over both Franks' cones (cone1/cone2 are narrower than the cull's, so a
// Frank's turn while the zombie appears does not doom it); then, on a call for one Frank (FairCallFor), points nearer
// the other one are refused, and on a call for the partner points in our view too, and every point when his camera is
// not known (his view could not be kept clear).
enum class FairSpawn : uint8_t { Ok, PartnerFeet, PartnerView, Doomed, OtherFrank, OurView, NoCamera };
struct FairPoint {
    float   toP1 = 0, toP2 = 0;  // cm: our Frank, the partner's
    float   toCam1 = 0;          // the host camera's eye (the cull's +0x1614)
    float   toCam2 = 1.0e9f;     // the partner's camera eye (1e9: none known)
    bool    view2Near = false;   // in the partner's view within 70 m
    bool    view2Keep = false;   // ... within 100 m (the cull hook keeps it)
    bool    cone1 = false, cone2 = false;  // inside our Frank's / the partner's cone, less the margin
    bool    view1Near = false;   // in our view within 70 m
    bool    camera2 = false;     // the partner's camera is known (view2Near, view2Keep and toCam2 mean something)
    uint8_t callFor = 0;         // 0 either Frank, 1 ours, 2 the partner's
};
inline FairSpawn FairSpawnVerdict(const FairPoint& p)
{
    if (p.toP2 < kFairFeet || p.toCam2 < kFairNearCam) return FairSpawn::PartnerFeet;
    if (p.view2Near) return FairSpawn::PartnerView;
    if (p.toCam1 > kFairCullDist && p.toP2 > kFairCullDist && !p.cone1 && !p.cone2 && !p.view2Keep)
        return FairSpawn::Doomed;
    if ((p.callFor == 1 && !(p.toP1 < p.toP2)) || (p.callFor == 2 && !(p.toP2 < p.toP1))) return FairSpawn::OtherFrank;
    if (p.callFor == 2 && !p.camera2) return FairSpawn::NoCamera;
    if (p.callFor == 2 && p.view1Near) return FairSpawn::OurView;
    return FairSpawn::Ok;
}

// Which Frank the refills favor (FairFrame): none while the two are within kFairApart (one crowd serves both) and
// the partner's space is on for ours, else the one with kFairShortBy fewer live zombies within kFairNearCount. 1 ours,
// 2 the partner's. partnerSpaceOff: the space the partner stands in is off in our Frank's space set (sSMManager+0x58),
// so calls for either Frank never fill it, however close he is.
inline uint8_t FairFavor(float apart, int near1, int near2, bool partnerSpaceOff = false)
{
    if (!(apart > kFairApart) && !partnerSpaceOff) return 0;
    if (near2 + kFairShortBy <= near1) return 2;
    if (near1 + kFairShortBy <= near2) return 1;
    return 0;
}
// Every other respawn call (call: the respawn's running count) is for the favored Frank; the rest are for either, so
// a Frank with no spaces near him never stops the refills of the other.
inline uint8_t FairCallFor(uint8_t favor, uint32_t call) { return (call & 1) ? favor : 0; }

// Refill calls that do not help their Frank stop for a while (FairFrame, at each 5 s report): kFairPauseCalls or more
// calls for him placed under one point within kFairNearCount of him per kFairCallsPerNear calls while the calls for
// either Frank placed some (a trickle is not worth every other call of the host's). After kFairPauseMs he may be
// favored again.
struct FairPause {
    bool     on[3] = {};      // [1] ours, [2] the partner's
    uint32_t untilMs[3] = {};
};
inline void FairPauseWindow(FairPause& p, uint32_t now, uint8_t who, uint32_t callsFor, uint32_t placedNearFor,
                            uint32_t placedEither)
{
    if (who < 1 || who > 2 || callsFor < kFairPauseCalls || !placedEither) return;
    if (static_cast<uint64_t>(placedNearFor) * kFairCallsPerNear >= callsFor) return;
    p.on[who] = true;
    p.untilMs[who] = now + kFairPauseMs;
}
inline bool FairPaused(FairPause& p, uint8_t who, uint32_t now)
{
    if (who < 1 || who > 2 || !p.on[who]) return false;
    if (static_cast<int32_t>(p.untilMs[who] - now) > 0) return true;
    p.on[who] = false;
    return false;
}
// The favor as the respawn calls use it: none for a partner who is down or whose camera is not known (his view could
// not be kept clear), none for a Frank whose calls are paused. why: the reason it is off.
enum class FairFavorOff : uint8_t { None, Down, NoCamera, Paused };
inline uint8_t FairFavorNow(uint8_t favor, bool partnerDown, bool partnerCamera, FairPause& p, uint32_t now,
                            FairFavorOff* why)
{
    *why = FairFavorOff::None;
    if (favor == 2 && partnerDown) *why = FairFavorOff::Down;
    else if (favor == 2 && !partnerCamera) *why = FairFavorOff::NoCamera;
    else if (FairPaused(p, favor, now)) *why = FairFavorOff::Paused;
    return *why == FairFavorOff::None ? favor : 0;
}

// The space sets (sSMManager+0x58: the space a Frank stands in; a space's mExclude list turns the far ones off). The
// cull's space rule (0x14009F7A0) removes a zombie in a space that is off: off only when off for our Frank's space and,
// with the partner's space known, for his too.
inline bool FairSpaceOff(bool offForOurs, bool partnerKnown, bool offForHis)
{
    return offForOurs && (!partnerKnown || offForHis);
}
// The space set a respawn call's spawner uses (0x1400C0CC9): the partner's on calls for him while it is known (>= 0),
// else ours, as the game has it.
inline int FairSpawnSet(int ours, int his, uint8_t callFor)
{
    return callFor == 2 && his >= 0 ? his : ours;
}
// The partner's space as the hooks may use it: the one computed under the layout now loaded (key), else none (-1).
// A set computed under another layout means nothing in this one (0x1400BEC00 finds no entry: every space on).
inline int FairPartnerSet(int64_t packed, int32_t layoutKey)
{
    if (packed < 0 || static_cast<int32_t>(packed >> 32) != layoutKey) return -1;
    return static_cast<int32_t>(packed & 0x7FFFFFFF);
}
inline int64_t FairPackSet(int32_t layoutKey, int set)
{
    return set < 0 || layoutKey < 0 ? -1 : (static_cast<int64_t>(layoutKey) << 32) | static_cast<uint32_t>(set);
}

// A Steam guest with no SteamPeer waits at the title for Steam's Join Game / an invite (the owner's wording, 12-03).
constexpr const char* kSteamJoinLine = "Join a host via Steam";
// That wait (StartNet): a Steam guest with no SteamPeer opens no session. A Steam join sets SteamPeer to the host it
// names, so the session it starts does not wait.
inline bool SteamGuestWaits(bool steam, bool client, uint64_t steamPeer) { return steam && client && !steamPeer; }
// Neither role opens or accepts a session without a password (the shipped ini has none): on a Steam host with no
// SteamPeer it is the only gate. The screen says why (kNoPasswordLine).
constexpr const char* kNoPasswordLine = "Co-op: set the same Password in DRCoop.ini on both PCs";
inline bool NetNeedsPassword(bool coopRole, const char* password) { return coopRole && (!password || !password[0]); }
// DRCoop.ini there but not read (src/common/ini.h: it could not be opened or read, or it is over kMaxBytes): every
// setting is at its default, so co-op is off; the screen says so once at the start (review ini012 F6).
constexpr const char* kIniNotReadLine = "DRCoop.ini could not be read: all settings at defaults";
constexpr uint32_t kIniNotReadMs = 30000;

// The smart buffer (SmartBuffer=1, lag plan step 2): the base render delay, the one P2 and a track with samples every
// kRefGapMs (the host's nearest zombies: ZombieTierMs(0)) need. A copy is interpolated while the sample after its
// render time is here, so a stream needs its lead: the partner clock minus its newest sample's time, highest in the
// frame before the next sample arrives (the send gap plus how late that one came). The partner's states (stream 0,
// every 33 ms on the sender's frames: 24-49 ms apart at 41 fps, 31-64 at 31) log that lead for each gap up to
// kPartnerGapCapMs, so the base covers the sender's real gaps; the host's zombie and unit snapshots (streams 1 and 2,
// at the host's tiers: 33-990 ms, units 50) log only how late they came (the lead minus the send gap) plus
// kRefGapMs, so they never set the gap the base covers: a track with a longer gap adds it over kRefGapMs
// (TrackDelayTarget). One a frame saw; a pause in sends adds nothing. The delay is the 98th percentile of the last 3 s
// of those plus 20 ms: 3 s holds about 180 gaps on the guest (90 on the host), so a hitch or two does not raise it
// while a few late gaps do, and a rise is kept 3 s before it shrinks back. At least 80 ms (a 33 ms send gap, one 25
// ms frame at 40 fps and the 20 ms margin), at most 400. It starts to move once the target is over 5 ms away, at most
// 40 ms a second up and 20 down (the copies play 4% slow or 2% fast for that time). With under 30 gaps in the window
// (a join, a load, a pause in sends) the target is the round-trip rule passed in. Leads use the partner clock the
// render time uses, so the clock offset's error cancels. Times may wrap. Each stream keeps its own gaps
// (interleaved, they would halve). A sample over 1 s older than its stream's newest starts the stream again (a new
// session's partner clock).
struct SmartDelay {
    static constexpr int      kStreams = 3, kRing = 256, kPct = 98, kMinGaps = 30;
    static constexpr int      kMarginMs = 20, kFloorMs = 80, kCapMs = 400, kDeadbandMs = 5, kBins = 512;
    static constexpr int      kRefGapMs = 33;
    static constexpr int      kPartnerGapCapMs = 70;  // (two frames of a 29 fps sender; the title's 1 s states are out)
    static constexpr uint32_t kWindowMs = 3000, kMaxStepMs = 250, kRestartMs = 1000;
    static constexpr float    kGrowPerS = 40.0f, kShrinkPerS = 20.0f;
    struct Gap {
        uint32_t at;    // our clock, when it ended
        int16_t  lead;  // ms, 0..kBins-1
    };
    struct Stream {
        uint32_t newest = 0;   // the newest sample's time (partner clock)
        int32_t  maxLead = 0;  // the highest lead since it came
        int32_t  maxOver = 0;  // the highest lead past the delay in use since it came
        bool     have = false, seen = false;  // seen: a frame showed it
    };
    Gap      ring[kRing] = {};
    int      head = 0, count = 0;
    Stream   s[kStreams];
    float    out = 0.0f;
    uint32_t outAt = 0;
    int      moving = 0;      // +1 growing, -1 shrinking
    int      need = 0;        // the percentile of the window (0: too few gaps)
    bool     smart = false;   // the target came from the window
    uint32_t gaps = 0, late = 0, reordered = 0, grew = 0, shrank = 0;  // since Reset

    void Reset(uint32_t fallbackMs, uint32_t now)
    {
        *this = SmartDelay();
        out = static_cast<float>(fallbackMs > static_cast<uint32_t>(kCapMs) ? kCapMs : fallbackMs);
        outAt = now;
    }
    uint32_t Delay() const { return static_cast<uint32_t>(out + 0.5f); }
    // A sample of stream `stream` with time t (partner clock) taken now (our clock); older or repeated ones only count.
    void Arrive(int stream, uint32_t t, uint32_t now)
    {
        Stream& st = s[stream];
        const int32_t sendGap = static_cast<int32_t>(t - st.newest);
        if (st.have && sendGap <= 0 && sendGap >= -static_cast<int32_t>(kRestartMs)) {
            ++reordered;
            return;
        }
        const bool partner = stream == 0;
        if (st.have && st.seen && sendGap > 0 && (!partner || sendGap <= kPartnerGapCapMs)) {
            const int32_t v = partner ? st.maxLead : st.maxLead - sendGap + kRefGapMs;
            ring[(head + count) % kRing] = {now, static_cast<int16_t>(v < 0 ? 0 : v >= kBins ? kBins - 1 : v)};
            if (count < kRing) ++count;
            else head = (head + 1) % kRing;
            ++gaps;
            if ((partner ? st.maxOver : st.maxOver - sendGap + kRefGapMs) > 0) ++late;  // (P2 or a 33 ms track: late)
        }
        st.newest = t;
        st.have = true;
        st.seen = false;
        st.maxLead = st.maxOver = 0;
    }
    // Each frame after the arrivals, before the copies are placed: peerNow is the partner clock the render time uses.
    void Frame(uint32_t peerNow, uint32_t now, uint32_t fallbackMs)
    {
        while (count && static_cast<int32_t>(now - ring[head].at) > static_cast<int32_t>(kWindowMs)) {
            head = (head + 1) % kRing;
            --count;
        }
        float target;
        smart = count >= kMinGaps;
        if (smart) {
            uint16_t bins[kBins] = {};
            for (int i = 0; i < count; ++i) ++bins[ring[(head + i) % kRing].lead];
            const int rank = (count * kPct + 99) / 100;  // (the rank-th smallest, from 1)
            int seenN = 0, v = 0;
            for (; v < kBins - 1; ++v)
                if ((seenN += bins[v]) >= rank) break;
            need = v;
            const int t = v + kMarginMs;
            target = static_cast<float>(t < kFloorMs ? kFloorMs : t > kCapMs ? kCapMs : t);
        } else {
            need = 0;
            target = static_cast<float>(fallbackMs > static_cast<uint32_t>(kCapMs) ? kCapMs : fallbackMs);
        }
        uint32_t dt = now - outAt;
        if (dt > kMaxStepMs) dt = kMaxStepMs;
        outAt = now;
        const float diff = target - out;
        if (!moving && fabsf(diff) > static_cast<float>(kDeadbandMs)) {
            moving = diff > 0.0f ? 1 : -1;
            ++(moving > 0 ? grew : shrank);
        }
        if (moving > 0) {
            if (diff <= 0.0f) moving = 0;
            else out += fminf(diff, kGrowPerS * static_cast<float>(dt) / 1000.0f);
        } else if (moving < 0) {
            if (diff >= 0.0f) moving = 0;
            else out -= fminf(-diff, kShrinkPerS * static_cast<float>(dt) / 1000.0f);
        }
        if (moving && fabsf(target - out) < 0.01f) moving = 0;
        const int32_t shown = static_cast<int32_t>(Delay());  // (this frame's, as the copies use it)
        for (Stream& st : s) {
            if (!st.have) continue;
            const int32_t lead = static_cast<int32_t>(peerNow - st.newest);
            if (!st.seen || lead > st.maxLead) st.maxLead = lead;
            if (!st.seen || lead - shown > st.maxOver) st.maxOver = lead - shown;
            st.seen = true;
        }
    }
};

// A track's render delay target: 2.5 of its sample gaps, at least the base delay. With the smart buffer also at least
// the base plus what its gap adds over SmartDelay::kRefGapMs (the base covers a 33 ms gap: a zombie sent every 99 ms
// needs 66 ms more, which 2.5 gaps no longer give past about 100 ms one way). floorMs: the partner's on the guest, the
// nearest zombies' own (TrackDelay), so P2 and the zombies around it are shown at one time on a clean link.
inline float TrackDelayTarget(float baseMs, float gapMs, bool smart, float floorMs = 0.0f)
{
    float t = fmaxf(baseMs, gapMs * 2.5f);
    if (smart) t = fmaxf(t, fmaxf(baseMs + gapMs - static_cast<float>(SmartDelay::kRefGapMs), floorMs));
    return t;
}

// A track's time between samples, smoothed (a fifth of each new gap; at most 2 s a gap). 0: none yet.
inline float TrackGapStep(float gapMs, float gap)
{
    gap = fminf(gap, 2000.0f);
    return gapMs > 0.0f ? gapMs + (gap - gapMs) * 0.2f : gap;
}

// A track's render delay moved toward its target (TrackDelay; changing it shifts the render time): at most 5% of the
// elapsed time (the copy plays up to 5% slow or fast, not visible); at once for its first and for a change of over 100
// ms, or with slewBig (TrackSlewsBig) over 1500 ms, a change of over 100 ms at 25% of the elapsed time.
inline float TrackDelayStep(float delayMs, float target, uint32_t elapsedMs, bool slewBig)
{
    const float off = fabsf(target - delayMs);
    if (delayMs <= 0.0f || off > (slewBig ? 1500.0f : 100.0f)) return target;
    const float step = (off > 100.0f ? 0.25f : 0.05f) * static_cast<float>(elapsedMs);
    return delayMs + fmaxf(-step, fminf(step, target - delayMs));
}

// Whether a track's delay slews a change of over 100 ms: with ZombieSmoothing 4, and always with the smart buffer (a
// zombie going from 33 to 99 ms sends goes from 82 to 247 ms; SmartBuffer=0 keeps the old rule).
inline bool TrackSlewsBig(int zombieSmoothing, bool smartBuffer) { return (zombieSmoothing & 4) != 0 || smartBuffer; }

// --- the host's zombie sends (lag plan step 3): each zombie at a rate by its distance, on a 33 ms tick ---
// Tier 0 (33 ms, with the partner's states): within 6 m of either Frank (the guest sees the host's fight at P2's own
// delay). Tier 1 (66 ms): within 12 m of the guest's Frank, the one who sees the copies. Tier 2 (99 ms) within 15 m
// of either, tier 3 (198 ms) within 30 m, else tier 4 (990 ms; 396 with ZombieSmoothing 4). Leaving a tier takes 1 m
// more than entering it, so a zombie at a border does not flap. No cap on a tier's count (the owner's decision,
// 12-05: no zombie limit tied to the connection): every zombie goes at the rate its distance gives.
constexpr int      kZombieTiers = 5;
constexpr uint32_t kZombieTickMs = 33;
constexpr uint32_t kZombieTierTicks[kZombieTiers] = {1, 2, 3, 6, 30};
constexpr float    kZombieNearCm = 600.0f;     // tier 0: to either Frank
constexpr float    kZombieGuestCm = 1200.0f;   // tier 1: to the guest's
constexpr float    kZombieEitherCm[2] = {1500.0f, 3000.0f};  // tiers 2 and 3: to the nearer Frank
constexpr float    kZombieTierHystCm = 100.0f;
constexpr uint8_t  kNoZombieTier = 0xFF;

// A tier's send interval (its ticks; the far one at 396 ms with ZombieSmoothing 4).
inline uint32_t ZombieTierMs(int tier, bool farFaster)
{
    return tier == kZombieTiers - 1 && farFaster ? 12 * kZombieTickMs : kZombieTierTicks[tier] * kZombieTickMs;
}

// A zombie's tier by its distances (cm; a missing Frank: 3e38) and its tier before (kNoZombieTier: none).
inline int ZombieTierFor(float toGuest, float toHost, uint8_t before)
{
    auto in = [before](int tier, float d, float r) { return d < r + (before <= tier ? kZombieTierHystCm : 0.0f); };
    const float nearer = fminf(toGuest, toHost);
    if (in(0, nearer, kZombieNearCm)) return 0;
    if (in(1, toGuest, kZombieGuestCm)) return 1;
    if (in(2, nearer, kZombieEitherCm[0])) return 2;
    if (in(3, nearer, kZombieEitherCm[1])) return 3;
    return 4;
}
// The listed zombies' tiers this tick (SendZombies): each by ZombieTierFor, whatever the others' (no cap on a tier's
// count); one not sent (`sent` false: not live in its move line, no id) gets kNoZombieTier.
inline void ZombieTiers(const bool* sent, const float* toGuest, const float* toHost, const uint8_t* before, uint8_t* tier,
                        int n)
{
    for (int i = 0; i < n; ++i)
        tier[i] = sent[i] ? static_cast<uint8_t>(ZombieTierFor(toGuest[i], toHost[i], before[i])) : kNoZombieTier;
}

// The zombie sends' packing (SendZombies): the entry just added (`count` entries in the open packet with it, `bytes`
// before it) starts the next packet when it would pass `maxPayload` and is not alone; a packet goes as soon as it
// holds `maxEntries`.
inline bool SnapEntryStartsNext(size_t bytes, size_t entryBytes, int count, size_t maxPayload)
{
    return bytes + entryBytes > maxPayload && count > 1;
}
inline bool SnapPacketFull(int count, int maxEntries) { return count >= maxEntries; }

// --- an item with no model (test 67: the guest's game ended at 0x14018B746) ---
// An item whose model archive was not loaded when it was made has no joints (+0xF4 count 0, +0xF8 table). Two steps of
// the item update 0x140178140 read its joints with no check: the attack shape 0x14018B410 (called at 0x1401781EC, while
// +0x2F5C & +0x2F58 & 0x10: its holder swings it) takes joint 0 from address 0 when the count is 0 (rdi = 0,
// 0x14018B743), and the carry step 0x14018BB90 (at 0x1401781FC, bit 8 with +0x2F40 set) the same (0x14018BD15). Test
// 67: a Pick Ax (0x21, uOm27; laid out only in s100, s101, sb00, none of which either game had visited in that session,
// while test 63's guest, who killed the same survivor without a crash, had been in 0x100) with no joints, swung 0.33 s
// after the guest's Frank swung at the Infinity survivor Dana 1.5 m away: hers, inferred (test 63: her death dropped
// one; the crash logger did not name the holder). drcoop.cpp ItemAttackStepHook / ItemCarryStepHook skip such a step as
// the update does when its bit is off.
inline bool ItemModelBuilt(uint32_t jointCount, const void* joints) { return jointCount != 0 && joints != nullptr; }

// --- effects that follow a unit we remove (item 60) ---
// An effect of the uEffectEdit family keeps the unit it follows at +0x80 and that unit's joint matrix at +0x88; the
// game drops both (0x14070DCDB, 0x14015B6AE) only when its own update sees the unit out of move state 1-2. A blood
// effect's late update runs on a 60 Hz accumulator (0x140169D81), so above 60 fps it can miss the frames in which a unit
// we Kill() is in state 3 or 4 and then read a freed (reused) block. Each Kill() goes into this ring with its frame;
// once a frame (EffectFollowFrame) the units removed within kKillWindow frames are compared with each effect's +0x80,
// by pointer only. Any thread adds (under the caller's lock).
constexpr uint32_t kKillWindow = 3;  // frames: the kill's own, and the two in which the unit loop frees it
struct KillRing {
    static constexpr uint32_t kSize = 1024;
    struct Entry {
        const void* p;
        uint64_t    frame;
    };
    Entry    e[kSize] = {};
    uint32_t next = 0;       // entries added (wraps; kSize divides 2^32)
    uint64_t newest = 0;     // the last entry's frame
    void Add(const void* p, uint64_t frame)
    {
        e[next++ % kSize] = {p, frame};
        newest = frame;
    }
    bool Any(uint64_t frame) const { return next != 0 && newest + kKillWindow > frame; }
    // The units removed within the window up to `frame`, sorted by address, into out (cap entries); their count.
    // *lost: the window holds more than the ring (the oldest of it overwritten).
    int Recent(uint64_t frame, const void** out, int cap, bool* lost) const
    {
        const uint32_t have = next < kSize ? next : kSize;
        int n = 0;
        for (uint32_t k = 0; k < have; ++k) {
            const Entry& x = e[(next - 1 - k) % kSize];
            if (x.frame + kKillWindow <= frame) break;  // (newest first: the rest are older)
            if (n < cap) out[n++] = x.p;
        }
        *lost = next > kSize && e[next % kSize].frame + kKillWindow > frame;
        for (int i = 1; i < n; ++i)  // (insertion sort: a few entries a frame)
            for (int j = i; j > 0 && reinterpret_cast<uintptr_t>(out[j]) < reinterpret_cast<uintptr_t>(out[j - 1]); --j) {
                const void* t = out[j];
                out[j] = out[j - 1];
                out[j - 1] = t;
            }
        return n;
    }
};
// Sorted by address (a shell sort: a few hundred a frame at most).
inline void SortPointers(const void** p, int n)
{
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; ++i)
            for (int j = i; j >= gap && reinterpret_cast<uintptr_t>(p[j]) < reinterpret_cast<uintptr_t>(p[j - gap]); j -= gap) {
                const void* t = p[j];
                p[j] = p[j - gap];
                p[j - gap] = t;
            }
}
// A unit on a move line out of move state 1-2: its followers' helpers (0x14015B66B, 0x14070DA73) drop the follow at
// their next update; EffectFollowFrame drops it now, before the unit loop can free the unit.
inline bool FollowedUnitGone(uint32_t attr) { return (attr & 7u) - 1u > 1u; }
inline bool InSorted(const void* const* sorted, int n, const void* p)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (reinterpret_cast<uintptr_t>(sorted[mid]) < reinterpret_cast<uintptr_t>(p)) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && sorted[lo] == p;
}
// The host's unit id table (g_uIdPtr) holds nothing from the moment units can be freed under it until the new area's
// setup: an unload, no area object, the area change (mode 4: its teardown frees them, step 5), a load (1), the title
// (8, 255). Until 0.13 only the 20 Hz unit-sync pass emptied it, after the fact.
inline bool UnitTableStale(uint8_t gameTaskMode, bool unloading, bool areaPresent)
{
    return unloading || !areaPresent || gameTaskMode == 1 || gameTaskMode == 4 || gameTaskMode == 8 ||
           gameTaskMode == 0xFF;
}
// What an effect follows and where (FollowKind): the uEffectEdit family's unit +0x80 with its joint matrix +0x88, or a
// uSnatcherEffectBaria's model +0x68 (its +0x80 is a position; its joint reads test the model for null only).
enum class FxFollow : uint8_t { None, EditUnit, BariaModel };
constexpr size_t kFxUnit = 0x80, kFxJointMtx = 0x88, kBariaModel = 0x68;
// A class descriptor (MtDTI) and its parents: parent at +0x20 (the DTI ctor 0x1406184C0), at most 16 deep. True when
// `d` is `ancestor` or derives from it; `readable(p)` says whether a descriptor may be read (the exe image).
constexpr size_t kDtiParent = 0x20;
template <typename F>
inline bool DtiDerives(const uint8_t* d, const uint8_t* ancestor, F readable)
{
    for (int depth = 0; d && depth < 16 && readable(d); ++depth, d = *reinterpret_cast<const uint8_t* const*>(d + kDtiParent))
        if (d == ancestor) return true;
    return false;
}
// The check of the classes EffectFollowFrame detaches (item 60). The descriptors are static data the exe's own
// initializers fill (0x1407C60C0 for uSnatcherEffectBlood, 0x140BFA760 for uEffectEdit: data refs only, the CRT's
// table), and those run after every imported DLL's DllMain, the loader's (dinput8) among them. So Install saw the blood
// class's parent link still null (test 46: "NOT KNOWN" at 16:51:30 on both PCs, while at 16:57:51 the same walk
// classified a uSnatcherEffectEdit). Decided once that link is set: `bloodDti` (from the blood vtable's GetDTI, null:
// not found), `editFound` (uEffectEdit's GetDTI names its known descriptor), `bloodDerives` (DtiDerives, then).
// A link still null after kFxClassWaitFrames frames is never filled (review-v013e finding 4): Unknown, with its line.
enum class FxClasses : uint8_t { Wait, Known, Unknown };
constexpr uint32_t kFxClassWaitFrames = 300;
inline FxClasses FxClassesFor(const uint8_t* bloodDti, bool editFound, bool bloodDerives, uint32_t framesWaited = 0)
{
    if (!bloodDti || !editFound) return FxClasses::Unknown;
    if (!*reinterpret_cast<const uint8_t* const*>(bloodDti + kDtiParent))  // (not built yet)
        return framesWaited >= kFxClassWaitFrames ? FxClasses::Unknown : FxClasses::Wait;
    return bloodDerives ? FxClasses::Known : FxClasses::Unknown;
}
// Drops the effect's follow as the game's own update does when the unit is gone (the "no model" paths: the helper
// 0x14015B610 and 0x14070DA40 then return without a joint). True if it followed `unit`.
inline bool DetachFollower(uint8_t* fx, FxFollow kind, const void* unit)
{
    const size_t at = kind == FxFollow::EditUnit ? kFxUnit : kind == FxFollow::BariaModel ? kBariaModel : 0;
    if (!at || !unit || *reinterpret_cast<void**>(fx + at) != unit) return false;
    *reinterpret_cast<void**>(fx + at) = nullptr;
    if (kind == FxFollow::EditUnit) *reinterpret_cast<void**>(fx + kFxJointMtx) = nullptr;
    return true;
}
// A blood effect whose late update faulted (BloodLateHook): no follow, and ended as that update's tail ends one
// (0x140169DFA, 0x140169E0D-0x140169E28): finished +0x1D2, and move state 3 unless attr bit 13 or not in state 1-2.
constexpr size_t kFxFinished = 0x1D2, kFxAttr = 0x08;
inline void EndFaultedEffect(uint8_t* fx)
{
    *reinterpret_cast<void**>(fx + kFxUnit) = nullptr;
    *reinterpret_cast<void**>(fx + kFxJointMtx) = nullptr;
    fx[kFxFinished] = 1;
    uint32_t& attr = *reinterpret_cast<uint32_t*>(fx + kFxAttr);
    if (!((attr >> 13) & 1) && (attr & 7u) - 1u <= 1u) attr = (attr & ~4u) | 3u;
}

// --- the guest's gives to a character the host runs (item 59; protocol 78 NpcGive) ---
// One owner: the host's game performs the give with P2 (the guest's Frank there), with the character's own Give offer
// (kind 8) and P2's own selector, so the character's brain, count and lines are the host's; the guest's item is used up
// only when the host says it was taken. (Isabela's Overtime list; the security room's requests go the same way.)
constexpr uint32_t kGiveAskMs = 2000;   // host: an ask not performed this long after it arrived is refused (last reason)
constexpr uint32_t kGiveWaitMs = 4000;  // guest: no verdict in this long: no longer waited for (GiveGuestAnswer: a late
                                        // "taken" still uses the item up while the same item is in the same hand)
constexpr uint32_t kP2GivenMs = 3000;   // host: P2's hand is not given that item again for this long after the give
constexpr uint32_t kGiveTalkHoldMs = 1000;  // host: after an ask, P2's replayed INTERACT starts no talk with that character
constexpr uint8_t  kGiveTakenCode = 0, kGiveNoOfferCode = 1, kGiveNotHereCode = 2, kGiveBusyCode = 3,
                   kGiveOtherItemCode = 4;  // (net::kGiveTaken.. : drcoop.cpp checks they agree)
enum class GiveStep : uint8_t { Wait, Press, Taken, Refuse };
struct GiveSeen {
    bool here;        // the character is a live unit of ours, P2 in play and ready for the press (GiveP2Ready)
    bool busy;        // the character talks with someone other than P2
    bool handItem;    // P2's hand holds the asked item
    bool offer;       // P2's selector has the character's Give offer (kind 8)
    bool handedOver;  // the asked item left P2's hand for the character (GiveHandedOverSeen)
    bool otherVisit;  // our area was loaded again since the ask arrived (its unit id may name another character now)
};
// The host's step for an ask `sinceMs` after it arrived (asks are taken every frame, in every state): Press while
// everything is in place (the forced INTERACT for P2's own selector), Taken once it is handed over; an ask from an area
// visit that is over is refused at once (kGiveNotHereCode); else Wait, then Refuse with *why (the first thing missing)
// after kGiveAskMs.
inline GiveStep GiveHostStep(const GiveSeen& g, uint32_t sinceMs, uint8_t* why)
{
    if (g.handedOver) {
        *why = kGiveTakenCode;
        return GiveStep::Taken;
    }
    if (g.otherVisit) {
        *why = kGiveNotHereCode;
        return GiveStep::Refuse;
    }
    const uint8_t missing = !g.here       ? kGiveNotHereCode
                            : g.busy      ? kGiveBusyCode
                            : !g.handItem ? kGiveOtherItemCode
                            : !g.offer    ? kGiveNoOfferCode
                                          : 0xFF;
    if (missing == 0xFF) return sinceMs >= kGiveAskMs ? (*why = kGiveNoOfferCode, GiveStep::Refuse) : GiveStep::Press;
    *why = missing;
    return sinceMs >= kGiveAskMs ? GiveStep::Refuse : GiveStep::Wait;
}
// The forced INTERACT for P2: down two frames, up two, so P2's selector sees a new press whatever the frame rate.
inline bool GivePressDown(uint32_t pressFrames) { return (pressFrames / 2) % 2 == 0; }
// Host, before P2's update: a Give offer (kind 8) from one of our characters stands on P2 as the game leaves it, and is
// taken away only on a frame P2's INTERACT is down (shown or waiting for the poll) without the partner's ask for that
// character and item being performed: only a press hands an item over (the selector 0x1401EBC20's kind-8 branch,
// 0x1401EBEB9). Taken away on every frame (until 12-10), P2's selector chose its offer again in every update while
// survivors followed (test 58: logged every 5 s from 14:02 to 14:07).
inline bool P2GiveOfferTaken(bool asked, bool interactDown) { return interactDown && !asked; }
// Which Give offers on P2 that is: the host's, from a character we send (`character`), kept for the partner's ask being
// performed (`asked`); the guest's, from our copy of the host's Isabela, never kept: P2 is the host's Frank, whose gives
// the host's game performs (her count and his hand come back from it). Until 12-11 that copy never offered a Give
// (QueenCopyCatchesUp), so the guest had no such block.
inline bool P2GiveOfferTakenFor(bool host, bool character, bool asked, bool interactDown)
{
    return character && P2GiveOfferTaken(host && asked, interactDown);
}
// Host, before P2's update (drcoop.cpp P2TalkNote): the partner's talk press (NpcGive kTalkAsk) names the character
// his game chose. P2's own talk offer (kind 2, +0x1890) is the one P2's selector picked in our world, by its own angle
// and distance test (0x1401F49B0); with two survivors side by side it can be the other one (test 58: the guest's press
// named uNpc11, P2 talked to uNpc12). The characters write P2's offer again in each of their updates, so it is set to
// his character on a frame P2's INTERACT is down (shown, or waiting for the next poll) when the ask is fresh
// (kTalkAskMs), P2 has a talk offer on another character, his is a live character of ours with no talker, within
// kTalkRetargetCm of P2. The ask is kept until it is kTalkAskMs old, or used up on a frame the press shows to P2's
// update (the polled frame) with P2's offer on his character (review-2 finding 2: used up at its arrival, it missed a
// press a frame later).
constexpr uint32_t kTalkAskMs = 1500;
constexpr float    kTalkRetargetCm = 300.0f;
inline bool TalkRetarget(uint32_t askAgeMs, bool interactDown, bool p2TalkOffer, bool sameCharacter, bool askedFree,
                         float askedCm)
{
    return interactDown && askAgeMs <= kTalkAskMs && p2TalkOffer && !sameCharacter && askedFree &&
           askedCm <= kTalkRetargetCm;
}
// The ask dropped: too old, or the press shows to P2's update while P2's offer is on his character (after TalkRetarget).
inline bool TalkAskUsed(uint32_t askAgeMs, bool pressShown, bool offerOnAsked)
{
    return askAgeMs > kTalkAskMs || (pressShown && offerOnAsked);
}
// Host: P2 can take the forced INTERACT as a give: standing (mode 0, not in the watch or camera pose, actions 15 / 22)
// or holding an item (mode 1 action 39), and not in a seat. In a hold, a QTE, a pose or a seat the press is not a give.
inline bool GiveP2Ready(uint8_t mode, uint8_t action, bool rides)
{
    return !rides && ((mode == 0 && action != 15 && action != 22) || (mode == 1 && action == 39));
}
// Host: the asked item left P2's hand for the character: P2's hand no longer holds the ask's item object and the
// character holds it (+0x1230), held it at the end of its last update (+0x1708, 0x14011C640: its brain may have used
// +0x1230 up since), or has a give request (kind 8) from P2 that P2's update made (a request already there before P2's
// update proves nothing: `requestBefore`).
inline bool GiveHandedOverSeen(bool handLeft, bool npcHolds, bool npcHeldLast, bool requestNow, bool requestBefore)
{
    return handLeft && (npcHolds || npcHeldLast || (requestNow && !requestBefore));
}
// Host: P2's replayed INTERACT starts no talk with the character of the partner's last ask for kGiveTalkHoldMs after it
// came (a give's press replayed on P2 with a talk offer started the 12-06 talk the host's game then held).
inline bool GiveTalkHeld(bool askCharacter, uint32_t sinceAskMs) { return askCharacter && sinceAskMs < kGiveTalkHoldMs; }
// Host: a character's Give offer follows the hand of the Frank its update runs as. Its offer kind is its +0x1408 (7: a
// Give, kind 8, 0x14011D017; 1: a talk, kind 2), set by its brain; Isabela's (record state 1: the followers' hand check
// 0x1402B8100 needs state 2, 0x14011BB70) comes from her FSM's item condition 0x1402C40F0, which tests the hand of the
// unit ResolveUnit (0x1402C41A1) names: on a host run, the Frank it runs as (ChosenTarget). Test 62: her updates all ran
// as our Frank ("1440 updates after our Frank, 0 after the partner's"), whose hand held no queen, so P2 beside her with
// one had her talk offer (kind 2) and the partner's ask could only be refused. So the character of the partner's open
// give ask runs as P2 (1) until the ask is answered; a talk or give request (`talker`) still decides first. The same
// holds for followers (state 2): their want check 0x1402B8100 reads mpPlayer's hand (+0x1230, the item's id through
// 0x1402B5D80) and sets +0x183C 7. Test 64 (build 43b2d64, before this): the guest's handgun for Tonya, whom the host
// led with an empty hand, was refused "no offer" three times.
inline int GiveAskRunsAs(bool askOnIt, int talker) { return talker >= 0 ? talker : askOnIt ? 1 : -1; }

// Guest: what an INTERACT press of our Frank does about a character the host runs.
enum class GiveAsk : uint8_t { None, Hide, Ask };
struct GiveAskSeen {
    bool     pressed;     // INTERACT pressed this frame
    bool     hostUnit;    // the offer's character (+0x1890) is one the host runs
    bool     giveOffer;   // the offer is a Give (kind 8)
    bool     held;        // our pause menu, the partner's freeze or a cutscene holds our game (FeedFrame's guards)
    bool     itemInHand;
    bool     visitKnown;  // the host's area visit is known current here (ItemVisit)
    bool     waiting;     // an ask of ours waits for its verdict
    uint32_t sinceAskMs;
};
// A Give offer of our copy's is never handed over here (Hide: the host's game performs it, P2's replay never sees the
// press) and is asked for (Ask) unless an ask of ours still waits (until kGiveWaitMs) or the host's visit is not known
// here. A talk (kind 2) is left alone: the replayed press makes the host's P2 talk. Nothing while our game is held.
inline GiveAsk GiveAskStep(const GiveAskSeen& s)
{
    if (!s.pressed || !s.hostUnit || !s.giveOffer || s.held) return GiveAsk::None;
    if (!s.itemInHand || !s.visitKnown || (s.waiting && s.sinceAskMs < kGiveWaitMs)) return GiveAsk::Hide;
    return GiveAsk::Ask;
}
// Guest: while an ask waits our Frank's hand keeps its item (the item switch, put-away and drop presses are hidden), so
// the host's "taken" finds it there to use up.
inline bool GiveHoldsHand(bool waiting, uint32_t sinceAskMs) { return waiting && sinceAskMs < kGiveWaitMs; }
// Guest: which of our asks a verdict answers: 1 the newest, 2 the one before it (its wait may have ended), 0 none (the
// host's seq for an answered or forgotten ask; 0 is never an ask's).
inline int GiveAskOf(uint32_t ref, uint32_t newestSeq, uint32_t beforeSeq)
{
    return ref && ref == newestSeq ? 1 : ref && ref == beforeSeq ? 2 : 0;
}
// Guest: a verdict on one of our asks. A "taken" uses our item up only while the same item object is in our Frank's hand
// (KeptGone otherwise: the one way both games keep it, logged); any other verdict leaves it.
enum class GiveAnswer : uint8_t { NotOurs, Refused, UseUp, KeptGone };
inline GiveAnswer GiveGuestAnswer(bool oursAsk, bool taken, bool sameItemInHand)
{
    if (!oursAsk) return GiveAnswer::NotOurs;
    if (!taken) return GiveAnswer::Refused;
    return sameItemInHand ? GiveAnswer::UseUp : GiveAnswer::KeptGone;
}
// Host: a talk request with P2 as its talker (+0x13D0) still on one of our characters at our frame. The request is a
// one-frame mailbox: TalkRequest (0x14011CE80) writes +0x13D0 / +0x13D8 / +0x13DC / +0x13E0 and uNpc's update clears
// them at the end of each full pass (0x14011C64A), so one lasts only while that update skips its end (its line frozen,
// 0x14011C027; vtbl+0x390, 0x14011C050). Released (the game's own write) once P2 has been more than kTalkAwayCm from the
// character for kTalkAwayMs; never by time alone (a freeze may hold a request P2 made beside it, a long talk is the
// game's).
constexpr float    kTalkAwayCm = 500.0f;
constexpr uint32_t kTalkAwayMs = 3000;
inline bool P2TalkOver(uint32_t awayMs) { return awayMs >= kTalkAwayMs; }

// --- the guest's arrival in front of the host's (item 63; the owner's decision D5, changed 12-10) ---
// After an area change through an exit both games put their Frank on the exit's arrival point (+0x8AA0) facing its yaw
// (+0x8AB0.y, the exit record's +0x6E0; forward = (sin yaw, 0, cos yaw), as the 12-10 test's arrivals showed). The
// guest's Frank arrives kArrivalAheadCm in front of it along that facing, the way a Frank walks on into the area (the
// owner, 12-10: beside it could put him in a wall or outside the map; 40 cm "to be safe"), on the floor found there,
// facing as the host's. Taken only with no wall from the point to kArrivalWallCm ahead (the spot plus a body radius of
// about 40 cm) and a floor within kArrivalStepCm of the point's height both under the spot and at kArrivalWallCm (no
// ledge within a body radius of him). When the spot in front fails, the same tests at the same distance a quarter turn
// each way and then behind (AroundYaw, AroundFirst; an exit's arrival skips behind: AroundSpots) come before the point
// itself: two Franks on one spot push and drag each other (queue item 63, 12-07; commit 6f24eda), so the point is the
// last resort.
// Every placement of the guest's Frank at the host's takes the same spot (the owner, 12-10): a join pull or catch-up
// arrives on the host's own position facing the host's way (fromArea 0xFFFF), a far arrival in our own area, a rejoin
// and the get-up after the host's death scene (drcoop.cpp PlaceNearHost). The host shows P2 where the guest's states
// put him.
// kArrivalAheadCm is the one distance of every placement at a point (the owner's 40 cm); the rays reach kBodyRadiusCm
// past it. Test 61: the game settles two Franks 80 cm apart, center to center (two bodies of about kBodyRadiusCm).
constexpr float kArrivalAheadCm = 40.0f, kBodyRadiusCm = 40.0f, kArrivalWallCm = kArrivalAheadCm + kBodyRadiusCm,
                kArrivalStepCm = 50.0f;
// The point `cm` ahead of `at` along the arrival yaw (same height).
inline void ArrivalAhead(const float* at, float yaw, float cm, float out[3])
{
    out[0] = at[0] + sinf(yaw) * cm;
    out[1] = at[1];
    out[2] = at[2] + cosf(yaw) * cm;
}
// The spots tried around a point, in order: in front along `yaw`, a quarter turn one way (+90 degrees), the other
// (-90) and behind (180), each kArrivalAheadCm out (review-v013t finding 1). An arrival through an exit tries the first
// three only (AroundSpots): behind it is toward the door it came through, and an exit can be an automatic walk-in
// (0x40), whose volume 40 cm back could send him through it again (review-2 finding 4). A join pull, a catch-up and
// every other placement at the host (drcoop.cpp PlaceNearHost) keep all four.
constexpr int kAroundSpots = 4;
inline int AroundSpots(bool exitArrival) { return exitArrival ? kAroundSpots - 1 : kAroundSpots; }
inline float AroundYaw(float yaw, int k)
{
    constexpr float kQuarter = 1.5707963f;
    static constexpr float kTurn[kAroundSpots] = {0.0f, kQuarter, -kQuarter, 2.0f * kQuarter};
    return yaw + kTurn[k];
}
inline const char* AroundName(int k)
{
    static const char* const kName[kAroundSpots] = {"in front of", "a quarter turn (+90) from", "a quarter turn (-90) from",
                                                    "behind"};
    return k >= 0 && k < kAroundSpots ? kName[k] : "on";
}
// The first of the first `spots` spots around (AroundYaw order) whose tests pass (`free(yaw)`), or -1: none (the point
// itself).
template <class Free> inline int AroundFirst(float yaw, Free free, int spots = kAroundSpots)
{
    for (int k = 0; k < spots && k < kAroundSpots; ++k)
        if (free(AroundYaw(yaw, k))) return k;
    return -1;
}
// An exit's arrival record as the game task holds it: exitA is the point (x, y, z, w), exitB the rotation (its y, the
// yaw, is what the placements read: rules::QuatYaw's callers take exitB[1]; a vehicle carried through takes exitB as
// its rotation, y and w, drcoop.cpp g_carryWant.rot). A non-finite value in a w lane alone (exitA[3], exitB[0],
// exitB[2], exitB[3]: an event's place-back carries leftovers there) is zeroed, so the door is still sent and followed
// (review-v013t finding 4); a non-finite point or yaw still makes the change unsendable. Returns the lanes zeroed.
inline int ExitUnusedLanesZeroed(float exitA[4], float exitB[4])
{
    int n = 0;
    float* const lanes[4] = {&exitA[3], &exitB[0], &exitB[2], &exitB[3]};
    for (float* v : lanes)
        if (!(*v - *v == 0.0f)) {
            *v = 0.0f;
            ++n;
        }
    return n;
}
// Whether the spot ahead passed its tests (`clear`: no wall on the way; `floor`: a floor found under the spot at
// `floorY`; `edge`: one found at kArrivalWallCm ahead at `edgeY`).
inline bool ArrivalAheadFree(bool clear, bool floor, float floorY, bool edge, float edgeY, float atY)
{
    return clear && floor && fabsf(floorY - atY) <= kArrivalStepCm && edge && fabsf(edgeY - atY) <= kArrivalStepCm;
}
// The facing (yaw about +y) of a rotation quaternion (x, y, z, w): forward (0, 0, 1) turns to (sin yaw, 0, cos yaw).
inline float QuatYaw(const float* q)
{
    return atan2f(2.0f * (q[3] * q[1] + q[0] * q[2]), 1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]));
}
// Whether this arrival is one to offset: the guest, our exit's (led or followed, a join pull's or a catch-up's too) into
// this area within kArrivalMs, and our Frank still on its arrival point (within kArrivalOnPointCm: nothing else placed
// him).
constexpr uint32_t kArrivalMs = 60000;
constexpr float    kArrivalOnPointCm = 100.0f;
inline bool ArrivalOffsets(bool guest, bool exitHere, uint32_t sinceExitMs, float fromPointCm)
{
    return guest && exitHere && sinceExitMs < kArrivalMs && fromPointCm <= kArrivalOnPointCm;
}
// The partner's Frank in the first frames of an arrival (item 63, test 61). The game puts each Frank on the arrival
// point when it makes him (game task mode 2) and the guest's placement waits for mode 3, so the guest's states from the
// point came first: the host showed P2 on its own Frank (one sample is enough to pose P2) and the game shoved the host's
// Frank 80 cm sideways at each arrival into 0x200; the guest's P2, made during its load barrier, stood on the point
// with the guest's Frank (A5: both moved). While the guest's placement of an arrival is still to come (ArrivalPending:
// an exit or pull into this area not yet taken by ArrivalOffsetFrame, within kArrivalMs) its states carry no position
// (kStateHasTransform clear: the host poses P2 on none) and it makes no P2; never past this visit's decision (visitOpen:
// ArrivalOffsetFrame decides once per area visit, so an exit set without a reload is not held). A new P2 stands where
// the partner's Frank is,
// when a state of his in this area has a position; else, after an arrival into this area, where he will stand (the host:
// the guest's checked spot from the same point, facing and rays; the guest: the point, where the host stands); else
// beside our Frank, as before (P2SpawnOf).
inline bool ArrivalPending(bool guest, bool exitHere, bool visitOpen, uint32_t sinceExitMs)
{
    return guest && exitHere && visitOpen && sinceExitMs < kArrivalMs;
}
enum class P2Spawn : uint8_t { Beside, Partner, GuestSpot, HostPoint };
inline P2Spawn P2SpawnOf(bool connected, bool host, bool partnerPosHere, bool arrivalHere)
{
    if (!connected) return P2Spawn::Beside;
    if (partnerPosHere) return P2Spawn::Partner;
    if (!arrivalHere) return P2Spawn::Beside;
    return host ? P2Spawn::GuestSpot : P2Spawn::HostPoint;
}
// --- the guest's Frank lost under the map: back to the host (the owner, 12-10: "stuck or outside the map") ---
// The game has no kill plane for a Frank: one out of the world falls on (10-20: three minutes; 11-12 behind the gun
// shop's wall), and gt+0x8AE0 holds his last gameplay frame's position, his fall included (0x140204D40), so nothing of
// the game's puts him back. The test is the game's own fall action (mode 0 action 9, rno 00010900) held for
// kLostFallMs without a break, and the game's collision (the get-out's ray, mask 0x100) finding nothing under him within
// kLostRayCm: no floor of the area below him. A fall onto a lower floor of the area ends long before kLostFallMs (12-10:
// 0.25-0.4 s for 1.9 m in North Plaza; 2 s in the tunnel, the test companion lifting him), and a ray from above an
// area's floor ends on it.
constexpr uint32_t kLostFallMs = 4000;
constexpr float    kLostRayCm = 10000.0f;
inline bool LostUnderMap(bool falling, uint32_t fallMs, bool floorBelow)
{
    return falling && fallMs >= kLostFallMs && !floorBelow;
}
// Each exit is taken by one arrival (its stamp, g_lastExitMs, against the one used): an event's area change after it
// leaves g_lastExit as it was and must not take it (review-3 finding 3).
inline bool ArrivalTakesExit(bool haveExit, uint32_t exitStamp, uint32_t usedStamp)
{
    return haveExit && exitStamp != usedStamp;
}
// The wall ray's and the far floor ray's reach for a spot `cm` ahead: a body radius past it (kArrivalWallCm for the
// arrival's kArrivalAheadCm).
inline float SpotEdgeCm(float cm) { return cm + kBodyRadiusCm; }

// --- the test companion's follow (development builds: the test guest, [Test] Companion=1) ---
// Test 57 (12-10): its glide and warp aimed 150 cm out from the host's Frank at the host's height with no wall or floor
// test, and left the guest's Frank 1.9-2.9 m below the host's floor seven times (the 3-D distance stayed under the
// glide's stuck test). Its target is now a checked spot (drcoop.cpp CheckedSpot, the arrival's rays): kCompanionKeepCm
// out from the host on our side, else the arrival's spot kArrivalAheadCm in front of him, else his own point; checked
// again every kCompanionCheckMs and moved with him in between. A warp: over kCompanionFarCm away, no 50 cm closer in
// kCompanionStuckMs while over kCompanionNearCm away, or more than kCompanionLevelCm above or below the target for
// kCompanionLevelMs (another floor: a glide does not climb through one).
constexpr float    kCompanionKeepCm = 150.0f, kCompanionFarCm = 1500.0f, kCompanionNearCm = 300.0f,
                   kCompanionLevelCm = 120.0f, kCompanionGlideCm = 60.0f;
constexpr uint32_t kCompanionStuckMs = 3000, kCompanionLevelMs = 1000, kCompanionCheckMs = 250;
enum class CompanionSpot : uint8_t { Side, Ahead, Point };
inline CompanionSpot CompanionSpotOf(bool sideFree, bool aheadFree)
{
    return sideFree ? CompanionSpot::Side : aheadFree ? CompanionSpot::Ahead : CompanionSpot::Point;
}
enum class CompanionMove : uint8_t { Stay, Glide, WarpFar, WarpStuck, WarpLevel };
inline bool CompanionOffLevel(float dyCm) { return fabsf(dyCm) > kCompanionLevelCm; }
inline CompanionMove CompanionMoveOf(float distCm, uint32_t noProgressMs, uint32_t offLevelMs)
{
    if (distCm > kCompanionFarCm) return CompanionMove::WarpFar;
    if (distCm > kCompanionNearCm && noProgressMs > kCompanionStuckMs) return CompanionMove::WarpStuck;
    if (offLevelMs >= kCompanionLevelMs) return CompanionMove::WarpLevel;
    return distCm > kCompanionGlideCm ? CompanionMove::Glide : CompanionMove::Stay;
}

// --- state steps of the driven tests (development builds: drcoop.cpp RunScript; the owner, 12-10) ---
// FLAG<hex> (read: *want -1) or FLAG<hex>_<0|1> (write): 1-3 hex digits, a flag under `bits`; false for anything else
// (FLAGSET / FLAGWATCH are not hex after FLAG).
inline bool ParseFlagStep(const char* s, uint32_t bits, uint32_t* flag, int* want)
{
    if (!s || (s[0] | 0x20) != 'f' || (s[1] | 0x20) != 'l' || (s[2] | 0x20) != 'a' || (s[3] | 0x20) != 'g') return false;
    const char* p = s + 4;
    uint32_t v = 0;
    int digits = 0;
    for (;; ++p) {
        const char c = *p;
        const int d = c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
        if (d < 0) break;
        if (++digits > 3) return false;
        v = v * 16 + static_cast<uint32_t>(d);
    }
    if (!digits || v >= bits) return false;
    if (!*p) {
        *want = -1;
    } else if (p[0] == '_' && (p[1] == '0' || p[1] == '1') && !p[2]) {
        *want = p[1] - '0';
    } else {
        return false;
    }
    *flag = v;
    return true;
}
// STAGE (read: *n 0xFFFFFFFF) or STAGE<n>, n under kStageFailed (from 1000 up the story has failed: drcoop.cpp kGtStage).
constexpr uint32_t kStageFailed = 1000;
inline bool ParseStageStep(const char* s, uint32_t* n)
{
    if (!s || (s[0] | 0x20) != 's' || (s[1] | 0x20) != 't' || (s[2] | 0x20) != 'a' || (s[3] | 0x20) != 'g' ||
        (s[4] | 0x20) != 'e')
        return false;
    if (!s[5]) {
        *n = 0xFFFFFFFF;
        return true;
    }
    uint32_t v = 0;
    for (const char* p = s + 5; *p; ++p) {
        if (*p < '0' || *p > '9' || v >= kStageFailed) return false;
        v = v * 10 + static_cast<uint32_t>(*p - '0');
    }
    if (v >= kStageFailed) return false;
    *n = v;
    return true;
}
// GOTO<area>: the game's own arrival of one door into that area, as both games logged it ("exit from area X to Y entry
// 0: A x y z, B 0 yaw 0"), replayed from anywhere as the guest's catch-up does (drcoop.cpp FollowExit). Only these.
// (No text here: this file is in both builds, and the door names are a test tool's.)
struct GotoArrival {
    uint16_t area;
    float    at[3], yaw;
};
constexpr GotoArrival kGotoArrivals[] = {
    {0x11F, {14250.0f, 1400.0f, 25050.0f}, -3.000f},   // the helipad roof, from the Security Room's stairs (0x120)
    {0x200, {11680.0f, 0.0f, -3370.0f}, 1.330f},       // Paradise Plaza from Leisure Park's door (0x700): near Kent
    {0x500, {-18250.0f, 500.0f, -21300.0f}, -2.984f},  // Seon's from North Plaza's door (0x400): Steven
    {0x501, {4500.0f, 500.0f, -16500.0f}, 1.268f},     // Crislip's from North Plaza's walk-in (0x400): Cliff
    // (Meat Processing: the point is the tunnel door record's (areahits600 #1); no game logged this door, so the
    // facing is the record's own line from the door to the point, atan2(-22, -344))
    {0x601, {-24306.0f, -300.0f, -26290.0f}, -3.078f},  // from the tunnel's door (0x600): Larry
};
inline const GotoArrival* GotoArrivalOf(uint32_t area)
{
    for (const GotoArrival& g : kGotoArrivals)
        if (g.area == area) return &g;
    return nullptr;
}
// The game's zombie cap (sMain+0x21058, 500 from the game's init, its only write): read by the area fill
// (0x1400C0B97), the top-up (0x1400C0B17) and the despawn check (0x14027E0C9: a zombie ranked at or past it is
// removed, not killed). ZOMBIES0 sets 0; ZOMBIES1 puts back what ZOMBIES0 found (kZombieCapGame when none).
constexpr uint32_t kZombieCapGame = 500;
inline uint32_t ZombieCapBack(uint32_t saved) { return saved ? saved : kZombieCapGame; }

// --- the shared cutscene skip, whatever device presses it (item 64) ---
// Every cutscene step type checks the skip action 0x2F (Space; GetButtonPressed 0x1400291A0); the movie step
// (0x140308AC0) also stops on decide 0x2B or cancel 0x2C (0x1403094DA / 0x1403094E8), which a pad's A and B press: the
// guest's A skipped a cutscene at once, past the vote. A press of any of them at those sites is a vote.
constexpr uint32_t kSkipActionId = 0x2F, kDecideActionId = 0x2B, kCancelActionId = 0x2C;
inline bool SkipPressVotes(uint32_t action, bool movieStep)
{
    return action == kSkipActionId || (movieStep && (action == kDecideActionId || action == kCancelActionId));
}
// A movie step's decide or cancel while our pause menu is open is the menu's: no vote and no stop (review-3 finding 6;
// whether the movie step runs behind the menu was not established, so it is guarded).
inline bool MoviePressIsMenus(uint32_t action, bool movieStep, bool menuOpen)
{
    return movieStep && menuOpen && (action == kDecideActionId || action == kCancelActionId);
}

// --- the free camera (a filming tool, used by development builds only: drcoop.cpp FreeCamPadFrame, CamUpdateHook) ---
// O locks the view where it is while our Frank keeps the keyboard and mouse; L (while locked) flies it: the movement
// keys and the mouse drive the camera and our Frank stands. The game's own camera keeps running underneath, so the
// next O shows it again as it is by then.
enum class FreeCamMode : uint8_t { Off, Lock, Fly };

// Why a lock ends by itself (checked each frame, so the player is never left with a dead view).
enum class FreeCamOff : uint8_t { None, Mod, Load, Cutscene, Area, Frank, Camera };

// `play`: the game task in plain play (not a load, the title, a game over or an ending); `areaChanging`: the area
// unloading; `sameArea` / `sameFrank` / `sameCamera`: the area, our Frank and the game's view camera are those of the
// lock (for a new lock: present and usable).
inline FreeCamOff FreeCamOffWhy(bool modDead, bool play, bool cutscene, bool areaChanging, bool sameArea,
                                bool sameFrank, bool sameCamera)
{
    if (modDead) return FreeCamOff::Mod;
    if (!play) return FreeCamOff::Load;
    if (cutscene) return FreeCamOff::Cutscene;
    if (areaChanging || !sameArea) return FreeCamOff::Area;
    if (!sameFrank) return FreeCamOff::Frank;
    if (!sameCamera) return FreeCamOff::Camera;
    return FreeCamOff::None;
}

inline const char* FreeCamOffText(FreeCamOff w)
{
    switch (w) {
    case FreeCamOff::Mod: return "the mod stopped";
    case FreeCamOff::Load: return "a load or another game state";
    case FreeCamOff::Cutscene: return "a cutscene";
    case FreeCamOff::Area: return "an area change";
    case FreeCamOff::Frank: return "our Frank changed";
    case FreeCamOff::Camera: return "the game's camera changed";
    default: return "O";
    }
}

// The next mode: O toggles the lock (a new one only where it may start: `canLock`), L toggles flying while locked,
// and an off reason ends either mode at once (an O in that frame does not start a new lock).
inline FreeCamMode FreeCamNext(FreeCamMode m, bool oPressed, bool lPressed, FreeCamOff off, bool canLock)
{
    if (m != FreeCamMode::Off && off != FreeCamOff::None) return FreeCamMode::Off;
    if (oPressed) return m == FreeCamMode::Off && canLock ? FreeCamMode::Lock : FreeCamMode::Off;
    if (lPressed && m != FreeCamMode::Off) return m == FreeCamMode::Lock ? FreeCamMode::Fly : FreeCamMode::Lock;
    return m;
}

constexpr float kFreeCamSpeed = 400.0f;        // cm a second (numpad and fly keys)
constexpr float kFreeCamTurn = 1.0471976f;     // 60 degrees a second (arrows)
constexpr float kFreeCamZoom = 15.0f;          // field of view, degrees a second (numpad + / -)
constexpr float kFreeCamMouse = 0.0017453293f; // 0.1 degree a mouse count (fly)
constexpr float kFreeCamSlow = 0.25f;          // Shift held
constexpr float kFreeCamFast = 4.0f;           // Caps Lock held (not the mouse)
constexpr float kFreeCamEaseS = 0.25f;         // speeds reach 63 % of a new key's speed in this time
constexpr float kFreeCamMouseEaseS = 0.08f;    // the mouse turn is spread over this (polled ~30 times a second)
constexpr float kFreeCamPitchMax = 1.5f;       // radians (86 degrees): never straight up or down
constexpr float kFreeCamFovMin = 5.0f, kFreeCamFovMax = 120.0f, kFreeCamFovDefault = 50.0f;

// yaw 0 looks along +Z, yaw pi/2 along +X; pitch up is positive; fov in degrees (the camera's +0x34).
struct FreeCamPose {
    float eye[3];
    float yaw, pitch, fov;
};
// Eased speeds (forward / right / up cm/s, turn right / up rad/s, zoom deg/s) and the mouse turn still to come.
struct FreeCamMotion {
    float vel[3];
    float turn[2];
    float zoom;
    float mouse[2];
};
struct FreeCamInput {
    int8_t move[3];  // forward, right, up: -1, 0, 1
    int8_t turn[2];  // right, up
    int8_t zoom;     // +1 narrows the view (zooms in)
    float  mouse[2]; // counts this frame: x right, y down (DirectInput)
    bool   slow, fast;
};

inline float FreeCamWrap(float a)
{
    constexpr float kPi = 3.14159265f;
    while (a > kPi) a -= 2.0f * kPi;
    while (a <= -kPi) a += 2.0f * kPi;
    return a;
}

inline float FreeCamClamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

inline void FreeCamForward(const FreeCamPose& p, float* f)
{
    const float c = cosf(p.pitch);
    f[0] = sinf(p.yaw) * c;
    f[1] = sinf(p.pitch);
    f[2] = cosf(p.yaw) * c;
}

// Screen right (the game's camera is right-handed: forward x up).
inline void FreeCamRight(const FreeCamPose& p, float* r)
{
    r[0] = -cosf(p.yaw);
    r[1] = 0.0f;
    r[2] = sinf(p.yaw);
}

// The look-at the camera gets: 100 cm ahead of the eye.
inline void FreeCamTarget(const FreeCamPose& p, float* at)
{
    float f[3];
    FreeCamForward(p, f);
    for (int i = 0; i < 3; ++i) at[i] = p.eye[i] + f[i] * 100.0f;
}

// Turns the pose toward a point (the tracking shot); false (unchanged) when the point is at the eye.
inline bool FreeCamLookAt(FreeCamPose& p, const float* point)
{
    const float dx = point[0] - p.eye[0], dy = point[1] - p.eye[1], dz = point[2] - p.eye[2];
    const float flat = sqrtf(dx * dx + dz * dz);
    if (flat * flat + dy * dy < 1.0f) return false;
    p.yaw = atan2f(dx, dz);
    p.pitch = FreeCamClamp(atan2f(dy, flat), -kFreeCamPitchMax, kFreeCamPitchMax);
    return true;
}

// The pose of the game's camera (eye, look-at, field of view); false when it has no direction or no finite eye. A field
// of view outside 1-170 degrees (not what the game wrote) becomes the default.
inline bool FreeCamPoseFrom(const float* eye, const float* at, float fov, FreeCamPose* p)
{
    for (int i = 0; i < 3; ++i)
        if (!isfinite(eye[i]) || !isfinite(at[i])) return false;
    FreeCamPose q = {{eye[0], eye[1], eye[2]}, 0.0f, 0.0f, 0.0f};
    if (!FreeCamLookAt(q, at)) return false;
    q.fov = isfinite(fov) && fov > 1.0f && fov < 170.0f ? FreeCamClamp(fov, kFreeCamFovMin, kFreeCamFovMax)
                                                        : kFreeCamFovDefault;
    *p = q;
    return true;
}

inline float FreeCamEase(float dt, float tau) { return 1.0f - expf(-dt / tau); }

// One frame of movement: speeds ease toward what the keys ask (Shift a quarter, Caps Lock four times), the mouse turn
// is spread over a few frames, the eye moves along the view (forward includes the pitch), right, and straight up.
inline void FreeCamStep(FreeCamPose& p, FreeCamMotion& m, const FreeCamInput& in, float dt)
{
    if (!(dt > 0.0f)) return;  // (NaN too)
    if (dt > 0.1f) dt = 0.1f;
    const float k = in.slow ? kFreeCamSlow : in.fast ? kFreeCamFast : 1.0f;
    const float a = FreeCamEase(dt, kFreeCamEaseS);
    for (int i = 0; i < 3; ++i) m.vel[i] += (static_cast<float>(in.move[i]) * kFreeCamSpeed * k - m.vel[i]) * a;
    for (int i = 0; i < 2; ++i) m.turn[i] += (static_cast<float>(in.turn[i]) * kFreeCamTurn * k - m.turn[i]) * a;
    m.zoom += (static_cast<float>(in.zoom) * kFreeCamZoom * k - m.zoom) * a;
    const float km = k < 1.0f ? k : 1.0f;
    m.mouse[0] += in.mouse[0] * kFreeCamMouse * km;
    m.mouse[1] += in.mouse[1] * kFreeCamMouse * km;
    const float b = FreeCamEase(dt, kFreeCamMouseEaseS);
    const float mx = m.mouse[0] * b, my = m.mouse[1] * b;
    m.mouse[0] -= mx;
    m.mouse[1] -= my;
    p.yaw = FreeCamWrap(p.yaw - m.turn[0] * dt - mx);
    p.pitch = FreeCamClamp(p.pitch + m.turn[1] * dt - my, -kFreeCamPitchMax, kFreeCamPitchMax);
    p.fov = FreeCamClamp(p.fov - m.zoom * dt, kFreeCamFovMin, kFreeCamFovMax);
    float f[3], r[3];
    FreeCamForward(p, f);
    FreeCamRight(p, r);
    for (int i = 0; i < 3; ++i) p.eye[i] += (f[i] * m.vel[0] + r[i] * m.vel[1]) * dt;
    p.eye[1] += m.vel[2] * dt;
}

// Keys held from the game. `now` / `before`: sPad's key bytes (0x80 down) as the input job left them; `gate[k]`: the
// tool holds key k this frame; `hold[k]`: 0 free, 1 held from now, 2 held. A newly held key shows the game its release
// once (now cleared, before left), then nothing; a key still down when its hold ends stays hidden until it is let go,
// so no key sticks and none presses itself. `polled`: the input job read the keyboard this frame (on its other frames
// `now` holds what we left there, so it says nothing about the keys).
inline void FreeCamKeyGate(uint8_t* now, uint8_t* before, uint8_t* hold, const uint8_t* gate, size_t n, bool polled)
{
    for (size_t k = 0; k < n; ++k) {
        if (polled) {
            if (!(now[k] & 0x80)) hold[k] = 0;
            else if (gate[k] && !hold[k]) hold[k] = 1;  // (a held key stays held while down, gated or not)
        }
        if (hold[k] == 1) {
            now[k] = 0;
            hold[k] = 2;
        } else if (hold[k] == 2) {
            now[k] = before[k] = 0;
        }
    }
}

}  // namespace rules
