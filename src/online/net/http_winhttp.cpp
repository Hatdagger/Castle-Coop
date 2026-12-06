// WinHTTP backend (Windows). Uses the system certificate store and proxy settings.
#include <windows.h>
#include <winhttp.h>

#include "http.h"

namespace castle::net {
namespace {

std::wstring Widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

class WinHttpClient final : public HttpClient {
 public:
  WinHttpClient() {
    session_ = WinHttpOpen(L"castle-coop/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  }
  ~WinHttpClient() override {
    if (session_) WinHttpCloseHandle(session_);
  }

  HttpResponse Request(const std::string& method, const std::string& url,
                       const std::vector<std::pair<std::string, std::string>>& headers,
                       const std::string& body, int timeout_ms) override {
    HttpResponse r;
    if (!session_) {
      r.error = "WinHttpOpen failed";
      return r;
    }
    std::wstring wurl = Widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
      r.error = "bad url";
      return r;
    }
    WinHttpSetTimeouts(session_, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    HINTERNET conn = WinHttpConnect(session_, host, uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, Widen(method).c_str(), path, nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                         : nullptr;
    std::wstring hdrs;
    for (auto& [k, v] : headers) hdrs += Widen(k + ": " + v + "\r\n");
    bool ok = req && WinHttpSendRequest(req, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
                                        DWORD(-1), const_cast<char*>(body.data()), DWORD(body.size()),
                                        DWORD(body.size()), 0) &&
              WinHttpReceiveResponse(req, nullptr);
    if (ok) {
      DWORD code = 0, size = sizeof(code);
      WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
      r.status = int(code);
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
        std::string chunk(avail, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(req, chunk.data(), avail, &read)) break;
        r.body.append(chunk.data(), read);
      }
    } else {
      r.error = "WinHTTP error " + std::to_string(GetLastError());
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    return r;
  }

 private:
  HINTERNET session_ = nullptr;
};

}  // namespace

std::unique_ptr<HttpClient> CreateHttpClient() { return std::make_unique<WinHttpClient>(); }

}  // namespace castle::net
