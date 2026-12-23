/* job218_ops.h -- the steps of a character's animation program (job218.c), plain C on the PC's own floats.
 * The rig holds one program per character kind: a list of steps run after the clips are sampled and blended. Two poses
 * are held (one jnt a joint): `lp` against the parent ("local"), `mp` against the character's root ("model").
 *   3 forward pass (local -> model)          4 the way back (model -> local)
 *   5 / 6 / 7 a joint's place / turn / both from a weighted mix of other joints, per axis
 *   8 channel curves                         9 joints set by the game
 *  10 look-at chain with limits             11 five points carried in or out of a moving frame
 *  12 small bend by two channels            13 springs after an impulse
 *  14 hanging chains (coat, hair, bag) with collision
 *  15 hands to a weapon or to each other    16 two-bone limb to a target
 *  17 a joint blended onto another joint or a fixed place over a time
 * The rig, the program and the game's per-job values are big-endian game data, read where they lie. A step returns the next step.
 * Checked against the game's own code step by step, on the recordings and on changed poses (2026-12-17). */
#ifndef JOB218_OPS_H
#define JOB218_OPS_H
#include "job218_math.h"

typedef struct {
    jnt *lp, *mp;               /* tot joints, one spare behind them (a joint number out of range lands there) */
    float* ch; uint32_t nch;    /* the float channels, one spare behind them */
    uint32_t tot, N;            /* joints in all; the animated ones (numbers from 1000 count from here) */
    const uint8_t *par, *comp;  /* s16 parent of each joint; bit: the joint does not take its parent's own scale */
    const uint8_t *refi, *refq; /* the reference turns of op 8: a byte per joint, 16-byte quaternions (NULL: none) */
    const uint8_t* pairs;       /* the pair lists of ops 3 and 4 */
    mat root;                   /* the character's place in the world */
    int32_t now;                /* the job's time */
    uint8_t *sp, *b1, *b2;      /* the game's per-job values: the cursor (NULL: none), the two data bases */
    uint8_t* b17;               /* op 17's records, once found */
    uint32_t count;             /* steps that asked the cursor so far, less one */
    const uint8_t* rig_end; uint8_t *b1_end, *b2_end;   /* where the rig, the values and the output end: nothing is read or written past them */
    int bad;                    /* a step asked for more than there is: the job is given back before anything is written */
#ifdef ANIM_MORE
    ANIM_MORE
#endif
} anim;

static const jnt s_idj = { { 0, 0, 0, 1 }, { 0, 0, 0, 0 }, { 1, 1, 1, 1 } };

SI uint32_t RU(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
SI int32_t RH(const uint8_t* p) { return (int16_t)RU(p); }
SI uint32_t RW(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
SI float RF(const uint8_t* p) { const uint32_t v = RW(p); float f; memcpy(&f, &v, 4); return f; }
#define SWAP4 _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)
SI v4 RV(const uint8_t* p) { return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), SWAP4)); }
SI void WV(uint8_t* p, v4 v) { _mm_storeu_si128((__m128i*)p, _mm_shuffle_epi8(_mm_castps_si128(v), SWAP4)); }
SI void WW(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
SI mat RM(const uint8_t* p) { mat m; for (int i = 0; i < 4; i++) m.r[i] = RV(p + 16 * i); return m; }
SI v4 one3(v4 v) { return withw(v, F1(1)); }

/* where joint i lies in lp / mp: its own number here; the PC pose system (libs/game/pose) keeps the joints in an order of its own */
#ifndef ANIM_SLOT
#define ANIM_SLOT(a, i) (i)
#endif
SI jnt* LP(const anim* a, int32_t i) { return &a->lp[ANIM_SLOT(a, (uint32_t)i < a->tot ? (uint32_t)i : a->tot)]; }
SI jnt* MP(const anim* a, int32_t i) { return &a->mp[ANIM_SLOT(a, (uint32_t)i < a->tot ? (uint32_t)i : a->tot)]; }
SI float* CH(const anim* a, uint32_t i) { return &a->ch[i < a->nch ? i : a->nch]; }
SI int32_t parent(const anim* a, int32_t i) { return (uint32_t)i < a->tot ? RH(a->par + 2 * i) : -1; }
SI int own_scale(const anim* a, int32_t i) { return (uint32_t)i < a->tot && (a->comp[i >> 3] >> (i & 7) & 1); }
SI int32_t jidx(const anim* a, int32_t i) { return i >= 1000 ? i - 1000 + (int32_t)a->N : i; }

/* is this step one the game has values for? (the list holds the numbers of such steps) */
static int wanted(anim* a)
{
    a->count++;
    if (!a->sp || a->sp + 16 > a->b1_end || RU(a->sp) != (a->count & 0xFFFFu)) return 0;
    a->sp += 2;
    return 1;
}
static const uint8_t s_none[64];
/* the next values of the list, `n` bytes of them; too few: NULL, and the job is given back */
SI uint8_t* data1(anim* a, size_t n)
{
    uint8_t* p = a->sp + 2 <= a->b1_end ? a->b1 + RU(a->sp) : a->b1_end;
    a->sp += 2;
    if (p > a->b1_end || n > (size_t)(a->b1_end - p)) { a->bad = 1; return NULL; }
    return p;
}
SI uint8_t* data2(anim* a, size_t n)
{
    uint8_t* p = a->sp + 2 <= a->b1_end ? a->b2 + RU(a->sp) : a->b2_end;
    a->sp += 2;
    if (p > a->b2_end || n > (size_t)(a->b2_end - p)) { a->bad = 1; return NULL; }
    return p;
}
SI int in_rig(const anim* a, const uint8_t* p, size_t n) { return p <= a->rig_end && n <= (size_t)(a->rig_end - p); }

/* child (local) under its parent: the parent's local (only its scale is read) and model transform */
SI jnt compose(const jnt* c, const jnt* pl, const jnt* pm, int own)
{
    jnt o;
    const v4 s = own ? mul4(pm->s, rcp4(pl->s)) : pm->s;
    o.s = one3(mul4(s, c->s));
    o.q = norm4(qmul(pm->q, c->q));
    o.t = add4(pm->t, qrot(pm->q, mul4(c->t, pm->s)));
    return o;
}
static void to_model(const anim* a, int32_t i)
{
    const int32_t p = parent(a, i);
    if (p < 0) *MP(a, i) = compose(LP(a, i), &s_idj, &s_idj, 0);
    else *MP(a, i) = compose(LP(a, i), LP(a, p), MP(a, p), own_scale(a, i));
}

/* ---- 3: {u16 child, u16 own-scale bit | parent} pairs in groups of four, no joint of a group the parent of another; a
 * parent >= 0x4000 is the root. Four joints at once: number k of the four in [k] ---- */
SI void get4(const jnt* const j[4], int part, v4 o[4])
{
    for (int k = 0; k < 4; k++) o[k] = ((const v4*)j[k])[part];
    _MM_TRANSPOSE4_PS(o[0], o[1], o[2], o[3]);
}
SI void qmul_4(const v4 a[4], const v4 b[4], v4 o[4])
{
    o[0] = nmad(a[2], b[1], mad(a[1], b[2], mad(a[0], b[3], mul4(a[3], b[0]))));
    o[1] = nmad(a[0], b[2], mad(a[2], b[0], mad(a[1], b[3], mul4(a[3], b[1]))));
    o[2] = nmad(a[1], b[0], mad(a[0], b[1], mad(a[2], b[3], mul4(a[3], b[2]))));
    o[3] = nmad(a[2], b[2], nmad(a[1], b[1], nmad(a[0], b[0], mul4(a[3], b[3]))));
}
SI void qrot_4(const v4 q[4], const v4 v[3], v4 o[3])
{
    const v4 cx = mad(q[3], v[0], nmad(q[2], v[1], mul4(q[1], v[2]))), cy = mad(q[3], v[1], nmad(q[0], v[2], mul4(q[2], v[0]))), cz = mad(q[3], v[2], nmad(q[1], v[0], mul4(q[0], v[1])));
    const v4 x2 = add4(q[0], q[0]), y2 = add4(q[1], q[1]), z2 = add4(q[2], q[2]);
    o[0] = add4(v[0], nmad(z2, cy, mul4(y2, cz))); o[1] = add4(v[1], nmad(x2, cz, mul4(z2, cx))); o[2] = add4(v[2], nmad(y2, cx, mul4(x2, cy)));
}
SI void put4(jnt* const j[4], v4 q[4], v4 t[4], v4 s[4])
{
    _MM_TRANSPOSE4_PS(q[0], q[1], q[2], q[3]); _MM_TRANSPOSE4_PS(t[0], t[1], t[2], t[3]); _MM_TRANSPOSE4_PS(s[0], s[1], s[2], s[3]);
    for (int k = 0; k < 4; k++) { j[k]->q = q[k]; j[k]->t = t[k]; j[k]->s = s[k]; }
}
static const uint8_t* op3(anim* a, const uint8_t* p)
{
    const uint8_t* e = a->pairs + 16 * RU(p + 4); const uint8_t* end = e + 16 * RU(p + 6);
    if (!in_rig(a, e, (size_t)(end - e))) { a->bad = 1; return p + 8; }
    for (; e < end; e += 16) {
        const jnt *c[4], *pm[4]; jnt* o[4]; v4 own[4]; int any = 0;
        for (int k = 0; k < 4; k++) {
            const int32_t i = (int32_t)RU(e + 4 * k); const uint32_t w = RU(e + 4 * k + 2), pa = w & 0x7FFF; const int top = pa > 0x3FFF;
            c[k] = LP(a, i); o[k] = MP(a, i); pm[k] = top ? &s_idj : MP(a, (int32_t)pa);
            own[k] = w >> 15 && !top ? (any = 1, LP(a, (int32_t)pa)->s) : F1(1);
        }
        v4 q[4], t[4], s[4], Q[4], T[4], S[4], r[4], x[3];
        get4(c, 0, q); get4(c, 1, t); get4(c, 2, s); get4(pm, 0, Q); get4(pm, 1, T); get4(pm, 2, S);
        for (int k = 0; k < 3; k++) { x[k] = mul4(t[k], S[k]); s[k] = mul4(s[k], S[k]); }
        if (any) { _MM_TRANSPOSE4_PS(own[0], own[1], own[2], own[3]); for (int k = 0; k < 3; k++) s[k] = mul4(s[k], rcp4(own[k])); }
        s[3] = F1(1);
        qmul_4(Q, q, r);
        const v4 n = _mm_div_ps(F1(1), _mm_sqrt_ps(_mm_max_ps(mad(r[3], r[3], mad(r[2], r[2], mad(r[1], r[1], mul4(r[0], r[0])))), F1(1e-30f))));
        for (int k = 0; k < 4; k++) r[k] = mul4(r[k], n);
        qrot_4(Q, x, t);
        for (int k = 0; k < 3; k++) t[k] = add4(t[k], T[k]);
        put4(o, r, t, s);
    }
    return p + 8;
}
/* ---- 4: the same pairs, model -> local (a parent's scale from before its group) ---- */
static const uint8_t* op4(anim* a, const uint8_t* p)
{
    const uint8_t* e = a->pairs + 16 * RU(p + 4); const uint8_t* end = e + 16 * RU(p + 6);
    if (!in_rig(a, e, (size_t)(end - e))) { a->bad = 1; return p + 8; }
    for (; e < end; e += 16) {
        const jnt *m[4], *pm[4]; jnt* o[4]; v4 own[4];
        for (int k = 0; k < 4; k++) {
            const int32_t i = (int32_t)RU(e + 4 * k); const uint32_t w = RU(e + 4 * k + 2), pa = w & 0x7FFF; const int top = pa > 0x3FFF;
            m[k] = MP(a, i); o[k] = LP(a, i); pm[k] = top ? &s_idj : MP(a, (int32_t)pa);
            own[k] = w >> 15 && !top ? LP(a, (int32_t)pa)->s : F1(1);
        }
        v4 q[4], t[4], s[4], Q[4], T[4], S[4], r[4], d[3];
        get4(m, 0, q); get4(m, 1, t); get4(m, 2, s); get4(pm, 0, Q); get4(pm, 1, T); get4(pm, 2, S);
        _MM_TRANSPOSE4_PS(own[0], own[1], own[2], own[3]);
        for (int k = 0; k < 3; k++) { Q[k] = neg4(Q[k]); S[k] = rcp4(S[k]); d[k] = sub4(t[k], T[k]); s[k] = mul4(mul4(s[k], own[k]), S[k]); }
        qmul_4(Q, q, r);
        qrot_4(Q, d, t);
        for (int k = 0; k < 3; k++) t[k] = mul4(t[k], S[k]);
        t[3] = s[3] = F1(1);
        put4(o, r, t, s);
    }
    return p + 8;
}

/* ---- 5, 6, 7: {op, flags, s16 joint, u16 n, n x s16 source, padding, offsets / weights} ---- */
SI v4 axes(v4 old, v4 new_, uint32_t mask)      /* the axes of `mask` (bit 0 = x) from new_ */
{
    const __m128i m = _mm_cmpgt_epi32(_mm_and_si128(_mm_set1_epi32((int)mask), _mm_setr_epi32(1, 2, 4, 0)), _mm_setzero_si128());
    return _mm_blendv_ps(old, new_, _mm_castsi128_ps(m));
}
static v4 axes_turn(v4 old, v4 new_, uint32_t mask)
{
    if ((mask & 7) == 7) return new_;
    float x[3], y[3]; q2euler(old, x); q2euler(new_, y);
    return euler2q(mask & 1 ? y[0] : x[0], mask & 2 ? y[1] : x[1], mask & 4 ? y[2] : x[2]);
}
SI const uint8_t* after_list(const uint8_t* p, uint32_t n) { return p + ((6 + 2 * n + 3) & ~3u); }
SI v4 add_turn(v4 sum, v4 q) { return dot4(q, sum) < 0 ? sub4(sum, q) : add4(sum, q); }
static const uint8_t* op5(anim* a, const uint8_t* p)
{
    const uint32_t fl = p[1], n = RU(p + 4); const uint8_t* w = after_list(p, n);
    v4 v = MP(a, RH(p + 6))->t;
    if (n > 1) {
        v = scale(v, RF(w));
        for (uint32_t i = 1; i < n; i++) v = mad(MP(a, RH(p + 6 + 2 * i))->t, F1(RF(w + 4 * i)), v);
    }
    if (n != 1) w += 4 * n;
    if (fl & 8) { v = add4(v, V(RF(w), RF(w + 4), RF(w + 8), 0)); w += 12; }
    jnt* d = MP(a, RH(p + 2));
    d->t = axes(d->t, v, fl & 7);
    return w;
}
static const uint8_t* op6(anim* a, const uint8_t* p)
{
    const uint32_t fl = p[1], n = RU(p + 4); const uint8_t* w = after_list(p, n);
    v4 q = MP(a, RH(p + 6))->q;
    if (n > 1) {
        q = scale(q, RF(w));
        for (uint32_t i = 1; i < n; i++) q = add_turn(q, scale(MP(a, RH(p + 6 + 2 * i))->q, RF(w + 4 * i)));
        q = norm4(q);
    }
    if (n != 1) w += 4 * n;
    if (fl & 8) { q = norm4(qmul(RV(w), q)); w += 16; }
    jnt* d = MP(a, RH(p + 2));
    d->q = axes_turn(d->q, q, fl);
    return w;
}
static uint32_t op7_len(const uint8_t* p)
{
    const uint32_t n = RU(p + 4);
    return ((6 + 2 * n + 3) & ~3u) + (p[1] & 7 ? 12 * n : 0) + (p[1] & 56 ? 16 * n : 0) + (n != 1 ? 4 * n : 0);
}
static const uint8_t* op7(anim* a, const uint8_t* p)
{
    const uint32_t fl = p[1], n = RU(p + 4); const uint8_t* to = after_list(p, n);
    const uint8_t* qo = to + (fl & 7 ? 12 * n : 0); const uint8_t* w = qo + (fl & 56 ? 16 * n : 0);
    jnt* d = MP(a, RH(p + 2));
    if (fl & 7) {
        v4 v = _mm_setzero_ps();
        for (uint32_t i = 0; i < n; i++) {
            const jnt* s = MP(a, RH(p + 6 + 2 * i));
            const v4 o = V(RF(to + 12 * i), RF(to + 12 * i + 4), RF(to + 12 * i + 8), 0), x = add4(qrot(s->q, mul4(o, s->s)), s->t);
            v = n == 1 ? x : mad(x, F1(RF(w + 4 * i)), v);
        }
        d->t = axes(d->t, v, fl & 7);
    }
    if (fl & 56) {
        v4 q = IDQ;
        for (uint32_t i = 0; i < n; i++) {
            const v4 x = norm4(qmul(MP(a, RH(p + 6 + 2 * i))->q, RV(qo + 16 * i)));
            if (n == 1) q = x;
            else q = i ? add_turn(q, scale(x, RF(w + 4 * i))) : scale(x, RF(w));
        }
        if (n > 1) q = norm4(q);
        if (n) d->q = axes_turn(d->q, q, fl >> 3);
    }
    return n != 1 ? w + 4 * n : w;
}

/* ---- 8: {op, u8 n joints, u8 m more sources, u8 c curves, u16 keys}, c x {u16 to, u16 from, u16 keys, s8 to-kind, s8
 * from-kind}, the keys {at, value, slope in, slope out}, n + m s16 joints. Kinds: 0-2 scale x y z, 3-5 angle x y z of the
 * n-th listed joint, 6-8 place x y z, 9-12 a float channel. A curve = cubic Bezier between two keys. ---- */
#define OP8_J 512
SI int ref_turn(const anim* a, int32_t j, v4* q)
{
    if (!a->refi || !a->refq || (uint32_t)j >= a->tot || a->refi[j] >= 0xFE) return 0;
    const uint8_t* r = a->refq + 16 * a->refi[j];
    if (!in_rig(a, r, 16)) return 0;
    *q = RV(r);
    return 1;
}
static float* op8_chan(const anim* a, int kind, uint32_t i, float (*E)[4], uint32_t nj, float* none)
{
    if (kind < 0 || kind > 12) return none;
    if (kind >= 9) return CH(a, i);
    if (kind >= 3 && kind <= 5) return i < nj ? &E[i][kind - 3] : none;
    return (float*)(kind < 3 ? &LP(a, (int32_t)i)->s : &LP(a, (int32_t)i)->t) + kind % 3;
}
static uint32_t op8_len(const uint8_t* p) { return (8 + 8 * (uint32_t)p[3] + 16 * RU(p + 4) + 2 * ((uint32_t)p[1] + p[2]) + 3) & ~3u; }
static const uint8_t* op8(anim* a, const uint8_t* p)
{
    const uint32_t n = p[1], nj = n + p[2], nc = p[3];
    const uint8_t *cv = p + 8, *k = cv + 8 * nc, *jl = k + 16 * RU(p + 4);
    float E[OP8_J][4], none = 0; v4 ref;
    for (uint32_t i = 0; i < nj; i++) {
        const int32_t j = RH(jl + 2 * i); const v4 q = LP(a, j)->q;
        q2euler(ref_turn(a, j, &ref) ? qmul(conj4(ref), q) : q, E[i]);
        E[i][3] = E[i][2];
    }
    for (uint32_t c = 0; c < nc; c++, cv += 8) {
        none = 0;
        const float x = *op8_chan(a, (int8_t)cv[7], RU(cv + 2), E, nj, &none);
        const uint32_t nk = RU(cv + 4); uint32_t s = 0;
        if (k + 16 * (nk ? nk : 1) > jl) { a->bad = 1; break; }
        while (s + 1 < nk && (x > RF(k + 16 * s + 16) || RF(k + 16 * s) > x)) s++;
        float v;
        if (s + 1 >= nk) v = RF(k) > x || !nk ? RF(k + 4) : RF(k + 16 * (nk - 1) + 4);
        else {
            const uint8_t *A = k + 16 * s, *B = A + 16;
            const float dx = RF(B) - RF(A), t = dx != 0 ? (x - RF(A)) / dx : 0, u = 1.0f - t, b1 = t * (u * u), b2 = u * (t * t);
            v = fmad(fmad(t, t * t, b2 * 3.0f), RF(B + 4), fmad(fmad(u, u * u, b1 * 3.0f), RF(A + 4), b1 * (dx * RF(A + 12))) - b2 * (dx * RF(B + 8)));
        }
        *op8_chan(a, (int8_t)cv[6], RU(cv), E, nj, &none) = v;
        k += 16 * nk;
    }
    for (uint32_t i = 0; i < n; i++) {
        const int32_t j = RH(jl + 2 * i); const v4 q = euler2q(E[i][0], E[i][1], E[i][2]);
        LP(a, j)->q = ref_turn(a, j, &ref) ? qmul(ref, q) : q;
    }
    return p + op8_len(p);
}
/* ---- 9: two lists of {x, y, z, s8 kind, -, s16 joint}: 0 scale, 1 angles, 2 place, 3 scale by ---- */
static const uint8_t* op9(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    for (int l = 0; l < 2; l++) {
        if (a->sp + 4 > a->b1_end) { a->bad = 1; break; }
        const uint32_t n = RU(a->sp); a->sp += 2;
        if (!n) continue;
        const uint8_t* e = data1(a, 16 * (size_t)n);
        if (!e) break;
        for (uint32_t i = 0; i < n; i++, e += 16) {
            jnt* j = LP(a, jidx(a, RH(e + 14)));
            const v4 v = one3(RV(e));
            switch ((int8_t)e[12]) {
            case 0: j->s = v; break;
            case 1: j->q = euler2q(X(v), Y(v), Z(v)); break;
            case 2: j->t = withw(v, SPL(v, 2)); break;
            case 3: j->s = one3(mul4(j->s, v)); break;
            }
        }
    }
    return p + 4;
}

/* ---- 10: a chain of up to four joints turned to look at a point, within limits, at a limited speed ----
 * data 1: per joint (80 B) the axis that looks, the up axis, the rest turn, the limits of the first two angles, {limit lo, hi
 * of the third, its share, joint}; +320 last frame's angles and speed (16 B a joint); +384 the time of the last change of
 * side and the side; +400 the point; +416 {lean, roll}; +432 {speed, strength, dt, now}; +448 count, the joint that leans,
 * u8 only-that-joint. data 2: the angles of this frame (16 B a joint), +64 time and side for the next. */
SI float share_of(float x, float lo, float hi) { const float d = hi - lo; return 1e-4f > d ? (x > lo ? 1.0f : 0.0f) : (x - lo) * (1.0f / d); }
SI float clampf(float x, float lo, float hi) { return lo > x ? lo : x > hi ? hi : x; }
SI float near_mid(float lo, float hi, float a)         /* a brought into lo .. hi, the short way round */
{
    const float m = (hi + lo) * 0.5f, h = (hi - lo) * 0.5f;
    float d = wrap_pi(a - m);
    d = d > h ? h : -h > d ? -h : d;
    return wrap_pi(d + m);
}
/* the same, but the joint stays on its side for a while (0.75 s) instead of flipping from one limit to the other */
static float near_side(float a, float lo, float hi, uint32_t side, int32_t until, uint32_t* oside, int32_t* ountil, int32_t now)
{
    const float f = clampf(share_of(a, lo, hi), 0, 1), r = near_mid(lo, hi, a);
    if (f != 1.0f && f != 0.0f) return r;
    uint32_t s = f == 1.0f ? 2 : 1; int32_t u = until; float o = r;
    if (s != side) {
        if (!(until > now)) u = (int32_t)((uint32_t)now + 1080u);
        else if (side) { o = (hi - lo) * (f > 0.5f ? 0.0f : 1.0f) + lo; s = side; }
    }
    if (oside) { *oside = s; *ountil = u; }
    return o;
}
/* from `x` towards `to` in dt: at most `speed`, slowing down over the last 0.4 s */
static float ease_to(float x, float to, float dt, float speed)
{
    const float T = 0.4f;
    if (1e-4f > speed) return x;
    const float full = speed * (T * 0.5f), off = x - to, d = absf(off);
    float left, start, late;
    if (full > d) { start = d; late = dt; }
    else {
        const float t = (d - full) * (1.0f / speed);
        if (!(dt > t)) { left = d - speed * dt; return off < 0 ? to - left : left + to; }
        start = full; late = dt - t;
    }
    const float acc = speed * (1.0f / (T + T));
    float root = 0; const float disc = acc * start * 4.0f, s = sqrf(disc);
    if (s >= 1e-4f) root = start * (1.0f / (s * 0.5f));       /* acc t^2 = start */
    const float r = root - late;
    left = r > 0 ? acc * r * r : 0;
    return off < 0 ? to - left : left + to;
}
SI v4 axis_or(v4 v, v4 other) { const float d = dot3(v, v); return xyz0(d > 2e-30f ? scale(v, rsqf(d)) : other); }
static const uint8_t* op10(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    const uint8_t* d = data1(a, 456); uint8_t* o = data2(a, 72);
    if (!d || !o) return p + 4;
    const float want = RF(d + 432), strength = RF(d + 436), dt = RF(d + 440), was = RF(d + 332); const int32_t now = (int32_t)RW(d + 444);
    const uint32_t n = RW(d + 448), lead = RU(d + 452); const int only = d[454] != 0;
    const uint32_t side = d[388]; const int32_t until = (int32_t)RW(d + 384);
    float speed = want;
    if (!(1e-4f > absf(was - want))) {
        const float st = dt * (want * 4.0f);
        speed = want > was ? (want > was + st ? was + st : want) : (was - st > want ? was - st : want);
    }
    const v4 goal = RV(d + 400);
    mat M = j2mat(MP(a, parent(a, jidx(a, (int32_t)RW(d + 76)))));
    uint32_t nside = 0; int32_t nuntil = (int32_t)0x80000000;
    for (uint32_t i = 0; i < n && i < 4; i++) {
        const uint8_t* e = d + 80 * i;
        const int32_t j = jidx(a, (int32_t)RW(e + 76)); const int32_t pj = parent(a, j);
        jnt *L = LP(a, j);
        if (i) { if (pj < 0) *MP(a, j) = *L; else to_model(a, j); }
        const mat P = M;
        M = j2mat(MP(a, j));
        const float sh = RF(e + 72);
        if (1e-4f > absf(sh)) { WV(o + 16 * i, _mm_setr_ps(0, 0, 0, speed)); continue; }
        const v4 rest = RV(e + 32), crest = conj4(rest);
        float E[3];
        if (only && i != lead) q2euler(qmul(crest, L->q), E);
        else {
            const v4 up = RV(e + 16); const mat Pi = minv3(&P);
            mat F, G;
            F.r[0] = axis_or(mdir(&Pi, sub4(goal, M.r[3])), V(1, 0, 0, 0));
            F.r[1] = axis_or(cross(up, F.r[0]), V(0, 1, 0, 0));
            F.r[2] = axis_or(cross(F.r[0], F.r[1]), V(0, 0, 1, 0));
            F.r[3] = IDQ;
            G.r[0] = xyz0(norm3(mdir(&Pi, mdir(&M, RV(e)))));
            G.r[1] = axis_or(cross(up, G.r[0]), V(0, 1, 0, 0));
            G.r[2] = axis_or(cross(G.r[0], G.r[1]), V(0, 0, 1, 0));
            G.r[3] = IDQ;
            const mat Gi = minv3(&G), R = mmul(&Gi, &F);
            q2euler(qmul(crest, qmul(m2q(&R), L->q)), E);
            const float r = 1.0f / sh, lo = RF(e + 64) * r, hi = RF(e + 68) * r;
            const mat Q = q2rot(rest), Qi = minv3(&Q); const v4 u = mdir(&Qi, up);
            const int third = Z(u) > (Y(u) > X(u) ? Y(u) : X(u)), second = !third && Y(u) > X(u);
            E[2] = third ? near_side(E[2], lo, hi, side, until, &nside, &nuntil, now) : near_mid(lo, hi, E[2]);
            const float t = share_of(E[2], lo, hi);
            float lo1 = RF(e + 56) * r, hi1 = RF(e + 60) * r;
            if (i == lead) {
                const float c = absf(t * 2.0f - 1.0f), k = sqrf(1.0f - c * c), l8 = lo1 * 0.8f, h9 = hi1 * 0.95f;
                lo1 = l8 * k + (lo1 - l8); hi1 = h9 * k + (hi1 - h9);
            }
            E[1] = near_mid(lo1, hi1, E[1]);
            if (i == lead) {
                const float l = RF(d + 416) * r, m = absf(l), v = (m + m) * (t * t) - m;
                E[0] = l < 0 ? -v : v;
                E[1] += RF(d + 420);
            } else {
                const float lo0 = RF(e + 48) * r, hi0 = RF(e + 52) * r;
                E[0] = !third && !second ? near_side(E[0], lo0, hi0, side, until, NULL, NULL, now) : near_mid(lo0, hi0, E[0]);
            }
        }
        if (!(1e-4f > absf(strength))) {            /* from last frame's angles: the slowest of the three sets the pace */
            const uint8_t* z = d + 320 + 16 * i; float x[3], k = 1, f[3];
            for (int m = 0; m < 3; m++) {
                x[m] = RF(z + 4 * m);
                if (!(absf(x[m]) <= 3.4e38f)) x[m] = E[m];   /* never filled (NaN here, finite on the SPU): no easing this frame */
                const float df = E[m] - x[m];
                f[m] = absf(df) > 1e-4f ? (ease_to(x[m], E[m], dt, speed) - x[m]) * (1.0f / df) : 1.0f;
            }
            k = f[1] > f[2] ? f[2] : f[1]; k = f[0] > k ? k : f[0];
            for (int m = 0; m < 3; m++) E[m] = k * (E[m] - x[m]) + x[m];
        }
        WV(o + 16 * i, _mm_setr_ps(E[0], E[1], E[2], speed));
        L->q = slerp(L->q, qmul(rest, euler2q(E[0], E[1], E[2])), sh * strength);
        if (pj < 0) *MP(a, j) = *L; else to_model(a, j);
    }
    WW(o + 64, (uint32_t)nuntil); o[68] = (uint8_t)nside;
    return p + 4;
}

/* ---- 11: five points kept in a moving frame (data 1: the frame 4x4, 5 x {s16 joint or -1, u8 inside, -, float keep};
 * 5 x 32 B last frame's {u8 inside, .., the point}); data 2: the same records for the next frame ---- */
static const uint8_t* op11(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    const uint8_t *f = data1(a, 104), *was = data1(a, 160); uint8_t* o = data2(a, 160);
    if (!f || !was || !o) return p + 4;
    const mat F = RM(f), Fi = minv(&F);
    for (int i = 0; i < 5; i++, was += 32, o += 32) {
        const uint8_t* e = f + 64 + 8 * i; const int32_t j = RH(e);
        if (j == -1) continue;
        v4* t = &MP(a, j)->t; const v4 tv = *t;
        memcpy(o, was, 32);
        v4 v = RV(o + 16);
        /* a record the game never filled holds all ones: NaN here, but a huge finite number on the SPU (its floats have no NaN or
         * infinity), so there the joint's children still got finite places. Here the NaN spread to them, and the first punch sent
         * Cole back to his last save (2026-12-18). Such a point moves nothing,
         * and the record starts again. */
        if (bad3(v)) { o[0] = e[2]; WV(o + 16, e[2] ? mpoint(&F, tv) : _mm_setzero_ps()); continue; }
        if (o[0] != e[2]) {                          /* it went in or out: start from where the joint is */
            o[0] = e[2];
            if (e[2]) { WV(o + 16, mpoint(&F, tv)); continue; }
            v = sub4(mpoint(&Fi, v), tv);
            WV(o + 16, v);
        }
        if (e[2]) *t = mpoint(&Fi, v);
        else {
            const float k = RF(e + 4);
            if (1.0f > k) *t = add4(tv, nmad(v, F1(k), v));
        }
    }
    return p + 4;
}

/* ---- 12: {op, -, 5 x s16 joint}: two joints turned and three moved by two values in the list itself ---- */
static const uint8_t* op12(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 16;
    const float u = RF(a->sp), v = RF(a->sp + 4), w = absf(u);
    a->sp += 8;
    float s, c; sincos1((v * 0.436332256f + v * w * 0.0872664526f) * -0.5f, &s, &c);
    const v4 q = norm4(V(s, 0, 0, c));
    for (int i = 0; i < 2; i++) { jnt* j = LP(a, RH(p + 2 + 2 * i)); j->q = qmul(q, j->q); }
    v4* t = &LP(a, RH(p + 6))->t;
    *t = add4(*t, V(0, 0, -10.0f * w, 0));
    for (int i = 0; i < 2; i++) { t = &LP(a, RH(p + 8 + 2 * i))->t; *t = add4(*t, V(-15.0f * u, -30.0f * v, 0, 0)); }
    return p + 16;
}

/* ---- 13: springs set off by an impulse, n x {place, speed, turn, turning speed, {s32 joint, most way, most angle, -},
 * {frequency, damping, -, -}}, +576 n, +580 the time since ---- */
static v4 spring(float w, float z, float t, v4 x, v4 v)          /* where a damped spring is after t (it rests at 0) */
{
    if (z > 1.0f) {
        const float r = sqrf(z * z - 1.0f), a = w * (r - z), b = w * (-z - r);
        if (!(a - b > 1e-30f)) return x;               /* no frequency: 1/(b - a) would be infinite (finite on the SPU) */
        const v4 c = scale(sub4(scale(x, a), v), 1.0f / (b - a));
        return nmad(c, F1(exp_(t * b)), scale(add4(c, x), exp_(t * a)));
    }
    if (z == 1.0f) return scale(mad(F1(t), mad(F1(w), x, v), x), exp_(-w * t));
    const float wd = w * sqrf(1.0f - z * z);
    float s, c; sincos1(t * wd, &s, &c);
    return scale(mad(x, F1(c), scale(mad(F1(w * z), x, v), s * rcpf(wd))), exp_(t * -(w * z)));
}
SI float half_angle(v4 q) { return atan2_(len3(q), W(q)); }
SI v4 axis_of(v4 q) { const float d = dot3(q, q); return d > 2e-30f ? scale(q, rsqf(d)) : V(1, 0, 0, 0); }
SI v4 spring_turn(float w, float t, v4 q, v4 v)                  /* the same for a turn, critically damped */
{
    const float e = exp_(-w * t), l = len3(v);
    const v4 spin = quat_aa(l > 1.4e-15f ? scale(v, 1.0f / l) : _mm_setzero_ps(), l * e * t * 0.5f);
    return qmul(quat_aa(axis_of(q), half_angle(q) * e * fmad(w, t, 1.0f)), spin);
}
static const uint8_t* op13(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    const uint8_t* d = data1(a, 584);
    if (!d) return p + 4;
    const int32_t n = (int32_t)RW(d + 576) < 6 ? (int32_t)RW(d + 576) : 6; const float t = RF(d + 580);
    for (int32_t i = 0; i < n; i++) {
        const uint8_t* e = d + 96 * i; const int32_t j = (int32_t)RW(e + 64);
        const float w = RF(e + 80);
        const v4 x = spring(w, RF(e + 84), t, RV(e), RV(e + 16)), r = spring_turn(w, t, RV(e + 32), RV(e + 48));
        /* the spring works in the world: into the parent's space */
        mat M = j2mat(MP(a, parent(a, j)));
        for (int k = 0; k < 3; k++) M.r[k] = mdir(&a->root, M.r[k]);
        const mat Mi = minv3(&M), Q = q2rot(r);
        mat D = mmul(&M, &Q);
        for (int k = 0; k < 3; k++) D.r[k] = mdir(&Mi, D.r[k]);
        D = mortho(&D);
        v4 q = m2q(&D);
        const float half = half_angle(q), most = RF(e + 72);
        if (absf(half + half) > most) q = quat_aa(axis_of(q), clampf(half + half, -most, most) * 0.5f);
        v4 m = mdir(&Mi, x);
        const float l2 = dot3(m, m), far_ = RF(e + 68);
        if (l2 > far_ * far_) m = scale(m, far_ * rsqf(l2));
        jnt* L = LP(a, j);
        L->t = add4(L->t, m);
        L->q = qmul(L->q, q);
    }
    return p + 4;
}

/* ---- 14: a hanging chain ----
 * data 1a: {u16 n, u16 links at, -, u16 colliders at}; a link (28 B) {-, pitch lo, yaw lo, -, pitch hi, yaw hi, s16 joint,
 * s16 collider or -1}; a collider (20 B) {x, y, z, radius | plane, s16 joint, u8 kind (0 plane, 1 ball), u8 inside}.
 * 1b: pull; the last link's end; {s32 steps, stiffness, drag, drag against the parent link}; {most bend, dt, -, -}.
 * 1c: per link (80 B) its rest frame 4x4 and the next joint in it. 1d: last frame's state, copied to data 2 and moved on:
 * the first joint's place, then {place, speed} a link. */
static float ball_hit(v4 p, v4 d, v4 c, float r, float t[2])     /* where p + d t meets the ball: 1 = it does */
{
    const float aa = dot3(d, d); const v4 m = sub4(p, c); const float b = dot3(d, m), g = fmad(b, b, -(aa * (dot3(m, m) - r * r)));
    const float s = sqrf(g), i = rcpf(aa);
    t[0] = i * (-s - b); t[1] = i * (s - b);
    return g;
}
static float widest(const mat* m)
{
    float x = dot3(m->r[0], m->r[0]), y = dot3(m->r[1], m->r[1]), z = dot3(m->r[2], m->r[2]);
    x = x > y ? x : y; return sqrf(x > z ? x : z);
}
SI float root2(float x) { return x < 0 ? -2.0f * sqrf(-x) : sqrf(x); }   /* the game's root of a negative number */
static v4 off_ball(const anim* a, const uint8_t* c, v4 from, v4 pos)
{
    mat M = j2mat(MP(a, RH(c + 16))); M = mmul(&M, &a->root);
    const v4 o = mpoint(&M, RV(c)); const float r = widest(&M) * RF(c + 12);
    const int inside = c[19];
    const v4 d = sub4(pos, from); float t[2];
    if (1e-4f > dot3(d, d)) return pos;
    const float g = ball_hit(from, d, o, r, t);
    t[0] = clampf(t[0], 0, 1); t[1] = clampf(t[1], 0, 1);
    if (0 > g || t[0] == t[1]) return pos;
    if (t[0] == 0 && inside && t[1] == 1.0f) return pos;
    const int in = 1e-5f > absf(t[0]);
    if (in != inside) return pos;
    /* the plane through the start, the ball's middle and the point: y to the middle */
    mat F;
    const v4 y = norm3(sub4(o, from)), z0 = cross(y, norm3(d)); const float z2 = dot3(z0, z0);
    F.r[2] = xyz0(z2 > 2e-30f ? scale(z0, rsqf(z2)) : V(Y(y), -X(y), 0, 0));
    F.r[1] = xyz0(y); F.r[0] = xyz0(norm3(cross(F.r[2], y))); F.r[3] = IDQ;
    const mat Fi = minv3(&F);
    const v4 co = mdir(&Fi, o), cf = mdir(&Fi, from), m = sub4(co, cf), v = sub4(mdir(&Fi, pos), cf);
    const float tan2 = dot3(m, m) - r * r, v2 = dot3(v, v);
    if (!in && !(tan2 > v2)) {                       /* long enough to touch: along the tangent */
        const float th = atan2_(r, root2(tan2)), be = angle_between(m, v, NULL);
        const mat R = axis_angle(V(0, 0, 1, 0), (th > 0 && be > 0) || (th < 0 && be < 0) ? -th : th);
        return mad(norm3(mdir(&F, xyz0(mdir(&R, m)))), F1(len3(d)), from);
    }
    const float R = r + (in ? -0.099999994f : 0.099999994f), R2 = R * R, dy = Y(cf) - Y(co), dy2 = dy * dy, k = v2 - R2 - dy2;
    const float ux = root2(fmad(k, k, dy2 * (R2 * -4.0f)) * rcpf(dy2 * -4.0f)), h = root2(R2 - ux * ux), uy = (Y(co) > Y(cf) ? -h : h) + Y(co);
    const v4 p0 = mdir(&F, V(X(co) - ux, uy, Z(cf), 0)), p1 = mdir(&F, V(X(co) + ux, uy, Z(cf), 0));
    const v4 d0 = sub4(pos, p0), d1 = sub4(pos, p1);
    return withw(dot3(d0, d0) > dot3(d1, d1) ? p1 : p0, F1(1));
}
static v4 off_plane(const anim* a, const uint8_t* c, v4 from, v4 pos)
{
    mat M = j2mat(MP(a, RH(c + 16))); M = mmul(&M, &a->root);
    const mat Mi = minv(&M); const v4 n = RV(c), f = mpoint(&Mi, from), q = mpoint(&Mi, pos);
    const float w = W(n), df = dot3(n, f) - w, dp = dot3(n, q) - w;
    if (1e-4f > absf(df - dp) || (df < 0) == (dp < 0) || c[19] != (df < 0)) return pos;
    const v4 lift = scale(n, c[19] ? -0.001f : 0.001f);
    const v4 A = mpoint(&M, add4(nmad(n, F1(df), f), lift)), B = mpoint(&M, add4(nmad(n, F1(dp), q), lift)), ab = sub4(B, A);
    const float r = len3(sub4(from, pos)); float t[2];
    const float g = ball_hit(A, ab, from, r, t);
    if (!(0 > g) && !(1e-4f > dot3(ab, ab))) return mad(F1(t[1]), ab, A);
    const float x = X(n), y = Y(n), z = Z(n);
    const v4 e = mdir(&M, 1e-4f > absf(z) ? V(-y, x, 0, 0) : 1e-4f > absf(y) ? V(-z, 0, x, 0) : V(0, -z, y, 0));
    ball_hit(A, sub4(add4(A, e), A), from, r, t);
    return mad(F1(t[1]), e, A);
}
SI void yaw_pitch(v4 v, float* yaw, float* pitch) { const float x = X(v), y = Y(v); *yaw = atan2_(y, x); *pitch = atan2_(Z(v), sqrf(x * x + y * y)); }
static mat turn_between(v4 from, v4 to)               /* the turn that takes `from` to `to` */
{
    static const mat id = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } } };
    const float lf = len3(from), lt = len3(to);
    if (1e-4f > lf || 1e-4f > lt) return id;
    const v4 c = cross(from, to); const float l = len3(c);
    const v4 ax = l > 1e-4f ? scale(c, 1.0f / l) : perp3(from);
    const float co = clampf(dot3(from, to) * (1.0f / (lf * lt)), -1, 1), si = sqrf(1.0f - co * co);
    const v4 k = scale(ax, 1.0f - co); const float x = X(ax) * si, y = Y(ax) * si, z = Z(ax) * si;
    mat m;
    m.r[0] = xyz0(mad(SPL(ax, 0), k, V(co, z, -y, 0)));
    m.r[1] = xyz0(mad(SPL(ax, 1), k, V(-z, co, x, 0)));
    m.r[2] = xyz0(mad(SPL(ax, 2), k, V(y, -x, co, 0)));
    m.r[3] = IDQ;
    return m;
}
static void chain(anim* a, const uint8_t* h, const uint8_t* g, const uint8_t* rest, uint8_t* st)
{
    const uint32_t n = RU(h); const uint8_t *links = h + RU(h + 2), *col = h + RU(h + 6);
    const int32_t j0 = RH(links + 24);
    mat P = j2mat(MP(a, parent(a, j0))); P = mmul(&P, &a->root);
    const v4 top = mpoint(&a->root, MP(a, j0)->t), pull = RV(g);
    const float dt = RF(g + 52), bend = RF(g + 48), stiff = RF(g + 36), drag = RF(g + 40), dragp = RF(g + 44);
    const int32_t steps = (int32_t)RW(g + 32);
    /* state the game never filled (all ones: NaN here, finite on the SPU) would stay NaN for good: start it from the pose */
    if (bad3(RV(st))) WV(st, one3(top));
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* z = st + 16 + 32 * i;
        if (bad3(RV(z)) || bad3(RV(z + 16))) { WV(z, one3(mpoint(&a->root, MP(a, RH(links + 28 * i + 24))->t))); WV(z + 16, _mm_setzero_ps()); }
    }
    const v4 vel0 = scale(sub4(top, RV(st)), rcpf(dt));
    const mat R0 = RM(rest); const v4 dir0 = mdir(&P, mdir(&R0, RV(rest + 64)));
    WV(st, one3(top));
    if (steps <= 0 || !n) return;
    const float h_ = dt * (1.0f / (float)steps);
    const float kd = (-1.0f > -h_ * drag ? -1.0f : -h_ * drag) + 1.0f, kp = -1.0f > -h_ * dragp ? -1.0f : -h_ * dragp;
    for (int32_t s = 0; s < steps; s++) {
        mat M = P;
        v4 hang = mad(vel0, F1(h_ * (float)(s + 1 - steps)), top), hv = vel0, end = RV(g + 16), dir = dir0;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *l = links + 28 * i, *r = rest + 80 * i; uint8_t* z = st + 16 + 32 * i;
            const int32_t j = RH(l + 24); jnt* L = LP(a, j);
            const mat Mi = minv(&M), R = RM(r);
            const v4 pos = RV(z), vel = RV(z + 16), d = sub4(pos, hang);
            v4 ax; const float an = angle_between(d, dir, &ax);
            v4 v = mad(vel, F1(kd), scale(sub4(vel, hv), kp));
            v4 side = cross(ax, d); side = _mm_shuffle_ps(side, side, _MM_SHUFFLE(2, 2, 1, 0));     /* (the fourth number of a speed goes back to the game as it makes it) */
            v = mad(pull, F1(h_), mad(F1(an * (h_ * stiff)), side, v));
            v4 x = mad(F1(h_), v, pos);
            /* the link keeps its length: the next joint (the last link: the given end) in this joint's space */
            if (i + 1 < n) {
                mat B = j2mat(MP(a, j)); B = mmul(&B, &a->root);
                const mat Bi = minv(&B);
                end = mpoint(&Bi, mpoint(&a->root, MP(a, RH(l + 52))->t));
            } else if (i) {
                mat A = j2mat(MP(a, RH(l - 4))), B = j2mat(MP(a, j));
                A = mmul(&A, &a->root); B = mmul(&B, &a->root);
                const mat Bi = minv3(&B);
                end = mdir(&Bi, mdir(&A, end));
            }
            const v4 u = axis_or(sub4(x, hang), V(1, 0, 0, 0));
            x = mad(u, F1(len3(end)), hang);
            /* the link's swing from its rest place, within its limits */
            const mat Ri = minv3(&R); const v4 rp = RV(r + 64);
            float yaw, pit, yaw0, pit0;
            yaw_pitch(mdir(&Ri, sub4(mpoint(&Mi, x), L->t)), &yaw, &pit); yaw_pitch(rp, &yaw0, &pit0);
            yaw = yaw0 + clampf(yaw - yaw0, RF(l + 8), RF(l + 20)); pit = pit0 + clampf(pit - pit0, RF(l + 4), RF(l + 16));
            float sy, cy, sp, cp; sincos1(yaw, &sy, &cy); sincos1(pit, &sp, &cp);
            x = mpoint(&M, add4(mdir(&R, scale(V(cp * cy, cp * sy, sp, 0), len3(rp))), L->t));
            v4 nd = sub4(x, hang);
            const float over = angle_between(nd, dir, NULL) - bend;
            if (over > 0) { const mat T = axis_angle(u, over);         /* (about the link itself: so the game does it) */ nd = mdir(&T, nd); x = add4(hang, nd); }
            const int32_t ci = RH(l + 26);
            if (ci >= 0 && 20 * ci + 20 <= a->b1_end - col) {
                const uint8_t* c = col + 20 * ci;
                if (c[18] == 0) x = off_plane(a, c, hang, x);
                else if (c[18] == 1) x = off_ball(a, c, hang, x);
            }
            /* along the link the speed of what it hangs from, across it its own */
            hv = mad(u, F1(dot3(hv, u)), nmad(u, F1(dot3(v, u)), v));
            WV(z, one3(x)); WV(z + 16, hv);
            /* the joint turned to the link */
            const mat T = turn_between(mdir(&R, rp), sub4(mpoint(&Mi, x), L->t));
            mat C = mmul(&R, &T); C = mortho(&C);
            L->q = m2q(&C);
            jnt lj = *L; mat Q = q2rot(lj.q);
            const v4 ps = own_scale(a, j) ? rcp4(LP(a, parent(a, j))->s) : F1(1);
            for (int k = 0; k < 3; k++) Q.r[k] = mul4(mul4(Q.r[k], k == 0 ? SPL(lj.s, 0) : k == 1 ? SPL(lj.s, 1) : SPL(lj.s, 2)), withw(ps, F1(1)));
            Q.r[3] = one3(lj.t);
            M = mmul(&Q, &M);
            hang = x; dir = nd;
        }
    }
}
static const uint8_t* op14(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    const uint8_t* h = data1(a, 8);
    if (!h) return p + 4;
    const uint32_t n = RU(h), at = RU(h + 2), many = n ? n : 1;
    const uint8_t *g = data1(a, 56), *rest = data1(a, 80 * (size_t)many), *was = data1(a, 16 + 32 * (size_t)n); uint8_t* st = data2(a, 16 + 32 * (size_t)n);
    if (a->bad || at + 28 * (size_t)many > (size_t)(a->b1_end - h) || RU(h + 6) > a->b1_end - h || (int32_t)RW(g + 32) > 256) { a->bad = 1; return p + 4; }
    memcpy(st, was, 16 + 32 * (size_t)n);
    chain(a, h, g, rest, st);
    return p + 4;
}

/* ---- 16: {s16: -, upper, lower, end, after the end, target; u16 channel of the swing, of the strength; bend axis, rest bend;
 * lower's rest turn; upper's rest turn; the target's offset turn}: the two bones of a limb put the end joint on the
 * target. strength >= 0: instead of the channel's ---- */
static void two_bone(anim* a, const uint8_t* b, float strength, int model_too)
{
    const float w = strength >= 0 ? strength : *CH(a, RU(b + 14));
    if (1e-4f > absf(w)) return;
    const int32_t j0 = RH(b + 2), j1 = RH(b + 4), j2 = RH(b + 6), j3 = RH(b + 8), jt = RH(b + 10), jp = parent(a, j0);
    const jnt *T = MP(a, jt), *m0 = MP(a, j0), *m1 = MP(a, j1), *m2 = MP(a, j2);
    jnt *l0 = LP(a, j0), *l1 = LP(a, j1), *l2 = LP(a, j2), *l3 = LP(a, j3);
    const v4 tq = qmul(T->q, RV(b + 64));
    const v4 to = sub4(sub4(T->t, qrot(tq, mul4(l3->t, l2->s))), m0->t);
    const float d = len3(to), a0 = len3(sub4(m1->t, m0->t)), a1 = len3(sub4(m2->t, m1->t)), all = a0 + a1;
    v4 grow = F1(1);                                  /* too far: the limb is stretched, thinner by the same volume */
    if (d > all && all > 1e-6f) { const float k = d * (1.0f / all), t = sqrf(1.0f / k); grow = V(k, t, t, 1); }
    const float soft = all * 0.02f, s0 = all - soft;
    float len = d;                                    /* near its full length the bend runs out smoothly */
    if (d > s0) len = d > all + soft ? all : d + (d - s0) * (d - s0) * (1.0f / ((s0 - all) * 4.0f));
    const float bend = acos1(clampf(((len * len - a0 * a0) - a1 * a1) * rcpf(a1 * (a0 + a0)), -1, 1));
    jnt n0 = *l0, n1 = *l1;
    n1.q = qmul(RV(b + 32), quat_aa(xyz0(RV(b + 16)), (bend - RF(b + 28)) * 0.5f)); n1.s = mul4(n1.s, grow);
    n0.q = RV(b + 48); n0.s = mul4(n0.s, grow);
    const jnt *pl = jp > -1 ? LP(a, jp) : &s_idj, *pm = jp > -1 ? MP(a, jp) : &s_idj;
    jnt x0 = compose(&n0, pl, pm, own_scale(a, j0)), x1 = compose(&n1, &n0, &x0, own_scale(a, j1));
    const jnt x2 = compose(l2, &n1, &x1, own_scale(a, j2));
    /* the upper joint turned so that the end points at the target, then swung round that line */
    v4 ax; const float an = angle_between(sub4(x2.t, m0->t), to, &ax);
    const mat P = j2mat(pm), Po = mortho(&P);
#define INTO(v) norm3(V(dot3(Po.r[0], v), dot3(Po.r[1], v), dot3(Po.r[2], v), 0))
    const mat R1 = axis_angle(INTO(ax), an), R2 = axis_angle(INTO(to), *CH(a, RU(b + 12)));
#undef INTO
    mat Q = q2rot(n0.q); Q = mmul(&Q, &R1); Q = mmul(&Q, &R2);
    n0.q = m2q(&Q);
    x0 = compose(&n0, pl, pm, own_scale(a, j0)); x1 = compose(&n1, &n0, &x0, own_scale(a, j1));
    l0->q = slerp(l0->q, n0.q, w); l0->s = one3(lerp(l0->s, n0.s, w));
    l1->q = slerp(l1->q, n1.q, w); l1->s = one3(lerp(l1->s, n1.s, w));
    l2->q = slerp(l2->q, qmul(conj4(x1.q), tq), w);
    l3->q = slerp(l3->q, qmul(conj4(tq), MP(a, parent(a, jt))->q), w);
    if (model_too) { to_model(a, j0); to_model(a, j1); to_model(a, j2); to_model(a, j3); }
}
static const uint8_t* op16(anim* a, const uint8_t* p)
{
    if (wanted(a)) two_bone(a, p + 4, -1.0f, 0);
    return p + 84;
}

/* ---- 15 and 17: a joint blended onto a place ----
 * the joint's axes without its own scale; turned back by `own` and on by `goal` (both from no turn, by the share w) */
static mat unscaled(const anim* a, int32_t j) { const mat M = j2mat(MP(a, j)); return unscale(M, LP(a, j)->s); }
SI mat turned_on(const mat* M, v4 own, v4 goal, float w)
{
    const mat A = q2rot(nlerp_id(own, w)), Ai = minv3(&A), B = q2rot(nlerp_id(goal, w)), T = mmul(M, &Ai);
    return mmul(&T, &B);
}
SI v4 basis_q(const mat* M) { const mat B = maxes(M->r[0], M->r[1]); return m2q(&B); }
static void place(anim* a, int32_t j, const mat* N)   /* joint j's local from its wanted model matrix, then its model */
{
    const int32_t p = parent(a, j); jnt* L = LP(a, j);
    mat P = j2mat(p > -1 ? MP(a, p) : &s_idj); mat Pi = minv(&P), X_ = mmul(N, &Pi);
    L->t = X_.r[3];
    if (own_scale(a, j)) { P = unscale(P, LP(a, p)->s); Pi = minv(&P); X_ = mmul(N, &Pi); }
    L->q = basis_q(&X_);
    to_model(a, j);
}
/* joint j to joint t (as it stands against joint ref, when ref is not -1) */
static void carry(anim* a, int32_t j, int32_t t, int32_t ref, float w)
{
    if (w < 0) w = 0;
    const mat M = unscaled(a, j); v4 q, at;
    if (ref == -1) { q = MP(a, t)->q; at = MP(a, t)->t; }
    else {
        const mat A = j2mat(MP(a, j)), C = j2mat(MP(a, ref)), D = j2mat(MP(a, t));
        const mat Ao = mortho(&A), Co = mortho(&C), Do = mortho(&D);
        mat Ai = minv(&Ao), E = mmul(&Co, &Ai), Di = minv(&Do), F = mmul(&Di, &E), G = minv(&F);
        q = m2q(&G);
        Ai = minv(&A); E = mmul(&C, &Ai); Di = minv(&D); F = mmul(&Di, &E); G = minv(&F);
        at = G.r[3];
    }
    mat N = turned_on(&M, basis_q(&M), q, w);
    N.r[3] = one3(lerp(MP(a, j)->t, at, w));
    place(a, j, &N);
}
/* {op, .., two limbs as in 16 at +4 and +84, s16 pairs: grip +164, hand joint +168, the hand +172, carried +176}; the list
 * holds per hand a pose number and what the hand does: 0, 1 the limb alone, 2 the target to the hand and back, 3 the limb, then
 * the weapon to the hand */
static const uint8_t* op15(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 180;
    const uint8_t* v = a->sp; a->sp += 8;     /* (wanted: 16 bytes are there) */
    for (int i = 0; i < 2; i++) {
        if (v[6 + i] <= 1) two_bone(a, p + 4 + 80 * i, -1.0f, 0);
        else if (v[6 + i] == 3) {
            const int32_t h = RH(p + 168 + 2 * i), r = RH(p + 172), l = RH(p + 174);
            two_bone(a, p + 4 + 80 * i, -1.0f, 1);
            to_model(a, h);
            carry(a, RH(p + 176), h, RH(p + 172 + 2 * i), 1.0f);
            to_model(a, parent(a, r)); to_model(a, parent(a, l)); to_model(a, r); to_model(a, l);
        }
    }
    for (int i = 0; i < 2; i++)
        if (v[6 + i] == 2) {
            const uint8_t* b = p + 4 + 80 * i; const uint32_t k = v[2 + i];
            carry(a, RH(p + 164 + 2 * i), RH(p + 172 + 2 * i), -1, 1.0f);
            to_model(a, RH(b + 10));
            two_bone(a, b, k == 0 || k == 2 || k == 3 ? 1.0f : -1.0f, 0);
        }
    return p + 180;
}

/* a 4x4 of the world into the character's space and back out: a = r a ri (full four columns) */
static mat minv4(const mat* m)
{
    float A[4][8];
    for (int i = 0; i < 4; i++) { _mm_storeu_ps(A[i], m->r[i]); for (int k = 0; k < 4; k++) A[i][4 + k] = i == k; }
    for (int c = 0; c < 4; c++) {
        int b = c; for (int i = c + 1; i < 4; i++) if (absf(A[i][c]) > absf(A[b][c])) b = i;
        for (int k = 0; k < 8; k++) { const float t = A[c][k]; A[c][k] = A[b][k]; A[b][k] = t; }
        const float r = rcpf(A[c][c]);
        for (int k = 0; k < 8; k++) A[c][k] *= r;
        for (int i = 0; i < 4; i++) if (i != c) { const float f = A[i][c]; for (int k = 0; k < 8; k++) A[i][k] -= f * A[c][k]; }
    }
    mat o; for (int i = 0; i < 4; i++) o.r[i] = _mm_loadu_ps(A[i] + 4);
    return o;
}
/* ---- 17: records (160 B) of joints locked on to something: {-, .., s16 joint +4, s16 target or -1 +6, u8 space +8 (0 world,
 * 1 world turn only), s8 step +9, u8 order +10, u8 bit 0: the target is a full turn +11, u32 order +12, s32 end, s32 start,
 * place 4x4 +32, turn 4x4 +96}, the count in the first byte of the 16 before them ---- */
static const uint8_t* op17(anim* a, const uint8_t* p)
{
    if (!wanted(a)) return p + 4;
    if (!a->b17) {
        uint8_t* b = data1(a, 16);
        if (!b || 160 * (int8_t)b[0] > a->b1_end - b - 16) { a->bad = 1; return p + 4; }
        a->b17 = b;
    }
    uint8_t* rec_[128]; int n = 0; const int all = (int8_t)a->b17[0], me = (int8_t)p[1];
    for (int i = 0; i < all; i++) {                   /* this step's records, by their order */
        uint8_t* r = a->b17 + 16 + 160 * i; int k;
        if ((int8_t)r[9] != me) continue;
        for (k = n++; k > 0 && (rec_[k - 1][10] > r[10] || (rec_[k - 1][10] == r[10] && RW(rec_[k - 1] + 12) > RW(r + 12))); k--) rec_[k] = rec_[k - 1];
        rec_[k] = r;
    }
    int world = 0;
    for (int i = 0; i < n; i++) world |= rec_[i][8] <= 1;
    if (world) {
        mat R = a->root, Rt, Rit;
        for (int k = 0; k < 4; k++) R.r[k] = withw(R.r[k], k == 3 ? F1(1) : _mm_setzero_ps());
        const mat Ri = minv4(&R);
        Rt = R; Rt.r[3] = IDQ; Rit = Ri; Rit.r[3] = IDQ;
        for (int i = 0; i < n; i++) {
            if (rec_[i][8] > 1) continue;
            for (int m = 32; m <= 96; m += 64) {
                mat A = RM(rec_[i] + m);
                A = rec_[i][8] ? mmul4(&Rt, &A) : mmul4(&R, &A); A = rec_[i][8] ? mmul4(&A, &Rit) : mmul4(&A, &Ri);
                for (int k = 0; k < 4; k++) WV(rec_[i] + m + 16 * k, A.r[k]);
            }
        }
    }
    for (int i = 0; i < n; i++) {
        const uint8_t* r = rec_[i]; const int32_t t0 = (int32_t)RW(r + 20);
        float w = (float)(int32_t)((uint32_t)a->now - (uint32_t)t0) * 0.000694444403f * rcpf((float)(int32_t)(RW(r + 16) - (uint32_t)t0) * 0.000694444403f);
        if (!(w > 0)) continue;
        if (w > 1.0f) w = 1.0f;
        const int32_t j = jidx(a, RH(r + 4)), t = jidx(a, RH(r + 6));
        const mat M = unscaled(a, j); const v4 at = MP(a, j)->t;
        mat N;
        if (t == -1 && !(r[11] & 1)) {
            const mat B = RM(r + 96); const mat Q = q2rot(nlerp_id(mpoint(&B, at), w));
            N = mmul(&M, &Q);
        } else {
            v4 q;
            if (t == -1) { const mat B = RM(r + 96); q = m2q(&B); } else q = MP(a, t)->q;
            N = turned_on(&M, basis_q(&M), q, w);
        }
        if (t == -1) { const mat A = RM(r + 32); N.r[3] = mad(mpoint(&A, at), F1(w), at); }
        else N.r[3] = lerp(at, MP(a, t)->t, w);
        N.r[3] = one3(N.r[3]);
        place(a, j, &N);
    }
    return p + 4;
}

/* the length of the step at p (8 bytes are there), 0 = not a step */
static uint32_t op_len(const uint8_t* p)
{
    const uint32_t n = RU(p + 4), f = (6 + 2 * n + 3) & ~3u;
    switch (p[0]) {
    case 3: case 4: return 8;
    case 5: return f + (n != 1 ? 4 * n : 0) + (p[1] & 8 ? 12 : 0);
    case 6: return f + (n != 1 ? 4 * n : 0) + (p[1] & 8 ? 16 : 0);
    case 7: return op7_len(p);
    case 8: return op8_len(p);
    case 12: return 16;
    case 15: return 180;
    case 16: return 84;
    case 9: case 10: case 11: case 13: case 14: case 17: return 4;
    default: return 0;
    }
}
static const uint8_t* (*const s_ops[18])(anim*, const uint8_t*) = { 0, 0, 0, op3, op4, op5, op6, op7, op8, op9, op10, op11, op12, op13, op14, op15, op16, op17 };
#endif
