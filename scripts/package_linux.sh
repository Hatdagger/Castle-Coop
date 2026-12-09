#!/usr/bin/env bash
# Build the publishable Linux / Steam Deck app: out/castle-coop-linux-x64-<version>.tar.xz.
# It holds no game code: the launcher (bin/castlecoop) runs hod_builder on the player's machine with
# the clang, lld and sysroot in kit/.
#
#   REXSDK_DIR=/path/to/rexglue-sdk LLVM_LINUX=/path/to/LLVM-21.1.8-Linux-X64 scripts/package_linux.sh
#
# REXSDK_DIR: the SDK source tree with all four patches in patches/ applied, built and installed
# with its linux-amd64 preset (out/linux-amd64/Release and out/install/linux-amd64).
# LLVM_LINUX: the official LLVM 21.1.8 Linux X64 release, unpacked.
# Build on Ubuntu 24.04 with clang-20 and lld-20: the sysroot in the kit comes from this machine.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
REXSDK_DIR="${REXSDK_DIR:?set REXSDK_DIR to the patched, built ReXGlue SDK source}"
LLVM_LINUX="${LLVM_LINUX:?set LLVM_LINUX to the unpacked LLVM 21.1.8 Linux release}"
version="$(sed -n 's/.*set(CASTLE_VERSION "\([^"]*\)".*/\1/p' "$root/CMakeLists.txt")"
install="$REXSDK_DIR/out/install/linux-amd64"
build="${BUILD_DIR:-$root/out/build/linux-app}"
export PATH="$install/bin:$PATH"

cmake -S "$root" -B "$build" -G "Ninja Multi-Config" -DCMAKE_C_COMPILER=clang-20 \
  -DCMAKE_CXX_COMPILER=clang++-20 -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld-20 \
  -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld-20 -DHOD_APP_ONLY=ON \
  -Drexglue_DIR="$install/lib/cmake/rexglue" -DSDL3_DIR="$install/lib/cmake/SDL3" \
  -DCASTLE_IMGUI_DIR="$REXSDK_DIR/thirdparty/imgui"
cmake --build "$build" --config Release --target hod hod_builder castlecoop castle_splitscreen

pkg="$root/out/linux-package/CastleCoop"
rm -rf "$root/out/linux-package" && mkdir -p "$pkg/bin" "$pkg/lib" "$pkg/share" "$pkg/licenses"
cp "$build/Release/hod" "$build/Release/hod_builder" "$build/Release/castlecoop" \
  "$build/Release/castle_splitscreen" "$pkg/bin/"
cp "$install/bin/rexglue" "$pkg/bin/"
cp -a "$build/Release/"*.so* "$pkg/lib/"
strip --strip-unneeded "$pkg/bin/"* "$pkg/lib/"*.so*
cp "$root/scripts/linux/castlecoop" "$root/scripts/linux/install-desktop-entry.sh" \
  "$root/scripts/linux/README.txt" "$pkg/"
cp "$REXSDK_DIR/thirdparty/imgui/misc/fonts/Roboto-Medium.ttf" "$pkg/share/"
cp "$REXSDK_DIR/LICENSE" "$pkg/licenses/rexglue-LICENSE.txt"
cp "$REXSDK_DIR/thirdparty/sdl3/LICENSE.txt" "$pkg/licenses/SDL3-LICENSE.txt"
cp "$REXSDK_DIR/thirdparty/imgui/LICENSE.txt" "$pkg/licenses/imgui-LICENSE.txt"

# The kit: the pack links against the libraries above, so their hash is its abi.
python3 "$root/scripts/make_builder_kit.py" --platform linux-x64 --sdk "$REXSDK_DIR" \
  --sdk-build "$install" --sdk-libs "$REXSDK_DIR/out/linux-amd64/Release" \
  --llvm "$LLVM_LINUX" --abi-libs "$pkg/lib" --out "$pkg/kit"

out="$root/out/castle-coop-linux-x64-$version.tar.xz"
tar -C "$root/out/linux-package" -cf - CastleCoop | xz -T0 -6 > "$out"
echo "$out"
