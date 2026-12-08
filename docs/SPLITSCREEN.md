# Split screen

The Xbox 360 game has no local multiplayer: other players only exist as network players. So
local co-op runs one copy of the game per player on the same machine, links the copies with LAN
play ([ONLINE.md](ONLINE.md)), and shows them tiled in one window. Each player gets a full view of
their own part of the castle (the PS3 version instead zooms one shared camera out).

Windows and Linux (X11, Xwayland, Steam Deck) only. Android is not done.

## Playing

1. Plug in one controller per player.
2. Run the launcher instead of the game, with the usual game options:
   ```
   castle_splitscreen --players=2 --title.game_root=assets --title.update_root=assets_update --app.user_root=user
   ```
   On Windows, `start-splitscreen.bat` does this.
3. Each copy starts at the title screen. Player 1 picks **Multiplayer > Co-op Mode > Create a
   Team**. The others pick **Multiplayer > Co-op Mode > Quick Match** and join player 1's team.

Closing the window, or any copy closing, closes them all.

| Option | Meaning |
|---|---|
| `--players=N` | 1 to 4 copies (default 2) |
| `--names=A,B` | Profile names (default `Player 1`, `Player 2`, ...), at most 15 characters |
| `--layout=L` | `auto` (default, the biggest views), `rows` (stacked), `columns` (side by side), `grid` |
| `--stretch` | Fill each part of the screen instead of keeping 16:9 |
| `--all-audio` | Sound from every copy; by default only player 1's copy plays sound |
| `--windowed` | A window instead of full screen |
| `--game=PATH` | The game executable (default: `hod` next to the launcher) |

Anything else goes to every copy.

## What each copy gets

| | Player 1 | Players 2 to 4 |
|---|---|---|
| User folder (saves, profile, online id) | `--app.user_root` (`user`) | `user/splitscreen/p2`, `p3`, `p4` |
| DLC | its user folder | player 1's folder (`REX_MARKETPLACE_ROOT`) |
| Controller | the first pad | the second, third, fourth pad (`--hid.pad_slot`) |
| Logs | `user/splitscreen/p1.log` | `user/splitscreen/pN.log` and `pN/logs` |

Every copy runs with `--online.enabled=true --online.lobby=lan`, so the copies also see LAN games
on other machines, and a player on another PC can join a split screen team.

Pads are numbered the way the input system numbers users: an XInput pad keeps its XInput slot,
other pads go in the order the system lists them. If the wrong player moves, swap the pads'
USB ports or reconnect them in player order.

## How it works

- **Launcher** (`src/splitscreen/splitscreen.cpp`): an SDL window that starts the copies, finds
  each copy's window by process id (`_NET_WM_PID` on X11, `EnumWindows` on Windows), and makes it a
  child window of its own (`XReparentWindow` / `SetParent`). It lays the copies out again when its
  window changes size. On Linux it and the copies use X11, since a Wayland window cannot be moved
  into another program's window.
- **SDK patch** (`patches/rexglue-sdk-0.13.1-splitscreen.patch`):
  - `hid.pad_slot`: only the pad in that slot feeds user 0, other pads are ignored.
  - `REX_MARKETPLACE_ROOT`: where XAM looks for marketplace content (the all-users DLC folder),
    so players 2 to 4 keep their own saves and still have the DLC.
  - Windows build fixes for the perf patch: environment reads through
    `platform::GetEnvironmentValue` (MSVC's `getenv` is deprecated, and the SDK builds with
    `-Werror`) and the frame stats thread CPU time through `GetThreadTimes`.
- `hid.sdl.background_events=true` (an existing setting) lets every copy read its pad while
  another copy has the focus.

## Limits

- Each copy is a whole game, so N players cost about N times the CPU, GPU and memory of one.
- The keyboard goes to player 1's copy.
- Steam Deck Game Mode shows one X11 window per game, and the copies are inside the launcher's
  window, so it should work there, but it has not been tried on a Deck.
