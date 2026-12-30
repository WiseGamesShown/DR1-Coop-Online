// Test bridge: a local named pipe (\\.\pipe\drcoop-bridge-<pid>) that answers JSON requests, one per line, so tests
// can read the running game's state and (with write on) drive it. Game-agnostic: the game supplies its methods, a
// dispatcher run on its main thread (Bridge_Pump) and a resolver for peek roots. See notes\designs\bridge.md.
//
// Threads: the pipe thread answers ping/version/methods/log/log.wait/peek{now} itself; every other request goes
// through a one-slot mailbox that Bridge_Pump drains, one request per frame, each under its own __try.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Error codes (aligned with coop-anything's PROTOCOL.md).
enum : int {
    kBridgeParseError   = -32700,
    kBridgeBadRequest   = -32600,
    kBridgeNoMethod     = -32601,
    kBridgeBadParams    = -32602,
    kBridgeNoFrame      = -32001,  // no frame ran it in time
    kBridgeBusy         = -32003,
    kBridgeWriteOff     = -32010,
    kBridgeUnavailable  = -32011,  // not available now (no player, unloading, not connected)
    kBridgeAddrRefused  = -32012,
    kBridgeFault        = -32013,
    kBridgeScriptBusy   = -32014,
    kBridgeShuttingDown = -32015,
};

constexpr size_t kBridgeMaxLine   = 4096;        // request line limit (bytes, without the newline)
constexpr size_t kBridgeMaxReply  = 256 * 1024;  // reply limit; longer results are cut with "truncated":true
constexpr size_t kBridgeScratch   = 40 * 1024;   // per-request memory kept across continuations
constexpr int    kBridgeMaxParams = 16;
constexpr int    kBridgeMaxPeek   = 4096;

// Bounded JSON writer. Each value is written whole or not at all; once out of room it sets `truncated`, ignores the
// rest, and Finish() closes what is open, so the output is always valid JSON. Bytes >= 0x80 become \u00XX.
struct BridgeJson {
    char*   buf;
    size_t  size, cap, len;  // size: the whole buffer; cap: what values may use (32 bytes less)
    bool    truncated;
    int     depth;
    char    close[24];  // '}' or ']' per open container
    bool    first[24];

    void Init(char* b, size_t c);
    void Obj(const char* key = nullptr);  // key only inside an object
    void Arr(const char* key = nullptr);
    void End();
    void Str(const char* key, const char* s);
    void StrN(const char* key, const char* s, size_t n);
    void Int(const char* key, int64_t v);
    void Uint(const char* key, uint64_t v);
    void Hex(const char* key, uint64_t v);    // "0x1c"
    void Num(const char* key, double v);      // NaN/inf -> null
    void Bool(const char* key, bool v);
    void Null(const char* key);
    void Bytes(const char* key, const void* p, size_t n);  // hex string "0a1b..."
    void Raw(const char* key, const char* json);           // a value already in JSON
    size_t Finish();

    bool Room(size_t n) const { return !truncated && n <= cap - len; }
    bool Put(const char* key, const char* value, size_t valueLen);  // comma, key, value; false = no room
};

// A parsed request: {"id":N,"method":"name","params":{flat scalars}}.
enum : uint8_t { kParamStr, kParamNum, kParamBool, kParamNull };
struct BridgeParam {
    uint16_t key, str;  // offsets into pool
    uint8_t  type;
    double   num;
};
struct BridgeRequest {
    int64_t     id;
    bool        hasId;
    char        method[32];
    int         nParams;
    BridgeParam p[kBridgeMaxParams];
    char        pool[kBridgeMaxLine + kBridgeMaxParams * 2 + 2];
    uint32_t    timeoutMs;  // params.timeoutMs, capped per method

    const BridgeParam* Find(const char* key) const;
    bool        Has(const char* key) const { return Find(key) != nullptr; }
    const char* Str(const char* key, const char* def) const;  // strings only
    double      Num(const char* key, double def) const;       // numbers, bools, or strings like "0x1C" / "12"
    bool        Bool(const char* key, bool def) const;        // bools, numbers, "1"/"true"
};

// Parses one line. Returns 0, or an error code with a message (and whatever id was read).
int Bridge_Parse(const char* line, size_t n, BridgeRequest* rq, char* err, size_t errLen);

// Method flags.
enum : uint8_t {
    kBridgeWrite = 1,  // changes game state: Bridge=2 only
    kBridgeLong  = 2,  // timeoutMs may go to 120000 (else 10000)
};
struct BridgeMethod {
    const char* name;
    uint8_t     flags;
    const char* help;
};

enum : int { kBridgeDone = 0, kBridgePending = 1, kBridgeFailed = 2 };

// One run of a main-thread handler. Return kBridgeDone (result written to `out`, an open object), kBridgePending
// (run again next frame; anything written is dropped) or c->Fail(...).
struct BridgeCall {
    const BridgeRequest* rq;
    BridgeJson* out;
    uint32_t    calls;       // 0 on the first run, then 1, 2, ... for continuations
    uint32_t    startMs;     // when it first ran (Bridge_NowMs)
    uint32_t    deadlineMs;  // queued + timeoutMs: a continuation should finish by then
    bool        cancelled;   // the client gave up: finish now (Done or Fail)
    uint8_t*    scratch;     // kBridgeScratch bytes, zeroed before the first run
    void*       frame;       // what the game passed to Bridge_Pump
    int         errCode;
    char        errMsg[200];

    int Fail(int code, const char* fmt, ...);
};

using BridgeDispatchFn = int (*)(BridgeCall* c);
// Peek roots: name ("main", "p1", ...) or, for "s:<va>", name "s" with the static address in arg.
// May run on the pipe thread (peek{now:1}): read only, and expect faults (the caller guards it).
using BridgeRootFn = bool (*)(const char* name, uint64_t arg, uintptr_t* out);
// Adds game fields to ping (version = false) or version (version = true). Pipe thread: constants only.
using BridgeInfoFn = void (*)(BridgeJson* out, bool version);
using BridgeLogFn = void (*)(const char* fmt, ...);
// Ranges peek must also refuse besides the bridge's own image (true = refused). Any thread; guarded like root.
using BridgeRefuseFn = bool (*)(uintptr_t a, size_t n);

struct BridgeConfig {
    bool                write;        // Bridge=2: write methods allowed
    const BridgeMethod* methods;      // the game's main-thread methods
    int                 methodCount;
    BridgeDispatchFn    dispatch;
    BridgeRootFn        root;
    BridgeInfoFn        info;
    BridgeLogFn         log;
    BridgeRefuseFn      refuse;       // optional
    const wchar_t*      pipeName;     // null = \\.\pipe\drcoop-bridge-<pid>
    uint32_t            slackMs;      // the pipe thread waits timeoutMs + this for the main thread (0 = 2000)
};

bool Bridge_Start(const BridgeConfig& cfg);  // false if the pipe could not be made (name taken, ...)
bool Bridge_Stop();                          // idempotent; true if the pipe thread exited (after a 2 s timeout
                                             // the next calls only poll it)
bool Bridge_Shutdown();                      // Stop and close every handle (before the DLL is unloaded)
bool Bridge_Running();
void Bridge_NoteFrame(uint64_t frame, bool modDisabled);  // top of the unit loop hook, every frame
void Bridge_Pump(void* frame);                            // main thread: runs at most one request
void Bridge_LogEnable(bool on);
void Bridge_LogLine(const char* line);                    // any thread; no-op while the ring is off
uint32_t Bridge_LogNext();                                // sequence number the next line gets
int  Bridge_LogWrite(BridgeJson* out, const char* key, uint32_t since, int max, uint32_t* next);
uint32_t Bridge_NowMs();
void Bridge_FormatParams(const BridgeRequest* rq, char* out, size_t n);  // "who=p2 id=0x3c" for the log
// Peek helpers (also used by the game's handlers): resolve an address spec and copy bytes, refusing unreadable
// memory, the image bridge.cpp is linked into and the game's refuse ranges. 0 or an error code with a message.
int  Bridge_Resolve(const char* spec, uintptr_t* addr, char* err, size_t errLen);
int  Bridge_Read(uintptr_t addr, void* dst, size_t n, char* err, size_t errLen);
bool Bridge_Readable(const void* p, size_t n);
// True on a thread that is inside one of the bridge's own __try blocks (handlers, peek reads): a vectored crash
// logger skips those faults, which the bridge catches and answers itself.
bool Bridge_Guarded();
