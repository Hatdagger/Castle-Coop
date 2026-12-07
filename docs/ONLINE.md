# Online co-op

Harmony of Despair plays online through Xbox Live sessions and UDP between consoles. Castle Coop
keeps the game's own netcode and replaces what Xbox Live did: finding players, telling the game
where they are, and getting UDP through home routers. Nothing here needs a server that runs all
the time apart from one Cloudflare Worker.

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
| `online.lobby` | `""` | Lobby URL, or `lan` to play on the local network with no server |
| `online.gamertag` | `Player` | Name other players see, 15 characters at most |
| `online.udp_port` | `0` | Port of the engine's UDP socket, 0 picks one |
| `online.relay_only` | `false` | Send everything through the relay (testing) |

Examples:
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
- `hod_online_test` (built with the game; `LOBBY_URL` is a lobby, or `lan`): two providers in one process go through
  context, create, join, QoS, search, join from the result, a datagram between virtual addresses,
  details and teardown, with guest memory faked.

## Known gaps

- First run with two copies of the game (Linux, LAN mode, Dec 7 2026): the host's Create a Team
  makes a session (XSessionCreate, JoinLocal); the guest's Quick Match finds it (XSessionSearchEx),
  reads its QoS data, creates and joins it, and sends its first 39 byte datagram to the host's port
  1000. The host game reads it and does not answer, so after a second the guest shows "Unable to
  join the team". This happens before anything LAN-specific, so the lobby path will hit it too.
  The engine logs each ghost socket's first datagram (with its bytes) and the provider logs every
  XSession call, to chase this down. Ruled out so far: the SDK's `XNetRandom` filled every buffer
  with 0xBB, so both machines had the same nonces (now real random bytes; the join still fails),
  and `XNetInAddrToXnAddr` returned a zero key id (now the registered one). The host never calls
  `XNetInAddrToXnAddr` for the guest, so it drops the packet before looking up the sender. Next:
  find the host's handler for the 39 byte join message (it starts `00 25 01 01`).
- Host migration (`XSessionMigrateHost`) returns an error, so the session ends when the host quits.
- XSession calls block the calling game thread for one lobby request (normally under 100 ms).
- Invites, friends, presence, leaderboards and voice are not handled.
- Content keeps the offline profile XUID, so saves are not affected by going online.
- Anyone with the lobby URL can register. There is no account system and no traffic encryption
  beyond what the game does itself.
