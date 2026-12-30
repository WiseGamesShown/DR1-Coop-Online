// Undo log: see patchlog.h.
//
// While the other threads are frozen nothing here may use the heap or log (a suspended thread may hold the heap
// lock): only SuspendThread's results, GetThreadContext/SetThreadContext, memory reads, VirtualProtect and
// FlushInstructionCache. The thread list for the RIP checks is walked with NtGetNextThread once frozen (system calls
// only), so it has every thread the freezer stopped; a Toolhelp list opened before freezing is the fallback.
#include "patchlog.h"

#include <tlhelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace patchlog {
namespace {

PatchRec g_rec[kMaxRecords];
int      g_recN;
bool     g_restored;  // RestoreAll put the original bytes back

struct Stub {
    uint8_t* p;
    size_t   size;
};
Stub g_stub[kMaxStubs];
int  g_stubN;

struct Veh {
    PVOID                       handle;
    PVECTORED_EXCEPTION_HANDLER fn;
    ULONG                       first;
    bool                        wanted;  // added and not given up: RestoreVehs adds it back
};
Veh g_veh[kVehSlots];

bool     g_drArmed;
uint64_t g_drMask;  // the DR7 bits ArmDebugRegs used

LogFn    g_log;
FreezeFn g_freeze;
ThawFn   g_thaw;
bool     g_frozenWrites;

struct Threads {
    HANDLE h[kMaxThreads];
    int    n;
};
Threads g_writeThreads;    // for frozen writes (SetFrozenWrites)
Threads g_restoreThreads;  // for RestoreAll
Threads g_frozenThreads;   // walked while frozen, closed after the thaw

// Walks this process' threads only, with system calls (no heap): usable while the others are frozen.
using NtGetNextThreadFn = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
NtGetNextThreadFn g_ntNext;
bool              g_ntLooked;
constexpr ACCESS_MASK kThreadAccess = THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;

#ifdef DRCOOP_TESTS
int g_failProtect;
#endif

constexpr int kFrozenAttempts = 50;  // a thread inside the bytes: thaw, wait 1 ms, try again
#ifdef DRCOOP_TESTS
int g_frozenAttempts = kFrozenAttempts;
int FrozenAttempts() { return g_frozenAttempts; }
#else
constexpr int FrozenAttempts() { return kFrozenAttempts; }
#endif

const char kAsIs[] = "%s";  // (not a literal at the call: tools\logrules.py checks each Log format below instead)

void Log(const char* fmt, ...)
{
    if (!g_log) return;
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    g_log(kAsIs, line);
}

void Why(char* why, size_t whyLen, const char* fmt, ...)
{
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (why && whyLen) strncpy_s(why, whyLen, line, _TRUNCATE);
    Log("patchlog: refused: %s", line);
}

void Hex(const uint8_t* b, int n, char* out, size_t cap)
{
    size_t k = 0;
    for (int i = 0; i < n && k + 3 < cap; ++i) k += static_cast<size_t>(snprintf(out + k, cap - k, "%02x", b[i]));
    if (k < cap) out[k] = 0;
}

bool SafeRead(const uint8_t* at, uint8_t* out, int len)
{
    __try {
        for (int i = 0; i < len; ++i) out[i] = reinterpret_cast<const volatile uint8_t*>(at)[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool Protect(void* p, size_t n, DWORD prot, DWORD* old)
{
#ifdef DRCOOP_TESTS
    if (g_failProtect && --g_failProtect == 0) {
        SetLastError(ERROR_ACCESS_DENIED);
        return false;
    }
#endif
    return VirtualProtect(p, n, prot, old) != 0;
}

// One write: protection opened and put back, an aligned 8-byte slot as one store, code flushed. No heap, no log.
bool RawWrite(uint8_t* at, const uint8_t* bytes, int len, bool code)
{
    DWORD old;
    if (!Protect(at, static_cast<size_t>(len), code ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old)) return false;
    if (len == 8 && (reinterpret_cast<uintptr_t>(at) & 7) == 0) {
        uint64_t v;
        memcpy(&v, bytes, 8);
        *reinterpret_cast<volatile uint64_t*>(at) = v;
    } else {
        for (int i = 0; i < len; ++i) reinterpret_cast<volatile uint8_t*>(at)[i] = bytes[i];
    }
    DWORD tmp;
    VirtualProtect(at, static_cast<size_t>(len), old, &tmp);  // (a failure leaves the page writable: harmless)
    if (code) FlushInstructionCache(GetCurrentProcess(), at, static_cast<size_t>(len));
    return true;
}

// Every other thread of the process, opened before freezing (the snapshot uses the heap). Also looks up
// NtGetNextThread for WalkThreads (not while frozen: GetProcAddress may take a lock).
void OpenThreads(Threads& t)
{
    if (!g_ntLooked) {
        g_ntLooked = true;
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
            g_ntNext = reinterpret_cast<NtGetNextThreadFn>(reinterpret_cast<void*>(GetProcAddress(nt, "NtGetNextThread")));
    }
    t.n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    THREADENTRY32 te = {};
    te.dwSize = sizeof(te);
    for (BOOL more = Thread32First(snap, &te); more && t.n < kMaxThreads; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE h = OpenThread(kThreadAccess, FALSE, te.th32ThreadID);
        if (h) t.h[t.n++] = h;
    }
    CloseHandle(snap);
}

void CloseThreads(Threads& t)
{
    for (int i = 0; i < t.n; ++i) CloseHandle(t.h[i]);
    t.n = 0;
}

// Frozen only: every other thread into g_frozenThreads, also those started after `before` was opened (the freezer
// stopped them too). Returns that list, or `before` without NtGetNextThread or past kMaxThreads. The caller closes
// g_frozenThreads after the thaw.
const Threads& WalkThreads(const Threads& before)
{
    Threads& t = g_frozenThreads;
    t.n = 0;
    if (!g_ntNext) return before;
    const DWORD self = GetCurrentThreadId();
    HANDLE cur = nullptr, drop = nullptr;  // drop: a cursor handle not kept in the list
    for (;;) {
        HANDLE next = nullptr;
        if (g_ntNext(GetCurrentProcess(), cur, kThreadAccess, 0, 0, &next) < 0) break;  // no more threads
        if (drop) CloseHandle(drop);
        drop = nullptr;
        cur = next;
        if (GetThreadId(next) == self) {
            drop = next;
            continue;
        }
        if (t.n == kMaxThreads) {
            CloseHandle(next);
            CloseThreads(t);
            return before;
        }
        t.h[t.n++] = next;
    }
    if (drop) CloseHandle(drop);
    return t;
}

uintptr_t Rip(HANDLE h)
{
    alignas(16) CONTEXT c = {};
    c.ContextFlags = CONTEXT_CONTROL;
    return GetThreadContext(h, &c) ? static_cast<uintptr_t>(c.Rip) : 0;
}

// Frozen only: true when a thread's RIP is inside [at, at + len).
bool RipIn(const Threads& t, const uint8_t* at, int len)
{
    const uintptr_t lo = reinterpret_cast<uintptr_t>(at), hi = lo + static_cast<uintptr_t>(len);
    for (int i = 0; i < t.n; ++i) {
        uintptr_t ip = Rip(t.h[i]);
        if (ip >= lo && ip < hi) return true;
    }
    return false;
}

// Frozen only: the code record some thread's RIP is inside, or -1.
int BusyCodeRecord(const Threads& t)
{
    for (int i = 0; i < t.n; ++i) {
        const uintptr_t ip = Rip(t.h[i]);
        if (!ip) continue;
        for (int k = 0; k < g_recN; ++k) {
            const uintptr_t lo = reinterpret_cast<uintptr_t>(g_rec[k].at);
            if (g_rec[k].code && ip >= lo && ip < lo + g_rec[k].len) return k;
        }
    }
    return -1;
}

enum WriteResult { kWritten, kProtectFailed, kBusy, kNoFreeze };

// Code bytes while the others are frozen (frozen-writes mode), retried while a thread runs them; else a plain write.
// kBusy: a thread was inside the bytes on some attempt; kNoFreeze: the freezer never managed to suspend the others.
WriteResult Write(uint8_t* at, const uint8_t* bytes, int len, bool code)
{
    if (!code || !g_frozenWrites || !g_freeze || !g_thaw) return RawWrite(at, bytes, len, code) ? kWritten : kProtectFailed;
    bool sawInside = false;
    for (int attempt = 0; attempt < FrozenAttempts(); ++attempt) {
        if (g_freeze()) {  // (0: nothing was suspended)
            const bool inside = RipIn(WalkThreads(g_writeThreads), at, len);
            const bool ok = !inside && RawWrite(at, bytes, len, code);
            g_thaw();
            CloseThreads(g_frozenThreads);
            if (!inside) return ok ? kWritten : kProtectFailed;
            sawInside = true;
        } else {  // not frozen, so the heap is usable: take a fresh thread list (one may have started since)
            CloseThreads(g_writeThreads);
            OpenThreads(g_writeThreads);
        }
        Sleep(1);
    }
    return sawInside ? kBusy : kNoFreeze;
}

void ClearDebugRegs(HANDLE h)
{
    alignas(16) CONTEXT c = {};
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(h, &c) || !(c.Dr7 & g_drMask)) return;
    c.Dr0 = c.Dr1 = 0;
    c.Dr7 &= ~g_drMask;
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    SetThreadContext(h, &c);
}

// The record before i on the same address, or -1.
int PrevOnAddress(int i)
{
    for (int j = i - 1; j >= 0; --j)
        if (g_rec[j].at == g_rec[i].at) return j;
    return -1;
}

// The record after i on the same address, or -1.
int NextOnAddress(int i)
{
    for (int j = i + 1; j < g_recN; ++j)
        if (g_rec[j].at == g_rec[i].at) return j;
    return -1;
}

}  // namespace

void SetLog(LogFn log) { g_log = log; }

void SetFreezer(FreezeFn freeze, ThawFn thaw)
{
    g_freeze = freeze;
    g_thaw = thaw;
}

void SetFrozenWrites(bool on)
{
    if (on == g_frozenWrites) return;
    g_frozenWrites = on;
    if (on && g_freeze) OpenThreads(g_writeThreads);
    else CloseThreads(g_writeThreads);
}

bool LoggedWrite(void* atv, const void* bytesv, size_t len, bool code, const char* what)
{
    uint8_t* at = static_cast<uint8_t*>(atv);
    const uint8_t* bytes = static_cast<const uint8_t*>(bytesv);
    const int n = static_cast<int>(len);
    if (!what) what = "?";
    if (!at || len == 0 || len > 8) {
        Log("patchlog: %s@%p: bad length %zu", what, at, len);
        return false;
    }
    if (g_restored) {
        Log("patchlog: %s@%p refused: the patches are restored (reload in progress)", what, at);
        return false;
    }
    if (g_recN >= kMaxRecords) {
        Log("patchlog: %s@%p refused: all %d records used", what, at, kMaxRecords);
        return false;
    }
    int last = -1;
    for (int i = g_recN - 1; i >= 0 && last < 0; --i) {
        const PatchRec& r = g_rec[i];
        if (r.at >= at + n || at >= r.at + r.len) continue;
        if (r.at != at || r.len != len) {
            Log("patchlog: %s@%p refused: overlaps %s@%p", what, at, r.what, r.at);
            return false;
        }
        last = i;
    }
    uint8_t cur[8];
    if (!SafeRead(at, cur, n)) {
        Log("patchlog: %s@%p refused: not readable", what, at);
        return false;
    }
    if (last >= 0) {
        const PatchRec& r = g_rec[last];
        if (memcmp(cur, bytes, len) == 0) {
            Log("patchlog: %s@%p refused: already patched by %s", what, at, r.what);
            return false;
        }
        if (memcmp(cur, r.mine, len) != 0) {
            Log("patchlog: %s@%p refused: changed by someone else since %s", what, at, r.what);
            return false;
        }
    }
    PatchRec& rec = g_rec[g_recN];
    rec = {};
    rec.at = at;
    rec.len = static_cast<uint8_t>(len);
    rec.code = code;
    memcpy(rec.orig, cur, len);
    memcpy(rec.mine, bytes, len);
    rec.what = what;
    const WriteResult wr = Write(at, bytes, n, code);
    if (wr != kWritten) {
        if (wr == kBusy) Log("patchlog: %s@%p not written: a thread kept running those bytes", what, at);
        else if (wr == kNoFreeze) Log("patchlog: %s@%p not written: could not suspend the other threads", what, at);
        else Log("patchlog: %s@%p not written: VirtualProtect failed (%lu)", what, at, GetLastError());
        return false;
    }
    ++g_recN;
    return true;
}

uint8_t* AllocNear(uintptr_t target, size_t size)
{
    if (g_stubN >= kMaxStubs) {
        Log("patchlog: all %d stubs used", kMaxStubs);
        return nullptr;
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t base = target & ~(gran - 1);
    for (uintptr_t d = gran; d < 0x60000000; d += gran) {
        for (int dir = 0; dir < 2; ++dir) {
            uintptr_t a = dir == 0 ? base + d : base - d;
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(a), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
                const uintptr_t page = si.dwPageSize;
                g_stub[g_stubN++] = {static_cast<uint8_t*>(p), (size + page - 1) & ~(page - 1)};
                return static_cast<uint8_t*>(p);
            }
        }
    }
    return nullptr;
}

void SealStub(uint8_t* stub, size_t size)
{
    DWORD old;
    VirtualProtect(stub, size, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), stub, size);
}

void ReleaseStub(uint8_t* stub)
{
    for (int i = 0; i < g_stubN; ++i) {
        if (g_stub[i].p != stub) continue;
        VirtualFree(stub, 0, MEM_RELEASE);
        g_stub[i] = g_stub[--g_stubN];
        return;
    }
}

void FreeStubs()
{
    for (int i = 0; i < g_stubN; ++i) VirtualFree(g_stub[i].p, 0, MEM_RELEASE);
    g_stubN = 0;
}

int StubCount() { return g_stubN; }

int StubRanges(uintptr_t* lo, uintptr_t* hi, int max)
{
    int n = 0;
    for (int i = 0; i < g_stubN && n < max; ++i, ++n) {
        lo[n] = reinterpret_cast<uintptr_t>(g_stub[i].p);
        hi[n] = lo[n] + g_stub[i].size;
    }
    return n;
}

bool AddVeh(VehSlot slot, ULONG first, PVECTORED_EXCEPTION_HANDLER fn)
{
    Veh& v = g_veh[slot];
    if (v.handle) return true;
    v.handle = AddVectoredExceptionHandler(first, fn);
    v.fn = fn;
    v.first = first;
    v.wanted = v.handle != nullptr;
    return v.wanted;
}

void RemoveVehs()
{
    for (Veh& v : g_veh) {
        if (v.handle) RemoveVectoredExceptionHandler(v.handle);
        v.handle = nullptr;
    }
}

void RestoreVehs()
{
    for (Veh& v : g_veh)
        if (v.wanted && !v.handle && v.fn) v.handle = AddVectoredExceptionHandler(v.first, v.fn);
}

int VehCount()
{
    int n = 0;
    for (const Veh& v : g_veh) n += v.handle ? 1 : 0;
    return n;
}

bool ArmDebugRegs(uintptr_t dr0, uintptr_t dr1, uint64_t dr7Set, uint64_t dr7Mask)
{
    alignas(16) CONTEXT c = {};
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &c)) return false;
    c.Dr0 = dr0;
    c.Dr1 = dr1;
    c.Dr7 = (c.Dr7 & ~dr7Mask) | dr7Set;
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    g_drArmed = true;
    g_drMask |= dr7Mask;
    return SetThreadContext(GetCurrentThread(), &c) != 0;
}

bool DebugRegsArmed() { return g_drArmed; }

bool CheckAll(char* why, size_t whyLen)
{
    for (int i = 0; i < g_recN; ++i) {
        const PatchRec& r = g_rec[i];
        const int next = NextOnAddress(i);
        uint8_t cur[8];
        const uint8_t* want = r.mine;
        if (next >= 0) {  // stacked: the later record must have found ours
            if (memcmp(r.mine, g_rec[next].orig, r.len) == 0) continue;
            memcpy(cur, g_rec[next].orig, r.len);
        } else if (!SafeRead(r.at, cur, r.len)) {
            Why(why, whyLen, "%s@%p is not readable", r.what, r.at);
            return false;
        } else if (memcmp(cur, want, r.len) == 0) {
            continue;
        }
        char have[20], ours[20];
        Hex(cur, r.len, have, sizeof(have));
        Hex(want, r.len, ours, sizeof(ours));
        Why(why, whyLen, "%s@%p holds %s, not ours (%s): changed by someone else", r.what, r.at, have, ours);
        return false;
    }
    return true;
}

int RestoreAll(char* why, size_t whyLen)
{
    if (g_restored) {
        Why(why, whyLen, "already restored");
        return -1;
    }
    if (!CheckAll(why, whyLen)) return -1;
    Threads& before = g_restoreThreads;
    const Threads* tp = &before;
    bool frozen = false;
    if (g_freeze && g_thaw) {
        OpenThreads(before);
        if (!g_freeze()) {
            CloseThreads(before);
            Why(why, whyLen, "could not suspend the other threads");
            return -1;
        }
        frozen = true;
        tp = &WalkThreads(before);
        const int busy = BusyCodeRecord(*tp);
        if (busy >= 0) {
            g_thaw();
            CloseThreads(g_frozenThreads);
            CloseThreads(before);
            Why(why, whyLen, "retry: a thread is inside %s@%p", g_rec[busy].what, g_rec[busy].at);
            return -1;
        }
    }
    const Threads& t = *tp;
    int failedAt = -1;
    DWORD err = 0;
    for (int i = g_recN - 1; i >= 0; --i) {
        if (!RawWrite(g_rec[i].at, g_rec[i].orig, g_rec[i].len, g_rec[i].code)) {
            failedAt = i;
            err = GetLastError();
            break;
        }
    }
    if (failedAt >= 0) {  // ours back over what was restored: the old core is whole again
        for (int k = failedAt + 1; k < g_recN; ++k) RawWrite(g_rec[k].at, g_rec[k].mine, g_rec[k].len, g_rec[k].code);
    } else if (g_drArmed) {
        for (int i = 0; i < t.n && frozen; ++i) ClearDebugRegs(t.h[i]);
        ClearDebugRegs(GetCurrentThread());
    }
    if (frozen) g_thaw();
    CloseThreads(g_frozenThreads);
    CloseThreads(before);
    if (failedAt >= 0) {
        Why(why, whyLen, "VirtualProtect failed on %s@%p (error %lu); every patch put back", g_rec[failedAt].what,
            g_rec[failedAt].at, err);
        return -1;
    }
    if (g_drArmed) {
        if (!frozen) Log("patchlog: debug registers cleared on this thread only (no freezer)");
        g_drArmed = false;
    }
    g_restored = true;
    return g_recN;
}

int ReapplyAll(char* why, size_t whyLen)
{
    if (!g_restored) return 1;
    // All or nothing: each address must still hold its first record's original (later records chain from it).
    for (int i = 0; i < g_recN; ++i) {
        const PatchRec& r = g_rec[i];
        const int prev = PrevOnAddress(i);
        uint8_t cur[8];
        if (prev >= 0) {
            if (memcmp(g_rec[prev].mine, r.orig, r.len) == 0) continue;
            memcpy(cur, g_rec[prev].mine, r.len);
        } else if (!SafeRead(r.at, cur, r.len)) {
            Why(why, whyLen, "%s@%p is not readable; nothing put back", r.what, r.at);
            return -1;
        } else if (memcmp(cur, r.orig, r.len) == 0) {
            continue;
        }
        char have[20], orig[20];
        Hex(cur, r.len, have, sizeof(have));
        Hex(r.orig, r.len, orig, sizeof(orig));
        Why(why, whyLen, "%s@%p holds %s, not the original (%s): changed by someone else; nothing put back", r.what, r.at,
            have, orig);
        return -1;
    }
    Threads& t = g_restoreThreads;
    bool frozen = false;
    if (g_freeze && g_thaw) {  // frozen with no thread inside a code record, retried as Write does
        OpenThreads(t);
        bool froze = false;
        int busy = -1;
        for (int attempt = 0; attempt < FrozenAttempts(); ++attempt) {
            if (g_freeze()) {
                froze = true;
                busy = BusyCodeRecord(WalkThreads(t));
                if (busy < 0) {
                    frozen = true;  // (g_frozenThreads is closed after the thaw below)
                    break;
                }
                g_thaw();
                CloseThreads(g_frozenThreads);
            }
            Sleep(1);
        }
        if (!frozen) {
            CloseThreads(t);
            if (!froze) Why(why, whyLen, "could not suspend the other threads; nothing put back");
            else Why(why, whyLen, "a thread kept running %s@%p; nothing put back", g_rec[busy].what, g_rec[busy].at);
            return 0;
        }
    }
    int failedAt = -1;
    DWORD err = 0;
    for (int i = 0; i < g_recN; ++i) {
        if (!RawWrite(g_rec[i].at, g_rec[i].mine, g_rec[i].len, g_rec[i].code)) {
            failedAt = i;
            err = GetLastError();
            break;
        }
    }
    if (failedAt >= 0)  // the originals back over what was reapplied: still fully restored
        for (int k = failedAt - 1; k >= 0; --k) RawWrite(g_rec[k].at, g_rec[k].orig, g_rec[k].len, g_rec[k].code);
    if (frozen) g_thaw();
    CloseThreads(g_frozenThreads);
    CloseThreads(t);
    if (failedAt >= 0) {
        Why(why, whyLen, "VirtualProtect failed on %s@%p (error %lu); nothing put back", g_rec[failedAt].what,
            g_rec[failedAt].at, err);
        return -1;
    }
    g_restored = false;
    return 1;
}

bool Restored() { return g_restored; }
int RecordCount() { return g_recN; }
const PatchRec* Record(int i) { return i >= 0 && i < g_recN ? &g_rec[i] : nullptr; }

#ifdef DRCOOP_TESTS
void TestFrozenAttempts(int n) { g_frozenAttempts = n > 0 ? n : kFrozenAttempts; }

void TestReset()
{
    g_recN = 0;
    g_restored = false;
    g_stubN = 0;
    g_drArmed = false;
    g_drMask = 0;
    for (Veh& v : g_veh) v = {};
    g_failProtect = 0;
}

void TestFailProtect(int nth) { g_failProtect = nth; }
#endif

}  // namespace patchlog
