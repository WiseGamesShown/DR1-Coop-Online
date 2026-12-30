// pilot_bridge.h: lets a game be driven by the Pilot. Implements protocol 1 (PROTOCOL.md) for a native mod.
//
// One header. In exactly one .cpp, #define PILOT_BRIDGE_IMPLEMENTATION before including it.
// Windows only; links advapi32. Plain C-style C++: no C++ library, no exceptions, builds clean at /W4.
//
//   static void State(PilotState* s, void*) {             // called on the game's thread, once per step
//       PilotState_Num(s, "hp", hp);
//       PilotState_Num(s, "playing", inGame ? 1 : 0);
//   }
//   static void Step(const PilotAction* set, int n, void*) {  // the set wanted now; n == 0 when it lapses
//       for (int i = 0; i < n; ++i)
//           if (set[i].started && !strcmp(set[i].name, "use_item")) UseItem();   // do-once actions
//   }
//   at startup:    PilotBridgeConfig c = {}; c.game = "My Game"; c.write = true; c.state = State; c.step = Step;
//                  c.actionHelp = "move X Z\nattack\nuse_item"; PilotBridge_Start(&c);
//   every frame:   PilotBridge_Pump();
//                  int n; const PilotAction* a = PilotBridge_Actions(&n);   // keep-doing actions: apply these now
//   at exit:       PilotBridge_Stop();
//
// Threads: a small thread owns the pipe. Requests are answered inside PilotBridge_Pump, so the state callback and
// the step callback run on the thread that calls Pump (the game's), one request per call. If Pump is not called for
// two seconds, the waiting request is answered "no frame in time" and never runs later.
// Safety: the action set lapses (Step with n == 0) when no step arrives within the client's ttl, when the client
// disconnects, and at Stop. Only the same user on the same PC can connect.
#ifndef PILOT_BRIDGE_H
#define PILOT_BRIDGE_H
#include <windows.h>

enum { kPilotProtocol = 1, kPilotMaxActions = 32, kPilotMaxArgs = 8, kPilotMaxWord = 64 };

struct PilotAction {
    const char* name;
    int argc;
    const char* argv[kPilotMaxArgs];
    bool started;  // true in the step that first has this action (same name and arguments)
};

struct PilotState;                                                   // filled by the state callback
void PilotState_Num(PilotState* s, const char* name, double value);  // name: letters, digits, '_' and '.'

struct PilotBridgeConfig {
    const char* game;        // shown to whoever drives
    bool write;              // false: the game can be read but not driven
    const char* stateNames;  // optional, for hello: names separated by spaces
    const char* actionHelp;  // optional, for hello: one action per line, its name then its argument names
    void (*state)(PilotState* out, void* user);
    void (*step)(const PilotAction* set, int count, void* user);  // optional
    void* user;
};

bool PilotBridge_Start(const PilotBridgeConfig* config);  // false if the pipe cannot be made (or one already exists)
void PilotBridge_Pump(void);                              // call once per frame
const PilotAction* PilotBridge_Actions(int* count);       // the set in force right now
bool PilotBridge_Connected(void);
void PilotBridge_Stop(void);

#endif  // PILOT_BRIDGE_H

#ifdef PILOT_BRIDGE_IMPLEMENTATION
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma comment(lib, "advapi32.lib")

struct PbOut {
    char* buf;
    int cap, len;
    bool over;
};
struct PilotState {
    PbOut* o;
    bool first;
};
struct PbRequest {
    double id, protocol, ttl;
    bool hasId;
    char method[32];
    int count;
    int argc[kPilotMaxActions];
    char words[kPilotMaxActions][kPilotMaxArgs + 1][kPilotMaxWord];  // [action][0] is its name
    bool tooMany;
};

enum { kPbFree, kPbQueued, kPbRunning, kPbDone };
enum { kPbLine = 16384, kPbReply = 65536 };

static struct {
    PilotBridgeConfig cfg;
    bool started;
    HANDLE pipe, thread, stop, io, done;
    volatile LONG box, connected, dropped;
    char request[kPbLine];
    char reply[kPbReply];
    int replyLen;
    PbRequest rq;
    char words[2][kPilotMaxActions][kPilotMaxArgs + 1][kPilotMaxWord];  // the set in force, and the one before it
    int argc[2][kPilotMaxActions];
    int count[2];
    int cur;
    PilotAction set[kPilotMaxActions];
    DWORD lastStep, ttl;
} g_pb;

// ---- output ----

static void PbPut(PbOut* o, const char* s) {
    int n = (int)strlen(s);
    if (o->len + n >= o->cap) {
        o->over = true;
        return;
    }
    memcpy(o->buf + o->len, s, (size_t)n);
    o->len += n;
    o->buf[o->len] = 0;
}

static void PbPutString(PbOut* o, const char* s, int n) {  // a JSON string; control characters are dropped
    char t[4];
    PbPut(o, "\"");
    for (int i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20) continue;
        if (c == '"' || c == '\\') PbPut(o, "\\");
        t[0] = (char)c;
        t[1] = 0;
        PbPut(o, t);
    }
    PbPut(o, "\"");
}

static void PbPutList(PbOut* o, const char* key, const char* text, char sep) {  // ,"key":["a","b"] from separated text
    if (!text || !*text) return;
    PbPut(o, ",\"");
    PbPut(o, key);
    PbPut(o, "\":[");
    bool first = true;
    for (const char* p = text; *p;) {
        const char* e = p;
        while (*e && *e != sep) ++e;
        if (e > p) {
            if (!first) PbPut(o, ",");
            PbPutString(o, p, (int)(e - p));
            first = false;
        }
        p = *e ? e + 1 : e;
    }
    PbPut(o, "]");
}

void PilotState_Num(PilotState* s, const char* name, double value) {
    if (!s || !name || !*name) return;
    for (const char* p = name; *p; ++p) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.')) return;
    }
    char t[48];
    if (!(value == value) || value > 1e300 || value < -1e300) value = 0;  // NaN or infinite: not JSON
    snprintf(t, sizeof t, "%.9g", value);
    if (!s->first) PbPut(s->o, ",");
    s->first = false;
    PbPut(s->o, "\"");
    PbPut(s->o, name);
    PbPut(s->o, "\":");
    PbPut(s->o, t);
}

// ---- input: just enough JSON for a request ----

struct PbCur {
    const char* p;
    int depth;
};

static void PbWs(PbCur* c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') ++c->p;
}

static bool PbString(PbCur* c, char* out, int cap) {  // text beyond cap - 1 is dropped
    PbWs(c);
    if (*c->p != '"') return false;
    ++c->p;
    int n = 0;
    for (;;) {
        char ch = *c->p;
        if (!ch) return false;
        ++c->p;
        if (ch == '"') break;
        if (ch == '\\') {
            ch = *c->p;
            if (!ch) return false;
            ++c->p;
            if (ch == 'u') {  // \uXXXX: kept as '?', the words this bridge takes are plain
                for (int i = 0; i < 4; ++i) {
                    if (!*c->p) return false;
                    ++c->p;
                }
                ch = '?';
            } else if (ch == 'n' || ch == 't' || ch == 'r' || ch == 'b' || ch == 'f') {
                ch = ' ';
            }
        }
        if (out && n < cap - 1) out[n++] = ch;
    }
    if (out) out[n] = 0;
    return true;
}

static bool PbNumber(PbCur* c, double* v) {
    PbWs(c);
    char* end = 0;
    *v = strtod(c->p, &end);
    if (end == c->p) return false;
    c->p = end;
    return true;
}

static bool PbSkip(PbCur* c) {  // any value
    PbWs(c);
    char ch = *c->p;
    if (ch == '"') return PbString(c, 0, 0);
    if (ch == '{' || ch == '[') {
        const char close = ch == '{' ? '}' : ']';
        if (++c->depth > 16) return false;
        ++c->p;
        PbWs(c);
        if (*c->p == close) {
            ++c->p;
            --c->depth;
            return true;
        }
        for (;;) {
            if (ch == '{') {
                if (!PbString(c, 0, 0)) return false;
                PbWs(c);
                if (*c->p != ':') return false;
                ++c->p;
            }
            if (!PbSkip(c)) return false;
            PbWs(c);
            if (*c->p == ',') {
                ++c->p;
                continue;
            }
            if (*c->p != close) return false;
            ++c->p;
            --c->depth;
            return true;
        }
    }
    if (!strncmp(c->p, "true", 4)) { c->p += 4; return true; }
    if (!strncmp(c->p, "false", 5)) { c->p += 5; return true; }
    if (!strncmp(c->p, "null", 4)) { c->p += 4; return true; }
    double v;
    return PbNumber(c, &v);
}

static bool PbActions(PbCur* c, PbRequest* r) {  // [["name","arg",...],...]
    PbWs(c);
    if (*c->p != '[') return false;
    ++c->p;
    PbWs(c);
    if (*c->p == ']') {
        ++c->p;
        return true;
    }
    for (;;) {
        PbWs(c);
        if (*c->p != '[') return false;
        ++c->p;
        int words = 0;
        const bool room = r->count < kPilotMaxActions;
        if (!room) r->tooMany = true;
        PbWs(c);
        if (*c->p != ']') {
            for (;;) {
                const bool fits = room && words <= kPilotMaxArgs;
                if (!fits && room) r->tooMany = true;
                if (!PbString(c, fits ? r->words[r->count][words] : 0, kPilotMaxWord)) return false;
                if (fits) ++words;
                PbWs(c);
                if (*c->p == ',') {
                    ++c->p;
                    continue;
                }
                break;
            }
        }
        if (*c->p != ']') return false;
        ++c->p;
        if (room && words > 0) {
            r->argc[r->count] = words - 1;
            ++r->count;
        }
        PbWs(c);
        if (*c->p == ',') {
            ++c->p;
            continue;
        }
        if (*c->p != ']') return false;
        ++c->p;
        return true;
    }
}

static bool PbObject(PbCur* c, PbRequest* r, bool params) {  // the request, or its params
    PbWs(c);
    if (*c->p != '{') return false;
    ++c->p;
    PbWs(c);
    if (*c->p == '}') {
        ++c->p;
        return true;
    }
    for (;;) {
        char key[32];
        if (!PbString(c, key, sizeof key)) return false;
        PbWs(c);
        if (*c->p != ':') return false;
        ++c->p;
        bool ok;
        if (!params && !strcmp(key, "id")) ok = PbNumber(c, &r->id), r->hasId = ok;
        else if (!params && !strcmp(key, "method")) ok = PbString(c, r->method, sizeof r->method);
        else if (!params && !strcmp(key, "params")) ok = PbObject(c, r, true);
        else if (params && !strcmp(key, "protocol")) ok = PbNumber(c, &r->protocol);
        else if (params && !strcmp(key, "ttl")) ok = PbNumber(c, &r->ttl);
        else if (params && !strcmp(key, "actions")) ok = PbActions(c, r);
        else ok = PbSkip(c);
        if (!ok) return false;
        PbWs(c);
        if (*c->p == ',') {
            ++c->p;
            continue;
        }
        if (*c->p != '}') return false;
        ++c->p;
        return true;
    }
}

// ---- the game thread's side ----

static void PbShow(void) {  // points g_pb.set at the set in force
    const int k = g_pb.cur;
    for (int i = 0; i < g_pb.count[k]; ++i) {
        g_pb.set[i].name = g_pb.words[k][i][0];
        g_pb.set[i].argc = g_pb.argc[k][i];
        for (int a = 0; a < kPilotMaxArgs; ++a) g_pb.set[i].argv[a] = a < g_pb.argc[k][i] ? g_pb.words[k][i][a + 1] : "";
    }
}

static void PbLapse(void) {
    if (g_pb.count[g_pb.cur] == 0) return;
    g_pb.cur ^= 1;
    g_pb.count[g_pb.cur] = 0;
    if (g_pb.cfg.step) g_pb.cfg.step(g_pb.set, 0, g_pb.cfg.user);
}

static void PbFail(PbOut* o, const PbRequest* r, int code, const char* message) {
    char t[160];
    o->len = 0;
    o->over = false;
    if (r && r->hasId) snprintf(t, sizeof t, "{\"id\":%.0f,\"ok\":false,\"error\":{\"code\":%d,\"message\":", r->id, code);
    else snprintf(t, sizeof t, "{\"id\":null,\"ok\":false,\"error\":{\"code\":%d,\"message\":", code);
    PbPut(o, t);
    PbPutString(o, message, (int)strlen(message));
    PbPut(o, "}}\n");
}

static void PbAnswer(const char* line) {  // one request, on the game's thread
    PbOut o = {g_pb.reply, kPbReply, 0, false};
    PbRequest* r = &g_pb.rq;
    memset(r, 0, sizeof *r);
    r->protocol = kPilotProtocol;
    r->ttl = 250;
    PbCur c = {line, 0};
    char t[96];
    if (!PbObject(&c, r, false)) {
        PbFail(&o, 0, -32700, "not JSON");
    } else if (!r->method[0]) {
        PbFail(&o, r, -32600, "no method");
    } else if (!strcmp(r->method, "hello")) {
        if ((int)r->protocol != kPilotProtocol) {
            PbFail(&o, r, -32602, "this game speaks protocol 1");
        } else {
            snprintf(t, sizeof t, "{\"id\":%.0f,\"ok\":true,\"result\":{\"protocol\":%d,\"game\":", r->id, kPilotProtocol);
            PbPut(&o, t);
            const char* game = g_pb.cfg.game ? g_pb.cfg.game : "";
            PbPutString(&o, game, (int)strlen(game));
            PbPut(&o, g_pb.cfg.write ? ",\"write\":true" : ",\"write\":false");
            PbPutList(&o, "state", g_pb.cfg.stateNames, ' ');
            PbPutList(&o, "actions", g_pb.cfg.actionHelp, '\n');
            PbPut(&o, "}}\n");
        }
    } else if (!strcmp(r->method, "step")) {
        if (r->tooMany) {
            PbFail(&o, r, -32602, "too many actions or arguments");
        } else if (r->count > 0 && !g_pb.cfg.write) {
            PbFail(&o, r, -32010, "actions are switched off");
        } else {
            const int old = g_pb.cur, now = old ^ 1;
            g_pb.count[now] = r->count;
            for (int i = 0; i < r->count; ++i) {
                g_pb.argc[now][i] = r->argc[i];
                memcpy(g_pb.words[now][i], r->words[i], sizeof r->words[i]);
                bool had = false;
                for (int k = 0; k < g_pb.count[old] && !had; ++k) {
                    had = g_pb.argc[old][k] == r->argc[i];
                    for (int a = 0; had && a <= r->argc[i]; ++a) had = !strcmp(g_pb.words[old][k][a], r->words[i][a]);
                }
                g_pb.set[i].started = !had;
            }
            g_pb.cur = now;
            PbShow();
            g_pb.lastStep = GetTickCount();
            g_pb.ttl = !(r->ttl >= 50) ? 50 : r->ttl > 5000 ? 5000 : (DWORD)r->ttl;
            if (g_pb.cfg.step && (r->count > 0 || g_pb.count[old] > 0)) g_pb.cfg.step(g_pb.set, r->count, g_pb.cfg.user);
            snprintf(t, sizeof t, "{\"id\":%.0f,\"ok\":true,\"result\":{\"state\":{", r->id);
            PbPut(&o, t);
            PilotState s = {&o, true};
            if (g_pb.cfg.state) g_pb.cfg.state(&s, g_pb.cfg.user);
            PbPut(&o, "}}}\n");
        }
    } else {
        PbFail(&o, r, -32601, "unknown method");
    }
    if (o.over) PbFail(&o, r, -32011, "the answer does not fit in a reply");
    g_pb.replyLen = o.len;
}

void PilotBridge_Pump(void) {
    if (!g_pb.started) return;
    if (InterlockedCompareExchange(&g_pb.box, kPbRunning, kPbQueued) == kPbQueued) {
        PbAnswer(g_pb.request);
        InterlockedExchange(&g_pb.box, kPbDone);
        SetEvent(g_pb.done);
    }
    const bool dropped = InterlockedExchange(&g_pb.dropped, 0) != 0;
    if (dropped || GetTickCount() - g_pb.lastStep > g_pb.ttl) PbLapse();
}

const PilotAction* PilotBridge_Actions(int* count) {
    if (count) *count = g_pb.started ? g_pb.count[g_pb.cur] : 0;
    return g_pb.set;
}

bool PilotBridge_Connected(void) { return g_pb.started && g_pb.connected != 0; }

// ---- the pipe thread's side ----

static bool PbIo(bool write, void* buf, DWORD len, DWORD* moved) {  // false: stopping, or the client is gone
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = g_pb.io;
    ResetEvent(g_pb.io);
    *moved = 0;
    const BOOL ok = write ? WriteFile(g_pb.pipe, buf, len, moved, &ov) : ReadFile(g_pb.pipe, buf, len, moved, &ov);
    if (!ok) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        HANDLE h[2] = {g_pb.stop, g_pb.io};
        if (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0) {
            CancelIo(g_pb.pipe);
            return false;
        }
        if (!GetOverlappedResult(g_pb.pipe, &ov, moved, FALSE)) return false;
    }
    return *moved > 0;
}

static bool PbServe(const char* line, int n, bool tooLong) {  // false: stop serving this client
    DWORD moved;
    static char sorry[200];
    PbOut o = {sorry, sizeof sorry, 0, false};
    if (tooLong) {
        PbFail(&o, 0, -32600, "the request line is too long");  // the line was dropped, never run
        return PbIo(true, sorry, (DWORD)o.len, &moved);
    }
    memcpy(g_pb.request, line, (size_t)n + 1);
    ResetEvent(g_pb.done);
    InterlockedExchange(&g_pb.box, kPbQueued);
    HANDLE h[2] = {g_pb.stop, g_pb.done};
    DWORD w = WaitForMultipleObjects(2, h, FALSE, 2000);
    if (w == WAIT_TIMEOUT) {
        if (InterlockedCompareExchange(&g_pb.box, kPbFree, kPbQueued) == kPbQueued) {  // never started: it will not run later
            PbFail(&o, 0, -32001, "the game ran no frame in time");
            return PbIo(true, sorry, (DWORD)o.len, &moved);
        }
        w = WaitForMultipleObjects(2, h, FALSE, INFINITE);  // it is running on the game's thread: wait for it
    }
    if (w != WAIT_OBJECT_0 + 1) return false;
    InterlockedExchange(&g_pb.box, kPbFree);
    return PbIo(true, g_pb.reply, (DWORD)g_pb.replyLen, &moved);
}

static DWORD WINAPI PbThread(void*) {
    static char line[kPbLine];
    while (WaitForSingleObject(g_pb.stop, 0) != WAIT_OBJECT_0) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = g_pb.io;
        ResetEvent(g_pb.io);
        if (!ConnectNamedPipe(g_pb.pipe, &ov)) {
            const DWORD e = GetLastError();
            if (e == ERROR_IO_PENDING) {
                HANDLE h[2] = {g_pb.stop, g_pb.io};
                if (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    CancelIo(g_pb.pipe);
                    break;
                }
            } else if (e != ERROR_PIPE_CONNECTED) {
                Sleep(50);
                continue;
            }
        }
        InterlockedExchange(&g_pb.connected, 1);
        int n = 0;
        bool tooLong = false, serving = true;
        while (serving) {
            char chunk[4096];
            DWORD got = 0;
            if (!PbIo(false, chunk, sizeof chunk, &got)) break;
            for (DWORD i = 0; i < got && serving; ++i) {
                const char ch = chunk[i];
                if (ch == '\n') {
                    line[n] = 0;
                    serving = PbServe(line, n, tooLong);
                    n = 0;
                    tooLong = false;
                } else if (ch != '\r') {
                    if (n < kPbLine - 1) line[n++] = ch;
                    else tooLong = true;
                }
            }
        }
        InterlockedExchange(&g_pb.connected, 0);
        InterlockedExchange(&g_pb.dropped, 1);  // the game's thread lets go of the actions
        DisconnectNamedPipe(g_pb.pipe);
    }
    return 0;
}

static bool PbUserOnly(SECURITY_ATTRIBUTES* sa) {  // this user only, and nobody over the network
    HANDLE token = 0;
    BYTE info[256];
    DWORD n = 0;
    LPWSTR sid = 0;
    bool ok = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenUser, info, sizeof info, &n) && ConvertSidToStringSidW(((TOKEN_USER*)info)->User.Sid, &sid)) {
            wchar_t sddl[256];
            swprintf(sddl, 256, L"D:P(D;;GA;;;NU)(A;;GA;;;%ls)", sid);
            ok = ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa->lpSecurityDescriptor, 0) != 0;
            LocalFree(sid);
        }
        CloseHandle(token);
    }
    return ok;
}

bool PilotBridge_Start(const PilotBridgeConfig* config) {
    if (g_pb.started || !config) return false;
    memset(&g_pb, 0, sizeof g_pb);
    g_pb.cfg = *config;
    g_pb.ttl = 250;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    if (!PbUserOnly(&sa)) return false;
    wchar_t name[64];
    swprintf(name, 64, L"\\\\.\\pipe\\pilot-bridge-%lu", GetCurrentProcessId());
    g_pb.pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPbReply, kPbLine, 0, &sa);
    LocalFree(sa.lpSecurityDescriptor);
    if (g_pb.pipe == INVALID_HANDLE_VALUE) {
        g_pb.pipe = 0;
        return false;
    }
    g_pb.stop = CreateEventW(0, TRUE, FALSE, 0);
    g_pb.io = CreateEventW(0, TRUE, FALSE, 0);
    g_pb.done = CreateEventW(0, TRUE, FALSE, 0);
    g_pb.thread = CreateThread(0, 0, PbThread, 0, 0, 0);
    g_pb.started = g_pb.stop && g_pb.io && g_pb.done && g_pb.thread;
    if (!g_pb.started) {
        g_pb.started = true;  // so Stop cleans up what was made
        PilotBridge_Stop();
        return false;
    }
    return true;
}

void PilotBridge_Stop(void) {
    if (!g_pb.started) return;
    if (g_pb.stop) SetEvent(g_pb.stop);
    if (g_pb.thread) {
        WaitForSingleObject(g_pb.thread, 3000);
        CloseHandle(g_pb.thread);
    }
    PbLapse();
    if (g_pb.pipe) CloseHandle(g_pb.pipe);
    if (g_pb.stop) CloseHandle(g_pb.stop);
    if (g_pb.io) CloseHandle(g_pb.io);
    if (g_pb.done) CloseHandle(g_pb.done);
    g_pb.started = false;
    g_pb.pipe = g_pb.thread = g_pb.stop = g_pb.io = g_pb.done = 0;
}

#endif  // PILOT_BRIDGE_IMPLEMENTATION
