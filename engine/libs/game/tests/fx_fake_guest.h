/* fx_fake_guest.h -- 16 MB of guest memory and stand-ins for what inf2_arcs.c and inf2_trails.c call in the game, for
 * test_inf2_arcs.c and test_inf2_trails.c. Included after the file under test. */
#include <math.h>
#define GUEST 0x1000000u
#define CHECK(c, ...) do { const int c_ = (c); printf("  [%s] ", c_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); s_bad += !c_; } while (0)
static int s_bad;
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st8(uint32_t ea, uint8_t v) { vm_base[ea] = v; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static uint32_t s_r = 4242u;
static uint32_t rnd(void) { s_r = s_r * 1664525u + 1013904223u; return s_r >> 8; }
static float frnd(float a, float b) { return a + (b - a) * (float)rnd() / 16777216.0f; }
static void W16t(uint32_t ea, uint32_t v) { vm_base[ea] = (uint8_t)(v >> 8); vm_base[ea + 1] = (uint8_t)v; }
static void WF4(uint32_t ea, float a, float b, float c, float d) { WF(ea, a); WF(ea + 4, b); WF(ea + 8, c); WF(ea + 12, d); }

static uint32_t s_nohook;                                                       /* a slot this lift does not have */
static struct { uint32_t a; ppu_hook_fn f; } s_hooks[16]; static int s_nhooks;
int ppu_hook_exists(uint32_t a) { return a != s_nohook; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { s_hooks[s_nhooks].a = a; s_hooks[s_nhooks++].f = f; return 1; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }
static ppu_context s_c;
static uint32_t s_broken;                                                       /* calls that did not leave the caller's registers alone */
static uint32_t call(uint32_t a, uint32_t r3, uint32_t r4)
{
    for (int i = 0; i < s_nhooks; i++) if (s_hooks[i].a == a) {
        s_c.gpr[1] = 0x300000u; s_c.lr = 0x1234u; s_c.gpr[3] = r3; s_c.gpr[4] = r4;
        s_hooks[i].f(&s_c, NULL);
        s_broken += s_c.gpr[1] != 0x300000u || s_c.lr != 0x1234u;
        return (uint32_t)s_c.gpr[3];
    }
    printf("no hook %08X\n", a); s_bad++;
    return 0;
}
/* a frame of the effects: the clock, the eye, the fades */
static void camera(uint32_t now, float eye_x, int fade)
{
    const uint32_t F = FX_FRAME;
    memset(vm_base + F, 0, 0x140);
    WF4(F, 0, 0, 1, 0);
    for (uint32_t k = 0; k < 4; k++) { WF(F + 0x10 + 20 * k, 1.0f); WF4(F + 0xA0 + 16 * k, 0, 0, 0, -1e9f); }
    WF4(F + 0x110, eye_x, 0, -20, 1); W32(F + 0x120, now); WF(F + 0x138, 1.0f);
    if (fade) { ppu_lean_st8(F + 0x7C, 1); ppu_lean_st8(F + 0x7D, 1); WF4(F + 0x60, 0.1f, 0.1f, 0.1f, 0.1f); WF(F + 0x74, 1); WF(F + 0x84, 0.01f); WF(F + 0x88, 1); WF(F + 0x90, 0.5f); }
    W32(FX_MAN + 0x1D0, 0x400000u);
}
