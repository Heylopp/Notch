# Notch

A Windows (Win32 / Direct2D / WinRT) notch overlay: a hover-to-expand notch at the top of the screen with
now-playing, a file tray, an assistant/terminal, iPhone screen mirroring ("Notch Video"), Mac-style window
chrome, and a bundled Reminders app. Windows 10 1703+ only.

## Build

Requires Visual Studio 2022 (MSVC) and CMake 3.20+.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Output: `build/Release/Notch.exe` (and `Reminders.exe` next to it). Under MinGW the build works but media
detection is stubbed out (see `Notch/MediaMonitorStub.cpp`).

`WebView2Loader.dll` is needed next to `Notch.exe` for Developer mode (see `THIRD_PARTY_NOTICES.md`).

## Optional setup

- **Phone trigger:** copy `Notch/PhoneToken.local.h.example` to `Notch/PhoneToken.local.h` and set your own token.
- **Debug logs:** define `NOTCH_DEBUG_LOGS` to enable them; they are off by default.

## Layout

- `Notch/` main app · `reminders/` Reminders app · `MissionControl/` Mission Control experiment
- `docs/` feature notes (assistant, capabilities, developer mode) · `tests/` and `Notch/test_*.cpp` tests

## License

GPL-3.0, see `LICENSE` and `THIRD_PARTY_NOTICES.md`.
<img width="513" height="119" alt="fdsfsdfsd" src="https://github.com/user-attachments/assets/8779e360-dd89-4df2-b7da-208769a0027f" />
