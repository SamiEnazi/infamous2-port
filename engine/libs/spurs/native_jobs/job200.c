/* job200.c -- job module 200 (jobmod_10071fac1d5e_ec7b8): how the walking people move this frame, as a PC function on the
 * job runner (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * 0x352758 kicks it (from the per-frame update 0x1DDFA4): the moving people are split over ~4 jobs; a job sees all N of
 * them and moves `count` from `first` on. For each of its people it
 *   1. picks the wanted velocity: along the person's path (straight pieces joined by arcs round the corners, with the
 *      speed that still lets him brake), straight to a point, or the velocity the game gave (goal());
 *   2. steers round the others and the round / boxed obstacles near him: every one of them blocks a range of headings; a
 *      heading inside a blocked range is turned to the range's nearer free side, or the person stops (steer(), avoid());
 *   3. limits the move (turn speed, the walk animation's reach) and walks it over the navigation mesh: the free parts of
 *      the segment inside the mesh polygons and outside the 2D outlines of the objects; blocked, it slides along the
 *      edge (nav_*);
 *   4. writes the person's 144-byte result block (person + 1712).
 * Inputs: the descriptor's list load (buffer set 1): the header H (48 bytes), the N person EAs, the obstacle records.
 *
 * Who is near him: the job sorts the N people once into strips across and along the world (crowd_sort()); each of its people
 * then tests only those whose strips he reaches, in the same order as before. PS3_PC_SPACE_CROWD=0 (or PS3_PC_SPACE=0): he tests all N.
 *
 * PS3_NATIVE_J200=0: off (the SPU job runs; PS3_NATIVE_CULL=0 turns every native job module off). */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <smmintrin.h>

#if defined(_WIN32)
#define J200_TLS __declspec(thread)
#else
#define J200_TLS __thread
#endif

#define PI_F   3.1415925f
#define HPI_F  1.57079625f
#define TICK   0.000694444403f          /* the game's clock: 1440 ticks a second */
#define MAXF   3.4e38f

enum { FB_LIST = 1, FB_EA = 2, FB_MEM = 4, FB_COUNT = 8, FB_POLY = 16, FB_LOOP = 32 };
static const char* const s_reasons[] = { "LIST", "EA", "MEM", "COUNT", "POLY", "LOOP", NULL };

/* ---- values -------------------------------------------------------------------------------------- */
typedef struct { float x, y; } V2;
typedef struct { float x, y, z; } V3;
typedef union { __m128 v; float f[4]; uint32_t u[4]; } Q4;

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline int32_t  S32(const uint8_t* p) { return (int32_t)R32(p); }
static inline uint32_t R16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline int32_t  S16(const uint8_t* p) { return (int16_t)R16(p); }
static inline float    RF(const uint8_t* p) { uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static inline V2 RV2(const uint8_t* p) { V2 r = { RF(p), RF(p + 4) }; return r; }
static inline V3 RV3(const uint8_t* p) { V3 r = { RF(p), RF(p + 4), RF(p + 8) }; return r; }
static inline __m128i bswap4(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3));
}
static inline __m128 RQ(const uint8_t* p) { return _mm_castsi128_ps(bswap4(_mm_loadu_si128((const __m128i*)p))); }
static inline float minf(float a, float b) { return a > b ? b : a; }
static inline float maxf(float a, float b) { return a > b ? a : b; }
static inline float sqrt0(float x) { return x > 1.17549435e-38f ? _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))) : 0.0f; }
static inline float len2(float x, float y) { return sqrt0(x * x + y * y); }
static inline V2 v2sub(V2 a, V2 b) { V2 r = { a.x - b.x, a.y - b.y }; return r; }
static inline float v3dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 v3sub(V3 a, V3 b) { V3 r = { a.x - b.x, a.y - b.y, a.z - b.z }; return r; }
static inline V3 v3mad(V3 a, float k, V3 b) { V3 r = { a.x * k + b.x, a.y * k + b.y, a.z * k + b.z }; return r; }
static inline V3 v3cross(V3 a, V3 b) { V3 r = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; return r; }

/* the game's own polynomials (its SIMD math library): the same accuracy and the same end points */
static float atan2p(float y, float x)
{
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float q = x != 0.0f ? y / x : (y < 0.0f ? -1e30f : 1e30f), base = 0.0f;
    if (q > 1.0f) { q = -1.0f / q; base = HPI_F; }
    else if (q < -1.0f) { q = -1.0f / q; base = -HPI_F; }
    const float s = q * q, s4 = s * s * s * s;
    float a = ((((s * 0.00286622578f - 0.0161657371f) * s + 0.0429096147f) * s - 0.0752896369f) * s + 0.106562637f) * (s4 * q)
            + (((s * -0.142088994f + 0.199935511f) * s - 0.333331466f) * (s * q) + (q + base));
    if (x < 0.0f) a += y < 0.0f ? -PI_F : PI_F;
    return a;
}
static float asinp(float r)                             /* 0 <= r <= 1; the game never has quite 1 */
{
    r = r < 0.99999994f ? r : 0.99999994f;
    const int hi = r > 0.5f;
    const float s = hi ? r * -0.5f + 0.5f : r * r;
    const float t = hi ? sqrt0(s) * -2.0f : r;
    const float a = t + (t * s * (s * -0.504400551f + 0.933933198f)) / ((s - 5.54846716f) * s + 5.60360289f);
    return hi ? a + HPI_F : a;
}
static void sincosp(float x, float* sn, float* cs)
{
    const float t = (x + HPI_F) * 0.318309873f;
    const int n = (int)t - (0.0f > t);
    float r = (float)n * -PI_F + x;
    if (n & 1) r = -r;
    const float s = r * r, r3 = r * s, r5 = s * r3, r7 = s * r5;
    float v = r7 * (s * 2.60188676e-06f) + (r7 * -0.000198074136f + (r5 * 0.00833302457f + (r3 * -0.166666552f + r)));
    v = maxf(minf(v, 1.0f), -1.0f);
    const float c = sqrt0(1.0f - v * v);
    *sn = v; *cs = n & 1 ? -c : c;
}
static V2 polar(float ang, float len) { float s, c; sincosp(ang, &s, &c); V2 r = { len * c, len * s }; return r; }
/* an angle into [-pi, pi] */
static float wrapa(float a)
{
    if (!(fabsf(a) > PI_F)) return a;
    const float m = 6.28318501f;
    float r = a + PI_F;
    const float q = r / m;
    r = fabsf(q) < 1048576.0f ? r - (float)(int)q * m : 0.0f;
    if (r < 0.0f) r += m;
    return r - PI_F;
}
/* 0x8810: y over x, straight from (x0, y0) to (x1, y1), flat outside */
static inline float ramp(float x0, float x1, float y0, float y1, float x)
{
    const float t = x1 != x0 ? (x - x0) / (x1 - x0) : x > x0 ? 1.0f : 0.0f;
    return maxf(0.0f, minf(t, 1.0f)) * (y1 - y0) + y0;
}

/* ---- the job's state ----------------------------------------------------------------------------- */
/* One end of a free or blocked piece of a segment: where (0..1 along it) and what is there. kind -1 nothing (an end of the
 * segment, a polygon's inside), 0 an edge of the navigation mesh (ea = its 16-byte record), 1 an object's outline (ea = the
 * object, par = which edge) */
typedef struct { float t; int16_t kind, leaf; uint32_t ea; float par; int16_t tile, poly; } End;
typedef struct { End a, b; } Span;
#define SPANS 32

typedef struct { float nx, ny, nz, d; } Plane;         /* n . p = d */
typedef struct { float t, dist; uint32_t id, pad; V2 p0, p1; Plane n0, n1; } Near;   /* an outline edge near the person */
typedef struct { float lo, hi; uint32_t id; int n; Near e[16]; } NearSet;

typedef struct { uint32_t root, link, seg, nseg; } Poly;   /* a mesh polygon: its BSP, its neighbours by edge, its border */
typedef struct { float zlo, zhi; uint32_t r; } Shape;       /* the person's height range and radius class (person + 68) */

/* One person of this job: g = his record in guest memory (big-endian), o = the result block (record + 1712 ..) in host order */
typedef struct { uint32_t o[36] __attribute__((aligned(16))); const uint8_t* g; V3 pos; float posw; uint32_t flags, ea; } Man;
#define OF(m, off) (((float*)(void*)(m)->o)[((off) - 1712) / 4])
#define OU(m, off) ((m)->o[((off) - 1712) / 4])
#define OQ(m, off) (((__m128*)(void*)(m)->o)[((off) - 1712) / 16])

#define PEOPLE 1024
#define STRIPS 32

typedef struct {
    wws_njob* nj;
    uint32_t fb, bad_ea, bad_size;
    /* the header */
    uint32_t n, now; float dt;
    const uint8_t* obst; uint32_t n_obst, obst_size;
    uint32_t tiles_ea, cells_ea; int32_t tiles_n;       /* the mesh: its tiles, the object grid */
    /* the tile in hand */
    int32_t tile; uint32_t tile_mask;
    float tbox[4]; uint32_t npoly, nedge, leaf_lo, leaf_hi, edges_ea;
    Poly poly[16];
    /* the people, by field */
    const uint8_t* gm[PEOPLE]; uint32_t ea[PEOPLE];
    float x[PEOPLE + 4], y[PEOPLE + 4]; uint32_t grp[PEOPLE + 4], on[PEOPLE + 4];
    /* the same people by strips: before[axis][k] = a bit for each one in the strips below k */
    int sorted; double s_lo[2], s_per[2];
    uint64_t before[2][STRIPS + 1][PEOPLE / 64];
    /* work */
    uint32_t steps;                                     /* in one walk down a tree */
    Span A[SPANS + 2], B[SPANS + 2], tmp[18];
    NearSet near;
} J;
static J200_TLS J* t_j;

/* guest memory; not readable: zeros (64 KB of them: who asks for more looks at j->fb first), the job will be declined */
static const uint8_t* G(J* j, uint32_t ea, uint32_t size)
{
    static const uint8_t zero[65536];
    const uint8_t* p = j->nj->read(j->nj, ea, size);
    if (__builtin_expect(!p, 0)) {
        if (!(j->fb & FB_EA)) { j->bad_ea = ea; j->bad_size = size; }
        j->fb |= FB_EA; return zero;
    }
    return p;
}

static const float s_reach[4] = { 30.0f, 150.0f, 300.0f, 1000.0f };   /* 0x12A54: the radius classes */
static inline float extra(const Shape* s) { return s_reach[s->r & 3] - 30.0f; }   /* outlines are made for 30 */

/* ==== geometry ==================================================================================== */
/* the unit normal (right of a -> b) */
static inline V2 edge_normal(V2 a, V2 b)
{
    const float ex = b.x - a.x, ey = b.y - a.y, l = ex * ex + ey * ey;
    const float k = l > 0.0f ? 1.0f / _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(l))) : 0.0f;
    const V2 n = { ey * k, -ex * k }; return n;
}
static inline Plane plane_at(V2 n, V2 p) { const Plane r = { n.x, n.y, 0.0f, n.x * p.x + n.y * p.y }; return r; }
static inline Plane plane_ab(V2 a, V2 b) { return plane_at(edge_normal(a, b), b); }
static inline float over(const Plane* n, V3 p) { return n->nx * p.x + n->ny * p.y + n->nz * p.z - n->d; }
/* the corner q between two edges with the normals a and b, both moved out by `off` */
static inline V2 mitre(V2 q, V2 a, V2 b, float off)
{
    const float den = a.x * b.x + a.y * b.y + 1.0f, k = den > 1e-6f ? off / den : 0.0f;   /* edges folded back: no infinity */
    const V2 r = { (a.x + b.x) * k + q.x, (a.y + b.y) * k + q.y }; return r;
}

/* 0x83E0: the nearest point of a-b to p in the plane: its place 0..1, its distance */
static inline float seg_near(V2 p, V2 a, V2 b, float* t)
{
    const float ex = b.x - a.x, ey = b.y - a.y, l = ex * ex + ey * ey;
    float k = 0.0f;
    if (!(9.99999975e-05f > l)) k = maxf(0.0f, minf(((p.x - a.x) * ex + (p.y - a.y) * ey) / l, 1.0f));
    *t = k;
    return len2(p.x - (ex * k + a.x), p.y - (ey * k + a.y));
}
/* 0xB308: the nearest and farthest distance from p to a box (min x y, max x y) */
static inline void box_dist(V2 p, const float* box, float* lo, float* hi)
{
    const float nx = minf(maxf(p.x, box[0]), box[2]) - p.x, ny = minf(maxf(p.y, box[1]), box[3]) - p.y;
    *lo = len2(nx, ny);
    *hi = len2(maxf(box[2] - p.x, p.x - box[0]), maxf(box[3] - p.y, p.y - box[1]));
}
/* 0xB4D8 / 0xB538: p pushed out of one plane / of two (all four lanes, as the job: the 4th is in its result) */
static Q4 slide1(Plane a, Q4 p)
{
    const V3 q = { p.f[0], p.f[1], p.f[2] };
    const float d = minf(over(&a, q), 0.0f);
    p.v = _mm_sub_ps(p.v, _mm_mul_ps(_mm_set1_ps(d), _mm_setr_ps(a.nx, a.ny, a.nz, a.d)));
    return p;
}
static Q4 slide2(Plane a, Plane b, Q4 p)
{
    const V3 q = { p.f[0], p.f[1], p.f[2] };
    const float da = over(&a, q), db = over(&b, q), c = a.nx * b.nx + a.ny * b.ny + a.nz * b.nz;
    float ka = 0.0f, kb = 0.0f; int both = 0;
    if (da < 0.0f) { ka = -da; both = db - da * c < 0.0f; }
    else if (db < 0.0f) { kb = -db; both = da - db * c < 0.0f; }
    if (both) {                                      /* two parallel planes: 1 - c*c = 0 gave infinity (finite on the SPU) */
        const float den = 1.0f - c * c;
        if (den > 1e-6f) { ka = (db * c - da) / den; kb = -db - c * ka; } else { ka = -da; kb = 0.0f; }
    }
    p.v = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(kb), _mm_setr_ps(b.nx, b.ny, b.nz, b.d)),
                     _mm_add_ps(_mm_mul_ps(_mm_set1_ps(ka), _mm_setr_ps(a.nx, a.ny, a.nz, a.d)), p.v));
    return p;
}

/* ==== spans along a segment ======================================================================= */
static const Span k_whole = { { 0.0f, -1, -1, 0, 0.0f, 0, 0 }, { 1.0f, -1, -1, 0, 0.0f, 0, 0 } };

static void sort_spans(Span* s, int n)                  /* by the start; equal ones keep their order */
{
    for (int i = 1; i < n; i++) {
        const Span v = s[i]; int k = i;
        while (k > 0 && v.a.t < s[k - 1].a.t) { s[k] = s[k - 1]; k--; }
        s[k] = v;
    }
}
/* 0x9368: sorted spans that touch (within one unit of a segment `len` long) as one */
static int join_spans(Span* s, int n, float len)
{
    if (!n) return 0;
    const float gap = len == 0.0f ? 0.0f : 1.0f / len;
    int c = 0;
    for (int i = 1; i < n; i++) {
        if (s[i].a.t > gap + s[c].b.t) s[++c] = s[i];
        else if (s[i].b.t > s[c].b.t) s[c].b = s[i].b;
    }
    return c + 1;
}
/* 0x8F18: what sorted spans leave of 0..1 */
static int gaps(const Span* s, int n, int max, Span* out)
{
    int c = 0;
    if (!n) { if (max <= 0) return 0; out[0] = k_whole; return 1; }
    if (s[0].a.t > 0.0f) {
        if (max <= 0) return 0;
        out[c].a = k_whole.a; out[c++].b = s[0].a;
    }
    for (int i = 1; i < n; i++) {
        if (c >= max) return c;
        out[c].a = s[i - 1].b; out[c++].b = s[i].a;
    }
    if (s[n - 1].b.t < 1.0f && c < max) { out[c].a = s[n - 1].b; out[c++].b = k_whole.b; }
    return c;
}

/* ==== the navigation mesh ========================================================================= */
/* 0xA790: tile t's header and polygons for radius class r; 0 = none */
static int tile_load(J* j, int32_t t, uint32_t r)
{
    const uint32_t bit = r > 3u ? 0u : 1u << r;
    if (t < 0 || t >= j->tiles_n) return 0;
    if (j->tile == t && (j->tile_mask & bit)) return 1;
    const uint32_t ea = R32(G(j, j->tiles_ea + 4u * (uint32_t)t, 4));
    if (!ea) return 0;
    const uint8_t* h = G(j, ea, 64);                    /* two variants, by radius class */
    if (!((uint32_t)(int32_t)(int8_t)h[16] & bit)) {
        h += 32;
        if (!((uint32_t)(int32_t)(int8_t)h[16] & bit)) return 0;
    }
    for (int i = 0; i < 4; i++) j->tbox[i] = RF(h + 4 * i);
    j->npoly = h[17] > 16 ? 16 : h[17];
    j->nedge = R16(h + 18); j->leaf_lo = R16(h + 20); j->leaf_hi = R16(h + 22);
    j->edges_ea = R32(h + 28);
    if (j->npoly) {
        const uint8_t* p = G(j, R32(h + 24), 16u * j->npoly);
        for (uint32_t i = 0; i < j->npoly; i++, p += 16) {
            j->poly[i].root = R32(p); j->poly[i].link = R32(p + 4); j->poly[i].seg = R32(p + 8); j->poly[i].nseg = R32(p + 12);
        }
    }
    j->tile = t; j->tile_mask = (uint32_t)(int32_t)(int8_t)h[16];
    return 1;
}
static inline int leaf_inside(const J* j, int32_t leaf) { const uint32_t l = (uint32_t)leaf & 0x7FFFu; return l >= j->leaf_lo && l < j->leaf_hi; }

/* A BSP node: 16 bytes, nx ny d, then the child behind the plane and the one in front: node counts from this node, or a
 * leaf (bit 15; -1 = outside).
 * 0x95A8: the leaf at p */
static uint32_t leaf_at(J* j, uint32_t ea, float eps, V2 p, int depth)
{
    for (int guard = 0; guard < 4096; guard++) {
        const uint8_t* n = G(j, ea, 16);
        const float d = RF(n) * p.x + RF(n + 4) * p.y - RF(n + 8);
        const int32_t behind = S16(n + 12), front = S16(n + 14);
        int32_t c;
        if (d > eps) c = front;
        else if (d < -eps) c = behind;
        else {
            if (depth > 64 || ++j->steps > 4096) break; /* both sides: a broken tree would double the work at every node */
            const uint32_t rb = behind < 0 ? (uint32_t)behind : leaf_at(j, ea + 16u * (uint32_t)behind, eps, p, depth + 1);
            const uint32_t rf = front < 0 ? (uint32_t)front : leaf_at(j, ea + 16u * (uint32_t)front, eps, p, depth + 1);
            return rb > rf ? rf : rb;
        }
        if (c < 0) return (uint32_t)c;
        ea += 16u * (uint32_t)c;
    }
    j->fb |= FB_LOOP; return 0xFFFFFFFFu;
}
/* 0xA998: is p on the tile's mesh (1 also when there is no tile to ask) */
static int on_mesh(J* j, int32_t tile, uint32_t r, V2 p)
{
    if (!tile_load(j, tile, r)) return 1;
    for (uint32_t i = 0; i < j->npoly; i++) {
        j->steps = 0;
        if (leaf_inside(j, (int32_t)leaf_at(j, j->poly[i].root, 1.0f, p, 0))) return 1;
    }
    return 0;
}

/* 0x9808: the parts of p0-p1 (from t0 on) inside polygon `ip`, behind the `n` spans already found. Writes out0[n ..] and
 * returns the new count (<= max). max <= 15: through j->tmp, as the game does (it keeps the earlier spans there). */
static int walk_poly(J* j, int32_t tile, int ip, float eps, V2 p0, V2 p1, float t0, int n, int max, Span* out0)
{
    typedef struct { float ta, tb; uint32_t ea, eb, node; int32_t child; } Todo;
    Todo st[32]; int ns = 0, merged = 0;
    const V2 d = v2sub(p1, p0);
    Span* out = max > 15 ? out0 : j->tmp;
    const int cap = max > 15 ? max : 16;
    float ta = t0, tb = 1.0f; uint32_t ea = 0, eb = 0, node = j->poly[ip].root; int32_t c = 0;
    V2 a = { d.x * ta + p0.x, d.y * ta + p0.y }, b = { d.x * tb + p0.x, d.y * tb + p0.y };
    for (int guard = 0;; guard++) {
        if (guard > 65536) { j->fb |= FB_LOOP; return 0; }
        if (c >= 0) {
            node += 16u * (uint32_t)c;
            const uint8_t* q = G(j, node, 16);
            const float nx = RF(q), ny = RF(q + 4), nd = RF(q + 8);
            const float da = nx * a.x + ny * a.y - nd, db = nx * b.x + ny * b.y - nd;
            const int32_t behind = S16(q + 12), front = S16(q + 14);
            if (eps > fabsf(da) && eps > fabsf(db)) {    /* along the plane: both sides */
                if (ns < 32) { const Todo t = { ta, tb, ea, eb, node, behind }; st[ns++] = t; }
                c = front; merged = 1;
            } else if (eps > da && eps > db) c = behind;
            else if (da > -eps && db > -eps) c = front;
            else if (ns >= 32) c = 0.0f > da ? behind : front;
            else {                                      /* crosses: the far part later */
                const float f = da / (da - db), tm = (tb - ta) * f + ta;
                const Todo t = { tm, tb, node, eb, node, 0.0f > da ? front : behind };
                st[ns++] = t;
                b.x = (b.x - a.x) * f + a.x; b.y = (b.y - a.y) * f + a.y;
                tb = tm; eb = node;
                c = 0.0f > da ? behind : front;
            }
            continue;
        }
        if (c != -1 && leaf_inside(j, c)) {
            Span* s;
            if (n > 0 && !(ta > out[n - 1].b.t)) s = &out[n - 1];   /* goes on from the last one */
            else {
                if (n >= cap) break;
                s = &out[n++];
                s->a.t = ta; s->a.leaf = (int16_t)c; s->a.kind = -1; s->a.ea = 0;
                if (ea) { s->a.kind = 0; s->a.ea = ea; s->a.tile = (int16_t)tile; s->a.poly = (int16_t)ip; }
            }
            s->b.t = tb; s->b.leaf = (int16_t)c; s->b.kind = -1;
            if (eb) { s->b.kind = 0; s->b.ea = eb; s->b.tile = (int16_t)tile; s->b.poly = (int16_t)ip; }
        }
        if (!ns) break;
        const Todo* t = &st[--ns];
        ta = t->ta; tb = t->tb; ea = t->ea; eb = t->eb; node = t->node; c = t->child;
        a.x = d.x * ta + p0.x; a.y = d.y * ta + p0.y; b.x = d.x * tb + p0.x; b.y = d.y * tb + p0.y;
    }
    if (merged && n > 1) { sort_spans(out, n); n = join_spans(out, n, len2(d.x, d.y)); }
    if (out != out0) { if (n > max) n = max; memcpy(out0, out, (size_t)n * sizeof(Span)); }
    return n;
}

/* ==== the objects of the world grid =============================================================== */
/* An object: 64 bytes, box min / max, +36 and +48 its ids, +40 the corner count, +44 the corners (8 bytes each). The grid:
 * 64 x 64 cells of 1000 units, 12 bytes a cell (a list for each radius class 0..2), list nodes of 3 objects + next. */
static inline int32_t cell_of(float v) { const float t = v * 0.000999999931f; int32_t i = (int32_t)t; if ((float)i > t) i--; return (int16_t)i; }
typedef struct { int16_t x, y; } Cell;

/* 0xAE58: the cells a segment crosses, in (x, y) order, at most 64 */
static int seg_cells(V2 a, V2 b, Cell* out)
{
    const int32_t x0 = cell_of(a.x), y0 = cell_of(a.y), x1 = cell_of(b.x), y1 = cell_of(b.y);
    const int sx = x1 > x0 ? 1 : -1, sy = y1 > y0 ? 1 : -1;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float ix = x0 == x1 ? 0.0f : 1.0f / dx, iy = y0 == y1 ? 0.0f : 1.0f / dy, ddx = fabsf(ix * 1000.0f), ddy = fabsf(iy * 1000.0f);
    float tx = ix * ((float)(sx > 0 ? x0 + 1 : x0) * 1000.0f - a.x), ty = iy * ((float)(sy > 0 ? y0 + 1 : y0) * 1000.0f - a.y);
    int32_t x = x0, y = y0; int n = 0;
    out[n].x = (int16_t)x; out[n++].y = (int16_t)y;
    while ((x != x1 || y != y1) && n < 64) {
        if (x == x1) y += sy;
        else if (y == y1) x += sx;
        else if (ty > tx) { x += sx; tx += ddx; }
        else { y += sy; ty += ddy; }
        out[n].x = (int16_t)x; out[n++].y = (int16_t)y;
    }
    for (int i = 1; i < n; i++) {
        const Cell v = out[i]; int k = i;
        while (k > 0 && (out[k - 1].x > v.x || (out[k - 1].x == v.x && out[k - 1].y > v.y))) { out[k] = out[k - 1]; k--; }
        out[k] = v;
    }
    return n;
}
/* 0xAD38: the cells of a box */
static int box_cells(V2 lo, V2 hi, Cell* out)
{
    const int32_t x0 = cell_of(lo.x), y0 = cell_of(lo.y), x1 = cell_of(hi.x), y1 = cell_of(hi.y);
    int n = 0;
    for (int32_t x = x0; x <= x1; x++)
        for (int32_t y = y0; y <= y1; y++) { if (n >= 64) return n; out[n].x = (int16_t)x; out[n++].y = (int16_t)y; }
    return n;
}
/* each object of these cells once. A list of `cap` is handed to `go` when it is full, as the game does: what it finds
 * comes in the same order (and an object met again after that is looked at again) */
typedef struct Query Query;
struct Query { J* j; uint32_t r; uint32_t obj[32]; int n, cap; void (*go)(Query*); };
static void grid_objects(Query* q, const Cell* c, int nc)
{
    J* j = q->j;
    q->n = 0;
    for (int i = 0; i < nc; i++) {
        uint32_t ea = R32(G(j, j->cells_ea + 12u * (uint32_t)(c[i].y & 63) + 768u * (uint32_t)(c[i].x & 63), 12) + 4u * q->r);
        for (int guard = 0; ea; guard++) {
            if (guard > 4096) { j->fb |= FB_LOOP; return; }
            const uint8_t* nd = G(j, ea, 16);
            int k = 0;
            if (!guard) while (k < 3 && !R32(nd + 4 * k)) k++;
            if (k == 3) break;
            for (; k < 3; k++) {
                const uint32_t o = R32(nd + 4 * k);
                if (!o) break;
                int s = 0;
                while (s < q->n && q->obj[s] != o) s++;
                if (s < q->n) continue;
                if (q->n >= q->cap) { q->go(q); q->n = 0; }
                q->obj[q->n++] = o;
            }
            if (k < 3) break;
            ea = R32(nd + 12);
        }
    }
    q->go(q);
}
/* 0x41F8: does this object stop this person */
static int blocks(const uint8_t* man, const uint8_t* obj)
{
    if (man[93]) return 0;
    const int32_t grp = S32(man + 56), skip = S32(man + 88);
    if (grp != -1 && S32(obj + 48) != grp) return 0;
    return skip == -1 || skip != S32(obj + 36);
}

/* ---- a segment against the objects --------------------------------------------------------------- */
typedef struct { Query q; const uint8_t* man; const Shape* s; V3 p0, p1; int n, max; Span* out; } SegQuery;

/* 0x8218: the segment against the box, seen from above */
static int seg_box(const uint8_t* o, V3 a, V3 b)
{
    const V2 lo = RV2(o), hi = RV2(o + 16);
    if (!(hi.x > minf(a.x, b.x) && hi.y > minf(a.y, b.y) && maxf(a.x, b.x) > lo.x && maxf(a.y, b.y) > lo.y)) return 0;
    const float dx = b.x - a.x, dy = b.y - a.y;
    float t1 = 1.0f, t0 = 0.0f;
    if (fabsf(dx) > 9.99999975e-05f) {
        const float i = 1.0f / dx, u = i * (lo.x - a.x), v = i * (hi.x - a.x);
        t1 = minf(maxf(u, v), 1.0f); t0 = maxf(minf(u, v), 0.0f);
    }
    if (fabsf(dy) > 9.99999975e-05f) {
        const float i = 1.0f / dy, u = i * (lo.y - a.y), v = i * (hi.y - a.y);
        t1 = minf(maxf(u, v), t1); t0 = maxf(minf(u, v), t0);
    }
    return t1 > t0;
}
/* 0xC480: the part of p0-p1 inside one object's outline (grown by the radius class), 1 = there is one */
static int seg_outline(const uint8_t* o, uint32_t ea, int n, const uint8_t* pt, const Shape* s, V3 p0, V3 p1, Span* out)
{
    const float off = extra(s);
    float in = 0.0f, ex = 1.0f, pin = 0.0f, pex = 0.0f;
    Plane pl[34];
    int e = n - 1;
    if (n > 0) {
        V2 a = RV2(pt + 8 * e);
        for (int i = 0; i < n; e = i++) {
            const V2 b = RV2(pt + 8 * i);
            const V2 nn = edge_normal(a, b);
            pl[i].nx = nn.x; pl[i].ny = nn.y; pl[i].nz = 0.0f; pl[i].d = nn.x * a.x + nn.y * a.y + off;
            const float d0 = over(&pl[i], p0), d1 = over(&pl[i], p1);
            if (d0 > -1.0f && d1 > -1.0f) return 0;
            if (!(1.0f > d0 && 1.0f > d1)) {
                const float t = d0 / (d0 - d1);
                if (0.0f > d0 ? ex > t : t > in) {
                    const float ux = b.x - a.x, uy = b.y - a.y;
                    const float q = (((p1.x - p0.x) * t + p0.x - a.x) * ux + ((p1.y - p0.y) * t + p0.y - a.y) * uy) / (ux * ux + uy * uy);
                    if (0.0f > d0) { ex = t; pex = (float)e + q; } else { in = t; pin = (float)e + q; }
                }
            }
            a = b;
        }
    }
    if (!(ex > in)) return 0;
    const Plane top = { 0.0f, 0.0f, 1.0f, RF(o + 24) - s->zlo }, low = { 0.0f, 0.0f, -1.0f, -(RF(o + 8) - s->zhi) };
    pl[n] = top; pl[n + 1] = low;
    const V3 d = v3sub(p1, p0), pi = v3mad(d, in, p0), pe = v3mad(d, ex, p0);
    for (int i = 0; i < n + 2; i++) if (over(&pl[i], pi) > -1.0f && over(&pl[i], pe) > -1.0f) return 0;
    out->a.t = in; out->a.kind = 1; out->a.leaf = -1; out->a.ea = ea; out->a.par = pin;
    out->b.t = ex; out->b.kind = 1; out->b.leaf = -1; out->b.ea = ea; out->b.par = pex;
    return 1;
}
/* 0xCC40 */
static void seg_objects(Query* q)
{
    SegQuery* s = (SegQuery*)(void*)q; J* j = q->j;
    for (int i = 0; i < q->n; i++) {
        const uint8_t* o = G(j, q->obj[i], 64);
        if (S32(o + 36) == -1 || !seg_box(o, s->p0, s->p1) || !blocks(s->man, o)) continue;
        int n = S32(o + 40);
        if (s->n >= s->max) return;
        n = n < 0 ? 0 : n > 32 ? 32 : n;                /* the game's limit too */
        s->n += seg_outline(o, q->obj[i], n, G(j, R32(o + 44), 8u * (uint32_t)n), s->s, s->p0, s->p1, &s->out[s->n]);
    }
}

/* the polygon behind a mesh edge, -1 = none (a wall) */
static int32_t neighbour(J* j, int ip, uint32_t node)
{
    const Poly* p = &j->poly[ip];
    if (!p->link) return -1;
    return S32(G(j, p->link + 4u * (uint32_t)((int32_t)(node - p->root) >> 4), 4));
}

/* 0xCEB0: the free spans of p0-p1: on the mesh (from polygon `ip`, through its neighbours; -1 = any polygon of the tile)
 * and outside the objects; at most max. */
static int free_spans(J* j, int32_t tile, int32_t ip, const uint8_t* man, const Shape* s, V3 p0, V3 p1, int max, Span* out)
{
    if (!max) return 0;
    const uint32_t r = s->r > 3u ? 0u : s->r;
    const V2 a = { p0.x, p0.y }, b = { p1.x, p1.y };
    const float len = len2(a.x - b.x, a.y - b.y);
    Span* A = j->A;
    int n = 0;
    if (!tile_load(j, tile, r)) {
        A[0] = k_whole; n = 1;
    } else if (ip == -1) {
        int more = 0;
        for (uint32_t i = 0; i < j->npoly; i++) {
            const int k = walk_poly(j, tile, (int)i, 1.0f, a, b, 0.0f, 0, SPANS - n, A + n);
            if (k) { if (n) more = 1; n += k; }
        }
        if (more) { sort_spans(A, n); n = join_spans(A, n, len); }
    } else {
        int first = 1; float from = 0.0f; uint32_t edge = 0;   /* edge: the one we came in by */
        for (int guard = 0; ip >= 0 && ip < (int32_t)j->npoly; guard++) {
            if (guard > 256) { j->fb |= FB_LOOP; return 0; }
            int k = walk_poly(j, tile, ip, 1.0f, a, b, from, n, max, A);
            int32_t next = -1;
            if (edge && n > 0 && A[n - 1].b.kind == 0 && A[n - 1].b.ea == edge) {
                /* both polygons again, exactly: do we really cross the edge between them? */
                const Span was = A[n - 1];
                const int prev = was.b.poly;
                const int k1 = prev >= 0 && prev < 16 ? walk_poly(j, tile, prev, 0.0f, a, b, was.a.t, n - 1, max, A) : 0;
                if (n > k1) { n = k1; break; }
                if (A[n - 1].b.kind != 0) break;
                if (neighbour(j, prev, A[n - 1].b.ea) == -1) { A[n - 1].a = was.a; break; }
                const int k2 = walk_poly(j, tile, ip, 0.0f, a, b, from, n, max, A);
                if (A[n - 1].b.ea == edge) {
                    if (n == k2) break;
                    if (neighbour(j, ip, A[n].a.ea) != prev) break;
                    A[n - 1].b = A[n].b;
                    for (int i = n + 1; i < k2; i++) A[i - 1] = A[i];
                    k = k2 - 1;
                }
            }
            if (first && !(k && A[0].a.kind != 0)) {    /* the start is outside his polygon: the neighbour within 1 of it */
                const Poly* p = &j->poly[ip];
                float best = 1.0f; int32_t at = -1;
                const int ns = (int32_t)p->nseg;
                if (ns > 65536) { j->fb |= FB_POLY; return 0; }
                if (ns > 0) {
                    const uint8_t* q = G(j, p->seg, 32u * (uint32_t)ns);
                    if (j->fb) return 0;
                    for (int i = 0; i < ns; i++, q += 32) {
                        float t; const float d = seg_near(a, RV2(q), RV2(q + 8), &t);
                        if (best > d) { best = d; at = S32(q + 16); }
                    }
                }
                if (at != -1) { next = at; k = 0; goto found; }
            }
            if (j->poly[ip].link)
                for (int i = n; i < k; i++) {
                    if (A[i].b.kind != 0) continue;
                    const int32_t nb = neighbour(j, ip, A[i].b.ea);
                    if (nb == -1) continue;
                    next = nb; k = i + 1; from = A[i].b.t; edge = A[i].b.ea;
                    break;
                }
found:
            n = k;
            if (next == -1) break;
            ip = next; first = 0;
        }
    }

    Span* res = A;
    if (r <= 2) {
        SegQuery q;
        Cell c[64];
        q.q.j = j; q.q.r = r; q.q.cap = 16; q.q.go = seg_objects;
        q.man = man; q.s = s; q.p0 = p0; q.p1 = p1; q.n = 0; q.max = SPANS; q.out = j->B;
        grid_objects(&q.q, c, seg_cells(a, b, c));
        if (q.n) {                                      /* what is free of both */
            int k = q.n;
            k += gaps(A, n, SPANS - k, j->B + k);
            sort_spans(j->B, k);
            k = join_spans(j->B, k, len);
            n = gaps(j->B, k, max, out);
            res = NULL;
        }
    }
    if (res) { if (n > max) n = max; memcpy(out, res, (size_t)n * sizeof(Span)); }
    return n;
}

/* ---- the nearest edge ---------------------------------------------------------------------------- */
/* 0xAB20: the outline edge p0-p1 (its normal, and the one before / after it) into the 16 nearest (a heap, farthest first) */
static inline int nearer(const Near* a, const Near* b)  /* a goes below b */
{
    if (a->dist > b->dist) return 0;
    if (b->dist > a->dist) return 1;
    return ((int32_t)(b->id - a->id) >> 6) > 0;
}
static void near_add(NearSet* s, const Near* v)
{
    if (s->n == 16) {
        if (v->dist > s->e[0].dist) return;
        const Near last = s->e[15];
        int i = 0;
        for (;;) {
            int c = 2 * i + 1;
            if (c >= 15) break;
            if (c + 1 < 15 && nearer(&s->e[c], &s->e[c + 1])) c++;
            if (!nearer(&last, &s->e[c])) break;
            s->e[i] = s->e[c]; i = c;
        }
        s->e[i] = last; s->n = 15;
    }
    int i = s->n++;
    while (i > 0) {
        const int p = (i - 1) >> 1;
        if (!nearer(&s->e[p], v)) break;
        s->e[i] = s->e[p]; i = p;
    }
    s->e[i] = *v;
}
/* 0xB678: every edge of one outline, moved out by `off` */
static void near_outline(J* j, uint32_t id, float off, V2 p, int n, const uint8_t* pt)
{
    NearSet* s = &j->near;
    if (n < 3) return;
    const V2 p2 = RV2(pt + 8 * (n - 2));
    V2 prev = RV2(pt + 8 * (n - 1));
    V2 n1 = edge_normal(RV2(pt + 8 * (n - 3)), p2), n2 = edge_normal(p2, prev);
    V2 a = mitre(p2, n1, n2, off);
    for (int i = 0; i < n; i++) {
        const V2 cur = RV2(pt + 8 * i), n3 = edge_normal(prev, cur), b = mitre(prev, n2, n3, off);
        Near v;
        v.dist = seg_near(p, a, b, &v.t);
        if (!(s->lo > v.dist || v.dist > s->hi) && !(id && s->id > id && s->lo == v.dist)) {
            v.id = id; v.pad = 0; v.p0 = a; v.p1 = b; v.n0 = plane_at(n1, a); v.n1 = plane_at(n3, b);
            near_add(s, &v);
        }
        a = b; n1 = n2; n2 = n3; prev = cur;
    }
}
typedef struct { Query q; const uint8_t* man; float off; V3 p, lo, hi; } NearQuery;
/* 0xBE28 */
static void near_objects(Query* q)
{
    NearQuery* s = (NearQuery*)(void*)q; J* j = q->j;
    const V2 p = { s->p.x, s->p.y };
    for (int i = 0; i < q->n; i++) {
        const uint8_t* o = G(j, q->obj[i], 64);
        if (S32(o + 36) == -1 || !blocks(s->man, o)) continue;
        const V3 mn = RV3(o), mx = RV3(o + 16);
        if (s->lo.x > mx.x || s->lo.y > mx.y || s->lo.z > mx.z || mn.x > s->hi.x || mn.y > s->hi.y || mn.z > s->hi.z) continue;
        const int n = S32(o + 40);
        if (n < 3 || n > 4096) { j->fb |= FB_POLY; return; }
        near_outline(j, q->obj[i], s->off, p, n, G(j, R32(o + 44), 8u * (uint32_t)n));
    }
}

/* 0xE2E0: the plane of what a span ends at */
static Plane end_plane(J* j, const End* e, const Plane* other)
{
    if (e->kind == 0) {
        const uint8_t* q = G(j, e->ea, 16);
        const Plane r = { -RF(q), -RF(q + 4), -0.0f, -RF(q + 8) }; return r;
    }
    if (e->kind == 1) {
        const uint8_t* o = G(j, e->ea, 48);
        const int n = abs(S32(o + 40)), i = (int)e->par;
        if (n > 0 && i >= 0) {
            const uint32_t pt = R32(o + 44);
            return plane_ab(RV2(G(j, pt + 8u * (uint32_t)i, 8)), RV2(G(j, pt + 8u * (uint32_t)((i + 1) % n), 8)));
        }
    }
    static const Plane none = { 0.0f, 0.0f, 0.0f, 0.0f };
    return other ? *other : none;
}

static void sort_near(NearSet* s)                       /* nearest first */
{
    for (int i = 1; i < s->n; i++) {
        const Near v = s->e[i]; int k = i;
        while (k > 0 && (v.dist < s->e[k - 1].dist || (v.dist == s->e[k - 1].dist && ((int32_t)(v.id - s->e[k - 1].id) >> 6) < 0))) { s->e[k] = s->e[k - 1]; k--; }
        s->e[k] = v;
    }
}

/* 0xE538: the nearest place on the mesh's and the objects' edges he may stand at: 0 none, 1 on an edge (pl[0] its plane),
 * 2 on a corner (pl[1] the other edge's) */
static int nearest_edge(J* j, int32_t tile, const uint8_t* man, const Shape* s, V3 pos, V2* at, Plane pl[2])
{
    const uint32_t r = s->r > 3u ? 0u : s->r;
    NearSet* S = &j->near;
    V2 p = { pos.x, pos.y };
    float pz = pos.z;
    const uint8_t* edges = NULL; uint32_t nedge = 0;
    int inside = 1, kind = 0;
    if (tile_load(j, tile, r)) {
        inside = on_mesh(j, tile, r, p);
        nedge = j->nedge;
        if (nedge) edges = G(j, j->edges_ea, 24u * nedge);
        if (j->fb) return 0;
    }
    float lo, far; box_dist(p, j->tbox, &lo, &far);
    S->n = 0; S->lo = lo; S->hi = inside ? lo + 100.0f : far; S->id = 0;
    float best = MAXF;
    *at = p;
    for (int guard = 0; guard < 64; guard++) {
        for (uint32_t i = 0; i < nedge; i++) {
            const uint8_t* e = edges + 24u * i;
            const float bx[4] = { RF(e), RF(e + 4), RF(e + 8), RF(e + 12) };
            float a, b; box_dist(p, bx, &a, &b);
            if (a > S->hi || S->lo > b) continue;
            const int n = S32(e + 16);
            if (n < 3 || n > 4096) { j->fb |= FB_POLY; return 0; }
            near_outline(j, 0, 0.0f, p, n, G(j, R32(e + 20), 8u * (uint32_t)n));
        }
        if (j->fb) return 0;
        if (!inside) {                                  /* off the mesh: from the nearest place on it */
            sort_near(S);
            const Near* e = &S->e[0];
            if (!S->n) { j->fb |= FB_LOOP; return 0; }
            p.x = (e->p1.x - e->p0.x) * e->t + e->p0.x; p.y = (e->p1.y - e->p0.y) * e->t + e->p0.y;
            pz = 0.0f;                                  /* the outlines have no height */
            box_dist(p, j->tbox, &lo, &far);
            S->n = 0; S->lo = 0.0f; S->hi = 100.0f; S->id = 0;
            inside = 1;
            continue;
        }
        if (r <= 2) {
            NearQuery q; Cell c[64];
            const float h = S->hi, off = extra(s);
            /* the cells of the reach, inside the tile */
            const V2 a = { maxf(j->tbox[0], p.x - h), maxf(j->tbox[1], p.y - h) }, b = { minf(j->tbox[2], p.x + h), minf(j->tbox[3], p.y + h) };
            q.q.j = j; q.q.r = r; q.q.cap = 32; q.q.go = near_objects;
            q.man = man; q.off = off; q.p.x = p.x; q.p.y = p.y; q.p.z = pz;
            q.lo.x = p.x - h + off; q.lo.y = p.y - h + off; q.lo.z = pz + s->zlo;
            q.hi.x = p.x + h - off; q.hi.y = p.y + h - off; q.hi.z = pz + s->zhi;
            grid_objects(&q.q, c, box_cells(a, b, c));
        }
        if (j->fb) return 0;
        sort_near(S);
        for (int i = 0; i < S->n && !(S->e[i].dist > best); i++) {
            const Near* e = &S->e[i];
            const V3 a = { e->p0.x, e->p0.y, 0.0f }, b = { e->p1.x, e->p1.y, 0.0f };
            const float dx = b.x - a.x, dy = b.y - a.y;
            Span f[8];
            const int n = free_spans(j, tile, -1, man, s, a, b, 8, f);
            for (int k = 0; k < n; k++) {
                const V2 u = { dx * f[k].a.t + a.x, dy * f[k].a.t + a.y }, v = { dx * f[k].b.t + a.x, dy * f[k].b.t + a.y };
                float t; const float d = seg_near(p, u, v, &t);
                if (!(best > d)) continue;
                best = d; at->x = (v.x - u.x) * t + u.x; at->y = (v.y - u.y) * t + u.y;
                pl[0] = plane_ab(e->p0, e->p1);
                kind = 1;
                if (t == 0.0f) { pl[1] = end_plane(j, &f[k].a, &e->n0); kind = 2; }
                else if (t == 1.0f) { pl[1] = end_plane(j, &f[k].b, &e->n1); kind = 2; }
            }
        }
        const float lim = S->n == 16 ? S->e[15].dist : S->hi;
        const uint32_t id = S->n == 16 ? S->e[15].id : 0;
        if (lim > best || !(far > lim)) { return kind; }
        S->n = 0; S->lo = lim; S->hi = maxf(100.0f, minf(lim * 4.0f, far)); S->id = id;
    }
    j->fb |= FB_LOOP;
    return 0;
}

/* 0xF198: the velocity that keeps him on the mesh and out of the objects this step (always_inline: with a second caller, short_step, it would no
 * longer be a part of step(), and that would lose its speed profile) */
static __attribute__((always_inline)) inline __m128 nav_move(J* j, const Man* m, __m128 vel, float dt)
{
    Q4 v; v.v = vel;
    if (9.99999975e-05f > maxf(maxf(fabsf(v.f[0]), fabsf(v.f[1])), fabsf(v.f[2]))) return vel;
    const int32_t tile = S32(m->g + 56), ip = S32(m->g + 1096);
    if (tile == -1) return vel;
    const Shape s = { RF(m->g + 68), RF(m->g + 72), R32(m->g + 76) };
    const V3 pos = m->pos;
    const __m128 pq = _mm_setr_ps(pos.x, pos.y, pos.z, m->posw);
    Q4 want, to; want.v = _mm_add_ps(_mm_mul_ps(vel, _mm_set1_ps(dt)), pq); to = want;
    Plane pl; memset(&pl, 0, sizeof pl);
    Span f[4];
    int done = 0;
    for (int i = 0; i < 3; i++) {
        const V3 end = { to.f[0], to.f[1], to.f[2] };
        const int n = free_spans(j, tile, ip, m->g, &s, pos, end, 4, f);
        if (j->fb) return vel;
        if (n > 0 && f[n - 1].b.t == 1.0f) { done = 1; break; }   /* nothing in the way */
        if (!n || f[0].a.t != 0.0f) break;              /* he stands in something */
        if (i == 0) { pl = end_plane(j, &f[0].b, NULL); to = slide1(pl, want); }
        else if (i == 1) to = slide2(pl, end_plane(j, &f[0].b, NULL), want);
        else { to.v = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(to.v, pq), _mm_set1_ps(f[0].b.t)), pq); done = 1; }   /* up to it */
    }
    if (!done) {
        V2 at; Plane q[2]; memset(q, 0, sizeof q);
        const int kind = nearest_edge(j, tile, m->g, &s, pos, &at, q);
        if (kind) {
            const __m128 off = _mm_sub_ps(_mm_setr_ps(at.x, at.y, 0.0f, 0.0f), pq);
            Q4 t; t.v = _mm_add_ps(want.v, off);
            t = kind == 1 ? slide1(q[0], t) : slide2(q[0], q[1], t);
            to.v = _mm_sub_ps(t.v, off);
        }
    }
    return _mm_mul_ps(_mm_set1_ps(dt != 0.0f ? 1.0f / dt : 0.0f), _mm_sub_ps(to.v, pq));
}

/* ==== where he wants to go ======================================================================== */
/* 0x8890: the roots of a x^2 + b x + c, the smaller first */
static int roots2(float a, float b, float c, float* x)
{
    const float disc = b * b + c * (a * -4.0f);
    if (0.0f > disc) return 0;
    const float s = sqrt0(disc);
    if (9.99999975e-05f > s) { x[0] = b * -0.5f / a; return 1; }
    const float q = ((0.0f > b ? -1.0f : 1.0f) * s + b) * -0.5f, u = q / a, v = c / q;
    x[0] = minf(u, v); x[1] = maxf(u, v);
    return 2;
}
/* 0x89B8: one step of dt from `from` towards `to`, at the speed vmax, braking to vend in the time tb: the new place and the
 * speed (signed) */
static float brake_step(float from, float to, float dt, float vmax, float vend, float tb, float* v)
{
    if (9.99999975e-05f > vmax) { *v = 0.0f; return from; }
    const float brake = (vmax + vend) * (tb * 0.5f);    /* the way the braking takes */
    const float way = from - to;
    const int up = 0.0f > way;                          /* he goes up to `to` */
    float d = fabsf(way), left = 0.0f, sp = 0.0f; int braking = 1;
    if (!(brake > d)) {
        const float cruise = (d - brake) / vmax;
        if (dt > cruise) { dt -= cruise; d = brake; }
        else { left = d - vmax * dt; sp = -vmax; braking = 0; }
    }
    if (braking && !(9.99999994e-09f > tb)) {
        float x[2] = { 0.0f, 0.0f };
        const float dv = vmax - vend;
        const int n = roots2(dv / (tb + tb), vend, -d, x);
        const float t = x[n == 2] - dt;                 /* the time he still has after this step */
        if (t > 0.0f) { left = vend * t + t * (dv * t) / (tb + tb); sp = t * (vend - vmax) / tb - vend; }
        else sp = -vend;
    }
    *v = up ? -sp : sp;
    return up ? to - left : left + to;
}

/* A path (person + 96): a node count, then nodes of 80 bytes: +12 the corner's turn (1 left, -1 right), +16 the corner,
 * +28 its radius, +32 the next corner, +48 the straight piece's angle, length (+56) and the arc's braking time (+60), +64 the
 * heading after the corner, the speed there (+68), the arc's length (+72). */
static inline const uint8_t* node(const uint8_t* path, int i) { return path + 16 + 80 * i; }
/* 0xF5A0: he is past the start of the way out of the corner; 0xF668: past its end (or on the wrong side of it) */
static int past_start(const uint8_t* n, V3 p)
{
    const V3 a = RV3(n + 16), b = RV3(n + 32);
    return !(0.0f > v3dot(v3sub(p, a), v3sub(b, a)));
}
static int past_end(const uint8_t* n, V3 p)
{
    const V3 a = RV3(n + 16), b = RV3(n + 32), d = v3sub(b, a), up = { 0.0f, 0.0f, RF(n + 12) };
    const V3 q = v3sub(p, b);
    return !(0.0f > v3dot(q, d)) || !(0.0f > v3dot(q, v3cross(up, d)));
}
/* 0xF788: the node he is at, on its straight way (arc 0) or its corner (arc 1) */
static void path_advance(J* j, Man* m, const uint8_t* path, V3 p)
{
    int32_t i = (int32_t)OU(m, 1744); uint32_t arc = OU(m, 1748);
    const int32_t n = S32(path);
    for (int guard = 0; guard < 256; guard++) {
        if (i < 0 || i > 11) { j->fb |= FB_COUNT; break; }
        if (arc) {
            if (past_end(node(path, i), p)) { i++; arc = 0; continue; }
            if (past_start(node(path, i), p)) break;
            arc = 0; continue;
        }
        if (n - 1 > i && past_start(node(path, i), p)) { arc = 1; continue; }
        if (!(i > 1)) break;
        if (past_end(node(path, i - 1), p)) break;
        i--; arc = 1;
    }
    OU(m, 1744) = (uint32_t)i; OU(m, 1748) = arc;
}

/* The way to a corner's circle is the root of a small difference of big squares (len^2 - r^2), so the last bits of len show in
 * the direction: the game's square root, an estimate and one step, gives a heading up to 1e-3 off the true one there. Plain
 * math is nearer; PS3_PC_J200=2 takes the game's rough roots instead, for checks against recordings (all else is the same). */
static int s_rough = -1;
static float rough_est(float a, int root)
{
    uint32_t x; memcpy(&x, &a, 4);
    const uint32_t e = (x >> 23) & 255u;
    uint32_t r = root ? (190u - (e + 1) / 2) << 23 | (spu_frsqest_fraction_lut[(x >> 18) & 63u] & 0x7FFFFFu)
                      : (x & 0x80000000u) | (253u - e) << 23 | (spu_frest_fraction_lut[(x >> 18) & 31u] & 0x7FFFFFu);
    uint64_t m = ((uint64_t)(8192u | (r >> 10 & 0x1FFFu)) << 19) - (uint64_t)(r & 0x3FFu) * (x & 0x7FFFFu);
    uint32_t k = (r >> 23) & 255u;
    if (m < 1ull << 32) { m <<= 1; k--; }
    r = (r & 0x80000000u) | k << 23 | (uint32_t)(m >> 9 & 0x7FFFFFu);
    float f; memcpy(&f, &r, 4); return f;
}
static float leg_sqrt(double v)
{
    if (!s_rough) return v > 0.0 ? (float)sqrt(v) : 0.0f;
    const float a = (float)v;
    if (!(a > 1.17549435e-38f)) return 0.0f;
    const float y = rough_est(a, 1), k = (float)(1.0 - (double)a * (y * y));
    return (float)((double)k * (y * 0.5f) + y) * a;
}
static float leg_inv(float a)
{
    if (!s_rough) return 1.0f / a;
    const float y = rough_est(a, 0), k = (float)(1.0 - (double)y * a);
    return (float)((double)k * y + y);
}

typedef struct { V3 c; float r, turn; V2 touch, dir; float way, ang, arc; } Leg;
/* the way from p to the corner's circle (0x8560: the tangent) and round it */
static void leg_at(const uint8_t* n, V3 p, Leg* l)
{
    l->c = RV3(n + 16); l->r = RF(n + 28); l->turn = RF(n + 12);
    const V2 d = { l->c.x - p.x, l->c.y - p.y };
    const float len = leg_sqrt(d.x * d.x + d.y * d.y);
    int on = 1;
    if (len != 0.0f) {
        const float k = leg_inv(len), s = k * l->r;
        if (!(s > 1.0f)) {
            const float q = k * leg_sqrt((double)len * len - l->r * l->r), c = leg_sqrt(1.0 - (double)s * s);
            const V2 t = { q * (c * d.x + s * (d.y * l->turn)) + p.x, q * (c * d.y - s * (d.x * l->turn)) + p.y };
            const V2 e = { t.x - p.x, t.y - p.y };
            l->way = leg_sqrt(e.x * e.x + e.y * e.y);
            if (!(1.0f > l->way)) { l->touch = t; l->dir.x = e.x / l->way; l->dir.y = e.y / l->way; on = 0; }
        }
    }
    if (on) {                                           /* on the circle already */
        const V2 e = { -l->turn * (p.y - l->c.y), l->turn * (p.x - l->c.x) };
        const float q = e.x * e.x + e.y * e.y;
        l->touch.x = p.x; l->touch.y = p.y; l->way = 0.0f;
        l->dir.x = 1.0f; l->dir.y = 0.0f;
        if (q > 1.00000003e-30f) { const float k = 1.0f / sqrt0(q); l->dir.x = e.x * k; l->dir.y = e.y * k; }
    }
    l->ang = atan2p(l->touch.y - l->c.y, l->touch.x - l->c.x);
    l->arc = fabsf(wrapa(RF(n + 64) - l->ang)) * l->r;
}
/* 0xFED0: the velocity along the path */
static V2 path_velocity(const uint8_t* path, int i, const Leg* l, float vmax, float acc, float dt)
{
    const uint8_t* n = node(path, i);
    const float vend = RF(n + 68);
    float vc = vend, v;                                 /* the speed into the corner */
    if (S32(path) - 1 > i) {
        vc = minf(vmax, sqrt0(acc * l->r));
        if (vc > vend) {
            const float a2 = l->arc + l->arc;
            vc = minf(vmax, sqrt0(l->r * (acc * a2 + vend * vend) / (a2 + l->r)));
        }
    }
    V2 d = l->dir;
    const float s = brake_step(0.0f, l->way, dt, vmax, vc, (vmax - vc) / acc, &v);
    if (!(l->way > s)) {                                /* at the corner within this step */
        if (9.99999975e-05f > fabsf(vc - vend)) v = vend;
        else {
            float x[2] = { 0.0f, 0.0f };
            roots2(acc * 0.5f, vc, -l->way, x);
            const float a = brake_step(0.0f, l->arc, dt - x[1], vc, vend, (vc - vend) / maxf(RF(n + 60), 1.0f), &v);
            if (!(l->arc > a)) v = vend;
            if (a > 0.0f) {
                float sn, cs; sincosp(a * l->turn / l->r, &sn, &cs);
                const V2 e = { cs * d.x - sn * d.y, sn * d.x + cs * d.y }; d = e;
            }
        }
    }
    d.x *= v; d.y *= v;
    return d;
}
/* 0xF960: the place `far` further along the path */
static V3 path_ahead(const uint8_t* path, int i, Leg l, float far)
{
    const uint8_t* n = node(path, i);
    const int cnt = S32(path);
    for (;;) {
        const float rest = far - l.way;
        if (l.way > far) {
            const V2 q = polar(l.ang, l.r);
            const V3 r = { l.c.x + q.x - (l.way - far) * l.dir.x, l.c.y + q.y - (l.way - far) * l.dir.y, l.c.z }; return r;
        }
        if (l.arc > rest) {
            const V2 q = polar(RF(n + 64) - l.turn * (l.arc - rest) / l.r, l.r);
            const V3 r = { l.c.x + q.x, l.c.y + q.y, l.c.z }; return r;
        }
        far = rest - l.arc;
        if (!(cnt - 1 > i) || ++i > 11) return l.c;
        n += 80;
        l.c = RV3(n + 16); l.r = RF(n + 28); l.turn = RF(n + 12);
        l.ang = RF(n + 48); l.way = RF(n + 56); l.arc = RF(n + 72);
        l.dir = polar(l.ang + HPI_F, l.turn);
    }
}

/* 0x50C0: the point he heads for (+1712) and the velocity he would like (+1728) */
static void goal(J* j, Man* m)
{
    const uint8_t* g = m->g;
    const __m128 pq = _mm_setr_ps(m->pos.x, m->pos.y, m->pos.z, m->posw);
    if ((m->flags & 1) && S32(g + 1072) != -1) {        /* along the path, which lies in the frame of something moving */
        const uint8_t* path = g + 96;
        const uint32_t mat = R32(g + 1076);
        Q4 M[4]; V3 p = m->pos;
        M[0].v = _mm_setr_ps(1, 0, 0, 0); M[1].v = _mm_setr_ps(0, 1, 0, 0); M[2].v = _mm_setr_ps(0, 0, 1, 0); M[3].v = _mm_setr_ps(0, 0, 0, 1);
        if (mat) {
            const uint8_t* q = G(j, mat, 64);
            for (int i = 0; i < 4; i++) M[i].v = RQ(q + 16 * i);
            const V3 a = { M[0].f[0], M[0].f[1], M[0].f[2] }, b = { M[1].f[0], M[1].f[1], M[1].f[2] }, c = { M[2].f[0], M[2].f[1], M[2].f[2] };
            const V3 t = { M[3].f[0], M[3].f[1], M[3].f[2] }, bc = v3cross(b, c), ca = v3cross(c, a), ab = v3cross(a, b), d = v3sub(m->pos, t);
            const float det = v3dot(ab, c), k = fabsf(det) > 1e-30f ? 1.0f / det : 0.0f;   /* a flat frame: no infinity */
            p.x = v3dot(bc, d) * k; p.y = v3dot(ca, d) * k; p.z = v3dot(ab, d) * k;
        }
        path_advance(j, m, path, p);
        const int i = (int32_t)OU(m, 1744);
        if (i < 0 || i > 11) { j->fb |= FB_COUNT; return; }
        Leg l; leg_at(node(path, i), p, &l);
        const V2 v = path_velocity(path, i, &l, RF(g + 1100), RF(g + 1108), j->dt);
        const V3 t = path_ahead(path, i, l, 200.0f);
        OQ(m, 1728) = _mm_add_ps(_mm_mul_ps(M[1].v, _mm_set1_ps(v.y)), _mm_mul_ps(M[0].v, _mm_set1_ps(v.x)));
        OQ(m, 1712) = _mm_add_ps(_mm_add_ps(_mm_mul_ps(M[2].v, _mm_set1_ps(t.z)),
                                 _mm_add_ps(_mm_mul_ps(M[1].v, _mm_set1_ps(t.y)), _mm_mul_ps(M[0].v, _mm_set1_ps(t.x)))), M[3].v);
    } else if (m->flags & 2) {                          /* straight to +1712 */
        Q4 d; d.v = _mm_sub_ps(OQ(m, 1712), pq);
        const float len = sqrt0(d.f[0] * d.f[0] + d.f[1] * d.f[1] + d.f[2] * d.f[2]), vmax = RF(g + 1100);
        __m128 v = _mm_setzero_ps();
        if (len > 9.99999975e-05f) {
            float sp; brake_step(0.0f, len, j->dt, vmax, 0.0f, vmax / RF(g + 1108), &sp);
            v = _mm_mul_ps(_mm_set1_ps(sp / len), d.v);
        }
        OQ(m, 1728) = v;
    } else {
        if (!(m->flags & 4)) OQ(m, 1728) = RQ(g + 16);
        OQ(m, 1712) = _mm_add_ps(pq, OQ(m, 1728));
    }
}

/* ==== round the others ============================================================================ */
/* The headings one person, obstacle or path corner blocks, from lo to hi, 0 = the heading he has. side: 1 / 2 the side he goes
 * round it already, -1 none; who = the person */
typedef struct { float dist, lo, hi; int16_t side, who; } Arc;
#define ARCS 32
#ifndef TESTED
#define TESTED() ((void)0)                              /* (the host test counts) */
#endif

typedef struct { float far, reach, turn, t_side, t_class; } Care;   /* how he minds the others, by class (0x12980) */
static const Care k_care[3] = { { 100.0f, 75.0f, 2.5f, 0.35f, 0.5f }, { 200.0f, 95.0f, 1.8f, 0.35f, 0.5f }, { 400.0f, 115.0f, 1.3f, 0.5f, 0.5f } };

/* 0xC038 + 0xC298: the place on an obstacle's outline (grown) nearest to p */
static V2 obst_near(const uint8_t* ob, int n, float off, V2 p)
{
    const uint8_t* pt = ob + 128;
    V2 c[66], prev = RV2(pt + 8 * (n - 1)), n1 = edge_normal(RV2(pt + 8 * (n - 2)), prev), at = { 0.0f, 0.0f };
    for (int i = 0, k = n - 1; i < n; k = i++) {
        const V2 cur = RV2(pt + 8 * i), n2 = edge_normal(prev, cur);
        c[k] = mitre(prev, n1, n2, off); n1 = n2; prev = cur;
    }
    float best = MAXF;
    for (int i = 0, k = n - 1; i < n; k = i++) {
        float t; const float d = seg_near(p, c[k], c[i], &t);
        if (best > d) { best = d; at.x = (c[i].x - c[k].x) * t + c[k].x; at.y = (c[i].y - c[k].y) * t + c[k].y; }
    }
    return at;
}
/* 0xDFF8: he is inside it (within 1) */
static int obst_inside(const uint8_t* ob, int n, float off, const Shape* s, V3 p)
{
    if (p.z + s->zlo - RF(ob + 24) > 1.0f || RF(ob + 8) - (p.z + s->zhi) > 1.0f) return 0;
    V2 a = RV2(ob + 128 + 8 * (n - 1));
    for (int i = 0; i < n; i++) {
        const V2 b = RV2(ob + 128 + 8 * i), e = edge_normal(a, b);
        if (e.x * p.x + e.y * p.y - (e.x * a.x + e.y * a.y + off) > 1.0f) return 0;
        a = b;
    }
    return 1;
}

/* The people by strips of the world, 32 across and 32 along, over the space they take: as running sets (everybody below a
 * strip's edge), so who is between two edges is two words of 64 people each way, however wide the reach. Someone whose
 * place is not finite is in none: no distance to him passes the test. */
static int s_strips = -1;                               /* PS3_PC_SPACE_CROWD */
static int strip_of(const J* j, int a, double v)
{
    const double k = (v - j->s_lo[a]) * j->s_per[a];
    return k >= STRIPS - 1 ? STRIPS - 1 : k > 0.0 ? (int)k : 0;
}
static void crowd_sort(J* j)
{
    const uint32_t words = (j->n + 63) / 64;
    const float* const at[2] = { j->x, j->y };
    j->sorted = 0;
    if (j->n <= 16) return;                             /* (four tests: as good) */
    double lo[2] = { 1e30, 1e30 }, hi[2] = { -1e30, -1e30 };
    for (uint32_t i = 0; i < j->n; i++) {
        if (!j->on[i] || !(fabsf(j->x[i]) < 1e30f) || !(fabsf(j->y[i]) < 1e30f)) continue;
        for (int a = 0; a < 2; a++) { const double v = at[a][i]; if (v < lo[a]) lo[a] = v; if (v > hi[a]) hi[a] = v; }
    }
    for (int a = 0; a < 2; a++) {
        j->s_lo[a] = lo[a]; j->s_per[a] = hi[a] > lo[a] ? STRIPS / (hi[a] - lo[a]) : 0.0;
        for (int k = 0; k <= STRIPS; k++) memset(j->before[a][k], 0, words * 8);
    }
    for (uint32_t i = 0; i < j->n; i++) {
        if (!j->on[i] || !(fabsf(j->x[i]) < 1e30f) || !(fabsf(j->y[i]) < 1e30f)) continue;
        for (int a = 0; a < 2; a++) j->before[a][strip_of(j, a, at[a][i]) + 1][i / 64] |= 1ull << (i & 63);
    }
    for (int a = 0; a < 2; a++)
        for (int k = 1; k <= STRIPS; k++)
            for (uint32_t w = 0; w < words; w++) j->before[a][k][w] |= j->before[a][k - 1][w];
    j->sorted = 1;
}

/* 0x5F00: the velocity that avoids them. The answer: 0 nothing in the way, 1 / 2 he goes round by the upper / lower side,
 * 4 no way: stand. who[]: how many block him, and the ids of up to 3. */
static int avoid(J* j, const Man* m, int self, const Care* care, __m128* vel, uint32_t who[4])
{
    const uint8_t* g = m->g;
    const V3 p = m->pos;
    Q4 v; v.v = OQ(m, 1728);
    const V3 to = { OF(m, 1712) - p.x, OF(m, 1716) - p.y, OF(m, 1720) - p.z };
    const float left = len2(to.x, to.y), range = left + care->reach;
    const float head = atan2p(v.f[1], v.f[0]);
    const int32_t tile = S32(g + 56);
    const float zlo = RF(g + 68), zhi = RF(g + 72);
    const uint32_t id = R32(g + 52), mate = R32(g + 84);
    Arc arc[ARCS + 1]; int n = 0, blocked = 0, nb = 0; uint8_t block[ARCS];

    /* the people within reach: four at a time, those whose strips the reach touches (reach: with room for the test's rounding) */
    const __m128 px = _mm_set1_ps(p.x), py = _mm_set1_ps(p.y), r2 = _mm_set1_ps(range * range * 1.0001f + 1.0f);
    const __m128i mt = _mm_set1_epi32(tile);
    const uint64_t* xs[2] = { NULL, NULL }; const uint64_t* ys[2] = { NULL, NULL };
    if (j->sorted && fabsf(p.x) < 1e30f && fabsf(p.y) < 1e30f && range < 1e15f) {
        const double reach = (double)range * 1.0002 + 2.0;
        xs[0] = j->before[0][strip_of(j, 0, p.x - reach)]; xs[1] = j->before[0][strip_of(j, 0, p.x + reach) + 1];
        ys[0] = j->before[1][strip_of(j, 1, p.y - reach)]; ys[1] = j->before[1][strip_of(j, 1, p.y + reach) + 1];
    }
    for (uint32_t w = 0; w * 64 < j->n; w++)
    for (uint64_t c = xs[0] ? xs[1][w] & ~xs[0][w] & ys[1][w] & ~ys[0][w] : ~0ull; c && n < ARCS;) {
        const uint32_t i = w * 64 + ((uint32_t)__builtin_ctzll(c) & ~3u);
        if (i >= j->n) break;
        c &= ~(15ull << (i & 63));
        TESTED();
        const __m128 dx = _mm_sub_ps(_mm_loadu_ps(j->x + i), px), dy = _mm_sub_ps(_mm_loadu_ps(j->y + i), py);
        const __m128 near = _mm_cmplt_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), r2);
        const __m128i ok = _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((const __m128i*)(const void*)(j->grp + i)), mt),
                                         _mm_loadu_si128((const __m128i*)(const void*)(j->on + i)));
        for (unsigned bits = (unsigned)_mm_movemask_ps(_mm_and_ps(near, _mm_castsi128_ps(ok))); bits && n < ARCS; bits &= bits - 1) {
            const int k = (int)i + __builtin_ctz(bits);
            if (k == self) continue;
            const uint8_t* o = j->gm[k];
            const V3 d = { j->x[k] - p.x, j->y[k] - p.y, RF(o + 8) - p.z };
            const float dist = len2(d.x, d.y), w = ramp(left, range, 1.0f, 0.0f, dist);
            if (w == 0.0f) continue;
            if (d.z > RF(o + 72) - zlo || RF(o + 68) - zhi > d.z) continue;
            if (id == R32(o + 84) || mate == R32(o + 52)) continue;
            const float a = wrapa(atan2p(d.y, d.x) - head), h = w * asinp(care->reach / maxf(dist, care->reach));
            Arc* c = &arc[n];
            c->dist = dist; c->lo = a - h; c->hi = a + h; c->side = -1; c->who = (int16_t)k;
            const uint32_t os = R32(o + 48);
            if (os - 1u <= 1u) {                        /* he avoids someone himself: pass on the fitting side */
                const V3 e = { RF(o + 32) - j->x[k], RF(o + 36) - j->y[k], RF(o + 40) - RF(o + 8) };
                const float ee = v3dot(e, e), tt = v3dot(to, to);
                const float q = ee > 1.00000003e-30f && tt > 1.00000003e-30f ? v3dot(e, to) / (sqrt0(ee) * sqrt0(tt)) : 0.0f;
                if (-0.5f > q) c->side = (int16_t)os; else if (q > 0.799999952f) c->side = (int16_t)(3u - os);
            }
            if (h > fabsf(a)) { block[nb++] = (uint8_t)n; blocked = 1; }
            n++;
        }
    }
    /* the obstacles */
    const uint8_t* ob = j->obst;
    const uint8_t* const oe = ob + j->obst_size;
    for (uint32_t i = 0; i < j->n_obst && n < ARCS; i++) {
        if (ob + 128 > oe) { j->fb |= FB_LIST; return 0; }
        const uint8_t* const o = ob;
        ob += R32(ob + 52);
        if (S32(o + 36) == S32(g + 88)) continue;
        const V3 lo = RV3(o), hi = RV3(o + 16);
        const V3 c = { maxf(minf(p.x, hi.x), lo.x), maxf(minf(p.y, hi.y), lo.y), maxf(minf(p.z, hi.z), lo.z) };
        if (ramp(left, range, 1.0f, 0.0f, len2(c.x - p.x, c.y - p.y)) == 0.0f) continue;
        if (lo.z > c.z + zhi || c.z + zlo > hi.z) continue;
        const int cn = S32(o + 40);
        if (cn < 3 || cn > 64 || o + 128 + 8 * cn > oe) { j->fb |= FB_POLY; return 0; }
        const Shape s = { zlo, zhi, R32(g + 76) };
        const V2 pp = { p.x, p.y }, at = obst_near(o, cn, extra(&s), pp), d = { at.x - p.x, at.y - p.y };
        const float dist = len2(d.x, d.y);
        if (ramp(left, range, 1.0f, 0.0f, dist) == 0.0f) continue;
        Arc* a = &arc[n++];
        a->dist = dist; a->side = -1; a->who = -1;
        if (obst_inside(o, cn, extra(&s), &s, p)) {     /* out of it: the half circle away from its edge is blocked */
            const float b = wrapa(atan2p(d.y, d.x) + PI_F - head);
            a->lo = b - HPI_F; a->hi = b + HPI_F;
        } else {
            const float mid = atan2p((lo.y + hi.y) * 0.5f - p.y, (lo.x + hi.x) * 0.5f - p.x), h = wrapa(head - mid);
            float b0 = MAXF, b1 = -1.0f;
            for (int k = 0; k < cn; k++) {
                const V2 q = RV2(o + 128 + 8 * k);
                const float b = wrapa(atan2p(q.y - p.y, q.x - p.x) - mid);
                b0 = minf(b0, b); b1 = maxf(b1, b);
            }
            a->lo = b0 - h; a->hi = b1 - h;
        }
        if (0.0f > a->lo && a->hi > 0.0f) blocked = 1;
    }
    *vel = v.v;
    if (!blocked) return 0;

    /* who they are: the nearest 3 */
    if (nb > 3) {
        for (int i = 1; i < nb; i++) {
            const uint8_t b = block[i]; int k = i;
            while (k > 0 && arc[block[k - 1]].dist > arc[b].dist) { block[k] = block[k - 1]; k--; }
            block[k] = b;
        }
        nb = 3;
    }
    for (int i = 0; i < nb; i++) who[++who[0]] = R32(j->gm[arc[block[i]].who] + 52);
    /* the path's corners, the last and the next: round them, not through */
    if (m->flags & 1) {
        const int at = (int32_t)OU(m, 1744);
        for (int k = -1; k < 1 && n < ARCS; k++) {
            if (at + k < -1 || at + k > 11) continue;   /* no path: the node index can be -1 */
            const uint8_t* q = g + 128 + 80 * (at + k);
            const float r = RF(q + 12);
            if (r == 0.0f) continue;
            const float dx = RF(q) - p.x, dy = RF(q + 4) - p.y, dist = len2(dx, dy);
            const float a = wrapa(atan2p(dy, dx) - head), s = r / maxf(dist, r), h = s > 0.0f ? asinp(s) : -asinp(-s);
            Arc* c = &arc[n++];
            c->dist = dist; c->lo = a - h; c->hi = a + h; c->side = -1; c->who = -1;
        }
    }
    /* the blocked ranges, joined */
    if (n > 1) {
        for (int i = 1; i < n; i++) {
            const Arc a = arc[i]; int k = i;
            while (k > 0 && arc[k - 1].lo > a.lo) { arc[k] = arc[k - 1]; k--; }
            arc[k] = a;
        }
        int c = 0;
        for (int i = 1; i < n; i++) {
            if (!(arc[c].hi > arc[i].lo)) { arc[++c] = arc[i]; continue; }
            if (!(arc[i].hi > arc[c].hi)) continue;
            arc[c].hi = arc[i].hi;
            if (arc[c].side == -1 || (arc[i].side != -1 && !(arc[i].dist > arc[c].dist))) arc[c].side = arc[i].side;
        }
        n = c + 1;
    }
    /* the one he walks into: to its nearer end, or the side he took before */
    int i = 0;
    while (i < n && 0.0f > arc[i].hi) i++;
    if (i == n || !(0.0f > arc[i].lo)) return 0;
    static const float k_keep[5] = { 0.0f, -0.35f, 0.35f, 0.0f, 0.0f };
    const uint32_t was = OU(m, 1752);
    const float keep = k_keep[was < 5 ? was : 0];
    int side = arc[i].side;
    if (side != 1 && side != 2) side = fabsf(keep + arc[i].hi) > fabsf(arc[i].lo + keep) ? 2 : 1;
    const float a = side == 2 ? arc[i].lo : arc[i].hi;
    if (minf(RF(g + 1092), care->turn) * ramp(40.0f, 20.0f, 1.0f, 0.0f, left) > fabsf(a + keep)) {
        const V2 q = polar(a + head, len2(v.f[0], v.f[1]));
        *vel = _mm_setr_ps(q.x, q.y, 0.0f, 0.0f);
        return side;
    }
    *vel = _mm_setzero_ps();
    return 4;
}

/* 0x76D0: avoid(), with some steadiness: the class of care changes after a while only, the side not back at once */
static __m128 steer(J* j, Man* m, int self)
{
    if (!(m->flags & 8)) return OQ(m, 1728);
    int32_t cls = (int32_t)OU(m, 1760);
    if (cls < 0 || cls > 2) { j->fb |= FB_COUNT; return _mm_setzero_ps(); }
    const Care* care = &k_care[cls];
    uint32_t who[4] = { 0, 0, 0, 0 };
    __m128 v;
    int st = avoid(j, m, self, care, &v, who);
    if ((float)(int32_t)(j->now - OU(m, 1764)) * TICK > care->t_class) {
        if (st == 4) cls = 0;                           /* stuck: mind the near ones only */
        else if (st == 0) cls = 2;
    }
    if ((st == 1 || st == 2) && care->t_side > (float)(int32_t)(j->now - OU(m, 1768 + 4 * (3 - st))) * TICK) {
        st = 3; v = _mm_setzero_ps();                   /* he went the other way a moment ago: wait */
    }
    if (OU(m, 1752) != (uint32_t)st) { OU(m, 1752) = (uint32_t)st; OU(m, 1756) = j->now; }
    if ((int32_t)OU(m, 1760) != cls) { OU(m, 1760) = (uint32_t)cls; OU(m, 1764) = j->now; }
    for (int i = 0; i < 4; i++) OU(m, 1832 + 4 * i) = who[i];
    return v;
}

/* ==== the step ==================================================================================== */
/* 0x4D18: s goes by k towards b's part along a */
static void follow(float* s, float k, __m128 a, __m128 b)
{
    Q4 u, w; u.v = a; w.v = b;
    const float d = u.f[0] * u.f[0] + u.f[1] * u.f[1] + u.f[2] * u.f[2];
    const float t = d == 0.0f ? 1.0f : (w.f[0] * u.f[0] + w.f[1] * u.f[1] + w.f[2] * u.f[2]) / d;
    *s = k * (t - *s) + *s;
}
static inline float dot3v(__m128 a, __m128 b)
{
    Q4 u, w; u.v = a; w.v = b;
    return w.f[0] * u.f[0] + w.f[1] * u.f[1] + w.f[2] * u.f[2];
}
static inline float part(float v, float lim)            /* v as a part of its limit, big when the limit is 0 */
{
    if (v == 0.0f) return 0.0f;
    const float r = lim != 0.0f ? v / lim : (v > 0.0f ? 1e15f : -1e15f);
    return maxf(minf(r, 1e15f), -1e15f);
}
/* 0x5428 */
/* [walk, GitHub #233] Does he walk at all? The game starts somebody, and lets him go on, only while his answer is longer than a least speed of
 * his own (settings + 0x24; half of it while he walks). But an answer may differ from the velocity he has by push * step at most, and the
 * mesh cuts away what points out of it. At 30 frames a second that is still above the least speed when he leans on a border at a slant; at 144
 * it is not: he stands, is at rest again in the next frame, and for ever (the Beast at a kerb).
 * So for a short step: were the answer of a PS3 frame long enough, then this one is just long enough too (the PS3 frame's way, never faster).
 * No branch in step() itself: it would lose its speed profile. In a recording the settings are not there to read: nothing changes. */
static __attribute__((noinline)) void short_step(J* j, Man* m, __m128 asked, __m128 out)
{
    static int s_on = -1;
    const uint8_t* g = m->g;
    const float ps3 = 1.0f / 30.0f, now = dot3v(out, out), all = dot3v(asked, asked);
    if (!(j->dt > 1e-5f && j->dt < 0.0299f) || !(m->flags & 64) || !(now < all * 0.998f) || j->fb) return;    /* (nothing held him back) */
    if (s_on < 0) { const char* e = getenv("PS3_PC_WORLDRATE_OFF"); s_on = !(e && strstr(e, "walk")); }
    if (!s_on) return;
    const uint8_t* q = j->nj->read(j->nj, m->ea + 1860, 12);
    const uint8_t* own = q && R32(q) ? j->nj->read(j->nj, R32(q) + 0x24, 4) : NULL;
    if (!own) return;
    const float least = RF(own) * (R32(q + 8) == 2 ? 0.5f : 1.0f);
    if (!(least > 0.0f && least < 1000.0f) || now > least * least) return;
    Q4 b, d; b.v = RQ(g + 16); d.v = _mm_sub_ps(asked, b.v); d.f[2] = 0.0f;
    const float lim = ps3 * RF(g + 1104), l = dot3v(d.v, d.v);
    if (l > lim * lim) d.v = _mm_mul_ps(_mm_set1_ps(lim / sqrt0(l)), d.v);
    d.v = _mm_add_ps(b.v, d.v); d.f[2] = 0.0f;
    if (m->flags & 128) d.v = nav_move(j, m, d.v, ps3);
    const float then = sqrt0(dot3v(d.v, d.v));
    if (!j->fb && then > least && then < 1e6f) {
        static volatile uint32_t s_n;                   /* (several jobs at once: a count more or less does not matter) */
        const uint32_t n = ++s_n;
        OQ(m, 1808) = _mm_mul_ps(_mm_set1_ps(minf(1.0f, least * 1.01f / then)), d.v);
        if (n == 1 || n == 100 || n == 1000 || n % 10000 == 0)
            fprintf(stderr, "[walk] helped over the least speed %u times; now one at %.0f %.0f %.0f: %.2f cm/s of %.1f in a step of %.4f s, %.1f in a PS3 frame, push %.0f\n",
                    n, (double)m->pos.x, (double)m->pos.y, (double)m->pos.z, (double)sqrt0(now), (double)least, (double)j->dt, (double)then, (double)RF(g + 1104));
    }
    j->fb = 0;                                          /* (a question more: it never makes the job decline) */
}
static void step(J* j, Man* m, __m128 want)
{
    const uint8_t* g = m->g;
    const uint32_t fl = m->flags;
    const float head = RF(g + 60), vmax = RF(g + 1100);
    Q4 v, w; v.v = w.v = want;
    if (fl & 16) {                                      /* slower when he turns much */
        const float lim = ramp(0.25f, 1.57f, 1.0f, 0.5f, fabsf(wrapa(atan2p(v.f[1], v.f[0]) - head))) * vmax, l = dot3v(want, want);
        if (l > lim * lim) v.v = _mm_mul_ps(_mm_set1_ps(lim / sqrt0(l)), want);
    }
    if (fl & 32) {                                      /* no faster than his walk animation goes that way */
        const uint32_t an = R32(g + 1128);
        if (an > 3u) { j->fb |= FB_COUNT; return; }
        const uint8_t* q = g + 940 + 192 * an;
        const float x0 = RF(q), y0 = RF(q + 4), x1 = RF(q + 8), y1 = RF(q + 12);
        float s, c; s = sinf(head); c = cosf(head);
        const float x = c * v.f[0] + s * v.f[1], y = c * v.f[1] - s * v.f[0];
        const float px = minf(-part(x, x0), 0.0f) + maxf(part(x, x1), 0.0f), py = minf(-part(y, y0), 0.0f) + maxf(part(y, y1), 0.0f);
        const float l = len2(px, py);
        if (l > 1.0f) {
            const float ux = px / l, uy = py / l;
            const float lx = minf(x0 * -ux, 0.0f) + maxf(ux * x1, 0.0f), ly = minf(y0 * -uy, 0.0f) + maxf(uy * y1, 0.0f);
            v.v = _mm_setr_ps(c * lx - s * ly, s * lx + c * ly, 0.0f, 0.0f);
        }
    }
    const __m128 asked = v.v;
    if (fl & 64) {                                      /* not away from the velocity the game gave by more than this */
        Q4 b, d; b.v = RQ(g + 16); d.v = _mm_sub_ps(v.v, b.v); d.f[2] = 0.0f;
        const float lim = j->dt * RF(g + 1104), l = dot3v(d.v, d.v);
        if (l > lim * lim) d.v = _mm_mul_ps(_mm_set1_ps(lim / sqrt0(l)), d.v);
        v.v = _mm_add_ps(b.v, d.v); v.f[2] = 0.0f;
    }
    __m128 out = v.v;
    if (fl & 128) {
        if (R32(g + 80) && !(fl & 256)) {
            OQ(m, 1808) = v.v; OU(m, 1848) = (fl & 513) | 384;
            return;
        }
        out = nav_move(j, m, v.v, j->dt);
    }
    OQ(m, 1808) = out;
    short_step(j, m, asked, out);
    const __m128 vg = OQ(m, 1728);
    float turn = head;
    if (fl & 512) {                                     /* he turns to the way he wants, so much a step */
        Q4 u; u.v = vg;
        const float r = ramp(RF(g + 1112), RF(g + 1116), RF(g + 1120), RF(g + 1124), part(len2(u.f[0], u.f[1]), vmax));
        const float a = atan2p(w.f[1], w.f[0]);
        turn = a + maxf(minf(wrapa(head - a), r), -r);
    }
    OF(m, 1824) = OF(m, 1828) = turn;
    follow(&OF(m, 1792), j->dt * (OU(m, 1752) == 4 ? 1.5f : 0.75f), vg, want);   /* quicker while he has no way */
    if (fl & 1) {
        const float l0 = dot3v(vg, vg), l1 = dot3v(v.v, v.v);
        const float c = l0 > 1.00000003e-30f && l1 > 1.00000003e-30f ? dot3v(vg, v.v) / (sqrt0(l0) * sqrt0(l1)) : 0.0f;
        follow(&OF(m, 1788), j->dt * ramp(0.9f, 0.7f, 2.0f, 0.0f, c), v.v, out);
    } else OF(m, 1788) = 1.0f;
}

/* ==== the job ===================================================================================== */
static int body200(J* j, wws_njob* nj)
{
    j->nj = nj; j->fb = 0; j->bad_ea = j->bad_size = 0;
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 16 || (b->size & 7u) || b->size > 256) { nj->fallback = FB_LIST; return 0; }
    const uint8_t* l = nj->read(nj, b->ea, b->size);
    if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    const uint32_t s0 = R32(l) & 0x7FFFu, s1 = R32(l + 8) & 0x7FFFu, s2 = b->size >= 24 ? R32(l + 16) & 0x7FFFu : 0;
    if (s0 < 48) { nj->fallback = FB_LIST; return 0; }
    const uint8_t* H = G(j, R32(l + 4), 48);
    const uint32_t n = R32(H), first = R32(H + 4), count = R32(H + 8);
    j->n = n; j->now = R32(H + 20); j->dt = RF(H + 24); j->n_obst = R32(H + 12);
    if (j->fb || n > PEOPLE || first > n || count > n - first || s1 < 4 * n) { nj->fallback = j->fb ? j->fb : FB_COUNT; goto bad; }
    const uint8_t* tab = G(j, R32(l + 12), 4 * n);
    j->obst = NULL; j->obst_size = 0;
    if (j->n_obst > s2 / 128) { j->fb |= FB_LIST; goto bad; }                       /* 128 bytes and its outline each */
    if (j->n_obst) { j->obst = G(j, R32(l + 20), s2); j->obst_size = s2; }
    {   /* the mesh */
        const uint8_t* q = G(j, R32(H + 28), 16);
        j->tiles_n = S32(q); j->tiles_ea = R32(q + 4); j->cells_ea = R32(q + 8);
        j->tile = -1; j->tile_mask = 0; j->npoly = j->nedge = 0;
        memset(j->tbox, 0, sizeof j->tbox);
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t ea = j->ea[i] = R32(tab + 4 * i);
        const int own = i - first < count;
        const uint8_t* g = j->gm[i] = G(j, ea, own ? 1808 : 96);
        j->x[i] = RF(g); j->y[i] = RF(g + 4); j->grp[i] = R32(g + 56); j->on[i] = g[92] ? ~0u : 0u;
    }
    for (uint32_t i = n; i < ((n + 3) & ~3u); i++) j->on[i] = 0;
    if (j->fb) goto bad;
    j->sorted = 0;
    if (s_strips) crowd_sort(j);

    static J200_TLS Man* t_m; static J200_TLS uint32_t t_mn;
    if (t_mn < count) {
        if (t_m) _mm_free(t_m);
        t_mn = 0;
        t_m = (Man*)_mm_malloc((count + 8) * sizeof(Man), 16);
        if (!t_m) { j->fb = FB_MEM; goto bad; }
        t_mn = count + 8;
    }
    for (uint32_t i = 0; i < count; i++) {
        Man* m = &t_m[i];
        const uint8_t* g = m->g = j->gm[first + i];
        m->ea = j->ea[first + i];
        for (int k = 0; k < 6; k++) _mm_store_ps((float*)(void*)(m->o + 4 * k), RQ(g + 1712 + 16 * k));
        memset(m->o + 24, 0, 48);
        m->pos = RV3(g); m->posw = RF(g + 12); m->flags = R32(g + 1088);
        goal(j, m);
        const uint32_t st = OU(m, 1752);
        if (st > 4) j->fb |= FB_COUNT; else OU(m, 1768 + 4 * st) = j->now;
        if (j->fb) goto bad;
        step(j, m, steer(j, m, (int)(first + i)));
        if (j->fb) goto bad;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint8_t out[144] __attribute__((aligned(16)));
        for (int k = 0; k < 9; k++) _mm_store_si128((__m128i*)(void*)(out + 16 * k), bswap4(_mm_load_si128((const __m128i*)(const void*)(t_m[i].o + 4 * k))));
        /* the ids past the count: the SPU job leaves what its stack had there */
        uint8_t dc[144]; memset(dc, 0, sizeof dc);
        const uint32_t k = OU(&t_m[i], 1832);
        if (k < 3) memset(dc + (1836 - 1712) + 4 * k, 1, 4 * (3 - k));
        nj->put(nj, j->ea[first + i] + 1712, out, 144, dc);
    }
    return 1;
bad:
    nj->fallback |= j->fb; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size;
    return 0;
}

static int run200(wws_njob* nj)
{
    /* the SPU threads' float mode (rounding down to 0, no denormals) */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    if (s_rough < 0) { const char* e = getenv("PS3_PC_J200"); s_rough = e && *e == '2'; }
    if (s_strips < 0) { const char* e = getenv("PS3_PC_SPACE_CROWD"); const char* all = getenv("PS3_PC_SPACE"); s_strips = !(e && *e == '0') && !(all && *all == '0'); }
    if (!t_j) t_j = (J*)_mm_malloc(sizeof(J), 16);
    const int r = t_j ? body200(t_j, nj) : (nj->fallback = FB_MEM, 0);
    _mm_setcsr(csr);
    return r;
}

const wws_nmod wws_nmod_200 = { 200, "walking people", run200, NULL, s_reasons, 0x2u };
