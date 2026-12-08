// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>
#include <rex/settings_registry.h>

#if HOD_SPLIT_GAME
#include <cstdlib>
#include <format>
#include <string>

#include <rex/platform/dynlib.h>
#include <rex/platform/process.h>
#include <rex/ppc/image.h>

namespace {

constexpr int kGamePackVersion = 1;

// The game pack holds the code recompiled from the player's copy of the game (src/game_entry.cpp).
// It is searched in REX_LIBRARY_PATH, then next to the app.
const rex::ppc::PPCImage& LoadGamePack() {
  static rex::platform::DynamicLibrary library;
  auto fail = [](const std::string& why) -> const rex::ppc::PPCImage& {
    rex::ShowMessageBox(
        rex::MessageType::kError,
        std::format("Castle Coop could not load the game pack ({}).\n\nBuild it from your copy "
                    "of the game first: open the launcher and choose \"Build game\".",
                    why));
    std::exit(1);
  };
  if (!library.LoadNamed("hod_game", rex::platform::SymbolResolution::kImmediate)) {
    fail("hod_game was not found");
  }
  using VersionFn = int (*)();
  using ImageFn = const rex::ppc::PPCImage* (*)();
  auto version = reinterpret_cast<VersionFn>(library.GetRawSymbol("HodGamePackVersion"));
  auto image = reinterpret_cast<ImageFn>(library.GetRawSymbol("HodGetImage"));
  if (!version || !image) {
    fail("it is not a Castle Coop game pack");
  }
  if (version() != kGamePackVersion) {
    fail(std::format("it was built for another version of the app, rebuild it"));
  }
  return *image();
}

}  // namespace

#define HOD_IMAGE LoadGamePack()
#else
#include "generated/default/hod_init.h"
#define HOD_IMAGE kPPCImageConfig
#endif

class HodApp : public rex::app::TitleApp {
 public:
  HodApp() : TitleApp("hod", HOD_IMAGE) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    // XBLA titles run as the trial unless the content license says they were bought. The player
    // owns the copy this build recompiles, so report the full license. The config file and the
    // command line (--kernel.license_mask) can still override it.
    if (auto r = settings.SetText(rex::SettingLayer::kTitle, "kernel.license_mask", "1"); !r) {
      return r;
    }
    return TitleApp::OnConfigure(settings);
  }
};

#if defined(__ANDROID__)
// src/android_main.cpp provides SDL_main, which sets up paths and then calls this.
#define main hod_main
#endif
REX_TITLE_APP(HodApp)
