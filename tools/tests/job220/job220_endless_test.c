/* Job 220 (the segment queries against the collision world) on a small world made here: a healthy one is answered with the
 * right hit; one whose trees lead back into themselves is answered with "nothing hit" instead of never.
 *   sh tools/tests/job220/run.sh */
#include "../../../engine/libs/spurs/native_jobs/job220.c"
#include <math.h>

enum { SIZE = 0x100000, LIST = 0x1000, HDR = 0x1100, SEGS = 0x1200, CURSOR = 0x1300, STATUS = 0x1400, OUT = 0x2000, OUT_END = 0x3000,
       PAGE0 = 0x4000, PAGE1 = 0x5000, REC = 0x6000, CC = 0x6100, AA = 0x6200, BB = 0x6300, TT = 0x6400, NODES = 0x7000, PLANES = 0x8000 };
static uint8_t s_mem[SIZE] __attribute__((aligned(128)));
static int s_bad, s_puts;
#define CHECK(c, ...) do { const int c_ = (c); printf("  [%s] ", c_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); fflush(stdout); s_bad += !c_; } while (0)

static const uint8_t* t_read(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; return ea >= 0x1000 && ea < SIZE && n <= SIZE - ea ? s_mem + ea : NULL; }
static void t_put(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t n, const uint8_t* dc) { (void)nj; (void)dc; s_puts++; if (ea < SIZE && n <= SIZE - ea) memcpy(s_mem + ea, src, n); else s_bad++; }
static uint32_t t_add(wws_njob* nj, uint32_t ea, uint32_t v) { (void)nj; const uint32_t o = R32(s_mem + ea); P32(s_mem + ea, o + v); return o; }

static void w32(uint32_t ea, uint32_t v) { P32(s_mem + ea, v); }
static void w16(uint32_t ea, uint32_t v) { s_mem[ea] = (uint8_t)(v >> 8); s_mem[ea + 1] = (uint8_t)v; }
static void wf(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); w32(ea, u); }
static float rf(uint32_t ea) { const uint32_t u = R32(s_mem + ea); float f; memcpy(&f, &u, 4); return f; }
static void f4(uint32_t ea, float a, float b, float c, float d) { wf(ea, a); wf(ea + 4, b); wf(ea + 8, c); wf(ea + 12, d); }
static void unit(uint32_t ea) { f4(ea, 1, 0, 0, 0); f4(ea + 16, 0, 1, 0, 0); f4(ea + 32, 0, 0, 1, 0); f4(ea + 48, 0, 0, 0, 1); }
/* a node of a tree page: its box is the whole world */
static void node(uint32_t ea, uint32_t kind, uint32_t size, uint32_t word)
{
    f4(ea, -100, -100, -100, 0); f4(ea + 16, 100, 100, 100, 0);
    s_mem[ea + 12] = (uint8_t)kind; s_mem[ea + 13] = 0xFF; w16(ea + 14, size); w32(ea + 28, word);
}
static void bsp(uint32_t n, float x, float w, int in, int out)          /* outside where x * X > w */
{
    f4(PLANES + 16 * n, x, 0, 0, w);
    w16(NODES + 6 * n, n); w16(NODES + 6 * n + 2, (uint32_t)in & 0xFFFFu); w16(NODES + 6 * n + 4, (uint32_t)out & 0xFFFFu);
}

/* the healthy world: a root page, a second page, in it one object, solid where -1 < x < 1; the query: from x -5 to 5 */
static void world(void)
{
    memset(s_mem, 0, SIZE);
    w32(LIST, 0x90); w32(LIST + 4, HDR); w32(LIST + 8, 32); w32(LIST + 12, SEGS);
    unit(HDR);
    w32(HDR + 0x5C, 1); w32(HDR + 0x6C, PAGE0); w32(HDR + 0x70, 1); w32(HDR + 0x78, CURSOR); w32(HDR + 0x7C, OUT_END); w32(HDR + 0x80, STATUS);
    f4(SEGS, -5, 0, 0, 1); f4(SEGS + 16, 5, 0, 0, 1);
    w32(CURSOR, OUT);
    memset(s_mem + STATUS, 0xEE, 16);
    node(PAGE0, 0, 1, PAGE1);
    node(PAGE1, 1, 0, REC >> 5);
    w32(REC, CC); w32(REC + 4, BB); w32(REC + 8, AA); w32(REC + 12, TT);
    w32(CC + 0x30, NODES); w32(CC + 0x34, PLANES); w16(CC + 0x38, 0);
    unit(TT);
    bsp(0, 1, 1, 1, -1); bsp(1, -1, 1, -1, -1);
}
static int query(void)
{
    static wws_njob nj;
    memset(&nj, 0, sizeof nj);
    nj.module = 220; nj.read = t_read; nj.put = t_put; nj.atomic_add = t_add;
    nj.buf[1] = (wws_nbuf){ .ea = LIST, .size = 24, .used = 1, .load = 1, .list = 1 };
    s_puts = 0;
    const int r = wws_nmod_220.run(&nj);
    if (!r) printf("  (declined, reason bits 0x%X)\n", nj.fallback);
    return r;
}
static void healthy(const char* what)
{
    const int r = query();
    const uint32_t hit = R32(s_mem + STATUS + 12);
    CHECK(r == 1 && R32(s_mem + STATUS) == 1 && R32(s_mem + STATUS + 4) == 0 && R32(s_mem + STATUS + 8) == OUT && R32(s_mem + OUT) == hit, "%s: one hit", what);
    CHECK(hit >= OUT && hit + 96 <= OUT_END && fabsf(rf(hit + 32) - 0.4f) < 1e-4f && fabsf(rf(hit + 80) - 0.6f) < 1e-4f && fabsf(rf(hit) + 1) < 1e-3f
          && R32(s_mem + hit + 36) == REC, "%s: in at 0.4 of the way, out at 0.6, of the right object", what);
}
static void cut_off(const char* what)
{
    static const uint8_t none[16];
    const int r = query();
    CHECK(r == 1 && !memcmp(s_mem + STATUS, none, 16) && s_puts == 1 && R32(s_mem + CURSOR) == OUT, "%s: answered, nothing hit, nothing else written", what);
}

int main(int argc, char** argv)
{
    const int only = argc > 1 ? atoi(argv[1]) : 0;                      /* (one case alone, to show an endless one) */
    if (!only || only == 1) { world(); healthy("a healthy world"); }
    if (!only || only == 2) { world(); node(PAGE1, 0, 1, PAGE0); cut_off("a page whose child is the page above it"); }
    if (!only || only == 3) {
        world(); node(PAGE0, 2, 48, PAGE1);                              /* a nested tree's page: 16 bytes of header, one node */
        memset(s_mem + PAGE1, 0, 48); w32(PAGE1 + 12, 1); node(PAGE1 + 16, 2, 48, PAGE1);
        cut_off("a nested tree that holds itself");
    }
    if (!only || only == 4) { world(); bsp(0, 1, -10, -1, 0); cut_off("a BSP node that leads to itself"); }
    if (!only || only == 5) { world(); bsp(0, 1, -10, -1, 1); bsp(1, -1, 10, 0, 0); cut_off("two BSP nodes that lead to each other"); }
    if (!only || only == 6) {
        /* the longest chain the 15 bits can name: every node of it is needed to find the hit */
        world(); w32(CC + 0x34, PLANES); w32(CC + 0x30, 0x40000);
        f4(PLANES + 32, 1, 0, 0, -10);
        for (uint32_t i = 0; i < 32766; i++) { w16(0x40000 + 6 * i, 2); w16(0x40000 + 6 * i + 2, 0xFFFF); w16(0x40000 + 6 * i + 4, i + 1); }
        w16(0x40000 + 6 * 32766, 0); w16(0x40000 + 6 * 32766 + 2, 32767); w16(0x40000 + 6 * 32766 + 4, 0xFFFF);
        w16(0x40000 + 6 * 32767, 1); w16(0x40000 + 6 * 32767 + 2, 0xFFFF); w16(0x40000 + 6 * 32767 + 4, 0xFFFF);
        healthy("a BSP tree 32768 nodes deep");
    }
    if (!only || only == 1) { world(); healthy("a healthy world after them"); }
    printf("job 220, endless trees: %s\n", s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
