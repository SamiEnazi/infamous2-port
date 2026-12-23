/* Curves, paths and effects of the game's main thread as PC code (effects_splines.cpp; main_thread.cpp lists
 * them with their addresses). A bool function may leave a call to the game's own version (false: it has touched
 * nothing). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

void spline_closest_point(ppu_context*);          /* 004DC700 (map: spline_eval_closest_point) */
void path_move_along(ppu_context*);               /* 002559BC (map: spline_eval_arc_length) */
void area_update_bounds(ppu_context*);            /* 00289990 (map: spline_update_bounds_and_tangents) */
bool clip_polygon(ppu_context*);                  /* 00076448 (map: clip_polygon_against_plane) */
/* PS3_PC_MAIN1_CHECK for 00076448 (RUNS: it allocates): the PC version's plan worked out, the game's version run, its
 * result compared with the plan; the report is one stderr line */
void clip_polygon_check(ppu_context*, ppu_hook_body);
void clip_polygon_check_report();

}   /* namespace game */
