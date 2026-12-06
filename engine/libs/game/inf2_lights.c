/* (spoons2, item 7) The game's frame light list past 48: each lit object gets the 48 lights nearest to it.
 *
 * The list (light manager S = [0x009A5504] = 0x00A74330, a static struct):
 *   S+0x5E0 {ptr, count, tag 54, cap}  the candidates, 8 bytes each {sort key, light}: a growable array,
 *                                      refilled every frame by 0x2EEB14 inside 0x1BA6C4. No cap.
 *   S+0x5F0 {ptr, count}               the kept lights, 64-byte records; ptr = S+0x600 (0x1B8408): an INLINE
 *                                      48 x 64 = 3072-byte array inside S.
 * 0x1BA6C4, once a world frame: over 48 candidates it quicksorts them (0x678D84) and keeps the first 48
 * (0x1BAFAC li r23,48; 0x1BAFBC li r4,48 = the kept count), then packs record i at [S+0x5F0] + 64 i
 * (+0..+11 the light's position, three floats; +0x14 type; +0x18 kind; then packed direction/colour).
 * Readers of the kept list (every code load of its TOC slots 0x9A1B84 / 0x9AB7FC):
 *   0x0CEEE8: [S+0x5F4] -> a view's context +0x3D0.
 *   0x34B948: job 204's input DMA element 5 = {3072, [S+0x5F0]}, a fixed 48-record block; the job's input
 *             IN = context+0x80, the records at IN+0x2910, the count at IN+0x350.
 *   job 204 (lifted, jobmod_3af9ed8fe0d4_e14ff0) LS 0xA4A8, once per lit object (both light loops, the second
 *             at the label 0xA628): r3 = IN, r4 = the object's matrix (its translation at r4+0x30); loops
 *             i < [IN+0x350] over IN+0x2910 + 64 i. It reads IN only (+0x100 camera, +0x350, +0x458..,
 *             the records); writes go to its output (r6), its stack and 0x19B90/0x19BA0. The native job 204
 *             never reads the records (its lit draws go to the lifted code).
 *   0x1B97B0 (per-object light sums) walks the candidate list itself: never cut.
 * Job 204's local store has room for exactly 48 records, so that stays; what changes is WHICH 48:
 *   PPU: cheats/patches.txt slot 42 (0x1BAFAC -> nop, 0x1BAFBC -> mr r4,r23): the game still sorts but keeps
 *        all N; a hook on 0x2EEB14 (the list refill, inside 0x1BA6C4) points S+0x5F0 at a guest buffer
 *        sized from the frame's demand (grown to a power of 2, up to a RAM share; past that the game's cut
 *        for that frame). At 0x1BA6C4's exit the N records go to a host ring (4 world frames deep), the first
 *        48 back to S+0x600, S+0x5F0/S+0x5F4 = S+0x600 / min(N,48): the views, the DMA and every job see
 *        exactly the layout and count they always had.
 *   SPU: natives/spu/natives.txt hooks 0xA4A8's entry (spu_native_entry); this file's j204_lights runs
 *        there: when the records the job holds are a ring frame's first 48 (64-bit hash of the 3072 bytes)
 *        and that frame had N > 48, it writes the 48 records nearest the object (squared distance from
 *        r4+0x30; ties to the game's order; kept in the game's order) over IN+0x2910 and declines, so the
 *        lifted loops run on them. N <= 48: nothing is touched (the job runs as it always did).
 * PS3_LIGHTS_NEAR48=0: the game's 48 (slot 42 at 0, no hooks but the counter). PS3_LIGHTS_STATS=0: no counter.
 * PS3_LIGHTS_NEAR48_SELFTEST=1 (job replay): with no ring frame, the job's own records are taken as the
 * frame's list and written back through the same path (identical output expected).
 * Counter, every 30 s and at exit, one stderr line:
 *   [spoons2] lights: 30s frames F over48 O max M cut C objs J near K miss U
 * O = frames with more than 48 candidates, M = the most, C = frames still cut to the game's 48 (switch off,
 * or past the buffer cap), J = lit objects in frames over 48, K = of those, objects whose 48 differ from the
 * frame's first 48, U = objects whose records matched no ring frame (they ran the game's 48).
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../runtime/spu/spu_context.h"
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
extern void* _sys_malloc(uint32_t size);   /* libs/system/sysPrxForUser.c: the guest heap; returns a guest EA */
extern int32_t _sys_free(void* ptr);
int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));

typedef uint32_t __attribute__((aligned(1))) lt_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const lt_u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile lt_u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline uint32_t BE32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline float BEF(const uint8_t* p) { const uint32_t v = BE32(p); float f; memcpy(&f, &v, 4); return f; }

#define LT_S_SLOT   0x009A5504u   /* TOC slot holding S */
#define LT_FN       0x001BA6C4u   /* the frame's list */
#define LT_REFILL   0x002EEB14u   /* the candidates' refill, called once from 0x1BA6C4 */
#define LT_PSLOT    42            /* cheats/patches.txt: keep all N */
#define LT_GAME_CAP 48u
#define LT_REC      64u
#define LT_IMAGE    204           /* job 204 */
#define LT_J_FN     0xA4A8u
#define LT_IN_CNT   0x350u
#define LT_IN_REC   0x2910u
#define LT_RING     4

/* ---- the host ring: one world frame's full list ------------------------------------------------------- */
typedef struct {
    volatile uint32_t gen;     /* odd while written */
    volatile uint64_t key;     /* hash of the first 48 records */
    uint32_t n;
    float* pos;                /* n x 3 */
    uint8_t* rec;              /* n x 64, big-endian as the game wrote them */
} lt_frame;
static lt_frame s_ring[LT_RING];
static uint32_t s_ring_next;
static uint32_t s_cap_max;             /* records: the RAM share */
static uint32_t s_gbuf, s_gcap;        /* the guest buffer, its records */
static int s_near_on, s_stats_on, s_selftest;
static int s_repointed;                /* this frame's records go to s_gbuf */
static volatile int s_any_over;        /* some ring frame has N > 48 */
static ppu_hook_fn s_prev_fn, s_prev_refill;

/* ---- counters ---------------------------------------------------------------------------------------- */
static uint64_t s_t0;
static uint32_t s_fr, s_over, s_max, s_cut;
static uint64_t s_tfr, s_tover, s_tcut; static uint32_t s_tmax;
static volatile uint32_t s_objs, s_near, s_miss;     /* SPU threads: atomic adds */
static volatile int s_first_near;
static volatile uint32_t s_self;                     /* self-test rewrites (replay evidence) */
static uint64_t s_tobjs, s_tnear, s_tmiss;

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

static uint64_t hash64(const uint8_t* p, size_t n)   /* FNV-1a over 8-byte words */
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 0x100000001B3ull; h ^= h >> 29; }
    return h;
}

static void print_line(const char* what, uint64_t fr, uint64_t over, uint32_t mx, uint64_t cut,
                       uint64_t objs, uint64_t nearn, uint64_t miss)
{
    fprintf(stderr, "[spoons2] lights: %s frames %llu over48 %llu max %u cut %llu objs %llu near %llu miss %llu\n",
            what, (unsigned long long)fr, (unsigned long long)over, mx, (unsigned long long)cut,
            (unsigned long long)objs, (unsigned long long)nearn, (unsigned long long)miss);
}

static void count_frame(uint32_t demand, int cut)
{
    s_fr++;
    if (demand > LT_GAME_CAP) s_over++;
    if (demand > s_max) s_max = demand;
    if (cut) s_cut++;
    const uint64_t t = ms_now();
    if (!s_t0) s_t0 = t;
    if (t - s_t0 >= 30000u) {
        const uint32_t o = __atomic_exchange_n(&s_objs, 0, __ATOMIC_RELAXED);
        const uint32_t k = __atomic_exchange_n(&s_near, 0, __ATOMIC_RELAXED);
        const uint32_t u = __atomic_exchange_n(&s_miss, 0, __ATOMIC_RELAXED);
        print_line("30s", s_fr, s_over, s_max, s_cut, o, k, u);
        s_tfr += s_fr; s_tover += s_over; s_tcut += s_cut; if (s_max > s_tmax) s_tmax = s_max;
        s_tobjs += o; s_tnear += k; s_tmiss += u;
        s_fr = s_over = s_max = s_cut = 0; s_t0 = t;
    }
}

static void at_exit(void)
{
    print_line("run", s_tfr + s_fr, s_tover + s_over, s_max > s_tmax ? s_max : s_tmax, s_tcut + s_cut,
               s_tobjs + s_objs, s_tnear + s_near, s_tmiss + s_miss);
    if (s_selftest) fprintf(stderr, "[spoons2] lights: selftest rewrites %u\n", (unsigned)s_self);
}

/* ---- PPU: the refill (inside 0x1BA6C4, before the records are packed) ---------------------------------- */
static void hook_refill(ppu_context* c, ppu_hook_body b)
{
    if (s_prev_refill) s_prev_refill(c, b); else ppu_hook_call(c, b);
    s_repointed = 0;
    const uint32_t s = R32(LT_S_SLOT);
    if (s < 0x10000u || s >= 0xC0000000u) { ppu_patch_set(LT_PSLOT, 0); return; }
    const uint32_t n = R32(s + 0x5E4u);
    if (n <= LT_GAME_CAP || n > s_cap_max) { ppu_patch_set(LT_PSLOT, 0); return; }   /* the game's own path */
    if (n > s_gcap) {
        uint32_t cap = 128; while (cap < n) cap <<= 1;
        if (cap > s_cap_max) cap = s_cap_max;
        const uint32_t ea = (uint32_t)(uintptr_t)_sys_malloc(cap * LT_REC);
        if (!ea) { ppu_patch_set(LT_PSLOT, 0); return; }
        if (s_gbuf) _sys_free((void*)(uintptr_t)s_gbuf);   /* only ever referenced inside one 0x1BA6C4 call */
        s_gbuf = ea; s_gcap = cap;
    }
    /* records 0..47 as the game's S+0x600 holds them: a light it skips (its mask bit) keeps last frame's record */
    memcpy(vm_base + s_gbuf, vm_base + s + 0x600u, LT_GAME_CAP * LT_REC);
    W32(s + 0x5F0u, s_gbuf);
    ppu_patch_set(LT_PSLOT, 1);
    s_repointed = 1;
}

/* ---- PPU: the frame's list (exit) -------------------------------------------------------------------- */
static void hook_list(ppu_context* c, ppu_hook_body b)
{
    if (s_prev_fn) s_prev_fn(c, b); else ppu_hook_call(c, b);
    const uint32_t s = R32(LT_S_SLOT);
    if (s < 0x10000u || s >= 0xC0000000u) return;
    const uint32_t demand = R32(s + 0x5E4u);
    if (demand > 100000u) return;
    int cut = demand > LT_GAME_CAP;
    if (s_repointed) {
        s_repointed = 0;
        ppu_patch_set(LT_PSLOT, 0);
        uint32_t n = R32(s + 0x5F4u);
        if (n > s_gcap) n = s_gcap;
        /* the job's view: the first 48, where it always was */
        memcpy(vm_base + s + 0x600u, vm_base + s_gbuf, LT_GAME_CAP * LT_REC);
        W32(s + 0x5F0u, s + 0x600u);
        W32(s + 0x5F4u, n < LT_GAME_CAP ? n : LT_GAME_CAP);
        if (n > LT_GAME_CAP) {
            lt_frame* f = &s_ring[s_ring_next++ % LT_RING];
            __atomic_store_n(&f->gen, f->gen + 1, __ATOMIC_RELEASE);   /* odd: being written */
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            const uint8_t* src = vm_base + s_gbuf;
            memcpy(f->rec, src, (size_t)n * LT_REC);
            for (uint32_t i = 0; i < n; i++) {
                f->pos[3 * i] = BEF(src + LT_REC * i); f->pos[3 * i + 1] = BEF(src + LT_REC * i + 4);
                f->pos[3 * i + 2] = BEF(src + LT_REC * i + 8);
            }
            f->n = n;
            f->key = hash64(vm_base + s + 0x600u, LT_GAME_CAP * LT_REC);
            __atomic_store_n(&f->gen, f->gen + 1, __ATOMIC_RELEASE);
            s_any_over = 1;
            cut = 0;
        }
    }
    if (s_stats_on) count_frame(demand, cut);
}

/* ---- SPU: job 204's 0xA4A8 entry (once per lit object) ------------------------------------------------ */
typedef struct { uint32_t in; uint64_t written; int slot; uint32_t gen; float d[8192]; uint8_t take[8192]; uint8_t pick[48 * 64]; } lt_tls;
#ifdef _WIN32
static __declspec(thread) lt_tls t_st;   /* per SPU thread (40 KB: not on the lifted code's stack) */
#else
static __thread lt_tls t_st;
#endif

static int j204_lights(spu_context* ctx)
{
    const uint32_t in = ctx->gpr[3]._u32[0] & SPU_LS_MASK & ~15u;
    if (in + LT_IN_REC + LT_GAME_CAP * LT_REC > SPU_LS_SIZE) return 0;
    uint8_t* recs = ctx->ls + in + LT_IN_REC;
    uint32_t cnt = BE32(ctx->ls + in + LT_IN_CNT);
    if (cnt > LT_GAME_CAP && cnt < 0x10000u && s_near_on) {
        /* a view copied S+0x5F4 while 0x1BA6C4 had it at N (another thread inside the frame's list): the block
         * holds 48, so the loops see 48 (IN+0x350 is read only here, in 0xA4A8 and its 0xA628 loop) */
        uint8_t* p = ctx->ls + in + LT_IN_CNT;
        p[0] = 0; p[1] = 0; p[2] = 0; p[3] = (uint8_t)LT_GAME_CAP;
        cnt = LT_GAME_CAP;
        __atomic_fetch_add(&s_miss, 1, __ATOMIC_RELAXED);
    }
    if (!s_any_over && !s_selftest) return 0;
    if (cnt != LT_GAME_CAP && !s_selftest) return 0;
    const uint32_t mat = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~15u;
    if (mat + 0x40u > SPU_LS_SIZE) return 0;
    const float ox = BEF(ctx->ls + mat + 0x30), oy = BEF(ctx->ls + mat + 0x34), oz = BEF(ctx->ls + mat + 0x38);

    const uint64_t h = hash64(recs, LT_GAME_CAP * LT_REC);
    int slot = -1;
    if (t_st.in == in && h == t_st.written && t_st.slot >= 0 && s_ring[t_st.slot].gen == t_st.gen) slot = t_st.slot;
    else for (int i = 0; i < LT_RING; i++) if (!(s_ring[i].gen & 1) && s_ring[i].key == h && s_ring[i].n) { slot = i; break; }

    uint8_t* const pick = t_st.pick;
    uint32_t chosen = 0, changed = 0;
    if (slot < 0) {
        if (cnt == LT_GAME_CAP) __atomic_fetch_add(&s_miss, 1, __ATOMIC_RELAXED);
        if (!s_selftest || cnt > LT_GAME_CAP) return 0;
        /* self test: the job's own records are the whole list; all of them, in order, through the same writes */
        memcpy(pick, recs, (size_t)cnt * LT_REC);
        chosen = cnt;
        if (__atomic_fetch_add(&s_self, 1, __ATOMIC_RELAXED) == 0)
            fprintf(stderr, "[spoons2] lights: selftest: first object rewritten (%u records)\n", cnt);
    } else {
        lt_frame* f = &s_ring[slot];
        const uint32_t g0 = __atomic_load_n(&f->gen, __ATOMIC_ACQUIRE);
        if (g0 & 1) return 0;
        const uint32_t n = f->n;
        if (n <= LT_GAME_CAP) return 0;
        __atomic_fetch_add(&s_objs, 1, __ATOMIC_RELAXED);
        /* the 48 smallest squared distances; ties to the lower index (the game's order) */
        float* const d = t_st.d; uint8_t* const take = t_st.take;
        const uint32_t m = n < 8192u ? n : 8192u;
        for (uint32_t i = 0; i < m; i++) {
            const float dx = f->pos[3 * i] - ox, dy = f->pos[3 * i + 1] - oy, dz = f->pos[3 * i + 2] - oz;
            float v = dx * dx + dy * dy + dz * dz;
            d[i] = v == v ? v : 3.0e38f;
            take[i] = 0;
        }
        for (uint32_t k = 0; k < LT_GAME_CAP; k++) {
            uint32_t best = UINT32_MAX;
            for (uint32_t i = 0; i < m; i++) if (!take[i] && (best == UINT32_MAX || d[i] < d[best])) best = i;
            if (best == UINT32_MAX) break;
            take[best] = 1;
        }
        for (uint32_t i = 0; i < m; i++) if (take[i]) {
            memcpy(pick + LT_REC * chosen, f->rec + (size_t)LT_REC * i, LT_REC);
            if (i >= LT_GAME_CAP) changed = 1;
            chosen++;
        }
        if (__atomic_load_n(&f->gen, __ATOMIC_ACQUIRE) != g0 || chosen != LT_GAME_CAP) return 0;   /* rewritten meanwhile */
        if (changed && __atomic_fetch_add(&s_near, 1, __ATOMIC_RELAXED) == 0 && !s_first_near) {
            s_first_near = 1;
            fprintf(stderr, "[spoons2] lights: first object with its own 48 nearest (frame list %u)\n", n);
        }
        t_st.gen = g0;
    }
    memcpy(recs, pick, (size_t)chosen * LT_REC);
    t_st.in = in; t_st.slot = slot;
    t_st.written = hash64(recs, LT_GAME_CAP * LT_REC);
    return 0;   /* the lifted loops run on these records */
}

static int env_on(const char* n, int def)
{
    const char* e = getenv(n);
    return e && *e ? e[0] != '0' : def;
}

void inf2_lights_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    s_stats_on = env_on("PS3_LIGHTS_STATS", 1);
    s_near_on = env_on("PS3_LIGHTS_NEAR48", 1);
    s_selftest = env_on("PS3_LIGHTS_NEAR48_SELFTEST", 0);
    /* the record cap: 1/65536 of the PC's RAM in 64-byte records (16 GB: 4096), 256..8192 */
    const uint64_t ram = phys_ram();
    uint64_t cap = ram ? ram / 65536u / LT_REC : 1024u;
    if (cap < 256u) cap = 256u;
    if (cap > 8192u) cap = 8192u;
    s_cap_max = (uint32_t)cap;
    if (s_near_on) {
        for (int i = 0; i < LT_RING; i++) {
            s_ring[i].pos = (float*)malloc(sizeof(float) * 3u * s_cap_max);
            s_ring[i].rec = (uint8_t*)malloc((size_t)LT_REC * s_cap_max);
            if (!s_ring[i].pos || !s_ring[i].rec) s_near_on = 0;
        }
    }
    if (s_near_on || s_selftest) spu_native_register(LT_IMAGE, LT_J_FN, j204_lights);
    fprintf(stderr, "[spoons2] lights: %s (job 204 keeps its 48-record block; up to %u candidates, ring %d frames)%s; "
            "counter %s\n",
            s_near_on ? "each lit object gets its 48 nearest (PS3_LIGHTS_NEAR48=1)" : "the game's first 48 (PS3_LIGHTS_NEAR48=0)",
            s_cap_max, LT_RING, s_selftest ? ", SELFTEST" : "", s_stats_on ? "on (30 s lines)" : "off");
    if (s_near_on) {
        s_prev_refill = ppu_hook_get(LT_REFILL);
        ppu_hook_set(LT_REFILL, hook_refill);
    }
    if (s_near_on || s_stats_on) {
        s_prev_fn = ppu_hook_get(LT_FN);                /* inf2_frame.c's world-frame mark, installed before */
        ppu_hook_set(LT_FN, hook_list);
    }
    if (s_stats_on) atexit(at_exit);
}
