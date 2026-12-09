// Castle Coop online play for Harmony of Despair: the ReXGlue net provider.
//
// It gives the game a Live identity and answers the XSession messages (create, join, search,
// details...). Two backends:
//  - castle_net (online.lobby = a lobby URL, or lan): XNet addresses are virtual 10.x addresses
//    of the castle_net engine, which carries game packets (direct, hole punched or relayed).
//  - Xenia Netplay (online.lobby = xenia or xenia:<url>): sessions go to a Xenia-WebServices
//    server and the game sends its packets straight to the other player's public IP, exactly
//    as the Xenia Canary netplay fork does, so the two can play together.
// See docs/ONLINE.md.
#pragma once

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <optional>
#include <string>
#include <vector>

#include <rex/setting.h>
#include <rex/xam/net_provider.h>

#include "net/engine.h"
#include "net/upnp.h"
#include "net/xenia.h"

namespace castle {

class OnlineSettings : public rex::SettingOwner {
 public:
  OnlineSettings() : SettingOwner("online") {}

  REX_SETTING(bool, enabled, false, "Play online (through the lobby) or on the local network", rex::kInitOnly);
  REX_SETTING(std::string, lobby, "",
              "xenia (Xenia Netplay's public server), xenia:<url> (another Xenia-WebServices server), "
              "lan (local network, no server), or a Castle Coop lobby URL",
              rex::kInitOnly);
  REX_SETTING(std::string, gamertag, "Player",
              "Name other players see (15 characters at most); left at Player, the profile name "
              "(kernel.gamertag) is used",
              rex::kInitOnly);
  REX_SETTING(u32, udp_port, 0,
              "UDP port for game traffic, 0 picks one (Xenia Netplay: the local port for the game's "
              "port 1000, 0 means 1000 on Windows and 41000 elsewhere)",
              rex::kInitOnly);
  REX_SETTING(bool, upnp, true,
              "Xenia Netplay: open UDP port 1000 on the router with UPnP so others can join your games",
              rex::kInitOnly);
  REX_SETTING(bool, relay_only, false, "Send everything through the relay (for testing)",
              rex::kInitOnly);
};

class HodOnline final : public rex::xam::INetProvider {
 public:
  explicit HodOnline(const OnlineSettings& settings);
  ~HodOnline() override;

  /** Starts the engine and installs the provider. Logs and stays offline on failure. */
  void Start(const std::filesystem::path& user_root, const std::string& profile_name = {});
  void Stop();

  // INetProvider
  bool IsOnline() override;
  std::optional<rex::u64> OnlineXuid() override;
  std::optional<std::string> Gamertag() override;
  void PrepareBind(rex::u32 socket, rex::u32& ip, rex::u16& port) override;
  void OnBound(rex::u32 socket, rex::u16 requested_port, rex::u16 actual_port) override;
  void OnClosed(rex::u32 socket) override;
  void TranslateSend(rex::u32& ip, rex::u16& port) override;
  void TranslateRecv(rex::u32& ip, rex::u16& port) override;
  std::optional<rex::u32> GetTitleXnAddr(rex::xam::NetXnAddr& addr) override;
  std::optional<rex::u32> XnAddrToInAddr(const rex::xam::NetXnAddr& addr) override;
  bool InAddrToXnAddr(rex::u32 in_addr, rex::xam::NetXnAddr& addr) override;
  bool Connect(rex::u32 in_addr) override;
  std::optional<rex::u32> GetConnectStatus(rex::u32 in_addr) override;
  std::optional<rex::u32> QosListen(rex::u64 kid, const std::vector<rex::u8>& data,
                                    rex::u32 flags) override;
  std::optional<QosResult> QosLookup(rex::u64 kid, const rex::xam::NetXnAddr& host) override;
  std::optional<rex::u32> HandleMessage(rex::u32 app, rex::u32 message, rex::u32 buffer_ptr,
                                        rex::u32 buffer_length) override;

  /** Writes an XNADDR for a virtual address, in guest layout (36 bytes). Public for tests. */
  static void WriteXnAddr(rex::u8* out, const rex::xam::NetXnAddr& addr);

 private:
  struct Property {
    rex::u32 id;
    bool context;
    rex::u64 value;  // Raw big-endian value bits: 4 or 8 bytes by type.
  };
  struct LocalSession {
    rex::u64 id = 0;
    rex::u32 flags = 0;
    bool host = false;
    bool online = false;
    rex::u32 public_slots = 0, private_slots = 0;
    rex::u64 nonce = 0;
    rex::u32 state = 0;  // XSESSION_STATE
    std::vector<rex::u8> info;  // XSESSION_INFO, 0x3C bytes.
    rex::u32 host_vip = 0;
    std::string props_sent;  // Xenia mode: the property list last sent to the server
  };

  rex::xam::NetXnAddr XnAddrFor(rex::u32 vip) const;
  bool StartXenia();
  /** Our XNADDR in Xenia Netplay mode: public IP, port 36000 and our MAC, like the fork. */
  rex::xam::NetXnAddr XeniaXnAddr(rex::u32 ip, const std::array<rex::u8, 6>& mac) const;
  /** The XNADDR of a session from the Xenia server (hostAddress, macAddress, port). */
  rex::xam::NetXnAddr XeniaSessionXnAddr(const net::json& session) const;
  void XeniaPostProperties(rex::u64 session_id);
  /** Search results from the Xenia server, converted to the castle lobby's shape. */
  net::json XeniaSessions(const net::json& list);
  std::optional<rex::u32> HandleXgi(rex::u32 message, rex::u32 buf);
  rex::u32 SessionCreate(rex::u32 buf);
  rex::u32 SessionDelete(rex::u32 buf);
  rex::u32 SessionJoinLeave(rex::u32 buf, bool join);
  rex::u32 SessionStartEnd(rex::u32 buf, bool start);
  rex::u32 SessionModify(rex::u32 buf);
  rex::u32 SessionSearch(rex::u32 buf);
  rex::u32 SessionSearchById(rex::u32 buf);
  rex::u32 SessionDetails(rex::u32 buf);
  rex::u32 SessionArbitration(rex::u32 buf);
  void CaptureContext(rex::u32 buf);
  void CaptureProperty(rex::u32 buf);
  /** Writes search results for lobby sessions into a guest buffer. */
  rex::u32 WriteSearchResults(const net::json& sessions, rex::u32 max_results, rex::u32 buffer,
                              rex::u32 buffer_size);
  net::json PropertiesJson();
  void UpdateInSession();

  const OnlineSettings& settings_;
  std::unique_ptr<net::Engine> engine_;
  // Xenia Netplay mode.
  std::unique_ptr<net::XeniaApi> xenia_;
  std::unique_ptr<net::UpnpPortMapper> upnp_;
  bool xenia_online_ = false;
  rex::u32 public_ip_ = 0;
  std::array<rex::u8, 6> mac_{};
  rex::u16 xenia_bind_port_ = 1000;
  std::map<rex::u32, rex::xam::NetXnAddr> xn_cache_;  // players/find results by IP
  std::map<rex::u32, rex::u16> peer_port_;  // real source port of peers not on port 1000
  rex::u64 machine_id_ = 0;
  rex::u64 xuid_ = 0;
  std::string gamertag_;

  std::mutex mutex_;
  std::map<rex::u32, LocalSession> sessions_;  // By session object address.
  std::map<rex::u32, Property> properties_;    // Contexts and properties of user 0.
  std::map<rex::u32, rex::u32> connect_status_;  // last XNetGetConnectStatus per address, for the log
  std::set<rex::u32> traced_recv_;  // addresses whose first datagram was logged
};

}  // namespace castle
