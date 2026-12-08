// Castle Coop netplay: opens a UDP port on the home router with UPnP IGD, so other players can
// reach a host without a manual port forward (Xenia Netplay mode sends game packets straight to
// the host's public IP and port 1000).
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace castle::net {

class UpnpPortMapper {
 public:
  using Log = std::function<void(const std::string&)>;

  explicit UpnpPortMapper(Log log) : log_(std::move(log)) {}
  ~UpnpPortMapper() { Stop(); }

  /**
   * Starts a background thread that finds the router (SSDP), maps external UDP port
   * external_port to internal_port on this machine, and renews the mapping when the router
   * only grants timed leases. Returns at once.
   */
  void Start(uint16_t external_port, uint16_t internal_port, std::string description);
  /** Removes the mapping and stops the thread. */
  void Stop();

  /** Blocking pieces, public for tests. */
  struct Gateway {
    std::string control_url;   // absolute http URL of the WANIPConnection/WANPPPConnection service
    std::string service_type;  // for example urn:schemas-upnp-org:service:WANIPConnection:1
    uint32_t local_ip = 0;     // our address on the router's network
  };
  /** Finds a gateway with SSDP; waits up to timeout_ms. */
  static bool Discover(Gateway& gw, int timeout_ms, std::string* error);
  /** Returns 0 on success, the UPnP error code, or -1 when the router did not answer. */
  static int AddMapping(const Gateway& gw, uint16_t external_port, uint16_t internal_port,
                        const std::string& description, uint32_t lease_seconds);
  static int DeleteMapping(const Gateway& gw, uint16_t external_port);
  static std::string ExternalIp(const Gateway& gw);

 private:
  void Run(uint16_t external_port, uint16_t internal_port, std::string description);

  Log log_;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable cv_;
  bool stop_ = false;
};

}  // namespace castle::net
