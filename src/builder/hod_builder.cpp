// hod_builder - builds the Castle Coop game pack from the player's own copy of the game.
//
// The published app holds no code or data from the game. This tool turns the player's packages
// into the game pack the app loads (src/game_entry.cpp):
//   1. extract  unpack the base game, Title Update and DLC packages with `rexglue vfs dump`
//   2. codegen  write the manifest (base modules + one entry per DLC code DLL), run codegen, give
//               every module its own function table range, run codegen again
//   3. compile  compile the generated C++ in parallel and link hod_game plus one library per
//               DLC module
//   4. export   (optional, --export) copy the unpacked game files next to the pack, for a PC that
//               builds the pack for an Android device (scripts/make_pc_android_builder.py)
// It runs the same way on Windows, Linux and Android (where the launcher starts it). How to call
// the compiler comes from the kit's plan.txt (scripts/make_builder_kit.py).
//
// Progress goes to stdout as lines the launcher reads:
//   STAGE <name>
//   PROGRESS <done> <total>
//   ERROR <text>
//   DONE <seconds>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;

namespace {

std::mutex g_out_mutex;
// --console: progress for a person at a terminal instead of the launcher's protocol.
bool g_console = false;
std::string g_stage;
bool g_progress_line = false;

const char* StageTitle(const std::string& stage) {
  if (stage == "extract") return "Unpacking your game packages";
  if (stage == "codegen") return "Recompiling the game code";
  if (stage == "compile") return "Compiling and linking (the long part)";
  if (stage == "export") return "Copying the game files next to the pack";
  return "";
}

void Say(const std::string& line) {
  std::lock_guard lock(g_out_mutex);
  if (g_console) {
    if (line.rfind("PROGRESS ", 0) == 0) {
      unsigned long done = 0, total = 0;
      std::sscanf(line.c_str() + 9, "%lu %lu", &done, &total);
      std::printf("\r  %lu of %lu", done, total);
      g_progress_line = true;
      std::fflush(stdout);
      return;
    }
    if (g_progress_line) std::fputc('\n', stdout);
    g_progress_line = false;
    if (line.rfind("STAGE ", 0) == 0) {
      g_stage = line.substr(6);
      std::printf("%s...\n", StageTitle(g_stage));
    } else if (line.rfind("DONE ", 0) == 0) {
      const long secs = std::atol(line.c_str() + 5);
      std::printf("Finished in %ld min %ld s.\n", secs / 60, secs % 60);
    } else if (line.rfind("ERROR ", 0) == 0) {
      std::printf("ERROR: %s\n", line.c_str() + 6);
    } else if (line.rfind("WARN ", 0) == 0) {
      std::printf("Note: %s\n", line.c_str() + 5);
    } else {
      std::printf("%s\n", line.c_str());
    }
    std::fflush(stdout);
    return;
  }
  std::fputs(line.c_str(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

[[noreturn]] void Fail(const std::string& why) {
  Say("ERROR " + why);
  std::exit(1);
}

std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    Fail("cannot read " + path.string());
  }
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void WriteFile(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    Fail("cannot write " + path.string());
  }
  out << text;
}

// Runs a program and waits. Output goes to the log file when given, else is inherited.
int Run(const std::vector<std::string>& args, const fs::path& log = {}) {
#if defined(_WIN32)
  std::wstring cmd;
  for (const std::string& a : args) {
    // Paths come from fs::path::string(), which is in the ANSI code page on Windows.
    std::wstring w(MultiByteToWideChar(CP_ACP, 0, a.data(), static_cast<int>(a.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_ACP, 0, a.data(), static_cast<int>(a.size()), w.data(), static_cast<int>(w.size()));
    if (!cmd.empty()) cmd += L' ';
    if (w.find_first_of(L" \t\"") == std::wstring::npos && !w.empty()) {
      cmd += w;
      continue;
    }
    cmd += L'"';
    size_t slashes = 0;
    for (wchar_t c : w) {
      if (c == L'\\') {
        ++slashes;
      } else if (c == L'"') {
        cmd.append(slashes * 2 + 1, L'\\');
        cmd += c;
        slashes = 0;
        continue;
      } else {
        slashes = 0;
      }
      cmd += c;
    }
    cmd.append(slashes, L'\\');
    cmd += L'"';
  }
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE out = INVALID_HANDLE_VALUE;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  if (!log.empty()) {
    out = CreateFileW(log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, nullptr);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out;
    si.hStdError = out;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  }
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                      nullptr, &si, &pi)) {
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    return -1;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
  return static_cast<int>(code);
#else
  std::vector<char*> argv;
  for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (!log.empty()) {
    posix_spawn_file_actions_addopen(&actions, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
  }
  pid_t pid = 0;
  const int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0) {
    return -1;
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

// Splits a plan line into arguments: spaces separate, double quotes group, \" is a literal quote.
std::vector<std::string> SplitArgs(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  bool quoted = false;
  bool any = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '\\' && i + 1 < line.size() && line[i + 1] == '"') {
      cur += '"';
      any = true;
      ++i;
    } else if (c == '"') {
      quoted = !quoted;
      any = true;
    } else if (!quoted && (c == ' ' || c == '\t')) {
      if (any) out.push_back(cur);
      cur.clear();
      any = false;
    } else {
      cur += c;
      any = true;
    }
  }
  if (any) out.push_back(cur);
  return out;
}

struct Options {
  fs::path content;   // The player's packages.
  fs::path work;      // Scratch: assets, manifest, generated code, objects.
  fs::path out;       // Where the game pack goes.
  fs::path kit;       // The builder kit: plan.txt, manifest template, sources, headers.
  fs::path rexglue;   // The rexglue tool.
  unsigned jobs = 0;
  std::set<std::string> steps{"extract", "codegen", "compile"};
  std::set<std::string> only;  // Build only these libraries (testing, partial rebuilds).
  std::map<std::string, std::string> vars;  // --var NAME=value, used as {NAME} in the plan.
  fs::path export_dir;  // --export: also put the unpacked game files here, next to the pack.
};

// The plan, written by the app's build: key=value lines, values may use {KIT} {WORK} {OUT}.
struct Plan {
  std::map<std::string, std::string> values;

  bool Has(const std::string& key) const { return values.count(key) != 0; }

  // The value split into arguments, then {KIT} and the other names filled in per argument, so
  // folders with spaces in their names stay one argument.
  std::vector<std::string> Args(const std::string& key, const Options& o) const {
    auto it = values.find(key);
    if (it == values.end()) Fail("plan has no " + key);
    std::vector<std::string> args = SplitArgs(it->second);
    for (std::string& v : args) {
      auto sub = [&v](const std::string& from, const std::string& to) {
        for (size_t pos = 0; (pos = v.find(from, pos)) != std::string::npos; pos += to.size()) {
          v.replace(pos, from.size(), to);
        }
      };
      sub("{KIT}", o.kit.generic_string());
      sub("{WORK}", o.work.generic_string());
      sub("{OUT}", o.out.generic_string());
      for (const auto& [name, value] : o.vars) sub("{" + name + "}", value);
    }
    return args;
  }

  std::string Get(const std::string& key, const Options& o) const {
    std::vector<std::string> args = Args(key, o);
    return args.empty() ? std::string() : args.front();
  }
};

Plan LoadPlan(const fs::path& path) {
  Plan plan;
  std::istringstream in(ReadFile(path));
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    plan.values[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return plan;
}

std::vector<fs::path> FindFiles(const fs::path& root, const std::function<bool(const fs::path&)>& match) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec) && match(it->path())) out.push_back(it->path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

bool PathHas(const fs::path& p, const std::string& needle) {
  return Lower(p.generic_string()).find(Lower(needle)) != std::string::npos;
}

// ---- 1. extract -------------------------------------------------------------------------------

void Extract(const Options& o) {
  Say("STAGE extract");
  const fs::path assets = o.work / "assets";
  const fs::path update = o.work / "assets_update";
  const fs::path dlc_out = assets / "dlc";
  const fs::path content = o.work / "user" / "0000000000000000" / "58410A7A" / "00000002";

  std::vector<fs::path> base;
  if (!o.content.empty()) {
    base = FindFiles(o.content, [](const fs::path& p) { return PathHas(p, "58410A7A/000D0000/"); });
  }
  if (base.empty() && fs::is_regular_file(assets / "default.xex")) {
    // Players who set up the game before the builder existed already have the unpacked files.
    Say("WARN no packages found, using the files already unpacked in " + assets.string());
    return;
  }
  if (base.empty()) {
    Fail("the base game package (58410A7A/000D0000/...) was not found in " + o.content.string());
  }
  auto tu = FindFiles(o.content, [](const fs::path& p) { return PathHas(p, "Cache/TU_"); });
  auto dlc = FindFiles(o.content, [](const fs::path& p) { return PathHas(p, "58410A7A/00000002/"); });
  const size_t total = 1 + (tu.empty() ? 0 : 1) + dlc.size();
  size_t done = 0;
  auto dump = [&](const fs::path& pkg, const fs::path& to) {
    if (Run({o.rexglue.string(), "vfs", "dump", pkg.string(), to.string()},
            o.work / "logs" / ("extract-" + pkg.filename().string() + ".txt")) != 0) {
      Fail("could not unpack " + pkg.string());
    }
    Say("PROGRESS " + std::to_string(++done) + " " + std::to_string(total));
  };

  std::error_code ec;
  fs::create_directories(o.work / "logs");
  // Empty the folders rather than delete them: on Android they can be links to the game folder.
  for (const fs::path& dir : {assets, update}) {
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code rm;
      fs::remove_all(it->path(), rm);
    }
    ec.clear();
  }
  dump(base.front(), assets);
  if (!tu.empty()) {
    dump(tu.front(), update);
    // The Title Update's .xexp/.dllp files sit next to the files they patch.
    fs::copy(update, assets, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
  } else {
    Say("WARN no Title Update found; the game expects Title Update #1");
  }
  fs::create_directories(content);
  for (const fs::path& pkg : dlc) {
    dump(pkg, dlc_out / pkg.filename().string().substr(0, 8));
    fs::copy_file(pkg, content / pkg.filename(), fs::copy_options::overwrite_existing, ec);
  }
}

// ---- 2. codegen -------------------------------------------------------------------------------

constexpr const char* kDlcBegin = "# BEGIN DLC MODULES";
constexpr const char* kDlcEnd = "# END DLC MODULES";

// One [[modules]] entry per DLC code DLL (scripts/gen_dlc_modules.py).
std::string DlcModules(const Options& o) {
  const fs::path dlc = o.work / "assets" / "dlc";
  std::string text = std::string(kDlcBegin) + "\n";
  std::map<std::string, std::string> seen;
  std::vector<fs::path> dlls = FindFiles(dlc, [](const fs::path& p) { return Lower(p.extension().string()) == ".dll"; });
  std::sort(dlls.begin(), dlls.end());  // Same order as scripts/gen_dlc_modules.py.
  for (const fs::path& dll : dlls) {
    const fs::path rel = fs::relative(dll, dlc);
    const std::string pkg = rel.begin()->string();
    const std::string guest = fs::relative(dll, dlc / pkg).generic_string();
    if (!seen.emplace(Lower(guest), pkg).second) {
      Fail("two DLC packages hold " + guest);
    }
    std::string out = "generated/dlc_" + Lower(dll.stem().string());
    std::replace(out.begin(), out.end(), ' ', '_');
    std::replace(out.begin() + 10, out.end(), '.', '_');
    text += "\n[[modules]]\nguest_path = \"" + guest + "\"\nfile_path = \"" +
            fs::relative(dll, o.work).generic_string() + "\"\nout_directory_path = \"" + out +
            "\"\nincludes = []\n";
  }
  return text + "\n" + kDlcEnd + "\n";
}

void RunCodegen(const Options& o) {
  if (Run({o.rexglue.string(), "codegen", (o.work / "hod_manifest.toml").string()},
          o.work / "logs" / "codegen.txt") != 0) {
    Fail("code generation failed, see " + (o.work / "logs" / "codegen.txt").string());
  }
}

// Every module gets its own function table range (scripts/assign_function_tables.py).
void AssignTables(const Options& o) {
  constexpr unsigned long long kStart = 0x8C000000ull;
  constexpr unsigned long long kEnd = 0x90000000ull;
  constexpr unsigned long long kThunkReserve = 0x10000ull;
  std::string text = ReadFile(o.work / "hod_manifest.toml");
  text = std::regex_replace(text, std::regex(R"((^|\n)function_table_base = [^\n]*)"), "");
  const std::regex out_dir(R"re((\n?out_directory_path = "([^"]+)"))re");
  std::string result;
  unsigned long long next = kStart;
  auto begin = std::sregex_iterator(text.begin(), text.end(), out_dir);
  size_t last = 0;
  for (auto it = begin; it != std::sregex_iterator(); ++it) {
    const std::string dir = (*it)[2];
    const std::string pch = ReadFile(o.work / dir / "hod_pch.h");
    std::smatch m;
    if (!std::regex_search(pch, m, std::regex(R"(#define REX_CODE_SIZE (0x[0-9A-Fa-f]+))"))) {
      Fail("no REX_CODE_SIZE in " + dir);
    }
    unsigned long long size = (std::stoull(m[1], nullptr, 16) + kThunkReserve) * 2;
    size = (size + 0xFFFF) & ~0xFFFFull;
    char line[96];
    std::snprintf(line, sizeof(line), "\nfunction_table_base = 0x%08llX", next);
    result += text.substr(last, it->position() + it->length() - last) + line;
    last = it->position() + it->length();
    next += size;
    if (next > kEnd) Fail("function tables do not fit below 0x90000000");
  }
  result += text.substr(last);
  WriteFile(o.work / "hod_manifest.toml", result);
}

void Codegen(const Options& o) {
  Say("STAGE codegen");
  std::string manifest = ReadFile(o.kit / "hod_manifest.toml");
  const size_t b = manifest.find(kDlcBegin);
  const size_t e = manifest.find(kDlcEnd);
  if (b != std::string::npos && e != std::string::npos) {
    manifest.erase(b, e + std::strlen(kDlcEnd) - b);
  }
  manifest += "\n" + DlcModules(o);
  WriteFile(o.work / "hod_manifest.toml", manifest);
  // hook_sources = ["src"]: codegen reads the hook declarations from the app's sources.
  std::error_code ec;
  fs::create_directories(o.work / "src", ec);
  fs::copy(o.kit / "src", o.work / "src", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
  if (ec) Fail("copying the kit sources failed: " + ec.message());
  Say("PROGRESS 0 3");
  RunCodegen(o);
  Say("PROGRESS 1 3");
  AssignTables(o);
  RunCodegen(o);
  Say("PROGRESS 3 3");
}

// ---- 3. compile -------------------------------------------------------------------------------

struct Library {
  std::string name;          // hod_game, hod_dllSoma, ...
  fs::path dir;              // Generated sources.
  std::vector<fs::path> sources;
};

std::vector<fs::path> ReadSources(const fs::path& dir) {
  std::vector<fs::path> out;
  const std::string text = ReadFile(dir / "sources.cmake");
  const std::regex src(R"(\$\{CMAKE_CURRENT_LIST_DIR\}/([^\s\)]+\.cpp))");
  for (auto it = std::sregex_iterator(text.begin(), text.end(), src); it != std::sregex_iterator(); ++it) {
    out.push_back(dir / (*it)[1].str());
  }
  return out;
}

std::vector<Library> FindLibraries(const Options& o) {
  std::vector<Library> libs;
  Library game{"hod_game", o.work / "generated" / "default", ReadSources(o.work / "generated" / "default")};
  for (const char* extra : {"src/game_entry.cpp", "src/hod_hooks.cpp", "src/rexglue_host_alloc_stub.cpp"}) {
    game.sources.push_back(o.kit / extra);
  }
  libs.push_back(game);
  // dll_targets.cmake: add_library(<target> SHARED ...) after include(generated/<dir>/sources.cmake)
  const std::string targets = ReadFile(o.work / "generated" / "default" / "dll_targets.cmake");
  const std::regex inc(R"(include\((generated/[^/]+)/sources\.cmake\)[\s\S]*?add_library\((\S+) SHARED)");
  for (auto it = std::sregex_iterator(targets.begin(), targets.end(), inc); it != std::sregex_iterator(); ++it) {
    const fs::path dir = o.work / (*it)[1].str();
    libs.push_back({(*it)[2].str(), dir, ReadSources(dir)});
    libs.back().sources.push_back(o.kit / "src" / "rexglue_host_alloc_stub.cpp");
  }
  return libs;
}

void Compile(const Options& o, const Plan& plan) {
  Say("STAGE compile");
  std::vector<Library> libs = FindLibraries(o);
  if (!o.only.empty()) {
    std::erase_if(libs, [&o](const Library& l) { return !o.only.count(l.name); });
  }
  const fs::path obj_root = o.work / "obj";
  struct Job {
    const Library* lib;
    fs::path src;
    fs::path obj;
  };
  std::vector<Job> jobs;
  for (const Library& lib : libs) {
    for (const fs::path& src : lib.sources) {
      jobs.push_back({&lib, src, obj_root / lib.name / (src.filename().string() + ".o")});
    }
  }
  // Biggest files first, so the long ones do not end up alone at the tail.
  std::stable_sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) {
    std::error_code ec;
    return fs::file_size(a.src, ec) > fs::file_size(b.src, ec);
  });
  const size_t total = jobs.size() + libs.size();
  std::atomic<size_t> next{0};
  std::atomic<size_t> done{0};
  std::atomic<bool> failed{false};
  const std::vector<std::string> cxx = plan.Args("cxx", o);
  const std::vector<std::string> cxxflags = plan.Args("cxxflags", o);
  auto worker = [&] {
    for (size_t i; !failed && (i = next++) < jobs.size();) {
      const Job& job = jobs[i];
      std::error_code ec;
      // Reuse an object newer than its source, so a stopped build can resume.
      if (fs::exists(job.obj, ec) && fs::last_write_time(job.obj, ec) > fs::last_write_time(job.src, ec)) {
        Say("PROGRESS " + std::to_string(++done) + " " + std::to_string(total));
        continue;
      }
      fs::create_directories(job.obj.parent_path(), ec);
      std::vector<std::string> args = cxx;
      args.insert(args.end(), cxxflags.begin(), cxxflags.end());
      args.push_back("-I" + job.lib->dir.generic_string());
      args.push_back("-I" + o.work.generic_string());
      args.push_back("-I" + o.kit.generic_string());
      args.push_back("-I" + (o.kit / "src").generic_string());
      args.push_back("-c");
      args.push_back(job.src.string());
      args.push_back("-o");
      args.push_back(job.obj.string() + ".tmp");
      const fs::path log = o.work / "logs" / "compile" / (job.lib->name + "-" + job.src.filename().string() + ".txt");
      fs::create_directories(log.parent_path(), ec);
      if (Run(args, log) != 0) {
        failed = true;
        Say("ERROR compiling " + job.src.filename().string() + " failed, see " + log.string());
        return;
      }
      fs::rename(job.obj.string() + ".tmp", job.obj, ec);
      Say("PROGRESS " + std::to_string(++done) + " " + std::to_string(total));
    }
  };
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < o.jobs; ++t) threads.emplace_back(worker);
  for (auto& t : threads) t.join();
  if (failed) std::exit(1);

  const std::vector<std::string> ld = plan.Args("ld", o);
  const std::vector<std::string> ldflags = plan.Args("ldflags", o);
  const std::string prefix = plan.Has("lib_prefix") ? plan.Get("lib_prefix", o) : "";
  const std::string suffix = plan.Get("lib_suffix", o);
  fs::create_directories(o.out);
  next = 0;
  std::vector<std::thread> linkers;
  auto link_worker = [&] {
    for (size_t i; !failed && (i = next++) < libs.size();) {
      const Library& lib = libs[i];
      const fs::path output = o.out / (prefix + lib.name + suffix);
      // The object list goes in a response file: Windows command lines stop at 32k characters.
      // Forward slashes and plain quotes read the same with GNU and Windows response file rules.
      std::string rsp;
      auto add = [&rsp](const std::string& a) { rsp += "\"" + a + "\"\n"; };
      for (const fs::path& src : lib.sources) {
        add((obj_root / lib.name / (src.filename().string() + ".o")).generic_string());
      }
      for (const std::string& f : ldflags) {
        std::string v = f;
        for (size_t pos; (pos = v.find("{NAME}")) != std::string::npos;) v.replace(pos, 6, lib.name);
        add(v);
      }
      add("-o");
      add(output.generic_string());
      const fs::path log = o.work / "logs" / "link" / (lib.name + ".txt");
      std::error_code ec;
      fs::create_directories(log.parent_path(), ec);
      const fs::path rsp_path = o.work / "logs" / "link" / (lib.name + ".rsp");
      WriteFile(rsp_path, rsp);
      std::vector<std::string> args = ld;
      args.push_back("@" + rsp_path.generic_string());
      if (Run(args, log) != 0) {
        failed = true;
        Say("ERROR linking " + lib.name + " failed, see " + log.string());
        return;
      }
      Say("PROGRESS " + std::to_string(++done) + " " + std::to_string(total));
    }
  };
  for (unsigned t = 0; t < o.jobs; ++t) linkers.emplace_back(link_worker);
  for (auto& t : linkers) t.join();
  if (failed) std::exit(1);
  // The app checks this stamp to know the pack is complete. kit.txt says what the pack was built
  // for (target, and abi: which build of the app's own libraries it links against).
  std::string stamp = "version=1\nlibraries=" + std::to_string(libs.size()) + "\n";
  if (fs::is_regular_file(o.kit / "kit.txt")) {
    std::string kit = ReadFile(o.kit / "kit.txt");
    if (!kit.empty() && kit.back() != '\n') kit += '\n';
    stamp += kit;
  }
  stamp += "built=" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch()).count()) + "\n";
  WriteFile(o.out / "hod_game_pack.txt", stamp);
}

// ---- 4. export (building on a PC for another device) ------------------------------------------

// Puts the unpacked game files next to the pack, so the whole folder can go to the device as is.
void Export(const Options& o) {
  Say("STAGE export");
  std::error_code ec;
  const char* dirs[] = {"assets", "assets_update", "user"};
  size_t done = 0;
  for (const char* name : dirs) {
    const fs::path from = o.work / name;
    const fs::path to = o.export_dir / name;
    if (!fs::is_directory(from)) Fail("nothing to export: " + from.string() + " is missing");
    // user/ also holds the player's saves when the export goes straight to the game folder
    // (Linux launcher), so it is only added to, never cleared.
    if (std::strcmp(name, "user") != 0) fs::remove_all(to, ec);
    fs::create_directories(to, ec);
    fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) Fail("copying " + from.string() + " to " + to.string() + " failed: " + ec.message());
    Say("PROGRESS " + std::to_string(++done) + " " + std::to_string(std::size(dirs)));
  }
}

void Usage() {
  std::fputs(
      "usage: hod_builder --content <dir> --work <dir> --out <dir> --kit <dir> --rexglue <path>\n"
      "                   [--jobs <n>] [--steps extract,codegen,compile] [--only lib1,lib2]\n"
      "                   [--var NAME=value ...]  ({NAME} in plan.txt)\n"
      "                   [--export <dir>]  (copy the unpacked game files there too)\n"
      "                   [--console]  (progress for a terminal instead of the launcher)\n",
      stderr);
  std::exit(2);
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) Usage();
      return argv[++i];
    };
    if (a == "--content") o.content = value();
    else if (a == "--work") o.work = value();
    else if (a == "--out") o.out = value();
    else if (a == "--kit") o.kit = value();
    else if (a == "--rexglue") o.rexglue = value();
    else if (a == "--export") o.export_dir = value();
    else if (a == "--console") g_console = true;
    else if (a == "--jobs") o.jobs = static_cast<unsigned>(std::stoul(value()));
    else if (a == "--var") {
      const std::string v = value();
      const size_t eq = v.find('=');
      if (eq == std::string::npos) Usage();
      o.vars[v.substr(0, eq)] = v.substr(eq + 1);
    } else if (a == "--only") {
      std::stringstream ss(value());
      for (std::string s; std::getline(ss, s, ',');) o.only.insert(s);
    } else if (a == "--steps") {
      o.steps.clear();
      std::stringstream ss(value());
      for (std::string s; std::getline(ss, s, ',');) o.steps.insert(s);
    } else Usage();
  }
  if (o.work.empty() || o.out.empty() || o.kit.empty()) Usage();
  if (o.jobs == 0) o.jobs = std::max(1u, std::thread::hardware_concurrency());
  o.work = fs::absolute(o.work);
  o.out = fs::absolute(o.out);
  o.kit = fs::absolute(o.kit);
  fs::create_directories(o.work / "logs");
  const auto start = std::chrono::steady_clock::now();
  if (o.steps.count("extract")) {
    if (o.rexglue.empty()) Usage();
    Extract(o);
  }
  if (o.steps.count("codegen")) {
    if (o.rexglue.empty()) Usage();
    Codegen(o);
  }
  if (o.steps.count("compile")) {
    Compile(o, LoadPlan(o.kit / "plan.txt"));
  }
  if (!o.export_dir.empty()) {
    o.export_dir = fs::absolute(o.export_dir);
    Export(o);
  }
  const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
  Say("DONE " + std::to_string(secs));
  return 0;
}
