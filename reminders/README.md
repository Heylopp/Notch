# Reminders for Windows (C++ / Win32 / GDI+)

A native, dependency-free replica of the macOS / iOS Reminders app.

## Build (Visual Studio 2022)
1. Open Visual Studio -> **File > Open > Folder...** -> select this folder (it has a CMakeLists.txt).
2. Pick the **x64-Release** configuration, then **Build > Build All**.
   Output: `out/build/x64-Release/Reminders.exe`

Or from a Developer PowerShell:
```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
build\Release\Reminders.exe
```
(Empty-project route also works: add `src/main.cpp` + `src/Model.h`, set Character Set to Unicode, C++17. Libraries are linked via #pragma.)

## Features
- Smart lists: Today, Scheduled, All, Flagged, Completed (with live counts); custom colored lists
- Add / rename / recolor / delete lists (right-click a list)
- Inline reminder editing: click a title; Enter commits and starts the next reminder
- Click the circle to complete; "Show/Hide" completed per list
- Info panel (click the (i) or the notes/date line): notes, due date, time, priority, flag, list
- Right-click menu: flag, priority, due presets, move to list, delete
- Search across all lists, Ctrl+F; Ctrl+N new reminder, Ctrl+Shift+N new list, Del deletes
- Due-time notifications via tray balloon; closing the window keeps it in the tray (tray menu > Quit)
- Light/dark mode follows Windows; auto-saves to `%APPDATA%\RemindersClone\data.txt`
- macOS look: frameless squircle window, traffic-light buttons (left), custom rounded context menus with submenus, animated hover, checkbox fill, completed-row collapse, list-switch fade, smooth scrolling and fading overlay scrollbar
- Set `kSquircleWindow = false` at the top of main.cpp to use Windows 11 rounded corners (keeps the system shadow)

## Not implemented
Subtasks, repeat, location/tags, drag-to-reorder, sharing/iCloud sync, dark-mode Info dialog.
