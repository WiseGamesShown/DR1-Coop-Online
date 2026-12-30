// Zombie sync P0's measuring logic that reads no game memory (drcoop.cpp reads the game's fields and passes them in), so
// tests/nettest.cpp checks it offline: the guest's check v2 (each copy's drawn-pose ring, and the verdict on a roster
// entry) and the host's census of zombie lives and its cull rules. notes/designs/zombie-sync-v3.md section 7. Also the
// host's zombie id passes and the guest's position between host samples (SamplePose), with its snap rules. And a shared
// pause's bookkeeping: the host-time stretches the host's world stood still, the play bits a hold owes, and the clock
// bit a menu or pop-up owes. And which survivors go through a door with a Frank, and which host pass the guest takes.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace zcheck {

inline float Dist2(const float* a, const float* b)
{
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

// --- check v2 (guest): where each host zombie's copy was drawn, by render time ---
// A sample is taken at frame start (what the last frame drew: +0x40, the draw and screen flags, rno, motion) and stamped
// with the render time that frame showed (a host time). A new slot opens once 30 ms have passed since the newest one
// opened; until then each frame overwrites the newest. So the newest always holds the last frame drawn, the older ones
// are about 30 ms apart or more, and 50 cover 1.5 s at any frame rate. (Measuring from the newest slot's own time, which
// each overwrite moves on, kept the ring at one sample above 33 fps.)
constexpr uint8_t kShown = 1, kAlive = 2, kOnScreen = 4;  // Drawn::flags
constexpr int     kRing = 50;
constexpr int32_t kSlotMs = 30;
struct Drawn {
    uint32_t rt;
    float    pos[3];
    uint16_t motion;
    uint8_t  mode, action;
    uint8_t  flags;
};
// One copy's ring (its samples are a Drawn[kRing] beside it); zeroed for each new copy.
struct Ring {
    uint8_t  head, n;  // the next slot, the fill
    bool     any;      // sampled since the copy began (firstRt is set)
    uint32_t openRt;   // when the newest slot opened
    uint32_t firstRt;  // the earliest render time the copy showed
};

// The slot for a sample at render time rt (its rt set; the caller fills the rest). A render time before the newest
// sample's (the copy's delay grew, or the clock estimate moved back) first drops the samples after it, so the ring stays
// in time order, and the slots are timed from it.
inline Drawn* Push(Drawn* ring, Ring& r, uint32_t rt)
{
    auto newest = [&]() -> Drawn& { return ring[(r.head + kRing - 1) % kRing]; };
    bool open = !r.n || static_cast<int32_t>(rt - r.openRt) >= kSlotMs;
    if (r.n && static_cast<int32_t>(rt - newest().rt) < 0) {
        do {
            r.head = static_cast<uint8_t>((r.head + kRing - 1) % kRing);
            --r.n;
        } while (r.n && static_cast<int32_t>(rt - newest().rt) < 0);
        open = !r.n || newest().rt != rt;  // (a sample of that very time stays, and takes this one)
        r.openRt = rt;
    }
    Drawn* slot;
    if (open) {
        slot = &ring[r.head];
        r.head = static_cast<uint8_t>((r.head + 1) % kRing);
        if (r.n < kRing) ++r.n;
        r.openRt = rt;
    } else {
        slot = &newest();
    }
    slot->rt = rt;
    if (!r.any || static_cast<int32_t>(rt - r.firstRt) < 0) r.firstRt = rt;
    r.any = true;
    return slot;
}

// The copy's drawn pose at render time t (interpolated) and the sample nearest it. False: not drawn up to t yet, or
// (*tooOld) t is before the ring's oldest sample.
inline bool At(const Drawn* ring, const Ring& r, uint32_t t, float* pos, const Drawn** nearest, bool* tooOld)
{
    *tooOld = false;
    const int n = r.n;
    auto at = [&](int k) -> const Drawn& { return ring[(r.head + kRing - n + k) % kRing]; };  // 0 = oldest
    if (!n || static_cast<int32_t>(at(n - 1).rt - t) < 0) return false;
    for (int k = n - 1; k > 0; --k) {
        const Drawn& a = at(k - 1);
        const Drawn& b = at(k);
        if (static_cast<int32_t>(t - a.rt) < 0 || static_cast<int32_t>(b.rt - t) < 0) continue;
        const float span = static_cast<float>(static_cast<int32_t>(b.rt - a.rt));
        const float u = span > 0.0f ? static_cast<float>(static_cast<int32_t>(t - a.rt)) / span : 1.0f;
        for (int j = 0; j < 3; ++j) pos[j] = a.pos[j] + (b.pos[j] - a.pos[j]) * u;
        *nearest = u < 0.5f ? &a : &b;
        return true;
    }
    if (at(0).rt == t) {
        memcpy(pos, at(0).pos, sizeof(at(0).pos));
        *nearest = &at(0);
        return true;
    }
    *tooOld = true;
    return false;
}

// Inside the view cone of a camera at eye looking at `at` (50 degrees, 100 m at most; null: no camera). It stands in for
// the screen test of a host zombie with no copy here.
inline bool InView(const float* eye, const float* at, const float* p)
{
    if (!eye || !at) return false;
    float d[3], v[3];
    for (int j = 0; j < 3; ++j) {
        d[j] = at[j] - eye[j];
        v[j] = p[j] - eye[j];
    }
    const float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), vl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(dl > 1.0f) || !(vl > 1.0f) || vl > 10000.0f) return false;
    return d[0] * v[0] + d[1] * v[1] + d[2] * v[2] >= 0.6428f * dl * vl;  // cos 50 degrees
}

// A roster entry waiting for the check: the host's zombie at the roster's host time.
constexpr uint32_t kAgeUnitMs = 100;  // Entry::age (net::kRosterAgeUnitMs)
struct Entry {
    float    pos[3];
    uint32_t cls;
    uint16_t id, motion;
    int16_t  vital;
    uint8_t  gen, mode, action, age, look;
};

// The check's 5 s window (the zsync line).
constexpr int kSnapCauses = 5;  // Window::snapCause (SnapCause)
struct Worst {
    float    err, host[3], ours[3];
    uint32_t cls;
    uint16_t id;
    uint8_t  gen, hostMode, hostAction, ourMode, ourAction;
};
constexpr int kErrs = 4096;
struct Window {
    uint32_t startMs;
    uint32_t rosters, inR, present, inPlace, missing, screenOnly;
    uint32_t farN, farOk, young, unchecked;
    uint32_t lookN, lookOk, motionOk;
    uint32_t ghosts, ghostOverMax, snaps, bindSnaps, popIns, popLate;
    uint32_t snapCause[kSnapCauses];  // the snaps by SnapCause
    float    extrasSum, errMax;
    uint32_t errN, errSeen, errRng;
    float    errs[kErrs];  // R and present: the errors (a uniform sample once full)
    Worst    worst[3];     // the largest, largest first
};

inline void NoteErr(Window& w, float err, const Entry& e, const float* ours, const Drawn& s)
{
    if (w.errN < static_cast<uint32_t>(kErrs)) {
        w.errs[w.errN++] = err;
    } else {
        w.errRng = w.errRng * 1664525u + 1013904223u;
        const uint32_t j = w.errRng % (w.errSeen + 1);
        if (j < static_cast<uint32_t>(kErrs)) w.errs[j] = err;
    }
    ++w.errSeen;
    if (err > w.errMax) w.errMax = err;
    int at = 3;
    while (at > 0 && err > w.worst[at - 1].err) --at;
    if (at == 3) return;
    for (int k = 2; k > at; --k) w.worst[k] = w.worst[k - 1];
    Worst& x = w.worst[at];
    x.err = err;
    memcpy(x.host, e.pos, sizeof(x.host));
    memcpy(x.ours, ours, sizeof(x.ours));
    x.cls = e.cls;
    x.id = e.id;
    x.gen = e.gen;
    x.hostMode = e.mode;
    x.hostAction = e.action;
    x.ourMode = s.mode;
    x.ourAction = s.action;
}

// Our copy of an entry's life, when one plays it here.
struct Copy {
    const Drawn* ring;
    const Ring*  r;
    bool         earlier;  // an earlier copy played this life, and was drawn (its samples went with it)
    uint8_t      look;     // the copy's LookHash
};
// Our side when an entry is checked.
struct Viewer {
    const float* our;  // our Frank's position (null: none)
    const float* eye;  // our camera's eye and look-at (null: none)
    const float* at;
    uint32_t     rt0;  // our base render time (a host zombie with no copy here waits for it)
};

// R: at least 0.5 s old, and within 50 m of our Frank or on our screen. In place: within 50 cm (far ones: 2 m).
constexpr uint32_t kYoungMs = 500;
constexpr float    kNearCm = 5000.0f, kInPlaceCm = 50.0f, kFarOkCm = 200.0f;

// One roster entry at host time t: 0 = not yet (our view of it has not shown t), 1 = done (counted in w).
inline int Check(Window& w, uint32_t t, const Entry& e, const Copy* c, const Viewer& v, bool timedOut)
{
    float pos[3] = {};
    const Drawn* s = nullptr;
    if (c && c->r->n) {
        bool tooOld = false;
        if (!At(c->ring, *c->r, t, pos, &s, &tooOld)) {
            if (!tooOld && !timedOut) return 0;
            // t before the ring: what showed it is unknown (the ring moved on, or an earlier copy played it then), unless
            // this is the life's only copy and it was first drawn after t: nothing of ours showed it (as with no copy).
            if (!tooOld || c->earlier || static_cast<int32_t>(t - c->r->firstRt) >= 0) {
                ++w.unchecked;
                return 1;
            }
        }
    } else if (!timedOut && (c || static_cast<int32_t>(v.rt0 - t) < 0)) {
        return 0;  // (bound just now: its first drawn frame is next; or our view has not reached t)
    }
    if (e.age * kAgeUnitMs < kYoungMs) {
        ++w.young;
        return 1;
    }
    const bool present = s && (s->flags & kShown);
    const bool nearUs = v.our && Dist2(e.pos, v.our) <= kNearCm * kNearCm;
    const bool screen = s ? (s->flags & kOnScreen) != 0 : InView(v.eye, v.at, e.pos);
    const bool aliveMatch = present && ((s->flags & kAlive) != 0) == (e.vital > 0);
    const float err = present ? sqrtf(Dist2(pos, e.pos)) : 0.0f;
    if (!nearUs && !screen) {  // outside R: far, at 2 m
        ++w.farN;
        if (aliveMatch && err <= kFarOkCm) ++w.farOk;
        return 1;
    }
    ++w.inR;
    if (!nearUs) ++w.screenOnly;
    if (!present) {
        ++w.missing;
        return 1;
    }
    ++w.present;
    if (err <= kInPlaceCm && aliveMatch && s->mode == e.mode && s->action == e.action) ++w.inPlace;
    NoteErr(w, err, e, pos, *s);
    ++w.lookN;
    if (c && c->look == e.look) ++w.lookOk;
    if (s->motion == e.motion) ++w.motionOk;
    return 1;
}

// --- the host's zombie lives ---
// The census tracks the zombie list by pointer, every gameplay frame. A pointer new to the list, the same block with
// another vtable, one back in its appear action (mode 4), or one the spawner reused, is a new life; one gone from the list
// left. Outside gameplay the table is dropped, and the next census is a baseline: no births counted, ages from then.
constexpr uint32_t kLifeSlots = 4096;  // a power of two over the list's cap
constexpr uint32_t kLifeCap = 3200;    // the zombie list's cap (sZombieManager)
constexpr uint32_t kSpawnBirths = 512;
constexpr uint8_t  kAppearMode = 4;
constexpr uint8_t  kPathRespawn = 1, kPathFill = 2, kPathOther = 3;  // a spawner birth's caller
struct Life {
    const void* z;       // (only compared, never read)
    uintptr_t   vt;      // its vtable (class) when last listed
    uint32_t    bornMs;
    uint32_t    seen;    // the census that last listed it
    uint8_t     mode;    // its rno mode then
    bool        reborn;  // the spawner added a zombie at this address since: a new life
};
struct SpawnBirth {
    const void* z;
    uint8_t     path;
};
struct Listed {  // a zombie the list holds now
    const void* z;
    uintptr_t   vt;
    uint8_t     mode;
};
struct Census {
    Life       life[2][kLifeSlots];
    uint16_t   used[2][kLifeCap];  // the slots each table filled (cleared before it is built again)
    uint32_t   usedN[2];
    int        cur;       // the table the last census built
    uint32_t   censuses;  // (0: no table yet)
    bool       valid;     // the last census ran in gameplay (its table describes the list now)
    SpawnBirth births[kSpawnBirths];  // the spawner's newest births, not yet found by the census
    uint32_t   birthN;
    // Since the report (ClearCounts): births by path (the spawner's when it made them, the others' when the census found
    // them), new lives found, lives that left (after <= 0.5 s), culled lives by age (<= 0.5 s, <= 2 s, <= 10 s, longer).
    uint32_t   bornRespawn, bornFill, bornOther;
    uint32_t   born, left, leftYoung;
    uint32_t   cullAge[4];
    uint32_t   live;  // zombies listed at the last census
};

inline uint32_t LifeSlot(const void* z)
{
    return (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(z) >> 4) * 0x9E3779B1u) >> 20;  // 12 bits
}

inline const Life* FindLife(const Census& c, int table, const void* z)
{
    if (!z) return nullptr;
    for (uint32_t h = LifeSlot(z), k = 0; k < kLifeSlots; ++k, h = (h + 1) & (kLifeSlots - 1)) {
        const Life& e = c.life[table][h];
        if (e.z == z) return &e;
        if (!e.z) return nullptr;
    }
    return nullptr;
}
inline Life* FindLife(Census& c, int table, const void* z)
{
    return const_cast<Life*>(FindLife(static_cast<const Census&>(c), table, z));
}

// When the census first listed this zombie's life (0: not known).
inline uint32_t BornMs(const Census& c, const void* z)
{
    if (!c.valid || !c.censuses) return 0;
    const Life* e = FindLife(c, c.cur, z);
    return e ? e->bornMs : 0;
}

inline int AgeBucket(uint32_t ms) { return ms <= 500 ? 0 : ms <= 2000 ? 1 : ms <= 10000 ? 2 : 3; }

inline void ClearCounts(Census& c)
{
    c.bornRespawn = c.bornFill = c.bornOther = c.born = c.left = c.leftYoung = 0;
    memset(c.cullAge, 0, sizeof(c.cullAge));
}

// The spawner added z (path: its caller). A block the list still shows holds a new life now.
inline void SpawnerBirth(Census& c, const void* z, uint8_t path)
{
    ++(path == kPathRespawn ? c.bornRespawn : path == kPathFill ? c.bornFill : c.bornOther);
    c.births[c.birthN++ % kSpawnBirths] = {z, path};
    if (c.censuses)
        if (Life* e = FindLife(c, c.cur, z)) e->reborn = true;
}

inline void NoteLeft(Census& c, uint32_t livedMs)
{
    ++c.left;
    if (livedMs <= 500) ++c.leftYoung;
}

// A new life the census found: the spawner's (counted when it was made) or another path's.
inline void NoteNewLife(Census& c, const void* z)
{
    ++c.born;
    const uint32_t n = c.birthN < kSpawnBirths ? c.birthN : kSpawnBirths;
    for (uint32_t i = 0; i < n; ++i) {
        SpawnBirth& b = c.births[(c.birthN - 1 - i) % kSpawnBirths];
        if (b.z == z) {
            b.z = nullptr;  // (found: not matched again)
            return;
        }
    }
    ++c.bornOther;
}

// One census at `now`. list: the zombies listed now (null: not a gameplay frame). culled: the zombies the cull check
// removed since the last census (their lives are in the last table; ones it never listed are left out).
inline void Run(Census& c, uint32_t now, const Listed* list, uint32_t n, const void* const* culled, uint32_t culledN)
{
    const int prev = c.cur, cur = 1 - prev;
    for (uint32_t i = 0; c.valid && i < culledN; ++i)
        if (const Life* e = FindLife(static_cast<const Census&>(c), prev, culled[i])) ++c.cullAge[AgeBucket(now - e->bornMs)];
    for (uint32_t i = 0; i < c.usedN[cur]; ++i) c.life[cur][c.used[cur][i]].z = nullptr;
    c.usedN[cur] = 0;
    if (!list) {
        c.valid = false;
        c.live = 0;
        return;
    }
    const bool compare = c.valid;  // (else this census is the baseline)
    if (!compare) {  // (the spawner's births so far are in the baseline, or gone with the area)
        memset(c.births, 0, sizeof(c.births));
        c.birthN = 0;
    }
    const uint32_t census = ++c.censuses;
    uint32_t live = 0;
    for (uint32_t k = 0; k < n; ++k) {
        const Listed& l = list[k];
        if (!l.z) continue;
        ++live;
        Life* old = compare ? FindLife(c, prev, l.z) : nullptr;
        uint32_t born = now;
        if (old && old->vt == l.vt && !old->reborn && !(l.mode == kAppearMode && old->mode != kAppearMode)) {
            born = old->bornMs;
            old->seen = census;
        } else if (compare) {
            if (old) {  // the block's last life ended; the spawner counted a reborn one already
                old->seen = census;
                NoteLeft(c, now - old->bornMs);
                if (old->reborn) {
                    ++c.born;
                    for (SpawnBirth& b : c.births)
                        if (b.z == l.z) b.z = nullptr;
                } else {
                    NoteNewLife(c, l.z);
                }
            } else {
                NoteNewLife(c, l.z);
            }
        }
        uint32_t h = LifeSlot(l.z);
        while (c.life[cur][h].z && c.life[cur][h].z != l.z) h = (h + 1) & (kLifeSlots - 1);
        if (!c.life[cur][h].z && c.usedN[cur] < kLifeCap) {
            c.life[cur][h] = {l.z, l.vt, born, census, l.mode, false};
            c.used[cur][c.usedN[cur]++] = static_cast<uint16_t>(h);
        }
    }
    for (uint32_t i = 0; compare && i < c.usedN[prev]; ++i) {  // listed last time, not now: left
        const Life& e = c.life[prev][c.used[prev][i]];
        if (e.z && e.seen != census) NoteLeft(c, now - e.bornMs);
    }
    c.cur = cur;
    c.valid = true;
    c.live = live;
}

// Which of the cull check's rules (0x14027E050) removed a zombie, re-checked in its order: another layout (+0x1390
// against sSMManager+0x50), its rank past the global cap (+0x16C0 against sMain+0x21058), over 50 m away (+0x1614, from
// the camera) and outside its Frank's 110-degree cone (outsideCone(): the game's cone test, asked only then), else over
// 10 m away in a space that is off. currentLayout, cap: null when not known.
enum class Cull : uint8_t { Layout, Cap, Far, Space };
template <class OutsideCone>
inline Cull CullRule(int32_t layout, const int32_t* currentLayout, uint32_t rank, const uint32_t* cap, float refDist,
                     OutsideCone outsideCone)
{
    if (layout >= 0 && currentLayout && layout != *currentLayout) return Cull::Layout;
    if (cap && rank >= *cap) return Cull::Cap;
    if (refDist > 5000.0f && outsideCone()) return Cull::Far;
    return Cull::Space;
}

// --- the host's zombie ids (AssignZombieIds) ---
// An id stays with a zombie while the list shows its pointer; an id is given out again only after it ended. The game can
// build a new zombie in the block of one it just removed (Leisure Park culls and respawns 17-25 a second): when both
// happen between two id passes the pointer cannot tell the lives apart, and the new zombie took the old one's id and
// generation, so its copy on the guest flew from the old zombie's place to the new one's (11-10, up to 240 m). The
// spawner's births now mark the id their block still holds (newLife), and the next pass ends that id and gives the new
// life a new one.
constexpr uint16_t kIds = 4096;  // net::kMaxZombieId (ids 1..4095)
constexpr uint32_t kIdHash = 8192;
struct IdPass {  // one pass's tables; only the cursor carries over
    bool        seen[kIds];
    const void* hk[kIdHash];  // pointer -> id (open addressing, rebuilt each pass)
    uint16_t    hv[kIdHash];
    uint16_t    cursor;       // where the search for a free id goes on
};

// The id whose pointer is z (0: none).
template <class T> inline uint16_t HeldId(T* const* idPtr, const void* z)
{
    for (uint16_t id = 1; z && id < kIds; ++id)
        if (idPtr[id] == z) return id;
    return 0;
}

// One pass over the zombie list: ids[k] for list[k] (0: null, or no id free). idPtr and gen: each id's pointer (null:
// free) and generation (times given out); newLife: the ids whose block the spawner filled again since the last pass
// (cleared here). ended(id, k): id's life is over, k >= 0: list[k] is a new life in its block, k < 0: its pointer left
// the list. began(id, k, was): id is given to list[k] (was: the id that block held until now, else 0). An id that ends in
// a pass is not given out again in the same pass.
template <class T, class Ended, class Began>
inline void AssignIds(IdPass& s, T** idPtr, uint8_t* gen, bool* newLife, T* const* list, uint32_t n, uint16_t* ids,
                      Ended ended, Began began)
{
    auto slot = [](const void* z) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(z) >> 4) & (kIdHash - 1); };
    if (!s.cursor) s.cursor = 1;
    memset(s.seen, 0, sizeof(s.seen));
    memset(s.hk, 0, sizeof(s.hk));
    for (uint16_t id = 1; id < kIds; ++id) {
        if (!idPtr[id]) continue;
        uint32_t h = slot(idPtr[id]);
        while (s.hk[h]) h = (h + 1) & (kIdHash - 1);
        s.hk[h] = idPtr[id];
        s.hv[h] = id;
    }
    for (uint32_t k = 0; k < n; ++k) {
        T* z = list[k];
        ids[k] = 0;
        if (!z) continue;
        uint32_t h = slot(z);
        while (s.hk[h] && s.hk[h] != z) h = (h + 1) & (kIdHash - 1);
        uint16_t id = s.hk[h] ? s.hv[h] : 0, was = 0;
        if (id && newLife[id]) {  // a new life in this block: the id it held ends here
            newLife[id] = false;
            idPtr[id] = nullptr;
            s.seen[id] = true;  // (not given out again in this pass, nor ended again below)
            s.hv[h] = 0;
            ended(id, static_cast<int>(k));
            was = id;
            id = 0;
        }
        if (!id) {
            for (int tries = 1; tries < kIds && !id; ++tries) {
                const uint16_t c = s.cursor;
                s.cursor = static_cast<uint16_t>(c + 1 >= kIds ? 1 : c + 1);
                if (!idPtr[c] && !s.seen[c]) id = c;
            }
            if (!id) continue;
            idPtr[id] = z;
            ++gen[id];
            if (s.hk[h] == z) s.hv[h] = id;  // (the list showing that block twice: both take the new id)
            began(id, k, was);
        }
        s.seen[id] = true;
        ids[k] = id;
    }
    for (uint16_t id = 1; id < kIds; ++id)
        if (!s.seen[id] && idPtr[id]) {  // left the list: free
            idPtr[id] = nullptr;
            ended(id, -1);
        }
    memset(newLife, 0, kIds * sizeof(bool));
}

// --- a copy's position between the host's samples (guest: SamplePose) ---
// Two samples over 3 m apart in an axis are a jump in the host's game (a teleport; until 11-11 also a new life under an
// old id), not a walk.
constexpr float kJumpCm = 300.0f;
inline bool Jump(const float* a, const float* b)
{
    return fabsf(b[0] - a[0]) > kJumpCm || fabsf(b[1] - a[1]) > kJumpCm || fabsf(b[2] - a[2]) > kJumpCm;
}

constexpr uint8_t kBefore = 1, kInterp = 2, kExtrap = 3;  // Pose::branch
struct Pose {
    int     a, b;      // the samples it is taken from (0 = oldest): from a toward b at u; a == b: a's alone
    float   u;
    uint8_t branch;    // kBefore: at or before the oldest sample; kInterp: between two; kExtrap: at or past the newest
    bool    extrap;    // past the newest sample
    bool    jump;      // between two samples that are a jump (not a snap)
    bool    nearJump;  // ... or the pair before or after them is one (SnapCause 0)
};

// The position at host time rt from n >= 1 samples at(k) (0 = oldest; each with .t, host time, and .pos), into pos.
// Between samples: a Hermite curve with Catmull-Rom tangents, none over a jump (no overshoot); past the newest: the last
// two samples' velocity for up to 250 ms (none in an axis at 8 m/s or more). cut (ZombieSmoothing 8): a jump is not
// flown: the position stays at the sample before it until rt reaches the one after, the segments beside it take their
// tangent from their own side only (Catmull-Rom took it across the jump: they swung 1.1-1.8 m a frame, 11-10 park), and
// a jump's velocity is not extrapolated (a 3-3.2 m jump over a 400 ms gap passes the 8 m/s guard).
template <class At> inline void PosePos(At at, int n, uint32_t rt, bool cut, float* pos, Pose& p)
{
    const int last = n - 1;
    p = {};
    if (static_cast<int32_t>(rt - at(0).t) <= 0) {  // before the oldest sample
        memcpy(pos, at(0).pos, 12);
        p.branch = kBefore;
        p.nearJump = n > 1 && Jump(at(0).pos, at(1).pos);
        return;
    }
    if (static_cast<int32_t>(rt - at(last).t) >= 0) {  // past the newest: extrapolate up to 250 ms
        const auto& b = at(last);
        p.a = p.b = last;
        p.branch = kExtrap;
        const float ahead = fminf(0.25f, static_cast<float>(rt - b.t) / 1000.0f);
        p.extrap = ahead > 0.0f;
        const bool jumped = last >= 1 && Jump(at(last - 1).pos, b.pos);
        p.nearJump = jumped || (last >= 2 && Jump(at(last - 2).pos, at(last - 1).pos));
        if (last >= 1 && b.t != at(last - 1).t && !(cut && jumped)) {
            const auto& a = at(last - 1);
            const float dt = static_cast<float>(b.t - a.t) / 1000.0f;
            for (int j = 0; j < 3; ++j) {
                const float v = (b.pos[j] - a.pos[j]) / dt;
                pos[j] = b.pos[j] + (fabsf(v) < 800.0f ? v * ahead : 0.0f);
            }
        } else {
            memcpy(pos, b.pos, 12);
        }
        return;
    }
    int k = 0;
    while (k < last - 1 && static_cast<int32_t>(rt - at(k + 1).t) >= 0) ++k;
    const auto& a = at(k);
    const auto& b = at(k + 1);
    const float span = static_cast<float>(b.t - a.t);
    const float u = span > 0.0f ? static_cast<float>(rt - a.t) / span : 1.0f;
    const auto& a0 = at(k > 0 ? k - 1 : k);
    const auto& b1 = at(k + 1 < last ? k + 2 : k + 1);
    const bool jumpA = Jump(a0.pos, a.pos), jumpAB = Jump(a.pos, b.pos), jumpB = Jump(b.pos, b1.pos);
    p.a = k;
    p.b = k + 1;
    p.u = u;
    p.branch = kInterp;
    p.jump = jumpAB;
    p.nearJump = jumpA || jumpAB || jumpB;
    if (cut && jumpAB) {  // a cut: the sample before the jump until rt reaches the one after
        memcpy(pos, a.pos, 12);
        p.b = k;
        p.u = 0.0f;
        return;
    }
    // Hermite: tangents from the neighbouring samples (Catmull-Rom), scaled to this span; with cut, a neighbour across a
    // jump is replaced by this segment's own end (a tangent from a to b).
    const auto& t0 = cut && jumpA ? a : a0;
    const auto& t1 = cut && jumpB ? b : b1;
    const float spanA = static_cast<float>(b.t - t0.t), spanB = static_cast<float>(t1.t - a.t);
    const float u2 = u * u, u3 = u2 * u;
    const float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
    for (int j = 0; j < 3; ++j) {
        float m0 = spanA > 0.0f ? (b.pos[j] - t0.pos[j]) / spanA * span : b.pos[j] - a.pos[j];
        float m1 = spanB > 0.0f ? (t1.pos[j] - a.pos[j]) / spanB * span : b.pos[j] - a.pos[j];
        if (fabsf(b.pos[j] - a.pos[j]) > kJumpCm) m0 = m1 = 0.0f;  // a jump: no overshoot
        pos[j] = h00 * a.pos[j] + h10 * m0 + h01 * b.pos[j] + h11 * m1;
    }
}

// Whether rt passed a jump's later sample, either way, between two frames' render times t0 and t1: with cut, the frame
// that did moved the copy the jump's length (its landing, not a snap). n samples at(k), as PosePos.
template <class At> inline bool CutBetween(At at, int n, uint32_t t0, uint32_t t1)
{
    const bool fwd = static_cast<int32_t>(t1 - t0) >= 0;
    const uint32_t lo = fwd ? t0 : t1, hi = fwd ? t1 : t0;
    for (int k = 1; k < n; ++k) {
        const uint32_t t = at(k).t;
        if (static_cast<int32_t>(t - lo) > 0 && static_cast<int32_t>(t - hi) <= 0 && Jump(at(k - 1).pos, at(k).pos))
            return true;
    }
    return false;
}

// What a frame placed a copy with (kept for the frame after: ZsyncSample judges the move between two placed frames).
struct SnapFrame {
    uint8_t  branch;    // Pose::branch
    bool     nearJump;  // Pose::nearJump
    uint8_t  samples;   // the track's samples then
    uint16_t delayMs;   // its render delay
    uint32_t ms;        // our clock
};
// Why a copy moved over 1 m in a frame (now: that frame; before: the one before), the first that fits: 0 next to a host
// jump (its segment, the one before or the one after is a jump), 1 young (under 4 samples, or extrapolated the frame
// before and between samples now), 2 its delay moved over 30 ms, 3 the frame took over 100 ms, 4 none of these.
inline int SnapCause(const SnapFrame& now, const SnapFrame& before)
{
    if (now.nearJump) return 0;
    if (now.samples < 4 || (before.branch == kExtrap && now.branch == kInterp)) return 1;
    const int dd = static_cast<int>(now.delayMs) - static_cast<int>(before.delayMs);
    if (dd > 30 || dd < -30) return 2;
    if (now.ms - before.ms > 100) return 3;
    return 4;
}

// --- the host's world held still (guest): a shared pause, the host's own or its hold for ours ---
// The host sends its zombies all through a pause, a state once a second, each with the frame its held game shows. The
// guest keeps the host-time stretches the host's world stood still, so a copy's animation is not run on through them.
struct Frozen {
    uint32_t from, to;  // host time, [from, to)
    bool     set;
    bool     open;      // still held: to is not known yet (the stretch runs up to any later time)
};
constexpr int kFrozen = 2;  // the newest first (a far copy is shown up to 2.5 s in the past: the one before can matter)

// The host's world started (frozen) or stopped being held at host time t. An end before the start (the clock estimate
// moved back) leaves an empty stretch.
inline void FrozenEdge(Frozen* f, bool frozen, uint32_t t)
{
    if (frozen) {
        for (int k = kFrozen - 1; k > 0; --k) f[k] = f[k - 1];
        f[0] = {t, t, true, true};
    } else if (f[0].set && f[0].open) {
        f[0].open = false;
        f[0].to = static_cast<int32_t>(t - f[0].from) > 0 ? t : f[0].from;
    }
}

// Whether the host's world stood still at host time t.
inline bool InFrozen(const Frozen* f, uint32_t t)
{
    for (int k = 0; k < kFrozen; ++k)
        if (f[k].set && static_cast<int32_t>(t - f[k].from) >= 0 && (f[k].open || static_cast<int32_t>(t - f[k].to) < 0))
            return true;
    return false;
}

// Host time from t0 to t1 (negative when t1 is earlier) that the host's game ran: the held stretches left out.
inline int32_t RunningMs(const Frozen* f, uint32_t t0, uint32_t t1)
{
    const int32_t span = static_cast<int32_t>(t1 - t0);
    if (span == INT32_MIN) return span;  // (half the clock apart: no turning round, the partner's clock is his to send)
    if (span < 0) return -RunningMs(f, t1, t0);
    int32_t ms = span;
    for (int k = 0; k < kFrozen; ++k) {
        if (!f[k].set) continue;
        const int32_t a = static_cast<int32_t>(f[k].from - t0);
        const int32_t b = f[k].open ? span : static_cast<int32_t>(f[k].to - t0);
        const int32_t lo = a > 0 ? a : 0, hi = b < span ? b : span;
        if (hi > lo) ms -= hi - lo;
    }
    return ms;
}

// --- the play bits a partner's pause hold changes (both roles; drcoop.cpp HoldPlayBits) ---
// sMain+0x203AC: kPlayClock (the game clock runs only while it is set) and kPlayPaused (hold groups and more stand
// still). The hold takes what the game's own pause menu would, and puts back what it changed when it ends. Our own menu
// opened meanwhile saves the bits it finds (the hold's) and puts those back when it closes: a hold that ends under our
// menu owes its changes until the menu has closed (11-11: it forgot them there, and the host's clock stood still).
constexpr uint32_t kPlayClock = 0x40, kPlayPaused = 0x8000;
struct HoldBits {
    bool pausedSet;     // the hold set kPlayPaused
    bool clockCleared;  // the hold cleared kPlayClock
    bool owed;          // the hold ended under our menu: the above go back once it has closed
};
struct BitsChange {
    uint32_t set, clear;
};

// A frame of the hold (our menu not up): what it takes. It owns any change still owed from the hold before.
inline BitsChange HoldTake(HoldBits& h, uint32_t bits)
{
    BitsChange c = {0, 0};
    h.owed = false;
    if (!(bits & kPlayPaused)) {
        c.set |= kPlayPaused;
        h.pausedSet = true;
    }
    if (bits & kPlayClock) {
        c.clear |= kPlayClock;
        h.clockCleared = true;
    }
    return c;
}

inline BitsChange HoldGiveBack(HoldBits& h, uint32_t bits)
{
    BitsChange c = {0, 0};
    if (h.pausedSet && (bits & kPlayPaused)) c.clear |= kPlayPaused;
    if (h.clockCleared && !(bits & kPlayClock)) c.set |= kPlayClock;
    h = {};
    return c;
}

// The hold ends: what it changed goes back now, or once our menu (up now) has closed.
inline BitsChange HoldRelease(HoldBits& h, uint32_t bits, bool menuUp)
{
    if (!menuUp) return HoldGiveBack(h, bits);
    h.owed = h.pausedSet || h.clockCleared;
    return {0, 0};
}

// A frame with no hold: what an earlier hold owes goes back once our menu has closed.
inline BitsChange HoldOwed(HoldBits& h, uint32_t bits, bool menuUp)
{
    if (!h.owed || menuUp) return {0, 0};
    return HoldGiveBack(h, bits);
}

// The world changed (title, load, area unload): what is owed is dropped (true: something was). With clockOwed (an area
// change, not a title or a load, which set kPlayClock themselves) an owed clock bit is handed to the clock watch there.
inline bool HoldForget(HoldBits& h, bool* clockOwed = nullptr)
{
    if (!h.owed) return false;
    if (clockOwed && h.clockCleared) *clockOwed = true;
    h = {};
    return true;
}

// --- the clock bit a menu or pop-up owes (both roles; drcoop.cpp PauseFrame) ---
// The game's pause machine (0x1401FEF60) clears kPlayClock when a menu or pop-up opens (gt+0x184 0 -> 1, mode 3 only,
// 0x1401FF13C) and sets it again on the close only while game task mode is still 3 (0x1401FF22B, Set at 0x1401FF47F);
// area loads never set it. An exit or event taken under an open pop-up left the clock stopped for good (11-11 12:46 and
// 13:06: the bridge's exit under the host's case file). The watch notes whether the clock ran when the menu opened (or
// the partner's hold had taken it), owes it when the mode leaves 3 under the menu or the menu closes outside mode 3, and
// pays it at the first frame of plain gameplay with the menu closed, to the hold when one is on. A title or a load
// (modes 0, 8, 255) sets the clock itself: a debt is dropped there. Stages 800-830 keep it off (the tick, 0x14020023F).
struct ClockWatch {
    bool menuWas;      // gt+0x184 non-zero last frame
    bool clockWas;     // kPlayClock last frame
    bool clockAtOpen;  // the clock ran, or the hold had taken it, when the menu opened
    bool owed;         // kPlayClock is owed
};
struct ClockFrame {
    uint8_t  mode;       // game task mode
    bool     menu;       // gt+0x184 != 0
    bool     unloading;  // the area is unloading
    uint32_t bits;       // sMain+0x203AC
    uint32_t stage;      // gt+0x150
    bool     holdClock;  // the partner's hold has taken kPlayClock (HoldBits::clockCleared)
    bool     holding;    // the partner's hold is on
};
enum class ClockStep : uint8_t { None, Owed, Dropped, ToHold, Set };

inline bool TitleOrLoad(uint8_t mode) { return mode == 0 || mode == 8 || mode == 255; }

// One frame (after the hold's own bit changes): what to do. ToHold: set HoldBits::clockCleared (the hold's end sets the
// bit); Set: SetPlayBits(kPlayClock).
inline ClockStep ClockWatchFrame(ClockWatch& w, const ClockFrame& f)
{
    ClockStep step = ClockStep::None;
    const bool clock = (f.bits & kPlayClock) != 0;
    if (TitleOrLoad(f.mode)) {
        if (w.owed) step = ClockStep::Dropped;
        w = {f.menu, clock, false, false};
        return step;
    }
    if (f.menu && !w.menuWas) w.clockAtOpen = w.clockWas || f.holdClock;
    if (f.mode != 3 && (f.menu || w.menuWas) && w.clockAtOpen && !w.owed) {  // left 3 under it, or closed outside 3
        w.owed = true;
        step = ClockStep::Owed;
    }
    if (!f.menu) w.clockAtOpen = false;
    if (w.owed && f.mode == 3 && !f.menu && !f.unloading && !(f.stage >= 800 && f.stage <= 830)) {
        w.owed = false;
        if (!clock) step = f.holding ? ClockStep::ToHold : ClockStep::Set;
    }
    w.menuWas = f.menu;
    w.clockWas = clock || step == ClockStep::Set;
    return step;
}

// --- story events and zone hits (drcoop.cpp EventFrame, HitActionHook; protocol 52) ---
// When a game can start a story event: plain gameplay (mode 3, no freeze at sMain+0x78/+0x7C, no area change asked at
// gt+0x1B8, no unload), no menu or pop-up (gt+0x184, gt+0x182: the clock bit, ClockWatch), and none of RequestEvent's
// refusals (0x140306330: sMain+0x20E1C & 4 Infinity, play bit 0x8000 paused, the player's +0x12EC == 0). RequestEvent
// refuses without a trace, and a start refused was lost (11-11: the guest's case file list held 0x8000 when the host's
// event 8 came).
struct EventGate {
    uint8_t  mode;       // game task mode
    bool     held;       // sMain+0x78 / +0x7C
    bool     areaAsked;  // gt+0x1B8 != 0xFFFF
    bool     unloading;
    uint8_t  pause;      // gt+0x184
    uint8_t  reason;     // gt+0x182
    uint32_t playBits;   // sMain+0x203AC
    uint32_t gameMode;   // sMain+0x20E1C
    bool     frankOff;   // the player's +0x12EC is 0
};
// Why the game cannot take a story event now (null: it can).
inline const char* EventBlocked(const EventGate& g)
{
    if (g.mode != 3) return "not in gameplay";
    if (g.unloading) return "the area is unloading";
    if (g.areaAsked) return "an area change is under way";
    if (g.held) return "our world is held";
    if (g.pause || g.reason) return "a menu or pop-up is open";
    if (g.playBits & kPlayPaused) return "paused (play bit 0x8000)";
    if (g.gameMode & 4) return "Infinity mode";
    if (g.frankOff) return "our Frank cannot take it";
    return nullptr;
}

// A zone hit's SUCCESS mask (words of 32 flags, p+0x298): the flags local(i) keeps in each game stay in the mask; the
// others are story flags: their bits go into story (words, zeroed here) and the first max of them into out. Returns the
// story flag count (more than max: out holds max).
template <class Local>
inline int SplitHitFlags(const uint32_t* mask, int words, Local local, uint32_t* story, uint16_t* out, int max)
{
    int n = 0;
    for (int w = 0; w < words; ++w) {
        story[w] = 0;
        for (uint32_t m = mask[w]; m; m &= m - 1) {
            int b = 0;
            while (!((m >> b) & 1)) ++b;
            const int i = w * 32 + b;
            if (local(i)) continue;
            story[w] |= 1u << b;
            if (n < max) out[n] = static_cast<uint16_t>(i);
            ++n;
        }
    }
    return n;
}

// Adds flags to a list of at most max (no repeats). False: some did not fit.
inline bool AddFlags(uint16_t* flags, uint8_t& n, const uint16_t* add, int addN, int max)
{
    bool fit = true;
    for (int k = 0; k < addN; ++k) {
        bool have = false;
        for (int j = 0; j < n && !have; ++j) have = flags[j] == add[k];
        if (have) continue;
        if (n < max) flags[n++] = add[k];
        else fit = false;
    }
    return fit;
}

// Whether two flag lists hold the same flags.
inline bool SameFlags(const uint16_t* a, int an, const uint16_t* b, int bn)
{
    if (an != bn) return false;
    for (int k = 0; k < an; ++k) {
        bool have = false;
        for (int j = 0; j < bn && !have; ++j) have = b[j] == a[k];
        if (!have) return false;
    }
    return true;
}

// The guest's own start of a story event (a twin: a load rule, a chain inside an event; the host plays the same one).
// The host's start of that event is the same scene, not a second one, when the twin started within 30 s of the host's
// start reaching us (either first: the host's waits while ours plays), or ended less than 30 s ago (11-11: event 9's
// twin played 97 s, the host's start then waited past the old 60 s window from our start and played again).
constexpr uint32_t kTwinMs = 30000;
struct Twin {
    uint16_t id;
    bool     ended;
    uint32_t startMs, endMs;  // our clock; endMs: the first gameplay frame after it
};
inline bool TwinOf(const Twin& t, uint16_t id, uint32_t arrivedMs, uint32_t now)
{
    if (t.id != id) return false;
    const int32_t d = static_cast<int32_t>(t.startMs - arrivedMs);
    if (d > -static_cast<int32_t>(kTwinMs) && d < static_cast<int32_t>(kTwinMs)) return true;
    return t.ended && now - t.endMs < kTwinMs;
}

// --- our presses during a pause (drcoop.cpp NetFrame) ---
// While our world is held or paused our Frank acts on no button, so a press made then never reaches the partner's P2
// either: it is kept back until it is let go. A button already down when the pause began goes on as it was (dropping
// it and sending it again after made a new press in the partner's replay, one our Frank never saw).
struct PressGate {
    uint64_t prev;  // the actions down last frame
    uint64_t kept;  // pressed during a pause and still down: not sent
};

// A frame of our input (action bits): what is sent.
inline uint64_t PressGateFrame(PressGate& g, uint64_t actions, bool held)
{
    if (held) g.kept |= actions & ~g.prev;
    g.kept &= actions;
    g.prev = actions;
    return actions & ~g.kept;
}

// --- our presses our own game could not take (drcoop.cpp NetFrame, after PressGateFrame) ---
// The partner's P2 runs its own update on our replayed presses, so a press our Frank's game refused started an action
// there all the same (a jump or a swing in a hit reaction, a shot in a hand change). These are our Frank's states in which
// his game takes no press of a kind, each read from the game's code:
//   inputOff   the player's input lock: sMain+0x203B8 bit 0x400 or the player's +0x1534 timer. 0x1401F5950 (each update)
//              then sets all four off switches +0x13C8-+0x13CB and reads the sticks as 0.
//   scene      game task mode 7 (an event): his update starts nothing.
//   down       downed, bled out, or dead waiting for the host's outcome (he lies in a death action).
//   reaction   mode 2 with its cancel window shut. The mode-2 check 0x1401E2140 runs the selector (0x1401EDF60, mask
//              0x81A8226) only while 0x140131CF0(p, 1) holds: bit 0 of the motion's event bits +0x1F0. Its 27 handlers
//              (table 0x1411D8470) read no input and no stick.
//   zombieGrab mode 3 hold kind 3 (MobZombie). Host: the guest's P2 is never held (its game runs no grab on it), so
//              the struggle's stick wiggle and the keys a keyboard shares with the QTE ids (ATTACK, AIM, JUMP) only made
//              P2 run, swing and aim there: edges, levels and sticks. Guest: the host's game runs P2's grab itself, so
//              the QTE ids, the levels and the sticks go (GrabSync=0 frees P2 by them), but the busy edge ids (photo,
//              JUMP, ATTACK, watch) wait for their release as our own grab takes none of them: a JUMP left down from
//              the struggle jumped the host's P2 at the release (host 12:50:28.734).
//   interactOff, attackOff, callOff  the off switches +0x13C8 (INTERACT: doors, offers, talks, the selector),
//              +0x13C9 (ATTACK: the fire check, the item selectors' flags 0x1401EA520, the hold groups) and +0x13CA (CALL:
//              its three reads in 0x1401EBC20 and 0x1401E1F40). +0x13C9 comes from +0x1550 "no attacking or aiming here"
//              or story flag 0x20 clear (sMain+0x20F10), which is also when the aim chooser 0x1401E9C30 refuses AIM.
//   gunBlock   +0x1474 > 0 (4 frames after a hand change, 0x1401EDCB0) with a hip-fire gun in hand: the fire check
//              refuses every shot, and with a gun ATTACK does nothing else. (Its only reader in the player code.)
// Edge ids (a press starts something: the selector 0x1401EDF60 and its helpers read them with GetButtonPressed: INTERACT,
// the photo camera, JUMP, ATTACK, CALL, the watch, the radio, the map, the camera reset) pressed in such a state are kept
// back until let go, as PressGateFrame does. Level ids (read while held: the moves, AIM through IsOn(8) in 0x1401EA520,
// the special move) are masked while it lasts and come back after, as our Frank's own game reads them again then (AIM
// held through a reaction aims again after it). Ids already down when a state began go on as they were (no new press in
// the partner's replay). The QTE ids (0x23-0x26) are never masked here; INTERACT only in the whole-input states and by its
// own off switch (P2TalkPress checks P2's own state for the rest); CALL not in a reaction or a grab (the mode-2 interrupt
// entries take a CALL press in any reaction: 0x1401E1F40 ends the waypoint).
constexpr uint64_t OwnBit(int id) { return 1ull << id; }
constexpr uint64_t kOwnMoveIds = 0xFull;  // ids 0-3
constexpr uint64_t kOwnPlayEdge = OwnBit(6) | OwnBit(7) | OwnBit(9) | OwnBit(0xA) | OwnBit(0xB) | OwnBit(0xD) |
                                  OwnBit(0x12) | OwnBit(0x13) | OwnBit(0x15);
constexpr uint64_t kOwnPlayLevel = kOwnMoveIds | OwnBit(4) | OwnBit(5) | OwnBit(8) | OwnBit(0xC) |
                                   OwnBit(0x14);  // (with the edge ids: P2's play ids)
constexpr uint64_t kOwnBusyEdge = OwnBit(7) | OwnBit(9) | OwnBit(0xA) | OwnBit(0xD);
constexpr uint64_t kOwnBusyLevel = kOwnMoveIds | OwnBit(8) | OwnBit(0xC);
constexpr uint8_t  kOwnHoldMobZombie = 3;

// Our Frank as NetFrame reads him (last frame's update).
struct OwnState {
    uint8_t  mode, action;  // rno (mode 3: action = the hold kind)
    uint32_t events;        // +0x1F0
    bool     inputOff, scene, down, host;
    bool     interactOff, attackOff, callOff, gunBlock;
    bool     fedPress;  // INTERACT's press fed the downed partner and is hidden from our game (rules::FeedPressHidden)
};
// Why a mask applies (bits, for the log).
enum : uint32_t {
    kOwnInputOff = 1, kOwnScene = 2, kOwnDown = 4, kOwnReaction = 8, kOwnZombieGrab = 16, kOwnInteractOff = 32,
    kOwnAttackOff = 64, kOwnCallOff = 128, kOwnGunBlock = 256, kOwnReasons = 9
};
struct OwnMasks {
    uint64_t edge, level;
    bool     sticks;  // the move sticks read 0
    uint32_t why;
    uint64_t final;   // edge ids kept until let go however soon the state ends (OwnGateFrame)
};

inline OwnMasks OwnBlockMasks(const OwnState& s)
{
    OwnMasks m = {0, 0, false, 0, 0};
    if (s.inputOff) m.why |= kOwnInputOff;
    if (s.scene) m.why |= kOwnScene;
    if (s.down) m.why |= kOwnDown;
    if (s.mode == 2 && !(s.events & 1)) m.why |= kOwnReaction;
    if (s.mode == 3 && s.action == kOwnHoldMobZombie) m.why |= kOwnZombieGrab;
    if (s.interactOff) m.why |= kOwnInteractOff;
    if (s.attackOff) m.why |= kOwnAttackOff;
    if (s.callOff) m.why |= kOwnCallOff;
    if (s.gunBlock) m.why |= kOwnGunBlock;
    if (m.why & (kOwnInputOff | kOwnScene | kOwnDown)) {
        m.edge |= kOwnPlayEdge;
        m.level |= kOwnPlayLevel;
        m.sticks = true;
        m.final = kOwnPlayEdge;  // (the press itself may end these: a scene skipped, a sub-screen closed)
    }
    if (m.why & (kOwnReaction | kOwnZombieGrab)) {
        m.edge |= kOwnBusyEdge;
        if ((m.why & kOwnReaction) || s.host) {  // (a held guest: the edges only)
            m.level |= kOwnBusyLevel;
            m.sticks = true;
        }
    }
    if (m.why & kOwnInteractOff) m.edge |= OwnBit(6);
    if (m.why & kOwnAttackOff) {
        m.edge |= OwnBit(0xA);
        m.level |= OwnBit(8);
    }
    if (m.why & kOwnCallOff) m.edge |= OwnBit(0xB);
    if (m.why & kOwnGunBlock) m.edge |= OwnBit(0xA);
    if (s.fedPress) {  // (the feed's press: our game takes nothing else by it, so neither does the partner's P2)
        m.edge |= OwnBit(6);
        m.final |= OwnBit(6);
    }
    return m;
}

// A press reads "pressed" (0x1400291A0: on now, off at the poll before) on every frame until the next input poll, 1/30 s
// later. So an edge kept because of a state that ends before that poll is taken by our own game all the same (11-22
// review: mashing out of a reaction, the last tap before it ended swung or jumped here and never reached the partner).
// A kept edge whose state ends within kOwnEdgeHoldMs of its press is sent then, late; after that it waits for its
// release as before. Not while `frozen` (a pause: no mask then, but our Frank takes no press either), and never for an
// edge pressed in a scene, the input lock or downed (OwnMasks.final): the press itself can end those (Space skipping a
// scene, a key closing a sub-screen), and whether our game then acts on it is not known.
constexpr uint32_t kOwnEdgeHoldMs = 45;  // a poll interval and a frame
struct OwnGate {
    uint64_t prev;         // the actions down last frame (after PressGateFrame)
    uint64_t kept;         // edge ids pressed in a state and still down: not sent
    uint64_t pending;      // ... of those, the ones still within kOwnEdgeHoldMs of their press
    uint32_t pressMs[64];  // when each was pressed
};

// A frame of our input (action bits, after PressGateFrame) at `now` (ms): what is sent.
inline uint64_t OwnGateFrame(OwnGate& g, uint64_t actions, const OwnMasks& m, uint32_t now, bool frozen = false)
{
    const uint64_t fresh = actions & ~g.prev & m.edge;
    g.kept |= fresh;
    g.pending |= fresh & ~m.final;
    for (int i = 0; i < 64; ++i)
        if ((fresh >> i) & 1) g.pressMs[i] = now;
    g.kept &= actions;
    g.pending &= g.kept;
    for (int i = 0; i < 64; ++i) {
        const uint64_t bit = 1ull << i;
        if (!(g.pending & bit)) continue;
        if (now - g.pressMs[i] >= kOwnEdgeHoldMs) {
            g.pending &= ~bit;  // (our game's poll has moved on: kept until let go)
        } else if (!frozen && !(m.edge & bit)) {
            g.pending &= ~bit;  // (its state ended in time: our game takes it, so the partner's P2 does)
            g.kept &= ~bit;
        }
    }
    g.prev = actions;
    return actions & ~g.kept & ~m.level;
}

// --- survivors in tow through doors (drcoop.cpp DoorPassHook, ArrivalPassHook) ---
// The game's door pass (0x140089E70) moves a following survivor only when its record stands in the door's npc_areahit
// zone; in co-op the other player's Frank goes through every exit too, so the survivors walking with him were left
// behind. These rules add the survivors within 12 m (horizontal, under 3 m of height) of a leader who goes along.
constexpr uint8_t kLeadOurs = 1, kLeadP2 = 2;  // a survivor's leader in one game (0: none, the nearer Frank)
constexpr float   kTowCm = 1200.0f, kTowDyCm = 300.0f;

inline bool InTow(const float* survivor, const float* leader)
{
    const float dx = survivor[0] - leader[0], dz = survivor[2] - leader[2], dy = survivor[1] - leader[1];
    return dx * dx + dz * dz < kTowCm * kTowCm && dy > -kTowDyCm && dy < kTowDyCm;
}

// DR2 door rule (DoorRule=together, drcoop.cpp DoorUseHook): our own door action on a way out of the area (`door`) is
// refused unless the partner is in tow, as a survivor would be (InTow: 12 m across, under 3 m of height; the owner, 11-22:
// "they should have to be the same distance as the survivors do"; 5 m until then). Only with the rule on, the link up and
// the partner's Frank in our area (`present`); with him elsewhere the door goes, and the never-apart rules bring him.
inline bool DoorNeedsPartner(bool door, bool ruleOn, bool connected, bool present, const float* partner, const float* ours)
{
    return door && ruleOn && connected && present && !InTow(partner, ours);
}

// Whether our own way out of the area goes, for a use-button door (DoorUseHook) and a walk-in or drive-in zone
// (WalkInHook): Apart = the door rule above holds it; Passenger = our Frank sits in the partner's vehicle, whose driver's
// exit takes him (FollowExit, with the vehicle carried: TryFollowExit), so his own game never leads one, whatever the
// rule (his seat is in the zone too, and a lead of his own carries no vehicle).
enum class ExitHold : uint8_t { Goes, Apart, Passenger };
inline ExitHold WayOutHold(bool door, bool ruleOn, bool connected, bool present, const float* partner, const float* ours,
                           bool passenger)
{
    if (!door || !connected) return ExitHold::Goes;
    if (passenger) return ExitHold::Passenger;
    return DoorNeedsPartner(door, ruleOn, connected, present, partner, ours) ? ExitHold::Apart : ExitHold::Goes;
}

// A walk-in zone held this way fires again every frame our Frank stands in it (0x14005D6B0 keeps no entered state), so
// its refusals are taken as bursts: one begins at a refusal with none under way and ends kHoldGapMs after the last one
// (logged once at each end).
constexpr uint32_t kHoldGapMs = 1000;
struct HoldBurst {
    uint32_t sinceMs = 0;  // 0: none under way
    uint32_t lastMs = 0;
    uint32_t frames = 0;   // frames with a refusal
};
inline bool HoldBurstBegins(HoldBurst& b, uint32_t now)  // a frame with a refusal: true when it begins a burst
{
    const bool begins = b.sinceMs == 0;
    if (begins) {
        b.sinceMs = now ? now : 1;
        b.frames = 0;
    }
    b.lastMs = now ? now : 1;
    ++b.frames;
    return begins;
}
inline bool HoldBurstEnds(const HoldBurst& b, uint32_t now)  // a frame with none: true when the burst under way is over
{
    return b.sinceMs != 0 && now - b.lastMs >= kHoldGapMs;
}

// The pose a held walk-in puts its mover back to (HoldBackOf) is the mover's only if it was kept for the same one in this
// visit of the area: the same player object, on foot then and now, or at the wheel of the same vehicle (a Frank who got
// out inside the zone was kept in his seat: never put back there).
inline bool HoldSameMover(const void* keptFrank, const void* keptRide, uint16_t keptVisit, const void* frank,
                          const void* ride, uint16_t visit)
{
    return keptFrank == frank && keptRide == ride && keptVisit == visit;
}
// The kept pose lapses before a hit check (HitCheckHook) that does not follow one on the frame before: the game skips the
// check in a scene, a pull, a pause or a load (sMain+0x203AC, 0x14005D2BA-D2D6), and our Frank may have been moved
// since. It lapses with the link down too (nothing is held then: a reconnect starts with none).
inline bool KeptPoseLapses(uint64_t lastCheckFrame, uint64_t frame, bool connected)
{
    return !connected || frame != lastCheckFrame + 1;
}

// A walk-in the door rule holds stops its mover (our Frank, or the vehicle he drives) like a wall: nothing in the game
// pushes him out of the zone, and past it lies stage geometry no single player game lets him reach. He goes back to his
// pose from the last hit check that held nothing (`haveFree`, kept in this visit for this mover: `sameMover`,
// HoldSameMover) while he goes deeper into the zone than that pose (nearer its center, across). A check that
// held nothing does not prove he stood outside (its flag test failed, an earlier record passed first, or the records
// were skipped), so that pose may lie in the zone itself: moving away from the center he is never put back, and such a
// pose cannot pin him. Toward the partner (`partner`, null when not here) he is never put back either: the rule wants
// the two together, and the partner may stand inside or beyond the zone. Not put back either: no such pose, or it lies
// over kHoldBackReachCm from him (a teleport into the zone: no edge to stand at). Distances are across (no height).
constexpr float kHoldBackReachCm = 1000.0f;
enum class HoldBack : uint8_t { Back, Away, NoPose, Far };
inline HoldBack HoldBackOf(bool haveFree, bool sameMover, const float* at, const float* kept, const float* center,
                           const float* partner)
{
    if (!haveFree || !sameMover) return HoldBack::NoPose;
    if (Dist2(at, kept) > kHoldBackReachCm * kHoldBackReachCm) return HoldBack::Far;
    auto flat2 = [](const float* a, const float* b) {
        const float dx = a[0] - b[0], dz = a[2] - b[2];
        return dx * dx + dz * dz;
    };
    if (partner && flat2(at, partner) < flat2(kept, partner)) return HoldBack::Away;
    return flat2(at, center) < flat2(kept, center) ? HoldBack::Back : HoldBack::Away;
}

// The host's table names leaders by player (1 the host's Frank, 2 the guest's); each game by slot (ours, P2). The
// mapping is its own inverse.
inline uint8_t LeaderSlot(uint8_t byPlayer, bool host)
{
    if (byPlayer != 1 && byPlayer != 2) return 0;
    return host ? byPlayer : static_cast<uint8_t>(3 - byPlayer);
}

// Whether P2 goes through this area change with our Frank: the partner led it (we follow their exit for these two
// areas), or the partner is in the area we leave and our exit went to them (they follow it).
struct PartnerMove {
    bool led;
    bool inFrom;
    bool ourExitSent;
};
inline bool PartnerGoes(const PartnerMove& m) { return m.led || (m.inFrom && m.ourExitSent); }

// The leader a survivor goes with: the Frank carrying or supporting it, else its own, else the nearer Frank whose
// place is known (null: not known).
inline uint8_t PickLeader(uint8_t leader, bool p2Holds, bool oursHolds, const float* at, const float* ours, const float* p2)
{
    if (p2Holds) return kLeadP2;
    if (oursHolds) return kLeadOurs;
    if (leader == kLeadOurs || leader == kLeadP2) return leader;
    if (ours && p2) return Dist2(at, ours) <= Dist2(at, p2) ? kLeadOurs : kLeadP2;
    return ours ? kLeadOurs : p2 ? kLeadP2 : 0;
}

// Only a door change tows: our exit (sent) or the partner's we follow. A story event's area change sends no exit and
// follows none (WatchExits), and the game's pass alone decides it (11-12: event 0x88's jump b02 -> b03 took Isabela,
// following our Frank, into Brock's arena).
inline bool DoorChange(bool following, bool ourExitSent) { return following || ourExitSent; }

// Areas with no survivor data (notes/reference/areas.md: no npc_areahit, no NPC markers). A survivor carried into one
// is set up without its world: 11-12 Isabela's setup in 0xb03 built a uOm227 with no joints, and both PCs faulted in its
// force sphere's joint reads.
constexpr uint16_t kNoTowAreas[] = {0xB03};
inline bool NoTowArea(uint32_t area)
{
    for (uint16_t a : kNoTowAreas)
        if ((area & 0xFFF) == a) return true;
    return false;
}

// One following record (state 2 or 8, in the area we leave) after the game's pass.
enum class Tow : uint8_t { Game, StoryChange, NoSurvivorArea, DoorRule, Injured, LeaderStays, NoLeaderPos, TooFar, Comes };
struct TowCase {
    bool         carried;      // the game's pass took it (+0xD4)
    bool         storyChange;  // !DoorChange: the game's pass alone
    bool         noSurvivors;  // NoTowArea(to)
    bool         doorRule;     // 0x14008A1C0 keeps it here
    bool         injured;      // +0x98 bit 2 and +0xD0 0: hurt, and our Frank does not hold it
    bool         p2Holds;      // P2 carries or supports it
    uint8_t      leader;       // PickLeader's
    bool         partnerGoes;  // PartnerGoes
    const float* at;
    const float* leaderAt;     // null: not known
};
inline Tow TowDecide(const TowCase& c)
{
    if (c.carried) return Tow::Game;
    if (c.storyChange) return Tow::StoryChange;
    if (c.noSurvivors) return Tow::NoSurvivorArea;
    if (c.doorRule) return Tow::DoorRule;
    if (c.injured && !c.p2Holds) return Tow::Injured;
    if (c.leader == kLeadP2 && !c.partnerGoes) return Tow::LeaderStays;
    if (!c.leader || !c.leaderAt) return Tow::NoLeaderPos;
    return InTow(c.at, c.leaderAt) ? Tow::Comes : Tow::TooFar;
}

// Guest: the host's newest door pass, as its tables carry it (recvMs: our clock, when it first came).
struct HostPass {
    uint16_t from, to;
    uint32_t seq;  // 0: none
    uint32_t recvMs;
};
// The earliest arrival a host pass for our area change can have: the partner's exit we follow (2 s before it reached
// us: the table and the exit travel on different channels), our own exit (asked then), else 30 s ago.
inline uint32_t PassSince(bool following, uint32_t followRecvMs, bool ownExit, uint32_t ownExitMs, uint32_t now)
{
    if (following) return followRecvMs - 2000;
    if (ownExit) return ownExitMs;
    return now - 30000;
}
// Whether the host's pass is the one for our change from -> to: the same areas, not the one last written, and no
// older than the change (a pass for the same two areas from an earlier trip never counts).
inline bool HostPassFor(const HostPass& p, uint16_t from, uint16_t to, uint32_t lastApplied, uint32_t sinceMs)
{
    return p.seq != 0 && p.seq != lastApplied && p.from == from && p.to == to &&
           static_cast<int32_t>(p.recvMs - sinceMs) >= 0;
}

}  // namespace zcheck
