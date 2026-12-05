// Model.h - data model and persistence for the Windows Reminders clone.
// Data is stored as a small tab-separated UTF-8 file in %APPDATA%\RemindersClone\data.txt
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace reminders {

struct Reminder {
    int id = 0;
    int listId = 0;
    std::wstring title, notes;
    bool done = false;
    bool flagged = false;
    bool notified = false;
    int priority = 0;            // 0 none, 1 low, 2 medium, 3 high
    bool hasDue = false;
    int y = 0, m = 0, d = 0;     // due date
    bool hasTime = false;
    int hh = 0, mm = 0;          // due time
};

struct ReminderList {
    int id = 0;
    std::wstring name;
    COLORREF color = 0;
};

// ---- date helpers ---------------------------------------------------------
inline int DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int)doe - 719468;
}

inline int TodayDays() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return DaysFromCivil(st.wYear, st.wMonth, st.wDay);
}

inline void AddDays(int& y, int& m, int& d, int n) {
    SYSTEMTIME st = {};
    st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)d;
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return;
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart += (ULONGLONG)((LONGLONG)n * 864000000000LL);
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    FileTimeToSystemTime(&ft, &st);
    y = st.wYear; m = st.wMonth; d = st.wDay;
}

// ---- string helpers -------------------------------------------------------
inline std::string Narrow(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

inline std::wstring Widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

inline std::string Esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c == '\t') o += "\\t";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') continue;
        else o += c;
    }
    return o;
}

inline std::string Unesc(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == 't') o += '\t';
            else if (n == 'n') o += '\n';
            else o += n;
        } else o += s[i];
    }
    return o;
}

inline std::vector<std::string> SplitTabs(const std::string& line) {
    std::vector<std::string> f;
    size_t start = 0;
    for (;;) {
        size_t p = line.find('\t', start);
        if (p == std::string::npos) { f.push_back(line.substr(start)); break; }
        f.push_back(line.substr(start, p - start));
        start = p + 1;
    }
    return f;
}

// ---- store ----------------------------------------------------------------
class Store {
public:
    std::vector<ReminderList> lists;
    std::vector<Reminder> items;
    int nextId = 1;

    ReminderList* FindList(int id) {
        for (auto& l : lists) if (l.id == id) return &l;
        return nullptr;
    }
    Reminder* Find(int id) {
        for (auto& r : items) if (r.id == id) return &r;
        return nullptr;
    }
    int ListIndex(int id) const {
        for (size_t i = 0; i < lists.size(); i++) if (lists[i].id == id) return (int)i;
        return -1;
    }

    int AddList(const std::wstring& name, COLORREF color) {
        ReminderList l;
        l.id = nextId++;
        l.name = name;
        l.color = color;
        lists.push_back(l);
        return l.id;
    }
    int AddReminder(int listId) {
        Reminder r;
        r.id = nextId++;
        r.listId = listId;
        items.push_back(r);
        return r.id;
    }
    void DeleteReminder(int id) {
        items.erase(std::remove_if(items.begin(), items.end(),
                    [&](const Reminder& r) { return r.id == id; }), items.end());
    }
    void DeleteList(int id) {
        items.erase(std::remove_if(items.begin(), items.end(),
                    [&](const Reminder& r) { return r.listId == id; }), items.end());
        lists.erase(std::remove_if(lists.begin(), lists.end(),
                    [&](const ReminderList& l) { return l.id == id; }), lists.end());
    }

    static std::wstring DataDir() {
        wchar_t buf[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
        std::wstring base = (n > 0 && n < MAX_PATH) ? std::wstring(buf) : L".";
        return base + L"\\RemindersClone";
    }

    void Save() const {
        std::wstring dir = DataDir();
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring path = dir + L"\\data.txt";
        std::wstring tmp = path + L".tmp";

        std::string out = "REMINDERS1\n";
        char buf[256];
        for (const auto& l : lists) {
            snprintf(buf, sizeof buf, "L\t%d\t%u\t", l.id, (unsigned)l.color);
            out += buf;
            out += Esc(Narrow(l.name));
            out += '\n';
        }
        for (const auto& r : items) {
            snprintf(buf, sizeof buf, "R\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t",
                     r.id, r.listId, (int)r.done, (int)r.flagged, r.priority,
                     (int)r.hasDue, r.y, r.m, r.d, (int)r.hasTime, r.hh, r.mm, (int)r.notified);
            out += buf;
            out += Esc(Narrow(r.title));
            out += '\t';
            out += Esc(Narrow(r.notes));
            out += '\n';
        }
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) return;
        size_t wrote = fwrite(out.data(), 1, out.size(), f);
        fclose(f);
        if (wrote == out.size())
            MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    void Load() {
        lists.clear();
        items.clear();
        nextId = 1;
        std::wstring path = DataDir() + L"\\data.txt";
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (f) {
            std::string data;
            char chunk[4096];
            size_t n;
            while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) data.append(chunk, n);
            fclose(f);

            size_t pos = 0;
            bool first = true, ok = true;
            while (pos < data.size()) {
                size_t e = data.find('\n', pos);
                if (e == std::string::npos) e = data.size();
                std::string line = data.substr(pos, e - pos);
                pos = e + 1;
                if (first) { first = false; ok = (line == "REMINDERS1"); if (!ok) break; continue; }
                if (line.empty()) continue;
                std::vector<std::string> p = SplitTabs(line);
                if (p[0] == "L" && p.size() >= 4) {
                    ReminderList l;
                    l.id = atoi(p[1].c_str());
                    l.color = (COLORREF)strtoul(p[2].c_str(), nullptr, 10);
                    l.name = Widen(Unesc(p[3]));
                    lists.push_back(l);
                    nextId = std::max(nextId, l.id + 1);
                } else if (p[0] == "R" && p.size() >= 16) {
                    Reminder r;
                    r.id = atoi(p[1].c_str());
                    r.listId = atoi(p[2].c_str());
                    r.done = atoi(p[3].c_str()) != 0;
                    r.flagged = atoi(p[4].c_str()) != 0;
                    r.priority = atoi(p[5].c_str());
                    r.hasDue = atoi(p[6].c_str()) != 0;
                    r.y = atoi(p[7].c_str());
                    r.m = atoi(p[8].c_str());
                    r.d = atoi(p[9].c_str());
                    r.hasTime = atoi(p[10].c_str()) != 0;
                    r.hh = atoi(p[11].c_str());
                    r.mm = atoi(p[12].c_str());
                    r.notified = atoi(p[13].c_str()) != 0;
                    r.title = Widen(Unesc(p[14]));
                    r.notes = Widen(Unesc(p[15]));
                    items.push_back(r);
                    nextId = std::max(nextId, r.id + 1);
                }
            }
        }
        if (lists.empty()) {
            AddList(L"Reminders", RGB(10, 132, 255));
            Save();
        }
    }
};

} // namespace reminders
