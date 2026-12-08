# Castle Coop lobby

A Cloudflare Worker with one Durable Object per title. Protocol and design: `docs/ONLINE.md`.

## Run locally

```sh
npm install
npm run dev          # http://127.0.0.1:8787
npm test             # starts wrangler dev on a free port and runs the API tests
```

## Deploy (needs a Cloudflare account; not done yet)

```sh
npx wrangler login
npx wrangler deploy                       # prints https://castle-coop-lobby.<account>.workers.dev
```

Relay for players whose routers block direct UDP (Cloudflare Realtime TURN):

1. In the Cloudflare dashboard, Realtime > TURN, create a TURN key.
2. Put its id in `TURN_KEY_ID` in `wrangler.jsonc` and store its API token as a secret:
   `npx wrangler secret put TURN_KEY_API_TOKEN`.

Costs at the time of writing: Workers and Durable Objects (SQLite) have a free plan of 100,000
requests a day; TURN gives 1,000 GB a month free, then $0.05 per GB.

## API (`/v1/title/<titleId>/...`)

| Method and path | Auth | Purpose |
|---|---|---|
| `POST /machines` | | Register: `machineId`, `gamertag`, `xuid`, `build`, `endpoints` → `vip`, `virtualIp`, `token` |
| `POST /machines/heartbeat` | token | Keep alive, update endpoints → `inbox` (machines to probe), `pollSeconds` |
| `DELETE /machines` | token | Leave |
| `GET /machines/<virtualIp>` | token | Endpoints of a machine; asks it to probe you |
| `GET /ice` | token | STUN servers and TURN credentials |
| `POST /sessions` | token | Create (`sessionId`, `flags`, slots, `port`, `properties`) → details with `code` |
| `GET /sessions/search?build=` | | Open sessions |
| `GET /codes/<code>` | | Session by room code |
| `GET /sessions/<id>`, `/details` | | Details, host, players |
| `POST /sessions/<id>/join`, `/leave` | token | `xuids`, `privateSlots` |
| `POST /sessions/<id>/modify`, `/properties`, `/qos` | host | Change flags and slots, properties, QoS data |
| `GET /sessions/<id>/qos`, `/peers` | token | QoS data; endpoints of the members |
| `DELETE /sessions/<id>` | host | Close |
