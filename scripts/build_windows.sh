#!/usr/bin/env bash
# Cross-compile the Windows x64 build from Linux with clang 20 and the MSVC CRT/SDK from xwin.
# The result is a folder with hod.exe and its DLLs: out/win-package.
#
# Needs: clang-20 lld-20 llvm-20 ninja cmake, cargo (for xwin), the ReXGlue SDK source with
# patches/*.patch applied (REXSDK_DIR), and a host rexglue on PATH for codegen.
# Run scripts/setup_assets.sh (and scripts/gen_dlc_modules.py) first.
#
# xwin downloads the MSVC CRT and Windows SDK. Running it means you accept Microsoft's license.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
REXSDK_DIR="${REXSDK_DIR:?set REXSDK_DIR to the patched ReXGlue SDK source}"
XWIN_DIR="${XWIN_DIR:-$HOME/xwin}"
rexglue_bin="$(command -v rexglue)" || { echo "host rexglue not on PATH" >&2; exit 1; }

if [[ ! -d "$XWIN_DIR/crt" ]]; then
  command -v xwin >/dev/null || cargo install xwin
  xwin --accept-license splat --output "$XWIN_DIR"
fi
"$root/scripts/xwin_case_links.sh" "$XWIN_DIR"

cmake -S "$root" -B "$root/out/win" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchain-win-amd64-xwin.cmake" -DXWIN_DIR="$XWIN_DIR" \
  -DREXSDK_DIR="$REXSDK_DIR" -DREXGLUE_CODEGEN_TOOL="$rexglue_bin"
ninja -C "$root/out/win" hod castle_splitscreen

pkg="$root/out/win-package"
rm -rf "$pkg" && mkdir -p "$pkg"
cp "$root/out/win/hod.exe" "$root/out/win/castle_splitscreen.exe" "$pkg/"
find "$root/out/win" "$REXSDK_DIR/out/win-amd64" -maxdepth 1 -name '*.dll' -exec cp {} "$pkg/" \; 2>/dev/null || true
# Local co-op on one screen (docs/SPLITSCREEN.md).
printf '%s\r\n' '@echo off' 'cd /d "%~dp0"' \
  'castle_splitscreen.exe --players=2 --title.game_root=assets --title.update_root=assets_update --app.user_root=user %*' \
  > "$pkg/start-splitscreen.bat"
echo "Windows build: $pkg"
