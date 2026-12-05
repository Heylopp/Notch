// Telemetry.h -- the universal layer: one event log for EVERYTHING the sensors see, a redactor that keeps secrets out of
// it, and a miner that learns "when this happens, the user then does that" for ANY pair of events (no per-app code).
// Pure C++17, no Windows, no network. Memory/disk format is plain text lines (the caller encrypts the blob it saves).
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace brain {

namespace tel {
inline std::string esc(const std::string& s) {
    std::string o; for (char c : s) { if (c == '\\') o += "\\\\"; else if (c == '\t') o += "\\t"; else if (c == '\n') o += "\\n"; else if (c == '\r') o += "\\r"; else o += c; } return o;
}
inline std::string unesc(const std::string& s) {
    std::string o; for (size_t i = 0; i < s.size(); ++i) { if (s[i] == '\\' && i + 1 < s.size()) { char n = s[++i]; o += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n; } else o += s[i]; } return o;
}
inline std::string num(double v) { char b[40]; std::snprintf(b, sizeof b, "%.3f", v); return b; }
} // namespace tel

// One thing that happened. src = which sensor ("fg","clip","file","net","power","audio","notif","key",...),
// kind = what ("focus","open","close","copy","paste","save","idle","wake",...), a/b = free detail (already masked).
struct Event { double t = 0; std::string src, kind, a, b; };

// Keeps secrets out of anything that is stored. Deliberately over-masks: a wrongly masked word costs nothing,
// a leaked card number costs a lot.
struct Redactor {
    static bool isSecretApp(const std::string& exeLower) {         // never record anything typed or shown in these
        static const char* k[] = { "keepass", "bitwarden", "1password", "lastpass", "dashlane", "enpass", "nordpass", "proton pass", "protonpass", "authy", "authenticator" };
        for (const char* s : k) if (exeLower.find(s) != std::string::npos) return true;
        return false;
    }
    static bool isPrivateTitle(const std::string& titleLower) {    // incognito / private windows
        static const char* k[] = { "inprivate", "incognito", "private browsing", "private window" };
        for (const char* s : k) if (titleLower.find(s) != std::string::npos) return true;
        return false;
    }
    // Mask: card-like digit groups (13-19 digits, spaces/dashes allowed), any run of 9+ digits, emails, and
    // long mixed letter+digit tokens (API keys, tokens). Everything else is kept as is.
    static std::string mask(const std::string& in) {
        std::string s = in, out;
        // 1) digit groups, allowing single spaces / dashes between digits
        for (size_t i = 0; i < s.size();) {
            if (std::isdigit((unsigned char)s[i])) {
                size_t j = i; int digits = 0;
                while (j < s.size() && (std::isdigit((unsigned char)s[j]) || ((s[j] == ' ' || s[j] == '-') && j + 1 < s.size() && std::isdigit((unsigned char)s[j + 1]) && digits > 0))) {
                    if (std::isdigit((unsigned char)s[j])) ++digits;
                    ++j;
                }
                if (digits >= 9) { out += '#'; i = j; continue; }
                out.append(s, i, j - i); i = j; continue;
            }
            out += s[i++];
        }
        // 2) word-level: emails and long mixed tokens
        std::string res, w;
        auto flush = [&]() {
            if (w.empty()) return;
            bool at = w.find('@') != std::string::npos && w.find('.', w.find('@')) != std::string::npos;
            int up = 0, lo = 0, dg = 0;
            for (unsigned char c : w) { if (std::isupper(c)) ++up; else if (std::islower(c)) ++lo; else if (std::isdigit(c)) ++dg; }
            const bool token = w.size() >= 20 && dg >= 1 && (up + lo) >= 4;
            res += at ? "@" : token ? "~" : w;
            w.clear();
        };
        for (char c : out) { if (c == ' ' || c == '\t' || c == '\n') { flush(); res += c; } else w += c; }
        flush();
        return res;
    }
};

// Bounded in-memory log of everything seen. Saved/loaded as text lines.
class EventLog {
public:
    explicit EventLog(size_t cap = 20000) : cap_(cap) {}
    void add(double t, const std::string& src, const std::string& kind, const std::string& a = "", const std::string& b = "") {
        Event e; e.t = t; e.src = src; e.kind = kind; e.a = Redactor::mask(a); e.b = Redactor::mask(b);
        ev_.push_back(std::move(e));
        while (ev_.size() > cap_) ev_.pop_front();
    }
    size_t size() const { return ev_.size(); }
    void clear() { ev_.clear(); }
    const std::deque<Event>& all() const { return ev_; }
    size_t countSince(double t0, const std::string& src = "") const {
        size_t n = 0;
        for (const auto& e : ev_) if (e.t >= t0 && (src.empty() || e.src == src)) ++n;
        return n;
    }
    std::string save() const {
        std::string out;
        for (const auto& e : ev_) {
            char buf[40]; std::snprintf(buf, sizeof buf, "%.2f", e.t);
            out += buf; out += '\t'; out += esc(e.src); out += '\t'; out += esc(e.kind); out += '\t'; out += esc(e.a); out += '\t'; out += esc(e.b); out += '\n';
        }
        return out;
    }
    void load(const std::string& text) {
        ev_.clear();
        std::istringstream is(text); std::string line;
        while (std::getline(is, line)) {
            std::vector<std::string> f; size_t p = 0;
            for (int i = 0; i < 4; ++i) { size_t q = line.find('\t', p); if (q == std::string::npos) break; f.push_back(line.substr(p, q - p)); p = q + 1; }
            if (f.size() != 4) continue;
            f.push_back(line.substr(p));
            Event e; e.t = std::atof(f[0].c_str()); e.src = unesc(f[1]); e.kind = unesc(f[2]); e.a = unesc(f[3]); e.b = unesc(f[4]);
            ev_.push_back(std::move(e));
        }
        while (ev_.size() > cap_) ev_.pop_front();
    }
private:
    static std::string esc(const std::string& s) { return tel::esc(s); }
    static std::string unesc(const std::string& s) { return tel::unesc(s); }
    size_t cap_;
    std::deque<Event> ev_;
};

// "When X is going on, the user soon does Y" for any string keys. Feed it every event key (observe) and mark the ones
// that are things the user DID (opened something, pasted, played, ...) as actions. predict() ranks actions by how often
// they followed what is happening now, relative to how often they happen at all.
class SequenceMiner {
public:
    struct Pred { std::string key; double p = 0, lift = 0, support = 0; std::string because; };
    explicit SequenceMiner(double window = 300.0) : window_(window) {}

    void observe(double t, const std::string& key, bool isAction) {
        trim(t);
        ++totalObs_;
        if (isAction) {
            std::set<std::string> ctx;
            for (const auto& r : recent_) if (r.second != key) ctx.insert(r.second);
            for (const auto& c : ctx) edge_[c][key] += 1.0;
            actN_[key] += 1.0;
        }
        seen_[key] += 1.0;
        recent_.emplace_back(t, key);
        if (totalObs_ > 40000.0) decay(0.5);                     // self-limiting: old habits fade, memory stays bounded
    }
    // Ranked guesses for what comes next, given what is going on right now.
    std::vector<Pred> predict(double t, size_t maxN = 3, double minSupport = 3.0, double minLift = 1.5) const {
        std::set<std::string> ctx;
        for (const auto& r : recent_) if (t - r.first <= window_) ctx.insert(r.second);
        std::unordered_map<std::string, Pred> best;              // per action: noisy-or over the contexts that point to it
        std::unordered_map<std::string, double> miss;
        for (const auto& c : ctx) {
            auto it = edge_.find(c);
            auto sn = seen_.find(c);
            if (it == edge_.end() || sn == seen_.end() || sn->second < minSupport) continue;
            for (const auto& e : it->second) {
                if (e.second < minSupport || ctx.count(e.first)) continue;          // too rare, or already happening
                const double p = e.second / (sn->second + 2.0);
                Pred& b = best[e.first];
                if (b.key.empty()) { b.key = e.first; miss[e.first] = 1.0; }
                miss[e.first] *= (1.0 - p);
                if (e.second > b.support) { b.support = e.second; b.because = c; }
            }
        }
        std::vector<Pred> out;
        for (auto& kv : best) {
            Pred p = kv.second;
            p.p = 1.0 - miss[kv.first];
            auto an = actN_.find(kv.first);
            const double base = ((an == actN_.end() ? 0.0 : an->second) + 1.0) / (totalObs_ + 10.0);
            p.lift = p.p / base;
            if (p.lift >= minLift) out.push_back(p);
        }
        std::sort(out.begin(), out.end(), [](const Pred& a, const Pred& b) { return a.p * std::log1p(a.lift) > b.p * std::log1p(b.lift); });
        if (out.size() > maxN) out.resize(maxN);
        return out;
    }
    // Halve every count (call now and then, e.g. weekly) so old habits fade.
    void decay(double f = 0.5) {
        for (auto& kv : seen_) kv.second *= f;
        for (auto& kv : actN_) kv.second *= f;
        for (auto& a : edge_) for (auto& b : a.second) b.second *= f;
        totalObs_ *= f;
        for (auto it = seen_.begin(); it != seen_.end();) it = it->second < 0.25 ? seen_.erase(it) : std::next(it);   // forget the faded
        for (auto it = actN_.begin(); it != actN_.end();) it = it->second < 0.25 ? actN_.erase(it) : std::next(it);
        for (auto a = edge_.begin(); a != edge_.end();) {
            for (auto b = a->second.begin(); b != a->second.end();) b = b->second < 0.25 ? a->second.erase(b) : std::next(b);
            a = a->second.empty() ? edge_.erase(a) : std::next(a);
        }
    }
    void clear() { recent_.clear(); seen_.clear(); actN_.clear(); edge_.clear(); totalObs_ = 0; }
    size_t edges() const { size_t n = 0; for (const auto& a : edge_) n += a.second.size(); return n; }
    // text lines for the saved brain (QT total / QS seen / QA action / QE edge); the caller splits a line on tabs
    void write(std::string& out) const {
        out += "QT\t" + tel::num(totalObs_) + "\n";
        for (const auto& kv : seen_) out += "QS\t" + tel::esc(kv.first) + "\t" + tel::num(kv.second) + "\n";
        for (const auto& kv : actN_) out += "QA\t" + tel::esc(kv.first) + "\t" + tel::num(kv.second) + "\n";
        for (const auto& a : edge_) for (const auto& b : a.second) out += "QE\t" + tel::esc(a.first) + "\t" + tel::esc(b.first) + "\t" + tel::num(b.second) + "\n";
    }
    void readLine(const std::vector<std::string>& f) {
        if (f.empty()) return;
        if (f[0] == "QT" && f.size() >= 2) totalObs_ = std::atof(f[1].c_str());
        else if (f[0] == "QS" && f.size() >= 3) seen_[tel::unesc(f[1])] = std::atof(f[2].c_str());
        else if (f[0] == "QA" && f.size() >= 3) actN_[tel::unesc(f[1])] = std::atof(f[2].c_str());
        else if (f[0] == "QE" && f.size() >= 4) edge_[tel::unesc(f[1])][tel::unesc(f[2])] = std::atof(f[3].c_str());
    }
    size_t contexts() const { return seen_.size(); }
private:
    void trim(double t) { while (!recent_.empty() && t - recent_.front().first > window_) recent_.pop_front(); }
    double window_, totalObs_ = 0;
    std::deque<std::pair<double, std::string>> recent_;
    std::unordered_map<std::string, double> seen_, actN_;
    std::unordered_map<std::string, std::unordered_map<std::string, double>> edge_;
};

} // namespace brain
