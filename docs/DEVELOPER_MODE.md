# Developer mode: Claude as the Notch assistant's backend

**Turn on:** Settings > General > *Developer mode*. A **Developer** page appears in the sidebar.

**Developer page**
- **Claude backend** - on/off. When on, Claude is the *fallback*: you just talk. Anything Notch understands locally (reminders, volume, apps...)
  still runs locally and instantly; anything it doesn't goes to Claude. No special command.
- **Claude account** - switching the backend on (or asking something Claude has to answer) while not signed in opens a claude.ai sign-in
  window straight away. Sign in; the window hides itself, and the question you asked is answered. *Unlink* signs out and deletes
  the browser profile (`%LOCALAPPDATA%\NotchOverlay\claude-profile`).
- **Remember conversation** - keep one claude.ai chat going, or start a fresh one per request. Typing `clear` in the Terminal also starts fresh.

Answers stream into the Terminal chat (typing dots, then the text grows). From the Alt+L bubble the answer is shown there, clipped to ~300 characters.

## Claude can do things (actions)
Claude's replies can carry tags like `[[do: volume 40]]` or `[[do: open spotify]]`. You never see the tags: Notch removes them, shows Claude's text, and runs each
command through the **same local assistant** as if you had typed it (so only what ASSISTANT.md lists; Claude never gets a shell). Under the answer you see one line per action.
* Risky ones (shut down, restart, sign out, force quit, empty recycle bin) are never pre-approved: Notch asks, you answer `yes` (within a minute).
* At most 5 actions per reply; a command Notch doesn't understand is reported as "Couldn't do: ...", not guessed.
* `[[do: demo cursor]]` starts the second-cursor demo.
* Claude learns the syntax from the first message of a conversation (`kPreamble` in `ClaudeProtocol.h`). A chat that was already running doesn't know it: type `clear` once (or switch off Remember conversation).
* Wiring: `claudeproto::extractActions()` (tested in `test_claude.cpp`) and `Overlay::runClaudeActions()` called from `Overlay::claudeTick()`.

## Build
`WebView2.h` is included in the Notch folder, so there is nothing to fetch. `ClaudeBackend.cpp` is just another source file.
Runtime: the WebView2 runtime (preinstalled on Windows 11 and current Windows 10) and `WebView2Loader.dll` next to the exe (the same dll Claude Hub uses).
If you link `WebView2LoaderStatic.lib` instead, add `CLAUDE_WEBVIEW2_STATIC` to the compile definitions and the dll is not needed.
Without the dll Notch still starts; the Developer page just says WebView2 isn't available and Claude is skipped.

## Files
- `ClaudeBackend.h/.cpp` - worker thread with a hidden host window and a WebView2 (own data folder, same flags as Claude Hub). Sign-in = the window shown on claude.ai/login; afterwards it is hidden and keeps running. The UI thread only calls thread-safe methods and polls events.
- `ClaudeProtocol.h` – platform-independent: page scripts (ported from Claude Hub), JSON/JS helpers, `ReplyTracker`. Tested by `test_claude.cpp`.
- Wiring: `Overlay.*` (routing, settings clicks), `Terminal.*` (async reply), `Pull.h`/`Renderer*.cpp` (Developer page), `NotchSettings.h` (keys).

## Caveats
- This drives claude.ai's web page; Anthropic offers no API for that, and automated use of the website may not be permitted by its terms.
  It breaks when the page changes: fix the selectors in `ClaudeProtocol.h` (`kMsgsJs`, the Stop-button selector in `kStateJs`/`kPollJs`).
  The supported route is the Claude API; the backend is isolated enough to swap for it.
- Cloudflare challenges or a signed-out session make a request fail with a message ("Link your account again").
- Not compiled or run on Windows by me: the Windows code (WebView2 host window and callbacks) needs a first build and test on your machine.
