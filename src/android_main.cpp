// Android entry point. SDLActivity loads libmain.so and calls SDL_main on its own thread.
// The game folder holds assets, assets_update and user (scripts/setup_assets.sh output). It is
// looked for in this order:
//   1. Android/data/<package>/files            (needs a PC or a file manager that can reach it)
//   2. CastleCoop on internal storage           (needs "All files access", which the app asks for)
//   3. CastleCoop on a microSD card             (same)
// Extra command line arguments can go in args.txt in that folder, one per line.

#include <SDL3/SDL.h>


#include <dirent.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

int hod_main(int argc, char** argv);

namespace {

bool IsFile(const std::string& path) {
  struct stat st{};
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool HasGame(const std::string& root) {
  return IsFile(root + "/assets/default.xex");
}

// Every CastleCoop folder at the top of a mounted volume (internal storage and SD cards).
std::vector<std::string> SharedCandidates() {
  std::vector<std::string> out{"/storage/emulated/0/CastleCoop"};
  if (DIR* d = opendir("/storage")) {
    while (dirent* e = readdir(d)) {
      std::string name = e->d_name;
      if (name == "." || name == ".." || name == "emulated" || name == "self") continue;
      out.push_back("/storage/" + name + "/CastleCoop");
    }
    closedir(d);
  }
  return out;
}

// Phone and handheld chips mix fast and slow cores (Snapdragon 865: four Cortex-A77, four
// Cortex-A55). The scheduler moves a thread to a fast core only after it has been busy for a
// while, so the game's bursty threads (the guest threads and the GPU command thread, which wake
// once a frame) often run a frame on a slow core and miss the refresh. Keeping the whole process
// on the fast cores avoids that. Threads inherit the mask, so this runs before any are started.
// The slowest cluster is left out only when at least four cores remain.
void PinToFastCores() {
  std::vector<std::pair<int, long>> cores;  // cpu, max kHz
  const long n = sysconf(_SC_NPROCESSORS_CONF);
  for (int cpu = 0; cpu < n && cpu < CPU_SETSIZE; ++cpu) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                    "/cpufreq/cpuinfo_max_freq");
    long khz = 0;
    if (f >> khz && khz > 0) cores.emplace_back(cpu, khz);
  }
  if (cores.size() < 2) return;
  long slowest = cores.front().second;
  for (auto& c : cores) slowest = std::min(slowest, c.second);
  cpu_set_t set;
  CPU_ZERO(&set);
  int fast = 0;
  for (auto& c : cores) {
    if (c.second > slowest) {
      CPU_SET(c.first, &set);
      ++fast;
    }
  }
  if (fast < 4) {
    SDL_Log("Castle Coop: %d fast cores, not pinning", fast);
    return;
  }
  if (sched_setaffinity(0, sizeof(set), &set) == 0) {
    SDL_Log("Castle Coop: running on the %d fast cores", fast);
  } else {
    SDL_Log("Castle Coop: sched_setaffinity failed: %s", strerror(errno));
  }
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char* argv[]) {
  const char* ext = SDL_GetAndroidExternalStoragePath();
  const std::string app_root = ext ? ext : ".";
  std::string root;
  std::vector<std::string> tried{app_root};
  if (HasGame(app_root)) {
    root = app_root;
  } else {
    for (const std::string& c : SharedCandidates()) {
      tried.push_back(c);
      if (HasGame(c)) {
        root = c;
        break;
      }
    }
  }
  if (root.empty()) {
    std::string msg =
        "The game files were not found.\n\n"
        "Copy the CastleCoop folder (with assets, assets_update and user inside) to the top of "
        "your internal storage or SD card, allow \"All files access\" for Castle Coop when asked, "
        "and open the app again.\n\nLooked for assets/default.xex in:\n";
    for (const std::string& t : tried) msg += t + "\n";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Castle Coop", msg.c_str(), nullptr);
    return 1;
  }
  SDL_Log("Castle Coop: game folder %s", root.c_str());
  setenv("HOME", app_root.c_str(), 1);
  setenv("XDG_DATA_HOME", (app_root + "/data").c_str(), 1);
  setenv("XDG_CONFIG_HOME", (app_root + "/config").c_str(), 1);
  setenv("XDG_CACHE_HOME", (app_root + "/cache").c_str(), 1);

  std::vector<std::string> args;
  args.emplace_back(argc > 0 && argv[0] ? argv[0] : "hod");
  args.emplace_back("--title.game_root=" + root + "/assets");
  args.emplace_back("--title.update_root=" + root + "/assets_update");
  args.emplace_back("--app.user_root=" + root + "/user");
  // The game's own log goes to CastleCoop/logs too, so a report does not depend on logcat.
  args.emplace_back("--app.log_root=" + root + "/logs");
  std::ifstream extra(root + "/args.txt");
  for (std::string line; std::getline(extra, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] != '#') args.push_back(line);
  }
  bool fast_cores = true;
  for (int i = 1; i < argc; ++i) {
    // Launcher-only flag; the game's settings parser does not know it.
    if (std::strcmp(argv[i], "--android.fast_cores=false") == 0) {
      fast_cores = false;
      continue;
    }
    if (std::strcmp(argv[i], "--android.fast_cores=true") == 0) continue;
    if (std::strcmp(argv[i], "--android.show_fps=true") == 0) {
      setenv("CASTLE_SHOW_FPS", "1", 1);
      setenv("REX_GPU_FRAME_STATS", "1", 1);  // Per frame GPU work averages in the log.
      continue;
    }
    if (std::strcmp(argv[i], "--android.show_fps=false") == 0) continue;
    args.emplace_back(argv[i]);
  }
  if (fast_cores) PinToFastCores();

  std::vector<char*> cargs;
  for (auto& a : args) cargs.push_back(a.data());
  cargs.push_back(nullptr);
  return hod_main(static_cast<int>(args.size()), cargs.data());
}
