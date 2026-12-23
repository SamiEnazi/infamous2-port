/* (city) test_pc_city_ring: pc_city_ring.inc, the ring and the copy list between the registry's worker and the presenting
 * thread, with two real threads and a graphics card that reads as late as it may. No Vulkan, no game (seconds).
 *
 * Every session starts with the first swap of the two lists, which hands out one that was never made: so each round here is a
 * fresh start, and the swap is forced into the moment the worker has given the lock away (CV_GAP). Then: memory that runs
 * out, a ring that is full, the end in the middle of a copy.
 *
 *     test_pc_city_ring [--old write | --old mark] [rounds]
 *
 * --old: with the code as it was before a fault was found; the runner wants that to FAIL (else this test proves nothing). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_city_core.h"
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;

void city_lock_take(city_lock* l) { AcquireSRWLockExclusive((SRWLOCK*)(void*)l); }
void city_lock_give(city_lock* l) { ReleaseSRWLockExclusive((SRWLOCK*)(void*)l); }

/* ---- what the include names of pc_city_vk.inc, smaller ---- */
#define CV_KEEP 4096u
#define CV_RING 4u
enum { CV_VTX, CV_IDX, CV_BUFS };
typedef struct { u8 buf; u64 src, dst, n; } cv_copy;
static struct {
    int state;
    struct { void* ptr; u64 size; } buf[CV_BUFS], ring;
    city_lock lk;
    u64 head, tail, busy, first;
    cv_copy *in, *out; u32 nin, capin, capout;
    u64 seq; volatile u64 done_seq;
    struct { u64 head; u32 serial; } mark[CV_RING * 2u]; u32 m0, m1;
} s_cv;
static void gap(void);
static void* test_realloc(void* p, size_t n);
#define CV_GAP() gap()
#define CV_REALLOC test_realloc
#include "../pc_city_ring.inc"

/* cv_write until 2026-12-23: room asked for in the first locked part only */
static int old_write(void* user, int index, uint64_t offset, const void* src, uint32_t bytes, uint64_t* ticket)
{
    (void)user;
    city_lock_take(&s_cv.lk);
    u64 at = ~0ull;
    if (s_cv.state > 0 && bytes && offset + bytes <= s_cv.buf[index ? CV_IDX : CV_VTX].size) {
        if (s_cv.nin == s_cv.capin) {
            const u32 nc = s_cv.capin ? 2u * s_cv.capin : 256u;
            cv_copy* q = (cv_copy*)CV_REALLOC(s_cv.in, nc * sizeof *q);
            if (q) { s_cv.in = q; s_cv.capin = nc; }
        }
        if (s_cv.nin < s_cv.capin) at = cv_ring_take(bytes, CV_KEEP);
        if (at != ~0ull) s_cv.busy = at;
    }
    city_lock_give(&s_cv.lk);
    if (at == ~0ull) return 0;
    memcpy((u8*)s_cv.ring.ptr + at % s_cv.ring.size, src, bytes);
    CV_GAP();
    city_lock_take(&s_cv.lk);
    s_cv.in[s_cv.nin++] = (cv_copy){ (u8)(index ? CV_IDX : CV_VTX), at % s_cv.ring.size, offset, bytes };
    *ticket = ++s_cv.seq;
    s_cv.busy = ~0ull;
    city_lock_give(&s_cv.lk);
    return 1;
}
/* cv_ring_mark until then: what came in between the swap and the mark was taken for this frame's */
static void old_mark(u32 serial)
{
    city_lock_take(&s_cv.lk);
    const u32 m = s_cv.m1 % (CV_RING * 2u);
    s_cv.mark[m].head = s_cv.busy != ~0ull ? s_cv.busy : s_cv.head; s_cv.mark[m].serial = serial; s_cv.m1++;
    city_lock_give(&s_cv.lk);
}
static void (*s_mark)(u32) = cv_ring_mark;
static int (*s_write)(void*, int, uint64_t, const void*, uint32_t, uint64_t*) = cv_write;

/* ---- the test's side ---- */
static const char* s_what = "";
static void fail(const char* why)
{
    printf("[FAIL] %s: %s\n", s_what, why);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
}
#define CHECK(c, why) do { if (!(c)) fail(why); } while (0)
static LONG WINAPI crashed(EXCEPTION_POINTERS* e)
{
    printf("[FAIL] %s: crash, code %08lX, address %llX\n", s_what, e->ExceptionRecord->ExceptionCode, (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 2);
    return EXCEPTION_EXECUTE_HANDLER;
}
static u32 rnd(u32* s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

#define PIECES 4096u
#define SLOT   2048u                /* a piece's place in the buffer, and the most it is long */
static struct {
    u32 pieces;                     /* the worker's of a round */
    int force, failing;             /* a swap in every gap; one realloc in so many fails */
    u32 refused;                    /* one frame in so many does not begin, and up to seven behind it */
    volatile LONG gap, swaps, over, gaps, fails, full;
    u32 seed;
    u8  told[PIECES];               /* how often a piece came out at the other end */
    volatile LONG recorded[PIECES];
    u32 len[PIECES];
} T;
static void piece_bytes(u32 i, u8* b, u32 n) { for (u32 k = 0; k < n; k++) b[k] = (u8)(i * 31u + k * 7u + (k >> 8)); }

/* the worker, the lock not its own: the presenting thread swaps now */
static void gap(void)
{
    InterlockedIncrement(&T.gaps);
    if (!T.force) { if ((T.gaps & 7) == 0) SwitchToThread(); return; }
    const LONG was = T.swaps;
    InterlockedExchange(&T.gap, 1);
    while (T.swaps == was && !T.over) YieldProcessor();
}
static __declspec(thread) u32 t_seed;
static void* test_realloc(void* p, size_t n)
{
    if (T.failing) {
        if (!t_seed) t_seed = T.seed * 2654435761u + 1u;
        if (rnd(&t_seed) % (u32)T.failing == 0) { InterlockedIncrement(&T.fails); return NULL; }
    }
    return realloc(p, n);
}
static DWORD WINAPI worker(LPVOID a)
{
    (void)a;
    static u8 b[SLOT];
    u32 s = T.seed | 1u;
    u64 last = 0;
    for (u32 i = 0; i < T.pieces; i++) {
        const u32 n = 16u + rnd(&s) % (SLOT - 16u);
        u64 ticket = 0;
        T.len[i] = n;
        piece_bytes(i, b, n);
        while (!s_write(NULL, (int)(i & 1u), (u64)i * SLOT, b, n, &ticket)) {
            if (T.over) return 0;
            InterlockedIncrement(&T.full);
            SwitchToThread();
        }
        CHECK(ticket > last, "a ticket that is not newer than the last one");
        last = ticket;
        if (cv_done(NULL, ticket)) CHECK(T.recorded[i], "done was said of a copy that was never recorded");
    }
    return 0;
}
/* the presenting thread's frame: as cv_frame and cv_upload, and the card behind it, as late as it may be: with two frames in
 * flight a frame's copies have been read three presents later, just before their part of the ring is given back */
static struct { cv_copy c; u32 serial, id; } s_gpu[PIECES + 16u];
static u32 s_ngpu;
static void look(const cv_copy* c, u32 id, const char* why)
{
    static u8 b[SLOT];
    piece_bytes(id, b, (u32)c->n);
    CHECK(!memcmp(b, (const u8*)s_cv.ring.ptr + c->src, (size_t)c->n), why);
}
static void card(u32 now)
{
    u32 w = 0;
    for (u32 k = 0; k < s_ngpu; k++) {
        if (now - s_gpu[k].serial < CV_RING - 1u) { s_gpu[w++] = s_gpu[k]; continue; }
        look(&s_gpu[k].c, s_gpu[k].id, "the card reads other bytes than the worker wrote");
        T.told[s_gpu[k].id]++;
    }
    s_ngpu = w;
}
static void frame(u32 now, int must)
{
    card(now);
    const u32 nin = cv_ring_age(now);
    if (!nin && !must) return;
    static u32 s = 99, no;
    if (T.refused && !no && rnd(&s) % T.refused == 0) no = 1u + rnd(&s) % 8u;
    if (T.refused && no) { no--; return; }              /* (vk_begin failed: it all stays for the next frame) */
    u32 n; u64 seq;
    const cv_copy* const q = cv_in_swap(&n, &seq);
    InterlockedIncrement(&T.swaps);
    for (u32 k = 0; k < n; k++) {
        const u32 id = (u32)(q[k].dst / SLOT);
        CHECK(id < T.pieces && q[k].dst % SLOT == 0 && q[k].n == T.len[id] && q[k].buf == (id & 1u ? CV_IDX : CV_VTX), "a copy nobody asked for");
        CHECK(!T.recorded[id], "the same copy twice");
        look(&q[k], id, "the ring holds other bytes than the worker wrote");
        T.recorded[id] = 1;
        s_gpu[s_ngpu].c = q[k]; s_gpu[s_ngpu].serial = now; s_gpu[s_ngpu++].id = id;
    }
    if ((now & 3u) == 0) SwitchToThread();
    s_mark(now);
    __atomic_store_n(&s_cv.done_seq, seq, __ATOMIC_RELEASE);
}
static void start(u32 ring)
{
    free(s_cv.in); free(s_cv.out);
    if (s_cv.ring.ptr) VirtualFree(s_cv.ring.ptr, 0, MEM_RELEASE);
    memset(&s_cv, 0, sizeof s_cv);
    s_cv.ring.ptr = VirtualAlloc(NULL, ring, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); s_cv.ring.size = ring;
    s_cv.buf[CV_VTX].size = s_cv.buf[CV_IDX].size = (u64)PIECES * SLOT;
    s_cv.busy = ~0ull; s_cv.state = 1;
    s_ngpu = 0;
    T.gap = T.swaps = T.over = 0;
    memset(T.told, 0, sizeof T.told); memset((void*)T.recorded, 0, sizeof T.recorded);
}
/* one start, `pieces` copies, each once and whole at the other end; then the ring is all free again */
static void round_(u32 ring, u32 lazy)
{
    start(ring);
    HANDLE h = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    CHECK(h, "no thread");
    u32 now = 1, s = T.seed * 7u + 3u;
    for (;;) {
        const int over = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
        if (T.gap) { InterlockedExchange(&T.gap, 0); frame(++now, 1); }
        else if (over || !T.force) { if (over || rnd(&s) % (lazy + 1u) == 0) { now++; frame(now, (now & 15u) == 0); } else SwitchToThread(); }
        else if (T.full && (rnd(&s) & 63u) == 0) frame(++now, 0);       /* (the ring is full: frames go on) */
        if (over && !s_cv.nin) break;
    }
    CloseHandle(h);
    for (u32 k = 0; k < 2u * CV_RING + 2u; k++) frame(++now, 1);
    CHECK(s_cv.tail == s_cv.head, "a part of the ring never comes back");
    CHECK(s_cv.nin == 0 && s_cv.busy == ~0ull, "something is left over");
    for (u32 i = 0; i < T.pieces; i++) CHECK(T.told[i] == 1, "a copy that never came");
}
/* the end while the worker is at it: the ring's memory goes, and it may not touch it again */
static int end_in_the_middle(void)
{
    start(256u << 10);
    HANDLE h = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    CHECK(h, "no thread");
    u32 now = 1, s = T.seed * 5u + 1u;
    const u32 at = rnd(&s) % 24u;
    while (now < at) frame(++now, 1);
    for (u32 k = rnd(&s) % 400u; k; k--) YieldProcessor();
    for (int in = !T.force; !in; ) { city_lock_take(&s_cv.lk); in = s_cv.busy != ~0ull; city_lock_give(&s_cv.lk); }     /* (it waits in its gap: nothing is swapped) */
    int waits = 0;
    while (cv_ring_close()) { waits++; SwitchToThread(); if (T.gap) { InterlockedExchange(&T.gap, 0); InterlockedIncrement(&T.swaps); } }
    void* const p = s_cv.ring.ptr;
    CHECK(VirtualFree(p, 0, MEM_RELEASE), "the ring's memory");
    s_cv.ring.ptr = NULL; s_cv.ring.size = 0;
    for (u32 k = rnd(&s) % 400u; k; k--) YieldProcessor();
    InterlockedExchange(&T.over, 1);
    CHECK(WaitForSingleObject(h, 10000) == WAIT_OBJECT_0, "the worker does not come back");
    CloseHandle(h);
    u64 t; u8 b[16] = { 0 };
    CHECK(!s_write(NULL, 0, 0, b, 16, &t), "a copy taken after the end");
    return waits;
}
static void run(const char* what, u32 rounds, u32 pieces, int force, int failing, u32 ring, u32 lazy)
{
    s_what = what;
    T.pieces = pieces; T.force = force; T.failing = failing; T.gaps = T.fails = T.full = 0;
    const u64 t0 = GetTickCount64();
    for (u32 r = 0; r < rounds; r++) { T.seed = r * 2654435761u + 77u; round_(ring, lazy); }
    printf("[PASS] %s: %u starts of %u copies, %ld times the lock was given away, %ld without memory, %ld put off; %.1f s\n", what, rounds, pieces, T.gaps, T.fails, T.full,
           (double)(GetTickCount64() - t0) / 1000.0);
}
int main(int argc, char** argv)
{
    u32 n = 4000;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--old") && i + 1 < argc) { if (!strcmp(argv[++i], "write")) s_write = old_write; else if (!strcmp(argv[i], "mark")) s_mark = old_mark; else return 9; }
        else n = (u32)atoi(argv[i]);
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(crashed);
    run("a swap in every gap, from the first one on", n, 3, 1, 0, 256u << 10, 0);
    run("a swap in every gap, more than a list's first 256", 30, 700, 1, 0, 256u << 10, 0);
    run("frames as they come", n / 4u, 40, 0, 0, 256u << 10, 3);
    run("lists that grow", 40, 3000, 0, 0, 8u << 20, 4000);
    run("memory runs out, a swap in every gap", n, 5, 1, 2, 256u << 10, 0);
    run("memory runs out, frames as they come", n / 4u, 300, 0, 3, 256u << 10, 20);
    run("a full ring", n / 20u, 400, 0, 0, 16u << 10, 6);
    CHECK(T.full > 1000, "the ring was never full");
    run("a full ring, a swap in every gap", n / 20u, 200, 1, 0, 16u << 10, 0);
    T.refused = 4;
    run("frames that do not begin", n / 4u, 600, 0, 0, 64u << 10, 1);
    T.refused = 0;
    s_what = "the end in the middle of a copy";
    T.pieces = PIECES; T.failing = 0; T.gaps = 0;
    int in = 0;
    for (int force = 0; force < 2; force++) for (u32 r = 0; r < n / 4u; r++) { T.force = force; T.seed = r * 40503u + 11u; in += end_in_the_middle() != 0; }
    CHECK(in > (int)n / 8, "it hardly ever came in the middle of one");
    printf("[PASS] %s: %u ends, %d of them inside a copy\n", s_what, 2u * (n / 4u), in);
    return 0;
}
