# Notch assistant -- talk to your computer

Talk to it in the **Terminal window** (pull the notch down, pick Terminal, let go) or type into the Alt+L chat bubble. Notch understands plain requests, runs them locally, and answers in the bubble. Nothing leaves
the PC unless you ask it to search the web.

## What you can say (examples)

| Area | Examples |
|---|---|
| Reminders | `remind me to refresh claude in 2 hours` · `add a reminder to call mom tomorrow at 9` · `remind me at 12:45 to stretch` · `don't forget to buy milk` · `add eggs to my shopping list` · `show my reminders` |
| Timers / alarms | `timer for 10 minutes` · `set a 25 minute timer` · `alarm at 7:30` · `wake me up in 8 hours` · `how much time is left` · `cancel the timer` |
| Music / media | `pause` · `play` · `next song` · `previous` · `what's playing` · `play daft punk on spotify` · `play some lofi` |
| Sound / screen | `volume up` · `turn it down a bit` · `volume 40` · `mute` · `set brightness to 60` (laptop screens) |
| Apps / windows | `open spotify` · `switch to chrome` · `quit chrome` · `force quit notepad` (asks first) · `minimize` · `maximize` · `snap this window left` · `show desktop` |
| Files / folders | `find my latest pdf` · `pull up my resume` · `find the invoice from last week` · `find pdfs about taxes in documents` · `show me my latest screenshot` · `open downloads` |
| Web | `search for cheap flights to rome` · `search youtube for lofi` · `directions to the airport` · `translate good morning to spanish` · `weather in tel aviv` · `open github.com` · `email john@x.com about lunch saying are you free` |
| Math / convert | `what's 15% of 80` · `12 * 7` · `square root of 144` · `5 miles in km` · `70 f to c` · `how many ounces in a pound` |
| Info | `what time is it` · `what's the date` · `how many days until december 25` · `battery` · `disk space` · `uptime` |
| Computer | `lock` · `sleep` · `dark mode` · `take a screenshot` · `snipping tool` · `empty the recycle bin` / `shut down` / `restart` / `sign out` (all ask "yes?" first) |
| Settings | `open bluetooth settings` · `open wifi` · `turn off bluetooth` (opens the page; Windows doesn't allow flipping it silently) |
| Notes / clipboard | `take a note buy milk` · `show my notes` · `copy hello to clipboard` · `what's on my clipboard` |
| Fun | `flip a coin` · `roll a die` · `pick one of pizza, sushi, tacos` · `tell me a joke` |

It ignores filler ("hey notch, can you please ... for me"), tolerates small typos ("opn spotify", "tomorow"), and understands times like
`in 2 hours`, `in an hour and a half`, `at 12:45`, `at 5`, `tonight`, `tomorrow morning`, `next friday at 5pm`, `on dec 25`, `on the 5th`.
Unknown questions ("who won the 2022 world cup?") are handed to a web search, clearly labelled. Only real questions go to the web. A request it doesn't understand is never searched: it opens a clearly named app/window, or says what it didn't understand.

Risky things (shutdown, restart, sign out, empty recycle bin, force quit) reply with a question; answer `yes` (within a minute) to go ahead.
`cancel shutdown` aborts a pending shutdown/restart (they wait 30 seconds).

## The Terminal window and the purple dot

* Pull the notch down, choose **Terminal**, let go: a chat window grows out of the circle (`Terminal.h/.cpp`). Type, press Enter. Up/Down recalls
  earlier requests, the wheel scrolls, `clear` empties the transcript, Esc closes it.
* Drag it by the title bar to the **top edge of the screen** and let go (or press the tuck button next to the x): it shrinks into a small
  **purple dot** at the notch. The dot pulses slowly: the assistant is running. **Click the dot** and the chat opens again right under the notch.
  Right-click the dot for Open / Dismiss.
* The dot is its own tiny window beside the notch's slit (not drawn by the notch renderer), so it sits above the notch when the notch is expanded.

## Understanding by meaning, and memory

Exact phrases are only the first pass. If none matches, a **frame** layer (`h_frame` in `Assistant.h`) works out what the request is *about* (the song / the sound /
the screen / a window / "it") and what is *wanted* (more, less, next, pause, maximize...), so wording you never tried still works: `turn up the song`,
`switch the song`, `play another song`, `maximize it`, `maximize chrome`, `make the window full screen`.

Keystrokes: `press win + up`, `press ctrl c`, `alt tab`, `hit control shift escape`, `type hello world` (sent to the window you were last using, not to the assistant).

The last 10 exchanges are remembered (`assistant::memory()`), so `it`/`that` mean the app just talked about, and `again`, `a bit more`, `one more time`,
`another one`, `undo that`, `the opposite` act on the last thing it did. Risky actions (shutdown etc.) are never repeated.

## Apps and windows

* `open claude`, `open spotify`, `launch the claude desktop app`, `open claude on my desktop` start the **installed program** (the Start-menu "All apps" list,
  Store apps included, found by shell AppsFolder enumeration). The website is only used when you say website/online/a domain, or when the program is not installed
  (it then says so). If the program is already running, its window is brought forward instead of starting a second copy.
* `bring claude to the foreground`, `put discord in front`, `pull spotify up on my screen`, `raise notepad`, `focus chrome`, `switch to chrome` raise the window
  (restores it if minimized).

## How it works

```
text ──► Assistant.h  parse()  ──► Intent {kind, args, confidence} ──► AssistantActions.h run() ──► one narrow Windows operation
         (portable, tested)         e.g. reminder.add / volume.set          (Core Audio, SendInput, ShellExecute, ...)
                                    / file.find / uri.open ...        gated by Capability.h (risk + confirmation)
```

* `AssistantTime.h` -- phrases to dates/times (durations, clock times, weekdays, dates, parts of the day).
* `AssistantCalc.h` -- calculator and unit converter.
* `Assistant.h` -- the understanding: text cleanup, handlers in priority order, typo pass, optional planner hook.
* `AssistantActions.h` -- the Windows side, plus timers/alarms (saved in `%APPDATA%\Notch\assistant_alarms.txt`), registered as one
  `capability::Provider` (`assistant.command`). The model never produces a command line: it only picks an Intent kind and arguments.
* `test_assistant.cpp` -- 179 phrase checks, runs anywhere: `g++ -std=c++20 -I. test_assistant.cpp -o test_assistant && ./test_assistant`.

Reminders is a separate process (`Reminders.exe`), so the assistant sends a new reminder to its window with `WM_COPYDATA` (`assistant::remindersAddRemote()` in `AssistantActions.h`; parsed by `ParseAddReq` in `reminders/src/main.cpp`). If Reminders isn't running it is started hidden first. Its data is only touched from its own thread, and due ones notify as usual. (If Reminders runs elevated and Notch doesn't, Windows blocks the message.)

## Adding something it can do

1. Add a handler in `Assistant.h` (a regex or two plus `out = mk(L"my.kind"); out.a[L"x"] = ...`) and a phrase check in `test_assistant.cpp`.
2. Add `if (k == L"my.kind") { ... }` in `run()` in `AssistantActions.h`.
3. If it is hard to undo, add the kind to `isConsequential()` and give it a `confirm` argument.

## Adding a local language model (optional, not included)

Rules cover the common phrasing. For "anything else", `assistant::setPlanner(fn)` takes a function
`bool(const std::wstring& text, const LocalTime& now, Intent& out)`, called only when no rule matched. A small local model (a 1-3B model
through llama.cpp, with grammar-constrained JSON output) can fill `out.kind` / `out.a` using the kinds listed in `run()`. It goes through the
same confirmation gate as everything else, and a model that returns an unknown kind just gets "I can't do that yet".

## Limits worth knowing

* Windows won't let a program silently flip Wi-Fi/Bluetooth/Focus; the assistant opens the right Settings page instead.
* `play X` opens Spotify/YouTube search results; you press play (no streaming API is used).
* Brightness uses WMI and only works on laptop panels.
* File search covers Desktop, Documents, Downloads, Pictures, Music and Videos by file name (not contents), with a 2.5 second budget.
  Executable-type files are shown in Explorer rather than launched.
* Timers/alarms fire as a notch notification while the app is running (they are saved, so a restart keeps them).
* Weather, directions, translation, definitions and currency need the internet; the assistant opens your browser for those.
* Contacts, calendar events and messaging are not connected.
