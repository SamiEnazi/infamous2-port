/* inf2_debug_time.c -- the debug tool's hold on the game's time: stop, one frame, a quarter of the speed. Title knowledge for the
 * v1.04 EBOOT.
 *
 * Through the game's own mechanism. Its clock C = 0x00A2C500 has 19 factors at +0x34, one for each reason to change the speed
 * (0x8908C sets one, 0x89008 multiplies them: +0x30 menus' animations = the first, +0x20 cameras = the first 6, +0x10 the world =
 * all). The pause menu sets number 5 to 0; the main loop then leaves the world out by itself, and the PC code sees a frame
 * length of 0 as it does in that menu. Number 1 has the same reach and nobody sets it (the 37 calls of 0x8908C were read: 0, 2..5,
 * 11..18, and 0x892F8, which puts all of them to 1 when a game starts or loads). It is ours; nothing else of the clock is
 * touched but the two products, made again as 0x89008 makes them.
 *
 * Main thread, at the end of its frame (inf2_rthread.c's hook on 0x2BBDE0), before the clock's next step 0x89610. When the factor is
 * not what was left there, the game began anew: the hold is given up. */
#include "../../include/ps3emu/pc_debug.h"
#include <string.h>

extern uint8_t* vm_base;
typedef uint32_t __attribute__((aligned(1))) dt_u32;
#define C 0x00A2C500u
enum { FACTORS = 19, CAMERA_FACTORS = 6, OURS = 1 };
static float get(uint32_t at) { const uint32_t u = __builtin_bswap32(*(volatile const dt_u32*)(vm_base + at)); float f; memcpy(&f, &u, 4); return f; }
static void put(uint32_t at, float f) { uint32_t u; memcpy(&u, &f, 4); *(volatile dt_u32*)(vm_base + at) = __builtin_bswap32(u); }

void inf2_debug_time_frame(void)
{
    static float left = 1.0f;                           /* what number 1 has since the last look */
    float f[FACTORS], want;
    for (int i = 0; i < FACTORS; i++) {
        f[i] = get(C + 0x34u + 4u * (uint32_t)i);
        if (!(f[i] >= 0.0f && f[i] <= 64.0f)) { g_pc_debug_time_now = PC_TIME_NOT_KNOWN; return; }    /* not the clock as it is known: hands off */
    }
    if (f[OURS] != left) {                              /* the game put it back to 1: a load, a new start */
        g_pc_debug_time = PC_TIME_NORMAL;
        __atomic_store_n(&g_pc_debug_time_steps, 0, __ATOMIC_RELAXED);
        if (f[OURS] != 1.0f) { g_pc_debug_time_now = PC_TIME_NOT_KNOWN; return; }      /* somebody else's after all: hands off until it is 1 again */
        left = 1.0f;
    }
    const int ask = g_pc_debug_time;
    int steps = __atomic_load_n(&g_pc_debug_time_steps, __ATOMIC_ACQUIRE);
    if (ask == PC_TIME_STOP) {
        want = 0.0f;
        if (steps > 0) { __atomic_sub_fetch(&g_pc_debug_time_steps, 1, __ATOMIC_ACQ_REL); want = 1.0f; }       /* the next frame runs */
    } else {
        want = ask == PC_TIME_QUARTER ? 0.25f : 1.0f;
        if (steps) __atomic_store_n(&g_pc_debug_time_steps, 0, __ATOMIC_RELAXED);
    }
    if (want != left) {
        f[OURS] = left = want;
        put(C + 0x34u + 4u * OURS, want);
        float p = 1.0f;
        for (int i = 0; i < FACTORS; i++) {
            p *= f[i];
            if (i == CAMERA_FACTORS - 1) put(C + 0x20u, p);
        }
        put(C + 0x10u, p);
    }
    g_pc_debug_time_now = ask;
}
