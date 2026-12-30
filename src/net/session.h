// DRCoop session: one host, one client, over UDP or Steam P2P (transport.h).
//
// Handshake: Hello (clear) -> Challenge (clear: salt, host nonce, the Hello's nonce) -> both derive the key from the
// password -> Auth (sealed; fails on a wrong password) -> Welcome (sealed). Afterwards every packet is
// sealed, replay-checked and accepted only from the peer. The host rate-limits handshakes.
// Hello, Challenge and Auth are resent until answered; a lost Welcome is stood in for by the host's next packet.
// On loss of the peer the host listens again and the client retries; a refusal (password, version,
// build) stops the client.
//
// Poll() is non-blocking; call it once per frame from one thread.
#pragma once
#include "transport.h"  // winsock2.h first

#include "crypto.h"
#include "wire.h"

namespace net {

enum class TransportKind { Udp, Steam, Test };

// Tests only (DRCOOP_TESTS): deliberate faults the chaos tests must catch (mutation twins). Always off in the game.
constexpr uint32_t kFaultDupDelivery = 1, kFaultDropFull = 2, kFaultKeepQueues = 4, kFaultNoHandshakeResend = 8;
#ifdef DRCOOP_TESTS
extern uint32_t g_testFaults;
inline bool TestFault(uint32_t f) { return (g_testFaults & f) != 0; }
#else
inline bool TestFault(uint32_t) { return false; }
#endif

struct SessionConfig {
    bool          host = true;
    TransportKind transport = TransportKind::Udp;
    char          password[128] = {};
    char          hostAddress[64] = "127.0.0.1";  // UDP client: host IPv4 or name
    char          listenAddress[64] = "0.0.0.0";  // UDP host: bind address (127.0.0.1 = this PC only)
    uint16_t      port = 27420;                   // UDP
    uint64_t      steamPeer = 0;                  // Steam: partner's SteamID64 (set on both sides)
    uint32_t      modVersion = 0;
    uint32_t      buildHash = 0;
    uint32_t      pbkdf2Iterations = 100000;
    // Tests only (TransportKind::Test, in a build with DRCOOP_TESTS): makes the transport on every Start (also after
    // a Restart); for a client it also sets *hostAddr.
    Transport* (*testTransport)(void* ctx, bool host, PeerAddr* hostAddr) = nullptr;
    void*         testCtx = nullptr;
    // Optional: wraps every transport the session makes (on each Start, so also after a Restart); the wrapper owns the
    // one it is given. A development build's link simulation uses it (lagqueue.h: [Test] NetDelay/NetJitter/NetLoss).
    Transport* (*wrapTransport)(void* ctx, Transport* inner) = nullptr;
    void*         wrapCtx = nullptr;
    // Host whose transport picks whom it listens to (Steam with no SteamPeer): the time an asker taken has to complete
    // the password check before he is dropped and the next one is taken (admit.h).
    uint32_t      admitMs = kAdmitMs;
};

enum class State { Off, Listening, Connecting, Authenticating, Connected, Failed };

const char* StateName(State s);

// Counts a wrapping u16 packet number's gaps, late arrivals and repeats (the zombie snapshots' numbers). A late one
// fills a gap counted before (gaps goes down: it may end a window below 0). One over 64 behind the newest counts late;
// a jump of over 1024 either way starts over (the sender restarted). The window counts are taken with TakeWindow.
struct SeqCounter {
    bool     started = false;
    uint16_t newest = 0;
    uint64_t seen = 0;  // bit k: newest - k arrived
    uint32_t got = 0, late = 0, dup = 0, restarts = 0;
    int32_t  gaps = 0;
    void Note(uint16_t seq)
    {
        ++got;
        const int16_t d = static_cast<int16_t>(static_cast<uint16_t>(seq - newest));
        if (!started || d > 1024 || d < -1024) {
            if (started) ++restarts;
            started = true;
            newest = seq;
            seen = 1;
        } else if (d > 0) {
            gaps += d - 1;
            seen = d >= 64 ? 1 : (seen << d) | 1;
            newest = seq;
        } else if (d == 0) {
            ++dup;
        } else if (-d < 64) {
            const uint64_t bit = 1ull << -d;
            if (seen & bit) {
                ++dup;
            } else {
                seen |= bit;
                ++late;
                --gaps;
            }
        } else {
            ++late;
        }
    }
    void TakeWindow(uint32_t* gotOut, uint32_t* gapsOut, uint32_t* lateOut, uint32_t* dupOut)
    {
        *gotOut = got;
        *gapsOut = gaps > 0 ? static_cast<uint32_t>(gaps) : 0;
        *lateOut = late;
        *dupOut = dup;
        got = late = dup = 0;
        gaps = 0;
    }
};

// The peer's stream since the last TakeLinkWindow (NetReport).
struct LinkWindow {
    uint32_t sealedRecv = 0;   // sealed packets accepted from the peer
    uint32_t sealedLost = 0;   // numbers the peer's sealed sequence skipped (lost, or still on their way)
    uint32_t snapRecv = 0, snapGaps = 0, snapLate = 0, snapDup = 0;  // zombie snapshots (SeqCounter)
    uint32_t snapDropped = 0;  // zombie snapshots the full queue dropped (the oldest)
};

// The round trip and the clock offset from Ping/Pong. Both ends answer and time them in Poll, once a frame, so a sample
// carries up to a frame of waiting at each end (33 ms at 30 fps). The round trip is the median of the last 5 samples
// (2.5 s; one sample swung 33 ms with a 30 fps end). The offset comes from the sample with the shortest round trip so
// far, and every 20 s from the shortest of those 20 s (until 11-19 from whichever sample came next: up to half a
// 30 fps frame off, for the next 20 s). With an even count the lower middle one (a cold first sample, the peer
// hitching, is not the round trip of the first second). A new session keeps the old round trip only until its first
// sample of its own (it may take another route).
struct ClockSamples {
    static constexpr int      kRtts = 5;
    static constexpr uint32_t kRenewMs = 20000;
    uint32_t rtts[kRtts] = {};
    int      rttN = 0, rttHead = 0;
    bool     rttsOld = false;  // the round trips are the session's before ResetClock
    bool     have = false;
    int32_t  offset = 0;                        // peer clock - our clock
    uint32_t bestRtt = 0xFFFFFFFF, bestMs = 0;  // the sample the offset is from
    uint32_t winRtt = 0xFFFFFFFF;               // the shortest since then
    int32_t  winOffset = 0;
    void Sample(uint32_t rtt, uint32_t peerTime, uint32_t nowMs)
    {
        if (rttsOld) rttN = rttHead = 0;
        rttsOld = false;
        rtts[rttHead] = rtt;
        rttHead = (rttHead + 1) % kRtts;
        if (rttN < kRtts) ++rttN;
        const int32_t off = static_cast<int32_t>(peerTime + rtt / 2 - nowMs);
        if (rtt <= winRtt) {
            winRtt = rtt;
            winOffset = off;
        }
        if (rtt <= bestRtt || nowMs - bestMs > kRenewMs) {
            bestRtt = winRtt;
            bestMs = nowMs;
            offset = winOffset;
            have = true;
            winRtt = 0xFFFFFFFF;
        }
    }
    void ResetClock()  // (the round trips stay until the next sample)
    {
        have = false;
        offset = 0;
        bestRtt = winRtt = 0xFFFFFFFF;
        rttsOld = rttN != 0;
    }
    uint32_t Rtt() const
    {
        uint32_t s[kRtts];
        for (int i = 0; i < rttN; ++i) {
            int j = i;
            for (; j > 0 && s[j - 1] > rtts[i]; --j) s[j] = s[j - 1];
            s[j] = rtts[i];
        }
        return rttN ? s[(rttN - 1) / 2] : 0;
    }
};

class Session {
public:
    using LogFn = void (*)(const char* fmt, ...);
    explicit Session(LogFn log);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool Start(const SessionConfig& cfg, uint32_t nowMs);
    void Stop();
    void Poll(uint32_t nowMs);

    State state() const { return state_; }
    bool Connected() const { return state_ == State::Connected; }
    const char* FailReason() const { return failReason_; }  // set when state() is Failed
    // The DRCoop version mismatch, as each side sees it: a client failed on the host's Deny(Version) (until its next
    // Start); a host's refusals of a well-formed Hello (HelloWellFormed) with another protocol or mod version (counted
    // since the object was made; a malformed one is refused uncounted).
    bool FailedOnVersion() const { return failedOnVersion_; }
    // A client failed on the password: the host refused it, or never answered our password check (until its next Start).
    bool FailedOnPassword() const { return failedOnPassword_; }
    // Host: askers dropped for not completing the password check in time (since the object was made).
    uint32_t AdmitDrops() const { return admitDrops_; }
    uint32_t VersionRefusals() const { return versionRefusals_; }
    uint32_t RoundTripMs() const { return clock_.Rtt(); }
    // The last ping's round trip and how many were taken so far (read-only: for an on-screen readout; the timing uses
    // RoundTripMs and the clock).
    uint32_t LastRoundTripMs() const { return rttMs_; }
    uint32_t RoundTripSamples() const { return rttSamples_; }
    // Totals since the session object was made: sealed packets sent (with header and tag), packets received.
    void Traffic(uint64_t* sentBytes, uint64_t* recvBytes, uint64_t* sentPackets, uint64_t* recvPackets) const
    {
        *sentBytes = sentBytes_;
        *recvBytes = recvBytes_;
        *sentPackets = sentPackets_;
        *recvPackets = recvPackets_;
    }
    // Totals since the session object was made: sealed packets the transport refused (a full socket buffer, Steam's
    // send failing), and Polls that read kPollPackets and left the rest for the next frame.
    void LinkLoad(uint64_t* sendFails, uint64_t* pollCapped) const
    {
        *sendFails = sendFails_;
        *pollCapped = pollCapped_;
    }
    // Packets one Poll reads at most. 256: a tick of 500 zombies near the Franks is about 15 packets and a class and
    // look tick 24 more, under 40 in one frame; 256 takes over half a second of the worst stream (about 450 a second)
    // in one frame after a hitch. (64 until 12-07.)
    static constexpr int kPollPackets = 256;

    // The partner's clock (GetTickCount there), estimated from ping/pong: valid once HaveClock().
    bool HaveClock() const { return clock_.have; }
    uint32_t PeerTime(uint32_t nowMs) const { return nowMs + static_cast<uint32_t>(clock_.offset); }

    // Reliable ordered channel: `msg` is one encoded gameplay message (type byte first, at most
    // kMaxRelMsg bytes). It reaches the partner exactly once, in order, unless the session restarts.
    // A full window queues it (up to kRelQueue more). False = not connected, or that queue is full too.
    // The receiver holds delivery (and its ack) while the queue the message goes to is full, so the
    // sender keeps it: nothing acknowledged is ever dropped.
    bool SendReliable(const uint8_t* msg, size_t len);
    uint32_t ReliablePending() const { return relNextSeq_ - relOldest_ + static_cast<uint32_t>(relQCount_); }
    // Counters for logs and tests: messages whose delivery was held for a full queue, messages queued behind a full
    // window, handshake packets sent again.
    uint32_t RelHeld() const { return relHeld_; }
    uint32_t RelQueuedTotal() const { return relQueuedTotal_; }
    uint32_t HandshakeResends() const { return handshakeResends_; }

    // One large transfer at a time over the reliable channel (copied; sent as the window allows). It counts as sending
    // until its last piece is acknowledged, so a receiver that was not polling finishes at most one per Poll.
    bool SendBlob(uint32_t id, const uint8_t* data, size_t len);
    bool BlobSending() const { return blobOut_ != nullptr || blobOutLastSeq_ != 0; }
    // The oldest finished incoming transfer (up to kBlobDoneQueue wait, so one finishing right after another is
    // not lost): data stays valid until the next TakeBlob.
    bool TakeBlob(uint32_t* id, const uint8_t** data, size_t* len);
    uint32_t BlobProgress(uint32_t* total) const { *total = blobInTotal_; return blobInGot_; }

    // True if [p, p+n) overlaps this object: its config keeps the password (the test bridge refuses to read it).
    bool Holds(uintptr_t p, size_t n) const
    {
        const uintptr_t me = reinterpret_cast<uintptr_t>(this);
        return p < me + sizeof(*this) && p + n > me;
    }

    // (Delay, jitter and loss on our sends: SessionConfig::wrapTransport with lagqueue.h.)
    // Tests only: a dead link until untilMs (the clock Poll gets): nothing we send leaves, nothing that comes is read.
    // Both sides time out and find each other again afterwards.
    void SetTestOutage(uint32_t untilMs) { testOutageUntil_ = untilMs ? untilMs : 1; }

    // Gameplay messages: only while connected, unreliable.
    bool Send(const Input& m);
    bool Send(const PlayerState& m);
    bool Send(const AreaChange& m);
    bool Send(const ZombieSnap& m);
    bool Send(const PlayerHit& m);
    bool Send(const Revive& m);
    bool Send(const PlayerStats& m);
    bool Send(const ItemDrop& m);    // reliable
    bool Send(const ItemPickup& m);  // reliable
    bool Send(const ItemMoved& m);   // reliable
    bool Send(const ItemBreak& m);   // reliable
    bool Send(const UnitSnap& m);
    bool Send(const FlagSet& m);
    bool Send(const WorldTick& m);
    bool Send(const FlagBank& m);
    bool Send(const NetReport& m);  // client (the host keeps the newest)
    bool Send(const TankHit& m);    // reliable (client)
    bool Send(const PartnerHit& m); // reliable (host)
    bool Send(const HoldPose& m);   // host (the client keeps the newest)
    bool Send(const TankState& m);  // host (the client keeps the newest)
    bool Send(const TankAttack& m); // reliable (host)
    bool Send(const VehicleState& m, bool reliable);  // client (reliable: the last state of a ride)
    bool Send(const HitFxBatch& m); // host
    bool Send(const TankGun& m);    // either (the partner keeps the newest)
    bool Send(const TankFx& m);     // either
    bool Send(const UnitFire& m);   // host
    bool Send(const AppliancePut& m);    // reliable (client)
    bool Send(const ApplianceState& m);  // reliable (host)
    bool Send(const UnitThrow& m);       // reliable (host)
    bool Send(const KentGrade& m);       // reliable (host)

    // Latest received values; false = nothing new.
    bool TakeInput(Input* out);         // queued, oldest first
    bool TakeState(PlayerState* out);   // queued, oldest first
    bool TakeArea(AreaChange* out);
    bool TakeZombies(ZombieSnap* out);  // queued (several per frame), oldest first
    bool TakeHit(PlayerHit* out);       // client: the latest damage total from the host
    bool TakeRevive(Revive* out);       // the partner fed our downed Frank (each id once)
    bool TakeStats(PlayerStats* out);   // the partner's latest growth stats
    // Items the partner dropped, picked up from the ground or broke where they lay (reliable, each once), in the order
    // they happened: one queue, so a drop and the pickup of the same item that arrive together are not applied
    // backwards. Protocol 69: the blender's puts (host: the client's) and states (client: the host's) too. Protocol 75:
    // the host's carts and mowers its world moved with no event telling it (client); 76: the client's, its own hits'.
    struct ItemEvent {
        enum : uint8_t { kDrop = 0, kPickup = 1, kBreak = 2, kAppliancePut = 3, kApplianceState = 4, kMoved = 5 };
        uint8_t    kind = kDrop;  // which of the six below is set
        ItemDrop   drop;
        ItemPickup pick;
        ItemBreak  brk;
        AppliancePut   put;
        ApplianceState state;
        ItemMoved  moved;
    };
    bool TakeItemEvent(ItemEvent* out);
    bool TakeSurvivors(Survivors* out);    // client: queued parts of the host's survivor table, oldest first
    bool TakeEscortScene(EscortScene* out);  // client: the host's survivors-rescued scene started
    bool TakeScreenOpen(ScreenOpen* out);    // pop-up screens the partner's game opened, oldest first
    bool TakeStoryTake(StoryTake* out);      // story objects the partner's Frank took, oldest first
    bool TakeQueenCount(QueenCount* out);    // Isabela's queens: the partner's gives and (client) the host's states, in order
    bool TakeBonusPaid(BonusPaid* out);      // one-time PP bonuses the partner's game paid its Frank, in order
    bool TakeSandbagBreak(SandbagBreak* out);  // sandbags that broke in the partner's game, in order
    bool TakeNpcGive(NpcGive* out);          // host: the client's give asks; client: the host's verdicts; in order
    bool TakeQueenTake(QueenTake* out);      // loose queens the partner's Frank took, (client) the host's refusals, in order
    bool TakeGrab(Grab* out);                // zombie grabs: the host's holds/let-gos, the guest's break-frees, oldest first
    bool TakeKillCredit(KillCredit* out);    // client: our Frank's kills in the host's game, oldest first
    bool TakeLogLines(LogLines* out);        // host: the client's log lines ([Test] SendLog), oldest first
    bool TakeCompanion(CompanionCmd* out);   // client: the host switched the test autopilot
    bool TakeZombieGone(ZombieGone* out);    // client: host zombie lives that ended, oldest first
    bool TakeTestScript(TestScript* out);    // client: [Test] the host's autopilot steps (each seq once), oldest first
    bool TakeNetReport(NetReport* out);      // host: the client's newest report on our stream
    LinkWindow TakeLinkWindow();             // the peer's stream since the last call (then starts a new window)
    bool TakeSurvivorNotice(SurvivorNotice* out);  // client: survivor banners the host's game queued, oldest first
    bool TakeSurvivorSeen(SurvivorSeen* out);      // survivors the partner's player saw first, oldest first
    bool TakeCall(CallState* out);           // the partner's latest transceiver state (newest wins)
    bool TakeHitClaim(HitClaim* out);        // host: the client's hits on our zombies and psychopaths, oldest first
    bool TakeTankHit(TankHit* out);          // host: the client's hits on its Overtime tank, oldest first
    bool TakePartnerHit(PartnerHit* out);    // client: the host's hits on our Frank (P2 there), oldest first
    bool TakeHoldPose(HoldPose* out);        // client: the host's newest P2 pose in a replayed psychopath hold
    bool TakeTankState(TankState* out);      // client: the host's latest Overtime tank state
    bool TakeTankAttack(TankAttack* out);    // client: the host's tank attacks, oldest first (take them every frame:
                                             // a full queue holds the reliable channel)
    bool TakeVehicleState(VehicleState* out);  // host: the client's driven vehicles, oldest first
    bool TakeHitFx(HitFx* out);              // client: the host's Frank's hits to show, oldest first
    bool TakeTankGun(TankGun* out);          // the partner's newest Overtime jeep gunner state
    bool TakeTankFx(TankFx* out);            // the partner's hits on his Overtime tank to show, oldest first
    bool TakeUnitFire(UnitFire* out);        // client: the host's mercenaries' rounds, oldest first
    bool TakeUnitThrow(UnitThrow* out);      // client: the host's units' grenade releases and blasts, oldest first
    bool TakeKentGrade(KentGrade* out);      // client: the host's newest Kent photo grade numbers
                                             // (take them every frame: a full queue holds the reliable channel)
    bool TakeUnits(UnitSnap* out);      // client: queued psychopath/survivor snapshots, oldest first
    bool TakeFlagSet(FlagSet* out);     // host: queued flag changes from the client, oldest first
    bool TakeWorld(WorldTick* out);     // client: the latest world state from the host
    bool TakeFlags(FlagBank* out);      // client: the latest flag bank from the host
    bool TakeDigest(Digest* out);       // client: the host's latest world fingerprint
    bool TakeRoster(Roster* out);       // client: queued roster parts, oldest first
    // Connected: sends Bye every 80 ms, polling, until the peer's ByeAck or `maxMs` (before the game exits: Steam does
    // not flush on shutdown, so only an ack proves the Bye arrived). `clock` is the clock Poll is fed with. Keeps the
    // session; true when acked.
    bool SayGoodbye(uint32_t maxMs, uint32_t (*clock)());
    bool PeerLeft() const { return peerLeft_; }  // the last session ended with the peer's goodbye (not a timeout)
    PeerAddr Peer() const { return peer_; }      // the peer's address (valid while connected)
    bool TakeEvent(StoryEvent* out);    // queued story events from the partner (each seq once), oldest first
    bool TakeDoor(DoorUse* out);        // queued doors the partner swung, oldest first
    bool TakeMessage(GameMessage* out); // client: queued NPC/psychopath lines from the host, oldest first
    bool TakePP(PPAward* out);          // client: queued survivor PP from the host, oldest first

private:
    void HandlePacket(const uint8_t* pkt, size_t len, const PeerAddr& from, uint32_t nowMs);
    void HandleClear(const uint8_t* payload, size_t len, uint16_t version, const PeerAddr& from, uint32_t nowMs);
    bool HandleSealed(const uint8_t* payload, size_t len, uint32_t nowMs);  // false: its queue is full (held)
    bool SendClear(const uint8_t* payload, size_t len, const PeerAddr& to, uint16_t version = kProtocolVersion);
    bool SendSealed(const uint8_t* payload, size_t len);
    void Fail(const char* why);
    void PollReliable(uint32_t nowMs);
    void HandleRel(Reader& r, const uint8_t* payload, size_t len, uint32_t nowMs);
    void DeliverRel(uint32_t nowMs);  // hands arrived messages over in sequence, until one is held
    void SendRelNow(const uint8_t* msg, size_t len);
    void SendAuth();
    void SendChallenge(const PeerAddr& to);
    void EnterConnected(uint32_t nowMs, const char* how);
    bool AdmitFrame(uint32_t nowMs);
    bool ReleaseRefused(uint32_t nowMs);
    void HandleRelAck(Reader& r);
    void HandleBlob(const uint8_t* msg, size_t len);
    void ResetReliable();
    const char* failReason_ = "";
    bool        failedOnVersion_ = false;
    bool        failedOnPassword_ = false;
    uint32_t    admitDrops_ = 0;
    uint64_t    admitSaid_ = 0;  // the asker whose check was last logged (AskerTag)
    uint32_t    versionRefusals_ = 0;
    void Restart(uint32_t nowMs);   // drop the peer; listen (host) or knock (client) again
    void LogCarrier();
    const char* Name(const PeerAddr& a);  // for the log (one shared buffer)

    LogFn         log_;
    SessionConfig cfg_;
    Transport*    transport_ = nullptr;
    State         state_ = State::Off;
    char          carrierSaid_[160] = {};  // the last carrier status logged (LogCarrier)
    PeerAddr      peer_;
    bool          havePeer_ = false;
    char          nameBuf_[64] = {};

    SessionKey*   key_ = nullptr;
    uint8_t       salt_[kNonceSize] = {};
    uint8_t       clientNonce_[kNonceSize] = {};
    uint8_t       hostNonce_[kNonceSize] = {};
    uint64_t      sendSeq_ = 0;
    ReplayWindow  replay_;

    uint32_t lastHelloMs_ = 0;      // client: Hello resend; host: rate limit
    uint32_t lastDenyMs_ = 0;       // host: a Hello of another protocol version is refused at most once a second
    uint32_t hellosSent_ = 0;       // client: Hellos sent since Start
    uint32_t lastRecvMs_ = 0;
    uint32_t lastPingMs_ = 0;
    uint32_t rttMs_ = 0;            // the last sample (the reliable resend time; RoundTripMs is clock_'s median)
    uint32_t rttSamples_ = 0;       // samples taken (LastRoundTripMs's count)
    uint64_t sentBytes_ = 0, recvBytes_ = 0, sentPackets_ = 0, recvPackets_ = 0;
    uint64_t sendFails_ = 0, pollCapped_ = 0;
    uint32_t nowMs_ = 0;            // the last Poll's time
    ClockSamples clock_;
    uint32_t    testOutageUntil_ = 0;  // (SetTestOutage; 0 = none)
    bool TestOutage()
    {
        if (testOutageUntil_ && static_cast<int32_t>(nowMs_ - testOutageUntil_) >= 0) testOutageUntil_ = 0;
        return testOutageUntil_ != 0;
    }
    uint32_t lastChallengeMs_ = 0;  // host: a repeated Hello gets the same Challenge again, at most every 250 ms
    uint32_t authStartMs_ = 0;      // host: when it made the key for the client knocking now
    int      authRetries_ = 0;      // client: password checks that went unanswered (then it knocks again)
    uint32_t handshakeResends_ = 0;

    struct RelSlot {
        bool     used = false;
        uint32_t seq = 0;
        uint16_t len = 0;
        uint32_t sentMs = 0;
        uint8_t  resends = 0;   // (each waits twice as long as the one before)
        uint8_t  data[kMaxRelMsg];
    };
    RelSlot*  relOut_ = nullptr;    // kRelWindow, by sequence % kRelWindow
    RelSlot*  relIn_ = nullptr;     // kRelWindow, out-of-order arrivals waiting for the gap
    uint32_t  relNextSeq_ = 1;      // next sequence to send
    uint32_t  relOldest_ = 1;       // oldest not yet acknowledged
    uint32_t  relExpect_ = 1;       // next sequence to deliver
    bool      relAckDue_ = false;
    bool      inRelDelivery_ = false;
    struct RelQueued {
        uint16_t len = 0;
        uint8_t  data[kMaxRelMsg];
    };
    static constexpr int kRelQueue = 128;  // sends waiting for room in the window, oldest first
    RelQueued* relQ_ = nullptr;     int relQHead_ = 0, relQCount_ = 0;
    uint32_t  relHeld_ = 0, relQueuedTotal_ = 0, relHeldLogMs_ = 0, relQFullLogMs_ = 0;
    uint32_t  relHeldSeq_ = 0;      // the sequence last counted in relHeld_ (0: none)
    uint8_t*  blobOut_ = nullptr;   uint32_t blobOutId_ = 0, blobOutLen_ = 0, blobOutSent_ = 0;
    uint32_t  blobOutLastSeq_ = 0;  // the sequence of the last piece sent, until acknowledged (0: none waiting)
    uint8_t*  blobIn_ = nullptr;    uint32_t blobInId_ = 0, blobInTotal_ = 0, blobInGot_ = 0;
    struct DoneBlob {
        uint32_t id, len;
        uint8_t* data;
    };
    static constexpr int kBlobDoneQueue = 4;
    DoneBlob  blobDone_[kBlobDoneQueue] = {};
    int       blobDoneCount_ = 0;
    uint8_t*  blobTaken_ = nullptr;  // the last one handed out by TakeBlob (freed at the next)
    int      failedAuths_ = 0, earlyAuths_ = 0;  // host: wrong password tries (after / in the key's first second)

    // Queues of reliable messages hold delivery when full (HandleSealed returns false); the others drop the oldest.
    static constexpr int kInputQueue = 64, kStateQueue = 16;  // full: the oldest goes
    Input       inInputs_[kInputQueue]; int inputHead_ = 0, inputCount_ = 0;
    PlayerState inStates_[kStateQueue]; int stateHead_ = 0, stateCount_ = 0;
    AreaChange  inArea_;        bool newArea_ = false;
    PlayerHit   inHit_;         bool newHit_ = false;
    Revive      inRevive_;      bool newRevive_ = false;   uint32_t lastReviveId_ = 0;
    PlayerStats inStats_;       bool newStats_ = false;
    static constexpr int kEventQueue = kRelWindow;  // one window of exactly-once events fits
    ItemEvent   inItems_[kEventQueue]; int itemHead_ = 0, itemCount_ = 0;
    uint32_t    lastDropId_ = 0, lastPickupSeq_ = 0, lastBreakSeq_ = 0, lastAppPutSeq_ = 0, lastAppStateSeq_ = 0;
    uint32_t    lastMovedSeq_ = 0;
    Survivors   inSurv_[16];    int survHead_ = 0, survCount_ = 0;     uint32_t lastSurvSeq_ = 0;
    EscortScene inEscort_;      bool newEscort_ = false;               uint32_t lastEscortSeq_ = 0;
    ScreenOpen  inScreens_[kEventQueue]; int screenHead_ = 0, screenCount_ = 0; uint32_t lastScreenSeq_ = 0;
    StoryTake   inStories_[kEventQueue]; int storyHead_ = 0, storyCount_ = 0; uint32_t lastStorySeq_ = 0;
    QueenCount  inQueens_[kEventQueue]; int queenHead_ = 0, queenCount_ = 0; uint32_t lastQueenSeq_ = 0;
    BonusPaid   inBonus_[kEventQueue]; int bonusHead_ = 0, bonusCount_ = 0; uint32_t lastBonusSeq_ = 0;
    SandbagBreak inSandbags_[kEventQueue]; int sandbagHead_ = 0, sandbagCount_ = 0; uint32_t lastSandbagSeq_ = 0;
    NpcGive     inGives_[kEventQueue]; int giveHead_ = 0, giveCount_ = 0; uint32_t lastGiveSeq_ = 0;
    QueenTake   inQueenTakes_[kEventQueue]; int queenTakeHead_ = 0, queenTakeCount_ = 0; uint32_t lastQueenTakeSeq_ = 0;
    Grab        inGrabs_[kEventQueue]; int grabHead_ = 0, grabCount_ = 0; uint32_t lastGrabSeq_ = 0;
    KillCredit  inKills_[kEventQueue]; int killHead_ = 0, killCount_ = 0; uint32_t lastKillSeq_ = 0;
    CompanionCmd inCompanion_;  bool newCompanion_ = false;            uint32_t lastCompanionSeq_ = 0;
    SurvivorNotice inNotices_[kEventQueue]; int noticeHead_ = 0, noticeCount_ = 0; uint32_t lastNoticeSeq_ = 0;
    SurvivorSeen inSeen_[kEventQueue]; int seenHead_ = 0, seenCount_ = 0;  // (no seq: a repeat changes nothing)
    CallState   inCall_;        bool newCall_ = false;                 uint32_t lastCallSeq_ = 0;
    static constexpr int kClaimQueue = 64;  // the host takes them every frame; a full queue holds the reliable channel
    HitClaim    inClaims_[kClaimQueue]; int claimHead_ = 0, claimCount_ = 0; uint32_t lastClaimSeq_ = 0;
    TankHit     inTankHits_[kEventQueue]; int tankHitHead_ = 0, tankHitCount_ = 0; uint32_t lastTankHitSeq_ = 0;
    PartnerHit  inPartnerHits_[kEventQueue]; int partnerHitHead_ = 0, partnerHitCount_ = 0; uint32_t lastPartnerHitSeq_ = 0;
    HoldPose    inHoldPose_;    bool newHoldPose_ = false, haveHoldPose_ = false;  // (have: inHoldPose_ is the newest taken in)
    TankState   inTank_;        bool newTank_ = false;
    TankAttack  inTankAttacks_[kEventQueue]; int tankAttackHead_ = 0, tankAttackCount_ = 0; uint32_t lastTankAttackSeq_ = 0;
    TankGun     inTankGun_;     bool newTankGun_ = false;
    static constexpr int kTankFxQueue = 4;  // messages (16 hits each); taken every frame, a full queue drops the oldest
    TankFx      inTankFx_[kTankFxQueue]; int tankFxHead_ = 0, tankFxCount_ = 0;
    static constexpr int kUnitFireQueue = 4;  // messages (16 units each); taken every frame, a full queue drops the oldest
    UnitFire    inUnitFire_[kUnitFireQueue]; int unitFireHead_ = 0, unitFireCount_ = 0;
    UnitThrow   inUnitThrow_[kEventQueue]; int unitThrowHead_ = 0, unitThrowCount_ = 0; uint32_t lastUnitThrowSeq_ = 0;
    KentGrade   inKentGrade_;   bool newKentGrade_ = false;
    // The host takes them every frame; a full queue drops the oldest unreliable one (reliable ones: never dropped)
    static constexpr int kVehicleQueue = 16;
    VehicleState inVehicles_[kVehicleQueue]; int vehicleHead_ = 0, vehicleCount_ = 0;
    bool        vehicleRel_[kVehicleQueue] = {};  // (came on the reliable channel)
    static constexpr int kHitFxQueue = 32;  // the client takes them every frame; a full queue drops the oldest
    HitFx       inHitFx_[kHitFxQueue]; int hitFxHead_ = 0, hitFxCount_ = 0;
    static constexpr int kUnitQueue = 4;
    UnitSnap    inUnits_[kUnitQueue]; int unitHead_ = 0, unitCount_ = 0;
    static constexpr int kFlagSetQueue = 512;  // >= kRelWindow: a burst of reliable deliveries fits
    FlagSet     inFlagSets_[kFlagSetQueue]; int flagSetHead_ = 0, flagSetCount_ = 0;
    WorldTick   inWorld_;       bool newWorld_ = false;
    FlagBank    inFlags_;       bool newFlags_ = false;
    Digest      inDigest_;      bool newDigest_ = false;
    bool        peerLeft_ = false;
    bool        byeAcked_ = false;
    uint32_t    byeRestartMs_ = 0;  // peer said goodbye: restart then (our ByeAck needs the connection a bit longer)
    uint32_t    refuseRestartMs_ = 0;  // an asker refused: restart then (our Deny needs the Steam session a bit longer)
    DoorUse     inDoors_[kEventQueue]; int doorHead_ = 0, doorCount_ = 0; uint32_t lastDoorSeq_ = 0;
    GameMessage inMsgs_[kEventQueue]; int msgHead_ = 0, msgCount_ = 0; uint32_t lastMsgSeq_ = 0;
    PPAward     inPP_[kEventQueue]; int ppHead_ = 0, ppCount_ = 0; uint32_t lastPPSeq_ = 0;
    static constexpr int kLogQueue = 16;  // (1 KB each; a full queue makes the next reliable one wait)
    LogLines    inLog_[kLogQueue]; int logHead_ = 0, logCount_ = 0; uint32_t lastLogSeq_ = 0;
    StoryEvent  inEvents_[kEventQueue]; int eventHead_ = 0, eventCount_ = 0; uint32_t lastEventSeq_ = 0;
    static constexpr int kRosterQueue = 128;
    Roster*     inRosters_ = nullptr; int rosterHead_ = 0, rosterCount_ = 0;
    // A full queue drops the oldest. One Poll's packets (kPollPackets; the guest takes them all every frame): entering
    // a big area the host sends every zombie at once with its class and look (21 a packet: the Overtime tunnel's 470
    // are 23 packets), and 16 lost 7 of those each time (11-09: exactly 7 'queue drops' per arrival; their zombies
    // waited a second for the resend). 64 until 12-07, when the zombie sends lost their cap.
    static constexpr int kSnapQueue = kPollPackets;
    ZombieSnap* inSnaps_ = nullptr;  // kSnapQueue of them (about 0.7 MB: on the heap, as the rosters)
    int         snapHead_ = 0, snapCount_ = 0;
    static constexpr int kScriptQueue = 4;  // (reliable: a full queue holds delivery)
    static constexpr int kGoneQueue = 8;    // (reliable: a full queue holds delivery)
    ZombieGone  inGone_[kGoneQueue]; int goneHead_ = 0, goneCount_ = 0;
    TestScript  inScripts_[kScriptQueue]; int scriptHead_ = 0, scriptCount_ = 0; uint32_t lastScriptSeq_ = 0;
    NetReport   inReport_;      bool newReport_ = false;               uint32_t lastReportSeq_ = 0;
    // The link window (TakeLinkWindow): the peer's sealed numbers and the zombie snapshots' own.
    uint64_t    rxSeqHigh_ = 0;   // highest sealed sequence accepted (0: none yet this connection)
    int64_t     winLost_ = 0;     // (a late packet takes one back: can go below 0)
    uint32_t    winRecv_ = 0;
    SeqCounter  snapSeq_;
    uint32_t    snapDropped_ = 0;
};

}  // namespace net
