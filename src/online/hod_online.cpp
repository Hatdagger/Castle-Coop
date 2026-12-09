// Castle Coop online play for Harmony of Despair. See hod_online.h and docs/ONLINE.md.
//
// Guest structures are read and written at explicit offsets in big-endian order. The layouts
// follow the Xbox 360 XDK as documented by Xenia (BSD licence; xenia-canary netplay xnet.h).

#include "hod_online.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>

#include <rex/logging/log_category.h>

#if defined(__ANDROID__)
extern "C" void* SDL_GetAndroidJNIEnv(void);
#endif

namespace castle {

using rex::u16;
using rex::u32;
using rex::u64;
using rex::u8;

namespace {

constexpr u32 kXgiApp = 0xFB;
constexpr u32 kSuccess = 0;
constexpr u32 kFail = 0x80004005;             // X_E_FAIL
constexpr u32 kNoSession = 0x80155206;        // X_ONLINE_E_SESSION_NOT_FOUND
constexpr u32 kSessionFull = 0x80155208;      // X_ONLINE_E_SESSION_FULL
constexpr u32 kSessionFlagHost = 0x01;
constexpr u32 kSessionLiveFlags = 0x02 | 0x04 | 0x08 | 0x10;  // presence, stats, matchmaking, arbitration
constexpr u32 kXnAddrStatus = 0x04 | 0x20 | 0x40 | 0x80;     // static, gateway, DNS, online
constexpr u16 kGamePort = 1000;
constexpr u16 kXeniaPlayerPort = 36000;  // XLiveAPI::GetPlayerPort in the Xenia netplay fork
constexpr u32 kTitleId = 0x58410A7A;
constexpr const char* kBuild = "hod-net1";

u8* G(u32 addr) { return rex::xam::GuestToHost(addr); }
u32 Rd32(u32 addr) {
  const u8* p = G(addr);
  return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
}
u64 Rd64(u32 addr) { return u64(Rd32(addr)) << 32 | Rd32(addr + 4); }
void Put32(u8* p, u32 v) {
  p[0] = u8(v >> 24);
  p[1] = u8(v >> 16);
  p[2] = u8(v >> 8);
  p[3] = u8(v);
}
void Put16(u8* p, u16 v) {
  p[0] = u8(v >> 8);
  p[1] = u8(v);
}
void Put64(u8* p, u64 v) {
  Put32(p, u32(v >> 32));
  Put32(p + 4, u32(v));
}
void Wr32(u32 addr, u32 v) { Put32(G(addr), v); }
void Wr64(u32 addr, u64 v) { Put64(G(addr), v); }

u64 Random64() {
  static std::mt19937_64 rng{std::random_device{}()};
  return rng();
}

/** XPROPERTYTYPEFROMID: the user data type in the top nibble of a property id. */
u8 PropertyType(u32 id) { return u8((id >> 28) & 0xF); }
bool IsEightByteType(u8 type) { return type == 2 || type == 3 || type == 7; }  // INT64, DOUBLE, DATETIME

u64 ParseSessionId(const std::string& hex) { return net::ParseHex64(hex); }

}  // namespace

HodOnline::HodOnline(const OnlineSettings& settings) : settings_(settings) {}

HodOnline::~HodOnline() { Stop(); }

void HodOnline::Start(const std::filesystem::path& user_root, const std::string& profile_name) {
  if (!settings_.enabled.Get()) return;
  if (settings_.lobby.Get().empty()) {
    REXLOG_WARN("online: online.enabled is set but online.lobby is empty, staying offline");
    return;
  }
  // A machine id that survives restarts, so a rejoin keeps the same identity.
  auto id_path = user_root / "castle_online_id.txt";
  {
    std::ifstream in(id_path);
    std::string line;
    if (in && std::getline(in, line)) machine_id_ = net::ParseHex64(line);
  }
  if (!machine_id_) {
    machine_id_ = Random64() | 1;
    std::error_code ec;
    std::filesystem::create_directories(user_root, ec);
    std::ofstream(id_path) << net::Hex64(machine_id_) << "\n";
  }
  // Online XUIDs start with 0x0009; bits 54 and 55 must stay clear.
  xuid_ = 0x0009000000000000ull | (machine_id_ & 0x0000FFFFFFFFFFFFull);
  gamertag_ = settings_.gamertag.Get();
  if ((gamertag_.empty() || gamertag_ == "Player") && !profile_name.empty() && profile_name != "User") {
    gamertag_ = profile_name;
  }
  if (gamertag_.empty()) gamertag_ = "Player";
  gamertag_ = gamertag_.substr(0, 15);

  // online.lobby = xenia: Xenia Netplay's server, game packets go straight to public IPs.
  if (net::XeniaApi::IsXeniaLobby(settings_.lobby.Get())) {
#if defined(__ANDROID__)
    if (!net::AndroidHttpInit(SDL_GetAndroidJNIEnv())) {
      REXLOG_ERROR("online: the Java HTTP helper is missing from the APK, staying offline");
      return;
    }
#endif
    if (StartXenia()) rex::xam::SetNetProvider(this);
    return;
  }

  // online.lobby = lan: find games on the local network by broadcast, with no server.
  const bool lan = settings_.lobby.Get() == "lan" || settings_.lobby.Get().rfind("lan:", 0) == 0;
#if defined(__ANDROID__)
  // The lobby client calls Java's HttpURLConnection; this runs on SDL's Java-created thread.
  if (!lan && !net::AndroidHttpInit(SDL_GetAndroidJNIEnv())) {
    REXLOG_ERROR("online: the Java HTTP helper is missing from the APK, staying offline");
    return;
  }
#endif
  net::EngineConfig cfg;
  cfg.lobby_url = settings_.lobby.Get();
  cfg.title_id = kTitleId;
  cfg.build = kBuild;
  cfg.gamertag = gamertag_;
  cfg.xuid = xuid_;
  cfg.machine_id = machine_id_;
  cfg.transport_port = u16(settings_.udp_port.Get());
  cfg.allow_direct = !settings_.relay_only.Get() || lan;
  cfg.allow_lan = !settings_.relay_only.Get() || lan;
  cfg.log = [](const std::string& s) { REXLOG_INFO("online: {}", s); };
  engine_ = std::make_unique<net::Engine>(cfg);
  std::string error;
  if (!engine_->Start(&error)) {
    REXLOG_ERROR("online: could not go online: {}", error);
    engine_.reset();
    return;
  }
  REXLOG_INFO("online: signed in as {} ({}), address {}", gamertag_, net::Hex64(xuid_),
              net::VipToString(engine_->vip()));
  rex::xam::SetNetProvider(this);
}

bool HodOnline::StartXenia() {
  xenia_ = std::make_unique<net::XeniaApi>(settings_.lobby.Get(), kTitleId);
  auto who = xenia_->Get("whoami", 8000);
  auto who_json = who.Json();
  std::string address = who_json.is_object() ? who_json.value("address", "") : "";
  auto ip = address.empty() ? std::nullopt : net::ResolveIPv4(address);
  if (!who.ok() || !ip) {
    REXLOG_ERROR("online: Xenia Netplay server {} did not answer: {} {}", xenia_->base(), who.status,
                 who.error);
    xenia_.reset();
    return false;
  }
  public_ip_ = *ip;
  // A locally administered MAC from the machine id. The server and other players tell machines
  // apart by it, and XNetXnAddrToInAddr spots our own address with it.
  mac_ = {0x02, 0xCC, u8(machine_id_ >> 24), u8(machine_id_ >> 16), u8(machine_id_ >> 8),
          u8(machine_id_)};
  net::json player = {{"xuid", net::Hex64Upper(xuid_)},
                      {"gamertag", gamertag_},
                      {"machineId", net::Hex64Upper(0xFA00000000000000ull | (machine_id_ & 0xFFFFFFFFFFFFull))},
                      {"hostAddress", net::IpToString(public_ip_)},
                      {"macAddress", net::MacToString(mac_)},
                      {"settings", net::json::object()}};
  auto reg = xenia_->Post("players", player);
  if (!reg.ok()) {
    REXLOG_ERROR("online: registering with the Xenia Netplay server failed: {} {} {}", reg.status,
                 reg.error, reg.body.substr(0, 200));
    xenia_.reset();
    return false;
  }
  u32 port = settings_.udp_port.Get();
#if defined(_WIN32)
  xenia_bind_port_ = port ? u16(port) : kGamePort;
#else
  // Ports below 1024 need root on Linux and are closed to apps on Android.
  xenia_bind_port_ = port ? u16(port) : 41000;
#endif
  xenia_online_ = true;
  REXLOG_INFO("online: signed in to Xenia Netplay ({}) as {} ({}), public address {}", xenia_->base(),
              gamertag_, net::Hex64Upper(xuid_), net::IpToString(public_ip_));
  if (settings_.upnp.Get()) {
    // Other players send to our public IP, port 1000; ask the router to pass that to the game.
    upnp_ = std::make_unique<net::UpnpPortMapper>([](const std::string& m) { REXLOG_INFO("online: {}", m); });
    upnp_->Start(kGamePort, xenia_bind_port_, "Castle Coop");
  } else {
    REXLOG_INFO("online: forward UDP {} on your router to port {} of this machine so other players "
                "can join your games",
                kGamePort, xenia_bind_port_);
  }
  return true;
}

void HodOnline::Stop() {
  if (rex::xam::GetNetProvider() == this) rex::xam::SetNetProvider(nullptr);
  if (xenia_online_) {
    std::lock_guard lock(mutex_);
    for (auto& [obj, s] : sessions_) {
      if (s.online && s.host) xenia_->Request("DELETE", xenia_->Title("/sessions/" + net::Hex64(s.id)), {}, nullptr, 2000);
    }
    sessions_.clear();
    xenia_online_ = false;
  }
  upnp_.reset();
  if (engine_) {
    std::lock_guard lock(mutex_);
    for (auto& [obj, s] : sessions_) {
      if (s.online && s.host) engine_->lobby().Call("DELETE", "/sessions/" + net::Hex64(s.id), nullptr, 2000);
    }
    sessions_.clear();
  }
  if (engine_) engine_->Stop();
  engine_.reset();
}

// ---- identity -----------------------------------------------------------------------------

bool HodOnline::IsOnline() { return xenia_online_ || (engine_ && engine_->running()); }
std::optional<u64> HodOnline::OnlineXuid() { return IsOnline() ? std::optional(xuid_) : std::nullopt; }
std::optional<std::string> HodOnline::Gamertag() {
  return IsOnline() ? std::optional(gamertag_) : std::nullopt;
}

// ---- sockets ------------------------------------------------------------------------------

void HodOnline::PrepareBind(u32, u32& ip, u16& port) {
  if (xenia_online_) {
    if (port == kGamePort) port = xenia_bind_port_;
    return;
  }
  if (IsOnline()) engine_->PrepareBind(ip, port);
}
void HodOnline::OnBound(u32 socket, u16 requested, u16 actual) {
  if (xenia_online_) {
    REXLOG_INFO("online: game socket port {} bound on UDP {}", requested, actual);
    return;
  }
  if (IsOnline()) engine_->OnBound(socket, requested, actual);
}
void HodOnline::OnClosed(u32 socket) {
  if (xenia_online_) return;
  if (IsOnline()) engine_->OnClosed(socket);
}
void HodOnline::TranslateSend(u32& ip, u16& port) {
  if (xenia_online_) {
    // Straight to the peer's public address, as Xenia does. The game always talks to port
    // 1000; when a peer's packets arrive from another port (its router or OS picked one, as on
    // Linux and Android where the game listens on 41000), answer to that port instead.
    if (port == kGamePort) {
      std::lock_guard lock(mutex_);
      auto it = peer_port_.find(ip);
      if (it != peer_port_.end()) port = it->second;
    }
    return;
  }
  if (IsOnline()) engine_->TranslateSend(ip, port);
}
void HodOnline::TranslateRecv(u32& ip, u16& port) {
  if (!IsOnline()) return;
  if (xenia_online_) {
    std::lock_guard lock(mutex_);
    if (ip != net::kLoopback && traced_recv_.insert(ip).second) {
      REXLOG_INFO("online: the game read a datagram from {}:{}", net::IpToString(ip), port);
    }
    if (ip != net::kLoopback && ip != public_ip_ && port != kGamePort) {
      // Remember where this peer really is and show the game the port it expects.
      auto [it, added] = peer_port_.try_emplace(ip, port);
      if (added || it->second != port) {
        it->second = port;
        REXLOG_INFO("online: {} sends from port {}; replies go there", net::IpToString(ip), port);
      }
      port = kGamePort;
    }
    return;
  }
  u32 raw_ip = ip;
  u16 raw_port = port;
  engine_->TranslateRecv(ip, port);
  if (net::Engine::IsVirtual(ip)) {
    std::lock_guard lock(mutex_);
    if (traced_recv_.insert(ip).second) {
      REXLOG_INFO("online: the game read a datagram from {}:{} (loopback port {})", net::IpToString(ip),
                  port, raw_port);
    }
  }
  (void)raw_ip;
}

// ---- XNet ---------------------------------------------------------------------------------

rex::xam::NetXnAddr HodOnline::XnAddrFor(u32 vip) const {
  rex::xam::NetXnAddr a;
  a.ina = 0x0A000000u | (vip & 0xFFFFFF);
  a.ina_online = a.ina;
  a.port_online = kGamePort;
  // A locally administered MAC built from the virtual address, unique per machine.
  a.enet[0] = 0x02;
  a.enet[1] = 0xCA;
  a.enet[2] = 0x57;
  a.enet[3] = u8(vip >> 16);
  a.enet[4] = u8(vip >> 8);
  a.enet[5] = u8(vip);
  Put32(a.online, a.ina);
  return a;
}

void HodOnline::WriteXnAddr(u8* out, const rex::xam::NetXnAddr& a) {
  Put32(out, a.ina);
  Put32(out + 4, a.ina_online);
  Put16(out + 8, a.port_online);
  std::memcpy(out + 10, a.enet, 6);
  std::memcpy(out + 16, a.online, 20);
}

rex::xam::NetXnAddr HodOnline::XeniaXnAddr(u32 ip, const std::array<u8, 6>& mac) const {
  rex::xam::NetXnAddr a;
  a.ina = ip;
  a.ina_online = ip;
  a.port_online = kXeniaPlayerPort;
  std::memcpy(a.enet, mac.data(), 6);
  a.online[16] = 1;  // SGADDR platform type: Xbox 360 (some titles check it)
  return a;
}

rex::xam::NetXnAddr HodOnline::XeniaSessionXnAddr(const net::json& js) const {
  u32 ip = net::ResolveIPv4(js.value("hostAddress", "")).value_or(0);
  auto mac = net::ParseMac(js.value("macAddress", "")).value_or(std::array<u8, 6>{});
  auto a = XeniaXnAddr(ip, mac);
  a.port_online = u16(js.value("port", u32(kXeniaPlayerPort)));
  return a;
}

std::optional<u32> HodOnline::GetTitleXnAddr(rex::xam::NetXnAddr& addr) {
  if (!IsOnline()) return std::nullopt;
  addr = xenia_online_ ? XeniaXnAddr(public_ip_, mac_) : XnAddrFor(engine_->vip());
  return kXnAddrStatus;
}

std::optional<u32> HodOnline::XnAddrToInAddr(const rex::xam::NetXnAddr& addr) {
  if (!IsOnline()) return std::nullopt;
  if (xenia_online_) {
    // Like the fork: our own MAC means loopback, anyone else is reached at their public IP.
    u32 ip = std::memcmp(addr.enet, mac_.data(), 6) == 0 ? net::kLoopback
                                                          : (addr.ina_online ? addr.ina_online : addr.ina);
    REXLOG_INFO("online: XNetXnAddrToInAddr(online {}) -> {}", net::IpToString(addr.ina_online),
                net::IpToString(ip));
    return ip;
  }
  u32 ip = net::Engine::IsVirtual(addr.ina_online) ? addr.ina_online : addr.ina;
  REXLOG_INFO("online: XNetXnAddrToInAddr(ina {}, online {}) -> {}", net::IpToString(addr.ina),
              net::IpToString(addr.ina_online), net::IpToString(ip));
  if (!net::Engine::IsVirtual(ip)) return std::nullopt;
  engine_->Connect(ip);
  return ip;
}

bool HodOnline::InAddrToXnAddr(u32 in_addr, rex::xam::NetXnAddr& addr) {
  if (xenia_online_) {
    if (in_addr == net::kLoopback || in_addr == public_ip_) {
      addr = XeniaXnAddr(public_ip_, mac_);
      return true;
    }
    {
      std::lock_guard lock(mutex_);
      auto it = xn_cache_.find(in_addr);
      if (it != xn_cache_.end()) {
        addr = it->second;
        return true;
      }
    }
    // The server knows which player registered from that address, and their MAC.
    auto r = xenia_->Post("players/find", {{"hostAddress", net::IpToString(in_addr)}});
    auto js = r.Json();
    addr = XeniaXnAddr(in_addr, {});
    if (r.ok() && js.is_object()) {
      if (auto mac = net::ParseMac(js.value("macAddress", ""))) std::memcpy(addr.enet, mac->data(), 6);
      std::lock_guard lock(mutex_);
      xn_cache_[in_addr] = addr;
    }
    REXLOG_INFO("online: XNetInAddrToXnAddr({}) -> player lookup {}", net::IpToString(in_addr), r.status);
    return true;
  }
  if (!IsOnline() || !net::Engine::IsVirtual(in_addr)) return false;
  REXLOG_INFO("online: XNetInAddrToXnAddr({})", net::IpToString(in_addr));
  addr = XnAddrFor(in_addr);
  return true;
}

bool HodOnline::Connect(u32 in_addr) {
  if (xenia_online_) return true;  // Nothing to set up: packets go straight to the address.
  if (!IsOnline() || !net::Engine::IsVirtual(in_addr)) return false;
  engine_->Connect(in_addr);
  return true;
}

std::optional<u32> HodOnline::GetConnectStatus(u32 in_addr) {
  if (xenia_online_) return 2u;  // XNET_CONNECT_STATUS_CONNECTED
  if (!IsOnline() || !net::Engine::IsVirtual(in_addr)) return std::nullopt;
  u32 status = u32(engine_->ConnectStatus(in_addr));
  std::lock_guard lock(mutex_);
  auto [it, added] = connect_status_.try_emplace(in_addr, ~0u);
  if (it->second != status) {
    it->second = status;
    REXLOG_INFO("online: XNetGetConnectStatus({}) = {}", net::IpToString(in_addr), status);
  }
  return status;
}

std::optional<u32> HodOnline::QosListen(u64 kid, const std::vector<u8>& data, u32 flags) {
  if (!IsOnline()) return std::nullopt;
  constexpr u32 kSetData = 0x02;
  if ((flags & kSetData) && xenia_online_) {
    // Xenia's server takes the raw bytes.
    auto r = xenia_->Request("POST", xenia_->Title("/sessions/" + net::Hex64(kid) + "/qos"),
                             std::string(data.begin(), data.end()), "application/octet-stream");
    if (!r.ok()) REXLOG_WARN("online: QoS data upload failed: {} {}", r.status, r.error);
  } else if (flags & kSetData) {
    net::json body = {{"data", net::Base64Encode(data.data(), data.size())}};
    auto r = engine_->lobby().Call("POST", "/sessions/" + net::Hex64(kid) + "/qos", &body);
    if (!r.ok()) REXLOG_WARN("online: QoS data upload failed: {}", r.error);
  }
  return kSuccess;
}

std::optional<rex::xam::INetProvider::QosResult> HodOnline::QosLookup(
    u64 kid, const rex::xam::NetXnAddr& host) {
  if (!IsOnline()) return std::nullopt;
  if (xenia_online_) {
    auto r = xenia_->Get(xenia_->Title("/sessions/" + net::Hex64(kid) + "/qos"));
    REXLOG_INFO("online: XNetQosLookup({}) -> {} ({} bytes)", net::IpToString(host.ina_online), r.status,
                r.body.size());
    if (!r.ok()) return std::nullopt;
    QosResult result;
    result.data.assign(r.body.begin(), r.body.end());
    return result;
  }
  auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(kid) + "/qos");
  REXLOG_INFO("online: XNetQosLookup({}) -> {}", net::IpToString(host.ina), r.status);
  if (!r.ok()) return std::nullopt;
  QosResult result;
  result.data = net::Base64Decode(r.body.value("data", ""));
  for (auto& p : engine_->Peers()) {
    if ((0x0A000000u | p.vip) == host.ina && p.rtt_ms >= 0) result.rtt_ms = u32(p.rtt_ms);
  }
  if (net::Engine::IsVirtual(host.ina)) engine_->Connect(host.ina);
  return result;
}

// ---- XSession -----------------------------------------------------------------------------

std::optional<u32> HodOnline::HandleMessage(u32 app, u32 message, u32 buf, u32 size) {
  if (app != kXgiApp || !IsOnline() || !buf) return std::nullopt;
  auto r = HandleXgi(message, buf);
  if (message >= 0x000B0010) {
    // Session calls are rare; log them so a first run shows what the game does.
    char result[16];
    std::snprintf(result, sizeof(result), r ? "%08X" : "SDK", r ? *r : 0u);
    REXLOG_INFO("online: XGI {:08X} -> {}", message, result);
  }
  return r;
}

std::optional<u32> HodOnline::HandleXgi(u32 message, u32 buf) {
  switch (message) {
    case 0x000B0006:
      CaptureContext(buf);
      return std::nullopt;  // The SDK keeps its own copy too.
    case 0x000B0007:
      CaptureProperty(buf);
      return std::nullopt;
    case 0x000B0010:
      return SessionCreate(buf);
    case 0x000B0011:
      return SessionDelete(buf);
    case 0x000B0012:
      return SessionJoinLeave(buf, true);
    case 0x000B0013:
      return SessionJoinLeave(buf, false);
    case 0x000B0014:
      return SessionStartEnd(buf, true);
    case 0x000B0015:
      return SessionStartEnd(buf, false);
    case 0x000B0016:
    case 0x000B001C:
      return SessionSearch(buf);
    case 0x000B0018:
      return SessionModify(buf);
    case 0x000B001A:
      return SessionArbitration(buf);
    case 0x000B001B:
      return SessionSearchById(buf);
    case 0x000B001D:
      return SessionDetails(buf);
    case 0x000B001E:
      // Host migration is not supported yet: the game ends the session when the host leaves.
      REXLOG_WARN("online: host migration requested, not supported");
      return kFail;
    case 0x000B0025:  // XSessionWriteStats
    case 0x000B0026:  // XSessionFlushStats
      return kSuccess;
    default:
      return std::nullopt;
  }
}

void HodOnline::CaptureContext(u32 buf) {
  if (Rd32(buf) != 0) return;  // user index
  u32 id = Rd32(buf + 16);
  {
    std::lock_guard lock(mutex_);
    properties_[id] = {id, true, Rd32(buf + 20)};
  }
  if (xenia_online_) XeniaPostProperties(0);
}

void HodOnline::CaptureProperty(u32 buf) {
  if (Rd32(buf) != 0) return;
  u32 id = Rd32(buf + 16), size = Rd32(buf + 20), ptr = Rd32(buf + 24);
  u8 type = PropertyType(id);
  if (!ptr || (size != 4 && size != 8) || type == 4 || type == 6) return;  // numbers only
  {
    std::lock_guard lock(mutex_);
    properties_[id] = {id, false, size == 8 ? Rd64(ptr) : Rd32(ptr)};
  }
  if (xenia_online_) XeniaPostProperties(0);
}

namespace {
constexpr u32 kContextGameType = 0x0000800A;
constexpr u32 kContextGameMode = 0x0000800B;
constexpr u32 kPropertyGamerPuid = 0x20008107;
}  // namespace

void HodOnline::XeniaPostProperties(u64 only_session) {
  // Xenia's server lists a session in searches only when it has the game type and game mode
  // contexts and at least one property, and only shows it to searches whose filters match
  // them. Fill in what the game did not set, as zeros (and the gamer PUID, as Xenia does).
  std::vector<std::pair<u64, std::string>> to_send;
  net::json list = net::json::array();
  {
    std::lock_guard lock(mutex_);
    auto all = properties_;
    all.try_emplace(kContextGameType, Property{kContextGameType, true, 0});
    all.try_emplace(kContextGameMode, Property{kContextGameMode, true, 0});
    all.try_emplace(kPropertyGamerPuid, Property{kPropertyGamerPuid, false, xuid_});
    for (auto& [id, p] : all) list.push_back(net::XeniaPropertyToBase64({p.id, p.context, p.value}));
    std::string dump = list.dump();
    for (auto& [obj, sess] : sessions_) {
      if (!sess.online || !sess.host || (only_session && sess.id != only_session)) continue;
      if (sess.props_sent == dump) continue;
      sess.props_sent = dump;
      to_send.emplace_back(sess.id, dump);
    }
  }
  for (auto& [id, body] : to_send) {
    auto r = xenia_->Request("POST", xenia_->Title("/sessions/" + net::Hex64(id) + "/properties"),
                             "{\"properties\":" + body + "}");
    if (!r.ok()) REXLOG_WARN("online: sending session properties failed: {} {}", r.status, r.error);
  }
}

net::json HodOnline::XeniaSessions(const net::json& list) {
  net::json out = net::json::array();
  if (!list.is_array()) return out;
  for (auto& js : list) {
    if (!js.is_object()) continue;
    net::json s = js;
    // Search results carry no contexts or properties; the session's own list has them.
    net::json props = net::json::array();
    auto r = xenia_->Get(xenia_->Title("/sessions/" + js.value("id", "") + "/properties"));
    auto pj = r.Json();
    if (r.ok() && pj.is_object() && pj["properties"].is_array()) {
      for (auto& b : pj["properties"]) {
        if (!b.is_string()) continue;
        if (auto p = net::XeniaPropertyFromBase64(b.get<std::string>())) {
          props.push_back({{"id", p->id}, {"context", p->context}, {"value", net::Hex64(p->value)}});
        }
      }
    }
    s["properties"] = props;
    out.push_back(s);
  }
  return out;
}

net::json HodOnline::PropertiesJson() {
  net::json a = net::json::array();
  for (auto& [id, p] : properties_) {
    a.push_back({{"id", p.id}, {"context", p.context}, {"value", net::Hex64(p.value)}});
  }
  return a;
}

void HodOnline::UpdateInSession() {
  if (!engine_) return;
  bool any = false;
  for (auto& [obj, s] : sessions_) any |= s.online;
  engine_->SetInSession(any);
}

u32 HodOnline::SessionCreate(u32 buf) {
  u32 obj = Rd32(buf), flags = Rd32(buf + 4), pub = Rd32(buf + 8), priv = Rd32(buf + 12);
  u32 info_ptr = Rd32(buf + 20), nonce_ptr = Rd32(buf + 24);
  std::unique_lock lock(mutex_);
  LocalSession s;
  s.flags = flags;
  s.public_slots = pub;
  s.private_slots = priv;
  s.host = (flags & kSessionFlagHost) != 0;
  s.online = (flags & kSessionLiveFlags) != 0;
  s.info.assign(0x3C, 0);
  if (s.host) {
    s.id = (0x80ull << 56) | (Random64() & 0x00FFFFFFFFFFFFFFull);
    s.nonce = Random64();
    Put64(s.info.data(), s.id);
    if (xenia_online_) {
      WriteXnAddr(s.info.data() + 8, XeniaXnAddr(public_ip_, mac_));
    } else {
      s.host_vip = engine_->vip();
      WriteXnAddr(s.info.data() + 8, XnAddrFor(s.host_vip));
    }
    for (int i = 0; i < 16; ++i) s.info[0x2C + i] = u8(Random64());
    if (s.online && xenia_online_) {
      net::json body = {{"xuid", net::Hex64Upper(xuid_)},
                        {"title", "Castlevania Harmony of Despair"},
                        {"mediaId", "00000000"},
                        {"version", "0.0.2.4"},
                        {"sessionId", net::Hex64(s.id)},
                        {"flags", flags},
                        {"publicSlotsCount", pub},
                        {"privateSlotsCount", priv},
                        {"userIndex", 0},
                        {"hostAddress", net::IpToString(public_ip_)},
                        {"macAddress", net::MacToString(mac_)},
                        {"port", kXeniaPlayerPort}};
      auto r = xenia_->Post(xenia_->Title("/sessions"), body);
      if (!r.ok()) {
        REXLOG_ERROR("online: creating the session failed: {} {} {}", r.status, r.error, r.body.substr(0, 200));
        return kFail;
      }
      REXLOG_INFO("online: hosting session {} on Xenia Netplay", net::Hex64(s.id));
    } else if (s.online) {
      net::json body = {{"sessionId", net::Hex64(s.id)},   {"flags", flags},
                        {"publicSlotsCount", pub},          {"privateSlotsCount", priv},
                        {"port", kGamePort},                {"properties", PropertiesJson()}};
      auto r = engine_->lobby().Call("POST", "/sessions", &body);
      if (!r.ok()) {
        REXLOG_ERROR("online: creating the session failed: {} {}", r.status, r.error);
        return kFail;
      }
      REXLOG_INFO("online: hosting session {} (room code {})", net::Hex64(s.id), r.body.value("code", ""));
    }
    if (info_ptr) std::memcpy(G(info_ptr), s.info.data(), 0x3C);
    if (nonce_ptr) Wr64(nonce_ptr, s.nonce);
  } else {
    // Joining: the game passes the XSESSION_INFO it got from a search or an invite.
    if (!info_ptr) return kFail;
    std::memcpy(s.info.data(), G(info_ptr), 0x3C);
    s.id = Rd64(info_ptr);
    s.host_vip = Rd32(info_ptr + 8) & 0xFFFFFF;
    if (nonce_ptr) Wr64(nonce_ptr, 0);
    if (xenia_online_) {
      s.host_vip = 0;
      REXLOG_INFO("online: joining session {} hosted at {}", net::Hex64(s.id),
                  net::IpToString(Rd32(info_ptr + 12)));
    } else {
      if (s.host_vip) engine_->Connect(0x0A000000u | s.host_vip);
      REXLOG_INFO("online: joining session {} hosted at {}", net::Hex64(s.id), net::VipToString(s.host_vip));
    }
  }
  u64 id = s.id;
  bool post_props = xenia_online_ && s.host && s.online;
  sessions_[obj] = std::move(s);
  UpdateInSession();
  if (post_props) {
    lock.unlock();
    XeniaPostProperties(id);
  }
  return kSuccess;
}

u32 HodOnline::SessionDelete(u32 buf) {
  u32 obj = Rd32(buf);
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(obj);
  if (it == sessions_.end()) return kSuccess;
  auto& s = it->second;
  if (s.online && xenia_online_) {
    std::string path = xenia_->Title("/sessions/" + net::Hex64(s.id));
    if (s.host) {
      xenia_->Request("DELETE", path, {}, nullptr, 3000);
    } else {
      xenia_->Post(path + "/leave", {{"xuids", {net::Hex64Upper(xuid_)}}}, 3000);
    }
  } else if (s.online) {
    std::string path = "/sessions/" + net::Hex64(s.id);
    if (s.host) {
      engine_->lobby().Call("DELETE", path, nullptr, 3000);
    } else {
      net::json body = net::json::object();
      engine_->lobby().Call("POST", path + "/leave", &body, 3000);
    }
  }
  sessions_.erase(it);
  UpdateInSession();
  return kSuccess;
}

u32 HodOnline::SessionJoinLeave(u32 buf, bool join) {
  u32 obj = Rd32(buf), count = Rd32(buf + 4), xuids_ptr = Rd32(buf + 8);
  u32 private_ptr = Rd32(buf + 16);
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(obj);
  if (it == sessions_.end()) return kNoSession;
  auto& s = it->second;
  if (!s.online || count == 0 || count > 8) return kSuccess;
  net::json xuids = net::json::array(), priv = net::json::array();
  for (u32 i = 0; i < count; ++i) {
    // Local joins pass user indexes instead of XUIDs; only user 0 exists here.
    u64 x = xuids_ptr ? Rd64(xuids_ptr + i * 8) : xuid_;
    xuids.push_back(xenia_online_ ? net::Hex64Upper(x) : net::Hex64(x));
    priv.push_back(private_ptr ? Rd32(private_ptr + i * 4) != 0 : false);
  }
  net::json body = {{"xuids", xuids}, {"privateSlots", priv}};
  std::string path = "/sessions/" + net::Hex64(s.id) + (join ? "/join" : "/leave");
  net::LobbyResult r;
  if (xenia_online_) {
    if (!join) body.erase("privateSlots");
    auto x = xenia_->Post(xenia_->Title(path), body);
    r.status = x.status;
    r.error = x.error.empty() ? x.body.substr(0, 200) : x.error;
  } else {
    r = engine_->lobby().Call("POST", path, &body);
  }
  if (!r.ok()) {
    REXLOG_WARN("online: session {} failed: {} {}", join ? "join" : "leave", r.status, r.error);
    if (join) return r.status == 409 ? kSessionFull : (r.status == 404 ? kNoSession : kFail);
  }
  return kSuccess;
}

u32 HodOnline::SessionStartEnd(u32 buf, bool start) {
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(Rd32(buf));
  if (it != sessions_.end()) it->second.state = start ? 2 : 3;  // INGAME, REPORTING
  return kSuccess;
}

u32 HodOnline::SessionModify(u32 buf) {
  u32 obj = Rd32(buf), flags = Rd32(buf + 4), pub = Rd32(buf + 8), priv = Rd32(buf + 12);
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(obj);
  if (it == sessions_.end()) return kNoSession;
  auto& s = it->second;
  s.flags = flags;
  s.public_slots = pub;
  s.private_slots = priv;
  if (s.online && s.host) {
    net::json body = {{"flags", flags}, {"publicSlotsCount", pub}, {"privateSlotsCount", priv}};
    if (xenia_online_) {
      xenia_->Post(xenia_->Title("/sessions/" + net::Hex64(s.id) + "/modify"), body);
    } else {
      engine_->lobby().Call("POST", "/sessions/" + net::Hex64(s.id) + "/modify", &body);
    }
  }
  return kSuccess;
}

u32 HodOnline::WriteSearchResults(const net::json& sessions, u32 max_results, u32 buffer,
                                  u32 buffer_size) {
  constexpr u32 kHeader = 8, kResult = 0x5C, kProperty = 0x18, kContext = 8;
  if (!buffer || buffer_size < kHeader) return kFail;
  std::memset(G(buffer), 0, buffer_size);
  u32 n = std::min<u32>(max_results, u32(sessions.size()));
  n = std::min<u32>(n, (buffer_size - kHeader) / kResult);
  Wr32(buffer, n);
  Wr32(buffer + 4, buffer + kHeader);
  u32 extra = buffer + kHeader + n * kResult;  // Contexts and properties go after the results.
  const u32 end = buffer + buffer_size;
  for (u32 i = 0; i < n; ++i) {
    const auto& js = sessions[i];
    u32 r = buffer + kHeader + i * kResult;
    u8* p = G(r);
    Put64(p, ParseSessionId(js.value("id", "")));
    u32 vip = 0;
    if (xenia_online_) {
      WriteXnAddr(p + 8, XeniaSessionXnAddr(js));
    } else {
      const auto& host = js["host"];
      vip = host.is_object() ? host.value("vip", 0u) : 0;
      WriteXnAddr(p + 8, XnAddrFor(vip));
    }
    for (int k = 0; k < 16; ++k) p[0x2C + k] = u8(Random64());
    Put32(p + 0x3C, js.value("openPublicSlotsCount", 0u));
    Put32(p + 0x40, js.value("openPrivateSlotsCount", 0u));
    Put32(p + 0x44, js.value("filledPublicSlotsCount", 0u));
    Put32(p + 0x48, js.value("filledPrivateSlotsCount", 0u));
    std::vector<std::tuple<u32, bool, u64>> ctx, props;
    for (auto& pr : js.value("properties", net::json::array())) {
      if (!pr.is_object()) continue;
      auto e = std::make_tuple(pr.value("id", 0u), pr.value("context", false),
                               net::ParseHex64(pr.value("value", "0")));
      (std::get<1>(e) ? ctx : props).push_back(e);
    }
    if (!ctx.empty() && extra + ctx.size() * kContext <= end) {
      Put32(p + 0x50, u32(ctx.size()));
      Put32(p + 0x58, extra);
      for (auto& [id, c, v] : ctx) {
        Wr32(extra, id);
        Wr32(extra + 4, u32(v));
        extra += kContext;
      }
    }
    extra = (extra + 7) & ~7u;
    if (!props.empty() && extra + props.size() * kProperty <= end) {
      Put32(p + 0x4C, u32(props.size()));
      Put32(p + 0x54, extra);
      for (auto& [id, c, v] : props) {
        u8* q = G(extra);
        Put32(q, id);
        q[8] = PropertyType(id);
        if (IsEightByteType(PropertyType(id))) {
          Put64(q + 16, v);
        } else {
          Put32(q + 16, u32(v));
        }
        extra += kProperty;
      }
    }
    if (vip && engine_) engine_->Connect(0x0A000000u | vip);
  }
  return kSuccess;
}

u32 HodOnline::SessionSearch(u32 buf) {
  u32 num_results = Rd32(buf + 8), size = Rd32(buf + 24), results = Rd32(buf + 28);
  if (xenia_online_) {
    // The game's search contexts and properties become the server's filters, as in Xenia.
    std::map<u32, net::XeniaProperty> filters;
    u32 num_props = Rd32(buf + 12) >> 16, num_ctx = Rd32(buf + 12) & 0xFFFF;
    u32 props_ptr = Rd32(buf + 16), ctx_ptr = Rd32(buf + 20);
    for (u32 i = 0; ctx_ptr && i < num_ctx && i < 64; ++i) {
      u32 id = Rd32(ctx_ptr + i * 8);
      filters[id] = {id, true, Rd32(ctx_ptr + i * 8 + 4)};
    }
    for (u32 i = 0; props_ptr && i < num_props && i < 64; ++i) {
      u32 q = props_ptr + i * 0x18, id = Rd32(q);
      u8 type = G(q + 8)[0];
      if (type == 4 || type == 6) continue;
      filters[id] = {id, false, IsEightByteType(type) ? Rd64(q + 16) : Rd32(q + 16)};
    }
    {
      // Game type and mode are always compared; use ours when the search leaves them out.
      std::lock_guard lock(mutex_);
      for (u32 id : {kContextGameType, kContextGameMode}) {
        auto own = properties_.find(id);
        filters.try_emplace(id, net::XeniaProperty{id, true, own != properties_.end() ? own->second.value : 0});
      }
    }
    net::json f = net::json::array();
    for (auto& [id, p] : filters) f.push_back(net::XeniaPropertyToBase64(p));
    net::json body = {{"searchIndex", Rd32(buf)},     {"resultsCount", num_results},
                      {"numUsers", 1},                {"searcher_xuid", net::Hex64Upper(xuid_)},
                      {"filters", f}};
    auto r = xenia_->Post(xenia_->Title("/sessions/search"), body);
    auto list = r.ok() ? XeniaSessions(r.Json()) : net::json::array();
    if (!r.ok()) REXLOG_WARN("online: session search failed: {} {}", r.status, r.error);
    REXLOG_INFO("online: search found {} session(s)", list.size());
    return WriteSearchResults(list, num_results, results, size);
  }
  auto r = engine_->lobby().Call("GET", std::string("/sessions/search?limit=20&build=") + kBuild);
  if (!r.ok() || !r.body.is_array()) {
    REXLOG_WARN("online: session search failed: {} {}", r.status, r.error);
    return WriteSearchResults(net::json::array(), 0, results, size);
  }
  // Leave out our own sessions.
  net::json list = net::json::array();
  for (auto& s : r.body) {
    if (s["host"].is_object() && s["host"].value("vip", 0u) == engine_->vip()) continue;
    list.push_back(s);
  }
  REXLOG_INFO("online: search found {} session(s)", list.size());
  return WriteSearchResults(list, num_results, results, size);
}

u32 HodOnline::SessionSearchById(u32 buf) {
  u64 id = Rd64(buf + 4);
  u32 size = Rd32(buf + 12), results = Rd32(buf + 16);
  net::json list = net::json::array();
  if (xenia_online_) {
    auto r = xenia_->Get(xenia_->Title("/sessions/" + net::Hex64(id)));
    if (r.ok()) list = XeniaSessions(net::json::array({r.Json()}));
  } else {
    auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(id));
    if (r.ok()) list.push_back(r.body);
  }
  WriteSearchResults(list, 1, results, size);
  return list.empty() ? kNoSession : kSuccess;
}

u32 HodOnline::SessionDetails(u32 buf) {
  u32 obj = Rd32(buf), size = Rd32(buf + 4), out = Rd32(buf + 8);
  constexpr u32 kDetails = 0x80, kMember = 0x10;
  if (!out || size < kDetails) return kFail;
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(obj);
  if (it == sessions_.end()) return kNoSession;
  auto& s = it->second;
  net::json players = net::json::array();
  u32 open_pub = s.public_slots, open_priv = s.private_slots;
  if (s.online) {
    net::json details;
    if (xenia_online_) {
      auto r = xenia_->Get(xenia_->Title("/sessions/" + net::Hex64(s.id) + "/details"));
      if (r.ok()) details = r.Json();
    } else {
      auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(s.id) + "/details");
      if (r.ok()) details = r.body;
    }
    if (details.is_object()) {
      players = details.value("players", net::json::array());
      open_pub = details.value("openPublicSlotsCount", open_pub);
      open_priv = details.value("openPrivateSlotsCount", open_priv);
    }
  }
  std::memset(G(out), 0, kDetails);
  u8* d = G(out);
  Put32(d + 0x00, 0);  // UserIndexHost
  auto ctx = [&](u32 id) { auto p = properties_.find(id); return p != properties_.end() ? u32(p->second.value) : 0u; };
  Put32(d + 0x04, ctx(0x0000800A));  // X_CONTEXT_GAME_TYPE
  Put32(d + 0x08, ctx(0x0000800B));  // X_CONTEXT_GAME_MODE
  Put32(d + 0x0C, s.flags);
  Put32(d + 0x10, s.public_slots);
  Put32(d + 0x14, s.private_slots);
  Put32(d + 0x18, open_pub);
  Put32(d + 0x1C, open_priv);
  u32 room = (size - kDetails) / kMember;
  u32 returned = std::min<u32>(room, u32(players.size()));
  Put32(d + 0x20, u32(players.size()));
  Put32(d + 0x24, returned);
  Put32(d + 0x28, s.state);
  Put64(d + 0x30, s.nonce);
  std::memcpy(d + 0x38, s.info.data(), 0x3C);
  Put32(d + 0x7C, returned ? out + kDetails : 0);
  for (u32 i = 0; i < returned; ++i) {
    u64 xuid = net::ParseHex64(players[i].value("xuid", ""));
    u8* m = G(out + kDetails + i * kMember);
    Put64(m, xuid);
    Put32(m + 8, xuid == xuid_ ? 0 : 0xFE);  // local user 0, or XUSER_INDEX_NONE
    Put32(m + 12, players[i].value("private", false) ? 1 : 0);
  }
  return kSuccess;
}

u32 HodOnline::SessionArbitration(u32 buf) {
  // Ranked arbitration is not used by co-op; report no registrants.
  u32 size = Rd32(buf + 20), results = Rd32(buf + 24);
  if (results && size >= 8) {
    Wr32(results, 0);
    Wr32(results + 4, 0);
  }
  return kSuccess;
}

}  // namespace castle
