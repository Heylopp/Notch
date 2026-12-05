// test_assistant.cpp -- off-Windows unit test for the assistant's language layer (Assistant.h and friends).
//   g++ -std=c++20 -I. test_assistant.cpp -o test_assistant && ./test_assistant
#include "Assistant.h"

#include <iostream>

using namespace assistant;

static int fails = 0, total = 0;
static const LocalTime NOW{ 2026, 10, 31, 17, 55, 0 };   // Saturday 17:55


// expect kind, and optionally "key=value" pairs
static void expect(const wchar_t* text, const wchar_t* kind, std::initializer_list<std::pair<const wchar_t*, const wchar_t*>> args = {}) {
    ++total;
    const Intent i = parse(text, NOW);
    bool ok = i.kind == kind;
    std::wstring why;
    if (!ok) why = L"kind=" + i.kind;
    for (const auto& kv : args) {
        if (i.get(kv.first) != kv.second) { ok = false; why += L" " + std::wstring(kv.first) + L"=[" + i.get(kv.first) + L"] wanted [" + kv.second + L"]"; }
    }
    if (!ok) {
        ++fails;
        std::wcout << L"FAIL: \"" << text << L"\" -> " << why << L"\n";
        for (auto& kv : i.a) std::wcout << L"        " << kv.first << L" = " << kv.second << L"\n";
    }
}
static void expectSay(const wchar_t* text, const wchar_t* contains) {
    ++total;
    const Intent i = parse(text, NOW);
    if (i.kind != L"say" || i.get(L"msg").find(contains) == std::wstring::npos) {
        ++fails;
        std::wcout << L"FAIL: \"" << text << L"\" -> " << i.kind << L" / " << i.get(L"msg") << L" (wanted say containing \"" << contains << L"\")\n";
    }
}

int main() {
    // ---- the examples from the request
    expect(L"add a reminder to refresh claude in 2 hours", L"reminder.add", { { L"text", L"Refresh claude" }, { L"hh", L"19" }, { L"mm", L"55" }, { L"hasTime", L"1" } });
    expect(L"add a reminder to refresh claude at 12:45", L"reminder.add", { { L"text", L"Refresh claude" }, { L"hh", L"12" }, { L"mm", L"45" }, { L"d", L"1" }, { L"m", L"11" } });
    expect(L"open spotify", L"open.any", { { L"name", L"spotify" } });
    expect(L"pause", L"media.pause");
    expect(L"play", L"media.play");
    expect(L"find my latest pdf", L"file.find", { { L"exts", L"pdf" }, { L"newest", L"1" } });
    expect(L"pull up my resume", L"file.find", { { L"q", L"resume" }, { L"mode", L"open" } });

    // ---- reminders
    expect(L"remind me to call mom tomorrow at 9", L"reminder.add", { { L"text", L"Call mom" }, { L"d", L"1" }, { L"hh", L"9" } });
    expect(L"remind me in 10 minutes to stretch", L"reminder.add", { { L"text", L"Stretch" }, { L"hh", L"18" }, { L"mm", L"5" } });
    expect(L"remind me about the meeting on friday at 3pm", L"reminder.add", { { L"text", L"The meeting" }, { L"hh", L"15" }, { L"d", L"6" } });
    expect(L"set a reminder for tonight to take out the trash", L"reminder.add", { { L"text", L"Take out the trash" }, { L"hh", L"20" } });
    expect(L"don't forget to buy milk", L"reminder.add", { { L"text", L"Buy milk" }, { L"hasDue", L"" } });
    expect(L"add milk to my shopping list", L"reminder.add", { { L"text", L"Milk" }, { L"list", L"Shopping" } });
    expect(L"remind me to buy 5 apples", L"reminder.add", { { L"text", L"Buy 5 apples" }, { L"hasDue", L"" } });
    expect(L"can you please remind me to drink water in half an hour", L"reminder.add", { { L"text", L"Drink water" }, { L"hh", L"18" }, { L"mm", L"25" } });
    expect(L"hey notch remind me at 8 to call dan", L"reminder.add", { { L"text", L"Call dan" }, { L"hh", L"20" } });
    expect(L"show my reminders", L"reminder.show");
    expect(L"open reminders", L"reminder.show");
    expect(L"remind me", L"say");

    // ---- timers / alarms
    expect(L"set a timer for 10 minutes", L"timer.set", { { L"secs", L"600" } });
    expect(L"timer 5 min", L"timer.set", { { L"secs", L"300" } });
    expect(L"set a 25 minute timer", L"timer.set", { { L"secs", L"1500" } });
    expect(L"start a timer for an hour and a half", L"timer.set", { { L"secs", L"5400" } });
    expect(L"timer for 90 seconds", L"timer.set", { { L"secs", L"90" } });
    expect(L"cancel the timer", L"timer.cancel");
    expect(L"how much time is left", L"timer.show");
    expect(L"set an alarm for 7:30", L"alarm.set", { { L"hh", L"" } });
    expect(L"wake me up at 6am", L"alarm.set");
    expect(L"alarm in 8 hours", L"alarm.set");
    expect(L"set an alarm for tomorrow at 6", L"alarm.set", { { L"when", L"tomorrow at 6:00 AM" } });
    expect(L"i want to hear some jazz", L"music.play", { { L"query", L"jazz" } });
    expect(L"set a timer", L"say");

    // ---- media
    expect(L"resume", L"media.play");
    expect(L"stop the music", L"media.pause");
    expect(L"next song", L"media.next");
    expect(L"skip", L"media.next");
    expect(L"previous track", L"media.prev");
    expect(L"go back", L"media.prev");
    expect(L"what's playing", L"media.nowplaying");
    expect(L"what song is this", L"media.nowplaying");
    expect(L"play daft punk on spotify", L"music.play", { { L"query", L"daft punk" }, { L"service", L"spotify" } });
    expect(L"play some lofi beats", L"music.play", { { L"query", L"lofi beats" } });
    expect(L"play music", L"media.play");

    // ---- volume / brightness
    expect(L"volume up", L"volume.up");
    expect(L"turn it down", L"volume.down");
    expect(L"louder", L"volume.up");
    expect(L"turn the volume down a bit", L"volume.down", { { L"amount", L"5" } });
    expect(L"set volume to 40", L"volume.set", { { L"level", L"40" } });
    expect(L"volume 25%", L"volume.set", { { L"level", L"25" } });
    expect(L"set the volume to max", L"volume.set", { { L"level", L"100" } });
    expect(L"mute", L"volume.mute");
    expect(L"unmute", L"volume.unmute");
    expect(L"turn up the music", L"volume.up");
    expect(L"increase the volume by 20", L"volume.up", { { L"amount", L"20" } });
    expect(L"set brightness to 60", L"brightness.set", { { L"level", L"60" } });
    expect(L"make the screen brighter", L"brightness.up");
    expect(L"dim the screen", L"brightness.down");

    // ---- system
    expect(L"lock", L"power.lock");
    expect(L"lock the computer", L"power.lock");
    expect(L"go to sleep", L"power.sleep");
    expect(L"shut down", L"power.shutdown");
    expect(L"restart the pc", L"power.restart");
    expect(L"cancel shutdown", L"power.cancel");
    expect(L"empty the recycle bin", L"recyclebin.empty");
    expect(L"take a screenshot", L"screenshot", { { L"mode", L"full" } });
    expect(L"snipping tool", L"screenshot", { { L"mode", L"region" } });
    expect(L"show desktop", L"desktop.show");
    expect(L"turn on dark mode", L"theme.dark");
    expect(L"light mode", L"theme.light");
    expect(L"minimize this window", L"window.minimize");
    expect(L"maximize", L"window.maximize");
    expect(L"snap this window to the left", L"window.snap", { { L"side", L"left" } });
    expect(L"close this window", L"window.close");
    expect(L"quit chrome", L"app.close", { { L"name", L"chrome" } });
    expect(L"force quit notepad", L"app.kill", { { L"name", L"notepad" } });
    expect(L"battery", L"info.battery");
    expect(L"how much battery do i have left", L"info.battery");
    expect(L"how much disk space is left", L"info.disk");
    expect(L"how long has my computer been on", L"info.uptime");
    expectSay(L"what time is it", L"5:55 PM");
    expectSay(L"what's the date", L"Saturday, October 31, 2026");
    expectSay(L"what day is december 25", L"Friday");
    expectSay(L"how many days until december 25", L"55 days");

    // ---- opening things
    expect(L"open downloads", L"uri.open", { { L"uri", L"shell:Downloads" } });
    expect(L"open my documents folder", L"uri.open", { { L"uri", L"shell:Personal" } });
    expect(L"open bluetooth settings", L"uri.open", { { L"uri", L"ms-settings:bluetooth" } });
    expect(L"open wifi", L"uri.open", { { L"uri", L"ms-settings:network-wifi" } });
    expect(L"turn off bluetooth", L"uri.open", { { L"uri", L"ms-settings:bluetooth" } });
    expect(L"open youtube", L"uri.open", { { L"uri", L"https://www.youtube.com" } });
    expect(L"open github.com", L"uri.open", { { L"uri", L"https://github.com" } });
    expect(L"go to claude.ai", L"uri.open", { { L"uri", L"https://claude.ai" } });
    expect(L"open discord", L"open.any", { { L"appFirst", L"1" } });
    expect(L"launch notepad", L"open.any", { { L"name", L"notepad" } });
    expect(L"switch to chrome", L"open.any", { { L"prefer", L"window" } });
    expect(L"open mission control", L"builtin.open");
    expect(L"opn spotify", L"open.any");
    expect(L"open main.py", L"open.any");

    // ---- files
    expect(L"find the invoice from last week", L"file.find", { { L"q", L"invoice" }, { L"since", L"7" } });
    expect(L"find pdfs about taxes in documents", L"file.find", { { L"q", L"taxes" }, { L"exts", L"pdf" }, { L"root", L"documents" } });
    expect(L"show me my latest screenshot", L"file.find", { { L"newest", L"1" }, { L"mode", L"open" } });
    expect(L"search my computer for budget", L"file.find", { { L"q", L"budget" } });
    expect(L"where is my resume", L"file.find");

    // ---- web
    expect(L"search for cheap flights to rome", L"uri.open", { { L"uri", L"https://www.google.com/search?q=cheap+flights+to+rome" } });
    expect(L"google best pizza near me", L"uri.open");
    expect(L"search youtube for lofi", L"uri.open", { { L"uri", L"https://www.youtube.com/results?search_query=lofi" } });
    expect(L"what's the weather in tel aviv", L"uri.open");
    expect(L"directions to ben gurion airport", L"uri.open", { { L"uri", L"https://www.google.com/maps/dir/?api=1&destination=ben+gurion+airport" } });
    expect(L"translate good morning to spanish", L"uri.open");
    expect(L"define serendipity", L"uri.open");
    expect(L"who won the world cup in 2022", L"uri.open");
    expect(L"email john@example.com about lunch saying are you free", L"uri.open");
    expect(L"100 usd to eur", L"uri.open");

    // ---- math / convert / fun
    expectSay(L"what's 12 * 7", L"84");
    expectSay(L"15% of 80", L"12");
    expectSay(L"what is 20 percent of 150", L"30");
    expectSay(L"two plus two", L"4");
    expectSay(L"square root of 144", L"12");
    expectSay(L"(3 + 4) * 5", L"35");
    expectSay(L"10 / 0", L"divide by zero");
    expectSay(L"5 miles in km", L"8.047");
    expectSay(L"convert 70 fahrenheit to celsius", L"21.111");
    expectSay(L"how many ounces in a pound", L"16");
    expectSay(L"100 c to f", L"212");
    expectSay(L"2 gb in mb", L"2048");
    expectSay(L"flip a coin", L".");
    expectSay(L"roll a die", L"rolled");
    expectSay(L"random number between 1 and 10", L"");
    expectSay(L"tell me a joke", L"");
    expectSay(L"hello", L"What can I do");
    expectSay(L"thanks", L"Anytime");
    expectSay(L"help", L"Try:");

    // ---- notes / clipboard
    expect(L"take a note buy milk", L"note.add", { { L"text", L"buy milk" } });
    expect(L"note: call the dentist", L"note.add");
    expect(L"remember that the wifi password is on the fridge", L"note.add");
    expect(L"copy hello world to clipboard", L"clipboard.copy", { { L"text", L"hello world" } });
    expect(L"clear my clipboard", L"clipboard.clear");
    expect(L"what's on my clipboard", L"clipboard.read");

    // ---- desktop apps vs web, bring-to-front phrasings
    expect(L"open claude", L"open.any", { { L"name", L"claude" }, { L"appFirst", L"1" } });
    expect(L"open claude on my desktop", L"open.any", { { L"name", L"claude" }, { L"appFirst", L"1" } });
    expect(L"launch the claude desktop app", L"open.any", { { L"name", L"claude" } });
    expect(L"open claude website", L"uri.open", { { L"uri", L"https://claude.ai" } });
    expect(L"open chatgpt", L"open.any", { { L"name", L"chatgpt" } });
    expect(L"bring claude to the foreground", L"open.any", { { L"name", L"claude" }, { L"prefer", L"window" } });
    expect(L"bring chrome to the front", L"open.any", { { L"name", L"chrome" }, { L"prefer", L"window" } });
    expect(L"put discord in front", L"open.any", { { L"name", L"discord" }, { L"prefer", L"window" } });
    expect(L"pull spotify up on my screen", L"open.any", { { L"name", L"spotify" }, { L"prefer", L"window" } });
    expect(L"raise notepad", L"open.any", { { L"name", L"notepad" }, { L"prefer", L"window" } });
    expect(L"focus claude", L"open.any", { { L"name", L"claude" }, { L"prefer", L"window" } });

    // ---- frames (meaning, not exact wording) and keystrokes
    memory().clear();
    expect(L"turn up the song", L"volume.up");
    expect(L"can you turn up the song", L"volume.up");
    expect(L"make the sound a lot quieter", L"volume.down", { { L"amount", L"25" } });
    expect(L"switch the song", L"media.next");
    expect(L"change the track", L"media.next");
    expect(L"play another song", L"media.next");
    expect(L"go back to the previous song", L"media.prev");
    expect(L"maximize it", L"window.maximize");
    expect(L"maximize chrome", L"window.maximize", { { L"name", L"chrome" } });
    expect(L"minimize the spotify window", L"window.minimize", { { L"name", L"spotify" } });
    expect(L"make the window full screen", L"window.maximize");
    expect(L"press win + up", L"keys.press", { { L"combo", L"win+up" } });
    expect(L"press ctrl c", L"keys.press", { { L"combo", L"ctrl+c" } });
    expect(L"hit control shift escape", L"keys.press", { { L"combo", L"ctrl+shift+esc" } });
    expect(L"alt tab", L"keys.press", { { L"combo", L"alt+tab" } });
    expect(L"press enter", L"keys.press", { { L"combo", L"enter" } });
    expect(L"type hello world", L"keys.type", { { L"text", L"hello world" } });
    expectSay(L"wait", L"here");
    {   // memory: it / again / a bit more / undo
        memory().clear();
        remember(L"turn it up", mk(L"volume.up"), L"Volume up.");
        expect(L"a bit more", L"volume.up", { { L"amount", L"5" } });
        expect(L"again", L"volume.up");
        expect(L"undo that", L"volume.down");
        expect(L"make it quieter", L"volume.down");
        memory().clear();
        Intent o = mk(L"open.any"); o.a[L"name"] = L"claude";
        remember(L"open claude", o, L"Opening Claude.");
        expect(L"maximize it", L"window.maximize", { { L"name", L"claude" } });
        expect(L"minimize that", L"window.minimize", { { L"name", L"claude" } });
        memory().clear();
        remember(L"next song", mk(L"media.next"), L"Next.");
        expect(L"another one", L"media.next");
        expect(L"do that again", L"media.next");
        memory().clear();
        expectSay(L"again", L"repeat");
    }


    // ---- generalisation: the failures from real use (compound commands, phrasal "up", filler words, chatter, keystrokes, memory)
    {
        auto seqKinds = [&](const wchar_t* text, std::initializer_list<const wchar_t*> kinds) {
            ++total;
            const Intent i = parse(text, NOW);
            bool ok = i.kind == L"seq" && i.steps.size() == kinds.size();
            size_t k = 0;
            if (ok) for (const wchar_t* w : kinds) { if (i.steps[k].kind != w) ok = false; ++k; }
            if (!ok) { ++fails; std::wcout << L"FAIL(seq): \"" << text << L"\" -> kind=" << i.kind << L" steps=" << i.steps.size() << L"\n"; }
        };
        memory().clear();
        seqKinds(L"open spotify and go to my liked songs", { L"open.any", L"app.goto" });
        seqKinds(L"pull up discord and size it up", { L"open.any", L"window.maximize" });
        seqKinds(L"open chrome and go to youtube", { L"open.any", L"uri.open" });
        seqKinds(L"open notepad and type hello", { L"open.any", L"keys.type" });
        seqKinds(L"open spotify and discord", { L"open.any", L"open.any" });
        seqKinds(L"open discord then maximize it", { L"open.any", L"window.maximize" });
        {   // "it" inside a sequence is the thing the earlier step opened
            const Intent i = parse(L"open discord and maximize it", NOW);
            ++total;
            if (i.kind != L"seq" || i.steps.size() != 2 || i.steps[1].get(L"name") != L"discord") { ++fails; std::wcout << L"FAIL(seq): maximize it should name discord\n"; }
            const Intent j = decodeIntent(encodeIntent(i));          // sequences survive the capability payload
            ++total;
            if (j.kind != L"seq" || j.steps.size() != 2 || j.steps[0].get(L"name") != L"discord" || j.steps[1].kind != L"window.maximize") { ++fails; std::wcout << L"FAIL: seq encode/decode\n"; }
        }
        // things that contain "and" but are ONE request
        expect(L"remind me to call mom and buy milk", L"reminder.add");
        expect(L"play tom and jerry", L"music.play");
        expect(L"search for salt and pepper", L"uri.open");
        expect(L"start a timer for an hour and a half", L"timer.set", { { L"secs", L"5400" } });
        // "up" is part of the verb, not "louder"
        expect(L"pull up my liked songs", L"app.goto", { { L"name", L"spotify" } });
        expect(L"go to my liked songs on spotify", L"app.goto");
        expect(L"size it up", L"window.maximize");
        expect(L"pull up discord", L"open.any", { { L"name", L"discord" } });
        expect(L"turn the volume up", L"volume.up");
        // filler words around a command are not part of the target
        expect(L"mf maximize discord", L"window.maximize", { { L"name", L"discord" } });
        expect(L"wow can you maximize discord", L"window.maximize", { { L"name", L"discord" } });
        expect(L"maximize discord bro", L"window.maximize", { { L"name", L"discord" } });
        expect(L"bit more mate", L"");                                    // no memory yet: nothing to be "more" of
        expect(L"snap discord to the right", L"window.snap", { { L"name", L"discord" }, { L"side", L"right" } });
        // keystrokes, said any way
        expect(L"just do win + up arrow key", L"keys.press", { { L"combo", L"win+up" } });
        expect(L"do win + up", L"keys.press", { { L"combo", L"win+up" } });
        expect(L"hit the up arrow key", L"keys.press", { { L"combo", L"up" } });
        expect(L"press ctrl shift esc", L"keys.press", { { L"combo", L"ctrl+shift+esc" } });
        expect(L"alt tab", L"keys.press", { { L"combo", L"alt+tab" } });
        expect(L"refresh the page", L"keys.press", { { L"combo", L"f5" } });
        expect(L"new tab", L"keys.press", { { L"combo", L"ctrl+t" } });
        expect(L"go back a page", L"keys.press", { { L"combo", L"alt+left" } });
        // chatter is answered, never searched
        expectSay(L"wait", L"here");
        expectSay(L"holy", L"?");
        expectSay(L"was that so hard", L"What's next");
        expectSay(L"lol", L"");
        expectSay(L"nice one", L"");
        expectSay(L"thanks mate", L"Anytime");
        expectSay(L"why", L"Which part");
        // knowledge questions are searched; misunderstood commands and remarks are not
        expect(L"what is love", L"uri.open");
        expect(L"how tall is mount everest", L"uri.open");
        expect(L"what's wrong with my wifi", L"uri.open");
        expect(L"why did you do that", L"say");
        expect(L"flibbertigibbet the wotsit", L"");
        // memory: "it", "again", "undo", "a bit more"
        memory().clear();
        remember(L"open discord", mk(L"open.any"), L"ok");
        { Intent o = mk(L"open.any"); o.a[L"name"] = L"discord"; memory().clear(); remember(L"open discord", o, L"Opening Discord."); }
        expect(L"maximize it", L"window.maximize", { { L"name", L"discord" } });
        expect(L"make it bigger", L"window.maximize", { { L"name", L"discord" } });
        expect(L"put it on the left", L"window.snap", { { L"name", L"discord" }, { L"side", L"left" } });
        memory().clear();
        { Intent o = mk(L"open.any"); o.a[L"name"] = L"up discord and size it"; remember(L"x", o, L"Couldn't find it", false); }   // a FAILED step must not teach "it"
        expect(L"maximize it", L"window.maximize", { { L"name", L"" } });
        memory().clear();
        remember(L"volume up", mk(L"volume.up"), L"Volume up.");
        expect(L"a bit more", L"volume.up");
        expect(L"undo", L"volume.down");
        memory().clear();
    }

    // ---- things that must NOT be misread
    expect(L"asdfgh qwerty", L"");
    expect(L"", L"");

    // ---- encode/decode round trip
    {
        ++total;
        Intent i = parse(L"remind me to call mom tomorrow at 9", NOW);
        Intent j = decodeIntent(encodeIntent(i));
        if (j.kind != i.kind || j.a != i.a) { ++fails; std::wcout << L"FAIL: encode/decode round trip\n"; }
    }
    // ---- url encoding
    {
        ++total;
        if (urlEncode(L"a b&c/d") != L"a+b%26c%2Fd") { ++fails; std::wcout << L"FAIL: urlEncode: " << urlEncode(L"a b&c/d") << L"\n"; }
    }
    std::wcout << (total - fails) << L"/" << total << L" passed\n";
    return fails ? 1 : 0;
}
