#pragma once
// AssistantCalc.h -- portable calculator + unit converter for the Notch assistant ("what's 15% of 80", "5 miles in km").

#include "AssistantTime.h"

#include <cmath>
#include <regex>

namespace assistant {

inline std::wstring fmtNumber(double v) {
    if (std::isnan(v)) return L"not a number";
    if (std::isinf(v)) return v > 0 ? L"infinity" : L"-infinity";
    if (std::fabs(v) < 1e15 && v == std::floor(v)) {
        wchar_t buf[40];
        std::swprintf(buf, 40, L"%.0f", v);
        return buf;
    }
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%.10g", v);
    std::wstring s = buf;
    if (s.find(L'e') != std::wstring::npos) return s;
    if (s.find(L'.') != std::wstring::npos) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    return s;
}

inline std::wstring replaceAll(std::wstring s, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::wstring::npos) { s.replace(pos, from.size(), to); pos += to.size(); }
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
//  expression evaluator
// ---------------------------------------------------------------------------------------------------------------------
class ExprParser {
public:
    explicit ExprParser(const std::wstring& s) : s_(s) {}
    bool parse(double& out) {
        skip();
        if (!expr(out)) return false;
        skip();
        return ok_ && p_ == s_.size() && !divZero_;
    }
    bool divideByZero() const { return divZero_; }
private:
    const std::wstring& s_;
    size_t p_ = 0;
    bool ok_ = true, divZero_ = false;
    int depth_ = 0;

    void skip() { while (p_ < s_.size() && s_[p_] == L' ') ++p_; }
    bool eat(wchar_t c) { skip(); if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; } return false; }
    bool word(const wchar_t* w) {
        skip();
        const size_t n = wcslen(w);
        if (s_.compare(p_, n, w) == 0 && (p_ + n >= s_.size() || !std::iswalpha((wint_t)s_[p_ + n]))) { p_ += n; return true; }
        return false;
    }
    bool expr(double& v) {
        if (++depth_ > 60) return false;
        if (!term(v)) return false;
        for (;;) {
            if (eat(L'+')) { double r; if (!term(r)) return false; v += r; }
            else if (eat(L'-')) { double r; if (!term(r)) return false; v -= r; }
            else break;
        }
        --depth_;
        return true;
    }
    bool term(double& v) {
        if (!power(v)) return false;
        for (;;) {
            if (eat(L'*')) { double r; if (!power(r)) return false; v *= r; }
            else if (eat(L'/')) { double r; if (!power(r)) return false; if (r == 0) { divZero_ = true; return false; } v /= r; }
            else if (word(L"mod")) { double r; if (!power(r)) return false; if (r == 0) { divZero_ = true; return false; } v = std::fmod(v, r); }
            else break;
        }
        return true;
    }
    bool power(double& v) {
        if (!unary(v)) return false;
        if (eat(L'^')) { double r; if (!power(r)) return false; v = std::pow(v, r); }
        return true;
    }
    bool unary(double& v) {
        if (eat(L'-')) { if (!unary(v)) return false; v = -v; return true; }
        if (eat(L'+')) return unary(v);
        if (!primary(v)) return false;
        skip();
        while (p_ < s_.size() && s_[p_] == L'%') { ++p_; v /= 100.0; skip(); }
        return true;
    }
    bool primary(double& v) {
        skip();
        if (p_ >= s_.size()) return false;
        if (s_[p_] == L'(') {
            ++p_;
            if (!expr(v)) return false;
            return eat(L')');
        }
        if ((s_[p_] >= L'0' && s_[p_] <= L'9') || s_[p_] == L'.') {
            size_t q = p_;
            while (q < s_.size() && ((s_[q] >= L'0' && s_[q] <= L'9') || s_[q] == L'.')) ++q;
            const std::wstring num = s_.substr(p_, q - p_);
            double x;
            if (!parseNumberTok(num, x)) return false;
            v = x; p_ = q;
            return true;
        }
        if (word(L"pi")) { v = 3.14159265358979323846; return true; }
        if (word(L"e")) { v = 2.71828182845904523536; return true; }
        struct F { const wchar_t* n; double (*f)(double); };
        static const F fs[] = { { L"sqrt", [](double x) { return std::sqrt(x); } }, { L"abs", [](double x) { return std::fabs(x); } },
                                { L"sin", [](double x) { return std::sin(x * 3.14159265358979323846 / 180); } },
                                { L"cos", [](double x) { return std::cos(x * 3.14159265358979323846 / 180); } },
                                { L"tan", [](double x) { return std::tan(x * 3.14159265358979323846 / 180); } },
                                { L"ln", [](double x) { return std::log(x); } }, { L"log", [](double x) { return std::log10(x); } },
                                { L"round", [](double x) { return std::round(x); } }, { L"floor", [](double x) { return std::floor(x); } },
                                { L"ceil", [](double x) { return std::ceil(x); } } };
        for (const auto& f : fs) {
            if (word(f.n)) {
                double x;
                skip();
                if (p_ < s_.size() && s_[p_] == L'(') { ++p_; if (!expr(x)) return false; if (!eat(L')')) return false; }
                else if (!unary(x)) return false;
                v = f.f(x);
                return true;
            }
        }
        return false;
    }
};

// words -> symbols, number words -> digits. Returns an expression string the parser understands, or empty.
inline std::wstring mathNormalize(std::wstring s) {
    s = L" " + s + L" ";
    for (auto& pr : std::vector<std::pair<const wchar_t*, const wchar_t*>>{
             { L" multiplied by ", L" * " }, { L" divided by ", L" / " }, { L" to the power of ", L" ^ " }, { L" to the power ", L" ^ " },
             { L" raised to ", L" ^ " }, { L" over ", L" / " }, { L" times ", L" * " }, { L" plus ", L" + " }, { L" minus ", L" - " },
             { L" modulo ", L" mod " }, { L" squared", L" ^ 2 " }, { L" cubed", L" ^ 3 " }, { L"\u00d7", L" * " }, { L"\u00f7", L" / " },
             { L" point ", L"." }, { L" x ", L" * " }, { L"square root of ", L" sqrt " }, { L"square root ", L" sqrt " },
             { L" sqrt of ", L" sqrt " }, { L" negative ", L" -" }, { L" percent", L"%" }, { L" per cent", L"%" } })
        s = replaceAll(s, pr.first, pr.second);
    // "20% of 80" -> "(20/100) * 80"
    {
        static const std::wregex pc(L"(\\d+(?:\\.\\d+)?)\\s*%\\s*of\\s*", std::wregex::ECMAScript);
        s = std::regex_replace(s, pc, L"($1/100) * ");
    }
    // number words
    std::vector<Tok> toks;
    {
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && s[i] == L' ') ++i;
            size_t b = i;
            while (i < s.size() && s[i] != L' ') ++i;
            if (i > b) toks.push_back({ s.substr(b, i - b), b, i });
        }
    }
    std::wstring out;
    for (size_t i = 0; i < toks.size();) {
        double v; size_t n;
        if (!isDigitsOnly(toks[i].s) && plainNumberAt(toks, i, v, n) && !parseNumberTok(toks[i].s, v)) {
            out += fmtNumber(v) + L" ";
            i += n;
        } else { out += toks[i].s + L" "; ++i; }
    }
    return collapseSpaces(out);
}

// true when `low` is a calculation ("what's 12 * 7", "15% of 80", "sqrt 144", "two plus two")
inline bool tryCalc(const std::wstring& lowIn, std::wstring& answer) {
    std::wstring s = lowIn;
    // strip the lead-in
    static const std::wregex lead(L"^(?:what(?:'s| is| are)?|whats|calculate|compute|calc|solve|work out|how much is|evaluate|tell me|math|equals?|=)\\s*", std::wregex::ECMAScript);
    s = std::regex_replace(s, lead, L"");
    s = std::regex_replace(s, lead, L"");
    while (!s.empty() && (s.back() == L'?' || s.back() == L'=' || s.back() == L'.' || s.back() == L' ')) s.pop_back();
    if (s.empty() || s.size() > 120) return false;
    const std::wstring e = mathNormalize(s);
    if (e.empty()) return false;
    // only math characters and known words may remain
    bool hasDigit = false, hasOp = false;
    for (size_t i = 0; i < e.size();) {
        const wchar_t c = e[i];
        if ((c >= L'0' && c <= L'9') || c == L'.') { hasDigit = true; ++i; continue; }
        if (c == L' ' || c == L'(' || c == L')') { ++i; continue; }
        if (c == L'+' || c == L'-' || c == L'*' || c == L'/' || c == L'^' || c == L'%') { if (c != L'-' || i > 0) hasOp = true; ++i; continue; }
        if (std::iswalpha((wint_t)c)) {
            size_t j = i;
            while (j < e.size() && std::iswalpha((wint_t)e[j])) ++j;
            const std::wstring w = e.substr(i, j - i);
            static const wchar_t* ok[] = { L"sqrt", L"abs", L"sin", L"cos", L"tan", L"ln", L"log", L"round", L"floor", L"ceil", L"pi", L"e", L"mod" };
            bool found = false;
            for (const wchar_t* k : ok) if (w == k) found = true;
            if (!found) return false;
            if (w == L"pi" || w == L"e") hasDigit = true; else hasOp = true;
            i = j; continue;
        }
        return false;
    }
    if (!hasDigit || !hasOp) return false;
    double v = 0;
    ExprParser p(e);
    if (!p.parse(v)) {
        if (p.divideByZero()) { answer = L"You can't divide by zero."; return true; }
        return false;
    }
    answer = fmtNumber(v);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
//  unit conversion
// ---------------------------------------------------------------------------------------------------------------------
struct UnitDef { const wchar_t* names; int cat; double toBase; const wchar_t* label; };
inline const std::vector<UnitDef>& unitTable() {
    static const std::vector<UnitDef> t = {
        // length (base: metre)
        { L"mm|millimeter|millimeters|millimetre|millimetres", 0, 0.001, L"mm" }, { L"cm|centimeter|centimeters|centimetre|centimetres", 0, 0.01, L"cm" },
        { L"m|meter|meters|metre|metres", 0, 1, L"m" }, { L"km|kilometer|kilometers|kilometre|kilometres|kms", 0, 1000, L"km" },
        { L"in|inch|inches", 0, 0.0254, L"in" }, { L"ft|foot|feet", 0, 0.3048, L"ft" }, { L"yd|yard|yards", 0, 0.9144, L"yd" },
        { L"mi|mile|miles", 0, 1609.344, L"mi" }, { L"nmi|nautical mile|nautical miles", 0, 1852, L"nmi" },
        // mass (base: kilogram)
        { L"mg|milligram|milligrams", 1, 1e-6, L"mg" }, { L"g|gram|grams|gr", 1, 0.001, L"g" }, { L"kg|kilo|kilos|kilogram|kilograms|kgs", 1, 1, L"kg" },
        { L"oz|ounce|ounces", 1, 0.028349523125, L"oz" }, { L"lb|lbs|pound|pounds", 1, 0.45359237, L"lb" }, { L"st|stone|stones", 1, 6.35029318, L"st" },
        { L"t|tonne|tonnes|metric ton|metric tons", 1, 1000, L"t" },
        // volume (base: litre)
        { L"ml|milliliter|milliliters|millilitre|millilitres", 2, 0.001, L"ml" }, { L"l|liter|liters|litre|litres", 2, 1, L"l" },
        { L"tsp|teaspoon|teaspoons", 2, 0.00492892159375, L"tsp" }, { L"tbsp|tablespoon|tablespoons", 2, 0.01478676478125, L"tbsp" },
        { L"floz|fl oz|fluid ounce|fluid ounces", 2, 0.0295735295625, L"fl oz" }, { L"cup|cups", 2, 0.2365882365, L"cups" },
        { L"pt|pint|pints", 2, 0.473176473, L"pt" }, { L"qt|quart|quarts", 2, 0.946352946, L"qt" }, { L"gal|gallon|gallons", 2, 3.785411784, L"gal" },
        // time (base: second)
        { L"sec|secs|second|seconds", 3, 1, L"seconds" }, { L"min|mins|minute|minutes", 3, 60, L"minutes" }, { L"h|hr|hrs|hour|hours", 3, 3600, L"hours" },
        { L"day|days", 3, 86400, L"days" }, { L"week|weeks", 3, 604800, L"weeks" }, { L"year|years", 3, 31557600, L"years" },
        // speed (base: m/s)
        { L"m/s|mps|meters per second", 4, 1, L"m/s" }, { L"km/h|kph|kmh|kmph|kilometers per hour", 4, 0.277777778, L"km/h" },
        { L"mph|miles per hour|miles an hour", 4, 0.44704, L"mph" }, { L"knot|knots|kn|kt", 4, 0.514444444, L"knots" },
        // data (base: byte)
        { L"b|byte|bytes", 5, 1, L"bytes" }, { L"kb|kilobyte|kilobytes", 5, 1024, L"KB" }, { L"mb|megabyte|megabytes", 5, 1048576, L"MB" },
        { L"gb|gigabyte|gigabytes|gig|gigs", 5, 1073741824.0, L"GB" }, { L"tb|terabyte|terabytes", 5, 1099511627776.0, L"TB" },
        // area (base: m2)
        { L"sqm|m2|square meter|square meters|square metre|square metres", 6, 1, L"m\u00b2" }, { L"sqft|ft2|square foot|square feet", 6, 0.09290304, L"ft\u00b2" },
        { L"sqkm|km2|square kilometer|square kilometers", 6, 1e6, L"km\u00b2" }, { L"sqmi|mi2|square mile|square miles", 6, 2589988.110336, L"mi\u00b2" },
        { L"acre|acres", 6, 4046.8564224, L"acres" }, { L"hectare|hectares|ha", 6, 10000, L"hectares" },
        // temperature (special)
        { L"c|celsius|centigrade|degrees celsius|degrees c|deg c", 7, 0, L"\u00b0C" }, { L"f|fahrenheit|degrees fahrenheit|degrees f|deg f", 7, 1, L"\u00b0F" },
        { L"k|kelvin", 7, 2, L"K" },
    };
    return t;
}
inline const UnitDef* findUnit(std::wstring name) {
    name = trimStr(name);
    name = replaceAll(name, L"\u00b0", L"");
    name = trimStr(name);
    if (startsWith(name, L"a ")) name = name.substr(2);
    if (startsWith(name, L"an ")) name = name.substr(3);
    if (startsWith(name, L"the ")) name = name.substr(4);
    if (startsWith(name, L"degrees ")) name = trimStr(name.substr(8));
    for (const auto& u : unitTable()) {
        std::wstring names = u.names;
        size_t pos = 0;
        while (pos <= names.size()) {
            size_t e = names.find(L'|', pos);
            if (e == std::wstring::npos) e = names.size();
            if (names.compare(pos, e - pos, name) == 0 && e - pos == name.size()) return &u;
            pos = e + 1;
        }
    }
    return nullptr;
}

inline bool tryConvertUnits(const std::wstring& low, std::wstring& answer) {
    static const std::wregex r1(L"^(?:convert\\s+|what(?:'s| is)\\s+|how much is\\s+)?(-?[\\d.]+|a|an|one)\\s*([a-z\u00b0/ ]+?)\\s+(?:to|in|into|as|equals?|is how many)\\s+([a-z\u00b0/ ]+?)\\??$", std::wregex::ECMAScript);
    static const std::wregex r2(L"^how many\\s+([a-z\u00b0/ ]+?)\\s+(?:are |is )?(?:there )?in\\s+(?:(-?[\\d.]+|a|an|one)\\s*)?([a-z\u00b0/ ]+?)\\??$", std::wregex::ECMAScript);
    std::wsmatch m;
    double val = 0;
    const UnitDef *from = nullptr, *to = nullptr;
    if (std::regex_match(low, m, r1)) {
        const std::wstring num = m[1];
        if (num == L"a" || num == L"an" || num == L"one") val = 1;
        else if (!parseNumberTok(num[0] == L'-' ? num.substr(1) : num, val)) return false;
        else if (num[0] == L'-') val = -val;
        from = findUnit(m[2]); to = findUnit(m[3]);
    } else if (std::regex_match(low, m, r2)) {
        const std::wstring num = m[2].matched ? std::wstring(m[2]) : L"1";
        if (num == L"a" || num == L"an" || num == L"one" || num.empty()) val = 1;
        else if (!parseNumberTok(num[0] == L'-' ? num.substr(1) : num, val)) return false;
        else if (num[0] == L'-') val = -val;
        to = findUnit(m[1]); from = findUnit(m[3]);
    } else return false;
    if (!from || !to || from->cat != to->cat) return false;
    double out;
    if (from->cat == 7) {
        double c;
        if (from->toBase == 0) c = val; else if (from->toBase == 1) c = (val - 32) * 5.0 / 9.0; else c = val - 273.15;
        if (to->toBase == 0) out = c; else if (to->toBase == 1) out = c * 9.0 / 5.0 + 32; else out = c + 273.15;
    } else out = val * from->toBase / to->toBase;
    // round to something readable
    double shown = out;
    if (std::fabs(out) >= 1) shown = std::round(out * 1000.0) / 1000.0;
    else if (out != 0) { const double mag = std::pow(10.0, 4 - std::ceil(std::log10(std::fabs(out)))); shown = std::round(out * mag) / mag; }
    answer = fmtNumber(val) + L" " + from->label + L" = " + fmtNumber(shown) + L" " + to->label;
    return true;
}

} // namespace assistant
