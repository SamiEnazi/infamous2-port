/* The world clock itself (engine/libs/game/inf2_worldclock.c) over a small guest memory, for test_clock.cpp: what of the game
 * it reads (the clocks, a camera, Cole, objects of some class at some place) and nothing else. */
#include "../../engine/libs/game/inf2_worldclock.c"

uint8_t* vm_base;
volatile uint32_t g_inf2_ped_mgr;
unsigned char g_ppu_st_pmap[1u << 20];
static double s_ms;
unsigned long long ps3_ms_now(void) { return (unsigned long long)s_ms; }
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { *(u32u*)(vm_base + ea) = __builtin_bswap32(v); }
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; (void)f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { (void)c; (void)b; }

static void P32(uint32_t ea, uint32_t v) { *(u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static void PF(uint32_t ea, float f) { P32(ea, asu(f)); }
#define COLE 0x00F00000u
#define CAMERA 0x00F10000u
static uint32_t vt_of(int id) { return 0x00941000u + (uint32_t)id * 0x20u; }
static int yes(void) { return 1; }
static uint64_t s_tb = 79800000ull * 100;

void world_place(uint32_t o, float x, float y) { PF(o + 0xE0, x); PF(o + 0xE4, y); PF(o + 0xE8, 0); }
void world_object(uint32_t o, int id, float x, float y)
{
    memset(vm_base + o, 0, 0x2000);
    P32(o, vt_of(id)); world_place(o, x, y);
    P32(o + 0xFC, 1); P32(o + 0x128, o + 0x1C00u); P32(o + 0x1C50, o);          /* one piece, no skin */
    if (id == 9) { P32(o + 0x12B0, 30); P32(o + 0x12AC, 0x2D4); PF(o + 0x7F0, 100.0f); }
}
void world_cole(float x, float y) { PF(COLE + 0x1560, x); PF(COLE + 0x1564, y); PF(CAMERA + 0x89F0, x - 500.0f); PF(CAMERA + 0x89F4, y); }
void world_tick(float real, float speed)                /* 0x89610 */
{
    s_tb += (uint64_t)((double)real * 79800000.0) + 1u;
    P32(CLOCK + 0xE0, (uint32_t)(s_tb >> 32)); P32(CLOCK + 0xE4, (uint32_t)s_tb);
    PF(CLOCK, real);
    for (uint32_t k = 0; k < 3; k++) { PF(CLOCK + 0x08 + 16 * k, real * speed); PF(CLOCK + 0x10 + 16 * k, speed); }
    s_ms += real * 1000.0;
    ps3_title_view_mark(1, (unsigned long long)s_ms);
    wc_frame();
}
uint32_t world_every(int tier) { return s_every[tier]; }
uint32_t world_groups(void) { return (uint32_t)g_live; }
void world_make(void)
{
    vm_base = calloc(1, 0x02000000);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    static const int ids[] = {9, 61, 68, 83, 90, 0};
    for (const int* p = ids; *p; p++) {
        const uint32_t id = (uint32_t)*p, base = 0x009B9AACu, code = 0x20000u + 32u * id, desc = 0x00950000u + 8u * id, rec = 0x00980000u + 72u * id;
        P32(TOC - 0x77FCu, base); P32(base + 4u * id, rec); P32(rec + 4, id);
        P32(code, 0xFBC1FFF0u); P32(code + 4, 0x83C28804u); P32(code + 8, 0x807E0000u | 4u * id); P32(code + 12, 0xEBC1FFF0u); P32(code + 16, 0x4E800020u);
        P32(desc, code); P32(vt_of((int)id) + 0x10u, desc);
    }
    P32(COLE_AT, COLE); P32(CAMERA_AT, CAMERA);
    /* the camera looks along x, 45 degrees to each side, 20 up and down */
    const float h = 0.785398f, v = 0.35f;
    PF(CAMERA + 0x70, 1);
    const float n[4][3] = { { sinf(h), cosf(h), 0 }, { sinf(h), -cosf(h), 0 }, { sinf(v), 0, cosf(v) }, { sinf(v), 0, -cosf(v) } };
    for (int p = 0; p < 4; p++) for (int k = 0; k < 4; k++) PF(CAMERA + 0x200 + 16 * p + 4 * k, k < 3 ? n[p][k] : 0.0f);
    PF(CAMERA + 0x2AC, 0.36f);
    world_cole(0, 0);
    s_said = 1e18;
    wc_blending(yes, yes);
}
