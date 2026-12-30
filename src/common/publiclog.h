// The log files (the loader includes this in both builds; nothing here is a test tool). Each game start keeps its
// session's log in the folder DRCoop-logs in the game folder, as DRCoop-<yyyy-mm-dd>_<hhmmss>[-<n>].log, and only the
// newest kKeepLogs files of ours there are kept (PruneLogs; nothing else in the folder is touched).
//   Public build (build.bat public): off by default; with TroubleshootingLog=1 in DRCoop.ini the loader starts a new file
//   there named by the start's local time, and the loader and DRCoop.dll write their lines to it (the loader hands the
//   path over in the DRCOOP_TROUBLE_LOG environment variable of the process, cleared first at each start; the core
//   takes it only when TroubleLogAccepted). The lines are not masked (the owner,
//   12-01: a player's own log needs no privacy).
//   Development build: the session writes DRCoop.log in the game folder as before; at each game start the loader moves
//   the last session's DRCoop.log into the folder, named by that session's start (its first lines: HeadStamp).
#pragma once
#include "ini.h"

#include <windows.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

// The key's name, defined here only: TroubleshootingLog=1 turns the public log on (0 or missing: off). The shipped
// DRCoop.ini has it under [Game]; 0.12's had it in the header-less part, a file from before under [DRCoop], an interim
// one under [Coop]. ini.h's Find reads all of them: the header-less part, then [DRCoop], then any other header.
#define DRCOOP_TROUBLE_KEY         L"TroubleshootingLog"
#define DRCOOP_TROUBLE_SECTION     L"DRCoop"
#define DRCOOP_TROUBLE_SECTION2    L"Coop"
#define DRCOOP_LOG_DIR             L"DRCoop-logs"         // in the game folder
#define DRCOOP_TROUBLE_ENV         L"DRCOOP_TROUBLE_LOG"  // public: the session's log file, from the loader to DRCoop.dll

// True when the parsed DRCoop.ini turns the troubleshooting log on (a number other than 0, as GetPrivateProfileInt).
inline bool TroubleLogOn(const ini::Doc& d)
{
    const wchar_t* v;
    size_t len;
    if (!ini::Find(d, DRCOOP_TROUBLE_SECTION, DRCOOP_TROUBLE_KEY, &v, &len) &&
        !ini::Find(d, DRCOOP_TROUBLE_SECTION2, DRCOOP_TROUBLE_KEY, &v, &len))
        return false;
    return len > 0 && ini::Number(v, len) != 0;
}

// True when DRCoop.ini (full path) turns the troubleshooting log on.
inline bool TroubleLogOn(const wchar_t* path)
{
    ini::Lock lock;
    return TroubleLogOn(ini::Load(path, nullptr));
}

namespace logfiles {

constexpr int kKeepLogs = 6;   // our log files kept in the folder (the newest)
constexpr int kMaxSeq = 99;    // starts in one second at most (the second one's file ends -2, and so on)
constexpr int kMaxListed = 512;  // files of ours PruneLogs looks at (more: the rest are left alone this time)

struct Stamp {
    unsigned year, month, day, hour, minute, second;
};

// DRCoop-<yyyy-mm-dd>_<hhmmss>.log, or ...-<seq>.log for the seq-th file of that second (2 to kMaxSeq). false: a field
// out of range, or it does not fit in n.
inline bool LogName(wchar_t* out, size_t n, const Stamp& t, int seq)
{
    if (t.year < 1601 || t.year > 9999 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 || t.hour > 23 ||
        t.minute > 59 || t.second > 60 || seq < 1 || seq > kMaxSeq)
        return false;
    wchar_t suffix[8] = L"";
    if (seq > 1) swprintf(suffix, 8, L"-%d", seq);
    const int len = swprintf(out, n, L"DRCoop-%04u-%02u-%02u_%02u%02u%02u%ls.log", t.year, t.month, t.day, t.hour,
                             t.minute, t.second, suffix);
    return len > 0 && static_cast<size_t>(len) < n;
}

// A name of ours (LogName's form exactly, any case) to its order: yyyymmddhhmmss * 100 + seq (a later start, or a
// later file of the same second, is larger). false: not ours (another file in the folder: never removed).
inline bool ParseLogName(const wchar_t* name, uint64_t* key)
{
    if (!name || _wcsnicmp(name, L"DRCoop-", 7) != 0) return false;
    const wchar_t* p = name + 7;
    static const char kForm[] = "dddd-dd-dd_dddddd";  // (d: a digit)
    uint64_t v = 0;
    for (int i = 0; kForm[i]; ++i, ++p) {
        if (kForm[i] == 'd') {
            if (*p < L'0' || *p > L'9') return false;
            v = v * 10 + static_cast<uint64_t>(*p - L'0');
        } else if (*p != static_cast<wchar_t>(kForm[i])) {
            return false;
        }
    }
    int seq = 1;
    if (*p == L'-') {  // -2 to -99, no leading zero
        ++p;
        if (*p < L'1' || *p > L'9') return false;
        seq = *p++ - L'0';
        if (*p >= L'0' && *p <= L'9') seq = seq * 10 + (*p++ - L'0');
        if (seq < 2) return false;  // (-1 is never made)
    }
    if (_wcsicmp(p, L".log") != 0) return false;
    if (key) *key = v * 100 + static_cast<uint64_t>(seq);
    return true;
}

// Which of the n names in the folder go so that the newest `keep` of ours stay: their indexes into del (n at most),
// oldest first; the count. Names not of ours never go; nor does names[current] (the session's own file; -1: none),
// which takes one of the `keep` places whatever its time (a clock set back makes it look old).
inline int LogsToDelete(const wchar_t* const* names, int n, int keep, int current, int* del)
{
    int ours[kMaxListed];
    uint64_t keys[kMaxListed];
    int m = 0;
    for (int i = 0; i < n && m < kMaxListed; ++i) {
        uint64_t k;
        if (i != current && ParseLogName(names[i], &k)) {
            ours[m] = i;
            keys[m++] = k;
        }
    }
    for (int i = 1; i < m; ++i)  // newest first (insertion sort: a few files)
        for (int j = i; j > 0 && keys[j] > keys[j - 1]; --j) {
            const uint64_t tk = keys[j];
            keys[j] = keys[j - 1];
            keys[j - 1] = tk;
            const int ti = ours[j];
            ours[j] = ours[j - 1];
            ours[j - 1] = ti;
        }
    const bool currentOurs = current >= 0 && current < n && ParseLogName(names[current], nullptr);
    int others = keep - (currentOurs ? 1 : 0);
    if (others < 0) others = 0;
    int d = 0;
    for (int i = m - 1; i >= others; --i) del[d++] = ours[i];
    return d;
}

// Public: whether DRCoop.dll may append to `value`, the DRCOOP_TROUBLE_LOG the loader set: only `exeDir` (the exe's
// own folder, with its trailing backslash; compared without case) + DRCOOP_LOG_DIR + "\" + a name of ours
// (ParseLogName: no other separator, no ".."). Anything else (a value the process inherited, a file elsewhere or of
// another name) is refused: no log (review 1201e S1).
inline bool TroubleLogAccepted(const wchar_t* value, const wchar_t* exeDir)
{
    if (!value || !exeDir || !exeDir[0]) return false;
    const size_t d = wcslen(exeDir), f = wcslen(DRCOOP_LOG_DIR);
    if (exeDir[d - 1] != L'\\' || _wcsnicmp(value, exeDir, d) != 0) return false;
    const wchar_t* p = value + d;
    if (_wcsnicmp(p, DRCOOP_LOG_DIR, f) != 0 || p[f] != L'\\') return false;
    return ParseLogName(p + f + 1, nullptr);
}

// A development DRCoop.log's start, from its first bytes: the loader's header "===== yyyy-mm-dd, process n ====="
// (newlines before it skipped) for the date, the next line's "hh:mm:ss" for the time. false: not that form.
inline bool HeadStamp(const char* head, size_t len, Stamp* t)
{
    char buf[256];
    const size_t n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, head, n);
    buf[n] = 0;
    const char* p = buf;
    while (*p == '\r' || *p == '\n') ++p;
    unsigned y, mo, d, h, mi, s;
    int used = 0;
    if (sscanf_s(p, "===== %4u-%2u-%2u, process %*u =====%n", &y, &mo, &d, &used) != 3 || !used) return false;
    p = strchr(p + used, '\n');
    if (!p) return false;
    ++p;
    if (sscanf_s(p, "%2u:%2u:%2u", &h, &mi, &s) != 3 || p[2] != ':' || p[5] != ':') return false;
    const Stamp st = {y, mo, d, h, mi, s};
    wchar_t probe[64];
    if (!LogName(probe, 64, st, 1)) return false;  // (the ranges)
    *t = st;
    return true;
}

// The calling module's C runtime writes wide strings (%ls) as UTF-8 from now on, so a folder name with non-ASCII
// letters is not cut where the first one stands (the default "C" locale stops there). The loader and DRCoop.dll are
// each linked with their own runtime (/MT): the game's is not touched. false: the runtime has no UTF-8 locale.
inline bool LogUtf8() { return setlocale(LC_CTYPE, ".UTF8") != nullptr; }

// --- the folder (Win32; not pure) ---

// Removes our files in `dir` past the newest kKeepLogs, never `keepName` (the session's own; null: none). A file that
// cannot be removed is skipped (counted in *failed). The count removed.
inline int PruneLogs(const wchar_t* dir, const wchar_t* keepName, int* failed)
{
    *failed = 0;
    wchar_t pattern[MAX_PATH];
    if (swprintf(pattern, MAX_PATH, L"%ls\\DRCoop-*.log", dir) <= 0) return 0;
    static wchar_t names[kMaxListed][MAX_PATH];  // (the loader's start only: one thread)
    const wchar_t* list[kMaxListed];
    int n = 0, current = -1;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n >= kMaxListed) continue;
        wcscpy_s(names[n], fd.cFileName);
        if (keepName && _wcsicmp(fd.cFileName, keepName) == 0) current = n;
        list[n] = names[n];
        ++n;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    int del[kMaxListed];
    const int d = LogsToDelete(list, n, kKeepLogs, current, del);
    int removed = 0;
    for (int i = 0; i < d; ++i) {
        wchar_t path[MAX_PATH];
        if (swprintf(path, MAX_PATH, L"%ls\\%ls", dir, list[del[i]]) > 0 && DeleteFileW(path)) ++removed;
        else ++*failed;
    }
    return removed;
}

// The folder `dir` (made when missing). false: it is not there and could not be made.
inline bool MakeLogDir(const wchar_t* dir)
{
    if (CreateDirectoryW(dir, nullptr)) return true;
    const DWORD attr = GetFileAttributesW(dir);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace logfiles
