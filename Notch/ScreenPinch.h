#pragma once
// ScreenPinch.h -- the whole-screen "pinch" of the handoff (the HomePod / HomeView feel).
// A picture of the monitor, taken at the moment of the handoff, is shown through a pixel shader (Direct3D 11): the screen is pinched
// inward (sides sag at their middle, corners reach out, a few pixels of shrink), the gaps are filled with the screen's own edge
// pixels smeared and blurred outward, and a REAL wave simulation (height field, wave equation, CPU) is pressed in at the centre by the
// press and let go on release, so the rings form by themselves and travel out. The shader refracts the picture through that surface
// (lens + per-colour dispersion + caustics): the rainbow is the picture's own colours pulled apart, not painted on.
// Header-only. UI thread only. If Direct3D is unavailable begin() fails and the notch simply pops open without the pinch.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <mutex>
#include <thread>
#include "Handoff.h"

class ScreenPinch {
public:
    ~ScreenPinch() { end(); }
    bool active() const { return hwnd_ != nullptr; }

    bool begin(HWND notch, double now) {
        end();
        POINT c{}; RECT nr{};
        if (notch && GetWindowRect(notch, &nr)) { c.x = (nr.left + nr.right) / 2; c.y = nr.top; } else { c.x = GetSystemMetrics(SM_CXSCREEN) / 2; c.y = 0; }
        HMONITOR mon = MonitorFromPoint(c, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof mi }; if (!GetMonitorInfoW(mon, &mi)) return false;
        const RECT rc = mi.rcMonitor; w_ = rc.right - rc.left; h_ = rc.bottom - rc.top;
        if (w_ <= 0 || h_ <= 0) return false;

        // 1) the picture of the screen (GDI, before anything covers it)
        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w_; bi.bmiHeader.biHeight = -h_;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC scr = GetDC(nullptr); if (!scr) return false;
        HDC mem = CreateCompatibleDC(scr);
        HBITMAP dib = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        bool ok = mem && dib && bits;
        if (ok) { HGDIOBJ old = SelectObject(mem, dib); ok = BitBlt(mem, 0, 0, w_, h_, scr, rc.left, rc.top, SRCCOPY | CAPTUREBLT) != FALSE; SelectObject(mem, old); }
        ReleaseDC(nullptr, scr);

        // 2) the window
        if (ok) {
            static bool reg = false;
            if (!reg) {
                WNDCLASSW wc{}; wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
                    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE; if (m == WM_ERASEBKGND) return 1; if (m == WM_NCHITTEST) return HTTRANSPARENT;
                    return DefWindowProcW(h, m, w, l); };
                wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"NotchScreenPinch"; RegisterClassW(&wc); reg = true;
            }
            hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"NotchScreenPinch", L"", WS_POPUP,
                                    rc.left, rc.top, w_, h_, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            ok = hwnd_ != nullptr;
        }
        // 3) Direct3D
        if (ok) ok = initD3d(bits);
        if (mem) DeleteDC(mem);
        if (dib) DeleteObject(dib);
        if (!ok) { end(); return false; }

        t0_ = now; lastT_ = now; std::fill(ht_.begin(), ht_.end(), 0.0f); std::fill(hv_.begin(), hv_.end(), 0.0f);
        draw(0.0f);                                                   // exactly the live screen: no visible jump
        SetWindowPos(hwnd_, notch ? notch : HWND_TOPMOST, rc.left, rc.top, w_, h_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        draw(0.0f);
        return true;
    }

    void tick(double now) {
        if (!hwnd_) return;
        const float t = (float)(now - t0_);
        if (handoff::screenDone(t)) { end(); return; }
        stepSim(handoff::depth(t), (float)(now - lastT_)); lastT_ = now; upload(); draw(handoff::depth(t));
    }

    void end() {
        if (ctx_) ctx_->ClearState();
        rtv_.Reset(); srv_.Reset(); tex_.Reset(); vb_.Reset(); ib_.Reset(); cb_.Reset(); vs_.Reset(); ps_.Reset(); layout_.Reset(); samp_.Reset();
        hSrv_.Reset(); hTex_.Reset(); blend_.Reset(); sc_.Reset(); ctx_.Reset(); dev_.Reset();
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    }

private:
    template <class T> using Com = Microsoft::WRL::ComPtr<T>;
    static constexpr int GX = 64, GY = 36;

    // Shaders are compiled once (d3dcompiler_47.dll ships with Windows 10, loaded dynamically so nothing extra is linked) and kept for
    // every later handoff. warm() does it on a background thread at start-up so the first handoff does not pay for it.
    static inline Com<ID3DBlob> sVs_, sPs_;
    static inline std::mutex sMu_;
    static bool buildShaders() {
        std::lock_guard<std::mutex> lk(sMu_);
        if (sVs_ && sPs_) return true;
static const char* hlsl = R"(
cbuffer C : register(b0) { float4 P; float4 Q; }  // P.x = press depth (1 = pressed in, <0 = sprung out), P.y = width/height; Q.xy = one texel of the wave grid
Texture2D tex : register(t0); Texture2D hgt : register(t1); SamplerState smp : register(s0);
struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VO VS(float2 uv : POSITION) { VO o; o.pos = float4(uv.x * 2 - 1, 1 - uv.y * 2, 0, 1); o.uv = uv; return o; }
float3 spec(float2 uv, float2 off) {                    // 5-tap dispersion: the colours bend by different amounts (red one way, blue the other)
    float3 a = tex.SampleLevel(smp, uv - off, 0).rgb, b = tex.SampleLevel(smp, uv - 0.5 * off, 0).rgb, c = tex.SampleLevel(smp, uv, 0).rgb,
           e = tex.SampleLevel(smp, uv + 0.5 * off, 0).rgb, f = tex.SampleLevel(smp, uv + off, 0).rgb;
    return float3((a.r + 0.6 * b.r + 0.1 * c.r) / 1.7, (0.4 * b.g + 0.8 * c.g + 0.4 * e.g) / 1.6, (0.1 * c.b + 0.6 * e.b + f.b) / 1.7);
}
float4 PS(VO i) : SV_Target {
    float d = max(P.x, -0.04), asp = P.y;
    float2 v = (i.uv - 0.5) * 2;                           // -1..1 across the monitor
    // 1) the pinch: pulled toward the middle, each side sagging inward at its middle, plus a few pixels of real shrink
    float2 w = float2(1 - v.y * v.y, 1 - v.x * v.x);
    float2 q0 = v * (1 + d * 0.18 * w) / (1 - 0.012 * d);
    // 2) the surface: a real wave simulation (C++ side) pushed in at the centre by the press and let go on release. Its slope bends
    //    the picture like a lens (refraction), the colours bend by different amounts (dispersion) and its curvature focuses light
    //    (caustics). Nothing here is painted: the rings are the waves, the rainbow is the picture's own colours pulled apart.
    float hC = hgt.SampleLevel(smp, i.uv, 0).r;
    float hxp = hgt.SampleLevel(smp, i.uv + float2(Q.x, 0), 0).r, hxm = hgt.SampleLevel(smp, i.uv - float2(Q.x, 0), 0).r;
    float hyp = hgt.SampleLevel(smp, i.uv + float2(0, Q.y), 0).r, hym = hgt.SampleLevel(smp, i.uv - float2(0, Q.y), 0).r;
    float2 bend = float2((hxp - hxm) * 0.5, (hyp - hym) * 0.5 * asp) * 0.6;
    float lap = hxp + hxm + hyp + hym - 4 * hC;
    float2 uv = q0 * 0.5 + 0.5 + bend;
    float2 off = (q0 - v) * 0.5 * 0.10 + bend * 0.25;
    float2 oo = max(max(-uv, uv - 1), 0);                  // how far the source point falls outside the picture
    float o = length(oo * float2(asp, 1));                  // > 0 where the warp has pulled the picture away from the screen edge
    float3 c;
    if (o <= 0) {
        c = spec(uv, off);
    } else {
        // outside: the picture's own edge pixels smeared outward (clamp), blurred more the further out, 0 blur right at the border
        float br = 0.0015 + 0.16 * o;
        float n = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
        float3 acc = 0;
        [unroll] for (int k = 0; k < 24; ++k) {
            float r = sqrt((k + 0.5) / 24.0), a = k * 2.3999632 + n;
            float2 ofs = float2(cos(a), sin(a)) * r * br;
            acc += tex.SampleLevel(smp, uv + ofs / float2(asp, 1), 0).rgb;
        }
        c = acc / 24.0;
    }
    c *= max(1 - 7.0 * lap, 0.2);                          // caustics
    return float4(saturate(c), 1);
}
)";
        using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll"); if (!dll) return false;
        CompileFn compile = (CompileFn)GetProcAddress(dll, "D3DCompile"); if (!compile) return false;
        Com<ID3DBlob> vsb, psb, err;
        if (FAILED(compile(hlsl, strlen(hlsl), nullptr, nullptr, nullptr, "VS", "vs_4_0", 0, 0, vsb.GetAddressOf(), err.ReleaseAndGetAddressOf()))) return false;
        if (FAILED(compile(hlsl, strlen(hlsl), nullptr, nullptr, nullptr, "PS", "ps_4_0", 0, 0, psb.GetAddressOf(), err.ReleaseAndGetAddressOf()))) return false;
        sVs_ = vsb; sPs_ = psb;
        return true;
    }
public:
    static void warm() { std::thread([] { buildShaders(); }).detach(); }
private:
    bool initD3d(const void* bits) {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferDesc.Width = (UINT)w_; sd.BufferDesc.Height = (UINT)h_; sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1; sd.OutputWindow = hwnd_;
        sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                                  D3D11_SDK_VERSION, &sd, sc_.GetAddressOf(), dev_.GetAddressOf(), nullptr, ctx_.GetAddressOf()))) return false;
        Com<ID3D11Texture2D> back;
        if (FAILED(sc_->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)back.GetAddressOf()))) return false;
        if (FAILED(dev_->CreateRenderTargetView(back.Get(), nullptr, rtv_.GetAddressOf()))) return false;

        D3D11_TEXTURE2D_DESC td{}; td.Width = (UINT)w_; td.Height = (UINT)h_; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sr{ bits, (UINT)w_ * 4, 0 };
        if (FAILED(dev_->CreateTexture2D(&td, &sr, tex_.GetAddressOf()))) return false;
        if (FAILED(dev_->CreateShaderResourceView(tex_.Get(), nullptr, srv_.GetAddressOf()))) return false;

        if (!buildShaders()) return false;
        Com<ID3DBlob> vsb = sVs_, psb = sPs_;
        if (FAILED(dev_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, vs_.GetAddressOf()))) return false;
        if (FAILED(dev_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, ps_.GetAddressOf()))) return false;
        D3D11_INPUT_ELEMENT_DESC el{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        if (FAILED(dev_->CreateInputLayout(&el, 1, vsb->GetBufferPointer(), vsb->GetBufferSize(), layout_.GetAddressOf()))) return false;

        std::vector<float> v; v.reserve((GX + 1) * (GY + 1) * 2);
        for (int y = 0; y <= GY; ++y) for (int x = 0; x <= GX; ++x) { v.push_back((float)x / GX); v.push_back((float)y / GY); }
        std::vector<unsigned short> idx; idx.reserve(GX * GY * 6);
        for (int y = 0; y < GY; ++y) for (int x = 0; x < GX; ++x) {
            const unsigned short a = (unsigned short)(y * (GX + 1) + x), b = (unsigned short)(a + 1), c = (unsigned short)(a + GX + 1), d = (unsigned short)(c + 1);
            idx.insert(idx.end(), { a, b, c, b, d, c });
        }
        indexCount_ = (UINT)idx.size();
        D3D11_BUFFER_DESC bd{}; bd.Usage = D3D11_USAGE_IMMUTABLE; bd.ByteWidth = (UINT)(v.size() * sizeof(float)); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vd{ v.data(), 0, 0 };
        if (FAILED(dev_->CreateBuffer(&bd, &vd, vb_.GetAddressOf()))) return false;
        bd.ByteWidth = (UINT)(idx.size() * sizeof(unsigned short)); bd.BindFlags = D3D11_BIND_INDEX_BUFFER; vd.pSysMem = idx.data();
        if (FAILED(dev_->CreateBuffer(&bd, &vd, ib_.GetAddressOf()))) return false;
        bd.ByteWidth = 32; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, cb_.GetAddressOf()))) return false;
        D3D11_SAMPLER_DESC sm{}; sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev_->CreateSamplerState(&sm, samp_.GetAddressOf()))) return false;
        D3D11_BLEND_DESC bl{}; bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(dev_->CreateBlendState(&bl, blend_.GetAddressOf()))) return false;
        initSim();
        D3D11_TEXTURE2D_DESC hd{}; hd.Width = HX; hd.Height = HY; hd.MipLevels = 1; hd.ArraySize = 1; hd.Format = DXGI_FORMAT_R32_FLOAT;
        hd.SampleDesc.Count = 1; hd.Usage = D3D11_USAGE_DYNAMIC; hd.BindFlags = D3D11_BIND_SHADER_RESOURCE; hd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SUBRESOURCE_DATA hs{ ht_.data(), HX * 4, 0 };
        if (FAILED(dev_->CreateTexture2D(&hd, &hs, hTex_.GetAddressOf()))) return false;
        return SUCCEEDED(dev_->CreateShaderResourceView(hTex_.Get(), nullptr, hSrv_.GetAddressOf()));
    }

    // ---- the wave simulation (height field on a HX x HY grid over the whole screen): h_tt = c^2 * laplacian(h) - damping * h_t, plus a
    // soft spring that holds a dent at the centre while it is pressed (depth) and lets go on release. Edges soak waves up (sponge).
    static constexpr int HX = 192, HY = 108;
    static constexpr float WAVE_C2 = 230.0f * 230.0f, GAMMA = 3.2f, KDRIVE = 1200.0f, SUBSTEP = 1.0f / 480.0f;
    void initSim() {
        ht_.assign((size_t)HX * HY, 0.0f); hv_.assign((size_t)HX * HY, 0.0f); gauss_.assign((size_t)HX * HY, 0.0f); sponge_.assign((size_t)HX * HY, GAMMA);
        const float cx = (HX - 1) * 0.5f, cy = (HY - 1) * 0.5f, sig = 0.11f * HY;
        for (int y = 0; y < HY; ++y) for (int x = 0; x < HX; ++x) {
            const float r2 = (x - cx) * (x - cx) + (y - cy) * (y - cy), e = (float)std::min(std::min(x, HX - 1 - x), std::min(y, HY - 1 - y));
            const float k = std::clamp(1.0f - e / 24.0f, 0.0f, 1.0f);
            const float g = std::exp(-r2 / (2 * sig * sig)); gauss_[(size_t)y * HX + x] = g;
            // wide soft edges soak the waves up (no bouncing back), and the dent at the centre is critically damped (2*sqrt(k)): no jelly
            sponge_[(size_t)y * HX + x] = GAMMA + 80.0f * k * k + 2.0f * std::sqrt(KDRIVE) * g;
        }
    }
    void stepSim(float dep, float dt) {
        if (ht_.empty()) return;
        dt = std::clamp(dt, 0.0f, 0.05f); if (dt <= 0) return;
        const int n = std::max(1, (int)std::ceil(dt / SUBSTEP)); const float ds = dt / n;
        for (int s = 0; s < n; ++s) {
            for (int y = 1; y < HY - 1; ++y) for (int x = 1; x < HX - 1; ++x) {
                const size_t i = (size_t)y * HX + x;
                const float lap = ht_[i - 1] + ht_[i + 1] + ht_[i - HX] + ht_[i + HX] - 4 * ht_[i];
                hv_[i] += (WAVE_C2 * lap - sponge_[i] * hv_[i] + KDRIVE * gauss_[i] * (-dep * gauss_[i] - ht_[i])) * ds;
            }
            for (int y = 1; y < HY - 1; ++y) for (int x = 1; x < HX - 1; ++x) { const size_t i = (size_t)y * HX + x; ht_[i] += hv_[i] * ds; }
        }
    }
    void upload() {
        if (!ctx_ || !hTex_) return;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(hTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
        for (int y = 0; y < HY; ++y) std::memcpy((char*)m.pData + (size_t)y * m.RowPitch, &ht_[(size_t)y * HX], HX * sizeof(float));
        ctx_->Unmap(hTex_.Get(), 0);
    }

    void draw(float depth) {
        if (!ctx_) return;
        ID3D11RenderTargetView* rt = rtv_.Get();
        ctx_->OMSetRenderTargets(1, &rt, nullptr);
        D3D11_VIEWPORT vp{ 0, 0, (float)w_, (float)h_, 0, 1 }; ctx_->RSSetViewports(1, &vp);
        UINT stride = 8, off = 0; ID3D11Buffer* vb = vb_.Get();
        ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx_->IASetIndexBuffer(ib_.Get(), DXGI_FORMAT_R16_UINT, 0);
        ctx_->IASetInputLayout(layout_.Get());
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0); ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ID3D11Buffer* cb = cb_.Get(); ctx_->VSSetConstantBuffers(0, 1, &cb); ctx_->PSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* sv[2] = { srv_.Get(), hSrv_.Get() }; ctx_->PSSetShaderResources(0, 2, sv);
        ID3D11SamplerState* ss = samp_.Get(); ctx_->PSSetSamplers(0, 1, &ss);
        const float bf[4] = { 0, 0, 0, 0 };
        const float P[8] = { depth, (float)w_ / (float)h_, 0, 0, 1.0f / HX, 1.0f / HY, 0, 0 };
        ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, P, 0, 0);
        ctx_->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);
        ctx_->DrawIndexed(indexCount_, 0, 0);
        sc_->Present(0, 0);
    }

    HWND hwnd_ = nullptr; int w_ = 0, h_ = 0; double t0_ = 0; UINT indexCount_ = 0;
    Com<ID3D11Device> dev_; Com<ID3D11DeviceContext> ctx_; Com<IDXGISwapChain> sc_; Com<ID3D11RenderTargetView> rtv_;
    Com<ID3D11Texture2D> tex_; Com<ID3D11ShaderResourceView> srv_; Com<ID3D11Buffer> vb_, ib_, cb_;
    Com<ID3D11Texture2D> hTex_; Com<ID3D11ShaderResourceView> hSrv_; Com<ID3D11BlendState> blend_;
    std::vector<float> ht_, hv_, gauss_, sponge_; double lastT_ = 0;
    Com<ID3D11VertexShader> vs_; Com<ID3D11PixelShader> ps_; Com<ID3D11InputLayout> layout_; Com<ID3D11SamplerState> samp_;
};
