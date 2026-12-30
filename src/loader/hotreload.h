// Live reload of DRCoop.dll, loader side (notes/designs/live-reload.md sections 3 and 6).
// No game-specific code: loader.cpp passes the frame slot and its expected original, tests pass fake ones.
// Everything after HrStart runs on the thread that calls the frame slot (the game's main thread).
#pragma once
#include "../common/coopabi.h"

#include <windows.h>

typedef void (*HrLogFn)(const char* fmt, ...);
typedef void (*HrUpdateFn)(void* self);

struct HrConfig {
    const wchar_t* dir;        // game folder with a trailing backslash: DRCoop.dll, DRCoop.reload, DRCoop-cache\ ...
    void**         frameSlot;  // vtable slot the loader hooks for its frame call
    void*          expectedOrig;  // what frameSlot must hold before it is patched
    HrLogFn        log;
    bool           hotKey;     // Ctrl+Shift+F5 while a window of this process has focus
#ifdef HOTRELOAD_TESTS
    DWORD          retryTimeoutMs;  // 0 = 5000: each retried phase (prepare + shutdown, resume, a runtime init)
    int            drainFrames;     // 0 = 120
#endif
};

enum HrStartResult {
    kHrActive,    // hot reload on: the loader owns the frame slot and the core runs from a cache copy
    kHrFallback,  // nothing stays loaded: do the HotReload=0 startup instead (logged why)
};

// HotReload=1 startup: stale trigger and cache cleanup, cache copy, ABI check, frame slot, CoopInit, DRCoop.hot.
HrStartResult HrStart(const HrConfig& cfg);

// The loader API for CoopInit; hotReload and generation are set by the caller. buildId may be null.
void HrFillApi(CoopLoaderApi* api, uint32_t hotReload, uint32_t generation, const char* buildId);

// Suspends every other thread (no heap use and no logging until HrThawOthers). 1 = frozen. Nests.
int  HrFreezeOthers(void);
void HrThawOthers(void);

// 1 when no other thread runs in, returns into or holds a pointer into the ranges (up to 5 passes).
// On 0, why names the thread, the value, the range it hit and where it was found.
int  HrDrain(const CoopRange* ranges, int n, char* why, size_t cch);
int  HrModuleCodeRanges(HMODULE mod, CoopRange* out, int max);  // executable sections from the PE headers

uint32_t HrCrc32(const void* data, size_t len, uint32_t crc);  // IEEE (zlib.crc32); pass 0 to start
bool HrBuildIdOfFile(const wchar_t* path, char* out, size_t cch);  // "crc32hex-size"

#ifdef HOTRELOAD_TESTS  // reloadtest.exe only: not in the shipped dinput8.dll
void HrFreezeExcludeThread(DWORD tid);  // a watchdog thread that must keep running

struct HrStatus {
    HMODULE  core;
    uint32_t generation;
    char     buildId[32];
    wchar_t  cachePath[MAX_PATH];
    const char* state;  // idle, preparing, draining, resuming, starting, nocore, failed
};
void HrGetStatus(HrStatus* out);

// Maps a core as a reload does (exports read from the file, LoadLibrary, all seven resolved, CoopAbi checked), then
// unloads it. CoopInit is never called. 1 = it would load; else why says what is wrong.
int HrCheckCore(const wchar_t* path, char* why, size_t cch);
#endif
