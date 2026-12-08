#!/usr/bin/env bash
# Build the Android ARM64 APK (out/castle-coop-arm64.apk).
#
# Needs: Android NDK r29 (ANDROID_NDK), the Android SDK with platform 35 and build-tools
# (ANDROID_HOME), Java 17+, Gradle 8.13+, ninja, cmake, the ReXGlue SDK source with
# patches/*.patch applied (REXSDK_DIR), and a host rexglue on PATH for codegen.
# Run scripts/setup_assets.sh (and scripts/gen_dlc_modules.py) first.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
REXSDK_DIR="${REXSDK_DIR:?set REXSDK_DIR to the patched ReXGlue SDK source}"
ANDROID_NDK="${ANDROID_NDK:?set ANDROID_NDK to the NDK r29 folder}"
: "${ANDROID_HOME:?set ANDROID_HOME to the Android SDK}"
rexglue_bin="$(command -v rexglue)" || { echo "host rexglue not on PATH" >&2; exit 1; }

cmake -S "$root" -B "$root/out/android" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared \
  -DREXSDK_DIR="$REXSDK_DIR" -DREXGLUE_CODEGEN_TOOL="$rexglue_bin" \
  -DREXGLUE_ARM64_MARCH="${HOD_ARM64_MARCH:-armv8.2-a+rcpc+dotprod}" -DREXGLUE_ARM64_MTUNE=cortex-a76
ninja -C "$root/out/android" hod

# Every shared library the build made, plus the C++ runtime, goes into the APK.
libs="$root/out/android-libs/arm64-v8a"
rm -rf "$root/out/android-libs" && mkdir -p "$libs"
find "$root/out/android" "$REXSDK_DIR/out/linux-arm64" -maxdepth 1 -name '*.so' -exec cp {} "$libs/" \;
cp "$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$libs/"
"$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded "$libs"/*.so

(cd "$root/android" && REXSDK_DIR="$REXSDK_DIR" HOD_ANDROID_LIBS="$root/out/android-libs" \
  gradle --no-daemon assembleRelease)
cp "$root/android/app/build/outputs/apk/release/app-release.apk" "$root/out/castle-coop-arm64.apk"
echo "APK: $root/out/castle-coop-arm64.apk"
