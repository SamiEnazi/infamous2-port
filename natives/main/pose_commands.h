/* The characters' animation pose commands, built on the main thread every frame (pose_commands.cpp).
 * main_thread.cpp lists them with their addresses. */
#pragma once
#include "game_memory.h"

namespace game {

void render_submit_geometry_batch(ppu_context*);  /* 00032C04: a character's pose for the frame, its job kicked */
void build_anim_pose_commands(ppu_context*);      /* 00030158: the clips -> the pose job's command lists */
bool build_anim_blend_set(ppu_context*);          /* 0002D288: one clip's blend of poses (false: the check's game pass) */
bool build_light_contribution_list(ppu_context*); /* 0002D8E4: (a guessed name) one clip's weighted poses */
bool build_light_contribution_list_multi(ppu_context*); /* 0002DC84: (a guessed name) one clip's phase-matched poses */
bool sample_fade_curve(ppu_context*);             /* 0002C9B8: a clip's weight at a time */

/* whole: 0x32C04 and 0x30158 both run as the PC code here, nothing checks them: the engine may make the poses without a
 * job (pc_pose_host.h, PS3_PC_POSE_HOST) */
void pose_commands_install(bool whole);

/* PS3_PC_MAIN1_CHECK for 00030158. The PC version first, on the game's state, calling nothing of the game: the
 * clips it would take out of the list (0x2FF84, which frees them) are only noted, so are the tracks it would move
 * (0x25D1C: their footstep events), and the job's buffers (0xF3668, the end) are not made. What it wrote (the command
 * lists, the objects' lists and the buffer offset, the clips' fields, the restart bits) is kept and put back as it
 * was; then the game's own version runs on the same input (the three list builders and the fade curve translated
 * too) and its results stay: only the game's commands reach job 218. Compared: every new entry of the four lists
 * (ints exactly, the floats near), the lists' counts and the offset, the clips' times and weights, which clips the
 * game took out against the ones noted, the restart bits, and the track values against the noted ones.
 * (0x32C04, render_submit_geometry_batch, kicks the job: it is not checked, its PC code runs in the check too.) */
struct PoseCheck {
    uint64_t calls, entries, wrong, nearInts, removedWrong, skipped, shown, ticksPc, ticksGame, trackUnknown;
    double worst;
};
extern PoseCheck g_poseCheck;
void pose_commands_check(ppu_context*, ppu_hook_body);
void pose_commands_check_report();                /* one stderr line: [main1-check] pose_commands ... */

}   /* namespace game */
