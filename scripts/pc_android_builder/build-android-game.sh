#!/usr/bin/env bash
# Castle Coop Android Pack Builder (Linux, Steam Deck): builds the Android game from your own
# game packages. Usage: ./build-android-game.sh [packages folder]
# The packages folder holds 58410A7A/000D0000/..., and optionally Cache/TU_... and the DLC
# (58410A7A/00000002/...). The result is ./CastleCoop: copy that folder to the top of the
# device's internal storage or SD card.
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
src="${1:-}"
if [[ -z "$src" ]]; then
  read -r -p "Folder with your game packages (the one holding 58410A7A and Cache): " src
fi
src="${src%/}"
src="${src/#\~/$HOME}"
if [[ ! -d "$src" ]]; then
  echo "Folder not found: $src"
  exit 1
fi
jobs="${JOBS:-$(nproc)}"
echo "Building the Android game pack with $jobs jobs. It takes a while (about 30 min on a Steam Deck)."
"$here/tools/hod_builder" --console --content "$src" --work "$here/work" \
  --out "$here/CastleCoop/pack" --export "$here/CastleCoop" --kit "$here/kit" \
  --rexglue "$here/tools/rexglue" --jobs "$jobs"
rc=$?
if [[ $rc -ne 0 ]]; then
  echo "The build failed. The logs are in $here/work/logs."
  exit $rc
fi
echo
echo "Done. Copy the folder"
echo "  $here/CastleCoop"
echo "to the top of your Android device's internal storage or SD card (replace the old one),"
echo "then open Castle Coop: it installs the game pack and Start game works."
echo "You can delete $here/work afterwards to free space."
