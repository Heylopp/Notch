#pragma once
// Capability.h -- extensible intent-to-action boundary for Notch.
//
// A provider describes the kind of request it can handle, how it recognizes
// that request, and the narrow operation it can perform. Providers do not
// get arbitrary shell access. The registry chooses the strongest match and
// enforces the provider's risk policy before invoking it.

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <unordered_set>
#include <vector>
#include <cstdio>
#include <filesystem>
#include <windows.h>
#include <shellapi.h>

namespace capability {

enum class Risk { ReadOnly, Reversible, Consequential };
enum class Status { NotHandled, NeedsConfirmation, Completed, Failed };

struct Proposal {
    std::wstring capabilityId;
    std::wstring payload;
    std::wstring explanation;
    Risk risk = Risk::ReadOnly;
};

struct Result {
    Status status = Status::NotHandled;
    std::wstring message;
};

struct Provider {
    std::wstring id;
    Risk risk = Risk::ReadOnly;
    // Return a confidence in [0, 1], or zero when the request does not match.
    std::function<double(const std::wstring&, Proposal&)> match;
    std::function<Result(const Proposal&)> execute;
};

class Registry {
public:
    bool add(Provider provider) {
        if (provider.id.empty() || !provider.match || !provider.execute || find(provider.id)) return false;
        providers_.push_back(std::move(provider));
        return true;
    }

    std::optional<Proposal> resolve(const std::wstring& request) const {
        std::optional<Proposal> best;
        double bestScore = 0.0;
        for (const auto& provider : providers_) {
            Proposal candidate;
            candidate.capabilityId = provider.id;
            candidate.risk = provider.risk;
            const double score = std::clamp(provider.match(request, candidate), 0.0, 1.0);
            if (score > bestScore) {
                bestScore = score;
                best = std::move(candidate);
            }
        }
        return best;
    }

    Result invoke(const Proposal& proposal, bool explicitlyApproved = false) const {
        const Provider* provider = find(proposal.capabilityId);
        if (!provider) return { Status::Failed, L"That capability is no longer available." };
        if ((provider->risk == Risk::Consequential || proposal.risk == Risk::Consequential) && !explicitlyApproved)
            return { Status::NeedsConfirmation, proposal.explanation.empty()
                ? L"Please confirm before I do that." : proposal.explanation };
        return provider->execute(proposal);
    }

    // Used by the assistant (AssistantActions.h) for "open <app>" / "switch to <app>": resolves a friendly name to a launchable path.
    static std::wstring resolveApp(const std::wstring& requested) { return resolveApplication(requested); }

    static Registry withBuiltins() {
        Registry r;
        r.add(openApplicationProvider());
        r.add(pastCommandProvider());
        return r;
    }

private:
    const Provider* find(const std::wstring& id) const {
        for (const auto& p : providers_) if (p.id == id) return &p;
        return nullptr;
    }

    static std::wstring lower(std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
        return s;
    }

    static std::wstring normalizedAppName(std::wstring s) {
        s = lower(std::move(s));
        if (s.size() > 4 && s.substr(s.size() - 4) == L".lnk") s.resize(s.size() - 4);
        else if (s.size() > 4 && s.substr(s.size() - 4) == L".exe") s.resize(s.size() - 4);
        s.erase(std::remove_if(s.begin(), s.end(), [](wchar_t c) { return iswspace(c) || c == L'-' || c == L'_' || c == L'.'; }), s.end());
        return s;
    }

    static bool existingFile(const std::wstring& path) {
        const DWORD attr = GetFileAttributesW(path.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
    }

    static std::wstring resolveApplication(const std::wstring& requested) {
        // Explicit paths and shell app identities are already unambiguous.
        const std::wstring requestedLower = lower(requested);
        if (requestedLower.rfind(L"shell:", 0) == 0) return requested;
        if (requested.find_first_of(L"\\/:") != std::wstring::npos) {
            const std::wstring ext = lower(std::filesystem::path(requested).extension().wstring());
            for (const wchar_t* blocked : { L".bat", L".cmd", L".ps1", L".psm1", L".vbs", L".js", L".wsf", L".hta", L".msi", L".reg" })
                if (ext == blocked) return {};
            return existingFile(requested) ? requested : std::wstring();
        }

        const std::wstring wanted = normalizedAppName(requested);
        if (wanted.empty()) return {};

        // Resolve friendly Start Menu names first (including packaged apps,
        // whose shortcuts may launch through shell:AppsFolder identities).
        wchar_t base[MAX_PATH] = {};
        const DWORD appN = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
        std::vector<std::wstring> roots;
        if (appN && appN < MAX_PATH) roots.push_back(std::wstring(base) + L"\\Microsoft\\Windows\\Start Menu\\Programs");
        const DWORD dataN = GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH);
        if (dataN && dataN < MAX_PATH) roots.push_back(std::wstring(base) + L"\\Microsoft\\Windows\\Start Menu\\Programs");

        namespace fs = std::filesystem;
        for (const auto& root : roots) {
            std::error_code ec;
            if (!fs::is_directory(fs::path(root), ec)) continue;
            fs::recursive_directory_iterator it(fs::path(root), fs::directory_options::skip_permission_denied, ec), end;
            for (; it != end; it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                if (!it->is_regular_file(ec) || ec || lower(it->path().extension().wstring()) != L".lnk") continue;
                if (normalizedAppName(it->path().stem().wstring()) == wanted) return it->path().wstring();
            }
        }

        // Search only the directories explicitly listed in PATH. SearchPathW
        // also checks the current directory, which can unexpectedly shadow
        // an installed application with an unrelated executable.
        std::wstring exeName = requested;
        if (lower(exeName).size() < 4 || lower(exeName).substr(lower(exeName).size() - 4) != L".exe") exeName += L".exe";
        const DWORD pathN = GetEnvironmentVariableW(L"PATH", nullptr, 0);
        if (pathN > 1 && pathN < 32768) {
            std::wstring envPath(pathN, L'\0');
            GetEnvironmentVariableW(L"PATH", envPath.data(), pathN);
            envPath.resize(wcslen(envPath.c_str()));
            size_t pos = 0;
            while (pos < envPath.size()) {
                size_t end = envPath.find(L';', pos);
                if (end == std::wstring::npos) end = envPath.size();
                std::wstring dir = envPath.substr(pos, end - pos);
                if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
                if (!dir.empty()) {
                    const std::wstring candidate = dir + L"\\" + exeName;
                    if (existingFile(candidate)) return candidate;
                }
                pos = end + 1;
            }
        }
        return {};
    }

    static Provider openApplicationProvider() {
        Provider p;
        p.id = L"windows.open_application";
        p.risk = Risk::Reversible;
        p.match = [](const std::wstring& raw, Proposal& out) {
            std::wstring s = raw;
            while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
            while (!s.empty() && iswspace(s.back())) s.pop_back();
            const std::wstring l = lower(s);
            size_t start = std::wstring::npos;
            for (const wchar_t* prefix : { L"open ", L"launch ", L"start " }) {
                const size_t n = wcslen(prefix);
                if (l.compare(0, n, prefix) == 0) { start = n; break; }
            }
            if (start == std::wstring::npos) return 0.0;
            std::wstring target = s.substr(start);
            while (!target.empty() && iswspace(target.front())) target.erase(target.begin());
            while (!target.empty() && iswspace(target.back())) target.pop_back();
            if (target.empty() || target.size() > 240) return 0.0;
            {   // "open spotify and go to my liked songs" is a request with several parts, not an app called that
                const std::wstring tl = lower(target);
                size_t words = 1;
                for (wchar_t ch : tl) if (ch == L' ') ++words;
                if (words > 4 || tl.find(L" and ") != std::wstring::npos || tl.find(L" then ") != std::wstring::npos || tl.find(L",") != std::wstring::npos) return 0.0;
            }
            // Pass one application/document name to ShellExecute. Never parse
            // this as a command line or accept command separators/options.
            for (wchar_t c : target)
                if (c < 32 || c == L'&' || c == L'|' || c == L'<' || c == L'>' || c == L'^' || c == L'%' || c == L'"') return 0.0;
            out.payload = target;
            out.explanation = L"Open " + target + L"?";
            return 0.4;   // the assistant's own "open ..." understanding (AssistantActions.h) outranks this plain fallback
        };
        p.execute = [](const Proposal& proposal) {
            const std::wstring target = resolveApplication(proposal.payload);
            if (target.empty()) return Result{ Status::Failed, L"I couldn't find an installed app or Start Menu shortcut named " + proposal.payload + L"." };
            const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            if (result > 32) return Result{ Status::Completed, L"Opening " + proposal.payload + L"." };
            return Result{ Status::Failed, L"Windows couldn't open " + proposal.payload + L"." };
        };
        return p;
    }

    static std::wstring latestPowerShellCommand() {
        wchar_t appData[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
        if (!n || n >= MAX_PATH) return {};
        const std::wstring path = std::wstring(appData) + L"\\Microsoft\\Windows\\PowerShell\\PSReadLine\\ConsoleHost_history.txt";
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 2 * 1024 * 1024) { CloseHandle(file); return {}; }
        std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
        DWORD got = 0;
        const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr);
        CloseHandle(file);
        if (!ok || got == 0) return {};
        bytes.resize(got);
        const int chars = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (chars <= 0) return {};
        std::wstring content(static_cast<size_t>(chars), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), content.data(), chars);
        std::vector<std::wstring> lines;
        size_t pos = 0;
        while (pos < content.size()) {
            size_t end = content.find_first_of(L"\r\n", pos);
            if (end == std::wstring::npos) end = content.size();
            std::wstring line = content.substr(pos, end - pos);
            pos = end + 1;
            while (pos < content.size() && (content[pos] == L'\r' || content[pos] == L'\n')) ++pos;
            while (!line.empty() && iswspace(line.front())) line.erase(line.begin());
            while (!line.empty() && iswspace(line.back())) line.pop_back();
            if (line.empty() || line.size() > 240 || line.front() == L'#') continue;
            const std::wstring low = lower(line);
            bool sensitive = false;
            for (const wchar_t* word : { L"password", L"passwd", L"token", L"secret", L"credential", L"api_key", L"apikey" })
                if (low.find(word) != std::wstring::npos) { sensitive = true; break; }
            if (!sensitive) lines.push_back(std::move(line));
        }
        // Prefer the newest distinct command; avoid repeating the same one
        // when PSReadLine has recorded it several times in a row.
        std::unordered_set<std::wstring> seen;
        for (size_t i = lines.size(); i-- > 0;) {
            if (seen.insert(lower(lines[i])).second) return lines[i];
        }
        return {};
    }

    static bool copyText(const std::wstring& text) {
        const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!memory) return false;
        auto* dst = static_cast<wchar_t*>(GlobalLock(memory));
        if (!dst) { GlobalFree(memory); return false; }
        std::copy(text.c_str(), text.c_str() + text.size() + 1, dst);
        GlobalUnlock(memory);
        if (!OpenClipboard(nullptr)) { GlobalFree(memory); return false; }
        EmptyClipboard();
        const bool ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        if (!ok) GlobalFree(memory);
        CloseClipboard();
        return ok;
    }

    static Provider pastCommandProvider() {
        Provider p;
        p.id = L"windows.past_powershell_command";
        p.risk = Risk::Reversible;
        p.match = [](const std::wstring& raw, Proposal& out) {
            const std::wstring l = lower(raw);
            if (l.find(L"suggest a past command") == std::wstring::npos &&
                l.find(L"suggest a command i used") == std::wstring::npos &&
                l.find(L"suggest a previous command") == std::wstring::npos) return 0.0;
            out.explanation = L"Copy the most recent safe PowerShell history command? It will not be run.";
            return 1.0;
        };
        p.execute = [](const Proposal&) {
            const std::wstring command = latestPowerShellCommand();
            if (command.empty()) return Result{ Status::Failed, L"I couldn't find a safe command in your PowerShell history." };
            if (!copyText(command)) return Result{ Status::Failed, L"I found a command but couldn't copy it." };
            return Result{ Status::Completed, L"Copied a past PowerShell command to the clipboard. It was not run." };
        };
        return p;
    }

    std::vector<Provider> providers_;
};

} // namespace capability
