/*
 * inf2_sys5.c -- (native/sys5, S5 of work/maps/main-thread-systems-plan.md) end_frame's wait for the RSX as PC code.
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * 0x13ACE8 wait_for_frame_slot(r3 the render state, r4 the reference to reach), its only call site 0x13C280 in end_frame
 * 0x13C21C: until the RSX's reference word ([[0x9A35F4]] + 8, CellGcmControl.ref) has reached r4 (a signed difference),
 * usleep(5) through the lv2 system call 141 and read it again. On the PS3 the PPU had its core to itself; here every
 * one of those polls went through the lv2 dispatcher and sys_timer_usleep (the "lv2 syscall" and "cellGcm reference
 * sleeps" imitation of the main thread's profile: flight 1.4% of main sits in it).
 *
 * Here (PS3_PC_FRAMEWAIT, default on; the module's kGroups row 60 has the same name and default): the same wait in PC
 * code, with what each poll did kept and the lv2 layer gone:
 *   - the reference already reached: return at once (no call at all; the game made none either);
 *   - each poll: what lv2_syscall did for a sleep: ppu_gcm_pump (the pending vblank / flip handlers run here: the flip
 *     handler writes the next FIFO put, the wait cannot end without it) and cellGcm_ref_on_sleep (a lean lift: publish
 *     a fence the pacing held back, kick the draw engine when it has work); the input pacing's note (cellPad.c C4 sees the wait's start and end as before),
 *     and the main-wait hook (wws_runner.c PS3_MAIN_WAIT: sleep on the RSX's event after its spin);
 *   - otherwise up to 5 us of waiting, as usleep(5) did (Windows: PAUSE, or a yield on a CPU without two threads a
 *     core, PS3_USLEEP_WAIT's choice; Linux: nanosleep as before), but the reference is read every few hundred
 *     nanoseconds and the wait ends when it is reached: never later than the game's poll, often earlier.
 * Same condition, same order, same game state; no input latency added (the wait ends no later than before).
 * PS3_USLEEP_WAIT=sleep[:us] (an A/B setting) keeps the game's own polls. WAITSTAT's timing of this wait (wws_runner.c,
 * "RSX ref 13ACE8") is replaced by this hook's counts: "[sys5] frame wait" every 30 s and at exit; so are the lv2 layer's
 * records of these sleeps (PS3_FTRACE usleep spans, PS3_SLOWFRAME's syscall times, the in-syscall marker).
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <sched.h>
#endif

void inf2_sys5_install(void);

extern uint8_t* vm_base;
extern int (*volatile g_ps3_usleep_hook)(ppu_context* ctx, uint64_t usec);   /* runtime/syscalls/sys_timer.c */
typedef void (*ps3_usleep_note_fn)(unsigned lr, unsigned long long usec);
extern ps3_usleep_note_fn g_ps3_usleep_note;                                  /* (input-c4) cellPad.c */
void cellGcm_ref_on_sleep(void);                                              /* libs/video/cellGcmSys.c */
void ppu_gcm_pump(void);                                                      /* libs/video/cellGcmSys.c: pending vblank / flip / user handlers */
int ppu_lean_flags(void);                                                     /* runtime/ppu/ppu_loader.cpp */
int ps3_host_cpus(void);
int ps3_host_cores(void);

#define S5_WAIT_FN   0x0013ACE8u
#define S5_WAIT_LR   0x0013C280u   /* its only call site's return: the poll's lr as sys_timer_usleep saw it */
#define S5_CTRL_AT   0x009A35F4u   /* -> -> CellGcmControl {put, get, ref} (lwz r28,-0x7FF4(0x9AB5E8)) */

typedef uint32_t __attribute__((aligned(1))) s5_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const s5_u32u*)(vm_base + ea)); }
static inline int guest_ptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }
/* the reference behind the target: the game's own test (lwz, lwz, subf, cmpwi < 0), read again each time */
static inline int behind(uint32_t target)
{
    const uint32_t ctl = R32(R32(S5_CTRL_AT));
    return (int32_t)(R32(ctl + 8u) - target) < 0;
}

static int s_on, s_yield;
static volatile uint64_t s_waits, s_ready, s_polls, s_slept, s_ns;

static uint64_t s5_now_ns(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER n;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (uint64_t)((double)n.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

static void report(int final)
{
    static uint64_t last;
    const uint64_t now = s5_now_ns();
    if (!final && now - last < 30000000000ull) return;
    last = now;
    if (!s_waits) return;
    fprintf(stderr, "[sys5] frame wait (PS3_PC_FRAMEWAIT): %llu waits, %llu found the RSX there already, %llu polls (no lv2 call), %llu slept on the RSX's event, %.1f ms waited\n",
            (unsigned long long)s_waits, (unsigned long long)s_ready, (unsigned long long)s_polls, (unsigned long long)s_slept, (double)s_ns / 1e6);
}
static void at_exit(void) { report(1); }

/* one of the game's usleep(5) polls, without lv2: false = the reference was reached during it */
static void poll_once(ppu_context* ctx, uint32_t target)
{
    ppu_gcm_pump();                                              /* (lv2_syscall 141: the flip handler writes the next FIFO put; without it the wait never ends) */
    if (ppu_lean_flags() & 1) cellGcm_ref_on_sleep();
    { const ps3_usleep_note_fn note = g_ps3_usleep_note; if (note) note(S5_WAIT_LR, 5); }
    { int (*const h)(ppu_context*, uint64_t) = g_ps3_usleep_hook;
      if (h && h(ctx, 5)) { s_slept++; return; } }
#ifdef _WIN32
    static LARGE_INTEGER f;
    static __declspec(thread) LONGLONG t_next_yield;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t0, t;
    QueryPerformanceCounter(&t0);
    const LONGLONG end = t0.QuadPart + f.QuadPart / 200000;                 /* 5 us */
    const LONGLONG y64 = f.QuadPart / 15625;                                /* 64 us */
    if (t0.QuadPart - t_next_yield > y64) t_next_yield = t0.QuadPart + y64; /* (a new run of polls) */
    for (;;) {
        if (s_yield) SwitchToThread();
        else for (int i = 0; i < 16; i++) _mm_pause();
        if (!behind(target)) return;
        QueryPerformanceCounter(&t);
        if (!s_yield && t.QuadPart >= t_next_yield) { SwitchToThread(); t_next_yield = t.QuadPart + y64; }
        if (t.QuadPart >= end) return;
    }
#else
    (void)target;
    struct timespec ts = {0, 5000};
    nanosleep(&ts, NULL);
#endif
}

/* (named *_spin: work/scaling/ps3chains.py counts a sample in it as waiting, as it counted sys_timer_usleep) */
static void frame_slot_wait_spin(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t target = (uint32_t)ctx->gpr[4];
    const uint32_t at = R32(S5_CTRL_AT);
    if (!s_on || !guest_ptr(at) || !guest_ptr(R32(at))) { ppu_hook_call(ctx, body); return; }
    s_waits++;
    if (!behind(target)) { s_ready++; report(0); return; }
    const uint64_t t0 = s5_now_ns();
    do { s_polls++; poll_once(ctx, target); } while (behind(target));
    ctx->gpr[3] = 0;                                             /* (the last usleep's result, as the game leaves it) */
    s_ns += s5_now_ns() - t0;
    report(0);
}

void inf2_sys5_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("PS3_PC_FRAMEWAIT");
    const char* m = getenv("PS3_PC_MAIN1");
    const char* w = getenv("PS3_USLEEP_WAIT");
    s_on = !(e && e[0] == '0' && !e[1]) && !(m && m[0] == '0' && !m[1]);
    if (w && !strncmp(w, "sleep", 5)) s_on = 0;                  /* (an A/B setting of the game's own polls) */
    if (w && !strncmp(w, "spin", 4)) s_yield = 1;
    else if (w && !strncmp(w, "pause", 5)) s_yield = 0;
    else s_yield = !(ps3_host_cpus() > ps3_host_cores());       /* "auto": as sys_timer_usleep picks */
    if (!s_on) { fprintf(stderr, "[sys5] frame wait: the game's usleep polls (PS3_PC_FRAMEWAIT=0)\n"); return; }
    /* 0x13ACE8 is also a slot of wws_runner.c (PS3_NATIVE_JOBS_WAITSTAT's timing wrapper, set at load, before this call): this hook
       is installed last and wins on purpose; the wrapper's "RSX ref 13ACE8" line then stays empty (this hook's own counts replace it) */
    const char* ws = getenv("PS3_NATIVE_JOBS_WAITSTAT");
    const char* cp = getenv("PS3_CRIT_PROBE");
    if ((ws && *ws && *ws != '0') || (cp && *cp && *cp != '0'))
        fprintf(stderr, "[sys5] PS3_NATIVE_JOBS_WAITSTAT / PS3_CRIT_PROBE is set: 0x13ACE8 is hooked by PS3_PC_FRAMEWAIT (the \"RSX ref 13ACE8\" timing is empty; the counts are the \"[sys5] frame wait\" lines); PS3_PC_FRAMEWAIT=0 gives the timing wrapper back\n");
    ppu_hook_set(S5_WAIT_FN, frame_slot_wait_spin);
    atexit(at_exit);
    fprintf(stderr, "[sys5] frame wait: end_frame waits for the RSX in PC code, no lv2 usleep (PS3_PC_FRAMEWAIT=1, %s)%s\n",
            s_yield ? "yielding" : "PAUSE", ppu_hook_exists(S5_WAIT_FN) ? "" : " -- NOT applied: this lift has no hook slot 0x0013ACE8");
}
