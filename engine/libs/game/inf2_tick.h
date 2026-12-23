/* inf2_tick.h -- the world tick's scheduler for the module's phase lists (track W1b; inf2_tick_run.h implements it, inside
 * inf2_dlogic.c). Main thread only. */
#ifndef INF2_TICK_H
#define INF2_TICK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct ppu_context;

/* The game's phase list `phase` (0-9) for this frame: only the members that are due, each with its own time step. Phase 0 begins
 * the frame. state = world + 0x10000 - 0x38C0 (+0 the phase, +4 the place of the member at work, +12 the twelve lists).
 * 0 = not done (PS3_PC_TICK=0, or the scheduler is not in charge of this frame): the caller runs the list as the game does. */
int inf2_tick_phase(struct ppu_context* c, uint32_t state, uint32_t phase, uint32_t return_address);

#ifdef __cplusplus
}
#endif
#endif
