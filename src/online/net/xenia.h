// Castle Coop netplay: client for Xenia Netplay's web services (Xenia-WebServices).
//
// The Xenia Canary netplay fork (AdrianCassar/xenia-canary, "Netplay" builds) registers each
// player and session with a small REST server, then the game sends its own UDP packets
// straight to the other player's public IP address. This client speaks the same API, so our
// port and Xenia Netplay share one server and can see each other's sessions. See
// docs/ONLINE.md, "Xenia Netplay".
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.h"

namespace castle::net {

using json = nlohmann::json;

/** The public server the Xenia Netplay builds use by default. */
inline constexpr const char* kXeniaPublicServer = "https://xenia-netplay-2a0298c0e3f4.herokuapp.com/";

struct XeniaResult {
  int status = 0;  // HTTP status, 0 when the server was unreachable.
  std::string body;
  std::string error;
  bool ok() const { return status >= 200 && status < 300; }
  /** The body parsed as JSON, or null. */
  json Json() const;
};

class XeniaApi {
 public:
  /**
   * True for the online.lobby values that select Xenia Netplay: "xenia" (the public server) or
   * "xenia:<url>" (for example xenia:http://192.168.0.10:36000).
   */
  static bool IsXeniaLobby(const std::string& lobby);

  XeniaApi(const std::string& lobby, uint32_t title_id);

  /** The server's base URL, ending with a slash. */
  const std::string& base() const { return base_; }

  /** path is relative to the base, for example "whoami" or Title("/sessions"). */
  XeniaResult Request(const std::string& method, const std::string& path,
                      const std::string& body = {}, const char* content_type = "application/json",
                      int timeout_ms = 5000);
  XeniaResult Post(const std::string& path, const json& body, int timeout_ms = 5000) {
    return Request("POST", path, body.dump(), "application/json", timeout_ms);
  }
  XeniaResult Get(const std::string& path, int timeout_ms = 5000) {
    return Request("GET", path, {}, nullptr, timeout_ms);
  }

  /** "title/58410A7A" + rest. */
  std::string Title(const std::string& rest) const;

 private:
  std::string base_;
  uint32_t title_id_;
  std::unique_ptr<HttpClient> http_;
};

std::string Base64Encode(const uint8_t* data, size_t size);
std::vector<uint8_t> Base64Decode(const std::string& text);

/** 12 upper-case hex digits, the form the server stores. */
std::string MacToString(const std::array<uint8_t, 6>& mac);
std::optional<std::array<uint8_t, 6>> ParseMac(const std::string& text);
/** 16 upper-case hex digits (XUIDs and machine ids). */
std::string Hex64Upper(uint64_t v);

/**
 * A session property or context in Xenia's wire form (xam::Property::Serialize): the id as a
 * little-endian u32, then X_USER_DATA (type byte, 7 bytes of padding, 8-byte big-endian union),
 * base64 encoded. Only numeric types are supported. value holds the raw value bits: the low 32
 * bits for 4-byte types and contexts.
 */
struct XeniaProperty {
  uint32_t id = 0;
  bool context = false;
  uint64_t value = 0;
};
std::string XeniaPropertyToBase64(const XeniaProperty& p);
std::optional<XeniaProperty> XeniaPropertyFromBase64(const std::string& text);

}  // namespace castle::net
