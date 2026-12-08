// Castle Coop netplay engine.
//
// The game keeps talking plain UDP to the addresses XNet hands it. Each online machine gets a
// virtual address 10.x.y.z from the lobby. Game sockets are bound on loopback, and every remote
// (virtual address, port) pair the game talks to gets a loopback "ghost" socket in this process.
// The engine carries datagrams between ghost sockets and one transport socket, which reaches
// other machines over LAN, a hole-punched public address, or a TURN relay, whichever answers.
// The SDK hooks rewrite addresses on bind, send and receive so the game only sees virtual ones.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "lobby.h"
#include "stun.h"
#include "udp.h"

namespace castle::net {

struct EngineConfig {
  std::string lobby_url;
  uint32_t title_id = 0x58410A7A;
  std::string build;  // Peers must match it to join each other.
  std::string gamertag = "Player";
  uint64_t xuid = 0;
  uint64_t machine_id = 0;
  uint16_t transport_port = 0;  // 0 picks a free port.
  bool allow_lan = true;
  bool allow_direct = true;  // false sends everything through TURN (for tests).
  std::function<void(const std::string&)> log;
};

enum class RouteKind : int { kNone = -1, kLan = 0, kDirect = 1, kRelay = 2 };

struct PeerStatus {
  uint32_t vip = 0;
  std::string gamertag;
  RouteKind route = RouteKind::kNone;
  std::string route_addr;
  int rtt_ms = -1;
  uint64_t packets_in = 0, packets_out = 0;
};

class Engine {
 public:
  explicit Engine(EngineConfig config);
  ~Engine();

  /** Opens the transport socket, finds the public address and registers with the lobby. */
  bool Start(std::string* error);
  void Stop();

  bool running() const { return running_; }
  uint32_t vip() const { return lobby_.vip(); }
  /** The full virtual address in host byte order, 10.x.y.z. */
  uint32_t virtual_ip() const { return 0x0A000000u | vip(); }
  const EngineConfig& config() const { return config_; }
  LobbyClient& lobby() { return lobby_; }
  static bool IsVirtual(uint32_t ip) { return (ip >> 24) == 10; }

  // ---- game socket translation (any thread) ----

  /** Rewrites the address a game UDP socket is about to bind (to loopback, any port). */
  void PrepareBind(uint32_t& ip, uint16_t& port);
  /** Records the port the game asked for and the loopback port it got. */
  void OnBound(intptr_t socket, uint16_t virtual_port, uint16_t actual_port);
  void OnClosed(intptr_t socket);
  /** Rewrites a destination address. Returns false to leave it alone. */
  bool TranslateSend(uint32_t& ip, uint16_t& port);
  /** Rewrites a source address the game is about to see. */
  bool TranslateRecv(uint32_t& ip, uint16_t& port);

  // ---- XNet connection state ----

  /** Starts resolving and probing a machine. */
  void Connect(uint32_t vip);
  /** 0 idle, 1 pending, 2 connected, 3 lost (XNET_CONNECT_STATUS_*). */
  int ConnectStatus(uint32_t vip);
  /** Probes faster while a session is open; the lobby asks members to probe newcomers. */
  void SetInSession(bool on) { in_session_ = on; }
  std::vector<PeerStatus> Peers();

 private:
  struct Ghost {
    UdpSocket sock;
    uint32_t vip;
    uint16_t vport;
    bool logged_out = false, logged_in = false;  // first datagram each way, for the log
  };
  struct Path {
    Addr addr;
    bool via_my_relay = false;
    bool operator==(const Path&) const = default;
  };
  struct Candidate {
    Path path;
    RouteKind kind;
  };
  struct Peer {
    uint32_t vip = 0;
    std::string gamertag;
    std::vector<Candidate> candidates;
    std::optional<Candidate> route;
    uint64_t probe_start_ms = 0, last_probe_ms = 0, last_rx_ms = 0, last_tx_ms = 0;
    uint64_t last_lookup_ms = 0;
    bool lookup_pending = false;
    bool lost = false;
    int rtt_ms = -1;
    uint64_t packets_in = 0, packets_out = 0;
    std::deque<std::vector<uint8_t>> queue;  // DATA waiting for a route.
  };
  enum class TurnState { kNone, kAllocating, kAllocated, kFailed };

  void Log(const std::string& s);
  uint64_t NowMs() const;
  void EngineLoop();
  void LobbyLoop();
  void QueueLobbyJob(std::function<void()> job);

  // All below run on the engine thread, with mutex_ held.
  Ghost* GhostFor(uint32_t vip, uint16_t vport);
  Peer& PeerFor(uint32_t vip);
  void AddCandidates(Peer& p, const MachineInfo& m);
  void AddCandidate(Peer& p, const Path& path, RouteKind kind);
  void OnGhostPacket(Ghost& g, const Addr& from, std::span<const uint8_t> data);
  void OnTransportPacket(const Addr& from, std::span<const uint8_t> data);
  void OnPeerPacket(const Path& path, std::span<const uint8_t> data);
  void OnStun(const stun::Message& m, const Addr& from);
  void DeliverToGame(uint32_t src_vip, uint16_t src_port, uint16_t dst_port,
                     std::span<const uint8_t> payload);
  void SendPath(const Path& path, std::span<const uint8_t> data);
  void SendData(Peer& p, std::vector<uint8_t> packet);
  void SendProbe(Peer& p, const Path& path, bool ack, uint64_t echo);
  void Tick(uint64_t now);
  void StartTurn();
  void SendTurnRequest(uint16_t method, std::function<void(stun::Builder&)> attrs,
                       int auth_round = 0);
  void TurnPermissions();
  std::vector<Endpoint> LocalEndpoints();

  EngineConfig config_;
  LobbyClient lobby_;
  std::atomic<bool> running_{false};
  std::atomic<bool> in_session_{false};
  std::thread engine_thread_, lobby_thread_;

  std::mutex mutex_;
  UdpSocket transport_;
  std::vector<std::unique_ptr<Ghost>> ghosts_;
  std::unordered_map<uint16_t, Ghost*> ghost_by_port_;
  std::map<std::pair<uint32_t, uint16_t>, Ghost*> ghost_by_target_;
  std::unordered_map<uint16_t, uint16_t> game_port_by_vport_;  // virtual -> actual loopback port
  std::unordered_map<uint16_t, uint16_t> vport_by_game_port_;
  std::unordered_map<intptr_t, uint16_t> vport_by_socket_;
  std::unordered_map<uint32_t, Peer> peers_;

  // NAT traversal state.
  std::optional<Addr> stun_server_;
  std::optional<Addr> public_addr_;
  stun::TxId stun_tx_{};
  uint64_t last_stun_ms_ = 0;
  std::atomic<bool> endpoints_changed_{false};

  struct TurnConfig {
    Addr server;
    std::string username, credential;
  };
  std::optional<TurnConfig> turn_config_;
  TurnState turn_state_ = TurnState::kNone;
  std::string turn_realm_, turn_nonce_;
  std::array<uint8_t, 16> turn_key_{};
  std::optional<Addr> relay_addr_;
  uint64_t turn_refresh_at_ms_ = 0, turn_perm_at_ms_ = 0;
  struct PendingTx {
    uint16_t method;
    std::vector<uint8_t> bytes;
    uint64_t sent_ms;
    int sends;
    int auth_round;  // 0 before the server sent a realm and nonce.
    std::function<void(stun::Builder&)> attrs;
  };
  std::map<stun::TxId, PendingTx> turn_tx_;
  std::vector<uint32_t> turn_permitted_;

  // Lobby worker.
  std::mutex lobby_mutex_;
  std::condition_variable lobby_cv_;
  std::deque<std::function<void()>> lobby_jobs_;
  bool ice_requested_ = false;
};

}  // namespace castle::net
