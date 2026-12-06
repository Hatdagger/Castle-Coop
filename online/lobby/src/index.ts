// Castle Coop lobby worker.
//
// The Worker routes /v1/title/<titleId>/... to one Durable Object per title (TitleLobby), which
// keeps machines, sessions and connection requests in its SQLite storage. The session routes
// follow the paths of Xenia WebServices (title/<id>/sessions/...) so that XSession code written
// against that API maps across. See docs/ONLINE.md for the protocol.

import { DurableObject } from "cloudflare:workers";

export interface Env {
  LOBBY: DurableObjectNamespace<TitleLobby>;
  ALLOWED_TITLES: string;
  STUN_URLS: string;
  TURN_KEY_ID: string;
  TURN_KEY_API_TOKEN?: string;
  STATIC_TURN_URLS: string;
  STATIC_TURN_USERNAME: string;
  STATIC_TURN_CREDENTIAL: string;
}

const MACHINE_TTL_MS = 90_000; // A machine that misses heartbeats for this long is dropped.
const HEARTBEAT_SECONDS = 30; // Idle heartbeat interval handed to clients.
const FAST_POLL_SECONDS = 2; // Interval while a machine hosts or joins a session.
const INBOX_TTL_MS = 30_000;
const TURN_TTL_SECONDS = 4 * 3600;
const MAX_SESSIONS_PER_MACHINE = 4;
const MAX_BODY_BYTES = 16 * 1024;
const CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // No 0/O or 1/I.

export class HttpError extends Error {
  constructor(public status: number, message: string) {
    super(message);
  }
}

function json(data: unknown, status = 200): Response {
  return new Response(JSON.stringify(data), {
    status,
    headers: { "content-type": "application/json; charset=utf-8" },
  });
}

function vipToString(vip: number): string {
  return `10.${(vip >>> 16) & 255}.${(vip >>> 8) & 255}.${vip & 255}`;
}

function parseVip(s: string): number {
  const m = /^10\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(s);
  if (m) {
    const [a, b, c] = [m[1], m[2], m[3]].map(Number);
    if (a < 256 && b < 256 && c < 256) return (a << 16) | (b << 8) | c;
  }
  if (/^\d+$/.test(s)) return Number(s);
  throw new HttpError(400, "bad virtual address");
}

function randomHex(bytes: number): string {
  const b = crypto.getRandomValues(new Uint8Array(bytes));
  return [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
}

function hex64(v: unknown, field: string): string {
  if (typeof v !== "string" || !/^[0-9a-fA-F]{1,16}$/.test(v)) {
    throw new HttpError(400, `${field} must be a hex string of up to 16 digits`);
  }
  return v.toLowerCase().padStart(16, "0");
}

function int(v: unknown, field: string, min: number, max: number): number {
  const n = typeof v === "string" && /^\d+$/.test(v) ? Number(v) : v;
  if (typeof n !== "number" || !Number.isInteger(n) || n < min || n > max) {
    throw new HttpError(400, `${field} must be an integer in [${min}, ${max}]`);
  }
  return n;
}

function str(v: unknown, field: string, max: number, fallback?: string): string {
  if (v === undefined && fallback !== undefined) return fallback;
  if (typeof v !== "string" || v.length > max) {
    throw new HttpError(400, `${field} must be a string of up to ${max} characters`);
  }
  return v;
}

type EndpointKind = "lan" | "public" | "relay";
interface Endpoint {
  kind: EndpointKind;
  addr: string; // "a.b.c.d:port"
}

function endpoints(v: unknown): Endpoint[] {
  if (v === undefined) return [];
  if (!Array.isArray(v) || v.length > 8) throw new HttpError(400, "endpoints must be a list of up to 8");
  return v.map((e) => {
    const kind = e?.kind;
    const addr = e?.addr;
    if (kind !== "lan" && kind !== "public" && kind !== "relay") throw new HttpError(400, "bad endpoint kind");
    if (typeof addr !== "string" || !/^\d{1,3}(\.\d{1,3}){3}:\d{1,5}$/.test(addr)) {
      throw new HttpError(400, "endpoint addr must be ipv4:port");
    }
    return { kind, addr };
  });
}

async function readJson(req: Request): Promise<any> {
  const text = await req.text();
  if (text.length > MAX_BODY_BYTES) throw new HttpError(413, "body too large");
  if (!text) return {};
  try {
    return JSON.parse(text);
  } catch {
    throw new HttpError(400, "body is not JSON");
  }
}

export default {
  async fetch(req: Request, env: Env): Promise<Response> {
    try {
      const url = new URL(req.url);
      if (url.pathname === "/" || url.pathname === "/v1/health") {
        return json({ service: "castle-coop-lobby", ok: true });
      }
      const m = /^\/v1\/title\/([0-9A-Fa-f]{8})(\/.*)$/.exec(url.pathname);
      if (!m) throw new HttpError(404, "not found");
      const titleId = m[1].toUpperCase();
      const allowed = env.ALLOWED_TITLES.split(",").map((t) => t.trim().toUpperCase());
      if (!allowed.includes(titleId)) throw new HttpError(403, "title not served here");

      const stub = env.LOBBY.get(env.LOBBY.idFromName(titleId));
      const headers = new Headers(req.headers);
      headers.set("x-castle-client-ip", req.headers.get("cf-connecting-ip") ?? "127.0.0.1");
      headers.set("x-castle-path", m[2]);
      return await stub.fetch(new Request(req.url, { method: req.method, headers, body: req.body }));
    } catch (e) {
      if (e instanceof HttpError) return json({ error: e.message }, e.status);
      console.error(e);
      return json({ error: "internal error" }, 500);
    }
  },
} satisfies ExportedHandler<Env>;

interface MachineRow {
  vip: number;
  machine_id: string;
  token: string;
  gamertag: string;
  xuid: string;
  build: string;
  observed_ip: string;
  endpoints: string;
  updated: number;
  [key: string]: SqlStorageValue;
}

interface SessionRow {
  id: string;
  host_vip: number;
  flags: number;
  public_slots: number;
  private_slots: number;
  port: number;
  build: string;
  code: string;
  properties: string;
  created: number;
  [key: string]: SqlStorageValue;
}

export class TitleLobby extends DurableObject<Env> {
  private sql: SqlStorage;

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    this.sql = ctx.storage.sql;
    this.sql.exec(`
      CREATE TABLE IF NOT EXISTS machines (
        vip INTEGER PRIMARY KEY, machine_id TEXT NOT NULL UNIQUE, token TEXT NOT NULL UNIQUE,
        gamertag TEXT NOT NULL, xuid TEXT NOT NULL, build TEXT NOT NULL, observed_ip TEXT NOT NULL,
        endpoints TEXT NOT NULL, updated INTEGER NOT NULL);
      CREATE TABLE IF NOT EXISTS sessions (
        id TEXT PRIMARY KEY, host_vip INTEGER NOT NULL, flags INTEGER NOT NULL,
        public_slots INTEGER NOT NULL, private_slots INTEGER NOT NULL, port INTEGER NOT NULL,
        build TEXT NOT NULL, code TEXT NOT NULL UNIQUE, properties TEXT NOT NULL, created INTEGER NOT NULL);
      CREATE TABLE IF NOT EXISTS members (
        session_id TEXT NOT NULL, xuid TEXT NOT NULL, vip INTEGER NOT NULL, private INTEGER NOT NULL,
        PRIMARY KEY (session_id, xuid));
      CREATE TABLE IF NOT EXISTS qos (
        session_id TEXT PRIMARY KEY, data TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS inbox (
        target INTEGER NOT NULL, source INTEGER NOT NULL, created INTEGER NOT NULL,
        PRIMARY KEY (target, source));
    `);
  }

  async fetch(req: Request): Promise<Response> {
    try {
      return await this.route(req);
    } catch (e) {
      if (e instanceof HttpError) return json({ error: e.message }, e.status);
      console.error(e);
      return json({ error: "internal error" }, 500);
    }
  }

  private async route(req: Request): Promise<Response> {
    const path = req.headers.get("x-castle-path") ?? "/";
    const ip = req.headers.get("x-castle-client-ip") ?? "127.0.0.1";
    const url = new URL(req.url);
    const method = req.method;
    let m: RegExpExecArray | null;

    if (path === "/machines" && method === "POST") return this.register(await readJson(req), ip);
    if (path === "/machines" && method === "DELETE") {
      this.dropMachine(this.auth(req).vip);
      return json({ ok: true });
    }
    if (path === "/machines/heartbeat" && method === "POST") {
      return this.heartbeat(this.auth(req), await readJson(req), ip);
    }
    if ((m = /^\/machines\/([0-9.]+)$/.exec(path)) && method === "GET") {
      return this.lookupMachine(this.auth(req), parseVip(m[1]));
    }
    if (path === "/ice" && method === "GET") {
      const me = this.auth(req);
      return json(await this.iceServers(me));
    }
    if (path === "/sessions" && method === "POST") {
      return this.createSession(this.auth(req), await readJson(req));
    }
    if (path === "/sessions/search" && method === "GET") return this.search(url.searchParams);
    if ((m = /^\/codes\/([A-Za-z0-9]{6})$/.exec(path)) && method === "GET") {
      const row = this.sql
        .exec<SessionRow>("SELECT * FROM sessions WHERE code = ?", m[1].toUpperCase())
        .toArray()[0];
      if (!row) throw new HttpError(404, "no session with that code");
      return json(this.sessionDetails(row));
    }
    if ((m = /^\/sessions\/([0-9A-Fa-f]{1,16})(\/[a-z]+)?$/.exec(path))) {
      const id = hex64(m[1], "sessionId");
      const action = m[2] ?? "";
      const session = this.sql.exec<SessionRow>("SELECT * FROM sessions WHERE id = ?", id).toArray()[0];
      if (!session) throw new HttpError(404, `session ${id} not found`);
      if (method === "GET" && (action === "" || action === "/details")) {
        return json(this.sessionDetails(session));
      }
      const me = this.auth(req);
      if (method === "GET" && action === "/peers") return this.peers(me, session);
      if (method === "GET" && action === "/qos") {
        const row = this.sql.exec<{ data: string }>("SELECT data FROM qos WHERE session_id = ?", id).toArray()[0];
        return json({ data: row?.data ?? "" });
      }
      if (method === "POST" && action === "/qos") return this.setQos(me, session, await readJson(req));
      if (method === "POST" && action === "/join") return this.join(me, session, await readJson(req));
      if (method === "POST" && action === "/leave") return this.leave(me, session, await readJson(req));
      if (method === "POST" && action === "/modify") return this.modify(me, session, await readJson(req));
      if (method === "POST" && action === "/properties") {
        return this.setProperties(me, session, await readJson(req));
      }
      if (method === "DELETE" && action === "") {
        if (session.host_vip !== me.vip) throw new HttpError(403, "only the host can delete a session");
        this.deleteSession(id);
        return json({ ok: true });
      }
    }
    throw new HttpError(404, "not found");
  }

  // ---- machines ---------------------------------------------------------------------------

  private auth(req: Request): MachineRow {
    const h = req.headers.get("authorization") ?? "";
    const token = h.startsWith("Bearer ") ? h.slice(7) : "";
    if (!token) throw new HttpError(401, "missing token");
    const row = this.sql.exec<MachineRow>("SELECT * FROM machines WHERE token = ?", token).toArray()[0];
    if (!row) throw new HttpError(401, "unknown or expired token, register again");
    return row;
  }

  private register(body: any, ip: string): Response {
    const machineId = hex64(body.machineId, "machineId");
    const gamertag = str(body.gamertag, "gamertag", 15, "Player");
    const xuid = hex64(body.xuid, "xuid");
    const build = str(body.build, "build", 64, "");
    const eps = endpoints(body.endpoints);
    const now = Date.now();
    this.prune(now);

    // Registering again (a restart) replaces the old record and leaves its sessions.
    const old = this.sql
      .exec<MachineRow>("SELECT * FROM machines WHERE machine_id = ?", machineId)
      .toArray()[0];
    if (old) this.dropMachine(old.vip);

    let vip = 0;
    for (let i = 0; i < 32 && !vip; i++) {
      const candidate = crypto.getRandomValues(new Uint32Array(1))[0] & 0xffffff;
      const last = candidate & 255;
      if (last === 0 || last === 255 || candidate >>> 8 === 0) continue;
      const taken = this.sql.exec("SELECT 1 FROM machines WHERE vip = ?", candidate).toArray().length;
      if (!taken) vip = candidate;
    }
    if (!vip) throw new HttpError(503, "could not assign an address");
    const token = randomHex(24);
    this.sql.exec(
      "INSERT INTO machines VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
      vip, machineId, token, gamertag, xuid, build, ip, JSON.stringify(eps), now,
    );
    this.ensureAlarm();
    return json(
      {
        vip,
        virtualIp: vipToString(vip),
        token,
        observedIp: ip,
        heartbeatSeconds: HEARTBEAT_SECONDS,
      },
      201,
    );
  }

  private heartbeat(me: MachineRow, body: any, ip: string): Response {
    const now = Date.now();
    const eps = body.endpoints !== undefined ? JSON.stringify(endpoints(body.endpoints)) : me.endpoints;
    this.sql.exec(
      "UPDATE machines SET updated = ?, endpoints = ?, observed_ip = ? WHERE vip = ?",
      now, eps, ip, me.vip,
    );
    this.sql.exec("DELETE FROM inbox WHERE created < ?", now - INBOX_TTL_MS);
    const inbox = this.sql
      .exec<{ source: number }>("SELECT source FROM inbox WHERE target = ?", me.vip)
      .toArray()
      .map((r) => this.machineInfo(r.source))
      .filter((x) => x !== null);
    this.sql.exec("DELETE FROM inbox WHERE target = ?", me.vip);
    const inSession = this.sql
      .exec("SELECT 1 FROM members WHERE vip = ? UNION SELECT 1 FROM sessions WHERE host_vip = ?", me.vip, me.vip)
      .toArray().length > 0;
    return json({
      inbox,
      observedIp: ip,
      pollSeconds: inSession || inbox.length ? FAST_POLL_SECONDS : HEARTBEAT_SECONDS,
    });
  }

  private machineInfo(vip: number) {
    const row = this.sql.exec<MachineRow>("SELECT * FROM machines WHERE vip = ?", vip).toArray()[0];
    if (!row) return null;
    return {
      vip: row.vip,
      virtualIp: vipToString(row.vip),
      machineId: row.machine_id,
      gamertag: row.gamertag,
      xuid: row.xuid,
      build: row.build,
      endpoints: JSON.parse(row.endpoints) as Endpoint[],
    };
  }

  private lookupMachine(me: MachineRow, vip: number): Response {
    const info = this.machineInfo(vip);
    if (!info) throw new HttpError(404, "machine not found");
    if (vip !== me.vip) {
      // Ask the other machine to probe us too: both sides must send for UDP hole punching.
      this.sql.exec(
        "INSERT OR REPLACE INTO inbox VALUES (?, ?, ?)", vip, me.vip, Date.now(),
      );
    }
    return json(info);
  }

  private dropMachine(vip: number) {
    for (const s of this.sql.exec<{ id: string }>("SELECT id FROM sessions WHERE host_vip = ?", vip).toArray()) {
      this.deleteSession(s.id);
    }
    this.sql.exec("DELETE FROM members WHERE vip = ?", vip);
    this.sql.exec("DELETE FROM inbox WHERE target = ? OR source = ?", vip, vip);
    this.sql.exec("DELETE FROM machines WHERE vip = ?", vip);
  }

  private prune(now: number) {
    const stale = this.sql
      .exec<{ vip: number }>("SELECT vip FROM machines WHERE updated < ?", now - MACHINE_TTL_MS)
      .toArray();
    for (const r of stale) this.dropMachine(r.vip);
    this.sql.exec("DELETE FROM inbox WHERE created < ?", now - INBOX_TTL_MS);
  }

  private ensureAlarm() {
    this.ctx.storage.getAlarm().then((a) => {
      if (a === null) this.ctx.storage.setAlarm(Date.now() + MACHINE_TTL_MS);
    });
  }

  async alarm() {
    this.prune(Date.now());
    const left = this.sql.exec("SELECT 1 FROM machines LIMIT 1").toArray().length;
    if (left) await this.ctx.storage.setAlarm(Date.now() + MACHINE_TTL_MS);
  }

  // ---- relay credentials ------------------------------------------------------------------

  private turnCache = new Map<number, { expires: number; turn: unknown }>();

  private async iceServers(me: MachineRow) {
    const stun = this.env.STUN_URLS.split(",").map((s) => s.trim()).filter(Boolean);
    const cached = this.turnCache.get(me.vip);
    if (cached && cached.expires > Date.now() + 600_000) return { stun, turn: cached.turn };

    let turn: unknown = null;
    if (this.env.TURN_KEY_ID && this.env.TURN_KEY_API_TOKEN) {
      const r = await fetch(
        `https://rtc.live.cloudflare.com/v1/turn/keys/${this.env.TURN_KEY_ID}/credentials/generate-ice-servers`,
        {
          method: "POST",
          headers: {
            authorization: `Bearer ${this.env.TURN_KEY_API_TOKEN}`,
            "content-type": "application/json",
          },
          body: JSON.stringify({ ttl: TURN_TTL_SECONDS }),
        },
      );
      if (!r.ok) throw new HttpError(502, `TURN credential request failed (${r.status})`);
      const data: any = await r.json();
      const servers: any[] = Array.isArray(data.iceServers) ? data.iceServers : [data.iceServers];
      const withCreds = servers.find((s) => s && s.username);
      if (withCreds) {
        const urls = (Array.isArray(withCreds.urls) ? withCreds.urls : [withCreds.urls]) as string[];
        turn = {
          // The client speaks TURN over UDP only.
          urls: urls.filter((u) => u.startsWith("turn:") && !u.includes("transport=tcp")),
          username: withCreds.username,
          credential: withCreds.credential,
          ttl: TURN_TTL_SECONDS,
        };
      }
    } else if (this.env.STATIC_TURN_URLS) {
      turn = {
        urls: this.env.STATIC_TURN_URLS.split(",").map((s) => s.trim()),
        username: this.env.STATIC_TURN_USERNAME,
        credential: this.env.STATIC_TURN_CREDENTIAL,
        ttl: TURN_TTL_SECONDS,
      };
    }
    if (turn) this.turnCache.set(me.vip, { expires: Date.now() + TURN_TTL_SECONDS * 1000, turn });
    return { stun, turn };
  }

  // ---- sessions ---------------------------------------------------------------------------

  private newCode(): string {
    for (;;) {
      const b = crypto.getRandomValues(new Uint8Array(6));
      const code = [...b].map((x) => CODE_ALPHABET[x % CODE_ALPHABET.length]).join("");
      if (!this.sql.exec("SELECT 1 FROM sessions WHERE code = ?", code).toArray().length) return code;
    }
  }

  private createSession(me: MachineRow, body: any): Response {
    const id = hex64(body.sessionId, "sessionId");
    const flags = int(body.flags ?? 0, "flags", 0, 0xffffffff);
    const pub = int(body.publicSlotsCount ?? 0, "publicSlotsCount", 0, 32);
    const priv = int(body.privateSlotsCount ?? 0, "privateSlotsCount", 0, 32);
    const port = int(body.port ?? 1000, "port", 0, 65535);
    const props = body.properties === undefined ? [] : body.properties;
    if (!Array.isArray(props) || JSON.stringify(props).length > 4096) {
      throw new HttpError(400, "properties must be a list");
    }
    const existing = this.sql.exec<SessionRow>("SELECT * FROM sessions WHERE id = ?", id).toArray()[0];
    if (existing) {
      if (existing.host_vip !== me.vip) throw new HttpError(409, "session id taken");
      return json(this.sessionDetails(existing), 200);
    }
    const hosted = this.sql.exec("SELECT 1 FROM sessions WHERE host_vip = ?", me.vip).toArray().length;
    if (hosted >= MAX_SESSIONS_PER_MACHINE) throw new HttpError(429, "too many sessions");
    this.sql.exec(
      "INSERT INTO sessions VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
      id, me.vip, flags, pub, priv, port, me.build, this.newCode(), JSON.stringify(props), Date.now(),
    );
    const row = this.sql.exec<SessionRow>("SELECT * FROM sessions WHERE id = ?", id).toArray()[0];
    return json(this.sessionDetails(row), 201);
  }

  private sessionDetails(s: SessionRow) {
    const members = this.sql
      .exec<{ xuid: string; vip: number; private: number }>(
        "SELECT xuid, vip, private FROM members WHERE session_id = ? ORDER BY rowid", s.id,
      )
      .toArray();
    const filledPrivate = members.filter((m) => m.private).length;
    const filledPublic = members.length - filledPrivate;
    return {
      id: s.id,
      sessionId: s.id,
      code: s.code,
      flags: s.flags,
      build: s.build,
      port: s.port,
      host: this.machineInfo(s.host_vip),
      publicSlotsCount: s.public_slots,
      privateSlotsCount: s.private_slots,
      openPublicSlotsCount: Math.max(0, s.public_slots - filledPublic),
      openPrivateSlotsCount: Math.max(0, s.private_slots - filledPrivate),
      filledPublicSlotsCount: filledPublic,
      filledPrivateSlotsCount: filledPrivate,
      players: members.map((m) => ({ xuid: m.xuid, virtualIp: vipToString(m.vip), private: !!m.private })),
      properties: JSON.parse(s.properties),
      created: s.created,
    };
  }

  private search(q: URLSearchParams): Response {
    this.prune(Date.now());
    const limit = q.has("limit") ? int(q.get("limit"), "limit", 1, 50) : 20;
    const build = q.get("build");
    const rows = this.sql
      .exec<SessionRow>("SELECT * FROM sessions ORDER BY created DESC LIMIT 200")
      .toArray()
      .filter((s) => build === null || s.build === build)
      .map((s) => this.sessionDetails(s))
      .filter((d) => d.openPublicSlotsCount > 0)
      .slice(0, limit);
    return json(rows);
  }

  private isMember(vip: number, s: SessionRow) {
    return (
      s.host_vip === vip ||
      this.sql.exec("SELECT 1 FROM members WHERE session_id = ? AND vip = ?", s.id, vip).toArray().length > 0
    );
  }

  private join(me: MachineRow, s: SessionRow, body: any): Response {
    const xuids: unknown[] = Array.isArray(body.xuids) ? body.xuids : [me.xuid];
    const priv: unknown[] = Array.isArray(body.privateSlots) ? body.privateSlots : [];
    if (xuids.length === 0 || xuids.length > 8) throw new HttpError(400, "xuids must hold 1 to 8 entries");
    if (me.vip !== s.host_vip && s.build !== me.build) {
      throw new HttpError(409, `build mismatch: session ${s.build}, you ${me.build}`);
    }
    const details = this.sessionDetails(s);
    let openPub = details.openPublicSlotsCount;
    let openPriv = details.openPrivateSlotsCount;
    const insert: [string, number][] = [];
    xuids.forEach((x, i) => {
      const xuid = hex64(x, "xuid");
      const already = this.sql.exec("SELECT 1 FROM members WHERE session_id = ? AND xuid = ?", s.id, xuid).toArray();
      if (already.length) return;
      let p = priv[i] === true ? 1 : 0;
      if (p && openPriv <= 0) p = 0;
      if (p) openPriv--;
      else if (openPub-- <= 0) throw new HttpError(409, "session is full");
      insert.push([xuid, p]);
    });
    for (const [xuid, p] of insert) {
      this.sql.exec("INSERT INTO members VALUES (?, ?, ?, ?)", s.id, xuid, me.vip, p);
    }
    // Everyone already in the session should start probing the newcomer.
    for (const m of this.memberVips(s)) {
      if (m !== me.vip) this.sql.exec("INSERT OR REPLACE INTO inbox VALUES (?, ?, ?)", m, me.vip, Date.now());
    }
    return json(this.sessionDetails(s), 201);
  }

  private memberVips(s: SessionRow): number[] {
    const v = new Set<number>([s.host_vip]);
    for (const r of this.sql.exec<{ vip: number }>("SELECT vip FROM members WHERE session_id = ?", s.id)) v.add(r.vip);
    return [...v];
  }

  private leave(me: MachineRow, s: SessionRow, body: any): Response {
    const xuids: unknown[] = Array.isArray(body.xuids) ? body.xuids : [];
    if (xuids.length === 0) {
      this.sql.exec("DELETE FROM members WHERE session_id = ? AND vip = ?", s.id, me.vip);
    } else {
      for (const x of xuids) {
        const xuid = hex64(x, "xuid");
        // The host removes anyone (XSessionLeaveRemote); others only remove their own users.
        if (s.host_vip === me.vip) {
          this.sql.exec("DELETE FROM members WHERE session_id = ? AND xuid = ?", s.id, xuid);
        } else {
          this.sql.exec("DELETE FROM members WHERE session_id = ? AND xuid = ? AND vip = ?", s.id, xuid, me.vip);
        }
      }
    }
    return json(this.sessionDetails(s));
  }

  private modify(me: MachineRow, s: SessionRow, body: any): Response {
    if (s.host_vip !== me.vip) throw new HttpError(403, "only the host can modify a session");
    const flags = body.flags === undefined ? s.flags : int(body.flags, "flags", 0, 0xffffffff);
    const pub = body.publicSlotsCount === undefined ? s.public_slots : int(body.publicSlotsCount, "publicSlotsCount", 0, 32);
    const priv = body.privateSlotsCount === undefined ? s.private_slots : int(body.privateSlotsCount, "privateSlotsCount", 0, 32);
    this.sql.exec(
      "UPDATE sessions SET flags = ?, public_slots = ?, private_slots = ? WHERE id = ?", flags, pub, priv, s.id,
    );
    const row = this.sql.exec<SessionRow>("SELECT * FROM sessions WHERE id = ?", s.id).toArray()[0];
    return json(this.sessionDetails(row));
  }

  private setProperties(me: MachineRow, s: SessionRow, body: any): Response {
    if (s.host_vip !== me.vip) throw new HttpError(403, "only the host can set properties");
    const props = body.properties;
    if (!Array.isArray(props) || JSON.stringify(props).length > 4096) {
      throw new HttpError(400, "properties must be a list");
    }
    this.sql.exec("UPDATE sessions SET properties = ? WHERE id = ?", JSON.stringify(props), s.id);
    return json({ ok: true });
  }

  /** XNetQosListen data: a small blob searchers read before joining, base64 encoded. */
  private setQos(me: MachineRow, s: SessionRow, body: any): Response {
    if (s.host_vip !== me.vip) throw new HttpError(403, "only the host can set QoS data");
    const data = str(body.data, "data", 2048);
    if (!/^[A-Za-z0-9+/]*={0,2}$/.test(data)) throw new HttpError(400, "data must be base64");
    this.sql.exec("INSERT OR REPLACE INTO qos VALUES (?, ?)", s.id, data);
    return json({ ok: true });
  }

  private peers(me: MachineRow, s: SessionRow): Response {
    if (!this.isMember(me.vip, s)) throw new HttpError(403, "not in this session");
    return json(this.memberVips(s).map((v) => this.machineInfo(v)).filter((x) => x !== null));
  }

  private deleteSession(id: string) {
    this.sql.exec("DELETE FROM qos WHERE session_id = ?", id);
    this.sql.exec("DELETE FROM members WHERE session_id = ?", id);
    this.sql.exec("DELETE FROM sessions WHERE id = ?", id);
  }
}
