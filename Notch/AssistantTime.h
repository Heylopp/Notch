#pragma once
// AssistantTime.h -- portable (no Windows headers) text + time helpers for the Notch assistant.
//
// Everything here is plain C++ so it can be unit-tested anywhere (test_assistant.cpp). It turns phrases like
// "in 2 hours", "at 12:45", "tomorrow morning", "next friday at 5pm", "on dec 25" into a concrete local date/time.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

namespace assistant {

// ---------------------------------------------------------------------------------------------------------------------
//  small string helpers
// ---------------------------------------------------------------------------------------------------------------------
inline std::wstring lowerStr(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower((wint_t)c);
    return s;
}
inline std::wstring trimStr(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace((wint_t)s[a])) ++a;
    while (b > a && std::iswspace((wint_t)s[b - 1])) --b;
    return s.substr(a, b - a);
}
inline std::wstring collapseSpaces(const std::wstring& s) {
    std::wstring out;
    bool sp = false;
    for (wchar_t c : s) {
        if (std::iswspace((wint_t)c)) { sp = true; continue; }
        if (sp && !out.empty()) out += L' ';
        sp = false;
        out += c;
    }
    return out;
}
inline bool startsWith(const std::wstring& s, const std::wstring& p) { return s.compare(0, p.size(), p) == 0 && s.size() >= p.size(); }
inline bool endsWith(const std::wstring& s, const std::wstring& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
inline std::wstring itow(long long v) { return std::to_wstring(v); }

// ---------------------------------------------------------------------------------------------------------------------
//  civil time (no time zones: "local wall clock" only)
// ---------------------------------------------------------------------------------------------------------------------
struct LocalTime {
    int y = 1970, m = 1, d = 1, hh = 0, mm = 0, ss = 0;
};

inline long long daysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const long long yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
inline void civilFromDays(long long z, int& y, int& m, int& d) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long yy = yoe + era * 400;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y = (int)(yy + (m <= 2));
}
inline long long toSecs(const LocalTime& t) { return daysFromCivil(t.y, t.m, t.d) * 86400LL + t.hh * 3600LL + t.mm * 60LL + t.ss; }
inline LocalTime fromSecs(long long s) {
    long long days = s / 86400;
    long long rem = s % 86400;
    if (rem < 0) { rem += 86400; --days; }
    LocalTime t;
    civilFromDays(days, t.y, t.m, t.d);
    t.hh = (int)(rem / 3600);
    t.mm = (int)((rem % 3600) / 60);
    t.ss = (int)(rem % 60);
    return t;
}
inline int weekdayOf(int y, int m, int d) {   // 0 = Sunday
    const long long z = daysFromCivil(y, m, d);
    return (int)(((z % 7) + 11) % 7);
}
inline int daysInMonth(int y, int m) {
    static const int dm[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[(m - 1 + 12) % 12];
}
inline LocalTime addDays(const LocalTime& t, int n) { return fromSecs(toSecs(t) + (long long)n * 86400LL); }
inline LocalTime addMonths(LocalTime t, int n) {
    int idx = t.y * 12 + (t.m - 1) + n;
    t.y = idx / 12; t.m = idx % 12 + 1;
    t.d = std::min(t.d, daysInMonth(t.y, t.m));
    return t;
}
inline bool sameDay(const LocalTime& a, const LocalTime& b) { return a.y == b.y && a.m == b.m && a.d == b.d; }

inline const wchar_t* weekdayName(int wd) {
    static const wchar_t* n[] = { L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday" };
    return n[((wd % 7) + 7) % 7];
}
inline const wchar_t* monthName(int m) {
    static const wchar_t* n[] = { L"January", L"February", L"March", L"April", L"May", L"June", L"July", L"August",
                                  L"September", L"October", L"November", L"December" };
    return n[((m - 1) % 12 + 12) % 12];
}
inline std::wstring monthShort(int m) { return std::wstring(monthName(m)).substr(0, 3); }

inline std::wstring fmtClock(int hh, int mm) {   // 4:05 PM
    const int h12 = hh % 12 == 0 ? 12 : hh % 12;
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%d:%02d %ls", h12, mm, hh < 12 ? L"AM" : L"PM");
    return buf;
}
inline std::wstring fmtDate(const LocalTime& t, const LocalTime& now) {   // "today", "tomorrow", "Friday", "Friday, Nov 6"
    const long long dd = daysFromCivil(t.y, t.m, t.d) - daysFromCivil(now.y, now.m, now.d);
    if (dd == 0) return L"today";
    if (dd == 1) return L"tomorrow";
    std::wstring s = weekdayName(weekdayOf(t.y, t.m, t.d));
    if (dd > 0 && dd < 7) return s;
    s += L", " + monthShort(t.m) + L" " + itow(t.d);
    if (t.y != now.y) s += L", " + itow(t.y);
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
//  tokens
// ---------------------------------------------------------------------------------------------------------------------
struct Tok {
    std::wstring s;
    size_t b = 0, e = 0;   // [b, e) in the string that was tokenized
};

inline bool tokChar(wchar_t c) {
    return std::iswalnum((wint_t)c) || c == L':' || c == L'.' || c == L'/' || c == L'\'' || c == L'-' || c == L'%' || c == L'@' || c == L'+';
}
inline std::vector<Tok> tokenize(const std::wstring& s) {
    std::vector<Tok> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && !tokChar(s[i])) ++i;
        size_t b = i;
        while (i < s.size() && tokChar(s[i])) ++i;
        size_t e = i;
        // trim punctuation off the edges ("5pm." / "-x")
        while (e > b && !std::iswalnum((wint_t)s[e - 1]) && s[e - 1] != L'%') --e;
        while (b < e && !std::iswalnum((wint_t)s[b])) ++b;
        if (e > b) out.push_back({ s.substr(b, e - b), b, e });
    }
    return out;
}

inline bool isDigitsOnly(const std::wstring& s) {
    if (s.empty()) return false;
    for (wchar_t c : s) if (c < L'0' || c > L'9') return false;
    return true;
}
inline bool parseNumberTok(const std::wstring& s, double& v) {   // 12  1.5  .5
    if (s.empty()) return false;
    int dots = 0, digits = 0;
    for (wchar_t c : s) {
        if (c == L'.') ++dots;
        else if (c >= L'0' && c <= L'9') ++digits;
        else return false;
    }
    if (dots > 1 || digits == 0 || digits > 12) return false;
    v = std::wcstod(s.c_str(), nullptr);
    return true;
}

// zero .. nineteen, twenty .. ninety. (tens are reported with isTens so "twenty five" can be combined.)
inline bool wordNumber(const std::wstring& w, double& v, bool* isTens = nullptr) {
    static const struct { const wchar_t* w; int v; bool tens; } t[] = {
        { L"zero", 0, false }, { L"one", 1, false }, { L"two", 2, false }, { L"three", 3, false }, { L"four", 4, false },
        { L"five", 5, false }, { L"six", 6, false }, { L"seven", 7, false }, { L"eight", 8, false }, { L"nine", 9, false },
        { L"ten", 10, false }, { L"eleven", 11, false }, { L"twelve", 12, false }, { L"thirteen", 13, false },
        { L"fourteen", 14, false }, { L"fifteen", 15, false }, { L"sixteen", 16, false }, { L"seventeen", 17, false },
        { L"eighteen", 18, false }, { L"nineteen", 19, false }, { L"twenty", 20, true }, { L"thirty", 30, true },
        { L"forty", 40, true }, { L"fourty", 40, true }, { L"fifty", 50, true }, { L"sixty", 60, true }, { L"seventy", 70, true },
        { L"eighty", 80, true }, { L"ninety", 90, true },
    };
    for (const auto& e : t) if (w == e.w) { v = e.v; if (isTens) *isTens = e.tens; return true; }
    // "twenty-five"
    const size_t dash = w.find(L'-');
    if (dash != std::wstring::npos) {
        double a, b; bool ta = false, tb = false;
        if (wordNumber(w.substr(0, dash), a, &ta) && ta && wordNumber(w.substr(dash + 1), b, &tb) && !tb && b >= 1 && b <= 9) {
            v = a + b;
            if (isTens) *isTens = false;
            return true;
        }
    }
    return false;
}

// A number written as digits or words ("12", "1.5", "twenty five", "thirty") at token i. n = tokens used.
inline bool plainNumberAt(const std::vector<Tok>& t, size_t i, double& v, size_t& n) {
    if (i >= t.size()) return false;
    if (parseNumberTok(t[i].s, v)) { n = 1; return true; }
    bool tens = false;
    if (wordNumber(t[i].s, v, &tens)) {
        n = 1;
        if (tens && i + 1 < t.size()) {
            double o; bool t2 = false;
            if (wordNumber(t[i + 1].s, o, &t2) && !t2 && o >= 1 && o <= 9) { v += o; n = 2; }
        }
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  durations ("in 2 hours", "an hour and a half", "a couple of minutes", "90 min", "2h30m")
// ---------------------------------------------------------------------------------------------------------------------
inline bool unitSeconds(const std::wstring& u, double& secs) {
    static const struct { const wchar_t* w; double s; } t[] = {
        { L"second", 1 }, { L"seconds", 1 }, { L"sec", 1 }, { L"secs", 1 },
        { L"minute", 60 }, { L"minutes", 60 }, { L"min", 60 }, { L"mins", 60 },
        { L"hour", 3600 }, { L"hours", 3600 }, { L"hr", 3600 }, { L"hrs", 3600 },
        { L"day", 86400 }, { L"days", 86400 }, { L"week", 604800 }, { L"weeks", 604800 }, { L"wk", 604800 }, { L"wks", 604800 },
        { L"month", 2592000 }, { L"months", 2592000 },
    };
    for (const auto& e : t) if (u == e.w) { secs = e.s; return true; }
    return false;
}

// quantity at i: digits, words, "a"/"an" (only meaningful before a unit), "a couple of", "a few", "half an", "quarter of an"
inline bool qtyAt(const std::vector<Tok>& t, size_t i, double& v, size_t& n) {
    if (i >= t.size()) return false;
    const std::wstring& a = t[i].s;
    auto at = [&](size_t k) -> std::wstring { return i + k < t.size() ? t[i + k].s : std::wstring(); };
    if (a == L"a" || a == L"an") {
        if (at(1) == L"couple") { v = 2; n = at(2) == L"of" ? 3 : 2; return true; }
        if (at(1) == L"few") { v = 3; n = 2; return true; }
        v = 1; n = 1; return true;
    }
    if (a == L"couple") { v = 2; n = at(1) == L"of" ? 2 : 1; return true; }
    if (a == L"few") { v = 3; n = 1; return true; }
    if (a == L"half") { v = 0.5; n = (at(1) == L"an" || at(1) == L"a") ? 2 : 1; return true; }
    if (a == L"quarter" && at(1) == L"of" && (at(2) == L"an" || at(2) == L"a")) { v = 0.25; n = 3; return true; }
    return plainNumberAt(t, i, v, n);
}

// "30m" "2h" "90min" "1.5hrs" : number glued to a unit
inline bool gluedDuration(const std::wstring& s, double& secs) {
    // "30m" "2h" "90min" "1.5hrs" and chains like "2h30m"
    size_t pos = 0;
    double total = 0;
    int pairs = 0;
    while (pos < s.size()) {
        size_t k = pos;
        while (k < s.size() && ((s[k] >= L'0' && s[k] <= L'9') || s[k] == L'.')) ++k;
        if (k == pos || k == s.size()) return false;
        double v;
        if (!parseNumberTok(s.substr(pos, k - pos), v)) return false;
        size_t u = k;
        while (u < s.size() && !(s[u] >= L'0' && s[u] <= L'9')) ++u;
        const std::wstring unit = s.substr(k, u - k);
        double us;
        if (unit == L"s") us = 1;
        else if (unit == L"m") us = 60;
        else if (unit == L"h") us = 3600;
        else if (unit == L"d") us = 86400;
        else if (unit == L"w") us = 604800;
        else if (!unitSeconds(unit, us)) return false;
        total += v * us;
        ++pairs;
        pos = u;
    }
    if (!pairs) return false;
    secs = total;
    return true;
}

struct DurSeg { double secs = 0; size_t n = 0; double lastUnit = 0; };
inline bool durationSegAt(const std::vector<Tok>& t, size_t i, DurSeg& out) {
    if (i >= t.size()) return false;
    double g;
    if (gluedDuration(t[i].s, g)) {
        out.secs = g; out.n = 1;
        const std::wstring& s = t[i].s;
        out.lastUnit = endsWith(s, L"h") || endsWith(s, L"hr") || endsWith(s, L"hrs") || endsWith(s, L"hours") ? 3600
                     : (endsWith(s, L"d") || endsWith(s, L"days")) ? 86400
                     : (endsWith(s, L"s") && !endsWith(s, L"hrs") && !endsWith(s, L"mins") && !endsWith(s, L"hours") && !endsWith(s, L"minutes")) ? 1 : 60;
        return true;
    }
    double v; size_t q;
    if (!qtyAt(t, i, v, q)) return false;
    size_t j = i + q;
    // "2 and a half hours"
    if (j + 2 < t.size() && t[j].s == L"and" && (t[j + 1].s == L"a" || t[j + 1].s == L"half")) {
        size_t k = j + 1;
        if (t[k].s == L"a") ++k;
        if (k < t.size() && t[k].s == L"half") {
            double us;
            if (k + 1 < t.size() && unitSeconds(t[k + 1].s, us)) {
                out.secs = (v + 0.5) * us; out.n = k + 2 - i; out.lastUnit = us;
                return true;
            }
        }
    }
    double us;
    if (j < t.size() && unitSeconds(t[j].s, us)) {
        out.secs = v * us; out.n = j + 1 - i; out.lastUnit = us;
        return true;
    }
    return false;
}

struct DurHit { bool found = false; double secs = 0; size_t first = 0, next = 0; bool coarse = false; };
// needLead: require "in/after/within/for" (or a trailing "from now"/"later") so a stray "5 minutes" in a title isn't a time.
inline DurHit durationAt(const std::vector<Tok>& t, size_t i, bool needLead) {
    DurHit h;
    size_t j = i;
    bool lead = false;
    if (j < t.size() && (t[j].s == L"in" || t[j].s == L"after" || t[j].s == L"within" || t[j].s == L"for" || t[j].s == L"about" || t[j].s == L"around")) { lead = true; ++j; }
    DurSeg seg;
    if (!durationSegAt(t, j, seg)) return h;
    { double tmp; if (gluedDuration(t[j].s, tmp)) lead = true; }   // "30m" is unambiguous
    double total = seg.secs, last = seg.lastUnit;
    bool coarse = seg.lastUnit >= 86400;
    j += seg.n;
    for (;;) {
        size_t k = j;
        if (k < t.size() && (t[k].s == L"and" || t[k].s == L",")) ++k;
        // "an hour and a half"
        if (k + 1 < t.size() && t[k].s == L"a" && t[k + 1].s == L"half" && last > 0) { total += 0.5 * last; j = k + 2; break; }
        if (k < t.size() && t[k].s == L"half" && last > 0 && k != j) { total += 0.5 * last; j = k + 1; break; }
        DurSeg s2;
        if (!durationSegAt(t, k, s2)) break;
        total += s2.secs; last = s2.lastUnit; if (s2.lastUnit >= 86400) coarse = true;
        j = k + s2.n;
    }
    bool trail = false;
    if (j + 1 < t.size() && t[j].s == L"from" && (t[j + 1].s == L"now" || t[j + 1].s == L"today")) { j += 2; trail = true; }
    else if (j < t.size() && t[j].s == L"later") { ++j; trail = true; }
    if (needLead && !lead && !trail) return h;
    h.found = true; h.secs = total; h.first = i; h.next = j; h.coarse = coarse;
    return h;
}

// ---------------------------------------------------------------------------------------------------------------------
//  clock times ("at 5pm", "12:45", "noon", "half past three", "5 o'clock")
// ---------------------------------------------------------------------------------------------------------------------
struct ClockHit { bool found = false; int hh = 0, mm = 0; bool explicitHalf = false; /* am/pm or 24h known */ size_t first = 0, next = 0; };

inline bool ampmWord(const std::wstring& s, bool& pm) {
    if (s == L"am" || s == L"a.m" || s == L"a.m.") { pm = false; return true; }
    if (s == L"pm" || s == L"p.m" || s == L"p.m.") { pm = true; return true; }
    return false;
}

inline ClockHit clockAt(const std::vector<Tok>& t, size_t i) {
    ClockHit h;
    size_t j = i;
    bool bareOk = false;
    if (j < t.size() && (t[j].s == L"at" || t[j].s == L"around" || t[j].s == L"by" || t[j].s == L"before" || t[j].s == L"until" || t[j].s == L"till")) { bareOk = true; ++j; }
    if (j >= t.size()) return h;
    auto fin = [&](int hh, int mm, bool ex, size_t next) {
        if (hh < 0 || hh > 24 || mm < 0 || mm > 59) return h;
        if (hh == 24) hh = 0;
        h.found = true; h.hh = hh; h.mm = mm; h.explicitHalf = ex; h.first = i; h.next = next;
        return h;
    };
    const std::wstring& a = t[j].s;
    if (a == L"noon" || a == L"midday") return fin(12, 0, true, j + 1);
    if (a == L"midnight") return fin(0, 0, true, j + 1);
    if (a == L"eod") return fin(17, 0, true, j + 1);
    if ((a == L"half" || a == L"quarter") && j + 2 < t.size() && (t[j + 1].s == L"past" || t[j + 1].s == L"to")) {
        double hv; size_t n;
        if (plainNumberAt(t, j + 2, hv, n) && hv >= 1 && hv <= 12) {
            size_t next = j + 2 + n;
            int hour = (int)hv, minute;
            if (a == L"half") minute = 30;
            else if (t[j + 1].s == L"past") minute = 15;
            else { minute = 45; hour = hour - 1; if (hour == 0) hour = 12; }
            bool pm = false, ex = false;
            if (next < t.size() && ampmWord(t[next].s, pm)) { ex = true; ++next; if (pm && hour < 12) hour += 12; if (!pm && hour == 12) hour = 0; }
            return fin(hour, minute, ex, next);
        }
        return h;
    }
    // hh:mm, hh:mm am/pm, hhmm(am|pm)
    const size_t colon = a.find(L':');
    auto splitSuffix = [&](const std::wstring& s, std::wstring& body, bool& hasAp, bool& pm) {
        body = s; hasAp = false; pm = false;
        for (const wchar_t* suf : { L"am", L"pm", L"a.m", L"p.m" }) {
            if (endsWith(s, suf) && s.size() > wcslen(suf)) {
                body = s.substr(0, s.size() - wcslen(suf));
                hasAp = true; pm = (suf[0] == L'p');
                break;
            }
        }
    };
    std::wstring body; bool hasAp = false, pm = false;
    splitSuffix(a, body, hasAp, pm);
    if (colon != std::wstring::npos) {
        const size_t c2 = body.find(L':');
        if (c2 == std::wstring::npos) return h;
        const std::wstring hs = body.substr(0, c2), ms = body.substr(c2 + 1);
        if (!isDigitsOnly(hs) || !isDigitsOnly(ms) || hs.size() > 2 || ms.size() != 2) return h;
        int hh = std::stoi(hs), mm = std::stoi(ms);
        size_t next = j + 1;
        bool ex = hasAp || hh >= 13 || hh == 0 || (hs.size() == 2 && hs[0] == L'0');
        if (!hasAp && next < t.size() && ampmWord(t[next].s, pm)) { hasAp = true; ex = true; ++next; }
        if (hasAp) { if (hh < 1 || hh > 12) return h; if (pm && hh < 12) hh += 12; if (!pm && hh == 12) hh = 0; ex = true; }
        return fin(hh, mm, ex, next);
    }
    if (hasAp && isDigitsOnly(body) && body.size() <= 2) {   // 5pm
        int hh = std::stoi(body);
        if (hh < 1 || hh > 12) return h;
        if (pm && hh < 12) hh += 12;
        if (!pm && hh == 12) hh = 0;
        return fin(hh, 0, true, j + 1);
    }
    if (hasAp && isDigitsOnly(body) && body.size() == 4) {   // 1245pm
        int hh = std::stoi(body.substr(0, 2)), mm = std::stoi(body.substr(2));
        if (hh < 1 || hh > 12) return h;
        if (pm && hh < 12) hh += 12;
        if (!pm && hh == 12) hh = 0;
        return fin(hh, mm, true, j + 1);
    }
    if (isDigitsOnly(a) && a.size() <= 2) {
        int hh = std::stoi(a);
        size_t next = j + 1;
        bool apm = false;
        if (next < t.size() && ampmWord(t[next].s, pm)) {   // 5 pm
            if (hh < 1 || hh > 12) return h;
            if (pm && hh < 12) hh += 12;
            if (!pm && hh == 12) hh = 0;
            return fin(hh, 0, true, next + 1);
        }
        (void)apm;
        if (next < t.size() && t[next].s == L"o'clock") return fin(hh, 0, hh >= 13 || hh == 0, next + 1);
        if (bareOk && hh >= 0 && hh <= 24) {
            // "at 5": guarded so "at 5 minutes"/"at 5 apples" is not a time
            double us;
            if (next < t.size() && (unitSeconds(t[next].s, us) || t[next].s == L"times" || t[next].s == L"people")) return h;
            return fin(hh, 0, hh >= 13 || hh == 0, next);
        }
        return h;
    }
    if (bareOk && isDigitsOnly(a) && a.size() == 4) {   // "at 1245", "at 0830"
        int hh = std::stoi(a.substr(0, 2)), mm = std::stoi(a.substr(2));
        if (hh <= 23 && mm <= 59) return fin(hh, mm, true, j + 1);
    }
    return h;
}

// ---------------------------------------------------------------------------------------------------------------------
//  days and dates
// ---------------------------------------------------------------------------------------------------------------------
inline int monthFromWord(const std::wstring& w) {
    static const struct { const wchar_t* w; int m; } t[] = {
        { L"january", 1 }, { L"jan", 1 }, { L"february", 2 }, { L"feb", 2 }, { L"march", 3 }, { L"mar", 3 }, { L"april", 4 },
        { L"apr", 4 }, { L"may", 5 }, { L"june", 6 }, { L"jun", 6 }, { L"july", 7 }, { L"jul", 7 }, { L"august", 8 }, { L"aug", 8 },
        { L"september", 9 }, { L"sept", 9 }, { L"sep", 9 }, { L"october", 10 }, { L"oct", 10 }, { L"november", 11 }, { L"nov", 11 },
        { L"december", 12 }, { L"dec", 12 },
    };
    for (const auto& e : t) if (w == e.w) return e.m;
    return 0;
}
inline int weekdayFromWord(const std::wstring& w, bool allowShort) {
    static const struct { const wchar_t* w; int d; bool shortForm; } t[] = {
        { L"sunday", 0, false }, { L"monday", 1, false }, { L"tuesday", 2, false }, { L"wednesday", 3, false },
        { L"thursday", 4, false }, { L"friday", 5, false }, { L"saturday", 6, false },
        { L"sun", 0, true }, { L"mon", 1, true }, { L"tue", 2, true }, { L"tues", 2, true }, { L"wed", 3, true },
        { L"thu", 4, true }, { L"thur", 4, true }, { L"thurs", 4, true }, { L"fri", 5, true }, { L"sat", 6, true },
    };
    for (const auto& e : t) if (w == e.w && (!e.shortForm || allowShort)) return e.d;
    return -1;
}
// "5th" "1st" "22nd" -> 5 ; plain digits -> value (when allowPlain)
inline int dayNumber(const std::wstring& s, bool allowPlain, bool* wasOrdinal = nullptr) {
    if (wasOrdinal) *wasOrdinal = false;
    size_t k = 0;
    while (k < s.size() && s[k] >= L'0' && s[k] <= L'9') ++k;
    if (k == 0 || k > 2) return 0;
    const int v = std::stoi(s.substr(0, k));
    if (v < 1 || v > 31) return 0;
    const std::wstring suf = s.substr(k);
    if (suf == L"st" || suf == L"nd" || suf == L"rd" || suf == L"th") { if (wasOrdinal) *wasOrdinal = true; return v; }
    if (suf.empty() && allowPlain) return v;
    return 0;
}

struct DayHit {
    bool found = false;
    enum Kind { None, Offset, Weekday, Absolute, NextMonth } kind = None;
    int offset = 0;       // Offset
    int weekday = 0;      // Weekday
    bool nextWeek = false;
    int y = 0, m = 0, d = 0;   // Absolute; y == 0 means "infer the year"
    int pod = 0;          // 1 morning, 2 afternoon, 3 evening, 4 night, 5 tonight (set by "tonight")
    size_t first = 0, next = 0;
};

inline int partOfDayWord(const std::wstring& w) {
    if (w == L"morning") return 1;
    if (w == L"afternoon") return 2;
    if (w == L"evening") return 3;
    if (w == L"night") return 4;
    if (w == L"tonight") return 5;
    return 0;
}

inline DayHit dayAt(const std::vector<Tok>& t, size_t i, bool dayFirst, const LocalTime& now) {
    DayHit h;
    auto at = [&](size_t k) -> std::wstring { return k < t.size() ? t[k].s : std::wstring(); };
    const std::wstring a = at(i);
    auto done = [&](size_t next) { h.found = true; h.first = i; h.next = next; return h; };

    if (a == L"today") { h.kind = DayHit::Offset; h.offset = 0; return done(i + 1); }
    if (a == L"tomorrow" || a == L"tmrw" || a == L"tmr") { h.kind = DayHit::Offset; h.offset = 1; return done(i + 1); }
    if (a == L"tonight") { h.kind = DayHit::Offset; h.offset = 0; h.pod = 5; return done(i + 1); }
    {
        size_t j = i;
        if (a == L"the" && at(i + 1) == L"day") j = i + 1;
        if (at(j) == L"day" && at(j + 1) == L"after" && (at(j + 2) == L"tomorrow")) { h.kind = DayHit::Offset; h.offset = 2; return done(j + 3); }
    }
    if (a == L"next" && at(i + 1) == L"week") { h.kind = DayHit::Offset; h.offset = 7; return done(i + 2); }
    if (a == L"next" && at(i + 1) == L"month") { h.kind = DayHit::NextMonth; return done(i + 2); }
    if ((a == L"this" || a == L"the" || a == L"on" || a == L"next") && (at(i + 1) == L"weekend" || (a == L"on" && at(i + 1) == L"the" && at(i + 2) == L"weekend"))) {
        h.kind = DayHit::Weekday; h.weekday = 6; return done(i + (a == L"on" && at(i + 1) == L"the" ? 3 : 2));
    }

    // weekday: [on|this|next|coming|by] <weekday>
    {
        size_t j = i;
        bool lead = false, nextW = false;
        if (a == L"on" || a == L"this" || a == L"next" || a == L"coming" || a == L"upcoming" || a == L"by") { lead = true; nextW = (a == L"next"); ++j; }
        if (at(j) == L"coming" || at(j) == L"upcoming") ++j;
        const int wd = weekdayFromWord(at(j), lead);
        if (wd >= 0) { h.kind = DayHit::Weekday; h.weekday = wd; h.nextWeek = nextW; return done(j + 1); }
    }

    // dates
    size_t j = i;
    if (a == L"on") ++j;
    if (at(j) == L"the") ++j;
    // numeric: 25/12  25/12/2026  2026-12-25
    {
        const std::wstring s = at(j);
        if (!s.empty() && (s.find(L'/') != std::wstring::npos || (s.find(L'-') != std::wstring::npos && s.size() >= 8))) {
            std::vector<std::wstring> parts;
            std::wstring cur;
            for (wchar_t c : s) { if (c == L'/' || c == L'-') { parts.push_back(cur); cur.clear(); } else cur += c; }
            parts.push_back(cur);
            bool ok = parts.size() >= 2 && parts.size() <= 3;
            for (auto& p : parts) if (!isDigitsOnly(p) || p.size() > 4) ok = false;
            if (ok) {
                int p0 = std::stoi(parts[0]), p1 = std::stoi(parts[1]), p2 = parts.size() == 3 ? std::stoi(parts[2]) : 0;
                int y = 0, m = 0, d = 0;
                if (parts[0].size() == 4 && parts.size() == 3) { y = p0; m = p1; d = p2; }
                else {
                    int x = p0, z = p1;
                    if (x > 12) { d = x; m = z; }
                    else if (z > 12) { m = x; d = z; }
                    else if (dayFirst) { d = x; m = z; }
                    else { m = x; d = z; }
                    if (parts.size() == 3) { y = p2 < 100 ? 2000 + p2 : p2; }
                }
                if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                    h.kind = DayHit::Absolute; h.y = y; h.m = m; h.d = d;
                    return done(j + 1);
                }
            }
        }
    }
    // 25 december [2026] / 25th of december / the 25th of december
    {
        bool ord = false;
        const int dn = dayNumber(at(j), true, &ord);
        if (dn) {
            size_t k = j + 1;
            if (at(k) == L"of") ++k;
            const int mo = monthFromWord(at(k));
            if (mo) {
                h.kind = DayHit::Absolute; h.m = mo; h.d = dn; ++k;
                if (at(k).size() == 4 && isDigitsOnly(at(k))) { int y = std::stoi(at(k)); if (y >= 2000 && y < 2200) { h.y = y; ++k; } }
                return done(k);
            }
            // "the 5th" / "on the 5th": day of the current / next month
            if (ord && (a == L"the" || a == L"on" || at(i) == L"the")) {
                h.kind = DayHit::Absolute; h.d = dn; h.m = 0;
                return done(j + 1);
            }
        }
    }
    // december 25 [2026] / dec 25th / december the 25th
    {
        const int mo = monthFromWord(at(j));
        if (mo) {
            size_t k = j + 1;
            if (at(k) == L"the") ++k;
            const int dn = dayNumber(at(k), true);
            if (dn) {
                h.kind = DayHit::Absolute; h.m = mo; h.d = dn; ++k;
                if (at(k).size() == 4 && isDigitsOnly(at(k))) { int y = std::stoi(at(k)); if (y >= 2000 && y < 2200) { h.y = y; ++k; } }
                return done(k);
            }
        }
    }
    (void)now;
    return h;
}

struct PodHit { bool found = false; int pod = 0; size_t first = 0, next = 0; };
inline PodHit podAt(const std::vector<Tok>& t, size_t i) {
    PodHit h;
    size_t j = i;
    auto at = [&](size_t k) -> std::wstring { return k < t.size() ? t[k].s : std::wstring(); };
    if (at(j) == L"in" || at(j) == L"this" || at(j) == L"during" || at(j) == L"at" || at(j) == L"early" || at(j) == L"late") {
        ++j;
        if (at(j) == L"the") ++j;
    } else if (at(j) == L"the") ++j;
    const int p = partOfDayWord(at(j));
    if (p) { h.found = true; h.pod = p; h.first = i; h.next = j + 1; }
    // "end of (the) day"
    if (!h.found && at(i) == L"end" && at(i + 1) == L"of") {
        size_t k = i + 2;
        if (at(k) == L"the") ++k;
        if (at(k) == L"day") { h.found = true; h.pod = 6; h.first = i; h.next = k + 1; }
    }
    return h;
}

// ---------------------------------------------------------------------------------------------------------------------
//  the whole "when" of a sentence
// ---------------------------------------------------------------------------------------------------------------------
struct When {
    bool found = false;
    bool hasTime = false;                 // false: date only (all-day)
    bool isDuration = false;              // "in 2 hours"
    long long durSecs = 0;
    LocalTime t;                          // resolved local date/time (time part is 00:00 when !hasTime)
    std::vector<std::pair<size_t, size_t>> spans;   // character ranges of the words that expressed it
};

struct WhenOptions {
    bool dayFirst = true;        // 5/11 means 5 November
    bool durationNeedsLead = true;
    bool wantDuration = true;
    bool preferAm = false;       // alarms: "at 6" means 6 AM
};

inline When findWhen(const std::wstring& low, const LocalTime& now, const WhenOptions& opt = WhenOptions()) {
    When w;
    const std::vector<Tok> t = tokenize(low);
    bool haveDur = false, haveClock = false, haveDay = false, havePod = false;
    DurHit dur; ClockHit clk; DayHit day; PodHit pod;
    auto addSpan = [&](size_t first, size_t next) {
        if (next > first && next <= t.size()) w.spans.push_back({ t[first].b, t[next - 1].e });
    };
    for (size_t i = 0; i < t.size();) {
        if (!haveDur && opt.wantDuration) {
            DurHit d = durationAt(t, i, opt.durationNeedsLead);
            if (d.found) { haveDur = true; dur = d; addSpan(d.first, d.next); i = d.next; continue; }
        }
        if (!haveDay) {
            DayHit d = dayAt(t, i, opt.dayFirst, now);
            if (d.found) { haveDay = true; day = d; addSpan(d.first, d.next); i = d.next; continue; }
        }
        if (!haveClock) {
            ClockHit c = clockAt(t, i);
            if (c.found) { haveClock = true; clk = c; addSpan(c.first, c.next); i = c.next; continue; }
        }
        if (!havePod) {
            PodHit p = podAt(t, i);
            if (p.found) { havePod = true; pod = p; addSpan(p.first, p.next); i = p.next; continue; }
        }
        ++i;
    }
    if (!haveDur && !haveClock && !haveDay && !havePod) return w;

    // ---- a duration decides everything unless it is whole days/weeks ("in 3 days at 5pm")
    if (haveDur) {
        w.found = true;
        w.isDuration = true;
        w.durSecs = (long long)std::llround(dur.secs);
        if (!dur.coarse) {
            w.t = fromSecs(toSecs(now) + w.durSecs);
            w.hasTime = true;
            return w;
        }
        LocalTime base = fromSecs(toSecs(now) + w.durSecs);
        w.t = base;
        w.hasTime = haveClock;
        if (haveClock) { w.t.hh = clk.hh; w.t.mm = clk.mm; w.t.ss = 0; }
        else { w.t.hh = w.t.mm = w.t.ss = 0; }
        return w;
    }

    w.found = true;
    int podEff = havePod ? pod.pod : 0;
    if (haveDay && day.pod) podEff = day.pod;

    // ---- the time of day
    int hh = -1, mm = 0;
    bool timeKnown = false;
    if (haveClock) {
        hh = clk.hh; mm = clk.mm; timeKnown = true;
        if (!clk.explicitHalf && hh >= 1 && hh <= 12) {
            if (podEff == 2 || podEff == 3 || podEff == 4 || podEff == 5) { if (hh < 12) hh += 12; }
            else if (podEff == 1) { if (hh == 12) hh = 0; }
        }
    } else if (podEff) {
        static const int pt[] = { 0, 9, 15, 18, 21, 20, 17 };
        hh = pt[podEff]; mm = 0; timeKnown = true;
    }

    // ---- the day
    LocalTime date = now;
    date.hh = date.mm = date.ss = 0;
    bool dayKnown = haveDay;
    if (haveDay) {
        switch (day.kind) {
            case DayHit::Offset: date = addDays(date, day.offset); break;
            case DayHit::NextMonth: date = addMonths(date, 1); break;
            case DayHit::Weekday: {
                const int cur = weekdayOf(date.y, date.m, date.d);
                int ahead = (day.weekday - cur + 7) % 7;
                if (ahead == 0) {
                    // today: a later time today still counts, otherwise next week
                    bool laterToday = timeKnown && (hh * 60 + mm) > (now.hh * 60 + now.mm) && !day.nextWeek;
                    if (!laterToday) ahead = 7;
                }
                date = addDays(date, ahead);
                break;
            }
            case DayHit::Absolute: {
                int y = day.y, m = day.m, d = day.d;
                if (m == 0) {   // "the 5th"
                    int mo = now.m, yo = now.y;
                    if (d < now.d) { ++mo; if (mo > 12) { mo = 1; ++yo; } }
                    m = mo; y = yo;
                } else if (y == 0) {
                    y = now.y;
                    if (daysFromCivil(y, m, std::min(d, daysInMonth(y, m))) < daysFromCivil(now.y, now.m, now.d)) ++y;
                }
                date.y = y; date.m = m; date.d = std::min(d, daysInMonth(y, m));
                break;
            }
            default: break;
        }
    }

    // time with no day: the next time that is still ahead
    if (timeKnown && !dayKnown) {
        if (haveClock && !clk.explicitHalf && hh >= 1 && hh <= 12 && podEff == 0) {
            // "at 5" / "at 12:45" with no am/pm: the next such time that is still ahead, preferring waking hours (7:00-22:59)
            const int nowMin = now.hh * 60 + now.mm;
            const int cand[2] = { (hh % 12) * 60 + mm, opt.preferAm ? -1 : (hh % 12 + 12) * 60 + mm };
            int pick = -1, pickDay = 0, fallback = -1, fallbackDay = 0;
            for (int dayOff = 0; dayOff < 2 && pick < 0; ++dayOff) {
                for (int c = 0; c < 2; ++c) {
                    const int mins = cand[c];
                    if (mins < 0) continue;
                    if (opt.preferAm) { if (dayOff == 0 && mins <= nowMin) continue; pick = mins; pickDay = dayOff; break; }
                    if (dayOff == 0 && mins <= nowMin) continue;
                    if (fallback < 0) { fallback = mins; fallbackDay = dayOff; }
                    if (mins >= 7 * 60 && mins < 23 * 60) { pick = mins; pickDay = dayOff; break; }
                }
            }
            if (pick < 0) { pick = fallback; pickDay = fallbackDay; }
            hh = pick / 60; mm = pick % 60;
            date = addDays(date, pickDay);
        } else if (hh * 60 + mm <= now.hh * 60 + now.mm) {
            date = addDays(date, 1);
        }
    } else if (timeKnown && dayKnown && haveClock && !clk.explicitHalf && podEff == 0 && hh >= 1 && hh <= 6 && !opt.preferAm) {
        hh += 12;   // "tomorrow at 5" -> 5 PM
    }

    w.t = date;
    if (timeKnown) { w.t.hh = hh; w.t.mm = mm; w.hasTime = true; }
    return w;
}

// "today at 4:25 PM" / "tomorrow" / "Friday, Nov 6 at 3:00 PM"
inline std::wstring describeWhen(const When& w, const LocalTime& now) {
    if (!w.found) return L"";
    std::wstring s = fmtDate(w.t, now);
    if (w.hasTime) s += L" at " + fmtClock(w.t.hh, w.t.mm);
    return s;
}

inline std::wstring formatDuration(long long secs) {
    if (secs < 0) secs = 0;
    const long long d = secs / 86400, h = (secs % 86400) / 3600, m = (secs % 3600) / 60, s = secs % 60;
    std::vector<std::wstring> p;
    auto add = [&](long long v, const wchar_t* one, const wchar_t* many) { if (v > 0) p.push_back(itow(v) + L" " + (v == 1 ? one : many)); };
    add(d, L"day", L"days"); add(h, L"hour", L"hours"); add(m, L"minute", L"minutes");
    if (d == 0 && h == 0) add(s, L"second", L"seconds");
    if (p.empty()) return L"0 seconds";
    std::wstring out = p[0];
    for (size_t i = 1; i < p.size(); ++i) out += (i + 1 == p.size() ? L" and " : L", ") + p[i];
    return out;
}

// remove the given character ranges from s
inline std::wstring eraseSpans(std::wstring s, std::vector<std::pair<size_t, size_t>> spans) {
    std::sort(spans.begin(), spans.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (auto& sp : spans) if (sp.second <= s.size() && sp.first < sp.second) s.erase(sp.first, sp.second - sp.first);
    return s;
}

} // namespace assistant
