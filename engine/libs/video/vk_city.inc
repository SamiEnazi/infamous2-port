/* vk_city.inc -- the city's draws inside this backend's passes (pc_city_cull.h; included by rsx_vulkan_backend.c).
 *
 * city_draw comes in stream order at the city's mark in a pass (rsx_city_mark.inc), which bound what the pass draws with:
 * targets, viewport, scissor, stencil reference, depth bias and clamp (s_eng_bound, s_e2). It records
 *     end the open pass | full barrier | cull | the pass again | draws                    a shadow map, the reflection
 *     ... the same, then | end the pass | full barrier | pyramid, cull | the pass | draws   the main camera's second round
 * and leaves the pass open: a draw behind it continues it, nothing has to. The module records through its own entry points, so what
 * this file remembers of the command buffer (barriers, bound state, bind memos) is forgotten after it. */
static int s_city_on;           /* pc_city_cull_vk_init succeeded */
static void cv_mark(u32 pass);  /* pc_city_vk.inc: what the pass draws into, before anything of it is drawn */
static struct {
    struct city_cull_view v;
    struct pc_city_cull_rec r;
    VkRenderPass rp; VkFramebuffer fb;
    u32 n, depth, ms; VkViewport vp; VkRect2D sc;       /* ms: into the targets' multisampled twins (vk_msaa.inc) */
} s_ct;
/* PS3_PC_CITY_MSAA (default 1 = with MSAA too the city draws by itself, into the multisampled twins, with pipelines of that
 * sample count; 0 = the old path draws everything then). On since the pictures of the game's 24 places were compared
 * (2026-12-31, MSAA 2x: only lamps, fire and smoke differ; a third of the draws a frame). */
static int vk_city_ms_ok(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_PC_CITY_MSAA"); on = !(e && e[0] == '0'); }
    return s_ms.n < 2u || on;
}
/* does the bound pass draw into multisampled twins? (what vk_ms_pass asks for, nothing done yet) */
static u32 vk_city_ms_now(void)
{
    const vk_eng_obj* const z = s_ms.n > 1u ? vk_eng_get(s_eng_bound.depth, VK_ENG_DEPTH) : NULL;
    const vk_eng_obj* o0 = NULL;
    if (!z || !z->ms_elig) return 0;
    for (u32 i = 0; i < s_eng_bound.nrt; i++) {
        const vk_eng_obj* const o = vk_eng_get(s_eng_bound.rt[i], VK_ENG_COLOR);
        if (!o0) o0 = o;
        if (!o || !o->ms_elig || o->w != o0->w || o->h != o0->h) return 0;
    }
    return o0 != NULL;
}

static void vk_city_forget(void)
{
    s_ecs.valid = 0; s_fdt.valid = 0;
    s_vk_dsb_seq++; s_vk_set0_seq++; s_vk_fsb_seq++;
    t_vk_cmd_seq++; t_vk_other++;
    vk_bb_forget();
}
/* the pass, as vk_eng_draw_ex_body starts one with its full barrier (one memory barrier covers the images too: they
 * stay in VK_IMAGE_LAYOUT_GENERAL) */
static void vk_city_pass(void)
{
    vk_barrier_all();
    for (u32 i = 0; i <= s_ct.n; i++) { const u32 a = i < s_ct.n ? s_eng_bound.rt[i] : s_ct.depth; if (a && a < VK_HZ_N) s_hz_ws[a] = s_hz_ep; }
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = s_ct.rp, .framebuffer = s_ct.fb,
                                  .renderArea = { { 0, 0 }, { s_ct.r.w, s_ct.r.h } } };
    if (s_ct.ms) s_ms.pass_ms++; else if (s_ms.n > 1u) s_ms.pass_1x++;
    vk_gprof_stamp(GP_GAP, s_ct.r.w, s_ct.r.h);
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    s_batch.rp_open = 1; s_batch.rp_fb = s_ct.fb; s_batch.rp_rp = s_ct.rp; s_batch.rp_w = s_ct.r.w; s_batch.rp_h = s_ct.r.h;
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &s_ct.vp);
    pvkCmdSetScissor(s_vk.cmd, 0, 1, &s_ct.sc);
}
static void vk_city_record(void)
{
    if (vk_begin()) { pc_city_cull_not_drawn(s_ct.v.pass, "no command buffer"); return; }      /* ends the pass left open */
    s_ct.r.cmd = s_vk.cmd;
    s_ct.r.slot = s_fif_cur; s_ct.r.serial = g_vk_frame_serial;
    const int two = pc_city_cull_vk_two_rounds(&s_ct.r, &s_ct.v);
    for (u32 round = (u32)two; round <= (two ? 2u : 0u); round++) {
        if (round == 2u) vk_begin();        /* the first round's pass ends: its depth is read now */
        vk_barrier_all();
        const int any = pc_city_cull_vk_cull(&s_ct.r, &s_ct.v, round);
        vk_city_forget();
        if (!any) continue;
        vk_city_pass();
        pc_city_cull_vk_draw(&s_ct.r, &s_ct.v, round);
        vk_city_forget();
    }
}
/* NULL = recorded, else why not */
static const char* vk_city_try(const struct city_cull_view* v)
{
    if (v->flags & CITY_VIEW_NOTARGET) return "the pass had no picture or no depth buffer";
    if (!vk_batch_on() || !vk_batch_shadow()) return "draws are not batched";
    if (!vk_city_ms_ok()) return "MSAA";
    const u32 n = s_eng_bound.nrt;
    vk_eng_obj* const rt0 = n ? vk_eng_get(s_eng_bound.rt[0], VK_ENG_COLOR) : NULL;
    if (!rt0) return "no colour target";
    for (u32 i = 1; i < n; i++) if (!vk_eng_get(s_eng_bound.rt[i], VK_ENG_COLOR)) return "no colour target";
    const u32 w = rt0->w, h = rt0->h;
    vk_eng_obj* const zo = vk_eng_get(s_eng_bound.depth, VK_ENG_DEPTH);
    if (!zo || zo->w < w || zo->h < h) return "no depth buffer of the picture's size";
    memset(&s_ct, 0, sizeof s_ct);
    s_ct.v = *v;
    if (s_e2.depth_clamp && s_vk_depth_clamp_ok) s_ct.v.flags |= CITY_VIEW_NODEPTHCUT;
    s_ct.n = n; s_ct.depth = s_eng_bound.depth;
    s_ct.ms = vk_city_ms_now();
    if (s_ct.ms && vk_ms_pass(0, n, zo, w, h) < 2u) return "a target without its multisampled twin";
    if (s_ms.n > 1u && !s_ct.ms) {                      /* what the twins held is not the picture any more */
        static const rsx_be_render_state all = { .color_mask = ~0u, .depth_test = 1, .depth_write = 1, .stencil_enable = 1, .s_write_mask = 0xFFu };
        vk_ms_note_1x(&all, n, zo, w, h);
    }
    s_ct.rp = s_ct.ms ? vk_ms_render_pass(n) : vk_eng_render_pass(n);
    s_ct.fb = s_ct.ms ? vk_ms_framebuffer(s_ct.rp, s_eng_bound.rt, n, zo, s_eng_bound.depth, w, h)
                      : vk_eng_framebuffer(s_ct.rp, s_eng_bound.rt, n, zo->im.view, s_eng_bound.depth, w, h);
    if (!s_ct.rp || !s_ct.fb) return "no render pass";
    /* viewport and scissor as the body sets them for a 3D draw (no HUD pin) */
    s_ct.vp = (VkViewport){ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    if (s_e2.have_vp && s_e2.vp[2] > 0.0f && s_e2.vp[3] > 0.0f) {
        const float k = rt0->scaled == 2 ? s_up.ky : rt0->scaled ? s_res.s : 1.0f;
        const float kx = rt0->scaled == 2 ? s_up.kx : rt0->scaled ? s_res.sx : 1.0f;
        s_ct.vp.x = s_e2.vp[0] * kx; s_ct.vp.y = s_e2.vp[1] * k; s_ct.vp.width = s_e2.vp[2] * kx; s_ct.vp.height = s_e2.vp[3] * k;
    }
    s_ct.sc = (VkRect2D){ { 0, 0 }, { w, h } };
    if (s_e2.have_sc) {
        u32 x0 = vk_res_obj_px_x(rt0, s_e2.sc[0]), y0 = vk_res_obj_px(rt0, s_e2.sc[1]);
        u32 x1 = s_e2.sc[2] ? vk_res_obj_px_x(rt0, s_e2.sc[0] + s_e2.sc[2]) : x0, y1 = s_e2.sc[3] ? vk_res_obj_px(rt0, s_e2.sc[1] + s_e2.sc[3]) : y0;
        if (x0 > w) x0 = w;
        if (y0 > h) y0 = h;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        s_ct.sc = (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { x1 > x0 ? x1 - x0 : 0u, y1 > y0 ? y1 - y0 : 0u } };
    }
    s_ct.r.w = w; s_ct.r.h = h; s_ct.r.samples = s_ct.ms ? s_ms.n : 1u;
    s_ct.r.port[0] = s_ct.vp.x; s_ct.r.port[1] = s_ct.vp.y; s_ct.r.port[2] = s_ct.vp.width; s_ct.r.port[3] = s_ct.vp.height;
    s_ct.r.depth = (s_ropt.zdirect && !s_loop.on) ? zo->zv.view : VK_NULL_HANDLE;   /* 0: one round, nothing tested against depth */
    s_ct.r.stencil = s_e2.stencil_ref & 0xFFu;
    s_ct.r.bias_const = s_e2.bias_const; s_ct.r.bias_slope = s_e2.bias_slope;
    s_ct.r.obj_const = v->offset_units; s_ct.r.obj_slope = v->offset_factor;
    vk_city_record();                   /* (vk_city_rec.inc: through the recording worker's ring, nobody waits for it) */
    return NULL;
}
static void vk_eng_city_draw(void* user, const struct city_cull_view* v)
{
    (void)user;
    if (s_city_on && !(v->flags & CITY_VIEW_NOTARGET)) cv_mark(v->pass);
    if (!s_city_on || !pc_city_cull_begin(v)) return;       /* nothing to draw for this mark */
    const char* const why = vk_city_try(v);
    if (why) pc_city_cull_not_drawn(v->pass, why);
}
