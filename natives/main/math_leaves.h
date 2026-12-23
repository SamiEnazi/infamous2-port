/* Small math functions of the game's main thread (leaves: they call nothing of the game), as PC code.
 * math_leaves.cpp; main_thread.cpp lists them with their addresses. A bool function may leave a call to the
 * game's own version (false: it has touched nothing). */
#pragma once
#include "game_memory.h"

namespace game {

bool fmod_float(ppu_context*);                    /* 00622830 */
void atan2_float(ppu_context*);                   /* 006222A0 */
float atan2_scalar(float y, float x);             /* it without registers */
void floor_float(ppu_context*);                   /* 006227B0 */
void float_drop_fraction(ppu_context*);           /* 0062400C */
void float_to_half(ppu_context*);                 /* 004F2D34 */
void sin_cos_clamped(ppu_context*);               /* 004F3B5C */
void sin_cos_scalar(float angle, float* sine, float* cosine);   /* its sine and cosine without registers or stores */
void quadratic_roots(ppu_context*);               /* 004F3C68 */
bool travel_with_accel(ppu_context*);             /* 004F3D08 */
bool travel_step(__m128 profile, float from, float to, float limit, float* place);   /* its new place without registers (kept when the profile has no rise); false = left to the game */
bool move_toward_point(ppu_context*);             /* 004EFEAC */
void triangle_plane(ppu_context*);                /* 004E50DC */
void plane_through_points(ppu_context*);          /* 004E52A0 */
bool quat_from_matrix_rows(ppu_context*);         /* 00547D00 */
void quat_from_euler(ppu_context*);               /* 00548068 */
void closest_point_on_line_xy(ppu_context*);      /* 004F15C0 */
void closest_point_on_segment_xy(ppu_context*);   /* 004F004C */
void circle_tangent_point_xy(ppu_context*);       /* 004F02C0 */
void divide_by_axis_lengths(ppu_context*);        /* 002952B8 */
bool hex_corners(ppu_context*);                   /* 004E0A60 */
void hex_bounds(ppu_context*);                    /* 004E0F64 */
void hex_cell_of_point(ppu_context*);             /* 004E13E8 */
void compare_by_camera_distance(ppu_context*);    /* 00678898 */
/* fmodf, exact (the game's 0x622830 for finite x and a non-zero y; an infinite y or x = +-0: x). The callers keep
 * NaN, an infinite x and a zero y for themselves (the game raises its math error there). The module has no fmodf. */
float exact_fmodf(float x, float y);

}   /* namespace game */
