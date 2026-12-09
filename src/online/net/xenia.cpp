#include "xenia.h"

#include <cctype>
#include <cstdio>

namespace castle::net {

namespace {

constexpr const char* kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int Base64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

uint8_t PropertyType(uint32_t id) { return uint8_t((id >> 28) & 0xF); }
bool IsEightByte(uint8_t type) { return type == 2 || type == 3 || type == 7; }  // INT64, DOUBLE, DATETIME

}  // namespace

json XeniaResult::Json() const { return json::parse(body, nullptr, false); }

bool XeniaApi::IsXeniaLobby(const std::string& lobby) {
  return lobby == "xenia" || lobby.rfind("xenia:", 0) == 0;
}

XeniaApi::XeniaApi(const std::string& lobby, uint32_t title_id) : title_id_(title_id) {
  base_ = lobby.size() > 6 ? lobby.substr(6) : kXeniaPublicServer;
  // Xenia's own setting takes "host:port/" without a scheme.
  if (base_.find("://") == std::string::npos) base_ = "http://" + base_;
  if (base_.back() != '/') base_ += '/';
  http_ = CreateHttpClient();
}

std::string XeniaApi::Title(const std::string& rest) const {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%08X", title_id_);
  return std::string("title/") + buf + rest;
}

XeniaResult XeniaApi::Request(const std::string& method, const std::string& path,
                              const std::string& body, const char* content_type, int timeout_ms) {
  std::vector<std::pair<std::string, std::string>> headers;
  if (content_type) headers.emplace_back("Content-Type", content_type);
  headers.emplace_back("Accept", "application/json");
  auto r = http_->Request(method, base_ + path, headers, body, timeout_ms);
  return {r.status, std::move(r.body), std::move(r.error)};
}

std::string Base64Encode(const uint8_t* data, size_t size) {
  std::string out;
  out.reserve((size + 2) / 3 * 4);
  for (size_t i = 0; i < size; i += 3) {
    uint32_t v = uint32_t(data[i]) << 16 | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0) |
                 (i + 2 < size ? data[i + 2] : 0);
    out += kAlphabet[(v >> 18) & 63];
    out += kAlphabet[(v >> 12) & 63];
    out += i + 1 < size ? kAlphabet[(v >> 6) & 63] : '=';
    out += i + 2 < size ? kAlphabet[v & 63] : '=';
  }
  return out;
}

std::vector<uint8_t> Base64Decode(const std::string& text) {
  std::vector<uint8_t> out;
  uint32_t bits = 0;
  int n = 0;
  for (char c : text) {
    int v = Base64Value(c);
    if (v < 0) continue;
    bits = (bits << 6) | uint32_t(v);
    n += 6;
    if (n >= 8) {
      n -= 8;
      out.push_back(uint8_t(bits >> n));
    }
  }
  return out;
}

std::string MacToString(const std::array<uint8_t, 6>& mac) {
  char buf[13];
  std::snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
                mac[5]);
  return buf;
}

std::optional<std::array<uint8_t, 6>> ParseMac(const std::string& text) {
  std::string hex;
  for (char c : text) {
    if (std::isxdigit(static_cast<unsigned char>(c))) hex += c;
  }
  if (hex.size() != 12) return std::nullopt;
  std::array<uint8_t, 6> mac{};
  for (int i = 0; i < 6; ++i) mac[i] = uint8_t(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
  return mac;
}

std::string Hex64Upper(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(v));
  return buf;
}

std::string XeniaPropertyToBase64(const XeniaProperty& p) {
  uint8_t b[20] = {};
  b[0] = uint8_t(p.id);
  b[1] = uint8_t(p.id >> 8);
  b[2] = uint8_t(p.id >> 16);
  b[3] = uint8_t(p.id >> 24);
  uint8_t type = p.context ? 0 : PropertyType(p.id);
  b[4] = type;
  if (IsEightByte(type)) {
    for (int i = 0; i < 8; ++i) b[12 + i] = uint8_t(p.value >> (56 - 8 * i));
  } else {
    for (int i = 0; i < 4; ++i) b[12 + i] = uint8_t(p.value >> (24 - 8 * i));
  }
  return Base64Encode(b, sizeof(b));
}

std::optional<XeniaProperty> XeniaPropertyFromBase64(const std::string& text) {
  auto b = Base64Decode(text);
  if (b.size() < 16) return std::nullopt;
  XeniaProperty p;
  p.id = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  uint8_t type = b[4];
  if (type == 4 || type == 6) return std::nullopt;  // strings and blobs are not kept
  p.context = type == 0;
  if (IsEightByte(type) && b.size() >= 20) {
    for (int i = 0; i < 8; ++i) p.value = p.value << 8 | b[12 + i];
  } else {
    for (int i = 0; i < 4; ++i) p.value = p.value << 8 | b[12 + i];
  }
  return p;
}

}  // namespace castle::net
