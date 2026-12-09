// castlecoop - the Linux launcher (Steam Deck, Linux PCs).
//
// It does for Linux what the Android launcher does: it builds the game pack from the player's own
// game packages (hod_builder, with the compiler that ships in kit/), keeps the options and starts
// the game with them. Every screen works with a controller alone (D-pad / stick, A, B, X, Y, Start),
// so it runs in Steam Deck Game Mode (gamescope) with no mouse or keyboard. A keyboard works too.
//
// Layout of the app folder (scripts/package_linux.sh):
//   castlecoop            starts bin/castlecoop
//   bin/                  castlecoop, hod, hod_builder, rexglue
//   lib/                  SDK and SDL3 libraries
//   kit/                  builder kit: clang, lld, sysroot, SDK headers (scripts/make_builder_kit.py)
//   share/                font
// The player's data goes to $XDG_DATA_HOME/CastleCoop (~/.local/share/CastleCoop), or to
// $CASTLECOOP_DATA when set:
//   pack/                 the game pack (libhod_game.so, libhod_DLL_*.so, hod_game_pack.txt)
//   game/                 unpacked game files: assets, assets_update, user (DLC and saves)
//   logs/                 the game's logs and the last build's log
//   launcher.ini          options
//   args.txt              extra game flags, one per line (optional)

#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

extern char** environ;

#ifndef CASTLE_VERSION
#define CASTLE_VERSION "0.0.0"
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kReleasesUrl =
    "https://api.github.com/repos/Hatdagger/Castle-Coop/releases/latest";
constexpr size_t kMaxName = 15;
constexpr size_t kMaxServer = 120;

// ---- paths -------------------------------------------------------------------------------------

fs::path AppDir() {
  std::error_code ec;
  fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  return exe.parent_path().parent_path();  // bin/castlecoop -> app folder
}

fs::path DataDir() {
  if (const char* d = std::getenv("CASTLECOOP_DATA"); d && *d) return d;
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return fs::path(x) / "CastleCoop";
  const char* home = std::getenv("HOME");
  return fs::path(home ? home : "/tmp") / ".local" / "share" / "CastleCoop";
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::map<std::string, std::string> ReadKeyValues(const fs::path& p) {
  std::map<std::string, std::string> kv;
  std::ifstream in(p);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t eq = line.find('=');
    if (eq == std::string::npos || line[0] == '#') continue;
    kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return kv;
}

// ---- options -----------------------------------------------------------------------------------

struct Options {
  std::string name;  // empty until the player picks one
  int scale = 1;     // 1 = 1080p, 2 = 2160p (the game draws at 1080p itself)
  bool keep_shape = true;
  bool vsync = true;
  bool fxaa = false;
  bool show_fps = false;
  bool skip_copies = true;
  bool fullscreen = true;
  std::string online = "off";  // off, xenia, lan, custom
  std::string server;
  bool upnp = true;
  int players = 1;  // 2-4 = split screen on this machine (castle_splitscreen)

  void Load(const fs::path& p) {
    auto kv = ReadKeyValues(p);
    auto b = [&](const char* k, bool& v) {
      if (kv.count(k)) v = kv[k] == "1" || kv[k] == "true";
    };
    if (kv.count("name")) name = kv["name"];
    if (kv.count("scale")) scale = std::clamp(std::atoi(kv["scale"].c_str()), 1, 2);
    b("keep_shape", keep_shape);
    b("vsync", vsync);
    b("fxaa", fxaa);
    b("show_fps", show_fps);
    b("skip_copies", skip_copies);
    b("fullscreen", fullscreen);
    b("upnp", upnp);
    if (kv.count("online")) online = kv["online"];
    if (kv.count("server")) server = kv["server"];
    if (kv.count("players")) players = std::clamp(std::atoi(kv["players"].c_str()), 1, 4);
  }

  void Save(const fs::path& p) const {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p.string() + ".tmp");
    out << "name=" << name << "\nscale=" << scale << "\nkeep_shape=" << keep_shape
        << "\nvsync=" << vsync << "\nfxaa=" << fxaa << "\nshow_fps=" << show_fps
        << "\nskip_copies=" << skip_copies << "\nfullscreen=" << fullscreen
        << "\nonline=" << online << "\nserver=" << server << "\nupnp=" << upnp << "\nplayers=" << players << "\n";
    out.close();
    fs::rename(p.string() + ".tmp", p, ec);
  }

  std::string DisplayName() const { return name.empty() ? "Player" : name; }

  std::vector<std::string> GameArgs() const {
    auto tf = [](bool v) { return std::string(v ? "true" : "false"); };
    std::vector<std::string> a;
    a.push_back("--kernel.gamertag=" + DisplayName());
    a.push_back("--online.gamertag=" + DisplayName());
    a.push_back("--gpu.resolution_scale_x=" + std::to_string(scale));
    a.push_back("--gpu.resolution_scale_y=" + std::to_string(scale));
    a.push_back(std::string("--gpu.xenos.swap_post_effect=") + (fxaa ? "fxaa" : "none"));
    a.push_back("--gpu.vsync=" + tf(vsync));
    a.push_back("--gpu.xenos.skip_color_depth_transfers=" + tf(skip_copies));
    a.push_back("--ui.fullscreen=" + tf(fullscreen));
    a.push_back("--ui.title=Castle Coop");
    a.push_back(std::string("--ui.aspect_ratio=") + (keep_shape ? "16:9" : "stretch"));
    a.push_back("--online.enabled=" + tf(online != "off"));
    if (online == "lan") a.push_back("--online.lobby=lan");
    else if (online == "custom" && !server.empty()) a.push_back("--online.lobby=xenia:" + server);
    else if (online != "off") a.push_back("--online.lobby=xenia");
    a.push_back("--online.upnp=" + tf(upnp));
    return a;
  }
};

const char* OnlineLabel(const std::string& m) {
  if (m == "xenia") return "Xenia Netplay (internet)";
  if (m == "lan") return "LAN (same network)";
  if (m == "custom") return "Custom Xenia Netplay server";
  return "Off";
}

// ---- game pack state ---------------------------------------------------------------------------

struct PackState {
  bool files = false;  // unpacked game files present
  bool pack = false;   // complete pack present
  bool fits = false;   // built for this app's libraries
  std::string built;   // when
};

PackState CheckPack(const fs::path& app, const fs::path& data) {
  PackState s;
  std::error_code ec;
  s.files = fs::is_regular_file(data / "game" / "assets" / "default.xex", ec);
  const fs::path stamp = data / "pack" / "hod_game_pack.txt";
  if (!fs::is_regular_file(stamp, ec) || !fs::is_regular_file(data / "pack" / "libhod_game.so", ec)) {
    return s;
  }
  s.pack = true;
  auto st = ReadKeyValues(stamp);
  auto kit = ReadKeyValues(app / "kit" / "kit.txt");
  s.fits = st["abi"] == kit["abi"] && st["target"] == kit["target"];
  if (st.count("built")) {
    time_t t = std::atoll(st["built"].c_str());
    char buf[64];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", std::localtime(&t));
    s.built = buf;
  }
  return s;
}

// Folders that look like an Xbox 360 content folder with this game in it.
bool HasGamePackages(const fs::path& dir) {
  std::error_code ec;
  return fs::is_directory(dir / "58410A7A" / "000D0000", ec) ||
         fs::is_directory(dir / "58410a7a" / "000d0000", ec);
}

std::vector<fs::path> FindGameFolders() {
  std::vector<fs::path> roots;
  if (const char* home = std::getenv("HOME")) roots.push_back(home);
  roots.push_back("/run/media");  // SD cards and USB drives on SteamOS
  roots.push_back("/media");
  roots.push_back("/mnt");
  std::vector<fs::path> found;
  std::function<void(const fs::path&, int)> scan = [&](const fs::path& d, int depth) {
    if (found.size() >= 8) return;
    if (HasGamePackages(d)) {
      found.push_back(d);
      return;
    }
    if (depth == 0) return;
    std::error_code ec;
    for (fs::directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
      const std::string n = it->path().filename().string();
      if (n.empty() || n[0] == '.' || n == "CastleCoop" || n == "proc" || n == "sys") continue;
      std::error_code ec2;
      if (it->is_directory(ec2) && !it->is_symlink(ec2)) scan(it->path(), depth - 1);
    }
  };
  for (const auto& r : roots) scan(r, 4);
  return found;
}

// ---- running hod_builder -----------------------------------------------------------------------

struct Build {
  std::mutex mutex;
  std::string stage;
  long done = 0, total = 0;
  std::vector<std::string> errors;
  bool running = false;
  bool finished = false;
  bool ok = false;
  long seconds = 0;
  pid_t pid = -1;
  std::thread reader;
  std::chrono::steady_clock::time_point start;

  void Start(const fs::path& app, const fs::path& data, const fs::path& content) {
    if (reader.joinable()) reader.join();
    stage = "starting";
    done = total = 0;
    errors.clear();
    finished = ok = false;
    running = true;
    start = std::chrono::steady_clock::now();
    std::error_code ec;
    fs::create_directories(data / "logs", ec);
    int pipefd[2];
    if (pipe(pipefd) != 0) {
      errors.push_back("pipe failed");
      running = false;
      finished = true;
      return;
    }
    const unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::string> args = {
        (app / "bin" / "hod_builder").string(), "--content", content.string(),
        "--work", (data / "work").string(), "--out", (data / "pack").string(),
        "--export", (data / "game").string(), "--kit", (app / "kit").string(),
        "--rexglue", (app / "bin" / "rexglue").string(), "--var", "BIN=" + (app / "lib").string(),
        "--jobs", std::to_string(jobs)};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    const std::string log = (data / "logs" / "build.txt").string();
    posix_spawn_file_actions_addopen(&fa, 2, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    // The pack goes away first: a half-built pack must never look complete.
    fs::remove(data / "pack" / "hod_game_pack.txt", ec);
    // Its own process group, so stopping the build stops the compilers it started too.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    const int spawned = posix_spawn(&pid, argv[0], &fa, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    if (spawned != 0) {
      errors.push_back("could not start " + args[0]);
      running = false;
      finished = true;
      close(pipefd[0]);
      close(pipefd[1]);
      posix_spawn_file_actions_destroy(&fa);
      return;
    }
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    const int fd = pipefd[0];
    reader = std::thread([this, fd, data] {
      FILE* f = fdopen(fd, "r");
      std::ofstream progress_log(data / "logs" / "build-progress.txt");
      char line[4096];
      while (f && std::fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        progress_log << s << "\n";
        progress_log.flush();
        std::lock_guard lock(mutex);
        if (s.rfind("STAGE ", 0) == 0) {
          stage = s.substr(6);
          done = total = 0;
        } else if (s.rfind("PROGRESS ", 0) == 0) {
          std::sscanf(s.c_str() + 9, "%ld %ld", &done, &total);
        } else if (s.rfind("ERROR ", 0) == 0) {
          errors.push_back(s.substr(6));
        } else if (s.rfind("DONE ", 0) == 0) {
          seconds = std::atol(s.c_str() + 5);
        }
      }
      if (f) fclose(f);
      int status = 0;
      waitpid(pid, &status, 0);
      std::lock_guard lock(mutex);
      ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && errors.empty();
      if (!ok && errors.empty()) errors.push_back("the builder stopped (status " + std::to_string(status) + ")");
      if (ok) {
        // The unpacked files are in game/ now and the objects are not needed again: free the space,
        // keep the logs.
        std::error_code ec2;
        for (const char* d : {"assets", "assets_update", "user", "generated", "obj", "manifest"}) {
          fs::remove_all(data / "work" / d, ec2);
        }
        for (fs::directory_iterator it(data / "work", ec2), end; !ec2 && it != end; it.increment(ec2)) {
          if (it->path().filename() != "logs") fs::remove_all(it->path(), ec2);
        }
      }
      running = false;
      finished = true;
    });
  }

  void Cancel() {
    if (running && pid > 0) kill(-pid, SIGKILL);
  }
};

const char* StageTitle(const std::string& s) {
  if (s == "extract") return "Unpacking your game packages";
  if (s == "codegen") return "Recompiling the game code";
  if (s == "compile") return "Compiling and linking (the long part)";
  if (s == "export") return "Copying the game files";
  return "Starting";
}

// ---- updates -----------------------------------------------------------------------------------

size_t CurlAppend(char* p, size_t size, size_t n, void* user) {
  static_cast<std::string*>(user)->append(p, size * n);
  return size * n;
}

size_t CurlFile(char* p, size_t size, size_t n, void* user) {
  return std::fwrite(p, size, n, static_cast<FILE*>(user)) * size;
}

std::optional<std::string> HttpGet(const std::string& url, std::string* err) {
  CURL* c = curl_easy_init();
  if (!c) return std::nullopt;
  std::string body;
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_USERAGENT, "castlecoop-launcher");
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, CurlAppend);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
  const CURLcode r = curl_easy_perform(c);
  long code = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
  curl_easy_cleanup(c);
  if (r != CURLE_OK) {
    if (err) *err = curl_easy_strerror(r);
    return std::nullopt;
  }
  if (code == 404) {
    if (err) *err = "no releases yet";
    return std::nullopt;
  }
  if (code != 200) {
    if (err) *err = "HTTP " + std::to_string(code);
    return std::nullopt;
  }
  return body;
}

// Tiny JSON picks: the value of "key": "..." after position from.
std::string JsonString(const std::string& j, const std::string& key, size_t from = 0, size_t* at = nullptr) {
  const std::string k = "\"" + key + "\"";
  size_t p = j.find(k, from);
  if (p == std::string::npos) return {};
  p = j.find(':', p + k.size());
  if (p == std::string::npos) return {};
  p = j.find('"', p);
  if (p == std::string::npos) return {};
  std::string out;
  for (size_t i = p + 1; i < j.size() && j[i] != '"'; ++i) {
    if (j[i] == '\\' && i + 1 < j.size()) ++i;
    out += j[i];
  }
  if (at) *at = p;
  return out;
}

std::vector<int> VersionParts(std::string v) {
  if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
  std::vector<int> parts;
  std::stringstream ss(v);
  for (std::string s; std::getline(ss, s, '.');) parts.push_back(std::atoi(s.c_str()));
  return parts;
}

struct Update {
  std::mutex mutex;
  std::atomic<bool> busy{false};
  std::string status;
  std::string tag, asset_url;
  bool available = false;
  std::thread worker;

  void Check() {
    if (busy) return;
    if (worker.joinable()) worker.join();
    busy = true;
    status = "Checking...";
    worker = std::thread([this] {
      std::string err;
      auto body = HttpGet(kReleasesUrl, &err);
      std::lock_guard lock(mutex);
      available = false;
      if (!body) {
        status = "Could not check: " + err;
      } else {
        tag = JsonString(*body, "tag_name");
        asset_url.clear();
        // The Linux asset: a name with "linux" and ".tar".
        for (size_t pos = 0;;) {
          size_t at = 0;
          const std::string name = JsonString(*body, "name", pos, &at);
          if (name.empty()) break;
          pos = at + 1;
          if (name.find("linux") != std::string::npos && name.find(".tar") != std::string::npos) {
            asset_url = JsonString(*body, "browser_download_url", at);
            break;
          }
        }
        if (asset_url.empty()) {
          status = "Latest release " + tag + " has no Linux download.";
        } else if (VersionParts(tag) > VersionParts(CASTLE_VERSION)) {
          available = true;
          status = "Version " + tag + " is available. Press A to install it.";
        } else {
          status = std::string("Up to date (") + CASTLE_VERSION + ").";
        }
      }
      busy = false;
    });
  }

  // Downloads the release tarball and unpacks it over the app folder. The game pack and the
  // player's data are elsewhere and stay; the launcher asks for a rebuild if the libraries changed.
  void Install(const fs::path& app, const fs::path& data) {
    if (busy || !available) return;
    if (worker.joinable()) worker.join();
    busy = true;
    status = "Downloading " + tag + "...";
    worker = std::thread([this, app, data] {
      std::error_code ec;
      const fs::path dir = data / "update";
      fs::remove_all(dir, ec);
      fs::create_directories(dir / "new", ec);
      const fs::path file = dir / "release.tar.xz";
      FILE* f = std::fopen(file.c_str(), "wb");
      CURL* c = curl_easy_init();
      CURLcode r = CURLE_FAILED_INIT;
      if (f && c) {
        curl_easy_setopt(c, CURLOPT_URL, asset_url.c_str());
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "castlecoop-launcher");
        curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, CurlFile);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        r = curl_easy_perform(c);
      }
      if (c) curl_easy_cleanup(c);
      if (f) std::fclose(f);
      std::string msg;
      if (r != CURLE_OK) {
        msg = std::string("Download failed: ") + curl_easy_strerror(r);
      } else {
        {
          std::lock_guard lock(mutex);
          status = "Installing " + tag + "...";
        }
        const std::string cmd = "tar -xf '" + file.string() + "' -C '" + (dir / "new").string() +
                                "' --strip-components=1 && cp -a '" + (dir / "new").string() +
                                "/.' '" + app.string() + "/'";
        const int rc = std::system(cmd.c_str());
        msg = rc == 0 ? "Installed " + tag + ". Restarting..." : "Install failed (tar/cp " + std::to_string(rc) + ")";
        if (rc == 0) restart = true;
      }
      fs::remove_all(dir, ec);
      std::lock_guard lock(mutex);
      status = msg;
      available = false;
      busy = false;
    });
  }
  std::atomic<bool> restart{false};
};

// ---- UI ----------------------------------------------------------------------------------------

enum class Pad { kNone, kUp, kDown, kLeft, kRight, kA, kB, kX, kY, kStart, kBack, kLB, kRB };

enum class Screen { kMain, kFolders, kBuilding, kKeyboard, kUpdate, kMessage };

struct Keyboard {
  std::string* target = nullptr;
  std::string text;
  std::string title;
  size_t max = 0;
  int row = 0, col = 0;
  bool shift = false;
  std::function<void()> done;
};

const char* kKeyRows[2][4] = {
    {"1234567890-", "qwertyuiop_", "asdfghjkl:/", "zxcvbnm.@#?"},
    {"1234567890-", "QWERTYUIOP_", "ASDFGHJKL:/", "ZXCVBNM.@#?"},
};
// Last row: Shift, Space, Delete, Done.
constexpr int kKeyCols = 11;

class Launcher {
 public:
  Launcher() : app_(AppDir()), data_(DataDir()) {
    opts_.Load(data_ / "launcher.ini");
    Refresh();
    // Start on "Build game" until there is a game to start.
    if (!(pack_.pack && pack_.fits && pack_.files)) main_sel_ = 1;
  }

  int Run();

 private:
  void Refresh() { pack_ = CheckPack(app_, data_); }
  void Save() { opts_.Save(data_ / "launcher.ini"); }

  void OpenKeyboard(const std::string& title, std::string* target, size_t max, std::function<void()> done) {
    kb_ = Keyboard{};
    kb_.title = title;
    kb_.target = target;
    kb_.text = *target;
    kb_.max = max;
    kb_.done = std::move(done);
    back_ = screen_;
    screen_ = Screen::kKeyboard;
    SDL_StartTextInput(window_);
  }

  void Message(const std::string& text) {
    message_ = text;
    back_ = screen_ == Screen::kMessage ? Screen::kMain : screen_;
    screen_ = Screen::kMessage;
  }

  void OpenFolders() {
    found_ = FindGameFolders();
    if (folder_.empty()) {
      const char* home = std::getenv("HOME");
      folder_ = home ? home : "/";
    }
    ListFolder();
    screen_ = Screen::kFolders;
    sel_ = 0;
  }

  void ListFolder() {
    entries_.clear();
    std::error_code ec;
    for (fs::directory_iterator it(folder_, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
      std::error_code ec2;
      const std::string n = it->path().filename().string();
      if (!n.empty() && n[0] != '.' && it->is_directory(ec2)) entries_.push_back(n);
    }
    std::sort(entries_.begin(), entries_.end(), [](const std::string& a, const std::string& b) {
      return strcasecmp(a.c_str(), b.c_str()) < 0;
    });
  }

  void StartBuild(const fs::path& content) {
    struct statvfs vfs {};
    std::error_code ec;
    fs::create_directories(data_, ec);
    if (statvfs(data_.c_str(), &vfs) == 0) {
      const double gb = double(vfs.f_bavail) * vfs.f_frsize / 1e9;
      if (gb < 4.0) {
        Message("Building needs about 4 GB of free space in\n" + data_.string() +
                "\nand there are only " + std::to_string(int(gb * 10) / 10.0).substr(0, 4) + " GB free.");
        return;
      }
    }
    build_.Start(app_, data_, content);
    screen_ = Screen::kBuilding;
  }

  void Play();

  void MainMenu(Pad p);
  void FolderMenu(Pad p);
  void BuildingScreen(Pad p);
  void KeyboardScreen(Pad p);
  void UpdateScreen(Pad p);
  void MessageScreen(Pad p);

  // Draws one menu row; returns its height.
  void Row(int index, const std::string& label, const std::string& value = {}, bool enabled = true);
  void Header(const std::string& title, const std::string& sub);
  void Footer(const std::string& hints);

  fs::path app_, data_;
  Options opts_;
  PackState pack_;
  Build build_;
  Update update_;
  Keyboard kb_;
  Screen screen_ = Screen::kMain;
  Screen back_ = Screen::kMain;
  std::string message_;
  int sel_ = 0;
  int main_sel_ = 0;
  int rows_ = 0;
  fs::path folder_;
  std::vector<std::string> entries_;
  std::vector<fs::path> found_;
  SDL_Window* window_ = nullptr;
  SDL_Renderer* renderer_ = nullptr;
  float unit_ = 20;  // font size in pixels
  bool quit_ = false;
  bool play_ = false;
  bool cancel_armed_ = false;
};

void Launcher::Header(const std::string& title, const std::string& sub) {
  ImGui::PushFont(nullptr, unit_ * 1.6f);
  ImGui::TextColored(ImVec4(0.85f, 0.75f, 1.0f, 1), "%s", title.c_str());
  ImGui::PopFont();
  if (!sub.empty()) ImGui::TextWrapped("%s", sub.c_str());
  ImGui::Dummy(ImVec2(0, unit_ * 0.4f));
}

void Launcher::Footer(const std::string& hints) {
  const ImVec2 size = ImGui::GetIO().DisplaySize;
  ImGui::SetCursorPosY(size.y - unit_ * 2.0f);
  ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1), "%s", hints.c_str());
}

void Launcher::Row(int index, const std::string& label, const std::string& value, bool enabled) {
  const bool selected = index == sel_;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = unit_ * 1.6f;
  if (selected) {
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), IM_COL32(110, 60, 160, 255), unit_ * 0.3f);
  }
  const ImU32 color = !enabled ? IM_COL32(130, 130, 130, 255) : IM_COL32(255, 255, 255, 255);
  dl->AddText(ImVec2(pos.x + unit_ * 0.6f, pos.y + unit_ * 0.3f), color, label.c_str());
  if (!value.empty()) {
    const std::string v = selected ? "<  " + value + "  >" : value;
    const ImVec2 ts = ImGui::CalcTextSize(v.c_str());
    dl->AddText(ImVec2(pos.x + w - ts.x - unit_ * 0.6f, pos.y + unit_ * 0.3f), IM_COL32(230, 210, 140, 255), v.c_str());
  }
  ImGui::Dummy(ImVec2(w, h));
  if (selected) ImGui::SetScrollHereY(0.5f);
}

void Launcher::Play() {
  Save();
  play_ = true;
  quit_ = true;
}

void Launcher::MainMenu(Pad p) {
  std::string status;
  if (!pack_.pack) {
    status = "The game is not built yet. Choose \"Build game\" and pick the folder with your game "
             "packages (58410A7A and Cache).";
  } else if (!pack_.fits) {
    status = "This version of Castle Coop needs the game to be built again (the app was updated).";
  } else if (!pack_.files) {
    status = "The game files are missing. Build the game again.";
  } else {
    status = "Ready. Game built " + pack_.built + ".";
  }
  Header("Castle Coop", std::string("Harmony of Despair port, version ") + CASTLE_VERSION + "\n" + status);

  const bool ready = pack_.pack && pack_.fits && pack_.files;
  struct Item {
    std::string label, value;
    bool enabled = true;
    std::function<void(Pad)> act;
  };
  std::vector<Item> items;
  auto toggle = [this](bool& v) {
    return [this, &v](Pad q) {
      if (q == Pad::kA || q == Pad::kLeft || q == Pad::kRight) {
        v = !v;
        Save();
      }
    };
  };
  auto onoff = [](bool v) { return std::string(v ? "On" : "Off"); };
  items.push_back({"Start game", "", ready, [this, ready](Pad q) {
                     if (q == Pad::kA && ready) Play();
                   }});
  items.push_back({pack_.pack ? "Build game again" : "Build game", "", true, [this](Pad q) {
                     if (q == Pad::kA) OpenFolders();
                   }});
  items.push_back({"Player name", opts_.DisplayName(), true, [this](Pad q) {
                     if (q == Pad::kA) {
                       OpenKeyboard("Player name (shown in game and online)", &opts_.name, kMaxName,
                                    [this] { Save(); });
                     }
                   }});
  items.push_back({"Players on this device", opts_.players == 1 ? std::string("1") : std::to_string(opts_.players) + " (split screen)",
                   true, [this](Pad q) {
                     if (q == Pad::kRight || q == Pad::kA) opts_.players = opts_.players % 4 + 1;
                     else if (q == Pad::kLeft) opts_.players = (opts_.players + 2) % 4 + 1;
                     else return;
                     Save();
                   }});
  items.push_back({"Online play", OnlineLabel(opts_.online), true, [this](Pad q) {
                     static const char* modes[] = {"off", "xenia", "lan", "custom"};
                     int i = 0;
                     for (int k = 0; k < 4; ++k) if (opts_.online == modes[k]) i = k;
                     if (q == Pad::kRight || q == Pad::kA) i = (i + 1) % 4;
                     else if (q == Pad::kLeft) i = (i + 3) % 4;
                     else return;
                     opts_.online = modes[i];
                     Save();
                   }});
  if (opts_.online == "custom") {
    items.push_back({"Server address", opts_.server.empty() ? "(none)" : opts_.server, true, [this](Pad q) {
                       if (q == Pad::kA) {
                         OpenKeyboard("Xenia Netplay server address", &opts_.server, kMaxServer, [this] { Save(); });
                       }
                     }});
  }
  if (opts_.online == "xenia" || opts_.online == "custom") {
    items.push_back({"Open router port (UPnP)", onoff(opts_.upnp), true, toggle(opts_.upnp)});
  }
  items.push_back({"Resolution", opts_.scale == 2 ? "2160p" : "1080p", true, [this](Pad q) {
                     if (q == Pad::kA || q == Pad::kLeft || q == Pad::kRight) {
                       opts_.scale = opts_.scale == 1 ? 2 : 1;
                       Save();
                     }
                   }});
  items.push_back({"Screen shape", opts_.keep_shape ? "16:9 (bars)" : "Stretch to fill", true, toggle(opts_.keep_shape)});
  items.push_back({"Fullscreen", onoff(opts_.fullscreen), true, toggle(opts_.fullscreen)});
  items.push_back({"VSync", onoff(opts_.vsync), true, toggle(opts_.vsync)});
  items.push_back({"FXAA", onoff(opts_.fxaa), true, toggle(opts_.fxaa)});
  items.push_back({"Show FPS", onoff(opts_.show_fps), true, toggle(opts_.show_fps)});
  items.push_back({"Skip color/depth buffer copies", onoff(opts_.skip_copies), true, toggle(opts_.skip_copies)});
  items.push_back({"Check for updates", "", true, [this](Pad q) {
                     if (q == Pad::kA) {
                       update_.Check();
                       screen_ = Screen::kUpdate;
                     }
                   }});
  items.push_back({"Quit", "", true, [this](Pad q) {
                     if (q == Pad::kA) quit_ = true;
                   }});

  rows_ = static_cast<int>(items.size());
  sel_ = std::clamp(main_sel_, 0, rows_ - 1);
  if (p == Pad::kUp) sel_ = (sel_ + rows_ - 1) % rows_;
  else if (p == Pad::kDown) sel_ = (sel_ + 1) % rows_;
  else if (p == Pad::kStart && ready) Play();
  else if (p != Pad::kNone && p != Pad::kB) items[sel_].act(p);
  main_sel_ = sel_;
  if (screen_ != Screen::kMain) return;
  ImGui::BeginChild("rows", ImVec2(0, ImGui::GetContentRegionAvail().y - unit_ * 2.4f));
  for (int i = 0; i < rows_; ++i) Row(i, items[i].label, items[i].value, items[i].enabled);
  ImGui::EndChild();
  Footer("D-pad: move   Left/Right: change   A: select   Start: play");
}

void Launcher::FolderMenu(Pad p) {
  Header("Build game: pick your game packages",
         "Pick the folder that holds 58410A7A (and Cache for the Title Update). Nothing leaves this "
         "device. Building takes about 10 to 20 minutes on a Steam Deck; keep it plugged in.");
  const bool here_ok = HasGamePackages(folder_);
  struct Item {
    std::string label;
    std::function<void()> act;
  };
  std::vector<Item> items;
  for (const auto& f : found_) {
    items.push_back({"Found: " + f.string(), [this, f] { StartBuild(f); }});
  }
  if (here_ok) items.push_back({"Use this folder: " + folder_.string(), [this] { StartBuild(folder_); }});
  if (folder_.has_parent_path() && folder_ != folder_.root_path()) {
    items.push_back({".. (up from " + folder_.string() + ")", [this] {
                       folder_ = folder_.parent_path();
                       ListFolder();
                       sel_ = 0;
                     }});
  }
  for (const auto& e : entries_) {
    const bool has = HasGamePackages(folder_ / e);
    items.push_back({(has ? "[game] " : "") + e + "/", [this, e] {
                       folder_ /= e;
                       ListFolder();
                       sel_ = 0;
                     }});
  }
  for (const char* shortcut : {"/run/media", "/home"}) {
    std::error_code ec;
    if (fs::is_directory(shortcut, ec) && folder_ != shortcut) {
      items.push_back({std::string("Go to ") + shortcut + (std::strcmp(shortcut, "/run/media") == 0 ? " (SD card, USB)" : ""),
                       [this, shortcut] {
                         folder_ = shortcut;
                         ListFolder();
                         sel_ = 0;
                       }});
    }
  }
  rows_ = static_cast<int>(items.size());
  if (rows_ == 0) {
    folder_ = "/";
    ListFolder();
    return;
  }
  sel_ = std::clamp(sel_, 0, rows_ - 1);
  if (p == Pad::kUp) sel_ = (sel_ + rows_ - 1) % rows_;
  else if (p == Pad::kDown) sel_ = (sel_ + 1) % rows_;
  else if (p == Pad::kLeft || p == Pad::kLB) sel_ = std::max(0, sel_ - 10);
  else if (p == Pad::kRight || p == Pad::kRB) sel_ = std::min(rows_ - 1, sel_ + 10);
  else if (p == Pad::kA) {
    items[sel_].act();
    return;
  } else if (p == Pad::kY && here_ok) {
    StartBuild(folder_);
    return;
  } else if (p == Pad::kB) {
    screen_ = Screen::kMain;
    sel_ = main_sel_;
    return;
  }
  ImGui::BeginChild("rows", ImVec2(0, ImGui::GetContentRegionAvail().y - unit_ * 2.4f));
  for (int i = 0; i < rows_; ++i) Row(i, items[i].label);
  ImGui::EndChild();
  Footer("A: open / choose   B: back   L/R: page   Y: use this folder");
}

void Launcher::BuildingScreen(Pad p) {
  std::lock_guard lock(build_.mutex);
  if (build_.finished) {
    if (build_.ok) {
      Header("Build finished", "The game is ready. Finished in " + std::to_string(build_.seconds / 60) +
                                   " min " + std::to_string(build_.seconds % 60) + " s.\n\nPress A to go back.");
    } else {
      std::string text = "The build did not finish.\n\n";
      for (const auto& e : build_.errors) text += e + "\n";
      text += "\nLogs: " + (data_ / "logs").string() + " and " + (data_ / "work" / "logs").string() +
              "\n\nPress A to go back.";
      Header("Build failed", text);
    }
    if (p == Pad::kA || p == Pad::kB) {
      Refresh();
      screen_ = Screen::kMain;
      sel_ = main_sel_;
    }
    return;
  }
  const long secs = static_cast<long>(std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::steady_clock::now() - build_.start).count());
  Header("Building the game", std::string(StageTitle(build_.stage)) + "\nElapsed: " +
                                  std::to_string(secs / 60) + " min " + std::to_string(secs % 60) + " s");
  const float frac = build_.total > 0 ? float(build_.done) / float(build_.total) : 0.0f;
  char overlay[64];
  std::snprintf(overlay, sizeof overlay, "%ld of %ld", build_.done, build_.total);
  ImGui::ProgressBar(frac, ImVec2(-1, unit_ * 1.6f), build_.total > 0 ? overlay : "");
  ImGui::Dummy(ImVec2(0, unit_));
  ImGui::TextWrapped("%s", cancel_armed_ ? "Press B again to stop the build." :
                                           "You can leave this running. Press B to stop.");
  if (p == Pad::kB) {
    if (cancel_armed_) {
      build_.Cancel();
      cancel_armed_ = false;
    } else {
      cancel_armed_ = true;
    }
  } else if (p != Pad::kNone) {
    cancel_armed_ = false;
  }
}

void Launcher::KeyboardScreen(Pad p) {
  Header(kb_.title, "");
  ImGui::PushFont(nullptr, unit_ * 1.4f);
  ImGui::Text("%s_", kb_.text.c_str());
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, unit_ * 0.5f));
  const int rows = 5;
  auto row_len = [](int r) { return r < 4 ? kKeyCols : 4; };
  if (p == Pad::kUp) kb_.row = (kb_.row + rows - 1) % rows;
  else if (p == Pad::kDown) kb_.row = (kb_.row + 1) % rows;
  else if (p == Pad::kLeft) kb_.col = (kb_.col + row_len(kb_.row) - 1) % row_len(kb_.row);
  else if (p == Pad::kRight) kb_.col = (kb_.col + 1) % row_len(kb_.row);
  if (kb_.row == 4 && (p == Pad::kUp || p == Pad::kDown)) kb_.col = std::min(kb_.col * 4 / kKeyCols, 3);
  else if (kb_.row < 4 && kb_.col >= kKeyCols) kb_.col = kKeyCols - 1;
  kb_.col = std::min(kb_.col, row_len(kb_.row) - 1);

  auto finish = [this](bool keep) {
    if (keep) {
      std::string t = kb_.text;
      while (!t.empty() && t.back() == ' ') t.pop_back();
      while (!t.empty() && t.front() == ' ') t.erase(0, 1);
      *kb_.target = t;
      if (kb_.done) kb_.done();
    }
    SDL_StopTextInput(window_);
    screen_ = back_;
  };
  auto type = [this](char c) {
    if (kb_.text.size() < kb_.max) kb_.text += c;
  };
  if (p == Pad::kA) {
    if (kb_.row < 4) {
      type(kKeyRows[kb_.shift][kb_.row][kb_.col]);
    } else if (kb_.col == 0) {
      kb_.shift = !kb_.shift;
    } else if (kb_.col == 1) {
      type(' ');
    } else if (kb_.col == 2) {
      if (!kb_.text.empty()) kb_.text.pop_back();
    } else {
      finish(true);
      return;
    }
  } else if (p == Pad::kB || p == Pad::kX) {
    if (!kb_.text.empty()) kb_.text.pop_back();
  } else if (p == Pad::kY) {
    type(' ');
  } else if (p == Pad::kLB || p == Pad::kRB) {
    kb_.shift = !kb_.shift;
  } else if (p == Pad::kStart) {
    finish(true);
    return;
  } else if (p == Pad::kBack) {
    finish(false);
    return;
  }
  const float key = unit_ * 2.2f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  for (int r = 0; r < rows; ++r) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    for (int c = 0; c < row_len(r); ++c) {
      std::string label;
      float w = key;
      if (r < 4) {
        label = std::string(1, kKeyRows[kb_.shift][r][c]);
      } else {
        static const char* special[] = {"Shift", "Space", "Delete", "Done"};
        label = special[c];
        w = key * kKeyCols / 4.0f;
      }
      const bool sel = r == kb_.row && c == kb_.col;
      const ImVec2 a(pos.x, pos.y), b(pos.x + w - unit_ * 0.2f, pos.y + key - unit_ * 0.2f);
      dl->AddRectFilled(a, b, sel ? IM_COL32(110, 60, 160, 255) : IM_COL32(50, 45, 60, 255), unit_ * 0.25f);
      const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
      dl->AddText(ImVec2((a.x + b.x - ts.x) / 2, (a.y + b.y - ts.y) / 2), IM_COL32(255, 255, 255, 255), label.c_str());
      pos.x += w;
    }
    ImGui::Dummy(ImVec2(key * kKeyCols, key));
  }
  Footer("A: type   B: delete   Y: space   L/R: shift   Start: done   Back/Select: cancel");
}

void Launcher::UpdateScreen(Pad p) {
  std::string status;
  bool available = false;
  {
    std::lock_guard lock(update_.mutex);
    status = update_.status;
    available = update_.available;
  }
  Header("Updates", std::string("This is version ") + CASTLE_VERSION + ".\n\n" + status +
                        "\n\nUpdates come from the Castle-Coop GitHub releases and never contain "
                        "game files. After an update the game may need to be built again.");
  if (update_.restart) {
    const std::string self = (app_ / "bin" / "castlecoop").string();
    char* argv[] = {const_cast<char*>(self.c_str()), nullptr};
    SDL_Quit();
    execv(self.c_str(), argv);
  }
  if (update_.busy) return;
  if (p == Pad::kA && available) update_.Install(app_, data_);
  else if (p == Pad::kB || p == Pad::kA) {
    screen_ = Screen::kMain;
    sel_ = main_sel_;
  }
  Footer(available ? "A: install   B: back" : "A/B: back");
}

void Launcher::MessageScreen(Pad p) {
  Header("Castle Coop", message_);
  if (p == Pad::kA || p == Pad::kB) screen_ = back_;
  Footer("A: OK");
}

Pad PadFromButton(int b) {
  switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return Pad::kUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Pad::kDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Pad::kLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Pad::kRight;
    case SDL_GAMEPAD_BUTTON_SOUTH: return Pad::kA;
    case SDL_GAMEPAD_BUTTON_EAST: return Pad::kB;
    case SDL_GAMEPAD_BUTTON_WEST: return Pad::kX;
    case SDL_GAMEPAD_BUTTON_NORTH: return Pad::kY;
    case SDL_GAMEPAD_BUTTON_START: return Pad::kStart;
    case SDL_GAMEPAD_BUTTON_BACK: return Pad::kBack;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return Pad::kLB;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return Pad::kRB;
    default: return Pad::kNone;
  }
}

Pad PadFromKey(SDL_Keycode k) {
  switch (k) {
    case SDLK_UP: return Pad::kUp;
    case SDLK_DOWN: return Pad::kDown;
    case SDLK_LEFT: return Pad::kLeft;
    case SDLK_RIGHT: return Pad::kRight;
    case SDLK_RETURN: case SDLK_KP_ENTER: return Pad::kA;
    case SDLK_ESCAPE: return Pad::kB;
    case SDLK_BACKSPACE: return Pad::kX;
    case SDLK_PAGEUP: return Pad::kLB;
    case SDLK_PAGEDOWN: return Pad::kRB;
    case SDLK_F5: return Pad::kStart;
    default: return Pad::kNone;
  }
}

int Launcher::Run() {
  SDL_SetHint(SDL_HINT_APP_NAME, "Castle Coop");
  // Steam's virtual controller is the one Game Mode maps; keep the hidapi paths too for Desktop.
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  const bool windowed = std::getenv("CASTLECOOP_WINDOWED") != nullptr;
  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (!windowed) flags |= SDL_WINDOW_FULLSCREEN;
  window_ = SDL_CreateWindow("Castle Coop", 1280, 800, flags);
  if (!window_) {
    std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
    return 1;
  }
  renderer_ = SDL_CreateRenderer(window_, nullptr);
  if (!renderer_) {
    std::fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
    return 1;
  }
  SDL_SetRenderVSync(renderer_, 1);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.06f, 0.11f, 1.0f);
  style.Colors[ImGuiCol_PlotHistogram] = ImVec4(0.55f, 0.35f, 0.8f, 1.0f);
  style.ScrollbarSize = 0;
  bool font = false;
  for (const fs::path& f : {app_ / "share" / "Roboto-Medium.ttf",
                            fs::path("/usr/share/fonts/TTF/DejaVuSans.ttf"),
                            fs::path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
                            fs::path("/usr/share/fonts/noto/NotoSans-Regular.ttf")}) {
    std::error_code ec;
    if (fs::is_regular_file(f, ec) && io.Fonts->AddFontFromFileTTF(f.c_str(), 20.0f)) {
      font = true;
      break;
    }
  }
  if (!font) io.Fonts->AddFontDefault();
  ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
  ImGui_ImplSDLRenderer3_Init(renderer_);

  // First start: ask for the player name.
  if (opts_.name.empty()) {
    OpenKeyboard("Welcome! Pick your player name (shown in game and online)", &opts_.name, kMaxName,
                 [this] {
                   if (opts_.name.empty()) opts_.name = "Player";
                   Save();
                 });
    back_ = Screen::kMain;
  }

  // Held-direction repeat for the stick and D-pad.
  Pad held = Pad::kNone;
  Uint64 held_since = 0, last_repeat = 0;
  std::map<SDL_JoystickID, SDL_Gamepad*> pads;
  float stick_y = 0, stick_x = 0;
  Pad stick_dir = Pad::kNone;

  // Test hook (cloud checks with no controller): CASTLECOOP_TEST_PAD_FILE names a file of button
  // names (a b x y start back up down left right lb rb), one per line, appended over time. They
  // are pressed on an SDL virtual gamepad, so they go through the same events as a real one.
  SDL_Joystick* test_pad = nullptr;
  std::ifstream test_file;
  Uint64 test_release = 0;
  int test_button = -1;
  if (const char* tp = std::getenv("CASTLECOOP_TEST_PAD_FILE")) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.name = "Castle Coop test pad";
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    test_pad = SDL_OpenJoystick(id);
    test_file.open(tp);
  }

  while (!quit_) {
    if (test_pad) {
      const Uint64 t = SDL_GetTicks();
      if (test_button >= 0 && t >= test_release) {
        SDL_SetJoystickVirtualButton(test_pad, test_button, false);
        test_button = -1;
        test_release = t + 150;
      } else if (test_button < 0 && t >= test_release) {
        std::string line;
        test_file.clear();
        if (std::getline(test_file, line) && !line.empty()) {
          static const std::map<std::string, int> names = {
              {"a", SDL_GAMEPAD_BUTTON_SOUTH}, {"b", SDL_GAMEPAD_BUTTON_EAST},
              {"x", SDL_GAMEPAD_BUTTON_WEST}, {"y", SDL_GAMEPAD_BUTTON_NORTH},
              {"start", SDL_GAMEPAD_BUTTON_START}, {"back", SDL_GAMEPAD_BUTTON_BACK},
              {"up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
              {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
              {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}};
          if (auto it = names.find(line); it != names.end()) {
            test_button = it->second;
            SDL_SetJoystickVirtualButton(test_pad, test_button, true);
            test_release = t + 100;
          }
        }
      }
    }
    Pad p = Pad::kNone;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      ImGui_ImplSDL3_ProcessEvent(&e);
      switch (e.type) {
        case SDL_EVENT_QUIT:
          quit_ = true;
          break;
        case SDL_EVENT_GAMEPAD_ADDED:
          if (SDL_Gamepad* g = SDL_OpenGamepad(e.gdevice.which)) pads[e.gdevice.which] = g;
          break;
        case SDL_EVENT_GAMEPAD_REMOVED:
          if (pads.count(e.gdevice.which)) {
            SDL_CloseGamepad(pads[e.gdevice.which]);
            pads.erase(e.gdevice.which);
          }
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
          p = PadFromButton(e.gbutton.button);
          held = (p == Pad::kUp || p == Pad::kDown || p == Pad::kLeft || p == Pad::kRight) ? p : Pad::kNone;
          held_since = last_repeat = SDL_GetTicks();
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
          if (PadFromButton(e.gbutton.button) == held) held = Pad::kNone;
          break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
          const float v = e.gaxis.value / 32767.0f;
          if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) stick_y = v;
          if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) stick_x = v;
          Pad d = Pad::kNone;
          if (stick_y < -0.6f) d = Pad::kUp;
          else if (stick_y > 0.6f) d = Pad::kDown;
          else if (stick_x < -0.6f) d = Pad::kLeft;
          else if (stick_x > 0.6f) d = Pad::kRight;
          if (d != stick_dir) {
            stick_dir = d;
            if (d != Pad::kNone) {
              p = d;
              held = d;
              held_since = last_repeat = SDL_GetTicks();
            } else {
              held = Pad::kNone;
            }
          }
          break;
        }
        case SDL_EVENT_KEY_DOWN:
          if (screen_ == Screen::kKeyboard && e.key.key == SDLK_BACKSPACE) {
            if (!kb_.text.empty()) kb_.text.pop_back();
          } else if (screen_ == Screen::kKeyboard && (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER)) {
            p = Pad::kStart;
          } else if (screen_ == Screen::kKeyboard && e.key.key == SDLK_ESCAPE) {
            p = Pad::kBack;
          } else if (!e.key.repeat || PadFromKey(e.key.key) != Pad::kA) {
            p = PadFromKey(e.key.key);
          }
          break;
        case SDL_EVENT_TEXT_INPUT:
          if (screen_ == Screen::kKeyboard) {
            for (const char* c = e.text.text; *c; ++c) {
              if (static_cast<unsigned char>(*c) >= 32 && static_cast<unsigned char>(*c) < 127 && kb_.text.size() < kb_.max) {
                kb_.text += *c;
              }
            }
          }
          break;
        default:
          break;
      }
    }
    const Uint64 now = SDL_GetTicks();
    if (p == Pad::kNone && held != Pad::kNone && now - held_since > 400 && now - last_repeat > 90) {
      p = held;
      last_repeat = now;
    }

    int w = 0, h = 0;
    SDL_GetRenderOutputSize(renderer_, &w, &h);
    unit_ = std::max(16.0f, h / 26.0f);
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(unit_ * 1.5f, unit_ * 1.0f));
    ImGui::Begin("launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PushFont(nullptr, unit_);
    switch (screen_) {
      case Screen::kMain: MainMenu(p); break;
      case Screen::kFolders: FolderMenu(p); break;
      case Screen::kBuilding: BuildingScreen(p); break;
      case Screen::kKeyboard: KeyboardScreen(p); break;
      case Screen::kUpdate: UpdateScreen(p); break;
      case Screen::kMessage: MessageScreen(p); break;
    }
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::Render();
    SDL_SetRenderDrawColor(renderer_, 20, 15, 28, 255);
    SDL_RenderClear(renderer_);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    SDL_RenderPresent(renderer_);
    if (const char* shot = std::getenv("CASTLECOOP_SCREENSHOT_FILE")) {
      // Test hook (cloud checks): write the frame to a BMP when the file "<path>.req" appears.
      std::error_code ec;
      const std::string req = std::string(shot) + ".req";
      if (fs::exists(req, ec)) {
        if (SDL_Surface* s = SDL_RenderReadPixels(renderer_, nullptr)) {
          SDL_SaveBMP(s, shot);
          SDL_DestroySurface(s);
        }
        fs::remove(req, ec);
      }
    }
  }
  if (build_.running) {
    build_.Cancel();
  }
  if (build_.reader.joinable()) build_.reader.join();
  if (update_.worker.joinable()) update_.worker.join();
  for (auto& [id, g] : pads) SDL_CloseGamepad(g);
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer_);
  SDL_DestroyWindow(window_);
  SDL_Quit();

  if (!play_) return 0;
  // Start the game in place of the launcher, so Steam sees one process from start to exit.
  std::vector<std::string> args = {(app_ / "bin" / "hod").string(),
                                   "--title.game_root=" + (data_ / "game" / "assets").string(),
                                   "--title.update_root=" + (data_ / "game" / "assets_update").string(),
                                   "--app.user_root=" + (data_ / "game" / "user").string(),
                                   "--app.log_root=" + (data_ / "logs").string()};
  std::ifstream extra(data_ / "args.txt");
  for (std::string line; std::getline(extra, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] != '#') args.push_back(line);
  }
  for (auto& a : opts_.GameArgs()) args.push_back(a);
  setenv("REX_LIBRARY_PATH", (data_ / "pack").c_str(), 1);
  if (opts_.show_fps) {
    setenv("CASTLE_SHOW_FPS", "1", 1);
    setenv("REX_GPU_FRAME_STATS", "1", 1);
  }
  if (opts_.players > 1) {
    // Split screen: castle_splitscreen starts one copy per player, links them over LAN and tiles
    // their windows. It sets each copy's own folder, controller, name and online options.
    std::vector<std::string> ss = {(app_ / "bin" / "castle_splitscreen").string(),
                                   "--players=" + std::to_string(opts_.players),
                                   "--game=" + args[0], "--names=" + opts_.DisplayName()};
    ss.insert(ss.end(), args.begin() + 1, args.end());
    args = std::move(ss);
  }
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  execv(argv[0], argv.data());
  std::fprintf(stderr, "could not start %s: %s\n", argv[0], std::strerror(errno));
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  curl_global_init(CURL_GLOBAL_DEFAULT);
  (void)argc;
  (void)argv;
  Launcher launcher;
  return launcher.Run();
}
