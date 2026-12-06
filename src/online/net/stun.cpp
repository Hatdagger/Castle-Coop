#include "stun.h"

#include <cstring>
#include <random>

namespace castle::net::stun {

namespace {

void Put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(uint8_t(v >> 8));
  b.push_back(uint8_t(v));
}

void Put32(std::vector<uint8_t>& b, uint32_t v) {
  Put16(b, uint16_t(v >> 16));
  Put16(b, uint16_t(v));
}

uint16_t Get16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Get32(const uint8_t* p) { return uint32_t(Get16(p)) << 16 | Get16(p + 2); }

uint32_t Rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

}  // namespace

TxId NewTxId() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  TxId tx;
  for (auto& b : tx) b = uint8_t(rng());
  return tx;
}

Builder::Builder(uint16_t method, uint16_t cls, const TxId& tx) {
  // Message type: method bits M0-M11 interleaved with the class bits C0 (bit 4) and C1 (bit 8).
  uint16_t type = (method & 0x000F) | ((method & 0x0070) << 1) | ((method & 0x0F80) << 2) | cls;
  Put16(buf_, type);
  Put16(buf_, 0);
  Put32(buf_, kMagicCookie);
  buf_.insert(buf_.end(), tx.begin(), tx.end());
}

void Builder::SetLength() {
  uint16_t len = uint16_t(buf_.size() - 20);
  buf_[2] = uint8_t(len >> 8);
  buf_[3] = uint8_t(len);
}

Builder& Builder::AddBytes(uint16_t type, std::span<const uint8_t> value) {
  Put16(buf_, type);
  Put16(buf_, uint16_t(value.size()));
  buf_.insert(buf_.end(), value.begin(), value.end());
  while (buf_.size() % 4) buf_.push_back(0);
  SetLength();
  return *this;
}

Builder& Builder::AddString(uint16_t type, const std::string& value) {
  return AddBytes(type, {reinterpret_cast<const uint8_t*>(value.data()), value.size()});
}

Builder& Builder::AddU32(uint16_t type, uint32_t value) {
  uint8_t v[4] = {uint8_t(value >> 24), uint8_t(value >> 16), uint8_t(value >> 8), uint8_t(value)};
  return AddBytes(type, v);
}

Builder& Builder::AddXorAddress(uint16_t type, const Addr& addr) {
  uint16_t port = addr.port ^ uint16_t(kMagicCookie >> 16);
  uint32_t ip = addr.ip ^ kMagicCookie;
  uint8_t v[8] = {0, 1, uint8_t(port >> 8), uint8_t(port), uint8_t(ip >> 24), uint8_t(ip >> 16),
                  uint8_t(ip >> 8), uint8_t(ip)};
  return AddBytes(type, v);
}

Builder& Builder::AddIntegrity(std::span<const uint8_t> key) {
  // The length field must already count the MESSAGE-INTEGRITY attribute (24 bytes).
  uint16_t len = uint16_t(buf_.size() - 20 + 24);
  buf_[2] = uint8_t(len >> 8);
  buf_[3] = uint8_t(len);
  auto mac = HmacSha1(key, buf_);
  return AddBytes(kMessageIntegrity, mac);
}

Builder& Builder::AddFingerprint() {
  uint16_t len = uint16_t(buf_.size() - 20 + 8);
  buf_[2] = uint8_t(len >> 8);
  buf_[3] = uint8_t(len);
  return AddU32(kFingerprint, Crc32(buf_) ^ 0x5354554E);
}

bool IsStun(std::span<const uint8_t> d) {
  return d.size() >= 20 && (d[0] & 0xC0) == 0 && Get32(d.data() + 4) == kMagicCookie &&
         (Get16(d.data() + 2) % 4) == 0;
}

std::optional<Message> Parse(std::span<const uint8_t> d) {
  if (!IsStun(d)) return std::nullopt;
  uint16_t type = Get16(d.data());
  uint16_t len = Get16(d.data() + 2);
  if (size_t(len) + 20 > d.size()) return std::nullopt;
  Message m;
  m.cls = type & 0x0110;
  m.method = (type & 0x000F) | ((type & 0x00E0) >> 1) | ((type & 0x3E00) >> 2);
  std::memcpy(m.tx.data(), d.data() + 8, 12);
  size_t p = 20, end = 20 + len;
  while (p + 4 <= end) {
    uint16_t at = Get16(d.data() + p);
    uint16_t al = Get16(d.data() + p + 2);
    if (p + 4 + al > end) return std::nullopt;
    m.attrs.push_back({at, d.subspan(p + 4, al)});
    p += 4 + ((al + 3) & ~3u);
  }
  return m;
}

const Message::Attribute* Message::Find(uint16_t type) const {
  for (auto& a : attrs) {
    if (a.type == type) return &a;
  }
  return nullptr;
}

std::optional<Addr> Message::XorAddress(uint16_t type) const {
  auto* a = Find(type);
  if (!a || a->value.size() < 8 || a->value[1] != 1) return std::nullopt;
  Addr r;
  r.port = Get16(a->value.data() + 2) ^ uint16_t(kMagicCookie >> 16);
  r.ip = Get32(a->value.data() + 4) ^ kMagicCookie;
  return r;
}

std::optional<uint32_t> Message::U32(uint16_t type) const {
  auto* a = Find(type);
  if (!a || a->value.size() < 4) return std::nullopt;
  return Get32(a->value.data());
}

std::string Message::String(uint16_t type) const {
  auto* a = Find(type);
  if (!a) return {};
  return {reinterpret_cast<const char*>(a->value.data()), a->value.size()};
}

int Message::ErrorCode() const {
  auto* a = Find(kErrorCode);
  if (!a || a->value.size() < 4) return 0;
  return (a->value[2] & 7) * 100 + a->value[3];
}

std::array<uint8_t, 16> LongTermKey(const std::string& user, const std::string& realm,
                                    const std::string& pass) {
  std::string s = user + ":" + realm + ":" + pass;
  return Md5({reinterpret_cast<const uint8_t*>(s.data()), s.size()});
}

// ---- hashes -----------------------------------------------------------------------------------

std::array<uint8_t, 16> Md5(std::span<const uint8_t> data) {
  static const uint32_t K[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613,
      0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193,
      0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d,
      0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
      0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122,
      0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
      0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244,
      0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
      0xeb86d391};
  static const int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                            5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                            4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                            6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
  uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  std::vector<uint8_t> m(data.begin(), data.end());
  uint64_t bits = uint64_t(data.size()) * 8;
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int i = 0; i < 8; ++i) m.push_back(uint8_t(bits >> (8 * i)));
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[16];
    for (int i = 0; i < 16; ++i) {
      const uint8_t* p = &m[off + 4 * i];
      w[i] = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; ++i) {
      uint32_t f;
      int g;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) % 16;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) % 16;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) % 16;
      }
      uint32_t t = d;
      d = c;
      c = b;
      b = b + Rol(a + f + K[i] + w[g], S[i]);
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
  }
  std::array<uint8_t, 16> out;
  for (int i = 0; i < 16; ++i) out[i] = uint8_t(h[i / 4] >> (8 * (i % 4)));
  return out;
}

std::array<uint8_t, 20> Sha1(std::span<const uint8_t> data) {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  std::vector<uint8_t> m(data.begin(), data.end());
  uint64_t bits = uint64_t(data.size()) * 8;
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int i = 7; i >= 0; --i) m.push_back(uint8_t(bits >> (8 * i)));
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = Get32(&m[off + 4 * i]);
    for (int i = 16; i < 80; ++i) w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      uint32_t t = Rol(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = Rol(b, 30);
      b = a;
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
  std::array<uint8_t, 20> out;
  for (int i = 0; i < 20; ++i) out[i] = uint8_t(h[i / 4] >> (24 - 8 * (i % 4)));
  return out;
}

std::array<uint8_t, 20> HmacSha1(std::span<const uint8_t> key, std::span<const uint8_t> data) {
  std::array<uint8_t, 64> k{};
  if (key.size() > 64) {
    auto hk = Sha1(key);
    std::memcpy(k.data(), hk.data(), hk.size());
  } else {
    std::memcpy(k.data(), key.data(), key.size());
  }
  std::vector<uint8_t> inner(64 + data.size());
  for (int i = 0; i < 64; ++i) inner[i] = k[i] ^ 0x36;
  std::memcpy(inner.data() + 64, data.data(), data.size());
  auto ih = Sha1(inner);
  std::vector<uint8_t> outer(64 + 20);
  for (int i = 0; i < 64; ++i) outer[i] = k[i] ^ 0x5c;
  std::memcpy(outer.data() + 64, ih.data(), 20);
  return Sha1(outer);
}

uint32_t Crc32(std::span<const uint8_t> data) {
  uint32_t c = 0xFFFFFFFF;
  for (uint8_t b : data) {
    c ^= b;
    for (int i = 0; i < 8; ++i) c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
  }
  return ~c;
}

}  // namespace castle::net::stun
