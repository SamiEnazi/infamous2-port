/* inf2_worldclock.c -- the world clock (inf2_worldclock.h has the interface and the rules for callers).
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * The game's clock object C = 0x00A2C500 (183 TOC slots point at it, 0x9A61A8 among them). 0x89610 moves it once a frame:
 *   +0x00 real seconds (clamped)       read by 0x89610 alone
 *   +0x04 ticks  +0x08 LENGTH  +0x0C remainder  +0x10 scale     the world          (+0x08 read by 185 functions)
 *   +0x14 ticks  +0x18 LENGTH  +0x1C remainder  +0x20 scale     cameras            (+0x18 read by 14)
 *   +0x24 ticks  +0x28 LENGTH  +0x2C remainder  +0x30 scale     animation layers   (+0x28 read by 15)
 *   +0xE0 the timebase of its last move (64 bits)
 * "Time since the last frame" is a LENGTH: those three are replaced while an object's own time is on (wc_enter). The ticks are
 * "now" and stay; +0x00 and the scales stay too (0x89008 may set a scale from inside an update, and +0x08 != +0x00 * +0x10 is
 * how others see that an own time is on). Nothing stores a pointer to the clock in an object, so no SPU job reads it.
 *
 * Copies of a length made once for many objects are NOT covered; their owners give each batch its own step: the effects manager
 * 0xA7FA80 +0x1B4 (0x2BE9E8), the character controllers' job descriptors (0x1DDFA4), the traffic manager +0x174.
 *
 * Tiers, worked out in one pass a frame over PC arrays (SSE): distance, size on screen, in view, speed, state.
 *   every frame  in a cutscene or scripted shot; Cole, the Beast, story characters, people the pedestrian manager does not own
 *                (missions), cars on the move that are not the traffic's, projectiles, cameras, anything of an unknown class; promoted (hit, targeted, lifted, used: the
 *                game's event bus and wc_promote); under the crosshair; near; fighters within 60 m or with a target
 *   world        in view, or out of view within 15 m. It is the PS3's own rate, so every class may have it
 *   far          in view past 40 m (inf2_farwork.c's distance; for something big or fast up to 80), out of view up to 40 m
 *   hidden       out of view past 40 m
 *   Through a scope (a view narrower than any camera of the game's play has, pc_guns.h): what is in view counts as near as it looks
 *   Slower than the PS3 (far, hidden) only: street people of the pedestrian manager, cars of the traffic manager, breakables and
 *   loose props. What hangs on another object goes with it, in the same frames.
 *   A car of the traffic manager keeps its tier (its ray, wheels and effects go by it) but is itself updated at the world's 30 Hz at least:
 *   0x478E98 stands it on its springs in one step of the time since its last update. The springs (four wheels, each way / rest * g / 4 +
 *   7..9 a second * closing speed) hold up to a step of 0.07 to 0.12 s. At 7.5 Hz a hidden car rocked itself off its wheels in seconds
 *   and fell through a raised road. (Its lane is not the matter: the traffic job follows it 30 times a second for every car.)
 * Up: at once, and due in that frame. Down: one step at a time, after half a second, past a wider limit.
 *
 * Due: a tier's interval is a whole number of drawn frames (the one nearest its rate, so motion is blended evenly), each
 * object's place in it comes from a hash. The frame of an update is planned at the one before it: an interval later, moved at most
 * an eighth (or a frame) towards its place. The picture shows the way from one update to the next in the time to the one after, so
 * intervals of unequal length are seen as a wobble in its speed; a change of the frame rate moves everybody's place, and going there at
 * once made intervals of half and of one and a half. One that has waited 1.45 intervals in seconds runs whatever was planned.
 * PS3_PC_WORLDCLOCK_EVEN=0: due at its place, as it was.
 *
 * PS3_PC_WORLDCLOCK=0   off: everything every frame
 * PS3_FAR_WORK_M=a,b    the 40,80 m above (inf2_farwork.c's variable)
 * PS3_PC_WORLDCLOCK_EVENTS=0   without the event bus
 * PS3_PC_WORLDCLOCK_CARS=0     the traffic's cars at their tier's rate, down to 7.5 Hz, as it was */
#include "inf2_worldclock.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ps3_title_view.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <smmintrin.h>

extern uint8_t* vm_base;
extern volatile uint32_t g_inf2_ped_mgr;                /* cheats.cpp: the pedestrian manager, 0 = not seen yet */
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
unsigned long long ps3_ms_now(void);

#define CLOCK 0x00A2C500u
#define COLE_AT 0x00A6E9E4u
#define CAMERA_SWAY_AT 0x00B01A00u                      /* the thing whose first joint sways the camera (0x481380): Cole's sprint; issue 218 */
#define CAMERA_AT 0x00AA12A0u                           /* the camera the game's own "is it in view" is asked with */
#define TRAFFIC_AT 0x009A66CCu                          /* -> the variable that holds the traffic manager */
#define TOC 0x009DB730u

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline float asf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t asu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float RF(uint32_t ea) { return asf(R32(ea)); }
static inline int pm_fast(uint32_t ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(uint32_t ea, uint32_t v)         /* the lift's own store (inf2_dlogic.c) */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u && !(ea & 3u); }
/* a length of time read from the game: 0..1 s, anything else is none */
static inline float length_of(uint32_t bits) { const float f = asf(bits); return f > 0.0f && f < 1.0f ? f : 0.0f; }

/* ---- switches ------------------------------------------------------------------------------------------------------- */
#define DT_MAX 0.25f                                    /* no update gets a longer step */
static int s_on = -1;
static float s_near_cm = 4000.0f, s_far_cm = 8000.0f;
static void cfg(void)
{
    const char* e = getenv("PS3_PC_WORLDCLOCK");
    const char* m = getenv("PS3_FAR_WORK_M");
    if (m && *m) {
        double a = 0, b = 0;
        const int n = sscanf(m, "%lf,%lf", &a, &b);
        if (n >= 1 && a >= 1.0 && a < 1.0e4) s_near_cm = (float)(a * 100.0);
        if (n >= 2 && b >= 1.0 && b < 1.0e4) s_far_cm = (float)(b * 100.0);
        if (s_far_cm < s_near_cm) s_far_cm = s_near_cm;
    }
    __atomic_store_n(&s_on, !(e && e[0] == '0' && !e[1]), __ATOMIC_RELEASE);
}
int wc_on(void)
{
    if (__builtin_expect(s_on < 0, 0)) cfg();
    return s_on;
}

/* the main thread: the first to call a function that is only its own */
static PPU_THREAD_LOCAL int t_main;
static int s_claimed;
static inline int is_main(void)
{
    if (__builtin_expect(t_main, 1)) return t_main > 0;
    t_main = __atomic_exchange_n(&s_claimed, 1, __ATOMIC_ACQ_REL) ? -1 : 1;
    return t_main > 0;
}

/* ---- the frame ------------------------------------------------------------------------------------------------------ */
enum { GAME, CAM, ANIM, REAL, CLOCKS };
static const uint32_t kLength[3] = { CLOCK + 0x08u, CLOCK + 0x18u, CLOCK + 0x28u };
#define HIST 256u
static uint32_t s_frame;                                /* drawn frames, from 1 */
static uint64_t s_stamp;                                /* C + 0xE0 of this frame */
static uint32_t s_bits[3];                              /* the frame's own lengths, as the game wrote them */
static float s_len[CLOCKS];
static double s_t[CLOCKS];                              /* time so far, this frame included. REAL stands still in a pause */
static double s_hist[HIST][CLOCKS];                     /* s_t of the last frames */
static int s_paused;                                    /* the world's clock stands */

/* ---- an object's own time ------------------------------------------------------------------------------------------- */
#define DEPTH 8
static struct { uint32_t was[3], set[3]; } s_stack[DEPTH];
static int s_depth;                                     /* may be past DEPTH: those change nothing */
static uint32_t s_deep_n;

static void roll_if_new(void);

/* the other two clocks over the last `dt` seconds of the world's */
static void lengths_for(float dt, uint32_t out[3])
{
    static uint32_t frame, bits, kept[3];               /* many objects of a frame have the same step */
    const uint32_t b = asu(dt);
    if (b == s_bits[0]) { memcpy(out, s_bits, sizeof s_bits); return; }
    if (frame != s_frame || bits != b) {
        const double now = s_t[GAME], at = now - (double)dt;
        const uint32_t have = s_frame < HIST ? s_frame : HIST - 1u;      /* frames before this one */
        uint32_t lo = 1, hi = have + 1u;                /* the fewest frames back whose time is not after `at` */
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2u;
            if (s_hist[(s_frame - mid) & (HIST - 1u)][GAME] <= at) hi = mid; else lo = mid + 1u;
        }
        const uint32_t back = lo <= have ? lo : have;
        frame = s_frame; bits = b; kept[0] = b;
        for (int k = CAM; k <= ANIM; k++) {
            double v = s_len[k];
            if (back) {
                const double* a = s_hist[(s_frame - back) & (HIST - 1u)];
                const double* z = back > 1u ? s_hist[(s_frame - back + 1u) & (HIST - 1u)] : s_t;
                const double span = z[GAME] - a[GAME];
                const double part = span > 1e-9 ? (at - a[GAME]) / span : 0.0;      /* below 0: before what is kept, at its pace */
                v = s_t[k] - (a[k] + (z[k] - a[k]) * part);
            }
            if (!(v > 0.0)) v = s_len[k];
            kept[k] = asu(v < 2.0 * DT_MAX ? (float)v : 2.0f * DT_MAX);
        }
    }
    memcpy(out, kept, sizeof kept);
}

void wc_enter(float dt)
{
    if (!is_main()) return;
    roll_if_new();
    const int d = s_depth++;
    if (__builtin_expect(d >= DEPTH, 0)) {
        if (!s_deep_n++) fprintf(stderr, "[worldclock] own times %d deep: the inner ones keep the outer's length (said once)\n", d + 1);
        return;
    }
    if (!(dt > 0.0f)) dt = s_len[GAME];                 /* none, or not a number: the frame's (20 functions divide by it) */
    if (dt > DT_MAX) dt = DT_MAX;
    uint32_t want[3];
    lengths_for(dt, want);
    for (int k = 0; k < 3; k++) {
        s_stack[d].was[k] = R32(kLength[k]);
        s_stack[d].set[k] = want[k];
        if (want[k] != s_stack[d].was[k]) W32(kLength[k], want[k]);
    }
}
void wc_leave(void)
{
    if (!is_main()) return;
    if (s_depth <= 0) {
        static int said;
        if (!said++) fprintf(stderr, "[worldclock] wc_leave without wc_enter (said once)\n");
        return;
    }
    const int d = --s_depth;
    if (d >= DEPTH) return;
    for (int k = 0; k < 3; k++)                         /* (the game wrote it meanwhile: its value stays) */
        if (s_stack[d].set[k] != s_stack[d].was[k] && R32(kLength[k]) == s_stack[d].set[k]) W32(kLength[k], s_stack[d].was[k]);
}
int wc_active(void) { return t_main > 0 && s_depth > 0; }

/* ---- what kind of object it is -------------------------------------------------------------------------------------- */
enum { K_PINNED, K_WORLD, K_LOOSE, K_NPC, K_CAR, K_FIGHTER };        /* pinned: every frame; world: never slower than the PS3 */
/* the class id behind a vtable (its getter vt+0x10 is one line), -1 = none; kept by vtable */
static int class_of(uint32_t vt)
{
    static struct { uint32_t vt; int id; } kept[1024];
    if (vt < 0x00900000u || vt >= 0x00A00000u || (vt & 3u)) return -1;
    const uint32_t h = (vt >> 2) * 2654435761u >> 22;
    if (kept[h].vt == vt) return kept[h].id;
    int id = -1;
    const uint32_t desc = R32(vt + 0x10u);
    if (desc >= 0x00900000u && desc < 0x00A00000u && !(desc & 3u)) {
        const uint32_t f = R32(desc);
        if (f >= 0x10000u && f < 0x00900000u && !(f & 3u) && R32(f) == 0xFBC1FFF0u && R32(f + 4) == 0x83C28804u &&
            (R32(f + 8) & 0xFFFF0000u) == 0x807E0000u && R32(f + 12) == 0xEBC1FFF0u && R32(f + 16) == 0x4E800020u) {
            const uint32_t rec = R32(R32(TOC - 0x77FCu) + (uint32_t)(int32_t)(int16_t)(R32(f + 8) & 0xFFFFu));
            if (gok(rec)) { const uint32_t v = R32(rec + 4u); if (v < 1024u) id = (int)v; }
        }
    }
    kept[h].vt = vt; kept[h].id = id;
    return id;
}
int wc_class(uint32_t vtable) { return class_of(vtable); }
static int kind_of(int id, float* radius)
{
    *radius = 150.0f;
    if (id < 5 || id > 0xD9) return K_PINNED;           /* keeps no world matrix: nothing is known about its place */
    if (id == 9) { *radius = 110.0f; return K_NPC; }
    if (id >= 8 && id <= 12) return K_PINNED;           /* Cole, the Beast */
    if (id >= 52 && id <= 60) return K_PINNED;          /* shots */
    if (id == 62) { *radius = 500.0f; return K_WORLD; } /* a moving platform */
    if (id == 67) { *radius = 200.0f; return K_FIGHTER; }
    if (id == 68) { *radius = 300.0f; return K_CAR; }
    if (id == 69) { *radius = 500.0f; return K_FIGHTER; }
    if ((id >= 61 && id <= 66) || (id >= 83 && id <= 122)) return K_LOOSE;
    if (id >= 132 && id <= 157 && id != 148) return K_PINNED;       /* the missions' own things */
    if (id >= 195 && id <= 204) return K_PINNED;        /* cameras */
    return K_WORLD;
}

/* ---- the objects: PC arrays, rows 0..s_n-1, found by address -------------------------------------------------------- */
#define CAP 8192u
#define SLOTS 16384u
#define ROW(type, name) static type name[CAP] __attribute__((aligned(16)))
ROW(float, o_x); ROW(float, o_y); ROW(float, o_z); ROW(float, o_radius); ROW(float, o_speed);       /* cm, cm/s */
ROW(uint32_t, o_key); ROW(uint32_t, o_vt); ROW(uint32_t, o_parent); ROW(uint32_t, o_phase); ROW(uint32_t, o_serial); ROW(uint32_t, o_health);
ROW(uint32_t, o_new);                                   /* the frame its serial went up in */
ROW(uint32_t, o_next); ROW(uint8_t, o_plan);           /* the frame of its next update; the tier that was planned for + 1 */
ROW(uint8_t, o_pace);                                   /* the tier whose rate it is updated at (rate_of) */
ROW(uint32_t, o_ran); ROW(uint32_t, o_latch); ROW(uint32_t, o_ask);  /* frames: last run, answer fixed, asked by wc_due */
ROW(double, o_game); ROW(double, o_real); ROW(double, o_seen); ROW(double, o_asked); ROW(double, o_placed); ROW(double, o_hold); ROW(double, o_hot); ROW(double, o_steady);
ROW(float, o_alpha);
ROW(int16_t, o_by); ROW(const void*, o_caller);        /* [debug] who made it run every frame last (WC_BY_*) */
ROW(uint8_t, o_kind); ROW(uint8_t, o_tier); ROW(uint8_t, o_due); ROW(uint8_t, o_flags); ROW(uint8_t, o_up); ROW(uint8_t, o_down);
enum { F_MANAGED = 1, F_PINNED = 2, F_TARGET = 4, F_PLACED = 8, F_FIGHTER = 16, F_AT_ONCE = 32, F_SKINNED = 64 };
static uint32_t s_n, s_born;
static uint16_t s_slot[SLOTS];                          /* row + 1 */

static inline uint32_t slot_of(uint32_t key) { return (key >> 2) * 2654435761u >> 18; }
static int find(uint32_t key)
{
    for (uint32_t h = slot_of(key); s_slot[h]; h = (h + 1u) & (SLOTS - 1u)) if (o_key[s_slot[h] - 1u] == key) return s_slot[h] - 1;
    return -1;
}
static void slot_clear(uint32_t key)
{
    uint32_t h = slot_of(key);
    while (s_slot[h] && o_key[s_slot[h] - 1u] != key) h = (h + 1u) & (SLOTS - 1u);
    if (!s_slot[h]) return;
    for (uint32_t j = h;;) {                            /* close the gap */
        j = (j + 1u) & (SLOTS - 1u);
        if (!s_slot[j]) break;
        const uint32_t home = slot_of(o_key[s_slot[j] - 1u]);
        if (((j - home) & (SLOTS - 1u)) >= ((j - h) & (SLOTS - 1u))) { s_slot[h] = s_slot[j]; h = j; }
    }
    s_slot[h] = 0;
}
static void row_remove(uint32_t i)
{
    slot_clear(o_key[i]);
    const uint32_t z = --s_n;
    if (i == z) return;
    uint32_t h = slot_of(o_key[z]);
    while (s_slot[h] != z + 1u) h = (h + 1u) & (SLOTS - 1u);
    s_slot[h] = (uint16_t)(i + 1u);
#define MOVE(a) a[i] = a[z]
    MOVE(o_x); MOVE(o_y); MOVE(o_z); MOVE(o_radius); MOVE(o_speed); MOVE(o_key); MOVE(o_vt); MOVE(o_parent); MOVE(o_phase);
    MOVE(o_serial); MOVE(o_new); MOVE(o_health); MOVE(o_ran); MOVE(o_latch); MOVE(o_ask); MOVE(o_game); MOVE(o_real); MOVE(o_seen); MOVE(o_asked);
    MOVE(o_placed); MOVE(o_hold); MOVE(o_hot); MOVE(o_steady); MOVE(o_alpha); MOVE(o_kind); MOVE(o_tier); MOVE(o_due); MOVE(o_flags);
    MOVE(o_up); MOVE(o_down); MOVE(o_by); MOVE(o_caller); MOVE(o_next); MOVE(o_plan); MOVE(o_pace);
#undef MOVE
}

/* does it move by joints under a skin? (as pc_blend.c's same_node; one whose draw instance is not there yet: perhaps) */
static int (*s_ask_blend[2])(void);                     /* wc_blending */
static int s_blend, s_blend_skins;                      /* their answers for this frame */
static int skinned(uint32_t o)
{
    const uint32_t joints = R32(o + 0xFCu), inst = R32(o + 0x128u);
    return joints > 1u && !(gok(inst) && R32(inst + 0x50u) == o && !R32(inst + 4u));
}
static int skins_in_group(uint32_t key);                /* it, or one that is updated with it */

/* what the game says about it now: its place, what it hangs on, a character's state */
static void look_at(uint32_t i)
{
    const uint32_t o = o_key[i];
    const float x = RF(o + 0xE0u), y = RF(o + 0xE4u), z = RF(o + 0xE8u);
    uint8_t f = (uint8_t)(o_flags[i] & ~(F_PINNED | F_TARGET | F_FIGHTER));
    if (!(fabsf(x) < 1.0e8f && fabsf(y) < 1.0e8f && fabsf(z) < 1.0e8f)) {       /* no number, or no place */
        o_x[i] = o_y[i] = o_z[i] = o_speed[i] = 0.0f;
        o_flags[i] = (uint8_t)((f & ~F_PLACED) | F_PINNED);
        return;
    }
    if (f & F_PLACED) {
        const float dx = x - o_x[i], dy = y - o_y[i], dz = z - o_z[i], d = sqrtf(dx * dx + dy * dy + dz * dz);
        const float t = (float)(s_t[REAL] - o_placed[i]);
        if (d > 1000.0f && d > 10000.0f * t) {          /* put somewhere else, or another one lives here now */
            f |= F_AT_ONCE; o_hold[i] = s_t[REAL] + 0.5; o_tier[i] = WC_EVERY_FRAME; o_speed[i] = 0.0f;
        } else if (t > 1e-4f) o_speed[i] += (d / t - o_speed[i]) * 0.5f;
        if (!(o_speed[i] < 10000.0f)) o_speed[i] = 10000.0f;
    }
    o_x[i] = x; o_y[i] = y; o_z[i] = z; o_placed[i] = s_t[REAL];
    f |= F_PLACED;
    o_parent[i] = vm_base[o + 0x64u] ? R32(o + 0x1Cu) : 0u;
    if (o_kind[i] == K_NPC) {
        const uint32_t health = R32(o + 0x7F0u);
        if (R32(o + 0x12B0u) <= 10u) f |= F_PINNED;     /* a story character */
        else if (R32(o + 0x12ACu) != 0x2D4u) f |= F_FIGHTER;        /* no civilian */
        if (R32(o + 0x1E18u)) f |= F_TARGET;
        if (health != o_health[i]) { o_health[i] = health; if (o_hot[i] < s_t[REAL] + 2.0) { o_hot[i] = s_t[REAL] + 2.0; o_by[i] = WC_BY_HEALTH; } }
    }
    f &= (uint8_t)~F_SKINNED;
    if (!s_blend_skins && skins_in_group(o)) f |= F_SKINNED;     /* (only asked while it matters) */
    o_flags[i] = f;
}
static void row_start(uint32_t i, uint32_t key, uint32_t vt, int kind, float radius)
{
    o_key[i] = key; o_vt[i] = vt; o_kind[i] = (uint8_t)kind; o_radius[i] = radius;
    o_x[i] = o_y[i] = o_z[i] = o_speed[i] = 0.0f; o_parent[i] = 0; o_serial[i] = 0; o_new[i] = 0; o_alpha[i] = 1.0f;
    o_health[i] = kind == K_NPC ? R32(key + 0x7F0u) : 0u;
    o_phase[i] = s_born++ * 2654435769u;                /* the golden ratio's steps: any run of them is spread evenly */
    o_ran[i] = s_frame - 1u; o_latch[i] = o_ask[i] = s_frame - 1u;
    o_game[i] = s_t[GAME] - s_len[GAME]; o_real[i] = s_t[REAL] - s_len[REAL]; o_seen[i] = o_asked[i] = s_t[REAL];
    o_placed[i] = 0; o_hold[i] = s_t[REAL] + 0.5; o_hot[i] = 0; o_steady[i] = 0;     /* new: every frame at first */
    o_tier[i] = WC_EVERY_FRAME; o_due[i] = 1; o_flags[i] = 0; o_up[i] = o_down[i] = 0;
    o_by[i] = WC_BY_NOBODY; o_caller[i] = NULL; o_plan[i] = 0; o_next[i] = 0; o_pace[i] = WC_EVERY_FRAME;
    look_at(i);
}
/* a row for an object that may run at another rate than the frame's, -1 = it runs every frame */
static int row_add(uint32_t key, int asked)
{
    if (!gok(key) || s_n >= CAP || !s_frame) return -1;
    const uint32_t vt = R32(key);
    float radius;
    const int kind = kind_of(class_of(vt), &radius);
    if (kind == K_PINNED || (!asked && kind != K_NPC && kind != K_CAR && kind != K_FIGHTER)) return -1;
    const uint32_t i = s_n++;
    o_key[i] = key;
    uint32_t h = slot_of(key);
    while (s_slot[h]) h = (h + 1u) & (SLOTS - 1u);
    s_slot[h] = (uint16_t)(i + 1u);
    row_start(i, key, vt, kind, radius);
    return (int)i;
}

/* ---- who is updated with whom (wc_lead) ------------------------------------------------------------------------------
 * An entry is a member (g_lead: its lead's entry), or a lead (g_first: its members), or for a moment both. Places are fixed. */
static uint32_t g_key[CAP], g_serial[CAP], g_upto[CAP];  /* a member's serial; its lead's when they were last compared */
static int32_t g_lead[CAP], g_first[CAP], g_next[CAP], g_free = -1, g_n, g_live;
static uint16_t g_slot[SLOTS];                          /* entry + 1 */
static int group_find(uint32_t key)
{
    if (!g_live) return -1;
    for (uint32_t h = slot_of(key); g_slot[h]; h = (h + 1u) & (SLOTS - 1u)) if (g_key[g_slot[h] - 1u] == key) return g_slot[h] - 1;
    return -1;
}
static int group_make(uint32_t key)
{
    int e = group_find(key);
    if (e >= 0) return e;
    if (g_free >= 0) { e = g_free; g_free = g_next[e]; }
    else if (g_n < (int32_t)CAP) e = g_n++;
    else return -1;
    g_key[e] = key; g_serial[e] = g_upto[e] = 0; g_lead[e] = g_first[e] = g_next[e] = -1; g_live++;
    uint32_t h = slot_of(key);
    while (g_slot[h]) h = (h + 1u) & (SLOTS - 1u);
    g_slot[h] = (uint16_t)(e + 1);
    return e;
}
static void group_drop(int e)                           /* when it is neither */
{
    if (g_lead[e] >= 0 || g_first[e] >= 0) return;
    uint32_t h = slot_of(g_key[e]);
    while (g_slot[h] != (uint32_t)e + 1u) h = (h + 1u) & (SLOTS - 1u);
    for (uint32_t j = h;;) {                            /* close the gap */
        j = (j + 1u) & (SLOTS - 1u);
        if (!g_slot[j]) break;
        const uint32_t home = slot_of(g_key[g_slot[j] - 1u]);
        if (((j - home) & (SLOTS - 1u)) >= ((j - h) & (SLOTS - 1u))) { g_slot[h] = g_slot[j]; h = j; }
    }
    g_slot[h] = 0;
    g_key[e] = 0; g_next[e] = g_free; g_free = e; g_live--;
}
static void group_leave(int e)
{
    const int l = g_lead[e];
    if (l < 0) return;
    int32_t* at = &g_first[l];
    while (*at != e) at = &g_next[*at];
    *at = g_next[e];
    g_lead[e] = g_next[e] = -1;
    group_drop(l);
}
static inline uint32_t lead_key(uint32_t obj) { const int e = group_find(obj); return e >= 0 && g_lead[e] >= 0 ? g_key[g_lead[e]] : obj; }
static int skins_in_group(uint32_t key)
{
    if (skinned(key)) return 1;
    const int e = group_find(key);
    for (int m = e >= 0 ? g_first[e] : -1; m >= 0; m = g_next[m]) if (skinned(g_key[m])) return 1;
    return 0;
}
static inline uint32_t after(uint32_t serial) { return ++serial ? serial : 1u; }
static inline uint64_t member_state(int m, uint32_t i)  /* its lead is row i */
{
    if (g_upto[m] != o_serial[i]) { g_upto[m] = o_serial[i]; g_serial[m] = after(g_serial[m]); }
    return (uint64_t)g_serial[m] << 32 | asu(o_alpha[i]);
}

/* ---- what the render thread reads ----------------------------------------------------------------------------------- */
#define SHOWN (2u * SLOTS)                              /* every row and every member, half full */
typedef struct { uint32_t key, tier; uint64_t state; } shown_t;     /* state: serial << 32 | alpha's bits */
typedef struct { uint32_t seq, mask; shown_t e[SHOWN]; } board_t;    /* seq odd: being written */
static board_t s_board[3];
static uint32_t s_board_at;
static board_t* s_shown;
static inline uint64_t state_of(uint32_t i) { return (uint64_t)o_serial[i] << 32 | asu(o_alpha[i]); }
static inline uint32_t shown_slot(uint32_t key) { return (key >> 2) * 2654435761u >> 17; }
static shown_t* shown_find(board_t* b, uint32_t key)
{
    for (uint32_t h = shown_slot(key), k = 0; k <= b->mask && k < SHOWN; k++) {
        shown_t* e = &b->e[(h + k) & b->mask & (SHOWN - 1u)];
        const uint32_t at = __atomic_load_n(&e->key, __ATOMIC_RELAXED);
        if (at == key) return e;
        if (!at) return NULL;
    }
    return NULL;
}
static int shown_get(uint32_t key, uint32_t* tier, uint64_t* state)
{
    for (int k = 0; key && k < 4; k++) {
        board_t* b = __atomic_load_n(&s_shown, __ATOMIC_ACQUIRE);
        if (!b) return 0;
        const uint32_t seq = __atomic_load_n(&b->seq, __ATOMIC_ACQUIRE);
        if (seq & 1u) continue;
        const shown_t* e = shown_find(b, key);
        if (e) { *tier = __atomic_load_n(&e->tier, __ATOMIC_RELAXED); *state = __atomic_load_n(&e->state, __ATOMIC_RELAXED); }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&b->seq, __ATOMIC_RELAXED) == seq) return e != NULL;
    }
    return 0;
}
static inline void show_key(board_t* b, uint32_t size, uint32_t key, uint32_t tier, uint64_t state)
{
    uint32_t h = shown_slot(key) & (size - 1u);
    while (b->e[h].key) h = (h + 1u) & (size - 1u);
    __atomic_store_n(&b->e[h].tier, tier, __ATOMIC_RELAXED);
    __atomic_store_n(&b->e[h].state, state, __ATOMIC_RELAXED);
    __atomic_store_n(&b->e[h].key, key, __ATOMIC_RELAXED);
}
static void show_all(void)
{
    board_t* b = &s_board[s_board_at = (s_board_at + 1u) % 3u];
    __atomic_store_n(&b->seq, b->seq + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    uint32_t size = 64;
    while (size < 2u * (s_n + (uint32_t)g_live) && size < SHOWN) size *= 2u;
    for (uint32_t h = 0; h < size; h++) __atomic_store_n(&b->e[h].key, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&b->mask, size - 1u, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < s_n; i++) {
        if (!o_serial[i]) continue;                     /* nobody updates it by the clock */
        const int e = group_find(o_key[i]);
        if (e < 0 || g_lead[e] < 0) show_key(b, size, o_key[i], o_tier[i], state_of(i));    /* (else its own row is from before it had a lead) */
        for (int m = e >= 0 ? g_first[e] : -1; m >= 0; m = g_next[m]) show_key(b, size, g_key[m], o_tier[i], member_state(m, i));
    }
    __atomic_store_n(&b->seq, b->seq + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_shown, b, __ATOMIC_RELEASE);
}
/* one object changed its mind inside the frame (promoted before anybody asked) */
static void show_change(uint32_t key, uint32_t tier, uint64_t state)
{
    shown_t* e = s_shown ? shown_find(s_shown, key) : NULL;
    if (!e) return;
    __atomic_store_n(&e->tier, tier, __ATOMIC_RELAXED);
    __atomic_store_n(&e->state, state, __ATOMIC_RELAXED);
}
static void show_one(uint32_t i)
{
    const int e = group_find(o_key[i]);
    if (e < 0 || g_lead[e] < 0) show_change(o_key[i], o_tier[i], state_of(i));
    for (int m = e >= 0 ? g_first[e] : -1; m >= 0; m = g_next[m]) show_change(g_key[m], o_tier[i], member_state(m, i));
}

/* ---- the camera and the pass --------------------------------------------------------------------------------------- */
static const float kPeriod[4] = { 0.0f, 1.0f / 30.0f, 1.0f / 15.0f, 1.0f / 7.5f };
static uint32_t s_every[4] = { 1, 1, 2, 4 };            /* frames per update, by tier */
static float s_delta;                                   /* the usual frame, seconds */
static struct { float eye[3], ahead[3], side[4][4], tan, cole[3]; int ok; } s_cam;
static uint32_t s_peds[256], s_cars[256], s_npeds, s_ncars;
static struct { uint64_t frames, held, tier[4], ran[4], left[4], once, events, late, full, who[9]; } s_c;
static double s_said;

static void read_camera(void)
{
    s_cam.ok = 0;
    const uint32_t cam = R32(CAMERA_AT), cole = R32(COLE_AT);
    if (!gok(cam)) return;
    float worst = 0.0f;                                 /* a sum that is no number when any of them is not */
    for (int k = 0; k < 3; k++) {
        s_cam.eye[k] = RF(cam + 0x89F0u + 4u * (uint32_t)k); s_cam.ahead[k] = RF(cam + 0x70u + 4u * (uint32_t)k);
        worst += fabsf(s_cam.eye[k]) + fabsf(s_cam.ahead[k]);
    }
    for (int p = 0; p < 4; p++) {
        float n2 = 0.0f;
        for (int k = 0; k < 4; k++) s_cam.side[p][k] = RF(cam + 0x200u + 16u * (uint32_t)p + 4u * (uint32_t)k);
        for (int k = 0; k < 3; k++) n2 += s_cam.side[p][k] * s_cam.side[p][k];
        if (!(n2 > 0.8f && n2 < 1.2f)) return;
        worst += fabsf(s_cam.side[p][3]);
    }
    const float n2 = s_cam.ahead[0] * s_cam.ahead[0] + s_cam.ahead[1] * s_cam.ahead[1] + s_cam.ahead[2] * s_cam.ahead[2];
    if (!(worst < 1.0e9f) || !(n2 > 0.8f && n2 < 1.2f)) return;
    const float t = RF(cam + 0x2ACu);
    s_cam.tan = t > 0.02f && t < 3.0f ? t : 0.36f;
    memcpy(s_cam.cole, s_cam.eye, sizeof s_cam.cole);
    if (gok(cole)) {
        float c[3];
        for (int k = 0; k < 3; k++) c[k] = RF(cole + 0x1560u + 4u * (uint32_t)k);
        if (fabsf(c[0]) + fabsf(c[1]) + fabsf(c[2]) < 1.0e8f) memcpy(s_cam.cole, c, sizeof c);
    }
    s_cam.ok = 1;
}
/* the tier by place alone: with the limits as they are (o_up, to go up) and a sixth wider (o_down, to go down) */
static void pass(void)
{
#define S(v) _mm_set1_ps(v)
    const __m128 ex = S(s_cam.eye[0]), ey = S(s_cam.eye[1]), ez = S(s_cam.eye[2]), hx = S(s_cam.cole[0]), hy = S(s_cam.cole[1]), hz = S(s_cam.cole[2]);
    const __m128 ax = S(s_cam.ahead[0]), ay = S(s_cam.ahead[1]), az = S(s_cam.ahead[2]);
    const float nearer = s_cam.tan < 0.12f ? 0.2553f / s_cam.tan : 1.0f;        /* a scope: so many times nearer than the aim camera (0.5 rad high); PS3_FOV at its least, aiming: 0.121 */
    const __m128 scope = nearer > 1.0f ? _mm_castsi128_ps(_mm_set1_epi32(-1)) : _mm_setzero_ps(), scope_far = S(s_far_cm * nearer);
    const __m128 near_per_radius = S(4.0f / s_cam.tan), near_most = S(2000.0f * 0.36f / s_cam.tan);        /* a quarter of the screen's height */
    for (uint32_t i = 0; i < s_n; i += 4) {
        const __m128 x = _mm_load_ps(o_x + i), y = _mm_load_ps(o_y + i), z = _mm_load_ps(o_z + i), r = _mm_load_ps(o_radius + i), v = _mm_load_ps(o_speed + i);
        const __m128 dx = _mm_sub_ps(x, ex), dy = _mm_sub_ps(y, ey), dz = _mm_sub_ps(z, ez);
        const __m128 cx = _mm_sub_ps(x, hx), cy = _mm_sub_ps(y, hy), cz = _mm_sub_ps(z, hz);
        const __m128 d2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz));
        const __m128 dist = _mm_sqrt_ps(d2);
        const __m128 cole = _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(cx, cx), _mm_mul_ps(cy, cy)), _mm_mul_ps(cz, cz)));
        const __m128 any = _mm_min_ps(dist, cole);
        /* in view, with room for its shadow, for the camera's turn and for where it will be soon */
        const __m128 room = _mm_sub_ps(_mm_setzero_ps(), _mm_add_ps(_mm_add_ps(r, S(300.0f)), _mm_add_ps(_mm_mul_ps(dist, S(0.1f)), _mm_mul_ps(v, S(0.25f)))));
        __m128 view = _mm_castsi128_ps(_mm_set1_epi32(-1));
        for (int p = 0; p < 4; p++) {
            const float* s = s_cam.side[p];
            const __m128 h = _mm_sub_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(x, S(s[0])), _mm_mul_ps(y, S(s[1]))), _mm_mul_ps(z, S(s[2]))), S(s[3]));
            view = _mm_and_ps(view, _mm_cmpge_ps(h, room));
        }
        /* under the crosshair */
        const __m128 along = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, ax), _mm_mul_ps(dy, ay)), _mm_mul_ps(dz, az));
        const __m128 wide = _mm_add_ps(r, _mm_mul_ps(dist, S(0.03f)));
        const __m128 aimed = _mm_and_ps(_mm_and_ps(_mm_cmpgt_ps(along, _mm_setzero_ps()), _mm_cmple_ps(dist, S(s_far_cm))),
                                        _mm_cmple_ps(_mm_sub_ps(d2, _mm_mul_ps(along, along)), _mm_mul_ps(wide, wide)));
        const __m128 close = _mm_min_ps(_mm_mul_ps(r, near_per_radius), near_most);
        const __m128 fast = _mm_cmpgt_ps(v, S(500.0f));
        /* as far as something of a person's size would look */
        const __m128 looks = _mm_mul_ps(dist, _mm_max_ps(S(0.5f), _mm_min_ps(S(1.5f), _mm_div_ps(S(110.0f), r))));
        for (int wider = 0; wider < 2; wider++) {
            const __m128 w = S(wider ? 1.2f : 1.0f);
            const __m128 every = _mm_or_ps(_mm_or_ps(aimed, _mm_and_ps(scope, _mm_and_ps(view, _mm_cmple_ps(dist, _mm_mul_ps(scope_far, w))))), _mm_or_ps(_mm_and_ps(view, _mm_cmple_ps(dist, _mm_mul_ps(close, w))), _mm_cmple_ps(any, _mm_mul_ps(S(800.0f), w))));
            const __m128 in_world = _mm_or_ps(_mm_cmple_ps(looks, _mm_mul_ps(S(s_near_cm), w)), _mm_and_ps(fast, _mm_cmple_ps(dist, _mm_mul_ps(S(s_far_cm), w))));
            const __m128 out_world = _mm_cmple_ps(any, _mm_mul_ps(S(1500.0f), w)), out_far = _mm_cmple_ps(any, _mm_mul_ps(S(s_near_cm), w));
            const __m128i one = _mm_set1_epi32(1);
            const __m128i in = _mm_add_epi32(one, _mm_andnot_si128(_mm_castps_si128(in_world), one));
            const __m128i out = _mm_add_epi32(_mm_add_epi32(one, _mm_andnot_si128(_mm_castps_si128(out_world), one)),
                                              _mm_andnot_si128(_mm_castps_si128(_mm_or_ps(out_far, out_world)), one));
            const __m128i t = _mm_andnot_si128(_mm_castps_si128(every), _mm_blendv_epi8(out, in, _mm_castps_si128(view)));
            const int four = _mm_cvtsi128_si32(_mm_shuffle_epi8(t, _mm_set1_epi32(0x0C080400)));
            memcpy((wider ? o_down : o_up) + i, &four, 4);
        }
    }
#undef S
}
/* who belongs to the pedestrian and the traffic manager. The rest of the people and cars are a mission's */
static void read_managers(void)
{
    s_npeds = s_ncars = 0;
    const uint32_t P = g_inf2_ped_mgr, at = R32(TRAFFIC_AT), T = gok(at) ? R32(at) : 0u;
    if (gok(P)) {
        const uint32_t list = R32(P + 0x180u), n = R32(P + 0x184u);
        if (gok(list) && n <= 256u) for (uint32_t k = 0; k < n; k++) { const uint32_t w = R32(list + 48u * k + 0x20u); if (gok(w)) s_peds[s_npeds++] = w; }
    }
    if (gok(T)) {
        const uint32_t list = R32(T + 0x1E0u), n = R32(T + 0x1D4u);
        if (gok(list) && n <= 256u) for (uint32_t k = 0; k < n; k++) { const uint32_t c = R32(list + 4u * k); if (gok(c)) s_cars[s_ncars++] = c; }
    }
    for (uint32_t i = 0; i < s_n; i++) {
        uint32_t in = 0;
        if (o_kind[i] == K_NPC) for (uint32_t k = 0; k < s_npeds; k++) in |= o_key[i] - s_peds[k] + 0x1FFu < 0x3FFu;     /* (the entry may point a few bytes in) */
        else if (o_kind[i] == K_CAR) for (uint32_t k = 0; k < s_ncars; k++) in |= o_key[i] == s_cars[k];
        else continue;
        o_flags[i] = (uint8_t)((o_flags[i] & ~F_MANAGED) | (in ? F_MANAGED : 0));
    }
}
/* the limits its kind and state put on the tier its place gives it */
static inline int limited(uint32_t i, int t)
{
    const uint8_t f = o_flags[i];
    if ((f & F_PINNED) || !s_blend || (!s_blend_skins && (f & F_SKINNED))) return WC_EVERY_FRAME;
    switch (o_kind[i]) {
    case K_PINNED: return WC_EVERY_FRAME;               /* (its address was another kind's before) */
    case K_LOOSE: return o_speed[i] > 50.0f && t > WC_WORLD ? WC_WORLD : t;
    case K_CAR:                                         /* not the traffic's: parked, or a mission's or somebody's when it drives */
        if (f & F_MANAGED) return t;
        return o_speed[i] > 50.0f ? WC_EVERY_FRAME : t > WC_WORLD ? WC_WORLD : t;
    case K_NPC:
        if (!(f & F_FIGHTER)) return f & F_MANAGED || t < WC_WORLD ? t : WC_WORLD;      /* not the crowd's: a mission's */
        break;
    case K_FIGHTER: break;
    default: return t > WC_WORLD ? WC_WORLD : t;
    }
    /* somebody who fights */
    if (f & F_TARGET) return WC_EVERY_FRAME;
    const float x = o_x[i] - s_cam.cole[0], y = o_y[i] - s_cam.cole[1], z = o_z[i] - s_cam.cole[2];
    if (x * x + y * y + z * z < 6000.0f * 6000.0f) return WC_EVERY_FRAME;
    return t > WC_WORLD ? WC_WORLD : t;
}
static int cars_at_30(void)                             /* PS3_PC_WORLDCLOCK_CARS */
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_PC_WORLDCLOCK_CARS"); on = !(e && e[0] == '0' && !e[1]); }
    return on;
}
/* the tier whose rate it is updated at: its own, but no car on its springs slower than the world */
static inline int rate_of(uint32_t i, int t) { return t > WC_WORLD && o_kind[i] == K_CAR && cars_at_30() ? WC_WORLD : t; }
static int s_roll_play;                                      /* this frame's answers in roll(): the player's camera; what Cole is on */
static uint32_t s_roll_ridden;
/* why a person is updated every frame (the log line) */
enum { Y_ALL, Y_OK, Y_CUT, Y_STORY, Y_HOT, Y_PLACE, Y_FOE, Y_ALONE, Y_HELD };
static int why_every(uint32_t i, int play, double now)
{
    const uint8_t f = o_flags[i];
    if (o_tier[i] != WC_EVERY_FRAME) return Y_OK;
    if (!play) return Y_CUT;
    if (f & F_PINNED) return Y_STORY;
    if (o_hot[i] > now) return Y_HOT;
    if (o_up[i] == WC_EVERY_FRAME) return Y_PLACE;
    if (f & (F_FIGHTER | F_TARGET)) return Y_FOE;
    return f & F_MANAGED ? Y_HELD : Y_ALONE;
}
/* frames from `frame` until its place in the interval comes round, 0 = then */
static inline uint32_t turn_from(uint32_t i, uint32_t every, uint32_t frame)
{
    const uint32_t mine = (uint32_t)((uint64_t)o_phase[i] * every >> 32), now = frame % every;
    return mine >= now ? mine - now : mine + every - now;
}
static inline uint32_t frames_to_turn(uint32_t i, uint32_t every) { return turn_from(i, every, s_frame); }
static int even(void)                                   /* PS3_PC_WORLDCLOCK_EVEN */
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_PC_WORLDCLOCK_EVEN"); on = !(e && e[0] == '0' && !e[1]); }
    return on;
}
/* the frame of its next update, from the one it had last (o_ran) */
static void plan(uint32_t i, uint32_t t, uint32_t every)
{
    if (o_plan[i] != t + 1u) {                          /* new at this rate: somewhere between half an interval and one and a third */
        const uint32_t half = (every + 1u) / 2u, to = half + turn_from(i, every, o_ran[i] + half), most = every + every / 3u;
        o_next[i] = o_ran[i] + (to < most ? to : most);
        o_plan[i] = (uint8_t)(t + 1u);
        return;
    }
    const uint32_t on = turn_from(i, every, o_ran[i] + every), back = every - on, step = every < 16u ? 1u : every / 8u;
    if (!on) o_next[i] = o_ran[i] + every;
    else if (2u * on < every) o_next[i] = o_ran[i] + every + (on < step ? on : step);
    else o_next[i] = o_ran[i] + every - (back < step ? back : step);
}
static void update_of(uint32_t i) { o_serial[i] = after(o_serial[i]); o_new[i] = s_frame; }

static void intervals(void)
{
    float d = s_len[REAL];
    if (!s_delta) s_delta = d;
    if (even()) {                                       /* over about half a second, whatever the rate; five in a row on one side, far from it, are the new one */
        static int far_off;
        static float sum;
        const float most = 1.35f * s_delta, least = 0.74f * s_delta;
        const int side = d > most ? 1 : d < least ? -1 : 0;
        if (!side || side * far_off < 0) { far_off = 0; sum = 0; }
        if (side) { far_off += side; sum += d; }
        if (far_off >= 5 || far_off <= -5) { s_delta = sum / 5.0f; far_off = 0; sum = 0; }
        else {
            d = side > 0 ? most : side < 0 ? least : d;
            const float k = 2.0f * d;
            s_delta += (d - s_delta) * (k < 0.25f ? k : 0.25f);
        }
    } else {
        if (d > 2.5f * s_delta) d = 2.5f * s_delta;     /* one slow frame is not the rate */
        s_delta += (d - s_delta) * 0.05f;
    }
    if (s_delta < 0.0005f) s_delta = 0.0005f;
    for (int t = WC_WORLD; t <= WC_HIDDEN; t++) {       /* the nearest number of frames, rather a few more updates than fewer; kept
                                                         * while it still fits: each change moves everybody's place */
        const float n = kPeriod[t] / s_delta, is = (float)s_every[t];
        if (n > 1.1f * is + 0.55f || n < 0.9f * is - 0.35f) { const uint32_t e = (uint32_t)(n + 0.4f); s_every[t] = e ? e : 1u; }
    }
}
/* ---- the shared counters (pc_stats.h): what s_c gained in this frame ---- */
#define S_ROWS 22
static const struct { const uint64_t* at; const char *name, *what; } s_row[S_ROWS] = {
    { &s_c.tier[0], "objects updated every frame", "objects near you or busy, updated in every frame" },
    { &s_c.tier[1], "objects updated at 30", "objects updated 30 times a second" },
    { &s_c.tier[2], "objects updated at 15", "far objects updated 15 times a second" },
    { &s_c.tier[3], "objects hidden", "objects out of view, updated 7.5 times a second" },
    { &s_c.ran[0], "object updates run", "object updates done in this frame" }, { &s_c.ran[1], "object updates run", "" },
    { &s_c.ran[2], "object updates run", "" }, { &s_c.ran[3], "object updates run", "" },
    { &s_c.left[1], "object updates left out", "object updates not needed in this frame" }, { &s_c.left[2], "object updates left out", "" },
    { &s_c.left[3], "object updates left out", "" },
    { &s_c.who[Y_ALL], "people", "people in the world" },
    { &s_c.who[Y_OK], "people below every frame", "people updated less often than every frame" },
    { &s_c.who[Y_CUT], "people every frame: scene", "updated every frame because a scene is playing" },
    { &s_c.who[Y_STORY], "people every frame: story", "updated every frame because they are story characters" },
    { &s_c.who[Y_HOT], "people every frame: event", "updated every frame because something happened to them" },
    { &s_c.who[Y_PLACE], "people every frame: near", "updated every frame because they are near or aimed at" },
    { &s_c.who[Y_FOE], "people every frame: foes", "updated every frame because they are fighting you" },
    { &s_c.who[Y_ALONE], "people every frame: on their way", "foes or mission people still moving to their slower rate" },
    { &s_c.who[Y_HELD], "people every frame: going down", "people on their way down to a slower rate" },
    { &s_c.once, "object updates at once", "objects updated early because their rate went up" },
    { &s_c.late, "object updates overdue", "objects updated because they had waited too long" },
};
static uint64_t* s_slot_of[S_ROWS];
static uint64_t s_sent[S_ROWS];
static void stats_slots(void)
{
    for (int i = 0; i < S_ROWS; i++) s_slot_of[i] = pc_stat_slot("World", s_row[i].name, s_row[i].what, PC_STAT_COUNT);
}
static void stats_frame(void)
{
    if (!s_slot_of[0]) return;
    for (int i = 0; i < S_ROWS; i++) {
        const uint64_t v = *s_row[i].at;
        if (v != s_sent[i]) pc_stat_add(s_slot_of[i], v - s_sent[i]);
        s_sent[i] = v;
    }
}

static void report(void)
{
    if (!s_said) s_said = s_t[REAL];
    if (s_t[REAL] - s_said < 30.0 || !s_c.frames) return;
    const double f = (double)s_c.frames;
    fprintf(stderr, "[worldclock] 30 s: objects a frame: every %.1f, world %.1f, far %.1f, hidden %.1f; updates a frame: run %.1f + %.1f + %.1f + %.1f, "
            "left out %.1f + %.1f + %.1f; at once %llu, by events %llu, waited too long %llu; %.0f%% of the frames not the player's camera; "
            "every %u / %u / %u frames%s%s\n",
            s_c.tier[0] / f, s_c.tier[1] / f, s_c.tier[2] / f, s_c.tier[3] / f, s_c.ran[0] / f, s_c.ran[1] / f, s_c.ran[2] / f, s_c.ran[3] / f,
            s_c.left[1] / f, s_c.left[2] / f, s_c.left[3] / f, (unsigned long long)s_c.once, (unsigned long long)s_c.events, (unsigned long long)s_c.late,
            100.0 * s_c.held / f, s_every[1], s_every[2], s_every[3], s_n >= CAP ? "; TABLE FULL" : "",
            !s_blend ? "; nothing is blended: every object every frame" : !s_blend_skins ? "; skins are not blended: whoever has one, every frame" : "");
    fprintf(stderr, "[worldclock] people: %.1f a frame, %.1f below every frame; every frame: %.1f in a scene, %.1f story characters, %.1f something happened to, "
            "%.1f near or aimed at, %.1f foes, %.1f foes or a mission's on their way (%u people in the crowd's list), %.1f on their way down\n", s_c.who[Y_ALL] / f, s_c.who[Y_OK] / f, s_c.who[Y_CUT] / f,
            s_c.who[Y_STORY] / f, s_c.who[Y_HOT] / f, s_c.who[Y_PLACE] / f, s_c.who[Y_FOE] / f, s_c.who[Y_ALONE] / f, s_npeds, s_c.who[Y_HELD] / f);
    memset(&s_c, 0, sizeof s_c);
    memset(s_sent, 0, sizeof s_sent);
    s_said = s_t[REAL];
}

static void roll(uint64_t stamp)
{
    const int was_paused = s_paused;
    const uint32_t last = s_frame;
    const double game = s_t[GAME], real = s_t[REAL];
    s_stamp = stamp;
    if (s_frame) memcpy(s_hist[s_frame & (HIST - 1u)], s_t, sizeof s_t);
    if (!++s_frame) s_frame = 1;
    if (s_depth) {                                      /* (the game has written its lengths anew: nothing to put back) */
        static int said;
        if (!said++) fprintf(stderr, "[worldclock] a frame began inside an object's own time: a wc_leave is missing (said once)\n");
        s_depth = 0;
    }
    for (int k = 0; k < 3; k++) { s_bits[k] = R32(kLength[k]); s_len[k] = length_of(s_bits[k]); if (!s_len[k]) s_bits[k] = asu(0.0f); }
    s_len[REAL] = length_of(R32(CLOCK));
    s_paused = s_len[GAME] == 0.0f;
    for (int k = 0; k < CLOCKS; k++) if (k != REAL || !s_paused) s_t[k] += s_len[k];
    if (!wc_on()) return;

    /* the turns of the frame that ended are used up now, however often they were asked about */
    if (!was_paused)
        for (uint32_t i = 0; i < s_n; i++) {
            if (o_ask[i] != last) continue;
            const int t = o_tier[i];
            if (!o_due[i]) { s_c.left[t]++; continue; }
            s_c.ran[t]++;
            const double rest = game - o_game[i] - DT_MAX;              /* longer than one step may be: the rest next time */
            o_game[i] = game - (rest > 0.0 ? rest < DT_MAX ? rest : DT_MAX : 0.0);
            o_real[i] = real; o_ran[i] = last;
        }
    if (s_paused) return;                               /* everybody runs, with no time, as in the game; nothing moves on here */

    s_c.frames++;
    intervals();
    if ((s_frame & 31u) == 0) for (uint32_t i = s_n; i-- > 0;) if (s_t[REAL] - o_seen[i] > 2.0) row_remove(i);
    const int skins_were = s_blend_skins;
    s_blend = s_ask_blend[0] && s_ask_blend[0]();
    s_blend_skins = s_blend && s_ask_blend[1] && s_ask_blend[1]();
    const int all = skins_were && !s_blend_skins;       /* nobody blends them from here on: who has one? */
    for (uint32_t i = 0; i < s_n; i++) {
        o_flags[i] &= (uint8_t)~F_AT_ONCE;
        if (o_ran[i] == last || ((s_frame + i) & 15u) == 0 || all) look_at(i);
    }
    {   /* the thing whose joint sways the camera is not drawn, so nobody blends it: the camera takes it as it is, in every picture. (Here, once a
         * frame: one more branch in look_at() and the compiler drops what the speed profile knows about that) */
        const int sway = find(R32(CAMERA_SWAY_AT));
        if (sway >= 0) o_flags[sway] |= F_PINNED;
    }
    if ((s_frame & 3u) == 0) read_managers();
    read_camera();
    const int play = s_roll_play = s_cam.ok && ps3_title_view_gameplay(ps3_ms_now()) == 1;
    if (play) pass(); else s_c.held++;
    const uint32_t cole = R32(COLE_AT), ridden = s_roll_ridden = gok(cole) && vm_base[cole + 0x64u] ? R32(cole + 0x1Cu) : 0u;
    const double now = s_t[REAL];
    static uint16_t hung[CAP];
    uint32_t nhung = 0;
    for (uint32_t i = 0; i < s_n; i++) {
        int up = WC_EVERY_FRAME, down = WC_EVERY_FRAME, t = o_tier[i], once = (o_flags[i] & F_AT_ONCE) != 0;
        if (play && o_hot[i] <= now && o_key[i] != ridden) {
            up = limited(i, o_up[i]); down = limited(i, o_down[i]);
            if (o_steady[i] > now) { up = up > WC_WORLD ? WC_WORLD : up; down = down > WC_WORLD ? WC_WORLD : down; }
        }
        if (up < t) { t = up; once = 1; o_hold[i] = now + 0.5; }
        else if (down <= t) o_hold[i] = now + 0.5;
        else if (now >= o_hold[i]) { t++; o_hold[i] = now + 0.25; }
        o_tier[i] = (uint8_t)t;
        if (o_parent[i]) { hung[nhung++] = (uint16_t)i; continue; }
        const int pace = rate_of(i, t);
        o_pace[i] = (uint8_t)pace;
        const uint32_t every = s_every[pace], since = s_frame - o_ran[i];
        const double waited = now - o_real[i];
        int due = t == WC_EVERY_FRAME || every <= 1u || once;
        if (due) o_plan[i] = 0;
        else if (even()) {
            if (o_ran[i] == last || o_plan[i] != pace + 1u) plan(i, (uint32_t)pace, every);
            due = (int32_t)(s_frame - o_next[i]) >= 0;
        } else if (frames_to_turn(i, every) == 0 && 2u * since >= every) due = 1;
        if (!due && waited > 1.45 * kPeriod[pace]) { due = 1; s_c.late++; }
        if (once) s_c.once++;
        o_due[i] = (uint8_t)due;
    }
    for (uint32_t k = 0; k < nhung; k++) {              /* with what it hangs on, in the same frames */
        const uint32_t i = hung[k];
        int root = (int)i, steps = 0;
        while (root >= 0 && o_parent[root] && steps++ < 16) root = find(o_parent[root]);
        if (root < 0 || o_parent[root]) { o_tier[i] = o_pace[i] = WC_EVERY_FRAME; o_due[i] = 1; continue; }     /* on Cole, or on something unknown */
        o_tier[i] = o_tier[root]; o_pace[i] = o_pace[root]; o_due[i] = o_due[root]; o_phase[i] = o_phase[root]; o_next[i] = o_next[root];
    }
    for (uint32_t i = 0; i < s_n; i++) {                /* how the picture lies between its last two states */
        const int t = o_tier[i], pace = o_pace[i];
        const uint32_t every = s_every[pace];
        s_c.tier[t]++;
        if (o_kind[i] == K_NPC) { s_c.who[Y_ALL]++; s_c.who[why_every(i, play, now)]++; }
        if (o_due[i] && o_ask[i] == last) update_of(i); /* it is asked every frame: it will run in this one */
        if (t == WC_EVERY_FRAME || every <= 1u) { o_alpha[i] = 1.0f; continue; }
        if (o_due[i]) { o_alpha[i] = 0.0f; continue; }
        uint32_t left = even() ? o_next[i] - s_frame : frames_to_turn(i, every);
        if (!even() && 2u * (s_frame + left - o_ran[i]) < every) left += every;
        const double e = now - o_real[i], most = 1.45 * kPeriod[pace] - e, rest = (double)left * s_delta;
        const double a = e / (e + (rest < most ? rest : most > s_delta ? most : s_delta));
        if (!(a < 1.0)) o_alpha[i] = 1.0f;
        else if (a > o_alpha[i]) o_alpha[i] = (float)a; /* never back before the next update */
    }
    show_all();
    stats_frame();
    report();
}
static void roll_if_new(void)
{
    const uint64_t stamp = (uint64_t)R32(CLOCK + 0xE0u) << 32 | R32(CLOCK + 0xE4u);
    if (__builtin_expect(stamp == s_stamp && s_frame, 1)) return;
    /* inf2_rthread.c PS3_GCLOCK_CARRY moves the stamp back a little at the frame's end: the same frame */
    if (s_frame && stamp < s_stamp && s_stamp - stamp < 79800000ull) return;
    roll(stamp);
}
void wc_frame(void) { if (is_main()) roll_if_new(); }

/* ---- the questions -------------------------------------------------------------------------------------------------- */
static float step_of(uint32_t i)
{
    if (o_ran[i] + 1u == s_frame) return asf(s_bits[GAME]);         /* the frame's own number, to the bit */
    const double d = s_t[GAME] - o_game[i];
    return d < DT_MAX ? d > 0.0 ? (float)d : 0.0f : DT_MAX;
}
/* its answer for this frame, fixed from now on */
static void fix(uint32_t i)
{
    if (o_latch[i] == s_frame) return;
    o_latch[i] = s_frame;
    if (o_vt[i] != R32(o_key[i])) {                     /* another object lives here now */
        float radius;
        const uint32_t vt = R32(o_key[i]);
        const int kind = kind_of(class_of(vt), &radius);
        const uint32_t serial = o_serial[i];            /* counts on: a new state, never an old number again */
        row_start(i, o_key[i], vt, kind, radius);
        o_serial[i] = serial;
        update_of(i);
        o_latch[i] = s_frame;
        show_one(i);
    }
}
int wc_due(uint32_t obj, float* dt)
{
    if (!is_main()) { if (dt) *dt = length_of(R32(kLength[GAME])); return 1; }
    roll_if_new();
    obj = lead_key(obj);
    int i = wc_on() ? find(obj) : -1;
    if (i < 0 && wc_on() && (i = row_add(obj, 1)) < 0 && s_n >= CAP) s_c.full++;
    if (i < 0 || s_paused) { if (dt) *dt = s_len[GAME]; if (i >= 0) o_seen[i] = o_asked[i] = s_t[REAL]; return 1; }
    if (o_ask[i] != s_frame) {
        fix((uint32_t)i);
        if (o_ask[i] != s_frame - 1u && s_t[REAL] - o_asked[i] > 0.3) {  /* nobody updated it for a while: that time was not its own */
            o_ran[i] = s_frame - 1u; o_game[i] = s_t[GAME] - s_len[GAME]; o_real[i] = s_t[REAL] - s_len[REAL];
            o_due[i] = 1;
        }
        if (o_due[i] && o_ask[i] != s_frame - 1u) {     /* roll() did not count on it */
            update_of((uint32_t)i);
            o_alpha[i] = o_tier[i] == WC_EVERY_FRAME || s_every[o_pace[i]] <= 1u ? 1.0f : 0.0f;
            show_one((uint32_t)i);
        }
        o_ask[i] = s_frame; o_seen[i] = o_asked[i] = s_t[REAL];
    }
    if (dt) *dt = step_of((uint32_t)i);
    return o_due[i];
}
int wc_peek(uint32_t obj)
{
    if (!is_main() || !wc_on()) return 1;
    roll_if_new();
    const int i = find(lead_key(obj));
    if (i < 0 || s_paused) return 1;
    fix((uint32_t)i);
    return o_due[i];
}
int wc_turn(uint32_t obj)
{
    if (!is_main() || !wc_on()) return 1;
    roll_if_new();
    const int i = find(lead_key(obj));
    if (i < 0 || s_paused || o_due[i]) return 1;
    o_latch[i] = s_frame;                               /* told no: a promotion counts from the next frame on */
    return 0;
}
int wc_tier(uint32_t obj)
{
    if (!wc_on()) return WC_EVERY_FRAME;
    if (t_main <= 0) { uint32_t t; uint64_t s; return shown_get(obj, &t, &s) ? (int)t : WC_EVERY_FRAME; }
    roll_if_new();
    obj = lead_key(obj);
    int i = find(obj);
    if (i < 0 && (i = row_add(obj, 0)) < 0) return WC_EVERY_FRAME;
    o_seen[i] = s_t[REAL];
    return o_tier[i];
}
static void promote(uint32_t i, float seconds, int by, const void* caller)
{
    const double until = s_t[REAL] + (seconds > 0.0f ? seconds < 30.0f ? seconds : 30.0f : 0.0f);
    if (until > o_hot[i]) { o_hot[i] = until; o_by[i] = (int16_t)by; o_caller[i] = caller; }
    o_hold[i] = o_hot[i] + 0.5;
    if (o_tier[i] == WC_EVERY_FRAME && o_due[i]) return;
    o_tier[i] = WC_EVERY_FRAME; o_alpha[i] = 1.0f;
    if (o_latch[i] != s_frame && !o_due[i]) {           /* nobody was told no yet: in this frame still */
        o_due[i] = 1; s_c.once++;
        if (o_ask[i] == s_frame - 1u) update_of(i);
    }
    show_one(i);
}
void wc_promote(uint32_t obj, float seconds)
{
    if (!is_main() || !wc_on()) return;
    roll_if_new();
    obj = lead_key(obj);
    int i = find(obj);
    if (i < 0 && (i = row_add(obj, 1)) < 0) return;
    o_seen[i] = s_t[REAL];
    promote((uint32_t)i, seconds, WC_BY_CALL, __builtin_return_address(0));
}
void wc_steady(uint32_t obj, float seconds)
{
    if (!is_main() || !wc_on()) return;
    roll_if_new();
    obj = lead_key(obj);
    int i = find(obj);
    if (i < 0 && (i = row_add(obj, 1)) < 0) return;
    const double until = s_t[REAL] + (seconds > 0.0f ? seconds < 30.0f ? seconds : 30.0f : 0.0f);
    if (until > o_steady[i]) o_steady[i] = until;       /* (one that is slower now comes up at the next frame's start) */
}
void wc_forget(uint32_t obj)
{
    if (!is_main() || !wc_on()) return;
    const int i = find(obj), e = group_find(obj);
    if (i >= 0) row_remove((uint32_t)i);
    show_change(obj, WC_EVERY_FRAME, asu(1.0f));        /* unknown from here on, not from the next frame on */
    if (e >= 0) {                                       /* (one with members stays until they have another lead) */
        for (int m = g_first[e]; m >= 0; m = g_next[m]) { g_upto[m] = 0; show_change(g_key[m], WC_EVERY_FRAME, asu(1.0f)); }
        group_leave(e); group_drop(e);
    }
}
void wc_lead(uint32_t obj, uint32_t lead)
{
    if (!is_main() || !wc_on() || !obj) return;
    roll_if_new();
    if (lead == obj) lead = 0;
    int e = group_find(obj);
    const int was = e >= 0 ? g_lead[e] : -1;
    if (was >= 0 ? g_key[was] == lead : !lead) return;
    if (!lead) {                                        /* by itself again: its own row counts on from there */
        const uint32_t serial = g_serial[e];
        group_leave(e); group_drop(e);
        int i = find(obj);
        if (i < 0) i = row_add(obj, 1);
        if (i >= 0) { o_serial[i] = serial; show_one((uint32_t)i); }
        else show_change(obj, WC_EVERY_FRAME, asu(1.0f));
        return;
    }
    if (was < 0) {
        const int own = find(obj);
        if (e < 0 && (e = group_make(obj)) < 0) return; /* (no room: it stays by itself) */
        g_serial[e] = own >= 0 ? o_serial[own] : 0u;
    } else group_leave(e);
    const int l = group_make(lead);
    if (l < 0) { group_drop(e); return; }
    g_lead[e] = l; g_next[e] = g_first[l]; g_first[l] = e;
    const int i = find(lead);
    if (i >= 0 && !s_blend_skins && skinned(obj)) o_flags[i] |= F_SKINNED;
    g_upto[e] = i >= 0 ? o_serial[i] : 0u;
    if (!g_serial[e] || (i >= 0 && o_new[i] == s_frame)) g_serial[e] = after(g_serial[e]);      /* (its lead runs in this very frame) */
    if (i >= 0 && o_serial[i]) show_change(obj, o_tier[i], member_state(e, (uint32_t)i));
    else show_change(obj, WC_EVERY_FRAME, asu(1.0f));   /* a lead that is not on the clock: nor is it */
}
float wc_alpha(uint32_t obj)
{
    uint32_t t; uint64_t s;
    return wc_on() && shown_get(obj, &t, &s) ? asf((uint32_t)s) : 1.0f;
}
uint32_t wc_serial(uint32_t obj)
{
    uint32_t t; uint64_t s;
    return wc_on() && shown_get(obj, &t, &s) ? (uint32_t)(s >> 32) : 0u;
}

uint32_t wc_objects(uint32_t* keys, uint32_t cap, int held)
{
    if (!is_main() || !wc_on()) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < s_n; i++) {
        if (!o_serial[i] || (held && o_tier[i] == WC_EVERY_FRAME)) continue;
        const int e = group_find(o_key[i]);
        if ((e < 0 || g_lead[e] < 0) && n < cap) keys[n++] = o_key[i];
        for (int m = e >= 0 ? g_first[e] : -1; m >= 0 && n < cap; m = g_next[m]) keys[n++] = g_key[m];
    }
    return n;
}
/* [debug] as roll() and limited() decide it, in their order; kept beside them on purpose */
static int why_is(uint32_t i, float* left)
{
    const double now = s_t[REAL];
    const uint8_t f = o_flags[i];
    const int t = o_tier[i], k = o_kind[i];
    *left = 0.0f;
    if (s_paused) return WC_WHY_PAUSED;
    if (o_parent[i]) {
        int root = (int)i, steps = 0;
        while (root >= 0 && o_parent[root] && steps++ < 16) root = find(o_parent[root]);
        return root < 0 || o_parent[root] ? WC_WHY_PARENT_UNKNOWN : WC_WHY_ON_PARENT;
    }
    if (t == WC_EVERY_FRAME) {
        if (!s_roll_play) return WC_WHY_SCENE;
        if (o_hot[i] > now) { *left = (float)(o_hot[i] - now); return WC_WHY_EVENT; }
        if (o_key[i] == s_roll_ridden) return WC_WHY_RIDDEN;
        if (f & F_PINNED) return f & F_PLACED ? WC_WHY_STORY : WC_WHY_NO_PLACE;
        if (!s_blend) return WC_WHY_NO_BLEND;
        if (!s_blend_skins && (f & F_SKINNED)) return WC_WHY_NO_SKIN_BLEND;
        if (k == K_PINNED) return WC_WHY_KIND;
        if (k == K_CAR && !(f & F_MANAGED) && o_speed[i] > 50.0f) return WC_WHY_DRIVING;
        if (k == K_FIGHTER || (k == K_NPC && (f & F_FIGHTER))) {
            if (f & F_TARGET) return WC_WHY_TARGET;
            if (limited(i, WC_HIDDEN) == WC_EVERY_FRAME) return WC_WHY_FIGHT;
        }
        if (o_up[i] == WC_EVERY_FRAME) return WC_WHY_NEAR;
    }
    const int down = s_roll_play ? limited(i, o_down[i]) : t;
    if (o_steady[i] > now && t == WC_WORLD && down > t) { *left = (float)(o_steady[i] - now); return WC_WHY_STEADY; }
    if (down > t) { *left = o_hold[i] > now ? (float)(o_hold[i] - now) : 0.0f; return WC_WHY_GOING_DOWN; }
    if (t == WC_WORLD && o_down[i] > WC_WORLD) return WC_WHY_KEPT_WORLD;
    return t == WC_WORLD ? WC_WHY_IN_VIEW : t == WC_FAR ? WC_WHY_FAR : t == WC_HIDDEN ? WC_WHY_OUT_OF_VIEW : WC_WHY_NEAR;
}
int wc_explain(uint32_t obj, wc_why_t* out)
{
    memset(out, 0, sizeof *out);
    out->why = wc_on() ? WC_WHY_NOT_ON_IT : WC_WHY_OFF; out->tier = WC_EVERY_FRAME; out->every = 1; out->by = WC_BY_NOBODY;
    if (!is_main() || !wc_on() || !s_frame) return 0;
    const uint32_t lead = lead_key(obj);
    const int i = find(lead);
    if (i < 0) return 0;
    const uint32_t r = (uint32_t)i;
    out->tier = o_tier[r]; out->why = why_is(r, &out->left);
    out->by = o_by[r]; out->caller = o_caller[r];
    out->since = (float)(s_t[REAL] - o_real[r]);
    out->every = s_every[o_pace[r]]; out->lead = lead == obj ? 0u : lead;
    out->vtable = o_vt[r]; out->radius = o_radius[r]; out->speed = o_speed[r];
    out->at[0] = o_x[r]; out->at[1] = o_y[r]; out->at[2] = o_z[r];
    return 1;
}
void wc_blending(int (*rigid)(void), int (*skins)(void)) { s_ask_blend[0] = rigid; s_ask_blend[1] = skins; }

/* ---- the game's event bus: 0x30A038 RaiseEvent(r3 bus, r4 event, r5 -> {entries, count}), an entry {kind, value}, kinds 0 and 1
 * an object. What it says about an object on the clock makes that one run every frame for a while ---- */
static uint8_t s_event_s[128];                          /* seconds */
static ppu_hook_fn s_before_events;
static void hook_events(ppu_context* c, ppu_hook_body body)
{
    const uint32_t ev = (uint32_t)c->gpr[4], at = (uint32_t)c->gpr[5];
    if (c->thread_id == 1 && ev < 128u && s_event_s[ev] && gok(at) && is_main()) {
        const uint32_t list = R32(at), n = R32(at + 4u);
        if (gok(list) && n <= 16u)
            for (uint32_t k = 0; k < n; k++) {
                if (R32(list + 8u * k) > 1u) continue;
                roll_if_new();
                const int i = find(lead_key(R32(list + 8u * k + 4u)));
                if (i >= 0) { s_c.events++; promote((uint32_t)i, (float)s_event_s[ev], (int)ev, NULL); }
            }
    }
    if (s_before_events) s_before_events(c, body); else ppu_hook_call(c, body);
}
void inf2_worldclock_install(void)
{
    static int done;
    if (done++) return;
    stats_slots();
    pc_switch_add("PS3_PC_WORLDCLOCK", "World", "far and hidden things are updated less often", wc_on(), NULL);
    pc_switch_add("PS3_PC_WORLDCLOCK_CARS", "World", "cars in traffic are updated 30 times a second at least: their springs need it", wc_on() && cars_at_30(), NULL);
    pc_switch_add("PS3_PC_WORLDCLOCK_EVEN", "World", "their updates keep an even rhythm when the frame rate wanders", even(), NULL);
    const char* e = getenv("PS3_PC_WORLDCLOCK_EVENTS");
    int events = wc_on() && !(e && e[0] == '0' && !e[1]);
    if (events) {
        static const uint8_t what[][2] = { {2, 3}, {5, 1}, {7, 3}, {11, 2}, {12, 3}, {13, 3}, {14, 3}, {17, 3}, {18, 3}, {21, 3}, {22, 3}, {25, 2},
            {28, 1}, {37, 2}, {38, 2}, {39, 2}, {44, 2}, {64, 2}, {65, 1}, {67, 2}, {68, 1}, {69, 2}, {86, 3}, {87, 3}, {90, 3}, {91, 3}, {95, 1},
            {97, 1}, {102, 3}, {103, 3}, {104, 2}, {107, 3} };
        for (size_t k = 0; k < sizeof what / sizeof what[0]; k++) s_event_s[what[k][0]] = what[k][1];
        s_before_events = ppu_hook_get(0x0030A038u);
        events = ppu_hook_exists(0x0030A038u) && ppu_hook_set(0x0030A038u, hook_events);
    }
    if (wc_on())
        fprintf(stderr, "[worldclock] on: near things every frame, the world 30 Hz, past %.0f m 15 Hz, out of view 7.5 Hz; events %s (PS3_PC_WORLDCLOCK)\n",
                s_near_cm / 100.0f, events ? "on" : "off (no slot 0030A038 in this lift, or PS3_PC_WORLDCLOCK_EVENTS=0)");
    else fprintf(stderr, "[worldclock] off (PS3_PC_WORLDCLOCK=0)\n");
}
