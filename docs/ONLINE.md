# Online co-op

Harmony of Despair plays online through Xbox Live sessions and UDP between consoles. Castle Coop
keeps the game's own netcode and replaces what Xbox Live did: finding players and telling the
game where they are. There are three ways to play, picked with `online.lobby`:

| `online.lobby` | Server | Game traffic |
|---|---|---|
| `xenia` (or `xenia:<url>`) | Xenia Netplay's server (Xenia-WebServices) | Straight to the other player's public IP, port 1000, like the Xenia netplay fork. Hosts need UDP 1000 forwarded. |
| `lan` | None | Local network only, found by broadcast |
| a Castle Coop lobby URL | Our own Cloudflare Worker (optional, not deployed) | Direct, hole punched, or through a TURN relay |

Xenia Netplay and LAN are the supported paths. The Cloudflare lobby stays in the code as an
option for anyone who wants to run one, but nothing depends on it.

## Xenia Netplay

`online.lobby = xenia` talks to the server the Xenia Canary netplay builds use
(<https://xenia-netplay-2a0298c0e3f4.herokuapp.com/>, run by the Xenia netplay developers).
`xenia:<url>` picks another server, such as a self-hosted
[Xenia-WebServices](https://github.com/AdrianCassar/Xenia-WebServices) (`xenia:192.168.0.10:36000`).
`src/online/net/xenia.cpp` is the client; `src/online/hod_online.cpp` maps the game's calls onto
it the same way the fork's `XLiveAPI` does, so our sessions and the fork's share one list:

- Start: `GET /whoami` gives the public IP. `POST /players` registers the XUID, gamertag, a
  locally administered MAC made from the machine id, and that IP.
- The game's XNADDR is the public IP, port 36000 and the MAC, as in the fork.
  `XNetXnAddrToInAddr` returns loopback for our own MAC and the public IP for anyone else;
  `XNetInAddrToXnAddr` asks `POST /players/find`. Connect status is always "connected".
- Sockets are not redirected: the game sends raw UDP to the peer's public IP and port 1000.
  On Windows the game binds port 1000. Linux and Android do not let normal programs bind ports
  below 1024, so there it binds 41000 (or `online.udp_port`).
- UPnP (`online.upnp`, on by default): `src/online/net/upnp.cpp` finds the router with SSDP,
  asks it to forward external UDP 1000 to the game's local port, renews the mapping when the
  router only grants timed leases (UPnP error 725, then one-hour leases renewed every 30
  minutes) and removes it when the game exits. If no router answers or it refuses, the log says
  which port to forward by hand. Only the host needs the port open; a guest's replies come back
  through its router's normal NAT.
- Players whose router (or OS) sends from a port other than 1000: the first packet from a peer
  shows where it really is, so replies to that peer's port 1000 go to the port its packets came
  from, and the game sees port 1000 on everything it receives. Without this, a host could not
  answer a guest on Linux or Android (which listen on 41000) or behind a router that rewrites
  ports, unless the guest had UPnP too.
- Sessions: create, join, leave, modify, delete, details and search go to
  `/title/58410A7A/sessions/...`. QoS data is posted and read as raw bytes.
- Properties: the server lists a session in searches only when it has the game type and game
  mode contexts and at least one property, and only for searches whose game type and mode match.
  The host posts the game's contexts and numeric properties in Xenia's wire form (property id
  little-endian, `X_USER_DATA` with a big-endian value) and adds game type, game mode and the
  gamer PUID when the game has not set them. Searches send the game's search contexts and
  properties as filters, as Xenia does.
- No relay and no hole punching: a host whose router has UPnP off and no forwarded port cannot
  be joined from outside, the same as with the fork. Double NAT (carrier-grade NAT) cannot be
  fixed from the game either.

Tested (Dec 7 2026, Linux): two copies of the game in separate network namespaces (own IPs,
10.77.0.2 and 10.77.0.3) against `online/test/xenia_standin.mjs`, a stand-in that mirrors the
server's endpoints and search rules. The host's Create a Team posted the session and its
properties; the guest's Quick Match found it through the server's filters, joined, and both
went through Finalize Team, Ready and Start the Game into Chapter 1, with the guest's movement
showing on the host. The real public server and play with the actual Xenia fork have not been
tried: the cloud test machine cannot reach the Heroku server.

Tested over a simulated internet (Dec 9 2026, `online/test/internet_lab.sh`): the host behind a
NAT router with UPnP, the guest behind a second NAT router with no UPnP that moves UDP source
ports (50000-50999), both on Linux (port 41000). The host's game opened UDP 1000 on its router,
the guest's Quick Match found the team through the server, joined (the host saw it arrive from
port 50181 and answered there), and both played Chapter 1 together with matching timers and the
guest's movement showing on the host.

### Trying it yourself

1. Both players: in the launcher set Online play to Xenia Netplay and pick a name.
2. The player who hosts needs UPnP on in their router (most home routers have it on), or UDP
   port 1000 forwarded to their machine (to port 41000 on Linux, Steam Deck and Android; to 1000
   on Windows). Guests need nothing.
3. Host: Multiplayer, Co-op Mode, Create a Team, Create Team. Guest: Multiplayer, Co-op Mode,
   Quick Match.
4. If the guest cannot find or join the team, the host's log (CastleCoop logs folder) has lines
   starting `online: UPnP:` that say whether the router opened the port.
5. Two players behind the same router (same public IP) should use LAN instead; Xenia Netplay
   needs each player on their own internet connection, like Xenia itself.

## Pieces

| Piece | Where | What it does |
|---|---|---|
| Lobby | `online/lobby` (Cloudflare Worker + Durable Object) | Machines, sessions, search, room codes, QoS data, probe requests, relay credentials |
| Netplay engine | `src/online/net` (`castle_net`, no SDK dependency) | Lobby client, STUN, UDP hole punching, TURN relay client, virtual addresses |
| Net provider | `src/online/hod_online.cpp` | Gives the game a Live identity and answers XNet and XSession calls with the engine and lobby |
| SDK hooks | `patches/rexglue-sdk-0.13.1-net-provider.patch` | A generic `rex::xam::INetProvider` that a title can install; sockets, XNet, QoS, user sign-in and XAM messages consult it |

## How a game gets connected

1. **Start.** With `online.enabled = true` and `online.lobby` set, the engine opens one UDP
   socket, registers with the lobby and gets a virtual address `10.x.y.z`, a token, STUN servers
   and TURN credentials. The game now sees user 0 signed in to Live with an XUID `0009…` derived
   from a machine id kept in `user/castle_online_id.txt`.
2. **Host.** `XSessionCreate` with the host flag makes a session id (`0x80…`), fills the
   `XSESSION_INFO` with the host's XNADDR (its virtual address) and posts the session to the
   lobby, which hands back a six character room code. `XNetQosListen` data goes to the lobby too.
3. **Search.** `XSessionSearch` lists open sessions of the same build from the lobby, with the
   contexts and numeric properties the host set. `XNetQosLookup` returns the host's QoS data.
4. **Join.** The guest creates the session from the search result, and the lobby asks every member
   to start probing the newcomer (both sides must send for hole punching).
5. **Traffic.** The game binds its UDP sockets as usual, but the provider binds them on loopback.
   For each remote virtual address and port the game sends to, the engine opens a loopback "ghost"
   socket; the send is redirected there, and the engine forwards the datagram over the best path
   it found. Received datagrams come out of the matching ghost socket, so the game sees them come
   from `10.x.y.z:port`. The game never sees a real IP address.

## Paths between machines

The engine probes every candidate of a peer at once and keeps the best that answers:

1. **LAN**: the peer's local addresses, for players on the same network.
2. **Direct**: the public address that STUN reported, which works through most home routers once
   both sides have sent to each other (hole punching).
3. **Relay**: when nothing answered after 2.5 seconds, the engine allocates a TURN relay and probes
   through it. Only one side needs a relay for the pair to connect.

Routes send a keepalive every 5 seconds and are dropped after 20 seconds of silence, then probed
again. Every datagram carries a 16 byte header (`CC`, version, type, source and destination
virtual addresses, ports).

## LAN play (no server)

With `online.lobby = lan` the game needs no lobby and no internet. `src/online/net/lan.cpp`
answers the same calls as the lobby, inside the game:

- Every machine broadcasts an announcement on UDP port 30740 (`lan:<port>` picks another) every
  3 seconds, or every second while it hosts a session: its virtual address, gamertag, LAN
  addresses and the sessions it hosts with their members, properties and QoS data.
- The virtual address comes from a hash of the machine id, so no server hands it out.
- Search broadcasts a query so hosts announce at once, listens for 0.4 seconds, then lists the
  sessions heard in the last 10 seconds. Details and QoS data come fresh from the host. Join and
  leave requests are broadcast to the host, which answers (full, wrong build, or the new member list) and tells its engine to
  probe the newcomer. Other members are introduced from the host's announcements.
- Game traffic takes the engine's LAN route; STUN and TURN are not used.

The discovery socket uses `SO_REUSEADDR`, so several copies on one machine all hear each other.
Room codes do not exist on the LAN. Networks that block broadcast (some guest Wi-Fi, client
isolation) need the lobby instead. On Android, some phones drop broadcasts while the screen is off;
this has not been tried on a device yet.

## Cloudflare

- **Lobby**: one Durable Object per title, SQLite storage. Free plan: 100,000 requests a day.
  A machine sends a heartbeat every 30 seconds when idle and every 2 seconds while it is in a
  session, so an hour of play is about 1,800 requests per player, and idle players about 120 an
  hour. Game traffic never goes through the Worker.
- **Relay**: Cloudflare Realtime TURN. The first 1,000 GB a month are free, then $0.05 per GB.
  A WebSocket relay through a Durable Object was ruled out: every game packet would be a billed
  request, and 60 packets a second would use the free daily allowance in minutes.
- **STUN**: `stun.cloudflare.com:3478`, free.

Deploying needs a Cloudflare account; see `online/lobby/README.md`. Nothing is deployed yet.

## Settings

| Setting | Default | Meaning |
|---|---|---|
| `online.enabled` | `false` | Go online at start |
| `online.lobby` | `""` | `xenia`, `xenia:<url>`, `lan`, or a Castle Coop lobby URL (see above) |
| `online.gamertag` | `Player` | Name other players see, 15 characters at most. Left at `Player`, the profile name (`kernel.gamertag`, which the launcher sets) is used |
| `online.udp_port` | `0` | Port of the engine's UDP socket, 0 picks one. Xenia Netplay: the local port the game's port 1000 is bound on (0 means 1000 on Windows, 41000 elsewhere) |
| `online.upnp` | `true` | Xenia Netplay: open UDP 1000 on the router with UPnP |
| `online.relay_only` | `false` | Send everything through the relay (testing) |

Examples:
`hod --online.enabled=true --online.lobby=xenia --online.gamertag=Alucard` (Xenia Netplay)
`hod --online.enabled=true --online.lobby=https://castle-coop-lobby.example.workers.dev --online.gamertag=Alucard`
`hod --online.enabled=true --online.lobby=lan --online.gamertag=Alucard` (LAN only)

## Tests

- `cd online/lobby && npm install && npm test`: the lobby under `wrangler dev`.
- `cmake -S src/online -B out/online -G Ninja && cmake --build out/online && out/online/castle_net_unit`:
  hashes, STUN encoding, and three LAN directories in one process (search, join, full session,
  wrong build, leave).
- `online/test/two_peers.sh`: two engine processes, a local lobby and a local coturn. One run uses
  LAN discovery with no lobby, one connects directly, one goes through TURN only. Each sends 50 pings to the other's virtual
  address and expects 50 replies from it.
- `node online/test/xenia_standin.mjs [port] [host]`: a stand-in for the Xenia Netplay server
  (in memory, same paths, status codes and search rules) for testing `online.lobby=xenia:<url>`
  with two copies of the game. Give each copy its own IP (for example a network namespace each),
  because the server tells players apart by public IP.
- `online/test/internet_lab.sh up|down` (root): two NAT routers, one with UPnP, around the stand-in server, for testing two copies of the game across "the internet".
- `node online/test/fake_igd.mjs <ip> [--timed-only] [--iptables <wan>]`: a fake UPnP router (SSDP, device
  description, AddPortMapping/DeletePortMapping/GetExternalIPAddress) that logs each mapping.
  Tested Dec 7 2026: the game maps UDP 1000 to its port 41000 at sign-in, falls back to a timed
  lease on `--timed-only`, removes the mapping on exit, and logs the manual-forward hint when
  no router answers.
- `hod_online_test` (built with the game; `LOBBY_URL` is a lobby, or `lan`): two providers in one process go through
  context, create, join, QoS, search, join from the result, a datagram between virtual addresses,
  details and teardown, with guest memory faked.

## Known gaps

- Two copies of the game join each other (Linux, LAN mode, Dec 7 2026): the host's Create a Team
  makes a session, the guest's Quick Match finds and joins it, and both lobbies list both players.
  Two SDK bugs blocked this and are fixed in the patch: `XNetRandom` filled every buffer with
  0xBB (every machine made the same nonces), and a pending overlapped receive held 996
  (WSA_IO_INCOMPLETE) in `Internal` instead of the console's 0x103 (STATUS_PENDING). The game
  polls `Internal` itself and took 996 as "finished", so the host never read the join request.
  After that, Finalize Team, Ready on both and Start the Game load Chapter 1 on both copies in
  co-op: the stage timers match, enemies stand in the same places, and when the guest walks right
  the host sees the guest's character move to the same spot. The same was done in Xenia Netplay mode
  against a stand-in server (see above). The Cloudflare lobby path uses the same SDK fixes but
  has not been run with the game.
- Host migration (`XSessionMigrateHost`) returns an error, so the session ends when the host quits.
- XSession calls block the calling game thread for one lobby request (normally under 100 ms).
- Invites, friends, presence, leaderboards and voice are not handled.
- Content keeps the offline profile XUID, so saves are not affected by going online.
- Anyone with the lobby URL can register. There is no account system and no traffic encryption
  beyond what the game does itself.
