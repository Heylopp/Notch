// DemoCursor.h -- the smallest "second cursor" demo.
//
// Terminal command: "demo cursor". Opens a small local test window (text field, Apply, result label, Stop), draws a
// separate click-through "Claude" pointer over it, and drives ONLY that window through UI Automation (Value + Invoke).
// The real mouse pointer and the foreground window are never touched; there is no SendInput fallback.
#pragma once
#include <string>

namespace democursor {

bool isCommand(const std::wstring& text);   // exactly "demo cursor" (trimmed, any case)
std::wstring start();                       // opens the demo (own UI thread); returns the line to show the user
void stop();

// The visible "Claude" pointer for REAL actions (typing, keys, window ops). Own thread, click-through, never touches the real mouse.
// ghostGlide: shows the pointer and glides it to the middle of `target`'s client area; returns when it arrived (max waitMs).
// ghostRelease: hides it after lingerMs. Both are safe to call from any thread and when nothing is shown.
void ghostGlide(void* hwnd, unsigned waitMs = 900);
void ghostRelease(unsigned lingerMs = 700);                                // cancels queued work, hides the pointer, closes the demo window

}  // namespace democursor
