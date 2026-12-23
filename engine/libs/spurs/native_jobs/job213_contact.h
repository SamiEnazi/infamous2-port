/* job213_contact.h -- job 213, stage 2: the contacts of one physics body with the static collision it touches
 * (included by job213.c, once per CPU level). Plain C on vectors; the geometry is the game's own.
 *
 * Shapes. A shape instance (32 bytes: def, filter, part, matrices) names its definition (80 bytes):
 *   +0x00 bounding sphere; +0x10 vertices, +0x12 half edges, +0x16 faces (u16 counts); +0x1C / +0x20 / +0x24 / +0x28 the
 *   vertices (12 bytes), half edges (u16 vertex, u16 twin face | 0x8000 = not an edge), planes (16), faces (6: first half
 *   edge, ..); +0x30 BSP nodes (6: plane, child behind it, child in front), +0x34 the planes again, +0x38 the BSP root, +0x48 & 31
 *   the swept points (the last vertices: a fast mover's points, traced from the last matrix to this one).
 * Three kinds: HULL (BSP root >= 0: a solid polyhedron, not always convex), BALL (root < 0, only swept points: its
 * bounding sphere) and ELLIPSOID (root < 0, vertices 0..2 = the ends of its axes, 3 = its centre).
 *
 * For every enabled body shape x candidate whose boxes, layers and filters agree:
 *   sweep()         the swept points of either shape against the other one: two contacts per point that went in;
 *   round_round()   ball / ellipsoid pairs: the direction of least overlap, by a three-direction search;
 *   round_hull()    ball / ellipsoid against a hull: its faces, then edges, then corners;
 *   hull_hull()     the edges of each hull cut by the other one: corners inside, cut edges, crossing edge pairs.
 * Every contact is a 256-byte record (contact()) for the solver; their order is the game's.
 *
 * Status (the job's result byte 8): 0 fine, 1 / 2 no room, 3 a ball's centre inside a hull without a contact: the game
 * then makes this body's contacts on the PPU (0x4BCE44), as it does for the SPU job's. */

#define CONTACTS_MAX 63

typedef __m128 V;

#if defined(J13_V3)
static inline V ma(V a, V b, V c) { return _mm_fmadd_ps(a, b, c); }                        /* a * b + c */
static inline V nma(V a, V b, V c) { return _mm_fnmadd_ps(a, b, c); }                      /* c - a * b */
static inline float maf(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
#else
static inline V ma(V a, V b, V c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
static inline V nma(V a, V b, V c) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
static inline float maf(float a, float b, float c) { return a * b + c; }
#endif
#define SWZ(v, x, y, z, w) _mm_shuffle_ps(v, v, _MM_SHUFFLE(w, z, y, x))
#define XXXX(v) SWZ(v, 0, 0, 0, 0)
#define YYYY(v) SWZ(v, 1, 1, 1, 1)
#define ZZZZ(v) SWZ(v, 2, 2, 2, 2)
#define WWWW(v) SWZ(v, 3, 3, 3, 3)
static inline V vs(float f) { return _mm_set1_ps(f); }
static inline V v4(float x, float y, float z, float w) { return _mm_setr_ps(x, y, z, w); }
static inline V add(V a, V b) { return _mm_add_ps(a, b); }
static inline V sub(V a, V b) { return _mm_sub_ps(a, b); }
static inline V mul(V a, V b) { return _mm_mul_ps(a, b); }
static inline V neg(V a) { return _mm_xor_ps(a, _mm_set1_ps(-0.0f)); }
static inline V xyz0(V a) { return _mm_blend_ps(a, _mm_setzero_ps(), 8); }
static inline V withw(V a, V w) { return _mm_blend_ps(a, w, 8); }                          /* a.xyz, w.w */
static inline V point1(V a) { return _mm_blend_ps(a, _mm_set1_ps(1.0f), 8); }
static inline float X(V a) { return _mm_cvtss_f32(a); }
static inline float Wf(V a) { return _mm_cvtss_f32(WWWW(a)); }
static inline float dot3(V a, V b)
{
    const V m = _mm_mul_ps(a, b);
    return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(m, _mm_movehdup_ps(m)), _mm_movehl_ps(m, m)));
}
static inline V cross3(V a, V b)                                 /* w = 0 is not promised */
{
    const V r = nma(b, SWZ(a, 1, 2, 0, 0), mul(a, SWZ(b, 1, 2, 0, 0)));
    return SWZ(r, 1, 2, 0, 0);
}
static inline float sqrt1(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
static inline float rsqrt1(float x) { return x > 1.17549435e-38f ? 1.0f / sqrt1(x) : 0.0f; }   /* a zero vector stays zero */
static inline V unit_or(V a, float l2, V other) { return l2 > 1e-30f ? mul(a, vs(rsqrt1(l2))) : other; }

static inline V be4(const uint8_t* p)
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
static inline void sbe4(uint8_t* p, V v)
{
    _mm_storeu_si128((__m128i*)p, _mm_shuffle_epi8(_mm_castps_si128(v), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
static inline float bef(const uint8_t* p) { const uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static inline V be3(const uint8_t* p) { return v4(bef(p), bef(p + 4), bef(p + 8), 1.0f); }
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* a matrix = 4 columns: rotation / scale 0..2, translation 3 */
static inline V rot(const V* M, V v) { return ma(M[2], ZZZZ(v), ma(M[1], YYYY(v), mul(M[0], XXXX(v)))); }
static inline V xform(const V* M, V p) { return add(rot(M, p), M[3]); }

typedef struct { V c12, c20, c01; float inv; } Cof;                /* the cofactor rows and 1 / determinant */
static inline Cof cof(const V* M)
{
    Cof c;
    c.c01 = cross3(M[0], M[1]); c.c20 = cross3(M[2], M[0]); c.c12 = cross3(M[1], M[2]);
    c.inv = 1.0f / dot3(c.c01, M[2]);
    return c;
}
static inline float det3(const V* M) { return dot3(cross3(M[0], M[1]), M[2]); }
static inline void inverse(const V* M, V* I)
{
    const Cof c = cof(M);
    const V z = _mm_setzero_ps(), k = v4(c.inv, c.inv, c.inv, 0.0f);
    const V a = _mm_unpacklo_ps(c.c12, c.c01), b = _mm_unpacklo_ps(c.c20, z);
    V C[3];
    C[0] = _mm_unpacklo_ps(a, b); C[1] = _mm_unpackhi_ps(a, b);
    C[2] = _mm_unpacklo_ps(_mm_unpackhi_ps(c.c12, c.c01), _mm_unpackhi_ps(c.c20, z));
    I[3] = ma(rot(C, neg(M[3])), k, v4(0, 0, 0, 1.0f));
    I[0] = mul(C[0], k); I[1] = mul(C[1], k); I[2] = mul(C[2], k);
}
/* planes through a matrix: the normal by the inverse transpose, the distance from a point of the plane */
typedef struct { V m[4]; } PlaneM;
static inline PlaneM plane_matrix(const V* M)
{
    const Cof c = cof(M);
    const V k = vs(c.inv);
    PlaneM P;
    P.m[0] = xyz0(mul(c.c12, k)); P.m[1] = xyz0(mul(c.c20, k)); P.m[2] = xyz0(mul(c.c01, k)); P.m[3] = M[3];
    return P;
}
static inline V plane_xform(const PlaneM* P, V p)
{
    const V n = rot(P->m, p);
    const V r = withw(n, vs(Wf(p) + dot3(P->m[3], n)));
    return unit_or(r, dot3(r, r), r);
}

/* ---- scratch memory: a chain of blocks, released back to a mark ---- */
typedef struct ablk { struct ablk* next; size_t cap, used; uint8_t d[] __attribute__((aligned(32))); } ablk;
typedef struct { ablk *first, *cur; int oom; } Arena;
typedef struct { ablk* b; size_t used; } Mark;
static void* aget(Arena* a, size_t n)
{
    n = (n + 31u) & ~(size_t)31u;
    for (;;) {
        if (a->cur && a->cur->used + n <= a->cur->cap) { void* p = a->cur->d + a->cur->used; a->cur->used += n; return p; }
        ablk* nx = a->cur ? a->cur->next : a->first;
        if (!nx || nx->cap < n) {
            const size_t cap = n > 262144u ? n : 262144u;
            ablk* b = (ablk*)
#if defined(_WIN32)
                _aligned_malloc(sizeof(ablk) + cap, 32);
#else
                aligned_alloc(32, (sizeof(ablk) + cap + 31u) & ~(size_t)31u);
#endif
            if (!b) { a->oom = 1; return NULL; }
            b->next = nx; b->cap = cap;
            if (a->cur) a->cur->next = b; else a->first = b;
            nx = b;
        }
        nx->used = 0; a->cur = nx;
    }
}
static Mark amark(Arena* a) { return (Mark){ a->cur, a->cur ? a->cur->used : 0 }; }
static void aback(Arena* a, Mark m) { a->cur = m.b; if (m.b) m.b->used = m.used; }
/* make room for one more in an arena array (the old copy stays behind until the release) */
#define GROW(a, arr, n, cap) do { if ((n) == (cap)) { const uint32_t c2_ = (cap) ? 2u * (cap) : 256u; \
    void* p2_ = aget(a, (size_t)c2_ * sizeof *(arr)); if (!p2_) return -1; \
    if (n) memcpy(p2_, arr, (size_t)(n) * sizeof *(arr)); (arr) = p2_; (cap) = c2_; } } while (0)

typedef struct { uint32_t seg; float t0, t1; uint16_t pin, pout; uint32_t behind; } Frag;   /* a piece of a segment, the planes that cut its ends (0xFFFF: the segment's own end) */
typedef struct { uint16_t v0, v1, f0, f1; } EdgeI;                /* an edge: its vertices, its two faces */
typedef struct { uint32_t idx; int root, next; } FaceN;          /* a pierced face: its group's ring */
typedef struct { uint32_t idx; int comp, next; } VertN;          /* a corner inside the other hull */
typedef struct { int verts, hits; } Comp;                        /* corners and cut edges joined by edges: one contact patch */

typedef struct Shp {
    uint32_t ea;
    const uint8_t *rec, *def, *part, *flt;
    V M[4], P[4];                                                 /* the matrix now, and before (swept points) */
    uint32_t nv, ne; int32_t kind; int ball, sweeps, ok;         /* ok: neither flat nor missing */
    uint32_t vea, hea, pea, fea;
    V* v;                                                         /* vertices, w = 1 */
    /* hull_hull */
    uint32_t n_edge; V* seg; EdgeI* info;
    uint32_t n_hit; Frag* hit; int* link; int cross;
    uint32_t nf, nvn, nc; FaceN* face; VertN* vert; Comp* comp;
} Shp;

typedef struct { V lo, hi; uint32_t filt, m1, m2; Shp s; } Cand;

typedef struct { V at, was, hit, plane; uint32_t id[2]; } Sweep;  /* a swept point that went in: now, before, where, through which plane */

typedef struct {
    J* j;
    Arena* a;
    uint8_t* out;                                                 /* the result record, then the contacts */
    uint32_t n;                                                   /* contacts */
} Ctc;

static inline uint32_t swapf(uint32_t f) { return (f & 9u) | (f & 2u) << 1 | (f & 4u) >> 1; }   /* the layer bits seen from the other shape */

/* 0x12DD8: does this part move by itself this frame (swept points count)? */
static int part_sweeps(const uint8_t* part, const uint8_t* flt)
{
    const uint32_t k = part[0x29], d = R32(part + 0x14) != R32(part + 0x18);
    if (k == 1) return d && ((int32_t)(int8_t)flt[10] >> 2) > 3;
    if (k == 2) return 0;
    return k ? 1 : (int)d;
}

static int shape_load(J* j, Shp* s, uint32_t ea)
{
    memset(s, 0, sizeof *s);
    s->ea = ea;
    const uint8_t* r = s->rec = GA(j, ea, 32);
    if (j->fb) return 0;
    const uint8_t* d = s->def = GA(j, R32(r), 80);
    s->part = GA(j, R32(r + 8), 48);
    s->flt = GA(j, R32(r + 4), 16);
    const uint32_t mea = R32(r + 12);
    const uint8_t* m = GA(j, mea, 64);
    const uint8_t* p = r[16] ? GA(j, mea + 64u * r[16], 64) : m;
    if (j->fb) return 0;
    for (int k = 0; k < 4; k++) { s->M[k] = be4(m + 16 * k); s->P[k] = be4(p + 16 * k); }
    s->nv = R16(d + 0x10); s->ne = R16(d + 0x48) & 31u;
    s->kind = (int16_t)R16(d + 0x38);
    s->ball = s->kind < 0 && s->nv == s->ne;
    s->sweeps = s->ne && s->ne <= s->nv && part_sweeps(s->part, s->flt);
    s->ok = !(1e-8f > fabsf(det3(s->M))) && (s->kind >= 0 || s->ball || s->nv >= 4);   /* an ellipsoid has 4 points */
    s->vea = R32(d + 0x1C); s->hea = R32(d + 0x20); s->pea = R32(d + 0x24); s->fea = R32(d + 0x28);
    s->cross = -1;
    return 1;
}
static int shape_verts(Ctc* c, Shp* s)
{
    if (s->v) return 1;
    const uint8_t* p = s->nv ? G(c->j, s->vea, 12u * s->nv) : NULL;
    if (c->j->fb || !(s->v = (V*)aget(c->a, 16u * (s->nv + 1u)))) return 0;
    for (uint32_t i = 0; i < s->nv; i++) s->v[i] = be3(p + 12 * i);
    return 1;
}
static V hull_vert(J* j, const Shp* s, uint32_t i) { return s->v && i < s->nv ? s->v[i] : be3(G(j, s->vea + 12u * i, 12)); }
static V hull_plane(J* j, const Shp* s, uint32_t i) { return be4(G(j, s->pea + 16u * i, 16)); }

static float scale_of(const V* M)                                /* 0x12BF0: the longest axis */
{
    const float a = dot3(M[0], M[0]), b = dot3(M[1], M[1]), c = dot3(M[2], M[2]);
    const float m = b > a ? b : a, n = c > m ? c : m;
    return sqrt1(n);
}
static void ball_box(const uint8_t* def, const V* M, V* lo, V* hi)
{
    const V s = be4(def), c = xform(M, s), r = vs(scale_of(M) * Wf(s));
    *lo = sub(c, r); *hi = add(c, r);
}
static void points_box(const V* M, const V* v, uint32_t n, V* lo, V* hi)
{
    V a = xform(M, v[0]), b = a;
    for (uint32_t i = 1; i < n; i++) { const V p = xform(M, v[i]); a = _mm_min_ps(a, p); b = _mm_max_ps(b, p); }
    *lo = a; *hi = b;
}
static inline int boxes_meet(V alo, V ahi, V blo, V bhi)
{
    return (_mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(bhi, alo), _mm_cmpgt_ps(ahi, blo))) & 7) == 7;
}

/* the unit sphere's matrix of a ball or ellipsoid (0x7F78) */
static void round_frame(const Shp* s, const V* M, V* F)
{
    if (s->ball) {
        const V c = be4(s->def);
        const float r = Wf(c) * scale_of(M);
        F[0] = v4(r, 0, 0, 0); F[1] = v4(0, r, 0, 0); F[2] = v4(0, 0, r, 0);
        F[3] = point1(xform(M, c));
    } else {
        const V c = xform(M, s->v[3]);
        for (int i = 0; i < 3; i++) F[i] = xyz0(sub(xform(M, s->v[i]), c));
        F[3] = point1(c);
    }
}
static inline V round_support(const V* F, V d)                   /* 0x7B78: the point furthest along d */
{
    const V u = v4(dot3(F[0], d), dot3(F[1], d), dot3(F[2], d), 1.0f);
    return xform(F, mul(u, vs(rsqrt1(dot3(u, u)))));
}

/* ======================================================================================================== */
/* a contact record (0x90B0)                                                                                */
/* ======================================================================================================== */
static const uint32_t s_noid[2] = { 0, 0xFFFFFFFFu };
static inline void id2(uint32_t* id, uint32_t w, uint32_t a, uint32_t b) { id[0] = w; id[1] = a << 16 | (b & 0xFFFFu); }

static inline int finite3(V a) { return (_mm_movemask_ps(_mm_cmpeq_ps(mul(a, _mm_setzero_ps()), _mm_setzero_ps())) & 7) == 7; }
/* (a contact that is not a number is not made: the SPU has neither infinities nor NaN, its solver must not see one) */
static int contact(Ctc* c, uint32_t what, uint32_t flags, const Shp* A, const Shp* B, V p, V n, float t, uint32_t type,
                   const uint32_t* idA, const uint32_t* idB)
{
    if (!finite3(p) || !finite3(n) || !finite3(_mm_set_ss(t))) return 0;
    if (c->n >= CONTACTS_MAX) return 2;
    uint8_t* r = c->out + 16 + 256u * c->n++;
    memset(r, 0, 256);
    const V q = nma(vs(t), n, p);
    sbe4(r + 0x10, p); sbe4(r + 0x60, q); sbe4(r + 0xA0, n);
    P32(r + 0xC0, what); P32(r + 0xC4, fbits(t));
    P32(r + 0xD0, type); P32(r + 0xD4, ~0u); P32(r + 0xDC, ~0u);
    P32(r + 0xE4, ~0u); P32(r + 0xEC, flags);
    for (int k = 0; k < 2; k++) {
        const Shp* s = k ? B : A; uint8_t* e = r + 80 * k;
        V I[4];
        P32(e, s->ea); P32(e + 4, (uint32_t)((int32_t)(int16_t)R16(s->def + 0x48) >> 6));
        inverse(s->M, I);
        sbe4(e + 0x20, xform(I, k ? q : p));
    }
    P32(r + 0x40, idA[0]); P32(r + 0x44, idA[1]);
    P32(r + 0x90, idB[0]); P32(r + 0x94, idB[1]);
    return 0;
}

/* ======================================================================================================== */
/* segments through a hull's BSP tree (0x10C88)                                                             */
/* ======================================================================================================== */
/* The game's quicksort (an unstable one: equal keys keep the order it leaves them in). */
typedef struct { uint64_t k; uint32_t i; } SKey;
static uint32_t sk_part(SKey* x, uint32_t n)
{
    if (n == 2) { if (x[0].k >= x[1].k) { const SKey a = x[0]; x[0] = x[1]; x[1] = a; } return 0; }
    const uint32_t m = n >> 1, last = n - 1u;
    uint32_t pv, i = 0, e = last;
    if (x[m].k >= x[0].k) pv = x[last].k < x[0].k ? 0 : x[m].k < x[last].k ? m : last;
    else pv = x[0].k < x[last].k ? 0 : x[last].k >= x[m].k ? last : m;
    const SKey P = x[pv];
    x[pv] = x[last];
    while (e > i) {
        if (x[i].k < P.k) { i++; continue; }
        if (x[e - 1u].k > P.k) { e--; continue; }
        const SKey a = x[i]; x[i] = x[e - 1u]; x[e - 1u] = a; i++; e--;
    }
    x[last] = x[i]; x[i] = P;
    return i;
}
static void sk_sort(SKey* x, uint32_t n)
{
    while (n > 1) {
        const uint32_t p = sk_part(x, n);
        if (n - p > p) { sk_sort(x, p); x += p + 1u; n -= p + 1u; }
        else { sk_sort(x + p + 1u, n - p - 1u); n = p; }
    }
}

typedef struct { Frag* h; uint32_t n; uint16_t* pl; uint32_t npl; } Clip;
/* a node number is 15 bits, so no path is longer and no tree has more; past these the data is not a tree (status 1) */
#define BSP_NODES 32768u
#define FRAGS_MAX 262144u

/* The parts of the n segments (seg[2i] .. seg[2i + 1], in the space whose matrix is R) inside hull H, merged and in
 * segment order; pl = the planes that cut (a leading 0xFFFF, as the game numbers them). -1 = no memory / bad address. */
static int bsp_clip(Ctc* c, const V* R, const Shp* H, const V* seg, uint32_t n, Clip* o)
{
    J* j = c->j; Arena* a = c->a;
    uint32_t cf = 0, nf = 0, cq = 0, nq = 0, cp = 0, ch = 0;
    Frag *f = NULL, *hit = NULL;
    struct { uint32_t node, b, e, behind; } *q = NULL;
    uint16_t* pl = NULL;
    memset(o, 0, sizeof *o);
    GROW(a, pl, o->npl, cp); pl[o->npl++] = 0xFFFFu; o->pl = pl;
    if (!n) return 0;

    V I[4], T[4];
    inverse(R, I);
    for (int k = 0; k < 3; k++) T[k] = rot(I, H->M[k]);
    T[3] = xform(I, H->M[3]);
    const PlaneM PM = plane_matrix(T);

    V lo = seg[0], hi = seg[0];
    for (uint32_t i = 1; i < 2u * n; i++) { lo = _mm_min_ps(lo, seg[i]); hi = _mm_max_ps(hi, seg[i]); }
    for (uint32_t i = 0; i < n; i++) { GROW(a, f, nf, cf); f[nf++] = (Frag){ i, 0.0f, 1.0f, 0xFFFFu, 0xFFFFu, 0 }; }
    const uint32_t nodes = R32(H->def + 0x30), planes = R32(H->def + 0x34);
    GROW(a, q, nq, cq);
    q[nq].node = (uint32_t)H->kind; q[nq].b = 0; q[nq].e = n; q[nq++].behind = 0;

    for (uint32_t qi = 0; qi < nq; qi++) {
        int32_t node = (int32_t)q[qi].node;
        uint32_t behind = q[qi].behind;
        const uint32_t fb = q[qi].b, fe = q[qi].e;
        uint32_t pidx = 0, back = 0, front = 0, depth = 0;
        V tp = _mm_setzero_ps();
        /* down to the first plane that cuts the segments' box */
        if (nq > 2u * BSP_NODES || nf > FRAGS_MAX) return -1;
        while (node >= 0) {
            const uint8_t* nr = G(j, nodes + 6u * (uint32_t)node, 6);
            if (j->fb || ++depth > BSP_NODES) return -1;
            pidx = R16(nr); back = R16(nr + 2); front = R16(nr + 4);
            const uint8_t* pp = G(j, planes + 16u * pidx, 16);
            if (j->fb) return -1;
            tp = plane_xform(&PM, be4(pp));
            const V x = mul(tp, lo), y = mul(tp, hi), mn = _mm_min_ps(x, y), mx = _mm_max_ps(x, y);
            const float w = Wf(tp);
            const float dmin = X(mn) + X(YYYY(mn)) + X(ZZZZ(mn)) - w, dmax = X(mx) + X(YYYY(mx)) + X(ZZZZ(mx)) - w;
            if (!(0.0f > dmin)) { behind = 0; node = (int16_t)front; }
            else if (!(dmax > 0.0f)) { behind = 1; node = (int16_t)back; }
            else break;
        }
        if (node < 0) {                                          /* a leaf: solid behind its last plane */
            if (behind) for (uint32_t k = fb; k < fe; k++) { GROW(a, hit, o->n, ch); hit[o->n++] = f[k]; }
            continue;
        }
        GROW(a, pl, o->npl, cp); pl[o->npl++] = (uint16_t)pidx; o->pl = pl;
        const uint32_t nb = nf;
        const float w = Wf(tp);
        for (uint32_t k = fb; k < fe; k++) {
            const Frag s = f[k];
            const V p0 = seg[2u * s.seg], d = sub(seg[2u * s.seg + 1u], p0);
            const float d1 = dot3(tp, ma(d, vs(s.t1), p0)) - w, d0 = dot3(tp, ma(d, vs(s.t0), p0)) - w;
            GROW(a, f, nf, cf);
            f[nf] = s;
            if (!(d0 > 0.0f) && !(d1 > 0.0f)) f[nf++].behind = 1;
            else if (!(0.0f > d0) && !(0.0f > d1)) f[nf++].behind = 0;
            else {
                const float tm = maf(s.t1 - s.t0, (1.0f / (d0 - d1)) * d0, s.t0);
                const uint32_t b0 = !(d0 > 0.0f);
                f[nf].t1 = tm; f[nf].pout = (uint16_t)pidx; f[nf++].behind = b0;
                GROW(a, f, nf, cf);
                f[nf] = s; f[nf].t0 = tm; f[nf].pin = (uint16_t)pidx; f[nf++].behind = b0 ^ 1u;
            }
        }
        /* the pieces behind the plane first (0xEAD0) */
        uint32_t x = nb, y = nf;
        while (x != y) {
            if (f[x].behind) { x++; continue; }
            do y--; while (y != x && !f[y].behind);
            if (y == x) break;
            const Frag s = f[x]; f[x] = f[y]; f[y] = s; x++;
        }
        if (x != nb) { GROW(a, q, nq, cq); q[nq].node = (uint32_t)(int32_t)(int16_t)back; q[nq].b = nb; q[nq].e = x; q[nq++].behind = 1; }
        if (x != nf) { GROW(a, q, nq, cq); q[nq].node = (uint32_t)(int32_t)(int16_t)front; q[nq].b = x; q[nq].e = nf; q[nq++].behind = 0; }
    }
    if (!o->n) return 0;
    /* in order of segment and start; pieces that touch become one */
    SKey* sk = (SKey*)aget(a, o->n * sizeof *sk);
    o->h = (Frag*)aget(a, o->n * sizeof *o->h);
    if (!sk || !o->h) return -1;
    for (uint32_t i = 0; i < o->n; i++) sk[i] = (SKey){ (uint64_t)hit[i].seg << 32 | (hit[i].t0 > 0.0f ? fbits(hit[i].t0) : 0u), i };
    sk_sort(sk, o->n);
    uint32_t m = 0;
    for (uint32_t i = 0; i < o->n; i++) {
        const Frag* s = &hit[sk[i].i];
        Frag* p = m ? &o->h[m - 1u] : NULL;
        if (!p || p->seg != s->seg || s->t0 > p->t1) { o->h[m++] = *s; continue; }
        if (s->t1 > p->t1) { p->t1 = s->t1; p->pout = s->pout; }
    }
    o->n = m;
    return 0;
}

/* ======================================================================================================== */
/* swept points (0xB798)                                                                                    */
/* ======================================================================================================== */
#define SWEEPS_MAX 16

/* the swept points of X against the ball / ellipsoid Y (0x89C0) */
static int sweep_round(Ctc* c, Shp* S, Shp* Y, Sweep* w, uint32_t* nw)
{
    if (!Y->ball && !shape_verts(c, Y)) return 1;
    V F[4], Fp[4], I[4], Ip[4], A[4], B[4];
    round_frame(Y, Y->M, F); round_frame(Y, Y->P, Fp);
    inverse(F, I); inverse(Fp, Ip);
    for (int k = 0; k < 4; k++) { A[k] = rot(Ip, S->P[k]); B[k] = rot(I, S->M[k]); }
    A[3] = add(A[3], Ip[3]); B[3] = add(B[3], I[3]);
    const PlaneM PM = plane_matrix(F);
    for (uint32_t i = S->nv - S->ne; i < S->nv; i++) {
        const V v = S->v[i], p0 = xform(A, v), p1 = xform(B, v), d = sub(p1, p0);
        /* 0x124A8: the first point of the segment on the unit sphere */
        const float a = dot3(d, d), cc = dot3(p0, p0) - 1.0f;
        if (1e-4f > a) continue;                                 /* not moving against it: t0 = 0 (not a point that went in) */
        const float b = dot3(d, p0), q = maf(b, b, -(a * cc)), s = q > 1.17549435e-38f ? sqrt1(q) : 0.0f, ra = 1.0f / a;
        float t0 = ra * (-s - b), t1 = ra * (s - b);
        t0 = t0 > 1.0f ? 1.0f : t0; t0 = t0 > 0.0f ? t0 : 0.0f;
        t1 = t1 > 1.0f ? 1.0f : t1; t1 = t1 > 0.0f ? t1 : 0.0f;
        if (0.0f > q || t0 == t1 || t0 == 0.0f) continue;        /* misses it, or began inside */
        if (*nw >= SWEEPS_MAX) return 1;
        const V h = ma(vs(t0), d, p0);
        const float l2 = dot3(h, h);
        const V n = unit_or(h, l2, v4(0, 0, 1.0f, 0));
        Sweep* e = &w[(*nw)++];
        e->at = xform(S->M, v); e->was = xform(S->P, v); e->hit = xform(F, h);
        e->plane = plane_xform(&PM, withw(n, vs(dot3(h, n))));
        e->id[0] = s_noid[0]; e->id[1] = s_noid[1];
    }
    return 0;
}
/* ... against the hull Y (0x80D8) */
static int sweep_hull(Ctc* c, Shp* S, Shp* Y, Sweep* w, uint32_t* nw)
{
    const uint32_t first = S->nv - S->ne;
    V I[4], Ip[4], A[4], B[4];
    V* seg = (V*)aget(c->a, 32u * S->ne);
    if (!seg) return 1;
    inverse(Y->M, I); inverse(Y->P, Ip);
    for (int k = 0; k < 4; k++) { A[k] = rot(Ip, S->P[k]); B[k] = rot(I, S->M[k]); }
    A[3] = add(A[3], Ip[3]); B[3] = add(B[3], I[3]);
    for (uint32_t i = 0; i < S->ne; i++) { const V v = S->v[first + i]; seg[2 * i] = xform(A, v); seg[2 * i + 1] = xform(B, v); }
    Clip k;
    if (bsp_clip(c, Y->M, Y, seg, S->ne, &k)) return 1;
    for (uint32_t i = 0; i < k.n; i++) {
        const Frag* h = &k.h[i];
        if (h->t0 == 0.0f) continue;
        if (*nw >= SWEEPS_MAX) return 1;
        const V v = S->v[first + h->seg], p0 = seg[2 * h->seg];
        const V pl = hull_plane(c->j, Y, h->pin);
        if (c->j->fb) return 1;
        const PlaneM PM = plane_matrix(Y->M);
        Sweep* e = &w[(*nw)++];
        e->at = xform(S->M, v); e->was = xform(S->P, v);
        e->hit = xform(Y->M, ma(sub(seg[2 * h->seg + 1], p0), vs(h->t0), p0));
        e->plane = plane_xform(&PM, pl);
        id2(e->id, h->pin, h->pin, h->pin);
    }
    return 0;
}
/* both contacts of every point (0xB150): against the direction it came from, and against the surface */
static int sweep_contacts(Ctc* c, uint32_t flags, const Shp* S, const Shp* Y, const Sweep* w, uint32_t nw)
{
    const uint32_t type = Y->kind >= 0 ? 8u : Y->nv == Y->ne ? 9u : Y->nv > Y->ne ? 10u : 8u;
    V F[4];
    if (S->kind < 0) round_frame(S, S->M, F);
    for (uint32_t i = 0; i < nw; i++, w++) {
        const V d = sub(w->was, w->at);
        const V n = unit_or(d, dot3(d, d), w->plane);
        const V pl[2] = { withw(n, vs(dot3(w->hit, n))), w->plane };
        float t[2] = { 3.402823466e38f, 3.402823466e38f };       /* how far the shape reaches through the plane */
        if (S->kind < 0)
            for (int k = 0; k < 2; k++) t[k] = dot3(pl[k], round_support(F, neg(pl[k]))) - Wf(pl[k]);
        else
            for (uint32_t v = 0; v < S->nv; v++) {
                const V p = xform(S->M, S->v[v]);
                for (int k = 0; k < 2; k++) { const float x = dot3(pl[k], p) - Wf(pl[k]); if (x < t[k]) t[k] = x; }
            }
        int e;
        if ((e = contact(c, 4, flags, S, Y, ma(vs(t[0]), pl[0], w->hit), pl[0], t[0], type, s_noid, w->id))) return e;
        if ((e = contact(c, 3, flags, S, Y, ma(vs(t[1]), pl[1], w->hit), pl[1], t[1], type, s_noid, w->id))) return e;
    }
    return 0;
}
static int sweep(Ctc* c, uint32_t flags, Shp* A, Shp* B)
{
    for (int k = 0; k < 2; k++) {
        Shp *S = k ? B : A, *Y = k ? A : B;
        if (!S->sweeps) continue;
        if (!shape_verts(c, S)) return 1;
        Sweep w[SWEEPS_MAX]; uint32_t nw = 0;
        int e = Y->kind < 0 ? sweep_round(c, S, Y, w, &nw) : sweep_hull(c, S, Y, w, &nw);
        if (!e) e = sweep_contacts(c, k ? swapf(flags) : flags, S, Y, w, nw);
        if (e) return e;
    }
    return 0;
}

/* ======================================================================================================== */
/* ball / ellipsoid against ball / ellipsoid (0xA9D0)                                                       */
/* ======================================================================================================== */
static V overlap(const V* FA_, const V* FB_, V d)                /* 0x7C48: d, and how far the two overlap along it */
{
    return withw(d, vs(dot3(sub(round_support(FB_, d), round_support(FA_, neg(d))), d)));
}
static int try_dir(const V* FA_, const V* FB_, V* p, float f)     /* 0x7E40: p[0] moved through the other two's middle */
{
    const V d = ma(vs((1.0f - f) * 0.5f), add(p[1], p[2]), mul(vs(f), p[0]));
    const V e = overlap(FA_, FB_, mul(d, vs(rsqrt1(dot3(d, d)))));
    const float w = Wf(e);
    if (w > Wf(p[0])) return -1;
    int i = 0;
    while (i < 2 && !(w > Wf(p[i + 1]))) { p[i] = p[i + 1]; i++; }
    p[i] = e;
    return i;
}
static void order3(V* p)                                         /* 0x5968, as the game does it (it never compares p[1]) */
{
    const V a = p[0], b = p[1], c = p[2];
    const int g = Wf(a) > Wf(c);
    p[0] = g ? b : c; p[1] = a; p[2] = g ? c : a;
}
static int round_round(Ctc* c, uint32_t flags, Shp* A, Shp* B)
{
    if ((!A->ball && !shape_verts(c, A)) || (!B->ball && !shape_verts(c, B))) return 1;
    V Fa[4], Fb[4], p[3];
    round_frame(A, A->M, Fa); round_frame(B, B->M, Fb);
    V d = sub(Fa[3], Fb[3]);
    d = unit_or(d, dot3(d, d), v4(0, 0, 1.0f, 0));
    V u = cross3(d, v4(1.0f, 0, 0, 0));
    if (1e-4f > dot3(u, u)) u = cross3(d, v4(0, 1.0f, 0, 0));
    u = mul(u, vs(rsqrt1(dot3(u, u))));
    p[0] = overlap(Fa, Fb, d);
    if (0.0f > Wf(p[0])) return 0;
    V e = ma(u, vs(0.1f), d);
    p[1] = overlap(Fa, Fb, mul(e, vs(rsqrt1(dot3(e, e)))));
    e = ma(vs(0.1f), cross3(d, u), d);
    p[2] = overlap(Fa, Fb, mul(e, vs(rsqrt1(dot3(e, e)))));
    order3(p);
    if (0.0f > Wf(p[2])) return 0;
    for (int it = 0; it < 25; it++) {
        const float hi = Wf(p[0]), lo = Wf(p[2]);
        if (1e-4f > (1.0f / (fabsf(hi) + fabsf(lo) + 1e-4f)) * (fabsf(hi - lo) * 2.0f)) break;
        const int r = try_dir(Fa, Fb, p, -1.0f);
        if (r == 2) try_dir(Fa, Fb, p, 2.0f);
        else if (r <= 0 && try_dir(Fa, Fb, p, 0.5f) < 0) {
            for (int k = 0; k < 2; k++) {                        /* 0x7CF0: the two worse ones half way to the best */
                const V h = ma(sub(p[k], p[2]), vs(0.5f), p[2]);
                p[k] = overlap(Fa, Fb, mul(h, vs(rsqrt1(dot3(h, h)))));
            }
            order3(p);
        }
        if (0.0f > Wf(p[2])) return 0;
    }
    V n = SWZ(p[2], 0, 1, 2, 2);
    V pa = round_support(Fa, neg(n)), pb = round_support(Fb, n);
    uint32_t type;
    if (A->ball && !B->ball) {                                   /* the ball goes second */
        Shp* s = A; A = B; B = s;
        const V x = pa; pa = pb; pb = x;
        n = neg(n); flags = swapf(flags); type = 14;
    } else type = A->ball ? 7 : B->ball ? 14 : 15;
    return contact(c, 7, flags, A, B, pa, n, dot3(sub(pa, pb), n), type, s_noid, s_noid);
}

/* ======================================================================================================== */
/* ball / ellipsoid against hull (0x93F0)                                                                   */
/* ======================================================================================================== */
static int u16cmp(const void* a, const void* b) { return (int)*(const uint16_t*)a - (int)*(const uint16_t*)b; }

/* 0x75B0: the planes of H within the unit sphere's reach (PM: H's planes into its space), sorted, once each. *inside:
 * the centre is behind the last plane on the way to its leaf (the sphere sits at 0: a plane's w > 0 = 0 is behind it) */
static int near_planes(Ctc* c, const PlaneM* PM, const Shp* H, uint16_t** list, uint32_t* n, int* inside)
{
    J* j = c->j; Arena* a = c->a;
    const uint32_t nodes = R32(H->def + 0x30), planes = R32(H->def + 0x34);
    uint16_t* l = NULL; uint32_t cl = 0, cs = 0, ns = 0;
    int32_t* st = NULL;
    int32_t node = H->kind;
    int in = 0, leaves = 0;
    uint32_t seen = 0;
    *n = 0; *inside = 0;
    for (;;) {
        while (node >= 0) {
            const uint8_t* nr = G(j, nodes + 6u * (uint32_t)node, 6);
            if (j->fb || ++seen > BSP_NODES) return -1;
            const uint32_t pidx = R16(nr);
            const int32_t bk = (int16_t)R16(nr + 2), fr = (int16_t)R16(nr + 4);
            const uint8_t* pp = G(j, planes + 16u * pidx, 16);
            if (j->fb) return -1;
            const float w = Wf(plane_xform(PM, be4(pp)));
            in = w > 0.0f;
            if (w > 1.0f) { node = bk; continue; }
            if (-1.0f > w) { node = fr; continue; }
            GROW(a, l, *n, cl); l[(*n)++] = (uint16_t)pidx;
            GROW(a, st, ns, cs); st[ns++] = in ? fr : bk;
            node = in ? bk : fr;
        }
        if (!leaves++) *inside = in;
        if (!ns) break;
        node = st[--ns];
    }
    if (*n > 1) {
        qsort(l, *n, sizeof *l, u16cmp);
        uint32_t m = 1;
        for (uint32_t i = 1; i < *n; i++) if (l[i] != l[m - 1u]) l[m++] = l[i];
        *n = m;
    }
    *list = l;
    return 0;
}

typedef struct { V p, plane; uint32_t id[2]; } Corner;

static int round_hull(Ctc* c, uint32_t flags, Shp* A, Shp* H)
{
    J* j = c->j;
    if (!A->ball && !shape_verts(c, A)) return 1;
    V F[4], I[4], Fl[4], Hl[4];
    round_frame(A, A->M, F);
    const PlaneM Wp = plane_matrix(H->M), Fp = plane_matrix(F);
    inverse(H->M, I);                                            /* the sphere in the hull's space, the hull in the sphere's */
    for (int k = 0; k < 4; k++) Fl[k] = rot(I, F[k]);
    Fl[3] = add(Fl[3], I[3]);
    inverse(F, I);
    for (int k = 0; k < 4; k++) Hl[k] = rot(I, H->M[k]);
    Hl[3] = add(Hl[3], I[3]);
    const PlaneM Sp = plane_matrix(Hl);
    const uint32_t start = c->n;
    uint16_t* near; uint32_t nn; int inside;
    if (near_planes(c, &Sp, H, &near, &nn, &inside)) return 1;

    /* faces: the sphere's diameter across each plane, cut by the hull: its deep end inside through that very plane */
    V* seg = (V*)aget(c->a, 32u * (nn + 1u));
    if (!seg) return 1;
    for (uint32_t i = 0; i < nn; i++) {
        const V pl = hull_plane(j, H, near[i]);
        if (j->fb) return 1;
        const V q = plane_xform(&Sp, pl);
        seg[2 * i] = xform(Fl, q); seg[2 * i + 1] = xform(Fl, neg(q));
    }
    Clip k;
    if (bsp_clip(c, H->M, H, seg, nn, &k)) return 1;
    for (uint32_t i = 0; i < k.n; i++) {
        const Frag* h = &k.h[i];
        if (1.0f > h->t0 + h->t1) continue;
        const uint32_t pi = near[h->seg];
        if (h->pin != pi) continue;
        const V pl = hull_plane(j, H, pi);
        if (j->fb) return 1;
        const V n = plane_xform(&Wp, pl), p0 = seg[2 * h->seg];
        const V p = xform(H->M, add(sub(seg[2 * h->seg + 1], p0), p0));
        uint32_t id[2]; id2(id, pi, pi, pi);
        const int e = contact(c, 7, flags, A, H, p, n, dot3(n, p) - Wf(n), A->ball ? 6 : 13, s_noid, id);
        if (e) return e;
        near[h->seg] = 0xFFFFu;                                  /* this face is done */
    }

    /* edges between two near faces that made no contact of their own: the edge's point nearest the centre */
    const uint32_t edges0 = c->n;
    Corner co[64]; uint32_t nco = 0;
    for (uint32_t i = 0; i < nn; i++) {
        const uint32_t fa = near[i];
        if (fa == 0xFFFFu) continue;
        const uint8_t* fr = G(j, H->fea + 6u * fa, 12);
        if (j->fb) return 1;
        const uint32_t h0 = R16(fr), h1 = R16(fr + 6) - 1u;
        for (uint32_t h = h0; i32(h1) > i32(h); h++) {
            const uint8_t* he = G(j, H->hea + 4u * h, 8);
            if (j->fb) return 1;
            const uint32_t tw = R16(he + 6);
            if ((tw & 0x8000u) || fa > tw) continue;             /* not an edge, or the other face's turn */
            uint32_t x = nn;
            while (x && near[x - 1u] != tw) x--;
            if (!x) continue;
            const uint32_t v0 = R16(he), v1 = R16(he + 4);
            const V a = xform(Hl, hull_vert(j, H, v0)), b = xform(Hl, hull_vert(j, H, v1)), d = sub(b, a);
            if (j->fb) return 1;
            const float l2 = dot3(d, d), t = l2 > 0.0f ? (1.0f / l2) * dot3(sub(_mm_setzero_ps(), a), d) : 0.0f;
            int32_t vid = -1;
            V q;
            if (1e-4f > t) { q = a; vid = (int32_t)v0; }
            else if (t > 0.99989998f) { q = b; vid = (int32_t)v1; }
            else q = ma(vs(t), d, a);
            const V to = sub(_mm_setzero_ps(), q);
            const float q2 = dot3(to, to);
            if (q2 > 1.0f) continue;
            const V u = mul(to, vs(rsqrt1(q2)));
            V n = rot(Fp.m, u);
            n = mul(n, vs(rsqrt1(dot3(n, n))));
            const V pl = withw(n, vs(dot3(xform(F, q), n))), p = xform(F, neg(u));
            uint32_t id[2];
            if (vid >= 0) {                                      /* a corner: once, after the edges */
                uint32_t m = 0;
                while (m < nco && co[m].id[0] != (uint32_t)vid) m++;
                if (m < nco || nco > 63) continue;
                co[nco].p = p; co[nco].plane = pl; id2(co[nco++].id, (uint32_t)vid, fa, tw);
                continue;
            }
            id[0] = v0 << 16 | v1; id[1] = fa << 16 | tw;
            const int e = contact(c, 7, flags, A, H, p, pl, dot3(pl, p) - Wf(pl), A->ball ? 5 : 12, s_noid, id);
            if (e) return e;
        }
    }
    const uint32_t edges1 = c->n;
    /* corners no edge contact already has. As in the game, the search goes on after a corner is added until it meets that
     * corner, so the second corner comes twice, the third four times, ..: the solver gets the same list (a long one
     * runs out of room: status 2) */
    for (uint32_t i = 0; i < nco; i++) {
        const uint32_t vid = co[i].id[0] & 0xFFFFu;
        for (uint32_t x = edges0;; x++) {
            if (x >= edges1) {
                const int e = contact(c, 7, flags, A, H, co[i].p, co[i].plane, dot3(co[i].plane, co[i].p) - Wf(co[i].plane), A->ball ? 4 : 11, s_noid, co[i].id);
                if (e) return e;
                if (x >= c->n) break;                            /* it was not made */
            }
            const uint8_t* r = c->out + 16 + 256u * x;
            if (R16(r + 0x90) == vid || R16(r + 0x92) == vid) break;
        }
    }
    return c->n == start && inside ? 3 : 0;
}

/* ======================================================================================================== */
/* hull against hull (0xD088)                                                                               */
/* ======================================================================================================== */
static int add_edge(Ctc* c, Shp* s, uint32_t* cap, uint32_t v0, uint32_t v1, uint32_t f0, uint32_t f1)
{
    if (s->n_edge >= FRAGS_MAX / 2u) return -1;
    if (s->n_edge == *cap) {
        uint32_t cs = *cap ? 2u * *cap : 128u;
        V* g = (V*)aget(c->a, 32u * cs); EdgeI* e = (EdgeI*)aget(c->a, sizeof(EdgeI) * cs);
        if (!g || !e) return -1;
        if (s->n_edge) { memcpy(g, s->seg, 32u * s->n_edge); memcpy(e, s->info, sizeof(EdgeI) * s->n_edge); }
        s->seg = g; s->info = e; *cap = cs;
    }
    s->seg[2u * s->n_edge] = hull_vert(c->j, s, v0); s->seg[2u * s->n_edge + 1u] = hull_vert(c->j, s, v1);
    s->info[s->n_edge++] = (EdgeI){ (uint16_t)v0, (uint16_t)v1, (uint16_t)f0, (uint16_t)f1 };
    return c->j->fb ? -1 : 0;
}
/* every edge of a hull once (0x4268) */
static int all_edges(Ctc* c, Shp* s)
{
    const uint32_t nf = R16(s->def + 0x16);
    uint32_t cap = 0;
    for (uint32_t f = 0; f < nf; f++) {
        const uint8_t* fr = G(c->j, s->fea + 6u * f, 12);
        if (c->j->fb) return -1;
        const int32_t h0 = (int32_t)R16(fr), h1 = (int32_t)R16(fr + 6) - 1;
        if (h1 <= h0) continue;
        const uint8_t* he = G(c->j, s->hea + 4u * (uint32_t)h0, 4u * (uint32_t)(h1 - h0 + 1));
        if (c->j->fb) return -1;
        for (int32_t h = h0; h < h1; h++, he += 4) {
            const uint32_t tw = R16(he + 6);
            if ((tw & 0x8000u) || f > tw) continue;
            if (add_edge(c, s, &cap, R16(he), R16(he + 4), f, tw)) return -1;
        }
    }
    return 0;
}
/* the edges between the faces the other hull's edges went through (0x6CB8); pl[0] is not a face */
static int cut_edges(Ctc* c, Shp* s, const uint16_t* pl, uint32_t n)
{
    uint32_t cap = 0;
    for (uint32_t i = 1; i < n; i++) {
        const uint8_t* fr = G(c->j, s->fea + 6u * pl[i], 12);
        if (c->j->fb) return -1;
        const uint32_t h1 = R16(fr + 6) - 1u;
        for (uint32_t h = R16(fr); i32(h1) > i32(h); h++) {
            const uint8_t* he = G(c->j, s->hea + 4u * h, 8);
            if (c->j->fb) return -1;
            const uint32_t tw = R16(he + 6);
            if (tw & 0x8000u) continue;
            uint32_t x = 0;
            while (x < i && pl[x] != tw) x++;
            if (x < i && add_edge(c, s, &cap, R16(he), R16(he + 4), pl[i], tw)) return -1;
        }
    }
    return 0;
}
/* each plane once, as the game leaves them (0xF518): of equal ones the first of its sorted order stays */
static int once_planes(Ctc* c, Clip* k)
{
    SKey* sk = (SKey*)aget(c->a, k->npl * sizeof *sk);
    uint8_t* drop = (uint8_t*)aget(c->a, k->npl);
    if (!sk || !drop) return -1;
    memset(drop, 0, k->npl);
    for (uint32_t i = 0; i < k->npl; i++) sk[i] = (SKey){ k->pl[i], i };
    sk_sort(sk, k->npl);
    for (uint32_t i = 1; i < k->npl; i++) if (sk[i].k == sk[i - 1u].k && sk[i].k != 0xFFFFu) drop[sk[i].i] = 1;
    uint32_t m = 0;
    for (uint32_t i = 0; i < k->npl; i++) if (!drop[i]) k->pl[m++] = k->pl[i];
    k->npl = m;
    return 0;
}

#define NODES_MAX 1024
static int face_node(Shp* s, uint32_t idx)                        /* 0x4570 */
{
    for (uint32_t i = 0; i < s->nf; i++) if (s->face[i].idx == idx) return (int)i;
    if (s->nf >= NODES_MAX) return -1;
    s->face[s->nf] = (FaceN){ idx, (int)s->nf, (int)s->nf };
    return (int)s->nf++;
}
static int vert_node(Shp* s, uint32_t idx)                        /* 0x4650 */
{
    for (uint32_t i = 0; i < s->nvn; i++) if (s->vert[i].idx == idx) return (int)i;
    if (s->nvn >= NODES_MAX) return -1;
    s->vert[s->nvn] = (VertN){ idx, -1, -1 };
    return (int)s->nvn++;
}
static void comp_vert(Shp* s, int cc, int v) { s->vert[v].comp = cc; s->vert[v].next = s->comp[cc].verts; s->comp[cc].verts = v; }
static int new_comp(Shp* s) { s->comp[s->nc] = (Comp){ -1, -1 }; return (int)s->nc++; }

static int hull_nodes(Ctc* c, Shp* s)
{
    s->face = (FaceN*)aget(c->a, NODES_MAX * sizeof(FaceN));
    s->vert = (VertN*)aget(c->a, NODES_MAX * sizeof(VertN));
    s->comp = (Comp*)aget(c->a, NODES_MAX * sizeof(Comp));
    s->link = (int*)aget(c->a, (s->n_hit + 1u) * sizeof(int));
    if (!s->face || !s->vert || !s->comp || !s->link) return 1;
    for (uint32_t i = 0; i < s->n_hit; i++) s->link[i] = -1;
    return 0;
}
/* 0x4748: the faces on both sides of every cut edge, joined into rings */
static int join_faces(Shp* s)
{
    for (uint32_t k = 0; k < s->n_hit; k++) {
        const EdgeI* e = &s->info[s->hit[k].seg];
        const int a = face_node(s, e->f0), b = face_node(s, e->f1);
        if (a < 0 || b < 0) return 1;
        FaceN* F = s->face;
        if (F[a].root == F[b].root) continue;
        int i = b;
        do { F[i].root = F[a].root; i = F[i].next; } while (i != b);
        const int x = F[a].next; F[a].next = F[b].next; F[b].next = x;
    }
    return 0;
}
/* 0x4908: the corners inside the other hull, joined by the edges wholly inside; the edges that go in or out belong to
 * their corner's patch, the ones that go through are kept apart (s->cross) */
static int join_verts(Shp* s)
{
    for (uint32_t k = 0; k < s->n_hit; k++) {
        Frag* h = &s->hit[k];
        const EdgeI* e = &s->info[h->seg];
        const int in = h->pin != 0xFFFFu, out = h->pout != 0xFFFFu;
        if (in && out) { s->link[k] = s->cross; s->cross = (int)k; continue; }
        if (!in && !out) {
            const int a = vert_node(s, e->v0), b = vert_node(s, e->v1);
            if (a < 0 || b < 0) return 1;
            const int ca = s->vert[a].comp, cb = s->vert[b].comp;
            if (ca == cb) {
                if (ca >= 0) continue;
                const int n = new_comp(s);
                comp_vert(s, n, a); if (b != a) comp_vert(s, n, b);   /* (an edge from a corner to itself) */
            } else if (ca < 0) comp_vert(s, cb, a);
            else if (cb < 0) comp_vert(s, ca, b);
            else {
                int v = s->comp[cb].verts, last = -1;
                while (v >= 0) { s->vert[v].comp = ca; last = v; v = s->vert[v].next; }
                if (last >= 0) { s->vert[last].next = s->comp[ca].verts; s->comp[ca].verts = s->comp[cb].verts; s->comp[cb].verts = -1; }
                int* t = &s->comp[ca].hits;
                while (*t >= 0) t = &s->link[*t];
                *t = s->comp[cb].hits; s->comp[cb].hits = -1;
            }
            continue;
        }
        uint32_t v = e->v0;
        if (in) {                                                /* the far corner is the one inside: turn it round */
            const float t = h->t0; h->t0 = h->t1; h->t1 = t;
            const uint16_t p = h->pin; h->pin = h->pout; h->pout = p;
            v = e->v1;
        }
        const int a = vert_node(s, v);
        if (a < 0) return 1;
        int cc = s->vert[a].comp;
        if (cc < 0) comp_vert(s, cc = new_comp(s), a);
        s->link[k] = s->comp[cc].hits; s->comp[cc].hits = (int)k;
    }
    return 0;
}
static inline V hit_point(const Shp* s, const Frag* h)            /* where the edge leaves, in the world */
{
    const V p0 = s->seg[2u * h->seg];
    return xform(s->M, ma(sub(s->seg[2u * h->seg + 1u], p0), vs(h->t1), p0));
}
/* 0xC168: each patch of S against the connected faces of T it went through: the face it is least deep behind, its
 * corners behind that face and the edge cuts no deeper than them */
static int patches(Ctc* c, uint32_t flags, Shp* S, Shp* T)
{
    J* j = c->j;
    int roots[NODES_MAX];
    const PlaneM PM = plane_matrix(T->M);
    for (uint32_t ci = 0; ci < S->nc; ci++) {
        const Comp* cp = &S->comp[ci];
        if (cp->hits < 0) continue;
        uint32_t nr = 0;
        for (int k = cp->hits; k >= 0; k = S->link[k]) {
            const int f = face_node(T, S->hit[k].pout);
            if (f < 0) return 1;
            const int r = T->face[f].root;
            uint32_t x = 0;
            while (x < nr && roots[x] != r) x++;
            if (x == nr) roots[nr++] = r;
        }
        for (uint32_t ri = 0; ri < nr; ri++) {
            V best = _mm_setzero_ps();
            float top = -3.402823466e38f, corner = -3.402823466e38f;
            uint32_t bf = 0xFFFFu;
            int f = roots[ri];
            do {
                const V pl = hull_plane(j, T, T->face[f].idx);
                if (j->fb) return 1;
                V n = plane_xform(&PM, pl);
                n = unit_or(n, dot3(n, n), n);
                float m = 3.402823466e38f;
                for (int v = cp->verts; v >= 0; v = S->vert[v].next) {
                    const float d = dot3(n, xform(S->M, hull_vert(j, S, S->vert[v].idx))) - Wf(n);
                    if (d < m) m = d;
                }
                float mh = m;
                for (int k = cp->hits; k >= 0; k = S->link[k]) {
                    const float d = dot3(n, hit_point(S, &S->hit[k])) - Wf(n);
                    if (d < mh) mh = d;
                }
                if (mh > top) { top = mh; best = n; bf = T->face[f].idx; corner = m; }
                f = T->face[f].next;
            } while (f != roots[ri]);
            if (j->fb) return 1;
            uint32_t ids[2], idt[2];
            id2(idt, bf, bf, bf);
            const EdgeI* e0 = &S->info[S->hit[cp->hits].seg];
            for (int v = cp->verts; v >= 0; v = S->vert[v].next) {
                const V p = xform(S->M, hull_vert(j, S, S->vert[v].idx));
                const float d = dot3(best, p) - Wf(best);
                if (!(0.0f > d)) continue;
                id2(ids, S->vert[v].idx, e0->f0, e0->f1);
                const int e = contact(c, 7, flags, S, T, p, best, d, 1, ids, idt);
                if (e) return e;
            }
            for (int k = cp->hits; k >= 0; k = S->link[k]) {
                const Frag* h = &S->hit[k];
                const EdgeI* ed = &S->info[h->seg];
                const V p = hit_point(S, h);
                const float d = dot3(best, p) - Wf(best);
                if (d > corner) continue;
                if (h->t1 > h->t0) { ids[0] = (uint32_t)ed->v0 << 16 | ed->v1; ids[1] = (uint32_t)ed->f0 << 16 | ed->f1; }
                else { ids[0] = (uint32_t)ed->v1 << 16 | ed->v0; ids[1] = (uint32_t)ed->f1 << 16 | ed->f0; }
                const int e = contact(c, 7, flags, S, T, p, best, d, 2, ids, idt);
                if (e) return e;
            }
        }
    }
    return 0;
}
/* 0x4DD0: the chain of T's through edges that leads from face `from` to face `to`; the number of edges, 0 = none */
static uint32_t edge_path(const Shp* T, uint32_t from, uint32_t to, int* out, uint32_t max)
{
    struct { int parent, hit; uint32_t face; } n[64];
    uint32_t nn = 1;
    n[0].parent = -1; n[0].hit = -1; n[0].face = from;
    for (uint32_t i = 0; i < nn; i++)
        for (int k = T->cross; k >= 0; k = T->link[k]) {
            const EdgeI* e = &T->info[T->hit[k].seg];
            uint32_t o;
            if (e->f0 == n[i].face) o = e->f1; else if (e->f1 == n[i].face) o = e->f0; else continue;
            if (o == to) {
                uint32_t m = 1;
                out[0] = k;
                for (int x = (int)i; n[x].hit >= 0; x = n[x].parent) if (m < max) out[m++] = n[x].hit;
                return m;
            }
            uint32_t x = 0;
            while (x < nn && n[x].face != o) x++;
            if (x < nn || nn > 63) continue;
            n[nn].parent = (int)i; n[nn].hit = k; n[nn++].face = o;
        }
    return 0;
}
/* 0xB9E0: edges of S through T with the edges of T between the same two faces */
static int edge_pairs(Ctc* c, uint32_t flags, const Shp* S, const Shp* T)
{
    for (int k = S->cross; k >= 0; k = S->link[k]) {
        const Frag* h = &S->hit[k];
        const EdgeI* es = &S->info[h->seg];
        int path[32];
        const uint32_t n = edge_path(T, h->pin, h->pout, path, 32);
        for (uint32_t i = 0; i < n; i++) {
            const EdgeI* et = &T->info[T->hit[path[i]].seg];
            const V a0 = xform(S->M, hull_vert(c->j, S, es->v0)), a1 = xform(S->M, hull_vert(c->j, S, es->v1));
            const V b0 = xform(T->M, hull_vert(c->j, T, et->v0)), b1 = xform(T->M, hull_vert(c->j, T, et->v1));
            if (c->j->fb) return 1;
            /* 0x12A68: the two lines' nearest points */
            const V d1 = sub(a1, a0), d2 = sub(b1, b0), r = sub(b0, a0), x = cross3(d1, d2);
            const float l2 = dot3(x, x);
            if (1e-6f > l2) continue;                            /* parallel */
            const float il = 1.0f / l2, s = il * dot3(x, cross3(r, d2)), t = il * dot3(x, cross3(r, d1));
            const V nrm = mul(vs((0.0f > dot3(r, x) ? -1.0f : 1.0f) / sqrt1(l2)), x);
            const V p = ma(vs(s), d1, a0), q = sub(ma(vs(t), d2, b0), p);
            uint32_t ids[2], idt[2];
            ids[0] = (uint32_t)es->v0 << 16 | es->v1; ids[1] = (uint32_t)es->f0 << 16 | es->f1;
            idt[0] = (uint32_t)et->v0 << 16 | et->v1; idt[1] = (uint32_t)et->f0 << 16 | et->f1;
            const int e = contact(c, 7, flags, S, T, p, nrm, -sqrt1(dot3(q, q)), 3, ids, idt);
            if (e) return e;
        }
    }
    return 0;
}
static int hull_hull(Ctc* c, uint32_t flags, Shp* A, Shp* B)
{
    Clip k;
    B->n_edge = 0; B->seg = NULL; A->nf = A->nvn = A->nc = B->nf = B->nvn = B->nc = 0; A->cross = B->cross = -1;
    if (bsp_clip(c, A->M, B, A->seg, A->n_edge, &k) || once_planes(c, &k)) return 1;
    A->hit = k.h; A->n_hit = k.n;
    if (cut_edges(c, B, k.pl, k.npl) || bsp_clip(c, B->M, A, B->seg, B->n_edge, &k)) return 1;
    B->hit = k.h; B->n_hit = k.n;
    if (!A->n_hit && !B->n_hit) return 0;
    if (hull_nodes(c, A) || hull_nodes(c, B)) return 1;
    const uint32_t start = c->n;
    int e;
    if (join_faces(A) || join_faces(B) || join_verts(A) || join_verts(B)) return 1;
    if ((e = patches(c, flags, A, B)) || (e = patches(c, swapf(flags), B, A)) || (e = edge_pairs(c, flags, A, B))) return e;
    if (c->n != start || (A->n_hit && B->n_hit)) return 0;
    /* they touch but nothing came of it: a marker, no force */
    return contact(c, 7, 0, A, B, A->M[3], v4(0, 0, 1.0f, 0), 0.0f, 21, s_noid, s_noid);
}

/* ======================================================================================================== */
/* every body shape against every candidate (0xD258 from 0xD500)                                            */
/* ======================================================================================================== */
static int pair_contacts(Ctc* c, uint32_t flags, Shp* A, Shp* B)
{
    const uint32_t n0 = c->n;
    if (A->sweeps || B->sweeps) {
        if (!A->ok || !B->ok) return 0;
        if (!(1e-8f > fabsf(det3(A->P))) && !(1e-8f > fabsf(det3(B->P)))) {
            const int e = sweep(c, flags, A, B);
            if (e || c->n != n0) return e;
        }
    } else if (!B->ok) return 0;
    if (A->kind < 0) return B->kind < 0 ? round_round(c, flags, A, B) : round_hull(c, flags, A, B);
    return B->kind < 0 ? round_hull(c, swapf(flags), B, A) : hull_hull(c, flags, A, B);
}

/* the contacts into c->out; the status byte. `status`: the walk's (1 = it overran) */
static uint32_t contacts(Ctc* c, uint32_t status)
{
    J* j = c->j;
    const uint8_t* P = j->P;
    const uint32_t nc = j->nc, nsh = R32(P + 0x64);
    Cand* cd = (Cand*)aget(c->a, nc * sizeof(Cand));
    const uint8_t* list = j->SHAPES;
    if (!cd || !list) { j->fb |= FB_MEM; return 1; }
    uint32_t any1 = 0, any2 = 0;
    for (uint32_t i = 0; i < nc; i++) {
        Cand* k = &cd[i];
        if (!shape_load(j, &k->s, R32(j->cand + 16u * i + 4u))) return 1;
        k->filt = R32(k->s.part + 8);
        k->m1 = R32(k->s.def + 0x3C); k->m2 = R32(k->s.def + 0x40) & R32(k->s.part + 0x10);
        any1 |= k->m1; any2 |= k->m2;
        ball_box(k->s.def, k->s.M, &k->lo, &k->hi);
        if (k->s.sweeps) { V lo, hi; ball_box(k->s.def, k->s.P, &lo, &hi); k->lo = _mm_min_ps(k->lo, lo); k->hi = _mm_max_ps(k->hi, hi); }
    }
    for (uint32_t i = 0; i < nsh; i++) {
        Shp A;
        const uint8_t* r = GA(j, R32(list + 4u * i), 32);
        if (j->fb) return 1;
        {   /* most body shapes meet no candidate's layers: only the two records that say so */
            const uint8_t* d = GA(j, R32(r), 80); const uint8_t* pt = GA(j, R32(r + 8), 48);
            if (j->fb) return 1;
            if (!layer(R32(d + 0x3C), R32(d + 0x40) & R32(pt + 0x10), any1, any2)) continue;
        }
        if (!shape_load(j, &A, R32(list + 4u * i))) return 1;
        if (!A.ok) continue;
        const uint32_t m1 = R32(A.def + 0x3C), m2 = R32(A.def + 0x40) & R32(A.part + 0x10);
        V lo, hi;
        const Mark ma0 = amark(c->a);
        if ((!A.ball || A.sweeps) && !shape_verts(c, &A)) return 1;   /* for all its candidates */
        if (A.kind >= 0 && A.nv) points_box(A.M, A.v, A.nv, &lo, &hi); else ball_box(A.def, A.M, &lo, &hi);
        if (A.sweeps) { V l2, h2; points_box(A.P, A.v + (A.nv - A.ne), A.ne, &l2, &h2); lo = _mm_min_ps(lo, l2); hi = _mm_max_ps(hi, h2); }
        for (uint32_t k = 0; k < nc; k++) {
            Cand* b = &cd[k];
            if (!boxes_meet(lo, hi, b->lo, b->hi)) continue;
            const uint32_t flags = layer(m1, m2, b->m1, b->m2);
            if (!flags) continue;
            if (b->filt) {                                       /* the other side's filter program on this shape */
                const uint8_t* f = GA(j, b->filt, 16);
                if (j->fb) return 1;
                const uint32_t len = R16(f + 10) & 0x3FFu, avail = (len + 15u) & ~15u;
                const uint8_t* prog = len ? GA(j, R32(f + 12), avail) : NULL;
                if (j->fb) return 1;
                if (!filter(j, prog, len, avail, A.ea, A.rec, A.part, A.flt, A.def)) { if (j->fb) return 1; continue; }
            }
            if (A.kind >= 0 && b->s.kind >= 0 && !A.n_edge && all_edges(c, &A)) return 1;   /* once for all its candidates */
            const Mark mb = amark(c->a);
            status = (uint32_t)pair_contacts(c, flags, &A, &b->s);
            b->s.v = NULL; b->s.seg = NULL; b->s.n_edge = 0;
            aback(c->a, mb);
            if (j->fb) return 1;
            if (c->a->oom) { j->fb |= FB_MEM; return 1; }
            if (status) { c->n = 0; return status; }
        }
        aback(c->a, ma0);
        if (status) { c->n = 0; return status; }
    }
    return status;
}
