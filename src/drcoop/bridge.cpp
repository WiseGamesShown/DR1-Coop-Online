// Test bridge: pipe server, JSON request parser and writer, mailbox, log ring, peek. No game addresses here: the game
// passes its methods, dispatcher and peek roots in BridgeConfig. See bridge.h and notes\designs\bridge.md.
#include "bridge.h"

#include <windows.h>
#include <sddl.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;  // the module bridge.cpp is linked into (DRCoop.dll, or a test exe)

// ---------------------------------------------------------------------------------------------
// Clock

uint32_t Bridge_NowMs()  // same clock as DRCoop's NowMs (performance counter, ms)
{
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<uint32_t>(static_cast<uint64_t>(c.QuadPart) * 1000 / static_cast<uint64_t>(freq.QuadPart));
}

static void LocalTimeText(char out[13])  // HH:MM:SS.mmm, the DRCoop.log line clock
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(out, 13, "%02u:%02u:%02u.%03u", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
}

// ---------------------------------------------------------------------------------------------
// JSON writer

static size_t EscLen(unsigned char c)
{
    if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t') return 2;
    return c < 0x20 || c >= 0x80 ? 6 : 1;
}

static size_t EscPut(char* d, unsigned char c)
{
    static const char hex[] = "0123456789abcdef";
    switch (c) {
    case '"': d[0] = '\\'; d[1] = '"'; return 2;
    case '\\': d[0] = '\\'; d[1] = '\\'; return 2;
    case '\n': d[0] = '\\'; d[1] = 'n'; return 2;
    case '\r': d[0] = '\\'; d[1] = 'r'; return 2;
    case '\t': d[0] = '\\'; d[1] = 't'; return 2;
    default:
        if (c >= 0x20 && c < 0x80) {
            d[0] = static_cast<char>(c);
            return 1;
        }
        memcpy(d, "\\u00", 4);
        d[4] = hex[c >> 4];
        d[5] = hex[c & 15];
        return 6;
    }
}

void BridgeJson::Init(char* b, size_t c)
{
    buf = b;
    size = c;
    cap = c > 32 ? c - 32 : 0;  // 32 bytes kept for Finish's closers and the terminator
    len = 0;
    truncated = false;
    depth = 0;
}

// Writes the comma and key if `extra` more bytes fit after them; false (and truncated) if not.
static bool Lead(BridgeJson& j, const char* key, size_t extra)
{
    if (j.truncated) return false;
    const bool comma = j.depth > 0 && !j.first[j.depth - 1];
    const size_t keyLen = key ? strlen(key) : 0;
    const size_t need = (comma ? 1 : 0) + (key ? keyLen + 3 : 0) + extra;
    if (need > j.cap - j.len) {
        j.truncated = true;
        return false;
    }
    if (comma) j.buf[j.len++] = ',';
    if (key) {
        j.buf[j.len++] = '"';
        memcpy(j.buf + j.len, key, keyLen);
        j.len += keyLen;
        j.buf[j.len++] = '"';
        j.buf[j.len++] = ':';
    }
    if (j.depth > 0) j.first[j.depth - 1] = false;
    return true;
}

bool BridgeJson::Put(const char* key, const char* value, size_t valueLen)
{
    if (!Lead(*this, key, valueLen)) return false;
    memcpy(buf + len, value, valueLen);
    len += valueLen;
    return true;
}

void BridgeJson::Obj(const char* key)
{
    if (depth >= static_cast<int>(sizeof(close))) {
        truncated = true;
        return;
    }
    if (!Put(key, "{", 1)) return;
    close[depth] = '}';
    first[depth++] = true;
}

void BridgeJson::Arr(const char* key)
{
    if (depth >= static_cast<int>(sizeof(close))) {
        truncated = true;
        return;
    }
    if (!Put(key, "[", 1)) return;
    close[depth] = ']';
    first[depth++] = true;
}

void BridgeJson::End()
{
    if (truncated || depth == 0) return;  // (after a cut, Finish closes what is open)
    if (len >= cap) {
        truncated = true;
        return;
    }
    buf[len++] = close[--depth];
}

void BridgeJson::StrN(const char* key, const char* s, size_t n)
{
    size_t esc = 2;
    for (size_t i = 0; i < n; ++i) esc += EscLen(static_cast<unsigned char>(s[i]));
    if (!Lead(*this, key, esc)) return;
    buf[len++] = '"';
    for (size_t i = 0; i < n; ++i) len += EscPut(buf + len, static_cast<unsigned char>(s[i]));
    buf[len++] = '"';
}

void BridgeJson::Str(const char* key, const char* s)
{
    if (!s) Null(key);
    else StrN(key, s, strlen(s));
}

void BridgeJson::Int(const char* key, int64_t v)
{
    char t[32];
    int n = snprintf(t, sizeof(t), "%lld", static_cast<long long>(v));
    Put(key, t, static_cast<size_t>(n));
}

void BridgeJson::Uint(const char* key, uint64_t v)
{
    char t[32];
    int n = snprintf(t, sizeof(t), "%llu", static_cast<unsigned long long>(v));
    Put(key, t, static_cast<size_t>(n));
}

void BridgeJson::Hex(const char* key, uint64_t v)
{
    char t[32];
    int n = snprintf(t, sizeof(t), "\"0x%llx\"", static_cast<unsigned long long>(v));
    Put(key, t, static_cast<size_t>(n));
}

void BridgeJson::Num(const char* key, double v)
{
    if (!isfinite(v)) {
        Put(key, "null", 4);
        return;
    }
    char t[40];
    int n = snprintf(t, sizeof(t), "%.9g", v);
    Put(key, t, static_cast<size_t>(n));
}

void BridgeJson::Bool(const char* key, bool v) { Put(key, v ? "true" : "false", v ? 4 : 5); }
void BridgeJson::Null(const char* key) { Put(key, "null", 4); }
void BridgeJson::Raw(const char* key, const char* json) { Put(key, json, strlen(json)); }

void BridgeJson::Bytes(const char* key, const void* p, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    if (!Lead(*this, key, n * 2 + 2)) return;
    const uint8_t* b = static_cast<const uint8_t*>(p);
    buf[len++] = '"';
    for (size_t i = 0; i < n; ++i) {
        buf[len++] = hex[b[i] >> 4];
        buf[len++] = hex[b[i] & 15];
    }
    buf[len++] = '"';
}

size_t BridgeJson::Finish()
{
    while (depth > 0 && len < size) buf[len++] = close[--depth];
    if (len < size) buf[len] = 0;
    return len;
}

// ---------------------------------------------------------------------------------------------
// Request parser: one flat JSON object. Strings are decoded into rq->pool (never longer than the line).

namespace {
struct Parser {
    const char*    s;
    size_t         n, i;
    BridgeRequest* rq;
    size_t         pool;
};
}  // namespace

static void Ws(Parser& p)
{
    while (p.i < p.n && (p.s[p.i] == ' ' || p.s[p.i] == '\t' || p.s[p.i] == '\r' || p.s[p.i] == '\n')) ++p.i;
}

static int Hex4(const char* s, unsigned* v)
{
    *v = 0;
    for (int k = 0; k < 4; ++k) {
        char c = s[k];
        unsigned d = c >= '0' && c <= '9' ? unsigned(c - '0') : c >= 'a' && c <= 'f' ? unsigned(c - 'a' + 10)
                   : c >= 'A' && c <= 'F' ? unsigned(c - 'A' + 10) : 16u;
        if (d > 15) return -1;
        *v = *v << 4 | d;
    }
    return 0;
}

// At a '"': decodes the string into the pool. Returns its offset, or -1.
static int ParseString(Parser& p)
{
    if (p.i >= p.n || p.s[p.i] != '"') return -1;
    ++p.i;
    const size_t start = p.pool;
    const size_t poolCap = sizeof(p.rq->pool) - 1;
    for (;;) {
        if (p.i >= p.n) return -1;
        unsigned char c = static_cast<unsigned char>(p.s[p.i++]);
        if (c == '"') break;
        if (c < 0x20) return -1;
        char out[4];
        size_t k = 0;
        if (c != '\\') {
            out[k++] = static_cast<char>(c);
        } else {
            if (p.i >= p.n) return -1;
            char e = p.s[p.i++];
            switch (e) {
            case '"': out[k++] = '"'; break;
            case '\\': out[k++] = '\\'; break;
            case '/': out[k++] = '/'; break;
            case 'b': out[k++] = '\b'; break;
            case 'f': out[k++] = '\f'; break;
            case 'n': out[k++] = '\n'; break;
            case 'r': out[k++] = '\r'; break;
            case 't': out[k++] = '\t'; break;
            case 'u': {
                unsigned v;
                if (p.n - p.i < 4 || Hex4(p.s + p.i, &v) != 0) return -1;
                p.i += 4;
                if (v == 0) return -1;  // (strings are C strings here)
                if (v < 0x80) out[k++] = static_cast<char>(v);
                else if (v < 0x800) {
                    out[k++] = static_cast<char>(0xC0 | v >> 6);
                    out[k++] = static_cast<char>(0x80 | (v & 0x3F));
                } else if (v >= 0xD800 && v <= 0xDFFF) {
                    out[k++] = '?';  // surrogates: not needed by any method
                } else {
                    out[k++] = static_cast<char>(0xE0 | v >> 12);
                    out[k++] = static_cast<char>(0x80 | (v >> 6 & 0x3F));
                    out[k++] = static_cast<char>(0x80 | (v & 0x3F));
                }
                break;
            }
            default: return -1;
            }
        }
        if (p.pool + k > poolCap) return -1;
        memcpy(p.rq->pool + p.pool, out, k);
        p.pool += k;
    }
    if (p.pool >= poolCap + 1) return -1;
    p.rq->pool[p.pool++] = 0;
    return static_cast<int>(start);
}

static bool ParseNumber(Parser& p, double* v)
{
    const size_t start = p.i;
    if (p.i < p.n && p.s[p.i] == '-') ++p.i;
    if (p.i >= p.n) return false;
    if (p.s[p.i] == '0') ++p.i;
    else if (p.s[p.i] >= '1' && p.s[p.i] <= '9')
        while (p.i < p.n && p.s[p.i] >= '0' && p.s[p.i] <= '9') ++p.i;
    else return false;
    if (p.i < p.n && p.s[p.i] == '.') {
        ++p.i;
        if (p.i >= p.n || p.s[p.i] < '0' || p.s[p.i] > '9') return false;
        while (p.i < p.n && p.s[p.i] >= '0' && p.s[p.i] <= '9') ++p.i;
    }
    if (p.i < p.n && (p.s[p.i] == 'e' || p.s[p.i] == 'E')) {
        ++p.i;
        if (p.i < p.n && (p.s[p.i] == '+' || p.s[p.i] == '-')) ++p.i;
        if (p.i >= p.n || p.s[p.i] < '0' || p.s[p.i] > '9') return false;
        while (p.i < p.n && p.s[p.i] >= '0' && p.s[p.i] <= '9') ++p.i;
    }
    char t[64];
    const size_t len = p.i - start;
    if (len >= sizeof(t)) return false;
    memcpy(t, p.s + start, len);
    t[len] = 0;
    *v = strtod(t, nullptr);
    return isfinite(*v) != 0;
}

static bool Literal(Parser& p, const char* word)
{
    size_t k = strlen(word);
    if (p.n - p.i < k || memcmp(p.s + p.i, word, k) != 0) return false;
    p.i += k;
    return true;
}

// A scalar value into *out. Returns 0, or 1 if the value is an object/array (nested), or -1 on bad JSON.
static int ParseScalar(Parser& p, BridgeParam* out)
{
    if (p.i >= p.n) return -1;
    char c = p.s[p.i];
    if (c == '{' || c == '[') return 1;
    if (c == '"') {
        int off = ParseString(p);
        if (off < 0) return -1;
        out->type = kParamStr;
        out->str = static_cast<uint16_t>(off);
        return 0;
    }
    if (Literal(p, "true") || Literal(p, "false")) {
        out->type = kParamBool;
        out->num = p.s[p.i - 1] == 'e' && p.s[p.i - 2] == 'u' ? 1.0 : 0.0;
        return 0;
    }
    if (Literal(p, "null")) {
        out->type = kParamNull;
        return 0;
    }
    if (!ParseNumber(p, &out->num)) return -1;
    out->type = kParamNum;
    return 0;
}

static int ParseFail(char* err, size_t errLen, int code, const char* msg)
{
    snprintf(err, errLen, "%s", msg);
    return code;
}

int Bridge_Parse(const char* line, size_t n, BridgeRequest* rq, char* err, size_t errLen)
{
    rq->id = 0;
    rq->hasId = false;
    rq->method[0] = 0;
    rq->nParams = 0;
    rq->timeoutMs = 5000;
    Parser p = {line, n, 0, rq, 0};
    bool haveMethod = false;
    Ws(p);
    if (p.i >= p.n || p.s[p.i] != '{') return ParseFail(err, errLen, kBridgeParseError, "parse error: expected an object");
    ++p.i;
    Ws(p);
    if (p.i < p.n && p.s[p.i] == '}') ++p.i;
    else {
        for (;;) {
            Ws(p);
            const size_t mark = p.pool;
            int keyOff = ParseString(p);
            if (keyOff < 0) return ParseFail(err, errLen, kBridgeParseError, "parse error: bad key");
            char key[16];
            snprintf(key, sizeof(key), "%s", rq->pool + keyOff);
            p.pool = mark;  // top-level keys are not kept
            Ws(p);
            if (p.i >= p.n || p.s[p.i] != ':') return ParseFail(err, errLen, kBridgeParseError, "parse error: expected ':'");
            ++p.i;
            Ws(p);
            if (strcmp(key, "params") == 0 && p.i < p.n && p.s[p.i] == '{') {
                ++p.i;
                Ws(p);
                if (p.i < p.n && p.s[p.i] == '}') ++p.i;
                else {
                    for (;;) {
                        Ws(p);
                        if (rq->nParams >= kBridgeMaxParams)
                            return ParseFail(err, errLen, kBridgeBadParams, "bad params: more than 16");
                        BridgeParam& bp = rq->p[rq->nParams];
                        int k = ParseString(p);
                        if (k < 0) return ParseFail(err, errLen, kBridgeParseError, "parse error: bad param name");
                        bp.key = static_cast<uint16_t>(k);
                        bp.num = 0;
                        bp.str = 0;
                        Ws(p);
                        if (p.i >= p.n || p.s[p.i] != ':') return ParseFail(err, errLen, kBridgeParseError, "parse error: expected ':'");
                        ++p.i;
                        Ws(p);
                        int r = ParseScalar(p, &bp);
                        if (r > 0) return ParseFail(err, errLen, kBridgeBadParams, "bad params: values must be strings, numbers or booleans");
                        if (r < 0) return ParseFail(err, errLen, kBridgeParseError, "parse error: bad param value");
                        ++rq->nParams;
                        Ws(p);
                        if (p.i < p.n && p.s[p.i] == ',') {
                            ++p.i;
                            continue;
                        }
                        if (p.i < p.n && p.s[p.i] == '}') {
                            ++p.i;
                            break;
                        }
                        return ParseFail(err, errLen, kBridgeParseError, "parse error: expected ',' or '}'");
                    }
                }
            } else {
                BridgeParam v = {};
                const size_t valueMark = p.pool;
                int r = ParseScalar(p, &v);
                if (r > 0) {
                    if (strcmp(key, "params") == 0) return ParseFail(err, errLen, kBridgeBadParams, "bad params: must be an object");
                    return ParseFail(err, errLen, kBridgeBadRequest, "bad request: nested value");
                }
                if (r < 0) return ParseFail(err, errLen, kBridgeParseError, "parse error: bad value");
                if (strcmp(key, "id") == 0) {
                    if (v.type == kParamNull) rq->hasId = false;
                    else if (v.type != kParamNum || v.num != floor(v.num) || fabs(v.num) > 9.0e15)
                        return ParseFail(err, errLen, kBridgeBadRequest, "bad request: id must be an integer");
                    else {
                        rq->id = static_cast<int64_t>(v.num);
                        rq->hasId = true;
                    }
                } else if (strcmp(key, "method") == 0) {
                    if (v.type != kParamStr) return ParseFail(err, errLen, kBridgeBadRequest, "bad request: method must be a string");
                    const char* m = rq->pool + v.str;
                    size_t ml = strlen(m);
                    if (ml == 0 || ml >= sizeof(rq->method)) return ParseFail(err, errLen, kBridgeBadRequest, "bad request: bad method name");
                    memcpy(rq->method, m, ml + 1);
                    haveMethod = true;
                } else if (strcmp(key, "params") == 0 && v.type != kParamNull) {
                    return ParseFail(err, errLen, kBridgeBadParams, "bad params: must be an object");
                }
                p.pool = valueMark;
            }
            Ws(p);
            if (p.i < p.n && p.s[p.i] == ',') {
                ++p.i;
                continue;
            }
            if (p.i < p.n && p.s[p.i] == '}') {
                ++p.i;
                break;
            }
            return ParseFail(err, errLen, kBridgeParseError, "parse error: expected ',' or '}'");
        }
    }
    Ws(p);
    if (p.i != p.n) return ParseFail(err, errLen, kBridgeParseError, "parse error: text after the object");
    if (!haveMethod) return ParseFail(err, errLen, kBridgeBadRequest, "bad request: no method");
    double t = rq->Num("timeoutMs", 5000);
    rq->timeoutMs = t < 0 ? 0 : t > 120000 ? 120000 : static_cast<uint32_t>(t);
    return 0;
}

// Decimal, or hex after 0x; never octal (a leading 0 is still decimal). *end == s when there is no number.
static unsigned long long ParseU64(const char* s, char** end)
{
    *end = const_cast<char*>(s);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        return isxdigit(static_cast<unsigned char>(s[2])) ? strtoull(s + 2, end, 16) : 0;
    return *s >= '0' && *s <= '9' ? strtoull(s, end, 10) : 0;
}

const BridgeParam* BridgeRequest::Find(const char* key) const
{
    for (int i = 0; i < nParams; ++i)
        if (strcmp(pool + p[i].key, key) == 0) return &p[i];
    return nullptr;
}

const char* BridgeRequest::Str(const char* key, const char* def) const
{
    const BridgeParam* v = Find(key);
    return v && v->type == kParamStr ? pool + v->str : def;
}

double BridgeRequest::Num(const char* key, double def) const
{
    const BridgeParam* v = Find(key);
    if (!v) return def;
    if (v->type == kParamNum || v->type == kParamBool) return v->num;
    if (v->type != kParamStr) return def;
    const char* s = pool + v->str;
    char* end = nullptr;
    if (*s == '-' || (*s >= '0' && *s <= '9')) {
        const bool neg = *s == '-';
        const char* digits = neg ? s + 1 : s;
        unsigned long long u = ParseU64(digits, &end);  // 0x1C, 28
        if (end != digits && *end == 0) return neg ? -static_cast<double>(u) : static_cast<double>(u);
        double d = strtod(s, &end);
        if (end && *end == 0 && isfinite(d)) return d;
    }
    return def;
}

bool BridgeRequest::Bool(const char* key, bool def) const
{
    const BridgeParam* v = Find(key);
    if (!v) return def;
    if (v->type == kParamNum || v->type == kParamBool) return v->num != 0;
    if (v->type != kParamStr) return def;
    const char* s = pool + v->str;
    if (!_stricmp(s, "1") || !_stricmp(s, "true") || !_stricmp(s, "yes")) return true;
    if (!_stricmp(s, "0") || !_stricmp(s, "false") || !_stricmp(s, "no")) return false;
    return def;
}

void Bridge_FormatParams(const BridgeRequest* rq, char* out, size_t n)
{
    size_t len = 0;
    out[0] = 0;
    for (int i = 0; i < rq->nParams && len + 1 < n; ++i) {
        const BridgeParam& v = rq->p[i];
        int w;
        if (v.type == kParamStr) w = snprintf(out + len, n - len, "%s%s=%.60s", i ? " " : "", rq->pool + v.key, rq->pool + v.str);
        else if (v.type == kParamNull) w = snprintf(out + len, n - len, "%s%s=null", i ? " " : "", rq->pool + v.key);
        else w = snprintf(out + len, n - len, "%s%s=%g", i ? " " : "", rq->pool + v.key, v.num);
        if (w < 0) break;
        len += static_cast<size_t>(w);
        if (len >= n) {
            out[n - 1] = 0;
            break;
        }
    }
}

int BridgeCall::Fail(int code, const char* fmt, ...)
{
    errCode = code;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errMsg, sizeof(errMsg), fmt, ap);
    va_end(ap);
    return kBridgeFailed;
}

// ---------------------------------------------------------------------------------------------
// Log ring: the last 1024 DRCoop.log lines, readable while the main thread is stuck.

namespace {
struct LogEntry {
    uint32_t seq;
    char     time[13];
    char     text[240];
};
}  // namespace
static LogEntry      g_ring[1024];
static uint32_t      g_ringNext;  // sequence number of the next line (the first line is 0)
static SRWLOCK       g_ringLock = SRWLOCK_INIT;
static volatile LONG g_ringOn;

void Bridge_LogEnable(bool on) { InterlockedExchange(&g_ringOn, on ? 1 : 0); }

void Bridge_LogLine(const char* line)
{
    if (!g_ringOn || !line) return;
    char t[13];
    LocalTimeText(t);
    AcquireSRWLockExclusive(&g_ringLock);
    LogEntry& e = g_ring[g_ringNext % 1024];
    e.seq = g_ringNext++;
    memcpy(e.time, t, sizeof(t));
    size_t n = strlen(line);
    if (n >= sizeof(e.text)) n = sizeof(e.text) - 1;
    memcpy(e.text, line, n);
    e.text[n] = 0;
    ReleaseSRWLockExclusive(&g_ringLock);
}

uint32_t Bridge_LogNext()
{
    AcquireSRWLockShared(&g_ringLock);
    uint32_t n = g_ringNext;
    ReleaseSRWLockShared(&g_ringLock);
    return n;
}

// Writes lines from `since` on as an array [{seq, time, text}]; *next = the cursor for the next call. Returns the
// number written. Writes whole lines only and stops early (without cutting the reply) at a line that would not leave
// 64 bytes for the caller's own fields after the array; *next is then that line.
int Bridge_LogWrite(BridgeJson* out, const char* key, uint32_t since, int max, uint32_t* next)
{
    AcquireSRWLockShared(&g_ringLock);
    const uint32_t end = g_ringNext;
    const uint32_t oldest = end > 1024 ? end - 1024 : 0;
    uint32_t s = since < oldest ? oldest : since > end ? end : since;
    int n = 0;
    out->Arr(key);
    for (; s < end && n < max && !out->truncated; ++s, ++n) {
        const LogEntry& e = g_ring[s % 1024];
        size_t need = 64 + 64;  // the line's fields and a comma, then the caller's room
        for (const char* t = e.text; *t; ++t) need += EscLen(static_cast<unsigned char>(*t));
        if (!out->Room(need)) break;
        out->Obj();
        out->Uint("seq", e.seq);
        out->Str("time", e.time);
        out->Str("text", e.text);
        out->End();
    }
    out->End();
    ReleaseSRWLockShared(&g_ringLock);
    *next = s;
    return n;
}

// Finds the first line from `since` on that contains `text`. True with its fields, and *next after it.
static bool LogFind(const char* text, uint32_t since, uint32_t* next, LogEntry* found)
{
    AcquireSRWLockShared(&g_ringLock);
    const uint32_t end = g_ringNext;
    const uint32_t oldest = end > 1024 ? end - 1024 : 0;
    uint32_t s = since < oldest ? oldest : since > end ? end : since;
    bool hit = false;
    for (; s < end; ++s)
        if (strstr(g_ring[s % 1024].text, text)) {
            *found = g_ring[s % 1024];
            hit = true;
            ++s;
            break;
        }
    ReleaseSRWLockShared(&g_ringLock);
    *next = s;
    return hit;
}

// ---------------------------------------------------------------------------------------------
// Peek: address specs and guarded reads

bool Bridge_Readable(const void* p, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                           PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & readable)) return false;
    return static_cast<const uint8_t*>(p) + n <= static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

// Inside the bridge's own __try blocks, per thread (see Bridge_Guarded).
static thread_local int t_guarded;

bool Bridge_Guarded() { return t_guarded != 0; }

static BridgeConfig g_cfg;

static bool SafeRead(uintptr_t a, void* dst, size_t n)
{
    bool ok = true;
    ++t_guarded;
    __try {
        memcpy(dst, reinterpret_cast<const void*>(a), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    --t_guarded;
    return ok;
}

static bool SafeRoot(const char* name, uint64_t arg, uintptr_t* out)
{
    if (!g_cfg.root) return false;
    bool ok = false;
    ++t_guarded;
    __try {
        ok = g_cfg.root(name, arg, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    --t_guarded;
    return ok;
}

// Refused: our own image (DRCoop.dll's g_settings holds the session password) and the game's refuse ranges (its
// network session object keeps a copy of the password). A fault while asking refuses too.
static bool Refused(uintptr_t a, size_t n)
{
    const uintptr_t base = reinterpret_cast<uintptr_t>(&__ImageBase);
    const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew);
    const uintptr_t end = base + nt->OptionalHeader.SizeOfImage;
    if (a < end && a + n > base) return true;
    if (!g_cfg.refuse) return false;
    bool refused = true;
    ++t_guarded;
    __try {
        refused = g_cfg.refuse(a, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        refused = true;
    }
    --t_guarded;
    return refused;
}

static bool ParseUnsigned(const char*& s, uint64_t* v)
{
    char* end;
    *v = ParseU64(s, &end);
    if (end == s) return false;
    s = end;
    return true;
}

// expr := term { ('+'|'-') number };  term := '[' expr ']' | number | root | 's:' number
static int ParseExpr(const char*& s, int& derefs, uintptr_t* out, char* err, size_t errLen)
{
    uintptr_t v = 0;
    if (*s == '[') {
        ++s;
        if (++derefs > 8) return ParseFail(err, errLen, kBridgeBadParams, "addr: more than 8 derefs");
        uintptr_t inner;
        int rc = ParseExpr(s, derefs, &inner, err, errLen);
        if (rc) return rc;
        if (*s != ']') return ParseFail(err, errLen, kBridgeBadParams, "addr: expected ']'");
        ++s;
        if (!Bridge_Readable(reinterpret_cast<void*>(inner), 8) || Refused(inner, 8) || !SafeRead(inner, &v, 8)) {
            snprintf(err, errLen, "addr: cannot read the pointer at 0x%llx", static_cast<unsigned long long>(inner));
            return kBridgeAddrRefused;
        }
    } else if (*s >= '0' && *s <= '9') {
        uint64_t u;
        if (!ParseUnsigned(s, &u)) return ParseFail(err, errLen, kBridgeBadParams, "addr: bad number");
        v = static_cast<uintptr_t>(u);
    } else {
        char name[16];
        size_t k = 0;
        while ((isalnum(static_cast<unsigned char>(*s)) || *s == '_') && k + 1 < sizeof(name)) name[k++] = *s++;
        name[k] = 0;
        if (k == 0) return ParseFail(err, errLen, kBridgeBadParams, "addr: expected a root, number or '['");
        uint64_t arg = 0;
        if (*s == ':') {  // s:0x14xxxxxxx, a static address relocated by the game
            ++s;
            if (!ParseUnsigned(s, &arg)) return ParseFail(err, errLen, kBridgeBadParams, "addr: bad number after ':'");
        }
        if (!SafeRoot(name, arg, &v)) {
            snprintf(err, errLen, "addr: unknown root '%s'", name);
            return kBridgeBadParams;
        }
        if (!v) {
            snprintf(err, errLen, "addr: root '%s' is null now", name);
            return kBridgeUnavailable;
        }
    }
    while (*s == '+' || *s == '-') {
        const bool minus = *s++ == '-';
        uint64_t o;
        if (!ParseUnsigned(s, &o)) return ParseFail(err, errLen, kBridgeBadParams, "addr: bad offset");
        v = minus ? v - static_cast<uintptr_t>(o) : v + static_cast<uintptr_t>(o);
    }
    *out = v;
    return 0;
}

int Bridge_Resolve(const char* spec, uintptr_t* addr, char* err, size_t errLen)
{
    char t[256];
    size_t k = 0;
    const char* in = spec;
    for (; *in && k + 1 < sizeof(t); ++in)
        if (*in != ' ') t[k++] = *in;
    t[k] = 0;
    if (*in) return ParseFail(err, errLen, kBridgeBadParams, "addr: spec too long (255 characters without spaces)");
    const char* s = t;
    int derefs = 0;
    int rc = ParseExpr(s, derefs, addr, err, errLen);
    if (rc) return rc;
    if (*s) return ParseFail(err, errLen, kBridgeBadParams, "addr: text after the address");
    return 0;
}

int Bridge_Read(uintptr_t addr, void* dst, size_t n, char* err, size_t errLen)
{
    if (Refused(addr, n)) {
        snprintf(err, errLen, "address 0x%llx refused (the mod's own image or session)", static_cast<unsigned long long>(addr));
        return kBridgeAddrRefused;
    }
    if (!Bridge_Readable(reinterpret_cast<void*>(addr), n) || !SafeRead(addr, dst, n)) {
        snprintf(err, errLen, "address 0x%llx (%zu bytes) is not readable", static_cast<unsigned long long>(addr), n);
        return kBridgeAddrRefused;
    }
    return 0;
}

static int PeekInto(const BridgeRequest* rq, BridgeJson* out, char* err, size_t errLen)
{
    const char* spec = rq->Str("addr", nullptr);
    if (!spec) return ParseFail(err, errLen, kBridgeBadParams, "bad params: addr (string) is needed");
    double len = rq->Num("len", 16);
    if (!(len >= 1 && len <= kBridgeMaxPeek)) return ParseFail(err, errLen, kBridgeBadParams, "bad params: len is 1..4096");
    const size_t n = static_cast<size_t>(len);
    uintptr_t a;
    int rc = Bridge_Resolve(spec, &a, err, errLen);
    if (rc) return rc;
    uint8_t data[kBridgeMaxPeek];
    rc = Bridge_Read(a, data, n, err, errLen);
    if (rc) return rc;
    out->Hex("addr", a);
    out->Uint("len", n);
    out->Bytes("hex", data, n);
    return 0;
}

// ---------------------------------------------------------------------------------------------
// State shared by the threads

enum : LONG { kFree, kQueued, kRunning, kDone };
namespace {
struct Box {
    volatile LONG state;
    volatile LONG cancel;    // the pipe thread gave up on a running continuation
    BridgeRequest rq;
    int           builtin;   // 0 the game's dispatcher, else a main-thread built-in
    uint32_t      queuedMs, startMs, calls;
    uint8_t       scratch[kBridgeScratch];
    char          reply[kBridgeMaxReply + 512];
    size_t        replyLen;
};
}  // namespace
static Box              g_box;
static HANDLE           g_doneEv, g_stopEv, g_thread, g_pipe = INVALID_HANDLE_VALUE;
static volatile LONG    g_on;
static bool             g_stopLate;  // the last Stop timed out: later ones only poll the thread (no 2 s stall each)
static SRWLOCK          g_pumpLock = SRWLOCK_INIT;  // held by Pump while it runs a request, and by Start/Stop
static volatile LONG    g_noteMs, g_haveFrame, g_modDead, g_faults;
static volatile LONG64  g_noteFrame;
static wchar_t          g_pipeName[96];
static char             g_pipeReply[kBridgeMaxReply + 512];
static BridgeRequest    g_pipeRq;

bool Bridge_Running() { return g_on != 0; }

void Bridge_NoteFrame(uint64_t frame, bool modDisabled)
{
    InterlockedExchange64(&g_noteFrame, static_cast<LONG64>(frame));
    InterlockedExchange(&g_noteMs, static_cast<LONG>(Bridge_NowMs()));
    InterlockedExchange(&g_modDead, modDisabled ? 1 : 0);
    InterlockedExchange(&g_haveFrame, 1);
}

static int MainLoopAgeMs()
{
    if (!g_haveFrame) return -1;
    return static_cast<int>(Bridge_NowMs() - static_cast<uint32_t>(g_noteMs));
}

// Reply envelopes. The result goes between a prefix and a suffix, so a cut result still ends in valid JSON.
namespace {
struct Reply {
    char*      buf;
    size_t     prefix;
    BridgeJson out;
};
}  // namespace

static void ReplyBegin(Reply& r, char* buf, size_t cap, const BridgeRequest* rq)
{
    r.buf = buf;
    int n = rq->hasId ? snprintf(buf, cap, "{\"id\":%lld,\"ok\":true,\"result\":", static_cast<long long>(rq->id))
                      : snprintf(buf, cap, "{\"id\":null,\"ok\":true,\"result\":");
    r.prefix = static_cast<size_t>(n);
    r.out.Init(buf + r.prefix, cap - r.prefix - 256);
    r.out.Obj();
}

static size_t Suffix(char* at, bool truncated)
{
    char t[13];
    LocalTimeText(t);
    int n = snprintf(at, 240, "%s,\"frame\":%llu,\"ms\":%u,\"time\":\"%s\"}\n", truncated ? ",\"truncated\":true" : "",
                     static_cast<unsigned long long>(g_noteFrame), Bridge_NowMs(), t);
    return static_cast<size_t>(n);
}

static size_t ReplyEnd(Reply& r)
{
    r.out.End();
    size_t n = r.prefix + r.out.Finish();
    return n + Suffix(r.buf + n, r.out.truncated);
}

static size_t ErrorReply(char* buf, size_t cap, const BridgeRequest* rq, int code, const char* msg)
{
    BridgeJson j;
    j.Init(buf, cap - 256);
    j.Obj();
    if (rq && rq->hasId) j.Int("id", rq->id);
    else j.Null("id");
    j.Bool("ok", false);
    j.Obj("error");
    j.Int("code", code);
    j.Str("message", msg);
    j.End();
    size_t n = j.Finish() - 1;  // without the outer '}': the suffix closes it
    return n + Suffix(buf + n, false);
}

// ---------------------------------------------------------------------------------------------
// Built-in methods

static const BridgeMethod kBuiltin[] = {
    {"ping", 0, "pipe: alive check; main loop age, faults"},
    {"version", 0, "pipe: mod, protocol, game build, DLL timestamp"},
    {"methods", 0, "pipe: this list"},
    {"log", 0, "pipe: {since, max<=512} DRCoop.log lines after a cursor"},
    {"log.wait", kBridgeLong, "pipe: {text, since, timeoutMs} wait for a log line containing text"},
    {"peek", 0, "main (pipe if now): {addr, len<=4096, now} hex bytes"},
    {"sample", kBridgeLong, "main: {a1..a4, n1..n4<=16, frames<=600} the same bytes every frame"},
};
enum { kPing, kVersion, kMethods, kLog, kLogWait, kPeek, kSample, kBuiltinCount };

static int FindBuiltin(const char* m)
{
    for (int i = 0; i < kBuiltinCount; ++i)
        if (strcmp(kBuiltin[i].name, m) == 0) return i;
    return -1;
}

static void GuardedInfo(BridgeJson* out, bool version)
{
    if (!g_cfg.info) return;
    ++t_guarded;
    __try {
        g_cfg.info(out, version);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    --t_guarded;
}

// sample: scratch = header, then per frame: u32 frame, u8 mask of the specs read, then their bytes.
namespace {
struct SampleHdr {
    int count, frames, stride, specs;
    int size[4];
};
}  // namespace

static int Sample(BridgeCall* c)
{
    SampleHdr* h = reinterpret_cast<SampleHdr*>(c->scratch);
    const char* spec[4];
    if (c->calls == 0) {
        int total = 0;
        for (int i = 0; i < 4; ++i) {
            char key[4] = {'a', static_cast<char>('1' + i), 0, 0};
            spec[i] = c->rq->Str(key, nullptr);
            if (!spec[i]) break;
            key[0] = 'n';
            double n = c->rq->Num(key, 4);
            if (!(n >= 1 && n <= 16)) return c->Fail(kBridgeBadParams, "bad params: %s is 1..16", key);
            h->size[h->specs++] = static_cast<int>(n);
            total += static_cast<int>(n);
        }
        if (h->specs == 0) return c->Fail(kBridgeBadParams, "bad params: a1 (an addr spec) is needed");
        h->stride = 5 + total;
        double frames = c->rq->Num("frames", 60);
        if (!(frames >= 1 && frames <= 600)) return c->Fail(kBridgeBadParams, "bad params: frames is 1..600");
        const int fit = static_cast<int>((kBridgeScratch - sizeof(SampleHdr)) / static_cast<size_t>(h->stride));
        h->frames = static_cast<int>(frames) < fit ? static_cast<int>(frames) : fit;
        for (int i = 0; i < h->specs; ++i) {  // check the specs once, so a typo fails at once
            char key[4] = {'a', static_cast<char>('1' + i), 0, 0};
            uintptr_t a;
            char err[160];
            int rc = Bridge_Resolve(c->rq->Str(key, ""), &a, err, sizeof(err));
            if (rc == kBridgeBadParams) return c->Fail(rc, "%s: %s", key, err);
        }
    }
    for (int i = 0; i < h->specs; ++i) {
        char key[4] = {'a', static_cast<char>('1' + i), 0, 0};
        spec[i] = c->rq->Str(key, "");
    }
    if (h->count < h->frames) {
        uint8_t* row = c->scratch + sizeof(SampleHdr) + static_cast<size_t>(h->count) * static_cast<size_t>(h->stride);
        uint32_t f = static_cast<uint32_t>(g_noteFrame);
        memcpy(row, &f, 4);
        row[4] = 0;
        uint8_t* at = row + 5;
        for (int i = 0; i < h->specs; ++i) {
            uintptr_t a;
            char err[160];
            if (Bridge_Resolve(spec[i], &a, err, sizeof(err)) == 0 &&
                Bridge_Read(a, at, static_cast<size_t>(h->size[i]), err, sizeof(err)) == 0)
                row[4] |= static_cast<uint8_t>(1 << i);
            at += h->size[i];
        }
        ++h->count;
    }
    const bool timedOut = Bridge_NowMs() - c->deadlineMs < 0x80000000u;  // now >= deadline
    if (h->count < h->frames && !timedOut && !c->cancelled) return kBridgePending;
    BridgeJson* out = c->out;
    out->Int("count", h->count);
    out->Bool("timedOut", h->count < h->frames);
    out->Arr("frames");
    for (int k = 0; k < h->count; ++k) {
        uint32_t f;
        memcpy(&f, c->scratch + sizeof(SampleHdr) + static_cast<size_t>(k) * static_cast<size_t>(h->stride), 4);
        out->Uint(nullptr, f);
    }
    out->End();
    out->Arr("series");
    size_t col = 5;
    for (int i = 0; i < h->specs; ++i) {
        out->Obj();
        out->Str("addr", spec[i]);
        out->Int("len", h->size[i]);
        out->Arr("values");
        for (int k = 0; k < h->count; ++k) {
            const uint8_t* row = c->scratch + sizeof(SampleHdr) + static_cast<size_t>(k) * static_cast<size_t>(h->stride);
            if (row[4] & (1 << i)) out->Bytes(nullptr, row + col, static_cast<size_t>(h->size[i]));
            else out->Null(nullptr);
        }
        out->End();
        out->End();
        col += static_cast<size_t>(h->size[i]);
    }
    out->End();
    return kBridgeDone;
}

static int BuiltinMain(BridgeCall* c)
{
    if (strcmp(c->rq->method, "sample") == 0) return Sample(c);
    int rc = PeekInto(c->rq, c->out, c->errMsg, sizeof(c->errMsg));
    if (rc) {
        c->errCode = rc;
        return kBridgeFailed;
    }
    return kBridgeDone;
}

static int FaultFilter(EXCEPTION_POINTERS* ep, DWORD* code, void** addr)
{
    *code = ep->ExceptionRecord->ExceptionCode;
    *addr = ep->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

static int GuardedDispatch(BridgeDispatchFn fn, BridgeCall* c, DWORD* code, void** addr)
{
    int rc;
    ++t_guarded;
    __try {
        rc = fn(c);
    } __except (FaultFilter(GetExceptionInformation(), code, addr)) {
        rc = -1;
    }
    --t_guarded;
    return rc;
}

// ---------------------------------------------------------------------------------------------
// Main thread: the mailbox

static void FinishBox(size_t n)
{
    g_box.replyLen = n;
    InterlockedExchange(&g_box.state, kDone);
    SetEvent(g_doneEv);
}

static void RunBox(void* frame)
{
    BridgeCall c = {};
    c.rq = &g_box.rq;
    c.calls = g_box.calls;
    c.startMs = g_box.startMs;
    c.deadlineMs = g_box.queuedMs + g_box.rq.timeoutMs;
    c.cancelled = g_box.cancel != 0;
    c.scratch = g_box.scratch;
    c.frame = frame;
    Reply r;
    ReplyBegin(r, g_box.reply, sizeof(g_box.reply), &g_box.rq);
    c.out = &r.out;
    DWORD code = 0;
    void* addr = nullptr;
    int rc = GuardedDispatch(g_box.builtin ? &BuiltinMain : g_cfg.dispatch, &c, &code, &addr);
    if (rc == -1) {
        InterlockedIncrement(&g_faults);
        char msg[160];
        snprintf(msg, sizeof(msg), "handler fault 0x%08lx at %p in %s", code, addr, g_box.rq.method);
        if (g_cfg.log) g_cfg.log("bridge: %s", msg);
        FinishBox(ErrorReply(g_box.reply, sizeof(g_box.reply), &g_box.rq, kBridgeFault, msg));
    } else if (rc == kBridgeFailed) {
        FinishBox(ErrorReply(g_box.reply, sizeof(g_box.reply), &g_box.rq, c.errCode ? c.errCode : kBridgeFault, c.errMsg));
    } else if (rc == kBridgePending && c.cancelled) {
        char msg[120];
        snprintf(msg, sizeof(msg), "cancelled: still running after its timeout (%u ms)", g_box.rq.timeoutMs);
        FinishBox(ErrorReply(g_box.reply, sizeof(g_box.reply), &g_box.rq, kBridgeNoFrame, msg));
    } else if (rc == kBridgePending) {
        ++g_box.calls;
    } else {
        FinishBox(ReplyEnd(r));
    }
}

void Bridge_Pump(void* frame)
{
    if (!g_on || !TryAcquireSRWLockExclusive(&g_pumpLock)) return;
    if (g_on) {
        if (g_box.state == kQueued && InterlockedCompareExchange(&g_box.state, kRunning, kQueued) == kQueued) {
            const uint32_t now = Bridge_NowMs();
            if (now - g_box.queuedMs >= g_box.rq.timeoutMs) {  // expired before a frame ran it: never run it late
                char msg[120];
                snprintf(msg, sizeof(msg), "no game frame ran it within %u ms", g_box.rq.timeoutMs);
                FinishBox(ErrorReply(g_box.reply, sizeof(g_box.reply), &g_box.rq, kBridgeNoFrame, msg));
            } else {
                g_box.calls = 0;
                g_box.startMs = now;
                memset(g_box.scratch, 0, sizeof(g_box.scratch));
                RunBox(frame);
            }
        } else if (g_box.state == kRunning) {
            RunBox(frame);
        }
    }
    ReleaseSRWLockExclusive(&g_pumpLock);
}

// ---------------------------------------------------------------------------------------------
// Pipe thread

static HANDLE g_ioEv;

// Overlapped write of the whole buffer. honorStop = false still writes while stopping (the -32015 answer).
static bool WriteAll(const char* data, size_t n, bool honorStop)
{
    while (n > 0) {
        OVERLAPPED ov = {};
        ov.hEvent = g_ioEv;
        ResetEvent(g_ioEv);
        DWORD chunk = n > 65536 ? 65536 : static_cast<DWORD>(n), done = 0;
        if (!WriteFile(g_pipe, data, chunk, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
        HANDLE ev[2] = {g_ioEv, g_stopEv};
        DWORD w = WaitForMultipleObjects(honorStop ? 2 : 1, ev, FALSE, honorStop ? 10000 : 300);
        if (w != WAIT_OBJECT_0) {
            CancelIoEx(g_pipe, &ov);
            GetOverlappedResult(g_pipe, &ov, &done, TRUE);
            return false;
        }
        if (!GetOverlappedResult(g_pipe, &ov, &done, FALSE) || done == 0) return false;
        data += done;
        n -= done;
    }
    return true;
}

static bool SendError(const BridgeRequest* rq, int code, const char* msg, bool honorStop = true)
{
    size_t n = ErrorReply(g_pipeReply, sizeof(g_pipeReply), rq, code, msg);
    return WriteAll(g_pipeReply, n, honorStop);
}

static bool Stopping() { return WaitForSingleObject(g_stopEv, 0) == WAIT_OBJECT_0; }

// True once the client has closed its end (no read is pending while a request is handled, so nothing else sees it).
static bool ClientGone()
{
    DWORD avail = 0;
    return !PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr);
}
constexpr uint32_t kGoneCheckMs = 200;  // how often the long waits look for a client that left

static void PipeBuiltin(int which, const BridgeRequest* rq)
{
    Reply r;
    ReplyBegin(r, g_pipeReply, sizeof(g_pipeReply), rq);
    BridgeJson* out = &r.out;
    switch (which) {
    case kPing:
        out->Bool("pong", true);
        out->Uint("pid", GetCurrentProcessId());
        out->Int("bridge", 1);
        out->Bool("write", g_cfg.write);
        out->Uint("frame", static_cast<uint64_t>(g_noteFrame));
        out->Int("mainLoopAgeMs", MainLoopAgeMs());
        out->Bool("modDisabled", g_modDead != 0);
        out->Int("handlerFaults", g_faults);
        GuardedInfo(out, false);
        break;
    case kVersion: {
        const uintptr_t base = reinterpret_cast<uintptr_t>(&__ImageBase);
        const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew);
        out->Hex("moduleTimestamp", nt->FileHeader.TimeDateStamp);
        char path[MAX_PATH] = "";
        GetModuleFileNameA(reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
        out->Str("module", path);
        GuardedInfo(out, true);
        break;
    }
    case kMethods:
        out->Arr("methods");
        for (int i = 0; i < kBuiltinCount; ++i) {
            out->Obj();
            out->Str("name", kBuiltin[i].name);
            out->Str("access", "ro");
            out->Str("thread", i <= kLogWait ? "pipe" : "main");
            out->Str("help", kBuiltin[i].help);
            out->End();
        }
        for (int i = 0; i < g_cfg.methodCount; ++i) {
            out->Obj();
            out->Str("name", g_cfg.methods[i].name);
            out->Str("access", g_cfg.methods[i].flags & kBridgeWrite ? "rw" : "ro");
            out->Str("thread", "main");
            out->Str("help", g_cfg.methods[i].help);
            out->End();
        }
        out->End();
        out->Bool("write", g_cfg.write);
        break;
    case kLog: {
        double since = rq->Num("since", 0), max = rq->Num("max", 200);
        if (!(since >= 0)) since = 0;
        if (!(max >= 1)) max = 1;
        if (max > 512) max = 512;
        uint32_t next = 0;
        out->Int("count", Bridge_LogWrite(out, "lines", static_cast<uint32_t>(since), static_cast<int>(max), &next));
        out->Uint("next", next);
        break;
    }
    case kLogWait: {
        const char* text = rq->Str("text", nullptr);
        if (!text || !*text) {
            SendError(rq, kBridgeBadParams, "bad params: text (string) is needed");
            return;
        }
        double sinceD = rq->Num("since", -1);
        uint32_t since = sinceD >= 0 ? static_cast<uint32_t>(sinceD) : Bridge_LogNext();
        const uint32_t start = Bridge_NowMs();
        uint32_t goneCheck = start;
        LogEntry e;
        uint32_t next = since;
        bool found = false;
        for (;;) {
            if (LogFind(text, since, &next, &e)) {
                found = true;
                break;
            }
            since = next;
            const uint32_t now = Bridge_NowMs();
            if (now - start >= rq->timeoutMs) break;
            if (now - goneCheck >= kGoneCheckMs) {
                goneCheck = now;
                if (ClientGone()) return;  // (ServeClient's next read fails and frees the pipe)
            }
            if (WaitForSingleObject(g_stopEv, 20) == WAIT_OBJECT_0) {
                SendError(rq, kBridgeShuttingDown, "the bridge is stopping", false);
                return;
            }
        }
        out->Bool("found", found);
        out->Bool("timedOut", !found);
        out->Uint("waitedMs", Bridge_NowMs() - start);
        if (found) {
            out->Uint("seq", e.seq);
            out->Str("time", e.time);
            out->Str("text", e.text);
        }
        out->Uint("next", next);
        break;
    }
    case kPeek: {
        char err[200];
        int rc = PeekInto(rq, out, err, sizeof(err));
        if (rc) {
            SendError(rq, rc, err);
            return;
        }
        out->Bool("now", true);
        break;
    }
    }
    size_t n = ReplyEnd(r);
    WriteAll(g_pipeReply, n, true);
}

// Queues a request for the main thread and answers when it is done, the time is up, or the bridge stops.
static void Queue(const BridgeRequest* rq, int builtin)
{
    LONG st = g_box.state;
    if (st == kDone) InterlockedCompareExchange(&g_box.state, kFree, kDone);  // a late answer nobody waits for
    if (st == kRunning && g_modDead && TryAcquireSRWLockExclusive(&g_pumpLock)) {
        // The mod disabled itself during a continuation: Pump never runs again, so nothing else frees the box
        // (the request below then answers "mod disabled: yes", not busy).
        InterlockedCompareExchange(&g_box.state, kFree, kRunning);
        ReleaseSRWLockExclusive(&g_pumpLock);
    }
    if (g_box.state != kFree) {
        SendError(rq, kBridgeBusy, "busy: an earlier request is still running on the main thread");
        return;
    }
    memcpy(&g_box.rq, rq, sizeof(*rq));
    g_box.builtin = builtin;
    g_box.queuedMs = Bridge_NowMs();
    InterlockedExchange(&g_box.cancel, 0);
    InterlockedExchange(&g_box.state, kQueued);
    const uint32_t start = g_box.queuedMs, total = rq->timeoutMs + g_cfg.slackMs;
    HANDLE ev[2] = {g_stopEv, g_doneEv};
    for (int phase = 0; phase < 2; ++phase) {
        const uint32_t limit = phase == 0 ? total : total + 1000;  // phase 1: a cancelled continuation finishing
        for (;;) {
            if (g_box.state == kDone) {
                WriteAll(g_box.reply, g_box.replyLen, true);
                InterlockedExchange(&g_box.state, kFree);
                return;
            }
            const uint32_t waited = Bridge_NowMs() - start;
            if (waited >= limit) break;
            const uint32_t slice = limit - waited < kGoneCheckMs ? limit - waited : kGoneCheckMs;
            const DWORD w = WaitForMultipleObjects(2, ev, FALSE, slice);
            if (w == WAIT_OBJECT_0) {
                InterlockedCompareExchange(&g_box.state, kFree, kQueued);
                InterlockedExchange(&g_box.cancel, 1);
                SendError(rq, kBridgeShuttingDown, "the bridge is stopping", false);
                return;
            }
            if (w == WAIT_TIMEOUT && ClientGone()) {  // nobody to answer: drop it (a running one ends as cancelled)
                InterlockedCompareExchange(&g_box.state, kFree, kQueued);
                InterlockedExchange(&g_box.cancel, 1);
                return;
            }
        }
        if (phase == 0) {
            if (InterlockedCompareExchange(&g_box.state, kFree, kQueued) == kQueued) {  // never runs now
                const int age = MainLoopAgeMs();
                char msg[200];
                snprintf(msg, sizeof(msg), "no game frame ran it within %u ms (main loop age %d ms, mod disabled: %s)",
                         total, age, g_modDead ? "yes" : "no");
                SendError(rq, kBridgeNoFrame, msg);
                return;
            }
            InterlockedExchange(&g_box.cancel, 1);  // running: the main thread finishes it as cancelled
        }
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "still running after %u ms; its answer will be dropped", total + 1000);
    SendError(rq, kBridgeNoFrame, msg);
}

static void HandleLine(const char* line, size_t n)
{
    char err[200];
    BridgeRequest* rq = &g_pipeRq;
    int rc = Bridge_Parse(line, n, rq, err, sizeof(err));
    if (rc) {
        SendError(rq, rc, err);
        return;
    }
    int builtin = FindBuiltin(rq->method);
    uint8_t flags = builtin >= 0 ? kBuiltin[builtin].flags : 0;
    if (builtin < 0) {
        int k = 0;
        while (k < g_cfg.methodCount && strcmp(g_cfg.methods[k].name, rq->method) != 0) ++k;
        if (k == g_cfg.methodCount) {
            snprintf(err, sizeof(err), "unknown method '%s'", rq->method);
            SendError(rq, kBridgeNoMethod, err);
            return;
        }
        flags = g_cfg.methods[k].flags;
    }
    if ((flags & kBridgeWrite) && !g_cfg.write) {
        SendError(rq, kBridgeWriteOff, "write disabled: set [Test] Bridge=2 for drive commands");
        return;
    }
    const uint32_t cap = flags & kBridgeLong ? 120000u : 10000u;
    if (rq->timeoutMs > cap) rq->timeoutMs = cap;
    if (builtin >= 0 && (builtin <= kLogWait || (builtin == kPeek && rq->Bool("now", false)))) PipeBuiltin(builtin, rq);
    else Queue(rq, builtin >= 0 ? 1 : 0);
}

// Reads lines until the client leaves, a line is too long, or the bridge stops.
static void ServeClient()
{
    static char line[kBridgeMaxLine + 1], chunk[4096];
    size_t len = 0;
    for (;;) {
        OVERLAPPED ov = {};
        ov.hEvent = g_ioEv;
        ResetEvent(g_ioEv);
        DWORD got = 0;
        if (!ReadFile(g_pipe, chunk, sizeof(chunk), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return;
        HANDLE ev[2] = {g_stopEv, g_ioEv};
        if (WaitForMultipleObjects(2, ev, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
            CancelIoEx(g_pipe, &ov);
            GetOverlappedResult(g_pipe, &ov, &got, TRUE);
            return;
        }
        if (!GetOverlappedResult(g_pipe, &ov, &got, FALSE) && GetLastError() != ERROR_MORE_DATA) return;
        for (DWORD i = 0; i < got; ++i) {
            const char c = chunk[i];
            if (c == '\r') continue;
            if (c == '\n') {
                if (len) HandleLine(line, len);
                len = 0;
                if (Stopping()) return;
                continue;
            }
            if (len == kBridgeMaxLine) {  // too long: answer, let the client read it, then drop the connection
                SendError(nullptr, kBridgeBadRequest, "bad request: line longer than 4096 bytes");
                const uint32_t t0 = Bridge_NowMs();
                while (Bridge_NowMs() - t0 < 500 && !Stopping()) {
                    DWORD avail = 0;
                    if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) break;  // the client left
                    DWORD dummy;
                    if (avail) {
                        OVERLAPPED o2 = {};
                        o2.hEvent = g_ioEv;
                        ResetEvent(g_ioEv);
                        if (ReadFile(g_pipe, chunk, sizeof(chunk), nullptr, &o2) || GetLastError() == ERROR_IO_PENDING)
                            GetOverlappedResult(g_pipe, &o2, &dummy, TRUE);
                    } else {
                        Sleep(10);
                    }
                }
                return;
            }
            line[len++] = c;
        }
    }
}

static DWORD WINAPI PipeThread(LPVOID)
{
    DWORD mySession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mySession);
    while (!Stopping()) {
        OVERLAPPED ov = {};
        ov.hEvent = g_ioEv;
        ResetEvent(g_ioEv);
        DWORD n;
        bool connected = ConnectNamedPipe(g_pipe, &ov) != 0;
        DWORD err = GetLastError();
        if (!connected && err == ERROR_PIPE_CONNECTED) connected = true;
        else if (!connected && err == ERROR_IO_PENDING) {
            HANDLE ev[2] = {g_stopEv, g_ioEv};
            if (WaitForMultipleObjects(2, ev, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                CancelIoEx(g_pipe, &ov);
                GetOverlappedResult(g_pipe, &ov, &n, TRUE);
                break;
            }
            connected = GetOverlappedResult(g_pipe, &ov, &n, FALSE) != 0;
        }
        if (!connected) {
            if (g_cfg.log) g_cfg.log("bridge: connect failed (error %lu)", GetLastError());
            DisconnectNamedPipe(g_pipe);
            if (WaitForSingleObject(g_stopEv, 200) == WAIT_OBJECT_0) break;
            continue;
        }
        ULONG clientPid = 0, clientSession = ~0ul;
        GetNamedPipeClientProcessId(g_pipe, &clientPid);
        GetNamedPipeClientSessionId(g_pipe, &clientSession);
        if (clientSession != mySession) {
            if (g_cfg.log) g_cfg.log("bridge: refused pid %lu from session %lu", clientPid, clientSession);
        } else {
            if (g_cfg.log) g_cfg.log("bridge: client pid %lu connected", clientPid);
            ServeClient();
            if (g_cfg.log && !Stopping()) g_cfg.log("bridge: client pid %lu left", clientPid);
        }
        if (Stopping()) break;  // (closing the handle in Stop keeps the last answer readable; disconnecting drops it)
        DisconnectNamedPipe(g_pipe);
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Start / stop

// Current user only, network logons denied: D:P(D;;GA;;;NU)(A;;GA;;;<user SID>).
static PSECURITY_DESCRIPTOR MakeSecurity()
{
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return nullptr;
    union {
        TOKEN_USER user;
        BYTE       bytes[256];
    } info;
    DWORD got = 0;
    LPWSTR sid = nullptr;
    bool ok = GetTokenInformation(tok, TokenUser, &info, sizeof(info), &got) && ConvertSidToStringSidW(info.user.User.Sid, &sid);
    CloseHandle(tok);
    if (!ok) return nullptr;
    wchar_t sddl[256];
    swprintf_s(sddl, L"D:P(D;;GA;;;NU)(A;;GA;;;%ls)", sid);
    LocalFree(sid);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) return nullptr;
    return sd;
}

bool Bridge_Start(const BridgeConfig& cfg)
{
    if (g_on) return true;
    if (g_thread && !Bridge_Stop()) return false;  // the last pipe thread never exited: no second one
    AcquireSRWLockExclusive(&g_pumpLock);
    g_cfg = cfg;
    if (!g_cfg.slackMs) g_cfg.slackMs = 2000;
    if (cfg.pipeName) swprintf_s(g_pipeName, L"%ls", cfg.pipeName);
    else swprintf_s(g_pipeName, L"\\\\.\\pipe\\drcoop-bridge-%lu", GetCurrentProcessId());
    bool ok = false;
    PSECURITY_DESCRIPTOR sd = MakeSecurity();
    if (!sd) {
        if (g_cfg.log) g_cfg.log("bridge: could not build the pipe's security (error %lu)", GetLastError());
    } else {
        SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
        g_pipe = CreateNamedPipeW(g_pipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                                  65536, 0, &sa);
        DWORD err = GetLastError();
        LocalFree(sd);
        if (g_pipe == INVALID_HANDLE_VALUE) {
            if (g_cfg.log)
                g_cfg.log("bridge: cannot create %ls (error %lu%s)", g_pipeName, err,
                          err == ERROR_ACCESS_DENIED ? ": the name is taken" : "");
        } else {
            if (!g_stopEv) g_stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!g_doneEv) g_doneEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!g_ioEv) g_ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            ResetEvent(g_stopEv);
            ResetEvent(g_doneEv);
            g_box.state = kFree;
            g_box.cancel = 0;
            InterlockedExchange(&g_on, 1);
            Bridge_LogEnable(true);
            g_thread = g_stopEv && g_doneEv && g_ioEv ? CreateThread(nullptr, 0, PipeThread, nullptr, 0, nullptr) : nullptr;
            if (!g_thread) {
                InterlockedExchange(&g_on, 0);
                CloseHandle(g_pipe);
                g_pipe = INVALID_HANDLE_VALUE;
                if (g_cfg.log) g_cfg.log("bridge: no pipe thread");
            } else {
                ok = true;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_pumpLock);
    if (ok && g_cfg.log) g_cfg.log("bridge: listening on %ls (%s)", g_pipeName, g_cfg.write ? "read + drive" : "read-only");
    return ok;
}

bool Bridge_Stop()
{
    if (!g_on && !g_thread) return true;  // (a thread that did not exit last time is waited for again)
    AcquireSRWLockExclusive(&g_pumpLock);  // no request is running while we stop
    InterlockedExchange(&g_on, 0);
    InterlockedExchange(&g_box.cancel, 1);
    SetEvent(g_stopEv);
    CancelIoEx(g_pipe, nullptr);
    const bool exited = WaitForSingleObject(g_thread, g_stopLate ? 0 : 2000) == WAIT_OBJECT_0;
    const bool firstMiss = !exited && !g_stopLate;
    g_stopLate = !exited;
    if (exited) {
        CloseHandle(g_thread);
        g_thread = nullptr;
        CloseHandle(g_pipe);  // (not disconnected first: the client can still read the -32015 answer)
        g_pipe = INVALID_HANDLE_VALUE;
        InterlockedCompareExchange(&g_box.state, kFree, kQueued);
    }
    ReleaseSRWLockExclusive(&g_pumpLock);
    Bridge_LogEnable(false);
    if (g_cfg.log && (exited || firstMiss))  // (the timeout is logged once)
        g_cfg.log(exited ? "bridge: stopped" : "bridge: stopped, but the pipe thread did not exit in 2 s");
    return exited;
}

// Stop, then close the events too, so nothing of the bridge runs or stays open (live reload unloads the DLL). A queued
// or running request was answered -32015 by the pipe thread before it exited. False if the thread is still running.
bool Bridge_Shutdown()
{
    if (!Bridge_Stop()) return false;
    HANDLE* events[] = {&g_stopEv, &g_doneEv, &g_ioEv};
    for (HANDLE* ev : events) {
        if (*ev) CloseHandle(*ev);
        *ev = nullptr;
    }
    g_box.state = kFree;
    return true;
}