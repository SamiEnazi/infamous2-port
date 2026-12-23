/* pc_batch.c -- a loop's indices on the job pool's threads and the caller (include/ps3emu/pc_phys_host.h).
 *
 * The PS3 way to do a hundred small things at once was a hundred jobs: a descriptor each, a queue push each, a wait
 * each. Here one batch is one function and a count. Threads take the next index with a compare-and-swap (so a batch
 * can grow while it runs: an index is never taken before it exists), the caller takes indices too, and whoever
 * finishes the last one signals the event the caller sleeps on.
 *
 * The slots are static and a helper holds one by a reference count: a ticket that is popped after its batch has ended
 * finds nothing to do and touches nothing of the caller's. Helpers run with the plain float mode (round to nearest,
 * denormals as zero), the caller's indices too, so the result does not depend on who ran an index. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

#include "../../runtime/platform/win32_compat.h"
#include "../../include/ps3emu/pc_phys_host.h"

#define SLOTS 8
#define PLAIN_CSR 0x9FC0u                        /* all exceptions masked, FTZ, DAZ, nearest */
#define SPIN_TURNS 2000                          /* ~50 us of pauses, then asleep on the event */

typedef struct slot {
    volatile uint32_t next, n, done;             /* the next index, the indices that exist, the finished ones */
    volatile uint32_t open;                      /* 1: a batch is in it */
    volatile uint32_t sleeping;                  /* the owner sleeps on `done` */
    volatile uint32_t refs;                      /* helpers inside */
    pc_batch_fn fn;
    void* arg;
    char pad[64];
} slot;
static slot s_slot[SLOTS] __attribute__((aligned(64)));
static SRWLOCK s_lock = SRWLOCK_INIT;

static int take(slot* s, uint32_t* index)
{
    uint32_t i = __atomic_load_n(&s->next, __ATOMIC_ACQUIRE);
    for (;;) {
        if (i >= __atomic_load_n(&s->n, __ATOMIC_ACQUIRE)) return 0;
        if (__atomic_compare_exchange_n(&s->next, &i, i + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { *index = i; return 1; }
    }
}
static void work(slot* s)
{
    uint32_t i, ran = 0;
    if (!take(s, &i)) return;
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(PLAIN_CSR);
    do { s->fn(s->arg, i); ran++; } while (take(s, &i));
    _mm_setcsr(csr);
    __atomic_add_fetch(&s->done, ran, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s->sleeping, __ATOMIC_SEQ_CST)) WakeByAddressAll((PVOID)&s->done);
}

/* a pool thread with a ticket: the open batch with work left */
void pc_batch_help(void)
{
    for (;;) {
        slot* s = NULL;
        AcquireSRWLockExclusive(&s_lock);
        for (int k = 0; k < SLOTS; k++)
            if (s_slot[k].open && s_slot[k].next < s_slot[k].n) { s = &s_slot[k]; s->refs++; break; }
        ReleaseSRWLockExclusive(&s_lock);
        if (!s) return;
        work(s);
        AcquireSRWLockExclusive(&s_lock);
        s->refs--;
        ReleaseSRWLockExclusive(&s_lock);
    }
}

static uint32_t begin(pc_batch_fn fn, void* arg, uint32_t n)
{
    uint32_t got = 0;
    AcquireSRWLockExclusive(&s_lock);
    for (uint32_t k = 0; k < SLOTS && !got; k++) {
        slot* s = &s_slot[k];
        if (s->open || s->refs) continue;
        s->next = 0; s->done = 0; s->sleeping = 0; s->fn = fn; s->arg = arg;
        __atomic_store_n(&s->n, n, __ATOMIC_RELEASE);
        s->open = 1;
        got = k + 1;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (got && n) wws_pool_lend(n);
    return got;
}
static void grow(uint32_t batch, uint32_t n)
{
    if (!batch) return;
    slot* s = &s_slot[batch - 1];
    const uint32_t had = s->n;
    if (n <= had) return;
    __atomic_store_n(&s->n, n, __ATOMIC_RELEASE);
    wws_pool_lend(n - had);
}
static void end(uint32_t batch)
{
    if (!batch) return;
    slot* s = &s_slot[batch - 1];
    work(s);
    for (int spin = 0; s->done != s->n && spin < SPIN_TURNS; spin++) _mm_pause();
    if (s->done != s->n) {
        __atomic_store_n(&s->sleeping, 1, __ATOMIC_SEQ_CST);
        for (;;) {
            uint32_t seen = __atomic_load_n(&s->done, __ATOMIC_SEQ_CST);
            if (seen == s->n) break;
            WaitOnAddress((volatile VOID*)&s->done, &seen, sizeof seen, INFINITE);
        }
    }
    AcquireSRWLockExclusive(&s_lock);
    s->open = 0;                                 /* (helpers still inside only find no index; the slot is reused at refs 0) */
    ReleaseSRWLockExclusive(&s_lock);
}
static void run(pc_batch_fn fn, void* arg, uint32_t n)
{
    if (!n) return;
    const uint32_t b = n > 1 && wws_pool_threads() ? begin(fn, arg, 0) : 0;
    if (b) {
        slot* s = &s_slot[b - 1];
        __atomic_store_n(&s->n, n, __ATOMIC_RELEASE);
        wws_pool_lend(n - 1);                    /* (the caller takes the first ones itself) */
        end(b);
        return;
    }
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(PLAIN_CSR);
    for (uint32_t i = 0; i < n; i++) fn(arg, i);
    _mm_setcsr(csr);
}

void pc_phys_host_fill(pc_phys_host* t);         /* pc_phys_host.c: the physics cores, the world clock */
const pc_phys_host* pc_phys_host_table(void)
{
    static pc_phys_host t;
    static volatile uint32_t ready;
    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {
        AcquireSRWLockExclusive(&s_lock);
        if (!ready) {
            t.size = sizeof t;
            t.run = run; t.begin = begin; t.grow = grow; t.end = end; t.threads = wws_pool_threads;
            pc_phys_host_fill(&t);
            __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&s_lock);
    }
    return &t;
}
