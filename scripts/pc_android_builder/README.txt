Castle Coop Android Pack Builder
================================

Builds the Android version of the game on your PC, from your own copy of the game, for when
"Build game" on the Android device does not work. Nothing from the game comes with this tool.

1. Put your game packages in one folder, laid out like an Xbox 360 content folder:
     58410A7A/000D0000/...   the base game (required)
     Cache/TU_...            Title Update #1 (recommended)
     58410A7A/00000002/...   DLC (optional)
2. Windows: drag that folder onto "Build Android game.bat" (or double-click it and type the
   folder). Needs the Visual C++ Redistributable x64 (https://aka.ms/vs/17/release/vc_redist.x64.exe).
   Linux / Steam Deck: ./build-android-game.sh /path/to/folder
3. When it says Done, copy the CastleCoop folder it made to the top of the device's internal
   storage or SD card (replace the old CastleCoop folder if there is one).
4. Open Castle Coop on the device. It installs the game pack from that folder by itself, then
   "Start game" works.

The pack only works with the Android app version this tool was made for (abi {ABI}). After an
app update, get the matching PC builder and build again.

It needs about 4 GB of free disk space while it builds. The "work" folder can be deleted

The compiler is LLVM 21.1.8 (kit/llvm, Apache License 2.0 with LLVM Exceptions, see
kit/llvm/LICENSE.TXT).
