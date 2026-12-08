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
