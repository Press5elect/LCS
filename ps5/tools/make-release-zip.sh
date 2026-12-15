#!/usr/bin/env bash
# PS5_GTALCS - the ZIP of the title folder, and its SHA256SUMS.
#
#   ps5/tools/make-release-zip.sh VERSION      -> dist/PS5_GTALCS-VERSION.zip, dist/SHA256SUMS
#
# The ZIP holds PPSA99253/ as dist/ has it (eboot.bin, sce_sys/, sce_module/, LEGAL.txt,
# licenses/, README.md, BUILD.txt). It refuses a folder that fails stage-notices.py --check (its
# notices; any file but the title's own, such as a game/ folder; recompiled game code in eboot.bin
# or in build/ps5's configuration), and any file of the game's by name (an APK, an OBB, an IPA, a save).
#
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

set -euo pipefail

version=${1:?usage: make-release-zip.sh VERSION}
ps5=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
root=$(dirname "$ps5")
title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$ps5/sce_sys/param.json")
dist="$root/dist"
app="$dist/$title_id"

# The notices, and only the title's own files (stage-notices.py's list: eboot.bin, sce_sys/, sce_module/,
# licenses/, LEGAL.txt, README.md, BUILD.txt; no game/ folder), and no recompiled game code
python3 "$ps5/tools/stage-notices.py" --check "$app"
# Nothing of the game's, again by name: its files, an app bundle (a folder) or an IPA
bad=$(find "$app" \( -iname '*.app' -o -iname 'game' -o -iname 'Payload' \) -o -type f \( -iname '*.apk' -o -iname '*.obb' \
    -o -iname '*.so' -o -iname '*.sav' -o -iname '*.b' -o -iname '*.img' -o -iname '*.txd' -o -iname '*.log' \
    -o -iname '*.ipa' \) | sed "s|^$dist/||")
[[ -z $bad ]] || { echo "make-release-zip.sh: not the title's: $bad" >&2; exit 1; }
cp "$root/README.md" "$app/README.md"

zip_name="PS5_GTALCS-$version.zip"
rm -f "$dist/$zip_name"
(cd "$dist" && find "$title_id" -type f | LC_ALL=C sort | zip -q -X -9 "$zip_name" -@)
(cd "$dist" && sha256sum "$zip_name" > SHA256SUMS)
echo "==> $dist/$zip_name ($(stat -c %s "$dist/$zip_name") bytes)"
cat "$dist/SHA256SUMS"
