/* S1, the draw dispatch, as PC code (native/sys1; work/maps/main-thread-systems-plan.md section 3.3): draw_dispatch.cpp.
 * Groups 50-59 of main_thread.cpp's kGroups (S1 has 50-59). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum : int {
    kFpConstGroup = 50,     /* PS3_PC_FPCONST: a draw's fragment program constants 0x2FFB1C / 0x2FFE04 and the program bind 0x2FD088 */
    kAudioQGroup = 51,      /* PS3_PC_AUDIOQ: the sound engine's command queue: a parameter's command 0x33AC54, the locked push 0x575148 */
    kSurfaceGroup = 52,     /* PS3_PC_SURFACE: the viewport / scissor stack 0x21EBA4 (apply), 0x21EDD8 (push), 0x21EDB8 (pop), 0x21ED6C (top) */
};
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */

/* ---- PS3_PC_FPCONST ---- */
bool fp_standard_constants(ppu_context*);             /* 002FFB1C (program, view block): eye, viewport, time, blend constants */
bool fp_standard_constants_n(ppu_context*);           /* 002FFE04 the same + a normalised one (+0x78 >= 0: the game's) */
bool fp_bind_program(ppu_context*);                   /* 002FD088 (program): its address to the GPU if re-fetched, then +0x14 = 0 */
void fpBindProgram(ppu_context*, Addr program, uint32_t returnAddress);   /* 0x2FD088's work, for PC callers (render_submit.cpp) */
void fp_standard_constants_check(ppu_context*, ppu_hook_body);
void fp_standard_constants_n_check(ppu_context*, ppu_hook_body);
void fp_bind_program_check(ppu_context*, ppu_hook_body);

/* ---- PS3_PC_AUDIOQ ---- */
bool audio_param_command(ppu_context*);               /* 0033AC54 (-, id, f1 value, extra) -> 0x572338's command 2 into the queue */
bool audio_queue_push(ppu_context*);                  /* 00575148 (queue, message, bytes): the queue's light mutex + its ring */
void audio_param_command_check(ppu_context*, ppu_hook_body);
void audio_queue_push_check(ppu_context*, ppu_hook_body);

/* ---- PS3_PC_SURFACE ---- */
bool surface_apply(ppu_context*);                     /* 0021EBA4 (r3 surface, r4 stack entry): clip, handle, surface, viewport, scissor, masks */
bool surface_push(ppu_context*);                      /* 0021EDD8 (r3 surface): {surface, 0, 0, w, h} on the stack, applied (a full stack: the game's) */
bool surface_pop(ppu_context*);                       /* 0021EDB8: the stack's top off, the new top applied */
bool surface_top(ppu_context*);                       /* 0021ED6C: the top applied again */
void surface_apply_check(ppu_context*, ppu_hook_body);
void surface_push_check(ppu_context*, ppu_hook_body);

void draw_dispatch_install();                         /* main_thread.cpp's install(): switches read */
void draw_dispatch_check_report();                    /* [main1-check] lines for S1's checks */

}   /* namespace game */
