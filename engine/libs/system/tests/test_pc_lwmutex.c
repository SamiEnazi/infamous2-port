/* pc_lwmutex.c under contention: threads take recursive and plain light mutexes, some through the PC code, some
 * through the same steps the PS3's library takes (its counting, its order of the kernel calls), all on the same
 * mutexes. Passes when no update inside a lock is lost, no lock is left held, and nothing hangs.
 *   clang -O2 -D_CRT_SECURE_NO_WARNINGS -I ../../../include -I ../../../runtime/ppu test_pc_lwmutex.c -o t.exe && t.exe */
#define PC_LWMUTEX_TEST 1
#include "../pc_lwmutex.c"
#include <string.h>
#ifdef _WIN32
#include <windows.h>
typedef HANDLE thread_t;
static SRWLOCK k_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE k_wake = CONDITION_VARIABLE_INIT;
#define K_ENTER() AcquireSRWLockExclusive(&k_lock)
#define K_LEAVE() ReleaseSRWLockExclusive(&k_lock)
#define K_SLEEP() SleepConditionVariableSRW(&k_wake, &k_lock, INFINITE, 0)
#define K_WAKE() WakeAllConditionVariable(&k_wake)
#else
#include <pthread.h>
typedef pthread_t thread_t;
static pthread_mutex_t k_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t k_wake = PTHREAD_COND_INITIALIZER;
#define K_ENTER() pthread_mutex_lock(&k_lock)
#define K_LEAVE() pthread_mutex_unlock(&k_lock)
#define K_SLEEP() pthread_cond_wait(&k_wake, &k_lock)
#define K_WAKE() pthread_cond_broadcast(&k_wake)
#endif

enum { THREADS = 12, MUTEXES = 3, ROUNDS = 400000 };
#define MUTEX(i) (0x1000u + (uint32_t)(i) * 0x20u)               /* several on one 128-byte line, as in the game */
#define TLS(t) (0x8000u + (uint32_t)(t) * 0x100u)

static uint8_t s_memory[0x10000] __attribute__((aligned(128)));
uint8_t* vm_base = s_memory;
static volatile int s_reserved;                                   /* toggled: the line "has an SPU reservation" */
static volatile long s_line;
static uint64_t s_notified;
int spu_coh_is_reserved(uint32_t a) { (void)a; return s_reserved; }
uint64_t spu_lockline_mask_ea(uint32_t ea) { (void)ea; return 1; }
void spu_lockline_lock_mask(uint64_t m) { (void)m; while (__atomic_exchange_n(&s_line, 1, __ATOMIC_ACQUIRE)) CPU_RELAX(); }
void spu_lockline_unlock_mask(uint64_t m) { (void)m; __atomic_store_n(&s_line, 0, __ATOMIC_RELEASE); }
void spu_coh_notify_write_from_ppu(uint32_t a) { (void)a; __atomic_fetch_add(&s_notified, 1, __ATOMIC_RELAXED); }
void ppu_store_coh_notify(uint32_t a, uint32_t n) { (void)n; spu_coh_notify_write_from_ppu(a); }
void ppu_lean_st32(uint32_t ea, uint32_t v) { __atomic_store_n((uint32_t*)(vm_base + ea), __builtin_bswap32(v), __ATOMIC_RELEASE); }
void ppu_lean_st64(uint32_t ea, uint64_t v) { (void)ea; (void)v; }
uint32_t prx_resolve_export(uint32_t nid) { return nid; }
unsigned long long ps3_ms_now(void) { return 0; }

/* the kernel's side: an unlock hands the mutex to one waiter, or leaves one signal */
static int k_signal[MUTEXES], k_waiting[MUTEXES], k_handed[MUTEXES];
static uint64_t k_waits;
void lv2_syscall(ppu_context* c)
{
    const int i = (int)c->gpr[3];
    K_ENTER();
    if (c->gpr[11] == 97) {
        k_waits++;
        if (k_signal[i]) k_signal[i] = 0;
        else { k_waiting[i]++; while (!k_handed[i]) K_SLEEP(); k_handed[i]--; }
    } else if (k_waiting[i]) { k_waiting[i]--; k_handed[i]++; K_WAKE(); }
    else k_signal[i] = 1;
    K_LEAVE();
    c->gpr[3] = 0;
}

/* the library's steps */
static void libraryLock(ppu_context* c)
{
    const uint32_t m = (uint32_t)c->gpr[3], me = threadId(c);
    uint32_t owner;
    if (exchange(m, FREE, me, &owner)) return;
    if (owner == me) { store(m + 0xC, load(m + 0xC) + 1); return; }
    for (int i = 0; i < 300; i++) if (load(m) == FREE && exchange(m, FREE, me, 0)) return;
    uint64_t pair = ((uint64_t)load(m) << 32) | load(m + 4);
    while (!exchange2(m, pair, pair + 1, &pair)) {}
    if (!exchange(m, FREE, me, 0)) { c->gpr[3] = load(m + 0x10); c->gpr[11] = 97; lv2_syscall(c); store(m, me); }
    pair = ((uint64_t)load(m) << 32) | load(m + 4);
    while (!exchange2(m, pair, pair - 1, &pair)) {}
}

static volatile uint64_t s_count[MUTEXES];                        /* plain, only safe under the mutex */
static uint64_t s_done[THREADS][MUTEXES], s_bad;
static void work(int t)
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    c.gpr[13] = TLS(t) + 0x7030u;
    ppu_lean_st32(TLS(t) + 4, 0x100u + (uint32_t)t);
    uint32_t r = 77u + (uint32_t)t * 7919u;
    for (int n = 0; n < ROUNDS; n++) {
        r = r * 1664525u + 1013904223u;
        const int i = (int)((r >> 20) % MUTEXES), deep = i ? (int)((r >> 25) % 3) : 0;
        for (int d = 0; d <= deep; d++) {
            c.gpr[3] = MUTEX(i); c.gpr[4] = 0;
            if (r & 0x1000) libraryLock(&c);
            else if (!ppu_pc_locks(NID_LOCK, &c) || c.gpr[3]) __atomic_fetch_add(&s_bad, 1, __ATOMIC_RELAXED);
        }
        if (load(MUTEX(i)) != threadId(&c)) __atomic_fetch_add(&s_bad, 1, __ATOMIC_RELAXED);
        s_count[i]++;
        s_done[t][i]++;
        if (!(r & 0x7F0000)) s_reserved = !s_reserved;
        for (int d = 0; d <= deep; d++) {
            c.gpr[3] = MUTEX(i);
            if (!ppu_pc_locks(NID_UNLOCK, &c) || c.gpr[3]) __atomic_fetch_add(&s_bad, 1, __ATOMIC_RELAXED);
        }
        c.gpr[3] = MUTEX(i);
        if (!(r & 0xFF00) && load(MUTEX(i)) != threadId(&c)) {    /* an unlock by a thread that does not hold it */
            ppu_pc_locks(NID_UNLOCK, &c);
            if ((uint32_t)c.gpr[3] != RET_EPERM) __atomic_fetch_add(&s_bad, 1, __ATOMIC_RELAXED);
        }
    }
}
#ifdef _WIN32
static DWORD WINAPI entry(LPVOID t) { work((int)(intptr_t)t); return 0; }
#else
static void* entry(void* t) { work((int)(intptr_t)t); return 0; }
#endif

int main(void)
{
    thread_t h[THREADS];
    for (int i = 0; i < MUTEXES; i++) {
        ppu_lean_st32(MUTEX(i), FREE); ppu_lean_st32(MUTEX(i) + 4, 0);
        ppu_lean_st32(MUTEX(i) + 8, i ? ATTR_RECURSIVE : 0x20); ppu_lean_st32(MUTEX(i) + 0xC, 0); ppu_lean_st32(MUTEX(i) + 0x10, (uint32_t)i);
    }
    for (int t = 0; t < THREADS; t++) {
#ifdef _WIN32
        h[t] = CreateThread(0, 0, entry, (LPVOID)(intptr_t)t, 0, 0);
#else
        pthread_create(&h[t], 0, entry, (void*)(intptr_t)t);
#endif
    }
    for (int t = 0; t < THREADS; t++) {
#ifdef _WIN32
        if (WaitForSingleObject(h[t], 120000) != WAIT_OBJECT_0) { printf("FAIL: thread %d hangs\n", t); return 1; }
#else
        pthread_join(h[t], 0);
#endif
    }
    int bad = s_bad != 0;
    for (int i = 0; i < MUTEXES; i++) {
        uint64_t sum = 0;
        for (int t = 0; t < THREADS; t++) sum += s_done[t][i];
        if (sum != s_count[i] || load(MUTEX(i)) != FREE || load(MUTEX(i) + 4) || load(MUTEX(i) + 0xC)) bad = 1;
        printf("mutex %d: %llu locks, %llu counted, owner %08X, waiting %u\n", i, (unsigned long long)sum, (unsigned long long)s_count[i], load(MUTEX(i)), load(MUTEX(i) + 4));
    }
    printf("%s: %d threads, waited %llu times, notified %llu stores, wrong results %llu\n", bad ? "FAIL" : "PASS", THREADS, (unsigned long long)k_waits,
           (unsigned long long)s_notified, (unsigned long long)s_bad);
    return bad;
}
