/* The lights' tree: the walk that finds the lights touching a sphere, and the small box functions it uses.
 * light_tree.cpp; main_thread.cpp lists them with their addresses. */
#pragma once
#include "game_memory.h"

namespace game {

void light_tree_query(ppu_context*);              /* 006A4078 (the function map's "anim_curve_eval_stack") */
void box_through_matrix(ppu_context*);            /* 004F0F60 ("vec3_lerp_or_combine") */
void box_from_bytes(ppu_context*);                /* 004F5A7C ("vec3_add_sub") */
void sphere_touches_box(ppu_context*);            /* 004ECBF8 ("aabb_contains_point") */

/* PS3_PC_MAIN1_CHECK for 006A4078: the PC walk first, writing nothing of the game's list (it keeps what it would
 * append), then the game's own walk from the same start; compares the entries the game appended, in order, and
 * the walk's state words (+0 position, +4 end, +0x10 stack count). The game's results are the ones kept. */
struct LightTreeCheck {
    uint64_t calls, appended, wrong, skipped, shown;
};
extern LightTreeCheck g_lightTreeCheck;
void light_tree_check(ppu_context*, ppu_hook_body);
void light_tree_check_report();                   /* one stderr line: [main1-check] light_tree ... */

}   /* namespace game */
