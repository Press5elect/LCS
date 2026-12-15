#!/usr/bin/env bash
# PS5_GTALCS - build the title (both versions of the game in one eboot) into dist/PPSA99253/.
#
#   ps5/tools/build.sh
#
# Configures ps5/ with the payload SDK's CMake toolchain (once), compiles what changed, and links
# with RADV and ps5gl and packages the title folder (tools/link-title.sh).
#
#   PS5_VULKAN_DIR   the PS5_Vulkan checkout (default ../PS5_Vulkan): the link recipe, the native
#                    tool and libc.prx
#   LCS_MESA         the folder ps5/tools/build-mesa.sh wrote (default .deps/mesa-ps5):
#                    libvulkan_radeon.a, libps5gl_all.a, include/ps5gl.h
#   LCS_VERSION      the version the boot log names (default: test-<commit>)
#   PS5_CLANG        the host clang the compiler wrappers drive (default: clang)
#
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

set -euo pipefail

ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
vulkan=$(cd -- "${PS5_VULKAN_DIR:-$root/../PS5_Vulkan}" && pwd)
mesa=$(cd -- "${LCS_MESA:-$root/.deps/mesa-ps5}" && pwd)
sdk=$(bash "$ps5/tools/setup-sdk.sh")
build="$root/build/ps5"
ninja=$(command -v ninja || echo "$HOME/.local/bin/ninja")
# The newest installed clang (its compiler-rt builtins are linked into the title)
newest_clang=$(ls -d /usr/lib/llvm-*/bin/clang 2>/dev/null | sort -V | tail -1 || true)  # (none: not an error)
export PS5_CLANG=${PS5_CLANG:-${newest_clang:-$(command -v clang || true)}}
version=${LCS_VERSION:-test-$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo local)}

# Dynarmic wants Boost's headers only: a folder holding boost/, without the host's other headers.
boost="$root/.deps/boost-include"
if [[ ! -e $boost/boost/version.hpp ]]; then
    mkdir -p "$boost"
    ln -sfn "${BOOST_INCLUDE:-/usr/include/boost}" "$boost/boost"
fi
bash "$root/tools/fetch-deps.sh" > /dev/null

if [[ ! -f $build/build.ninja ]]; then
    mkdir -p "$build"
    cmake -S "$ps5" -B "$build" -G Ninja -DCMAKE_MAKE_PROGRAM="$ninja" \
        -DCMAKE_TOOLCHAIN_FILE="$sdk/toolchain/prospero.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DPS5_VULKAN_DIR="$vulkan" -DLCS_MESA="$mesa" -DLCS_BOOST_INCLUDE="$boost" \
        -DLCS_VERSION="$version" > "$build.configure.log" 2>&1 \
        || { cat "$build.configure.log" >&2; exit 1; }
else
    cmake "$build" -DLCS_VERSION="$version" > /dev/null
fi
"$ninja" -C "$build" eboot
