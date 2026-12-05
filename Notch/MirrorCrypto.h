#pragma once
// MirrorCrypto.h -- the small crypto toolbox the AirPlay screen-mirroring receiver needs, with no
// external libraries: SHA-512, X25519 (key agreement), Ed25519 (sign / verify) and AES-128 in CTR mode.
// X25519 and Ed25519 follow TweetNaCl (public domain, D. J. Bernstein et al.); SHA-512 and AES are
// straightforward implementations of the standards. Results are checked against Python's `cryptography`
// package and the RFC 7748 / RFC 8032 test vectors by tests/test_mirror_crypto.cpp.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>
#ifdef _WIN32
  #include "NetCompat.h"      // winsock2.h first, then windows.h
  #include <bcrypt.h>
  #pragma comment(lib, "bcrypt.lib")
#endif

namespace mcrypto {

// ---------------------------------------------------------------- SHA-512
class Sha512 {
public:
    Sha512() { reset(); }
    void reset() {
        static const uint64_t iv[8] = {
            0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
            0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL };
        std::memcpy(h_, iv, sizeof(h_)); len_ = 0; fill_ = 0;
    }
    void update(const void* data, size_t n) {
        const uint8_t* p = (const uint8_t*)data; len_ += n;
        while (n) {
            size_t take = std::min(n, sizeof(buf_) - fill_);
            std::memcpy(buf_ + fill_, p, take); fill_ += take; p += take; n -= take;
            if (fill_ == sizeof(buf_)) { block(buf_); fill_ = 0; }
        }
    }
    void final(uint8_t out[64]) {
        uint64_t bits = len_ * 8; uint8_t pad = 0x80;
        update(&pad, 1); pad = 0;
        while (fill_ != 112) update(&pad, 1);
        uint8_t lenBytes[16] = {0};
        for (int i = 0; i < 8; ++i) lenBytes[15 - i] = (uint8_t)(bits >> (8 * i));
        update(lenBytes, 16);
        for (int i = 0; i < 8; ++i) for (int j = 0; j < 8; ++j) out[i * 8 + j] = (uint8_t)(h_[i] >> (56 - 8 * j));
    }
    static void hash(const void* data, size_t n, uint8_t out[64]) { Sha512 s; s.update(data, n); s.final(out); }
private:
    static uint64_t rotr(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
    void block(const uint8_t* p) {
        static const uint64_t K[80] = {
            0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,0x3956c25bf348b538ULL,
            0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,0xd807aa98a3030242ULL,0x12835b0145706fbeULL,
            0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,
            0xc19bf174cf692694ULL,0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
            0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,0x983e5152ee66dfabULL,
            0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,
            0x06ca6351e003826fULL,0x142929670a0e6e70ULL,0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,
            0x53380d139d95b3dfULL,0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
            0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,0xd192e819d6ef5218ULL,
            0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,
            0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,
            0x682e6ff3d6b2b8a3ULL,0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
            0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,0xca273eceea26619cULL,
            0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,
            0x113f9804bef90daeULL,0x1b710b35131c471bULL,0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,
            0x431d67c49c100d4cULL,0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL };
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) { w[i] = 0; for (int j = 0; j < 8; ++j) w[i] = (w[i] << 8) | p[i * 8 + j]; }
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
            uint64_t s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint64_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], hh = h_[7];
        for (int i = 0; i < 80; ++i) {
            uint64_t S1 = rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41), ch = (e & f) ^ (~e & g);
            uint64_t t1 = hh + S1 + ch + K[i] + w[i];
            uint64_t S0 = rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39), mj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += hh;
    }
    uint64_t h_[8]; uint8_t buf_[128]; size_t fill_ = 0; uint64_t len_ = 0;
};

// ---------------------------------------------------------------- random bytes
inline void randomBytes(uint8_t* out, size_t n) {
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) return;   // the OS generator
#endif
    std::random_device rd;                       // elsewhere: the OS entropy source
    for (size_t i = 0; i < n; ++i) out[i] = (uint8_t)(rd() & 0xFF);
}

// ---------------------------------------------------------------- TweetNaCl field arithmetic (GF(2^255-19))
namespace nacl {
typedef int64_t gf[16];
static const uint8_t k9[32] = { 9 };
static const gf gf0 = {0}, gf1 = {1}, D = {0x78a3,0x1359,0x4dca,0x75eb,0xd8ab,0x4141,0x0a4d,0x0070,0xe898,0x7779,0x4079,0x8cc7,0xfe73,0x2b6f,0x6cee,0x5203},
    D2 = {0xf159,0x26b2,0x9b94,0xebd6,0xb156,0x8283,0x149a,0x00e0,0xd130,0xeef3,0x80f2,0x198e,0xfce7,0x56df,0xd9dc,0x2406},
    X = {0xd51a,0x8f25,0x2d60,0xc956,0xa7b2,0x9525,0xc760,0x692c,0xdc5c,0xfdd6,0xe231,0xc0a4,0x53fe,0xcd6e,0x36d3,0x2169},
    Y = {0x6658,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666},
    I = {0xa0b0,0x4a0e,0x1b27,0xc4ee,0xe478,0xad2f,0x1806,0x2f43,0xd7a7,0x3dfb,0x0099,0x2b4d,0xdf0b,0x4fc1,0x2480,0x2b83};

inline void set25519(gf r, const gf a) { for (int i = 0; i < 16; ++i) r[i] = a[i]; }
inline void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}
inline void sel25519(gf p, gf q, int b) {
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; ++i) { int64_t t = c & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}
inline void pack25519(uint8_t* o, const gf n) {
    gf m, t; set25519(t, n);
    car25519(t); car25519(t); car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) { m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1); m[i - 1] &= 0xffff; }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) { o[2 * i] = (uint8_t)(t[i] & 0xff); o[2 * i + 1] = (uint8_t)(t[i] >> 8); }
}
inline int neq25519(const gf a, const gf b) {
    uint8_t c[32], d[32]; pack25519(c, a); pack25519(d, b);
    uint8_t r = 0; for (int i = 0; i < 32; ++i) r |= c[i] ^ d[i];
    return r != 0;
}
inline uint8_t par25519(const gf a) { uint8_t d[32]; pack25519(d, a); return d[0] & 1; }
inline void unpack25519(gf o, const uint8_t* n) {
    for (int i = 0; i < 16; ++i) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}
inline void A(gf o, const gf a, const gf b) { for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i]; }
inline void Z(gf o, const gf a, const gf b) { for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i]; }
inline void M(gf o, const gf a, const gf b) {
    int64_t t[31] = {0};
    for (int i = 0; i < 16; ++i) for (int j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    car25519(o); car25519(o);
}
inline void S(gf o, const gf a) { M(o, a, a); }
inline void inv25519(gf o, const gf i) {
    gf c; set25519(c, i);
    for (int a = 253; a >= 0; --a) { S(c, c); if (a != 2 && a != 4) M(c, c, i); }
    set25519(o, c);
}
inline void pow2523(gf o, const gf i) {
    gf c; set25519(c, i);
    for (int a = 250; a >= 0; --a) { S(c, c); if (a != 1) M(c, c, i); }
    set25519(o, c);
}

// ---- X25519
inline void scalarmult(uint8_t* q, const uint8_t* n, const uint8_t* p) {
    uint8_t z[32]; int64_t x[80]; int64_t r; gf a, b, c, d, e, f;
    for (int i = 0; i < 31; ++i) z[i] = n[i];
    z[31] = (n[31] & 127) | 64; z[0] &= 248;
    unpack25519(x, p);
    for (int i = 0; i < 16; ++i) { b[i] = x[i]; d[i] = a[i] = c[i] = 0; }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, (int)r); sel25519(c, d, (int)r);
        A(e, a, c); Z(a, a, c); A(c, b, d); Z(b, b, d);
        S(d, e); S(f, a); M(a, c, a); M(c, b, e);
        A(e, a, c); Z(a, a, c); S(b, a); Z(c, d, f);
        gf c121665 = {0xdb41, 1};
        M(a, c, c121665); A(a, a, d); M(c, c, a); M(a, d, f); M(d, b, x); S(b, e);
        sel25519(a, b, (int)r); sel25519(c, d, (int)r);
    }
    for (int i = 0; i < 16; ++i) { x[i + 16] = a[i]; x[i + 32] = c[i]; x[i + 48] = b[i]; x[i + 64] = d[i]; }
    inv25519(x + 32, x + 32); M(x + 16, x + 16, x + 32);
    pack25519(q, x + 16);
}

// ---- Ed25519 group operations
inline void add(gf p[4], gf q[4]) {
    gf a, b, c, d, t, e, f, g, h;
    Z(a, p[1], p[0]); Z(t, q[1], q[0]); M(a, a, t);
    A(b, p[0], p[1]); A(t, q[0], q[1]); M(b, b, t);
    M(c, p[3], q[3]); M(c, c, D2); M(d, p[2], q[2]); A(d, d, d);
    Z(e, b, a); Z(f, d, c); A(g, d, c); A(h, b, a);
    M(p[0], e, f); M(p[1], h, g); M(p[2], g, f); M(p[3], e, h);
}
inline void cswap(gf p[4], gf q[4], uint8_t b) { for (int i = 0; i < 4; ++i) sel25519(p[i], q[i], b); }
inline void pack(uint8_t* r, gf p[4]) {
    gf tx, ty, zi; inv25519(zi, p[2]); M(tx, p[0], zi); M(ty, p[1], zi);
    pack25519(r, ty); r[31] ^= par25519(tx) << 7;
}
inline void scalarmultEd(gf p[4], gf q[4], const uint8_t* s) {
    set25519(p[0], gf0); set25519(p[1], gf1); set25519(p[2], gf1); set25519(p[3], gf0);
    for (int i = 255; i >= 0; --i) {
        uint8_t b = (s[i / 8] >> (i & 7)) & 1;
        cswap(p, q, b); add(q, p); add(p, p); cswap(p, q, b);
    }
}
inline void scalarbase(gf p[4], const uint8_t* s) {
    gf q[4]; set25519(q[0], X); set25519(q[1], Y); set25519(q[2], gf1); M(q[3], X, Y);
    scalarmultEd(p, q, s);
}
static const uint64_t L[32] = {0xed,0xd3,0xf5,0x5c,0x1a,0x63,0x12,0x58,0xd6,0x9c,0xf7,0xa2,0xde,0xf9,0xde,0x14,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10};
inline void modL(uint8_t* r, int64_t x[64]) {
    int64_t carry;
    for (int i = 63; i >= 32; --i) {
        carry = 0;
        for (int j = i - 32; j < i - 12; ++j) { x[j] += carry - 16 * x[i] * (int64_t)L[j - (i - 32)]; carry = (x[j] + 128) >> 8; x[j] -= carry << 8; }
        x[i - 12] += carry; x[i] = 0;
    }
    carry = 0;
    for (int j = 0; j < 32; ++j) { x[j] += carry - (x[31] >> 4) * (int64_t)L[j]; carry = x[j] >> 8; x[j] &= 255; }
    for (int j = 0; j < 32; ++j) x[j] -= carry * (int64_t)L[j];
    for (int i = 0; i < 32; ++i) { x[i + 1] += x[i] >> 8; r[i] = (uint8_t)(x[i] & 255); }
}
inline void reduce(uint8_t r[64]) {
    int64_t x[64]; for (int i = 0; i < 64; ++i) x[i] = (uint64_t)r[i];
    for (int i = 0; i < 64; ++i) r[i] = 0;
    modL(r, x);
}
inline int unpackneg(gf r[4], const uint8_t p[32]) {
    gf t, chk, num, den, den2, den4, den6;
    set25519(r[2], gf1); unpack25519(r[1], p);
    S(num, r[1]); M(den, num, D); Z(num, num, r[2]); A(den, r[2], den);
    S(den2, den); S(den4, den2); M(den6, den4, den2); M(t, den6, num); M(t, t, den);
    pow2523(t, t); M(t, t, num); M(t, t, den); M(t, t, den); M(r[0], t, den);
    S(chk, r[0]); M(chk, chk, den);
    if (neq25519(chk, num)) M(r[0], r[0], I);
    S(chk, r[0]); M(chk, chk, den);
    if (neq25519(chk, num)) return -1;
    if (par25519(r[0]) == (p[31] >> 7)) Z(r[0], gf0, r[0]);
    M(r[3], r[0], r[1]);
    return 0;
}
} // namespace nacl

// ---------------------------------------------------------------- public API
// X25519: out = scalar * point.  basePoint multiplication: pass the standard base (9).
inline void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) { nacl::scalarmult(out, scalar, point); }
inline void x25519Public(uint8_t pub[32], const uint8_t secret[32]) { nacl::scalarmult(pub, secret, nacl::k9); }

// Ed25519 key pair from a 32-byte seed (the seed itself is the "secret key" we store).
inline void ed25519Public(uint8_t pub[32], const uint8_t seed[32]) {
    uint8_t d[64]; Sha512::hash(seed, 32, d);
    d[0] &= 248; d[31] &= 127; d[31] |= 64;
    nacl::gf p[4]; nacl::scalarbase(p, d); nacl::pack(pub, p);
}
inline void ed25519Sign(uint8_t sig[64], const uint8_t* msg, size_t n, const uint8_t seed[32]) {
    uint8_t d[64], pub[32]; Sha512::hash(seed, 32, d);
    d[0] &= 248; d[31] &= 127; d[31] |= 64;
    { nacl::gf p[4]; nacl::scalarbase(p, d); nacl::pack(pub, p); }
    uint8_t r[64]; { Sha512 s; s.update(d + 32, 32); s.update(msg, n); s.final(r); }
    nacl::reduce(r);
    { nacl::gf p[4]; nacl::scalarbase(p, r); nacl::pack(sig, p); }          // R
    uint8_t h[64]; { Sha512 s; s.update(sig, 32); s.update(pub, 32); s.update(msg, n); s.final(h); }
    nacl::reduce(h);
    int64_t x[64] = {0};
    for (int i = 0; i < 32; ++i) x[i] = (uint64_t)r[i];
    for (int i = 0; i < 32; ++i) for (int j = 0; j < 32; ++j) x[i + j] += (int64_t)h[i] * (uint64_t)d[j];
    nacl::modL(sig + 32, x);
}
inline bool ed25519Verify(const uint8_t sig[64], const uint8_t* msg, size_t n, const uint8_t pub[32]) {
    nacl::gf p[4], q[4];
    if (nacl::unpackneg(q, pub)) return false;
    uint8_t h[64]; { Sha512 s; s.update(sig, 32); s.update(pub, 32); s.update(msg, n); s.final(h); }
    nacl::reduce(h);
    nacl::scalarmultEd(p, q, h);
    nacl::gf q2[4]; nacl::scalarbase(q2, sig + 32);
    nacl::add(p, q2);
    uint8_t t[32]; nacl::pack(t, p);
    uint8_t diff = 0; for (int i = 0; i < 32; ++i) diff |= t[i] ^ sig[i];
    return diff == 0;
}

// ---------------------------------------------------------------- AES-128 (encrypt only) + CTR mode
class Aes128 {
public:
    void setKey(const uint8_t key[16]) {
        std::memcpy(rk_, key, 16);
        uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4) {
            uint8_t t[4] = { rk_[i - 4], rk_[i - 3], rk_[i - 2], rk_[i - 1] };
            if (i % 16 == 0) {
                uint8_t k = t[0]; t[0] = sbox(t[1]) ^ rcon; t[1] = sbox(t[2]); t[2] = sbox(t[3]); t[3] = sbox(k);
                rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1b : 0));
            }
            for (int j = 0; j < 4; ++j) rk_[i + j] = rk_[i - 16 + j] ^ t[j];
        }
    }
    void encryptBlock(const uint8_t in[16], uint8_t out[16]) const {
        uint8_t s[16]; for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk_[i];
        for (int round = 1; round <= 10; ++round) {
            uint8_t t[16];
            for (int i = 0; i < 16; ++i) t[i] = sbox(s[i]);
            // ShiftRows
            uint8_t u[16] = { t[0],t[5],t[10],t[15], t[4],t[9],t[14],t[3], t[8],t[13],t[2],t[7], t[12],t[1],t[6],t[11] };
            if (round < 10) {                                                   // MixColumns
                for (int c = 0; c < 4; ++c) {
                    uint8_t a0 = u[c * 4], a1 = u[c * 4 + 1], a2 = u[c * 4 + 2], a3 = u[c * 4 + 3];
                    s[c * 4]     = xt(a0) ^ (xt(a1) ^ a1) ^ a2 ^ a3;
                    s[c * 4 + 1] = a0 ^ xt(a1) ^ (xt(a2) ^ a2) ^ a3;
                    s[c * 4 + 2] = a0 ^ a1 ^ xt(a2) ^ (xt(a3) ^ a3);
                    s[c * 4 + 3] = (xt(a0) ^ a0) ^ a1 ^ a2 ^ xt(a3);
                }
            } else std::memcpy(s, u, 16);
            for (int i = 0; i < 16; ++i) s[i] ^= rk_[round * 16 + i];
        }
        std::memcpy(out, s, 16);
    }
private:
    static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
    static uint8_t sbox(uint8_t x) {
        // computed S-box: multiplicative inverse in GF(2^8) followed by the affine transform
        static uint8_t table[256]; static bool ready = false;
        if (!ready) {
            uint8_t p = 1, q = 1;
            do {
                p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0));
                q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4); if (q & 0x80) q ^= 0x09;
                uint8_t v = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ ((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4)));
                table[p] = v ^ 0x63;
            } while (p != 1);
            table[0] = 0x63; ready = true;
        }
        return table[x];
    }
    uint8_t rk_[176];
};

// AES-128-CTR with a 128-bit big-endian counter; the keystream position persists across calls (like OpenSSL's EVP).
class AesCtr {
public:
    void init(const uint8_t key[16], const uint8_t iv[16]) { aes_.setKey(key); std::memcpy(ctr_, iv, 16); used_ = 16; }
    void crypt(uint8_t* data, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (used_ == 16) {
                aes_.encryptBlock(ctr_, ks_); used_ = 0;
                for (int j = 15; j >= 0; --j) if (++ctr_[j] != 0) break;
            }
            data[i] ^= ks_[used_++];
        }
    }
private:
    Aes128 aes_; uint8_t ctr_[16] = {0}, ks_[16] = {0}; int used_ = 16;
};

} // namespace mcrypto
