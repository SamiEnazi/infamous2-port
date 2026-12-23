/*
 * inf2_rthread.c -- M7 of the PC design (work/maps/pc-port-design.md, "M7 render thread, 2026-11-28"): the scene
 * walk's draw submission off the main PPU thread. Title knowledge for the v1.04 EBOOT (PPU-41a7d047...); hook
 * slots: cheats/hooks.txt "[rthread]".
 *
 *   0x2E7BEC frame_update_world(world): the scene walk, last step of the main loop 0x1EF000 (~1.24 ms at m08).
 *   0x47D664 the draw submission of one view (r3 view; the view list world+50208, 1 view at m08):
 *            view->vt[+0x54](view), flush_draw_context 0x482610(view+2048) (waits for the job-216 clipper, CALLs its
 *            command buffer), then 0xCE464(view+896): the persistent registry of ~231 render objects, sorted, each
 *            drawn by obj->vt[+0xC] on the live object, plus the frame's passes (begin/end_frame_render, light grid,
 *            composite, HUD). ~0.57 ms of the walk.
 *
 * Step 1 (this file): the render thread exists and runs the game's own draw submission; main hands it over and
 * waits (no overlap yet, so no gain yet: the point is that the game's draw code runs on a host thread of its own
 * with the same picture). Plus a census of the shared state the next step (overlap with the next frame's update)
 * must split: which frame allocators, job managers and heaps the submission uses, and whether anyone else does.
 *
 * Switches (read once at start; one "[rthread]" line says what is on):
 *   PS3_PC_RTHREAD=1        0x47D664 runs on the render thread "pc-rthread" with the calling thread's own guest
 *                           context (main is blocked in the hook meanwhile, so registers, guest stack, TLS r13 and
 *                           the thread id are main's: every lock owner and "thread 1" test sees main). The thread
 *                           is woken at the walk's start and spins for the hand-over (PS3_PC_RTHREAD_SPIN=<us>,
 *                           default 4000) so the hand-over costs a cache line, not a wake-up. Default 0.
 *   PS3_PC_RTHREAD=2        M7 step 3, the overlap (6.7 of the design doc): in a gameplay frame main queues the submission
 *                           and the frame's render-side calls (walk tail 0x11F884 / 0xD6350 / 0x48E074; main loop 0xCDE2C,
 *                           0xDD450 end of frame, 0x2BBDE0, then the next frame's 0xDD5D4 / 0x2BBE3C) and goes on; pc-rthread
 *                           runs them in order on its own guest context (own stack, thread id 0x7FFF0F01, main's TOC/TLS).
 *                           Fences (main waits for the queue): 0x46B7EC phase lists, 0x32E030 world tick (inf2_dlogic.c),
 *                           the next walk. Main's frees (0x63132C) while the queue runs wait for the fence. One lock
 *                           around both threads' job-ring calls (0x38ACAC / 0x38B644).
 *   PS3_PC_RTHREAD_Q=<bits>  (mode 2) which render-side calls are queued, default 7 (see hook_q_DD5D4; 15 before: bit 8 corrupts job 204's
 *                           input in moving play): 1 the walk tail, 2 0xCDE2C, 4 the end
 *                           of frame (0xDD450, 0x2BBDE0), 8 the next frame's 0xDD5D4, 16 its 0x2BBE3C, 32 the effect flip 0x2BBDE0 (else it waits for the
 *                           submission and the walk tail only and runs on main); a call not queued
 *                           waits for the queue, then runs on main (bisecting a problem)
 *   PS3_PC_RTHREAD_FENCE=tick  (mode 2, M7 v2, design doc 6.11) the phase lists 0x46B7EC wait only for the submission and the
 *                           walk tail, so 0xCDE2C / 0xF1550 / 0xDD450 / 0xDD5D4 overlap them; the full fence is the world
 *                           tick's. Default "phase" (v1: the full fence at the phase lists).
 *   PS3_PC_RTHREAD_STEADY=<n> (mode 2) overlap only after n frames in a row (default 60) whose walk handed over exactly one
 *                           draw submission and that ended from the main loop; the title, loading, menus and cuts run
 *                           synchronously ("[rthread] sync from here" lines)
 *   PS3_PC_RTHREAD_LAG=0    (mode 2, measuring only) main does not wait for the RSX to finish the previous frame before the
 *                           effect flip / phase lists (default 1: the game's own one-frame lag, see rsx_ref_wait)
 *   PS3_PC_RTHREAD_CENSUS=1 counting hooks on the frame allocator, the job rings and the heap (below) -- costs a hook
 *                           call per allocation; for measuring, not for play.
 *   PS3_PC_RTHREAD_S=<s>    the "[rthread]" lines every <s> seconds (default 5 when either is on, 0 = never)
 *
 * The census ("[rthread] census" line), per frame, in four columns: inside the draw submission (on whichever
 * thread runs it) | the rest of the walk | the rest of main's frame | other guest threads:
 *   falloc  0x4CF5A4 allocator_push_block by allocator object (r3). Push takes the lwmutex at [0x9B0830]+8 (one lock
 *           for every allocator object) and the matching pop 0x4CF884 releases it: a second thread pushing blocks
 *           until the first one's whole scope is popped.
 *   ring    0x38ACAC ring_buffer_alloc by job manager (r3): a1[57..61], no lock and no atomics.
 *   jobs    0x38B644 job push by job manager (r4): the manager's command ring a2+164.
 *   heap    0x632160 mspace_malloc + 0x63132C mspace_free by mspace (r3).
 *   heads   the list-iterator guard heads 0xBA3F30 / 0xBA3F5C / 0xBA40DC / 0xBA40E4 (frame atlas §4) sampled at every
 *           counted call inside the submission: "busy" = non-zero there (a walk of that list type is in progress:
 *           the submission, or main around it, is iterating such a list); "at entry" = non-zero when 0x47D664 starts.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/pc_debug.h"             /* [debug] F4: the game's time */
#include "../../include/ps3emu/ps3_ftrace.h"
#include "../../include/ps3emu/ps3_hitchcatch.h"   /* (small spoons) pc-rthread in the hitch catcher */
#include "../../include/ps3emu/ps3_slowframe.h"   /* (freeze-events) PS3_SLOWFRAME: main's frame mark */
#include "../../include/ps3emu/ps3_title_view.h"
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/pc_bench.h"        /* pc_bench_frame_start */
#include "../../runtime/syscalls/sys_timer.h"     /* ppu_timebase_now, ppu_timebase_framestep_us */
#include "inf2_frameclock.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define RT_PAUSE() _mm_pause()
#define RT_CSR_GET() _mm_getcsr()
#define RT_CSR_SET(v) _mm_setcsr(v)
#else
#define RT_PAUSE() ((void)0)
#define RT_CSR_GET() 0u
#define RT_CSR_SET(v) ((void)(v))
#endif

extern uint8_t* vm_base;
extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;   /* runtime/host/host_stubs.c */
void ps3_host_name_self(const char* nm);             /* runtime/platform/host_place.h */
uint32_t sys_ppu_thread_alloc_stack(uint32_t size);  /* runtime/syscalls/sys_ppu_thread.c: a stack top */
void ppu_resv_register(ppu_context* c);              /* runtime/ppu/ppu_loader.cpp */
void ppu_lean_st32(uint32_t ea, uint32_t v);           /* the lean lift's careful store */

static inline uint32_t R32(uint32_t ea)
{
    const uint8_t* p = vm_base + ea;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int s_census, s_stats_s;
static uint64_t s_spin_ns = 4000000;

/* ---- where a call happens (host thread-local: the render thread marks its own) ---- */
enum { REG_DISP, REG_WALK, REG_MAIN, REG_OTHER, REG_N };
static PPU_THREAD_LOCAL int t_reg = -1;   /* -1 = not inside the walk on this host thread */
static inline int region_of(const ppu_context* c)
{
    if (t_reg >= 0) return t_reg;
    return c->thread_id == 1 ? REG_MAIN : REG_OTHER;
}

/* ---- timing ---- */
static volatile uint64_t s_frames, s_walk_ns, s_disp_ns, s_disp_n, s_body_ns, s_handoffs;

/* ---- census tables: key -> calls per region (lock-free insert; a full table counts into "other keys") ---- */
#define KT_N 16
typedef struct { volatile uint32_t key[KT_N]; volatile uint64_t n[KT_N][REG_N]; volatile uint64_t lost[REG_N]; } ktab;
static ktab s_falloc, s_ring, s_jobs, s_heap;
static void kt_count(ktab* t, uint32_t key, int reg)
{
    if (!key) key = 1;   /* 0 marks a free slot */
    for (int i = 0; i < KT_N; i++) {
        uint32_t k = __atomic_load_n(&t->key[i], __ATOMIC_ACQUIRE);
        if (!k) {
            uint32_t z = 0;
            if (__atomic_compare_exchange_n(&t->key[i], &z, key, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) k = key;
            else k = z;
        }
        if (k == key) { __atomic_fetch_add(&t->n[i][reg], 1, __ATOMIC_RELAXED); return; }
    }
    __atomic_fetch_add(&t->lost[reg], 1, __ATOMIC_RELAXED);
}

static const uint32_t k_heads[4] = { 0x00BA3F30u, 0x00BA3F5Cu, 0x00BA40DCu, 0x00BA40E4u };
static volatile uint64_t s_head_busy[4], s_head_samples, s_head_entry[4];
static inline void heads_sample(int reg)
{
    if (reg != REG_DISP) return;
    for (int i = 0; i < 4; i++)
        if (R32(k_heads[i])) __atomic_fetch_add(&s_head_busy[i], 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_head_samples, 1, __ATOMIC_RELAXED);
}

/* The heap and frame-allocator hooks come on top of the module's own (natives/main/runtime_heap.cpp, S0: PC versions
 * of the same functions, set before this install): they hand each call to that hook, which runs its PC version or the
 * body. Index: 0 0x4CF5A4, 1 0x4CF884, 2 0x632160, 3 0x63132C. */
static ppu_hook_fn s_under[4];
static void call_under(int i, ppu_context* c, ppu_hook_body body)
{
    if (s_under[i]) s_under[i](c, body); else ppu_hook_call(c, body);
}
#define CENSUS_HOOK(name, tab, keyexpr, under)                       \
    static void name(ppu_context* c, ppu_hook_body body)             \
    {                                                                \
        const int reg = region_of(c);                                \
        kt_count(&tab, (uint32_t)(keyexpr), reg);                    \
        heads_sample(reg);                                           \
        if (under >= 0) call_under(under, c, body); else ppu_hook_call(c, body); \
    }
CENSUS_HOOK(hook_falloc_push, s_falloc, c->gpr[3], 0)
CENSUS_HOOK(hook_ring_alloc, s_ring, c->gpr[3], -1)
CENSUS_HOOK(hook_job_push, s_jobs, c->gpr[4], -1)
CENSUS_HOOK(hook_malloc, s_heap, c->gpr[3], 2)
CENSUS_HOOK(hook_free, s_heap, c->gpr[3], 3)
static void hook_falloc_pop(ppu_context* c, ppu_hook_body body)
{
    heads_sample(region_of(c));
    call_under(1, c, body);
}

/* ---- the render thread: one job at a time, main waits for it ---- */
/* A FIFO of guest calls, run in order on pc-rthread. Mode 1: one item at a time (the submission), run on the
 * caller's own context while main waits. Mode 2 (the overlap): the render-side calls of the frame are queued and
 * main goes on; they run on pc-rthread's own context (its own guest stack and thread id, main's TOC and TLS). */
#define RQ_N 64
typedef struct { ppu_hook_body body; ppu_context* ctx; uint64_t gpr[8]; double fpr[4]; uint64_t lr; uint32_t fn; } rq_item;
static rq_item s_q[RQ_N];
static ppu_context s_qctx[RQ_N];
static volatile uint32_t s_it_fn[16];
static volatile uint64_t s_it_ns[16];
static void it_note(uint32_t fn, uint64_t dt)   /* (stats) time per function: queued (pc-rthread) or | 0x80000000 = run on main */
{
    for (int i = 0; i < 16; i++)
        if (s_it_fn[i] == fn || !s_it_fn[i]) { s_it_fn[i] = fn; s_it_ns[i] += dt; return; }
}   /* mode 2: main's whole register file at the queued call (r1 and the thread id replaced) */
static volatile uint32_t s_job, s_done, s_spinning;   /* items queued / run (counters; the slot is n % RQ_N) */
static volatile uint32_t s_jcsr;
static ppu_context s_rctx;                             /* mode 2: pc-rthread's own guest context */
static uint32_t s_rstack_top;
static volatile long s_ring_lock;
static int s_rdiag;   /* PS3_PC_RTHREAD_RINGDIAG=1: (diagnostic) log the two threads' job-manager calls (ring_diag) */
static const char* volatile s_main_at = "-";            /* (diagnostic) where main waits */                      /* mode 2: the job-ring lock (hook_ring_locked) */
static int s_qmask = 7;                                /* PS3_PC_RTHREAD_Q bits: 1 walk tail, 2 0xCDE2C, 4 end of frame, 8 next frame's start */
static int s_mode;                                     /* 0 off, 1 submission on pc-rthread + wait, 2 overlap */
static volatile uint64_t s_q_items, s_fence_waits, s_fence_ns, s_frees_deferred, s_sync_frames;
static int s_fence_tick;                               /* PS3_PC_RTHREAD_FENCE=tick: the phase lists wait only for the walk's part */
static volatile uint64_t s_pf_waits, s_pf_ns;          /* (fence=tick) main's partial waits at the phase lists */
#ifdef _WIN32
static HANDLE s_wake;
static void rt_wake(void) { SetEvent(s_wake); }
static void rt_sleep(void) { WaitForSingleObject(s_wake, 50); }
#else
static pthread_mutex_t s_wm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wc = PTHREAD_COND_INITIALIZER;
static uint32_t s_wake_seq;
static void rt_wake(void) { pthread_mutex_lock(&s_wm); s_wake_seq++; pthread_cond_signal(&s_wc); pthread_mutex_unlock(&s_wm); }
static void rt_sleep(void)
{
    static uint32_t seen;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&s_wm);
    while (s_wake_seq == seen) if (pthread_cond_timedwait(&s_wc, &s_wm, &ts)) break;
    seen = s_wake_seq;
    pthread_mutex_unlock(&s_wm);
}
#endif

static void rt_run(uint32_t n)
{
    rq_item* it = &s_q[n % RQ_N];
    ppu_context* c = it->ctx;
    if (c == &s_rctx) {               /* mode 2: main's registers at the call (lifted bodies read more than r3..r10 at entry) */
        const uint64_t tid = c->thread_id;
        memcpy(c, &s_qctx[n % RQ_N], sizeof *c);
        c->thread_id = tid;
        c->gpr[1] = s_rstack_top;
    }
    if (!it->body) {                  /* native items */
        if (it->fn == 0xFFFF0001u)     /* the walk's last loop, view+0x8974 = 0 for every view (patched out on main) */
            for (uint32_t v = R32((uint32_t)it->gpr[0] + 50208u), k = 0; v && k < 64; v = R32(v + 0x2F4u), k++)
                ppu_lean_st32(v + 0x8974u, 0);
        else if (it->fn == 0xFFFF0002u) {   /* the walk's visibility-node pop (0xD6350 is inlined in the walk) */
            const uint32_t hp = R32(0x009A1CA8u), b = (uint32_t)it->gpr[0];
            if (hp && R32(hp) == b) ppu_lean_st32(hp, R32(b + 40u));
        }
        __atomic_store_n(&s_done, n + 1, __ATOMIC_RELEASE);
        return;
    }
    RT_CSR_SET(s_jcsr);              /* main's FP mode (flush-to-zero / denormals as the lift expects) */
    g_active_ctx = c;
    t_reg = REG_DISP;
    const uint64_t t0 = ps3_ft_now();
    static int dn;                   /* (diagnostic, the first overlapped frames) the visibility head around each item */
    const uint32_t vh = R32(0x009A1CA8u), vb = (dn < 40 && c == &s_rctx && vh) ? R32(vh) : 0;
    ppu_hook_call(c, it->body);      /* the body and its tail jumps, drained on this thread */
    if (dn < 40 && c == &s_rctx && vh) {
        dn++;
        fprintf(stderr, "[rthread] item %08X: vis head %08X -> %08X%s\n", it->fn, vb, R32(vh), vb && !R32(vh) ? "  <-- popped here" : "");
    }
    if (it->fn == 0x0047D664u) s_body_ns += ps3_ft_now() - t0;
    if (PS3_FT_ON()) ps3_ft_span(PS3_FT_RT_ITEM, 2, it->fn, 0, t0, ps3_ft_now());
    {   /* per queued function: ns on pc-rthread (the stats line's "render side" list) */
        const uint64_t dt = ps3_ft_now() - t0;
        for (int i = 0; i < 16; i++) {
            if (s_it_fn[i] == it->fn || !s_it_fn[i]) { s_it_fn[i] = it->fn; s_it_ns[i] += dt; break; }
        }
    }
    t_reg = -1;
    g_active_ctx = NULL;
    __atomic_store_n(&s_done, n + 1, __ATOMIC_RELEASE);
}

static void rt_loop(void)
{
    ps3_host_name_self("pc-rthread");
    ps3_hc_thread_begin(PS3_HC_PPU, 0xA00u, "pc-rthread", NULL);   /* (small spoons) sampled like main: the frame waits on it */
    for (;;) {
        rt_sleep();
        __atomic_store_n(&s_spinning, 1, __ATOMIC_SEQ_CST);
        uint64_t t0 = ps3_ft_now();
        for (;;) {
            const uint32_t d = s_done;
            if (__atomic_load_n(&s_job, __ATOMIC_SEQ_CST) != d) { rt_run(d); t0 = ps3_ft_now(); continue; }
            if (ps3_ft_now() - t0 > s_spin_ns) {
                /* stop spinning, then look once more: main tests s_spinning after publishing (Dekker pair) */
                __atomic_store_n(&s_spinning, 0, __ATOMIC_SEQ_CST);
                if (__atomic_load_n(&s_job, __ATOMIC_SEQ_CST) != s_done) { __atomic_store_n(&s_spinning, 1, __ATOMIC_SEQ_CST); continue; }
                break;
            }
            RT_PAUSE();
        }
        __atomic_store_n(&s_spinning, 0, __ATOMIC_SEQ_CST);
    }
}
#ifdef _WIN32
static DWORD WINAPI rt_main(LPVOID a)
{
    (void)a;
    ULONG g = 256 * 1024;
    SetThreadStackGuarantee(&g);   /* as the guest threads: room for the overflow handler's report */
    rt_loop();
    return 0;
}
#else
static void* rt_main(void* a) { (void)a; rt_loop(); return NULL; }
#endif

static uint32_t rq_push(ppu_context* c, ppu_hook_body body, uint32_t fn, int own)
{
    while (s_job - __atomic_load_n(&s_done, __ATOMIC_ACQUIRE) >= RQ_N) RT_PAUSE();   /* full (never in practice) */
    rq_item* it = &s_q[s_job % RQ_N];
    it->body = body; it->fn = fn; it->lr = c->lr;
    it->ctx = own ? &s_rctx : c;
    if (own) memcpy(&s_qctx[s_job % RQ_N], c, sizeof *c);
    for (int i = 0; i < 8; i++) it->gpr[i] = c->gpr[3 + i];
    for (int i = 0; i < 4; i++) it->fpr[i] = c->fpr[1 + i];
    s_jcsr = RT_CSR_GET();
    const uint32_t j = s_job + 1;
    __atomic_store_n(&s_job, j, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&s_spinning, __ATOMIC_SEQ_CST)) rt_wake();
    s_q_items++;
    return j;
}
static void rq_push_native(uint32_t kind, uint32_t arg)
{
    while (s_job - __atomic_load_n(&s_done, __ATOMIC_ACQUIRE) >= RQ_N) RT_PAUSE();
    rq_item* it = &s_q[s_job % RQ_N];
    it->body = NULL; it->fn = kind; it->ctx = &s_rctx; it->gpr[0] = arg;
    __atomic_store_n(&s_job, s_job + 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&s_spinning, __ATOMIC_SEQ_CST)) rt_wake();
}
static inline int rq_busy(void) { return __atomic_load_n(&s_done, __ATOMIC_ACQUIRE) != s_job; }
static void rt_fence(ppu_context* c);
/* mode 2: a render-side function that main calls outside the queued path (another caller, e.g. 0x37A08C player_reset ->
 * 0xDD6CC disable_deferred -> 0xDD5D4 + 0xDD450, or a frame that is not overlapped) while the queue still runs: main
 * waits for the queue first, so the two threads never emit GCM commands at once (logged, first few) */
static volatile uint64_t s_odd_fences;
static void rt_main_side(ppu_context* c, uint32_t fn)
{
    if (s_mode != 2 || c->thread_id != 1 || !rq_busy()) return;
    static int said;
    if (said < 24) {
        said++;
        fprintf(stderr, "[rthread] main calls %08X (lr %08X) while the render queue runs (item %08X): fenced first\n", fn,
                (uint32_t)c->lr, s_q[s_done % RQ_N].fn);
    }
    s_odd_fences++;
    rt_fence(c);
}

/* ---- mode 2: main's frees while the queue runs are done at the fence, in order (lifetime: the submission may still
 * read the block). 0x63132C mspace_free(r3 mspace, r4 pointer). ---- */
#define DF_N 8192
static uint32_t s_df[DF_N][2], s_df_n;
static ppu_hook_body s_free_body;
static void hook_free_defer(ppu_context* c, ppu_hook_body body)
{
    s_free_body = body;
    if (c->thread_id == 1 && rq_busy() && s_df_n < DF_N) {
        s_df[s_df_n][0] = (uint32_t)c->gpr[3]; s_df[s_df_n][1] = (uint32_t)c->gpr[4]; s_df_n++;
        s_frees_deferred++;
        return;
    }
    call_under(3, c, body);
}

/* (diagnostic) what a stuck render side runs: the item, the ring lock, return addresses on its guest stack */
static void rt_stuck_report(const char* why)
{
    const rq_item* it = &s_q[s_done % RQ_N];
    char b[1600];
    int o = snprintf(b, sizeof b, "[rthread] STUCK (%s): pc-rthread item %08X (%u of %u), ring lock %ld, main at %s;"
                     " code words on its guest stack (top down):", why, it->fn, s_done, s_job, (long)s_ring_lock, s_main_at);
    for (uint32_t a = s_rstack_top; s_rstack_top && a > s_rstack_top - 0x10000u && o < (int)sizeof b - 12; a -= 4) {
        const uint32_t w = R32(a);
        if (w >= 0x10000u && w < 0x742E18u && ((R32(w - 4) & 0xFC000003u) == 0x48000001u || R32(w - 4) == 0x4E800421u))
            o += snprintf(b + o, sizeof b - o, " %X", w);
    }
    fprintf(stderr, "%s\n", b);
}

/* main waits until pc-rthread has run everything queued, then does the deferred frees (on main's context, saved and
 * restored around them: the hook's caller sees its registers unchanged) */
static void rt_fence(ppu_context* c)
{
    if (s_mode != 2) return;
    if (rq_busy()) {
        const uint64_t t0 = ps3_ft_now();
        s_main_at = "a fence";
        while (rq_busy()) RT_PAUSE();
        s_main_at = "-";
        if (PS3_FT_ON()) ps3_ft_span(PS3_FT_RT_WAIT, 1, 4, 0, t0, ps3_ft_now());
        s_fence_ns += ps3_ft_now() - t0;
        s_fence_waits++;
    }
    if (s_df_n && s_free_body) {
        static ppu_context save;
        memcpy(&save, c, sizeof save);
        for (uint32_t i = 0; i < s_df_n; i++) {
            c->gpr[3] = s_df[i][0]; c->gpr[4] = s_df[i][1];
            call_under(3, c, s_free_body);
            memcpy(c, &save, sizeof save);
        }
        s_df_n = 0;
    }
}
void inf2_rthread_fence(ppu_context* c) { rt_fence(c); }   /* inf2_dlogic.c: the world tick's entry */
int inf2_rthread_overlap(void) { return s_mode == 2; }

/* mode 2: is this frame one to overlap? Only when the frame runs the phase lists (the fence at 0x46B7EC): the main
 * loop's branch is *(float*)([0x9A668C] + 8) > 0 (paused / loading frames take the other branch, which meets the
 * world tick's fence in inf2_dlogic.c, and then the walk's). */
static inline int gameplay_frame(void)
{
    const uint32_t g = R32(0x009A668Cu);
    if (g < 0x10000u || g >= 0xC0000000u) return 0;
    union { uint32_t u; float f; } v;
    v.u = R32(g + 8);
    return v.f > 0.0f;
}
static int s_overlap_frame;   /* main: queue the render-side calls in this frame */
/* mode 2: overlap only in a steady run of frames -- every frame since PS3_PC_RTHREAD_STEADY (default 60) frames ago had
 * a walk with exactly one hand-over and reached the end of frame from the main loop. Frames that skip the walk's draw
 * (the title, loading, the menus), a second view, or a frame without the walk run synchronously, and so do the next
 * frames until the run is steady again (logged: "[rthread] sync ...") */
static int s_steady_need = 60, s_steady, s_walk_subs, s_walk_seen;
static volatile uint64_t s_unsteady;
static void steady_break(const char* why, int n)
{
    static int said;
    if (s_steady >= s_steady_need && said < 40) {
        said++;
        fprintf(stderr, "[rthread] sync from here: %s (%d) after %d steady frames\n", why, n, s_steady);
    }
    if (s_steady) s_unsteady++;
    s_steady = 0;
}
static int s_walk_patched;   /* this walk's last loop is patched out (0x2E7D34, patches.txt slot 41) */
static uint32_t s_tail_end;   /* queue count after this frame's walk tail (the flip's partial fence) */
static volatile uint32_t s_main_r1;   /* (diagnostic) main's r1 at the walk */

/* mode 2: the walk keeps the frame's visibility-list node (44 bytes, 0xD6304) in its own guest stack frame and pushes it
 * on the list at [[0x9A1CA8]]; the submission reads it through that head (0xD6AF0: node+4 = the GCM pending-state
 * object). Main leaves the walk and reuses that stack while pc-rthread still draws, so at the hand-over the node is
 * copied to a block of pc-rthread's own and the head points there; the queued pop 0xD6350 gets the block too. */
static uint32_t s_vnode_block, s_vnode_from, s_vnode_next;
static void vnode_move(const ppu_context* c)
{
    const uint32_t hp = R32(0x009A1CA8u);
    if (hp < 0x10000u || hp >= 0xC0000000u) return;
    const uint32_t node = R32(hp), r1 = (uint32_t)c->gpr[1];
    if (node < r1 - 0x100000u || node >= r1 + 0x10000u) return;   /* not on main's stack (already moved: 2nd view) */
    if (!s_vnode_block) s_vnode_block = (sys_ppu_thread_alloc_stack(0x1000u) - 0x800u) & ~0x3Fu;
    for (uint32_t i = 0; i < 48; i += 4) ppu_lean_st32(s_vnode_block + i, R32(node + i));
    ppu_lean_st32(hp, s_vnode_block);
    s_vnode_from = node;
    s_vnode_next = R32(node + 40u);
    ppu_lean_st32(node + 40u, s_vnode_block);   /* main's inlined pop (head = node+40) leaves the block on the list */
}

static void hook_walk(ppu_context* c, ppu_hook_body body)
{
    rt_fence(c);                     /* (mode 2) the previous frame's render side is done before the walk starts */
    s_overlap_frame = 0;             /* (mode 2) set again by this walk's hand-over; a walk without one is not overlapped */
    s_main_r1 = (uint32_t)c->gpr[1];
    s_vnode_from = 0;
    if (s_mode) rt_wake();           /* the submission comes ~0.6 ms later: the thread spins for it */
    const int prev = t_reg;
    t_reg = REG_WALK;
    const uint64_t t0 = ps3_ft_now();
    const uint32_t world = (uint32_t)c->gpr[3];
    ppu_hook_call(c, body);
    if (s_walk_patched) {             /* main skipped the walk's last loop (patch slot 41): it goes on the queue */
        ppu_patch_set(41, 0);
        s_walk_patched = 0;
        rq_push_native(0xFFFF0001u, world);
        s_tail_end = s_job;
    } else if (s_mode == 2 && s_overlap_frame)
        s_tail_end = s_job;
    s_walk_ns += ps3_ft_now() - t0;
    t_reg = prev;
    s_frames++;
    if (s_mode == 2) {
        if (s_walk_subs != 1) steady_break("a walk with another number of draw submissions", s_walk_subs);
        else s_steady++;
        s_walk_subs = 0;
        s_walk_seen = 1;
    }
}

/* (step 2 probe) the SPU Light Task Kicker's job 1: main waits at 0x350CE0, right after the walk, until its state
 * u32[obj+792] == 4 (obj = the word at 0x9A66F4, the main loop's argument). Is it 4 already when the submission starts /
 * ends? If only after the submission, main's 0x350CE0 depends on it and must be ordered with the render side. */
static volatile uint64_t s_k4_start, s_k4_end, s_k_n;
static inline int kicker_done(void)
{
    const uint32_t o = R32(0x009A66F4u);
    return o >= 0x10000u && o < 0xC0000000u && R32(o + 792u) == 4u;
}

static void hook_submit(ppu_context* c, ppu_hook_body body)
{
    if (s_stats_s > 0 && s_mode != 2) { s_k4_start += kicker_done(); s_k_n++; }
    if (s_census)
        for (int i = 0; i < 4; i++)
            if (R32(k_heads[i])) s_head_entry[i]++;
    const uint64_t t0 = ps3_ft_now();
    if (s_mode == 2 && c->thread_id == 1) {
        rt_fence(c);
        s_walk_subs++;
        /* the walk's first view decides (a steady run); a later view of an overlapped walk is queued behind it */
        s_overlap_frame = gameplay_frame() && (s_walk_subs == 1 ? s_steady >= s_steady_need : s_overlap_frame);
        if (s_overlap_frame) {
            if (!s_rstack_top) {      /* pc-rthread's own context: main's TOC and TLS, its own stack and thread id */
                memcpy(&s_rctx, c, sizeof s_rctx);
                { const char* e = getenv("PS3_PC_RTHREAD_TID"); s_rctx.thread_id = e && *e ? strtoull(e, NULL, 0) : 0x7FFF0F01ull; }
                s_rstack_top = (sys_ppu_thread_alloc_stack(0x100000u) - 0x100u) & ~0xFu;
                ppu_resv_register(&s_rctx);
            }
            {   /* (diagnostic, first frames) the visibility node the submission will read */
                static int nd;
                if (nd < 4) {
                    nd++;
                    const uint32_t hp = R32(0x009A1CA8u), node = hp ? R32(hp) : 0, x = node ? R32(node + 4) : 0;
                    fprintf(stderr, "[rthread] hand-over %d: vis head %08X node %08X r1 %08X node+4 %08X (+96 %08X) node+40 %08X\n", nd, hp, node,
                            (uint32_t)c->gpr[1], x, x ? R32(x + 96) : 0, node ? R32(node + 40) : 0);
                }
            }
            vnode_move(c);
            if (!s_walk_patched && ppu_patch_lifted(41)) { ppu_patch_set(41, 1); s_walk_patched = 1; }
            rq_push(c, body, 0x0047D664u, 1);
            s_handoffs++;
            s_disp_n++;
            return;
        }
        s_sync_frames++;
    }
    if (s_mode == 1) {
        const uint32_t j = rq_push(c, body, 0x0047D664u, 0);
        while (__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) != j) RT_PAUSE();
        s_handoffs++;
    } else {
        const int prev = t_reg;
        t_reg = REG_DISP;
        ppu_hook_call(c, body);
        t_reg = prev;
    }
    s_disp_ns += ps3_ft_now() - t0;
    s_disp_n++;
    if (s_stats_s > 0 && s_mode != 2) s_k4_end += kicker_done();
}

/* mode 2: the frame's other render-side calls go on the queue behind the submission (main loop / walk tail; their
 * results are not used). Only from main, only in an overlapped frame, only from the expected caller. */
static inline int lr_in(const ppu_context* c, uint32_t lo, uint32_t hi) { const uint32_t l = (uint32_t)c->lr; return l > lo && l < hi; }
/* (bisecting) PS3_PC_RTHREAD_QN=<k>: only the first k walk-tail calls (in walk order) are queued */
static int s_qn = 99;
static inline int tail_rank(uint32_t a)
{
    switch (a) {
    case 0x0021B118u: return 1;
    case 0x0047D5E8u: return 2;
    case 0x0048E074u: return 3;
    case 0x000D6350u: return 4;
    case 0x0011F884u: return 5;
    case 0x000419D0u: return 6;
    case 0x002EA404u: return 7;
    case 0x002DAD50u: return 8;
    default: return 0;
    }
}
#define QUEUED_HOOK(name, addr, bit, lo, hi)                                                            \
    static void name(ppu_context* c, ppu_hook_body body)                                             \
    {                                                                                            \
        if (s_mode == 2 && c->thread_id == 1 && s_overlap_frame && lr_in(c, lo, hi)) {             \
            if ((s_qmask & (bit)) && tail_rank(addr) <= s_qn) { rq_push(c, body, addr, 1); c->gpr[3] = 0; return; }               \
            rt_fence(c);                                                                               \
            { const uint64_t q0 = ps3_ft_now(); ppu_hook_call(c, body); it_note((addr) | 0x80000000u, ps3_ft_now() - q0); return; }                                                                               \
        }                                                                                        \
        rt_main_side(c, (addr));                                                                     \
        ppu_hook_call(c, body);                                                                      \
    }
#define RT_WALK 0x002E7BECu, 0x002E82F0u
#define RT_LOOP 0x001EF000u, 0x001EF4D4u
QUEUED_HOOK(hook_q_11F884, 0x0011F884u, 1, 0x002E7BECu, 0x002E82F0u)
QUEUED_HOOK(hook_q_419D0, 0x000419D0u, 1, 0x002E7BECu, 0x002E82F0u)   /* kicks job 216 on the walk's managers */
QUEUED_HOOK(hook_q_21B118, 0x0021B118u, 1, 0x002E7BECu, 0x002E82F0u)  /* per view: flushes the view's draw context 0x482594 */
QUEUED_HOOK(hook_q_47D5E8, 0x0047D5E8u, 1, 0x002E7BECu, 0x002E82F0u)  /* per view: 0xCD35C on the registry view+896 */
QUEUED_HOOK(hook_q_2EA404, 0x002EA404u, 1, 0x002E7BECu, 0x002E82F0u)  /* fade: 0x2FFFD4 */
QUEUED_HOOK(hook_q_2DAD50, 0x002DAD50u, 1, 0x002E7BECu, 0x002E82F0u)  /* aim: -> 0x2D8CB8 particles -> 0x11F884 */
QUEUED_HOOK(hook_q_F1550, 0x000F1550u, 2, 0x001EF000u, 0x001EF4D4u)   /* main loop: vt+0xC over a double-buffered list */
QUEUED_HOOK(hook_q_D6350_, 0x000D6350u, 1, 0x002E7BECu, 0x002E82F0u)
static void hook_q_D6350(ppu_context* c, ppu_hook_body body)
{
    {   /* (diagnostic) */
        static int dd;
        if (dd < 12 && s_mode == 2) {
            dd++;
            const uint32_t hp = R32(0x009A1CA8u);
            fprintf(stderr, "[rthread] D6350 tid %llX lr %08X r3 %08X from %08X block %08X busy %d overlap %d head %08X%s", (unsigned long long)c->thread_id,
                    (uint32_t)c->lr, (uint32_t)c->gpr[3], s_vnode_from, s_vnode_block, rq_busy(), s_overlap_frame, hp ? R32(hp) : 0, "\n");
        }
    }
    if (s_mode == 2 && c->thread_id == 1 && s_vnode_from && (uint32_t)c->gpr[3] == s_vnode_from) {
        c->gpr[3] = s_vnode_block;   /* the node moved at the hand-over (vnode_move) */
        s_vnode_from = 0;
    }
    hook_q_D6350_(c, body);
}
/* 0x48E074 comes right before the walk's (inlined) visibility pop: queued, the real pop follows it on the queue;
 * run on main (not queued), the stack node's next is put back so main's inlined pop restores the list itself */
static void hook_q_48E074(ppu_context* c, ppu_hook_body body)
{
    if (s_mode == 2 && c->thread_id == 1 && s_overlap_frame && lr_in(c, 0x002E7BECu, 0x002E82F0u)) {
        if ((s_qmask & 1) && tail_rank(0x0048E074u) <= s_qn) {
            rq_push(c, body, 0x0048E074u, 1); c->gpr[3] = 0;
            if (s_vnode_from) rq_push_native(0xFFFF0002u, s_vnode_block);
            return;
        }
        rt_fence(c);
        ppu_hook_call(c, body);
        if (s_vnode_from) ppu_lean_st32(s_vnode_from + 40u, s_vnode_next);
        return;
    }
    rt_main_side(c, 0x0048E074u);
    ppu_hook_call(c, body);
}
QUEUED_HOOK(hook_q_CDE2C_, 0x000CDE2Cu, 2, 0x001EF000u, 0x001EF4D4u)
/* (once) the job managers the frame tail resets, to check that pc-rthread's 0xCDE2C (the views' render managers
 * [view+34864]) and main's 0x350CE0 ([0x9AB944]) / 0x38BA78 ([[0x9A6678]]) never reset the same one */
static void hook_q_CDE2C(ppu_context* c, ppu_hook_body body)
{
    static int said;
    if (s_mode == 2 && !said && s_overlap_frame) {
        said = 1;
        const uint32_t w = R32(0x009B1B24u), v0 = w ? R32(w - 15312u) : 0;
        fprintf(stderr, "[rthread] managers reset at the frame's end: main 0x38BA78 %08X, main 0x350CE0 %08X,"
                        " pc-rthread 0xCDE2C view0 %08X\n", R32(R32(0x009A6678u)), R32(0x009AB944u), v0 ? R32(v0 + 34864u) : 0);
    }
    hook_q_CDE2C_(c, body);
}
QUEUED_HOOK(hook_q_DD450_, 0x000DD450u, 4, 0x001EF000u, 0x001EF4D4u)
/* mode 2: the RSX's lag. In the game's own order, end_frame (0x13C21C, in 0xDD450) waits in 0x13ACE8 until the RSX
 * reference register reaches the previous frame's number (u32[end_frame object +64], object = [0x9A1EB0]; the register
 * = u32[[[0x9A35F4]] + 8]) before anything of the next frame runs: the CPU is never more than one frame ahead of the
 * RSX, and the game's per-frame double buffers (effect buffers, frame memory the next frame's update reuses) rely on
 * it. With 0xDD450 on pc-rthread that wait came after main had flipped the effect buffers and run the next frame's
 * phase lists: with the RSX behind (the title / opening at 300+ fps), main overwrote memory the RSX was still reading
 * (floats and fill words in the command stream, job 199 reading a null pointer, then a hang). So main takes the
 * frame number when it queues 0xDD450 and waits for the RSX itself before the effect flip (and the phase lists). */
static uint32_t s_ref_target;
static int s_ref_pending, s_lag_wait = 1;   /* PS3_PC_RTHREAD_LAG=0: no such wait (measuring only: the CPU may run 2 frames ahead) */
static volatile uint64_t s_ref_waits, s_ref_ns;
static inline uint32_t rsx_ref(void)
{
    const uint32_t p = R32(0x009A35F4u), q = (p >= 0x10000u && p < 0xC0000000u) ? R32(p) : 0;
    return q ? R32(q + 8u) : 0;
}
static void rsx_ref_wait(void)
{
    if (!s_ref_pending) return;
    s_ref_pending = 0;
    if ((int32_t)(rsx_ref() - s_ref_target) >= 0) return;
    const uint64_t t0 = ps3_ft_now();
    s_main_at = "the RSX reference (frame lag)";
    while ((int32_t)(rsx_ref() - s_ref_target) < 0) {
        if (!rq_busy() && ps3_ft_now() - t0 > 2000000000ull) break;   /* (never expected) the render side is idle: give up */
        RT_PAUSE();
    }
    s_main_at = "-";
    if (PS3_FT_ON()) ps3_ft_span(PS3_FT_RT_WAIT, 1, 1, s_ref_target, t0, ps3_ft_now());
    s_ref_ns += ps3_ft_now() - t0;
    s_ref_waits++;
}
static void hook_q_DD450(ppu_context* c, ppu_hook_body body)
{
    if (s_mode == 2 && c->thread_id == 1) {
        if (!lr_in(c, RT_LOOP)) steady_break("the end of frame from another caller", (int)(uint32_t)c->lr);
        else if (!s_walk_seen) steady_break("a frame without the walk", 0);
        s_walk_seen = 0;
        if (s_overlap_frame && lr_in(c, RT_LOOP) && (s_qmask & 4)) {
            const uint32_t ef = R32(0x009A1EB0u);
            if (s_lag_wait && ef >= 0x10000u && ef < 0xC0000000u) { s_ref_target = R32(ef + 64u); s_ref_pending = 1; }
        }
    }
    hook_q_DD450_(c, body);
}
/* 0xDD5D4 starts the next frame. Not queued by default (Q bit 8 off, 2026-11-28): main waits here until pc-rthread has
 * run the end of frame (0xCDE2C / 0xF1550 / 0xDD450), then runs it itself, in the game's order (end_frame, then the next
 * frame's start, then its bind / clock / pad / update). Queued (Q=15), pc-rthread's end_frame tail and 0xDD5D4 ran while
 * main ran the next frame's start: with Cole moving, within ~10 s a job 204 on the walk's manager 0xB01E80 read a broken
 * draw range ("[j204] EA fallback ... size 0xF3", job 199 "synthesised stop", "[jobs] FATAL ... the job did not return").
 * With the RSX behind (1080p settings) main waits for the RSX at the flip anyway, so this wait costs ~30 us/frame there.
 * Also: if the next frame will not reach the phase lists' fence (paused / loading), it runs unoverlapped. */
static void hook_q_DD5D4(ppu_context* c, ppu_hook_body body)
{
    if (s_mode == 2 && c->thread_id == 1 && s_overlap_frame && lr_in(c, RT_LOOP)) {
        if ((s_qmask & 8) && gameplay_frame()) { rq_push(c, body, 0x000DD5D4u, 1); c->gpr[3] = 0; return; }
        rt_fence(c);
        s_overlap_frame = 0;
    }
    rt_main_side(c, 0x000DD5D4u);
    ppu_hook_call(c, body);
}
/* the effect buffers' flip (0x2BBDE0, end of frame) and bind (0x2BBE3C, next frame's start): the submission reads
 * their index (0x2BBD24). Bit 32 queues the flip, bit 16 the bind. Not queued, the flip waits only for the submission
 * and the walk tail (s_tail_end), not for 0xCDE2C / 0xDD450, and runs on main; the bind then runs on main at once. */
static int s_flip_main;
/* (night 2026-12-01, the New Marais lip-sync report) PS3_GCLOCK_CARRY (default 1): the game's frame clock
 * (func_00089610, the clock at 0xA2C500, see work/port/game_clock.c) clamps each frame's dt to 1/30 s (1/15 with the
 * flag at 0xA7F556) and drops the rest: every slow frame puts the world -- a cutscene's animation -- behind the
 * voice, which plays in real time (each line from its own .ogg). Here, at the end of main's frame (0x2BBDE0, main
 * thread), the time the clamp dropped is owed and the next ticks get it back: the clock's last-tick timebase
 * (+0xE0) is moved back by what is owed, at most one real frame's worth a frame (the world runs at most 2x until it
 * has caught up), each tick still clamped by the game. Over 0.25 s owed (a load, a pause) is dropped as the game
 * does. 0 = the game's own clock. */
static int s_carry;
static uint64_t s_carry_prev;
static double s_carry_debt, s_carry_total;
static unsigned s_carry_drops, s_carry_frames;
static int s_bench_frame;                        /* this frame's length is the benchmark's */
static void gclock_carry(void)
{
    if (s_bench_frame) { s_carry_prev = 0; s_carry_debt = 0.0; return; }
    const uint32_t C = 0x00A2C500u;
    const uint64_t cur = ((uint64_t)R32(C + 0xE0u) << 32) | R32(C + 0xE4u);
    if (!s_carry_prev || cur <= s_carry_prev) { if (cur != s_carry_prev) s_carry_debt = 0.0; s_carry_prev = cur; return; }
    const double f = 79800000.0;                     /* the rate sys_time_get_timebase_frequency gives the game */
    const double real = (double)(cur - s_carry_prev) / f;
    const uint32_t u = R32(C); float used; memcpy(&used, &u, 4);
    s_carry_prev = cur;
    if (real > 0.5 || !(used >= 0.0f)) { s_carry_debt = 0.0; return; }
    if ((double)used > real) s_carry_total += (double)used - real;   /* given back by this tick */
    s_carry_debt += real - (double)used;
    if (s_carry_debt < 0.0) s_carry_debt = 0.0;
    if (s_carry_debt > 0.25) { s_carry_drops++; s_carry_debt = 0.0; return; }
    const double apply = s_carry_debt < real ? s_carry_debt : real;
    if (++s_carry_frames % 4096u == 0)
        fprintf(stderr, "[gclock] carry: %.1f ms of clamped time given back so far, %.1f ms owed now, %u long stalls dropped\n",
                s_carry_total * 1e3, s_carry_debt * 1e3, s_carry_drops);
    if (apply < 0.0002) return;
    const uint64_t nv = cur - (uint64_t)(apply * f);
    uint8_t* p = vm_base + C + 0xE0u;
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(nv >> (56 - 8 * i));
}
/* PS3_PC_FRAMECLOCK (default 1): the start of a frame, right before the game's clock tick 0x89610 (nothing runs between the
 * effect bind 0x2BBE3C and it).
 *   - The wait for the beat (a cap, C4's sleep: cellPad.c pad_front_pace) is here, not at the pad read behind the tick. Behind
 *     it a frame's length was the beat plus this frame's build time minus the last one's, while the pictures keep the beat:
 *     the camera and everything that moves went uneven ways in equal times (judder at a cap that is held).
 *   - The clock is given the length inf2_frameclock.h makes of the calls, by moving its last stamp (+0xE0).
 *   - What the game's clamp cut is given back in scenes only, at a quarter more speed (PS3_GCLOCK_CARRY; gclock_carry gave it
 *     back in play too, at double speed).
 * The stepped clock (PS3_TB_FRAMESTEP_US) is left alone, and a frame of the benchmark's is its own (pc_bench_frame_start). 0 = the
 * pad read waits, the game measures, gclock_carry gives back. */
unsigned long long ps3_ms_now(void);
void ps3_pace_frame_start(void);                  /* cellPad.c */
void ps3_pace_beat(double s);
static int s_fc_on;
static void frame_start(void)
{
    static fclk f;
    static uint64_t given;                        /* the stamp we left */
    static unsigned n;
    static double raw0, had0, raw_sum, had_sum;
    enum { C = 0x00A2C500 };
    if (s_fc_on) ps3_pace_frame_start();
    ps3_pace_beat(pc_bench_beat());
    s_bench_frame = pc_bench_frame_start(ppu_timebase_now());
    if (s_bench_frame || !s_fc_on) { f.run = 0; given = 0; return; }
    const uint64_t stamp = ((uint64_t)R32(C + 0xE0u) << 32) | R32(C + 0xE4u);
    if (!stamp || ppu_timebase_framestep_us()) { f.run = 0; given = 0; return; }
    const uint32_t u = R32(C); float used; memcpy(&used, &u, 4);
    const int scene = s_carry > 0 && ps3_title_view_gameplay(ps3_ms_now()) != 1;
    if (given && stamp == given) f.run = 0;       /* our last length was never taken: another loop */
    fclk_used(&f, (double)used, scene);
    const double hz = 79800000.0, last = f.t;
    const uint64_t tb = ppu_timebase_now();
    const double want = fclk_step(&f, (double)tb / hz, scene);
    given = 0;
    if (!(want >= 0.0 && want < 1.0)) { raw0 = 0.0; return; }
    given = tb - (uint64_t)(want * hz);
    for (int i = 0; i < 8; i++) vm_base[C + 0xE0u + i] = (uint8_t)(given >> (56 - 8 * i));
    const double raw = f.t - last;                /* the log: how much a frame's length differs from the one before it */
    if (raw0 > 0.0) { raw_sum += raw > raw0 ? raw - raw0 : raw0 - raw; had_sum += want > had0 ? want - had0 : had0 - want; }
    raw0 = raw; had0 = want;
    if (++n % 8192u == 0) {
        fprintf(stderr, "[frameclock] from frame to frame the length changes by %.0f us as measured, %.0f us as given (usual length %.2f ms)\n",
                raw_sum * 1e6 / 8192.0, had_sum * 1e6 / 8192.0, f.est * 1e3);
        raw_sum = had_sum = 0.0;
    }
}
/* (freeze-events) PS3_SLOWFRAME: main's waits for the render thread, ns (ps3_slowframe.c) */
uint64_t inf2_rthread_main_wait_ns(void) { return s_fence_ns + s_ref_ns; }
static void hook_q_2BBDE0(ppu_context* c, ppu_hook_body body)
{
    if (c->thread_id == 1 && lr_in(c, 0x001EF000u, 0x001EF4D4u)) ps3_sf_main_frame();   /* (freeze-events) main's frame mark */
    if (s_carry > 0 && !s_fc_on && c->thread_id == 1 && lr_in(c, 0x001EF000u, 0x001EF4D4u)) gclock_carry();
    if (__builtin_expect(g_pc_debug_time | g_pc_debug_time_now, 0) && c->thread_id == 1 && lr_in(c, 0x001EF000u, 0x001EF4D4u)) inf2_debug_time_frame();   /* [debug] F4: the game's time */
    if (s_mode == 2 && c->thread_id == 1 && s_overlap_frame && lr_in(c, 0x001EF000u, 0x001EF4D4u)) {
        if (s_qmask & 32) { rq_push(c, body, 0x002BBDE0u, 1); c->gpr[3] = 0; return; }
        const uint64_t q0 = ps3_ft_now();
        if (PS3_FT_ON()) ps3_ft_span(PS3_FT_MAIN_LOOP, 1, 0, 0, q0, q0);
        while ((int32_t)(__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) - s_tail_end) < 0) RT_PAUSE();
        s_fence_ns += ps3_ft_now() - q0;
        rsx_ref_wait();
        ppu_hook_call(c, body);
        s_flip_main = 1;
        return;
    }
    rt_main_side(c, 0x002BBDE0u);
    ppu_hook_call(c, body);
}
static void hook_q_2BBE3C(ppu_context* c, ppu_hook_body body)
{
    if (s_mode == 2 && c->thread_id == 1 && s_overlap_frame && lr_in(c, 0x001EF000u, 0x001EF4D4u)) {
        if (s_flip_main) { s_flip_main = 0; ppu_hook_call(c, body); return; }
        if (s_qmask & 16) { rq_push(c, body, 0x002BBE3Cu, 1); c->gpr[3] = 0; return; }
        rt_fence(c);
    }
    rt_main_side(c, 0x002BBE3Cu);
    ppu_hook_call(c, body);
}
static void hook_frame_start(ppu_context* c, ppu_hook_body body)
{
    const int loop = c->thread_id == 1 && lr_in(c, 0x001EF000u, 0x001EF4D4u);
    hook_q_2BBE3C(c, body);
    if (loop) frame_start();
}

/* mode 2: the fence before the phase lists (their 0x31F3D8 writes character transforms the submission reads).
 * PS3_PC_RTHREAD_FENCE=tick (M7 v2, design doc 6.11): the phase lists' writes the render side reads are all read by the
 * submission and the walk tail (0x31F3D8 -> 0x31E444, 0x1BB708 -> 0xE9800, 0x2B2378 -> 0xEDDD0, 0x298FF4 over
 * 0x34FFE0's blocks); against 0xCDE2C / 0xF1550 / 0xDD450 / 0xDD5D4 only end_frame's 0x13AC88 / 0x13AC34 mailbox (made
 * for two threads: lwsync + sync). So main waits here only for the queue up to the walk tail (s_tail_end), the rest of
 * the queue overlaps the phase lists, and the full fence (with the deferred frees) is the world tick's. */
static void hook_fence_46B7EC(ppu_context* c, ppu_hook_body body)
{
    if (c->thread_id == 1) {
        if (s_fence_tick && s_mode == 2) {
            if ((int32_t)(__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) - s_tail_end) < 0) {
                const uint64_t q0 = ps3_ft_now();
                s_main_at = "the phase lists' partial fence";
                while ((int32_t)(__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) - s_tail_end) < 0) RT_PAUSE();
                s_main_at = "-";
                if (PS3_FT_ON()) ps3_ft_span(PS3_FT_RT_WAIT, 1, 3, 0, q0, ps3_ft_now());
                s_pf_ns += ps3_ft_now() - q0;
                s_pf_waits++;
            }
            rsx_ref_wait();
        } else
            rt_fence(c);
    }
    ppu_hook_call(c, body);
}

/* mode 2: one lock around the job-ring calls of main and pc-rthread (the submission kicks on main's manager 0xB01D00
 * now and then: 0x38ACAC has no lock of its own). Recursive: 0x38B644 can reach 0x38ACAC through its flush. */
static PPU_THREAD_LOCAL int t_ring_depth;
static volatile uint64_t s_rt_kicks_upd;   /* (stats) pc-rthread's ring calls on the update's manager [[0x9A6678]] */
/* (diagnostic, mode 2) the job-manager calls of the two threads while both run: the first time each (thread, call,
 * manager, caller) is seen -- pc-rthread always, main only while the queue runs */
static uint64_t s_rd_key[96];
static int s_rd_n;
static void ring_diag(const ppu_context* c, uint32_t fn)
{
    const int rt = c == &s_rctx;
    if (!rt && !(c->thread_id == 1 && rq_busy())) return;
    const uint32_t m = (uint32_t)c->gpr[3], lr = (uint32_t)c->lr;
    const uint64_t k = ((uint64_t)(rt ? 1u : 0u) << 63) | ((uint64_t)(fn & 0xFFFFFu) << 40) | ((uint64_t)(m & 0xFFFFFFu) << 16) ^ (lr & 0xFFFFFFu);
    for (int i = 0; i < s_rd_n; i++) if (s_rd_key[i] == k) return;
    if (s_rd_n >= 96) return;
    s_rd_key[s_rd_n++] = k;
    fprintf(stderr, "[rthread] ring %s %08X r3 %08X r4 %08X lr %08X | queue item %08X (%s), main at %s\n", rt ? "pc-rthread" : "main", fn, m,
            (uint32_t)c->gpr[4], lr, s_q[s_done % RQ_N].fn, rq_busy() ? "running" : "idle", s_main_at);
}
static void hook_ring_locked(ppu_context* c, ppu_hook_body body);
static void hook_ring_alloc_l(ppu_context* c, ppu_hook_body body) { if (s_rdiag) ring_diag(c, 0x38ACACu); hook_ring_locked(c, body); }
static void hook_ring_push_l(ppu_context* c, ppu_hook_body body) { if (s_rdiag) ring_diag(c, 0x38B644u); hook_ring_locked(c, body); }
static void hook_ring_locked(ppu_context* c, ppu_hook_body body)
{
    const int mine = c->thread_id == 1 || c == &s_rctx;
    if (c == &s_rctx) {
        const uint32_t pm = R32(0x009A6678u), m = (pm >= 0x10000u && pm < 0xC0000000u) ? R32(pm) : 0;
        if (m && ((uint32_t)c->gpr[3] == m || (uint32_t)c->gpr[4] == m)) s_rt_kicks_upd++;
    }
    if (mine && t_ring_depth++ == 0)
        while (__atomic_exchange_n(&s_ring_lock, 1, __ATOMIC_ACQUIRE)) RT_PAUSE();
    ppu_hook_call(c, body);
    if (mine && --t_ring_depth == 0) __atomic_store_n(&s_ring_lock, 0, __ATOMIC_RELEASE);
}

/* mode 2: 0x38BA78 ring_buffer_reset(r3 manager) from the main loop right after the walk, on the update's job manager
 * [[0x9A6678]] (0xB01D00): it waits for the fences of the jobs already pushed, then empties the manager's descriptor
 * arena. The submission and the walk tail kick jobs on that manager too (few at m08, many in the title / opening). A
 * descriptor that pc-rthread has allocated but not pushed yet when main empties the arena is overwritten by the
 * next frame's kicks: jobs with null addresses (job 199 "REJECTED malformed transfer ea=0"), the command stream
 * overwritten with floats, then a hang. So main's reset waits until the queue has run the submission and the walk
 * tail (s_tail_end), as in the game's own order. */
static volatile uint64_t s_rr_waits, s_rr_ns;
static void hook_ring_reset(ppu_context* c, ppu_hook_body body)
{
    if (s_rdiag) ring_diag(c, 0x38BA78u);
    if (s_mode == 2 && c->thread_id == 1 && (int32_t)(__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) - s_tail_end) < 0) {
        const uint64_t q0 = ps3_ft_now();
        s_main_at = "the job-ring reset 0x38BA78";
        while ((int32_t)(__atomic_load_n(&s_done, __ATOMIC_ACQUIRE) - s_tail_end) < 0) RT_PAUSE();
        s_main_at = "-";
        if (PS3_FT_ON()) ps3_ft_span(PS3_FT_RT_WAIT, 1, 2, 0, q0, ps3_ft_now());
        s_rr_ns += ps3_ft_now() - q0;
        s_rr_waits++;
    }
    ppu_hook_call(c, body);
}

/* ---- the lines ---- */
static int kt_line(char* o, int cap, const char* nm, const ktab* t, const uint64_t* last, double fr)
{
    int w = snprintf(o, cap, " | %s", nm);
    for (int i = 0; i < KT_N && w < cap; i++) {
        const uint32_t k = t->key[i];
        if (!k) break;
        const uint64_t* p = last + i * REG_N;
        uint64_t d[REG_N], tot = 0;
        for (int r = 0; r < REG_N; r++) { d[r] = t->n[i][r] - p[r]; tot += d[r]; }
        if (!tot) continue;
        w += snprintf(o + w, cap - w, " %08X %.1f|%.1f|%.1f|%.1f", k, d[0] / fr, d[1] / fr, d[2] / fr, d[3] / fr);
    }
    return w;
}
static void kt_snap(const ktab* t, uint64_t* last)
{
    for (int i = 0; i < KT_N; i++)
        for (int r = 0; r < REG_N; r++) last[i * REG_N + r] = t->n[i][r];
}

static void stats_loop(void)
{
    uint64_t lf = 0, lw = 0, ld = 0, ldn = 0, lb = 0, lh = 0;
    static uint64_t lfa[KT_N * REG_N], lri[KT_N * REG_N], ljo[KT_N * REG_N], lhe[KT_N * REG_N];
    uint64_t lhb[4] = { 0 }, lhe4[4] = { 0 }, lhs = 0;
    for (;;) {
#ifdef _WIN32
        Sleep((DWORD)s_stats_s * 1000u);
#else
        sleep((unsigned)s_stats_s);
#endif
        if (s_mode == 2 && s_frames == lf && lf > 0 && s_main_r1) {   /* (diagnostic) main stopped: return addresses below its r1 */
            char bb[1600];
            int oo = snprintf(bb, sizeof bb, "[rthread] MAIN STOPPED (no walk for a stats period, queue %s): code words on main's guest"
                              " stack below r1 %08X (deepest first):", rq_busy() ? "busy" : "empty", s_main_r1);
            for (uint32_t a2 = s_main_r1 - 0x8000u; a2 < s_main_r1 && oo < (int)sizeof bb - 12; a2 += 4) {
                const uint32_t w = R32(a2);
                if (w >= 0x10000u && w < 0x742E18u && ((R32(w - 4) & 0xFC000003u) == 0x48000001u || R32(w - 4) == 0x4E800421u))
                    oo += snprintf(bb + oo, sizeof bb - oo, " %X", w);
            }
            fprintf(stderr, "%s\n", bb);
        }
        {   /* (diagnostic) a queue that has not moved since the last line */
            static uint32_t last_done = 0xFFFFFFFFu;
            if (s_mode == 2 && rq_busy() && s_done == last_done) rt_stuck_report("no progress for a stats period");
            last_done = s_done;
        }
        const uint64_t f = s_frames - lf;
        const double fr = f ? (double)f : 1.0;
        const uint64_t dn = s_disp_n - ldn, hn = s_handoffs - lh;
        char line[2048];
        int o = snprintf(line, sizeof line, "[rthread] %llu frames: walk %.0f us/frame, draw submission %.0f us/frame (%llu calls)",
                         (unsigned long long)f, (s_walk_ns - lw) / 1e3 / fr, (s_disp_ns - ld) / 1e3 / fr,
                         (unsigned long long)dn);
        if (s_mode == 1)
            o += snprintf(line + o, sizeof line - o, "; on pc-rthread: body %.0f us/frame, main waits %.1f us more per hand-over",
                          (s_body_ns - lb) / 1e3 / fr, hn ? ((double)(s_disp_ns - ld) - (double)(s_body_ns - lb)) / 1e3 / (double)hn : 0.0);
        if (s_mode == 2) {
            static uint64_t lq, lfw, lfn, ldf, lsy, lpw, lpn;
            o += snprintf(line + o, sizeof line - o, "; OVERLAP: submission body %.0f us/frame on pc-rthread, %.1f queued calls/frame,"
                          " main waited at a fence in %llu frames for %.1f us/frame, %.1f frees deferred/frame, %llu frames not overlapped",
                          (s_body_ns - lb) / 1e3 / fr, (double)(s_q_items - lq) / fr, (unsigned long long)(s_fence_waits - lfw),
                          (s_fence_ns - lfn) / 1e3 / fr, (double)(s_frees_deferred - ldf) / fr, (unsigned long long)(s_sync_frames - lsy));
            {
                static uint64_t lrw, lrn, lun;
                o += snprintf(line + o, sizeof line - o, "; main waited for the RSX (frame lag) in %llu frames for %.1f us/frame; steady-run breaks %llu",
                              (unsigned long long)(s_ref_waits - lrw), (s_ref_ns - lrn) / 1e3 / fr, (unsigned long long)(s_unsteady - lun));
                lrw = s_ref_waits; lrn = s_ref_ns; lun = s_unsteady;
                static uint64_t lrr, lrrn, lku;
                o += snprintf(line + o, sizeof line - o, "; job-ring reset waited for the walk's part in %llu frames for %.1f us/frame; pc-rthread ring calls on the update's manager %.2f/frame",
                              (unsigned long long)(s_rr_waits - lrr), (s_rr_ns - lrrn) / 1e3 / fr, (double)(s_rt_kicks_upd - lku) / fr);
                lrr = s_rr_waits; lrrn = s_rr_ns; lku = s_rt_kicks_upd;
            }
            if (s_fence_tick)
                o += snprintf(line + o, sizeof line - o, "; fence=tick: phase lists waited for the walk's part in %llu frames for %.1f us/frame",
                              (unsigned long long)(s_pf_waits - lpw), (s_pf_ns - lpn) / 1e3 / fr);
            lpw = s_pf_waits; lpn = s_pf_ns;
            {
                static uint64_t lit[16];
                o += snprintf(line + o, sizeof line - o, "; render side us/frame:");
                for (int i = 0; i < 16 && s_it_fn[i] && o < (int)sizeof line - 24; i++) {
                    o += snprintf(line + o, sizeof line - o, " %X %.0f", s_it_fn[i], (s_it_ns[i] - lit[i]) / 1e3 / fr);
                    lit[i] = s_it_ns[i];
                }
            }
            lq = s_q_items; lfw = s_fence_waits; lfn = s_fence_ns; ldf = s_frees_deferred; lsy = s_sync_frames;
        }
        {
            static uint64_t lks, lke, lkn;
            const uint64_t kn = s_k_n - lkn;
            if (kn && o < (int)sizeof line)
                o += snprintf(line + o, sizeof line - o, "; light kicker job 1 done (state 4) at the submission's start %.0f%%,"
                              " at its end %.0f%%", 100.0 * (double)(s_k4_start - lks) / (double)kn,
                              100.0 * (double)(s_k4_end - lke) / (double)kn);
            lks = s_k4_start; lke = s_k4_end; lkn = s_k_n;
        }
        fprintf(stderr, "%s\n", line);
        if (s_census) {
            o = snprintf(line, sizeof line, "[rthread] census per frame (submission|rest of walk|rest of main|other threads)");
            o += kt_line(line + o, (int)sizeof line - o, "falloc", &s_falloc, lfa, fr);
            if (o < (int)sizeof line) o += kt_line(line + o, (int)sizeof line - o, "ring", &s_ring, lri, fr);
            if (o < (int)sizeof line) o += kt_line(line + o, (int)sizeof line - o, "jobs", &s_jobs, ljo, fr);
            if (o < (int)sizeof line) o += kt_line(line + o, (int)sizeof line - o, "heap", &s_heap, lhe, fr);
            if (o < (int)sizeof line) {
                const uint64_t hs = s_head_samples - lhs;
                o += snprintf(line + o, sizeof line - o, " | heads busy in the submission (of %llu samples):",
                              (unsigned long long)hs);
                for (int i = 0; i < 4 && o < (int)sizeof line; i++)
                    o += snprintf(line + o, sizeof line - o, " %X %llu (at entry %llu)", k_heads[i],
                                  (unsigned long long)(s_head_busy[i] - lhb[i]), (unsigned long long)(s_head_entry[i] - lhe4[i]));
            }
            fprintf(stderr, "%s\n", line);
            kt_snap(&s_falloc, lfa); kt_snap(&s_ring, lri); kt_snap(&s_jobs, ljo); kt_snap(&s_heap, lhe);
            for (int i = 0; i < 4; i++) { lhb[i] = s_head_busy[i]; lhe4[i] = s_head_entry[i]; }
            lhs = s_head_samples;
        }
        lf = s_frames; lw = s_walk_ns; ld = s_disp_ns; ldn = s_disp_n; lb = s_body_ns; lh = s_handoffs;
    }
}
#ifdef _WIN32
static DWORD WINAPI stats_main(LPVOID a) { (void)a; stats_loop(); return 0; }
#else
static void* stats_main(void* a) { (void)a; stats_loop(); return NULL; }
#endif

static int env_int(const char* n, int d)
{
    const char* e = getenv(n);
    return e && *e ? atoi(e) : d;
}

void inf2_rthread_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    s_mode = env_int("PS3_PC_RTHREAD", 0);
    if (s_mode < 0 || s_mode > 2) s_mode = 0;
    s_carry = env_int("PS3_GCLOCK_CARRY", 1);
    /* mode 2 sets it below; (freeze-events) also the slow-frame record's frame mark (PS3_SLOWFRAME, default on) */
    if (s_mode != 2) { const char* sf = getenv("PS3_SLOWFRAME"); if (s_carry > 0 || !(sf && sf[0] == '0')) ppu_hook_set(0x002BBDE0u, hook_q_2BBDE0); }
    s_fc_on = env_int("PS3_PC_FRAMECLOCK", 1) != 0 && ppu_hook_exists(0x002BBE3Cu);
    ppu_hook_set(0x002BBE3Cu, hook_frame_start);     /* (the benchmark's clock needs it with the switch off too) */
    pc_switch_add("PS3_PC_FRAMECLOCK", "Frame", "a frame's length follows the beat the pictures are shown at", s_fc_on, NULL);
    fprintf(stderr, "[frameclock] PS3_PC_FRAMECLOCK=%d: %s\n", s_fc_on,
            s_fc_on ? "the wait for the beat comes before the game's clock, and its frame length is evened" : "the game measures its frames itself, the wait comes behind it");
    fprintf(stderr, "[gclock] PS3_GCLOCK_CARRY=%d: %s\n", s_carry,
            s_carry <= 0 ? "the game's own clock" : s_fc_on ? "in scenes, time the game's clamp cuts is given back at a quarter more speed"
                                                            : "time the game's 1/30 s clamp drops is given back on the next frames");
    s_steady_need = env_int("PS3_PC_RTHREAD_STEADY", 60);
    s_lag_wait = env_int("PS3_PC_RTHREAD_LAG", 1) != 0;
    s_rdiag = env_int("PS3_PC_RTHREAD_RINGDIAG", 0);
    s_qmask = env_int("PS3_PC_RTHREAD_Q", 7); s_qn = env_int("PS3_PC_RTHREAD_QN", 99);   /* 7: clean while Cole moves (see hook_q_DD5D4) */
    { const char* e = getenv("PS3_PC_RTHREAD_FENCE"); s_fence_tick = e && !strcmp(e, "tick"); }   /* default "phase" (v1) */
    s_census = s_mode != 2 && env_int("PS3_PC_RTHREAD_CENSUS", 0) == 1;   /* (mode 2 owns the ring and free slots) */
    s_stats_s = env_int("PS3_PC_RTHREAD_S", (s_mode || s_census) ? 5 : 0);
    { const int us = env_int("PS3_PC_RTHREAD_SPIN", 4000); s_spin_ns = (uint64_t)(us < 0 ? 0 : us) * 1000u; }
    /* (a lift without the [rthread] slots: the hooks below are kept for slots that never come, nothing runs) */
    if ((s_mode || s_census) && !(ppu_hook_exists(0x002E7BECu) && ppu_hook_exists(0x0047D664u)))
        fprintf(stderr, "[rthread] no hook slots at 0x2E7BEC / 0x47D664 yet (cheats/hooks.txt [rthread]; a lift without"
                        " them runs none of this)\n");
    if (s_mode) {
#ifdef _WIN32
        s_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE h = CreateThread(NULL, 256u * 1024 * 1024, rt_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!h) { fprintf(stderr, "[rthread] cannot start the render thread: off\n"); s_mode = 0; }
        else CloseHandle(h);
#else
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256u * 1024 * 1024);
        pthread_t t;
        if (pthread_create(&t, &at, rt_main, NULL) != 0) { fprintf(stderr, "[rthread] cannot start the render thread: off\n"); s_mode = 0; }
        else pthread_detach(t);
        pthread_attr_destroy(&at);
#endif
    }
    s_under[0] = ppu_hook_get(0x004CF5A4u); s_under[1] = ppu_hook_get(0x004CF884u);
    s_under[2] = ppu_hook_get(0x00632160u); s_under[3] = ppu_hook_get(0x0063132Cu);
    if (s_mode || s_census || s_stats_s > 0) {
        ppu_hook_set(0x002E7BECu, hook_walk);
        ppu_hook_set(0x0047D664u, hook_submit);
    }
    if (s_mode == 2) {
        ppu_hook_set(0x0011F884u, hook_q_11F884);
        ppu_hook_set(0x000419D0u, hook_q_419D0);
        ppu_hook_set(0x0021B118u, hook_q_21B118);
        ppu_hook_set(0x0047D5E8u, hook_q_47D5E8);
        ppu_hook_set(0x002EA404u, hook_q_2EA404);
        ppu_hook_set(0x002DAD50u, hook_q_2DAD50);
        ppu_hook_set(0x000F1550u, hook_q_F1550);
        ppu_hook_set(0x000D6350u, hook_q_D6350);
        ppu_hook_set(0x0048E074u, hook_q_48E074);
        ppu_hook_set(0x000CDE2Cu, hook_q_CDE2C);
        ppu_hook_set(0x000DD450u, hook_q_DD450);
        ppu_hook_set(0x002BBDE0u, hook_q_2BBDE0);
        ppu_hook_set(0x000DD5D4u, hook_q_DD5D4);
        /* (0x2BBE3C: hook_frame_start, set above, calls hook_q_2BBE3C) */
        ppu_hook_set(0x0046B7ECu, hook_fence_46B7EC);
        ppu_hook_set(0x0038BA78u, hook_ring_reset);
        ppu_hook_set(0x0063132Cu, hook_free_defer);
        ppu_hook_set(0x0038ACACu, hook_ring_alloc_l);
        ppu_hook_set(0x0038B644u, hook_ring_push_l);
    }
    if (s_census) {
        ppu_hook_set(0x004CF5A4u, hook_falloc_push);
        ppu_hook_set(0x004CF884u, hook_falloc_pop);
        ppu_hook_set(0x0038ACACu, hook_ring_alloc);
        ppu_hook_set(0x0038B644u, hook_job_push);
        ppu_hook_set(0x00632160u, hook_malloc);
        ppu_hook_set(0x0063132Cu, hook_free);
    }
    fprintf(stderr, "[rthread] M7 render thread: draw submission 0x47D664 %s, census %s, lines every %ds"
                    " (PS3_PC_RTHREAD / _CENSUS / _S)\n",
            s_mode == 2 ? (s_fence_tick ? "on pc-rthread, OVERLAPPED with the next frame's update (fence=tick: the walk's part at 0x46B7EC, all at the world tick, the walk)"
                                              : "on pc-rthread, OVERLAPPED with the next frame's update (fences at 0x46B7EC, the world tick, the walk)")
                        : s_mode == 1 ? "on pc-rthread (main waits)" : "on main", s_census ? "on" : "off", s_stats_s);
    if (s_stats_s > 0) {
#ifdef _WIN32
        CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
#else
        pthread_t t;
        if (pthread_create(&t, NULL, stats_main, NULL) == 0) pthread_detach(t);
#endif
    }
}
