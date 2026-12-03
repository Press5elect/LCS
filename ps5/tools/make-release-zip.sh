#!/usr/bin/env bash
# PS5_GTALCS - the ZIP of the title folder, and its SHA256SUMS.
#
#   ps5/tools/make-release-zip.sh VERSION      -> dist/PS5_GTALCS-VERSION.zip, dist/SHA256SUMS
#   ps5/tools/make-release-zip.sh VERSION ios  -> dist/PS5_GTALCS-iOS-VERSION.zip (PPSA99253), dist/SHA256SUMS
#
# The ZIP holds PPSA99252/ as dist/ has it (eboot.bin, sce_sys/, sce_module/, LEGAL.txt,
# licenses/, README.md). It refuses a folder whose notices
# fail stage-notices.py --check, and any file that is not the title's own (an APK, an OBB, a save).
#
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

set -euo pipefail

version=${1:?usage: make-release-zip.sh VERSION [ios]}
flavour=${2:-}
ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$ps5/sce_sys${flavour:+-$flavour}/param.json")
dist="$root/dist"
app="$dist/$title_id"

python3 "$ps5/tools/stage-notices.py" --check "$app"
# Nothing of the game's: the title folder holds only what the build put there
bad=$(find "$app" -type f \( -iname '*.apk' -o -iname '*.obb' -o -iname '*.so' -o -iname '*.sav' -o -iname '*.b' \
    -o -iname '*.img' -o -iname '*.txd' -o -iname '*.log' -o -iname '*.ipa' -o -iname '*.app' \) | sed "s|^$dist/||")
[[ -z $bad ]] || { echo "make-release-zip.sh: not the title's: $bad" >&2; exit 1; }
cp "$root/README.md" "$app/README.md"

zip_name="PS5_GTALCS-${flavour:+iOS-}$version.zip"
rm -f "$dist/$zip_name"
(cd "$dist" && find "$title_id" -type f | LC_ALL=C sort | zip -q -X -9 "$zip_name" -@)
(cd "$dist" && sha256sum "$zip_name" > SHA256SUMS)
echo "==> $dist/$zip_name ($(stat -c %s "$dist/$zip_name") bytes)"
cat "$dist/SHA256SUMS"
