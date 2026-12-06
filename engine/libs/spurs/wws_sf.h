/* wws_sf.h -- the native job runner's side of PS3_SLOWFRAME (include/ps3emu/ps3_slowframe.h; fix/freeze-events).
 * The main thread's per-frame job numbers and the pool threads' running counters, read by
 * runtime/diag/ps3_slowframe.c at each of main's frame marks. TSC ticks throughout. */
#ifndef WWS_SF_H
#define WWS_SF_H
#include <stdint.h>

#define WWS_SF_POOL_MAX 32
#define WWS_SF_TOPMOD 4

typedef struct wws_sf_pool {          /* one pool thread's running totals (written by that thread only) */
    volatile uint64_t jobs, busy, sleep, sleeps;
    volatile int state;                 /* -2 asleep, -1 looking for work, >= 0 the job module it runs */
    int pad_[7];                        /* 64 bytes: one cache line per thread */
} wws_sf_pool;

typedef struct wws_sf_frame {         /* main's frame (taken and cleared by wws_sf_take) */
    uint64_t ran_n, ran_t;              /* jobs main ran itself */
    uint64_t wait_n, wait_t, wait_max;  /* job waits, the jobs main ran inside them excluded */
    int wait_mod; uint32_t wait_lr;     /* the longest wait's module and guest call site */
    uint64_t hs;                        /* jobs main started while a pool thread slept and tickets were queued */
    uint64_t tests_notyet;              /* token tests main polled that said "not yet"; the last one's lr / module */
    uint32_t test_lr; int test_mod;
    int top_mod[WWS_SF_TOPMOD]; uint32_t top_n[WWS_SF_TOPMOD]; uint64_t top_t[WWS_SF_TOPMOD];
    uint32_t ring_max;                  /* the ready ring's deepest point since the last take (any thread) */
    int threads;                        /* pool threads */
    const wws_sf_pool* pool;            /* [threads], running totals */
} wws_sf_frame;

void wws_sf_mark_main(void);           /* the calling host thread is guest thread 1's */
void wws_sf_take(wws_sf_frame* out);   /* main, at its frame mark */
#endif
