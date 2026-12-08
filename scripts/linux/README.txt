Castle Coop for Linux and Steam Deck
====================================

An unofficial port of Castlevania: Harmony of Despair. Nothing from the game comes with it: the
launcher builds the game on your machine from your own copy of the game packages.

Needs: a 64-bit Linux with Vulkan and glibc 2.38 or newer (SteamOS 3.7 or newer, or any current
desktop distribution), about 4 GB of free disk space while building and 1.5 GB after.

Steam Deck setup (once)
-----------------------
1. Switch to Desktop Mode. Unpack this archive somewhere it can stay, for example
   /home/deck/Games/CastleCoop. (Right-click the archive in Dolphin > Extract > Extract here.)
2. Copy your game packages to the Deck (internal storage or SD card), laid out like an Xbox 360
   content folder:
     58410A7A/000D0000/...   the base game (required)
     Cache/TU_...            Title Update #1 (recommended)
     58410A7A/00000002/...   DLC (optional)
3. Add it to Steam: right-click the file "castlecoop" in Dolphin > Add to Steam.
   (Or run install-desktop-entry.sh, then in Steam: Games > Add a Non-Steam Game to My Library.)
4. Go back to Game Mode, open Castle Coop from your library (Non-Steam).
5. Pick a player name, then choose "Build game". The launcher looks for your packages by itself
   (home folder and SD card); pick the one it found or browse to it. The build takes about
   10 to 20 minutes on a Steam Deck (8.5 minutes on a 4-core cloud machine). Keep the Deck
   plugged in. When it is done, choose "Start game".

The launcher works with the controller alone: D-pad or left stick to move, A to choose, B to go
back, Left/Right to change an option, Start to play. Steam's default controller layout for
non-Steam games ("Gamepad") is the one to use.

Where things go
---------------
The built game, the unpacked game files, saves and logs go to ~/.local/share/CastleCoop
(set CASTLECOOP_DATA to put them elsewhere). Extra game options can go in
~/.local/share/CastleCoop/args.txt, one per line. The game pack is compiled for this machine's
processor, so build it on the machine that plays it.

Online play
-----------
"Online play" in the launcher: Xenia Netplay (internet, through the public Xenia Netplay server;
the host's router needs UDP port 1000 open, which the UPnP option tries to do), LAN (same
network, no server), or a custom Xenia Netplay server.

Updates
-------
"Check for updates" downloads new versions from the Castle-Coop GitHub releases. Releases never
contain game files. After an update the launcher may ask you to build the game again.

Licenses
--------
The compiler in kit/llvm is LLVM 21.1.8 (Apache License 2.0 with LLVM Exceptions,
kit/llvm/LICENSE.TXT). kit/sysroot holds GNU C library and GCC runtime files (LGPL / GPL with the
GCC Runtime Library Exception) from Ubuntu 24.04. The ReXGlue SDK and SDL3 licenses are in licenses/.
The font in share/ is Roboto (Apache License 2.0).
