/*
 * ps3recomp - [drs] PS3_PC_DRS: the 3D scene's internal size follows the load, between a floor and the
 * player's own setting, so the GPU holds the frame target. The decision: pc_drs.c. Here: the GPU times,
 * the switch of size between two frames, and the things prepared ahead.
 *
 * Included once by rsx_vulkan_backend.c, after vk_upscale_live.inc (whose resize it uses).
 *
 *   - It runs on the upscaling split (vk_upscale.inc): the scene at the internal size, the chain up to the
 *     window at the game's composite, the HUD, subtitles and pause menu after it at the window's size. With
 *     no upscaler chosen the split is made for this alone and stays spatial (AA + FSR 1: no jitter).
 *     A wide picture (no split there) and MSAA (its twins are made on demand) keep the setting's size.
 *   - Prepared ahead: every screen-sized thing has one copy per ladder step. An engine target's images share
 *     one allocation the size of the largest (aliased: one step is in use at a time); its views, the engine's
 *     framebuffers, the upscale input, the light / SSAO framebuffers, the post chain's targets and sets and
 *     DLSS's features are made for every step when the thing is first made (or when the setting is applied).
 *   - A change is an index swap between two frames: the handles stay, the new step's images start from
 *     UNDEFINED after a barrier that waits for the old step's writes and reads (the same queue) and are
 *     cleared. Nothing is made, nothing waits.
 *   - GPU time: two timestamps around every command buffer of a frame, summed (the present's own blit and
 *     the wait for the display are not in it). Read when the frame's slot has completed.
 *   - Menus, motion comics, movies, loading screens have no composite: after half a second of those the
 *     setting's size comes back (they are drawn whole, at full size).
 */
#include "pc_drs.h"
#include "../../include/ps3emu/pc_bench.h"   /* pc_bench_gpu_ms */

#define VK_DRS_STEPS      4
#define VK_DRS_MAX_BANKED 512u              /* screen targets and their views */

#define VK_DRS_Q     64u                   /* timestamps a slot */
#define VK_DRS_IDLE  30u                   /* presents without a composite: a menu or a movie */

static struct {
    int       on;                          /* running this session */
    int       built;                       /* copies per step exist */
    int       cur;                         /* the step in use */
    int       dead;                        /* something could not be made: the size stays */
    int       ts_ok;                       /* the queue has timestamps */
    uint64_t  ts_mask;
    double    ns_per_tick;
    pc_drs    d;
    VkQueryPool pool[VK_FIF_MAX];
    struct { u32 n; int closed, bad, scene, q; } sl[VK_FIF_MAX];
    u32       last_comp, idle;
    u64       t_present;                   /* the last present, ns */
    double    interval_ms;
    double    last_gpu_ms;                 /* [debug] the last finished 3D frame's */
    double    target_ms, t_target;         /* the frame target and when it was read, ms */
    unsigned  changes;
    unsigned  pending;                     /* aliased targets found to carry their picture */
    unsigned  said_frames;                 /* 3D frames since the ladder was made: the layout line at 120 */
    VkDeviceSize bytes;                    /* the screen targets' memory, all steps */
} s_drs;

static int s_drs_bench;                    /* the benchmark runs (set between two frames): the frames are timed even without the
                                            * ladder, and the size stays the setting's */
static int vk_drs_timed(void) { return s_drs.on || (s_drs_bench && s_drs.ts_ok); }
static void vk_drs_ts_write(VkQueryPool p, u32 n) { pvkCmdWriteTimestamp(s_vk.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, p, n); }
/* a command buffer was opened */
static void vk_drs_ts_open(void)
{
    if (!vk_drs_timed()) return;
    const u32 s = s_fif_cur;
    if (s_drs.sl[s].n >= VK_DRS_Q - 2u) { s_drs.sl[s].bad = 1; return; }
    if (!s_drs.sl[s].n) pvkCmdResetQueryPool(s_vk.cmd, s_drs.pool[s], 0, VK_DRS_Q);
    if (s_drs.sl[s].n & 1u) return;        /* open already */
    vk_drs_ts_write(s_drs.pool[s], s_drs.sl[s].n++);
}
/* ... and is about to end */
static void vk_drs_ts_close(void)
{
    if (!vk_drs_timed()) return;
    const u32 s = s_fif_cur;
    if (s_drs.sl[s].n & 1u) vk_drs_ts_write(s_drs.pool[s], s_drs.sl[s].n++);
}
/* the frame's last command buffer goes now */
static void vk_drs_frame_close(void)
{
    if (!vk_drs_timed()) return;
    const u32 s = s_fif_cur;
    vk_drs_ts_close();
    s_drs.sl[s].closed = 1;
    s_drs.sl[s].scene = s_up.n_comp != s_drs.last_comp;
    s_drs.sl[s].q = (int)s_res.q;
}

static double vk_drs_now_ms(void) { return (double)ps3_ft_now() / 1e6; }

/* the player's frame cap, else the display's rate; with v-sync never above the display's */
static double vk_drs_target_ms(double now)
{
    if (s_drs.target_ms > 0.0 && now - s_drs.t_target < 2000.0) return s_drs.target_ms;
    double hz = 60.0;
    { const SDL_DisplayID di = s_vk.window ? SDL_GetDisplayForWindow(s_vk.window) : 0;
      const SDL_DisplayMode* dm = di ? SDL_GetCurrentDisplayMode(di) : NULL;
      if (dm && dm->refresh_rate >= 24.0f && dm->refresh_rate <= 500.0f) hz = dm->refresh_rate; }
    const char* e = getenv("PS3RECOMP_FPS_CAP");
    const double cap = e ? atof(e) : 0.0;
    double f = cap >= 20.0 && cap <= 500.0 ? cap : hz;
    if (s_present_fifo && f > hz) f = hz;
    s_drs.t_target = now;
    s_drs.target_ms = 1000.0 / f;
    return s_drs.target_ms;
}

/* the slot's work is complete (vk_batch_completed) */
static void vk_drs_collect(void)
{
    if (!s_drs.ts_ok) return;
    const u32 s = s_fif_cur;
    if (!s_drs.sl[s].closed) return;       /* a flush in the middle of the frame: more to come */
    const u32 n = s_drs.sl[s].n & ~1u;
    const int bad = s_drs.sl[s].bad, scene = s_drs.sl[s].scene, q = s_drs.sl[s].q;
    s_drs.sl[s].n = 0; s_drs.sl[s].closed = 0; s_drs.sl[s].bad = 0;
    if (bad || n < 2u) return;
    uint64_t ts[VK_DRS_Q];
    /* no WAIT_BIT: the slot's fence has been waited for, so they are there -- unless the frame could not be submitted (no
     * memory for it): then nothing ever writes them, and waiting for them here stopped the game for good */
    if (pvkGetQueryPoolResults(s_vk.device, s_drs.pool[s], 0, n, sizeof(uint64_t) * n, ts, sizeof(uint64_t),
                               VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    uint64_t ticks = 0;
    for (u32 i = 0; i + 1u < n; i += 2u) ticks += (ts[i + 1u] - ts[i]) & s_drs.ts_mask;
    pc_bench_gpu_ms((double)ticks * s_drs.ns_per_tick / 1e6);
    if (!s_drs.on || !scene || s_drs_bench) return;
    int rung = -1;
    for (int k = 0; k < s_drs.d.n; k++) if (s_drs.d.q[k] == q) rung = k;
    if (rung < 0) return;
    const double now = vk_drs_now_ms();
    s_drs.last_gpu_ms = (double)ticks * s_drs.ns_per_tick / 1e6;
    pc_drs_sample(&s_drs.d, (double)ticks * s_drs.ns_per_tick / 1e6, rung, vk_drs_target_ms(now),
                  s_drs.interval_ms, !s_present_fifo, now);
}

/* ---- the copies per step ---- */
typedef struct vk_drs_bank {
    VkDeviceMemory mem;                        /* the aliased allocation; 0 = each image has its own (or a view) */
    vk_image im[VK_DRS_STEPS], zv[VK_DRS_STEPS], sv[VK_DRS_STEPS];
    u8       carried;                          /* aliased, but found to carry its picture: needs its own memory */
    u32      id;                               /* this bank, for the background job */
    VkDeviceSize bytes, sb[VK_DRS_STEPS];      /* all of it; each step's own (0 = on the shared allocation) */
    u32      w[VK_DRS_STEPS], h[VK_DRS_STEPS], serial[VK_DRS_STEPS];
} vk_drs_bank;
static vk_drs_bank* s_dbank[VK_ENG_MAX_OBJ];
static u32 s_dlist[VK_DRS_MAX_BANKED], s_dlist_n;
static struct {                                /* the passes' own, per step */
    vk_image      lo[VK_DRS_STEPS];            /* the upscaler's input (s_up.lo) */
    VkFramebuffer light_fb[VK_DRS_STEPS], ssao_fb3[VK_DRS_STEPS], lfx_fb[VK_DRS_STEPS][3];
    vk_image      lfx_hd[VK_DRS_STEPS], lfx_a[VK_DRS_STEPS], lfx_b[VK_DRS_STEPS];
    u32           lfx_w[VK_DRS_STEPS], lfx_h[VK_DRS_STEPS];
} s_dpass;

static u32 vk_drs_px(u32 guest, u32 q) { return (guest * q + 6u) / 12u; }

/* old -> new, whole image to whole image (GENERAL both) */
static void vk_drs_blit(const vk_image* src, const vk_image* dst, int depth)
{
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    pvkGetPhysicalDeviceFormatProperties(s_vk.phys, dst->fmt, &fp);
    const VkFormatFeatureFlags bl = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if (depth && (fp.optimalTilingFeatures & bl) != bl) return;
    VkImageBlit x;
    memset(&x, 0, sizeof x);
    x.srcSubresource.aspectMask = dst->aspect; x.srcSubresource.layerCount = 1;
    x.dstSubresource = x.srcSubresource;
    x.srcOffsets[1].x = (int32_t)src->w; x.srcOffsets[1].y = (int32_t)src->h; x.srcOffsets[1].z = 1;
    x.dstOffsets[1].x = (int32_t)dst->w; x.dstOffsets[1].y = (int32_t)dst->h; x.dstOffsets[1].z = 1;
    pvkCmdBlitImage(s_vk.cmd, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &x,
                    depth ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
}

/* The shapes found to carry their picture across frames: every later target of one gets its own memory per step
 * from the start. s_drs.pending = aliased targets still waiting for theirs (no step change meanwhile). */
#define VK_DRS_SHAPES 64
static pc_drs_shape s_dshape[VK_DRS_SHAPES];
static u32 s_dshape_n;
static int s_dshape_dirty, s_dshape_loaded;
int ps3_hud_world_running(void);                /* rsx_draw_engine.c */
static void vk_drs_marks_load(void)
{
    if (s_dshape_loaded || !s_sc.dir[0]) return;
    s_dshape_loaded = 1;
    char path[VK_SC_PATH], text[4096];
    if (vk_sc_join(path, sizeof path, s_sc.dir, "drs_marks.txt")) return;
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1u, f);
    fclose(f);
    text[n] = 0;
    s_dshape_n = (u32)pc_drs_marks_parse(text, s_dshape, VK_DRS_SHAPES);
}
/* never in a drawn frame: a menu, a pause, a setting's change, the end */
static void vk_drs_marks_save(void)
{
    if (!s_dshape_dirty || !s_sc.dir[0]) return;
    s_dshape_dirty = 0;
    char path[VK_SC_PATH], text[4096];
    const int n = pc_drs_marks_print(text, (int)sizeof text, s_dshape, (int)s_dshape_n);
    if (!n || vk_sc_join(path, sizeof path, s_sc.dir, "drs_marks.txt")) return;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(text, 1, (size_t)n, f);
    fclose(f);
}
static int vk_drs_shape_carried(u32 gw, u32 gh, VkFormat fmt)
{
    for (u32 i = 0; i < s_dshape_n; i++)
        if (s_dshape[i].gw == gw && s_dshape[i].gh == gh && s_dshape[i].fmt == (u32)fmt) return 1;
    return 0;
}
/* 1 = this target gets its own memory per step */
static int vk_drs_is_separate(u32 gw, u32 gh, VkFormat fmt)
{
    const int screen = pc_drs_screen(gw, gh, s_vk.width, s_vk.height);
    const int known = pc_drs_builtin(gw, gh, fmt == VK_FORMAT_R8G8B8A8_UNORM) || vk_drs_shape_carried(gw, gh, fmt);
    return pc_drs_separate(vk_vram_device_local_mb(), screen, known);
}
static void vk_drs_carried(u32 hd)
{
    vk_drs_bank* b = s_dbank[hd];
    if (!b || !b->mem || b->carried) return;       /* not aliased: carried over as it is */
    if (s_eobj[hd].tag == VK_TAG_PASS) return;     /* (a pass writes its output whole, first) */
    b->carried = 1;
    s_drs.pending++;
    const vk_eng_obj* o = &s_eobj[hd];
    if (s_dshape_n < VK_DRS_SHAPES && !vk_drs_shape_carried(o->gw, o->gh, o->im.fmt)) {
        s_dshape[s_dshape_n].gw = o->gw; s_dshape[s_dshape_n].gh = o->gh; s_dshape[s_dshape_n].fmt = (u32)o->im.fmt;
        s_dshape[s_dshape_n++].usage = (u32)o->im.usage;
        s_dshape_dirty = 1;
        VK_LOG("[drs] a %ux%u %s target carries its picture across frames: its own memory per step is being made; "
               "the size holds until then\n", o->gw, o->gh,
               o->kind == VK_ENG_DEPTH ? "depth" : "colour");
    }
}
/* the image's size at the largest step (colour reduce, the light tiles: sized once) */
static void vk_drs_full_size(const vk_eng_obj* o, u32* w, u32* h)
{
    if (s_drs_on && o->scaled == 1) { *w = vk_drs_px(o->gw, (u32)s_drs.d.q[0]); *h = vk_drs_px(o->gh, (u32)s_drs.d.q[0]); }
}
static void vk_drs_full_guest(u32 gw, u32 gh, u32* w, u32* h)
{
    if (s_drs_on) { *w = vk_drs_px(gw, (u32)s_drs.d.q[0]); *h = vk_drs_px(gh, (u32)s_drs.d.q[0]); }
}

/* A released target's copies are kept and given to the next target of the same shape (the game releases and
 * makes targets during play: that must not cost four creations each time) */
#define VK_DRS_KEPT 32
static struct { u32 gw, gh; VkFormat fmt; VkImageUsageFlags usage; vk_drs_bank* b; } s_dkept[VK_DRS_KEPT];
static u32 s_dkept_n;
static void vk_drs_bank_free(vk_drs_bank* b)
{
    s_drs.bytes -= b->bytes < s_drs.bytes ? b->bytes : s_drs.bytes;
    if (b->mem)                                    /* freed with the last image bound to it */
        for (int k = VK_DRS_STEPS - 1; k >= 0; k--)
            if (b->im[k].img) { b->im[k].mem = b->mem; b->mem = VK_NULL_HANDLE; break; }
    for (int k = 0; k < VK_DRS_STEPS; k++) {
        if (b->zv[k].view) vk_destroy_image(&b->zv[k]);
        if (b->sv[k].view) vk_destroy_image(&b->sv[k]);
        if (b->im[k].img || b->im[k].view) vk_destroy_image(&b->im[k]);
    }
    free(b);
}

/* The per-call depth snapshots (a new R32F texture each time): their own reserve, per shape and step, so that a
 * step change finds them made. Sized from the most the game has held at once (high) plus VK_DRS_SNAP_MARGIN,
 * filled outside drawn frames (vk_drs_snap_refill); in a drawn frame one is made only when none of the size is
 * free. Oldest out when the list is full. vk_image.alias = 2 + the shape. */
#define VK_DRS_SNAPS        96
#define VK_DRS_SNAP_KEYS    8
#define VK_DRS_SNAP_MARGIN  2
static struct { u32 gw, gh; VkImageUsageFlags usage; int live, high; } s_dskey[VK_DRS_SNAP_KEYS];
static u32 s_dskey_n;
static vk_image s_dsnap[VK_DRS_SNAPS];                 /* oldest first */
static u32 s_dsnap_n;
static void vk_drs_snap_remove(u32 i)
{
    memmove(&s_dsnap[i], &s_dsnap[i + 1u], (s_dsnap_n - i - 1u) * sizeof s_dsnap[0]);
    s_dsnap_n--;
}
static void vk_drs_snap_add(const vk_image* im)
{
    if (s_dsnap_n >= VK_DRS_SNAPS) { vk_destroy_image_real(&s_dsnap[0]); vk_drs_snap_remove(0); }
    s_dsnap[s_dsnap_n++] = *im;
}
static int vk_drs_snap_new(u32 w, u32 h, u32 key)
{
    vk_image im;
    memset(&im, 0, sizeof im);
    if (vk_create_image(&im, VK_FORMAT_R32_SFLOAT, w, h, s_dskey[key].usage, VK_IMAGE_ASPECT_COLOR_BIT)) {
        vk_destroy_image(&im); return -1;
    }
    im.alias = (u8)(2u + key);
    vk_drs_snap_add(&im);
    return 0;
}
static u32 vk_drs_snap_stock(u32 w, u32 h, u32 key)
{
    u32 n = 0;
    for (u32 i = 0; i < s_dsnap_n; i++) n += s_dsnap[i].w == w && s_dsnap[i].h == h && s_dsnap[i].alias == 2u + key;
    return n;
}
/* every step holds high + margin of every shape (the step in use: less what is out) */
static void vk_drs_snap_refill(void)
{
    if (!s_drs.on || s_drs.dead) return;
    for (u32 key = 0; key < s_dskey_n; key++)
        for (int k = 0; k < s_drs.d.n; k++) {
            const u32 w = vk_drs_px(s_dskey[key].gw, (u32)s_drs.d.q[k]), h = vk_drs_px(s_dskey[key].gh, (u32)s_drs.d.q[k]);
            const int want = s_dskey[key].high + VK_DRS_SNAP_MARGIN - (k == s_drs.cur ? s_dskey[key].live : 0);
            while ((int)vk_drs_snap_stock(w, h, key) < want && s_dsnap_n < VK_DRS_SNAPS)
                if (vk_drs_snap_new(w, h, key)) return;
        }
}
static int vk_drs_snap_image(vk_image* im, u32 gw, u32 gh, u32 w, u32 h, int scaled, VkImageUsageFlags usage)
{
    const VkFormat f = VK_FORMAT_R32_SFLOAT;
    u32 key = 0;
    while (key < s_dskey_n && !(s_dskey[key].gw == gw && s_dskey[key].gh == gh && s_dskey[key].usage == usage)) key++;
    if (!s_drs.on || s_drs.dead || !scaled || key >= VK_DRS_SNAP_KEYS)
        return vk_create_image(im, f, w, h, usage, VK_IMAGE_ASPECT_COLOR_BIT);
    if (key == s_dskey_n) {
        s_dskey[key].gw = gw; s_dskey[key].gh = gh; s_dskey[key].usage = usage;
        s_dskey[key].live = s_dskey[key].high = 0;
        s_dskey_n++;
    }
    if (++s_dskey[key].live > s_dskey[key].high) s_dskey[key].high = s_dskey[key].live;
    for (u32 i = 0; i < s_dsnap_n; i++)
        if (s_dsnap[i].w == w && s_dsnap[i].h == h && s_dsnap[i].alias == 2u + key) {
            *im = s_dsnap[i];
            vk_drs_snap_remove(i);
            return 0;
        }
    /* none free: one now, and one for each other step that has none */
    for (int k = 0; k < s_drs.d.n; k++) {
        const u32 wk = vk_drs_px(gw, (u32)s_drs.d.q[k]), hk = vk_drs_px(gh, (u32)s_drs.d.q[k]);
        if (k != s_drs.cur && !vk_drs_snap_stock(wk, hk, key)) (void)vk_drs_snap_new(wk, hk, key);
    }
    if (vk_create_image(im, f, w, h, usage, VK_IMAGE_ASPECT_COLOR_BIT)) return -1;
    im->alias = (u8)(2u + key);
    return 0;
}
/* vk_destroy_image_now: a reserve image comes back (the GPU is done with it) */
static int vk_drs_snap_park(vk_image* im)
{
    const u32 key = (u32)im->alias - 2u;
    if (key < s_dskey_n && s_dskey[key].live > 0) s_dskey[key].live--;
    if (!s_drs.on) return 0;
    vk_drs_snap_add(im);
    memset(im, 0, sizeof *im);
    return 1;
}

/* the object shows step k's images (the fields alone) */
static void vk_drs_obj_fields(u32 i, int k)
{
    const vk_drs_bank* b = s_dbank[i];
    vk_eng_obj* o = &s_eobj[i];
    if (o->kind == VK_ENG_VIEW) o->im.view = b->im[k].view;
    else { o->im = b->im[k]; o->zv = b->zv[k]; o->sv = b->sv[k]; o->serial = b->serial[k]; }
    o->w = b->w[k]; o->h = b->h[k];
}
/* every banked object and s_res show step k (for making things; a change goes through vk_drs_apply) */
static void vk_drs_fields(int k)
{
    for (u32 n = 0; n < s_dlist_n; n++) vk_drs_obj_fields(s_dlist[n], k);
    s_drs.cur = k;
    s_res.q = (u32)s_drs.d.q[k]; s_res.s = (float)s_res.q / 12.0f;
    s_res.xn = s_res.q; s_res.xd = 12u; s_res.sx = s_res.s;      /* (never wide here) */
}

static int s_dfresh;                           /* the bank list_add gets was created for this target just now */
static void vk_drs_list_add(u32 i, vk_drs_bank* b)
{
    s_dbank[i] = b; s_dlist[s_dlist_n++] = i;
    if (s_eobj[i].kind != VK_ENG_VIEW)             /* (hitch20) the next start makes as many ahead */
        vk_ia_bank_note(b->im[0].fmt, s_eobj[i].gw, s_eobj[i].gh, b->im[0].usage, b->im[0].aspect, 1, s_dfresh);
}

static void vk_drs_depth_views(vk_drs_bank* b, int k)
{
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = b->im[k].img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = s_vk.depth_format,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 } };
    if (pvkCreateImageView(s_vk.device, &vci, NULL, &b->zv[k].view) != VK_SUCCESS) b->zv[k].view = VK_NULL_HANDLE;
    if (b->zv[k].view && (VK_DS_ASPECT & VK_IMAGE_ASPECT_STENCIL_BIT)) {
        vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        if (pvkCreateImageView(s_vk.device, &vci, NULL, &b->sv[k].view) != VK_SUCCESS) b->sv[k].view = VK_NULL_HANDLE;
    }
}

/* One image per step for a target. Shared (see pc_drs.h) = one allocation for all steps where the driver
 * allows it, else each on its own. vk_drs_build records nothing and touches no engine state: the background
 * thread runs it too. */
typedef struct {
    u32 gw, gh;
    VkFormat fmt;
    VkImageUsageFlags usage;
    VkImageAspectFlags aspect;
    int depth, separate, n;
    u32 q[VK_DRS_STEPS];
} vk_drs_spec;
static vk_drs_spec vk_drs_spec_of(const vk_eng_obj* o, int separate)
{
    vk_drs_spec sp = { .gw = o->gw, .gh = o->gh, .fmt = o->im.fmt, .usage = o->im.usage, .aspect = o->im.aspect,
                       .depth = o->kind == VK_ENG_DEPTH, .separate = separate, .n = s_drs.d.n };
    for (int k = 0; k < s_drs.d.n; k++) sp.q[k] = (u32)s_drs.d.q[k];
    return sp;
}
static void vk_drs_bank_discard(vk_drs_bank* b)        /* never used by the GPU */
{
    for (int k = 0; k < VK_DRS_STEPS; k++) {
        vk_destroy_image_real(&b->zv[k]); vk_destroy_image_real(&b->sv[k]); vk_destroy_image_real(&b->im[k]);
    }
    if (b->mem) pvkFreeMemory(s_vk.device, b->mem, NULL);
    free(b);
}
static vk_drs_bank* vk_drs_build(const vk_drs_spec* sp)
{
    vk_drs_bank* b = (vk_drs_bank*)calloc(1, sizeof *b);
    if (!b) return NULL;
    VkMemoryRequirements req[VK_DRS_STEPS];
    VkDeviceSize size = 0;
    u32 bits = ~0u;
    int ok = 1;
    for (int k = 0; k < sp->n && ok; k++) {
        vk_image* m = &b->im[k];
        const u32 w = vk_drs_px(sp->gw, sp->q[k]), h = vk_drs_px(sp->gh, sp->q[k]);
        VkImageCreateInfo ici = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = sp->fmt, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = sp->usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
        ok = w && h && pvkCreateImage(s_vk.device, &ici, NULL, &m->img) == VK_SUCCESS;
        if (!ok) break;
        pvkGetImageMemoryRequirements(s_vk.device, m->img, &req[k]);
        if (req[k].size > size) size = req[k].size;         /* offset 0: every alignment holds */
        bits &= req[k].memoryTypeBits;
        m->fmt = sp->fmt; m->w = w; m->h = h; m->levels = 1; m->usage = sp->usage; m->aspect = sp->aspect; m->alias = 1;
        b->w[k] = w; b->h[k] = h;
    }
    u32 type = 0;
    if (ok && !sp->separate && bits && !vk_find_memory_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type)) {
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = size, .memoryTypeIndex = type };
        if (pvkAllocateMemory(s_vk.device, &mai, NULL, &b->mem) != VK_SUCCESS) b->mem = VK_NULL_HANDLE;
        else b->bytes = size;
    }
    for (int k = 0; k < sp->n && ok; k++) {
        vk_image* m = &b->im[k];
        VkDeviceMemory mem = b->mem;
        if (!mem) {
            VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req[k].size };
            ok = !vk_find_memory_type(req[k].memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mai.memoryTypeIndex) &&
                 pvkAllocateMemory(s_vk.device, &mai, NULL, &m->mem) == VK_SUCCESS;
            mem = m->mem;
            if (ok) { b->sb[k] = req[k].size; b->bytes += req[k].size; }
        }
        ok = ok && pvkBindImageMemory(s_vk.device, m->img, mem, 0) == VK_SUCCESS;
        if (!ok) break;
        VkImageViewCreateInfo vci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = m->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = sp->fmt, .subresourceRange = { sp->aspect, 0, 1, 0, 1 } };
        ok = pvkCreateImageView(s_vk.device, &vci, NULL, &m->view) == VK_SUCCESS;
        if (ok && sp->depth && s_ropt.zdirect) vk_drs_depth_views(b, k);
    }
    if (!ok) { vk_drs_bank_discard(b); return NULL; }
    return b;
}
/* The bank replaces the object's one image (`copy`: its picture goes into the step in use). Frame boundary. */
static u32 s_dids;
static void vk_drs_attach(u32 i, vk_drs_bank* b, int copy)
{
    vk_eng_obj* o = &s_eobj[i];
    const int cur = s_drs.cur;
    b->id = ++s_dids;
    for (int k = 0; k < s_drs.d.n; k++) b->serial[k] = ++s_ropt.serial;
    s_drs.bytes += b->bytes;
    if (copy && !vk_begin()) {
        vk_barrier_all();
        vk_barrier_image(b->im[cur].img, o->im.aspect, VK_IMAGE_LAYOUT_UNDEFINED);
        vk_drs_blit(&o->im, &b->im[cur], o->kind == VK_ENG_DEPTH);
        vk_barrier_all();
    }
    if (o->zv.view) vk_destroy_image(&o->zv);
    if (o->sv.view) vk_destroy_image(&o->sv);
    vk_destroy_image(&o->im);
    vk_drs_list_add(i, b);
    vk_drs_obj_fields(i, cur);
    __atomic_fetch_add(&s_eobj_sg[i], 1u, __ATOMIC_RELEASE);
}
static void vk_drs_obj_make(u32 i, int copy)
{
    if (!s_drs.on || s_drs.dead) return;
    vk_eng_obj* o = &s_eobj[i];
    if (s_dbank[i] || (o->kind != VK_ENG_COLOR && o->kind != VK_ENG_DEPTH) || o->scaled != 1 || !o->im.img) return;
    if (s_dlist_n >= VK_DRS_MAX_BANKED) { s_drs.dead = 1; VK_LOG("[drs] too many screen targets: the size stays\n"); return; }
    const int depth = o->kind == VK_ENG_DEPTH;
    for (u32 n = 0; n < s_dkept_n; n++)                    /* a released one of this shape */
        if (s_dkept[n].gw == o->gw && s_dkept[n].gh == o->gh && s_dkept[n].fmt == o->im.fmt && s_dkept[n].usage == o->im.usage &&
            !(s_dkept[n].b->mem && vk_drs_is_separate(o->gw, o->gh, o->im.fmt))) {
            vk_drs_bank* kb = s_dkept[n].b;
            s_dkept[n] = s_dkept[--s_dkept_n];
            for (int k = 0; k < s_drs.d.n; k++) kb->serial[k] = ++s_ropt.serial;
            s_drs_seen[i] = s_drs_frame;
            if (copy && !vk_begin()) {
                vk_barrier_all();
                vk_barrier_image(kb->im[s_drs.cur].img, o->im.aspect, VK_IMAGE_LAYOUT_UNDEFINED);
                vk_drs_blit(&o->im, &kb->im[s_drs.cur], o->kind == VK_ENG_DEPTH);
                vk_barrier_all();
            }
            if (o->zv.view) vk_destroy_image(&o->zv);
            if (o->sv.view) vk_destroy_image(&o->sv);
            vk_destroy_image(&o->im);
            vk_drs_list_add(i, kb);
            vk_drs_obj_fields(i, s_drs.cur);
            return;
        }
    s_drs_seen[i] = s_drs_frame;                   /* (new: cleared this frame) */
    const vk_drs_spec sp = vk_drs_spec_of(o, vk_drs_is_separate(o->gw, o->gh, o->im.fmt));
    vk_drs_bank* b = vk_drs_build(&sp);
    if (!b) {
        s_drs.dead = 1;
        VK_LOG("[drs] no video memory for the other sizes: the size stays\n");
        return;
    }
    s_dfresh = 1;
    vk_drs_attach(i, b, copy);
    s_dfresh = 0;
}
/* (hitch20) A new target whose images are there already: a released one's of its shape, or made ahead while the title ran
 * (vk_img_ahead.inc). It takes them and needs no image of its own first. Its guest size and `scaled` are set, nothing
 * else is; 0 = none, the target is made as before (PS3_VK_TARGETS_AHEAD=0: always). */
static int vk_drs_obj_ready(u32 i, int depth, VkFormat fmt, VkImageUsageFlags usage)
{
    vk_eng_obj* o = &s_eobj[i];
    if (!s_drs.on || s_drs.dead || s_ia.on <= 0 || o->scaled != 1 || s_dbank[i] || s_dlist_n >= VK_DRS_MAX_BANKED) return 0;
    const int sep = vk_drs_is_separate(o->gw, o->gh, fmt);
    vk_drs_bank* b = NULL;
    for (u32 n = 0; n < s_dkept_n && !b; n++)
        if (s_dkept[n].gw == o->gw && s_dkept[n].gh == o->gh && s_dkept[n].fmt == fmt && s_dkept[n].usage == usage &&
            !(s_dkept[n].b->mem && sep)) {
            b = s_dkept[n].b;
            s_dkept[n] = s_dkept[--s_dkept_n];
        }
    if (!b) {
        b = vk_ia_bank_take(fmt, o->gw, o->gh, usage, depth ? VK_DS_ASPECT : VK_IMAGE_ASPECT_COLOR_BIT, (u32)s_drs.d.n, s_drs.d.q);
        if (b && b->mem && sep) { vk_drs_bank_discard(b); b = NULL; }     /* found to carry its picture since */
        if (!b) return 0;
        b->id = ++s_dids;
        s_drs.bytes += b->bytes;
    }
    for (int k = 0; k < s_drs.d.n; k++) b->serial[k] = ++s_ropt.serial;
    s_drs_seen[i] = s_drs_frame;                   /* (new: cleared this frame) */
    o->kind = depth ? VK_ENG_DEPTH : VK_ENG_COLOR;
    vk_drs_list_add(i, b);
    vk_drs_obj_fields(i, s_drs.cur);
    __atomic_fetch_add(&s_eobj_sg[i], 1u, __ATOMIC_RELEASE);
    return 1;
}
/* a sampling view of a banked surface: its views of every step */
static void vk_drs_view_make(u32 i)
{
    if (!s_drs.on || s_dbank[i] || s_eobj[i].kind != VK_ENG_VIEW) return;
    vk_eng_obj* v = &s_eobj[i];
    const u32 su = v->surface;
    if (!su || su >= VK_ENG_MAX_OBJ || !s_dbank[su] || s_dlist_n >= VK_DRS_MAX_BANKED) return;
    vk_drs_bank* b = (vk_drs_bank*)calloc(1, sizeof *b);
    if (!b) return;
    for (int k = 0; k < s_drs.d.n; k++) {
        if (vk_eng_make_view(s_dbank[su]->im[k].img, s_eobj[su].fmt, 1, 1, vk_remap(v->remap, v->rsx_fmt), &b->im[k].view))
            b->im[k].view = VK_NULL_HANDLE;
        b->w[k] = s_dbank[su]->w[k]; b->h[k] = s_dbank[su]->h[k];
    }
    vk_destroy_image(&v->im);
    vk_drs_list_add(i, b);
    vk_drs_obj_fields(i, s_drs.cur);
}
/* The object is released: its copies are kept for the next one of its shape, or go. o->im / zv / sv are emptied
 * (the release's own destroys find nothing). */
static void vk_drs_list_remove(u32 i)
{
    const vk_drs_bank* b = s_dbank[i];
    if (b && s_eobj[i].kind != VK_ENG_VIEW)        /* (hitch20) */
        vk_ia_bank_note(b->im[0].fmt, s_eobj[i].gw, s_eobj[i].gh, b->im[0].usage, b->im[0].aspect, -1, 0);
    s_dbank[i] = NULL;
    for (u32 n = 0; n < s_dlist_n; n++) if (s_dlist[n] == i) { s_dlist[n] = s_dlist[--s_dlist_n]; break; }
}
static void vk_drs_obj_drop(u32 i)
{
    vk_drs_bank* b = i < VK_ENG_MAX_OBJ ? s_dbank[i] : NULL;
    if (!b) return;
    vk_eng_obj* o = &s_eobj[i];
    vk_drs_list_remove(i);
    s_eobj_gen++;
    if (b->carried) { b->carried = 0; if (s_drs.pending) s_drs.pending--; }
    if (o->kind != VK_ENG_VIEW && s_dkept_n < VK_DRS_KEPT) {
        s_dkept[s_dkept_n].gw = o->gw; s_dkept[s_dkept_n].gh = o->gh;
        s_dkept[s_dkept_n].fmt = o->im.fmt; s_dkept[s_dkept_n].usage = o->im.usage;
        s_dkept[s_dkept_n++].b = b;
    } else
        vk_drs_bank_free(b);
    memset(&o->im, 0, sizeof o->im); memset(&o->zv, 0, sizeof o->zv); memset(&o->sv, 0, sizeof o->sv);
}
/* the ladder goes: the step in use stays as the object's plain image (it keeps the allocation) */
static void vk_drs_obj_keep(u32 i)
{
    vk_drs_bank* b = s_dbank[i];
    const int cur = s_drs.cur;
    vk_drs_list_remove(i);
    if (b->carried && s_drs.pending) s_drs.pending--;
    if (b->mem) { s_eobj[i].im.mem = b->mem; b->mem = VK_NULL_HANDLE; }
    memset(&b->im[cur], 0, sizeof b->im[cur]); memset(&b->zv[cur], 0, sizeof b->zv[cur]);
    memset(&b->sv[cur], 0, sizeof b->sv[cur]);
    vk_drs_bank_free(b);
}

/* A shared target found to carry its picture gets its own images: made one at a time on a background thread
 * (creating and binding take no queue), swapped in at a frame boundary. The picture of the step in use is
 * blitted across; no step change happens while one waits (pc_drs_want). */
static struct {
    int          state;                        /* 0 idle, 1 the thread's, 2 made (or failed) */
    int          thread;                       /* 1 = running */
    vk_drs_spec  spec;
    vk_drs_bank* b;
    u32          obj, old_id;
} s_djob;
static void vk_drs_nap(void)
{
#ifdef _WIN32
    Sleep(5);
#else
    usleep(5000);
#endif
}
#ifdef _WIN32
static DWORD WINAPI vk_drs_job_main(LPVOID u)
#else
static void* vk_drs_job_main(void* u)
#endif
{
    (void)u;
    for (;;) {
        if (__atomic_load_n(&s_djob.state, __ATOMIC_ACQUIRE) == 1) {
            s_djob.b = vk_drs_build(&s_djob.spec);
            __atomic_store_n(&s_djob.state, 2, __ATOMIC_RELEASE);
        } else
            vk_drs_nap();
    }
    return 0;
}
static void vk_drs_job_thread(void)             /* started with the ladder (a setting's change), once */
{
    if (s_djob.thread) return;
#ifdef _WIN32
    HANDLE t = CreateThread(NULL, 0, vk_drs_job_main, NULL, 0, NULL);
    if (!t) return;
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);
#else
    pthread_t t;
    if (pthread_create(&t, NULL, vk_drs_job_main, NULL) != 0) return;
    pthread_detach(t);
#endif
    s_djob.thread = 1;
}
/* the job's result goes unused (the ladder changes, or ends) */
static void vk_drs_job_cancel(void)
{
    while (__atomic_load_n(&s_djob.state, __ATOMIC_ACQUIRE) == 1) vk_drs_nap();
    if (s_djob.state == 2 && s_djob.b) vk_drs_bank_discard(s_djob.b);
    s_djob.b = NULL;
    __atomic_store_n(&s_djob.state, 0, __ATOMIC_RELEASE);
}
/* the new bank takes the waiting one's place (frame boundary) */
static void vk_drs_swap(u32 i, vk_drs_bank* b)
{
    vk_drs_obj_keep(i);                        /* the current image stays, on the shared memory */
    vk_drs_attach(i, b, 1);                    /* copied from it, the old one retired */
    for (u32 v = 1; v < VK_ENG_MAX_OBJ; v++)
        if (s_eobj[v].kind == VK_ENG_VIEW && s_eobj[v].surface == i) { vk_drs_obj_drop(v); vk_drs_view_make(v); }
    vk_eng_drop_framebuffers();
    s_eobj_gen++; s_vkill++; s_fdt.valid = 0; vk_bb_forget(); VK_FD_BUMP(1);
}
static int vk_drs_waiting(u32 i) { return s_dbank[i] && s_dbank[i]->carried; }
/* no video memory: the smallest step goes (for every target), rather than sharing a marked one */
static int vk_drs_trim(void)
{
    const int k = s_drs.d.n - 1;
    if (k < 2 || s_drs.cur >= k || __atomic_load_n(&s_djob.state, __ATOMIC_ACQUIRE)) return 0;
    vk_drs_bank* all[VK_DRS_KEPT + VK_DRS_MAX_BANKED];
    u32 n = 0;
    for (u32 m = 0; m < s_dlist_n; m++) all[n++] = s_dbank[s_dlist[m]];
    for (u32 m = 0; m < s_dkept_n; m++) all[n++] = s_dkept[m].b;
    vk_eng_drop_framebuffers();
    for (u32 m = 0; m < n; m++) {
        vk_drs_bank* b = all[m];
        if (b->zv[k].view) vk_destroy_image(&b->zv[k]);
        if (b->sv[k].view) vk_destroy_image(&b->sv[k]);
        if (b->im[k].img || b->im[k].view) vk_destroy_image(&b->im[k]);
        s_drs.bytes -= b->sb[k] < s_drs.bytes ? b->sb[k] : s_drs.bytes;
        b->bytes -= b->sb[k] < b->bytes ? b->sb[k] : b->bytes;
        b->sb[k] = 0;
    }
    s_drs.d.n = k; s_ia.nobank = 1;            /* (hitch20) what is made ahead has the step still */
    if (s_drs.d.at >= k) s_drs.d.at = k - 1;
    VK_LOG("[drs] video memory: the smallest step goes (%d left, %u MB)\n", k, (u32)(s_drs.bytes >> 20));
    return 1;
}
/* between two frames: take what the thread made, hand it the next one */
static void vk_drs_job_step(void)
{
    if (s_drs.dead) return;
    if (__atomic_load_n(&s_djob.state, __ATOMIC_ACQUIRE) == 2) {
        vk_drs_bank* b = s_djob.b;
        const u32 i = s_djob.obj;
        s_djob.b = NULL;
        __atomic_store_n(&s_djob.state, 0, __ATOMIC_RELEASE);
        if (vk_drs_waiting(i) && s_dbank[i]->id == s_djob.old_id) {
            if (b) vk_drs_swap(i, b);
            else if (!vk_drs_trim()) {
                s_drs.dead = 1;
                VK_LOG("[drs] no video memory for a target's own images: the size stays\n");
            }
        } else if (b)
            vk_drs_bank_discard(b);             /* (released meanwhile) */
        return;
    }
    if (!s_drs.pending || !s_djob.thread || s_djob.state) return;
    for (u32 m = 0; m < s_dlist_n; m++) {
        const u32 i = s_dlist[m];
        if (!vk_drs_waiting(i)) continue;
        s_djob.obj = i;
        s_djob.old_id = s_dbank[i]->id;
        s_djob.spec = vk_drs_spec_of(&s_eobj[i], 1);
        __atomic_store_n(&s_djob.state, 1, __ATOMIC_RELEASE);
        return;
    }
}
/* all of them now, on this thread: a setting's change, or no background thread */
static void vk_drs_convert_now(void)
{
    if (!s_drs.on) return;
    vk_drs_job_cancel();
    for (u32 i = 1; i < VK_ENG_MAX_OBJ && s_drs.pending && !s_drs.dead; i++) {
        if (!vk_drs_waiting(i)) continue;
        const vk_drs_spec sp = vk_drs_spec_of(&s_eobj[i], 1);
        vk_drs_bank* b = vk_drs_build(&sp);
        if (b) vk_drs_swap(i, b);
        else s_drs.dead = 1;
    }
}

/* ---- framebuffers: every step's, when a combination is first seen ---- */
static int vk_drs_step(void) { return s_drs.on ? s_drs.cur : 0; }
static VkFramebuffer vk_drs_framebuffer(VkRenderPass rp, const u32* rt, u32 n, VkImageView dview, u32 dkey, u32 w, u32 h,
                                        const u32* key)
{
    const int cur = s_drs.cur;
    const int own_depth = dkey < VK_ENG_MAX_OBJ && s_dbank[dkey] && s_eobj[dkey].im.view == dview;
    VkFramebuffer ret = VK_NULL_HANDLE;
    for (int k = 0; k < s_drs.d.n && s_e2.fb_count < VK_ENG_FB_CACHE; k++) {
        VkImageView views[RSX_BE_MAX_COLOR_TARGETS + 1];
        u32 wk = w, hk = h;
        for (u32 i = 0; i <= n; i++) {
            const u32 hd = i < n ? rt[i] : (own_depth ? dkey : 0u);
            const vk_drs_bank* b = hd && hd < VK_ENG_MAX_OBJ ? s_dbank[hd] : NULL;
            views[i] = b ? b->im[k].view : i < n ? s_eobj[hd].im.view : dview;
            if (b && b->w[cur] == w) wk = b->w[k];
            if (b && b->h[cur] == h) hk = b->h[k];
        }
        VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                        .renderPass = rp, .attachmentCount = n + 1, .pAttachments = views,
                                        .width = wk, .height = hk, .layers = 1 };
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (pvkCreateFramebuffer(s_vk.device, &fci, NULL, &fb) != VK_SUCCESS) continue;
        memcpy(s_e2.fb[s_e2.fb_count].key, key, sizeof s_e2.fb[0].key);
        s_e2.fb[s_e2.fb_count].key[RSX_BE_MAX_COLOR_TARGETS] = dkey ^ ((u32)k << 24);
        s_e2.fb[s_e2.fb_count++].fb = fb;
        if (k == cur) ret = fb;
    }
    return ret;
}

/* the scratch depth is one image for all steps */
static void vk_drs_scratch_size(u32* w, u32* h)
{
    const u32 q = s_res.q, q0 = (u32)s_drs.d.q[0];
    if (q && q < q0) { *w = (*w * q0 + q - 1u) / q; *h = (*h * q0 + q - 1u) / q; }
}

/* ---- the light and SSAO passes' framebuffers ---- */
static void vk_drs_pass_select(int k)
{
    if (s_up.on && s_dpass.lo[k].img) s_up.lo = s_dpass.lo[k];
    if (s_dpass.light_fb[k]) s_lp.light_fb = s_dpass.light_fb[k];
    if (s_dpass.ssao_fb3[k]) s_lp.ssao_fb[3] = s_dpass.ssao_fb3[k];
    if (s_dpass.lfx_fb[k][2]) {
        for (int j = 0; j < 3; j++) s_lp.lfx_fb[j] = s_dpass.lfx_fb[k][j];
        s_lp.lfx_hd = s_dpass.lfx_hd[k]; s_lp.lfx_a = s_dpass.lfx_a[k]; s_lp.lfx_b = s_dpass.lfx_b[k];
        s_lp.lfx_w = s_dpass.lfx_w[k]; s_lp.lfx_h = s_dpass.lfx_h[k];
    }
}
/* the light pass made its step's framebuffer (s_lp.light_fb): the other steps' */
static void vk_drs_light_made(VkRenderPass rp)
{
    if (!s_drs.on || s_drs.dead) return;
    const int cur = s_drs.cur;
    s_dpass.light_fb[cur] = s_lp.light_fb;
    for (int k = 0; k < s_drs.d.n; k++) {
        if (k == cur) continue;
        const vk_drs_bank* a = s_dbank[s_lp.light_out[0]];
        const vk_drs_bank* b = s_dbank[s_lp.light_out[1]];
        if (!a || !b) return;                      /* not screen-sized: one framebuffer serves every step */
        const VkImageView v[2] = { a->im[k].view, b->im[k].view };
        if (!(s_dpass.light_fb[k] = vk_pass_framebuffer(rp, v, 2, a->w[k], a->h[k]))) { s_drs.dead = 1; return; }
    }
}
static void vk_drs_ssao_made(VkRenderPass rp_out)
{
    if (!s_drs.on || s_drs.dead) return;
    const int cur = s_drs.cur;
    s_dpass.ssao_fb3[cur] = s_lp.ssao_fb[3];
    const vk_drs_bank* a = s_dbank[s_lp.ssao_out];
    if (!a) return;                                /* not screen-sized: one framebuffer serves every step */
    for (int k = 0; k < s_drs.d.n; k++)
        if (k != cur && !(s_dpass.ssao_fb3[k] = vk_pass_framebuffer(rp_out, &a->im[k].view, 1, a->w[k], a->h[k])))
            { s_drs.dead = 1; return; }
}
/* the Lighting page's full-res chain was made at the step's w x h: the other steps' */
static void vk_drs_lfx_made(VkRenderPass rp_hd, VkRenderPass rp_ao, u32 gw, u32 gh, int scaled)
{
    if (!s_drs.on || s_drs.dead || !scaled) return;
    const int cur = s_drs.cur;
    s_dpass.lfx_hd[cur] = s_lp.lfx_hd; s_dpass.lfx_a[cur] = s_lp.lfx_a; s_dpass.lfx_b[cur] = s_lp.lfx_b;
    s_dpass.lfx_w[cur] = s_lp.lfx_w; s_dpass.lfx_h[cur] = s_lp.lfx_h;
    for (int j = 0; j < 3; j++) s_dpass.lfx_fb[cur][j] = s_lp.lfx_fb[j];
    for (int k = 0; k < s_drs.d.n; k++) {
        if (k == cur) continue;
        const u32 w = vk_drs_px(gw, (u32)s_drs.d.q[k]), h = vk_drs_px(gh, (u32)s_drs.d.q[k]);
        if (vk_pass_image(&s_dpass.lfx_hd[k], VK_FORMAT_R32_SFLOAT, w, h) ||
            vk_pass_image(&s_dpass.lfx_a[k], VK_FORMAT_R8_UNORM, w, h) ||
            vk_pass_image(&s_dpass.lfx_b[k], VK_FORMAT_R8_UNORM, w, h)) { s_drs.dead = 1; return; }
        s_dpass.lfx_w[k] = w; s_dpass.lfx_h[k] = h;
        s_dpass.lfx_fb[k][0] = vk_pass_framebuffer(rp_hd, &s_dpass.lfx_hd[k].view, 1, w, h);
        s_dpass.lfx_fb[k][1] = vk_pass_framebuffer(rp_ao, &s_dpass.lfx_a[k].view, 1, w, h);
        s_dpass.lfx_fb[k][2] = vk_pass_framebuffer(rp_ao, &s_dpass.lfx_b[k].view, 1, w, h);
        if (!s_dpass.lfx_fb[k][0] || !s_dpass.lfx_fb[k][1] || !s_dpass.lfx_fb[k][2]) { s_drs.dead = 1; return; }
    }
}
/* a pass drops its own: the other steps' go with them (which: 1 light, 2 SSAO, 4 the full-res chain). The ones
 * s_lp holds are the pass's to destroy. Retired with the batch: no wait. */
static void vk_drs_pass_drop(int which)
{
    for (int k = 0; k < VK_DRS_STEPS; k++) {
        if (which & 1) {
            if (s_dpass.light_fb[k] != s_lp.light_fb) vk_batch_retire_fb(s_dpass.light_fb[k]);
            s_dpass.light_fb[k] = VK_NULL_HANDLE;
        }
        if (which & 2) {
            if (s_dpass.ssao_fb3[k] != s_lp.ssao_fb[3]) vk_batch_retire_fb(s_dpass.ssao_fb3[k]);
            s_dpass.ssao_fb3[k] = VK_NULL_HANDLE;
        }
        if (which & 4) {
            for (int j = 0; j < 3; j++) {
                if (s_dpass.lfx_fb[k][j] != s_lp.lfx_fb[j]) vk_batch_retire_fb(s_dpass.lfx_fb[k][j]);
                s_dpass.lfx_fb[k][j] = VK_NULL_HANDLE;
            }
            if (s_dpass.lfx_hd[k].img != s_lp.lfx_hd.img) vk_destroy_image(&s_dpass.lfx_hd[k]);
            if (s_dpass.lfx_a[k].img != s_lp.lfx_a.img) vk_destroy_image(&s_dpass.lfx_a[k]);
            if (s_dpass.lfx_b[k].img != s_lp.lfx_b.img) vk_destroy_image(&s_dpass.lfx_b[k]);
            memset(&s_dpass.lfx_hd[k], 0, sizeof s_dpass.lfx_hd[k]);
            memset(&s_dpass.lfx_a[k], 0, sizeof s_dpass.lfx_a[k]);
            memset(&s_dpass.lfx_b[k], 0, sizeof s_dpass.lfx_b[k]);
        }
    }
}

/* the upscaler's input and the post chain's targets, every step, from the sizes the setting gives */
static void vk_drs_split_prepare(void)
{
    u32 w[VK_DRS_STEPS], h[VK_DRS_STEPS];
    VkImageView v[VK_DRS_STEPS];
    if (vk_begin()) return;
    for (int k = 0; k < s_drs.d.n; k++) {
        w[k] = vk_drs_px(s_vk.width, (u32)s_drs.d.q[k]); h[k] = vk_drs_px(s_vk.height, (u32)s_drs.d.q[k]);
        if (vk_create_image(&s_dpass.lo[k], VK_FORMAT_R8G8B8A8_UNORM, w[k], h[k],
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT)) { s_drs.dead = 1; return; }
        vk_barrier_image(s_dpass.lo[k].img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        v[k] = s_dpass.lo[k].view;
    }
    if (s_up.lo.img) vk_destroy_image(&s_up.lo);
    s_up.lo = s_dpass.lo[s_drs.cur];
    vk_postfx_steps(s_drs.d.n, w, h, v);
    vk_dlss_set_steps(s_drs.d.n, w, h);
    vk_postfx_steps_prepare(s_vk.cmd);
    vk_barrier_all();
}

static void vk_drs_apply(int k);
/* before a setting change: back to the largest step (the rebuild compares against it) */
static void vk_drs_to_setting(void)
{
    vk_drs_convert_now();
    if (s_drs.on && s_drs.cur) vk_drs_apply(0);
}

/* everything back to one copy (a setting changes, shutdown): the step in use stays */
static void vk_drs_drop(void)
{
    if (!s_drs.built) return;
    const int cur = s_drs.cur;
    vk_drs_job_cancel();
    vk_drs_marks_save();
    vk_drs_pass_drop(7);
    s_drs.pending = 0;
    while (s_dlist_n) vk_drs_obj_keep(s_dlist[s_dlist_n - 1u]);
    while (s_dkept_n) vk_drs_bank_free(s_dkept[--s_dkept_n].b);
    while (s_dsnap_n) vk_destroy_image_real(&s_dsnap[--s_dsnap_n]);   /* (parked: the GPU is done with them) */
    for (int k = 0; k < VK_DRS_STEPS; k++) {
        if (k != cur && s_dpass.lo[k].img) vk_destroy_image(&s_dpass.lo[k]);
        memset(&s_dpass.lo[k], 0, sizeof s_dpass.lo[k]);     /* (cur's is s_up.lo: the owner's) */
    }
    vk_postfx_steps(0, NULL, NULL, NULL);
    vk_dlss_set_steps(0, NULL, NULL);
    s_drs.built = 0; s_drs.on = 0; s_drs.cur = 0; s_drs_on = 0;
}

/* The change: between two frames, an index. The new images take over the memory of the old ones: a barrier
 * that waits for everything recorded before on this queue, then UNDEFINED -> GENERAL and a clear. */
static void vk_drs_apply(int k)
{
    if (k == s_drs.cur || vk_begin()) return;
    if (s_batch.recording) vk_batch_end_pass();
    const u32 was_q = s_res.q;
    const int was = s_drs.cur;
    vk_drs_fields(k);
    vk_drs_pass_select(k);
    vk_barrier_all();
    const VkClearColorValue zero = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const VkClearDepthStencilValue far_plane = { 1.0f, 0 };
    for (u32 n = 0; n < s_dlist_n; n++) {
        const u32 i = s_dlist[n];
        const vk_eng_obj* o = &s_eobj[i];
        __atomic_fetch_add(&s_eobj_sg[i], 1u, __ATOMIC_RELEASE);
        if (o->kind == VK_ENG_VIEW) continue;
        const int depth = o->kind == VK_ENG_DEPTH;
        const VkImageAspectFlags a = depth ? VK_DS_ASPECT : VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageMemoryBarrier b = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = o->im.img, .subresourceRange = { a, 0, 1, 0, 1 } };
        pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                              0, NULL, 0, NULL, 1, &b);
        const VkImageSubresourceRange r = { a, 0, 1, 0, 1 };
        const vk_drs_bank* bk = s_dbank[i];
        if (!bk->mem) {                             /* its own memory: the old step's picture carries over */
            vk_drs_blit(&bk->im[was], &o->im, depth);
            continue;
        }
        if (depth) pvkCmdClearDepthStencilImage(s_vk.cmd, o->im.img, VK_IMAGE_LAYOUT_GENERAL, &far_plane, 1, &r);
        else pvkCmdClearColorImage(s_vk.cmd, o->im.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &r);
    }
    vk_barrier_all();
    s_eobj_gen++;
    s_vkill++;
    s_fdt.valid = 0;
    vk_bb_forget();
    VK_FD_BUMP(1);
    rsx_fp_set_wpos_scale_xy(s_res.sx, s_res.s);
    vk_postfx_render_scale_active(s_res.s);
    { void spu_edge_vp_set(float, float); spu_edge_vp_set(s_res.sx, s_res.s); }
    s_jit_phases = 0;
    s_ub_init = 0;
    s_up_reset = 1;                                 /* the temporal upscalers' history, once */
    s_drs.changes++;
    static unsigned said;
    if (said < 40u || said % 100u == 0u)
        VK_LOG("[drs] internal %ux%u -> %ux%u (%u targets; target %.1f ms, change #%u)\n",
               vk_drs_px(1280u, was_q), vk_drs_px(720u, was_q), vk_drs_px(1280u, s_res.q), vk_drs_px(720u, s_res.q),
               s_dlist_n, s_drs.target_ms, s_drs.changes);
    said++;
}

/* one line, once the game's targets exist */
static void vk_drs_say_layout(void)
{
    u32 sep = 0, ali = 0;
    for (u32 m = 0; m < s_dlist_n; m++) {
        const u32 i = s_dlist[m];
        if (s_eobj[i].kind == VK_ENG_VIEW) continue;
        if (s_dbank[i]->mem) ali++; else sep++;
    }
    u64 px = 0;
    for (int k = 0; k < s_drs.d.n; k++)
        px += (u64)vk_drs_px(s_vk.width, (u32)s_drs.d.q[k]) * vk_drs_px(s_vk.height, (u32)s_drs.d.q[k]);
    const u32 post = 4u + (vk_postfx_aa() == VK_POSTFX_AA_OFF ? 0u : 12u) + (vk_postfx_aa() == VK_POSTFX_AA_SMAAT ? 38u : 0u);
    const u32 mb = vk_vram_device_local_mb();
    VK_LOG("[drs] layout: %s (%u MB card); %u screen targets separate, %u shared; %u MB for %d steps (limit %u MB), "
           "about %u MB more for the upscale input and post chain\n",
           mb >= PC_DRS_SEPARATE_MB ? "separate" : "shared + known", mb, sep, ali, (u32)(s_drs.bytes >> 20), s_drs.d.n,
           pc_drs_budget_mb(mb), (u32)(px * post >> 20));
}

/* rsx_vulkan_backend_present, after vk_live_tick: the frame boundary */
static void vk_drs_tick(void)
{
    s_drs_frame++;
    s_drs_bench = pc_bench_active();
    if (!s_drs.on) return;
    if (s_tq.running && s_bt_on) vk_tq_sync();   /* (PS3RECOMP_VK_BT: its thread reads the objects) */
    const u64 t = ps3_ft_now();
    if (s_drs.t_present) {
        const double ms = (double)(t - s_drs.t_present) / 1e6;
        if (ms > 0.0 && ms < 250.0)
            s_drs.interval_ms = s_drs.interval_ms > 0.0 ? s_drs.interval_ms * 0.9 + ms * 0.1 : ms;
    }
    s_drs.t_present = t;
    if (s_up.n_comp != s_drs.last_comp) { s_drs.last_comp = s_up.n_comp; s_drs.idle = 0; }
    else if (s_drs.idle < 1000000u) s_drs.idle++;
    const int still = s_drs.idle >= VK_DRS_IDLE;
    /* a chance for what may not happen in a drawn frame: no 3D picture, or the game world stands (pause menu, map
     * and dialogs draw after the composite, so the composite itself goes on) */
    const int chance = still || !ps3_hud_world_running();
    vk_drs_job_step();
    if (chance && !s_drs.dead) {
        if (!s_djob.thread) vk_drs_convert_now();
        vk_drs_snap_refill();
        vk_drs_marks_save();
    }
    if (pc_drs_over((u32)(s_drs.bytes >> 20), pc_drs_budget_mb(vk_vram_device_local_mb()), s_drs.d.n)) vk_drs_trim();
    if (!still && s_drs.said_frames < 121u && ++s_drs.said_frames == 120u) vk_drs_say_layout();
    const int want = s_drs_bench ? 0 : pc_drs_want(s_drs.cur, s_drs.d.at, still, s_drs.pending);
    if (want != s_drs.cur && !s_drs.dead) vk_drs_apply(want);
}

/* the ladder for the sizes in effect (the engine's init and every change of the graphics settings, where the
 * GPU may be waited for): everything that exists is made ready for every step */
static void vk_drs_reset(void)
{
    const char* why = NULL;
    const int want = vk_drs_wanted();
    if (!want) why = "";
    else if (!s_drs.ts_ok) why = "this graphics queue has no timestamps";
    else if (!s_vk.windowed) why = "no window";
    else if (!s_res.on || !s_up.on) why = s_wide.on ? "not with a wide picture (the HUD is scaled with it)" : "no split";
    else if (s_ms.n > 1u) why = "not with MSAA";
    else if (!vk_batch_on() || !s_live_on) why = "not with PS3RECOMP_VK_BATCH=0 / PS3RECOMP_RES_LIVE=0";
    vk_drs_to_setting();
    if (s_drs.built) { vk_pass_drop_light(); vk_pass_drop_ssao(); }   /* remade from the targets of now */
    vk_drs_drop();
    s_drs.dead = 0;
    if (why) {
        if (*why) VK_LOG("[drs] dynamic resolution off: %s\n", why);
        return;
    }
    int floor_pct = 67;
    { const char* e = getenv("PS3_PC_DRS_FLOOR"); if (e && *e) floor_pct = atoi(e); }
    if (floor_pct < 50) floor_pct = 50;
    if (floor_pct > 90) floor_pct = 90;
    int floor_q = (int)((s_res.q * (u32)floor_pct + 50u) / 100u);
    if (floor_q < 8) floor_q = 8;                   /* 480p */
    const u32 mb = vk_vram_device_local_mb();
    vk_drs_marks_load();
    for (int steps = mb && mb <= 5120u ? 3 : 4; steps >= 2; steps--) {   /* over the limit: a step less */
        pc_drs_init(&s_drs.d, (int)s_res.q, floor_q, steps);
        if (s_drs.d.n < 2) { VK_LOG("[drs] dynamic resolution: the setting is the floor already, nothing to move\n"); return; }
        for (u32 k = 0; k < VK_FIF_MAX; k++) memset(&s_drs.sl[k], 0, sizeof s_drs.sl[k]);
        vk_pass_drop_light(); vk_pass_drop_ssao();   /* (their framebuffers name the single images) */
        s_drs.on = 1; s_drs.built = 1; s_drs.cur = 0; s_drs.dead = 0; s_drs_on = 1;
        for (u32 i = 1; i < VK_ENG_MAX_OBJ; i++) if (s_eobj[i].kind == VK_ENG_COLOR || s_eobj[i].kind == VK_ENG_DEPTH) vk_drs_obj_make(i, 1);
        for (u32 i = 1; i < VK_ENG_MAX_OBJ; i++) if (s_eobj[i].kind == VK_ENG_VIEW) vk_drs_view_make(i);
        vk_eng_drop_framebuffers();
        vk_drs_split_prepare();
        if (s_batch.recording) vk_batch_flush(); else vk_submit_and_wait();
        if (pvkDeviceWaitIdle) pvkDeviceWaitIdle(s_vk.device);      /* (the setting's own change: allowed) */
        s_eobj_gen++; s_vkill++; vk_bb_forget(); VK_FD_BUMP(1);
        if (!s_drs.dead && !pc_drs_over((u32)(s_drs.bytes >> 20), pc_drs_budget_mb(mb), s_drs.d.n)) {
            vk_drs_snap_refill();
            break;
        }
        if (steps <= 2) break;                  /* (two steps and still dead: off) */
        vk_drs_drop();
    }
    if (s_drs.dead) vk_drs_drop();
    if (!s_drs.on) { VK_LOG("[drs] dynamic resolution off: no video memory for a second size\n"); return; }
    if (mb < PC_DRS_SEPARATE_MB) vk_drs_job_thread();
    s_drs.said_frames = 0;
    s_drs.last_comp = s_up.n_comp; s_drs.idle = 0; s_drs.target_ms = 0.0;
    char list[96];
    int k = 0;
    list[0] = 0;
    for (int i = 0; i < s_drs.d.n && k < 80; i++)
        k += snprintf(list + k, sizeof list - (size_t)k, "%s%up", i ? ", " : "", vk_drs_px(720u, (u32)s_drs.d.q[i]));
    VK_LOG("[drs] dynamic resolution on (PS3_PC_DRS): %s, GPU time against the frame cap / display rate\n", list);
}

/* the largest size the scene can take now (the temporal upscalers make their contexts for it); 0 = no ladder */
static void vk_drs_max_size(u32* w, u32* h)
{
    *w = *h = 0;
    if (!s_drs.on) return;
    *w = (1280u * (u32)s_drs.d.q[0] + 6u) / 12u;
    *h = (720u * (u32)s_drs.d.q[0] + 6u) / 12u;
}

static int vk_drs_apply_setting(const char* v)
{
    (void)v;                                        /* the environment has it already */
    if (!s_live_on) return 0;
    __atomic_store_n(&s_live_req, 1, __ATOMIC_RELEASE);   /* the split comes or goes: a whole rebuild */
    return 1;
}

/* vk_eng_init, after vk_live_init */
static void vk_drs_engine_init(void)
{
    VkQueueFamilyProperties qf[64];
    u32 n = 64;
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &n, qf);
    const u32 bits = s_vk.queue_family < n ? qf[s_vk.queue_family].timestampValidBits : 0;
    VkPhysicalDeviceProperties p;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    s_drs.ns_per_tick = p.limits.timestampPeriod;
    s_drs.ts_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1u;
    s_drs.ts_ok = bits != 0 && s_drs.ns_per_tick > 0.0;
    VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = VK_DRS_Q };
    for (u32 k = 0; k < VK_FIF_MAX && s_drs.ts_ok; k++)
        if (!s_drs.pool[k] && pvkCreateQueryPool(s_vk.device, &qi, NULL, &s_drs.pool[k]) != VK_SUCCESS) s_drs.ts_ok = 0;
    if (s_live_on) {
        ps3_setting_register("PS3_PC_DRS", vk_drs_apply_setting);
        ps3_setting_register("PS3_PC_DRS_FLOOR", vk_drs_apply_setting);
    }
    vk_up_direct(vk_drs_reset);     /* the post chain records past the worker's ring: its commands met a buffer not begun yet (a crash
                                     * in the driver at every start with the setting on, 2026-12-23) */
}
