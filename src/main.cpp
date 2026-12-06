// hod - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "generated/default/hod_init.h"

class HodApp : public rex::app::TitleApp {
 public:
  HodApp() : TitleApp("hod", kPPCImageConfig) {}
};

REX_TITLE_APP(HodApp)
