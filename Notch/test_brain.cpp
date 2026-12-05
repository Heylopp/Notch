// g++ -std=c++17 -I.. tests/test_brain.cpp -o test_brain && ./test_brain
// (run from the project folder:  g++ -std=c++17 -I. tests/test_brain.cpp -o test_brain && ./test_brain)
#include "Brain.h"
#include <cstdio>

static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace brain;

static bool hasReply(const std::vector<ReplySuggestion>& v, const char* text) {
    for (const auto& s : v) if (s.text == text) return true;
    return false;
}

int main() {
    const double T0 = 1.7e9;           // some unix time
    const double D = DAY;

    // ------------------------------------------------------------ utf-8 + text helpers
    {
        const std::string s = "h\xC3\xA9llo \xF0\x9F\x98\x82";                 // "héllo 😂"
        auto u = decodeUtf8(s);
        CHECK(u.size() == 7);
        CHECK(encodeUtf8(u) == s);
        CHECK(cutChars(s, 3) == "h\xC3\xA9l");                                   // never mid-character
        CHECK(cutChars(s, 100) == s);
        CHECK(lowerUtf8("HeLLo") == "hello");
        CHECK(lowerUtf8("\xD0\x9F\xD0\xA0\xD0\x98") == "\xD0\xBF\xD1\x80\xD0\xB8");   // Cyrillic ПРИ -> при
        CHECK(trim("  a b \n") == "a b");
        CHECK(decodeUtf8(std::string("a\xFF" "b")).size() == 2);                 // junk bytes are skipped, not fatal
        CHECK(decay(0, 10) == 1.0);
        CHECK(std::fabs(decay(10 * D, 10) - 0.5) < 1e-9);
        CHECK(std::fabs(decay(20 * D, 10) - 0.25) < 1e-9);
    }

    // ------------------------------------------------------------ message analysis
    {
        CHECK(analyze("lmao").laugh);
        CHECK(analyze("HAHAHA that is great").laugh);
        CHECK(analyze("jajaja").laugh);
        CHECK(analyze("lolol").laugh);
        CHECK(analyze("so funny \xF0\x9F\x98\x82").laugh);
        CHECK(analyze("\xD7\x97\xD7\x97\xD7\x97").laugh);                        // Hebrew laugh
        CHECK(!analyze("hello there").laugh);
        CHECK(!analyze("that is a hat").laugh);                                  // "hat" is not a laugh
        CHECK(analyze("are you coming?").question);
        CHECK(analyze("where are we meeting").question);                         // question word first
        CHECK(!analyze("see you there").question);
        CHECK(analyze("thanks!").thanks);
        CHECK(analyze("ty").thanks);
        CHECK(analyze("hey").greet);
        CHECK(analyze("gn").bye);
        CHECK(analyze("\xF0\x9F\x98\x82\xF0\x9F\x98\x82").emojiOnly);
        CHECK(!analyze("ok \xF0\x9F\x98\x82").emojiOnly);
        CHECK(analyze("one two three").words == 3);
    }

    // ------------------------------------------------------------ features
    {
        FeatureVec a = featurize("lmao that is so funny"), b = featurize("haha this is hilarious");
        FeatureVec c = featurize("can you send me the invoice?");
        CHECK(!a.empty());
        CHECK(std::fabs(cosine(a, a) - 1.0f) < 1e-4f);                           // L2-normalised
        CHECK(cosine(a, b) > cosine(a, c));                                      // the laugh signal links different wording
        CHECK(featurize("").empty());
        CHECK(featurize("haaaaaaa") == featurize("haaa"));                       // letter runs are capped
    }

    // ------------------------------------------------------------ sanitizeReply: what may be remembered
    {
        std::string out;
        CHECK(sanitizeReply("  lmao  ", out) && out == "lmao");
        CHECK(sanitizeReply("haha \xF0\x9F\x92\x80", out));
        CHECK(!sanitizeReply("", out));
        CHECK(!sanitizeReply("   ", out));
        CHECK(!sanitizeReply("check https://example.com/x", out));
        CHECK(!sanitizeReply("see www.example.com", out));
        CHECK(!sanitizeReply("mail me at bob@example.com", out));
        CHECK(sanitizeReply("lol @bob", out));                                   // an @mention is fine, an e-mail is not
        CHECK(!sanitizeReply("my number is 0541234567", out));                   // long digit run
        CHECK(sanitizeReply("see you at 8", out));
        CHECK(!sanitizeReply("/shrug", out));                                    // slash-commands
        CHECK(!sanitizeReply("!ban someone", out));
        CHECK(!sanitizeReply(std::string(81, 'a'), out));                        // too long to be a "quick reply"
        CHECK(!sanitizeReply("a b c d e f g h i j k l m n o", out));             // too many words
        CHECK(sanitizeReply("line one\nline two", out) && out == "line one line two");
        CHECK(replyKeyOf("Lmao!!") == replyKeyOf("lmao"));
        CHECK(isEmojiOnlyText("\xF0\x9F\x98\x82!") && !isEmojiOnlyText("ok"));
    }

    // ------------------------------------------------------------ reply memory
    {
        ReplyMemory m;
        // alex always laughs back at jokes with "lmao"; boss gets a polite "sure"
        for (int i = 0; i < 4; ++i) {
            CHECK(m.learn("alex", "that is so funny lol", "lmao", T0 + i * 100));
            CHECK(m.learn("alex", "haha can't believe it", "lmao", T0 + i * 100 + 5));
        }
        for (int i = 0; i < 4; ++i) m.learn("boss", "can you join the call at 3?", "sure, joining", T0 + i * 100 + 20);
        m.learn("boss", "thanks for the update", "np", T0 + 500);

        const double now = T0 + 1000;
        auto s = m.suggest("alex", "omg this is hilarious lol", now, "alex");
        CHECK(!s.empty() && s[0].text == "lmao");
        CHECK(s[0].fromContact);
        CHECK(s[0].confidence > 0.3f && s[0].confidence <= 0.98f);
        CHECK(s[0].why.find("alex") != std::string::npos);
        auto q = m.suggest("boss", "can you join the call at 4?", now, "boss");
        CHECK(!q.empty() && q[0].text == "sure, joining");

        // nothing like it in memory -> it says nothing (staying quiet is correct)
        CHECK(m.suggest("alex", "zxqv wibble", now).empty());
        CHECK(ReplyMemory().suggest("alex", "hello", now).empty());

        // the same person's habit wins over what other people said to the same sort of message
        ReplyMemory m2;
        for (int i = 0; i < 3; ++i) { m2.learn("mom", "what are you up to?", "nothing much", T0 + i); m2.learn("friend", "what are you up to?", "gaming", T0 + 10 + i); }
        auto sm = m2.suggest("mom", "what are you up to?", T0 + 100);
        CHECK(!sm.empty() && sm[0].text == "nothing much");
        auto sf = m2.suggest("friend", "what are you up to?", T0 + 100);
        CHECK(!sf.empty() && sf[0].text == "gaming");

        // learning the same exchange again strengthens it instead of duplicating it
        ReplyMemory m3;
        m3.learn("a", "hello there", "hi", T0);
        m3.learn("a", "hello there", "Hi", T0 + 1);
        CHECK(m3.size() == 1);

        // rejected replies are never stored
        CHECK(!m3.learn("a", "hello", "see https://x.y", T0));
        CHECK(!m3.learn("a", "", "ok", T0));

        // feedback: dismissing pushes a reply down, accepting pulls it up
        ReplyMemory m4;
        for (int i = 0; i < 3; ++i) { m4.learn("a", "are we still on for tonight?", "yes", T0 + i); m4.learn("a", "are we still on for tonight?", "yep", T0 + 10 + i); }
        const double n4 = T0 + 100;
        auto before = m4.suggest("a", "are we still on for tonight?", n4);
        CHECK(before.size() >= 2);
        const std::string top = before[0].text;
        for (int i = 0; i < 3; ++i) m4.feedback("a", top, false, n4);
        auto after = m4.suggest("a", "are we still on for tonight?", n4);
        CHECK(!after.empty() && after[0].text != top);

        // forget
        m.forgetContact("ALEX");                                                 // case-insensitive
        auto gone = m.suggest("alex", "that is so funny lol", now, "alex");
        CHECK(!hasReply(gone, "lmao") || gone[0].fromContact == false);
        m.clear();
        CHECK(m.size() == 0);

        // old memories fade: a reply from two years ago is weaker than yesterday's
        ReplyMemory m5;
        m5.learn("a", "good morning", "morning", T0 - 730 * D);
        m5.learn("a", "good morning", "gm", T0 - 1 * D);
        auto r5 = m5.suggest("a", "good morning", T0);
        CHECK(!r5.empty() && r5[0].text == "gm");
    }

    // ------------------------------------------------------------ verification codes
    {
        CHECK(findVerificationCode("Your code is 482913") == "482913");
        CHECK(findVerificationCode("482913 is your verification code") == "482913");
        CHECK(findVerificationCode("Use 1234 as your one-time passcode") == "1234");
        CHECK(findVerificationCode("G-123456 is your Google verification code") == "123456");
        CHECK(findVerificationCode("hey the code for the door is 55 maybe").empty());   // too short
        CHECK(findVerificationCode("see you at 18:30").empty());                        // no code word, and a time
        CHECK(findVerificationCode("Your security code: 12:30 today").empty());
        CHECK(findVerificationCode("verification code, charged $4500.00").empty());      // a price is not a code
        CHECK(findVerificationCode("lunch tomorrow 123456?").empty());                   // digits but no code word
        CHECK(findVerificationCode("kod imut").empty());
        CHECK(findVerificationCode("\xD7\xA7\xD7\x95\xD7\x93 \xD7\x90\xD7\x99\xD7\x9E\xD7\x95\xD7\xAA 5566") == "5566");   // Hebrew
    }

    // ------------------------------------------------------------ habits
    {
        HabitModel h;
        // "song A" played at 9am on weekdays, every day for 10 days; B only once
        for (int d = 0; d < 10; ++d) h.record("song", "A", "Artist - A", T0 + d * D, 9, 2);
        h.record("song", "B", "Artist - B", T0 + 3 * D, 22, 2);
        const double now = T0 + 10 * D;
        CHECK(h.size() == 2);
        CHECK(h.recentCount("song", "A", now, 7.0) == 7 || h.recentCount("song", "A", now, 7.0) == 8);
        CHECK(h.recentCount("song", "nope", now, 7.0) == 0);

        auto r = h.rank("song", now, 9, 2);
        CHECK(r.size() == 2 && r[0].item->key == "A");
        CHECK(r[0].affinity > 0.5);                                              // 9am is where it lives
        auto late = h.rank("song", now, 3, 2);
        CHECK(!late.empty() && late[0].item->key == "A" && late[0].affinity < r[0].affinity);

        // "after A comes B": a chain the model should pick up
        HabitModel c;
        for (int i = 0; i < 6; ++i) { c.record("song", "A", "A", T0 + i * 100.0, 12, 1); c.record("song", "B", "B", T0 + i * 100.0 + 10, 12, 1); }
        c.record("song", "C", "C", T0 + 700, 12, 1);
        auto after = c.rank("song", T0 + 800, 12, 1, "A");
        CHECK(!after.empty());
        double tB = 0, tC = 0;
        for (const auto& x : after) { if (x.item->key == "B") tB = x.trans; if (x.item->key == "C") tC = x.trans; }
        CHECK(tB > tC);

        h.clear();
        CHECK(h.size() == 0);
    }

    // ------------------------------------------------------------ paste habit
    {
        PasteModel p;
        PasteModel::Pred pr;
        CHECK(!p.predict("chrome.exe", T0, pr));
        for (int i = 0; i < 5; ++i) p.observePaste("chrome.exe", "figma.exe", T0 + i);
        p.observePaste("chrome.exe", "notepad.exe", T0 + 10);
        CHECK(p.predict("chrome.exe", T0 + 20, pr));
        CHECK(pr.dst == "figma.exe" && pr.p > 0.7 && pr.n > 5.0);
        p.observePaste("", "x", T0);                                              // empty names are ignored
        CHECK(!p.predict("unknown.exe", T0, pr));
    }

    // ------------------------------------------------------------ the gate
    {
        Gate g;
        UserState free;                                                           // nothing going on
        free.secSinceKey = 99.0;
        Candidate strong{ "reply", 0.95f, 0.9f }, weak{ "reply", 0.05f, 0.1f }, mid{ "reply", 0.5f, 0.3f };
        const double now = 1000.0;

        CHECK(g.decide(strong, free, now) == Tier::Pop);
        CHECK(g.decide(weak, free, now) == Tier::Drop);
        CHECK(g.decide(mid, free, now) == Tier::Pulse || g.decide(mid, free, now) == Tier::Silent);

        UserState fs = free; fs.fullscreen = true;
        CHECK(g.decide(strong, fs, now) == Tier::Silent);                         // never interrupt a game / video
        UserState call = free; call.inCall = true;
        CHECK(g.decide(strong, call, now) == Tier::Silent);
        UserState dnd = free; dnd.dnd = true;
        CHECK(g.decide(strong, dnd, now) == Tier::Silent);
        UserState busy = free; busy.notchBusy = true;
        CHECK(g.decide(strong, busy, now) == Tier::Silent);
        CHECK(g.decide(weak, fs, now) == Tier::Drop);                             // junk stays junk

        UserState typing = free; typing.secSinceKey = 0.3;
        CHECK(g.decide(strong, typing, now) == Tier::Pulse);                      // mid-sentence: peek, don't pop

        // two pops in a row: the second one is turned down to a pulse
        g.shown(Tier::Pop, now);
        CHECK(g.decide(strong, free, now + 3.0) == Tier::Silent);                 // too soon even for a pulse
        CHECK(g.decide(strong, free, now + 5.0) == Tier::Pulse);
        CHECK(g.decide(strong, free, now + 11.0) == Tier::Pop);
        // two pulses right after each other: the second is silent
        Gate g2;
        g2.shown(Tier::Pulse, now);
        Candidate pulseish{ "paste", 0.55f, 0.4f };
        CHECK(g2.decide(pulseish, free, now + 1.0) == Tier::Silent);
        CHECK(g2.decide(pulseish, free, now + 5.0) == Tier::Pulse);

        // daily budget: after 30 pops it stops popping
        Gate g3;
        for (int i = 0; i < 30; ++i) g3.shown(Tier::Pop, now + i * 20.0);
        CHECK(g3.popsInLastDay(now + 30 * 20.0) == 30);
        CHECK(g3.decide(strong, free, now + 30 * 20.0 + 15.0) == Tier::Pulse);
        CHECK(g3.decide(strong, free, now + 2 * DAY) == Tier::Pop);                // a new day

        // people who accept more are told more; who dismisses is left alone
        Gate ga, gd;
        for (int i = 0; i < 20; ++i) { ga.feedback("code", true); gd.feedback("code", false); }
        CHECK(ga.acceptRate("code") > 0.8f && gd.acceptRate("code") < 0.2f);
        CHECK(ga.acceptRate("never-seen") == 0.5f);
        Candidate borderline{ "code", 0.5f, 0.3f };                               // score 0.45: pulse territory
        auto tierRank = [](Tier t) { return (int)t; };
        CHECK(tierRank(ga.decide(borderline, free, now)) > tierRank(gd.decide(borderline, free, now)));
        // ignoring counts less than an explicit dismiss
        Gate gi, gx;
        for (int i = 0; i < 10; ++i) { gi.feedback("play", false, true); gx.feedback("play", false, false); }
        CHECK(gi.acceptRate("play") > gx.acceptRate("play"));
    }

    // ------------------------------------------------------------ persistence
    {
        Brain b;
        for (int i = 0; i < 3; ++i) b.replies.learn("alex", "that is so funny lol", "lmao", T0 + i);
        b.replies.learn("mom", "dinner at 7?", "ok, see you", T0 + 5);
        b.replies.feedback("alex", "lmao", true, T0 + 6);
        b.replies.learn("tab\tman", "line\nbreak", "back\\slash", T0 + 7);          // separators in the data survive escaping
        for (int d = 0; d < 5; ++d) b.habits.record("song", "A\x1F" "x", "Artist \xE2\x80\x93 A", T0 + d * DAY, 9, 3);
        b.paste.observePaste("chrome.exe", "figma.exe", T0);
        b.gate.feedback("reply", true);
        b.gate.shown(Tier::Pop, T0);

        const std::string blob = b.serialize();
        CHECK(blob.rfind("NOTCHBRAIN\t1\n", 0) == 0);

        Brain c;
        CHECK(c.load(blob));
        CHECK(c.replies.size() == b.replies.size());
        CHECK(c.habits.size() == b.habits.size());
        auto s1 = b.replies.suggest("alex", "this is so funny lol", T0 + 100, "alex");
        auto s2 = c.replies.suggest("alex", "this is so funny lol", T0 + 100, "alex");
        CHECK(!s1.empty() && !s2.empty() && s1[0].text == s2[0].text && std::fabs(s1[0].confidence - s2[0].confidence) < 1e-3f);
        auto s3 = c.replies.suggest("tab\tman", "line break", T0 + 100);
        CHECK(hasReply(s3, "back\\slash"));
        PasteModel::Pred pr;
        CHECK(c.paste.predict("chrome.exe", T0 + 1, pr) && pr.dst == "figma.exe");
        CHECK(std::fabs(c.gate.acceptRate("reply") - b.gate.acceptRate("reply")) < 1e-6f);
        CHECK(c.gate.popsInLastDay(T0 + 1) == 1);
        CHECK(c.habits.recentCount("song", "A\x1F" "x", T0 + 5 * DAY, 30.0) == 5);
        CHECK(c.serialize() == blob || c.serialize().size() == blob.size());      // stable (map order)

        Brain bad;
        CHECK(!bad.load("not a brain"));
        CHECK(!bad.load("NOTCHBRAIN\t2\n"));                                       // an unknown version is refused, not guessed at
        CHECK(!bad.load(""));
        CHECK(bad.replies.size() == 0);

        // garbage lines inside a valid file are skipped, not fatal
        Brain d;
        CHECK(d.load("NOTCHBRAIN\t1\nR\tonly\ttwo\nH\tx\nZZ\t1\nR\ta\thello there\thi\t100\t1\n"));
        CHECK(d.replies.size() == 1);

        b.clear();
        CHECK(b.replies.size() == 0 && b.habits.size() == 0);
    }

    // ---- test-mode support: relaxed reply floor, per-contact counts, evidence, eager flag
    {
        ReplyMemory m;
        const double T = 1.7e9;
        m.learn("alex", "omg this is hilarious lol", "lmao", T);
        m.learn("alex", "omg this is hilarious lol", "lmao", T + 10);
        m.learn("boss", "can you join the call at 3?", "sure, joining", T + 20);
        // the minimum confidence is a real knob: an impossible floor returns nothing, a tiny one never returns less
        CHECK(m.suggest("alex", "omg this is hilarious lol", T + 100, "alex", 3, 1.5f).empty());
        CHECK(m.suggest("alex", "omg this is hilarious lol", T + 100, "alex", 3, 0.01f).size() >= m.suggest("alex", "omg this is hilarious lol", T + 100, "alex", 3).size());
        const auto cc = m.contactCounts();
        CHECK(cc.size() == 2 && cc[0].first == "alex" && cc[0].second >= 1);     // most-replied contact first, counts only

        ContextModel c;
        CHECK(!c.evidence("open:x.exe").known);
        CHECK(!c.eager());
        c.setEager(true);
        CHECK(c.eager());
        c.setEager(false);
        CHECK(!c.eager());
    }

    // the universal miner rides along in the saved brain
    {
        Brain a; double t = 0;
        for (int i = 0; i < 5; ++i) { a.seq.observe(t, "copy:chrome", false); a.seq.observe(t + 5, "paste:excel", true); t += 1000; }
        a.seq.observe(t, "copy:chrome", false);
        Brain b;
        CHECK(b.load(a.serialize()));
        b.seq.observe(t, "copy:chrome", false);                 // the live context is not saved; it refills as things happen
        const auto p = b.seq.predict(t + 1);
        CHECK(!p.empty() && p[0].key == "paste:excel");
        b.clear();
        CHECK(b.seq.predict(t + 1).empty());
    }
    std::printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
