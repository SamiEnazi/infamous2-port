/* The game's functions written as PC code (main_thread.cpp lists them with their addresses). */
#pragma once
#include "game_memory.h"

namespace game {

static const Addr kTransformSerial = 0x00AA16B8;                /* the game's count of world matrices written */

/* scene_nodes.cpp */
void node_get_local_matrix(ppu_context*);
void node_get_world_matrix(ppu_context*);
void node_update_world_matrix(ppu_context*);
void node_get_position(ppu_context*);
void node_change_space(ppu_context*);
void body_get_motion(ppu_context*);
void node_get_motion(ppu_context*);
void node_spin_of_motion(ppu_context*);
void node_get_spin(ppu_context*);
void node_get_velocity(ppu_context*);
void node_get_parent_rotation(ppu_context*);
void body_move(ppu_context*);
void body_turn(ppu_context*);
void body_step_free(ppu_context*);
void entity_step_body(ppu_context*);
void matrix_orthonormalize(ppu_context*);
void matrix_is_rotation(ppu_context*);
void matrix_decompose(ppu_context*);
void quat_from_rotation_vector(ppu_context*);
void matrix_from_rotation_vector(ppu_context*);
void matrix_from_axis_angle(ppu_context*);

/* models.cpp */
void model_get_motion(ppu_context*);
void model_move_palette(ppu_context*);
void mesh_part_matrix(ppu_context*);

/* render_passes.cpp. A bool function may leave a call to the game's own version (false: it has touched nothing) */
bool pass_build_jobs(ppu_context*);
Addr pass_take_queue(Addr view);
extern uint32_t g_passLeft[12];
extern bool g_onlyMakeRoom;
extern bool g_holdKicks;
extern uint32_t g_heldCount;

/* light_glow.cpp */
struct Glow { Addr lamp; Vec ball, screen, color; float size; };
struct GlowList { enum { kRoom = 64 }; int count; Glow glow[kRoom]; };
void lamps_draw_glow(ppu_context*);
extern GlowList* g_glowList;

/* phase_lists.cpp */
void world_run_first_phases(ppu_context*);
void world_run_last_phases(ppu_context*);
bool fades_update(ppu_context*);

/* read_ahead.cpp. The _ahead functions always return false: the game's function does the work */
bool entity_draw_children_ahead(ppu_context*);
bool character_moves_ahead(ppu_context*);
bool pose_commands_ahead(ppu_context*);
void clips_ahead(const ppu_context*, Addr character);
void script_find_object(ppu_context*);

/* broadphase.cpp (group PS3_PC_BROADPHASE) */
bool physics_build_broadphase(ppu_context*);
struct BoxCheck {
    enum { kRoom = 4096 };
    struct Rec { uint32_t w[8]; } rec[kRoom];
    uint32_t count, at;
    uint64_t calls, seen, wrong, missing, shown;
    double worst;
};
extern BoxCheck g_boxCheck;
void broadphase_check(ppu_context*, ppu_hook_body);
void broadphase_insert_seen(ppu_context*);

/* memory_blocks.cpp */
bool memory_copy(ppu_context*);

/* render_submit.cpp (native/main4, PS3_PC_SUBMIT): 0x2FE058 (with 0xCD5EC, 0x351708 inline) and 0x4661EC; their checks */
void deferred_flush(ppu_context*);
void deferred_flush_check(ppu_context*, ppu_hook_body);
void entity_draw_children(ppu_context*);
void entity_draw_children_check(ppu_context*, ppu_hook_body);
void render_submit_check_report();

}   /* namespace game */
