// A stand-in for the game, for testing the netplay engine without the game.
//
// It binds a "game" UDP socket the way the SDK hooks do (through Engine::PrepareBind/OnBound) on
// virtual port 1000, then either hosts a session and answers pings, or finds that session and
// pings the host's virtual address. Addresses go through TranslateSend/TranslateRecv exactly as
// the game's sendto/recvfrom calls do.
//
//   castle_net_peer --lobby http://127.0.0.1:8787 --name Alucard --host
//   castle_net_peer --lobby http://127.0.0.1:8787 --name Shanoa --join --expect 50

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>

#include "../net/engine.h"

using namespace castle::net;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  std::string lobby = "http://127.0.0.1:8787";
  std::string name = "Player";
  std::string build = "peer-test";
  std::string code;
  bool host = false;
  bool relay_only = false;
  int seconds = 60;
  int expect = 50;
  uint16_t port = 0;
};

void Usage() {
  std::fprintf(stderr,
               "usage: castle_net_peer --lobby URL --name NAME (--host | --join [--code CODE])\n"
               "       [--build B] [--relay-only] [--port UDP] [--seconds N] [--expect N]\n");
}

uint64_t Random64() {
  static std::mt19937_64 rng{std::random_device{}()};
  return rng();
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  bool join = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--lobby") o.lobby = next();
    else if (a == "--name") o.name = next();
    else if (a == "--build") o.build = next();
    else if (a == "--code") o.code = next();
    else if (a == "--host") o.host = true;
    else if (a == "--join") join = true;
    else if (a == "--relay-only") o.relay_only = true;
    else if (a == "--seconds") o.seconds = std::atoi(next().c_str());
    else if (a == "--expect") o.expect = std::atoi(next().c_str());
    else if (a == "--port") o.port = uint16_t(std::atoi(next().c_str()));
    else {
      Usage();
      return 2;
    }
  }
  if (o.host == join) {
    Usage();
    return 2;
  }

  EngineConfig cfg;
  cfg.lobby_url = o.lobby;
  cfg.build = o.build;
  cfg.gamertag = o.name;
  cfg.machine_id = Random64();
  cfg.xuid = 0x0009000000000000ull | (Random64() & 0xFFFFFFFFFFull);
  cfg.transport_port = o.port;
  cfg.allow_direct = !o.relay_only;
  cfg.allow_lan = !o.relay_only;
  std::string tag = o.name;
  cfg.log = [tag](const std::string& s) { std::printf("[%s] %s\n", tag.c_str(), s.c_str()); std::fflush(stdout); };
  Engine engine(cfg);
  std::string err;
  if (!engine.Start(&err)) {
    std::printf("start failed: %s\n", err.c_str());
    return 1;
  }

  // The game's socket, bound the way the bind hook does it.
  uint32_t bind_ip = 0;
  uint16_t bind_port = 1000;
  engine.PrepareBind(bind_ip, bind_port);
  UdpSocket game;
  if (!game.Open(bind_ip, bind_port)) return 1;
  engine.OnBound(1, 1000, game.local().port);

  auto deadline = Clock::now() + std::chrono::seconds(o.seconds);
  uint8_t buf[1500];

  if (o.host) {
    json body = {{"sessionId", Hex64(0x8000000000000000ull | (Random64() >> 1))},
                 {"flags", 3}, {"publicSlotsCount", 4}, {"privateSlotsCount", 0}, {"port", 1000}};
    auto r = engine.lobby().Call("POST", "/sessions", &body);
    if (!r.ok()) {
      std::printf("create session failed: %d %s\n", r.status, r.error.c_str());
      return 1;
    }
    std::string sid = r.body.value("id", "");
    json me = {{"xuids", {Hex64(cfg.xuid)}}};
    engine.lobby().Call("POST", "/sessions/" + sid + "/join", &me);
    engine.SetInSession(true);
    std::printf("[%s] hosting session %s, code %s\n", tag.c_str(), sid.c_str(),
                r.body.value("code", "").c_str());
    std::fflush(stdout);
    int answered = 0;
    while (Clock::now() < deadline) {
      const UdpSocket* s[] = {&game};
      if (UdpSocket::WaitReadable(s, 100).empty()) continue;
      Addr from;
      int n = game.RecvFrom(from, buf);
      if (n <= 0) continue;
      uint32_t ip = from.ip;
      uint16_t port = from.port;
      engine.TranslateRecv(ip, port);
      std::string msg(reinterpret_cast<char*>(buf), size_t(n));
      if (msg.rfind("ping ", 0) != 0) continue;
      std::string reply = "pong " + msg.substr(5);
      uint32_t to_ip = ip;
      uint16_t to_port = port;
      if (!engine.TranslateSend(to_ip, to_port)) {
        std::printf("[%s] ping came from a non-virtual address %s\n", tag.c_str(), Addr{ip, port}.str().c_str());
        continue;
      }
      game.SendTo({to_ip, to_port}, {reinterpret_cast<const uint8_t*>(reply.data()), reply.size()});
      if (++answered % 25 == 1) {
        std::printf("[%s] answered %d pings, last from %s\n", tag.c_str(), answered, Addr{ip, port}.str().c_str());
        std::fflush(stdout);
      }
    }
    for (auto& p : engine.Peers()) {
      std::printf("[%s] peer %s %s route=%d %s rtt=%dms in=%llu out=%llu\n", tag.c_str(),
                  VipToString(p.vip).c_str(), p.gamertag.c_str(), int(p.route), p.route_addr.c_str(),
                  p.rtt_ms, (unsigned long long)p.packets_in, (unsigned long long)p.packets_out);
    }
    engine.Stop();
    return answered > 0 ? 0 : 1;
  }

  // Joiner: find the session, join it, ping the host's virtual address.
  json session;
  while (Clock::now() < deadline && session.is_null()) {
    auto r = o.code.empty() ? engine.lobby().Call("GET", "/sessions/search?build=" + o.build)
                            : engine.lobby().Call("GET", "/codes/" + o.code);
    if (r.ok() && r.body.is_array() && !r.body.empty()) session = r.body[0];
    else if (r.ok() && r.body.is_object()) session = r.body;
    else std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
  if (session.is_null()) {
    std::printf("[%s] no session found\n", tag.c_str());
    return 1;
  }
  std::string sid = session.value("id", "");
  json me = {{"xuids", {Hex64(cfg.xuid)}}};
  auto jr = engine.lobby().Call("POST", "/sessions/" + sid + "/join", &me);
  if (!jr.ok()) {
    std::printf("[%s] join failed: %s\n", tag.c_str(), jr.error.c_str());
    return 1;
  }
  engine.SetInSession(true);
  uint32_t host_vip = session["host"].value("vip", 0u);
  std::printf("[%s] joined %s hosted by %s at %s\n", tag.c_str(), sid.c_str(),
              session["host"].value("gamertag", "").c_str(), VipToString(host_vip).c_str());
  std::fflush(stdout);
  engine.Connect(host_vip);

  int sent = 0, got = 0, bad_source = 0;
  auto first = Clock::now();
  std::chrono::milliseconds first_reply{-1};
  auto next_send = Clock::now();
  while (Clock::now() < deadline && got < o.expect) {
    if (Clock::now() >= next_send) {
      std::string msg = "ping " + std::to_string(sent++);
      uint32_t ip = 0x0A000000u | host_vip;
      uint16_t port = 1000;
      engine.TranslateSend(ip, port);
      game.SendTo({ip, port}, {reinterpret_cast<const uint8_t*>(msg.data()), msg.size()});
      next_send = Clock::now() + std::chrono::milliseconds(100);
    }
    const UdpSocket* s[] = {&game};
    if (UdpSocket::WaitReadable(s, 20).empty()) continue;
    Addr from;
    int n = game.RecvFrom(from, buf);
    if (n <= 0) continue;
    uint32_t ip = from.ip;
    uint16_t port = from.port;
    engine.TranslateRecv(ip, port);
    if (ip != (0x0A000000u | host_vip) || port != 1000) {
      ++bad_source;
      continue;
    }
    if (std::string(reinterpret_cast<char*>(buf), 5) == "pong ") {
      if (got++ == 0) {
        first_reply = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - first);
      }
    }
  }
  std::printf("[%s] sent %d pings, got %d pongs from %s:1000, first after %lld ms, %d from wrong source\n",
              tag.c_str(), sent, got, VipToString(host_vip).c_str(), (long long)first_reply.count(), bad_source);
  for (auto& p : engine.Peers()) {
    std::printf("[%s] peer %s %s route=%d %s rtt=%dms in=%llu out=%llu\n", tag.c_str(),
                VipToString(p.vip).c_str(), p.gamertag.c_str(), int(p.route), p.route_addr.c_str(),
                p.rtt_ms, (unsigned long long)p.packets_in, (unsigned long long)p.packets_out);
  }
  engine.lobby().Call("POST", "/sessions/" + sid + "/leave", &me);
  engine.Stop();
  return got >= o.expect ? 0 : 1;
}
