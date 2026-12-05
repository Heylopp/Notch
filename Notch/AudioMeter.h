#pragma once
// AudioMeter.h -- live voice levels for the call pill, read from Windows Core Audio (no audio code of our own).
//   output(): the loudest audio session that belongs to Notch's own process tree = the hidden WebView2 playing Claude's voice
//   mic():    the default microphone's level (every app's input, which in practice is you)
// Peak values are linear 0..1; AudioLevelMath.h shapes them. UI thread only. Cheap per frame (two GetPeakValue calls); the session
// list is rebuilt about once a second, because the audio process starts and stops with the call.
// Not compiled by me (no Windows toolchain); if COM or a device is missing, ok() stays false and the pill falls back to its own motion.
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <map>
#include <vector>

namespace audiometer {

using Microsoft::WRL::ComPtr;

class Meter {
public:
    void poll(double now) {
        if (now >= nextRefresh_) { refresh(); nextRefresh_ = now + 1.0; }
        float o = 0.0f, m = 0.0f;
        for (auto& s : sessions_) { float p = 0.0f; if (s && SUCCEEDED(s->GetPeakValue(&p))) o = o > p ? o : p; }
        if (micMeter_) { float p = 0.0f; if (SUCCEEDED(micMeter_->GetPeakValue(&p))) m = p; }
        out_ = o; mic_ = m;
    }
    float output() const { return out_; }
    float mic() const { return mic_; }
    bool ok() const { return ok_; }              // an audio session of ours exists (Windows creates it when Claude's voice starts playing)
    bool micOk() const { return micMeter_ != nullptr; }
    void reset() { sessions_.clear(); micMeter_.Reset(); out_ = mic_ = 0.0f; ok_ = false; nextRefresh_ = 0.0; }

private:
    // pid -> parent pid for every process (one snapshot per refresh)
    static std::map<DWORD, DWORD> parents() {
        std::map<DWORD, DWORD> m;
        HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (h == INVALID_HANDLE_VALUE) return m;
        PROCESSENTRY32W e{}; e.dwSize = sizeof(e);
        for (BOOL ok = Process32FirstW(h, &e); ok; ok = Process32NextW(h, &e)) m[e.th32ProcessID] = e.th32ParentProcessID;
        CloseHandle(h);
        return m;
    }
    static bool descendantOfUs(DWORD pid, const std::map<DWORD, DWORD>& par) {
        const DWORD me = GetCurrentProcessId();
        for (int depth = 0; depth < 8 && pid; ++depth) {           // audio service -> browser process -> Notch.exe
            if (pid == me) return true;
            auto it = par.find(pid);
            if (it == par.end()) return false;
            pid = it->second;
        }
        return false;
    }
    bool ensureEnumerator() {
        if (en_) return true;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(en_.GetAddressOf()));
        if (hr == CO_E_NOTINITIALIZED) {                            // this thread never initialised COM: do it (apartment, like the rest of the UI)
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(en_.GetAddressOf()));
        }
        return SUCCEEDED(hr) && en_;
    }
    void refresh() {
        sessions_.clear(); micMeter_.Reset(); ok_ = false;
        if (!ensureEnumerator()) return;
        ComPtr<IMMDevice> out;
        if (SUCCEEDED(en_->GetDefaultAudioEndpoint(eRender, eMultimedia, out.GetAddressOf())) && out) {
            ComPtr<IAudioSessionManager2> mgr;
            ComPtr<IAudioSessionEnumerator> list;
            int n = 0;
            if (SUCCEEDED(out->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)mgr.GetAddressOf())) && mgr &&
                SUCCEEDED(mgr->GetSessionEnumerator(list.GetAddressOf())) && list && SUCCEEDED(list->GetCount(&n))) {
                const auto par = parents();
                for (int i = 0; i < n; ++i) {
                    ComPtr<IAudioSessionControl> ctl;
                    ComPtr<IAudioSessionControl2> ctl2;
                    ComPtr<IAudioMeterInformation> meter;
                    DWORD pid = 0;
                    if (FAILED(list->GetSession(i, ctl.GetAddressOf())) || !ctl) continue;
                    if (FAILED(ctl.As(&ctl2)) || FAILED(ctl2->GetProcessId(&pid)) || !pid) continue;
                    if (!descendantOfUs(pid, par)) continue;
                    if (SUCCEEDED(ctl.As(&meter)) && meter) sessions_.push_back(meter);
                }
            }
        }
        ok_ = !sessions_.empty();
        ComPtr<IMMDevice> in;
        if (SUCCEEDED(en_->GetDefaultAudioEndpoint(eCapture, eCommunications, in.GetAddressOf())) && in)
            in->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, (void**)micMeter_.GetAddressOf());
    }

    ComPtr<IMMDeviceEnumerator> en_;
    std::vector<ComPtr<IAudioMeterInformation>> sessions_;
    ComPtr<IAudioMeterInformation> micMeter_;
    double nextRefresh_ = 0.0;
    float out_ = 0.0f, mic_ = 0.0f;
    bool ok_ = false;
};

} // namespace audiometer
