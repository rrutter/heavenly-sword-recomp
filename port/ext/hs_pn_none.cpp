// What hs_hooks.cpp and main.cpp ask of native main and its test tools, in a program that has not got them: nothing to do.
//   no pn_table.cpp among the lifted files (a program whose native main was left out by the builder, or built with --old-memory): all five
//   HS_PN_RELEASE (the release's native main, no lab tools): the four of hs_trap.cpp and hs_longwait.cpp
#include "hs_native_note.h"
struct ppu_context;
extern "C" void hs_longwait_hook(ppu_context*, int, int) {}
extern "C" void hs_heapchk(ppu_context*, const char*) {}
extern "C" void hs_trap_freeze(void) {}      // the PS5 title's freeze report
#ifdef HS_PN_RELEASE
extern "C" void hs_trap_init(void) {}
#else
extern "C" void hs_pn_main_tick(void) {}
extern "C" void hs_pn_main_is(ppu_context*) {}
extern "C" void hs_trap_init(void) { hs_native_say(0, 0, ""); }      // main() calls it first: the log says at once that this program runs old main, and why
extern "C" { extern int hs_pn_on; int hs_pn_on = 0; }      // the button log reads it (hs_hooks.cpp)
#endif
extern volatile unsigned int hs_fight_world; volatile unsigned int hs_fight_world = 0;      // the physics hook writes it; hs_fight.cpp holds it in lab programs
