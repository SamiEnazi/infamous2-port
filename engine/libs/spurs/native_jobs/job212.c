/* job212.c -- job module 212 (jobmod_87c8e5f63136_e2f28), the meshes a light reaches, as a PC function on guest
 * memory (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * One job = one light (or one view of it). The game hands it the light's volume and a list of scene instances; the
 * job walks the instances' scene trees, finds the sub-meshes whose boxes touch the volume and writes a 64-byte
 * record for each: the sub-mesh, its size on screen and its world matrix.
 *
 * The input (buffer set 1, a DMA list: header, planes, items, back to back):
 *   header, 0xA0 bytes: +0x00 the eye, +0x10 the second eye, +0x20 the second matrix (a mirrored view), +0x60 a view
 *   axis, +0x70 the light's kind (0, 1 planes; 2 planes, twice: as it is and through the second matrix; 3 a sphere),
 *   +0x74 the planes' count, +0x78 the items' bytes, +0x7C the weight of z in the range test, +0x80 the parallel
 *   view's area, +0x84 the least size kept, +0x88 the sphere's radius, +0x8C the output cursor's address, +0x90 the
 *   output's end, +0x94 a parallel view;
 *   planes, 32 bytes: normal and distance, +0x10 where to go from outside (w0) and from inside (w1), in planes;
 *   items, a byte code (the same scene-tree code jobs 204 and 210 read), each item's length by its first byte.
 * The walk (walk()) keeps a stack of lists still to read, each with its matrix; a list is read last in, first out,
 * but the next one is taken off the stack before the current one is read (the SPU job's double buffer): the order of
 * the records follows from it. A leaf names an object and one of its sub-meshes; the records come out sorted by
 * object (first seen first).
 *
 * Differences from the SPU job: plain IEEE floats (a size in its last digits);
 * bytes 9..15 of a record, which the SPU job leaves as old local store, are 0. Everything is computed before
 * anything is written, so a decline leaves nothing behind.
 *
 * One build, SSE4.1, for every CPU (an AVX2 / FMA3 one was 5 to 10% slower). PS3_NATIVE_J212=0: off (the SPU job runs). */
#include "guard.h"
#include "../wws_njob.h"
#include <immintrin.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#pragma clang attribute push(__attribute__((target("sse4.1"))), apply_to = function)

#if defined(_WIN32)
#define J12_TLS __declspec(thread)
#else
#define J12_TLS __thread
#endif

typedef __m128 F4;
typedef struct { F4 r[4]; } M4;            /* rows: p' = x r0 + y r1 + z r2 + r3 */
typedef struct { F4 mn, mx; } Box;

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline float RF(const uint8_t* p) { const uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static inline __m128i bswap4(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline F4 LQ(const uint8_t* p) { return _mm_castsi128_ps(bswap4(_mm_loadu_si128((const __m128i*)p))); }
static inline F4 LXYZ(const uint8_t* p)    /* three floats at p, lane 3 = 0 */
{
    int z; memcpy(&z, p + 8, 4);
    return _mm_castsi128_ps(bswap4(_mm_insert_epi32(_mm_loadl_epi64((const __m128i*)p), z, 2)));
}
static inline void SQ(uint8_t* p, F4 v) { _mm_storeu_si128((__m128i*)p, bswap4(_mm_castps_si128(v))); }
#define SPL(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))
static inline F4 MADD(F4 a, F4 b, F4 c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
static inline F4 fabs4(F4 a) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), a); }
static inline float sum3(F4 v) { return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(v, SPL(v, 1)), SPL(v, 2))); }
static inline F4 dir(F4 v, const M4* m) { return MADD(SPL(v, 2), m->r[2], MADD(SPL(v, 1), m->r[1], _mm_mul_ps(SPL(v, 0), m->r[0]))); }

/* why a job was handed back */
enum { FB_LIST = 1, FB_EA = 2, FB_KIND = 4, FB_PLANES = 8, FB_CODE = 16, FB_BONE = 32, FB_MEM = 64 };
static const char* const s_reasons[] = { "LIST", "EA", "KIND", "PLANES", "CODE", "BONE", "MEM", NULL };

#define MAX_PLANES 64
#define MAX_STACK  384        /* the SPU job's stack; a list past it is not read */
#define MAX_LEAVES 300        /* its leaf list; a leaf past it is not drawn */
#define MAX_LISTS  0x10000    /* lists and bytes read in one job: lists that lead back to themselves end here */
#define MAX_READ   0x2000000
#define MAX_SUB    0xFFFFu
#define IN_BYTES   0x8000     /* set 1's buffer in the SPU job is smaller */

typedef struct { M4 m; uint32_t id, ea, size, ident; } List;
typedef struct { uint32_t obj, sub; } Leaf;
typedef struct { F4 c0, c1, c2; uint32_t sub_ea, second; float lod; } Out;

typedef struct J {
    uint8_t in[IN_BYTES];
    GUARD(in)
    wws_njob* nj;
    uint32_t fb;
    /* the volume */
    uint32_t kind;
    F4 eye, eye2, axis;
    M4 m2;
    float zweight, area, least, radius;
    int parallel;
    uint32_t nplanes, tail;                /* tail: the plane after the first four, or ~0 = there is none */
    F4 PX, PY, PZ, PD;                     /* the chain's first four planes */
    F4 pl[MAX_PLANES];
    uint32_t pin[MAX_PLANES], pout[MAX_PLANES];
    uint32_t nstack, nleaf, nobj;
    List st[MAX_STACK];
    GUARD(st)
    Leaf leaf[MAX_LEAVES];
    GUARD(leaf)
    uint32_t obj[MAX_LEAVES];
    GUARD(obj)
    Out out[2 * MAX_LEAVES];
    GUARD(out)
} J;

static void fail(J* j, uint32_t why, uint32_t ea, uint32_t size)
{
    if (!j->fb) { j->nj->bad_ea = ea; j->nj->bad_size = size; }
    j->fb |= why;
}
static inline const uint8_t* rd(J* j, uint32_t ea, uint32_t size)
{
    const uint8_t* p = j->nj->read(j->nj, ea, size);
    if (__builtin_expect(!p, 0)) fail(j, FB_EA, ea, size);
    return p;
}

/* ---- boxes against the volume ------------------------------------------------------------------- */

/* 1 = some of the box is inside the planes */
static int planes_hit(J* j, const Box* b)
{
    if (!j->nplanes) return 1;
    /* the first four in one go: a box is out when its farthest corner along a normal is behind the plane */
    const F4 sx = _mm_blendv_ps(SPL(b->mx, 0), SPL(b->mn, 0), j->PX);
    const F4 sy = _mm_blendv_ps(SPL(b->mx, 1), SPL(b->mn, 1), j->PY);
    const F4 sz = _mm_blendv_ps(SPL(b->mx, 2), SPL(b->mn, 2), j->PZ);
    const F4 far4 = MADD(j->PZ, sz, MADD(j->PY, sy, _mm_mul_ps(j->PX, sx)));
    if (_mm_movemask_ps(_mm_cmpgt_ps(j->PD, far4))) return 0;
    uint32_t p = j->tail;
    if (p == ~0u) return 1;
    /* the rest is a tree: behind a plane, its "outside" branch is an alternative volume */
    uint32_t todo[MAX_PLANES], n = 0;
    for (uint32_t guard = 0; guard < 4096; guard++) {
        const F4 nrm = j->pl[p];
        const float d = _mm_cvtss_f32(SPL(nrm, 3));
        const float hi = sum3(_mm_mul_ps(nrm, _mm_blendv_ps(b->mx, b->mn, nrm)));
        if (d > hi) {
            if (j->pout[p]) { p += j->pout[p]; continue; }
            if (!n) return 0;
            p = todo[--n];
            continue;
        }
        const float lo = sum3(_mm_mul_ps(nrm, _mm_blendv_ps(b->mn, b->mx, nrm)));
        if (!(lo > d) && j->pout[p] && n < MAX_PLANES) todo[n++] = p + j->pout[p];
        if (!j->pin[p]) return 1;
        p += j->pin[p];
    }
    fail(j, FB_PLANES, 0, p);
    return 0;
}
static inline int sphere_hit(const J* j, const Box* b)
{
    const F4 d = _mm_sub_ps(j->eye, _mm_max_ps(b->mn, _mm_min_ps(j->eye, b->mx)));
    return j->radius > 0.0f && sum3(_mm_mul_ps(d, d)) < j->radius * j->radius;
}
static inline Box box_of(F4 c, F4 e, const M4* m)
{
    const F4 cc = _mm_add_ps(dir(c, m), m->r[3]);
    const F4 ee = MADD(SPL(e, 2), fabs4(m->r[2]), MADD(SPL(e, 0), fabs4(m->r[0]), _mm_mul_ps(SPL(e, 1), fabs4(m->r[1]))));
    return (Box){ _mm_sub_ps(cc, ee), _mm_add_ps(cc, ee) };
}
static inline Box box_move(const Box* b, const M4* m)
{
    const F4 c = _mm_mul_ps(_mm_add_ps(b->mn, b->mx), _mm_set1_ps(0.5f));
    return box_of(c, _mm_sub_ps(b->mx, c), m);
}
static inline int hit(J* j, const Box* b)
{
    if (j->kind == 3) return sphere_hit(j, b);
    if (planes_hit(j, b)) return 1;
    if (j->kind != 2) return 0;
    const Box b2 = box_move(b, &j->m2);
    return planes_hit(j, &b2);
}
/* an item's packed box (8 bytes: shift, signed x y z centre; shift, x y z half size) through m, against the volume */
static inline int item_hit(J* j, const uint8_t* p, const M4* m)
{
    const __m128i v = _mm_loadl_epi64((const __m128i*)p);
    const __m128i c = _mm_sll_epi32(_mm_cvtepi8_epi32(_mm_srli_si128(v, 1)), _mm_cvtsi32_si128(p[0] & 63));
    const __m128i e = _mm_sll_epi32(_mm_cvtepu8_epi32(_mm_srli_si128(v, 5)), _mm_cvtsi32_si128(p[4] & 63));
    const Box b = box_of(_mm_cvtepi32_ps(c), _mm_cvtepi32_ps(e), m);
    return hit(j, &b);
}

/* ---- the scene walk ------------------------------------------------------------------------------ */

static inline void push(J* j, const M4* m, uint32_t ident, uint32_t id, uint32_t ea, uint32_t size)
{
    if (!size || j->nstack >= MAX_STACK) return;
    List* l = &j->st[j->nstack++];
    l->m = *m; l->ident = ident; l->id = id; l->ea = ea; l->size = size;
}
static const uint8_t s_len[21] = { 0, 12, 16, 12, 16, 24, 24, 8, 8, 4, 24, 72, 20, 28, 28, 12, 8, 16, 8, 24, 8 };

static void leaf(J* j, uint32_t id, uint32_t sub)
{
    if (j->nleaf >= MAX_LEAVES) return;
    uint32_t k = j->nobj;
    while (k && j->obj[k - 1] != id) k--;                 /* most often the last one */
    if (!k) { j->obj[j->nobj++] = id; k = j->nobj; }
    j->leaf[j->nleaf++] = (Leaf){ k - 1, sub };
}

/* one list. m: its matrix (ident: it is the identity); id: the object its leaves belong to */
static void list_run(J* j, const uint8_t* p, uint32_t size, const M4* m, uint32_t ident, uint32_t id)
{
    uint32_t o = 0;
    while (o < size) {
        const uint8_t* c = p + o;
        const uint32_t op = c[0];
        if (op > 20 || o + (op ? s_len[op] : 4u) > size) { fail(j, FB_CODE, op, size - o); return; }
        switch (op) {
        case 0: {                                         /* skip */
            const uint32_t n = R16(c + 2);
            if (!n) { fail(j, FB_CODE, op, 0); return; }
            o += n;
            continue;
        }
        case 1:                                           /* a box over the items after it */
            o += 12;
            if (!item_hit(j, c + 4, m)) o += R16(c + 2);
            continue;
        case 2:                                           /* a box and its list */
            if (R16(c + 2) && item_hit(j, c + 4, m)) push(j, m, ident, id, R32(c + 12), R16(c + 2));
            break;
        case 8:                                           /* a leaf: a sub-mesh of the object */
            leaf(j, id, R32(c + 4));
            break;
        case 11: {                                        /* an instance: object, matrix, box, list */
            const uint32_t n = R16(c + 2);
            if (!n) break;
            M4 w;
            w.r[0] = LXYZ(c + 16); w.r[1] = LXYZ(c + 28); w.r[2] = LXYZ(c + 40); w.r[3] = LXYZ(c + 52);
            if (!ident) {
                w.r[0] = dir(w.r[0], m); w.r[1] = dir(w.r[1], m); w.r[2] = dir(w.r[2], m);
                w.r[3] = _mm_add_ps(dir(w.r[3], m), m->r[3]);
            }
            if (c[1] && !item_hit(j, c + 64, &w)) break;
            push(j, &w, 0, R32(c + 12), R32(c + 4), n);
            break;
        }
        case 15:                                          /* a list of 512 bytes */
            if (R32(c + 8)) push(j, m, ident, id, R32(c + 8), 512);
            break;
        case 16:                                          /* a list */
            push(j, m, ident, id, R32(c + 4), R16(c + 2));
            break;
        case 18:                                          /* a list of c[3] items of c[1] bytes and an end */
            if (R32(c + 4)) push(j, m, ident, id, R32(c + 4), (uint32_t)c[3] * c[1] + 8u);
            break;
        case 19: {                                        /* one list near the eye, another far from it */
            const F4 ce = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32((int16_t)R16(c + 2), (int16_t)R16(c + 4), (int16_t)R16(c + 6), 0)),
                                     _mm_set1_ps(4.0f));
            F4 d = _mm_sub_ps(_mm_add_ps(dir(ce, m), m->r[3]), j->eye);
            d = _mm_mul_ps(d, _mm_setr_ps(1.0f, 1.0f, j->zweight, 1.0f));
            const float r = RF(c + 8);
            const int nearby = r * r > sum3(_mm_mul_ps(d, d));
            push(j, m, ident, id, R32(c + (nearby ? 12 : 16)), R16(c + (nearby ? 20 : 22)));
            break;
        }
        case 20:                                          /* a list for the mirrored view only */
            if (j->kind == 2) push(j, m, ident, id, R32(c + 4), R16(c + 2));
            break;
        default: break;                                   /* the other jobs' items */
        }
        o += s_len[op];
    }
}

static void walk(J* j, const uint8_t* items, uint32_t size)
{
    M4 I;
    I.r[0] = _mm_setr_ps(1, 0, 0, 0); I.r[1] = _mm_setr_ps(0, 1, 0, 0); I.r[2] = _mm_setr_ps(0, 0, 1, 0); I.r[3] = _mm_setr_ps(0, 0, 0, 1);
    list_run(j, items, size, &I, 1, 0);
    List cur, next;
    int have = 0;
    uint32_t lists = 0, bytes = 0;
    while (!j->fb) {
        if (have) cur = next;
        else if (j->nstack) cur = j->st[--j->nstack];
        else break;
        have = j->nstack != 0;
        if (have) next = j->st[--j->nstack];
        if (++lists > MAX_LISTS || (bytes += cur.size) > MAX_READ) { fail(j, FB_CODE, cur.ea, lists); return; }
        const uint8_t* p = rd(j, cur.ea, cur.size);
        if (!p) return;
        list_run(j, p, cur.size, &cur.m, cur.ident, cur.id);
    }
}

/* ---- the leaves in object order ------------------------------------------------------------------ */

/* The SPU job sorts with its library's std::sort on the object's number. Up to 32 leaves that is an insertion sort
 * (equal ones keep their order); past it the quicksort below (median of nine, equal elements gathered round the
 * pivot), whose order of equal leaves is the order of the records. */
#define LT(a, b) ((a)->obj < (b)->obj)
static inline void sw(Leaf* a, Leaf* b) { const Leaf t = *a; *a = *b; *b = t; }
static void ins(Leaf* f, Leaf* l)
{
    for (Leaf* i = f + 1; i < l; i++) {
        const Leaf v = *i;
        Leaf* k = i;
        while (k > f && v.obj < k[-1].obj) { *k = k[-1]; k--; }
        *k = v;
    }
}
static void med3(Leaf* a, Leaf* b, Leaf* c)
{
    if (LT(b, a)) sw(b, a);
    if (LT(c, b)) sw(c, b);
    if (LT(b, a)) sw(b, a);
}
static void sort_leaves(Leaf* f, Leaf* l)
{
    while (l - f > 32) {
        Leaf *mid = f + (l - f) / 2, *e = l - 1;
        if (e - f > 40) {
            const ptrdiff_t s = (e - f + 1) / 8;
            med3(f, f + s, f + 2 * s); med3(mid - s, mid, mid + s); med3(e - 2 * s, e - s, e); med3(f + s, mid, e - s);
        } else med3(f, mid, e);
        Leaf *pf = mid, *pl = mid + 1;
        while (f < pf && pf[-1].obj == pf->obj) --pf;
        while (pl < l && pl->obj == pf->obj) ++pl;
        Leaf *gf = pl, *gl = pf;
        for (;;) {
            for (; gf < l; ++gf) {
                if (LT(pf, gf)) continue;
                if (LT(gf, pf)) break;
                sw(pl++, gf);
            }
            for (; f < gl; --gl) {
                if (LT(gl - 1, pf)) continue;
                if (LT(pf, gl - 1)) break;
                sw(--pf, gl - 1);
            }
            if (gl == f && gf == l) break;
            if (gl == f) {
                if (pl != gf) sw(pf, pl);
                ++pl;
                sw(pf++, gf++);
            } else if (gf == l) {
                if (--gl != --pf) sw(gl, pf);
                sw(pf, --pl);
            } else sw(gf++, --gl);
        }
        if (pf - f < l - pl) { sort_leaves(f, pf); f = pl; }
        else { sort_leaves(pl, l); l = pf; }
    }
    ins(f, l);
}

/* ---- the records --------------------------------------------------------------------------------- */

/* is the box big enough from `eye`; *lod = its size over its distance (a parallel view: its depth) */
static inline int big_enough(const J* j, F4 eye, const Box* b, float* lod)
{
    const F4 s = _mm_sub_ps(b->mx, b->mn), mid = _mm_mul_ps(_mm_add_ps(b->mn, b->mx), _mm_set1_ps(0.5f));
    const float size = sum3(_mm_mul_ps(s, s));
    if (j->parallel) {
        if (0.01f > size / j->area) return 0;
        *lod = sum3(_mm_mul_ps(mid, j->axis));
        return 1;
    }
    const F4 d = _mm_sub_ps(eye, mid);
    *lod = size / sum3(_mm_mul_ps(d, d));
    return !(j->least > *lod);
}
static inline void record(Out* o, uint32_t sub_ea, float lod, uint32_t second, const M4* m)
{
    const F4 a = _mm_unpacklo_ps(m->r[0], m->r[2]), b = _mm_unpacklo_ps(m->r[1], m->r[3]);
    const F4 c = _mm_unpackhi_ps(m->r[0], m->r[2]), d = _mm_unpackhi_ps(m->r[1], m->r[3]);
    o->sub_ea = sub_ea; o->lod = lod; o->second = second;
    o->c0 = _mm_unpacklo_ps(a, b); o->c1 = _mm_unpackhi_ps(a, b); o->c2 = _mm_unpacklo_ps(c, d);
}
/* the sub-meshes of the sorted leaves; the number of records in j->out */
static uint32_t records(J* j)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < j->nleaf; ) {
        const uint32_t ob = j->leaf[i].obj;
        uint32_t e = i + 1, top = j->leaf[i].sub;
        for (; e < j->nleaf && j->leaf[e].obj == ob; e++) if (j->leaf[e].sub > top) top = j->leaf[e].sub;
        if (top > MAX_SUB) { fail(j, FB_CODE, j->obj[ob], top); return 0; }
        /* the object: +0x18 world matrices (its own, then each bone's) at +0x1C, +0x30 the mesh, +0x34 a byte
         * for each sub-mesh, nonzero = hidden */
        const uint8_t* O = rd(j, j->obj[ob], 64);
        if (!O) return 0;
        const uint32_t nmat = R32(O + 0x18) > 5 ? 5 : R32(O + 0x18), mat_ea = R32(O + 0x1C);
        const uint8_t* hidden = rd(j, R32(O + 0x34), top + 1);
        const uint8_t* mesh = rd(j, R32(O + 0x30) + 96, 4);
        if (!hidden || !mesh) return 0;
        const uint32_t subs = R32(mesh);
        for (; i < e; i++) {
            const uint32_t s = j->leaf[i].sub;
            if (hidden[s]) continue;
            const uint8_t* S = rd(j, subs + s * 64u, 64);
            if (!S) return 0;
            const uint32_t bone = R32(S + 32) + 1u;                /* 0 (-1 in the mesh) = the object's own matrix */
            if (bone >= nmat) { fail(j, FB_BONE, j->obj[ob], bone); return 0; }
            const uint8_t* B = rd(j, mat_ea + bone * 64u, 64);
            if (!B) return 0;
            M4 w;
            for (int k = 0; k < 4; k++) w.r[k] = LQ(B + 16 * k);
            const Box b0 = { LQ(S), LQ(S + 16) };
            const Box b = box_move(&b0, &w);
            float lod;
            if (big_enough(j, j->eye, &b, &lod)) record(&j->out[n++], subs + s * 64u, lod, 0, &w);
            if (j->kind == 2 && big_enough(j, j->eye2, &b, &lod)) {
                M4 w2;
                for (int k = 0; k < 3; k++) w2.r[k] = dir(w.r[k], &j->m2);
                w2.r[3] = _mm_add_ps(dir(w.r[3], &j->m2), j->m2.r[3]);
                record(&j->out[n++], subs + s * 64u, lod, 1, &w2);
            }
        }
    }
    return n;
}

/* ---- the job ------------------------------------------------------------------------------------- */

static int decline(J* j) { j->nj->fallback = j->fb; return 0; }

static int run_job(wws_njob* nj)
{
    static J12_TLS J* t_j;
    if (!t_j) {
        t_j = (J*)_mm_malloc(sizeof(J), 64);
        if (!t_j) { nj->fallback = FB_MEM; return 0; }
    }
    J* j = t_j;
    GUARD_ON(j, in); GUARD_ON(j, st); GUARD_ON(j, leaf); GUARD_ON(j, obj); GUARD_ON(j, out);
    j->nj = nj; j->fb = 0; j->nstack = j->nleaf = j->nobj = 0;

    /* the input, back to back as the job reads it */
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 8 || (b->size & 7u) || b->size > 256) { fail(j, FB_LIST, b->ea, b->size); return decline(j); }
    const uint8_t* l = rd(j, b->ea, b->size);
    if (!l) return decline(j);
    uint32_t got = 0;
    for (uint32_t o = 0; o < b->size; o += 8) {
        const uint32_t sz = R32(l + o) & 0x7FFFu, ea = R32(l + o + 4);
        if (!sz) continue;
        if ((ea & 15u) || got + sz + 15u > IN_BYTES) { fail(j, FB_LIST, ea, sz); return decline(j); }
        const uint8_t* p = rd(j, ea, sz);
        if (!p) return decline(j);
        memcpy(j->in + got, p, sz);
        got = (got + sz + 15u) & ~15u;
    }
    const uint8_t* H = j->in;
    if (got < 0xA0) { fail(j, FB_LIST, b->ea, got); return decline(j); }
    const uint32_t np = R32(H + 0x74), nitems = R32(H + 0x78);
    j->kind = R32(H + 0x70);
    if (j->kind > 3) { fail(j, FB_KIND, b->ea, j->kind); return decline(j); }
    if (np > MAX_PLANES || nitems > IN_BYTES || 0xA0u + np * 32u + nitems > got) { fail(j, FB_LIST, np, nitems); return decline(j); }
    j->eye = LQ(H); j->eye2 = LQ(H + 0x10); j->axis = LQ(H + 0x60);
    for (int k = 0; k < 4; k++) j->m2.r[k] = LQ(H + 0x20 + 16 * k);
    j->zweight = RF(H + 0x7C); j->area = RF(H + 0x80); j->least = RF(H + 0x84); j->radius = RF(H + 0x88);
    j->parallel = H[0x94] != 0;
    const uint32_t cursor = R32(H + 0x8C), end = R32(H + 0x90);

    j->nplanes = np;
    if (np) {
        for (uint32_t k = 0; k < np; k++) {
            const uint8_t* P = H + 0xA0 + 32 * k;
            j->pl[k] = LQ(P); j->pout[k] = R32(P + 16); j->pin[k] = R32(P + 20);
            if ((uint64_t)k + j->pout[k] >= np || (uint64_t)k + j->pin[k] >= np) { fail(j, FB_PLANES, k, np); return decline(j); }
        }
        uint32_t at[4], p = 0;
        for (int k = 0; k < 4; k++) { at[k] = p; p += j->pin[p]; }
        j->PX = j->pl[at[0]]; j->PY = j->pl[at[1]]; j->PZ = j->pl[at[2]]; j->PD = j->pl[at[3]];
        _MM_TRANSPOSE4_PS(j->PX, j->PY, j->PZ, j->PD);
        j->tail = p == at[3] ? ~0u : p;
    }

    walk(j, H + 0xA0 + np * 32u, nitems);
    if (j->fb) return decline(j);

    uint32_t n = 0;
    if (j->nleaf) {
        /* objects with their "off" bit set go: the last leaf takes the place */
        uint8_t off[MAX_LEAVES];
        for (uint32_t k = 0; k < j->nobj; k++) {
            const uint8_t* O = rd(j, j->obj[k], 64);
            if (!O) return decline(j);
            off[k] = O[0] >> 7;
        }
        for (uint32_t i = 0; i < j->nleaf; ) {
            if (off[j->leaf[i].obj]) j->leaf[i] = j->leaf[--j->nleaf];
            else i++;
        }
        sort_leaves(j->leaf, j->leaf + j->nleaf);
        n = records(j);
        if (n) rd(j, cursor & ~3u, 4);
        if (j->fb) return decline(j);
    }

    /* the output: 64 bytes a record from the shared cursor; a full buffer ends it */
    for (uint32_t i = 0; i < n; i++) {
        static const uint8_t stale[64] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1 };   /* old local store on the PS3 */
        const uint32_t ea = nj->atomic_add(nj, cursor, 64);
        if (!ea || ea + 64u > end) break;
        uint8_t r[64] __attribute__((aligned(16)));
        const Out* o = &j->out[i];
        uint32_t lod; memcpy(&lod, &o->lod, 4);
        P32(r, o->sub_ea); P32(r + 4, lod); P32(r + 8, o->second << 24); P32(r + 12, 0);
        SQ(r + 16, o->c0); SQ(r + 32, o->c1); SQ(r + 48, o->c2);
        nj->put(nj, ea, r, 64, stale);
    }
    return 1;
}

/* Rounding toward zero while it runs, like the PS3: a box is a difference of coordinates in the thousands, and its size
 * moved by 1e-4 with the PC's rounding to nearest. */
static int run212(wws_njob* nj)
{
    const unsigned mx = _mm_getcsr();
    _mm_setcsr(mx | 0xE040u);                          /* toward zero, denormals = 0 */
    const int ran = run_job(nj);
    _mm_setcsr(mx);
    return ran;
}

const wws_nmod wws_nmod_212 = { 212, "meshes in a light", run212, NULL, s_reasons, 0x2u };

#pragma clang attribute pop
