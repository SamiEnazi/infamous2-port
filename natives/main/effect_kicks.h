/* The effects' and lights' job kicks of the scene walk as PC code (effect_kicks.cpp, group PS3_PC_FXKICKS, S2 of
 * work/maps/main-thread-systems-plan.md).
 *
 * Six small functions each build one SPU job description in the job ring of a manager and queue it: the particle
 * emitter's (0x2C7C8C, 59-72 a frame), the ribbon's (0x2D523C), and four light draw jobs (0x483450 60 a frame,
 * 0x4830CC 43, 0x12026C 39, 0x1205D8 9). Four of them also start the manager right away (its "flush", 0x38AC78 =
 * cellSpursReadyCountStore, one per job: 136-141 of the frame's 287-448 flushes). Here the description is written by
 * PC code and, inside a batch, the flush is left for the end of the batch: one per manager instead of one per job.
 * The batches are the actor step 0x2C0020 (every emitter and ribbon of a frame), the light records 0x2EE4F0 (ten
 * light jobs a call) and the light list 0x2ECF74.
 *
 * Safe because nothing in a batch waits for a job of the same batch: the ring's own waits (0x38ACAC wrapping,
 * 0x38AE0C swapping sides) flush before they wait, and the native job runner's every wait claims what is queued
 * first. Batching is off with the PS3's SPURS (PS3_NATIVE_JOBS=0), whose waits do not. PS3_PC_FXKICKS_BATCH=0: every
 * job flushes as the game did. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kFxKicksGroup = 30 };                            /* its switch in main_thread.cpp's kGroups (S2 has 30-39) */

void fx_emitter_kick(ppu_context*);                     /* 002C7C8C gcm_build_draw_command (the emitter's job 201) */
void fx_ribbon_kick(ppu_context*);                      /* 002D523C build_ribbon_draw_cmd */
void light_job_records(ppu_context*);                   /* 00483450 build_draw_command3 (a light record's draw job) */
void light_job_shadow(ppu_context*);                    /* 004830CC build_draw_command2 (a shadow light's draw job) */
void light_job_shadow2(ppu_context*);                   /* 0012026C build_gcm_command_buffer (the other shadow light job) */
void light_job_list(ppu_context*);                      /* 001205D8 build_gcm_command_buffer_b (a light list's job) */

/* PS3_PC_MAIN1_CHECK: the game's version runs (its job goes), then the PC version builds the same description into
 * host memory from the same input; every word compared but the stack padding the game copies in */
void fx_emitter_kick_check(ppu_context*, ppu_hook_body);
void fx_ribbon_kick_check(ppu_context*, ppu_hook_body);
void light_job_records_check(ppu_context*, ppu_hook_body);
void light_job_shadow_check(ppu_context*, ppu_hook_body);
void light_job_shadow2_check(ppu_context*, ppu_hook_body);
void light_job_list_check(ppu_context*, ppu_hook_body);
void fx_kicks_check_report();

/* the batches' hooks (0x2C0020, 0x2EE4F0, 0x2ECF74); main_thread.cpp's install calls this when the group is on */
void fx_kicks_install(bool check, bool on);

}   /* namespace game */
