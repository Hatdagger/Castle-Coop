// Unit checks for the hash and STUN code. Exit code 0 means all passed.
#include <cstdio>
#include <cstring>
#include <string>

#include "../net/lobby.h"
#include "../net/stun.h"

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

  std::printf(failures ? "%d failures\n" : "all unit checks passed\n", failures);
  return failures ? 1 : 0;
}
