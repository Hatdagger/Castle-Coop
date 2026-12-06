// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "generated/default/hod_init.h"

class HodApp : public rex::app::TitleApp {
 public:
  HodApp() : TitleApp("hod", kPPCImageConfig) {}
};

#if defined(__ANDROID__)
// src/android_main.cpp provides SDL_main, which sets up paths and then calls this.
#define main hod_main
#endif
REX_TITLE_APP(HodApp)
