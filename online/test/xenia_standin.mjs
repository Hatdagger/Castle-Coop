// A small stand-in for Xenia-WebServices (the Xenia Netplay server), for tests only.
//
// It answers the endpoints Castle Coop's Xenia Netplay mode uses, with the same paths, bodies,
// status codes and checks as the real server (src/infrastructure/presentation/controllers in
// github.com/AdrianCassar/Xenia-WebServices), including the session search rules: matchmaking
// sessions with contexts and properties, not full, game type and game mode equal to the
// search's. State lives in memory.
//
//   node online/test/xenia_standin.mjs [port] [host]     (default 36000, 0.0.0.0)
import http from 'node:http';

const port = Number(process.argv[2] ?? 36000);
const host = process.argv[3] ?? '0.0.0.0';

const players = new Map(); // XUID -> player
const sessions = new Map(); // `${title}/${id}` -> session
const qos = new Map();

const hex = (s, n) => typeof s === 'string' && s.length === n && /^[0-9A-Fa-f]+$/.test(s);
const FLAG_MATCHMAKING = 0x08;
const FLAG_PRESENCE = 0x02;

function parseProperty(b64) {
  const buf = Buffer.from(b64, 'base64');
  if (buf.toString('base64') !== b64) throw new Error('Invalid base64');
  const id = buf.readUInt32LE(0);
  const type = buf.readUInt8(4);
  const data = type === 4 || type === 6 ? buf.subarray(20) : buf.subarray(12);
  return { id, type, b64, value: type === 2 || type === 3 || type === 7 ? data.readBigUInt64BE(0) : data.readUInt32BE(0) };
}

function view(s) {
  return {
    id: s.id,
    flags: s.flags,
    hostAddress: s.hostAddress,
    macAddress: s.macAddress,
    publicSlotsCount: s.publicSlotsCount,
    privateSlotsCount: s.privateSlotsCount,
    openPublicSlotsCount: s.openPublic,
    openPrivateSlotsCount: s.openPrivate,
    filledPublicSlotsCount: s.publicSlotsCount - s.openPublic,
    filledPrivateSlotsCount: s.privateSlotsCount - s.openPrivate,
    port: s.port,
  };
}

function remoteIp(req) {
  return (req.socket.remoteAddress ?? '').replace(/^::ffff:/, '');
}

async function body(req) {
  const chunks = [];
  for await (const c of req) chunks.push(c);
  return Buffer.concat(chunks);
}

function send(res, status, obj) {
  if (obj === undefined) {
    res.writeHead(status, { 'Content-Length': 0 });
    return res.end();
  }
  const text = JSON.stringify(obj);
  res.writeHead(status, { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(text) });
  res.end(text);
}

const log = (...a) => console.log(new Date().toISOString().slice(11, 23), ...a);

http
  .createServer(async (req, res) => {
    const url = new URL(req.url, 'http://x');
    const path = url.pathname.replace(/\/+$/, '');
    const raw = await body(req);
    let json = {};
    if (raw.length && (req.headers['content-type'] ?? '').includes('json')) {
      try {
        json = JSON.parse(raw.toString());
      } catch {
        return send(res, 400, { message: 'bad json' });
      }
    }
    log(req.method, path, raw.length ? raw.toString().slice(0, 300).replace(/\s+/g, ' ') : '');
    try {
      if (req.method === 'GET' && path === '/whoami') return send(res, 200, { address: remoteIp(req) });

      if (req.method === 'POST' && path === '/players') {
        if (!hex(json.xuid, 16) || !hex(json.machineId, 16) || !hex(json.macAddress, 12)) throw new Error('bad player');
        const p = { xuid: json.xuid.toUpperCase(), gamertag: json.gamertag, machineId: json.machineId.toUpperCase(),
          hostAddress: json.hostAddress, macAddress: json.macAddress.toUpperCase(), port: 36000, sessionId: '0'.repeat(16) };
        players.set(p.xuid, p);
        return send(res, 201);
      }
      if (req.method === 'POST' && path === '/players/find') {
        const p = [...players.values()].reverse().find((p) => p.hostAddress === json.hostAddress);
        if (!p) return send(res, 404, { message: 'Player not found.' });
        return send(res, 201, p);
      }

      const m = path.match(/^\/title\/([0-9A-Fa-f]{8})\/sessions(?:\/([^/]+))?(?:\/([a-z]+))?$/);
      if (!m) return send(res, 404, { message: 'no route' });
      const title = m[1].toUpperCase();
      const sid = m[2];
      const op = m[3];
      const key = sid ? `${title}/${sid.toLowerCase()}` : '';
      const s = sid ? sessions.get(key) : undefined;

      if (req.method === 'POST' && !sid) {
        if (!(json.flags & 0x01)) return send(res, 201);  // peers: nothing to store
        if (!players.get((json.xuid ?? '').toUpperCase())) return send(res, 403, { message: 'Player not found' });
        if (!hex(json.sessionId, 16) || !hex(json.macAddress, 12)) throw new Error('bad session');
        sessions.set(`${title}/${json.sessionId.toLowerCase()}`, {
          id: json.sessionId.toLowerCase(), xuid: json.xuid.toUpperCase(), flags: json.flags,
          hostAddress: json.hostAddress, macAddress: json.macAddress.toUpperCase(), port: json.port,
          publicSlotsCount: json.publicSlotsCount, privateSlotsCount: json.privateSlotsCount,
          openPublic: json.publicSlotsCount, openPrivate: json.privateSlotsCount,
          players: new Map(), context: new Map(), properties: [], deleted: false,
        });
        return send(res, 201);
      }
      if (sid === 'search' && req.method === 'POST') {
        const filters = (json.filters ?? []).map(parseProperty);
        const want = (id) => filters.find((f) => f.id === id);
        const out = [...sessions.entries()]
          .filter(([k, x]) => k.startsWith(title + '/') && !x.deleted && x.xuid !== (json.searcher_xuid ?? '').toUpperCase())
          .map(([, x]) => x)
          .filter((x) => x.context.size > 0 && x.properties.length > 0)
          .filter((x) => x.flags & (FLAG_MATCHMAKING | FLAG_PRESENCE))
          .filter((x) => x.publicSlotsCount !== 0 && !(x.openPublic === 0 && x.openPrivate === 0))
          .filter((x) => x.flags & FLAG_MATCHMAKING)
          .filter((x) => !json.numUsers || x.openPublic >= json.numUsers || x.openPrivate >= json.numUsers)
          .filter((x) => {
            if (json.filters === undefined) return true;
            const gm = want(0x800b), gt = want(0x800a);
            if (!gm || !gt || !x.context.has(0x800b) || !x.context.has(0x800a)) return false;
            return x.context.get(0x800b) === gm.value && x.context.get(0x800a) === gt.value;
          })
          .slice(0, json.resultsCount ?? 20)
          .map(view);
        return send(res, 201, out);
      }
      if (!s) return send(res, 404, { message: `Session ${sid} was not found.` });

      if (req.method === 'GET' && !op) return send(res, 200, view(s));
      if (req.method === 'DELETE' && !op) {
        if (s.hostAddress !== remoteIp(req)) return send(res, 200);  // the real server ignores others
        sessions.delete(key);
        return send(res, 200);
      }
      if (req.method === 'GET' && op === 'details')
        return send(res, 200, { ...view(s), players: [...s.players.keys()].map((xuid) => ({ xuid })) });
      if (req.method === 'POST' && op === 'modify') {
        s.flags = json.flags;
        s.openPublic += json.publicSlotsCount - s.publicSlotsCount;
        s.openPrivate += json.privateSlotsCount - s.privateSlotsCount;
        s.publicSlotsCount = json.publicSlotsCount;
        s.privateSlotsCount = json.privateSlotsCount;
        return send(res, 201);
      }
      if (req.method === 'POST' && op === 'join') {
        json.xuids.forEach((x, i) => {
          const xuid = x.toUpperCase();
          if (!hex(xuid, 16)) throw new Error('Invalid Xuid');
          if (s.players.has(xuid)) return;
          const priv = json.privateSlots ? json.privateSlots[i] : false;
          if (priv && s.openPrivate > 0) s.openPrivate--;
          else s.openPublic = Math.max(0, s.openPublic - 1);
          s.players.set(xuid, priv);
        });
        return send(res, 201);
      }
      if (req.method === 'POST' && op === 'leave') {
        for (const x of json.xuids) {
          const xuid = x.toUpperCase();
          if (!s.players.has(xuid)) continue;
          if (s.players.get(xuid)) s.openPrivate++;
          else s.openPublic++;
          s.players.delete(xuid);
        }
        return send(res, 201);
      }
      if (op === 'qos') {
        if (req.method === 'POST') {
          qos.set(key, raw);
          return send(res, 201);
        }
        const q = qos.get(key);
        if (!q) return send(res, 204);
        res.writeHead(200, { 'Content-Length': q.length });
        return res.end(q);
      }
      if (op === 'properties') {
        if (req.method === 'POST') {
          const all = json.properties.map(parseProperty);
          for (const p of all.filter((p) => p.type === 0)) s.context.set(p.id, p.value);
          s.properties = all.filter((p) => p.type !== 0);
          return send(res, 201);
        }
        const ctx = [...s.context.entries()].map(([id, v]) => {
          const b = Buffer.alloc(20);
          b.writeUInt32LE(id, 0);
          b.writeUInt32BE(v, 12);
          return b.toString('base64');
        });
        return send(res, 200, { properties: [...ctx, ...s.properties.map((p) => p.b64)] });
      }
      return send(res, 404, { message: 'no route' });
    } catch (e) {
      log('error', e.message);
      return send(res, 400, { message: e.message });
    }
  })
  .listen(port, host, () => log(`Xenia-WebServices stand-in on ${host}:${port}`));
