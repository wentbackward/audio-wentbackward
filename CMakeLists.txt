# SPDX-License-Identifier: CC-BY-NC-4.0
# Copyright (c) 2026 wentbackward

cmake_minimum_required(VERSION 3.20)
project(audio_wentbackward CXX)

if(NOT WIN32)
  message(FATAL_ERROR "audio_wentbackward is Windows-only.")
endif()
if(NOT MSVC)
  message(WARNING "Only tested with MSVC (Visual Studio 2019/2022). Other toolchains may not build the DirectShow base classes.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Install to  C:\Program Files\audio_wentbackward\  by default (a stable path the
# COM registration can point at — see the install() rules at the bottom).
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX "$ENV{ProgramFiles}/audio_wentbackward" CACHE PATH "Install location" FORCE)
endif()

# ---------------------------------------------------------------------------
# DirectShow base classes (strmbase). Microsoft removed the prebuilt lib from
# the SDK long ago; you build it from the "classic samples" source. Run
#   powershell -ExecutionPolicy Bypass -File bootstrap.ps1
# to drop it into third_party/baseclasses, or point STRMBASE_DIR at your own copy.
# ---------------------------------------------------------------------------
set(STRMBASE_DIR "${CMAKE_SOURCE_DIR}/third_party/baseclasses"
    CACHE PATH "Path to the DirectShow base classes source directory")

if(NOT EXISTS "${STRMBASE_DIR}/streams.h")
  message(FATAL_ERROR
    "DirectShow base classes not found at:\n  ${STRMBASE_DIR}\n"
    "Run  powershell -ExecutionPolicy Bypass -File bootstrap.ps1  first, "
    "or configure with -DSTRMBASE_DIR=<path-to-baseclasses>.")
endif()

file(GLOB STRMBASE_SOURCES CONFIGURE_DEPENDS "${STRMBASE_DIR}/*.cpp")
add_library(strmbase STATIC ${STRMBASE_SOURCES})
target_include_directories(strmbase PUBLIC "${STRMBASE_DIR}")
target_compile_definitions(strmbase PUBLIC
    _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE
    WIN32 _WINDOWS _WIN32_WINNT=0x0601 WINVER=0x0601)
# The base classes predate /permissive- and trip a pile of warnings.
target_compile_options(strmbase
    PRIVATE /W0 /wd4996 /wd4189 /wd4456 /wd4312 /wd4267 /wd4244
    PUBLIC  /permissive)

# ---------------------------------------------------------------------------
# audio_wentbackward.dll - the loopback capture filter itself.
# ---------------------------------------------------------------------------
add_library(audio_wentbackward MODULE
    src/dll.cpp
    src/LoopbackFilter.cpp
    src/WasapiLoopback.cpp
    src/loopback.def)
target_link_libraries(audio_wentbackward PRIVATE
    strmbase
    strmiids        # DirectShow GUIDs (CLSID_FilterMapper2, MEDIATYPE_Audio, ...)
    winmm           # timeGetTime used by the base classes
    avrt            # AvSetMmThreadCharacteristics (MMCSS scheduling)
    ole32 oleaut32 uuid user32 gdi32 advapi32)
target_compile_definitions(audio_wentbackward PRIVATE
    _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601 WINVER=0x0601)
set_target_properties(audio_wentbackward PROPERTIES OUTPUT_NAME "audio_wentbackward")

# ---------------------------------------------------------------------------
# loopback_probe.exe - smoke test that loads the DLL directly (no regsvr32) and
# verifies the filter + WASAPI loopback open path. Build target: loopback_probe.
# ---------------------------------------------------------------------------
add_executable(loopback_probe tools/loopback_probe.cpp)
target_link_libraries(loopback_probe PRIVATE ole32 oleaut32 strmiids)
target_compile_definitions(loopback_probe PRIVATE _CRT_SECURE_NO_WARNINGS)

# ---------------------------------------------------------------------------
# Install + register.
#   cmake --build build --config Release
#   cmake --install build --config Release        (run from an ELEVATED prompt)
# That copies audio_wentbackward.dll to CMAKE_INSTALL_PREFIX and runs regsvr32
# against THAT path, so the registration survives rebuilds / moving the repo.
# Uninstall with uninstall.ps1 (or  regsvr32 /u "<prefix>\audio_wentbackward.dll").
# ---------------------------------------------------------------------------
# MODULE libraries are the "LIBRARY" artifact kind even on Windows (it's a .dll).
install(TARGETS audio_wentbackward LIBRARY DESTINATION "." RUNTIME DESTINATION ".")
install(FILES "$<TARGET_PDB_FILE:audio_wentbackward>" DESTINATION "." OPTIONAL)
# Drop the uninstaller next to the DLL so it travels with the install.
install(FILES "${CMAKE_SOURCE_DIR}/uninstall.ps1" DESTINATION ".")
install(CODE [[
  set(_dll "${CMAKE_INSTALL_PREFIX}/audio_wentbackward.dll")
  message(STATUS "Registering DirectShow filter: ${_dll}")
  execute_process(COMMAND regsvr32 /s "${_dll}" RESULT_VARIABLE _rc)
  if(NOT "${_rc}" STREQUAL "0")
    message(WARNING "regsvr32 failed (result: ${_rc}). Re-run from an elevated prompt:\n    regsvr32 \"${_dll}\"")
  else()
    message(STATUS "Registered. It should now appear as \"Audio Wentbackward\" in DirectShow audio devices.")
  endif()
]])

# Targets Windows 10/11, x64. Configure with `cmake -S . -B build -A x64` and
# use a 64-bit ffmpeg (DirectShow can't load this filter into a 32-bit process).
