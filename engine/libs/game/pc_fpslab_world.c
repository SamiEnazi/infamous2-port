/* pc_fpslab_world.c -- what the frame-rate lab reads of the game (pc_fpslab.h). Title knowledge for the v1.04 EBOOT.
 * On the game's thread, from Cole's update. Nothing of the game is written and none of its functions is called; an address is
 * looked at only when its page is the game's plain memory, as in inf2_debug_world.c.
 *
 *   sure (seen in the running game by the port's own tools): Cole +0x1560 place, +0x1570 velocity (a copy), +0x7F0 / +0x7EC
 *     health and its top, +0x1F68 / +0x1F70 energy and its top; the clock 0xA2C500 (+0 length, +4 world ticks, +0x10 world scale);
 *     the camera [0xAA12A0] +0x70 ahead; an object's place +0xE0, its body +0x138 (word 0 = object + 0x130, word 1 the list: 5 moved
 *     by the game, 6 asleep, 7 awake); the class lists 0xA94E80 + 0xA06C + 8 * class, next +0x38 (0x10F980 walks them, light_glow.cpp
 *     too); class numbers (the names at 0x9E9CFC); the traffic's cars [[0x9A66CC]] +0x1E0, +0x1D4 how many (inf2_worldclock.c)
 *     the clock's 19 factors +0x34 (inf2_debug_time.c); Cole +0x3C0 what is under him (0 = nothing, and that only from half a metre above it)
 *   from the code, not checked in a run: the clock's +8 the world's length as this object has it; the pad [0x9A4CC0] +4 +8 left stick,
 *     +0x10 +0x14 right stick, +0x1C held (0x1991D8); JumpSkill (class 408, there only while he jumps or falls) +0x118 jump state,
 *     +0x120 fall state (2 = Static Thrusters); the gun skill (class 406) +0x724 his state (7 in the air, 13 and 14 on something he
 *     climbs); a person's +0x12AC faction, 0x2D4 = civilian, +0x12B0 kind, 10 and less = somebody of the story */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/pc_fpslab.h"
#include <math.h>
#include <string.h>

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];

enum { CLASS_LISTS = 0x00A94E80 + 0xA06C, CLASSES = 584, NEXT = 0x38, CLOCK = 0x00A2C500, CAMERA_AT = 0x00AA12A0, TRAFFIC_AT = 0x009A66CC, PAD_AT = 0x009A4CC0 };
enum { WALKER = 100, NPC = 9, SHOT_FIRST = 52, SHOT_LAST = 57, CAR = 68, CIVILIAN = 0x2D4 };
#define IMAGE_END 0x00BA4000u                           /* the program and its data: always there */

typedef uint32_t __attribute__((aligned(1))) fw_u32;
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const fw_u32*)(vm_base + ea)) : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static float RN(uint32_t ea) { const float f = RF(ea); return isfinite(f) ? f : 0.0f; }
static int place(uint32_t ea, float v[3])
{
    for (int k = 0; k < 3; k++) v[k] = RF(ea + 4u * (uint32_t)k);
    return fabsf(v[0]) + fabsf(v[1]) + fabsf(v[2]) < 1.0e6f;       /* (false for a NaN too) */
}
static float apart(const float a[3], const float b[3])
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
static int body_of(uint32_t o)
{
    const uint32_t b = R32(o + 0x138u);
    if (!ok(b, 8) || R32(b) != o + 0x130u) return 0;
    const uint32_t list = R32(b + 4u);
    return list >= 5u && list <= 7u ? (int)list : 0;
}

/* the nearest ones first */
typedef struct { fpl_thing t; float d; } near_t;
static int keep(near_t* l, int n, int cap, uint32_t o, int cls, const float at[3], float d)
{
    if (n == cap && d >= l[n - 1].d) return n;
    int i = n < cap ? n : n - 1;
    for (; i > 0 && l[i - 1].d > d; i--) l[i] = l[i - 1];
    l[i].t.key = o; l[i].t.cls = cls; l[i].t.body = body_of(o); l[i].d = d;
    memcpy(l[i].t.at, at, 12);
    return n < cap ? n + 1 : n;
}
static uint32_t s_moving[256];
static int s_nmoving;
static void read_traffic(void)
{
    s_nmoving = 0;
    const uint32_t T = R32(R32(TRAFFIC_AT)), list = R32(T + 0x1E0u), n = R32(T + 0x1D4u);
    if (T && list && n <= 256u) for (uint32_t k = 0; k < n; k++) { const uint32_t c = R32(list + 4u * k); if (ok(c, 0x140)) s_moving[s_nmoving++] = c; }
}
static int in_traffic(uint32_t o) { for (int i = 0; i < s_nmoving; i++) if (s_moving[i] == o) return 1; return 0; }
static int wanted(int need, int cls, uint32_t o)
{
    switch (need) {
    case FPL_NEED_CAR: return cls == CAR && !in_traffic(o);
    case FPL_NEED_PERSON: return cls == NPC && R32(o + 0x12ACu) == CIVILIAN && R32(o + 0x12B0u) > 10u && RF(o + 0x7F0u) > 0.0f;
    case WALKER: {                                      /* the same, on foot: one who sits or leans dies there and does not fall, a driver stays in the car (10 m/s) */
        const uint32_t body = R32(o + 0xF4u);
        const float vx = RF(body + 0x10u), vy = RF(body + 0x14u), v2 = vx * vx + vy * vy;
        return wanted(FPL_NEED_PERSON, cls, o) && !R32(o + 0x1Cu) && v2 > 900.0f && v2 < 250000.0f; }
    case FPL_NEED_SHOTS: return cls >= SHOT_FIRST && cls <= SHOT_LAST;
    default: {                                          /* loose things: a body of their own, and not alive, driven or thrown */
        if ((cls >= 8 && cls <= 12) || (cls >= 52 && cls <= 60) || (cls >= 67 && cls <= 69)) return 0;
        const int b = body_of(o);
        return b == 6 || b == 7; }
    }
}
static int walk(int need, int first, int last, const float from[3], float radius, near_t* l, int cap)
{
    int n = 0, seen = 0;
    for (int cls = first; cls <= last; cls++)
        for (uint32_t o = R32(CLASS_LISTS + 8u * (uint32_t)cls); ok(o, 0x140) && seen < 40000; o = R32(o + NEXT), seen++) {
            float at[3];
            if (!place(o + 0xE0u, at)) continue;
            const float d = apart(at, from);
            if (d < radius && wanted(need, cls, o)) n = keep(l, n, cap, o, cls, at, d);
        }
    return n;
}

static fpl_thing s_kept[FPL_THINGS];
static int s_n;
int fpl_world_pick(int need, const float from[3], fpl_thing* first)
{
    near_t l[FPL_THINGS];
    s_n = 0;
    read_traffic();
    if (need == FPL_NEED_CAR) {                         /* a parked car on this ground, and the loose things around it */
        near_t c[8];
        const int n = walk(need, CAR, CAR, from, 8000.0f, c, 8);
        for (int i = 0; i < n && !s_n; i++) if (fabsf(c[i].t.at[2] - from[2]) < 200.0f) s_kept[s_n++] = c[i].t;
        if (!s_n) return 0;
        const int m = walk(-1, 5, 217, s_kept[0].at, 800.0f, l, FPL_THINGS - 1);
        for (int i = 0; i < m; i++) s_kept[s_n++] = l[i].t;
    } else if (need == FPL_NEED_PERSON) {
        if (walk(WALKER, NPC, NPC, from, 6000.0f, l, 1) || walk(need, NPC, NPC, from, 6000.0f, l, 1)) s_kept[s_n++] = l[0].t;
    }
    if (s_n) *first = s_kept[0];
    return s_n;
}
int fpl_world_things(int need, const float from[3], fpl_thing out[FPL_THINGS])
{
    near_t l[FPL_THINGS];
    int n = 0;
    if (need == FPL_NEED_SHOTS) {
        n = walk(need, SHOT_FIRST, SHOT_LAST, from, 8000.0f, l, FPL_THINGS);
        for (int i = 0; i < n; i++) out[i] = l[i].t;
    } else if (need == FPL_NEED_TRAFFIC) {
        read_traffic();
        for (int i = 0; i < s_nmoving; i++) {
            float at[3];
            if (!place(s_moving[i] + 0xE0u, at)) continue;
            const float d = apart(at, from);
            if (d < 10000.0f) n = keep(l, n, FPL_THINGS, s_moving[i], CAR, at, d);
        }
        for (int i = 0; i < n; i++) out[i] = l[i].t;
    } else if (need == FPL_NEED_CAR || need == FPL_NEED_PERSON) {
        for (int i = 0; i < s_n; i++) {                 /* (one that is gone keeps its class word no longer, or its place is no place) */
            const uint32_t o = s_kept[i].key;
            float at[3];
            if (!ok(o, 0x140) || !ok(R32(o), 4) || !place(o + 0xE0u, at)) continue;
            memcpy(s_kept[i].at, at, 12);
            s_kept[i].body = body_of(o);
            out[n++] = s_kept[i];
        }
    }
    return n;
}
int fpl_world_driving(const float from[3], float yaw, float ahead, float side)
{
    const float c = cosf(yaw), s = sinf(yaw);
    int n = 0;
    read_traffic();
    for (int i = 0; i < s_nmoving; i++) {
        float at[3];
        if (!place(s_moving[i] + 0xE0u, at)) continue;
        const float x = at[0] - from[0], y = at[1] - from[1], a = x * c + y * s, b = y * c - x * s;
        n += a > -300.0f && a < ahead && fabsf(b) < side && fabsf(at[2] - from[2]) < 400.0f;
    }
    return n;
}
void fpl_world_cole(uint32_t c, uint32_t jump_skill, uint32_t gun_skill, pc_fpslab_in* in)
{
    in->cole = c;
    for (uint32_t k = 0; k < 3; k++) in->own_speed[k] = RN(c + 0x1570u + 4u * k);
    in->hp = RN(c + 0x7F0u); in->hp_max = RN(c + 0x7ECu);
    in->energy = RN(c + 0x1F68u); in->energy_max = RN(c + 0x1F70u);
    in->ground = R32(c + 0x3C0u) != 0u;
    in->jump = in->fall = in->state = -1;
    if (ok(jump_skill, 0x124) && R32(jump_skill + 0x1Cu) == c) { in->jump = (int32_t)R32(jump_skill + 0x118u); in->fall = (int32_t)R32(jump_skill + 0x120u); }
    if (ok(gun_skill, 0x728)) in->state = (int32_t)R32(gun_skill + 0x724u);
    in->dt = RN(CLOCK); in->world_ticks = R32(CLOCK + 4u); in->scale = RN(CLOCK + 0x10u); in->own_step = RN(CLOCK + 8u);
    in->slow_by = 0;
    for (uint32_t k = 1; k < 19; k++) if (RN(CLOCK + 0x34u + 4u * k) < RN(CLOCK + 0x34u + 4u * (uint32_t)in->slow_by)) in->slow_by = (int)k;
    in->fall_scale = RN(CLOCK + 0x34u + 4u * 17u);
    const uint32_t pad = R32(PAD_AT);
    in->pad = pad ? R32(pad + 0x1Cu) : 0u;
    for (uint32_t k = 0; k < 4; k++) in->stick[k] = pad ? RN(pad + (k < 2 ? 4u + 4u * k : 8u + 4u * k)) : 0.0f;
    const uint32_t cam = R32(CAMERA_AT);
    float a[3];
    if (cam && place(cam + 0x70u, a) && fabsf(a[0]) + fabsf(a[1]) + fabsf(a[2]) > 0.1f) {
        in->cam_yaw = atan2f(a[1], a[0]);
        in->cam_pitch = atan2f(-a[2], sqrtf(a[0] * a[0] + a[1] * a[1]));      /* down is positive, as the camera's own angle */
    }
}
