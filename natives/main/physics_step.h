/* The physics step's main-thread part (0x4B902C) as PC code: physics_step.cpp.
 *
 * Twice a frame the game gathers the moving bodies, gives each one with shapes a job (213/200) with its shape list
 * and box, kicks the jobs in order, then waits for each in the same order and applies what it found (new contacts,
 * contacts gone, the bodies to wake). This file does all of that itself and still calls the game for the kick, the
 * waits, the allocator and the contact functions. */
#pragma once
#include "game_memory.h"

namespace game {

/* 0x4B902C (r3 = the physics object). false: busy on another thread (nothing changed, the game's version runs) */
bool physics_step(ppu_context*);

/* The check (PS3_PC_MAIN1_CHECK): before the game's version runs, the job records this version would kick are
 * worked out (reads only) and kept; every kick the game then makes (0x4BB2D0, physics_step_kick_seen from its hook,
 * before the kick runs) is compared with them: the record's words (but the output slot), the shape list, r6. */
struct PhysStepCheck {
    uint64_t calls, planned, seen, wrong, extra, notKicked, unchecked, shown;
};
extern PhysStepCheck g_physStepCheck;
void physics_step_check(ppu_context*, ppu_hook_body);
void physics_step_kick_seen(ppu_context*);     /* 0x4BB2D0's entry: r3 -> token out, r4 record, r5 shape list, r6 */
void physics_step_check_report();

}   /* namespace game */
