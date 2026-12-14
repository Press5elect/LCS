#!/usr/bin/env bash
# PS5_GTALCS - one archive of everything ps5gl needs, from a Mesa build that built ps5gl-test:
#   ps5gl-archive.sh <mesa build dir> <out dir> [ar]
# Writes <out>/libps5gl_all.a (every static library on ps5gl-test's link line but the test's own
# object), <out>/ps5gl.libs (the rest of that line: system libraries, one per line) and
# <out>/include/ps5gl.h, zink_public.h and Mesa's KHR/, GLES2/ and GLES3/ headers.
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
set -euo pipefail
build=$(cd "$1" && pwd)
out=$2
ar=${3:-ar}
mkdir -p "$out/include"
line=$(ninja -C "$build" -t commands src/gallium/targets/ps5gl/ps5gl-test | tail -1)
archives=() libs=()
for word in $line; do
    case $word in
        *.a) [[ $word = /* ]] && libs+=("$word") || archives+=("$build/$word") ;;
        -l*|/*.so|/*.so.*) libs+=("$word") ;;
    esac
done
{
    echo "create $out/libps5gl_all.a"
    for a in "${archives[@]}"; do echo "addlib $a"; done
    echo save
    echo end
} > "$out/ps5gl.mri"
rm -f "$out/libps5gl_all.a"
"$ar" -M < "$out/ps5gl.mri"
printf '%s\n' "${libs[@]}" | awk 'NF && !seen[$0]++' > "$out/ps5gl.libs"
src=$(sed -n "s/^Source dir: //p" "$build/meson-logs/meson-log.txt" | head -1)
cp "$src/src/gallium/frontends/ps5gl/ps5gl.h" "$out/include/"
cp "$src/src/gallium/drivers/zink/zink_public.h" "$out/include/"   # the texture hooks (RTE)
# Khronos' OpenGL ES headers, Mesa's copy (the API ps5gl gives)
for dir in KHR GLES2 GLES3 vulkan vk_video; do   # (vulkan, vk_video: RTE's Vulkan headers)
    rm -rf "${out:?}/include/$dir"
    cp -r "$src/include/$dir" "$out/include/"
done
echo "ps5gl: ${#archives[@]} archives -> $out/libps5gl_all.a; $(wc -l < "$out/ps5gl.libs") system libraries"
