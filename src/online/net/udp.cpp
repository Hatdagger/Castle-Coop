#include "udp.h"

#include <cstdio>
#include <cstring>
#include <mutex>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace castle::net {

std::string IpToString(uint32_t ip) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255,
                ip & 255);
  return buf;
}

std::string Addr::str() const { return IpToString(ip) + ":" + std::to_string(port); }

std::optional<Addr> Addr::Parse(const std::string& s) {
  unsigned a, b, c, d, p;
  char tail;
  if (std::sscanf(s.c_str(), "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &p, &tail) != 5) {
    return std::nullopt;
  }
  if (a > 255 || b > 255 || c > 255 || d > 255 || p > 65535) return std::nullopt;
  return Addr{(a << 24) | (b << 16) | (c << 8) | d, static_cast<uint16_t>(p)};
}

void InitSockets() {
#if defined(_WIN32)
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
  });
#endif
}

std::optional<uint32_t> ResolveIPv4(const std::string& host) {
  InitSockets();
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return std::nullopt;
  uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr);
  freeaddrinfo(res);
  return ip;
}

std::vector<uint32_t> LocalIPv4Addresses() {
  std::vector<uint32_t> out;
#if defined(_WIN32)
  ULONG size = 16 * 1024;
  std::vector<uint8_t> buf(size);
  auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
  if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, addrs,
                           &size) == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr,
                             addrs, &size) != NO_ERROR) {
      return out;
    }
  }
  for (auto* a = addrs; a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      out.push_back(ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr));
    }
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (auto* i = list; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
    if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
    out.push_back(ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr));
  }
  freeifaddrs(list);
#endif
  return out;
}

std::vector<uint32_t> LocalBroadcastAddresses() {
  std::vector<uint32_t> out;
  auto add = [&](uint32_t b) {
    for (uint32_t x : out) if (x == b) return;
    out.push_back(b);
  };
#if defined(_WIN32)
  ULONG size = 16 * 1024;
  std::vector<uint8_t> buf(size);
  auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
  ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;
  ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
  if (rc == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
  }
  if (rc != NO_ERROR) return out;
  for (auto* a = addrs; a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr);
      unsigned len = u->OnLinkPrefixLength;
      if (len == 0 || len >= 31) continue;
      add(ip | (0xFFFFFFFFu >> len));
    }
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (auto* i = list; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
    if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
    if (!(i->ifa_flags & IFF_BROADCAST) || !i->ifa_broadaddr) continue;
    add(ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_broadaddr)->sin_addr.s_addr));
  }
  freeifaddrs(list);
#endif
  return out;
}

static sockaddr_in ToSockaddr(uint32_t ip, uint16_t port) {
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(ip);
  sa.sin_port = htons(port);
  return sa;
}

UdpSocket::~UdpSocket() { Close(); }

UdpSocket& UdpSocket::operator=(UdpSocket&& o) noexcept {
  if (this != &o) {
    Close();
    fd_ = o.fd_;
    o.fd_ = kInvalid;
  }
  return *this;
}

bool UdpSocket::Open(uint32_t ip, uint16_t port) { return OpenImpl(ip, port, false); }

bool UdpSocket::OpenBroadcast(uint16_t port) { return OpenImpl(0, port, true); }

bool UdpSocket::OpenImpl(uint32_t ip, uint16_t port, bool broadcast) {
  InitSockets();
  Close();
  auto s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#if defined(_WIN32)
  if (s == INVALID_SOCKET) return false;
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  // Without this, an ICMP port unreachable makes the next recvfrom fail with WSAECONNRESET.
  BOOL no = FALSE;
  DWORD ret = 0;
  WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &no, sizeof(no), nullptr, 0, &ret, nullptr, nullptr);
#else
  if (s < 0) return false;
  fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
  int buf = 1 << 20;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));
  setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));
  if (broadcast) {
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    // Every socket bound with SO_REUSEADDR gets its own copy of a broadcast.
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
  }
  sockaddr_in sa = ToSockaddr(ip, port);
  fd_ = static_cast<intptr_t>(s);
  if (::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
    Close();
    return false;
  }
  return true;
}

void UdpSocket::Close() {
  if (fd_ == kInvalid) return;
#if defined(_WIN32)
  closesocket(static_cast<SOCKET>(fd_));
#else
  ::close(static_cast<int>(fd_));
#endif
  fd_ = kInvalid;
}

Addr UdpSocket::local() const {
  sockaddr_in sa{};
  socklen_t len = sizeof(sa);
  if (getsockname(static_cast<decltype(::socket(0, 0, 0))>(fd_), reinterpret_cast<sockaddr*>(&sa),
                  &len) != 0) {
    return {};
  }
  return {ntohl(sa.sin_addr.s_addr), ntohs(sa.sin_port)};
}

bool UdpSocket::SendTo(const Addr& to, std::span<const uint8_t> data) const {
  sockaddr_in sa = ToSockaddr(to.ip, to.port);
  auto n = ::sendto(static_cast<decltype(::socket(0, 0, 0))>(fd_),
                    reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0,
                    reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
  return n == static_cast<decltype(n)>(data.size());
}

int UdpSocket::RecvFrom(Addr& from, std::span<uint8_t> buf) const {
  sockaddr_in sa{};
  socklen_t len = sizeof(sa);
  auto n = ::recvfrom(static_cast<decltype(::socket(0, 0, 0))>(fd_),
                      reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0,
                      reinterpret_cast<sockaddr*>(&sa), &len);
  if (n < 0) {
#if defined(_WIN32)
    int e = WSAGetLastError();
    return (e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE) ? 0 : -1;
#else
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED || errno == EINTR) ? 0
                                                                                               : -1;
#endif
  }
  from = {ntohl(sa.sin_addr.s_addr), ntohs(sa.sin_port)};
  return static_cast<int>(n);
}

std::vector<size_t> UdpSocket::WaitReadable(std::span<const UdpSocket* const> sockets,
                                            int timeout_ms) {
  std::vector<size_t> ready;
#if defined(_WIN32)
  std::vector<WSAPOLLFD> fds(sockets.size());
  for (size_t i = 0; i < sockets.size(); ++i) {
    fds[i].fd = static_cast<SOCKET>(sockets[i]->fd_);
    fds[i].events = POLLRDNORM;
  }
  if (fds.empty()) {
    Sleep(timeout_ms);
    return ready;
  }
  if (WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), timeout_ms) <= 0) return ready;
#else
  std::vector<pollfd> fds(sockets.size());
  for (size_t i = 0; i < sockets.size(); ++i) {
    fds[i].fd = static_cast<int>(sockets[i]->fd_);
    fds[i].events = POLLIN;
  }
  if (poll(fds.data(), fds.size(), timeout_ms) <= 0) return ready;
#endif
  for (size_t i = 0; i < fds.size(); ++i) {
    if (fds[i].revents) ready.push_back(i);
  }
  return ready;
}

}  // namespace castle::net
