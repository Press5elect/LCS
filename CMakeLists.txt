# PS5_GTALCS - the game's own Android build, run natively on the PS5 through an ARM translator.
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#
# This file builds the PC test program (gtalcs-host): the same loader and HLE as the console
# title, with Mesa off screen for graphics. The console build is ps5/tools/build.sh.
cmake_minimum_required(VERSION 3.20)
project(PS5_GTALCS LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(VENDOR ${CMAKE_CURRENT_SOURCE_DIR}/vendor)

# ---- Dynarmic (ARM -> x86-64), its bundled externals ------------------------------------------------
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A32;A64" CACHE STRING "" FORCE)  # A64: the iOS build
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/dynarmic dynarmic EXCLUDE_FROM_ALL)

# ---- miniz (the APK reader, PNG screenshots) ---------------------------------------------------------
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/miniz miniz EXCLUDE_FROM_ALL)

# ---- OpenAL Soft: static, loopback only (the platform's audio output pulls the mix) ----------------
set(LIBTYPE STATIC CACHE STRING "" FORCE)
foreach(opt UTILS EXAMPLES INSTALL TESTS ENABLE_MODULES)
  set(ALSOFT_${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(ALSOFT_NO_CONFIG_UTIL ON CACHE BOOL "" FORCE)  # modules: off until the console's clang supports them
foreach(be PIPEWIRE PULSEAUDIO ALSA OSS SOLARIS SNDIO JACK PORTAUDIO OBOE OPENSL SDL2 SDL3 WAVE)
  set(ALSOFT_BACKEND_${be} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory(${VENDOR}/openal-soft openal-soft EXCLUDE_FROM_ALL)

# ---- libmpg123: static, the library only (the iOS build's MP3 decoding, src/ios/mpg123_64.cpp) --------
set(BUILD_LIBOUT123 OFF CACHE BOOL "" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(NETWORK OFF CACHE BOOL "" FORCE)
set(NO_FEATURE_REPORT ON CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/mpg123/ports/cmake mpg123 EXCLUDE_FROM_ALL)
target_include_directories(libmpg123 INTERFACE $<BUILD_INTERFACE:${VENDOR}/mpg123/src/include>)  # mpg123.h, fmt123.h

# ---- the loader and the HLE ---------------------------------------------------------------------------
add_library(lcs_core STATIC
  src/core/log.cpp
  src/core/memory.cpp
  src/core/cpu.cpp
  src/core/elf.cpp
)
target_include_directories(lcs_core PUBLIC src)
target_link_libraries(lcs_core PUBLIC dynarmic)

# HLE files register their functions from static constructors, so they are compiled straight into
# the program (a static library would let the linker drop them).
set(LCS_HLE_SOURCES
  src/hle/fs.cpp
  src/hle/apk.cpp
  src/hle/libc_string.cpp
  src/hle/libc_stdio.cpp
  src/hle/libc_misc.cpp
  src/hle/pthread.cpp
  src/hle/android.cpp
  src/hle/jni.cpp
  src/hle/etc1.cpp
  src/hle/gles.cpp
  src/hle/gl_msaa.cpp
  src/gfx/smaa.cpp
  src/gfx/options_draw.cpp
  src/core/options.cpp
  src/core/menu_rows.cpp
  src/core/controls.cpp
  src/core/timing_fixes.cpp
  src/hle/gl_fbstatus.cpp
  src/hle/openal.cpp
  src/game/app.cpp
)

# LCS_GFX: egl (the system's Mesa through EGL, off screen) or ps5gl (OpenGL ES on Zink on Vulkan,
# the console's graphics path: LCS_PS5GL is the folder ps5/tools/ps5gl-archive.sh wrote).
set(LCS_GFX egl CACHE STRING "egl or ps5gl")
set(LCS_PS5GL "" CACHE PATH "ps5gl archive folder (LCS_GFX=ps5gl)")

add_executable(gtalcs-host
  ${LCS_HLE_SOURCES}
  src/host/main_host.cpp
  src/host/audio_host.cpp
)
target_link_libraries(gtalcs-host PRIVATE lcs_core miniz OpenAL::OpenAL pthread)
target_compile_definitions(gtalcs-host PRIVATE AL_LIBTYPE_STATIC)
if(LCS_GFX STREQUAL "ps5gl")
  if(NOT EXISTS "${LCS_PS5GL}/libps5gl_all.a")
    message(FATAL_ERROR "LCS_GFX=ps5gl needs LCS_PS5GL (the folder ps5gl-archive.sh wrote)")
  endif()
  file(STRINGS "${LCS_PS5GL}/ps5gl.libs" ps5gl_libs)
  include(cmake/rte.cmake)
  lcs_add_rte("${LCS_PS5GL}/include")
  target_sources(gtalcs-host PRIVATE src/gfx/gfx_ps5gl.cpp src/gfx/rte_zink.cpp)
  target_link_libraries(gtalcs-host PRIVATE lcs_rte)
  include(cmake/vkr.cmake)
  lcs_add_vkr(gtalcs-host "${LCS_PS5GL}/include")
  target_include_directories(gtalcs-host PRIVATE "${LCS_PS5GL}/include")
  target_link_libraries(gtalcs-host PRIVATE
    -Wl,--start-group "${LCS_PS5GL}/libps5gl_all.a" ${ps5gl_libs} -Wl,--end-group dl)
else()
  target_sources(gtalcs-host PRIVATE src/host/gfx_egl.cpp)
  target_link_libraries(gtalcs-host PRIVATE EGL GLESv2)
endif()

# ---- the iOS build: the game's arm64 iOS executable on Dynarmic's A64 frontend ----------------------
# HLE files register from static constructors: compiled straight into each program.
set(LCS_IOS_SOURCES
  src/ios/cpu64.cpp
  src/ios/native_fns.cpp
  src/ios/macho.cpp
  src/ios/objc.cpp
  src/ios/foundation.cpp
  src/ios/uikit.cpp
  src/ios/libsystem.cpp
  src/ios/libcxx.cpp
  src/ios/iostream.cpp
  src/ios/gles64.cpp
  src/ios/pvrtc.cpp
  src/hle/gl_msaa.cpp
  src/gfx/smaa.cpp
  src/gfx/options_draw.cpp
  src/core/options.cpp
  src/core/menu_rows.cpp
  src/core/controls.cpp
  src/core/timing_fixes.cpp
  src/hle/gl_fbstatus.cpp
  src/ios/openal64.cpp
  src/ios/mpg123_64.cpp
  src/ios/gamecontroller.cpp
  src/hle/etc1.cpp
  src/ios/app_ios.cpp
  src/ios/ipa.cpp
  src/core/status_screen.cpp
)
add_executable(gtalcs-ios-host ${LCS_IOS_SOURCES} src/ios/host/main_ios_host.cpp src/host/audio_host.cpp)
target_include_directories(gtalcs-ios-host PRIVATE src)
include(cmake/recomp.cmake)
lcs_add_recomp(gtalcs-ios-host ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gtalcs-ios-host PRIVATE lcs_core miniz OpenAL::OpenAL libmpg123 pthread)
target_compile_definitions(gtalcs-ios-host PRIVATE AL_LIBTYPE_STATIC)
if(LCS_GFX STREQUAL "ps5gl")
  target_sources(gtalcs-ios-host PRIVATE src/gfx/gfx_ps5gl.cpp src/gfx/rte_zink.cpp)
  target_link_libraries(gtalcs-ios-host PRIVATE lcs_rte)
  lcs_add_vkr(gtalcs-ios-host "${LCS_PS5GL}/include")
  target_include_directories(gtalcs-ios-host PRIVATE "${LCS_PS5GL}/include")
  target_link_libraries(gtalcs-ios-host PRIVATE
    -Wl,--start-group "${LCS_PS5GL}/libps5gl_all.a" ${ps5gl_libs} -Wl,--end-group dl)
else()
  target_sources(gtalcs-ios-host PRIVATE src/host/gfx_egl.cpp)
  target_link_libraries(gtalcs-ios-host PRIVATE EGL GLESv2)
endif()

# Checks the ETC1 decoder against the GL driver's ETC2 decoder (needs an ES 3.0 driver).
add_executable(etc1-check tests/etc1_check.cpp src/hle/etc1.cpp)
target_include_directories(etc1-check PRIVATE src)
target_link_libraries(etc1-check PRIVATE EGL GLESv2)
