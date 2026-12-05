#include "Telemetry.h"
#include <cstdio>
using namespace brain;
static int n = 0, bad = 0;
#define CHECK(c) do { ++n; if (!(c)) { ++bad; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main() {
    // redaction
    CHECK(Redactor::mask("card 4111 1111 1111 1111 ok") == "card # ok");
    CHECK(Redactor::mask("call 555-1234 now") == "call 555-1234 now");             // short numbers survive
    CHECK(Redactor::mask("mail bob@example.com please") == "mail @ please");
    CHECK(Redactor::mask("key sk9aB3xZ7qLm2Vn8Kp4Rt6Yw1 end") == "key ~ end");
    CHECK(Redactor::mask("see you at 5pm") == "see you at 5pm");
    CHECK(Redactor::isSecretApp("keepassxc.exe") && !Redactor::isSecretApp("notepad.exe"));
    CHECK(Redactor::isPrivateTitle("new tab - google chrome (incognito)"));

    // log: masks on the way in, survives a save/load round trip with tabs and newlines in the text
    EventLog log(5);
    log.add(1, "clip", "copy", "pin 123456789012", "a\tb\nc");
    CHECK(log.all().back().a == "pin #");
    for (int i = 0; i < 10; ++i) log.add(2 + i, "fg", "focus", "app" + std::to_string(i));
    CHECK(log.size() == 5);                                                         // ring is bounded
    EventLog l2(5); l2.load(log.save());
    CHECK(l2.size() == 5 && l2.all().back().a == "app9" && l2.all().front().a == "app5");
    EventLog l3(10); l3.add(1, "clip", "copy", "x", "a\tb\nc\\d"); EventLog l4(10); l4.load(l3.save());
    CHECK(l4.all().back().b == "a\tb\nc\\d");

    // miner: works for ANY keys. copy in browser -> paste in sheets, 6 times; plus an unrelated constant background key
    SequenceMiner m(120);
    double t = 1000;
    for (int i = 0; i < 6; ++i) {
        m.observe(t, "fg:slack", false);
        m.observe(t + 5, "copy:chrome", false);
        m.observe(t + 20, "paste:sheets", true);
        t += 3600;
    }
    m.observe(t, "copy:chrome", false);
    auto p = m.predict(t + 2);
    CHECK(!p.empty() && p[0].key == "paste:sheets");
    CHECK(!p.empty() && (p[0].because == "copy:chrome" || p[0].because == "fg:slack"));
    CHECK(!p.empty() && p[0].p > 0.4 && p[0].lift > 1.5);
    // nothing going on -> nothing predicted (quiet is correct)
    CHECK(SequenceMiner(120).predict(5).empty());
    m.observe(t + 3, "paste:sheets", true);                                          // already done -> not suggested again
    CHECK(m.predict(t + 4).empty() || m.predict(t + 4)[0].key != "paste:sheets");
    // too little evidence -> silent
    SequenceMiner few(120);
    few.observe(0, "a", false); few.observe(5, "b", true); few.observe(100, "a", false);
    CHECK(few.predict(101).empty());
    // decay shrinks support below the threshold eventually
    SequenceMiner d(120); double tt = 0;
    for (int i = 0; i < 4; ++i) { d.observe(tt, "x", false); d.observe(tt + 5, "y", true); tt += 1000; }
    d.observe(tt, "x", false);
    CHECK(!d.predict(tt + 1).empty());
    d.decay(0.3);
    CHECK(d.predict(tt + 1).empty());

    // miner persistence + bounded memory
    {
        SequenceMiner a(120); double q = 0;
        for (int i = 0; i < 5; ++i) { a.observe(q, "copy:\tchrome", false); a.observe(q + 5, "paste:sheets", true); q += 1000; }
        a.observe(q, "copy:\tchrome", false);
        std::string blob; a.write(blob);
        SequenceMiner b(120);
        size_t pos = 0;
        while (pos < blob.size()) {
            size_t e = blob.find('\n', pos); if (e == std::string::npos) e = blob.size();
            std::vector<std::string> f; size_t p0 = pos;
            for (;;) { size_t t = blob.find('\t', p0); if (t == std::string::npos || t >= e) { f.push_back(blob.substr(p0, e - p0)); break; } f.push_back(blob.substr(p0, t - p0)); p0 = t + 1; }
            b.readLine(f); pos = e + 1;
        }
        b.observe(q + 1, "copy:\tchrome", false);
        CHECK(!b.predict(q + 2).empty() && b.predict(q + 2)[0].key == "paste:sheets");
        CHECK(b.edges() == a.edges());
        SequenceMiner big(10);
        for (int i = 0; i < 45000; ++i) big.observe(i * 100.0, "k" + std::to_string(i % 50), (i % 3) == 0);
        CHECK(big.contexts() <= 50);                                                // still bounded after tens of thousands of events
    }
    std::printf("%d checks, %d failed\n", n, bad);
    return bad ? 1 : 0;
}
