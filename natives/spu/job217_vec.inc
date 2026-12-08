/* inFAMOUS 2: image 217's arc functions 0x6740 and 0x46D0 written out as plain C (included by job217_lift_native.c,
 * one TU). Game-derived: natives/spu of the port, never the engine. (j217-vec, 2026-12-08, GitHub #15)
 *
 * The lift (and job217_lift_gen.inc) runs every SPU operation of these functions: values kept "scalar in a vector"
 * (splats and word inserts through shufb), every local-store access byte-swapped, the reciprocals and square roots
 * as estimate + Newton step, the random-number generator 0x9A78 and the half-float helpers as calls. Here the same
 * computation in C on host floats: the same formulas in the same order, lane for lane where the SPU computes four
 * lanes that are kept (the quads stored whole), IEEE division / square root for the estimate chains, the random
 * numbers exactly (the same LCG + 32-entry shuffle table, the same draws in the same order), so the arcs keep their
 * shapes. Not bit-exact (the maintainer's rule of 2026-11-27: the same visible output, not the same bytes): floats
 * differ in the last bits, a byte colour or a half float rarely by one step.
 *
 *   0x6740  an arc's segment vectors: count = item[0x63], each a random direction kept inside a cone around the
 *           arc's axis and around the previous segment (0x4078 twice), a random length; then the item's phase half
 *           float at +0x4A advanced and wrapped.
 *   0x46D0  an arc's ribbon vertices (28 bytes each: position, half width, the frame vector as 3 halfs, a v
 *           coordinate half, RGBA bytes): the fade / size terms, the optional lighting-grid (0x9310) and depth
 *           (0x9478) fades, the path (straight, or a Hermite curve with a parallel-transported frame), jitter, the
 *           "child" items placed at the vertices, the colour (fixed or a gradient), the bounding box and its
 *           4-plane cull (the return value).
 *
 * Effects a caller can see, as in the lift: the local store (the output buffers, the item / emitter fields written,
 * the random generator state 0x9E50 / 0x9F60 / 0x9F70 / 0x9F80..0x9FFF) and r3. Not written: the SPU stack below
 * r1 (the lifted functions' register saves and spills: dead after they return). r2, r4..r79 are volatile (ABI). */

#define JV_INL static inline __attribute__((always_inline))

/* ---- local store (big-endian words), the context's own array ---- */
JV_INL uint8_t* jv_ls(spu_context* ctx) { return SPU_LS_BASE(ctx); }
JV_INL uint32_t jv_lw(const uint8_t* L, uint32_t a) { uint32_t v; memcpy(&v, L + (a & SPU_LS_MASK), 4); return __builtin_bswap32(v); }
JV_INL void jv_sw(uint8_t* L, uint32_t a, uint32_t w) { w = __builtin_bswap32(w); memcpy(L + (a & SPU_LS_MASK), &w, 4); }
JV_INL float jv_lf(const uint8_t* L, uint32_t a) { uint32_t w = jv_lw(L, a); float f; memcpy(&f, &w, 4); return f; }
JV_INL void jv_sf(uint8_t* L, uint32_t a, float f) { uint32_t w; memcpy(&w, &f, 4); jv_sw(L, a, w); }
JV_INL uint8_t jv_lb(const uint8_t* L, uint32_t a) { return L[a & SPU_LS_MASK]; }
JV_INL void jv_sb(uint8_t* L, uint32_t a, uint8_t b) { L[a & SPU_LS_MASK] = b; }
JV_INL uint32_t jv_lh(const uint8_t* L, uint32_t a) { a &= SPU_LS_MASK; return ((uint32_t)L[a] << 8) | L[(a + 1) & SPU_LS_MASK]; }
JV_INL void jv_sh(uint8_t* L, uint32_t a, uint32_t h) { a &= SPU_LS_MASK; L[a] = (uint8_t)(h >> 8); L[(a + 1) & SPU_LS_MASK] = (uint8_t)h; }
#define JV_BSW _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)
JV_INL __m128i jv_lqi(const uint8_t* L, uint32_t a) { return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(L + (a & (SPU_LS_MASK & ~15u)))), JV_BSW); }
JV_INL __m128 jv_lq(const uint8_t* L, uint32_t a) { return _mm_castsi128_ps(jv_lqi(L, a)); }
JV_INL void jv_sqi(uint8_t* L, uint32_t a, __m128i v) { _mm_storeu_si128((__m128i*)(L + (a & (SPU_LS_MASK & ~15u))), _mm_shuffle_epi8(v, JV_BSW)); }
JV_INL void jv_sq(uint8_t* L, uint32_t a, __m128 v) { jv_sqi(L, a, _mm_castps_si128(v)); }

/* ---- lanes ---- */
#define JV_X(v) _mm_cvtss_f32(v)
JV_INL float jv_y(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0x55)); }
JV_INL float jv_z(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0xAA)); }
JV_INL float jv_w(__m128 v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0xFF)); }
#define JV_S(f) _mm_set1_ps(f)
/* a float constant by its bits (the SPU code's own patterns) */
#define JV_K(b) jv_kf(b)
JV_INL float jv_kf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
/* the SPU's dot of the first three lanes: (x + y) + z */
JV_INL float jv_hs3(__m128 v) { return (JV_X(v) + jv_y(v)) + jv_z(v); }
/* (v.y, v.z, v.x, v.x): the cross-product shuffle (LS 0x9E30) */
JV_INL __m128 jv_perm(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 2, 1)); }
JV_INL __m128 jv_min1(__m128 v) { return _mm_min_ps(v, JV_S(1.0f)); }
JV_INL float jv_clamp01(float v) { v = v > 1.0f ? 1.0f : v; return v > 0.0f ? v : 0.0f; }
JV_INL float jv_rsq(float x) { return 1.0f / sqrtf(x); }
/* the SPU's float -> int conversions saturate */
JV_INL int32_t jv_cflts(float f) { return f >= 2147483520.0f ? INT32_MAX : f <= -2147483648.0f ? INT32_MIN : (int32_t)f; }
JV_INL uint32_t jv_cfltu(float f) { return !(f > 0.0f) ? 0u : f >= 4294967040.0f ? UINT32_MAX : (uint32_t)f; }

/* ---- 0x9800: half (low 16 bits) -> float, no denormal / inf handling ---- */
JV_INL float jv_h2f(uint32_t h)
{
    const uint32_t s = h << 16;
    uint32_t b = (uint32_t)((int32_t)s >> 3) & ~0x70000000u;
    if (s & 0x7FFFFFFFu) b += 0x38000000u;
    float f; memcpy(&f, &b, 4); return f;
}
/* ---- 0x97C0 / 0x9830: float -> half (truncating, to 0x7BFF above the range, to 0 below 2^-15) ---- */
JV_INL uint32_t jv_f2h(float f)
{
    uint32_t b; memcpy(&b, &f, 4);
    const uint32_t hi = (b >> 16) & 0x7FFFu;
    if (!(hi < 0x3800u)) {
        uint32_t m = hi < 0x4780u ? (((b - 0x38000000u) << 3) >> 16) & 0xFFFFu : 0x7BFFu;
        return (m & 0x7FFFu) | ((b >> 16) & 0x8000u);
    }
    return 0;
}

/* ---- the random numbers: 0x9BC8 (seed), 0x9A78 (draw), state kept in registers, written back at the end ---- */
typedef struct {
    __m128i s;          /* LS 0x9E50: the LCG, four lanes (only lane 0 feeds the draws) */
    uint32_t last[4];   /* LS 0x9F70 */
    int init;           /* LS 0x9F60 byte 0 */
} JvRng;
#define JV_LCG_A 1664525u
#define JV_LCG_C 1013904223u
JV_INL __m128i jv_lcg(__m128i s) { return _mm_add_epi32(_mm_mullo_epi32(s, _mm_set1_epi32((int)JV_LCG_A)), _mm_set1_epi32((int)JV_LCG_C)); }
JV_INL void jv_rng_seed(JvRng* r, __m128i seed) { r->s = seed; r->init = 0; }
static NOINL void jv_rng_fill(JvRng* r, uint8_t* L)
{
    __m128i s = r->s;
    for (int k = 0; k < 8; k++) s = jv_lcg(s);
    for (int k = 0; k < 32; k++) { s = jv_lcg(s); jv_sw(L, 0x9F80u + 4u * (uint32_t)k, (uint32_t)_mm_cvtsi128_si32(s)); }
    r->s = s;
    /* rotqbyi(q[0x9FF0], 12) */
    r->last[0] = jv_lw(L, 0x9FFC); r->last[1] = jv_lw(L, 0x9FF0); r->last[2] = jv_lw(L, 0x9FF4); r->last[3] = jv_lw(L, 0x9FF8);
    r->init = 1;
}
JV_INL uint32_t jv_rand(JvRng* r, uint8_t* L)
{
    if (__builtin_expect(!r->init, 0)) jv_rng_fill(r, L);
    const uint32_t i = r->last[0] & 31u, g = i & ~3u;
    for (int j = 0; j < 4; j++) r->last[j] = jv_lw(L, 0x9F80u + 4u * (g + ((i + (uint32_t)j) & 3u)));
    r->s = jv_lcg(r->s);
    jv_sw(L, 0x9F80u + 4u * i, (uint32_t)_mm_cvtsi128_si32(r->s));
    return r->last[0] & 0x3FFFFFFFu;
}
/* the generator's LS words as 0x9A78 / 0x9BC8 leave them */
static void jv_rng_flush(const JvRng* r, uint8_t* L)
{
    jv_sqi(L, 0x9E50, r->s);
    if (r->init) {
        jv_sqi(L, 0x9F70, _mm_setr_epi32((int)r->last[0], (int)r->last[1], (int)r->last[2], (int)r->last[3]));
        static const uint8_t flag[16] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 };
        memcpy(L + 0x9F60, flag, 16);
    } else {
        memset(L + 0x9F60, 0, 16);
    }
}
/* csflt(rand) * 2^-30: [0, 1) */
JV_INL float jv_u01(JvRng* r, uint8_t* L) { return (float)(int32_t)jv_rand(r, L) * JV_K(0x30800000u); }

/* ---- 0x4078: turn a toward b until dot(a, b) >= c (lerp + normalize); b when the result is ~0 ---- */
JV_INL __m128 jv_4078(__m128 a, __m128 b, float c)
{
    const float d = jv_hs3(_mm_mul_ps(b, a));
    const float r39 = 1.0f - d, r34 = c - d;
    const float den = JV_K(0x38D1B717u) > r39 ? JV_K(0x38D1B717u) : r39;
    const float t = jv_clamp01((1.0f / den) * r34);
    const __m128 v = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(b, a), JV_S(t)), a);
    const float l2 = jv_hs3(_mm_mul_ps(v, v));
    return l2 > JV_K(0x0DA2425Fu) ? _mm_mul_ps(v, JV_S(jv_rsq(l2))) : b;
}

/* ================================ 0x6740: the arc's segments ================================ */
static int v6740(spu_context* ctx)
{
    uint8_t* const L = jv_ls(ctx);
    const uint32_t E = ctx->gpr[3]._u32[0], IT = ctx->gpr[7]._u32[0], OUT = ctx->gpr[8]._u32[0];

    /* cos(E[0x270]) by the SPU's own range reduction and polynomials */
    float cosA;
    {
        const float x = jv_lf(L, E + 0x270);
        const float q2 = x * JV_K(0x3F22F983u);                       /* 0x3F22F983 */
        const float rq = q2 + (q2 < 0.0f ? -0.5f : 0.5f);
        const int32_t q = jv_cflts(rq);
        const float qf = (float)q;
        float r = x - qf * JV_K(0x3FC90FD9u);                          /* 0x3FC90FD9 */
        r = r - qf * JV_K(0x33A22168u);                            /* 0x33A22168 */
        const float r2 = r * r;
        float pc = r2 * JV_K(0xBAB24992u) + JV_K(0x3D2AA035u);          /* 0xBAB24992, 0x3D2AA035 */
        float ps = r2 * JV_K(0xB94C8C6Du) + JV_K(0x3C088342u);        /* 0xB94C8C6D, 0x3C088342 */
        pc = pc * r2 + JV_K(0xBEFFFFDFu);                            /* 0xBEFFFFDF */
        ps = ps * r2 + JV_K(0xBE2AAAA1u);                            /* 0xBE2AAAA1 */
        const float cv = pc * r2 + 1.0f;
        const float sv = ps * (r2 * r) + r;
        const int32_t q1 = (q & 3) + 1;
        float v = (q1 & 1) == 0 ? sv : cv;
        if ((q1 & 2) != 0) v = -v;
        cosA = v;
    }
    const float minA = jv_lf(L, E + 0x260), maxA = jv_lf(L, E + 0x264), spanA = maxA - minA;
    const uint32_t N = jv_lb(L, IT + 0x63);
    const int adaptive = jv_lb(L, IT + 0x64) == 0xFF;
    const __m128 C = jv_lq(L, 0x9EB0);
    const __m128 stepConst = _mm_mul_ps(_mm_mul_ps(JV_S(1.0f / (float)N), C), jv_lq(L, 0x9C50));
    const __m128 Cx = _mm_setr_ps(JV_X(C), 0.0f, 0.0f, 0.0f);

    JvRng rng;
    {
        const __m128i q = jv_lqi(L, IT + 0x30);   /* rotqbyi 12: (w3, w0, w1, w2) */
        jv_rng_seed(&rng, _mm_shuffle_epi32(q, _MM_SHUFFLE(2, 1, 0, 3)));
    }
    if (N != 0) {
        const float A0 = jv_lf(L, 0x9EE0), A1 = jv_lf(L, 0x9EE4), dA = A1 - A0;
        __m128 sum = _mm_setzero_ps(), prev = jv_lq(L, 0x9C50);
        float nrem = (float)N;
        for (uint32_t i = 0; i < N; i++) {
            const __m128 adapt = _mm_mul_ps(JV_S(1.0f / nrem), _mm_sub_ps(Cx, sum));
            nrem -= 1.0f;
            const __m128 S = adaptive ? adapt : stepConst;
            const float l2 = jv_hs3(_mm_mul_ps(S, S));
            const float len = l2 > JV_K(0x00800000u) ? l2 * jv_rsq(l2) : 0.0f;
            const float u1 = jv_u01(&rng, L) + JV_K(0x38D1B717u);
            const float u2 = dA * jv_u01(&rng, L) + A0;
            const float u3 = dA * jv_u01(&rng, L) + A0;
            __m128 D = _mm_setr_ps(u1, u2, u3, u3);
            D = _mm_mul_ps(D, JV_S(jv_rsq(jv_hs3(_mm_mul_ps(D, D)))));
            const __m128 Sdir = len > 0.0f ? _mm_mul_ps(JV_S(1.0f / len), S) : _mm_setzero_ps();
            const __m128 D1 = jv_4078(D, Sdir, cosA);
            const __m128 D2 = jv_4078(D1, prev, cosA);
            const float scale = spanA * jv_u01(&rng, L) + minA;
            prev = D2;
            const __m128 seg = _mm_mul_ps(_mm_mul_ps(JV_S(len), D2), JV_S(scale));
            sum = _mm_add_ps(sum, seg);
            jv_sq(L, OUT + i * 16u, seg);
        }
    }
    /* the phase half at +0x4A: h4A - h4C * E[0x124], wrapped to about [-0.5, 0.5] */
    {
        const float h4a = jv_h2f(jv_lh(L, IT + 0x4A)), h4c = jv_h2f(jv_lh(L, IT + 0x4C));
        const float x = h4a - h4c * jv_lf(L, E + 0x124);
        const float ax = fabsf(x), m = x * JV_K(0x3F7FF800u);
        const float r99 = m * JV_K(0x39002000u) + m;
        float y = 0.0f;
        if (fabsf(r99) < JV_K(0x49800000u)) {
            const int32_t n = jv_cflts(fabsf(r99));
            const float fn = (float)n, fn1 = (float)(n + 1), fnm = (float)(n - 1), two = ax + ax;
            const float r102 = ax > two - fn ? fnm : fn;
            float r97 = ax > two - fn1 ? r102 : fn1;
            r97 = copysignf(r97, r99);
            y = x - r97;
        }
        const uint32_t h = jv_f2h(y);
        jv_sh(L, IT + 0x4A, h);
        ctx->gpr[3]._u32[0] = h;   /* r3 as 0x97C0 leaves it (lane 0) */
    }
    jv_rng_flush(&rng, L);
    return 1;
}

/* ================================ 0x9168 / 0x9310 / 0x9478 ================================ */
/* 0x9168: the colour of the 64 x 36 grid cell (bytes / 255) under v projected by E[0x10..0x4F] */
static __m128 jv_9168(const uint8_t* L, uint32_t E, __m128 v, uint32_t row, uint32_t grid)
{
    v = _mm_blend_ps(v, _mm_setzero_ps(), 8);
    __m128 p = _mm_mul_ps(jv_lq(L, E + 0x10), JV_S(JV_X(v)));
    p = _mm_add_ps(_mm_mul_ps(jv_lq(L, E + 0x20), JV_S(jv_y(v))), p);
    p = _mm_add_ps(_mm_mul_ps(jv_lq(L, E + 0x30), JV_S(jv_z(v))), p);
    p = _mm_mul_ps(JV_S(1.0f / jv_w(p)), p);
    float sx = JV_X(p) * 0.5f + 0.5f, sy = jv_y(p) * -0.5f + 0.5f;
    sx = sx > JV_K(0x3F7E0000u) ? JV_K(0x3F7E0000u) : sx; sx = sx > JV_K(0x3C000000u) ? sx : JV_K(0x3C000000u);
    sy = sy > JV_K(0x3F7C71C7u) ? JV_K(0x3F7C71C7u) : sy; sy = sy > JV_K(0x3C638E38u) ? sy : JV_K(0x3C638E38u);
    const int32_t gx = jv_cflts(sx * 64.0f), gy = jv_cflts(sy * 36.0f);
    const uint32_t a = (uint32_t)(((int32_t)row + gy) * 64 + gx) * 4u + grid;
    const __m128 c = _mm_setr_ps((float)jv_lb(L, a), (float)jv_lb(L, a + 1), (float)jv_lb(L, a + 2), (float)jv_lb(L, a + 3));
    return _mm_mul_ps(c, JV_S(JV_K(0x3B808080u)));
}
/* 0x9310: the grid colour faded by the depth along E[0x00] (E[0x50], E[0x60]), summed, then E[0x70..0x78] */
static float jv_9310(const uint8_t* L, uint32_t E, __m128 v, uint32_t grid)
{
    const float depth = jv_hs3(_mm_mul_ps(v, jv_lq(L, E)));
    const __m128 col = jv_9168(L, E, v, 0, grid);
    /* the fade is per lane: (depth - E[0x50..]) * E[0x60..], clamped */
    __m128 f = _mm_mul_ps(_mm_sub_ps(JV_S(depth), jv_lq(L, E + 0x50)), jv_lq(L, E + 0x60));
    f = _mm_max_ps(_mm_min_ps(f, JV_S(1.0f)), _mm_setzero_ps());
    const __m128 c = _mm_mul_ps(col, f);
    const float s = jv_clamp01(((JV_X(c) + jv_y(c)) + jv_z(c)) + jv_w(c));
    return jv_clamp01((jv_lf(L, E + 0x70) + s * jv_lf(L, E + 0x74)) + (s * s) * jv_lf(L, E + 0x78));
}
/* 0x9478: the depth fade: clamp01(dot * E84 + E80) * E88 through E[0x8C..0x94] */
static float jv_9478(const uint8_t* L, uint32_t E, __m128 v)
{
    const float d = jv_hs3(_mm_mul_ps(v, jv_lq(L, E)));
    const float s = jv_clamp01(d * jv_lf(L, E + 0x84) + jv_lf(L, E + 0x80)) * jv_lf(L, E + 0x88);
    return jv_clamp01((jv_lf(L, E + 0x8C) + s * jv_lf(L, E + 0x90)) + (s * s) * jv_lf(L, E + 0x94));
}

/* ================================ 0x46D0: the arc's ribbon ================================ */
static int v46d0(spu_context* ctx)
{
    uint8_t* const L = jv_ls(ctx);
    const uint32_t E = ctx->gpr[3]._u32[0], A4 = ctx->gpr[4]._u32[0], ARR = ctx->gpr[5]._u32[0];
    const __m128 V = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)ctx->gpr[6]._u32));
    const uint32_t S = ctx->gpr[7]._u32[0], IT = ctx->gpr[8]._u32[0], SEG = ctx->gpr[9]._u32[0];
    const uint32_t VB = ctx->gpr[10]._u32[0], BB = ctx->gpr[11]._u32[0];
    const float V1 = jv_y(V), V2s = jv_z(V) * jv_z(V);

    /* size, distance fade, alpha */
    const float K0 = (jv_lf(L, E + 0x164) + V1 * jv_lf(L, E + 0x168)) + V2s * jv_lf(L, E + 0x16C);
    const float e1ac = jv_lf(L, E + 0x1AC), e1b0 = jv_lf(L, E + 0x1B0);
    float k0c = K0 > e1b0 ? e1b0 : K0;
    k0c = k0c > e1ac ? k0c : e1ac;
    const float size = k0c * jv_h2f(jv_lh(L, IT + 0x48));
    const __m128 one_w = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
    const __m128 s200 = jv_lq(L, S + 0x200), s210 = jv_lq(L, S + 0x210);
    const __m128 mid = _mm_sub_ps(_mm_mul_ps(_mm_add_ps(_mm_blend_ps(s200, one_w, 8), _mm_blend_ps(s210, one_w, 8)), JV_S(0.5f)),
                                  jv_lq(L, E + 0x110));
    const float d2 = jv_hs3(_mm_mul_ps(mid, mid));
    const float dist = d2 > JV_K(0x00800000u) ? d2 * jv_rsq(d2) : 0.0f;
    const float e17c = jv_lf(L, E + 0x17C), e180 = jv_lf(L, E + 0x180);
    float rng180 = e180 - e17c; rng180 = 1.0f > rng180 ? 1.0f : rng180;
    const float fadeDist = jv_clamp01((1.0f / rng180) * (e180 - dist));
    const float K1 = jv_clamp01((jv_lf(L, E + 0x170) + V1 * jv_lf(L, E + 0x174)) + V2s * jv_lf(L, E + 0x178));
    const float K2 = jv_clamp01((jv_lf(L, E + 0x294) + V1 * jv_lf(L, E + 0x298)) + V2s * jv_lf(L, E + 0x29C));
    const float aMul = K2 * jv_lf(L, E + 0x138);
    const int noNegV = _mm_movemask_ps(_mm_cmplt_ps(V, _mm_setzero_ps())) == 0;
    float alpha = (noNegV ? K1 : 0.0f) * fadeDist;
    if (jv_lb(L, E + 0x7C) != 0) alpha *= 1.0f - jv_9310(L, E, mid, A4);
    if (jv_lb(L, E + 0x7D) != 0) alpha *= 1.0f - jv_9478(L, E, mid);
    if (!(alpha >= JV_K(0x3B808080u))) {   /* fcgt(1/255, alpha): out, with the empty box */
        jv_sqi(L, BB, jv_lqi(L, 0x9F40));
        jv_sqi(L, BB + 16, jv_lqi(L, 0x9F50));
        ctx->gpr[3]._u32[0] = ctx->gpr[3]._u32[1] = ctx->gpr[3]._u32[2] = ctx->gpr[3]._u32[3] = 0;
        return 1;
    }

    const int flag64 = jv_lb(L, IT + 0x64) != 0xFF;
    const float e268 = jv_lf(L, E + 0x268), e26c = jv_lf(L, E + 0x26C);
    const int smallA = fabsf(e268) < JV_K(0x38D1B717u);
    const float invA = smallA ? 0.0f : 1.0f / e268, addA = smallA ? 1.0f : 0.0f;
    float relMul = 0.0f, relAdd = 1.0f;
    if (!(fabsf(1.0f - e26c) < JV_K(0x38D1B717u)) && !flag64) { relAdd = 1.0f / (1.0f - e26c); relMul = relAdd * -1.0f; }
    const uint32_t N = jv_lb(L, IT + 0x63);
    float totx = 0.0f;
    for (uint32_t i = 0; i < N; i++) totx += jv_lf(L, SEG + i * 16u);
    const float f65 = (float)jv_lb(L, IT + 0x65) * JV_K(0x3B808080u);
    const float h4a = jv_h2f(jv_lh(L, IT + 0x4A));
    const __m128 C = jv_lq(L, 0x9EB0);
    const uint32_t P290 = jv_lw(L, S + 0x290);
    const int flag294 = jv_lb(L, S + 0x294) != 0;
    const __m128 Qsrc = jv_lq(L, flag294 ? S + 0x250 : P290 + 0x1F0);
    const __m128 Qv = _mm_mul_ps(_mm_div_ps(_mm_set1_ps(1.0f), C), Qsrc);
    JvRng rng;
    {
        const __m128i e2e0 = jv_lqi(L, E + 0x2E0);   /* rotqbyi 8: (w2, w3, w0, w1) */
        const __m128i r8 = _mm_loadu_si128((const __m128i*)ctx->gpr[8]._u32);
        jv_rng_seed(&rng, _mm_add_epi32(r8, _mm_shuffle_epi32(e2e0, _MM_SHUFFLE(1, 0, 3, 2))));
    }
    const float invTot = 1.0f / totx;
    const float e284 = jv_lf(L, E + 0x284);
    const __m128 r112 = e284 > 0.0f ? _mm_mul_ps(JV_S(1.0f / (totx * e284)), Qsrc) : JV_S(invTot);
    const float r112x = JV_X(r112);
    const float vOff = jv_lf(L, E + 0x27C) * (1.0f - f65) + h4a;
    const float vMul = vOff - h4a;
    /* width polynomial: 1 - T, or E[0x1E0] + T E[0x1E4] + T^2 E[0x1E8] */
    const float w0 = flag64 ? 1.0f : jv_lf(L, E + 0x1E0), w1 = flag64 ? -1.0f : jv_lf(L, E + 0x1E4), w2 = flag64 ? 0.0f : jv_lf(L, E + 0x1E8);
    const float e288 = jv_lf(L, E + 0x288), e28c = jv_lf(L, E + 0x28C), e290 = jv_lf(L, E + 0x290);
    const int fixedCol = jv_lb(L, E + 0x2C2) != 0;
    const uint32_t colFixed = jv_lw(L, E + 0x2A0 + 4u * jv_lb(L, IT + 0x66));
    const uint32_t NC = jv_lb(L, E + 0x2C1);
    const __m128 s240 = jv_lq(L, S + 0x240), s220 = jv_lq(L, S + 0x220), s230 = jv_lq(L, S + 0x230);
    __m128 s260 = jv_lq(L, S + 0x260), s270 = jv_lq(L, S + 0x270);
    /* the box starts empty (LS 0x9F40 / 0x9F50: +-max on the SPU, NaN patterns on the host) */
    __m128 bbmin = JV_S(3.4028235e38f), bbmax = JV_S(-3.4028235e38f);
    __m128 pos = _mm_setzero_ps();
    uint32_t VP = VB;
    for (uint32_t i = 0;; i++) {
        const float T = jv_clamp01(JV_X(pos) * r112x);
        const float U = jv_clamp01(invTot * JV_X(pos));
        const float env = fminf(U * invA + addA, 1.0f) * fminf(U * relMul + relAdd, 1.0f);
        const __m128 W = _mm_mul_ps(JV_S(env), Qv);
        __m128 base, nrm;
        if (flag294) {
            base = _mm_add_ps(_mm_mul_ps(JV_S(U), s240), s200);
            nrm = jv_perm(_mm_sub_ps(_mm_mul_ps(s270, jv_perm(s260)), _mm_mul_ps(s260, jv_perm(s270))));
        } else {
            /* the path table P290[0..31] (+0x1F0 its end): find k with P[k] <= D < P[k+1] */
            const __m128 D = _mm_mul_ps(JV_S(U), jv_lq(L, P290 + 0x1F0));
            int32_t k = jv_cflts(U * 31.0f);
            if (k > 0) {
                for (;;) {
                    if (_mm_movemask_ps(_mm_cmpgt_ps(jv_lq(L, P290 + 16u * (uint32_t)k), D)) == 15) { if (--k == 0) break; }
                    else goto up_done_check;
                }
            }
            goto search_up;
        up_done_check:
            if (k > 29) goto k_done;
        search_up:
            for (;;) {
                if (_mm_movemask_ps(_mm_cmpgt_ps(D, jv_lq(L, P290 + 16u * (uint32_t)(k + 1)))) == 15) { if (++k == 30) goto k_set; }
                else break;
            }
        k_done:
            if (!(k > -1)) k = 0;
        k_set:;
            float kf; uint32_t ko;
            if (k > 29) { kf = 30.0f; ko = 480u; } else { kf = (float)k; ko = (uint32_t)k * 16u; }
            const __m128 e0 = jv_lq(L, P290 + ko), e1 = jv_lq(L, P290 + ko + 16u);
            const __m128 t = _mm_mul_ps(JV_S(1.0f / 31.0f),
                                        _mm_add_ps(_mm_mul_ps(_mm_div_ps(_mm_set1_ps(1.0f), _mm_sub_ps(e1, e0)), _mm_sub_ps(D, e0)), JV_S(kf)));
            const __m128 t2 = _mm_mul_ps(t, t);
            const __m128 t2x3 = _mm_mul_ps(t2, JV_S(3.0f));
            const __m128 a220 = _mm_add_ps(_mm_sub_ps(JV_S(1.0f), _mm_mul_ps(t, JV_S(4.0f))), t2x3);
            const __m128 a240 = _mm_mul_ps(_mm_sub_ps(t, t2), JV_S(6.0f));
            const __m128 a230 = _mm_add_ps(_mm_mul_ps(t, JV_S(-2.0f)), t2x3);
            const __m128 tang = _mm_add_ps(_mm_mul_ps(s230, a230), _mm_add_ps(_mm_mul_ps(s240, a240), _mm_mul_ps(s220, a220)));
            const float tx = JV_X(t), ux = 1.0f - tx;
            const float b0 = (ux * ux) * ux, b1 = (tx * ux) * ux, b2 = (tx * tx) * ux, b3 = (tx * tx) * tx;
            base = _mm_add_ps(_mm_mul_ps(s210, JV_S(b2 * 3.0f + b3)),
                              _mm_add_ps(_mm_mul_ps(s230, JV_S(-b2)), _mm_add_ps(_mm_mul_ps(s200, JV_S(b1 * 3.0f + b0)), _mm_mul_ps(s220, JV_S(b1)))));
            const float tl2 = jv_hs3(_mm_mul_ps(tang, tang));
            if (tl2 > JV_K(0x0DA2425Fu)) s260 = _mm_mul_ps(tang, JV_S(jv_rsq(tl2)));
            jv_sq(L, S + 0x260, s260);
            const __m128 bn = jv_perm(_mm_sub_ps(_mm_mul_ps(s270, jv_perm(s260)), _mm_mul_ps(s260, jv_perm(s270))));
            const float bl2 = jv_hs3(_mm_mul_ps(bn, bn));
            nrm = bl2 > JV_K(0x0DA2425Fu) ? _mm_mul_ps(bn, JV_S(jv_rsq(bl2))) : jv_lq(L, 0x9C60);
            s270 = jv_perm(_mm_sub_ps(_mm_mul_ps(s260, jv_perm(nrm)), _mm_mul_ps(nrm, jv_perm(s260))));
            jv_sq(L, S + 0x270, s270);
        }
        const __m128 off = _mm_add_ps(_mm_mul_ps(JV_S(jv_y(pos)), nrm), _mm_mul_ps(JV_S(jv_z(pos)), s270));
        const __m128 P = _mm_add_ps(_mm_mul_ps(W, off), base);
        jv_sq(L, S + 0x280, P);
        const float jit = (e288 + U * e28c) + (U * U) * e290;
        const float n1 = jv_u01(&rng, L) * 2.0f + -1.0f;
        const float n2 = jv_u01(&rng, L) * 2.0f + -1.0f;
        const float n3 = jv_u01(&rng, L) * 2.0f + -1.0f;
        const __m128 JP = _mm_add_ps(_mm_mul_ps(JV_S(jit), _mm_setr_ps(n1, n2, n3, n3)), P);
        __m128 segv = _mm_setzero_ps();
        if (i != N) {
            segv = jv_lq(L, SEG + i * 16u);
            const uint32_t by = jv_lb(L, IT + 0x4E + i);
            if (by != 0xFF) {
                const uint32_t it2 = ARR + by * 112u;
                const float oz = jv_lf(L, it2 + 8);
                jv_sf(L, it2, JV_X(JP)); jv_sf(L, it2 + 4, jv_y(JP)); jv_sf(L, it2 + 8, jv_z(JP));
                const float dz = jv_z(JP) - oz;
                jv_sf(L, it2 + 20, jv_lf(L, it2 + 20) + (dz < 0.0f ? 0.0f : dz));
            }
        }
        /* the vertex */
        const float hw = ((w0 + T * w1) + (T * T) * w2) * size;
        jv_sf(L, VP, JV_X(JP)); jv_sf(L, VP + 4, jv_y(JP)); jv_sf(L, VP + 8, jv_z(JP)); jv_sf(L, VP + 12, hw);
        const __m128 JP1 = _mm_blend_ps(JP, JV_S(1.0f), 8);
        bbmax = _mm_max_ps(bbmax, _mm_add_ps(JP1, JV_S(hw)));
        bbmin = _mm_min_ps(bbmin, _mm_sub_ps(JP1, JV_S(hw)));
        {
            const __m128 s = jv_lq(L, S + 0x260);
            jv_sh(L, VP + 16, jv_f2h(JV_X(s))); jv_sh(L, VP + 18, jv_f2h(jv_y(s))); jv_sh(L, VP + 20, jv_f2h(jv_z(s)));
        }
        jv_sh(L, VP + 22, jv_f2h(vMul * U + h4a));
        uint32_t col;
        if (fixedCol) col = colFixed;
        else {
            const float X = ((1.0f - f65) * T + f65) * (float)NC;
            int32_t lo, hi;
            if (fabsf(X) < JV_K(0x4B000000u)) {
                const int32_t tr = jv_cflts(X);
                const float tf = (float)tr;
                lo = tf > X ? tr - 1 : tr;
                hi = X > tf ? tr + 1 : tr;
            } else { lo = hi = jv_cflts(X); }
            const int32_t top = (int32_t)NC - 1;
            if (lo > top) lo = top;
            if (hi > top) hi = top;
            const float fr = X - (float)lo;
            const uint32_t cl = jv_lw(L, E + 0x2A0 + 4u * (uint32_t)lo), ch = jv_lw(L, E + 0x2A0 + 4u * (uint32_t)hi);
            col = 0;
            for (int c = 0; c < 4; c++) {
                const int sh = 24 - 8 * c;
                const int32_t a = (int32_t)((cl >> sh) & 255u), b = (int32_t)((ch >> sh) & 255u);
                int32_t r = a;
                if (a != b) {
                    const float fa = (float)a, fb = (float)b;
                    r = b > a ? a + jv_cflts(fr * ((fb + JV_K(0x3F7FBE76u)) - fa)) : b + jv_cflts((1.0f - fr) * ((fa + JV_K(0x3F7FBE76u)) - fb));
                }
                col |= ((uint32_t)r & 255u) << sh;
            }
        }
        {
            const float cr = (float)(col >> 24) * JV_K(0x3B808080u), cg = (float)((col >> 16) & 255u) * JV_K(0x3B808080u);
            const float cb = (float)((col >> 8) & 255u) * JV_K(0x3B808080u), ca = (float)(col & 255u) * JV_K(0x3B808080u);
            const float a2 = ca * alpha;
            jv_sb(L, VP + 24, (uint8_t)jv_cfltu((cr * a2) * 255.0f + 0.5f));
            jv_sb(L, VP + 25, (uint8_t)jv_cfltu((cg * a2) * 255.0f + 0.5f));
            jv_sb(L, VP + 26, (uint8_t)jv_cfltu((cb * a2) * 255.0f + 0.5f));
            jv_sb(L, VP + 27, (uint8_t)jv_cfltu((a2 * aMul) * 255.0f + 0.5f));
        }
        pos = _mm_add_ps(pos, segv);
        if (i + 1 > N) break;
        VP += 28;
    }
    if (!flag64) {   /* item[0x64] == 0xFF: the emitter's light accumulators (E[0x364..0x370], count E[0x38C]) */
        if (jv_lb(L, 0x9EA0) == 0) { jv_sq(L, 0x9EC0, JV_S(JV_K(0x3F5EB851u))); jv_sb(L, 0x9EA0, 1); }
        const uint32_t k = jv_cfltu((float)N * jv_lf(L, 0x9EC0)) & 255u;
        const uint32_t vk = VB + k * 28u;
        jv_sf(L, E + 0x364, jv_lf(L, E + 0x364) + jv_lf(L, vk));
        jv_sf(L, E + 0x368, jv_lf(L, E + 0x368) + jv_lf(L, vk + 4));
        jv_sf(L, E + 0x36C, jv_lf(L, E + 0x36C) + jv_lf(L, vk + 8));
        jv_sf(L, E + 0x370, jv_lf(L, E + 0x370) + alpha);
        jv_sb(L, E + 0x38C, (uint8_t)(jv_lb(L, E + 0x38C) + 1));
    }
    jv_sq(L, BB + 16, bbmax);
    jv_sq(L, BB, bbmin);
    /* cull the box against the 4 planes at E[0xA0..0xD0] */
    uint32_t out = 0;
    for (uint32_t k = 0; k < 4; k++) {
        const __m128 p = jv_lq(L, E + 0xA0 + 16u * k);
        const __m128 a = _mm_mul_ps(p, bbmin), b = _mm_mul_ps(p, bbmax);
        const __m128 mx = _mm_max_ps(a, b);
        if (jv_hs3(mx) - jv_w(p) < 0.0f) out = 1;
    }
    ctx->gpr[3]._u32[0] = out ^ 1u;
    ctx->gpr[3]._u32[1] = ctx->gpr[3]._u32[2] = ctx->gpr[3]._u32[3] = 1;
    jv_rng_flush(&rng, L);
    return 1;
}
