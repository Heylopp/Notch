#pragma once
// AacEld.h -- a small AAC-ELD (Enhanced Low Delay) decoder for the sound that comes with iPhone screen mirroring.
//
// iOS sends the sound of a mirrored screen as AAC-ELD, 44.1 kHz, 480 samples per packet, no SBR, no error-resilience
// tools (AudioSpecificConfig f8 e8 50 00 for stereo). Windows has no ELD decoder, so this implements the part of ISO/IEC 14496-3
// that those streams use: the ER syntax with the 480-sample low-delay filterbank, spectral Huffman codebooks 1-11,
// scalefactors, M/S and intensity stereo, PNS and TNS. Not supported (and rejected): SBR, 512-sample frames, error
// resilience (HCR/VCB11/RVLC), more than two channels.
//
// Standalone: C++17, no Windows headers, no external libraries. The Huffman/window constants are in AacEldTables.h.
#include "AacEldTables.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

class AacEldDecoder {
public:
    static constexpr int kFrame = 480;              // samples per channel per packet

    // sampleRate: 32000/44100/48000 (what iOS uses is 44100). channels: 1 or 2.
    bool init(int sampleRate, int channels) {
        ok_ = false;
        int idx = sampleRate == 48000 ? 3 : sampleRate == 44100 ? 4 : sampleRate == 32000 ? 5 : sampleRate == 24000 ? 6 : sampleRate == 22050 ? 7 : -1;
        if (idx < 0 || channels < 1 || channels > 2) return false;
        static const uint8_t numSwb[] = { 35, 35, 37, 30, 30 }, tnsMax[] = { 31, 32, 37, 30, 30 };
        numSwb_ = numSwb[idx - 3]; tnsMaxBands_ = tnsMax[idx - 3];
        swb_ = idx <= 4 ? aaceld_tab::kswb_offset_480_48 : idx == 5 ? aaceld_tab::kswb_offset_480_32 : aaceld_tab::kswb_offset_480_24;
        channels_ = channels; sampleRate_ = sampleRate;
        buildTables();
        reset();
        return ok_ = true;
    }
    void reset() {
        for (auto& c : ch_) { std::memset(c.saved, 0, sizeof c.saved); }
        rnd_ = 0x1F2E3D4Cu;
    }
    int channels() const { return channels_; }

    // Decode one packet (one frame of 480 samples per channel) into interleaved 16-bit PCM (480*channels values).
    // Returns 480 on success, <= 0 on a bitstream error (pcm is then untouched).
    int decode(const uint8_t* data, size_t size, int16_t* pcm) {
        if (!ok_ || !data || size == 0) return -1;
        Bits br{ data, size * 8, 0 };
        if (channels_ == 1) {
            if (!parseIcs(br, ch_[0], false, nullptr)) return -2;
        } else {
            Chan& a = ch_[0]; Chan& b = ch_[1];
            int maxSfb = (int)br.get(6);
            if (maxSfb > numSwb_) return -3;
            a.maxSfb = b.maxSfb = maxSfb;
            int msPresent = (int)br.get(2);
            if (msPresent == 3) return -4;
            std::memset(msMask_, 0, sizeof msMask_);
            if (msPresent == 1) for (int i = 0; i < maxSfb; i++) msMask_[i] = (uint8_t)br.get(1);
            else if (msPresent == 2) for (int i = 0; i < maxSfb; i++) msMask_[i] = 1;
            if (!parseIcs(br, a, true, nullptr)) return -5;
            if (!parseIcs(br, b, true, nullptr)) return -6;
            if (br.err) return -7;
            if (msPresent) applyMs(a, b, maxSfb);
            applyIntensity(a, b, maxSfb, msPresent != 0);
        }
        if (br.err) return -8;
        for (int c = 0; c < channels_; c++) {
            if (ch_[c].tnsPresent) applyTns(ch_[c]);
            synth(ch_[c], out_);
            for (int i = 0; i < kFrame; i++) {
                float v = out_[i];
                int s = (int)std::lrintf(v < -32768.f ? -32768.f : v > 32767.f ? 32767.f : v);
                pcm[i * channels_ + c] = (int16_t)s;
            }
        }
        return kFrame;
    }

private:
    struct Bits {
        const uint8_t* d; size_t nbits; size_t pos; bool err = false;
        uint32_t get(int n) {                       // n <= 25
            if (n == 0) return 0;
            if (pos + n > nbits) { err = true; pos = nbits; return 0; }
            uint32_t v = 0;
            for (int i = 0; i < n; i++, pos++) v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1);
            return v;
        }
        uint32_t get1() { return get(1); }
    };
    struct Node { int16_t kid[2]; int16_t sym; };
    struct Trie { std::vector<Node> n; };

    enum { ZERO_BT = 0, NOISE_BT = 13, INTENSITY_BT2 = 14, INTENSITY_BT = 15 };
    struct Tns { int nFilt = 0; int length[3]{}, order[3]{}, dir[3]{}; float k[3][12]{}; };
    struct Chan {
        float coef[kFrame];
        float saved[3 * kFrame];
        uint8_t bandType[64]; int sfo[64]; float sf[64];
        int maxSfb = 0; bool tnsPresent = false; Tns tns;
    };

    bool ok_ = false; int channels_ = 2, sampleRate_ = 44100, numSwb_ = 35, tnsMaxBands_ = 32;
    const uint16_t* swb_ = nullptr;
    Chan ch_[2]; uint8_t msMask_[64]; uint32_t rnd_ = 0; float out_[kFrame];
    std::vector<float> cosTab_;                    // [k][j]
    float win_[1800];

    // ---- Huffman: static tries (built once) ----
    static Trie& sfTrie() { static Trie t = makeTrie(aaceld_tab::kSfCode, aaceld_tab::kSfBits, 121); return t; }
    template <class C, class B> static Trie makeTrie(const C* codes, const B* bits, int n) {
        Trie t; t.n.push_back({ { -1, -1 }, -1 });
        for (int s = 0; s < n; s++) {
            int cur = 0;
            for (int b = (int)bits[s] - 1; b >= 0; b--) {
                int bit = (int)((codes[s] >> b) & 1);
                if (t.n[cur].kid[bit] < 0) { t.n.push_back({ { -1, -1 }, -1 }); t.n[cur].kid[bit] = (int16_t)(t.n.size() - 1); }
                cur = t.n[cur].kid[bit];
            }
            t.n[cur].sym = (int16_t)s;
        }
        return t;
    }
    static Trie& specTrie(int cb) {                // cb 1..11
        using namespace aaceld_tab;
        static Trie t[11] = {
            makeTrie(kCodes1, kBits1, 81), makeTrie(kCodes2, kBits2, 81), makeTrie(kCodes3, kBits3, 81), makeTrie(kCodes4, kBits4, 81),
            makeTrie(kCodes5, kBits5, 81), makeTrie(kCodes6, kBits6, 81), makeTrie(kCodes7, kBits7, 64), makeTrie(kCodes8, kBits8, 64),
            makeTrie(kCodes9, kBits9, 169), makeTrie(kCodes10, kBits10, 169), makeTrie(kCodes11, kBits11, 289) };
        return t[cb - 1];
    }
    static int readSym(Bits& br, const Trie& t) {
        int cur = 0;
        for (int i = 0; i < 24; i++) {
            if (t.n[cur].sym >= 0) return t.n[cur].sym;
            int nx = t.n[cur].kid[br.get1()];
            if (nx < 0 || br.err) { br.err = true; return 0; }
            cur = nx;
        }
        if (t.n[cur].sym >= 0) return t.n[cur].sym;
        br.err = true; return 0;
    }

    void buildTables() {
        const int N = kFrame;
        cosTab_.resize((size_t)N * N);
        const double pi = 3.14159265358979323846;
        for (int k = 0; k < N; k++)
            for (int j = 0; j < N; j++)
                cosTab_[(size_t)k * N + j] = (float)std::cos(pi / N * (k + 0.5 + N) * (j + 0.5));    // middle half of the 2N-point IMDCT
        std::memcpy(win_, aaceld_tab::kEldWin480, sizeof win_);
        (void)sfTrie(); for (int i = 1; i <= 11; i++) (void)specTrie(i);
    }

    static float pow43(uint32_t n) {
        static float tab[1024]; static bool init = false;
        if (!init) { for (int i = 0; i < 1024; i++) tab[i] = (float)std::pow((double)i, 4.0 / 3.0); init = true; }
        return n < 1024 ? tab[n] : (float)std::pow((double)n, 4.0 / 3.0);
    }

    // ---- one individual_channel_stream (ELD syntax) ----
    bool parseIcs(Bits& br, Chan& c, bool commonWindow, void*) {
        const int globalGain = (int)br.get(8);
        if (!commonWindow) {
            c.maxSfb = (int)br.get(6);
            if (c.maxSfb > numSwb_) return false;
        }
        const int maxSfb = c.maxSfb;
        std::memset(c.bandType, 0, sizeof c.bandType);
        // section data
        for (int k = 0; k < maxSfb;) {
            int cb = (int)br.get(4);
            if (cb == 12) return false;
            int end = k, incr;
            do { incr = (int)br.get(5); end += incr; if (end > maxSfb || br.err) return false; } while (incr == 31);
            for (; k < end; k++) c.bandType[k] = (uint8_t)cb;
        }
        // scalefactors
        int off[3] = { globalGain, globalGain - 90, 0 };
        bool noiseFirst = true;
        const Trie& sft = sfTrie();
        for (int b = 0; b < maxSfb; b++) {
            switch (c.bandType[b]) {
            case ZERO_BT: c.sfo[b] = 0; break;
            case INTENSITY_BT: case INTENSITY_BT2: {
                off[2] += readSym(br, sft) - 60; int v = off[2] < -155 ? -155 : off[2] > 100 ? 100 : off[2]; c.sfo[b] = v - 100; break; }
            case NOISE_BT: {
                if (noiseFirst) { noiseFirst = false; off[1] += (int)br.get(9) - 256; }
                else off[1] += readSym(br, sft) - 60;
                c.sfo[b] = off[1] < -100 ? -100 : off[1] > 155 ? 155 : off[1]; break; }
            default: {
                off[0] += readSym(br, sft) - 60;
                if (off[0] < 0 || off[0] > 255) return false;
                c.sfo[b] = off[0] - 100; break; }
            }
            if (br.err) return false;
            // intensity bands carry a stereo position (scale 2^(-pos/4)); every other band a gain 2^(sf/4)
            c.sf[b] = (c.bandType[b] == INTENSITY_BT || c.bandType[b] == INTENSITY_BT2) ? std::exp2f(-0.25f * (c.sfo[b] + 100)) : std::exp2f(c.sfo[b] * 0.25f);
        }
        // tns_data_present (no pulse / gain control in ELD), then the TNS data
        c.tnsPresent = br.get1() != 0; c.tns = Tns();
        if (c.tnsPresent && !parseTns(br, c)) return false;
        return parseSpectrum(br, c);
    }

    bool parseTns(Bits& br, Chan& c) {
        static const float m03[8] = { 0.f, -0.43388373f, -0.78183150f, -0.97492790f, 0.98480773f, 0.86602539f, 0.64278758f, 0.34202015f };
        static const float m04[16] = { 0.f, -0.20791170f, -0.40673664f, -0.58778524f, -0.74314481f, -0.86602539f, -0.95105654f, -0.99452192f,
                                       0.99573416f, 0.96182561f, 0.89516330f, 0.79801720f, 0.67369562f, 0.52643216f, 0.36124167f, 0.18374951f };
        static const float m13[4] = { 0.f, -0.43388373f, 0.64278758f, 0.34202015f };
        static const float m14[8] = { 0.f, -0.20791170f, -0.40673664f, -0.58778524f, 0.67369562f, 0.52643216f, 0.36124167f, 0.18374951f };
        Tns& t = c.tns;
        t.nFilt = (int)br.get(2);
        if (!t.nFilt) return true;
        int coefRes = (int)br.get1();
        for (int f = 0; f < t.nFilt; f++) {
            t.length[f] = (int)br.get(6);
            t.order[f] = (int)br.get(5);
            if (t.order[f] > 12) return false;
            if (t.order[f]) {
                t.dir[f] = (int)br.get1();
                int compress = (int)br.get1();
                int len = coefRes + 3 - compress;
                const float* map = compress ? (coefRes ? m14 : m13) : (coefRes ? m04 : m03);
                for (int i = 0; i < t.order[f]; i++) t.k[f][i] = -map[br.get(len)];   // the maps hold the negated reflection coefficients
            }
        }
        return !br.err;
    }

    bool parseSpectrum(Bits& br, Chan& c) {
        float* x = c.coef;
        std::memset(x, 0, sizeof c.coef);
        for (int b = 0; b < c.maxSfb; b++) {
            const int cb = c.bandType[b];
            float* cf = x + swb_[b]; const int len = swb_[b + 1] - swb_[b];
            if (cb == ZERO_BT || cb >= INTENSITY_BT2) continue;
            if (cb == NOISE_BT) {
                double e = 0;
                for (int k = 0; k < len; k++) { rnd_ = rnd_ * 1664525u + 1013904223u; cf[k] = (float)(int32_t)rnd_; e += (double)cf[k] * cf[k]; }
                float s = e > 0 ? (float)(c.sf[b] / std::sqrt(e)) : 0.f;
                for (int k = 0; k < len; k++) cf[k] *= s;
                continue;
            }
            const Trie& tr = specTrie(cb);
            const float g = c.sf[b];
            const bool quad = cb <= 4, isSigned = cb == 1 || cb == 2 || cb == 5 || cb == 6;
            const int dim = quad ? 4 : 2;
            const int base = cb <= 4 ? 3 : cb <= 6 ? 9 : cb <= 8 ? 8 : cb <= 10 ? 13 : 17;
            for (int k = 0; k < len; k += dim) {
                int sym = readSym(br, tr); if (br.err) return false;
                int v[4]; int t = sym;
                for (int j = dim - 1; j >= 0; j--) { v[j] = t % base; t /= base; }
                if (isSigned) { for (int j = 0; j < dim; j++) v[j] -= (base - 1) / 2; }
                else {
                    for (int j = 0; j < dim; j++) if (v[j] && br.get1()) v[j] = -v[j];
                    if (cb == 11) for (int j = 0; j < 2; j++) if (v[j] == 16 || v[j] == -16) {
                        int n = 0; while (br.get1()) { if (++n > 8 || br.err) return false; }
                        int esc = (1 << (n + 4)) + (int)br.get(n + 4);
                        v[j] = v[j] < 0 ? -esc : esc;
                    }
                }
                for (int j = 0; j < dim; j++) {
                    int q = v[j]; float m = pow43((uint32_t)(q < 0 ? -q : q)) * g;
                    cf[k + j] = q < 0 ? -m : m;
                }
            }
            if (br.err) return false;
        }
        return !br.err;
    }

    void applyMs(Chan& a, Chan& b, int maxSfb) {
        for (int s = 0; s < maxSfb; s++)
            if (msMask_[s] && a.bandType[s] < NOISE_BT && b.bandType[s] < NOISE_BT)
                for (int k = swb_[s]; k < swb_[s + 1]; k++) { float m = a.coef[k], d = b.coef[k]; a.coef[k] = m + d; b.coef[k] = m - d; }
    }
    void applyIntensity(Chan& a, Chan& b, int maxSfb, bool ms) {
        for (int s = 0; s < maxSfb; s++) {
            int t = b.bandType[s];
            if (t != INTENSITY_BT && t != INTENSITY_BT2) continue;
            float sign = t == INTENSITY_BT ? 1.f : -1.f;
            if (ms && msMask_[s]) sign = -sign;
            float sc = sign * b.sf[s];
            for (int k = swb_[s]; k < swb_[s + 1]; k++) b.coef[k] = a.coef[k] * sc;
        }
    }

    // TNS: all-pole filter over the bands covered by each filter (ISO 14496-3 4.6.9)
    void applyTns(Chan& c) {
        const int mmm = std::min(tnsMaxBands_, c.maxSfb);
        if (!mmm) return;
        int bottom = numSwb_;
        for (int f = 0; f < c.tns.nFilt; f++) {
            int top = bottom; bottom = std::max(0, top - c.tns.length[f]);
            int order = c.tns.order[f]; if (!order) continue;
            float a[13] = { 1.f }, tmp[13];
            for (int m = 1; m <= order; m++) {                         // step-up from reflection coefficients
                float km = c.tns.k[f][m - 1];
                for (int i = 1; i < m; i++) tmp[i] = a[i] + km * a[m - i];
                for (int i = 1; i < m; i++) a[i] = tmp[i];
                a[m] = km;
            }
            int start = swb_[std::min(bottom, mmm)], end = swb_[std::min(top, mmm)];
            int size = end - start; if (size <= 0) continue;
            int inc = 1; if (c.tns.dir[f]) { inc = -1; start = end - 1; }
            for (int m = 0; m < size; m++, start += inc)
                for (int i = 1; i <= std::min(m, order); i++) c.coef[start] -= c.coef[start - i * inc] * a[i];
        }
    }

    // ---- ELD low-delay filterbank (mirrors the structure of the reference decoders) ----
    void synth(Chan& c, float* out) {
        const int n = kFrame, n2 = n >> 1, n4 = n >> 2;
        float in[kFrame], buf[kFrame];
        std::memcpy(in, c.coef, sizeof in);
        for (int i = 0; i < n2; i += 2) {
            float t;
            t = in[i];     in[i]     = -in[n - 1 - i]; in[n - 1 - i] = t;
            t = -in[i + 1]; in[i + 1] =  in[n - 2 - i]; in[n - 2 - i] = t;
        }
        const float scale = kScale;
        for (int k = 0; k < n; k++) {
            const float* row = &cosTab_[(size_t)k * n];
            float s = 0; for (int j = 0; j < n; j++) s += in[j] * row[j];
            s *= scale; buf[k] = std::isfinite(s) ? s : 0.f;           // a corrupt packet must not poison the overlap buffer
        }
        for (int i = 0; i < n; i += 2) buf[i] = -buf[i];
        float* saved = c.saved; const float* w = win_;
        for (int i = n4; i < n2; i++)
            out[i - n4] = buf[n2 - 1 - i] * w[i - n4] + saved[i + n2] * w[i + n - n4] - saved[n + n2 - 1 - i] * w[i + 2 * n - n4] - saved[2 * n + n2 + i] * w[i + 3 * n - n4];
        for (int i = 0; i < n2; i++)
            out[n4 + i] = buf[i] * w[i + n2 - n4] - saved[n - 1 - i] * w[i + n2 + n - n4] - saved[n + i] * w[i + n2 + 2 * n - n4] + saved[2 * n + n - 1 - i] * w[i + n2 + 3 * n - n4];
        for (int i = 0; i < n4; i++)
            out[n2 + n4 + i] = buf[i + n2] * w[i + n - n4] - saved[n2 - 1 - i] * w[i + 2 * n - n4] - saved[n + n2 + i] * w[i + 3 * n - n4];
        std::memmove(saved + n, saved, 2 * n * sizeof(float));
        std::memcpy(saved, buf, n * sizeof(float));
    }
    static constexpr float kScale = 1.0f / 480.0f;
};
