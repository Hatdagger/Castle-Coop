// Castle Coop netplay: a minimal blocking HTTPS client for the lobby API.
// Backends: libcurl (Linux), WinHTTP (Windows), HttpURLConnection through JNI (Android).
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace castle::net {

struct HttpResponse {
  int status = 0;     // 0 when the request did not reach the server.
  std::string body;
  std::string error;  // Transport error text when status is 0.
};

class HttpClient {
 public:
  virtual ~HttpClient() = default;
  virtual HttpResponse Request(const std::string& method, const std::string& url,
                               const std::vector<std::pair<std::string, std::string>>& headers,
                               const std::string& body, int timeout_ms) = 0;
};

std::unique_ptr<HttpClient> CreateHttpClient();

#if defined(__ANDROID__)
/** Android only: caches the Java helper class. Call once on a Java thread with its JNIEnv*. */
bool AndroidHttpInit(void* jni_env);
#endif

}  // namespace castle::net
