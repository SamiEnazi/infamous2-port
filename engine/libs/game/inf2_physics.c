/*
 * inf2_physics.c -- the physics step's scheduling (work/maps/physics-rewrite.md). Title knowledge for the
 * v1.04 EBOOT (PPU-41a7d047...); every guest address below is from that lift. Hook slots: cheats/hooks.txt
 * "[phys]".
 *
 *   0x4B902C physics_kick_body_jobs_and_wait_in_order(phys = world+51264), 2x a frame from the world tick:
 *            gathers the bodies, kicks one job 213/200 per body with pairs (0x4BB2D0: push + flush), then
 *            0x4B7AC4, then waits for each job in kick order and applies its output.
 *   0x29C23C physics_rebuild_broadphase_trees(phys), 2x a frame: the query drain 0x29A8EC, then 8 fresh trees.
 *   0x298FF4 the collision-query kick (module 220), ~57 a frame from the phase lists.
 *
 * PS3_PHYS_SPANS=1 (default on while a PS3_FTRACE timeline records): spans of kind 40 (ps3_ftrace.h):
 *   who = guest thread, a = 0 the whole 0x4B902C call, 1 0x4B7AC4, 2 one 0x4BB2D0 kick, 3 0x29C23C,
 *   4 one 0x298FF4 kick; b = the caller's lr.
 * PS3_PHYS_STATS=<s> (default 0 = off): a "[phys]" counters line every <s> seconds (us/frame per phase).
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_ftrace.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define PS3_FT_PHYS 40

extern uint8_t* vm_base;

static int s_spans, s_stats_s;
static volatile uint64_t s_ns[5], s_n[5], s_frames;

static inline void note(int k, uint32_t who, uint32_t lr, uint64_t t0, uint64_t t1)
{
    if (s_spans) ps3_ft_span(PS3_FT_PHYS, who, (uint32_t)k, lr, t0, t1);
    if (s_stats_s) { s_ns[k] += t1 - t0; s_n[k]++; }
}

#define TIMED_HOOK(name, k)                                                         \
    static void name(ppu_context* c, ppu_hook_body body)                            \
    {                                                                               \
        const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;          \
        const uint64_t t0 = ps3_ft_now();                                           \
        ppu_hook_call(c, body);                                                     \
        note(k, who, lr, t0, ps3_ft_now());                                         \
    }
static ppu_hook_fn s_prev_4BB2D0;
static void hook_4BB2D0_t(ppu_context* c, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;
    const uint64_t t0 = ps3_ft_now();
    if (s_prev_4BB2D0) s_prev_4BB2D0(c, body); else ppu_hook_call(c, body);
    note(2, who, lr, t0, ps3_ft_now());
}

/* PS3_PHYS_HELP=<bits> (wws_runner.c wws_phys_scope): 1 = in 0x4B902C the main thread runs any queued job of the
 * physics manager while it waits (it waits for all of them before it leaves); 2 = the same in 0x29C23C's query
 * drain. PS3_PHYS_FLUSHN=<n> (default 0 = off): 0x4B902C's kick loop publishes its kicks every n-th flush; the
 * rest goes out at 0x4B7AC4 (the step between the kicks and the waits) and at any wait. */
void wws_phys_scope(int help, int n);
uint64_t wws_phys_deferred(void);
static int s_help_bits, s_flushn;
static ppu_hook_fn s_prev_4B902C;     /* hooks set before these (natives/main: PS3_PC_PHYSSTEP and its check) */
static void hook_4B902C_t(ppu_context* c, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;
    const int scope = who == 1 && ((s_help_bits & 1) || s_flushn > 1);
    if (scope) wws_phys_scope(s_help_bits & 1, s_flushn);
    const uint64_t t0 = ps3_ft_now();
    if (s_prev_4B902C) s_prev_4B902C(c, body); else ppu_hook_call(c, body);
    note(0, who, lr, t0, ps3_ft_now());
    if (scope) wws_phys_scope(0, 0);
}
static void hook_4B7AC4_t(ppu_context* c, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;
    if (who == 1 && s_flushn > 1) wws_phys_scope(s_help_bits & 1, 0);   /* the deferred kicks go out now */
    const uint64_t t0 = ps3_ft_now();
    ppu_hook_call(c, body);
    note(1, who, lr, t0, ps3_ft_now());
}
static ppu_hook_fn s_prev_298FF4;     /* natives/main's PC kick (PS3_PC_QUERIES, native/sys6) when it was set first */
static void hook_298FF4_t(ppu_context* c, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;
    const uint64_t t0 = ps3_ft_now();
    if (s_prev_298FF4) s_prev_298FF4(c, body); else ppu_hook_call(c, body);
    note(4, who, lr, t0, ps3_ft_now());
}

/* PS3_PHYS_BPDIFF=1 (diagnostic, default off): how much the broadphase's input changes between rebuilds.
 * 0x29C23C's body list: [phys+208] = array of object pointers, [phys+212] = count. Per object o, the shapes at
 * [o+64] (32 bytes each, count [o+68]): +0x11 skip byte, +12 -> the transform array (64 bytes a transform, the
 * second one at +16's byte * 64), [shape]+0x54 -> the local bounds (32 bytes). The world AABB 0x29C23C inserts
 * (0x4E71AC) is a pure function of these bytes and the object's category, so an object whose hash is the same
 * as at the last rebuild inserts the same AABB. Counted: objects, objects with the same hash as last time,
 * whether the list (the insert order) is the same array as last time. */
static int s_bpdiff;
#define BP_CAP 8192u
static struct { uint32_t key, hash; } s_bp[BP_CAP];
static uint32_t s_bp_prev[4096], s_bp_prev_n, s_bp_used;
static volatile uint64_t s_bp_obj, s_bp_same, s_bp_calls, s_bp_order_same, s_bp_new;
static inline uint32_t gr32(uint32_t a) { const uint8_t* p = vm_base + a; return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline uint32_t fnv(uint32_t h, uint32_t a, uint32_t n)
{
    const uint8_t* p = vm_base + a;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static void bp_diff(uint32_t phys)
{
    const uint32_t arr = gr32(phys + 208), n = gr32(phys + 212);
    if (!arr || n > 4096) return;
    int order_same = n == s_bp_prev_n;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t o = gr32(arr + 4 * i);
        if (order_same && s_bp_prev[i] != o) order_same = 0;
        s_bp_prev[i] = o;
        uint32_t h = 2166136261u;
        const uint32_t sh = gr32(o + 64), ns = gr32(o + 68);
        for (uint32_t k = 0; k < ns && k < 64; k++) {
            const uint32_t s = sh + 32 * k;
            h = fnv(h, s + 0x10, 2);
            const uint32_t m = gr32(s + 12);
            if (m) { h = fnv(h, m, 64); const uint32_t j = vm_base[s + 16]; if (j) h = fnv(h, m + 64 * j, 64); }
            const uint32_t b = gr32(gr32(s) + 0x54);
            if (b) h = fnv(h, b, 32);
        }
        h = fnv(h, o + 20, 8);                         /* [o+20] != [o+24] selects the second transform */
        uint32_t slot = (o * 2654435761u) & (BP_CAP - 1);
        while (s_bp[slot].key && s_bp[slot].key != o) slot = (slot + 1) & (BP_CAP - 1);
        if (!s_bp[slot].key) { if (s_bp_used >= BP_CAP / 2) continue; s_bp_used++; s_bp[slot].key = o; s_bp_new++; }
        else if (s_bp[slot].hash == h) s_bp_same++;
        s_bp[slot].hash = h;
    }
    s_bp_prev_n = n;
    s_bp_obj += n; s_bp_calls++; s_bp_order_same += order_same;
}
static ppu_hook_fn s_prev_29C23C;     /* a hook set before this one (natives/main's PC version, PS3_PC_BROADPHASE) */
static void hook_29C23C_t(ppu_context* c, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)c->lr, who = (uint32_t)c->thread_id;
    if (s_bpdiff) bp_diff((uint32_t)c->gpr[3]);
    const int scope = who == 1 && (s_help_bits & 2);
    if (scope) wws_phys_scope(1, 0);
    const uint64_t t0 = ps3_ft_now();
    if (s_prev_29C23C) s_prev_29C23C(c, body); else ppu_hook_call(c, body);
    note(3, who, lr, t0, ps3_ft_now());
    if (scope) wws_phys_scope(0, 0);
}

#ifdef _WIN32
static DWORD WINAPI stats_main(LPVOID arg)
{
    (void)arg;
    static const char* const nm[5] = { "4B902C", "4B7AC4", "kicks", "broadphase", "qkicks" };
    uint64_t last[5] = { 0 }, lastn[5] = { 0 };
    for (;;) {
        Sleep((DWORD)s_stats_s * 1000u);
        char line[1024]; int o = 0;
        const uint64_t calls = s_n[0] - lastn[0];
        o += snprintf(line + o, sizeof line - o, "[phys] per 0x4B902C call (%llu calls):", (unsigned long long)calls);
        for (int k = 0; k < 5; k++) {
            const uint64_t dn = s_ns[k] - last[k], dc = s_n[k] - lastn[k];
            last[k] = s_ns[k]; lastn[k] = s_n[k];
            o += snprintf(line + o, sizeof line - o, " %s %.1f us (%llu)", nm[k],
                          calls ? dn / 1000.0 / (double)calls : 0.0, (unsigned long long)dc);
        }
        if (s_flushn > 1) {
            static uint64_t ld;
            const uint64_t d = wws_phys_deferred();
            o += snprintf(line + o, sizeof line - o, " | %llu flushes deferred", (unsigned long long)(d - ld));
            ld = d;
        }
        if (s_bpdiff) {
            static uint64_t lo, ls, lc, lord, lnew;
            const uint64_t dob = s_bp_obj - lo, dsa = s_bp_same - ls, dc = s_bp_calls - lc, dor = s_bp_order_same - lord, dn = s_bp_new - lnew;
            lo = s_bp_obj; ls = s_bp_same; lc = s_bp_calls; lord = s_bp_order_same; lnew = s_bp_new;
            o += snprintf(line + o, sizeof line - o, " | broadphase input: %llu rebuilds, %.1f objects each, %.1f%% unchanged since"
                          " the last rebuild, %llu new objects, insert order the same in %llu of %llu",
                          (unsigned long long)dc, dc ? (double)dob / dc : 0.0, dob ? 100.0 * dsa / dob : 0.0,
                          (unsigned long long)dn, (unsigned long long)dor, (unsigned long long)dc);
        }
        fprintf(stderr, "%s\n", line);
    }
    return 0;
}
#endif

void inf2_physics_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("PS3_PHYS_STATS");
    s_stats_s = e && *e ? atoi(e) : 0;
    e = getenv("PS3_PHYS_SPANS");
    s_spans = (e && *e) ? atoi(e) : (getenv("PS3_FTRACE") != NULL);
    e = getenv("PS3_PHYS_BPDIFF");
    s_bpdiff = e && *e == '1';
    e = getenv("PS3_PHYS_HELP");
    s_help_bits = e && *e ? atoi(e) : 0;
    e = getenv("PS3_PHYS_FLUSHN");
    s_flushn = e && *e ? atoi(e) : 0;
    if (s_spans || s_stats_s || s_bpdiff || s_help_bits || s_flushn > 1) {
        s_prev_4B902C = ppu_hook_get(0x004B902Cu);
        if (s_prev_4B902C == hook_4B902C_t) s_prev_4B902C = 0;
        ppu_hook_set(0x004B902Cu, hook_4B902C_t);
        ppu_hook_set(0x004B7AC4u, hook_4B7AC4_t);
        s_prev_4BB2D0 = ppu_hook_get(0x004BB2D0u);
        if (s_prev_4BB2D0 == hook_4BB2D0_t) s_prev_4BB2D0 = 0;
        ppu_hook_set(0x004BB2D0u, hook_4BB2D0_t);
        s_prev_29C23C = ppu_hook_get(0x0029C23Cu);
        if (s_prev_29C23C == hook_29C23C_t) s_prev_29C23C = 0;
        ppu_hook_set(0x0029C23Cu, hook_29C23C_t);
        s_prev_298FF4 = ppu_hook_get(0x00298FF4u);
        if (s_prev_298FF4 == hook_298FF4_t) s_prev_298FF4 = 0;
        ppu_hook_set(0x00298FF4u, hook_298FF4_t);
    }
#ifdef _WIN32
    if (s_stats_s > 0) CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
#endif
    fprintf(stderr, "[phys] spans %s, stats %ds, help %d (PS3_PHYS_HELP), flush every %d (PS3_PHYS_FLUSHN)\n",
            s_spans ? "on" : "off", s_stats_s, s_help_bits, s_flushn > 1 ? s_flushn : 1);
}
