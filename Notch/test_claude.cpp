// Claude backend logic checks: g++ -std=c++20 -Wall -Wextra test_claude.cpp -o test_claude && ./test_claude
#include "ClaudeProtocol.h"
#include <cstdio>
using namespace claudeproto;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
using V = ReplyTracker::Verdict;

int main() {
    // ---- jsLiteral ----
    CHECK(jsLiteral(L"hi") == L"\"hi\"");
    CHECK(jsLiteral(L"a\"b\\c\nd\te") == L"\"a\\\"b\\\\c\\nd\\te\"");
    CHECK(jsLiteral(std::wstring(1, (wchar_t)1)) == L"\"\\u0001\"");
    CHECK(jsLiteral(L"</script>") == L"\"</script>\"");          // fine inside ExecuteScript: it is not HTML

    // ---- parseFlat ----
    {
        auto m = parseFlat(L"{\"ok\":true,\"gen\":false,\"n\":3,\"text\":\"line1\\nline \\\"2\\\" \\u00e9\"}");
        CHECK(flag(m, L"ok") && !flag(m, L"gen") && field(m, L"n") == L"3");
        CHECK(field(m, L"text") == L"line1\nline \"2\" \u00e9");
    }
    {   // nested values are skipped, later keys still read
        auto m = parseFlat(L"{\"a\":{\"x\":[1,2,{\"y\":\"}\"}]},\"b\":\"ok\"}");
        CHECK(field(m, L"b") == L"ok" && m.count(L"a") == 1 && field(m, L"a").empty());
    }
    {   // surrogate pair (U+1F389) -> one code point where wchar_t is 32-bit, two units where it is 16-bit
        auto m = parseFlat(L"{\"t\":\"\\ud83c\\udf89\"}");
        const std::wstring t = field(m, L"t");
        CHECK(sizeof(wchar_t) == 4 ? (t.size() == 1 && t[0] == 0x1F389) : (t.size() == 2 && t[0] == 0xD83C && t[1] == 0xDF89));
    }
    CHECK(parseFlat(L"").empty() && parseFlat(L"null").empty() && parseFlat(L"\"str\"").empty());
    CHECK(parseFlat(L"{\"a\":\"unterminated").count(L"a") == 1);   // no crash on garbage

    // ---- Chrome DevTools Protocol helpers ----
    {
        std::wstring v;
        CHECK(cdpStringValue(L"{\"id\":7,\"result\":{\"result\":{\"type\":\"string\",\"value\":\"{\\\"ok\\\":true,\\\"text\\\":\\\"a\\\\nb\\\"}\"}}}", v));
        const auto m2 = parseFlat(v);
        CHECK(flag(m2, L"ok") && field(m2, L"text") == L"a\nb");
        CHECK(!cdpStringValue(L"{\"id\":8,\"result\":{\"result\":{\"type\":\"object\",\"subtype\":\"error\"},\"exceptionDetails\":{\"value\":\"x\"}}}", v));
        CHECK(!cdpStringValue(L"{\"id\":9,\"result\":{\"result\":{\"type\":\"undefined\"}}}", v));
        CHECK(cdpId(L"{\"id\":42,\"result\":{}}") == 42 && cdpId(L"{\"method\":\"Page.loadEventFired\",\"params\":{}}") == -1 && cdpId(L"") == -1);
        const std::string list = "[ {\n \"description\": \"\",\n \"id\": \"AB\",\n \"title\": \"x\",\n \"type\": \"background_page\",\n \"url\": \"chrome-extension://q\",\n \"webSocketDebuggerUrl\": \"ws://127.0.0.1:1/devtools/page/BG\"\n}, {\n \"id\": \"CD\",\n \"type\": \"page\",\n \"url\": \"https://claude.ai/login\",\n \"webSocketDebuggerUrl\": \"ws://127.0.0.1:51234/devtools/page/CD\"\n} ]";
        CHECK(findPageWsUrl(list) == "ws://127.0.0.1:51234/devtools/page/CD");
        CHECK(findPageWsUrl("[]").empty() && findPageWsUrl("").empty() && findPageWsUrl("{\"type\": \"page\"").empty());
        CHECK(wsPath("ws://127.0.0.1:51234/devtools/page/CD") == "/devtools/page/CD" && wsPath("nonsense").empty());
    }

    // ---- ReplyTracker: a normal streamed answer ----
    {
        ReplyTracker t(10, 60, 3); t.begin(0);
        CHECK(t.feed(false, false, L"", 1) == V::Waiting);
        CHECK(t.feed(true, false, L"", 2) == V::Waiting);                 // writing started, nothing readable yet
        CHECK(t.feed(true, true, L"Hel", 3) == V::Partial);
        CHECK(t.feed(true, true, L"Hello th", 4) == V::Partial);
        CHECK(t.feed(true, true, L"Hello there", 5) == V::Partial);
        CHECK(t.feed(true, true, L"Hello there", 6) == V::Waiting);       // still "writing": a pause is not the end
        CHECK(t.feed(true, true, L"Hello there", 7) == V::Waiting);
        V v = t.feed(false, true, L"Hello there", 8);                     // the Stop button is gone and the text held still: finished
        CHECK(v == V::Done && t.text() == L"Hello there");
    }
    // ---- an old reply on the page is not the answer ----
    {
        ReplyTracker t(10, 60, 2); t.begin(0);
        CHECK(t.feed(false, false, L"previous answer", 1) == V::Waiting);    // fresh=false: it is the last prompt's reply
        CHECK(t.feed(false, false, L"previous answer", 5) == V::Waiting);
        CHECK(t.feed(false, false, L"previous answer", 11) == V::Timeout);   // Claude never started
    }
    // ---- the Stop-button selector broke (gen never true): stable text is accepted ----
    {
        ReplyTracker t(10, 60, 3); t.begin(0);
        CHECK(t.feed(false, true, L"Short.", 1) == V::Partial);
        CHECK(t.feed(false, true, L"Short.", 2) == V::Waiting);
        CHECK(t.feed(false, true, L"Short.", 3) == V::Waiting);
        CHECK(t.feed(false, true, L"Short.", 4) == V::Done);
    }
    // ---- gen stuck on true: the answer is taken at the total timeout ----
    {
        ReplyTracker t(10, 30, 3); t.begin(100);
        CHECK(t.feed(true, true, L"Answer", 101) == V::Partial);
        CHECK(t.feed(true, true, L"Answer", 120) == V::Waiting);
        CHECK(t.feed(true, true, L"Answer", 131) == V::Done && t.text() == L"Answer");
    }
    // ---- writing started but no text ever appears ----
    {
        ReplyTracker t(10, 30, 3); t.begin(0);
        CHECK(t.feed(true, false, L"", 1) == V::Waiting);
        CHECK(t.feed(true, false, L"", 31) == V::Timeout);
    }
    // ---- cleanReply: label, icon boxes, repeats ----
    {
        std::wstring raw = L"Claude responded: Doing well, thanks!\n\nDoing well, thanks! Ready whenever you\u2019ve got something to ask.\n\n\uE001\n\uE002\n\uE003\nCopy\n";
        CHECK(cleanReply(raw) == L"Doing well, thanks! Ready whenever you\u2019ve got something to ask.");
        CHECK(cleanReply(L"Claude responded:\nHi there\n\nHi there") == L"Hi there");
        CHECK(cleanReply(L"One.\r\n\r\n\r\nTwo.") == L"One.\n\nTwo.");
        CHECK(cleanReply(L"") == L"");
        CHECK(std::wstring(kPollJs).find(L"hubText(last)") != std::wstring::npos);
    }
    // ---- extractActions: [[do: ...]] tags ----
    {
        auto a = extractActions(L"Opening it now.\n[[do: open spotify]]", false);
        CHECK(a.text == L"Opening it now." && a.commands.size() == 1 && a.commands[0] == L"open spotify");
        auto b = extractActions(L"Quieter and paused. [[do: volume 20]]\n[[DO:  pause ]]", false);
        CHECK(b.commands.size() == 2 && b.commands[0] == L"volume 20" && b.commands[1] == L"pause" && b.text == L"Quieter and paused.");
        auto c = extractActions(L"Sure.\n[[do: vol", true);                 // half-written while streaming: hidden
        CHECK(c.text == L"Sure." && c.commands.empty());
        CHECK(extractActions(L"Sure.\n[[d", true).text == L"Sure.");
        CHECK(extractActions(L"Sure.\n[", true).text == L"Sure.");
        CHECK(extractActions(L"a [b] c", true).text == L"a [b] c");          // ordinary brackets stay
        CHECK(extractActions(L"Plain answer.", false).commands.empty());
        auto d = extractActions(L"Oops [[do: unfinished", false);            // finished reply with a broken tag: nothing runs
        CHECK(d.commands.empty());
        CHECK(extractActions(L"x [[do: ]] y", false).commands.empty());      // empty command ignored
        CHECK(extractActions(L"x [[do: a\nb]] y", false).commands.empty());  // multi-line command ignored
        CHECK(std::wstring(kPreamble).find(L"[[do:") != std::wstring::npos);
    }
    // ---- the scripts at least mention what they must (guards against an accidental edit) ----
    CHECK(std::wstring(kSendJs).find(L"insertText") != std::wstring::npos);
    CHECK(std::wstring(kPollJs).find(L"hubMsgs()") != std::wstring::npos);
    CHECK(std::wstring(kStateJs).find(L"composer") != std::wstring::npos);

    // ---- voice calls ----
    CHECK(callCommand(L"call claude") == 1 && callCommand(L"  Call.  ") == 1 && callCommand(L"/voice call") == 1 && callCommand(L"Talk to Claude!") == 1);
    CHECK(callCommand(L"hang up") == 2 && callCommand(L"End the call.") == 2);
    CHECK(callCommand(L"mute mic") == 3 && callCommand(L"unmute microphone") == 4);
    CHECK(callCommand(L"mute") == 0 && callCommand(L"unmute") == 0);           // stay the local volume commands
    CHECK(callCommand(L"call mom") == 0 && callCommand(L"call me a taxi") == 0 && callCommand(L"") == 0 && callCommand(L"what is a call") == 0);
    {
        auto st = parseVoice(parseFlat(L"{\"ok\":true,\"active\":true,\"canStart\":false,\"muted\":false,\"phase\":\"speaking\"}"));
        CHECK(st.ok && st.active && !st.canStart && !st.muted && st.phase == L"speaking");
        CHECK(!parseVoice(parseFlat(L"{\"ok\":false,\"why\":\"x\"}")).ok);
    }
    {
        using VV = VoiceTracker::Verdict;
        VoiceState on; on.ok = true; on.active = true; on.phase = L"listening";
        VoiceState off; off.ok = true;
        VoiceState bad;                                                     // ok = false: a hiccup
        VoiceTracker t(15.0, 3);
        t.begin(0);
        CHECK(t.feed(off, 1) == VV::Connecting);
        CHECK(t.feed(bad, 2) == VV::Connecting);
        CHECK(t.feed(on, 3) == VV::Live && t.phase() == L"listening");
        CHECK(t.feed(bad, 4) == VV::Live);                                  // a failed poll while live does not end the call
        CHECK(t.feed(off, 5) == VV::Live && t.feed(off, 6) == VV::Live);    // gone for one / two polls: still counted as live
        CHECK(t.feed(on, 7) == VV::Live);                                   // back: the counter resets
        CHECK(t.feed(off, 8) == VV::Live && t.feed(off, 9) == VV::Live && t.feed(off, 10) == VV::Ended);
        VoiceTracker u(15.0, 3);
        u.begin(100);
        CHECK(u.feed(off, 110) == VV::Connecting && u.feed(off, 116) == VV::Timeout);
    }
    {   // voice / model picker commands
        std::wstring n;
        CHECK(pickCommand(L"voices", n) == 1 && pickCommand(L"List Voices!", n) == 1 && pickCommand(L"models", n) == 3);
        CHECK(pickCommand(L"set voice Buttery", n) == 2 && n == L"buttery");
        CHECK(pickCommand(L"/claude model opus 5.5", n) == 4 && n == L"opus 5.5");
        CHECK(pickCommand(L"voice mode", n) == 0 && pickCommand(L"voice call", n) == 0 && pickCommand(L"call claude", n) == 0);
        CHECK(pickCommand(L"model", n) == 0 && pickCommand(L"set voice ", n) == 0);
        CHECK(callCommand(L"voice mode") == 1);                              // still a call command
        CHECK(std::wstring(kPickJs).find(L"function hubPickRead") != std::wstring::npos);
    }
    CHECK(std::wstring(kVoiceStartJs).find(L"no voice button") != std::wstring::npos);
    CHECK(std::wstring(kVoiceJs).find(L"function hubVoice") != std::wstring::npos);

    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all passed\n");
    return 0;
}
