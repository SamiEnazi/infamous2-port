/* U1, the main thread's updaters no other system owns, as PC code (native/u1, 2026-12-22; work/scaling/ps3systems_u1.json).
 * Groups of main_thread.cpp's kGroups (U1 has 110-119).
 *
 * Group 110 PS3_PC_U1PROBES  each character's ground / contact record (52 / 10 / 37 calls a frame on crowd / flight / fight):
 *                            0x14AB48 with 0x14A9D8, 0x14A6A0, 0x14A918, 0x1481FC and 0x35C614 as one PC function; the lists of
 *                            weak references are written directly.
 * Group 111 PS3_PC_U1BODIES  a moving node's body: its frame tick 0x4A63A0 (159 / 40 / 190 calls), the "at rest" test 0x4A64AC,
 *                            a character's step 0x368804 with its handlers' walk, and the functions that aim a body at a place
 *                            or an orientation. A node that hangs on no joint needs no inverse matrix: none is made.
 * Group 112 PS3_PC_U1MATH    ray against sphere, a spline's point and tangent, the pull of a force on a rigid body, matrix <->
 *                            axis and angle, a vector between two spaces, a node moved to a place in the world.
 * Group 113 PS3_PC_U1JOBARGS the job arguments of 0x3686C (with 0x36580), 0x33FF0, 0x35648: appended in one go.
 * Group 114 PS3_PC_U1SCRIPT  a script object's state 0x1081B8 (0x109010), its stream window 0x101C60 / 0x101D48 / 0x100D7C and
 *                            the timers' action thunk 0x3748C. What a script does is the VM's (PS3_PC_SCRIPTVM).
 *
 * Check (PS3_PC_U1_CHECK=1 or the whole table's PS3_PC_MAIN1_CHECK=1): lines "[u1-check]". */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kU1ProbesGroup = 110, kU1BodiesGroup = 111, kU1MathGroup = 112, kU1JobArgsGroup = 113, kU1ScriptGroup = 114 };

/* the table's functions: false = this call is the game's own (nothing was touched) */
#define U1_FUNCTIONS(X) \
    X(contact_record_set) X(contact_update) X(contact_records) X(hits_merge) X(attached_item) \
    X(body_at_rest) X(body_take_velocity) X(body_take_spin) X(body_aim_place) X(body_set_world) X(body_set_rotation) \
    X(body_set_matrix) X(body_aim_rotation) X(body_aim_matrix) \
    X(ray_sphere) X(arc_segment) X(arc_point) X(force_response) X(force_at_point) X(matrix_axis_angle) X(matrix_from_euler) \
    X(matrix_delta) X(vector_between) \
    X(pose_job_args) X(array_job_args) X(id_job_args) \
    X(script_state) X(stream_window) X(stream_reserve) X(stream_deltas)
#define X(f) bool f(ppu_context*); void f##_check(ppu_context*, ppu_hook_body);
U1_FUNCTIONS(X)
#undef X
/* these run other game functions and cannot run twice: the check looks at what they call and leave */
bool contact_probe(ppu_context*);                    /* 0014AB48 */
bool body_tick(ppu_context*);                        /* 004A63A0 */
bool character_step(ppu_context*);                   /* 00368804 */
bool pose_submit(ppu_context*);                      /* 001DA560 */
bool node_move_to(ppu_context*);                     /* 004ABDFC */
bool script_state_from_bool(ppu_context*);           /* 00109010 */
bool timer_action(ppu_context*);                     /* 0003748C */

bool groupOn(int group);                               /* main_thread.cpp: the group's switch */
bool u1_checked();                                   /* the check of these groups is on */
void u1_install(bool check, bool count);             /* before the game is loaded: no guest memory */
void u1_check_report();
void u1_report();

}   /* namespace game */
