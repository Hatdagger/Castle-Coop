#!/usr/bin/env bash
# Build the publishable Android app (out/castle-coop-app-arm64.apk). It holds no game code: the
# launcher's "Build game" runs hod_builder on the device, which unpacks the player's packages,
# recompiles them and compiles the game pack with the clang and lld that ship in the APK.
#
# Needs what scripts/build_android.sh needs, plus LLVM_ANDROID: an LLVM build folder with clang and
# lld built for aarch64-linux-android (see docs/NOTES.md, lld patched to answer to liblld.so).
# Run it from a clean checkout: no assets or generated code are needed or used.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
REXSDK_DIR="${REXSDK_DIR:?set REXSDK_DIR to the patched ReXGlue SDK source}"
ANDROID_NDK="${ANDROID_NDK:?set ANDROID_NDK to the NDK r29 folder}"
LLVM_ANDROID="${LLVM_ANDROID:?set LLVM_ANDROID to the clang/lld build for Android}"
: "${ANDROID_HOME:?set ANDROID_HOME to the Android SDK}"
rexglue_bin="$(command -v rexglue)" || { echo "host rexglue not on PATH" >&2; exit 1; }
build="${BUILD_DIR:-$root/out/android-app}"
prebuilt="$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64"

cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared \
  -DREXSDK_DIR="$REXSDK_DIR" -DREXGLUE_CODEGEN_TOOL="$rexglue_bin" -DHOD_APP_ONLY=ON
ninja -C "$build" hod rexglue hod_builder

libs="$root/out/android-app-libs/arm64-v8a"
rm -rf "$root/out/android-app-libs" && mkdir -p "$libs"
cp "$build/libmain.so" "$libs/"
find "$REXSDK_DIR/out/linux-arm64" -maxdepth 1 -name '*.so' -exec cp {} "$libs/" \;
cp "$prebuilt/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$libs/"
# Programs go in as lib*.so: the native library folder is the only place an app may run them from.
cp "$REXSDK_DIR/out/linux-arm64/rexglue" "$libs/librexglue.so"
cp "$build/hod_builder" "$libs/libhod_builder.so"
cp "$LLVM_ANDROID/bin/clang-21" "$libs/libclang.so"
cp "$LLVM_ANDROID/bin/lld" "$libs/liblld.so"
"$prebuilt/bin/llvm-strip" --strip-unneeded "$libs"/*.so

# The builder kit: SDK headers and static libraries, NDK sysroot pieces, our hook sources.
assets="$root/out/android-app-assets"
rm -rf "$assets" "$build/kit" && mkdir -p "$assets"
python3 "$root/scripts/make_builder_kit.py" --platform android-arm64 --sdk "$REXSDK_DIR" \
  --sdk-build "$build/rexglue-sdk" --sdk-libs "$REXSDK_DIR/out/linux-arm64" \
  --ndk "$ANDROID_NDK" --clang-resource "$(echo "$LLVM_ANDROID"/lib/clang/*)" --abi-libs "$libs" \
  --out "$build/kit"
# The app checks a pack's abi against this before it loads or imports it (GameBuilder.packFits).
sed -n 's/^abi=//p' "$build/kit/kit.txt" > "$assets/abi.txt"
(cd "$build/kit" && zip -qr -9 "$assets/kit.zip" .)

(cd "$root/android" && REXSDK_DIR="$REXSDK_DIR" HOD_ANDROID_LIBS="$root/out/android-app-libs" \
  HOD_ANDROID_ASSETS="$assets" gradle --no-daemon assembleRelease)
cp "$root/android/app/build/outputs/apk/release/app-release.apk" "$root/out/castle-coop-app-arm64.apk"
# The PC builder (scripts/make_pc_android_builder.py) is made from this APK and checks the same.
ROOT="$root" python3 - "$root/out/castle-coop-app-arm64.apk" <<'PY'
import os, sys, zipfile
sys.path.insert(0, os.path.join(os.environ["ROOT"], "scripts"))
import make_builder_kit as kit
with zipfile.ZipFile(sys.argv[1]) as z:
    libs = {n: z.read(f"lib/arm64-v8a/{n}") for n in kit.ABI_LIBS}
    want = z.read("assets/abi.txt").decode().strip()
if kit.abi_id(libs) != want:
    raise SystemExit("the APK's libraries do not match assets/abi.txt")
PY
echo "APK: $root/out/castle-coop-app-arm64.apk"
