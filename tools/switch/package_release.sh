#!/usr/bin/env bash
# Package a SwitchWakerHD release: the source of a git tag (or commit) as a zip, with INSTALL.md at its top,
# checked by tools/release/guard.py (no game code, game files, shader caches or keys). There is no NRO in
# it: every build carries the game's recompiled code, so players build their own (tools/switch/make_sd.py).
#   tools/switch/package_release.sh v0.2.0    -> build/release/SwitchWakerHD-v0.2.0.zip and .sha256
set -euo pipefail
cd "$(dirname "$0")/../.."
ref=${1:?usage: package_release.sh TAG_OR_COMMIT}
name=SwitchWakerHD-${ref}
out=build/release
mkdir -p "$out"
rm -f "$out/$name.zip"
# a zip's dates have no time zone: written in the earliest one (UTC-12), they are in the past wherever it is
# unpacked (local-time dates read in the Americas were hours in the future, and ninja re-ran CMake for ever)
TZ=Etc/GMT+12 git archive --format=zip --prefix="$name/" -o "$out/$name.zip" "$ref"
# `git archive` does not include submodules: add the vendored hd-minimap source (mods/ZeldaWWHDMods, pinned)
# at the commit "$ref" records, so a release builds it in without downloading it (tools/switch/guest_mods.py)
sub=mods/ZeldaWWHDMods
if git ls-tree "$ref" "$sub" | grep -q commit; then
    subrev=$(git ls-tree "$ref" "$sub" | awk '{print $3}')
    git submodule update --init "$sub" 2>/dev/null || true
    if ! git -C "$sub" rev-parse --verify -q "$subrev^{commit}" >/dev/null 2>&1; then
        git -C "$sub" fetch -q origin "$subrev" 2>/dev/null || git -C "$sub" fetch -q origin
    fi
    TZ=Etc/GMT+12 git -C "$sub" -c core.autocrlf=false archive --format=zip --prefix="$name/$sub/" \
        -o "$PWD/$out/$name-submodule.zip" "$subrev"
    python3 -I tools/switch/zip_merge.py "$out/$name.zip" "$out/$name-submodule.zip"
    rm -f "$out/$name-submodule.zip"
fi
python3 -I tools/release/guard.py "$out/$name.zip"
(cd "$out" && shasum -a 256 "$name.zip" > "$name.zip.sha256" && cat "$name.zip.sha256")
