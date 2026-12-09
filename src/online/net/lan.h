// Castle Coop netplay: LAN play without a lobby server.
//
// LanDirectory answers the same calls as the lobby worker (online/lobby), in process, so the
// engine and the game hooks work unchanged. Machines on one network find each other through UDP
// broadcasts on a shared port: each one announces itself and the sessions it hosts about once a
// second. Join and leave requests go to the host the same way, and the host answers. Game
// traffic then flows over the engine's normal LAN route; no STUN, TURN or internet is involved.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "lobby.h"

namespace castle::net {

constexpr uint16_t kLanDefaultPort = 30740;

class LanDirectory {
 public:
  LanDirectory(uint32_t title_id, uint16_t port);
  ~LanDirectory();

  /** Handles a lobby call ("POST", "/sessions", body); the path is relative to the title. */
  LobbyResult Call(const std::string& method, const std::string& path, const json* body,
                   int timeout_ms);

 private:
  struct Member {
    std::string xuid;
    uint32_t vip = 0;
    bool priv = false;
  };
  struct Session {
    std::string id;
    uint32_t flags = 0, public_slots = 0, private_slots = 0, port = 0;
    std::string build;
    json properties = json::array();
    std::vector<Member> members;
    std::string qos;
  };
  struct Remote {
    json machine;  // As GET /machines/<vip> returns it.
    std::vector<json> sessions;  // Session details, each with "qos".
    uint64_t last_seen_ms = 0;
  };
  struct Pending {
    bool done = false;
    int status = 0;
    json body;
  };

  bool EnsureOpen(std::string* error);
  void Loop();
  void Announce();
  void Broadcast(const json& msg);
  void OnMessage(const json& msg);
  void Prune(uint64_t now);
  json SelfJson() const;
  json Details(const Session& s) const;
  /** The host's side of a join or leave; the caller is a member of any machine. */
  LobbyResult ApplyJoinLeave(Session& s, const json& who, bool join, const json& body);
  /** Asks another machine's host to apply a join or leave, and waits for its answer. */
  LobbyResult RemoteRequest(std::unique_lock<std::mutex>& lock, const std::string& host_machine,
                            const std::string& op, const std::string& session_id, const json& body,
                            int timeout_ms);
  const json* FindRemoteSession(const std::string& id, std::string* host_machine) const;
  static uint64_t NowMs();

  uint32_t title_id_;
  uint16_t port_;
  std::string title_hex_;

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  UdpSocket sock_;
  std::thread thread_;
  bool running_ = false;
  bool announce_now_ = false;

  bool registered_ = false;
  uint64_t machine_id_ = 0;
  uint32_t vip_ = 0;
  json self_;  // machineId, gamertag, xuid, build, endpoints
  std::map<std::string, Session> sessions_;  // hosted here, by id
  std::map<std::string, Remote> remotes_;    // by machine id
  std::vector<json> inbox_;                  // machines the engine should probe
  std::set<uint32_t> introduced_;            // fellow members already put in the inbox
  std::map<uint64_t, Pending> pending_;
  uint64_t next_request_ = 1;
};

}  // namespace castle::net
