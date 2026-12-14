/* Helpers for the trace-compiled SPU functions (tools/spuemu/sym2c.py + gen_variants.py): straight-line C of
 * one recorded path of an SPU function each, 32-bit lanes, host floats under the SPU threads' MXCSR (round to zero,
 * FTZ / DAZ), big-endian local store. A path whose branch would go the other way returns G_DECLINE | the branch's
 * address before its first store; the chain function tries the next path. The SPU stack is not touched: spills are
 * forwarded, a data-indexed stack array lives in the C function (stk). */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <immintrin.h>
#include "spu_helpers.h"
#define G_DECLINE 0xDEC00000u
#define G_DECLINED(e) (((e) & 0xFFFC0000u) == G_DECLINE)
static inline float g_F(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t g_U(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float g_sqrt(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
static inline uint32_t g_rw(const uint8_t* L, uint32_t a, uint32_t o)
{ uint32_t w; memcpy(&w, L + ((a & 0x3FFF0u) + o), 4); return __builtin_bswap32(w); }
static inline void g_ww(uint8_t* L, uint32_t a, uint32_t o, uint32_t v)
{ v = __builtin_bswap32(v); memcpy(L + ((a & 0x3FFF0u) + o), &v, 4); }
static inline uint32_t g_shl(uint32_t a, uint32_t b) { b &= 0x3F; return b < 32 ? a << b : 0u; }
static inline uint32_t g_rotm(uint32_t a, uint32_t b) { b = (0u - b) & 0x3F; return b < 32 ? a >> b : 0u; }
static inline uint32_t g_rotma(uint32_t a, uint32_t b) { b = (0u - b) & 0x3F; return (uint32_t)((int32_t)a >> (b < 31 ? b : 31)); }
static inline uint32_t g_xsbh(uint32_t a)
{ return (uint32_t)(uint16_t)(int16_t)(int8_t)(a >> 16) << 16 | (uint16_t)(int16_t)(int8_t)a; }
static inline uint32_t g_cntb(uint32_t a)
{ uint32_t r = 0; for (int k = 0; k < 4; k++) r |= (uint32_t)__builtin_popcount((a >> (8 * k)) & 0xFF) << (8 * k); return r; }
#define G_BYTEWISE(nm, expr) static inline uint32_t g_b_##nm(uint32_t a, uint32_t i) \
{ uint32_t r = 0; for (int k = 0; k < 4; k++) { uint32_t x = (a >> (8 * k)) & 0xFF; r |= (uint32_t)((expr) & 0xFF) << (8 * k); } return r; }
G_BYTEWISE(andbi, x & i) G_BYTEWISE(orbi, x | i) G_BYTEWISE(xorbi, x ^ i) G_BYTEWISE(ceqbi, x == i ? 0xFF : 0)
G_BYTEWISE(clgtbi, x > i ? 0xFF : 0) G_BYTEWISE(cgtbi, (int8_t)x > (int8_t)i ? 0xFF : 0)
#define G_HALFWISE(nm, expr) static inline uint32_t g_h_##nm(uint32_t a, uint32_t i) \
{ uint32_t r = 0; for (int k = 0; k < 2; k++) { uint32_t x = (a >> (16 * k)) & 0xFFFF; r |= (uint32_t)((expr) & 0xFFFF) << (16 * k); } return r; }
G_HALFWISE(ahi, x + i) G_HALFWISE(sfhi, i - x) G_HALFWISE(andhi, x & i) G_HALFWISE(orhi, x | i) G_HALFWISE(xorhi, x ^ i)
G_HALFWISE(ceqhi, x == i ? 0xFFFF : 0) G_HALFWISE(cgthi, (int16_t)x > (int16_t)i ? 0xFFFF : 0)
G_HALFWISE(clgthi, x > i ? 0xFFFF : 0)
/* float <-> int with the instruction's scale (a power of two, passed as a constant) */
static inline uint32_t g_cflts(uint32_t a, float m)
{ float x = g_F(a) * m; if (x != x) return 0; if (x >= 2147483648.0f) return 0x7FFFFFFFu; if (x <= -2147483648.0f) return 0x80000000u; return (uint32_t)(int32_t)x; }
static inline uint32_t g_cfltu(uint32_t a, float m)
{ float x = g_F(a) * m; if (!(x > 0.0f)) return 0; if (x >= 4294967296.0f) return 0xFFFFFFFFu; return (uint32_t)x; }
static inline uint32_t g_csflt(uint32_t a, float m) { return g_U((float)(int32_t)a * m); }
static inline uint32_t g_cuflt(uint32_t a, float m) { return g_U((float)a * m); }
static inline void g_q16(uint8_t q[16], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{ uint32_t w[4] = { __builtin_bswap32(a0), __builtin_bswap32(a1), __builtin_bswap32(a2), __builtin_bswap32(a3) }; memcpy(q, w, 16); }
static inline uint32_t g_q_rotqby(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t sh, int j)
{ uint8_t q[16]; g_q16(q, a0, a1, a2, a3); uint32_t r = 0; for (int k = 0; k < 4; k++) r = r << 8 | q[(4 * j + k + sh) & 15]; return r; }
static inline uint32_t g_q_shlqby(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t sh, int j)
{ uint8_t q[16]; g_q16(q, a0, a1, a2, a3); sh &= 31; uint32_t r = 0; for (int k = 0; k < 4; k++) { uint32_t b = 4 * j + k + sh; r = r << 8 | (b < 16 ? q[b] : 0); } return r; }
static inline uint32_t g_q_rotqmby(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t sh, int j)
{ uint8_t q[16]; g_q16(q, a0, a1, a2, a3); sh = (0u - sh) & 31; uint32_t r = 0; for (int k = 0; k < 4; k++) { int b = 4 * j + k - (int)sh; r = r << 8 | (b >= 0 ? q[b] : 0); } return r; }
#define G_STK 0x4040u
static inline void g_sw(uint8_t* stk, uint32_t o, uint32_t v) { v = __builtin_bswap32(v); memcpy(stk + o, &v, 4); }
static inline uint32_t g_sr(const uint8_t* stk, uint32_t a, uint32_t o)
{ uint32_t w; a = ((a & ~15u) + o) & ~3u; if (a > G_STK - 4) a = 0; memcpy(&w, stk + a, 4); return __builtin_bswap32(w); }
/* the SPU's reciprocal / rsqrt estimate (frest / frsqest + fi), bit-exact (spu_helpers.h's tables): the game's code
 * follows most with a Newton step, and the trace keeps those, so the results stay within an ulp or two */
static inline uint32_t g_fi(uint32_t a, uint32_t est)
{
    const uint32_t sign = est & 0x80000000u; int exp = (int)((est >> 23) & 0xFFu);
    const uint64_t base = (est >> 10) & 0x1FFFu, step = est & 0x3FFu, y = a & 0x7FFFFu;
    if (exp == 0) return 0;
    uint64_t m = ((((uint64_t)1 << 13) | base) << 19) - step * y;
    if (m < ((uint64_t)1 << 32)) { m <<= 1; if (--exp == 0) return 0; }
    return sign | ((uint32_t)exp << 23) | (uint32_t)((m >> 9) & 0x7FFFFFu);
}
static inline uint32_t g_recip(uint32_t a)
{
    const uint32_t exp = (a >> 23) & 0xFFu, rexp = exp == 0u ? 255u : exp >= 253u ? 0u : 253u - exp;
    return g_fi(a, (a & 0x80000000u) | rexp << 23 | (spu_frest_fraction_lut[(a >> 18) & 0x1Fu] & 0x7FFFFFu));
}
static inline uint32_t g_rsq(uint32_t a)
{
    const uint32_t exp = (a >> 23) & 0xFFu, rexp = exp == 0u ? 0xFFu : 190u - (exp + 1u) / 2u;
    return g_fi(a, rexp << 23 | (spu_frsqest_fraction_lut[(a >> 18) & 0x3Fu] & 0x7FFFFFu));
}
/* the SPU's multiply-add rounds once: with FMA3 (the AVX2 module) one fused instruction, bit-exact under the
 * threads' round-to-zero; without it (the SSE4.1 module) the product of two floats is exact in a double, so one
 * double add then the float conversion is within an ulp (bit-exact on every recorded call), ~2x slower */
#if defined(__FMA__) && !defined(G_FMA_FLOAT)
static inline uint32_t g_fma(uint32_t a, uint32_t b, uint32_t c)
{ return g_U(_mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(g_F(a)), _mm_set_ss(g_F(b)), _mm_set_ss(g_F(c))))); }
static inline uint32_t g_fms(uint32_t a, uint32_t b, uint32_t c)
{ return g_U(_mm_cvtss_f32(_mm_fmsub_ss(_mm_set_ss(g_F(a)), _mm_set_ss(g_F(b)), _mm_set_ss(g_F(c))))); }
static inline uint32_t g_fnms(uint32_t a, uint32_t b, uint32_t c)
{ return g_U(_mm_cvtss_f32(_mm_fnmadd_ss(_mm_set_ss(g_F(a)), _mm_set_ss(g_F(b)), _mm_set_ss(g_F(c))))); }
#elif !defined(G_FMA_FLOAT)
static inline uint32_t g_fma(uint32_t a, uint32_t b, uint32_t c) { return g_U((float)((double)g_F(a) * g_F(b) + g_F(c))); }
static inline uint32_t g_fms(uint32_t a, uint32_t b, uint32_t c) { return g_U((float)((double)g_F(a) * g_F(b) - g_F(c))); }
static inline uint32_t g_fnms(uint32_t a, uint32_t b, uint32_t c) { return g_U((float)(g_F(c) - (double)g_F(a) * g_F(b))); }
#else
static inline uint32_t g_fma(uint32_t a, uint32_t b, uint32_t c) { return g_U(g_F(a) * g_F(b) + g_F(c)); }
static inline uint32_t g_fms(uint32_t a, uint32_t b, uint32_t c) { return g_U(g_F(a) * g_F(b) - g_F(c)); }
static inline uint32_t g_fnms(uint32_t a, uint32_t b, uint32_t c) { return g_U(g_F(c) - g_F(a) * g_F(b)); }
#endif
static inline void g_sws(uint8_t* stk, uint32_t a, uint32_t o, uint32_t v)
{ a = ((a & ~15u) + o) & ~3u; if (a > G_STK - 4) return; v = __builtin_bswap32(v); memcpy(stk + a, &v, 4); }
static inline void g_wwu(uint8_t* L, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(L + (a & 0x3FFFCu), &v, 4); }
/* quadword bit shifts by 0..7 bits (rotqbi / shlqbi / rotqmbi and their immediate forms): word j of the result */
static inline uint32_t g_qbits(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, int kind, uint32_t c, int j)
{
    const uint64_t hi = (uint64_t)a0 << 32 | a1, lo = (uint64_t)a2 << 32 | a3;
    uint64_t rh, rl;
    if (kind == 0) { c &= 7; rh = c ? hi << c | lo >> (64 - c) : hi; rl = c ? lo << c | hi >> (64 - c) : lo; }        /* rotate left */
    else if (kind == 1) { c &= 7; rh = c ? hi << c | lo >> (64 - c) : hi; rl = lo << c; }                              /* shift left */
    else { c = (0u - c) & 7; rl = c ? lo >> c | hi << (64 - c) : lo; rh = hi >> c; }                                    /* shift right */
    return (uint32_t)(j == 0 ? rh >> 32 : j == 1 ? rh : j == 2 ? rl >> 32 : rl);
}
#define g_qb_rotqb(a0, a1, a2, a3, c, j) g_qbits(a0, a1, a2, a3, 0, c, j)
#define g_qb_shlqb(a0, a1, a2, a3, c, j) g_qbits(a0, a1, a2, a3, 1, c, j)
#define g_qb_rotqmb(a0, a1, a2, a3, c, j) g_qbits(a0, a1, a2, a3, 2, c, j)
