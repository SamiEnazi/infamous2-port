/* S5, the frame housekeeping of the main thread (native/sys5, work/maps/main-thread-systems-plan.md §3.4), as PC code:
 * frame_house.cpp here, and the end of frame's wait for the RSX in the engine (engine/libs/game/inf2_sys5.c).
 * Groups of main_thread.cpp's kGroups (S5 has 60-69):
 *   60 PS3_PC_FRAMEWAIT   end_frame's wait for the RSX reference 0x13ACE8 (the engine's hook: its row here is the switch's name)
 *   61 PS3_PC_PARAMTREE   the emitters' parameter tree walk 0x38E684 (with 0x38E478 and 0x38BD30 inline)
 *   62 PS3_PC_TIMERS      the timer lists: a timer's start 0x79D34 (its sorted insert inline) and the lists' walk 0x7A1AC
 *   63 PS3_PC_S5LEAVES    small ones the script natives and the entities' release call: the type sizes 0x4CE310, the script
 *                         queue's flush 0x324388, an entity's release 0x35BE50 (with 0x325298 and 0x30C94C inline)
 *   64 PS3_PC_PARAMKEEP   (native/left1) inside 61: the walk's read words and stores kept; a call whose words are all
 *                         unchanged makes the kept stores without visiting a node
 *   65 PS3_PC_TIMERTAIL   (native/left1) inside 62: the sorted insert searches from the list's tail (the same place) */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kFrameWaitGroup = 60, kParamTreeGroup = 61, kTimersGroup = 62, kS5LeavesGroup = 63, kParamKeepGroup = 64, kTimerTailGroup = 65 };

/* group 61 */
bool param_tree_apply(ppu_context*);                    /* 0038E684 (tree, node or 0, &float vector, &int vector); false: the game's */
void param_tree_apply_check(ppu_context*, ppu_hook_body);
/* group 62 */
bool timer_start(ppu_context*);                         /* 00079D34 (timer, time, list 0 / 1 / other); false: the game's */
void timer_start_check(ppu_context*, ppu_hook_body);
void timer_lists_run(ppu_context*);                     /* 0007A1AC (the owner of the three lists) */
/* group 63 */
bool type_size(ppu_context*);                           /* 004CE310 (type 0..25) -> its size in bytes; false: an unknown case (the game's) */
void script_queue_flush(ppu_context*);                  /* 00324388 (entity): its script list flushed when it owns it */
void entity_release(ppu_context*);                      /* 0035BE50 (entity): 0x325298 then 0x30C94C on +0x378 */

void frame_house_check_report();
void frame_house_report();                              /* (PS3_PC_MAIN2_NANCHECK's ~10 s report) the counts */

}   /* namespace game */
