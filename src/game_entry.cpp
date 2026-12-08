// hod - entry point of the game pack.
//
// The game pack (libhod_game.so / hod_game.dll) holds the code recompiled from the player's own
// copy of the game. It is built on the player's machine and never published. The app loads it at
// run time and asks it for the image description.

#include <rex/platform.h>

#include "generated/default/hod_init.h"

#if REX_PLATFORM_WIN32
#define HOD_GAME_EXPORT extern "C" __declspec(dllexport)
#else
#define HOD_GAME_EXPORT extern "C" __attribute__((visibility("default")))
#endif

/** Version of the contract between the app and the game pack. Bump it when either side changes. */
HOD_GAME_EXPORT int HodGamePackVersion() {
  return 1;
}

HOD_GAME_EXPORT const rex::ppc::PPCImage* HodGetImage() {
  return &kPPCImageConfig;
}
