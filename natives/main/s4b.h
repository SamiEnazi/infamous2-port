/* S4b, the player + camera + input system of the main thread (native/s4b, work/maps/main-thread-systems-plan.md §6),
 * as PC code: s4b.cpp here. Groups of main_thread.cpp's kGroups (S4b has 90-99; BOXFILTER keeps its old row 16):
 *   16 PS3_PC_BOXFILTER  0x29A1E0 cull_octree_nodes (small_leaves.cpp: the walk's stack on the PC, no allocator calls)
 *   90 PS3_PC_S4BSPLINE  the splines' parameter and segment: 0x4DD0F4 clamp, 0x4DD188 find segment, 0x4DE02C value; 0x4ECA60 a
 *                        polar vector
 *   91 PS3_PC_S4BANIM    0x220B8 set_anim_time_all: the clips' time stamps in the owner's list
 *   93 PS3_PC_S4BTICK    0x360F90 / 0x367554: the per-entity script timer and emitter ticks, ended at once when idle
 *   92 PS3_PC_S4BRAY     0x67A1A4 bvh_ray_intersect_recursive: the aim rays' BSP walk
 * (more rows follow in s4b.cpp's header comment as they are added) */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kS4bSplineGroup = 90, kS4bAnimGroup = 91, kS4bRayGroup = 92, kS4bTickGroup = 93 };

/* group 90 */
bool spline_clamp_param(ppu_context*);       /* 004DD0F4 (spline, f1 t) -> f1; false: a parameter to wrap (the game's) */
bool spline_find_segment(ppu_context*);      /* 004DD188 (spline, f1 t, r5 -> offset, r6 -> length) -> the segment (r3); false: the game's */
bool spline_value(ppu_context*);             /* 004DE02C (spline, f1 t) -> f1; false: a curve kind the game's */
void polar_vector(ppu_context*);             /* 004ECA60 (f1 angle, f2 a, f3 b) -> v2 = {a cos, a sin, b, b} */
/* group 92 */
void bvh_ray_intersect(ppu_context*);        /* 0067A1A4 (tree, query, node) -> 0 / 1 / 2, the crossing nodes in the query's hit list */
/* group 93 */
bool script_timers_idle(ppu_context*);       /* 00360F90 (entity): true = nothing to do, done; false: the game's */
bool emitter_slots_idle(ppu_context*);       /* 00367554 (emitter): true = nothing to do, done; false: the game's */
/* group 91 */
void set_anim_time_all(ppu_context*);        /* 000220B8 (owner, f1 time, f2 rate) */

void s4b_check_clamp(ppu_context* c, ppu_hook_body b);
void s4b_check_find(ppu_context* c, ppu_hook_body b);
void s4b_check_value(ppu_context* c, ppu_hook_body b);
void s4b_check_polar(ppu_context* c, ppu_hook_body b);
void s4b_check_anim(ppu_context* c, ppu_hook_body b);
void s4b_check_ray(ppu_context* c, ppu_hook_body b);
void s4b_check_timers(ppu_context* c, ppu_hook_body b);
void s4b_check_emitters(ppu_context* c, ppu_hook_body b);
void s4b_check_report();
void s4b_report();                           /* (PS3_PC_MAIN2_NANCHECK's ~10 s report) the counts */

}   /* namespace game */
