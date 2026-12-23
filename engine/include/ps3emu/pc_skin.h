/* pc_skin.h -- the characters' poses in the renderer's own memory (track W2b; work/maps/pc-game-blueprint.md, P1).
 *
 * The PS3 design: every piece of a character (head, body, hair, ...) in every pass gathered its own copy of the bone
 * matrices it uses. The PC design: a character's whole set of bone matrices (its POSE, 48 bytes a bone) is put once into
 * the skinning buffer the GPU reads, when the game made a new one, and every draw of the character in every pass names it.
 * Two poses are kept, the last and the one before, and the vertex shader blends them by one number, so a character posed
 * 30, 15 or 7.5 times a second (inf2_worldclock.h) moves at the screen's rate for 4 bytes a frame.
 *
 *   main thread    engine/libs/game/pc_skin.c   at the scene walk's start, every character: a new pose? the blend's number
 *   job workers    pc_skin_find                 the frame's poses of the character a mesh segment belongs to; the first
 *                                               worker that needs a new pose copies it to the GPU's memory
 *   draw thread    PCR_OP_POSE (ps3_pcr.h)      -> rsx_draw_backend.set_skin_pose (vk_skin_pose.inc)
 *
 * PS3_PC_SKINPOSE=1 (default; 0 = a palette per draw, as before). Needs PS3_PC_GPUSKIN=4 and PS3_VK_SKIN_INST, the
 * defaults. PS3_PC_SKINPOSE_MB=<n>: the poses' share of the 64 MB ring (default 24). */
#pragma once
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The poses of one character in one drawn frame. cur / prev are its two poses' places in the skinning buffer, in 16-byte
 * rows (3 a bone); prev == cur: one pose, nothing to blend. w: 0 = prev .. 1 = cur, always finite.
 * move: added to every drawn place (cm; pc_blend.h's step that eases out, for the character and what it holds alike).
 * lcur / lprev / lw / lmove: the same of the frame drawn before this one (the motion vectors); lcur 0 = it was not drawn
 * then, or what is shown now does not continue it. c / p: the two poses in ordinary memory (host-order floats), for the few pieces
 * that are not drawn from the buffer. */
typedef struct pc_skin_ref {
    uint32_t cur, prev;
    float    w, move[3];
    uint32_t lcur, lprev;
    float    lw, lmove[3];
    uint32_t bones;
    const float *c, *p;
} pc_skin_ref;

int  pc_skin_on(void);                  /* the switch */
/* Any worker: the poses behind an Edge descriptor (desc_ea: its address, 0 = of the frame now being drawn; pal_ea: its
 * word 2, the palette). bytes: how much of the palette the piece reads; 0 = the piece also has a matrix of its own (word 3), so word 2
 * may be an old one: only a look, neither counted nor followed up. Returns 0 = not kept here (draw the piece from the
 * game's palette). */
int  pc_skin_find(uint32_t desc_ea, uint32_t pal_ea, uint32_t bytes, pc_skin_ref* out);
const float* pc_skin_ram(uint32_t row);  /* a pose in ordinary memory, by its place (pc_skin_ref.cur ...); NULL = none */
uint32_t pc_skin_row_ea(uint32_t row);   /* (guns) the palette that pose was copied from; 0 = none */
/* Are characters blended at all (the GPU skins them from here, and pc_blend.c is on: it has the number)? 0: whoever lowers their update rate should not. Known a
 * few frames after the first character was drawn. */
int  pc_skin_blending(void);
void pc_skin_walk(void);                /* main thread, at the scene walk's start (pc_blend.c's hook), after pcb_walk_begin */

/* the renderer's side (vk_skin_pose.inc) */
uint32_t pc_skin_pool_bytes(void);      /* how much of the skinning buffer it wants (0 = off) */
void pc_skin_pool(void* mapped, uint32_t first_row, uint32_t bytes);   /* here it is; NULL = gone */
void pc_skin_frame_done(void);          /* the GPU finished one more frame */

void pc_skin_install(void);             /* the hooks (engine/libs/game/pc_skin.c) */

/* 0 = the last pose is drawn as the game has it */
static inline int pc_skin_moves(const pc_skin_ref* r) { return r->cur != r->prev || r->move[0] != 0.0f || r->move[1] != 0.0f || r->move[2] != 0.0f; }
/* n matrices of the poses blended, for a piece that needs them of its own: off = each one's byte offset in the pose,
 * org = what its translations are relative to, out = n x 12 floats. 0 = an offset outside the pose. */
static inline int pc_skin_palette(const pc_skin_ref* r, const uint32_t* off, uint32_t n, const float org[3], float* out)
{
    for (uint32_t i = 0; i < n; i++, out += 12) {
        if ((off[i] & 3u) || off[i] + 48u > r->bones * 48u) return 0;
        const float* c = r->c + off[i] / 4u;
        const float* p = r->p + off[i] / 4u;
        for (uint32_t k = 0; k < 12u; k++) {
            const float o = (k & 3u) == 3u ? org[k >> 2] - r->move[k >> 2] : 0.0f, a = c[k] - o;
            out[k] = r->cur == r->prev ? a : (p[k] - o) + (a - (p[k] - o)) * r->w;
        }
    }
    return 1;
}

#ifdef __cplusplus
}
#endif
