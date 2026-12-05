#pragma once
// Brain.h -- the notch's local "it just knows" engine. No AI model, no network, no Windows headers:
// plain statistics over a small log, so it costs microseconds per event and is unit-tested anywhere
// (tests/test_brain.cpp:  g++ -std=c++17 -I.. tests/test_brain.cpp -o t && ./t).
//
// Four small models, one gate:
//
//   ReplyMemory  "what you said back, to whom, to what".  Every (their message -> your reply) pair is kept.
//                A new message is turned into a sparse feature vector (words, bigrams, emoji and a few
//                SIGNALS such as laugh / question / thanks) and compared against the past pairs: the replies
//                you actually gave to similar messages, weighted by similarity, by recency and by whether it
//                was THIS person, win.  It never writes text of its own -- it only recalls yours -- so a
//                suggestion always sounds like you ("lmao" to one friend, "haha sure" to your boss).
//   HabitModel   frequency x recency decay, a time-of-day/weekday histogram, and "after A comes B" chains.
//                Drives "play it again", "you usually open X now".
//   PasteModel   "copied in app X -> usually pasted into app Y".
//   Gate         decides HOW LOUDLY (or whether) a suggestion may speak: Drop / Silent / Pulse / Pop, from its
//                confidence and urgency, what you are doing right now, cool-downs, a daily budget and -- the part
//                that makes it feel personal over time -- how often YOU accepted that kind of suggestion.
//
// Strings are UTF-8 (std::string); the Windows glue converts. Times are unix seconds (double).
// Everything serialises to a plain text blob (Brain::serialize / load); the glue encrypts it with DPAPI.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include "Telemetry.h"
#include <unordered_set>
#include <vector>
#include "Context.h"

namespace brain {

constexpr double DAY = 86400.0;

// 0.5 after `halfLifeDays`, 0.25 after two, ... (age in seconds)
inline double decay(double ageSec, double halfLifeDays) {
    if (ageSec <= 0.0) return 1.0;
    return std::exp2(-ageSec / (halfLifeDays * DAY));
}

// ============================================================ UTF-8 + text helpers
inline std::u32string decodeUtf8(const std::string& s) {
    std::u32string o;
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        char32_t cp; int len;
        if (c < 0x80)              { cp = c;        len = 1; }
        else if ((c >> 5) == 0x06) { cp = c & 0x1F; len = 2; }
        else if ((c >> 4) == 0x0E) { cp = c & 0x0F; len = 3; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; len = 4; }
        else { ++i; continue; }
        if (i + (size_t)len > n) break;
        bool ok = true;
        for (int k = 1; k < len; ++k) {
            unsigned char cc = (unsigned char)s[i + (size_t)k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (ok) { o.push_back(cp); i += (size_t)len; } else ++i;
    }
    return o;
}

inline void appendUtf8(std::string& s, char32_t cp) {
    if (cp < 0x80) s.push_back((char)cp);
    else if (cp < 0x800) { s.push_back((char)(0xC0 | (cp >> 6))); s.push_back((char)(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) { s.push_back((char)(0xE0 | (cp >> 12))); s.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); s.push_back((char)(0x80 | (cp & 0x3F))); }
    else { s.push_back((char)(0xF0 | (cp >> 18))); s.push_back((char)(0x80 | ((cp >> 12) & 0x3F))); s.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); s.push_back((char)(0x80 | (cp & 0x3F))); }
}

inline std::string encodeUtf8(const std::u32string& u) {
    std::string s;
    for (char32_t c : u) appendUtf8(s, c);
    return s;
}

inline bool isEmojiGlue(char32_t c) {   // variation selectors, joiner, skin tones: part of the previous emoji
    return c == 0xFE0F || c == 0xFE0E || c == 0x200D || (c >= 0x1F3FB && c <= 0x1F3FF);
}
inline bool isEmoji(char32_t c) {
    if (isEmojiGlue(c)) return false;
    return (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x2600 && c <= 0x27BF) || (c >= 0x1F000 && c <= 0x1F2FF) ||
           c == 0x2B50 || c == 0x2B55 || c == 0x2764 || c == 0x2B1B || c == 0x2B1C || c == 0x203C || c == 0x2049;
}
inline bool isLetterCp(char32_t c) {   // letters and digits (Latin, Greek, Cyrillic, Hebrew, Arabic, CJK, Hangul)
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (isEmoji(c) || isEmojiGlue(c)) return false;
    return (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || (c >= 0x370 && c <= 0x52F) ||
           (c >= 0x590 && c <= 0x6FF) || (c >= 0x3040 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF);
}
inline char32_t lowerCp(char32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}
inline std::string lowerUtf8(const std::string& s) {
    std::u32string u = decodeUtf8(s);
    for (auto& c : u) c = lowerCp(c);
    return encodeUtf8(u);
}
inline std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}
inline std::string cutChars(const std::string& s, size_t maxCp) {   // at most maxCp code points, never mid-character
    std::u32string u = decodeUtf8(s);
    if (u.size() <= maxCp) return s;
    u.resize(maxCp);
    return encodeUtf8(u);
}

// ============================================================ message features
using FeatureVec = std::vector<std::pair<uint32_t, float>>;   // sorted by hash, L2-normalised

inline uint32_t fnv1a(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) { h ^= c; h *= 16777619u; }
    return h;
}

struct MsgInfo {          // what the message "is", for the gate and for tests
    bool laugh = false, question = false, thanks = false, greet = false, bye = false, emojiOnly = false;
    int words = 0;
};

namespace detail {
inline bool inSet(const std::unordered_set<std::string>& s, const std::string& w) { return s.count(w) != 0; }

inline bool isLaughWord(const std::string& w) {
    static const std::unordered_set<std::string> exact = { "lol", "lmao", "lmfao", "rofl", "kek", "xd", "lul", "lmaoo", "lool", "loll",
                                                          "pmo", "dead", "dying", "bruh" };
    if (inSet(exact, w)) return true;
    std::u32string u = decodeUtf8(w);
    if (u.size() >= 2) {
        bool allHet = true;                                   // Hebrew laugh: ×—×—×—
        for (char32_t c : u) if (c != 0x05D7) { allHet = false; break; }
        if (allHet) return true;
    }
    if (u.size() >= 3) {
        bool hah = true, hasH = false;                        // haha / hehe / hahaha / jaja / ahah
        for (char32_t c : u) {
            if (c == 'h' || c == 'j') hasH = true;
            if (!(c == 'h' || c == 'a' || c == 'e' || c == 'i' || c == 'j')) { hah = false; break; }
        }
        if (hah && hasH) return true;
        bool lo = true;                                       // lol / lool / lolol
        for (char32_t c : u) if (!(c == 'l' || c == 'o')) { lo = false; break; }
        if (lo && u.front() == 'l') return true;
    }
    return w.rfind("lmao", 0) == 0 || w.rfind("lmfao", 0) == 0;
}
inline bool isLaughEmoji(char32_t c) { return c == 0x1F602 || c == 0x1F923 || c == 0x1F480 || c == 0x1F606 || c == 0x1F639; }

inline bool isStopword(const std::string& w) {
    static const std::unordered_set<std::string> sw = {
        "the", "a", "an", "to", "i", "you", "is", "it", "and", "of", "in", "on", "at", "for", "me", "my", "we", "are", "be", "that",
        "this", "with", "so", "u", "im", "i'm", "its", "it's", "do", "have", "just", "ok",
        "\xD7\x90\xD7\x99", /*no-op filler*/ "\xD7\x90\xD7\xAA", "\xD7\xA9\xD7\x9C", "\xD7\x94\xD7\x95\xD7\x90", "\xD7\x90\xD7\xA0\xD7\x99" };
    return inSet(sw, w);
}
}  // namespace detail

// Splits a message into lowercase words (letters/digits, inner apostrophes kept, letter runs capped at 2:
// "haaaaa" -> "haa") and emoji (adjacent repeats capped at 2).
inline void tokenize(const std::string& text, std::vector<std::string>& words, std::vector<char32_t>& emojis) {
    std::u32string u = decodeUtf8(text);
    std::u32string cur;
    auto flush = [&]() {
        while (!cur.empty() && cur.back() == '\'') cur.pop_back();
        if (!cur.empty()) words.push_back(encodeUtf8(cur));
        cur.clear();
    };
    int run = 0;
    for (size_t i = 0; i < u.size(); ++i) {
        char32_t c = u[i];
        if (isEmoji(c)) {
            flush();
            run = 0;
            size_t n = emojis.size();
            if (!(n >= 2 && emojis[n - 1] == c && emojis[n - 2] == c)) emojis.push_back(c);
            continue;
        }
        if (isEmojiGlue(c)) continue;
        if (isLetterCp(c)) {
            c = lowerCp(c);
            if (!cur.empty() && cur.back() == c) { if (++run > 2) continue; } else run = 1;
            cur.push_back(c);
        } else if ((c == '\'' || c == 0x2019) && !cur.empty() && i + 1 < u.size() && isLetterCp(u[i + 1])) {
            cur.push_back('\''); run = 0;
        } else {
            flush(); run = 0;
        }
    }
    flush();
}

inline MsgInfo analyze(const std::string& text) {
    MsgInfo m;
    std::vector<std::string> words; std::vector<char32_t> emojis;
    tokenize(text, words, emojis);
    m.words = (int)words.size();
    m.emojiOnly = words.empty() && !emojis.empty();
    static const std::unordered_set<std::string> thanks = { "thanks", "thx", "thank", "thankyou", "ty", "tysm", "tnx", "cheers",
        "\xD7\xAA\xD7\x95\xD7\x93\xD7\x94", /*תודה*/ "\xD7\xAA\xD7\x95\xD7\x93\xD7\x94\xD7\x94" };
    static const std::unordered_set<std::string> greet = { "hi", "hey", "hello", "yo", "sup", "hola", "heyy", "hiya", "morning",
        "\xD7\x94\xD7\x99\xD7\x99", /*היי*/ "\xD7\x94\xD7\x99", /*הי*/ "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D", /*שלום*/ "\xD7\x90\xD7\x94\xD7\x9C\xD7\x9F" /*אהלן*/ };
    static const std::unordered_set<std::string> bye = { "bye", "gn", "goodnight", "ttyl", "cya", "later", "night",
        "\xD7\x91\xD7\x99\xD7\x99", /*ביי*/ "\xD7\x9C\xD7\x99\xD7\x9C\xD7\x94" /*לילה*/ };
    static const std::unordered_set<std::string> qwords = { "who", "what", "where", "when", "why", "how", "can", "could", "would", "will",
        "do", "does", "did", "are", "is", "wanna", "want", "should", "\xD7\x9E\xD7\x94", /*מה*/ "\xD7\x9E\xD7\x99", /*מי*/
        "\xD7\x90\xD7\x99\xD7\xA4\xD7\x94", /*איפה*/ "\xD7\x9E\xD7\xAA\xD7\x99", /*מתי*/ "\xD7\x9C\xD7\x9E\xD7\x94", /*למה*/
        "\xD7\x90\xD7\x99\xD7\x9A", /*איך*/ "\xD7\x90\xD7\xA4\xD7\xA9\xD7\xA8", /*אפשר*/ "\xD7\x9B\xD7\x9E\xD7\x94" /*כמה*/ };
    for (const auto& w : words) {
        if (detail::isLaughWord(w)) m.laugh = true;
        if (detail::inSet(thanks, w)) m.thanks = true;
        if (detail::inSet(greet, w)) m.greet = true;
        if (detail::inSet(bye, w)) m.bye = true;
    }
    for (char32_t e : emojis) if (detail::isLaughEmoji(e)) m.laugh = true;
    if (text.find('?') != std::string::npos || text.find("\xEF\xBC\x9F") != std::string::npos || text.find("\xD8\x9F") != std::string::npos) m.question = true;
    if (!words.empty() && detail::inSet(qwords, words.front())) m.question = true;
    return m;
}

inline bool hasTimeCue(const std::vector<std::string>& words, const std::string& text) {
    static const std::unordered_set<std::string> t = { "tonight", "tomorrow", "today", "tmrw", "tmr", "later", "pm", "am", "noon",
        "\xD7\x94\xD7\xA2\xD7\xA8\xD7\x91", /*הערב*/ "\xD7\x9E\xD7\x97\xD7\xA8", /*מחר*/ "\xD7\x94\xD7\x99\xD7\x95\xD7\x9D" /*היום*/ };
    for (const auto& w : words) if (detail::inSet(t, w)) return true;
    for (size_t i = 1; i + 1 < text.size(); ++i)
        if (text[i] == ':' && std::isdigit((unsigned char)text[i - 1]) && std::isdigit((unsigned char)text[i + 1])) return true;
    return false;
}

inline FeatureVec featurize(const std::string& text) {
    std::vector<std::string> words; std::vector<char32_t> emojis;
    tokenize(text, words, emojis);
    if (words.empty() && emojis.empty()) return FeatureVec();   // nothing to compare (only punctuation / spaces)
    MsgInfo mi = analyze(text);
    std::map<uint32_t, float> acc;
    auto add = [&](const std::string& tok, float w) { acc[fnv1a(tok)] += w; };

    for (const auto& w : words) add("w:" + w, detail::isStopword(w) ? 0.3f : 1.0f);
    for (size_t i = 0; i + 1 < words.size(); ++i) add("b:" + words[i] + " " + words[i + 1], 0.8f);
    for (char32_t e : emojis) { std::string s = "e:"; appendUtf8(s, e); add(s, 1.6f); }

    // signals: coarse meaning that survives different wording ("haha that's great" ~ "lol so funny")
    if (mi.laugh)     add("$laugh", 2.2f);
    if (mi.question)  add("$q", 1.8f);
    if (mi.thanks)    add("$thanks", 2.0f);
    if (mi.greet)     add("$greet", 2.0f);
    if (mi.bye)       add("$bye", 2.0f);
    if (mi.emojiOnly) add("$emojionly", 1.4f);
    if (hasTimeCue(words, text)) add("$time", 1.6f);
    if (text.find("http") != std::string::npos || text.find("www.") != std::string::npos) add("$link", 1.5f);
    if (mi.words <= 2) add("$short", 0.7f);
    else if (mi.words >= 12) add("$long", 0.7f);
    if (text.find('!') != std::string::npos) add("$excl", 0.5f);

    FeatureVec v;
    double norm = 0.0;
    for (auto& kv : acc) norm += (double)kv.second * kv.second;
    norm = std::sqrt(norm);
    if (norm <= 0.0) return v;
    for (auto& kv : acc) v.emplace_back(kv.first, (float)(kv.second / norm));
    return v;
}

inline float cosine(const FeatureVec& a, const FeatureVec& b) {
    size_t i = 0, j = 0;
    double dot = 0.0;
    while (i < a.size() && j < b.size()) {
        if (a[i].first == b[j].first) { dot += (double)a[i].second * b[j].second; ++i; ++j; }
        else if (a[i].first < b[j].first) ++i;
        else ++j;
    }
    return (float)dot;
}

// ============================================================ reply memory
struct ReplySuggestion {
    std::string text;       // exactly what you typed before
    float score = 0.f;
    float confidence = 0.f; // 0..1
    bool emoji = false;     // emoji-only reply
    int evidence = 0;       // how many past replies voted for it
    bool fromContact = false; // at least one vote came from this very person
    std::string why;        // short human reason, for the "why?" hint
};

// Is `raw` fit to be remembered as a quick reply?  Short, no links / emails / long digit runs (phone numbers,
// codes, cards) / slash-commands.  Writes the cleaned form to `out`.
inline bool sanitizeReply(const std::string& raw, std::string& out) {
    std::string t = trim(raw);
    for (auto& c : t) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    std::string sp;                                       // collapse runs of spaces
    for (char c : t) { if (c == ' ' && !sp.empty() && sp.back() == ' ') continue; sp.push_back(c); }
    t = trim(sp);
    if (t.empty()) return false;
    std::u32string u = decodeUtf8(t);
    if (u.empty() || u.size() > 80) return false;
    if (u[0] == '/' || u[0] == '\\' || u[0] == '!' || u[0] == '$') return false;   // commands
    std::string low = lowerUtf8(t);
    if (low.find("http") != std::string::npos || low.find("www.") != std::string::npos) return false;
    size_t at = low.find('@');
    if (at != std::string::npos && low.find('.', at) != std::string::npos) return false;   // e-mail
    int digits = 0, words = 0; bool inWord = false;
    for (char32_t c : u) {
        digits = (c >= '0' && c <= '9') ? digits + 1 : 0;
        if (digits >= 6) return false;
        bool sepc = (c == ' ');
        if (!sepc && !inWord) { ++words; inWord = true; } else if (sepc) inWord = false;
    }
    if (words > 14) return false;
    out = t;
    return true;
}

inline std::string replyKeyOf(const std::string& reply) {   // "Lmao!!" and "lmao" are the same reply
    std::string k = lowerUtf8(trim(reply));
    std::string s = k;
    while (!s.empty() && (s.back() == '!' || s.back() == '.' || s.back() == ',' || s.back() == ' ')) s.pop_back();
    return s.empty() ? k : s;
}

inline bool isEmojiOnlyText(const std::string& s) {
    bool any = false;
    for (char32_t c : decodeUtf8(s)) {
        if (isEmoji(c)) any = true;
        else if (!(isEmojiGlue(c) || c == ' ' || c == '!')) return false;
    }
    return any;
}

class ReplyMemory {
public:
    static constexpr size_t MAX_RECORDS = 3000;

    // Remember that `contact` said `incoming` and you answered `reply`. `weight` < 1 for shaky attributions.
    bool learn(const std::string& contact, const std::string& incoming, const std::string& reply, double ts, float weight = 1.0f) {
        std::string clean;
        if (!sanitizeReply(reply, clean)) return false;
        std::string in = cutChars(trim(incoming), 160);
        if (in.empty()) return false;
        const std::string c = contactKey(contact), rk = replyKeyOf(clean), inLow = lowerUtf8(in);
        for (auto& r : recs_) {
            if (r.contact == c && r.rkey == rk && lowerUtf8(r.incoming) == inLow) {   // same exchange again: strengthen, don't duplicate
                r.w = std::min(3.0f, r.w + 0.6f * weight);
                r.ts = ts; r.reply = clean;
                return true;
            }
        }
        Rec r;
        r.contact = c; r.incoming = in; r.reply = clean; r.rkey = rk; r.f = featurize(in); r.ts = ts; r.w = weight;
        if (r.f.empty()) return false;
        recs_.push_back(std::move(r));
        if (recs_.size() > MAX_RECORDS) prune(ts);
        return true;
    }

    // Up to `maxN` replies, best first. Only replies with real support are returned; an empty list means
    // "I don't know what you'd say" -- and staying quiet is the right behaviour then.
    std::vector<ReplySuggestion> suggest(const std::string& contact, const std::string& incoming, double now,
                                         const std::string& contactDisplay = std::string(), size_t maxN = 3, float minConf = 0.12f) const {
        std::vector<ReplySuggestion> out;
        const FeatureVec q = featurize(incoming);
        if (q.empty() || recs_.empty()) return out;
        const std::string c = contactKey(contact);

        struct Agg { double score = 0, contactScore = 0; float bestSim = 0; int n = 0, contactN = 0; double bestW = 0; std::string display; };
        std::unordered_map<std::string, Agg> agg;
        double contactTotal = 0.0;
        std::unordered_map<std::string, double> contactShare;

        for (const auto& r : recs_) {
            const double rec = std::max(0.2, decay(now - r.ts, 60.0));
            const bool mine = (r.contact == c);
            if (mine) { double v = rec * r.w; contactTotal += v; contactShare[r.rkey] += v; }
            const float sim = cosine(q, r.f);
            if (sim < 0.20f) continue;
            const double wgt = (mine ? 1.0 : 0.30) * rec * r.w * (double)sim * sim;
            Agg& a = agg[r.rkey];
            a.score += wgt; ++a.n;
            if (mine) { a.contactScore += wgt; ++a.contactN; }
            a.bestSim = std::max(a.bestSim, sim);
            if (wgt > a.bestW) { a.bestW = wgt; a.display = r.reply; }
        }
        if (agg.empty()) return out;

        std::vector<std::pair<std::string, Agg*>> ranked;
        double total = 0.0;
        for (auto& kv : agg) {
            Agg& a = kv.second;
            if (contactTotal > 0.0) {                   // this person's habitual replies get a gentle boost
                auto it = contactShare.find(kv.first);
                if (it != contactShare.end()) a.score *= 1.0 + 0.6 * (it->second / contactTotal);
            }
            a.score *= std::exp(biasFor(c, kv.first, now));
            total += a.score;
            ranked.emplace_back(kv.first, &a);
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& x, const auto& y) { return x.second->score > y.second->score; });

        const MsgInfo mi = analyze(incoming);
        for (const auto& kv : ranked) {
            const Agg& a = *kv.second;
            if (out.size() >= maxN) break;
            const double sat = 1.0 - std::exp(-1.6 * a.score);
            const double share = a.score / std::max(total, 1e-9);
            float conf = (float)(sat * (0.4 + 0.6 * share));
            if (conf < minConf) continue;
            ReplySuggestion s;
            s.text = a.display; s.score = (float)a.score; s.confidence = std::min(conf, 0.98f);
            s.emoji = isEmojiOnlyText(s.text); s.evidence = a.n; s.fromContact = a.contactN > 0;
            const std::string who = contactDisplay.empty() ? std::string("them") : contactDisplay;
            if (a.contactN >= 2)       s.why = "You usually reply \xE2\x80\x9C" + s.text + "\xE2\x80\x9D to " + who + " like this";
            else if (a.contactN == 1)  s.why = "You replied \xE2\x80\x9C" + s.text + "\xE2\x80\x9D to " + who + " before";
            else                       s.why = "You often reply \xE2\x80\x9C" + s.text + "\xE2\x80\x9D to messages like this";
            (void)mi;
            out.push_back(std::move(s));
        }
        return out;
    }

    // accepted = you tapped it; !accepted = you dismissed it, or typed something else.
    void feedback(const std::string& contact, const std::string& reply, bool accepted, double now) {
        const std::string rk = replyKeyOf(reply), c = contactKey(contact);
        addBias(c + "\x1F" + rk, accepted ? 0.25 : -0.35, now);
        addBias("*\x1F" + rk, accepted ? 0.08 : -0.12, now);
    }

    size_t size() const { return recs_.size(); }
    // Reply text and contact only; callers can inspect what was learned without exposing incoming messages.
    std::vector<std::pair<std::string, std::string>> replyExamples() const {
        std::vector<std::pair<std::string, std::string>> out;
        out.reserve(recs_.size());
        for (const auto& r : recs_) out.emplace_back(r.contact, r.reply);
        return out;
    }
    // how many replies are remembered per contact (counts only, never the text), most first -- for "what do you know"
    std::vector<std::pair<std::string, size_t>> contactCounts() const {
        std::map<std::string, size_t> m;
        for (const auto& r : recs_) ++m[r.contact];
        std::vector<std::pair<std::string, size_t>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        return v;
    }
    void forgetContact(const std::string& contact) {
        const std::string c = contactKey(contact);
        recs_.erase(std::remove_if(recs_.begin(), recs_.end(), [&](const Rec& r) { return r.contact == c; }), recs_.end());
    }
    void clear() { recs_.clear(); bias_.clear(); }

    // ---- persistence
    void write(std::string& out) const;
    void readLine(const std::vector<std::string>& f);

private:
    struct Rec { std::string contact, incoming, reply, rkey; FeatureVec f; double ts = 0; float w = 1; };
    struct Bias { double v = 0, ts = 0; };

    static std::string contactKey(const std::string& c) { std::string k = lowerUtf8(trim(c)); return k.empty() ? std::string("?") : k; }

    double biasFor(const std::string& c, const std::string& rk, double now) const {
        double sum = 0.0;
        for (const char* pre : { "", "*" }) {
            auto it = bias_.find((pre[0] ? std::string("*") : c) + "\x1F" + rk);
            if (it != bias_.end()) sum += it->second.v * decay(now - it->second.ts, 30.0);
        }
        return std::clamp(sum, -2.0, 1.0);
    }
    void addBias(const std::string& key, double delta, double now) {
        Bias& b = bias_[key];
        b.v = std::clamp(b.v * decay(now - b.ts, 30.0) + delta, -2.0, 1.0);
        b.ts = now;
    }
    void prune(double now) {                         // drop the least valuable tenth
        std::vector<std::pair<double, size_t>> val;
        for (size_t i = 0; i < recs_.size(); ++i) val.emplace_back(recs_[i].w * std::max(0.05, decay(now - recs_[i].ts, 60.0)), i);
        std::sort(val.begin(), val.end());
        std::vector<char> kill(recs_.size(), 0);
        for (size_t i = 0; i < recs_.size() / 10; ++i) kill[val[i].second] = 1;
        std::vector<Rec> keep;
        for (size_t i = 0; i < recs_.size(); ++i) if (!kill[i]) keep.push_back(std::move(recs_[i]));
        recs_ = std::move(keep);
    }

    std::vector<Rec> recs_;
    std::unordered_map<std::string, Bias> bias_;
    friend struct Brain;
};

// ============================================================ habits ("what do you usually do now")
struct HabitItem {
    std::string kind, key, label;
    double score = 0.0, scoreTs = 0.0;          // decayed play/launch count (half-life 10 days)
    float hist[2][24] = {};                      // [weekend?][hour]: decayed counts (half-life 30 days)
    double histTs = 0.0;
    std::vector<double> recent;                  // timestamps of the last plays (<= 24)
    uint32_t count = 0;
};

struct HabitRank { const HabitItem* item = nullptr; double score = 0, freq = 0, affinity = 0, trans = 0; };

class HabitModel {
public:
    void record(const std::string& kind, const std::string& key, const std::string& label, double ts, int hour, int wday) {
        const std::string id = kind + "\x1F" + key;
        HabitItem& it = items_[id];
        if (it.kind.empty()) { it.kind = kind; it.key = key; it.scoreTs = it.histTs = ts; }
        it.label = label.empty() ? it.label : label;
        it.score = it.score * decay(ts - it.scoreTs, 10.0) + 1.0; it.scoreTs = ts;
        const float f = (float)decay(ts - it.histTs, 30.0);
        if (f < 1.0f) for (auto& row : it.hist) for (auto& v : row) v *= f;
        it.histTs = ts;
        const int wk = (wday == 0 || wday == 6) ? 1 : 0;
        hour = ((hour % 24) + 24) % 24;
        it.hist[wk][hour] += 1.0f;
        it.hist[wk][(hour + 1) % 24] += 0.4f;
        it.hist[wk][(hour + 23) % 24] += 0.4f;
        it.recent.push_back(ts);
        while (it.recent.size() > 24 || (!it.recent.empty() && ts - it.recent.front() > 30 * DAY)) it.recent.erase(it.recent.begin());
        ++it.count;

        std::string& prev = last_[kind];
        if (!prev.empty()) {
            Edge& e = trans_[prev][key];
            e.v = e.v * decay(ts - e.ts, 30.0) + 1.0; e.ts = ts;
        }
        prev = key;
        if (items_.size() > 2000) pruneItems(ts);
    }

    void setLast(const std::string& kind, const std::string& key) { last_[kind] = key; }   // seeds the transition chain ("after a build")

    // Feedback loop: an accept makes the habit stronger, a dismiss (strength ~0.5) or an ignore (~0.85) weakens it.
    void feedback(const std::string& kind, const std::string& key, bool accepted, double now, double strength = 0.5) {
        auto it = items_.find(kind + "\x1F" + key);
        if (it == items_.end()) return;
        HabitItem& h = it->second;
        h.score = h.score * decay(now - h.scoreTs, 10.0); h.scoreTs = now;
        if (accepted) { h.score += 0.6; return; }
        h.score *= strength;
        const float f = (float)(0.5 + 0.5 * strength);
        for (auto& row : h.hist) for (auto& v : row) v *= f;
    }

    // How many times in the last `windowDays` days.
    int recentCount(const std::string& kind, const std::string& key, double now, double windowDays) const {
        auto it = items_.find(kind + "\x1F" + key);
        if (it == items_.end()) return 0;
        int n = 0;
        for (double t : it->second.recent) if (now - t <= windowDays * DAY) ++n;
        return n;
    }

    // Best candidates of `kind` for "now" (hour 0-23, wday 0=Sunday), given what came just before (`prevKey`).
    std::vector<HabitRank> rank(const std::string& kind, double now, int hour, int wday, const std::string& prevKey = std::string(),
                                size_t maxN = 5) const {
        std::vector<HabitRank> out;
        double transTotal = 0.0;
        const std::map<std::string, Edge>* edges = nullptr;
        if (!prevKey.empty()) {
            auto t = trans_.find(prevKey);
            if (t != trans_.end()) {
                edges = &t->second;
                for (const auto& kv : t->second) transTotal += kv.second.v * decay(now - kv.second.ts, 30.0);
            }
        }
        const int wk = (wday == 0 || wday == 6) ? 1 : 0;
        hour = ((hour % 24) + 24) % 24;
        for (const auto& kv : items_) {
            const HabitItem& it = kv.second;
            if (it.kind != kind) continue;
            HabitRank r; r.item = &it;
            const double s = it.score * decay(now - it.scoreTs, 10.0);
            r.freq = 1.0 - std::exp(-s / 3.0);
            const double f = decay(now - it.histTs, 30.0);
            double tot = 0.0;
            for (int h = 0; h < 24; ++h) tot += it.hist[wk][h] * f;
            if (tot >= 3.0) {
                const double share = (it.hist[wk][hour] * f) / tot;
                r.affinity = std::clamp((share * 24.0 - 1.0) / 3.0, 0.0, 1.0);
            }
            if (edges && transTotal >= 2.0) {
                auto e = edges->find(it.key);
                if (e != edges->end()) r.trans = (e->second.v * decay(now - e->second.ts, 30.0)) / transTotal;
            }
            r.score = 0.45 * r.freq + 0.30 * r.affinity + 0.25 * r.trans;
            if (r.score > 0.0) out.push_back(r);
        }
        std::sort(out.begin(), out.end(), [](const HabitRank& a, const HabitRank& b) { return a.score > b.score; });
        if (out.size() > maxN) out.resize(maxN);
        return out;
    }

    void clear() { items_.clear(); trans_.clear(); last_.clear(); }
    size_t size() const { return items_.size(); }
    void write(std::string& out) const;
    void readLine(const std::vector<std::string>& f);

private:
    struct Edge { double v = 0, ts = 0; };
    void pruneItems(double now) {
        std::vector<std::pair<double, std::string>> v;
        for (const auto& kv : items_) v.emplace_back(kv.second.score * decay(now - kv.second.scoreTs, 10.0), kv.first);
        std::sort(v.begin(), v.end());
        for (size_t i = 0; i < v.size() / 10; ++i) items_.erase(v[i].second);
    }
    std::map<std::string, HabitItem> items_;
    std::map<std::string, std::map<std::string, Edge>> trans_;
    std::map<std::string, std::string> last_;
    friend struct Brain;
};

// ============================================================ copy -> paste
class PasteModel {
public:
    struct Pred { std::string dst; double p = 0, n = 0; };

    // Every copy adds a little "never pasted" mass; the first real paste of that copy takes it back. So p = P(paste here | copy
    // in srcApp) already accounts for copies that went nowhere, and a habit has to keep proving itself.
    static constexpr const char* kNone = "(none)";
    void observeCopy(const std::string& srcApp, double now) {
        if (srcApp.empty()) return;
        Edge& e = edges_[srcApp][kNone];
        e.v = e.v * decay(now - e.ts, 45.0) + 1.0; e.ts = now;
    }
    void observePaste(const std::string& srcApp, const std::string& dstApp, double now, bool firstForCopy = false) {
        if (srcApp.empty() || dstApp.empty() || dstApp == kNone) return;
        Edge& e = edges_[srcApp][dstApp];
        e.v = e.v * decay(now - e.ts, 45.0) + 1.0; e.ts = now;
        if (firstForCopy) {
            auto it = edges_[srcApp].find(kNone);
            if (it != edges_[srcApp].end()) {
                Edge& z = it->second;
                z.v = std::max(0.0, z.v * decay(now - z.ts, 45.0) - 1.0); z.ts = now;
            }
        }
    }
    // After copying in `srcApp`, where do you usually paste?  false when there is no clear habit yet.
    bool predict(const std::string& srcApp, double now, Pred& out) const {
        auto it = edges_.find(srcApp);
        if (it == edges_.end()) return false;
        double tot = 0.0, best = 0.0; std::string bestDst;
        for (const auto& kv : it->second) {
            const double v = kv.second.v * decay(now - kv.second.ts, 45.0);
            tot += v;
            if (kv.first != kNone && v > best) { best = v; bestDst = kv.first; }
        }
        if (tot <= 0.0 || bestDst.empty()) return false;
        out.dst = bestDst; out.p = best / tot; out.n = tot;
        return true;
    }
    // P(paste into dstApp | copied in srcApp), with the total evidence n (copies that went nowhere count against it).
    bool pairProb(const std::string& srcApp, const std::string& dstApp, double now, double& p, double& n) const {
        auto a = edges_.find(srcApp);
        if (a == edges_.end()) return false;
        double tot = 0.0, mine = 0.0;
        for (const auto& kv : a->second) {
            const double v = kv.second.v * decay(now - kv.second.ts, 45.0);
            tot += v;
            if (kv.first == dstApp) mine = v;
        }
        if (tot <= 0.0 || mine <= 0.0) return false;
        p = mine / tot; n = tot;
        return true;
    }
    void feedback(const std::string& srcApp, const std::string& dstApp, bool accepted, double now, double strength = 0.5) {
        if (accepted) return;                         // an accepted paste is learned when the paste actually happens
        auto a = edges_.find(srcApp);
        if (a == edges_.end()) return;
        auto e = a->second.find(dstApp);
        if (e == a->second.end()) return;
        e->second.v = e->second.v * decay(now - e->second.ts, 45.0) * strength; e->second.ts = now;
    }
    void clear() { edges_.clear(); }
    void write(std::string& out) const;
    void readLine(const std::vector<std::string>& f);

private:
    struct Edge { double v = 0, ts = 0; };
    std::map<std::string, std::map<std::string, Edge>> edges_;
    friend struct Brain;
};

// ============================================================ verification codes
// "Your code is 482913", "Verification code: 1234", "קוד אימות 5566": the digits, or "" when this is not a code message.
inline std::string findVerificationCode(const std::string& text) {
    const std::string low = lowerUtf8(text);
    static const char* kw[] = { "code", "otp", "passcode", "verification", "verify", "one-time", "security", "pin ", "g-",
                                "\xD7\xA7\xD7\x95\xD7\x93", /*קוד*/ "\xD7\x90\xD7\x99\xD7\x9E\xD7\x95\xD7\xAA" /*אימות*/ };
    bool has = false;
    for (const char* k : kw) if (low.find(k) != std::string::npos) { has = true; break; }
    if (!has) return std::string();
    size_t i = 0, n = text.size();
    while (i < n) {
        if (!std::isdigit((unsigned char)text[i])) { ++i; continue; }
        size_t j = i;
        while (j < n && std::isdigit((unsigned char)text[j])) ++j;
        const size_t len = j - i;
        const char before = i > 0 ? text[i - 1] : ' ', after = j < n ? text[j] : ' ';
        const bool odd = before == ':' || before == '.' || before == ',' || before == '$' || after == ':' || after == '%' ||
                         (after == '.' && j + 1 < n && std::isdigit((unsigned char)text[j + 1])) ||
                         (before == '-' && i >= 2 && std::isdigit((unsigned char)text[i - 2]));
        if (len >= 4 && len <= 8 && !odd) return text.substr(i, len);
        i = j;
    }
    return std::string();
}

// ============================================================ the gate
enum class Tier { Drop, Silent, Pulse, Pop };

struct UserState {
    bool fullscreen = false;     // a fullscreen app / game is in front
    bool inCall = false;
    bool dnd = false;            // the user paused suggestions
    bool notchBusy = false;      // the notch is showing something else right now
    double secSinceKey = 99.0;   // seconds since the last key press anywhere
};

struct Candidate {
    std::string kind;            // "reply", "code", "download", "paste", "play", ...
    float confidence = 0.f;      // 0..1, how sure the model is
    float urgency = 0.f;         // 0..1, how much it matters right now (a fresh message > a "play again")
};

class Gate {
public:
    struct Tuning {
        float pop = 0.62f, pulse = 0.42f, silent = 0.20f;   // thresholds on 0.75*confidence + 0.25*urgency
        double popGap = 10.0, pulseGap = 4.0;               // seconds between two loud suggestions
        int popsPerDay = 30;
        double typingQuiet = 1.2;                           // no popping while the user is typing faster than this
    };
    Tuning t;

    // The loudest tier this candidate may use right now. Does not change state: call shown() when it is displayed.
    Tier decide(const Candidate& c, const UserState& u, double now) const {
        const float score = 0.75f * c.confidence + 0.25f * c.urgency;
        const float shift = (0.5f - acceptRate(c.kind)) * 0.5f;      // people who accept more are told more
        Tier tier = Tier::Drop;
        if (score >= t.pop + shift) tier = Tier::Pop;
        else if (score >= t.pulse + shift) tier = Tier::Pulse;
        else if (score >= t.silent + shift) tier = Tier::Silent;
        if (tier == Tier::Drop) return tier;

        if (u.dnd || u.fullscreen || u.inCall || u.notchBusy) return Tier::Silent;
        if (tier == Tier::Pop && u.secSinceKey < t.typingQuiet) tier = Tier::Pulse;   // mid-sentence: don't pop, just peek
        if (tier == Tier::Pop && (now - lastPop_ < t.popGap || popsInLastDay(now) >= t.popsPerDay)) tier = Tier::Pulse;
        if (tier == Tier::Pulse && (now - lastLoud_ < t.pulseGap)) tier = Tier::Silent;
        return tier;
    }
    void shown(Tier tier, double now) {
        if (tier == Tier::Pop) { lastPop_ = now; pops_.push_back(now); }
        if (tier == Tier::Pop || tier == Tier::Pulse) lastLoud_ = now;
        while (!pops_.empty() && now - pops_.front() > DAY) pops_.pop_front();
    }
    // accepted / dismissed explicitly; ignored (it timed out untouched) counts as a soft no.
    void feedback(const std::string& kind, bool accepted, bool ignored = false) {
        Stat& s = stats_[kind];
        if (accepted) s.acc += 1.0; else s.dis += ignored ? 0.35 : 1.0;
        if (s.acc + s.dis > 60.0) { s.acc *= 0.9; s.dis *= 0.9; }   // keep it adaptive
    }
    float acceptRate(const std::string& kind) const {   // Beta(2,2) prior: starts neutral at 0.5
        auto it = stats_.find(kind);
        if (it == stats_.end()) return 0.5f;
        return (float)((it->second.acc + 2.0) / (it->second.acc + it->second.dis + 4.0));
    }
    int popsInLastDay(double now) const {
        int n = 0;
        for (double p : pops_) if (now - p <= DAY) ++n;
        return n;
    }
    void write(std::string& out) const;
    void readLine(const std::vector<std::string>& f);

private:
    struct Stat { double acc = 0, dis = 0; };
    std::map<std::string, Stat> stats_;
    std::deque<double> pops_;
    double lastPop_ = -1e9, lastLoud_ = -1e9;
    friend struct Brain;
};

// ============================================================ facade + persistence
struct Brain {
    ReplyMemory replies;
    HabitModel habits;
    PasteModel paste;
    ContextModel ctx;                 // the unified context model behind app / paste suggestions and the "is now a good moment" check
    Gate gate;

    SequenceMiner seq{ 300.0 };                                // universal "when X, then Y" habits over any events
    void clear() { replies.clear(); habits.clear(); paste.clear(); ctx.clear(); seq.clear(); gate = Gate(); }

    std::string serialize() const {
        std::string out = "NOTCHBRAIN\t1\n";
        replies.write(out); habits.write(out); paste.write(out); ctx.write(out); seq.write(out); gate.write(out);
        return out;
    }
    bool load(const std::string& blob) {
        clear();
        size_t pos = 0;
        bool first = true;
        while (pos < blob.size()) {
            size_t e = blob.find('\n', pos);
            if (e == std::string::npos) e = blob.size();
            const std::string line = blob.substr(pos, e - pos);
            pos = e + 1;
            if (line.empty()) continue;
            std::vector<std::string> f = split(line);
            if (first) { if (f.size() < 2 || f[0] != "NOTCHBRAIN" || f[1] != "1") return false; first = false; continue; }
            if (f.empty()) continue;
            if (f[0] == "R" || f[0] == "RB") replies.readLine(f);
            else if (f[0] == "H" || f[0] == "HT" || f[0] == "HL") habits.readLine(f);
            else if (f[0] == "P") paste.readLine(f);
            else if (f[0][0] == 'X') ctx.readLine(f);
            else if (f[0][0] == 'Q') seq.readLine(f);
            else if (f[0] == "G" || f[0] == "GP") gate.readLine(f);
        }
        return !first;
    }

    // ---- tiny escape / split helpers shared by the models' write/read
    static std::string esc(const std::string& s) {
        std::string o;
        for (char c : s) {
            if (c == '\\') o += "\\\\"; else if (c == '\t') o += "\\t"; else if (c == '\n') o += "\\n"; else if (c == '\r') o += "\\r"; else o.push_back(c);
        }
        return o;
    }
    static std::string unesc(const std::string& s) {
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1 < s.size()) {
                char n = s[++i];
                o.push_back(n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n);
            } else o.push_back(s[i]);
        }
        return o;
    }
    static std::vector<std::string> split(const std::string& line) {
        std::vector<std::string> f;
        size_t a = 0;
        for (;;) {
            size_t b = line.find('\t', a);
            if (b == std::string::npos) { f.push_back(line.substr(a)); break; }
            f.push_back(line.substr(a, b - a));
            a = b + 1;
        }
        return f;
    }
    static std::string num(double v) { char b[48]; std::snprintf(b, sizeof b, "%.10g", v); return b; }
};

inline void ReplyMemory::write(std::string& out) const {
    for (const auto& r : recs_)
        out += "R\t" + Brain::esc(r.contact) + "\t" + Brain::esc(r.incoming) + "\t" + Brain::esc(r.reply) + "\t" + Brain::num(r.ts) + "\t" + Brain::num(r.w) + "\n";
    for (const auto& kv : bias_) out += "RB\t" + Brain::esc(kv.first) + "\t" + Brain::num(kv.second.v) + "\t" + Brain::num(kv.second.ts) + "\n";
}
inline void ReplyMemory::readLine(const std::vector<std::string>& f) {
    if (f[0] == "R" && f.size() >= 6) {
        Rec r;
        r.contact = Brain::unesc(f[1]); r.incoming = Brain::unesc(f[2]); r.reply = Brain::unesc(f[3]);
        r.ts = std::atof(f[4].c_str()); r.w = (float)std::atof(f[5].c_str());
        r.rkey = replyKeyOf(r.reply); r.f = featurize(r.incoming);      // features are recomputed, never stored
        if (!r.f.empty() && !r.rkey.empty()) recs_.push_back(std::move(r));
    } else if (f[0] == "RB" && f.size() >= 4) {
        Bias b; b.v = std::atof(f[2].c_str()); b.ts = std::atof(f[3].c_str());
        bias_[Brain::unesc(f[1])] = b;
    }
}
inline void HabitModel::write(std::string& out) const {
    for (const auto& kv : items_) {
        const HabitItem& it = kv.second;
        std::string line = "H\t" + Brain::esc(it.kind) + "\t" + Brain::esc(it.key) + "\t" + Brain::esc(it.label) + "\t" + Brain::num(it.score) + "\t" +
                           Brain::num(it.scoreTs) + "\t" + Brain::num(it.histTs) + "\t" + std::to_string(it.count) + "\t";
        for (int w = 0; w < 2; ++w) for (int h = 0; h < 24; ++h) { line += Brain::num(it.hist[w][h]); line += (w == 1 && h == 23) ? "" : ","; }
        line += "\t";
        for (size_t i = 0; i < it.recent.size(); ++i) { if (i) line += ","; line += Brain::num(it.recent[i]); }
        out += line + "\n";
    }
    for (const auto& a : trans_)
        for (const auto& b : a.second)
            out += "HT\t" + Brain::esc(a.first) + "\t" + Brain::esc(b.first) + "\t" + Brain::num(b.second.v) + "\t" + Brain::num(b.second.ts) + "\n";
    for (const auto& kv : last_) out += "HL\t" + Brain::esc(kv.first) + "\t" + Brain::esc(kv.second) + "\n";
}
inline void HabitModel::readLine(const std::vector<std::string>& f) {
    if (f[0] == "H" && f.size() >= 10) {
        HabitItem it;
        it.kind = Brain::unesc(f[1]); it.key = Brain::unesc(f[2]); it.label = Brain::unesc(f[3]);
        it.score = std::atof(f[4].c_str()); it.scoreTs = std::atof(f[5].c_str()); it.histTs = std::atof(f[6].c_str());
        it.count = (uint32_t)std::strtoul(f[7].c_str(), nullptr, 10);
        const char* p = f[8].c_str();
        for (int w = 0; w < 2; ++w) for (int h = 0; h < 24; ++h) {
            char* end = nullptr;
            it.hist[w][h] = (float)std::strtod(p, &end);
            p = (end && *end == ',') ? end + 1 : end;
            if (!p) break;
        }
        const char* q = f[9].c_str();
        while (q && *q) { char* end = nullptr; double v = std::strtod(q, &end); if (end == q) break; it.recent.push_back(v); q = (*end == ',') ? end + 1 : end; }
        if (!it.kind.empty()) items_[it.kind + "\x1F" + it.key] = std::move(it);
    } else if (f[0] == "HT" && f.size() >= 5) {
        Edge e; e.v = std::atof(f[3].c_str()); e.ts = std::atof(f[4].c_str());
        trans_[Brain::unesc(f[1])][Brain::unesc(f[2])] = e;
    } else if (f[0] == "HL" && f.size() >= 3) {
        last_[Brain::unesc(f[1])] = Brain::unesc(f[2]);
    }
}
inline void PasteModel::write(std::string& out) const {
    for (const auto& a : edges_)
        for (const auto& b : a.second)
            out += "P\t" + Brain::esc(a.first) + "\t" + Brain::esc(b.first) + "\t" + Brain::num(b.second.v) + "\t" + Brain::num(b.second.ts) + "\n";
}
inline void PasteModel::readLine(const std::vector<std::string>& f) {
    if (f[0] == "P" && f.size() >= 5) {
        Edge e; e.v = std::atof(f[3].c_str()); e.ts = std::atof(f[4].c_str());
        edges_[Brain::unesc(f[1])][Brain::unesc(f[2])] = e;
    }
}
inline void Gate::write(std::string& out) const {
    for (const auto& kv : stats_) out += "G\t" + Brain::esc(kv.first) + "\t" + Brain::num(kv.second.acc) + "\t" + Brain::num(kv.second.dis) + "\n";
    for (double p : pops_) out += "GP\t" + Brain::num(p) + "\n";
}
inline void Gate::readLine(const std::vector<std::string>& f) {
    if (f[0] == "G" && f.size() >= 4) { Stat s; s.acc = std::atof(f[2].c_str()); s.dis = std::atof(f[3].c_str()); stats_[Brain::unesc(f[1])] = s; }
    else if (f[0] == "GP" && f.size() >= 2) pops_.push_back(std::atof(f[1].c_str()));
}

}  // namespace brain
