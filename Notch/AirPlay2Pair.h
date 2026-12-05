#pragma once
// AirPlay2Pair.h -- AirPlay 2 / HomeKit-style pairing for the mirror receiver, header-only, no dependencies beyond MirrorCrypto.h.
//
//   * HMAC-SHA512 / HKDF-SHA512, ChaCha20-Poly1305 (RFC 8439), TLV8 (with 255-byte fragments)
//   * 3072-bit modular arithmetic and SRP-6a (SHA-512, RFC 3526 group, g = 5) -- the pairing-code check
//   * PairSetup  : the 6-message code handshake (M1..M6). The phone proves it knows the code; both sides swap long-term Ed25519 keys.
//   * PairVerify : the 4-message handshake a paired phone uses on every later connection (X25519 + Ed25519).
//   * Channel    : the encrypted framing used on the connection after PairVerify (2-byte length + ciphertext + 16-byte tag).
//   * PairStore  : our own long-term key + the phones that paired with the code once (so they do not need the code again).
//
// Conventions were checked against pyatv (a client that works with real Apple devices); see tests/test_ap2_pair.py.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "MirrorCrypto.h"

namespace ap2 {

using Bytes = std::vector<uint8_t>;

inline Bytes cat(std::initializer_list<Bytes> parts) { Bytes o; for (auto& p : parts) o.insert(o.end(), p.begin(), p.end()); return o; }
inline Bytes toBytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
inline std::string hexOf(const uint8_t* d, size_t n) { static const char* H = "0123456789abcdef"; std::string o; for (size_t i = 0; i < n; ++i) { o += H[d[i] >> 4]; o += H[d[i] & 15]; } return o; }
inline std::string hexOf(const Bytes& b) { return hexOf(b.data(), b.size()); }
inline Bytes fromHex(const std::string& s) {
    Bytes o; int hi = -1;
    for (char c : s) { int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; if (v < 0) continue; if (hi < 0) hi = v; else { o.push_back((uint8_t)(hi << 4 | v)); hi = -1; } }
    return o;
}
inline Bytes sha512(const Bytes& d) { Bytes o(64); mcrypto::Sha512::hash(d.data(), d.size(), o.data()); return o; }
inline Bytes randomBytes(size_t n) { Bytes o(n); mcrypto::randomBytes(o.data(), n); return o; }

// ------------------------------------------------------------------ HMAC / HKDF (SHA-512)
inline Bytes hmac512(const Bytes& key, const Bytes& msg) {
    Bytes k = key; if (k.size() > 128) k = sha512(k);
    k.resize(128, 0);
    Bytes ip(128), op(128);
    for (int i = 0; i < 128; ++i) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
    return sha512(cat({ op, sha512(cat({ ip, msg })) }));
}
// HKDF-SHA512 for outputs up to 64 bytes
inline Bytes hkdf512(const Bytes& ikm, const std::string& salt, const std::string& info, size_t len = 32) {
    Bytes prk = hmac512(toBytes(salt), ikm);
    Bytes t = hmac512(prk, cat({ toBytes(info), Bytes{ 1 } }));
    t.resize(len);
    return t;
}

// ------------------------------------------------------------------ ChaCha20-Poly1305 (RFC 8439)
namespace chacha {
inline uint32_t rotl(uint32_t v, int c) { return (v << c) | (v >> (32 - c)); }
inline uint32_t ld32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
inline void st32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
inline void block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t s[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };
    for (int i = 0; i < 8; ++i) s[4 + i] = ld32(key + 4 * i);
    s[12] = counter; for (int i = 0; i < 3; ++i) s[13 + i] = ld32(nonce + 4 * i);
    uint32_t x[16]; std::memcpy(x, s, sizeof(x));
    auto qr = [&](int a, int b, int c, int d) {
        x[a] += x[b]; x[d] = rotl(x[d] ^ x[a], 16); x[c] += x[d]; x[b] = rotl(x[b] ^ x[c], 12);
        x[a] += x[b]; x[d] = rotl(x[d] ^ x[a], 8);  x[c] += x[d]; x[b] = rotl(x[b] ^ x[c], 7);
    };
    for (int i = 0; i < 10; ++i) { qr(0, 4, 8, 12); qr(1, 5, 9, 13); qr(2, 6, 10, 14); qr(3, 7, 11, 15); qr(0, 5, 10, 15); qr(1, 6, 11, 12); qr(2, 7, 8, 13); qr(3, 4, 9, 14); }
    for (int i = 0; i < 16; ++i) st32(out + 4 * i, x[i] + s[i]);
}
inline void xorStream(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], const uint8_t* in, uint8_t* out, size_t n) {
    uint8_t ks[64];
    for (size_t o = 0; o < n; o += 64, ++counter) { block(key, counter, nonce, ks); for (size_t i = 0; i < 64 && o + i < n; ++i) out[o + i] = in[o + i] ^ ks[i]; }
}
// Poly1305 (32-bit limbs, "donna" style)
struct Poly1305 {
    uint32_t r[5], h[5] = {}, pad[4]; uint8_t buf[16]; size_t used = 0;
    explicit Poly1305(const uint8_t key[32]) {
        r[0] = ld32(key) & 0x3ffffff; r[1] = (ld32(key + 3) >> 2) & 0x3ffff03; r[2] = (ld32(key + 6) >> 4) & 0x3ffc0ff;
        r[3] = (ld32(key + 9) >> 6) & 0x3f03fff; r[4] = (ld32(key + 12) >> 8) & 0x00fffff;
        for (int i = 0; i < 4; ++i) pad[i] = ld32(key + 16 + 4 * i);
    }
    void blk(const uint8_t* m, uint32_t hibit) {
        const uint32_t r0 = r[0], r1 = r[1], r2 = r[2], r3 = r[3], r4 = r[4], s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
        uint32_t h0 = h[0], h1 = h[1], h2 = h[2], h3 = h[3], h4 = h[4];
        h0 += ld32(m) & 0x3ffffff; h1 += (ld32(m + 3) >> 2) & 0x3ffffff; h2 += (ld32(m + 6) >> 4) & 0x3ffffff;
        h3 += (ld32(m + 9) >> 6) & 0x3ffffff; h4 += (ld32(m + 12) >> 8) | hibit;
        uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
        uint32_t c;
        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff; d1 += c;
        c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff; d2 += c;
        c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff; d3 += c;
        c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff; d4 += c;
        c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;
        h[0] = h0; h[1] = h1; h[2] = h2; h[3] = h3; h[4] = h4;
    }
    void update(const uint8_t* m, size_t n) {
        while (n) { size_t t = std::min(n, 16 - used); std::memcpy(buf + used, m, t); used += t; m += t; n -= t; if (used == 16) { blk(buf, 1u << 24); used = 0; } }
    }
    void finish(uint8_t tag[16]) {
        if (used) { buf[used] = 1; for (size_t i = used + 1; i < 16; ++i) buf[i] = 0; blk(buf, 0); }
        uint32_t h0 = h[0], h1 = h[1], h2 = h[2], h3 = h[3], h4 = h[4], c;
        c = h1 >> 26; h1 &= 0x3ffffff; h2 += c; c = h2 >> 26; h2 &= 0x3ffffff; h3 += c; c = h3 >> 26; h3 &= 0x3ffffff; h4 += c;
        c = h4 >> 26; h4 &= 0x3ffffff; h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;
        uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff; uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
        uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff; uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff; uint32_t g4 = h4 + c - (1u << 26);
        uint32_t mask = (g4 >> 31) - 1; g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask; mask = ~mask;
        h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1; h2 = (h2 & mask) | g2; h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
        h0 = (h0 | (h1 << 26)); h1 = ((h1 >> 6) | (h2 << 20)); h2 = ((h2 >> 12) | (h3 << 14)); h3 = ((h3 >> 18) | (h4 << 8));
        uint64_t f; f = (uint64_t)h0 + pad[0]; h0 = (uint32_t)f; f = (uint64_t)h1 + pad[1] + (f >> 32); h1 = (uint32_t)f;
        f = (uint64_t)h2 + pad[2] + (f >> 32); h2 = (uint32_t)f; f = (uint64_t)h3 + pad[3] + (f >> 32); h3 = (uint32_t)f;
        st32(tag, h0); st32(tag + 4, h1); st32(tag + 8, h2); st32(tag + 12, h3);
    }
};
inline void tagFor(const uint8_t otk[32], const uint8_t* aad, size_t an, const uint8_t* ct, size_t cn, uint8_t tag[16]) {
    Poly1305 p(otk); static const uint8_t z[16] = {};
    p.update(aad, an); if (an % 16) p.update(z, 16 - an % 16);
    p.update(ct, cn); if (cn % 16) p.update(z, 16 - cn % 16);
    uint8_t lens[16]; for (int i = 0; i < 8; ++i) { lens[i] = (uint8_t)((uint64_t)an >> (8 * i)); lens[8 + i] = (uint8_t)((uint64_t)cn >> (8 * i)); }
    p.update(lens, 16); p.finish(tag);
}
} // namespace chacha

// 12-byte nonce. `nonce8` variants left-pad 8 bytes with four zero bytes (what HAP / AirPlay do).
inline Bytes aeadSeal(const Bytes& key, const uint8_t nonce[12], const Bytes& pt, const Bytes& aad = {}) {
    uint8_t otk[64]; chacha::block(key.data(), 0, nonce, otk);
    Bytes out(pt.size() + 16);
    chacha::xorStream(key.data(), 1, nonce, pt.data(), out.data(), pt.size());
    chacha::tagFor(otk, aad.data(), aad.size(), out.data(), pt.size(), out.data() + pt.size());
    return out;
}
inline bool aeadOpen(const Bytes& key, const uint8_t nonce[12], const Bytes& ctTag, Bytes& pt, const Bytes& aad = {}) {
    if (ctTag.size() < 16) return false;
    const size_t n = ctTag.size() - 16;
    uint8_t otk[64], tag[16]; chacha::block(key.data(), 0, nonce, otk);
    chacha::tagFor(otk, aad.data(), aad.size(), ctTag.data(), n, tag);
    uint8_t diff = 0; for (int i = 0; i < 16; ++i) diff |= tag[i] ^ ctTag[n + i];
    if (diff) return false;
    pt.resize(n); chacha::xorStream(key.data(), 1, nonce, ctTag.data(), pt.data(), n);
    return true;
}
inline void nonce8(const char* s8, uint8_t out[12]) { std::memset(out, 0, 4); std::memcpy(out + 4, s8, 8); }
inline Bytes sealMsg(const Bytes& key, const char* msg8, const Bytes& pt) { uint8_t n[12]; nonce8(msg8, n); return aeadSeal(key, n, pt); }
inline bool openMsg(const Bytes& key, const char* msg8, const Bytes& ct, Bytes& pt) { uint8_t n[12]; nonce8(msg8, n); return aeadOpen(key, n, ct, pt); }

// ------------------------------------------------------------------ TLV8
enum Tlv : uint8_t { T_Method = 0, T_Identifier = 1, T_Salt = 2, T_PublicKey = 3, T_Proof = 4, T_EncryptedData = 5, T_State = 6, T_Error = 7,
                     T_RetryDelay = 8, T_Signature = 10, T_Name = 17, T_Flags = 19 };
using TlvMap = std::map<uint8_t, Bytes>;
inline TlvMap tlvParse(const Bytes& d) {
    TlvMap m; size_t i = 0; int last = -1;
    while (i + 2 <= d.size()) {
        const uint8_t t = d[i], n = d[i + 1]; if (i + 2 + n > d.size()) break;
        Bytes& v = m[t];
        if (last != (int)t) v.clear();          // a new item of this type starts; consecutive items of the same type are fragments of one value
        v.insert(v.end(), d.begin() + i + 2, d.begin() + i + 2 + n);
        last = t; i += 2 + n;
    }
    return m;
}
inline Bytes tlvBuild(const std::vector<std::pair<uint8_t, Bytes>>& items) {
    Bytes o;
    for (auto& it : items) {
        size_t off = 0;
        do { const size_t n = std::min<size_t>(255, it.second.size() - off); o.push_back(it.first); o.push_back((uint8_t)n); o.insert(o.end(), it.second.begin() + off, it.second.begin() + off + n); off += n; } while (off < it.second.size());
    }
    return o;
}
inline Bytes one(uint8_t v) { return Bytes{ v }; }
inline Bytes tlvError(uint8_t state, uint8_t code) { return tlvBuild({ { T_State, one(state) }, { T_Error, one(code) } }); }
constexpr uint8_t ERR_AUTH = 2;

// ------------------------------------------------------------------ 3072-bit modular arithmetic (Montgomery, 32-bit limbs)
template <int NL> class ModN {
public:
    static constexpr int L = NL;
    explicit ModN(const Bytes& nBE) {
        load(nBE, n_);
        uint32_t inv = 1; for (int i = 0; i < 5; ++i) inv *= 2 - n_[0] * inv;
        ninv_ = (uint32_t)(0 - inv);
        std::memset(rr_, 0, sizeof(rr_)); rr_[0] = 1;                    // R^2 mod n by repeated doubling
        for (int i = 0; i < 64 * L; ++i) {
            uint32_t carry = 0;
            for (int j = 0; j < L; ++j) { uint32_t v = rr_[j]; rr_[j] = (v << 1) | carry; carry = v >> 31; }
            if (carry || cmp(rr_, n_) >= 0) sub(rr_, n_);
        }
    }
    using Num = std::array<uint32_t, L>;
    Num fromBE(const Bytes& be) const { Num r; load(be, r.data()); return r; }
    Bytes toBE(const Num& a, bool padded) const {
        Bytes o(4 * L);
        for (int i = 0; i < L; ++i) { uint8_t* p = &o[4 * L - 4 * (i + 1)]; p[0] = (uint8_t)(a[i] >> 24); p[1] = (uint8_t)(a[i] >> 16); p[2] = (uint8_t)(a[i] >> 8); p[3] = (uint8_t)a[i]; }
        if (!padded) { size_t z = 0; while (z < o.size() && o[z] == 0) ++z; o.erase(o.begin(), o.begin() + z); }
        return o;
    }
    bool isZero(const Num& a) const { for (uint32_t v : a) if (v) return false; return true; }
    bool less(const Num& a) const { return cmp(a.data(), n_) < 0; }          // a < N
    Num mulmod(const Num& a, const Num& b) const { Num t, o; mul(t.data(), a.data(), b.data()); mul(o.data(), t.data(), rr_); return o; }
    Num addmod(const Num& a, const Num& b) const {
        Num o; uint64_t c = 0;
        for (int i = 0; i < L; ++i) { uint64_t s = (uint64_t)a[i] + b[i] + c; o[i] = (uint32_t)s; c = s >> 32; }
        if (c || cmp(o.data(), n_) >= 0) sub(o.data(), n_);
        return o;
    }
    // base^exp mod N, exp = big-endian bytes of any length
    Num powmod(const Num& base, const Bytes& exp) const {
        Num one{}; one[0] = 1;
        Num a, r, t; mul(a.data(), base.data(), rr_); mul(r.data(), one.data(), rr_);
        for (uint8_t byte : exp) for (int bit = 7; bit >= 0; --bit) {
            mul(t.data(), r.data(), r.data()); r = t;
            if ((byte >> bit) & 1) { mul(t.data(), r.data(), a.data()); r = t; }
        }
        mul(t.data(), r.data(), one.data());
        return t;
    }
private:
    uint32_t n_[L], rr_[L], ninv_;
    static void load(const Bytes& be, uint32_t* l) {
        std::memset(l, 0, 4 * L);
        for (size_t i = 0; i < be.size() && i < (size_t)4 * L; ++i) { const size_t pos = be.size() - 1 - i; l[i / 4] |= (uint32_t)be[pos] << (8 * (i % 4)); }
    }
    static int cmp(const uint32_t* a, const uint32_t* b) { for (int i = L - 1; i >= 0; --i) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1; return 0; }
    static void sub(uint32_t* a, const uint32_t* b) { int64_t br = 0; for (int i = 0; i < L; ++i) { int64_t v = (int64_t)a[i] - b[i] - br; br = v < 0; a[i] = (uint32_t)v; } }
    void mul(uint32_t* out, const uint32_t* a, const uint32_t* b) const {
        uint32_t t[L + 2] = {};
        for (int i = 0; i < L; ++i) {
            uint64_t c = 0;
            for (int j = 0; j < L; ++j) { uint64_t s = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c; t[j] = (uint32_t)s; c = s >> 32; }
            uint64_t s = (uint64_t)t[L] + c; t[L] = (uint32_t)s; t[L + 1] = (uint32_t)(s >> 32);
            uint32_t m = t[0] * ninv_;
            s = (uint64_t)t[0] + (uint64_t)m * n_[0]; c = s >> 32;
            for (int j = 1; j < L; ++j) { s = (uint64_t)t[j] + (uint64_t)m * n_[j] + c; t[j - 1] = (uint32_t)s; c = s >> 32; }
            s = (uint64_t)t[L] + c; t[L - 1] = (uint32_t)s; c = s >> 32;
            t[L] = t[L + 1] + (uint32_t)c; t[L + 1] = 0;
        }
        uint32_t r[L]; std::memcpy(r, t, sizeof(r));
        if (t[L] || cmp(r, n_) >= 0) sub(r, n_);
        std::memcpy(out, r, sizeof(r));
    }
};

using Mod3072 = ModN<96>;
using Mod2048 = ModN<64>;

inline const char* kPrimeHex3072 =
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD"
    "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
    "83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
    "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
    "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";

// ------------------------------------------------------------------ SRP-6a server (user "Pair-Setup", password = the code)
class SrpServer {
public:
    // Picks salt and private value; returns B (384 bytes) and the salt (16 bytes).
    void begin(const std::string& pin, Bytes& Bpub, Bytes& saltOut) {
        const Bytes N = fromHex(kPrimeHex3072);
        mod_.reset(new Mod3072(N));
        n_ = N;
        Bytes g(1, 5);
        salt_ = randomBytes(16); if (salt_[0] == 0) salt_[0] = 1;                  // the reference hashes the salt as a number: no leading zero
        const Bytes inner = sha512(toBytes("Pair-Setup:" + pin));
        const Bytes x = sha512(cat({ salt_, inner }));
        auto G = mod_->fromBE(g);
        v_ = mod_->powmod(G, x);
        const Bytes k = sha512(cat({ N, pad(g) }));
        const auto kk = mod_->fromBE(k);
        do {
            b_ = randomBytes(32);
            const auto gb = mod_->powmod(G, b_);
            B_ = mod_->addmod(mod_->mulmod(kk, v_), gb);
            Bbytes_ = mod_->toBE(B_, false);
        } while (Bbytes_.size() != 384);                                          // keep B at its full length (leading zeros would change what is hashed)
        Bpub = Bbytes_; saltOut = salt_;
    }
    // Checks the phone's A and proof M1. Fills the server proof M2 and the session key K (64 bytes).
    bool finish(const Bytes& Abe, const Bytes& M1, Bytes& M2out) {
        if (!mod_ || Abe.empty() || Abe.size() > 384) return false;
        const auto A = mod_->fromBE(Abe);
        if (mod_->isZero(A) || !mod_->less(A)) return false;
        Bytes Abytes = Abe; while (!Abytes.empty() && Abytes[0] == 0) Abytes.erase(Abytes.begin());
        const Bytes u = sha512(cat({ pad(Abytes), pad(Bbytes_) }));
        const auto vu = mod_->powmod(v_, u);
        const auto S = mod_->powmod(mod_->mulmod(A, vu), b_);
        K_ = sha512(mod_->toBE(S, false));
        const Bytes hN = sha512(n_), hg = sha512(Bytes(1, 5)), hI = sha512(toBytes("Pair-Setup"));
        Bytes x(64); for (int i = 0; i < 64; ++i) x[i] = hN[i] ^ hg[i];
        const Bytes want = sha512(cat({ x, hI, salt_, Abytes, Bbytes_, K_ }));
        uint8_t d = 0; if (M1.size() != 64) return false;
        for (int i = 0; i < 64; ++i) d |= want[i] ^ M1[i];
        if (d) return false;
        M2out = sha512(cat({ Abytes, M1, K_ }));
        return true;
    }
    const Bytes& key() const { return K_; }
private:
    Bytes pad(const Bytes& v) const { Bytes o(384 - std::min<size_t>(384, v.size()), 0); o.insert(o.end(), v.begin(), v.end()); return o; }
    std::unique_ptr<Mod3072> mod_;
    Bytes n_, salt_, b_, Bbytes_, K_;
    Mod3072::Num v_{}, B_{};
};

// ------------------------------------------------------------------ remembered devices + our own identity
class PairStore {
public:
    // forcedSeed: use this Ed25519 seed as our identity (so it matches the "pk" we advertise); empty = make / load our own.
    explicit PairStore(std::string path = "", std::string accessoryId = "00:00:00:00:00:00", Bytes forcedSeed = {}) : path_(std::move(path)), id_(std::move(accessoryId)) {
        load(); if (forcedSeed.size() == 32) seed_ = forcedSeed;
        if (seed_.empty()) seed_ = randomBytes(32);
        save();
    }
    const std::string& accessoryId() const { return id_; }
    Bytes ltpk() const { Bytes p(32); mcrypto::ed25519Public(p.data(), seed_.data()); return p; }
    Bytes sign(const Bytes& msg) const { Bytes s(64); mcrypto::ed25519Sign(s.data(), msg.data(), msg.size(), seed_.data()); return s; }
    void add(const std::string& id, const Bytes& ltpk) { devices_[id] = ltpk; save(); }
    bool find(const std::string& id, Bytes& ltpk) const { auto it = devices_.find(id); if (it == devices_.end()) return false; ltpk = it->second; return true; }
    size_t count() const { return devices_.size(); }
    void forgetAll() { devices_.clear(); save(); }
private:
    void load() {
        if (path_.empty()) return;
        std::ifstream f(path_); std::string a, b;
        while (f >> a >> b) { if (a == "seed") seed_ = fromHex(b); else devices_[a] = fromHex(b); }
        if (seed_.size() != 32) seed_.clear();
    }
    void save() const {
        if (path_.empty()) return;
        std::ofstream f(path_, std::ios::trunc); f << "seed " << hexOf(seed_) << "\n";
        for (auto& d : devices_) f << d.first << " " << hexOf(d.second) << "\n";
    }
    std::string path_, id_; Bytes seed_; std::map<std::string, Bytes> devices_;
};


// ------------------------------------------------------------------ the OLDER "pair-setup-pin" pairing (plist bodies): SRP-2048 / SHA-1 + AES-GCM
inline Bytes sha1(const Bytes& d) {
    uint32_t hh[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    Bytes m = d; m.push_back(0x80); while (m.size() % 64 != 56) m.push_back(0);
    const uint64_t bits = (uint64_t)d.size() * 8; for (int i = 7; i >= 0; --i) m.push_back((uint8_t)(bits >> (8 * i)));
    auto rol = [](uint32_t v, int s) { return (v << s) | (v >> (32 - s)); };
    for (size_t o = 0; o < m.size(); o += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = (uint32_t)m[o + 4 * i] << 24 | (uint32_t)m[o + 4 * i + 1] << 16 | (uint32_t)m[o + 4 * i + 2] << 8 | m[o + 4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = hh[0], b = hh[1], c = hh[2], d2 = hh[3], e = hh[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d2); k = 0x5A827999; } else if (i < 40) { f = b ^ c ^ d2; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d2) | (c & d2); k = 0x8F1BBCDC; } else { f = b ^ c ^ d2; k = 0xCA62C1D6; }
            const uint32_t t = rol(a, 5) + f + e + k + w[i]; e = d2; d2 = c; c = rol(b, 30); b = a; a = t;
        }
        hh[0] += a; hh[1] += b; hh[2] += c; hh[3] += d2; hh[4] += e;
    }
    Bytes out(20); for (int i = 0; i < 5; ++i) for (int j = 0; j < 4; ++j) out[4 * i + j] = (uint8_t)(hh[i] >> (24 - 8 * j));
    return out;
}

// AES-128-GCM with an IV of any length (the phone uses 16 bytes). tag is 16 bytes.
class Gcm {
public:
    explicit Gcm(const uint8_t key[16]) { aes_.setKey(key); uint8_t z[16] = {}; aes_.encryptBlock(z, H_); }
    // encrypt==false: ct -> pt, and returns whether the tag matched
    bool crypt(bool encrypt, const Bytes& iv, const Bytes& in, Bytes& out, uint8_t tag[16]) const {
        uint8_t J0[16];
        if (iv.size() == 12) { std::memcpy(J0, iv.data(), 12); J0[12] = J0[13] = J0[14] = 0; J0[15] = 1; }
        else {
            uint8_t y[16] = {};
            ghashBlocks(y, iv.data(), iv.size());
            uint8_t lenb[16] = {}; const uint64_t bits = (uint64_t)iv.size() * 8; for (int i = 0; i < 8; ++i) lenb[15 - i] = (uint8_t)(bits >> (8 * i));
            ghashBlocks(y, lenb, 16); std::memcpy(J0, y, 16);
        }
        uint8_t ctr[16]; std::memcpy(ctr, J0, 16);
        out.resize(in.size());
        for (size_t o = 0; o < in.size(); o += 16) {
            incr32(ctr); uint8_t ks[16]; aes_.encryptBlock(ctr, ks);
            for (size_t i = 0; i < 16 && o + i < in.size(); ++i) out[o + i] = in[o + i] ^ ks[i];
        }
        const Bytes& ct = encrypt ? out : in;
        uint8_t y[16] = {}; ghashBlocks(y, ct.data(), ct.size());
        uint8_t lenb[16] = {}; const uint64_t cb = (uint64_t)ct.size() * 8; for (int i = 0; i < 8; ++i) lenb[15 - i] = (uint8_t)(cb >> (8 * i));
        ghashBlocks(y, lenb, 16);
        uint8_t ej[16]; aes_.encryptBlock(J0, ej);
        uint8_t calc[16]; for (int i = 0; i < 16; ++i) calc[i] = y[i] ^ ej[i];
        if (encrypt) { std::memcpy(tag, calc, 16); return true; }
        uint8_t d = 0; for (int i = 0; i < 16; ++i) d |= calc[i] ^ tag[i];
        return d == 0;
    }
private:
    static void incr32(uint8_t c[16]) { for (int i = 15; i >= 12; --i) if (++c[i]) break; }
    void mulH(uint8_t x[16]) const {                       // x = x * H in GF(2^128)
        uint8_t z[16] = {}, v[16]; std::memcpy(v, H_, 16);
        for (int i = 0; i < 128; ++i) {
            if (x[i / 8] & (0x80 >> (i % 8))) for (int j = 0; j < 16; ++j) z[j] ^= v[j];
            const bool lsb = v[15] & 1; for (int j = 15; j > 0; --j) v[j] = (uint8_t)((v[j] >> 1) | (v[j - 1] << 7)); v[0] >>= 1;
            if (lsb) v[0] ^= 0xE1;
        }
        std::memcpy(x, z, 16);
    }
    void ghashBlocks(uint8_t y[16], const uint8_t* d, size_t n) const {
        for (size_t o = 0; o < n; o += 16) { uint8_t b[16] = {}; std::memcpy(b, d + o, std::min<size_t>(16, n - o)); for (int i = 0; i < 16; ++i) y[i] ^= b[i]; mulH(y); }
    }
    mcrypto::Aes128 aes_; uint8_t H_[16];
};

inline const char* kPrimeHex2048 =
    "AC6BDB41324A9A9BF166DE5E1389582FAF72B6651987EE07FC3192943DB56050A37329CBB4A099ED8193E0757767A13D"
    "D52312AB4B03310DCD7F48A9DA04FD50E8083969EDB767B0CF6095179A163AB3661A05FBD5FAAAE82918A9962F0B93B8"
    "55F97993EC975EEAA80D740ADBF4FF747359D041D5C33EA71D281E446B14773BCA97B43A23FB801676BD207A436C6481"
    "F1D2B9078717461A5B9D32E688F87748544523B524B0D57D5EA77A2775D2ECFA032CFBDBF52FB3786160279004E57AE6"
    "AF874E7303CE53299CCC041C7BC308D82A5698F3A8D0C38271AE35F8E9DBFBB694B5C803D89F7AE435DE236D525F5475"
    "9B65E372FCD68EF20FA7111F9E4AFF73";

// SRP-6a server for the old pairing: g = 2, 2048-bit group, SHA-1; user name = what the phone sends in step 1; K = H(S|0)||H(S|1)
class LegacySrp {
public:
    void begin(const std::string& user, const std::string& pin, Bytes& Bpub, Bytes& saltOut) {
        n_ = fromHex(kPrimeHex2048); user_ = user;
        mod_.reset(new Mod2048(n_));
        const Bytes g(1, 2);
        salt_ = randomBytes(16); if (salt_[0] == 0) salt_[0] = 1;
        const Bytes x = sha1(cat({ salt_, sha1(toBytes(user + ":" + pin)) }));
        const auto G = mod_->fromBE(g);
        v_ = mod_->powmod(G, x);
        const auto kk = mod_->fromBE(sha1(cat({ n_, pad(g) })));
        do {
            b_ = randomBytes(32);
            B_ = mod_->addmod(mod_->mulmod(kk, v_), mod_->powmod(G, b_));
            Bbytes_ = mod_->toBE(B_, false);
        } while (Bbytes_.size() != 256);
        Bpub = Bbytes_; saltOut = salt_;
    }
    bool finish(const Bytes& Abe, const Bytes& M1, Bytes& M2out) {
        if (!mod_ || Abe.empty() || Abe.size() > 256) return false;
        const auto A = mod_->fromBE(Abe);
        if (mod_->isZero(A) || !mod_->less(A)) return false;
        Bytes Ab = strip(Abe);
        const Bytes u = sha1(cat({ pad(Ab), pad(Bbytes_) }));
        const auto S = mod_->powmod(mod_->mulmod(A, mod_->powmod(v_, u)), b_);
        const Bytes Sb = mod_->toBE(S, false);
        K_ = cat({ sha1(cat({ Sb, Bytes{ 0, 0, 0, 0 } })), sha1(cat({ Sb, Bytes{ 0, 0, 0, 1 } })) });     // 40 bytes
        const Bytes hN = sha1(n_), hg = sha1(Bytes(1, 2));
        Bytes x(20); for (int i = 0; i < 20; ++i) x[i] = hN[i] ^ hg[i];
        x = strip(x);                                                                                   // the reference XORs two numbers: leading zero bytes vanish
        const Bytes want = sha1(cat({ x, sha1(toBytes(user_)), salt_, Ab, Bbytes_, K_ }));
        dbgWant_ = want;
        if (M1.size() != 20) return false;
        uint8_t d = 0; for (int i = 0; i < 20; ++i) d |= want[i] ^ M1[i];
        if (d) return false;
        M2out = sha1(cat({ Ab, M1, K_ }));
        return true;
    }
    const Bytes& key() const { return K_; }
    Bytes dbgWant_;
private:
    static Bytes strip(Bytes v) { size_t z = 0; while (z < v.size() && v[z] == 0) ++z; v.erase(v.begin(), v.begin() + z); return v; }
    Bytes pad(const Bytes& v) const { Bytes o(256 - std::min<size_t>(256, v.size()), 0); o.insert(o.end(), v.begin(), v.end()); return o; }
    std::unique_ptr<Mod2048> mod_;
    Bytes n_, salt_, b_, Bbytes_, K_; std::string user_;
    Mod2048::Num v_{}, B_{};
};

// The three plist steps of "pair-setup-pin", with the plist handling left to the caller.
class LegacyPinSetup {
public:
    // replyIvAdd: the phone encrypts its key with iv[15]+1; Apple's server answers with iv[15]+2 (UxPlay wiki, "crypto"). A phone drops the
    // connection if that is wrong, so 2 is the default.
    LegacyPinSetup(PairStore& store, std::string pin, int replyIvAdd = 2) : store_(store), pin_(std::move(pin)), add_(replyIvAdd) {}
    bool step1(const std::string& user, Bytes& B, Bytes& salt) { user_ = user; srp_.begin(user, pin_, B, salt); stage_ = 1; return true; }
    bool step2(const Bytes& A, const Bytes& M1, Bytes& M2) { if (stage_ != 1) return false; if (!srp_.finish(A, M1, M2)) { stage_ = 0; return false; } stage_ = 2; return true; }
    // The phone's Ed25519 key arrives AES-GCM encrypted; ours goes back the same way. Remembers the phone.
    bool step3(const Bytes& epk, const Bytes& tag, Bytes& epkOut, Bytes& tagOut) {
        if (stage_ != 2 || epk.size() != 32 || tag.size() != 16) return false;
        const Bytes K = srp_.key();
        const Bytes hk = sha512(cat({ toBytes("Pair-Setup-AES-Key"), K })), hi = sha512(cat({ toBytes("Pair-Setup-AES-IV"), K }));
        const Bytes k(hk.begin(), hk.begin() + 16);
        const Bytes iv(hi.begin(), hi.begin() + 16);
        Gcm gcm(k.data());
        Bytes ivIn = iv; ivIn[15] = (uint8_t)(ivIn[15] + 1);                                     // the phone uses the IV with its last byte increased by one
        Bytes clientPk; uint8_t t[16]; std::memcpy(t, tag.data(), 16);
        if (!gcm.crypt(false, ivIn, epk, clientPk, t)) { stage_ = 0; return false; }
        store_.add(user_, clientPk);
        Bytes ivOut = iv; ivOut[15] = (uint8_t)(ivOut[15] + add_);
        const Bytes ours = store_.ltpk(); uint8_t to[16];
        gcm.crypt(true, ivOut, ours, epkOut, to); tagOut.assign(to, to + 16);
        stage_ = 3; done_ = true; clientPk_ = clientPk;
        return true;
    }
    bool complete() const { return done_; }
    const Bytes& clientKey() const { return clientPk_; }
    const LegacySrp& srp() const { return srp_; }
private:
    PairStore& store_; std::string pin_, user_; int add_; Bytes clientPk_; LegacySrp srp_; int stage_ = 0; bool done_ = false;
};

// ------------------------------------------------------------------ pair-setup (the code handshake)
class PairSetup {
public:
    PairSetup(PairStore& store, std::string pin) : store_(store), pin_(std::move(pin)) {}
    bool complete() const { return done_; }
    bool transient() const { return transient_; }            // finished after M4: the channel keys come straight from the SRP key
    const Bytes& sessionKey() const { return srp_.key(); }   // the SRP key K (64 bytes): the shared secret of a transient pairing
    Bytes readKey() const { return hkdf512(srp_.key(), "Control-Salt", "Control-Write-Encryption-Key"); }
    Bytes writeKey() const { return hkdf512(srp_.key(), "Control-Salt", "Control-Read-Encryption-Key"); }
    // body in -> body out. Never throws; a failed step answers with the standard error TLV.
    Bytes step(const Bytes& body) {
        const TlvMap in = tlvParse(body);
        auto st = in.find(T_State); if (st == in.end() || st->second.size() != 1) return tlvError(2, ERR_AUTH);
        switch (st->second[0]) {
            case 1: {
                auto fl = in.find(T_Flags); transient_ = fl != in.end() && !fl->second.empty() && (fl->second[0] & 0x10);   // "transient" = no long-term keys, just the code
                Bytes B, salt; srp_.begin(pin_, B, salt); stage_ = 1;
                return tlvBuild({ { T_State, one(2) }, { T_Salt, salt }, { T_PublicKey, B } });     // same field order as a receiver verified against iOS 26
            }
            case 3: {
                if (stage_ != 1) return tlvError(4, ERR_AUTH);
                auto A = in.find(T_PublicKey), P = in.find(T_Proof);
                Bytes M2;
                if (A == in.end() || P == in.end() || !srp_.finish(A->second, P->second, M2)) { stage_ = 0; return tlvError(4, ERR_AUTH); }   // wrong code
                stage_ = 3; if (transient_) done_ = true;
                return tlvBuild({ { T_State, one(4) }, { T_Proof, M2 } });
            }
            case 5: {
                if (stage_ != 3) return tlvError(6, ERR_AUTH);
                const Bytes K = srp_.key();
                const Bytes sk = hkdf512(K, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info");
                auto E = in.find(T_EncryptedData); Bytes plain;
                if (E == in.end() || !openMsg(sk, "PS-Msg05", E->second, plain)) { stage_ = 0; return tlvError(6, ERR_AUTH); }
                const TlvMap sub = tlvParse(plain);
                auto id = sub.find(T_Identifier), pk = sub.find(T_PublicKey), sig = sub.find(T_Signature);
                if (id == sub.end() || pk == sub.end() || sig == sub.end() || pk->second.size() != 32 || sig->second.size() != 64) { stage_ = 0; return tlvError(6, ERR_AUTH); }
                const Bytes ctlX = hkdf512(K, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info");
                const Bytes info = cat({ ctlX, id->second, pk->second });
                if (!mcrypto::ed25519Verify(sig->second.data(), info.data(), info.size(), pk->second.data())) { stage_ = 0; return tlvError(6, ERR_AUTH); }
                store_.add(std::string(id->second.begin(), id->second.end()), pk->second);          // remembered: this phone no longer needs the code
                const Bytes accX = hkdf512(K, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info");
                const Bytes aid = toBytes(store_.accessoryId()), lt = store_.ltpk();
                const Bytes asig = store_.sign(cat({ accX, aid, lt }));
                const Bytes subOut = tlvBuild({ { T_Identifier, aid }, { T_PublicKey, lt }, { T_Signature, asig } });
                done_ = true; stage_ = 5;
                return tlvBuild({ { T_State, one(6) }, { T_EncryptedData, sealMsg(sk, "PS-Msg06", subOut) } });
            }
        }
        return tlvError(2, ERR_AUTH);
    }
private:
    PairStore& store_; std::string pin_; SrpServer srp_; int stage_ = 0; bool done_ = false, transient_ = false;
};

// ------------------------------------------------------------------ pair-verify (every later connection)
class PairVerify {
public:
    explicit PairVerify(PairStore& store) : store_(store) {}
    bool verified() const { return verified_; }
    Bytes step(const Bytes& body) {
        const TlvMap in = tlvParse(body);
        auto st = in.find(T_State); if (st == in.end() || st->second.size() != 1) return tlvError(2, ERR_AUTH);
        if (st->second[0] == 1) {
            auto A = in.find(T_PublicKey); if (A == in.end() || A->second.size() != 32) return tlvError(2, ERR_AUTH);
            cliPub_ = A->second;
            const Bytes sec = randomBytes(32);
            srvPub_.assign(32, 0); mcrypto::x25519Public(srvPub_.data(), sec.data());
            shared_.assign(32, 0); mcrypto::x25519(shared_.data(), sec.data(), cliPub_.data());
            sk_ = hkdf512(shared_, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info");
            const Bytes aid = toBytes(store_.accessoryId());
            const Bytes sig = store_.sign(cat({ srvPub_, aid, cliPub_ }));
            const Bytes sub = tlvBuild({ { T_Identifier, aid }, { T_Signature, sig } });
            stage_ = 1;
            return tlvBuild({ { T_State, one(2) }, { T_PublicKey, srvPub_ }, { T_EncryptedData, sealMsg(sk_, "PV-Msg02", sub) } });
        }
        if (st->second[0] == 3 && stage_ == 1) {
            auto E = in.find(T_EncryptedData); Bytes plain;
            if (E == in.end() || !openMsg(sk_, "PV-Msg03", E->second, plain)) return tlvError(4, ERR_AUTH);
            const TlvMap sub = tlvParse(plain);
            auto id = sub.find(T_Identifier), sig = sub.find(T_Signature);
            if (id == sub.end() || sig == sub.end() || sig->second.size() != 64) return tlvError(4, ERR_AUTH);
            peerId_.assign(id->second.begin(), id->second.end());
            Bytes lt;
            if (!store_.find(peerId_, lt)) return tlvError(4, ERR_AUTH);                    // never paired: the phone will ask for the code
            const Bytes info = cat({ cliPub_, id->second, srvPub_ });
            if (!mcrypto::ed25519Verify(sig->second.data(), info.data(), info.size(), lt.data())) return tlvError(4, ERR_AUTH);
            verified_ = true; stage_ = 3;
            return tlvBuild({ { T_State, one(4) } });
        }
        return tlvError(2, ERR_AUTH);
    }
    const std::string& peerId() const { return peerId_; }
    // key the server uses to DECRYPT what the phone sends / to ENCRYPT what it answers
    Bytes readKey() const { return hkdf512(shared_, "Control-Salt", "Control-Write-Encryption-Key"); }
    Bytes writeKey() const { return hkdf512(shared_, "Control-Salt", "Control-Read-Encryption-Key"); }
    const Bytes& sharedSecret() const { return shared_; }
private:
    PairStore& store_; Bytes cliPub_, srvPub_, shared_, sk_; std::string peerId_; int stage_ = 0; bool verified_ = false;
};

// ------------------------------------------------------------------ encrypted connection framing
class Channel {
public:
    void enable(const Bytes& readKey, const Bytes& writeKey) { rk_ = readKey; wk_ = writeKey; on_ = true; rc_ = wc_ = 0; }
    bool enabled() const { return on_; }
    // Feed raw bytes from the socket; appends any complete decrypted data to `out`. false = bad tag (drop the connection).
    bool decrypt(const uint8_t* d, size_t n, Bytes& out) {
        if (!on_) { out.insert(out.end(), d, d + n); return true; }
        in_.insert(in_.end(), d, d + n);
        for (;;) {
            if (in_.size() < 2) return true;
            const size_t len = (size_t)in_[0] | (size_t)in_[1] << 8;
            if (in_.size() < 2 + len + 16) return true;
            Bytes ct(in_.begin() + 2, in_.begin() + 2 + len + 16), pt, aad(in_.begin(), in_.begin() + 2);
            uint8_t nonce[12] = {}; for (int i = 0; i < 8; ++i) nonce[4 + i] = (uint8_t)(rc_ >> (8 * i));
            if (!aeadOpen(rk_, nonce, ct, pt, aad)) return false;
            ++rc_; out.insert(out.end(), pt.begin(), pt.end());
            in_.erase(in_.begin(), in_.begin() + 2 + len + 16);
        }
    }
    Bytes encrypt(const uint8_t* d, size_t n) {
        if (!on_) return Bytes(d, d + n);
        Bytes o;
        for (size_t off = 0; off < n; off += 1024) {
            const size_t len = std::min<size_t>(1024, n - off);
            Bytes aad{ (uint8_t)len, (uint8_t)(len >> 8) };
            uint8_t nonce[12] = {}; for (int i = 0; i < 8; ++i) nonce[4 + i] = (uint8_t)(wc_ >> (8 * i));
            ++wc_;
            Bytes sealed = aeadSeal(wk_, nonce, Bytes(d + off, d + off + len), aad);
            o.insert(o.end(), aad.begin(), aad.end()); o.insert(o.end(), sealed.begin(), sealed.end());
        }
        return o;
    }
private:
    bool on_ = false; Bytes rk_, wk_, in_; uint64_t rc_ = 0, wc_ = 0;
};

} // namespace ap2
