# castle_net: the netplay engine (lobby client, STUN, hole punching, TURN relay).
# It does not depend on the ReXGlue SDK, so it builds and tests on its own:
#   cmake -S src/online -B out/online -G Ninja && cmake --build out/online
cmake_minimum_required(VERSION 3.25)
if (NOT DEFINED PROJECT_NAME)
  project(castle_net LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CASTLE_NET_STANDALONE ON)
endif ()

# nlohmann/json: the SDK carries it (through inja); otherwise download the single header.
find_path(CASTLE_NLOHMANN_INCLUDE nlohmann/json.hpp
  HINTS "${REXSDK_DIR}/thirdparty/inja/third_party/include" "${rexglue_DIR}/../../../include")
if (NOT CASTLE_NLOHMANN_INCLUDE)
  set(_json "${CMAKE_BINARY_DIR}/_deps/nlohmann/include/nlohmann/json.hpp")
  if (NOT EXISTS "${_json}")
    file(DOWNLOAD https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp "${_json}"
      EXPECTED_HASH SHA256=aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63)
  endif ()
  set(CASTLE_NLOHMANN_INCLUDE "${CMAKE_BINARY_DIR}/_deps/nlohmann/include" CACHE PATH "" FORCE)
endif ()

add_library(castle_net STATIC
  net/udp.cpp
  net/stun.cpp
  net/lobby.cpp
  net/lan.cpp
  net/xenia.cpp
  net/upnp.cpp
  net/engine.cpp)
target_include_directories(castle_net PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CASTLE_NLOHMANN_INCLUDE}")
set_target_properties(castle_net PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (WIN32)
  target_sources(castle_net PRIVATE net/http_winhttp.cpp)
  target_link_libraries(castle_net PUBLIC ws2_32 iphlpapi winhttp)
elseif (ANDROID)
  target_sources(castle_net PRIVATE net/http_android.cpp)
else ()
  find_package(CURL REQUIRED)
  target_sources(castle_net PRIVATE net/http_curl.cpp)
  target_link_libraries(castle_net PUBLIC CURL::libcurl)
endif ()
find_package(Threads REQUIRED)
target_link_libraries(castle_net PUBLIC Threads::Threads)

if (CASTLE_NET_STANDALONE OR CASTLE_NET_TOOLS)
  add_executable(castle_net_peer tools/castle_net_peer.cpp)
  target_link_libraries(castle_net_peer PRIVATE castle_net)
  add_executable(castle_net_unit tools/castle_net_unit.cpp)
  target_link_libraries(castle_net_unit PRIVATE castle_net)
endif ()
