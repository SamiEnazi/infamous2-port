/* sys_lwmutex_lock / sys_lwmutex_unlock as PC code (native/main1, 2026-12-16).
 *
 * The game takes its locks through the PS3's own library (liblv2), which the port runs translated: every lock
 * went through the import call, a reservation note, and a store-conditional under the SPU line locks, for what is
 * one compare-and-swap. The note also marked the lock's cache line as "an SPU may watch this" for good, so every
 * later store to the lock's 4 KB page took the careful path. Here: the same lock, in the same game memory, with
 * the same results.
 *
 *   sys_lwmutex_t:  +0x00 owner thread (-1 free, -3 handed over by the kernel, -2 destroyed)   +0x04 waiting threads
 *                   +0x08 attribute (0x10 recursive, 4 = retry protocol)   +0x0C recursion   +0x10 the kernel's queue
 *
 * All words are big-endian. A thread that has to wait still waits in the kernel side's own queue (syscalls 97 / 98,
 * sys_lwsync.c), so translated code (lwcond, trylock, libsre) and this file can use one lock at the same time.
 * A line an SPU or a translated lwarx has reserved gets the line lock and the notification, like every store.
 * Not taken over (the translated library runs): the retry protocol under contention.
 * PS3_PC_LOCKS=0 (or PS3_PC_MAIN1=0) = off. PS3_PC_LOCKS=2 = also a line of counts every 10 s. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define CPU_RELAX() _mm_pause()
#elif defined(__aarch64__)
#define CPU_RELAX() __asm__ __volatile__("yield")
#else
#define CPU_RELAX() ((void)0)
#endif
#include "../../runtime/ppu/ppu_context.h"

extern uint8_t* vm_base;
int spu_coh_is_reserved(uint32_t addr);
uint64_t spu_lockline_mask_ea(uint32_t ea);
void spu_lockline_lock_mask(uint64_t mask);
void spu_lockline_unlock_mask(uint64_t mask);
void spu_coh_notify_write_from_ppu(uint32_t addr);
void lv2_syscall(ppu_context* ctx);
void ppu_lean_st32(uint32_t ea, uint32_t v);
void ppu_lean_st64(uint32_t ea, uint64_t v);
void ppu_store_coh_notify(uint32_t ea, uint32_t n);
uint32_t prx_resolve_export(uint32_t nid);
unsigned long long ps3_ms_now(void);

#define NID_LOCK 0x1573DC3Fu
#define NID_UNLOCK 0x1BC200F4u
#define FREE 0xFFFFFFFFu
#define DESTROYED 0xFFFFFFFEu
#define HANDED_OVER 0xFFFFFFFDu
#define ATTR_RETRY 4u
#define ATTR_RECURSIVE 0x10u
#define RET_EINVAL 0x80010002u
#define RET_ESRCH 0x80010005u
#define RET_EDEADLK 0x80010008u
#define RET_EPERM 0x80010009u
#define RET_EKRESOURCE 0x80010011u

static uint64_t s_n[6];         /* PS3_PC_LOCKS=2: locks, again, waited, unlocks, woke, left to the library */
static int s_on = -1;

static inline uint32_t load(uint32_t ea) { return __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + ea), __ATOMIC_RELAXED)); }
static inline void store(uint32_t ea, uint32_t v) { ppu_lean_st32(ea, v); }

/* compare-and-swap of a big-endian word (exchange) or pair (exchange2); *seen = what was there */
#define EXCHANGE(name, T, SWAP) \
static inline int name(uint32_t ea, T expected, T value, T* seen) \
{ \
    T e = SWAP(expected); \
    const T v = SWAP(value); \
    int ok; \
    if (__builtin_expect(!spu_coh_is_reserved(ea), 1)) { \
        ok = __atomic_compare_exchange_n((T*)(vm_base + ea), &e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
        if (ok && __builtin_expect(spu_coh_is_reserved(ea), 0)) ppu_store_coh_notify(ea, sizeof(T));   /* reserved meanwhile: see spu_coh_reserve */ \
    } else { \
        const uint64_t line = spu_lockline_mask_ea(ea); \
        spu_lockline_lock_mask(line); \
        ok = __atomic_compare_exchange_n((T*)(vm_base + ea), &e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
        if (ok) spu_coh_notify_write_from_ppu(ea); \
        spu_lockline_unlock_mask(line); \
    } \
    if (seen) *seen = SWAP(e); \
    return ok; \
}
EXCHANGE(exchange, uint32_t, __builtin_bswap32)
EXCHANGE(exchange2, uint64_t, __builtin_bswap64)

static void addWaiting(uint32_t mutex, int32_t n)
{
    uint32_t was = load(mutex + 4);
    while (!exchange(mutex + 4, was, was + (uint32_t)n, &was)) CPU_RELAX();
}
static inline uint32_t threadId(const ppu_context* c) { return load((uint32_t)c->gpr[13] - 0x7030u + 4u); }
static inline int done(ppu_context* c, uint32_t result) { c->gpr[3] = (uint64_t)(int64_t)(int32_t)result; return 1; }
static inline void count(int i) { if (__builtin_expect(s_on == 2, 0)) __atomic_fetch_add(&s_n[i], 1, __ATOMIC_RELAXED); }

static int lock(ppu_context* c)
{
    const uint32_t mutex = (uint32_t)c->gpr[3], me = threadId(c);
    uint32_t owner = 0;
    if (exchange(mutex, FREE, me, &owner)) { count(0); return done(c, 0); }
    const uint32_t attribute = load(mutex + 8);
    if (owner == me) {
        if (!(attribute & ATTR_RECURSIVE)) return done(c, RET_EDEADLK);
        const uint32_t again = load(mutex + 0xC);
        if (again == 0xFFFFFFFFu) return done(c, RET_EKRESOURCE);
        store(mutex + 0xC, again + 1);
        count(1);
        return done(c, 0);
    }
    if (owner == DESTROYED) return done(c, RET_EINVAL);
    if (attribute & ATTR_RETRY) { count(5); return 0; }
    /* held by another thread: look for a moment, then wait in the kernel's queue */
    count(2);
    for (int i = 0; i < 60; i++) {
        if (load(mutex) == FREE && exchange(mutex, FREE, me, 0)) return done(c, 0);
        CPU_RELAX();
    }
    addWaiting(mutex, 1);                       /* from here an unlock goes through the kernel */
    if (exchange(mutex, FREE, me, 0)) { addWaiting(mutex, -1); return done(c, 0); }
    c->gpr[3] = load(mutex + 0x10);             /* gpr[4] = the timeout, as the caller gave it */
    c->gpr[11] = 97;
    lv2_syscall(c);
    const uint32_t r = (uint32_t)c->gpr[3];
    addWaiting(mutex, -1);
    if (r == 0) store(mutex, me);               /* handed over by the unlock */
    return done(c, r);
}

static int unlock(ppu_context* c)
{
    const uint32_t mutex = (uint32_t)c->gpr[3], me = threadId(c);
    if (load(mutex) != me) return done(c, RET_EPERM);
    const uint32_t again = load(mutex + 0xC);
    if (again) { store(mutex + 0xC, again - 1); return done(c, 0); }
    if (load(mutex + 4) == 0 && exchange2(mutex, (uint64_t)me << 32, (uint64_t)FREE << 32, 0)) { count(3); return done(c, 0); }
    if (load(mutex + 8) & ATTR_RETRY) { count(5); return 0; }
    count(4);
    store(mutex, HANDED_OVER);
    c->gpr[3] = load(mutex + 0x10);
    c->gpr[11] = 98;
    lv2_syscall(c);
    const uint32_t r = (uint32_t)c->gpr[3];
    return done(c, r == RET_ESRCH ? r : 0);
}

static int readSwitch(void)
{
    const char* all = getenv("PS3_PC_MAIN1");
    const char* e = getenv("PS3_PC_LOCKS");
    int on = e && *e ? atoi(e) : 1;
    if (all && all[0] == '0' && !all[1]) on = 0;
    fprintf(stderr, "[locks] the game's light mutexes are %s\n", on ? "PC code (PS3_PC_LOCKS=0 = the translated library)" : "the translated library's");
    return on;
}

/* called first by every import call (ps3_hle_call); 1 = it was one of the two and is done */
int ppu_pc_locks(uint32_t nid, ppu_context* c)
{
    if (nid != NID_LOCK && nid != NID_UNLOCK) return 0;
    if (s_on <= 0) {
        if (s_on == 0 || !prx_resolve_export(nid)) return 0;   /* without liblv2 the engine's own lwmutex (sysPrxForUser) serves the game */
        s_on = readSwitch();
        if (!s_on) return 0;
    }
    if (__builtin_expect(s_on == 2, 0)) {
        static uint64_t next;
        const uint64_t now = ps3_ms_now();
        uint64_t t = __atomic_load_n(&next, __ATOMIC_RELAXED);
        if (now > t && __atomic_compare_exchange_n(&next, &t, now + 10000, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && t)
            fprintf(stderr, "[locks] locks %llu, again %llu, waited %llu, unlocks %llu, woke a waiter %llu, left to the library %llu\n",
                    (unsigned long long)s_n[0], (unsigned long long)s_n[1], (unsigned long long)s_n[2], (unsigned long long)s_n[3],
                    (unsigned long long)s_n[4], (unsigned long long)s_n[5]);
    }
    ppu_lean_st64((uint32_t)c->gpr[1] + 0x28u, c->gpr[2]);     /* an import call leaves the caller's table of contents there: it reads it back */
    return nid == NID_LOCK ? lock(c) : unlock(c);
}
