cmake_minimum_required(VERSION 3.20)
project(RemindersClone LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(Reminders WIN32 src/main.cpp src/Model.h)

target_compile_definitions(Reminders PRIVATE UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(Reminders PRIVATE gdiplus comctl32 dwmapi shell32 advapi32 user32 gdi32)

if (MSVC)
    target_compile_options(Reminders PRIVATE /W3 /utf-8)
    # static CRT so the exe runs without the VC++ redistributable
    set_property(TARGET Reminders PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
