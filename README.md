# Castle Coop

An unofficial static recompilation of **Castlevania: Harmony of Despair** (Xbox 360 XBLA, title ID 58410A7A), built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk). The goal is a native port for Windows (ROG Ally), Linux (Steam Deck) and Android ARM64 (Retroid Pocket 5), with online co-op later.

**No game code or data is in this repository.** You need your own copy of the game (and optionally its Title Update and DLC). The build recompiles your copy on your machine.

Status: early. The base game, Title Update #1, the base characters and the 110 DLC code modules (characters, enemies, attacks) recompile to C++ and build on Linux x64, Windows x64 and Android ARM64. On Linux the game gets through the menus and into a stage, and the DLC characters show up in character select. Testing so far is in the cloud with a software GPU; Windows and Android still need testing on hardware.

## Build (Linux)

1. Install Clang 20 and lld 20 (on Ubuntu 24.04: `sudo apt install clang-20 lld-20`), plus the SDK build dependencies listed in the [ReXGlue getting started guide](https://github.com/rexglue/rexglue-sdk/blob/main/docs/site/pages/getting-started.md).
2. Apply this repository's SDK patches to a ReXGlue SDK 0.13.1 source tree, then build and install it and put its `bin` folder on `PATH`. Online play also needs libcurl (`sudo apt install libcurl4-openssl-dev`).
   ```
   git -C /path/to/rexglue-sdk apply "$PWD"/patches/rexglue-sdk-0.13.1-android-and-cross.patch
   git -C /path/to/rexglue-sdk apply "$PWD"/patches/rexglue-sdk-0.13.1-net-provider.patch
   git -C /path/to/rexglue-sdk apply "$PWD"/patches/rexglue-sdk-0.13.1-perf.patch
   git -C /path/to/rexglue-sdk apply "$PWD"/patches/rexglue-sdk-0.13.1-linux-launcher.patch
   git -C /path/to/rexglue-sdk apply "$PWD"/patches/rexglue-sdk-0.13.1-splitscreen.patch
   ```
3. Unpack your game into `assets/`:
   ```
   scripts/setup_assets.sh /path/to/your/content-folder
   ```
   The folder is laid out like an Xbox 360 content folder: `58410A7A/000D0000/<base package>`, optionally `58410A7A/00000002/<DLC>` and `Cache/TU_*` (Title Update #1).
4. Add the DLC code modules to the manifest (skip this if you have no DLC):
   ```
   python3 scripts/gen_dlc_modules.py
   ```
5. Give every module its own function table range (the defaults overlap the character DLLs, and stages fail to load):
   ```
   rexglue codegen hod_manifest.toml
   python3 scripts/assign_function_tables.py
   ```
   Rerun both after `gen_dlc_modules.py`. The build runs codegen again with the new ranges.
6. Configure and build:
   ```
   cmake --preset linux-amd64
   cmake --build --preset linux-amd64-release
   ```
7. Run:
   ```
   ./out/build/linux-amd64/Release/hod --title.game_root=assets --title.update_root=assets_update --app.user_root=user
   ```
   `--app.user_root=user` points the game at the DLC packages that the setup script copied there.
   Without `--title.update_root` the game crashes early, because it reads data from `update:`.
   DLC packages can stay as the package files from the console (`user/0000000000000000/58410A7A/00000002/<package>`); they do not need extracting.

### Split screen

`castle_splitscreen` (built next to `hod`) runs local co-op on one screen, one controller per player: [docs/SPLITSCREEN.md](docs/SPLITSCREEN.md).
```
./out/build/linux-amd64/Release/castle_splitscreen --players=2 --title.game_root=assets --title.update_root=assets_update --app.user_root=user
```

### Testing without a screen

`scripts/cloud_test.sh` runs the Linux build under Xvfb with Mesa's software Vulkan and plays a script of controller presses (see the comments at the top of the script). It is slow (a stage takes about four minutes to load), but it gets into gameplay.

## Build for Windows x64 (cross-compiled from Linux)

The Windows build is cross-compiled on Linux with clang 20 against the MSVC runtime and Windows SDK that [xwin](https://github.com/Jake-Shadle/xwin) downloads. Running xwin means you accept Microsoft's license for those files.

1. Do steps 1 to 5 above. Keep the SDK source tree with both patches applied.
   Among other things, the Android and cross patch lets a cross build run codegen with the host `rexglue` (`REXGLUE_CODEGEN_TOOL`).
2. Build:
   ```
   REXSDK_DIR=/path/to/rexglue-sdk scripts/build_windows.sh
   ```
   `out/win-package` then holds `hod.exe` and its DLLs. Copy that folder, `assets`, `assets_update` and `user` to the PC, and run `hod.exe` with the arguments in step 7.

## Linux and Steam Deck app (self-building)

The published Linux app holds no game code. Its controller-driven launcher (`castlecoop`, [src/linux_launcher/launcher.cpp](src/linux_launcher/launcher.cpp)) asks for a player name, finds the player's game packages (home folder, SD card), runs `hod_builder` with the clang/lld and sysroot that ship in its `kit/` folder, and starts the game with the chosen options (online mode, resolution, screen shape, VSync, FPS overlay). Everything works with a controller alone, so it runs in Steam Deck Game Mode as a non-Steam game. The built game, unpacked files, saves and logs go to `~/.local/share/CastleCoop`. Player instructions: [scripts/linux/README.txt](scripts/linux/README.txt).

To make the package (`out/castle-coop-linux-x64-<version>.tar.xz`) on Ubuntu 24.04, build and install the patched SDK with its `linux-amd64` preset (all four patches; the last one turns on SDL's renderer for the launcher), unpack the official [LLVM 21.1.8 Linux X64 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-21.1.8), then:
```
REXSDK_DIR=/path/to/rexglue-sdk LLVM_LINUX=/path/to/LLVM-21.1.8-Linux-X64 scripts/package_linux.sh
```
It needs glibc 2.38 or newer at run time (SteamOS 3.7+). The kit compiles the game pack with `-march=native`, since it is built on the machine that plays it. For tests without a controller, `CASTLECOOP_TEST_PAD_FILE` drives a virtual SDL gamepad from a file of button names and `CASTLECOOP_SCREENSHOT_FILE` saves the launcher's frame when `<file>.req` appears.

## Build for Android ARM64

The Android port targets Snapdragon handhelds such as the Retroid Pocket 5 (Android 10 or newer, Vulkan 1.1). It is an SDL3 app that wraps the same native build.

1. Do steps 1 to 5 above, with both SDK patches applied.
2. Install the Android NDK r29, the Android SDK (platform 35 and build tools), Java 17 and Gradle 8.13 or newer.
3. Build:
   ```
   REXSDK_DIR=/path/to/rexglue-sdk ANDROID_NDK=/path/to/android-ndk-r29 ANDROID_HOME=/path/to/android-sdk scripts/build_android.sh
   ```
   The APK is `out/castle-coop-arm64.apk`.
4. Put `assets`, `assets_update` and `user` in a folder named `CastleCoop` at the top of the device's internal storage or microSD card. Install the APK and open it; Android asks for "All files access", which the app needs to read that folder. Turn it on, then close and reopen the app. (Alternatively, the three folders can go in `Android/data/io.github.hatdagger.castlecoop/files/`, which needs no permission but is hard to reach without a PC.) If the files are missing, the app shows an error listing where it looked. Extra command line options go in `CastleCoop/args.txt`, one per line.

The APK holds code recompiled from your copy of the game. Keep it to yourself.

### Android performance options

The launcher has "Run on fast CPU cores only" (on by default: keeps the game on the big cores of chips like the Snapdragon 865, so the once-a-frame GPU command thread never lands on a slow core) and "Show FPS" (opens the frame time overlay, F3 on a PC, and logs per-frame GPU work every 120 frames: draws, resolves, render passes, fence waits and the GPU thread's CPU time). Setting `REX_GPU_FRAME_STATS=1` turns that log on for any platform. The Android build targets ARMv8.2 (Snapdragon 845 and newer); set `HOD_ARM64_MARCH=armv8-a` before `scripts/build_android.sh` for older chips.

The perf patch also makes resolves (the game copying a finished render target into a texture, 9 to 12 times a frame at 1080p) read the render target directly instead of first dumping it into the emulated EDRAM buffer, for the common cases: 32bpp color targets at resolution scale 1, including the game's 4x MSAA targets resolved as single-sampled. Other resolves take the stock path. `--gpu.xenos.direct_host_resolve=false` turns this off. The shader sources and the script that rebuilds the SPIR-V headers are in [patches/shaders](patches/shaders).

It also adds `gpu.xenos.skip_color_depth_transfers`: when the game switches a piece of EDRAM from a color buffer to a depth buffer (or back), the old contents are not converted into the new buffer. Harmony of Despair does this about three times a frame with full-screen 4x MSAA buffers and clears or redraws them afterwards, so the game turns it on by default (about 20-27% faster in cloud tests, same picture). The Android launcher row "Skip color/depth buffer copies" or `--gpu.xenos.skip_color_depth_transfers=false` turns it off if something looks wrong.

See [docs/NOTES.md](docs/NOTES.md) for what we know about the game's layout and the manifest fixes.

## Online co-op (in progress)

Online play uses Xenia Netplay's server, like the Xenia Canary netplay builds, and sends game traffic straight between players. The host needs UDP port 1000 open on their router; the game opens it with UPnP when the router allows it, otherwise forward it by hand. The Android launcher has an "Online play" option (Off / Xenia Netplay / LAN / Custom server). It is off by default. See [docs/ONLINE.md](docs/ONLINE.md) for the design, settings and tests.

```
hod ... --online.enabled=true --online.lobby=xenia --online.gamertag=Alucard
```

For players on the same network, `--online.lobby=lan` finds games by broadcast and needs no server or internet. Both modes have been played with two copies of the game (Chapter 1 co-op).

## Disclaimer

Not affiliated with or endorsed by Konami or Microsoft. All trademarks belong to their owners.
