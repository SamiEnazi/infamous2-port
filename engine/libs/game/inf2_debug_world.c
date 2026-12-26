/* inf2_debug_world.c -- the debug tool's look at the world (pc_debug_world.h), the game's side: at the start of the scene walk
 * (0x2E7BEC, main thread, the smoothing has just placed everything) the world clock's objects are gone through once and what is
 * known about them is copied. Title knowledge for the v1.04 EBOOT.
 *
 * Only while somebody looks (g_pc_debug_world); else one test a frame. Nothing of the game is written, nothing is allocated,
 * no function of the game is called. What an address points to is looked at only when its page is the game's plain memory;
 * an object may have been freed a moment ago, then its numbers are old and every use of them is bounded.
 *
 *   object: +0x00 vtable, +0xE0 its place, +0x130 what stands for it in the physics, +0x138 its body, if the body's first word
 *           is that +0x130; the body's second word is the list it is in: 5 moved by the game, 6 asleep, 7 awake
 *   camera: [0xAA12A0] +0x70 ahead, +0x80 left, +0x90 up, +0xA0 its place, +0x2A8 / +0x2AC tangents of half the view
 *           (0x355290 copies exactly these for the drawing)
 *   class:  0x9E9CFC, a name for each class number (the clock knows an object's number) */
#include "inf2_worldclock.h"
#include "pc_blend.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/pc_debug_world.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert(WC_WHY_OUT_OF_VIEW + 1 == PCW_WHY_N && WC_WHY_EVENT == 4 && PCB_SAY_BLENDED + 1 == PCW_SAY_N && PCB_SAY_LIVE == 6, "pc_debug_things.c has the words in this order");
_Static_assert((int)WC_BY_CALL == (int)PCW_BY_CALL && (int)WC_BY_HEALTH == (int)PCW_BY_HEALTH && (int)WC_BY_NOBODY == (int)PCW_BY_NOBODY, "who promoted it");

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];

#define CAMERA_AT   0x00AA12A0u
#define CLASS_NAMES 0x009E9CFCu
enum { CLASSES = 584, KEYS = 8192 };
#define IMAGE_END 0x00BA4000u                           /* the program and its data: always there */

typedef uint32_t __attribute__((aligned(1))) dw_u32;
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const dw_u32*)(vm_base + ea)) : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static int place(uint32_t ea, float v[3])
{
    for (int k = 0; k < 3; k++) v[k] = RF(ea + 4u * (uint32_t)k);
    return fabsf(v[0]) + fabsf(v[1]) + fabsf(v[2]) < 1.0e8f;       /* (false for a NaN too) */
}

static void camera(pc_dbg_camera* c)
{
    memset(c, 0, sizeof *c);
    const uint32_t cam = R32(CAMERA_AT);
    if (!ok(cam, 0x2B0u)) return;
    float left[3];
    if (!place(cam + 0x70u, c->ahead) || !place(cam + 0x80u, left) || !place(cam + 0x90u, c->up) || !place(cam + 0xA0u, c->eye)) return;
    for (int k = 0; k < 3; k++) c->right[k] = -left[k];
    c->tan_x = RF(cam + 0x2A8u); c->tan_y = RF(cam + 0x2ACu);
    c->ok = 1;
    c->ok = pc_dbg_camera_ok(c);
}
static void name_of(int cls, char out[28])
{
    out[0] = 0;
    if (cls < 0 || cls >= CLASSES) return;
    const uint32_t s = R32(CLASS_NAMES + 4u * (uint32_t)cls);
    if (s < 0x10000u || s >= IMAGE_END - 32u) return;
    int n = 0;
    for (; n < 27; n++) {
        const uint8_t ch = vm_base[s + (uint32_t)n];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_')) break;
        out[n] = (char)ch;
    }
    out[n] = 0;
}
/* its class word, 0 when that cannot be one (freed): nothing behind it is looked at then */
static uint32_t vtable_of(uint32_t o) { const uint32_t v = R32(o); return v >= 0x00930000u && v < IMAGE_END - 0x400u && !(v & 3u) ? v : 0u; }
static int kind_of(int cls) { return cls >= 8 && cls <= 11 ? PCW_PERSON : cls == 68 || cls == 69 ? PCW_CAR : PCW_THING; }
static int body_of(uint32_t o)
{
    if (!ok(o, 0x13Cu)) return PCW_BODY_UNKNOWN;
    const uint32_t b = R32(o + 0x138u);
    if (!ok(b, 8) || R32(b) != o + 0x130u) return PCW_BODY_UNKNOWN;
    const uint32_t list = R32(b + 4u);
    return list == 5u ? PCW_BODY_GAME : list == 6u ? PCW_BODY_ASLEEP : list == 7u ? PCW_BODY_AWAKE : PCW_BODY_UNKNOWN;
}

static uint32_t s_key[KEYS];
static struct { float at[3]; int16_t cls; uint8_t kind; } s_of[KEYS];
void inf2_debug_world_take(void);
void inf2_debug_world_take(void)
{
    struct timespec t0, t1;
    timespec_get(&t0, TIME_UTC);
    pc_dbg_world* w = pc_dbg_world_next();
    memset(w->tiers, 0, sizeof w->tiers); memset(w->whys, 0, sizeof w->whys); memset(w->by, 0, sizeof w->by);
    w->clock = wc_on(); w->n = 0;
    camera(&w->cam);
    const uint32_t n = wc_objects(s_key, KEYS, 0);
    w->total = (int)n;
    static pc_dbg_pick pick[PC_DBG_THINGS];
    int np = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t o = s_key[i];
        wc_why_t y;
        const int known = wc_explain(o, &y);
        const uint32_t vt = vtable_of(o);
        const int cls = vt ? wc_class(vt) : -1, kind = kind_of(cls);
        s_of[i].cls = (int16_t)cls; s_of[i].kind = (uint8_t)kind;
        if (known && y.tier >= 0 && y.tier < 4) {
            w->tiers[kind][y.tier]++;
            if (!y.tier && y.why >= 0 && y.why < PCW_WHY_N) {
                w->whys[kind][y.why]++;
                if (y.why == WC_WHY_EVENT) { const int b = y.by == WC_BY_CALL ? 0 : y.by == WC_BY_HEALTH ? 1 : y.by >= 0 && y.by + 2 < PCW_BYS ? y.by + 2 : -1; if (b >= 0) w->by[b]++; }
            }
        }
        float m[4][4];
        if (pcb_drawn_matrix(o, -1, m)) memcpy(s_of[i].at, m[3], 12);      /* where the picture has it */
        else if (!place(o + 0xE0u, s_of[i].at)) continue;
        if (w->cam.ok) np = pc_dbg_keep(pick, np, PC_DBG_THINGS, pc_dbg_score(&w->cam, s_of[i].at, 100.0f), (int)i);
    }
    pc_dbg_keep_sort(pick, np);
    for (int k = 0; k < np; k++) {
        const int i = pick[k].index;
        const uint32_t o = s_key[i];
        pc_dbg_thing* t = &w->t[k];
        wc_why_t y;
        t->known = (uint8_t)wc_explain(o, &y);
        t->key = o; t->lead = y.lead; t->vtable = vtable_of(o); t->cls = s_of[i].cls; t->kind = s_of[i].kind;
        t->tier = (uint8_t)y.tier; t->why = (uint8_t)y.why; t->by = (int16_t)y.by; t->caller = y.caller;
        t->left = y.left; t->since = y.since; t->every = y.every;
        t->speed = y.speed > 0.0f && y.speed < 1.0e6f ? y.speed : 0.0f;
        memcpy(t->at, s_of[i].at, sizeof t->at);
        float d = 0.0f;
        for (int a = 0; a < 3; a++) d += (t->at[a] - w->cam.eye[a]) * (t->at[a] - w->cam.eye[a]);
        t->dist = sqrtf(d);
        t->half = t->kind == PCW_PERSON ? 45.0f : t->kind == PCW_CAR ? 230.0f : 60.0f;
        t->below = t->above = t->kind == PCW_PERSON ? 100.0f : t->kind == PCW_CAR ? 100.0f : 60.0f;
        t->drawn = PCB_SAY_NO_PLACE; t->share = 1.0f; t->live = 0;
        if (t->vtable && ok(o, 0x140u)) t->drawn = (uint8_t)pcb_explain(o, &t->share, &t->live);
        if (!(t->share >= 0.0f && t->share <= 1.0f)) t->share = 1.0f;
        t->body = (uint8_t)body_of(o);
        name_of(t->cls, t->name);
    }
    w->n = np;
    timespec_get(&t1, TIME_UTC);
    w->cost_us = (float)((double)(t1.tv_sec - t0.tv_sec) * 1e6 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e3);
    pc_dbg_world_done();
}

/* PS3_CAM_TRACE=<file> (tests): one row of numbers a drawn picture for a minute, the file is written every 600 rows:
 *   seconds, the clock's ticks and its three lengths, the camera's place / ahead / left / up / tangents, Cole's place as the game has it and
 *   as the picture has it, the fov, and what the picture is taken with: the eye and the way ahead with the game's shake and sway in them.
 *   tools/cam_trace.py looks for jitter in them (issue 218). */
enum { ROW = 34, ROWS = 12000 };
static float (*s_row)[ROW]; static const char* s_trace;
static void cam_trace(void)
{
    static int n; static double t0;
    const uint32_t cam = R32(CAMERA_AT), cole = R32(0x00A6E9E4u);
    if (n >= ROWS || !ok(cam, 0x340u) || !ok(cole, 0x200u)) return;
    struct timespec t; timespec_get(&t, TIME_UTC);
    const double now = (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
    if (!n) t0 = now;
    float* r = s_row[n++];
    *r++ = (float)(now - t0); *r++ = (float)(R32(0x00A2C504u) % 10000000u); *r++ = RF(0x00A2C500u); *r++ = RF(0x00A2C508u); *r++ = RF(0x00A2C518u);
    for (uint32_t v = 0; v < 4u; v++) for (uint32_t k = 0; k < 3u; k++) *r++ = RF(cam + 0x70u + 16u * ((v + 3u) % 4u) + 4u * k);     /* place, ahead, left, up */
    *r++ = RF(cam + 0x2A8u); *r++ = RF(cam + 0x2ACu);
    for (uint32_t k = 0; k < 3u; k++) *r++ = RF(cole + 0xE0u + 4u * k);
    float m[4][4] = { { 0 } };
    const int drawn = pcb_drawn_matrix(cole, -1, m);
    for (int k = 0; k < 3; k++) *r++ = drawn ? m[3][k] : 0.0f;
    *r++ = (float)drawn; *r++ = RF(cam + 0x29Cu);
    for (uint32_t k = 0; k < 3u; k++) *r++ = RF(cam + 0x170u + 4u * k);
    *r++ = RF(cam + 0x180u + 12u); *r++ = RF(cam + 0x190u + 12u); *r++ = RF(cam + 0x1A0u + 12u);
    if (n % 600 == 0 || n == ROWS) { FILE* f = fopen(s_trace, "wb"); if (f) { fwrite(s_row, sizeof *s_row, (size_t)n, f); fclose(f); } }
}

static ppu_hook_fn s_was_walk;
static void hook_walk(ppu_context* c, ppu_hook_body body)
{
    if (__builtin_expect(g_pc_debug_world & 3, 0) && c->thread_id == 1) {
        inf2_debug_world_take();
        __atomic_and_fetch(&g_pc_debug_world, ~2, __ATOMIC_ACQ_REL);       /* the report has its copy */
    }
    if (__builtin_expect(s_row != NULL, 0) && c->thread_id == 1) cam_trace();
    if (s_was_walk) s_was_walk(c, body); else ppu_hook_call(c, body);
}
void inf2_debug_world_install(void);
void inf2_debug_world_install(void)
{
    static int done;
    if (done++) return;
    if (!ppu_hook_exists(0x002E7BECu)) { fprintf(stderr, "[debug] no hook slot 0x002E7BEC in this lift: the debug tool cannot look at the world\n"); return; }
    s_trace = getenv("PS3_CAM_TRACE");
    if (s_trace && *s_trace) s_row = calloc(ROWS, sizeof *s_row);
    s_was_walk = ppu_hook_get(0x002E7BECu);
    ppu_hook_set(0x002E7BECu, hook_walk);
}
