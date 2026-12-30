// [Test] SHOT: the pure parts of the frame shot (overlay.cpp TakeShot, drcoop.cpp ShotStep), so tests/nettest.cpp
// checks them offline: the step's form, the file name, one back-buffer row to 8-bit BGR, the integer box downscale and
// the 24-bit BMP layout (bottom-up rows, each padded to 4 bytes).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace shot {

constexpr int kMaxWidth = 1280;     // a saved shot is at most this wide (a 4K frame as a raw bitmap would be 24 MB)
constexpr unsigned kMaxPerRun = 200;  // shots one game run saves at most (a stuck script cannot fill the disk)
constexpr size_t kTagMax = 24;      // a tag's characters at most
constexpr size_t kBmpHeader = 54;   // BITMAPFILEHEADER (14) + BITMAPINFOHEADER (40)
constexpr int kMaxBurst = 8;        // frames one burst (SHOTB, SHOTFIRE) saves at most
constexpr size_t kNameMax = 96;     // a file name's buffer
constexpr uint32_t kFireArmMs = 15000;  // SHOTFIRE stays armed this long without a shot of the partner's
constexpr uint32_t kEnemyArmMs = 15000;  // SHOTENEMY counts enemy rounds this long from its arming (and fires in it)
constexpr int kShellsTracked = 128;      // SHOTENEMY: enemy shells one frame's scan remembers (more: a lower bound)

// Back-buffer layouts a shot reads; None: not one of them (nothing is written).
enum class Format : uint8_t { None, Rgba8, Bgra8, Rgb10a2 };

// A DXGI_FORMAT number to its layout. The sRGB and typeless forms hold the same bytes (the picture keeps its encoding).
inline Format FormatOf(uint32_t dxgi)
{
    switch (dxgi) {
    case 27: case 28: case 29: return Format::Rgba8;              // R8G8B8A8 TYPELESS, UNORM, UNORM_SRGB
    case 87: case 88: case 90: case 91: case 92: case 93: return Format::Bgra8;  // B8G8R8A8 / B8G8R8X8 UNORM, TYPELESS, SRGB
    case 23: case 24: return Format::Rgb10a2;                     // R10G10B10A2 TYPELESS, UNORM
    default: return Format::None;
    }
}

// One row of `width` pixels in layout `f` to 8-bit B, G, R (3 bytes a pixel; alpha dropped). 10-bit channels round to
// the nearest 8-bit value.
inline void RowToBgr(Format f, const uint8_t* src, int width, uint8_t* bgr)
{
    for (int x = 0; x < width; ++x, src += 4, bgr += 3) {
        if (f == Format::Rgba8) {
            bgr[0] = src[2];
            bgr[1] = src[1];
            bgr[2] = src[0];
        } else if (f == Format::Bgra8) {
            bgr[0] = src[0];
            bgr[1] = src[1];
            bgr[2] = src[2];
        } else {  // R in bits 0-9, G 10-19, B 20-29 (little-endian 32-bit word)
            const uint32_t v = uint32_t(src[0]) | uint32_t(src[1]) << 8 | uint32_t(src[2]) << 16 | uint32_t(src[3]) << 24;
            bgr[0] = static_cast<uint8_t>((((v >> 20) & 0x3FF) * 255 + 511) / 1023);
            bgr[1] = static_cast<uint8_t>((((v >> 10) & 0x3FF) * 255 + 511) / 1023);
            bgr[2] = static_cast<uint8_t>(((v & 0x3FF) * 255 + 511) / 1023);
        }
    }
}

// The integer box factor that brings `width` to at most kMaxWidth (1 for a width that already fits).
inline int Factor(int width) { return width <= kMaxWidth ? 1 : (width + kMaxWidth - 1) / kMaxWidth; }

// The saved size: whole boxes only (the right and bottom remainders are dropped); 0 when the frame is smaller than one box.
inline int Scaled(int size, int factor) { return factor > 0 ? size / factor : 0; }

// Adds one BGR source row's first outW * factor pixels into outW sums of B, G, R (box x covers source x * factor on).
inline void AddRow(uint32_t* sums, const uint8_t* bgr, int outW, int factor)
{
    for (int x = 0; x < outW; ++x, sums += 3)
        for (int i = 0; i < factor; ++i, bgr += 3) {
            sums[0] += bgr[0];
            sums[1] += bgr[1];
            sums[2] += bgr[2];
        }
}

// The box averages (rounded) of `count` source pixels each into a BGR row, and the sums back to 0.
inline void TakeRow(uint32_t* sums, int outW, uint32_t count, uint8_t* bgr)
{
    for (int i = 0; i < outW * 3; ++i) {
        bgr[i] = static_cast<uint8_t>((sums[i] + count / 2) / count);
        sums[i] = 0;
    }
}

// Bytes of one BMP row of `width` 24-bit pixels: padded to a multiple of 4.
inline size_t RowBytes(int width) { return (size_t(width) * 3 + 3) & ~size_t(3); }

// The file and info headers of a bottom-up, uncompressed 24-bit BMP of width x height.
inline void BmpHeader(uint8_t out[kBmpHeader], int width, int height)
{
    const uint32_t image = static_cast<uint32_t>(RowBytes(width) * size_t(height));
    auto put = [&](size_t at, uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) out[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    memset(out, 0, kBmpHeader);
    out[0] = 'B';
    out[1] = 'M';
    put(2, static_cast<uint32_t>(kBmpHeader) + image, 4);  // file size
    put(10, static_cast<uint32_t>(kBmpHeader), 4);         // pixel data offset
    put(14, 40, 4);                                        // BITMAPINFOHEADER size
    put(18, static_cast<uint32_t>(width), 4);
    put(22, static_cast<uint32_t>(height), 4);             // positive: bottom-up
    put(26, 1, 2);                                         // planes
    put(28, 24, 2);                                        // bits a pixel
    put(34, image, 4);                                     // image size (compression 0: BI_RGB)
    put(38, 2835, 4);                                      // 72 dpi
    put(42, 2835, 4);
}

// The whole BMP's bytes for a width x height source (box-scaled by Factor); 0 when it is smaller than one box.
inline size_t BmpSize(int width, int height)
{
    const int f = Factor(width), w = Scaled(width, f), h = Scaled(height, f);
    return w > 0 && h > 0 ? kBmpHeader + RowBytes(w) * size_t(h) : 0;
}

// Builds the BMP of a width x height source in layout `f`, `pitch` bytes a source row (the map's row pitch, not
// width * 4), into `out` (BmpSize bytes): the header, then the box-scaled rows bottom-up, the padding bytes 0.
// Scratch: `row` width * 3 bytes, `sums` Scaled(width) * 3 values. false: an unknown layout or nothing to save.
inline bool Encode(Format f, const uint8_t* src, size_t pitch, int width, int height, uint8_t* out, uint8_t* row,
                   uint32_t* sums)
{
    const int factor = Factor(width), w = Scaled(width, factor), h = Scaled(height, factor);
    if (f == Format::None || w <= 0 || h <= 0) return false;
    BmpHeader(out, w, h);
    const size_t rowBytes = RowBytes(w);
    memset(sums, 0, size_t(w) * 3 * sizeof(uint32_t));
    for (int y = 0; y < h; ++y) {
        uint8_t* dst = out + kBmpHeader + size_t(h - 1 - y) * rowBytes;  // (bottom-up: the top row goes last)
        for (int k = 0; k < factor; ++k) {
            RowToBgr(f, src + size_t(y * factor + k) * pitch, w * factor, row);
            AddRow(sums, row, w, factor);
        }
        TakeRow(sums, w, static_cast<uint32_t>(factor * factor), dst);
        memset(dst + size_t(w) * 3, 0, rowBytes - size_t(w) * 3);
    }
    return true;
}

// The steps (any case), each with an optional _<tag>: the tag keeps letters, digits and '-' (others dropped), kTagMax
// at most.
//   SHOT            the next presented frame
//   SHOTB<n>        a burst: the next n presented frames (one digit, 2-kMaxBurst)
//   SHOTFIRE<n>     armed: a burst of n frames (1-kMaxBurst) from the partner's copy's next shot here
//   SHOTENEMY<n>    armed: a burst of n frames (1-kMaxBurst) from the next enemy round here (a new shell whose holder is
//                   a world unit: EnemyRound)
enum class Kind : uint8_t { Single, Burst, Fire, Enemy };
struct Request {
    Kind kind;
    int  frames;
    char tag[kTagMax + 1];
};

// false: not one of the forms (another letter or digit after the name, n out of range, or a tag with nothing left).
inline bool ParseStep(const char* step, Request* r)
{
    if (!step || !r) return false;
    auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
    auto prefix = [&](const char* s, const char* name) {
        for (; *name; ++s, ++name)
            if (upper(*s) != *name) return false;
        return true;
    };
    if (!prefix(step, "SHOT")) return false;
    const char* p = step + 4;
    r->kind = Kind::Single;
    r->frames = 1;
    r->tag[0] = 0;
    if (upper(*p) == 'B' && p[1] >= '0' && p[1] <= '9') {
        r->kind = Kind::Burst;
        ++p;
    } else if (prefix(p, "FIRE")) {
        r->kind = Kind::Fire;
        p += 4;
    } else if (prefix(p, "ENEMY")) {
        r->kind = Kind::Enemy;
        p += 5;
    }
    if (r->kind != Kind::Single) {
        if (*p < '0' || *p > '9') return false;
        r->frames = *p++ - '0';  // (one digit: a second one is not '_', below)
        if (r->frames < (r->kind == Kind::Burst ? 2 : 1) || r->frames > kMaxBurst) return false;
    }
    if (!*p) return true;
    if (*p != '_') return false;
    size_t len = 0;
    for (++p; *p && len < kTagMax; ++p)
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-') r->tag[len++] = *p;
    r->tag[len] = 0;
    return len > 0;
}

// SHOTENEMY: a shell (uOmShell*) on the object line is an enemy's round when its holder (+0x13E0) is a world unit (a
// zombie, uNpc, uEnemy or uEm5a class) and not one of the two Franks or an item in a Frank's hand, and the shell is not
// one of the partner's replayed rounds (the arena jeep gun's, tagged: its holder is our jeep, not a world unit, but the
// tag is checked too).
inline bool EnemyRound(bool holderWorldUnit, bool holderFrank, bool holderFrankItem, bool partnerRound)
{
    return holderWorldUnit && !holderFrank && !holderFrankItem && !partnerRound;
}

// The enemy shells one frame's scan saw: a pointer and its start point (+0x13F0), so a new shell in a freed one's memory
// reads as new. New = not in the last frame's set.
struct ShellSet {
    const void* p[kShellsTracked];
    float       start[kShellsTracked][3];
    float       near2[kShellsTracked];  // its squared distance from its holder (below 0: not kept)
    int         n = 0;
    int Find(const void* q, const float* s) const  // the index, or -1
    {
        for (int i = 0; i < n; ++i)
            if (p[i] == q && memcmp(start[i], s, sizeof(start[i])) == 0) return i;
        return -1;
    }
    bool Has(const void* q, const float* s) const { return Find(q, s) >= 0; }
    bool Add(const void* q, const float* s, float d2 = -1.0f)  // false: full (not remembered: it reads as new again)
    {
        if (n >= kShellsTracked) return false;
        p[n] = q;
        memcpy(start[n], s, sizeof(start[n]));
        near2[n] = d2;
        ++n;
        return true;
    }
};

// A shell with the same key as last frame's is a new one made in its block when it is now at most half as far from
// its holder as it was (a round only flies away from its holder, by up to 500 cm a step; a holder never closes half the
// gap in a frame): a patrol helicopter's next round in its own freed shell's block (review 1201a N1). Either distance
// below 0 or not finite: not known, not new.
inline bool ShellReborn(float lastD2, float d2)
{
    return d2 >= 0.0f && lastD2 < 1.0e30f && d2 * 4.0f < lastD2;  // (a last distance below 0 never passes)
}

// A shell's key for the sets: its start +0x13F0, with its holder (+0x13E0) mixed in when `withHolder` (a patrol
// helicopter's round: its fire step never writes +0x13F0, so a new one in a freed shell's block had the old one's key:
// review 1126h M2). Another holder's new shell in the same block then reads as new; the same holder's still does not.
inline void ShellKey(const float start[3], const void* holder, bool withHolder, float out[3])
{
    memcpy(out, start, 12);
    if (!withHolder) return;
    uint32_t w[3];
    memcpy(w, out, 12);
    const uint64_t h = reinterpret_cast<uintptr_t>(holder);
    w[0] ^= static_cast<uint32_t>(h);
    w[1] ^= static_cast<uint32_t>(h >> 32);
    memcpy(out, w, 12);
}

// One shell of this frame's scan into `next`; true: it is new (not in `seen`, last frame's set). A shell `next` has no
// room for is counted in *untracked and is not new: unremembered, it would read as new every frame (phantom rounds).
// (Should room free up later, such a shell reads as new once.)
// `d2` (0 or more): its squared distance from its holder, kept, and a match nearer by half is new (ShellReborn).
inline bool ShellIsNew(const ShellSet& seen, ShellSet& next, const void* q, const float* s, int* untracked,
                       float d2 = -1.0f)
{
    if (!next.Add(q, s, d2)) {
        ++*untracked;
        return false;
    }
    const int i = seen.Find(q, s);
    return i < 0 || ShellReborn(seen.near2[i], d2);
}

// DRCoopShot-<yyyyMMdd-HHmmss>-<seq>-<host|guest>[-<tag>][-<frame>].bmp: sorts by time; the role tells the two PCs' shots
// apart once they sit in one folder; a burst's frames (frames > 1) end in their order, 1 to frames. false: it did not
// fit in `n`.
inline bool FileName(char* out, size_t n, unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                     unsigned second, unsigned seq, bool guest, const char* tag, int frame = 1, int frames = 1)
{
    char part[8] = "";
    if (frames > 1) snprintf(part, sizeof(part), "-%d", frame);
    const int len = snprintf(out, n, "DRCoopShot-%04u%02u%02u-%02u%02u%02u-%u-%s%s%s%s.bmp", year, month, day, hour,
                             minute, second, seq, guest ? "guest" : "host", tag && tag[0] ? "-" : "", tag ? tag : "", part);
    return len > 0 && size_t(len) < n;
}
}  // namespace shot
