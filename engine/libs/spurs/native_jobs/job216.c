/* job216.c -- SPU job 216 (the light volumes' BSP) whole as PC code. (native/jgeo, 2026-12-17)
 *
 * The game draws a light through the space the light really reaches. For one light the job takes the light's own
 * planes and the convex shapes standing in its way (walls, cars), nearest first, and builds a BSP tree of the lit
 * space: of every shape the faces turned to the light and the sides of its shadow go into the tree as planes, cut by
 * what is in it already. The main thread puts the geometry of other things through that tree. For lights that draw
 * the shapes themselves it also writes their faces as triangle fans into a ring of command blocks.
 *
 * Input, buffer set 1 (a DMA list): the light (96 bytes), its planes (32 bytes each; none for some lights), the shapes
 * (64 bytes each), the shapes' end pointer (16 bytes). A shape names its geometry: a 64-byte header, then vertices,
 * face corners {vertex, the face across the edge} and faces {plane, corners, first corner}.
 * Output: command blocks of 4096 bytes from the ring (an atomic add takes one), then the tree at the address in the
 * job's parameter: {?, shapes done, the first block, nodes}, then 32 bytes a node {plane, the way to the node on the
 * negative / positive side in nodes, 0 = none}.
 *
 * Three builds of this file: SSE4.1 (here), AVX2 + FMA (job216_v3.c), and the check build (job216_check.c,
 * PS3_PC_J216=2): the same code with the SPU's fused multiply-add and its estimated roots in the seven helpers below.
 * The order of the tree's nodes hangs on comparisons of near-equal numbers, so only those roundings reproduce a
 * recording's tree node for node. The other two builds make a smaller tree of the same space on purpose (split(),
 * order()): the room for it is fixed, and a shape that finds none casts no shadow.
 *
 * PS3_PC_J216=0: the lifted job.
 */
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include "../../../include/ps3emu/ps3_pcr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <immintrin.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define J216_TLS __declspec(thread)
#else
#define J216_TLS _Thread_local
#endif
#if defined(J216_V3) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#endif

typedef __m128 V;
typedef union { V v; float f[4]; int32_t i[4]; uint32_t u[4]; } Q4;
enum { FB_LIST = 1, FB_EA = 2, FB_MEM = 4, FB_SHAPE = 8 };
#if !defined(J216_V3)
static const char* const s_reasons[] = { "input list", "memory not readable", "no memory", "broken input", NULL };
#endif

#define SPLAT(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))
#define K1(x) _mm_set1_ps(x)
static inline V neg(V a) { return _mm_xor_ps(a, K1(-0.0f)); }
static inline V with_w(V a, V w) { return _mm_blend_ps(a, w, 8); }

/* ---- the helpers the check build does the SPU's way ------------------------------------------------ */
#if defined(J216_V3)
static inline V mad(V a, V b, V c) { return _mm_fmadd_ps(a, b, c); }      /* a * b + c */
static inline V nms(V a, V b, V c) { return _mm_fnmadd_ps(a, b, c); }     /* c - a * b */
#else
static inline V mad(V a, V b, V c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
static inline V nms(V a, V b, V c) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
#endif
#if defined(J216_CHECK)
static inline u128 U(V v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline V F(u128 v) { V r; memcpy(&r, &v, 16); return r; }
static inline V rcp(V x) { const V e = F(spu_fi(U(x), spu_frest(U(x)))); return mad(nms(e, x, K1(1.0f)), e, e); }
static inline V divide(V a, V b) { const V e = F(spu_fi(U(b), spu_frest(U(b)))), q = _mm_mul_ps(a, e); return mad(nms(q, b, a), e, q); }
static inline V rsqrt(V x) { const V y = F(spu_fi(U(x), spu_frsqest(U(x)))); return mad(nms(x, _mm_mul_ps(y, y), K1(1.0f)), _mm_mul_ps(y, K1(0.5f)), y); }
static inline V root(V x) { return _mm_and_ps(_mm_mul_ps(rsqrt(x), x), _mm_cmpgt_ps(x, K1(1.17549435e-38f))); }
#else
static inline V rcp(V x) { return _mm_div_ps(K1(1.0f), x); }
static inline V divide(V a, V b) { return _mm_div_ps(a, b); }
static inline V rsqrt(V x) { return _mm_and_ps(_mm_div_ps(K1(1.0f), _mm_sqrt_ps(x)), _mm_cmpgt_ps(x, _mm_setzero_ps())); }   /* 0 of 0 */
static inline V root(V x) { return _mm_sqrt_ps(x); }
#endif
static inline V cross(V a, V b)                         /* w = 0 */
{
    const V ay = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), by = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1));
    const V c = nms(b, ay, _mm_mul_ps(a, by));
    return _mm_blend_ps(_mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 0, 2, 1)), _mm_setzero_ps(), 8);
}
static inline V dot3(V a, V b)                          /* in every lane */
{
    const V p = _mm_mul_ps(a, b);
    return _mm_add_ps(_mm_add_ps(SPLAT(p, 0), SPLAT(p, 1)), SPLAT(p, 2));
}
static inline float f0(V a) { return _mm_cvtss_f32(a); }
static inline float f3(V a) { return _mm_cvtss_f32(SPLAT(a, 3)); }
static inline V combine(const V m[3], V p)              /* m0 x + m1 y + m2 z */
{
    return mad(m[2], SPLAT(p, 2), mad(m[1], SPLAT(p, 1), _mm_mul_ps(m[0], SPLAT(p, 0))));
}
/* a triangle's normal: its corners lie up to 1e5 apart at places 1e5 from 0, so the difference of products needs doubles */
static inline V normal(V a, V b)
{
#if defined(J216_CHECK)
    return cross(a, b);
#elif defined(J216_V3)
    const __m256d x = _mm256_cvtps_pd(a), y = _mm256_cvtps_pd(b);
#define YZX(v) _mm256_permute4x64_pd((v), _MM_SHUFFLE(3, 0, 2, 1))
    const __m256d c = _mm256_fnmadd_pd(y, YZX(x), _mm256_mul_pd(x, YZX(y)));
    return _mm_blend_ps(_mm256_cvtpd_ps(YZX(c)), _mm_setzero_ps(), 8);
#undef YZX
#else
    const V az = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), bz = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1));   /* y z x */
    const __m128d lo = _mm_sub_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(bz)), _mm_mul_pd(_mm_cvtps_pd(b), _mm_cvtps_pd(az)));   /* z x */
    const __m128d hi = _mm_sub_sd(_mm_mul_sd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(bz, bz))),
                                  _mm_mul_sd(_mm_cvtps_pd(_mm_movehl_ps(b, b)), _mm_cvtps_pd(_mm_movehl_ps(az, az))));             /* y */
    const V c = _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(_mm_move_sd(_mm_setzero_pd(), hi)));
    return _mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 0, 2, 1));
#endif
}
/* the plane through three corners: 0 = too thin a triangle (0x9DF8) */
static inline int plane_of(V a, V b, V c, V* out)
{
    const V e1 = _mm_sub_ps(b, a), e2 = _mm_sub_ps(c, a), n = normal(e1, e2);
    const V size = _mm_mul_ps(root(dot3(e1, e1)), root(dot3(e2, e2))), len = root(dot3(n, n));
    if (!(f0(size) >= 0.099999994f) || !(fabsf(f0(_mm_mul_ps(rcp(size), len))) >= 9.99999975e-05f)) return 0;   /* a NaN too */
    const V u = _mm_mul_ps(rcp(len), n);
    *out = with_w(u, dot3(a, u));
    return 1;
}

/* ---- big-endian guest memory ----------------------------------------------------------------------- */
static inline __m128i bswap4(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline V RQ(const uint8_t* p) { return _mm_castsi128_ps(bswap4(_mm_loadu_si128((const __m128i*)(const void*)p))); }
static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline void W32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }

/* ---- the job's memory ------------------------------------------------------------------------------ */
#define NODES   502                                     /* the tree's room: it lies inside the light's object (+128), whose
                                                         * next fields start at +16256, so there is no more to be had */
#define SHAPES  150
#define STACK   (NODES + 2)                             /* a walk leaves at most one way open a node */
#define VERTS   64                                      /* a shape has at most 32 vertices, 96 corners, 24 faces; */
#define CORNERS 256                                     /* cut by the near plane it gets a few more */
#define FACES   64
#if !defined(CHUNK)
#define CHUNK   (256u << 10)                            /* the polygons one shape is cut into: 25-50 KB in the game, more as */
#endif                                                  /* needed. (0: every piece a block of its own, for a sanitizer) */
#define ARENA   (64u << 20)                             /* ... up to here: 502 nodes cannot cut a real shape into so much */
#define BLOCK   4096u

typedef struct { V plane; int32_t neg, pos; int32_t pad[2]; } Node;
typedef struct { int32_t v, f; } Corner;                /* a vertex, the face across the edge to the next */
typedef struct { V plane; int32_t n, first; int32_t pad[2]; } Face;
typedef struct { int nv, nc, nf; V v[VERTS]; Corner c[CORNERS]; Face f[FACES]; } Solid;
typedef struct { V plane; int32_t side, n; const V* v[]; } Poly;   /* side: 1 = a shadow's side, 2 = a face */
typedef struct { int32_t n; const Poly* p[]; } List;
typedef struct Chunk { struct Chunk* next; uint32_t size, used; uint8_t pad[16]; } Chunk;   /* 32 bytes, then the memory */
typedef struct {
    wws_njob* nj;
    uint32_t fb, bad_ea, bad_size;
    V light, dir;                                       /* the light's place (a point light), or the way it shines */
    int point;
    int count, cap, full;                               /* nodes */
    Node node[NODES];
    Solid solid, cut;
    struct { int node; const List* l; } stack[STACK];
    Chunk* arena; uint32_t total;                       /* the newest chunk (the first one stays); bytes in all */
    uint8_t* blocks; uint32_t nblocks, capblocks;       /* the command blocks, one after the other */
    uint32_t end[64]; uint32_t at;                      /* bytes used in each */
    uint8_t out[16 + 32 * NODES + 128], dc[16 + 32 * NODES + 128];
} J;
static J216_TLS J* t_j;

/* Memory for one shape's polygons. Nothing is used twice while a shape is being cut: a full chunk gets a successor. NULL:
 * none left, the job is given up (j->fb is set) and the caller returns at once. */
static void* take(J* j, size_t n)
{
    n = (n + 15u) & ~(size_t)15u;
    Chunk* c = j->arena;
    if (!c || n > c->size - c->used) {
        const size_t size = n > CHUNK ? n : CHUNK;
        if (size > ARENA - j->total || !(c = (Chunk*)malloc(sizeof(Chunk) + size))) { j->fb |= FB_MEM; return NULL; }
        c->next = j->arena; c->size = (uint32_t)size; c->used = 0;
        j->arena = c; j->total += c->size;
    }
    void* p = (uint8_t*)(c + 1) + c->used;
    c->used += (uint32_t)n;
    return p;
}
/* the next shape: nothing points into the arena any more */
static void take_none(J* j)
{
    while (j->arena && j->arena->next) { Chunk* c = j->arena; j->arena = c->next; free(c); }
    if (j->arena) { j->arena->used = 0; j->total = j->arena->size; }
}
static inline Poly* new_poly(J* j, int n) { return (Poly*)take(j, sizeof(Poly) + (size_t)n * sizeof(V*)); }
static inline List* new_list(J* j, int cap)
{
    List* l = (List*)take(j, sizeof(List) + (size_t)cap * sizeof(Poly*));
    if (l) l->n = 0;
    return l;
}
static const uint8_t* get(J* j, uint32_t ea, uint32_t size)
{
    static const uint8_t none[16];
    if (!size) return none;
    const uint8_t* p = j->nj->read(j->nj, ea, size);
    if (!p) { j->fb |= FB_EA; j->bad_ea = ea; j->bad_size = size; }
    return p;
}

/* ==== the tree ====================================================================================== */
/* 0x4A88: the planes of a list as nodes at the end, the last first; each is on the negative side of the one before */
static int append(J* j, const List* l)
{
    for (int i = l->n - 1; i >= 0; i--) {
        if (j->count >= j->cap) { j->full = 1; return 0; }
        Node* nd = &j->node[j->count++];
        nd->plane = l->p[i]->plane; nd->neg = i != 0; nd->pos = 0;
    }
    return 1;
}

/* 0x60A0 / 0x5A98: the list's polygons cut by a plane into those on its positive and its negative side (pos, neg; neg
 * NULL: not wanted); cut short when the job is given up (j->fb). One lying in the plane and facing the same way goes to both.
 *
 * The game also cuts off slivers, and every sliver is a node: shapes that touch, or the pieces of one that was cut just
 * before. The room is for 502 nodes, and what finds none casts no shadow. So here a polygon that reaches no farther than
 * THIN over the plane stays whole, and one lying in the plane goes to the side its shape is on only. */
#define THIN 0.1f                                       /* the game's own measure for "in the plane" */
static void split(J* j, V plane, const List* in, List* pos, List* negl)
{
    const V px = SPLAT(plane, 0), py = SPLAT(plane, 1), pz = SPLAT(plane, 2), pw = SPLAT(plane, 3);
    for (int k = 0; k < in->n; k++) {
        const Poly* p = in->p[k];
        const int n = p->n;
        float d[CORNERS + 4];
        unsigned below = 0, words = 0;                  /* bit i: corner i is on the negative side */
        uint32_t side[CORNERS / 32];
        if (n > CORNERS) { j->fb |= FB_SHAPE; return; } /* a cut adds at most one corner, and a real polygon has few */
        const int small = n <= 32;
        V lo = K1(INFINITY), hi = K1(-INFINITY);
        for (int i = 0; i < n; i += 4) {                /* the corners' distances, four at a time (the last repeated) */
            const int a1 = i + 1 < n ? i + 1 : n - 1, a2 = i + 2 < n ? i + 2 : n - 1, a3 = i + 3 < n ? i + 3 : n - 1;
            V a = *p->v[i], b = *p->v[a1], c = *p->v[a2], e = *p->v[a3];
            _MM_TRANSPOSE4_PS(a, b, c, e);
            const V dd = _mm_sub_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(a, px), _mm_mul_ps(b, py)), _mm_mul_ps(c, pz)), pw);
            _mm_storeu_ps(d + i, dd);
            lo = _mm_min_ps(lo, dd); hi = _mm_max_ps(hi, dd);
            const unsigned m = (unsigned)_mm_movemask_ps(_mm_cmplt_ps(dd, _mm_setzero_ps()));
            if (small) below |= m << i;
            else { if (!(i & 31)) side[words++] = 0; side[i >> 5] |= m << (i & 31); }
        }
#if !defined(J216_CHECK)
        const int over = _mm_movemask_ps(_mm_cmpgt_ps(hi, K1(THIN))) != 0, under = _mm_movemask_ps(_mm_cmplt_ps(lo, K1(-THIN))) != 0;
        if (!over || !under) {
            if (over || (!under && !(f0(dot3(plane, p->plane)) > 0.0f))) pos->p[pos->n++] = p;
            else if (negl) negl->p[negl->n++] = p;
            continue;
        }
#endif
        if (0.099999994f > fabsf(d[0]) && fabsf(f0(dot3(plane, p->plane))) > 0.998999953f) {
            pos->p[pos->n++] = p;
            if (negl) negl->p[negl->n++] = p;
            continue;
        }
        int up = -1, down = -1;                         /* the first corner after the plane, going up / down through it */
        if (small) {
            below &= n == 32 ? ~0u : (1u << n) - 1u;
            const unsigned prev = (below << 1 | below >> (n - 1)) & (n == 32 ? ~0u : (1u << n) - 1u);
            const unsigned u = prev & ~below, w = below & ~prev;
            if (u) { up = 31 - __builtin_clz(u); down = 31 - __builtin_clz(w); }
        } else {
            unsigned prev = side[(n - 1) >> 5] >> ((n - 1) & 31) & 1u;
            for (int i = 0; i < n; i++) {
                const unsigned s = side[i >> 5] >> (i & 31) & 1u;
                if (prev && !s) up = i; else if (!prev && s) down = i;
                prev = s;
            }
            below = prev;
        }
        if (up < 0) {                                   /* all on one side */
            if (!below) pos->p[pos->n++] = p;
            else if (negl) negl->p[negl->n++] = p;
            continue;
        }
        const int up0 = up ? up - 1 : n - 1, down0 = down ? down - 1 : n - 1;
        const V a = *p->v[up0], A = *p->v[up], b = *p->v[down0], B = *p->v[down];
        V* x = (V*)take(j, 2 * sizeof(V));              /* the two new corners: x[0] going up, x[1] going down */
        if (!x) return;
#if defined(J216_CHECK)
        V q0 = A, q1 = a, q2 = B, q3 = b;
        _MM_TRANSPOSE4_PS(q0, q1, q2, q3);
        const V at = _mm_sub_ps(mad(q2, pz, mad(q0, px, _mm_mul_ps(q1, py))), pw);
        const V from = _mm_shuffle_ps(at, at, _MM_SHUFFLE(0, 3, 2, 1));
        V t = _mm_mul_ps(rcp(_mm_sub_ps(from, at)), from);
        t = _mm_max_ps(_mm_min_ps(t, K1(0.99999994f)), _mm_setzero_ps());
        x[0] = mad(SPLAT(t, 0), _mm_sub_ps(A, a), a);
        x[1] = mad(SPLAT(t, 2), _mm_sub_ps(B, b), b);
#else
        x[0] = mad(K1(d[up0] / (d[up0] - d[up])), _mm_sub_ps(A, a), a);
        x[1] = mad(K1(d[down0] / (d[down0] - d[down])), _mm_sub_ps(B, b), b);
#endif
        /* positive: the corners from `up` to before `down`, x[1], x[0], started at corner 0 where they run over the end;
         * negative: those from `down` to before `up`, x[0], x[1], the same */
        const int wrap = down < up, np = wrap ? down - up + n : down - up;
        Poly* o = new_poly(j, np + 2);
        if (!o) return;
        o->plane = p->plane; o->side = p->side; o->n = np + 2;
        if (!wrap) { memcpy(o->v, p->v + up, (size_t)np * sizeof(V*)); o->v[np] = &x[1]; o->v[np + 1] = &x[0]; }
        else {
            memcpy(o->v, p->v, (size_t)down * sizeof(V*));
            o->v[down] = &x[1]; o->v[down + 1] = &x[0];
            memcpy(o->v + down + 2, p->v + up, (size_t)(n - up) * sizeof(V*));
        }
        pos->p[pos->n++] = o;
        if (!negl) continue;
        o = new_poly(j, n - np + 2);
        if (!o) return;
        o->plane = p->plane; o->side = p->side; o->n = n - np + 2;
        if (wrap) { memcpy(o->v, p->v + down, (size_t)(up - down) * sizeof(V*)); o->v[up - down] = &x[0]; o->v[up - down + 1] = &x[1]; }
        else {
            memcpy(o->v, p->v, (size_t)up * sizeof(V*));
            o->v[up] = &x[0]; o->v[up + 1] = &x[1];
            memcpy(o->v + up + 2, p->v + down, (size_t)(n - down) * sizeof(V*));
        }
        negl->p[negl->n++] = o;
    }
}

/* 0x68D8: a list of polygons down the tree; what comes out at the positive end of it is new tree */
static void insert(J* j, const List* l)
{
    int cur = 0, sp = 0;
    while (!j->fb) {
        Node* nd = &j->node[cur];
        List* pos = new_list(j, l->n), * negl = nd->neg ? new_list(j, l->n) : NULL;
        if (j->fb) return;
        split(j, nd->plane, l, pos, negl);
        if (j->fb) return;
        if (negl && negl->n) {
            j->stack[sp].node = cur + nd->neg; j->stack[sp++].l = negl;
        }
        if (pos->n) {
            if (nd->pos) { cur += nd->pos; l = pos; continue; }
            const int at = j->count;
            if (append(j, pos)) nd->pos = at - cur;
        }
        if (!sp || j->full) return;
        sp--; cur = j->stack[sp].node; l = j->stack[sp].l;
    }
}
/* 0x6B90: all or nothing: a list the tree has no room for is taken out again */
static void add(J* j, const List* l)
{
    const int was = j->count;
    if (was) insert(j, l); else append(j, l);
    if (!j->full) return;
    j->count = was;
    for (int i = 0; i < was; i++) {
        Node* nd = &j->node[i];
        if (i + nd->neg >= was) nd->neg = 0;
        if (i + nd->pos >= was) nd->pos = 0;
    }
}

/* 0x4B90: can a box reach the lit space? */
static int visible(const J* j, V lo, V hi)
{
    if (!j->count) return 0;
    int stack[STACK], sp = 0, cur = 0;
    for (;;) {
        const Node* nd = &j->node[cur];
        const V a = _mm_mul_ps(nd->plane, lo), b = _mm_mul_ps(nd->plane, hi);
        V mx = _mm_max_ps(a, b), mn = _mm_min_ps(a, b);
        const float w = f3(nd->plane);
        const float far = f0(_mm_add_ss(_mm_add_ss(mx, SPLAT(mx, 1)), SPLAT(mx, 2))) - w;
        const float near = f0(_mm_add_ss(_mm_add_ss(mn, SPLAT(mn, 1)), SPLAT(mn, 2))) - w;
        if (!(near > 0.0f)) {
            if (0.0f > far) {                           /* wholly on the negative side */
                if (nd->neg) { cur += nd->neg; continue; }
                if (!sp) return 0;
                cur = stack[--sp];
                continue;
            }
            if (nd->neg) stack[sp++] = cur + nd->neg;
        }
        if (!nd->pos) return 1;
        cur += nd->pos;
    }
}

/* ==== the shapes ==================================================================================== */
/* 0x9F98: where the edge a-b goes through the plane */
static int cut_edge(V plane, V a, V b, V* out)
{
    const V w = SPLAT(plane, 3), da = _mm_sub_ps(dot3(plane, a), w), d = _mm_sub_ps(da, _mm_sub_ps(dot3(plane, b), w));
    if (!(fabsf(f0(d)) >= 9.99999975e-05f)) return 0;
    *out = mad(_mm_sub_ps(b, a), SPLAT(divide(da, d), 0), a);
    return 1;
}
/* 0x4090: where the outline of a face goes through the plane: the corner before the way up (*up) and the way down */
static void crossings(const Solid* s, const Face* f, const uint8_t* below, int* up, int* down)
{
    const Corner* c = s->c + f->first;
    *up = *down = -1;
    unsigned prev = below[c[f->n - 1].v];
    for (int i = 0, k = f->n - 1; i < f->n; k = i++) {
        const unsigned b = below[c[i].v];
        if (prev && !b) *up = k; else if (!prev && b) *down = k;
        prev = b;
    }
}
/* 0x6CB8: the part of the shape beyond the near plane (10 in front of it), closed again by a face in the plane. A shape
 * the plane does not go through comes out empty. */
static int near_cut(J* j, const Solid* s, const V m[4], V plane, int flip, Solid* o)
{
    if (flip) plane = neg(plane);
    const V d0 = _mm_sub_ps(SPLAT(plane, 3), K1(10.0f));
    V pl;
#if defined(J216_CHECK)
    {   /* by the matrix's inverse and the inverse's inverse, as the SPU code */
        V c0 = cross(m[1], m[2]), c1 = cross(m[2], m[0]), c2 = cross(m[0], m[1]), z = _mm_setzero_ps();
        const V k = with_w(rcp(dot3(c2, m[2])), z), t = neg(m[3]);
        _MM_TRANSPOSE4_PS(c0, c1, c2, z);
        const V i0 = _mm_mul_ps(c0, k), i1 = _mm_mul_ps(c1, k), i2 = _mm_mul_ps(c2, k);
        const V i3 = mad(mad(c2, SPLAT(t, 2), mad(c1, SPLAT(t, 1), _mm_mul_ps(c0, SPLAT(t, 0)))), k, _mm_setr_ps(0, 0, 0, 1));
        const V e1 = cross(i1, i2), e2 = cross(i0, i1), e3 = cross(i2, i0), q = with_w(rcp(dot3(e2, i2)), _mm_setzero_ps());
        const V n[3] = { _mm_mul_ps(e1, q), _mm_mul_ps(e3, q), _mm_mul_ps(e2, q) };
        pl = combine(n, plane);
        pl = with_w(pl, _mm_add_ps(d0, dot3(i3, pl)));
    }
#else
    pl = _mm_movelh_ps(_mm_unpacklo_ps(dot3(m[0], plane), dot3(m[1], plane)), dot3(m[2], plane));
    pl = with_w(pl, _mm_sub_ps(d0, dot3(m[3], plane)));
#endif
    const V ll = dot3(pl, pl);
    if (f0(ll) > 1.00000003e-30f) pl = _mm_mul_ps(pl, rsqrt(ll));

    uint8_t below[VERTS], done[FACES];
    int map[FACES + 1];                                 /* where a face went; a cut off one: the closing face */
    const V w = SPLAT(pl, 3);
    for (int i = 0; i < s->nv; i++) below[i] = 0.0f > f0(_mm_sub_ps(dot3(pl, s->v[i]), w));
    memcpy(o->v, s->v, (size_t)s->nv * sizeof(V));
    o->nv = s->nv; o->nc = o->nf = 0;
    int f0_ = 0, up = -1, down = -1;
    for (; f0_ < s->nf; f0_++) { crossings(s, &s->f[f0_], below, &up, &down); if (up >= 0) break; }
    if (f0_ == s->nf) return 1;
    memset(done, 0, sizeof done);
    for (int i = 0; i <= s->nf; i++) map[i] = -1;

    Corner rim[FACES]; int nr = 0;                      /* the closing face: two corners only where the plane cuts off a */
                                                        /* vertex between two faces: a line, see shape() */
    {
        const Face* f = &s->f[f0_]; const Corner* c = s->c + f->first;
        if (!cut_edge(pl, s->v[c[up].v], s->v[c[(up + 1) % f->n].v], &o->v[o->nv])) return 0;
        o->nv++;
    }
    int in = o->nv - 1;                                 /* from face to face along the plane */
    for (int f = f0_;;) {
        const Face* sf = &s->f[f]; const Corner* c = s->c + sf->first;
        crossings(s, sf, below, &up, &down);
        if (up < 0 || down < 0 || nr == FACES - 1 || o->nc + sf->n + 2 > CORNERS || o->nv == VERTS) { j->fb |= FB_SHAPE; return 0; }
        done[f] = 1;
        rim[nr].v = in; rim[nr++].f = f;
        Face* of = &o->f[o->nf];
        const int a = (up + 1) % sf->n, b = (down + 1) % sf->n;
        of->plane = sf->plane; of->first = o->nc;
        o->c[o->nc].v = in; o->c[o->nc++].f = c[up].f;
        for (int i = a; i != b; i = (i + 1) % sf->n) o->c[o->nc++] = c[i];
        if (!cut_edge(pl, s->v[c[down].v], s->v[c[b].v], &o->v[o->nv])) return 0;
        in = o->nv++;
        o->c[o->nc].v = in; o->c[o->nc++].f = s->nf;
        of->n = o->nc - of->first;
        map[f] = o->nf++;
        f = c[down].f;
        if (f < 0 || f >= s->nf) { j->fb |= FB_SHAPE; return 0; }
        if (f == f0_) break;
    }
    if (o->nc + nr + s->nc > CORNERS || o->nf + s->nf >= FACES) { j->fb |= FB_SHAPE; return 0; }
    const int lid = o->nf++;
    o->f[lid].plane = neg(pl); o->f[lid].n = nr; o->f[lid].first = o->nc;
    memcpy(o->c + o->nc, rim, (size_t)nr * sizeof(Corner)); o->nc += nr;
    map[s->nf] = lid;
    for (int f = 0; f < s->nf; f++) {                   /* the faces wholly beyond it */
        const Face* sf = &s->f[f];
        if (done[f] || below[s->c[sf->first].v]) continue;
        map[f] = o->nf;
        Face* of = &o->f[o->nf++];
        of->plane = sf->plane; of->n = sf->n; of->first = o->nc;
        memcpy(o->c + o->nc, s->c + sf->first, (size_t)sf->n * sizeof(Corner)); o->nc += sf->n;
    }
    for (int i = 0; i < o->nc; i++) {
        const int f = o->c[i].f;
        if (f < 0 || f > s->nf) { j->fb |= FB_SHAPE; return 0; }
        o->c[i].f = map[f] >= 0 ? map[f] : lid;
    }
    return 1;
}

/* 0x4D80: the order they go into the tree (append() takes the list from its end). */
#if !defined(J216_CHECK)
/* The smallest first, so the largest sides of the shadow are the planes nearest the tree's root: they part the most space
 * from the shape and the planes behind them cut what comes later least. A full light's tree takes a quarter to a half
 * fewer nodes than in the game's order, so more shapes find room. */
static void order(List* l, V dir)
{
    float size[CORNERS + FACES];
    (void)dir;
    for (int i = 0; i < l->n; i++) {
        const Poly* p = l->p[i];
        V s = _mm_setzero_ps();
        for (int k = 2; k < p->n; k++) s = _mm_add_ps(s, cross(_mm_sub_ps(*p->v[k - 1], *p->v[0]), _mm_sub_ps(*p->v[k], *p->v[0])));
        const float a = f0(dot3(s, s));
        int k = i;
        for (; k > 0 && size[k - 1] > a; k--) { size[k] = size[k - 1]; l->p[k] = l->p[k - 1]; }
        size[k] = a; l->p[k] = p;
    }
}
#else
/* The game's: shadow sides first, then faces; each time the one turned farthest from those already chosen (the first:
 * from the light) */
static void order(List* l, V dir)
{
    for (int k = 0; k < l->n - 1; k++) {
        int best = -1, side = 4; float val = INFINITY;
        for (int i = k; i < l->n; i++) {
            const Poly* p = l->p[i];
            if (p->side > side) continue;
            float v;
            if (!k) v = f0(dot3(p->plane, dir));
            else {
                v = -1.0f;
                for (int c = 0; c < k; c++) { const float t = f0(dot3(p->plane, l->p[c]->plane)); if (t > v) v = t; }
            }
            if (val > v || side > p->side) { best = i; side = p->side; val = v; }
        }
        if (best < 0) return;
        const Poly* t = l->p[k]; l->p[k] = l->p[best]; l->p[best] = t;
    }
}
#endif

/* 0x7C40: one shape into the tree. whole: every face and no shadow (a light's own hull) */
static void shape(J* j, const Solid* s, const V m[4], int whole, int cutp, V plane, int flip)
{
    if (cutp) { if (!near_cut(j, s, m, plane, flip, &j->cut)) return; s = &j->cut; }
    V* v = (V*)take(j, (size_t)s->nv * sizeof(V));
    if (!v) return;
    for (int i = 0; i < s->nv; i++) v[i] = _mm_add_ps(combine(m, s->v[i]), m[3]);

    uint8_t lit[FACES];                                 /* the faces turned to the light */
    if (whole) memset(lit, 1, sizeof lit);
    else {
        const V c0 = cross(m[1], m[2]), c1 = cross(m[2], m[0]), c2 = cross(m[0], m[1]), k = with_w(rcp(dot3(c2, m[2])), _mm_setzero_ps());
        if (j->point) {                                 /* the light's place among the shape's own coordinates */
            V a = c0, b = c1, c = c2, z = _mm_setzero_ps();
            _MM_TRANSPOSE4_PS(a, b, c, z);
            const V t = neg(m[3]), L = j->light;
            const V o = _mm_mul_ps(mad(c, SPLAT(t, 2), mad(b, SPLAT(t, 1), _mm_mul_ps(a, SPLAT(t, 0)))), k);
            const V q[3] = { _mm_mul_ps(a, k), _mm_mul_ps(b, k), _mm_mul_ps(c, k) }, at = _mm_add_ps(combine(q, L), o);
            for (int i = 0; i < s->nf; i++) lit[i] = f0(dot3(s->f[i].plane, at)) - f3(s->f[i].plane) > 0.0f;
        } else {
            const V n[3] = { _mm_mul_ps(c0, k), _mm_mul_ps(c1, k), _mm_mul_ps(c2, k) };
            for (int i = 0; i < s->nf; i++) lit[i] = 0.0f > f0(dot3(combine(n, s->f[i].plane), j->dir));
        }
    }
    for (int i = 0; i < s->nf; i++) {                   /* near_cut()'s closing face of two corners: no face but the edge */
        const Face* f = &s->f[i]; const Corner* c = s->c + f->first;        /* between its two neighbours. Lit like both, so */
        if (f->n < 3) lit[i] = lit[c[0].f] && lit[c[f->n - 1].f];           /* the shadow has a side there if only one is lit */
    }
    const Poly* sides[CORNERS]; const Poly* faces[FACES]; int ns = 0, nf = 0;
    for (int i = 0; i < s->nf; i++) {
        if (!lit[i] || s->f[i].n < 3) continue;
        const Face* f = &s->f[i]; const Corner* c = s->c + f->first;
        const int n = f->n;
        Poly* p = new_poly(j, n);
        if (j->fb) return;
        p->side = 2; p->n = n;
        for (int k = 0; k < n; k++) p->v[k] = &v[c[k].v];
        if (!plane_of(*p->v[0], *p->v[1], *p->v[2], &p->plane)) return;
        faces[nf++] = p;
        if (whole) continue;
        for (int k = 0; k < n; k++) {                   /* an edge of the shadow: the face across it is turned away */
            if (lit[c[k].f]) continue;
            const V* a = &v[c[k].v], * b = &v[c[k + 1 < n ? k + 1 : 0].v];
            V* q = (V*)take(j, 2 * sizeof(V));
            if (!q) return;
            V da = j->dir, db = j->dir;
            if (j->point) {
                da = _mm_sub_ps(*a, j->light); da = _mm_mul_ps(da, rsqrt(dot3(da, da)));
                db = _mm_sub_ps(*b, j->light); db = _mm_mul_ps(db, rsqrt(dot3(db, db)));
            }
            q[0] = mad(da, K1(100000.0f), *a); q[1] = mad(db, K1(100000.0f), *b);
            Poly* e = new_poly(j, 4);
            if (j->fb) return;
            e->side = 1; e->n = 4; e->v[0] = a; e->v[1] = &q[0]; e->v[2] = &q[1]; e->v[3] = b;
            if (!plane_of(*a, q[0], *b, &e->plane)) return;
            if (ns == CORNERS) { j->fb |= FB_SHAPE; return; }
            sides[ns++] = e;
        }
    }
    List* l = new_list(j, ns + nf);
    if (j->fb) return;
    memcpy(l->p, sides, (size_t)ns * sizeof(Poly*)); memcpy(l->p + ns, faces, (size_t)nf * sizeof(Poly*));
    l->n = ns + nf;
    order(l, j->dir);
    add(j, l);
}

/* ==== the command blocks ============================================================================ */
/* room for n bytes more (the last word of a block is the jump's) */
static uint8_t* room(J* j, uint32_t n)
{
    if (!j->nblocks || j->at + n > BLOCK - 4) {
        if (j->nblocks == 64) { j->fb |= FB_MEM; j->at = 0; return j->blocks; }
        if (j->nblocks == j->capblocks) {
            const uint32_t cap = j->capblocks ? 2 * j->capblocks : 8;
            uint8_t* b = (uint8_t*)realloc(j->blocks, cap * BLOCK);
            if (!b) { j->fb |= FB_MEM; j->at = 0; return j->out; }
            j->blocks = b; j->capblocks = cap;
        }
        if (j->nblocks) j->end[j->nblocks - 1] = j->at;
        j->nblocks++; j->at = 0;
    }
    uint8_t* p = j->blocks + (j->nblocks - 1) * BLOCK + j->at;
    j->at += n;
    return p;
}
/* 0x55A0: a shape's faces as triangles; its vertices around `base` */
static void draw(J* j, const Solid* s, const V m[4], V base, uint32_t mode)
{
    if (!j->nblocks) {                                  /* the first: the state they are drawn in */
        if (mode == 1) {
            uint8_t* p = room(j, 8); W32(p, 0x40A68); W32(p + 4, 1);
            p = room(j, 12); W32(p, 0x80A78); W32(p + 4, 0x3F800000u); W32(p + 8, 0x44FA0000u);   /* 1.0, 2000.0 */
        }
        uint8_t* p = room(j, 24);
        W32(p, 0x400C1714); W32(p + 4, 0); W32(p + 8, 0); W32(p + 12, 0); W32(p + 16, 0x41808); W32(p + 20, 5);
    }
    if (j->fb) return;
    const V t = _mm_sub_ps(m[3], base);
    __m128i v[VERTS];                                   /* the whole command: its word, x, y, z */
    for (int i = 0; i < s->nv; i++) {
        const V p = _mm_add_ps(combine(m, s->v[i]), t);
        v[i] = bswap4(_mm_insert_epi32(_mm_castps_si128(_mm_shuffle_ps(p, p, _MM_SHUFFLE(2, 1, 0, 0))), 0xC1500, 0));
    }
    for (int f = 0; f < s->nf; f++) {
        const Corner* c = s->c + s->f[f].first;
        for (int k = 2; k < s->f[f].n; k++) {
            _mm_storeu_si128((__m128i*)(void*)room(j, 16), v[c[0].v]);
            _mm_storeu_si128((__m128i*)(void*)room(j, 16), v[c[k].v]);
            _mm_storeu_si128((__m128i*)(void*)room(j, 16), v[c[k - 1].v]);
            if (j->fb) return;
        }
    }
}

/* ==== (gfx2, 2026-12-19) the blocks as a native list ================================================== */
/* PS3_PC_J216_LIST (default 1; 0 = as before): the light-volume draw the blocks hold (the state words, the vertex
 * cache invalidates, BEGIN triangles, one 0x1500 attribute command per vertex, END, the state back) goes to the engine
 * as a list -- the same (method, value) pairs in the same order, one PCR_OP_REGS: the list's register path hands the
 * attribute words to the dispatcher (rsx_pcr_lists.c, PS3_PC_LIST_IMM) as the walker did -- and the state it leaves
 * (every register's last value, the attributes' current values, in first-touch order) goes with it as the list's
 * final state (rsx_pcr_list_submit_fin). One block remains: the token and RETURN; the walker no longer reads ~4 words
 * a vertex. Anything else in the blocks, or no room, or the engine refuses: the words as before. Not in the check
 * build (PS3_PC_J216=2 reproduces the recordings' blocks). PS3_PC_GFX2_NANCHECK=1: the attribute words are checked
 * for NaN / infinity where the list runs. */
#if !defined(J216_CHECK)
#define J6_FINREG 32
static int s_j6list = -1;
static J216_TLS uint32_t* t_l6; static J216_TLS uint32_t t_l6cap;
static uint64_t s_j6n[3];   /* jobs with blocks: as lists, kept as words */
static int to_list(J* j)
{
    if (__builtin_expect(s_j6list < 0, 0)) {
        const char* e = getenv("PS3_PC_J216_LIST"); s_j6list = !(e && *e == '0');
        fprintf(stderr, "[j216] the light volumes' blocks as native lists: %s (PS3_PC_J216_LIST)\n", s_j6list ? "on" : "off");
    }
    if (!s_j6list || !j->nblocks || !rsx_pcr_lists_on()) return 0;
    __atomic_fetch_add(&s_j6n[0], 1, __ATOMIC_RELAXED);
    uint32_t words = 0;
    for (uint32_t i = 0; i < j->nblocks; i++) words += j->end[i] / 4u;
    const uint32_t need = 3u + 2u * words + 1u;
    if (need > t_l6cap) {
        uint32_t* nb = (uint32_t*)realloc(t_l6, (size_t)need * 4u);
        if (!nb) return 0;
        t_l6 = nb; t_l6cap = need;
    }
    uint32_t* o = t_l6, n = 2;                          /* the REGS header and pair count, filled at the end */
    uint32_t fr[J6_FINREG], fv[J6_FINREG], nf = 0, draws = 0, ret = 0, inb = 0;
    for (uint32_t i = 0; i < j->nblocks && !ret; i++) {
        const uint8_t* d = j->blocks + i * BLOCK;
        const uint32_t e = j->end[i];
        uint32_t p = 0;
        while (p + 4u <= e) {
            const uint32_t w = R32(d + p); p += 4u;
            if (w == 0x00020000u) { ret = 1; break; }   /* RETURN: the stream's end */
            const uint32_t type = w >> 29, cnt = (w >> 18) & 0x7FFu, m = w & 0x1FFCu;
            if ((type != 0u && type != 2u) || (w & 3u) || ((w >> 13) & 7u) || !cnt || p + 4u * cnt > e) goto keep;
            for (uint32_t k = 0; k < cnt; k++) {
                const uint32_t r = type == 0u ? m + 4u * k : m, v = R32(d + p + 4u * k);
                if (r == 0x1808u) { if (v) { if (inb) goto keep; inb = 1; } else { if (!inb) goto keep; inb = 0; draws++; } }
                else if (!(r == 0x1714u || r == 0x0A68u || r == 0x0A78u || r == 0x0A7Cu || (r >= 0x1500u && r < 0x15C0u))) goto keep;
                o[n++] = r; o[n++] = v;
                if (r == 0x1808u || r == 0x1714u) continue;   /* a draw / the vertex cache: no state left */
                uint32_t q = 0;
                while (q < nf && fr[q] != r) q++;
                if (q == nf) { if (nf == J6_FINREG) goto keep; fr[nf++] = r; }
                fv[q] = v;
            }
            p += 4u * cnt;
        }
    }
    if (!ret || inb || !draws) goto keep;
    o[0] = ((uint32_t)PCR_OP_REGS << 24) | (n - 1u); o[1] = (n - 2u) / 2u;
    o[n++] = (uint32_t)PCR_OP_END << 24;
    {
        uint32_t fin[2u + 2u * J6_FINREG], k = 0;
        fin[k++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * nf); fin[k++] = nf;
        for (uint32_t q = 0; q < nf; q++) { fin[k++] = fr[q]; fin[k++] = fv[q]; }
        const uint32_t id = nf ? rsx_pcr_list_submit_fin(o, n, draws, NULL, fin, k) : rsx_pcr_list_submit(o, n, draws);
        if (!id) goto keep;
        uint8_t* b = j->blocks;                         /* block 0: the token, RETURN */
        W32(b, 0x00080100u); W32(b + 4, PCR_TOKEN_MAGIC); W32(b + 8, id); W32(b + 12, 0x00020000u);
        j->nblocks = 1; j->end[0] = 16u; j->at = 16u;
    }
    __atomic_fetch_add(&s_j6n[1], 1, __ATOMIC_RELAXED);
    if (((s_j6n[1] + s_j6n[2]) & 0xFFFFu) == 0u)
        fprintf(stderr, "[j216] last 65536 jobs with blocks: %llu as native lists, %llu kept their PS3 words\n",
                (unsigned long long)s_j6n[1], (unsigned long long)s_j6n[2]);
    return 1;
keep:
    __atomic_fetch_add(&s_j6n[2], 1, __ATOMIC_RELAXED);
    return 0;
}
#endif

/* ==== the job ======================================================================================= */
/* every number one the job can reckon with (xyz: the 4th is not used) */
static inline int sane(V a) { return _mm_movemask_ps(_mm_cmple_ps(_mm_andnot_ps(K1(-0.0f), a), K1(1e30f))) == 15; }
static inline int sane3(V a) { return (_mm_movemask_ps(_mm_cmple_ps(_mm_andnot_ps(K1(-0.0f), a), K1(1e30f))) & 7) == 7; }
/* 0x4700: a shape's geometry */
static int load(J* j, uint32_t ea, int flip, V* lo, V* hi)
{
    Solid* s = &j->solid;
    const uint8_t* h = get(j, ea, 64);
    if (!h) return 0;
    *lo = RQ(h); *hi = RQ(h + 16);
    s->nv = (int)R32(h + 40); s->nc = (int)R32(h + 48); s->nf = (int)R32(h + 56);
    if (s->nv < 0 || s->nv > VERTS / 2 || s->nc < 0 || s->nc > CORNERS / 2 || s->nf < 0 || s->nf > FACES / 2) { j->fb |= FB_SHAPE; return 0; }
    const uint8_t* v = get(j, R32(h + 36), 16u * (uint32_t)s->nv), * c = get(j, R32(h + 44), 8u * (uint32_t)s->nc),
                 * f = get(j, R32(h + 52), 32u * (uint32_t)s->nf);
    if (!v || !c || !f) return 0;
    int ok = sane3(*lo) && sane3(*hi);
    for (int i = 0; i < s->nv; i++) { s->v[i] = RQ(v + 16 * i); ok &= sane3(s->v[i]); }
    for (int i = 0; i < s->nc; i++) {
        s->c[i].v = (int32_t)R32(c + 8 * i); s->c[i].f = (int32_t)R32(c + 8 * i + 4);
        if ((uint32_t)s->c[i].v >= (uint32_t)s->nv || (uint32_t)s->c[i].f >= (uint32_t)s->nf) { j->fb |= FB_SHAPE; return 0; }
    }
    for (int i = 0; i < s->nf; i++) {
        Face* o = &s->f[i];
        o->plane = RQ(f + 32 * i); ok &= sane(o->plane); o->n = (int32_t)R32(f + 32 * i + 16); o->first = (int32_t)R32(f + 32 * i + 20);
        if (o->n < 3 || o->first < 0 || o->n > s->nc || o->first > s->nc - o->n) { j->fb |= FB_SHAPE; return 0; }
        if (!flip) continue;                            /* a mirrored shape: the corners the other way round */
        Corner* q = s->c + o->first;
        for (int a = 0, b = o->n - 1; a < b; a++, b--) { const int32_t t = q[a].v; q[a].v = q[b].v; q[b].v = t; }
        for (int a = 0, b = o->n - 2; a < b; a++, b--) { const int32_t t = q[a].f; q[a].f = q[b].f; q[b].f = t; }
    }
    if (!ok) { j->fb |= FB_SHAPE; return 0; }
    return 1;
}

/* 0x5000 / 0x5360: the shapes by their word 1, the biggest first: the game's quicksort, step by step (equal ones stay in
 * the order it leaves them in) */
typedef struct { float key; uint16_t i; } Key;
static void sort_shapes(Key* b, int n)
{
#define LESS(x, y) ((y).key > (x).key)                  /* x goes behind y */
    while (n > 1) {
        int lo = 0;
        if (n == 2) { if (LESS(b[0], b[1])) { const Key t = b[0]; b[0] = b[1]; b[1] = t; } }
        else {
            const int mid = n >> 1, last = n - 1;
            int p;
            if (LESS(b[mid], b[0])) p = LESS(b[last], b[0]) ? (LESS(b[mid], b[last]) ? last : mid) : 0;
            else p = LESS(b[0], b[last]) ? (LESS(b[last], b[mid]) ? last : mid) : 0;
            const Key piv = b[p]; b[p] = b[last];
            int hi = last;
            while (hi > lo) {
                if (!LESS(b[lo], piv)) { lo++; continue; }
                if (!LESS(b[hi - 1], piv)) { const Key t = b[lo]; b[lo] = b[hi - 1]; b[hi - 1] = t; lo++; }
                hi--;
            }
            b[last] = b[lo]; b[lo] = piv;
        }
        if (n - lo > lo) { sort_shapes(b, lo); b += lo + 1; n -= lo + 1; }
        else { sort_shapes(b + lo + 1, n - lo - 1); n = lo; }
    }
#undef LESS
}

static int body216(J* j, wws_njob* nj)
{
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 24 || (b->size & 7u) || b->size > 64 || !nj->params || nj->params_len < 4) { j->fb = FB_LIST; return 0; }
    const uint8_t* l = get(j, b->ea, b->size);
    if (!l) return 0;
    uint32_t ea[4], size[4], ne = 0;
    for (uint32_t o = 0; o < b->size && ne < 4; o += 8) if (R32(l + o) & 0x7FFFu) { size[ne] = R32(l + o) & 0x7FFFu; ea[ne++] = R32(l + o + 4); }
    if (ne < 3 || size[0] != 96) { j->fb = FB_LIST; return 0; }
    const uint8_t* H = get(j, ea[0], 96);
    if (!H) return 0;
    const uint32_t mode = R32(H), planes = R32(H + 12);
    const uint32_t ip = planes ? 1 : 0;                 /* the list has no planes when there are none */
    if (ne != 3 + ip || planes > NODES || (planes && size[1] < 32 * planes) || size[ne - 1] < 4) { j->fb = FB_LIST; return 0; }
    const uint8_t* P = get(j, ea[ip], 32 * planes), * endp = get(j, ea[ne - 1], 4);
    if (!P || !endp) return 0;
    const uint32_t first = R32(H + 4);
    const int32_t n1 = (int32_t)(R32(H + 8) - first) >> 6, n0 = (int32_t)(R32(endp) - first) >> 6;
    const int32_t n = n0 < n1 ? n0 : n1;
    if (n > SHAPES || (n > 0 && size[ip + 1] < 64u * (uint32_t)n)) { j->fb = FB_LIST; return 0; }
    const uint8_t* rec = get(j, ea[ip + 1], n > 0 ? 64u * (uint32_t)n : 0);
    if (!rec) return 0;

    const int own = H[83] != 0;                         /* the last plane goes in last, on the negative side of the others */
    if (own && !planes) { j->fb = FB_LIST; return 0; }
    const int cutp = H[80] != 0, show = H[82] != 0, whole = mode == 3;
    j->point = H[81] == 0; j->light = RQ(H + 16); j->dir = RQ(H + 32);
    j->cap = own ? NODES - 1 : NODES;
    int ok = (whole || sane3(j->point ? j->light : j->dir)) && (!cutp || sane(RQ(H + 64))) && (!show || sane3(RQ(H + 48)));   /* what is not used may hold NaNs */
    for (uint32_t i = 0; i < planes; i++) ok &= sane(RQ(P + 32 * i));
    if (!ok) { j->fb = FB_SHAPE; return 0; }
    const int np = (int)planes - own;
    for (int i = 0; i < np; i++) {                      /* the light's planes: each on the positive side of the one before */
        Node* nd = &j->node[j->count++];
        nd->plane = RQ(P + 32 * i); nd->neg = 0; nd->pos = i + 1 < np;
    }
    Key key[SHAPES];
    for (int i = 0; i < n; i++) { key[i].key = f0(_mm_shuffle_ps(RQ(rec + 64 * i), RQ(rec + 64 * i), 1)); key[i].i = (uint16_t)i; }
    sort_shapes(key, n);
    const V nearp = RQ(H + 64), base = RQ(H + 48);
    uint32_t done = 0;
    for (int i = 0; i < n && !j->fb; i++) {
        const uint8_t* r = rec + 64 * key[i].i;
        V m[4] = { RQ(r + 16), RQ(r + 32), RQ(r + 48), _mm_setr_ps(0, 0, 0, 1) }, lo, hi;
        _MM_TRANSPOSE4_PS(m[0], m[1], m[2], m[3]);
        const int flip = r[8] != 0;
        if (!sane(m[0]) || !sane(m[1]) || !sane(m[2]) || !sane(m[3])) { j->fb |= FB_SHAPE; break; }
        take_none(j);
        if (!load(j, R32(r), flip, &lo, &hi)) break;
        if (!whole) {                                   /* 0x9D50: its box */
            const V mid = _mm_mul_ps(_mm_add_ps(lo, hi), K1(0.5f)), c = _mm_add_ps(combine(m, mid), m[3]), h = _mm_sub_ps(hi, mid);
            const V sign = K1(-0.0f), a[3] = { _mm_andnot_ps(sign, m[0]), _mm_andnot_ps(sign, m[1]), _mm_andnot_ps(sign, m[2]) };
            const V e = mad(a[2], SPLAT(h, 2), mad(a[0], SPLAT(h, 0), _mm_mul_ps(a[1], SPLAT(h, 1))));
            if (!visible(j, _mm_sub_ps(c, e), _mm_add_ps(c, e))) continue;
        }
        shape(j, &j->solid, m, whole, cutp, nearp, flip);
        if (j->full) break;
        done++;
        if (!whole && show) draw(j, &j->solid, m, base, mode);
    }
    if (j->fb) return 0;
    if (own) {
        Node* nd;
        if (planes >= 2) {                              /* between its last plane and what followed it */
            Node* last = &j->node[planes - 2];
            nd = &j->node[j->count];
            nd->pos = last->pos ? (int)planes - 2 + last->pos - j->count : 0;
            last->pos = j->count - ((int)planes - 2);
            j->count++;
        } else {                                        /* 0x4570: before all others */
            memmove(j->node + 1, j->node, (size_t)j->count * sizeof(Node));
            nd = &j->node[0]; nd->pos = 1; j->count++;
        }
        nd->plane = RQ(P + 32 * (planes - 1)); nd->neg = 0;
    }
    if (j->nblocks) {
        uint8_t* p = room(j, 8); W32(p, 0x41808); W32(p + 4, 0);
        if (mode == 1) { p = room(j, 8); W32(p, 0x40A68); W32(p + 4, 0); }
        W32(j->blocks + (j->nblocks - 1) * BLOCK + j->at, 0x20000); j->at += 4;   /* the word kept free */
        if (j->fb) return 0;
        j->end[j->nblocks - 1] = j->at;
#if !defined(J216_CHECK)
        to_list(j);
#endif
    }

    /* all is known: the ring's blocks (0x99F0), then the tree */
    uint32_t start = 0, at = 0;
    const uint32_t ring_ea = R32(H + 84), io = R32(H + 88), top = R32(H + 92);
    for (uint32_t i = 0; i <= j->nblocks && j->nblocks; i++) {
        uint32_t to = 0;
        if (i < j->nblocks) { to = nj->atomic_add(nj, ring_ea, BLOCK); if (to + BLOCK > top) to = top - BLOCK; }
        if (!i) start = to;
        else {                                          /* the block before: on to this one, or a jump to it */
            uint8_t* p = j->blocks + (i - 1) * BLOCK; const uint32_t e = j->end[i - 1];
            if (i < j->nblocks && at + BLOCK == to) { memset(p + e, 0, BLOCK - e); nj->put(nj, at, p, BLOCK, NULL); }
            else {
                uint32_t k = e;
                if (i < j->nblocks) { W32(p + e, (io + to) | 0x20000000u); k += 4; }
                uint8_t dc[BLOCK]; memset(dc, 0, k); memset(dc + k, 1, BLOCK - k); memset(p + k, 0, BLOCK - k);
                nj->put(nj, at, p, BLOCK, dc);
            }
        }
        at = to;
    }
    const uint32_t bytes = (32u * (uint32_t)j->count + 143u) & ~127u;
    uint8_t* o = j->out;
    W32(o, 0); W32(o + 4, done); W32(o + 8, start); W32(o + 12, (uint32_t)j->count);
    memset(j->dc, 0, bytes); memset(j->dc, 1, 4);
    for (int i = 0; i < j->count; i++) {
        uint8_t* p = o + 16 + 32 * i; const Node* nd = &j->node[i];
        _mm_storeu_si128((__m128i*)(void*)p, bswap4(_mm_castps_si128(nd->plane)));
        W32(p + 16, (uint32_t)nd->neg); W32(p + 20, (uint32_t)nd->pos); W32(p + 24, 0); W32(p + 28, 0);
        memset(j->dc + 16 + 32 * i + 24, 1, 8);
    }
    const uint32_t used = 16 + 32u * (uint32_t)j->count;
    memset(o + used, 0, bytes - used); memset(j->dc + used, 1, bytes - used);
    nj->put(nj, R32(nj->params), o, bytes, j->dc);
    return 1;
}

int wws_216_run_check(wws_njob* nj);
#if defined(J216_CHECK)
int wws_216_run_check(wws_njob* nj)
#else
static int run216(wws_njob* nj)
#endif
{
#if !defined(J216_CHECK)
    static int s_check = -1;
    if (s_check < 0) { const char* e = getenv("PS3_PC_J216"); s_check = e && *e == '2'; }
    if (s_check) return wws_216_run_check(nj);
#endif
    /* the SPU threads' float mode (rounding towards 0, no denormals) */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    if (!t_j) {
        t_j = (J*)_mm_malloc(sizeof(J), 16);
        if (t_j) memset(t_j, 0, sizeof(J));
    }
    int r = 0;
    if (!t_j) nj->fallback = FB_MEM;
    else {
        J* j = t_j;
        j->nj = nj; j->fb = j->bad_ea = j->bad_size = 0; j->count = j->full = 0; j->nblocks = j->at = 0;
        r = body216(j, nj);
        if (!r) { nj->fallback = j->fb; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; }
    }
    _mm_setcsr(csr);
    return r;
}
#if !defined(J216_CHECK)
const wws_nmod wws_nmod_216 = { 216, "light volumes", run216, NULL,
#if defined(J216_V3)
    NULL,
#else
    s_reasons,
#endif
    0x2u };
#endif
#if defined(J216_V3) && defined(__clang__)
#pragma clang attribute pop
#endif
