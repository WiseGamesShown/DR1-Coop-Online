// Live reload of DRCoop.dll, loader side (notes/designs/live-reload.md sections 3 and 6). See hotreload.h.
//
// The core runs from DRCoop-cache\DRCoop.<pid>.<n>.dll (n counts load attempts), so DRCoop.dll stays unlocked
// and a script can replace it. A reload, all on the main thread inside the loader's frame hook:
//   Preflight  read DRCoop.reload, copy + CRC the new DLL, check its exports and ABI, map it beside the old one
//   Preparing  the old CoopPrepare each frame instead of CoopFrame, then CoopShutdown (retried up to 5 s)
//   Draining   wait until no other thread runs in, returns into or holds a pointer into the old code (120 frames)
//   Swap       old CoopFinalize + FreeLibrary, then Starting: new CoopInit (retried while it says "not now");
//              if that fails the old cache copy is mapped and started again
//   Resuming   after a refusal: the old CoopResume each frame until it is back (up to 5 s)
// The outcome goes to DRCoop.reload.result and DRCoop.hot, and to DRCoop.log as "[loader] reload ..." lines.
#include "hotreload.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>
#include <wchar.h>

// ---------------------------------------------------------------------------------------------
// State

struct Core {
    HMODULE mod;
    wchar_t path[MAX_PATH];  // its cache copy
    char    buildId[32];
    CoopLoaderApi  api;      // handed to CoopInit; buildId points into this struct
    CoopAbiFn      abi;
    CoopInitFn     init;
    CoopFrameFn    frame;
    CoopPrepareFn  prepare;
    CoopShutdownFn shutdown;
    CoopResumeFn   resume;
    CoopFinalizeFn finalize;
    bool inited;  // CoopInit started it (returned 1)
    bool dead;    // CoopFrame faulted or CoopResume failed: no more frame calls
};

enum State { kIdle, kPreparing, kDraining, kResuming, kStarting, kNoCore };
static const char* const kStateNames[] = {"idle", "preparing", "draining", "resuming", "starting", "nocore"};

struct Request {
    char build[32];
    char nonce[64];
    bool force;
};

static HrConfig    g_cfg;
static wchar_t     g_dir[MAX_PATH];
static HrUpdateFn  g_origFrame;
static CoopHandoff g_handoff;
static Core        g_core[2];   // g_core[g_cur] runs; the other slot holds the incoming core
static int         g_cur;
static wchar_t     g_prevPath[MAX_PATH];  // cache copy of the core swapped out last (kept one generation)
static State       g_state = kNoCore;
static bool        g_dirty;     // a core was left half installed (patches not removed or not back): no more reloads
static uint32_t    g_tick, g_generation, g_seq;
static Request     g_req;
static bool        g_pending;   // g_req is waiting for Preflight
static char        g_lastNonce[64];
static int         g_incompletePolls, g_deleteFails;
static bool        g_keyDown;
static ULONGLONG   g_reqStart, g_phaseStart;
static bool        g_shutdownPending, g_retryLogged;
static int         g_drainFrame, g_busyLogs;
static char        g_lastBusy[200];
static CoopRange   g_ranges[176];
static int         g_rangeN;
static CoopShutdownReport g_rep;
static char        g_refusal[200];  // kResuming: why the reload was refused
static bool        g_startHadOld, g_rollingBack;  // kStarting: an old core to roll back to; doing that now
static char        g_startWhy[200];  // kStarting: why the new core did not start

#ifdef HOTRELOAD_TESTS
static DWORD RetryTimeout() { return g_cfg.retryTimeoutMs ? g_cfg.retryTimeoutMs : 5000; }
static int   DrainLimit() { return g_cfg.drainFrames > 0 ? g_cfg.drainFrames : 120; }
#else
static DWORD RetryTimeout() { return 5000; }
static int   DrainLimit() { return 120; }
#endif

static void Log(const char* fmt, ...)
{
    HrLogFn out = g_cfg.log;
    if (!out) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    out("%s", line);
}

static Core& Cur() { return g_core[g_cur]; }
static Core& Next() { return g_core[1 - g_cur]; }

static void DirFile(wchar_t* out, const wchar_t* name)
{
    wcscpy_s(out, MAX_PATH, g_dir);
    wcscat_s(out, MAX_PATH, name);
}

static void CachePath(wchar_t* out, uint32_t seq)
{
    swprintf_s(out, MAX_PATH, L"%lsDRCoop-cache\\DRCoop.%lu.%lu.dll", g_dir, GetCurrentProcessId(), seq);
}

// ---------------------------------------------------------------------------------------------
// CRC-32 (IEEE, reflected 0xEDB88320: the same as zlib.crc32) and build ids

static uint32_t g_crcTable[256];

uint32_t HrCrc32(const void* data, size_t len, uint32_t crc)
{
    if (!g_crcTable[1]) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            g_crcTable[i] = c;
        }
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) crc = g_crcTable[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static uint8_t g_readBuf[64 * 1024];

bool HrBuildIdOfFile(const wchar_t* path, char* out, size_t cch)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    uint32_t crc = 0;
    unsigned long long size = 0;
    DWORD got = 0;
    bool ok = true;
    for (;;) {
        if (!ReadFile(f, g_readBuf, sizeof g_readBuf, &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        crc = HrCrc32(g_readBuf, got, crc);
        size += got;
    }
    CloseHandle(f);
    if (ok) snprintf(out, cch, "%08x-%llu", crc, size);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Freezing threads and the drain

static const int kMaxThreads = 512;
static const DWORD kThreadAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;

typedef LONG(NTAPI* NtQitFn)(HANDLE, int, PVOID, ULONG, PULONG);
struct ThreadBasicInfo {  // THREAD_BASIC_INFORMATION (ThreadBasicInformation = 0)
    LONG      exitStatus;
    PVOID     teb;
    HANDLE    clientId[2];
    ULONG_PTR affinity;
    LONG      priority, basePriority;
};
// NtGetNextThread walks this process' threads only; a Toolhelp snapshot lists every thread on the PC and takes
// tens of ms, too slow for a drain pass each frame. Toolhelp stays as the fallback.
typedef LONG(NTAPI* NtGetNextThreadFn)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
static NtQitFn           g_ntQit;
static NtGetNextThreadFn g_ntNext;
static bool              g_ntLooked;

static void LookUpNt()
{
    if (g_ntLooked) return;
    g_ntLooked = true;
    if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
        g_ntQit = reinterpret_cast<NtQitFn>(reinterpret_cast<void*>(GetProcAddress(nt, "NtQueryInformationThread")));
        g_ntNext = reinterpret_cast<NtGetNextThreadFn>(reinterpret_cast<void*>(GetProcAddress(nt, "NtGetNextThread")));
    }
}

static uintptr_t ReadStackBase(const NT_TIB* tib)
{
    __try {
        return reinterpret_cast<uintptr_t>(tib->StackBase);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The thread's TEB StackBase, or 0. Called before anything is suspended.
static uintptr_t StackBaseOf(HANDLE t)
{
    if (!g_ntQit) return 0;
    ThreadBasicInfo tbi = {};
    if (g_ntQit(t, 0, &tbi, sizeof tbi, nullptr) < 0 || !tbi.teb) return 0;
    return ReadStackBase(static_cast<const NT_TIB*>(tbi.teb));
}

#ifdef HOTRELOAD_TESTS
static DWORD g_excludeTid;
void HrFreezeExcludeThread(DWORD tid) { g_excludeTid = tid; }
static bool Skip(DWORD tid) { return tid == GetCurrentThreadId() || tid == g_excludeTid; }
#else
static bool Skip(DWORD tid) { return tid == GetCurrentThreadId(); }
#endif

static int OpenOthersToolhelp(HANDLE* h, DWORD* tids, int max)
{
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    int n = 0;
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || Skip(te.th32ThreadID)) continue;
        HANDLE t = OpenThread(kThreadAccess, FALSE, te.th32ThreadID);
        if (!t) continue;  // it exited
        if (n == max) {
            CloseHandle(t);
            while (n > 0) CloseHandle(h[--n]);
            n = -1;
            break;
        }
        h[n] = t;
        tids[n++] = te.th32ThreadID;
    }
    CloseHandle(snap);
    return n;
}

// Walks this process' threads with NtGetNextThread from h[0..n), adding each thread not skipped and not already
// in tids[]. With suspend, a thread is added only once SuspendThread succeeded. Returns the number added, or -1
// when h[] is full (the handles this call opened are closed; the ones already in h[] stay). Only system calls:
// safe while other threads are frozen.
static int AddThreadsNt(HANDLE* h, DWORD* tids, int* n, int max, bool suspend)
{
    const int start = *n;
    int added = 0;
    HANDLE cur = nullptr, drop = nullptr;  // drop: a cursor handle not kept in h[]
    for (;;) {
        HANDLE next = nullptr;
        if (g_ntNext(GetCurrentProcess(), cur, kThreadAccess, 0, 0, &next) < 0) break;  // no more threads
        if (drop) CloseHandle(drop);
        drop = nullptr;
        cur = next;
        const DWORD tid = GetThreadId(next);
        bool known = Skip(tid);
        for (int i = 0; i < start && !known; ++i) known = tids[i] == tid;
        if (known || (suspend && SuspendThread(next) == static_cast<DWORD>(-1))) {  // (a failed suspend: exiting)
            drop = next;
            continue;
        }
        if (*n == max) {
            if (suspend) ResumeThread(next);
            CloseHandle(next);
            while (*n > start) {
                if (suspend) ResumeThread(h[*n - 1]);
                CloseHandle(h[--*n]);
            }
            return -1;
        }
        h[*n] = next;
        tids[(*n)++] = tid;
        ++added;
    }
    if (drop) CloseHandle(drop);
    return added;
}

// Opens every other thread of this process into fixed arrays. -1 = more than max threads (all closed again).
static int OpenOthers(HANDLE* h, DWORD* tids, uintptr_t* stackBase, int max)
{
    LookUpNt();
    int n = 0;
    if (g_ntNext) {
        if (AddThreadsNt(h, tids, &n, max, false) < 0) return -1;
    } else {
        n = OpenOthersToolhelp(h, tids, max);
        if (n < 0) return -1;
    }
    if (stackBase)
        for (int i = 0; i < n; ++i) stackBase[i] = StackBaseOf(h[i]);
    return n;
}

static HANDLE g_frzH[kMaxThreads];
static DWORD  g_frzTid[kMaxThreads];
static int    g_frzN, g_frzDepth;

// Suspends every other thread. 0 = more than kMaxThreads, or threads kept starting (nothing stays suspended).
int HrFreezeOthers(void)
{
    if (g_frzDepth > 0) {
        ++g_frzDepth;
        return 1;
    }
    int n = OpenOthers(g_frzH, g_frzTid, nullptr, kMaxThreads);
    if (n < 0) return 0;
    // From here until HrThawOthers: no heap and no logging (a suspended thread may hold the heap lock).
    int k = 0;
    for (int i = 0; i < n; ++i) {
        if (SuspendThread(g_frzH[i]) == static_cast<DWORD>(-1)) {
            CloseHandle(g_frzH[i]);  // exiting
            continue;
        }
        g_frzH[k] = g_frzH[i];
        g_frzTid[k++] = g_frzTid[i];
    }
    // A thread started after the walk by one not yet suspended still runs: walk again until a pass finds none.
    // (The Toolhelp fallback allocates, so it stays a single pass.)
    if (g_ntNext) {
        int added = 1;
        for (int pass = 0; pass < 16 && added > 0; ++pass) added = AddThreadsNt(g_frzH, g_frzTid, &k, kMaxThreads, true);
        if (added != 0) {  // full, or threads kept appearing: give up rather than write with one running
            for (int i = 0; i < k; ++i) {
                ResumeThread(g_frzH[i]);
                CloseHandle(g_frzH[i]);
            }
            return 0;
        }
    }
    // SuspendThread only asks; GetThreadContext returns once the thread has really stopped.
    for (int i = 0; i < k; ++i) {
        CONTEXT ctx;
        ctx.ContextFlags = CONTEXT_CONTROL;
        GetThreadContext(g_frzH[i], &ctx);
    }
    g_frzN = k;
    g_frzDepth = 1;
    return 1;
}

void HrThawOthers(void)
{
    if (g_frzDepth == 0 || --g_frzDepth > 0) return;
    for (int i = 0; i < g_frzN; ++i) {
        ResumeThread(g_frzH[i]);
        CloseHandle(g_frzH[i]);
    }
    g_frzN = 0;
}

int HrModuleCodeRanges(HMODULE mod, CoopRange* out, int max)
{
    const uint8_t* base = reinterpret_cast<const uint8_t*>(mod);
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (!mod || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    int n = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections && n < max; ++i) {
        if (!(s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        DWORD size = s[i].Misc.VirtualSize ? s[i].Misc.VirtualSize : s[i].SizeOfRawData;
        out[n].lo = reinterpret_cast<uintptr_t>(base) + s[i].VirtualAddress;
        out[n].hi = out[n].lo + size;
        ++n;
    }
    return n;
}

static int RangeOf(uintptr_t v, const CoopRange* r, int n)
{
    for (int i = 0; i < n; ++i)
        if (v >= r[i].lo && v < r[i].hi) return i;
    return -1;
}

// True when the bytes before v (all inside [lo, v)) end with a call: E8 rel32 or FF /2 in any addressing form
// (a REX prefix such as 41 or 48 sits before the FF and does not change the length counted here).
static bool LooksLikeReturn(uintptr_t v, uintptr_t lo)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(v);
    if (v - lo >= 5 && p[-5] == 0xE8) return true;
    static const int kLens[] = {2, 3, 4, 6, 7};
    for (int len : kLens) {
        if (v - lo < static_cast<uintptr_t>(len) || p[-len] != 0xFF) continue;
        const uint8_t m = p[-len + 1];
        if (((m >> 3) & 7) != 2) continue;
        const int mod = m >> 6, rm = m & 7;
        int want = 2;
        if (mod != 3 && rm == 4) {  // SIB byte
            if (len < 3) continue;
            ++want;
            if (mod == 0 && (p[-len + 2] & 7) == 5) want += 4;
        }
        if (mod == 0 && rm == 5) want += 4;  // [rip + disp32]
        else if (mod == 1) want += 1;
        else if (mod == 2) want += 4;
        if (want == len) return true;
    }
    return false;
}

struct Busy {
    DWORD       tid;
    const char* where;  // "rip", a register name, "stack", "stack fault", "no context"
    uintptr_t   value;
    int         range;   // index of the range it hit (the module's sections come first), or -1
    uintptr_t   offset;  // stack offset from RSP
};

static void Hit(Busy* b, const char* where, uintptr_t value, int range)
{
    b->where = where;
    b->value = value;
    b->range = range;
}

// Scans [rsp, base) for a return-address-shaped value inside a range. Every read stays in that committed span;
// the __try is a second guard (a fault counts as busy).
static bool StackBusy(uintptr_t rsp, uintptr_t base, const CoopRange* r, int n, Busy* b)
{
    if (!base || rsp >= base || base - rsp > (64u << 20)) return false;  // not on its TEB stack: nothing to scan
    __try {
        for (uintptr_t p = rsp & ~static_cast<uintptr_t>(7); p + 8 <= base; p += 8) {
            const uintptr_t v = *reinterpret_cast<const uintptr_t*>(p);
            const int i = RangeOf(v, r, n);
            if (i >= 0 && LooksLikeReturn(v, r[i].lo)) {
                Hit(b, "stack", v, i);
                b->offset = p - rsp;
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Hit(b, "stack fault", 0, -1);
        return true;
    }
    return false;
}

static bool ContextBusy(const CONTEXT& c, uintptr_t base, const CoopRange* r, int n, Busy* b)
{
    const int ripRange = RangeOf(c.Rip, r, n);
    if (ripRange >= 0) {
        Hit(b, "rip", c.Rip, ripRange);
        return true;
    }
    // A register holding a range value may be a call about to happen through an old hook pointer.
    static const char* const kNames[] = {"rax", "rcx", "rdx", "rbx", "rbp", "rsi", "rdi", "r8",
                                         "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
    const DWORD64 regs[] = {c.Rax, c.Rcx, c.Rdx, c.Rbx, c.Rbp, c.Rsi, c.Rdi, c.R8,
                            c.R9,  c.R10, c.R11, c.R12, c.R13, c.R14, c.R15};
    for (int i = 0; i < 15; ++i) {
        const int k = RangeOf(regs[i], r, n);
        if (k >= 0) {
            Hit(b, kNames[i], regs[i], k);
            return true;
        }
    }
    return StackBusy(c.Rsp, base, r, n, b);
}

static bool ThreadBusy(HANDLE t, uintptr_t base, const CoopRange* r, int n, Busy* b)
{
    if (SuspendThread(t) == static_cast<DWORD>(-1)) return false;  // it exited
    // Suspended: no heap and no logging until ResumeThread.
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    bool busy;
    if (GetThreadContext(t, &ctx)) {
        busy = ContextBusy(ctx, base, r, n, b);
    } else {
        Hit(b, "no context", 0, -1);
        busy = true;
    }
    ResumeThread(t);
    return busy;
}

static HANDLE    g_drH[kMaxThreads];
static DWORD     g_drTid[kMaxThreads];
static uintptr_t g_drBase[kMaxThreads];

int HrDrain(const CoopRange* ranges, int n, char* why, size_t cch)
{
    if (why && cch) why[0] = 0;
    const int tn = OpenOthers(g_drH, g_drTid, g_drBase, kMaxThreads);
    if (tn < 0) {
        if (why) snprintf(why, cch, "more than %d threads", kMaxThreads);
        return 0;
    }
    Busy b = {};
    bool clean = false;
    for (int pass = 0; pass < 5 && !clean; ++pass) {
        if (pass) SwitchToThread();
        clean = true;
        for (int i = 0; i < tn; ++i) {
            if (ThreadBusy(g_drH[i], g_drBase[i], ranges, n, &b)) {
                b.tid = g_drTid[i];
                clean = false;
                break;
            }
        }
    }
    for (int i = 0; i < tn; ++i) CloseHandle(g_drH[i]);
    if (!clean && why) {
        // +offset counts from the start of the range it hit (the module's sections come first, so range 0 is .text)
        char at[48] = "";
        if (b.range >= 0)
            snprintf(at, sizeof at, " (range %d +0x%llx)", b.range,
                     static_cast<unsigned long long>(b.value - ranges[b.range].lo));
        if (!strcmp(b.where, "stack"))
            snprintf(why, cch, "thread %lu has %p%s on its stack at rsp+0x%llx", b.tid, reinterpret_cast<void*>(b.value),
                     at, static_cast<unsigned long long>(b.offset));
        else
            snprintf(why, cch, "thread %lu: %s = %p%s", b.tid, b.where, reinterpret_cast<void*>(b.value), at);
    }
    return clean ? 1 : 0;
}

// ---------------------------------------------------------------------------------------------
// Loading cores

static const char* const kExports[] = {"CoopAbi",      "CoopInit",   "CoopFrame",   "CoopPrepare",
                                       "CoopShutdown", "CoopResume", "CoopFinalize"};
static const unsigned kAllExports = (1u << 7) - 1;

static unsigned ExportBits(const uint8_t* base)
{
    unsigned bits = 0;
    __try {
        const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
        const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
        const IMAGE_DATA_DIRECTORY& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!d.VirtualAddress || d.VirtualAddress + sizeof(IMAGE_EXPORT_DIRECTORY) > imageSize) return 0;
        const IMAGE_EXPORT_DIRECTORY* e = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + d.VirtualAddress);
        if (e->AddressOfNames + 4ull * e->NumberOfNames > imageSize) return 0;
        const DWORD* names = reinterpret_cast<const DWORD*>(base + e->AddressOfNames);
        for (DWORD i = 0; i < e->NumberOfNames; ++i) {
            if (names[i] >= imageSize) continue;
            const char* name = reinterpret_cast<const char*>(base + names[i]);
            for (unsigned k = 0; k < 7; ++k)
                if (strncmp(name, kExports[k], 16) == 0) bits |= 1u << k;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return bits;
}

// Which of the seven exports the file has, read without running any of its code (an older core installs
// itself from DllMain, so it must never be mapped beside a running one).
static unsigned ExportsOfFile(const wchar_t* path)
{
    HMODULE h = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!h) return 0;
    const uint8_t* base = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(h) & ~static_cast<uintptr_t>(3));
    unsigned bits = ExportBits(base);
    FreeLibrary(h);
    return bits;
}

static uint32_t SafeAbi(CoopAbiFn fn)
{
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

template <class T> static T Proc(HMODULE m, const char* name)
{
    return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

static char g_err[200];

// Maps c.path and resolves the exports. Returns null, or the reason (nothing stays mapped then).
static const char* LoadCore(Core& c)
{
    unsigned bits = ExportsOfFile(c.path);
    if (!(bits & 1)) return "no CoopAbi export (an older core, or not a DLL)";
    if (bits != kAllExports) {
        snprintf(g_err, sizeof g_err, "missing exports (have 0x%02x of 0x%02x)", bits, kAllExports);
        return g_err;
    }
    c.mod = LoadLibraryW(c.path);
    if (!c.mod) {
        snprintf(g_err, sizeof g_err, "LoadLibrary failed (error %lu)", GetLastError());
        return g_err;
    }
    c.abi = Proc<CoopAbiFn>(c.mod, "CoopAbi");
    c.init = Proc<CoopInitFn>(c.mod, "CoopInit");
    c.frame = Proc<CoopFrameFn>(c.mod, "CoopFrame");
    c.prepare = Proc<CoopPrepareFn>(c.mod, "CoopPrepare");
    c.shutdown = Proc<CoopShutdownFn>(c.mod, "CoopShutdown");
    c.resume = Proc<CoopResumeFn>(c.mod, "CoopResume");
    c.finalize = Proc<CoopFinalizeFn>(c.mod, "CoopFinalize");
    const char* err = nullptr;
    if (!c.abi || !c.init || !c.frame || !c.prepare || !c.shutdown || !c.resume || !c.finalize) {
        err = "missing exports";
    } else {
        uint32_t abi = SafeAbi(c.abi);
        if (abi != DRCOOP_ABI) {
            snprintf(g_err, sizeof g_err, "core ABI %u, loader ABI %u", abi, DRCOOP_ABI);
            err = g_err;
        }
    }
    if (err) {
        FreeLibrary(c.mod);  // a new-style core's DllMain only logs a line, so this is safe
        c.mod = nullptr;
    }
    return err;
}

#ifdef HOTRELOAD_TESTS
int HrCheckCore(const wchar_t* path, char* why, size_t cch)
{
    static Core c;
    memset(&c, 0, sizeof c);
    wcscpy_s(c.path, path);
    if (const char* err = LoadCore(c)) {
        strncpy_s(why, cch, err, _TRUNCATE);
        return 0;
    }
    FreeLibrary(c.mod);
    c.mod = nullptr;
    why[0] = 0;
    return 1;
}
#endif

void HrFillApi(CoopLoaderApi* api, uint32_t hotReload, uint32_t generation, const char* buildId)
{
    if (!g_handoff.size) {
        g_handoff.size = sizeof g_handoff;
        g_handoff.version = COOP_HANDOFF_VERSION;
    }
    memset(api, 0, sizeof *api);
    api->size = sizeof *api;
    api->abi = DRCOOP_ABI;
    api->generation = generation;
    api->hotReload = hotReload;
    api->handoff = &g_handoff;
    api->freezeOthers = &HrFreezeOthers;
    api->thawOthers = &HrThawOthers;
    api->buildId = buildId ? buildId : "";
}

// Calls into a core under SEH: a fault is reported through *code (0 = none).
static int SafeInit(Core& c, DWORD* code)
{
    *code = 0;
    __try {
        return c.init(&c.api);
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void SafeFrame(Core& c, DWORD* code)
{
    *code = 0;
    __try {
        c.frame();
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
    }
}

static int SafePrepare(Core& c, DWORD* code)
{
    *code = 0;
    __try {
        return c.prepare();
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

static int SafeShutdown(Core& c, CoopShutdownReport* rep, DWORD* code)
{
    *code = 0;
    __try {
        return c.shutdown(rep);
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int SafeResume(Core& c, DWORD* code)
{
    *code = 0;
    __try {
        return c.resume();
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void SafeFinalize(Core& c, DWORD* code)
{
    *code = 0;
    __try {
        c.finalize();
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
    }
}

// CoopInit with a fresh api for this core: 1 started, 0 failed, -1 not now (nothing installed). why is set
// unless it started.
static int InitCore(Core& c, uint32_t generation, char* why, size_t cch)
{
    HrFillApi(&c.api, 1, generation, c.buildId);
    g_handoff.generation = generation;
    g_handoff.why[0] = 0;
    DWORD code;
    int r = SafeInit(c, &code);
    if (code) r = 0;
    c.inited = r > 0;
    c.dead = false;
    if (c.inited) return 1;
    if (code) snprintf(why, cch, "CoopInit faulted (0x%08lx)", code);
    else if (r < 0) snprintf(why, cch, "CoopInit: not now: %.140s", g_handoff.why[0] ? g_handoff.why : "no reason");
    else if (g_handoff.why[0]) snprintf(why, cch, "CoopInit failed: %.150s", g_handoff.why);
    else snprintf(why, cch, "CoopInit returned 0");
    return r < 0 ? -1 : 0;
}

static int ShutdownRanges(Core& c, const CoopShutdownReport& rep, CoopRange* out, int max)
{
    int n = HrModuleCodeRanges(c.mod, out, 16);
    int extra = rep.rangeCount < 0 ? 0 : rep.rangeCount > 160 ? 160 : rep.rangeCount;
    for (int i = 0; i < extra && n < max; ++i)
        if (rep.ranges[i].lo < rep.ranges[i].hi) out[n++] = rep.ranges[i];
    return n;
}

// Takes out a core that failed CoopInit, in the order of a swap: CoopShutdown (retried for up to ~0.3 s: a thread
// inside a patch site or a failed freeze passes), a drain (up to ~0.1 s), then CoopFinalize and FreeLibrary. A core
// whose patches stay in place makes the loader refuse every later reload; one a thread is still in stays mapped, and
// its stubs and D3D objects stay too (CoopFinalize is skipped).
static void DiscardCore(Core& c)
{
    if (!c.mod) return;
    static CoopShutdownReport rep;
    memset(&rep, 0, sizeof rep);
    rep.size = sizeof rep;
    DWORD code = 0;
    int shut = 0;
    for (int i = 0; i < 10 && shut != 1 && !code; ++i) {
        if (i) Sleep(20);
        shut = SafeShutdown(c, &rep, &code);
    }
    if (shut != 1 || code) {
        rep.why[sizeof rep.why - 1] = 0;
        Log("reload: the failed core could not remove its patches (%s): it stays mapped, restart the game",
            code ? "it faulted" : rep.why);
        g_dirty = true;
        c.inited = false;
        c.mod = nullptr;
        return;
    }
    static CoopRange r[176];
    int n = ShutdownRanges(c, rep, r, 176);
    char why[200] = "";
    bool clean = false;
    for (int i = 0; i < 20 && !clean; ++i) {
        if (i) Sleep(5);
        clean = HrDrain(r, n, why, sizeof why) != 0;
    }
    if (clean) {
        SafeFinalize(c, &code);
        if (code) Log("reload: CoopFinalize faulted (0x%08lx)", code);
        FreeLibrary(c.mod);
    } else {
        Log("reload: the failed core stays mapped (%s)", why);
    }
    c.mod = nullptr;
    c.inited = false;
}

// ---------------------------------------------------------------------------------------------
// Files: trigger, result, status, cache

static bool WriteAtomic(const wchar_t* name, const char* text)
{
    wchar_t path[MAX_PATH], tmp[MAX_PATH];
    DirFile(path, name);
    swprintf_s(tmp, L"%ls.tmp", path);
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD len = static_cast<DWORD>(strlen(text)), put = 0;
    BOOL ok = WriteFile(f, text, len, &put, nullptr) && put == len;
    CloseHandle(f);
    // A reader without FILE_SHARE_DELETE (Python's open) blocks the replace for a moment.
    for (int i = 0; ok && i < 20; ++i) {
        if (MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) return true;
        Sleep(5);
    }
    DeleteFileW(tmp);
    return false;
}

static void WriteHot()
{
    const Core& c = Cur();
    char cache[MAX_PATH * 3] = "";
    if (c.mod) WideCharToMultiByte(CP_UTF8, 0, c.path, -1, cache, sizeof cache, nullptr, nullptr);
    char text[1200];
    snprintf(text, sizeof text, "pid=%lu\ngeneration=%u\nbuild=%s\ncache=%s\nstate=%s\n", GetCurrentProcessId(),
             g_generation, c.mod ? c.buildId : "", cache, g_dirty ? "failed" : kStateNames[g_state]);
    if (!WriteAtomic(L"DRCoop.hot", text)) Log("could not write DRCoop.hot (error %lu)", GetLastError());
}

static void OneLine(char* s)
{
    for (; *s; ++s)
        if (*s == '\r' || *s == '\n') *s = ' ';
}

// Deletes cache copies that are no longer needed: other processes' (those still mapped stay) and this process'
// except the running copy and the one before it. At startup every deletable copy goes.
static void CleanCache(bool startup)
{
    wchar_t pattern[MAX_PATH], path[MAX_PATH];
    DirFile(pattern, L"DRCoop-cache\\DRCoop.*.dll");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (_snwprintf_s(path, _TRUNCATE, L"%lsDRCoop-cache\\%ls", g_dir, fd.cFileName) < 0) continue;  // (a long name)
        unsigned long pid = 0, seq = 0;
        bool mine = swscanf_s(fd.cFileName, L"DRCoop.%lu.%lu.dll", &pid, &seq) == 2 && pid == GetCurrentProcessId();
        if (mine && !startup && ((Cur().mod && !_wcsicmp(path, Cur().path)) || !_wcsicmp(path, g_prevPath))) continue;
        DeleteFileW(path);  // fails on a copy some process still has mapped
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool NonceChar(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_'; }

// 1 = complete request, 0 = still being written (retry), -1 = invalid.
static int ParseTrigger(char* text, Request* r)
{
    memset(r, 0, sizeof *r);
    bool haveNonce = false, haveForce = false;
    char* line = text;
    while (*line) {
        char* end = strchr(line, '\n');
        if (!end) return haveForce ? -1 : 0;  // the last line must end with a newline
        *end = 0;
        if (end > line && end[-1] == '\r') end[-1] = 0;
        if (!strncmp(line, "build=", 6)) {
            if (strlen(line + 6) >= sizeof r->build) return -1;
            strcpy_s(r->build, line + 6);
        } else if (!strncmp(line, "nonce=", 6)) {
            const char* v = line + 6;
            size_t n = strlen(v);
            if (n == 0 || n >= sizeof r->nonce) return -1;
            for (size_t i = 0; i < n; ++i)
                if (!NonceChar(v[i])) return -1;
            strcpy_s(r->nonce, v);
            haveNonce = true;
        } else if (!strncmp(line, "force=", 6)) {
            r->force = line[6] == '1';
            haveForce = true;
        }
        line = end + 1;
    }
    if (!haveForce) return 0;
    return haveNonce ? 1 : -1;
}

static void PollTrigger()
{
    wchar_t path[MAX_PATH];
    DirFile(path, L"DRCoop.reload");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        g_incompletePolls = 0;
        g_deleteFails = 0;
        return;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;  // being written; next poll
    char text[512];
    DWORD got = 0;
    BOOL ok = ReadFile(f, text, sizeof text - 1, &got, nullptr);
    CloseHandle(f);
    if (!ok) return;
    text[got] = 0;
    Request r;
    int p = got == sizeof text - 1 ? -1 : ParseTrigger(text, &r);
    if (p == 0 && ++g_incompletePolls < 10) return;
    g_incompletePolls = 0;
    // Whoever deletes the trigger owns it: reload.py withdraws an untaken one by deleting it, so a trigger that is
    // gone now was withdrawn. Any other failure (open elsewhere, delete pending) waits for the next poll, and only
    // after ~5 s of that is the request taken anyway.
    if (!DeleteFileW(path)) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            Log("reload: DRCoop.reload was withdrawn before it was taken");
            return;
        }
        if (++g_deleteFails < 10) return;
        Log("reload: could not delete DRCoop.reload (error %lu)", e);
    }
    g_deleteFails = 0;
    if (p != 1) {
        Log("reload: DRCoop.reload is not a valid trigger: deleted");
        return;
    }
    if (!strcmp(r.nonce, g_lastNonce)) return;  // the same trigger again (its delete failed)
    strcpy_s(g_lastNonce, r.nonce);
    g_req = r;
    g_pending = true;
}

static bool Focused()
{
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

// Ctrl+Shift+F5 reloads whatever DRCoop.dll is in the folder, even the same build (force).
static void PollKey()
{
    bool down = (GetAsyncKeyState(VK_F5) & 0x8000) && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                (GetAsyncKeyState(VK_SHIFT) & 0x8000) && Focused();
    if (down && !g_keyDown && !g_pending) {
        memset(&g_req, 0, sizeof g_req);
        strcpy_s(g_req.nonce, "key");
        g_req.force = true;
        g_pending = true;
        Log("reload requested with Ctrl+Shift+F5");
    }
    g_keyDown = down;
}

// ---------------------------------------------------------------------------------------------
// The reload state machine

static void Finish(const char* result, const char* reason)
{
    char why[200];
    strncpy_s(why, reason ? reason : "", _TRUNCATE);
    OneLine(why);
    const Core& c = Cur();
    const unsigned long long ms = GetTickCount64() - g_reqStart;
    char text[512];
    snprintf(text, sizeof text, "nonce=%s\nresult=%s\nreason=%s\nbuild=%s\ngeneration=%u\nms=%llu\n", g_req.nonce,
             result, why, c.mod ? c.buildId : "", g_generation, ms);
    if (!WriteAtomic(L"DRCoop.reload.result", text))
        Log("reload: could not write DRCoop.reload.result (error %lu)", GetLastError());
    Log("reload %s: %s%s%s (build %s, generation %u, %llu ms)", g_req.nonce, result, why[0] ? ": " : "", why,
        c.mod ? c.buildId : "none", g_generation, ms);
    WriteHot();
    CleanCache(false);
    memset(&g_req, 0, sizeof g_req);
}

// Drops the incoming core (its DllMain only logged a line, CoopInit was not called) and its cache copy.
static void DropNext()
{
    Core& n = Next();
    if (n.mod) FreeLibrary(n.mod);
    n.mod = nullptr;
    if (n.path[0]) DeleteFileW(n.path);
    n.path[0] = 0;
}

// True once the current retried phase (g_phaseStart) has run for RetryTimeout().
static bool Late() { return GetTickCount64() - g_phaseStart >= RetryTimeout(); }

// The old CoopResume, each frame until it is back. 0 = not now (nothing changed): retried up to the timeout.
// A core that faults, fails or never comes back is switched off and the loader refuses later reloads, since
// its patches may be partly in.
static void StepResume()
{
    Core& c = Cur();
    g_handoff.why[0] = 0;
    DWORD code;
    const int r = SafeResume(c, &code);
    if (r == 1 && !code) {
        g_state = kIdle;
        Finish("refused", g_refusal);
        return;
    }
    char why[160];
    if (code) snprintf(why, sizeof why, "CoopResume faulted (0x%08lx)", code);
    else snprintf(why, sizeof why, "CoopResume: %.120s", g_handoff.why[0] ? g_handoff.why : r == 0 ? "not now" : "failed");
    if (r == 0 && !code && !Late()) {
        if (!g_retryLogged) Log("reload %s: %s; retrying", g_req.nonce, why);
        g_retryLogged = true;
        return;
    }
    c.dead = true;
    g_dirty = true;
    g_state = kIdle;
    char both[200];
    snprintf(both, sizeof both, "%.70s; %.80s: the core is off, restart the game", g_refusal, why);
    Finish("failed", both);
}

static void RefuseAndResume(const char* reason)
{
    strncpy_s(g_refusal, reason, _TRUNCATE);
    DropNext();
    g_state = kResuming;
    g_phaseStart = GetTickCount64();
    g_retryLogged = false;
    StepResume();
}

// One CoopInit try for kStarting: 1 started, 0 failed (why set), -1 asked to retry within the timeout.
static int TryInit(Core& c, uint32_t gen, char* why, size_t cch)
{
    const int r = InitCore(c, gen, why, cch);
    if (r >= 0) return r;
    if (!Late()) {
        if (!g_retryLogged) Log("reload %s: %s; retrying", g_req.nonce, why);
        g_retryLogged = true;
        return -1;
    }
    char last[160];
    strncpy_s(last, why, _TRUNCATE);
    snprintf(why, cch, "still not started after %lu ms (%.120s)", RetryTimeout(), last);
    return 0;
}

// kStarting: CoopInit of the incoming core, each frame while it says "not now". If it fails, the previous cache
// copy is mapped and started again the same way.
static void StepStart()
{
    const uint32_t gen = g_generation + 1;
    char why[200];
    if (!g_rollingBack) {
        Core& n = Next();
        const int r = TryInit(n, gen, why, sizeof why);
        if (r < 0) return;
        if (r > 0) {
            g_cur = 1 - g_cur;
            g_generation = gen;
            g_state = kIdle;
            Finish("ok", nullptr);
            return;
        }
        Log("reload: the new core did not start: %s", why);
        DiscardCore(n);
        if (n.path[0]) DeleteFileW(n.path);
        n.path[0] = 0;
        if (!g_startHadOld || g_dirty) {
            g_state = kNoCore;
            Finish("failed", why);
            return;
        }
        strncpy_s(g_startWhy, why, _TRUNCATE);
        Core& o = Cur();  // its module was freed by the swap; o.path is still on disk
        if (const char* err = LoadCore(o)) {
            snprintf(why, sizeof why, "%s", err);
        } else {
            g_rollingBack = true;
            g_phaseStart = GetTickCount64();
            g_retryLogged = false;
        }
    }
    if (g_rollingBack) {
        Core& o = Cur();
        const int r = TryInit(o, gen, why, sizeof why);
        if (r < 0) return;
        if (r > 0) {
            g_generation = gen;
            g_state = kIdle;
            Finish("rolledback", g_startWhy);
            return;
        }
    }
    Log("reload: the old core did not start again either: %s", why);
    DiscardCore(Cur());
    g_state = kNoCore;
    char both[200];
    snprintf(both, sizeof both, "%.90s; old core: %.90s", g_startWhy, why);
    Finish("failed", both);
}

static void StartIncoming(bool hadOld)
{
    g_startHadOld = hadOld;
    g_rollingBack = false;
    g_startWhy[0] = 0;
    g_state = kStarting;
    g_phaseStart = GetTickCount64();
    g_retryLogged = false;
    StepStart();
}

static void Preflight()
{
    g_pending = false;
    g_reqStart = GetTickCount64();
    g_handoff.why[0] = 0;
    Log("reload %s: requested (build %s, force %d)", g_req.nonce, g_req.build[0] ? g_req.build : "any", g_req.force ? 1 : 0);
    if (g_dirty) {
        Finish("refused", "an earlier core was left half installed: restart the game");
        return;
    }
    Core& n = Next();
    memset(&n, 0, sizeof n);
    wchar_t src[MAX_PATH];
    DirFile(src, L"DRCoop.dll");
    CachePath(n.path, ++g_seq);
    if (!CopyFileW(src, n.path, FALSE)) {
        char why[80];
        snprintf(why, sizeof why, "could not copy DRCoop.dll to the cache (error %lu)", GetLastError());
        n.path[0] = 0;
        Finish("refused", why);
        return;
    }
    if (!HrBuildIdOfFile(n.path, n.buildId, sizeof n.buildId)) {
        DropNext();
        Finish("refused", "could not read the cache copy");
        return;
    }
    if (g_req.build[0] && strcmp(g_req.build, n.buildId) != 0) {
        char why[120];
        snprintf(why, sizeof why, "DRCoop.dll is %s, the trigger wants %s (stale or half-copied)", n.buildId, g_req.build);
        DropNext();
        Finish("refused", why);
        return;
    }
    if (g_state == kIdle && !g_req.force && !strcmp(n.buildId, Cur().buildId)) {
        DropNext();
        Finish("unchanged", nullptr);
        return;
    }
    if (const char* err = LoadCore(n)) {
        char why[220];
        snprintf(why, sizeof why, "new core: %s", err);
        DropNext();
        Finish("refused", why);
        return;
    }
    if (g_state == kNoCore) {  // nothing to take out first
        StartIncoming(false);
        return;
    }
    g_state = kPreparing;
    g_phaseStart = GetTickCount64();
    g_shutdownPending = false;
    g_retryLogged = false;
    Log("reload %s: new core %s mapped, preparing the old one", g_req.nonce, n.buildId);
}

static void StepPrepare()
{
    Core& c = Cur();
    DWORD code;
    const bool late = Late();
    char why[200];
    if (!g_shutdownPending) {
        g_handoff.why[0] = 0;
        int r = SafePrepare(c, &code);
        if (r < 0) {
            if (code) snprintf(why, sizeof why, "CoopPrepare faulted (0x%08lx)", code);
            else snprintf(why, sizeof why, "%.160s", g_handoff.why[0] ? g_handoff.why : "CoopPrepare refused");
            RefuseAndResume(why);
            return;
        }
        if (r == 0) {
            if (late) {
                snprintf(why, sizeof why, "the core was not ready after %lu ms (unpause and retry)", RetryTimeout());
                RefuseAndResume(why);
            }
            return;
        }
        g_shutdownPending = true;
    }
    memset(&g_rep, 0, sizeof g_rep);
    g_rep.size = sizeof g_rep;
    int s = SafeShutdown(c, &g_rep, &code);
    if (s == 1 && !code) {
        g_rangeN = ShutdownRanges(c, g_rep, g_ranges, static_cast<int>(_countof(g_ranges)));
        g_state = kDraining;
        g_drainFrame = 0;
        g_busyLogs = 0;
        g_lastBusy[0] = 0;
        Log("reload %s: old core restored %d patches; draining %d ranges", g_req.nonce, g_rep.restored, g_rangeN);
        return;
    }
    g_rep.why[sizeof g_rep.why - 1] = 0;
    if (code) snprintf(why, sizeof why, "CoopShutdown faulted (0x%08lx)", code);
    else snprintf(why, sizeof why, "%.160s", g_rep.why[0] ? g_rep.why : "CoopShutdown refused");
    if (code || late) {
        RefuseAndResume(why);
        return;
    }
    if (!g_retryLogged) Log("reload %s: %s; retrying", g_req.nonce, why);
    g_retryLogged = true;
}

static void Swap()
{
    Core& o = Cur();
    DWORD code;
    SafeFinalize(o, &code);
    if (code) Log("reload: CoopFinalize faulted (0x%08lx)", code);
    FreeLibrary(o.mod);
    if (GetModuleHandleW(o.path)) Log("reload: old core still mapped (pinned): %ls", o.path);
    o.mod = nullptr;
    o.inited = false;
    wcscpy_s(g_prevPath, o.path);
    StartIncoming(true);
}

// The main thread (this one) is not scanned: no core frame sits between the game and the loader's hook, and its
// older frames keep stale values from startup (CoopInit ran on this stack) that would never clear.
// Each different busy reason is logged (up to 8 per reload), to tell a stuck thread from stale stack values.
static void StepDrain()
{
    char why[200];
    if (HrDrain(g_ranges, g_rangeN, why, sizeof why)) {
        Log("reload %s: drain clean after %d frame(s)", g_req.nonce, g_drainFrame + 1);
        Swap();
        return;
    }
    // (a rip or register hit counts as the same while thread and register stay: a spinning rip moves around)
    const char* eq = strchr(why, '=');
    const size_t key = eq ? static_cast<size_t>(eq - why) : strlen(why) + 1;
    if (strncmp(why, g_lastBusy, key) != 0 && g_busyLogs < 8) {
        Log("reload %s: drain busy: %s", g_req.nonce, why);
        strcpy_s(g_lastBusy, why);
        ++g_busyLogs;
    }
    const int limit = DrainLimit();
    if (++g_drainFrame >= limit) {
        char reason[220];
        snprintf(reason, sizeof reason, "drain busy for %d frames: %.150s", limit, why);
        RefuseAndResume(reason);
    }
}

static void OnFrame()
{
    ++g_tick;
    if (g_state == kIdle || g_state == kNoCore) {
        if (g_cfg.hotKey) {
            if (GetAsyncKeyState(VK_F5) & 0x8000) PollKey();
            else g_keyDown = false;
        }
        if (!g_pending && g_tick % 30 == 0) PollTrigger();
        if (g_pending) Preflight();
    }
    switch (g_state) {
    case kIdle: {
        Core& c = Cur();
        if (c.inited && !c.dead) {
            DWORD code;
            SafeFrame(c, &code);
            if (code) {
                c.dead = true;
                Log("the core faulted in CoopFrame (0x%08lx): it is off until a reload", code);
            }
        }
        break;
    }
    case kPreparing: StepPrepare(); break;
    case kDraining: StepDrain(); break;
    case kResuming: StepResume(); break;
    case kStarting: StepStart(); break;
    case kNoCore: break;
    }
}

// Patched into the frame slot. Runs before the game's own unit loop, like DRCoop's hook with HotReload=0.
static void FrameHook(void* self)
{
    OnFrame();
    g_origFrame(self);
}

// ---------------------------------------------------------------------------------------------
// Startup

HrStartResult HrStart(const HrConfig& cfg)
{
    g_cfg = cfg;
    if (!cfg.dir || wcslen(cfg.dir) > MAX_PATH - 64 || !cfg.frameSlot) {
        Log("hot reload off: the game folder path is too long");
        return kHrFallback;
    }
    wcscpy_s(g_dir, cfg.dir);
    if (!g_handoff.size) {
        g_handoff.size = sizeof g_handoff;
        g_handoff.version = COOP_HANDOFF_VERSION;
    }

    wchar_t path[MAX_PATH];
    DirFile(path, L"DRCoop.reload");
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        if (DeleteFileW(path)) Log("removed a stale DRCoop.reload");
        else Log("could not remove a stale DRCoop.reload (error %lu)", GetLastError());
    }
    DirFile(path, L"DRCoop-cache");
    CreateDirectoryW(path, nullptr);
    CleanCache(true);

    if (*cfg.frameSlot != cfg.expectedOrig) {
        Log("hot reload off: the frame slot holds %p, expected %p (another mod hooked it)", *cfg.frameSlot,
            cfg.expectedOrig);
        return kHrFallback;
    }
    Core& c = Cur();
    memset(&c, 0, sizeof c);
    wchar_t src[MAX_PATH];
    DirFile(src, L"DRCoop.dll");
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) return kHrFallback;  // the normal path logs it
    g_seq = 0;
    CachePath(c.path, g_seq);
    if (!CopyFileW(src, c.path, FALSE)) {
        Log("hot reload off: could not copy DRCoop.dll to the cache (error %lu)", GetLastError());
        return kHrFallback;
    }
    if (!HrBuildIdOfFile(c.path, c.buildId, sizeof c.buildId)) {
        Log("hot reload off: could not read the cache copy");
        DeleteFileW(c.path);
        return kHrFallback;
    }
    if (const char* err = LoadCore(c)) {
        Log("hot reload off: DRCoop.dll: %s", err);
        DeleteFileW(c.path);
        return kHrFallback;
    }

    DWORD old;
    if (!VirtualProtect(cfg.frameSlot, sizeof(void*), PAGE_READWRITE, &old)) {
        Log("hot reload off: VirtualProtect failed on the frame slot (error %lu)", GetLastError());
        FreeLibrary(c.mod);
        c.mod = nullptr;
        DeleteFileW(c.path);
        return kHrFallback;
    }
    g_origFrame = reinterpret_cast<HrUpdateFn>(*cfg.frameSlot);
    *cfg.frameSlot = reinterpret_cast<void*>(&FrameHook);
    VirtualProtect(cfg.frameSlot, sizeof(void*), old, &old);

    g_generation = 0;
    char why[200];
    if (InitCore(c, 0, why, sizeof why) == 1) {  // ("not now" is for runtime inits only: a failure here)
        g_state = kIdle;
        Log("hot reload on: core %ls, build %s%s", c.path, c.buildId, cfg.hotKey ? "; Ctrl+Shift+F5 reloads" : "");
    } else {
        Log("hot reload on, but the core did not start: %s (fix it and reload)", why);
        DiscardCore(c);
        g_state = kNoCore;
    }
    WriteHot();
    return kHrActive;
}

#ifdef HOTRELOAD_TESTS
void HrGetStatus(HrStatus* out)
{
    memset(out, 0, sizeof *out);
    const Core& c = Cur();
    out->core = c.mod;
    out->generation = g_generation;
    if (c.mod) {
        strcpy_s(out->buildId, c.buildId);
        wcscpy_s(out->cachePath, c.path);
    }
    out->state = g_dirty ? "failed" : kStateNames[g_state];
}
#endif
