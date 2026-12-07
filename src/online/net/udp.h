// Castle Coop netplay: a small portable UDP socket wrapper.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace castle::net {

/** An IPv4 address and port, both in host byte order. */
struct Addr {
  uint32_t ip = 0;
  uint16_t port = 0;

  bool operator==(const Addr&) const = default;
  bool valid() const { return ip != 0 && port != 0; }
  std::string str() const;
  /** Parses "a.b.c.d:port". */
  static std::optional<Addr> Parse(const std::string& s);
};

struct AddrHash {
  size_t operator()(const Addr& a) const { return (size_t(a.ip) << 16) ^ a.port; }
};

constexpr uint32_t kLoopback = 0x7F000001;

std::string IpToString(uint32_t ip);
/** Resolves a host name to its first IPv4 address. Blocking. */
std::optional<uint32_t> ResolveIPv4(const std::string& host);
/** The IPv4 addresses of this machine's interfaces that are up, loopback excluded. */
std::vector<uint32_t> LocalIPv4Addresses();
/** The subnet broadcast addresses of the interfaces that are up, loopback excluded. */
std::vector<uint32_t> LocalBroadcastAddresses();
/** Starts the socket library once per process (WSAStartup on Windows). */
void InitSockets();

class UdpSocket {
 public:
  UdpSocket() = default;
  ~UdpSocket();
  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;
  UdpSocket(UdpSocket&& o) noexcept : fd_(o.fd_) { o.fd_ = kInvalid; }
  UdpSocket& operator=(UdpSocket&& o) noexcept;

  /** Opens a non-blocking UDP socket bound to ip:port (port 0 picks one). */
  bool Open(uint32_t ip, uint16_t port);
  /**
   * Opens a socket that can send broadcasts and shares its port with other processes, so that
   * several copies of the game on one machine all hear LAN announcements.
   */
  bool OpenBroadcast(uint16_t port);
  void Close();
  bool is_open() const { return fd_ != kInvalid; }
  /** The bound address; ip is 0 when bound to any address. */
  Addr local() const;

  bool SendTo(const Addr& to, std::span<const uint8_t> data) const;
  /** Returns the size received, 0 when nothing is waiting, or -1 on error. */
  int RecvFrom(Addr& from, std::span<uint8_t> buf) const;

  intptr_t fd() const { return fd_; }

  /**
   * Waits until one of the sockets can be read or the timeout passes. Returns the indexes of
   * the readable sockets.
   */
  static std::vector<size_t> WaitReadable(std::span<const UdpSocket* const> sockets, int timeout_ms);

 private:
  static constexpr intptr_t kInvalid = -1;
  bool OpenImpl(uint32_t ip, uint16_t port, bool broadcast);
  intptr_t fd_ = kInvalid;
};

}  // namespace castle::net
