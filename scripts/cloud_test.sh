#!/usr/bin/env bash
# Runs the Linux build headless (Xvfb + Mesa's software Vulkan) and drives pad 1 through the
# SDK's test pad (REX_TEST_PAD_FILE, part of patches/): the file holds the buttons held right now,
# so presses do not depend on window focus or key timing.
#
# Usage: scripts/cloud_test.sh <binary> <out-dir> [script]
# The script is a list of steps, one per line:
#   wait <seconds>            sleep
#   press <buttons> [ms]      hold buttons for ms (default 250), then release. Buttons are
#                             comma-separated: A B X Y START BACK LB RB LT RT UP DOWN LEFT RIGHT,
#                             or stick axes like LX=1 LY=-1
#   repeat <n> <buttons> [ms] press n times, with 600 ms between presses
#   shot <name>               save <out-dir>/<name>.png
# Without a script it waits for the title screen and takes a screenshot.
set -euo pipefail
bin="${1:?usage: $0 <binary> <out-dir> [script]}"
out="${2:?usage: $0 <binary> <out-dir> [script]}"
script="${3:-}"
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$out"
display=":${TEST_DISPLAY:-77}"

Xvfb "$display" -screen 0 1280x720x24 >/dev/null 2>&1 &
xvfb=$!
game=
cleanup() {
  # The game can hang on shutdown once the X server is gone, so make sure it does not linger.
  if [[ -n "$game" ]]; then
    kill "$game" 2>/dev/null || true
    for _ in 1 2 3 4 5; do kill -0 "$game" 2>/dev/null || break; sleep 1; done
    kill -9 "$game" 2>/dev/null || true
  fi
  kill "$xvfb" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 1' INT TERM
sleep 1
export DISPLAY="$display"
export VK_ICD_FILENAMES="${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}"
export SDL_VIDEO_DRIVER=x11
export REX_TEST_PAD_FILE="$out/pad.txt"
: > "$REX_TEST_PAD_FILE"

"$bin" --title.game_root="$root/assets" --title.update_root="$root/assets_update" \
  --app.user_root="$root/user" --hid.mnk_mode=true --kernel.headless=true ${TEST_ARGS:-} > "$out/game.log" 2>&1 &
game=$!

shot() {
  xwd -root -silent | convert xwd:- "$out/$1.png" 2>/dev/null || true
  echo "shot $1 ($(date +%T))"
}
press() {
  echo "${1//,/ }" > "$REX_TEST_PAD_FILE"
  sleep "$(awk "BEGIN{print ${2:-250}/1000}")"
  : > "$REX_TEST_PAD_FILE"
}

if [[ -z "$script" ]]; then
  sleep 150; shot title
else
  while read -r cmd a b c; do
    [[ -z "$cmd" || "$cmd" == \#* ]] && continue
    kill -0 "$game" 2>/dev/null || { echo "game exited"; break; }
    case "$cmd" in
      wait) sleep "$a" ;;
      press) press "$a" "${b:-250}" ;;
      repeat) for ((i = 0; i < a; i++)); do press "$b" "${c:-250}"; sleep 0.6; done ;;
      shot) shot "$a" ;;
    esac
  done < "$script"
fi
kill -0 "$game" 2>/dev/null && echo "game still running" || echo "game exited: see $out/game.log"
