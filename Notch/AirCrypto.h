#pragma once
// AirCrypto.h -- the small amount of crypto the RAOP handshake needs, header-only and dependency-free:
//   * SHA-1 (for RSA-OAEP),  * AES-128-CBC decrypt (the audio stream),  * a 2048-bit RSA private-key operation
//   (Montgomery modular exponentiation) used to unwrap the session key and to answer Apple-Challenge,
//   * base64.
// Everything here only ever touches the public, well-known AirPlay key and a LAN-local session key, so
// constant-time hardening is deliberately not attempted. Tested against OpenSSL (see tests/test_crypto.py).

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "AirKey.h"

namespace aircrypto {

// ---------------- SHA-1 ----------------
struct Sha1 {
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    uint8_t buf[64]; size_t blen = 0; uint64_t total = 0;
    static uint32_t rol(uint32_t v, int s) { return (v << s) | (v >> (32 - s)); }
    void block(const uint8_t* p) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    void update(const uint8_t* p, size_t n) {
        total += n;
        while (n) {
            size_t take = std::min(n, 64 - blen);
            std::memcpy(buf + blen, p, take); blen += take; p += take; n -= take;
            if (blen == 64) { block(buf); blen = 0; }
        }
    }
    void final(uint8_t out[20]) {
        uint64_t bits = total * 8;
        uint8_t pad = 0x80; update(&pad, 1);
        uint8_t z = 0; while (blen != 56) update(&z, 1);
        uint8_t l[8]; for (int i = 0; i < 8; ++i) l[i] = (uint8_t)(bits >> (56 - 8 * i));
        update(l, 8);
        for (int i = 0; i < 5; ++i) { out[4 * i] = (uint8_t)(h[i] >> 24); out[4 * i + 1] = (uint8_t)(h[i] >> 16); out[4 * i + 2] = (uint8_t)(h[i] >> 8); out[4 * i + 3] = (uint8_t)h[i]; }
    }
};

// ---------------- AES-128 (decrypt only) + CBC ----------------
class Aes128 {
public:
    explicit Aes128(const uint8_t key[16]) {
        initTables();
        std::memcpy(rk_, key, 16);
        uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4) {
            uint8_t t[4]; std::memcpy(t, rk_ + i - 4, 4);
            if (i % 16 == 0) {
                uint8_t x = t[0]; t[0] = sbox()[t[1]] ^ rcon; t[1] = sbox()[t[2]]; t[2] = sbox()[t[3]]; t[3] = sbox()[x];
                rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
            }
            for (int j = 0; j < 4; ++j) rk_[i + j] = rk_[i - 16 + j] ^ t[j];
        }
    }
    void decryptBlock(const uint8_t in[16], uint8_t out[16]) const {
        uint8_t s[16]; std::memcpy(s, in, 16);
        addKey(s, 10);
        for (int round = 9; round >= 0; --round) {
            invShiftRows(s);
            for (int i = 0; i < 16; ++i) s[i] = isbox()[s[i]];
            addKey(s, round);
            if (round) invMix(s);
        }
        std::memcpy(out, s, 16);
    }
    // CBC with the IV reset per call (RAOP re-uses the same IV for every packet). Trailing bytes (< 16) are left as is.
    void cbcDecrypt(const uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t len) const {
        uint8_t prev[16]; std::memcpy(prev, iv, 16);
        size_t full = len & ~(size_t)15;
        for (size_t o = 0; o < full; o += 16) {
            uint8_t cur[16]; std::memcpy(cur, in + o, 16);        // in/out may alias
            uint8_t d[16]; decryptBlock(cur, d);
            for (int i = 0; i < 16; ++i) out[o + i] = d[i] ^ prev[i];
            std::memcpy(prev, cur, 16);
        }
        if (out != in) std::memcpy(out + full, in + full, len - full);
    }
private:
    uint8_t rk_[176];
    static uint8_t* sboxMut() { static uint8_t t[256]; return t; }
    static uint8_t* isboxMut() { static uint8_t t[256]; return t; }
    static const uint8_t* sbox() { return sboxMut(); }
    static const uint8_t* isbox() { return isboxMut(); }
    static void initTables() {
        static bool done = false; if (done) return;
        uint8_t p = 1, q = 1;
        do {
            p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
            q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            auto rotl = [](uint8_t v, int s) { return (uint8_t)((v << s) | (v >> (8 - s))); };
            sboxMut()[p] = (uint8_t)(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
        } while (p != 1);
        sboxMut()[0] = 0x63;
        for (int i = 0; i < 256; ++i) isboxMut()[sboxMut()[i]] = (uint8_t)i;
        done = true;
    }
    void addKey(uint8_t* s, int round) const { for (int i = 0; i < 16; ++i) s[i] ^= rk_[round * 16 + i]; }
    static void invShiftRows(uint8_t* s) {
        uint8_t t;
        t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
    }
    static uint8_t gm(uint8_t a, uint8_t b) {
        uint8_t r = 0;
        while (b) { if (b & 1) r ^= a; a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0)); b >>= 1; }
        return r;
    }
    static void invMix(uint8_t* s) {
        for (int c = 0; c < 4; ++c) {
            uint8_t* p = s + 4 * c; uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            p[0] = gm(a0, 14) ^ gm(a1, 11) ^ gm(a2, 13) ^ gm(a3, 9);
            p[1] = gm(a0, 9) ^ gm(a1, 14) ^ gm(a2, 11) ^ gm(a3, 13);
            p[2] = gm(a0, 13) ^ gm(a1, 9) ^ gm(a2, 14) ^ gm(a3, 11);
            p[3] = gm(a0, 11) ^ gm(a1, 13) ^ gm(a2, 9) ^ gm(a3, 14);
        }
    }
};

// ---------------- 2048-bit RSA private operation ----------------
class RsaKey {
public:
    static constexpr int L = 64;   // 32-bit limbs
    RsaKey() {
        toLimbs(AIRPLAY_RSA_N, n_); toLimbs(AIRPLAY_RSA_D, d_);
        uint32_t inv = 1;                                    // -n^-1 mod 2^32 by Newton iteration
        for (int i = 0; i < 5; ++i) inv *= 2 - n_[0] * inv;
        ninv_ = (uint32_t)(0 - inv);
        std::memset(rr_, 0, sizeof(rr_)); rr_[0] = 1;        // R^2 mod n: double 1 up 2*32*L times
        for (int i = 0; i < 64 * L; ++i) {
            uint32_t carry = 0;
            for (int j = 0; j < L; ++j) { uint32_t v = rr_[j]; rr_[j] = (v << 1) | carry; carry = v >> 31; }
            if (carry || cmp(rr_, n_) >= 0) sub(rr_, n_);
        }
    }
    // raw c^d mod n on a 256-byte big-endian block
    bool privateOp(const uint8_t in[256], uint8_t out[256]) const {
        uint32_t c[L], r[L], a[L], one[L] = {1};
        toLimbs(in, c);
        if (cmp(c, n_) >= 0) return false;
        mul(a, c, rr_);                                      // base in Montgomery form
        mul(r, one, rr_);                                    // 1 in Montgomery form
        for (int bit = 32 * L - 1; bit >= 0; --bit) {
            mul(r, r, r);
            if ((d_[bit >> 5] >> (bit & 31)) & 1) mul(r, r, a);
        }
        mul(r, r, one);
        fromLimbs(r, out);
        return true;
    }
    // RSAES-OAEP (SHA-1, empty label) decrypt. Returns the plaintext (the 16-byte AES key for RAOP) or empty.
    std::vector<uint8_t> oaepDecrypt(const uint8_t* ct, size_t len) const {
        if (len != 256) return {};
        uint8_t em[256];
        if (!privateOp(ct, em) || em[0] != 0) return {};
        uint8_t* seed = em + 1; uint8_t* db = em + 21; const size_t dbLen = 256 - 21;
        uint8_t seedMask[20]; mgf1(seedMask, 20, db, dbLen);        // seed = maskedSeed ^ MGF1(maskedDB)
        for (int i = 0; i < 20; ++i) seed[i] ^= seedMask[i];
        mgf1xor(db, dbLen, seed, 20);                              // DB = maskedDB ^ MGF1(seed)
        Sha1 s; uint8_t lhash[20]; s.final(lhash);                 // SHA-1 of the empty label
        if (std::memcmp(db, lhash, 20) != 0) return {};
        size_t i = 20;
        while (i < dbLen && db[i] == 0) ++i;
        if (i >= dbLen || db[i] != 1) return {};
        return std::vector<uint8_t>(db + i + 1, db + dbLen);
    }
    // RSASSA-PKCS1-v1_5 style "private encrypt" of raw data (no DigestInfo): what Apple-Challenge expects.
    bool signRaw(const uint8_t* data, size_t len, uint8_t out[256]) const {
        if (len > 256 - 11) return false;
        uint8_t em[256];
        em[0] = 0; em[1] = 1;
        std::memset(em + 2, 0xFF, 256 - 3 - len);
        em[256 - len - 1] = 0;
        std::memcpy(em + 256 - len, data, len);
        return privateOp(em, out);
    }
private:
    uint32_t n_[L], d_[L], rr_[L], ninv_;
    static void toLimbs(const uint8_t* be, uint32_t* l) {
        for (int i = 0; i < L; ++i) {
            const uint8_t* p = be + 256 - 4 * (i + 1);
            l[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        }
    }
    static void fromLimbs(const uint32_t* l, uint8_t* be) {
        for (int i = 0; i < L; ++i) { uint8_t* p = be + 256 - 4 * (i + 1); p[0] = (uint8_t)(l[i] >> 24); p[1] = (uint8_t)(l[i] >> 16); p[2] = (uint8_t)(l[i] >> 8); p[3] = (uint8_t)l[i]; }
    }
    static int cmp(const uint32_t* a, const uint32_t* b) {
        for (int i = L - 1; i >= 0; --i) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
        return 0;
    }
    static void sub(uint32_t* a, const uint32_t* b) {
        int64_t borrow = 0;
        for (int i = 0; i < L; ++i) { int64_t v = (int64_t)a[i] - b[i] - borrow; borrow = v < 0; a[i] = (uint32_t)v; }
    }
    // Montgomery product (CIOS): out = a*b*R^-1 mod n. out may alias a or b.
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
    static void mgf1(uint8_t* out, size_t outLen, const uint8_t* seed, size_t seedLen) {
        for (uint32_t counter = 0; outLen; ++counter) {
            Sha1 s; s.update(seed, seedLen);
            uint8_t c[4] = { (uint8_t)(counter >> 24), (uint8_t)(counter >> 16), (uint8_t)(counter >> 8), (uint8_t)counter };
            s.update(c, 4);
            uint8_t h[20]; s.final(h);
            size_t take = std::min<size_t>(20, outLen);
            std::memcpy(out, h, take); out += take; outLen -= take;
        }
    }
    static void mgf1xor(uint8_t* data, size_t len, const uint8_t* seed, size_t seedLen) {
        std::vector<uint8_t> mask(len); mgf1(mask.data(), len, seed, seedLen);
        for (size_t i = 0; i < len; ++i) data[i] ^= mask[i];
    }
};

// ---------------- base64 ----------------
inline std::vector<uint8_t> base64Decode(const std::string& s) {
    std::vector<uint8_t> out; uint32_t acc = 0; int bits = 0;
    for (char ch : s) {
        int v;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A'; else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + 52; else if (ch == '+') v = 62; else if (ch == '/') v = 63;
        else continue;                                       // '=' padding, whitespace
        acc = (acc << 6) | (uint32_t)v; bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((uint8_t)(acc >> bits)); }
    }
    return out;
}
inline std::string base64EncodeNoPad(const uint8_t* d, size_t n) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o; size_t i = 0;
    for (; i + 2 < n; i += 3) { uint32_t v = (uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8 | d[i + 2]; o += T[v >> 18]; o += T[(v >> 12) & 63]; o += T[(v >> 6) & 63]; o += T[v & 63]; }
    if (n - i == 1) { uint32_t v = (uint32_t)d[i] << 16; o += T[v >> 18]; o += T[(v >> 12) & 63]; }
    else if (n - i == 2) { uint32_t v = (uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8; o += T[v >> 18]; o += T[(v >> 12) & 63]; o += T[(v >> 6) & 63]; }
    return o;
}

} // namespace aircrypto
