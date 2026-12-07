# Port notes

## Game packages

- Base game: one XBLA LIVE package (`58410A7A/000D0000`). The XEX is retail AES encrypted and LZX compressed; the ReXGlue loader handles both. No extra DRM layer was found.
- Title Update #1: a LIVE package with `default.xexp` and `*.dllp` delta patches (version 0.0.1.4 to 0.0.2.4), plus replacement data files. `scripts/setup_assets.sh` overlays it on the game root, and codegen applies the patches.
- The game is modular. `default.xex` holds about 34,600 functions. Each playable character is a separate XEX DLL (`data/player_dll/dll<Name>.dll`, six in the base game).
- DLC: 13 packages. Most of them carry code: about 110 more XEX DLLs for characters, enemies and projectiles (`dll/enemy`, `dll/shot`, `data/player`). Each has a fixed base address. They will each need a `[[modules]]` entry.

## Manifest fixes

- `sub_8279B498` branches into the tail it shares with `sub_8279B5E8`, so codegen emitted gotos to labels it never wrote. An explicit `size = 0x578` makes its body include that tail.

## First boot (2026-12-06)

- Linux x64 Release build, run under Xvfb with Mesa's software Vulkan (llvmpipe). It reaches the title screen ("Press the START button") in about two minutes on 4 CPU cores with no GPU, presenting 1920x1080 frames.
- The game reads data through `update:`, so `--title.update_root` must point at the unpacked Title Update. Without it, it segfaults early.
- The title logo shows the Japanese variant. Check the system language setting later.
- Failed opens of `*_uv.uvb` and `*_idx.dds` under `data/opd` look like optional-file probes, not errors.

## DLC modules (2026-12-06)

- `scripts/setup_assets.sh` unpacks each DLC package to `assets/dlc/<id>/` (codegen needs the DLLs inside the game root) and copies the packages to `user/0000000000000000/58410A7A/00000002/`, where XAM looks for marketplace content.
- `scripts/gen_dlc_modules.py` writes one `[[modules]]` entry per DLC DLL, 110 in all, with `guest_path` set to the path inside the package (such as `dll/enemy/DLL_FCbat.dll`). The game loads them from the drive it mounts for the package, and ReXGlue drops the drive name when it matches a loaded XEX to a recompiled module.
- All 116 modules (6 base + 110 DLC) recompile with no analysis errors and build. The game still boots to the title screen with all of them registered. Loading them in play is untested.
- Four boss DLLs share the base address 0x8BF00000. They load one at a time, so this should be fine, but watch for it if two are ever loaded together.

## Building the Android game pack on a PC (2026-12-07)

Fallback for when "Build game" on the device fails or is too slow. `scripts/make_pc_android_builder.py`
packages a Windows or Linux tool from a finished Android APK:

- `kit/`: the APK's own builder kit (`assets/kit.zip`) plus the APK's `librex*.so` and
  `libc++_shared.so` in `kit/bin`, which the pack links against. `kit.txt` holds `abi=`, a hash of
  those libraries; it goes into the pack's stamp and the app refuses a pack with another abi
  (`GameBuilder.packFits`). `scripts/build_android_app.sh` writes the same value to `assets/abi.txt`
  and checks it against the finished APK.
- `kit/llvm`: clang and lld from the official LLVM 21.1.8 release, the same version as the clang in
  the APK. Objects built on the PC match the device's byte for byte apart from the `.comment`
  version string (checked by compiling `hod_init.cpp` with the APK's `libclang.so` under qemu).
- `tools/`: `hod_builder` and `rexglue` for the PC. On Linux, lld's libxml2/ICU and rexglue's SDK
  modules sit next to them with `$ORIGIN` run paths.

The tool runs `hod_builder --console ... --export CastleCoop`, which also copies the unpacked game
files next to the pack. The player copies `CastleCoop` to the device; the launcher copies
`CastleCoop/pack` into app-private storage the first time it sees that stamp.

Windows needs the VC++ 2022 redistributable (rexglue and the builder use the DLL CRT).
