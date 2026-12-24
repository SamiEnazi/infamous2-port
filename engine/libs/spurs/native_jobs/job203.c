/* job203.c -- job module 203 (jobmod_34160255ce5d_e61a0, the see-through effects' draw list) as one PC function
 * (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * One job: the sprites of the frame's effects that share a shader (fire, smoke, sparks), in batches. It sorts the
 * batches far to near and writes the RSX commands that draw them: the batch's textures, its material's shader
 * constants, blending, the vertex layout and the draw. A batch whose sprites reach behind the next batch is cut
 * there: its near part goes back into the order. Read by: the RSX (here: the draw thread), through the jump written last.
 *
 * Parameters: +0 the batches, +4 where the jump to these commands goes, +8 where they go back to.
 * Buffer set 1, a list: the header (0x200 bytes), then the batches, 32 bytes each:
 *   header +28 the texture units (u16 unit, u16 texture) x +84, +88 the constants (u16 register, u16: bit 15 colour,
 *     bits 10..14 kind, bits 0..9 the word in the material) x +156, +180 the material's textures, +188 its size,
 *     +364 .. +374 the registers of the batch's own constants (below 0 = none), +384 the eye, +400 .. +412 the vertex
 *     program's input mask and the vertices a sprite for the two sprite shapes, +416 the command memory's cursor,
 *     +420 address -> RSX offset, +424 its end
 *   batch +0 the distance squared, +4 that of its nearest sprite, +8 a number, +12 the sprites (36 bytes each),
 *     +16 last, +18 first, +20 the batch's look (48 bytes), +24 the material (-1 = call the commands at +20)
 *
 * The command memory is handed out in 4 KB pieces (an atomic add on the cursor), each ending in a jump to the next.
 * Everything is worked out in private memory first, so a decline leaves nothing behind.
 * Differences from the SPU job: plain IEEE floats; what it left as old local store (the end of the last piece, three
 * unused constant words) is 0. PS3_NATIVE_J203=0: off (the SPU job runs).
 *
 * (pc/fx) A batch whose sprites are a handle (0xF8000000 and up) is a particle emitter that lives on the GPU (video/pc_fx.h):
 * its last / first are parts of the distance (0 .. 17), not sprites, and its draw is a PCR_OP_FX in the list. */
#include "../wws_njob.h"
#include "../../video/pc_fx.h"
#include "guard.h"
#include "../../../include/ps3emu/ps3_pcr.h"   /* (gfx2) native lists */
#include <immintrin.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#pragma clang attribute push(__attribute__((target("sse4.1"))), apply_to = function)

#if defined(_WIN32)
#define J03_TLS __declspec(thread)
#else
#define J03_TLS __thread
#endif

typedef __m128 F4;
static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline int32_t S16(const uint8_t* p) { return (int16_t)R16(p); }
static inline float F32(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline float RF(const uint8_t* p) { return F32(R32(p)); }
static inline F4 LQ(const uint8_t* p)
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p),
                                             _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}

enum { FB_LIST = 1, FB_EA = 2, FB_PARAM = 4, FB_KIND = 8, FB_SIZE = 16, FB_MEM = 32 };
static const char* const s_reasons[] = { "LIST", "EA", "PARAM", "PIXEL_CONSTANT", "SIZE", "MEM", NULL };

#define PIECE 1024u                    /* words: 4 KB */
#define MAX_PIECES 8192u               /* 32 MB: more than the frame's command memory */
#define IN_BYTES 0x10000u              /* buffer set 1 in the SPU job is 63 KB */

typedef struct { uint32_t words; } Piece;
typedef struct { float dist, nearest; int32_t number; uint32_t sprites; uint32_t end, start; uint32_t look, mat; } Batch;

typedef struct {
    uint8_t in[IN_BYTES + 64];
    GUARD(in)
    Batch b[IN_BYTES / 32];
    GUARD(b)
    Batch tmp[IN_BYTES / 32];
    GUARD(tmp)
    wws_njob* nj;
    uint32_t fb;
    /* the commands, big-endian words in pieces */
    uint32_t* out; uint32_t cap;       /* pieces it holds; it grows */
    uint32_t npiece, at;               /* pieces begun, the next word of the last one */
    uint32_t used[MAX_PIECES], ea[MAX_PIECES];
    GUARD(used)
    /* words nobody reads, as the SPU job left them (for the replay) */
    uint32_t nloose, loose[4096];      /* piece << 16 | word */
    /* what the RSX has been told (0 / no = nothing yet) */
    uint32_t unit[16][4]; uint8_t unit_on[16];
    struct { int have_tint, have_a, have_b; F4 tint; float a, b; uint32_t soft, shape, blend; } st;
    /* the sprites' window */
    const uint8_t* win; uint32_t win_ea, win_end;
    uint32_t nfx;                      /* (pc/fx) emitters on the GPU in this job */
} J;

static void fail(J* j, uint32_t why, uint32_t ea, uint32_t size)
{
    if (!j->fb) { j->nj->bad_ea = ea; j->nj->bad_size = size; }
    j->fb |= why;
}
static const uint8_t* rd(J* j, uint32_t ea, uint32_t size)
{
    const uint8_t* p = j->nj->read(j->nj, ea, size);
    if (__builtin_expect(!p, 0)) fail(j, FB_EA, ea, size);
    return p;
}

/* ---- the commands -------------------------------------------------------------------------------- */

/* room for n words in one piece (the last word of a piece is the jump's) */
static uint32_t* room(J* j, uint32_t n)
{
    if (!j->npiece || j->at + n > PIECE - 1) {
        if (j->npiece) j->used[j->npiece - 1] = j->at;
        if (j->npiece == j->cap || n > PIECE - 1) {
            const uint32_t cap = j->cap * 2;
            uint32_t* p = cap > MAX_PIECES || n > PIECE - 1 ? NULL : (uint32_t*)realloc(j->out, (size_t)cap * PIECE * 4);
            if (!p) { fail(j, FB_SIZE, j->npiece, n); j->at = 0; return j->out; }   /* (from here on over one piece) */
            j->out = p; j->cap = cap;
        }
        j->npiece++; j->at = 0;
    }
    uint32_t* w = j->out + (size_t)(j->npiece - 1) * PIECE + j->at;
    j->at += n;
    return w;
}
#define BE(v) __builtin_bswap32((uint32_t)(v))
static inline void pair(J* j, uint32_t method, uint32_t v) { uint32_t* w = room(j, 2); w[0] = BE(0x40000u | method); w[1] = BE(v); }
static inline uint32_t* constant(J* j, int32_t reg, uint32_t rows)         /* a vertex constant's head; 4 words a row follow */
{
    uint32_t* w = room(j, 2 + 4 * rows);
    w[0] = BE((4u + 16u * rows) << 16 | 0x1EFCu); w[1] = BE(reg);
    return w + 2;
}
static inline void put4(uint32_t* w, F4 v)
{
    _mm_storeu_si128((__m128i*)w, _mm_shuffle_epi8(_mm_castps_si128(v), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
static void flag_constant(J* j, int32_t reg, int on)                       /* (v, unused x 3) */
{
    uint32_t* w = constant(j, reg, 1);
    w[0] = BE(on ? 0x3F800000u : 0u); w[1] = w[2] = w[3] = 0;
    const uint32_t at = (j->npiece - 1) << 16 | (j->at - 3);
    for (uint32_t k = 0; k < 3 && j->nloose < 4096; k++) j->loose[j->nloose++] = at + k;
}

/* ---- the material -------------------------------------------------------------------------------- */

/* a screen colour (sRGB) to linear, the SPU job's own log2 / exp2 series */
static F4 linear(F4 x)
{
#define K(h) _mm_castsi128_ps(_mm_set1_epi32((int)(h)))
#define MA(a, b, c) _mm_add_ps(_mm_mul_ps(a, b), c)
    const F4 one = K(0x3F800000u);
    const F4 y = MA(x, K(0x3F72A76Fu), K(0x3D558919u)), ay = _mm_andnot_ps(K(0x80000000u), y);
    const __m128i bits = _mm_castps_si128(ay);
    F4 m = _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(bits, _mm_set1_epi32(0x807FFFFF)), _mm_set1_epi32(0x3F000000)));
    const F4 low = _mm_cmpgt_ps(K(0x3F3504F3u), m);
    m = _mm_blendv_ps(m, _mm_add_ps(m, m), low);
    const __m128i e = _mm_add_epi32(_mm_add_epi32(_mm_srli_epi32(bits, 23), _mm_set1_epi32(-126)), _mm_castps_si128(low));
    const F4 m1 = _mm_sub_ps(m, one), t = _mm_div_ps(m1, _mm_add_ps(m, one)), t2 = _mm_mul_ps(t, t);
    const F4 s = _mm_sub_ps(_mm_mul_ps(MA(MA(t2, K(0x3E990214u), K(0x3ECCAE10u)), t2, K(0x3F2AAABFu)), t2), m1);
    const F4 lo = MA(m1, K(0x32A5705Fu), _mm_mul_ps(_mm_mul_ps(t, s), K(0x3FB8AA3Bu)));
    const F4 p = _mm_mul_ps(K(0x40199999u), _mm_add_ps(MA(m1, K(0x3FB8AA3Au), _mm_cvtepi32_ps(e)), lo));
    const __m128i i = _mm_cvttps_epi32(_mm_add_ps(p, _mm_andnot_ps(_mm_castsi128_ps(_mm_srai_epi32(_mm_castps_si128(p), 31)), K(0x3F7FFFFFu))));
    const F4 u = _mm_mul_ps(_mm_sub_ps(_mm_cvtepi32_ps(i), p), K(0x3F317217u)), u2 = _mm_mul_ps(u, u);
    const F4 hi = MA(u, MA(u, MA(u, K(0xB9142E40u), K(0x3AAE4F6Fu)), K(0xBC08026Du)), K(0x3D2AA0E5u));
    const F4 l4 = MA(u, MA(u, MA(u, K(0xBE2AAA4Fu), K(0x3EFFFFFDu)), K(0xBF800000u)), one);
    F4 r = MA(_mm_mul_ps(u2, u2), hi, l4);
    const F4 sc = _mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(i, _mm_set1_epi32(126)), 23));
    r = _mm_mul_ps(r, _mm_add_ps(sc, sc));
    r = _mm_blendv_ps(r, K(0x7F7FFFFFu), _mm_cmpgt_ps(p, K(0x4300FFFFu)));
    r = _mm_andnot_ps(_mm_or_ps(_mm_cmpgt_ps(K(0xC2FC0000u), p), _mm_cmpeq_ps(ay, _mm_setzero_ps())), r);
    return _mm_blendv_ps(_mm_mul_ps(x, K(0x3D9E8391u)), r, _mm_cmpgt_ps(x, K(0x3D20E410u)));
#undef MA
#undef K
}

static void textures(J* j, const uint8_t* H, const uint8_t* mat, uint32_t size)
{
    const uint32_t n = R32(H + 84);
    if (n > 14) { fail(j, FB_PARAM, 84, n); return; }
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t u = R16(H + 28 + 4 * k), x = R16(H + 30 + 4 * k);
        if (u > 15 || x * 44u + 52u > size) { fail(j, FB_PARAM, 28 + 4 * k, u << 16 | x); return; }
        const uint8_t* D = mat + 8 + x * 44u;
        uint32_t d[9];
        for (int i = 0; i < 9; i++) d[i] = R32(D + 4 * i);
        uint32_t* c = j->unit[u];
        if (c[0] == d[0] && c[1] == d[2] && c[2] == d[3] && c[3] == d[5]) continue;
        c[0] = d[0]; c[1] = d[2]; c[2] = d[3]; c[3] = d[5];
        if (!j->unit_on[u]) { pair(j, 0x0B00u + 4 * u, 0x2DC4u); j->unit_on[u] = 1; }
        uint32_t* w = room(j, 10);
        w[0] = BE(0x1C0000u | (0x1A00u + 32 * u));
        memcpy(w + 1, D, 28);
        w[8] = BE(0x40000u | (0x1840u + 4 * u)); memcpy(w + 9, D + 32, 4);
        if ((d[2] & 15) == 4 || (d[2] >> 8 & 15) == 4 || (d[2] >> 16 & 15) == 4) pair(j, 0x1A1Cu + 32 * u, d[7]);   /* wraps to a border: its colour */
    }
}

static const uint8_t s_rows[6] = { 1, 1, 1, 1, 2, 3 }, s_words[6] = { 1, 2, 3, 4, 4, 9 };
static void constants(J* j, const uint8_t* H, const uint8_t* mat, const uint8_t* old, uint32_t size)
{
    const uint32_t n = R32(H + 156), skip = R32(H + 180) * 44u + 8u;
    if (n > 17 || skip > size) { fail(j, FB_PARAM, 156, n); return; }
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t c = R32(H + 88 + 4 * k), kind = c >> 10 & 31, at = skip + (c & 1023) * 4u;
        if (kind > 11) continue;
        if (kind > 5) { fail(j, FB_KIND, 88 + 4 * k, c); return; }          /* kinds 6 .. 11: pixel shader constants, not in this job */
        const uint32_t nw = s_words[kind];
        if (at + 4 * (nw > 4 ? nw : 4) > ((size + 15) & ~15u)) { fail(j, FB_PARAM, 88 + 4 * k, c); return; }
        const uint8_t* d = mat + at;
        if (old && kind != 5) {
            const uint8_t* o = old + at;
            uint32_t q = 0;
            while (q < nw && RF(d + 4 * q) == RF(o + 4 * q)) q++;
            if (q == nw) continue;
        }
        uint32_t* w = constant(j, (int16_t)(c >> 16), s_rows[kind]);
        const uint32_t one = BE(0x3F800000u);
        switch (kind) {
        case 0: case 2:
            if (c & 0x8000u) {
                const F4 v = LQ(d);
                put4(w, linear(kind ? _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 1, 0)) : _mm_shuffle_ps(v, v, 0)));
                break;
            }
            /* fall through */
        case 1: case 3: memcpy(w, d, 16); break;
        case 4: memcpy(w, d, 8); w[2] = 0; w[3] = one; memcpy(w + 4, d + 8, 8); w[6] = 0; w[7] = one; break;
        default: for (int r = 0; r < 3; r++) { memcpy(w + 4 * r, d + 12 * r, 12); w[4 * r + 3] = one; } break;
        }
    }
}

/* ---- a batch's draw ------------------------------------------------------------------------------ */

#define FX_MAGIC 0x50434658u           /* 'PCFX' in a no-operation: an emitter on the GPU (j3_to_lists makes it a PCR_OP_FX) */

static void draw(J* j, const uint8_t* H, const uint8_t* G, uint32_t sprites, uint32_t start, uint32_t end)
{
    int32_t reg = S16(H + 364);
    const float a = RF(G + 16), b = RF(G + 20);
    if (reg >= 0 && !(j->st.have_a && j->st.a == a)) { memcpy(constant(j, reg, 1), G + 16, 16); j->st.have_a = 1; j->st.a = a; }
    reg = S16(H + 368);
    if (reg >= 0 && !(j->st.have_b && j->st.b == b)) { memcpy(constant(j, reg, 1), G + 20, 16); j->st.have_b = 1; j->st.b = b; }
    reg = S16(H + 370);
    if (reg >= 0) {
        const F4 sign = _mm_castsi128_ps(_mm_set1_epi32(R32(G + 12) ? (int)0xBF800000u : 0x3F800000));
        const F4 t = _mm_blend_ps(LQ(G), sign, 8);
        const F4 d = _mm_andnot_ps(_mm_set1_ps(-0.0f), _mm_sub_ps(t, j->st.tint));
        if (!j->st.have_tint || _mm_movemask_ps(_mm_cmpgt_ps(_mm_castsi128_ps(_mm_set1_epi32(0x38D1B717)), d)) != 15) {
            put4(constant(j, reg, 1), t);
            j->st.have_tint = 1; j->st.tint = t;
        }
    }
    const uint32_t fade = R32(G + 28), blend = R32(G + 32);
    if (fade != 4 && blend != j->st.blend) {
        static const uint32_t f[2][3] = { { 0x302, 0x10001, 1 }, { 0x3050302, 0x302, 0x3050001 } };
        static const uint32_t g[2][3] = { { 0x10303, 0x10001, 0x10303 }, { 0x10303, 0x10001, 0x10303 } };
        j->st.blend = blend;
        if (blend < 3) { uint32_t* w = room(j, 3); w[0] = BE(0x80314u); w[1] = BE(f[fade != 0][blend]); w[2] = BE(g[fade != 0][blend]); }
        reg = S16(H + 372);
        if (reg >= 0) flag_constant(j, reg, blend == (fade ? 2u : 1u));
    }
    reg = S16(H + 374);
    if (reg >= 0 && G[24] != j->st.soft) { j->st.soft = G[24]; flag_constant(j, reg, !G[24]); }

    /* the vertex layout: format / size, its offset in a sprite */
    static const struct { uint8_t size, type, attr, at; } L[4] = { { 4, 2, 0, 0 }, { 4, 3, 8, 16 }, { 4, 4, 3, 24 }, { 3, 3, 10, 28 } };
    const uint32_t per = R32(H + (G[25] ? 412 : 404)), delta = R32(H + 420);
    if (G[25] != j->st.shape) {
        j->st.shape = G[25];
        pair(j, 0x16A4u, R32(H + (G[25] ? 408 : 400)));
        pair(j, 0x1764u, per << 16 | 0x1042u);
        for (int k = 0; k < 4; k++) pair(j, 0x1740u + 4u * L[k].attr, per << 16 | 0x2400u | (uint32_t)L[k].size << 4 | L[k].type);
    }
    if (sprites >= PC_FX_HANDLE) {                                          /* (pc/fx) on the GPU: its arrays are not the guest's */
        for (int k = 0; k < 4; k++) pair(j, 0x1680u + 4u * L[k].attr, R32(H + (G[25] ? 408 : 400)));   /* (any readable place) */
        if (end <= start) return;
        uint32_t* w = room(j, 4);
        w[0] = BE(0x40000000u | 3u << 18 | 0x0100u); w[1] = BE(FX_MAGIC); w[2] = BE(sprites); w[3] = BE(start | end << 16);
        return;
    }
    for (int k = 0; k < 4; k++) pair(j, 0x1680u + 4u * L[k].attr, (sprites + delta + L[k].at) | 0x80000000u);
    if (end <= start || !per) return;
    const uint64_t all = (uint64_t)(end - start) * per;
    if (all > (PIECE - 16) * 256u) { fail(j, FB_SIZE, end - start, per); return; }
    const uint32_t count = (uint32_t)all, nb = (count + 255) >> 8;
    uint32_t* w = room(j, nb + 9);
    w[0] = BE(0x400C1714u); w[1] = w[2] = w[3] = 0;
    w[4] = BE(0x41808u); w[5] = BE(8);                                      /* quads */
    w[6] = BE(0x40001814u | nb << 18);
    uint32_t v = 0xFF000000u | start * per;
    for (uint32_t k = 0; k < count >> 8; k++, v += 256) w[7 + k] = BE(v);
    if (count & 255) w[7 + nb - 1] = BE(((count & 255) - 1) << 24 | (v & 0xFFFFFFu));
    w[7 + nb] = BE(0x41808u); w[8 + nb] = 0;
}

/* ---- the order ----------------------------------------------------------------------------------- */

static inline int before(const Batch* a, const Batch* b) { return a->dist > b->dist || (a->dist == b->dist && a->number > b->number); }
static void sort_batches(Batch* b, Batch* t, uint32_t n)                   /* far to near; a merge sort over runs of 8 */
{
    for (uint32_t s = 0; s < n; s += 8) {
        const uint32_t e = s + 8 < n ? s + 8 : n;
        for (uint32_t i = s + 1; i < e; i++) {
            const Batch v = b[i];
            uint32_t k = i;
            while (k > s && before(&v, &b[k - 1])) { b[k] = b[k - 1]; k--; }
            b[k] = v;
        }
    }
    Batch *from = b, *to = t;
    for (uint32_t w = 8; w < n; w *= 2) {
        for (uint32_t s = 0; s < n; s += 2 * w) {
            uint32_t x = s, m = s + w < n ? s + w : n, y = m, e = s + 2 * w < n ? s + 2 * w : n, o = s;
            while (x < m && y < e) to[o++] = before(&from[y], &from[x]) ? from[y++] : from[x++];
            while (x < m) to[o++] = from[x++];
            while (y < e) to[o++] = from[y++];
        }
        Batch* q = from; from = to; to = q;
    }
    if (from != b) memcpy(b, from, n * sizeof *b);
}
/* the sprites from `first` on, until one is nearer than `next` (its batch is drawn first): that sprite, its distance in *dist */
static uint32_t cut(J* j, const Batch* b, float next, F4 eye, float* dist)
{
    uint32_t k = b->start + 1, ea = b->sprites + 36u * k;
    float d2 = 0;
    for (; k < b->end; k++, ea += 36) {
        if (ea < j->win_ea || ea + 36 > j->win_end) {
            j->win_ea = ea & ~127u; j->win_end = j->win_ea + 256;
            j->win = rd(j, j->win_ea, 256);
            if (!j->win) { j->win_end = 0; break; }
        }
        const uint8_t* p = j->win + (ea - j->win_ea);
        const F4 d = _mm_sub_ps(eye, LQ(p)), q = _mm_mul_ps(d, d);
        d2 = _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(q, _mm_shuffle_ps(q, q, 1)), _mm_movehl_ps(q, q)));
        if (next > d2) break;
    }
    *dist = d2;
    return k;
}

static void forget(J* j)                                                   /* the RSX's state is unknown */
{
    memset(&j->st, 0, sizeof j->st);
    j->st.soft = j->st.shape = 0xFF; j->st.blend = 0xFFFFFFFFu;
}
static void batches(J* j, const uint8_t* H, uint32_t n)
{
    const F4 eye = LQ(H + 384);
    const uint32_t whole = n > 200 ? n - 200 : 0, size = R32(H + 188), delta = R32(H + 420);
    uint32_t mat_ea = 0, look_ea = 0;
    const uint8_t *mat = NULL, *look = NULL;
    if (size > 0x300) { fail(j, FB_PARAM, 188, size); return; }
    forget(j);
    for (uint32_t i = 0; i < n && !j->fb; ) {
        Batch* b = &j->b[i];
        if (b->mat == 0xFFFFFFFFu) {                                       /* somebody else's commands in between */
            *room(j, 1) = BE((b->look + delta) | 2u);
            forget(j);
            memset(j->unit, 0, sizeof j->unit); memset(j->unit_on, 0, sizeof j->unit_on);
            mat_ea = 0; mat = NULL; i++;
            continue;
        }
        const int more = i + 1 < n, fx = b->sprites >= PC_FX_HANDLE;
        if (fx) {                                                          /* (pc/fx) parts, not sprites */
            if (!pc_fx_there(b->sprites)) { i++; continue; }
            b->end = PC_FX_WHOLE;
        }
        const uint32_t start = b->start;
        uint32_t end = b->end;
        float dist = 0;
        if (more && i >= whole && start < end && b[1].dist > b->nearest)
            end = fx ? pc_fx_cut(b->sprites, start, b[1].dist, &dist) : cut(j, b, b[1].dist, eye, &dist);
        b->dist = dist; b->start = end & 0xFFFFu;
        if (b->mat != mat_ea) {
            const uint8_t* m = rd(j, b->mat, (size + 15) & ~15u);
            if (!m) return;
            textures(j, H, m, size);
            constants(j, H, m, mat, size);
            mat = m; mat_ea = b->mat;
        }
        if (b->look != look_ea) { look = rd(j, b->look, 48); look_ea = b->look; }
        if (j->fb || !look) { fail(j, FB_EA, b->look, 48); return; }
        draw(j, H, look, b->sprites, start, end);
        if (b->end == end) { i++; continue; }
        /* the rest of it, nearer now: back into the order */
        const Batch v = *b;
        uint32_t k = i;
        while (k + 1 < n && (j->b[k + 1].dist > v.dist || (fx && j->b[k + 1].dist == v.dist && j->b[k + 1].mat != 0xFFFFFFFFu &&
                                                           j->b[k + 1].sprites >= PC_FX_HANDLE && j->b[k + 1].number > v.number))) { j->b[k] = j->b[k + 1]; k++; }
        j->b[k] = v;
    }
}


/* ---- (gfx2, 2026-12-19) PS3_PC_J203_LIST (default 1; 0 = as before): the effects' draws as native lists ----------------
 * The see-through effects (fire, smoke, sparks) were the biggest writer of the draws that still reached the walker as
 * PS3 words (crowd route: ~55% of the draws outside native lists). The commands made above are read back in order and
 * become one list per run between "somebody else's commands" calls: register writes (PCR_OP_REGS), constant bursts
 * (PCR_OP_CONST), and each quad draw (the three vertex-cache words, BEGIN, the DRAW_ARRAYS batches, END) one PCR_OP_DRAWX,
 * which the list runner draws through the same methods. The ring then gets one piece: per run its token, the calls as
 * they were, the jump back. Each list carries the state its run leaves (rsx_pcr_list_submit_fin), applied where the
 * walker meets its token. Anything else in the words, a list refused, or more than fits one piece: the words as before. */
typedef struct {
    uint32_t* ops; uint32_t n, cap, regs_at, ndraws;
    uint32_t regv[2048]; uint16_t regi[2048]; uint8_t regt[2048]; uint32_t nreg;
    uint32_t cv[512][4]; uint16_t ci[512]; uint8_t ct[512]; uint32_t nc;
} L3;
static J03_TLS L3* t_l3;
static J03_TLS uint32_t* t_l3fin;
static int s_j3list = -1;
static uint64_t s_j3n[3];   /* jobs as lists, kept as words, lists */
static int l3_put(L3* c, uint32_t w)
{
    if (c->n == c->cap) {
        const uint32_t nc = c->cap ? 2u * c->cap : 4096u;
        uint32_t* nb = (uint32_t*)realloc(c->ops, (size_t)nc * 4u);
        if (!nb) return 0;
        c->ops = nb; c->cap = nc;
    }
    c->ops[c->n++] = w;
    return 1;
}
static void l3_reset(L3* c)
{
    for (uint32_t q = 0; q < c->nreg; q++) c->regt[c->regi[q]] = 0;
    for (uint32_t q = 0; q < c->nc; q++) c->ct[c->ci[q]] = 0;
    c->n = 0; c->nreg = 0; c->nc = 0; c->regs_at = ~0u; c->ndraws = 0;
}
static int l3_reg(L3* c, uint32_t reg, uint32_t v)
{
    if (c->regs_at == ~0u) { if (!l3_put(c, 0) || !l3_put(c, 0)) return 0; c->regs_at = c->n - 1u; }
    if (!l3_put(c, reg) || !l3_put(c, v)) return 0;
    c->ops[c->regs_at]++;
    c->ops[c->regs_at - 1u] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * c->ops[c->regs_at]);
    const uint32_t i = (reg >> 2) & 2047u;
    if (!c->regt[i]) { c->regt[i] = 1; c->regi[c->nreg++] = (uint16_t)i; }
    c->regv[i] = v;
    return 1;
}
/* the run's list handed over; its id, 0 = refused */
static uint32_t l3_submit(L3* c)
{
    if (!c->ndraws && !c->nreg && !c->nc) return ~0u;                          /* nothing in this run */
    if (!l3_put(c, (uint32_t)PCR_OP_END << 24)) return 0;
    if (!t_l3fin && !(t_l3fin = (uint32_t*)malloc(PCR_FIN_MAX * 4u))) return 0;
    const uint32_t need = (c->nreg ? 2u + 2u * c->nreg : 0u) + 7u * c->nc;
    if (need > PCR_FIN_MAX) return 0;
    uint32_t f = 0;
    if (c->nreg) {
        t_l3fin[f++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * c->nreg); t_l3fin[f++] = c->nreg;
        for (uint32_t r = 0; r < c->nreg; r++) { const uint32_t i = c->regi[r]; t_l3fin[f++] = i << 2; t_l3fin[f++] = c->regv[i]; }
    }
    for (uint32_t q = 0; q < c->nc; q++) {
        const uint32_t sl = c->ci[q];
        t_l3fin[f++] = ((uint32_t)PCR_OP_CONST << 24) | 6u; t_l3fin[f++] = sl; t_l3fin[f++] = 1u;
        for (int x = 0; x < 4; x++) t_l3fin[f++] = c->cv[sl][x];
    }
    return rsx_pcr_list_submit_fin(c->ops, c->n, c->ndraws, NULL, t_l3fin, f);
}
static int j3_to_lists(J* j)
{
    if (!t_l3 && !(t_l3 = (L3*)calloc(1, sizeof(L3)))) return 0;
    L3* c = t_l3;
    l3_reset(c);
    uint32_t item[PIECE], ni = 0;                                              /* the piece's words (host order) */
    uint32_t in_draw = 0, prim = 0, first = 0, cnt = 0, vc3 = 0;
    for (uint32_t k = 0; k < j->npiece; k++) {
        const uint32_t* w = j->out + (size_t)k * PIECE;
        const uint32_t used = j->used[k];
        for (uint32_t p = 0; p < used; ) {
            const uint32_t h = BE(w[p]); p++;
            if ((h & 3u) == 2u) {                                              /* CALL: somebody else's commands */
                if (in_draw || vc3) return 0;
                const uint32_t id = l3_submit(c);
                if (!id) return 0;
                if (id != ~0u) { if (ni + 3u > PIECE - 2u) return 0; item[ni++] = 0x00080100u; item[ni++] = PCR_TOKEN_MAGIC; item[ni++] = id; s_j3n[2]++; }
                l3_reset(c);
                if (ni + 1u > PIECE - 2u) return 0;
                item[ni++] = h;
                continue;
            }
            const uint32_t type = h >> 29, n = (h >> 18) & 0x7FFu, m = h & 0x1FFCu;
            if ((type != 0u && type != 2u) || (h & 3u) || ((h >> 13) & 7u) || !n || p + n > used) return 0;
            const uint32_t* a = w + p; p += n;
            if (m == 0x1714u) {                                                /* the vertex cache, before a draw: DRAWX writes it */
                if (in_draw || vc3 || type != 2u || n != 3u) return 0;
                vc3 = 1; continue;
            }
            if (m == 0x1808u && n == 1u) {
                const uint32_t v = BE(a[0]);
                if (v && !in_draw && vc3) { in_draw = 1; prim = v; first = ~0u; cnt = 0; vc3 = 0; continue; }
                if (!v && in_draw) {
                    if (!cnt) return 0;
                    if (c->regs_at != ~0u) c->regs_at = ~0u;
                    if (!l3_put(c, ((uint32_t)PCR_OP_DRAWX << 24) | 5u) || !l3_put(c, prim) || !l3_put(c, first) || !l3_put(c, cnt) ||
                        !l3_put(c, 0u) || !l3_put(c, ~0u)) return 0;
                    c->ndraws++; in_draw = 0;
                    continue;
                }
                return 0;
            }
            if (m == 0x1814u) {                                                /* DRAW_ARRAYS batches, consecutive */
                if (!in_draw) return 0;
                for (uint32_t i = 0; i < n; i++) {
                    const uint32_t b = BE(a[i]), f0 = b & 0x00FFFFFFu, bn = (b >> 24) + 1u;
                    if (first == ~0u) first = f0; else if (f0 != first + cnt) return 0;
                    cnt += bn;
                }
                continue;
            }
            if (in_draw || vc3) return 0;
            if (m == 0x0100u && type == 2u && n == 3u && BE(a[0]) == FX_MAGIC) {   /* (pc/fx) an emitter on the GPU */
                c->regs_at = ~0u;
                if (!l3_put(c, ((uint32_t)PCR_OP_FX << 24) | 2u) || !l3_put(c, BE(a[1])) || !l3_put(c, BE(a[2]))) return 0;
                c->ndraws++;
                continue;
            }
            if (m == 0x1EFCu && type == 0u) {                                  /* constant burst */
                if (n < 5u || n > 33u || (n - 1u) & 3u) return 0;
                const uint32_t slot = BE(a[0]), nvec = (n - 1u) / 4u;
                if (slot >= 512u || slot + nvec > 512u) return 0;
                c->regs_at = ~0u;
                if (!l3_put(c, ((uint32_t)PCR_OP_CONST << 24) | (2u + 4u * nvec)) || !l3_put(c, slot) || !l3_put(c, nvec)) return 0;
                for (uint32_t i = 0; i < 4u * nvec; i++) if (!l3_put(c, BE(a[1 + i]))) return 0;
                for (uint32_t v = 0; v < nvec; v++) {
                    const uint32_t sl = slot + v;
                    if (!c->ct[sl]) { c->ct[sl] = 1; c->ci[c->nc++] = (uint16_t)sl; }
                    for (int q = 0; q < 4; q++) c->cv[sl][q] = BE(a[1 + 4 * v + (uint32_t)q]);
                }
                continue;
            }
            for (uint32_t i = 0; i < n; i++) {                                 /* plain register writes */
                const uint32_t r = type == 0u ? m + 4u * i : m;
                if (r <= 0x006Cu || (r >= 0x0100u && r <= 0x010Cu) || (r >= 0x0B80u && r < 0x0C00u) || r == 0x1800u ||
                    r == 0x1818u || r == 0x1824u || r == 0x1D94u || (r >= 0x1D6Cu && r <= 0x1D74u) || (r >= 0x1EFCu && r < 0x1F80u) ||
                    r >= 0x1FFCu) return 0;                                    /* (what the walker acts on, uploads, other draws) */
                if (!l3_reg(c, r, BE(a[i]))) return 0;
            }
        }
    }
    if (in_draw || vc3) return 0;
    const uint32_t id = l3_submit(c);
    if (!id) return 0;
    if (id != ~0u) { if (ni + 3u > PIECE - 2u) return 0; item[ni++] = 0x00080100u; item[ni++] = PCR_TOKEN_MAGIC; item[ni++] = id; s_j3n[2]++; }
    /* the one piece: the items (the jump back is added where the pieces are written) */
    for (uint32_t i = 0; i < ni; i++) j->out[i] = BE(item[i]);
    j->npiece = 1; j->at = ni; j->used[0] = ni; j->nloose = 0;
    return 1;
}
int job203_lists_on(void);
static int j3_list_on(void)
{
    if (__builtin_expect(s_j3list < 0, 0)) {
        const char* e = getenv("PS3_PC_J203_LIST"); s_j3list = !(e && *e == '0');
        fprintf(stderr, "[j203] the effects' draws as native lists (PS3_PC_J203_LIST): %s\n", s_j3list ? "on" : "off");
    }
    return s_j3list && rsx_pcr_lists_on();
}
int job203_lists_on(void) { return j3_list_on(); }   /* (pc/fx) an emitter on the GPU can only be drawn from a list */

static int run_job(wws_njob* nj)
{
    static J03_TLS J* t_j;
    if (!t_j && !(t_j = (J*)calloc(1, sizeof(J)))) { nj->fallback = FB_MEM; return 0; }
    J* j = t_j;
    GUARD_ON(j, in); GUARD_ON(j, b); GUARD_ON(j, tmp); GUARD_ON(j, used);
    if (!j->out) { if (!(j->out = (uint32_t*)malloc(8 * PIECE * 4))) { nj->fallback = FB_MEM; return 0; } j->cap = 8; }
    j->nj = nj; j->fb = 0; j->npiece = j->at = j->nloose = 0; j->win_ea = j->win_end = 0; j->nfx = 0;
    memset(j->unit, 0, sizeof j->unit); memset(j->unit_on, 0, sizeof j->unit_on);
    const wws_nbuf* s = &nj->buf[1];
    if (!s->used || !s->load || !s->list || (s->size & 7) || !nj->params || nj->params_len < 16) { nj->fallback = FB_LIST; return 0; }
    const uint32_t n = R32(nj->params), link = R32(nj->params + 4), back = R32(nj->params + 8);
    const uint8_t* l = rd(j, s->ea, s->size);
    uint32_t got = 0;
    for (uint32_t o = 0; l && o < s->size && !j->fb; o += 8) {
        const uint32_t sz = R32(l + o) & 0x7FFFu, ea = R32(l + o + 4);
        if (!sz) continue;
        if (got + sz + 32 > IN_BYTES) { fail(j, FB_SIZE, ea, got + sz); break; }
        const uint8_t* p = rd(j, ea, sz);
        if (p) memcpy(j->in + got + (ea & 15), p, sz);
        got = (got + sz + 15) & ~15u;
    }
    const uint8_t* H = j->in;
    if (!j->fb && (n > (IN_BYTES - 0x200u) / 32u || got < 0x200u + n * 32u)) fail(j, FB_LIST, n, got);
    if (j->fb) { nj->fallback = j->fb; return 0; }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* p = H + 0x200 + 32 * i;
        j->b[i] = (Batch){ RF(p), RF(p + 4), (int32_t)R32(p + 8), R32(p + 12), R16(p + 16), R16(p + 18), R32(p + 20), R32(p + 24) };
        if (j->b[i].sprites >= PC_FX_HANDLE && j->b[i].mat != 0xFFFFFFFFu) { j->nfx++; pc_fx_range(j->b[i].sprites, &j->b[i].dist, &j->b[i].nearest); }
    }
    sort_batches(j->b, j->tmp, n);
    batches(j, H, n);
    const uint32_t cursor = R32(H + 416), delta = R32(H + 420), limit = R32(H + 424);
    if (!j->fb && ((link & 15) || (cursor & 3) || (limit & 15) || limit < PIECE * 4)) fail(j, FB_PARAM, link, cursor);
    if (!j->fb) rd(j, cursor, 4);
    if (j->fb && j->nfx && !(link & 15)) {                                  /* (pc/fx) the SPU job cannot read a handle: nothing drawn, said */
        static int n; if (n < 8) { n++; fprintf(stderr, "[fxgpu] an effects' list declined (%u) with %u emitters on the GPU in it: not drawn\n", j->fb, j->nfx); }
        pc_fx_refused();
        const uint32_t skip = BE(0x20000000u | (back + delta));
        nj->put(nj, link, (const uint8_t*)&skip, 4, NULL);
        return 1;
    }
    if (j->fb) { nj->fallback = j->fb; return 0; }
    if (!j->npiece) {
        if (j->nfx) { const uint32_t skip = BE(0x20000000u | (back + delta)); nj->put(nj, link, (const uint8_t*)&skip, 4, NULL); }   /* (pc/fx) none of them in view */
        return 1;
    }
    if (j3_list_on()) {   /* (gfx2) the draws as native lists; else the words below */
        j->used[j->npiece - 1] = j->at;
        if (j3_to_lists(j)) s_j3n[0]++; else { s_j3n[1]++; if (j->nfx) pc_fx_refused(); }
        if (!((s_j3n[0] + s_j3n[1]) & 0xFFFFu))
            fprintf(stderr, "[j203] effects jobs as native lists %llu, kept as PS3 words %llu (%llu lists)\n",
                    (unsigned long long)s_j3n[0], (unsigned long long)s_j3n[1], (unsigned long long)s_j3n[2]);
    }

    /* out: a piece is written when its follower's place is known; the jump to the first one last */
    j->used[j->npiece - 1] = j->at;
    uint32_t *ea = j->ea, lo = 0;
    for (uint32_t k = 0; k <= j->npiece; k++) {
        if (k < j->npiece) {
            ea[k] = nj->atomic_add(nj, cursor, PIECE * 4);
            if (ea[k] + PIECE * 4 > limit) ea[k] = limit - PIECE * 4;       /* full: over the last one, as the SPU job */
            if (!k) continue;
        }
        uint32_t* w = j->out + (size_t)(k - 1) * PIECE;
        const uint32_t u = j->used[k - 1];
        static const uint8_t loose1[4] = { 1, 1, 1, 1 };
        uint8_t dc[PIECE * 4];
        memset(dc, 0, sizeof dc);
        for (; lo < j->nloose && j->loose[lo] >> 16 == k - 1; lo++) memcpy(dc + 4 * (j->loose[lo] & 0xFFFF), loose1, 4);
        memset(w + u, 0, (PIECE - u) * 4);
        if (k == j->npiece) { w[u] = BE(0x20000000u | (back + delta)); memset(dc + 4 * (u + 1), 1, (PIECE - u - 1) * 4); }
        else if (ea[k] != ea[k - 1] + PIECE * 4) { w[u] = BE(0x20000000u | (ea[k] + delta)); memset(dc + 4 * (u + 1), 1, (PIECE - u - 1) * 4); }
        nj->put(nj, ea[k - 1], (const uint8_t*)w, PIECE * 4, dc);
    }
    const uint32_t jump = BE(0x20000000u | (ea[0] + delta));
    nj->put(nj, link, (const uint8_t*)&jump, 4, NULL);
    return 1;
}

/* Rounding toward zero while it runs, like the PS3: where a batch is cut follows the distances' last digits. */
static int run203(wws_njob* nj)
{
    const unsigned mx = _mm_getcsr();
    _mm_setcsr(mx | 0xE040u);
    const int ran = run_job(nj);
    _mm_setcsr(mx);
    return ran;
}

const wws_nmod wws_nmod_203 = { 203, "effects' draw list", run203, NULL, s_reasons, 0x2u, 0 };

#pragma clang attribute pop
