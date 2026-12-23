/* The far shadow cascade kept between frames (inf2_shadowcache.c): deaths and loads, in which nobody reads the kept map, do not
 * use up the faults that stop the reuse for the session; a draw engine that really loses maps still does. The real three hooks
 * over a view in a small guest memory; the draw engine is the test's: it reads the marker words as the real one gets them.
 *   clang -std=gnu17 -O1 -msse4.1 -I engine/include engine/libs/game/tests/test_shadowcache_loads.c -o t.exe -lm && t.exe */
#include <stdint.h>
static int64_t s_seconds = 1000;
#define SHC_NOW() s_seconds
#include "../inf2_shadowcache.c"

uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
volatile u32 g_shc_saves, g_shc_pins, g_shc_save_miss, g_shc_restores, g_shc_restore_hits, g_shc_restore_miss, g_shc_broken;
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
int inf2_rthread_overlap(void) { return 0; }
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; (void)f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }
static void submits(ppu_context* c) { c->gpr[3] = 1; }
static void nothing(ppu_context* c) { (void)c; }

enum { VIEW = 0x20000, ENT = 0x30000, WORD = 0x31000, G = 0x50000 };
static u32 s_reused, s_drawn;
static int s_bad;

/* read: somebody reads the map (play); loses: the draw engine has no copy when it is to serve one */
static void frames(u32 n, int read, int loses)
{
    static ppu_context c;
    static int armed;
    for (; n; n--) {
        c.thread_id = 1; c.lr = F_2F4E20_LO; c.gpr[3] = VIEW; c.gpr[4] = 0;
        W32(WORD, 0);
        h_2F4A8C(&c, submits);
        if (S.decision == 1) s_drawn++;
        if (S.decision == 2) s_reused++;
        c.gpr[3] = 0;
        h_CDE2C(&c, nothing);
        const u32 m = R32(WORD);
        if (armed) g_shc_save_miss++;               /* the clear that ends a kept pass nobody read */
        armed = m == MARK_SAVE && !read;
        if (m == MARK_RESTORE && loses) g_shc_restore_miss++;
    }
}
static void check(int ok, const char* what)
{
    printf("  [%s] %s: %u drawn, %u reused, faults %d\n", ok ? "ok" : "FAIL", what, s_drawn, s_reused, S.faults);
    s_bad += !ok;
    s_drawn = s_reused = 0;
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, 0x00B00000u);
    if (!vm_base) return 2;
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    W32(VIEW, VIEW_CLASS); W32(VIEW + 0x284u, 2);
    W32(0x009A1B24u, G - 0x10000u); W32(G - 15312u, VIEW);
    W32(VIEW + 0x780u, ENT); W32(VIEW + 0x784u, 1); W32(ENT + 0x38u, WORD); W32(ENT + 0x34u, 7);
    inf2_shadowcache_install();
    S.log = 0;

    frames(3000, 1, 0);
    check(s_reused > 1900, "play");
    for (int i = 0; i < 50; i++) { frames(159, 0, 0); s_drawn = s_reused = 0; frames(900, 1, 0); }
    check(s_reused > 500, "the play after 50 deaths, 900 frames apart");
    for (int i = 0; i < 50; i++) { frames(159, 0, 0); frames(120, 1, 0); frames(1, 1, 1); frames(4000, 1, 0); }
    s_drawn = s_reused = 0;
    frames(3000, 1, 0);
    check(s_reused > 1900 && S.faults < S.max_faults, "50 loads that each lose one served map, 4000 good frames apart");
    frames(3000, 1, 1);
    s_drawn = s_reused = 0;
    frames(3000, 1, 1);
    check(!s_reused && S.faults >= S.max_faults, "a draw engine that loses every map is not asked again");
    for (int i = 0, rest = 30; i < 6; i++, rest = rest < 480 ? rest * 2 : 480) {   /* it rests; each try that fails costs one picture */
        const u32 miss = g_shc_restore_miss;
        s_seconds += rest - 1; frames(100, 1, 1);
        const int early = s_reused != 0;
        s_seconds += 1; frames(3000, 1, 1);
        printf("  rest %d s: %u pictures lost\n", rest, g_shc_restore_miss - miss);
        check(!early && g_shc_restore_miss - miss == 1u && S.faults >= S.max_faults, "one try after the rest, one lost map, the next rest");
    }
    s_seconds += 480; frames(100, 1, 0); s_drawn = s_reused = 0; frames(3000, 1, 0);
    check(s_reused > 1900, "a draw engine that is well again: reused as before");
    frames(30000, 1, 0);
    check(S.faults == 0 && S.rests == 0, "and forgotten after a while");
    puts(s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
