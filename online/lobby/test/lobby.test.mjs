// Runs the lobby with `wrangler dev` on a free port and drives two machines through the
// register, host, search, join, peers, heartbeat and teardown flow.
// Usage: npm test   (or LOBBY_URL=http://127.0.0.1:8787 npm test to use a running lobby)

import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { createServer } from "node:net";

const TITLE = "58410A7A";
let base = process.env.LOBBY_URL;
let child;

async function freePort() {
  return new Promise((resolve) => {
    const s = createServer().listen(0, "127.0.0.1", () => {
      const { port } = s.address();
      s.close(() => resolve(port));
    });
  });
}

before(async () => {
  if (base) return;
  const port = await freePort();
  child = spawn(
    "npx",
    [
      "wrangler", "dev", "--port", String(port), "--ip", "127.0.0.1",
      "--var", "STATIC_TURN_URLS:turn:127.0.0.1:3478",
      "--var", "STATIC_TURN_USERNAME:castle",
      "--var", "STATIC_TURN_CREDENTIAL:coop",
      "--persist-to", `/tmp/castle-lobby-test-${port}`,
    ],
    { cwd: new URL("..", import.meta.url).pathname, stdio: ["ignore", "pipe", "pipe"], detached: true },
  );
  base = `http://127.0.0.1:${port}`;
  for (let i = 0; i < 120; i++) {
    try {
      const r = await fetch(`${base}/v1/health`);
      if (r.ok) return;
    } catch {}
    await new Promise((r) => setTimeout(r, 500));
  }
  throw new Error("wrangler dev did not start");
});

after(() => {
  if (child) process.kill(-child.pid, "SIGTERM");
});

async function call(method, path, { token, body, ip } = {}) {
  const headers = { "content-type": "application/json" };
  if (token) headers.authorization = `Bearer ${token}`;
  if (ip) headers["cf-connecting-ip"] = ip;
  const r = await fetch(`${base}/v1/title/${TITLE}${path}`, {
    method, headers, body: body === undefined ? undefined : JSON.stringify(body),
  });
  const text = await r.text();
  return { status: r.status, body: text ? JSON.parse(text) : null };
}

test("health and title gate", async () => {
  const r = await fetch(`${base}/v1/health`);
  assert.equal(r.status, 200);
  const other = await fetch(`${base}/v1/title/4D5307E6/sessions/search`);
  assert.equal(other.status, 403);
});

test("two machines host, find, join and see each other", async () => {
  const a = await call("POST", "/machines", {
    body: {
      machineId: "aaaa000000000001", gamertag: "Alucard", xuid: "0009000000000001", build: "test-1",
      endpoints: [{ kind: "lan", addr: "192.168.1.10:3074" }],
    },
  });
  assert.equal(a.status, 201, JSON.stringify(a.body));
  assert.match(a.body.virtualIp, /^10\.\d+\.\d+\.\d+$/);
  const b = await call("POST", "/machines", {
    body: { machineId: "bbbb000000000002", gamertag: "Shanoa", xuid: "0009000000000002", build: "test-1" },
  });
  assert.equal(b.status, 201);
  assert.notEqual(a.body.vip, b.body.vip);
  const A = a.body.token, B = b.body.token;

  assert.equal((await call("POST", "/sessions", { body: { sessionId: "1" } })).status, 401);

  const created = await call("POST", "/sessions", {
    token: A,
    body: { sessionId: "8000123456789abc", flags: 0x3, publicSlotsCount: 4, privateSlotsCount: 0, port: 1000 },
  });
  assert.equal(created.status, 201, JSON.stringify(created.body));
  assert.equal(created.body.host.virtualIp, a.body.virtualIp);
  assert.match(created.body.code, /^[A-Z2-9]{6}$/);
  assert.equal((await call("POST", "/sessions/8000123456789abc/join", { token: A, body: { xuids: ["0009000000000001"] } })).status, 201);

  const found = await call("GET", "/sessions/search?build=test-1");
  assert.equal(found.status, 200);
  assert.equal(found.body.length, 1);
  assert.equal(found.body[0].openPublicSlotsCount, 3);
  assert.equal((await call("GET", "/sessions/search?build=other")).body.length, 0);

  const byCode = await call("GET", `/codes/${created.body.code.toLowerCase()}`);
  assert.equal(byCode.body.id, "8000123456789abc");

  // B looks up the host: that queues a probe request in A's inbox.
  const hostInfo = await call("GET", `/machines/${a.body.virtualIp}`, { token: B });
  assert.equal(hostInfo.status, 200);
  assert.deepEqual(hostInfo.body.endpoints, [{ kind: "lan", addr: "192.168.1.10:3074" }]);
  const hbA = await call("POST", "/machines/heartbeat", {
    token: A, body: { endpoints: [{ kind: "public", addr: "203.0.113.5:40000" }] },
  });
  assert.equal(hbA.body.inbox.length, 1);
  assert.equal(hbA.body.inbox[0].virtualIp, b.body.virtualIp);
  assert.equal(hbA.body.pollSeconds, 2);

  assert.equal((await call("GET", "/sessions/8000123456789abc/peers", { token: B })).status, 403);
  const joined = await call("POST", "/sessions/8000123456789abc/join", { token: B, body: { xuids: ["0009000000000002"] } });
  assert.equal(joined.status, 201);
  assert.equal(joined.body.filledPublicSlotsCount, 2);
  // Joining puts B in the host's inbox again so the host probes the newcomer.
  assert.equal((await call("POST", "/machines/heartbeat", { token: A })).body.inbox.length, 1);

  const peers = await call("GET", "/sessions/8000123456789abc/peers", { token: B });
  assert.equal(peers.status, 200);
  assert.deepEqual(peers.body.map((p) => p.gamertag).sort(), ["Alucard", "Shanoa"]);
  assert.deepEqual(peers.body.find((p) => p.gamertag === "Alucard").endpoints, [{ kind: "public", addr: "203.0.113.5:40000" }]);

  assert.equal((await call("POST", "/sessions/8000123456789abc/modify", { token: B, body: { flags: 0 } })).status, 403);
  assert.equal((await call("POST", "/sessions/8000123456789abc/modify", { token: A, body: { publicSlotsCount: 2 } })).body.openPublicSlotsCount, 0);
  assert.equal((await call("GET", "/sessions/search")).body.length, 0, "full sessions are hidden");

  assert.equal((await call("POST", "/sessions/8000123456789abc/qos", { token: B, body: { data: "AAEC" } })).status, 403);
  assert.equal((await call("POST", "/sessions/8000123456789abc/qos", { token: A, body: { data: "AAEC" } })).status, 200);
  assert.equal((await call("GET", "/sessions/8000123456789abc/qos", { token: B })).body.data, "AAEC");

  const ice = await call("GET", "/ice", { token: B });
  assert.deepEqual(ice.body.stun, ["stun:stun.cloudflare.com:3478"]);
  assert.equal(ice.body.turn.username, "castle");

  assert.equal((await call("POST", "/sessions/8000123456789abc/leave", { token: B, body: {} })).body.filledPublicSlotsCount, 1);
  assert.equal((await call("DELETE", "/sessions/8000123456789abc", { token: B })).status, 403);
  assert.equal((await call("DELETE", "/sessions/8000123456789abc", { token: A })).status, 200);
  assert.equal((await call("GET", "/sessions/8000123456789abc")).status, 404);

  // Unregistering drops the token.
  assert.equal((await call("DELETE", "/machines", { token: B })).status, 200);
  assert.equal((await call("GET", "/ice", { token: B })).status, 401);
  await call("DELETE", "/machines", { token: A });
});

test("build mismatch and bad input are refused", async () => {
  const h = await call("POST", "/machines", { body: { machineId: "c1", xuid: "9", build: "v1" } });
  const j = await call("POST", "/machines", { body: { machineId: "c2", xuid: "a", build: "v2" } });
  await call("POST", "/sessions", { token: h.body.token, body: { sessionId: "42", publicSlotsCount: 4 } });
  const r = await call("POST", "/sessions/42/join", { token: j.body.token, body: {} });
  assert.equal(r.status, 409);
  assert.match(r.body.error, /build mismatch/);
  assert.equal((await call("POST", "/machines", { body: { machineId: "zz", xuid: "1" } })).status, 400);
  assert.equal((await call("POST", "/machines", {
    body: { machineId: "c3", xuid: "1", endpoints: [{ kind: "lan", addr: "evil" }] },
  })).status, 400);
  // Registering the same machine again replaces it and closes its sessions.
  const again = await call("POST", "/machines", { body: { machineId: "c1", xuid: "9", build: "v1" } });
  assert.equal(again.status, 201);
  assert.equal((await call("GET", "/sessions/42")).status, 404);
  assert.equal((await call("GET", "/ice", { token: h.body.token })).status, 401);
});
