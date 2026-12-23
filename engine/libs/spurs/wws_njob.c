/* wws_njob.c -- native job modules on the runner (Track B2). See wws_njob.h.
 *
 * The registry (the modules in native_jobs/), the descriptor decode, the game's services (guest memory with the
 * MFC's PUT and atomic semantics), the dispatch from wws_runner.c's run_one, the verify mode and the stats. */
#include "wws_njob.h"
#include "../../runtime/spu/spu_context.h"
#include "../../runtime/spu/spu_coherency.h"
#include "../../runtime/spu/spu_dma.h"
#include "../../runtime/platform/win32_compat.h"
#include "../../include/ps3emu/ps3_settings.h"   /* PS3_NATIVE_CULL live (tests) */
#include "../../include/ps3emu/ps3_cpu.h"        /* the native cull jobs are AVX2/FMA code */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
extern void (*g_spu_put_hook)(uint32_t ea, uint32_t size);

/* ---- the registry ------------------------------------------------------------------------------ */
extern const wws_nmod wws_nmod_210, wws_nmod_208, wws_nmod_209, wws_nmod_212;
/* 219 the light tiles, 226 the ambient occlusion (native_jobs/job219.c): the GPU does the work, these the bookkeeping */
extern const wws_nmod wws_nmod_219, wws_nmod_226;
extern const wws_nmod wws_nmod_203;   /* the see-through effects' draw list (native_jobs/job203.c) */
extern const wws_nmod wws_nmod_205, wws_nmod_205_v3;   /* a particle emitter's step (native_jobs/job205.c; _v3: AVX2 + FMA3) */
extern const wws_nmod wws_nmod_206, wws_nmod_206_v3;   /* the small pieces effects throw about (native_jobs/job206.c; _v3 = AVX2) */
extern const wws_nmod wws_nmod_223;   /* the skinned and loose meshes (native_jobs/job223.c) */
extern const wws_nmod wws_nmod_224;   /* who walks or drives where around the player (native_jobs/job224.c) */
extern const wws_nmod wws_nmod_207, wws_nmod_207_v3;   /* streaks (native_jobs/job207.c; _v3: AVX2 + FMA3) */
extern const wws_nmod wws_nmod_221;   /* the order of a geometry pass's meshes (native_jobs/job221.c) */
extern const wws_nmod wws_nmod_210_v2, wws_nmod_208_v2, wws_nmod_209_v2;   /* native_jobs/job2xx_v2.c: no AVX2 */
/* (native/spu, 2026-12-09) whole jobs as PC functions (the "PC language" order, work/maps/native-port-plan.md
 * row 2): 204 the render-list builder, whole (native_jobs/job204.c) */
extern const wws_nmod wws_nmod_204, wws_nmod_204_avx, wws_nmod_204_v3;   /* (native/lists) job204_avx.c, job204_v3.c */
int wws_204_run_at_avx(wws_njob*, uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*);
int wws_204_run_at_v3(wws_njob*, uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*);
/* 220 the batched segment queries against the static collision (native_jobs/job220.c; SSE4.1 only, one build) */
extern const wws_nmod wws_nmod_220;
/* 213 the per-body narrowphase vs the static collision (native_jobs/job213.c, job213_contact.h): the whole job */
extern const wws_nmod wws_nmod_213, wws_nmod_213_v3;   /* job213_v3.c: AVX2 / FMA3 */
/* 217 the electric arcs (native_jobs/job217.c): the whole job */
extern const wws_nmod wws_nmod_217, wws_nmod_217_v3;   /* job217_v3.c: AVX2 / FMA3 */
/* 218 the skeletal animation, characters and props (native_jobs/job218.c): PC code from the clips to the matrices; a job of a
 * kind never seen declines and is named in the log. PS3_NATIVE_J218=0 turns it off (the lifted job) */
extern const wws_nmod wws_nmod_218, wws_nmod_218_v2;   /* job218_v2.c: no AVX2 / FMA3 */
/* job218_avx.c: the same compiled for AVX (no AVX2 / FMA3: Sandy / Ivy Bridge); taken in the v2 table when the CPU has AVX.
 * PS3_NATIVE_J218_AVX=0: the SSE4.1 build */
extern const wws_nmod wws_nmod_218_avx;
/* (native/j201, 2026-12-17) 201 the particle emitters (native_jobs/job201.c; job201_v3.c: AVX2 / FMA3). PS3_PC_J201=0: off */
extern const wws_nmod wws_nmod_201, wws_nmod_201_v3;
/* (native/jgeo, 2026-12-17) 200 the walking people (native_jobs/job200.c): path, avoidance, the move over the navigation mesh */
extern const wws_nmod wws_nmod_200;
/* 216 the light volumes' BSP (native_jobs/job216.c) */
extern const wws_nmod wws_nmod_216, wws_nmod_216_v3;
extern const wws_nmod wws_nmod_225;                  /* street traffic */
/* one module a line, so that branches adding jobs merge */
static const wws_nmod* const s_mods_v3[] = {
    &wws_nmod_210,
    &wws_nmod_208,
    &wws_nmod_209,
    &wws_nmod_212,
    &wws_nmod_204_v3,
    &wws_nmod_220,
    &wws_nmod_213_v3,
    &wws_nmod_218,
    &wws_nmod_201_v3,
    &wws_nmod_219,
    &wws_nmod_226,
    &wws_nmod_217_v3,
    &wws_nmod_200,
    &wws_nmod_216_v3,
    &wws_nmod_225,
    &wws_nmod_203,
    &wws_nmod_205_v3,
    &wws_nmod_221,
    &wws_nmod_207_v3,
    &wws_nmod_224,
    &wws_nmod_223,
    &wws_nmod_206_v3,
};
static const wws_nmod* const s_mods_v2[] = {
    &wws_nmod_210_v2,
    &wws_nmod_208_v2,
    &wws_nmod_209_v2,
    &wws_nmod_212,
    &wws_nmod_204,
    &wws_nmod_220,
    &wws_nmod_213,
    &wws_nmod_218_v2,
    &wws_nmod_201,
    &wws_nmod_219,
    &wws_nmod_226,
    &wws_nmod_217,
    &wws_nmod_200,
    &wws_nmod_216,
    &wws_nmod_225,
    &wws_nmod_203,
    &wws_nmod_205,
    &wws_nmod_221,
    &wws_nmod_207,
    &wws_nmod_224,
    &wws_nmod_223,
    &wws_nmod_206,
};
static const wws_nmod* const s_mods_v2avx[] = {
    &wws_nmod_210_v2,
    &wws_nmod_208_v2,
    &wws_nmod_209_v2,
    &wws_nmod_212,
    &wws_nmod_204_avx,
    &wws_nmod_220,
    &wws_nmod_213,
    &wws_nmod_218_avx,
    &wws_nmod_201,
    &wws_nmod_219,
    &wws_nmod_226,
    &wws_nmod_217,
    &wws_nmod_200,
    &wws_nmod_216,
    &wws_nmod_225,
    &wws_nmod_203,
    &wws_nmod_205,
    &wws_nmod_221,
    &wws_nmod_207,
    &wws_nmod_224,
    &wws_nmod_223,
    &wws_nmod_206,
};
static int j218_avx(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_NATIVE_J218_AVX"); v = ps3_cpu_get()->avx && !(e && e[0] == '0' && !e[1]); }
    return v;
}
/* (cpu-compat, 2026-11-30) the AVX2 + FMA3 builds of the jobs, or their SSE4.1 builds (same results); (native/spu3)
 * with AVX but no AVX2, 218's AVX build */
#define s_mods (ps3_cpu_has_v3() ? s_mods_v3 : j218_avx() ? s_mods_v2avx : s_mods_v2)
#define S_MODS_N (sizeof s_mods_v3 / sizeof s_mods_v3[0])
_Static_assert(sizeof s_mods_v3 == sizeof s_mods_v2 && sizeof s_mods_v3 == sizeof s_mods_v2avx, "the job tables differ");

const wws_nmod* wws_nmod_find(int module)
{
    for (size_t i = 0; i < S_MODS_N; i++)
        if (s_mods[i]->module == module && s_mods[i]->run) return s_mods[i];
    return NULL;
}

volatile uint32_t g_wws_cull_room[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
volatile uint32_t g_caps_cull_room[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu }, g_caps_cull_drop[2], g_caps_q210[2];   /* (native/caps) wws_njob.h */
volatile uint32_t g_wws_lod_shadow_div = 0;

static int s_mode = -1, s_stats = 1;
static unsigned char s_on[256];
/* PS3_NATIVE_CULL=0|1|2 while the game runs (ps3_settings.h; tests: verify mode for a part of a run). The module
 * list stays the start's. */
static int mode_apply(const char* v)
{
    if (!v || (v[0] != '0' && v[0] != '1' && v[0] != '2') || v[1]) return 0;
    if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) < 0) return 0;   /* not started: cfg reads the variable */
    __atomic_store_n(&s_mode, v[0] - '0', __ATOMIC_RELEASE);
    fprintf(stderr, "[ncull] PS3_NATIVE_CULL=%s from now on\n", v);
    return 1;
}
static void cfg(void)
{
    const char* e = getenv("PS3_NATIVE_CULL");
    int mode = 1;
    memset(s_on, 1, sizeof s_on);
    if (e && *e) {
        if (!strcmp(e, "0")) mode = 0;
        else if (!strcmp(e, "1")) mode = 1;
        else if (!strcmp(e, "2")) mode = 2;
        else {                                         /* a list of modules; "2:" in front = verify them */
            const char* p = e;
            if (!strncmp(p, "2:", 2)) { mode = 2; p += 2; }
            memset(s_on, 0, sizeof s_on);
            while (*p) {
                char* q; const long m = strtol(p, &q, 10);
                if (q == p) { p++; continue; }
                if (m >= 200 && m < 256) s_on[m] = 1;
                p = q;
            }
        }
    }
    /* (native/spu) PS3_NATIVE_J<module>=0: that module's native off (the lifted job runs), whatever the list above */
    for (size_t i = 0; i < S_MODS_N; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "PS3_NATIVE_J%d", s_mods[i]->module);
        const char* v = getenv(nm);
        if (v && v[0] == '0' && !v[1]) s_on[s_mods[i]->module] = 0;
        snprintf(nm, sizeof nm, "PS3_PC_J%d", s_mods[i]->module);   /* the same; 204 and 210 read theirs as bits themselves */
        v = getenv(nm);
        if (v && v[0] == '0' && !v[1] && s_mods[i]->module != 204 && s_mods[i]->module != 210) s_on[s_mods[i]->module] = 0;
    }
    const char* st = getenv("PS3_NATIVE_CULL_STATS");
    s_stats = !(st && *st == '0');
    if (!ps3_cpu_has_v3())
        fprintf(stderr, "[ncull] this processor has no %s: the SSE4.1 builds of the native job modules%s\n",
                ps3_cpu_get()->missing_v3[0] ? ps3_cpu_get()->missing_v3 : "AVX2 (PS3_CPU_LEVEL)",
                j218_avx() ? " (218: its AVX build; PS3_NATIVE_J218_AVX=0 = SSE4.1)" : "");
    __atomic_store_n(&s_mode, mode, __ATOMIC_RELEASE);
    ps3_setting_register("PS3_NATIVE_CULL", mode_apply);
    char list[200] = ""; int n = 0;
    for (size_t i = 0; i < S_MODS_N; i++)
        if (s_mods[i]->run && s_on[s_mods[i]->module])
            n += snprintf(list + n, sizeof list - (size_t)n, " %d", s_mods[i]->module);
    fprintf(stderr, "[ncull] native job modules (PS3_NATIVE_CULL=%s): %s%s\n", e && *e ? e : "1 (default)",
            mode == 0 ? "off" : mode == 2 ? "VERIFY against the lifted jobs:" : "on:", mode ? list : "");
}
int wws_nmod_mode(void)
{
    int m = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);
    if (m < 0) { cfg(); m = s_mode; }
    return m;
}
int wws_nmod_enabled(int module) { return wws_nmod_mode() && module >= 0 && module < 256 && s_on[module]; }

/* ---- the descriptor ---------------------------------------------------------------------------- */
static inline uint32_t G32(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }

int wws_njob_decode(wws_njob* nj, const wws_job* j)
{
    const uint32_t len = (j->entry_hi >> 16) & 511;
    if (!len || len > 0x400 || (j->desc_ea & 15) || !mfc_ea_range_committed(j->desc_ea, len)) return 0;
    memset(nj->buf, 0, sizeof nj->buf);
    nj->params = NULL; nj->params_len = 0; nj->n_deps = 0;
    for (uint32_t o = 0; o + 8 <= len; o += 8) {
        const uint32_t F = G32(j->desc_ea + o), D = G32(j->desc_ea + o + 4);
        if (!F) continue;
        switch ((F >> 9) & 7) {
        case 1: {                                      /* ReserveBufSet: the layout the job assumes */
            const uint32_t set = (F >> 5) & 15;
            nj->buf[set].pages = (uint8_t)(D >> 16); nj->buf[set].nbufs = (uint8_t)(D >> 8);
            break;
        }
        case 3: break;                                 /* UnreserveBufSets: local store only */
        case 2: {                                      /* UseBuffer */
            const uint32_t set = (F >> 5) & 15, lb = F & 31;
            if (lb || (F & 0x10000u) || nj->buf[set].used || !nj->buf[set].pages) return 0;   /* a second buffer of a set: not taken */
            wws_nbuf* b = &nj->buf[set];
            b->used = 1; b->load = (F & 0x8000u) != 0; b->list = (F & 0x4000u) != 0; b->share = (F & 0x2000u) != 0;
            b->ea = b->load ? D & ~15u : 0; b->size = b->load ? ((F >> 18) & 0x3FFF) << 4 : 0;
            break;
        }
        case 4:                                        /* ReqDepDec */
            if (nj->n_deps >= 4) return 0;
            nj->dep_ea[nj->n_deps++] = D;
            break;
        case 5: {                                      /* RunJob: the parameters follow, 16-aligned */
            const uint32_t p = o + 8 + ((o + 8) & 8);
            if (p < len) { nj->params = vm_base + j->desc_ea + p; nj->params_len = len - p; }
            return 1;
        }
        default: return 0;
        }
    }
    return 0;
}

/* ---- the game's services ----------------------------------------------------------------------- */
static const uint8_t* g_read(wws_njob* nj, uint32_t ea, uint32_t size)
{
    (void)nj;
    if (!size || ea < 0x10000u || (uint64_t)ea + size > 0x100000000ull) return NULL;
    if (!mfc_ea_range_committed(ea, size)) return NULL;
    return vm_base + ea;
}
/* mfc_do_transfer_lean's PUT: its rules (a malformed transfer is not performed), the coherence protocol
 * (lines an SPU holds a reservation on are written under the line lock and their reservations broken),
 * the PUT hook (the RSX side's watch) */
static void g_put(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t size, const uint8_t* dc)
{
#ifdef CP1_DIAG   /* (cp1) runtime/diag/cp1_census.c: a native job's PUT counts as its module's output */
    { extern volatile int g_cp1_dma; extern void cp1_dma(spu_context*, uint32_t, uint64_t, uint32_t, uint32_t);
      if (__builtin_expect(g_cp1_dma, 0)) cp1_dma(NULL, 0, ea, size, 0x20); }
#endif
    (void)nj; (void)dc;
    if (!size || size > 0x4000 || (size >= 16 && (size & 15)) || (ea & 15) || ea < 0x10000u) return;   /* the jobs PUT from 16-aligned LS */
    if (!mfc_ea_range_committed(ea, size)) return;
    uint8_t* g = vm_base + ea;
    const uint32_t a0 = ea & ~127u, a1 = (ea + size - 1u) & ~127u;
    int span_reserved = 0;
    for (uint32_t a = a0; ; a += 128u) { if (spu_coh_is_reserved(a)) { span_reserved = 1; break; } if (a == a1) break; }
    if (span_reserved) {
        const uint64_t llm = spu_lockline_mask_range(ea, size);
        spu_lockline_lock_mask(llm);
        spu_put_copy(ea, g, src, size);
        for (uint32_t a = a0; ; a += 128u) { if (spu_coh_is_reserved(a)) spu_coh_notify_write_except(a, NULL); if (a == a1) break; }
        spu_lockline_unlock_mask(llm);
    } else {
        spu_put_copy(ea, g, src, size);
        for (uint32_t a = a0; ; a += 128u) {
            if (spu_coh_is_reserved(a)) {
                const uint64_t llm = spu_lockline_mask_ea(a);
                spu_lockline_lock_mask(llm);
                spu_coh_notify_write_except(a, NULL);
                spu_lockline_unlock_mask(llm);
            }
            if (a == a1) break;
        }
    }
    if (g_spu_put_hook) g_spu_put_hook(ea, size);
}
typedef struct { uint32_t off, v, old; } add_arg;
static void add_fn(uint8_t* line, void* a)
{
    add_arg* x = (add_arg*)a;
    uint32_t be; memcpy(&be, line + x->off, 4);
    x->old = __builtin_bswap32(be);
    be = __builtin_bswap32(x->old + x->v); memcpy(line + x->off, &be, 4);
}
/* the jobs' GETLLAR / add / PUTLLC loop as one lock-line update */
static uint32_t g_atomic_add(wws_njob* nj, uint32_t ea, uint32_t v)
{
    (void)nj;
    add_arg a = { ea & 127u & ~3u, v, 0 };
    wws_line_update(ea, add_fn, &a);
    return a.old;
}

/* (the PC scene walk, libs/game/pc_walk.c) */
const uint8_t* wws_pc_read(uint32_t ea, uint32_t size) { return g_read(NULL, ea, size); }
void wws_pc_put(uint32_t ea, const uint8_t* src, uint32_t size) { g_put(NULL, ea, src, size, NULL); }
uint32_t wws_pc_add(uint32_t ea, uint32_t v) { return g_atomic_add(NULL, ea, v); }
wws_owned_view_fn volatile g_wws_cull_owned_view;
wws_owned_fn volatile g_wws_cull_owned;
wws_learn_fn volatile g_wws_draw_learn;
volatile uint32_t g_wws_draw_learn_scale = 0x3F800000u;

static void g_fit_view(uint8_t view[0x80]) { SPU_EDGE_VP_AFTER_GET(view, 128u); }
static void g_line_update(wws_njob* nj, uint32_t ea, void (*fn)(uint8_t*, void*), void* arg) { (void)nj; wws_line_update(ea, fn, arg); }

void wws_njob_services(wws_njob* nj)
{
    nj->read = g_read; nj->put = g_put; nj->atomic_add = g_atomic_add; nj->line_update = g_line_update; nj->fit_view = g_fit_view;
}

/* verify mode: nothing is written; atomic adds see the current word plus what this job added before */
typedef struct cap_svc { uint32_t line[4], add[4]; int n; uint32_t nput; } cap_svc;
/* (2026-12-18) verify mode without a module verify(): the puts are kept and compared with what the lifted job left in memory */
#define CMP_BYTES (1u << 20)
#define CMP_PUTS 512
static SPU_THREAD_LOCAL uint8_t* t_cmp; static SPU_THREAD_LOCAL uint32_t t_cmp_used, t_cmp_n;
static SPU_THREAD_LOCAL struct { uint32_t ea, size, at; } t_cmp_put[CMP_PUTS];
static void c_put(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t size, const uint8_t* dc)
{
    (void)dc;
    ((cap_svc*)nj->svc)->nput++;
    if (!t_cmp) t_cmp = (uint8_t*)malloc(CMP_BYTES);
    if (t_cmp && t_cmp_n < CMP_PUTS && t_cmp_used + size <= CMP_BYTES) {
        memcpy(t_cmp + t_cmp_used, src, size);
        t_cmp_put[t_cmp_n].ea = ea; t_cmp_put[t_cmp_n].size = size; t_cmp_put[t_cmp_n].at = t_cmp_used; t_cmp_n++; t_cmp_used += size;
    }
}
/* the lifted job's own puts, copied as they land (g_spu_put_hook, this thread only): a compare per job, not with memory other
 * jobs may write meanwhile */
static SPU_THREAD_LOCAL int t_capl; static SPU_THREAD_LOCAL uint8_t* t_lb; static SPU_THREAD_LOCAL uint32_t t_lb_used, t_lb_n;
static SPU_THREAD_LOCAL struct { uint32_t ea, size, at; } t_lput[CMP_PUTS];
static void (*s_prev_hook)(uint32_t, uint32_t); static int s_hook_on;
static void capl_hook(uint32_t ea, uint32_t size)
{
    if (t_capl) {
        if (!t_lb) t_lb = (uint8_t*)malloc(CMP_BYTES);
        if (t_lb && t_lb_n < CMP_PUTS && t_lb_used + size <= CMP_BYTES && mfc_ea_range_committed(ea, size)) {
            memcpy(t_lb + t_lb_used, vm_base + ea, size);
            t_lput[t_lb_n].ea = ea; t_lput[t_lb_n].size = size; t_lput[t_lb_n].at = t_lb_used; t_lb_n++; t_lb_used += size;
        }
    }
    if (s_prev_hook) s_prev_hook(ea, size);
}
static uint64_t qpc_ns(void);
static int cmp_puts(const wws_njob* nj)
{
    static int s_logged, s_set, s_one, s_cap; static uint32_t s_min; int bad = 0;
    if (!s_set) { const char* e = getenv("PS3_CMP_MIN"); s_min = e ? (uint32_t)strtoul(e, NULL, 0) : 0; s_one = e != NULL; s_cap = s_one ? 200000 : 400; s_set = 1; }
    for (uint32_t k = 0; k < t_cmp_n; k++) {
        const uint32_t e0 = t_cmp_put[k].ea, e1 = e0 + t_cmp_put[k].size; uint32_t covered = 0;
        /* PS3_CMP_MIN=<size>: one line per put of at least that size, its count of differing words and the largest */
        uint32_t nb = 0, mo = 0, mu = 0, mv = 0; float md = -1, mfu = 0, mfv = 0;
        for (uint32_t l = 0; l < t_lb_n; l++) {
            const uint32_t f0 = t_lput[l].ea, f1 = f0 + t_lput[l].size, o0 = e0 > f0 ? e0 : f0, o1 = e1 < f1 ? e1 : f1;
            if (o0 >= o1) continue;
            covered += o1 - o0;
            for (uint32_t x = o0 & ~3u; x + 4 <= o1; x += 4) {
                if (x < o0) continue;
                uint32_t u, v; memcpy(&u, t_cmp + t_cmp_put[k].at + (x - e0), 4); memcpy(&v, t_lb + t_lput[l].at + (x - f0), 4);
                if (u == v) continue;
                u = __builtin_bswap32(u); v = __builtin_bswap32(v); float fu, fv; memcpy(&fu, &u, 4); memcpy(&fv, &v, 4);
                if ((u >> 23 & 255) == 255 && (v >> 23 & 255) != 255) {   /* NaN/infinity here, a number on the SPU (whose floats have neither) */
                    static int s_nan; bad = 1;
                    if (s_nan < 300) { s_nan++;
                        fprintf(stderr, "[cmpnan] %d: put %u/%u ea %08X size 0x%X +0x%X: native %08X lifted %08X (%g) | buf1 %08X buf2 %08X\n",
                                nj->module, k, t_cmp_n, e0, t_cmp_put[k].size, x - e0, u, v, fv, nj->buf[1].ea, nj->buf[2].ea); }
                    continue;
                }
                if (!((u | v) & 0x7F800000u) && ((u & 0x7FFFFFFFu) < 0x100u) && ((v & 0x7FFFFFFFu) < 0x100u)) continue;   /* -0 / 0 */
                if ((!(u & 0x7FFFFFFFu) && (v & 0x7F800000u) < 0x38D10000u) || (!(v & 0x7FFFFFFFu) && (u & 0x7F800000u) < 0x38D10000u)) continue;   /* 0 / under 1e-4 */
                const int intlike = (u >> 23 & 255) == 0 || (v >> 23 & 255) == 0 || (u >> 23 & 255) == 255 || (v >> 23 & 255) == 255;
                float d = fu - fv; if (d < 0) d = -d; const float m = (fv < 0 ? -fv : fv) > 1 ? (fv < 0 ? -fv : fv) : 1;
                if (!intlike && (t_cmp_put[k].size >= 0x100 ? d < 0.02f || d / m < 1e-4f : d / m < 0.01f)) continue;
                bad = 1;
                if (t_cmp_put[k].size < s_min) continue;
                if (s_one) { nb++; const float dd = intlike ? 1e30f : d; if (dd >= md) { md = dd; mo = x - e0; mu = u; mv = v; mfu = fu; mfv = fv; } continue; }
                if (s_logged < 400) { s_logged++;
                    fprintf(stderr, "[cmp] %d: put %u/%u ea %08X size 0x%X +0x%X: native %08X (%g) lifted %08X (%g) | rig %08X list %08X\n",
                            nj->module, k, t_cmp_n, e0, t_cmp_put[k].size, x - e0, u, fu, v, fv, nj->buf[1].ea, nj->buf[2].ea); }
            }
        }
        if (nb && s_logged < s_cap) { s_logged++;
            fprintf(stderr, "[cmpx] %.2f %d: put %u/%u size 0x%X: %u words differ, most at +0x%X (joint %u) native %08X (%g) lifted %08X (%g) | rig %08X list %08X\n",
                    (double)qpc_ns() / 1e9, nj->module, k, t_cmp_n, t_cmp_put[k].size, nb, mo, mo / (t_cmp_put[k].size % 64 ? 48 : 64), mu, mfu, mv, mfv, nj->buf[1].ea, nj->buf[2].ea); }
        if (covered < t_cmp_put[k].size && s_logged < 400) { s_logged++; bad = 1;
            fprintf(stderr, "[cmp] %d: native put %u ea %08X size 0x%X: only 0x%X of it written by the lifted job | rig %08X\n", nj->module, k, e0, t_cmp_put[k].size, covered, nj->buf[1].ea); }
    }
    for (uint32_t l = 0; l < t_lb_n; l++) {
        int hit = 0;
        for (uint32_t k = 0; k < t_cmp_n && !hit; k++) hit = t_lput[l].ea < t_cmp_put[k].ea + t_cmp_put[k].size && t_cmp_put[k].ea < t_lput[l].ea + t_lput[l].size;
        if (!hit && s_logged < 400) { s_logged++; bad = 1;
            fprintf(stderr, "[cmp] %d: lifted put ea %08X size 0x%X the native job does not write | rig %08X list %08X\n", nj->module, t_lput[l].ea, t_lput[l].size, nj->buf[1].ea, nj->buf[2].ea); }
    }
    return bad;
}
static uint32_t c_atomic_add(wws_njob* nj, uint32_t ea, uint32_t v)
{
    cap_svc* c = (cap_svc*)nj->svc;
    const uint32_t w = ea & ~3u;
    int k = 0;
    while (k < c->n && c->line[k] != w) k++;
    if (k == c->n && c->n < 4) { c->line[k] = w; c->add[k] = 0; c->n++; }
    const uint32_t cur = mfc_ea_range_committed(w, 4) ? G32(w) : 0;
    const uint32_t old = cur + (k < 4 ? c->add[k] : 0);
    if (k < 4) c->add[k] += v;
    return old;
}

static void c_line(wws_njob* nj, uint32_t ea, void (*fn)(uint8_t*, void*), void* arg)
{
    uint8_t l[128] = { 0 };
    const uint8_t* p = nj->read(nj, ea & ~127u, 128);
    if (p) memcpy(l, p, 128);
    fn(l, arg);
}

/* ---- stats ------------------------------------------------------------------------------------- */
typedef struct mstat {
    volatile uint64_t jobs, ns, fb, why[32], cmp, bad, nat_ns, lift_ns, bad_code[8];
    volatile unsigned warned; /* first occurrence of each reason (bits; unsigned: 1 << 31 in a 32-bit Windows long overflowed) */
} mstat;
static mstat s_ms[256];
uint64_t wws_njob_pc_count(int module) { return __atomic_load_n(&s_ms[module & 255].jobs, __ATOMIC_RELAXED); }
static volatile uint64_t s_next_print;
static uint64_t qpc_ns(void)
{
    static double s_scale;
    LARGE_INTEGER c;
    if (!s_scale) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_scale = 1e9 / (double)f.QuadPart; }
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * s_scale);
}
static const char* reason_name(const wws_nmod* m, int b)
{
    if (m && m->reasons) for (int q = 0; m->reasons[q]; q++) if (q == b) return m->reasons[q];
    return "?";
}
void wws_njob_stats_tick(void)
{
    if (!s_stats) return;
    const uint64_t now = qpc_ns();
    uint64_t nx = __atomic_load_n(&s_next_print, __ATOMIC_RELAXED);
    if (now < nx) return;
    if (!__atomic_compare_exchange_n(&s_next_print, &nx, now + 10000000000ull, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    if (!nx) return;                                   /* the first call only starts the clock */
    static uint64_t lj[256], lns[256], lfb[256], lcmp[256], lbad[256], lnat[256], llift[256];
    for (size_t i = 0; i < S_MODS_N; i++) {
        const wws_nmod* m = s_mods[i];
        mstat* s = &s_ms[m->module];
        const uint64_t j = s->jobs, ns = s->ns, fb = s->fb, cmp = s->cmp, bad = s->bad, nat = s->nat_ns, lift = s->lift_ns;
        const int o = m->module;
        if (j == lj[o] && fb == lfb[o] && cmp == lcmp[o]) continue;
        char why[300] = ""; int w = 0;
        for (int b = 0; b < 32 && w < (int)sizeof why - 30; b++)
            if (s->why[b]) w += snprintf(why + w, sizeof why - (size_t)w, " %s:%llu", reason_name(m, b), (unsigned long long)s->why[b]);
        fprintf(stderr, "[ncull] %d %s: %llu jobs/s native, %.2f us/job; %llu/s declined (total by reason:%s)",
                o, m->name, (unsigned long long)((j - lj[o]) / 10), j > lj[o] ? (double)(ns - lns[o]) / 1e3 / (double)(j - lj[o]) : 0.0,
                (unsigned long long)((fb - lfb[o]) / 10), w ? why : " none");
        if (cmp != lcmp[o])
            fprintf(stderr, "; VERIFY %llu/s compared, %llu differ (total %llu of %llu), native %.2f us vs lifted %.2f us",
                    (unsigned long long)((cmp - lcmp[o]) / 10), (unsigned long long)(bad - lbad[o]),
                    (unsigned long long)bad, (unsigned long long)cmp,
                    (double)(nat - lnat[o]) / 1e3 / (double)(cmp - lcmp[o]), (double)(lift - llift[o]) / 1e3 / (double)(cmp - lcmp[o]));
        fprintf(stderr, "\n");
        lj[o] = j; lns[o] = ns; lfb[o] = fb; lcmp[o] = cmp; lbad[o] = bad; lnat[o] = nat; llift[o] = lift;
    }
}

/* ---- (critcuts) PS3_CRIT_E204: render-list builders with nothing to draw -------------------------------------
 * Job 204 (natives/spu/job204_native.c, the spec: Thiago's rpi/ec5f-native/RESEARCH.md) builds one material's draws
 * of one render pass. ~61% of the ~515 a frame find nothing for their material (critical-jobs RESULTS.md, H3).
 * Why finishing such a job here is exact -- what the job does, start to end, when it has nothing:
 *  1. The job's wrapper (0x13E48..0x140C8 in our module) asks the job manager for its three buffers and two tags,
 *     calls 0x18EC0 / API+0x44 (local store only), then main 0x12C60.
 *  2. main's first step, before anything is written (0x4328 range selection; job204_native.c run() lines "range
 *     selection"): count = min((u32[IN+4] cursor - IN+0) >> 9, 100) queue records of 512 bytes at IN+0; a record
 *     counts when its two key words equal IN+0x2C / IN+0x30; its range for bucket b = IN1+0 is the u16 pair at
 *     +0x0E+2b / +0x10+2b, split among N = IN2+0 jobs (part IN2+4) when IN1+0x0A is 0. No record with a non-empty
 *     range: main returns at once. Nothing else has run yet: no ring block taken (the ring atomic is in the block
 *     allocator, reached only from an object), no PUT, no sub-draw slot; the 32-byte record at `out` is all zero.
 *     (The native returns there too, `if (!nr) return;`, and the job replay checks it against the lifted job.)
 *  3. The wrapper PUTs the 32 bytes at `out` to the EA in the first word of the job's parameters (0x14058,
 *     cmd 0x20), frees its tags and returns. In this game that EA is IN2's own EA + 0x10 (the render pass's 64-byte
 *     entry: 0xCD6BC zeroed that record when it kicked the job).
 * So the job's whole effect on guest memory is that 32-byte zero PUT; 0xCDE2C then finds no first block and
 * leaves the CALL placeholder at 0 (a NOP), and the next frame's weights read 0 draws: as before.
 * Here: the same inputs read at the same point in the job's life (when a pool thread or a waiter would start it),
 * the same decision, the same PUT (g_put: the MFC's rules, coherence and PUT hook). Anything not exactly as above
 * (another descriptor shape, an input list that is not IN / IN1 / IN2 of 0x380 / 0x180 / 0x10 bytes, the record EA
 * not IN2 + 0x10, a pass type above 3, IN2+0xC's random drop on, N <= 0, a range not readable, any non-empty
 * range) = 0: the job runs as always.
 * What is not the same: the worker's local store is not touched (a later job on that worker finds the leftovers
 * of an earlier one, as it does whenever the pool hands jobs to other workers), and the job recorder sees no job
 * (off while it records). */
extern volatile int g_spu_jobrec_mode;
static inline uint32_t NB32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint32_t NB16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
int wws_njob_204_empty(const wws_job* j, wws_result* out)
{
    if (g_spu_jobrec_mode & 1 /* SPU_JOBREC_RECORD */) return 0;
    wws_njob nj;
    memset(&nj, 0, sizeof nj);
    if (!wws_njob_decode(&nj, j) || !nj.params || nj.params_len < 4) return 0;
    /* the input list: the one list load whose first three elements are IN, IN1, IN2 (P0, P1, P2 here) */
    uint32_t in = 0, in1 = 0, in2 = 0;
    int found = 0;
    for (int s = 0; s < WWS_NJOB_SETS; s++) {
        const wws_nbuf* b = &nj.buf[s];
        if (!b->used || !b->load || !b->list || b->size < 24) continue;
        const uint8_t* l = g_read(&nj, b->ea, 24);
        if (!l) return 0;
        if ((NB32(l) & 0x7FFFu) != 0x380u || (NB32(l + 8) & 0x7FFFu) != 0x180u || (NB32(l + 16) & 0x7FFFu) != 0x10u) continue;
        if (found++) return 0;
        in = NB32(l + 4); in1 = NB32(l + 12); in2 = NB32(l + 20);
    }
    if (found != 1) return 0;
    const uint32_t rec = NB32(nj.params);
    if (rec != in2 + 0x10u || (rec & 15u)) return 0;
    const uint8_t* P0 = g_read(&nj, in, 0x380);
    const uint8_t* P1 = g_read(&nj, in1, 0x180);
    const uint8_t* P2 = g_read(&nj, in2, 0x10);
    if (!P0 || !P1 || !P2) return 0;
    if (NB32(P1 + 4) > 3u || (NB32(P1) & 0xFFu) > 247u || NB32(P2 + 0xC)) return 0;
    const uint8_t* cp = g_read(&nj, NB32(P0 + 4), 4);
    if (!cp) return 0;
    uint32_t n = (uint32_t)((int32_t)(NB32(cp) - NB32(P0)) >> 9);
    if (n > 100) return 0;   /* not looked at whole: the job decides */
    const uint8_t* Q = n ? g_read(&nj, NB32(P0), n * 512u) : NULL;
    if (n && !Q) return 0;
    const uint32_t bk = NB32(P1) & 0xFF, k0 = NB32(P0 + 0x2C), k1 = NB32(P0 + 0x30);
    const int split = P1[0x0A] == 0;
    const int32_t N = (int32_t)NB32(P2), part = (int32_t)NB32(P2 + 4);
    if (split && N <= 0) return 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t* r = Q + 512u * k;
        if (NB32(r) != k0 || NB32(r + 4) != k1) continue;
        int32_t s = (int32_t)NB16(r + 0x0E + 2 * bk), e = (int32_t)NB16(r + 0x10 + 2 * bk);
        if (split) {
            const int32_t c = (int32_t)(((int64_t)e - s + N - 1) / N);
            int32_t s2 = (int32_t)((uint32_t)s + (uint32_t)c * (uint32_t)part); if (!(e > s2)) s2 = e;
            int32_t e2 = (int32_t)((uint32_t)s2 + (uint32_t)c); if (!(e > e2)) e2 = e;
            s = s2; e = e2;
        }
        if (s != e) return 0;                          /* something to draw: the job runs */
    }
    static const uint8_t zero[32] __attribute__((aligned(16))) = { 0 };
    nj.svc = NULL;
    g_put(&nj, rec, zero, 32, NULL);
    memset(out, 0, sizeof *out);
    out->ok = 1; out->module = 204;
    out->n_deps = nj.n_deps;
    for (uint32_t d = 0; d < nj.n_deps; d++) out->dep_ea[d] = nj.dep_ea[d];
    return 1;
}

/* ---- (native/lists) PS3_J204_PROF ---------------------------------------------------------------- */
j4p_t g_j4p;
int g_j4p_on = -1;
static int j204_inputs(wws_njob* nj, const wws_job* j, uint32_t* in, uint32_t* in1, uint32_t* in2, uint32_t* rec)
{
    memset(nj, 0, sizeof *nj);
    if (!wws_njob_decode(nj, j) || !nj->params || nj->params_len < 4) return 0;
    int found = 0;
    for (int s = 0; s < WWS_NJOB_SETS; s++) {
        const wws_nbuf* b = &nj->buf[s];
        if (!b->used || !b->load || !b->list || b->size < 24) continue;
        const uint8_t* l = g_read(nj, b->ea, 24);
        if (!l) return 0;
        if ((NB32(l) & 0x7FFFu) != 0x380u || (NB32(l + 8) & 0x7FFFu) != 0x180u || (NB32(l + 16) & 0x7FFFu) != 0x10u) continue;
        if (found++) return 0;
        *in = NB32(l + 4); *in1 = NB32(l + 12); *in2 = NB32(l + 20);
    }
    *rec = NB32(nj->params);
    return found == 1;
}
void wws_j4p_lifted(const wws_job* j, uint64_t cyc)
{
    wws_njob nj; uint32_t in, in1, in2, rec;
    if (!j204_inputs(&nj, j, &in, &in1, &in2, &rec)) return;
    const uint8_t* P1 = g_read(&nj, in1, 0x180); const uint8_t* R = g_read(&nj, rec, 32);
    if (!P1 || !R) return;
    const uint32_t t = NB32(P1 + 4) & 7u;
    J4P_ADD(sp_n[t], 1); J4P_ADD(sp_cyc[t], cyc); J4P_ADD(sp_draws[t], NB32(R + 8));
    if (!NB32(R)) J4P_ADD(sp_none[t], 1);
}
void wws_j4p_report(void)
{
    static uint64_t next, t0, c0; static j4p_t l;
    if (g_j4p_on < 0) { const char* e = getenv("PS3_J204_PROF"); g_j4p_on = e && *e == '1'; }
    if (!g_j4p_on) return;
    const uint64_t now = qpc_ns();
    uint64_t nx = __atomic_load_n(&next, __ATOMIC_RELAXED);
    if (now < nx || !__atomic_compare_exchange_n(&next, &nx, now + 5000000000ull, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    const uint64_t c = __builtin_ia32_rdtsc();
    j4p_t g; memcpy(&g, &g_j4p, sizeof g);
    if (nx) {
        const double sec = (double)(now - t0) / 1e9, ms = 1e3 * sec / (double)(c - c0);   /* cycles -> ms */
#define D(f) ((double)(g.f - l.f) / sec)
#define M(f) (D(f) * ms)
        char b[2400]; int n = 0;
        n += snprintf(b + n, sizeof b - n, "[j4p] per s: 204 entries %.0f, %.1f ms | empty %.0f %.1f ms (not-empty tests %.1f ms) | native %.0f %.1f ms, draws %.0f, zero-draw %.0f, items %.0f, blocks %.0f, words %.0f | decode %.1f range %.1f loop %.1f convert %.1f submit %.1f publish %.1f | declined tries %.1f ms | SPU form:",
                D(all_n), M(all_cyc), D(empty_n), M(empty_cyc), M(miss_cyc), D(nat_n), M(nat_cyc), D(nat_draws), D(nat_zero), D(items), D(blocks), D(words),
                M(ph[0]), M(ph[1]), M(ph[2]), M(ph[3]), M(ph[4]), M(ph[5]), M(dec_cyc));
        for (int t = 0; t < 8; t++) if (g.sp_n[t] != l.sp_n[t]) n += snprintf(b + n, sizeof b - n, " type %d %.0f %.1f ms (no block %.0f, draws %.0f)", t, D(sp_n[t]), M(sp_cyc[t]), D(sp_none[t]), D(sp_draws[t]));
        n += snprintf(b + n, sizeof b - n, " | made twice %.0f | batches %.0f (%.0f entries, +%.0f helpers) %.1f ms, prepare %.1f ms", D(redo), D(bat_n), D(bat_ent), D(bat_help), M(bat_cyc), M(bat_prep));
        n += snprintf(b + n, sizeof b - n, " | native by type:");
        for (int t = 0; t < 8; t++) if (g.ty_n[t] != l.ty_n[t]) n += snprintf(b + n, sizeof b - n, " %d: %.0f %.1f ms draws %.0f", t, D(ty_n[t]), M(ty_cyc[t]), D(ty_draws[t]));
        fprintf(stderr, "%s\n", b);
#undef D
#undef M
    }
    memcpy(&l, &g, sizeof l); t0 = now; c0 = c;
}

/* ---- (native/lists) the batch's two steps ---------------------------------------------------------- */
int wws_204_batch_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("PS3_PC_J204");
        const int v = e && *e ? (int)strtol(e, NULL, 0) : W204_DEFAULT;
        fprintf(stderr, "[j204b] render lists (job 204) whole as PC code, every pass type; PS3_PC_J204=%d%s: a pass's entries as one batch %s, types 0 and 2 straight to native lists %s%s\n",
                v, e && *e ? "" : " (default)", v & 1 ? "on" : "off", v & 2 ? "on" : "off", v & 8 ? ", CHECK" : "");
        on = v & 1;
    }
    return on && wws_nmod_mode() == 1 && wws_nmod_enabled(204) && !(g_spu_jobrec_mode & 1);
}
uint32_t wws_204_scan(wws_204_ent* e, uint32_t n)
{
    wws_njob nj; memset(&nj, 0, sizeof nj);
    static const uint8_t zero[32] __attribute__((aligned(16))) = { 0 };
    uint32_t in_was = 0, live = 0, nh = 0;
    static SPU_THREAD_LOCAL const uint8_t* H[4096];    /* the pass's headers that carry its key */
    int ok = 0;
    for (uint32_t k = 0; k < n; k++) {
        wws_204_ent* x = &e[k];
        const uint32_t d = x->lo;
        x->st = W204_OTHER; x->weight = 0;
        /* the 208-byte block 0x34B948 writes: the list at +128 (IN, IN1, IN2 first), the record's EA at +0x50 */
        const uint8_t* D = (d & 15u) ? NULL : g_read(&nj, d, 208);
        if (!D) continue;
        const uint32_t f = NB32(D + 0x28);
        if ((f != 0x000CC420u && f != 0x0010C420u) || NB32(D + 0x2C) != d + 128u || NB32(D + 0x48) != 0x00000A00u ||
            NB32(D + 128) != 0x380u || NB32(D + 136) != 0x180u || NB32(D + 144) != 0x10u) continue;
        x->in = NB32(D + 132); x->in1 = NB32(D + 140); x->in2 = NB32(D + 148); x->rec = NB32(D + 0x50);
        if (((x->in | x->in1 | x->in2 | x->rec) & 15u)) continue;
        wws_204_tables(D + 128, f == 0x0010C420u ? 56u : 40u, x->ext);
        if (x->in != in_was || !ok) {
            in_was = x->in; ok = 0; nh = 0;
            const uint8_t* P0 = g_read(&nj, x->in, 0x380);
            const uint8_t* cp = P0 ? g_read(&nj, NB32(P0 + 4), 4) : NULL;
            if (cp) {
                const int32_t c = (int32_t)(NB32(cp) - NB32(P0)) >> 9;
                const uint8_t* Q = c > 0 && c <= 4096 ? g_read(&nj, NB32(P0), (uint32_t)c * 512u) : NULL;
                if (c == 0 || Q) {
                    const uint32_t k0 = NB32(P0 + 0x2C), k1 = NB32(P0 + 0x30);
                    for (int32_t h = 0; h < c; h++) if (NB32(Q + 512 * h) == k0 && NB32(Q + 512 * h + 4) == k1) H[nh++] = Q + 512 * h;
                    ok = 1;
                }
            }
        }
        const uint8_t* P1 = g_read(&nj, x->in1, 0x180);
        const uint8_t* P2 = g_read(&nj, x->in2, 0x10);
        x->st = W204_LIVE; x->weight = 64;
        if (!ok || !P1 || !P2 || NB32(P1 + 4) > 4u || (NB32(P1) & 0xFFu) > 247u || x->rec != x->in2 + 0x10u) { live++; continue; }
        const uint32_t bk = NB32(P1) & 0xFF;
        const int split = P1[0x0A] == 0;
        const int32_t N = (int32_t)NB32(P2), part = (int32_t)NB32(P2 + 4);
        if (split && N <= 0) { live++; continue; }
        uint32_t w = 0; int any = 0;
        for (uint32_t h = 0; h < nh; h++) {
            int32_t s = (int32_t)NB16(H[h] + 0x0E + 2 * bk), t = (int32_t)NB16(H[h] + 0x10 + 2 * bk);
            if (split) {
                const int32_t c = (int32_t)(((int64_t)t - s + N - 1) / N);
                int32_t s2 = (int32_t)((uint32_t)s + (uint32_t)c * (uint32_t)part); if (!(t > s2)) s2 = t;
                int32_t t2 = (int32_t)((uint32_t)s2 + (uint32_t)c); if (!(t > t2)) t2 = t;
                s = s2; t = t2;
            }
            if (s != t) { any = 1; if (t > s) w += (uint32_t)(t - s); }
        }
        if (any) { x->weight = w + ((NB32(P1 + 4) & 1u) ? 64u : 4u); live++; continue; }
        x->st = W204_EMPTY;
        /* its record: the zeros 0xCD6BC wrote when it kicked it; written only if something is there */
        const uint8_t* R = g_read(&nj, x->rec, 32);
        if (!R || memcmp(R, zero, 32)) g_put(&nj, x->rec, zero, 32, NULL);
    }
    return live;
}
void wws_204_scan_check(const wws_204_ent* e, uint32_t n, uint32_t mgr, uint32_t slot, uint32_t first)
{
    static volatile uint32_t empty, both, more, less, turn;
    for (uint32_t k = 0; k < n; k++) {
        wws_job j; memset(&j, 0, sizeof j);
        j.ctrl_ea = mgr; j.slot = slot; j.index = first + k; j.entry_hi = e[k].hi; j.desc_ea = e[k].lo;
        wws_result r;
        const int was = wws_njob_204_empty(&j, &r), now = e[k].st == W204_EMPTY;
        if (now) __atomic_add_fetch(&empty, 1, __ATOMIC_RELAXED);
        if (was && now) __atomic_add_fetch(&both, 1, __ATOMIC_RELAXED);
        else if (now) __atomic_add_fetch(&more, 1, __ATOMIC_RELAXED);        /* called empty here only: would lose draws */
        else if (was) __atomic_add_fetch(&less, 1, __ATOMIC_RELAXED);        /* run here though empty: only time */
    }
    const uint32_t t = __atomic_add_fetch(&turn, 1, __ATOMIC_RELAXED);
    if (!(t & (t - 1)) || !(t & 2047u))
        fprintf(stderr, "[j204b] empties check: %u batches, %u entries called empty, %u by both tests, %u only here (must be 0), %u only by the old test\n", t, empty, both, more, less);
}
int wws_204_exec(const wws_204_ent* x, const wws_job* j)
{
    static int (*run)(wws_njob*, uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*);
    if (!run) run = ps3_cpu_has_v3() ? wws_204_run_at_v3 : ps3_cpu_get()->avx ? wws_204_run_at_avx : wws_204_run_at;
    wws_njob nj; memset(&nj, 0, sizeof nj);
    nj.module = 204; nj.job = j; nj.read = g_read; nj.put = g_put; nj.atomic_add = g_atomic_add; nj.line_update = g_line_update;
    mstat* st = &s_ms[204];
    const uint64_t t0 = s_stats ? qpc_ns() : 0;
    const int ran = run(&nj, x->in, x->in1, x->in2, x->rec, x->ext);
    if (ran == 1) {
        __atomic_add_fetch(&st->jobs, 1, __ATOMIC_RELAXED);
        if (t0) __atomic_add_fetch(&st->ns, qpc_ns() - t0, __ATOMIC_RELAXED);
        return 1;
    }
    __atomic_add_fetch(&st->fb, 1, __ATOMIC_RELAXED);
    for (int b = 0; b < 32; b++) {
        if (!(nj.fallback >> b & 1)) continue;
        __atomic_add_fetch(&st->why[b], 1, __ATOMIC_RELAXED);
        if (!(__atomic_fetch_or(&st->warned, 1u << b, __ATOMIC_RELAXED) & (1u << b)))
            fprintf(stderr, "[ncull] WARNING 204 render lists: first decline for %s (ea 0x%08X size 0x%X, desc %08X): the lifted job runs\n",
                    reason_name(&wws_nmod_204, b), nj.bad_ea, nj.bad_size, j->desc_ea);
    }
    return 0;
}

/* ---- dispatch ---------------------------------------------------------------------------------- */
static SPU_THREAD_LOCAL wws_njob* t_nj;

int wws_njob_try(wws_worker* w, const wws_job* j, int module, wws_result* out)
{
    if (!wws_nmod_enabled(module)) return 0;
    const wws_nmod* m = wws_nmod_find(module);
    if (!m) return 0;
    mstat* st = &s_ms[module & 255];
    if (!t_nj) { t_nj = (wws_njob*)calloc(1, sizeof *t_nj); if (!t_nj) return 0; }
    wws_njob* nj = t_nj;
    memset(nj, 0, sizeof *nj);
    nj->module = module; nj->job = j;
    if (!wws_njob_decode(nj, j)) {
        __atomic_add_fetch(&st->fb, 1, __ATOMIC_RELAXED);
        if (!(__atomic_fetch_or(&st->warned, 1u << 31, __ATOMIC_RELAXED) & (1u << 31)))
            fprintf(stderr, "[ncull] WARNING %d %s: a descriptor the natives do not take (desc %08X, entry %08X): the lifted job runs\n",
                    module, m->name, j->desc_ea, j->entry_hi);
        return 0;
    }
    const uint32_t ndep = nj->n_deps; uint32_t dep[4]; memcpy(dep, nj->dep_ea, sizeof dep);
    const int verify = w && wws_nmod_mode() == 2;   /* (native/jobs) w = NULL: the runner picked no worker (not verifying) */
    cap_svc cap; memset(&cap, 0, sizeof cap);
    nj->spu = w ? wws_worker_spu_num(w) : ~0u;
    nj->fit_view = g_fit_view;
    nj->read = g_read; nj->line_update = g_line_update;   /* (verifying: the modules that use line_update decline) */
    if (verify) { t_cmp_n = 0; t_cmp_used = 0; nj->put = c_put; nj->atomic_add = c_atomic_add; nj->line = c_line; nj->svc = &cap; nj->capture = 1; }
    else { nj->put = g_put; nj->atomic_add = g_atomic_add; nj->svc = NULL; }
    const uint64_t t0 = qpc_ns();
    const int ran = m->run(nj);
    const uint64_t t1 = qpc_ns();
    if (ran != 1) {
        __atomic_add_fetch(&st->fb, 1, __ATOMIC_RELAXED);
        for (int b = 0; b < 32; b++) {
            if (!(nj->fallback >> b & 1)) continue;
            __atomic_add_fetch(&st->why[b], 1, __ATOMIC_RELAXED);
            if (!(__atomic_fetch_or(&st->warned, 1u << b, __ATOMIC_RELAXED) & (1u << b)))
                fprintf(stderr, "[ncull] WARNING %d %s: first decline for %s (ea 0x%08X size 0x%X op %u, desc %08X): the lifted job runs\n",
                        module, m->name, reason_name(m, b), nj->bad_ea, nj->bad_size, nj->bad_op, j->desc_ea);
        }
        wws_njob_stats_tick();
        if (!verify) return 0;
    }
    if (verify) {
        /* the lifted job now does the real work; the capture is compared with what it left */
        const uint64_t t2 = qpc_ns();
        if (!m->verify) {
            if (!__atomic_exchange_n(&s_hook_on, 1, __ATOMIC_ACQ_REL)) { s_prev_hook = g_spu_put_hook; g_spu_put_hook = capl_hook; }
            t_lb_n = 0; t_lb_used = 0; t_capl = 1;
        }
        wws_native_run(w, j, out);
        t_capl = 0;
        const uint64_t t3 = qpc_ns();
        if (ran == 1 && out->ok && !m->verify) {
            __atomic_add_fetch(&st->cmp, 1, __ATOMIC_RELAXED);
            if (cmp_puts(nj)) __atomic_add_fetch(&st->bad, 1, __ATOMIC_RELAXED);
            /* PS3_CMP_APPLY=<min>,<max>: then the native's puts of that size range overwrite the lifted job's (which part matters?) */
            static int s_ap = -1; static uint32_t s_lo, s_hi;
            if (s_ap < 0) { const char* e = getenv("PS3_CMP_APPLY"); s_ap = e != NULL; if (e) { s_lo = (uint32_t)strtoul(e, NULL, 0); const char* c = strchr(e, ','); s_hi = c ? (uint32_t)strtoul(c + 1, NULL, 0) : 0xFFFFFFFFu; } }
            if (s_ap) for (uint32_t k = 0; k < t_cmp_n; k++)
                if (t_cmp_put[k].size >= s_lo && t_cmp_put[k].size <= s_hi && mfc_ea_range_committed(t_cmp_put[k].ea, t_cmp_put[k].size))
                    memcpy(vm_base + t_cmp_put[k].ea, t_cmp + t_cmp_put[k].at, t_cmp_put[k].size);
        }
        if (ran == 1 && out->ok && m->verify) {
            uint32_t bl[WWS_NJOB_SETS];
            for (uint32_t s = 0; s < WWS_NJOB_SETS; s++) bl[s] = wws_worker_buffer_ls(w, s);
            const int code = m->verify(nj, wws_worker_ctx(w)->ls, bl);
            __atomic_add_fetch(&st->cmp, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&st->nat_ns, t1 - t0, __ATOMIC_RELAXED);
            __atomic_add_fetch(&st->lift_ns, t3 - t2, __ATOMIC_RELAXED);
            if (code) {
                const uint64_t nb = __atomic_add_fetch(&st->bad, 1, __ATOMIC_RELAXED);
                if (nb <= 10)
                    fprintf(stderr, "[ncull] VERIFY %d %s: job differs (code %d; desc %08X, %u puts captured)\n",
                            module, m->name, code, j->desc_ea, cap.nput);
            }
        }
        wws_njob_stats_tick();
        return 2;
    }
    __atomic_add_fetch(&st->jobs, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&st->ns, t1 - t0, __ATOMIC_RELAXED);
    memset(out, 0, sizeof *out);
    out->ok = 1; out->module = module;
    out->n_deps = ndep;
    for (uint32_t d = 0; d < ndep; d++) out->dep_ea[d] = dep[d];
    wws_njob_stats_tick();
    return 1;
}
