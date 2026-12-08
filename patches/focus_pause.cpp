// Pause on focus loss (graphics.ini PauseOnFocusLoss, runtime/kernel/game_pause.h): the
// title's high-resolution clock, with paused time left out.
//
// sub_826BBCB0 is the title's QueryPerformanceCounter(LARGE_INTEGER* out); every timing path
// of the game (sub_82273680, the frame time sub_822736E0 the main loop and the limiter use)
// goes through it:
//     mr r11,r3 ; mftb r10 ; li r3,1 ; std r10,0(r11) ; blr
// The recompiled mftb is the host __rdtsc() (KeQueryPerformanceFrequency reports the TSC
// rate), so the hook stores Kernel::GuestTimebase(), the TSC minus the time spent paused, and
// returns TRUE as the original does. With nothing paused the value is the raw TSC, as before.
// The other mftb uses in the image are the XDK libraries' own short spin-wait timeouts, which
// compare two raw reads and are unaffected.

#include "game_pause.h"

#include <ppc_recomp_shared.h>

PPC_FUNC(sub_826BBCB0)
{
    PPC_STORE_U64(ctx.r3.u32, Kernel::GuestTimebase());
    ctx.r3.s64 = 1;
}
