/* fx_core.h -- what the effects' jobs share (job205.c particles, job207.c streaks): vectors with the game's big-endian
 * floats and halves, the jobs' random numbers, places, the fades. The including file sets FX_V3 for AVX2 + FMA3 (else
 * SSE4.1) and closes the attribute below with "#pragma clang attribute pop". */
#ifndef NATIVE_FX_CORE_H
#define NATIVE_FX_CORE_H

#include "job_io.h"
#include <immintrin.h>
#include <math.h>
#include <stdlib.h>

#ifdef FX_V3
#pragma clang attribute push(__attribute__((target("avx2,fma"))), apply_to = function)
#define MA(a, b, c) _mm_fmadd_ps(a, b, c)
#define MX(a, b, c) _mm_fmadd_ps(a, b, c)
#else
#pragma clang attribute push(__attribute__((target("sse4.1"))), apply_to = function)
#define MA(a, b, c) _mm_add_ps(_mm_mul_ps(a, b), c)
/* where the small difference between two big numbers is wanted: the product whole (48 bits) into the sum */
static inline __m128 MX(__m128 a, __m128 b, __m128 c)
{
    const __m128d lo = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(c));
    const __m128d hi = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))), _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
}
#endif

#if defined(_WIN32)
#define FX_TLS __declspec(thread)
#else
#define FX_TLS __thread
#endif

typedef __m128 F4;
typedef __m128i I4;

static inline float F32(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t U32(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static inline float RF(const uint8_t* p) { return F32(R32(p)); }
static inline void WF(uint8_t* p, float f) { W32(p, U32(f)); }
static inline I4 swap4(I4 v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline F4 LQ(const uint8_t* p) { return _mm_castsi128_ps(swap4(_mm_loadu_si128((const I4*)p))); }
static inline void SQ(uint8_t* p, F4 v) { _mm_storeu_si128((I4*)p, swap4(_mm_castps_si128(v))); }
static inline F4 S(float f) { return _mm_set1_ps(f); }
static inline F4 xyz0(F4 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
static inline F4 with_w(F4 v, float w) { return _mm_insert_ps(v, _mm_set_ss(w), 0x30); }
static inline F4 L3(const uint8_t* p) { return xyz0(LQ(p)); }               /* 16 bytes are there to read */
static inline float lane(F4 v, int i) { float f[4]; _mm_storeu_ps(f, v); return f[i]; }
#define X(v) _mm_shuffle_ps(v, v, 0x00)
#define Y(v) _mm_shuffle_ps(v, v, 0x55)
#define Z(v) _mm_shuffle_ps(v, v, 0xAA)
#define YZX(v) _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1))
static inline float sum3(F4 v) { return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(v, _mm_movehdup_ps(v)), _mm_movehl_ps(v, v))); }
static inline float dot3(F4 a, F4 b) { return sum3(_mm_mul_ps(a, b)); }
static inline F4 cross(F4 a, F4 b) { const F4 t = _mm_sub_ps(_mm_mul_ps(a, YZX(b)), _mm_mul_ps(b, YZX(a))); return YZX(t); }
static inline float root(float v) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(v))); }
static inline float inv(float v) { return v != 0.0f ? 1.0f / v : 3.0e38f; }       /* 0: huge, so that 0 of it stays 0 */
static inline float clamp01(float v) { v = v > 1.0f ? 1.0f : v; return v > 0.0f ? v : 0.0f; }
static inline F4 unit(F4 v, F4 otherwise)
{
    const float l = dot3(v, v);
    return l > 1.0e-30f ? _mm_mul_ps(v, S(1.0f / root(l))) : otherwise;
}

static inline float from_half(uint32_t h)
{
    const uint32_t m = (h & 0x7FFF) << 13;
    return F32((h & 0x8000) << 16 | (m ? m + 0x38000000u : 0));
}
static inline uint32_t to_half(float f)
{
    const uint32_t u = U32(f), a = u & 0x7FFFFFFF;
    if (a < 0x38000000u) return 0;
    return (u >> 16 & 0x8000) | (a < 0x47800000u ? (a - 0x38000000u) >> 13 : 0x7BFF);
}
/* four at once, as big-endian halves in the low 8 bytes */
static inline I4 to_half4(F4 f)
{
    const I4 u = _mm_castps_si128(f), a = _mm_and_si128(u, _mm_set1_epi32(0x7FFFFFFF)), low = _mm_set1_epi32(0x38000000);
    I4 h = _mm_srli_epi32(_mm_sub_epi32(a, low), 13);
    h = _mm_blendv_epi8(_mm_set1_epi32(0x7BFF), h, _mm_cmpgt_epi32(_mm_set1_epi32(0x47800000), a));
    h = _mm_or_si128(h, _mm_and_si128(_mm_srli_epi32(u, 16), _mm_set1_epi32(0x8000)));
    h = _mm_andnot_si128(_mm_cmpgt_epi32(low, a), h);
    return _mm_shuffle_epi8(h, _mm_setr_epi8(1, 0, 5, 4, 9, 8, 13, 12, -1, -1, -1, -1, -1, -1, -1, -1));
}

/* ---- the job's random numbers: 30 bits from a table of 32 the generator shuffles ------------------- */

typedef struct { uint32_t table[32], x, last; int on; } Rnd;

static inline void rnd_seed(Rnd* j, uint32_t seed) { j->x = seed; j->on = 0; }
static uint32_t rnd_next(Rnd* j) { return j->x = j->x * 0x19660Du + 0x3C6EF35Fu; }
static uint32_t rnd30(Rnd* j)
{
    if (!j->on) {
        for (int i = 0; i < 8; i++) rnd_next(j);
        for (int i = 0; i < 32; i++) j->table[i] = rnd_next(j);
        j->last = j->table[31]; j->on = 1;
    }
    uint32_t* s = &j->table[j->last & 31];
    const uint32_t v = *s;
    *s = rnd_next(j); j->last = v;
    return v & 0x3FFFFFFF;
}
static inline float rnd01(Rnd* j) { return (float)(int32_t)rnd30(j) * 0x1p-30f; }
static inline float between(Rnd* j, float lo, float hi) { const float u = rnd01(j); return (float)((double)(hi - lo) * u + lo); }

/* ---- places: three columns and an offset ----------------------------------------------------------- */

typedef struct { F4 x, y, z, t; } M4;
static inline F4 turn(const M4* m, F4 v) { return MA(m->z, Z(v), MA(m->y, Y(v), _mm_mul_ps(m->x, X(v)))); }
static inline F4 place(const M4* m, F4 v) { return _mm_add_ps(turn(m, v), m->t); }
static inline M4 columns(const uint8_t* p) { const M4 m = { LQ(p), LQ(p + 16), LQ(p + 32), LQ(p + 48) }; return m; }
static M4 rows(const uint8_t* p)                        /* 3 rows of 4 */
{
    F4 a = LQ(p), b = LQ(p + 16), c = LQ(p + 32), d = _mm_setr_ps(0, 0, 0, 1);
    _MM_TRANSPOSE4_PS(a, b, c, d);
    const M4 m = { a, b, c, d };
    return m;
}

#define LIGHT_TABLE 9216u              /* bytes: 64 x 36 texels, RGBA */
#define TICKS 1440.0f                  /* the effects' clock, per second */

/* ---- fading ---------------------------------------------------------------------------------------- */

static inline float curve(float f, F4 k) { return dot3(_mm_setr_ps(1.0f, f, f * f, 0), k); }

/* how much the light table hides a sprite at v (from the eye) */
static float by_table(const uint8_t* h, const uint8_t* table, F4 v)
{
    const float depth = dot3(v, LQ(h));
    const M4 m = columns(h + 0x10);
    float q[4]; _mm_storeu_ps(q, turn(&m, v));
    const float iw = inv(q[3]);
    float x = q[0] * iw * 0.5f + 0.5f, y = q[1] * iw * -0.5f + 0.5f;
    x = x > 0.9921875f ? 0.9921875f : x; x = x > 0.0078125f ? x : 0.0078125f;
    y = y > F32(0x3F7C71C7) ? F32(0x3F7C71C7) : y; y = y > F32(0x3C638E38) ? y : F32(0x3C638E38);
    const uint8_t* t = table + ((uint32_t)(int32_t)(y * 36.0f) * 64u + (uint32_t)(int32_t)(x * 64.0f)) * 4u;
    int32_t texel; memcpy(&texel, t, 4);
    const F4 c = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(texel))), S(F32(0x3B808080)));
    F4 s = _mm_mul_ps(_mm_sub_ps(S(depth), LQ(h + 0x50)), LQ(h + 0x60));
    s = _mm_max_ps(_mm_min_ps(s, S(1.0f)), _mm_setzero_ps());
    s = _mm_mul_ps(c, s);
    const float f = clamp01(sum3(s) + lane(s, 3));
    return clamp01(curve(f, L3(h + 0x70)));
}
static float by_depth(const uint8_t* h, F4 v)
{
    const float f = clamp01(dot3(v, LQ(h)) * RF(h + 0x84) + RF(h + 0x80)) * RF(h + 0x88);
    return clamp01(curve(f, _mm_setr_ps(RF(h + 0x8C), RF(h + 0x90), RF(h + 0x94), 0)));
}

/* ---- what comes out -------------------------------------------------------------------------------- */

/* room in one of the frame's shared buffers; 0 = none left (the cursor has moved all the same) */
static inline uint32_t take(wws_njob* nj, uint32_t cursor, uint32_t end, uint32_t size)
{
    const uint32_t ea = nj->atomic_add(nj, cursor, size);
    return !size || ea + size > end ? 0 : ea;
}
/* `real` bytes, made up to a multiple of 16 (src has room); those on top are nobody's, which the checks are told */
static inline void put_open(wws_njob* nj, uint32_t ea, uint8_t* src, uint32_t real)
{
    static FX_TLS uint8_t s_loose[0x4000];
    const uint32_t size = (real + 15) & ~15u, over = size - real, last = size ? (size - 1) & ~0x3FFFu : 0;
    memset(src + real, 0, over);
    io_put(nj, ea, src, last);
    if (size == last) return;
    memset(s_loose + (size - last - over), 1, over);
    nj->put(nj, ea + last, src + last, size - last, s_loose);
    memset(s_loose + (size - last - over), 0, over);
}
/* the SPU's way with floats: toward zero, tiny ones are 0 */
static inline int run_spu_floats(wws_njob* nj, int (*job)(wws_njob* nj))
{
    const unsigned mx = _mm_getcsr();
    _mm_setcsr(mx | 0xE040u);
    const int ran = job(nj);
    _mm_setcsr(mx);
    return ran;
}

#endif
