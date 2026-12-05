// NotificationMonitor.cpp -- see NotificationMonitor.h for the big picture.
#include "NotificationMonitor.h"
#include "ToastXml.h"
#include "AnimVal.h"
#include "Constants.h"

#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <winhttp.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <set>
#include <map>
#include <tlhelp32.h>

using Microsoft::WRL::ComPtr;

namespace {

// ---------------------------------------------------------------- small helpers
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)std::max(n, 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)std::max(n, 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

void logLine(const std::wstring& msg) {
    // Diagnostics for "why don't I see my notifications": %TEMP%\notch_notif.log. Capped so it can never grow forever.
    static std::atomic<int> count{0};
    if (count.fetch_add(1) > 300) return;
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return;
    std::wstring path = std::wstring(tmp) + L"notch_notif.log";
    FILE* f = nullptr;
    _wfopen_s(&f, path.c_str(), L"a, ccs=UTF-8");
    if (f) { fwprintf(f, L"[%.1f] %s\n", now_seconds(), msg.c_str()); fclose(f); }
}

std::wstring envVar(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (!n || n >= sizeof(buf) / sizeof(buf[0])) return {};
    return std::wstring(buf, n);
}

std::atomic<uint64_t> g_imageUid{1};

// ---------------------------------------------------------------- pictures
// Any WIC frame -> center-cropped square, scaled to `outSize`, premultiplied BGRA.
std::shared_ptr<ImageData> decodeFrame(IWICImagingFactory* wic, IWICBitmapDecoder* dec, UINT outSize) {
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, frame.GetAddressOf()))) return nullptr;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 8192 || h > 8192) return nullptr;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.GetAddressOf()))) return nullptr;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom))) return nullptr;
    UINT side = std::min(w, h);
    WICRect rc{ (INT)((w - side) / 2), (INT)((h - side) / 2), (INT)side, (INT)side };
    ComPtr<IWICBitmapClipper> clip;
    if (FAILED(wic->CreateBitmapClipper(clip.GetAddressOf())) || FAILED(clip->Initialize(conv.Get(), &rc))) return nullptr;
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.GetAddressOf())) ||
        FAILED(scaler->Initialize(clip.Get(), outSize, outSize, WICBitmapInterpolationModeFant))) return nullptr;
    auto img = std::make_shared<ImageData>();
    img->uid = g_imageUid++;
    img->w = img->h = (int)outSize;
    img->bgra.resize((size_t)outSize * outSize * 4);
    if (FAILED(scaler->CopyPixels(nullptr, outSize * 4, (UINT)img->bgra.size(), img->bgra.data()))) return nullptr;
    return img;
}

std::shared_ptr<ImageData> loadImageFile(IWICImagingFactory* wic, const std::wstring& path, UINT outSize) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return nullptr;
    if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return nullptr;
    if (fa.nFileSizeHigh != 0 || fa.nFileSizeLow > 8u * 1024 * 1024) return nullptr;
    for (int attempt = 0; attempt < 3; ++attempt) {          // the app may still be writing the temp file
        ComPtr<IWICBitmapDecoder> dec;
        if (SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                      dec.GetAddressOf()))) {
            if (auto img = decodeFrame(wic, dec.Get(), outSize)) return img;
        }
        Sleep(70);
    }
    return nullptr;
}

// Short, bounded download (2.5 s per phase, 4 MB max) -- an avatar that is slow to arrive is
// simply skipped; the popup falls back to the initial-letter circle.
bool httpGet(const std::wstring& url, std::vector<uint8_t>& out) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 2048;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return false;
    std::wstring objectName = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength && uc.lpszExtraInfo) objectName += std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    HINTERNET ses = WinHttpOpen(L"NotchOverlay/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, 2500, 2500, 2500, 2500);
    bool ok = false;
    HINTERNET con = WinHttpConnect(ses, std::wstring(uc.lpszHostName, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", objectName.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz,
                            WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                if (out.size() + avail > 4u * 1024 * 1024) { ok = false; break; }
                size_t at = out.size();
                out.resize(at + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, out.data() + at, avail, &got)) { ok = false; break; }
                out.resize(at + got);
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok && !out.empty();
}

std::shared_ptr<ImageData> loadImageHttp(IWICImagingFactory* wic, const std::wstring& url, UINT outSize) {
    std::vector<uint8_t> bytes;
    if (!httpGet(url, bytes)) return nullptr;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes.data(), (UINT)bytes.size()));
    if (!stream) return nullptr;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, dec.GetAddressOf()))) return nullptr;
    return decodeFrame(wic, dec.Get(), outSize);
}

std::shared_ptr<ImageData> imageFromHBitmap(HBITMAP hb) {
    BITMAP bm{};
    if (!GetObjectW(hb, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 || bm.bmWidth > 1024 || bm.bmHeight > 1024) return nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    auto img = std::make_shared<ImageData>();
    img->w = bm.bmWidth; img->h = bm.bmHeight;
    img->bgra.resize((size_t)img->w * img->h * 4);
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, hb, 0, (UINT)img->h, img->bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != img->h) return nullptr;
    // The shell hands back either premultiplied alpha, straight alpha, or no alpha at all. Sort it out.
    int maxAlpha = 0, maxOver = 0;
    for (size_t i = 0; i < img->bgra.size(); i += 4) {
        int a = img->bgra[i + 3];
        int c = std::max({ (int)img->bgra[i], (int)img->bgra[i + 1], (int)img->bgra[i + 2] });
        maxAlpha = std::max(maxAlpha, a);
        maxOver = std::max(maxOver, c - a);
    }
    if (maxAlpha == 0) {                                       // no alpha channel: opaque
        for (size_t i = 3; i < img->bgra.size(); i += 4) img->bgra[i] = 255;
    } else if (maxOver > 2) {                                  // straight alpha: premultiply
        for (size_t i = 0; i < img->bgra.size(); i += 4) {
            int a = img->bgra[i + 3];
            for (int k = 0; k < 3; ++k) img->bgra[i + k] = (uint8_t)(img->bgra[i + k] * a / 255);
        }
    }
    img->uid = g_imageUid++;
    return img;
}

// ---------------------------------------------------------------- the app behind a toast
struct AppInfo { std::wstring name; std::shared_ptr<const ImageData> icon; };

// Anything in the Start menu's "All apps" (classic installs like Discord and packaged/Store apps
// like WhatsApp alike) can be addressed as shell:AppsFolder\<AUMID>: that gives its display name and icon.
AppInfo loadAppInfo(const std::wstring& aumid) {
    AppInfo a;
    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromParsingName((L"shell:AppsFolder\\" + aumid).c_str(), nullptr, IID_PPV_ARGS(item.GetAddressOf())))) return a;
    PWSTR nm = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &nm)) && nm) { a.name = nm; CoTaskMemFree(nm); }
    ComPtr<IShellItemImageFactory> fac;
    if (SUCCEEDED(item.As(&fac))) {
        HBITMAP hb = nullptr;
        SIZE sz{ 96, 96 };
        if (SUCCEEDED(fac->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_ICONONLY, &hb)) && hb) {
            a.icon = imageFromHBitmap(hb);
            DeleteObject(hb);
        }
    }
    return a;
}

// ---------------------------------------------------------------- the notification database
// winsqlite3.dll ships with Windows 10+; loaded by name so there is no SQLite header or library to
// build against (and the project still links on toolchains without one).
struct Sqlite {
    HMODULE mod = nullptr;
    int (*open_v2)(const char*, void**, int, const char*) = nullptr;
    int (*prepare_v2)(void*, const char*, int, void**, const char**) = nullptr;
    int (*step)(void*) = nullptr;
    long long (*column_int64)(void*, int) = nullptr;
    const void* (*column_blob)(void*, int) = nullptr;
    int (*column_bytes)(void*, int) = nullptr;
    const unsigned char* (*column_text)(void*, int) = nullptr;
    int (*finalize)(void*) = nullptr;
    int (*close)(void*) = nullptr;

    bool load() {
        if (mod) return true;
        mod = LoadLibraryW(L"winsqlite3.dll");
        if (!mod) return false;
#define BIND(name) name = reinterpret_cast<decltype(name)>(reinterpret_cast<void*>(GetProcAddress(mod, "sqlite3_" #name)))
        BIND(open_v2); BIND(prepare_v2); BIND(step); BIND(column_int64); BIND(column_blob);
        BIND(column_bytes); BIND(column_text); BIND(finalize); BIND(close);
#undef BIND
        if (!open_v2 || !prepare_v2 || !step || !column_int64 || !column_blob || !column_bytes || !column_text || !finalize || !close) {
            FreeLibrary(mod); mod = nullptr; return false;
        }
        return true;
    }
};

struct Row {
    long long id = 0, arrival = 0;
    std::string payload;   // toast XML, UTF-8
    std::string aumid;     // owning app's id (may be empty)
};

struct FileSig {
    unsigned long long size = 0; FILETIME mt{}; bool exists = false;
    bool operator==(const FileSig& o) const {
        return exists == o.exists && size == o.size && mt.dwLowDateTime == o.mt.dwLowDateTime && mt.dwHighDateTime == o.mt.dwHighDateTime;
    }
};
FileSig sigOf(const std::wstring& p) {
    FileSig s;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa)) {
        s.exists = true; s.mt = fa.ftLastWriteTime;
        s.size = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    }
    return s;
}

// The OS keeps the database open (WAL mode), so read it from a private copy. Full sharing flags let
// us open it while the notification service has it.
bool copyShared(const std::wstring& from, const std::wstring& to) {
    HANDLE in = CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    HANDLE out = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) { CloseHandle(in); return false; }
    std::vector<char> buf(256 * 1024);
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in, buf.data(), (DWORD)buf.size(), &got, nullptr)) { ok = false; break; }
        if (got == 0) break;
        DWORD put = 0;
        if (!WriteFile(out, buf.data(), got, &put, nullptr) || put != got) { ok = false; break; }
    }
    CloseHandle(in); CloseHandle(out);
    return ok;
}

class NotifDb {
public:
    bool available() { return sql_.load(); }

    // Returns false if the database could not be read at all. `changed` is false when nothing was
    // written since the last successful read (rows is then left empty and nothing was copied).
    bool read(std::vector<Row>& rows, bool& changed) {
        changed = false;
        if (!sql_.load()) return false;
        if (srcDb_.empty()) {
            std::wstring la = envVar(L"LOCALAPPDATA");
            if (la.empty()) return false;
            srcDb_ = la + L"\\Microsoft\\Windows\\Notifications\\wpndatabase.db";
            srcWal_ = srcDb_ + L"-wal";
            wchar_t tmp[MAX_PATH];
            DWORD n = GetTempPathW(MAX_PATH, tmp);
            if (!n || n >= MAX_PATH) return false;
            std::wstring dir = std::wstring(tmp) + L"notch_wpn";
            CreateDirectoryW(dir.c_str(), nullptr);
            dstDb_ = dir + L"\\wpn.db"; dstWal_ = dstDb_ + L"-wal"; dstShm_ = dstDb_ + L"-shm";
        }
        FileSig d = sigOf(srcDb_), w = sigOf(srcWal_);
        if (!d.exists) return false;
        if (haveSig_ && d == lastDb_ && w == lastWal_) return true;   // nothing new

        DeleteFileW(dstShm_.c_str());
        DeleteFileW(dstWal_.c_str());
        if (!copyShared(srcDb_, dstDb_)) return false;
        if (w.exists) copyShared(srcWal_, dstWal_);                   // recent rows live in the -wal file
        rows.clear();
        if (!query(rows)) return false;
        lastDb_ = d; lastWal_ = w; haveSig_ = true;
        changed = true;
        return true;
    }

private:
    bool query(std::vector<Row>& rows) {
        std::string path = narrow(dstDb_);
        void* db = nullptr;
        if (sql_.open_v2(path.c_str(), &db, 2 /*READWRITE: needs to build its own -shm*/, nullptr) != 0) {
            if (db) sql_.close(db);
            db = nullptr;
            if (sql_.open_v2(path.c_str(), &db, 1 /*READONLY*/, nullptr) != 0) { if (db) sql_.close(db); return false; }
        }
        static const char* withHandler =
            "SELECT n.Id, n.ArrivalTime, n.Payload, h.PrimaryId FROM Notification n "
            "LEFT JOIN NotificationHandler h ON h.RecordId = n.HandlerId ORDER BY n.Id DESC LIMIT 80";
        static const char* plain = "SELECT Id, ArrivalTime, Payload, NULL FROM Notification ORDER BY Id DESC LIMIT 80";
        void* st = nullptr;
        if (sql_.prepare_v2(db, withHandler, -1, &st, nullptr) != 0) {
            if (st) { sql_.finalize(st); st = nullptr; }
            logLine(L"handler join failed, falling back to plain query (app ids unavailable)");
            if (sql_.prepare_v2(db, plain, -1, &st, nullptr) != 0) { if (st) sql_.finalize(st); sql_.close(db); return false; }
        }
        while (sql_.step(st) == 100 /*SQLITE_ROW*/) {
            Row r;
            r.id = sql_.column_int64(st, 0);
            r.arrival = sql_.column_int64(st, 1);
            const void* blob = sql_.column_blob(st, 2);
            int bytes = sql_.column_bytes(st, 2);
            if (blob && bytes > 0 && bytes < 512 * 1024) r.payload = payloadToUtf8(static_cast<const unsigned char*>(blob), bytes);
            if (const unsigned char* t = sql_.column_text(st, 3)) r.aumid = reinterpret_cast<const char*>(t);
            rows.push_back(std::move(r));
        }
        sql_.finalize(st);
        sql_.close(db);
        return true;
    }

    static std::string payloadToUtf8(const unsigned char* p, int n) {
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE)                     // UTF-16LE with BOM
            return narrow(std::wstring(reinterpret_cast<const wchar_t*>(p + 2), (size_t)(n - 2) / 2));
        return std::string(reinterpret_cast<const char*>(p), (size_t)n);
    }

    Sqlite sql_;
    std::wstring srcDb_, srcWal_, dstDb_, dstWal_, dstShm_;
    FileSig lastDb_, lastWal_;
    bool haveSig_ = false;
};

bool looksLikeFileTime(long long v) { return v > 100000000000000000LL; } // ~year 1917+, in 100ns ticks

} // namespace


// ---------------------------------------------------------------- icon for the app that is playing media
namespace {
std::wstring exePathOfRunning(const std::wstring& exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return L"";
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
    std::wstring out;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && out.empty(); ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, exeName.c_str()) != 0) continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
            wchar_t buf[MAX_PATH * 2]; DWORD n = (DWORD)std::size(buf);
            if (QueryFullProcessImageNameW(h, 0, buf, &n)) out.assign(buf, n);
            CloseHandle(h);
        }
    }
    CloseHandle(snap);
    return out;
}
std::shared_ptr<const ImageData> iconFromShellItem(IShellItem* item) {
    ComPtr<IShellItemImageFactory> fac;
    if (FAILED(item->QueryInterface(IID_PPV_ARGS(fac.GetAddressOf())))) return nullptr;
    HBITMAP hb = nullptr; SIZE sz{ 96, 96 };
    if (FAILED(fac->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_ICONONLY, &hb)) || !hb) return nullptr;
    auto img = imageFromHBitmap(hb);
    DeleteObject(hb);
    return img;
}
} // namespace

std::shared_ptr<const ImageData> loadAppIconForAppId(const std::wstring& appId) {
    if (appId.empty()) return nullptr;
    ComPtr<IShellItem> item;
    // 1. Start-menu / Store apps: shell:AppsFolder\<AUMID>
    if (SUCCEEDED(SHCreateItemFromParsingName((L"shell:AppsFolder\\" + appId).c_str(), nullptr, IID_PPV_ARGS(item.GetAddressOf()))))
        if (auto img = iconFromShellItem(item.Get())) return img;
    // 2. "Spotify.exe" style ids: the icon of the running executable
    std::wstring exe = appId;
    size_t bang = exe.find(L'!'); if (bang != std::wstring::npos) exe.resize(bang);
    if (exe.size() > 4 && _wcsicmp(exe.c_str() + exe.size() - 4, L".exe") == 0) {
        std::wstring path = exePathOfRunning(exe);
        item.Reset();
        if (!path.empty() && SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.GetAddressOf()))))
            return iconFromShellItem(item.Get());
    }
    return nullptr;
}


// ---------------------------------------------------------------- clicking a notification
namespace {

// {45BA127D-10A8-46EA-8AB7-56EA9078943C}, spelled out so it links on toolchains that don't export it
const CLSID kClsidApplicationActivationManager =
    { 0x45BA127D, 0x10A8, 0x46EA, { 0x8A, 0xB7, 0x56, 0xEA, 0x90, 0x78, 0x94, 0x3C } };

std::wstring lowerNoSpaces(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) if (c != L' ') o.push_back((wchar_t)std::towlower(c));
    return o;
}

// "C:\...\Discord.exe" -> "Discord"
std::wstring exeBaseOfPid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH * 2];
    DWORD n = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
        std::wstring p(buf, n);
        size_t sl = p.find_last_of(L"\\/");
        if (sl != std::wstring::npos) p = p.substr(sl + 1);
        size_t dot = p.find_last_of(L'.');
        if (dot != std::wstring::npos) p.resize(dot);
        out = p;
    }
    CloseHandle(h);
    return out;
}

bool windowBelongs(HWND w, const std::wstring& appName) {
    const std::wstring want = lowerNoSpaces(appName);
    if (want.size() < 3) return false;                       // too vague to match anything safely
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    const std::wstring exe = lowerNoSpaces(exeBaseOfPid(pid));
    if (!exe.empty() && exe.find(want) != std::wstring::npos) return true;   // Discord.exe, brave.exe, WhatsApp.exe...
    if (exe == L"applicationframehost") {                    // UWP apps live in a frame host: only the title tells them apart
        wchar_t t[256] = {};
        int n = GetWindowTextW(w, t, 256);
        if (n > 0 && lowerNoSpaces(std::wstring(t, (size_t)n)).find(want) != std::wstring::npos) return true;
    }
    return false;
}

bool windowCloaked(HWND w) {                                 // on another virtual desktop / suspended UWP frame
    static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static Fn fn = dwm ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmGetWindowAttribute"))) : nullptr;
    if (!fn) return false;
    DWORD cloaked = 0;
    return SUCCEEDED(fn(w, 14 /*DWMWA_CLOAKED*/, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

struct FindCtx { const std::wstring* name; HWND found; };

BOOL CALLBACK findAppWindow(HWND w, LPARAM lp) {             // EnumWindows walks top-to-bottom in Z order: first hit = most recently used
    auto* c = reinterpret_cast<FindCtx*>(lp);
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    if (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    if (GetWindowTextLengthW(w) == 0 || windowCloaked(w)) return TRUE;
    if (!windowBelongs(w, *c->name)) return TRUE;
    c->found = w;
    return FALSE;
}

bool bringToFront(HWND w) {
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    AllowSetForegroundWindow(ASFW_ANY);
    bool ok = SetForegroundWindow(w) != 0;
    if (!ok) {                                               // last resort: borrow the foreground thread's input state
        HWND fg = GetForegroundWindow();
        DWORD ft = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
        if (ft && ft != me && AttachThreadInput(me, ft, TRUE)) {
            BringWindowToTop(w);
            ok = SetForegroundWindow(w) != 0;
            AttachThreadInput(me, ft, FALSE);
        }
    }
    return ok || GetForegroundWindow() == w;
}

// The toast's root `launch="..."` attribute, entity-decoded. Apps put their "open this conversation"
// payload here; a packaged app receives it as launch arguments. Never used to build a command line.
std::string xmlUnescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { o.push_back(s[i]); continue; }
        size_t semi = s.find(';', i);
        if (semi == std::string::npos || semi - i > 10) { o.push_back('&'); continue; }
        std::string ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") o.push_back('&');
        else if (ent == "lt") o.push_back('<');
        else if (ent == "gt") o.push_back('>');
        else if (ent == "quot") o.push_back('"');
        else if (ent == "apos") o.push_back('\'');
        else if (!ent.empty() && ent[0] == '#') {
            unsigned long cp = 0;
            try { cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? std::stoul(ent.substr(2), nullptr, 16) : std::stoul(ent.substr(1)); }
            catch (...) { o.push_back('&'); continue; }
            if (cp < 0x80) o.push_back((char)cp);
            else if (cp < 0x800) { o.push_back((char)(0xC0 | (cp >> 6))); o.push_back((char)(0x80 | (cp & 0x3F))); }
            else if (cp < 0x10000) { o.push_back((char)(0xE0 | (cp >> 12))); o.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); o.push_back((char)(0x80 | (cp & 0x3F))); }
            else if (cp <= 0x10FFFF) { o.push_back((char)(0xF0 | (cp >> 18))); o.push_back((char)(0x80 | ((cp >> 12) & 0x3F))); o.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); o.push_back((char)(0x80 | (cp & 0x3F))); }
        } else { o.push_back('&'); continue; }
        i = semi;
    }
    return o;
}

std::string extractToastLaunch(const std::string& xml) {
    size_t t = xml.find("<toast");
    if (t == std::string::npos) return {};
    size_t end = xml.find('>', t);
    if (end == std::string::npos) return {};
    size_t at = t;
    for (;;) {
        at = xml.find("launch=", at + 1);
        if (at == std::string::npos || at >= end) return {};
        if (at > 0 && (xml[at - 1] == ' ' || xml[at - 1] == '\t' || xml[at - 1] == '\n' || xml[at - 1] == '\r')) break;  // not "xlaunch="
    }
    size_t q = at + 7;
    if (q >= end || (xml[q] != '"' && xml[q] != '\'')) return {};
    size_t close = xml.find(xml[q], q + 1);
    if (close == std::string::npos || close > end) return {};
    std::string v = xmlUnescape(xml.substr(q + 1, close - q - 1));
    if (v.empty() || v.size() > 2000) return {};
    for (unsigned char c : v) if (c < 0x20) return {};
    return v;
}

} // namespace

bool NotificationMonitor::windowBelongsTo(HWND w, const std::wstring& appName) {
    return w && windowBelongs(w, appName);
}

bool NotificationMonitor::focusApp(const std::wstring& appName) {
    if (appName.empty()) return false;
    FindCtx c{ &appName, nullptr };
    EnumWindows(findAppWindow, reinterpret_cast<LPARAM>(&c));
    return c.found && bringToFront(c.found);
}

// ---------------------------------------------------------------------------------------------
bool NotificationMonitor::start() {
    running_ = true;
    thread_ = std::thread([this] { threadMain(); });
    return true;
}

void NotificationMonitor::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

bool NotificationMonitor::pop(NotifEvent& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

void NotificationMonitor::activate(const NotifEvent& ev) {
    // Never builds a command line: only ShellExecute on a validated URI or app id, or COM activation.
    // We are running because the user just clicked our window, which is what entitles this process to
    // pull another app to the foreground -- and to hand that right on to the app we launch.
    AllowSetForegroundWindow(ASFW_ANY);

    const bool haveAumid = !ev.aumid.empty() && toastxml::validAumid(narrow(ev.aumid));
    const bool focused = focusApp(ev.appName);
    const std::wstring uri = widen(ev.launchUri);
    const std::wstring aumid = haveAumid ? ev.aumid : std::wstring();
    const std::wstring args = ev.launchArgs;
    logLine(L"click: app=" + ev.appName + L" aumid=" + ev.aumid + L" focusedWindow=" + (focused ? L"yes" : L"no") +
            L" uri=" + (uri.empty() ? L"(none)" : uri.substr(0, 80)) + L" launchArgs=" + (args.empty() ? L"(none)" : L"yes"));
    if (uri.empty() && aumid.empty()) return;                // nothing else we can address (e.g. the test popup)

    std::thread([uri, aumid, args, focused] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool done = false;
        if (!uri.empty()) {
            HINSTANCE r = ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            done = (INT_PTR)r > 32;
            logLine(std::wstring(L"click: protocol link ") + (done ? L"opened" : L"FAILED"));
        }
        if (!done && !aumid.empty() && aumid.find(L'!') != std::wstring::npos) {   // packaged app: "<family>!<app id>"
            ComPtr<IApplicationActivationManager> aam;
            HRESULT hr = CoCreateInstance(kClsidApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(aam.GetAddressOf()));
            if (SUCCEEDED(hr)) {
                CoAllowSetForegroundWindow(aam.Get(), nullptr);
                DWORD pid = 0;
                hr = aam->ActivateApplication(aumid.c_str(), args.empty() ? nullptr : args.c_str(), AO_NONE, &pid);
            }
            done = SUCCEEDED(hr);
            logLine(L"click: packaged-app activation hr=" + std::to_wstring((long)hr));
        }
        if (!done && !focused && !aumid.empty()) {           // classic app with no visible window (closed to the tray)
            HINSTANCE r = ShellExecuteW(nullptr, L"open", (L"shell:AppsFolder\\" + aumid).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            logLine(std::wstring(L"click: app launch ") + ((INT_PTR)r > 32 ? L"ok" : L"FAILED"));
        }
        CoUninitialize();
    }).detach();
}

void NotificationMonitor::threadMain() {
    // STA: the shell item / icon APIs used for app icons expect it. No message pump is needed (nothing here is async).
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()));
    if (!wic) logLine(L"WIC factory unavailable: avatars disabled");

    const std::string localAppData = narrow(envVar(L"LOCALAPPDATA"));
    NotifDb db;
    if (!db.available()) logLine(L"winsqlite3.dll not found: notifications disabled");

    std::set<std::pair<long long, long long>> seen;   // (Id, ArrivalTime): row ids can be reused after a dismiss, the pair can't
    bool baselined = false, loggedReadFail = false;
    std::map<std::wstring, AppInfo> apps;
    std::string lastKey; double lastKeyAt = 0.0;

    while (running_) {
        std::vector<Row> rows;
        bool changed = false;
        bool ok = db.available() && db.read(rows, changed);
        if (!ok && !loggedReadFail) { loggedReadFail = true; logLine(L"could not read the notification database (will keep retrying)"); }
        if (ok && changed) {
            loggedReadFail = false;
            if (!baselined) {
                // Everything already in Action Center at startup is old news.
                for (const auto& r : rows) seen.insert({ r.id, r.arrival });
                baselined = true;
                logLine(L"baseline taken, " + std::to_wstring(rows.size()) + L" existing notifications ignored");
            } else {
                std::vector<const Row*> fresh;
                for (const auto& r : rows) if (seen.insert({ r.id, r.arrival }).second) fresh.push_back(&r);
                std::sort(fresh.begin(), fresh.end(), [](const Row* a, const Row* b) { return a->arrival != b->arrival ? a->arrival < b->arrival : a->id < b->id; });
                if (seen.size() > 6000) { seen.clear(); for (const auto& r : rows) seen.insert({ r.id, r.arrival }); }

                FILETIME nowFt; GetSystemTimeAsFileTime(&nowFt);
                long long nowTicks = ((long long)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime;

                for (const Row* r : fresh) {
                    if (!running_) break;
                    // A row that slid into the 80-row window (because newer ones were dismissed) is not a new arrival.
                    if (looksLikeFileTime(r->arrival) && nowTicks - r->arrival > 60LL * 10000000LL) continue;
                    toastxml::Toast toast = toastxml::parse(r->payload);
                    if (!toast.ok) continue; // tile / badge / raw payloads

                    toastxml::Message msg = toastxml::pickMessage(toast);
                    NotifEvent ev;
                    ev.rowId = (uint64_t)r->id;
                    ev.title = widen(msg.title);
                    ev.body = widen(msg.body);
                    if (toastxml::validAumid(r->aumid)) ev.aumid = widen(r->aumid);
                    std::string uri;
                    if (toastxml::safeProtocolLaunch(toast, &uri)) ev.launchUri = uri;
                    ev.launchArgs = widen(extractToastLaunch(r->payload));

                    if (!ev.aumid.empty()) {
                        auto it = apps.find(ev.aumid);
                        if (it == apps.end()) it = apps.emplace(ev.aumid, loadAppInfo(ev.aumid)).first;
                        ev.appName = it->second.name;
                        ev.appIcon = it->second.icon;
                    }
                    if (ev.title.empty() && !ev.appName.empty()) ev.title = ev.appName;
                    if (ev.title.empty() && ev.body.empty()) continue;

                    // Same app + same text within 3 s is an update to the same toast, not a new message.
                    std::string key = r->aumid + "\x1f" + msg.title + "\x1f" + msg.body;
                    double t = now_seconds();
                    if (key == lastKey && t - lastKeyAt < 3.0) continue;
                    lastKey = key; lastKeyAt = t;

                    std::string src = toastxml::pickAvatarSrc(toast);
                    toastxml::SrcRef ref = toastxml::resolveImageSrc(src, r->aumid, localAppData);
                    if (wic && ref.kind == toastxml::SrcKind::File) ev.avatar = loadImageFile(wic.Get(), widen(ref.value), 96);
                    else if (wic && ref.kind == toastxml::SrcKind::Http) ev.avatar = loadImageHttp(wic.Get(), widen(ref.value), 96);
                    if (!src.empty() && !ev.avatar) logLine(L"avatar could not be loaded for " + ev.aumid + L": " + widen(src.substr(0, 160)));

                    ev.receivedAt = now_seconds();
                    logLine(L"new: [" + ev.aumid + L"] " + ev.title + L" | " + ev.body.substr(0, 60) + (ev.avatar ? L" (avatar)" : L""));
                    std::lock_guard<std::mutex> lock(mutex_);
                    queue_.push_back(std::move(ev));
                    if (queue_.size() > 32) queue_.pop_front();
                }
            }
        }
        for (int i = 0; i < 8 && running_; ++i) Sleep(50); // ~0.4 s poll, still quick to stop
    }
    CoUninitialize();
}
