// Undo log for every change DRCoop makes to the game process, so a live reload can put the game back
// (notes\designs\live-reload.md section 4). No game dependencies: tests\patchlogtest.cpp links it.
//
// Every code byte, vtable slot or import slot DRCoop changes goes through LoggedWrite, which keeps the original
// and our bytes. Stubs come from AllocNear, the vectored handlers from AddVeh, debug registers from ArmDebugRegs.
// RestoreAll checks every record first, then puts them back in reverse order (all or nothing); ReapplyAll undoes
// that, also all or nothing. This file and AllocNear are the only places allowed to call VirtualProtect, VirtualAlloc,
// AddVectoredExceptionHandler and SetThreadContext (tools\check_patch_sites.py).
#pragma once
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

namespace patchlog {

constexpr int kMaxRecords = 768;  // ~41 slots + ~230 call sites + 64 wraps + others
constexpr int kMaxStubs   = 192;  // (11-25: the install made about 97 against the old 96; a full table loses the
                                  // last hooks installed without a crash: "patchlog: all N stubs used")
constexpr int kMaxThreads = 512;

struct PatchRec {
    uint8_t*    at;
    uint8_t     len;   // 1..8
    bool        code;  // instruction bytes (flushed, written frozen at runtime); else a pointer slot
    uint8_t     orig[8];
    uint8_t     mine[8];
    const char* what;
};

using LogFn    = void (*)(const char* fmt, ...);
using FreezeFn = int (*)(void);  // the loader's freezeOthers: suspend every other thread, 1 = frozen
using ThawFn   = void (*)(void);

void SetLog(LogFn log);
// The loader's freeze functions (null: none, as at startup and with HotReload=0).
void SetFreezer(FreezeFn freeze, ThawFn thaw);
// On: each code write suspends the other threads and refuses (after retries) while one's RIP is inside the bytes.
// Used by a runtime CoopInit (generation > 0); slot writes are aligned 8-byte stores, never frozen.
void SetFrozenWrites(bool on);

// Copies the original bytes, writes ours and records both. Refused (false, nothing written): a partial overlap with
// a record, the address already holding these same bytes of ours (a double patch), bytes changed by someone else
// since our last record there, a full table, or a failed VirtualProtect. Writing different bytes over our own record
// stacks a new record (WrapUpdate over a zombie update slot).
bool LoggedWrite(void* at, const void* bytes, size_t len, bool code, const char* what);

// Executable memory within rel32 reach of target (each takes a 64 KB granule), recorded for FreeStubs.
uint8_t* AllocNear(uintptr_t target, size_t size);
void     SealStub(uint8_t* stub, size_t size);  // read + execute, instruction cache flushed
void     ReleaseStub(uint8_t* stub);            // an unused stub (its patch failed)
void     FreeStubs();
int      StubCount();
int      StubRanges(uintptr_t* lo, uintptr_t* hi, int max);  // the committed page of each stub

// Vectored handlers: one handle per slot, so a second Add is a no-op.
enum VehSlot { kVehCrash, kVehWatch, kVehSlots };
bool AddVeh(VehSlot slot, ULONG first, PVECTORED_EXCEPTION_HANDLER fn);
void RemoveVehs();   // remembers which were on
void RestoreVehs();  // adds those back (CoopResume)
int  VehCount();

// DR0/DR1/DR7 on the calling thread (the PWATCH watchpoints); RestoreAll clears them on every thread.
bool ArmDebugRegs(uintptr_t dr0, uintptr_t dr1, uint64_t dr7Set, uint64_t dr7Mask);
bool DebugRegsArmed();

// Checks that each address still holds our last bytes (earlier records on it must chain: mine == later orig).
bool CheckAll(char* why, size_t whyLen);
// CheckAll, then (frozen, when a freezer is set; refused while a thread's RIP is inside a code record) every record
// back in reverse order, the debug registers cleared. A failed VirtualProtect writes ours back over what was restored.
// Returns the records restored, or -1 with nothing changed.
int  RestoreAll(char* why, size_t whyLen);
// After RestoreAll: our bytes back in forward order (a refused reload). All or nothing: each address must still hold
// the original, the writes are frozen (when a freezer is set; retried while a thread's RIP is inside a code record),
// and a failed VirtualProtect writes the originals back. A no-op while not restored. 1 = ours back; 0 = busy (no
// freeze, or a thread kept running a code record: retry later); -1 = refused (an address changed, a failed
// VirtualProtect). 0 and -1 leave everything restored.
int  ReapplyAll(char* why, size_t whyLen);
bool Restored();
int  RecordCount();
const PatchRec* Record(int i);

#ifdef DRCOOP_TESTS
void TestReset();                 // forget every record and stub (memory unchanged)
void TestFailProtect(int nth);    // the nth VirtualProtect from now fails (1 = the next), 0 = off
void TestFrozenAttempts(int n);   // tries of each frozen write or reapply (0 = the normal 50)
#endif

}  // namespace patchlog
