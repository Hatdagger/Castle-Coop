// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>
#include <rex/path_settings.h>

#include "generated/default/hod_init.h"
#include "online/hod_online.h"

class HodApp : public rex::app::TitleApp {
 public:
  HodApp() : TitleApp("hod", kPPCImageConfig) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    if (auto r = TitleApp::OnConfigure(settings); !r) return r;
    return settings.Register(online_settings_);
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    if (auto r = TitleApp::OnTitleLaunch(title); !r) return r;
    // Online play (docs/ONLINE.md): off unless online.enabled and online.lobby are set.
    online_.Start(REX_PATHS().user_root.Get());
    return {};
  }

  void OnTitleExit(rex::kernel::TitleExitReason reason) override {
    online_.Stop();
    TitleApp::OnTitleExit(reason);
  }

 private:
  castle::OnlineSettings online_settings_;
  castle::HodOnline online_{online_settings_};
};

#if defined(__ANDROID__)
// src/android_main.cpp provides SDL_main, which sets up paths and then calls this.
#define main hod_main
#endif
REX_TITLE_APP(HodApp)
