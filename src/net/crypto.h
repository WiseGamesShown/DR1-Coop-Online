// Packet sealing (Windows BCrypt: AES-256-GCM, PBKDF2-SHA256).
//
// Key = PBKDF2-SHA256(password, salt || clientNonce || hostNonce): fresh per session. GCM nonce =
// (direction, 0, 0, 0, u64 seq); seq only increases per direction, so a nonce is never reused. The
// 16-byte header is authenticated (AAD).
// Limitation: a recorded handshake allows an offline guess of a weak password.
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <stddef.h>
#include <stdint.h>

#include "wire.h"  // kProtocolVersion

namespace net {

bool RandomBytes(void* out, size_t n);                 // BCryptGenRandom (system RNG)
uint32_t BuildHash(const char* s);                     // FNV-1a of the game's build string

enum Direction : uint8_t { HostToClient = 0, ClientToHost = 1 };

class SessionKey {
public:
    SessionKey() = default;
    ~SessionKey();
    SessionKey(const SessionKey&) = delete;
    SessionKey& operator=(const SessionKey&) = delete;

    // password: UTF-8 text from DRCoop.ini. Returns false if BCrypt fails.
    bool Derive(const char* password, const uint8_t salt[16], const uint8_t clientNonce[16],
                const uint8_t hostNonce[16], uint32_t iterations);
    bool Ready() const { return key_ != nullptr; }

    // Writes header(16) | ciphertext(len) | tag(16) into out. Returns the packet size, or 0 on failure.
    size_t Seal(Direction dir, uint64_t seq, const uint8_t* payload, size_t len, uint8_t* out, size_t cap) const;

    // Verifies and decrypts; false on tampering, wrong key/direction or a malformed header.
    bool Open(Direction dir, const uint8_t* pkt, size_t pktLen, uint8_t* payload, size_t cap, size_t* len,
              uint64_t* seq) const;

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_KEY_HANDLE key_ = nullptr;
};

// Writes / parses the 16-byte header: magic u32, version u16, flags u8 (bit0 = sealed), reserved u8,
// seq u64. Clear packets (Hello, Challenge) use seq 0 and flags 0. Without `version` ReadHeader takes only our
// protocol version; with it, a clear packet of any version passes and *version says which (a build of another
// protocol knocks, or answers, that way), while a sealed one must still be ours.
void WriteHeader(uint8_t* out, bool sealed, uint64_t seq, uint16_t version = kProtocolVersion);
bool ReadHeader(const uint8_t* pkt, size_t len, bool* sealed, uint64_t* seq, uint16_t* version = nullptr);

// Replay protection for one direction: accepts each seq once, within a 64-packet window.
class ReplayWindow {
public:
    bool Accept(uint64_t seq);
private:
    uint64_t top_ = 0;   // highest accepted seq
    uint64_t bits_ = 0;  // bit i set: seq (top_ - i) seen
};

}  // namespace net
