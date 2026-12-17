#!/usr/bin/env bash
# PS5_GTALCS - fetches the libraries the loader is built from into vendor/, at pinned revisions.
#   tools/fetch-deps.sh          fetch what is missing, check out the pins
#   tools/fetch-deps.sh --check  compare the pins with upstream's newest revision
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
# name, URL, revision: each was upstream's newest when last checked (2026-12-17).
deps=(
  "dynarmic https://github.com/azahar-emu/dynarmic a46601580d5512d324104f985b5f0209dc980ddc"
  "miniz https://github.com/richgel999/miniz 347653fb1b4dec254f71cebe3b6ca40fdaeab458"
  "openal-soft https://github.com/kcat/openal-soft 10b2dcae3f8bf8f5c4f1d35632ba5e5544e9c138"
  # RTE (Runtime Texture Enhancement, RTE by Press5elect): the texture upscaling (texture_upscale)
  "rte https://github.com/Press5elect/RTE d3f971bac14743280e1bac1dc5bb33a3c1f3d49c"
  # glslang (Khronos): the game's GLSL ES shaders to SPIR-V for the Vulkan renderer (renderer=vulkan)
  "glslang https://github.com/KhronosGroup/glslang 77380f9ed994c8b8da96e36f503841440a8daf29"
  # Vulkan Memory Allocator (AMD GPUOpen): the Vulkan renderer's memory (renderer=vulkan)
  "vma https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator 0f1a757da579831283413295cc7f3b47eb521c77"
)
# name, release tarball, its SHA-256: libraries released as tarballs only (mpg123's trunk is in
# Subversion), the newest release when last checked (2026-12-04).
tarballs=(
  "mpg123 https://www.mpg123.de/download/mpg123-1.34.1.tar.bz2 e96ff1978a60511fa2e23c06bcd056d81f57e2a11de7d3dcbbaca71975fcb0ad"
)
check=false
[[ ${1:-} == --check ]] && check=true
stale=0
for d in "${deps[@]}"; do
    read -r name url rev <<<"$d"
    if $check; then
        head=$(git ls-remote "$url" HEAD | awk '$2 == "HEAD" {print $1}')  # not refs/remotes/*/HEAD
        if [[ $head == "$rev" ]]; then echo "  current $name ${rev:0:12}"
        else echo "  behind  $name pinned ${rev:0:12}, upstream ${head:0:12}"; stale=1; fi
        continue
    fi
    dir=$root/vendor/$name
    [[ -d $dir/.git ]] || git clone -q "$url" "$dir"
    git -C "$dir" cat-file -e "$rev^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin
    # A moved pin: the console's patches (applied to the old revision's working tree) come off
    # first, or the checkout refuses to overwrite them
    if [[ $(git -C "$dir" rev-parse HEAD) != "$rev" ]]; then
        patches=("$root"/ps5/patches/"$name"/*.patch)
        for ((k = ${#patches[@]} - 1; k >= 0; k--)); do  # last applied, first off
            patch=${patches[k]}
            [[ -f $patch ]] || continue
            if git -C "$dir" apply --reverse --check "$patch" 2>/dev/null; then
                git -C "$dir" apply --reverse "$patch"
                echo "  $name: took off ${patch##*/} (the pin moved)"
            fi
        done
    fi
    git -C "$dir" checkout -q "$rev"
    git -C "$dir" submodule update -q --init --recursive
    # The console's changes (ps5/patches/<name>/, each kept behind __PROSPERO__): applied once.
    for patch in "$root"/ps5/patches/"$name"/*.patch; do
        [[ -f $patch ]] || continue
        if git -C "$dir" apply --reverse --check "$patch" 2>/dev/null; then continue; fi
        git -C "$dir" apply "$patch"
        echo "  $name: applied ${patch##*/}"
    done
    echo "  $name at $(git -C "$dir" rev-parse --short=12 HEAD)"
done
for t in "${tarballs[@]}"; do
    read -r name url sum <<<"$t"
    file=${url##*/}
    if $check; then
        newest=$(curl -sSfL "${url%/*}/" | grep -o "$name-[0-9][0-9.]*\.tar\.bz2" | sort -uV | tail -1)
        if [[ $newest == "$file" ]]; then echo "  current $name ${file%.tar.bz2}"
        else echo "  behind  $name pinned ${file%.tar.bz2}, upstream ${newest%.tar.bz2}"; stale=1; fi
        continue
    fi
    dir=$root/vendor/$name
    if [[ ! -f $dir/.sha256 || $(<"$dir/.sha256") != "$sum" ]]; then
        tmp=$(mktemp -d)
        curl -sSfL -o "$tmp/$file" "$url"
        echo "$sum  $tmp/$file" | sha256sum -c --quiet - || { echo "$name: checksum mismatch" >&2; rm -rf "$tmp"; exit 1; }
        rm -rf "$dir"
        mkdir -p "$dir"
        tar -xjf "$tmp/$file" -C "$dir" --strip-components=1
        rm -rf "$tmp"
        printf '%s\n' "$sum" > "$dir/.sha256"
    fi
    echo "  $name ${file%.tar.bz2}"
done
exit $stale
