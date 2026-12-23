/* job218_clip.h -- animation clips for job218.c: one clip sampled at a time into a pose, and two poses blended.
 * A clip ("EA05", big-endian, read where it lies): a header with the constant tracks and the joint list of each kind of
 * track, and frame sets {the values at the first frame, a bit per track and frame "a key here", the keys between, the
 * values at the last frame}. Kinds: rotations (48 bits: the three smaller components), places and scales (three
 * numbers of a width given per track), float channels. */
#ifndef JOB218_CLIP_H
#define JOB218_CLIP_H
#include "job218_ops.h"
#include "job218_wide.h"

typedef struct { jnt* j; float* ch; uint8_t *jw, *cw; uint32_t nj, nch; int full; } pose;    /* full: every weight is 255; jw / cw: a weight byte per joint / channel; j and ch hold one spare behind them */

SI uint64_t RQ(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return __builtin_bswap64(v); }
/* the 8 bytes at p of data that ends at `end`: what is past it reads as 0 */
SI uint64_t RQe(const uint8_t* p, const uint8_t* end)
{
    if (__builtin_expect(p + 8 <= end, 1)) return RQ(p);
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | (p + i < end ? p[i] : 0);
    return v;
}
SI uint32_t bits32(const uint8_t* p, uint32_t at, const uint8_t* end) { return (uint32_t)((RQe(p + (at >> 3), end) << (at & 7)) >> 32); }   /* 32 bits from bit `at` */
SI float fbits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* The game's quick root and reciprocal (about 12 good bits): straight pieces {start, 2^32 x fall}. Its slerp uses them as they
 * are, and the blended rotations carry that error, so the exact forms would give a visibly equal but different pose. */
static const float s_qroot[64][2] = {
    {1.4140625f, 352}, {1.413330078125f, 340}, {1.371826171875f, 317}, {1.371826171875f, 317}, {1.3331298828125f, 291}, {1.3331298828125f, 291}, {1.297607421875f, 269}, {1.297607421875f, 269},
    {1.2647705078125f, 249}, {1.2647705078125f, 249}, {1.234375f, 233}, {1.234375f, 233}, {1.2059326171875f, 217}, {1.2059326171875f, 217}, {1.179443359375f, 203}, {1.179443359375f, 203},
    {1.1546630859375f, 192}, {1.1546630859375f, 192}, {1.1312255859375f, 179}, {1.1312255859375f, 179}, {1.109375f, 170}, {1.109375f, 170}, {1.088623046875f, 161}, {1.088623046875f, 161},
    {1.0689697265625f, 152}, {1.0689697265625f, 152}, {1.0504150390625f, 145}, {1.0504150390625f, 145}, {1.03271484375f, 137}, {1.03271484375f, 137}, {1.0159912109375f, 131}, {1.0159912109375f, 131},
    {1.9998779296875f, 500}, {1.99853515625f, 478}, {1.940185546875f, 456}, {1.9393310546875f, 442}, {1.8853759765625f, 412}, {1.8853759765625f, 412}, {1.8350830078125f, 380}, {1.8350830078125f, 380},
    {1.7886962890625f, 353}, {1.7886962890625f, 353}, {1.74560546875f, 329}, {1.74560546875f, 329}, {1.7054443359375f, 307}, {1.7054443359375f, 307}, {1.66796875f, 287}, {1.66796875f, 287},
    {1.6329345703125f, 271}, {1.6329345703125f, 271}, {1.599853515625f, 254}, {1.599853515625f, 254}, {1.56884765625f, 240}, {1.56884765625f, 240}, {1.53955078125f, 228}, {1.53955078125f, 228},
    {1.51171875f, 215}, {1.51171875f, 215}, {1.4854736328125f, 204}, {1.4854736328125f, 204}, {1.4605712890625f, 195}, {1.4605712890625f, 195}, {1.436767578125f, 186}, {1.436767578125f, 186} };
static const float s_qrcp[32][2] = {
    {1.999755859375f, 992}, {1.9962158203125f, 934}, {1.8822021484375f, 882}, {1.879150390625f, 832}, {1.777587890625f, 786}, {1.775146484375f, 746}, {1.68408203125f, 708}, {1.681884765625f, 672},
    {1.599853515625f, 638}, {1.59814453125f, 610}, {1.523681640625f, 580}, {1.5220947265625f, 554}, {1.4544677734375f, 530}, {1.4530029296875f, 506}, {1.3912353515625f, 484}, {1.39013671875f, 466},
    {1.333251953125f, 446}, {1.3321533203125f, 428}, {1.2799072265625f, 410}, {1.2791748046875f, 398}, {1.2305908203125f, 374}, {1.2305908203125f, 374}, {1.1849365234375f, 346}, {1.1849365234375f, 346},
    {1.1427001953125f, 323}, {1.1427001953125f, 323}, {1.103271484375f, 301}, {1.103271484375f, 301}, {1.0665283203125f, 282}, {1.0665283203125f, 282}, {1.0321044921875f, 263}, {1.0321044921875f, 263} };
SI v4 pieces(const float (*T)[2], __m128i i, __m128i bits)
{
    const __m128 a = _mm_loadh_pi(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)T[_mm_cvtsi128_si32(i)])), (const __m64*)T[_mm_extract_epi32(i, 1)]);
    const __m128 b = _mm_loadh_pi(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)T[_mm_extract_epi32(i, 2)])), (const __m64*)T[_mm_extract_epi32(i, 3)]);
    const v4 y = mul4(_mm_cvtepi32_ps(_mm_and_si128(bits, _mm_set1_epi32(0x7FFFF))), F1(2.3283064365386963e-10f));
    return nmad(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)), y, _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
}
SI v4 qroot4(v4 x)      /* ~ 1 / sqrt(x), x > 0 */
{
    const __m128i b = _mm_castps_si128(x), e = _mm_srli_epi32(b, 23);
    return mul4(pieces(s_qroot, _mm_and_si128(_mm_srli_epi32(b, 18), _mm_set1_epi32(63)), b),
                _mm_castsi128_ps(_mm_slli_epi32(_mm_sub_epi32(_mm_set1_epi32(190), _mm_srli_epi32(_mm_add_epi32(e, _mm_set1_epi32(1)), 1)), 23)));
}
SI v4 qrcp4(v4 x)       /* ~ 1 / x, x > 0 */
{
    const __m128i b = _mm_castps_si128(x), e = _mm_srli_epi32(b, 23);
    return mul4(pieces(s_qrcp, _mm_and_si128(_mm_srli_epi32(b, 18), _mm_set1_epi32(31)), b), _mm_castsi128_ps(_mm_slli_epi32(_mm_sub_epi32(_mm_set1_epi32(253), e), 23)));
}
SI v4 qsin4(v4 x)
{
    const v4 x2 = mul4(x, x);
    v4 p = mad(F1(0x1.71729Ep-19f), x2, F1(-0x1.A01806p-13f));
    p = mad(mad(mad(p, x2, F1(0x1.11110Ep-7f)), x2, F1(-0x1.555556p-3f)), x2, F1(1));
    return mul4(p, x);
}
/* four rotations at once (component k of the four in [k]): a to b by s, the short way; nearly equal ones straight */
SI void slerp4(const v4 a[4], const v4 b[4], v4 s, v4 o[4])
{
    const v4 one = F1(1), d = mad(a[3], b[3], mad(a[2], b[2], mad(a[1], b[1], mul4(a[0], b[0])))), oms = sub4(one, s);
    const v4 sg = _mm_and_ps(_mm_cmplt_ps(d, _mm_setzero_ps()), F1(-0.0f)), ad = _mm_xor_ps(d, sg);
    const v4 lin = _mm_cmpgt_ps(ad, F1(0x1.FF7CEEp-1f));
    v4 ka = oms, kb = s;
    if (_mm_movemask_ps(lin) != 15) {
        const v4 p = nmad(ad, nmad(ad, nmad(ad, mul4(ad, F1(0x1.9B0724p-5f)), F1(0x1.6C753Cp-4f)), F1(0x1.B77F94p-3f)), F1(0x1.921FB4p+0f));
        const v4 y = qroot4(_mm_blendv_ps(sub4(one, ad), one, lin)), th = mul4(p, nmad(y, ad, y));
        const v4 r = qrcp4(_mm_blendv_ps(qsin4(th), one, lin));
        ka = _mm_blendv_ps(mul4(qsin4(mul4(oms, th)), r), oms, lin);
        kb = _mm_blendv_ps(mul4(qsin4(mul4(s, th)), r), s, lin);
    }
    for (int k = 0; k < 4; k++) o[k] = mad(_mm_xor_ps(b[k], sg), kb, mul4(a[k], ka));
}
SI v4 mix(v4 a, v4 b, v4 t) { return nmad(a, t, mad(b, t, a)); }

/* ---- the tracks ---- */
typedef struct { const uint8_t *keys, *end; uint32_t n, f; float frac; } span;      /* the frame set's key bits, its end, its frames, the frame before the time, how far past it */
typedef struct { uint32_t in, all; float t; } keypos;                         /* keys before the time, in all; the share between the two around it */
SI keypos find_key(const span* s, uint32_t bit)
{
    keypos k; uint32_t prev, next;
    if (s->n <= 56) {
        const uint64_t w = RQe(s->keys + (bit >> 3), s->end) << (bit & 7), upto = s->f ? ~0ull << (64 - s->f) : 0, past = s->n ? ~0ull >> s->n : ~0ull;
        const uint64_t lo = w & upto, hi = (w & ~upto) | past;
        k.in = (uint32_t)__builtin_popcountll(lo); k.all = (uint32_t)__builtin_popcountll(w & ~past);
        prev = lo ? 64 - (uint32_t)__builtin_ctzll(lo) : 0; next = (uint32_t)__builtin_clzll(hi) + 1;
    } else {
        k.in = k.all = 0; prev = 0; next = s->n + 1;
        for (uint32_t i = 0; i < s->n; i++) {
            if (!(s->keys[(bit + i) >> 3] >> (7 - ((bit + i) & 7)) & 1)) continue;
            k.all++;
            if (i < s->f) { k.in++; prev = i + 1; } else if (next == s->n + 1) next = i + 1;
        }
    }
    const float a = (float)(int)(s->f - prev), b = (float)(int)(next - s->f);
    k.t = (s->frac + a) * (1.0f / (a + b));
    return k;
}
/* the fourth component goes where `at` says: 0 (w a b c), 1 (a w b c), 2 (a b w c), 3 (a b c w) */
SI v4 put_fourth(v4 abcw, uint32_t at)
{
#define T4(i) 4 * i, 4 * i + 1, 4 * i + 2, 4 * i + 3
    static const uint8_t to[4][16] = { { T4(3), T4(0), T4(1), T4(2) }, { T4(0), T4(3), T4(1), T4(2) }, { T4(0), T4(1), T4(3), T4(2) }, { T4(0), T4(1), T4(2), T4(3) } };
#undef T4
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(abcw), _mm_loadu_si128((const __m128i*)to[at & 3])));
}
/* four packed rotations, component k of the four in o[k] */
SI void quats48(const uint8_t* const p[4], v4 o[4])
{
    const __m128i W_ = _mm_setr_epi32((int)RW(p[0] + 2), (int)RW(p[1] + 2), (int)RW(p[2] + 2), (int)RW(p[3] + 2)), m = _mm_set1_epi32(0x7FFF);
    const __m128i ai = _mm_setr_epi32((int)RU(p[0]), (int)RU(p[1]), (int)RU(p[2]), (int)RU(p[3]));
    const __m128i bi = _mm_and_si128(_mm_srli_epi32(W_, 17), m), ci = _mm_and_si128(_mm_srli_epi32(W_, 2), m);
    const v4 u = F1(0x1p-15f), r2 = F1(0x1.6A09E6p+0f), h = F1(-0x1.6A09E6p-1f);
    const v4 a = mad(mul4(_mm_cvtepi32_ps(ai), u), r2, h), b = mad(mul4(_mm_cvtepi32_ps(bi), u), r2, h), c = mad(mul4(_mm_cvtepi32_ps(ci), u), r2, h);
    const v4 d = _mm_sqrt_ps(_mm_max_ps(nmad(c, c, nmad(b, b, nmad(a, a, F1(1)))), _mm_setzero_ps()));
    /* the fourth to its place: bit 1 of the number to the sign: 2 or 3; bit 0: 1 or 3 */
    const v4 hi = _mm_castsi128_ps(_mm_slli_epi32(W_, 30)), lo = _mm_castsi128_ps(_mm_slli_epi32(W_, 31));
    const v4 x = _mm_blendv_ps(d, a, lo), y = _mm_blendv_ps(a, d, lo), z = _mm_blendv_ps(d, c, lo), w = _mm_blendv_ps(c, d, lo);
    o[0] = _mm_blendv_ps(x, a, hi); o[1] = _mm_blendv_ps(y, b, hi); o[2] = _mm_blendv_ps(b, z, hi); o[3] = _mm_blendv_ps(c, w, hi);
}
/* a number of 1 sign, e exponent and m mantissa bits, or (e == 0) m bits over 2^m - 1 */
typedef struct { uint32_t s, e, m, w; } width;
SI void widths(uint32_t d, width f[3])
{
    f[0].s = d >> 31; f[0].e = d >> 27 & 15; f[0].m = d >> 22 & 31; f[0].w = f[0].s + f[0].e + f[0].m;
    f[1].s = d >> 21 & 1; f[1].e = d >> 17 & 15; f[1].m = d >> 12 & 31; f[1].w = f[1].s + f[1].e + f[1].m;
    f[2].s = d >> 11 & 1; f[2].e = d >> 7 & 15; f[2].m = d >> 2 & 31; f[2].w = f[2].s + f[2].e + f[2].m;
}
SI float number(uint32_t x, const width* f)
{
    const uint32_t sign = f->s ? x >> 31 : 0; x <<= f->s;
    if (f->e) {
        const uint32_t E = x >> (32 - f->e), M = f->m ? (x << f->e) >> (32 - f->m) : 0;
        return fbits((E + 128 - (1u << (f->e - 1))) << 23 | (f->m < 24 ? M << (23 - f->m) : 0) | sign << 31);
    }
    if (!f->m) return 0;
    const int32_t v = (int32_t)(x >> (32 - f->m) | (sign ? ~0u << f->m : 0));
    return (float)v * (1.0f / (float)(0x7FFFFFFF >> (31 - f->m)));
}
SI v4 vec_at(const uint8_t* p, uint32_t bit, const width f[3], const uint8_t* end)
{
    return _mm_setr_ps(number(bits32(p, bit, end), &f[0]), number(bits32(p, bit + f[0].w, end), &f[1]), number(bits32(p, bit + f[0].w + f[1].w, end), &f[2]), 1.0f);
}
SI v4 with_fourth(v4 v) { const float s = ((1.0f - X(v) * X(v)) - Y(v) * Y(v)) - Z(v) * Z(v); return withw(v, F1(sqrf(s))); }
SI const uint8_t* six(const uint8_t* p, const uint8_t* end) { return p + 6 <= end ? p : s_none; }     /* a packed rotation's place */
SI v4* joint_of(const pose* o, const uint8_t* idx, uint32_t i, int part) { const uint32_t j = RU(idx + 2 * i); return (v4*)&o->j[j < o->nj ? j : o->nj] + part; }
SI float* chan_of(const pose* o, const uint8_t* idx, uint32_t i) { const uint32_t c = RU(idx + 2 * i); return &o->ch[c < o->nch ? c : o->nch]; }

static void fixed_turns(const pose* o, const uint8_t* p, uint32_t n, const uint8_t* idx)
{
    for (uint32_t i = 0; i < n; i += 4) {
        const uint8_t* q[4]; v4 v[4];
        for (uint32_t k = 0; k < 4; k++) q[k] = p + 6 * (i + k < n ? i + k : n - 1);
        quats48(q, v);
        _MM_TRANSPOSE4_PS(v[0], v[1], v[2], v[3]);
        for (uint32_t k = 0; k < 4 && i + k < n; k++) *joint_of(o, idx, i + k, 0) = v[k];
    }
}
static void moving_turns(const pose* o, const span* s, uint32_t bit, const uint8_t* first, const uint8_t* keys, const uint8_t* last, uint32_t n, const uint8_t* idx)
{
    for (uint32_t i = 0; i < n; i += 4) {
        const uint8_t *a[4], *b[4]; float t[4];
        for (uint32_t k = 0; k < 4; k++) {
            if (i + k >= n) { a[k] = a[k - 1]; b[k] = b[k - 1]; t[k] = 0; continue; }
            const keypos p = find_key(s, bit); bit += s->n;
            a[k] = six(p.in ? keys + 6 * (p.in - 1) : first + 6 * (i + k), s->end);
            b[k] = six(p.in == p.all ? last + 6 * (i + k) : keys + 6 * p.in, s->end);
            keys += 6 * p.all; t[k] = p.t;
        }
        v4 A[4], B[4], R[4]; quats48(a, A); quats48(b, B);
        slerp4(A, B, _mm_loadu_ps(t), R);
        _MM_TRANSPOSE4_PS(R[0], R[1], R[2], R[3]);
        for (uint32_t k = 0; k < 4 && i + k < n; k++) *joint_of(o, idx, i + k, 0) = R[k];
    }
}
static void fixed_vecs(const pose* o, int part, const uint8_t* p, uint32_t n, const uint8_t* idx, const uint8_t* d, const uint8_t* end)
{
    if (!n) return;
    width f[3]; const uint32_t D = RW(d); widths(D, f);
    const uint32_t w = f[0].w + f[1].w + f[2].w;
    for (uint32_t i = 0; i < n; i++) *joint_of(o, idx, i, part) = put_fourth(vec_at(p, i * w, f, end), D);
}
static void moving_vecs(const pose* o, int part, const span* s, uint32_t bit, const uint8_t* first, const uint8_t* keys, const uint8_t* last, uint32_t n, const uint8_t* idx, const uint8_t* d)
{
    uint32_t at = 0, k0 = 0;
    for (uint32_t i = 0; i < n; i++, bit += s->n) {
        width f[3]; const uint32_t D = RW(d + 4 * i); widths(D, f);
        const uint32_t w = f[0].w + f[1].w + f[2].w; const keypos p = find_key(s, bit);
        v4 a = p.in ? vec_at(keys, k0 + (p.in - 1) * w, f, s->end) : vec_at(first, at, f, s->end);
        v4 b = p.in == p.all ? vec_at(last, at, f, s->end) : vec_at(keys, k0 + p.in * w, f, s->end);
        if ((D & 3) != 3) { a = put_fourth(with_fourth(a), D); b = put_fourth(with_fourth(b), D); }
        *joint_of(o, idx, i, part) = one3(mix(a, b, F1(p.t)));
        k0 += p.all * w; at += w;
    }
}
static void fixed_chans(const pose* o, const uint8_t* p, uint32_t n, const uint8_t* idx, const uint8_t* d, const uint8_t* end)
{
    if (!n) return;
    width f[3]; widths(RW(d), f);
    for (uint32_t i = 0; i < n; i++) *chan_of(o, idx, i) = number(bits32(p, i * f[0].w, end), &f[0]);
}
static void moving_chans(const pose* o, const span* s, uint32_t bit, const uint8_t* first, const uint8_t* keys, const uint8_t* last, uint32_t n, const uint8_t* idx, const uint8_t* d)
{
    uint32_t at = 0, k0 = 0;
    for (uint32_t i = 0; i < n; i++, bit += s->n) {
        width f[3]; widths(RW(d + 4 * i), f);
        const uint32_t w = f[0].w; const keypos p = find_key(s, bit);
        const float a = number(p.in ? bits32(keys, k0 + (p.in - 1) * w, s->end) : bits32(first, at, s->end), &f[0]);
        const float b = number(p.in == p.all ? bits32(last, at, s->end) : bits32(keys, k0 + p.in * w, s->end), &f[0]);
        *chan_of(o, idx, i) = fmad(b, p.t, a) - a * p.t;
        k0 += p.all * w; at += w;
    }
}
SI uint32_t up4(uint32_t x) { return (x + 3) & ~3u; }
/* header H (hs bytes), frame set C (cs bytes, 16 at least; n frames, at frame f + frac) over the pose o, which holds the default
 * pose: 0 = not a clip we know, or one whose parts do not fit in it */
static int sample(const pose* o, const uint8_t* H, uint32_t hs, const uint8_t* C, uint32_t cs, uint32_t n, uint32_t f, float frac)
{
    uint32_t c[8], h[8];
    for (int i = 0; i < 8; i++) { c[i] = RU(H + 0x16 + 2 * i); h[i] = RU(C + 2 * i); }
    if ((H[0x27] & 15) != 14 || f > n || n > 128) return 0;       /* the packings every clip of the game has */
    const uint8_t *he = H + hs, *ce = C + cs;
    uint32_t at[5];                                               /* the fixed tracks' data, the widths */
    for (int i = 0; i < 5; i++) { const uint32_t v = RW(H + 0x40 + 4 * i); at[i] = v > hs ? hs : 0x40 + 4 * (uint32_t)i + v; }
    const uint32_t wide = c[7] ? 3 + c[5] + c[6] + c[7] : c[3] ? 3 + c[5] + c[6] : c[6] ? 2 + c[5] + c[6] : c[2] ? 2 + c[5] : c[5] ? 1 + c[5] : c[1] ? 1 : 0;
    if ((c[0] && at[0] + 6 * c[0] > hs) || (wide && at[4] + 4 * wide > hs)) return 0;
    for (int i = 1; i < 5; i++) if (at[i] > hs) at[i] = hs;
    const uint8_t *iR = H + 0x60, *iT = iR + 2 * ((c[0] + 7) & ~7u), *iS = iT + 2 * up4(c[1]), *iF = iS + 2 * up4(c[2]);
    const uint8_t *jR = iF + 2 * up4(c[3]), *jT = jR + 2 * up4(c[4]), *jS = jT + 2 * up4(c[5]), *jF = jS + 2 * up4(c[6]);
    const uint8_t *fR = C + 16, *fT = fR + h[0], *fS = fT + h[1], *fF = fS + h[2], *keys = fF + h[3];
    const uint8_t *kR = keys + ((n * (c[4] + c[5] + c[6] + c[7]) + 7) >> 3), *kT = kR + h[4], *kS = kT + h[5];
    const uint8_t *kF = C + up4((uint32_t)(kS - C) + h[6]), *e = C + (((uint32_t)(kF - C) + h[7] + 15) & ~15u);
    if (jF + 2 * c[7] > he) return 0;
    if (!(c[4] | c[5] | c[6] | c[7])) e = s_none;                 /* nothing moves: there is no last frame */
    else if (e + 16 > ce) return 0;
    const uint8_t *eR = e + 16, *eT = eR + RU(e), *eS = eT + RU(e + 2), *eF = eS + RU(e + 4), *d = H + at[4];
    const span s = { keys, ce, n, f, frac };
    fixed_turns(o, H + at[0], c[0], iR);
    moving_turns(o, &s, 0, fR, kR, eR, c[4], jR);
    fixed_vecs(o, 1, H + at[1], c[1], iT, d, he);
    moving_vecs(o, 1, &s, n * c[4], fT, kT, eT, c[5], jT, d + 4);
    d += 4 + 4 * c[5];
    fixed_vecs(o, 2, H + at[2], c[2], iS, d, he);
    moving_vecs(o, 2, &s, n * (c[4] + c[5]), fS, kS, eS, c[6], jS, d + 4);
    d += 4 + 4 * c[6];
    fixed_chans(o, H + at[3], c[3], iF, d, he);
    moving_chans(o, &s, n * (c[4] + c[5] + c[6]), fF, kF, eF, c[7], jF, d + 4);
    return 1;
}

/* ---- pose c into pose b by T, each joint and channel by the two poses' weight bytes (0: that pose has nothing to say) ---- */
SI v4 weights4(const uint8_t* p) { int32_t w; memcpy(&w, p, 4); return _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(w))); }
SI v4 share4(v4 wb, v4 wc, v4 T)
{
    const v4 m = _mm_max_ps(wb, wc), u = _mm_blendv_ps(mul4(T, wc), sub4(mad(T, wb, wc), wb), _mm_cmpgt_ps(wc, wb));
    return mul4(u, rcp4(m));
}
SI void weights_out(uint8_t* p, v4 wb, v4 wc, v4 s)
{
    const v4 w = mad(nmad(wb, s, mad(wc, s, wb)), F1(255.0f), F1(0.5f));
    const __m128i i = _mm_cvttps_epi32(w), b = _mm_packus_epi16(_mm_packs_epi32(i, i), i); const int32_t v = _mm_cvtsi128_si32(b);
    memcpy(p, &v, 4);
}
#define UNIT255 F1(0x1.010102p-8f)     /* a weight byte to 0 .. 1 */
static void blend(pose* b, const pose* c, float T, const uint8_t* keep01)
{
    const v4 t = F1(T), full = mul4(F1(255), UNIT255), sf = share4(full, full, t);
    const int fast = b->full && c->full;      /* both speak for everything: one share for all */
    uint8_t wf[4]; weights_out(wf, full, full, sf);
    b->full = fast;
    for (uint32_t i = 0; i < b->nj; i += 4) {
        v4 *B = (v4*)&b->j[i], *C = (v4*)&c->j[i]; uint32_t x, y; memcpy(&x, b->jw + i, 4); memcpy(&y, c->jw + i, 4);
        v4 s = sf, b0 = _mm_setzero_ps(), c0 = b0;
        const int all = fast || (x & y) == 0xFFFFFFFFu;
        if (!all) {
            const v4 wb = weights4(b->jw + i), wc = weights4(c->jw + i), ub = mul4(wb, UNIT255), uc = mul4(wc, UNIT255);
            b0 = _mm_cmpeq_ps(wb, b0); c0 = _mm_cmpeq_ps(wc, c0);
            if (_mm_movemask_ps(c0) == 15 && !_mm_movemask_ps(b0)) { weights_out(b->jw + i, ub, uc, share4(ub, uc, t)); continue; }
            s = share4(ub, uc, t);
            weights_out(b->jw + i, ub, uc, s);
        } else memcpy(b->jw + i, wf, 4);
        v4 P[4] = { B[0], B[3], B[6], B[9] }, Q[4] = { C[0], C[3], C[6], C[9] }, R[4], sj = s;
        _MM_TRANSPOSE4_PS(P[0], P[1], P[2], P[3]); _MM_TRANSPOSE4_PS(Q[0], Q[1], Q[2], Q[3]);
        slerp4(P, Q, s, R);
        _MM_TRANSPOSE4_PS(R[0], R[1], R[2], R[3]);
        for (int k = 0; k < 4; k++) {
            v4 *p = B + 3 * k, *q = C + 3 * k;
            if (!all) {
                if (_mm_movemask_ps(b0) >> k & 1) { p[0] = q[0]; p[1] = q[1]; p[2] = q[2]; continue; }
                if (_mm_movemask_ps(c0) >> k & 1) continue;
                sj = F1(((const float*)&s)[k]);
            }
            p[0] = R[k]; p[1] = mix(p[1], q[1], sj); p[2] = mix(p[2], q[2], sj);
        }
    }
    for (uint32_t i = 0; i < b->nch; i += 4) {
        const v4 wb = weights4(b->cw + i), wc = weights4(c->cw + i), ub = mul4(wb, UNIT255), uc = mul4(wc, UNIT255), s = share4(ub, uc, t);
        const v4 x = _mm_loadu_ps(b->ch + i), y = _mm_loadu_ps(c->ch + i), z = _mm_setzero_ps();
        const v4 v = _mm_blendv_ps(_mm_blendv_ps(mix(x, y, s), x, _mm_cmpeq_ps(wc, z)), y, _mm_cmpeq_ps(wb, z));
        _mm_storeu_ps(b->ch + i, v);
        for (uint32_t k = i; k < i + 4 && k < b->nch; k++) if (keep01[k] & 1) b->ch[k] = clampf(b->ch[k], 0, 1);
        weights_out(b->cw + i, ub, uc, s);
    }
}
/* ---- clip c as a layer on pose b: its difference turned on (or, minus, taken off) by T times its weight. whole: by all of
 * it, and where b has nothing to say c stands alone ---- */
SI v4 layer_weights(uint8_t* p, __m128i wb, __m128i wc, v4 b0, v4 c0, int minus, int whole)
{
    const __m128i off = _mm_castps_si128(_mm_or_ps(whole ? _mm_setzero_ps() : b0, minus ? _mm_or_ps(b0, c0) : _mm_setzero_ps()));
    const __m128i w = _mm_andnot_si128(off, _mm_min_epi32(_mm_add_epi32(wb, wc), _mm_set1_epi32(255)));
    const int32_t v = _mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(w, w), w)); memcpy(p, &v, 4);
    return whole ? b0 : _mm_setzero_ps();
}
SI __m128i wbytes(const uint8_t* p) { int32_t w; memcpy(&w, p, 4); return _mm_cvtepu8_epi32(_mm_cvtsi32_si128(w)); }
static void layer(pose* b, const pose* c, float T, int minus, int whole, const uint8_t* fl)
{
    const v4 z = _mm_setzero_ps(), k255 = F1(1.0f / 255.0f), sg = minus ? F1(-0.0f) : z;
    b->full = b->full && c->full;
    for (uint32_t i = 0; i < b->nj; i += 4) {
        v4 *B = (v4*)&b->j[i], *C = (v4*)&c->j[i];
        const __m128i wb = wbytes(b->jw + i), wc = wbytes(c->jw + i);
        const v4 b0 = _mm_castsi128_ps(_mm_cmpeq_epi32(wb, _mm_setzero_si128())), c0 = _mm_castsi128_ps(_mm_cmpeq_epi32(wc, _mm_setzero_si128()));
        const v4 s = whole ? F1(1) : mul4(F1(T), mul4(_mm_cvtepi32_ps(wc), k255)), alone = layer_weights(b->jw + i, wb, wc, b0, c0, minus, whole);
        v4 P[4], D[4], R[4], cq[4];
        for (int k = 0; k < 4; k++) { cq[k] = minus ? conj4(C[3 * k]) : C[3 * k]; P[k] = B[3 * k]; D[k] = minus ? qmul(cq[k], P[k]) : qmul(P[k], cq[k]); }
        _MM_TRANSPOSE4_PS(P[0], P[1], P[2], P[3]); _MM_TRANSPOSE4_PS(D[0], D[1], D[2], D[3]);
        slerp4(P, D, s, R);
        _MM_TRANSPOSE4_PS(R[0], R[1], R[2], R[3]);
        for (int k = 0; k < 4; k++) {
            v4* p = B + 3 * k; const v4 ct = xyz0(_mm_xor_ps(C[3 * k + 1], sg)), cs = minus ? rcp4(C[3 * k + 2]) : C[3 * k + 2], sk = F1(((const float*)&s)[k]);
            if (_mm_movemask_ps(alone) >> k & 1) { p[0] = cq[k]; p[1] = ct; p[2] = cs; }
            else if (!(_mm_movemask_ps(c0) >> k & 1)) { p[0] = R[k]; p[1] = mix(p[1], add4(ct, p[1]), sk); p[2] = mix(p[2], mul4(cs, p[2]), sk); }
        }
    }
    for (uint32_t i = 0; i < b->nch; i++) {       /* a channel with flag bit 1 takes the greater (minus: the smaller) of the two */
        const float x = b->ch[i], y = c->ch[i], yy = minus && !(fl[i] & 2) ? -y : y; const uint32_t wb = b->cw[i], wc = c->cw[i];
        float v = wb && wc && fl[i] & 2 ? ((x > y) != minus ? x : y) : fmad(yy, whole ? 1.0f : T * ((float)(int)wc * (1.0f / 255.0f)), x);
        if (!wc) v = x;
        if (!wb && whole) v = yy;
        b->ch[i] = fl[i] & 1 ? (v > 1 ? 1 : v > 0 ? v : 0) : v;
        b->cw[i] = (uint8_t)((!wb && !whole) || ((!wb || !wc) && minus) ? 0 : wb + wc > 255 ? 255 : wb + wc);
    }
}
/* ---- the game's touches on one clip's pose: {-, u16 n}, n x {u8 how, u8 what, s16 joint, ...}. how 0: {by, around}: the distance
 * to `around` times `by`; 1: {more}; 2: {u32 n, n x {size, beats a second}}: waves, their mean. what 0-2 scale x y z, 3-5 angle x y z (how 1, 2:
 * as a turn on top), 6-8 place x y z ---- */
static float touched(const uint8_t** e, const uint8_t* end, float v, int32_t now)
{
    const uint8_t* p = *e;
    if (p[0] == 0) { *e = p + 12; return (v - RF(p + 8)) * RF(p + 4) + RF(p + 8); }
    if (p[0] == 1) { *e = p + 8; return v + RF(p + 4); }
    if (p[0] == 2) {
        uint32_t n = RW(p + 4); float sum = 0;
        p += 8;
        if (n > (size_t)(end - p) / 8) n = (uint32_t)((end - p) / 8);
        for (uint32_t i = 0; i < n; i++, p += 8) { float s, c; sincos1((float)now * 6.28318501f * (RF(p + 4) * 0.000694444403f), &s, &c); sum = fmad(RF(p), s, sum); }
        *e = p;
        return n ? v + sum / (float)(int32_t)n : v;
    }
    return v;
}
SI v4 turn_of(v4 r)                         /* a turn about r by its length */
{
    const float l = len3(r);
    return 1e-4f > l ? IDQ : quat_aa(xyz0(scale(r, 1.0f / l)), l * 0.5f);
}
static void touches(const pose* o, const uint8_t* p, const uint8_t* end, int32_t now)
{
    if (p + 16 > end) return;
    uint32_t n = RW(p) & 0xFFFF; int32_t j = -1; jnt* J = NULL; int turning = 0; float a[4] = { 0 }, more[4] = { 0 };
    p += 4;
    for (uint32_t i = 0; i <= n; i++) {
        if (p + 12 > end) n = i;                  /* (a list that runs out of its data ends there) */
        if (turning && (i == n || RH(p + 2) != j)) { J->q = norm4(qmul(euler2q(a[0], a[1], a[2]), turn_of(_mm_loadu_ps(more)))); turning = 0; }
        if (i == n || p[0] > 2) break;
        const uint32_t what = p[1]; const int how = p[0];
        if (!J || RH(p + 2) != j) { j = RH(p + 2); J = &o->j[(uint32_t)j < o->nj ? (uint32_t)j : o->nj]; }
        if (what >= 3 && what <= 5) {
            if (!turning) { turning = 1; q2euler(J->q, a); more[0] = more[1] = more[2] = 0; }
            float* x = (how ? more : a) + what - 3;
            *x = wrap_pi(touched(&p, end, *x, now));
        } else {
            float none = 0, *x = what > 8 ? &none : (float*)(what < 3 ? &J->s : &J->t) + what % 3;
            *x = touched(&p, end, *x, now);
        }
    }
}
/* ---- the rig's touches on a sampled clip ---- */
/* pairs {u16 left, u16 right, 4 lanes {turn: bit 7 negated, bits 4-5 which component; place: bit 3, bits 0-1}} change places */
SI v4 pick(v4 v, __m128i which, __m128i flip)
{
    const __m128i c = _mm_add_epi32(_mm_mullo_epi32(which, _mm_set1_epi32(0x04040404)), _mm_set1_epi32(0x03020100));
    return _mm_castsi128_ps(_mm_xor_si128(_mm_shuffle_epi8(_mm_castps_si128(v), c), _mm_slli_epi32(flip, 31)));
}
static void mirror(const pose* o, const uint8_t* e, uint32_t n)
{
    const __m128i m3 = _mm_set1_epi32(3), m1 = _mm_set1_epi32(1);
    for (; n--; e += 8) {
        const uint32_t i = RU(e), k = RU(e + 2);
        if (i >= o->nj || k >= o->nj) continue;
        int32_t fw; memcpy(&fw, e + 4, 4);
        const __m128i f = _mm_cvtepu8_epi32(_mm_cvtsi32_si128(fw));
        const __m128i qc = _mm_and_si128(_mm_srli_epi32(f, 4), m3), qf = _mm_srli_epi32(f, 7), tc = _mm_and_si128(f, m3), tf = _mm_and_si128(_mm_srli_epi32(f, 3), m1);
        const jnt a = o->j[i], b = o->j[k];
        o->j[i].q = pick(b.q, qc, qf); o->j[i].t = pick(b.t, tc, tf); o->j[i].s = b.s;
        o->j[k].q = pick(a.q, qc, qf); o->j[k].t = pick(a.t, tc, tf); o->j[k].s = a.s;
        const uint8_t w = o->jw[i]; o->jw[i] = o->jw[k]; o->jw[k] = w;
    }
}
/* {u16 channel, u8 n on, u8 n off, 6 x s16 joint on, 2 x s16 off}: the channel becomes 0 or 1 and silences the joints of its list */
static void switches(pose* o, const uint8_t* rig, const uint8_t* end)
{
    const uint32_t n = RU(rig + 24); const uint8_t* e = rig + 26 + RU(rig + 26);
    for (uint32_t i = 0; i < n && e + 20 <= end; i++, e += 20) {
        float* c = &o->ch[RU(e) < o->nch ? RU(e) : o->nch];
        const int off = 0.99f > *c; const uint32_t most = off ? 2 : 6, l_ = off ? e[3] : e[2], k = l_ < most ? l_ : most; const uint8_t* l = e + (off ? 16 : 4);
        for (uint32_t j = 0; j < k; j++) if (RU(l + 2 * j) < o->nj) { o->jw[RU(l + 2 * j)] = 0; o->full = 0; }
        *c = off ? 0.0f : 1.0f;
    }
}
/* {1, -, -, u8 negate, u16 channel, u16 channel} until 0: the two change places (one channel twice: negated) */
static int swaps(const pose* o, const uint8_t* e, const uint8_t* end)
{
    for (; e + 8 <= end && e[0] == 1; e += 8) {
        const uint32_t a = RU(e + 4), b = RU(e + 6);
        if (a >= o->nch || b >= o->nch) continue;
        const float sg = a == b || e[3] ? -1.0f : 1.0f, x = o->ch[a], y = o->ch[b];
        o->ch[a] = y * sg; o->ch[b] = x * sg;
        const uint8_t w = o->cw[a]; o->cw[a] = o->cw[b]; o->cw[b] = w;
    }
    return e < end && e[0] == 0;
}
#endif
