#include "Tray.h"
#include "Constants.h"
#include <shlobj.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <algorithm>
#include <map>

namespace {
std::wstring exeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring s(buf);
    size_t pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}
std::map<std::wstring, HICON>& iconCache() {
    static std::map<std::wstring, HICON> cache;
    return cache;
}
}

std::wstring Tray::configPath() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    std::wstring dir = (n > 0 && n < MAX_PATH * 2) ? std::wstring(buf) : exeDir();
    dir += L"\\NotchOverlay";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\tray.ini";
}

std::wstring Tray::defaultDir() {
    wchar_t* localAppData = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        base = localAppData;
        CoTaskMemFree(localAppData);
    }
    return base.empty() ? exeDir() + L"\\notch_tray" : base + L"\\NotchOverlay\\Tray";
}

bool Tray::ensureDir(const std::wstring& dir) {
    if (dir.empty()) return false;
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return rc == ERROR_SUCCESS || rc == ERROR_ALREADY_EXISTS;
}

std::wstring Tray::savedDir() const {
    wchar_t buf[MAX_PATH * 4] = {};
    GetPrivateProfileStringW(L"tray", L"dir", L"", buf, MAX_PATH * 4, configPath().c_str());
    return buf[0] ? std::wstring(buf) : defaultDir();
}

void Tray::init() {
    dir_ = savedDir();
    if (!ensureDir(dir_)) dir_ = defaultDir();                       // the chosen folder is gone (drive unplugged ...): fall back, but keep the setting
    if (!ensureDir(dir_)) dir_ = exeDir() + L"\\notch_tray";
    ensureDir(dir_);
    rescan();
}

bool Tray::setDir(const std::wstring& newDir, bool persist) {
    std::wstring d = newDir;
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();   // "D:\\" keeps its slash, "D:\\Stuff\\" loses it
    if (!ensureDir(d)) return false;
    dir_ = d;
    if (persist) WritePrivateProfileStringW(L"tray", L"dir", d.c_str(), configPath().c_str());
    for (auto& f : files_) f.selected = false;
    rescan();
    return true;
}

bool Tray::restoreSavedDir() {
    const std::wstring d = savedDir();
    if (ensureDir(d)) { dir_ = d; rescan(); return true; }
    return setDir(defaultDir(), false);
}

void Tray::openFolder() const {
    if (!dir_.empty()) ShellExecuteW(nullptr, L"open", dir_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

int Tray::moveFilesTo(const std::wstring& newDir) {
    if (!ensureDir(newDir) || _wcsicmp(newDir.c_str(), dir_.c_str()) == 0) return 0;
    int failed = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir_ + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (wcsncmp(fd.cFileName, L"~notch-", 7) == 0) continue;
        std::wstring dest = newDir + L"\\" + fd.cFileName;
        for (int n = 1; GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES; ++n) {        // never overwrite what is already there
            std::wstring name = fd.cFileName;
            const size_t dot = name.find_last_of(L'.');
            const std::wstring stem = dot == std::wstring::npos ? name : name.substr(0, dot);
            const std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
            dest = newDir + L"\\" + stem + L" (" + std::to_wstring(n) + L")" + ext;
        }
        if (!MoveFileExW((dir_ + L"\\" + fd.cFileName).c_str(), dest.c_str(), MOVEFILE_COPY_ALLOWED)) ++failed;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return failed;
}

std::wstring Tray::elideLabel(const std::wstring& filename) const {
    // middle-elide by characters but always keep the extension: "Annual Report 2026.pdf" -> "Annual Rep\u2026.pdf"
    const size_t MAXC = 13;
    if (filename.size() <= MAXC) return filename;
    size_t dot = filename.find_last_of(L'.');
    std::wstring ext = (dot != std::wstring::npos && dot > 0 && filename.size() - dot <= 6) ? filename.substr(dot) : L"";
    std::wstring stem = filename.substr(0, filename.size() - ext.size());
    size_t keep = MAXC > ext.size() + 1 ? MAXC - ext.size() - 1 : 3;
    if (keep < 3) keep = 3;
    return stem.substr(0, keep) + L"\u2026" + ext;
}

HICON Tray::getShellIcon(const std::wstring& path) {
    // extension-keyed cache: every file of a given extension shares an
    // icon, so caching by extension (not by path) is both correct and
    // avoids re-querying the shell every rescan (matches the Python
    // build's _get_file_icon caching rationale).
    std::wstring ext;
    size_t dot = path.find_last_of(L'.');
    if (dot != std::wstring::npos) ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);

    auto& cache = iconCache();
    auto it = cache.find(ext);
    if (it != cache.end()) return it->second;

    HICON result = nullptr;
    SHFILEINFOW sfi{};
    // Get the system image list index for this extension without touching
    // the real file (SHGFI_USEFILEATTRIBUTES), then pull the jumbo (256px)
    // icon for that index out of the shell's jumbo image list.
    if (SHGetFileInfoW((L"x" + ext).c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                        SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES)) {
        IImageList* il = nullptr;
        if (SUCCEEDED(SHGetImageList(SHIL_JUMBO, IID_PPV_ARGS(&il))) && il) {
            il->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &result);
            il->Release();
        }
    }
    if (!result) {
        // fall back to the classic 32px icon path
        if (SHGetFileInfoW((L"x" + ext).c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                            SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES)) {
            result = sfi.hIcon;
        }
    }
    cache[ext] = result;
    return result;
}

void Tray::rescan() {
    std::vector<TrayFile> fresh;
    WIN32_FIND_DATAW fd;
    std::wstring pattern = dir_ + L"\\*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (wcsncmp(fd.cFileName, L"~notch-", 7) == 0) continue;   // half-transferred file from the network sync
            TrayFile tf;
            tf.path = dir_ + L"\\" + fd.cFileName;
            tf.clipboard_badge = (wcsstr(fd.cFileName, L"[clip]") != nullptr);
            tf.label = tf.clipboard_badge ? L"Clipboard" : elideLabel(fd.cFileName);
            tf.added = ((ULONGLONG)fd.ftCreationTime.dwHighDateTime << 32) | fd.ftCreationTime.dwLowDateTime;
            tf.icon = getShellIcon(tf.path);
            fresh.push_back(tf);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // newest first, as TrayFile::added documents; path breaks ties so the order is stable between rescans
    std::sort(fresh.begin(), fresh.end(), [](const TrayFile& a, const TrayFile& b) {
        return a.added != b.added ? a.added > b.added : a.path < b.path; });
    if ((int)fresh.size() > MAX_TRAY_FILES) fresh.resize(MAX_TRAY_FILES);

    // preserve selection across a rescan where possible
    for (auto& nf : fresh) {
        for (auto& of : files_) {
            if (of.path == nf.path) { nf.selected = of.selected; break; }
        }
    }
    files_ = std::move(fresh);
}

std::vector<TrayChipView> Tray::toChipViews() const {
    std::vector<TrayChipView> out;
    out.reserve(files_.size());
    for (auto& f : files_) {
        TrayChipView v;
        v.label = f.label;
        v.icon = f.icon;
        v.selected = f.selected;
        v.clipboard_badge = f.clipboard_badge;
        out.push_back(v);
    }
    return out;
}

std::optional<std::wstring> Tray::importFile(const std::wstring& sourcePath) {
    size_t pos = sourcePath.find_last_of(L"\\/");
    std::wstring name = pos == std::wstring::npos ? sourcePath : sourcePath.substr(pos + 1);
    std::wstring dest = dir_ + L"\\" + name;
    // avoid clobbering an existing chip with the same name
    int n = 1;
    while (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) {
        size_t dot = name.find_last_of(L'.');
        std::wstring stem = dot == std::wstring::npos ? name : name.substr(0, dot);
        std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
        dest = dir_ + L"\\" + stem + L" (" + std::to_wstring(n++) + L")" + ext;
    }
    if (!CopyFileW(sourcePath.c_str(), dest.c_str(), FALSE)) return std::nullopt;
    rescan();
    return dest;
}

bool Tray::importFromClipboard() {
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            wchar_t* text = (wchar_t*)GlobalLock(h);
            if (text) {
                std::wstring dest = dir_ + L"\\clip [clip] " + std::to_wstring(GetTickCount64()) + L".txt";
                HANDLE f = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                if (f != INVALID_HANDLE_VALUE) {
                    std::wstring content(text);
                    std::string utf8;
                    int len = WideCharToMultiByte(CP_UTF8, 0, content.c_str(), (int)content.size(), nullptr, 0, nullptr, nullptr);
                    utf8.resize(len);
                    WideCharToMultiByte(CP_UTF8, 0, content.c_str(), (int)content.size(), utf8.data(), len, nullptr, nullptr);
                    DWORD written;
                    WriteFile(f, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
                    CloseHandle(f);
                    ok = true;
                }
                GlobalUnlock(h);
            }
        }
    }
    // CF_HDROP / CF_DIB (image) handling would extend here the same way
    // the Python build handles a pasted image; omitted here for brevity --
    // hook it in following the same CreateFileW + rescan() pattern.
    CloseClipboard();
    if (ok) rescan();
    return ok;
}

void Tray::toggleSelect(int index, bool additive) {
    if (index < 0 || index >= (int)files_.size()) return;
    if (!additive) {
        for (auto& f : files_) f.selected = false;
        files_[index].selected = true;
    } else {
        files_[index].selected = !files_[index].selected;
    }
}

void Tray::rubberBandSelect(const RECT& rectLogical, const std::vector<RECT>& chipRects) {
    for (size_t i = 0; i < files_.size() && i < chipRects.size(); ++i) {
        RECT inter;
        files_[i].selected = IntersectRect(&inter, &rectLogical, &chipRects[i]) != 0;
    }
}

void Tray::clearSelection() {
    for (auto& f : files_) f.selected = false;
}

std::vector<int> Tray::selectedIndices() const {
    std::vector<int> out;
    for (int i = 0; i < (int)files_.size(); ++i) if (files_[i].selected) out.push_back(i);
    return out;
}

void Tray::deleteSelected() {
    for (auto it = files_.begin(); it != files_.end(); ) {
        if (it->selected) {
            DeleteFileW(it->path.c_str());
            it = files_.erase(it);
        } else ++it;
    }
}

void Tray::removeAt(int index) {
    if (index < 0 || index >= (int)files_.size()) return;
    files_.erase(files_.begin() + index);
}
