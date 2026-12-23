/* A second batch of small, hot main-thread functions of the game as PC code: math leaves, entity getters and small
 * per-entity updates, and three tree walks (small_leaves.cpp; main_thread.cpp lists them with their addresses).
 * A bool function may leave a call to the game's own version (false: it has touched nothing). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

/* math */
void log10_fast(ppu_context*);                    /* 005D6138 (map: fast_log2_approx) */
void matrix_inverse_from_columns(ppu_context*);   /* 00033014 (map: mat4_inverse_altivec) */
void curve_table_sample(ppu_context*);            /* 0057F8EC */
void remap_clamped(ppu_context*);                 /* 004F34C4 (map: curve_linear_eval) */
void matrix_longest_axis(ppu_context*);           /* 004E9AC0 (map: mat4_square_lengths) */
void closest_point_on_segment(ppu_context*);      /* 004EE174 (map: ray_sphere_intersect_clamped) */
void closest_point_on_line(ppu_context*);         /* 004EE674 (map: ray_sphere_intersect_unclamped) */
bool float_exp_scaled(ppu_context*);              /* 0062423C (map: exp_float_alt) */
void matrix_multiply(ppu_context*);               /* 006AB288 (map: mat4x4_transform_vec4_altivec) */
void analog_to_step(ppu_context*);                /* 00461BC0 (map: input_analog_deadzone_scale) */
void time_range_index(ppu_context*);              /* 0012D0F4 (map: find_time_range) */
void job_array_size_kb(ppu_context*);             /* 0054D598 */
void compare_first_word(ppu_context*);            /* 0001DF74 (qsort / bsearch comparison) */
void matrices_close(ppu_context*);                /* 004E9C38 (map: aabb_overlap_test) */

/* entities */
void entity_light_attenuation(ppu_context*);      /* 00465404 (really a HUD widget's alpha) */
void copy_light_transforms(ppu_context*);         /* 002EC588 */
void entity_visibility_update(ppu_context*);      /* 00139350 */
void get_float_by_state(ppu_context*);            /* 0001E1E8 */
void get_height(ppu_context*);                    /* 0001E25C */
void actor_get_world_matrix(ppu_context*);        /* 002C11AC */
void get_entity_transform(ppu_context*);          /* 0001F5C4 */
void anim_get_bone_matrix(ppu_context*);          /* 0036576C */
void effect_build_matrix(ppu_context*);           /* 002BF708 (the body of 002BF704) */
void check_light_affects_object(ppu_context*);    /* 0013810C */
void gcm_get_viewport(ppu_context*);              /* 0021FD14 (only reads: no GCM call) */
/* PS3_PC_MAIN1_CHECK for 00139350 (the light copies cannot be listed as regions): the PC version's writes predicted,
 * the game's version run, the two compared; the report is one stderr line */
void entity_light_copy_check(ppu_context*, ppu_hook_body);
void entity_light_copy_check_report();

/* trees */
bool box_in_plane_tree(ppu_context*);             /* 00482D74 (map: frustum_cull_node) */
void point_tree_leaf(ppu_context*);               /* 006ECE10 (map: bvh_ray_query) */
void point_tree_leaf_of(ppu_context*);            /* 004D8F60 (map: wrapper_6ece10_aligned) */
void boxes_in_tree(ppu_context*);                 /* 0029A1E0 (map: cull_octree_nodes) */
/* PS3_PC_MAIN1_CHECK for 0029A1E0 (RUNS: its output array is not at an argument register): without a filter both
 * versions on the same input, compared; with one only the game's runs; the report is one stderr line */
void boxes_in_tree_check(ppu_context*, ppu_hook_body);
void boxes_in_tree_check_report();

}   /* namespace game */
