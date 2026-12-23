/* rsx_city_mark.inc -- the static city's place in a pass (PS3_PC_CITY; included by rsx_draw_engine.c).
 *
 * The walk without the city (libs/game/pc_walk.c) writes an operation of its own into the command stream where a pass has
 * its surface, bound and cleared. Here, on the draw engine's thread and in stream order, the pass's city is drawn at once:
 * targets, viewport, scissor, stencil reference, polygon offset and depth clamp come from the registers as they stand,
 * the way a clear takes its targets. No draw has to follow: a shadow map with nothing but city in it needs none.
 * The draws behind it bind everything themselves (the remembered binds are dropped). */
#include "pc_city_cull.h"

/* the objects the city could draw at this frame's marks: a frame is a world frame (PS3RECOMP_ENG_WORLD_MARK) by what it
 * shows, not by who draws it */
static u32 s_city_objects;

/* the end of a frame: what the old path drew, and how much of it into shadow maps (passes with a square clip) */
static void eng_city_frame(void)
{
    u32 shadow = 0;
    for (u32 i = 0; i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (z->square) shadow += z->ndraw;
        z->ndraw = 0;
    }
    pc_city_drew(g.guest_draws, shadow);
    s_city_objects = 0;
}

void rsx_draw_engine_city_mark(const struct city_cull_view* mark)
{
    if (!g.ready || !g.be || !g.be->city_draw || !mark) return;
    struct city_cull_view v = *mark;
    rsx_pcd_sync(PCD_WHY_BE);                           /* (pc_draws) what was collected before the mark is drawn before it */
    s_dl_ev++;                                          /* (as a clear) the next draw goes the whole way */
    s_dl.valid = 0;
    rsx_pcr_native_pass_moved();

    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n = eng_current_target_set(targets);
    rsx_dsp_surface sf; rsx_dsp_viewport vp;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    const u32 tkq = n && g.surfaces[targets[0]].kq > 4u ? g.surfaces[targets[0]].kq : 4u;
    const u32 z = n ? eng_zdepth_get(sf.zeta_location, sf.zeta_offset, eng_fxres_px(sf.clip_w, tkq), eng_fxres_px(sf.clip_h, tkq)) : ENG_INVALID;
    if (z == ENG_INVALID) {                             /* no picture or no depth: the backend counts it as not drawn */
        v.flags |= CITY_VIEW_NOTARGET;
        g.be->city_draw(g.be->user, &v);
        return;
    }
    if (!g.zdepths[z].cleared) {                        /* as the whole tail: a zeta nobody cleared yet */
        g.be->clear_depth_stencil(g.be->user, g.zdepths[z].handle, RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL, 1.0f, 0);
        g.zdepths[z].cleared = 1; g.zdepths[z].had_write = 0;
    }
    eng_shc_slot_written(z, 3);                         /* [shcache] before the draw */

    /* the vertex programs' epilogue, with the frame's jitter for a scene pass (rsx_pcr_native.inc does the same) */
    const float W = sf.clip_w ? (float)sf.clip_w : (float)g.width, H = sf.clip_h ? (float)sf.clip_h : (float)g.height;
    v.xf[0] = v.xf[1] = v.xf[2] = 1.0f; v.xf[3] = v.xf[4] = v.xf[5] = v.xf[6] = v.xf[7] = 0.0f;
    if (vp.scale[0] != 0.0f || vp.translate[0] != 0.0f) {
        v.xf[0] = vp.scale[0] / (W * 0.5f); v.xf[1] = -(vp.scale[1] / (H * 0.5f)); v.xf[2] = vp.scale[2];
        v.xf[4] = (vp.translate[0] - W * 0.5f) / (W * 0.5f); v.xf[5] = -((vp.translate[1] - H * 0.5f) / (H * 0.5f));
        v.xf[6] = vp.translate[2];
    }
    if (eng_jitter_rule(targets[0], 1)) eng_jitter_add(v.xf);

    u32 handles[RSX_BE_MAX_COLOR_TARGETS], sc[4];
    for (u32 i = 0; i < n; i++) handles[i] = g.surfaces[targets[i]].handle;
    g.be->bind_targets(g.be->user, handles, n, g.zdepths[z].handle);
    const float fxk = tkq > 4u ? (float)tkq * 0.25f : 1.0f;
    g.be->set_viewport(g.be->user, 0.0f, 0.0f, W * fxk, H * fxk);
    np_scissor_of(rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL), targets[0], tkq, sc);
    g.be->set_scissor(g.be->user, sc[0], sc[1], sc[2], sc[3]);
    g.be->set_stencil_ref(g.be->user, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    rsx_be_render_state rs;
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);
    s_shres_bias_k = eng_shres_bias_k(tkq, targets[0]);
    eng_apply_depth_bias(sf.zeta_offset, &rs);
    eng_apply_depth_clip(sf.zeta_offset, &rs, vp.scale[1]);
    /* the polygon offset of the objects that ask for one, in the host's units (eng_apply_depth_bias read the switches) */
    const int mode = __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED);
    if (mode > 0) eng_poly_offset_host(&v.offset_factor, &v.offset_units, s_poly_units_k < 0.0f ? 1.0f : s_poly_units_k, mode);
    else v.offset_factor = v.offset_units = 0.0f;

    g.be->city_draw(g.be->user, &v);
    rsx_pcr_native_engine_drew();                       /* the backend holds this pass's binds, not the last native draw's */
    if (v.pass < CITY_PASS_COUNT) s_city_objects += pc_city_view_get()->draw_capacity[v.pass];

    g.zdepths[z].had_write = 1; g.zdepths[z].stamp = ++s_surf_clock; g.zdepths[z].kq = (u8)tkq;
    eng_shres_note_draw(tkq, targets[0]);
    g.zdepths[z].snapshot_valid = 0; g.zdepths[z].crop_z_valid = 0;     /* copies of this depth are older than it now */
    g.zdepths[z].snapshot_rgba_valid = 0; g.zdepths[z].crop_valid = 0;

    static u32 said;
    if (v.pass < CITY_PASS_COUNT && !(said >> v.pass & 1u)) {
        said |= 1u << v.pass;
        fprintf(stderr, "[city-cull] first mark, %s: %u target(s) %ux%u, zeta 0x%08X, viewport scale %.1f %.1f %.3f at %.1f %.1f %.3f, "
                "scissor %u,%u %ux%u, stencil 0x%02X\n", v.pass == CITY_PASS_SHADOW ? "shadow map" : "main picture", n, sf.clip_w, sf.clip_h, sf.zeta_offset,
                (double)vp.scale[0], (double)vp.scale[1], (double)vp.scale[2], (double)vp.translate[0], (double)vp.translate[1], (double)vp.translate[2],
                sc[0], sc[1], sc[2], sc[3], rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    }
}
