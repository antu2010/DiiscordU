#!/usr/bin/env bash
# Builds and publishes a release. The tag, the zip name and the version inside the app all come from the VERSION file,
# so the app's update check can never disagree with the release.   Usage: bash tools/release.sh "what changed"
set -euo pipefail
cd "$(dirname "$0")/.."
notes="${1:?usage: bash tools/release.sh \"what changed\"}"
ver=$(tr -d '\r' < VERSION | grep -v '^[[:space:]]*#' | grep -m1 . | tr -d '[:space:]')
tag="v$ver"
[ "$(git branch --show-current)" = main ] || { echo "not on main"; exit 1; }
if git ls-remote --exit-code --tags origin "refs/tags/$tag" >/dev/null 2>&1; then echo "$tag already exists: raise the number in VERSION"; exit 1; fi

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
grep -qF "DCU_VERSION \"$ver\"" build/gen/buildinfo.h || { echo "the build does not carry version $ver"; exit 1; }

sed -i -E "s/DiiscordU v[0-9]+\.[0-9]+\.[0-9]+(-[a-z0-9.]+)?\*\* is out/DiiscordU $tag** is out/; s/DiiscordU-[0-9]+\.[0-9]+\.[0-9]+(-[a-z0-9.]+)?\.zip/DiiscordU-$ver.zip/g" README.md
mkdir -p dist/wiiu/apps/DiiscordU
cp build/diiscordu.wuhb dist/wiiu/apps/DiiscordU/
# The voice plugin ships switched off (Settings > Voice in Games switches it on). AudioBridge is not shipped.
plugin=${VOICE_WPS:-$(find "${VOICE_DIR:-$HOME/dev/AudioBridge}" -type f -name diiscordu_voice.wps ! -ipath '*backup*' -printf '%T@\t%p\n' 2>/dev/null | sort -rn | head -n1 | cut -f2- || true)}
[ -n "$plugin" ] || { echo "diiscordu_voice.wps not found: build DiiscordU-Voice (or set VOICE_WPS)"; exit 1; }
echo "voice plugin: $plugin"
mkdir -p dist/wiiu/environments/aroma/plugins
cp "$plugin" dist/wiiu/environments/aroma/plugins/diiscordu_voice.wps.disabled
zip="DiiscordU-$ver.zip"
rm -f "$zip"
(cd dist && zip -qr "../$zip" wiiu)

git add -A
git diff --cached --quiet || git commit -m "DiiscordU $tag"
git push origin main
gh release create "$tag" "$zip" --target "$(git rev-parse HEAD)" --latest --title "DiiscordU $tag" --notes "$notes"
