/*
 * (pc_draws, 2026-12-22) PS3_PC_DRAWS: the draws that stay on the draw thread, as handles. Map: work/maps/pc-game-
 * blueprint.md track R3. This header is the part with no engine in it (pure C, tested by tests/test_pc_draws.c); the
 * executor that uses it is pc_draws_exec.inc (rsx_draw_engine.c), the backend's side vk_draws.inc.
 *
 * What was: every draw was recorded where it stood in the stream, one command each, in the order the PS3 jobs made
 * them -- 44-48% of a pass's draws repeat an earlier draw's mesh AND state (gpu-vertex-decode.md section 8).
 * What is: a native draw is COLLECTED (material handle, mesh handle, its constant rows, its dynamic state) and the
 * pass's collected draws are recorded together: where depth makes the order free they are sorted by pipeline,
 * material, state and mesh, and draws of one mesh and material become one instanced draw. Where the order is part of
 * the picture (blending, order-dependent stencil, a polygon offset in a colour pass) every draw keeps its place.
 *
 * (a) ORDER: pcd_free_class says whether a draw's place is free among draws of the same class, pcd_seg_next numbers the
 *     segments, pcd_key packs the sort key, pcd_sort orders the draws (stable).
 */
#pragma once
#include "ps3emu/ps3types.h"
#include "rsx_draw_engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ---- (a) order ----------------------------------------------------------------------------------------------- */

#define PCD_MAX 4096u            /* draws one batch holds: every index of the key fits its field (12 bits) */

/* 0: the draw keeps its place. Else a class: draws of ONE class that follow each other may be drawn in any order (the
 * nearest surface wins the depth test in every order, and with it the colour and the stencil value):
 *  - depth test and write on, a one-way depth function, and either no colour written at all (a shadow or depth pass:
 *    the map is the minimum, whatever the order) or no blending and no polygon offset (`bias`: a decal laid on a
 *    surface drawn before it);
 *  - stencil off, or only read (no operation changes it), or always replaced where the depth test passes (then the
 *    value is the nearest surface's, like its colour).
 * Everything that must match for that to hold is in the class: the function, the write masks, the stencil setup.
 * Depth bounds: never free (the test reads what earlier draws wrote). */
u32 pcd_free_class(const rsx_be_render_state* rs, int bias);

/* The segments of a batch: a new one starts at every draw that keeps its place, after it, and where the class changes */
typedef struct pcd_seg { u32 cls, seg, any; } pcd_seg;
static inline void pcd_seg_reset(pcd_seg* s) { s->cls = 0; s->seg = 0; s->any = 0; }
static inline u32 pcd_seg_next(pcd_seg* s, u32 cls)
{
    if (s->any && (!cls || cls != s->cls)) s->seg++;
    s->cls = cls; s->any = 1;
    return s->seg;
}

/* segment, then pipeline, material, dynamic state, mesh, each by its first place in the batch: the order stays as near
 * to the game's as grouping allows (its near-to-far order is what keeps overdraw down) */
static inline u64 pcd_key(u32 seg, u32 pipe, u32 mat, u32 dyn, u32 mesh)
{
    return (u64)(seg & 0x1FFFu) << 48 | (u64)(pipe & 0xFFFu) << 36 | (u64)(mat & 0xFFFu) << 24 |
           (u64)(dyn & 0xFFFu) << 12 | (mesh & 0xFFFu);
}

typedef struct pcd_ref { u64 key; u32 idx, pad; } pcd_ref;
/* a[0..n) by key, equal keys in their old order; tmp: room for n. */
void pcd_sort(pcd_ref* a, pcd_ref* tmp, u32 n);

void pcd_raw_expand(const rsx_be_raw_attr* attrs, u32 nattr, const u8* data, u32 vcount, u32 stride, u8* out);

/* ---- (b) the batch, as the rest of the engine sees it (pc_draws_exec.inc) -------------------------------------- */

enum { PCD_WHY_PASS, PCD_WHY_DRAW, PCD_WHY_CLEAR, PCD_WHY_ACT, PCD_WHY_BE, PCD_WHY_IDLE, PCD_WHY_FULL, PCD_WHY_SKIN, PCD_WHY_MAT,
       PCD_WHY_LIST, PCD_WHY_PRESENT, PCD_WHY_N };
extern u32 g_pcd_higen;    /* moves when a constant row a program's literals may be in is written (rsx_pcr_lists.c) */
extern int g_pcd_n;        /* draws collected and not recorded yet (the draw thread's) */
extern int g_pcd_hold;     /* the split's draw thread runs: a batch may outlive a list, rsx_split.c records it in time */
void rsx_pcd_flush(int why);
static inline void rsx_pcd_sync(int why) { if (__builtin_expect(g_pcd_n != 0, 0)) rsx_pcd_flush(why); }

#ifdef __cplusplus
}
#endif
