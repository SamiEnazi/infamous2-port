/* pc_shadow.c -- the sun's shadow maps are drawn when they have to be, not three times a frame (pc/gpu, track R2b;
 * pc/shadow2). PS3_PC_SHADOW, knobs in libs/video/pc_light_shadow.h. Title knowledge for the v1.04 EBOOT.
 *
 * The game draws three cascades a frame, each from nothing, one after the other into ONE depth buffer, each read right
 * after it is drawn: the PS3 had no memory to keep one. Nearly all of what they draw does not move. Here the near
 * cascade stays as it is (Cole's own shadow, every frame), and the middle and the far one keep two maps each in VRAM
 * (what they are and when they are drawn: pc_shadow_sched.h). A frame that has the map of what stands still draws only
 * the rest, and that map is laid under it.
 *
 * What is drawn is a part of what the game itself culls for the frame, so a frame never costs more than the game's own:
 * its cull volume (this frame's receivers) and its occluders stay as they are, and the cull jobs ask, draw by draw,
 * whether the kept map holds it already (pc_shadow_filter.h). The far cascade is drawn only on the frames on which
 * inf2_shadowcache.c would draw it. (The first version took "everything in the cell of the objects that can move" for
 * what moves, 496 objects of which 30 did, in the whole box and without occluders: twice the draws, not a tenth.)
 *
 * Nothing swims: the game fits a cascade's box to whole texels already, and a kept map is always read with the matrix
 * it was drawn with, composed with THIS frame's camera (0x2F3860), so a shadow edge stays where it is on the wall.
 *
 * What a cascade's frame is made of, and where this file steps in:
 *   0x2F4A8C (view)  the fit and the cull volume (planes at view +0x890), then
 *     0x2F3860       the receivers' matrix from the map's (view +0x130) and the camera, to view +0x8A50.
 *                    -> what moves (pc_shadow_still.h, once a frame); the decision; the matrices; the whole box as the
 *                       pass's scissor (+0x8A90 / +0x8AA0), so that a caster that reaches out of this frame's receivers
 *                       is whole in the kept map
 *     0x48210C       the occluder gathers (jobs 212) and the cascade's visibility tree (job 216)
 *                    -> a frame that draws nothing needs no occluders (the game's own flag 2)
 *   0x2ED354         the cull kicks, one per cell of the list at [r3]
 *                    -> the jobs' filter is set; a frame that draws nothing has no cells
 *   0x2EF698         what the main thread puts into a cascade by itself, past the cells: the characters
 *                    -> not in a frame that shows C once more
 *   0x2EEFC0         inside the pass, after its clear, before its casters
 *                    -> one command word tells the draw engine what this pass is (rsx_shadow_cache.inc)
 *   0xCDE2C          the passes' ends -> the draws, counted; did every job ask the filter?; each material's draw count,
 *                    kept per kind of frame: the game sizes the next frame's jobs by them
 *   0x2EE1EC (cell)  a cell's streams are rebuilt -> the city changed
 * If any number is not finite, the matrix is not what is expected, or the draw engine reports a lost map, that cascade
 * is drawn whole. */
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../video/pc_light_shadow.h"
#include "pc_shadow.h"
#include "pc_shadow_filter.h"
#include "pc_shadow_sched.h"
#include "pc_shadow_still.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
void ps3_indirect_call_to(ppu_context* ctx, uint32_t addr);
int  inf2_rthread_overlap(void);
int  rsx_draw_engine_shadow_res_q(void);                /* rsx_shadow_res.inc: the maps' scale in quarters */
extern volatile u32 g_psh_faults[2];                    /* rsx_shadow_cache.inc: maps it could not keep or serve */
extern volatile u32 g_psh_served[2], g_psh_merged[2];
extern volatile u32 g_rsx_pcr_mesh_gen;                 /* rsx_pcr_lists.c: a mod put another model in the place of a loaded one */
extern volatile u32 g_psh_cull[3][2];                   /* native_jobs/job210.c: {view, smallest box^2} */

typedef uint32_t __attribute__((aligned(1))) ps_u32u;
static inline u32 R32(u32 ea) { return __builtin_bswap32(*(volatile const ps_u32u*)(vm_base + ea)); }
static inline float RF(u32 ea) { const u32 v = R32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline int gptr(u32 a) { return a >= 0x10000u && a < 0xC0000000u; }
static inline int pm_fast(u32 ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(u32 ea, u32 v)                   /* a guest store as the lean lift makes it (inf2_gfx.c) */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile ps_u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline void WF(u32 ea, float f) { u32 v; memcpy(&v, &f, 4); W32(ea, v); }

#define VIEW_CLASS   0x009449D0u        /* the cascades' view objects' vtable */
#define V_INDEX      0x284u             /* which cascade */
#define V_MATRIX     0x130u             /* the map's matrix, a copy, its inverse, the frustum: up to +0x260, all numbers */
#define V_MATRIX_END 0x260u
#define V_CTX        0x800u             /* the cull context: +0x8C planes, +0x90 their 32-byte nodes {n, d, ..}: inside n.p >= d */
#define V_COMPOSED   0x8A50u            /* the receivers' matrix */
#define V_ID         0x8868u            /* this view in this frame, as its cull jobs name it */
#define V_BOUNDS_LO  0x8A90u            /* the receivers in the map's box: the pass's scissor */
#define V_BOUNDS_HI  0x8AA0u
#define V_ENTRIES    0x780u             /* the pass's materials: {base, count}, 64 bytes each: +0x18 draws, +0x34 material */
#define LR_COMPOSE   0x002F4C6Cu        /* 0x2F3860's return address in the cascade's setup */
#define LR_TREE      0x002F4C9Cu        /* 0x48210C's */
#define CELL_NEXT    108u
#define CELL_DIRTY   88u
#define CELL_TREE    24u                /* the shadow tree's handle: {first block}; a block {18, 72, records, .., next} */
#define CELL_FLAT    92u                /* {list, entries}: 28 bytes each: +4 instance, +8 its matrix */
#define MARK         0x00001FA0u        /* | cascade << 4 | kind << 2: a method header of no words (cellGcmSys.c) */
#define MAX_ENT      1024u
#define MAX_MAT      512u
#define MAX_FAULTS   10                 /* then the cascade stays the game's for the run */

enum { HK_COMPOSE, HK_TREE, HK_KICKS, HK_PASS, HK_REBUILD, HK_FLUSH, HK_DIRECT, HK_N };
typedef struct { u32 n, id[MAX_MAT], draws[MAX_MAT]; } mat_counts;
typedef struct { u64 frames, draws, kept, moving, extra; } kind_sum;    /* kept: draws the map had; extra: again, they stand still */
typedef struct {
    u32 view;
    psh_map map;
    int kind, last_kind;                /* this frame's / the frame before's */
    u32 seen;                           /* the frame it was last decided in */
    u32 res;                            /* the pass's side in the game's texels */
    u32 faults_seen;
    int hold_off, faults;               /* frames nothing but C is kept after a fault; faults so far (a good minute takes one off) */
    int beside;                         /* how often jobs drew without asking the filter */
    u32 good;
    u32 block[(V_MATRIX_END - V_MATRIX) / 4u];      /* view +0x130.. of the frame S was drawn in */
    int due;                            /* the older cache would draw this cascade now (the middle one: always) */
    u32 kicked, direct;                 /* this frame's cull jobs; characters left out */
    mat_counts mats[PSH_KINDS];         /* by kind */
    u64 n_why[PSH_W_COUNT];
    kind_sum sum[PSH_KINDS];
    u64 was, above, n_beside, n_lost;   /* the older cache's draws; frames with more than it; .. */
} cascade;
static struct {
    int on;
    cascade c[2];                       /* the middle, the far */
    u32 near_view, near_seen; u64 near_draws;
    u32 frame, last_idx;
    int budget;
    u32 owner;                          /* the cell list's owner */
    volatile u32 city_gen;
    u64 frames, no_mark;
    int period; float texels;           /* inf2_shadowcache.c's rule, its variables */
    psh_old old;
    time_t t_last;
    ppu_hook_fn prev[HK_N];             /* who had the slot before: called in the function's place */
} S;
static pst_table T;                     /* what moves */
static void go_on(int k, ppu_context* x, ppu_hook_body body) { if (S.prev[k]) S.prev[k](x, body); else ppu_hook_call(x, body); }

static cascade* cascade_of(u32 view)
{
    for (int k = 0; k < 2; k++) if (S.c[k].view == view && view) return &S.c[k];
    return NULL;
}
/* a cascade whose frame is one of ours */
static cascade* kept_of(u32 view)
{
    cascade* c = cascade_of(view);
    return c && c->seen == S.frame && c->kind != PSH_GAME ? c : NULL;
}
int pc_shadow_filters(uint32_t view)
{
    const cascade* c = S.on ? kept_of(view) : NULL;
    return c && c->kind != PSH_FULL;
}
void pc_shadow_city_changed(void) { __atomic_add_fetch(&S.city_gen, 1u, __ATOMIC_RELAXED); }

/* what the city's cells hold: which cells there are, their streams, and how often one was rebuilt */
static u32 city_signature(void)
{
    u32 h = 2166136261u ^ __atomic_load_n(&S.city_gen, __ATOMIC_RELAXED);
    if (!gptr(S.owner)) return h;
    u32 cell = R32(S.owner);
    for (int guard = 0; gptr(cell) && guard < 256; guard++, cell = R32(cell + CELL_NEXT)) {
        if (cell == S.owner + 12u) continue;
        const u32 w[5] = { cell, R32(cell + 24u), R32(cell + 28u), R32(cell + 92u), R32(cell + 96u) };
        for (int i = 0; i < 5; i++) h = (h ^ w[i]) * 16777619u;
    }
    return h;
}

/* A mod was switched on or off in play: what stands still has another shape. The city shows its old mesh until its worker
 * has made the new one (pc_city_src_bytes), so the maps are made anew now and once more a second later. */
static void other_models(void)
{
    static u32 seen, again;
    const u32 g = g_rsx_pcr_mesh_gen;
    if (__builtin_expect(g != seen, 0)) { seen = g; again = 60; pc_shadow_city_changed(); }
    else if (__builtin_expect(again != 0, 0) && !--again) pc_shadow_city_changed();
}

/* once a frame, before the first cascade: the places of all objects that can move */
static void scan_still(void)
{
    other_models();
    pst_begin(&T);
    if (gptr(S.owner)) {
        const u32 h = R32(S.owner + 12u + CELL_TREE);
        u32 b = gptr(h) ? R32(h) : 0;
        for (int guard = 0; gptr(b) && guard < 256; guard++, b = R32(b + 4u)) {
            const u32 size = vm_base[b + 1u], n = vm_base[b + 2u];
            if (vm_base[b] != 18u || size != 72u) { if (n) T.full = 1; break; }
            for (u32 i = 0; i < n; i++) {
                const u32 r = b + 8u + 72u * i;
                if (vm_base[r] == 11u) pst_see(&T, R32(r + 12u), 0, vm_base + r + 16u);
            }
        }
        u32 cell = R32(S.owner);                        /* the short lists: helper objects with a matrix of their own */
        for (int guard = 0; gptr(cell) && guard < 256; guard++, cell = R32(cell + CELL_NEXT)) {
            const u32 list = R32(cell + CELL_FLAT), n = R32(cell + CELL_FLAT + 4u);
            if (!n) continue;
            if (!gptr(list) || n > 1024u) { T.full = 1; continue; }
            for (u32 i = 0; i < n; i++) {
                const u32 m = R32(list + 28u * i + 8u);
                if (!gptr(m)) continue;
                u8 place[PST_PLACE];
                for (u32 k = 0; k < 4u; k++) memcpy(place + 12u * k, vm_base + m + 16u * k, 12);
                pst_see(&T, R32(list + 28u * i + 4u), m, place);
            }
        }
    }
    pst_end(&T);
}

static double per(u64 a, u64 n) { return n ? (double)a / (double)n : 0.0; }
static void log_line(void)
{
    static const char* const why[PSH_W_COUNT] = { "", "nothing to be kept", "nothing kept", "view left the map", "about to leave", "age", "city changed", "texel size / sun",
                                                  "an object it holds moved", "drawn again as often" };
    double all = 0, was = 0;
    u64 frames = 0;
    for (int k = 0; k < 2; k++) {
        cascade* c = &S.c[k];
        u64 n = 0, draws = 0;
        for (int i = 0; i < PSH_KINDS; i++) { n += c->sum[i].frames; draws += c->sum[i].draws; }
        if (!n) continue;
        if (n > frames) frames = n;
        char b[400]; int o = 0;
        b[0] = 0;
        for (int i = 1; i < PSH_W_COUNT && o < 320; i++)
            if (c->n_why[i]) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", why[i], (unsigned long long)c->n_why[i]);
        const kind_sum *f = &c->sum[PSH_FULL], *s = &c->sum[PSH_STATIC], *h = &c->sum[PSH_HOLD], *g = &c->sum[PSH_GAME], *q = &c->sum[PSH_KEEP];
        fprintf(stderr, "[pcshadow] %s map, %llu frames: %.0f draws a frame, the older cache %.0f, frames above it %llu | frames x draws: whole %llu x %.0f,"
                " still things %llu x %.0f (%.0f moving left out), kept %llu x %.0f (%.0f of them still but new; %.0f left out), not drawn %llu x %.0f, the game's way %llu x %.0f\n",
                k ? "far" : "middle", (unsigned long long)n, per(draws, n), per(c->was, n), (unsigned long long)c->above,
                (unsigned long long)f->frames, per(f->draws, f->frames), (unsigned long long)s->frames, per(s->draws, s->frames), per(s->moving, s->frames),
                (unsigned long long)h->frames, per(h->draws, h->frames), per(h->extra, h->frames), per(h->kept, h->frames),
                (unsigned long long)q->frames, per(q->draws, q->frames), (unsigned long long)g->frames, per(g->draws, g->frames));
        fprintf(stderr, "[pcshadow] %s map: drawn because: %s | %u px | engine: served as kept %u, laid under casters %u, lost %u | jobs that did not ask %llu, no room to note %llu%s\n",
                k ? "far" : "middle", o ? b : "-", c->res, g_psh_served[k], g_psh_merged[k], g_psh_faults[k],
                (unsigned long long)c->n_beside, (unsigned long long)c->n_lost, S.no_mark ? ", UNMARKED passes" : "");
        all += per(draws, n); was += per(c->was, n);
        memset(c->sum, 0, sizeof c->sum); memset(c->n_why, 0, sizeof c->n_why);
        c->was = c->above = c->n_beside = c->n_lost = 0;
    }
    if (frames) {
        const double nr = per(S.near_draws, frames);
        fprintf(stderr, "[pcshadow] all three maps: %.0f draws a frame, the older cache %.0f (near %.0f in both) | %u objects that can move, %u moving\n",
                all + nr, was + nr, nr, T.n, T.moving);
    }
    S.near_draws = 0;
}

/* the last frame of this kind's draw counts back onto the pass's entries (the first entry of a material holds them
 * all): the game sizes the jobs of the frame now being built by what the entries say */
static void weights_back(const cascade* c)
{
    const mat_counts* m = &c->mats[c->kind];
    const u32 base = R32(c->view + V_ENTRIES), n = R32(c->view + V_ENTRIES + 4u);
    if (!m->n || !gptr(base) || n > MAX_ENT) return;
    u8 used[MAX_MAT] = { 0 };
    for (u32 i = 0; i < n; i++) {
        const u32 e = base + 64u * i, mat = R32(e + 0x34u);
        u32 k = 0; while (k < m->n && m->id[k] != mat) k++;
        if (k == m->n) continue;
        const u32 v = used[k] ? 0u : m->draws[k];
        used[k] = 1;
        if (R32(e + 0x18u) != v) W32(e + 0x18u, v);
    }
}

static void load_matrix(u32 ea, double m[16]) { for (u32 i = 0; i < 16u; i++) m[i] = (double)RF(ea + 4u * i); }

static uint64_t *s_st[2][PSH_KINDS], *s_st_was[2], *s_st_above, *s_st_near, *s_st_all, *s_st_all_was, *s_st_whole, *s_st_objects, *s_st_moving;       /* pc_stats.h */
static void set_shadow(int on) { ps3_setting_apply("PS3_PC_SHADOW", on ? "1" : "0"); }   /* read at every shadow refresh */

static void load_hull(u32 view, psh_hull* h)
{
    const u32 n = R32(view + V_CTX + 0x8Cu);
    h->n = 0;
    if (n < 3u || n > PSH_SIDES) return;
    for (u32 i = 0; i < n; i++) for (u32 k = 0; k < 4u; k++) h->p[i][k] = (double)RF(view + V_CTX + 0x90u + 32u * i + 4u * k);
    for (u32 i = 0; i < n; i++) if (!psh_finite(h->p[i], 4)) return;
    h->n = (int)n;
}
/* the frames on which inf2_shadowcache.c draws the far cascade; from the matrix the game composed for it */
static int older_cache_draws(const cascade* c, u32 view)
{
    float cole[3] = { 0.f, 0.f, 0.f };
    const u32 who = R32(0x00A6E9E4u);                   /* Cole (inf2_shadowcache.c cole_pos) */
    if (gptr(who)) for (u32 k = 0; k < 3u; k++) cole[k] = RF(who + 0x1560u + 4u * k);
    if (!isfinite(cole[0]) || !isfinite(cole[1]) || !isfinite(cole[2])) cole[0] = cole[1] = cole[2] = 0.f;
    if (!c->map.ok_c) S.old.ok = 0;                     /* no map to show: that cache would have lost its own the same way */
    return psh_old_draws(&S.old, vm_base + view + V_COMPOSED, cole, S.period, S.texels);
}
/* 0x2F3860 (r3 view) once more, for the map's matrix as it stands now in the view: it reads that and the camera and writes
 * the 64 bytes at +0x8A50, nothing else */
static void compose(ppu_context* x, ppu_hook_body body, u32 view, u64 lr) { x->gpr[3] = view; x->lr = lr; go_on(HK_COMPOSE, x, body); x->lr = lr; }

/* 0x2F3860 from the cascade's setup: the map is fitted and its cull volume made, the receivers' matrix comes next */
static void h_compose(ppu_context* x, ppu_hook_body body)
{
    const u32 view = (u32)x->gpr[3];
    const u64 lr = x->lr;
    if ((u32)lr != LR_COMPOSE || x->thread_id != 1 || !gptr(view) || R32(view) != VIEW_CLASS) { go_on(HK_COMPOSE, x, body); return; }
    const u32 idx = R32(view + V_INDEX);
    const int on = pc_lsi(PC_LS_SHADOW) != 0;
    if (idx <= S.last_idx) {                            /* the first cascade of a frame */
        S.frame++; S.frames++;
        S.budget = pc_lsi(PC_LS_SH_PER_FRAME);
        const time_t t = time(NULL);
        if (!S.t_last) S.t_last = t;
        if (t - S.t_last >= 30) { S.t_last = t; log_line(); }
        if (on) scan_still(); else if (T.n) memset(&T, 0, sizeof T);
        pc_stat_set(s_st_objects, T.n); pc_stat_set(s_st_moving, T.moving);
    }
    S.last_idx = idx;
    double m[16];
    load_matrix(view + V_MATRIX, m);
    const int sane = psh_matrix_ok(m);
    const u32 scale_q = (u32)rsx_draw_engine_shadow_res_q();
    cascade* c = idx >= 1u && idx <= 2u ? &S.c[idx - 1u] : NULL;
    const double res = (c && c->res ? c->res : 1024u) * (double)(scale_q >= 4u && scale_q <= 64u ? scale_q : 4u) * 0.25;
    if (idx < 3u) {                                     /* casters too small for this map (jobs 210 and 208) */
        const float q = sane && on ? psh_min_box2(m, res, (double)pc_ls(PC_LS_SH_CASTER_TEXELS)) : 0.0f;
        u32 b; memcpy(&b, &q, 4);
        g_psh_cull[idx][0] = view; g_psh_cull[idx][1] = b;
    }
    if (idx == 0u) { S.near_view = view; S.near_seen = S.frame; }
    go_on(HK_COMPOSE, x, body);                         /* the game's own; again below when the map read is not this frame's */
    if (!c) return;

    const int far_map = idx == 2u;
    if (c->view != view) { const u32 f = c->faults_seen; memset(c, 0, sizeof *c); c->view = view; c->faults_seen = f; }
    else if (c->seen + 1u != S.frame) psh_forget(&c->map, 0);       /* not drawn last frame */
    const u32 f = g_psh_faults[idx - 1u];
    if (f != c->faults_seen) {                          /* the draw engine lost one of its maps: start over */
        c->faults_seen = f;
        psh_forget(&c->map, 1);
        c->good = 0;
        c->hold_off = c->faults < 6 ? 2 << c->faults : 128;
        if (++c->faults == 1 || c->faults == MAX_FAULTS)
            fprintf(stderr, "[pcshadow] %s map: the renderer could not serve a kept map (%d so far): drawn whole %s\n",
                    far_map ? "far" : "middle", c->faults, c->faults == 1 ? "for a moment" : "from here on");
    } else if (++c->good >= 3600u && c->faults > 0 && c->faults < MAX_FAULTS) { c->good = 0; c->faults--; }
    if (c->faults >= MAX_FAULTS) c->hold_off = 2;
    if (g_psf[idx - 1u].kind != PSF_OFF) { psf_disarm(&g_psf[idx - 1u]); psh_forget(&c->map, 1); }     /* the frame before never ended */
    c->seen = S.frame;
    c->last_kind = c->kind;
    c->direct = c->kicked = 0;

    psh_in in;
    memcpy(in.m, m, sizeof m);
    for (u32 i = 0; i < 3u; i++) { in.lo[i] = (double)RF(view + V_BOUNDS_LO + 4u * i); in.hi[i] = (double)RF(view + V_BOUNDS_HI + 4u * i); }
    load_hull(view, &in.hull);
    in.city = city_signature();
    in.age_max = pc_lsi(far_map ? PC_LS_SH_FAR_AGE : PC_LS_SH_MID_AGE);
    in.edge = (double)pc_ls(far_map ? PC_LS_SH_FAR_DRIFT : PC_LS_SH_MID_DRIFT) * 2.0 / res;
    in.reach = far_map ? 2.0 * (double)S.texels / 1024.0 : 4.0 * in.edge;
    in.other = S.c[far_map ? 0 : 1].map.pend;
    in.far_map = far_map;
    in.gap = far_map ? 4 * (S.period > 1 ? S.period : 1) : 4;
    in.gone = (int)(T.gone >> (idx - 1u) & 1u);
    c->due = !far_map || older_cache_draws(c, view);
    in.rest = !c->due;
    /* nothing but C is kept: switched off, no cells yet, more objects than the table holds, or a fault just now */
    if (!on || !gptr(S.owner) || T.full) in.age_max = 1;
    if (T.full) { static int said; if (!said) { said = 1; fprintf(stderr, "[pc-shadow] more than %u objects, or a list it cannot read: no map is kept in such a frame\n", (u32)PST_MAX); } }
    if (c->hold_off > 0) { c->hold_off--; in.age_max = 1; }
    int why;
    c->kind = psh_decide(&c->map, &in, &S.budget, &why);
    c->n_why[why]++;
    if (!c->map.ok_s) pst_not_held(&T, (int)idx - 1);
    if (c->kind == PSH_GAME) return;

    if (c->kind == PSH_HOLD) {                          /* S's box, for the casters and the receivers */
        for (u32 i = 0; i < sizeof c->block / 4u; i++)
            if (R32(view + V_MATRIX + 4u * i) != c->block[i]) W32(view + V_MATRIX + 4u * i, c->block[i]);
        compose(x, body, view, lr);
    } else if (c->kind == PSH_STATIC || c->kind == PSH_KEEP) {      /* read with C's; drawn, if at all, with the new box */
        u32 now[16];
        if (c->kind == PSH_STATIC) for (u32 i = 0; i < sizeof c->block / 4u; i++) c->block[i] = R32(view + V_MATRIX + 4u * i);
        for (u32 i = 0; i < 16u; i++) { now[i] = R32(view + V_MATRIX + 4u * i); WF(view + V_MATRIX + 4u * i, (float)c->map.mc[i]); }
        compose(x, body, view, lr);
        for (u32 i = 0; i < 16u; i++) W32(view + V_MATRIX + 4u * i, now[i]);
    }
    for (u32 i = 0; i < 2u; i++) { WF(view + V_BOUNDS_LO + 4u * i, -1.0f); WF(view + V_BOUNDS_HI + 4u * i, 1.0f); }
    if (c->kind != c->last_kind) weights_back(c);
}

/* 0x48210C (r3 the view's cull context, r4 flags, r5 kind) */
static void h_tree(ppu_context* x, ppu_hook_body body)
{
    if ((u32)x->lr == LR_TREE && x->thread_id == 1) {
        const cascade* c = kept_of((u32)x->gpr[3] - V_CTX);
        if (c && c->kind == PSH_KEEP) x->gpr[4] |= 2u;  /* nothing is culled: no jobs 212, no shapes */
    }
    go_on(HK_TREE, x, body);
}

/* 0x2ED354 (r3 the cell list's owner: [r3] the first cell; r4 view): one job per cell and list */
static void h_kicks(ppu_context* x, ppu_hook_body body)
{
    const u32 owner = (u32)x->gpr[3], view = (u32)x->gpr[4];
    if (x->thread_id != 1 || !gptr(owner)) { go_on(HK_KICKS, x, body); return; }
    if (cascade_of(view)) S.owner = owner;
    cascade* c = kept_of(view);
    if (!c || c->kind == PSH_FULL) { go_on(HK_KICKS, x, body); return; }
    if (c->kind == PSH_KEEP) {
        const u32 head = R32(owner);
        W32(owner, 0u);
        go_on(HK_KICKS, x, body);
        W32(owner, head);
        return;
    }
    psf_view* f = &g_psf[c - S.c];
    psf_moving_none(f);
    int room = 1;
    for (u32 i = 0; i < T.n && room; i++) if (T.o[i].moves) room = psf_moving_add(f, (u32)(T.o[i].key >> 32));
    if (c->kind == PSH_STATIC) psf_new_map(f);
    psf_arm(f, view, R32(view + V_ID), c->kind == PSH_STATIC ? PSF_NOTE : PSF_LEAVE);
    if (!room) f->unfiltered = 1;                       /* (thousands of moving things: this map is not kept) */
    u32 cell = R32(owner);
    for (int guard = 0; gptr(cell) && guard < 1024; guard++, cell = R32(cell + CELL_NEXT))
        c->kicked += (R32(cell + CELL_TREE) != 0u) + (R32(cell + CELL_FLAT + 4u) != 0u);
    go_on(HK_KICKS, x, body);
}

/* 0x2EF698 (r3 view, r4 a part; nothing returned): a part that is not in any cell goes into a cascade: the characters.
 * S is not to hold what moves, and a map that is only shown again needs none */
static void h_direct(ppu_context* x, ppu_hook_body body)
{
    cascade* c = x->thread_id == 1 ? kept_of((u32)x->gpr[3]) : NULL;
    if (c && (c->kind == PSH_STATIC || c->kind == PSH_KEEP)) { c->direct += R32((u32)x->gpr[4] + 0x5Cu) == 0x27u; return; }
    go_on(HK_DIRECT, x, body);
}
/* 0x183ABC (r3 object, r4 what, r5 view): the same one step earlier, for a lift without the slot above */
static void h_direct_all(ppu_context* x, ppu_hook_body body)
{
    cascade* c = x->thread_id == 1 ? kept_of((u32)x->gpr[5]) : NULL;
    if (c && (c->kind == PSH_STATIC || c->kind == PSH_KEEP)) { c->direct++; return; }
    go_on(HK_DIRECT, x, body);
}

/* one word into the game's command stream (inf2_gfx.c: it asks the game for room with the caller's own registers put back
 * after; never with a copy of them, see resv_wrong_ctx in ppu_loader.cpp); 0 = no room */
int inf2_gfx_words(ppu_context* c, const u32* w, u32 n);
/* 0x2EEFC0 (r3 view, r4 the map's side): the pass's casters begin */
static void h_pass(ppu_context* x, ppu_hook_body body)
{
    const u32 view = (u32)x->gpr[3], res = (u32)x->gpr[4];
    cascade* c = cascade_of(view);
    if (c) {
        if (res >= 64u && res <= 8192u) c->res = res;
        const u32 word = MARK | (u32)(c - S.c) << 4 | ((u32)c->kind & 3u) << 2;        /* (PSH_KEEP: 0) */
        if (kept_of(view) && !inf2_gfx_words(x, &word, 1u)) {
            S.no_mark++;
            psh_forget(&c->map, 1);
        }
    }
    go_on(HK_PASS, x, body);
}

/* what the frame's jobs did with the filter: the kept map is what it should be, or it goes */
static void filter_done(cascade* c, int k)
{
    psf_view* f = &g_psf[k];
    if (c->kind != PSH_STATIC && c->kind != PSH_HOLD) return;
    psf_disarm(f);
    const u32 beside = f->unfiltered + (f->jobs + f->unfiltered < c->kicked ? c->kicked - f->jobs - f->unfiltered : 0u) + (f->done != f->jobs);
    c->n_beside += beside; c->n_lost += f->lost;
    if (beside) {
        if (c->kind == PSH_STATIC) {                    /* it may hold things that move, or lack things it was noted to hold */
            psh_drop_s(&c->map);
            pst_not_held(&T, k);
            c->hold_off = c->beside < 6 ? 2 << c->beside : 128;
            if (c->beside++ == 0) fprintf(stderr, "[pcshadow] %s map: %u of %u cull jobs did not ask what is to be drawn: not kept for a moment\n", k ? "far" : "middle", beside, c->kicked);
        }
        return;
    }
    if (c->kind == PSH_STATIC) { pst_held(&T, k, c->map.ms); if (c->beside > 0) c->beside--; }
    psh_drew(&c->map, c->kind, (double)f->sum.extra, (double)(c->kind == PSH_STATIC ? f->sum.drawn : f->sum.extra + f->sum.kept));
}
static u32 pass_draws(u32 view)
{
    const u32 base = R32(view + V_ENTRIES), n = R32(view + V_ENTRIES + 4u);
    u32 d = 0;
    if (gptr(base) && n <= MAX_ENT) for (u32 i = 0; i < n; i++) d += R32(base + 64u * i + 0x18u);
    return d;
}
/* 0xCDE2C flush_render_passes: after it the entries hold this frame's draw counts */
static void h_flush(ppu_context* x, ppu_hook_body body)
{
    int in_list[2] = { 0, 0 }, near_too = 0;
    if (x->thread_id == 1) {
        const u32 g = R32(0x009A1B24u) + 0x10000u;
        u32 pass = gptr(g) ? R32(g - 15312u) : 0;
        for (int guard = 0; gptr(pass) && guard < 16; guard++, pass = R32(pass + 0x304u)) {
            for (int k = 0; k < 2; k++) if (S.c[k].view == pass && S.c[k].seen == S.frame) in_list[k] = 1;
            if (pass == S.near_view && S.near_seen == S.frame) near_too = 1;
        }
    }
    go_on(HK_FLUSH, x, body);
    if (near_too) { const u32 d = pass_draws(S.near_view); S.near_draws += d; pc_stat_add(s_st_near, d); pc_stat_add(s_st_all, d); pc_stat_add(s_st_all_was, d); }
    for (int k = 0; k < 2; k++) {
        if (!in_list[k]) continue;
        cascade* c = &S.c[k];
        const psf_count* f = &g_psf[k].sum;
        const int asked = c->kind == PSH_STATIC || c->kind == PSH_HOLD;
        filter_done(c, k);
        /* the older cache on this very frame: all that the game's culling passed, or nothing */
        const u32 d = pass_draws(c->view), was = c->due ? d + (asked ? f->kept + f->moving : 0u) + c->direct : 0u;
        kind_sum* s = &c->sum[c->kind];
        s->frames++; s->draws += d;
        if (asked) { s->kept += f->kept; s->moving += f->moving; s->extra += f->extra; }
        c->was += was; c->above += d > was;
        pc_stat_add(s_st[k][c->kind], d); pc_stat_add(s_st_was[k], was); pc_stat_add(s_st_above, d > was);
        pc_stat_add(s_st_all, d); pc_stat_add(s_st_all_was, was); pc_stat_add(s_st_whole, c->kind == PSH_FULL || c->kind == PSH_GAME);
        if (c->kind == PSH_GAME) continue;
        const u32 base = R32(c->view + V_ENTRIES), n = R32(c->view + V_ENTRIES + 4u);
        if (!gptr(base) || n > MAX_ENT) continue;
        mat_counts* m = &c->mats[c->kind];
        m->n = 0;
        for (u32 i = 0; i < n; i++) {
            const u32 e = base + 64u * i, mat = R32(e + 0x34u);
            u32 j = 0; while (j < m->n && m->id[j] != mat) j++;
            if (j == m->n) { if (j == MAX_MAT) continue; m->id[j] = mat; m->draws[j] = 0; m->n++; }
            m->draws[j] += R32(e + 0x18u);
        }
    }
}

/* 0x2EE1EC (r3 cell): rebuilds the cell's streams when its byte +88 says so */
static void h_rebuild(ppu_context* x, ppu_hook_body body)
{
    const u32 cell = (u32)x->gpr[3];
    if (gptr(cell) && vm_base[cell + CELL_DIRTY] && cell != S.owner + 12u) pc_shadow_city_changed();
    go_on(HK_REBUILD, x, body);
}

int pc_shadow_install(void)
{
    static const u32 need[] = { 0x002F3860u, 0x0048210Cu, 0x002ED354u, 0x002EEFC0u, 0x002EE1ECu, 0x000CDE2Cu };
    S.last_idx = 0xFFFFFFFFu;
    static const char* const kWhat = "far shadow maps are kept and redrawn only when they have to be";
    if (!pc_lsi(PC_LS_SHADOW)) { pc_switch_add("PS3_PC_SHADOW", "Lights and shadows", kWhat, 0, NULL); fprintf(stderr, "[pcshadow] off (PS3_PC_SHADOW=0): the shadow maps as before\n"); return 0; }
    if (inf2_rthread_overlap()) {
        fprintf(stderr, "[pcshadow] off: the render thread overlap (PS3_PC_RTHREAD=2) builds two frames at once\n");
        return 0;
    }
    for (unsigned i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!ppu_hook_exists(need[i])) {
            fprintf(stderr, "[pcshadow] off: this lift has no hook slot 0x%08X (cheats/hooks.txt [lightshadow])\n", need[i]);
            return 0;
        }
    const int own = ppu_hook_exists(0x002EF698u);
    if (!own && !ppu_hook_exists(0x00183ABCu)) { fprintf(stderr, "[pcshadow] off: this lift has no hook slot 0x002EF698 nor 0x00183ABC\n"); return 0; }
    const char* e = getenv("PS3_PC_SHADOW_CACHE");
    S.period = e && *e ? atoi(e) : 3;
    e = getenv("PS3_PC_SHADOW_CACHE_TEXELS");
    S.texels = e && *e ? (float)atof(e) : 24.f;
    if (!(S.texels >= 0.f && S.texels < 1e6f)) S.texels = 24.f;
    static const struct { u32 fn; ppu_hook_fn h; } hk[HK_N] = { [HK_COMPOSE] = { 0x002F3860u, h_compose }, [HK_TREE] = { 0x0048210Cu, h_tree },
        [HK_KICKS] = { 0x002ED354u, h_kicks }, [HK_PASS] = { 0x002EEFC0u, h_pass }, [HK_REBUILD] = { 0x002EE1ECu, h_rebuild },
        [HK_FLUSH] = { 0x000CDE2Cu, h_flush }, [HK_DIRECT] = { 0x002EF698u, h_direct } };
    S.on = 1;
    pc_switch_add("PS3_PC_SHADOW", "Lights and shadows", kWhat, 1, set_shadow);
    static const char* const kName[2][PSH_KINDS] = {
        { "middle map, the game's way", "middle map, whole", "middle map, still things", "middle map, onto the kept one", "middle map, shown again" },
        { "far map, the game's way", "far map, whole", "far map, still things", "far map, onto the kept one", "far map, shown again" } };
    static const char* const kDraws[PSH_KINDS] = { "shadow draws of frames left to the game", "shadow draws of frames drawn whole",
        "shadow draws of frames that make the kept map", "shadow draws of frames that use the kept map", "shadow draws of frames that show the last map (none)" };
    static const char* const kGroup = "Lights and shadows";
    for (int k = 0; k < 2; k++) for (int i = 0; i < PSH_KINDS; i++) s_st[k][i] = pc_stat_slot(kGroup, kName[k][i], kDraws[i], PC_STAT_COUNT);
    s_st_all = pc_stat_slot(kGroup, "shadow draws", "casters drawn into the three sun-shadow maps", PC_STAT_COUNT);
    s_st_all_was = pc_stat_slot(kGroup, "shadow draws, older cache", "what the older cache would have drawn in the same frames", PC_STAT_COUNT);
    s_st_whole = pc_stat_slot(kGroup, "shadow maps redrawn whole", "middle and far sun-shadow maps drawn anew", PC_STAT_COUNT);
    s_st_near = pc_stat_slot(kGroup, "near map", "shadow draws of the near map, every frame", PC_STAT_COUNT);
    s_st_was[0] = pc_stat_slot(kGroup, "middle map, older cache", "shadow draws the older cache would have made", PC_STAT_COUNT);
    s_st_was[1] = pc_stat_slot(kGroup, "far map, older cache", "shadow draws the older cache would have made", PC_STAT_COUNT);
    s_st_above = pc_stat_slot(kGroup, "maps above the older cache", "maps drawn with more than the older cache: must be 0", PC_STAT_COUNT);
    s_st_objects = pc_stat_slot(kGroup, "objects that can move", "placed objects outside the city's own", PC_STAT_LEVEL);
    s_st_moving = pc_stat_slot(kGroup, "objects moving", "of these, moved in the last 90 frames", PC_STAT_LEVEL);
    for (int k = 0; k < HK_N; k++) {
        const int all = k == HK_DIRECT && !own;
        const u32 fn = all ? 0x00183ABCu : hk[k].fn;
        S.prev[k] = ppu_hook_get(fn);
        ppu_hook_set(fn, all ? h_direct_all : hk[k].h);
    }
    fprintf(stderr, "[pcshadow] on: near map every frame; middle and far keep what stands still: made anew after %d / %d frames at most,"
            " %d a frame, or when it has to be; the far one is drawn every %d frames or past %.0f texels of movement (PS3_PC_SHADOW*)%s\n",
            pc_lsi(PC_LS_SH_MID_AGE), pc_lsi(PC_LS_SH_FAR_AGE), pc_lsi(PC_LS_SH_PER_FRAME), S.period, S.texels,
            own ? "" : "; characters told apart at 0x183ABC (no slot 0x2EF698 in this lift)");
    return 1;
}
