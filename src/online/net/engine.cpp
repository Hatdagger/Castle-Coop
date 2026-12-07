#include "engine.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace castle::net {

namespace {

constexpr uint8_t kMagic0 = 'C', kMagic1 = 'C', kVersion = 1;
enum PacketType : uint8_t { kProbe = 1, kProbeAck = 2, kData = 3 };
constexpr size_t kProbeSize = 20;
constexpr size_t kDataHeader = 16;
constexpr size_t kMaxQueued = 64;
constexpr uint64_t kRelayAfterMs = 2500;   // Start TURN when nothing answered this long.
constexpr uint64_t kKeepaliveMs = 5000;
constexpr uint64_t kRouteTimeoutMs = 20000;
constexpr uint64_t kLookupEveryMs = 5000;

void Put16(uint8_t* p, uint16_t v) {
  p[0] = uint8_t(v >> 8);
  p[1] = uint8_t(v);
}
void Put32(uint8_t* p, uint32_t v) {
  Put16(p, uint16_t(v >> 16));
  Put16(p + 2, uint16_t(v));
}
void Put64(uint8_t* p, uint64_t v) {
  Put32(p, uint32_t(v >> 32));
  Put32(p + 4, uint32_t(v));
}
uint16_t Get16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Get32(const uint8_t* p) { return uint32_t(Get16(p)) << 16 | Get16(p + 2); }
uint64_t Get64(const uint8_t* p) { return uint64_t(Get32(p)) << 32 | Get32(p + 4); }

/** Parses "stun:host:port" or "turn:host:port?transport=udp". */
std::optional<Addr> ParseIceUrl(const std::string& url) {
  auto colon = url.find(':');
  if (colon == std::string::npos) return std::nullopt;
  std::string rest = url.substr(colon + 1);
  rest = rest.substr(0, rest.find('?'));
  uint16_t port = 3478;
  auto pc = rest.rfind(':');
  if (pc != std::string::npos) {
    port = uint16_t(std::atoi(rest.c_str() + pc + 1));
    rest = rest.substr(0, pc);
  }
  auto ip = ResolveIPv4(rest);
  if (!ip) return std::nullopt;
  return Addr{*ip, port};
}

const char* RouteName(RouteKind k) {
  switch (k) {
    case RouteKind::kLan:
      return "lan";
    case RouteKind::kDirect:
      return "direct";
    case RouteKind::kRelay:
      return "relay";
    default:
      return "none";
  }
}

}  // namespace

Engine::Engine(EngineConfig config)
    : config_(std::move(config)), lobby_(config_.lobby_url, config_.title_id) {}

Engine::~Engine() { Stop(); }

void Engine::Log(const std::string& s) {
  if (config_.log) config_.log(s);
}

uint64_t Engine::NowMs() const {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

std::vector<Endpoint> Engine::LocalEndpoints() {
  std::vector<Endpoint> eps;
  uint16_t port = transport_.local().port;
  if (config_.allow_lan) {
    for (uint32_t ip : LocalIPv4Addresses()) {
      if (eps.size() >= 4) break;
      eps.push_back({Endpoint::kLan, {ip, port}});
    }
  }
  if (public_addr_) eps.push_back({Endpoint::kPublic, *public_addr_});
  if (relay_addr_) eps.push_back({Endpoint::kRelay, *relay_addr_});
  return eps;
}

bool Engine::Start(std::string* error) {
  if (running_) return true;
  auto fail = [&](const std::string& e) {
    if (error) *error = e;
    Log("start failed: " + e);
    transport_.Close();
    return false;
  };
  if (!transport_.Open(0, config_.transport_port)) {
    return fail("could not open the UDP port " + std::to_string(config_.transport_port));
  }
  std::vector<Endpoint> eps;
  {
    std::lock_guard lock(mutex_);
    eps = LocalEndpoints();
  }
  auto reg = lobby_.Register(config_.machine_id, config_.gamertag, config_.xuid, config_.build, eps);
  if (!reg.ok()) {
    return fail("lobby registration failed: " +
                (reg.error.empty() ? "HTTP " + std::to_string(reg.status) : reg.error));
  }
  Log("registered as " + VipToString(lobby_.vip()) + " (" + config_.gamertag + "), UDP port " +
      std::to_string(transport_.local().port));

  auto ice = lobby_.Ice();
  if (ice.ok()) {
    for (auto& url : ice.body.value("stun", json::array())) {
      if (auto a = ParseIceUrl(url.get<std::string>())) {
        stun_server_ = a;
        break;
      }
    }
    auto& turn = ice.body["turn"];
    if (turn.is_object()) {
      for (auto& url : turn.value("urls", json::array())) {
        auto a = ParseIceUrl(url.get<std::string>());
        if (a) {
          turn_config_ = TurnConfig{*a, turn.value("username", ""), turn.value("credential", "")};
          break;
        }
      }
    }
  } else {
    Log("no STUN/TURN details from the lobby: " + ice.error);
  }
  Log(std::string("STUN ") + (stun_server_ ? stun_server_->str() : "none") + ", TURN " +
      (turn_config_ ? turn_config_->server.str() : "none"));

  running_ = true;
  engine_thread_ = std::thread([this] { EngineLoop(); });
  lobby_thread_ = std::thread([this] { LobbyLoop(); });
  return true;
}

void Engine::Stop() {
  if (!running_.exchange(false)) return;
  lobby_cv_.notify_all();
  if (engine_thread_.joinable()) engine_thread_.join();
  if (lobby_thread_.joinable()) lobby_thread_.join();
  lobby_.Unregister();
  std::lock_guard lock(mutex_);
  ghosts_.clear();
  ghost_by_port_.clear();
  ghost_by_target_.clear();
  peers_.clear();
  transport_.Close();
}

// ---- lobby thread ---------------------------------------------------------------------------

void Engine::QueueLobbyJob(std::function<void()> job) {
  {
    std::lock_guard lock(lobby_mutex_);
    lobby_jobs_.push_back(std::move(job));
  }
  lobby_cv_.notify_all();
}

void Engine::LobbyLoop() {
  uint64_t next_heartbeat = 0;
  int poll_seconds = 2;
  while (running_) {
    std::function<void()> job;
    {
      std::unique_lock lock(lobby_mutex_);
      uint64_t now = NowMs();
      if (lobby_jobs_.empty() && now < next_heartbeat) {
        lobby_cv_.wait_for(lock, std::chrono::milliseconds(std::min<uint64_t>(next_heartbeat - now, 200)));
      }
      if (!lobby_jobs_.empty()) {
        job = std::move(lobby_jobs_.front());
        lobby_jobs_.pop_front();
      }
    }
    if (!running_) break;
    if (job) {
      job();
      continue;
    }
    if (NowMs() < next_heartbeat && !endpoints_changed_) continue;

    std::vector<Endpoint> eps;
    bool send_eps = endpoints_changed_.exchange(false);
    if (send_eps) {
      std::lock_guard lock(mutex_);
      eps = LocalEndpoints();
    }
    auto r = lobby_.Heartbeat(send_eps ? &eps : nullptr);
    if (r.status == 401) {
      Log("lobby token expired, registering again");
      std::lock_guard lock(mutex_);
      eps = LocalEndpoints();
      lobby_.Register(config_.machine_id, config_.gamertag, config_.xuid, config_.build, eps);
    } else if (!r.ok()) {
      if (send_eps) endpoints_changed_ = true;
      Log("heartbeat failed: " + (r.error.empty() ? std::to_string(r.status) : r.error));
    } else {
      poll_seconds = std::max(1, r.body.value("pollSeconds", 30));
      if (in_session_) poll_seconds = std::min(poll_seconds, 2);
      std::lock_guard lock(mutex_);
      for (auto& m : r.body.value("inbox", json::array())) {
        auto info = MachineInfo::FromJson(m);
        if (!info) continue;
        Log("probe request from " + info->gamertag + " (" + VipToString(info->vip) + ")");
        Peer& p = PeerFor(info->vip);
        p.gamertag = info->gamertag;
        AddCandidates(p, *info);
        p.last_lookup_ms = NowMs();
        if (!p.route) p.probe_start_ms = 0;
      }
    }
    next_heartbeat = NowMs() + uint64_t(poll_seconds) * 1000;
  }
}

// ---- engine thread --------------------------------------------------------------------------

void Engine::EngineLoop() {
  std::vector<uint8_t> buf(2048);
  while (running_) {
    std::vector<const UdpSocket*> socks;
    std::vector<Ghost*> owners;
    {
      std::lock_guard lock(mutex_);
      socks.push_back(&transport_);
      owners.push_back(nullptr);
      for (auto& g : ghosts_) {
        socks.push_back(&g->sock);
        owners.push_back(g.get());
      }
    }
    auto ready = UdpSocket::WaitReadable(socks, 10);
    std::lock_guard lock(mutex_);
    for (size_t i : ready) {
      // Ghosts are only removed by Stop, which joins this thread first, so the pointers hold.
      for (int n = 0; n < 64; ++n) {
        Addr from;
        int len = socks[i]->RecvFrom(from, buf);
        if (len <= 0) break;
        std::span<const uint8_t> data(buf.data(), size_t(len));
        if (owners[i]) {
          OnGhostPacket(*owners[i], from, data);
        } else {
          OnTransportPacket(from, data);
        }
      }
    }
    Tick(NowMs());
  }
}

Engine::Ghost* Engine::GhostFor(uint32_t vip, uint16_t vport) {
  auto key = std::make_pair(vip, vport);
  auto it = ghost_by_target_.find(key);
  if (it != ghost_by_target_.end()) return it->second;
  auto g = std::make_unique<Ghost>();
  if (!g->sock.Open(kLoopback, 0)) {
    Log("could not open a loopback socket");
    return nullptr;
  }
  g->vip = vip;
  g->vport = vport;
  Ghost* raw = g.get();
  ghost_by_port_[g->sock.local().port] = raw;
  ghost_by_target_[key] = raw;
  ghosts_.push_back(std::move(g));
  return raw;
}

Engine::Peer& Engine::PeerFor(uint32_t vip) {
  auto [it, inserted] = peers_.try_emplace(vip);
  if (inserted) it->second.vip = vip;
  return it->second;
}

void Engine::AddCandidate(Peer& p, const Path& path, RouteKind kind) {
  for (auto& c : p.candidates) {
    if (c.path == path) {
      if (kind < c.kind) c.kind = kind;
      return;
    }
  }
  if (p.candidates.size() >= 16) return;
  p.candidates.push_back({path, kind});
  if (turn_state_ == TurnState::kAllocated && !path.via_my_relay) TurnPermissions();
}

void Engine::AddCandidates(Peer& p, const MachineInfo& m) {
  for (auto& e : m.endpoints) {
    RouteKind kind = e.kind == Endpoint::kLan      ? RouteKind::kLan
                     : e.kind == Endpoint::kPublic ? RouteKind::kDirect
                                                   : RouteKind::kRelay;
    AddCandidate(p, {e.addr, false}, kind);
  }
}

void Engine::Connect(uint32_t vip) {
  vip &= 0xFFFFFF;
  if (vip == this->vip()) return;
  std::lock_guard lock(mutex_);
  Peer& p = PeerFor(vip);
  if (p.route || p.lookup_pending) return;
  uint64_t now = NowMs();
  if (p.probe_start_ms == 0) p.probe_start_ms = now;
  if (now - p.last_lookup_ms < (p.candidates.empty() ? 2000 : kLookupEveryMs)) return;
  p.lookup_pending = true;
  p.last_lookup_ms = now;
  QueueLobbyJob([this, vip] {
    auto r = lobby_.LookupMachine(vip);
    std::lock_guard lock(mutex_);
    Peer& p = PeerFor(vip);
    p.lookup_pending = false;
    if (!r.ok()) {
      Log("lookup of " + VipToString(vip) + " failed: " + r.error);
      return;
    }
    if (auto info = MachineInfo::FromJson(r.body)) {
      p.gamertag = info->gamertag;
      AddCandidates(p, *info);
    }
  });
}

int Engine::ConnectStatus(uint32_t vip) {
  vip &= 0xFFFFFF;
  if (vip == this->vip()) return 2;
  std::lock_guard lock(mutex_);
  auto it = peers_.find(vip);
  if (it == peers_.end()) return 0;
  if (it->second.route) return 2;
  return it->second.lost ? 3 : 1;
}

std::vector<PeerStatus> Engine::Peers() {
  std::lock_guard lock(mutex_);
  std::vector<PeerStatus> out;
  for (auto& [vip, p] : peers_) {
    PeerStatus s;
    s.vip = vip;
    s.gamertag = p.gamertag;
    if (p.route) {
      s.route = p.route->kind;
      s.route_addr = (p.route->path.via_my_relay ? "via my relay to " : "") + p.route->path.addr.str();
    }
    s.rtt_ms = p.rtt_ms;
    s.packets_in = p.packets_in;
    s.packets_out = p.packets_out;
    out.push_back(s);
  }
  return out;
}

// ---- game socket translation ----------------------------------------------------------------

void Engine::PrepareBind(uint32_t& ip, uint16_t& port) {
  ip = kLoopback;
  port = 0;
}

void Engine::OnBound(intptr_t socket, uint16_t virtual_port, uint16_t actual_port) {
  std::lock_guard lock(mutex_);
  if (virtual_port == 0) virtual_port = actual_port;
  game_port_by_vport_[virtual_port] = actual_port;
  vport_by_game_port_[actual_port] = virtual_port;
  vport_by_socket_[socket] = virtual_port;
  Log("game socket bound: port " + std::to_string(virtual_port) + " -> 127.0.0.1:" +
      std::to_string(actual_port));
}

void Engine::OnClosed(intptr_t socket) {
  std::lock_guard lock(mutex_);
  auto it = vport_by_socket_.find(socket);
  if (it == vport_by_socket_.end()) return;
  auto actual = game_port_by_vport_.find(it->second);
  if (actual != game_port_by_vport_.end()) {
    vport_by_game_port_.erase(actual->second);
    game_port_by_vport_.erase(actual);
  }
  vport_by_socket_.erase(it);
}

bool Engine::TranslateSend(uint32_t& ip, uint16_t& port) {
  if (!running_ || !IsVirtual(ip)) return false;
  uint32_t vip = ip & 0xFFFFFF;
  bool connect = false;
  {
    std::lock_guard lock(mutex_);
    Ghost* g = GhostFor(vip, port);
    if (!g) return false;
    ip = kLoopback;
    port = g->sock.local().port;
    if (vip != lobby_.vip()) {
      auto it = peers_.find(vip);
      connect = it == peers_.end() || (!it->second.route && it->second.candidates.empty());
    }
  }
  if (connect) Connect(vip);
  return true;
}

bool Engine::TranslateRecv(uint32_t& ip, uint16_t& port) {
  if (!running_ || ip != kLoopback) return false;
  std::lock_guard lock(mutex_);
  auto it = ghost_by_port_.find(port);
  if (it == ghost_by_port_.end()) return false;
  ip = 0x0A000000u | it->second->vip;
  port = it->second->vport;
  return true;
}

// ---- packets --------------------------------------------------------------------------------

void Engine::OnGhostPacket(Ghost& g, const Addr& from, std::span<const uint8_t> data) {
  if (from.ip != kLoopback || data.size() > 1400) return;
  auto vp = vport_by_game_port_.find(from.port);
  uint16_t src_port = vp != vport_by_game_port_.end() ? vp->second : from.port;
  uint32_t me = lobby_.vip();
  if (!g.logged_out) {
    g.logged_out = true;
    Log("game sends to " + VipToString(g.vip) + ":" + std::to_string(g.vport) + " from port " +
        std::to_string(src_port) + " (" + std::to_string(data.size()) + " bytes)");
  }
  if (g.vip == me) {
    DeliverToGame(me, src_port, g.vport, data);
    return;
  }
  std::vector<uint8_t> pkt(kDataHeader + data.size());
  pkt[0] = kMagic0;
  pkt[1] = kMagic1;
  pkt[2] = kVersion;
  pkt[3] = kData;
  Put32(&pkt[4], me);
  Put32(&pkt[8], g.vip);
  Put16(&pkt[12], src_port);
  Put16(&pkt[14], g.vport);
  std::memcpy(pkt.data() + kDataHeader, data.data(), data.size());
  SendData(PeerFor(g.vip), std::move(pkt));
}

void Engine::SendData(Peer& p, std::vector<uint8_t> packet) {
  if (!p.route) {
    if (p.queue.size() >= kMaxQueued) p.queue.pop_front();
    p.queue.push_back(std::move(packet));
    if (p.candidates.empty() && !p.lookup_pending) {
      // Resolve outside the lock; Connect takes it again.
      uint32_t vip = p.vip;
      QueueLobbyJob([this, vip] { Connect(vip); });
    }
    return;
  }
  SendPath(p.route->path, packet);
  p.last_tx_ms = NowMs();
  ++p.packets_out;
}

void Engine::SendPath(const Path& path, std::span<const uint8_t> data) {
  if (path.via_my_relay) {
    if (!turn_config_ || turn_state_ != TurnState::kAllocated) return;
    stun::Builder b(stun::kSend, stun::kIndication, stun::NewTxId());
    b.AddXorAddress(stun::kXorPeerAddress, path.addr).AddBytes(stun::kDataAttr, data);
    transport_.SendTo(turn_config_->server, b.bytes());
  } else {
    transport_.SendTo(path.addr, data);
  }
}

void Engine::SendProbe(Peer& p, const Path& path, bool ack, uint64_t echo) {
  uint8_t pkt[kProbeSize];
  pkt[0] = kMagic0;
  pkt[1] = kMagic1;
  pkt[2] = kVersion;
  pkt[3] = ack ? kProbeAck : kProbe;
  Put32(&pkt[4], lobby_.vip());
  Put32(&pkt[8], p.vip);
  Put64(&pkt[12], ack ? echo : NowMs());
  SendPath(path, pkt);
}

void Engine::OnTransportPacket(const Addr& from, std::span<const uint8_t> data) {
  if (turn_config_ && from == turn_config_->server && stun::IsStun(data)) {
    auto m = stun::Parse(data);
    if (!m) return;
    if (m->method == stun::kData && m->cls == stun::kIndication) {
      auto peer = m->XorAddress(stun::kXorPeerAddress);
      auto* d = m->Find(stun::kDataAttr);
      if (peer && d) OnPeerPacket({*peer, true}, d->value);
      return;
    }
    OnStun(*m, from);
    return;
  }
  if (stun::IsStun(data)) {
    if (auto m = stun::Parse(data)) OnStun(*m, from);
    return;
  }
  OnPeerPacket({from, false}, data);
}

void Engine::OnPeerPacket(const Path& path, std::span<const uint8_t> d) {
  if (d.size() < 12 || d[0] != kMagic0 || d[1] != kMagic1 || d[2] != kVersion) return;
  uint32_t src = Get32(&d[4]) & 0xFFFFFF, dst = Get32(&d[8]) & 0xFFFFFF;
  if (dst != lobby_.vip() || src == dst) return;
  uint64_t now = NowMs();
  Peer& p = PeerFor(src);

  RouteKind kind = path.via_my_relay ? RouteKind::kRelay : RouteKind::kDirect;
  for (auto& c : p.candidates) {
    if (c.path == path) kind = c.kind;
  }
  auto set_route = [&](RouteKind k) {
    if (p.route && p.route->kind <= k && p.route->path != path && now - p.last_rx_ms < 3000) return;
    if (!p.route || p.route->path != path) {
      Log("route to " + (p.gamertag.empty() ? VipToString(src) : p.gamertag) + ": " +
          RouteName(k) + " " + (path.via_my_relay ? "via my relay to " : "") + path.addr.str());
    }
    p.route = Candidate{path, k};
    p.lost = false;
    while (!p.queue.empty()) {
      SendPath(path, p.queue.front());
      ++p.packets_out;
      p.queue.pop_front();
    }
  };

  switch (d[3]) {
    case kProbe:
      if (d.size() < kProbeSize) return;
      if (!config_.allow_direct && kind != RouteKind::kRelay) return;
      AddCandidate(p, path, kind);
      SendProbe(p, path, true, Get64(&d[12]));
      if (p.candidates.size() == 1 && !p.lookup_pending && now - p.last_lookup_ms > kLookupEveryMs) {
        uint32_t vip = src;
        QueueLobbyJob([this, vip] { Connect(vip); });
      }
      break;
    case kProbeAck:
      if (d.size() < kProbeSize) return;
      if (!config_.allow_direct && kind != RouteKind::kRelay) return;
      p.rtt_ms = int(now - Get64(&d[12]));
      p.last_rx_ms = now;
      if (!p.route || kind < p.route->kind || p.route->path == path) set_route(kind);
      break;
    case kData:
      if (d.size() < kDataHeader) return;
      p.last_rx_ms = now;
      ++p.packets_in;
      if (!p.route) set_route(kind);
      DeliverToGame(src, Get16(&d[12]), Get16(&d[14]), d.subspan(kDataHeader));
      break;
  }
}

void Engine::DeliverToGame(uint32_t src_vip, uint16_t src_port, uint16_t dst_port,
                           std::span<const uint8_t> payload) {
  auto it = game_port_by_vport_.find(dst_port);
  if (it == game_port_by_vport_.end()) {
    Log("dropped a datagram for port " + std::to_string(dst_port) + ": no game socket there");
    return;
  }
  Ghost* g = GhostFor(src_vip, src_port);
  if (g && !g->logged_in) {
    g->logged_in = true;
    std::string hex;
    for (size_t i = 0; i < payload.size() && i < 64; ++i) {
      static const char* d = "0123456789abcdef";
      hex += d[payload[i] >> 4];
      hex += d[payload[i] & 15];
    }
    Log("game receives from " + VipToString(src_vip) + ":" + std::to_string(src_port) + " on port " +
        std::to_string(dst_port) + " (" + std::to_string(payload.size()) + " bytes: " + hex + ")");
  }
  if (g) g->sock.SendTo({kLoopback, it->second}, payload);
}

void Engine::OnStun(const stun::Message& m, const Addr& from) {
  if (m.method == stun::kBinding && m.cls == stun::kSuccess && m.tx == stun_tx_) {
    auto mapped = m.XorAddress(stun::kXorMappedAddress);
    if (mapped && (!public_addr_ || *public_addr_ != *mapped)) {
      public_addr_ = mapped;
      endpoints_changed_ = true;
      lobby_cv_.notify_all();
      Log("public address " + mapped->str() + " (from " + from.str() + ")");
    }
    return;
  }
  auto it = turn_tx_.find(m.tx);
  if (it == turn_tx_.end()) return;
  PendingTx tx = std::move(it->second);
  turn_tx_.erase(it);

  if (m.cls == stun::kError) {
    int code = m.ErrorCode();
    if ((code == 401 || code == 438) && tx.auth_round < 3 && !m.String(stun::kNonce).empty()) {
      if (!m.String(stun::kRealm).empty()) turn_realm_ = m.String(stun::kRealm);
      turn_nonce_ = m.String(stun::kNonce);
      turn_key_ = stun::LongTermKey(turn_config_->username, turn_realm_, turn_config_->credential);
      if (code == 401 && tx.auth_round > 0) {
        Log("TURN rejected the credentials");
        if (tx.method == stun::kAllocate) turn_state_ = TurnState::kFailed;
        return;
      }
      SendTurnRequest(tx.method, tx.attrs, tx.auth_round + 1);
      return;
    }
    Log("TURN request " + std::to_string(tx.method) + " failed with " + std::to_string(code) +
        " " + m.String(stun::kErrorCode).substr(std::min<size_t>(4, m.String(stun::kErrorCode).size())));
    if (tx.method == stun::kAllocate) turn_state_ = TurnState::kFailed;
    if (tx.method == stun::kRefresh) {
      turn_state_ = TurnState::kNone;
      relay_addr_.reset();
    }
    return;
  }
  if (m.cls != stun::kSuccess) return;
  uint64_t now = NowMs();
  uint32_t lifetime = m.U32(stun::kLifetime).value_or(600);
  if (tx.method == stun::kAllocate) {
    relay_addr_ = m.XorAddress(stun::kXorRelayedAddress);
    if (!relay_addr_) {
      turn_state_ = TurnState::kFailed;
      return;
    }
    turn_state_ = TurnState::kAllocated;
    turn_refresh_at_ms_ = now + lifetime * 500;
    endpoints_changed_ = true;
    lobby_cv_.notify_all();
    Log("relay address " + relay_addr_->str());
    turn_permitted_.clear();
    TurnPermissions();
  } else if (tx.method == stun::kRefresh) {
    turn_refresh_at_ms_ = now + lifetime * 500;
  }
}

void Engine::StartTurn() {
  if (!turn_config_ || turn_state_ != TurnState::kNone) return;
  turn_state_ = TurnState::kAllocating;
  Log("no direct route yet, allocating a TURN relay on " + turn_config_->server.str());
  SendTurnRequest(stun::kAllocate, [](stun::Builder& b) {
    b.AddU32(stun::kRequestedTransport, 17u << 24);  // UDP
    b.AddU32(stun::kLifetime, 600);
  });
}

void Engine::SendTurnRequest(uint16_t method, std::function<void(stun::Builder&)> attrs,
                             int auth_round) {
  auto tx = stun::NewTxId();
  stun::Builder b(method, stun::kRequest, tx);
  attrs(b);
  if (!turn_realm_.empty()) {
    b.AddString(stun::kUsername, turn_config_->username)
        .AddString(stun::kRealm, turn_realm_)
        .AddString(stun::kNonce, turn_nonce_)
        .AddIntegrity(turn_key_);
  }
  b.AddFingerprint();
  transport_.SendTo(turn_config_->server, b.bytes());
  turn_tx_[tx] = PendingTx{method, b.bytes(), NowMs(), 1, auth_round, std::move(attrs)};
}

void Engine::TurnPermissions() {
  if (turn_state_ != TurnState::kAllocated) return;
  std::vector<uint32_t> ips;
  for (auto& [vip, p] : peers_) {
    for (auto& c : p.candidates) {
      if (!c.path.via_my_relay && std::find(ips.begin(), ips.end(), c.path.addr.ip) == ips.end()) {
        ips.push_back(c.path.addr.ip);
      }
    }
  }
  if (ips.empty()) return;
  std::sort(ips.begin(), ips.end());
  if (ips == turn_permitted_ && NowMs() < turn_perm_at_ms_) return;
  turn_permitted_ = ips;
  turn_perm_at_ms_ = NowMs() + 240000;
  if (ips.size() > 12) ips.resize(12);
  SendTurnRequest(stun::kCreatePermission, [ips](stun::Builder& b) {
    for (uint32_t ip : ips) b.AddXorAddress(stun::kXorPeerAddress, {ip, 1});
  });
}

void Engine::Tick(uint64_t now) {
  // STUN: learn the public address, then refresh it every minute to keep the mapping open.
  if (stun_server_ && config_.allow_direct &&
      ((!public_addr_ && now - last_stun_ms_ > 1000) || now - last_stun_ms_ > 60000)) {
    last_stun_ms_ = now;
    stun_tx_ = stun::NewTxId();
    stun::Builder b(stun::kBinding, stun::kRequest, stun_tx_);
    transport_.SendTo(*stun_server_, b.bytes());
  }

  // TURN retransmits and refresh.
  for (auto it = turn_tx_.begin(); it != turn_tx_.end();) {
    auto& tx = it->second;
    if (now - tx.sent_ms > 500u * tx.sends) {
      if (tx.sends >= 6) {
        Log("TURN request " + std::to_string(tx.method) + " timed out");
        if (tx.method == stun::kAllocate) turn_state_ = TurnState::kFailed;
        it = turn_tx_.erase(it);
        continue;
      }
      transport_.SendTo(turn_config_->server, tx.bytes);
      tx.sent_ms = now;
      ++tx.sends;
    }
    ++it;
  }
  if (turn_state_ == TurnState::kAllocated) {
    if (now > turn_refresh_at_ms_) {
      turn_refresh_at_ms_ = now + 60000;
      SendTurnRequest(stun::kRefresh, [](stun::Builder& b) { b.AddU32(stun::kLifetime, 600); });
    }
    if (now > turn_perm_at_ms_) TurnPermissions();
  }

  bool want_relay = false;
  for (auto& [vip, p] : peers_) {
    if (p.route) {
      if (now - p.last_rx_ms > kRouteTimeoutMs) {
        Log("lost the route to " + (p.gamertag.empty() ? VipToString(vip) : p.gamertag));
        p.route.reset();
        p.lost = true;
        p.probe_start_ms = now;
      } else if (now - p.last_tx_ms > kKeepaliveMs) {
        SendProbe(p, p.route->path, false, 0);
        p.last_tx_ms = now;
      }
      continue;
    }
    if (p.probe_start_ms == 0) p.probe_start_ms = now;
    uint64_t age = now - p.probe_start_ms;
    if (age > kRelayAfterMs || !config_.allow_direct) want_relay = true;
    if (p.candidates.empty()) continue;
    uint64_t every = age < 10000 ? 200 : 1000;
    if (now - p.last_probe_ms < every) continue;
    p.last_probe_ms = now;
    for (auto& c : p.candidates) {
      if (c.path.via_my_relay) continue;
      if (config_.allow_direct || c.kind == RouteKind::kRelay) SendProbe(p, c.path, false, 0);
      if (turn_state_ == TurnState::kAllocated && c.kind != RouteKind::kRelay &&
          (age > kRelayAfterMs || !config_.allow_direct)) {
        SendProbe(p, {c.path.addr, true}, false, 0);
      }
    }
    if (age > 3000 && now - p.last_lookup_ms > kLookupEveryMs && !p.lookup_pending) {
      // Their relay address may have appeared since the last lookup.
      p.last_lookup_ms = now;
      p.lookup_pending = true;
      uint32_t v = vip;
      QueueLobbyJob([this, v] {
        auto r = lobby_.LookupMachine(v);
        std::lock_guard lock(mutex_);
        Peer& peer = PeerFor(v);
        peer.lookup_pending = false;
        if (auto info = r.ok() ? MachineInfo::FromJson(r.body) : std::nullopt) AddCandidates(peer, *info);
      });
    }
  }
  if (want_relay) StartTurn();
}

}  // namespace castle::net
