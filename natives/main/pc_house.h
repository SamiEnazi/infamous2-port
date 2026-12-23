/* Track C5, the house (work/maps/pc-game-blueprint.md): timers, script waits, script wake-ups.
 *
 *   PS3_PC_SCRIPTPOLL  a script's wait shorter than one PS3 frame ends one PS3 frame later, as on the PS3 (30 Hz clock):
 *                      "wait(0)" loops ask 30 times a second, not once per drawn frame. Gameplay camera only.
 *   PS3_PC_SCRIPTPRESS in a frame in which a button goes down, those waits end at their own time (0 = a script that asks
 *                      "did it go down?", true for one frame, misses 1 press in 2 at 60 fps and 9 in 10 at 300)
 *   PS3_PC_SCRIPTWAKE  the timers' wake-up of scripts, 0x38758 with 0x100F04, 0x109010 and 0x1081B8 (from "waiting on a
 *                      timer") as PC code: no temporary heap array, no guest calls but the VM and the rare paths
 *   PS3_PC_TIMERSKIP   a timer list with nothing to run is left without pushing the iterator guard
 *   PS3_PC_IDLESKIP    three per-actor updaters that would return at once are not called (entity_tick.cpp) */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

/* 0x79D34 from the script waits (lr = in 0x379E8): the due time, moved to the next PS3 frame when it is nearer than that */
uint32_t script_wait_due(const ppu_context* c, uint32_t time, int32_t which, uint32_t id);
/* around a due timer's two calls: the game's frame length reads the time since a held wait started */
bool held_wait_enter(Addr timer);
void held_wait_leave();
/* a button of a pad went down in this frame: the walk of the timers then lets every held wait go whose own time has come */
bool held_waits_press();
bool held_wait_over(Addr timer);                        /* (in such a frame) the timer is one of those */
const uint32_t kHeldTicks = 48;                         /* no held wait is due later than this from now */
bool timer_skip_on();
bool idle_skip_on();

void pc_house_install();                                /* main_thread.cpp's install(): switches read, hooks set */
void pc_house_report();
}
