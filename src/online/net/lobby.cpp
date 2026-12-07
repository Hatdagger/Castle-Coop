#include "lobby.h"

#include "lan.h"

#include <cstdio>
#include <cstdlib>

namespace castle::net {

std::string VipToString(uint32_t vip) { return IpToString(0x0A000000u | (vip & 0xFFFFFF)); }

std::string Hex64(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

uint64_t ParseHex64(const std::string& s) {
  return s.empty() ? 0 : std::strtoull(s.c_str(), nullptr, 16);
}

static const char* KindName(Endpoint::Kind k) {
  switch (k) {
    case Endpoint::kLan:
      return "lan";
    case Endpoint::kPublic:
      return "public";
    default:
      return "relay";
  }
}

json EndpointsToJson(const std::vector<Endpoint>& eps) {
  json a = json::array();
  for (auto& e : eps) a.push_back({{"kind", KindName(e.kind)}, {"addr", e.addr.str()}});
  return a;
}

std::optional<MachineInfo> MachineInfo::FromJson(const json& j) {
  if (!j.is_object() || !j.contains("vip")) return std::nullopt;
  MachineInfo m;
  m.vip = j.value("vip", 0u);
  m.gamertag = j.value("gamertag", "");
  m.xuid = ParseHex64(j.value("xuid", ""));
  m.machine_id = ParseHex64(j.value("machineId", ""));
  m.build = j.value("build", "");
  if (j.contains("endpoints") && j["endpoints"].is_array()) {
    for (auto& e : j["endpoints"]) {
      auto addr = Addr::Parse(e.value("addr", ""));
      if (!addr) continue;
      std::string k = e.value("kind", "");
      Endpoint::Kind kind = k == "lan" ? Endpoint::kLan : k == "public" ? Endpoint::kPublic : Endpoint::kRelay;
      m.endpoints.push_back({kind, *addr});
    }
  }
  return m;
}

LobbyClient::LobbyClient(std::string base_url, uint32_t title_id)
    : base_(std::move(base_url)), title_id_(title_id) {
  while (!base_.empty() && base_.back() == '/') base_.pop_back();
  if (base_ == "lan" || base_.rfind("lan:", 0) == 0) {
    uint16_t port = base_.size() > 4 ? uint16_t(std::atoi(base_.c_str() + 4)) : 0;
    lan_ = std::make_unique<LanDirectory>(title_id_, port);
  } else {
    http_ = CreateHttpClient();
  }
}

LobbyClient::~LobbyClient() = default;

bool LobbyClient::registered() const {
  std::lock_guard lock(mutex_);
  return !token_.empty();
}

uint32_t LobbyClient::vip() const {
  std::lock_guard lock(mutex_);
  return vip_;
}

LobbyResult LobbyClient::Call(const std::string& method, const std::string& path, const json* body,
                              int timeout_ms) {
  if (lan_) return lan_->Call(method, path, body, timeout_ms);
  char title[9];
  std::snprintf(title, sizeof(title), "%08X", title_id_);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/json"}};
  {
    std::lock_guard lock(mutex_);
    if (!token_.empty()) headers.push_back({"Authorization", "Bearer " + token_});
  }
  auto r = http_->Request(method, base_ + "/v1/title/" + title + path, headers,
                          body ? body->dump() : std::string(), timeout_ms);
  LobbyResult out;
  out.status = r.status;
  out.error = r.error;
  if (!r.body.empty()) {
    out.body = json::parse(r.body, nullptr, false);
    if (out.body.is_discarded()) out.body = json();
  }
  if (!out.ok() && out.error.empty() && out.body.is_object()) out.error = out.body.value("error", "");
  return out;
}

LobbyResult LobbyClient::Register(uint64_t machine_id, const std::string& gamertag, uint64_t xuid,
                                  const std::string& build,
                                  const std::vector<Endpoint>& endpoints) {
  {
    std::lock_guard lock(mutex_);
    token_.clear();
  }
  json body = {{"machineId", Hex64(machine_id)},
               {"gamertag", gamertag.substr(0, 15)},
               {"xuid", Hex64(xuid)},
               {"build", build},
               {"endpoints", EndpointsToJson(endpoints)}};
  auto r = Call("POST", "/machines", &body);
  if (r.ok()) {
    std::lock_guard lock(mutex_);
    token_ = r.body.value("token", "");
    vip_ = r.body.value("vip", 0u);
  }
  return r;
}

LobbyResult LobbyClient::Heartbeat(const std::vector<Endpoint>* endpoints) {
  json body = json::object();
  if (endpoints) body["endpoints"] = EndpointsToJson(*endpoints);
  return Call("POST", "/machines/heartbeat", &body);
}

LobbyResult LobbyClient::Unregister() {
  auto r = Call("DELETE", "/machines", nullptr, 2000);
  std::lock_guard lock(mutex_);
  token_.clear();
  return r;
}

LobbyResult LobbyClient::LookupMachine(uint32_t vip) {
  return Call("GET", "/machines/" + VipToString(vip));
}

LobbyResult LobbyClient::Ice() { return Call("GET", "/ice"); }

}  // namespace castle::net
