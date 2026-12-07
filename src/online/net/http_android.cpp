// Android backend: calls io.github.hatdagger.castlecoop.LobbyHttp (HttpURLConnection) through JNI,
// so TLS uses the system's certificate store and no TLS library ships in the APK.
// AndroidHttpInit must run once on a Java-created thread (SDL_main is one), because FindClass on
// a native thread cannot see the app's classes.
#include <jni.h>

#include <mutex>

#include "http.h"

namespace castle::net {

namespace {
JavaVM* g_vm = nullptr;
jclass g_class = nullptr;
jmethodID g_request = nullptr;

JNIEnv* AttachedEnv() {
  JNIEnv* env = nullptr;
  if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) return env;
  // Threads attached here stay attached until they exit; the engine's threads are long lived.
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  return env;
}

std::string FromJava(JNIEnv* env, jstring s) {
  if (!s) return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string r = c ? c : "";
  if (c) env->ReleaseStringUTFChars(s, c);
  return r;
}

// The Java side returns the body as ISO-8859-1, one char per byte, so binary bodies (QoS data)
// come through unchanged.
std::string BytesFromJava(JNIEnv* env, jstring s) {
  if (!s) return {};
  jsize n = env->GetStringLength(s);
  std::u16string chars(size_t(n), u'\0');
  env->GetStringRegion(s, 0, n, reinterpret_cast<jchar*>(chars.data()));
  std::string r(size_t(n), '\0');
  for (jsize i = 0; i < n; ++i) r[size_t(i)] = char(chars[size_t(i)] & 0xFF);
  return r;
}

class AndroidClient final : public HttpClient {
 public:
  HttpResponse Request(const std::string& method, const std::string& url,
                       const std::vector<std::pair<std::string, std::string>>& headers,
                       const std::string& body, int timeout_ms) override {
    HttpResponse r;
    if (!g_vm || !g_class) {
      r.error = "AndroidHttpInit was not called";
      return r;
    }
    JNIEnv* env = AttachedEnv();
    if (!env) {
      r.error = "could not attach thread to the JVM";
      return r;
    }
    env->PushLocalFrame(32);
    jclass string_class = env->FindClass("java/lang/String");
    jobjectArray hdrs = env->NewObjectArray(jsize(headers.size() * 2), string_class, nullptr);
    for (size_t i = 0; i < headers.size(); ++i) {
      env->SetObjectArrayElement(hdrs, jsize(i * 2), env->NewStringUTF(headers[i].first.c_str()));
      env->SetObjectArrayElement(hdrs, jsize(i * 2 + 1), env->NewStringUTF(headers[i].second.c_str()));
    }
    jbyteArray jbody = env->NewByteArray(jsize(body.size()));
    env->SetByteArrayRegion(jbody, 0, jsize(body.size()), reinterpret_cast<const jbyte*>(body.data()));
    auto result = static_cast<jobjectArray>(env->CallStaticObjectMethod(
        g_class, g_request, env->NewStringUTF(method.c_str()), env->NewStringUTF(url.c_str()), hdrs,
        jbody, jint(timeout_ms)));
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      r.error = "LobbyHttp threw";
    } else if (result && env->GetArrayLength(result) == 3) {
      r.status = std::atoi(FromJava(env, static_cast<jstring>(env->GetObjectArrayElement(result, 0))).c_str());
      r.body = BytesFromJava(env, static_cast<jstring>(env->GetObjectArrayElement(result, 1)));
      r.error = FromJava(env, static_cast<jstring>(env->GetObjectArrayElement(result, 2)));
    }
    env->PopLocalFrame(nullptr);
    return r;
  }
};

}  // namespace

bool AndroidHttpInit(void* jni_env) {
  auto* env = static_cast<JNIEnv*>(jni_env);
  if (g_class) return true;
  if (!env) return false;
  env->GetJavaVM(&g_vm);
  jclass local = env->FindClass("io/github/hatdagger/castlecoop/LobbyHttp");
  if (!local) {
    env->ExceptionClear();
    return false;
  }
  g_class = static_cast<jclass>(env->NewGlobalRef(local));
  g_request = env->GetStaticMethodID(
      g_class, "request",
      "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BI)[Ljava/lang/String;");
  return g_request != nullptr;
}

std::unique_ptr<HttpClient> CreateHttpClient() { return std::make_unique<AndroidClient>(); }

}  // namespace castle::net
