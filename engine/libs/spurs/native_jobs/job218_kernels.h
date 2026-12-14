/* job218_kernels.h -- the exact float kernels of job 218 for the native job (native_jobs/job218.c), on a host
 * working buffer `L` (the job's scratch arena, J218_AR bytes; addresses are offsets into it). Generated from
 * natives/spu/job218_clip_native.c (the Edge clip sampler 0x18EC0 and its decoders) and natives/spu/job218_native.c
 * (FK 0x179C0, pose -> 3x4 0x17780, palette 0x18B80, root loop 0x5814): the same float ops in the same order, so the
 * bits are the lifted job's; only the SPU frame writes (save areas, red zone) and the counters are gone. */
#ifndef JOB218_KERNELS_H
#define JOB218_KERNELS_H
#define SPU_LS_SIZE J218_AR
#define SPU_LS_MASK (J218_AR - 1u)
typedef unsigned __int128 u128i;
#define ALL128 (~(u128i)0)

/* ---- exact SPU float ops on one lane ---- */
static inline u128 S(uint32_t x) { u128 v; v._u32[0] = v._u32[1] = v._u32[2] = v._u32[3] = x; return v; }
#define ONE   0x3F800000u
#define HALF  0x3F000000u
#define MONE  0xBF800000u
#define SQ2   0x3FB504F3u
#define NSQ2H 0xBF3504F3u
#define A0 0x3FC90FDAu
#define A1 0x3E5BBFCAu
#define A2 0x3DB63A9Eu
#define A3 0x3D4D8392u
#define S1 0xBE2AAAABu
#define S2 0x3C088887u
#define S3 0xB9500C03u
#define S4 0x3638B94Fu
#define LIN 0x3F7FBE77u

/* ---- LS access, wrapping like the SPU ---- */
static inline uint32_t B8(const uint8_t* L, uint32_t a) { return L[a & 0x3FFFFu]; }
static inline uint32_t U16(const uint8_t* L, uint32_t a) { return B8(L, a) << 8 | B8(L, a + 1); }
static inline uint32_t U32(const uint8_t* L, uint32_t a) { return B8(L, a) << 24 | B8(L, a + 1) << 16 | B8(L, a + 2) << 8 | B8(L, a + 3); }
static inline void SQ4(uint8_t* L, uint32_t a, const uint32_t w[4])
{
    uint8_t* p = L + (a & 0x3FFF0u);
    for (int k = 0; k < 4; k++) { p[4 * k] = (uint8_t)(w[k] >> 24); p[4 * k + 1] = (uint8_t)(w[k] >> 16); p[4 * k + 2] = (uint8_t)(w[k] >> 8); p[4 * k + 3] = (uint8_t)w[k]; }
}
static inline void SW(uint8_t* L, uint32_t a, uint32_t w)
{
    uint8_t* p = L + (a & 0x3FFFCu);
    p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16); p[2] = (uint8_t)(w >> 8); p[3] = (uint8_t)w;
}
/* the 128 bits of the LS bit string starting at bit address c (MSB first) */
static inline u128i bits128(const uint8_t* L, uint32_t c)
{
    const uint32_t a = c >> 3, sh = c & 7u;
    u128i hi = 0;
    uint32_t b16;
    if (a + 17u <= SPU_LS_SIZE) {
        uint64_t x, y; memcpy(&x, L + a, 8); memcpy(&y, L + a + 8, 8);
        hi = (u128i)__builtin_bswap64(x) << 64 | __builtin_bswap64(y);
        b16 = L[a + 16];
    } else {
        for (uint32_t k = 0; k < 16; k++) hi = hi << 8 | B8(L, a + k);
        b16 = B8(L, a + 16);
    }
    return sh ? (hi << sh) | (u128i)(b16 >> (8u - sh)) : hi;
}
static inline uint32_t top32(u128i w, uint32_t sh) { return (uint32_t)((w << sh) >> 96); }
/* u16 number j of the 8-byte index group at base, rotqby semantics (wraps inside the quad) */
static inline uint32_t u16q(const uint8_t* L, uint32_t base, uint32_t j)
{
    const uint32_t q = base & ~15u, o = (base + 2u * j) & 15u;
    return B8(L, q + o) << 8 | B8(L, q + ((o + 1u) & 15u));
}
static inline int popc128(u128i x) { return __builtin_popcountll((uint64_t)x) + __builtin_popcountll((uint64_t)(x >> 64)); }
static inline int ctz128(u128i x) { const uint64_t lo = (uint64_t)x; return lo ? __builtin_ctzll(lo) : 64 + __builtin_ctzll((uint64_t)(x >> 64)); }
static inline int clz128(u128i x) { const uint64_t hi = (uint64_t)(x >> 64); return hi ? __builtin_clzll(hi) : 64 + __builtin_clzll((uint64_t)x); }

/* ---- shared pieces (clipref.py), vectorised: lane j = track j of a group of 4 ----
 * Every float op is the engine's exact SPU helper; X* below take a constant `spec`: 1 = the speculative form
 * (one range verdict for the whole group, spu_helpers.h), 0 = the per-op exact form (the fallback when the
 * verdict fails). In the speculative pass only, lanes whose values are discarded or multiplied by +0 get a
 * harmless input (marked SANITISE): the near-identical rotations of a slerp (lin lanes never use acos/sin),
 * the zero / denormal s of the w reconstruction (w = (..) * s = +0 whatever the rsqrt estimate was). */
#define XFM(a, b)      (spec ? spu_fm_spec((a), (b), acc) : spu_fm((a), (b)))
#define XFA(a, b)      (spec ? spu_fa_spec((a), (b), acc) : spu_fa((a), (b)))
#define XFS(a, b)      (spec ? spu_fs_spec((a), (b), acc) : spu_fs((a), (b)))
#define XFMA(a, b, c)  (spec ? spu_fma_spec((a), (b), (c), acc) : spu_fma((a), (b), (c)))
#define XFNMS(a, b, c) (spec ? spu_fnms_spec((a), (b), (c), acc) : spu_fnms((a), (b), (c)))
static inline u128 V4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
static inline u128 VA(const uint32_t x[4]) { return V4(x[0], x[1], x[2], x[3]); }
static inline u128 VEQ0(u128 x) { u128 m; for (int i = 0; i < 4; i++) m._u32[i] = x._u32[i] == 0 ? 0xFFFFFFFFu : 0u; return m; }
static inline u128 VEXP0(u128 x) { u128 m; for (int i = 0; i < 4; i++) m._u32[i] = (x._u32[i] & 0x7F800000u) == 0 ? 0xFFFFFFFFu : 0u; return m; }
#define ONEV S(ONE)

static inline __attribute__((always_inline)) u128 v_rnr(const int spec, spu_spec_acc* acc, u128 x)
{
    const u128 r = spu_fi(x, spu_frest(x));
    return XFMA(XFNMS(x, r, ONEV), r, r);
}
static inline __attribute__((always_inline)) u128 v_wfrom(const int spec, spu_spec_acc* acc, u128 a, u128 b, u128 c, int clamp)
{
    u128 s = XFNMS(c, c, XFNMS(b, b, XFNMS(a, a, ONEV)));
    if (clamp) s = spu_selb(s, S(0), spu_fcgt_lean(S(0), s));
    const u128 se = spec ? spu_selb(s, ONEV, VEXP0(s)) : s;            /* SANITISE: s = 0 -> w = +0 anyway */
    const u128 y = spu_fi(se, spu_frsqest(se)), h = XFM(s, y), y2 = XFM(y, S(HALF));
    return XFM(XFMA(y2, XFNMS(h, y, ONEV), y), s);
}
/* reorder (a,b,c,w) by each lane's idx (q(0x1E300 + 16*idx)): idx 0 (w,a,b,c) 1 (a,w,b,c) 2 (a,b,w,c) 3 (a,b,c,w) */
static inline void v_reorder(u128 a, u128 b, u128 c, u128 w, u128 idx, u128 out[4])
{
    u128 i0, i1, i2;
    for (int j = 0; j < 4; j++) {
        const uint32_t x = idx._u32[j] & 3u;
        i0._u32[j] = x == 0 ? ~0u : 0u; i1._u32[j] = x == 1 ? ~0u : 0u; i2._u32[j] = x == 2 ? ~0u : 0u;
    }
    out[0] = spu_selb(a, w, i0);
    out[1] = spu_selb(spu_selb(b, w, i1), a, i0);
    out[2] = spu_selb(spu_selb(c, w, i2), b, spu_or(i0, i1));
    out[3] = spu_selb(w, c, spu_or(spu_or(i0, i1), i2));
}
/* 48-bit smallest-three quaternions of 4 lanes -> out[k] = component k across the lanes */
static inline __attribute__((always_inline)) void v_deq48(const int spec, spu_spec_acc* acc, const uint32_t h0[4], const uint32_t w1[4], u128 out[4])
{
    const u128 b15 = V4((w1[0] >> 17) & 0x7FFFu, (w1[1] >> 17) & 0x7FFFu, (w1[2] >> 17) & 0x7FFFu, (w1[3] >> 17) & 0x7FFFu);
    const u128 c15 = V4((w1[0] >> 2) & 0x7FFFu, (w1[1] >> 2) & 0x7FFFu, (w1[2] >> 2) & 0x7FFFu, (w1[3] >> 2) & 0x7FFFu);
    const u128 a = XFMA(spu_cuflt(VA(h0), 140), S(SQ2), S(NSQ2H));
    const u128 b = XFMA(spu_cuflt(b15, 140), S(SQ2), S(NSQ2H));
    const u128 c = XFMA(spu_cuflt(c15, 140), S(SQ2), S(NSQ2H));
    v_reorder(a, b, c, v_wfrom(spec, acc, a, b, c, 0), VA(w1), out);
}
static inline void read6(const uint8_t* L, uint32_t p, uint32_t* h0, uint32_t* w1)
{
    *h0 = B8(L, p) << 8 | B8(L, p + 1);
    *w1 = B8(L, p + 2) << 24 | B8(L, p + 3) << 16 | B8(L, p + 4) << 8 | B8(L, p + 5);
}
typedef struct { uint32_t s, e, m; } Fld;
static inline void desc_fields(uint32_t D, Fld f[3])
{
    f[0].s = (D >> 31) & 1u; f[0].e = (D >> 27) & 15u; f[0].m = (D >> 22) & 31u;
    f[1].s = (D >> 21) & 1u; f[1].e = (D >> 17) & 15u; f[1].m = (D >> 12) & 31u;
    f[2].s = (D >> 11) & 1u; f[2].e = (D >> 7) & 15u;  f[2].m = (D >> 2) & 31u;
}
static inline uint32_t rot32(uint32_t x, uint32_t n) { n &= 31u; return n ? (x << n | x >> (32u - n)) : x; }
static inline uint32_t kmask(uint32_t k) { return k ? 0xFFFFFFFFu >> (32u - k) : 0u; }
static inline uint32_t shl32(uint32_t x, uint32_t n) { n &= 63u; return n < 32u ? x << n : 0u; }
static inline uint32_t sra32(uint32_t x, uint32_t n) { n &= 63u; if (n > 31u) n = 31u; return (uint32_t)((int32_t)x >> n); }
/* the variable-width field codec (spec 3.3): the integer half per lane, the float half (fixed point) per vector */
typedef struct { uint32_t isf[4], fbits[4], iv[4], mxi[4]; } Dec;
static inline void dec_int(Dec* d, int j, uint32_t w32, uint32_t s, uint32_t e, uint32_t m)
{
    uint32_t x = rot32(w32, s); const uint32_t sign = x & kmask(s);
    x = rot32(x, e); const uint32_t E = x & kmask(e);
    x = rot32(x, m); const uint32_t Mt = x & kmask(m);
    if (e) {           /* mini float: plain bit assembly */
        d->isf[j] = ~0u; d->fbits[j] = ((E + 128u - shl32(1u, e - 1u)) << 23) | shl32(Mt, (23u - m) & 63u) | (sign << 31);
        d->iv[j] = 0; d->mxi[j] = 1;
    } else {           /* fixed point: csflt(Mt with the sign as the two's-complement top bit) * 1/(2^m - 1) */
        const uint32_t sh = (31u - m) & 63u;
        d->isf[j] = 0; d->fbits[j] = 0;
        d->iv[j] = Mt | sra32(sign << 31, sh);
        d->mxi[j] = sh < 32u ? 0x7FFFFFFFu >> sh : 0u;
    }
}
static inline __attribute__((always_inline)) u128 dec_float(const int spec, spu_spec_acc* acc, const Dec* d)
{
    const u128 mx = spu_cuflt(VA(d->mxi), 155), mx0 = VEQ0(mx);
    const u128 rc = spu_selb(v_rnr(spec, acc, spu_selb(mx, ONEV, mx0)), S(0), mx0);   /* mx == 0 -> rc = 0 */
    return spu_selb(XFM(spu_csflt(VA(d->iv), 155), rc), VA(d->fbits), VA(d->isf));
}
typedef struct { int Kb, Kt, pf, nf; } Keys;
static inline Keys key_frames(u128i W, u128i mN, u128i mF)
{
    Keys k;
    k.Kt = popc128(W & mN); k.Kb = popc128(W & mF);
    const u128i lo = W & mF;
    const int last = lo ? 127 - ctz128(lo) : -1;
    const u128i hi = (W & mN & ~mF) | ~mN;
    const int first = hi ? clz128(hi) : 128;
    k.pf = last + 1; k.nf = first + 1;
    return k;
}
static inline __attribute__((always_inline)) void v_interp(const int spec, spu_spec_acc* acc, u128 frac, const uint32_t dtA[4], const uint32_t dtB[4], u128* t, u128* omt)
{
    const u128 fA = spu_cuflt(VA(dtA), 155), fB = spu_cuflt(VA(dtB), 155);
    const u128 span = XFA(fA, fB);
    *t = XFM(XFA(frac, fA), v_rnr(spec, acc, span));
    *omt = XFS(ONEV, *t);
}
static inline __attribute__((always_inline)) u128 v_sin(const int spec, spu_spec_acc* acc, u128 x)
{
    const u128 x2 = XFM(x, x);
    return XFM(XFMA(XFMA(XFMA(XFMA(S(S4), x2, S(S3)), x2, S(S2)), x2, S(S1)), x2, ONEV), x);
}
static inline __attribute__((always_inline)) void v_slerp(const int spec, spu_spec_acc* acc, const u128 A[4], const u128 Bq[4], u128 t, u128 omt, u128 out[4])
{
    const u128 d = XFMA(A[3], Bq[3], XFMA(A[2], Bq[2], XFMA(A[1], Bq[1], XFM(A[0], Bq[0]))));
    const u128 sg = spu_selb(ONEV, S(MONE), spu_fcgt_lean(S(0), d));
    const u128 ad = XFM(d, sg);
    const u128 lin = spu_fcgt_lean(ad, S(LIN));
    const u128 adt = spec ? spu_selb(ad, S(HALF), lin) : ad;                /* SANITISE: lin lanes take (omt, t) */
    const u128 p = XFNMS(adt, XFNMS(adt, XFNMS(adt, XFM(adt, S(A3)), S(A2)), S(A1)), S(A0));
    const u128 e = XFS(ONEV, adt);
    const u128 y = spu_fi(e, spu_frsqest(e));
    const u128 th = XFM(p, XFNMS(y, adt, y));
    const u128 sth = v_sin(spec, acc, th), sa = v_sin(spec, acc, XFM(omt, th)), sb = v_sin(spec, acc, XFM(t, th));
    const u128 ri = spu_fi(sth, spu_frest(sth));
    const u128 kA = spu_selb(XFM(sa, ri), omt, lin), kB = spu_selb(XFM(sb, ri), t, lin);
    for (int k = 0; k < 4; k++) out[k] = XFMA(XFM(Bq[k], sg), kB, XFM(A[k], kA));
}
static inline __attribute__((always_inline)) u128 v_lerp(const int spec, spu_spec_acc* acc, u128 a, u128 b, u128 t) { return XFNMS(a, t, XFMA(b, t, a)); }
/* component vectors (k across lanes) -> lane j's quad */
static inline void lanes_out(const u128 v[4], uint32_t out[4][4])
{
    for (int j = 0; j < 4; j++) for (int k = 0; k < 4; k++) out[j][k] = v[k]._u32[j];
}
static unsigned long long s_fail;
#define RUN2(call) do { spu_spec_acc av_ = SPU_SPEC_INIT(); { const int spec = 1; spu_spec_acc* acc = &av_; (void)spec; call; } \
    if (!SPU_SPEC_OK(av_)) { __atomic_add_fetch(&s_fail, 1, __ATOMIC_RELAXED); const int spec = 0; spu_spec_acc dummy_ = SPU_SPEC_INIT(); spu_spec_acc* acc = &dummy_; (void)spec; (void)acc; call; } } while (0)

/* ---- the leaves ---- */
static inline __attribute__((always_inline)) void g1A570(const int spec, spu_spec_acc* acc, const uint32_t h0[8], const uint32_t w1[8], uint32_t q[8][4])
{
    for (int half = 0; half < 2; half++) {
        u128 o[4]; v_deq48(spec, acc, h0 + 4 * half, w1 + 4 * half, o);
        uint32_t r[4][4]; lanes_out(o, r);
        memcpy(q[4 * half], r, sizeof r);
    }
}
static void c_1A570(uint8_t* L, uint32_t pose, uint32_t data, uint32_t n, uint32_t idx)
{
    static const int order[8] = {3, 6, 1, 7, 5, 0, 4, 2};
    data &= ~15u; idx &= ~15u;
    for (uint32_t g = 0; g < ((n + 7u) >> 3); g++) {
        uint32_t h0[8], w1[8], q[8][4];
        for (uint32_t k = 0; k < 8; k++) read6(L, data + 6u * (8u * g + k), &h0[k], &w1[k]);
        RUN2(g1A570(spec, acc, h0, w1, q));
        for (int kk = 0; kk < 8; kk++) {
            const uint32_t i = 8u * g + (uint32_t)order[kk];
            SQ4(L, pose + 48u * U16(L, idx + 2u * i), q[order[kk]]);
        }
    }
}
typedef struct { u128i mN, mF; uint32_t f, frac, n; } Com;
static inline __attribute__((always_inline)) void g19A20(const int spec, spu_spec_acc* acc, u128 frac, const uint32_t dtA[4], const uint32_t dtB[4],
                                                         const uint32_t ha[4], const uint32_t wa[4], const uint32_t hb[4], const uint32_t wb[4], uint32_t res[4][4])
{
    u128 t, omt, qa[4], qb[4], o[4];
    v_interp(spec, acc, frac, dtA, dtB, &t, &omt);
    v_deq48(spec, acc, ha, wa, qa);
    v_deq48(spec, acc, hb, wb, qb);
    v_slerp(spec, acc, qa, qb, t, omt, o);
    lanes_out(o, res);
}
static void c_19A20(uint8_t* L, const Com* c, const uint32_t cur0[4], uint32_t kbase, const uint32_t st0[4], const uint32_t en0[4],
                    uint32_t n, uint32_t pose, uint32_t idx)
{
    uint32_t cur[4], st[4], en[4];
    memcpy(cur, cur0, 16); memcpy(st, st0, 16); memcpy(en, en0, 16);
    const u128 frac = S(c->frac);
    for (uint32_t g = 0; g < ((n + 3u) >> 2); g++) {
        uint32_t res[4][4], P = 0, dtA[4], dtB[4], ha[4], wa[4], hb[4], wb[4];
        for (int j = 0; j < 4; j++) {
            const Keys k = key_frames(bits128(L, cur[j]), c->mN, c->mF);
            const uint32_t nxt = kbase + 6u * (P + (uint32_t)k.Kb);
            P += (uint32_t)k.Kt;
            const uint32_t pB = k.Kb == k.Kt ? en[j] : nxt;
            const uint32_t pA = k.Kb > 0 ? nxt - 6u : st[j];
            dtA[j] = c->f - (uint32_t)k.pf; dtB[j] = (uint32_t)k.nf - c->f;
            read6(L, pA, &ha[j], &wa[j]); read6(L, pB, &hb[j], &wb[j]);
        }
        RUN2(g19A20(spec, acc, frac, dtA, dtB, ha, wa, hb, wb, res));
        kbase += 6u * P;
        static const int order[4] = {3, 0, 2, 1};
        for (int kk = 0; kk < 4; kk++) SQ4(L, pose + 48u * u16q(L, idx, (uint32_t)order[kk]), res[order[kk]]);
        idx += 8u;
        for (int j = 0; j < 4; j++) { cur[j] += 4u * c->n; st[j] += 24u; en[j] += 24u; }
    }
}
static inline __attribute__((always_inline)) void g1C510(const int spec, spu_spec_acc* acc, const Dec* da, const Dec* db, const Dec* dc, u128 idx, uint32_t res[4][4])
{
    u128 o[4];
    v_reorder(dec_float(spec, acc, da), dec_float(spec, acc, db), dec_float(spec, acc, dc), ONEV, idx, o);
    lanes_out(o, res);
}
static void c_1C510(uint8_t* L, uint32_t data, uint32_t n, uint32_t pose, uint32_t idx, uint32_t dp)
{
    if (n == 0) return;
    const uint32_t D = U32(L, dp);
    Fld F[3]; desc_fields(D, F);
    const uint32_t w0 = F[0].s + F[0].e + F[0].m, w1 = F[1].s + F[1].e + F[1].m, w2 = F[2].s + F[2].e + F[2].m, nb = w0 + w1 + w2;
    const uint32_t bit0 = data << 3;
    for (uint32_t g = 0; g < ((n + 3u) >> 2); g++) {
        Dec da, db, dc; uint32_t res[4][4];
        for (uint32_t j = 0; j < 4; j++) {
            const u128i W = bits128(L, bit0 + (4u * g + j) * nb);
            dec_int(&da, (int)j, top32(W, 0), F[0].s, F[0].e, F[0].m);
            dec_int(&db, (int)j, top32(W, w0), F[1].s, F[1].e, F[1].m);
            dec_int(&dc, (int)j, top32(W, w0 + w1), F[2].s, F[2].e, F[2].m);
        }
        RUN2(g1C510(spec, acc, &da, &db, &dc, S(D), res));
        for (uint32_t j = 0; j < 4; j++) SQ4(L, pose + 48u * u16q(L, idx, j), res[j]);
        idx += 8u;
    }
}
static inline __attribute__((always_inline)) void g1B5F0(const int spec, spu_spec_acc* acc, u128 frac, const uint32_t dtA[4], const uint32_t dtB[4],
                                                         const Dec a[3], const Dec b[3], u128 idx, uint32_t res[4][4])
{
    u128 t, omt, A[4], Bv[4], o[4];
    v_interp(spec, acc, frac, dtA, dtB, &t, &omt);
    const u128 a0 = dec_float(spec, acc, &a[0]), a1 = dec_float(spec, acc, &a[1]), a2 = dec_float(spec, acc, &a[2]);
    const u128 b0 = dec_float(spec, acc, &b[0]), b1 = dec_float(spec, acc, &b[1]), b2 = dec_float(spec, acc, &b[2]);
    v_reorder(a0, a1, a2, v_wfrom(spec, acc, a0, a1, a2, 1), idx, A);       /* key A: clamped */
    v_reorder(b0, b1, b2, v_wfrom(spec, acc, b0, b1, b2, 0), idx, Bv);      /* key B: not */
    for (int k = 0; k < 3; k++) o[k] = v_lerp(spec, acc, A[k], Bv[k], t);
    o[3] = ONEV;
    lanes_out(o, res);
}
static void c_1B5F0(uint8_t* L, const Com* c, const uint32_t cur0[4], uint32_t kbyte, uint32_t sbyte, uint32_t ebyte,
                    uint32_t n, uint32_t pose, uint32_t idx, uint32_t dp)
{
    if (n == 0) return;
    uint32_t cur[4]; memcpy(cur, cur0, 16);
    uint32_t kb = kbyte << 3, sb = sbyte << 3, eb = ebyte << 3;
    const u128 frac = S(c->frac);
    for (uint32_t g = 0; g < ((n + 3u) >> 2); g++) {
        uint32_t res[4][4], P = 0, Wp = 0, dtA[4], dtB[4], Dv[4];
        Dec a[3], b[3];
        for (uint32_t j = 0; j < 4; j++) {
            const uint32_t D = U32(L, dp + 4u * j);
            Fld F[3]; desc_fields(D, F);
            const uint32_t wd0 = F[0].s + F[0].e + F[0].m, wd1 = F[1].s + F[1].e + F[1].m, wd2 = F[2].s + F[2].e + F[2].m;
            const uint32_t w = wd0 + wd1 + wd2;
            const Keys k = key_frames(bits128(L, cur[j]), c->mN, c->mF);
            const uint32_t nxt = kb + (uint32_t)((int32_t)(int16_t)k.Kb * (int32_t)(int16_t)w) + P;
            const uint32_t pA = k.Kb > 0 ? nxt - w : sb + Wp;
            const uint32_t pB = k.Kb == k.Kt ? eb + Wp : nxt;
            P += (uint32_t)((int32_t)(int16_t)k.Kt * (int32_t)(int16_t)w); Wp += w;
            dtA[j] = c->f - (uint32_t)k.pf; dtB[j] = (uint32_t)k.nf - c->f; Dv[j] = D;
            const u128i WA = bits128(L, pA), WB = bits128(L, pB);
            dec_int(&a[0], (int)j, top32(WA, 0), F[0].s, F[0].e, F[0].m);
            dec_int(&a[1], (int)j, top32(WA, wd0), F[1].s, F[1].e, F[1].m);
            dec_int(&a[2], (int)j, top32(WA, wd0 + wd1), F[2].s, F[2].e, F[2].m);
            dec_int(&b[0], (int)j, top32(WB, 0), F[0].s, F[0].e, F[0].m);
            dec_int(&b[1], (int)j, top32(WB, wd0), F[1].s, F[1].e, F[1].m);
            dec_int(&b[2], (int)j, top32(WB, wd0 + wd1), F[2].s, F[2].e, F[2].m);
        }
        RUN2(g1B5F0(spec, acc, frac, dtA, dtB, a, b, VA(Dv), res));
        static const int order[4] = {0, 2, 1, 3};
        for (int kk = 0; kk < 4; kk++) SQ4(L, pose + 48u * u16q(L, idx, (uint32_t)order[kk]), res[order[kk]]);
        idx += 8u; dp += 16u;
        kb += P; sb += Wp; eb += Wp;
        for (int j = 0; j < 4; j++) cur[j] += 4u * c->n;
    }
}
static inline __attribute__((always_inline)) void g1D4D0(const int spec, spu_spec_acc* acc, const Dec* d, uint32_t out[4])
{
    const u128 v = dec_float(spec, acc, d);
    for (int j = 0; j < 4; j++) out[j] = v._u32[j];
}
static void c_1D4D0(uint8_t* L, uint32_t data, uint32_t n, uint32_t out, uint32_t idx, uint32_t dp)
{
    if (n == 0) return;
    Fld F[3]; desc_fields(U32(L, dp), F);
    const uint32_t w = F[0].s + F[0].e + F[0].m, bit0 = data << 3;
    for (uint32_t g = 0; g < ((n + 3u) >> 2); g++) {
        Dec d; uint32_t r[4];
        for (uint32_t j = 0; j < 4; j++) dec_int(&d, (int)j, top32(bits128(L, bit0 + (4u * g + j) * w), 0), F[0].s, F[0].e, F[0].m);
        RUN2(g1D4D0(spec, acc, &d, r));
        for (uint32_t j = 0; j < 4; j++) SW(L, out + 4u * u16q(L, idx, j), r[j]);
        idx += 8u;
    }
}
static inline __attribute__((always_inline)) void g1CBB0(const int spec, spu_spec_acc* acc, u128 frac, const uint32_t dtA[4], const uint32_t dtB[4],
                                                         const Dec* a, const Dec* b, uint32_t out[4])
{
    u128 t, omt;
    v_interp(spec, acc, frac, dtA, dtB, &t, &omt);
    const u128 v = v_lerp(spec, acc, dec_float(spec, acc, a), dec_float(spec, acc, b), t);
    for (int j = 0; j < 4; j++) out[j] = v._u32[j];
}
static void c_1CBB0(uint8_t* L, const Com* c, const uint32_t cur0[4], uint32_t kbyte, uint32_t sbyte, uint32_t ebyte,
                    uint32_t n, uint32_t out, uint32_t idx, uint32_t dp)
{
    if (n == 0) return;
    uint32_t cur[4]; memcpy(cur, cur0, 16);
    uint32_t kb = kbyte << 3, sb = sbyte << 3, eb = ebyte << 3;
    const u128 frac = S(c->frac);
    for (uint32_t g = 0; g < ((n + 3u) >> 2); g++) {
        uint32_t res[4], P = 0, Wp = 0, dtA[4], dtB[4];
        Dec a, b;
        for (uint32_t j = 0; j < 4; j++) {
            Fld F[3]; desc_fields(U32(L, dp + 4u * j), F);
            const uint32_t w = F[0].s + F[0].e + F[0].m;
            const Keys k = key_frames(bits128(L, cur[j]), c->mN, c->mF);
            const uint32_t nxt = kb + (uint32_t)((int32_t)(int16_t)k.Kb * (int32_t)(int16_t)w) + P;
            const uint32_t pA = k.Kb > 0 ? nxt - w : sb + Wp;
            const uint32_t pB = k.Kb == k.Kt ? eb + Wp : nxt;
            P += (uint32_t)((int32_t)(int16_t)k.Kt * (int32_t)(int16_t)w); Wp += w;
            dtA[j] = c->f - (uint32_t)k.pf; dtB[j] = (uint32_t)k.nf - c->f;
            dec_int(&a, (int)j, top32(bits128(L, pA), 0), F[0].s, F[0].e, F[0].m);
            dec_int(&b, (int)j, top32(bits128(L, pB), 0), F[0].s, F[0].e, F[0].m);
        }
        RUN2(g1CBB0(spec, acc, frac, dtA, dtB, &a, &b, res));
        for (uint32_t j = 0; j < 4; j++) SW(L, out + 4u * u16q(L, idx, j), res[j]);
        idx += 8u; dp += 16u;
        kb += P; sb += Wp; eb += Wp;
        for (int j = 0; j < 4; j++) cur[j] += 4u * c->n;
    }
}
static inline u128i hmask128(uint32_t k) { return k == 0 ? 0 : (k >= 128 ? ALL128 : ALL128 << (128u - k)); }

/* ---- the sampler: 1 = done, 0 = declined (nothing written) ---- */
static int clip_core(uint8_t* L, const u128* gpr)
{
    const uint32_t pose = gpr[3]._u32[0], chan = gpr[4]._u32[0], H = gpr[5]._u32[0], C = gpr[6]._u32[0];
    const uint32_t n = gpr[7]._u32[0], f = gpr[8]._u32[0], frac = gpr[9]._u32[0], sp = gpr[1]._u32[0];
    if ((pose & 15u) || f > n || n > 128u || (H & 15u) || (C & 1u)) return 0;
    if (sp < 0x700u || sp + 0x20u > SPU_LS_SIZE || (sp & 15u)) return 0;
    const uint32_t nCR = U16(L, H + 0x16), nCT = U16(L, H + 0x18), nCS = U16(L, H + 0x1A), nCF = U16(L, H + 0x1C);
    const uint32_t nAR = U16(L, H + 0x1E), nAT = U16(L, H + 0x20), nAS = U16(L, H + 0x22), nAF = U16(L, H + 0x24);
    const uint32_t flags = U32(L, H + 0x24) & 0xFu;
    if ((flags & 1u) || !(flags & 2u) || !(flags & 4u) || !(flags & 8u)) return 0;
    if (nCR > 0x1000u || nCT > 0x1000u || nCS > 0x1000u || nCF > 0x1000u ||
        nAR > 0x1000u || nAT > 0x1000u || nAS > 0x1000u || nAF > 0x1000u) return 0;
#define SELFREL(a) (U32(L, (a)) ? (a) + U32(L, (a)) : 0u)
    const uint32_t cR = SELFREL(H + 0x40), cT = SELFREL(H + 0x44), cS = SELFREL(H + 0x48), cF = SELFREL(H + 0x4C);
    const uint32_t dsc = SELFREL(H + 0x50);
#undef SELFREL
    if ((cR & 15u)) return 0;                                   /* 1A570 reads 16-aligned quads (spec 8.3.9) */
    const uint32_t iCR = H + 0x60, iCT = iCR + 2u * ((nCR + 7u) & ~7u), iCS = iCT + 2u * ((nCT + 3u) & ~3u);
    const uint32_t iCF = iCS + 2u * ((nCS + 3u) & ~3u), iAR = iCF + 2u * ((nCF + 3u) & ~3u);
    const uint32_t iAT = iAR + 2u * ((nAR + 3u) & ~3u), iAS = iAT + 2u * ((nAT + 3u) & ~3u), iAF = iAS + 2u * ((nAS + 3u) & ~3u);
    uint32_t h[8];
    for (int k = 0; k < 8; k++) h[k] = U16(L, C + 2u * (uint32_t)k);
    const uint32_t sR = C + 16u, sT = sR + h[0], sS = sT + h[1], sF = sS + h[2], mask = sF + h[3];
    const uint32_t NA = nAR + nAT + nAS + nAF;
    const uint32_t kR = mask + ((n * NA + 7u) >> 3), kT = kR + h[4], kS = kT + h[5], kF = (kS + h[6] + 3u) & ~3u;
    const uint32_t e0 = (kF + h[7] + 15u) & ~15u;
    const uint32_t eR = e0 + 16u, eT = eR + U16(L, e0), eS = eT + U16(L, e0 + 2), eF = eS + U16(L, e0 + 4);
    (void)eF; (void)iAF;
    /* the bones / channels the decoders will store to must be inside the LS (the SPU would wrap) */
    uint32_t maxb = 0, maxc = 0;
    { const uint32_t lists[6][2] = {{iCR, (nCR + 7u) & ~7u}, {iCT, (nCT + 3u) & ~3u}, {iCS, (nCS + 3u) & ~3u},
                                   {iAR, (nAR + 3u) & ~3u}, {iAT, (nAT + 3u) & ~3u}, {iAS, (nAS + 3u) & ~3u}};
      for (int l = 0; l < 6; l++) for (uint32_t i = 0; i < lists[l][1]; i++) { const uint32_t v = U16(L, lists[l][0] + 2u * i); if (v > maxb) maxb = v; }
      const uint32_t fl[2][2] = {{iCF, (nCF + 3u) & ~3u}, {iAF, (nAF + 3u) & ~3u}};
      for (int l = 0; l < 2; l++) for (uint32_t i = 0; i < fl[l][1]; i++) { const uint32_t v = U16(L, fl[l][0] + 2u * i); if (v > maxc) maxc = v; } }
    if (pose + 48u * maxb + 48u > SPU_LS_SIZE || chan + 4u * maxc + 4u > SPU_LS_SIZE) return 0;
    Com c; c.mN = hmask128(n); c.mF = hmask128(f); c.f = f; c.frac = frac; c.n = n;
    const uint32_t nl = n & 0xFFFFu;
    uint32_t b = mask << 3, cuR[4], cuT[4], cuS[4], cuF[4];
    for (uint32_t k = 0; k < 4; k++) cuR[k] = b + nl * k;
    b += n * nAR; for (uint32_t k = 0; k < 4; k++) cuT[k] = b + nl * k;
    b += n * nAT; for (uint32_t k = 0; k < 4; k++) cuS[k] = b + nl * k;
    b += n * nAS; for (uint32_t k = 0; k < 4; k++) cuF[k] = b + nl * k;
    const uint32_t stR[4] = {sR, sR + 6u, sR + 12u, sR + 18u}, enR[4] = {eR, eR + 6u, eR + 12u, eR + 18u};
    c_1A570(L, pose, cR, nCR, iCR);
    c_19A20(L, &c, cuR, kR, stR, enR, nAR, pose, iAR);
    uint32_t d = dsc;
    c_1C510(L, cT, nCT, pose + 16u, iCT, d);
    c_1B5F0(L, &c, cuT, kT, sT, eT, nAT, pose + 16u, iAT, d + 4u);
    d = d + 4u * nAT + 4u;
    c_1C510(L, cS, nCS, pose + 32u, iCS, d);
    c_1B5F0(L, &c, cuS, kS, sS, eS, nAS, pose + 32u, iAS, d + 4u);
    d = d + 4u * nAS + 4u;
    c_1D4D0(L, cF, nCF, chan, iCF, d);
    c_1CBB0(L, &c, cuF, kF, sF, eF, nAF, chan, iAF, d + 4u);
    return 1;
}

/* ---- from natives/spu/job218_native.c ---- */
#define F_ONE  0x3F800000u
#define F_HALF 0x3F000000u
#define LSM(a) ((a) & SPU_LS_MASK)
#define CNT(v) ((void)0)
static const int s_spec = 1;
static inline u128 SPLW(uint32_t x) { return V4(x, x, x, x); }
static inline uint32_t R32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline int disjoint(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) { return a + an <= b || b + bn <= a; }
/* LS quads <-> SoA lanes with SSE: a big-endian quad byte-swapped per word (pshufb), then 4x4 transposes */
static inline __m128i BSWAP32(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
}
static inline u128 U(__m128i v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline __m128i M(u128 v) { __m128i r; memcpy(&r, &v, 16); return r; }
static inline void TRANSPOSE(__m128i* a, __m128i* b, __m128i* c, __m128i* d)
{
    __m128 x = _mm_castsi128_ps(*a), y = _mm_castsi128_ps(*b), z = _mm_castsi128_ps(*c), w = _mm_castsi128_ps(*d);
    _MM_TRANSPOSE4_PS(x, y, z, w);
    *a = _mm_castps_si128(x); *b = _mm_castps_si128(y); *c = _mm_castps_si128(z); *d = _mm_castps_si128(w);
}
/* the 3 quads (q, t, s) of bones i0..i0+3 at P -> v[0..11] (component k across the 4 bones) */
static inline void load_soa(const uint8_t* ls, uint32_t P, uint32_t i0, u128 v[12])
{
    for (int q = 0; q < 3; q++) {
        __m128i r[4];
        for (int j = 0; j < 4; j++) r[j] = BSWAP32(_mm_loadu_si128((const __m128i*)(const void*)(ls + LSM(P + 48u * (i0 + j) + 16u * q))));
        TRANSPOSE(&r[0], &r[1], &r[2], &r[3]);
        for (int k = 0; k < 4; k++) v[4 * q + k] = U(r[k]);
    }
}

#define F_TWO 0x40000000u
#define LSQ(a) ((a) & 0x3FFF0u)
static inline __m128i LDQ(const uint8_t* ls, uint32_t a) { return BSWAP32(_mm_loadu_si128((const __m128i*)(const void*)(ls + LSQ(a)))); }
static inline void STQ(uint8_t* ls, uint32_t a, __m128i v) { _mm_storeu_si128((__m128i*)(void*)(ls + LSQ(a)), BSWAP32(v)); }
static inline u128 SPL(u128 v, int i) { return SPLW(v._u32[i]); }
#define XFM(a, b)      (spec ? spu_fm_spec((a), (b), acc) : spu_fm((a), (b)))
#define XFA(a, b)      (spec ? spu_fa_spec((a), (b), acc) : spu_fa((a), (b)))
#define XFMA(a, b, c)  (spec ? spu_fma_spec((a), (b), (c), acc) : spu_fma((a), (b), (c)))
#define XFNMS(a, b, c) (spec ? spu_fnms_spec((a), (b), (c), acc) : spu_fnms((a), (b), (c)))

/* ---- 0x179C0: local -> model space of a (child, parent) pair list, 4 pairs (lanes) per group ---- */
static inline __attribute__((always_inline)) int fk_math(const int spec, const u128* Pq, const u128* Pt, const u128* Ps,
                                                         const u128* PLs_in, const u128* Cq, const u128* Ct, const u128* Cs,
                                                         u128 flag, u128* Oq, u128* Ot, u128* Os)
{
    spu_spec_acc av = SPU_SPEC_INIT(), *acc = &av;
    (void)acc;
    const u128 one = SPLW(F_ONE), two = SPLW(F_TWO), half = SPLW(F_HALF);
    /* (2026-12-10) no flagged lane (the usual group): F = 1.0 everywhere and x * 1.0 = x (the product is already
     * flushed), so the scale is Cs * Ps alone, without the four reciprocals */
    const int anyf = !_mm_testz_si128(M(flag), M(flag));
    for (int k = 0; k < 4 && !anyf; k++) Os[k] = XFM(Cs[k], Ps[k]);
    for (int k = 0; k < 4 && anyf; k++) {
        /* a lane without the flag takes F = 1.0 and never uses its 1/PLs: it gets 1.0 there (frest(0) would
         * leave the range for nothing); a flagged lane computes on its own PLs */
        const u128 PLs = spu_selb(one, PLs_in[k], flag);
        const u128 y = spu_fi(PLs, spu_frest(PLs));
        const u128 F = spu_selb(one, XFMA(XFNMS(PLs, y, one), y, y), flag);
        Os[k] = XFM(XFM(Cs[k], Ps[k]), F);
    }
    const u128 Sx = XFM(Ct[0], Ps[0]), Sy = XFM(Ct[1], Ps[1]), Sz = XFM(Ct[2], Ps[2]);
    const u128 px = Pq[0], py = Pq[1], pz = Pq[2], pw = Pq[3], cx = Cq[0], cy = Cq[1], cz = Cq[2], cw = Cq[3];
    const u128 tx = XFMA(pw, Sx, XFNMS(pz, Sy, XFM(py, Sz)));
    const u128 ty = XFMA(pw, Sy, XFNMS(px, Sz, XFM(pz, Sx)));
    const u128 tz = XFMA(pw, Sz, XFNMS(py, Sx, XFM(px, Sy)));
    const u128 ux = XFNMS(pz, ty, XFM(py, tz));
    const u128 uy = XFNMS(px, tz, XFM(pz, tx));
    const u128 uz = XFNMS(py, tx, XFM(px, ty));
    Ot[0] = XFA(XFMA(two, ux, Sx), Pt[0]);
    Ot[1] = XFA(XFMA(two, uy, Sy), Pt[1]);
    Ot[2] = XFA(XFMA(two, uz, Sz), Pt[2]);
    Ot[3] = XFA(one, Pt[3]);
    const u128 qx = XFNMS(pz, cy, XFMA(py, cz, XFMA(px, cw, XFM(pw, cx))));
    const u128 qy = XFMA(pz, cx, XFMA(py, cw, XFNMS(px, cz, XFM(pw, cy))));
    const u128 qz = XFMA(pz, cw, XFNMS(py, cx, XFMA(px, cy, XFM(pw, cz))));
    const u128 qw = XFNMS(pz, cz, XFNMS(py, cy, XFNMS(px, cx, XFM(pw, cw))));
    const u128 n2 = XFMA(qw, qw, XFMA(qz, qz, XFMA(qy, qy, XFM(qx, qx))));
    const u128 y0 = spu_fi(n2, spu_frsqest(n2));
    const u128 r = XFMA(XFM(y0, half), XFNMS(XFM(n2, y0), y0, one), y0);
    Oq[0] = XFM(qx, r); Oq[1] = XFM(qy, r); Oq[2] = XFM(qz, r); Oq[3] = XFM(qw, r);
    return spec ? SPU_SPEC_OK(av) : 1;
}
/* four quads at a[j] (+off) -> v[0..3] = component k across the lanes */
static inline void gather4(const uint8_t* ls, const uint32_t a[4], uint32_t off, u128 v[4])
{
    __m128i r0 = LDQ(ls, a[0] + off), r1 = LDQ(ls, a[1] + off), r2 = LDQ(ls, a[2] + off), r3 = LDQ(ls, a[3] + off);
    TRANSPOSE(&r0, &r1, &r2, &r3);
    v[0] = U(r0); v[1] = U(r1); v[2] = U(r2); v[3] = U(r3);
}
/* 1 = done; 0 = declined (nothing written) */
static int fk_core(uint8_t* ls, const u128* gpr, uint32_t OUT, uint32_t IN, uint32_t ID, uint32_t PL, uint32_t n, uint32_t sp)
{
    if (n % 4u || n > 0x4000u || (OUT | IN | ID | PL | sp) & 15u || sp < 0x200u || sp > SPU_LS_SIZE) return 0;
    const uint32_t groups = n >> 2;
    uint32_t maxidx = 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t p = R32(ls + LSM(PL + 4u * k)), child = p >> 16, par = p & 0x7FFFu;
        if (child > maxidx) maxidx = child;
        if (par <= 0x3FFFu && par > maxidx) maxidx = par;
    }
    const uint32_t span = 48u * (maxidx + 1u), pl_n = 16u * groups + 32u, rz = sp - 0x1F0u;
    if (OUT + span > SPU_LS_SIZE || IN + span > SPU_LS_SIZE || PL + pl_n > SPU_LS_SIZE || ID + 48u > SPU_LS_SIZE ||
        !disjoint(IN, span, OUT, span) || !disjoint(PL, pl_n, OUT, span) || !disjoint(ID, 48u, OUT, span) ||
        !disjoint(rz, 0x1F0u, OUT, span) || !disjoint(rz, 0x1F0u, IN, span) || !disjoint(rz, 0x1F0u, ID, 48u) ||
        !disjoint(rz, 0x1F0u, PL, pl_n))
        return 0;
    for (uint32_t g = 0; g < groups; g++) {
        uint32_t child[4], pa[4], pls[4], ca[4];
        int fm_[4];
        for (int j = 0; j < 4; j++) {
            const uint32_t p = R32(ls + LSM(PL + 16u * g + 4u * (uint32_t)j)), par = p & 0x7FFFu, root = par > 0x3FFFu;
            child[j] = p >> 16;
            pa[j] = root ? ID : OUT + 48u * par;
            pls[j] = (root ? ID : IN + 48u * par) + 32u;
            ca[j] = IN + 48u * child[j];
            fm_[j] = (p & 0x8000u) ? -1 : 0;     /* the flag: 1/PLs applies to this lane's scale */
        }
        const __m128i fl = _mm_setr_epi32(fm_[0], fm_[1], fm_[2], fm_[3]);
        u128 Pq[4], Pt[4], Ps[4], PLs[4], Cq[4], Ct[4], Cs[4], Oq[4], Ot[4], Os[4];
        gather4(ls, pa, 0, Pq); gather4(ls, pa, 16, Pt); gather4(ls, pa, 32, Ps); gather4(ls, pls, 0, PLs);
        gather4(ls, ca, 0, Cq); gather4(ls, ca, 16, Ct); gather4(ls, ca, 32, Cs);
        if (__builtin_expect(!s_spec || !fk_math(1, Pq, Pt, Ps, PLs, Cq, Ct, Cs, U(fl), Oq, Ot, Os), 0)) {
            CNT(s_fk_fail);
            fk_math(0, Pq, Pt, Ps, PLs, Cq, Ct, Cs, U(fl), Oq, Ot, Os);
        }
        __m128i q[4] = {M(Oq[0]), M(Oq[1]), M(Oq[2]), M(Oq[3])}, t[4] = {M(Ot[0]), M(Ot[1]), M(Ot[2]), M(Ot[3])},
                sc[4] = {M(Os[0]), M(Os[1]), M(Os[2]), M(Os[3])};
        TRANSPOSE(&q[0], &q[1], &q[2], &q[3]); TRANSPOSE(&t[0], &t[1], &t[2], &t[3]); TRANSPOSE(&sc[0], &sc[1], &sc[2], &sc[3]);
        for (int j = 0; j < 4; j++) {          /* lane order: a duplicate child keeps the last lane's record */
            const uint32_t o = OUT + 48u * child[j];
            STQ(ls, o, q[j]); STQ(ls, o + 16u, t[j]); STQ(ls, o + 32u, sc[j]);
        }
    }
    return 1;
}

/* ---- 0x17780: model pose -> 3x4 matrices, 4 bones (lanes) per group, ceil(n/4)*4 written ---- */
static inline __attribute__((always_inline)) int mat_math(const int spec, const u128* q, const u128* t, const u128* s, u128 R[3][4])
{
    spu_spec_acc av = SPU_SPEC_INIT(), *acc = &av;
    (void)acc;
    const u128 two = SPLW(F_TWO), half = SPLW(F_HALF), x = q[0], y = q[1], z = q[2], w = q[3];
    const u128 sx2 = XFM(s[0], two), sy2 = XFM(s[1], two), sz2 = XFM(s[2], two);
    const u128 hx = XFNMS(x, x, half), hy = XFNMS(y, y, half);
    const u128 xy = XFM(x, y), xz = XFM(x, z), yz = XFM(y, z);
    R[0][0] = XFM(XFNMS(z, z, hy), sx2); R[0][1] = XFM(XFNMS(w, z, xy), sy2); R[0][2] = XFM(XFMA(w, y, xz), sz2); R[0][3] = t[0];
    R[1][0] = XFM(XFMA(w, z, xy), sx2);  R[1][1] = XFM(XFNMS(z, z, hx), sy2); R[1][2] = XFM(XFNMS(w, x, yz), sz2); R[1][3] = t[1];
    R[2][0] = XFM(XFNMS(w, y, xz), sx2); R[2][1] = XFM(XFMA(w, x, yz), sy2);  R[2][2] = XFM(XFNMS(y, y, hx), sz2); R[2][3] = t[2];
    return spec ? SPU_SPEC_OK(av) : 1;
}
static int mat_core(uint8_t* ls, uint32_t OUT, uint32_t POSE, uint32_t n)
{
    if (n == 0) return 1;
    const uint32_t groups = (n + 3u) >> 2, on = 192u * groups, in_n = 192u * (groups + 1u);
    if (n > 4096u || (OUT | POSE) & 15u || OUT + on > SPU_LS_SIZE || POSE + in_n > SPU_LS_SIZE ||
        !(OUT == POSE || disjoint(OUT, on, POSE, in_n)))
        return 0;
    for (uint32_t g = 0; g < groups; g++) {
        u128 v[12], R[3][4];
        load_soa(ls, POSE, 4u * g, v);
        if (__builtin_expect(!s_spec || !mat_math(1, v, v + 4, v + 8, R), 0)) { CNT(s_mat_fail); mat_math(0, v, v + 4, v + 8, R); }
        for (int r = 0; r < 3; r++) {
            __m128i a = M(R[r][0]), b = M(R[r][1]), c = M(R[r][2]), d = M(R[r][3]);
            TRANSPOSE(&a, &b, &c, &d);
            const __m128i rows[4] = {a, b, c, d};
            for (int j = 0; j < 4; j++) STQ(ls, OUT + 48u * (4u * g + (uint32_t)j) + 16u * (uint32_t)r, rows[j]);
        }
    }
    return 1;
}

/* ---- 0x18B80: OUT_i = A_i x [B_i; 0 0 0 1], n matrices (lanes = columns), OUT == B allowed ---- */
static inline __attribute__((always_inline)) int skin_math(const int spec, const u128* A, const u128* B, u128 K, u128* O)
{
    spu_spec_acc av = SPU_SPEC_INIT(), *acc = &av;
    (void)acc;
    for (int r = 0; r < 3; r++)
        O[r] = XFMA(K, SPL(A[r], 3), XFMA(B[2], SPL(A[r], 2), XFMA(B[1], SPL(A[r], 1), XFM(B[0], SPL(A[r], 0)))));
    return spec ? SPU_SPEC_OK(av) : 1;
}
static int skin_core(uint8_t* ls, uint32_t OUT, uint32_t A, uint32_t B, uint32_t n)
{
    if (n == 0) return 1;
    const uint32_t on = 48u * n, in_n = 48u * (n + 1u);
    if (n > 4096u || (OUT | A | B) & 15u || OUT + on > SPU_LS_SIZE || A + in_n > SPU_LS_SIZE || B + in_n > SPU_LS_SIZE ||
        !disjoint(OUT, on, A, in_n) || !(OUT == B || disjoint(OUT, on, B, in_n)))
        return 0;
    const u128 K = V4(0, 0, 0, F_ONE);                 /* the constant 0 0 0 1 (LS 0x1E250 in the SPU job) */
    for (uint32_t i = 0; i < n; i++) {
        u128 a[3], b[3], o[3];
        for (int r = 0; r < 3; r++) { a[r] = U(LDQ(ls, A + 48u * i + 16u * (uint32_t)r)); b[r] = U(LDQ(ls, B + 48u * i + 16u * (uint32_t)r)); }
        if (__builtin_expect(!s_spec || !skin_math(1, a, b, K, o), 0)) { CNT(s_skin_fail); skin_math(0, a, b, K, o); }
        for (int r = 0; r < 3; r++) STQ(ls, OUT + 48u * i + 16u * (uint32_t)r, M(o[r]));
    }
    return 1;
}

/* ---- 0x5814 (fragment, continues at 0x5928): in place, M = W x [M; X] per 3x4 matrix, do-while ---- */
static inline __attribute__((always_inline)) int root_math(const int spec, const u128* R, u128 X, const u128* Mm, u128* O)
{
    spu_spec_acc av = SPU_SPEC_INIT(), *acc = &av;
    (void)acc;
    for (int i = 0; i < 3; i++)
        O[i] = XFMA(SPL(R[3], i), X, XFMA(SPL(R[2], i), Mm[2], XFMA(SPL(R[1], i), Mm[1], XFM(SPL(R[0], i), Mm[0]))));
    return spec ? SPU_SPEC_OK(av) : 1;
}
static int root_core(uint8_t* ls, uint32_t a, uint32_t end, const u128 R[4], u128 X)
{
    if ((a & 15u) || !(end > a) || end > SPU_LS_SIZE || (end - a) > 48u * 4096u) return 0;
    do {
        u128 Mm[3], O[3];
        for (int r = 0; r < 3; r++) Mm[r] = U(LDQ(ls, a + 16u * (uint32_t)r));
        if (__builtin_expect(!s_spec || !root_math(1, R, X, Mm, O), 0)) { CNT(s_root_fail); root_math(0, R, X, Mm, O); }
        for (int r = 0; r < 3; r++) STQ(ls, a + 16u * (uint32_t)r, M(O[r]));
        a += 48u;
    } while (end > a);
    return 1;
}

#endif
