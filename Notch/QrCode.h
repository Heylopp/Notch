#pragma once
// QrCode.h -- a tiny QR encoder (byte mode, error-correction level M, versions 1-6 = up to 106 bytes). Header-only, no Windows
// dependency. Used by Settings > Handoff to show a code the iPhone camera can scan.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace qr {

struct Code {
    int n = 0;                         // modules per side (0 = nothing / too long)
    std::vector<uint8_t> m;            // n*n, 1 = dark
    bool at(int x, int y) const { return x >= 0 && y >= 0 && x < n && y < n && m[(size_t)y * n + x] != 0; }
    bool empty() const { return n == 0; }
};

namespace detail {

// level M: data codewords per block, ec codewords per block, block count (versions 1..6)
struct Spec { int dataCw, ecCw, blocks; };
constexpr Spec SPEC[6] = { {16, 10, 1}, {28, 16, 1}, {44, 26, 1}, {32, 18, 2}, {43, 24, 2}, {27, 16, 4} };
constexpr int ALIGN[6] = { 0, 18, 22, 26, 30, 34 };     // centre of the single alignment pattern (versions 2..6)

// GF(256) with the QR polynomial 0x11D
struct Gf {
    uint8_t exp[512]; int log[256];
    Gf() { int x = 1; for (int i = 0; i < 255; ++i) { exp[i] = (uint8_t)x; log[x] = i; x <<= 1; if (x & 0x100) x ^= 0x11D; }
           for (int i = 255; i < 512; ++i) exp[i] = exp[i - 255]; log[0] = 0; }
    uint8_t mul(uint8_t a, uint8_t b) const { return (a && b) ? exp[log[a] + log[b]] : 0; }
};
inline const Gf& gf() { static const Gf g; return g; }

inline std::vector<uint8_t> rsEncode(const std::vector<uint8_t>& data, int ecLen) {
    const Gf& g = gf();
    std::vector<uint8_t> gen(1, 1);                                   // generator polynomial, highest power first
    for (int i = 0; i < ecLen; ++i) {
        std::vector<uint8_t> next(gen.size() + 1, 0);
        for (size_t j = 0; j < gen.size(); ++j) { next[j] ^= gen[j]; next[j + 1] ^= g.mul(gen[j], g.exp[i]); }
        gen = next;
    }
    std::vector<uint8_t> rem(ecLen, 0);
    for (uint8_t d : data) {
        const uint8_t f = d ^ rem[0];
        rem.erase(rem.begin()); rem.push_back(0);
        for (int i = 0; i < ecLen; ++i) rem[i] ^= g.mul(gen[i + 1], f);
    }
    return rem;
}

inline bool maskBit(int mask, int x, int y) {      // x = column, y = row
    switch (mask) {
        case 0: return (x + y) % 2 == 0;
        case 1: return y % 2 == 0;
        case 2: return x % 3 == 0;
        case 3: return (x + y) % 3 == 0;
        case 4: return (y / 2 + x / 3) % 2 == 0;
        case 5: return (x * y) % 2 + (x * y) % 3 == 0;
        case 6: return ((x * y) % 2 + (x * y) % 3) % 2 == 0;
        default: return ((x + y) % 2 + (x * y) % 3) % 2 == 0;
    }
}

struct Grid {
    int n; std::vector<uint8_t> v, fn;              // value, is-function-module
    explicit Grid(int size) : n(size), v((size_t)size * size, 0), fn((size_t)size * size, 0) {}
    void set(int x, int y, bool dark, bool func = true) { if (x < 0 || y < 0 || x >= n || y >= n) return; v[(size_t)y * n + x] = dark; if (func) fn[(size_t)y * n + x] = 1; }
};

inline int penalty(const Grid& g) {
    const int n = g.n; int p = 0;
    auto at = [&](int x, int y) { return g.v[(size_t)y * n + x] != 0; };
    for (int pass = 0; pass < 2; ++pass) {                                   // rule 1 (runs of 5+) and rule 3 (finder-like 1:1:3:1:1)
        for (int a = 0; a < n; ++a) {
            int run = 1; std::vector<int> bits; bits.reserve(n);
            for (int b = 0; b < n; ++b) bits.push_back(pass == 0 ? at(b, a) : at(a, b));
            for (int b = 1; b < n; ++b) { if (bits[b] == bits[b - 1]) { ++run; } else { if (run >= 5) p += 3 + (run - 5); run = 1; } }
            if (run >= 5) p += 3 + (run - 5);
            static const int P1[11] = { 1,0,1,1,1,0,1,0,0,0,0 }, P2[11] = { 0,0,0,0,1,0,1,1,1,0,1 };
            for (int b = 0; b + 11 <= n; ++b) {
                bool m1 = true, m2 = true;
                for (int k = 0; k < 11; ++k) { if (bits[b + k] != P1[k]) m1 = false; if (bits[b + k] != P2[k]) m2 = false; }
                if (m1) p += 40; if (m2) p += 40;
            }
        }
    }
    for (int y = 0; y + 1 < n; ++y) for (int x = 0; x + 1 < n; ++x) { const bool c = at(x, y); if (c == at(x + 1, y) && c == at(x, y + 1) && c == at(x + 1, y + 1)) p += 3; }   // rule 2
    int dark = 0; for (uint8_t b : g.v) dark += b;
    const int pct = dark * 100 / (n * n); const int dev = pct > 50 ? pct - 50 : 50 - pct; p += (dev / 5) * 10;   // rule 4
    return p;
}

}  // namespace detail

inline Code encode(const std::string& text) {
    using namespace detail;
    Code out;
    int ver = 0;
    for (int v = 1; v <= 6; ++v) {
        const int cap = SPEC[v - 1].dataCw * SPEC[v - 1].blocks;
        if ((int)text.size() + (v < 10 ? 2 : 3) <= cap) { ver = v; break; }      // 4 mode bits + 8 length bits + data + terminator
    }
    if (ver == 0) return out;
    const Spec sp = SPEC[ver - 1];
    const int totalData = sp.dataCw * sp.blocks;

    // bit stream: mode 0100, 8-bit length, bytes, terminator, pad
    std::vector<uint8_t> bits;
    auto put = [&](unsigned val, int len) { for (int i = len - 1; i >= 0; --i) bits.push_back((val >> i) & 1); };
    put(4, 4); put((unsigned)text.size(), 8);
    for (unsigned char c : text) put(c, 8);
    const size_t capBits = (size_t)totalData * 8;
    for (int i = 0; i < 4 && bits.size() < capBits; ++i) bits.push_back(0);
    while (bits.size() % 8) bits.push_back(0);
    std::vector<uint8_t> cw;
    for (size_t i = 0; i < bits.size(); i += 8) { uint8_t b = 0; for (int k = 0; k < 8; ++k) b = (uint8_t)((b << 1) | bits[i + k]); cw.push_back(b); }
    for (bool alt = false; (int)cw.size() < totalData; alt = !alt) cw.push_back(alt ? 0x11 : 0xEC);

    // blocks + error correction, interleaved
    std::vector<std::vector<uint8_t>> dBlocks, eBlocks;
    for (int b = 0; b < sp.blocks; ++b) {
        std::vector<uint8_t> d(cw.begin() + (size_t)b * sp.dataCw, cw.begin() + (size_t)(b + 1) * sp.dataCw);
        eBlocks.push_back(rsEncode(d, sp.ecCw)); dBlocks.push_back(std::move(d));
    }
    std::vector<uint8_t> all;
    for (int i = 0; i < sp.dataCw; ++i) for (int b = 0; b < sp.blocks; ++b) all.push_back(dBlocks[b][i]);
    for (int i = 0; i < sp.ecCw; ++i)   for (int b = 0; b < sp.blocks; ++b) all.push_back(eBlocks[b][i]);

    // function patterns
    const int n = 17 + 4 * ver;
    Grid base(n);
    auto finder = [&](int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) for (int dx = -4; dx <= 4; ++dx) {
            const int d = std::max(std::abs(dx), std::abs(dy));
            base.set(cx + dx, cy + dy, d != 4 && d != 2);                    // 7x7 finder (+ its white separator)
        }
    };
    finder(3, 3); finder(n - 4, 3); finder(3, n - 4);
    for (int i = 8; i < n - 8; ++i) { base.set(i, 6, i % 2 == 0); base.set(6, i, i % 2 == 0); }   // timing
    if (ver >= 2) {
        const int c = ALIGN[ver - 1];
        for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) base.set(c + dx, c + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
    }
    base.set(8, n - 8, true);                                                // the always-dark module
    for (int i = 0; i < 9; ++i) { if (i != 6) { base.set(8, i, false); base.set(i, 8, false); } }   // reserve format areas (rewritten below)
    for (int i = 0; i < 8; ++i) { base.set(n - 1 - i, 8, false); base.set(8, n - 1 - i, false); }
    base.set(8, n - 8, true);

    // place the data in the zig-zag
    {
        size_t bi = 0; const size_t totalBits = all.size() * 8;
        int dir = -1;
        for (int right = n - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int step = 0; step < n; ++step) {
                const int y = dir < 0 ? n - 1 - step : step;
                for (int c = 0; c < 2; ++c) {
                    const int x = right - c;
                    if (base.fn[(size_t)y * n + x]) continue;
                    const bool bit = bi < totalBits ? ((all[bi >> 3] >> (7 - (bi & 7))) & 1) != 0 : false;
                    ++bi; base.set(x, y, bit, false);
                }
            }
            dir = -dir;
        }
    }

    // pick the best mask
    int best = -1, bestPen = 1 << 30; Grid bestGrid(n);
    for (int mask = 0; mask < 8; ++mask) {
        Grid g = base;
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
            if (!g.fn[(size_t)y * n + x] && maskBit(mask, x, y)) g.v[(size_t)y * n + x] ^= 1;
        // format info: EC level M = 00, mask 3 bits, BCH(15,5), xor 0x5412
        unsigned data = (0u << 3) | (unsigned)mask, rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const unsigned fmt = ((data << 10) | rem) ^ 0x5412;
        auto fb = [&](int i) { return ((fmt >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) g.set(8, i, fb(i));
        g.set(8, 7, fb(6)); g.set(8, 8, fb(7)); g.set(7, 8, fb(8));
        for (int i = 9; i < 15; ++i) g.set(14 - i, 8, fb(i));
        for (int i = 0; i < 8; ++i) g.set(n - 1 - i, 8, fb(i));
        for (int i = 8; i < 15; ++i) g.set(8, n - 15 + i, fb(i));
        g.set(8, n - 8, true);
        const int p = penalty(g);
        if (p < bestPen) { bestPen = p; best = mask; bestGrid = g; }
    }
    (void)best;
    out.n = n; out.m = bestGrid.v;
    return out;
}

}  // namespace qr
