/* pc_walk.c -- the scene walk without the city: what is still to be culled, on the PC's side (work/maps/pc-game-blueprint.md
 * P3, track R1c). Title knowledge for the v1.04 EBOOT.
 *
 * WHAT IT REPLACES. The game's walk kicks, for every view and every cell of the world, one job that walks the cell's tree
 * of placed objects (210) and one for its cross-fading props (208), from 0x2ED354. Nearly all they find is the static
 * city, which the renderer now draws by itself (pc_city.h). Here the cells' objects are kept as arrays that change only
 * when something streams in or out (pc_walk_sync.h), without the draws the city makes; a view is one SIMD pass over what
 * is left, on the game's main thread, and its result is written as the same batches the jobs wrote. The render list
 * tickets (204) then come out of what is really in those batches (natives/main/render_passes.cpp).
 *
 * WHAT STAYS ON THE JOBS, cell by cell:
 *   - a cell whose objects could not be read whole (an opcode nobody knows, not all read yet)
 *   - a cell the city has little of: the jobs also know the occluders, this pass does not, so for a full list they are better
 *   - views the city does not draw (reflection, screens), and a view whose border planes are not known here
 * Those jobs leave out the city's draws too (g_wws_cull_owned), so nothing is drawn twice.
 *
 * ONE DECISION PER VIEW AND FRAME, made when the game asks for the view's culling: does the city draw in this view, and as
 * of which generation of the registry. Three things follow from it and from nothing else: what the arrays here leave out,
 * what the jobs leave out, and the city's place in the view's command stream: a token written where the pass has its
 * surface, bound and cleared (the main view: behind render group 1's opening, 0xD7404, which runs every frame whether or
 * not anything is in the group; a cascade: in front of its draw list, 0xCE35C). The token is an operation of its own, no
 * draw has to follow it: a shadow map with nothing but city in it needs none. A view without a decision is the game's.
 *
 * HOOKS (cheats/hooks.txt): 0x2EE4F0 (r3 light manager M, r4 view + 0x800: the view's border planes, before a job rewrites
 * their place), 0x2ED354 (r3 M, r4 view, r5 type), 0xCE35C (r3 view + 0x380), and [walk] 0xD7404, and 0x2EE1EC, 0x2EDECC,
 * 0x2ECBD8: a cell's lists were rebuilt, an object was added, an object was removed. Without the last three (an older lift)
 * all records are compared every frame; without 0xD7404 the main view stays the game's.
 *
 * SWITCHES
 *   PS3_PC_WALK=<0|1>        1 (default); 0 = the game's walk and all its jobs and tickets as they were, and no token, so
 *                            the city draws nothing either
 *   PS3_PC_CITY_SHADOW=<0|1> 1 (default); 0 = the shadow maps are the game's, whole; the picture's city stays
 *   PS3_PC_WALK_CELLS=<0|1>  0 (default): every cell is culled by its jobs, which leave out what the city draws. 1 = the cells
 *                            the city has most of are culled here instead. Measured on the crowd street (2026-12-22): 1 costs the
 *                            main thread 1 ms a frame and the whole program 2 ms more than 0. Not before it runs on a worker.
 *   PS3_PC_WALK_LOG=<0|1>    a line of counts every 10 s (default 1)
 */
#include "../../include/ps3emu/pc_stats.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../spurs/wws_njob.h"
#include "../video/pc_city.h"
#include "pc_walk_sync.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

typedef uint32_t u32;
typedef uint8_t u8;

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
int inf2_shadowcache_reused(u32 view);      /* inf2_shadowcache.c */
#include "pc_shadow.h"                       /* a kept shadow map: this frame draws the city alone, or without it */
int inf2_rthread_overlap(void);             /* inf2_rthread.c */
int inf2_gfx_words(ppu_context* c, const u32* w, u32 n);    /* inf2_gfx.c */
void pc_walk_mark_run(u32 id);
extern uint32_t g_j210_shadow_lod_k;        /* job210.c: PS3RECOMP_SHADOW_LOD, float bits, 0 = not read yet */

/* pc_city.c is another track's file: a tree without it has a city that owns nothing, and then this file does nothing */
#if defined(__has_include)
#  if __has_include("../video/pc_city.c") && __has_include("../video/pc_city_cull.h")
#    define HAVE_CITY 1
#  endif
#endif
#ifdef HAVE_CITY
#  include "../video/pc_city_cull.h"
#  define city_on      pc_city_on
#  ifdef PC_CITY_CULL_TAKE              /* the culling keeps the draw list of every generation it hands out */
#    define city_take(pass) pc_city_cull_take(pass)
#  else
#    define city_take(pass) pc_city_generation()
#  endif
#  define city_refused pc_city_cull_refused
#else
struct city_cull_view { float vp[16], cam[3], eye[3], hscale, fade_scale, min_px; u32 pass, flags, nplane; float plane[5][4], offset_factor, offset_units; };
enum { CITY_VIEW_OCCLUSION = 1, CITY_VIEW_STENCIL = 2, CITY_VIEW_NODEPTHCUT = 4, CITY_VIEW_PLANES = 5 };
static int city_on(void) { return 0; }
static u32 city_take(u32 pass) { (void)pass; return 0; }
static int city_refused(u32 pass) { (void)pass; return 1; }
static void rsx_draw_engine_city_mark(const struct city_cull_view* v) { (void)v; }
#endif
/* A decision's key: the pass and the registry's generation the view was built for. The same question under the same key
 * has the same answer for as long as a frame built with it is on its way, once the registry offers that (PC_CITY_OWNS_AT);
 * until then the answer is the newest one. */
#define KEY(gen, pass) ((gen) << 1 | (pass))
static int city_owns(u32 entry, u32 key)
{
#if !defined HAVE_CITY
    (void)entry; (void)key; return 0;
#elif defined PC_CITY_OWNS_AT
    return pc_city_owns_at(entry, key & 1u, key >> 1);
#else
    return pc_city_owns(entry, key & 1u);
#endif
}

#include "pc_walk_views.h"

typedef uint32_t __attribute__((aligned(1))) pw_u32u;
static inline u32 R32(u32 ea) { return __builtin_bswap32(*(volatile const pw_u32u*)(vm_base + ea)); }
static inline int gptr(u32 a) { return a >= 0x10000u && a < 0xC0000000u; }
static inline int pm_fast(u32 ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(u32 ea, u32 v)       /* a guest store as the lean lift makes it (inf2_shadowcache.c) */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile pw_u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static const uint8_t* rd(void* user, u32 ea, u32 n) { (void)user; return wws_pc_read(ea, n); }

#define CLS_MAIN    0x00953BE8u     /* the views' vtables: the main view, a sun-shadow cascade */
#define CLS_CASCADE 0x009449D0u
#define MAX_CELLS   256u            /* a longer list is a broken one */
#define ADD_BUDGET  256             /* objects read in one frame, all cells together (about 0.4 us each in the unit test) */
#define MOVERS      4u              /* a cell with more moving objects than this stays on its jobs */
#define OWN_BUDGET  0xFFFFFFFFu     /* clusters asked in one frame and tree: all, a view has one generation */
#define MARKS       64u             /* tokens on their way: one per decided view and frame */
#define LIST_STATE  0x009A1AE0u     /* -> +0x30: the view whose draw list is being drawn */
#define TOKEN       0x43495459u     /* 'CITY': the token's first word (cellGcmSys.c) */
#define SMALL_LIST  600u            /* draws the jobs' occluder test is not worth a job for */

typedef struct {
    pw_tree tree; pw_flat flat;
    u32 told, round;                /* the news counter and the frame it was last looked at */
    u32 retry;                      /* a refused tree is tried again in this round */
    u8 good, flat_good;
    u8 watched, pause;              /* looks since it was taken up; how long it is left alone next time (<< 9 rounds) */
    u32 busy, rest;                 /* objects that moved, 16 looks together; busy: on its jobs until this round (0 = no) */
} cell_part;
typedef struct { u32 ea, seen, news; u8 embedded; cell_part part[2]; } cell_t;    /* part: CITY_PASS_MAIN, CITY_PASS_SHADOW */

typedef struct { u32 view, n; int good; float p[PW_MAX_PLANES][4]; } planes_t;
typedef struct { volatile u32 id; struct city_cull_view v; } mark_t;

static struct {
    int no_cells;               /* every cell on its jobs (PS3_PC_WALK_CELLS); the city and its tokens stay */
    int log, all_records;       /* all_records: nobody tells what changed: compare everything every frame */
    ppu_hook_fn prev_2EE4F0, prev_2ED354, prev_told[3];
    volatile u32 told;          /* something changed and nobody knows where: every cell is compared whole */
    u32 n_told;
    cell_t** cell; u32 cells, cell_cap;
    planes_t pl[16]; u32 pl_next;
    u32 round[2], views[2][16], nviews[2], gen[2];     /* gen: the registry's generation this frame's views are built for */
    pwv_table dec;                  /* the views with a decision */
    int can_mark[2]; ppu_hook_fn prev_D7404, prev_CE35C;
    mark_t mark[MARKS]; u32 mark_id;
    volatile u32 n_lost, n_run;
    int budget;
    pw_list tmp;
    pw_out out[2];                  /* [1]: the embedded cell's objects (header byte 12) */
    u32* order; u32 order_cap;
    u8 list[(PW_BATCH_ITEMS * 8u + 127u) & ~127u] __attribute__((aligned(128)));
    /* since the last line */
    u32 n_marks, n_nomark, n_game;
    u32 calls, n_views, n_chained, n_noplanes, n_cells_pc, n_cells_job, n_syncs, n_batches, n_refused;
    unsigned long long n_tested, n_passed, n_items;
    u32 refusals;
    time_t t_last;
} S;

/* ---- the news: something of a cell's lists changed ------------------------------------------------------------------ *
 * cell 0: an object was added (0x2EDECC, r3 M) or removed (0x2ECBD8). Both know one list only, the one of the cell inside M
 * (0x2EDD1C puts it at M + 12 + 12 x kind): cars, people's things, all that comes and goes. */
static void told(int k, ppu_context* c, ppu_hook_body b, u32 cell)
{
    const int main_thread = c->thread_id == 1;
    if (S.prev_told[k]) S.prev_told[k](c, b); else ppu_hook_call(c, b);
    S.n_told++;
    if (!main_thread) { __atomic_add_fetch(&S.told, 1u, __ATOMIC_RELEASE); return; }       /* (the cells are the main thread's) */
    int found = 0;
    for (u32 i = 0; i < S.cells; i++) {
        cell_t* x = S.cell[i];
        if (cell ? x->ea == cell : x->embedded) { x->news++; found = 1; }
    }
    if (!found && !cell) __atomic_add_fetch(&S.told, 1u, __ATOMIC_RELEASE);                 /* (a cell not known yet is read whole anyway) */
}
static void h_2EE1EC(ppu_context* c, ppu_hook_body b)
{
    const u32 cell = (u32)c->gpr[3];
    const int dirty = gptr(cell) && vm_base[cell + 88u];        /* (called for every cell; a clean one returns at once) */
    if (dirty) { told(0, c, b, cell); return; }
    if (S.prev_told[0]) S.prev_told[0](c, b); else ppu_hook_call(c, b);
}
static void h_2EDECC(ppu_context* c, ppu_hook_body b) { told(1, c, b, 0); }
static void h_2ECBD8(ppu_context* c, ppu_hook_body b) { told(2, c, b, 0); }

/* ---- the view's border planes ---------------------------------------------------------------------------------------- *
 * P = view + 0x800: count at +0x2C, from +0x90 nodes of 32 bytes {plane, back, front}: a chain, back 0 (outside), front 1
 * (the next one). Job 216 writes the whole occluder tree over them later, so they are copied before it is kicked. */
static planes_t* planes_of(u32 view)
{
    for (u32 i = 0; i < 16u; i++) if (S.pl[i].view == view) return &S.pl[i];
    return NULL;
}
static void planes_read(u32 view)
{
    planes_t* t = planes_of(view);
    if (!t) { t = &S.pl[S.pl_next++ & 15u]; t->view = view; }
    t->good = 0;
    const u32 P = view + 0x800u, n = R32(P + 0x2Cu);
    if (!n || n > PW_MAX_PLANES) return;
    const u8* p = wws_pc_read(P + 0x90u, 32u * n);
    if (!p) return;
    for (u32 i = 0; i < n; i++) {
        for (int k = 0; k < 4; k++) t->p[i][k] = pw_rf(p + 32u * i + 4 * k);
        const float* q = t->p[i];
        const float len = q[0] * q[0] + q[1] * q[1] + q[2] * q[2];
        if (!(len > 0.96f && len < 1.04f) || !pw_sane(q[3]) || pw_r32(p + 32u * i + 16u) || (i + 1u < n && pw_r32(p + 32u * i + 20u) != 1u)) return;
    }
    t->n = n; t->good = 1;
}
static void h_2EE4F0(ppu_context* c, ppu_hook_body b)
{
    const u32 P = (u32)c->gpr[4];
    if (c->thread_id == 1 && gptr(P)) planes_read(P - 0x800u);
    if (S.prev_2EE4F0) S.prev_2EE4F0(c, b); else ppu_hook_call(c, b);
}

/* ---- the view, as 0x2ED354 puts it into its jobs' headers ------------------------------------------------------------- */
static int gf(u32 ea, float* f) { const u8* p = wws_pc_read(ea, 4); if (!p) return 0; *f = pw_rf(p); return 1; }

/* fade: the view's factor on the detail radii. *exact: the city's culling can say all of this view's rules (it has no
 * smallest size and no zeroed bands: the far cascade has both) */
static int view_read(u32 view, u32 type, const planes_t* t, pw_view* tree, pw_view* flat, float* fade, float* fade_zero, int* exact)
{
    memset(tree, 0, sizeof *tree);
    if (t) { tree->planes = t->n; memcpy(tree->plane, t->p, sizeof t->p); }
    /* idx: -1 .. 3 (the cascades'); the game's two tables have five entries, the first one for -1 */
    const u32 eye = R32(view + 0x2F0u), idx = R32(view + 0x284u), flags = R32(view + 0x288u);
    if (!gptr(eye) || idx + 1u > 4u) return 0;
    const u8* cam = wws_pc_read(eye + 0x89F0u, 16), *mask = wws_pc_read(0x00A6EB40u, 32), *radii = wws_pc_read(0x009DB384u, 28);
    const u8* none = wws_pc_read(0x0074A0F8u + 4u * (idx + 1u), 4), *w = wws_pc_read(0x00A6E1F0u + 0x6D0u, 4);
    float wide, size, a, tan_;
    if (!cam || !mask || !radii || !none || !w || !gf(eye + 0x2B0u, &wide) || !gf(0x009D7210u, &tree->hscale) ||
        !gf(0x0074A0F8u + 4u * (idx + 1u) + 0x14u, &size) || !gf(view + 0x2A8u, &tan_)) return 0;
    const u32 world = pw_r32(w);
    if (world > 15u || !gf(0x009D7224u + 20u * world + 12u, &a)) return 0;
    for (int k = 0; k < 3; k++) { tree->cam[k] = pw_rf(cam + 4 * k); if (!pw_sane(tree->cam[k])) return 0; }
    if (!(wide > 0.f && wide < 1e6f)) return 0;                 /* (a NaN radius would hide everything) */
    if (!(tree->hscale >= 0.f && tree->hscale < 1e6f) || !(size >= 0.f && size < 1e9f) || !(tan_ > -1e6f && tan_ < 1e6f) || !(a > -1e6f && a < 1e6f)) return 0;
    tree->minsize2 = size * size;
    tree->ratio = (a * tan_) * (a * tan_);
    tree->facing = (flags >> 5) & 1u;
    pw_view_groups(tree, mask);
    /* Detail distance above 1.0 widens the radii; the cascades keep the game's (job210.c, GitHub #165) */
    float div = 1.f;
    if (type == 2u) { const u32 v = __atomic_load_n(&g_wws_lod_shadow_div, __ATOMIC_ACQUIRE); float d; memcpy(&d, &v, 4); if (d > 1.f && d < 64.f) div = d; }
    const int32_t skip = (int32_t)pw_r32(none);
    /* what the city's culling has a rule for: the radii, all of them scaled alike; the smallest object and the detail bands a
     * far shadow map leaves out. It has none for the ratio (levels 12-15) */
    *fade = wide / div; *fade_zero = 0.f; *exact = tree->ratio <= 0.f;
#ifdef CITY_VIEW_LIMITS
    if (skip >= (int)PW_BANDS) *exact = 0; else if (skip > 0) *fade_zero = pw_rf(radii + 4 * skip);
    if (!pw_sane(*fade_zero)) return 0;
#else
    if (skip > 0 || size != 0.f) *exact = 0;
#endif
    for (int k = 0; k < (int)PW_BANDS; k++) tree->radius2[k] = k < skip ? 0.f : pw_square(pw_rf(radii + 4 * k) * wide / (k < 6 ? div : 1.f));
    *flat = *tree;
    if (type == 2u) {                                           /* Far shadow detail (PS3RECOMP_SHADOW_LOD): the tree jobs' only */
        const u32 v = __atomic_load_n(&g_j210_shadow_lod_k, __ATOMIC_ACQUIRE); float k; memcpy(&k, &v, 4);
        if (v && k > 1.f && k < 1e6f) tree->minsize2 *= k;
    }
    return 1;
}

/* ---- the cells ------------------------------------------------------------------------------------------------------- */
static cell_t* cell_of(u32 ea)
{
    for (u32 i = 0; i < S.cells; i++) if (S.cell[i]->ea == ea) return S.cell[i];
    if (!pw_room((void**)&S.cell, &S.cell_cap, S.cells + 1u, sizeof *S.cell)) return NULL;
    cell_t* x = (cell_t*)calloc(1, sizeof *x);
    if (!x) return NULL;
    x->ea = ea; x->part[0].told = x->part[1].told = S.told - 1u;
    return S.cell[S.cells++] = x;
}
static void cells_gone(u32 round)
{
    for (u32 i = 0; i < S.cells; ) {
        cell_t* x = S.cell[i];
        if (round - x->seen < 300u) { i++; continue; }
        for (int p = 0; p < 2; p++) { pw_tree_free(&x->part[p].tree); pw_flat_free(&x->part[p].flat); }
        free(x);
        S.cell[i] = S.cell[--S.cells];
    }
}
static void refused(u32 cell, const char* what, int why, u32 ea, u32 op)
{
    static const char* const name[PW_REASONS] = { "-", "an unknown opcode", "not readable", "a bad jump", "a bad bucket", "too deep", "a bad size", "no memory" };
    S.n_refused++;
    if (S.refusals++ < 16u)
        fprintf(stderr, "[walk] cell %08X stays on its jobs: %s, %s (at %08X, opcode %u)\n", cell, what, name[why > 0 && why < PW_REASONS ? why : 0], ea, op);
}

/* one frame's look at a cell in one pass: 1 = it can be culled here */
static int part_ready(cell_t* x, u32 pass, u32 key, u32 round)
{
    cell_part* q = &x->part[pass];
    if (q->round == round) return q->good && q->flat_good;
    if (S.no_cells) return 0;
    q->round = round;
    const u32 type = pass == CITY_PASS_MAIN ? 0u : 2u, gen = S.gen[pass], news = __atomic_load_n(&S.told, __ATOMIC_ACQUIRE) + x->news;
    /* Cars, people's things and all else that moves stand in these lists too, and a moved object has to be read again. The
     * city has none of them: a cell with many stays on its jobs, where it costs the main thread nothing. */
    if (q->rest) {
        if ((int32_t)(round - q->rest) < 0) return q->good = 0;
        q->rest = 0; q->busy = 0; q->watched = 0;
    }
    /* the tree */
    const u32 handle = R32(x->ea + 12u * type);
    const u8* h = gptr(handle) ? wws_pc_read(handle, 4) : NULL;
    const u32 root = h ? pw_r32(h) : 0;
    int whole = q->told != news || S.all_records || !q->good;
    if (!whole && !pw_tree_watch(&q->tree, root, rd, NULL, &S.tmp)) whole = 1;
    if (whole && !(q->tree.why != PW_OK && q->told == news && (int32_t)(round - q->retry) < 0)) {
        q->good = (u8)pw_tree_sync(&q->tree, root, rd, NULL, city_owns, key, gen, &S.budget);
        q->told = news;
        S.n_syncs++;
        if (q->watched >= 4u) q->busy += q->tree.moved;         /* (the first looks catch up with what moved since the last time) */
        if (q->tree.why != PW_OK) { q->retry = round + 64u; refused(x->ea, "its tree", q->tree.why, q->tree.why_ea, q->tree.why_op); }
    }
    if (++q->watched >= 20u) {
        const u32 busy = q->busy;
        q->busy = 0; q->watched = 4;
        if (busy > 16u * MOVERS) {
            if (q->pause < 16u) q->pause = q->pause ? (u8)(2u * q->pause) : 1u;
            q->rest = round + ((u32)q->pause << 9); if (!q->rest) q->rest = 1;
            return q->good = 0;
        }
        q->pause >>= 1;
    }
    if (q->good) {
        pw_tree_owners(&q->tree, gen, city_owns, key, OWN_BUDGET);
        q->good = q->tree.ready;
    }
    /* its cross-fading props: a handful, looked at whole every time */
    const u32 fl = R32(x->ea + 0x5Cu), fn = R32(x->ea + 0x60u);
    const u8* list = fn && fn <= 4096u && gptr(fl) ? wws_pc_read(fl, 28u * fn) : NULL;
    if (!fn) { q->flat.ents = q->flat.boxes = q->flat.items = q->flat.left = 0; q->flat_good = 1; }
    else if (!list) q->flat_good = 0;
    else if (q->flat_good && pw_flat_same(&q->flat, list, fn, rd, NULL)) pw_flat_owners(&q->flat, city_owns, key);
    else {
        const int e = pw_flat_read(&q->flat, list, fn, type, rd, NULL, city_owns, key);
        q->flat_good = e == PW_OK;
        if (e) refused(x->ea, "its cross-fading props", e, fl, 0);
    }
    return q->good && q->flat_good;
}

/* ---- the batches, as cull_core.h cull_publish writes them ------------------------------------------------------------- */
static void publish(u32 M, const pw_out* o, const pw_batch_key* key)
{
    if (!o->n) return;
    const u32 lim1 = R32(M + 0x108u), lim2 = R32(M + 0x188u);
    u32 ends[PW_BUCKETS];
    pw_sort(o, S.order, ends);
    for (u32 first = 0; first < o->n; first += PW_BATCH_ITEMS) {
        const u32 n = o->n - first < PW_BATCH_ITEMS ? o->n - first : PW_BATCH_ITEMS, bytes = (8u * n + 127u) & ~127u;
        u8 hdr[512] __attribute__((aligned(16)));
        const u32 hea = wws_pc_add(M + 0x100u, 512u);
        if (!hea || hea + 512u > lim1) { wws_cull_room_note(0, 0); caps_room_note(0, 0); __atomic_add_fetch(&g_caps_cull_drop[0], 1u, __ATOMIC_RELAXED); continue; }
        wws_cull_room_note(0, lim1 - (hea + 512u)); caps_room_note(0, lim1 - (hea + 512u));
        u32 lea = wws_pc_add(M + 0x180u, bytes);
        if (lea && lea + bytes > lim2) lea = 0;
        pw_batch(o, S.order, ends, first, n, key, hdr, S.list);
        if (lea) {
            wws_cull_room_note(1, lim2 - (lea + bytes)); caps_room_note(1, lim2 - (lea + bytes));
            memset(S.list + 8u * n, 0, bytes - 8u * n);
            wws_pc_put(lea, S.list, bytes);                     /* (the list first: its header says it is there) */
        } else {
            memset(hdr + 0x10, 0, 496);
            wws_cull_room_note(1, 0); caps_room_note(1, 0); __atomic_add_fetch(&g_caps_cull_drop[1], 1u, __ATOMIC_RELAXED);
        }
        const u32 be = __builtin_bswap32(lea); memcpy(hdr + 8, &be, 4);
        wws_pc_put(hea, hdr, 512u);
        S.n_batches++;
    }
}

/* ---- the decision, and the city's place in the pass --------------------------------------------------------------------- */
static u32 key_of_view(u32 view) { return pwv_key(&S.dec, view); }        /* the culling jobs' threads */
/* the view as the city's culling takes it. The pass's matrix and camera: what job 204 gets, view + 0x480 / + 0x4C0 (0xCE9E8
 * wrote them just before this) */
static int mark_view(u32 view, u32 pass, u32 key, const pw_view* w, float fade, float fade_zero, struct city_cull_view* v)
{
    memset(v, 0, sizeof *v);
    const u8* m = wws_pc_read(view + 0x480u, 0x50u);
    if (!m) return 0;
    for (int k = 0; k < 16; k++) { v->vp[k] = pw_rf(m + 4 * k); if (!pw_sane(v->vp[k])) return 0; }
    for (int k = 0; k < 3; k++) { v->cam[k] = pw_rf(m + 0x40 + 4 * k); v->eye[k] = w->cam[k]; if (!pw_sane(v->cam[k])) return 0; }
    v->hscale = w->hscale; v->fade_scale = fade;
#ifdef CITY_VIEW_LIMITS
    v->min_size = sqrtf(w->minsize2 > 0.f ? w->minsize2 : 0.f); v->fade_zero = fade_zero;
#else
    (void)fade_zero;
#endif
    v->pass = pass;
    v->flags = pass == CITY_PASS_MAIN ? CITY_VIEW_OCCLUSION | CITY_VIEW_STENCIL : CITY_VIEW_NODEPTHCUT;     /* (casters in front of a map are clamped) */
    if (pass == CITY_PASS_SHADOW)                               /* its border is narrower than its map; any few of the planes are right */
        for (; v->nplane < w->planes && v->nplane < CITY_VIEW_PLANES; v->nplane++) {
            const float* q = w->plane[v->nplane];
            for (int k = 0; k < 3; k++) v->plane[v->nplane][k] = q[k];
            v->plane[v->nplane][3] = -q[3];
        }
    v->offset_factor = 1.f; v->offset_units = 2000.f;
#ifdef CITY_VIEW_GENERATION
    v->generation = key >> 1;
#endif
    (void)key;
    return 1;
}
static void mark_send(ppu_context* c, u32 view, u32 cls)
{
    decision_t* d = pwv_find(&S.dec, view);
    if (!d || !d->armed || R32(view) != cls) return;
    d->armed = 0;
    if (!++S.mark_id) S.mark_id = 1;
    mark_t* m = &S.mark[S.mark_id % MARKS];
    __atomic_store_n(&m->id, 0u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m->v = d->v;
    __atomic_store_n(&m->id, S.mark_id, __ATOMIC_RELEASE);
    const u32 w[3] = { 0x00080100u, TOKEN, S.mark_id };         /* NO_OPERATION with two words */
    if (inf2_gfx_words(c, w, 3)) { S.n_marks++; return; }
    if (S.n_nomark++ < 4u) fprintf(stderr, "[walk] no room for the city's token: this frame's %s has no city\n", cls == CLS_MAIN ? "picture" : "shadow map");
}
/* the draw engine's thread, in stream order (cellGcmSys.c) */
void pc_walk_mark_run(u32 id)
{
    const mark_t* m = &S.mark[id % MARKS];
    struct city_cull_view v;
    if (id && __atomic_load_n(&m->id, __ATOMIC_ACQUIRE) == id) {
        v = m->v;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&m->id, __ATOMIC_RELAXED) == id) { S.n_run++; rsx_draw_engine_city_mark(&v); return; }
    }
    S.n_lost++;
}
static void h_D7404(ppu_context* c, ppu_hook_body b)            /* render group 1 opens: the picture's surface, cleared */
{
    if (S.prev_D7404) S.prev_D7404(c, b); else ppu_hook_call(c, b);
    const u32 st = R32(LIST_STATE), view = gptr(st) ? R32(st + 0x30u) : 0;
    if (gptr(view)) mark_send(c, view, CLS_MAIN);
}
static void h_CE35C(ppu_context* c, ppu_hook_body b)            /* a cascade's draw list, its surface set and cleared */
{
    const u32 view = (u32)c->gpr[3] - 0x380u;
    if (gptr(view)) mark_send(c, view, CLS_CASCADE);
    if (S.prev_CE35C) S.prev_CE35C(c, b); else ppu_hook_call(c, b);
}

/* ---- a view's cull kicks ---------------------------------------------------------------------------------------------- */
static void log_line(void)
{
    if (!S.log || (S.calls & 63u)) return;
    const time_t now = time(NULL);
    if (!S.t_last) { S.t_last = now; return; }
    if (now - S.t_last < 10) return;
    S.t_last = now;
    const double v = S.n_views ? 1.0 / S.n_views : 0;
    u32 live[2] = { 0, 0 }, left[2] = { 0, 0 }, vis[2] = { 0, 0 };
    for (u32 i = 0; i < S.cells; i++) for (int p = 0; p < 2; p++) {
        const cell_part* q = &S.cell[i]->part[p];
        live[p] += q->tree.L.items_live + q->flat.items; left[p] += q->tree.L.items_left + q->flat.left; vis[p] += q->tree.L.visits + q->flat.boxes;
    }
    fprintf(stderr, "[walk] a view: %.1f cells here, %.1f on jobs, %.0f boxes tested, %.0f seen, %.0f draws, %.1f batches | draws left of all: main %u of %u, shadow %u of %u "
            "(%u + %u boxes) | %u views here, %u without border planes, %u the game's, %u reused; %u tokens sent, %u met, %u lost; "
            "%u whole compares, %u refusals; views: %u in use of %u places, %u took an old one's, %u turned away (all in use)\n",
            S.n_cells_pc * v, S.n_cells_job * v, S.n_tested * v, S.n_passed * v, S.n_items * v, S.n_batches * v, left[0], live[0], left[1], live[1],
            vis[0], vis[1], S.n_views, S.n_noplanes, S.n_game, S.n_chained, S.n_marks, S.n_run, S.n_lost, S.n_syncs, S.n_refused,
            pwv_in_use(&S.dec), PWV_MAX, S.dec.reused, S.dec.full);
    {   /* why objects are read again: a standing city reads none */
        const pw_news* w = &s_pw_news;
        static u32 told_was;
        const u32 now_told = S.n_told;
        fprintf(stderr, "[walk] read again: %u objects, %u dropped, %u put off (no budget left); the game told %u changes; compared whole for root %u, blocks %u, link %u (%08X: %08X -> %08X), "
                "hole %u, record %u, stream %u; words that differed:", w->added, w->dropped, w->late, now_told - told_was, w->why[0], w->why[1], w->why[2], w->link_ea, w->link_was, w->link_is, w->why[3], w->why[4], w->why[5]);
        for (u32 k = 0; k < PW_REC_BYTES / 4u; k++) if (w->word[k]) fprintf(stderr, " %u:%u", k, w->word[k]);
        u32 unready = 0, worst = 0, worst_n = 0, worst_p = 0, resting = 0, rest_n = 0;
        for (u32 i = 0; i < S.cells; i++) for (u32 p = 0; p < 2u; p++) {
            const cell_part* q = &S.cell[i]->part[p];
            if (q->rest) { resting++; rest_n += q->tree.places; continue; }
            if (q->tree.ready) continue;
            unready++;
            if (q->tree.places > worst_n) { worst = S.cell[i]->ea; worst_n = q->tree.places; worst_p = p; }
        }
        fprintf(stderr, "; %u of %u trees not whole (the largest: cell %08X pass %u, %u objects); %u left to their jobs for the things that move in them (%u objects)\n", unready, 2u * S.cells, worst, worst_p, worst_n, resting, rest_n);
        told_was = now_told;
        memset(&s_pw_news, 0, sizeof s_pw_news);
    }
    S.n_marks = S.n_run = S.n_lost = S.n_game = 0;
    S.n_views = S.n_chained = S.n_noplanes = S.n_cells_pc = S.n_cells_job = S.n_syncs = S.n_batches = S.n_refused = 0;
    S.n_tested = S.n_passed = S.n_items = 0;
}

static void chain_2ED354(ppu_context* c, ppu_hook_body b)
{
    if (S.prev_2ED354) S.prev_2ED354(c, b); else ppu_hook_call(c, b);
}
static uint64_t* s_st[5];                               /* pc_stats.h: the city rows */
static int s_shadows = 1;                               /* PS3_PC_CITY_SHADOW, live */
static void shadows_set(int on) { __atomic_store_n(&s_shadows, on != 0, __ATOMIC_RELAXED); }
static void h_2ED354(ppu_context* c, ppu_hook_body b)
{
    const u32 M = (u32)c->gpr[3], view = (u32)c->gpr[4], type = (u32)c->gpr[5];
    decision_t* d = c->thread_id == 1 ? pwv_ask(&S.dec, view) : pwv_find(&S.dec, view);
    if (d) { d->armed = 0; __atomic_store_n(&d->key, 0u, __ATOMIC_RELEASE); }   /* the game's, until decided below */
    if (c->thread_id != 1 || !gptr(M) || !gptr(view)) { chain_2ED354(c, b); return; }
    const u32 cls = R32(view);
    const u32 pass = type == 0u && cls == CLS_MAIN ? CITY_PASS_MAIN : type == 2u && cls == CLS_CASCADE ? CITY_PASS_SHADOW : CITY_PASS_COUNT;
    if (pass == CITY_PASS_COUNT || !S.can_mark[pass] || (pass == CITY_PASS_SHADOW && !__atomic_load_n(&s_shadows, __ATOMIC_RELAXED))) { chain_2ED354(c, b); return; }
    planes_t* t = planes_of(view);
    const int planes = t && t->good;
    if (t) t->good = 0;                                         /* (this frame's only) */
    S.calls++;
    if (inf2_shadowcache_reused(view) || pc_shadow_filters(view)) { S.n_chained++; chain_2ED354(c, b); return; }
    /* a view that comes again: the next frame */
    u32 i = 0;
    while (i < S.nviews[pass] && S.views[pass][i] != view) i++;
    if (i < S.nviews[pass] || S.nviews[pass] == 16u) { S.nviews[pass] = 0; S.round[pass]++; S.budget = ADD_BUDGET; if (pass == CITY_PASS_MAIN) cells_gone(S.round[pass]); }
    if (!S.nviews[pass]) S.gen[pass] = city_take(pass);
    S.views[pass][S.nviews[pass]++] = view;
    /* the decision. Tokens go out before the city owns anything: the first one drawn is what makes it own */
    pw_view vt, vf; float fade = 1.f, zero = 0.f; int exact = 0;
    const u32 key = KEY(S.gen[pass], pass);
    if (!d) d = pwv_add(&S.dec, view);
    if (!d || !S.gen[pass] || city_refused(pass) || !view_read(view, type, planes ? t : NULL, &vt, &vf, &fade, &zero, &exact) || !exact ||
        !mark_view(view, pass, key, &vt, fade, zero, &d->v)) { S.n_game++; chain_2ED354(c, b); log_line(); return; }
    d->armed = 1;
    __atomic_store_n(&d->key, key, __ATOMIC_RELEASE);
    if (!planes) { S.n_noplanes++; chain_2ED354(c, b); log_line(); return; }        /* (on the jobs, without the city's draws) */

    /* the cells: each one culled here is taken out of the game's list while its kicks run */
    u32 cell[MAX_CELLS], n = 0, served = 0; u8 here[MAX_CELLS];
    pw_counts cnt = { 0, 0, 0 };
    S.out[0].n = S.out[1].n = 0;
    for (u32 ea = R32(M); ea; ea = R32(ea + 0x6Cu)) {
        if (n == MAX_CELLS || !gptr(ea)) {
            static int said;
            if (!said) { said = 1; fprintf(stderr, "[walk] the list of the world's cells is broken or longer than %u (%08X): the game's own way\n", MAX_CELLS, ea); }
            chain_2ED354(c, b); return;
        }
        cell[n] = ea; here[n] = 0;
        cell_t* x = cell_of(ea);
        if (x) {
            x->seen = S.round[CITY_PASS_MAIN];
            x->embedded = ea == M + 12u;
            if (part_ready(x, pass, key, S.round[pass] + 1u)) {
                cell_part* q = &x->part[pass];
                const u32 left = q->tree.L.items_left + q->flat.left, all = q->tree.L.items_live + q->flat.items;
                pw_out* o = &S.out[ea == M + 12u];
                const u32 n0 = o->n, n1 = S.out[0].n;
                if (left * 2u <= all || (left <= SMALL_LIST && left < all)) {
                    here[n] = pw_cull(&q->tree.L, &vt, o, &cnt) && pw_flat_cull(&q->flat, &vf, rd, NULL, &S.out[0], &cnt);
                    if (!here[n]) { S.out[0].n = n1; o->n = n0; }
                }
            }
        }
        served += here[n++];
    }
    const u32 most = S.out[0].n > S.out[1].n ? S.out[0].n : S.out[1].n;
    if (!served || !pw_room((void**)&S.order, &S.order_cap, most + 1u, 4u)) served = 0;
    S.n_views++; S.n_cells_pc += served; S.n_cells_job += n - served;
    if (s_st[0]) { pc_stat_add(s_st[3], served); pc_stat_add(s_st[4], n - served); }
    if (!served) { chain_2ED354(c, b); log_line(); return; }
    S.n_tested += cnt.tested; S.n_passed += cnt.passed; S.n_items += cnt.items;
    if (s_st[0]) {                                      /* (per view: a few a frame) */
        pc_stat_add(s_st[0], cnt.tested); pc_stat_add(s_st[1], cnt.items); pc_stat_add(s_st[2], cnt.tested - cnt.passed);
    }
    const u32 id = R32(view + 0x8868u);
    for (u32 k = 0; k < 2u; k++) { const pw_batch_key key = { view, id, (u8)k }; publish(M, &S.out[k], &key); }

    u32 at = M;
    for (u32 k = 0; k < n; k++) if (!here[k]) { if (R32(at) != cell[k]) W32(at, cell[k]); at = cell[k] + 0x6Cu; }
    if (R32(at)) W32(at, 0);
    chain_2ED354(c, b);
    for (u32 k = 0, l = M; k < n; k++) { if (R32(l) != cell[k]) W32(l, cell[k]); l = cell[k] + 0x6Cu; if (k + 1u == n && R32(l)) W32(l, 0); }
    log_line();
}

/* ---- install (inf2_dlogic.c, after inf2_shadowcache_install: this one's 0x2ED354 calls that one's) ---------------------- */
void pc_walk_install(void)
{
    const char* e = getenv("PS3_PC_WALK");
    const int want = !(e && *e == '0');
    e = getenv("PS3_PC_WALK_CELLS"); S.no_cells = !(e && *e == '1');
#ifdef HAVE_CITY
    pc_switch_add("PS3_PC_CITY", "City", "the city's buildings are drawn by the PC path", city_on() != 0, city_on() ? pc_city_set_live : NULL);
#else
    pc_switch_add("PS3_PC_CITY", "City", "the city's buildings are drawn by the PC path", 0, NULL);
#endif
    if (!city_on()) {
#ifdef HAVE_CITY
        fprintf(stderr, "[walk] the scene walk as the game's: the city path is off (PS3_PC_CITY=0)\n");
#else
        fprintf(stderr, "[walk] the scene walk as the game's: no city path in this build\n");
#endif
        return;
    }
    if (!want) {
        pc_switch_add("PS3_PC_WALK", "City", "the scene is walked by PC code", 0, NULL);
        fprintf(stderr, "[walk] the scene walk as the game's (PS3_PC_WALK=0)\n"); return;
    }
    if (!ppu_hook_exists(0x002EE4F0u) || !ppu_hook_exists(0x002ED354u)) {
        fprintf(stderr, "[walk] the scene walk as the game's: this lift has no hook slot 0x2EE4F0 / 0x2ED354\n");
        return;
    }
    e = getenv("PS3_PC_WALK_LOG");
    S.log = !(e && *e == '0');
    if (inf2_rthread_overlap()) {       /* the next frame's decisions would be made while this one's views are drawn */
        fprintf(stderr, "[walk] the scene walk as the game's: the render thread overlap (PS3_PC_RTHREAD=2) is on\n");
        return;
    }
    s_st[0] = pc_stat_slot("City", "pieces walked", "city boxes looked at for every view", PC_STAT_COUNT);
    s_st[1] = pc_stat_slot("City", "pieces drawn", "city pieces handed on to be drawn", PC_STAT_COUNT);
    s_st[2] = pc_stat_slot("City", "pieces skipped", "city boxes out of view or too small", PC_STAT_COUNT);
    s_st[3] = pc_stat_slot("City", "city cells by PC code", "parts of the city walked by the PC path", PC_STAT_COUNT);
    s_st[4] = pc_stat_slot("City", "city cells by the game", "parts of the city left to the game's jobs", PC_STAT_COUNT);
    pc_switch_add("PS3_PC_WALK", "City", "the scene is walked by PC code", 1, NULL);
    e = getenv("PS3_PC_CITY_SHADOW"); s_shadows = !(e && *e == '0');
    pc_switch_add("PS3_PC_CITY_SHADOW", "City", "the city's shadows are drawn by the PC path", s_shadows, shadows_set);
    static const struct { u32 fn; ppu_hook_fn h; } news[3] = { { 0x002EE1ECu, h_2EE1EC }, { 0x002EDECCu, h_2EDECC }, { 0x002ECBD8u, h_2ECBD8 } };
    for (int k = 0; k < 3; k++) if (!ppu_hook_exists(news[k].fn)) S.all_records = 1;
    if (!S.all_records) for (int k = 0; k < 3; k++) { S.prev_told[k] = ppu_hook_get(news[k].fn); ppu_hook_set(news[k].fn, news[k].h); }
    S.can_mark[CITY_PASS_MAIN] = ppu_hook_exists(0x000D7404u) != 0; S.can_mark[CITY_PASS_SHADOW] = ppu_hook_exists(0x000CE35Cu) != 0;
    if (S.can_mark[CITY_PASS_MAIN]) { S.prev_D7404 = ppu_hook_get(0x000D7404u); ppu_hook_set(0x000D7404u, h_D7404); }
    if (S.can_mark[CITY_PASS_SHADOW]) { S.prev_CE35C = ppu_hook_get(0x000CE35Cu); ppu_hook_set(0x000CE35Cu, h_CE35C); }
    g_wws_cull_owned = city_owns;       /* the culling jobs leave out what the city draws in the views decided here */
    g_wws_cull_owned_view = key_of_view;
    S.prev_2EE4F0 = ppu_hook_get(0x002EE4F0u); ppu_hook_set(0x002EE4F0u, h_2EE4F0);
    S.prev_2ED354 = ppu_hook_get(0x002ED354u); ppu_hook_set(0x002ED354u, h_2ED354);
    fprintf(stderr, "[walk] the scene walk without the city: main view %s, shadow maps %s; objects kept as arrays, changes %s (PS3_PC_WALK=0: off)\n",
            S.can_mark[0] ? "yes" : "no (this lift has no hook slot 0xD7404)", S.can_mark[1] ? "yes" : "no (no hook slot 0xCE35C)",
            S.all_records ? "found by comparing all records each frame (this lift has no [walk] hook slots)" : "told by the game");
}
