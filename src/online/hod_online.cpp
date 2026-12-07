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

void HodOnline::Start(const std::filesystem::path& user_root) {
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
  gamertag_ = settings_.gamertag.Get().substr(0, 15);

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
  cfg.title_id = 0x58410A7A;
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

void HodOnline::Stop() {
  if (rex::xam::GetNetProvider() == this) rex::xam::SetNetProvider(nullptr);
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

bool HodOnline::IsOnline() { return engine_ && engine_->running(); }
std::optional<u64> HodOnline::OnlineXuid() { return IsOnline() ? std::optional(xuid_) : std::nullopt; }
std::optional<std::string> HodOnline::Gamertag() {
  return IsOnline() ? std::optional(gamertag_) : std::nullopt;
}

// ---- sockets ------------------------------------------------------------------------------

void HodOnline::PrepareBind(u32, u32& ip, u16& port) {
  if (IsOnline()) engine_->PrepareBind(ip, port);
}
void HodOnline::OnBound(u32 socket, u16 requested, u16 actual) {
  if (IsOnline()) engine_->OnBound(socket, requested, actual);
}
void HodOnline::OnClosed(u32 socket) {
  if (IsOnline()) engine_->OnClosed(socket);
}
void HodOnline::TranslateSend(u32& ip, u16& port) {
  if (IsOnline()) engine_->TranslateSend(ip, port);
}
void HodOnline::TranslateRecv(u32& ip, u16& port) {
  if (!IsOnline()) return;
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

std::optional<u32> HodOnline::GetTitleXnAddr(rex::xam::NetXnAddr& addr) {
  if (!IsOnline()) return std::nullopt;
  addr = XnAddrFor(engine_->vip());
  return kXnAddrStatus;
}

std::optional<u32> HodOnline::XnAddrToInAddr(const rex::xam::NetXnAddr& addr) {
  if (!IsOnline()) return std::nullopt;
  u32 ip = net::Engine::IsVirtual(addr.ina_online) ? addr.ina_online : addr.ina;
  REXLOG_INFO("online: XNetXnAddrToInAddr(ina {}, online {}) -> {}", net::IpToString(addr.ina),
              net::IpToString(addr.ina_online), net::IpToString(ip));
  if (!net::Engine::IsVirtual(ip)) return std::nullopt;
  engine_->Connect(ip);
  return ip;
}

bool HodOnline::InAddrToXnAddr(u32 in_addr, rex::xam::NetXnAddr& addr) {
  if (!IsOnline() || !net::Engine::IsVirtual(in_addr)) return false;
  REXLOG_INFO("online: XNetInAddrToXnAddr({})", net::IpToString(in_addr));
  addr = XnAddrFor(in_addr);
  return true;
}

bool HodOnline::Connect(u32 in_addr) {
  if (!IsOnline() || !net::Engine::IsVirtual(in_addr)) return false;
  engine_->Connect(in_addr);
  return true;
}

std::optional<u32> HodOnline::GetConnectStatus(u32 in_addr) {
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
  if (flags & kSetData) {
    static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string enc;
    for (size_t i = 0; i < data.size(); i += 3) {
      u32 v = u32(data[i]) << 16 | (i + 1 < data.size() ? u32(data[i + 1]) << 8 : 0) |
              (i + 2 < data.size() ? data[i + 2] : 0);
      enc += b64[(v >> 18) & 63];
      enc += b64[(v >> 12) & 63];
      enc += i + 1 < data.size() ? b64[(v >> 6) & 63] : '=';
      enc += i + 2 < data.size() ? b64[v & 63] : '=';
    }
    net::json body = {{"data", enc}};
    auto r = engine_->lobby().Call("POST", "/sessions/" + net::Hex64(kid) + "/qos", &body);
    if (!r.ok()) REXLOG_WARN("online: QoS data upload failed: {}", r.error);
  }
  return kSuccess;
}

std::optional<rex::xam::INetProvider::QosResult> HodOnline::QosLookup(
    u64 kid, const rex::xam::NetXnAddr& host) {
  if (!IsOnline()) return std::nullopt;
  auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(kid) + "/qos");
  REXLOG_INFO("online: XNetQosLookup({}) -> {}", net::IpToString(host.ina), r.status);
  if (!r.ok()) return std::nullopt;
  QosResult result;
  std::string enc = r.body.value("data", "");
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  u32 bits = 0;
  int n = 0;
  for (char c : enc) {
    int v = val(c);
    if (v < 0) continue;
    bits = (bits << 6) | u32(v);
    n += 6;
    if (n >= 8) {
      n -= 8;
      result.data.push_back(u8(bits >> n));
    }
  }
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
  std::lock_guard lock(mutex_);
  u32 id = Rd32(buf + 16);
  properties_[id] = {id, true, Rd32(buf + 20)};
}

void HodOnline::CaptureProperty(u32 buf) {
  if (Rd32(buf) != 0) return;
  u32 id = Rd32(buf + 16), size = Rd32(buf + 20), ptr = Rd32(buf + 24);
  u8 type = PropertyType(id);
  if (!ptr || (size != 4 && size != 8) || type == 4 || type == 6) return;  // numbers only
  std::lock_guard lock(mutex_);
  properties_[id] = {id, false, size == 8 ? Rd64(ptr) : Rd32(ptr)};
}

net::json HodOnline::PropertiesJson() {
  net::json a = net::json::array();
  for (auto& [id, p] : properties_) {
    a.push_back({{"id", p.id}, {"context", p.context}, {"value", net::Hex64(p.value)}});
  }
  return a;
}

void HodOnline::UpdateInSession() {
  bool any = false;
  for (auto& [obj, s] : sessions_) any |= s.online;
  engine_->SetInSession(any);
}

u32 HodOnline::SessionCreate(u32 buf) {
  u32 obj = Rd32(buf), flags = Rd32(buf + 4), pub = Rd32(buf + 8), priv = Rd32(buf + 12);
  u32 info_ptr = Rd32(buf + 20), nonce_ptr = Rd32(buf + 24);
  std::lock_guard lock(mutex_);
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
    s.host_vip = engine_->vip();
    Put64(s.info.data(), s.id);
    WriteXnAddr(s.info.data() + 8, XnAddrFor(s.host_vip));
    for (int i = 0; i < 16; ++i) s.info[0x2C + i] = u8(Random64());
    if (s.online) {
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
    if (s.host_vip) engine_->Connect(0x0A000000u | s.host_vip);
    REXLOG_INFO("online: joining session {} hosted at {}", net::Hex64(s.id), net::VipToString(s.host_vip));
  }
  sessions_[obj] = std::move(s);
  UpdateInSession();
  return kSuccess;
}

u32 HodOnline::SessionDelete(u32 buf) {
  u32 obj = Rd32(buf);
  std::lock_guard lock(mutex_);
  auto it = sessions_.find(obj);
  if (it == sessions_.end()) return kSuccess;
  auto& s = it->second;
  if (s.online) {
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
    xuids.push_back(net::Hex64(xuids_ptr ? Rd64(xuids_ptr + i * 8) : xuid_));
    priv.push_back(private_ptr ? Rd32(private_ptr + i * 4) != 0 : false);
  }
  net::json body = {{"xuids", xuids}, {"privateSlots", priv}};
  auto r = engine_->lobby().Call("POST", "/sessions/" + net::Hex64(s.id) + (join ? "/join" : "/leave"), &body);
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
    engine_->lobby().Call("POST", "/sessions/" + net::Hex64(s.id) + "/modify", &body);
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
    const auto& host = js["host"];
    u32 vip = host.is_object() ? host.value("vip", 0u) : 0;
    WriteXnAddr(p + 8, XnAddrFor(vip));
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
    if (vip) engine_->Connect(0x0A000000u | vip);
  }
  return kSuccess;
}

u32 HodOnline::SessionSearch(u32 buf) {
  u32 num_results = Rd32(buf + 8), size = Rd32(buf + 24), results = Rd32(buf + 28);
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
  auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(id));
  net::json list = net::json::array();
  if (r.ok()) list.push_back(r.body);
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
    auto r = engine_->lobby().Call("GET", "/sessions/" + net::Hex64(s.id) + "/details");
    if (r.ok()) {
      players = r.body.value("players", net::json::array());
      open_pub = r.body.value("openPublicSlotsCount", open_pub);
      open_priv = r.body.value("openPrivateSlotsCount", open_priv);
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
