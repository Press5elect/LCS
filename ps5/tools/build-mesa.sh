#!/usr/bin/env bash
# PS5_GTALCS - build RADV, Zink and ps5gl for the console from PS5_Mesa at its pin plus this
# title's Mesa changes (ps5/patches/mesa: Zink's display and headless surfaces, the linked Vulkan
# driver, and ps5gl, OpenGL ES on Zink with no window system).
#
#   ps5/tools/build-mesa.sh            -> .deps/mesa-ps5/
#
# Writes .deps/mesa-ps5/libvulkan_radeon.a (RADV, linked whole), libps5gl_all.a (ps5gl, Zink,
# the GL state tracker; linked after RADV), include/ (ps5gl.h, zink_public.h, KHR/, GLES2/, GLES3/) and
# PROVENANCE.txt. It builds the way PS5_Vulkan's tools/build-radv.sh builds RADV's release
# archive (its cross files, SDK and options, at this title's Mesa pin), with Zink and ps5gl added, and
# uses the host tools (mesa_clc, vtn_bindgen2) that script built: run
# `../PS5_Vulkan/tools/build-radv.sh release` once first.
#
#   PS5_VULKAN_DIR      the PS5_Vulkan checkout (default ../PS5_Vulkan)
#   PS5_MESA_FORK       the PS5_Mesa checkout (default ../PS5_Mesa)
#   PS5_MESA_REVISION   the revision the patches apply to (default: this title's pin, below)
#
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

set -euo pipefail

ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
vulkan=$(cd -- "${PS5_VULKAN_DIR:-$root/../PS5_Vulkan}" && pwd)
mesa_fork=$(cd -- "${PS5_MESA_FORK:-$root/../PS5_Mesa}" && pwd)
# PS5_Mesa's main at 2026-11-17, 22 commits past PS5_Vulkan's pin (1ba9874): RADV's PS5 memory
# fixes (a freed buffer keeps its memory until the GPU is done with it, large buffers over several
# direct-memory ranges, the pool's usage and availability) and two Zink fixes. Nothing in the
# compiler or the OpenCL kernels changed, so PS5_Vulkan's mesa_clc and vtn_bindgen2 still match.
mesa_revision=${PS5_MESA_REVISION:-75238ae4db3249803df3deeba47340f6de27962e}
sdk="$vulkan/.deps/native/ps5-payload-sdk"
source_tree="$root/.deps/work/mesa-src"
build="$root/.deps/work/mesa-build-ps5"
out="$root/.deps/mesa-ps5"
meson=${MESON:-$(command -v meson || echo "$HOME/.local/bin/meson")}
ninja=${NINJA:-$(command -v ninja || echo "$HOME/.local/bin/ninja")}

[[ -n $mesa_revision ]] || { echo "PS5_Vulkan's Mesa pin was not found; set PS5_MESA_REVISION" >&2; exit 2; }
[[ -x $meson && -x $ninja ]] || { echo "meson and ninja are needed" >&2; exit 2; }
[[ -f $sdk/.ps5-sdk-revision ]] || { echo "PS5_Vulkan's SDK is missing: run its tools/setup-native-dependencies.sh" >&2; exit 2; }
[[ -x $vulkan/.deps/work/radv-clc-bin/mesa_clc ]] ||
    { echo "mesa_clc is missing: run $vulkan/tools/build-radv.sh release first" >&2; exit 2; }
git -C "$mesa_fork" cat-file -e "$mesa_revision^{commit}" 2>/dev/null ||
    { echo "the Mesa fork at $mesa_fork does not have $mesa_revision" >&2; exit 2; }

# The source: the pinned revision, exported, with the patches applied. Rebuilt from scratch when
# the revision or a patch changes (the stamp is their hashes).
stamp=$( { echo "$mesa_revision"; cat "$ps5"/patches/mesa/*.patch; } | sha256sum | cut -d' ' -f1)
if [[ ! -f $source_tree/.stamp || $(<"$source_tree/.stamp") != "$stamp" ]]; then
    rm -rf "$source_tree"
    mkdir -p "$source_tree"
    git -C "$mesa_fork" archive "$mesa_revision" | tar -x -C "$source_tree"
    for patch in "$ps5"/patches/mesa/*.patch; do
        # patch, not git apply: the tree sits inside this repository, and git would apply the
        # paths against its root
        (cd "$source_tree" && patch -p1 --forward --quiet < "$patch") ||
            { echo "$(basename "$patch") does not apply to ${mesa_revision:0:12}" >&2; rm -rf "$source_tree"; exit 1; }
    done
    printf '%s\n' "$stamp" > "$source_tree/.stamp"
fi

export PATH="$vulkan/.deps/work/radv-clc-bin:$PATH"
constants="$root/.deps/work/mesa-cross-constants.ini"
printf "[constants]\nsdk = '%s'\n" "$sdk" > "$constants"
# PS5_Vulkan's release options, with OpenGL ES 2/3 and Zink, and ps5gl
options=(-Dbuildtype=debugoptimized -Db_ndebug=true
    -Dvulkan-drivers=amd -Dgallium-drivers=zink -Dgallium-ps5gl=true -Dplatforms= -Dradv-winsys=ps5
    -Dllvm=disabled -Damd-use-llvm=false -Dvideo-codecs=
    -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=true -Dgles1=disabled -Dgles2=enabled
    -Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled -Dzlib=enabled --force-fallback-for=zlib
    -Dexpat=disabled -Dxmlconfig=disabled -Dshader-cache=enabled -Dbuild-tests=false -Dvulkan-layers= -Dtools=
    -Dmesa-clc=system -Dradv-build-id="$mesa_revision")
if [[ ! -f $build/build.ninja || $(cat "$build/.lcs-options" 2>/dev/null) != "${options[*]} $stamp" ]]; then
    wipe=()
    [[ -f $build/build.ninja ]] && wipe=(--wipe)
    "$meson" setup "${wipe[@]}" "$build" "$source_tree" \
        --cross-file "$constants" --cross-file "$vulkan/tooling/radv/ps5-cross.ini" \
        "${options[@]}" > "$build.setup.log" 2>&1 || { tail -20 "$build.setup.log" >&2; exit 1; }
    printf '%s\n' "${options[*]} $stamp" > "$build/.lcs-options"
fi

# RADV's archive, and every archive ps5gl-test links (the test itself is a PC program)
archives=$("$ninja" -C "$build" -t commands src/gallium/targets/ps5gl/ps5gl-test | tail -1 |
    tr ' ' '\n' | grep -E '^[^/-].*\.a$' | sort -u)
# shellcheck disable=SC2086
"$ninja" -C "$build" src/amd/vulkan/libvulkan_radeon.a $archives > "$build.log" 2>&1 ||
    { grep -E "error|FAILED" "$build.log" | head -20 >&2; exit 1; }

rm -rf "$out"
mkdir -p "$out"
bash "$ps5/tools/ps5gl-archive.sh" "$build" "$out" "$sdk/bin/prospero-ar"
cp "$build/src/amd/vulkan/libvulkan_radeon.a" "$out/libvulkan_radeon.a"
cat > "$out/PROVENANCE.txt" <<PROV
RADV, Zink and ps5gl for the PlayStation 5, built by ps5/tools/build-mesa.sh
fork: PS5_Mesa
revision: $mesa_revision
patches: $(cd "$ps5/patches/mesa" && ls *.patch | tr '\n' ' ')
assertions: off
sdk: $(cat "$sdk/.ps5-sdk-revision")
libvulkan_radeon.a sha256: $(sha256sum "$out/libvulkan_radeon.a" | cut -d' ' -f1)
libps5gl_all.a sha256: $(sha256sum "$out/libps5gl_all.a" | cut -d' ' -f1)
PROV
echo "==> [mesa] RADV + Zink + ps5gl at ${mesa_revision:0:12} with $(ls "$ps5"/patches/mesa/*.patch | wc -l) patches into $out"
