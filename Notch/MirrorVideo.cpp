// MirrorVideo.cpp -- see MirrorVideo.h. Written for this app, GPL-3.0 like the rest of the build.
#include "MirrorVideo.h"
#include "Constants.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <d3d11.h>
#ifdef _MSC_VER
#include <d3d10.h>    // ID3D10Multithread: makes the Direct3D device safe to share with the decoder's own threads
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")

using Microsoft::WRL::ComPtr;

namespace {

struct Job {
    enum Kind { Config, Frame, Reset } kind = Frame;
    std::vector<uint8_t> data;   // Config: Annex-B SPS+PPS. Frame: Annex-B access unit.
    bool idr = false;
    uint64_t ts = 0;
};

// avcC record -> Annex-B "00 00 00 01 SPS 00 00 00 01 PPS". Returns empty if the record is malformed.
std::vector<uint8_t> avccToAnnexB(const uint8_t* p, size_t n) {
    std::vector<uint8_t> out;
    if (n < 7 || p[0] != 1) return out;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    size_t pos = 5;
    unsigned nsps = p[pos++] & 0x1F;
    for (unsigned i = 0; i < nsps; ++i) {
        if (pos + 2 > n) return {};
        size_t len = (size_t)p[pos] << 8 | p[pos + 1]; pos += 2;
        if (len == 0 || pos + len > n) return {};
        out.insert(out.end(), sc, sc + 4); out.insert(out.end(), p + pos, p + pos + len); pos += len;
    }
    if (pos >= n) return {};
    unsigned npps = p[pos++];
    for (unsigned i = 0; i < npps; ++i) {
        if (pos + 2 > n) return {};
        size_t len = (size_t)p[pos] << 8 | p[pos + 1]; pos += 2;
        if (len == 0 || pos + len > n) return {};
        out.insert(out.end(), sc, sc + 4); out.insert(out.end(), p + pos, p + pos + len); pos += len;
    }
    return out;
}

inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

} // namespace

struct MirrorVideo::Impl {
    using Clock = std::chrono::steady_clock;
    static int64_t usSince(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t).count(); }

    std::atomic<int> maxDim;                // longest side of the delivered picture; follows the window size
    explicit Impl(int m) : maxDim(m) {}
    std::function<void()> onPicture;        // decoder thread, after each new picture (set before start())

    // ---- queue (network threads -> decoder thread) ----
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> q;
    bool waitIdr = true;                  // after a drop, skip P-frames until the next keyframe
    std::atomic<bool> run{ false };
    std::thread th;
    std::atomic<uint64_t> nDecoded{ 0 }, nDropped{ 0 };
    // The decoder only falls behind if the PC is badly overloaded (converting pixels, the expensive part, is skipped
    // whenever newer frames are already waiting), so this is a safety net, not something hit in normal use.
    static constexpr size_t kQueueMax = 90;

    // ---- latest picture (decoder thread -> UI thread) ----
    mutable std::mutex picMu;
    Picture pic;
    // Pixel buffers are recycled: a buffer nobody but the pool still holds is free again. No per-frame allocation.
    std::vector<std::shared_ptr<std::vector<uint8_t>>> pool;
    std::vector<int> xmap, xmap1;           // per-column source positions of the current conversion
    // The newest decoded frame is kept (only when we own its memory), so that when the window is enlarged while the
    // phone's screen is still, it can be converted again at the bigger size instead of staying blurry until the screen changes.
    ComPtr<IMFSample> lastSample;
    bool reconvert = false;                 // guarded by mu

    // ---- stats (decoder thread), printed every 2 s to the debugger ----
    Clock::time_point statT0 = Clock::now();
    uint64_t statIn = 0, statShown = 0, statSkippedConv = 0;
    int64_t statDecodeUs = 0, statConvertUs = 0, jobConvertUs = 0;
    int statW = 0, statH = 0;

    // ---- decoder state (decoder thread only) ----
    ComPtr<IMFTransform> mft;
    std::vector<uint8_t> paramSets;       // Annex-B SPS+PPS, re-sent in front of every keyframe
    bool mfStarted = false, comInit = false;
    UINT32 outW = 0, outH = 0, outStride = 0;
    RECT crop{ 0, 0, 0, 0 };
    bool bt709 = true;
    GUID outSubtype = MFVideoFormat_NV12;
    bool mftProvidesSamples = false;
    DWORD outBufSize = 0;
    LONGLONG sampleTime = 0;

    // ---- GPU decoding (decoder thread only) ----
    // Given a Direct3D 11 device, the Microsoft H.264 decoder decodes on the graphics card (DXVA) and hands out its pictures as
    // GPU textures (NV12). Each picture that is actually shown is copied into a CPU-readable staging texture and goes through
    // the same NV12 -> BGRA converter as before. Any problem switches to the software decoder for good (hwDisabled), so the
    // worst case is the speed it had before. MIRROR_VIDEO_HW = false (Constants.h) turns all of this off.
    ComPtr<ID3D11Device> hwDev;
    ComPtr<ID3D11DeviceContext> hwCtx;
    ComPtr<IMFDXGIDeviceManager> hwMgr;
    UINT hwToken = 0;
    ComPtr<ID3D11Texture2D> staging;        // holds the newest picture, so it can be converted again at a bigger size
    UINT stagingW = 0, stagingH = 0;
    bool hwTried = false, hwOk = false, hwDisabled = false;
    bool hwActive = false;                  // the decoder that is open right now decodes on the GPU
    bool haveStaged = false;
    int hwFed = 0, hwOut = 0, hwBadConv = 0;               // frames fed / pictures received since this decoder opened (stall check)

    static void note(const char* msg) { OutputDebugStringA("[mirror] "); OutputDebugStringA(msg); OutputDebugStringA("\n"); }

    bool initHw() {
        if (hwTried) return hwOk;
        hwTried = true;
        const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 4, D3D11_SDK_VERSION, &hwDev, nullptr, &hwCtx);
        if (hr == E_INVALIDARG)             // a system that does not know feature level 11_1
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels + 1, 3, D3D11_SDK_VERSION, &hwDev, nullptr, &hwCtx);
        if (FAILED(hr) || !hwDev || !hwCtx) { note("no Direct3D 11 device: software decoding"); return false; }
#ifdef _MSC_VER
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(hwDev.As(&mt)) && mt) mt->SetMultithreadProtected(TRUE);
#endif
        if (FAILED(MFCreateDXGIDeviceManager(&hwToken, &hwMgr)) || !hwMgr) { note("no DXGI device manager: software decoding"); return false; }
        if (FAILED(hwMgr->ResetDevice(hwDev.Get(), hwToken))) { hwMgr.Reset(); note("the decoder rejected the GPU device: software decoding"); return false; }
        return hwOk = true;
    }
    void releaseHw() { staging.Reset(); hwMgr.Reset(); hwCtx.Reset(); hwDev.Reset(); }

    // Something about the GPU path did not work: close the decoder; the next keyframe reopens it as the software decoder.
    void fallbackToSoftware(const char* why) {
        hwDisabled = true;
        note(why);
        closeDecoder();
        std::lock_guard<std::mutex> lk(mu);
        waitIdr = true;
    }

    // ------------------------------------------------------------------ public side
    void push(Job&& j) {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (j.kind == Job::Frame) {
                if (waitIdr && !j.idr) { ++nDropped; return; }
                if (q.size() >= kQueueMax) {
                    // Falling behind: drop everything queued that is not config, and wait for a keyframe.
                    for (auto it = q.begin(); it != q.end();) { if (it->kind == Job::Frame) { ++nDropped; it = q.erase(it); } else ++it; }
                    waitIdr = true;
                    if (!j.idr) { ++nDropped; return; }
                }
                if (j.idr) waitIdr = false;
            } else if (j.kind == Job::Reset) {
                q.clear(); waitIdr = true;
            }
            q.push_back(std::move(j));
        }
        cv.notify_one();
    }

    // ------------------------------------------------------------------ decoder
    bool openDecoder() {
        const bool tryHw = MIRROR_VIDEO_HW && !hwDisabled;
        if (openDecoderImpl(tryHw)) {
            note(hwActive ? "decoder: GPU (D3D11 / DXVA)" : "decoder: software");
            return true;
        }
        if (tryHw && hwActive) {            // the GPU decoder was set up but would not open: software instead, for good
            hwDisabled = true;
            note("the GPU decoder would not open: software decoding");
            if (openDecoderImpl(false)) { note("decoder: software"); return true; }
        }
        return false;
    }
    bool openDecoderImpl(bool tryHw) {
        closeDecoder();
        if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)))) return false;

        ComPtr<IMFAttributes> attr;
        if (SUCCEEDED(mft->GetAttributes(&attr)) && attr) attr->SetUINT32(MF_LOW_LATENCY, TRUE);
#ifdef _MSC_VER   // mingw-w64 ships no IID for ICodecAPI; MF_LOW_LATENCY above already asks for the same thing
        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(mft.As(&api))) {
            VARIANT v; VariantInit(&v); v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
            api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
        }
#endif

        hwFed = hwOut = hwBadConv = 0;
        if (tryHw && initHw()) {            // must come before the media types are set
            if (SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(hwMgr.Get())))) hwActive = true;
            else note("the decoder did not accept the GPU: software decoding");
        }

        ComPtr<IMFMediaType> in;
        if (FAILED(MFCreateMediaType(&in))) return false;
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(mft->SetInputType(0, in.Get(), 0))) return false;
        if (!chooseOutputType()) return false;

        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        sampleTime = 0;
        return true;
    }
    void closeDecoder() {
        if (mft) { mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0); mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0); }
        mft.Reset();
        lastSample.Reset();
        staging.Reset(); stagingW = stagingH = 0; haveStaged = false; hwActive = false;
        outW = outH = outStride = 0;
    }

    // Pick NV12 (what the Microsoft decoder produces natively) and learn the geometry.
    bool chooseOutputType() {
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> t;
            if (FAILED(mft->GetOutputAvailableType(0, i, &t))) return false;
            GUID sub{};
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &sub)) || sub != MFVideoFormat_NV12) continue;
            if (FAILED(mft->SetOutputType(0, t.Get(), 0))) continue;
            return readOutputType();
        }
    }
    bool readOutputType() {
        ComPtr<IMFMediaType> t;
        if (FAILED(mft->GetOutputCurrentType(0, &t))) return false;
        UINT32 w = 0, h = 0;
        if (FAILED(MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h)) || !w || !h) return false;
        outW = w; outH = h;
        UINT32 stride = 0;
        if (FAILED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) || (int)stride <= 0) stride = w;   // NV12 is top-down, positive stride
        outStride = stride;
        crop = { 0, 0, (LONG)w, (LONG)h };
        MFVideoArea area{};
        if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof(area), nullptr))) {
            LONG ox = (LONG)area.OffsetX.value, oy = (LONG)area.OffsetY.value;
            if (area.Area.cx > 0 && area.Area.cy > 0 && ox + area.Area.cx <= (LONG)w && oy + area.Area.cy <= (LONG)h)
                crop = { ox, oy, ox + area.Area.cx, oy + area.Area.cy };
        }
        // Colour matrix: honour what the stream says, otherwise BT.709 for HD sizes and BT.601 for small ones.
        UINT32 mat = 0;
        if (SUCCEEDED(t->GetUINT32(MF_MT_YUV_MATRIX, &mat)) && mat != 0) bt709 = (mat == MFVideoTransferMatrix_BT709);
        else bt709 = (crop.bottom - crop.top) >= 720;
        MFT_OUTPUT_STREAM_INFO si{};
        mft->GetOutputStreamInfo(0, &si);
        mftProvidesSamples = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        outBufSize = si.cbSize ? si.cbSize : outStride * outH * 3 / 2;
        return true;
    }

    bool feed(const uint8_t* data, size_t n) {
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateMemoryBuffer((DWORD)n, &buf))) return false;
        BYTE* dst = nullptr; DWORD maxLen = 0;
        if (FAILED(buf->Lock(&dst, &maxLen, nullptr))) return false;
        std::memcpy(dst, data, n);
        buf->Unlock();
        buf->SetCurrentLength((DWORD)n);
        ComPtr<IMFSample> s;
        if (FAILED(MFCreateSample(&s))) return false;
        s->AddBuffer(buf.Get());
        s->SetSampleTime(sampleTime);
        s->SetSampleDuration(166667);       // ~60 fps; only used for ordering
        sampleTime += 166667;
        HRESULT hr = mft->ProcessInput(0, s.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) { drain(); if (!mft) return false; hr = mft->ProcessInput(0, s.Get(), 0); }
        if (SUCCEEDED(hr) && hwActive) ++hwFed;
        return SUCCEEDED(hr);
    }

    // Pull every picture the decoder has ready; keep only the newest one for display.
    void drain() {
        for (;;) {
            ComPtr<IMFSample> own;
            MFT_OUTPUT_DATA_BUFFER ob{};
            if (!mftProvidesSamples) {
                ComPtr<IMFMediaBuffer> b;
                if (FAILED(MFCreateMemoryBuffer(outBufSize, &b)) || FAILED(MFCreateSample(&own))) return;
                own->AddBuffer(b.Get());
                ob.pSample = own.Get();
            }
            DWORD status = 0;
            HRESULT hr = mft->ProcessOutput(0, 1, &ob, &status);
            ComPtr<IMFSample> got;
            if (mftProvidesSamples) got.Attach(ob.pSample);      // the MFT handed us a reference
            else got = own;                                       // our own sample, filled in
            if (ob.pEvents) { ob.pEvents->Release(); ob.pEvents = nullptr; }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!chooseOutputType()) { closeDecoder(); return; }
                continue;
            }
            if (FAILED(hr)) return;
            if (got) {
                ++hwOut;
                if (!mftProvidesSamples) lastSample = got;      // our own buffer: holding it costs the decoder nothing
                publishIfIdle(got.Get());
                if (!mft) return;                                // the GPU path gave up and closed the decoder
            }
        }
    }

    bool queueEmpty() {
        std::lock_guard<std::mutex> lk(mu);
        return q.empty();
    }

    // The decoder has to decode EVERY frame (each one is built on the previous), but only the newest one is ever shown.
    // Turning a frame into pixels is the costly part, so when more frames are already queued behind this one it is
    // skipped: the picture on screen is always the newest decoded frame and latency can never pile up.
    void publishIfIdle(IMFSample* s) {
        if (!queueEmpty()) { ++statSkippedConv; return; }
        publish(s);
    }

    std::shared_ptr<std::vector<uint8_t>> takeBuffer(size_t bytes) {
        for (auto& b : pool)
            if (b.use_count() == 1) { if (b->size() != bytes) b->resize(bytes); return b; }
        auto b = std::make_shared<std::vector<uint8_t>>(bytes);
        if (pool.size() < 6) pool.push_back(b);
        return b;
    }

    // One decoded picture from the decoder: a GPU texture (hardware decoding) or plain memory (software decoding).
    void publish(IMFSample* s) {
        const auto t0 = Clock::now();
        if (hwActive) {                                           // a GPU texture: copy it out and convert from there
            ComPtr<IMFMediaBuffer> b0;
            ComPtr<IMFDXGIBuffer> dxgi;
            if (SUCCEEDED(s->GetBufferByIndex(0, &b0)) && b0 && SUCCEEDED(b0.As(&dxgi)) && dxgi) { publishGpu(dxgi.Get(), t0); return; }
        }
        ComPtr<IMFMediaBuffer> mb;
        if (FAILED(s->ConvertToContiguousBuffer(&mb))) return;
        BYTE* src = nullptr; DWORD len = 0;
        if (FAILED(mb->Lock(&src, nullptr, &len))) return;
        convertNv12(src, outStride, outH, len, t0);
        mb->Unlock();
    }

    void publishGpu(IMFDXGIBuffer* dxgi, Clock::time_point t0) {
        ComPtr<ID3D11Texture2D> tex;
        UINT sub = 0;
        if (FAILED(dxgi->GetResource(IID_PPV_ARGS(&tex))) || !tex || FAILED(dxgi->GetSubresourceIndex(&sub))) { fallbackToSoftware("could not get the GPU picture: software decoding"); return; }
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        if (d.Format != DXGI_FORMAT_NV12) { fallbackToSoftware("the GPU picture is not NV12: software decoding"); return; }
        if (!staging || stagingW != d.Width || stagingH != d.Height) {
            staging.Reset(); haveStaged = false;
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width = d.Width; sd.Height = d.Height; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_NV12;
            sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(hwDev->CreateTexture2D(&sd, nullptr, &staging)) || !staging) { fallbackToSoftware("cannot make a readback texture: software decoding"); return; }
            stagingW = d.Width; stagingH = d.Height;
        }
        hwCtx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), sub, nullptr);
        haveStaged = true;
        mapAndConvert(t0);
    }

    // Converts whatever the staging texture holds (also used to redraw the last picture when the window is enlarged).
    void mapAndConvert(Clock::time_point t0) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hwCtx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)) || !m.pData) { fallbackToSoftware("cannot read the GPU picture back: software decoding"); return; }
        const bool converted = convertNv12(static_cast<const uint8_t*>(m.pData), m.RowPitch, stagingH, (size_t)m.RowPitch * stagingH * 3 / 2, t0);
        hwCtx->Unmap(staging.Get(), 0);
        if (converted) hwBadConv = 0;
        else if (++hwBadConv >= 5) fallbackToSoftware("the GPU pictures cannot be converted: software decoding");
    }

    // The newest picture again, e.g. after the window grew while the phone's screen stayed still.
    void republish() {
        if (hwActive) { if (haveStaged && staging && mft) mapAndConvert(Clock::now()); }
        else if (lastSample && mft) publish(lastSample.Get());
    }

    // NV12 -> BGRA with cropping and downscaling. `stride` = bytes per row; the chroma plane starts planeH rows after the luma.
    // When shrinking by 1.5x or more the luma is averaged over 2x2 source pixels (text stays readable instead of
    // shimmering); chroma is sampled at the nearest pixel. Returns false if the picture could not be converted.
    bool convertNv12(const uint8_t* src, size_t stride, size_t planeH, size_t len, Clock::time_point t0) {
        const int cw = crop.right - crop.left, ch = crop.bottom - crop.top;
        const size_t need = (size_t)stride * planeH * 3 / 2;
        if (cw > 0 && ch > 0 && len >= need && crop.left >= 0 && crop.top >= 0 && crop.right <= (LONG)stride && crop.bottom <= (LONG)planeH) {
            int dw = cw, dh = ch;
            const int md = maxDim.load(std::memory_order_relaxed);
            if (md > 0 && std::max(cw, ch) > md) {
                double k = (double)md / (double)std::max(cw, ch);
                dw = std::max(2, (int)(cw * k)); dh = std::max(2, (int)(ch * k));
            }
            dw &= ~1; dh &= ~1;
            auto out = takeBuffer((size_t)dw * dh * 4);
            const bool box = (cw * 2 >= dw * 3) && (ch * 2 >= dh * 3);
            const uint8_t* Y = src;
            const uint8_t* UV = src + (size_t)stride * planeH;
            // BT.601 / BT.709, limited range, 16.16 fixed point.
            const int cr_r = bt709 ? 114819 : 91881, cg_u = bt709 ? 13624 : 22554, cg_v = bt709 ? 34128 : 46802, cb_b = bt709 ? 135536 : 116130;
            if ((int)xmap.size() < dw) { xmap.resize(dw); xmap1.resize(dw); }
            for (int x = 0; x < dw; ++x) {
                const int sx = crop.left + (int)((int64_t)x * cw / dw);
                xmap[x] = sx; xmap1[x] = std::min(sx + 1, (int)crop.right - 1);
            }
            for (int y = 0; y < dh; ++y) {
                const int sy = crop.top + (int)((int64_t)y * ch / dh);
                const int sy1 = std::min(sy + 1, (int)crop.bottom - 1);
                const uint8_t* yr0 = Y + (size_t)sy * stride;
                const uint8_t* yr1 = Y + (size_t)sy1 * stride;
                const uint8_t* uvr = UV + (size_t)(sy >> 1) * stride;
                uint8_t* d = out->data() + (size_t)y * dw * 4;
                if (box) {
                    for (int x = 0; x < dw; ++x) {
                        const int sx = xmap[x], sx1 = xmap1[x];
                        const int ya = (yr0[sx] + yr0[sx1] + yr1[sx] + yr1[sx1] + 2) >> 2;
                        const int yy = (ya - 16) * 76309;
                        const int u = uvr[sx & ~1] - 128, v = uvr[(sx & ~1) + 1] - 128;
                        d[0] = clamp8((yy + cb_b * u + 32768) >> 16);
                        d[1] = clamp8((yy - cg_u * u - cg_v * v + 32768) >> 16);
                        d[2] = clamp8((yy + cr_r * v + 32768) >> 16);
                        d[3] = 255; d += 4;
                    }
                } else {
                    for (int x = 0; x < dw; ++x) {
                        const int sx = xmap[x];
                        const int yy = (yr0[sx] - 16) * 76309;                 // 1.164 in 16.16
                        const int u = uvr[sx & ~1] - 128, v = uvr[(sx & ~1) + 1] - 128;
                        d[0] = clamp8((yy + cb_b * u + 32768) >> 16);
                        d[1] = clamp8((yy - cg_u * u - cg_v * v + 32768) >> 16);
                        d[2] = clamp8((yy + cr_r * v + 32768) >> 16);
                        d[3] = 255; d += 4;
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lk(picMu);
                pic.width = dw; pic.height = dh; pic.px = out; ++pic.seq;     // pointer swap: the UI copies nothing
                ++nDecoded;
            }
            ++statShown; statW = dw; statH = dh;
            jobConvertUs += usSince(t0); statConvertUs += usSince(t0);
            if (onPicture) onPicture();
            return true;
        }

        return false;
    }

    void logStats() {
        if (!MIRROR_STATS_LOG) return;
        const double secs = std::chrono::duration<double>(Clock::now() - statT0).count();
        if (secs < 2.0) return;
        const double n = (double)std::max<uint64_t>(statIn, 1), m = (double)std::max<uint64_t>(statShown, 1);
        char line[200];
        std::snprintf(line, sizeof(line), "[mirror] %s | in %.0f fps | shown %.0f fps | decode %.1f ms | convert %.1f ms | skipped-convert %llu | dropped %llu | %dx%d\n",
                      hwActive ? "GPU" : "CPU", statIn / secs, statShown / secs, statDecodeUs / 1000.0 / n, statConvertUs / 1000.0 / m,
                      (unsigned long long)statSkippedConv, (unsigned long long)nDropped.load(), statW, statH);
        OutputDebugStringA(line);
        statT0 = Clock::now(); statIn = statShown = statSkippedConv = 0; statDecodeUs = statConvertUs = 0;
    }

    // ------------------------------------------------------------------ thread
    void loop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);   // the picture is what the user is watching
        comInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        mfStarted = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        if (!mfStarted) { run = false; if (comInit) CoUninitialize(); return; }
        bool ok = false;
        while (run) {
            Job j;
            bool redo = false;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return !q.empty() || !run || reconvert; });
                if (!run) break;
                if (q.empty()) redo = true;                      // woken only to redraw the last frame bigger
                else { j = std::move(q.front()); q.pop_front(); }
                reconvert = false;
            }
            if (redo) { republish(); logStats(); continue; }
            switch (j.kind) {
            case Job::Reset:
                closeDecoder(); ok = false; paramSets.clear();
                { std::lock_guard<std::mutex> lk(picMu); pic = Picture(); }
                break;
            case Job::Config:
                if (j.data != paramSets) { paramSets = std::move(j.data); closeDecoder(); ok = false; }   // new size/profile: start clean
                break;
            case Job::Frame: {
                if (paramSets.empty()) { ++nDropped; break; }       // no SPS/PPS yet, nothing can be decoded
                if (!ok) {
                    if (!j.idr) { ++nDropped; break; }
                    ok = openDecoder();
                    if (!ok) { ++nDropped; closeDecoder(); break; }
                }
                const auto tJob = Clock::now();
                jobConvertUs = 0;
                std::vector<uint8_t> au;
                if (j.idr) au.assign(paramSets.begin(), paramSets.end());   // SPS/PPS in front of every keyframe
                au.insert(au.end(), j.data.begin(), j.data.end());
                if (!feed(au.data(), au.size())) {
                    ++nDropped; closeDecoder(); ok = false;                  // reopen on the next keyframe
                    std::lock_guard<std::mutex> lk(mu); waitIdr = true;
                    break;
                }
                drain();
                if (mft && hwActive && hwOut == 0 && hwFed >= 90) fallbackToSoftware("the GPU decoder produced no pictures: software decoding");
                if (!mft) ok = false;
                ++statIn;
                statDecodeUs += std::max<int64_t>(0, usSince(tJob) - jobConvertUs);
                break; }
            }
            logStats();
        }
        closeDecoder();
        releaseHw();
        MFShutdown();
        if (comInit) CoUninitialize();
    }
};

// ---------------------------------------------------------------------- facade
MirrorVideo::MirrorVideo(int maxDim) : p_(new Impl(maxDim)) {}
MirrorVideo::~MirrorVideo() { stop(); }

void MirrorVideo::setOnPicture(std::function<void()> cb) { p_->onPicture = std::move(cb); }
void MirrorVideo::setMaxDim(int maxDim) {
    const int old = p_->maxDim.exchange(maxDim, std::memory_order_relaxed);
    if (maxDim > old + old / 8) {                                // clearly bigger: sharpen the picture that is already on screen
        { std::lock_guard<std::mutex> lk(p_->mu); p_->reconvert = true; }
        p_->cv.notify_one();
    }
}

bool MirrorVideo::start() {
    if (p_->run.exchange(true)) return true;
    p_->th = std::thread([this] { p_->loop(); });
    return true;
}
void MirrorVideo::stop() {
    if (!p_) return;
    p_->run = false;
    p_->cv.notify_all();
    if (p_->th.joinable()) p_->th.join();
}
bool MirrorVideo::running() const { return p_->run; }

void MirrorVideo::config(const uint8_t* avcc, size_t n) {
    Job j; j.kind = Job::Config; j.data = avccToAnnexB(avcc, n);
    if (j.data.empty()) return;
    p_->push(std::move(j));
}
void MirrorVideo::frame(const uint8_t* annexb, size_t n, bool idr, uint64_t ts) {
    if (!n || !p_->run) return;
    Job j; j.kind = Job::Frame; j.idr = idr; j.ts = ts; j.data.assign(annexb, annexb + n);
    p_->push(std::move(j));
}
void MirrorVideo::reset() { Job j; j.kind = Job::Reset; p_->push(std::move(j)); }

bool MirrorVideo::latest(Picture& out, uint64_t haveSeq) const {
    std::lock_guard<std::mutex> lk(p_->picMu);
    if (p_->pic.seq == 0 || p_->pic.seq == haveSeq) return false;
    out = p_->pic;
    return true;
}
uint64_t MirrorVideo::decoded() const { return p_->nDecoded; }
uint64_t MirrorVideo::dropped() const { return p_->nDropped; }
