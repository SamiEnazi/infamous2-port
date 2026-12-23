/* PS3_PC_LOAD_ONCE (inf2_iowait.c): in play the loader looks at its queues once a frame and does not wait for them; a loading
 * screen, a stopped clock and the blocking drain 0xB0644 wait as before. The real hook; the loop is 0xB1388 as the lift has it.
 *   clang -std=gnu17 -O1 -msse4.1 -Wno-unknown-attributes -I engine/include engine/libs/game/tests/test_load_once.c -o t.exe -lm && t.exe    (Windows) */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 2      /* (older headers) */
#endif
#include "../inf2_iowait.c"

uint8_t* vm_base;
int (*volatile g_ps3_iowait_hook)(ppu_context* ctx, uint64_t usec);
void (*volatile g_ps3_io_note)(int read_done);
static int s_loading, s_free;
int inf2_frame_loading(void) { return s_loading; }
int inf2_frame_slice_free(void) { return s_free; }
static int s_held;
int pc_bench_clock_held(void) { return s_held; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
uint64_t ppu_timebase_now(void) { return (uint64_t)((double)qpc() * 79.8e6 / (double)s_qpf); }
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
static ppu_hook_fn s_hook;
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { if (a == 0xB1388u) s_hook = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }

#define W 0x20000u
#define CLK 0x30000u
static int s_fail;
#define CHECK(c) do { if (!(c)) { s_fail++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static void st32(uint32_t a, uint32_t v) { ppu_lean_st32(a, v); }

static int s_passes, s_busy_passes, s_sleeps;
static LONGLONG s_ready_at;                       /* the queued load can go on from here (QPC) */
static void spin_us(int us) { const LONGLONG e = qpc() + s_qpf * us / 1000000; while (qpc() < e) { } }
static void pass(void)                            /* 0xB31B0 */
{
    s_passes++;
    if (s_busy_passes > 0) { s_busy_passes--; spin_us(200); }
    if (s_ready_at && qpc() >= s_ready_at) { s_ready_at = 0; st32(W + 976u, 0); }
}
static void nap(ppu_context* c, uint32_t lr)      /* usleep(3) */
{
    c->lr = lr;
    if (!g_ps3_iowait_hook || !g_ps3_iowait_hook(c, 3)) { s_sleeps++; spin_us(3); }
}
static void body_B1388(ppu_context* c)
{
    const uint32_t w = (uint32_t)c->gpr[3];
    const int stopped = R32(CLK + 0x48u) == 0;
    const uint64_t dl = ppu_timebase_now() + (uint64_t)(79.8e6 * (stopped ? 0.03 : 0.0033333));
    st32(w + 8u, (uint32_t)(dl >> 32)); st32(w + 12u, (uint32_t)dl);
    pass();
    while (R64(w + 8u) > ppu_timebase_now()) {
        if (!stopped && !R32(w + 976u) && !R32(w + 984u) && !R32(w + 992u)) break;
        nap(c, 0x000B14B4u);
        pass();
    }
    st32(w + 8u, 0); st32(w + 12u, 0);
}
static double slice(int queued, int busy, int ready_us)
{
    static ppu_context c; memset(&c, 0, sizeof c); c.gpr[3] = W;
    st32(W + 976u, queued ? 0x40000u : 0u);
    s_ready_at = ready_us ? qpc() + s_qpf * ready_us / 1000000 : 0;
    s_passes = s_sleeps = 0; s_busy_passes = busy;
    const LONGLONG t0 = qpc();
    s_hook(&c, body_B1388);
    return (double)(qpc() - t0) * 1000.0 / (double)s_qpf;
}
static double drain(int ready_us)                 /* 0xB0644: until the queues are empty */
{
    static ppu_context c; memset(&c, 0, sizeof c);
    st32(W + 976u, 0x40000u); s_ready_at = qpc() + s_qpf * ready_us / 1000000;
    const LONGLONG t0 = qpc();
    while (R32(W + 976u)) { pass(); nap(&c, 0x000B0690u); }
    return (double)(qpc() - t0) * 1000.0 / (double)s_qpf;
}
static double best(int queued, int busy, int ready_us)   /* the shortest of ten: this PC may be busy */
{
    double m = 1e9;
    for (int i = 0; i < 10; i++) { const double d = slice(queued, busy, ready_us); if (d < m) m = d; }
    return m;
}

int main(int argc, char** argv)
{
    const int on = argc < 2 || strcmp(argv[1], "off");
    putenv(on ? "PS3_PC_LOAD_ONCE=1" : "PS3_PC_LOAD_ONCE=0");
    vm_base = (uint8_t*)calloc(1, 0x1000000); if (!vm_base) return 1;
    st32(0x009A14A4u, CLK); st32(CLK + 0x48u, 0x3F800000u);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_qpf = f.QuadPart;
    inf2_iowait_install();
    CHECK(s_hook != NULL);
    if (!s_hook) return 1;
    double d;
    /* nothing queued: over at once, switch on or off */
    d = best(0, 0, 0); printf("nothing queued          %.3f ms\n", d); CHECK(d < 0.1);
    /* a load that needs 20 ms more: once a frame a short look, else the whole 3.33 ms */
    d = best(1, 0, 20000); printf("a load on its way       %.3f ms, %d looks\n", d, s_passes);
    if (on) { CHECK(d < 0.2); CHECK(s_passes <= 3); } else CHECK(d > 3.2);
    CHECK(R64(W + 8u) == 0);
    /* steps with work: they are done, and then it ends */
    d = best(1, 3, 20000); printf("three busy steps first  %.3f ms, busy left %d\n", d, s_busy_passes); CHECK(s_busy_passes == 0);
    if (on) CHECK(d > 0.55 && d < 1.2); else CHECK(d > 3.2);
    /* work for longer than the slice: the deadline ends it */
    d = best(1, 1000, 20000); printf("work without end        %.3f ms\n", d); CHECK(d > 3.2 && d < 4.5);
    /* a frame cap leaves the time free: waits */
    s_free = 1; d = best(1, 0, 20000); printf("time left under a cap   %.3f ms\n", d); CHECK(d > 3.0); s_free = 0;
    /* the benchmark holds the clock (24 s of flight in 3): waits, or the city stays empty */
    s_held = 1; d = best(1, 0, 20000); printf("the benchmark's clock   %.3f ms\n", d); CHECK(d > 3.0); s_held = 0;
    /* a loading screen with the clock running: waits, and sees the load the moment it is ready */
    s_loading = 1; d = best(1, 0, 1500); printf("loading screen          %.3f ms\n", d); CHECK(d > 1.4 && d < 3.4); CHECK(!R32(W + 976u)); s_loading = 0;
    /* the clock stands still: waits until the queues are empty */
    st32(CLK + 0x48u, 0); d = best(1, 0, 8000); printf("clock stopped           %.3f ms\n", d); CHECK(d > 7.9); CHECK(!R32(W + 976u)); st32(CLK + 0x48u, 0x3F800000u);
    /* the blocking drain, also right after a slice that ended early */
    (void)slice(1, 0, 20000);
    d = drain(5000); printf("the blocking drain      %.3f ms\n", d); CHECK(d > 4.9 && d < 20.0);
    printf(s_fail ? "%d FAILED\n" : "all right (%d failed)\n", s_fail);
    return s_fail != 0;
}
