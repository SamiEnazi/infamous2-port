/* The game's sort as inf2_dlogic.c does it (0x629138 with the CD174 order), when memory runs out: its three buffers grow
 * together, and one of them may not get its room. The buffers must stay valid (never a block that was given back), and
 * the list must come out in order each time, by this code or by the game's own sort. No game.
 *   clang -std=gnu17 -O1 -msse4.1 -w -I engine/include -Wl,-Xlink=/force:unresolved engine/libs/game/tests/test_dlogic_sort.c
 *         -o t.exe -lm && t.exe          (the rest of inf2_dlogic.c calls much of the engine, none of it from here: hence /force) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a realloc that always moves, can fail, and knows which blocks were given back */
static struct { unsigned char* p; size_t n; int live; } s_blk[512];
static int s_nblk, s_fail_at = -1, s_asked;
static int s_bad;
static int blk(const void* p) { for (int i = s_nblk; i-- > 0;) if (s_blk[i].p == p) return i; return -1; }
static void* test_realloc(void* old, size_t n)
{
    if (s_asked++ == s_fail_at) return NULL;
    unsigned char* p = (unsigned char*)malloc(n);
    memset(p, 0xA5, n);
    if (old) {
        const int i = blk(old);
        if (i < 0 || !s_blk[i].live) { if (s_bad++ < 5) printf("FAIL realloc of a block that was given back\n"); }
        else { memcpy(p, old, s_blk[i].n < n ? s_blk[i].n : n); s_blk[i].live = 0; memset(old, 0xDD, s_blk[i].n); }   /* (kept, so that its address stays its own) */
    }
    s_blk[s_nblk].p = p; s_blk[s_nblk].n = n; s_blk[s_nblk++].live = 1;
    return p;
}
#define realloc test_realloc
#include "../inf2_dlogic.c"
#undef realloc

uint8_t* vm_base; unsigned char g_ppu_st_pmap[1u << 20]; volatile int g_wws_crit_window;
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }

static int live(const void* p, size_t need) { const int i = blk(p); return i >= 0 && s_blk[i].live && s_blk[i].n >= need; }
static void st(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
enum { LIST = 0x10000, DESC = 0x20000, ITEMS = 0x100000, OBJS = 0x400000, MESH = 0x800000 };
static uint32_t s_game;                                /* times the game's own sort ran */
static uint32_t key(uint32_t it) { return R32(R32(it) + 0x5C); }
static void game_sort(ppu_context* c)
{
    const uint32_t b = (uint32_t)c->gpr[3], n = (uint32_t)c->gpr[4];
    s_game++;
    for (uint32_t i = 1; i < n; i++) for (uint32_t k = i; k && key(R32(b + 4 * k)) < key(R32(b + 4 * k - 4)); k--) {
        const uint32_t x = R32(b + 4 * k); st(b + 4 * k, R32(b + 4 * k - 4)); st(b + 4 * k - 4, x);
    }
}
static uint32_t s_r = 1; static uint32_t rnd(void) { s_r = s_r * 1664525u + 1013904223u; return s_r >> 8; }

int main(void)
{
    static ppu_context c;
    vm_base = (uint8_t*)calloc(1, 0x1000000);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    s_qsort = 1; s_qsort_chk = 0;
    st(DESC, 0x000CD174u);
    uint32_t n = 20, calls = 0, failed = 0, which[3] = { 0 }; int grows = 0;
    for (int round = 0; round < 80; round++) {
        const int w = n + 1 > s_qcap ? grows++ % 4 : 3;                     /* the 1st, 2nd or 3rd of the three; then none */
        s_fail_at = w < 3 ? s_asked + w : -1;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t it = ITEMS + 64 * i, ob = OBJS + 256 * i;
            st(LIST + 4 * i, it); st(it, ob); st(it + 4, i); st(ob + 0x5C, rnd() & 0xFFF); st(ob + 8, MESH); st(MESH + 0x24, MESH + 0x100);
        }
        const uint32_t game0 = s_game, asked0 = (uint32_t)s_asked;
        c.gpr[3] = LIST; c.gpr[4] = n; c.gpr[5] = 4; c.gpr[6] = DESC;
        hook_qsort(&c, game_sort);
        calls++;
        const int fail = s_fail_at >= 0 && (uint32_t)s_asked > asked0;
        failed += fail; if (fail) which[w]++;
        if ((s_game != game0) != fail) { s_bad++; printf("FAIL round %d: the game's sort %s\n", round, fail ? "did not run" : "ran"); }
        for (uint32_t i = 1; i < n; i++) if (key(R32(LIST + 4 * i)) < key(R32(LIST + 4 * i - 4))) { s_bad++; printf("FAIL round %d: not in order at %u\n", round, i); break; }
        if (s_qcap && !(live(s_qk, sizeof(qkey) * s_qcap) && live(s_qa, 4u * s_qcap) && live(s_qtmp, 4u * s_qcap))) {
            s_bad++; printf("FAIL round %d: a buffer is a block that was given back, or too small\n", round);
        }
        if (s_bad > 10) break;
        if (!fail) n += n / 4 + 3 < 200 ? n / 4 + 3 : 200;
        if (fail && round % 2) n = 10;                 /* a short list right after: it must use what is there */
        else if (n == 10) n = 21 + 20 * (uint32_t)round;
    }
    printf("dlogic sort: %u lists, %u times one of the buffers got no room (the first %u, the second %u, the third %u): %s\n", calls, failed, which[0], which[1], which[2], s_bad ? "FAILED" : "all right");
    return s_bad != 0 || !which[0] || !which[1] || !which[2];
}
