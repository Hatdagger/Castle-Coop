// Unit checks for the hash and STUN code. Exit code 0 means all passed.
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>
#include <string>

#include "../net/lobby.h"
#include "../net/stun.h"
#include "../net/xenia.h"

using namespace castle::net;

static int failures = 0;

#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                  \
    }                                                              \
  } while (0)

template <size_t N>
static std::string Hex(const std::array<uint8_t, N>& a) {
  std::string s;
  char b[3];
  for (auto x : a) {
    std::snprintf(b, sizeof(b), "%02x", x);
    s += b;
  }
  return s;
}

static std::span<const uint8_t> Bytes(const std::string& s) {
  return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

int main() {
  CHECK(Hex(stun::Md5(Bytes("abc"))) == "900150983cd24fb0d6963f7d28e17f72");
  CHECK(Hex(stun::Md5(Bytes(""))) == "d41d8cd98f00b204e9800998ecf8427e");
  CHECK(Hex(stun::Sha1(Bytes("abc"))) == "a9993e364706816aba3e25717850c26c9cd0d89d");
  CHECK(Hex(stun::Sha1(Bytes(std::string(1000, 'a')))) == "291e9a6c66994949b57ba5e650361e98fc36b1ba");
  // RFC 2202 test case 2.
  CHECK(Hex(stun::HmacSha1(Bytes("Jefe"), Bytes("what do ya want for nothing?"))) ==
        "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
  CHECK(stun::Crc32(Bytes("123456789")) == 0xCBF43926);

  // RFC 5769 section 2.4 user, realm and (SASLprepped) password; expected value from Python hashlib.
  auto key = stun::LongTermKey("\xe3\x83\x9e\xe3\x83\x88\xe3\x83\xaa\xe3\x83\x83\xe3\x82\xaf\xe3\x82\xb9",
                               "example.org", "TheMatrIX");
  CHECK(Hex(key) == "e8ca7ad59d5eb0518e312911d2dab2a9");

  // Round trip a TURN Send indication and an authenticated request.
  stun::TxId tx = stun::NewTxId();
  stun::Builder b(stun::kSend, stun::kIndication, tx);
  Addr peer{0xC0A80105, 4242};
  b.AddXorAddress(stun::kXorPeerAddress, peer).AddString(stun::kDataAttr, "hello");
  auto m = stun::Parse(b.bytes());
  CHECK(m.has_value());
  if (m) {
    CHECK(m->method == stun::kSend && m->cls == stun::kIndication && m->tx == tx);
    CHECK(m->XorAddress(stun::kXorPeerAddress) == peer);
    CHECK(m->String(stun::kDataAttr) == "hello");
  }
  stun::Builder a(stun::kAllocate, stun::kRequest, tx);
  a.AddU32(stun::kRequestedTransport, 17u << 24).AddString(stun::kUsername, "u").AddIntegrity(key).AddFingerprint();
  auto am = stun::Parse(a.bytes());
  CHECK(am && am->method == stun::kAllocate && am->cls == stun::kRequest);
  CHECK(am && am->U32(stun::kRequestedTransport) == (17u << 24));
  CHECK(am && am->Find(stun::kMessageIntegrity) && am->Find(stun::kMessageIntegrity)->value.size() == 20);
  // Success and error classes decode, including methods above 0xF.
  stun::Builder e(stun::kCreatePermission, stun::kError, tx);
  auto em = stun::Parse(e.bytes());
  CHECK(em && em->method == stun::kCreatePermission && em->cls == stun::kError);
  CHECK(!stun::IsStun(Bytes("CC\x01\x03 not stun at all")));

  CHECK(Addr::Parse("10.1.2.3:1000") == (Addr{0x0A010203, 1000}));
  CHECK(!Addr::Parse("10.1.2.300:1000"));
  CHECK(VipToString(0x010203) == "10.1.2.3");
  auto info = MachineInfo::FromJson(json::parse(
      R"({"vip":66051,"gamertag":"Alucard","xuid":"0009000000000001","endpoints":[{"kind":"lan","addr":"192.168.1.5:3074"},{"kind":"relay","addr":"1.2.3.4:5"}]})"));
  CHECK(info && info->vip == 66051 && info->xuid == 0x0009000000000001ull && info->endpoints.size() == 2);
  CHECK(info && info->endpoints[1].kind == Endpoint::kRelay);

  // LAN directory: three machines on one host, sharing a test discovery port.
  {
    LobbyClient a("lan:30799", 0x58410A7A), b("lan:30799", 0x58410A7A), c("lan:30799", 0x58410A7A);
    std::vector<Endpoint> none;
    CHECK(a.Register(0x1111, "Alucard", 0x0009000000001111ull, "t1", none).ok());
    CHECK(b.Register(0x2222, "Shanoa", 0x0009000000002222ull, "t1", none).ok());
    CHECK(c.Register(0x3333, "Soma", 0x0009000000003333ull, "t2", none).ok());
    CHECK(a.vip() != 0 && a.vip() != b.vip());
    json create = {{"sessionId", "8000000000000abc"}, {"flags", 3}, {"publicSlotsCount", 2},
                   {"privateSlotsCount", 0}, {"port", 1000}};
    CHECK(a.Call("POST", "/sessions", &create).status == 201);
    json host_join = {{"xuids", {"0009000000001111"}}};
    CHECK(a.Call("POST", "/sessions/8000000000000abc/join", &host_join).ok());
    json found;
    for (int i = 0; i < 40 && found.is_null(); ++i) {
      auto r = b.Call("GET", "/sessions/search?limit=20&build=t1");
      if (r.ok() && r.body.is_array() && !r.body.empty()) found = r.body[0];
      else std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(found.value("id", "") == "8000000000000abc");
    CHECK(found["host"].value("vip", 0u) == a.vip());
    CHECK(b.LookupMachine(a.vip()).ok());
    json b_join = {{"xuids", {"0009000000002222"}}};
    auto jr = b.Call("POST", "/sessions/8000000000000abc/join", &b_join, 3000);
    CHECK(jr.status == 201 && jr.body.value("openPublicSlotsCount", -1) == 0);
    // c runs another build, and the session is full anyway.
    json c_join = {{"xuids", {"0009000000003333"}}};
    CHECK(c.Call("POST", "/sessions/8000000000000abc/join", &c_join, 3000).status == 409);
    auto hb = a.Heartbeat(nullptr);  // The host is told to probe the newcomer.
    CHECK(hb.ok() && hb.body["inbox"].size() == 1 && hb.body["inbox"][0].value("vip", 0u) == b.vip());
    auto lr = b.Call("POST", "/sessions/8000000000000abc/leave", &b_join, 3000);
    CHECK(lr.ok() && lr.body.value("openPublicSlotsCount", -1) == 1);
    CHECK(a.Call("DELETE", "/sessions/8000000000000abc").ok());
    CHECK(b.Call("POST", "/sessions/8000000000000abc/modify", &create).status != 200);
  }

  // Xenia Netplay property wire form: id LE, type byte, padding, big-endian value at byte 12.
  {
    XeniaProperty game_type{0x0000800A, true, 1};
    CHECK(XeniaPropertyToBase64(game_type) == "CoAAAAAAAAAAAAAAAAAAAQAAAAA=");
    auto back = XeniaPropertyFromBase64("CoAAAAAAAAAAAAAAAAAAAQAAAAA=");
    CHECK(back && back->id == 0x800A && back->context && back->value == 1);
    XeniaProperty puid{0x20008107, false, 0x0009000012345678ull};  // INT64
    auto p2 = XeniaPropertyFromBase64(XeniaPropertyToBase64(puid));
    CHECK(p2 && p2->id == puid.id && !p2->context && p2->value == puid.value);
    XeniaProperty i32{0x10000005, false, 0xFFFFFFFE};
    auto p3 = XeniaPropertyFromBase64(XeniaPropertyToBase64(i32));
    CHECK(p3 && p3->value == 0xFFFFFFFE);
    uint8_t raw[] = {0, 1, 2, 0xFF, 0xFE};
    auto dec = Base64Decode(Base64Encode(raw, sizeof(raw)));
    CHECK(dec.size() == 5 && std::memcmp(dec.data(), raw, 5) == 0);
    CHECK(MacToString({0x02, 0xCC, 0x12, 0x34, 0xAB, 0xCD}) == "02CC1234ABCD");
    CHECK(ParseMac("02cc1234abcd").value_or(std::array<uint8_t, 6>{})[5] == 0xCD);
    CHECK(XeniaApi::IsXeniaLobby("xenia") && XeniaApi::IsXeniaLobby("xenia:1.2.3.4:36000") &&
          !XeniaApi::IsXeniaLobby("lan"));
    XeniaApi api("xenia:192.168.0.1:36000", 0x58410A7A);
    CHECK(api.base() == "http://192.168.0.1:36000/");
    CHECK(api.Title("/sessions") == "title/58410A7A/sessions");
    CHECK(XeniaApi("xenia", 1).base() == kXeniaPublicServer);
  }

  std::printf(failures ? "%d failures\n" : "all unit checks passed\n", failures);
  return failures ? 1 : 0;
}
