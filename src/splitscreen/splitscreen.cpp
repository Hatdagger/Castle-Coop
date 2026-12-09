// castle_splitscreen: local co-op on one screen (docs/SPLITSCREEN.md).
//
// Harmony of Despair on the Xbox 360 only plays co-op over the network, so local co-op runs one
// copy of the game per player. This launcher opens one window, starts the copies, gives each its
// own controller, user folder and profile name, links them over LAN play, and moves each copy's
// window inside its own window, tiled. Any argument it does not know goes to every copy.

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr int kMaxPlayers = 4;

struct Options {
  int players = 2;
  bool windowed = false;
  bool stretch = false;
  bool all_audio = false;
  std::string layout = "auto";  // auto, rows, columns, grid
  std::vector<std::string> names;
  fs::path game;                // hod executable
  fs::path user_root = "user";  // first player's folder; the others go under it
  std::vector<std::string> forward;
};

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
};

struct Copy {
  SDL_Process* process = nullptr;
  SDL_PropertiesID props = 0;
  Sint64 pid = 0;
  std::uintptr_t window = 0;  // XID or HWND
  bool embedded = false;
};

void Usage() {
  std::fprintf(stderr,
               "castle_splitscreen [options] [game options]\n"
               "  --players=N       2 to 4 (default 2)\n"
               "  --names=A,B,...   profile names (default Player 1, Player 2, ...)\n"
               "  --layout=L        auto, rows (stacked), columns (side by side) or grid\n"
               "  --stretch         fill each part of the screen instead of keeping 16:9\n"
               "  --all-audio       sound from every copy (default: only player 1's)\n"
               "  --windowed        a window instead of full screen\n"
               "  --game=PATH       the game executable (default: hod next to this program)\n"
               "Other options (such as --title.game_root=assets) go to every copy.\n");
}

bool StartsWith(const std::string& s, const char* prefix) {
  return s.rfind(prefix, 0) == 0;
}

std::optional<Options> ParseArgs(int argc, char** argv) {
  Options o;
  const fs::path self = fs::path(SDL_GetBasePath() ? SDL_GetBasePath() : "");
#if defined(_WIN32)
  o.game = self / "hod.exe";
#else
  o.game = self / "hod";
#endif
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto value = [&](const char* key) { return a.substr(std::strlen(key)); };
    if (a == "--help" || a == "-h") {
      Usage();
      return std::nullopt;
    } else if (StartsWith(a, "--players=")) {
      o.players = std::clamp(std::atoi(value("--players=").c_str()), 1, kMaxPlayers);
    } else if (StartsWith(a, "--names=")) {
      std::string list = value("--names=");
      size_t start = 0;
      while (start <= list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) comma = list.size();
        o.names.push_back(list.substr(start, comma - start));
        start = comma + 1;
      }
    } else if (StartsWith(a, "--layout=")) {
      o.layout = value("--layout=");
    } else if (a == "--stretch") {
      o.stretch = true;
    } else if (a == "--all-audio") {
      o.all_audio = true;
    } else if (a == "--windowed") {
      o.windowed = true;
    } else if (StartsWith(a, "--game=")) {
      o.game = value("--game=");
    } else if (StartsWith(a, "--app.user_root=")) {
      o.user_root = value("--app.user_root=");
    } else if (StartsWith(a, "--user_data_root=")) {
      o.user_root = value("--user_data_root=");
    } else {
      o.forward.push_back(a);
    }
  }
  return o;
}

// The cells for n players in a w x h area, and the 16:9 view inside each.
std::vector<Rect> Layout(const Options& o, int n, int w, int h) {
  struct Grid {
    int cols, rows;
  };
  std::vector<Grid> candidates;
  if (n == 1) {
    candidates = {{1, 1}};
  } else if (o.layout == "rows") {
    candidates = {{1, n}};
  } else if (o.layout == "columns") {
    candidates = {{n, 1}};
  } else if (o.layout == "grid") {
    candidates = {{2, (n + 1) / 2}};
  } else {
    candidates = {{1, n}, {n, 1}, {2, (n + 1) / 2}};
  }
  // Pick the arrangement with the biggest 16:9 view; ties go to the earlier one.
  Grid best = candidates.front();
  double best_area = -1;
  for (const Grid& g : candidates) {
    const double cw = double(w) / g.cols, ch = double(h) / g.rows;
    const double vw = std::min(cw, ch * 16.0 / 9.0);
    const double area = vw * vw * 9.0 / 16.0;
    if (area > best_area + 1.0) {
      best_area = area;
      best = g;
    }
  }
  std::vector<Rect> rects;
  for (int i = 0; i < n; ++i) {
    const int col = i % best.cols, row = i / best.cols;
    // A last row with fewer players is centred.
    const int in_row = std::min(best.cols, n - row * best.cols);
    const double cw = double(w) / best.cols, ch = double(h) / best.rows;
    const double row_offset = (best.cols - in_row) * cw / 2.0;
    Rect cell{int(row_offset + col * cw), int(row * ch), int(cw), int(ch)};
    if (!o.stretch) {
      const int vw = int(std::min(double(cell.w), cell.h * 16.0 / 9.0));
      const int vh = int(std::min(double(cell.h), cell.w * 9.0 / 16.0));
      cell = Rect{cell.x + (cell.w - vw) / 2, cell.y + (cell.h - vh) / 2, vw, vh};
    }
    rects.push_back(cell);
  }
  return rects;
}

// Finding a copy's window by its process id, and moving it into ours.
#if defined(_WIN32)
struct Embedder {
  HWND parent = nullptr;
  bool Open(SDL_Window* window) {
    parent = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                      SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!parent) return false;
    // Our clears must not paint over the copies.
    SetWindowLongPtrW(parent, GWL_STYLE,
                      GetWindowLongPtrW(parent, GWL_STYLE) | WS_CLIPCHILDREN);
    return true;
  }
  std::uintptr_t Find(Sint64 pid) {
    struct Search {
      DWORD pid;
      HWND found;
    } search{DWORD(pid), nullptr};
    EnumWindows(
        [](HWND hwnd, LPARAM param) -> BOOL {
          auto* s = reinterpret_cast<Search*>(param);
          DWORD owner = 0;
          GetWindowThreadProcessId(hwnd, &owner);
          if (owner == s->pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
            s->found = hwnd;
            return FALSE;
          }
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return reinterpret_cast<std::uintptr_t>(search.found);
  }
  bool Embed(std::uintptr_t id, const Rect& r) {
    HWND hwnd = reinterpret_cast<HWND>(id);
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style &= ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX |
               WS_MAXIMIZEBOX);
    style |= WS_CHILD | WS_CLIPSIBLINGS;
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~(WS_EX_APPWINDOW | WS_EX_WINDOWEDGE));
    if (!SetParent(hwnd, parent)) return false;
    Place(id, r);
    return true;
  }
  void Place(std::uintptr_t id, const Rect& r) {
    SetWindowPos(reinterpret_cast<HWND>(id), HWND_TOP, r.x, r.y, r.w, r.h,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
  }
  void Focus(std::uintptr_t id) { SetFocus(reinterpret_cast<HWND>(id)); }
  void Close() {}
};
#else
struct Embedder {
  Display* dpy = nullptr;
  Window parent = 0;
  Atom pid_atom = 0;
  bool Open(SDL_Window* window) {
    parent = Window(SDL_GetNumberProperty(SDL_GetWindowProperties(window),
                                          SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (!parent) return false;
    dpy = XOpenDisplay(nullptr);
    if (!dpy) return false;
    pid_atom = XInternAtom(dpy, "_NET_WM_PID", False);
    return true;
  }
  bool HasPid(Window w, Sint64 pid) {
    Atom type;
    int format;
    unsigned long count = 0, after = 0;
    unsigned char* data = nullptr;
    bool match = false;
    if (XGetWindowProperty(dpy, w, pid_atom, 0, 1, False, XA_CARDINAL, &type, &format, &count,
                           &after, &data) == Success &&
        data) {
      match = count == 1 && format == 32 && Sint64(*reinterpret_cast<unsigned long*>(data)) == pid;
      XFree(data);
    }
    return match;
  }
  Window Search(Window w, Sint64 pid, int depth) {
    if (w != parent && HasPid(w, pid)) {
      XWindowAttributes attr;
      if (XGetWindowAttributes(dpy, w, &attr) && attr.map_state == IsViewable && attr.width > 1 &&
          attr.c_class == InputOutput) {
        return w;
      }
    }
    if (depth > 3) return 0;
    Window root_ret, parent_ret, *children = nullptr;
    unsigned int n = 0;
    Window found = 0;
    if (XQueryTree(dpy, w, &root_ret, &parent_ret, &children, &n)) {
      for (unsigned int i = 0; i < n && !found; ++i) {
        if (children[i] != parent) found = Search(children[i], pid, depth + 1);
      }
      if (children) XFree(children);
    }
    return found;
  }
  std::uintptr_t Find(Sint64 pid) { return Search(DefaultRootWindow(dpy), pid, 0); }
  bool Embed(std::uintptr_t id, const Rect& r) {
    XReparentWindow(dpy, Window(id), parent, r.x, r.y);
    XMoveResizeWindow(dpy, Window(id), r.x, r.y, unsigned(r.w), unsigned(r.h));
    XMapRaised(dpy, Window(id));
    XSync(dpy, False);
    return true;
  }
  void Place(std::uintptr_t id, const Rect& r) {
    XMoveResizeWindow(dpy, Window(id), r.x, r.y, unsigned(r.w), unsigned(r.h));
    XFlush(dpy);
  }
  void Focus(std::uintptr_t id) {
    XSetInputFocus(dpy, Window(id), RevertToParent, CurrentTime);
    XFlush(dpy);
  }
  void Close() {
    if (dpy) XCloseDisplay(dpy);
    dpy = nullptr;
  }
};
#endif

std::string Name(const Options& o, int i) {
  std::string name = i < int(o.names.size()) && !o.names[i].empty()
                         ? o.names[i]
                         : "Player " + std::to_string(i + 1);
  return name.substr(0, 15);  // Xbox gamertags are at most 15 characters
}

std::vector<std::string> CopyArgs(const Options& o, int i, const Rect& r, bool x11) {
  const fs::path root = i == 0 ? o.user_root : o.user_root / "splitscreen" / ("p" + std::to_string(i + 1));
  std::vector<std::string> args = {o.game.string()};
  args.insert(args.end(), o.forward.begin(), o.forward.end());
  const std::string name = Name(o, i);
  std::vector<std::string> own = {
      "--app.user_root=" + root.string(),
      "--app.log_root=" + (root / "logs").string(),
      // Every copy meets the others through LAN play. The machine id in each user folder gives
      // each copy its own address.
      "--online.enabled=true",
      "--online.lobby=lan",
      "--online.upnp=false",
      "--online.gamertag=" + name,
      "--kernel.gamertag=" + name,
      // One controller each, read while another copy has the focus.
      "--hid.pad_slot=" + std::to_string(i),
      "--hid.sdl.background_events=true",
      "--ui.fullscreen=false",
      "--ui.window_width=" + std::to_string(std::max(r.w, 320)),
      "--ui.window_height=" + std::to_string(std::max(r.h, 180)),
      "--ui.title=Castle Coop " + name,
  };
  if (x11) own.push_back("--ui.sdl.video_driver=x11");
  if (i > 0 && !o.all_audio) own.push_back("--apu.mute=true");
  // Our options come last, so they win over the same ones in o.forward.
  args.insert(args.end(), own.begin(), own.end());
  return args;
}

}  // namespace

int main(int argc, char** argv) {
  std::optional<Options> parsed = ParseArgs(argc, argv);
  if (!parsed) return 2;
  Options& o = *parsed;

  bool x11 = false;
#if !defined(_WIN32)
  // Moving windows between programs needs X11 (Xwayland on a Wayland desktop, and Steam Deck's
  // Game Mode is X11 anyway).
  if (std::getenv("DISPLAY")) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
    x11 = true;
  }
#endif
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "castle_splitscreen: SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  std::error_code ec;
  if (!fs::exists(o.game, ec)) {
    const std::string msg = "Cannot find the game at " + o.game.string();
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Castle Coop split screen", msg.c_str(), nullptr);
    return 1;
  }
  const fs::path shared_root = fs::absolute(o.user_root, ec);

  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
  if (!o.windowed) flags |= SDL_WINDOW_FULLSCREEN;
  // Full screen starts at the desktop's size, which also covers a desktop with no window manager.
  int start_w = 1280, start_h = 720;
  if (!o.windowed) {
    if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
      start_w = mode->w;
      start_h = mode->h;
    }
  }
  SDL_Window* window = SDL_CreateWindow("Castle Coop split screen", start_w, start_h, flags);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!window) {
    std::fprintf(stderr, "castle_splitscreen: no window: %s\n", SDL_GetError());
    return 1;
  }
  SDL_HideCursor();
  auto clear = [&] {
    if (!renderer) return;
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderPresent(renderer);
  };
  clear();
  SDL_PumpEvents();
  SDL_SyncWindow(window);

  Embedder embedder;
  if (!embedder.Open(window)) {
    std::fprintf(stderr, "castle_splitscreen: cannot reach the window system\n");
    return 1;
  }
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(window, &w, &h);
  std::vector<Rect> rects = Layout(o, o.players, w, h);

  // Each copy gets the first player's folder for DLC (REX_MARKETPLACE_ROOT) and logs to a file.
  SDL_Environment* env = SDL_CreateEnvironment(true);
  SDL_SetEnvironmentVariable(env, "REX_MARKETPLACE_ROOT", shared_root.string().c_str(), true);
  std::vector<Copy> copies(o.players);
  for (int i = 0; i < o.players; ++i) {
    const std::vector<std::string> args = CopyArgs(o, i, rects[i], x11);
    std::vector<const char*> argp;
    for (const std::string& a : args) argp.push_back(a.c_str());
    argp.push_back(nullptr);
    const fs::path log_dir = o.user_root / "splitscreen";
    fs::create_directories(log_dir, ec);
    const std::string log_path = (log_dir / ("p" + std::to_string(i + 1) + ".log")).string();
    SDL_IOStream* log = SDL_IOFromFile(log_path.c_str(), "w");
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argp.data());
    // Automated tests drive each copy with its own test pad file (REX_TEST_PAD_FILE.p1, .p2...).
    if (const char* pad = SDL_GetEnvironmentVariable(SDL_GetEnvironment(), "REX_TEST_PAD_FILE")) {
      const std::string own = std::string(pad) + ".p" + std::to_string(i + 1);
      SDL_SetEnvironmentVariable(env, "REX_TEST_PAD_FILE", own.c_str(), true);
    }
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env);
    if (log) {
      SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER,
                            SDL_PROCESS_STDIO_REDIRECT);
      SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_POINTER, log);
      SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    }
    copies[i].process = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!copies[i].process) {
      std::fprintf(stderr, "castle_splitscreen: cannot start %s: %s\n", o.game.string().c_str(),
                   SDL_GetError());
      for (Copy& c : copies) {
        if (c.process) SDL_KillProcess(c.process, true);
      }
      return 1;
    }
    copies[i].pid = SDL_GetNumberProperty(SDL_GetProcessProperties(copies[i].process),
                                          SDL_PROP_PROCESS_PID_NUMBER, 0);
    std::printf("castle_splitscreen: player %d (%s) is process %lld, log %s\n", i + 1,
                Name(o, i).c_str(), static_cast<long long>(copies[i].pid), log_path.c_str());
  }
  std::fflush(stdout);

  bool running = true;
  int exit_code = 0;
  Uint64 last_check = 0;
  while (running) {
    SDL_Event event;
    while (SDL_WaitEventTimeout(&event, 100)) {
      if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        running = false;
      } else if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
        SDL_GetWindowSizeInPixels(window, &w, &h);
        rects = Layout(o, o.players, w, h);
        for (int i = 0; i < o.players; ++i) {
          if (copies[i].embedded) embedder.Place(copies[i].window, rects[i]);
        }
        clear();
      } else if (event.type == SDL_EVENT_WINDOW_EXPOSED) {
        clear();
      } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
        // The keyboard goes to player 1.
        if (copies[0].embedded) embedder.Focus(copies[0].window);
      }
      if (!running) break;
    }
    const Uint64 now = SDL_GetTicks();
    if (now - last_check < 200) continue;
    last_check = now;
    for (int i = 0; i < o.players && running; ++i) {
      Copy& c = copies[i];
      int code = 0;
      if (SDL_WaitProcess(c.process, false, &code)) {
        std::printf("castle_splitscreen: player %d's copy closed (%d), closing the others\n", i + 1,
                    code);
        exit_code = code;
        running = false;
        break;
      }
      if (!c.embedded) {
        c.window = embedder.Find(c.pid);
        if (c.window && embedder.Embed(c.window, rects[i])) {
          c.embedded = true;
          std::printf("castle_splitscreen: player %d's window is in place\n", i + 1);
          if (i == 0) embedder.Focus(c.window);
        }
      }
    }
    std::fflush(stdout);
  }

  // Stop the copies before our window goes away, since theirs are inside it.
  for (Copy& c : copies) {
    if (c.process) SDL_KillProcess(c.process, false);
  }
  const Uint64 deadline = SDL_GetTicks() + 3000;
  for (Copy& c : copies) {
    if (!c.process) continue;
    while (!SDL_WaitProcess(c.process, false, nullptr) && SDL_GetTicks() < deadline) SDL_Delay(50);
    SDL_KillProcess(c.process, true);
    SDL_WaitProcess(c.process, true, nullptr);
    SDL_DestroyProcess(c.process);
  }
  embedder.Close();
  SDL_DestroyEnvironment(env);
  if (renderer) SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return exit_code;
}
