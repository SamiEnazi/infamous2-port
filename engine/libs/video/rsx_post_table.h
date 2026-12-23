/*
 * rsx_post_table -- transparent effects and post processing: every knob in one
 * table, and the rules the knobs steer, as plain functions with no GPU, no
 * guest memory and no engine state in them (tests/test_rsx_post.c runs them).
 *
 *   rsx_post.inc            the draw engine's side (which draw is what)
 *   vk_post.inc             the backend's side (the passes themselves)
 *   vulkan/rsx_vk_post_glsl.h  their shaders
 *
 * TWO SETTINGS drive the table, each a level or a list:
 *
 *   PS3_PC_FX = low | medium | high | ultra | auto     the effects knobs
 *   PS3_PC_AO = low | medium | high | ultra | auto     the occlusion knob
 *   either one also takes "KNOB=VALUE" pairs, comma separated, on top of the
 *   level: PS3_PC_FX=medium,PS3_FX_LAYER_RES=40
 *
 * They are registered with ps3_settings.h, so a preset (or the menu) sets them
 * live with ps3_setting_apply(). A knob's own environment variable, when set,
 * wins over both. "auto" is the level the machine's video memory gives
 * (rsx_post_level_auto): no start-up benchmark.
 *
 * Every feature has its own switch and 0 is the game's own passes, whole. PS3_PC_POST=0 (read once) switches all
 * of them off.
 */
#ifndef PS3RECOMP_RSX_POST_TABLE_H
#define PS3RECOMP_RSX_POST_TABLE_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/ps3emu/ps3_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the knobs ------------------------------------------------------------
 * X(id, name, group, low, medium, high, ultra, min, max, what it does)
 * group 0 = PS3_PC_FX, 1 = PS3_PC_AO */
#define RSX_POST_KNOBS(X)                                                                                              \
    X(DEAD,      "PS3_POST_DEAD",         0,   1,   1,   1,   1, 0,   1,                                               \
      "skip draws that write no colour, depth or stencil (the coronas' visibility tests: always answered 'visible')")  \
    X(BLOOM,     "PS3_POST_BLOOM",        0,   1,   1,   1,   1, 0,   1,                                               \
      "the glow's source in one quarter-size pass instead of a full-size copy, a downsample and a bright pass")       \
    X(DOFDOWN,   "PS3_POST_DOFDOWN",      0,   1,   1,   1,   1, 0,   1,                                               \
      "the depth of field's quarter picture in one pass instead of a full-size mask and three steps")                 \
    X(BLUR,      "PS3_POST_BLUR",         0,   1,   1,   1,   1, 0,   1,                                               \
      "a glow level's two blur passes as one (the same 5 x 5 taps)")                                                  \
    X(SSAO_HALF, "PS3_POST_SSAO_HALF",    1,   1,   1,   0,   0, 0,   1,                                               \
      "ambient occlusion computed at half size with one depth-aware upscale")                                         \
    X(LAYER,     "PS3_FX_LAYER",          0,   1,   1,   1,   0, 0,   2,                                               \
      "soft effects into a smaller buffer: 0 never, 1 when they cover enough of the screen, 2 always")                \
    X(LAYER_RES, "PS3_FX_LAYER_RES",      0,  50,  50,  50,  50, 25, 100,                                              \
      "that buffer's size, percent of the effects buffer (never below the guest's own 512x288)")                      \
    X(LAYER_ON,  "PS3_FX_LAYER_ON",       0, 100, 150, 150, 300, 0, 10000,                                             \
      "soft layers per pixel, in percent, from which the smaller buffer is used")                                     \
    X(LAYER_OFF, "PS3_FX_LAYER_OFF",      0,  50,  75,  75, 150, 0, 10000,                                             \
      "... and below which it is left again")                                                                         \
    X(FLUSHES,   "PS3_FX_LAYER_FLUSHES",  0,   4,   4,   6,   8, 1,  64,                                               \
      "upscales a frame at most; past it the rest of the frame's effects draw at full size")                          \
    X(SWITCHES,  "PS3_FX_LAYER_SWITCHES", 0,  16,  24,  32,  48, 2, 256,                                               \
      "target changes a frame small sprites may cost; past it they stay with the soft ones")                          \
    X(THIN,      "PS3_FX_LAYER_THIN",     0,   6,   8,   8,  12, 0,  64,                                               \
      "a draw whose sprites are all thinner than this many pixels prefers full size (sparks)")                        \
    X(DETAIL,    "PS3_FX_LAYER_DETAIL",   0,  80,  64,  64,  48, 0, 255,                                               \
      "texture contrast (0..255 inside a 4x4 block, at the size it is seen) above which a sprite prefers full size")  \
    X(ZMIX,      "PS3_FX_LAYER_ZMIX",     0,   0,   0,   0,   0, 0,   1,                                               \
      "the smaller depth: 0 the farthest of the pixels under it, 1 farthest and nearest in a checkerboard")           \
    X(SKIP,      "PS3_FX_SKIP",           0,   1,   1,   1,   1, 0,   1,                                               \
      "skip sprites that touch no pixel centre, or lie wholly off the screen or behind the camera")                   \
    X(STACK,     "PS3_FX_STACK",          0,  40,  60,   0,   0, 0, 200,                                               \
      "skip a layer once nearer ones hide it: their optical depth x 10 (40 = 2% shows through, 60 = 0.25%); 0 off")

enum {
#define RSX_POST_X(id, name, grp, a, b, c, d, lo, hi, what) RSX_PK_##id,
    RSX_POST_KNOBS(RSX_POST_X)
#undef RSX_POST_X
    RSX_PK_COUNT
};
typedef struct { const char* name; int group; int lv[4]; int lo, hi; const char* what; } rsx_post_knob_def;
static const rsx_post_knob_def k_rsx_post_knobs[RSX_PK_COUNT] = {
#define RSX_POST_X(id, name, grp, a, b, c, d, lo, hi, what) { name, grp, { a, b, c, d }, lo, hi, what },
    RSX_POST_KNOBS(RSX_POST_X)
#undef RSX_POST_X
};

enum { RSX_POST_LOW, RSX_POST_MEDIUM, RSX_POST_HIGH, RSX_POST_ULTRA };
typedef struct {
    int ready;
    int v[RSX_PK_COUNT];          /* what the code reads */
    int env[RSX_PK_COUNT];        /* the knob's own variable; RSX_POST_NONE = not set */
    int set[RSX_PK_COUNT];        /* from a "KNOB=VALUE" list */
    int level[2];                 /* per group; -1 = auto */
    int autolv;                   /* the level "auto" means on this machine */
    int off;                      /* PS3_PC_POST=0: every knob is 0 */
} rsx_post_state;
#define RSX_POST_NONE (-0x7FFFFFFF)
PS3_SETTINGS_SHARED rsx_post_state g_rsx_post = { 0 };

/* The level the machine gets by itself: its own video memory (integrated GPUs share the system's and count as low).
 * The same steps as the resolution presets' (pc/res). */
static inline int rsx_post_level_auto(unsigned vram_mb, int integrated)
{
    if (integrated || !vram_mb || vram_mb <= 4608u) return RSX_POST_LOW;
    if (vram_mb <= 6656u) return RSX_POST_MEDIUM;
    return vram_mb >= 9500u ? RSX_POST_ULTRA : RSX_POST_HIGH;
}
static inline void rsx_post_refresh(void)
{
    for (int i = 0; i < RSX_PK_COUNT; i++) {
        const rsx_post_knob_def* d = &k_rsx_post_knobs[i];
        int lv = g_rsx_post.level[d->group];
        if (lv < 0 || lv > 3) lv = g_rsx_post.autolv;
        int v = g_rsx_post.env[i] != RSX_POST_NONE ? g_rsx_post.env[i]
              : g_rsx_post.set[i] != RSX_POST_NONE ? g_rsx_post.set[i] : d->lv[lv & 3];
        if (v < d->lo) v = d->lo;
        if (v > d->hi) v = d->hi;
        if (g_rsx_post.off) v = 0;
        __atomic_store_n(&g_rsx_post.v[i], v, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_rsx_post.ready, 1, __ATOMIC_RELEASE);
}
/* A setting's value for one group. 1 = every part of it was understood. */
static inline int rsx_post_parse(int group, const char* v)
{
    static const char* const names[5] = { "low", "medium", "high", "ultra", "auto" };
    int ok = 1, level = -1;
    for (int i = 0; i < RSX_PK_COUNT; i++) if (k_rsx_post_knobs[i].group == group) g_rsx_post.set[i] = RSX_POST_NONE;
    while (v && *v) {
        while (*v == ',' || *v == ' ' || *v == ';') v++;
        if (!*v) break;
        char t[64];
        size_t n = strcspn(v, ",; ");
        const size_t whole = n;
        if (n >= sizeof t) n = sizeof t - 1u;
        memcpy(t, v, n); t[n] = 0;
        v += whole;
        char* eq = strchr(t, '=');
        int hit = 0;
        if (eq) {
            *eq = 0;
            char* e = NULL;
            const long x = strtol(eq + 1, &e, 10);
            if (e != eq + 1 && !*e)
                for (int i = 0; i < RSX_PK_COUNT; i++)
                    if (k_rsx_post_knobs[i].group == group && !strcmp(k_rsx_post_knobs[i].name, t)) {
                        g_rsx_post.set[i] = x < -1000000 ? -1000000 : x > 1000000 ? 1000000 : (int)x; hit = 1;
                    }
        } else {
            for (int k = 0; k < 5; k++) if (!strcmp(t, names[k])) { level = k < 4 ? k : -1; hit = 1; }
            if (!hit && t[0] >= '0' && t[0] <= '3' && !t[1]) { level = t[0] - '0'; hit = 1; }
        }
        if (!hit) ok = 0;
    }
    g_rsx_post.level[group] = level;
    return ok;
}
static inline int rsx_post_apply_fx(const char* v) { const int ok = rsx_post_parse(0, v); rsx_post_refresh(); return ok; }
static inline int rsx_post_apply_ao(const char* v) { const int ok = rsx_post_parse(1, v); rsx_post_refresh(); return ok; }
/* once, from the engine's init (vram_mb 0 = the backend does not say: high) */
static inline void rsx_post_init(unsigned vram_mb, int integrated)
{
    for (int i = 0; i < RSX_PK_COUNT; i++) {
        const char* e = getenv(k_rsx_post_knobs[i].name);
        char* end = NULL;
        const long x = e && *e ? strtol(e, &end, 10) : 0;
        g_rsx_post.env[i] = e && *e && end != e ? (int)(x < -1000000 ? -1000000 : x > 1000000 ? 1000000 : x) : RSX_POST_NONE;
        g_rsx_post.set[i] = RSX_POST_NONE;
    }
    { const char* e = getenv("PS3_PC_POST"); g_rsx_post.off = e && e[0] == '0'; }
    g_rsx_post.autolv = vram_mb || integrated ? rsx_post_level_auto(vram_mb, integrated) : RSX_POST_HIGH;
    rsx_post_parse(0, getenv("PS3_PC_FX"));
    rsx_post_parse(1, getenv("PS3_PC_AO"));
    rsx_post_refresh();
}
static inline int rsx_post_knob(int id)
{
    return __atomic_load_n(&g_rsx_post.ready, __ATOMIC_ACQUIRE) ? __atomic_load_n(&g_rsx_post.v[id], __ATOMIC_RELAXED)
                                                                : k_rsx_post_knobs[id].lv[RSX_POST_HIGH];
}

/* ---- the soft layer's rule ------------------------------------------------
 * The one place that says how a transparent draw is drawn.
 *
 *   SKIP    nothing of it can reach the screen
 *   SOFT    into the smaller buffer
 *   WEAK    could go there, but looks better at full size (thin, or a detailed texture near its own size)
 *   SHARP   full size, always: its state does not compose, or its extent is not known (lightning, ribbons)
 *
 * A layer buffer L starts at (0,0,0,0) and takes the draws' own blending; put over the effects buffer F with
 * ONE, ONE_MINUS_SRC_ALPHA on all four channels it gives what drawing them into F would have:
 *   over      rgb = As Cs + (1-As) Cd      a = 1 - (1-As)(1-Ad)
 *   premult   rgb =    Cs + (1-As) Cd      a = 1 - (1-As)(1-Ad)
 *   additive  rgb = (As|1) Cs + Cd         a = Ad
 * (both are (rgb, 1-a) -> (rgb', k (1-a)) maps, which compose; only the clamp at 1.0 may land elsewhere). */
enum { RSX_FX_SHARP, RSX_FX_WEAK, RSX_FX_SOFT, RSX_FX_SKIP };
enum { RSX_FXB_NONE, RSX_FXB_COVER, RSX_FXB_ADD };
typedef struct {
    uint32_t blend, sfactor, dfactor, equation;   /* the registers: alpha in the high half */
    uint32_t cmask, targets, logicop;
    uint32_t stencil, ztest, zfunc, zwrite;
} rsx_fx_state;
static inline int rsx_fx_blend_kind(const rsx_fx_state* s)
{
    if (!s->blend || s->logicop || s->targets != 1u || s->equation != 0x80068006u) return RSX_FXB_NONE;
    const uint32_t src = s->sfactor & 0xFFFFu, srca = s->sfactor >> 16, dst = s->dfactor & 0xFFFFu, dsta = s->dfactor >> 16;
    if ((s->cmask & 0x00010101u) != 0x00010101u) return RSX_FXB_NONE;
    const int alpha_kept = !(s->cmask & 0x01000000u);
    if ((src == 0x0302u || src == 1u) && dst == 0x0303u && !alpha_kept &&
        ((srca == 0x0305u && dsta == 1u) || (srca == 1u && dsta == 0x0303u))) return RSX_FXB_COVER;
    if ((src == 0x0302u || src == 1u) && dst == 1u && (alpha_kept || (srca == 0u && dsta == 1u))) return RSX_FXB_ADD;
    return RSX_FXB_NONE;
}
static inline int rsx_fx_state_ok(const rsx_fx_state* s)
{
    if (s->stencil) return 0;
    if (s->ztest && s->zwrite) return 0;
    if (s->ztest && s->zfunc != 0x0201u && s->zfunc != 0x0203u && s->zfunc != 0x0207u) return 0;   /* LESS, LEQUAL, ALWAYS */
    return rsx_fx_blend_kind(s) != RSX_FXB_NONE;
}

/* A sprite record of the particle job (36 bytes, big-endian): position f32 x3, frame, the card's long axis as three
 * halves, its width as a half, the colour (24..27, alpha last), four halves. The vertex program puts the card's
 * corners at +-0.5 of both axes (the job's own culling: half a diagonal of a square of its longer side). */
typedef struct {
    float m[4][4];                /* c[256..259]: clip = x m[0] + y m[1] + z m[2] + m[3] */
    float vs[2], vt[2];           /* the viewport, guest pixels */
    float w, h;                   /* the target, guest pixels */
    float sx0, sy0, sx1, sy1;     /* the scissor, guest pixels */
    float k;                      /* image pixels per guest pixel */
    float grid;                   /* how far a pixel centre may move (a jittered picture): image pixels */
    /* made once by rsx_fx_view_make */
    float nx, ny, nw;
} rsx_fx_view;
typedef struct {
    uint32_t n, shown;
    int      wild;                /* a card at the camera, or a number that is none: may cover anything */
    float    x0, y0, x1, y1;      /* what the shown cards cover, guest pixels, inside the scissor */
    float    big, thin;           /* the largest on-screen side of any shown card, the largest of their thinner sides (image pixels) */
    float    area;                /* summed on-screen area, in screens */
    float    w0, w1;              /* the nearest and farthest any shown card reaches */
} rsx_fx_bounds;
static inline uint32_t rsx_fx_be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline float rsx_fx_bef(const uint8_t* p) { const uint32_t u = rsx_fx_be32(p); float f; memcpy(&f, &u, 4); return f; }
static inline float rsx_fx_beh(const uint8_t* p)
{
    const uint32_t h = (uint32_t)p[0] << 8 | p[1], e = (h >> 10) & 31u;
    if (!e) return 0.0f;                                              /* the job writes no denormals */
    const uint32_t u = (h & 0x8000u) << 16 | (e + 112u) << 23 | (h & 1023u) << 13;
    float f; memcpy(&f, &u, 4); return f;
}
static inline void rsx_fx_view_make(rsx_fx_view* v)
{
    v->nx = sqrtf(v->m[0][0] * v->m[0][0] + v->m[1][0] * v->m[1][0] + v->m[2][0] * v->m[2][0]) * fabsf(v->vs[0]);
    v->ny = sqrtf(v->m[0][1] * v->m[0][1] + v->m[1][1] * v->m[1][1] + v->m[2][1] * v->m[2][1]) * fabsf(v->vs[1]);
    v->nw = sqrtf(v->m[0][3] * v->m[0][3] + v->m[1][3] * v->m[1][3] + v->m[2][3] * v->m[2][3]);
}
static inline void rsx_fx_bounds_init(rsx_fx_bounds* b)
{
    memset(b, 0, sizeof *b);
    b->x0 = b->y0 = b->w0 = 1e30f; b->x1 = b->y1 = -1e30f;
}
/* One card. box (optional, 6 floats): its on-screen box, the nearest and the farthest it reaches; core (optional): the
 * box its middle half surely fills.
 * 0 = it shows nothing, 1 = shown, 2 = wild. */
static inline int rsx_fx_card(const rsx_fx_view* v, const uint8_t* r, rsx_fx_bounds* b, float* box, float* core)
{
    b->n++;
    const float x = rsx_fx_bef(r), y = rsx_fx_bef(r + 4), z = rsx_fx_bef(r + 8);
    const float ax = rsx_fx_beh(r + 16), ay = rsx_fx_beh(r + 18), az = rsx_fx_beh(r + 20);
    const float wid = fabsf(rsx_fx_beh(r + 22)), len = sqrtf(ax * ax + ay * ay + az * az);
    const float cw = x * v->m[0][3] + y * v->m[1][3] + z * v->m[2][3] + v->m[3][3];
    const float cx = (x * v->m[0][0] + y * v->m[1][0] + z * v->m[2][0] + v->m[3][0]) * v->vs[0];
    const float cy = (x * v->m[0][1] + y * v->m[1][1] + z * v->m[2][1] + v->m[3][1]) * v->vs[1];
    const float rad = 0.5f * sqrtf(len * len + wid * wid) * 1.001f;
    const float rw = rad * v->nw;
    if (!(fabsf(cw) < 1e30f) || !(fabsf(cx) < 1e30f) || !(fabsf(cy) < 1e30f) || !(rad < 1e15f)) { b->wild = 1; return 2; }
    if (cw + rw <= 0.0f) return 0;                                    /* wholly behind the camera */
    const float wn = cw - rw;
    if (!(wn > 1.0f)) { b->wild = 1; return 2; }                      /* it reaches the camera's plane (near is at 10) */
    const float wf = cw + rw, iw = 1.0f / cw, in = 1.0f / wn, ic = 1.0f / wf;
    const float rx = rad * v->nx, ry = rad * v->ny;
    const float l = cx - rx, t = cy - ry, q = cx + rx, u = cy + ry;
    float bx0 = v->vt[0] + l * (l < 0.0f ? in : ic), bx1 = v->vt[0] + q * (q > 0.0f ? in : ic);
    float by0 = v->vt[1] + t * (t < 0.0f ? in : ic), by1 = v->vt[1] + u * (u > 0.0f ? in : ic);
    const float full = (bx1 - bx0) * (by1 - by0);
    if (bx0 < v->sx0) bx0 = v->sx0;
    if (by0 < v->sy0) by0 = v->sy0;
    if (bx1 > v->sx1) bx1 = v->sx1;
    if (by1 > v->sy1) by1 = v->sy1;
    if (!(bx1 > bx0) || !(by1 > by0)) return 0;                       /* off the screen */
    /* no pixel centre inside (a centre may have moved by `grid`; 1/64 for the rasterizer's own snapping) */
    const float g = v->grid + 0.016f;
    if (floorf(bx1 * v->k - 0.5f + g) < ceilf(bx0 * v->k - 0.5f - g) ||
        floorf(by1 * v->k - 0.5f + g) < ceilf(by0 * v->k - 0.5f - g)) return 0;
    b->shown++;
    if (wn < b->w0) b->w0 = wn;
    if (wf > b->w1) b->w1 = wf;
    if (bx0 < b->x0) b->x0 = bx0;
    if (by0 < b->y0) b->y0 = by0;
    if (bx1 > b->x1) b->x1 = bx1;
    if (by1 > b->y1) b->y1 = by1;
    const float s = 0.5f * (v->nx + v->ny) * iw;                      /* guest pixels per unit at the card */
    const float a = len * s, c = wid * s, lo = a < c ? a : c, hi = a < c ? c : a;
    if (hi * v->k > b->big) b->big = hi * v->k;
    if (lo * v->k > b->thin) b->thin = lo * v->k;
    if (full > 0.0f) b->area += a * c * ((bx1 - bx0) * (by1 - by0) / full) / (v->w * v->h);
    if (box) { box[0] = bx0; box[1] = by0; box[2] = bx1; box[3] = by1; box[4] = wn; box[5] = wf; }
    if (core) {   /* the square of side lo/2 around the centre, turned by any angle: +- lo * 0.25 / sqrt(2) */
        const float hx = lo * 0.176f, mx = v->vt[0] + cx * iw, my = v->vt[1] + cy * iw;
        core[0] = mx - hx; core[1] = my - hx; core[2] = mx + hx; core[3] = my + hx;
    }
    return 1;
}

/* The rule. detail: the texture's contrast at the size it is seen (rsx_fx_detail_at), < 0 not known. */
static inline int rsx_fx_class(const rsx_fx_state* s, int known, const rsx_fx_bounds* b, float detail,
                               int k_skip, int k_thin, int k_detail)
{
    if (known && !b->wild && !b->shown && k_skip) return RSX_FX_SKIP;
    if (!rsx_fx_state_ok(s) || !known) return RSX_FX_SHARP;
    if (b->wild) return RSX_FX_SOFT;                  /* a sprite at the camera: as large and as blurry as they come */
    if (b->thin < (float)k_thin) return RSX_FX_WEAK;
    if (detail > (float)k_detail) return RSX_FX_WEAK;
    return RSX_FX_SOFT;
}
/* Which mip a sprite of `px` image pixels shows of a texture whose picture is `texels` wide, -1 = it is magnified at
 * least twice (each texel covers two pixels or more: half the pixels lose nothing). */
static inline int rsx_fx_mip(float texels, float px)
{
    if (!(px > 0.0f) || px >= 2.0f * texels) return -1;
    int m = 0;
    while (m < 12 && texels > 1.5f * px) { texels *= 0.5f; m++; }
    return m;
}

/* ---- the layer's order ----------------------------------------------------
 * What the buffer holds is behind everything drawn after it, so a draw that goes to full size needs the buffer
 * put down first where the two overlap (unless both only add light). Overlap is kept in 16 x 9 tiles. */
#define RSX_FXT_W 16
#define RSX_FXT_H 9
#define RSX_FXT_N (RSX_FXT_W * RSX_FXT_H)
typedef struct { uint64_t t[3]; } rsx_fx_tiles;
static inline int rsx_fx_tiles_make(rsx_fx_tiles* m, float x0, float y0, float x1, float y1, float w, float h)
{
    int n = 0;
    memset(m, 0, sizeof *m);
    if (!(x1 > x0) || !(y1 > y0) || !(w > 0.0f) || !(h > 0.0f)) return 0;
    const float kx = (float)RSX_FXT_W / w, ky = (float)RSX_FXT_H / h;
    const float fx0 = x0 * kx - 0.01f, fy0 = y0 * ky - 0.01f, fx1 = x1 * kx + 0.01f, fy1 = y1 * ky + 0.01f;
    const int a = fx0 > 0.0f ? (int)(fx0 < RSX_FXT_W ? fx0 : RSX_FXT_W) : 0, b = fy0 > 0.0f ? (int)(fy0 < RSX_FXT_H ? fy0 : RSX_FXT_H) : 0;
    const int c = fx1 < RSX_FXT_W ? (int)(fx1 < 0.0f ? -1.0f : fx1) : RSX_FXT_W - 1, d = fy1 < RSX_FXT_H ? (int)(fy1 < 0.0f ? -1.0f : fy1) : RSX_FXT_H - 1;
    for (int y = b; y <= d; y++) for (int x = a; x <= c; x++) { const int i = y * RSX_FXT_W + x; m->t[i >> 6] |= 1ull << (i & 63); n++; }
    return n;
}
static inline void rsx_fx_tiles_all(rsx_fx_tiles* m) { m->t[0] = m->t[1] = ~0ull; m->t[2] = (1ull << (RSX_FXT_N - 128)) - 1u; }
static inline int rsx_fx_tiles_meet(const rsx_fx_tiles* a, const rsx_fx_tiles* b)
{
    return ((a->t[0] & b->t[0]) | (a->t[1] & b->t[1]) | (a->t[2] & b->t[2])) != 0;
}
static inline void rsx_fx_tiles_or(rsx_fx_tiles* a, const rsx_fx_tiles* b) { for (int i = 0; i < 3; i++) a->t[i] |= b->t[i]; }

typedef struct {
    int cls, kind;                /* RSX_FX_*, RSX_FXB_* */
    int zwrite;
    rsx_fx_tiles tiles;
    float x0, y0, x1, y1;         /* guest pixels */
    float area;                   /* screens */
} rsx_fx_draw;
typedef struct {
    int mode, on_pct, off_pct, flushes, switches;   /* the knobs */
    int active, closed, weak_in;  /* the layer is used this frame; ran out this frame; weak draws stay with the soft */
    int route, pending;           /* the last draw's buffer (1 = the layer); it holds something */
    int n_flush, n_switch, want, want_route;
    float soft;                   /* this frame's soft and weak area, screens */
    rsx_fx_tiles any, cover;
    float x0, y0, x1, y1;
    float f[4];                   /* what the last buffer put down covered (rsx_fx_layer_take) */
    uint32_t c[8];                /* drawn: skip, soft, weak in the layer, weak full, sharp, sharp over nothing, flushes, frames closed */
} rsx_fx_layer;
enum { RSX_LA_SKIP = 1, RSX_LA_FLUSH = 2, RSX_LA_LAYER = 4 };
static inline void rsx_fx_layer_empty(rsx_fx_layer* l)
{
    l->pending = 0;
    memset(&l->any, 0, sizeof l->any); memset(&l->cover, 0, sizeof l->cover);
    l->x0 = l->y0 = 1e30f; l->x1 = l->y1 = -1e30f;
}
/* The buffer is put down now (its box in f[]). 0 = it holds nothing. Past the frame's limit it is closed. */
static inline int rsx_fx_layer_take(rsx_fx_layer* l)
{
    if (!l->pending) return 0;
    l->f[0] = l->x0; l->f[1] = l->y0; l->f[2] = l->x1; l->f[3] = l->y1;
    l->c[6]++;
    rsx_fx_layer_empty(l);
    if (++l->n_flush >= l->flushes) { l->closed = 1; l->c[7]++; }
    return 1;
}
/* Before a frame's first effects draw: what the last such frame showed decides this one, with a margin, so the
 * switch never flickers. */
static inline void rsx_fx_layer_frame(rsx_fx_layer* l, int can)
{
    const float on = (float)l->on_pct * 0.01f, off = (float)(l->off_pct < l->on_pct ? l->off_pct : l->on_pct) * 0.01f;
    if (!can || l->mode <= 0) l->active = 0;
    else if (l->mode >= 2) l->active = 1;
    else if (l->active ? l->soft < off : l->soft >= on) l->active = !l->active;
    if (l->want > l->switches) l->weak_in = 1;
    else if (l->want * 2 < l->switches) l->weak_in = 0;
    l->soft = 0.0f; l->want = 0; l->want_route = 0;
    l->closed = 0; l->route = 0; l->n_flush = l->n_switch = 0;
    rsx_fx_layer_empty(l);
}
static inline uint32_t rsx_fx_layer_draw(rsx_fx_layer* l, const rsx_fx_draw* d)
{
    if (d->cls == RSX_FX_SKIP) { l->c[0]++; return RSX_LA_SKIP; }
    if (d->cls != RSX_FX_SHARP) l->soft += d->area;
    if (!l->active) return 0;
    /* what keeping every weak draw at full size would cost (it decides the next frame's weak_in) */
    { const int wr = d->cls == RSX_FX_SOFT; if (wr != l->want_route) { l->want++; l->want_route = wr; } }
    const int meets = l->pending && (d->zwrite || rsx_fx_tiles_meet(&d->tiles, d->kind == RSX_FXB_ADD ? &l->cover : &l->any));
    int in = d->cls == RSX_FX_SOFT || (d->cls == RSX_FX_WEAK && (l->weak_in || meets));
    if (l->closed) in = 0;
    if (in) {
        if (!l->route) { l->route = 1; l->n_switch++; }
        l->pending = 1;
        rsx_fx_tiles_or(&l->any, &d->tiles);
        if (d->kind != RSX_FXB_ADD) rsx_fx_tiles_or(&l->cover, &d->tiles);
        if (d->x0 < l->x0) l->x0 = d->x0;
        if (d->y0 < l->y0) l->y0 = d->y0;
        if (d->x1 > l->x1) l->x1 = d->x1;
        if (d->y1 > l->y1) l->y1 = d->y1;
        l->c[d->cls == RSX_FX_SOFT ? 1 : 2]++;
        return RSX_LA_LAYER;
    }
    if (l->route) { l->route = 0; l->n_switch++; }
    l->c[d->cls == RSX_FX_SHARP ? 4 : 3]++;
    if (!meets) { if (l->pending) l->c[5]++; return 0; }
    rsx_fx_layer_take(l);
    return RSX_LA_FLUSH;
}

/* ---- layers nobody sees ---------------------------------------------------
 * Sprites are drawn farthest first, so a layer is hidden by the covering ones that come after it. How much will come
 * is taken from the frame before: per tile and per distance step (half an octave), the optical depth of the covering
 * sprites whose middle fills the whole tile. A sprite is skipped when, in every tile it touches, at least `cap` of
 * that is still to come at its own distance or nearer (a nearer sprite that a wall hides has the farther one hidden
 * by the same wall, so the depth test cannot uncover it). A skipped sprite counts as drawn: the answer is steady. */
#define RSX_FXS_BINS 12
typedef struct { float last[RSX_FXT_N][RSX_FXS_BINS], cur[RSX_FXT_N][RSX_FXS_BINS]; float sum[RSX_FXT_N]; int some; } rsx_fx_stack;
static inline int rsx_fx_stack_bin(float w)     /* 256 .. 11585 units in half octaves */
{
    if (!(w > 256.0f)) return 0;
    if (w >= 11000.0f) return RSX_FXS_BINS - 1;
    uint32_t u; memcpy(&u, &w, 4);
    const int e = (int)(u >> 23) - 127 - 8, half = (u & 0x7FFFFFu) >= 0x3504F3u;
    const int b = 1 + e * 2 + half;
    return b < 0 ? 0 : b >= RSX_FXS_BINS ? RSX_FXS_BINS - 1 : b;
}
static inline void rsx_fx_stack_frame(rsx_fx_stack* s)
{
    memcpy(s->last, s->cur, sizeof s->last); memset(s->cur, 0, sizeof s->cur);
    s->some = 0;
    for (int i = 0; i < RSX_FXT_N; i++) {
        float t = 0.0f;
        for (int b = 0; b < RSX_FXS_BINS; b++) t += s->last[i][b];
        s->sum[i] = t; if (t > 0.0f) s->some = 1;
    }
}
/* w_near: the nearest the sprite comes */
static inline int rsx_fx_stack_hidden(const rsx_fx_stack* s, const rsx_fx_tiles* t, float w_near, float cap)
{
    if (!s->some || !(cap > 0.0f)) return 0;
    const int bin = rsx_fx_stack_bin(w_near);
    int n = 0;
    for (int q = 0; q < 3; q++)
        for (uint64_t m = t->t[q]; m; m &= m - 1u) {
            const int i = q * 64 + __builtin_ctzll(m);
            if (!(s->sum[i] >= cap)) return 0;
            float left = 0.0f;
            for (int b = 0; b <= bin; b++) left += s->last[i][b] - s->cur[i][b];
            if (!(left >= cap)) return 0;
            n++;
        }
    return n > 0;
}
/* alpha: the sprite's own (vertex colour x the texture's mean); w_far: the farthest it reaches */
static inline void rsx_fx_stack_add(rsx_fx_stack* s, const float core[4], float w_far, float alpha, float w, float h)
{
    if (!(alpha > 0.0f)) return;
    if (alpha > 0.98f) alpha = 0.98f;
    const float tw = w / (float)RSX_FXT_W, th = h / (float)RSX_FXT_H;
    if (!(core[2] - core[0] >= tw) || !(core[3] - core[1] >= th)) return;
    const float tau = -logf(1.0f - alpha);
    const int bin = rsx_fx_stack_bin(w_far);
    for (int y = 0; y < RSX_FXT_H; y++) {
        if (!(core[1] <= (float)y * th && core[3] >= (float)(y + 1) * th)) continue;
        for (int x = 0; x < RSX_FXT_W; x++)
            if (core[0] <= (float)x * tw && core[2] >= (float)(x + 1) * tw) s->cur[y * RSX_FXT_W + x][bin] += tau;
    }
}

/* ---- a texture's contrast -------------------------------------------------
 * DXT blocks as the guest keeps them (DXT45: alpha 8 bytes, then DXT1's 8; colours little-endian). Per mip: the mean
 * over blocks that show (max alpha > 8) of the larger of the alpha ends' distance and the colour ends' brightness
 * distance times the block's opacity; and the mean opacity of those blocks. At most `most` blocks are read. */
typedef struct { float contrast, alpha; } rsx_fx_texstat;
static inline float rsx_fx_lum565(uint32_t c) { return 0.299f * (float)((c >> 11) * 255u) / 31.0f + 0.587f * (float)((c >> 5 & 63u) * 255u) / 63.0f + 0.114f * (float)((c & 31u) * 255u) / 31.0f; }
static inline rsx_fx_texstat rsx_fx_dxt_stat(const uint8_t* p, uint32_t blocks, int dxt5, uint32_t most)
{
    rsx_fx_texstat r = { 0.0f, 0.0f };
    const uint32_t bb = dxt5 ? 16u : 8u, st = most && blocks > most ? (blocks + most - 1u) / most : 1u;
    uint32_t n = 0;
    double c = 0.0, al = 0.0;
    for (uint32_t i = 0; i < blocks; i += st) {
        const uint8_t* q = p + (size_t)i * bb;
        const int a0 = dxt5 ? q[0] : 255, a1 = dxt5 ? q[1] : 255, am = a0 > a1 ? a0 : a1;
        if (am <= 8) continue;
        const uint8_t* k = q + (dxt5 ? 8 : 0);
        const float dl = fabsf(rsx_fx_lum565((uint32_t)k[0] | (uint32_t)k[1] << 8) - rsx_fx_lum565((uint32_t)k[2] | (uint32_t)k[3] << 8)) * (float)am / 255.0f;
        const float da = (float)(a0 > a1 ? a0 - a1 : a1 - a0);
        c += da > dl ? da : dl; al += 0.5 * (double)(a0 + a1) / 255.0; n++;
    }
    if (n) { r.contrast = (float)(c / n); r.alpha = (float)(al / n); }
    return r;
}

/* ---- pass chains ----------------------------------------------------------
 * A run of the game's own full-screen passes that one pass of ours replaces. A chain is first watched: only after
 * `need` whole runs in a row, each step into the target it had the time before, are its steps left out and ours
 * drawn at the last one. Anything unexpected inside a run after that ends the chain for the session (the game's
 * passes from then on). */
typedef struct { uint64_t fp; uint16_t w, h; uint32_t cmask; int display; } rsx_chain_step;   /* display: a display buffer, whose address alternates */
#define RSX_CHAIN_MAX 4
typedef struct {
    const rsx_chain_step* s;
    int n, need;
    int at, clean, live, dead;    /* steps seen of this run; whole runs; trusted; given up */
    uint32_t off[RSX_CHAIN_MAX];
    uint32_t breaks;
} rsx_chain;
enum { RSX_CH_NO, RSX_CH_STEP, RSX_CH_SKIP, RSX_CH_RUN };
/* a draw that is no step of anything (or the frame's end). 1 = the chain broke while its steps were left out */
static inline int rsx_chain_other(rsx_chain* c)
{
    if (!c->at) return 0;
    c->at = 0; c->clean = 0; c->breaks++;
    if (!c->live) return 0;
    c->live = 0; c->dead = 1;
    return 1;
}
static inline int rsx_chain_feed(rsx_chain* c, int on, uint64_t fp, uint32_t w, uint32_t h, uint32_t cmask, uint32_t off, int* broke)
{
    if (c->dead) return RSX_CH_NO;
    const rsx_chain_step* s = &c->s[c->at];
    int hit = s->fp == fp && s->w == w && s->h == h && s->cmask == cmask;
    if (hit && !s->display && c->clean && c->off[c->at] != off) { if (c->live) { c->live = 0; } c->clean = 0; }   /* the buffers moved: watch again */
    if (!hit) {
        if (!c->at) return RSX_CH_NO;
        if (rsx_chain_other(c)) { if (broke) *broke = 1; return RSX_CH_NO; }
        s = &c->s[0];
        hit = s->fp == fp && s->w == w && s->h == h && s->cmask == cmask;
        if (!hit) return RSX_CH_NO;
    }
    if (!c->at) c->live = on && c->clean >= c->need;     /* decided once a run */
    c->off[c->at] = off;
    if (++c->at < c->n) return c->live ? RSX_CH_SKIP : RSX_CH_STEP;
    c->at = 0;
    if (c->clean < 1000000) c->clean++;
    return c->live ? RSX_CH_RUN : RSX_CH_STEP;
}

#ifdef __cplusplus
}
#endif
#endif
