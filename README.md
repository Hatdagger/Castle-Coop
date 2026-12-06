# Castle Coop

An unofficial static recompilation of **Castlevania: Harmony of Despair** (Xbox 360 XBLA, title ID 58410A7A), built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk). The goal is a native port for Windows (ROG Ally), Linux (Steam Deck) and Android ARM64 (Retroid Pocket 5), with online co-op later.

**No game code or data is in this repository.** You need your own copy of the game (and optionally its Title Update and DLC). The build recompiles your copy on your machine.

Status: early. The base game, Title Update #1 and the six base characters recompile to C++ and build on Linux x64, and the build boots to the title screen ("Press the START button"). The 110 DLC code modules (characters, enemies, attacks) also recompile and build. Nothing past the title screen has been tested yet.

## Build (Linux)

1. Install Clang 20 and lld 20 (on Ubuntu 24.04: `sudo apt install clang-20 lld-20`), plus the SDK build dependencies listed in the [ReXGlue getting started guide](https://github.com/rexglue/rexglue-sdk/blob/main/docs/site/pages/getting-started.md).
2. Build and install the ReXGlue SDK (tested with 0.13.1), and put its `bin` folder on `PATH`.
3. Unpack your game into `assets/`:
   ```
   scripts/setup_assets.sh /path/to/your/content-folder
   ```
   The folder is laid out like an Xbox 360 content folder: `58410A7A/000D0000/<base package>`, optionally `58410A7A/00000002/<DLC>` and `Cache/TU_*` (Title Update #1).
4. Add the DLC code modules to the manifest (skip this if you have no DLC):
   ```
   python3 scripts/gen_dlc_modules.py
   ```
5. Configure and build:
   ```
   cmake --preset linux-amd64
   cmake --build --preset linux-amd64-release
   ```
6. Run:
   ```
   ./out/build/linux-amd64/Release/hod --title.game_root=assets --title.update_root=assets_update --app.user_root=user
   ```
   `--app.user_root=user` points the game at the DLC packages that the setup script copied there.
   Without `--title.update_root` the game crashes early, because it reads data from `update:`.

See [docs/NOTES.md](docs/NOTES.md) for what we know about the game's layout and the manifest fixes.

## Disclaimer

Not affiliated with or endorsed by Konami or Microsoft. All trademarks belong to their owners.
