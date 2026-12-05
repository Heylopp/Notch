cmake_minimum_required(VERSION 3.20)
project(Notch LANGUAGES C CXX RC)

# Merged from the rebuilt vcxproj-based file (newer: Notch/ subfolder layout, MissionControl,
# WindowChrome, Reminders) and the old flat NotchOverlay file (MSVC/MinGW split, headers,
# Handoff.cpp, powrprof, compiler flags).

if (NOT WIN32)
    message(FATAL_ERROR "Notch only targets Windows (Win32/DWM/COM/WinRT APIs).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Windows 10 1703+ for DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 (main.cpp).
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
                        WINVER=0x0A00 _WIN32_WINNT=0x0A00)

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
set(NOTCH_SOURCES
    main.cpp
    MissionControl/src/main.cpp
    Notch/AirPlayMirror.cpp        # iPhone screen mirroring ("Notch Video")
    Notch/AirPlayReceiver.cpp
    Notch/ClaudeBackend.cpp        # Developer mode: Claude behind the assistant via a hidden WebView2 (Notch/WebView2.h; WebView2Loader.dll is loaded at run time)
    Notch/BleScanner.cpp           # iPhone BLE advertisements -> RSSI (Handoff without a phone app)
    Notch/Apps.cpp                 # the Apps tile (launcher panel)
    Notch/DropTarget.cpp
    Notch/FairPlayBlobs.cpp
    Notch/MirrorAudio.cpp          # the sound that comes with the phone's picture (WASAPI)
    Notch/MirrorVideo.cpp          # H.264 -> BGRA (Media Foundation)
    Notch/MirrorWindow.cpp         # the phone's picture as a floating, resizable, dockable window
    Notch/NotificationMonitor.cpp
    Notch/Overlay.cpp
    Notch/PhoneTrigger.cpp
    Notch/Renderer.cpp
    Notch/RendererPull.cpp
    Notch/Suggest.cpp
    Notch/Spaces.cpp               # the Spaces tile (group windows into one)
    Notch/Terminal.cpp             # the Terminal tile (assistant chat window + purple dot)
    Notch/DemoCursor.cpp           # Terminal command "demo cursor": second-cursor demo (UIA Value + Invoke on its own test window)
    Notch/Tray.cpp
    Notch/TraySync.cpp             # share the tray folder with other PCs on the network
    Notch/WindowChrome.cpp         # "Mac-style windows": traffic lights + squircle corners (Settings > General)
    Notch/playfair/hand_garble.c   # FairPlay, from UxPlay (GPL-3.0)
    Notch/playfair/modified_md5.c
    Notch/playfair/omg_hax.c
    Notch/playfair/playfair.c
    Notch/playfair/sap_hash.c
)

# Headers: only for IDE listing, so glob instead of maintaining ~50 names by hand.
file(GLOB NOTCH_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Notch/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Notch/playfair/*.h")

# MediaMonitor needs C++/WinRT, which only ships with the MSVC toolchain.
# Other compilers (mingw/clang) get a stub that always reports "nothing playing".
if (MSVC)
    list(APPEND NOTCH_SOURCES Notch/MediaMonitor.cpp)
else()
    list(APPEND NOTCH_SOURCES Notch/MediaMonitorStub.cpp)
endif()

# ---------------------------------------------------------------------------
# Libraries
# ---------------------------------------------------------------------------
set(NOTCH_LIBS
    winmm user32 gdi32 ole32 oleaut32 shell32 shlwapi shcore runtimeobject
    d2d1 dwrite windowscodecs ws2_32 iphlpapi dwmapi powrprof winhttp crypt32 bcrypt uuid
    mfplat mf mfuuid d3d11 wmcodecdspuuid opengl32 gdiplus advapi32
    comctl32                       # Reminders (date picker, window subclassing)
)

# ---------------------------------------------------------------------------
# Notch
# ---------------------------------------------------------------------------
add_executable(Notch WIN32 ${NOTCH_SOURCES} ${NOTCH_HEADERS})
target_include_directories(Notch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Notch)
target_link_libraries(Notch PRIVATE ${NOTCH_LIBS})

# ---------------------------------------------------------------------------
# Reminders.exe: its own program (own taskbar/dock identity, name and icon).
# Built together with Notch and copied next to it.
# ---------------------------------------------------------------------------
add_executable(Reminders WIN32
    reminders/src/main.cpp
    reminders/src/standalone.cpp
    reminders/src/Model.h
    reminders/reminders_app.rc)
target_link_libraries(Reminders PRIVATE gdiplus comctl32 dwmapi shell32 advapi32 user32 gdi32 ole32 uuid)
set_property(TARGET Reminders PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_dependencies(Notch Reminders)
add_custom_command(TARGET Notch POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:Reminders> $<TARGET_FILE_DIR:Notch>)
