# PS5_GTALCS - the game's own Android build, run natively on the PS5 through an ARM translator.
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#
# This file builds the PC test program (gtalcs-host): the same loader and HLE as the console
# title, with Mesa off screen for graphics. The console build is tools/build-ps5.sh.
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
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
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
  src/hle/openal.cpp
  src/game/app.cpp
)

add_executable(gtalcs-host
  ${LCS_HLE_SOURCES}
  src/host/main_host.cpp
  src/host/gfx_egl.cpp
  src/host/audio_host.cpp
)
target_link_libraries(gtalcs-host PRIVATE lcs_core miniz OpenAL::OpenAL EGL GLESv2 pthread)
target_compile_definitions(gtalcs-host PRIVATE AL_LIBTYPE_STATIC)

# Checks the ETC1 decoder against the GL driver's ETC2 decoder (needs an ES 3.0 driver).
add_executable(etc1-check tests/etc1_check.cpp src/hle/etc1.cpp)
target_include_directories(etc1-check PRIVATE src)
target_link_libraries(etc1-check PRIVATE EGL GLESv2)
