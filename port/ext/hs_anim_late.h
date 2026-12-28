// hs_anim_late.h -- main waits later for the soldiers' animation lists (HS_ANIM_LATE). What it is: hs_anim_late.cpp.
#pragma once
#include "ppu_context.h"
typedef void (*hs_late_body)(ppu_context*);
extern "C" {
extern int hs_late_on;                   // -1 not asked yet, 0 off, 1 the switch, the turns or the counters are on
extern int hs_late_pending;              // 1: the soldiers' jobs run and main has not waited for them
void hs_late_kick(ppu_context* ctx);                              // func_00B45E04's entry: a list is about to be submitted
int  hs_late_wait(ppu_context* ctx, hs_late_body body);           // func_00B47550's entry; 1: put off, do nothing
void hs_late_waited(ppu_context* ctx);                            // the wait ran today's way and is over
int  hs_late_unlink(ppu_context* ctx, hs_late_body body);         // func_00B47614's entry; 1: put off
void hs_late_guard(ppu_context* ctx, unsigned fn);                // a function that may read or write bones is entered while pending
void hs_late_place(ppu_context* ctx, unsigned fn);                // one of the places where the wait must be over (points in the lifted code)
void hs_late_guard_n(ppu_context* ctx, unsigned fn, unsigned long long r1, unsigned long long r3, unsigned long long r4);     // both from native main
void hs_late_place_n(ppu_context* ctx, unsigned fn, unsigned long long r1);
void hs_late_drain(ppu_context* ctx);                             // func_00CAE13C's entry
void hs_late_jobwait(ppu_context* ctx, int after);                // func_00CAE0E8
void hs_late_wk(ppu_context* ctx, int which, int after);          // main's job waits by caller
void hs_late_step(int after);                                     // Havok's step 0xBD5C88
// hs_animsplit.cpp
void hs_animsplit_wait_game(ppu_context* ctx, hs_late_body body);
void hs_animsplit_unlink_game(ppu_context* ctx, hs_late_body body);
int  hs_animsplit_last(uint32_t head, uint32_t* handle, uint32_t* index);     // the job that ends a list, cut or not; 0 = none
}
