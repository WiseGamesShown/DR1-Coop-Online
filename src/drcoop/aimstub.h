// The stub behind P2's Water Gun and golf club controller loads (drcoop.cpp PatchAimFake): one definition of its bytes,
// its labels and its patched fields, shared with tests/nettest.cpp, which runs these exact bytes in its own process.
// Each label is the one before plus that instruction's length, and the branch offsets come from the labels, so a byte
// added or removed fails the size check below or the run in nettest, not the game.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace aimstub {

constexpr size_t kMovP2 = 0;                 // mov rcx, &g_p2 (imm64, 10)
constexpr size_t kLoadP2 = kMovP2 + 10;      // mov rcx, [rcx] (3)
constexpr size_t kTestP2 = kLoadP2 + 3;      // test rcx, rcx (3)
constexpr size_t kJzNoP2 = kTestP2 + 3;      // jz real (2)
constexpr size_t kCmpHolder = kJzNoP2 + 2;   // cmp [rbx+0x2F88], rcx: the item's holder (7)
constexpr size_t kJneHolder = kCmpHolder + 7;  // jne real (2)
constexpr size_t kMovFake = kJneHolder + 2;  // mov rcx, &g_aimFake (10)
constexpr size_t kLoadFake = kMovFake + 10;  // mov rcx, [rcx] (3)
constexpr size_t kTestFake = kLoadFake + 3;  // test rcx, rcx (3)
constexpr size_t kJzNoFake = kTestFake + 3;  // jz none (2)
constexpr size_t kIncUse = kJzNoFake + 2;    // lock inc qword [rcx + this site's use count] (8)
constexpr size_t kJmpFake = kIncUse + 8;     // jmp [rip+0] to site + 7, rcx = the fake (14)
constexpr size_t kNone = kJmpFake + 14;      // none: mov rcx, &g_aimFakeNone[k] (10)
constexpr size_t kIncNone = kNone + 10;      // lock inc qword [rcx] (4)
constexpr size_t kReal = kIncNone + 4;       // real: mov rcx, [rax+0x20DC8], the original load (7)
constexpr size_t kJmpReal = kReal + 7;       // jmp [rip+0] to site + 7 (14)
constexpr size_t kSize = kJmpReal + 14;

// The patched fields: three addresses, the use count's offset in the fake, the way back (twice).
constexpr size_t kP2Field = kMovP2 + 2, kFakeField = kMovFake + 2, kUsesField = kIncUse + 4,
                 kBackFakeField = kJmpFake + 6, kNoneField = kNone + 2, kBackRealField = kJmpReal + 6;

// The game's load each site holds (PatchAimFake checks it there); the stub's real path runs it.
constexpr uint8_t kLoad[] = {0x48, 0x8B, 0x88, 0xC8, 0x0D, 0x02, 0x00};  // mov rcx, [rax+0x20DC8]

// A rel8 branch of 2 bytes at `at` to `to`.
constexpr uint8_t Rel8(size_t at, size_t to) { return static_cast<uint8_t>(to - (at + 2)); }

constexpr uint8_t kCode[] = {
    0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0,              // kMovP2
    0x48, 0x8B, 0x09,                                // kLoadP2
    0x48, 0x85, 0xC9,                                // kTestP2
    0x74, Rel8(kJzNoP2, kReal),                      // kJzNoP2
    0x48, 0x39, 0x8B, 0x88, 0x2F, 0x00, 0x00,        // kCmpHolder
    0x75, Rel8(kJneHolder, kReal),                   // kJneHolder
    0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0,              // kMovFake
    0x48, 0x8B, 0x09,                                // kLoadFake
    0x48, 0x85, 0xC9,                                // kTestFake
    0x74, Rel8(kJzNoFake, kNone),                    // kJzNoFake
    0xF0, 0x48, 0xFF, 0x81, 0, 0, 0, 0,              // kIncUse
    0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // kJmpFake
    0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0,              // kNone
    0xF0, 0x48, 0xFF, 0x01,                          // kIncNone
    kLoad[0], kLoad[1], kLoad[2], kLoad[3], kLoad[4], kLoad[5], kLoad[6],  // kReal
    0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // kJmpReal
};
static_assert(sizeof(kCode) == kSize && kSize == 102, "every instruction at its label");
static_assert(kReal - (kJzNoP2 + 2) < 0x80 && kNone - (kJzNoFake + 2) < 0x80, "the rel8 branches reach");

// One site's stub into `out` (kSize bytes): the bytes, then its fields. `uses` is the offset of this site's use count in
// a fake controller, `back` the address after the patched 7-byte load.
inline void Fill(uint8_t* out, const void* p2At, const void* fakeAt, int32_t uses, uintptr_t back, const void* noneAt)
{
    memcpy(out, kCode, kSize);
    memcpy(out + kP2Field, &p2At, 8);
    memcpy(out + kFakeField, &fakeAt, 8);
    memcpy(out + kUsesField, &uses, 4);
    memcpy(out + kBackFakeField, &back, 8);
    memcpy(out + kNoneField, &noneAt, 8);
    memcpy(out + kBackRealField, &back, 8);
}

}  // namespace aimstub
