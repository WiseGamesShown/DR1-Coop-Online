#include "crypto.h"
#include "wire.h"

#include <string.h>

#pragma comment(lib, "bcrypt.lib")

namespace net {

static bool Ok(NTSTATUS s) { return s >= 0; }

bool RandomBytes(void* out, size_t n)
{
    return n <= 0xFFFFFFFFu &&
           Ok(BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

uint32_t BuildHash(const char* s)
{
    uint32_t h = 2166136261u;
    for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 16777619u;
    return h;
}

void WriteHeader(uint8_t* out, bool sealed, uint64_t seq, uint16_t version)
{
    Writer w(out, kHeaderSize);
    w.u32(kMagic);
    w.u16(version);
    w.u8(sealed ? 1 : 0);
    w.u8(0);
    w.u64(seq);
}

bool ReadHeader(const uint8_t* pkt, size_t len, bool* sealed, uint64_t* seq, uint16_t* version)
{
    if (len < kHeaderSize) return false;
    Reader r(pkt, kHeaderSize);
    uint32_t magic = r.u32();
    uint16_t ver = r.u16();
    uint8_t flags = r.u8();
    uint8_t reserved = r.u8();
    *seq = r.u64();
    *sealed = (flags & 1) != 0;
    if (version) *version = ver;
    const bool verOk = ver == kProtocolVersion || (version && !*sealed);
    return r.done() && magic == kMagic && verOk && (flags & ~1u) == 0 && reserved == 0;
}

SessionKey::~SessionKey()
{
    if (key_) BCryptDestroyKey(key_);
    if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
}

bool SessionKey::Derive(const char* password, const uint8_t salt[16], const uint8_t clientNonce[16],
                        const uint8_t hostNonce[16], uint32_t iterations)
{
    if (key_ || !password || iterations == 0) return false;
    uint8_t s[48];
    memcpy(s, salt, 16);
    memcpy(s + 16, clientNonce, 16);
    memcpy(s + 32, hostNonce, 16);

    BCRYPT_ALG_HANDLE prf = nullptr;
    if (!Ok(BCryptOpenAlgorithmProvider(&prf, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
        return false;
    uint8_t keyBytes[32];
    size_t pwLen = strlen(password);
    bool derived = pwLen <= 0xFFFFFFFFu &&
                   Ok(BCryptDeriveKeyPBKDF2(prf, reinterpret_cast<PUCHAR>(const_cast<char*>(password)),
                                            static_cast<ULONG>(pwLen), s, sizeof(s), iterations, keyBytes,
                                            sizeof(keyBytes), 0));
    BCryptCloseAlgorithmProvider(prf, 0);
    if (!derived) return false;

    bool ok = Ok(BCryptOpenAlgorithmProvider(&alg_, BCRYPT_AES_ALGORITHM, nullptr, 0)) &&
              Ok(BCryptSetProperty(alg_, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                   sizeof(BCRYPT_CHAIN_MODE_GCM), 0)) &&
              Ok(BCryptGenerateSymmetricKey(alg_, &key_, nullptr, 0, keyBytes, sizeof(keyBytes), 0));
    SecureZeroMemory(keyBytes, sizeof(keyBytes));
    SecureZeroMemory(s, sizeof(s));
    if (!ok && key_) {
        BCryptDestroyKey(key_);
        key_ = nullptr;
    }
    return ok;
}

static void MakeNonce(uint8_t nonce[12], Direction dir, uint64_t seq)
{
    nonce[0] = dir;
    nonce[1] = nonce[2] = nonce[3] = 0;
    for (int i = 0; i < 8; ++i) nonce[4 + i] = static_cast<uint8_t>(seq >> (8 * i));
}

size_t SessionKey::Seal(Direction dir, uint64_t seq, const uint8_t* payload, size_t len, uint8_t* out,
                        size_t cap) const
{
    if (!key_ || seq == 0 || len > kMaxPayload || cap < kHeaderSize + len + kTagSize) return 0;
    WriteHeader(out, true, seq);
    uint8_t nonce[12];
    MakeNonce(nonce, dir, seq);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbAuthData = out;
    info.cbAuthData = kHeaderSize;
    info.pbTag = out + kHeaderSize + len;
    info.cbTag = kTagSize;
    ULONG written = 0;
    NTSTATUS s = BCryptEncrypt(key_, const_cast<PUCHAR>(payload), static_cast<ULONG>(len), &info, nullptr, 0,
                               out + kHeaderSize, static_cast<ULONG>(len), &written, 0);
    return Ok(s) && written == len ? kHeaderSize + len + kTagSize : 0;
}

bool SessionKey::Open(Direction dir, const uint8_t* pkt, size_t pktLen, uint8_t* payload, size_t cap, size_t* len,
                      uint64_t* seq) const
{
    bool sealed = false;
    if (!key_ || pktLen > kMaxPacket || pktLen < kHeaderSize + kTagSize || !ReadHeader(pkt, pktLen, &sealed, seq) ||
        !sealed || *seq == 0)
        return false;
    size_t n = pktLen - kHeaderSize - kTagSize;
    if (n > cap) return false;
    uint8_t nonce[12];
    MakeNonce(nonce, dir, *seq);
    uint8_t tag[kTagSize];
    memcpy(tag, pkt + kHeaderSize + n, kTagSize);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbAuthData = const_cast<PUCHAR>(pkt);
    info.cbAuthData = kHeaderSize;
    info.pbTag = tag;
    info.cbTag = kTagSize;
    ULONG written = 0;
    NTSTATUS s = BCryptDecrypt(key_, const_cast<PUCHAR>(pkt + kHeaderSize), static_cast<ULONG>(n), &info, nullptr, 0,
                               payload, static_cast<ULONG>(n), &written, 0);
    if (!Ok(s) || written != n) {
        SecureZeroMemory(payload, n);  // never hand out unauthenticated plaintext
        return false;
    }
    *len = n;
    return true;
}

bool ReplayWindow::Accept(uint64_t seq)
{
    if (seq == 0) return false;
    if (seq > top_) {
        uint64_t shift = seq - top_;
        bits_ = shift >= 64 ? 0 : bits_ << shift;
        bits_ |= 1;
        top_ = seq;
        return true;
    }
    uint64_t age = top_ - seq;
    if (age >= 64) return false;                // too old to tell: drop
    uint64_t bit = uint64_t(1) << age;
    if (bits_ & bit) return false;              // replay
    bits_ |= bit;
    return true;
}

}  // namespace net
