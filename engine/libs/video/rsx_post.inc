/*
 * (post) The draw engine's side of transparent effects and post processing. Included by rsx_draw_engine.c right
 * before sink_end_body. The knobs and the rules are in rsx_post_table.h, the passes in vk_post.inc.
 *
 * post_pre() looks at every draw before the engine does any work for it, and answers 1 when the draw is done with:
 *
 *   dead draws     no colour, depth or stencil written (PS3_POST_DEAD). The coronas' visibility tests: the report
 *                  they count for always answers "visible" in this port. Each ended the pass it sat between.
 *   soft layer     draws into the effects target F (the game's 512x288 at 0xB9E000) that are soft go into a smaller
 *                  target L with a depth of its own, put over F before anything that must lie on top of them and
 *                  before F is read (PS3_FX_LAYER*). L lives at an address no guest target has (ENG_SOFT_OFF).
 *   unseen sprites a draw of particles none of which can reach a pixel, or that nearer ones hide (PS3_FX_SKIP, _STACK)
 *   pass chains    runs of the game's own full-screen passes that one pass replaces (PS3_POST_DOFDOWN, _BLOOM, _BLUR).
 *                  A chain is watched for 8 whole frames first; anything that reads a picture the chain no longer
 *                  makes, or a run that goes another way, ends it for the session: the game's passes from then on.
 *
 * Returning 1 before dl_begin is right: the walker's register mask keeps adding up, so the next draw sees every
 * change. Whenever what the registers mean changes (the route into L, a pass of ours), s_dl_ev++ makes the next draw
 * look everything up again.
 */
#define PO_REG(m) (g.rsx.regs[(m) >> 2])
#ifdef RSX_POST_TEST                    /* test_rsx_post_engine.c: which of the game's programs its own stand for */
extern u64 g_po_test_fp, g_po_test_vp;
extern int g_po_test_mode, g_po_test_cls;       /* >= 0: the layer's mode, the class of every effects draw (test_pc_draws_engine.c) */
#define PO_FP(h) (g_po_test_fp ? g_po_test_fp : (h))
#define PO_VP(h) (g_po_test_vp ? g_po_test_vp : (h))
#else
#define PO_FP(h) (h)
#define PO_VP(h) (h)
#endif
static void po_sync(void);
#include "pc_fx_screen.h"

/* pc/fx, pc/arcs: a vertex address with no guest data behind it. Fills `b` in guest pixels (rsx_fx_box adds a world
 * box) and returns 1, or 0 when it does not know the address. */
int (*g_rsx_post_ext)(u32 vertex_address, u32 count, const rsx_fx_view* v, rsx_fx_bounds* b) = NULL;

typedef struct { u32 loc, off, fmt, w, h, frame; u8 ok, mips; rsx_fx_texstat m[12]; } po_tex;
#define PO_TEX 96u
#define PO_BLURS 12u
typedef struct { u32 loc, s, t; u16 w, h; u32 clean, frame, src; u8 live, dead, half; } po_blur;
static struct {
    int   have;                         /* the backend has the passes */
    rsx_be_post_caps caps;
    int   np;                           /* the native executor asks first (post_np) */
    /* the effects target */
    u32   key[6], other[6];             /* registers of the last target that was / was not F */
    int   key_ok, other_ok;
    u32   loc, off, w, h, zloc, zoff;
    u32   frame; int fresh;             /* a new batch starts at the next draw into F */
    u32   fkq, lkq;
    int   can;
    u64   zkey;                         /* the depth L's is made of */
    rsx_fx_layer la;
    rsx_fx_stack st;
    rsx_fx_view view;
    po_tex tex[PO_TEX]; u32 n_tex, tex_frame;
    /* the pass chains */
    int   open;                         /* a chain has begun and not ended */
    rsx_be_post run;                    /* the merged pass being put together */
    po_blur blur[PO_BLURS]; u32 n_blur;
    int   bl;                           /* the pair whose first half was seen, else -1 */
    u8    owner[ENG_MAX_SURFACES];      /* whose picture s_po_gone's bit is */
    u64   to_gone, to_made;
    /* counts */
    u64   n_dead, n_f, n_skip, n_hidden, n_up, n_zd, n_run[3], n_gone;
    int   stats;
} s_po = { .bl = -1 };

static const rsx_chain_step k_po_dof[4] = {
    { 0x30369c57cd951d17ull, 1280, 720, 0x01000000u, 0 }, { 0x67de822cd6878355ull, 1280, 180, 0x01000000u, 0 },
    { 0x67de822cd6878355ull, 1280, 180, 0x00010101u, 0 }, { 0xe6ffee402389db0aull, 320, 180, 0x01010101u, 0 } };
static const rsx_chain_step k_po_bloom[3] = {
    { 0x1fee50e6424f17f9ull, 1280, 720, 0x01010101u, 1 }, { 0xe6ffee402389db0aull, 320, 180, 0x01010101u, 0 },
    { 0x76c22dbce2a0342eull, 320, 180, 0x00010101u, 0 } };
#define PO_BLUR_FP 0x53b52e72a54d8e27ull
enum { PO_DOF, PO_BLOOM, PO_CHAINS };
static rsx_chain s_poc[PO_CHAINS] = { { .s = k_po_dof, .n = 4, .need = 8 }, { .s = k_po_bloom, .n = 3, .need = 8 } };
static const char* const k_poc_name[PO_CHAINS] = { "depth of field source", "glow source" };

static inline float po_f(u32 u) { float f; memcpy(&f, &u, 4); return f; }
static inline float po_vpc(u32 r, u32 k) { return po_f(g.rsx.constants[r & 511u][k]); }
static void po_np(void) { s_po.np = s_prt.on || s_po.la.pending || s_po.la.active || s_po.open || (s_po.to_gone | s_po.to_made); }
/* nothing the engine kept of the last draw holds */
static void po_event(void) { s_dl_ev++; }

/* ---- pictures a chain no longer makes ------------------------------------- */
/* Both are noted at a draw and hold from the next one on (po_settle): the draw's own reads come in between, and the last
 * step of a chain reads what the one before made. */
static void po_gone(u32 slot, u32 who) { if (slot < ENG_MAX_SURFACES) { s_po.to_gone |= 1ull << slot; s_po.owner[slot] = (u8)who; } }
static void po_settle(void)
{
    if (!(s_po.to_gone | s_po.to_made)) return;
    s_po_gone = (s_po_gone & ~s_po.to_made) | s_po.to_gone;
    if (s_po.to_gone) po_event();       /* a draw that would keep the last one's textures looks them up again */
    s_po.to_gone = s_po.to_made = 0;
}
/* something reads one of them (sink_bind_textures, eng_present) */
static void po_gone_read(u32 slot)
{
    const u32 who = s_po.owner[slot];
    s_po_gone &= ~(1ull << slot);
    s_po.n_gone++;
    u32* clean; const char* name; int live;
    if (who < PO_CHAINS) {
        rsx_chain* c = &s_poc[who];
        live = c->live; name = k_poc_name[who]; c->clean = 0; clean = NULL; c->live = 0;
        if (live) c->dead = 1;
    } else {
        po_blur* b = &s_po.blur[(who - PO_CHAINS) % PO_BLURS];
        live = b->live; name = "glow blur"; clean = &b->clean; b->live = 0;
        if (live) b->dead = 1;
    }
    if (clean) *clean = 0;
    if (live) fprintf(stderr, "[post] %s: the game reads a picture (0x%08X %ux%u) the merged pass does not make: its own passes from now on\n",
                      name, g.surfaces[slot].offset, g.surfaces[slot].w, g.surfaces[slot].h);
}

/* A pass that reaches every pixel of its target, and only by its colour: what the merged passes assume. */
static int po_whole_but_alpha(void)
{
    const u32 sh = PO_REG(M_SCISSOR_HORIZONTAL), sv = PO_REG(M_SCISSOR_VERTICAL), rh = PO_REG(0x0200u), rv = PO_REG(0x0204u);
    const u32 w = rh >> 16, h = rv >> 16;
    rsx_dsp_viewport vp;
    if ((rh | rv) & 0xFFFFu || (sh | sv) & 0xFFFFu || (sh >> 16) < w || (sv >> 16) < h || !w || !h) return 0;
    rsx_dsp_get_viewport(&g.rsx, &vp);
    return !PO_REG(M_STENCIL_TEST_ENABLE) && !PO_REG(M_DEPTH_BOUNDS_ENABLE) && !PO_REG(0x0374u) &&
           (!PO_REG(M_DEPTH_TEST_ENABLE) || PO_REG(M_DEPTH_FUNC) == 0x0207u) &&
           2.0f * fabsf(vp.scale[0]) == (float)w && 2.0f * fabsf(vp.scale[1]) == (float)h;
}
#ifdef ST_STALE_TEST
static int st_no_alpha_test(void);
static int po_whole(void) { return st_no_alpha_test() && po_whole_but_alpha(); }     /* the test build merges in the city too */
#else
static int po_whole(void) { return !PO_REG(M_ALPHA_TEST_ENABLE) && po_whole_but_alpha(); }
#endif
/* few enough vertices to be a full-screen triangle or quad */
static int po_small(void)
{
    if (dc.inl) return dc.inl_bytes <= 6u * 64u;
    if (dc.n_arr + dc.n_idx != 1u) return 0;
    const u32 n = dc.n_arr ? dc.arr[0].count : dc.idx[0].count;
    return n >= 3u && n <= 6u;
}
/* The whole of the bound target is made again (a clear, or a full-screen pass that keeps nothing). */
static void po_made(void)
{
    const u32 off = PO_REG(PO_REG(0x0220u) == CELL_GCM_SURFACE_TARGET_1 ? 0x0218u : 0x0210u), w = PO_REG(0x0200u) >> 16, h = PO_REG(0x0204u) >> 16;
    for (u64 m = s_po_gone; m; m &= m - 1u) {
        const u32 i = (u32)__builtin_ctzll(m);
        if (g.surfaces[i].offset == off && g.surfaces[i].w == w && g.surfaces[i].h == h) s_po.to_made |= 1ull << i;
    }
}

/* ---- the soft layer -------------------------------------------------------- */
static int po_zslot(u32 loc, u32 off)
{
    for (u32 i = 0; i < g.n_zdepths; i++) if (g.zdepths[i].handle && g.zdepths[i].location == loc && g.zdepths[i].offset == off) return (int)i;
    return -1;
}
static u32 po_zkq(const eng_zdepth* z) { return z->kq > 4u ? z->kq : 4u; }
static u32 po_soft(u32 off) { return ENG_SOFT_OFF | (off & 0x0FFFFFFFu); }
static void po_route(int on)
{
    if (s_prt.on == on) return;
    s_prt.on = on;
    po_event();
}
/* L and its depth: made with the first batch of effects of a session (or when F's size changes), and with them, by
 * the backend, their images for every resolution step */
static int po_layer_targets(u32* l, u32* lz)
{
    *l = eng_surface_get_kq(s_po.loc, po_soft(s_po.off), s_po.w, s_po.h, RSX_BE_FMT_R8G8B8A8, s_po.lkq, 0);
    *lz = eng_zdepth_get(s_po.zloc, po_soft(s_po.zoff), eng_fxres_px(s_po.w, s_po.lkq), eng_fxres_px(s_po.h, s_po.lkq));
    return *l != ENG_INVALID && *lz != ENG_INVALID;
}
static u32 po_f_slot(void) { return eng_surface_get(s_po.loc, s_po.off, s_po.w, s_po.h, RSX_BE_FMT_R8G8B8A8); }
/* L over F. The box is the last one the layer's rule gave (rsx_fx_layer_take). */
static void po_layer_up(void)
{
    po_route(0);
    u32 l, lz;
    const u32 f = po_f_slot();
    const int fz = po_zslot(s_po.zloc, s_po.zoff);
    if (f == ENG_INVALID || fz < 0 || !po_layer_targets(&l, &lz)) return;
    rsx_be_post p;
    memset(&p, 0, sizeof p);
    p.prog = RSX_BE_POST_LAYER_UP;
    p.out = g.surfaces[f].handle; p.out_w = eng_fxres_px(s_po.w, s_po.fkq); p.out_h = eng_fxres_px(s_po.h, s_po.fkq);
    p.in[0] = g.surfaces[l].handle; p.in[1] = g.zdepths[lz].handle; p.in[2] = g.zdepths[fz].handle;
    p.in_w[0] = p.in_w[1] = eng_fxres_px(s_po.w, s_po.lkq); p.in_h[0] = p.in_h[1] = eng_fxres_px(s_po.h, s_po.lkq);
    p.in_w[2] = p.out_w; p.in_h[2] = p.out_h;
    p.zin = 6u;
    p.c[0][0] = 48.0f;
    const float k = (float)s_po.fkq * 0.25f, *b = s_po.la.f;       /* a texel of L reaches one guest pixel further */
    const float x0 = b[0] - 1.0f, y0 = b[1] - 1.0f, x1 = b[2] + 1.0f, y1 = b[3] + 1.0f;
    p.x0 = x0 > 0.0f ? (u32)(x0 * k) : 0u; p.y0 = y0 > 0.0f ? (u32)(y0 * k) : 0u;
    p.x1 = x1 * k < (float)p.out_w ? (u32)(x1 > 0.0f ? x1 * k : 0.0f) + 1u : p.out_w;
    p.y1 = y1 * k < (float)p.out_h ? (u32)(y1 > 0.0f ? y1 * k : 0.0f) + 1u : p.out_h;
    pcd_be()->post_run(g.be->user, &p);
    s_po.n_up++;
    po_event();
}
/* the layer's first draw since it was last put down: empty it, and its depth when F's changed */
static int po_layer_start(void)
{
    u32 l, lz;
    const int fz = po_zslot(s_po.zloc, s_po.zoff);
    if (fz < 0 || !g.zdepths[fz].had_write || po_zkq(&g.zdepths[fz]) != s_po.fkq || !po_layer_targets(&l, &lz)) return 0;
    static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    pcd_be()->clear_color(g.be->user, g.surfaces[l].handle, zero);
    const u64 key = ((u64)g.zdepths[fz].stamp << 32 | (g.zdepths[fz].handle ^ g.zdepths[lz].handle << 13)) + (u64)g.frames * 0x9E3779B97F4A7C15ull + s_po.lkq;
    if (key != s_po.zkey) {
        rsx_be_post p;
        memset(&p, 0, sizeof p);
        p.prog = RSX_BE_POST_ZDOWN;
        p.out = g.zdepths[lz].handle; p.out_w = eng_fxres_px(s_po.w, s_po.lkq); p.out_h = eng_fxres_px(s_po.h, s_po.lkq);
        p.in[0] = g.zdepths[fz].handle; p.in_w[0] = eng_fxres_px(s_po.w, s_po.fkq); p.in_h[0] = eng_fxres_px(s_po.h, s_po.fkq);
        p.zin = 1u;
        p.c[0][0] = (float)rsx_post_knob(RSX_PK_ZMIX);
        pcd_be()->post_run(g.be->user, &p);
        eng_zdepth* z = &g.zdepths[lz];
        z->cleared = 1; z->had_write = 1; z->stamp = ++s_surf_clock; z->kq = (u8)s_po.lkq;
        z->snapshot_valid = 0; z->crop_z_valid = 0; z->snapshot_rgba_valid = 0; z->crop_valid = 0;
        s_po.zkey = key;
        s_po.n_zd++;
    }
    s_prt.loc = s_po.loc; s_prt.off = po_soft(s_po.off); s_prt.zoff = po_soft(s_po.zoff);
    s_prt.fzloc = s_po.zloc; s_prt.fzoff = s_po.zoff; s_prt.kq = s_po.lkq;
    po_event();
    return 1;
}
/* what the layer holds goes into F now, and draws go where the registers say */
static void po_sync(void)
{
    if (rsx_fx_layer_take(&s_po.la)) po_layer_up();
    po_route(0);
    po_np();
}
/* The layer's targets, made the first time F is cleared or drawn into (a session's first frame with a world in it),
 * whether the layer is used or not: nothing is made when the first explosion comes. */
static int po_prepare(void)
{
    const u32 f = po_f_slot();
    s_po.fkq = f != ENG_INVALID && g.surfaces[f].kq > 4u ? g.surfaces[f].kq : 4u;
    const u32 q = (s_po.fkq * (u32)rsx_post_knob(RSX_PK_LAYER_RES) + 50u) / 100u;
    s_po.lkq = q < 4u ? 4u : q;
    u32 a, b;
    return s_po.have && rsx_post_knob(RSX_PK_LAYER) > 0 && f != ENG_INVALID && s_po.lkq < s_po.fkq && po_layer_targets(&a, &b);
}
/* Before a frame's first draw into F, and only then: whether the layer is used follows from the frame before it. (The
 * game writes F's depth first and clears its colour after that; the clear only empties the layer.) */
static void po_batch(void)
{
    s_po.fresh = 0; s_po.frame = g.frames;
    rsx_fx_layer* l = &s_po.la;
    l->mode = s_po.have ? rsx_post_knob(RSX_PK_LAYER) : 0;
#ifdef RSX_POST_TEST
    if (s_po.have && g_po_test_mode >= 0) l->mode = g_po_test_mode;
#endif
    l->on_pct = rsx_post_knob(RSX_PK_LAYER_ON); l->off_pct = rsx_post_knob(RSX_PK_LAYER_OFF);
    l->flushes = rsx_post_knob(RSX_PK_FLUSHES); l->switches = rsx_post_knob(RSX_PK_SWITCHES);
    s_po.can = po_prepare();
    rsx_fx_layer_frame(l, s_po.can);
    rsx_fx_stack_frame(&s_po.st);
}

/* A sprite texture's contrast and opacity per mip, from the guest's blocks. At most one is read a frame (256 blocks a
 * mip); until then, and for a format this does not know, the sprite prefers full size. */
static const po_tex* po_texstat(const rsx_dsp_texture* t)
{
    const u32 base = t->format & 0x9Fu;
    if (!t->enabled || t->cubemap || t->dimension == 3u || (base != 0x86u && base != 0x88u) || !t->width || !t->height) return NULL;
    po_tex* e = NULL;
    for (u32 i = 0; i < s_po.n_tex; i++)
        if (s_po.tex[i].off == t->offset && s_po.tex[i].loc == t->location && s_po.tex[i].fmt == t->format &&
            s_po.tex[i].w == t->width && s_po.tex[i].h == t->height) { e = &s_po.tex[i]; break; }
    if (e && g.frames - e->frame < 1800u) return e->ok ? e : NULL;
    if (s_po.tex_frame == g.frames) return e && e->ok ? e : NULL;
    s_po.tex_frame = g.frames;
    if (!e) {
        if (s_po.n_tex < PO_TEX) e = &s_po.tex[s_po.n_tex++];
        else { e = &s_po.tex[0]; for (u32 i = 1; i < PO_TEX; i++) if (s_po.tex[i].frame < e->frame) e = &s_po.tex[i]; }
    }
    memset(e, 0, sizeof *e);
    e->loc = t->location; e->off = t->offset; e->fmt = t->format; e->w = t->width; e->h = t->height; e->frame = g.frames;
    const u32 bb = base == 0x88u ? 16u : 8u;
    const int rows = (t->format & 0x20u) != 0;      /* linear: every level's rows are `pitch` apart */
    if (rows && t->pitch < (t->width + 3u) / 4u * bb) return NULL;
    u32 at = 0, w = t->width, h = t->height;
    for (u32 m = 0; m < 12u && m < (t->mipmaps ? t->mipmaps : 1u); m++) {
        const u32 bw = (w + 3u) / 4u, bh = (h + 3u) / 4u, span = rows ? (bh - 1u) * t->pitch + bw * bb : bw * bh * bb;
        const u8* p = eng_guest_ptr(NULL, t->location, t->offset + at, span);
        if (!p) break;
        if (!rows) e->m[m] = rsx_fx_dxt_stat(p, bw * bh, base == 0x88u, 256u);
        else {                                      /* up to 16 rows of 16 blocks */
            const u32 st = (bh + 15u) / 16u;
            float c = 0.0f, al = 0.0f; u32 n = 0;
            for (u32 y = 0; y < bh; y += st) {
                const rsx_fx_texstat q = rsx_fx_dxt_stat(p + (size_t)y * t->pitch, bw, base == 0x88u, 16u);
                if (q.alpha > 0.0f) { c += q.contrast; al += q.alpha; n++; }
            }
            if (n) { e->m[m].contrast = c / (float)n; e->m[m].alpha = al / (float)n; }
        }
        e->mips = (u8)(m + 1u);
        at += rows ? bh * t->pitch : span;
        if (w == 1u && h == 1u) break;
        w = w > 1u ? w >> 1 : 1u; h = h > 1u ? h >> 1 : 1u;
    }
    e->ok = e->mips != 0;
    return e->ok ? e : NULL;
}

/* the view of this draw's sprites */
static void po_view(void)
{
    rsx_fx_view* v = &s_po.view;
    rsx_dsp_viewport vp;
    rsx_dsp_get_viewport(&g.rsx, &vp);
    for (u32 i = 0; i < 4u; i++) for (u32 k = 0; k < 4u; k++) v->m[i][k] = po_vpc(256u + i, k);
    v->vs[0] = vp.scale[0]; v->vs[1] = vp.scale[1]; v->vt[0] = vp.translate[0]; v->vt[1] = vp.translate[1];
    v->w = (float)s_po.w; v->h = (float)s_po.h;
    const u32 sh = PO_REG(M_SCISSOR_HORIZONTAL), sv = PO_REG(M_SCISSOR_VERTICAL);
    v->sx0 = (float)(sh & 0xFFFFu); v->sx1 = v->sx0 + (float)(sh >> 16);
    v->sy0 = (float)(sv & 0xFFFFu); v->sy1 = v->sy0 + (float)(sv >> 16);
    if (!(v->sx1 < v->w)) v->sx1 = v->w;
    if (!(v->sy1 < v->h)) v->sy1 = v->h;
    const float sy = s_po.caps.scale ? *(const volatile float*)s_po.caps.scale : 1.0f;
    const float sx = s_po.caps.scale_x ? *(const volatile float*)s_po.caps.scale_x : sy;
    v->k = (float)s_po.fkq * 0.25f * (sy > 0.1f && sy < 16.0f ? sy : 1.0f);
    v->grid = sx == sy ? 0.5f : 2.0f;       /* a jittered or multisampled target moves its centres; a wide picture has two scales */
    rsx_fx_view_make(v);
}
/* the particle programs' own vertex arrays (36-byte records, twelve vertices each) */
/* 1 = in the guest's memory, 2 = (pc/fx) one of the emitters on the GPU: its packet's box */
static int po_is_cards(void)
{
    static u32 gen = ~0u, start = ~0u; static u64 hash;
    const u32 st = rsx_dsp_vp_start(&g.rsx);
    if (gen != g.rsx.vp_gen || start != st) {
        const eng_vp_memo* vp = eng_vp_current();
        hash = vp ? vp->hash : 0u; gen = g.rsx.vp_gen; start = st;
    }
    const u64 vh = PO_VP(hash);
    if (vh != 0x5fffecdd33857db1ull && vh != 0x24fde21fff2d1441ull) return 0;
    if (s_fxdraw.on) return 2;
    const u32* F = &PO_REG(0x1740u); const u32* O = &PO_REG(0x1680u);
    return F[0] == 0x000C2442u && F[3] == 0x000C2444u && F[8] == 0x000C2443u && F[10] == 0x000C2433u &&
           O[3] == O[0] + 24u && O[8] == O[0] + 16u && O[10] == O[0] + 28u && !(PO_REG(0x1FC0u) & 0x509u) &&
           !dc.n_idx && !dc.inl && dc.n_arr;
}
#define PO_CARDS_MOST 512u
/* The draw's sprites: what they cover (b), and whether every one that shows is hidden by nearer ones. 1 = known. */
static int po_cards(rsx_fx_bounds* b, const rsx_fx_state* s, float tex_alpha, int* hidden)
{
    const u32 o0 = PO_REG(0x1680u), base = (o0 & 0x7FFFFFFFu) + PO_REG(0x1738u), loc = o0 >> 31;
    const float cap = (float)rsx_post_knob(RSX_PK_STACK) * 0.1f;
    const int stack = cap > 0.0f && s->ztest && !s->zwrite;
    const int cover = stack && tex_alpha > 0.0f && rsx_fx_blend_kind(s) == RSX_FXB_COVER && (s->sfactor & 0xFFFFu) == 0x0302u;
    u32 seen = 0, hid = 0, done = 0;
    for (u32 a = 0; a < dc.n_arr; a++) {
        const u32 cnt = dc.arr[a].count;
        if (!cnt) continue;
        const u32 id = (dc.arr[a].first + dc.arr[a].base) & 0xFFFFFu, e0 = id / 12u, n = (id + cnt - 1u) / 12u - e0 + 1u;
        if ((done += n) > PO_CARDS_MOST) { b->wild = 1; break; }
        const u8* p = eng_guest_ptr(NULL, loc, base + e0 * 36u, n * 36u);
        if (!p) return 0;
        for (u32 i = 0; i < n; i++, p += 36) {
            float box[6], core[4];
            const int r = rsx_fx_card(&s_po.view, p, b, box, core);
            if (r != 1) continue;
            seen++;
            if (!stack) continue;
            rsx_fx_tiles t;
            rsx_fx_tiles_make(&t, box[0], box[1], box[2], box[3], s_po.view.w, s_po.view.h);
            hid += (u32)rsx_fx_stack_hidden(&s_po.st, &t, box[4], cap);
            /* it covers only as much as is certain: 0.7 of its colour's alpha times its texture's mean times its two
             * 0..1 numbers, and not at all near the camera, where the game fades it */
            if (cover && box[4] > 0.5f * (box[5] - box[4]) + 200.0f) {
                const float k1 = rsx_fx_beh(p + 30), k2 = rsx_fx_beh(p + 32);
                if (k1 > 0.0f && k1 <= 1.0f && k2 > 0.0f && k2 <= 1.0f)
                    rsx_fx_stack_add(&s_po.st, core, box[5], (float)p[27] * (0.7f / 255.0f) * tex_alpha * k1 * k2, s_po.view.w, s_po.view.h);
            }
        }
    }
    *hidden = stack && seen && hid == seen && !b->wild;
    return 1;
}

/* A draw into the effects target. 1 = done with. */
static int po_fx_draw(void)
{
    if (s_po.fresh || s_po.frame != g.frames) { po_sync(); po_batch(); }
    const int k_skip = rsx_post_knob(RSX_PK_SKIP);
    s_po.n_f++;
    if (!s_po.la.active && s_po.la.mode <= 0 && !k_skip && rsx_post_knob(RSX_PK_STACK) <= 0) { po_route(0); return 0; }
    rsx_fx_state s;
    s.blend = PO_REG(M_BLEND_ENABLE); s.sfactor = PO_REG(M_BLEND_SFACTOR); s.dfactor = PO_REG(M_BLEND_DFACTOR);
    s.equation = PO_REG(M_BLEND_EQUATION); s.cmask = PO_REG(M_COLOR_MASK); s.targets = PO_REG(0x0220u); s.logicop = PO_REG(0x0374u);
    s.stencil = PO_REG(M_STENCIL_TEST_ENABLE) | PO_REG(M_DEPTH_BOUNDS_ENABLE);
    s.ztest = PO_REG(M_DEPTH_TEST_ENABLE); s.zfunc = PO_REG(M_DEPTH_FUNC); s.zwrite = PO_REG(M_DEPTH_WRITE);
    rsx_fx_bounds b;
    rsx_fx_bounds_init(&b);
    int known = 0, hidden = 0;
    float detail = 999.0f;
    const int cards = po_is_cards();
    if (cards) {
        po_view();
        const rsx_dsp_texture* u = eng_draw_textures();
        const po_tex* t = po_texstat(&u[1]);
        const u32 va = (PO_REG(0x1680u) & 0x7FFFFFFFu) + PO_REG(0x1738u);
        if (cards == 2) known = pc_fx_screen(&s_fxbox[s_fxdraw.handle & (PC_FX_SLOTS - 1u)], (float)(s_fxdraw.end - s_fxdraw.start) / (float)PC_FX_WHOLE, &s_po.view, &b);
        else known = po_cards(&b, &s, t ? t->m[0].alpha : 0.0f, &hidden);
        if (!known && cards == 1 && g_rsx_post_ext) { rsx_fx_bounds_init(&b); known = g_rsx_post_ext(va, dc.n_arr ? dc.arr[0].count : 0u, &s_po.view, &b); hidden = 0; }
        if (known && t) {
            /* c[463] = the sprite sheet's columns and rows, and one over each */
            const float cols = po_vpc(463u, 0), inv = po_vpc(463u, 2);
            const float one = cols >= 1.0f && cols <= 64.0f && fabsf(cols * inv - 1.0f) < 0.01f ? cols : 1.0f;
            const int m = rsx_fx_mip((float)t->w / one, b.big);
            detail = m < 0 ? 0.0f : t->m[m < t->mips ? m : t->mips - 1].contrast;
        }
        /* a draw that reads F itself stays where it is */
        const u32 reads = eng_fp_tex_mask();
        for (u32 i = 0; known && i < RSX_BE_MAX_TEXTURES; i++)
            if (u[i].enabled && (reads >> i & 1u) && u[i].offset == s_po.off && u[i].location == s_po.loc) { known = 0; hidden = 0; }
    }
    rsx_fx_draw d;
    memset(&d, 0, sizeof d);
    d.cls = rsx_fx_class(&s, known, &b, detail, k_skip, rsx_post_knob(RSX_PK_THIN), rsx_post_knob(RSX_PK_DETAIL));
    if (hidden && rsx_fx_state_ok(&s)) { d.cls = RSX_FX_SKIP; s_po.n_hidden++; }
    d.kind = rsx_fx_blend_kind(&s);
    d.zwrite = s.ztest && s.zwrite;
    if (known && !b.wild && b.shown) {
        rsx_fx_tiles_make(&d.tiles, b.x0, b.y0, b.x1, b.y1, (float)s_po.w, (float)s_po.h);
        d.x0 = b.x0; d.y0 = b.y0; d.x1 = b.x1; d.y1 = b.y1; d.area = b.area;
    } else {
        rsx_fx_tiles_all(&d.tiles);
        d.x1 = (float)s_po.w; d.y1 = (float)s_po.h; d.area = known && b.wild ? 1.0f + b.area : 0.0f;
    }
#ifdef RSX_POST_TEST
    if (g_po_test_cls >= 0) d.cls = g_po_test_cls;
#endif
    const int was = s_po.la.pending;
    const u32 a = rsx_fx_layer_draw(&s_po.la, &d);
    if (a & RSX_LA_SKIP) { s_po.n_skip++; return 1; }
    if (a & RSX_LA_FLUSH) po_layer_up();
    if (a & RSX_LA_LAYER) {
        if (!was && !po_layer_start()) { rsx_fx_layer_empty(&s_po.la); s_po.la.closed = 1; po_route(0); }    /* no depth to test against: not this batch */
        else po_route(1);
    } else po_route(0);
    po_np();
    return 0;
}
/* Is the target of this draw the effects target? Six registers decide; decoded only when they change. */
static int po_is_f(void)
{
    const u32 k[6] = { PO_REG(0x0210u), PO_REG(0x0194u) ^ PO_REG(0x0220u) << 28, PO_REG(0x0200u), PO_REG(0x0204u), PO_REG(0x0214u), PO_REG(0x0198u) };
    if (s_po.other_ok && !memcmp(k, s_po.other, sizeof k)) return 0;
    if (s_po.key_ok && !memcmp(k, s_po.key, sizeof k)) return 1;
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.color_target == CELL_GCM_SURFACE_TARGET_0 && eng_surface_format(sf.color_format) == RSX_BE_FMT_R8G8B8A8 &&
        eng_fxres_listed(sf.color_offset[0], sf.clip_w, sf.clip_h)) {
        if (s_po.loc != sf.color_location[0] || s_po.off != sf.color_offset[0] || s_po.w != sf.clip_w || s_po.h != sf.clip_h ||
            s_po.zloc != sf.zeta_location || s_po.zoff != sf.zeta_offset) {
            po_sync();                      /* another effects target or depth: the last one's layer goes down first */
            s_po.fresh = 1;
        }
        s_po.loc = sf.color_location[0]; s_po.off = sf.color_offset[0]; s_po.w = sf.clip_w; s_po.h = sf.clip_h;
        s_po.zloc = sf.zeta_location; s_po.zoff = sf.zeta_offset;
        memcpy(s_po.key, k, sizeof k); s_po.key_ok = 1;
        return 1;
    }
    memcpy(s_po.other, k, sizeof k); s_po.other_ok = 1;
    return 0;
}

/* ---- pass chains ------------------------------------------------------------ */
static void po_chain_end(void)
{
    for (int i = 0; i < PO_CHAINS; i++)
        if (rsx_chain_other(&s_poc[i]))
            fprintf(stderr, "[post] %s: the game's passes went another way: its own passes from now on\n", k_poc_name[i]);
    if (s_po.bl >= 0) {
        po_blur* b = &s_po.blur[s_po.bl];
        if (b->live) { b->dead = 1; b->live = 0;
            fprintf(stderr, "[post] glow blur 0x%08X %ux%u: only half of the pair came: the game's own passes from now on\n", b->s, b->w, b->h); }
        b->clean = 0; b->half = 0; s_po.bl = -1;
    }
    s_po.open = 0;
}
/* the surface a texture unit reads, by the engine's rule (the same size, else the newest) */
static int po_unit_surface(const rsx_dsp_texture* t)
{
    int best = -1;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->location != t->location || s->offset != t->offset) continue;
        if (best < 0) { best = (int)i; continue; }
        const int f = s->w == t->width && s->h == t->height, bf = g.surfaces[best].w == t->width && g.surfaces[best].h == t->height;
        if (f > bf || (f == bf && s->stamp > g.surfaces[best].stamp)) best = (int)i;
    }
    return best;
}
static int po_in(u32 slot, const rsx_dsp_texture* t)
{
    const int i = po_unit_surface(t);
    if (i < 0) return 0;
    if (s_po_gone >> i & 1u) { po_gone_read((u32)i); return 0; }        /* another chain did not make it */
    const u32 q = g.surfaces[i].kq > 4u ? g.surfaces[i].kq : 4u;
    s_po.run.in[slot] = g.surfaces[i].handle;
#ifdef ST_STALE_TEST
    s_po.run.in[slot] = st_stale_read(s_po.run.in[slot], 1);
#endif
    s_st_read |= 1ull << i;                                             /* (#194) */
    s_po.run.in_w[slot] = eng_fxres_px(g.surfaces[i].w, q); s_po.run.in_h[slot] = eng_fxres_px(g.surfaces[i].h, q);
    return 1;
}
static int po_near(float a, float b) { return fabsf(a - b) < 1e-4f; }
/* Is this draw step `at` of chain `i` as the merged pass assumes it? What it needs of the draw is kept in s_po.run. */
static int po_step(int i, int at, const eng_fp_memo* fp)
{
    const rsx_dsp_texture* u = eng_draw_textures();
    const u32 bl = PO_REG(M_BLEND_ENABLE), sf = PO_REG(M_BLEND_SFACTOR), df = PO_REG(M_BLEND_DFACTOR);
    rsx_be_post* p = &s_po.run;
    if (!at) { memset(p, 0, sizeof *p); p->prog = i == PO_DOF ? RSX_BE_POST_DOF : RSX_BE_POST_BLOOM; }
#define PO_FC(n, k) po_f(fp->constants.values[n][k])
    if (PO_FP(fp->structural) == 0xe6ffee402389db0aull) {              /* four taps a guest pixel to each side, a quarter each */
        for (u32 k = 0; k < 4u; k++) if (!po_near(fabsf(po_vpc(463u + k, 0)), 1.0f / 1280.0f) || !po_near(fabsf(po_vpc(463u + k, 1)), 1.0f / 720.0f) || !po_near(po_vpc(463u + k, 2), 0.25f)) return 0;
    }
    /* each step reads what the one before made */
    if (i == PO_DOF ? at == 1 || at == 3 : at == 1) if (u[0].offset != s_poc[i].off[at - 1]) return 0;
    if (i == PO_DOF) {
        if (bl) return 0;
        if (at == 0) {
            const int z = po_zslot(u[0].location, u[0].offset);
            if (z < 0 || !g.zdepths[z].had_write || po_zkq(&g.zdepths[z]) != 4u || u[0].width != 1280u || u[0].height != 720u) return 0;
            p->in[1] = g.zdepths[z].handle; p->in_w[1] = 1280u; p->in_h[1] = 720u; p->zin = 2u;
        } else if (at == 2) { if (u[0].width != 1280u || u[0].height != 720u || !po_in(0, &u[0])) return 0; }
        return 1;
    }
    if (at == 0) {
        if (!bl || (sf & 0xFFFFu) != 0x0302u || df || fp->constants.count < 2u || !po_in(0, &u[0])) return 0;
        for (u32 k = 0; k < 4u; k++) { p->c[0][k] = PO_FC(0, k); p->c[1][k] = PO_FC(1, k); }
    } else if (at == 1) { if (bl) return 0; }
    else {
        if (!bl || (sf & 0xFFFFu) != 1u || (df & 0xFFFFu) != 0x0303u || fp->constants.count < 2u || !po_in(1, &u[0])) return 0;
        p->c[2][0] = PO_FC(0, 0);
        for (u32 k = 0; k < 3u; k++) p->c[3][k] = PO_FC(1, k);
    }
    for (u32 r = 0; r < 4u; r++) for (u32 k = 0; k < 4u; k++) if (!(fabsf(p->c[r][k]) < 1e6f)) return 0;
    return 1;
#undef PO_FC
}
static void st_swap(u32 a, u32 b);          /* (#194) rsx_steps.inc */
static void po_run_pass(u32 slot)
{
    rsx_be_post* p = &s_po.run;
    const u32 q = g.surfaces[slot].kq > 4u ? g.surfaces[slot].kq : 4u;
    if (ST_ON) st_write(slot, 1);           /* (#194) */
    p->out = g.surfaces[slot].handle;
    p->out_w = eng_fxres_px(g.surfaces[slot].w, q); p->out_h = eng_fxres_px(g.surfaces[slot].h, q);
    pcd_be()->post_run(g.be->user, p);
    s_po_gone &= ~(1ull << slot);
    po_event();
}
/* One of the two passes of a blur: across from S into T, then down from T into S. Merged: one pass from S into T, then
 * the two targets change places, so that S's address holds the result. */
static int po_blur_draw(const rsx_dsp_surface* sf, u32 slot, int on)
{
    const rsx_dsp_texture* u = eng_draw_textures();
    const int in = po_unit_surface(&u[0]);
    const u32 w = sf->clip_w, h = sf->clip_h;
    if (in < 0 || g.surfaces[in].w != w || g.surfaces[in].h != h || (u32)in == slot || PO_REG(M_BLEND_ENABLE) ||
        g.surfaces[in].fmt != g.surfaces[slot].fmt || g.surfaces[in].keep != g.surfaces[slot].keep || g.surfaces[in].kq != g.surfaces[slot].kq) { po_chain_end(); return 0; }
    float t[5][4];
    float sx = 0.0f, sy = 0.0f;
    for (u32 k = 0; k < 5u; k++) {
        for (u32 j = 0; j < 4u; j++) { t[k][j] = po_vpc(462u + k, j); if (!(fabsf(t[k][j]) < 1e3f)) { po_chain_end(); return 0; } }
        sx += fabsf(t[k][0]); sy += fabsf(t[k][1]);
    }
    if (s_po.bl >= 0) {
        po_blur* b = &s_po.blur[s_po.bl];
        if (b->loc == sf->color_location[0] && b->s == g.surfaces[slot].offset && b->t == g.surfaces[in].offset && b->w == w && b->h == h && sx < 1e-6f) {
            const u32 who = (u32)PO_CHAINS + (u32)s_po.bl;
            s_po.bl = -1; s_po.open = 0; b->half = 0;
            b->frame = g.frames;
            if (!b->live) { if (b->clean < 1000000u) b->clean++; po_gone((u32)in, who); return 0; }
            memcpy(s_po.run.c[5], t, sizeof t);
            if (s_st_on) st_write(slot, 1);         /* (#194) S has another image for this step: no change of places */
            if (g.surfaces[slot].handle != b->src) po_run_pass(slot);
            else {
                po_run_pass((u32)in);               /* T, reading S (kept from the first half) */
                const u32 hd = g.surfaces[in].handle;
                g.surfaces[in].handle = g.surfaces[slot].handle; g.surfaces[slot].handle = hd;
                if (s_st_on) st_swap((u32)in, slot);
                s_surf_gen++;
            }
            po_gone((u32)in, who);
            s_po.n_run[2]++;
            return 1;
        }
        po_chain_end();
    }
    if (sy > 1e-6f) return 0;                       /* a pass down with no pass across before it */
    int at = -1;
    for (u32 i = 0; i < s_po.n_blur; i++)
        if (s_po.blur[i].loc == sf->color_location[0] && s_po.blur[i].s == g.surfaces[in].offset && s_po.blur[i].t == g.surfaces[slot].offset &&
            s_po.blur[i].w == w && s_po.blur[i].h == h) { at = (int)i; break; }
    if (at < 0) {
        if (s_po.n_blur >= PO_BLURS) return 0;
        at = (int)s_po.n_blur++;
        memset(&s_po.blur[at], 0, sizeof s_po.blur[0]);
        s_po.blur[at].loc = sf->color_location[0]; s_po.blur[at].s = g.surfaces[in].offset; s_po.blur[at].t = g.surfaces[slot].offset;
        s_po.blur[at].w = (u16)w; s_po.blur[at].h = (u16)h;
    }
    po_blur* b = &s_po.blur[at];
    b->live = on && !b->dead && b->clean >= 8u;
    s_po.bl = at; s_po.open = 1; b->half = 1;
    if (!b->live) return 0;
    memset(&s_po.run, 0, sizeof s_po.run);
    s_po.run.prog = RSX_BE_POST_BLUR;
    if (!po_in(0, &u[0])) { b->live = 0; return 0; }
    b->src = g.surfaces[in].handle;
    memcpy(s_po.run.c[0], t, sizeof t);
    return 1;
}
/* A full-screen pass (3..6 vertices, no depth written) */
static int po_pass_draw(void)
{
    const eng_vp_memo* vp = NULL; const eng_fp_memo* fp = NULL;
    if (!eng_guest_programs(&vp, &fp) || !fp) { if (s_po.open) po_chain_end(); return 0; }
    const u64 f = PO_FP(fp->structural);
    const int blur = f == PO_BLUR_FP;
    int mine = blur;
    for (int i = 0; i < PO_CHAINS && !mine; i++) for (int k = 0; k < s_poc[i].n; k++) mine |= s_poc[i].s[k].fp == f;
    if (!mine) { if (s_po.open) po_chain_end(); return 0; }
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.color_target != CELL_GCM_SURFACE_TARGET_0 || eng_surface_format(sf.color_format) != RSX_BE_FMT_R8G8B8A8) { if (s_po.open) po_chain_end(); return 0; }
    if (!po_whole()) { if (s_po.open) po_chain_end(); return 0; }
    const u32 cm = PO_REG(M_COLOR_MASK) & 0x01010101u;
    /* the merged passes make what the game's do at its own sizes: only with the glow targets kept there, their inputs
     * averaged (PS3RECOMP_FX_GLOW=1, the default), and the depth of field not enlarged */
    const int sizes = s_po.have && __atomic_load_n(&s_glow_mode, __ATOMIC_RELAXED) == 1 && eng_dofres_on() <= 0;
    if (blur) {
        for (int i = 0; i < PO_CHAINS; i++) if (s_poc[i].at) { po_chain_end(); break; }
        if (cm != 0x01010101u) { if (s_po.open) po_chain_end(); return 0; }
        const u32 slot = eng_surface_get(sf.color_location[0], sf.color_offset[0], sf.clip_w, sf.clip_h, RSX_BE_FMT_R8G8B8A8);
        if (slot == ENG_INVALID) { po_chain_end(); return 0; }
        return po_blur_draw(&sf, slot, sizes && rsx_post_knob(RSX_PK_BLUR));
    }
    if (s_po.bl >= 0) po_chain_end();
    static const int knob[PO_CHAINS] = { RSX_PK_DOFDOWN, RSX_PK_BLOOM };
    int res = RSX_CH_NO, who = -1;
    for (int i = 0; i < PO_CHAINS; i++) {
        rsx_chain* c = &s_poc[i];
        int broke = 0;
        const int was = c->at;
        u64 id = f;
        if (c->s[was].fp == f && !po_step(i, was, fp)) id = 0;          /* not as the merged pass assumes it */
        else if (was && c->s[was].fp != f && c->s[0].fp == f && !po_step(i, 0, fp)) id = 0;
        const int r = rsx_chain_feed(c, sizes && rsx_post_knob(knob[i]), id, sf.clip_w, sf.clip_h, cm, sf.color_offset[0], &broke);
        if (broke) fprintf(stderr, "[post] %s: the game's passes went another way: its own passes from now on\n", k_poc_name[i]);
        if (r != RSX_CH_NO) { res = r; who = i; }
    }
    s_po.open = s_poc[PO_DOF].at || s_poc[PO_BLOOM].at;
    if (who < 0) return 0;
    const int last = !s_poc[who].at;
    if (last)       /* what the steps before the last made: nobody may read it until it is made again */
        for (int k = 0; k + 1 < s_poc[who].n; k++) {
            const rsx_chain_step* st = &s_poc[who].s[k];
            for (u32 i = 0; i < g.n_surfaces; i++)
                if (g.surfaces[i].handle && g.surfaces[i].offset == s_poc[who].off[k] && g.surfaces[i].w == st->w && g.surfaces[i].h == st->h &&
                    !(s_poc[who].off[k] == sf.color_offset[0] && st->w == sf.clip_w && st->h == sf.clip_h)) po_gone(i, (u32)who);
        }
    if (res == RSX_CH_SKIP) return 1;
    if (res != RSX_CH_RUN) return 0;
    const u32 slot = eng_surface_get(sf.color_location[0], sf.color_offset[0], sf.clip_w, sf.clip_h, RSX_BE_FMT_R8G8B8A8);
    if (slot == ENG_INVALID) return 0;
    po_run_pass(slot);
    s_po.n_run[who]++;
    return 1;
}

/* ---- the engine's hooks ------------------------------------------------------ */
/* sink_end_body, before any work for the draw. 1 = done with. */
static int post_pre(void)
{
    po_settle();
    if (!dc.n_packets) return 0;
    const u32 cm = PO_REG(M_COLOR_MASK), sel = PO_REG(0x0220u);
    const int zw = PO_REG(M_DEPTH_WRITE) && PO_REG(M_DEPTH_TEST_ENABLE);    /* no depth is written without the test */
    if (!(cm & 0x01010101u) && !zw && !PO_REG(M_STENCIL_TEST_ENABLE) && (sel == CELL_GCM_SURFACE_TARGET_0 || sel == CELL_GCM_SURFACE_TARGET_1) &&
        rsx_post_knob(RSX_PK_DEAD)) { s_po.n_dead++; return 1; }
    if (po_is_f()) {
        if (s_po.open) { po_chain_end(); po_np(); }
        return po_fx_draw();
    }
    if (s_po.la.pending || s_prt.on) po_sync();
    int done = 0;
    if (!zw && po_small()) {
        done = po_pass_draw();
        po_np();
    } else if (s_po.open) { po_chain_end(); po_np(); }
    if (s_po_gone && !done && (cm & 0x01010101u) == 0x01010101u && !PO_REG(M_BLEND_ENABLE) && po_small() && po_whole()) po_made();
    return done;
}
/* np_draw_common: 1 = the native executor leaves this draw to the engine */
static int post_np(void)
{
    po_settle();
    if (s_po.la.pending || s_prt.on) po_sync();
    if (s_po.open) { po_chain_end(); po_np(); }
    return s_po.la.active && po_is_f();
}
/* sink_clear, before it looks its targets up */
static void post_clear(u32 mask)
{
    po_settle();
    const u32 sh = PO_REG(M_SCISSOR_HORIZONTAL), sv = PO_REG(M_SCISSOR_VERTICAL);
    const int f = po_is_f();
    const int all = (mask & 0xF0u) == 0xF0u && !((sh | sv) & 0xFFFFu) && (sh >> 16) >= PO_REG(0x0200u) >> 16 && (sv >> 16) >= PO_REG(0x0204u) >> 16;
    if (f && all) {                             /* what the layer holds would be cleared away with F */
        rsx_fx_layer_empty(&s_po.la);
        s_po.la.route = 0;
        rsx_fx_stack_frame(&s_po.st);
        po_route(0);
        po_prepare();
    } else if (s_po.la.pending || s_prt.on) po_sync();
    if (s_po.open) po_chain_end();
    if (s_po_gone && all) po_made();
    po_np();
}
/* a frame ends, or something outside the draws looks at the targets */
static void post_sync(void)
{
    if (s_po.la.pending || s_prt.on) po_sync();
    if (s_po.open) { po_chain_end(); po_np(); }
}
static void post_present(u32 target)
{
    po_settle();
    if (target < ENG_MAX_SURFACES && (s_po_gone >> target & 1u)) po_gone_read(target);
    s_po_gone = 0;                              /* the next frame makes its pictures anew */
    if (s_po.stats && g.frames && !(g.frames % (u32)s_po.stats)) {
        const rsx_fx_layer* l = &s_po.la;
        fprintf(stderr, "[post] frame %u: %llu draws that write nothing left out; effects: %llu draws, %llu not visible (%llu behind others); "
                "soft layer %s: %u soft, %u weak in it, %u weak and %u sharp at full size (%u over nothing of it), put down %llu times, depth made %llu times, "
                "%u frames ran out; merged: depth of field %llu, glow source %llu, blurs %llu; %llu reads of a picture not made\n",
                g.frames, (unsigned long long)s_po.n_dead, (unsigned long long)s_po.n_f, (unsigned long long)s_po.n_skip, (unsigned long long)s_po.n_hidden,
                l->active ? "in use" : "not in use", l->c[1], l->c[2], l->c[3], l->c[4], l->c[5], (unsigned long long)s_po.n_up, (unsigned long long)s_po.n_zd, l->c[7],
                (unsigned long long)s_po.n_run[0], (unsigned long long)s_po.n_run[1], (unsigned long long)s_po.n_run[2], (unsigned long long)s_po.n_gone);
    }
}
/* the engine's init, after the backend's */
static void post_install(void)
{
    { const char* e = getenv("PS3_PC_POST"); s_post_on = !(e && e[0] == '0'); }     /* 0 = none of this file runs */
    if (!s_post_on) fprintf(stderr, "[post] PS3_PC_POST=0: the game's own passes\n");
    memset(&s_po.caps, 0, sizeof s_po.caps);
    s_po.have = s_post_on && g.be->post_caps && g.be->post_run && g.be->post_caps(g.be->user, &s_po.caps);
    rsx_post_init(s_po.caps.vram_mb, (int)s_po.caps.integrated);
    s_prt.on = 0; s_po_gone = 0; s_po.key_ok = s_po.other_ok = 0; s_po.bl = -1; s_po.zkey = 0; s_po.n_blur = 0; s_po.n_tex = 0;
    ps3_setting_register("PS3_PC_FX", rsx_post_apply_fx);
    ps3_setting_register("PS3_PC_AO", rsx_post_apply_ao);
    rsx_fx_layer_empty(&s_po.la);
    s_po.fresh = 1;
    { const char* st = getenv("PS3_POST_STATS"); s_po.stats = st && atoi(st) > 0 ? atoi(st) : 0; }
}
