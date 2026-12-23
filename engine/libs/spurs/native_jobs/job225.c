/* job225.c -- job module 225 (jobmod_e09c8c): the street traffic, as a PC function on the job runner (wws_njob.h): no SPU,
 * no local store, no DMA, no channels.
 *
 * Once a frame, for the (up to 5) cars that drive by themselves on the road network: groups of lanes (two edge lines, a
 * number of traffic lanes each way between them) that meet at junctions (open, stop sign, traffic lights, or the link to the
 * next group). The job
 *   1. sets the traffic lights by the clock (lights());
 *   2. moves each car's state on (car_think()): driving in a lane, turning through a junction, changing lanes; picks where
 *      he turns next; lays out the path he follows from here (a few points ahead) and from it his steering and speed;
 *   3. orders cars and people / props: who goes before whom (compare(), order_all());
 *   4. in that order, drives each car (car_drive()): brakes for the stop line, the car that has the right of way, and the
 *      first thing in his way at 7 moments in the next 3.2 s; writes speed and the pose one frame on.
 * 0x3BD360 kicks it, from the road manager's update (0x3BA7F8).
 * Inputs: the descriptor's list load (buffer set 1): header, the groups, the links, the objects, the cars, the lights.
 * Outputs: the cars (RunJob parameter 0) and the lights (parameter 1), whole.
 *
 * PS3_PC_J225=0: off (the lifted SPU job runs); 2 = check mode, with the SPU's roundings (job225_check.c), to compare with
 * recordings: all is the same but for the arithmetic's last bits. */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <immintrin.h>
#if defined(J225_CHECK) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma"))), apply_to = function)
#endif

#define PI_F   3.1415925f
#define HPI_F  1.57079625f
#define TICK   0.000694444403f          /* the game's clock: 1440 ticks a second */
#define MAXF   3.4e38f
#define NEVER  (-14400)                 /* a time that never was */
#define MAXCAR 32                       /* the game has 5 */
#define MAXLIGHT 128
#define MAXEL  32                       /* pieces of the input list */
#define MAXOBJ 144                      /* cars and objects together (the game's list) */

enum { FB_LIST = 1, FB_EA = 2, FB_COUNT = 4 };
#if !defined(J225_CHECK)
static const char* const s_reasons[] = { "LIST", "EA", "COUNT", NULL };
#endif

/* ---- values -------------------------------------------------------------------------------------- */
typedef __m128 V;
static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline int32_t  S32(const uint8_t* p) { return (int32_t)R32(p); }
static inline float    RF(const uint8_t* p) { uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static inline __m128i bswap4(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3));
}
static inline V RQ(const uint8_t* p) { return _mm_castsi128_ps(bswap4(_mm_loadu_si128((const __m128i*)p))); }
static void swapcpy(void* d, const void* s, size_t n)                 /* n a multiple of 16 */
{
    for (size_t i = 0; i < n; i += 16)
        _mm_storeu_si128((__m128i*)((uint8_t*)d + i), bswap4(_mm_loadu_si128((const __m128i*)((const uint8_t*)s + i))));
}
static inline float minf(float a, float b) { return a > b ? b : a; }
static inline float maxf(float a, float b) { return a > b ? a : b; }
static inline float clampf(float x, float lim) { return -lim > x ? -lim : x > lim ? lim : x; }

/* a * b + c, c - a * b, a / b, 1 / a, 1 / root: the check build does them the SPU's way */
#if defined(J225_CHECK)
static inline float madf(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
static inline float nmsf(float a, float b, float c) { return _mm_cvtss_f32(_mm_fnmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
static inline V madv(V a, V b, V c) { return _mm_fmadd_ps(a, b, c); }
static inline V nmsv(V a, V b, V c) { return _mm_fnmadd_ps(a, b, c); }
static float est(float x, int root)
{
    const V v = _mm_set1_ps(x); u128 q; V e;
    memcpy(&q, &v, 16);
    q = root ? spu_fi(q, spu_frsqest(q)) : spu_fi(q, spu_frest(q));
    memcpy(&e, &q, 16);
    return _mm_cvtss_f32(e);
}
static inline float divf(float a, float b) { const float e = est(b, 0), q = a * e; return madf(nmsf(q, b, a), e, q); }
static inline float rcpf(float a) { const float e = est(a, 0); return madf(nmsf(e, a, 1.0f), e, e); }
static inline float rsqrtf(float a) { const float e = est(a, 1); return madf(nmsf(a, e * e, 1.0f), e * 0.5f, e); }
static inline float sqrt0(float x) { return x > 1.17549435e-38f ? rsqrtf(x) * x : 0.0f; }
#else
static inline float madf(float a, float b, float c) { return a * b + c; }
static inline float nmsf(float a, float b, float c) { return c - a * b; }
static inline V madv(V a, V b, V c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
static inline V nmsv(V a, V b, V c) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
static inline float divf(float a, float b) { return a / b; }
static inline float rcpf(float a) { return 1.0f / a; }
static inline float sqrt0(float x) { return x > 1.17549435e-38f ? _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))) : 0.0f; }
static inline float rsqrtf(float a) { const float l = sqrt0(a); return l > 0.0f ? 1.0f / l : 0.0f; }
#endif
static inline float X(V a) { return _mm_cvtss_f32(a); }
static inline float Y(V a) { return _mm_cvtss_f32(_mm_shuffle_ps(a, a, 0x55)); }
static inline float Z(V a) { return _mm_cvtss_f32(_mm_shuffle_ps(a, a, 0xAA)); }
static inline float W(V a) { return _mm_cvtss_f32(_mm_shuffle_ps(a, a, 0xFF)); }
static inline V add(V a, V b) { return _mm_add_ps(a, b); }
static inline V sub(V a, V b) { return _mm_sub_ps(a, b); }
static inline V mul(V a, V b) { return _mm_mul_ps(a, b); }
static inline V scl(V a, float k) { return _mm_mul_ps(a, _mm_set1_ps(k)); }
static inline V mad(V a, float k, V b) { return madv(a, _mm_set1_ps(k), b); }
static inline V neg(V a) { return _mm_xor_ps(a, _mm_set1_ps(-0.0f)); }
static inline V vec(float x, float y, float z) { return _mm_setr_ps(x, y, z, 0.0f); }
static inline V w0(V a) { return _mm_blend_ps(a, _mm_setzero_ps(), 8); }          /* w = 0 */
static inline V w1(V a) { return _mm_blend_ps(a, _mm_set1_ps(1.0f), 8); }         /* w = 1 */
static inline V z0(V a) { return _mm_blend_ps(a, _mm_setzero_ps(), 4); }          /* z = 0 */
static inline V zof(V a, V b) { return _mm_blend_ps(a, b, 4); }                   /* a with b's z */
static inline float dot3(V a, V b)
{
    const V m = mul(a, b), s = _mm_add_ss(m, _mm_shuffle_ps(m, m, 0x55));
    return X(_mm_add_ss(s, _mm_movehl_ps(m, m)));
}
static inline float dist2d2(V a, V b)                                             /* squared, on the ground */
{
    const V d = sub(a, b), m = mul(d, d);
    return X(_mm_add_ss(m, _mm_shuffle_ps(m, m, 0x55)));
}
static inline V norm(V a) { return scl(a, rsqrtf(dot3(a, a))); }
static inline V cross(V a, V b)
{
    const V t = nmsv(_mm_shuffle_ps(a, a, 0xC9), b, mul(a, _mm_shuffle_ps(b, b, 0xC9)));
    return _mm_shuffle_ps(t, t, 0xC9);
}
static inline V left(V d) { return vec(-Y(d), X(d), 0.0f); }                      /* 90 degrees to the left on the ground */
static inline float lerpf(float a, float b, float t) { return madf(t, b - a, a); }
static inline int floori(float x) { const int i = (int)x; return i - (x < (float)i); }

typedef struct { V x, y, z, p; } M4;                                             /* axes and position as rows */
static inline V xform(const M4* m, V p)
{
    return add(madv(m->z, _mm_shuffle_ps(p, p, 0xAA), madv(m->y, _mm_shuffle_ps(p, p, 0x55), mul(m->x, _mm_shuffle_ps(p, p, 0x00)))), m->p);
}

/* the game's own polynomials (its SIMD math library) */
static float atan2p(float y, float x)
{
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float q = x != 0.0f ? divf(y, x) : (y < 0.0f ? -1e30f : 1e30f), base = 0.0f;
    if (q > 1.0f) { q = -rcpf(q); base = HPI_F; }
    else if (q < -1.0f) { q = -rcpf(q); base = -HPI_F; }
    const float s = q * q, s4 = (s * s) * (s * s);
    const float hi = madf(madf(madf(madf(s, 0.00286622578f, -0.0161657371f), s, 0.0429096147f), s, -0.0752896369f), s, 0.106562637f);
    float a = madf(hi, s4 * q, madf(madf(madf(s, -0.142088994f, 0.199935511f), s, -0.333331466f), s * q, q + base));
    if (x < 0.0f) a += y < 0.0f ? -PI_F : PI_F;
    return a;
}
static float acosp(float c)
{
    c = maxf(-1.0f, minf(c, 1.0f));
    const float t = fabsf(c), s = sqrt0(1.0f - t), t2 = t * t;
    const float p = madf(madf(madf(madf(t, -0.0012624911f, 0.0066700899f), t, -0.0170881264f), t, 0.0308918804f), t2 * t2,
                         madf(madf(madf(t, -0.0501743034f, 0.0889789909f), t, -0.214598805f), t, 1.57079625f));
    return c < 0.0f ? nmsf(s, p, PI_F) : s * p;
}
static float wrapa(float a)                                                       /* an angle into [-pi, pi] */
{
    if (!(fabsf(a) > PI_F)) return a;
    const float m = 6.28318501f;
    float r = a + PI_F;
    const float q = divf(r, m);
    r = fabsf(q) < 1048576.0f ? nmsf((float)(int)q, m, r) : 0.0f;
    if (r < 0.0f) r += m;
    return r - PI_F;
}

/* ---- the data ------------------------------------------------------------------------------------ */
typedef struct { int32_t grp, lane, sub; } Ref;                                   /* a traffic lane: group, lane record, which one across it */
static inline int ref_eq(const Ref* a, const Ref* b) { return a->grp == b->grp && a->lane == b->lane && a->sub == b->sub; }
static inline void ref_none(Ref* r) { r->grp = r->lane = r->sub = -1; }

#define TURN_PTS 16
#define PATH_PTS 6

enum { ST_OFF = -1, ST_FIND = 2, ST_LANE = 3, ST_TURN = 4, ST_SHIFT = 5 };
enum { GO_LEFT = 1, GO_AHEAD = 2, GO_RIGHT = 4 };                                 /* 1 from the innermost lane, 4 from the outermost */

/* A car: the game's 1040-byte record in host byte order */
typedef struct Car {
    M4 m, inv;                          /*    0 where he is; 64 its inverse */
    V pos, nose, tail, track;           /*  128; 144 front; 160 back; 176 the point that follows the path */
    V hitch, axle, pivot, vel;          /*  192, 208: in the car; 224: in the world; 240 */
    V box[4];                           /*  256 his outline for the others (in the car), bent along his path */
    V out_pos; M4 out_m;                /*  320, 336: the pose one frame on */
    int32_t state, since;               /*  400 */
    Ref at; float u, v;                 /*  408 his lane; 420 how far along (in points), across (0..1) */
    Ref from; int32_t r440[2];          /*  428 in a turn: the lane he came from */
    int32_t turn_n, r452[3]; V turn[TURN_PTS];        /* 448 the turn's path */
    int32_t path_n, r724[3]; V path[PATH_PTS];        /* 720 the way ahead */
    float along, speed, steer;          /*  832 (in points of the path he is on) */
    int32_t t_stop, t_shift, light_n, blink; uint32_t flags;   /* 844 .. 860 */
    int32_t t_honk, r868, kind;         /*  864 */
    float vmax, acc_max, brake_max, steer_max, over;   /* 876 .. 892: over = from the path point to the bumper */
    float r896, gap, acc, brake;        /*  896 .. 908 */
    float react, v_turn, v_mul, r924;   /*  912 .. */
    V boxc, boxh;                       /*  928 the box: centre, 944 half sizes (w: its radius) */
    uint32_t b960; int32_t driver, r968[6];
    float v_free; int32_t turn_want; float v_goal;     /* 992 .. */
    Ref next; int32_t next_turn, shift_turn, shift_sub, old_sub, r1032[2];   /* 1004, 1016 .. */
} Car;
_Static_assert(sizeof(Car) == 1040, "car");
_Static_assert(offsetof(Car, state) == 400 && offsetof(Car, path_n) == 720 && offsetof(Car, along) == 832 && offsetof(Car, flags) == 860
            && offsetof(Car, boxc) == 928 && offsetof(Car, v_free) == 992 && offsetof(Car, next) == 1004, "car");
static inline float car_len(const Car* c) { return X(c->boxh); }
static inline float car_wid(const Car* c) { return Y(c->boxh); }
static inline float car_rad(const Car* c) { return W(c->boxh); }

typedef struct { int32_t grp, r4, state, since, count, r20[3]; } Light;           /* 32 bytes, host byte order */
typedef struct { V pos, vel; } Obj;                                               /* pos.w = its radius */

typedef const uint8_t* Lane;            /* 272-byte lane record in a group (big-endian, read only) */
typedef const uint8_t* Junc;            /* 240-byte junction record */
typedef const uint8_t* Arm;             /* a junction's arm: lane, light, u8 direction, angle (32 bytes) */

typedef struct { const uint8_t* p; uint32_t size; int32_t nl, nj; uint32_t lo, jo; int32_t light; } Grp;   /* light: its first, -1 none */
typedef struct { int obj, i, in, out; } Item;                                     /* car i or object i; how many go before / after */

typedef struct Job {
    int32_t now; float dt;
    int ngrp, nlink, nobj, ncar, nlight;
    Grp grp[16];                        /* [15]: the group that is not there */
    const uint8_t* link;
    Car* car; Light* light;
    Obj obj[MAXOBJ];
    Item it[MAXOBJ]; int nit;
    uint32_t before[MAXOBJ][5], reach[MAXOBJ][5];    /* bit sets: i directly / at all before j */
    int order[MAXOBJ], norder;
    uint32_t rnd, rnd_tab[32], rnd_last; int rnd_on;
} Job;

static const uint8_t s_none[512] __attribute__((aligned(16)));       /* a lane or junction that is not there */

static inline const Grp* grp_of(const Job* j, int32_t g) { return &j->grp[(uint32_t)g < (uint32_t)j->ngrp ? g : 15]; }
static inline Lane lane_of(const Grp* g, int32_t i) { return (uint32_t)i < (uint32_t)g->nl ? g->p + g->lo + 272u * (uint32_t)i : s_none; }
static inline Junc junc_of(const Grp* g, int32_t i) { return (uint32_t)i < (uint32_t)g->nj ? g->p + g->jo + 240u * (uint32_t)i : s_none; }
static inline int lane_idx(const Grp* g, Lane l) { return l == s_none ? -1 : (int)((uint32_t)(l - (g->p + g->lo)) / 272u); }

static inline int   ln_pts(Lane l) { return S32(l + 24); }
static inline int   ln_fwd(Lane l) { return S32(l + 200); }       /* lanes with the points' direction */
static inline int   ln_rev(Lane l) { return S32(l + 204); }       /* and against it */
static inline float ln_speed(Lane l) { return RF(l + 208); }
static inline int   ln_open(Lane l) { return l[8] != 0; }

static Lane ref_lane(const Job* j, const Ref* r) { return lane_of(grp_of(j, r->grp), r->lane); }
/* the junction at the end of a lane, in its direction */
static Junc lane_end(const Grp* g, Lane l, int sub) { return junc_of(g, S32(l + (ln_fwd(l) > sub ? 240 : 252))); }
static Junc ref_junc(const Job* j, const Ref* r) { const Grp* g = grp_of(j, r->grp); return lane_end(g, lane_of(g, r->lane), r->sub); }
static int jn_grp(const Job* j, Junc n)                            /* the group a junction record lies in */
{
    for (int i = 0; i < j->ngrp; i++) if (n >= j->grp[i].p && n < j->grp[i].p + j->grp[i].size) return i;
    return 15;
}

/* is all a group's lanes and junctions point to inside the group? (everything below reads it unasked) */
static int grp_sound(const Grp* g)
{
#define IN(rec, off, bytes) ((uint64_t)((rec) - g->p) + (off) + (uint64_t)(bytes) <= g->size)
    for (int i = 0; i < g->nl; i++) {
        const Lane l = lane_of(g, i);
        const int n = ln_pts(l);
        if (n <= 0) continue;                           /* no points: nothing of it is read */
        if ((uint32_t)n > g->size / 16 || !IN(l + 16, R32(l + 28), 16 * n)) return 0;
        for (int k = 212; k < 240; k += 4)              /* directions, two edge lines, the way along each, their normals */
            if (!IN(l, R32(l + k), k == 224 || k == 228 ? 4 * n : k >= 232 ? 16 * (n - 1) : 16 * n)) return 0;
    }
    for (int i = 0; i < g->nj; i++) {
        const Junc n = junc_of(g, i);
        const int k = S32(n + 224);                     /* the arms */
        if (k > 0 && ((uint32_t)k > g->size / 32 || !IN(n, R32(n + 228), 32 * k))) return 0;
    }
#undef IN
    return 1;
}

/* ---- a lane: across (0..1 between its edge lines), along (by its points) ------------------------- */
static float ln_total(Lane l) { const float e = RF(l + 192); return madf((float)(ln_fwd(l) + ln_rev(l)), RF(l + 196), e + e); }
static float ln_centre(Lane l, int sub)
{
    const float c = ((float)sub + 0.5f) * RF(l + 196), e = RF(l + 192);
    return ln_fwd(l) > sub ? c : c + (e + e);
}
static float ln_across(Lane l, int sub) { return divf(ln_centre(l, sub), ln_total(l)); }
/* 0 a lane with the points' direction, 1 against it, -1 neither */
static int ln_dir(Lane l, int sub)
{
    if (sub < 0) return -1;
    const int f = ln_fwd(l);
    return f > sub ? 0 : ln_rev(l) + f > sub ? 1 : -1;
}
/* the neighbour of `sub` in the same direction: d = -1 inwards, 1 outwards; -1 = none */
static int ln_side(Lane l, int sub, int d)
{
    const int f = ln_fwd(l);
    if (f > sub) { const int s = sub - d; return s > -1 && f > s ? s : -1; }
    const int s = sub + d;
    return f > s ? -1 : ln_rev(l) + f > s ? s : -1;
}
static inline int clampi(int i, int m) { return i < 0 ? 0 : i > m ? m : i; }
/* distance from the lane's first point to `u` points along it, `v` across */
static float ln_dist(Lane l, float u, float v)
{
    const int i = (int)u, m = ln_pts(l) - 1;
    if (m < 0) return 0.0f;
    const float f = u - (float)i;
    const uint8_t *a = l + R32(l + 224), *b = l + R32(l + 228);
    const int i0 = 4 * clampi(i, m), i1 = 4 * clampi(i + 1, m);
    return lerpf(lerpf(RF(a + i0), RF(a + i1), f), lerpf(RF(b + i0), RF(b + i1), f), v);
}
static float ln_length(Lane l, float v)
{
    const int m = ln_pts(l) - 1;
    if (m < 0) return 0.0f;
    return lerpf(RF(l + R32(l + 224) + 4 * m), RF(l + R32(l + 228) + 4 * m), v);
}
static float ln_at(Lane l, float d, float v)                       /* the inverse of ln_dist */
{
    const float s = 0.0f > d ? 0.0f : minf(d, ln_length(l, v));
    const uint8_t *a = l + R32(l + 224), *b = l + R32(l + 228);
    float prev = 0.0f;
    for (int i = 1, n = ln_pts(l); i < n; i++) {
        const float cur = lerpf(RF(a + 4 * i), RF(b + 4 * i), v);
        if (!(s > cur) && !(prev > s)) return (float)(i - 1) + (cur != prev ? divf(s - prev, cur - prev) : 0.0f);
        prev = cur;
    }
    return 0.0f;
}
static float ln_stop(Lane l, int end, float v) { return lerpf(RF(l + 12 * end + 244), RF(l + 12 * end + 248), v); }   /* the stop line */
/* what is left to the stop line */
static float ln_left(Lane l, float u, int sub)
{
    const float v = ln_across(l, sub), d = ln_dist(l, u, v);
    const int f = ln_fwd(l) > sub;
    const float e = ln_dist(l, ln_stop(l, f ? 0 : 1, v), v), r = f ? d - e : e - d;
    return 0.0f > r ? 0.0f : r;
}
static V ln_point(Lane l, float u, float v)
{
    const uint8_t *a = l + R32(l + 216), *b = l + R32(l + 220);
    const int i = (int)u, m = ln_pts(l) - 1;
    if (m < 0) return _mm_setzero_ps();
    const float f = u - (float)i;
    const int i0 = 16 * clampi(i, m), i1 = 16 * clampi(i + 1, m);
    const V p0 = mad(RQ(a + i0), 1.0f - v, scl(RQ(b + i0), v)), p1 = mad(RQ(a + i1), 1.0f - v, scl(RQ(b + i1), v));
    return mad(p0, 1.0f - f, scl(p1, f));
}
static V ln_point_d(Lane l, float d, int sub) { const float v = ln_across(l, sub); return ln_point(l, ln_at(l, d, v), v); }
/* where a point lies on a lane: along and across */
static void ln_locate(Lane l, V p, float* u, float* v)
{
    const int n = ln_pts(l);
    const uint8_t* c = l + 16 + R32(l + 28);
    int at = -1;
    float best = MAXF;
    for (int i = 0; i < n; i++) { const float d = dist2d2(p, RQ(c + 16 * i)); if (best > d) { best = d; at = i; } }
    if (n < 2 || at < 0) { *u = 0.0f; *v = 0.0f; return; }
    const uint8_t *dir = l + R32(l + 212), *a = l + R32(l + 216), *b = l + R32(l + 220);
    int k = at;
    if (at == n - 1) k = n - 2;
    else if (at > 0 && 0.0f > dot3(sub(p, RQ(a + 16 * at)), RQ(dir + 16 * at))) k = at - 1;
    const V pa = sub(p, RQ(a + 16 * k)), pb = sub(p, RQ(b + 16 * (k + 1)));
    const float d0 = dot3(pa, RQ(dir + 16 * k)), d1 = -dot3(pb, RQ(dir + 16 * (k + 1)));
    const float e0 = dot3(pa, RQ(l + R32(l + 232) + 16 * k)), e1 = dot3(pb, RQ(l + R32(l + 236) + 16 * k));
    *u = 0.0f > d0 ? (float)k : 0.0f > d1 ? (float)(k + 1) : (float)k + (d0 + d1 != 0.0f ? divf(d0, d0 + d1) : 0.0f);
    *v = 0.0f > e0 ? 0.0f : 0.0f > e1 ? 1.0f : e0 + e1 != 0.0f ? divf(e0, e0 + e1) : 0.0f;
}

/* ---- a path (n points) --------------------------------------------------------------------------- */
static inline float seglen(V a, V b) { return sqrt0(dist2d2(a, b)); }
static inline V unit_or(V d, V none) { const float l = dot3(d, d); return l > 1.0e-30f ? scl(d, rsqrtf(l)) : none; }
/* `d` further along from `u` */
static float path_go(const V* p, int n, float u, float d)
{
    if (d == 0.0f) return u;
    int i = floori(u);
    float f = u - (float)i;
    if (d > 0.0f) {
        if (i < 0) { i = 0; f = 0.0f; }
        for (; n - 1 > i; i++, f = 0.0f) {
            const float len = seglen(p[i], p[i + 1]), t = len > 0.0f ? madf(rcpf(len), d, f) : MAXF;
            if (1.0f > t) return t + (float)i;
            d -= (1.0f - f) * len;
        }
        return (float)(n - 1);
    }
    if (i >= n - 1) { i = n - 2; f = 1.0f; }
    for (; i > -1; i--, f = 1.0f) {
        const float len = seglen(p[i], p[i + 1]), t = len > 0.0f ? madf(rcpf(len), d, f) : -MAXF;
        if (!(0.0f > t)) return t + (float)i;
        d -= f * len;                                              /* as the game has it: further back it never gets */
    }
    return 0.0f;
}
static V path_at(const V* p, int n, float u, V* dir)
{
    int i = floori(u);
    float f = u - (float)i;
    if (i >= n - 1) { i = n - 2; f = 1.0f; }
    if (i < 0) { i = 0; f = 0.0f; }
    const V a = p[i], d = sub(p[i + 1], a);
    if (dir) *dir = unit_or(d, vec(1.0f, 0.0f, 0.0f));
    return mad(d, f, a);
}
/* the way between two places on a path */
static float path_between(const V* p, int n, float u0, float u1)
{
    int i0 = floori(u0), i1 = floori(u1);
    float f0 = u0 - (float)i0, f1 = u1 - (float)i1;
    if (i0 == i1) return 0.0f;                                     /* as the game has it: on one piece it counts nothing */
    if (i0 > i1) { const int t = i0; i0 = i1; i1 = t; const float g = f0; f0 = f1; f1 = g; }
    if (i1 >= n - 1) { i1 = n - 2; f1 = 1.0f; }
    float s = 0.0f;
    for (int i = i0 < 0 ? 0 : i0; i <= i1; i++) {
        const float len = seglen(p[i], p[i + 1]);
        s = i == i0 ? madf(len, 1.0f - f0, s) : i == i1 ? madf(len, f1, s) : s + len;
    }
    return s;
}
/* the nearest place on a path, on the ground */
static float path_near(const V* p, int n, V q, V* at, V* dir)
{
    float best = MAXF, u = -1.0f;
    V bp = _mm_setzero_ps(), bd = bp;
    for (int i = 1; i < n; i++) {
        const V a = p[i - 1], d = sub(p[i], a), r = sub(q, a);
        const float l = X(d) * X(d) + Y(d) * Y(d);
        const float t = 1.0e-4f > l ? 0.0f : maxf(0.0f, minf(rcpf(l) * (X(r) * X(d) + Y(r) * Y(d)), 1.0f));
        const V c = mad(z0(d), t, a);
        const float e = dist2d2(q, c);
        if (best > e) { best = e; bp = c; bd = d; u = t + (float)(i - 1); }
    }
    if (at) *at = bp;
    if (dir) *dir = unit_or(bd, _mm_setzero_ps());
    return u;
}
/* where two lines cross on the ground: t along p, u along q; 0 = they do not (t, u stay) */
static int line_x(V p0, V p1, V q0, V q1, float* t, float* u)
{
    const V d = sub(p1, p0), e = sub(q1, q0), r = sub(q0, p0);
    const float dx = X(d), dy = Y(d), ex = X(e), ey = Y(e);
    const float a = X(r) * dy - Y(r) * dx, b = a - ((X(q1) - X(p0)) * dy - (Y(q1) - Y(p0)) * dx);
    if (1.0e-4f > fabsf(b)) return 0;
    const float c = Y(r) * ex - X(r) * ey, g = c - ((X(p1) - X(q0)) * ey - (Y(p1) - Y(q0)) * ex);
    *u = rcpf(b) * a;
    *t = g != 0.0f ? rcpf(g) * c : c == 0.0f ? 0.0f : MAXF;
    return 1;
}
static int seg_x(V p0, V p1, V q0, V q1, float* t, float* u)
{
    return line_x(p0, p1, q0, q1, t, u) && !(0.0f > *t) && !(*t > 1.0f) && !(0.0f > *u) && !(*u > 1.0f);
}
static int paths_x(const Car* a, const Car* b, float* ua, float* ub)              /* the first place a's turn meets b's, b from its end */
{
    for (int i = 1; i < a->turn_n; i++)
        for (int k = b->turn_n - 1; k > 0; k--) {
            float t, u;
            if (seg_x(a->turn[i - 1], a->turn[i], b->turn[k - 1], b->turn[k], &t, &u)) {
                *ua = t + (float)(i - 1); *ub = u + (float)(k - 1);
                return 1;
            }
        }
    return 0;
}
static inline const V* car_path(const Car* c, int* n)
{
    if (c->state == ST_TURN) { *n = c->turn_n; return c->turn; }
    *n = c->path_n; return c->path;
}

/* ---- junctions ----------------------------------------------------------------------------------- */
static inline int   jn_kind(Junc n) { return S32(n + 192); }       /* 1 open, 2 stop sign, 3 lights, 4 the link to another group */
static inline int   jn_arms(Junc n) { return S32(n + 224); }
static inline Arm   jn_arm(Junc n, int i) { return n + R32(n + 228) + 32u * (uint32_t)i; }
static inline float arm_ang(Arm a) { return RF(a + 12); }
static int jn_find(Junc n, int lane) { for (int i = 0, k = jn_arms(n); i < k; i++) if (S32(jn_arm(n, i)) == lane) return i; return -1; }
static Light* arm_light(const Job* j, const Grp* g, Arm a)
{
    const uint32_t i = (uint32_t)g->light + R32(a + 4);
    return g->light >= 0 && i < (uint32_t)j->nlight ? &j->light[i] : NULL;
}
/* how often the light of a junction's first arm has changed (-1: it has no lights) */
static int jn_light_n(const Job* j, Junc n)
{
    if (jn_kind(n) != 3 || jn_arms(n) < 1) return -1;
    const Light* t = arm_light(j, &j->grp[jn_grp(j, n)], jn_arm(n, 0));
    return t ? t->count : -1;
}
static Junc car_junc(const Job* j, const Car* c) { return ref_junc(j, c->state == ST_TURN ? &c->from : &c->at); }

/* lanes counted from the outer edge (right, ahead) or from the middle (left), in their own direction, and back */
static int from_edge(Lane l, int s) { const int f = ln_fwd(l); return f > s ? s : f + ln_rev(l) - s - 1; }
static int from_middle(Lane l, int s) { const int f = ln_fwd(l); return f > s ? f - s - 1 : s - f; }
static int at_edge(Lane l, int x, int back) { return back ? ln_rev(l) + ln_fwd(l) - x - 1 : x; }
static int at_middle(Lane l, int x, int back) { return back ? ln_fwd(l) + x : ln_fwd(l) - x - 1; }
static inline int ln_takes(Lane l, int kind, int back) { return (R32(l + 264 + 4 * back) >> (kind & 31)) & 1; }

/* may a car of `kind` in lane `l`, `s` across, leave the junction to side `dir`? `out`: the lane he gets into */
static int jn_exit(const Job* j, Junc n, int kind, Lane l, int s, int dir, Ref* out)
{
    if (out) ref_none(out);
    const int gi = jn_grp(j, n), li = lane_idx(&j->grp[gi], l);
    const Grp* g = &j->grp[gi];
    if (jn_kind(n) == 4) {                                         /* the link: only straight on */
        if (dir != GO_AHEAD) return 0;
        const int ni = (int)((uint32_t)(n - (g->p + g->jo)) / 240u);
        for (int i = 0; i < 2 * j->nlink; i++) {
            const uint8_t* e = j->link + 32 * (i >> 1);
            const uint8_t *a = e + 12 * (i & 1), *o = e + 12 - 12 * (i & 1);
            if (S32(a) != gi || S32(a + 4) != ni || S32(a + 8) != li) continue;
            const Grp* g2 = grp_of(j, S32(o));
            const int l2i = S32(o + 8);
            const Lane l2 = lane_of(g2, l2i);
            const Junc n2 = junc_of(g2, S32(o + 4));
            const int k = jn_find(n2, l2i), back = k < 0 ? 0 : (jn_arm(n2, k)[8] ^ 1) & 1;
            if (!ln_open(l2) || k < 0 || !ln_takes(l2, kind, back)) return 0;
            if (out) { out->grp = S32(o); out->lane = l2i; out->sub = at_edge(l2, from_edge(l, s), back); }
            return 1;
        }
        return 0;
    }
    const int arms = jn_arms(n), me = jn_find(n, li);
    if (me < 0 || arms < 1) return 0;
    const float ang = arm_ang(jn_arm(n, me));
    Arm cand[2] = { NULL, NULL };
    if (dir == GO_AHEAD) {
        for (int k = 1; k < 3; k++) {
            const int i = (me + k) % arms;
            if (i == me) break;
            const float a = fabsf(wrapa(arm_ang(jn_arm(n, i)) - ang));
            if (3.76991057f > a && a > 2.51327372f) { cand[0] = jn_arm(n, i); break; }
        }
    } else if (dir == GO_RIGHT) {
        const int i = (me + arms - 1) % arms;
        if (i != me && !(fabsf(wrapa(arm_ang(jn_arm(n, i)) - ang)) > 2.51327372f)) cand[0] = jn_arm(n, i);
    } else if (dir == GO_LEFT) {
        for (int k = 0; k < 2; k++) {
            const int i = (me + 1 + k) % arms;
            if (i == me) break;
            const float a = fabsf(wrapa(arm_ang(jn_arm(n, i)) - ang));
            if (a > 0.942477643f && 2.51327372f > a) cand[k] = jn_arm(n, i);
        }
    }
    for (int k = 0; k < 2; k++) {
        if (!cand[k]) continue;
        const int l2i = S32(cand[k]), back = (cand[k][8] ^ 1) & 1;
        const Lane l2 = lane_of(g, l2i);
        if (!ln_takes(l2, kind, back) || !ln_open(l2) || !R32(l2 + 200 + 4 * back)) continue;
        if (out) {
            out->grp = gi; out->lane = l2i;
            out->sub = dir == GO_LEFT ? at_middle(l2, from_middle(l, s), back) : at_edge(l2, from_edge(l, s), back);
        }
        return 1;
    }
    return 0;
}
/* the ways out of this lane: GO_* bits (left only from the innermost lane, right only from the outermost) */
static int jn_ways(const Job* j, const Grp* g, Lane l, int kind, int s)
{
    const Junc n = lane_end(g, l, s);
    int w = 0;
    if (ln_side(l, s, -1) == -1 && jn_exit(j, n, kind, l, s, GO_LEFT, NULL)) w = GO_LEFT;
    if (jn_exit(j, n, kind, l, s, GO_AHEAD, NULL)) w |= GO_AHEAD;
    if (ln_side(l, s, 1) == -1 && jn_exit(j, n, kind, l, s, GO_RIGHT, NULL)) w |= GO_RIGHT;
    return w;
}
/* nobody is left inside from before the lights last changed */
static int jn_clear(const Job* j, Junc n)
{
    const int c = jn_light_n(j, n);
    for (int i = 0; i < j->ncar; i++) {
        const Car* o = &j->car[i];
        if (o->state == ST_TURN && car_junc(j, o) == n && c > o->light_n) return 0;
    }
    return 1;
}
/* may this car drive into the junction now? */
static int jn_may_go(const Job* j, Junc n, const Car* c)
{
    const int kind = jn_kind(n);
    if (kind == 1 || kind == 4) return 1;
    if (kind == 2) {                                               /* stop sign: who stopped first goes first */
        if (c->t_stop == NEVER) return 0;
        const Car* first = c;
        int t = c->t_stop;
        for (int i = 0; i < j->ncar; i++) {
            const Car* o = &j->car[i];
            if (o == c || o->t_stop == NEVER || !(t > o->t_stop) || car_junc(j, o) != n) continue;
            first = o; t = o->t_stop;
        }
        return first == c;
    }
    if (kind != 3) return 0;
    const Grp* g = &j->grp[jn_grp(j, n)];
    const int a = jn_find(n, c->at.lane);
    const Light* t = a < 0 ? NULL : arm_light(j, g, jn_arm(n, a));
    if (!t) return 0;
    if (t->state == 1) {                                           /* yellow: only if he still gets through in time */
        const float to = ln_left(lane_of(g, c->at.lane), c->u, c->at.sub);
        const int end = (int)(RF(n + 236) * 1440.0f + 0.5f) + t->since;
        const float v = (c->speed + c->v_goal) * 0.5f;
        if (!((float)(end - j->now) * TICK > (v > 0.0f ? to / v : MAXF) + c->react)) return 0;
        return jn_clear(j, n);
    }
    return t->state == 2 ? jn_clear(j, n) : 0;
}
static void light_set(const Job* j, Light* t, int state)
{
    if (t->state == state) return;
    t->state = state; t->since = j->now;
    if (state == 0 || state == 2) t->count++;
}
/* the lights of a junction: two opposite arms go, then the other two */
static void lights(const Job* j, const Grp* g, Junc n)
{
    const int arms = jn_arms(n);
    if (jn_kind(n) != 3 || arms < 1 || g->light < 0) return;
    int slot[4] = { S32(jn_arm(n, 0) + 4), -1, -1, -1 }, sum = slot[0], used = 0, side = 1;
    const float ahead = wrapa(arm_ang(jn_arm(n, 0)) + PI_F);
    for (int i = 1; i < arms; i++) {
        const int t = S32(jn_arm(n, i) + 4);
        sum += t;
        if (0.785398126f > fabsf(wrapa(arm_ang(jn_arm(n, i)) - ahead))) { slot[2] = t; used += 2; }
        else { if (side < 4) slot[side] = t; used += side; side += 2; }
    }
    const int nl = S32(g->p + 24);
    if (nl > arms) {                                               /* an arm has a light but no lane here: the one left over */
        const int all = nl == 4 ? 6 : 3, k = all - used;
        if (k >= 0 && k < 4) slot[k] = all - sum;
    }
    const float t = (float)j->now * TICK, green = RF(n + 232), cyc = green + RF(n + 236);
    const int ci = abs((int)cyc), phase = cyc != 0.0f ? floori(t / cyc) & 1 : 0;
    const float in = (float)(ci ? floori(t) % ci : floori(t));
    for (int s = 0; s < 4; s++) {
        if (slot[s] < 0 || slot[s] >= j->nlight - g->light) continue;
        const int i = slot[s] + g->light;
        light_set(j, &j->light[i], (s & 1) != phase ? 0 : in > green ? 1 : 2);
    }
}

/* ---- one car's thinking -------------------------------------------------------------------------- */
static uint32_t lcg(uint32_t x) { return x * 0x19660Du + 0x3C6EF35Fu; }
static uint32_t rnd(Job* j)                                        /* the game's shuffled LCG, seeded with the time */
{
    if (!j->rnd_on) {
        j->rnd_on = 1;
        for (int i = 0; i < 8; i++) j->rnd = lcg(j->rnd);
        for (int i = 0; i < 32; i++) j->rnd_tab[i] = j->rnd = lcg(j->rnd);
        j->rnd_last = j->rnd;
    }
    const uint32_t k = j->rnd_last & 31, r = j->rnd_tab[k];
    j->rnd_last = r;
    j->rnd_tab[k] = j->rnd = lcg(j->rnd);
    return r & 0x3FFFFFFFu;
}
/* the way he takes at the next junction, and the lane to change to before it (0 = none) */
static void set_next(const Job* j, Car* c, int dir, int shift)
{
    const Grp* g = grp_of(j, c->at.grp);
    const Lane l = lane_of(g, c->at.lane);
    if (!dir) { c->next_turn = 0; ref_none(&c->next); }
    else if (jn_exit(j, lane_end(g, l, c->at.sub), c->kind, l, c->at.sub, dir, &c->next)) c->next_turn = dir;
    c->shift_sub = shift == GO_LEFT ? ln_side(l, c->at.sub, -1) : shift == GO_RIGHT ? ln_side(l, c->at.sub, 1) : -1;
    c->shift_turn = c->shift_sub > -1 ? shift : 0;
}
static void pick_turn(Job* j, Car* c)                              /* which way at the next junction, how fast till then */
{
    const Grp* g = grp_of(j, c->at.grp);
    const Lane l = lane_of(g, c->at.lane);
    const int ways = jn_ways(j, g, l, c->kind, c->at.sub), dr = c->driver;
    if (!c->turn_want) {
        if (dr == 0) {                                             /* any way there is */
            int w[3], k = 0;
            for (int b = 1; b < 8; b <<= 1) if (ways & b) w[k++] = b;
            if (k) c->turn_want = w[rnd(j) % (uint32_t)k];
        } else if (dr == 4) c->turn_want = GO_RIGHT;
    }
    float f = 1.0f;
    if (dr == 1) f = 1.5f;
    else if (dr == 4) f = ln_side(l, c->at.sub, 1) == -1 && ln_left(l, c->u, c->at.sub) > 1000.0f ? 0.199999988f : 0.599999964f;
    if ((uint32_t)dr <= 4) c->v_free = ln_speed(l) * (c->v_mul * f);
    const int want = c->turn_want;
    if (!ways) { c->turn_want = 0; set_next(j, c, 0, 0); }
    else if (ways & want) set_next(j, c, want, want & (GO_LEFT | GO_RIGHT));
    else if (want == GO_AHEAD) set_next(j, c, ways & GO_LEFT ? GO_LEFT : GO_RIGHT, ways & GO_LEFT ? GO_RIGHT : GO_LEFT);
    else if (want == GO_RIGHT) set_next(j, c, ways & GO_AHEAD ? GO_AHEAD : GO_LEFT, GO_RIGHT);
    else if (want == GO_LEFT)  set_next(j, c, ways & GO_AHEAD ? GO_AHEAD : GO_RIGHT, GO_LEFT);
}
/* the path through the junction: straight, or an arc that touches both lanes. (Into a road with fewer lanes than his the game
 * may name a lane that is not there, and takes its stop line from the words behind the two it has; here it is the second.) */
static void lay_turn(const Job* j, Car* c)
{
    c->turn_n = 0;
    if (c->next.grp == -1) return;
    const Lane a = ref_lane(j, &c->at), b = ref_lane(j, &c->next);
    if (ln_pts(a) < 1 || ln_pts(b) < 1) return;
    const int da = ln_dir(a, c->at.sub), db = ln_dir(b, c->next.sub);
    const float va = ln_across(a, c->at.sub), vb = ln_across(b, c->next.sub);
    const float sa = ln_dist(a, ln_stop(a, da == 1, va), va), sb = ln_dist(b, ln_stop(b, db != 1, vb), vb);
    const uint8_t *na = a + R32(a + 212), *nb = b + R32(b + 212);
    const V p0 = ln_point_d(a, da == 0 ? sa + c->over : sa - c->over, c->at.sub);
    const V d0 = da == 0 ? neg(RQ(na)) : RQ(na + 16 * (ln_pts(a) - 1));
    const float in = (car_len(c) + car_len(c)) - c->over;
    const V p1 = ln_point_d(b, db == 0 ? sb - in : sb + in, c->next.sub);
    const V d1 = db == 0 ? neg(RQ(nb + 16 * (ln_pts(b) - 1))) : RQ(nb);
    float t, u;
    c->turn[c->turn_n++] = w0(p0);
    if (0.899999976f > dot3(d0, d1) && line_x(p0, add(p0, d0), p1, add(p1, d1), &t, &u)) {
        const V corner = mad(sub(add(p0, d0), p0), t, p0);
        const V q0 = mad(add(norm(sub(p1, p0)), d0), 0.5f, p0), q1 = mad(sub(norm(sub(p1, corner)), d0), 0.5f, corner);
        (void)line_x(p0, q0, corner, q1, &t, &u);
        const V o = mad(sub(q0, p0), t, p0);                       /* the arc's centre */
        V n0 = norm(left(d0)), n1 = norm(left(d1));
        if (!(0.0f > dot3(n0, d1))) { n0 = neg(n0); n1 = neg(n1); }
        (void)line_x(o, add(o, n0), p0, corner, &t, &u);
        const V r = sub(mad(sub(add(o, n0), o), t, o), o);
        const float rad = sqrt0(dot3(r, r));
        for (int i = 0; i < 14; i++) {
            const float f = (float)i * 0.0769230723f;
            c->turn[c->turn_n++] = w0(mad(norm(mad(n0, 1.0f - f, scl(n1, f))), rad, o));
        }
    }
    c->turn[c->turn_n++] = w0(p1);
}
/* the point `d` further along his way; f: how far through a lane change */
static V way_ahead(const Job* j, const Car* c, float d, float f)
{
    float from = c->along;
    if (c->state != ST_TURN) {
        const Lane l = ref_lane(j, &c->at);
        const int dir = ln_dir(l, c->at.sub);
        const float to = ln_left(l, c->u, c->at.sub);
        if (c->turn_n == 0 || to > d) {
            if (c->state == ST_LANE) {
                const float s = ln_dist(l, c->u, ln_across(l, c->at.sub));
                return ln_point_d(l, dir ? d + s : s - d, c->at.sub);
            }
            const float s = ln_dist(l, c->u, c->v);
            const float v = divf(lerpf(ln_centre(l, c->old_sub), ln_centre(l, c->at.sub), f), ln_total(l));
            return ln_point(l, ln_at(l, dir ? d + s : s - d, v), v);
        }
        d = (d - to) + c->over;                                    /* past the stop line: the turn */
        from = 0.0f;
    }
    return path_at(c->turn, c->turn_n, path_go(c->turn, c->turn_n, from, d), NULL);
}
static void lay_path(const Job* j, Car* c)
{
    c->path[0] = w0(zof(c->track, c->pos));
    c->path_n = 1;
    const float look = maxf(c->speed * c->brake, car_len(c) + car_len(c));
    for (int i = 1; i < PATH_PTS; i++) {
        const float f = (float)i * 0.199999988f;
        const V p = way_ahead(j, c, look * f, f), d = sub(c->path[c->path_n - 1], p);
        if (9.99999905e-09f > dot3(d, d)) break;
        c->path[c->path_n++] = w0(p);
    }
    if (c->path_n == 1) c->path[c->path_n++] = w0(add(c->path[0], c->m.x));
}
static void corners(const Car* c, const M4* m, V out[4])           /* his box on the ground, front first */
{
    const float x = X(c->boxc), y = Y(c->boxc), z = Z(c->boxc), hx = X(c->boxh), hy = Y(c->boxh);
    out[0] = xform(m, vec(x + hx, y - hy, z)); out[1] = xform(m, vec(x + hx, y + hy, z));
    out[2] = xform(m, vec(x - hx, y + hy, z)); out[3] = xform(m, vec(x - hx, y - hy, z));
}
static void lay_box(Car* c)                                        /* the outline the others see: his front, and where he will be */
{
    V k[4], d;
    corners(c, &c->m, k);
    const float u = path_near(c->path, c->path_n, c->nose, NULL, NULL);
    const V p = path_at(c->path, c->path_n, path_go(c->path, c->path_n, u, car_len(c) * 0.75f), &d);
    const V e = sub(k[0], k[1]);
    const float half = (sqrt0(dot3(e, e)) * 0.699999988f) * 0.5f;
    const V n = norm(left(d));
    const V w[4] = { k[1], zof(mad(n, half, p), k[1]), zof(mad(n, -half, p), k[0]), k[0] };
    for (int i = 0; i < 4; i++) c->box[i] = xform(&c->inv, w[i]);
}
static void set_steer(Car* c)
{
    int n; const V* p = car_path(c, &n);
    const V t = xform(&c->inv, path_at(p, n, path_go(p, n, c->along, 500.0f), NULL));
    c->steer = clampf(wrapa(atan2p(Y(t), X(t))), c->steer_max);
}
static void locate(const Job* j, Car* c) { ln_locate(ref_lane(j, &c->at), c->track, &c->u, &c->v); }
static void set_state(Job* j, Car* c, int st)
{
    const int old = c->state;
    if (old == st) return;
    if (old == ST_TURN) { c->turn_want = 0; c->light_n = -1; c->blink = 0; }
    else if (old == ST_SHIFT) c->blink = 0;
    else if (old == ST_LANE && st != ST_TURN) c->t_stop = NEVER;
    c->along = 0.0f; c->state = st; c->since = j->now;
    if (st == ST_TURN) {
        c->from = c->at; c->at = c->next; ref_none(&c->next);
        locate(j, c);
        c->light_n = jn_light_n(j, car_junc(j, c));
    } else if (st == ST_SHIFT) {
        c->old_sub = c->at.sub; c->at.sub = c->shift_sub;
        locate(j, c);
        lay_path(j, c); lay_turn(j, c);
        c->blink = c->shift_turn;
    } else if (st == ST_LANE) {
        pick_turn(j, c); lay_turn(j, c);
        c->t_stop = NEVER; c->t_shift = j->now;
    }
}
/* is there no room in the lane he wants to change to? */
static int shift_blocked(const Job* j, Car* c)
{
    const Lane l = ref_lane(j, &c->at);
    const float back = ln_speed(l), v = ln_across(l, c->shift_sub), d = ln_dist(l, c->u, v);
    const float len = ln_length(l, v), sg = ln_dir(l, c->at.sub) == 1 ? -back : back;
    const float a = maxf(0.0f, minf(d + sg, len)), b = maxf(0.0f, minf(d - sg, len)) - a;
    V* p = c->path;
    for (int i = 0; i < PATH_PTS; i++) p[i] = w0(ln_point_d(l, b * ((float)i * 0.199999988f) + a, c->shift_sub));
    c->path_n = PATH_PTS;
    const float u = path_near(p, PATH_PTS, c->track, NULL, NULL);
    V lo = p[0], hi = p[0];
    for (int i = 1; i < PATH_PTS; i++) { lo = _mm_min_ps(lo, p[i]); hi = _mm_max_ps(hi, p[i]); }
    const V mid = scl(add(lo, hi), 0.5f);
    float r2 = 0.0f;
    for (int i = 0; i < PATH_PTS; i++) r2 = maxf(r2, dist2d2(p[i], mid));
    const float reach = (sqrt0(r2) + (car_rad(c) + car_rad(c))) - c->over;
    for (int i = 0; i < j->ncar; i++) {
        const Car* o = &j->car[i];
        if (o == c || o->state == ST_OFF) continue;
        const float r = reach + car_rad(o);
        if (dist2d2(mid, o->pos) > r * r) continue;
        V at, dir;
        const float uo = path_near(p, PATH_PTS, o->pos, &at, &dir);
        const V q = xform(&o->inv, at);
        const float dx = maxf(0.0f, fabsf(X(q) - X(o->boxc)) - X(o->boxh)), dy = maxf(0.0f, fabsf(Y(q) - Y(o->boxc)) - Y(o->boxh));
        if (dy * dy + dx * dx > car_rad(c) * car_rad(c)) continue;
        const int k = floori(uo) + 1;
        if (PATH_PTS > k) { V d2; (void)path_at(p, PATH_PTS, (float)k, &d2); dir = scl(add(dir, d2), 0.5f); }
        V n = left(dir);
        if (0.0f > dot3(n, sub(o->pos, at))) n = neg(n);
        const float s = dot3(n, xform(&o->m, o->boxc)) - dot3(n, mad(n, car_wid(c), at));
        if (s > 0.0f && s > fabsf(dot3(n, o->m.x) * X(o->boxh)) + fabsf(dot3(n, o->m.y) * Y(o->boxh))) continue;   /* beside the lane */
        const float gap = path_between(p, PATH_PTS, u, uo) - X(o->boxc), need = c->over + car_len(o);
        if (need > fabsf(gap)) return 1;
        const float rel = dot3(dir, o->vel) - c->speed;
        if (!(fabsf(rel) > 50.0f)) continue;
        const float t = gap / rel;
        if (t > 0.0f && 1.0f > t - need / fabsf(rel)) return 1;
    }
    return 0;
}
static void car_think(Job* j, Car* c)
{
    c->flags &= 0x3FFFFFFFu;
    for (int old = ~c->state, guard = 0; old != c->state && guard < 16; guard++) {
        old = c->state;
        const Lane l = ref_lane(j, &c->at);
        if (old == ST_FIND) { locate(j, c); set_state(j, c, ST_LANE); }
        else if (old == ST_LANE) {
            const float to = ln_left(l, c->u, c->at.sub);
            if (3000.0f > to) c->blink = c->next_turn;
            if (c->t_stop == NEVER && c->over + 15.0f > to) c->t_stop = j->now;
            if (c->t_stop != NEVER && c->next.grp != -1 && jn_may_go(j, ref_junc(j, &c->at), c)) { set_state(j, c, ST_TURN); continue; }
            if (c->shift_sub > -1 && (float)(j->now - c->t_shift) * TICK > 2.0f && c->kind != 4) {
                c->t_shift = j->now;
                if (c->v_goal > 0.0f && !(car_rad(c) * 5.0f > to) && !shift_blocked(j, c)) set_state(j, c, ST_SHIFT);
            }
        } else if (old == ST_TURN) {
            if (!((float)(c->turn_n - 1) > path_go(c->turn, c->turn_n, c->along, 30.0f))) set_state(j, c, ST_LANE);
        } else if (old == ST_SHIFT) {                              /* across, or no way left: that was it */
            const float m = ln_centre(l, c->at.sub), h = RF(l + 196) * 0.0500000007f, w = ln_total(l);
            const int out = divf(m - h, w) > c->v || c->v > divf(m + h, w);
            if (!out || car_len(c) > ln_left(l, c->u, c->at.sub)) set_state(j, c, ST_LANE);
        }
    }
    if (c->state < ST_LANE || c->state > ST_SHIFT) return;
    if (c->state != ST_TURN) {
        if (c->state == ST_LANE && c->next.grp == -1) { pick_turn(j, c); lay_turn(j, c); }
        locate(j, c);
    }
    if (c->state != ST_SHIFT) lay_path(j, c);
    lay_box(c);
    int n; const V* p = car_path(c, &n);
    V here, there;
    c->along = path_near(p, n, c->track, NULL, &here);
    set_steer(c);
    /* the slower, the more his way bends in the next 10 m */
    (void)path_at(p, n, path_go(p, n, c->along, 1000.0f), &there);
    const float la = sqrt0(dot3(here, here)), lb = sqrt0(dot3(there, there));
    float bend = 1.0e-4f > la || 1.0e-4f > lb ? 0.0f : acosp(dot3(scl(here, rcpf(la)), scl(there, rcpf(lb))));
    bend = maxf(0.0f, minf(bend, HPI_F));
    c->v_goal = madf(c->v_free - c->v_turn, 1.0f - 0.636619747f * bend, c->v_turn);
}

/* ---- who goes first ------------------------------------------------------------------------------ */
static V item_pos(const Job* j, const Item* t) { return t->obj ? j->obj[t->i].pos : j->car[t->i].pos; }
static int is_ahead(const Job* j, const Car* c, const Item* t)     /* in front of the car's nose? */
{
    return dot3(c->m.x, item_pos(j, t)) - dot3(c->nose, c->m.x) > 0.0f;
}
/* the lanes a car is in: one, two while he changes */
static int car_refs(const Car* c, Ref r[2])
{
    r[0] = r[1] = c->at;
    r[1].sub = c->old_sub;
    return c->state == ST_SHIFT ? 2 : 1;
}
/* 1: b goes before a; -1: a before b; 0: they have nothing to do with each other */
static int compare(const Job* j, const Item* a, const Item* b)
{
    const Car *ca = a->obj ? NULL : &j->car[a->i], *cb = b->obj ? NULL : &j->car[b->i];
    if (!ca && !cb) return 0;
    if (dist2d2(item_pos(j, a), item_pos(j, b)) > 16000000.0f) return 0;
    if (!cb) return is_ahead(j, ca, b);
    if (!ca) return -is_ahead(j, cb, a);
    const int ta = ca->state == ST_TURN, tb = cb->state == ST_TURN;
    if (ca->state < ST_LANE || ca->state > ST_SHIFT || cb->state < ST_LANE || cb->state > ST_SHIFT) return 0;
    if (ta && tb) {
        if (car_junc(j, ca) != car_junc(j, cb)) return ref_eq(&ca->at, &cb->from) ? 1 : ref_eq(&ca->from, &cb->at) ? -1 : 0;
        if (cb->from.grp != ca->from.grp || cb->from.lane != ca->from.lane) return 0;
        if (cb->from.sub != ca->from.sub && !ref_eq(&ca->at, &cb->at)) return 0;
        return cb->since > ca->since ? -1 : 1;                     /* the same way: who went in first */
    }
    Ref ra[2], rb[2];
    const int na = car_refs(ca, ra), nb = car_refs(cb, rb);
    if (ta || tb) {                                                /* one turns: before those in the lane he left, behind those in the one he gets into */
        const Car* t = ta ? ca : cb;
        const Ref* in = ta ? rb : ra;
        const int s = ta ? -1 : 1, n = ta ? nb : na;
        for (int x = 0; x < n; x++) if (ref_eq(&t->from, &in[x])) return s;
        for (int x = 0; x < n; x++) if (ref_eq(&t->at, &in[x])) return -s;
        return 0;
    }
    for (int x = 0; x < na; x++)
        for (int y = 0; y < nb; y++) {
            if (!ref_eq(&ra[x], &rb[y])) continue;
            if (ln_dir(ref_lane(j, &ra[x]), ra[x].sub) == 0) return cb->u > ca->u ? -1 : 1;
            return ca->u > cb->u ? -1 : 1;
        }
    return 0;
}
static inline int bit(const uint32_t* s, int i) { return s[i >> 5] >> (i & 31) & 1; }
/* a before b, unless b already comes before a through others */
static void add_before(Job* j, int a, int b)
{
    const int w = (j->nit + 31) >> 5;
    if (bit(j->reach[b], a)) return;
    j->it[b].in++; j->it[a].out++;
    j->before[a][b >> 5] |= 1u << (b & 31);
    j->reach[a][b >> 5] |= 1u << (b & 31);
    for (int i = 0; i < w; i++) j->reach[a][i] |= j->reach[b][i];
    for (int k = 0; k < j->nit; k++)
        if (bit(j->reach[k], a)) for (int i = 0; i < w; i++) j->reach[k][i] |= j->reach[a][i];
}
static void order_all(Job* j)
{
    const int n = j->nit;
    memset(j->before, 0, (size_t)n * sizeof j->before[0]);
    memset(j->reach, 0, (size_t)n * sizeof j->reach[0]);
    for (int a = 0; a < n - 1; a++)
        for (int b = a + 1; b < n; b++) {
            if (j->it[a].obj && j->it[b].obj) break;               /* the objects come last in the list */
            const int r = compare(j, &j->it[a], &j->it[b]);
            if (r > 0) add_before(j, b, a); else if (r < 0) add_before(j, a, b);
        }
    j->norder = 0;
    for (int i = 0; i < n; i++) if (j->it[i].in == 0 && (!j->it[i].obj || j->it[i].out)) j->order[j->norder++] = i;
    for (int k = 0; k < j->norder; k++)
        for (int i = 0; i < n; i++)
            if (bit(j->before[j->order[k]], i) && --j->it[i].in == 0) j->order[j->norder++] = i;
}

/* ---- driving ------------------------------------------------------------------------------------- */
static const float s_when[7] = { 0.0499999970f, 0.0999999940f, 0.199999988f, 0.399999976f, 0.799999952f, 1.59999990f, 3.19999981f };

/* The pose he has when his path point has gone `t` seconds further: the car pulled along by its hitch, standing on the same
 * slope as now. m's rows; the position comes back with the height he has now. */
static V pose(const Car* c, float t, M4* m)
{
    int n; const V* p = car_path(c, &n);
    const V at = z0(path_at(p, n, path_go(p, n, c->along, t * c->speed), NULL));
    const V r = sub(c->axle, c->hitch), h = c->hitch;
    /* the line from where the rear axle is to the new path point, laid into the car's plane */
    const V arm = mad(c->m.z, -Z(r), scl(c->m.y, -Y(r)));
    V d = z0(sub(at, add(c->pivot, arm)));
    {   const float zz = Z(c->m.z);                  /* a car on its side: 1/0 would be infinite (finite on the SPU) */
        d = _mm_insert_ps(d, _mm_set_ss(zz != 0.0f ? rcpf(zz) * -dot3(d, c->m.z) : 0.0f), 0x20); }
    m->x = w0(norm(d));
    m->y = w0(norm(cross(c->m.z, m->x)));
    m->z = w0(c->m.z);
    m->p = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
    const V o = mad(m->z, Z(h), mad(m->y, Y(h), scl(m->x, X(h))));
    return zof(sub(at, o), c->pos);
}
static void pose_m(const Car* c, float t, M4* m) { const V p = pose(c, t, m); m->p = w1(p); }
/* slow down to `v` within `d`: the braking that takes, if it is time to and more than what he does already */
static void slow_to(Car* c, float v, float d, float rate, float* acc)
{
    const float to = 0.0f > d ? maxf(0.0f, v + divf(d, rate)) : v;
    if (d > (c->speed - to) * rate) return;
    const float l = maxf(0.0999999940f, d), a = divf(madf(to, to, -(c->speed * c->speed)), l + l);
    if (*acc > a) { *acc = a; c->v_goal = to; }
}
/* in the same junction: wait for the car that stopped before him */
static void yield_to(const Job* j, Car* c, const Car* o, float* acc)
{
    if (o == c || o->state != ST_TURN) return;
    if ((o->next_turn & 6) && (c->next_turn & 6)) return;          /* neither crosses the other's side */
    if (o->t_stop > c->t_stop || (o->t_stop == c->t_stop && o > c)) return;
    if (car_junc(j, o) != car_junc(j, c)) return;
    if (o->from.grp == c->from.grp && o->from.lane == c->from.lane) return;
    int merge = 0;                                                 /* into the same road: he stays behind him */
    if (((c->next_turn == GO_LEFT && o->next_turn == GO_RIGHT) || (c->next_turn == GO_RIGHT && o->next_turn == GO_LEFT))
        && c->at.grp == o->at.grp && c->at.lane == o->at.lane) {
        if (c->at.sub != o->at.sub) {                              /* ... unless each has his own lane there */
            const int back = ln_dir(ref_lane(j, &c->at), c->at.sub) != 0;
            if (back == (c->next_turn == GO_LEFT) ? o->at.sub > c->at.sub : c->at.sub > o->at.sub) return;
        }
        merge = 1;
    }
    float uc = 0.0f, uo = 0.0f;
    const int x = paths_x(c, o, &uc, &uo);
    const float ol = car_len(o);
    const float past = !x ? path_go(o->turn, o->turn_n, (float)(o->turn_n - 1), -ol)
                     : path_go(o->turn, o->turn_n, uo, ((merge ? ol + ol : (ol + ol) + car_wid(c)) - o->over) + 200.0f);
    if (o->along > past) return;                                   /* he is out of the way */
    const V* p = c->turn; const int n = c->turn_n;
    const float d = merge ? path_between(p, n, 1.0f, c->along) + (-200.0f - c->over)
                  : x ? path_between(p, n, uc, c->along) + (-200.0f - (c->over + car_wid(o)))
                  : path_between(p, n, 0.0f, c->along) + (c->over + 200.0f);
    slow_to(c, 0.0f, d, c->brake, acc);
}
/* does he, at pose m, touch the thing (a car at pose om; an object: om->p and its radius)? */
static int touches(const Job* j, const Car* c, const M4* m, const Item* t, const M4* om)
{
    V k[4];
    corners(c, m, k);
    if (t->obj) {
        const V q = om->p, mid = xform(m, c->boxc);
        const float r = W(j->obj[t->i].pos), hz = Z(c->boxh);
        const float x = dot3(m->x, q), y = dot3(m->y, q), z = dot3(m->z, q);
        return !(x - dot3(m->x, k[1]) > r) && !(dot3(m->x, k[2]) - x > r) && !(y - dot3(m->y, k[1]) > r) && !(dot3(m->y, k[0]) - y > r)
            && !(z - dot3(m->z, mad(m->z, hz, mid)) > r) && !(dot3(m->z, mad(m->z, -hz, mid)) - z > r);
    }
    const V room = scl(m->x, c->gap);
    k[0] = add(k[0], room); k[1] = add(k[1], room);
    V o[4];
    corners(&j->car[t->i], om, o);
    float a, b;
    for (int i = 0; i < 4; i++)
        for (int e = 0; e < 4; e++)
            if (seg_x(k[(i + 3) & 3], k[i], o[(e + 3) & 3], o[e], &a, &b)) return 1;
    return 0;
}
static void car_drive(Job* j, Car* c, int self, int place)
{
    float acc = divf(c->v_goal - c->speed, c->v_goal > c->speed ? c->acc : c->brake);
    if (c->b960 >> 24) slow_to(c, 0.0f, 0.0f, c->brake, &acc);
    if (c->state == ST_TURN) {
        for (int i = 0; i < j->ncar; i++) yield_to(j, c, &j->car[i], &acc);
    } else if (c->state == ST_LANE || c->state == ST_SHIFT) {
        const Grp* g = grp_of(j, c->at.grp);
        const Lane l = lane_of(g, c->at.lane);
        const float d = ln_left(l, c->u, c->at.sub) - c->over;
        if (c->next.grp == -1 || !jn_may_go(j, lane_end(g, l, c->at.sub), c)) slow_to(c, 0.0f, d, c->brake, &acc);
        else if (c->next_turn == GO_LEFT || c->next_turn == GO_RIGHT) slow_to(c, c->v_turn, d, c->brake, &acc);
    }
    /* what is in his way at the 7 moments, of those that go before him */
    M4 at[7]; V mid[7];
    int have = 0, hit = 7, honk = 0;
    const V here = xform(&c->m, c->boxc);
    for (int k = 0; k < place; k++) {
        const int e = j->order[k];
        if (!bit(j->reach[e], self)) continue;
        const Item* t = &j->it[e];
        const Car* o = t->obj ? NULL : &j->car[t->i];
        const V op = o ? xform(&o->m, o->boxc) : j->obj[t->i].pos, d0 = z0(sub(op, here));
        const float room = (car_rad(c) + (o ? car_rad(o) : W(op))) + c->gap;
        for (int i = 0; i < hit; i++) {
            if (have <= i) { pose_m(c, s_when[i], &at[i]); mid[i] = xform(&at[i], c->boxc); have++; }
            M4 om;
            V q;
            if (o) { pose_m(o, s_when[i], &om); q = xform(&om, o->boxc); }
            else q = om.p = mad(j->obj[t->i].vel, s_when[i], op);
            /* how near they pass each other between now and then */
            const V d = sub(z0(sub(q, mid[i])), d0);
            const float l = dot3(d, d), s = 1.0e-4f > l ? 0.0f : maxf(0.0f, minf(rcpf(l) * -dot3(d0, d), 1.0f));
            const V near_ = mad(d, s, d0);
            if (sqrt0(dot3(near_, near_)) > room) continue;
            if (touches(j, c, &at[i], t, &om)) { hit = i; honk = t->obj; break; }
        }
    }
    if (hit < 7) {
        const float t = ((hit ? s_when[hit - 1] : 0.0f) + s_when[hit]) * 0.5f;
        slow_to(c, 0.0f, t * c->speed - c->gap, t, &acc);
        if (honk && 0.25f > t && ((float)(j->now - c->t_honk) * TICK > 5.0f || c->t_honk == NEVER)) { c->flags |= 0x80000000u; c->t_honk = j->now; }
    }
    float v = c->speed;
    if (0.0f > v * acc) {                                          /* braking: not past a standstill */
        const float n = madf(clampf(acc, c->brake_max), j->dt, v);
        v = 0.0f > v ? minf(n, 0.0f) : maxf(n, 0.0f);
    } else v = madf(clampf(acc, c->acc_max), j->dt, v);
    c->speed = clampf(v, c->vmax);
    if (1.0f > fabsf(c->speed)) { c->speed = 0.0f; return; }
    c->out_pos = pose(c, j->dt, &c->out_m);
}

/* ---- the job ------------------------------------------------------------------------------------- */
#define DECLINE(why, what) do { nj->fallback = (why); nj->bad_op = (uint32_t)(what); return 0; } while (0)
static int run(wws_njob* nj)
{
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || (b->size & 7u) || b->size < 8 || b->size > 8 * MAXEL || nj->params_len < 8) DECLINE(FB_LIST, b->size);
    const uint8_t* l = nj->read(nj, b->ea, b->size);
    if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    /* the header, the groups, then what there is of: links, objects, cars (in pieces of 16 KB), lights; an empty one if odd */
    const uint8_t* el[MAXEL]; uint32_t sz[MAXEL], ea[MAXEL];
    const int ne = (int)(b->size / 8);
    for (int i = 0; i < ne; i++) {
        ea[i] = R32(l + 8 * i + 4);
        sz[i] = R32(l + 8 * i) & 0x7FFFu;
        el[i] = sz[i] ? nj->read(nj, ea[i], sz[i]) : s_none;
        if (!el[i]) { nj->fallback = FB_EA; nj->bad_ea = ea[i]; nj->bad_size = sz[i]; return 0; }
    }
    if (sz[0] < 32) DECLINE(FB_LIST, ne);
    Job J, *j = &J;
    const uint8_t* h = el[0];
    j->now = S32(h); j->dt = RF(h + 4);
    j->ngrp = S32(h + 8); j->nlink = S32(h + 12); j->nobj = S32(h + 16); j->ncar = S32(h + 20); j->nlight = S32(h + 24);
    const int g = j->ngrp;
    if ((uint32_t)g > 15 || g >= ne) DECLINE(FB_LIST, g);
    if ((uint32_t)j->ncar > MAXCAR || (uint32_t)j->nlight > MAXLIGHT || (uint32_t)j->nlink > 1023 || (uint32_t)j->nobj > 682) DECLINE(FB_COUNT, j->ncar);
    Car cars[MAXCAR]; Light light[MAXLIGHT];
    const uint8_t* objs = s_none;
    int at = g + 1;
    j->link = s_none; j->car = cars; j->light = light;
    j->rnd = (uint32_t)j->now; j->rnd_on = 0;
#define NEXT(bytes) (at < ne && sz[at] == (bytes))
    if (j->nlink) { if (!NEXT(32u * (uint32_t)j->nlink)) DECLINE(FB_LIST, at); j->link = el[at++]; }
    if (j->nobj) { if (!NEXT(48u * (uint32_t)j->nobj)) DECLINE(FB_LIST, at); objs = el[at++]; }
    for (uint32_t k = 0, all = (uint32_t)sizeof(Car) * (uint32_t)j->ncar; k < all; at++) {
        if (at >= ne || !sz[at] || sz[at] > all - k || (sz[at] & 15u)) DECLINE(FB_LIST, at);
        swapcpy((uint8_t*)cars + k, el[at], sz[at]);
        k += sz[at];
    }
    if (j->nlight) { if (!NEXT(32u * (uint32_t)j->nlight)) DECLINE(FB_LIST, at); swapcpy(light, el[at], sz[at]); at++; }
    for (int i = 0; i < 16; i++) j->grp[i] = (Grp){ s_none, 0, 0, 0, 0, 0, -1 };
    for (int i = 0; i < g; i++) {
        Grp* q = &j->grp[i];
        q->p = el[i + 1]; q->size = sz[i + 1];
        if (q->size < 32) DECLINE(FB_COUNT, i);
        q->nl = S32(q->p + 8); q->lo = R32(q->p + 12); q->nj = S32(q->p + 16); q->jo = R32(q->p + 20);
        if ((uint32_t)q->nl > 120 || (uint32_t)q->nj > 136 || q->lo > q->size || q->jo > q->size
            || q->lo + 272u * (uint32_t)q->nl > q->size || q->jo + 240u * (uint32_t)q->nj > q->size || !grp_sound(q)) DECLINE(FB_COUNT, i);
        for (int k = 0; k < j->nlight; k++) if (light[k].grp == i) { q->light = k; break; }     /* a group's lights lie together */
    }
    for (int i = 0; i < j->ncar; i++)
        if (cars[i].state != ST_OFF && ((uint32_t)cars[i].turn_n > TURN_PTS || (uint32_t)cars[i].path_n > PATH_PTS)) DECLINE(FB_COUNT, i);

    for (int i = 0; i < g; i++)
        for (int k = 0; k < j->grp[i].nj; k++) lights(j, &j->grp[i], junc_of(&j->grp[i], k));
    j->nit = 0;
    for (int i = 0; i < j->ncar; i++) {
        if (cars[i].state == ST_OFF) continue;
        car_think(j, &cars[i]);
        j->it[j->nit++] = (Item){ 0, i, 0, 0 };
    }
    for (int i = 0, k = 0; i < j->nobj && j->nit < MAXOBJ; i++) {
        const uint8_t* o = objs + 48 * i;
        if (o[32]) continue;                                       /* not in the way */
        j->obj[k].pos = RQ(o); j->obj[k].vel = RQ(o + 16);
        j->it[j->nit++] = (Item){ 1, k++, 0, 0 };
    }
    order_all(j);
    for (int k = 0; k < j->norder; k++) { const Item* t = &j->it[j->order[k]]; if (!t->obj) car_drive(j, &cars[t->i], j->order[k], k); }

    uint8_t out[sizeof cars] __attribute__((aligned(16)));
    const uint32_t nc = (uint32_t)sizeof(Car) * (uint32_t)j->ncar, nl = (uint32_t)sizeof(Light) * (uint32_t)j->nlight;
    swapcpy(out, cars, nc);
    for (uint32_t k = 0; k < nc; k += 0x4000) nj->put(nj, R32(nj->params) + k, out + k, nc - k < 0x4000 ? nc - k : 0x4000, NULL);
    swapcpy(out, light, nl);
    if (nl) nj->put(nj, R32(nj->params + 4), out, nl, NULL);
    return 1;
}
int wws_225_run_check(wws_njob* nj);
#if defined(J225_CHECK)
int wws_225_run_check(wws_njob* nj)
#else
static int run225(wws_njob* nj)
#endif
{
#if !defined(J225_CHECK)
    static int s_check = -1;
    if (s_check < 0) { const char* e = getenv("PS3_PC_J225"); s_check = e && *e == '2'; }
    if (s_check) return wws_225_run_check(nj);
#endif
    /* the SPU threads' float mode (rounding down to 0, no denormals) */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    const int r = run(nj);
    _mm_setcsr(csr);
    return r;
}
#if !defined(J225_CHECK)
const wws_nmod wws_nmod_225 = { 225, "traffic", run225, NULL, s_reasons, 0x2u };
#elif defined(__clang__)
#pragma clang attribute pop
#endif
