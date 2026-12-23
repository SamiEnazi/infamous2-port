/* S4a, characters + AI + cover, as PC code (native/s4a; work/maps/main-thread-systems-plan.md §6: S4a's list, §6.4 targets).
 *
 * Group 80 PS3_PC_GROUNDQUERY (ground_query.cpp): where a character stands. 0x28859C (map: sphere_cast_collision) finds,
 *   for a point, the layer of a nav object (+0 its layers, 56 bytes each; +4 their count) whose surface lies under / at the
 *   point: per layer the leaf of its 2D line tree (0x4D8F60), then EVERY mesh of the layer (+0x28 the handles' array, +0x2C
 *   their count; handle -> record 0x4E84D4 -> +4 the mesh) whose box (+0x130 min, +0x140 max, in hex axes:
 *   0.866x + 0.5y, 0.866x - 0.5y, y, z) holds the point, its triangle list (0x287B5C) and height there (0x2881C4); the
 *   nearest surface (point.z - surface.z > -1 the smallest, else the largest) wins (0x285E10). Callers: 0x288B40 (its
 *   dispatch: one layer = only the tree), 0x288EA8 (-> the layer, from each character's frame 0x1DBFA0 and the nav paths),
 *   0x288BD4 (-> the leaf). The PS3 looks at every mesh of every layer for every query: characters x meshes a frame
 *   (~27 handle lookups and box tests a query on the crowd route, ~1 of them holds the point).
 *   Here: per layer a grid of its meshes' boxes on two of the hex axes (lane 0 and lane 2), made once a game tick (the
 *   tick counter 0xA2C504) on the main thread and checked against the layer's handles every query; a query looks at the
 *   meshes of its one cell (+ those with an unbounded box), in the layer's order, with the game's exact test, so the same
 *   meshes are asked in the same order: characters x nearby. The trees' leaf, the handle lookup and the tracker are PC
 *   code; the triangle list and height (0x287B5C, 0x2881C4) are the game's, called for the meshes that hold the point.
 *   A layer that has meshes and no hit (the PS3's nearest-point fallback, 0x28826C over all meshes: 0 calls a frame on the
 *   three routes) is left to the game's whole 0x28859C.
 * Group 81 PS3_PC_CHARRATE (character_brain.cpp, a logic change): a character's behaviour 0x314E04 (via the thunk 0x6A8EB0)
 *   and the AI character's update 0x20E268 down to its brain, run when the world clock says so, with its own time step
 *   (char_clock.h: who is due, and what makes one run early).
 * Group 85 PS3_PC_CHARMOVE (locomotion.cpp, a logic change): the controllers 0x1DDFA4 / 0x1DFE78 on the same clock, the
 *   walkers' jobs sorted by time step (char_steps.h).
 * Group 86 PS3_PC_WALKCONTROL (walk_control.cpp, walk_clips.cpp): what 0x1DFE78 does for each character, 0x1DF860 down to its clips'
 *   weights. It has no hook of its own: row 85's finish calls it, so it needs CHARMOVE on.
 * Group 87 PS3_PC_WALKPREPARE (walk_prepare.cpp, walk_jobs.cpp): 0x1DBFA0, 0x1D9F90, 0x1DABF0, 0x1DE860, 0x1DB1CC, 0x277F3C, 0x1DD4D0
 *   and 0x352758, for rows 85 and 86 (no hook of its own: it needs CHARMOVE on).
 * Group 82 PS3_PC_MOVECHOICE (move_choice.cpp): the behaviour's choice of its next move 0x389E28.
 * Group 83 PS3_PC_BLENDWEIGHTS (blend_weights.cpp): a blended animation's weights and clips 0x1FD5C.
 * Group 84 PS3_PC_PATHMEMO (path_memo.cpp): the walking path 0x266E5C, built again only when its points or speeds change.
 *
 * Check (PS3_PC_S4A_CHECK=1, or the whole table's PS3_PC_MAIN1_CHECK=1): 0x28859C's game version runs, its four outputs
 * (layer, leaf, mesh, triangle list) are kept, the PC version runs on the same input and every word is compared
 * ([s4a-check] lines). The wrappers then call the game's 0x28859C so that every query is checked. CHARRATE and
 * CHARMOVE have no check (not the same logic): their counts ([s4a] lines) say what was left out. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kS4aGroundGroup = 80, kS4aRateGroup = 81, kS4aMovesGroup = 82, kS4aBlendGroup = 83, kS4aPathGroup = 84, kS4aMoveGroup = 85, kS4aWalkGroup = 86, kS4aPrepareGroup = 87 };       /* main_thread.cpp's kGroups (S4a has 80-89) */

/* ground_query.cpp */
bool ground_sphere_cast(ppu_context*);                  /* 0028859C: false = the game's version runs */
void ground_query_dispatch(ppu_context*);               /* 00288B40 */
void ground_query_layer(ppu_context*);                  /* 00288EA8 -> r3 the layer */
void ground_query_leaf(ppu_context*);                   /* 00288BD4 -> r3 the leaf */
void ground_sphere_cast_check(ppu_context*, ppu_hook_body);
void s4a_ground_check_mode(bool on);                    /* check mode: the wrappers call the game's 0x28859C (its check) */

/* character_brain.cpp */
bool character_behaviour(ppu_context*);                 /* 00314E04 */
/* locomotion.cpp */
bool controllers_kick(ppu_context*);                    /* 001DDFA4 */
bool controllers_finish(ppu_context*);                  /* 001DFE78 */

/* move_choice.cpp */
bool character_choose_move(ppu_context*);               /* 00389E28 */
void character_choose_move_check(ppu_context*, ppu_hook_body);
/* blend_weights.cpp */
bool blend_weights(ppu_context*);                       /* 0001FD5C */
void blend_weights_check(ppu_context*, ppu_hook_body);
/* path_memo.cpp */
bool path_build(ppu_context*);                          /* 00266E5C */
void path_build_check(ppu_context*, ppu_hook_body);

void s4a_moves_report();
void s4a_blend_report();
void s4a_path_report();
void s4a_locomotion_report();
void s4a_walk_report();
void s4a_prepare_report();
void s4a_ground_report();
void s4a_report();                                      /* the counts ([s4a] lines; PS3_PC_MAIN2_NANCHECK's report, the check's) */

}   /* namespace game */
