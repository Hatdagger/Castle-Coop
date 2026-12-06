// Drives two HodOnline providers the way Harmony of Despair drives XAM, without the game:
// the host sets contexts, creates a Live session, joins it and publishes QoS data; the guest
// searches, reads the QoS data, joins through the search result's XSESSION_INFO, maps the host's
// XNADDR to an address and sends a datagram that the host receives from the guest's address.
// Guest memory is a plain buffer here. Needs a lobby: LOBBY_URL (default http://127.0.0.1:8787).

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

#include "../hod_online.h"

using namespace castle;
using rex::u16;
using rex::u32;
using rex::u64;
using rex::u8;

// ---- the SDK side of rex/xam/net_provider.h, faked ------------------------------------------
static std::vector<u8> g_mem(1 << 20);
constexpr u32 kBase = 0x40000000;
namespace rex::xam {
static INetProvider* g_provider = nullptr;
void SetNetProvider(INetProvider* p) { g_provider = p; }
INetProvider* GetNetProvider() { return g_provider; }
u8* GuestToHost(u32 address) { return g_mem.data() + (address - kBase); }
}  // namespace rex::xam

static u32 g_next = kBase + 0x100;
static u32 Alloc(u32 size) {
  u32 a = g_next;
  g_next += (size + 15) & ~15u;
  std::memset(rex::xam::GuestToHost(a), 0, size);
  return a;
}
static void W32(u32 a, u32 v) {
  u8* p = rex::xam::GuestToHost(a);
  p[0] = u8(v >> 24); p[1] = u8(v >> 16); p[2] = u8(v >> 8); p[3] = u8(v);
}
static u32 R32(u32 a) {
  const u8* p = rex::xam::GuestToHost(a);
  return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
}
static u64 R64(u32 a) { return u64(R32(a)) << 32 | R32(a + 4); }

static int failures = 0;
#define CHECK(c)                                                       \
  do {                                                                 \
    if (!(c)) {                                                        \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);                 \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static u32 Msg(HodOnline& p, u32 message, u32 buf) {
  auto r = p.HandleMessage(0xFB, message, buf, 0);
  return r ? *r : 0xFFFFFFFF;
}

int main() {
  const char* lobby = std::getenv("LOBBY_URL");
  std::string url = lobby ? lobby : "http://127.0.0.1:8787";
  auto tmp = std::filesystem::temp_directory_path() / "castle-online-test";
  std::filesystem::remove_all(tmp);

  OnlineSettings sa, sb;
  for (auto* s : {&sa, &sb}) {
    (void)s->enabled.Set(rex::SettingLayer::kTitle, true);
    (void)s->lobby.Set(rex::SettingLayer::kTitle, url);
  }
  (void)sa.gamertag.Set(rex::SettingLayer::kTitle, std::string("Alucard"));
  (void)sb.gamertag.Set(rex::SettingLayer::kTitle, std::string("Shanoa"));
  HodOnline host(sa), guest(sb);
  host.Start(tmp / "a");
  guest.Start(tmp / "b");
  CHECK(host.IsOnline() && guest.IsOnline());
  if (!host.IsOnline() || !guest.IsOnline()) return 1;
  CHECK(*host.OnlineXuid() != *guest.OnlineXuid());
  CHECK((*host.OnlineXuid() >> 48) == 0x0009);

  rex::xam::NetXnAddr host_addr;
  CHECK(host.GetTitleXnAddr(host_addr).value_or(0) & 0x80);
  CHECK((host_addr.ina >> 24) == 10);

  // Host: XUserSetContext(user 0, X_CONTEXT_GAME_MODE, 3), then XSessionCreate as host.
  u32 ctx = Alloc(24);
  W32(ctx, 0);
  W32(ctx + 16, 0x0000800B);
  W32(ctx + 20, 3);
  CHECK(!host.HandleMessage(0xFB, 0x000B0006, ctx, 24).has_value());
  u32 host_obj = Alloc(64), info = Alloc(0x3C), nonce = Alloc(8), create = Alloc(28);
  W32(create, host_obj);
  W32(create + 4, 0x2F);  // HOST | PRESENCE | STATS | MATCHMAKING | PEER_NETWORK
  W32(create + 8, 4);
  W32(create + 12, 0);
  W32(create + 16, 0);
  W32(create + 20, info);
  W32(create + 24, nonce);
  CHECK(Msg(host, 0x000B0010, create) == 0);
  u64 session_id = R64(info);
  CHECK((session_id >> 56) == 0x80);
  CHECK(R32(info + 8) == host_addr.ina);
  u32 join = Alloc(20);
  W32(join, host_obj);
  W32(join + 4, 1);
  CHECK(Msg(host, 0x000B0012, join) == 0);  // XSessionJoinLocal
  u32 kid = Alloc(8);
  std::memcpy(rex::xam::GuestToHost(kid), rex::xam::GuestToHost(info), 8);
  std::vector<u8> qos_data = {'C', 'H', 'A', 'P', '3'};
  CHECK(host.QosListen(session_id, qos_data, 0x03).value_or(1) == 0);

  // Guest: XSessionSearch.
  u32 results = Alloc(4096), search = Alloc(32);
  W32(search + 8, 10);
  W32(search + 24, 4096);
  W32(search + 28, results);
  CHECK(Msg(guest, 0x000B0016, search) == 0);
  CHECK(R32(results) == 1);
  u32 r0 = R32(results + 4);
  CHECK(R64(r0) == session_id);
  CHECK(R32(r0 + 0x3C) == 3);  // open public slots
  CHECK(R32(r0 + 0x50) == 1);  // one context
  CHECK(R32(R32(r0 + 0x58)) == 0x0000800B && R32(R32(r0 + 0x58) + 4) == 3);

  rex::xam::NetXnAddr found;
  found.ina = R32(r0 + 8);
  found.ina_online = R32(r0 + 12);
  auto qos = guest.QosLookup(session_id, found);
  CHECK(qos && qos->data == qos_data);

  // Guest: XSessionCreate without HOST, from the search result's XSESSION_INFO; join it.
  u32 guest_obj = Alloc(64), gcreate = Alloc(28), gnonce = Alloc(8);
  W32(gcreate, guest_obj);
  W32(gcreate + 4, 0x2E);
  W32(gcreate + 8, 4);
  W32(gcreate + 20, r0);
  W32(gcreate + 24, gnonce);
  CHECK(Msg(guest, 0x000B0010, gcreate) == 0);
  u32 gjoin = Alloc(20);
  W32(gjoin, guest_obj);
  W32(gjoin + 4, 1);
  CHECK(Msg(guest, 0x000B0012, gjoin) == 0);

  // The game maps the host's XNADDR to an address and sends to it on port 1000.
  auto host_ip = guest.XnAddrToInAddr(found);
  CHECK(host_ip && *host_ip == host_addr.ina);

  net::UdpSocket hsock, gsock;
  u32 ip = 0;
  u16 port = 1000;
  host.PrepareBind(1, ip, port);
  hsock.Open(ip, port);
  host.OnBound(1, 1000, hsock.local().port);
  ip = 0;
  port = 1000;
  guest.PrepareBind(2, ip, port);
  gsock.Open(ip, port);
  guest.OnBound(2, 1000, gsock.local().port);

  bool got = false;
  rex::xam::NetXnAddr guest_addr;
  guest.GetTitleXnAddr(guest_addr);
  for (int i = 0; i < 100 && !got; ++i) {
    u32 to = *host_ip;
    u16 to_port = 1000;
    guest.TranslateSend(to, to_port);
    const char hello[] = "hello host";
    gsock.SendTo({to, to_port}, {reinterpret_cast<const u8*>(hello), sizeof(hello)});
    const net::UdpSocket* s[] = {&hsock};
    if (net::UdpSocket::WaitReadable(s, 100).empty()) continue;
    u8 buf[64];
    net::Addr from;
    int n = hsock.RecvFrom(from, buf);
    if (n <= 0) continue;
    u32 fip = from.ip;
    u16 fport = from.port;
    host.TranslateRecv(fip, fport);
    CHECK(fip == guest_addr.ina && fport == 1000);
    CHECK(std::strcmp(reinterpret_cast<char*>(buf), "hello host") == 0);
    got = true;
  }
  CHECK(got);
  CHECK(guest.GetConnectStatus(*host_ip).value_or(0) == 2);

  // XSessionGetDetails on the host lists both players.
  u32 details = Alloc(0x80 + 4 * 0x10), dargs = Alloc(24);
  W32(dargs, host_obj);
  W32(dargs + 4, 0x80 + 4 * 0x10);
  W32(dargs + 8, details);
  CHECK(Msg(host, 0x000B001D, dargs) == 0);
  CHECK(R32(details + 0x20) == 2);
  CHECK(R32(details + 0x18) == 2);  // open public slots left
  CHECK(R64(details + 0x38) == session_id);

  // Teardown: guest leaves and deletes, host deletes.
  u32 del = Alloc(16);
  W32(del, guest_obj);
  CHECK(Msg(guest, 0x000B0011, del) == 0);
  W32(del, host_obj);
  CHECK(Msg(host, 0x000B0011, del) == 0);
  CHECK(Msg(guest, 0x000B0016, search) == 0);
  CHECK(R32(results) == 0);

  guest.Stop();
  host.Stop();
  std::printf(failures ? "%d failures\n" : "hod_online test passed\n", failures);
  return failures ? 1 : 0;
}
