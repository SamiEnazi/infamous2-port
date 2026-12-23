/*
 * inf2_caps.c -- (native/caps, 2026-12-10) the game-side PS3-sized caps of the small-spoons census
 * (work/maps/small-spoons/CENSUS.md section A, game side): a hit counter for each, and the ones that are plain
 * pools sized from the PC's RAM. Title knowledge for the v1.04 EBOOT (PPU-41a7d047...), read in the code
 * (fn map + disassembly; the decompiler folds TOC offsets wrongly in places, so every address below is the
 * disassembly's).
 *
 * Counted (PS3_CAPS_STATS=1, default; 0 = no counter hooks). One stderr line every 30 s of play and one at exit:
 *   [caps] <30s|run> frames F | ring peak P KB of H KB, restarts R, governor frames G | walker lists peak L KB of
 *   M KB drop D, headers peak N of C drop E | q210 peak Q refused U | then for each small array below
 *   (ribbon, strip, inst, text, vis, lightids, quad, cmd16, cmd8, particles): "hits H peak P of CAP calls N"
 *   (hits = calls at or over the cap: something dropped or evicted; calls = how often the code ran at all)
 *  - RSX command ring (0x13BFA8 = the end-of-frame check, r3 = the render state R = 0x00A6E1F0): use this frame
 *    = [R+0x34] cursor - [R+0x634] this half's start; the half is 5 MB ([R+0x648] its end). The flush-and-restart
 *    branch (kick, begin_frame 0x13BD28 again) is seen as the cursor put back to a half's base ([R+0x20+4[R+0x30]]);
 *    the game's ring-pressure level is [R+0x6D0] (LOD rows pulled in while > 0).
 *  - Scene walker (jobs 210/208, engine native_jobs/cull_core.h): least room left behind a batch header / list,
 *    batches and lists refused (g_caps_cull_room / g_caps_cull_drop); job 210's queue depth and refusals
 *    (g_caps_q210, job210.c).
 *  - Ribbon points 0x2D4394: the frame's ribbon list, G = [0x009A9B0C], record G+0x10+528 [G] {ptr, count};
 *    128 entries. "full" = calls that left it at 128 (points past it are dropped).
 *  - Strip builder 0x28CC30: control points u16 [[r3+0x14]+0xB0+6] (and +0) over 256 = the strip is not built.
 *  - Geometry instance slots 0x11F4BC: [r3+0x34] of 16 (128-byte slots at [r3+0x30]); a call that finds 16 drops.
 *  - Text/glyph batch 0x11EBBC: [r3+0xB270] of 1024 (0x11EE68 cmpwi 0x3FF); a call that ends at 1024 = full.
 *  - Visibility candidates 0x293B8C: a stack array of 128; its sort (qsort 0x629138 called from inside it) with
 *    n = 128 = full.
 *  - Visible light ids 0x2F0C4 (the cover AI's light test): a stack array of 16; a return of 16 = full.
 *  - Quad slot pool 0x35F34: byte [r3] == 16 at entry = the oldest of 16 slots is evicted.
 *  - Per-frame command lists 0x42E028 / 0x42E094: A = [0x009AE428], n = [A+4], list = [A] + 0x340 n - 0x2B0
 *    (16 entries) / - 0x340 (8 entries), count at +4.
 *  - Particle spawn arena 0x2CCF2C: cursor [[0x009A9820]] (lwarx; +144 a record), end [[0x009A981C]+0x10];
 *    the failed add leaves the cursor past the end: "over" = calls that end with cursor > end.
 *
 * Grown (each with its switch; the start-up line says what is on):
 *  - PS3_CAPS_WALKER_LISTS=1 (default): the scene walker's item-list pool (0x2EC72C: 409,600 bytes from the
 *    game's heap; manager +0x180 cursor, +0x184 start, +0x188 end; the cursor is put back to the start every
 *    frame by 0x2EC008 / 0x2EC04C; the kicks 0x2ED354 / 0x2ECF74 hand +0x188 to the jobs as the limit) is a
 *    guest-heap block of RAM / 4096 (16 GB: 4 MB), 0.8..16 MB. Every reader takes the manager's fields, so
 *    nothing else changes. Freed by the manager's shutdown 0x2ECE54 (the game's block goes back to the game).
 *    The batch headers (100 x 512 B, +0x100..+0x108) stay: the SPU's job 204 reads at most 100 (its 0x4328). The
 *    native one (native_jobs/job204.c) takes 4096, so this limit is now the game's array only.
 *  - Job 210's walk queue: engine native_jobs/job210.c, PS3_J210_QGROW (default on).
 * Left as they are (see CENSUS.md): the RSX ring halves (allocated from the game's RSX-mapped heap 0x5460D8 with
 * the IO offset table; the begin_frame ends 0x25D000 / 0x500000 and the check's 0x500000 / 0x440000 are code
 * constants; peak use 1.7 of 5 MB at Ultra), so the governor is not pinned; the fixed in-struct arrays above
 * (counted only); the emitter batch ring (a history ring); the 350.0 at 0x009AA254 (a 3.5 m frustum margin in
 * the parked-car spawner 0x2E6484, not a draw distance).
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

extern uint8_t* vm_base;
extern volatile uint32_t g_caps_cull_room[2], g_caps_cull_drop[2], g_caps_q210[2];   /* libs/spurs/wws_njob.h */
extern void* _sys_malloc(uint32_t size);   /* libs/system/sysPrxForUser.c: the guest heap; returns a guest EA */
extern int32_t _sys_free(void* ptr);

typedef uint32_t __attribute__((aligned(1))) cp_u32u;
typedef uint16_t __attribute__((aligned(1))) cp_u16u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const cp_u32u*)(vm_base + ea)); }
static inline uint16_t R16(uint32_t ea) { return __builtin_bswap16(*(volatile const cp_u16u*)(vm_base + ea)); }
static inline uint8_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile cp_u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

enum {
    FN_RING = 0x0013BFA8u, FN_RIBBON = 0x002D4394u, FN_STRIP = 0x0028CC30u, FN_INST = 0x0011F4BCu,
    FN_TEXT = 0x0011EBBCu, FN_QSORT = 0x00629138u, FN_VIS = 0x00293B8Cu, FN_VIS_END = 0x0029424Cu,
    FN_LIGHTIDS = 0x0002F0C4u, FN_QUAD = 0x00035F34u, FN_CMD16 = 0x0042E028u, FN_CMD8 = 0x0042E094u,
    FN_PART = 0x002CCF2Cu, FN_WALK_INIT = 0x002EC72Cu, FN_WALK_FREE = 0x002ECE54u,
    G_RIBBON = 0x009A9B0Cu, G_CMDS = 0x009AE428u, G_PART_CUR = 0x009A9820u, G_PART_P = 0x009A981Cu,
    WALK_HDR_SIZE = 51200u, WALK_LIST_SIZE = 409600u,
};

/* ---- counters ------------------------------------------------------------------------------------------- */
enum { C_FRAMES, C_RING_PEAK, C_RING_HALF, C_RESTART, C_GOV, C_N };
static volatile uint64_t s_c[C_N], s_t[C_N];   /* this window, the whole run (peaks: max) */
static const int s_is_peak[C_N] = { [C_RING_PEAK] = 1, [C_RING_HALF] = 1 };
static uint32_t s_walk_peak[2], s_walk_tpeak[2], s_walk_drop_t[2], s_q_tpeak, s_q_tref;
static int s_stats, s_lists_on;
static uint32_t s_list_size;      /* the grown list pool, bytes (0 = the game's) */
static ppu_hook_fn s_prev[16];
enum { P_RING, P_RIBBON, P_STRIP, P_INST, P_TEXT, P_QSORT, P_LIGHTIDS, P_QUAD, P_CMD16, P_CMD8, P_PART, P_WINIT, P_WFREE };

static inline void add(int k) { __atomic_add_fetch(&s_c[k], 1u, __ATOMIC_RELAXED); }
static inline void call(int p, ppu_context* c, ppu_hook_body b) { if (s_prev[p]) s_prev[p](c, b); else ppu_hook_call(c, b); }

static uint64_t ms_now(void)
{
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}
static uint64_t phys_ram(void)
{
#ifdef _WIN32
    MEMORYSTATUSEX m; m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? (uint64_t)m.ullTotalPhys : 0;
#else
    const long p = sysconf(_SC_PHYS_PAGES), s = sysconf(_SC_PAGE_SIZE);
    return p > 0 && s > 0 ? (uint64_t)p * (uint64_t)s : 0;
#endif
}

/* the small fixed arrays: hits (at or over the cap), the peak count seen, calls -- per window and per run */
enum { K_RIBBON, K_STRIP, K_INST, K_TEXT, K_VIS, K_LIGHTIDS, K_QUAD, K_CMD16, K_CMD8, K_PART, K_N };
static const char* const s_kname[K_N] = { "ribbon", "strip", "inst", "text", "vis", "lightids", "quad", "cmd16", "cmd8", "particles" };
static const unsigned s_kcap[K_N] = { 128, 256, 16, 1024, 128, 16, 16, 16, 8, 0 };
static volatile uint64_t s_kh[K_N], s_kc[K_N], s_kth[K_N], s_ktc[K_N];
static volatile uint32_t s_kp[K_N], s_ktp[K_N];
static inline void kcount(int k, uint32_t used, int hit)
{
    __atomic_add_fetch(&s_kc[k], 1u, __ATOMIC_RELAXED);
    if (hit) __atomic_add_fetch(&s_kh[k], 1u, __ATOMIC_RELAXED);
    uint32_t cur = __atomic_load_n(&s_kp[k], __ATOMIC_RELAXED);
    while (used > cur && !__atomic_compare_exchange_n(&s_kp[k], &cur, used, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}

static void print_line(const char* what, const uint64_t* v, const uint32_t* wpeak, const uint32_t* wdrop,
                       uint32_t qpeak, uint32_t qref, const uint64_t* kh, const uint32_t* kp, const uint64_t* kc)
{
    const uint32_t lists = s_list_size ? s_list_size : WALK_LIST_SIZE;
    char tail[1024]; int n = 0;
    for (int k = 0; k < K_N; k++)
        n += snprintf(tail + n, sizeof tail - (size_t)n, " | %s hits %llu peak %u of %u calls %llu", s_kname[k],
                      (unsigned long long)kh[k], kp[k], s_kcap[k], (unsigned long long)kc[k]);
    fprintf(stderr, "[caps] %s frames %llu | ring peak %llu KB of %llu KB, restarts %llu, governor frames %llu | walker lists "
            "peak %u KB of %u KB drop %u, headers peak %u of 100 drop %u | q210 peak %u refused %u%s\n", what,
            (unsigned long long)v[C_FRAMES], (unsigned long long)(v[C_RING_PEAK] >> 10), (unsigned long long)(v[C_RING_HALF] >> 10),
            (unsigned long long)v[C_RESTART], (unsigned long long)v[C_GOV], wpeak[1] >> 10, lists >> 10, wdrop[1],
            wpeak[0] / 512u, wdrop[0], qpeak, qref, tail);
}

/* the window's walker numbers: used = pool - least room (both pools as the manager has them now) */
static void walker_window(uint32_t* peak, uint32_t* drop)
{
    const uint32_t sizes[2] = { WALK_HDR_SIZE, s_list_size ? s_list_size : WALK_LIST_SIZE };
    for (int i = 0; i < 2; i++) {
        const uint32_t room = __atomic_exchange_n(&g_caps_cull_room[i], 0xFFFFFFFFu, __ATOMIC_RELAXED);
        peak[i] = room == 0xFFFFFFFFu ? 0u : room >= sizes[i] ? 0u : sizes[i] - room;
        drop[i] = __atomic_exchange_n(&g_caps_cull_drop[i], 0u, __ATOMIC_RELAXED);
    }
}

static void window_end(void)
{
    uint64_t v[C_N];
    for (int k = 0; k < C_N; k++) {
        v[k] = __atomic_exchange_n(&s_c[k], 0u, __ATOMIC_RELAXED);
        if (s_is_peak[k]) { if (v[k] > s_t[k]) s_t[k] = v[k]; }
        else s_t[k] += v[k];
    }
    uint32_t wp[2], wd[2];
    walker_window(wp, wd);
    const uint32_t qp = __atomic_exchange_n(&g_caps_q210[0], 0u, __ATOMIC_RELAXED);
    const uint32_t qr = __atomic_exchange_n(&g_caps_q210[1], 0u, __ATOMIC_RELAXED);
    for (int i = 0; i < 2; i++) { if (wp[i] > s_walk_tpeak[i]) s_walk_tpeak[i] = wp[i]; s_walk_drop_t[i] += wd[i]; }
    if (qp > s_q_tpeak) s_q_tpeak = qp;
    s_q_tref += qr;
    uint64_t kh[K_N], kc[K_N]; uint32_t kp[K_N];
    for (int k = 0; k < K_N; k++) {
        kh[k] = __atomic_exchange_n(&s_kh[k], 0u, __ATOMIC_RELAXED); kc[k] = __atomic_exchange_n(&s_kc[k], 0u, __ATOMIC_RELAXED);
        kp[k] = __atomic_exchange_n(&s_kp[k], 0u, __ATOMIC_RELAXED);
        s_kth[k] += kh[k]; s_ktc[k] += kc[k]; if (kp[k] > s_ktp[k]) s_ktp[k] = kp[k];
    }
    print_line("30s", v, wp, wd, qp, qr, kh, kp, kc);
}

static void at_exit(void)
{
    uint64_t v[C_N];
    for (int k = 0; k < C_N; k++) {
        const uint64_t w = s_c[k];
        v[k] = s_is_peak[k] ? (w > s_t[k] ? w : s_t[k]) : s_t[k] + w;
    }
    uint32_t wp[2], wd[2];
    walker_window(wp, wd);
    for (int i = 0; i < 2; i++) { if (wp[i] < s_walk_tpeak[i]) wp[i] = s_walk_tpeak[i]; wd[i] += s_walk_drop_t[i]; }
    uint32_t qp = g_caps_q210[0]; if (qp < s_q_tpeak) qp = s_q_tpeak;
    uint64_t kh[K_N], kc[K_N]; uint32_t kp[K_N];
    for (int k = 0; k < K_N; k++) { kh[k] = s_kth[k] + s_kh[k]; kc[k] = s_ktc[k] + s_kc[k]; kp[k] = s_kp[k] > s_ktp[k] ? s_kp[k] : s_ktp[k]; }
    print_line("run", v, wp, wd, qp, s_q_tref + g_caps_q210[1], kh, kp, kc);
}

static inline void peak(int k, uint64_t x)
{
    uint64_t cur = __atomic_load_n(&s_c[k], __ATOMIC_RELAXED);
    while (x > cur && !__atomic_compare_exchange_n(&s_c[k], &cur, x, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}

/* ---- the RSX command ring: once a frame (end_frame -> 0x13BFA8) ----------------------------------------- */
static uint64_t s_win_t0;
static void hook_ring(ppu_context* c, ppu_hook_body b)
{
    const uint32_t r = (uint32_t)c->gpr[3];
    uint32_t cur0 = 0, start = 0, hend = 0;
    if (gptr(r)) { cur0 = R32(r + 0x34u); start = R32(r + 0x634u); hend = R32(r + 0x648u); }
    call(P_RING, c, b);
    if (!gptr(r)) return;
    add(C_FRAMES);
    if (cur0 >= start && hend > start) {
        peak(C_RING_PEAK, cur0 - start);
        peak(C_RING_HALF, hend - start);
    }
    const uint32_t idx = R32(r + 0x30u);
    if (idx < 2u) {
        const uint32_t base = R32(r + 0x20u + 4u * idx), cur1 = R32(r + 0x34u);
        if (cur1 == base && cur0 != base) add(C_RESTART);
    }
    if ((int32_t)R32(r + 0x6D0u) > 0) add(C_GOV);
    const uint64_t t = ms_now();
    if (!s_win_t0) s_win_t0 = t;
    if (t - s_win_t0 >= 30000u) { s_win_t0 = t; window_end(); }
}

/* ---- the small fixed arrays ------------------------------------------------------------------------------ */
static void hook_ribbon(ppu_context* c, ppu_hook_body b)
{
    call(P_RIBBON, c, b);
    const uint32_t g = R32(G_RIBBON);
    if (!gptr(g)) return;
    const uint32_t i = R32(g);
    if (i < 2u) { const uint32_t n = R32(g + 0x10u + 528u * i + 4u); if (n < 0x10000u) kcount(K_RIBBON, n, n >= 128u); }
}
static void hook_strip(ppu_context* c, ppu_hook_body b)
{
    const uint32_t a = R32((uint32_t)c->gpr[3] + 0x14u);
    if (gptr(a)) {
        const uint32_t v = a + 0xB0u;
        const uint32_t n = R16(v + 6u), m = R16(v);
        if (n) kcount(K_STRIP, n > m ? n : m, n > 256u || m > 256u);
    }
    call(P_STRIP, c, b);
}
static void hook_inst(ppu_context* c, ppu_hook_body b)
{
    const uint32_t o = (uint32_t)c->gpr[3], d = (uint32_t)c->gpr[4];
    if (gptr(o) && gptr(d) && R32(o) && (int32_t)R32(d + 36u) > 0 && (uint8_t)c->gpr[6]) {
        const int32_t n = (int32_t)R32(o + 0x34u);
        if (n >= 0 && n < 0x10000) kcount(K_INST, (uint32_t)n + (n < 16), n > 15);   /* + this one */
    }
    call(P_INST, c, b);
}
static void hook_text(ppu_context* c, ppu_hook_body b)
{
    const uint32_t o = (uint32_t)c->gpr[3];
    call(P_TEXT, c, b);
    if (gptr(o)) { const uint32_t n = R32(o + 0xB270u); if (n < 0x10000u) kcount(K_TEXT, n, n >= 1024u); }
}
static void hook_qsort(ppu_context* c, ppu_hook_body b)
{
    const uint32_t lr = (uint32_t)c->lr;
    if (lr > FN_VIS && lr < FN_VIS_END) kcount(K_VIS, (uint32_t)c->gpr[4], (uint32_t)c->gpr[4] >= 128u);
    call(P_QSORT, c, b);
}
static void hook_lightids(ppu_context* c, ppu_hook_body b)
{
    call(P_LIGHTIDS, c, b);
    if ((uint32_t)c->gpr[3] < 0x10000u) kcount(K_LIGHTIDS, (uint32_t)c->gpr[3], (uint32_t)c->gpr[3] >= 16u);
}
static void hook_quad(ppu_context* c, ppu_hook_body b)
{
    const uint32_t o = (uint32_t)c->gpr[3];
    if (gptr(o)) kcount(K_QUAD, R8(o), R8(o) >= 16u);
    call(P_QUAD, c, b);
}
static uint32_t cmd_list(uint32_t back)
{
    const uint32_t a = R32(G_CMDS);
    if (!gptr(a)) return 0;
    const uint32_t n = R32(a + 4u), base = R32(a);
    if (!n || !gptr(base)) return 0;
    const uint32_t l = base + 0x340u * n - back;
    return gptr(l) ? l : 0;
}
static void hook_cmd16(ppu_context* c, ppu_hook_body b)
{
    const uint32_t l = cmd_list(0x2B0u);
    if (l && R32(l + 4u) < 0x10000u) kcount(K_CMD16, R32(l + 4u), R32(l + 4u) > 15u);
    call(P_CMD16, c, b);
}
static void hook_cmd8(ppu_context* c, ppu_hook_body b)
{
    const uint32_t l = cmd_list(0x340u);
    if (l && R32(l + 4u) < 0x10000u) kcount(K_CMD8, R32(l + 4u), R32(l + 4u) > 7u);
    call(P_CMD8, c, b);
}
static void hook_part(ppu_context* c, ppu_hook_body b)
{
    call(P_PART, c, b);
    const uint32_t ca = R32(G_PART_CUR), p = R32(G_PART_P);
    if (gptr(ca) && gptr(p)) {
        const uint32_t cur = R32(ca), end = R32(p + 0x10u);
        if (gptr(end)) kcount(K_PART, 0, cur > end);
    }
}

/* ---- the walker's item-list pool -------------------------------------------------------------------------- */
typedef struct { uint32_t mgr, game, raw, mine; } WalkPool;
static WalkPool s_pool[8];
static volatile long s_pool_lock;
static void pool_lock(void) { while (__atomic_test_and_set(&s_pool_lock, __ATOMIC_ACQUIRE)) { } }
static void pool_unlock(void) { __atomic_clear(&s_pool_lock, __ATOMIC_RELEASE); }

static void hook_walk_init(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    call(P_WINIT, c, b);
    if (!s_list_size || !gptr(m)) return;
    const uint32_t game = R32(m + 0x184u);
    if (!gptr(game) || R32(m + 0x188u) != game + WALK_LIST_SIZE) return;   /* not the layout read: leave it */
    const uint32_t raw = (uint32_t)(uintptr_t)_sys_malloc(s_list_size + 128u);
    if (!gptr(raw)) { fprintf(stderr, "[caps] walker lists: no guest memory for %u KB, the game's 400 KB kept\n", s_list_size >> 10); return; }
    const uint32_t mine = (raw + 127u) & ~127u;
    pool_lock();
    int slot = -1;
    for (int i = 0; i < 8; i++) if (s_pool[i].mgr == m || (slot < 0 && !s_pool[i].mgr)) { slot = i; if (s_pool[i].mgr == m) break; }
    if (slot >= 0) { s_pool[slot].mgr = m; s_pool[slot].game = game; s_pool[slot].raw = raw; s_pool[slot].mine = mine; }
    pool_unlock();
    if (slot < 0) {
        static int told;
        if (!told) { told = 1; fprintf(stderr, "[caps] walker lists: 8 of them at once, the next ones keep the game's 400 KB\n"); }
        _sys_free((void*)(uintptr_t)raw); return;
    }
    W32(m + 0x184u, mine); W32(m + 0x180u, mine); W32(m + 0x188u, mine + s_list_size);
    static int said;
    if (!said) { said = 1; fprintf(stderr, "[caps] walker lists: %u KB at 0x%08X (the game's 400 KB at 0x%08X kept for its shutdown)\n", s_list_size >> 10, mine, game); }
}
static void hook_walk_free(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    uint32_t raw = 0;
    pool_lock();
    for (int i = 0; i < 8; i++) if (s_pool[i].mgr == m && gptr(m)) {
        if (R32(m + 0x184u) == s_pool[i].mine) {      /* give the game its own block to free */
            W32(m + 0x184u, s_pool[i].game); W32(m + 0x180u, s_pool[i].game); W32(m + 0x188u, s_pool[i].game + WALK_LIST_SIZE);
            raw = s_pool[i].raw;
        }
        memset(&s_pool[i], 0, sizeof s_pool[i]);
    }
    pool_unlock();
    call(P_WFREE, c, b);
    if (raw) _sys_free((void*)(uintptr_t)raw);
}

/* ---- install ---------------------------------------------------------------------------------------------- */
static int env_on(const char* n, int def)
{
    const char* e = getenv(n);
    return e && *e ? e[0] != '0' : def;
}
static int set(int p, uint32_t fn, ppu_hook_fn h)
{
    if (!ppu_hook_exists(fn)) return 0;
    s_prev[p] = ppu_hook_get(fn);
    ppu_hook_set(fn, h);
    return 1;
}

void inf2_caps_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    s_stats = env_on("PS3_CAPS_STATS", 1);
    s_lists_on = env_on("PS3_CAPS_WALKER_LISTS", 1);
    if (s_lists_on) {
        const uint64_t ram = phys_ram();
        uint64_t sz = ram ? ram / 4096u : 2u * WALK_LIST_SIZE;
        if (sz < 2u * WALK_LIST_SIZE) sz = 2u * WALK_LIST_SIZE;
        if (sz > 16u << 20) sz = 16u << 20;
        s_list_size = (uint32_t)sz & ~0x1FFFFu;    /* 128 KB steps */
    }
    int miss = 0;
    if (s_list_size) {
        miss += !set(P_WINIT, FN_WALK_INIT, hook_walk_init);
        miss += !set(P_WFREE, FN_WALK_FREE, hook_walk_free);
    }
    if (s_stats) {
        miss += !set(P_RING, FN_RING, hook_ring);
        miss += !set(P_RIBBON, FN_RIBBON, hook_ribbon);
        miss += !set(P_STRIP, FN_STRIP, hook_strip);
        miss += !set(P_INST, FN_INST, hook_inst);
        miss += !set(P_TEXT, FN_TEXT, hook_text);
        miss += !set(P_QSORT, FN_QSORT, hook_qsort);
        miss += !set(P_LIGHTIDS, FN_LIGHTIDS, hook_lightids);
        miss += !set(P_QUAD, FN_QUAD, hook_quad);
        miss += !set(P_CMD16, FN_CMD16, hook_cmd16);
        miss += !set(P_CMD8, FN_CMD8, hook_cmd8);
        miss += !set(P_PART, FN_PART, hook_part);
        atexit(at_exit);
    }
    const char* q = getenv("PS3_J210_QGROW");
    fprintf(stderr, "[caps] walker item lists %s (PS3_CAPS_WALKER_LISTS); job 210 queue %s (PS3_J210_QGROW); headers stay 100 "
            "(job 204); counter %s (PS3_CAPS_STATS)%s\n",
            s_list_size ? "from RAM" : "the game's 400 KB", (q && *q == '0') ? "the game's 384" : "grows from 384",
            s_stats ? "on (30 s lines)" : "off", miss ? " -- NOT all applied: this lift lacks some hook slots" : "");
    if (s_list_size) fprintf(stderr, "[caps] walker item lists: %u KB (RAM / 4096, 0.8..16 MB)\n", s_list_size >> 10);
}
