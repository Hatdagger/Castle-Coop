// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>
#include <rex/path_settings.h>
#include <rex/settings_registry.h>
#include <rex/ui/ui_system.h>

#include <cstdlib>

#include "generated/default/hod_init.h"
#include "online/hod_online.h"

class HodApp : public rex::app::TitleApp {
 public:
  HodApp() : TitleApp("hod", kPPCImageConfig) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    // XBLA titles run as the trial unless the content license says they were bought. The player
    // owns the copy this build recompiles, so report the full license. The config file and the
    // command line (--kernel.license_mask) can still override it.
    if (auto r = settings.SetText(rex::SettingLayer::kTitle, "kernel.license_mask", "1"); !r) {
      return r;
    }
    // Harmony of Despair clears or redraws its depth and color buffers after switching EDRAM
    // between them, so copying color bits into depth (and back) is wasted work: a few full-screen
    // 4x MSAA draws a frame. Checked in Chapter 1 and the menus.
    // --gpu.xenos.skip_color_depth_transfers=false turns the copies back on.
    if (auto r = settings.SetText(rex::SettingLayer::kTitle, "gpu.xenos.skip_color_depth_transfers",
                                  "true");
        !r) {
      return r;
    }
    if (auto r = TitleApp::OnConfigure(settings); !r) return r;
    settings_ = &settings;
    return settings.Register(online_settings_);
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    if (auto r = TitleApp::OnTitleLaunch(title); !r) return r;
    // Online play (docs/ONLINE.md): off unless online.enabled and online.lobby are set.
    // The profile name (kernel.gamertag, set by the launcher) is the online name too, unless
    // online.gamertag says otherwise.
    std::string profile_name;
    if (settings_) {
      if (auto found = settings_->Find("kernel.gamertag")) {
        if (auto* s = dynamic_cast<rex::Setting<std::string>*>(*found)) profile_name = s->Get();
      }
    }
    online_.Start(REX_PATHS().user_root.Get(), profile_name);
    // CASTLE_SHOW_FPS (set by the Android launcher's "Show FPS" option) opens the frame time
    // overlay, which F3 toggles on a keyboard.
    if (const char* fps = std::getenv("CASTLE_SHOW_FPS"); fps && fps[0] == '1') {
      if (rex::ui::IUISystem* ui = FindUI()) {
        ui->PostTask([ui] { ui->ShowOverlay("debug", true); });
      }
    }
    return {};
  }

  void OnTitleExit(rex::kernel::TitleExitReason reason) override {
    online_.Stop();
    TitleApp::OnTitleExit(reason);
  }

 private:
  rex::SettingsRegistry* settings_ = nullptr;
  castle::OnlineSettings online_settings_;
  castle::HodOnline online_{online_settings_};
};

#if defined(__ANDROID__)
// src/android_main.cpp provides SDL_main, which sets up paths and then calls this.
#define main hod_main
#endif
REX_TITLE_APP(HodApp)
