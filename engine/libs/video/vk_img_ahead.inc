/* (hitch20) The render targets made before play. Included twice by rsx_vulkan_backend.c: the store before
 * vk_create_image_levels (VK_IMG_AHEAD_STORE), the thread and the list's file after the shader cache.
 *
 * The first picture of the world creates 50-57 images of its own: shadow maps, the deferred renderer's targets, the
 * passes' in-between pictures. Each is an allocation of video memory in the driver, a depth target of 1280x720 or
 * 2048x2048 costs 3-5 ms, and all of them fell into the one frame after the loading screen: 15-30 ms of it
 * (hitches.tsv, 2026-12-22).
 *
 * The game asks for the same ones in every session. So a session writes down what the world's first ten seconds hold at
 * once, by format, size and use (targets.lst beside the shader cache), and the next session's title makes exactly
 * those on a background thread, counting what the title already holds. vk_create_image_levels and the post chain take
 * them from here; what is not here is created on the spot, as before. Twenty seconds into the world what nobody took
 * is given back. A list from other settings (picture size, depth format, effects, anti-aliasing ...) is not used.
 *
 * Without a list for these settings (a player's first session, or the first after a change) the list is worked out from
 * the settings: vk_ia_builtin. It holds only what the code asks for with these settings for sure.
 *
 * With dynamic resolution on (the Auto preset) a screen target is not one image but one for each step of the ladder
 * (vk_drs.inc, vk_drs_build): those are made ahead whole, as a "bank".
 *
 * PS3_VK_TARGETS_AHEAD=0: no list, no thread. PS3_VK_TARGETS_BUILTIN=0: only the last session's list. */
#ifdef VK_IMG_AHEAD_STORE
#define VK_IA_KEYS 128u
#define VK_IA_ENT  96u
#define VK_IA_BANKS 64u
/* everything that decides the kinds and numbers of the images; the list's second line is this, printed */
typedef struct {
    u32 gw, gh;                     /* the guest's picture */
    int res;                        /* the screen targets are scaled: y by q / 12, x by xn / xd */
    u32 q, xn, xd;
    int split, sdepth, spatial;     /* the HUD at the window's size (uw x uh), with a depth of its own; FSR 1 / CAS, not a temporal one */
    u32 uw, uh;
    u32 dn, dq[4];                  /* dynamic resolution: the ladder's steps, 0 = off */
    VkFormat depth; int stencil, zdirect, fbf_in, loop;
    u32 samples;
    rsx_eng_target_facts e;         /* shadows, effects, glow, depth of field, the own passes */
    int ssao, half;                 /* PS3RECOMP_SSAO's level; at half size (PS3_POST_SSAO_HALF) */
    int aa, aat, post, sharp;       /* VK_POSTFX_AA_*; the temporal one runs; the chain runs at the composite; sharpening */
} vk_ia_set;
typedef struct {
    VkFormat fmt; u32 w, h; VkImageUsageFlags usage; VkImageAspectFlags aspect;
    u8  bank;                       /* one image a step of the ladder; w x h are the guest's pixels */
    u32 used, ready;                /* images of this kind the backend holds; made ahead and waiting here */
    u32 peak;                       /* the most held at once since the world began */
    u32 want;                       /* the list's number */
    u8  bad;                        /* the driver refused one: no more */
} vk_ia_key;
static struct {
    int on;                         /* 0 before vk_ia_begin, 1, -1 = PS3_VK_TARGETS_AHEAD=0 */
    volatile int quit, alive, drop, nobank;
    volatile u64 world_ns;          /* the first frame of the world was presented */
    u32 frames;                     /* presents so far (the backend's thread) */
    u32 nk;                         /* under the lock from here on */
    volatile u32 ne;
    int written;                    /* the peaks are taken */
    vk_ia_key k[VK_IA_KEYS];
    vk_image e[VK_IA_ENT];
    volatile u32 nb;
    struct { struct vk_drs_bank* b; VkFormat fmt; u32 w, h; VkImageUsageFlags usage; } b[VK_IA_BANKS];
    u32 made, taken, freed, on_demand;
    u32 in_frame;                   /* created since the last present */
    int started, builtin;
    vk_ia_set set;
    char sig[400];
} s_ia;
#ifdef _WIN32
static SRWLOCK s_ia_mx = SRWLOCK_INIT;
static void vk_ia_lock(void)   { AcquireSRWLockExclusive(&s_ia_mx); }
static void vk_ia_unlock(void) { ReleaseSRWLockExclusive(&s_ia_mx); }
#else
static pthread_mutex_t s_ia_mx = PTHREAD_MUTEX_INITIALIZER;
static void vk_ia_lock(void)   { pthread_mutex_lock(&s_ia_mx); }
static void vk_ia_unlock(void) { pthread_mutex_unlock(&s_ia_mx); }
#endif
/* locked; NULL = the table is full (then this kind is neither counted nor listed) */
static vk_ia_key* vk_ia_find(int bank, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect, int add)
{
    for (u32 i = 0; i < s_ia.nk; i++) {
        vk_ia_key* const k = &s_ia.k[i];
        if (k->bank == bank && k->fmt == fmt && k->w == w && k->h == h && k->usage == usage && k->aspect == aspect) return k;
    }
    if (add && s_ia.nk >= VK_IA_KEYS) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[ahead] %u kinds of images: a new one is made when it is asked for\n", VK_IA_KEYS); }
    }
    if (!add || s_ia.nk >= VK_IA_KEYS) return NULL;
    vk_ia_key* const k = &s_ia.k[s_ia.nk++];
    memset(k, 0, sizeof *k);
    k->bank = (u8)bank; k->fmt = fmt; k->w = w; k->h = h; k->usage = usage; k->aspect = aspect;
    return k;
}
static void vk_ia_used(vk_ia_key* k)
{
    k->used++;
    if (s_ia.world_ns && !s_ia.written && k->used > k->peak) k->peak = k->used;
}
/* 1 = *im is one made ahead; 0 = none of this kind: the caller creates it and calls vk_ia_note(..., 1) */
static int vk_ia_take(vk_image* im, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    if (!__atomic_load_n(&s_ia.ne, __ATOMIC_ACQUIRE)) return 0;
    int got = 0;
    vk_ia_lock();
    for (u32 i = 0; i < s_ia.ne; i++) {
        const vk_image* const q = &s_ia.e[i];
        if (q->fmt != fmt || q->w != w || q->h != h || q->usage != usage || q->aspect != aspect) continue;
        *im = *q;
        s_ia.e[i] = s_ia.e[s_ia.ne - 1u];
        __atomic_store_n(&s_ia.ne, s_ia.ne - 1u, __ATOMIC_RELEASE);
        vk_ia_key* const k = vk_ia_find(0, fmt, w, h, usage, aspect, 0);
        if (k) { if (k->ready) k->ready--; vk_ia_used(k); }
        s_ia.taken++;
        got = 1;
        break;
    }
    vk_ia_unlock();
    return got;
}
/* a bank for a gw x gh target whose ladder is q[0..n-1], or NULL; the backend's thread. The caller counts it with
 * vk_ia_bank_note when the target has it. */
static struct vk_drs_bank* vk_ia_bank_take(VkFormat fmt, u32 gw, u32 gh, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                                           u32 n, const int* q)
{
    if (!__atomic_load_n(&s_ia.nb, __ATOMIC_ACQUIRE) || s_ia.nobank) return NULL;
    int same = n == s_ia.set.dn;
    for (u32 i = 0; i < n && same; i++) same = (u32)q[i] == s_ia.set.dq[i];
    if (!same) { s_ia.nobank = 1; return NULL; }        /* another ladder now: the thread gives them back */
    struct vk_drs_bank* got = NULL;
    vk_ia_lock();
    for (u32 i = 0; i < s_ia.nb; i++) {
        if (s_ia.b[i].fmt != fmt || s_ia.b[i].w != gw || s_ia.b[i].h != gh || s_ia.b[i].usage != usage) continue;
        got = s_ia.b[i].b;
        s_ia.b[i] = s_ia.b[s_ia.nb - 1u];
        __atomic_store_n(&s_ia.nb, s_ia.nb - 1u, __ATOMIC_RELEASE);
        vk_ia_key* const k = vk_ia_find(1, fmt, gw, gh, usage, aspect, 0);
        if (k && k->ready) k->ready--;
        s_ia.taken++;
        break;
    }
    vk_ia_unlock();
    return got;
}
/* d: a target has one more / one fewer; made: it was created for that just now */
static void vk_ia_bank_note(VkFormat fmt, u32 gw, u32 gh, VkImageUsageFlags usage, VkImageAspectFlags aspect, int d, int made)
{
    if (s_ia.on <= 0) return;
    vk_ia_lock();
    vk_ia_key* const k = vk_ia_find(1, fmt, gw, gh, usage, aspect, d > 0);
    if (k && d > 0) vk_ia_used(k);
    else if (k && k->used) k->used--;
    if (made) { s_ia.in_frame++; if (s_ia.world_ns) s_ia.on_demand++; }
    vk_ia_unlock();
}
static void vk_ia_note(VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect, int d)
{
    if (s_ia.on <= 0) return;
    vk_ia_lock();
    vk_ia_key* const k = vk_ia_find(0, fmt, w, h, usage, aspect, d > 0);
    if (d > 0) { s_ia.in_frame++; if (s_ia.world_ns) s_ia.on_demand++; }
    if (k && d > 0) vk_ia_used(k);
    else if (k && k->used) k->used--;
    vk_ia_unlock();
}
/* the post chain's images (vk_postfx.c), one level, colour */
int vk_image_ahead_take(VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImage* img, VkDeviceMemory* mem, VkImageView* view)
{
    vk_image im;
    if (s_ia.on <= 0 || !vk_ia_take(&im, fmt, w, h, usage, VK_IMAGE_ASPECT_COLOR_BIT)) return 0;
    *img = im.img; *mem = im.mem; *view = im.view;
    return 1;
}
void vk_image_ahead_note(VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage, int made)
{
    vk_ia_note(fmt, w, h, usage, VK_IMAGE_ASPECT_COLOR_BIT, made ? 1 : -1);
}

#else /* the thread */
#define VK_IA_MAGIC   "infamous2 port: render targets of the world's first seconds, v1"
#define VK_IA_WORLD   600u               /* a frame of this many draws is the world (the title and the loading screen: ~15) */
#define VK_IA_REC_NS  10000000000ull
#define VK_IA_FREE_NS 20000000000ull

/* what decides the images' kinds; a list with another line is another setting's */
static void vk_ia_sig(char* s, size_t cap, const vk_ia_set* c)
{
    snprintf(s, cap, "frame %ux%u scale %d %u/%u %u/12 depth %d read-in-place %d input-attachments %d loop-copy %d samples %u "
             "hud %d %ux%u %d%d steps %u %u,%u,%u,%u shadows %u effects %u+%u glow %d dof %d passes %d%d occlusion %d%d aa %d%d%d%d",
             c->gw, c->gh, c->res, c->xn, c->xd, c->q, (int)c->depth, c->zdirect, c->fbf_in, c->loop, c->samples,
             c->split, c->uw, c->uh, c->sdepth, c->spatial, c->dn, c->dq[0], c->dq[1], c->dq[2], c->dq[3],
             c->e.shadow_kq, c->e.fx_kq, c->e.layer_kq, c->e.glow, c->e.dof, c->e.light, c->e.ssao, c->ssao, c->half,
             c->aa, c->aat, c->post, c->sharp);
}

/* ---- the list worked out from the settings -------------------------------------------------------------------------
 * The numbers are those of two different routes' first ten seconds (2026-12-22, equal but for one 320x180), the sizes
 * the code's own rules for each target. Not on it, because the code does not say for sure that they come: the depth
 * scratches that grow with use, the averaged copies of a scaled picture (color_reduce), the crops of an effects target
 * whose scale is not 1, an upscaler's own pictures, the multisampled twins (vk_msaa.inc makes those itself). */
typedef void (*vk_ia_emit)(void* u, int bank, u32 count, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect);
typedef struct { const vk_ia_set* c; vk_ia_emit fn; void* u; } vk_ia_out;
#define VK_IA_SAMPLED  VK_IMAGE_USAGE_SAMPLED_BIT
#define VK_IA_SRC      VK_IMAGE_USAGE_TRANSFER_SRC_BIT
#define VK_IA_DST      VK_IMAGE_USAGE_TRANSFER_DST_BIT
#define VK_IA_CATT     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
static u32 vk_ia_px(u32 v, u32 q) { return (v * q + 6u) / 12u; }                                    /* vk_res_px, vk_drs_px */
static u32 vk_ia_px_x(const vk_ia_set* c, u32 v) { return (u32)(((u64)v * c->xn + c->xd / 2u) / c->xd); }        /* vk_res_px_x */
static u32 vk_ia_kq(u32 v, u32 kq) { return kq > 4u ? (v * kq + 3u) / 4u : v; }                      /* eng_fxres_px */
static void vk_ia_abs(const vk_ia_out* o, u32 n, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage)
{
    if (n && w && h && w <= 8192u && h <= 8192u)
        o->fn(o->u, 0, n, fmt, w, h, usage, fmt == o->c->depth ? VK_IMAGE_ASPECT_DEPTH_BIT | (o->c->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u)
                                                                : VK_IMAGE_ASPECT_COLOR_BIT);
}
/* a target of the engine (vk_eng_color_target_make, vk_eng_depth_target_create): what fits the screen follows its scale */
static void vk_ia_tgt(const vk_ia_out* o, u32 n, VkFormat fmt, u32 gw, u32 gh)
{
    const vk_ia_set* c = o->c;
    const int z = fmt == c->depth;
    const VkImageUsageFlags u = z ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IA_DST | VK_IA_SRC | (c->zdirect ? VK_IA_SAMPLED : 0u)
                                  : VK_IA_CATT | VK_IA_SAMPLED | VK_IA_SRC | VK_IA_DST | (c->fbf_in ? VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT : 0u);
    if (!c->res || gw > c->gw || gh > c->gh) { vk_ia_abs(o, n, fmt, gw, gh, u); return; }
    if (c->dn) {
        if (n && gw && gh) o->fn(o->u, 1, n, fmt, gw, gh, u, z ? VK_IMAGE_ASPECT_DEPTH_BIT | (c->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u) : VK_IMAGE_ASPECT_COLOR_BIT);
        return;
    }
    vk_ia_abs(o, n, fmt, vk_ia_px_x(c, gw), vk_ia_px(gh, c->q), u);
}
static void vk_ia_builtin(const vk_ia_set* c, vk_ia_emit fn, void* u)
{
    const vk_ia_out o = { c, fn, u };
    const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM, r32 = VK_FORMAT_R32_SFLOAT, r8 = VK_FORMAT_R8_UNORM, rg = VK_FORMAT_R8G8_UNORM;
    const VkImageUsageFlags pass = VK_IA_CATT | VK_IA_SAMPLED | VK_IA_SRC;                           /* vk_pass_image */
    const VkImageUsageFlags snap = VK_IA_SAMPLED | VK_IA_DST | (c->zdirect && !c->loop ? VK_IA_CATT : 0u);
    if (c->gw != 1280u || c->gh != 720u || !c->xd || !c->q) return;
    u32 sw[4], sh[4], ns = 1;                                       /* the scene's size, at each step of the ladder */
    sw[0] = c->res ? vk_ia_px_x(c, c->gw) : c->gw; sh[0] = c->res ? vk_ia_px(c->gh, c->q) : c->gh;
    if (c->res && c->dn) for (ns = 0; ns < c->dn && ns < 4u; ns++) { sw[ns] = vk_ia_px(c->gw, c->dq[ns]); sh[ns] = vk_ia_px(c->gh, c->dq[ns]); }

    /* depth: one an address the game uses, each at least the screen's size (eng_zdepth_get); effects larger than the
     * screen take one of them out of the row */
    const u32 fx = c->e.fx_kq, fw = vk_ia_kq(512u, fx), fh = vk_ia_kq(288u, fx);
    vk_ia_tgt(&o, fx && fw <= c->gw && fh <= c->gh ? 15u : 14u, c->depth, c->gw, c->gh);
    /* the sun's shadow map: its depth, the colour target the game binds with it, eight copies of a cascade */
    const u32 sm = vk_ia_kq(1024u, c->e.shadow_kq);
    vk_ia_tgt(&o, 1, c->depth, sm > c->gw ? sm : c->gw, sm > c->gh ? sm : c->gh);
    vk_ia_tgt(&o, 1, rgba, sm, sm);
    /* the picture: the game's six, the light pass's two, occlusion's result with its normals and the depth it reads as colour */
    vk_ia_tgt(&o, c->e.ssao ? 12u : c->e.light ? 8u : 6u, rgba, c->gw, c->gh);
    vk_ia_abs(&o, 8, r32, sm, sm, snap);
    for (u32 k = 0; k < ns; k++) vk_ia_abs(&o, k ? 1u : 3u, r32, sw[k], sh[k], snap);                /* vk_drs_snap_image: one for each other step */
    if (c->e.ssao) {
        vk_ia_abs(&o, 1, r32, 640u, 360u, pass); vk_ia_abs(&o, 2, r8, 640u, 360u, pass);
        for (u32 k = 0; k < ns && c->ssao >= 1; k++) {
            const u32 w = c->half ? (sw[k] + 1u) / 2u : sw[k], h = c->half ? (sh[k] + 1u) / 2u : sh[k];
            vk_ia_abs(&o, 1, r32, w, h, pass); vk_ia_abs(&o, 2, r8, w, h, pass);
        }
    }
    /* the glow's chain at the guest's size or the picture's; the water's reflection */
    static const u16 chain[6][3] = { { 1280, 180, 1 }, { 320, 180, 2 }, { 160, 90, 2 }, { 80, 45, 2 }, { 40, 22, 2 }, { 20, 11, 2 } };
    vk_ia_set keep = *c;
    if (c->e.glow > 0) { keep.res = 0; keep.dn = 0; }
    const vk_ia_out g = { &keep, fn, u };
    for (u32 k = 0; k < 6u && c->e.glow >= 0; k++) vk_ia_tgt(&g, chain[k][2], rgba, chain[k][0], chain[k][1]);
    if (c->e.glow > 0 && c->e.dof && c->res) vk_ia_tgt(&o, 2, rgba, 320u, 180u);    /* the depth of field's two, made again */
    vk_ia_tgt(&o, 6, rgba, 256u, 256u);
    /* the particles' targets; at the game's size their depth copies have it as well */
    if (fx) vk_ia_tgt(&o, fx > 4u ? 2u : 5u, rgba, fw, fh);
    if (fx > 4u && c->e.layer_kq) {
        const u32 lw = vk_ia_kq(512u, c->e.layer_kq), lh = vk_ia_kq(288u, c->e.layer_kq);
        vk_ia_tgt(&o, 1, rgba, lw, lh); vk_ia_tgt(&o, 1, c->depth, lw, lh);
    }
    /* the HUD at the window's size: the twins of the two buffers that alternate, its depth */
    if (c->split) {
        vk_ia_set win = *c;
        win.res = 0;
        const vk_ia_out w = { &win, fn, u };
        vk_ia_tgt(&w, 2, rgba, c->uw, c->uh);
        if (c->sdepth) vk_ia_abs(&o, 1, c->depth, c->uw, c->uh, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IA_DST);
    }
    /* anti-aliasing and sharpening. The ladder's are made with it, before play; without a split and not at the
     * composite, the title makes them. */
    const int smaa = c->aa == VK_POSTFX_AA_SMAA || c->aa == VK_POSTFX_AA_SMAAT;
    int n = 0;                                      /* the chain's own pictures (pfx_targets_make) */
    if (!c->dn && c->aat && !c->split) {            /* vk_smaat.inc taa_targets */
        vk_ia_abs(&o, 2, VK_FORMAT_R16G16B16A16_SFLOAT, sw[0], sh[0], VK_IA_CATT | VK_IA_SAMPLED);
        vk_ia_abs(&o, 3, rgba, sw[0], sh[0], VK_IA_CATT | VK_IA_SAMPLED);
        vk_ia_abs(&o, 1, rg, sw[0], sh[0], VK_IA_CATT | VK_IA_SAMPLED);
        vk_ia_abs(&o, 2, rgba, sw[0], sh[0], pass);
        n = c->sharp;
    } else if (!c->dn && c->split) n = c->spatial && c->aa != VK_POSTFX_AA_OFF;
    else if (!c->dn) n = c->post && (c->aa != VK_POSTFX_AA_OFF || c->sharp);
    if (n || (!c->dn && c->split)) vk_ia_abs(&o, 1, rgba, sw[0], sh[0], VK_IA_SAMPLED | VK_IA_DST | VK_IA_SRC);        /* the copy it reads */
    if (n) {
        vk_ia_abs(&o, 1, rg, sw[0], sh[0], VK_IA_CATT | VK_IA_SAMPLED);
        vk_ia_abs(&o, 1, rgba, sw[0], sh[0], VK_IA_CATT | VK_IA_SAMPLED);
        vk_ia_abs(&o, 1, rgba, sw[0], sh[0], pass);
        if (c->sharp && !c->split) vk_ia_abs(&o, 1, rgba, sw[0], sh[0], VK_IA_CATT | VK_IA_SRC);
    }
    if (smaa && (n || c->dn || (c->aat && !c->split))) {
        vk_ia_abs(&o, 1, rg, 160u, 560u, VK_IA_SAMPLED | VK_IA_DST);
        vk_ia_abs(&o, 1, r8, 64u, 16u, VK_IA_SAMPLED | VK_IA_DST);
    }
}
/* the settings of this moment; the backend's thread */
static void vk_ia_settings(vk_ia_set* c)
{
    memset(c, 0, sizeof *c);
    c->gw = s_vk.width; c->gh = s_vk.height;
    c->res = s_res.on != 0;
    c->q = c->res ? s_res.q : 12u; c->xn = c->res ? s_res.xn : 1u; c->xd = c->res ? s_res.xd : 1u;
    c->split = s_up.on != 0;
    if (c->split) { c->uw = s_up.w; c->uh = s_up.h; c->sdepth = s_up.dblit || s_up.hudz; c->spatial = vk_postfx_upscaler() == 0; }
    if (s_drs.on && !s_drs.dead) {
        c->dn = (u32)s_drs.d.n <= 4u ? (u32)s_drs.d.n : 0u;
        for (u32 k = 0; k < c->dn; k++) c->dq[k] = (u32)s_drs.d.q[k];
        if (c->dn) { c->q = c->xn = c->dq[0]; c->xd = 12u; }     /* the ladder's top, whatever step is in use */
    }
    c->depth = s_vk.depth_format; c->stencil = (VK_DS_ASPECT & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    c->zdirect = s_ropt.zdirect != 0; c->fbf_in = s_ropt.fbf_in != 0; c->loop = s_loop.on != 0;
    c->samples = s_ms.n;
    rsx_draw_engine_target_facts(&c->e);
    c->ssao = c->e.ssao ? ps3_lightfx_get(PS3_LFX_SSAO) : 0; c->half = c->ssao >= 1 && rsx_post_knob(RSX_PK_SSAO_HALF) != 0;
    c->aa = vk_postfx_aa(); c->aat = s_aat.on != 0; c->post = vk_ip_wanted(); c->sharp = vk_postfx_sharpen() > 0.0f;
}
static int vk_ia_path(char* out, size_t cap)
{
    return s_sc.on ? vk_sc_join(out, cap, s_sc.dir, "targets.lst") : -1;
}
/* the thread, once: the list into the keys' `want`. The file is the player's own or came with the port; every number is
 * checked against what an image here can be */
static u32 vk_ia_read(const char* path)
{
    size_t n = 0;
    u8* const raw = vk_sc_read_all(path, &n);
    if (!raw) return 0;
    char* const t = n < (1u << 16) ? (char*)malloc(n + 1u) : NULL;
    if (t) { memcpy(t, raw, n); t[n] = 0; }
    free(raw);
    if (!t) return 0;
    u32 total = 0, line = 0;
    for (char* p = t; p && *p; line++) {
        char* e = strpbrk(p, "\r\n");
        if (e) { *e++ = 0; while (*e == '\r' || *e == '\n') e++; }
        if (line == 0 && strcmp(p, VK_IA_MAGIC)) break;
        if (line == 1 && strcmp(p, s_ia.sig)) {
            fprintf(stderr, "[ahead] the list of render targets is of other settings (\"%.120s\"): not used, written anew\n", p);
            break;
        }
        if (line >= 2) {
            int fmt; unsigned w, h, usage, aspect, count; char b = 0;
            if (sscanf(p, "%d %u %u %x %x %u %c", &fmt, &w, &h, &usage, &aspect, &count, &b) >= 6 && fmt > 0 && fmt < 185 &&
                w && h && w <= 8192u && h <= 8192u && usage && !(usage & ~0xFFu) && aspect && !(aspect & ~7u) && count && count <= 32u &&
                (b != 'b' || (s_ia.set.dn && w <= s_ia.set.gw && h <= s_ia.set.gh))) {
                vk_ia_lock();
                vk_ia_key* const k = vk_ia_find(b == 'b', (VkFormat)fmt, w, h, usage, aspect, 1);
                if (k) { k->want = count; total += count; }
                vk_ia_unlock();
            }
        }
        p = e;
    }
    free(t);
    return total;
}
static void vk_ia_want(void* u, int bank, u32 count, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    vk_ia_lock();
    vk_ia_key* const k = vk_ia_find(bank, fmt, w, h, usage, aspect, 1);
    if (k) { k->want += count; *(u32*)u += count; }
    vk_ia_unlock();
}
static void vk_ia_write(const char* path)
{
    char tmp[1100];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return;
    static vk_ia_key k[VK_IA_KEYS];
    int same = 1;
    vk_ia_lock();
    const u32 nk = s_ia.nk;
    memcpy(k, s_ia.k, nk * sizeof k[0]);
    vk_ia_unlock();
    u32 kinds = 0, n = 0;
    for (u32 i = 0; i < nk; i++) {
        if (!s_ia.builtin && k[i].peak < k[i].want) k[i].peak = k[i].want - 1u;   /* not every start shows the same place: forgotten one at a time */
        same &= k[i].peak == k[i].want; kinds += k[i].peak != 0; n += k[i].peak;
    }
    if ((same && !s_ia.builtin) || !n) return;
    FILE* f = fopen(tmp, "wb");
    if (!f) return;
    int ok = fprintf(f, "%s\n%s\n", VK_IA_MAGIC, s_ia.sig) > 0;
    for (u32 i = 0; i < nk && ok; i++)
        if (k[i].peak) ok = fprintf(f, "%d %u %u %x %x %u%s\n", (int)k[i].fmt, k[i].w, k[i].h, (unsigned)k[i].usage, (unsigned)k[i].aspect,
                                    k[i].peak > 32u ? 32u : k[i].peak, k[i].bank ? " b" : "") > 0;
    if (fclose(f)) ok = 0;
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    if (ok) ok = rename(tmp, path) == 0;
#endif
    if (!ok) remove(tmp);
    else fprintf(stderr, "[ahead] %u render targets of %u kinds written down for the next start\n", n, kinds);
}
static void vk_ia_free_banks(void)
{
    for (;;) {
        vk_ia_lock();
        struct vk_drs_bank* b = NULL;
        if (s_ia.nb) {
            b = s_ia.b[s_ia.nb - 1u].b;
            __atomic_store_n(&s_ia.nb, s_ia.nb - 1u, __ATOMIC_RELEASE);
            s_ia.freed++;
        }
        vk_ia_unlock();
        if (!b) return;
        vk_drs_bank_discard(b);
    }
}
static void vk_ia_free_ready(void)
{
    vk_ia_free_banks();
    for (;;) {
        vk_image im;
        vk_ia_lock();
        if (!s_ia.ne) { vk_ia_unlock(); return; }
        im = s_ia.e[s_ia.ne - 1u];
        __atomic_store_n(&s_ia.ne, s_ia.ne - 1u, __ATOMIC_RELEASE);
        vk_ia_key* const k = vk_ia_find(0, im.fmt, im.w, im.h, im.usage, im.aspect, 0);
        if (k && k->ready) k->ready--;
        s_ia.freed++;
        vk_ia_unlock();
        pvkDestroyImageView(s_vk.device, im.view, NULL);
        pvkDestroyImage(s_vk.device, im.img, NULL);
        pvkFreeMemory(s_vk.device, im.mem, NULL);
    }
}
static void vk_ia_sleep(u32 ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000u);
#endif
}
/* one image more: 1 = made one, 0 = the backend holds or has waiting all the list says */
static int vk_ia_make_one(void)
{
    vk_ia_key w;
    int found = 0;
    vk_ia_lock();
    for (u32 i = 0; i < s_ia.nk && !found; i++)
        if (s_ia.k[i].want > s_ia.k[i].used + s_ia.k[i].ready && !s_ia.k[i].bad &&
            (s_ia.k[i].bank ? s_ia.nb < VK_IA_BANKS && !s_ia.nobank : s_ia.ne < VK_IA_ENT)) { w = s_ia.k[i]; found = 1; }
    vk_ia_unlock();
    if (!found) return 0;
    VkDeviceSize use = 0, bud = 0;
    if (vk_vram_budget(&use, &bud) && use > bud - bud / 4u) return 0;     /* a full card: the game's textures come first */
    if (w.bank) {
        vk_drs_spec sp = { .gw = w.w, .gh = w.h, .fmt = w.fmt, .usage = w.usage, .aspect = w.aspect, .depth = w.fmt == s_ia.set.depth,
                           .separate = vk_drs_is_separate(w.w, w.h, w.fmt), .n = (int)s_ia.set.dn };   /* (vk_drs_obj_ready asks that again) */
        for (u32 k = 0; k < s_ia.set.dn; k++) sp.q[k] = s_ia.set.dq[k];
        struct vk_drs_bank* const b = vk_drs_build(&sp);
        vk_ia_lock();
        vk_ia_key* const k = vk_ia_find(1, w.fmt, w.w, w.h, w.usage, w.aspect, 0);
        if (k) { if (!b) k->bad = 1; else k->ready++; }
        if (b) {
            s_ia.b[s_ia.nb].b = b; s_ia.b[s_ia.nb].fmt = w.fmt; s_ia.b[s_ia.nb].w = w.w; s_ia.b[s_ia.nb].h = w.h;
            s_ia.b[s_ia.nb].usage = w.usage;
            s_ia.made++;
            __atomic_store_n(&s_ia.nb, s_ia.nb + 1u, __ATOMIC_RELEASE);
        }
        vk_ia_unlock();
        return 1;
    }
    vk_image im;
    memset(&im, 0, sizeof im);
    const int bad = vk_image_make(&im, w.fmt, w.w, w.h, 1, w.usage, w.aspect);
    if (bad) {
        if (im.view) pvkDestroyImageView(s_vk.device, im.view, NULL);
        if (im.img)  pvkDestroyImage(s_vk.device, im.img, NULL);
        if (im.mem)  pvkFreeMemory(s_vk.device, im.mem, NULL);
    }
    im.ia = 1;
    vk_ia_lock();
    vk_ia_key* const k = vk_ia_find(0, w.fmt, w.w, w.h, w.usage, w.aspect, 0);
    if (k) { if (bad) k->bad = 1; else k->ready++; }
    if (!bad) { s_ia.e[s_ia.ne] = im; s_ia.made++; __atomic_store_n(&s_ia.ne, s_ia.ne + 1u, __ATOMIC_RELEASE); }
    vk_ia_unlock();
    return 1;
}
static void vk_ia_run(void)
{
    char path[1024];
    const int file = !vk_ia_path(path, sizeof path);
    u32 want = file ? vk_ia_read(path) : 0;
    { const char* e = getenv("PS3_VK_TARGETS_BUILTIN");
      if (!want && !(e && *e == '0')) {
          s_ia.builtin = 1;
          vk_ia_builtin(&s_ia.set, vk_ia_want, &want);
          fprintf(stderr, "[ahead] no list of render targets for these settings yet: the one worked out from them, %u of %u kinds "
                          "(PS3_VK_TARGETS_BUILTIN)\n", want, s_ia.nk);
      } }
    int told = !want, written = 0;
    while (!s_ia.quit) {
        const u64 world = s_ia.world_ns, now = ps3_ft_now();
        if (s_ia.drop) { vk_ia_free_ready(); break; }                /* the picture's size changed in the game */
        if (s_ia.nobank && s_ia.nb) vk_ia_free_banks();              /* the ladder lost a step */
        if (!world) {
            /* the title runs: one at a time, the driver's allocator is the drawing thread's as well */
            if (want && vk_ia_make_one()) { vk_ia_sleep(3); continue; }
            if (!told) {
                told = 1;
                fprintf(stderr, "[ahead] %u render targets made while the title runs (the list says %u, the rest is there)%s\n", s_ia.made, want,
                        s_ia.set.dn ? "; a screen target with its images for every step of the dynamic resolution" : "");
            }
            vk_ia_sleep(25);
            continue;
        }
        if (!written && now - world > VK_IA_REC_NS) {
            written = 1;
            vk_ia_lock(); s_ia.written = 1; vk_ia_unlock();
            if (file) vk_ia_write(path);
        }
        if (now - world > VK_IA_FREE_NS) {
            vk_ia_free_ready();
            fprintf(stderr, "[ahead] render targets: %u made ahead, %u taken, %u given back, %u created in play's first seconds\n",
                    s_ia.made, s_ia.taken, s_ia.freed, s_ia.on_demand);
            break;
        }
        vk_ia_sleep(100);
    }
    __atomic_store_n(&s_ia.alive, 0, __ATOMIC_RELEASE);
}
static void vk_ia_join(u32 ms)
{
    __atomic_store_n(&s_ia.quit, 1, __ATOMIC_RELEASE);
    for (u32 t = 0; t < ms && __atomic_load_n(&s_ia.alive, __ATOMIC_ACQUIRE); t += 2u) vk_ia_sleep(2);
}
static void vk_ia_atexit(void) { vk_ia_join(300); }
#ifdef _WIN32
static DWORD WINAPI vk_ia_main(LPVOID a) { (void)a; vk_ia_run(); return 0; }
#else
static void* vk_ia_main(void* a) { (void)a; vk_ia_run(); return NULL; }
#endif
/* At the end of vk_eng_init: no image of the engine exists yet, so all are counted */
static void vk_ia_begin(void)
{
    if (s_ia.on) return;
    const char* e = getenv("PS3_VK_TARGETS_AHEAD");
    s_ia.on = e && *e == '0' ? -1 : 1;
    fprintf(stderr, "[ahead] the world's render targets are made %s (PS3_VK_TARGETS_AHEAD)\n",
            s_ia.on > 0 ? "while the title runs, from the last session's list" : "by the first frame that wants them");
}
/* the title runs (or the world is here already): the settings are what they will be, its own images are counted */
static void vk_ia_start(void)
{
    s_ia.started = 1;
    vk_ia_settings(&s_ia.set);
    vk_ia_sig(s_ia.sig, sizeof s_ia.sig, &s_ia.set);
    s_ia.alive = 1;
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 256u << 10, vk_ia_main, NULL, CREATE_SUSPENDED, NULL);
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); ResumeThread(h); CloseHandle(h); }
    else s_ia.alive = 0;
#else
    pthread_t t;
    if (pthread_create(&t, NULL, vk_ia_main, NULL)) s_ia.alive = 0;
    else pthread_detach(t);
#endif
    if (s_ia.alive) atexit(vk_ia_atexit);
}
/* before the device or the engine's objects go: what is still waiting here goes too */
static void vk_ia_stop(void)
{
    if (s_ia.on <= 0) return;
    vk_ia_join(5000);
    if (!__atomic_load_n(&s_ia.alive, __ATOMIC_ACQUIRE)) vk_ia_free_ready();
    s_ia.on = -1;
}
/* At each present, on the backend's thread */
static __attribute__((noinline)) void vk_ia_tick(void)
{
    if (__builtin_expect(s_ia.on <= 0 || s_ia.world_ns, 1)) return;
    const int world = rsx_vulkan_backend_guest_draws() >= VK_IA_WORLD;
    if (!s_ia.started && (++s_ia.frames >= 60u || world)) vk_ia_start();
    vk_ia_lock();
    const u32 here = s_ia.in_frame;
    s_ia.in_frame = 0;
    if (world) {
        for (u32 i = 0; i < s_ia.nk; i++) s_ia.k[i].peak = s_ia.k[i].used;
        s_ia.world_ns = ps3_ft_now();
    }
    vk_ia_unlock();
    if (world) fprintf(stderr, "[ahead] the world's first frame: %u render targets were waiting for it, %u taken, %u made in it\n", s_ia.made, s_ia.taken, here);
}
#endif
