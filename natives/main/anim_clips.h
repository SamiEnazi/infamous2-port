/* The rest of the characters' animation bookkeeping on the main thread (anim_clips.cpp): the clips' clocks, the scene
 * lookups by type, the bone copies into the attachments, an attached object's transform and the attachments' update.
 * main_thread.cpp lists them with their addresses. */
#pragma once
#include "game_memory.h"

namespace game {

void update_anim_clip_weights(ppu_context*);   /* 0002E644: each clip's time moves on by the frame (+ its markers, its end) */
void anim_query_by_type(ppu_context*);         /* 0010EF44: (a guessed name) the scene objects of one key near a target -> an array */
void anim_query_by_type_one(ppu_context*);     /* 0010F2D8: the same, the first one only */
void refresh_and_copy_bones(ppu_context*);     /* 00294BB8: a skeleton's bone matrices into a proxy's list */
void entity_transform_update(ppu_context*);    /* 0032557C: an attached object's bones and its place on its parent; its state machine */
void update_attached_objects(ppu_context*);    /* 0035C8D4: a character's attachments: look, fade lists, transform, nodes */

/* 0x294BB8 is also hooked by the critical-jobs probe (engine/libs/game/inf2_critprobe.c, PS3_CRIT_PROBE): with that on,
 * leave this function's slot to the probe (its hook runs the translated body). Same test as the runner's env_int. */
bool anim_clips_crit_probe_on();

/* PS3_PC_MAIN1_CHECK for the three that cannot simply run twice:
 *  0x2E644: the PC version first, "dry" (no call into the game: a call it would make marks the call as not comparable),
 *    what it wrote is put back; then the game's runs and stays. Compared: the weights record (+4 +8 +0xC +0x10, the list
 *    of clips it builds), the global that points at it, each clip's time (+0x28, near), rate (+0x38) and marker (+0x3C).
 *  0x294BB8, 0x32557C: the game's first (it stays: its calls, the dirty list, the state machine, are made once); what it
 *    wrote of the copies and the transform is noted and put back as it was; the PC version then runs without the calls
 *    the game's made already (0x294BB8: the dirty list sees the record listed; 0x32557C: the state machine is held back)
 *    and its words are compared with the game's. */
void anim_clip_weights_check(ppu_context*, ppu_hook_body);
void refresh_bones_check(ppu_context*, ppu_hook_body);
void entity_transform_check(ppu_context*, ppu_hook_body);
void anim_clips_check_report();                /* stderr lines: [main1-check] anim_clips ... */

}   /* namespace game */
