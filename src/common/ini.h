// DRCoop.ini's reader, shared by the loader and DRCoop.dll (no profile API). The shipped file sorts its Key=value lines
// under two headers, [Connection] and [Game] (0.12's had none). The headers are for the reader's eye only: a lookup
// (section, key) takes the first value it finds in this order:
//   1. the header-less part (the lines before the first [...] header);
//   2. [section], the name the caller gives;
//   3. any other header except [Test], in file order.
// So a flat 0.12 file, a file with [Connection] / [Game], an older one with [Loader] / [Coop] / [DRCoop] and a key put
// under the "wrong" header all read the same. The development [Test] keys stay apart: a key under [Test] is found only
// by a lookup of that section, and a [Test] lookup reads only the header-less part and [Test].
// As GetPrivateProfileString read it: section and key names compared without case, spaces around the key and the value
// trimmed, a value in matching '' or "" quotes taken without them, ';' lines are comments (only whole lines), a line
// without '=' is skipped, and a duplicate key reads its first value. The file: ANSI, or UTF-8 (BOM or not), or
// UTF-16LE with its BOM; CRLF, LF or CR; a NUL ends a line. Over kMaxBytes it is not read at all (every setting at its
// default), and lines past kMaxEntries are skipped.
#pragma once
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

namespace ini {

constexpr size_t kMaxBytes = 64 * 1024;  // a larger file is not read (the shipped one is about 2 KB)
constexpr int kMaxEntries = 1024;        // Key=value lines kept
constexpr int kMaxSections = 128;        // [...] headers kept (lines under a later one are skipped)
constexpr int kHeaderless = -1;          // Entry::section of a line before the first header

struct Entry {
    int section;  // index into Doc::sec, or kHeaderless
    uint32_t key, keyLen, val, valLen;  // ranges in Doc::text
};

struct Doc {
    wchar_t text[kMaxBytes + 1];  // the decoded file (a UTF-16 unit per byte at most)
    size_t len;
    Entry e[kMaxEntries];
    int n;
    uint32_t sec[kMaxSections], secLen[kMaxSections];
    int nSec;
    bool tooBig;  // the file was over kMaxBytes: nothing read
};

// --- pure ---

// Whether b[0..len) is well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF).
inline bool IsUtf8(const uint8_t* b, size_t len)
{
    for (size_t i = 0; i < len;) {
        const uint8_t c = b[i];
        size_t extra;
        uint32_t cp;
        if (c < 0x80) {
            ++i;
            continue;
        } else if (c >= 0xC2 && c <= 0xDF) {
            extra = 1;
            cp = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra = 2;
            cp = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (len - i <= extra) return false;
        for (size_t k = 1; k <= extra; ++k) {
            if ((b[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b[i + k] & 0x3F);
        }
        if ((extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
            return false;
        i += extra + 1;
    }
    return true;
}

// The file's bytes as UTF-16 into out (cap units at least len + 1; terminated). The count of units.
inline size_t Decode(const uint8_t* b, size_t len, wchar_t* out, size_t cap)
{
    size_t n = 0;
    if (cap == 0) return 0;
    if (len >= 2 && b[0] == 0xFF && b[1] == 0xFE) {  // UTF-16LE with its BOM
        for (size_t i = 2; i + 1 < len && n + 1 < cap; i += 2) out[n++] = static_cast<wchar_t>(b[i] | (b[i + 1] << 8));
    } else {
        if (len >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
            b += 3;
            len -= 3;
        }
        const UINT cp = IsUtf8(b, len) ? CP_UTF8 : CP_ACP;
        if (len > 0 && len < cap) {
            const int got = MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(b), static_cast<int>(len), out,
                                                static_cast<int>(cap - 1));
            n = got > 0 ? static_cast<size_t>(got) : 0;
        }
    }
    out[n] = 0;
    return n;
}

inline bool IsBlank(wchar_t c) { return c == L' ' || c == L'\t'; }
inline wchar_t Fold(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c; }

// text[a..a+n) equals s (terminated), without case (ASCII letters).
inline bool SameName(const wchar_t* text, uint32_t a, uint32_t n, const wchar_t* s)
{
    for (uint32_t i = 0; i < n; ++i)
        if (!s[i] || Fold(text[a + i]) != Fold(s[i])) return false;
    return s[n] == 0;
}

// The file's bytes into d (d->text, the entries and the headers). Over kMaxBytes: empty, tooBig.
inline void Parse(const uint8_t* bytes, size_t len, Doc* d)
{
    d->len = 0;
    d->n = d->nSec = 0;
    d->text[0] = 0;
    d->tooBig = len > kMaxBytes;
    if (d->tooBig || !bytes) return;
    d->len = Decode(bytes, len, d->text, kMaxBytes + 1);
    const wchar_t* t = d->text;
    int section = kHeaderless;
    bool skipSection = false;  // (a header past kMaxSections: its lines are not kept)
    for (size_t i = 0; i < d->len;) {
        size_t end = i;
        while (end < d->len && t[end] != L'\n' && t[end] != L'\r' && t[end] != 0) ++end;
        size_t a = i, b = end;
        i = end + 1;
        while (a < b && IsBlank(t[a])) ++a;
        while (b > a && IsBlank(t[b - 1])) --b;
        if (a == b || t[a] == L';') continue;
        if (t[a] == L'[') {
            size_t c = a + 1;
            while (c < b && t[c] != L']') ++c;
            size_t na = a + 1, nb = c;
            while (na < nb && IsBlank(t[na])) ++na;
            while (nb > na && IsBlank(t[nb - 1])) --nb;
            skipSection = d->nSec >= kMaxSections;
            if (!skipSection) {
                d->sec[d->nSec] = static_cast<uint32_t>(na);
                d->secLen[d->nSec] = static_cast<uint32_t>(nb - na);
                section = d->nSec++;
            }
            continue;
        }
        if (skipSection || d->n >= kMaxEntries) continue;
        size_t eq = a;
        while (eq < b && t[eq] != L'=') ++eq;
        if (eq == b) continue;  // (no '=')
        size_t ka = a, kb = eq, va = eq + 1, vb = b;
        while (kb > ka && IsBlank(t[kb - 1])) --kb;
        while (va < vb && IsBlank(t[va])) ++va;
        if (ka == kb) continue;
        if (vb - va >= 2 && (t[va] == L'"' || t[va] == L'\'') && t[vb - 1] == t[va]) {
            ++va;
            --vb;
        }
        Entry& e = d->e[d->n++];
        e.section = section;
        e.key = static_cast<uint32_t>(ka);
        e.keyLen = static_cast<uint32_t>(kb - ka);
        e.val = static_cast<uint32_t>(va);
        e.valLen = static_cast<uint32_t>(vb - va);
    }
}

// The development section: its keys are read by no other lookup, and its lookups read no other header.
constexpr wchar_t kTestSection[] = L"Test";

// Which pass of Find reads an entry: 0 the header-less part, 1 the header the lookup names, 2 any other header; -1
// never (a [Test] key for another lookup, another header's key for a [Test] lookup).
inline int FindPass(bool headerless, bool named, bool entryIsTest, bool lookupIsTest)
{
    if (headerless) return 0;
    if (named) return 1;
    return (entryIsTest || lookupIsTest) ? -1 : 2;
}

// The key's value by the order in the file's comment above. false: found nowhere.
inline bool Find(const Doc& d, const wchar_t* section, const wchar_t* key, const wchar_t** val, size_t* len)
{
    if (!key) return false;
    const bool lookupIsTest = section && SameName(section, 0, static_cast<uint32_t>(wcslen(section)), kTestSection);
    for (int pass = 0; pass < 3; ++pass) {
        for (int i = 0; i < d.n; ++i) {
            const Entry& e = d.e[i];
            const bool headerless = e.section == kHeaderless;
            const bool named = !headerless && section && SameName(d.text, d.sec[e.section], d.secLen[e.section], section);
            const bool entryIsTest = !headerless && SameName(d.text, d.sec[e.section], d.secLen[e.section], kTestSection);
            if (FindPass(headerless, named, entryIsTest, lookupIsTest) != pass) continue;
            if (!SameName(d.text, e.key, e.keyLen, key)) continue;
            *val = d.text + e.val;
            *len = e.valLen;
            return true;
        }
    }
    return false;
}

// As GetPrivateProfileString: the value (or def when the key is found nowhere; null def: "") into out, cut to n - 1
// characters; the count copied.
inline DWORD String(const Doc& d, const wchar_t* section, const wchar_t* key, const wchar_t* def, wchar_t* out, DWORD n)
{
    if (!out || n == 0) return 0;
    const wchar_t* v;
    size_t len;
    if (!Find(d, section, key, &v, &len)) {
        v = def ? def : L"";
        len = wcslen(v);
    }
    if (len > n - 1) len = n - 1;
    wmemcpy(out, v, len);
    out[len] = 0;
    return static_cast<DWORD>(len);
}

// A value as GetPrivateProfileInt reads it (RtlUnicodeStringToInteger, base 0): spaces, a sign, then 0x hex, 0o octal,
// 0b binary or decimal digits up to the first other character (none: 0); wraps as an unsigned 32-bit number.
inline UINT Number(const wchar_t* v, size_t len)
{
    size_t i = 0;
    while (i < len && v[i] <= L' ') ++i;
    bool neg = false;
    if (i < len && (v[i] == L'+' || v[i] == L'-')) neg = v[i++] == L'-';
    UINT base = 10;
    if (i + 1 < len && v[i] == L'0') {
        const wchar_t p = Fold(v[i + 1]);
        if (p == L'x') base = 16;
        else if (p == L'o') base = 8;
        else if (p == L'b') base = 2;
        if (base != 10) i += 2;
    }
    UINT r = 0;
    for (; i < len; ++i) {
        const wchar_t c = Fold(v[i]);
        const UINT digit = (c >= L'0' && c <= L'9') ? static_cast<UINT>(c - L'0') : (c >= L'a' && c <= L'f') ? static_cast<UINT>(c - L'a' + 10) : 99;
        if (digit >= base) break;
        r = r * base + digit;
    }
    return neg ? 0u - r : r;
}

// As GetPrivateProfileInt: def when the key is found nowhere or its value is empty, else Number.
inline UINT Int(const Doc& d, const wchar_t* section, const wchar_t* key, INT def)
{
    const wchar_t* v;
    size_t len;
    if (!Find(d, section, key, &v, &len) || len == 0) return static_cast<UINT>(def);
    return Number(v, len);
}

// --- the file (Win32) ---

enum Status { kRead, kMissing, kTooBig, kUnreadable };

// The parsed file at path, parsed again only when its last write time or size changed (or the path did; a file that
// could not be opened is tried again each time). Callers hold a Lock. A file that cannot be read gives an empty doc
// (every lookup at its default).
inline const Doc& Load(const wchar_t* path, Status* status)
{
    static Doc doc;
    static wchar_t lastPath[MAX_PATH];
    static FILETIME lastTime;
    static uint64_t lastSize;
    static Status lastStatus = kMissing;
    static bool loaded;
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    const bool there = path && GetFileAttributesExW(path, GetFileExInfoStandard, &a) &&
                       !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    const uint64_t size = there ? (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow : 0;
    const bool same = loaded && path && _wcsicmp(path, lastPath) == 0 &&
                      (there ? lastStatus != kMissing && lastStatus != kUnreadable && size == lastSize && CompareFileTime(&a.ftLastWriteTime, &lastTime) == 0
                             : lastStatus == kMissing);
    if (!same) {
        loaded = true;
        if (path) wcsncpy_s(lastPath, path, _TRUNCATE);
        else lastPath[0] = 0;
        lastSize = size;
        lastTime = there ? a.ftLastWriteTime : FILETIME{};
        Parse(nullptr, 0, &doc);
        if (!there) {
            lastStatus = kMissing;
        } else if (size > kMaxBytes) {
            lastStatus = kTooBig;
            doc.tooBig = true;
        } else {
            static uint8_t bytes[kMaxBytes];
            DWORD got = 0;
            HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            const bool ok = h != INVALID_HANDLE_VALUE && ReadFile(h, bytes, static_cast<DWORD>(kMaxBytes), &got, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            lastStatus = ok ? kRead : kUnreadable;
            if (ok) Parse(bytes, got, &doc);
        }
    }
    if (status) *status = lastStatus;
    return doc;
}

// One reader at a time (the cache is shared).
struct Lock {
    static SRWLOCK* Get()
    {
        static SRWLOCK l = SRWLOCK_INIT;
        return &l;
    }
    Lock() { AcquireSRWLockExclusive(Get()); }
    ~Lock() { ReleaseSRWLockExclusive(Get()); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

// GetPrivateProfileStringW / GetPrivateProfileIntW's place, same arguments and defaults, on the file at path.
inline DWORD ProfileString(const wchar_t* section, const wchar_t* key, const wchar_t* def, wchar_t* out, DWORD n,
                           const wchar_t* path)
{
    Lock lock;
    return String(Load(path, nullptr), section, key, def, out, n);
}

inline UINT ProfileInt(const wchar_t* section, const wchar_t* key, INT def, const wchar_t* path)
{
    Lock lock;
    return Int(Load(path, nullptr), section, key, def);
}

// How the file at path was read (kRead, or why every setting is at its default).
inline Status FileStatus(const wchar_t* path)
{
    Lock lock;
    Status s;
    Load(path, &s);
    return s;
}

}  // namespace ini
