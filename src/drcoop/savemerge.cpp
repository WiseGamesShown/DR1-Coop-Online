// Save decoding and the character merge: see savemerge.h. Field offsets: notes/recon.md "Save file format".
#include "savemerge.h"

#include <string.h>

namespace savefile {
namespace {

void Checksums(const uint8_t* b, size_t n, uint16_t* sum, uint16_t* alt)
{
    uint32_t s = 0, a = 0;
    for (size_t i = 0; i < n; ++i) {
        s += b[i];
        a += (i % 2 == 0) ? b[i] : 0u - b[i];
    }
    *sum = uint16_t(s);
    *alt = uint16_t(a);
}

struct Span {
    uint32_t off, len;
};
// From the game's own save of the player (0x140337C80): level and growth (+0x1C..+0x2F, from the level
// manager); skill bits + PP totals; life (+0x6478); inventory selection (+0x647C); the skill-bit copy; the item
// in hand (+0x651C) and the 16 inventory slots (+0x6540, 0x24 bytes each); the outfit (+0x6780, 6 parts from
// uPlayer +0x14A4); growth stats (+0x63340, 2 x 7 u16) and the PP copy after them.
// The kill counters (gather 0x140336640-0x14033666F, load 0x1403385B6-0x1403385C5): +0x6498 KILLED (status object
// +0x3B0), +0x34 bare-hand kills (+0x3B4), +0x38 the running total the gather adds each save's new kills to. Without
// them a guest took over the host's KILLED count with the host's save (the owner, 11-24).
// The photo records (gather 0x1403364A3-0x140336637, from uPhoto [sMain+0x20DD8]): +0xA8 mScoopTotalCount (4096 u32,
// uPhoto +0x17B30: lifetime photos of each subject; its first u32 is already in {0x80, 0x2C}), +0x5F300 / +0x5F320
// the genre points and counts (8 u32 each, from +0x178F0 / +0x178D0), +0x5F340 mScoopCount (4096 u32, +0x1BB30: this
// play's count; a PP sticker taken has its id 0x80-0xE3 set). Without them a guest started with the host's stickers
// taken and photo stats, and its own session's photos never reached its own file (the owner, 11-24).
// The player's own flags (notes/reference/flags.md scope P; the bank is saved at +0x6B98 from sMain+0x20E58, 0x200
// bytes, gather 0x14033613A, load 0x14033832A): unlocks 0x860-0x87F (+0x6CA4), achievements 0xB00-0xB3F (+0x6CF8) and
// photographed subjects 0xB80-0xBFF (+0x6D08). In play each game keeps its own (rules::LocalFlagOf). Flag N is bit
// N & 7 of byte N / 8 (SetFlag 0x140014500). Not the play-time and ending achievements 0xB21, 0xB22 (+0x6CFC bits 1, 2)
// and 0xB30-0xB32 (+0x6CFE bits 0-2): shared (rules::SharedAchievementFlag), so they stay as in `into` (kCharacterBits).
// Not here: the album's entries (+0x5C count, 0x130 bytes each from +0x40D0, 30 at most): their pictures are the _Photo
// file, which a guest's co-op save never writes over its own, so its saved entries must stay the ones of its pictures.
// At a shared start the guest's game reads its own _Photo, so there its own entries go into the host's save (OwnAlbum).
constexpr Span kCharacter[] = {{0x1C, 0x14},    {0x34, 8},      {0x80, 0x2C},     {0xAC, 0x3FFC},  {0x6478, 4},
                               {0x647C, 1},     {0x6498, 4},    {0x6514, 8},      {0x651C, 0x264}, {0x6780, 0x18},
                               {0x6CA4, 4},     {0x6CF8, 4},    {0x6CFD, 1},      {0x6CFF, 1},     {0x6D08, 0x10},
                               {0x5F300, 0x40}, {0x5F340, 0x4000}, {0x63340, 0x34}};
// The achievement bytes with a shared flag: only the bits set in `take` come from `from`.
struct Bits {
    uint32_t off;
    uint8_t  take;
};
constexpr Bits kCharacterBits[] = {{0x6CFC, 0xF9}, {0x6CFE, 0xF8}};
// The status alone: level and growth, skill bits and PP totals (they end at +0xA7; +0xA8 starts mScoopTotalCount), the
// skill-bit copy, growth stats and the PP copy.
constexpr Span kStatus[] = {{0x1C, 0x14}, {0x80, 0x28}, {0x6514, 8}, {0x63340, 0x34}};

}  // namespace

bool Decode(const uint8_t* file, uint8_t* raw)
{
    for (size_t r = 0, f = 0; r < kMainRaw; r += 16, f += 20) {
        uint16_t s, a, fs, fa;
        Checksums(file + f, 16, &s, &a);
        memcpy(&fs, file + f + 16, 2);
        memcpy(&fa, file + f + 18, 2);
        if (s != fs || a != fa) return false;
        memcpy(raw + r, file + f, 16);
    }
    return true;
}

void Encode(const uint8_t* raw, uint8_t* file)
{
    for (size_t r = 0, f = 0; r < kMainRaw; r += 16, f += 20) {
        uint16_t s, a;
        Checksums(raw + r, 16, &s, &a);
        memcpy(file + f, raw + r, 16);
        memcpy(file + f + 16, &s, 2);
        memcpy(file + f + 18, &a, 2);
    }
}

// The parts of a save the game's loader trusts (all 42 saves at hand pass: at most 51 survivors and 30 photos):
// - +0x0 the version 0x1001, as the gather 0x140336070 writes it; +0x0C the area's name, 4 letters or digits.
// - +0x6474 survivor records from +0x6DA0, 0x15C0 bytes each, room for 64 (cleared as 64 by 0x140330C20). The load
//   0x140338270 makes a record per count, 0x140288B40 copies its strings up to their 0: the class name at +0 (0x20
//   bytes, always "uNpc" and two hex digits), 64 names at +0x90 (0x40 bytes, every 0x54), one at +0x1590 (0x20).
// - +0x5C photos from +0x40D0, 0x130 bytes each, room for 30; the picture sizes at +0x18 and +0x1C of each lie one
//   after another in the _Photo file's 0x990000 bytes (the load 0x140337F80 copies them, the game's own check of the
//   sum is 0x1403389B0).
const char* HostSaveProblem(const uint8_t* raw)
{
    auto u32 = [raw](size_t off) {
        uint32_t v;
        memcpy(&v, raw + off, 4);
        return v;
    };
    auto hex = [](uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (u32(0) != 0x1001) return "its version";
    for (int i = 0; i < 4; ++i) {
        const uint8_t c = raw[0x0C + i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) return "its area";
    }
    const uint32_t people = u32(kPeopleCount), photos = u32(0x5C);
    if (people > 64) return "its number of survivors";
    for (uint32_t i = 0; i < people; ++i) {
        const uint8_t* rec = raw + kPeople + i * kPersonSize;
        if (memcmp(rec, "uNpc", 4) != 0 || !hex(rec[4]) || !hex(rec[5]) || rec[6]) return "a survivor's class";
        for (int k = 0; k < 64; ++k)
            if (!memchr(rec + 0x90 + k * 0x54, 0, 0x40)) return "a survivor's names";
        if (!memchr(rec + 0x1590, 0, 0x20)) return "a survivor's place";
    }
    if (photos > 30) return "its number of photos";
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < photos; ++i)
        bytes += static_cast<uint64_t>(u32(0x40E8 + i * 0x130)) + u32(0x40EC + i * 0x130);
    if (bytes >= 0x990000) return "its photo sizes";
    return nullptr;
}

void MergeCharacter(const uint8_t* from, uint8_t* into)
{
    for (const Span& s : kCharacter) memcpy(into + s.off, from + s.off, s.len);
    for (const Bits& b : kCharacterBits)
        into[b.off] = static_cast<uint8_t>((from[b.off] & b.take) | (into[b.off] & ~b.take));
}

void OwnAlbum(const uint8_t* own, uint8_t* into)
{
    constexpr Span kAlbum[] = {{0x5C, 4}, {0x40D0, 30 * 0x130}};
    for (const Span& s : kAlbum) {
        if (own) memcpy(into + s.off, own + s.off, s.len);
        else memset(into + s.off, 0, s.len);
    }
}

void MergeStatus(const uint8_t* from, uint8_t* into)
{
    for (const Span& s : kStatus) memcpy(into + s.off, from + s.off, s.len);
}

void FreshCharacter(uint8_t* raw)
{
    // The level block as the gather 0x140337EA0 writes it from the reset manager: level, life max, skill mask, ATTACK
    // and its second %, item stock, THROW %, SPEED, the claimed-reward bits.
    const uint32_t level = 1, life = 4000, skills = 0;
    const uint16_t attack = 100, second = 100;
    const uint8_t rest[4] = {4, 100, 1, 1};  // +0x2C stock, +0x2D throw, +0x2E speed, +0x2F claimed
    memcpy(raw + 0x1C, &level, 4);
    memcpy(raw + 0x20, &life, 4);
    memcpy(raw + 0x24, &skills, 4);
    memcpy(raw + 0x28, &attack, 2);
    memcpy(raw + 0x2A, &second, 2);
    memcpy(raw + 0x2C, rest, sizeof(rest));
    memset(raw + 0x34, 0, 8);           // bare-hand kills and the kill total
    memset(raw + 0x90, 0, 0x18);        // PP totals (sScore +0x50, 6 categories)
    memcpy(raw + 0x6478, &life, 4);     // life now
    raw[0x647C] = 0;                    // inventory selection
    memset(raw + 0x6498, 0, 4);         // KILLED (the game's own new game zeroes it, 0x1403309EE)
    memset(raw + 0x651C, 0, 0x264);     // the hand and 16 slots: empty, as the gather leaves a dead Frank's
    memset(raw + 0xA8, 0, 0x4000);      // photo records: no subject photographed, no sticker taken, no genre stats
    memset(raw + 0x5F300, 0, 0x4040);
    // The photographed-subject flags 0xB80-0xBFF: none, as the records. The photo rating's constructor (0x1400223B0,
    // from 0x14001D9CA) sets every non-special subject's bit again; a special subject's stays clear until its photo.
    // (The unlocks and achievements stay as in raw: the host's set bits keep the clock and ending unlocks from firing.)
    memset(raw + 0x6D08, 0, 0x10);
    memset(raw + 0x63340, 0, 0x34);     // growth stats and the PP copy
}

bool MergeSaveFile(const uint8_t* dataFile, const uint8_t* slotFile, bool statusOnly, uint8_t* dataRaw, uint8_t* slotRaw,
                   uint8_t* outFile)
{
    if (!Decode(dataFile, dataRaw) || !Decode(slotFile, slotRaw)) return false;
    if (statusOnly) MergeStatus(dataRaw, slotRaw);
    else MergeCharacter(dataRaw, slotRaw);
    Encode(slotRaw, outFile);
    return true;
}

}  // namespace savefile
