/* rsx_draw_arcs.inc -- a draw whose vertices are an arc record (pc/arcs, PS3_PC_ARCS; pc_arcs.h).
 *
 * The game side sends  register PC_ARC_REG = id, a draw of 3 vertices, register = 0  where the PS3 drew the arcs' vertices.
 * Everything else of the draw -- programs, textures, targets, blending -- is what the game bound and takes the engine's
 * whole way; only the vertices come from the record: the backend's draw_arcs makes them on the GPU, or they are made here
 * (pc_arcs_eval) for a backend that has none.
 *
 * Included by rsx_draw_engine.c in front of sink_end_body. */
#include "pc_arcs.h"
static struct { u32 id; s8 slot[4]; u64 n, gone; } s_arcd;

static inline u32 eng_arc_id(void) { return rsx_dsp_reg(&g.rsx, PC_ARC_REG); }

/* in place of dc_fetch: the accumulator as an indexed draw of vertices that need no look at guest memory. 0 = nothing to draw */
static int eng_arc_fetch(const rsx_vertex_layout_plan* layout)
{
    static const u8 attr[4] = { 0, 3, 8, 9 };                       /* position + half width, colour, direction + texture (a trail: age), corner */
    static const u8 attr2[4] = { 0, 10, 9, 8 };                     /* a streak: position, side + turn, other side + strength, corner */
    u32 nw, nb;
    const u32 id = s_arcd.id;
    dc_reset();
    s_ic_cur = NULL; s_ic_hit = 0; s_ic_ranged = 0; s_dl_pv = NULL; s_dl_psig = 0; s_icp_n = 0;   /* the last draw's, as dc_fetch drops them */
    dc.refs_lazy = 0; dc.consecutive = 0; dc.plan_stale = 0;
    dc.layout = *layout;
    const int kind = layout->stride && !(layout->stride & 15u) ? pc_arcs_counts(id, &nw, &nb) : 0;
    if (!kind || kind == PC_REC_FADE) { s_arcd.gone++; return 0; }
    const u32 nv = pc_rec_verts(kind, nw, nb), ni = pc_rec_index_count(kind, nw, nb);
    if (!nv) return 0;
    for (u32 k = 0; k < 4u; k++) s_arcd.slot[k] = layout->slot_by_attr[kind == PC_REC_STREAKS ? attr2[k] : attr[k]];
    if (!g.be->draw_arcs) {
        static float rec[PC_REC_ROWS][4];
        static u32* idx; static u32 room;                           /* it grows to the largest record met */
        if (ni > room) { free(idx); room = ni > PC_ARC_MAX * PC_ARC_WIDX ? ni : PC_ARC_MAX * PC_ARC_WIDX; idx = (u32*)malloc((size_t)room * 4u); if (!idx) room = 0; }
        const u32 rows = pc_arcs_take(id, rec, PC_REC_ROWS);
        if (!idx || !rows || !dc_reserve_verts((u64)nv * layout->stride) ||
            pc_arcs_eval((const float (*)[4])rec, rows, (const int8_t*)s_arcd.slot, layout->stride / 16u, (float*)(void*)dc.verts, nv) != nv) {
            s_arcd.gone++; return 0;
        }
        pc_rec_indices(kind, nw, nb, idx);
        dc.pre_map = idx;
    } else dc.vbuf_hit = 1;                                         /* dc.verts holds nothing: nobody may look */
    dc.n_packets = 1;
    dc.n_refs = dc.n_source_refs = ni;
    dc.n_verts = nv;
    dc.refs_remapped = 1;
    dc.fetch_ok = 1;
    s_arcd.n++;
    return 1;
}
