#!/usr/bin/env bash
# PS5_GTALCS - link the title and package its folder.
#
#   link-title.sh OUTPUT PS5_VULKAN_DIR SDK MESA OBJECT_OR_LIBRARY...
#
# Run by ps5/CMakeLists.txt as the eboot's link rule: CMake passes the compiled objects and every
# static library it resolved (Dynarmic and its externals, miniz, OpenAL Soft). The link is
# PS5_Vulkan's, as PS5_VulkanTemplate's link-title.sh does it: the RADV archive linked whole by
# PS5_Vulkan's recipe (tools/radv-link.sh), the CRT, the native tool (ELF -> fake SELF) and
# libc.prx. After RADV goes ps5gl (OpenGL ES on Zink, MESA/libps5gl_all.a), not whole: RADV's
# archive already carries Mesa's runtime (NIR, util), so ps5gl may only add the members RADV lacks.
# Before RADV, lld took ps5gl's copies first and RADV's whole archive then defined them twice. The title folder is dist/<TITLE_ID>/.
#
# MESA is the folder ps5/tools/build-mesa.sh writes: libvulkan_radeon.a, libps5gl_all.a, include/.
#
# Based on PS5_VulkanTemplate's ps5/tools/link-title.sh (Copyright (C) 2026 Mihawk, MIT).
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

set -euo pipefail
[[ -n ${LINK_TRACE:-} ]] && set -x

output=$1 vulkan=$2 sdk=$3 mesa=$4
shift 4
objects=() libraries=()
for arg in "$@"; do
    case $arg in
        *.o | *.obj) objects+=("$arg") ;;
        *.a) libraries+=("$arg") ;;
        # -ldl, -lpthread, -lm, -pthread and the like: the console's libc and the SDK's stubs
        # cover them (the --as-needed list below)
        *) ;;
    esac
done
ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
work=$(cd -- "$(dirname -- "$output")" && pwd)/link-${output##*/}
mkdir -p "$work"
archive=${RADV_ARCHIVE:-$mesa/libvulkan_radeon.a}
ps5gl=$mesa/libps5gl_all.a
export PS5_CLANG=${PS5_CLANG:-$(command -v clang || true)}
tool="$vulkan/build/host/ps5-native-tool"
native="$vulkan/tooling/native"
# The title's metadata (PPSA99253)
sys_dir="$ps5/sce_sys"
param="$sys_dir/param.json"

for file in "$archive" "$ps5gl" "$tool" "$param" "$sdk/bin/prospero-lld" "$vulkan/tools/radv-link.sh" \
        "$vulkan/runtime/libc.prx"; do
    [[ -e $file ]] || { echo "missing: $file" >&2; exit 2; }
done
mkdir -p "$work/link/obj" "$work/link/stubs"
cc() { PS5_PAYLOAD_SDK="$sdk" sh "$vulkan/tooling/prospero-clang18" "$@"; }

# The CRT
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$work/link/obj/app_crt.o"
# RADV calls AGC, which the SDK has no stubs for: these name its imports.
stub() {
    local library=$1 source=$2
    cc -std=c11 -O2 -fPIC -c "$vulkan/$source" -o "$work/link/obj/${library}_stub.o"
    "$sdk/bin/prospero-lld" --shared -soname "${library}.prx" \
        -o "$work/link/stubs/${library}.so" "$work/link/obj/${library}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c

# shellcheck source=/dev/null
source "$vulkan/tools/radv-link.sh"
radv_link_recipe "$vulkan" "$sdk" "$archive" || exit 2
platform_has_localeconv=false
grep -q " T ps5_localeconv$" <<<"$("$sdk/bin/llvm-nm" --defined-only "$sdk/target/lib/libps5platform.a" 2>/dev/null)" &&
    platform_has_localeconv=true
if $platform_has_localeconv && [[ " ${radv_link_flags[*]} " != *" --defsym=localeconv=ps5_localeconv "* ]]; then
    printf '{\n    local:\n        localeconv;\n};\n' > "$work/link/localeconv-local.map"
    radv_link_flags+=(--defsym=localeconv=ps5_localeconv --version-script "$work/link/localeconv-local.map")
fi
# libc names the console's modules don't export, beyond what the recipe binds: isatty to the
# platform layer (Zycore's terminal check, Mesa's GLSL lexer), pathconf to the title's stand-in
# (src/libc_gaps.c, for libc++'s std::filesystem), and Mesa's weak C++ thread_local hook for the
# C variable _mesa_glapi_tls_Context to an empty function (src/libc_gaps.c). Kept local, as the
# recipe keeps its names.
printf '{\n    local:\n        isatty;\n        pathconf;\n        _ZTH23_mesa_glapi_tls_Context;\n        __wrap_clock_gettime;\n};\n' \
    > "$work/link/libc-gaps-local.map"
# The title's clock_gettime(CLOCK_MONOTONIC) from the processor's counter (src/ps5_clock.c, from
# Crux2 by Press5elect): a system call of about 20 us becomes about 12 ns, for the game, the iOS
# HLE's clocks, glthread and the driver alike.
radv_link_flags+=(--wrap=clock_gettime)
radv_link_flags+=(--defsym=isatty=ps5_isatty --defsym=pathconf=lcs_pathconf
    --defsym=_ZTH23_mesa_glapi_tls_Context=lcs_tls_init_none
    --version-script "$work/link/libc-gaps-local.map")
"$sdk/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
    --version-script "$native/app-symbols.map" --exclude-libs=ALL --gc-sections \
    -e _start -o "$work/link/llvm-pie.elf" \
    "$work/link/obj/app_crt.o" "${objects[@]}" \
    "${libraries[@]}" \
    "$work/link/stubs/libSceAgc.so" "$work/link/stubs/libSceAgcDriver.so" \
    "${radv_link_inputs[@]}" "$ps5gl" \
    --as-needed "$sdk"/target/lib/*.so
if $platform_has_localeconv &&
        grep -q " U localeconv$" <<<"$("$sdk/bin/llvm-nm" "$work/link/llvm-pie.elf" 2>/dev/null)"; then
    echo "link-title.sh: localeconv is not bound to the platform layer's ps5_localeconv" >&2
    exit 1
fi
# An import that no module a title loads exports is null at run time: refuse it here.
null_imports=$(comm -23 \
    <("$sdk/bin/llvm-nm" -D --undefined-only "$work/link/llvm-pie.elf" |
        awk '$1 == "U" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$sdk"/target/lib/*.so "$work/link/stubs/libSceAgc.so" "$work/link/stubs/libSceAgcDriver.so"; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$sdk/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [[ -n $null_imports ]]; then
    echo "link-title.sh: imports that no module a title loads exports (null at run time): ${null_imports//$'\n'/ }" >&2
    echo "link-title.sh: bind them to the platform layer (PS5_Vulkan's tools/radv-link.sh)" >&2
    exit 1
fi
"$tool" link --in "$work/link/llvm-pie.elf" --out "$work/eboot.elf.new" \
    --stub-dir "$sdk/target/lib" --stub "$work/link/stubs/libSceAgc.so" \
    --stub "$work/link/stubs/libSceAgcDriver.so" --module-sdk 0x02000009 \
    --companion-sdk 0x08050001 --file-name eboot.elf

# The title folder
title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$param")
app="$root/dist/$title_id"
mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$work/eboot.elf.new" --out "$app/eboot.bin" --magic 0x1D3D154F
"$tool" self --inspect --file "$app/eboot.bin" > /dev/null
cp "$param" "$app/sce_sys/param.json"
for asset in icon0.png pic0.dds pic1.dds snd0.at9; do
    [[ -f $sys_dir/$asset ]] && cp "$sys_dir/$asset" "$app/sce_sys/$asset"
done
(cd "$vulkan/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$vulkan/runtime/libc.prx" "$app/sce_module/libc.prx"
mv "$work/eboot.elf.new" "$output"
printf '==> %s: %s (eboot.bin %s bytes)\n' "$title_id" "$app" "$(stat -c %s "$app/eboot.bin")"
# BUILD.txt: what this eboot.bin was built from
{
    echo "PS5_GTALCS $title_id, built $(date -u +%Y-%m-%dT%H:%MZ)"
    if head=$(git -C "$root" rev-parse HEAD 2>/dev/null) && changes=$(git -C "$root" status --porcelain --untracked-files=no 2>/dev/null); then
        echo "source: $head$([[ -n $changes ]] && echo " with uncommitted changes")"
    else
        echo "source: unknown (git could not read the checkout)"
    fi
    echo "payload SDK: $(cat "$sdk/.ps5-sdk-revision" 2>/dev/null || echo unknown)"
    echo "PS5_Vulkan: $(git -C "$vulkan" rev-parse HEAD)"
    sed -n 's/^\(revision\|patches\|sdk\): /mesa \1: /p' "$mesa/PROVENANCE.txt" 2>/dev/null
    for dep in dynarmic openal-soft miniz; do
        echo "$dep: $(git -C "$root/vendor/$dep" rev-parse HEAD 2>/dev/null)$([[ -d $ps5/patches/$dep ]] && echo " (+ ps5/patches/$dep)")"
    done
    [[ -f $root/vendor/mpg123/.sha256 ]] && echo "mpg123: release tarball, SHA-256 $(cut -d' ' -f1 "$root/vendor/mpg123/.sha256")"
    # (stage-notices.py --check refuses "linked": game-derived code, a private build)
    if [[ " ${libraries[*]} " == *"/liblcs_recomp.a "* || " ${libraries[*]} " == *" liblcs_recomp.a "* ]]; then
        echo "recompiled game code: linked (LCS_RECOMP_DIR; a private build, never publish it)"
    else
        echo "recompiled game code: none"
    fi
} > "$app/BUILD.txt"
# The notices beside eboot.bin: LEGAL.txt and licenses/, each part with its revision
python3 "$ps5/tools/stage-notices.py" "$app" "$vulkan" "$mesa"
