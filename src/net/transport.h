// Packet transports for the session: UDP (direct IP) and Steam P2P. Datagrams only; handshake,
// encryption and replay checks are in the session, the same for both.
#pragma once
#include <winsock2.h>

#include <stddef.h>
#include <stdint.h>

#include "admit.h"

namespace net {

// Peer address. UDP: IPv4 << 16 | port (network byte order). Steam: SteamID64.
struct PeerAddr {
    uint64_t id = 0;
    bool operator==(const PeerAddr& o) const { return id == o.id; }
    bool operator!=(const PeerAddr& o) const { return id != o.id; }
};

class Transport {
public:
    virtual ~Transport() {}
    virtual void Close() = 0;
    virtual bool Send(const PeerAddr& to, const uint8_t* data, size_t len) = 0;
    // Reads one packet. Returns its size, 0 if none waiting, -1 to skip (too big or unknown sender).
    virtual int Recv(uint8_t* buf, size_t cap, PeerAddr* from) = 0;
    virtual void Describe(const PeerAddr& a, char* out, size_t cap) const = 0;  // for the log
    // What the carrier itself says of the link, for the log while nothing arrives (empty: nothing to say).
    virtual void Status(char* out, size_t cap) const { if (cap) out[0] = 0; }
    // The session's clock, once per Poll before it reads (a wrapper that holds packets sends them on from here).
    virtual void Tick(uint32_t) {}
    // A host whose transport picks whom it listens to (Steam with no SteamPeer: admit.h): the asker being checked now
    // and since when (0: none, or he completed the check); Admitted: the session's handshake with him completed.
    // The session drops one who takes too long (AdmitExpired) by restarting, which releases him (Close); Silent
    // first when no Hello of his reached us (released with no cooldown: AskEnd::Silent).
    virtual uint64_t Admitting(uint32_t* sinceMs) const
    {
        (void)sinceMs;
        return 0;
    }
    virtual void Admitted() {}
    virtual void Silent() {}
};

class UdpTransport : public Transport {
public:
    ~UdpTransport() override { Close(); }
    // Host binds listenAddress:port; client binds any address and port.
    bool Open(bool host, const char* listenAddress, uint16_t port, const char** why);
    static bool Resolve(const char* hostName, uint16_t port, PeerAddr* out);
    void Close() override;
    bool Send(const PeerAddr& to, const uint8_t* data, size_t len) override;
    int Recv(uint8_t* buf, size_t cap, PeerAddr* from) override;
    void Describe(const PeerAddr& a, char* out, size_t cap) const override;
    // The socket's buffers as Windows gave them (bytes; 0 unknown), after Open asked for kSocketBuffer each.
    // 1 MB: the zombie sends have no cap (12-05), and a crowd of 500 near the Franks is about 450 packets a second of
    // up to 1.2 KB: over 2 s of it, so a frame hitch or a short stall on either side loses nothing in the socket.
    static constexpr int kSocketBuffer = 1 << 20;
    int RecvBuffer() const { return rcvBuf_; }
    int SendBuffer() const { return sndBuf_; }

private:
    SOCKET sock_ = INVALID_SOCKET;
    bool   wsa_ = false;
    int    rcvBuf_ = 0, sndBuf_ = 0;
};

// Steam P2P via the game's own steam_api64.dll (flat API, steamapi.h; never loads another copy). Talks to one
// peer: the configured one, or (host, peer 0) Steam friends who ask for a session, one at a time (admit.h: the
// password check decides; strangers never get a session). The host also sets rich presence "connect" so friends can
// use Join Game / Invite to game; a join that arrives while the game runs is queued for TakeJoinRequest. Callbacks are
// dispatched by the game's SteamAPI_RunCallbacks.
class SteamTransport : public Transport {
public:
    ~SteamTransport() override { Close(); }
    bool Open(uint64_t peer, const char** why);  // peer 0: friends who ask, one at a time (host)
    static uint64_t LocalId();  // this PC's SteamID64, or 0
    // This PC's Steam display name (ISteamFriends::GetPersonaName, UTF-8) into out; false while Steam does not answer.
    static bool PersonaName(char* out, size_t cap);
    static void SetJoinPresence();  // host: connect = +drcoop_join <our id> (Join Game / Invite to game)
    static void ListenForJoins();   // client: queue joins accepted while the game runs
    static bool TakeJoinRequest(uint64_t* host);  // a queued join's host SteamID64
    // Host with no SteamPeer: what the asks came to so far, and how many wait now.
    static void AdmitStats(AdmitQueue::Stats* stats, int* waiting);
#ifdef DRCOOP_TESTS
    static void TestSessionRequest(uint64_t remote);  // as Steam's P2PSessionRequest callback
#endif
    // Live reload: Steam keeps pointers to our two callback objects, so they are unregistered before the DLL goes.
    static bool CanShutdown();  // false if one is registered and SteamAPI_UnregisterCallback is missing
    static bool Shutdown();     // unregisters both; true when none is left registered
    void Close() override;
    bool Send(const PeerAddr& to, const uint8_t* data, size_t len) override;
    int Recv(uint8_t* buf, size_t cap, PeerAddr* from) override;
    void Describe(const PeerAddr& a, char* out, size_t cap) const override;
    void Status(char* out, size_t cap) const override;  // Steam's logon and its P2P session with the peer
    void Tick(uint32_t nowMs) override;
    uint64_t Admitting(uint32_t* sinceMs) const override;
    void Admitted() override { admitted_ = true; }
    void Silent() override { silent_ = true; }

private:
    void* net_ = nullptr;      // ISteamNetworking*
    void* friends_ = nullptr;  // ISteamFriends* (open host: HasFriend)
    uint64_t peer_ = 0;
    uint32_t lastAcceptMs_ = 0;
    uint32_t now_ = 0;         // the session's clock (Tick)
    uint32_t admitSinceMs_ = 0;
    bool open_ = false;        // host with no SteamPeer: peer_ is the asker taken from the queue (0: none yet)
    bool admitted_ = false;    // he completed the password check
    bool silent_ = false;      // he is being dropped before any Hello of his reached us
};

}  // namespace net
