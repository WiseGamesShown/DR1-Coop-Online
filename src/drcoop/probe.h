// AnimProbe row formats ([Test] AnimProbe): one text line per row in DRCoop-probe.log, read by tools/animcheck.py.
// Pure functions so tests/nettest.cpp can check them against the same golden lines as the Python tests.
#pragma once
#include "../net/wire.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>

namespace probe {

constexpr int kVersion = 1;

// Field lists written into the file header (animcheck reads columns by these names).
constexpr const char* kFields1 = "#fields 1 tick frame area flags x y z qx qy qz qw rno m0 f0 m1 f1 m2 f2 held vital attr";
constexpr const char* kFields2 = "#fields 2 tick frame area s x y z qx qy qz qw rno m0 f0 m1 f1 m2 f2 held vital attr "
                                 "rt delay newest recv tm0 tf0 tm1 tm2 peerheld";
constexpr const char* kFieldsC = "#fields C tick wall offset rtt";

// P2 row state bits (s). 128 is unused: P2 is removed as soon as an area starts to unload, so no row sees it.
constexpr uint32_t kInterp = 1, kExtrap = 2, kCutscene = 4, kPartnerDown = 8, kPartnerRestrained = 16, kPhoto = 32,
                   kNotUpdated = 64, kRespawned = 256;

// What P2 was told to show (PlacePartner's sample) and how far behind it runs.
struct P2Input {
    uint32_t rt = 0;       // partner clock P2 is shown at (0 = no sample)
    uint32_t delay = 0;    // interpolation delay, ms
    uint32_t newest = 0;   // newest received sample's partner time
    uint32_t recv = 0;     // samples received since the last row
    uint16_t tm0 = 0xFFFF; // target motions (layer 0, 1, 2) and layer-0 frame
    float    tf0 = 0.0f;
    uint16_t tm1 = 0xFFFF, tm2 = 0xFFFF;
    uint16_t peerHeld = 0xFFFF;  // the partner's latest held item (not delayed)
};

inline float Clean(float v) { return isfinite(v) && fabsf(v) < 1.0e7f ? v : 0.0f; }

// The pose part shared by both rows: x y z qx qy qz qw rno m0 f0 m1 f1 m2 f2 held vital.
inline int FormatPose(const net::PlayerState& s, char* out, size_t n)
{
    return snprintf(out, n, "%.1f %.1f %.1f %.4f %.4f %.4f %.4f %08x %x %.2f %x %.2f %x %.2f %x %d", Clean(s.pos[0]),
                    Clean(s.pos[1]), Clean(s.pos[2]), Clean(s.quat[0]), Clean(s.quat[1]), Clean(s.quat[2]),
                    Clean(s.quat[3]), s.rno, s.motion, Clean(s.motionFrame), s.upper[0], Clean(s.upperFrame[0]),
                    s.upper[1], Clean(s.upperFrame[1]), s.heldItem, s.vital);
}

// "1 ..." : our Frank as sent (st is the PlayerState that went on the wire). Returns the length, or -1.
inline int FormatP1(const net::PlayerState& st, uint32_t attr, char* out, size_t n)
{
    int a = snprintf(out, n, "1 %u %u %x %x ", st.time, st.frame, st.area, st.flags);
    if (a < 0 || static_cast<size_t>(a) >= n) return -1;
    int b = FormatPose(st, out + a, n - a);
    if (b < 0 || static_cast<size_t>(a + b) >= n) return -1;
    int c = snprintf(out + a + b, n - a - b, " %08x\n", attr);
    if (c < 0 || static_cast<size_t>(a + b + c) >= n) return -1;
    return a + b + c;
}

// "2 ..." : P2 after its update (pose read like our own Frank's), plus what it was told to show.
inline int FormatP2(uint32_t tick, uint32_t frame, uint16_t area, uint32_t s, const net::PlayerState& pose,
                    uint32_t attr, const P2Input& in, char* out, size_t n)
{
    int a = snprintf(out, n, "2 %u %u %x %x ", tick, frame, area, s);
    if (a < 0 || static_cast<size_t>(a) >= n) return -1;
    int b = FormatPose(pose, out + a, n - a);
    if (b < 0 || static_cast<size_t>(a + b) >= n) return -1;
    int c = snprintf(out + a + b, n - a - b, " %08x %u %u %u %u %x %.2f %x %x %x\n", attr, in.rt, in.delay, in.newest,
                     in.recv, in.tm0, Clean(in.tf0), in.tm1, in.tm2, in.peerHeld);
    if (c < 0 || static_cast<size_t>(a + b + c) >= n) return -1;
    return a + b + c;
}

}  // namespace probe
