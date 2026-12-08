// Castle Coop netplay: client for the lobby worker in online/lobby.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.h"
#include "udp.h"

namespace castle::net {

using json = nlohmann::json;

struct LobbyResult {
  int status = 0;  // HTTP status, 0 when the lobby was unreachable.
  json body;
  std::string error;
  bool ok() const { return status >= 200 && status < 300; }
};

struct Endpoint {
  enum Kind { kLan, kPublic, kRelay } kind;
  Addr addr;
};

struct MachineInfo {
  uint32_t vip = 0;
  std::string gamertag;
  uint64_t xuid = 0;
  uint64_t machine_id = 0;
  std::string build;
  std::vector<Endpoint> endpoints;
  static std::optional<MachineInfo> FromJson(const json& j);
};

std::string VipToString(uint32_t vip);
std::string Hex64(uint64_t v);
uint64_t ParseHex64(const std::string& s);

class LanDirectory;

class LobbyClient {
 public:
  /**
   * base_url is the lobby worker's URL, or "lan" (optionally "lan:<port>") to find games on the
   * local network by broadcast instead, with no server (see lan.h).
   */
  LobbyClient(std::string base_url, uint32_t title_id);
  ~LobbyClient();

  bool is_lan() const { return lan_ != nullptr; }

  /** Registers this machine and keeps the token. */
  LobbyResult Register(uint64_t machine_id, const std::string& gamertag, uint64_t xuid,
                       const std::string& build, const std::vector<Endpoint>& endpoints);
  LobbyResult Heartbeat(const std::vector<Endpoint>* endpoints);
  LobbyResult Unregister();
  LobbyResult LookupMachine(uint32_t vip);
  LobbyResult Ice();

  /** Any title-relative call, for example ("POST", "/sessions", body). */
  LobbyResult Call(const std::string& method, const std::string& path, const json* body = nullptr,
                   int timeout_ms = 5000);

  bool registered() const;
  uint32_t vip() const;

 private:
  std::string base_;
  uint32_t title_id_;
  std::unique_ptr<HttpClient> http_;
  std::unique_ptr<LanDirectory> lan_;
  mutable std::mutex mutex_;
  std::string token_;
  uint32_t vip_ = 0;
};

json EndpointsToJson(const std::vector<Endpoint>& eps);

}  // namespace castle::net
