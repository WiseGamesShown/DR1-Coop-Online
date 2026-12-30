// Loader <-> DRCoop core ABI for live reload (notes/designs/live-reload.md).
// Plain C types only: nothing from std:: crosses the boundary. Bump DRCOOP_ABI on any layout change.
#pragma once
#include <stdint.h>

#define DRCOOP_ABI 1

// Owned by the loader; survives every swap. version = layout version (an older layout means a fresh start, logged).
struct CoopHandoff {
    uint32_t size, version;
    uint32_t generation, flags;   // flags: CoopHandoffFlag
    uint8_t role, steam, inputMode, pad;
    uint64_t steamPeer;
    uint64_t frame;
    char why[160];                // refusal / failure reason, set by the core
};
// kHandoffPartnerIn: the partner was connected, live and in our area; flags bits 16-31 then hold that area and bits
// 6-15 a tag of its address (rules::PeerTag). kHandoffRejoinKnown: set by every core that writes kHandoffPartnerIn, so
// a handoff without it came from an older core (which reads none of these).
enum CoopHandoffFlag : uint32_t { kHandoffBlockSaves = 1, kHandoffWantP2 = 2, kHandoffGodMode = 4, kHandoffRoleOverride = 8,
                                  kHandoffPartnerIn = 16, kHandoffRejoinKnown = 32 };
#define COOP_HANDOFF_AREA_SHIFT 16
#define COOP_HANDOFF_PEER_SHIFT 6
#define COOP_HANDOFF_PEER_MASK 0x3FFu
#define COOP_HANDOFF_VERSION 1

struct CoopRange { uintptr_t lo, hi; };

struct CoopLoaderApi {
    uint32_t size, abi, generation, hotReload;
    CoopHandoff* handoff;
    int  (*freezeOthers)(void);   // suspend every other thread; no heap use inside. 1 = frozen
    void (*thawOthers)(void);
    const char* buildId;          // "crc32hex-size" of the mapped copy
};

struct CoopShutdownReport {
    uint32_t size;
    int restored;                 // patch records put back
    int rangeCount;
    CoopRange ranges[160];        // stub pages and other executable ranges the drain must check (not the core's .text)
    char why[160];
};

// Exports of DRCoop.dll (extern "C"). Return values: see live-reload.md section 2.
// "Not now" (-1 from a runtime CoopInit, 0 from CoopResume) means a frozen thread was inside a patch site and
// nothing was changed: the loader calls again next frame, up to 5 s.
typedef uint32_t (*CoopAbiFn)(void);
typedef int  (*CoopInitFn)(const CoopLoaderApi*); // 1 started, 0 failed, -1 not now (generation > 0 only)
typedef void (*CoopFrameFn)(void);
typedef int  (*CoopPrepareFn)(void);              // 0 still working, 1 ready, -1 refused
typedef int  (*CoopShutdownFn)(CoopShutdownReport*); // 1 restored, 0 refused with nothing changed
typedef int  (*CoopResumeFn)(void);               // 1 running again, 0 not now, -1 failed (no more frames)
typedef void (*CoopFinalizeFn)(void);
