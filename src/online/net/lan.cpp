#include "lan.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace castle::net {

namespace {

constexpr char kMagic[] = "CCLAN1\n";
constexpr size_t kMagicLen = sizeof(kMagic) - 1;
constexpr uint64_t kRemoteTimeoutMs = 10000;

LobbyResult Ok(json body, int status = 200) {
  LobbyResult r;
  r.status = status;
  r.body = std::move(body);
  return r;
}

LobbyResult Err(int status, const std::string& error) {
  LobbyResult r;
  r.status = status;
  r.error = error;
  r.body = {{"error", error}};
  return r;
}

/** A stable virtual address for a machine id, 10.x.y.z with x.y.z never all 0 or all 255. */
uint32_t VipFor(uint64_t machine_id) {
  uint64_t h = machine_id * 0x9E3779B97F4A7C15ull;
  h ^= h >> 29;
  uint32_t vip = uint32_t(h >> 40) & 0xFFFFFF;
  if (vip == 0 || vip == 0xFFFFFF || (vip & 0xFF) == 0 || (vip & 0xFF) == 0xFF) vip ^= 0x000101;
  return vip;
}

std::vector<std::string> SplitPath(const std::string& path) {
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < path.size()) {
    if (path[i] == '/') {
      ++i;
      continue;
    }
    size_t j = path.find('/', i);
    if (j == std::string::npos) j = path.size();
    parts.push_back(path.substr(i, j - i));
    i = j;
  }
  return parts;
}

std::string QueryValue(const std::string& query, const std::string& key) {
  size_t i = 0;
  while (i < query.size()) {
    size_t amp = query.find('&', i);
    if (amp == std::string::npos) amp = query.size();
    std::string kv = query.substr(i, amp - i);
    size_t eq = kv.find('=');
    if (eq != std::string::npos && kv.substr(0, eq) == key) return kv.substr(eq + 1);
    i = amp + 1;
  }
  return {};
}

}  // namespace

LanDirectory::LanDirectory(uint32_t title_id, uint16_t port)
    : title_id_(title_id), port_(port ? port : kLanDefaultPort) {
  char buf[9];
  std::snprintf(buf, sizeof(buf), "%08X", title_id_);
  title_hex_ = buf;
}

LanDirectory::~LanDirectory() {
  {
    std::lock_guard lock(mutex_);
    if (registered_) Broadcast({{"t", "bye"}, {"title", title_hex_}, {"from", Hex64(machine_id_)}});
    running_ = false;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

uint64_t LanDirectory::NowMs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

bool LanDirectory::EnsureOpen(std::string* error) {
  if (sock_.is_open()) return true;
  if (!sock_.OpenBroadcast(port_)) {
    if (error) *error = "could not open the LAN discovery port " + std::to_string(port_);
    return false;
  }
  running_ = true;
  thread_ = std::thread([this] { Loop(); });
  return true;
}

json LanDirectory::SelfJson() const {
  json m = self_;
  m["vip"] = vip_;
  m["virtualIp"] = VipToString(vip_);
  return m;
}

json LanDirectory::Details(const Session& s) const {
  uint32_t filled_priv = 0;
  for (auto& m : s.members) filled_priv += m.priv ? 1 : 0;
  uint32_t filled_pub = uint32_t(s.members.size()) - filled_priv;
  json players = json::array();
  for (auto& m : s.members) {
    players.push_back({{"xuid", m.xuid}, {"virtualIp", VipToString(m.vip)}, {"vip", m.vip}, {"private", m.priv}});
  }
  return {{"id", s.id},
          {"sessionId", s.id},
          {"code", ""},
          {"flags", s.flags},
          {"build", s.build},
          {"port", s.port},
          {"host", SelfJson()},
          {"publicSlotsCount", s.public_slots},
          {"privateSlotsCount", s.private_slots},
          {"openPublicSlotsCount", s.public_slots > filled_pub ? s.public_slots - filled_pub : 0},
          {"openPrivateSlotsCount", s.private_slots > filled_priv ? s.private_slots - filled_priv : 0},
          {"filledPublicSlotsCount", filled_pub},
          {"filledPrivateSlotsCount", filled_priv},
          {"players", players},
          {"properties", s.properties},
          {"lan", true}};
}

void LanDirectory::Broadcast(const json& msg) {
  if (!sock_.is_open()) return;
  std::string text = kMagic + msg.dump();
  std::span<const uint8_t> data(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  sock_.SendTo({0xFFFFFFFFu, port_}, data);
  for (uint32_t b : LocalBroadcastAddresses()) sock_.SendTo({b, port_}, data);
}

void LanDirectory::Announce() {
  if (!registered_) return;
  json sessions = json::array();
  for (auto& [id, s] : sessions_) {
    json d = Details(s);
    d.erase("host");  // The receiver fills it in from "machine".
    d["qos"] = s.qos;
    sessions.push_back(std::move(d));
  }
  Broadcast({{"t", "ann"}, {"title", title_hex_}, {"machine", SelfJson()}, {"sessions", sessions}});
}

void LanDirectory::Prune(uint64_t now) {
  for (auto it = remotes_.begin(); it != remotes_.end();) {
    if (now - it->second.last_seen_ms > kRemoteTimeoutMs) {
      it = remotes_.erase(it);
    } else {
      ++it;
    }
  }
}

void LanDirectory::Loop() {
  std::vector<uint8_t> buf(65536);
  uint64_t next_announce = 0;
  while (true) {
    {
      std::unique_lock lock(mutex_);
      if (!running_) break;
      uint64_t now = NowMs();
      if (announce_now_ || now >= next_announce) {
        announce_now_ = false;
        Announce();
        Prune(now);
        // Faster while hosting, so searches see new sessions quickly.
        next_announce = now + (sessions_.empty() ? 3000 : 1000);
      }
    }
    const UdpSocket* socks[] = {&sock_};
    if (UdpSocket::WaitReadable(socks, 100).empty()) continue;
    while (true) {
      Addr from;
      int n = sock_.RecvFrom(from, buf);
      if (n <= 0) break;
      if (size_t(n) <= kMagicLen || std::memcmp(buf.data(), kMagic, kMagicLen) != 0) continue;
      json msg = json::parse(buf.begin() + kMagicLen, buf.begin() + n, nullptr, false);
      if (!msg.is_object() || msg.value("title", "") != title_hex_) continue;
      std::lock_guard lock(mutex_);
      OnMessage(msg);
    }
  }
}

void LanDirectory::OnMessage(const json& msg) {
  std::string type = msg.value("t", "");
  std::string me = Hex64(machine_id_);
  if (type == "ann") {
    const json& m = msg["machine"];
    if (!m.is_object()) return;
    std::string id = m.value("machineId", "");
    if (id.empty() || id == me) return;
    if (m.value("vip", 0u) == vip_ && registered_) {
      // Two machine ids hashed to one address; vanishingly rare, but say so.
      std::fprintf(stderr, "castle_net: LAN address clash with machine %s\n", id.c_str());
    }
    Remote& r = remotes_[id];
    r.machine = m;
    r.last_seen_ms = NowMs();
    r.sessions.clear();
    for (auto& s : msg.value("sessions", json::array())) {
      if (!s.is_object()) continue;
      json d = s;
      d["host"] = m;
      // Introduce the other members of a session we are in, so the engine probes them.
      bool mine = false;
      for (auto& p : d.value("players", json::array())) mine |= p.value("vip", 0u) == vip_;
      if (mine && registered_) {
        std::set<uint32_t> vips = {m.value("vip", 0u)};
        for (auto& p : d.value("players", json::array())) vips.insert(p.value("vip", 0u));
        for (uint32_t v : vips) {
          if (v == vip_ || v == 0) continue;
          for (auto& [rid, rem] : remotes_) {
            if (rem.machine.value("vip", 0u) == v && introduced_.insert(v).second) {
              inbox_.push_back(rem.machine);
            }
          }
        }
      }
      r.sessions.push_back(std::move(d));
    }
  } else if (type == "query") {
    // Someone is searching: answer now rather than at the next timed announcement.
    if (registered_ && msg.value("from", "") != me) Announce();
  } else if (type == "bye") {
    remotes_.erase(msg.value("from", ""));
  } else if (type == "req") {
    if (msg.value("to", "") != me || !registered_) return;
    const json& who = msg["from"];
    if (!who.is_object()) return;
    std::string sid = msg.value("sid", "");
    std::string op = msg.value("op", "");
    LobbyResult r;
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
      r = Err(404, "no such session");
    } else if (op == "join" || op == "leave") {
      r = ApplyJoinLeave(it->second, who, op == "join", msg.value("body", json::object()));
    } else if (op == "get") {
      json d = Details(it->second);
      d["qos"] = it->second.qos;
      r = Ok(d);
    } else {
      r = Err(400, "unknown request");
    }
    Broadcast({{"t", "resp"},
               {"title", title_hex_},
               {"to", who.value("machineId", "")},
               {"rid", msg.value("rid", 0ull)},
               {"status", r.status},
               {"body", r.body}});
  } else if (type == "resp") {
    if (msg.value("to", "") != me) return;
    auto it = pending_.find(msg.value("rid", 0ull));
    if (it == pending_.end() || it->second.done) return;
    it->second.done = true;
    it->second.status = msg.value("status", 0);
    it->second.body = msg.value("body", json());
    cv_.notify_all();
  }
}

LobbyResult LanDirectory::ApplyJoinLeave(Session& s, const json& who, bool join, const json& body) {
  uint32_t who_vip = who.value("vip", 0u);
  json xuids = body.value("xuids", json::array());
  json priv = body.value("privateSlots", json::array());
  if (join) {
    if (xuids.empty() || xuids.size() > 8) return Err(400, "xuids must hold 1 to 8 entries");
    std::string build = who.value("build", "");
    if (who_vip != vip_ && build != s.build) {
      return Err(409, "build mismatch: session " + s.build + ", you " + build);
    }
    json d = Details(s);
    int open_pub = d.value("openPublicSlotsCount", 0), open_priv = d.value("openPrivateSlotsCount", 0);
    std::vector<Member> add;
    for (size_t i = 0; i < xuids.size(); ++i) {
      std::string x = xuids[i].is_string() ? xuids[i].get<std::string>() : "";
      if (x.empty()) continue;
      bool already = std::any_of(s.members.begin(), s.members.end(), [&](auto& m) { return m.xuid == x; });
      if (already) continue;
      bool p = i < priv.size() && priv[i].is_boolean() && priv[i].get<bool>();
      if (p && open_priv <= 0) p = false;
      if (p) {
        --open_priv;
      } else if (open_pub-- <= 0) {
        return Err(409, "session is full");
      }
      add.push_back({x, who_vip, p});
    }
    s.members.insert(s.members.end(), add.begin(), add.end());
    if (who_vip != vip_ && introduced_.insert(who_vip).second) {
      inbox_.push_back(who);  // The host probes the newcomer.
    }
  } else {
    bool host = who_vip == vip_;
    auto drop = [&](const Member& m) {
      if (xuids.empty()) return m.vip == who_vip;
      bool listed = std::any_of(xuids.begin(), xuids.end(), [&](auto& x) { return x.is_string() && x.template get<std::string>() == m.xuid; });
      return listed && (host || m.vip == who_vip);
    };
    s.members.erase(std::remove_if(s.members.begin(), s.members.end(), drop), s.members.end());
    introduced_.erase(who_vip);
  }
  announce_now_ = true;
  return Ok(Details(s), join ? 201 : 200);
}

const json* LanDirectory::FindRemoteSession(const std::string& id, std::string* host_machine) const {
  for (auto& [mid, r] : remotes_) {
    for (auto& s : r.sessions) {
      if (s.value("id", "") == id) {
        if (host_machine) *host_machine = mid;
        return &s;
      }
    }
  }
  return nullptr;
}

LobbyResult LanDirectory::RemoteRequest(std::unique_lock<std::mutex>& lock,
                                        const std::string& host_machine, const std::string& op,
                                        const std::string& session_id, const json& body,
                                        int timeout_ms) {
  uint64_t rid = next_request_++;
  pending_[rid] = {};
  json req = {{"t", "req"}, {"title", title_hex_}, {"to", host_machine}, {"from", SelfJson()},
              {"rid", rid},  {"op", op},           {"sid", session_id},   {"body", body}};
  auto deadline = std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 5000);
  LobbyResult out = Err(0, "the host did not answer");
  // Broadcasts can be dropped, so send again until the host answers.
  while (running_ && std::chrono::steady_clock::now() < deadline) {
    Broadcast(req);
    cv_.wait_for(lock, std::chrono::milliseconds(300), [&] { return pending_[rid].done || !running_; });
    Pending& p = pending_[rid];
    if (p.done) {
      out = Ok(p.body, p.status);
      if (!out.ok()) out.error = p.body.is_object() ? p.body.value("error", "") : "";
      break;
    }
  }
  pending_.erase(rid);
  return out;
}

LobbyResult LanDirectory::Call(const std::string& method, const std::string& full_path,
                               const json* body, int timeout_ms) {
  std::unique_lock lock(mutex_);
  std::string path = full_path, query;
  if (size_t q = path.find('?'); q != std::string::npos) {
    query = path.substr(q + 1);
    path.resize(q);
  }
  auto parts = SplitPath(path);
  const json empty = json::object();
  const json& b = body ? *body : empty;

  if (parts.empty()) return Err(404, "not found");

  if (parts[0] == "machines") {
    if (parts.size() == 1 && method == "POST") {
      std::string error;
      if (!EnsureOpen(&error)) return Err(0, error);
      machine_id_ = ParseHex64(b.value("machineId", ""));
      vip_ = VipFor(machine_id_);
      self_ = {{"machineId", Hex64(machine_id_)},
               {"gamertag", b.value("gamertag", "Player")},
               {"xuid", b.value("xuid", "")},
               {"build", b.value("build", "")},
               {"endpoints", b.value("endpoints", json::array())}};
      registered_ = true;
      announce_now_ = true;
      return Ok({{"token", "lan"}, {"vip", vip_}, {"virtualIp", VipToString(vip_)}, {"pollSeconds", 2}}, 201);
    }
    if (parts.size() == 1 && method == "DELETE") {
      if (registered_) Broadcast({{"t", "bye"}, {"title", title_hex_}, {"from", Hex64(machine_id_)}});
      registered_ = false;
      sessions_.clear();
      return Ok({{"ok", true}});
    }
    if (!registered_) return Err(401, "not registered");
    if (parts.size() == 2 && parts[1] == "heartbeat" && method == "POST") {
      if (b.contains("endpoints")) {
        self_["endpoints"] = b["endpoints"];
        announce_now_ = true;
      }
      json inbox = json::array();
      for (auto& m : inbox_) inbox.push_back(m);
      inbox_.clear();
      return Ok({{"pollSeconds", 2}, {"inbox", inbox}});
    }
    if (parts.size() == 2 && method == "GET") {
      auto addr = Addr::Parse(parts[1] + ":1");
      uint32_t vip = addr ? addr->ip & 0xFFFFFF : 0;
      for (auto& [id, r] : remotes_) {
        if (r.machine.value("vip", 0u) == vip) return Ok(r.machine);
      }
      return Err(404, "no machine with that address on the LAN");
    }
    return Err(404, "not found");
  }

  if (!registered_) return Err(401, "not registered");

  if (parts[0] == "ice" && method == "GET") {
    return Ok({{"stun", json::array()}, {"turn", nullptr}});
  }

  if (parts[0] == "codes") return Err(404, "room codes are not used on the LAN");

  if (parts[0] != "sessions") return Err(404, "not found");

  if (parts.size() == 1 && method == "POST") {
    Session s;
    s.id = b.value("sessionId", "");
    if (s.id.empty()) return Err(400, "sessionId is required");
    s.flags = b.value("flags", 0u);
    s.public_slots = b.value("publicSlotsCount", 0u);
    s.private_slots = b.value("privateSlotsCount", 0u);
    s.port = b.value("port", 0u);
    s.build = self_.value("build", "");
    if (b.contains("properties") && b["properties"].is_array()) s.properties = b["properties"];
    auto& stored = sessions_[s.id] = std::move(s);
    announce_now_ = true;
    return Ok(Details(stored), 201);
  }

  if (parts.size() == 2 && parts[1] == "search" && method == "GET") {
    // Ask hosts to announce now and listen for a moment, so the list is current.
    Broadcast({{"t", "query"}, {"title", title_hex_}, {"from", Hex64(machine_id_)}});
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    while (running_ && cv_.wait_until(lock, until) != std::cv_status::timeout) {
    }
    Prune(NowMs());
    std::string build = QueryValue(query, "build");
    int limit = 20;
    if (auto l = QueryValue(query, "limit"); !l.empty()) limit = std::clamp(std::atoi(l.c_str()), 1, 50);
    json list = json::array();
    for (auto& [id, r] : remotes_) {
      for (auto& s : r.sessions) {
        if (!build.empty() && s.value("build", "") != build) continue;
        if (s.value("openPublicSlotsCount", 0) <= 0) continue;
        json d = s;
        d.erase("qos");
        list.push_back(std::move(d));
        if (int(list.size()) >= limit) break;
      }
    }
    return Ok(list);
  }

  std::string sid = parts[1];
  std::string action = parts.size() > 2 ? parts[2] : "";
  auto local = sessions_.find(sid);
  std::string host_machine;
  const json* remote = local == sessions_.end() ? FindRemoteSession(sid, &host_machine) : nullptr;
  if (local == sessions_.end() && !remote) return Err(404, "no such session");

  if (method == "GET" && (action.empty() || action == "details" || action == "qos")) {
    json d;
    if (local != sessions_.end()) {
      d = Details(local->second);
      d["qos"] = local->second.qos;
    } else {
      // Ask the host for the current state; fall back to its last announcement.
      json cached = *remote;
      auto r = RemoteRequest(lock, host_machine, "get", sid, json::object(),
                             std::min(timeout_ms > 0 ? timeout_ms : 1000, 1000));
      d = r.ok() && r.body.is_object() ? r.body : cached;
      d["host"] = cached["host"];
    }
    if (action == "qos") return Ok({{"data", d.value("qos", "")}});
    d.erase("qos");
    return Ok(d);
  }
  if (local != sessions_.end()) {
    Session& s = local->second;
    if (method == "DELETE" && action.empty()) {
      sessions_.erase(local);
      announce_now_ = true;
      return Ok({{"ok", true}});
    }
    if (method == "POST" && (action == "join" || action == "leave")) {
      return ApplyJoinLeave(s, SelfJson(), action == "join", b);
    }
    if (method == "POST" && action == "modify") {
      s.flags = b.value("flags", s.flags);
      s.public_slots = b.value("publicSlotsCount", s.public_slots);
      s.private_slots = b.value("privateSlotsCount", s.private_slots);
      announce_now_ = true;
      return Ok(Details(s));
    }
    if (method == "POST" && action == "properties") {
      if (b.contains("properties") && b["properties"].is_array()) s.properties = b["properties"];
      announce_now_ = true;
      return Ok({{"ok", true}});
    }
    if (method == "POST" && action == "qos") {
      s.qos = b.value("data", "");
      if (s.qos.size() > 2048) s.qos.resize(2048);
      announce_now_ = true;
      return Ok({{"ok", true}});
    }
    return Err(404, "not found");
  }

  // A session another machine hosts: only joining and leaving go to the host.
  if (method != "POST" || (action != "join" && action != "leave")) {
    return Err(403, "only the host can change a session");
  }
  return RemoteRequest(lock, host_machine, action, sid, b, timeout_ms);
}

}  // namespace castle::net
