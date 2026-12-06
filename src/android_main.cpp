// Android entry point. SDLActivity loads libmain.so and calls SDL_main on its own thread.
// The game files live in the app's external files folder, which the player fills from a PC:
//   Android/data/<package>/files/assets         (scripts/setup_assets.sh output)
//   Android/data/<package>/files/assets_update
//   Android/data/<package>/files/user           (DLC packages)
// Extra command line arguments can go in files/args.txt, one per line.

#include <SDL3/SDL.h>


#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

int hod_main(int argc, char** argv);

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char* argv[]) {
  const char* ext = SDL_GetAndroidExternalStoragePath();
  const std::string root = ext ? ext : ".";
  setenv("HOME", root.c_str(), 1);
  setenv("XDG_DATA_HOME", (root + "/data").c_str(), 1);
  setenv("XDG_CONFIG_HOME", (root + "/config").c_str(), 1);
  setenv("XDG_CACHE_HOME", (root + "/cache").c_str(), 1);

  std::vector<std::string> args;
  args.emplace_back(argc > 0 && argv[0] ? argv[0] : "hod");
  args.emplace_back("--title.game_root=" + root + "/assets");
  args.emplace_back("--title.update_root=" + root + "/assets_update");
  args.emplace_back("--app.user_root=" + root + "/user");
  std::ifstream extra(root + "/args.txt");
  for (std::string line; std::getline(extra, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] != '#') args.push_back(line);
  }
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

  std::vector<char*> cargs;
  for (auto& a : args) cargs.push_back(a.data());
  cargs.push_back(nullptr);
  return hod_main(static_cast<int>(args.size()), cargs.data());
}
