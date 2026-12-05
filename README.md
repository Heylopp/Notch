<img width="788" height="186" alt="pasted-image-1795798638523" src="https://github.com/user-attachments/assets/1296560e-1946-40e0-9c2a-fb6bea47a045" />
<img width="387" height="102" alt="pasted-image-1795798621367" src="https://github.com/user-attachments/assets/fe6f35f2-44d8-4b3b-b8d5-f72069501ccd" />
<img width="342" height="102" alt="pasted-image-1795798606416" src="https://github.com/user-attachments/assets/c0342e48-fa58-45e5-a4a9-cd08f369d3ef" />
<img width="658" height="407" alt="pasted-image-1795798595493" src="https://github.com/user-attachments/assets/8a325a94-e3a0-4677-93e9-9fbe2b116625" />
<img width="846" height="259" alt="pasted-image-1795798588783" src="https://github.com/user-attachments/assets/c046a902-b19b-414a-9bd0-c13fbc6469c6" />
<img width="288" height="184" alt="pasted-image-1795798579875" src="https://github.com/user-attachments/assets/3c242413-bd0b-4252-b597-d3ef5be27869" />
<img width="245" height="93" alt="pasted-image-1795798570868" src="https://github.com/user-attachments/assets/d5d618aa-48e0-486d-99b0-8327685865f5" />
<img width="237" height="76" alt="pasted-image-1795798554701" src="https://github.com/user-attachments/assets/4954645c-ef73-4677-ac83-b7cca4107a6f" />
<img width="497" height="126" alt="image" src="https://github.com/user-attachments/assets/8d8eed47-bdc2-437b-988f-d3d0b59bf33f" />
<img width="513" height="119" alt="fdsfsdfsd" src="https://github.com/user-attachments/assets/7fddd667-cc9e-4000-a94a-037880f84668" />
<img width="119" height="67" alt="pasted-image-1795799230630" src="https://github.com/user-attachments/assets/2743534a-0bd2-4590-94b6-5ede015c2057" />
<img width="1248" height="813" alt="pasted-image-1795799220417" src="https://github.com/user-attachments/assets/f30dff51-279a-4b62-992f-56a8f9370b63" />
<img width="748" height="522" alt="pasted-image-1795799170482" src="https://github.com/user-attachments/assets/665f9e9c-b6e3-45de-bc15-4fe9a7b7065a" />
<img width="278" height="82" alt="pasted-image-1795799132800" src="https://github.com/user-attachments/assets/28f0411e-37c2-4bbb-94be-48cb58594bd7" />
<img width="2559" height="1439" alt="pasted-image-1795799123271" src="https://github.com/user-attachments/assets/73baf91c-edfa-4310-a73e-0b791ecc8601" />
<img width="2559" height="1439" alt="pasted-image-1795799106468" src="https://github.com/user-attachments/assets/a34556b1-519a-4bfa-860f-db881d713485" />
<img width="572" height="234" alt="pasted-image-1795798887375" src="https://github.com/user-attachments/assets/eb36983c-ae0a-4fd2-9397-76aa83c8490a" />
<img width="457" height="629" alt="pasted-image-1795798779639" src="https://github.com/user-attachments/assets/be1cabca-bfa7-4b63-9b75-a7f34de424d2" />
<img width="484" height="680" alt="pasted-image-1795798746255" src="https://github.com/user-attachments/assets/a5402f0f-336c-4dbd-bd66-601a9d99ec11" />
<img width="334" height="128" alt="pasted-image-1795798688423" src="https://github.com/user-attachments/assets/075d71d5-66af-42a1-87a2-a004b67ef2d8" />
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
