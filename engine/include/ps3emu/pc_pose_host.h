/* pc_pose_host.h -- what the engine gives the game module for the characters' poses (natives/main/pose_commands.cpp; the
 * system: engine/libs/game/pose/pose_system.c, switch PS3_PC_POSE_HOST).
 *
 * One import (ps3_module.h, ABI 13). A frame's pose of a character, 0x32C04, with it:
 *   the walk over the layers and the attachments' methods, as before: they fill the lists `block` and `list`;
 *   take()   notes those lists (the next character's walk writes over them). 0 = the job has to do this one: 0xF3668, 0x33B88,
 *            0xF3B18 and 0xF3DE8 as before;
 *   the palette records change places, the new root goes in, as before;
 *   kick()   the pose is somebody's to make from now on; its token goes where the job's went (owner+0x610). ~0u = not made
 *            here (PS3_PC_POSE_HOST=2, the check): the job's four calls after all.
 * The token: {PC_POSE_SLOT, 24 bits of the request's number}. No job manager has that slot, so 0x38ABF8's callers come out at
 * the place in front of the managers' array, where the engine's hook on 0x38ABF8 knows its own. Between two of them the later
 * number is the later request, as with the jobs. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_POSE_SLOT 0xFEu                       /* the token's first byte (-2: 384 * -2 in front of [0x0099F698]) */

typedef struct pc_pose_host {
    uint32_t size;                               /* sizeof(pc_pose_host) */
    volatile uint32_t mode;                      /* 0 off (also before the engine's hooks are in), 1 on, 2 the check */
    /* jobs: [0x0099F694]; rig: [[owner+0x614]+0x14] */
    int (*take)(uint32_t jobs, uint32_t block, uint32_t list, uint32_t rig);
    /* record: the palette record of this pose, its root matrix in it; was: the other one; bones: where joint 0's matrix goes;
     * palette, channels: as 0xF3DE8 gets them. Only after a take() that said 1 */
    uint32_t (*kick)(uint32_t owner, uint32_t model, uint32_t record, uint32_t was, uint32_t bones, uint32_t palette, uint32_t channels);
} pc_pose_host;

const pc_pose_host* pc_pose_host_table(void);

/* engine only: is this token's pose still being made? (token: the word at owner+0x610, its first byte PC_POSE_SLOT) */
int pc_pose_host_out(uint32_t token);

#ifdef __cplusplus
}
#endif
