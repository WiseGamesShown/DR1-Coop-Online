// DR1 Coop loader: dinput8.dll proxy for Dead Rising (Steam 2016, x64).
//
// The game imports DINPUT8.dll, so Windows loads this from the game folder first. It forwards
// DirectInput to the system dinput8.dll and, for the supported exe build, loads (per DRCoop.ini):
//   1. DeadRisingEx.dll (optional)
//   2. DRCoop.dll
// Uninstall: delete the mod files from the game folder.
// [Test] HotReload=1 instead maps DRCoop.dll from a cache copy and owns the frame slot, so a new build can be
// swapped in while the game runs (hotreload.cpp, notes/designs/live-reload.md).

#include "hotreload.h"
#include "../common/publiclog.h"

#include <windows.h>
#include <tlhelp32.h>
#include <share.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// sMain::mBuildVersion at 0x14103CB90; DeadRisingEx checks the same string.
static const char  kBuild[]   = "Master Oct  6 2016 23:23:44";
static const DWORD kBuildRva  = 0x103CB90;
// sUnit vtbl +0x30, the unit loop (main thread): DRCoop's frame hook, or the loader's with HotReload=1.
static const uintptr_t kImageBase  = 0x140000000;
static const uintptr_t kUnitVtbl   = 0x14103B0B0;
static const uintptr_t kUnitUpdate = 0x140630770;

static wchar_t g_gameDir[MAX_PATH];  // folder of DeadRising.exe, with a trailing backslash
static wchar_t g_logPath[MAX_PATH];  // empty until Startup decides to log

// Appends one line to the session's log (shared with DRCoop.dll; survives crashes).
static void Log(const char* fmt, ...)
{
    if (!g_logPath[0]) return;
    FILE* f = _wfsopen(g_logPath, L"a", _SH_DENYNO);
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%02u:%02u:%02u.%03u [loader] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// ---------------------------------------------------------------------------------------------
// Forwarding to the real dinput8.dll in the system folder (loaded on first use, not in DllMain).

static HMODULE g_real;

static FARPROC RealProc(const char* name)
{
    if (!g_real) {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        if (n == 0 || n >= MAX_PATH - 16) return nullptr;
        wcscat_s(path, L"\\dinput8.dll");
        g_real = LoadLibraryW(path);
        if (!g_real) return nullptr;
    }
    return GetProcAddress(g_real, name);
}

extern "C" HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID* out, LPUNKNOWN outer)
{
    typedef HRESULT(WINAPI* Fn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    Fn fn = (Fn)RealProc("DirectInput8Create");
    if (!fn) {
        if (out) *out = nullptr;
        return E_FAIL;
    }
    return fn(inst, ver, riid, out, outer);
}

extern "C" HRESULT WINAPI Proxy_DllCanUnloadNow()
{
    typedef HRESULT(WINAPI* Fn)();
    Fn fn = (Fn)RealProc("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}

extern "C" HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out)
{
    typedef HRESULT(WINAPI* Fn)(REFCLSID, REFIID, LPVOID*);
    Fn fn = (Fn)RealProc("DllGetClassObject");
    if (!fn) {
        if (out) *out = nullptr;
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    return fn(clsid, riid, out);
}

extern "C" HRESULT WINAPI Proxy_DllRegisterServer()
{
    typedef HRESULT(WINAPI* Fn)();
    Fn fn = (Fn)RealProc("DllRegisterServer");
    return fn ? fn() : E_FAIL;
}

extern "C" HRESULT WINAPI Proxy_DllUnregisterServer()
{
    typedef HRESULT(WINAPI* Fn)();
    Fn fn = (Fn)RealProc("DllUnregisterServer");
    return fn ? fn() : E_FAIL;
}

extern "C" LPCVOID WINAPI Proxy_GetdfDIJoystick()
{
    typedef LPCVOID(WINAPI* Fn)();
    Fn fn = (Fn)RealProc("GetdfDIJoystick");
    return fn ? fn() : nullptr;
}

// ---------------------------------------------------------------------------------------------
// Startup checks and mod loading.

// True when the host process is DeadRising.exe; also fills g_gameDir.
static bool IsDeadRisingProcess()
{
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return false;
    if (_wcsicmp(slash + 1, L"DeadRising.exe") != 0) return false;
    slash[1] = 0;
    wcscpy_s(g_gameDir, path);
    return true;
}

// True when the exe is the build all addresses were taken from.
static bool IsSupportedBuild()
{
    const BYTE* base = (const BYTE*)GetModuleHandleW(nullptr);
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    if (nt->OptionalHeader.SizeOfImage < kBuildRva + sizeof(kBuild)) return false;
    return memcmp(base + kBuildRva, kBuild, sizeof(kBuild)) == 0;  // includes the terminating 0
}

// g_gameDir + name into out. false, out empty: it does not fit in cch (a long game folder: never the CRT's overflow
// stop of wcscat_s, which would end the game).
static bool GameFile(wchar_t* out, size_t cch, const wchar_t* name)
{
    const size_t a = wcslen(g_gameDir), b = wcslen(name);
    if (!cch || a + b >= cch) {
        if (cch) out[0] = 0;
        return false;
    }
    wmemcpy(out, g_gameDir, a);
    wmemcpy(out + a, name, b + 1);
    return true;
}

static bool ModEnabled(const wchar_t* fileName, const wchar_t* iniKey)
{
    wchar_t ini[MAX_PATH];
    if (!GameFile(ini, MAX_PATH, L"DRCoop.ini")) return true;  // (no ini path: every setting at its default)
    if (ini::ProfileInt(L"Loader", iniKey, 1, ini) != 0) return true;
    Log("%ls disabled in DRCoop.ini", fileName);
    return false;
}

static HMODULE LoadMod(const wchar_t* fileName)
{
    wchar_t path[MAX_PATH];
    if (!GameFile(path, MAX_PATH, fileName)) {
        Log("%ls skipped: the game folder's path is too long", fileName);
        return nullptr;
    }
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        Log("%ls not found, skipped", fileName);
        return nullptr;
    }
    HMODULE m = LoadLibraryW(path);
    if (m)
        Log("loaded %ls at %p", fileName, (void*)m);
    else
        Log("FAILED to load %ls (error %lu)", fileName, GetLastError());
    return m;
}

static int CallInit(CoopInitFn init, const CoopLoaderApi* api, DWORD* code)
{
    *code = 0;
    __try {
        return init(api);
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// HotReload=0: CoopInit right after LoadLibrary, still inside this DllMain, so the core installs the same
// patches at the same moment as when it did so from its own DllMain. An older core without CoopInit already has.
static void InitCore(HMODULE m)
{
    CoopInitFn init = reinterpret_cast<CoopInitFn>(reinterpret_cast<void*>(GetProcAddress(m, "CoopInit")));
    if (!init) {
        Log("DRCoop.dll has no CoopInit export (an older core): it started itself");
        return;
    }
    CoopAbiFn abi = reinterpret_cast<CoopAbiFn>(reinterpret_cast<void*>(GetProcAddress(m, "CoopAbi")));
    uint32_t v = abi ? abi() : 0;
    if (v != DRCOOP_ABI) {
        Log("DRCoop.dll has ABI %u, this loader %u: not started (install dinput8.dll and DRCoop.dll together)", v,
            DRCOOP_ABI);
        return;
    }
    static CoopLoaderApi api;
    HrFillApi(&api, 0, 0, nullptr);
    DWORD code;
    int r = CallInit(init, &api, &code);
    if (code) Log("DRCoop.dll faulted in CoopInit (exception 0x%08lx)", code);
    else if (!r) Log("DRCoop.dll CoopInit returned 0");
}

// (DRCOOP_PUBLIC, build.bat public: DRCoop.dll always loads and there is no hot reload, a development tool. HrFillApi
// stays: the plain start passes the loader API too; the linker drops the rest of hotreload.cpp.)
static void StartCore()
{
#ifdef DRCOOP_PUBLIC
    if (HMODULE m = LoadMod(L"DRCoop.dll")) InitCore(m);
#else
    if (!ModEnabled(L"DRCoop.dll", L"LoadDRCoop")) return;
    wchar_t ini[MAX_PATH];
    if (GameFile(ini, MAX_PATH, L"DRCoop.ini") && ini::ProfileInt(L"Test", L"HotReload", 0, ini) == 1) {
        const uintptr_t delta = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) - kImageBase;
        HrConfig cfg = {};
        cfg.dir = g_gameDir;
        cfg.frameSlot = reinterpret_cast<void**>(kUnitVtbl + 0x30 + delta);
        cfg.expectedOrig = reinterpret_cast<void*>(kUnitUpdate + delta);
        cfg.log = &Log;
        cfg.hotKey = ini::ProfileInt(L"Test", L"HotReloadKey", 1, ini) != 0;
        if (HrStart(cfg) == kHrActive) return;
        Log("starting DRCoop.dll without hot reload");
    }
    if (HMODULE m = LoadMod(L"DRCoop.dll")) InitCore(m);
#endif
}

// The session's header line (logdiff and logrules read it, logfiles::HeadStamp too).
static void WriteHeader(const wchar_t* path, const char* lead)
{
    if (FILE* f = _wfsopen(path, L"a", _SH_DENYNO)) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(f, "%s===== %04u-%02u-%02u, process %lu =====\n", lead, t.wYear, t.wMonth, t.wDay, GetCurrentProcessId());
        fclose(f);
    }
}

static logfiles::Stamp StampOf(const SYSTEMTIME& t)
{
    return {t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond};
}

#ifdef DRCOOP_PUBLIC
// TroubleshootingLog=1: a new file of the session's own in DRCoop-logs, named by this start's local time (a second
// start in the same second takes -2, and so on: CREATE_NEW decides), its path handed to DRCoop.dll, then the folder
// pruned to the newest six. The folder not made or no free name: no log this session (never a block or a crash).
static void OpenTroubleLog(int* removed, int* failed)
{
    *removed = *failed = 0;
    wchar_t dir[MAX_PATH];
    if (!GameFile(dir, MAX_PATH, DRCOOP_LOG_DIR) || !logfiles::MakeLogDir(dir)) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64], path[MAX_PATH];
    for (int seq = 1; seq <= logfiles::kMaxSeq; ++seq) {
        if (!logfiles::LogName(name, 64, StampOf(t), seq) || swprintf(path, MAX_PATH, L"%ls\\%ls", dir, name) <= 0)
            return;
        HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            wcscpy_s(g_logPath, path);
            SetEnvironmentVariableW(DRCOOP_TROUBLE_ENV, path);
            WriteHeader(path, "");
            *removed = logfiles::PruneLogs(dir, name, failed);
            return;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) return;
    }
}
#else
// path as GetFullPathName then GetLongPathName spell it (8.3 short names and . / .. made long) into out; path
// itself when either fails. A UNC path and a mapped drive letter for one folder still read as two folders.
static const wchar_t* LongPath(const wchar_t* path, wchar_t* out)
{
    wchar_t full[MAX_PATH];
    const DWORD f = GetFullPathNameW(path, MAX_PATH, full, nullptr);
    if (f == 0 || f >= MAX_PATH) return path;
    const DWORD l = GetLongPathNameW(full, out, MAX_PATH);
    if (l == 0 || l >= MAX_PATH) wcscpy_s(out, MAX_PATH, full);
    return out;
}

// Another DeadRising.exe running from this folder (it may still write DRCoop.log): true also when one cannot be read.
// Both folders are compared as LongPath spells them.
static bool OtherGameHere()
{
    wchar_t oursBuf[MAX_PATH];
    const wchar_t* ours = LongPath(g_gameDir, oursBuf);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {sizeof(pe)};
    bool other = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !other; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId() || _wcsicmp(pe.szExeFile, L"DeadRising.exe") != 0) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        wchar_t exe[MAX_PATH], theirs[MAX_PATH];
        DWORD n = MAX_PATH;
        other = !p || !QueryFullProcessImageNameW(p, 0, exe, &n) ||
                _wcsnicmp(LongPath(exe, theirs), ours, wcslen(ours)) == 0;
        if (p) CloseHandle(p);
    }
    CloseHandle(snap);
    return other;
}

// A game start (the loader's DllMain only, never a hot reload): the last session's DRCoop.log into DRCoop-logs, named
// by that session's start (HeadStamp: its header's date, its first line's time; else the file's last write), the
// next free -<n> when the name is taken, then the folder pruned to the newest six. nullptr (moved: its name in
// `moved`), or why it stayed in DRCoop.log (this session then appends to it, as before the logs folder).
static const char* RotateDevLog(wchar_t* moved, size_t cch, int* removed, int* failed)
{
    *removed = *failed = 0;
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(g_logPath, GetFileExInfoStandard, &info)) return nullptr;  // (no last log)
    moved[0] = 0;
    if (OtherGameHere()) return "another Dead Rising runs from this folder";
    wchar_t dir[MAX_PATH];
    if (!GameFile(dir, MAX_PATH, DRCOOP_LOG_DIR) || !logfiles::MakeLogDir(dir))
        return "the DRCoop-logs folder could not be made";
    logfiles::Stamp st = {};
    char head[256] = {};
    size_t got = 0;
    if (FILE* f = _wfsopen(g_logPath, L"rb", _SH_DENYNO)) {
        got = fread(head, 1, sizeof(head), f);
        fclose(f);
    }
    if (!logfiles::HeadStamp(head, got, &st)) {
        SYSTEMTIME utc, t;  // (the offset of the file's own date: summer time for a July file in winter)
        if (!FileTimeToSystemTime(&info.ftLastWriteTime, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &t))
            GetLocalTime(&t);
        st = StampOf(t);
    }
    for (int seq = 1; seq <= logfiles::kMaxSeq; ++seq) {
        wchar_t path[MAX_PATH];
        if (!logfiles::LogName(moved, cch, st, seq) || swprintf(path, MAX_PATH, L"%ls\\%ls", dir, moved) <= 0) break;
        if (MoveFileExW(g_logPath, path, 0)) {
            *removed = logfiles::PruneLogs(dir, moved, failed);  // (never the one just moved: a clock set back)
            return nullptr;
        }
        const DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) break;
    }
    moved[0] = 0;
    return "it could not be moved";
}
#endif

static void Startup()
{
    if (!IsDeadRisingProcess()) return;  // some other program loaded us: plain proxy only
    logfiles::LogUtf8();  // (this DLL's own CRT: wide paths go into the log as UTF-8, not cut at a non-ASCII letter)

#ifdef DRCOOP_PUBLIC
    SetEnvironmentVariableW(DRCOOP_TROUBLE_ENV, nullptr);  // (only the file OpenTroubleLog makes, never an inherited one)
    // Nothing is logged unless DRCoop.ini turns the troubleshooting log on: then a new file in DRCoop-logs each start.
    int removed = 0, failed = 0;
    {
        wchar_t ini[MAX_PATH];
        if (GameFile(ini, MAX_PATH, L"DRCoop.ini") && TroubleLogOn(ini)) OpenTroubleLog(&removed, &failed);
    }
    Log("DR1 Coop loader started, game folder %ls", g_gameDir);
    if (removed || failed)
        Log("logs folder: %d older log(s) removed, %d could not be removed (the newest 6 are kept)", removed, failed);
#else
    // DRCoop.log is this session's; the last session's goes into DRCoop-logs first (RotateDevLog).
    GameFile(g_logPath, MAX_PATH, L"DRCoop.log");  // (fits: shorter than DeadRising.exe; else empty: no log)
    wchar_t moved[64] = L"";
    int removed = 0, failed = 0;
    const char* stayed = RotateDevLog(moved, 64, &removed, &failed);
    WriteHeader(g_logPath, "\n");
    Log("DR1 Coop loader started, game folder %ls", g_gameDir);
    if (moved[0])
        Log("logs folder: the last session's log is DRCoop-logs\\%ls (%d older log(s) removed, %d could not be removed; "
            "the newest 6 are kept)", moved, removed, failed);
    else if (stayed)
        Log("logs folder: the last session's log stays in DRCoop.log (%s): this session appends to it", stayed);
#endif

    wchar_t cwd[MAX_PATH];
    DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
    if (n > 0 && n < MAX_PATH - 1) {
        wcscat_s(cwd, L"\\");
        if (_wcsicmp(cwd, g_gameDir) != 0)
            Log("warning: working folder is %ls; DeadRisingEx reads its ini and mods from there", cwd);
    }

    if (!IsSupportedBuild()) {
        Log("unsupported DeadRising.exe build (expected \"%s\"); no mods loaded", kBuild);
    } else {
        Log("game build OK: %s", kBuild);
        if (ModEnabled(L"DeadRisingEx.dll", L"LoadDeadRisingEx")) LoadMod(L"DeadRisingEx.dll");
        StartCore();
    }
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        Startup();
    }
    return TRUE;
}
