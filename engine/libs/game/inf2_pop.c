/*
 * inf2_pop.c -- (spoons2) small-spoons item 10: the street population follows Detail distance
 * (work/maps/small-spoons/PLAN-5-7-9-10.md item 10; CENSUS.md H9, P2-P5, P8, P11, P13, P16, P18).
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...), static, read in the code (fn map + disassembly).
 *
 * The game's numbers ("High (100%)" in the maintainer's words = the menu's Normal, Detail distance x1.0):
 *   moving traffic   0x003BA7F8 (r3 = the traffic manager T, once a frame from the main loop 0x1EF000):
 *                    target = sum of 7 scheme records at [T+112] (24 bytes: +0 target, +4 live; sums 0x3B6D08 /
 *                    0x3B6CD4) = 16; a new car while target > live (0x3B8FE4 picks a scheme with live < its
 *                    target and grows the car slots [T+464] / [T+480] itself when they are full);
 *                    TRAFFIC_RADIUS float [T+320] = 14000 (140 m; set by 0x3B7A98, read in 0x3BA7F8).
 *   parked cars      0x002E6484 (r3 = the parked spawner S): AUTO_MAX [S+160] = 50 (0x2E17BC), live [S+292];
 *                    despawn beyond the float at 0x009AA24C = 19000 (190 m; only reader 0x2E6484, lfs at 0x2E6754).
 *   walker ramp      0x002E46E8 (r3 = the pedestrian manager P): the allowed street count climbs
 *                    [P+6592] += dt x the float at 0x009AA1E4 = 5.0 (5 a second; only reader 0x2E46E8, lfs at
 *                    0x2E4A20) up to the density level's count (P2).
 * Missions (who counts cars / people):
 *   - The 7 traffic targets are set only by the traffic class's SET_VEHICLE_SCHEME property (record 0x0097C978 ->
 *     0x51F0F0 -> 0x3B77F8), the same property route the level data and the scripts use; it cannot tell a
 *     mission's scheme from the ambient one. AUTO_MAX is a property too (record 0x0097C5FC).
 *   - The walkers' level is clamped by the running mission's PED_DENSITY ([M+0xA0]) and PED_MAX (0x3D7340,
 *     [missionmgr+3480]) in 0x2E0ABC; M = [[0x009AA134] + 0x7C] (0x2E0ABC: lwz r10,-0x7FDC(r30); lwz r11,0x7C(r10);
 *     r30 = 0x009B2110), 0 = no mission running.
 *   So while a mission runs (M != 0) nothing here writes anything: its schemes, AUTO_MAX, radii and the ramp are
 *   the game's. Disabled spawning ([T+552] > 0, scripts' "no traffic") stays the game's in any case (v97 = 0).
 * What this does (PS3_POP_DETAIL=1, default; 0 = never; the factor k = Detail distance, PS3RECOMP_DETAIL_DISTANCE,
 * re-read once a second: low 0.7 / normal 1.0 / high 1.5 / ultra 2.5 or the slider's number, 0.25..2.5):
 *   k <= 1.0 or a mission: nothing is written (Low keeps PS3_CROWD_DENSITY, cheats.cpp, as before).
 *   k > 1.0, no mission: for each call only (the game's values are put back after it unless the call changed them):
 *     radii  -- TRAFFIC_RADIUS x k, the parked despawn radius x k (cars appear and vanish farther away);
 *     counts -- the 7 traffic targets x k (sum rounded, largest remainders), AUTO_MAX x k, the walker ramp x k;
 *               the governor: while inf2_frame_over_target() (inf2_frame.c) the counts stay the game's (no new
 *               extras; nothing is removed: the game only spawns below its target, never culls to it). The radii
 *               stay scaled then (shrinking them would release cars beyond the game's radius).
 *   The walkers' live count is not raised: the data's count (100 at level 6) and the allowance [P+6732] are far
 *   above the 34-38 the spawn-point job (P8, kicked through 0x291214; its pick radius lives in the SPU job's code)
 *   supplies, so only the ramp (how fast an emptied street refills) follows k.
 * Counters (stderr, every 30 s and at exit): "[spoons2] population <when>: ..." live cars vs target, parked cars,
 * live walkers (entries of [P+0x180] with a walker), frames with the counts scaled / held by the governor / in a
 * mission, the factor in force.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/inf2_frame.h"
#include "../../include/ps3emu/ps3_settings.h"   /* ps3_setting_read */
#include "../../include/ps3emu/pc_bench.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

extern uint8_t* vm_base;
void ppu_lean_st32(uint32_t ea, uint32_t v);

typedef uint32_t __attribute__((aligned(1))) pop_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const pop_u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { ppu_lean_st32(ea, v); }
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

enum {
    FN_TRAFFIC = 0x003BA7F8u, FN_PARKED = 0x002E6484u, FN_PEDS = 0x002E46E8u,
    K_RAMP = 0x009AA1E4u, K_RAMP_V = 0x40A00000u,      /* 5.0f */
    K_PARK_R = 0x009AA24Cu, K_PARK_R_V = 0x46947000u,  /* 19000.0f */
    MISSION_SLOT = 0x009AA134u, MISSION_OFF = 0x7Cu,
    T_SCHEMES = 112u, T_RADIUS = 320u, T_DISABLED = 552u, S_AUTO_MAX = 160u, S_LIVE = 292u, P_LIST = 0x180u, P_LIST_N = 0x184u,
};

static double now_ms(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}

/* ---- the factor: Detail distance, re-read once a second (the menu writes the variable, ps3_settings.h) ---------- */
static int s_on = 1;                 /* PS3_POP_DETAIL */
static float s_detail = 1.0f;
static double s_detail_at = -1e9;
static float parse_detail(const char* v)
{
    float k = 1.0f;
    if (v && *v) {
        if (!strcmp(v, "low")) k = 0.7f;
        else if (!strcmp(v, "normal")) k = 1.0f;
        else if (!strcmp(v, "high")) k = 1.5f;
        else if (!strcmp(v, "ultra")) k = 2.5f;
        else { k = (float)atof(v); if (!(k > 0.0f)) k = 1.0f; }
    }
    if (k < 0.25f) k = 0.25f;   /* cheats.cpp kLodMin..kLodMax */
    if (k > 2.5f) k = 2.5f;
    return k;
}
static void refresh_detail(void)
{
    const double t = now_ms();
    if (t - s_detail_at < 1000.0) return;
    s_detail_at = t;
    char b[32];
    const float k = parse_detail(ps3_setting_read("PS3RECOMP_DETAIL_DISTANCE", b, sizeof b));
    if (k != s_detail) {
        s_detail = k;
        if (s_on)
            fprintf(stderr, "[spoons2] population: Detail distance x%.2f -> %s\n", (double)k,
                    k > 1.0f ? "traffic, parked cars and the walker ramp scale with it" : "the game's numbers");
    }
}

/* the frame's state, worked out by whichever hook runs first in a frame (all three run on the game's thread) */
typedef struct { float kr, kc; int mission, held; } PopState;
static PopState pop_state(void)
{
    PopState s = { 1.0f, 1.0f, 0, 0 };
    refresh_detail();
    const uint32_t h = R32(MISSION_SLOT);
    s.mission = gptr(h) && R32(h + MISSION_OFF) != 0;
    if (!s_on || s.mission || !(s_detail > 1.0f)) return s;
    s.kr = s_detail;
    if (inf2_frame_over_target()) s.held = 1;
    else s.kc = s_detail;
    return s;
}

/* ---- counters --------------------------------------------------------------------------------------------------- */
enum { C_FRAMES, C_SCALED, C_HELD, C_MISSION, C_CARS, C_CARS_MAX, C_TGT, C_TGT_GAME, C_PARK_N, C_PARK, C_PARK_MAX,
       C_PARK_CAP, C_PARK_CAP_GAME, C_PED_N, C_PEDS, C_PEDS_MAX, C_N };
static long long s_win[C_N], s_all[C_N];
static volatile uint32_t s_kc_bits = 0x3F800000u, s_kr_bits = 0x3F800000u;   /* last factors in force (floats) */
static inline void add(int i, long long v) { __atomic_fetch_add(&s_win[i], v, __ATOMIC_RELAXED); __atomic_fetch_add(&s_all[i], v, __ATOMIC_RELAXED); }
static inline void peak(int i, long long v)
{
    if (v > __atomic_load_n(&s_win[i], __ATOMIC_RELAXED)) __atomic_store_n(&s_win[i], v, __ATOMIC_RELAXED);
    if (v > __atomic_load_n(&s_all[i], __ATOMIC_RELAXED)) __atomic_store_n(&s_all[i], v, __ATOMIC_RELAXED);
}
static void print_line(const char* when, long long* c)
{
    long long v[C_N];
    for (int i = 0; i < C_N; i++) v[i] = c == s_win ? __atomic_exchange_n(&c[i], 0, __ATOMIC_RELAXED) : __atomic_load_n(&c[i], __ATOMIC_RELAXED);
    const double f = v[C_FRAMES] > 0 ? (double)v[C_FRAMES] : 1.0;
    const double pn = v[C_PARK_N] > 0 ? (double)v[C_PARK_N] : 1.0, wn = v[C_PED_N] > 0 ? (double)v[C_PED_N] : 1.0;
    fprintf(stderr, "[spoons2] population %s: Detail x%.2f, now counts x%.2f radii x%.2f; frames %lld: counts scaled %lld, "
            "held by the governor %lld, in a mission %lld; cars live avg %.1f max %lld / target avg %.1f (game's %.1f); "
            "parked avg %.1f max %lld / max avg %.1f (game's %.1f); walkers avg %.1f max %lld\n",
            when, (double)s_detail, (double)u2f(s_kc_bits), (double)u2f(s_kr_bits), v[C_FRAMES], v[C_SCALED], v[C_HELD], v[C_MISSION],
            v[C_CARS] / f, v[C_CARS_MAX], v[C_TGT] / f, v[C_TGT_GAME] / f,
            v[C_PARK] / pn, v[C_PARK_MAX], v[C_PARK_CAP] / pn, v[C_PARK_CAP_GAME] / pn, v[C_PEDS] / wn, v[C_PEDS_MAX]);
}
#ifdef _WIN32
static DWORD WINAPI stats_main(LPVOID a) { (void)a; for (;;) { Sleep(30000); print_line("30s", s_win); } return 0; }
#else
static void* stats_main(void* a) { (void)a; for (;;) { sleep(30); print_line("30s", s_win); } return NULL; }
#endif
static void at_exit(void) { print_line("at exit (whole run)", s_all); }

/* ---- moving traffic (0x3BA7F8) ------------------------------------------------------------------------------------ */
static ppu_hook_fn s_prev_traffic, s_prev_parked, s_prev_peds;
static int scale_targets(const uint32_t* t, uint32_t* o, float k)   /* sum x k rounded, spread by largest remainder */
{
    int sum = 0, base = 0;
    float fr[7];
    for (int i = 0; i < 7; i++) {
        if (t[i] > 1000u) return 0;    /* not a target: leave the records alone */
        sum += (int)t[i];
        const float x = (float)t[i] * k;
        o[i] = (uint32_t)floorf(x);
        fr[i] = t[i] ? x - (float)o[i] : -1.0f;
        base += (int)o[i];
    }
    for (int left = (int)floorf((float)sum * k + 0.5f) - base; left > 0; left--) {
        int best = -1;
        for (int i = 0; i < 7; i++) if (fr[i] >= 0.0f && (best < 0 || fr[i] > fr[best])) best = i;
        if (best < 0) break;
        o[best]++; fr[best] = -1.0f;
    }
    return 1;
}
static int s_empty;                             /* PS3_BENCH_EMPTY=1: no new cars (benchmark pictures) */
static void hook_traffic(ppu_context* c, ppu_hook_body b)
{
    const uint32_t tm = (uint32_t)c->gpr[3];
    uint32_t off0 = 0, off1 = 0;
    if (s_empty && gptr(tm)) { off0 = R32(tm + T_DISABLED); off1 = (int32_t)off0 > 0 ? off0 : 1u; W32(tm + T_DISABLED, off1); }
    const PopState s = pop_state();
    s_kc_bits = f2u(s.kc); s_kr_bits = f2u(s.kr);
    const uint32_t r = gptr(tm) ? R32(tm + T_SCHEMES) : 0;
    uint32_t tg[7] = {0}, sc[7] = {0}, radg = 0, radn = 0;
    int scaled = 0, game_sum = 0;
    if (gptr(r)) for (int i = 0; i < 7; i++) { tg[i] = R32(r + 24u * (uint32_t)i); game_sum += (int)tg[i]; }
    if (s.kr > 1.0f && gptr(r)) {
        radg = R32(tm + T_RADIUS);
        const float f = u2f(radg);
        if (f > 0.0f && f < 1.0e6f) { radn = f2u(f * s.kr); W32(tm + T_RADIUS, radn); }
        if (s.kc > 1.0f && scale_targets(tg, sc, s.kc)) {
            for (int i = 0; i < 7; i++) if (sc[i] != tg[i]) W32(r + 24u * (uint32_t)i, sc[i]);
            scaled = 1;
        }
    }
    if (s_prev_traffic) s_prev_traffic(c, b); else ppu_hook_call(c, b);
    if (off1 && R32(tm + T_DISABLED) == off1) W32(tm + T_DISABLED, off0);
    if (radn && R32(tm + T_RADIUS) == radn) W32(tm + T_RADIUS, radg);
    if (scaled) for (int i = 0; i < 7; i++) if (sc[i] != tg[i] && R32(r + 24u * (uint32_t)i) == sc[i]) W32(r + 24u * (uint32_t)i, tg[i]);
    add(C_FRAMES, 1);
    add(C_SCALED, scaled);
    add(C_HELD, s.held);
    add(C_MISSION, s.mission);
    if (gptr(r)) {
        long long live = 0, tgt = 0;
        for (int i = 0; i < 7; i++) { live += (int32_t)R32(r + 24u * (uint32_t)i + 4u); tgt += scaled ? (long long)sc[i] : (long long)tg[i]; }
        add(C_CARS, live); peak(C_CARS_MAX, live); add(C_TGT, tgt); add(C_TGT_GAME, game_sum);
    }
}

/* ---- parked cars (0x2E6484) --------------------------------------------------------------------------------------- */
static int s_park_r_ok = -1, s_ramp_ok = -1;   /* the EBOOT's constants checked against memory at the first call */
/* The cars that stand in their parking spots: every spot group (list from [0x009AA14C], next at +176) has {spots, count} at
 * +160, a spot is 32 bytes with its car at +4. ([S+292] counts only those that were moved or damaged and left their spot.) */
static int parked_in_spots(void)
{
    int n = 0, guard = 0;
    for (uint32_t g = R32(0x009AA14Cu); gptr(g) && gptr(g = R32(g)) && guard < 4096; g += 176u, guard++) {
        const uint32_t s = R32(g + 160u), k = R32(g + 164u);
        if (gptr(s) && k <= 256u) for (uint32_t i = 0; i < k; i++) n += R32(s + 32u * i + 4u) != 0;
    }
    return n;
}
/* PS3_BENCH_PARK=<n> (pictures of a tour): the spawner starts afresh at every station with up to n cars where the camera looks.
 * On its own it looks every 360 frames and fills only spots nobody sees, so whether cars stand in a picture is luck. */
static int s_park_n, s_park_say;
static void hook_parked_game(ppu_context* c, ppu_hook_body b);
static void hook_parked(ppu_context* c, ppu_hook_body b)
{
    static int at = -1;
    const uint32_t sp = (uint32_t)c->gpr[3];
    int on = 0;
    const int st = s_park_say ? pc_bench_station(&on, NULL) : -1, fresh = on && st != at && gptr(sp);
    uint32_t was = 0;
    if (fresh) {
        at = st;
        fprintf(stderr, "[bench] station %d: %d parked cars stand in their spots\n", st, parked_in_spots());
        if (s_park_n) {
            W32(sp + 164u, (R32(sp + 164u) & 0x00FF00FFu) | 0x01000000u);   /* +164: afresh, in view; +166: skip once */
            W32(sp + 168u, 0);                                              /* the frame it waits for */
            was = R32(sp + S_AUTO_MAX);
            W32(sp + S_AUTO_MAX, (uint32_t)s_park_n);
        }
    }
    if (s_park_n) { if (s_prev_parked) s_prev_parked(c, b); else ppu_hook_call(c, b); } else hook_parked_game(c, b);
    if (fresh && s_park_n) {
        W32(sp + S_AUTO_MAX, was);
        fprintf(stderr, "[bench] station %d: %d after a fresh start\n", st, parked_in_spots());
    }
}
static void hook_parked_game(ppu_context* c, ppu_hook_body b)
{
    const uint32_t sp = (uint32_t)c->gpr[3];
    const PopState s = pop_state();
    if (s_park_r_ok < 0) {
        s_park_r_ok = R32(K_PARK_R) == K_PARK_R_V;
        if (!s_park_r_ok) fprintf(stderr, "[spoons2] population: [0x%08X] is 0x%08X, not 19000.0: parked radius left to the game\n", K_PARK_R, R32(K_PARK_R));
    }
    uint32_t am0 = 0, am1 = 0, pr1 = 0;
    if (s.kr > 1.0f && gptr(sp)) {
        if (s_park_r_ok) { pr1 = f2u(19000.0f * s.kr); W32(K_PARK_R, pr1); }
        am0 = R32(sp + S_AUTO_MAX);
        if (s.kc > 1.0f && (int32_t)am0 > 0 && am0 <= 1000u) { am1 = (uint32_t)floorf((float)am0 * s.kc + 0.5f); W32(sp + S_AUTO_MAX, am1); }
    }
    if (s_prev_parked) s_prev_parked(c, b); else ppu_hook_call(c, b);
    if (pr1 && R32(K_PARK_R) == pr1) W32(K_PARK_R, K_PARK_R_V);
    if (am1 && R32(sp + S_AUTO_MAX) == am1) W32(sp + S_AUTO_MAX, am0);
    if (gptr(sp)) {
        static int every, spots;
        if (every-- <= 0) { every = 240; spots = parked_in_spots(); }
        const long long live = (long long)(int32_t)R32(sp + S_LIVE) + spots, cap = (int32_t)R32(sp + S_AUTO_MAX);
        add(C_PARK_N, 1); add(C_PARK, live); peak(C_PARK_MAX, live);
        add(C_PARK_CAP, am1 ? (long long)am1 : cap); add(C_PARK_CAP_GAME, cap);
    }
}

/* ---- walkers (0x2E46E8): the ramp, and the live count for the counter ---------------------------------------------- */
static void hook_peds(ppu_context* c, ppu_hook_body b)
{
    const uint32_t pm = (uint32_t)c->gpr[3];
    const PopState s = pop_state();
    if (s_ramp_ok < 0) {
        s_ramp_ok = R32(K_RAMP) == K_RAMP_V;
        if (!s_ramp_ok) fprintf(stderr, "[spoons2] population: [0x%08X] is 0x%08X, not 5.0: walker ramp left to the game\n", K_RAMP, R32(K_RAMP));
    }
    uint32_t rp1 = 0;
    if (s.kc > 1.0f && s_ramp_ok) { rp1 = f2u(5.0f * s.kc); W32(K_RAMP, rp1); }
    if (s_prev_peds) s_prev_peds(c, b); else ppu_hook_call(c, b);
    if (rp1 && R32(K_RAMP) == rp1) W32(K_RAMP, K_RAMP_V);
    if (gptr(pm)) {
        const uint32_t l = R32(pm + P_LIST), n = R32(pm + P_LIST_N);
        if (gptr(l) && n <= 128u) {
            long long w = 0;
            for (uint32_t i = 0; i < n; i++) w += R32(l + 48u * i + 0x20u) != 0;
            add(C_PED_N, 1); add(C_PEDS, w); peak(C_PEDS_MAX, w);
        }
    }
}

void inf2_pop_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    { const char* e = getenv("PS3_POP_DETAIL"); s_on = !(e && e[0] == '0' && e[1] == 0); }
    { const char* e = getenv("PS3_BENCH_EMPTY"); s_empty = e && e[0] == '1' && !e[1]; }
    { const char *e = getenv("PS3_BENCH_PARK"), *p = getenv("PS3_BENCH_SHOTS"); const int n = e && p && *p ? atoi(e) : 0; s_park_n = n < 0 ? 0 : n > 60 ? 60 : n; s_park_say = p && *p; }
    /* the hooks also count with the switch off or at x1.0 (the batch's baseline); they write only above x1.0 */
    s_prev_traffic = ppu_hook_get(FN_TRAFFIC); ppu_hook_set(FN_TRAFFIC, hook_traffic);
    s_prev_parked = ppu_hook_get(FN_PARKED); ppu_hook_set(FN_PARKED, hook_parked);
    s_prev_peds = ppu_hook_get(FN_PEDS); ppu_hook_set(FN_PEDS, hook_peds);
    atexit(at_exit);
#ifdef _WIN32
    CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
#else
    { pthread_t t; if (pthread_create(&t, NULL, stats_main, NULL) == 0) pthread_detach(t); }
#endif
    s_detail = parse_detail(getenv("PS3RECOMP_DETAIL_DISTANCE")); s_detail_at = now_ms();
    const int miss = !ppu_hook_exists(FN_TRAFFIC) + !ppu_hook_exists(FN_PARKED) + !ppu_hook_exists(FN_PEDS);
    fprintf(stderr, "[spoons2] population: %s (PS3_POP_DETAIL=%d); Detail distance x%.2f now; above x1.0 (Normal) traffic target 16, "
            "radius 140 m, parked 50 within 190 m and the walker ramp 5/s scale with it, counts held at the game's while the "
            "frame is over its target, nothing changed in missions; the walker count itself is the spawn points' (not raised)%s\n",
            s_on ? "follows Detail distance" : "the game's numbers always", s_on, (double)s_detail,
            miss ? " -- NOT all applied: this lift lacks hook slots 0x003BA7F8 / 0x002E6484 / 0x002E46E8" : "");
}
