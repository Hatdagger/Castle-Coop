// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>
#include <rex/settings_registry.h>

#include "generated/default/hod_init.h"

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
    return TitleApp::OnConfigure(settings);
  }
};

#if defined(__ANDROID__)
// src/android_main.cpp provides SDL_main, which sets up paths and then calls this.
#define main hod_main
#endif
REX_TITLE_APP(HodApp)
