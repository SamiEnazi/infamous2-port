/*
 * ps3recomp - [up] PS3RECOMP_UPSCALE_MODE: the game drawn at a share of the
 * window, FSR 1 up to the window at the title's final composite, and the HUD
 * and menus drawn after it at the window's own size.
 *
 * Included once by rsx_vulkan_backend.c (after vk_eng_color_target_make). The
 * map: work\maps\upscale.md (the split point, the evidence, what is left).
 *
 *   off (the default)  PS3RECOMP_RENDER_SCALE as before; nothing here runs.
 *   ultra / quality / balanced / performance = 77 / 67 / 59 / 50 % of the
 *                      height of the window's 16:9 rectangle (or a percent
 *                      50..100; native / dlaa = 100: FSR 2 or DLSS as
 *                      anti-aliasing only), read once at the engine's init. That gives
 *                      the [res] scale (twelfths of 720p: 1080p at 67 % =
 *                      720p, at 50 % = 540p; 1440p at 67 % = 960p).
 *
 * How (16:9 only; with PS3RECOMP_ASPECT wide the scale is set, the split is not):
 *   - In this game the display buffers are also the scene's colour target
 *     (cutscene characters, forward draws and the GPU light pass write into
 *     them before the composite: PS3RECOMP_UP_LOG, upscale.md section 6), so
 *     they stay at the internal size like every other screen target.
 *   - The title's final composite (PS3_ASPECT_HUD_AFTER: inFAMOUS 2 sets
 *     136d0d1989147bd8) draws into a display buffer as before. At the first
 *     draw after it (set_composite 0) or at the present: the post chain
 *     (vk_postfx_apply_split: AA, then FSR 1 EASU + RCAS, or the Upscaling
 *     choice) from the buffer up to its twin, an image of the window's 16:9
 *     size (`scaled` = 2: viewports, scissors, snapshots, readbacks at that
 *     scale, vk_up_px); the depth bound at the composite copied up beside it
 *     (nearest) for the HUD's depth test. From then until that buffer is
 *     presented its draws -- the HUD, subtitles, the pause menu -- go to the
 *     twin (bind_targets, vk_up_bind), and the present shows the twin.
 *   - Frames with no composite (menus, motion comics, movies, loading) stay at
 *     the internal size and are stretched (linear) at the present.
 *   - The present's own post pass is then nothing (vk_postfx_split_active).
 * Recording: the backend's vkCmd* go through the recording ring
 * (vk_threaded_rec.h); vk_postfx records through its own entry points. So the
 * finish runs where those are in order: on the recording worker (the backend
 * on it, PS3RECOMP_VK_BT), or after a drain with s_tq.direct set.
 */

/* the window's 16:9 rectangle at the engine's init */
static int vk_up_window(u32* ww, u32* wh)
{
    u32 w = s_vk.sc_extent.width, h = s_vk.sc_extent.height;
    if ((!w || !h) && s_vk.window) {
        int a = 0, b = 0;
        SDL_GetWindowSizeInPixels(s_vk.window, &a, &b);
        if (a > 0 && b > 0) { w = (u32)a; h = (u32)b; }
    }
    if (!w || !h || !s_vk.width || !s_vk.height) return 0;
    /* the guest's shape (16:9) fitted into the window */
    if ((u64)w * s_vk.height >= (u64)h * s_vk.width) {
        *wh = h; *ww = (u32)(((u64)h * s_vk.width + s_vk.height / 2u) / s_vk.height);
    } else {
        *ww = w; *wh = (u32)(((u64)w * s_vk.height + s_vk.width / 2u) / s_vk.width);
    }
    *ww &= ~1u; *wh &= ~1u;
    return *ww >= 64u && *wh >= 64u;
}

/* vk_res_init: the internal scale q (twelfths) from the mode, and whether the
 * session splits; q as it was when the mode is off. */
static u32 vk_up_init_scale(u32 q)
{
    memset(&s_up, 0, sizeof s_up);
    const int pct = vk_postfx_upscale_mode();
    /* [drs] dynamic resolution runs on the split: with no upscaler chosen, the split is made for it (the HUD
     * at the window's size whatever the scene is drawn at), the scene at the setting's own scale, spatial only */
    const int drs_only = !pct && vk_drs_wanted() && !s_wide.on && s_ms.n <= 1u;
    vk_postfx_set_spatial_only(drs_only);
    if (!pct && !drs_only) return q;
    u32 ww = 0, wh = 0;
    if (!vk_up_window(&ww, &wh)) {
        VK_LOG("[up] upscaling mode %d%%: no window size at init -- off\n", pct);
        return q;
    }
    /* the internal height: pct of the window's, in twelfths of the guest's */
    u32 nq = drs_only ? q : (u32)(((double)wh * pct / 100.0) * 12.0 / (double)s_vk.height + 0.5);
    if (nq < 6u) nq = 6u;
    if (nq > 48u) nq = 48u;
    if (s_wide.on) {
        VK_LOG("[up] upscaling mode %d%%: internal %u%% of 720p; wide picture: the HUD is scaled with it (no split)\n",
               pct, (nq * 100u + 6u) / 12u);
        return nq;
    }
    /* [dlaa] 100 % (GitHub #147): FSR 2 / DLSS as anti-aliasing only (DLSS's DLAA). The twins take the
     * internal size itself, so the upscaler's input and output are the same size even when the window's
     * height is not a whole number of twelfths of 720 (1600p: 1620); the present's blit fits that to the
     * window as it fits any frame. 1080p, 1440p, 4K: the window's size exactly. */
    if (pct >= 100) {
        const u32 iw = (s_vk.width * nq + 6u) / 12u, ih = (s_vk.height * nq + 6u) / 12u;
        if (iw != ww || ih != wh)
            VK_LOG("[up] 100%%: the window's %ux%u is not a twelfth step of 720p: the game and the HUD at %ux%u, fitted at the present\n",
                   ww, wh, iw, ih);
        ww = iw; wh = ih;
    }
    if (drs_only) {                 /* [drs] a setting above the window stays supersampling: the chain ends there */
        const u32 iw = (s_vk.width * nq + 6u) / 12u, ih = (s_vk.height * nq + 6u) / 12u;
        if (ih > wh) { ww = iw; wh = ih; }
    }
    s_up.on = 1; s_up.w = ww; s_up.h = wh;
    s_up.kx = (float)ww / (float)s_vk.width; s_up.ky = (float)wh / (float)s_vk.height;
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    pvkGetPhysicalDeviceFormatProperties(s_vk.phys, s_vk.depth_format, &fp);
    const VkFormatFeatureFlags bl = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    s_up.dblit = (fp.optimalTilingFeatures & bl) == bl;
    /* (GitHub #158) PS3RECOMP_UP_DBLIT=0: act as a GPU whose depth format does not blit (AMD), to test that path
     * anywhere. PS3RECOMP_UP_HUDZ=0: that path as it was (the HUD on the shared scratch depth, never cleared). */
    { const char* e = getenv("PS3RECOMP_UP_DBLIT"); if (e && *e == '0') s_up.dblit = 0;
      e = getenv("PS3RECOMP_UP_HUDZ"); s_up.hudz = !(e && *e == '0'); }
    VK_LOG("[up] upscaling mode %d%%: the game at %ux%u (%u%% of 720p), FSR at its composite up to %ux%u, "
           "the HUD after it at %ux%u; HUD depth: %s\n",
           drs_only ? 0 : pct, (s_vk.width * nq + 6u) / 12u, (s_vk.height * nq + 6u) / 12u, (nq * 100u + 6u) / 12u, ww, wh, ww, wh,
           s_up.dblit ? "the scene's, copied up"
           : !s_up.hudz ? "the scratch depth (the depth format does not blit; PS3RECOMP_UP_HUDZ=0)"
           : pct >= 100 ? "the scene's, copied (the depth format does not blit, the same size copies)"
                        : "its own, cleared at the composite (the depth format does not blit)");
    return nq;
}
static void vk_up_init_done(void)
{
    vk_postfx_split_active(s_up.on && s_res.on);
    if (s_up.on && !s_res.on) s_up.on = 0;
}

/* the window-size twin of display buffer `src` (made once per buffer) */
static vk_eng_obj* vk_up_twin(void* user, const vk_eng_obj* s, u32 src)
{
    for (u32 k = 0; k < 4u; k++)
        if (s_up.tw[k].src == src) {
            vk_eng_obj* h = vk_eng_get(s_up.tw[k].hi, VK_ENG_COLOR);
            if (h && h->scaled == 2 && h->gw == s->gw && h->gh == s->gh) return h;
            s_up.tw[k].src = 0;
        }
    u32 k = 0;
    while (k < 4u && s_up.tw[k].src) k++;
    if (k == 4u) { k = (s_up.tw_next++) & 3u; vk_eng_release(user, s_up.tw[k].hi); }   /* more than four buffers: the oldest goes */
    const u32 hd = vk_eng_color_target_make(user, RSX_BE_FMT_R8G8B8A8, s->gw, s->gh, 2, NULL, 0);
    if (!hd) return NULL;
    s_up.tw[k].src = src; s_up.tw[k].hi = hd;
    VK_LOG("[up] display buffer %u: its HUD twin %u at %ux%u\n", src, hd, s_eobj[hd].w, s_eobj[hd].h);
    return &s_eobj[hd];
}

/* Run fn where vk_postfx's own recording is in order with the backend's. */
static void vk_gfx_mask(VkImageView view, u32 w, u32 h);       /* (guns) vk_guns_fx.inc */
static void vk_up_direct(void (*fn)(void))
{
    if (s_tq.running && !t_tq_worker && !s_tq.direct) {
        vk_tq_sync();
        s_tq.direct = 1;
        fn();
        s_tq.direct = 0;
    } else {
        fn();
    }
}

/* After the composite: the frame up to the window's size into the twin, the
 * composite's depth beside it, and the buffer's draws sent to the twin. */
/* [up] PS3_UP_CAMERA: this frame's and last frame's camera (rsx_draw_backend.set_camera),
 * and the camera motion vectors made from them at the composite (vk_motion.inc). */
static struct { float cur[32], prev[32]; int n_cur, n_prev, dbg, fsr2; u32 frames, n_fsr2; VkImageView view; } s_cam;
#include "../../include/ps3emu/pc_debug_world.h"
static void vk_eng_set_camera(void* user, const float d[32])
{
    (void)user;
    if (__builtin_expect(g_pc_debug_world, 0)) pc_dbg_world_shown(d, d[29], d[30]);     /* [debug] the boxes stay on their objects */
    if (s_cam.n_cur) { memcpy(s_cam.prev, s_cam.cur, sizeof s_cam.prev); s_cam.n_prev = 1; }
    memcpy(s_cam.cur, d, sizeof s_cam.cur); s_cam.n_cur = 1;
    vk_pmv_frame();                                   /* (pc/skin) */
}
static int vk_up_inv4(const double m[16], double out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int pr = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[pr][c])) pr = r;
        if (fabs(a[pr][c]) < 1e-30) return -1;
        if (pr != c) for (int k = 0; k < 8; k++) { const double t = a[c][k]; a[c][k] = a[pr][k]; a[pr][k] = t; }
        const double iv = 1.0 / a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] *= iv;
        for (int r = 0; r < 4; r++) if (r != c) { const double f = a[r][c]; for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = a[r][c + 4];
    return 0;
}
/* At the composite: the vectors from the depth bound there (the scene's, before the
 * game clears it for the HUD) into vk_motion.inc's RG16F image. */
static void vk_up_motion(vk_eng_obj* s)
{
    if (!s_cam.n_cur || !s_cam.n_prev) return;
    vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
    if (!z || !z->zv.view || z->w != s->w || z->h != s->h) {
        if (s_cam.frames++ == 0u) VK_LOG("[up] motion vectors: no sampleable scene depth at the composite (%s)\n",
                                         !z ? "none bound" : !z->zv.view ? "no depth view (PS3RECOMP_VK_ZDIRECT)" : "other size");
        return;
    }
    double c[16], pv[16], ic[16], R[16];
    for (int i = 0; i < 16; i++) { c[i] = s_cam.cur[i]; pv[i] = s_cam.prev[i]; }
    if (vk_up_inv4(c, ic)) return;
    for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) {
        double a = 0.0; for (int j = 0; j < 4; j++) a += ic[r * 4 + j] * pv[j * 4 + k];
        R[r * 4 + k] = a;
    }
    float pc[28];
    for (int i = 0; i < 16; i++) pc[i] = (float)R[i];
    pc[16] = s_cam.cur[16]; pc[17] = s_cam.cur[17]; pc[18] = s_cam.cur[18]; pc[19] = s_cam.cur[19];
    pc[20] = s_cam.cur[20]; pc[21] = s_cam.cur[21]; pc[22] = s_cam.prev[20]; pc[23] = s_cam.prev[21];
    pc[24] = s_cam.cur[24]; pc[25] = s_cam.cur[25]; pc[26] = pc[27] = 0.0f;
    /* The epilogue's clip space is +y up (D3D's) and the vertex stage turns it over (setInvertY), the pass counts
     * down the picture: its y scale, offsets and jitter are the other way round. Without this every vector was the
     * mirrored picture's: right for turns and for moving ahead, wrong for looking up and down, climbing, falling.
     * PS3RECOMP_UP_MV_YFIX=0: as before (A/B). */
    { static int yf = -1;
      if (yf < 0) { const char* e = getenv("PS3RECOMP_UP_MV_YFIX"); yf = !(e && *e == '0'); }
      if (yf) { pc[17] = -pc[17]; pc[21] = -pc[21]; pc[23] = -pc[23]; pc[25] = -pc[25]; } }
    if (!s_cam.dbg) { const char* e = getenv("PS3RECOMP_UP_MV_DEBUG"); s_cam.dbg = e && (*e == '1' || *e == '2' || *e == '3') ? *e - '0' : -1;
                      s_cam.fsr2 = vk_postfx_upscaler() == 1 ? 1 : -1; }
    vk_barrier_all();
    vk_postfx_motion_own(vk_pmv_render(s_up.cdepth, z->zv.view, s->w, s->h));   /* (pc/skin) */
    vk_postfx_motion(s_vk.cmd, z->zv.view, s->im.img, s->im.view, s->w, s->h, pc, s_cam.dbg > 0 ? s_cam.dbg : 0, &s_cam.view);
    vk_bb_forget();
    vk_barrier_all();
}

/* [smaat] PS3RECOMP_AA=smaat without an upscaler: SMAA, the jitter and the resolve at the same place (the
 * title's composite, before the HUD), in the display buffer itself -- the scene's size whatever that is, so no
 * twin, no second depth and no difference at a wide aspect. What vk_smaat.inc needs that the game knows: one
 * matrix from a pixel and its depth to where it was last frame. */
static struct { int on, dead; u32 done; u32 n_fail; } s_aat;
int vk_smaat_running(void);
int vk_smaat_running(void) { return s_aat.on; }   /* the F2 menu's line */
static void vk_aat_finish(void)
{
    const u32 src = s_up.pending;
    s_up.pending = 0;
    vk_eng_obj* s = vk_eng_get(src, VK_ENG_COLOR);
    if (!s || !s_cam.n_cur) return;
    vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
    if (!z || !z->zv.view || !z->sv.view || z->w != s->w || z->h != s->h) {
        if (++s_aat.n_fail == 120u) {                 /* not a frame or two: this session cannot */
            s_aat.dead = 1;
            VK_LOG("[smaat] no sampleable scene depth at the composite (%s): SMAA from now on\n",
                   !z ? "none bound" : !z->zv.view ? "no depth view" : !z->sv.view ? "no stencil view" : "another size");
        }
        return;
    }
    if (vk_begin()) return;
    const float* c = s_cam.cur;
    const float* pv = s_cam.n_prev ? s_cam.prev : s_cam.cur;
    double m[16], ic[16], R[4][4], G[4][4] = { { 0 } };
    for (int i = 0; i < 16; i++) m[i] = c[i];
    if (vk_up_inv4(m, ic)) return;
    for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) {
        double a = 0.0; for (int j = 0; j < 4; j++) a += ic[r * 4 + j] * (double)pv[j * 4 + k];
        R[r][k] = a;
    }
    /* (px, py, depth, 1) -> the game's GL clip space: host NDC = GL NDC x S + O + jitter */
    /* (y: the epilogue's clip space is D3D's, +y up, and the vertex stage's setInvertY turns it over for Vulkan
     * (rsx_shader_spirv.cpp) -- so down the picture is -(y S + O + jitter)) */
    const double w = s->w, h = s->h, Sx = c[16], Sy = -c[17], Sz = c[18], Oz = c[19], Jx = c[24], Jy = -c[25];
    G[0][0] = 2.0 / (w * Sx); G[0][3] = (-1.0 - Jx - c[20]) / Sx;
    G[1][1] = 2.0 / (h * Sy); G[1][3] = (-1.0 - Jy + c[21]) / Sy;
    G[2][2] = 1.0 / Sz;       G[2][3] = -Oz / Sz;
    G[3][3] = 1.0;
    double Q[4][4];                                   /* last frame's clip space, one row a component */
    for (int k = 0; k < 4; k++) for (int j = 0; j < 4; j++) {
        double a = 0.0; for (int r = 0; r < 4; r++) a += R[r][k] * G[r][j];
        Q[k][j] = a;
    }
    vk_smaat_in in;
    memset(&in, 0, sizeof in);
    for (int j = 0; j < 4; j++) {
        in.a[0][j] = (float)(0.5 * w * (Q[0][j] * Sx + Q[3][j] * (pv[20] + 1.0)));
        in.a[1][j] = (float)(0.5 * h * (Q[1][j] * Sy + Q[3][j] * (1.0 - pv[21])));
        in.a[2][j] = (float)Q[3][j];
    }
    const double n = c[27], f = c[28];
    in.zc[0] = (float)(2.0 * f * n * Sz / (f - n)); in.zc[1] = (float)((f + n) * Sz / (f - n) + Oz);
    in.jitter[0] = (float)(Jx * w * 0.5); in.jitter[1] = (float)(Jy * h * 0.5);
    in.reset = c[26] > 0.5f || s_up_reset || !s_cam.n_prev;
    in.color = s->im.img; in.color_view = s->im.view; in.w = s->w; in.h = s->h;
    in.depth = z->zv.view; in.stencil = z->sv.view;
    const vk_eng_obj* pt = s_up.ptex && s_up.ptex < VK_ENG_MAX_OBJ ? &s_eobj[s_up.ptex] : NULL;
    in.particles = pt && pt->im.view ? pt->im.view : VK_NULL_HANDLE;
    in.own = vk_pmv_render(s_up.cdepth, z->zv.view, s->w, s->h);   /* (pc/skin) */
    vk_gprof_stamp(GP_BGAP, s->w, s->h);
    vk_barrier_all();
    if (vk_postfx_smaat(s_vk.cmd, &in)) { s_aat.done = src; s_up_reset = 0; s_up.n_fin++; s_aat.n_fail = 0; }
    else if (++s_aat.n_fail == 120u) { s_aat.dead = 1; VK_LOG("[smaat] cannot run here: SMAA from now on\n"); }
    vk_bb_forget();                                   /* commands the barrier tracker did not see */
    vk_barrier_all();
    vk_gprof_stamp(GP_BPASS, 4u * 4444u, s->h);       /* PS3RECOMP_VK_GPU_PROF: "bpass 17776x..." */
    if (!s_batch.recording) vk_submit_and_wait();
}

static void vk_up_finish(void)
{
    if (!s_up.on) { vk_aat_finish(); return; }
    const u32 src = s_up.pending;
    s_up.pending = 0;
    s_up.dh_ok = 0;
    vk_eng_obj* s = vk_eng_get(src, VK_ENG_COLOR);
    vk_eng_obj* d = s ? vk_up_twin(NULL, s, src) : NULL;
    s = vk_eng_get(src, VK_ENG_COLOR);                /* (the table may have moved) */
    if (!s || !d || vk_begin()) return;
    vk_drs_touch(src, 0);                           /* [drs] */
    vk_barrier_all();
    vk_up_motion(s);                                  /* [up] PS3_UP_CAMERA: before the chain (its check replaces s) */
    VkImage out = VK_NULL_HANDLE;
    uint32_t ow = 0, oh = 0;
    const VkImageSubresourceLayers cl = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    /* the post chain's descriptor sets name its source view, and a new view makes it wait for the device
     * and remake its targets (vk_postfx.c pfx_targets): the two buffers alternate, so it reads one fixed copy */
    if (s_up.lo.img && (s_up.lo.w != s->w || s_up.lo.h != s->h)) vk_destroy_image(&s_up.lo);
    if (!s_up.lo.img) {
        if (vk_create_image(&s_up.lo, VK_FORMAT_R8G8B8A8_UNORM, s->w, s->h,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT)) { vk_destroy_image(&s_up.lo); return; }
        vk_barrier_image(s_up.lo.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    }
    { VkImageCopy c;
      memset(&c, 0, sizeof c);
      c.srcSubresource = cl; c.dstSubresource = cl;
      c.extent.width = s->w; c.extent.height = s->h; c.extent.depth = 1;
      pvkCmdCopyImage(s_vk.cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_up.lo.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
      vk_barrier_all(); }
    /* [up] PS3RECOMP_UP_FSR2=1: FSR 2 (vk_fsr2.inc) from this colour, the scene depth and the vectors; the
     * post chain (AA + FSR 1) when it cannot run (no camera yet, no depth view, a device without its formats) */
    int chain = 0;
    /* [up] the reactive mask both temporal upscalers read (characters + particle layer, vk_postfx_reactive) */
    VkImage rimg = VK_NULL_HANDLE; VkImageView rview = VK_NULL_HANDLE;
    {   /* [drs] the temporal upscalers make their contexts for the ladder's largest size */
        u32 mw = 0, mh = 0;
        vk_drs_max_size(&mw, &mh);
        vk_ffxup_set_max(mw, mh);
        vk_postfx_fsr2_set_max(mw, mh);
    }
    if ((vk_dlss_active() || vk_postfx_upscaler() == 1) && s_cam.view && s_cam.n_prev) {
        vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
        const vk_eng_obj* pt = s_up.ptex && s_up.ptex < VK_ENG_MAX_OBJ ? &s_eobj[s_up.ptex] : NULL;
        if (z && z->sv.view && z->w == s->w && z->h == s->h) {
            vk_barrier_all();
            if (vk_postfx_reactive(s_vk.cmd, z->sv.view, pt && pt->im.view ? pt->im.view : VK_NULL_HANDLE, s->w, s->h, &rimg, &rview)) vk_gfx_mask(rview, s->w, s->h);
            vk_bb_forget();
            vk_barrier_all();
        }
    }
    /* [up] PS3RECOMP_UP_DLSS=1 (vk_dlss.cpp, NVIDIA's SDK in deps/dlss): DLSS from the same inputs as FSR 2
     * into a window-size storage image, copied into the twin like the chain's output. The jitter goes in
     * render pixels with FSR 2's convention (y flipped, see below), PS3RECOMP_UP_DLSS_JSIGN=<sx>,<sy> to test. */
    if (vk_dlss_active() && s_cam.view && s_cam.n_prev) {
        static vk_image dl_out;
        static float dsx = 0.0f, dsy = -1.0f;
        if (dsx == 0.0f) { dsx = 1.0f; const char* js = getenv("PS3RECOMP_UP_DLSS_JSIGN");
                           if (js && *js) { char* e2; dsx = strtof(js, &e2); if (*e2 == ',') dsy = strtof(e2 + 1, NULL); } }
        vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
        if (dl_out.img && (dl_out.w != d->w || dl_out.h != d->h)) vk_destroy_image(&dl_out);
        if (!dl_out.img) {
            if (vk_create_image(&dl_out, VK_FORMAT_R8G8B8A8_UNORM, d->w, d->h,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                VK_IMAGE_ASPECT_COLOR_BIT)) vk_destroy_image(&dl_out);
            else vk_barrier_image(dl_out.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        }
        const VkImage mvi = vk_postfx_motion_image();
        if (z && z->zv.view && z->w == s->w && z->h == s->h && dl_out.img && mvi) {
            const vk_dlss_image ci = { s_up.lo.img, s_up.lo.view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                       VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };
            const vk_dlss_image zi = { z->im.img, z->zv.view, s_vk.depth_format, VK_IMAGE_ASPECT_DEPTH_BIT,
                                       VK_DS_ASPECT, s->w, s->h };
            const vk_dlss_image mi = { mvi, s_cam.view, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT,
                                       VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };
            const vk_dlss_image oi = { dl_out.img, dl_out.view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                       VK_IMAGE_ASPECT_COLOR_BIT, d->w, d->h };
            static double t_last;
            const double now = (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC;
            const float ms = t_last > 0.0 ? (float)(now - t_last) : 16.7f;
            t_last = now;
            vk_barrier_all();
            const vk_dlss_image ri = { rimg, rview, VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                       VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };   /* "bias current colour" */
            chain = vk_dlss_evaluate(s_vk.cmd, pvkCmdPipelineBarrier, &ci, &zi, &mi, rimg ? &ri : NULL, &oi,
                                     dsx * s_cam.cur[24] * (float)s->w * 0.5f, dsy * s_cam.cur[25] * (float)s->h * 0.5f,
                                     s_cam.cur[26] > 0.5f || s_up_reset, ms);   /* [live] reset after a change */
            vk_bb_forget();
            vk_barrier_all();
            if (chain) { out = dl_out.img; ow = d->w; oh = d->h; s_up_reset = 0; }
        }
    }
    if (!chain && vk_postfx_upscaler() == 1 && s_cam.view && s_cam.n_prev) {   /* [live] the choice now */
        vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
        /* FSR 2's jitter is in pixels with y the other way from our clip-space jitter (+y down in Vulkan clip
         * space): measured 2026-11-25, PS3RECOMP_UP_FSR2_JSIGN runs js-*: only (+x, -y) accumulates into smooth
         * edges, the other three stay jagged/blocky. PS3RECOMP_UP_FSR2_JSIGN=<sx>,<sy> overrides (test switch). */
        static float jsx = 0.0f, jsy = -1.0f;
        if (jsx == 0.0f) { jsx = 1.0f; const char* js = getenv("PS3RECOMP_UP_FSR2_JSIGN");
                           if (js && *js) { char* e2; jsx = strtof(js, &e2); if (*e2 == ',') jsy = strtof(e2 + 1, NULL);
                                            VK_LOG("[up] FSR 2 jitter signs %g, %g (PS3RECOMP_UP_FSR2_JSIGN)\n", jsx, jsy); } }
        const float cam[6] = { s_cam.cur[27], s_cam.cur[28], s_cam.cur[29], s_cam.cur[30],
                               jsx * s_cam.cur[24] * (float)s->w * 0.5f, jsy * s_cam.cur[25] * (float)s->h * 0.5f };
        /* [up] AMD FSR 3.1 / 4 through AMD's FSR API (vk_ffxup.cpp) first: the same inputs and jitter convention
         * as FSR 2 (it is FSR 2's successor), into a window-size storage image; FSR 2.2.1 below when it cannot run */
        const VkImage mvi = vk_postfx_motion_image();
        if (vk_ffxup_ready() && z && z->zv.view && z->w == s->w && z->h == s->h && mvi) {
            static vk_image fx_out;
            if (fx_out.img && (fx_out.w != d->w || fx_out.h != d->h)) vk_destroy_image(&fx_out);
            if (!fx_out.img) {
                if (vk_create_image(&fx_out, VK_FORMAT_R8G8B8A8_UNORM, d->w, d->h,
                                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT)) vk_destroy_image(&fx_out);
                else vk_barrier_image(fx_out.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
            }
#ifndef _WIN32
            /* The Linux Vulkan FSR 4 providers (fsr4-vk / fsr4up-vk) read an exposure input; the game's
             * composite is LDR and tonemapped already, so a 1x1 R32F image holding 1.0 is enough. */
            static vk_image fx_exp; static int fx_exp_tried;
            if (!fx_exp_tried) {
                fx_exp_tried = 1;
                if (vk_create_image(&fx_exp, VK_FORMAT_R32_SFLOAT, 1, 1,
                                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT)) {
                    vk_destroy_image(&fx_exp);
                    VK_LOG("[up] FSR: the 1x1 exposure image could not be made; Linux FSR falls back to FSR 2.2\n");
                } else {
                    vk_barrier_image(fx_exp.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
                    VkClearColorValue one; memset(&one, 0, sizeof one); one.float32[0] = 1.0f;
                    const VkImageSubresourceRange rr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                    pvkCmdClearColorImage(s_vk.cmd, fx_exp.img, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &rr);
                    vk_barrier_all();
                }
            }
#endif
            if (fx_out.img) {
                const vk_dlss_image ci = { s_up.lo.img, s_up.lo.view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };
                const vk_dlss_image zi = { z->im.img, z->zv.view, s_vk.depth_format, VK_IMAGE_ASPECT_DEPTH_BIT,
                                           VK_DS_ASPECT, s->w, s->h };
                const vk_dlss_image mi = { mvi, s_cam.view, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };
                const vk_dlss_image ri = { rimg, rview, VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, s->w, s->h };
                const vk_dlss_image oi = { fx_out.img, fx_out.view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, d->w, d->h };
#ifndef _WIN32
                const vk_dlss_image ei = { fx_exp.img, fx_exp.view, VK_FORMAT_R32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT,
                                           VK_IMAGE_ASPECT_COLOR_BIT, 1, 1 };
#endif
                static double fx_last;
                const double now = (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC;
                const float ms = fx_last > 0.0 ? (float)(now - fx_last) : 16.7f;
                fx_last = now;
                vk_barrier_all();
                chain = vk_ffxup_evaluate(s_vk.cmd, &ci, &zi, &mi, rimg ? &ri : NULL,
#ifdef _WIN32
                                          NULL,
#else
                                          fx_exp.img ? &ei : NULL,
#endif
                                          &oi, cam[4], cam[5],
                                          s_cam.cur[26] > 0.5f || s_up_reset, ms,
                                          s_cam.cur[27], s_cam.cur[28], 2.0f * atanf(s_cam.cur[30]));
                vk_bb_forget();
                vk_barrier_all();
                if (chain) { out = fx_out.img; ow = d->w; oh = d->h; }
            }
        }
        if (!chain && z && z->zv.view && z->w == s->w && z->h == s->h)
            chain = vk_postfx_fsr2(s_vk.cmd, s_up.lo.view, z->zv.view, s_cam.view, rview, s->w, s->h, d->w, d->h, cam,
                                   s_cam.cur[26] > 0.5f || s_up_reset, &out, &ow, &oh) && out && ow == d->w && oh == d->h;
        if (chain) s_up_reset = 0;
        if (chain && s_cam.cur[26] > 0.5f && s_cam.n_fsr2++ < 20u) VK_LOG("[up] FSR 2: history reset (camera cut)\n");
    }
    if (chain && out && ow == d->w && oh == d->h) {   /* (#152 / #154) DLSS / FSR 3 / FSR 2's output, sharpened by the
                                                       * Sharpen setting (they had none after them; FSR 1 has RCAS) */
        VkImage so = VK_NULL_HANDLE;
        vk_barrier_all();
        if (vk_postfx_sharpen_after(s_vk.cmd, out, ow, oh, &so)) out = so;
        vk_bb_forget();
    }
    if (!chain)
        chain = vk_postfx_apply_split(s_vk.cmd, s_up.lo.img, s_up.lo.view, s->w, s->h, d->w, d->h, &out, &ow, &oh) &&
                out && ow == d->w && oh == d->h;
    vk_bb_forget();                                   /* commands the barrier tracker did not see */
    if (chain) {
        VkImageCopy c;
        memset(&c, 0, sizeof c);
        c.srcSubresource = cl; c.dstSubresource = cl;
        c.extent.width = d->w; c.extent.height = d->h; c.extent.depth = 1;
        pvkCmdCopyImage(s_vk.cmd, out, VK_IMAGE_LAYOUT_GENERAL, d->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        /* nothing on (no AA, Upscaling = bilinear) or the chain could not run: a linear stretch */
        vk_barrier_all();
        VkImageBlit b;
        memset(&b, 0, sizeof b);
        b.srcSubresource = cl; b.dstSubresource = cl;
        b.srcOffsets[1].x = (int32_t)s->w; b.srcOffsets[1].y = (int32_t)s->h; b.srcOffsets[1].z = 1;
        b.dstOffsets[1].x = (int32_t)d->w; b.dstOffsets[1].y = (int32_t)d->h; b.dstOffsets[1].z = 1;
        pvkCmdBlitImage(s_vk.cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, d->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        if (s_up.n_fx++ < 2u) VK_LOG("[up] composite: no post chain ran (AA off and Upscaling = bilinear?): linear stretch\n");
    }
    /* the depth bound at the composite, nearest up to the twin's size.
     * (GitHub #158) A depth format without blit (AMD's D32_SFLOAT_S8_UINT) made none here, so the HUD drew on the
     * shared scratch depth, which nothing clears after it is made: what the HUD wrote there (its depth and
     * stencil) stayed from frame to frame and later frames' HUD failed against it. Now such a GPU gets the HUD
     * its own depth too: copied when the sizes match (100 %), else cleared to the far plane here; the game's
     * clear before the HUD clears it as before (vk_up_clear_depth). */
    vk_eng_obj* z = s_up.cdepth ? vk_eng_get(s_up.cdepth, VK_ENG_DEPTH) : NULL;
    if (z && (s_up.dblit || s_up.hudz) && z->scaled == 1 && z->gw == s->gw && z->gh == s->gh) {
        if (!s_up.dh.img) {
            if (vk_create_image(&s_up.dh, s_vk.depth_format, d->w, d->h,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                VK_DS_ASPECT)) {
                vk_destroy_image(&s_up.dh); s_up.dblit = 0; s_up.hudz = 0;
            } else {
                vk_barrier_image(s_up.dh.img, VK_DS_ASPECT, VK_IMAGE_LAYOUT_UNDEFINED);
            }
        }
        if (s_up.dh.img) {
            vk_barrier_all();
            const VkImageSubresourceLayers dl = { VK_DS_ASPECT, 0, 0, 1 };
            if (s_up.dblit) {
                VkImageBlit b;
                memset(&b, 0, sizeof b);
                b.srcSubresource = dl; b.dstSubresource = dl;
                b.srcOffsets[1].x = (int32_t)z->w; b.srcOffsets[1].y = (int32_t)z->h; b.srcOffsets[1].z = 1;
                b.dstOffsets[1].x = (int32_t)d->w; b.dstOffsets[1].y = (int32_t)d->h; b.dstOffsets[1].z = 1;
                pvkCmdBlitImage(s_vk.cmd, z->im.img, VK_IMAGE_LAYOUT_GENERAL, s_up.dh.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
            } else if (z->w == d->w && z->h == d->h) {   /* the same size: a copy needs no blit support */
                VkImageCopy c;
                memset(&c, 0, sizeof c);
                c.srcSubresource = dl; c.dstSubresource = dl;
                c.extent.width = d->w; c.extent.height = d->h; c.extent.depth = 1;
                pvkCmdCopyImage(s_vk.cmd, z->im.img, VK_IMAGE_LAYOUT_GENERAL, s_up.dh.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            } else {
                const VkClearDepthStencilValue far_plane = { 1.0f, 0 };
                const VkImageSubresourceRange r = { VK_DS_ASPECT, 0, 1, 0, 1 };
                pvkCmdClearDepthStencilImage(s_vk.cmd, s_up.dh.img, VK_IMAGE_LAYOUT_GENERAL, &far_plane, 1, &r);
            }
            vk_bb_forget();
            s_up.dsrc = s_up.cdepth; s_up.dh_ok = 1;
        }
    }
    vk_barrier_all();
    if (!s_batch.recording) vk_submit_and_wait();
    /* from now until the buffer is shown, its draws go to the twin */
    s_up.src = src; s_up.hi = (u32)(d - s_eobj);
    for (u32 i = 0; i < s_eng_bound.nrt && i < RSX_BE_MAX_COLOR_TARGETS; i++)
        if (s_eng_bound.rt[i] == src) s_eng_bound.rt[i] = s_up.hi;
    VK_FD_BUMP(1);
    if (s_up.n_fin++ == 0u)
        VK_LOG("[up] first composite: %ux%u -> %ux%u (%s), depth %s\n", s->w, s->h, d->w, d->h,
               chain ? "post chain" : "linear",
               !s_up.dh_ok ? "none (the scratch for the HUD)" : s_up.dblit ? "copied up"
               : s_up.dh.w == s->w ? "copied (no blit)" : "the HUD's own, cleared (no blit)");
}
static void vk_up_finish_any(void) { if (s_up.pending) vk_up_direct(vk_up_finish); }

/* bind_targets: a display buffer after its composite is drawn as its twin */
static void vk_up_bind(void)
{
    if (!s_up.src) return;
    for (u32 i = 0; i < s_eng_bound.nrt && i < RSX_BE_MAX_COLOR_TARGETS; i++)
        if (s_eng_bound.rt[i] == s_up.src) s_eng_bound.rt[i] = s_up.hi;
}
/* the present of `surface`: its twin when the frame went through the split */
static u32 vk_up_present_surface(u32 surface)
{
    if (s_up.pending) vk_up_finish_any();             /* the composite was the frame's last draw */
    if (!s_up.src) return surface;
    const u32 out = s_up.src == surface ? s_up.hi : surface;
    /* the redirect ends with the buffer's present (the next frame draws into the other one) */
    for (u32 i = 0; i < s_eng_bound.nrt && i < RSX_BE_MAX_COLOR_TARGETS; i++)
        if (s_eng_bound.rt[i] == s_up.hi) s_eng_bound.rt[i] = s_up.src;
    s_up.src = s_up.hi = 0;
    return out;
}

/* A clear of the depth the HUD's copy was made from (the game clears it
 * between the composite and the HUD): the copy too. */
static void vk_up_clear_depth(u32 depth, VkImageAspectFlags a, const VkClearDepthStencilValue* d)
{
    if (!s_up.dh_ok || depth != s_up.dsrc || !s_up.dh.img) return;
    const VkImageSubresourceRange r = { a, 0, 1, 0, 1 };
    vk_barrier_all();
    pvkCmdClearDepthStencilImage(s_vk.cmd, s_up.dh.img, VK_IMAGE_LAYOUT_GENERAL, d, 1, &r);
    vk_bb_forget();
    if (s_up.n_dclr++ < 2u) VK_LOG("[up] the scene depth cleared after the composite (aspects 0x%X, %.3f/%u): the HUD's copy too\n",
                                   (unsigned)a, (double)d->depth, (unsigned)d->stencil);
}

/* The depth for a draw into a twin: the copy of the scene's when that is the
 * bound depth, else none (the scratch). */
static VkImageView vk_up_depth_view(void)
{
    return (s_up.on && s_up.dh_ok && s_up.dh.view && s_eng_bound.depth == s_up.dsrc) ? s_up.dh.view : VK_NULL_HANDLE;
}

/* [up] The particle layer among the composite's textures: inFAMOUS 2's composite blends a 512x288
 * buffer over the scene (scene x (1 - a) + particles, upscale.md section 1), 0.4 of the guest screen
 * each way. Its alpha is the temporal upscalers' reactive mask for particles, smoke, fire and
 * Cole's lightning, which have no depth and get the camera's vectors (vk_postfx_reactive). */
static u32 vk_up_bound_tex(u32 u);   /* rsx_vulkan_backend.c, after s_e2 */
static u32 vk_up_find_particles(void)
{
    { static int said;   /* once: what the composite reads, per unit (for the particle layer's unit) */
      if (!said) { said = 1;
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
              const u32 h = vk_up_bound_tex(u);
              if (!h || h >= VK_ENG_MAX_OBJ) continue;
              const vk_eng_obj* o = &s_eobj[h];
              const vk_eng_obj* sf = o->kind == VK_ENG_VIEW && o->surface && o->surface < VK_ENG_MAX_OBJ ? &s_eobj[o->surface] : o;
              VK_LOG("[up] composite unit %u: handle %u kind %u, surface %ux%u (guest %ux%u) scaled %u kept %u\n",
                     u, h, (unsigned)o->kind, sf->w, sf->h, sf->gw, sf->gh, (unsigned)sf->scaled, (unsigned)sf->kept);
          } } }
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        const u32 h = vk_up_bound_tex(u);
        if (!h || h >= VK_ENG_MAX_OBJ) continue;
        const vk_eng_obj* o = &s_eobj[h];
        const vk_eng_obj* sf = o->kind == VK_ENG_VIEW && o->surface && o->surface < VK_ENG_MAX_OBJ ? &s_eobj[o->surface] : o;
        if (sf->kind != VK_ENG_COLOR || !o->im.view) continue;
        if (sf->gw * 5u == s_res.gw * 2u && sf->gh * 5u == s_res.gh * 2u) return h;
    }
    /* PS3RECOMP_FX_RES renders that layer larger ("full" = the screen's size: then it is the scene's size and
     * the size test above cannot tell it from the scene). The composite reads it on unit 5 whatever its size
     * (the one-time "[up] composite unit" lines: unit 1 is the scene, 5 the particles, 0 / 6 small blur
     * buffers), so unit 5 when it holds a colour target other than unit 1's. */
    const u32 h5 = vk_up_bound_tex(5u), h1 = vk_up_bound_tex(1u);
    if (h5 && h5 < VK_ENG_MAX_OBJ && h5 != h1) {
        const vk_eng_obj* o = &s_eobj[h5];
        const vk_eng_obj* sf = o->kind == VK_ENG_VIEW && o->surface && o->surface < VK_ENG_MAX_OBJ ? &s_eobj[o->surface] : o;
        if (sf->kind == VK_ENG_COLOR && o->im.view && sf->gw * 9u == sf->gh * 16u) return h5;
    }
    return 0;
}
/* Without the split (PS3RECOMP_UPSCALE_MODE off): AA and sharpening at the title's composite, in place, so the HUD
 * and menus drawn after it keep the colours the game gave them, as on the console. PS3RECOMP_POST_HUD=1 = as before
 * (both passes over the finished frame, the HUD with it). Any aspect; a frame without a composite (menus, movies,
 * loading) gets neither pass, as with the split. */
static struct { u32 pending, n; vk_image lo; } s_ip;
static int vk_ip_wanted(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3RECOMP_POST_HUD"); const char* c = getenv("PS3_ASPECT_HUD_AFTER");
                 v = !(e && *e == '1') && c && *c; }
    return v;
}
static void vk_ip_gate(void) { s_ip.pending = 0; vk_postfx_hud_after(vk_ip_wanted() && !s_up.on); }
static void vk_ms_dirty(vk_eng_obj* o, u32 w, u32 h);   /* vk_msaa.inc */
int vk_postfx_frame(VkCommandBuffer cmd, VkImage src, VkImageView src_view, uint32_t w, uint32_t h, VkImage* out);
int vk_postfx_frame_to(VkCommandBuffer cmd, VkImage src, VkImageView src_view, uint32_t w, uint32_t h, VkImage* out,
                       VkFramebuffer dst_fb);
VkRenderPass vk_postfx_out_rp(void);
static VkFramebuffer vk_pass_framebuffer(VkRenderPass rp, const VkImageView* views, u32 n, u32 w, u32 h);   /* below */
/* (gfx2, 2026-12-19) PS3_VK_AA_DIRECT (default 1; 0 = as before): the AA / sharpening's last pass draws straight into
 * the composite target (a framebuffer on its own view, made for the frame and retired with the batch's), instead of
 * into the pass's own image and then a full-frame copy back (measured: the composite's AA + sharpen gap 0.22-0.23 ms
 * at 720p, the passes 0.17-0.19 of it, the two copies the rest). Only for an R8G8B8A8_UNORM target that is a colour
 * attachment (what the copies already required: the same bytes either way); else the copy as before. */
static int s_aad = -1;
static u64 s_aad_n[2];   /* frames drawn straight in, frames copied back */
static void vk_ip_finish(void)
{
    vk_eng_obj* s = vk_eng_get(s_ip.pending, VK_ENG_COLOR);
    const int resolved = s_aat.on && s_aat.done && s_aat.done == s_ip.pending;
    s_ip.pending = 0;
    vk_postfx_set_resolved(resolved);
    if (resolved && !(vk_postfx_sharpen() > 0.0f)) return;
    if (!s || (!vk_postfx_aa() && !(vk_postfx_sharpen() > 0.0f)) || vk_begin()) return;
    const VkImageSubresourceLayers cl = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    if (s_ip.lo.img && (s_ip.lo.w != s->w || s_ip.lo.h != s->h)) vk_destroy_image(&s_ip.lo);
    if (!s_ip.lo.img) {
        if (vk_create_image(&s_ip.lo, VK_FORMAT_R8G8B8A8_UNORM, s->w, s->h,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT)) { vk_destroy_image(&s_ip.lo); return; }
        vk_barrier_image(s_ip.lo.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    }
    VkImageCopy c;
    memset(&c, 0, sizeof c);
    c.srcSubresource = cl; c.dstSubresource = cl;
    c.extent.width = s->w; c.extent.height = s->h; c.extent.depth = 1;
    vk_barrier_all();
    pvkCmdCopyImage(s_vk.cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_ip.lo.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    vk_barrier_all();
    VkImage out = VK_NULL_HANDLE;
    if (__builtin_expect(s_aad < 0, 0)) {
        const char* e = getenv("PS3_VK_AA_DIRECT"); s_aad = !(e && *e == '0');
        VK_LOG("[postfx] AA / sharpening drawn straight into the composite target (PS3_VK_AA_DIRECT): %s\n", s_aad ? "on" : "off");
    }
    VkFramebuffer dfb = VK_NULL_HANDLE;
    if (s_aad && s->im.view && s->im.fmt == VK_FORMAT_R8G8B8A8_UNORM && (s->im.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        const VkRenderPass orp = vk_postfx_out_rp();
        if (orp) dfb = vk_pass_framebuffer(orp, &s->im.view, 1, s->w, s->h);
    }
    int ran, wrote = 0;
    if (dfb) {
        const int r = vk_postfx_frame_to(s_vk.cmd, s_ip.lo.img, s_ip.lo.view, s->w, s->h, &out, dfb);
        wrote = r && !out;
        if (wrote) s_aad_n[0]++;
        vk_batch_retire_fb(dfb);
        ran = r && out;                                 /* drawn into its own image after all: copied back below */
    } else ran = vk_postfx_frame(s_vk.cmd, s_ip.lo.img, s_ip.lo.view, s->w, s->h, &out) && out;
    vk_bb_forget();
    if (ran) {
        vk_barrier_all();
        pvkCmdCopyImage(s_vk.cmd, out, VK_IMAGE_LAYOUT_GENERAL, s->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        s_aad_n[1]++;
    }
    if ((ran || wrote) && s->ms.img) { s->ms_ok = 0; vk_ms_dirty(s, s->w, s->h); }   /* [aa] its multisampled twin is copied anew */
    vk_barrier_all();
    if (!s_batch.recording) vk_submit_and_wait();
    VK_FD_BUMP(1);
    if (s_ip.n++ == 0u) VK_LOG("[postfx] AA and sharpening at the game's composite (%ux%u), the HUD after them as the game draws it "
                               "(PS3RECOMP_POST_HUD=1: over the HUD too)\n", s->w, s->h);
}
static void vk_ip_finish_any(void) { if (s_ip.pending) vk_up_direct(vk_ip_finish); }

/* the split's and [smaat]'s: the composite is being drawn into this target */
static void vk_up_composite_at(void)
{
    const u32 rt = s_eng_bound.rt[0];
    const vk_eng_obj* s = s_eng_bound.nrt == 1u ? vk_eng_get(rt, VK_ENG_COLOR) : NULL;
    /* a display-sized target at the internal size (the composite into a twin again: nothing) */
    if (!s || (s->scaled != 1 && !(s_aat.on && !s_res.on)) || s->gw != s_res.gw || s->gh != s_res.gh) return;
    s_up.pending = rt;
    s_up.cdepth = s_eng_bound.depth;
    s_up.ptex = vk_up_find_particles();   /* (its textures are bound before the flag is sent) */
    s_up.n_comp++;
}

/* rsx_draw_backend.set_composite (the draw engine, before a draw whose
 * composite flag changed): 1 = the title's composite, 0 = any other draw. */
static void vk_eng_set_composite(void* user, int on)
{
    (void)user;
    if (!s_up.on) {
        if (!on) { vk_up_finish_any(); vk_ip_finish_any(); return; }   /* [smaat] the resolve, then the sharpening */
        if (s_aat.on && !s_up.pending) vk_up_composite_at();
        if (!vk_ip_wanted()) return;
        const u32 t = s_eng_bound.rt[0];
        const vk_eng_obj* o = s_eng_bound.nrt == 1u ? vk_eng_get(t, VK_ENG_COLOR) : NULL;
        if (!s_ip.pending && o && o->gw == s_vk.width && o->gh == s_vk.height) s_ip.pending = t;
        return;
    }
    if (!on) { vk_up_finish_any(); return; }
    if (!s_up.pending) vk_up_composite_at();          /* (a second composite draw in a row: nothing) */
}
/* a released target the split names */
static void vk_up_forget(u32 handle)
{
    if (!handle) return;
    if (s_up.pending == handle) s_up.pending = 0;
    if (s_ip.pending == handle) s_ip.pending = 0;
    if (s_aat.done == handle) s_aat.done = 0;
    if (s_up.src == handle || s_up.hi == handle) s_up.src = s_up.hi = 0;
    for (u32 k = 0; k < 4u; k++) {
        if (s_up.tw[k].src == handle && s_up.tw[k].hi) {   /* the buffer went (the engine's table): its twin too */
            const u32 hi = s_up.tw[k].hi;
            s_up.tw[k].src = s_up.tw[k].hi = 0;
            vk_eng_release(NULL, hi);
        } else if (s_up.tw[k].hi == handle) {
            s_up.tw[k].src = s_up.tw[k].hi = 0;
        }
    }
    if (s_up.dsrc == handle) { s_up.dsrc = 0; s_up.dh_ok = 0; }
    if (s_up.cdepth == handle) s_up.cdepth = 0;
    if (s_up.ptex == handle) s_up.ptex = 0;
}

/* [up] PS3RECOMP_UP_JITTER=1 (test switch for the temporal upscalers, upscale.md
 * section 8 step 1; off by default -- alone it only makes the picture shimmer):
 * rsx_draw_backend.get_jitter. Halton(2,3) from index 1, in internal pixels in
 * [-0.5, 0.5), with FSR 2's phase count ceil(8 * (window / internal)^2) (8 at
 * native). Returned as a clip-space offset of a screen-size target: x 2*jx/rw,
 * y 2*jy/rh (Vulkan clip space: +y is down the picture). */
static float vk_up_halton(u32 i, u32 b)
{
    float f = 1.0f, r = 0.0f;
    while (i) { f /= (float)b; r += f * (float)(i % b); i /= b; }
    return r;
}
static int s_jit_env = -1;
static u32 s_jit_phases, s_jit_rw, s_jit_rh;
static int vk_up_jitter_env(void)
{
    if (s_jit_env < 0) { const char* e = getenv("PS3RECOMP_UP_JITTER");
                         s_jit_env = (e && *e == '1') || !s_wide.on || vk_live_wanted() || vk_postfx_aa() == VK_POSTFX_AA_SMAAT; }   /* FSR 2 / DLSS need it ([live] any time at 16:9), [smaat] at any shape */
    return s_jit_env;
}
static void vk_eng_get_jitter(void* user, u32 frame, float out[2])
{
    (void)user;
    out[0] = out[1] = 0.0f;
    if (s_aat.on) {
        /* [smaat] the four sample places of 4x MSAA (a rotated grid: each in its own quarter row and column),
         * in an order that puts consecutive frames far apart */
        static const float at4[4][2] = { { -0.125f, -0.375f }, { 0.125f, 0.375f }, { 0.375f, -0.125f }, { -0.375f, 0.125f } };
        static int ph = -1;                            /* PS3RECOMP_SMAAT_JITTER=0 | 8 (tests): none, Halton(2,3) x 8 */
        if (ph < 0) { const char* e = getenv("PS3RECOMP_SMAAT_JITTER"); ph = e && *e ? atoi(e) : 4; }
        const float w = (float)vk_res_px_x(s_res.gw ? s_res.gw : 1280u), h = (float)vk_res_px(s_res.gh ? s_res.gh : 720u);
        float x = 0.0f, y = 0.0f;
        if (ph == 4) { x = at4[frame & 3u][0]; y = at4[frame & 3u][1]; }
        else if (ph > 0) { x = vk_up_halton(frame % (u32)ph + 1u, 2u) - 0.5f; y = vk_up_halton(frame % (u32)ph + 1u, 3u) - 0.5f; }
        out[0] = 2.0f * x / w; out[1] = 2.0f * y / h;
        return;
    }
    if (!vk_live_jitter_on()) return;                  /* [live] FSR 2 / DLSS not running now */
    if (!s_jit_phases) {                               /* once: s_res / s_up are set at init */
        s_jit_rw = vk_res_px(s_res.gw ? s_res.gw : 1280u);
        s_jit_rh = vk_res_px(s_res.gh ? s_res.gh : 720u);
        const double k = s_up.on && s_jit_rw ? (double)s_up.w / (double)s_jit_rw : 1.0;
        u32 n = (u32)(8.0 * k * k);                    /* ffxFsr2GetJitterPhaseCount */
        s_jit_phases = n < 8u ? 8u : n > 64u ? 64u : n;
        VK_LOG("[up] jitter on (PS3RECOMP_UP_JITTER): Halton(2,3), %u phases, internal %ux%u\n",
               s_jit_phases, s_jit_rw, s_jit_rh);
    }
    if (!s_jit_rw || !s_jit_rh) return;
    const u32 i = frame % s_jit_phases + 1u;
    out[0] = 2.0f * (vk_up_halton(i, 2u) - 0.5f) / (float)s_jit_rw;
    out[1] = 2.0f * (vk_up_halton(i, 3u) - 0.5f) / (float)s_jit_rh;
}
