/* natives/main: no NaN or infinity out of the PC code (2026-12-19, the rule since the melee restart, job 218).
 *
 * 1. PS3_PC_MAIN2_NANCHECK=1 (g_nanCheck): each group's PC code looks at the floats it writes (guest memory, results)
 *    and reports a NaN or an infinity with nanHitAt: one log line per (function, field), a count per group every
 *    ~10 s ([main2-nan] lines). Off (the default) every check is one well-predicted test of a global.
 * 2. The PS3's own float rules where they differ from SSE, for the code that copies a VMX or FPU op:
 *    - vmaxfp / vminfp: a NaN operand wins (vA's when both are), made quiet; max(+0, -0) = +0, min(+0, -0) = -0.
 *      SSE's max / min give the 2nd operand when either is NaN, and the 2nd of two zeros.
 *    - an op with a NaN operand gives the first NaN operand, made quiet: VMX in the order vA, vB, vC
 *      (vmaddfp vD = vA * vC + vB), the FPU in the order frA, frB, frC. SSE gives the first operand of the
 *      instruction it happens to use (and an FMA's order differs again).
 *    - a NaN made from numbers (inf - inf, 0 * inf, 0 / 0) is 0x7FC00000 on the PS3, 0xFFC00000 on x86.
 *    - VMX (VSCR NJ = 1): denormal inputs and results are zero (the sign kept). The FPU keeps denormals.
 *    These cost a few instructions each; code whose NaN bits nobody reads (a NaN is a fault either way: the check
 *    above reports it) may leave them out, and says so where it does.
 *
 * What is looked at without code of its own: main_thread.cpp's table (v2, f1 and the memory each row names, for every
 * row), the broadphase's box records (0x4E71AC). Groups 4 and 5 (containers.cpp), pass_build_jobs, the phase lists
 * and the read-ahead write no floats. */
#pragma once
#include "game_memory.h"

namespace game {

extern bool g_nanCheck;                                          /* PS3_PC_MAIN2_NANCHECK (main_thread.cpp sets it) */

/* group: the kGroups index of main_thread.cpp (1 broadphase .. 14 script VM); fn and field: string literals (the
 * pair is the key of the once-only log line); at: the guest address (0: a register or a value); bits: the float */
void nanHitAt(int group, const char* fn, const char* field, Addr at, uint32_t bits);

PC_INLINE bool nanBits(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u; }   /* NaN or infinity */

/* n floats (big-endian, as the game keeps them) at a */
PC_INLINE void nanFloats(int group, const char* fn, const char* field, Addr a, uint32_t n)
{
    if (__builtin_expect(!g_nanCheck, 1)) return;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t b = load32(a + 4 * k);
        if (nanBits(b)) { nanHitAt(group, fn, field, a + 4 * k, b); return; }
    }
}
/* n vectors at a (16-byte aligned, as storeVec writes them) */
PC_INLINE void nanVecs(int group, const char* fn, const char* field, Addr a, uint32_t n) { nanFloats(group, fn, field, a & ~15u, 4 * n); }
/* the same, for the lanes in mask (bit k = lane k: vectors whose other lanes hold integers) */
PC_INLINE void nanVecLanes(int group, const char* fn, const char* field, Addr a, uint32_t mask)
{
    if (__builtin_expect(!g_nanCheck, 1)) return;
    for (uint32_t k = 0; k < 4; k++)
        if ((mask >> k) & 1) {
            const uint32_t b = load32((a & ~15u) + 4 * k);
            if (nanBits(b)) { nanHitAt(group, fn, field, (a & ~15u) + 4 * k, b); return; }
        }
}
/* n floats the code holds as host words (ops handed to the renderer: gfx_ops.h) */
PC_INLINE void nanWords(int group, const char* fn, const char* field, const uint32_t* w, uint32_t n)
{
    if (__builtin_expect(!g_nanCheck, 1)) return;
    for (uint32_t k = 0; k < n; k++)
        if (nanBits(w[k])) { nanHitAt(group, fn, field, 0, w[k]); return; }
}
/* a value the code holds (a register result, a float it hands to the game) */
PC_INLINE void nanValue(int group, const char* fn, const char* field, float x)
{
    if (__builtin_expect(!g_nanCheck, 1) || __builtin_isfinite(x)) return;
    uint32_t b; memcpy(&b, &x, 4);
    nanHitAt(group, fn, field, 0, b);
}
PC_INLINE void nanVec(int group, const char* fn, const char* field, Vec v)
{
    if (__builtin_expect(!g_nanCheck, 1)) return;
    const int bad = _mm_movemask_ps(_mm_cmpeq_ps(_mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7F800000))), _mm_castsi128_ps(_mm_set1_epi32(0x7F800000))));
    if (bad) { alignas(16) uint32_t w[4]; _mm_store_si128((__m128i*)w, _mm_castps_si128(v)); nanHitAt(group, fn, field, 0, w[__builtin_ctz(bad)]); }
}

/* ---- the PS3's float rules (see the top) ---- */
/* VSCR NJ = 1: denormals are zero (the sign kept) */
PC_INLINE Vec ps3Flush(Vec v)
{
    const Vec sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u));
    const Vec tiny = _mm_and_ps(_mm_cmplt_ps(_mm_andnot_ps(sign, v), _mm_castsi128_ps(_mm_set1_epi32(0x00800000))), _mm_cmpord_ps(v, v));
    return _mm_blendv_ps(v, _mm_and_ps(v, sign), tiny);
}

PC_INLINE Vec ps3Quiet(Vec v) { return _mm_or_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x00400000))); }
PC_INLINE Vec ps3IsNan(Vec v) { return _mm_cmpunord_ps(v, v); }
/* r computed by SSE from operands a, b, c (in the PS3's order of precedence; pass a again for fewer): NaN lanes made
 * as the PS3 makes them */
PC_INLINE Vec ps3NanPick(Vec r, Vec a, Vec b, Vec c)
{
    const Vec na = ps3IsNan(a), nb = ps3IsNan(b), nc = ps3IsNan(c);
    const Vec any = _mm_or_ps(_mm_or_ps(na, nb), _mm_or_ps(nc, ps3IsNan(r)));
    if (__builtin_expect(!_mm_movemask_ps(any), 1)) return r;
    Vec n = _mm_castsi128_ps(_mm_set1_epi32(0x7FC00000));        /* made from numbers */
    n = _mm_blendv_ps(n, ps3Quiet(c), nc);
    n = _mm_blendv_ps(n, ps3Quiet(b), nb);
    n = _mm_blendv_ps(n, ps3Quiet(a), na);
    return _mm_blendv_ps(r, n, any);
}
/* The VMX helpers flush as the lift does (engine/runtime/ppu/ppu_vmx_sse.h, VSCR NJ = 1): vmaxfp / vminfp only
 * their result (no input flush), the arithmetic its inputs and its result */
PC_INLINE Vec ps3Max(Vec a, Vec b)                               /* vmaxfp */
{
    const Vec r = _mm_blendv_ps(_mm_max_ps(a, b), _mm_and_ps(a, b), _mm_cmpeq_ps(a, b));
    return ps3Flush(ps3NanPick(r, a, b, a));
}
PC_INLINE Vec ps3Min(Vec a, Vec b)                               /* vminfp */
{
    const Vec r = _mm_blendv_ps(_mm_min_ps(a, b), _mm_or_ps(a, b), _mm_cmpeq_ps(a, b));
    return ps3Flush(ps3NanPick(r, a, b, a));
}
PC_INLINE Vec ps3Add(Vec a, Vec b) { a = ps3Flush(a); b = ps3Flush(b); return ps3Flush(ps3NanPick(_mm_add_ps(a, b), a, b, a)); }     /* vaddfp */
PC_INLINE Vec ps3Sub(Vec a, Vec b) { a = ps3Flush(a); b = ps3Flush(b); return ps3Flush(ps3NanPick(_mm_sub_ps(a, b), a, b, a)); }     /* vsubfp */
/* vmaddfp vD = vA * vC + vB: the lift fuses it where the module has FMA (v3) and does not on v2; so does this */
PC_INLINE Vec ps3Madd(Vec a, Vec c, Vec b)
{
    a = ps3Flush(a); b = ps3Flush(b); c = ps3Flush(c);
#if defined(__FMA__)
    const Vec r = _mm_fmadd_ps(a, c, b);
#else
    const Vec r = _mm_add_ps(_mm_mul_ps(a, c), b);
#endif
    return ps3Flush(ps3NanPick(r, a, b, c));
}
/* vnmsubfp vD = -(vA * vC - vB) */
PC_INLINE Vec ps3Nmsub(Vec a, Vec c, Vec b)
{
    a = ps3Flush(a); b = ps3Flush(b); c = ps3Flush(c);
#if defined(__FMA__)
    const Vec r = _mm_fnmadd_ps(a, c, b);
#else
    const Vec r = _mm_sub_ps(b, _mm_mul_ps(a, c));
#endif
    return ps3Flush(ps3NanPick(r, a, b, c));
}
/* scalars (the FPU, in single precision): the same choice of NaN */
PC_INLINE float ps3NanPick(float r, float a, float b, float c)
{
    if (__builtin_expect(r == r && a == a && b == b && c == c, 1)) return r;
    uint32_t w;
    if (a != a) memcpy(&w, &a, 4);
    else if (b != b) memcpy(&w, &b, 4);
    else if (c != c) memcpy(&w, &c, 4);
    else w = 0x7FC00000u;
    w |= 0x00400000u;
    float f; memcpy(&f, &w, 4);
    return f;
}
PC_INLINE float ps3Max(float a, float b) { return ps3NanPick(a > b ? a : a < b ? b : (a == 0.0f ? (__builtin_signbit(a) ? b : a) : a), a, b, a); }
PC_INLINE float ps3Min(float a, float b) { return ps3NanPick(a < b ? a : a > b ? b : (a == 0.0f ? (__builtin_signbit(a) ? a : b) : a), a, b, a); }

}  // namespace game
