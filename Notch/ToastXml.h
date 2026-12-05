#pragma once
// ToastXml.h -- everything about a Windows toast payload that can be decided WITHOUT calling
// Windows: a tolerant XML scanner, "which text is the title / message", "which <image> is the
// sender's avatar", turning an image src into a file/URL, and the safety checks for click-through.
// Header-only, standard C++ only, so it is unit-tested off-Windows (tests/test_toastxml.cpp).
//
// Payload shapes this handles (all seen in the wild):
//   Electron (Discord, Slack, Teams): avatar = file:///...Temp/xxx.png in appLogoOverride
//   Chromium (Brave, Chrome, Edge):   avatar = https://... in appLogoOverride, origin as attribution
//   Packaged apps (WhatsApp):         avatar = ms-appdata:///local/... (resolved into Packages\<PFN>)
//   System toasts:                    text only, launch="ms-settings:..." activationType="protocol"

#include <cstdint>
#include <string>
#include <vector>

namespace toastxml {

struct Text  { std::string text, placement; };
struct Image { std::string src, placement, hintCrop; };
struct Toast {
    bool ok = false;                 // a <toast> element was seen
    std::string activationType, launch;
    std::vector<Text> texts;
    std::vector<Image> images;
};
struct Message { std::string title, body; };

inline std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
}

// &amp; &lt; &gt; &quot; &apos; &#N; &#xH;  (unknown entities are kept literally)
inline std::string decodeEntities(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        size_t semi = s.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 10) { out += s[i]; continue; }
        std::string ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") out += '&';
        else if (ent == "lt") out += '<';
        else if (ent == "gt") out += '>';
        else if (ent == "quot") out += '"';
        else if (ent == "apos") out += '\'';
        else if (ent.size() >= 2 && ent[0] == '#') {
            bool hex = (ent[1] == 'x' || ent[1] == 'X');
            uint32_t cp = 0; bool good = ent.size() > (hex ? 2u : 1u);
            for (size_t k = hex ? 2 : 1; k < ent.size() && good; ++k) {
                char c = ent[k]; int d;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (hex && c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else if (hex && c >= 'A' && c <= 'F') d = c - 'A' + 10;
                else { good = false; break; }
                cp = cp * (hex ? 16 : 10) + (uint32_t)d;
                if (cp > 0x10FFFF) { good = false; break; }
            }
            if (!good) { out += s[i]; continue; }
            appendUtf8(out, cp);
        } else { out += s[i]; continue; }
        i = semi;
    }
    return out;
}

inline int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
inline std::string percentDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
            out += (char)(hexVal(s[i + 1]) * 16 + hexVal(s[i + 2]));
            i += 2;
        } else out += s[i];
    }
    return out;
}

namespace detail {
inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

struct Attr { std::string name, value; };

// Parses a start tag beginning right after '<'. Returns the index just past the tag.
inline size_t parseTag(const std::string& s, size_t i, std::string& name, std::vector<Attr>& attrs, bool& selfClose) {
    const size_t n = s.size();
    name.clear(); attrs.clear(); selfClose = false;
    while (i < n && !isSpace(s[i]) && s[i] != '>' && s[i] != '/') name += s[i++];
    while (i < n) {
        while (i < n && isSpace(s[i])) ++i;
        if (i >= n) break;
        if (s[i] == '>') return i + 1;
        if (s[i] == '/') { selfClose = true; ++i; continue; }
        Attr a;
        while (i < n && !isSpace(s[i]) && s[i] != '=' && s[i] != '>' && s[i] != '/') a.name += s[i++];
        while (i < n && isSpace(s[i])) ++i;
        if (i < n && s[i] == '=') {
            ++i;
            while (i < n && isSpace(s[i])) ++i;
            if (i < n && (s[i] == '"' || s[i] == '\'')) {
                char q = s[i++];
                size_t e = s.find(q, i);
                if (e == std::string::npos) { a.value = decodeEntities(s.substr(i)); i = n; }
                else { a.value = decodeEntities(s.substr(i, e - i)); i = e + 1; }
            } else {
                while (i < n && !isSpace(s[i]) && s[i] != '>') a.value += s[i++];
                a.value = decodeEntities(a.value);
            }
        }
        if (!a.name.empty()) attrs.push_back(std::move(a));
        else if (i < n && s[i] != '>' && s[i] != '/') ++i; // stray character: always make progress
    }
    return n;
}

inline std::string attr(const std::vector<Attr>& v, const char* name) {
    for (const auto& a : v) if (lower(a.name) == name) return a.value;
    return {};
}
} // namespace detail

inline Toast parse(const std::string& in) {
    Toast t;
    size_t i = 0;
    const size_t n = in.size();
    if (n >= 3 && (unsigned char)in[0] == 0xEF && (unsigned char)in[1] == 0xBB && (unsigned char)in[2] == 0xBF) i = 3;

    std::string name; std::vector<detail::Attr> attrs; bool selfClose = false;
    while (i < n) {
        size_t lt = in.find('<', i);
        if (lt == std::string::npos) break;
        i = lt + 1;
        if (in.compare(i, 3, "!--") == 0) { size_t e = in.find("-->", i + 3); if (e == std::string::npos) break; i = e + 3; continue; }
        if (in.compare(i, 8, "![CDATA[") == 0) { size_t e = in.find("]]>", i + 8); if (e == std::string::npos) break; i = e + 3; continue; }
        if (i < n && (in[i] == '?' || in[i] == '!')) { size_t e = in.find('>', i); if (e == std::string::npos) break; i = e + 1; continue; }
        if (i < n && in[i] == '/') { size_t e = in.find('>', i); if (e == std::string::npos) break; i = e + 1; continue; }

        i = detail::parseTag(in, i, name, attrs, selfClose);
        std::string tag = lower(name);
        if (tag == "toast") {
            t.ok = true;
            t.launch = detail::attr(attrs, "launch");
            t.activationType = detail::attr(attrs, "activationtype");
        } else if (tag == "image") {
            Image im;
            im.src = detail::attr(attrs, "src");
            im.placement = detail::attr(attrs, "placement");
            im.hintCrop = detail::attr(attrs, "hint-crop");
            if (!im.src.empty()) t.images.push_back(std::move(im));
        } else if (tag == "text" && !selfClose) {
            Text tx;
            tx.placement = detail::attr(attrs, "placement");
            std::string raw;
            while (i < n) {                                    // collect until </text> (or end of input)
                size_t nx = in.find('<', i);
                if (nx == std::string::npos) { raw += in.substr(i); i = n; break; }
                raw += in.substr(i, nx - i);
                if (in.compare(nx, 9, "<![CDATA[") == 0) {
                    size_t e = in.find("]]>", nx + 9);
                    std::string cd = in.substr(nx + 9, e == std::string::npos ? std::string::npos : e - nx - 9);
                    // CDATA is literal: protect it from the entity pass below
                    std::string protectedCd;
                    for (char c : cd) { if (c == '&') protectedCd += "&amp;"; else if (c == '<') protectedCd += "&lt;"; else protectedCd += c; }
                    raw += protectedCd;
                    i = (e == std::string::npos) ? n : e + 3;
                    continue;
                }
                if (in.compare(nx, 4, "<!--") == 0) { size_t e = in.find("-->", nx + 4); i = (e == std::string::npos) ? n : e + 3; continue; }
                if (in.compare(nx, 2, "</") == 0) { size_t e = in.find('>', nx); i = (e == std::string::npos) ? n : e + 1; break; }
                size_t e = in.find('>', nx + 1);                // some other tag inside <text>: skip it
                i = (e == std::string::npos) ? n : e + 1;
            }
            tx.text = decodeEntities(raw);
            t.texts.push_back(std::move(tx));
        }
    }
    return t;
}

// One line: newlines/tabs -> spaces, runs of spaces collapsed, ends trimmed.
inline std::string flatten(const std::string& s) {
    std::string out;
    bool pendingSpace = false;
    for (char c : s) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') { pendingSpace = !out.empty(); continue; }
        if (pendingSpace) { out += ' '; pendingSpace = false; }
        out += c;
    }
    return out;
}

// title = first text; body = the rest joined with spaces. Attribution lines ("mail.example.com")
// are dropped: they are the source, not the message.
inline Message pickMessage(const Toast& t) {
    Message m;
    bool haveTitle = false;
    for (const auto& tx : t.texts) {
        if (lower(tx.placement) == "attribution") continue;
        std::string f = flatten(tx.text);
        if (f.empty()) continue;
        if (!haveTitle) { m.title = f; haveTitle = true; }
        else { if (!m.body.empty()) m.body += ' '; m.body += f; }
    }
    return m;
}

// The sender's picture: the app-logo slot, or (failing that) a circle-cropped image with no
// other placement. A hero / inline picture is content, not an avatar.
inline std::string pickAvatarSrc(const Toast& t) {
    for (const auto& im : t.images) if (lower(im.placement) == "applogooverride") return im.src;
    for (const auto& im : t.images)
        if (im.placement.empty() && lower(im.hintCrop) == "circle") return im.src;
    return {};
}

enum class SrcKind { None, File, Http };
struct SrcRef { SrcKind kind = SrcKind::None; std::string value; };

inline bool hasDotDotSegment(const std::string& p) {
    size_t i = 0;
    while (i <= p.size()) {
        size_t e = p.find_first_of("/\\", i);
        if (e == std::string::npos) e = p.size();
        if (p.compare(i, e - i, "..") == 0 && e - i == 2) return true;
        i = e + 1;
    }
    return false;
}

// Turns a toast image src into something loadable. localAppData is the user's %LOCALAPPDATA%
// (backslashes, no trailing slash). Never returns UNC paths, script/other schemes, or anything
// that climbs out of a package folder.
inline SrcRef resolveImageSrc(const std::string& srcIn, const std::string& aumid, const std::string& localAppData) {
    SrcRef r;
    std::string src = srcIn;
    while (!src.empty() && detail::isSpace(src.front())) src.erase(src.begin());
    while (!src.empty() && detail::isSpace(src.back())) src.pop_back();
    if (src.empty() || src.size() > 2048) return r;
    std::string ls = lower(src);

    if (ls.rfind("http://", 0) == 0 || ls.rfind("https://", 0) == 0) { r.kind = SrcKind::Http; r.value = src; return r; }

    auto isDrivePath = [](const std::string& p) {
        return p.size() >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
    };
    auto normalize = [](std::string p) { for (auto& c : p) if (c == '/') c = '\\'; return p; };

    if (ls.rfind("file:///", 0) == 0) {
        std::string p = percentDecode(src.substr(8));
        if (!isDrivePath(p)) return r; // file://server/share (UNC) and friends are refused
        r.kind = SrcKind::File; r.value = normalize(p); return r;
    }
    if (ls.rfind("ms-appdata:///", 0) == 0) {
        std::string rest = src.substr(14);
        size_t slash = rest.find('/');
        std::string scope = lower(slash == std::string::npos ? rest : rest.substr(0, slash));
        std::string tail = percentDecode(slash == std::string::npos ? "" : rest.substr(slash + 1));
        size_t q = tail.find_first_of("?#"); if (q != std::string::npos) tail.resize(q);
        const char* folder = scope == "local" ? "LocalState" : scope == "roaming" ? "RoamingState" : scope == "temp" ? "TempState" : nullptr;
        size_t bang = aumid.find('!');
        if (!folder || bang == std::string::npos || bang == 0 || tail.empty() || localAppData.empty()) return r;
        std::string pfn = aumid.substr(0, bang);
        if (pfn.find('_') == std::string::npos) return r;   // not a package family name: unpackaged app
        if (hasDotDotSegment(tail)) return r;
        r.kind = SrcKind::File;
        r.value = localAppData + "\\Packages\\" + pfn + "\\" + folder + "\\" + normalize(tail);
        return r;
    }
    if (isDrivePath(src)) {
        if (hasDotDotSegment(src)) return r;
        r.kind = SrcKind::File; r.value = normalize(src); return r;
    }
    return r; // ms-appx, javascript:, data:, \\unc, relative paths, ...
}

inline bool validAumid(const std::string& a) {
    if (a.empty() || a.size() > 256) return false;
    for (char c : a) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '!' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// May a click on the popup open toast.launch? Only for activationType="protocol", only a plain
// URI, and never a scheme that runs code / opens local files. (Same trust as clicking the real
// toast, but a click on OUR popup shouldn't be able to do more than that.)
inline bool safeProtocolLaunch(const Toast& t, std::string* uriOut) {
    if (lower(t.activationType) != "protocol") return false;
    const std::string& u = t.launch;
    if (u.empty() || u.size() > 2048) return false;
    for (unsigned char c : u) if (c < 0x20 || c == 0x7F) return false;
    size_t colon = u.find(':');
    if (colon == std::string::npos || colon < 2) return false;   // "nocolon", and "C:" drive letters
    std::string scheme = lower(u.substr(0, colon));
    if (!(scheme[0] >= 'a' && scheme[0] <= 'z')) return false;
    for (char c : scheme)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return false;
    static const char* deny[] = { "file", "javascript", "vbscript", "data", "ms-msdt", "msdt", "search", "search-ms",
                                  "ms-officecmd", "ms-appinstaller", "ms-cxh", "ms-cxh-full", "ms-its", "ms-itss",
                                  "mk", "res", "about", "mhtml", "jar", "shell" };
    for (const char* d : deny) if (scheme == d) return false;
    if (uriOut) *uriOut = u;
    return true;
}

} // namespace toastxml
