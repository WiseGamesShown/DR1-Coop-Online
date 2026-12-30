#include "transport.h"
#include "steamapi.h"

#include <ws2tcpip.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

namespace net {

// --- UDP ---------------------------------------------------------------------------------------

static PeerAddr FromSockaddr(const sockaddr_in& s)
{
    PeerAddr a;
    a.id = (static_cast<uint64_t>(s.sin_addr.s_addr) << 16) | s.sin_port;
    return a;
}

static sockaddr_in ToSockaddr(const PeerAddr& a)
{
    sockaddr_in s = {};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = static_cast<uint32_t>(a.id >> 16);
    s.sin_port = static_cast<uint16_t>(a.id & 0xFFFF);
    return s;
}

bool UdpTransport::Open(bool host, const char* listenAddress, uint16_t port, const char** why)
{
    Close();
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        *why = "WSAStartup failed";
        return false;
    }
    wsa_ = true;
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ == INVALID_SOCKET) {
        *why = "socket() failed";
        return false;
    }
    u_long nonBlocking = 1;
    ioctlsocket(sock_, FIONBIO, &nonBlocking);
    // (asked, not required: Windows may give less; Session logs what it got)
    const int want = kSocketBuffer;
    setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&want), sizeof(want));
    setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&want), sizeof(want));
    int got = 0, len = sizeof(got);
    rcvBuf_ = getsockopt(sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&got), &len) == 0 ? got : 0;
    len = sizeof(got);
    sndBuf_ = getsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&got), &len) == 0 ? got : 0;

    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (host && inet_pton(AF_INET, listenAddress, &local.sin_addr) != 1) {
        *why = "ListenAddress is not an IPv4 address";
        return false;
    }
    local.sin_port = host ? htons(port) : 0;
    if (bind(sock_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        *why = "bind() failed (is the port in use?)";
        return false;
    }
    return true;
}

bool UdpTransport::Resolve(const char* hostName, uint16_t port, PeerAddr* out)
{
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(hostName, nullptr, &hints, &res) != 0 || !res) return false;
    sockaddr_in s = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    s.sin_port = htons(port);
    *out = FromSockaddr(s);
    return true;
}

void UdpTransport::Close()
{
    if (sock_ != INVALID_SOCKET) closesocket(sock_);
    sock_ = INVALID_SOCKET;
    if (wsa_) WSACleanup();
    wsa_ = false;
}

bool UdpTransport::Send(const PeerAddr& to, const uint8_t* data, size_t len)
{
    if (sock_ == INVALID_SOCKET) return false;
    sockaddr_in s = ToSockaddr(to);
    return sendto(sock_, reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
                  reinterpret_cast<const sockaddr*>(&s), sizeof(s)) > 0;
}

int UdpTransport::Recv(uint8_t* buf, size_t cap, PeerAddr* from)
{
    if (sock_ == INVALID_SOCKET) return 0;
    sockaddr_in s = {};
    int sLen = sizeof(s);
    int n = recvfrom(sock_, reinterpret_cast<char*>(buf), static_cast<int>(cap), 0, reinterpret_cast<sockaddr*>(&s), &sLen);
    if (n <= 0) {
        // WSAEWOULDBLOCK: nothing waiting. WSAECONNRESET/WSAEMSGSIZE: skip that one.
        int err = WSAGetLastError();
        return (err == WSAECONNRESET || err == WSAEMSGSIZE) ? -1 : 0;
    }
    if (sLen != sizeof(s) || s.sin_family != AF_INET) return -1;
    *from = FromSockaddr(s);
    return n;
}

void UdpTransport::Describe(const PeerAddr& a, char* out, size_t cap) const
{
    sockaddr_in s = ToSockaddr(a);
    snprintf(out, cap, "%u.%u.%u.%u:%u", s.sin_addr.S_un.S_un_b.s_b1, s.sin_addr.S_un.S_un_b.s_b2,
             s.sin_addr.S_un.S_un_b.s_b3, s.sin_addr.S_un.S_un_b.s_b4, ntohs(s.sin_port));
}

// --- Steam P2P -----------------------------------------------------------------------------------
// Flat exports of the game's steam_api64.dll (2015; steamapi.h). Checked against its disassembly: a CSteamID
// goes in by value as a 64-bit integer, and the flat GetSteamID returns it in RAX.

namespace steam {

#ifdef DRCOOP_TESTS
static const Api* g_testApi;
void SetTestApi(const Api* api) { g_testApi = api; }
#endif

static const Api* Get()
{
#ifdef DRCOOP_TESTS
    if (g_testApi) return g_testApi;
#endif
    static Api api;
    static int state;  // 0 = not looked up, 1 = ok, -1 = missing
    if (state == 0) {
        state = -1;
        HMODULE m = GetModuleHandleW(L"steam_api64.dll");  // the game's copy; never load our own
        if (!m) return nullptr;
        auto proc = [m](const char* name) { return GetProcAddress(m, name); };
        api.networking = reinterpret_cast<SteamNetworkingFn>(proc("SteamNetworking"));
        api.user = reinterpret_cast<SteamUserFn>(proc("SteamUser"));
        api.getSteamId = reinterpret_cast<GetSteamIdFn>(proc("SteamAPI_ISteamUser_GetSteamID"));
        api.send = reinterpret_cast<SendP2PFn>(proc("SteamAPI_ISteamNetworking_SendP2PPacket"));
        api.available = reinterpret_cast<IsP2PAvailableFn>(proc("SteamAPI_ISteamNetworking_IsP2PPacketAvailable"));
        api.read = reinterpret_cast<ReadP2PFn>(proc("SteamAPI_ISteamNetworking_ReadP2PPacket"));
        api.accept = reinterpret_cast<AcceptFn>(proc("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser"));
        api.closeSession = reinterpret_cast<CloseSessionFn>(proc("SteamAPI_ISteamNetworking_CloseP2PSessionWithUser"));
        api.allowRelay = reinterpret_cast<AllowRelayFn>(proc("SteamAPI_ISteamNetworking_AllowP2PPacketRelay"));
        api.friends = reinterpret_cast<SteamFriendsFn>(proc("SteamFriends"));
        api.setRichPresence = reinterpret_cast<SetRichPresenceFn>(proc("SteamAPI_ISteamFriends_SetRichPresence"));
        api.getPersonaName = reinterpret_cast<GetPersonaNameFn>(proc("SteamAPI_ISteamFriends_GetPersonaName"));
        api.registerCallback = reinterpret_cast<RegisterCallbackFn>(proc("SteamAPI_RegisterCallback"));
        api.unregisterCallback = reinterpret_cast<UnregisterCallbackFn>(proc("SteamAPI_UnregisterCallback"));
        api.loggedOn = reinterpret_cast<LoggedOnFn>(proc("SteamAPI_ISteamUser_BLoggedOn"));
        api.sessionState = reinterpret_cast<SessionStateFn>(proc("SteamAPI_ISteamNetworking_GetP2PSessionState"));
        api.hasFriend = reinterpret_cast<HasFriendFn>(proc("SteamAPI_ISteamFriends_HasFriend"));
        if (api.networking && api.user && api.getSteamId && api.send && api.available && api.read && api.accept &&
            api.closeSession && api.allowRelay)
            state = 1;
    }
    return state == 1 ? &api : nullptr;
}
// Layout of the Steamworks SDK's CCallbackBase (same declaration order, same compiler, same vtable).
class CallbackBase {
public:
    virtual void Run(void* param) = 0;
    virtual void Run(void* param, bool ioFailure, uint64_t apiCall) = 0;
    virtual int GetCallbackSizeBytes() = 0;
    uint8_t flags = 0;
    int id = 0;
};

constexpr int kP2PSessionRequest = 1202;          // P2PSessionRequest_t { CSteamID remote }
constexpr int kRichPresenceJoinRequested = 337;   // GameRichPresenceJoinRequested_t { CSteamID; char connect[256] }

// A host with no SteamPeer: who asked for a session (admit.h). Steam's callback runs on whichever thread the game calls
// SteamAPI_RunCallbacks from, so the queue is behind a lock.
static SRWLOCK          g_admitLock = SRWLOCK_INIT;
static AdmitQueue       g_admit;
static volatile uint64_t g_joinHost;    // host of a join accepted while running

// "+drcoop_join <id>" -> id, else 0.
static uint64_t ParseJoin(const char* s)
{
    const char* p = s ? strstr(s, "+drcoop_join ") : nullptr;
    return p ? _strtoui64(p + 13, nullptr, 10) : 0;
}

class SessionRequestCallback : public CallbackBase {
public:
    void Run(void* param) override
    {
        const uint64_t remote = *static_cast<uint64_t*>(param);
        const Api* api = Get();
        AcquireSRWLockExclusive(&g_admitLock);
        g_admit.Ask(remote, [api](uint64_t u) {  // (no friends check: all count as friends, the newest ask is lost)
            void* friends = api && api->friends && api->hasFriend ? api->friends() : nullptr;
            return !friends || api->hasFriend(friends, u, kFriendFlagImmediate);
        });
        ReleaseSRWLockExclusive(&g_admitLock);
    }
    void Run(void* param, bool, uint64_t) override { Run(param); }
    int GetCallbackSizeBytes() override { return 8; }
};

class JoinRequestCallback : public CallbackBase {
public:
    void Run(void* param) override { g_joinHost = ParseJoin(static_cast<char*>(param) + 8); }
    void Run(void* param, bool, uint64_t) override { Run(param); }
    int GetCallbackSizeBytes() override { return 8 + 256; }
};

static void Register(CallbackBase* cb, int id)
{
    const Api* api = Get();
    if (!api || !api->registerCallback || cb->id) return;
    cb->id = id;
    api->registerCallback(cb, id);
}

// The only objects of ours Steam keeps pointers to (live reload unregisters them before the DLL goes).
static SessionRequestCallback g_sessionCb;
static JoinRequestCallback    g_joinCb;
}  // namespace steam

constexpr int kSteamChannel = 0;
constexpr int kSteamUnreliable = 0;  // k_EP2PSendUnreliable: the session does its own retries

uint64_t SteamTransport::LocalId()
{
    const steam::Api* api = steam::Get();
    void* user = api ? api->user() : nullptr;
    return user ? api->getSteamId(user) : 0;
}

bool SteamTransport::PersonaName(char* out, size_t cap)
{
    if (!out || !cap) return false;
    out[0] = 0;
    const steam::Api* api = steam::Get();
    void* friends = api && api->friends && api->getPersonaName ? api->friends() : nullptr;
    const char* name = friends ? api->getPersonaName(friends) : nullptr;
    if (!name) return false;
    strncpy_s(out, cap, name, _TRUNCATE);
    return out[0] != 0;
}

bool SteamTransport::Open(uint64_t peer, const char** why)
{
    Close();
    const steam::Api* api = steam::Get();
    if (!api) {
        *why = "the game's steam_api64.dll is missing or too old for Steam P2P";
        return false;
    }
    net_ = api->networking();
    if (!net_) {
        *why = "Steam is not running (start the game from Steam)";
        return false;
    }
    peer_ = peer;
    if (peer == 0) {  // host: friends who ask, one at a time (admit.h); without a friends check nobody is let in
        steam::Register(&steam::g_sessionCb, steam::kP2PSessionRequest);
        friends_ = api->friends && api->hasFriend ? api->friends() : nullptr;
        if (!steam::g_sessionCb.id || !friends_) {
            net_ = friends_ = nullptr;
            *why = !steam::g_sessionCb.id ? "this game's Steam library cannot tell who asks to join: both players set "
                                            "SteamPeer in DRCoop.ini"
                   : !api->hasFriend      ? "this game's Steam library cannot check friends: both players set SteamPeer "
                                            "in DRCoop.ini"
                                          : "Steam's friends list is not available: both players set SteamPeer in "
                                            "DRCoop.ini";
            return false;
        }
        open_ = true;
    }
    api->allowRelay(net_, true);  // NAT traversal through Valve's relays, no port forwarding
    if (peer_) api->accept(net_, peer_);
    lastAcceptMs_ = now_;
    return true;
}

void SteamTransport::SetJoinPresence()
{
    const steam::Api* api = steam::Get();
    void* friends = api && api->friends && api->setRichPresence ? api->friends() : nullptr;
    if (!friends) return;
    char connect[64];
    snprintf(connect, sizeof(connect), "+drcoop_join %llu", static_cast<unsigned long long>(LocalId()));
    api->setRichPresence(friends, "connect", connect);
    api->setRichPresence(friends, "status", "Hosting Dead Rising co-op");
}

void SteamTransport::ListenForJoins()
{
    steam::Register(&steam::g_joinCb, steam::kRichPresenceJoinRequested);
}

bool SteamTransport::CanShutdown()
{
    const steam::Api* api = steam::Get();
    return !(steam::g_sessionCb.id || steam::g_joinCb.id) || (api && api->unregisterCallback);
}

bool SteamTransport::Shutdown()
{
    const steam::Api* api = steam::Get();
    steam::CallbackBase* cbs[] = {&steam::g_sessionCb, &steam::g_joinCb};
    bool clear = true;
    for (steam::CallbackBase* cb : cbs) {
        if (!cb->id) continue;
        if (api && api->unregisterCallback) {
            api->unregisterCallback(cb);
            cb->id = 0;
        } else {
            clear = false;
        }
    }
    AcquireSRWLockExclusive(&steam::g_admitLock);
    steam::g_admit.Clear();
    ReleaseSRWLockExclusive(&steam::g_admitLock);
    steam::g_joinHost = 0;
    return clear;
}

bool SteamTransport::TakeJoinRequest(uint64_t* host)
{
    uint64_t h = steam::g_joinHost;
    if (!h) return false;
    steam::g_joinHost = 0;
    *host = h;
    return true;
}

void SteamTransport::Close()
{
    const steam::Api* api = steam::Get();
    if (api && net_ && peer_) api->closeSession(net_, peer_);
    if (open_ && peer_) {  // (the asker leaves the place; one who said his Hello and never completed the check cools down)
        AcquireSRWLockExclusive(&steam::g_admitLock);
        steam::g_admit.Release(peer_, admitted_ ? AskEnd::Passed : silent_ ? AskEnd::Silent : AskEnd::Refused, now_);
        ReleaseSRWLockExclusive(&steam::g_admitLock);
    }
    net_ = nullptr;
    friends_ = nullptr;
    peer_ = 0;
    open_ = admitted_ = silent_ = false;
}

void SteamTransport::Tick(uint32_t nowMs) { now_ = nowMs; }

bool SteamTransport::Send(const PeerAddr& to, const uint8_t* data, size_t len)
{
    const steam::Api* api = steam::Get();
    if (!api || !net_ || to.id != peer_ || len > 1200) return false;
    return api->send(net_, to.id, data, static_cast<uint32_t>(len), kSteamUnreliable, kSteamChannel);
}

int SteamTransport::Recv(uint8_t* buf, size_t cap, PeerAddr* from)
{
    const steam::Api* api = steam::Get();
    if (!api || !net_) return 0;
    const uint32_t now = now_;
    if (open_ && peer_) {  // (asks made while the place is taken age all the same)
        AcquireSRWLockExclusive(&steam::g_admitLock);
        steam::g_admit.Age(now);
        ReleaseSRWLockExclusive(&steam::g_admitLock);
    }
    if (open_ && !peer_) {  // a host with no SteamPeer: the next friend who asked (admit.h); strangers never get one
        void* friends = friends_;
        AcquireSRWLockExclusive(&steam::g_admitLock);
        const uint64_t next = steam::g_admit.Take(
            now, [api, friends](uint64_t u) { return api->hasFriend(friends, u, steam::kFriendFlagImmediate); });
        ReleaseSRWLockExclusive(&steam::g_admitLock);
        if (next) {
            peer_ = next;
            admitSinceMs_ = now;
            admitted_ = silent_ = false;
            api->accept(net_, peer_);
            lastAcceptMs_ = now;
        }
    }
    if (peer_ && now - lastAcceptMs_ >= 1000) {  // the partner's session request may arrive at any time
        api->accept(net_, peer_);
        lastAcceptMs_ = now;
    }
    uint32_t size = 0;
    if (!api->available(net_, &size, kSteamChannel)) return 0;
    uint64_t sender = 0;
    if (size > cap) {
        // Drain an oversized packet without using it (Steam caps P2P messages at 1 MB).
        uint8_t* sink = new (std::nothrow) uint8_t[size];
        uint32_t got = 0;
        if (sink) api->read(net_, sink, size, &got, &sender, kSteamChannel);
        delete[] sink;
        return -1;
    }
    uint32_t got = 0;
    if (!api->read(net_, buf, static_cast<uint32_t>(cap), &got, &sender, kSteamChannel)) return 0;
    if (!peer_ || sender != peer_ || got == 0 || got > cap) return -1;
    from->id = sender;
    return static_cast<int>(got);
}

uint64_t SteamTransport::Admitting(uint32_t* sinceMs) const
{
    if (!open_ || !peer_ || admitted_) return 0;
    *sinceMs = admitSinceMs_;
    return peer_;
}

void SteamTransport::AdmitStats(AdmitQueue::Stats* stats, int* waiting)
{
    AcquireSRWLockShared(&steam::g_admitLock);
    *stats = steam::g_admit.stats();
    *waiting = steam::g_admit.Waiting();
    ReleaseSRWLockShared(&steam::g_admitLock);
}

#ifdef DRCOOP_TESTS
void SteamTransport::TestSessionRequest(uint64_t remote)
{
    if (steam::g_sessionCb.id) steam::g_sessionCb.Run(&remote);
}
#endif

// k_EP2PSessionError: 1 the peer is not running the game, 2 no rights to the app, 3 the peer is not logged in to
// Steam, 4 timeout (no route, or the peer never accepted).
void SteamTransport::Status(char* out, size_t cap) const
{
    if (cap) out[0] = 0;
    const steam::Api* api = steam::Get();
    if (!api || !net_ || !cap) return;
    void* user = api->user();
    const char* logon = !api->loggedOn || !user ? "" : api->loggedOn(user) ? "logged on, " : "NOT logged on, ";
    if (!peer_) {  // (a host before a friend's session request: the logon is what there is to say)
        snprintf(out, cap, "%sno friend has asked for a session yet", logon);
        return;
    }
    steam::SessionState st = {};
    if (!api->sessionState || !api->sessionState(net_, peer_, &st)) {
        snprintf(out, cap, "%sno P2P session with the peer", logon);
        return;
    }
    snprintf(out, cap, "%sP2P session %s%s, error %u, %s", logon, st.active ? "active" : "not active",
             st.connecting ? " (connecting)" : "", st.error, st.relay ? "relayed" : "direct");  // (no counters: logged on change)
}

void SteamTransport::Describe(const PeerAddr& a, char* out, size_t cap) const
{
    snprintf(out, cap, "Steam user %03x", AskerTag(a.id));  // (a tag: never a friend's id in the log)
}

}  // namespace net
