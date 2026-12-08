// hod - ReXGlue Recompiled Project

#include <thread>

#include <rex/ppc/hook.h>

#include "generated/default/hod_funcs.h"

// The renderer's wait for command ring space (sub_82643A38) calls this in a loop: 32 no-op delay
// instructions, then a check of how far the GPU has read. On the console that spins one of six
// hardware threads; here it spins a host core that the GPU command thread may need, which on a
// phone chip with four fast cores costs frames. Give the core away on each turn of the loop.
REX_EXTERN(__imp__sub_8263D048);
REX_HOOK_RAW(sub_8263D048) {
  std::this_thread::yield();
  __imp__sub_8263D048(ctx, base);
}
