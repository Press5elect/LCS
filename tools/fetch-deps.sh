#!/usr/bin/env bash
# PS5_GTALCS - fetches the libraries the loader is built from into vendor/, at pinned revisions.
#   tools/fetch-deps.sh          fetch what is missing, check out the pins
#   tools/fetch-deps.sh --check  compare the pins with upstream's newest revision
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
# name, URL, revision: each was upstream's newest when last checked (2026-12-03).
deps=(
  "dynarmic https://github.com/azahar-emu/dynarmic a46601580d5512d324104f985b5f0209dc980ddc"
  "miniz https://github.com/richgel999/miniz 347653fb1b4dec254f71cebe3b6ca40fdaeab458"
  "openal-soft https://github.com/kcat/openal-soft f556099c9183e1d7b762022f26dc0ce65e15184f"
)
check=false
[[ ${1:-} == --check ]] && check=true
stale=0
for d in "${deps[@]}"; do
    read -r name url rev <<<"$d"
    if $check; then
        head=$(git ls-remote "$url" HEAD | cut -f1)
        if [[ $head == "$rev" ]]; then echo "  current $name ${rev:0:12}"
        else echo "  behind  $name pinned ${rev:0:12}, upstream ${head:0:12}"; stale=1; fi
        continue
    fi
    dir=$root/vendor/$name
    [[ -d $dir/.git ]] || git clone -q "$url" "$dir"
    git -C "$dir" cat-file -e "$rev^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin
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
exit $stale
