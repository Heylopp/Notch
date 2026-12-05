cmake_minimum_required(VERSION 3.16)
project(MissionControl LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
  message(FATAL_ERROR "Mission Control is a Windows-only application.")
endif()

add_executable(MissionControl WIN32
  src/main.cpp src/common.h src/wincap.h src/gfx.h)

target_compile_definitions(MissionControl PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)

if(MSVC)
  target_compile_options(MissionControl PRIVATE /utf-8 /W3 /permissive-)
else()
  target_compile_options(MissionControl PRIVATE -Wall -Wno-unknown-pragmas)
  target_link_options(MissionControl PRIVATE -static-libgcc -static-libstdc++)
endif()

target_link_libraries(MissionControl PRIVATE
  opengl32 gdi32 user32 shell32 ole32 oleaut32 uuid dwmapi gdiplus ws2_32 advapi32)

# Optional: ship trash_icon.png next to the exe (same lookup as the Python script)
if(EXISTS "${CMAKE_SOURCE_DIR}/trash_icon.png")
  add_custom_command(TARGET MissionControl POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/trash_icon.png" "$<TARGET_FILE_DIR:MissionControl>")
endif()
