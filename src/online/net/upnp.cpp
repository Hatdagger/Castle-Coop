#include "upnp.h"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <set>
#include <vector>

#include "http.h"
#include "udp.h"

namespace castle::net {

namespace {

constexpr uint32_t kSsdpIp = 0xEFFFFFFA;  // 239.255.255.250
constexpr uint16_t kSsdpPort = 1900;

std::string Lower(std::string s) {
  for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

/** The text of the first <tag>...</tag> at or after pos (namespace prefixes allowed). */
std::string Tag(const std::string& xml, const std::string& tag, size_t pos = 0, size_t* end = nullptr) {
  std::string lx = Lower(xml), lt = Lower(tag);
  for (size_t at = pos; (at = lx.find(lt + ">", at)) != std::string::npos; ++at) {
    // Accept <tag> and <prefix:tag>.
    size_t open = lx.rfind('<', at);
    if (open == std::string::npos || lx[open + 1] == '/') continue;
    std::string name = lx.substr(open + 1, at - open - 1);
    if (!name.empty() && name.back() != ':') continue;
    size_t start = at + lt.size() + 1;
    size_t close = lx.find("</", start);
    if (close == std::string::npos) return {};
    if (end) *end = close;
    std::string v = xml.substr(start, close - start);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
    return v;
  }
  return {};
}

/** "http://host:port" of a URL. */
std::string Origin(const std::string& url) {
  size_t s = url.find("://");
  if (s == std::string::npos) return {};
  size_t slash = url.find('/', s + 3);
  return slash == std::string::npos ? url : url.substr(0, slash);
}

std::string HostOf(const std::string& url) {
  std::string o = Origin(url);
  size_t s = o.find("://");
  std::string hp = s == std::string::npos ? o : o.substr(s + 3);
  size_t colon = hp.find(':');
  return colon == std::string::npos ? hp : hp.substr(0, colon);
}

int CommonPrefix(uint32_t a, uint32_t b) {
  int n = 0;
  for (int i = 31; i >= 0 && ((a >> i) & 1) == ((b >> i) & 1); --i) ++n;
  return n;
}

struct SoapResult {
  int status = 0;
  std::string body;
};

SoapResult Soap(const UpnpPortMapper::Gateway& gw, const std::string& action, const std::string& args) {
  std::string body =
      "<?xml version=\"1.0\"?>\r\n"
      "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
      "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
      "<u:" + action + " xmlns:u=\"" + gw.service_type + "\">" + args + "</u:" + action +
      "></s:Body></s:Envelope>\r\n";
  auto http = CreateHttpClient();
  auto r = http->Request("POST", gw.control_url,
                         {{"Content-Type", "text/xml; charset=\"utf-8\""},
                          {"SOAPAction", "\"" + gw.service_type + "#" + action + "\""}},
                         body, 4000);
  return {r.status, r.body};
}

int SoapError(const SoapResult& r) {
  if (r.status == 200) return 0;
  if (r.status == 0) return -1;
  std::string code = Tag(r.body, "errorCode");
  return code.empty() ? r.status : std::atoi(code.c_str());
}

}  // namespace

bool UpnpPortMapper::Discover(Gateway& gw, int timeout_ms, std::string* error) {
  InitSockets();
  UdpSocket sock;
  if (!sock.Open(0, 0)) {
    if (error) *error = "could not open a UDP socket";
    return false;
  }
  for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                         "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                         "urn:schemas-upnp-org:service:WANIPConnection:1",
                         "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
    std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n") +
                      "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " + st + "\r\n\r\n";
    sock.SendTo({kSsdpIp, kSsdpPort}, {reinterpret_cast<const uint8_t*>(msg.data()), msg.size()});
  }
  std::vector<std::string> locations;
  std::set<std::string> seen;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  auto http = CreateHttpClient();
  while (std::chrono::steady_clock::now() < deadline) {
    const UdpSocket* socks[] = {&sock};
    UdpSocket::WaitReadable(socks, 100);
    Addr from;
    uint8_t buf[2048];
    int n;
    while ((n = sock.RecvFrom(from, buf)) > 0) {
      std::string reply(reinterpret_cast<char*>(buf), size_t(n));
      std::string lr = Lower(reply);
      size_t at = lr.find("\nlocation:");
      if (at == std::string::npos) continue;
      size_t start = at + 10, eol = reply.find('\r', start);
      std::string loc = reply.substr(start, eol == std::string::npos ? std::string::npos : eol - start);
      while (!loc.empty() && loc.front() == ' ') loc.erase(loc.begin());
      if (seen.insert(loc).second) locations.push_back(loc);
    }
    // Try each device as soon as it answers.
    while (!locations.empty()) {
      std::string loc = locations.front();
      locations.erase(locations.begin());
      auto d = http->Request("GET", loc, {}, {}, 3000);
      if (d.status != 200) continue;
      for (const char* kind : {"WANIPConnection", "WANPPPConnection"}) {
        size_t pos = 0;
        for (;;) {
          size_t end = 0;
          std::string type = Tag(d.body, "serviceType", pos, &end);
          if (type.empty()) break;
          pos = end;
          if (type.find(kind) == std::string::npos) continue;
          std::string ctl = Tag(d.body, "controlURL", pos);
          if (ctl.empty()) continue;
          std::string base = Tag(d.body, "URLBase");
          std::string origin = Origin(base.empty() ? loc : base);
          if (ctl.rfind("http", 0) != 0) ctl = origin + (ctl.front() == '/' ? "" : "/") + ctl;
          gw.control_url = ctl;
          gw.service_type = type;
          uint32_t router = ResolveIPv4(HostOf(ctl)).value_or(from.ip);
          gw.local_ip = 0;
          int best = -1;
          for (uint32_t ip : LocalIPv4Addresses()) {
            int c = CommonPrefix(ip, router);
            if (c > best) best = c, gw.local_ip = ip;
          }
          if (gw.local_ip) return true;
        }
      }
    }
  }
  if (error) *error = seen.empty() ? "no UPnP router answered" : "no router offered port mapping";
  return false;
}

int UpnpPortMapper::AddMapping(const Gateway& gw, uint16_t external_port, uint16_t internal_port,
                               const std::string& description, uint32_t lease_seconds) {
  std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(external_port) +
                     "</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" +
                     std::to_string(internal_port) + "</NewInternalPort><NewInternalClient>" +
                     IpToString(gw.local_ip) + "</NewInternalClient><NewEnabled>1</NewEnabled>"
                     "<NewPortMappingDescription>" + description + "</NewPortMappingDescription>"
                     "<NewLeaseDuration>" + std::to_string(lease_seconds) + "</NewLeaseDuration>";
  return SoapError(Soap(gw, "AddPortMapping", args));
}

int UpnpPortMapper::DeleteMapping(const Gateway& gw, uint16_t external_port) {
  std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(external_port) +
                     "</NewExternalPort><NewProtocol>UDP</NewProtocol>";
  return SoapError(Soap(gw, "DeletePortMapping", args));
}

std::string UpnpPortMapper::ExternalIp(const Gateway& gw) {
  auto r = Soap(gw, "GetExternalIPAddress", "");
  return r.status == 200 ? Tag(r.body, "NewExternalIPAddress") : std::string();
}

void UpnpPortMapper::Start(uint16_t external_port, uint16_t internal_port, std::string description) {
  Stop();
  stop_ = false;
  thread_ = std::thread([this, external_port, internal_port, d = std::move(description)] {
    Run(external_port, internal_port, d);
  });
}

void UpnpPortMapper::Stop() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void UpnpPortMapper::Run(uint16_t external_port, uint16_t internal_port, std::string description) {
  Gateway gw;
  std::string error;
  if (!Discover(gw, 3000, &error)) {
    log_("UPnP: " + error + "; forward UDP " + std::to_string(external_port) + " to port " +
         std::to_string(internal_port) + " of this machine by hand to host games");
    return;
  }
  // Permanent mapping first; routers that only grant timed leases (error 725) get one hour,
  // renewed every half hour.
  uint32_t lease = 0;
  int rc = AddMapping(gw, external_port, internal_port, description, lease);
  if (rc == 725) rc = AddMapping(gw, external_port, internal_port, description, lease = 3600);
  if (rc != 0) {
    log_("UPnP: the router (" + gw.control_url + ") refused to open UDP " + std::to_string(external_port) +
         " (error " + std::to_string(rc) + (rc == 718 ? ", already used by another machine" : "") +
         "); forward it by hand to host games");
    return;
  }
  std::string ext = ExternalIp(gw);
  log_("UPnP: opened UDP " + std::to_string(external_port) + " on the router" +
       (ext.empty() ? std::string() : " (" + ext + ")") + " -> " + IpToString(gw.local_ip) + ":" +
       std::to_string(internal_port));
  std::unique_lock lock(mutex_);
  while (!stop_) {
    if (lease) {
      if (cv_.wait_for(lock, std::chrono::seconds(lease / 2), [this] { return stop_; })) break;
      lock.unlock();
      AddMapping(gw, external_port, internal_port, description, lease);
      lock.lock();
    } else {
      cv_.wait(lock, [this] { return stop_; });
    }
  }
  lock.unlock();
  int d = DeleteMapping(gw, external_port);
  log_("UPnP: closed UDP " + std::to_string(external_port) + " on the router" +
       (d == 0 ? "" : " (error " + std::to_string(d) + ")"));
}

}  // namespace castle::net
