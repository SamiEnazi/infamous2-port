/* job217.c -- job module 217 (jobmod_a8878f357356_e58a0): the electric arcs, as a PC function on the job runner
 * (wws_njob.h): no SPU, no local store, no DMA.
 *
 * One job = one arc emitter for one frame (0x2D14CC kicks it; holding L2 makes many of them). Its input is one block (the
 * descriptor's list, buffer set 1, gathered):
 *   E, 912 bytes     the emitter: camera and settings (+0x000..0x2CF), then its state (+0x2D0, 192 bytes: written back)
 *   (64 x 36 x 4)    the light grid, when E[0x7C]
 *   if E[0x38D] (new arcs this frame): 16 bytes of colour odds, E[0x1CC] points (16 each), E[0x1D0] pairs of point numbers
 *   E[0x38A] items   the arcs alive, 112 bytes each
 * An item: +0x00 start, +0x0C end, +0x18 / +0x24 the directions there; +0x30 six spin rates; +0x3C the seed of its shape;
 * +0x40 / +0x44 born / dies (1/1440 s); +0x48 size, +0x4A texture position, +0x4C its speed (half floats); +0x4E[21] the
 * branch that grows at each joint; +0x63 segments, +0x64 0xFF = a whole arc (else a branch), +0x65 where on the arc it
 * starts, +0x66 colour, +0x67 vertices drawn.
 *
 * The frame:
 *   spawn()   0x7970: the new arcs, their end points from a random pair, and 0x6CA8 their branches (at most 64 items);
 *   then per living item:
 *   path()    0x5E58: its two ends and directions, moved and spun: a curve with its length table, or a straight branch;
 *   bolts()   0x6740: the zigzag: a random walk of segments along x, each kept in a cone about the last;
 *   ribbon()  0x46D0: the zigzag laid on the path: 28-byte vertices, the branches' starts moved with their joints, the
 *             light at 87% of the arc, the box and its view test (an arc out of view is not drawn).
 * Out: the 192 state bytes to the address the job is given, the items and the vertices to places taken from the frame's
 * two buffers (cursors at E[0x130] / E[0x128], as the SPU job: an atomic add; no room = not written, address 0).
 *
 * The random numbers are the game's (the same generator, seeds and order), so the arcs have the game's shapes; the floats
 * are plain C (equal but for rounding). Two things are local-store addresses on the PS3: the seed of the jitter has the
 * item's address in it (here: where the job's first buffer had it), and bytes nobody wrote (a branch has 7 joints, not
 * 21; a new arc without points has no ends) were whatever the buffer held: 0 here.
 *
 * PS3_NATIVE_J217=0: off (the lifted job with natives/spu's functions; PS3_NATIVE_CULL=0 turns every module off). */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <smmintrin.h>
#if defined(J17_V3) && defined(__clang__)              /* job217_v3.c: again for a processor with AVX2 and FMA3 */
#include <immintrin.h>
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#endif

#if defined(_WIN32)
#define J17_TLS __declspec(thread)
#else
#define J17_TLS __thread
#endif

enum { FB_LIST = 1, FB_EA = 2, FB_SIZE = 4, FB_ITEM = 8, FB_MEM = 16 };
static const char* const s_reasons[] = { "LIST", "EA", "SIZE", "ITEM", "MEM", NULL };

#define CAP 64                 /* no more branches once an emitter has this many */
#define ITEMS 128
#define SEGS 21
#define ITEM 112u
#define VERT 28u
#define EBLK 912u
#define STATE 0x2D0u           /* the 192 bytes written back */
#define INMAX 40960u

typedef __m128 V;
typedef uint8_t u8;

/* ---- big-endian memory ---- */
static inline uint32_t r32(const u8* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t r16(const u8* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void w32(u8* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void w16(u8* p, uint32_t v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static inline float rf(const u8* p) { const uint32_t v = r32(p); float f; memcpy(&f, &v, 4); return f; }
static inline void wf(u8* p, float f) { uint32_t v; memcpy(&v, &f, 4); w32(p, v); }
#define BSW _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)
static inline V rq(const u8* p) { return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), BSW)); }
static inline void wq(u8* p, V v) { _mm_storeu_si128((__m128i*)p, _mm_shuffle_epi8(_mm_castps_si128(v), BSW)); }
static inline V r3(const u8* p) { return _mm_insert_ps(rq(p), _mm_setzero_ps(), 0x38); }          /* x y z 0 */
static inline void wv3(u8* p, V v) { const __m128i b = _mm_shuffle_epi8(_mm_castps_si128(v), BSW); _mm_storel_epi64((__m128i*)p, b); const int z = _mm_extract_epi32(b, 2); memcpy(p + 8, &z, 4); }

/* ---- floats ---- */
#define S1(f) _mm_set1_ps(f)
#define VX(v) _mm_cvtss_f32(v)
#define VY(v) _mm_cvtss_f32(_mm_movehdup_ps(v))
#define VZ(v) _mm_cvtss_f32(_mm_movehl_ps(v, v))
#define VW(v) _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0xFF))
static inline V add(V a, V b) { return _mm_add_ps(a, b); }
static inline V sub(V a, V b) { return _mm_sub_ps(a, b); }
static inline V scl(V a, float s) { return _mm_mul_ps(a, S1(s)); }
#if defined(J17_V3)
static inline V mad(V a, float s, V b) { return _mm_fmadd_ps(a, S1(s), b); }                         /* a * s + b */
#else
static inline V mad(V a, float s, V b) { return _mm_add_ps(_mm_mul_ps(a, S1(s)), b); }
#endif
static inline float dot(V a, V b) { const V m = _mm_mul_ps(a, b); return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(m, _mm_movehdup_ps(m)), _mm_movehl_ps(m, m))); }
static inline V cross(V a, V b)
{
    const V r = sub(_mm_mul_ps(a, _mm_shuffle_ps(b, b, 0xC9)), _mm_mul_ps(b, _mm_shuffle_ps(a, a, 0xC9)));
    return _mm_shuffle_ps(r, r, 0xC9);
}
static inline float inv(float x) { return x != 0.0f ? 1.0f / x : 1e15f; }      /* the SPU has no infinity: 1 / 0 is a large number, times 0 it is 0 */
static inline float rsq(float x) { return 1.0f / sqrtf(x); }
static inline float len3(V a) { const float d = dot(a, a); return d > 1.17549435e-38f ? sqrtf(d) : 0.0f; }
static inline V unit_or(V a, V other) { const float d = dot(a, a); return d > 1e-30f ? scl(a, rsq(d)) : other; }
static inline float clamp01(float v) { v = v > 1.0f ? 1.0f : v; return v > 0.0f ? v : 0.0f; }
static inline float min1(float v) { return v > 1.0f ? 1.0f : v; }
static inline float lerp(float a, float b, float t) { return (b - a) * t + a; }
static inline float poly2(const u8* p, float x) { return (rf(p) + x * rf(p + 4)) + (x * x) * rf(p + 8); }
static inline int32_t toint(float f) { return !(f < 2147483520.0f) ? INT32_MAX : f <= -2147483648.0f ? INT32_MIN : (int32_t)f; }
static inline uint32_t touint(float f) { return !(f > 0.0f) ? 0u : f >= 4294967040.0f ? UINT32_MAX : (uint32_t)f; }
#define TICK (1.0f / 1440.0f)                          /* the game clock's unit, in seconds */

/* sine and cosine (the game's polynomials) */
static void sincos1(float x, float* sn, float* cs)
{
    const float q2 = x * 0.636619747f, qf0 = q2 + (q2 < 0.0f ? -0.5f : 0.5f);
    const int32_t q = toint(qf0);
    const float qf = (float)q, r = (x - qf * 1.57079625f) - qf * 7.54978942e-8f, r2 = r * r;
    const float c = ((r2 * -0.00136252143f + 0.0416666567f) * r2 - 0.499999017f) * r2 + 1.0f;
    const float s = ((r2 * -0.000195010821f + 0.00833215751f) * r2 - 0.166666523f) * (r2 * r) + r;
    const float a = (q & 1) ? c : s, b = (q & 1) ? s : c;
    *sn = (q & 2) ? -a : a;
    *cs = (((uint32_t)q + 1u) & 2u) ? -b : b;
}
/* half floats: no denormals, 0x7BFF at most */
static inline float h2f(uint32_t h)
{
    uint32_t b = (h & 0x8000u) << 16 | (h & 0x7FFFu) << 13;
    if (h & 0x7FFFu) b += 0x38000000u;
    float f; memcpy(&f, &b, 4); return f;
}
static inline uint32_t f2h(float f)
{
    uint32_t b; memcpy(&b, &f, 4);
    const uint32_t hi = (b >> 16) & 0x7FFFu;
    if (hi < 0x3800u) return 0;
    const uint32_t m = hi < 0x4780u ? ((b - 0x38000000u) >> 13) & 0x7FFFu : 0x7BFFu;
    return m | ((b >> 16) & 0x8000u);
}
static inline __m128i f2h4(V f)                         /* four, big-endian, in the low 8 bytes */
{
    const __m128i b = _mm_castps_si128(f), hi = _mm_and_si128(_mm_srli_epi32(b, 16), _mm_set1_epi32(0x7FFF));
    __m128i m = _mm_and_si128(_mm_srli_epi32(_mm_sub_epi32(b, _mm_set1_epi32(0x38000000)), 13), _mm_set1_epi32(0x7FFF));
    m = _mm_blendv_epi8(m, _mm_set1_epi32(0x7BFF), _mm_cmpgt_epi32(hi, _mm_set1_epi32(0x477F)));
    m = _mm_or_si128(m, _mm_and_si128(_mm_srli_epi32(b, 16), _mm_set1_epi32(0x8000)));
    m = _mm_andnot_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x3800), hi), m);
    return _mm_shuffle_epi8(m, _mm_setr_epi8(1, 0, 5, 4, 9, 8, 13, 12, -1, -1, -1, -1, -1, -1, -1, -1));
}
static float wrap1(float x)                             /* x less the whole number nearest to it */
{
    const float m = x * 0.999877930f, r = fabsf(m * 0.000122100115f + m);
    if (!(r < 1048576.0f)) return 0.0f;
    const int32_t n = toint(r);
    const float ax = fabsf(x), a0 = (float)n, a1 = (float)(n + 1);
    float k = ax > (ax + ax) - a0 ? (float)(n - 1) : a0;
    k = ax > (ax + ax) - a1 ? k : a1;
    return x - (m < 0.0f ? -k : k);
}

/* ---- the random numbers: a linear congruential generator behind a 32-entry shuffle ---- */
typedef struct { uint32_t s, last; int init; uint32_t t[32]; } Rng;
#define LCG(s) ((s) * 1664525u + 1013904223u)
static inline void seed(Rng* r, uint32_t s) { r->s = s; r->init = 0; }
static uint32_t s_mul[32], s_add[32];                   /* the seed 9 .. 40 steps on, as one multiply and add each */
__attribute__((constructor)) static void rng_tables(void)
{
    uint32_t m = 1, a = 0;
    for (int k = 0; k < 40; k++) { m *= 1664525u; a = LCG(a); if (k >= 8) { s_mul[k - 8] = m; s_add[k - 8] = a; } }
}
static void rng_fill(Rng* r)
{
    const __m128i s = _mm_set1_epi32((int)r->s);
    for (int k = 0; k < 32; k += 4)
        _mm_storeu_si128((__m128i*)(r->t + k), _mm_add_epi32(_mm_mullo_epi32(s, _mm_loadu_si128((const __m128i*)(s_mul + k))), _mm_loadu_si128((const __m128i*)(s_add + k))));
    r->last = r->s = r->t[31]; r->init = 1;
}
static inline uint32_t rnd(Rng* r)
{
    if (__builtin_expect(!r->init, 0)) rng_fill(r);
    const uint32_t i = r->last & 31u;
    r->last = r->t[i];
    r->t[i] = r->s = LCG(r->s);
    return r->last & 0x3FFFFFFFu;
}
static inline float u01(Rng* r) { return (float)(int32_t)rnd(r) * 9.31322575e-10f; }
static inline float between(Rng* r, const u8* pair) { const float a = rf(pair), b = rf(pair + 4); return lerp(a, b, u01(r)); }

/* ---- the job ---- */
typedef struct { V p0, p1, d0, d1, span, dir, up; float len; int straight; float tab[32]; } Path;
typedef struct {
    u8 in[INMAX] __attribute__((aligned(16)));
    u8 itdc[ITEMS * ITEM];                              /* item bytes nobody wrote */
    u8 vb[ITEMS * (SEGS + 1) * VERT + 16] __attribute__((aligned(16)));
    u8 vdc[ITEMS * (SEGS + 1) * VERT + 16];
    Rng rng;
    const u8* E; u8* items; const u8* grid;
    uint32_t count, ls_items;
    float light[4]; uint32_t nlight;
    float ws[32] __attribute__((aligned(16))), w0[32], w1[32];                       /* the curve's weights (span, d0, d1) at 32 even steps */
    V seg[ITEMS][SEGS];
    V ends[4];                                          /* the emitter's own path (its state +0x320): start, end, directions */
} Job;

/* a direction square to v (0x9638) */
static V square_to(V v)
{
    const float x = VX(v), y = VY(v), z = VZ(v), ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
    V o;
    if (ax > ay) o = ay > az ? _mm_setr_ps(y, -x, 0, 0) : _mm_setr_ps(z, 0, -x, 0);
    else o = ax > az ? _mm_setr_ps(y, -x, 0, 0) : _mm_setr_ps(0, z, -y, 0);
    const V c = cross(v, o);
    const float d = dot(c, c);
    return d > 0.0f ? scl(c, rsq(d)) : c;
}
static V turn(V v, V axis, float angle)                 /* v turned about a unit axis */
{
    float s, c;
    sincos1(angle, &s, &c);
    return add(mad(cross(axis, v), s, scl(v, c)), scl(axis, dot(axis, v) * (1.0f - c)));
}
/* 0x4150: the direction v swung about itself: `rate` (three u16, 1/1000 turns a second: lean, spin, stretch), lean and
 * stretch go between their two limits; roll: it also drifts along z */
static V swing(float t, V v, const u8* lean, const u8* stretch, uint32_t r_lean, uint32_t r_spin, uint32_t r_stretch, float roll)
{
    const float len = len3(v);
    if (1e-4f > len) return v;
    if (!r_lean && !r_spin && !r_stretch && !(fabsf(roll) > 1e-4f)) return v;
    const float w = t * 6.28318501f;
    const V dir = scl(v, 1.0f / len);
    const V side = turn(square_to(dir), dir, w * ((float)r_spin * 0.001f));
    float s, c;
    sincos1(w * ((float)r_lean * 0.001f), &s, &c);
    const float a = lerp(rf(lean), rf(lean + 4), s * 0.5f + 0.5f);
    sincos1(w * ((float)r_stretch * 0.001f), &s, &c);
    const float k = lerp(rf(stretch), rf(stretch + 4), s * 0.5f + 0.5f);
    sincos1(a, &s, &c);
    V r = mad(side, s, scl(dir, c));
    r = add(r, _mm_setr_ps(0, 0, roll * t, 0));
    return scl(r, k * len);
}

static V along(const Path* p, float t)                  /* the point of the curve at t */
{
    const float u = 1.0f - t, b1 = t * u * u, b2 = t * t * u, b3 = t * t * t;
    return add(p->p0, mad(p->span, b2 * 3.0f + b3, mad(p->d1, -b2, scl(p->d0, b1))));
}
/* the curve's length up to each of 32 even steps, four steps at a time */
static void lengths(const Job* j, Path* p)
{
    float seg[36] __attribute__((aligned(16)));
    V q[3], last[3];
    const float *a = (const float*)&p->span, *b = (const float*)&p->d0, *c = (const float*)&p->d1;
    for (int k = 0; k < 3; k++) last[k] = _mm_setzero_ps();
    for (int i = 0; i < 32; i += 4) {
        const V ws = _mm_load_ps(j->ws + i), w0 = _mm_load_ps(j->w0 + i), w1 = _mm_load_ps(j->w1 + i);
        V sq = _mm_setzero_ps();
        for (int k = 0; k < 3; k++) {
            q[k] = mad(ws, a[k], mad(w0, b[k], scl(w1, c[k])));
            const V d = sub(q[k], _mm_castsi128_ps(_mm_alignr_epi8(_mm_castps_si128(q[k]), _mm_castps_si128(last[k]), 12)));
            sq = add(sq, _mm_mul_ps(d, d)); last[k] = q[k];
        }
        _mm_store_ps(seg + i, _mm_sqrt_ps(sq));
    }
    float s = 0.0f;
    p->tab[0] = 0.0f;
    for (int i = 1; i < 32; i++) p->tab[i] = s += seg[i];
}
static V slope(const Path* p, float t)
{
    const float t2 = t * t;
    return mad(p->d1, t2 * 3.0f - t * 2.0f, mad(p->span, (t - t2) * 6.0f, scl(p->d0, (1.0f - t * 4.0f) + t2 * 3.0f)));
}
static V through(const u8* m, V v, float w)             /* a 3 x 4 matrix by rows */
{
    const V a = rq(m), b = rq(m + 16), c = rq(m + 32);
    return _mm_setr_ps(dot(a, v) + w * VW(a), dot(b, v) + w * VW(b), dot(c, v) + w * VW(c), 0.0f);
}
/* 0x5E58: the item's path this frame */
static void path(const Job* j, const u8* it, Path* p)
{
    const u8* E = j->E;
    const int branch = it[0x64] != 0xFF, local = E[0x38E] != 0;
    if (!branch && !local) { p->p0 = j->ends[0]; p->p1 = j->ends[1]; p->d0 = j->ends[2]; p->d1 = j->ends[3]; }
    else {
        p->p0 = r3(it); p->p1 = r3(it + 12); p->d0 = r3(it + 24);
        p->d1 = _mm_setr_ps(rf(it + 36), rf(it + 40), rf(it + 44), 0.0f);
        if (!branch) { p->p0 = through(E + 0x2F0, p->p0, 1.0f); p->p1 = through(E + 0x2F0, p->p1, 1.0f); }
        if (local) { p->d0 = through(E + 0x2F0, p->d0, 0.0f); p->d1 = through(E + 0x2F0, p->d1, 0.0f); }
    }
    if (E[0x2C0]) {
        const float t = (float)(int32_t)(r32(E + 0x120) - r32(it + 0x40)) * TICK, roll = rf(E + 0x280);
        p->d0 = swing(t, p->d0, E + 0x1EC, E + 0x1F4, r16(it + 0x34), r16(it + 0x30), r16(it + 0x38), roll);
        p->d1 = swing(t + rf(E + 0x278), p->d1, E + 0x1EC, E + 0x1F4, r16(it + 0x36), r16(it + 0x32), r16(it + 0x3A), -roll);
    }
    p->straight = branch;
    p->span = sub(p->p1, p->p0);
    p->len = len3(p->span);
    p->dir = p->len < 1e-4f ? _mm_setr_ps(1.0f, 0, 0, 0) : scl(p->span, 1.0f / p->len);
    if (!branch) {                                      /* the curve's length at 32 even steps */
        p->dir = unit_or(p->d0, p->dir);
        lengths(j, p);
    }
    p->up = square_to(p->dir);
}

/* 0x6CA8: a branch from joint k of the arc `it` */
static void branch(Job* j, const Path* p, u8* it, uint32_t k, uint32_t id)
{
    const u8* E = j->E; Rng* r = &j->rng;
    const float t = (1.0f / (float)it[0x63]) * (float)k;
    const float size = (h2f(r16(it + 0x48)) * poly2(E + 0x1E0, t)) * between(r, E + 0x210);
    float f = rf(E + 0x164);
    const float lo = rf(E + 0x1AC), hi = rf(E + 0x1B0);
    f = f > hi ? hi : f; f = f > lo ? f : lo;
    if (j->count >= CAP || rf(E + 0x274) > f * size) return;   /* no room, or too small to see */
    const uint32_t idx = j->count++;
    u8* c = j->items + idx * ITEM;
    memset(c, 0, ITEM); memset(j->itdc + idx * ITEM, 0, ITEM);
    memset(j->itdc + idx * ITEM + 0x55, 1, 0x62 - 0x54); memset(j->itdc + idx * ITEM + 0x68, 1, 8);
    it[0x4E + k] = (u8)idx;
    w32(c + 0x3C, id);
    const float length = between(r, E + 0x218);
    w16(c + 0x48, f2h(size));
    w32(c + 0x40, r32(it + 0x40));
    float life = between(r, E + 0x220);
    const uint32_t now = r32(E + 0x120);
    const float left = (float)(int32_t)(r32(it + 0x44) - now) * TICK;
    life = life > left ? left : life;
    w32(c + 0x44, now + (uint32_t)toint((life > 0.0f ? life : 0.0f) * 1440.0f + 0.5f));
    c[0x63] = 7;
    memset(c + 0x4E, 0xFF, 7);
    const V at = p->straight ? mad(p->span, t, p->p0) : along(p, t);
    const V dir = unit_or(p->straight ? p->dir : slope(p, t), _mm_setr_ps(1.0f, 0, 0, 0));
    const float x = u01(r) * 200.0f - 100.0f, y = u01(r) * 200.0f - 100.0f, z = u01(r) * 200.0f - 100.0f;
    /* a random direction, no closer to the arc's than one angle and no further than another */
    V d = unit_or(_mm_setr_ps(x, y, z, 0), dir);
    const float cosd = dot(dir, d);
    const V axis = unit_or(cross(dir, d), square_to(dir));
    if (cosd > rf(E + 0x35C)) d = turn(dir, axis, rf(E + 0x208));
    else if (rf(E + 0x360) > cosd) d = turn(dir, axis, rf(E + 0x20C));
    wv3(c, at); wv3(c + 12, mad(d, length * p->len, at));
    const float start = it[0x65] * (1.0f / 255.0f), from = (1.0f - start) * t + start;
    c[0x65] = (u8)touint(from * 255.0f + 0.5f);
    w16(c + 0x4A, f2h(wrap1(h2f(r16(it + 0x4A)) + from)));
    c[0x4C] = it[0x4C]; c[0x4D] = it[0x4D]; c[0x66] = it[0x66];
}

/* 0x7970: the arcs that start this frame. odds: how often colours 0 and 1 come up */
static void spawn(Job* j, const u8* odds, const u8* pts, uint32_t npts, const u8* pairs, uint32_t npairs)
{
    const u8* E = j->E; Rng* r = &j->rng;
    const uint32_t nnew = E[0x38D], first = j->count, now = r32(E + 0x120);
    uint32_t id = rnd(r);
    for (uint32_t i = 0; i < nnew; i++) {
        u8* it = j->items + (first + i) * ITEM; u8* dc = j->itdc + (first + i) * ITEM;
        memset(it, 0, ITEM); memset(dc, 0, ITEM); memset(dc + 0x68, 1, 8);
        w32(it + 0x3C, id++);
        w16(it + 0x48, 0x3C00); it[0x64] = 0xFF;
        const float life = between(r, E + 0x19C);
        w32(it + 0x40, now);
        w32(it + 0x44, now + (uint32_t)toint((0.0f > life ? 0.0f : life) * 1440.0f + 0.5f));
        w16(it + 0x4A, f2h(between(r, E + 0x250)));
        w16(it + 0x4C, f2h(between(r, E + 0x258)));
        it[0x63] = SEGS;
        const uint32_t d = rnd(r) % 255u + 1u;
        it[0x66] = d > odds[0] ? d > odds[1] ? 2 : 1 : 0;
        if (r32(E + 0x1B4) == 2) {
            const uint32_t k = rnd(r) % (npairs ? npairs : 1u), a = r16(pairs + 4 * k), b = r16(pairs + 4 * k + 2);
            const V pa = a < npts ? r3(pts + 16 * a) : _mm_setzero_ps(), pb = b < npts ? r3(pts + 16 * b) : _mm_setzero_ps();
            const V third = scl(sub(pb, pa), 0.33f);
            wv3(it, pa); wv3(it + 12, pb); wv3(it + 24, third); wv3(it + 36, third);
        } else memset(dc, 1, 48);
        static const u8 rate[6] = { 0x40, 0x40, 0x38, 0x38, 0x48, 0x48 };
        for (int q = 0; q < 6; q++) w16(it + 0x30 + 2 * q, touint(between(r, E + 0x200 + rate[q]) * 1000.0f));
    }
    j->count += nnew;
    for (uint32_t i = 0; i < nnew; i++) {
        u8* it = j->items + (first + i) * ITEM;
        Path p;
        path(j, it, &p);
        const uint32_t n = it[0x63];
        for (uint32_t k = 0; k < n; k++) {
            it[0x4E + k] = 0xFF;
            const float u = u01(r), t = (float)k / (float)n;
            if (poly2(E + 0x1FC, t) > u) branch(j, &p, it, k, id++);
        }
    }
}

/* 0x6740: the zigzags, four arcs at a time (each has its own seed): x y z of the four in three vectors */
typedef struct { V x, y, z; } V4;
static inline V dot4(V4 a, V4 b) { return add(add(_mm_mul_ps(a.x, b.x), _mm_mul_ps(a.y, b.y)), _mm_mul_ps(a.z, b.z)); }
static inline V4 scl4(V4 a, V s) { a.x = _mm_mul_ps(a.x, s); a.y = _mm_mul_ps(a.y, s); a.z = _mm_mul_ps(a.z, s); return a; }
/* 0x4078: a turned toward b until they are as close as c (a cosine) */
static inline V4 near_dir(V4 a, V4 b, V c)
{
    const V d = dot4(a, b), r = _mm_max_ps(sub(S1(1.0f), d), S1(1e-4f));
    const V t = _mm_max_ps(_mm_min_ps(_mm_div_ps(sub(c, d), r), S1(1.0f)), _mm_setzero_ps());
    V4 m;
    m.x = add(_mm_mul_ps(sub(b.x, a.x), t), a.x); m.y = add(_mm_mul_ps(sub(b.y, a.y), t), a.y); m.z = add(_mm_mul_ps(sub(b.z, a.z), t), a.z);
    const V q = dot4(m, m), ok = _mm_cmpgt_ps(q, S1(1e-30f));
    m = scl4(m, _mm_div_ps(S1(1.0f), _mm_sqrt_ps(q)));
    m.x = _mm_blendv_ps(b.x, m.x, ok); m.y = _mm_blendv_ps(b.y, m.y, ok); m.z = _mm_blendv_ps(b.z, m.z, ok);
    return m;
}
static void bolt4(Job* j, const uint8_t* at, uint32_t cnt, V cone, V lo, V span)
{
    Rng rng[4];
    float n_[4] __attribute__((aligned(16))), w_[4] __attribute__((aligned(16)));
    uint32_t nmax = 0;
    for (uint32_t k = 0; k < cnt; k++) {
        const u8* it = j->items + at[k] * ITEM;
        seed(&rng[k], r32(it + 0x3C)); rng_fill(&rng[k]);
        n_[k] = it[0x63]; w_[k] = it[0x64] == 0xFF ? -1.0f : 0.0f;      /* a whole arc: its end stays on the target */
        if (it[0x63] > nmax) nmax = it[0x63];
    }
    for (uint32_t k = cnt; k < 4; k++) { n_[k] = 1.0f; w_[k] = 0.0f; }
    const V n = _mm_load_ps(n_), whole = _mm_load_ps(w_), one = S1(1.0f), zero = _mm_setzero_ps(), even = _mm_mul_ps(_mm_div_ps(one, n), S1(100.0f));
    V4 sum = { zero, zero, zero }, prev = { one, zero, zero };
    uint32_t u[4][4] __attribute__((aligned(16)));                      /* [draw][arc] */
    memset(u, 0, sizeof u);
    for (uint32_t i = 0; i < nmax; i++) {
        for (uint32_t k = 0; k < cnt; k++) { u[0][k] = rnd(&rng[k]); u[1][k] = rnd(&rng[k]); u[2][k] = rnd(&rng[k]); u[3][k] = rnd(&rng[k]); }
#define U(q) _mm_mul_ps(_mm_cvtepi32_ps(_mm_load_si128((const __m128i*)u[q])), S1(9.31322575e-10f))
        const V left = _mm_div_ps(one, _mm_max_ps(sub(n, S1((float)i)), one));
        V4 st;
        st.x = _mm_blendv_ps(even, _mm_mul_ps(sub(S1(100.0f), sum.x), left), whole);
        st.y = _mm_and_ps(_mm_mul_ps(sub(zero, sum.y), left), _mm_cmplt_ps(whole, zero));
        st.z = _mm_and_ps(_mm_mul_ps(sub(zero, sum.z), left), _mm_cmplt_ps(whole, zero));
        const V len2 = dot4(st, st), some = _mm_cmpgt_ps(len2, S1(1.17549435e-38f)), len = _mm_and_ps(_mm_sqrt_ps(len2), some);
        V4 d = { add(U(0), S1(1e-4f)), sub(_mm_mul_ps(U(1), S1(2.0f)), one), sub(_mm_mul_ps(U(2), S1(2.0f)), one) };
        d = scl4(d, _mm_div_ps(one, _mm_sqrt_ps(dot4(d, d))));
        d = near_dir(d, scl4(st, _mm_and_ps(_mm_div_ps(one, len), some)), cone);
        prev = near_dir(d, prev, cone);
        const V4 g = scl4(prev, _mm_mul_ps(len, add(_mm_mul_ps(span, U(3)), lo)));
#undef U
        sum.x = add(sum.x, g.x); sum.y = add(sum.y, g.y); sum.z = add(sum.z, g.z);
        V a = g.x, b = g.y, c = g.z, e = zero;
        _MM_TRANSPOSE4_PS(a, b, c, e);
        const V o[4] = { a, b, c, e };
        for (uint32_t k = 0; k < cnt; k++) j->seg[at[k]][i] = o[k];
    }
}
static void bolts(Job* j, const uint8_t* live, uint32_t nlive)
{
    const u8* E = j->E;
    float s, cone;
    sincos1(rf(E + 0x270), &s, &cone);
    const float lo = rf(E + 0x260), span = rf(E + 0x264) - lo, dt = rf(E + 0x124);
    uint8_t q[2][4]; uint32_t nq[2] = { 0, 0 };                         /* arcs and branches apart: 21 segments and 7 */
    for (uint32_t i = 0; i < nlive; i++) {
        u8* it = j->items + live[i] * ITEM;
        const int b = it[0x63] <= 7;
        q[b][nq[b]++] = live[i];
        if (nq[b] == 4) { bolt4(j, q[b], 4, S1(cone), S1(lo), S1(span)); nq[b] = 0; }
        w16(it + 0x4A, f2h(wrap1(h2f(r16(it + 0x4A)) - h2f(r16(it + 0x4C)) * dt)));
    }
    for (int b = 0; b < 2; b++) if (nq[b]) bolt4(j, q[b], nq[b], S1(cone), S1(lo), S1(span));
}

/* 0x9310 / 0x9168: how much the lit scene in front of the point takes of the arc (the 64 x 36 light grid) */
static float grid_fade(const Job* j, V at)
{
    const u8* E = j->E;
    const float depth = dot(at, rq(E));
    V p = mad(rq(E + 0x30), VZ(at), mad(rq(E + 0x20), VY(at), scl(rq(E + 0x10), VX(at))));
    p = scl(p, inv(VW(p)));
    float x = VX(p) * 0.5f + 0.5f, y = VY(p) * -0.5f + 0.5f;
    x = x > 0.9921875f ? 0.9921875f : x; x = x > 0.0078125f ? x : 0.0078125f;
    y = y > 0.98611111f ? 0.98611111f : y; y = y > 0.013888889f ? y : 0.013888889f;
    const u8* c = j->grid + (toint(y * 36.0f) * 64 + toint(x * 64.0f)) * 4;
    const V col = _mm_mul_ps(_mm_setr_ps(c[0], c[1], c[2], c[3]), S1(1.0f / 255.0f));
    V f = _mm_mul_ps(sub(S1(depth), rq(E + 0x50)), rq(E + 0x60));
    f = _mm_mul_ps(col, _mm_max_ps(_mm_min_ps(f, S1(1.0f)), _mm_setzero_ps()));
    return clamp01(poly2(E + 0x70, clamp01(((VX(f) + VY(f)) + VZ(f)) + VW(f))));
}

/* 0x46D0: the ribbon of one item into v (segments + 1 vertices). life 0..1. 0 = not drawn */
static int ribbon(Job* j, u8* it, Path* p, const V* seg, float life, u8* v, V* bmin, V* bmax)
{
    const u8* E = j->E; Rng* r = &j->rng;
    const uint32_t n = it[0x63];
    const int whole = it[0x64] == 0xFF;
    float k0 = poly2(E + 0x164, life);
    const float klo = rf(E + 0x1AC), khi = rf(E + 0x1B0);
    k0 = k0 > khi ? khi : k0; k0 = k0 > klo ? k0 : klo;
    const float size = k0 * h2f(r16(it + 0x48));
    const V mid = sub(scl(add(p->p0, p->p1), 0.5f), r3(E + 0x110));
    const float far0 = rf(E + 0x17C), far1 = rf(E + 0x180), fr = far1 - far0;
    const float dist_fade = clamp01((1.0f / (1.0f > fr ? 1.0f : fr)) * (far1 - len3(mid)));
    float alpha = (life < 0.0f ? 0.0f : clamp01(poly2(E + 0x170, life))) * dist_fade;
    const float glow = clamp01(poly2(E + 0x294, life)) * rf(E + 0x138);
    if (E[0x7C]) alpha *= 1.0f - grid_fade(j, mid);
    if (E[0x7D]) alpha *= 1.0f - clamp01(poly2(E + 0x8C, clamp01(dot(mid, rq(E)) * rf(E + 0x84) + rf(E + 0x80)) * rf(E + 0x88)));
    if (!(alpha >= 1.0f / 255.0f)) return 0;

    /* the zigzag grows from nothing over the first part of the path and, for a whole arc, shrinks over the last */
    const float in = rf(E + 0x268), out = rf(E + 0x26C);
    const int noin = fabsf(in) < 1e-4f, noout = fabsf(1.0f - out) < 1e-4f || !whole;
    const float in_mul = noin ? 0.0f : 1.0f / in, in_add = noin ? 1.0f : 0.0f;
    const float out_add = noout ? 1.0f : 1.0f / (1.0f - out), out_mul = noout ? 0.0f : -out_add;
    float total = 0.0f;
    for (uint32_t i = 0; i < n; i++) total += VX(seg[i]);
    const float length = p->straight ? p->len : p->tab[31], per = inv(total), zig = length * 0.01f;
    const float span = rf(E + 0x284), tmul = span > 0.0f ? inv(total * span) * length : per;
    const float start = it[0x65] * (1.0f / 255.0f), tex = h2f(r16(it + 0x4A));
    const float texmul = (rf(E + 0x27C) * (1.0f - start) + tex) - tex;
    const float w0 = whole ? rf(E + 0x1E0) : 1.0f, w1 = whole ? rf(E + 0x1E4) : -1.0f, w2 = whole ? rf(E + 0x1E8) : 0.0f;
    const float j0 = rf(E + 0x288), j1 = rf(E + 0x28C), j2 = rf(E + 0x290);
    const int fixed = E[0x2C2] != 0;
    const uint32_t ncol = E[0x2C1] < 8u ? E[0x2C1] : 8u, col0 = r32(E + 0x2A0 + 4u * (it[0x66] & 7u));      /* the emitter has room for 8 colours */
    V up = p->up, dir = p->dir, side = cross(up, dir), pos = _mm_setzero_ps();
    V lo = S1(3.4028235e38f), hi = S1(-3.4028235e38f);
    seed(r, j->ls_items + (uint32_t)(it - j->items) + r32(E + 0x2E8));
    u8* v0 = v;
    int seen = 0;                                       /* where on the length table the last vertex was: it only goes on */
    for (uint32_t i = 0; i <= n; i++, v += VERT) {
        const float x = VX(pos), t = clamp01(x * tmul), u = clamp01(per * x);
        const float env = min1(u * in_mul + in_add) * min1(u * out_mul + out_add) * zig;
        V at;
        if (p->straight) at = mad(p->span, u, p->p0);
        else {                                          /* u of the way along the curve */
            const float d = u * p->tab[31];
            int k = seen;
            while (k > 0 && p->tab[k] > d) k--;
            while (k < 30 && d > p->tab[k + 1]) k++;
            seen = k;
            const float s = (inv(p->tab[k + 1] - p->tab[k]) * (d - p->tab[k]) + (float)k) * (1.0f / 31.0f);
            at = along(p, s);
            dir = unit_or(slope(p, s), dir);            /* the frame carried along it */
            side = unit_or(cross(up, dir), _mm_setr_ps(0, 1.0f, 0, 0));
            up = cross(dir, side);
        }
        at = mad(mad(side, VY(pos), scl(up, VZ(pos))), env, at);
        const float jit = (j0 + u * j1) + (u * u) * j2;
        const float a = u01(r) * 2.0f - 1.0f, b = u01(r) * 2.0f - 1.0f, c = u01(r) * 2.0f - 1.0f;
        at = mad(_mm_setr_ps(a, b, c, 0), jit, at);
        if (i != n && it[0x4E + i] < ITEMS) {           /* the branch at this joint goes with it */
            u8* ch = j->items + it[0x4E + i] * ITEM;
            const float dz = VZ(at) - rf(ch + 8);
            wv3(ch, at);
            wf(ch + 20, rf(ch + 20) + (dz < 0.0f ? 0.0f : dz));
        }
        const float hw = ((w0 + t * w1) + (t * t) * w2) * size;
        wq(v, _mm_insert_ps(at, _mm_set_ss(hw), 0x30));
        lo = _mm_min_ps(lo, sub(at, S1(hw))); hi = _mm_max_ps(hi, add(at, S1(hw)));
        _mm_storel_epi64((__m128i*)(v + 16), f2h4(_mm_insert_ps(dir, _mm_set_ss(texmul * u + tex), 0x30)));
        V col;
        if (fixed) col = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)__builtin_bswap32(col0))));
        else {                                          /* between two of the emitter's colours */
            const float g = ((1.0f - start) * t + start) * (float)ncol;
            const int top = (int)ncol - 1;
            int a0 = (int)floorf(g), a1 = (int)ceilf(g);
            a0 = a0 > top ? top : a0; a1 = a1 > top ? top : a1;
            const V ca = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_loadu_si32(E + 0x2A0 + 4 * a0)));
            const V cb = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_loadu_si32(E + 0x2A0 + 4 * a1)));
            const float f = g - (float)a0;
            const V up_ = _mm_mul_ps(S1(f), sub(add(cb, S1(0.999f)), ca)), dn = _mm_mul_ps(S1(1.0f - f), sub(add(ca, S1(0.999f)), cb));
            const V rise = add(ca, _mm_round_ps(up_, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC)), fall = add(cb, _mm_round_ps(dn, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC));
            col = _mm_blendv_ps(_mm_blendv_ps(fall, rise, _mm_cmpgt_ps(cb, ca)), ca, _mm_cmpeq_ps(ca, cb));
        }
        {
            const V c1 = _mm_mul_ps(col, S1(1.0f / 255.0f));
            const float a2 = VW(c1) * alpha;
            const V o = add(_mm_mul_ps(_mm_mul_ps(_mm_insert_ps(c1, _mm_set_ss(glow), 0x30), S1(a2)), S1(255.0f)), S1(0.5f));
            __m128i q = _mm_cvttps_epi32(_mm_max_ps(o, _mm_setzero_ps()));
            q = _mm_shuffle_epi8(q, _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
            const int w = _mm_cvtsi128_si32(q); memcpy(v + 24, &w, 4);
        }
        if (i != n) pos = add(pos, seg[i]);
    }
    if (whole) {                                        /* the emitter's light sits on its arcs */
        const u8* q = v0 + (touint((float)n * 0.87f) & 255u) * VERT;
        for (int k = 0; k < 3; k++) j->light[k] += rf(q + 4 * k);
        j->light[3] += alpha; j->nlight++;
    }
    const V z = _mm_mul_ps(sub(hi, lo), _mm_setzero_ps());
    if ((_mm_movemask_ps(_mm_cmpeq_ps(z, _mm_setzero_ps())) & 7) != 7) return 0;      /* a box without end */
    for (int k = 0; k < 4; k++) {                       /* its box against the view */
        const V pl = rq(E + 0xA0 + 16 * k), m = _mm_max_ps(_mm_mul_ps(pl, lo), _mm_mul_ps(pl, hi));
        if (!(((VX(m) + VY(m)) + VZ(m)) - VW(pl) >= 0.0f)) return 0;        /* (nor one that is not a number) */
    }
    *bmin = lo; *bmax = hi;
    return 1;
}

static J17_TLS Job *t_j, *t_set;

static int run217(wws_njob* nj)
{
    Job* j = t_j;
    if (!j && !(j = t_j = (Job*)
#if defined(_WIN32)
                _aligned_malloc(sizeof(Job), 32)
#else
                aligned_alloc(32, (sizeof(Job) + 31u) & ~(size_t)31u)
#endif
                )) { nj->fallback = FB_MEM; return 0; }
    if (j != t_set) {
        for (int i = 0; i < 32; i++) {
            const float t = (float)i / 31.0f, u = 1.0f - t;
            j->ws[i] = t * t * (3.0f * u + t); j->w0[i] = t * u * u; j->w1[i] = -(t * t * u);
        }
        t_set = j;
    }
    /* the input block, gathered as the list says */
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 8 || (b->size & 7u) || !nj->params || nj->params_len < 4) { nj->fallback = FB_LIST; return 0; }
    const u8* l = nj->read(nj, b->ea, b->size);
    if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    uint32_t have = 0;
    for (uint32_t o = 0; o < b->size; o += 8) {
        const uint32_t n = r32(l + o) & 0x7FFFu, ea = r32(l + o + 4);
        if (!n) continue;
        if ((ea & 15u) || have + n > INMAX - ITEMS * ITEM) { nj->fallback = FB_SIZE; nj->bad_ea = ea; nj->bad_size = n; return 0; }
        const u8* s = nj->read(nj, ea, n);
        if (!s) { nj->fallback = FB_EA; nj->bad_ea = ea; nj->bad_size = n; return 0; }
        memcpy(j->in + have, s, n);
        have = (have + n + 15u) & ~15u;
    }
    u8* E = j->in;
    if (have < EBLK) { nj->fallback = FB_SIZE; return 0; }
    const uint32_t count = r32(E + 0x380) ? E[0x38A] : 0, nnew = E[0x38D];
    /* (no address: last frame's items found no room and are lost, the kick sends none; the SPU job then reads whatever is in
     * its buffer) */
    uint32_t o = EBLK;
    j->E = E; j->grid = E + o;
    if (E[0x7C]) o += 64u * 36u * 4u;
    const u8 *odds = NULL, *pts = NULL, *pairs = NULL;
    uint32_t npts = 0, npairs = 0;
    if (nnew) {
        odds = E + o; o += 16u;
        npts = r16(E + 0x1CC);
        if (npts) { npairs = r16(E + 0x1D0); pts = E + o; pairs = pts + 16u * npts; o = (o + 16u * npts + 4u * npairs + 15u) & ~15u; }
        else if (r32(E + 0x1B4) == 2) { nj->fallback = FB_ITEM; return 0; }
    }
    if (o + count * ITEM > have || count + nnew > ITEMS) { nj->fallback = FB_SIZE; nj->bad_size = o; return 0; }
    j->items = E + o; j->count = count;
    for (uint32_t i = 0; i < count; i++) if (j->items[i * ITEM + 0x63] > SEGS) { nj->fallback = FB_ITEM; return 0; }
    memset(j->itdc, 0, count * ITEM);
    j->ls_items = (b->ls ? b->ls : 0xA000u) + o;
    seed(&j->rng, r32(E + 0x2E8));
    memset(j->light, 0, sizeof j->light); j->nlight = 0;

    const uint32_t now = r32(E + 0x120);
    j->ends[0] = r3(E + 0x320); j->ends[1] = r3(E + 0x32C); j->ends[2] = r3(E + 0x338);
    j->ends[3] = _mm_setr_ps(rf(E + 0x344), rf(E + 0x348), rf(E + 0x34C), 0.0f);
    if (!E[0x2C0]) {                                    /* the directions swing for the whole emitter, not per arc */
        const float t = (float)(int32_t)(r32(E + 0x374) - now) * TICK, roll = rf(E + 0x280);
        j->ends[2] = swing(t, j->ends[2], E + 0x1EC, E + 0x1F4, r16(E + 0x354), r16(E + 0x350), r16(E + 0x358), roll);
        j->ends[3] = swing(t + rf(E + 0x278), j->ends[3], E + 0x1EC, E + 0x1F4, r16(E + 0x356), r16(E + 0x352), r16(E + 0x35A), -roll);
    }
    if (nnew) spawn(j, odds, pts, npts, pairs, npairs); else rnd(&j->rng);

    /* a pulse: every arc at the same point of its life, over and over, with a pause between */
    const int pulse = rf(E + 0x22C) > 1e-4f;
    float phase = 0.0f;
    if (pulse) {
        float age = (float)(int32_t)(now - r32(E + 0x378)) * TICK, per = rf(E + 0x37C);
        if (age > per) {
            const float round_ = per + between(&j->rng, E + 0x230);
            const float next = between(&j->rng, E + 0x228), past = age - per;
            const float gone = (floorf(inv(round_) * past) + 1.0f) * round_;
            wf(E + 0x37C, next);
            w32(E + 0x378, r32(E + 0x378) + (uint32_t)toint(gone * 1440.0f + 0.5f));
            age = past - gone; per = next;
        }
        phase = inv(per) * age;
    }

    V bmin = _mm_setzero_ps(), bmax = bmin;
    uint32_t nv = 0, alive = 0, drawn = 0;
    uint8_t live[ITEMS];
    for (uint32_t i = 0; i < j->count; i++) {
        u8* it = j->items + i * ITEM;
        it[0x67] = 0;
        if ((int32_t)r32(it + 0x44) > (int32_t)now) live[alive++] = (uint8_t)i;
    }
    bolts(j, live, alive);
    for (uint32_t i = 0; i < alive; i++) {
        u8* it = j->items + live[i] * ITEM;
        const uint32_t born = r32(it + 0x40), dies = r32(it + 0x44);
        const float life = pulse ? phase : (1.0f / ((float)(int32_t)(dies - born) * TICK)) * ((float)(int32_t)(now - born) * TICK);
        Path p; V lo, hi;
        path(j, it, &p);
        if (!ribbon(j, it, &p, j->seg[live[i]], life, j->vb + nv * VERT, &lo, &hi)) continue;
        if (it[0x63]) { it[0x67] = (u8)(it[0x63] + 1u); nv += it[0x63] + 1u; }
        bmin = drawn ? _mm_min_ps(bmin, lo) : lo; bmax = drawn ? _mm_max_ps(bmax, hi) : hi;
        drawn++;
    }
    if (drawn) { wv3(E + 0x2D0, bmin); wv3(E + 0x2DC, bmax); }
    else for (int k = 0; k < 3; k++) { w32(E + 0x2D0 + 4 * k, 0x7FFFFFFFu); w32(E + 0x2DC + 4 * k, 0xFFFFFFFFu); }
    for (int k = 0; k < 4; k++) wf(E + 0x364 + 4 * k, j->light[k]);
    w16(E + 0x388, nv);
    E[0x38A] = (u8)j->count; E[0x38B] = (u8)alive; E[0x38C] = (u8)j->nlight; E[0x38D] = 0;

    /* their places in the frame's buffers */
    const uint32_t vsize = (nv * VERT + 15u) & ~15u, isize = j->count * ITEM;
    uint32_t vat = nj->atomic_add(nj, r32(E + 0x128), vsize);
    if (vat + vsize > r32(E + 0x12C) || !vsize) vat = 0;
    uint32_t iat = nj->atomic_add(nj, r32(E + 0x130), isize);
    if (iat + isize > r32(E + 0x134) || !isize) iat = 0;
    w32(E + 0x380, iat); w32(E + 0x384, vat);
    nj->put(nj, r32(nj->params), E + STATE, EBLK - STATE, NULL);
    if (iat) nj->put(nj, iat, j->items, isize, j->itdc);
    if (vat) {
        memset(j->vb + nv * VERT, 0, vsize - nv * VERT);
        memset(j->vdc, 0, vsize); memset(j->vdc + nv * VERT, 1, vsize - nv * VERT);
        for (uint32_t k = 0; k < vsize; k += 0x4000u) nj->put(nj, vat + k, j->vb + k, vsize - k > 0x4000u ? 0x4000u : vsize - k, j->vdc + k);
    }
    return 1;
}

const wws_nmod wws_nmod_217 = { 217, "electric arcs", run217, NULL, s_reasons, 0x2u };
#if defined(J17_V3) && defined(__clang__)
#pragma clang attribute pop
#endif
