// DRCoop wire format: bounds-checked reader/writer and the message set.
//
// Network data is untrusted: readers never read past the buffer, counts and values are range-checked,
// and Decode() returns false on anything malformed (the packet is then dropped).
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <initializer_list>

namespace net {

constexpr uint32_t kMagic           = 0x31435244;  // "DRC1" little endian
constexpr uint16_t kProtocolVersion = 79;  // 60:ItemBreak kBreakQueen; 61: PlayerState carryId, StoryEvent zone;
                                           // 62: ItemBreak kBreakShow, kBreakThrow; PlayerState wpAt / wpSeq /
                                           // wpPoint / callAt (the survivors' waypoint); CallState cut;
                                           // ZombieEntry burst (kZombieHasBurst); HitFx, ZombieEntry hand;
                                           // 63: PlayerState.shots (was aimShots) counts hip shots too;
                                           // 64: ItemDrop kind / start / kick (container contents fall in both games);
                                           //     DoorUse.kind (automatic doors); ItemPickup start / startBy / unit;
                                           //     PlayerState.rejoin (a guest rejoins from its game-over menu);
                                           //     TankGun (the Overtime jeep's gunner)
                                           // 65: PlayerState startSeq / startCount / starts (the start ring: the
                                           //     sender's action starts of the last second by serial, step 6a)
                                           // 66: TankState v2 (the host's stamp, the rail, 20 Hz); TankAttack (the
                                           //     host's tank attacks, for the guest's tank to make)
                                           // 67: TankGun.shots (the partner's gun fires here); TankFx (each game's
                                           //     own hits on its tank, shown on the other's)
                                           // 68: UnitFire (the host's mercenaries' rounds, fired by the guest's copies)
                                           // 69: AppliancePut, ApplianceState (the blender's slots, host-arbitrated)
                                           // 70: UnitThrow (the host's Carlitos' grenades: release and blast)
                                           // 71: PlayerState rayCount / rays (the sender's Frank's shells' start
                                           //     and flight per shot, for P2's replayed shells to fly the same)
                                           // 72: KentGrade (the host's Kent photo grade numbers, for the guest's step)
                                           // 73: AppliancePut / ApplianceState class 1 (the microwave: whose food
                                           //     it holds and its mode; the host refuses a clash)
                                           // 74: item layout (ILA2) rotations are the drawn ones (matrix rows),
                                           //     which the guest compares with its own to rebuild carts' bodies;
                                           //     PlayerState.putDowns (the sender's put-down let-gos)
                                           // 75: ItemMoved (a cart or mower the host's world moved with no event
                                           //     telling it, at rest: the guest moves its copy there)
                                           // 76: ItemMoved from the guest too (its own Frank's hit moved its copy);
                                           //     P2's hits never move a cart or mower in either game
                                           // 77: QueenTake (a loose wasp queen taken: the twin goes in the other
                                           //     game; ties are the host's); BonusPaid (a one-time PP bonus
                                           //     paid: the partner's Frank gets it too); SandbagBreak (a sandbag
                                           //     broke here: the partner's breaks too)
                                           // 78: NpcGive (the guest's give of a held item to a character the host
                                           //     runs: the host's game performs it with P2 and says taken or not);
                                           //     Survivors.requests (the host's open security-room requests);
                                           //     SurvivorNotice kinds 4 / 8 (a request failed / done, no name);
                                           //     Grab state 3 + escape (the guest's escape from a zombie's hold:
                                           //     the host's game plays the same escape with P2);
                                           //     UnitEntry flags / hand (a unit's hand item and whether it is in
                                           //     his own hand); UnitThrow cls kThrowDynamite (a cultist's blast);
                                           //     an empty UnitSnap (count 0: the host lists no unit in its area);
                                           //     UnitThrow cls kThrowCarcass, events kThrowAttach / kThrowRest
                                           //     (Larry's carcass); UnitSnap partial (count bit 7, then left
                                           //     and leftWhy: units the host's snapshots leave out); UnitEntry
                                           //     flag kUnitPropOn (Steven's cart on his hands); WorldTick setup
                                           //     area / serial / rows / current / age (the host's story setup walk);
                                           //     PlayerState unseen (host enemies the guest shows no copy of)
                                           // 79: SurvivorRec bits (record +0x50: a record the guest lacks is made
                                           //     with the host's); NpcGive kind kTalkAsk (the guest's talk press:
                                           //     the character its game chose, for P2's); a join pull's or
                                           //     catch-up's AreaChange is the host's own position (was 80 cm aside)
constexpr size_t   kMaxPacket     = 1200;        // fits any path MTU after UDP/IP headers
constexpr size_t   kHeaderSize      = 16;          // magic, version, type, flags, seq (u64)
constexpr size_t   kTagSize         = 16;          // AES-GCM tag
constexpr size_t   kMaxPayload      = kMaxPacket - kHeaderSize - kTagSize;

// ---------------------------------------------------------------------------------------------
// Little-endian writer into a fixed buffer. Overflow sets `ok = false` and writes nothing more.

class Writer {
public:
    Writer(uint8_t* buf, size_t cap) : buf_(buf), cap_(cap) {}
    void u8(uint8_t v) { put(&v, 1); }
    void u16(uint16_t v) { uint8_t b[2] = {uint8_t(v), uint8_t(v >> 8)}; put(b, 2); }
    void u32(uint32_t v) { uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}; put(b, 4); }
    void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
    void i16(int16_t v) { u16(uint16_t(v)); }
    void i32(int32_t v) { u32(uint32_t(v)); }
    void f32(float v) { uint32_t u; memcpy(&u, &v, 4); u32(u); }
    void bytes(const void* p, size_t n) { put(p, n); }
    size_t size() const { return len_; }
    bool ok() const { return ok_; }

private:
    void put(const void* p, size_t n)
    {
        if (!ok_ || n > cap_ - len_) { ok_ = false; return; }
        memcpy(buf_ + len_, p, n);
        len_ += n;
    }
    uint8_t* buf_;
    size_t   cap_;
    size_t   len_ = 0;
    bool     ok_  = true;
};

// Little-endian reader over untrusted bytes. Any read past the end sets `ok = false` and returns 0.
class Reader {
public:
    Reader(const uint8_t* buf, size_t len) : buf_(buf), len_(len) {}
    uint8_t u8() { uint8_t b[1] = {0}; get(b, 1); return b[0]; }
    uint16_t u16() { uint8_t b[2] = {0, 0}; get(b, 2); return uint16_t(b[0] | (b[1] << 8)); }
    uint32_t u32()
    {
        uint8_t b[4] = {0, 0, 0, 0};
        get(b, 4);
        return uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
    }
    uint64_t u64() { uint64_t lo = u32(); return lo | (uint64_t(u32()) << 32); }
    int16_t i16() { return int16_t(u16()); }
    int32_t i32() { return int32_t(u32()); }
    float f32() { uint32_t u = u32(); float f; memcpy(&f, &u, 4); return f; }
    void bytes(void* p, size_t n) { if (!get(p, n)) memset(p, 0, n); }
    bool ok() const { return ok_; }
    bool done() const { return ok_ && pos_ == len_; }  // all read, no trailing bytes

private:
    bool get(void* p, size_t n)
    {
        if (!ok_ || n > len_ - pos_) { ok_ = false; return false; }
        memcpy(p, buf_ + pos_, n);
        pos_ += n;
        return true;
    }
    const uint8_t* buf_;
    size_t         len_;
    size_t         pos_ = 0;
    bool           ok_  = true;
};

// ---------------------------------------------------------------------------------------------
// Messages: a type byte, then fixed-size fields.

enum class Msg : uint8_t {
    // handshake (Hello/Challenge/Deny in the clear, the rest sealed)
    Hello = 1, Challenge = 2, Auth = 3, Welcome = 4, Deny = 5,
    // session
    Ping = 10, Pong = 11, Bye = 12,
    Rel = 13,          // reliable ordered channel: u32 sequence, then one gameplay or blob message
    RelAck = 14,       // u32 all received up to here, u32 bits: the next 32 after it received
    BlobChunk = 15,    // (reliable only) a piece of a large transfer: id, total size, offset, bytes
    ByeAck = 16,       // the Bye arrived (the leaver waits for it before closing)
    // gameplay
    Input = 20,        // a player's input for one frame
    PlayerState = 21,  // a player's position, health, item in hand
    AreaChange = 22,   // an exit a player took
    ZombieSnap = 23,   // host: zombie states by list slot
    PlayerHit = 24,    // host: damage total dealt to the client's Frank
    WorldTick = 25,    // host: game clock
    Flags = 26,        // host: event/story flag bank
    Revive = 27,       // either: I fed food to your downed Frank
    Units = 28,        // host: psychopath and survivor states
    FlagSet = 29,      // client: a story flag its game changed (the host applies it)
    Stats = 30,        // either: my Frank's growth stats, for the partner's copy of him
    ItemDrop = 31,     // either: an item my Frank dropped or threw now lies here
    Digest = 32,       // host (reliable, 1 Hz): fingerprint of its world at one moment, for the desync check
    Roster = 33,       // host (reliable, 1 Hz): every zombie at that moment (in parts)
    StoryEvent = 34,   // (reliable) host: a story event started; client: its game asked for one
    DoorUse = 35,      // (reliable) either: my Frank swung this door (open or shut)
    GameMessage = 36,  // (reliable) host: a line an NPC or psychopath said (sMessage), for the client to show
    PPAward = 37,      // (reliable) host: PP its game gave for a survivor, for the client's Frank too
    ItemPickup = 38,   // (reliable) either: my Frank picked this item up from the ground here
    Survivors = 39,    // (reliable) host: part of its NPC manager's survivor table, for the guest's to mirror
    EscortScene = 40,  // (reliable) host: its survivors-rescued scene started (scene 0xC), for the guest to play too
    ScreenOpen = 41,   // (reliable) either: my game opened a pop-up screen (a case file ...), for the partner's to show too
    Companion = 42,    // (reliable) host: [Test] the test guest's autopilot on or off (hotkey T)
    SurvivorNotice = 43,  // (reliable) host: a survivor banner ("<name> has joined") its game queued
    Call = 44,         // (reliable) host: its transceiver call state; guest: "I answered"
    HitClaim = 45,     // (reliable) client: my Frank hit this host zombie or psychopath in my game (its hit record)
    StoryTake = 46,    // (reliable) either: my Frank took this story object, for the partner's game to take its own
    Grab = 47,         // (reliable) host: a zombie holds the partner's Frank here, or let go; guest: my Frank broke free
    KillCredit = 48,   // (reliable) host: the partner's Frank killed this zombie here; its game counts the kill
    LogLines = 49,     // (reliable) client, [Test] SendLog: new lines of its DRCoop.log, for the host's partner log
    TestScript = 50,   // (reliable) host, [Test]: autopilot steps for the test guest (Companion=1) to run
    ZombieGone = 52,   // (reliable) host: zombie lives that ended (left its list), for the guest to remove at once
    NetReport = 51,    // client (1 Hz): how the host's stream reached it (loss, queue drops, snapshot numbers, lateness)
    SurvivorSeen = 53, // (reliable) either: my player saw this survivor for the first time (his first-sighting test passed)
    ItemBreak = 54,    // (reliable) host: an item of the area broke here; guest: my Frank broke this one (a claim)
    TankHit = 55,      // (reliable) client: my Frank's hits on the Overtime tank in my game, for the host's tank to take
    TankState = 56,    // host (20 Hz while its Overtime tank moves): the tank's vital, parts and rail, for the client's
    VehicleState = 57, // client (20 Hz while its Frank drives one of the host's vehicles; reliable when he gets out)
    PartnerHit = 58,   // (reliable) host: a hit its game dealt the client's Frank (P2 there), for the client's to react
    HoldPose = 59,     // host (up to 30 Hz): P2's pose while the client's game replays a psychopath's hold on its Frank
    QueenCount = 60,   // (reliable) either: my Frank gave Isabela a wasp queen; host: her count in its game (Overtime)
    HitFx = 61,        // host: its own Frank's hit on a zombie or psychopath, for the client's copy to play the hit effect
    TankGun = 62,      // either (20 Hz while its Frank mans the Overtime jeep's gun): his gun's aim, for the partner's game
    TankAttack = 63,   // (reliable) host: its Overtime tank started an attack, fired or flinched, launched a drone
    TankFx = 64,       // either (20 Hz while any wait): its own rounds' hits on its Overtime tank, shown on the partner's
    UnitFire = 65,     // host (up to 20 Hz while any fire): its mercenaries' rounds, for the guest's copies to fire them
    AppliancePut = 66,    // (reliable) client: my Frank put an ingredient in this blender, or food in this microwave
    ApplianceState = 67,  // (reliable) host: its blender's slots and phase (or its microwave's food and mode), and the
                          // client's last put it handled
    UnitThrow = 68,       // (reliable) host: a synced unit's grenade left its hand or blew, for the guest to show
    KentGrade = 69,       // (reliable) host: the score and genre its Kent photo grade step reads, for the guest's to use
    ItemMoved = 70,       // (reliable) host: a cart or mower its world moved with no event telling it now rests here;
                          // guest (76): one its own Frank's hit moved
    QueenTake = 71,       // (reliable) either: my Frank took a loose wasp queen here; host: your take lost the tie
    BonusPaid = 72,       // (reliable) either: my game paid my Frank a one-time PP bonus; yours gets it too
    SandbagBreak = 73,    // (reliable) either: a sandbag broke in my game (my Frank's or a zombie's hit); yours too
    NpcGive = 74,         // (reliable) client: my Frank gives his hand item to this character of yours; host: taken or not
};

constexpr size_t kNonceSize = 16;

// A player's input as game actions (device and binding independent): bit a = action a held (IsOn),
// plus sticks. 64 bits suffice: actions 0x40-0x42 duplicate others, and 0x43 (walk) is in the stick value.
constexpr int kActionCount = 64;
struct PadState {
    uint64_t actions = 0;
    int16_t  lx = 0, ly = 0, rx = 0, ry = 0;
    uint8_t  lt = 0, rt = 0;
};

struct Hello {
    uint16_t protocol = kProtocolVersion;
    uint32_t modVersion = 0;
    uint32_t exeBuildHash = 0;     // hash of the game build string; must match
    uint8_t  nonce[kNonceSize] = {};
};

struct Challenge {
    uint8_t salt[kNonceSize] = {};
    uint8_t nonce[kNonceSize] = {};
    uint8_t clientNonce[kNonceSize] = {};  // the Hello's nonce it answers (a late Hello of an earlier attempt is not ours)
};

struct Auth {                      // sealed with the password key (proves the password)
    uint8_t clientNonce[kNonceSize] = {};
    uint8_t hostNonce[kNonceSize] = {};
};

struct Welcome {
    uint32_t hostArea = 0;
    uint8_t  playerSlot = 1;       // the client's player number
};

enum class DenyReason : uint8_t { Version = 1, Build = 2, Busy = 3, BadAuth = 4 };

struct Ping { uint32_t time = 0; };
struct Pong {
    uint32_t time = 0;      // the ping's time, echoed
    uint32_t peerTime = 0;  // the answering side's clock when it answered
};

// Reliable channel limits: a reliable message is one gameplay or blob message of at most kMaxRelMsg bytes.
constexpr size_t   kMaxRelMsg   = kMaxPayload - 5;   // after the Rel type byte and sequence
constexpr uint32_t kRelWindow   = 256;               // messages in flight (and the receive reorder range)
constexpr size_t   kBlobChunk   = kMaxRelMsg - 15;   // BlobChunk header: type, id, total, offset, length
constexpr uint32_t kMaxBlob     = 2u << 20;          // 2 MB (a save image is 0x63380 bytes)
struct BlobChunk {
    uint32_t id = 0;        // nonzero; a new id starts a new transfer
    uint32_t total = 0;     // whole size, <= kMaxBlob
    uint32_t offset = 0;
    uint16_t len = 0;
    const uint8_t* data = nullptr;  // points into the packet (decode) or the source (encode)
};

struct Input {
    uint32_t frame = 0;
    uint32_t time = 0;             // the sender's clock (GetTickCount)
    uint8_t  player = 0;           // 0 = host, 1 = client
    PadState pad;
};

constexpr uint8_t kStateHasTransform = 1;  // pos/quat valid (the test bot sends area only)
constexpr uint8_t kStateDowned = 2;        // down, waiting for a revive
constexpr uint8_t kStateDead = 4;          // bled out: the game's own death is running
constexpr uint8_t kStateRestrained = 8;    // in a one-Frank scene (Day 5 handcuffs): hidden in the partner's game
constexpr uint8_t kStateLoaded = 16;       // its area is loaded (gameplay, or holding at the loading barrier)
constexpr uint8_t kStateCutscene = 32;     // a story event (cutscene) is playing
constexpr uint8_t kStateSkipVote = 64;     // in a cutscene: this player pressed skip (both must, to skip)
constexpr uint8_t kStatePaused = 128;      // in the pause menu: the partner's game holds its world too
constexpr uint16_t kAreaTitle = 0xFFFF;    // PlayerState.area: the sender is at its title (no Frank; 1 Hz)

constexpr float kNoCamera = -1000.0f;  // PlayerState.camYaw: no camera sent

// Protocol 65: one action start of the sender's Frank in its state's start ring (animation step 6a: the receiver only
// measures with it; drcoop rules::StartRing). 12 bytes.
constexpr uint32_t kMaxStartEntries = 8;   // a state's ring: the last second's starts, at most 8 (rules::kStartRingCap)
constexpr uint8_t  kStartActions = 64;     // an action below it (rules::kStartActions)
constexpr uint8_t  kStartEnded = 8;        // flags: 1 a re-pick, 2 his state diff showed it, 4 only a runner look saw it,
constexpr uint8_t  kStartFlagsAll = 0x0F;  //        8 it ended before it was told (rules::kStartRepick ...)
constexpr uint16_t kMaxStartAgeMs = 2000;
struct StartEntry {
    uint8_t  mode = 0, action = 0;  // his rno's (mode 3: the hold kind)
    uint8_t  cause = 0;             // his presses within 150 ms before it (rules::kStartCauseIds: a bit each)
    uint8_t  flags = 0;
    uint16_t item = 0xFFFF;         // his hand item then (0xFFFF: none)
    uint16_t motion = 0xFFFF;       // layer 0 at the first exit look it ran at (0xFFFF: none seen)
    uint16_t ageMs = 0;             // it began this long before the state's time (oldest first: never more than before)
    uint16_t lenMs = 0;             // with kStartEnded, how long it ran (at most ageMs); else 0
};

// Protocol 71: one shell of the sender's Frank's shot as his game launched it (start +0x40 and flight +0xFA0 at its
// first move; drcoop rules::ShotRayRing), so the partner's copy of that shot (P2) flies the same ray and makes its bullet
// hole where his did. Serial: the shot's PlayerState.shots value; index: the shell's place in the shot (the shotgun's
// pellets 0-8). A state carries the newest rays of the last second, oldest first (each goes in many states), at most
// kMaxShotRays; older ones are left out (the partner's copy then flies its own ray). 28 bytes.
constexpr uint32_t kMaxShotRays = 12;
constexpr uint8_t  kMaxShotRayIndex = 16;     // the index is below it (rules::kShotRayPellets)
constexpr uint8_t  kShotRayAimed = 1;         // flags: an aimed shell (+0x1412: its range is the aimed one)
constexpr uint8_t  kShotRayFlagsAll = 0x01;
constexpr uint16_t kMaxShotRayLag = 64;       // the serial is one of the state's last 64 shots (shots - serial < 64)
constexpr float    kMaxShotRayReach = 2000.0f;    // cm: the start is within 20 m of the sender's Frank
constexpr float    kMaxShotRaySpeed = 20000.0f;   // cm a frame: the flight is shorter (the fastest round flies 750)
struct ShotRay {
    uint16_t serial = 0;
    uint8_t  index = 0;
    uint8_t  flags = 0;
    float    start[3] = {};
    float    flight[3] = {};
};

constexpr uint32_t kMaxUnseen = 8;  // PlayerState.unseen
struct PlayerState {
    uint32_t frame = 0;
    uint32_t time = 0;             // the sender's clock (GetTickCount)
    uint8_t  player = 0;
    bool     photo = false;        // with kStatePaused: the pause is a photo's freeze, not a menu (bit 7 of the
                                   // player byte on the wire: all 8 flag bits are taken)
    uint8_t  flags = kStateHasTransform;
    uint16_t area = 0;             // current area number
    float    pos[3] = {};
    float    quat[4] = {};
    int32_t  vital = 0, vitalMax = 0;
    uint16_t heldItem = 0xFFFF;    // item id in hand, 0xFFFF = none
    // Animation, so the partner's copy plays the same one: layer-0 motion id (0xFFFF = none), its frame, and the
    // behaviour state (+0x24: mode, action, step, sub-step).
    uint16_t motion = 0xFFFF;
    float    motionFrame = 0.0f;       // sent in quarter frames
    uint32_t rno = 0;
    // The sender's camera (uBaseCamera: eye +0x40, look-at +0x60, pitch +0x128, yaw +0x12C): the partner's copy reads
    // the replayed sticks relative to it. camYaw kNoCamera = none.
    float    camEye[3] = {}, camAt[3] = {};
    float    camPitch = 0.0f, camYaw = -1000.0f;  // kNoCamera
    // Motion layers 1 and 2 (upper body: aiming a gun or the camera, carrying): id (0xFFFF = none) and frame.
    uint16_t upper[2] = {0xFFFF, 0xFFFF};
    float    upperFrame[2] = {};
    // Protocol 55: the vehicle the sender's Frank rides (player action 37), as the host's unit id (UnitSnap) and its
    // generation (0 = none or one the host has no id for), and the Frank's pose in the vehicle's frame (cm, and a
    // rotation), so the receiver seats P2 in its copy.
    uint16_t rideId = 0;
    uint8_t  rideGen = 0;
    float    ridePos[3] = {};
    float    rideQuat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    // Protocol 56: the sender's test god mode is on (bit 6 of the player byte; the host's P2 then takes no hits), and
    // the newest PartnerHit the client's game has acted on (its Frank's update took the record, or it was dropped).
    bool     testGod = false;
    uint32_t hitAck = 0;
    // The sender's Frank's shots so far (wrapping), aimed and, from protocol 63, hip (56-62: aimed only): the partner's
    // copy fires one for each new one, from whichever of its shot steps comes first.
    uint16_t shots = 0;
    // Protocol 57: with rideId, 0 = the sender drives it (and rideRiders survivors sit in its seats, his vehicle's
    // +0x3264), 1-4 = he sits in passenger seat rideSeat - 1 of it (ridePos/rideQuat his place there).
    uint8_t  rideSeat = 0;
    uint8_t  rideRiders = 0;
    // Protocol 61: the survivor the sender's Frank carries on his back or shoulder (a hold group of kind 8 or 9 with him
    // as unit A), as the host's unit id (UnitSnap) and its generation; 0 = none, or one the host has no id for.
    uint16_t carryId = 0;
    uint8_t  carryGen = 0;
    // Protocol 62: the sender's Frank's survivor waypoint, made in the sender's game only: when it was set (the host's
    // clock, stamped once by the setter; 0 = none now), a count of the markers his game made (a new one each, also
    // within one press), and the exact point his game passed to the make (0x1401F8390). callAt: his latest plain
    // "follow me" call with survivors following (the host's clock; 0 = none). The receiver puts P2's marker there.
    uint32_t wpAt = 0;
    uint8_t  wpSeq = 0;
    float    wpPoint[3] = {};
    uint32_t callAt = 0;
    // Protocol 64: with kAreaTitle only, the sender is at its own game-over menu while the host's world goes on, and asks
    // to rejoin it (kRejoinAsk: the host's game as it is now, wanted) or holds the host's game for its LOAD GAME
    // (kRejoinHold). 0 in every other state.
    uint8_t  rejoin = 0;
    // Protocol 65: the start ring, oldest first; startSeq is the newest start's serial (wrapping), so starts[i] is
    // serial startSeq - (startCount - 1 - i). A state with no Frank carries the serial only; a title state none.
    uint8_t    startSeq = 0;
    uint8_t    startCount = 0;
    StartEntry starts[kMaxStartEntries];
    // Protocol 71: the shot rays (ShotRay), oldest first; a state with no Frank or at the title carries none.
    uint8_t rayCount = 0;
    ShotRay rays[kMaxShotRays];
    // Protocol 74: how many times the sender's Frank's put-down (player mode 0 action 13) let his hand item go into
    // the world (wrapping): the receiver tells a put-down whose next inventory item has the same id by it.
    uint8_t putDowns = 0;
    // Protocol 78: the host's zombies (id) and units (id | 0x8000) near the client's Frank that its screen shows no
    // copy of where they act (rules::HostEnemyUnseen), nearest first; the host keeps them off P2. Client only; a title
    // state carries none.
    uint8_t  unseenCount = 0;
    uint16_t unseen[kMaxUnseen] = {};
};
constexpr uint8_t kRejoinAsk = 1, kRejoinHold = 2;
constexpr float   kMaxRideOffset = 2000.0f;  // PlayerState.ridePos: a rider is within 20 m of his vehicle's origin
constexpr uint8_t kMaxRideSeat = 4;          // PlayerState.rideSeat: seats 0-3 (the sedan has four)
constexpr uint8_t kMaxRideRiders = 9;        // PlayerState.rideRiders: the riders array's entries

// An exit: what ExitToArea writes into the game task, so the partner can take the same one.
struct AreaChange {
    uint32_t id = 0;               // nonzero; new id = new exit
    uint16_t fromArea = 0xFFFF;    // area left (0xFFFF = unknown)
    uint16_t area = 0;             // game task +0x1B8
    uint32_t entry = 0;            // +0x1E0
    float    exitA[4] = {};        // +0x8AA0 arrival position
    float    exitB[4] = {};        // +0x8AB0 arrival rotation (y = yaw)
    uint8_t  carry = 0;            // protocol 55: game task +0x1F4, the vehicle the leader's Frank drove through (1-6)
    float    carryAt[3] = {};      // ... and +0x8AF0, where the leader's game makes it (0x140208F10 adds a lift)
};
constexpr uint8_t kMaxCarry = 6;  // +0x1F4: 1 uVehicleOm98, 2 Om09, 3 Om99, 4 Om9a, 5 Om9b, 6 Om9d (0x140208F10)

// Host zombie and unit messages carry the host's area visit: a count of its area loads. A message from an
// older visit than the newest seen is late (it describes an area the host has since left or reloaded) and
// is dropped. Ids carry a generation (times the host gave the id out), so samples of an id's earlier zombie
// never apply to its next one.

// Zombie states, compact (S6): position in whole cm as 3 x 24 bits, rotation as smallest-three in 32 bits (17 bytes
// with id, generation and flags); the behaviour state (rno, motion, frame in quarter frames, vital: 10 bytes) only
// with kZombieHasState (when it changed, and once a second); the class and list slot (6 bytes) only with
// kZombieHasClass (an id's first sending, and once a second); the cut parts (4 bytes) only with kZombieHasParts (when
// they changed, and with the class once a second while any are cut; with the class but without it they are none); the
// burst joints (4 bytes, protocol 62) only with kZombieHasBurst, which goes with kZombieHasParts when any of them burst.
constexpr int kMaxSnapZombies = 34;   // 34 * 33 bytes + header fits one packet
constexpr uint16_t kMaxZombieId = 4096;  // host zombie ids 1..4095 (stable for a zombie's life)
constexpr uint16_t kMaxZombieSlot = 4096;
constexpr uint8_t kZombieHasState = 1;  // rno/motion/frame/vital valid (else position only)
constexpr uint8_t kZombieHasClass = 2;  // slot and cls are sent
constexpr uint8_t kZombieHasLook = 4;   // look0 and look are sent (20 bytes; with the class, by the host)
constexpr uint8_t kZombieHasParts = 8;  // parts is sent (4 bytes)
constexpr uint8_t kZombieHasBurst = 16; // burst is sent (4 bytes; only with kZombieHasParts)
// Protocol 62: the item in its hand (+0x1230: a police gun or nightstick, a knife, a Hunk of Meat, a Propane Tank, a
// cart) as an item id, kNoHandItem for none (2 bytes): when it changed, and with the class.
constexpr uint8_t kZombieHasHand = 32;
constexpr uint16_t kNoHandItem = 0xFFFF;
constexpr uint8_t kZombieFlagsAll =
    kZombieHasState | kZombieHasClass | kZombieHasLook | kZombieHasParts | kZombieHasBurst | kZombieHasHand;
constexpr uint32_t kZombiePartsMask = 0x007FFFFF;  // joints 0-22: the cut joints a zombie's +0x11F4 can hold
constexpr size_t kZombieSnapHeader = 12;  // type, time, area, visit, seq, count
// An entry's encoded size for its flags (Encode below; SendZombies budgets packets with it).
constexpr size_t ZombieEntryBytes(uint8_t flags)
{
    return 17 + ((flags & kZombieHasState) ? 10 : 0) + ((flags & kZombieHasClass) ? 6 : 0) +
           ((flags & kZombieHasLook) ? 20 : 0) + ((flags & kZombieHasParts) ? 4 : 0) +
           ((flags & kZombieHasBurst) ? 4 : 0) + ((flags & kZombieHasHand) ? 2 : 0);
}
constexpr size_t kMaxZombieEntryBytes = ZombieEntryBytes(kZombieFlagsAll);
constexpr int32_t kMaxPos24 = (1 << 23) - 1;
struct ZombieEntry {
    uint16_t id = 0;               // the host's id for this zombie
    uint8_t  gen = 0;              // the id's generation
    uint16_t slot = 0;             // its index in the host's zombie list (a hint for the first match)
    uint8_t  flags = 0;
    float    pos[3] = {};
    float    quat[4] = {};
    uint32_t rno = 0;              // +0x24 behaviour state
    uint16_t motion = 0;           // +0x108 layer-0 motion id
    float    frame = 0;            // +0x11C layer-0 frame
    int16_t  vital = 0;            // +0x12EC, clamped to 0..32767
    uint32_t cls = 0;              // class: DTI address - 0x140000000 (0 = not sent)
    int32_t  look0 = -1;           // +0x12DC: the look variant (-1: unset, the setup draws one)
    uint32_t look[4] = {};         // +0x13A0..+0x13AC: the look values (+0x13A0 0: unset, the setup draws them)
    uint32_t parts = 0;            // +0x11F4: the cut joints (bit n = joint n; Sever 0x14014D890)
    uint32_t burst = 0;            // protocol 62: the cut joints the host's game burst (no flying piece; within parts)
    uint16_t hand = kNoHandItem;   // protocol 62: +0x1230's item id (kZombieHasHand)
};
struct ZombieSnap {
    uint32_t    time = 0;          // the sender's clock (GetTickCount) when taken
    uint16_t    area = 0;
    uint16_t    visit = 0;         // the host's area visit
    uint16_t    seq = 0;           // the sender's packet number (+ 1 each, wrapping): the guest counts gaps (NetReport)
    uint8_t     count = 0;
    ZombieEntry z[kMaxSnapZombies];
};

// Host: psychopaths and survivors (uEnemy and uNpc units other than zombies). A unit is identified by its
// class (DTI address minus 0x140000000; same exe on both PCs) and its index among that class's units in
// move-line order.
constexpr int kMaxSnapUnits = 20;  // 20 * 54 bytes + header fits one packet
constexpr uint32_t kMinClassRva = 0x1900000, kMaxClassRva = 0x1A00000;  // where the game's DTIs live
constexpr uint16_t kMaxUnitId = 256;  // host unit ids 1..255 (stable for a unit's life)
// Protocol 78: a unit's hand (+0x1230) as an item id, kNoHandItem for none, when it changed and once a second
// (kUnitHasHand); kUnitHandOn: the item's holder (+0x2F88) is the unit itself (Steven's shotgun names his cart);
// kUnitPropOn, sent with the hand: the class's prop is on the unit (Steven's cart: rules::HolderRow).
constexpr uint8_t kUnitHasHand = 1, kUnitHandOn = 2, kUnitPropOn = 4,
                  kUnitFlagsAll = kUnitHasHand | kUnitHandOn | kUnitPropOn;
constexpr size_t  kMaxUnitEntryBytes = 2 + 1 + 4 + 1 + 2 + 4 + 4 + 4 + 12 + 16 + 1 + 1 + 2;
static_assert(10 + 2 + kMaxSnapUnits * kMaxUnitEntryBytes <= kMaxPayload, "a full unit snapshot fits one packet");
struct UnitEntry {
    uint16_t id = 0;      // the host's id for this unit
    uint8_t  gen = 0;     // the id's generation
    uint32_t cls = 0;
    uint8_t  index = 0;   // its index among its class (a hint for the first match)
    uint16_t motion = 0;  // +0x108
    uint32_t rno = 0;     // +0x24
    float    frame = 0;   // +0x11C
    int32_t  vital = 0;   // +0x12EC
    float    pos[3] = {};
    float    quat[4] = {};
    uint8_t  photo = 0;   // its 4 hit objects' photo bits (+0x136C[i]): bit 2i special moment, 2i+1 the timing cue
    uint8_t  flags = 0;   // protocol 78: kUnitHasHand, kUnitHandOn, kUnitPropOn
    uint16_t hand = kNoHandItem;  // protocol 78: +0x1230's item id (kUnitHasHand)
};
// Protocol 78: why a tick's snapshots leave units of the host's list out (UnitSnap.leftWhy): its list was full (64: more
// may exist), a unit had no id, or its entry was out of range (rules::CheckUnitEntry's Drop).
constexpr uint8_t kUnitsLeftFull = 1, kUnitsLeftNoId = 2, kUnitsLeftDrop = 4,
                  kUnitsLeftAll = kUnitsLeftFull | kUnitsLeftNoId | kUnitsLeftDrop;
constexpr uint8_t kUnitSnapPartial = 0x80;  // (on the wire: in the count byte, then `left` and `leftWhy` follow)
struct UnitSnap {
    uint32_t time = 0;    // the sender's clock when taken
    uint16_t area = 0;
    uint16_t visit = 0;   // the host's area visit
    uint8_t  count = 0;   // protocol 78: 0 = the host lists no unit there (sent at the same rate: the guest's own
                          // enemies need a host statement before they are parked, rules::GuestOnlyStep)
    uint8_t  left = 0;     // protocol 78: this tick's units of the guest-parked classes left out (capped at 255) ...
    uint8_t  leftWhy = 0;  // ... and why (kUnitsLeft*; nonzero = partial: every packet of the tick says so, and the
                           // guest parks none meanwhile)
    UnitEntry u[kMaxSnapUnits];
};

// Damage the host's zombies dealt to the client's Frank, as a running total (loss-tolerant: the client
// applies the increase).
struct PlayerHit {
    uint32_t session = 0;  // nonzero; a new value resets the client's baseline
    uint32_t total = 0;    // vital points
};

// Protocol 56: one hit the host's game dealt the client's Frank (P2 there), read where the game's own player-hit path
// 0x1401E45B0 takes it: P2's hit record (cHit slot 1; the fields the builder 0x1400118F0 writes) and the shape hit
// (+0xDB8). The client writes it into its own Frank's record, so its game picks and plays the reaction. Health stays
// with the running total: `total` is PlayerHit's after this hit, `loss` what the hit cost P2 there.
constexpr uint8_t kHitByNone = 0, kHitByZombie = 1, kHitByUnit = 2;  // PartnerHit.byKind: `by` is nothing, a zombie id,
                                                                     // a unit id
constexpr int32_t kMaxRumble = 10;          // a player record's +0x98: the rumble table 0x14115C740 has entries 0-10
constexpr float   kMaxHitOffset = 1000.0f;  // cm: the contact point lies within 10 m of the victim
struct PartnerHit {
    uint32_t session = 0;      // PlayerHit's session
    uint32_t seq = 0;          // nonzero, + 1 each; the client acks it (PlayerState.hitAck)
    uint32_t total = 0;        // the running total after this hit
    int32_t  loss = 0;         // vital it cost P2 there (0..kMaxVital)
    uint16_t area = 0;         // the host's area
    uint32_t time = 0;         // protocol 57: the host's clock at the hit (an old one plays no reaction)
    uint8_t  byKind = kHitByNone;
    uint8_t  byGen = 0;
    uint16_t by = 0;           // the attacker's synced id (byKind), 0 = none
    uint8_t  reacted = 0;      // 1: the host's game started a reaction on P2 (mode 2, `action`)
    uint8_t  action = 0;
    // The record, as HitClaim's, except the contact point (contact 0-2) is relative to the victim's position.
    uint64_t flags = 0;        // +0x60: picks the reaction (the tables at 0x1411D8090-0x1411D8310)
    float    contact[8] = {};  // +0x10: where (cm, relative) and w; +0x20: the surface normal
    float    c30 = 0.0f;       // +0x30
    uint32_t c34 = 0;          // +0x34
    uint8_t  c38 = 0;          // +0x38
    float    dir[3] = {};      // +0x40: the hit's direction (world)
    float    atk[4] = {};      // +0x50
    int32_t  hitstop = 0;      // +0x78
    int32_t  r7c = 0;          // +0x7C
    int32_t  damage = 0;       // +0x80: the record's damage there
    int32_t  type = 0;         // +0x84
    int32_t  r88 = 0, r8c = 0; // +0x88, +0x8C (the hit effect kind: vtbl+0x108 0x14014C820)
    int32_t  dirClass = 0;     // +0x90: 0 front, 1 back, 2/3 the sides (relative to P2's facing there)
    int32_t  r94 = 0, r98 = 0; // +0x94, +0x98 (the rumble, 0..kMaxRumble)
    int32_t  shape = 0;        // the victim's +0xDB8: the shape that was hit
};

// Host game clock: game task +0x198 (1/30 game s; 1 day = 2,592,000) and case timer +0x1A8.
struct WorldTick {
    uint32_t clock = 0;
    uint32_t caseTimer = 0;
    uint8_t  mode = 3, step = 0;   // host's game task (3 gameplay, 6 death, 18 game-over screen)
    uint32_t gameMode = 0;         // sMain+0x20E1C (the title's mode; from save +0x6494): bit 4 turns off the camera,
                                   // the watch and the walkie-talkie
    uint32_t stage = 0;            // game task +0x150, the story stage (>= 1000: the story failed; Infinity 10000+)
    // (78) The host's latest story setup walk (rules::StoryRowsStep): its area, serial (0: none yet), the rows it ran (a
    // bit per row of table 0x140D704E0), whether it is its current setup (no load since) and its age in ms at the send
    // (rules::StoryHostWalkFresh; at most kMaxSetupAgeMs, 0 without a walk).
    uint16_t setupArea = 0xFFFF;
    uint16_t setupSerial = 0;
    uint32_t setupRows = 0;
    uint8_t  setupCurrent = 0;
    uint32_t setupAgeMs = 0;
};
constexpr uint32_t kMaxStage = 100000;
constexpr uint32_t kStoryRowBits = 21;  // the rows of the story setup table
constexpr uint32_t kMaxSetupAgeMs = 86400000;  // (a day: the sender's cap)

// Client: a story flag its own game changed (it triggered an event). The host applies it.
struct FlagSet {
    uint16_t index = 0;  // < kFlagBytes * 8
    uint8_t  value = 0;  // 0 or 1
};

// The sender fed food to the receiver's downed Frank. Resent for 2 s (unreliable channel); the receiver
// acts on each id once.
struct Revive {
    uint32_t id = 0;     // nonzero
    int32_t  vital = 0;  // vital to get up with
};

// A Frank's per-player growth stats (uPlayer +0x15A0 7 x u16, +0x15B0 7 x float, +0x1362/+0x1364 u16,
// +0x14A0 u32, +0x14A4 6 x u32, +0x153C/+0x1540 float) and level, so the partner's copy of him hits and moves like him.
// Protocol 59: the sender's display name ([Coop] Name=, rules::NameForWire) for the bar over his Frank: printable
// ASCII, NUL-terminated inside the field, zeros after it (anything else is refused); empty = none given.
constexpr int    kStatCount = 7, kStatExtra = 6;
constexpr size_t kPlayerNameBytes = 16;
struct PlayerStats {
    uint16_t a[kStatCount] = {};
    float    b[kStatCount] = {};
    uint16_t c1362 = 0, c1364 = 0;
    uint32_t f14a0 = 0;
    uint32_t e14a4[kStatExtra] = {};
    float    f153c = 1.0f, f1540 = 1.0f;  // run speed (1 + 0.13 x SPEED level), throw distance (THROW % / 100)
    uint8_t  level = 1;
    char     name[kPlayerNameBytes] = {};
};
inline bool PlayerNameOk(const char* s)
{
    size_t i = 0;
    for (; i < kPlayerNameBytes && s[i]; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c > 0x7E) return false;
    }
    if (i == kPlayerNameBytes) return false;  // no terminator
    for (; i < kPlayerNameBytes; ++i)
        if (s[i]) return false;
    return true;
}

// Item events carry the host's area visit they happened in (the host's own; on the guest the newest it has seen from
// the host this area, kVisitUnknown before that): an event from a visit that is over is dropped instead of being
// applied to a reloaded area.
constexpr uint16_t kVisitUnknown = 0xFFFF;

// An item the sender's Frank dropped or threw, where it came to rest (reliable; each id is used once). Drops and
// pickups share one sender sequence (id / seq), so the item layout can tell which events it already reflects.
// Protocol 64: a container's content item is told twice. First where its break callback made it (kind != kDropRest:
// pos / quat are its start, the receiver makes a copy there that falls with its own physics), then at rest as any drop,
// with `start` = the id of that first report (the receiver settles its falling copy, never another item of the id).
constexpr uint8_t kDropRest  = 0;  // lies here at rest (every drop before protocol 64)
constexpr uint8_t kDropFalls = 1;  // a content's start: the callbacks' physics start (0x140180930, no launch speed)
constexpr uint8_t kDropLimb  = 2;  // a mannequin limb's start: +0x2F4C bit 2, its own update kicks it along `kick`
constexpr float   kMaxKick = 10000.0f;
struct ItemDrop {
    uint32_t id = 0;        // nonzero
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint16_t item = 0;      // item id
    float    pos[3] = {};
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // how it lies (the game's spawn takes Euler angles: set after)
    float    durability = -1.0f;  // the item's wear (+0x2E24) and uses left (+0x2E2C: ammo, pieces, a juice's length,
    int16_t  uses = -1;           // a food's seconds to spoiling); -1 = not known (a fresh copy keeps its own)
    uint8_t  kind = kDropRest;
    uint32_t start = 0;     // kDropRest: the id of this item's start report (0: none); else 0
    float    kick[3] = {};  // kDropLimb: the maker's limb kick direction (all 0: not seen, the copy kicks its own); else 0
};
constexpr float kMaxDurability = 100000.0f;

// New lines of the client's DRCoop.log ([Test] SendLog), for the host's DRCoop-partner.log: whole lines, each ending
// in '\n'. `dropped`: lines the client could not keep since its last message (its queue was full).
constexpr size_t kMaxLogText = 1000;
struct LogLines {
    uint32_t seq = 0;      // nonzero
    uint16_t dropped = 0;
    uint16_t len = 0;
    char     text[kMaxLogText] = {};
};

// The host's survivor table (sNpcManager [0x141946660]: records at +0x58, count +0x48), a few records at a time.
// Records are matched by class name (uNpc05 ...): both games build the table from the same save.
constexpr int kMaxSurvivorRecs = 16;   // per message
constexpr int kMaxSurvivors = 160;     // in the table
struct SurvivorRec {
    char     name[8] = {};     // class name, zero-padded
    uint32_t state = 0;        // +0x44: 2 following, 3/4 rescued, 7 dead, 9 removed by the story, 11 left after a
                               // failed request, 12 locked
    int32_t  order = 0;        // +0x40: join order
    uint16_t area = 0;         // +0x10: the area it is in
    int32_t  hpMax = 0, hp = 0;  // +0x14, +0x18
    uint32_t flags = 0;        // +0x98
    uint32_t bits = 0;         // (79) +0x50: the character's record bits (0x14011E340; bit 0 Isabela's stage 680)
    uint8_t  d4 = 0, d5 = 0;   // +0xD4, +0xD5
    uint8_t  leader = 0;       // the Frank it follows in the host's game: 0 none (the nearer), 1 the host's, 2 the guest's
    float    pos[4] = {};      // +0x20: where it is placed on area loads
};
struct Survivors {
    uint32_t    seq = 0;       // nonzero; the receiver acts on each once
    uint32_t    joinCount = 0; // manager +0xE0 (mJoinCount)
    uint8_t     total = 0;     // records in the host's table
    uint8_t     first = 0;     // index of rec[0] in it
    uint8_t     count = 0;     // records in this message
    uint16_t    passFrom = 0, passTo = 0;  // the host's newest door pass (0x140089E70) and its id (0: none yet); the
    uint32_t    passSeq = 0;               // table is from after that pass
    uint8_t     requests = 0;  // manager +0xF8: the open security-room requests (bit = scoop id - 0x60, kRequestBits)
    SurvivorRec rec[kMaxSurvivorRecs];
};

// The host's survivors-rescued scene started in `area` (escort reward `reward`, manager +0xE8).
struct EscortScene {
    uint32_t seq = 0;
    uint16_t area = 0;
    int32_t  reward = 0;
};

// A pop-up screen one game opened through its pause state machine (game task +0x182 reason: a queued pop-up from
// the HUD's queue, e.g. a case file); the partner queues the same one unless it showed it recently.
struct ScreenOpen {
    uint32_t seq = 0;
    uint8_t  reason = 0;
};

// A survivor the sender's own player saw for the first time: his first-sighting test (0x14011BBF0: head on screen, line
// of sight) passed in the sender's game. The receiver's test counts him as seen once, in any area (drcoop.cpp "survivor
// sightings"). No seq: a repeat changes nothing.
struct SurvivorSeen {
    char name[8] = {};  // his class name, e.g. "uNpc05": printable, NUL-padded (all 8 may be used)
};
// A name both games can match: "uNpc" first, printable ASCII up to the first NUL, only NULs after it. The sender
// checks with this too. Null = valid.
inline const char* SurvivorSeenProblem(const SurvivorSeen& m)
{
    if (m.name[0] == 0) return "empty";
    size_t n = 0;
    for (; n < sizeof(m.name) && m.name[n]; ++n) {
        const uint8_t c = static_cast<uint8_t>(m.name[n]);
        if (c < 0x20 || c > 0x7E) return "not printable";
    }
    for (size_t k = n; k < sizeof(m.name); ++k)
        if (m.name[k]) return "bytes after the end";
    if (n < 4 || memcmp(m.name, "uNpc", 4) != 0) return "not a survivor class";
    return nullptr;
}

// A survivor banner the host's game queued on sSCQManager (0x1400986B0: the survivor's class name, the kind: 1 =
// joined, 2 = died, 9 = left us, e.g. turned on the Franks), for the guest's HUD to show too. Kinds 4 (a request
// failed) and 8 (a request done) name no one: `sub` is the request's scoop id (kind 4: 0x60 / 0x61 only, the two
// with a failure banner; kind 8: any of the six).
constexpr uint8_t kRequestBits = 0x7B;  // (Survivors.requests: ids 0x60-0x66 but 0x62)
struct SurvivorNotice {
    uint32_t seq = 0;
    uint8_t  kind = 0;
    uint8_t  sub = 0;
    char     name[16] = {};  // class name, e.g. "uNpc05" (NUL-terminated)
};

// The transceiver (sSCQManager +0x9D state: 0 idle, 1 looking, 2 ringing, 3 in the call; +0x9C call index). The
// host sends its state when it changes; the guest sends state 3 when its player answered. The ring id names the
// ring a state belongs to (the host's counter, one more per ring; the guest's answer echoes it): a finished call
// is not played again after a reconnect, and an answer to an older ring is ignored.
constexpr uint8_t kMaxCallIndex = 43;  // the game's call table (0x140CBE310) has 43 records and no check of its own
struct CallState {
    uint32_t seq = 0;
    uint8_t  state = 0;
    uint8_t  index = 0;
    uint32_t ring = 0;      // nonzero
    // State 0: how the answerer's call ended (rules::kCallNoCut / kCallCutOff / kCallEndedUnheard; the other game breaks
    // its copy off). State 2 (host): 1 = this ring is the cut-off call again (sSCQManager +0x9F: it opens with the cut line).
    uint8_t  cut = 0;
};

// [Test] The host switches the test guest's autopilot (Companion=1) off to play it by hand, and on again.
struct CompanionCmd {
    uint32_t seq = 0;
    uint8_t  on = 1;            // the autopilot: 0 off, 1 on, 2 unchanged
    uint8_t  key = 0;           // [Test] a key the test guest taps once: 0 none, 0x01 Esc, 0x39 Space
};

// [Test] Steps for the test guest's autopilot (a comma list, as [Test] Script): the guest runs them only with
// [Test] Companion=1, and only while no script of its own runs.
constexpr size_t kMaxTestScript = 240;
struct TestScript {
    uint32_t seq = 0;                        // nonzero; the receiver acts on each once
    uint8_t  len = 0;                        // 1..kMaxTestScript
    char     text[kMaxTestScript + 1] = {};  // printable ASCII; NUL-terminated after decoding
};

// A life that ended cut in half (protocol 55): the host's call of CutInHalf 0x14027B880 (z, joint, &offset, &atk) in the
// zombie react at 0x14027C32D, with the zombie's state that call reads, for the guest to make the same call on its copy.
struct ZombieHalf {
    uint8_t entry = 0;      // its life's index in ZombieGone::id
    uint8_t joint = 0;      // the cut joint: 8 or 9 (0x14014B410 with mask 0x301, and >= 1)
    uint8_t form = 0;       // the zombie's +0x11D8 bits 3-4 (>> 3): the halves' motions (0x140D249A0 / 0x140D249B8)
    uint8_t posture = 0;    // its +0x1218 (clamped to 255): the halves' motion file (1: em0002, else em0802)
    float   offset[4] = {}; // the contact minus that joint (16 bytes, as 0x14014B410 writes it)
    float   atk[4] = {};    // the hit record's +0x50 (attack data +0x10): the halves fly along it, one each way
    float   pos[3] = {};    // its +0x40 at the call (after the hit's push)
    float   quat[4] = {};   // its +0x50
};

// Host: zombie lives that ended (the id left its list: culled, deleted, an area change). The guest removes its copy
// at once instead of after a whole roster (1 Hz) lacked it, which left them standing (zombie sync P1, ghosts).
// Protocol 55: the lives among them that were cut in half (at most kMaxGoneHalves a message: 711 bytes at most).
constexpr int kMaxGone = 64;
constexpr int kMaxGoneHalves = 8;
struct ZombieGone {
    uint16_t area = 0, visit = 0;  // the host's area and visit they belong to
    uint8_t  count = 0;            // 1..kMaxGone
    uint16_t id[kMaxGone] = {};
    uint8_t  gen[kMaxGone] = {};
    uint8_t  halves = 0;           // 0..kMaxGoneHalves, in ascending entry order
    ZombieHalf half[kMaxGoneHalves] = {};
};

// The guest's view of the host's stream over its last window (1 Hz, unreliable; the host logs a summary).
constexpr int16_t kNoP95 = INT16_MIN;  // NetReport::ageP95/lateP95: no snapshot was aged (none taken, or no clock yet)
struct NetReport {
    uint32_t seq = 0;         // nonzero, + 1 a report (the host keeps the newest)
    uint16_t windowMs = 0;    // the span the counts cover
    uint16_t lossPm = 0;      // the host's sealed packets that never came, per thousand (an estimate)
    uint16_t snaps = 0;       // zombie snapshots received
    uint16_t queueDrops = 0;  // zombie snapshots dropped by the full receive queue
    uint16_t seqGaps = 0;     // zombie snapshot numbers skipped (lost, or still to come)
    uint16_t seqLate = 0;     // came after a later one
    uint16_t seqDup = 0;      // came twice
    int16_t  ageP95 = 0;      // ms: p95 of a snapshot's age when taken (our clock mapped to the host's, minus its time);
                              // kNoP95: none aged (real ages are clamped to +-30000)
    int16_t  lateP95 = 0;     // ms: p95 of that age minus our render delay (> 0: our render time had passed it); kNoP95
    uint16_t delayMs = 0;     // our base render delay
    uint16_t frameP95 = 0;    // 0.1 ms: p95 of our frame time
};
// Its p95s describe snapshots, so they count toward the host's worst second (an older build sent 0 for a second
// without snapshots: hence snaps too).
inline bool NetReportAged(const NetReport& r) { return r.snaps && r.ageP95 != kNoP95 && r.lateP95 != kNoP95; }

// Hit claims (C2): the client's Frank hit one of the host's zombies in the client's game. Its puppet's hit record (the
// fields the game's builder 0x1400118F0 writes, notes/game-map.md section 10) goes to the host, which writes it into
// that zombie; the zombie's own update then applies the damage and the reaction. So a hit counts where the client saw
// it land, not where its Frank's replayed swing (P2) lands in the host's game. Protocol 51: a claim can name one of the
// host's psychopaths instead (target, the same record fields).
constexpr int32_t kMaxClaimDamage = 100000;
constexpr uint8_t kClaimZombie = 0;  // HitClaim.target: `zombie` is a host zombie id, 1..kMaxZombieId-1
constexpr uint8_t kClaimUnit   = 1;  // a host psychopath's unit id (UnitSnap), 1..kMaxUnitId-1
struct HitClaim {
    uint32_t seq = 0;          // nonzero; the receiver acts on each once
    uint16_t visit = 0;        // the host's area visit the id belongs to
    uint16_t zombie = 0;       // the host's zombie id, or its unit id (target kClaimUnit)
    uint8_t  gen = 0;          // the id's generation
    uint8_t  target = kClaimZombie;
    uint64_t flags = 0;        // +0x60
    float    contact[8] = {};  // +0x10: where (cm) and w; +0x20: the surface normal
    float    c30 = 0.0f;       // +0x30
    uint32_t c34 = 0;          // +0x34
    uint8_t  c38 = 0;          // +0x38
    float    dir[3] = {};      // +0x40: the hit's direction
    float    atk[4] = {};      // +0x50: attack data +0x10 (protocol 55; a cut in half throws the halves along it)
    int32_t  hitstop = 0;      // +0x78
    int32_t  r7c = 0;          // +0x7C
    int32_t  damage = 0;       // +0x80
    int32_t  type = 0;         // +0x84: the hit type (the zombie keeps it at +0x1620)
    int32_t  r88 = 0, r8c = 0; // +0x88, +0x8C
    int32_t  dirClass = 0;     // +0x90: 0-3, the side it came from
    int32_t  r94 = 0, r98 = 0; // +0x94, +0x98
    int32_t  shape = 0;        // the victim's +0xDB8: the shape that was hit
};

// Protocol 62: a hit the host's own Frank landed on one of its zombies or psychopaths (target and id as HitClaim's),
// the fields of its record the game's hit effect reads (vtbl+0x108 0x14014C820: +0x8C, +0x60 bit 20, +0x10, +0x20).
// The client plays the same effect on its copy at the host's moment (`time`), so the blood, sparks, sound and whatever
// marks the effect leaves show there too. Visual only; unreliable (a lost one is one effect missed). One message holds
// a frame's hits (HitFxBatch, up to kMaxHitFxBatch; the visit once).
constexpr int32_t kMaxHitEffect = 0x3C;  // 0x1400A1050's effect table ends at 0x3C
constexpr uint8_t kHitFxRecordBit20 = 1; // HitFx.flags: the record's +0x60 has bit 20 (an effect 1 hit still plays)
struct HitFx {
    uint16_t visit = 0;        // the host's area visit the id belongs to (on the wire: the batch's)
    uint8_t  target = kClaimZombie;
    uint16_t id = 0;           // the host's zombie id, or its unit id (target kClaimUnit)
    uint8_t  gen = 0;
    uint32_t time = 0;         // the host's clock at the hit
    int32_t  effect = 0;       // +0x8C
    uint8_t  flags = 0;        // kHitFxRecordBit20
    float    contact[4] = {};  // +0x10: where (cm, relative to the victim's position) and w
    float    normal[4] = {};   // +0x20
};
constexpr int kMaxHitFxBatch = 16;  // 16 * 45 bytes + header fits one packet
struct HitFxBatch {
    uint16_t visit = 0;
    uint8_t  count = 0;        // 1..kMaxHitFxBatch
    HitFx    fx[kMaxHitFxBatch];
};

// An item lying on the ground that a Frank picked up: the partner removes its copy there.
// Protocol 64: a container's content item (or its copy) names its start report (ItemDrop.id of the kDropFalls /
// kDropLimb report), so the receiver removes exactly that item, never another of the id lying near; `startBy` says
// whose report it was. Also sent when the maker's content item went before its rest report (no item lies anywhere).
constexpr uint8_t kStartNone = 0, kStartSender = 1 /*the sender made the item*/, kStartReceiver = 2;
struct ItemPickup {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint16_t item = 0;      // item id
    float    pos[3] = {};   // where it lay
    uint32_t start = 0;     // the content's start report id; 0: none (an ordinary item)
    uint8_t  startBy = kStartNone;
    // Protocol 64: a jeep's mounted gun (item kJeepGunItem, no uItem taken): its jeep as the host's unit id (UnitSnap)
    // and generation when the taker's game has one bound, so the receiver takes that jeep's gun; 0: the nearest.
    uint16_t unit = 0;
    uint8_t  unitGen = 0;
};

// Protocol 75: a loose pushed kind (a cart 2 / 0xA6, the mower 0x46) that the host's world moved with no event telling
// it (its zombies' shoves, a hit) and that now rests at `pos`, turned `quat` (its drawn matrix rows), away from `from`:
// where the guest was last told it lies (the item layout, a drop or knock report, an earlier ItemMoved). In the item
// event sequence (seq, shared with ItemDrop and ItemPickup), with the host's area visit. The guest moves its copy there
// with its physics body rebuilt. Protocol 76: the guest sends it too, for a cart or mower its own Frank's hit moved
// (`from`: where its copy lay at the hit); the host applies it the same way unless its own copy moves too.
struct ItemMoved {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint16_t item = 0;      // item id
    float    from[3] = {};  // where the guest was last told it lies
    float    pos[3] = {};   // where it rests now
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

// An item of the area destroyed where it lay (the item break action 0x140178E50): the host's breaks, for the guest's
// copy to break the same way; the guest's own Frank's breaks as claims (kBreakClaim), for the host's copy. In the item
// event sequence (seq, shared with ItemDrop and ItemPickup), with the host's area visit.
constexpr uint8_t kBreakClaim = 1;  // the guest's Frank broke it: the host applies it to its copy
constexpr uint8_t kBreakArm   = 2;  // `arm` is valid: a Propane Tank's blast switch (+0x33FC; 0: no blast)
// Protocol 60: the sender's own Frank let a wasp queen out of a Queen jar (item 0x45) he threw or broke in his hand: no
// copy lies anywhere; the receiver lets one out at `pos` as P2's. `arm` holds the burst's range (float bits, the jar
// data's +0xD4).
constexpr uint8_t kBreakQueen = 4;
// Protocol 62: an item of the sender's own Frank broke still flying from his throw, or a container of his broke in his
// hand: the receiver breaks P2's thrown copy (moved to `pos`), or shows the break on a copy it makes there. Containers
// make no contents there (the sender's come as drops).
constexpr uint8_t kBreakShow = 8;
// Protocol 62: not a break: the sender's own Frank threw item `item` (the item event keeps it in order with the drop at
// rest). `pos` = the throw's start (the item's +0x2EF0), `arm` = his facing (float bits, +0x2FD8), `pad` = the item's
// use record (+0x3723). The receiver throws P2's copy the same way with the game's release (P2 itself never throws).
constexpr uint8_t kBreakThrow = 0x10;
constexpr uint8_t kMaxUseRecord = 8;
struct ItemBreak {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint16_t item = 0;      // item id
    uint8_t  flags = 0;     // kBreakClaim, kBreakArm, kBreakQueen, kBreakShow, kBreakThrow
    uint8_t  pad = 0;       // kBreakThrow: the use record (< kMaxUseRecord); else 0
    uint32_t arm = 0;
    float    pos[3] = {};   // where it lay
};

// A story object the sender's own Frank took (not an inventory item: Brad's medicine, Carlito's bombs, the Overtime
// list): the receiver's game takes its own copy there, so the pickup's flags, call and count happen in its game too.
constexpr uint8_t kStoryKinds = 16;  // the mod's table of story object classes
struct StoryTake {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t area = 0;
    uint8_t  kind = 0;      // < kStoryKinds: its class in the mod's table
    uint8_t  index = 0;     // which of a class's several (Carlito's bombs: 0-4), < 8
    float    pos[3] = {};   // where it stood
};

// Isabela's wasp queens in Overtime (protocol 58). Her count is her situation number (her FSM's, saved in her survivor
// record): 1 after her "bring me some adult queens" talk, one more per queen given, 11 after the tenth. A give: the
// sender's own Frank gave her one, and her number after it in the sender's game; the receiver's goes up by one. A state
// (host only): her number in the host's game, and the seq of the partner's last give the host has handled, so the
// guest takes the host's number only once its own gives are in it.
constexpr uint8_t kQueenGive = 0, kQueenState = 1;
constexpr uint8_t kQueenSituationMax = 11;
struct QueenCount {
    uint32_t seq = 0;            // nonzero; the receiver acts on each once
    uint8_t  kind = kQueenGive;  // kQueenGive or kQueenState
    uint8_t  situation = 0;      // <= kQueenSituationMax; a give's is 2 or more (at least one queen given)
    uint32_t ack = 0;            // a state's: the seq of the partner's last give the host handled (0: none); a give's: 0
};

// Protocol 77: a loose wasp queen (uOm71, item 0x45 once caught) is one jar. Took: the sender's own Frank took the one
// that came loose at `home` (where the sender's game first saw her loose; kQueenHomeKnown) and was at `pos`, in the
// host's area visit `visit` (as item events carry it); the receiver removes its twin there. `seen` = the newest of the
// receiver's takes the sender had handled when it took: a host take after it is one the guest could not know of (both
// took within the round trip). Refused (host only): the guest's take `ref` lost such a tie to the host's own take
// `seen`; the guest's jar is taken back if its game found the same tie. One sequence for both kinds.
constexpr uint8_t kQueenTook = 0, kQueenRefused = 1;
constexpr uint8_t kQueenHomeKnown = 1;
struct QueenTake {
    uint32_t seq = 0;            // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;  // the host's area visit of the take (Refused: the refused take's)
    uint8_t  kind = kQueenTook;  // kQueenTook or kQueenRefused
    uint16_t area = 0;           // < 0x1000
    uint8_t  flags = 0;          // kQueenHomeKnown
    float    home[3] = {};       // where she came loose (kQueenHomeKnown; else 0)
    float    pos[3] = {};        // where she was at the take
    uint32_t seen = 0;           // Took: the newest take of the receiver's the sender had handled (0: none); Refused:
                                 // the host's own take that stands (nonzero)
    uint32_t ref = 0;            // Refused: the receiver's take it refuses (nonzero); Took: 0
};

// Protocol 77: a one-time PP bonus (a mall object's, category 5) the sender's game paid its own Frank: the receiver's
// Frank gets the same award once (Dead Rising 2 style: one object in the host's world, both players paid). key names
// the bonus (rules::BonusKey: a done flag 0x781-0x7D1, a food court dish 0x1000 + n, the ride 0x1100, a kind's
// all-done award 0x1200 + kind); anner is the award's message id (AddPP's third argument, 0x105-0x117).
constexpr uint16_t kBonusKeyMin = 0x781, kBonusKeyMax = 0x1205;
struct BonusPaid {
    uint32_t seq = 0;      // nonzero; the receiver acts on each once
    uint16_t key = 0;      // kBonusKeyMin..kBonusKeyMax
    int32_t  amount = 0;   // 1..100000
    uint32_t banner = 0;   // < 0x200
};
// Protocol 77: a sandbag (uOm127) broke in the sender's game, whoever broke it: the receiver's same bag (its area,
// the anchor +0x1410 within rules::kSandbagMatchCm) shows the break too. Its PP is BonusPaid's, never this one's.
struct SandbagBreak {
    uint32_t seq = 0;                 // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;   // the host's area visit it broke in (ItemVisit)
    uint16_t area = 0;
    float    pos[3] = {};             // the bag's anchor +0x1410
};

// Protocol 78: the guest's give of the item in his Frank's hand to a character the host runs (Isabela's Overtime list:
// the generator, the queens; the security room's requests work the same way). Ask (client): his Frank pressed INTERACT
// on host unit `npc` with `item` in hand; the host's game performs the give with P2 (the guest's Frank there), as its
// own selector does. Verdict (host): kGiveTaken, or why not; the guest's item is used up on kGiveTaken only. `ref` is the
// ask's seq in a verdict (0 in an ask). One sequence each way.
// kTalkAsk (guest, protocol 79): our Frank's talk press went to host unit `npc` (item, verdict and ref 0): P2's press
// there talks to the same character (rules::TalkRetarget), not the one P2's own selector picked.
constexpr uint8_t kGiveAsk = 0, kGiveVerdict = 1, kTalkAsk = 2;
enum : uint8_t {
    kGiveTaken = 0,      // the character took it (P2's hand gave it over)
    kGiveNoOffer = 1,    // the character did not ask P2 for that item (no Give offer: a talk, or not wanted)
    kGiveNotHere = 2,    // no such character of the host's, or P2 not in play
    kGiveBusy = 3,       // the character talks with someone else
    kGiveOtherItem = 4,  // P2's hand did not hold that item
    kGiveVerdicts = 5
};
struct NpcGive {
    uint32_t seq = 0;          // nonzero; the receiver acts on each once
    uint8_t  kind = kGiveAsk;  // kGiveAsk, kGiveVerdict or kTalkAsk
    uint16_t npc = 0;          // the host's unit id, 1..kMaxUnitId-1
    uint16_t item = 0;         // the item id (< 0x200)
    uint8_t  verdict = kGiveTaken;  // a verdict's (an ask's: 0)
    uint32_t ref = 0;          // a verdict's: the ask it answers (nonzero); an ask's: 0
};

// Desync check: what the host's world looked like at host time `time`. The guest compares it with what it
// shows when its own (delayed) view reaches that moment.
struct Digest {
    uint32_t time = 0;          // host clock
    uint16_t area = 0;
    uint16_t visit = 0;         // the host's area visit
    uint16_t zombies = 0;       // zombies in the host's list with an id
    uint32_t flagHash = 0;      // FNV-1a of the flag bank
    uint32_t clock = 0;         // game clock
    uint32_t p2Time = 0;        // the guest's clock time the host's P2 pose below shows (0 = no P2)
    float    p2Pos[3] = {};
};
// The roster lists every live zombie at one moment, in parts; `total` says how many all parts hold together,
// so the guest knows when it has the whole list (a zombie missing from a whole list is gone on the host).
// A host with no zombies sends one empty part.
constexpr int kMaxRosterZombies = 40;
constexpr uint16_t kMaxRosterTotal = 4096;
constexpr uint32_t kRosterAgeUnitMs = 100;  // RosterZombie::age
struct RosterZombie {
    uint16_t id = 0;
    uint8_t  gen = 0;
    uint32_t cls = 0;
    float    pos[3] = {};
    int16_t  vital = 0;
    uint8_t  mode = 0, action = 0;  // rno bytes 0 and 1
    uint8_t  age = 0;               // since the host first listed this life, in kRosterAgeUnitMs (255: that or more)
    uint16_t motion = 0;            // +0x108 layer-0 motion id
    uint8_t  look = 0;              // hash of its class, model variant +0x12DC and variant +0x13A0 (both games compute it)
};
struct Roster {
    uint32_t time = 0;          // same as the Digest's
    uint16_t area = 0;
    uint16_t visit = 0;         // the host's area visit
    uint16_t total = 0;         // zombies in all parts of this roster
    uint8_t  count = 0;
    RosterZombie z[kMaxRosterZombies];
};

// A story event (RequestEvent 0x140306330: event id, sub-entry). From the host it is one its game started,
// which the client plays too; from the client it is one its own game asked for, which only the host starts.
// Protocol 52: a guest's zone hit (0x14005E650) asks with the story flags it sets (the guest's game keeps them back);
// a hit that asks for no event sends its flags alone (id kNoEvent). The host's game sets them once it has taken the ask.
constexpr uint16_t kMaxEventId = 0xA2, kMaxEventSub = 0x40;  // the event table (0x140D668E0) has 0xA2 entries
constexpr uint16_t kNoEvent = 0xFFFF;                        // flags only
constexpr uint8_t  kMaxEventFlags = 8;
struct StoryEvent {
    uint32_t seq = 0;    // nonzero; the receiver acts on each once
    uint16_t id = 0;     // < kMaxEventId, or kNoEvent with flags
    uint16_t sub = 0;
    uint16_t area = 0;   // the sender's area when it asked
    uint8_t  nflags = 0;                     // <= kMaxEventFlags
    uint16_t flags[kMaxEventFlags] = {};     // story flags (< 0x1000) the ask carries
    uint8_t  zone = 0;                       // 0 or 1 (after the flags; protocol 61): a guest's ask from a zone hit, with
                                             // or without story flags (the host never holds one for its NPC line)
};

// A door (uDoor) the sender's own Frank swung: the receiver swings its door at that spot the same way.
// Doors are found by position (both games place them from the same area data).
// kind kDoorAutoPress / kDoorAutoOpen: an automatic door (uAutoDoor: the warehouse / rooftop and tunnel elevators) the
// sender's Frank opened with its button, or one open in the sender's game as the receiver's Frank arrived in its area:
// the receiver opens its own. Found by door number (spec), since the tunnel elevators' two floors share one spot.
constexpr uint8_t kDoorSwing = 0, kDoorAutoPress = 1, kDoorAutoOpen = 2;
struct DoorUse {
    uint32_t seq = 0;    // nonzero; the receiver acts on each once
    uint16_t area = 0;
    int32_t  x = 0, z = 0;  // door position, cm
    uint8_t  spec = 0;   // kDoorSwing: index of the swing entry the Frank used (the door's list, 0x2C bytes each);
                         // the automatic kinds: the door number (+0x12D0)
    uint8_t  kind = kDoorSwing;
};

// A message the host's NPCs or psychopaths put on screen (sMessage: queue 0x140084E70 or show 0x140083980).
struct GameMessage {
    uint32_t seq = 0;    // nonzero; the receiver acts on each once
    uint16_t id = 0;     // message number in the channel's table
    uint8_t  channel = 0;  // < 27
    uint8_t  flags = 0;
    uint8_t  show = 0;   // 0 queue, 1 show
};

// PP the host's game awarded for survivors (AddPP 0x1400975B0: category, amount, and the pop-up's two values).
struct PPAward {
    uint32_t seq = 0;    // nonzero; the receiver acts on each once
    uint8_t  category = 0;  // < 6
    int32_t  amount = 0;
    uint32_t a = 0, b = 0;
};

// True when visit `v` is older than `newest` (u16 counters, wrapping).
inline bool VisitOlder(uint16_t v, uint16_t newest) { return int16_t(uint16_t(v - newest)) < 0; }

// Host event/story flag bank: sMain+0x20E58, 4096 bits.
// A zombie's grab on the partner's Frank (a cHoldGroupMobZombie in the host's game): the host's zombie `zombie`.`gen`
// holds it (state 1) or let it go (0); the guest, whose own Frank took the same grab, reports it broke free (2).
// Protocol 56: the host's let-go of a psychopath's hold carries where P2 stands and its behaviour state then (flags bit 2,
// kGrabPose): the hold is the host's, and the partner's Frank ends it there, with the same knockdown.
constexpr uint8_t kGrabPose = 4;
// Protocol 78 (item 45): the guest's escape from a zombie's hold (cHoldGroupMobZombie), sent when its group enters the
// escape (state kGrabEscapes): `escape` is the hold's escape kind +0x168 (0-8, the hug's exits through event 4) or
// kGrabEscapeBites (the bite stage passed, event 8). The host's game then plays that escape with P2 (rules::EscapeEvent).
constexpr uint8_t kGrabEscapes = 3, kGrabEscapeBites = 9;
// A Frank's behaviour state (+0x24) another game may write: a mode his dispatcher has (0-3), and in mode 2 (the
// reactions; the let-go's fall) an action its table has (27 entries at 0x1411D8470, called at 0x1401E4560).
constexpr uint8_t kMode2Actions = 27;
inline bool GrabRnoRunnable(uint32_t rno)
{
    const uint8_t mode = uint8_t(rno), action = uint8_t(rno >> 8);
    return mode <= 3 && (mode != 2 || action < kMode2Actions);
}

struct Grab {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t zombie = 0;    // the host's zombie id
    uint8_t  gen = 0;
    uint8_t  kind = 3;      // the hold kind (sHoldCtrl's table: 3 = cHoldGroupMobZombie), < 0x1C
    uint8_t  state = 0;     // 1 held, 0 let go (host); 2 broke free, 3 escapes (kGrabEscapes) (guest)
    uint8_t  behind = 0;    // held: 1 if the zombie holds the Frank from behind (the hold's branch), else 0
    uint8_t  flags = 0;     // bit 0: a psychopath holds (`zombie` is its unit id), bit 1: Begin takes the Frank first,
                            // bit 2: kGrabPose
    float    pos[3] = {};   // kGrabPose: P2's position, rotation and behaviour state (+0x24) at the let-go
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    uint32_t rno = 0;
    uint8_t  escape = 0;    // kGrabEscapes: the escape (0-8 the hold's kind +0x168, kGrabEscapeBites); else 0
};

// Protocol 56 (host, up to 30 Hz): P2's pose while the partner's game replays the hold of the host's psychopath `unit`.`gen`
// on its Frank. The partner's Frank is kept near it, so its own copy of the hold does not carry him elsewhere (11-17, North
// Plaza's gun shop: Cletus's shove took him 1.5-2.2 m through the wall).
struct HoldPose {
    uint32_t time = 0;      // the host's clock: the newest counts
    uint16_t unit = 0;      // the holder's unit id (1..kMaxUnitId-1)
    uint8_t  gen = 0;
    float    pos[3] = {};
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    uint32_t rno = 0;       // P2's +0x24
};

// The host's zombie `zombie` died to the partner's Frank (P2): the partner's game adds the kill to its KILLED counter
// (and the bare-hand count with flags bit 0), with the PP the game gives for it (`pp`: the zombie's own, +0x1620).
struct KillCredit {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t zombie = 0;    // the host's zombie id (0 = unknown)
    uint8_t  flags = 0;     // bit 0: bare hands
    uint16_t pp = 0;
};

constexpr size_t kFlagBytes = 0x200;
struct FlagBank {
    uint8_t bits[kFlagBytes] = {};
};

// Plausibility limits for values from the peer.
constexpr float kMaxCoord = 1.0e6f;   // cm; the mall is within +-1e5
constexpr int32_t kMaxVital = 1000000;
constexpr uint16_t kMaxItemId = 0x400;  // item ids are well below this

inline bool Finite(float f) { return f == f && f <= kMaxCoord && f >= -kMaxCoord; }

// The Overtime tank (uOmbb, area B03): each game's story (B11) spawns its own, and only the host's decides the fight.
// The guest's hits on its tank deal it no damage there (their record's damage is zeroed before the tank's hit step
// 0x1401B0CE0 applies it) and go to the host as TankHit: the hits of up to 50 ms with the same pending bits, summed. The
// host's tank takes them as its own hit step does; its state (TankState) is shown on the guest's tank.
constexpr uint8_t kTankHitMasks = 7;  // the tank's pending hit bits (+0xDB0): 1 the body, 2 part A, 4 part B
struct TankHit {
    uint32_t seq = 0;     // nonzero; the receiver acts on each once
    uint16_t visit = 0;   // the host's area visit the tank belongs to
    uint8_t  mask = 0;    // 1..7: the hits' pending bits (2 and 4: part A and part B took the damage too)
    int32_t  damage = 0;  // 1..kMaxVital: their damage (each hit record's +0x80), summed
};
// A hit the host's tank can take. The sender checks with this too. Null = valid.
inline const char* TankHitProblem(const TankHit& m)
{
    if (m.seq == 0) return "seq";
    if (m.visit == kVisitUnknown) return "visit";
    if (m.mask == 0 || m.mask > kTankHitMasks) return "mask";
    if (m.damage < 1 || m.damage > kMaxVital) return "damage";
    return nullptr;
}
constexpr uint8_t kTankPartFlags = 0xF;  // TankState.partFlags bit k: the tank's byte +0x15AD + k is set
// Protocol 66 (v2): the host's stamp and the rail. Each game's tank and jeep play one motion each (slot 0: motion id 0,
// 1800 frames, 30 frames a second at speed 1.0, measured 11-23); the host samples frame and speed in each unit's move
// just before its motion advance, with its own clock (time: the tank's sample; the jeep's was jeepLagMs earlier in
// the same frame). The guest steers its own onto them (rules::RailSteer). A rail field out of range clears
// kTankRailValid on both ends and never refuses the vital and parts.
constexpr uint8_t kTankRailValid = 1;  // TankState.flags: the rail and attack fields hold the host's sample
constexpr uint8_t kTankDead      = 2;  // ... the host's tank is beaten (vital 0, or its 0x51D set): no steering
constexpr uint8_t kTankFlags     = kTankRailValid | kTankDead;
constexpr float   kMaxTankFrame  = 1.0e6f;
constexpr float   kMaxTankSpeed  = 8.0f;
constexpr uint8_t kTankMainStates = 0xC, kTankDroneStates = 4;  // +0x145C 0..0xC, +0x1464 0..4
struct TankState {
    uint16_t visit = 0;              // the host's area visit
    uint32_t time = 0;               // the host's clock (ms) when its tank's rail was sampled
    int32_t  vital = 0;              // +0x12EC
    int32_t  partA = 0, partB = 0;   // +0x15A4, +0x15A8
    uint8_t  partFlags = 0;          // +0x15AD/+0x15AE part A/B gone, +0x15AF/+0x15B0 part A/B under 50000
    uint8_t  flags = 0;              // kTankRailValid, kTankDead
    uint16_t tankMotion = 0xFFFF;    // the tank's slot 0 motion id (+0x108)
    float    tankFrame = 0.0f;       // ... frame (+0x11C) and speed (+0x124) before its advance
    float    tankSpeed = 0.0f;
    uint8_t  jeepLagMs = 0;          // the jeep's sample was taken this much before the tank's (up to 255)
    float    jeepFrame = 0.0f;       // the jeep's slot 0 frame and speed before its advance
    float    jeepSpeed = 0.0f;
    uint8_t  mainState = 0;          // the tank's main gun (+0x145C) and drone launcher (+0x1464) states (a diagnostic)
    uint8_t  droneState = 0;
};
// A state whose vital and parts the guest's tank can take. The sender checks with this too. Null = valid.
inline const char* TankStateProblem(const TankState& m)
{
    if (m.visit == kVisitUnknown) return "visit";
    if (m.vital < 0 || m.vital > kMaxVital) return "vital";
    if (m.partA < 0 || m.partA > kMaxVital || m.partB < 0 || m.partB > kMaxVital) return "part";
    if (m.partFlags > kTankPartFlags) return "flags";
    if (m.flags & ~kTankFlags) return "flags";
    return nullptr;
}
// The rail and attack fields of a state marked kTankRailValid, out of range: the receiver clears the bit (and the
// fields), the sender sends the state without them. Null = valid (or not marked).
inline const char* TankRailProblem(const TankState& m)
{
    if (!(m.flags & kTankRailValid)) return nullptr;
    auto frame = [](float f) { return f >= 0.0f && f <= kMaxTankFrame; };  // (false for NaN)
    auto speed = [](float v) { return v >= 0.0f && v <= kMaxTankSpeed; };
    if (!frame(m.tankFrame) || !frame(m.jeepFrame)) return "frame";
    if (!speed(m.tankSpeed) || !speed(m.jeepSpeed)) return "speed";
    if (m.mainState > kTankMainStates) return "main";
    if (m.droneState > kTankDroneStates) return "drone";
    return nullptr;
}
// The host's tank attacks (protocol 66; reliable, in order): its chooser's starts, its main gun's moments and its drone
// launcher's real launches, for the guest's tank to make the same (rules::TankCueApply). seq counts from 1 in each
// area visit; serial numbers the host's main gun attacks (MainStart, and its MainFire or MainCancel) from 1 in a visit.
constexpr uint8_t kTankMainStart = 0, kTankMissiles = 1, kTankDronesStart = 2, kTankMainFire = 3, kTankMainCancel = 4,
                  kTankDroneLaunch = 5, kTankCueKinds = 6;
constexpr uint8_t kTankMaxLaunchArg = 3;  // the launcher's count +0x148C: 3, 2, 1, 0 (four drones an attack)
inline bool TankCueIsMain(uint8_t kind) { return kind == kTankMainStart || kind == kTankMainFire || kind == kTankMainCancel; }
struct TankAttack {
    uint32_t seq = 0;     // nonzero; in order within a visit
    uint16_t visit = 0;   // the host's area visit
    uint8_t  kind = 0;    // kTankMainStart ... kTankDroneLaunch
    uint8_t  arg = 0;     // kTankDroneLaunch: the launcher's count at the launch (0..3); else 0
    uint8_t  serial = 0;  // the main gun kinds: the attack's serial (nonzero); else 0
    uint32_t time = 0;    // the host's clock when its tank made it
};
inline const char* TankAttackProblem(const TankAttack& m)
{
    if (m.seq == 0) return "seq";
    if (m.visit == kVisitUnknown) return "visit";
    if (m.kind >= kTankCueKinds) return "kind";
    if (m.kind == kTankDroneLaunch ? m.arg > kTankMaxLaunchArg : m.arg != 0) return "arg";
    if (TankCueIsMain(m.kind) ? m.serial == 0 : m.serial != 0) return "serial";
    return nullptr;
}

inline void TankRailClear(TankState& m)
{
    m.flags = static_cast<uint8_t>(m.flags & ~kTankRailValid);
    m.tankMotion = 0xFFFF;
    m.tankFrame = m.tankSpeed = m.jeepFrame = m.jeepSpeed = 0.0f;
    m.jeepLagMs = m.mainState = m.droneState = 0;
}

// The Overtime jeep's gunner (protocol 64). In each game its own Frank mans its own jeep's gun (uOmd0, B11): the game
// draws no Frank there, only the gun (item 0x109 on the jeep's joint 14). The partner's gun is drawn beside it from
// this: his gun's rotation in his jeep's frame (joint 14's in joint 0's), whether he fired lately, and the jeep's and
// the tank's motion frames (+0x11C, research: how far the two games' rails drift apart). Unreliable; the newest counts.
// Protocol 67: shots, his gun's shots so far (any u16: it wraps), for the partner's game to fire his gun as often.
constexpr uint8_t kTankGunFiring = 1;  // TankGun.flags: his gun fired within its fire interval (jeep +0x1400 > 0)
struct TankGun {
    uint16_t area = 0;                          // the sender's area (0xB03)
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // x, y, z, w: his gun in his jeep's frame
    uint8_t  flags = 0;
    float    jeepFrame = 0.0f;                  // his jeep's motion frame
    float    tankFrame = -1.0f;                 // his tank's motion frame; -1 = no tank found
    uint16_t shots = 0;                         // his jeep gun's shots, cumulative (rules::GunShotRise)
};
inline const char* TankGunProblem(const TankGun& m)
{
    float n = 0.0f;
    for (float f : m.quat) {
        if (!(f >= -1.01f && f <= 1.01f)) return "quat";
        n += f * f;
    }
    if (!(n > 0.9f && n < 1.1f)) return "quat";
    if (m.flags & ~kTankGunFiring) return "flags";
    if (!Finite(m.jeepFrame) || m.jeepFrame < 0.0f) return "jeep";
    if (!Finite(m.tankFrame) || m.tankFrame < -1.0f) return "tank";
    return nullptr;
}

// The Overtime tank's hits seen on both screens (protocol 67, tank design step 7): each game's own rounds' hits on its
// own tank (its hit step's record +0x10, taken before the step), in the tank's joint 0 frame, with the kind of hit
// (rules::kTankFxBody ...: which effect the step played), up to 16 a message, sent at 20 Hz while any wait. The
// partner's game plays the hit step's own sound and effect there on its tank. Unreliable: a lost one is only not seen.
constexpr uint8_t kTankFxKinds = 5;       // rules::kTankFxKinds
constexpr int     kTankFxMax   = 16;      // rules::kTankFxBox
constexpr float   kTankFxReach = 2000.0f; // cm from the tank's joint 0 on each axis (rules::kTankFxReach)
struct TankFxHit {
    float   pos[3] = {};  // in the tank's joint 0 frame (cm)
    uint8_t kind = 0;     // 0..kTankFxKinds-1
};
struct TankFx {
    uint16_t  visit = 0;  // the host's area visit
    uint8_t   count = 0;  // 1..kTankFxMax
    TankFxHit hit[kTankFxMax];
};
inline const char* TankFxProblem(const TankFx& m)
{
    if (m.visit == kVisitUnknown) return "visit";
    if (m.count == 0 || m.count > kTankFxMax) return "count";
    for (int i = 0; i < m.count; ++i) {
        if (m.hit[i].kind >= kTankFxKinds) return "kind";
        for (float f : m.hit[i].pos)
            if (!(f >= -kTankFxReach && f <= kTankFxReach)) return "pos";  // (false for NaN)
    }
    return nullptr;
}

// The host's mercenaries' rounds (protocol 68): for each synced uNpc70 that fired lately, its unit id and generation
// (UnitSnap), its rounds so far in this id's life (any u16: it wraps) and the newest round's aim point (world cm:
// rules::UnitFireAim). Up to 16 units a message, at most 20 messages a second, the host's area visit. The guest's copy
// of each fires that many rounds through its own gun (rules::PartnerShotsTake). Unreliable: a unit's entry goes out a
// few times after its last round, so one lost message loses nothing; a repeated count fires nothing.
constexpr int   kUnitFireMax   = 16;
constexpr float kUnitFireReach = 1.0e6f;  // cm on each axis (10 km: any area's coordinates)
struct UnitFireEntry {
    uint16_t id = 0;      // the host's unit id, 1..kMaxUnitId-1
    uint8_t  gen = 0;     // the id's generation
    uint16_t shots = 0;   // its rounds so far, cumulative (wraps)
    float    aim[3] = {}; // where its newest round was aimed (world cm)
};
struct UnitFire {
    uint16_t      visit = 0;  // the host's area visit
    uint8_t       count = 0;  // 1..kUnitFireMax
    UnitFireEntry u[kUnitFireMax];
};
inline const char* UnitFireProblem(const UnitFire& m)
{
    if (m.visit == kVisitUnknown) return "visit";
    if (m.count == 0 || m.count > kUnitFireMax) return "count";
    for (int i = 0; i < m.count; ++i) {
        if (m.u[i].id == 0 || m.u[i].id >= kMaxUnitId) return "id";
        for (int j = 0; j < i; ++j)
            if (m.u[j].id == m.u[i].id) return "repeat";  // (one entry per unit)
        for (float f : m.u[i].aim)
            if (!(f >= -kUnitFireReach && f <= kUnitFireReach)) return "aim";  // (false for NaN)
    }
    return nullptr;
}

// The blender (uOm222, protocol 69): two ingredient slots (+0x13D4, +0x13D8: indices into the game's 46-entry list,
// -1 empty) and a mix phase (+0x24: 0 idle, 1-3 mixing; the juice comes at the end of phase 3). The host's blender is
// the truth: the client's Frank's puts go to the host (AppliancePut), the host takes them into its own blender and
// sends its slots and phase on each change (ApplianceState) with the seq of the client's last put it handled
// (`ackPut`), so the client skips its own juice once the host has its pair (rules::GuestSkipsJuice). An appliance is
// known by its area and its position (+0x40; both games build it from the same item layout). Both messages are in the
// item event sequence (seq, the host's area visit).
// The microwave (uOm10c, class 1, protocol 73) holds one food (0x6D, 0x6E or 0x2A) and cooks it into one product in the
// game of the Frank who put it. The client's put goes to the host as an AppliancePut (slot 0); the host tells its own
// Frank's put and answers each client put with an ApplianceState: s0 the food its microwave holds (kMicrowaveFoods'
// index, -1 none), s1 whose food that is (kFoodHosts: its own Frank's; kFoodClients: the client's, shown for him; -1
// none), phase its mode (+0x24: 0..6). A reply showing the host's own food still cooking refuses the client's put
// (rules::MicrowaveReply): the client's game gives the food back and shows the host's cook.
constexpr uint8_t kApplianceBlender   = 0;
constexpr uint8_t kApplianceMicrowave = 1;
constexpr uint8_t kApplianceKinds     = 2;  // classes this protocol knows
constexpr int     kBlenderIndices     = 46; // the game's ingredient list 0x1411CC9F0
constexpr uint8_t kBlenderPhases      = 4;  // +0x24: 0..3
constexpr uint16_t kMicrowaveFoods[]  = {0x6D, 0x6E, 0x2A};  // what the put 0x140192C50 takes
constexpr int     kMicrowaveFoodCount = 3;
constexpr uint8_t kMicrowaveModes     = 7;  // +0x24: 0..6
constexpr int8_t  kFoodHosts = 0, kFoodClients = 1;  // ApplianceState.s1 of a microwave
inline int MicrowaveFoodIndex(uint16_t item)  // -1: not a food the microwave takes
{
    for (int i = 0; i < kMicrowaveFoodCount; ++i)
        if (kMicrowaveFoods[i] == item) return i;
    return -1;
}
struct AppliancePut {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint8_t  cls = kApplianceBlender;
    float    pos[3] = {};   // the appliance's +0x40
    uint16_t item = 0;      // the ingredient's item id (the hand's +0x15CC before the put)
    uint8_t  slot = 0;      // where it went in the sender's game: 0 / 1 (the receiver picks its own)
    uint8_t  book = 0;      // reserved (the putter's Cooking book): 0 for now
    uint8_t  flags = 0;     // reserved: 0
};
struct ApplianceState {
    uint32_t seq = 0;       // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;
    uint16_t area = 0;
    uint8_t  cls = kApplianceBlender;
    float    pos[3] = {};   // the host's appliance's +0x40
    int8_t   s0 = -1, s1 = -1;  // the host's +0x13D4 / +0x13D8 (-1..45)
    uint8_t  phase = 0;     // the host's +0x24
    uint8_t  hostHas = 1;   // 1: the host's game has this appliance; 0: it left that area mid-mix (rules::HostLeaveTells)
    uint32_t ackPut = 0;    // the client's last AppliancePut seq the host handled for it (0: none)
};
// A put or a state the receiver can apply: null = valid. The senders check with these too.
inline const char* AppliancePutProblem(const AppliancePut& m)
{
    if (m.seq == 0) return "seq";
    if (m.area >= 0x1000) return "area";
    if (m.cls >= kApplianceKinds) return "class";
    for (float v : m.pos)
        if (!Finite(v)) return "position";
    if (m.item == 0 || m.item >= kMaxItemId) return "item";
    if (m.slot > 1) return "slot";
    if (m.cls == kApplianceMicrowave && (MicrowaveFoodIndex(m.item) < 0 || m.slot != 0)) return "food";
    if (m.book > 1 || m.flags != 0) return "flags";
    return nullptr;
}
inline const char* ApplianceStateProblem(const ApplianceState& m)
{
    if (m.seq == 0) return "seq";
    if (m.area >= 0x1000) return "area";
    if (m.cls >= kApplianceKinds) return "class";
    for (float v : m.pos)
        if (!Finite(v)) return "position";
    if (m.hostHas > 1) return "flags";
    if (m.cls == kApplianceMicrowave) {
        if (m.s0 < -1 || m.s0 >= kMicrowaveFoodCount || m.s1 < -1 || m.s1 > kFoodClients) return "food";
        if ((m.s0 < 0) != (m.s1 < 0)) return "food";  // (a food is somebody's; no food is nobody's)
        if (m.phase >= kMicrowaveModes) return "phase";
        if (!m.hostHas) return "flags";  // (a microwave's state is told only by a host that has it)
        return nullptr;
    }
    if (m.s0 < -1 || m.s0 >= kBlenderIndices || m.s1 < -1 || m.s1 >= kBlenderIndices) return "slots";
    if (m.phase >= kBlenderPhases) return "phase";
    if (m.phase != 0 && (m.s0 < 0 || m.s1 < 0)) return "slots";  // (a blender mixes only with both slots set)
    return nullptr;
}

// A synced unit's thrown object (protocol 70; reliable, in order): Carlito's grenades (uOm23, item 0x1D: the holder
// +0x2F88 a synced uEm53, uEm54 or uEm55). The host reports each grenade's release once (kThrowRelease: where it left
// the hand, its launch and fuse +0x3380) and its blast once (kThrowBlast: where it blew, +0x40); `n` numbers the
// thrower's grenades in the visit (wraps), so a release and its blast share it. The guest's copies make no grenade
// (their Think is skipped): the guest flies a show grenade of its own from the release (no hits, never blows) and plays
// the blast's picture there and, with its show grenade, its sound; the blast's hit on its Frank already comes as the
// host's PartnerHit.
// cls: the thrown object's class: uOm23 grenades; protocol 78 the cultists' dynamite (uOm6c, item 0xA9: blasts only,
// it is not thrown: the holder a synced uEm43) and Larry's carcass (uOm40, a world object; item 51): kThrowAttach when
// his hand took it (pos: where it hung, the key both games find it by; `n` numbers his pick-ups), kThrowRelease when he
// threw or dropped it (pos: where it left his hand; vel: the throw's direction argument; fuse: its speed argument),
// kThrowRest where it came to rest.
constexpr uint8_t kThrowGrenade = 0, kThrowDynamite = 1, kThrowCarcass = 2, kThrowKinds = 3;
constexpr uint8_t kThrowRelease = 0, kThrowBlast = 1, kThrowAttach = 2, kThrowRest = 3, kThrowEvents = 4;
constexpr float   kThrowReach   = 1.0e6f;  // cm on each axis (10 km: any area's coordinates)
constexpr float   kThrowMaxVel  = 1.0e4f;  // on each axis of vel (a launch's length is at most rules kThrowMaxScale)
constexpr float   kThrowMaxFuse = 600.0f;  // frame steps (the game's fuse: 90 for uEm53)
struct UnitThrow {
    uint32_t seq = 0;      // nonzero; the receiver acts on each once
    uint16_t visit = kVisitUnknown;  // the host's area visit
    uint16_t id = 0;       // the thrower's host unit id, 1..kMaxUnitId-1
    uint8_t  gen = 0;      // the id's generation
    uint8_t  cls = kThrowGrenade;
    uint8_t  event = kThrowRelease;
    uint8_t  n = 0;        // the thrower's grenade number in the visit (wraps)
    float    pos[3] = {};  // release: the grenade's +0x40 at the first look after it left the hand; blast: where it blew
    float    vel[3] = {};  // release: its launch, the unit direction of +0xFA0 times +0x2F60 * +0x2F64
                           // (rules::ThrowLaunchPack; 0: none known, the guest's falls: ThrowReleaseDrops); blast: 0
    float    fuse = 0.0f;  // release: its +0x3380 (frame steps); blast: 0
};
// A throw event the receiver can apply: null = valid. The sender checks with this too.
inline const char* UnitThrowProblem(const UnitThrow& m)
{
    if (m.seq == 0) return "seq";
    if (m.visit == kVisitUnknown) return "visit";
    if (m.id == 0 || m.id >= kMaxUnitId) return "id";
    if (m.cls >= kThrowKinds) return "class";
    if (m.event >= kThrowEvents) return "event";
    if ((m.event == kThrowAttach || m.event == kThrowRest) != (m.cls == kThrowCarcass && m.event != kThrowRelease))
        return "event";  // (a carcass is attached, released and comes to rest; it never blows)
    for (float f : m.pos)
        if (!(f >= -kThrowReach && f <= kThrowReach)) return "position";  // (false for NaN)
    const bool blast = m.event != kThrowRelease;  // (a blast, an attach, a rest: a place only)
    for (float f : m.vel)
        if (blast ? f != 0.0f : !(f >= -kThrowMaxVel && f <= kThrowMaxVel)) return "velocity";
    if (blast ? m.fuse != 0.0f : !(m.fuse >= 0.0f && m.fuse <= kThrowMaxFuse)) return "fuse";
    return nullptr;
}

// Kent's photo grade (protocol 72; reliable, host to guest, newest wins): the numbers the host's grade step reads (event
// 0x74's step 0x140305A20: the album record's score and genre, through 0x1400947D0 / 0x140094790), for the guest's grade
// step to read instead of its own, so both games ask for the same result event (0x75 at score >= 500 and genre 3, else
// 0x76). `event` is the seq of the host's StoryEvent that started its 0x74: the guest uses the numbers only in the 0x74
// it started from that StoryEvent. `final`: the host's step read them for its decision (or its album was empty, which
// takes the step to 0x76 at once); 0: its player has not decided yet.
struct KentGrade {
    uint32_t event = 0;  // nonzero: the host's 0x74 StoryEvent seq
    uint32_t score = 0;  // the record's +0x2C (0 with no record)
    uint8_t  genre = 0;  // the record's +0x28 (0 with no record)
    uint8_t  final = 0;  // 0 or 1
};
inline const char* KentGradeProblem(const KentGrade& m)
{
    if (m.event == 0) return "event";
    if (m.final > 1) return "final";
    return nullptr;
}

// A vehicle the client's Frank drives (protocol 55). A seated Frank's game owns its vehicle: the client sends where its
// copy of the host's vehicle is (20 Hz, unreliable; the newest by time counts), and once more reliably with kVehicleLeft
// when he gets out. The host puts its vehicle there after the vehicle's own move. The host's own rides go out in the
// unit snapshot as before.
constexpr uint8_t kVehicleLeft = 1;  // the Frank got out: the last state (reliable); the host's game owns it again
struct VehicleState {
    uint32_t time = 0;     // the sender's clock (GetTickCount)
    uint16_t visit = 0;    // the host's area visit the id belongs to
    uint16_t id = 0;       // the host's unit id (UnitSnap), 1..kMaxUnitId-1
    uint8_t  gen = 0;      // the id's generation
    uint8_t  flags = 0;    // kVehicleLeft
    float    pos[3] = {};
    float    quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    int32_t  vital = 0;    // +0x12EC (a wreck below 1)
};
inline const char* VehicleStateProblem(const VehicleState& m)
{
    if (m.visit == kVisitUnknown) return "visit";
    if (m.id == 0 || m.id >= kMaxUnitId) return "id";
    if (m.flags > kVehicleLeft) return "flags";
    for (float f : m.pos)
        if (!Finite(f)) return "pos";
    for (float f : m.quat)
        if (!(f >= -1.01f && f <= 1.01f)) return "quat";
    if (m.vital < 0 || m.vital > kMaxVital) return "vital";
    return nullptr;
}

// A unit quaternion as smallest-three: the largest component's index (2 bits, the component made positive) and
// the other three in 10 bits each over +-1/sqrt(2). Error under 0.0015 per component.
constexpr float kQuatRange = 0.70710678f;
inline uint32_t PackQuat(const float* q)
{
    int big = 0;
    for (int i = 1; i < 4; ++i)
        if (fabsf(q[i]) > fabsf(q[big])) big = i;
    float sign = q[big] < 0.0f ? -1.0f : 1.0f;
    uint32_t v = static_cast<uint32_t>(big) << 30;
    int shift = 20;
    for (int i = 0; i < 4; ++i) {
        if (i == big) continue;
        float c = q[i] * sign;
        c = c < -kQuatRange ? -kQuatRange : c > kQuatRange ? kQuatRange : c;
        uint32_t bits = static_cast<uint32_t>((c + kQuatRange) / (2.0f * kQuatRange) * 1023.0f + 0.5f);
        v |= (bits & 1023u) << shift;
        shift -= 10;
    }
    return v;
}
inline void UnpackQuat(uint32_t v, float* q)
{
    int big = static_cast<int>(v >> 30);
    float sum = 0.0f;
    int shift = 20;
    for (int i = 0; i < 4; ++i) {
        if (i == big) continue;
        q[i] = static_cast<float>((v >> shift) & 1023u) / 1023.0f * (2.0f * kQuatRange) - kQuatRange;
        sum += q[i] * q[i];
        shift -= 10;
    }
    q[big] = sum < 1.0f ? sqrtf(1.0f - sum) : 0.0f;
}
inline void PutI24(Writer& w, int32_t v) { uint32_t u = static_cast<uint32_t>(v); w.u8(uint8_t(u)); w.u16(uint16_t(u >> 8)); }
inline int32_t GetI24(Reader& r)
{
    uint32_t u = r.u8();
    u |= static_cast<uint32_t>(r.u16()) << 8;
    return static_cast<int32_t>(u << 8) >> 8;  // sign-extend
}
inline int32_t Cm(float f) { return static_cast<int32_t>(f < 0.0f ? f - 0.5f : f + 0.5f); }

// --- encoders --------------------------------------------------------------------------------

inline void Encode(Writer& w, const Hello& m)
{
    w.u8(uint8_t(Msg::Hello)); w.u16(m.protocol); w.u32(m.modVersion); w.u32(m.exeBuildHash);
    w.bytes(m.nonce, kNonceSize);
}
inline void Encode(Writer& w, const Challenge& m)
{
    w.u8(uint8_t(Msg::Challenge)); w.bytes(m.salt, kNonceSize); w.bytes(m.nonce, kNonceSize); w.bytes(m.clientNonce, kNonceSize);
}
inline void Encode(Writer& w, const Auth& m)
{
    w.u8(uint8_t(Msg::Auth)); w.bytes(m.clientNonce, kNonceSize); w.bytes(m.hostNonce, kNonceSize);
}
inline void Encode(Writer& w, const Welcome& m) { w.u8(uint8_t(Msg::Welcome)); w.u32(m.hostArea); w.u8(m.playerSlot); }
inline void EncodeDeny(Writer& w, DenyReason r) { w.u8(uint8_t(Msg::Deny)); w.u8(uint8_t(r)); }
inline void EncodePing(Writer& w, Msg type, const Ping& m) { w.u8(uint8_t(type)); w.u32(m.time); }
inline void Encode(Writer& w, const Pong& m) { w.u8(uint8_t(Msg::Pong)); w.u32(m.time); w.u32(m.peerTime); }
inline void Encode(Writer& w, const BlobChunk& m)
{
    w.u8(uint8_t(Msg::BlobChunk)); w.u32(m.id); w.u32(m.total); w.u32(m.offset); w.u16(m.len); w.bytes(m.data, m.len);
}
inline void EncodeBye(Writer& w) { w.u8(uint8_t(Msg::Bye)); }
inline void EncodeByeAck(Writer& w) { w.u8(uint8_t(Msg::ByeAck)); }
inline void Encode(Writer& w, const Input& m)
{
    w.u8(uint8_t(Msg::Input)); w.u32(m.frame); w.u32(m.time); w.u8(m.player);
    w.u64(m.pad.actions);
    w.i16(m.pad.lx); w.i16(m.pad.ly); w.i16(m.pad.rx); w.i16(m.pad.ry);
    w.u8(m.pad.lt); w.u8(m.pad.rt);
}
inline void Encode(Writer& w, const PlayerState& m)
{
    w.u8(uint8_t(Msg::PlayerState)); w.u32(m.frame); w.u32(m.time);
    w.u8(uint8_t(m.player | (m.photo ? 0x80 : 0) | (m.testGod ? 0x40 : 0))); w.u8(m.flags); w.u16(m.area);
    for (float f : m.pos) w.f32(f);
    for (float f : m.quat) w.f32(f);
    w.i32(m.vital); w.i32(m.vitalMax); w.u16(m.heldItem);
    w.u16(m.motion);
    float qf = m.motionFrame * 4.0f + 0.5f;
    w.u16(uint16_t(qf < 0.0f ? 0.0f : qf > 65535.0f ? 65535.0f : qf));
    w.u32(m.rno);
    for (float f : m.camEye) w.f32(f);
    for (float f : m.camAt) w.f32(f);
    w.f32(m.camPitch); w.f32(m.camYaw);
    for (int k = 0; k < 2; ++k) {
        w.u16(m.upper[k]);
        float uf = m.upperFrame[k] * 4.0f + 0.5f;
        w.u16(uint16_t(uf < 0.0f ? 0.0f : uf > 65535.0f ? 65535.0f : uf));
    }
    w.u16(m.rideId); w.u8(m.rideGen);
    for (float f : m.ridePos) w.f32(f);
    for (float f : m.rideQuat) w.f32(f);
    w.u32(m.hitAck);
    w.u16(m.shots);
    w.u8(m.rideSeat); w.u8(m.rideRiders);
    w.u16(m.carryId); w.u8(m.carryGen);
    w.u32(m.wpAt); w.u8(m.wpSeq);
    for (float f : m.wpPoint) w.f32(f);
    w.u32(m.callAt);
    w.u8(m.rejoin);
    const uint8_t sc = m.startCount > kMaxStartEntries ? uint8_t(kMaxStartEntries) : m.startCount;
    w.u8(m.startSeq); w.u8(sc);
    for (int i = 0; i < sc; ++i) {
        const StartEntry& e = m.starts[i];
        w.u8(e.mode); w.u8(e.action); w.u8(e.cause); w.u8(e.flags);
        w.u16(e.item); w.u16(e.motion); w.u16(e.ageMs); w.u16(e.lenMs);
    }
    const uint8_t rc = m.rayCount > kMaxShotRays ? uint8_t(kMaxShotRays) : m.rayCount;
    w.u8(rc);
    for (int i = 0; i < rc; ++i) {
        const ShotRay& s = m.rays[i];
        w.u16(s.serial); w.u8(s.index); w.u8(s.flags);
        for (float f : s.start) w.f32(f);
        for (float f : s.flight) w.f32(f);
    }
    w.u8(m.putDowns);
    const uint8_t uc = m.unseenCount > kMaxUnseen ? uint8_t(kMaxUnseen) : m.unseenCount;
    w.u8(uc);
    for (int i = 0; i < uc; ++i) w.u16(m.unseen[i]);
}
inline void Encode(Writer& w, const AreaChange& m)
{
    w.u8(uint8_t(Msg::AreaChange)); w.u32(m.id); w.u16(m.fromArea); w.u16(m.area); w.u32(m.entry);
    for (float f : m.exitA) w.f32(f);
    for (float f : m.exitB) w.f32(f);
    w.u8(m.carry);
    for (float f : m.carryAt) w.f32(f);
}
inline void Encode(Writer& w, const VehicleState& m)
{
    w.u8(uint8_t(Msg::VehicleState)); w.u32(m.time); w.u16(m.visit); w.u16(m.id); w.u8(m.gen); w.u8(m.flags);
    for (float f : m.pos) w.f32(f);
    for (float f : m.quat) w.f32(f);
    w.i32(m.vital);
}

inline void Encode(Writer& w, const ZombieSnap& m)
{
    uint8_t n = m.count > kMaxSnapZombies ? uint8_t(kMaxSnapZombies) : m.count;
    w.u8(uint8_t(Msg::ZombieSnap)); w.u32(m.time); w.u16(m.area); w.u16(m.visit); w.u16(m.seq); w.u8(n);
    for (int i = 0; i < n; ++i) {
        const ZombieEntry& e = m.z[i];
        w.u16(e.id); w.u8(e.gen); w.u8(e.flags);
        for (float f : e.pos) PutI24(w, Cm(f));
        w.u32(PackQuat(e.quat));
        if (e.flags & kZombieHasState) {
            w.u32(e.rno); w.u16(e.motion);
            float qf = e.frame * 4.0f + 0.5f;
            w.u16(uint16_t(qf < 0.0f ? 0.0f : qf > 65535.0f ? 65535.0f : qf));
            w.i16(e.vital);
        }
        if (e.flags & kZombieHasClass) { w.u16(e.slot); w.u32(e.cls); }
        if (e.flags & kZombieHasLook) { w.i32(e.look0); for (uint32_t v : e.look) w.u32(v); }
        if (e.flags & kZombieHasParts) w.u32(e.parts);
        if (e.flags & kZombieHasBurst) w.u32(e.burst);
        if (e.flags & kZombieHasHand) w.u16(e.hand);
    }
}

inline void Encode(Writer& w, const UnitSnap& m)
{
    uint8_t n = m.count > kMaxSnapUnits ? uint8_t(kMaxSnapUnits) : m.count;
    const bool partial = m.leftWhy != 0;
    w.u8(uint8_t(Msg::Units)); w.u32(m.time); w.u16(m.area); w.u16(m.visit); w.u8(uint8_t(n | (partial ? kUnitSnapPartial : 0)));
    if (partial) { w.u8(m.left); w.u8(m.leftWhy); }
    for (int i = 0; i < n; ++i) {
        const UnitEntry& e = m.u[i];
        w.u16(e.id); w.u8(e.gen); w.u32(e.cls); w.u8(e.index); w.u16(e.motion); w.u32(e.rno); w.f32(e.frame); w.u32(uint32_t(e.vital));
        for (float f : e.pos) w.f32(f);
        for (float f : e.quat) w.f32(f);
        w.u8(e.photo);
        w.u8(e.flags);
        if (e.flags & kUnitHasHand) w.u16(e.hand);
    }
}

inline void Encode(Writer& w, const PlayerHit& m) { w.u8(uint8_t(Msg::PlayerHit)); w.u32(m.session); w.u32(m.total); }
inline void Encode(Writer& w, const WorldTick& m)
{
    w.u8(uint8_t(Msg::WorldTick)); w.u32(m.clock); w.u32(m.caseTimer); w.u8(m.mode); w.u8(m.step); w.u32(m.gameMode);
    w.u32(m.stage); w.u16(m.setupArea); w.u16(m.setupSerial); w.u32(m.setupRows); w.u8(m.setupCurrent);
    w.u32(m.setupAgeMs);
}
inline void Encode(Writer& w, const FlagBank& m) { w.u8(uint8_t(Msg::Flags)); w.bytes(m.bits, kFlagBytes); }
inline void Encode(Writer& w, const FlagSet& m) { w.u8(uint8_t(Msg::FlagSet)); w.u16(m.index); w.u8(m.value); }
inline void Encode(Writer& w, const Revive& m) { w.u8(uint8_t(Msg::Revive)); w.u32(m.id); w.u32(uint32_t(m.vital)); }
inline void Encode(Writer& w, const PPAward& m)
{
    w.u8(uint8_t(Msg::PPAward)); w.u32(m.seq); w.u8(m.category); w.u32(uint32_t(m.amount)); w.u32(m.a); w.u32(m.b);
}
inline void Encode(Writer& w, const GameMessage& m)
{
    w.u8(uint8_t(Msg::GameMessage)); w.u32(m.seq); w.u16(m.id); w.u8(m.channel); w.u8(m.flags); w.u8(m.show);
}
inline void Encode(Writer& w, const DoorUse& m)
{
    w.u8(uint8_t(Msg::DoorUse)); w.u32(m.seq); w.u16(m.area); w.u32(uint32_t(m.x)); w.u32(uint32_t(m.z)); w.u8(m.spec);
    w.u8(m.kind);
}
inline void Encode(Writer& w, const StoryEvent& m)
{
    w.u8(uint8_t(Msg::StoryEvent)); w.u32(m.seq); w.u16(m.id); w.u16(m.sub); w.u16(m.area); w.u8(m.nflags);
    for (int k = 0; k < m.nflags && k < kMaxEventFlags; ++k) w.u16(m.flags[k]);
    w.u8(m.zone);
}
inline void Encode(Writer& w, const ItemDrop& m)
{
    w.u8(uint8_t(Msg::ItemDrop)); w.u32(m.id); w.u16(m.visit); w.u16(m.area); w.u16(m.item);
    for (float v : m.pos) w.f32(v);
    for (float v : m.quat) w.f32(v);
    w.f32(m.durability); w.u16(uint16_t(m.uses));
    w.u8(m.kind); w.u32(m.start);
    for (float v : m.kick) w.f32(v);
}
inline void Encode(Writer& w, const Survivors& m)
{
    uint8_t n = m.count > kMaxSurvivorRecs ? uint8_t(kMaxSurvivorRecs) : m.count;
    w.u8(uint8_t(Msg::Survivors)); w.u32(m.seq); w.u32(m.joinCount); w.u8(m.total); w.u8(m.first); w.u8(n);
    w.u16(m.passFrom); w.u16(m.passTo); w.u32(m.passSeq); w.u8(m.requests);
    for (int i = 0; i < n; ++i) {
        const SurvivorRec& e = m.rec[i];
        w.bytes(reinterpret_cast<const uint8_t*>(e.name), 8);
        w.u32(e.state); w.i32(e.order); w.u16(e.area); w.i32(e.hpMax); w.i32(e.hp); w.u32(e.flags); w.u32(e.bits);
        w.u8(e.d4); w.u8(e.d5);
        w.u8(e.leader);
        for (float f : e.pos) w.f32(f);
    }
}
inline void Encode(Writer& w, const EscortScene& m)
{
    w.u8(uint8_t(Msg::EscortScene)); w.u32(m.seq); w.u16(m.area); w.i32(m.reward);
}
inline void Encode(Writer& w, const ScreenOpen& m) { w.u8(uint8_t(Msg::ScreenOpen)); w.u32(m.seq); w.u8(m.reason); }
inline void Encode(Writer& w, const CompanionCmd& m)
{
    w.u8(uint8_t(Msg::Companion)); w.u32(m.seq); w.u8(m.on); w.u8(m.key);
}
inline void Encode(Writer& w, const TestScript& m)
{
    const uint8_t n = m.len > kMaxTestScript ? uint8_t(kMaxTestScript) : m.len;
    w.u8(uint8_t(Msg::TestScript)); w.u32(m.seq); w.u8(n); w.bytes(m.text, n);
}
inline void Encode(Writer& w, const ZombieGone& m)
{
    const uint8_t n = m.count > kMaxGone ? uint8_t(kMaxGone) : m.count;
    w.u8(uint8_t(Msg::ZombieGone)); w.u16(m.area); w.u16(m.visit); w.u8(n);
    for (int i = 0; i < n; ++i) { w.u16(m.id[i]); w.u8(m.gen[i]); }
    const uint8_t nh = m.halves > kMaxGoneHalves ? uint8_t(kMaxGoneHalves) : m.halves;
    w.u8(nh);
    for (int i = 0; i < nh; ++i) {
        const ZombieHalf& h = m.half[i];
        w.u8(h.entry); w.u8(h.joint); w.u8(h.form); w.u8(h.posture);
        for (float v : h.offset) w.f32(v);
        for (float v : h.atk) w.f32(v);
        for (float v : h.pos) w.f32(v);
        for (float v : h.quat) w.f32(v);
    }
}
inline void Encode(Writer& w, const NetReport& m)
{
    w.u8(uint8_t(Msg::NetReport)); w.u32(m.seq);
    for (uint16_t v : {m.windowMs, m.lossPm, m.snaps, m.queueDrops, m.seqGaps, m.seqLate, m.seqDup}) w.u16(v);
    w.i16(m.ageP95); w.i16(m.lateP95); w.u16(m.delayMs); w.u16(m.frameP95);
}
inline void Encode(Writer& w, const CallState& m)
{
    w.u8(uint8_t(Msg::Call)); w.u32(m.seq); w.u8(m.state); w.u8(m.index); w.u32(m.ring); w.u8(m.cut);
}
// A claim the host can write into its zombie: an id it gives out, finite values, and the numbers the game may use as an
// index (the hit type, the side, the shape) or a duration (hitstop) in their ranges; the other attack values get
// loose 16-bit bounds, and two take any value (+0x94 is a bit field, seen as 0x120020; +0x34 looks like a float's
// bits). The sender checks its claims with this too, so a refused one is logged where it was made, with the field.
// Contact 4-6 is the surface normal; contact 7 is world-sized for a bullet (-4753 to -7223 seen, 11-01), so it only
// needs to be finite. Null = valid.
// The record's fields (HitClaim, PartnerHit).
template <class M> inline const char* RecordProblem(const M& m)
{
    for (int i = 0; i < 4; ++i)
        if (!Finite(m.contact[i])) return "contact";
    for (int i = 4; i < 7; ++i)
        if (!(m.contact[i] >= -1.01f && m.contact[i] <= 1.01f)) return "normal";
    if (!Finite(m.contact[7])) return "contact";
    for (float v : m.dir)
        if (!(v >= -1.01f && v <= 1.01f)) return "dir";
    for (float v : m.atk)
        if (!Finite(v)) return "+0x50";
    auto in = [](int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; };
    if (!Finite(m.c30)) return "+0x30";
    if (!in(m.hitstop, 0, 600)) return "hitstop";
    if (!in(m.r7c, 0, 0xFFFF)) return "+0x7C";
    if (!in(m.damage, 0, kMaxClaimDamage)) return "damage";
    if (!in(m.type, 0, 255)) return "type";
    if (!in(m.r88, -kMaxClaimDamage, kMaxClaimDamage)) return "+0x88";
    if (!in(m.r8c, 0, 0xFFFF)) return "+0x8C";
    if (!in(m.dirClass, 0, 3)) return "side";
    if (!in(m.r98, 0, 0xFFFF)) return "+0x98";  // (+0x94 is a bit field: any value)
    if (!in(m.shape, 0, 255)) return "shape";
    return nullptr;
}
// A record's fields brought into RecordProblem's ranges: a lane that is not Finite as 0, the rest clamped (the host's
// PartnerHit: a hit on P2 is never refused for one field, an empty +0x30 or a zero-length direction's NaN lanes).
template <class M> inline void ClampRecord(M& m)
{
    auto clampf = [](float& v, float lo, float hi) { v = !(v == v) ? 0.0f : v < lo ? lo : v > hi ? hi : v; };
    auto clampi = [](int32_t& v, int32_t lo, int32_t hi) { v = v < lo ? lo : v > hi ? hi : v; };
    for (int i = 0; i < 8; ++i)
        if (!Finite(m.contact[i])) m.contact[i] = 0.0f;
    for (int i = 4; i < 7; ++i) clampf(m.contact[i], -1.0f, 1.0f);
    for (float& v : m.dir) clampf(v, -1.0f, 1.0f);
    for (float& v : m.atk)
        if (!Finite(v)) v = 0.0f;
    if (!Finite(m.c30)) m.c30 = 0.0f;
    clampi(m.hitstop, 0, 600);
    clampi(m.r7c, 0, 0xFFFF);
    clampi(m.damage, 0, kMaxClaimDamage);
    clampi(m.type, 0, 255);
    clampi(m.r88, -kMaxClaimDamage, kMaxClaimDamage);
    clampi(m.r8c, 0, 0xFFFF);
    clampi(m.dirClass, 0, 3);
    clampi(m.r98, 0, 0xFFFF);
    clampi(m.shape, 0, 255);
}
inline const char* ClaimProblem(const HitClaim& m)
{
    if (m.seq == 0) return "seq";
    if (m.target > kClaimUnit) return "target";
    if (m.zombie == 0 || m.zombie >= (m.target == kClaimUnit ? kMaxUnitId : kMaxZombieId)) return "zombie";
    return RecordProblem(m);
}
inline bool ValidClaim(const HitClaim& m) { return !ClaimProblem(m); }
// A hit effect the client can play: a known target and id, an effect in the game's table, a contact point near the
// victim and a finite normal (its w lane is world-sized for a bullet, as a claim's). Null = valid.
inline const char* HitFxProblem(const HitFx& m)
{
    if (m.target > kClaimUnit) return "target";
    if (m.id == 0 || m.id >= (m.target == kClaimUnit ? kMaxUnitId : kMaxZombieId)) return "id";
    if (m.effect < 0 || m.effect > kMaxHitEffect) return "effect";
    if (m.flags & ~kHitFxRecordBit20) return "flags";
    for (int i = 0; i < 3; ++i)
        if (!(m.contact[i] >= -kMaxHitOffset && m.contact[i] <= kMaxHitOffset)) return "contact";
    if (!Finite(m.contact[3])) return "contact";
    for (int i = 0; i < 3; ++i)
        if (!(m.normal[i] >= -1.01f && m.normal[i] <= 1.01f)) return "normal";
    if (!Finite(m.normal[3])) return "normal";
    return nullptr;
}
// Host, before HitFxProblem: an aimed shot leaves the record's two w lanes unset (NaN or a huge leftover; 11-23: every
// aimed hit's effect was "not sent (out of range: contact)"), and they go as 0, as a claim's do (FillClaim). The effect
// never keeps them (read 11-24): the nearest-joint search 0x14014B410 and the normal's turn into the joint 0x1400A1810
// read x y z only, and the contact's w ends in the effect's offset w (+0xA0), which its update 0x14070DA87 and emitter
// 0x14070C4A6 drop; the host's own game plays the same effect with the NaN. x y z are left for HitFxProblem to judge.
// True = a lane was repaired.
inline bool RepairHitFxW(HitFx& m)
{
    bool fixed = false;
    for (float* w : {&m.contact[3], &m.normal[3]})
        if (!Finite(*w)) {
            *w = 0.0f;
            fixed = true;
        }
    return fixed;
}
// A hit the client can write into its Frank's record: the record's checks, a rumble in the table and a contact point
// near the victim. The host checks with this too. Null = valid.
inline const char* PartnerHitProblem(const PartnerHit& m)
{
    if (m.session == 0) return "session";
    if (m.seq == 0) return "seq";
    if (m.loss < 0 || m.loss > kMaxVital) return "loss";
    if (m.area >= 0x1000) return "area";
    if (m.byKind > kHitByUnit || (m.byKind == kHitByNone) != (m.by == 0) ||
        m.by >= (m.byKind == kHitByUnit ? kMaxUnitId : kMaxZombieId))
        return "by";
    if (m.reacted > 1 || (!m.reacted && m.action)) return "action";
    for (int i = 0; i < 3; ++i)
        if (!(m.contact[i] >= -kMaxHitOffset && m.contact[i] <= kMaxHitOffset)) return "contact";
    if (m.r98 < 0 || m.r98 > kMaxRumble) return "rumble";
    return RecordProblem(m);
}
// The record bits that pick a zombie's stuck-item reactions: the chooser 0x14014CA70 gives bit 12 reaction 0xC and bit
// 13 reaction 0xD, and the react 0x14027BE70 calls through the record's +0x68 (the item) unchecked for both
// (0x14027C868, 0x14027C944). A claim names no item (+0x68 null), so the host clears these bits in a claim on a zombie
// and the zombie plays the next reaction in the chain. Of the claimed psychopaths only Larry's reaction reads +0x68
// unchecked (0x1402490D8, 0x14024910E): his claims are cleared too (rules::kClaimNoStuckItem); the others' keep them.
constexpr uint64_t kClaimStuckItemBits = 0x3000;
inline uint64_t ZombieClaimFlags(uint64_t flags) { return flags & ~kClaimStuckItemBits; }
// A game vector for the wire: a lane that is not Finite (an aimed shot leaves w lanes NaN) goes as 0.
inline void SaneVec(float* v, int n)
{
    for (int i = 0; i < n; ++i)
        if (!Finite(v[i])) v[i] = 0.0f;
}

// A half the receiver can apply (count: its message's lives): its entry within them, joint 8 or 9, a known form,
// Finite vectors and a unit-sized quaternion. The sender checks with this too (after SaneVec on offset and atk), and
// leaves a half out rather than lose the message's ends. Null = valid.
inline const char* HalfProblem(const ZombieHalf& h, uint8_t count)
{
    if (h.entry >= count) return "entry";
    if (h.joint != 8 && h.joint != 9) return "joint";
    if (h.form > 3) return "form";
    for (int i = 0; i < 4; ++i)
        if (!Finite(h.offset[i]) || !Finite(h.atk[i])) return "vector";
    for (float v : h.pos)
        if (!Finite(v)) return "pos";
    float q2 = 0.0f;
    for (float v : h.quat) {
        if (!(v >= -1.01f && v <= 1.01f)) return "quat";
        q2 += v * v;
    }
    if (!(q2 >= 0.9f && q2 <= 1.1f)) return "quat";  // (a rotation: CutInHalf turns it into the halves' yaw)
    return nullptr;
}

// Host: one ZombieGone of the lives [*k, n) that ended (id, gen; halved[i]: half[i] is its cut in half): up to kMaxGone
// lives and kMaxGoneHalves halves (a life whose half would be one too many starts the next message). A half HalfProblem
// refuses after SaneVec is left out and counted in *bad; its end still goes. *k moves past the lives taken.
inline void PackGone(uint16_t area, uint16_t visit, const uint16_t* id, const uint8_t* gen, const bool* halved,
                     const ZombieHalf* half, int n, int* k, ZombieGone* out, uint32_t* bad)
{
    out->area = area;
    out->visit = visit;
    out->count = out->halves = 0;
    while (*k < n && out->count < kMaxGone) {
        const int i = *k;
        if (halved[i] && out->halves == kMaxGoneHalves) break;
        if (halved[i]) {
            ZombieHalf h = half[i];
            h.entry = out->count;
            SaneVec(h.offset, 4);
            SaneVec(h.atk, 4);
            if (!HalfProblem(h, static_cast<uint8_t>(out->count + 1))) out->half[out->halves++] = h;
            else ++*bad;
        }
        out->id[out->count] = id[i];
        out->gen[out->count++] = gen[i];
        ++*k;
    }
}
template <class M> inline void EncodeRecord(Writer& w, const M& m)
{
    w.u64(m.flags);
    for (float v : m.contact) w.f32(v);
    w.f32(m.c30); w.u32(m.c34); w.u8(m.c38);
    for (float v : m.dir) w.f32(v);
    for (float v : m.atk) w.f32(v);
    for (int32_t v : {m.hitstop, m.r7c, m.damage, m.type, m.r88, m.r8c, m.dirClass, m.r94, m.r98, m.shape}) w.i32(v);
}
template <class M> inline void DecodeRecord(Reader& r, M& m)
{
    m.flags = r.u64();
    for (float& v : m.contact) v = r.f32();
    m.c30 = r.f32(); m.c34 = r.u32(); m.c38 = r.u8();
    for (float& v : m.dir) v = r.f32();
    for (float& v : m.atk) v = r.f32();
    for (int32_t* v : {&m.hitstop, &m.r7c, &m.damage, &m.type, &m.r88, &m.r8c, &m.dirClass, &m.r94, &m.r98, &m.shape})
        *v = r.i32();
}
inline void Encode(Writer& w, const HitClaim& m)
{
    w.u8(uint8_t(Msg::HitClaim)); w.u32(m.seq); w.u16(m.visit); w.u16(m.zombie); w.u8(m.gen); w.u8(m.target);
    EncodeRecord(w, m);
}
inline void Encode(Writer& w, const HitFxBatch& m)
{
    const uint8_t n = m.count > kMaxHitFxBatch ? uint8_t(kMaxHitFxBatch) : m.count;
    w.u8(uint8_t(Msg::HitFx)); w.u16(m.visit); w.u8(n);
    for (int i = 0; i < n; ++i) {
        const HitFx& f = m.fx[i];
        w.u8(f.target); w.u16(f.id); w.u8(f.gen); w.u32(f.time); w.i32(f.effect); w.u8(f.flags);
        for (float v : f.contact) w.f32(v);
        for (float v : f.normal) w.f32(v);
    }
}
inline void Encode(Writer& w, const PartnerHit& m)
{
    w.u8(uint8_t(Msg::PartnerHit)); w.u32(m.session); w.u32(m.seq); w.u32(m.total); w.i32(m.loss); w.u16(m.area);
    w.u32(m.time); w.u8(m.byKind); w.u8(m.byGen); w.u16(m.by); w.u8(m.reacted); w.u8(m.action);
    EncodeRecord(w, m);
}
inline void Encode(Writer& w, const SurvivorNotice& m)
{
    w.u8(uint8_t(Msg::SurvivorNotice)); w.u32(m.seq); w.u8(m.kind); w.u8(m.sub); w.bytes(m.name, sizeof(m.name));
}
inline void Encode(Writer& w, const SurvivorSeen& m) { w.u8(uint8_t(Msg::SurvivorSeen)); w.bytes(m.name, sizeof(m.name)); }
inline void Encode(Writer& w, const ItemPickup& m)
{
    w.u8(uint8_t(Msg::ItemPickup)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area); w.u16(m.item);
    for (float v : m.pos) w.f32(v);
    w.u32(m.start); w.u8(m.startBy);
    w.u16(m.unit); w.u8(m.unitGen);
}
// An ItemMoved the receiver takes: a sequence, an area, an item id, finite places and a rotation. The sender checks with
// this too. Null = valid.
inline const char* ItemMovedProblem(const ItemMoved& m)
{
    if (m.seq == 0) return "sequence";
    if (m.area >= 0x1000) return "area";
    if (m.item >= kMaxItemId) return "item";
    for (int k = 0; k < 3; ++k) {
        if (!(m.from[k] > -kMaxCoord && m.from[k] < kMaxCoord)) return "from";  // (and NaN)
        if (!(m.pos[k] > -kMaxCoord && m.pos[k] < kMaxCoord)) return "to";
    }
    float n2 = 0.0f;
    for (float v : m.quat) {
        if (!(v >= -1.01f && v <= 1.01f)) return "rotation";  // also rejects NaN
        n2 += v * v;
    }
    return n2 > 0.9f && n2 < 1.1f ? nullptr : "rotation";
}
inline void Encode(Writer& w, const ItemMoved& m)
{
    w.u8(uint8_t(Msg::ItemMoved)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area); w.u16(m.item);
    for (float v : m.from) w.f32(v);
    for (float v : m.pos) w.f32(v);
    for (float v : m.quat) w.f32(v);
}
// A queen take the receiver acts on: a sequence, a kind, an area, known flags, finite places (a home of 0 when none is
// told), and `seen` / `ref` as the kind has them (any visit). The sender checks with this too. Null = valid.
inline const char* QueenTakeProblem(const QueenTake& m)
{
    if (m.seq == 0) return "sequence";
    if (m.kind > kQueenRefused) return "kind";
    if (m.area >= 0x1000) return "area";
    if (m.flags & ~kQueenHomeKnown) return "flags";
    for (int k = 0; k < 3; ++k) {
        if (!(m.home[k] > -kMaxCoord && m.home[k] < kMaxCoord)) return "home";  // (and NaN)
        if (!(m.flags & kQueenHomeKnown) && m.home[k] != 0.0f) return "home";
        if (!(m.pos[k] > -kMaxCoord && m.pos[k] < kMaxCoord)) return "place";
    }
    if (m.kind == kQueenTook ? m.ref != 0 : m.ref == 0 || m.seen == 0) return "reference";
    return nullptr;
}
inline const char* BonusPaidProblem(const BonusPaid& m)
{
    if (m.seq == 0) return "sequence";
    if (m.key < kBonusKeyMin || m.key > kBonusKeyMax) return "key";
    if (m.amount < 1 || m.amount > 100000) return "amount";
    if (m.banner >= 0x200) return "banner";
    return nullptr;
}
inline void Encode(Writer& w, const BonusPaid& m)
{
    w.u8(uint8_t(Msg::BonusPaid)); w.u32(m.seq); w.u16(m.key); w.u32(uint32_t(m.amount)); w.u32(m.banner);
}
inline const char* SandbagBreakProblem(const SandbagBreak& m)
{
    if (m.seq == 0) return "sequence";
    if (m.area >= 0x1000) return "area";
    for (float v : m.pos)
        if (!Finite(v)) return "position";
    return nullptr;
}
inline const char* NpcGiveProblem(const NpcGive& m)
{
    if (m.seq == 0) return "sequence";
    if (m.kind > kTalkAsk) return "kind";
    if (m.kind == kTalkAsk && m.item != 0) return "item";
    if (m.npc == 0 || m.npc >= kMaxUnitId) return "character";
    if (m.item >= 0x200) return "item";
    if (m.kind != kGiveVerdict ? (m.verdict != 0 || m.ref != 0) : (m.verdict >= kGiveVerdicts || m.ref == 0))
        return "verdict";
    return nullptr;
}
inline void Encode(Writer& w, const NpcGive& m)
{
    w.u8(uint8_t(Msg::NpcGive)); w.u32(m.seq); w.u8(m.kind); w.u16(m.npc); w.u16(m.item); w.u8(m.verdict); w.u32(m.ref);
}
inline void Encode(Writer& w, const SandbagBreak& m)
{
    w.u8(uint8_t(Msg::SandbagBreak)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area);
    for (float v : m.pos) w.f32(v);
}
inline void Encode(Writer& w, const QueenTake& m)
{
    w.u8(uint8_t(Msg::QueenTake)); w.u32(m.seq); w.u16(m.visit); w.u8(m.kind); w.u16(m.area); w.u8(m.flags);
    for (float v : m.home) w.f32(v);
    for (float v : m.pos) w.f32(v);
    w.u32(m.seen); w.u32(m.ref);
}
// A break the receiver can apply: a sequence, an area, an item id, known flags and a finite position. The sender checks
// with this too. Null = valid.
inline const char* ItemBreakProblem(const ItemBreak& m)
{
    if (m.seq == 0) return "seq";
    if (m.area >= 0x1000) return "area";
    if (m.item >= kMaxItemId) return "item";
    if (m.flags > (kBreakClaim | kBreakArm | kBreakQueen | kBreakShow | kBreakThrow)) return "flags";
    if ((m.flags & kBreakThrow) && (m.flags & ~(kBreakClaim | kBreakThrow))) return "flags";
    if ((m.flags & kBreakThrow) ? m.pad >= kMaxUseRecord : m.pad != 0) return "pad";
    if (m.flags & kBreakThrow) {
        float yaw;
        memcpy(&yaw, &m.arm, sizeof(yaw));
        if (!Finite(yaw) || yaw < -100.0f || yaw > 100.0f) return "facing";
    }
    for (float v : m.pos)
        if (!Finite(v)) return "position";
    return nullptr;
}
inline void Encode(Writer& w, const ItemBreak& m)
{
    w.u8(uint8_t(Msg::ItemBreak)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area); w.u16(m.item); w.u8(m.flags);
    w.u8(m.pad); w.u32(m.arm);
    for (float v : m.pos) w.f32(v);
}
inline void Encode(Writer& w, const AppliancePut& m)
{
    w.u8(uint8_t(Msg::AppliancePut)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area); w.u8(m.cls);
    for (float v : m.pos) w.f32(v);
    w.u16(m.item); w.u8(m.slot); w.u8(m.book); w.u8(m.flags);
}
inline void Encode(Writer& w, const ApplianceState& m)
{
    w.u8(uint8_t(Msg::ApplianceState)); w.u32(m.seq); w.u16(m.visit); w.u16(m.area); w.u8(m.cls);
    for (float v : m.pos) w.f32(v);
    w.u8(static_cast<uint8_t>(m.s0)); w.u8(static_cast<uint8_t>(m.s1)); w.u8(m.phase); w.u8(m.hostHas);
    w.u32(m.ackPut);
}
inline void Encode(Writer& w, const TankHit& m)
{
    w.u8(uint8_t(Msg::TankHit)); w.u32(m.seq); w.u16(m.visit); w.u8(m.mask); w.i32(m.damage);
}
inline void Encode(Writer& w, const TankState& m)
{
    w.u8(uint8_t(Msg::TankState)); w.u16(m.visit); w.u32(m.time); w.i32(m.vital); w.i32(m.partA); w.i32(m.partB);
    w.u8(m.partFlags); w.u8(m.flags); w.u16(m.tankMotion); w.f32(m.tankFrame); w.f32(m.tankSpeed); w.u8(m.jeepLagMs);
    w.f32(m.jeepFrame); w.f32(m.jeepSpeed); w.u8(m.mainState); w.u8(m.droneState);
}
inline void Encode(Writer& w, const TankAttack& m)
{
    w.u8(uint8_t(Msg::TankAttack)); w.u32(m.seq); w.u16(m.visit); w.u8(m.kind); w.u8(m.arg); w.u8(m.serial);
    w.u32(m.time);
}
inline void Encode(Writer& w, const TankGun& m)
{
    w.u8(uint8_t(Msg::TankGun)); w.u16(m.area);
    for (float f : m.quat) w.f32(f);
    w.u8(m.flags); w.f32(m.jeepFrame); w.f32(m.tankFrame); w.u16(m.shots);
}
inline void Encode(Writer& w, const TankFx& m)
{
    const uint8_t n = m.count > kTankFxMax ? uint8_t(kTankFxMax) : m.count;
    w.u8(uint8_t(Msg::TankFx)); w.u16(m.visit); w.u8(n);
    for (int i = 0; i < n; ++i) {
        for (float f : m.hit[i].pos) w.f32(f);
        w.u8(m.hit[i].kind);
    }
}
inline void Encode(Writer& w, const UnitThrow& m)
{
    w.u8(uint8_t(Msg::UnitThrow)); w.u32(m.seq); w.u16(m.visit); w.u16(m.id); w.u8(m.gen); w.u8(m.cls); w.u8(m.event);
    w.u8(m.n);
    for (float f : m.pos) w.f32(f);
    for (float f : m.vel) w.f32(f);
    w.f32(m.fuse);
}
inline void Encode(Writer& w, const KentGrade& m)
{
    w.u8(uint8_t(Msg::KentGrade)); w.u32(m.event); w.u32(m.score); w.u8(m.genre); w.u8(m.final);
}
inline void Encode(Writer& w, const UnitFire& m)
{
    const uint8_t n = m.count > kUnitFireMax ? uint8_t(kUnitFireMax) : m.count;
    w.u8(uint8_t(Msg::UnitFire)); w.u16(m.visit); w.u8(n);
    for (int i = 0; i < n; ++i) {
        w.u16(m.u[i].id); w.u8(m.u[i].gen); w.u16(m.u[i].shots);
        for (float f : m.u[i].aim) w.f32(f);
    }
}
inline void Encode(Writer& w, const StoryTake& m)
{
    w.u8(uint8_t(Msg::StoryTake)); w.u32(m.seq); w.u16(m.area); w.u8(m.kind); w.u8(m.index);
    for (float v : m.pos) w.f32(v);
}
inline void Encode(Writer& w, const QueenCount& m)
{
    w.u8(uint8_t(Msg::QueenCount)); w.u32(m.seq); w.u8(m.kind); w.u8(m.situation); w.u32(m.ack);
}
inline void Encode(Writer& w, const Grab& m)
{
    w.u8(uint8_t(Msg::Grab)); w.u32(m.seq); w.u16(m.zombie); w.u8(m.gen); w.u8(m.kind); w.u8(m.state); w.u8(m.behind);
    w.u8(m.flags);
    for (float f : m.pos) w.f32(f);
    for (float f : m.quat) w.f32(f);
    w.u32(m.rno);
    w.u8(m.escape);
}
inline void Encode(Writer& w, const HoldPose& m)
{
    w.u8(uint8_t(Msg::HoldPose)); w.u32(m.time); w.u16(m.unit); w.u8(m.gen);
    for (float f : m.pos) w.f32(f);
    for (float f : m.quat) w.f32(f);
    w.u32(m.rno);
}
inline void Encode(Writer& w, const LogLines& m)
{
    const uint16_t n = m.len > kMaxLogText ? uint16_t(kMaxLogText) : m.len;
    w.u8(uint8_t(Msg::LogLines)); w.u32(m.seq); w.u16(m.dropped); w.u16(n); w.bytes(m.text, n);
}
inline void Encode(Writer& w, const KillCredit& m)
{
    w.u8(uint8_t(Msg::KillCredit)); w.u32(m.seq); w.u16(m.zombie); w.u8(m.flags); w.u16(m.pp);
}
inline void Encode(Writer& w, const PlayerStats& m)
{
    w.u8(uint8_t(Msg::Stats));
    for (uint16_t v : m.a) w.u16(v);
    for (float v : m.b) w.f32(v);
    w.u16(m.c1362); w.u16(m.c1364); w.u32(m.f14a0);
    for (uint32_t v : m.e14a4) w.u32(v);
    w.f32(m.f153c); w.f32(m.f1540);
    w.u8(m.level);
    w.bytes(m.name, kPlayerNameBytes);
}

// --- decoders: called after the type byte; false = malformed ---

inline bool Decode(Reader& r, Hello& m)
{
    m.protocol = r.u16(); m.modVersion = r.u32(); m.exeBuildHash = r.u32(); r.bytes(m.nonce, kNonceSize);
    return r.done();
}
// A clear Hello that reads as one of a DRCoop build (all builds share this layout), as far as that shows without the
// password: it decodes to the byte, names the protocol of its own header and a mod version. Only those count as a
// partner with another version (Session::VersionRefusals); any Hello of another version is refused all the same.
inline bool HelloWellFormed(const uint8_t* payload, size_t len, uint16_t headerVersion)
{
    if (len < 1 || payload[0] != uint8_t(Msg::Hello)) return false;
    Reader r(payload + 1, len - 1);
    Hello h;
    return Decode(r, h) && h.protocol == headerVersion && h.modVersion != 0;
}
inline bool Decode(Reader& r, Challenge& m)
{
    r.bytes(m.salt, kNonceSize); r.bytes(m.nonce, kNonceSize); r.bytes(m.clientNonce, kNonceSize);
    return r.done();
}
inline bool Decode(Reader& r, Auth& m) { r.bytes(m.clientNonce, kNonceSize); r.bytes(m.hostNonce, kNonceSize); return r.done(); }
inline bool Decode(Reader& r, Welcome& m)
{
    m.hostArea = r.u32(); m.playerSlot = r.u8();
    return r.done() && m.playerSlot >= 1 && m.playerSlot <= 1;
}
inline bool DecodeDeny(Reader& r, DenyReason& reason)
{
    uint8_t v = r.u8();
    reason = DenyReason(v);
    return r.done() && v >= 1 && v <= 4;
}
inline bool Decode(Reader& r, Ping& m) { m.time = r.u32(); return r.done(); }
inline bool Decode(Reader& r, Pong& m) { m.time = r.u32(); m.peerTime = r.u32(); return r.done(); }
// m.data points into the reader's buffer: copy it before the buffer goes away.
inline bool Decode(Reader& r, BlobChunk& m, const uint8_t* payload, size_t payloadLen)
{
    m.id = r.u32(); m.total = r.u32(); m.offset = r.u32(); m.len = r.u16();
    if (!r.ok() || m.id == 0 || m.total == 0 || m.total > kMaxBlob || m.len == 0 || m.len > kBlobChunk ||
        m.offset > m.total || m.len > m.total - m.offset)
        return false;
    size_t at = payloadLen - m.len;  // the bytes are the rest of the payload
    if (at != 1 + 14) return false;
    m.data = payload + at;
    return true;
}
inline bool Decode(Reader& r, Input& m)
{
    m.frame = r.u32(); m.time = r.u32(); m.player = r.u8();
    m.pad.actions = r.u64();
    m.pad.lx = r.i16(); m.pad.ly = r.i16(); m.pad.rx = r.i16(); m.pad.ry = r.i16();
    m.pad.lt = r.u8(); m.pad.rt = r.u8();
    return r.done() && m.player <= 1;
}
// A state's start ring by value (the count, truncation and trailing bytes are the decoder's): mode 0-3, an action
// below kStartActions, an item or none, known flags, ages at most kMaxStartAgeMs and never more than the entry before,
// a length only when ended and at most its age. A bad one drops the ring only (startCount 0), never the state.
inline bool StartRingOk(const PlayerState& m)
{
    for (uint32_t i = 0; i < m.startCount; ++i) {
        const StartEntry& e = m.starts[i];
        if (e.mode > 3 || e.action >= kStartActions || (e.item >= kMaxItemId && e.item != 0xFFFF) ||
            (e.flags & ~kStartFlagsAll) || e.ageMs > kMaxStartAgeMs || e.lenMs > e.ageMs ||
            (e.lenMs && !(e.flags & kStartEnded)))
            return false;
        if (i && e.ageMs > m.starts[i - 1].ageMs) return false;
    }
    return true;
}
// A state's shot rays by value (the count, truncation and trailing bytes are the decoder's): an index below
// kMaxShotRayIndex, known flags, a serial among the state's last kMaxShotRayLag shots, (serial, index) rising (oldest
// first, no repeats), a finite start within kMaxShotRayReach of the state's place, a flight neither zero nor faster than
// kMaxShotRaySpeed. A bad one drops the rays only (rayCount 0), never the state; the sender leaves out only the bad
// ones (KeepGoodShotRays), so it never sends what this would drop. Null: good; else what is wrong.
inline const char* ShotRayProblem(const PlayerState& m, const ShotRay& s, const ShotRay* prev)  // (prev: the one before)
{
    if (s.index >= kMaxShotRayIndex) return "an index past a shot's shells";
    if (s.flags & ~kShotRayFlagsAll) return "unknown flags";
    if (static_cast<uint16_t>(m.shots - s.serial) >= kMaxShotRayLag) return "a serial not among the last shots";
    if (prev) {
        const int16_t d = static_cast<int16_t>(static_cast<uint16_t>(s.serial - prev->serial));
        if (d < 0 || (d == 0 && s.index <= prev->index)) return "out of order or repeated";
    }
    float reach = 0.0f, speed = 0.0f;
    for (int k = 0; k < 3; ++k) {
        if (!Finite(s.start[k]) || !Finite(s.flight[k])) return "not a number or out of the world";
        reach += (s.start[k] - m.pos[k]) * (s.start[k] - m.pos[k]);
        speed += s.flight[k] * s.flight[k];
    }
    if (!(reach <= kMaxShotRayReach * kMaxShotRayReach)) return "a start far from the Frank";
    if (!(speed > 0.0f) || !(speed <= kMaxShotRaySpeed * kMaxShotRaySpeed)) return "no flight, or too fast";
    return nullptr;
}
inline const char* ShotRaysProblem(const PlayerState& m)
{
    for (uint32_t i = 0; i < m.rayCount; ++i)
        if (const char* why = ShotRayProblem(m, m.rays[i], i ? &m.rays[i - 1] : nullptr)) return why;
    return nullptr;
}
// The sender's pass: each ray ShotRaysProblem would refuse is left out (each kept one is checked against the one kept
// before it), the rest stay in order. Returns how many went; `why` gets the first one's reason.
inline uint32_t KeepGoodShotRays(PlayerState& m, const char** why = nullptr)
{
    const uint32_t n = m.rayCount;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (const char* w = ShotRayProblem(m, m.rays[i], kept ? &m.rays[kept - 1] : nullptr)) {
            if (why && !*why) *why = w;
            continue;
        }
        if (kept != i) m.rays[kept] = m.rays[i];
        ++kept;
    }
    m.rayCount = static_cast<uint8_t>(kept);
    return n - kept;
}
inline bool Decode(Reader& r, PlayerState& m)
{
    m.frame = r.u32(); m.time = r.u32();
    const uint8_t who = r.u8();
    m.player = who & 0x3F;
    m.photo = (who & 0x80) != 0;
    m.testGod = (who & 0x40) != 0;
    m.flags = r.u8(); m.area = r.u16();
    for (float& f : m.pos) f = r.f32();
    for (float& f : m.quat) f = r.f32();
    m.vital = r.i32(); m.vitalMax = r.i32(); m.heldItem = r.u16();
    m.motion = r.u16(); m.motionFrame = r.u16() / 4.0f; m.rno = r.u32();
    for (float& f : m.camEye) f = r.f32();
    for (float& f : m.camAt) f = r.f32();
    m.camPitch = r.f32(); m.camYaw = r.f32();
    for (int k = 0; k < 2; ++k) {
        m.upper[k] = r.u16();
        m.upperFrame[k] = r.u16() / 4.0f;
    }
    m.rideId = r.u16(); m.rideGen = r.u8();
    for (float& f : m.ridePos) f = r.f32();
    for (float& f : m.rideQuat) f = r.f32();
    m.hitAck = r.u32();
    m.shots = r.u16();
    m.rideSeat = r.u8(); m.rideRiders = r.u8();
    m.carryId = r.u16(); m.carryGen = r.u8();
    m.wpAt = r.u32(); m.wpSeq = r.u8();
    for (float& f : m.wpPoint) f = r.f32();
    m.callAt = r.u32();
    m.rejoin = r.u8();
    m.startSeq = r.u8(); m.startCount = r.u8();
    if (m.startCount > kMaxStartEntries) return false;
    for (uint32_t i = 0; i < kMaxStartEntries; ++i) {
        StartEntry& e = m.starts[i];
        if (i >= m.startCount) {
            e = StartEntry();
            continue;
        }
        e.mode = r.u8(); e.action = r.u8(); e.cause = r.u8(); e.flags = r.u8();
        e.item = r.u16(); e.motion = r.u16(); e.ageMs = r.u16(); e.lenMs = r.u16();
    }
    m.rayCount = r.u8();
    if (m.rayCount > kMaxShotRays) return false;
    for (uint32_t i = 0; i < kMaxShotRays; ++i) {
        ShotRay& s = m.rays[i];
        if (i >= m.rayCount) {
            s = ShotRay();
            continue;
        }
        s.serial = r.u16(); s.index = r.u8(); s.flags = r.u8();
        for (float& f : s.start) f = r.f32();
        for (float& f : s.flight) f = r.f32();
    }
    m.putDowns = r.u8();
    m.unseenCount = r.u8();
    if (m.unseenCount > kMaxUnseen) return false;
    for (uint32_t i = 0; i < kMaxUnseen; ++i) {
        m.unseen[i] = i < m.unseenCount ? r.u16() : 0;
        if (i < m.unseenCount && !(m.unseen[i] & 0x7FFF)) return false;  // (an id is never 0)
    }
    bool camOk = m.camYaw == m.camYaw && m.camYaw > -100.0f && m.camYaw < 100.0f && Finite(m.camPitch);  // (rejects NaN)
    for (int k = 0; k < 3; ++k) camOk = camOk && Finite(m.camEye[k]) && Finite(m.camAt[k]);
    if (!camOk) m.camYaw = kNoCamera;  // (no usable camera: the receiver keeps its own)
    if (m.area == kAreaTitle) {  // at its title: nothing else counts, and nothing else is kept
        if (!r.done() || m.player > 1 || m.flags != 0 || m.rejoin > kRejoinHold) return false;
        const PlayerState blank;
        const uint32_t frame = m.frame, time = m.time;
        const uint8_t player = m.player, rejoin = m.rejoin;
        m = blank;
        m.frame = frame; m.time = time; m.player = player; m.flags = 0; m.area = kAreaTitle; m.rejoin = rejoin;
        return true;
    }
    m.rejoin = 0;  // (only a title state carries it)
    if (!r.done() || m.player > 1 || m.area >= 0x1000 || (m.flags & ~(kStateHasTransform | kStateDowned | kStateDead | kStateRestrained | kStateLoaded | kStateCutscene | kStateSkipVote |
                                                                                               kStatePaused)) != 0) return false;
    if (!StartRingOk(m)) m.startCount = 0;  // (only the ring is dropped)
    if (ShotRaysProblem(m)) m.rayCount = 0;  // (only the rays are dropped)
    if (m.heldItem != 0xFFFF && m.heldItem >= kMaxItemId) return false;
    if (m.rideId >= kMaxUnitId) return false;
    for (float f : m.ridePos) if (!(f >= -kMaxRideOffset && f <= kMaxRideOffset)) return false;
    for (float f : m.rideQuat) if (!(f >= -1.01f && f <= 1.01f)) return false;
    if (m.rideSeat > kMaxRideSeat || m.rideRiders > kMaxRideRiders) return false;
    if (m.carryId >= kMaxUnitId) return false;
    if (m.carryId == 0) m.carryGen = 0;
    for (float f : m.wpPoint) if (!Finite(f)) m.wpAt = 0;  // (not a place: only the waypoint is dropped)
    if (m.wpAt == 0) {  // (no waypoint: nothing else of it counts)
        m.wpSeq = 0;
        for (float& f : m.wpPoint) f = 0.0f;
    }
    if (m.rideSeat) m.rideRiders = 0;  // (a passenger's state says nothing of the seats)
    if (m.rideId == 0) {  // (no ride: nothing else counts)
        m.rideGen = 0;
        memset(m.ridePos, 0, sizeof(m.ridePos));
        m.rideQuat[0] = m.rideQuat[1] = m.rideQuat[2] = 0.0f;
        m.rideQuat[3] = 1.0f;
        m.rideSeat = m.rideRiders = 0;
    }
    for (float f : m.pos) if (!Finite(f)) return false;
    for (float f : m.quat) if (!(f == f) || f > 1.01f || f < -1.01f) return false;
    return m.vitalMax > 0 && m.vitalMax <= kMaxVital && m.vital >= 0 && m.vital <= m.vitalMax;
}
inline bool Decode(Reader& r, AreaChange& m)
{
    m.id = r.u32(); m.fromArea = r.u16(); m.area = r.u16(); m.entry = r.u32();
    for (float& f : m.exitA) f = r.f32();
    for (float& f : m.exitB) f = r.f32();
    m.carry = r.u8();
    for (float& f : m.carryAt) f = r.f32();
    if (!r.done() || m.id == 0 || m.area >= 0x1000 || m.entry >= 0x10000 || m.carry > kMaxCarry) return false;
    if (m.fromArea >= 0x1000 && m.fromArea != 0xFFFF) return false;
    for (float f : m.exitA) if (!Finite(f)) return false;
    for (float f : m.exitB) if (!Finite(f)) return false;
    for (float f : m.carryAt) if (!Finite(f)) return false;
    return true;
}
constexpr uint32_t kMaxClock = 2592000u * 30;  // 30 game days
inline bool Decode(Reader& r, WorldTick& m)
{
    m.clock = r.u32(); m.caseTimer = r.u32(); m.mode = r.u8(); m.step = r.u8(); m.gameMode = r.u32();
    m.stage = r.u32(); m.setupArea = r.u16(); m.setupSerial = r.u16(); m.setupRows = r.u32(); m.setupCurrent = r.u8();
    m.setupAgeMs = r.u32();
    return r.done() && m.clock < kMaxClock && m.caseTimer < kMaxClock && m.gameMode < 0x100 && m.stage < kMaxStage &&
           m.setupRows < (1u << kStoryRowBits) && m.setupCurrent <= 1 && m.setupAgeMs <= kMaxSetupAgeMs &&
           (m.setupSerial || (!m.setupRows && !m.setupCurrent && !m.setupAgeMs));
}
inline bool Decode(Reader& r, FlagBank& m) { r.bytes(m.bits, kFlagBytes); return r.done(); }
inline bool Decode(Reader& r, FlagSet& m)
{
    m.index = r.u16(); m.value = r.u8();
    return r.done() && m.index < kFlagBytes * 8 && m.value <= 1;
}
inline void Encode(Writer& w, const Digest& m)
{
    w.u8(uint8_t(Msg::Digest)); w.u32(m.time); w.u16(m.area); w.u16(m.visit); w.u16(m.zombies); w.u32(m.flagHash);
    w.u32(m.clock); w.u32(m.p2Time); for (float f : m.p2Pos) w.f32(f);
}
inline bool Decode(Reader& r, Digest& m)
{
    m.time = r.u32(); m.area = r.u16(); m.visit = r.u16(); m.zombies = r.u16(); m.flagHash = r.u32(); m.clock = r.u32();
    m.p2Time = r.u32(); for (float& f : m.p2Pos) f = r.f32();
    if (!r.done() || m.area >= 0x1000) return false;
    for (float f : m.p2Pos) if (!Finite(f)) return false;
    return true;
}
inline void Encode(Writer& w, const Roster& m)
{
    uint8_t n = m.count > kMaxRosterZombies ? uint8_t(kMaxRosterZombies) : m.count;
    w.u8(uint8_t(Msg::Roster)); w.u32(m.time); w.u16(m.area); w.u16(m.visit); w.u16(m.total); w.u8(n);
    for (int i = 0; i < n; ++i) {
        const RosterZombie& e = m.z[i];
        w.u16(e.id); w.u8(e.gen); w.u32(e.cls); for (float f : e.pos) w.f32(f); w.i16(e.vital); w.u8(e.mode); w.u8(e.action);
        w.u8(e.age); w.u16(e.motion); w.u8(e.look);
    }
}
inline bool Decode(Reader& r, Roster& m)
{
    m.time = r.u32(); m.area = r.u16(); m.visit = r.u16(); m.total = r.u16(); m.count = r.u8();
    if (!r.ok() || m.area >= 0x1000 || m.count > kMaxRosterZombies || m.total >= kMaxRosterTotal || m.count > m.total)
        return false;
    for (int i = 0; i < m.count; ++i) {
        RosterZombie& e = m.z[i];
        e.id = r.u16(); e.gen = r.u8(); e.cls = r.u32(); for (float& f : e.pos) f = r.f32(); e.vital = r.i16();
        e.mode = r.u8(); e.action = r.u8();
        e.age = r.u8(); e.motion = r.u16(); e.look = r.u8();
        if (!r.ok() || e.id == 0 || e.id >= kMaxZombieId) return false;
        for (float f : e.pos) if (!Finite(f)) return false;
    }
    return r.done();
}

inline bool Decode(Reader& r, LogLines& m)
{
    m.seq = r.u32(); m.dropped = r.u16(); m.len = r.u16();
    if (!r.ok() || m.len > kMaxLogText) return false;
    r.bytes(m.text, m.len);
    return r.done() && m.seq != 0;
}
inline bool Decode(Reader& r, ItemDrop& m)
{
    m.id = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.item = r.u16();
    for (float& v : m.pos) v = r.f32();
    for (float& v : m.quat) v = r.f32();
    m.durability = r.f32(); m.uses = int16_t(r.u16());
    m.kind = r.u8(); m.start = r.u32();
    for (float& v : m.kick) v = r.f32();
    if (!r.done() || m.id == 0 || m.area >= 0x1000 || m.item >= kMaxItemId) return false;
    if (!(m.durability >= -1.0f && m.durability < kMaxDurability) || m.uses < -1) return false;  // (and NaN)
    if (m.kind > kDropLimb || (m.kind != kDropRest && m.start != 0) || m.start == m.id) return false;
    for (float v : m.kick)
        if (!(v > -kMaxKick && v < kMaxKick) || (m.kind != kDropLimb && v != 0.0f)) return false;  // (and NaN)
    for (float v : m.pos)
        if (!(v > -kMaxCoord && v < kMaxCoord)) return false;
    float n2 = 0.0f;
    for (float v : m.quat) {
        if (!(v >= -1.01f && v <= 1.01f)) return false;  // also rejects NaN
        n2 += v * v;
    }
    return n2 > 0.9f && n2 < 1.1f;
}
inline bool Decode(Reader& r, Survivors& m)
{
    m.seq = r.u32(); m.joinCount = r.u32(); m.total = r.u8(); m.first = r.u8(); m.count = r.u8();
    m.passFrom = r.u16(); m.passTo = r.u16(); m.passSeq = r.u32(); m.requests = r.u8();
    if (!r.ok() || m.seq == 0 || m.count > kMaxSurvivorRecs || m.total > kMaxSurvivors || m.first + m.count > m.total ||
        m.joinCount > 1000 || m.passFrom >= 0x1000 || m.passTo >= 0x1000 || (m.passSeq == 0 && (m.passFrom || m.passTo))
        || (m.requests & ~kRequestBits))
        return false;
    for (int i = 0; i < m.count; ++i) {
        SurvivorRec& e = m.rec[i];
        r.bytes(reinterpret_cast<uint8_t*>(e.name), 8);
        e.state = r.u32(); e.order = r.i32(); e.area = r.u16(); e.hpMax = r.i32(); e.hp = r.i32(); e.flags = r.u32();
        e.bits = r.u32();
        e.d4 = r.u8(); e.d5 = r.u8(); e.leader = r.u8();
        for (float& f : e.pos) f = r.f32();
        if (!r.ok()) return false;
        // One odd record (an empty slot, a value out of range) is skipped (name cleared), not the whole part.
        bool bad = e.state > 64 || e.area >= 0x1000 || e.hpMax < 0 || e.hpMax > kMaxVital || e.hp < -kMaxVital ||
                   e.hp > kMaxVital || e.d4 > 1 || e.d5 > 1 || e.leader > 2 || !(e.pos[3] == e.pos[3]);
        for (char c : e.name)
            if (c != 0 && (c < 0x20 || c > 0x7E)) bad = true;
        for (int k = 0; k < 3; ++k)
            if (!Finite(e.pos[k])) bad = true;
        if (bad) memset(e.name, 0, sizeof(e.name));
    }
    return r.done();
}
inline bool Decode(Reader& r, EscortScene& m)
{
    m.seq = r.u32(); m.area = r.u16(); m.reward = r.i32();
    return r.done() && m.seq != 0 && m.area < 0x1000 && m.reward >= 0 && m.reward <= 10000000;
}
inline bool Decode(Reader& r, ScreenOpen& m)
{
    m.seq = r.u32(); m.reason = r.u8();
    return r.done() && m.seq != 0 && m.reason > 1 && m.reason != 7 && m.reason < 0x40;  // (1 and 7: menus of one's own)
}
inline bool Decode(Reader& r, CallState& m)
{
    m.seq = r.u32(); m.state = r.u8(); m.index = r.u8(); m.ring = r.u32(); m.cut = r.u8();
    return r.done() && m.seq != 0 && m.state <= 3 && m.index < kMaxCallIndex && m.ring != 0 && m.cut <= 2;
}
inline bool Decode(Reader& r, SurvivorNotice& m)
{
    m.seq = r.u32(); m.kind = r.u8(); m.sub = r.u8(); r.bytes(m.name, sizeof(m.name));
    if (!r.done() || m.seq == 0 || m.kind == 0 || m.kind > 9) return false;
    if (m.kind == 4 || m.kind == 8) {  // (a request: the replay sets the end / won flags of the scoop `sub` names)
        for (char c : m.name)
            if (c != 0) return false;
        const bool fails = m.sub == 0x60 || m.sub == 0x61;
        return m.kind == 4 ? fails : fails || (m.sub >= 0x63 && m.sub <= 0x66);
    }
    if (m.name[0] == 0 || m.name[sizeof(m.name) - 1] != 0) return false;
    for (char c : m.name)
        if (c != 0 && (c < 0x20 || c > 0x7E)) return false;
    return true;
}
inline bool Decode(Reader& r, SurvivorSeen& m)
{
    r.bytes(m.name, sizeof(m.name));
    return r.done() && !SurvivorSeenProblem(m);
}
inline bool Decode(Reader& r, CompanionCmd& m)
{
    m.seq = r.u32(); m.on = r.u8(); m.key = r.u8();
    return r.done() && m.seq != 0 && m.on <= 2 && (m.key == 0 || m.key == 0x01 || m.key == 0x39);
}
inline bool Decode(Reader& r, TestScript& m)
{
    m.seq = r.u32(); m.len = r.u8();
    if (!r.ok() || m.seq == 0 || m.len == 0 || m.len > kMaxTestScript) return false;
    r.bytes(m.text, m.len);
    m.text[m.len] = 0;
    if (!r.done()) return false;
    for (uint8_t i = 0; i < m.len; ++i) {
        const uint8_t c = static_cast<uint8_t>(m.text[i]);
        if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
}
inline bool Decode(Reader& r, ZombieGone& m)
{
    m.area = r.u16(); m.visit = r.u16(); m.count = r.u8();
    if (!r.ok() || m.area >= 0x1000 || m.count == 0 || m.count > kMaxGone) return false;
    for (int i = 0; i < m.count; ++i) {
        m.id[i] = r.u16(); m.gen[i] = r.u8();
        if (!r.ok() || m.id[i] == 0 || m.id[i] >= kMaxZombieId) return false;
    }
    m.halves = r.u8();
    if (!r.ok() || m.halves > kMaxGoneHalves) return false;
    for (int i = 0; i < m.halves; ++i) {
        ZombieHalf& h = m.half[i];
        h.entry = r.u8(); h.joint = r.u8(); h.form = r.u8(); h.posture = r.u8();
        for (float& v : h.offset) v = r.f32();
        for (float& v : h.atk) v = r.f32();
        for (float& v : h.pos) v = r.f32();
        for (float& v : h.quat) v = r.f32();
        if (!r.ok() || HalfProblem(h, m.count) || (i && h.entry <= m.half[i - 1].entry)) return false;
    }
    return r.done();
}
inline bool Decode(Reader& r, NetReport& m)
{
    m.seq = r.u32();
    for (uint16_t* v : {&m.windowMs, &m.lossPm, &m.snaps, &m.queueDrops, &m.seqGaps, &m.seqLate, &m.seqDup}) *v = r.u16();
    m.ageP95 = r.i16(); m.lateP95 = r.i16(); m.delayMs = r.u16(); m.frameP95 = r.u16();
    return r.done() && m.seq != 0 && m.windowMs <= 60000 && m.lossPm <= 1000 && m.delayMs <= 10000;
}
inline bool Decode(Reader& r, HitClaim& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.zombie = r.u16(); m.gen = r.u8(); m.target = r.u8();
    DecodeRecord(r, m);
    return r.done() && ValidClaim(m);
}
inline bool Decode(Reader& r, HitFxBatch& m)
{
    m.visit = r.u16(); m.count = r.u8();
    if (!r.ok() || m.count == 0 || m.count > kMaxHitFxBatch) return false;
    for (int i = 0; i < m.count; ++i) {
        HitFx& f = m.fx[i];
        f.visit = m.visit;
        f.target = r.u8(); f.id = r.u16(); f.gen = r.u8(); f.time = r.u32(); f.effect = r.i32(); f.flags = r.u8();
        for (float& v : f.contact) v = r.f32();
        for (float& v : f.normal) v = r.f32();
        if (!r.ok() || HitFxProblem(f)) return false;
    }
    return r.done();
}
inline bool Decode(Reader& r, PartnerHit& m)
{
    m.session = r.u32(); m.seq = r.u32(); m.total = r.u32(); m.loss = r.i32(); m.area = r.u16();
    m.time = r.u32(); m.byKind = r.u8(); m.byGen = r.u8(); m.by = r.u16(); m.reacted = r.u8(); m.action = r.u8();
    DecodeRecord(r, m);
    return r.done() && !PartnerHitProblem(m);
}
inline bool Decode(Reader& r, ItemPickup& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.item = r.u16();
    for (float& v : m.pos) v = r.f32();
    m.start = r.u32(); m.startBy = r.u8();
    m.unit = r.u16(); m.unitGen = r.u8();
    if (!r.done() || m.seq == 0 || m.area >= 0x1000 || m.item >= kMaxItemId) return false;
    if (m.startBy > kStartReceiver || (m.start == 0) != (m.startBy == kStartNone)) return false;
    if (m.unit >= kMaxUnitId || (m.unit == 0 && m.unitGen != 0)) return false;
    for (float v : m.pos)
        if (!(v > -kMaxCoord && v < kMaxCoord)) return false;
    return true;
}
inline bool Decode(Reader& r, ItemMoved& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.item = r.u16();
    for (float& v : m.from) v = r.f32();
    for (float& v : m.pos) v = r.f32();
    for (float& v : m.quat) v = r.f32();
    return r.done() && !ItemMovedProblem(m);
}
inline bool Decode(Reader& r, BonusPaid& m)
{
    m.seq = r.u32(); m.key = r.u16(); m.amount = int32_t(r.u32()); m.banner = r.u32();
    return r.done() && !BonusPaidProblem(m);
}
inline bool Decode(Reader& r, NpcGive& m)
{
    m.seq = r.u32(); m.kind = r.u8(); m.npc = r.u16(); m.item = r.u16(); m.verdict = r.u8(); m.ref = r.u32();
    return r.done() && !NpcGiveProblem(m);
}
inline bool Decode(Reader& r, SandbagBreak& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16();
    for (float& v : m.pos) v = r.f32();
    return r.done() && !SandbagBreakProblem(m);
}
inline bool Decode(Reader& r, QueenTake& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.kind = r.u8(); m.area = r.u16(); m.flags = r.u8();
    for (float& v : m.home) v = r.f32();
    for (float& v : m.pos) v = r.f32();
    m.seen = r.u32(); m.ref = r.u32();
    return r.done() && !QueenTakeProblem(m);
}
inline bool Decode(Reader& r, ItemBreak& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.item = r.u16(); m.flags = r.u8(); m.pad = r.u8();
    m.arm = r.u32();
    for (float& v : m.pos) v = r.f32();
    return r.done() && !ItemBreakProblem(m);
}
inline bool Decode(Reader& r, AppliancePut& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.cls = r.u8();
    for (float& v : m.pos) v = r.f32();
    m.item = r.u16(); m.slot = r.u8(); m.book = r.u8(); m.flags = r.u8();
    return r.done() && !AppliancePutProblem(m);
}
inline bool Decode(Reader& r, ApplianceState& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.area = r.u16(); m.cls = r.u8();
    for (float& v : m.pos) v = r.f32();
    m.s0 = static_cast<int8_t>(r.u8()); m.s1 = static_cast<int8_t>(r.u8()); m.phase = r.u8(); m.hostHas = r.u8();
    m.ackPut = r.u32();
    return r.done() && !ApplianceStateProblem(m);
}
inline bool Decode(Reader& r, TankHit& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.mask = r.u8(); m.damage = r.i32();
    return r.done() && !TankHitProblem(m);
}
inline bool Decode(Reader& r, TankState& m)
{
    m.visit = r.u16(); m.time = r.u32(); m.vital = r.i32(); m.partA = r.i32(); m.partB = r.i32(); m.partFlags = r.u8();
    m.flags = r.u8(); m.tankMotion = r.u16(); m.tankFrame = r.f32(); m.tankSpeed = r.f32(); m.jeepLagMs = r.u8();
    m.jeepFrame = r.f32(); m.jeepSpeed = r.f32(); m.mainState = r.u8(); m.droneState = r.u8();
    if (!r.done() || TankStateProblem(m)) return false;
    if (TankRailProblem(m)) TankRailClear(m);  // (the vital and parts still count)
    return true;
}
inline bool Decode(Reader& r, TankAttack& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.kind = r.u8(); m.arg = r.u8(); m.serial = r.u8(); m.time = r.u32();
    return r.done() && !TankAttackProblem(m);
}
inline bool Decode(Reader& r, TankGun& m)
{
    m.area = r.u16();
    for (float& f : m.quat) f = r.f32();
    m.flags = r.u8(); m.jeepFrame = r.f32(); m.tankFrame = r.f32(); m.shots = r.u16();
    return r.done() && !TankGunProblem(m);
}
inline bool Decode(Reader& r, TankFx& m)
{
    m.visit = r.u16(); m.count = r.u8();
    if (!r.ok() || m.count == 0 || m.count > kTankFxMax) return false;
    for (int i = 0; i < m.count; ++i) {
        for (float& f : m.hit[i].pos) f = r.f32();
        m.hit[i].kind = r.u8();
    }
    return r.done() && !TankFxProblem(m);
}
inline bool Decode(Reader& r, UnitThrow& m)
{
    m.seq = r.u32(); m.visit = r.u16(); m.id = r.u16(); m.gen = r.u8(); m.cls = r.u8(); m.event = r.u8(); m.n = r.u8();
    for (float& f : m.pos) f = r.f32();
    for (float& f : m.vel) f = r.f32();
    m.fuse = r.f32();
    return r.done() && !UnitThrowProblem(m);
}
inline bool Decode(Reader& r, KentGrade& m)
{
    m.event = r.u32(); m.score = r.u32(); m.genre = r.u8(); m.final = r.u8();
    return r.done() && !KentGradeProblem(m);
}
inline bool Decode(Reader& r, UnitFire& m)
{
    m.visit = r.u16(); m.count = r.u8();
    if (!r.ok() || m.count == 0 || m.count > kUnitFireMax) return false;
    for (int i = 0; i < m.count; ++i) {
        m.u[i].id = r.u16(); m.u[i].gen = r.u8(); m.u[i].shots = r.u16();
        for (float& f : m.u[i].aim) f = r.f32();
    }
    return r.done() && !UnitFireProblem(m);
}
inline bool Decode(Reader& r, VehicleState& m)
{
    m.time = r.u32(); m.visit = r.u16(); m.id = r.u16(); m.gen = r.u8(); m.flags = r.u8();
    for (float& f : m.pos) f = r.f32();
    for (float& f : m.quat) f = r.f32();
    m.vital = r.i32();
    return r.done() && !VehicleStateProblem(m);
}
inline bool Decode(Reader& r, Grab& m)
{
    m.seq = r.u32(); m.zombie = r.u16(); m.gen = r.u8(); m.kind = r.u8(); m.state = r.u8(); m.behind = r.u8();
    m.flags = r.u8();
    for (float& f : m.pos) f = r.f32();
    for (float& f : m.quat) f = r.f32();
    m.rno = r.u32();
    m.escape = r.u8();
    if (!r.done() || m.seq == 0 || m.zombie >= ((m.flags & 1) ? kMaxUnitId : kMaxZombieId) || m.kind >= 0x1C ||
        m.state > kGrabEscapes || m.behind > 1 || m.flags > 7)
        return false;
    // (an escape only from a zombie's hold, with a kind the game has; no other state carries one)
    if (m.state == kGrabEscapes ? m.kind != 3 || m.flags != 0 || m.behind != 0 || m.escape > kGrabEscapeBites
                                : m.escape != 0)
        return false;
    if (!(m.flags & kGrabPose)) return true;
    for (float f : m.pos) if (!Finite(f)) return false;
    for (float f : m.quat) if (!(f >= -1.01f && f <= 1.01f)) return false;
    if (!GrabRnoRunnable(m.rno)) return false;
    return (m.flags & 1) && m.state == 0;  // (only a psychopath hold's let-go carries a pose)
}
inline bool Decode(Reader& r, HoldPose& m)
{
    m.time = r.u32(); m.unit = r.u16(); m.gen = r.u8();
    for (float& f : m.pos) f = r.f32();
    for (float& f : m.quat) f = r.f32();
    m.rno = r.u32();
    if (!r.done() || m.unit == 0 || m.unit >= kMaxUnitId) return false;
    for (float f : m.pos) if (!Finite(f)) return false;
    for (float f : m.quat) if (!(f >= -1.01f && f <= 1.01f)) return false;
    return true;
}
inline bool Decode(Reader& r, KillCredit& m)
{
    m.seq = r.u32(); m.zombie = r.u16(); m.flags = r.u8(); m.pp = r.u16();
    return r.done() && m.seq != 0 && m.zombie < kMaxZombieId && m.flags <= 1 && m.pp <= 10000;
}
inline bool Decode(Reader& r, StoryTake& m)
{
    m.seq = r.u32(); m.area = r.u16(); m.kind = r.u8(); m.index = r.u8();
    for (float& v : m.pos) v = r.f32();
    if (!r.done() || m.seq == 0 || m.area >= 0x1000 || m.kind >= kStoryKinds || m.index >= 8) return false;
    for (float v : m.pos)
        if (!(v > -kMaxCoord && v < kMaxCoord)) return false;
    return true;
}
inline bool Decode(Reader& r, QueenCount& m)
{
    m.seq = r.u32(); m.kind = r.u8(); m.situation = r.u8(); m.ack = r.u32();
    if (!r.done() || m.seq == 0 || m.kind > kQueenState || m.situation > kQueenSituationMax) return false;
    return m.kind == kQueenState || (m.situation >= 2 && m.ack == 0);
}
inline bool Decode(Reader& r, PlayerStats& m)
{
    for (uint16_t& v : m.a) v = r.u16();
    for (float& v : m.b) v = r.f32();
    m.c1362 = r.u16(); m.c1364 = r.u16(); m.f14a0 = r.u32();
    for (uint32_t& v : m.e14a4) v = r.u32();
    m.f153c = r.f32(); m.f1540 = r.f32();
    m.level = r.u8();
    r.bytes(m.name, kPlayerNameBytes);
    if (!r.done() || m.level == 0 || m.level > 99 || !PlayerNameOk(m.name)) return false;
    if (!(m.f153c >= 0.5f && m.f153c <= 4.0f) || !(m.f1540 >= 0.5f && m.f1540 <= 4.0f)) return false;  // (and NaN)
    for (float v : m.b)
        if (!(v >= 0.0f && v <= 100000.0f)) return false;  // also rejects NaN
    return true;
}
inline bool Decode(Reader& r, PPAward& m)
{
    m.seq = r.u32(); m.category = r.u8(); m.amount = int32_t(r.u32()); m.a = r.u32(); m.b = r.u32();
    return r.done() && m.seq != 0 && m.category < 6 && m.amount > 0 && m.amount <= 1000000;
}
inline bool Decode(Reader& r, GameMessage& m)
{
    m.seq = r.u32(); m.id = r.u16(); m.channel = r.u8(); m.flags = r.u8(); m.show = r.u8();
    return r.done() && m.seq != 0 && m.id < 0x8000 && m.channel < 27 && m.show <= 1;
}
inline bool Decode(Reader& r, DoorUse& m)
{
    m.seq = r.u32(); m.area = r.u16(); m.x = int32_t(r.u32()); m.z = int32_t(r.u32()); m.spec = r.u8();
    m.kind = r.u8();
    const int32_t lim = int32_t(kMaxCoord);
    return r.done() && m.seq != 0 && m.area < 0x1000 && m.x > -lim && m.x < lim && m.z > -lim && m.z < lim && m.spec < 64 &&
           m.kind <= kDoorAutoOpen;
}
inline bool Decode(Reader& r, StoryEvent& m)
{
    m.seq = r.u32(); m.id = r.u16(); m.sub = r.u16(); m.area = r.u16(); m.nflags = r.u8();
    if (m.nflags > kMaxEventFlags) return false;
    bool flagsOk = true;
    for (int k = 0; k < kMaxEventFlags; ++k) {
        m.flags[k] = k < m.nflags ? r.u16() : 0;
        flagsOk = flagsOk && m.flags[k] < 0x1000;
    }
    m.zone = r.u8();
    return r.done() && m.seq != 0 && (m.id < kMaxEventId || (m.id == kNoEvent && m.nflags > 0)) &&
           m.sub < kMaxEventSub && m.area < 0x1000 && flagsOk && m.zone <= 1;
}
inline bool Decode(Reader& r, Revive& m)
{
    m.id = r.u32(); m.vital = int32_t(r.u32());
    return r.done() && m.id != 0 && m.vital > 0 && m.vital <= kMaxVital;
}
inline bool Decode(Reader& r, PlayerHit& m)
{
    m.session = r.u32(); m.total = r.u32();
    return r.done() && m.session != 0;
}
inline bool Decode(Reader& r, UnitSnap& m)
{
    m.time = r.u32(); m.area = r.u16(); m.visit = r.u16(); m.count = r.u8();
    const bool partial = (m.count & kUnitSnapPartial) != 0;
    m.count = uint8_t(m.count & ~kUnitSnapPartial);
    m.left = partial ? r.u8() : uint8_t(0);
    m.leftWhy = partial ? r.u8() : uint8_t(0);
    if (!r.ok() || m.area >= 0x1000 || m.count > kMaxSnapUnits) return false;
    if (partial && (m.leftWhy == 0 || (m.leftWhy & ~kUnitsLeftAll))) return false;
    for (int i = 0; i < m.count; ++i) {
        UnitEntry& e = m.u[i];
        e.id = r.u16(); e.gen = r.u8(); e.cls = r.u32(); e.index = r.u8(); e.motion = r.u16(); e.rno = r.u32(); e.frame = r.f32();
        e.vital = int32_t(r.u32());
        for (float& f : e.pos) f = r.f32();
        for (float& f : e.quat) f = r.f32();
        e.photo = r.u8();
        e.flags = r.u8();
        e.hand = (e.flags & kUnitHasHand) ? r.u16() : kNoHandItem;
        if (!r.ok() || e.id == 0 || e.id >= kMaxUnitId || e.cls < kMinClassRva || e.cls >= kMaxClassRva || e.index >= 64)
            return false;
        if ((e.flags & ~kUnitFlagsAll) || (e.hand != kNoHandItem && e.hand >= kMaxItemId) ||
            ((e.flags & kUnitHandOn) && e.hand == kNoHandItem) ||
            ((e.flags & kUnitPropOn) && !(e.flags & kUnitHasHand)))
            return false;
        if (!Finite(e.frame) || e.frame < 0 || e.vital < 0 || e.vital > kMaxVital) return false;
        for (float f : e.pos) if (!Finite(f)) return false;
        for (float f : e.quat) if (!(f == f) || f > 1.01f || f < -1.01f) return false;
    }
    return r.done();
}

// A ZombieSnap's entries (m.count of them, after its header); also the bot's reader of recordings from before the seq.
inline bool DecodeZombieEntries(Reader& r, ZombieSnap& m)
{
    if (!r.ok() || m.count == 0 || m.count > kMaxSnapZombies) return false;
    for (int i = 0; i < m.count; ++i) {
        ZombieEntry& e = m.z[i];
        e.id = r.u16(); e.gen = r.u8(); e.flags = r.u8();
        for (float& f : e.pos) f = static_cast<float>(GetI24(r));
        UnpackQuat(r.u32(), e.quat);
        e.rno = 0; e.motion = 0; e.frame = 0; e.vital = 0;
        if (e.flags & kZombieHasState) { e.rno = r.u32(); e.motion = r.u16(); e.frame = r.u16() / 4.0f; e.vital = r.i16(); }
        e.slot = 0;
        e.cls = 0;
        e.look0 = -1;
        for (uint32_t& v : e.look) v = 0;
        if (e.flags & kZombieHasClass) { e.slot = r.u16(); e.cls = r.u32(); }
        if (e.flags & kZombieHasLook) { e.look0 = r.i32(); for (uint32_t& v : e.look) v = r.u32(); }
        e.parts = (e.flags & kZombieHasParts) ? r.u32() : 0;
        e.burst = (e.flags & kZombieHasBurst) ? r.u32() : 0;
        e.hand = (e.flags & kZombieHasHand) ? r.u16() : kNoHandItem;
        if (!r.ok() || e.id == 0 || e.id >= kMaxZombieId || e.slot >= kMaxZombieSlot ||
            (e.flags & ~kZombieFlagsAll) != 0 || (e.parts & ~kZombiePartsMask) != 0 ||
            ((e.flags & kZombieHasBurst) && !(e.flags & kZombieHasParts)) || (e.burst & ~e.parts) != 0 ||
            (e.hand != kNoHandItem && e.hand >= kMaxItemId))
            return false;
        if ((e.flags & kZombieHasClass) && (e.cls < kMinClassRva || e.cls >= kMaxClassRva)) return false;
        if (e.vital < 0) return false;
        for (float f : e.pos) if (!Finite(f)) return false;
    }
    return r.done();
}
inline bool Decode(Reader& r, ZombieSnap& m)
{
    m.time = r.u32(); m.area = r.u16(); m.visit = r.u16(); m.seq = r.u16(); m.count = r.u8();
    if (!r.ok() || m.area >= 0x1000) return false;
    return DecodeZombieEntries(r, m);
}

}  // namespace net
