#pragma once
// ContextModel: ONE model behind every proactive suggestion.
//
//   state x(t)      sparse hashed features: which apps are open (singles AND pairs, so "Claude + Explorer + browser + Discord"
//                   is its own pattern), the foreground app / browser tab, the hour, weekday, recent events (a copy, a
//                   "something finished", an app opening) fading over minutes, and what you were in just before.
//   candidate a     "open:chrome.exe", "paste:notepad.exe", ... each with its own online logistic regression:
//                   P(a happens within a few minutes | x). Trained from snapshots of x: positive when a then happened,
//                   negative when it did not (only counted when a was actually possible: not already open, or a copy exists).
//   closeness       a decayed co-presence graph (which apps tend to be open together, lift over how often each is open
//                   anyway). It lets an app you have never opened right after X still be suggested when it "belongs" with
//                   what is open now: the cold-start / "these two are close" signal.
//   interruption    a second logistic model: P(you accept | this kind of card, typing state, app, hour, recent ignores...).
//   decision        wanted = P(a) scaled by its lift over a's base rate; shown = wanted x P(accept) x a small noise that
//                   shrinks as that kind of card collects evidence (Thompson-style exploration: not deterministic).
// Pure C++ (no Windows), so it can be tested on its own.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <deque>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace brain {

using FeatVec = std::vector<std::pair<uint32_t, float>>;

inline uint32_t fhash(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) { h ^= c; h *= 16777619u; }
    return h;
}
inline double sigm(double z) { return 1.0 / (1.0 + std::exp(-std::clamp(z, -30.0, 30.0))); }

class ContextModel {
public:
    struct Input {
        std::vector<std::string> running;                       // apps with a window open ("chrome.exe")
        std::string fg, prevFg, tab;                            // foreground app, the one before it, browser tab entity
        std::vector<std::string> recentTabs;
        std::vector<std::pair<std::string, double>> events;     // (key, age in seconds): "copy:chrome.exe", "done:code.exe"...
        int hour = 0, wday = 0;                                 // local time, wday 0 = Sunday
    };
    struct Ctx { FeatVec f; std::vector<std::string> running; bool haveCopy = false; };
    struct Verdict { double p = 0, p0 = 0, wanted = 0; bool eligible = false; };

    static constexpr double kPosW = 3.0;        // positives are rare: weight them, then undo it at inference
    static constexpr double kGamma = 0.9;       // weight of the closeness graph
    static constexpr double kHorizon = 300.0;   // "within 5 minutes"

    // ------------------------------------------------------------------ context
    Ctx build(const Input& in) const {
        Ctx c; c.running = in.running;
        auto add = [&](const std::string& k, float w = 1.f) { c.f.emplace_back(fhash(k), w); };
        const int wk = (in.wday == 0 || in.wday == 6) ? 1 : 0;
        add("h:" + std::to_string(in.hour));
        add("h:" + std::to_string((in.hour + 1) % 24), 0.5f);
        add("h:" + std::to_string((in.hour + 23) % 24), 0.5f);
        add("wk:" + std::to_string(wk));
        add("hw:" + std::to_string(wk) + ":" + std::to_string(in.hour / 3));

        std::vector<std::string> run = in.running;
        std::sort(run.begin(), run.end(), [&](const std::string& a, const std::string& b) {
            const double na = nOf(a), nb = nOf(b);
            return na != nb ? na > nb : a < b;
        });
        const size_t ns = std::min<size_t>(run.size(), 8), np = std::min<size_t>(run.size(), 6);
        for (size_t i = 0; i < ns; ++i) add("app:" + run[i]);
        for (size_t i = 0; i < np; ++i)
            for (size_t j = i + 1; j < np; ++j) {
                const std::string &a = run[i], &b = run[j];
                add("pair:" + (a < b ? a + "|" + b : b + "|" + a));
            }
        add("n:" + std::to_string(std::min<size_t>(run.size(), 8)));
        if (!in.fg.empty()) {
            add("fg:" + in.fg);
            for (size_t i = 0; i < ns; ++i) if (run[i] != in.fg) add("fgx:" + in.fg + "|" + run[i], 0.6f);
            if (!in.prevFg.empty() && in.prevFg != in.fg) { add("prev:" + in.prevFg, 0.7f); add("tr:" + in.prevFg + ">" + in.fg); }
        }
        if (!in.tab.empty()) { add("tab:" + in.tab); if (!in.fg.empty()) add("fgtab:" + in.fg + "|" + in.tab); }
        for (const auto& t : in.recentTabs) if (t != in.tab) add("rtab:" + t, 0.6f);
        for (const auto& e : in.events) {
            const float w = (float)std::exp(-e.second / 150.0);
            if (w < 0.05f) continue;
            add("ev:" + e.first, w);
            if (!in.fg.empty()) add("evfg:" + e.first + "|" + in.fg, w * 0.7f);
            if (e.first.rfind("copy:", 0) == 0) c.haveCopy = true;
        }
        return c;
    }

    // ------------------------------------------------------------------ prediction
    Verdict assess(const std::string& action, const Ctx& c) const {
        Verdict v;
        auto it = acts_.find(action);
        if (it == acts_.end()) return v;
        const Act& A = it->second;
        const double app = isOpen(action) ? graphTerm(action.substr(5), c.running) : 0.0;
        double z = rawZ(A, c.f) + gammaOf(A) * app - std::log(kPosW);
        v.p = sigm(z);
        v.p0 = (A.pos + 0.3) / (A.tot + 8.0);
        const double lift = v.p / std::max(1e-6, v.p0);
        v.wanted = std::min(1.0, v.p / 0.45) * std::clamp((lift - 1.0) / 1.2, 0.0, 1.0);
        v.eligible = eager_ ? (A.pos >= 1.0 || (isOpen(action) && nOf(action.substr(5)) >= 1.0))
                            : (A.pos >= 2.0 || (isOpen(action) && nOf(action.substr(5)) >= 20.0));
        if (A.pos < 2.0 && !eager_) v.wanted *= 0.7;                       // only graph evidence so far: be cautious
        return v;
    }
    // How much evidence there is for an action (positives / samples / launches seen). For test mode and "what do you know".
    struct Evidence { double pos = 0, tot = 0, n = 0; bool known = false; };
    Evidence evidence(const std::string& action) const {
        Evidence e;
        auto it = acts_.find(action);
        if (it == acts_.end()) return e;
        e.pos = it->second.pos; e.tot = it->second.tot; e.n = it->second.n; e.known = true;
        return e;
    }
    // Developer mode: a single observation is enough to be "eligible". In memory only, never saved.
    void setEager(bool on) { eager_ = on; }
    bool eager() const { return eager_; }
    std::vector<std::string> actionsWithPrefix(const std::string& prefix) const {
        std::vector<std::string> out;
        for (const auto& kv : acts_) if (kv.first.rfind(prefix, 0) == 0) out.push_back(kv.first);
        return out;
    }
    void setTarget(const std::string& action, const std::string& target) {
        Act& A = acts_[action];
        if (!target.empty()) A.target = target;
    }
    std::string target(const std::string& action) const {
        auto it = acts_.find(action);
        return it == acts_.end() ? std::string() : it->second.target;
    }
    void nudge(const std::string& action, double delta) {       // accept +, dismiss -, ignore - (small)
        auto it = acts_.find(action);
        if (it != acts_.end()) it->second.bias += (float)delta;
    }
    double nOf(const std::string& app) const { auto it = N_.find(app); return it == N_.end() ? 0.0 : it->second; }
    size_t size() const { return acts_.size(); }

    // ------------------------------------------------------------------ learning from what you do
    void snapshot(double now, const Ctx& c) {
        Snap s; s.t = now; s.f = c.f; s.running = c.running; s.haveCopy = c.haveCopy;
        snaps_.push_back(std::move(s));
        while (snaps_.size() > 90) snaps_.pop_front();
        // closeness graph: decayed co-presence
        constexpr double kDecay = 0.99985;
        S_ *= kDecay;
        for (auto& kv : N_) kv.second *= kDecay;
        for (auto& row : C_) for (auto& kv : row.second) kv.second *= kDecay;
        S_ += 1.0;
        for (const auto& a : c.running) {
            N_[a] += 1.0;
            for (const auto& b : c.running) if (a != b) C_[a][b] += 1.0;
        }
        if (C_.size() > 400 || N_.size() > 400) prune();
    }
    // `action` really happened: every recent snapshot that was within `horizon` of it learns "this led to that".
    void occurred(const std::string& action, double now, double horizon = kHorizon) {
        Act& A = acts_[action];
        A.lastPos = now;
        for (auto& s : snaps_) {
            if (now - s.t > horizon || s.hit.count(action)) continue;
            if (isOpen(action) && contains(s.running, action.substr(5))) continue;   // it was already open
            learn(A, action, s.f, s.running, true);
            s.hit.insert(action);
        }
    }
    // snapshots older than the horizon are final: whatever did not happen after them is a negative example
    void resolve(double now) {
        while (!snaps_.empty() && now - snaps_.front().t > kHorizon) {
            Snap s = std::move(snaps_.front()); snaps_.pop_front();
            for (auto& kv : acts_) {
                Act& A = kv.second;
                if (A.pos < 1.0 || s.hit.count(kv.first)) continue;
                if (isOpen(kv.first)) { if (contains(s.running, kv.first.substr(5))) continue; }
                else if (kv.first.rfind("paste:", 0) == 0) { if (!s.haveCopy) continue; }
                learn(A, kv.first, s.f, s.running, false);
            }
        }
        if (acts_.size() > 160) pruneActs();
    }

    // ------------------------------------------------------------------ "is this a good moment?"
    static FeatVec interruptFeats(const std::string& kind, const std::string& fg, double secSinceKey, size_t nRunning, int hour,
                                  double sinceLastShown, int recentIgnored, bool justSwitched, bool fullscreen) {
        FeatVec f;
        auto add = [&](const std::string& k) { f.emplace_back(fhash(k), 1.f); };
        const char* typing = secSinceKey < 1.5 ? "typing" : secSinceKey < 6.0 ? "just" : secSinceKey < 40.0 ? "recent" : "idle";
        const char* since = sinceLastShown < 10.0 ? "s10" : sinceLastShown < 60.0 ? "s60" : sinceLastShown < 600.0 ? "s600" : "long";
        const std::string ig = std::to_string(std::min(recentIgnored, 4));
        add("k:" + kind); add("kfg:" + kind + "|" + fg); add("kt:" + kind + "|" + typing);
        add("kh:" + kind + "|" + std::to_string(hour / 4)); add("t:" + std::string(typing)); add("fg:" + fg);
        add("nr:" + std::to_string(std::min<size_t>(nRunning, 8))); add("sl:" + std::string(since));
        add("ri:" + ig); add("rik:" + kind + "|" + ig);
        add(justSwitched ? "js:1" : "js:0"); add(fullscreen ? "fs:1" : "fs:0");
        return f;
    }
    double acceptProb(const FeatVec& f) const {
        double z = intrBias_;
        for (const auto& p : f) { auto it = intr_.find(p.first); if (it != intr_.end()) z += it->second * p.second; }
        return sigm(z);
    }
    void outcome(const std::string& kind, const FeatVec& f, bool accepted, double weight) {
        double sq = 1.0;
        for (const auto& p : f) sq += (double)p.second * p.second;
        const double g = weight * ((accepted ? 1.0 : 0.0) - acceptProb(f)), lr = 1.2 / sq;
        for (const auto& p : f) { float& w = intr_[p.first]; w += (float)(lr * (g * p.second - 0.002 * w)); }
        intrBias_ += (float)(lr * g * 0.5);
        nOut_[kind] += 1.0;
        if (intr_.size() > 3000) { for (auto it = intr_.begin(); it != intr_.end();) it = std::fabs(it->second) < 0.01f ? intr_.erase(it) : std::next(it); }
    }
    // multiplicative exploration noise, shrinking with the evidence for this kind of card
    double noise(const std::string& kind) {
        auto it = nOut_.find(kind);
        const double n = it == nOut_.end() ? 0.0 : it->second;
        const double u = 0.35 / std::sqrt(1.0 + n / 8.0);
        std::normal_distribution<double> nd(0.0, 1.0);
        return std::exp(std::clamp(u * nd(rng_), -0.7, 0.7));
    }
    int outcomes(const std::string& kind) const { auto it = nOut_.find(kind); return it == nOut_.end() ? 0 : (int)it->second; }

    void clear() { acts_.clear(); N_.clear(); C_.clear(); S_ = 0; snaps_.clear(); intr_.clear(); intrBias_ = 0; nOut_.clear(); }

    // ------------------------------------------------------------------ persistence (hashed features only: no app content)
    void write(std::string& out) const {
        auto num = [](double v) { char b[40]; std::snprintf(b, sizeof(b), "%.6g", v); return std::string(b); };
        for (const auto& kv : acts_) {
            const Act& A = kv.second;
            std::string tg = A.target;
            for (char& ch : tg) if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
            out += "XA\t" + kv.first + "\t" + num(A.bias) + "\t" + num(A.pos) + "\t" + num(A.tot) + "\t" + num(A.n) + "\t" + tg + "\n";
            for (const auto& w : A.w) if (std::fabs(w.second) > 0.005f) out += "XW\t" + kv.first + "\t" + std::to_string(w.first) + "\t" + num(w.second) + "\n";
        }
        out += "XS\t" + num(S_) + "\n";
        for (const auto& kv : N_) if (kv.second > 0.05) out += "XN\t" + kv.first + "\t" + num(kv.second) + "\n";
        for (const auto& row : C_) for (const auto& kv : row.second) if (kv.second > 0.05) out += "XG\t" + row.first + "\t" + kv.first + "\t" + num(kv.second) + "\n";
        out += "XB\t" + num(intrBias_) + "\n";
        for (const auto& kv : intr_) if (std::fabs(kv.second) > 0.005f) out += "XI\t" + std::to_string(kv.first) + "\t" + num(kv.second) + "\n";
        for (const auto& kv : nOut_) out += "XO\t" + kv.first + "\t" + num(kv.second) + "\n";
    }
    void readLine(const std::vector<std::string>& f) {
        const std::string& t = f[0];
        if (t == "XA" && f.size() >= 6) {
            Act& A = acts_[f[1]];
            A.bias = (float)std::atof(f[2].c_str()); A.pos = std::atof(f[3].c_str()); A.tot = std::atof(f[4].c_str()); A.n = std::atof(f[5].c_str());
            if (f.size() >= 7) A.target = f[6];
        } else if (t == "XW" && f.size() >= 4) acts_[f[1]].w[(uint32_t)std::strtoul(f[2].c_str(), nullptr, 10)] = (float)std::atof(f[3].c_str());
        else if (t == "XS" && f.size() >= 2) S_ = std::atof(f[1].c_str());
        else if (t == "XN" && f.size() >= 3) N_[f[1]] = std::atof(f[2].c_str());
        else if (t == "XG" && f.size() >= 4) C_[f[1]][f[2]] = std::atof(f[3].c_str());
        else if (t == "XB" && f.size() >= 2) intrBias_ = (float)std::atof(f[1].c_str());
        else if (t == "XI" && f.size() >= 3) intr_[(uint32_t)std::strtoul(f[1].c_str(), nullptr, 10)] = (float)std::atof(f[2].c_str());
        else if (t == "XO" && f.size() >= 3) nOut_[f[1]] = std::atof(f[2].c_str());
    }

private:
    bool eager_ = false;
    struct Sample { FeatVec f; double g = 0; bool y = false; };
    struct Act { std::vector<Sample> buf; std::unordered_map<uint32_t, float> w; float bias = -2.0f; double pos = 0, tot = 0, n = 0, lastPos = 0; std::string target; };
    struct Snap { double t = 0; FeatVec f; std::vector<std::string> running; bool haveCopy = false; std::set<std::string> hit; };

    static double gammaOf(const Act& A) { return kGamma / (1.0 + A.pos / 6.0); }   // the graph is a prior: it fades as real evidence arrives
    static bool isOpen(const std::string& a) { return a.rfind("open:", 0) == 0; }
    static bool contains(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

    static double rawZ(const Act& A, const FeatVec& f) {
        double z = A.bias;
        for (const auto& p : f) { auto it = A.w.find(p.first); if (it != A.w.end()) z += it->second * p.second; }
        return z;
    }
    // How much does the set of open apps "pull" `app`? Noisy-or over P(app open | a open), as a log-lift over how often app is
    // open anyway.
    double graphTerm(const std::string& app, const std::vector<std::string>& running) const {
        double keep = 1.0;
        for (const auto& a : running) {
            if (a == app) continue;
            const double n = nOf(a);
            if (n <= 0.0) continue;
            double pab = 0.0;
            auto ci = C_.find(a);
            if (ci != C_.end()) { auto cj = ci->second.find(app); if (cj != ci->second.end()) pab = std::min(1.0, cj->second / n); }
            keep *= 1.0 - (n / (n + 10.0)) * pab;
        }
        const double pg = 1.0 - keep, marginal = S_ > 0.0 ? nOf(app) / S_ : 0.0;
        return std::clamp(std::log((pg + 0.02) / (marginal + 0.02)), -2.0, 3.0);
    }
    // one normalised (NLMS) logistic step; `gt` is the precomputed closeness-graph term for this sample
    void step(Act& A, const FeatVec& f, double gt, bool y) {
        const double z = rawZ(A, f) + gammaOf(A) * gt;
        double sq = 1.0;
        for (const auto& p : f) sq += (double)p.second * p.second;
        const double wt = y ? kPosW : 1.0, g = wt * ((y ? 1.0 : 0.0) - sigm(z)), lr = 0.5 / sq / std::sqrt(1.0 + A.n / 300.0);
        for (const auto& p : f) { float& w = A.w[p.first]; w += (float)(lr * (g * p.second - 0.002 * w)); }
        A.bias += (float)(lr * g * 0.5);
    }
    // learn from one labelled snapshot, then replay a few random remembered ones: a single online pass over bursts of
    // near-identical samples would just chase whatever came last
    void learn(Act& A, const std::string& action, const FeatVec& f, const std::vector<std::string>& running, bool y) {
        const double gt = isOpen(action) ? graphTerm(action.substr(5), running) : 0.0;
        step(A, f, gt, y);
        A.n += 1.0; A.tot += 1.0; if (y) A.pos += 1.0;
        Sample sm{ f, gt, y };
        if (A.buf.size() < 300) A.buf.push_back(std::move(sm));
        else A.buf[rng_() % A.buf.size()] = std::move(sm);
        for (int i = 0; i < 4 && !A.buf.empty(); ++i) { const Sample& r = A.buf[rng_() % A.buf.size()]; step(A, r.f, r.g, r.y); }
        if (A.w.size() > 700) {
            for (auto it = A.w.begin(); it != A.w.end();) it = std::fabs(it->second) < 0.02f ? A.w.erase(it) : std::next(it);
        }
    }
    void prune() {
        for (auto it = N_.begin(); it != N_.end();) it = it->second < 0.3 ? N_.erase(it) : std::next(it);
        for (auto& row : C_) for (auto it = row.second.begin(); it != row.second.end();) it = it->second < 0.2 ? row.second.erase(it) : std::next(it);
        for (auto it = C_.begin(); it != C_.end();) it = it->second.empty() || !N_.count(it->first) ? C_.erase(it) : std::next(it);
    }
    void pruneActs() {
        std::vector<std::pair<double, std::string>> v;
        for (const auto& kv : acts_) v.emplace_back(kv.second.pos, kv.first);
        std::sort(v.begin(), v.end());
        for (size_t i = 0; i < v.size() / 5; ++i) acts_.erase(v[i].second);
    }

    std::map<std::string, Act> acts_;
    std::map<std::string, double> N_;
    std::map<std::string, std::map<std::string, double>> C_;
    double S_ = 0.0;
    std::deque<Snap> snaps_;
    std::unordered_map<uint32_t, float> intr_;
    float intrBias_ = 0.0f;
    std::map<std::string, double> nOut_;
    std::mt19937 rng_{ std::random_device{}() };
};

}  // namespace brain
