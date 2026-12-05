#pragma once
// Alac.h -- a small Apple Lossless (ALAC) decoder for the AirPlay receiver. Header-only, no dependencies.
//
// AirPlay 1 (RAOP) sends 44.1 kHz / 16-bit / stereo ALAC, one frame (normally 352 samples) per RTP packet.
// The parameters come from the ANNOUNCE message's `a=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100`.
//
// Supports what RAOP uses: 16-bit samples, 1 or 2 channels, compressed and "escape" (raw) frames, partial
// frames (explicit sample count), adaptive-Golomb residuals with zero-run mode, the order-N adaptive LPC
// predictor and the mid/side-style stereo matrixing. Frames using 'extra' low bytes (> 16-bit material) or the
// rarely used second predictor mode are rejected (decode() returns -1) rather than decoded wrongly.
// Verified bit-exactly against ffmpeg's ALAC encoder/decoder in tests/ (see test_alac.sh).

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>

class AlacDecoder {
public:
    struct Config {
        int frameLength = 352;     // samples per frame (fmtp[1])
        int bitDepth = 16;         // fmtp[3]
        int pb = 40;               // fmtp[4]  rice history multiplier
        int mb = 10;               // fmtp[5]  rice initial history
        int kb = 14;               // fmtp[6]  rice k limit
        int channels = 2;          // fmtp[7]
    };

    bool init(const Config& c) {
        cfg_ = c;
        if (c.bitDepth != 16 || c.channels < 1 || c.channels > 2 || c.frameLength < 1 || c.frameLength > 16384) return false;
        for (auto& b : pred_) b.assign((size_t)cfg_.frameLength + 8, 0);
        for (auto& b : out_) b.assign((size_t)cfg_.frameLength + 8, 0);
        ok_ = true;
        return true;
    }

    // Decodes one frame into interleaved int16 PCM. Returns the number of sample frames written (per channel), or -1.
    int decode(const uint8_t* data, size_t len, int16_t* pcm, int maxFrames) {
        if (!ok_ || !data || len < 2) return -1;
        Bits br{ data, len * 8, 0 };
        int channelsDone = 0;
        int frames = 0;
        while (true) {
            if (br.left() < 3) return -1;
            const unsigned tag = br.get(3);
            if (tag == 7) break;                               // ID_END
            if (tag != 0 && tag != 1 && tag != 3) return -1;   // only SCE / CPE / LFE carry audio we handle
            const int ch = (tag == 1) ? 2 : 1;
            if (channelsDone + ch > cfg_.channels) return -1;
            const int n = decodeElement(br, ch, channelsDone);
            if (n < 0) return -1;
            frames = n;
            channelsDone += ch;
            if (channelsDone >= cfg_.channels) break;
        }
        if (channelsDone != cfg_.channels || frames <= 0 || frames > maxFrames) return -1;
        for (int i = 0; i < frames; ++i)
            for (int c = 0; c < cfg_.channels; ++c)
                pcm[i * cfg_.channels + c] = (int16_t)std::clamp(out_[c][(size_t)i], -32768, 32767);
        return frames;
    }

private:
    struct Bits {
        const uint8_t* d; size_t nbits, pos;
        size_t left() const { return nbits - pos; }
        unsigned bit() { const unsigned b = (d[pos >> 3] >> (7 - (pos & 7))) & 1u; ++pos; return b; }
        unsigned get(int n) {                                  // n <= 32, caller checks left()
            uint32_t v = 0;
            for (int i = 0; i < n; ++i) v = (v << 1) | bit();
            return v;
        }
        int sget(int n) { const uint32_t v = get(n); return (int)(v << (32 - n)) >> (32 - n); }
        unsigned peek(int n) { const size_t p = pos; uint32_t v = 0; for (int i = 0; i < n; ++i) { v <<= 1; if (pos < nbits) v |= bit(); else ++pos; } pos = p; return v; }
    };

    static int signOnly(int v) { return (v > 0) - (v < 0); }
    static int signExtend(int v, int bits) { return (int)((uint32_t)v << (32 - bits)) >> (32 - bits); }
    static int log2u(unsigned v) { int r = 0; while (v >>= 1) ++r; return r; }

    // adaptive Golomb-Rice scalar (ALAC flavour)
    static bool decodeScalar(Bits& br, int k, int bps, unsigned& out) {
        int x = 0;                                             // unary prefix, at most 9 ones
        while (x < 9) { if (br.left() < 1) return false; if (!br.bit()) break; ++x; }
        if (x > 8) {                                           // escape: raw value follows
            if (br.left() < (size_t)bps) return false;
            out = br.get(bps);
            return true;
        }
        if (k != 1) {
            if (br.left() < (size_t)(k > 0 ? k - 1 : 0)) return false;
            const unsigned extra = br.peek(k);
            unsigned v = ((unsigned)x << k) - (unsigned)x;
            if (extra > 1) { v += extra - 1; if (br.left() < (size_t)k) return false; br.pos += (size_t)k; }
            else br.pos += (size_t)(k > 0 ? k - 1 : 0);
            out = v;
            return true;
        }
        out = (unsigned)x;
        return true;
    }

    bool riceDecode(Bits& br, int32_t* outBuf, int n, int bps, int histMult) {
        unsigned history = (unsigned)cfg_.mb;
        unsigned signMod = 0;
        for (int i = 0; i < n; ++i) {
            int k = log2u((history >> 9) + 3);
            k = std::min(k, cfg_.kb);
            unsigned x;
            if (!decodeScalar(br, k, bps, x)) return false;
            x += signMod;
            signMod = 0;
            outBuf[i] = (int32_t)((x >> 1) ^ (unsigned)(-(int)(x & 1)));
            if (x > 0xffff) history = 0xffff;
            else history = (unsigned)((int)history + (int)x * histMult - (int)(((long long)history * histMult) >> 9));
            if (history < 128 && i + 1 < n) {                  // run of zeros
                int kz = 7 - log2u(history ? history : 1) + (int)((history + 16) >> 6);
                kz = std::min(kz, cfg_.kb);
                unsigned block;
                if (!decodeScalar(br, kz, 16, block)) return false;
                if (block > 0) {
                    if ((int)block > n - i - 1) return false;
                    std::memset(&outBuf[i + 1], 0, (size_t)block * sizeof(int32_t));
                    i += (int)block;
                }
                if (block <= 0xffff) signMod = 1;
                history = 0;
            }
        }
        return true;
    }

    static void lpcPredict(const int32_t* err, int32_t* out, int n, int bps, int16_t* coefs, int order, int quant) {
        out[0] = err[0];
        if (n <= 1) return;
        if (order == 0) { std::memcpy(out + 1, err + 1, (size_t)(n - 1) * sizeof(int32_t)); return; }
        if (order == 31) {
            for (int i = 1; i < n; ++i) out[i] = signExtend(out[i - 1] + err[i], bps);
            return;
        }
        int i = 1;
        for (; i <= order && i < n; ++i) out[i] = signExtend(out[i - 1] + err[i], bps);   // warm-up
        const int32_t* pred = out;
        for (; i < n; ++i) {
            int val = 0;
            int errVal = err[i];
            const int d = *pred++;
            for (int j = 0; j < order; ++j) val += (pred[j] - d) * (int)coefs[j];
            val = (val + (1 << (quant - 1))) >> quant;
            val += d + errVal;
            out[i] = signExtend(val, bps);
            const int errSign = signOnly(errVal);
            if (errSign) {                                     // adapt the filter toward the error
                for (int j = 0; j < order && errVal * errSign > 0; ++j) {
                    int v = d - pred[j];
                    const int sg = signOnly(v) * errSign;
                    coefs[j] = (int16_t)(coefs[j] - sg);
                    v *= sg;
                    errVal -= (v >> quant) * (j + 1);
                }
            }
        }
    }

    // One SCE (1 channel) or CPE (2 channels) element. Returns samples per channel, or -1.
    int decodeElement(Bits& br, int ch, int firstCh) {
        if (br.left() < 4 + 12 + 1 + 2 + 1) return -1;
        br.get(4);                                             // element instance tag
        br.get(12);                                            // unused
        const bool hasSize = br.bit();
        const int extraBytes = (int)br.get(2);
        const bool compressed = !br.bit();
        if (extraBytes != 0) return -1;                        // > 16-bit material: not used by AirPlay
        int n = cfg_.frameLength;
        if (hasSize) { if (br.left() < 32) return -1; n = (int)br.get(32); }
        if (n <= 0 || n > cfg_.frameLength) return -1;
        const int bps = cfg_.bitDepth + ch - 1;                // stereo residuals carry one extra bit
        int32_t* o0 = out_[firstCh].data();
        int32_t* o1 = ch == 2 ? out_[firstCh + 1].data() : nullptr;

        if (!compressed) {                                     // raw PCM ("escape") frame
            if (br.left() < (size_t)n * (size_t)ch * (size_t)cfg_.bitDepth) return -1;
            for (int i = 0; i < n; ++i) { o0[i] = br.sget(cfg_.bitDepth); if (o1) o1[i] = br.sget(cfg_.bitDepth); }
            return n;
        }

        if (br.left() < 16) return -1;
        const int decorrShift = (int)br.get(8);
        const int decorrLeft = (int)br.get(8);
        int quant[2] = {}, order[2] = {}, hmult[2] = {};
        int16_t coefs[2][32] = {};
        for (int c = 0; c < ch; ++c) {
            if (br.left() < 4 + 4 + 3 + 5) return -1;
            const int mode = (int)br.get(4);
            quant[c] = (int)br.get(4);
            hmult[c] = (int)br.get(3);
            order[c] = (int)br.get(5);
            if (mode != 0) return -1;
            if (br.left() < (size_t)order[c] * 16) return -1;
            for (int i = order[c] - 1; i >= 0; --i) coefs[c][i] = (int16_t)br.sget(16);   // stored in reverse
        }
        for (int c = 0; c < ch; ++c) {
            int32_t* err = pred_[c].data();
            if (!riceDecode(br, err, n, bps, hmult[c] * cfg_.pb / 4)) return -1;
            lpcPredict(err, c == 0 ? o0 : o1, n, bps, coefs[c], order[c], quant[c] ? quant[c] : 1);
        }
        if (ch == 2 && decorrLeft) {                           // undo the stereo matrixing
            for (int i = 0; i < n; ++i) {
                int32_t a = o0[i], b = o1[i];
                a -= (b * decorrLeft) >> decorrShift;
                b += a;
                o0[i] = b;
                o1[i] = a;
            }
        }
        return n;
    }

    Config cfg_;
    bool ok_ = false;
    std::vector<int32_t> pred_[2], out_[2];
};
