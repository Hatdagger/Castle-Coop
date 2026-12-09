// Castle Coop netplay: STUN (RFC 8489) and TURN (RFC 8656) messages, the subset the engine uses.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "udp.h"

namespace castle::net::stun {

constexpr uint32_t kMagicCookie = 0x2112A442;

enum Method : uint16_t {
  kBinding = 0x001,
  kAllocate = 0x003,
  kRefresh = 0x004,
  kSend = 0x006,
  kData = 0x007,
  kCreatePermission = 0x008,
};

enum Class : uint16_t {
  kRequest = 0x000,
  kIndication = 0x010,
  kSuccess = 0x100,
  kError = 0x110,
};

enum Attr : uint16_t {
  kMappedAddress = 0x0001,
  kUsername = 0x0006,
  kMessageIntegrity = 0x0008,
  kErrorCode = 0x0009,
  kLifetime = 0x000D,
  kXorPeerAddress = 0x0012,
  kDataAttr = 0x0013,
  kRealm = 0x0014,
  kNonce = 0x0015,
  kXorRelayedAddress = 0x0016,
  kRequestedTransport = 0x0019,
  kXorMappedAddress = 0x0020,
  kSoftware = 0x8022,
  kFingerprint = 0x8028,
};

using TxId = std::array<uint8_t, 12>;

TxId NewTxId();

/** Builds one message. Attributes are appended in call order. */
class Builder {
 public:
  Builder(uint16_t method, uint16_t cls, const TxId& tx);
  Builder& AddBytes(uint16_t type, std::span<const uint8_t> value);
  Builder& AddString(uint16_t type, const std::string& value);
  Builder& AddU32(uint16_t type, uint32_t value);
  Builder& AddXorAddress(uint16_t type, const Addr& addr);
  /** Adds MESSAGE-INTEGRITY with the long-term key; call after every other attribute. */
  Builder& AddIntegrity(std::span<const uint8_t> key);
  Builder& AddFingerprint();
  const std::vector<uint8_t>& bytes() const { return buf_; }

 private:
  void SetLength();
  std::vector<uint8_t> buf_;
};

struct Message {
  uint16_t method = 0;
  uint16_t cls = 0;
  TxId tx{};
  struct Attribute {
    uint16_t type;
    std::span<const uint8_t> value;
  };
  std::vector<Attribute> attrs;

  const Attribute* Find(uint16_t type) const;
  std::optional<Addr> XorAddress(uint16_t type) const;
  std::optional<uint32_t> U32(uint16_t type) const;
  std::string String(uint16_t type) const;
  /** The error code number (such as 401), or 0. */
  int ErrorCode() const;
};

/** True when the datagram looks like a STUN message (zero top bits and the magic cookie). */
bool IsStun(std::span<const uint8_t> data);
/** Parses a datagram; the result points into `data`. */
std::optional<Message> Parse(std::span<const uint8_t> data);

/** MD5(username ":" realm ":" password), the long-term credential key. */
std::array<uint8_t, 16> LongTermKey(const std::string& user, const std::string& realm,
                                    const std::string& pass);

// Hash primitives, exposed for tests.
std::array<uint8_t, 16> Md5(std::span<const uint8_t> data);
std::array<uint8_t, 20> Sha1(std::span<const uint8_t> data);
std::array<uint8_t, 20> HmacSha1(std::span<const uint8_t> key, std::span<const uint8_t> data);
uint32_t Crc32(std::span<const uint8_t> data);

}  // namespace castle::net::stun
