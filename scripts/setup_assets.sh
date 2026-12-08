#!/usr/bin/env bash
# Unpack your own copy of Castlevania: Harmony of Despair (XBLA, title 58410A7A)
# into ./assets so the project can recompile it. Nothing from the game is
# stored in this repository.
#
# Usage: scripts/setup_assets.sh <content-dir>
#   <content-dir> is a folder laid out like an Xbox 360 content folder:
#     58410A7A/000D0000/<base game package>
#     58410A7A/00000002/<DLC packages>        (optional)
#     Cache/TU_*                               (optional, Title Update #1)
# Needs `rexglue` (the ReXGlue SDK CLI) on PATH.
set -euo pipefail

src="${1:?usage: $0 <content-dir>}"
root="$(cd "$(dirname "$0")/.." && pwd)"
assets="$root/assets"
dlc_out="$assets/dlc"
content="$root/user/0000000000000000/58410A7A/00000002"
update="$root/assets_update"

command -v rexglue >/dev/null || { echo "rexglue not on PATH" >&2; exit 1; }

base_pkg=$(find "$src" -path '*58410A7A/000D0000/*' -type f | head -n1)
[[ -n "$base_pkg" ]] || { echo "base game package not found under $src" >&2; exit 1; }

rm -rf "$assets" && mkdir -p "$assets"
echo "== base game: $base_pkg"
rexglue vfs dump "$base_pkg" "$assets"

# Title Update: unpack it to assets_update (mounted as update: at runtime, the
# game reads data from there) and also overlay it on the game root, because
# ReXGlue applies default.xexp and the *.dllp patches that sit next to the
# files they patch, at codegen and at runtime.
tu=$(find "$src" -path '*Cache/TU_*' -type f | head -n1 || true)
rm -rf "$update"
if [[ -n "$tu" ]]; then
  echo "== title update: $tu"
  rexglue vfs dump "$tu" "$update"
  cp -a "$update/." "$assets/"
else
  echo "!! no title update found; the build expects TU1 (default.xexp)" >&2
fi

# DLC: each package unpacks to assets/dlc/<id>/ so codegen can recompile its
# code DLLs (scripts/gen_dlc_modules.py adds them to the manifest). The
# packages themselves are copied to the user content folder, where the game
# finds and mounts them at runtime (run with --app.user_root=user).
rm -rf "$dlc_out" "$content"
mkdir -p "$content"
while IFS= read -r -d '' pkg; do
  name=$(basename "$pkg" | cut -c1-8)
  echo "== dlc: $name"
  rexglue vfs dump "$pkg" "$dlc_out/$name" >/dev/null 2>&1
  cp "$pkg" "$content/"
done < <(find "$src" -path '*58410A7A/00000002/*' -type f -print0)

echo "Done. Game root: $assets"
