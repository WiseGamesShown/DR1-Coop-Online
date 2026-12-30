#include "session.h"

#include <windows.h>

#include <string.h>

namespace net {

#ifdef DRCOOP_TESTS
uint32_t g_testFaults;
#endif

constexpr uint32_t kHelloResendMs  = 500;
constexpr uint32_t kHandshakeGapMs = 1000;   // host: at most one key derivation per second
constexpr uint32_t kPingMs         = 500;     // also the clock sync rate
constexpr uint32_t kTimeoutMs      = 10000;
constexpr int      kMaxFailedAuths = 5;      // then the host tells the client and listens again
constexpr int      kMaxEarlyAuths  = 32;     // host: wrong ones read in a key's first second, which do not count above
constexpr int      kAuthRetries    = 2;      // client: unanswered password checks before it gives up

const char* StateName(State s)
{
    switch (s) {
    case State::Off: return "off";
    case State::Listening: return "listening";
    case State::Connecting: return "connecting";
    case State::Authenticating: return "authenticating";
    case State::Connected: return "connected";
    case State::Failed: return "failed";
    }
    return "?";
}

Session::Session(LogFn log) : log_(log)
{
    inRosters_ = new Roster[kRosterQueue];
    inSnaps_ = new ZombieSnap[kSnapQueue];
    relOut_ = new RelSlot[kRelWindow];
    relIn_ = new RelSlot[kRelWindow];
    relQ_ = new RelQueued[kRelQueue];
}

Session::~Session()
{
    Stop();
    SecureZeroMemory(cfg_.password, sizeof(cfg_.password));  // (the freed block must not keep it)
    delete[] relOut_;
    delete[] relIn_;
    delete[] relQ_;
    delete[] blobIn_;
    for (int i = 0; i < blobDoneCount_; ++i) delete[] blobDone_[i].data;
    delete[] blobTaken_;
    delete[] inRosters_;
    delete[] inSnaps_;
}

const char* Session::Name(const PeerAddr& a)
{
    if (transport_) transport_->Describe(a, nameBuf_, sizeof(nameBuf_));
    else nameBuf_[0] = 0;
    return nameBuf_;
}

bool Session::Start(const SessionConfig& cfg, uint32_t nowMs)
{
    Stop();
    cfg_ = cfg;
    authRetries_ = 0;
    failedOnVersion_ = failedOnPassword_ = false;
    admitSaid_ = 0;
    const char* why = "transport failed";
    PeerAddr hostAddr;
    if (!cfg_.password[0]) {  // (the only gate with no SteamPeer: nothing is opened, accepted or sent without one)
        Fail("Password in DRCoop.ini is empty: set the same one on both PCs");
        return false;
    }
    if (cfg_.transport == TransportKind::Test) {
#ifdef DRCOOP_TESTS
        transport_ = cfg_.testTransport ? cfg_.testTransport(cfg_.testCtx, cfg_.host, &hostAddr) : nullptr;
#endif
        if (!transport_) {  // (the game's build never has one)
            Fail("no test transport");
            return false;
        }
    } else if (cfg_.transport == TransportKind::Steam) {
        if (!cfg_.host && cfg_.steamPeer == 0) {
            Fail("SteamPeer in DRCoop.ini is not set (or join the host through Steam: Join Game)");
            return false;
        }
        SteamTransport* t = new SteamTransport();
        transport_ = t;
        if (!t->Open(cfg_.steamPeer, &why)) {
            Fail(why);
            return false;
        }
        hostAddr.id = cfg_.steamPeer;
    } else {
        UdpTransport* t = new UdpTransport();
        transport_ = t;
        if (!t->Open(cfg_.host, cfg_.listenAddress, cfg_.port, &why)) {
            Fail(why);
            return false;
        }
        if (!cfg_.host && !UdpTransport::Resolve(cfg_.hostAddress, cfg_.port, &hostAddr)) {
            Fail("cannot resolve the host address");
            return false;
        }
        log_("net: UDP socket buffers: %d KB to receive, %d KB to send (asked %d KB each)", t->RecvBuffer() / 1024,
             t->SendBuffer() / 1024, UdpTransport::kSocketBuffer / 1024);
    }
    if (cfg_.wrapTransport) transport_ = cfg_.wrapTransport(cfg_.wrapCtx, transport_);

    if (cfg_.host) {
        state_ = State::Listening;
        lastDenyMs_ = nowMs - kHandshakeGapMs;
        if (cfg_.transport == TransportKind::Steam && cfg_.steamPeer) log_("net: hosting for %s", Name(hostAddr));
        else if (cfg_.transport == TransportKind::Steam) log_("net: hosting on Steam; friends can use Join Game");
        else log_("net: hosting on UDP port %u", cfg_.port);
        return true;
    }

    peer_ = hostAddr;
    havePeer_ = true;
    if (!RandomBytes(clientNonce_, kNonceSize)) {
        Fail("no random numbers");
        return false;
    }
    state_ = State::Connecting;
    lastHelloMs_ = nowMs - kHelloResendMs;  // send the first Hello on the next Poll
    hellosSent_ = 0;
    lastRecvMs_ = nowMs;
    log_("net: connecting to %s", Name(peer_));
    return true;
}

bool Session::SayGoodbye(uint32_t maxMs, uint32_t (*clock)())
{
    if (state_ != State::Connected) return false;
    byeAcked_ = false;
    uint32_t start = clock(), lastSent = 0;
    bool first = true;
    while (!byeAcked_ && state_ == State::Connected && clock() - start < maxMs) {
        uint32_t now = clock();
        if (first || now - lastSent >= 80) {
            first = false;
            lastSent = now;
            uint8_t buf[8];
            Writer w(buf, sizeof(buf));
            EncodeBye(w);
            SendSealed(buf, w.size());
        }
        Sleep(10);
        Poll(clock());
    }
    return byeAcked_;
}

void Session::Stop()
{
    if (state_ == State::Connected) {
        uint8_t buf[8];
        Writer w(buf, sizeof(buf));
        EncodeBye(w);
        SendSealed(buf, w.size());
    }
    const int keepItems = itemCount_, keepDoors = doorCount_, keepFlagSets = flagSetCount_;  // (a test fault only)
    byeRestartMs_ = refuseRestartMs_ = 0;
    carrierSaid_[0] = 0;
    delete transport_;  // closes the socket or the Steam session (a wrapper sends what it holds first: the Bye too)
    transport_ = nullptr;
    delete key_;
    key_ = nullptr;
    havePeer_ = false;
    sendSeq_ = 0;
    replay_ = ReplayWindow();
    failedAuths_ = earlyAuths_ = 0;
    inRelDelivery_ = false;
    newArea_ = newHit_ = newWorld_ = newFlags_ = false;
    newStats_ = newRevive_ = false;
    lastReviveId_ = 0;
    flagSetHead_ = flagSetCount_ = 0;
    unitHead_ = unitCount_ = 0;
    inputHead_ = inputCount_ = stateHead_ = stateCount_ = 0;
    newDigest_ = false;
    rosterHead_ = rosterCount_ = 0;
    eventHead_ = eventCount_ = 0;
    lastEventSeq_ = 0;
    doorHead_ = doorCount_ = 0;
    lastDoorSeq_ = 0;
    itemHead_ = itemCount_ = 0;
    lastDropId_ = lastPickupSeq_ = lastBreakSeq_ = lastAppPutSeq_ = lastAppStateSeq_ = lastMovedSeq_ = 0;
    survHead_ = survCount_ = 0;
    lastSurvSeq_ = 0;
    newEscort_ = false;
    lastEscortSeq_ = 0;
    screenHead_ = screenCount_ = 0;
    lastScreenSeq_ = 0;
    storyHead_ = storyCount_ = 0;
    lastStorySeq_ = 0;
    queenHead_ = queenCount_ = 0;
    lastQueenSeq_ = 0;
    queenTakeHead_ = queenTakeCount_ = 0;
    lastQueenTakeSeq_ = 0;
    bonusHead_ = bonusCount_ = 0;
    lastBonusSeq_ = 0;
    sandbagHead_ = sandbagCount_ = 0;
    lastSandbagSeq_ = 0;
    giveHead_ = giveCount_ = 0;
    lastGiveSeq_ = 0;
    grabHead_ = grabCount_ = 0;
    lastGrabSeq_ = 0;
    killHead_ = killCount_ = 0;
    lastKillSeq_ = 0;
    newCompanion_ = false;
    lastCompanionSeq_ = 0;
    noticeHead_ = noticeCount_ = 0;
    lastNoticeSeq_ = 0;
    seenHead_ = seenCount_ = 0;
    newCall_ = false;
    lastCallSeq_ = 0;
    claimHead_ = claimCount_ = 0;
    lastClaimSeq_ = 0;
    tankHitHead_ = tankHitCount_ = 0;
    lastTankHitSeq_ = 0;
    partnerHitHead_ = partnerHitCount_ = 0;
    lastPartnerHitSeq_ = 0;
    newHoldPose_ = haveHoldPose_ = false;
    newTank_ = false;
    tankAttackHead_ = tankAttackCount_ = 0;
    lastTankAttackSeq_ = 0;
    newTankGun_ = false;
    tankFxHead_ = tankFxCount_ = 0;
    unitFireHead_ = unitFireCount_ = 0;
    unitThrowHead_ = unitThrowCount_ = 0;
    lastUnitThrowSeq_ = 0;
    newKentGrade_ = false;
    vehicleHead_ = vehicleCount_ = 0;
    hitFxHead_ = hitFxCount_ = 0;
    msgHead_ = msgCount_ = 0;
    lastMsgSeq_ = 0;
    ppHead_ = ppCount_ = 0;
    lastPPSeq_ = 0;
    logHead_ = logCount_ = 0;
    lastLogSeq_ = 0;
    snapHead_ = snapCount_ = 0;
    scriptHead_ = scriptCount_ = 0;
    lastScriptSeq_ = 0;
    goneHead_ = goneCount_ = 0;
    newReport_ = false;
    lastReportSeq_ = 0;
    rxSeqHigh_ = 0;
    winLost_ = 0;
    winRecv_ = 0;
    snapSeq_ = SeqCounter();
    snapDropped_ = 0;
    if (TestFault(kFaultKeepQueues)) {
        itemCount_ = keepItems;
        doorCount_ = keepDoors;
        flagSetCount_ = keepFlagSets;
    }
    ResetReliable();
    if (state_ != State::Failed) state_ = State::Off;
}

void Session::Fail(const char* why)
{
    log_("net: %s", why);
    failReason_ = why;  // always a string literal
    state_ = State::Failed;
}

bool Session::SendClear(const uint8_t* payload, size_t len, const PeerAddr& to, uint16_t version)
{
    uint8_t pkt[kMaxPacket];
    if (!transport_ || len > kMaxPayload) return false;
    if (TestOutage()) return true;  // (counts as sent, then is lost)
    WriteHeader(pkt, false, 0, version);
    memcpy(pkt + kHeaderSize, payload, len);
    return transport_->Send(to, pkt, kHeaderSize + len);
}

bool Session::SendSealed(const uint8_t* payload, size_t len)
{
    if (!key_ || !havePeer_ || !transport_) return false;
    uint8_t pkt[kMaxPacket];
    size_t n = key_->Seal(cfg_.host ? HostToClient : ClientToHost, ++sendSeq_, payload, len, pkt, sizeof(pkt));
    if (TestOutage()) return n != 0;  // counts as sent, then is lost
    if (n) {
        sentBytes_ += n;
        ++sentPackets_;
    }
    const bool sent = n && transport_->Send(peer_, pkt, n);
    if (!sent) ++sendFails_;
    return sent;
}

void Session::Poll(uint32_t nowMs)
{
    if (!transport_) return;
    nowMs_ = nowMs;
    transport_->Tick(nowMs);  // (a wrapper's held packets go on: lagqueue.h)
    // Before the packets: after a frame stall past the admit time, an asker whose first Hello waited in the queue is
    // dropped as never heard (not cooled), not as one who said it and stalled.
    if (cfg_.host && AdmitFrame(nowMs)) return;

    for (int i = 0; transport_; ++i) {  // bounded per frame; a Restart replaces the transport
        if (i == kPollPackets) {  // (the rest wait in the socket or Steam's queue for the next frame)
            ++pollCapped_;
            break;
        }
        uint8_t pkt[kMaxPacket + 1];
        PeerAddr from;
        int n = transport_->Recv(pkt, sizeof(pkt), &from);
        if (n == 0) break;
        if (n < 0 || static_cast<size_t>(n) > kMaxPacket) continue;
        if (TestOutage()) continue;  // (SetTestOutage: lost on the way)
        recvBytes_ += static_cast<uint64_t>(n);
        ++recvPackets_;
        HandlePacket(pkt, static_cast<size_t>(n), from, nowMs);
    }

    if (state_ == State::Connecting && nowMs - lastHelloMs_ >= kHelloResendMs) {
        uint8_t buf[64];
        Writer w(buf, sizeof(buf));
        Hello h;
        h.modVersion = cfg_.modVersion;
        h.exeBuildHash = cfg_.buildHash;
        memcpy(h.nonce, clientNonce_, kNonceSize);
        Encode(w, h);
        SendClear(buf, w.size(), peer_);
        // From the second Hello on, a copy in the previous protocol's header: a host of that version reads it and
        // refuses it (its protocol differs), so we stop at once instead of knocking forever. Ours ignores the copy.
        if (hellosSent_++) SendClear(buf, w.size(), peer_, kProtocolVersion - 1);
        lastHelloMs_ = nowMs;
    }
    if (state_ == State::Authenticating && !cfg_.host && nowMs - lastHelloMs_ >= kHelloResendMs &&
        !TestFault(kFaultNoHandshakeResend)) {
        SendAuth();  // (a lost Auth would otherwise leave both sides waiting)
        lastHelloMs_ = nowMs;
        ++handshakeResends_;
    }
    if (state_ == State::Connected && nowMs - lastPingMs_ >= kPingMs) {
        uint8_t buf[8];
        Writer w(buf, sizeof(buf));
        Ping p;
        p.time = nowMs;
        EncodePing(w, Msg::Ping, p);
        SendSealed(buf, w.size());
        lastPingMs_ = nowMs;
    }
    PollReliable(nowMs);
    if (byeRestartMs_ && static_cast<int32_t>(nowMs - byeRestartMs_) >= 0) {
        byeRestartMs_ = 0;
        Restart(nowMs);
        peerLeft_ = true;
        return;
    }
    if (refuseRestartMs_ && static_cast<int32_t>(nowMs - refuseRestartMs_) >= 0) {
        refuseRestartMs_ = 0;
        Restart(nowMs);
        return;
    }
    if (nowMs - lastRecvMs_ > kTimeoutMs) {
        if (state_ == State::Connecting) {
            // The host may simply not be up yet: keep knocking.
            log_("net: no answer from %s yet; still trying", Name(peer_));
            LogCarrier();
            lastRecvMs_ = nowMs;
        } else if (state_ == State::Listening) {
            LogCarrier();  // (a host whose guest cannot get through: Steam's side of it)
            lastRecvMs_ = nowMs;
        } else if (state_ == State::Authenticating && !cfg_.host && authRetries_ < kAuthRetries) {
            // The host answered the Hello but not the password check (it may have restarted): from the start again.
            log_("net: no answer to the password check; knocking again");
            ++authRetries_;
            Restart(nowMs);
        } else if (state_ == State::Authenticating && !cfg_.host) {
            failedOnPassword_ = true;
            Fail("the host did not accept the password (check Password in DRCoop.ini)");
        } else if (state_ == State::Connected || state_ == State::Authenticating) {
            log_("net: peer timed out");
            Restart(nowMs);  // the host listens again, the client knocks again
            peerLeft_ = false;
        }
    }
}

// The carrier's own word on the link while nothing arrives, once per change (a host may wait for hours).
void Session::LogCarrier()
{
    char st[160];
    transport_->Status(st, sizeof(st));
    if (!st[0] || strcmp(st, carrierSaid_) == 0) return;
    strcpy_s(carrierSaid_, st);
    log_("net: Steam: %s", st);
}

// Host, each Poll before its packets: the asker the transport listens to (Steam with no SteamPeer) has cfg_.admitMs
// from being taken to complete the password check; past that he is dropped (the restart releases him: he cools down
// if his Hello reached us, and the next asker is taken). True when it restarted.
bool Session::AdmitFrame(uint32_t nowMs)
{
    uint32_t since = 0;
    const uint64_t who = transport_->Admitting(&since);
    if (who && who != admitSaid_) {
        admitSaid_ = who;
        log_("net: Steam: a friend asked to join (asker %03x); checking the password (%u s to complete it)", AskerTag(who),
             cfg_.admitMs / 1000);
    }
    if (!who || !AdmitExpired(state_ == State::Connected, since, nowMs, cfg_.admitMs)) return false;
    ++admitDrops_;
    // No Hello of his reached us (a slow Steam route, not a check he failed): no cooldown, he asks again at the back.
    // A refusal still being delivered (another version or build leaves us Listening) keeps its cooldown.
    if (state_ == State::Listening && !refuseRestartMs_) transport_->Silent();
    log_("net: Steam: asker %03x did not complete the password check in %u s (%s): dropped; the next friend who asks "
         "is checked", AskerTag(who), cfg_.admitMs / 1000, StateName(state_));
    Restart(nowMs);
    return true;
}

// Host: an asker refused (another version or game build, or the password) leaves the place soon (not after
// cfg_.admitMs): 300 ms after the refusal, as after a goodbye, since closing the Steam session at once can drop the
// Deny still queued. False when no asker is being checked (UDP, SteamPeer: the caller does as before).
bool Session::ReleaseRefused(uint32_t nowMs)
{
    uint32_t since = 0;
    const uint64_t who = transport_ ? transport_->Admitting(&since) : 0;
    if (!who) return false;
    if (!refuseRestartMs_) {
        log_("net: Steam: asker %03x refused: the place is free for the next friend who asks", AskerTag(who));
        refuseRestartMs_ = (nowMs + 300) | 1;
    }
    return true;
}

void Session::Restart(uint32_t nowMs)
{
    SessionConfig cfg = cfg_;
    const int retries = authRetries_;
    Stop();
    Start(cfg, nowMs);
    SecureZeroMemory(cfg.password, sizeof(cfg.password));  // (cfg_ keeps the one copy)
    authRetries_ = retries;
}

void Session::SendAuth()
{
    uint8_t buf[64];
    Writer w(buf, sizeof(buf));
    Auth a;
    memcpy(a.clientNonce, clientNonce_, kNonceSize);
    memcpy(a.hostNonce, hostNonce_, kNonceSize);
    Encode(w, a);
    SendSealed(buf, w.size());
}

void Session::SendChallenge(const PeerAddr& to)
{
    uint8_t buf[64];
    Writer w(buf, sizeof(buf));
    Challenge c;
    memcpy(c.salt, salt_, kNonceSize);
    memcpy(c.nonce, hostNonce_, kNonceSize);
    memcpy(c.clientNonce, clientNonce_, kNonceSize);
    Encode(w, c);
    SendClear(buf, w.size(), to);
}

void Session::EnterConnected(uint32_t nowMs, const char* how)
{
    if (cfg_.host && transport_) transport_->Admitted();  // (an open Steam host: he passed, no cooldown when he goes)
    state_ = State::Connected;
    lastPingMs_ = nowMs;
    authRetries_ = 0;
    log_("%s", how);
}

void Session::HandlePacket(const uint8_t* pkt, size_t len, const PeerAddr& from, uint32_t nowMs)
{
    bool sealed = false;
    uint64_t seq = 0;
    uint16_t version = 0;
    if (!ReadHeader(pkt, len, &sealed, &seq, &version)) return;  // (sealed: our version only)

    if (!sealed) {
        if (seq != 0) return;
        HandleClear(pkt + kHeaderSize, len - kHeaderSize, version, from, nowMs);
        return;
    }
    if (!key_ || !havePeer_ || from != peer_) return;  // only the peer may talk sealed
    // Only what looks like an Auth counts as a password try (its size: Decode takes no other).
    constexpr size_t kAuthPacket = kHeaderSize + 1 + 2 * kNonceSize + kTagSize;
    const bool authLike = cfg_.host && state_ == State::Authenticating && len == kAuthPacket;
    // (without this a client could try as many passwords in the first second as Poll reads packets: over 10,000)
    const bool early = authLike && nowMs - authStartMs_ < 1000;
    if (early && earlyAuths_ >= kMaxEarlyAuths) return;  // (unread: a real client's Auth comes again after it)
    uint8_t payload[kMaxPayload];
    size_t plen = 0;
    if (!key_->Open(cfg_.host ? ClientToHost : HostToClient, pkt, len, payload, sizeof(payload), &plen, &seq)) {
        // A wrong one counts toward the refusal only a second or more after the key was made: packets of the client's
        // previous session or attempt still on their way must not pass for a wrong password (up to kMaxEarlyAuths are
        // read). The client may also have answered an older Challenge of ours (a late copy from before we restarted):
        // it gets ours again, and takes it when it differs.
        if (early) ++earlyAuths_;
        if (authLike && nowMs - lastChallengeMs_ >= 250 && !TestFault(kFaultNoHandshakeResend)) {
            lastChallengeMs_ = nowMs;
            SendChallenge(peer_);
            ++handshakeResends_;
        }
        if (authLike && !early && ++failedAuths_ >= kMaxFailedAuths) {
            log_("net: too many failed authentications; dropping this client");
            uint8_t buf[8];
            Writer w(buf, sizeof(buf));
            EncodeDeny(w, DenyReason::BadAuth);  // the client stops at once (twice: it is not resent)
            SendClear(buf, w.size(), peer_);
            SendClear(buf, w.size(), peer_);
            if (!ReleaseRefused(nowMs)) Restart(nowMs);
        }
        return;
    }
    if (!replay_.Accept(seq)) return;
    lastRecvMs_ = nowMs;
    // Loss estimate (NetReport): numbers skipped in the peer's sealed sequence; a late one takes its gap back.
    ++winRecv_;
    if (seq > rxSeqHigh_) {
        if (rxSeqHigh_) winLost_ += static_cast<int64_t>(seq - rxSeqHigh_ - 1 < 100000 ? seq - rxSeqHigh_ - 1 : 100000);
        rxSeqHigh_ = seq;
    } else {
        --winLost_;
    }
    // Only a host that took our Auth seals with this key: its first packet stands in for a lost Welcome.
    if (!cfg_.host && state_ == State::Authenticating && plen && payload[0] != uint8_t(Msg::Welcome) &&
        !TestFault(kFaultNoHandshakeResend))
        EnterConnected(nowMs, "net: connected to the host (its first packet stood in for the welcome)");
    HandleSealed(payload, plen, nowMs);
}

void Session::HandleClear(const uint8_t* payload, size_t len, uint16_t version, const PeerAddr& from, uint32_t nowMs)
{
    Reader r(payload, len);
    Msg type = static_cast<Msg>(r.u8());

    // Another protocol version (the header word: older builds drop every packet whose header is not theirs). The
    // host refuses its Hello in the requester's own header version, so that build reads the Deny and stops with
    // its own message; a client takes a Deny in any version (below). Nothing else of another version is read.
    if (version != kProtocolVersion && !(type == Msg::Deny && !cfg_.host)) {
        if (!cfg_.host || type != Msg::Hello || state_ != State::Listening) return;
        Hello h;
        Reader rh(payload + 1, len - 1);
        if (Decode(rh, h) && h.protocol == kProtocolVersion) return;  // a client of ours probing for an older host
        if (nowMs - lastDenyMs_ < kHandshakeGapMs) return;
        lastDenyMs_ = nowMs;
        uint8_t buf[8];
        Writer w(buf, sizeof(buf));
        EncodeDeny(w, DenyReason::Version);
        SendClear(buf, w.size(), from, version);
        log_("net: refused a client with another DRCoop version");
        if (HelloWellFormed(payload, len, version)) ++versionRefusals_;  // (the screen's line: a real build's only)
        ReleaseRefused(nowMs);
        return;
    }

    bool hello = cfg_.host && type == Msg::Hello && state_ == State::Listening;
    if (cfg_.host && type == Msg::Hello && state_ == State::Authenticating && havePeer_ && from == peer_) {
        Reader rh(payload + 1, len - 1);
        Hello h;
        if (!Decode(rh, h)) return;
        if (memcmp(h.nonce, clientNonce_, kNonceSize) == 0) {  // our Challenge was lost: the same one again
            if (nowMs - lastChallengeMs_ >= 250 && !TestFault(kFaultNoHandshakeResend)) {
                lastChallengeMs_ = nowMs;
                SendChallenge(from);
                ++handshakeResends_;
            }
            return;
        }
        hello = true;  // a new attempt from the same client (it gave up on the last one): start over
    }
    if (hello) {
        if (nowMs - lastHelloMs_ < kHandshakeGapMs) return;  // key derivation is slow on purpose
        lastHelloMs_ = nowMs;
        Hello h;
        if (!Decode(r, h)) return;
        uint8_t buf[64];
        Writer w(buf, sizeof(buf));
        if (h.protocol != kProtocolVersion || h.modVersion != cfg_.modVersion) {
            EncodeDeny(w, DenyReason::Version);
            SendClear(buf, w.size(), from);
            log_("net: refused a client with another DRCoop version");
            if (HelloWellFormed(payload, len, version)) ++versionRefusals_;
            ReleaseRefused(nowMs);
            return;
        }
        if (h.exeBuildHash != cfg_.buildHash) {
            EncodeDeny(w, DenyReason::Build);
            SendClear(buf, w.size(), from);
            log_("net: refused a client with another game build");
            ReleaseRefused(nowMs);
            return;
        }
        memcpy(clientNonce_, h.nonce, kNonceSize);
        if (!RandomBytes(salt_, kNonceSize) || !RandomBytes(hostNonce_, kNonceSize)) return;
        delete key_;
        key_ = new SessionKey();
        if (!key_->Derive(cfg_.password, salt_, clientNonce_, hostNonce_, cfg_.pbkdf2Iterations)) {
            Fail("key derivation failed");
            return;
        }
        peer_ = from;
        havePeer_ = true;
        state_ = State::Authenticating;
        failedAuths_ = earlyAuths_ = 0;
        replay_ = ReplayWindow();
        rxSeqHigh_ = 0;  // (a new key: its sender counts from 1)
        lastRecvMs_ = nowMs;
        lastChallengeMs_ = authStartMs_ = nowMs;
        SendChallenge(from);
        log_("net: client %s knocking; checking its password", Name(from));
        return;
    }

    if (!cfg_.host && havePeer_ && from == peer_) {
        if (type == Msg::Challenge && (state_ == State::Connecting || state_ == State::Authenticating)) {
            Challenge c;
            // (one answering a Hello of an earlier attempt, still on its way, would give the two sides different keys)
            if (!Decode(r, c) || memcmp(c.clientNonce, clientNonce_, kNonceSize) != 0) return;
            if (state_ == State::Authenticating) {  // a newer one for our Hello (the host restarted): answer that
                if (memcmp(c.salt, salt_, kNonceSize) == 0 && memcmp(c.nonce, hostNonce_, kNonceSize) == 0) return;
                log_("net: the host's challenge changed; answering the new one");
            }
            memcpy(salt_, c.salt, kNonceSize);
            memcpy(hostNonce_, c.nonce, kNonceSize);
            delete key_;
            key_ = new SessionKey();
            if (!key_->Derive(cfg_.password, salt_, clientNonce_, hostNonce_, cfg_.pbkdf2Iterations)) {
                Fail("key derivation failed");
                return;
            }
            state_ = State::Authenticating;
            lastRecvMs_ = nowMs;
            lastHelloMs_ = nowMs;  // (now the Auth resend timer)
            SendAuth();
            return;
        }
        if (type == Msg::Deny && (state_ == State::Connecting || state_ == State::Authenticating)) {
            DenyReason why;
            if (!DecodeDeny(r, why)) return;
            failedOnVersion_ = why == DenyReason::Version;
            failedOnPassword_ = why == DenyReason::BadAuth;
            Fail(why == DenyReason::Version ? "the host runs another DRCoop version"
                 : why == DenyReason::Build ? "the host runs another game build"
                 : why == DenyReason::BadAuth ? "the host did not accept the password (check Password in DRCoop.ini)"
                                              : "the host refused the connection");
        }
    }
}

// Returns false only for a reliable message whose queue is full: DeliverRel keeps it and tries again later.
bool Session::HandleSealed(const uint8_t* payload, size_t len, uint32_t nowMs)
{
    Reader r(payload, len);
    Msg type = static_cast<Msg>(r.u8());
    const bool rel = inRelDelivery_;
    switch (type) {
    case Msg::Auth: {
        Auth a;
        if (!cfg_.host || (state_ != State::Authenticating && state_ != State::Connected) || !Decode(r, a)) return true;
        if (memcmp(a.clientNonce, clientNonce_, kNonceSize) != 0 || memcmp(a.hostNonce, hostNonce_, kNonceSize) != 0)
            return true;
        const bool again = state_ == State::Connected;  // the client resent it: our Welcome was lost
        if (again && TestFault(kFaultNoHandshakeResend)) return true;
        if (!again) EnterConnected(nowMs, "net: client connected");
        uint8_t buf[16];
        Writer w(buf, sizeof(buf));
        Welcome wl;
        Encode(w, wl);
        SendSealed(buf, w.size());
        if (again) ++handshakeResends_;
        break;
    }
    case Msg::Welcome: {
        Welcome wl;
        if (cfg_.host || state_ != State::Authenticating || !Decode(r, wl)) return true;
        EnterConnected(nowMs, "net: connected to the host");
        break;
    }
    case Msg::Ping: {
        Ping p;
        if (state_ != State::Connected || inRelDelivery_ || !Decode(r, p)) return true;
        uint8_t buf[16];
        Writer w(buf, sizeof(buf));
        Pong po;
        po.time = p.time;
        po.peerTime = nowMs;
        Encode(w, po);
        SendSealed(buf, w.size());
        break;
    }
    case Msg::Pong: {
        Pong p;
        if (state_ != State::Connected || inRelDelivery_ || !Decode(r, p)) return true;
        uint32_t rtt = nowMs - p.time;
        if (rtt > kTimeoutMs) return true;
        rttMs_ = rtt;
        ++rttSamples_;
        clock_.Sample(rtt, p.peerTime, nowMs);  // (the shortest round trip is the most exact; renewed every 20 s)
        break;
    }
    case Msg::Rel:
        if (state_ == State::Connected && !inRelDelivery_) HandleRel(r, payload, len, nowMs);
        break;
    case Msg::RelAck:
        if (state_ == State::Connected && !inRelDelivery_) HandleRelAck(r);
        break;
    case Msg::ByeAck:
        if (state_ == State::Connected && !inRelDelivery_ && r.done()) byeAcked_ = true;
        break;
    case Msg::Bye:
        if (state_ == State::Connected && !inRelDelivery_ && r.done()) {
            for (int i = 0; i < 2; ++i) {  // the leaver waits for this before closing
                uint8_t buf[8];
                Writer w(buf, sizeof(buf));
                EncodeByeAck(w);
                SendSealed(buf, w.size());
            }
            // Closing the Steam session at once can drop the ByeAcks still queued: restart a little later.
            if (!byeRestartMs_) {
                log_(cfg_.host ? "net: peer left" : "net: the host left; waiting for it to come back");
                byeRestartMs_ = (nowMs + 300) | 1;
            }
        }
        break;
    case Msg::Input:
        if (state_ == State::Connected) {
            Input in;
            if (!Decode(r, in)) break;
            if (inputCount_ == kInputQueue) {
                inputHead_ = (inputHead_ + 1) % kInputQueue;
                --inputCount_;
            }
            inInputs_[(inputHead_ + inputCount_++) % kInputQueue] = in;
        }
        break;
    case Msg::PlayerState:
        if (state_ == State::Connected) {
            PlayerState st;
            if (!Decode(r, st)) break;
            if (stateCount_ == kStateQueue) {
                stateHead_ = (stateHead_ + 1) % kStateQueue;
                --stateCount_;
            }
            inStates_[(stateHead_ + stateCount_++) % kStateQueue] = st;
        }
        break;
    case Msg::AreaChange:
        if (state_ == State::Connected && Decode(r, inArea_)) newArea_ = true;
        break;
    case Msg::Flags:
        if (state_ == State::Connected && !cfg_.host && Decode(r, inFlags_)) newFlags_ = true;
        break;
    case Msg::WorldTick: {
        if (state_ != State::Connected || cfg_.host) return true;  // the host's world is the real one
        WorldTick t;
        if (Decode(r, t)) {
            inWorld_ = t;
            newWorld_ = true;
        }
        break;
    }
    case Msg::Digest: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's world counts
        Digest dg;
        if (Decode(r, dg)) {
            inDigest_ = dg;
            newDigest_ = true;
        }
        break;
    }
    case Msg::Roster: {
        if (state_ != State::Connected || cfg_.host || !inRosters_) return true;
        Roster ro;
        if (!Decode(r, ro)) return true;
        if (rosterCount_ == kRosterQueue) {
            if (rel) return false;
            rosterHead_ = (rosterHead_ + 1) % kRosterQueue;
            --rosterCount_;
        }
        inRosters_[(rosterHead_ + rosterCount_++) % kRosterQueue] = ro;
        break;
    }
    case Msg::PPAward: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        PPAward m;
        if (!Decode(r, m) || m.seq == lastPPSeq_) return true;
        if (ppCount_ == kEventQueue) return false;
        lastPPSeq_ = m.seq;
        inPP_[(ppHead_ + ppCount_) % kEventQueue] = m;
        ++ppCount_;
        break;
    }
    case Msg::GameMessage: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        GameMessage m;
        if (!Decode(r, m) || m.seq == lastMsgSeq_) return true;
        if (msgCount_ == kEventQueue) return false;
        lastMsgSeq_ = m.seq;
        inMsgs_[(msgHead_ + msgCount_) % kEventQueue] = m;
        ++msgCount_;
        break;
    }
    case Msg::DoorUse: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        DoorUse m;
        if (!Decode(r, m) || m.seq == lastDoorSeq_) return true;
        if (doorCount_ == kEventQueue) return false;
        lastDoorSeq_ = m.seq;
        inDoors_[(doorHead_ + doorCount_) % kEventQueue] = m;
        ++doorCount_;
        break;
    }
    case Msg::StoryEvent: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only: each arrives once, in order
        StoryEvent e;
        if (!Decode(r, e) || e.seq == lastEventSeq_) return true;
        if (eventCount_ == kEventQueue) return false;
        lastEventSeq_ = e.seq;
        inEvents_[(eventHead_ + eventCount_) % kEventQueue] = e;
        ++eventCount_;
        break;
    }
    case Msg::FlagSet: {
        if (state_ != State::Connected || !cfg_.host) return true;  // only the client reports its changes
        FlagSet f;
        if (!Decode(r, f)) return true;
        if (flagSetCount_ == kFlagSetQueue) return !rel;  // (a reliable one waits; an unreliable one is dropped)
        inFlagSets_[(flagSetHead_ + flagSetCount_) % kFlagSetQueue] = f;
        ++flagSetCount_;
        break;
    }
    case Msg::Units: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's units count
        UnitSnap snap;
        if (!Decode(r, snap)) return true;
        if (unitCount_ == kUnitQueue) {  // full: drop the oldest
            unitHead_ = (unitHead_ + 1) % kUnitQueue;
            --unitCount_;
        }
        inUnits_[(unitHead_ + unitCount_) % kUnitQueue] = snap;
        ++unitCount_;
        break;
    }
    case Msg::ItemDrop: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        ItemDrop d;
        if (!Decode(r, d) || d.id == lastDropId_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastDropId_ = d.id;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kDrop;
        e.drop = d;
        ++itemCount_;
        break;
    }
    case Msg::Survivors: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        static Survivors m;  // (large: not on the stack)
        if (!Decode(r, m) || m.seq == lastSurvSeq_) return true;
        if (survCount_ == 16) return false;  // (a table comes in parts: none may go)
        lastSurvSeq_ = m.seq;
        inSurv_[(survHead_ + survCount_) % 16] = m;
        ++survCount_;
        break;
    }
    case Msg::EscortScene: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        EscortScene m;
        if (!Decode(r, m) || m.seq == lastEscortSeq_) return true;
        lastEscortSeq_ = m.seq;
        inEscort_ = m;
        newEscort_ = true;
        break;
    }
    case Msg::ScreenOpen: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        ScreenOpen m;
        if (!Decode(r, m) || m.seq == lastScreenSeq_) return true;
        if (screenCount_ == kEventQueue) return false;
        lastScreenSeq_ = m.seq;
        inScreens_[(screenHead_ + screenCount_) % kEventQueue] = m;
        ++screenCount_;
        break;
    }
    case Msg::Grab: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        Grab m;
        if (!Decode(r, m) || m.seq == lastGrabSeq_) return true;
        if (grabCount_ == kEventQueue) return false;
        lastGrabSeq_ = m.seq;
        inGrabs_[(grabHead_ + grabCount_) % kEventQueue] = m;
        ++grabCount_;
        break;
    }
    case Msg::LogLines: {
        if (state_ != State::Connected || !inRelDelivery_ || !cfg_.host) return true;  // reliable, from the client only
        LogLines m;
        if (!Decode(r, m) || m.seq == lastLogSeq_) return true;
        if (logCount_ == kLogQueue) return false;
        lastLogSeq_ = m.seq;
        inLog_[(logHead_ + logCount_) % kLogQueue] = m;
        ++logCount_;
        break;
    }
    case Msg::KillCredit: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        KillCredit m;
        if (!Decode(r, m) || m.seq == lastKillSeq_) return true;
        if (killCount_ == kEventQueue) return false;
        lastKillSeq_ = m.seq;
        inKills_[(killHead_ + killCount_) % kEventQueue] = m;
        ++killCount_;
        break;
    }
    case Msg::StoryTake: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        StoryTake m;
        if (!Decode(r, m) || m.seq == lastStorySeq_) return true;
        if (storyCount_ == kEventQueue) return false;
        lastStorySeq_ = m.seq;
        inStories_[(storyHead_ + storyCount_) % kEventQueue] = m;
        ++storyCount_;
        break;
    }
    case Msg::QueenCount: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        QueenCount m;
        if (!Decode(r, m) || m.seq == lastQueenSeq_ || (m.kind == kQueenState && cfg_.host)) return true;  // (states: the host's)
        if (queenCount_ == kEventQueue) return false;
        lastQueenSeq_ = m.seq;
        inQueens_[(queenHead_ + queenCount_) % kEventQueue] = m;
        ++queenCount_;
        break;
    }
    case Msg::QueenTake: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        QueenTake m;
        // (a refusal is the host's: a client never sends one)
        if (!Decode(r, m) || m.seq == lastQueenTakeSeq_ || (m.kind == kQueenRefused && cfg_.host)) return true;
        if (queenTakeCount_ == kEventQueue) return false;
        lastQueenTakeSeq_ = m.seq;
        inQueenTakes_[(queenTakeHead_ + queenTakeCount_) % kEventQueue] = m;
        ++queenTakeCount_;
        break;
    }
    case Msg::BonusPaid: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        BonusPaid m;
        if (!Decode(r, m) || m.seq == lastBonusSeq_) return true;
        if (bonusCount_ == kEventQueue) return false;
        lastBonusSeq_ = m.seq;
        inBonus_[(bonusHead_ + bonusCount_) % kEventQueue] = m;
        ++bonusCount_;
        break;
    }
    case Msg::SandbagBreak: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        SandbagBreak m;
        if (!Decode(r, m) || m.seq == lastSandbagSeq_) return true;
        if (sandbagCount_ == kEventQueue) return false;
        lastSandbagSeq_ = m.seq;
        inSandbags_[(sandbagHead_ + sandbagCount_) % kEventQueue] = m;
        ++sandbagCount_;
        break;
    }
    case Msg::NpcGive: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        NpcGive m;
        // (asks, give and talk, are the client's, verdicts the host's: one from the wrong side is dropped)
        if (!Decode(r, m) || m.seq == lastGiveSeq_ || (m.kind != kGiveVerdict) != cfg_.host) return true;
        if (giveCount_ == kEventQueue) return false;
        lastGiveSeq_ = m.seq;
        inGives_[(giveHead_ + giveCount_) % kEventQueue] = m;
        ++giveCount_;
        break;
    }
    case Msg::Companion: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        CompanionCmd m;
        if (!Decode(r, m) || m.seq == lastCompanionSeq_) return true;
        lastCompanionSeq_ = m.seq;
        inCompanion_ = m;
        newCompanion_ = true;
        break;
    }
    case Msg::ZombieGone: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        ZombieGone m;
        if (!Decode(r, m)) return true;
        if (goneCount_ == kGoneQueue) return false;
        inGone_[(goneHead_ + goneCount_) % kGoneQueue] = m;
        ++goneCount_;
        break;
    }
    case Msg::TestScript: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        TestScript m;
        if (!Decode(r, m) || m.seq == lastScriptSeq_) return true;
        if (scriptCount_ == kScriptQueue) return false;
        lastScriptSeq_ = m.seq;
        inScripts_[(scriptHead_ + scriptCount_) % kScriptQueue] = m;
        ++scriptCount_;
        break;
    }
    case Msg::NetReport: {
        if (state_ != State::Connected || !cfg_.host) return true;  // the client reports the host's stream
        NetReport m;
        if (!Decode(r, m) || (lastReportSeq_ && static_cast<int32_t>(m.seq - lastReportSeq_) <= 0)) return true;  // (late)
        lastReportSeq_ = m.seq;
        inReport_ = m;
        newReport_ = true;
        break;
    }
    case Msg::Call: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        CallState m;
        if (!Decode(r, m) || m.seq == lastCallSeq_) return true;
        lastCallSeq_ = m.seq;
        inCall_ = m;
        newCall_ = true;
        break;
    }
    case Msg::HitClaim: {
        if (state_ != State::Connected || !inRelDelivery_ || !cfg_.host) return true;  // reliable, from the client only
        HitClaim m;
        if (!Decode(r, m) || m.seq == lastClaimSeq_) return true;
        if (claimCount_ == kClaimQueue) return false;
        lastClaimSeq_ = m.seq;
        inClaims_[(claimHead_ + claimCount_) % kClaimQueue] = m;
        ++claimCount_;
        break;
    }
    case Msg::HitFx: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's hits
        HitFxBatch m;
        if (!Decode(r, m)) return true;
        for (int i = 0; i < m.count; ++i) {
            if (hitFxCount_ == kHitFxQueue) {  // (visual only: the oldest goes)
                hitFxHead_ = (hitFxHead_ + 1) % kHitFxQueue;
                --hitFxCount_;
            }
            inHitFx_[(hitFxHead_ + hitFxCount_) % kHitFxQueue] = m.fx[i];
            ++hitFxCount_;
        }
        break;
    }
    case Msg::HoldPose: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's holds
        HoldPose m;
        if (!Decode(r, m) || (haveHoldPose_ && static_cast<int32_t>(m.time - inHoldPose_.time) <= 0)) return true;
        inHoldPose_ = m;
        newHoldPose_ = haveHoldPose_ = true;  // (an older one, reordered, is refused after a take too)
        break;
    }
    case Msg::PartnerHit: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        PartnerHit m;
        if (!Decode(r, m) || m.seq == lastPartnerHitSeq_) return true;
        if (partnerHitCount_ == kEventQueue) return false;
        lastPartnerHitSeq_ = m.seq;
        inPartnerHits_[(partnerHitHead_ + partnerHitCount_) % kEventQueue] = m;
        ++partnerHitCount_;
        break;
    }
    case Msg::TankHit: {
        if (state_ != State::Connected || !inRelDelivery_ || !cfg_.host) return true;  // reliable, from the client only
        TankHit m;
        if (!Decode(r, m) || m.seq == lastTankHitSeq_) return true;
        if (tankHitCount_ == kEventQueue) return false;
        lastTankHitSeq_ = m.seq;
        inTankHits_[(tankHitHead_ + tankHitCount_) % kEventQueue] = m;
        ++tankHitCount_;
        break;
    }
    case Msg::TankState: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's tank counts
        TankState m;
        if (Decode(r, m)) {
            inTank_ = m;
            newTank_ = true;
        }
        break;
    }
    case Msg::TankAttack: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        TankAttack m;
        if (!Decode(r, m) || m.seq == lastTankAttackSeq_) return true;
        if (tankAttackCount_ == kEventQueue) return false;
        lastTankAttackSeq_ = m.seq;
        inTankAttacks_[(tankAttackHead_ + tankAttackCount_) % kEventQueue] = m;
        ++tankAttackCount_;
        break;
    }
    case Msg::TankGun: {
        if (state_ != State::Connected) return true;
        TankGun m;
        if (Decode(r, m)) {
            inTankGun_ = m;
            newTankGun_ = true;
        }
        break;
    }
    case Msg::TankFx: {
        if (state_ != State::Connected) return true;
        TankFx m;
        if (!Decode(r, m)) return true;
        if (tankFxCount_ == kTankFxQueue) {  // (visual only: the oldest goes)
            tankFxHead_ = (tankFxHead_ + 1) % kTankFxQueue;
            --tankFxCount_;
        }
        inTankFx_[(tankFxHead_ + tankFxCount_) % kTankFxQueue] = m;
        ++tankFxCount_;
        break;
    }
    case Msg::UnitFire: {
        if (state_ != State::Connected || cfg_.host) return true;  // (the host's mercenaries only)
        UnitFire m;
        if (!Decode(r, m)) return true;
        if (unitFireCount_ == kUnitFireQueue) {  // (the counts are cumulative: the newest carry the oldest's rounds)
            unitFireHead_ = (unitFireHead_ + 1) % kUnitFireQueue;
            --unitFireCount_;
        }
        inUnitFire_[(unitFireHead_ + unitFireCount_) % kUnitFireQueue] = m;
        ++unitFireCount_;
        break;
    }
    case Msg::UnitThrow: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        UnitThrow m;
        if (!Decode(r, m) || m.seq == lastUnitThrowSeq_) return true;
        if (unitThrowCount_ == kEventQueue) return false;
        lastUnitThrowSeq_ = m.seq;
        inUnitThrow_[(unitThrowHead_ + unitThrowCount_) % kEventQueue] = m;
        ++unitThrowCount_;
        break;
    }
    case Msg::KentGrade: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        KentGrade m;
        if (!Decode(r, m)) return true;
        inKentGrade_ = m;  // (newest wins: the reliable channel keeps the host's order)
        newKentGrade_ = true;
        break;
    }
    case Msg::VehicleState: {
        if (state_ != State::Connected || !cfg_.host) return true;  // the client's drives only
        VehicleState m;
        if (!Decode(r, m)) return true;
        if (vehicleCount_ == kVehicleQueue) {
            if (inRelDelivery_) return false;  // (the last state of a ride waits: never dropped)
            // The oldest drive state goes. One that came reliably stays: it is acknowledged, nobody sends it again.
            int k = 0;
            while (k < vehicleCount_ && vehicleRel_[(vehicleHead_ + k) % kVehicleQueue]) ++k;
            if (k == vehicleCount_) return true;  // (all of them last states: this drive state goes)
            for (; k > 0; --k) {  // (the reliable ones before it move up one, in order)
                const int to = (vehicleHead_ + k) % kVehicleQueue, from = (vehicleHead_ + k - 1) % kVehicleQueue;
                inVehicles_[to] = inVehicles_[from];
                vehicleRel_[to] = vehicleRel_[from];
            }
            vehicleHead_ = (vehicleHead_ + 1) % kVehicleQueue;
            --vehicleCount_;
        }
        const int at = (vehicleHead_ + vehicleCount_++) % kVehicleQueue;
        inVehicles_[at] = m;
        vehicleRel_[at] = inRelDelivery_;
        break;
    }
    case Msg::SurvivorNotice: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, from the host only
        SurvivorNotice m;
        if (!Decode(r, m) || m.seq == lastNoticeSeq_) return true;
        if (noticeCount_ == kEventQueue) return false;
        lastNoticeSeq_ = m.seq;
        inNotices_[(noticeHead_ + noticeCount_) % kEventQueue] = m;
        ++noticeCount_;
        break;
    }
    case Msg::SurvivorSeen: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        SurvivorSeen m;
        if (!Decode(r, m)) return true;
        if (seenCount_ == kEventQueue) return false;
        inSeen_[(seenHead_ + seenCount_) % kEventQueue] = m;
        ++seenCount_;
        break;
    }
    case Msg::ItemPickup: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        ItemPickup m;
        if (!Decode(r, m) || m.seq == lastPickupSeq_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastPickupSeq_ = m.seq;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kPickup;
        e.pick = m;
        ++itemCount_;
        break;
    }
    case Msg::ItemMoved: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only (protocol 76: either way)
        ItemMoved m;
        if (!Decode(r, m) || m.seq == lastMovedSeq_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastMovedSeq_ = m.seq;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kMoved;
        e.moved = m;
        ++itemCount_;
        break;
    }
    case Msg::ItemBreak: {
        if (state_ != State::Connected || !inRelDelivery_) return true;  // reliable only
        ItemBreak m;
        if (!Decode(r, m) || m.seq == lastBreakSeq_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastBreakSeq_ = m.seq;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kBreak;
        e.brk = m;
        ++itemCount_;
        break;
    }
    case Msg::AppliancePut: {
        if (state_ != State::Connected || !inRelDelivery_ || !cfg_.host) return true;  // reliable, the client's only
        AppliancePut m;
        if (!Decode(r, m) || m.seq == lastAppPutSeq_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastAppPutSeq_ = m.seq;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kAppliancePut;
        e.put = m;
        ++itemCount_;
        break;
    }
    case Msg::ApplianceState: {
        if (state_ != State::Connected || !inRelDelivery_ || cfg_.host) return true;  // reliable, the host's only
        ApplianceState m;
        if (!Decode(r, m) || m.seq == lastAppStateSeq_) return true;
        if (itemCount_ == kEventQueue) return false;
        lastAppStateSeq_ = m.seq;
        ItemEvent& e = inItems_[(itemHead_ + itemCount_) % kEventQueue];
        e.kind = ItemEvent::kApplianceState;
        e.state = m;
        ++itemCount_;
        break;
    }
    case Msg::Stats: {
        if (state_ != State::Connected) return true;
        PlayerStats st;
        if (Decode(r, st)) {
            inStats_ = st;
            newStats_ = true;
        }
        break;
    }
    case Msg::Revive: {
        if (state_ != State::Connected) return true;
        Revive v;
        if (Decode(r, v) && v.id != lastReviveId_) {
            lastReviveId_ = v.id;
            inRevive_ = v;
            newRevive_ = true;
        }
        break;
    }
    case Msg::PlayerHit: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host deals the damage
        PlayerHit h;
        if (Decode(r, h)) {
            inHit_ = h;
            newHit_ = true;
        }
        break;
    }
    case Msg::ZombieSnap: {
        if (state_ != State::Connected || cfg_.host) return true;  // only the host's zombies count
        ZombieSnap snap;
        if (!Decode(r, snap)) return true;
        snapSeq_.Note(snap.seq);
        if (snapCount_ == kSnapQueue) {  // full: drop the oldest
            snapHead_ = (snapHead_ + 1) % kSnapQueue;
            --snapCount_;
            ++snapDropped_;
        }
        inSnaps_[(snapHead_ + snapCount_) % kSnapQueue] = snap;
        ++snapCount_;
        break;
    }
    default:
        break;
    }
    return true;
}

bool Session::Send(const Input& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const PlayerState& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const AreaChange& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const ZombieSnap& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const PlayerHit& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const Revive& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const ItemDrop& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const ItemMoved& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const ItemPickup& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const ItemBreak& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const AppliancePut& m)  // reliable (client)
{
    if (state_ != State::Connected || cfg_.host || AppliancePutProblem(m)) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const ApplianceState& m)  // reliable (host)
{
    if (state_ != State::Connected || !cfg_.host || ApplianceStateProblem(m)) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const PlayerStats& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const FlagSet& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::TakePP(PPAward* out)
{
    if (ppCount_ == 0) return false;
    *out = inPP_[ppHead_];
    ppHead_ = (ppHead_ + 1) % kEventQueue;
    --ppCount_;
    return true;
}

bool Session::TakeMessage(GameMessage* out)
{
    if (msgCount_ == 0) return false;
    *out = inMsgs_[msgHead_];
    msgHead_ = (msgHead_ + 1) % kEventQueue;
    --msgCount_;
    return true;
}

bool Session::TakeDoor(DoorUse* out)
{
    if (doorCount_ == 0) return false;
    *out = inDoors_[doorHead_];
    doorHead_ = (doorHead_ + 1) % kEventQueue;
    --doorCount_;
    return true;
}

bool Session::TakeEvent(StoryEvent* out)
{
    if (eventCount_ == 0) return false;
    *out = inEvents_[eventHead_];
    eventHead_ = (eventHead_ + 1) % kEventQueue;
    --eventCount_;
    return true;
}

bool Session::TakeFlagSet(FlagSet* out)
{
    if (flagSetCount_ == 0) return false;
    *out = inFlagSets_[flagSetHead_];
    flagSetHead_ = (flagSetHead_ + 1) % kFlagSetQueue;
    --flagSetCount_;
    return true;
}

bool Session::Send(const UnitSnap& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const WorldTick& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];  // (one size for every message: a WorldTick outgrew 16 bytes, 11-01)
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const FlagBank& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kFlagBytes + 8];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const NetReport& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const TankHit& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const HoldPose& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const PartnerHit& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const HitFxBatch& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const TankState& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const TankAttack& m)  // reliable
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::Send(const TankGun& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const TankFx& m)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const VehicleState& m, bool reliable)
{
    if (state_ != State::Connected) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && (reliable ? SendReliable(buf, w.size()) : SendSealed(buf, w.size()));
}

bool Session::TakeVehicleState(VehicleState* out)
{
    if (vehicleCount_ == 0) return false;
    *out = inVehicles_[vehicleHead_];
    vehicleHead_ = (vehicleHead_ + 1) % kVehicleQueue;
    --vehicleCount_;
    return true;
}

bool Session::TakeZombieGone(ZombieGone* out)
{
    if (goneCount_ == 0) return false;
    *out = inGone_[goneHead_];
    goneHead_ = (goneHead_ + 1) % kGoneQueue;
    --goneCount_;
    return true;
}

bool Session::TakeTestScript(TestScript* out)
{
    if (scriptCount_ == 0) return false;
    *out = inScripts_[scriptHead_];
    scriptHead_ = (scriptHead_ + 1) % kScriptQueue;
    --scriptCount_;
    return true;
}

bool Session::TakeNetReport(NetReport* out)
{
    if (!newReport_) return false;
    *out = inReport_;
    newReport_ = false;
    return true;
}

LinkWindow Session::TakeLinkWindow()
{
    LinkWindow w;
    w.sealedRecv = winRecv_;
    w.sealedLost = winLost_ > 0 ? static_cast<uint32_t>(winLost_ < 0xFFFFFFFF ? winLost_ : 0xFFFFFFFF) : 0;
    snapSeq_.TakeWindow(&w.snapRecv, &w.snapGaps, &w.snapLate, &w.snapDup);
    w.snapDropped = snapDropped_;
    winRecv_ = 0;
    winLost_ = 0;
    snapDropped_ = 0;
    return w;
}

bool Session::TakeFlags(FlagBank* out)
{
    if (!newFlags_) return false;
    *out = inFlags_;
    newFlags_ = false;
    return true;
}

bool Session::TakeWorld(WorldTick* out)
{
    if (!newWorld_) return false;
    *out = inWorld_;
    newWorld_ = false;
    return true;
}

bool Session::TakeHit(PlayerHit* out)
{
    if (!newHit_) return false;
    *out = inHit_;
    newHit_ = false;
    return true;
}

bool Session::TakeUnits(UnitSnap* out)
{
    if (unitCount_ == 0) return false;
    *out = inUnits_[unitHead_];
    unitHead_ = (unitHead_ + 1) % kUnitQueue;
    --unitCount_;
    return true;
}

bool Session::TakeItemEvent(ItemEvent* out)
{
    if (itemCount_ == 0) return false;
    *out = inItems_[itemHead_];
    itemHead_ = (itemHead_ + 1) % kEventQueue;
    --itemCount_;
    return true;
}

bool Session::TakeSurvivors(Survivors* out)
{
    if (survCount_ == 0) return false;
    *out = inSurv_[survHead_];
    survHead_ = (survHead_ + 1) % 16;
    --survCount_;
    return true;
}

bool Session::TakeEscortScene(EscortScene* out)
{
    if (!newEscort_) return false;
    *out = inEscort_;
    newEscort_ = false;
    return true;
}

bool Session::TakeScreenOpen(ScreenOpen* out)
{
    if (screenCount_ == 0) return false;
    *out = inScreens_[screenHead_];
    screenHead_ = (screenHead_ + 1) % kEventQueue;
    --screenCount_;
    return true;
}

bool Session::TakeGrab(Grab* out)
{
    if (grabCount_ == 0) return false;
    *out = inGrabs_[grabHead_];
    grabHead_ = (grabHead_ + 1) % kEventQueue;
    --grabCount_;
    return true;
}

bool Session::TakeLogLines(LogLines* out)
{
    if (logCount_ == 0) return false;
    *out = inLog_[logHead_];
    logHead_ = (logHead_ + 1) % kLogQueue;
    --logCount_;
    return true;
}

bool Session::TakeKillCredit(KillCredit* out)
{
    if (killCount_ == 0) return false;
    *out = inKills_[killHead_];
    killHead_ = (killHead_ + 1) % kEventQueue;
    --killCount_;
    return true;
}

bool Session::TakeStoryTake(StoryTake* out)
{
    if (storyCount_ == 0) return false;
    *out = inStories_[storyHead_];
    storyHead_ = (storyHead_ + 1) % kEventQueue;
    --storyCount_;
    return true;
}

bool Session::TakeQueenCount(QueenCount* out)
{
    if (queenCount_ == 0) return false;
    *out = inQueens_[queenHead_];
    queenHead_ = (queenHead_ + 1) % kEventQueue;
    --queenCount_;
    return true;
}

bool Session::TakeQueenTake(QueenTake* out)
{
    if (queenTakeCount_ == 0) return false;
    *out = inQueenTakes_[queenTakeHead_];
    queenTakeHead_ = (queenTakeHead_ + 1) % kEventQueue;
    --queenTakeCount_;
    return true;
}

bool Session::TakeBonusPaid(BonusPaid* out)
{
    if (bonusCount_ == 0) return false;
    *out = inBonus_[bonusHead_];
    bonusHead_ = (bonusHead_ + 1) % kEventQueue;
    --bonusCount_;
    return true;
}

bool Session::TakeSandbagBreak(SandbagBreak* out)
{
    if (sandbagCount_ == 0) return false;
    *out = inSandbags_[sandbagHead_];
    sandbagHead_ = (sandbagHead_ + 1) % kEventQueue;
    --sandbagCount_;
    return true;
}

bool Session::TakeNpcGive(NpcGive* out)
{
    if (giveCount_ == 0) return false;
    *out = inGives_[giveHead_];
    giveHead_ = (giveHead_ + 1) % kEventQueue;
    --giveCount_;
    return true;
}

bool Session::TakeCall(CallState* out)
{
    if (!newCall_) return false;
    *out = inCall_;
    newCall_ = false;
    return true;
}

bool Session::TakeHitClaim(HitClaim* out)
{
    if (claimCount_ == 0) return false;
    *out = inClaims_[claimHead_];
    claimHead_ = (claimHead_ + 1) % kClaimQueue;
    --claimCount_;
    return true;
}

bool Session::TakeTankHit(TankHit* out)
{
    if (tankHitCount_ == 0) return false;
    *out = inTankHits_[tankHitHead_];
    tankHitHead_ = (tankHitHead_ + 1) % kEventQueue;
    --tankHitCount_;
    return true;
}

bool Session::TakeHitFx(HitFx* out)
{
    if (hitFxCount_ == 0) return false;
    *out = inHitFx_[hitFxHead_];
    hitFxHead_ = (hitFxHead_ + 1) % kHitFxQueue;
    --hitFxCount_;
    return true;
}

bool Session::TakeHoldPose(HoldPose* out)
{
    if (!newHoldPose_) return false;
    *out = inHoldPose_;
    newHoldPose_ = false;
    return true;
}

bool Session::TakePartnerHit(PartnerHit* out)
{
    if (partnerHitCount_ == 0) return false;
    *out = inPartnerHits_[partnerHitHead_];
    partnerHitHead_ = (partnerHitHead_ + 1) % kEventQueue;
    --partnerHitCount_;
    return true;
}

bool Session::TakeTankGun(TankGun* out)
{
    if (!newTankGun_) return false;
    *out = inTankGun_;
    newTankGun_ = false;
    return true;
}

bool Session::Send(const UnitFire& m)
{
    if (state_ != State::Connected || !cfg_.host) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendSealed(buf, w.size());
}

bool Session::Send(const UnitThrow& m)  // reliable (host)
{
    if (state_ != State::Connected || !cfg_.host || UnitThrowProblem(m)) return false;
    uint8_t buf[kMaxPayload];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::TakeUnitThrow(UnitThrow* out)
{
    if (unitThrowCount_ == 0) return false;
    *out = inUnitThrow_[unitThrowHead_];
    unitThrowHead_ = (unitThrowHead_ + 1) % kEventQueue;
    --unitThrowCount_;
    return true;
}

bool Session::Send(const KentGrade& m)  // reliable (host)
{
    if (state_ != State::Connected || !cfg_.host || KentGradeProblem(m)) return false;
    uint8_t buf[16];
    Writer w(buf, sizeof(buf));
    Encode(w, m);
    return w.ok() && SendReliable(buf, w.size());
}

bool Session::TakeKentGrade(KentGrade* out)
{
    if (!newKentGrade_) return false;
    *out = inKentGrade_;
    newKentGrade_ = false;
    return true;
}

bool Session::TakeUnitFire(UnitFire* out)
{
    if (unitFireCount_ == 0) return false;
    *out = inUnitFire_[unitFireHead_];
    unitFireHead_ = (unitFireHead_ + 1) % kUnitFireQueue;
    --unitFireCount_;
    return true;
}

bool Session::TakeTankFx(TankFx* out)
{
    if (tankFxCount_ == 0) return false;
    *out = inTankFx_[tankFxHead_];
    tankFxHead_ = (tankFxHead_ + 1) % kTankFxQueue;
    --tankFxCount_;
    return true;
}

bool Session::TakeTankAttack(TankAttack* out)
{
    if (tankAttackCount_ == 0) return false;
    *out = inTankAttacks_[tankAttackHead_];
    tankAttackHead_ = (tankAttackHead_ + 1) % kEventQueue;
    --tankAttackCount_;
    return true;
}

bool Session::TakeTankState(TankState* out)
{
    if (!newTank_) return false;
    *out = inTank_;
    newTank_ = false;
    return true;
}

bool Session::TakeSurvivorNotice(SurvivorNotice* out)
{
    if (noticeCount_ == 0) return false;
    *out = inNotices_[noticeHead_];
    noticeHead_ = (noticeHead_ + 1) % kEventQueue;
    --noticeCount_;
    return true;
}

bool Session::TakeSurvivorSeen(SurvivorSeen* out)
{
    if (seenCount_ == 0) return false;
    *out = inSeen_[seenHead_];
    seenHead_ = (seenHead_ + 1) % kEventQueue;
    --seenCount_;
    return true;
}

bool Session::TakeCompanion(CompanionCmd* out)
{
    if (!newCompanion_) return false;
    *out = inCompanion_;
    newCompanion_ = false;
    return true;
}

bool Session::TakeStats(PlayerStats* out)
{
    if (!newStats_) return false;
    *out = inStats_;
    newStats_ = false;
    return true;
}

bool Session::TakeRevive(Revive* out)
{
    if (!newRevive_) return false;
    *out = inRevive_;
    newRevive_ = false;
    return true;
}

bool Session::TakeZombies(ZombieSnap* out)
{
    if (snapCount_ == 0) return false;
    *out = inSnaps_[snapHead_];
    snapHead_ = (snapHead_ + 1) % kSnapQueue;
    --snapCount_;
    return true;
}

bool Session::TakeInput(Input* out)
{
    if (!inputCount_) return false;
    *out = inInputs_[inputHead_];
    inputHead_ = (inputHead_ + 1) % kInputQueue;
    --inputCount_;
    return true;
}

bool Session::TakeState(PlayerState* out)
{
    if (!stateCount_) return false;
    *out = inStates_[stateHead_];
    stateHead_ = (stateHead_ + 1) % kStateQueue;
    --stateCount_;
    return true;
}

bool Session::TakeArea(AreaChange* out)
{
    if (!newArea_) return false;
    *out = inArea_;
    newArea_ = false;
    return true;
}

}  // namespace net

namespace net {

bool Session::TakeDigest(Digest* out)
{
    if (!newDigest_) return false;
    *out = inDigest_;
    newDigest_ = false;
    return true;
}

bool Session::TakeRoster(Roster* out)
{
    if (!rosterCount_) return false;
    *out = inRosters_[rosterHead_];
    rosterHead_ = (rosterHead_ + 1) % kRosterQueue;
    --rosterCount_;
    return true;
}

}  // namespace net
