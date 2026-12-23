/* test_pc_debug_time.c -- the debug tool's hold on the game's time, on a made-up clock that does what the game's does.
 * clang -std=gnu17 -O2 -Wall -I engine/include tests/pc_debug/test_pc_debug_time.c -o t.exe */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../engine/libs/game/inf2_debug_time.c"
uint8_t* vm_base;
volatile int g_pc_debug_time, g_pc_debug_time_steps, g_pc_debug_time_now;
static int s_checks, s_wrong;
#define CHECK(x, ...) do { s_checks++; if (!(x)) { if (s_wrong++ < 30) { printf("WRONG line %d: %s: ", __LINE__, #x); printf(__VA_ARGS__); printf("\n"); } } } while (0)
/* 0x8908C: one factor, and the three products as 0x89008 makes them */
static void game_sets(int k, float v)
{
    if (get(C + 0x34 + 4u * (unsigned)k) == v) return;
    put(C + 0x34 + 4u * (unsigned)k, v);
    put(C + 0x30, get(C + 0x34));
    float p = 1; for (int i = 0; i < 6; i++) p = (float)((double)p * get(C + 0x34 + 4u * (unsigned)i)); put(C + 0x20, p);
    p = 1; for (int i = 0; i < 19; i++) p = (float)((double)p * get(C + 0x34 + 4u * (unsigned)i)); put(C + 0x10, p);
}
static void game_resets(void) { for (int i = 0; i < 19; i++) game_sets(i, 1.0f); }
/* the main thread's test, then the clock's step 0x89610: factor 12 is set in every one */
static float s_12 = 1.0f, s_world;
static void frame(void)
{
    if (g_pc_debug_time | g_pc_debug_time_now) inf2_debug_time_frame();
    game_sets(12, s_12);
    s_world = 0.016f * get(C + 0x10);
}
static int same_products(void)
{
    const float a = get(C + 0x10), b = get(C + 0x20); float p = 1, q = 1;
    for (int i = 0; i < 19; i++) { p *= get(C + 0x34 + 4u * (unsigned)i); if (i < 6) q *= get(C + 0x34 + 4u * (unsigned)i); }
    return a == p && b == q;
}
int main(void)
{
    vm_base = calloc(1, 0x01000000);
    for (int i = 0; i < 19; i++) put(C + 0x34 + 4u * (unsigned)i, 1.0f);
    put(C + 0x10, 1); put(C + 0x20, 1); put(C + 0x30, 1);
    static uint8_t before[0x100]; memcpy(before, vm_base + C, sizeof before);
    for (int i = 0; i < 5; i++) frame();
    CHECK(!memcmp(before, vm_base + C, sizeof before) && s_world == 0.016f, "nothing asked: nothing touched");
    g_pc_debug_time = PC_TIME_STOP; frame();
    CHECK(s_world == 0 && get(C + 0x20) == 0 && get(C + 0x30) == 1 && g_pc_debug_time_now == PC_TIME_STOP, "stands: world %f camera %f menus %f", s_world, get(C + 0x20), get(C + 0x30));
    CHECK(get(C + 0x48) == 1.0f, "the pause menu's own factor is not touched");
    g_pc_debug_time_steps = 3; int ran = 0; for (int i = 0; i < 10; i++) { frame(); ran += s_world > 0; }
    CHECK(ran == 3 && s_world == 0, "3 single frames: %d", ran);
    /* the game's pause and slow motion meanwhile */
    game_sets(5, 0); frame(); CHECK(s_world == 0, "pause menu"); game_sets(5, 1); frame(); CHECK(s_world == 0, "back from it: still ours");
    g_pc_debug_time = PC_TIME_QUARTER; frame(); CHECK(fabsf(s_world - 0.004f) < 1e-7f, "a quarter: %f", s_world);
    s_12 = 0.5f; game_sets(16, 0.3f); frame(); CHECK(fabsf(s_world - 0.016f * 0.25f * 0.5f * 0.3f) < 1e-8f && same_products(), "with the game's slow motion: %f", s_world);
    g_pc_debug_time = PC_TIME_NORMAL; frame(); CHECK(fabsf(s_world - 0.016f * 0.15f) < 1e-7f && !g_pc_debug_time_now && get(C + 0x38) == 1.0f, "let go: %f", s_world);
    s_12 = 1; game_sets(16, 1); frame(); CHECK(!memcmp(before, vm_base + C, sizeof before), "as it was, to the bit");
    /* a load while it stands */
    g_pc_debug_time = PC_TIME_STOP; frame(); g_pc_debug_time_steps = 2; game_resets(); frame();
    CHECK(s_world == 0.016f && g_pc_debug_time == PC_TIME_NORMAL && !g_pc_debug_time_steps && !g_pc_debug_time_now, "a load lets go");
    /* not the clock we know */
    put(C + 0x50, NAN); g_pc_debug_time = PC_TIME_STOP; memcpy(before, vm_base + C, sizeof before); inf2_debug_time_frame();
    CHECK(!memcmp(before, vm_base + C, sizeof before) && g_pc_debug_time_now == PC_TIME_NOT_KNOWN, "no number: hands off");
    put(C + 0x50, 1); put(C + 0x38, 0.7f); memcpy(before, vm_base + C, sizeof before); for (int i = 0; i < 3; i++) inf2_debug_time_frame();
    CHECK(!memcmp(before, vm_base + C, sizeof before) && g_pc_debug_time_now == PC_TIME_NOT_KNOWN, "somebody else's factor is left alone");
    put(C + 0x38, 1); inf2_debug_time_frame(); CHECK(!g_pc_debug_time_now, "known again");
    /* anything, in any order: never a number that is none, the products always fit */
    unsigned r = 3; for (int k = 0; k < 200000; k++) {
        r = r * 1664525u + 1013904223u; const unsigned a = r >> 24;
        if (a < 40) g_pc_debug_time = (int)(a % 3); else if (a < 60) g_pc_debug_time_steps = (int)(a % 4); else if (a < 90) { const int slot = (int)(r >> 12) % 19; if (slot != 1) game_sets(slot, (float)((r >> 4) % 9) * 0.25f); } else if (a < 92) game_resets();
        frame(); CHECK(isfinite(s_world) && s_world >= 0 && same_products(), "step %d", k);
        CHECK(get(C + 0x38) == 0.0f || get(C + 0x38) == 0.25f || get(C + 0x38) == 1.0f, "ours is %f", get(C + 0x38));
    }
    printf("%d checks, %d wrong\n", s_checks, s_wrong);
    return s_wrong != 0;
}
