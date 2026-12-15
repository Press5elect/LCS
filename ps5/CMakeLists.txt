# PS5_GTALCS - the console title: the loader, the HLE and the console's platform code, built with
# the payload SDK's toolchain and linked with RADV and ps5gl (OpenGL ES on Zink) by
# tools/link-title.sh. ps5/tools/build.sh drives it.
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
cmake_minimum_required(VERSION 3.20)
project(PS5_GTALCS_title C CXX)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(VENDOR ${ROOT}/vendor)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# No C++20 modules anywhere (OpenAL Soft would ask for a dependency scanner the SDK lacks)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(PS5_VULKAN_DIR "${ROOT}/../PS5_Vulkan" CACHE PATH "the PS5_Vulkan checkout (link recipe, packaging tool, libc.prx)")
set(LCS_MESA "" CACHE PATH "the Mesa build folder ps5/tools/build-mesa.sh wrote (RADV and ps5gl)")
set(LCS_BOOST_INCLUDE "" CACHE PATH "a folder holding boost/ (headers only), for Dynarmic")
set(LCS_VERSION "test" CACHE STRING "the version the boot log names")

add_compile_options(-O2 -g1 -ffunction-sections -fdata-sections -fno-omit-frame-pointer)

# ---- Dynarmic, with the console's code cache (ps5/patches/dynarmic) -----------------------------------
set(Boost_INCLUDE_DIR ${LCS_BOOST_INCLUDE})
set(Boost_NO_SYSTEM_PATHS ON)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A32;A64" CACHE STRING "" FORCE)  # A64: the iOS build
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_ENABLE_CPU_FEATURE_DETECTION ON CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/dynarmic dynarmic EXCLUDE_FROM_ALL)
target_include_directories(dynarmic PRIVATE ${PS5_PAYLOAD_SDK}/target/include)

# ---- miniz (the APK reader) ------------------------------------------------------------------------
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/miniz miniz EXCLUDE_FROM_ALL)

# ---- OpenAL Soft: static, loopback only (the console's output pulls the mix) -----------------------
set(LIBTYPE STATIC CACHE STRING "" FORCE)
foreach(opt UTILS EXAMPLES INSTALL TESTS ENABLE_MODULES)
  set(ALSOFT_${opt} OFF CACHE BOOL "" FORCE)
endforeach()
set(ALSOFT_NO_CONFIG_UTIL ON CACHE BOOL "" FORCE)
foreach(be PIPEWIRE PULSEAUDIO ALSA OSS SOLARIS SNDIO JACK PORTAUDIO OBOE OPENSL SDL2 SDL3 WAVE)
  set(ALSOFT_BACKEND_${be} OFF CACHE BOOL "" FORCE)
endforeach()
set(ALSOFT_REQUIRE_SSE ON CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/openal-soft openal-soft EXCLUDE_FROM_ALL)

# ---- libmpg123: static, the library only (the iOS build's MP3 decoding, src/ios/mpg123_64.cpp) --------
set(BUILD_LIBOUT123 OFF CACHE BOOL "" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(NETWORK OFF CACHE BOOL "" FORCE)
set(NO_FEATURE_REPORT ON CACHE BOOL "" FORCE)
add_subdirectory(${VENDOR}/mpg123/ports/cmake mpg123 EXCLUDE_FROM_ALL)
target_include_directories(libmpg123 INTERFACE $<BUILD_INTERFACE:${VENDOR}/mpg123/src/include>)  # mpg123.h, fmt123.h

# ---- RTE: the texture upscaling (cmake/rte.cmake), with Mesa's Vulkan headers ----------------------
include(${ROOT}/cmake/rte.cmake)
lcs_add_rte("${LCS_MESA}/include")

# ---- the title -------------------------------------------------------------------------------------
add_executable(eboot
  ${ROOT}/src/core/log.cpp
  ${ROOT}/src/core/memory.cpp
  ${ROOT}/src/core/cpu.cpp
  ${ROOT}/src/core/elf.cpp
  ${ROOT}/src/hle/fs.cpp
  ${ROOT}/src/hle/apk.cpp
  ${ROOT}/src/hle/libc_string.cpp
  ${ROOT}/src/hle/libc_stdio.cpp
  ${ROOT}/src/hle/libc_misc.cpp
  ${ROOT}/src/hle/pthread.cpp
  ${ROOT}/src/hle/android.cpp
  ${ROOT}/src/hle/jni.cpp
  ${ROOT}/src/hle/etc1.cpp
  ${ROOT}/src/hle/gles.cpp
  ${ROOT}/src/hle/gl_msaa.cpp
  ${ROOT}/src/gfx/smaa.cpp
  ${ROOT}/src/gfx/options_draw.cpp
  ${ROOT}/src/core/options.cpp
  ${ROOT}/src/core/menu_rows.cpp
  ${ROOT}/src/hle/gl_fbstatus.cpp
  ${ROOT}/src/hle/openal.cpp
  ${ROOT}/src/game/app.cpp
  ${ROOT}/src/gfx/gfx_ps5gl.cpp
  ${ROOT}/src/gfx/rte_zink.cpp
  src/main_ps5.cpp
  src/audio_ps5.cpp
  src/platform.c
  src/ps5_clock.c
  src/thread_layout.c
  src/libc_gaps.c
)
target_include_directories(eboot PRIVATE ${ROOT}/src src ${LCS_MESA}/include ${PS5_PAYLOAD_SDK}/target/include)
target_compile_definitions(eboot PRIVATE AL_LIBTYPE_STATIC "LCS_VERSION=\"${LCS_VERSION}\"")
target_link_libraries(eboot PRIVATE dynarmic miniz OpenAL::OpenAL lcs_rte)
include(${ROOT}/cmake/vkr.cmake)
lcs_add_vkr(eboot "${LCS_MESA}/include")

# The link is the console's: tools/link-title.sh gets the objects and every static library CMake
# resolved, and links them with RADV and ps5gl into the signed eboot.bin of a title folder.
set(CMAKE_CXX_LINK_EXECUTABLE
    "bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/link-title.sh <TARGET> ${PS5_VULKAN_DIR} ${PS5_PAYLOAD_SDK} ${LCS_MESA} <OBJECTS> <LINK_LIBRARIES>")
set_target_properties(eboot PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/link-title.sh)

# ---- the iOS build: a second title (sce_sys-ios/, PPSA99253), the iOS app on Dynarmic's A64 frontend ----
add_executable(eboot_ios
  ${ROOT}/src/core/log.cpp
  ${ROOT}/src/core/memory.cpp
  ${ROOT}/src/core/cpu.cpp
  ${ROOT}/src/ios/cpu64.cpp
  ${ROOT}/src/ios/native_fns.cpp
  ${ROOT}/src/ios/macho.cpp
  ${ROOT}/src/ios/objc.cpp
  ${ROOT}/src/ios/foundation.cpp
  ${ROOT}/src/ios/uikit.cpp
  ${ROOT}/src/ios/libsystem.cpp
  ${ROOT}/src/ios/libcxx.cpp
  ${ROOT}/src/ios/iostream.cpp
  ${ROOT}/src/ios/gles64.cpp
  ${ROOT}/src/ios/pvrtc.cpp
  ${ROOT}/src/hle/gl_msaa.cpp
  ${ROOT}/src/gfx/smaa.cpp
  ${ROOT}/src/gfx/options_draw.cpp
  ${ROOT}/src/core/options.cpp
  ${ROOT}/src/core/menu_rows.cpp
  ${ROOT}/src/hle/gl_fbstatus.cpp
  ${ROOT}/src/ios/openal64.cpp
  ${ROOT}/src/ios/mpg123_64.cpp
  ${ROOT}/src/ios/gamecontroller.cpp
  ${ROOT}/src/hle/etc1.cpp
  ${ROOT}/src/ios/app_ios.cpp
  ${ROOT}/src/ios/ipa.cpp
  ${ROOT}/src/core/status_screen.cpp
  ${ROOT}/src/gfx/gfx_ps5gl.cpp
  ${ROOT}/src/gfx/rte_zink.cpp
  src/main_ios_ps5.cpp
  src/audio_ps5.cpp
  src/platform.c
  src/ps5_clock.c
  src/thread_layout.c
  src/libc_gaps.c
)
target_include_directories(eboot_ios PRIVATE ${ROOT}/src src ${LCS_MESA}/include ${PS5_PAYLOAD_SDK}/target/include)
target_compile_definitions(eboot_ios PRIVATE AL_LIBTYPE_STATIC "LCS_VERSION=\"${LCS_VERSION}\"")
target_link_libraries(eboot_ios PRIVATE dynarmic miniz OpenAL::OpenAL libmpg123 lcs_rte)
lcs_add_vkr(eboot_ios "${LCS_MESA}/include")
include(${ROOT}/cmake/recomp.cmake)
lcs_add_recomp(eboot_ios ${ROOT})
set_target_properties(eboot_ios PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/link-title.sh)

# One title link at a time: PS5_Vulkan's recipe writes its maps into its own build folder.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS title_link=1)
set_target_properties(eboot eboot_ios PROPERTIES JOB_POOL_LINK title_link)
