/* inFAMOUS 2: the title's audio writer (Wwise on the second SPURS instance's SPU, host thread ps3-spu2) -- the rest of
 * its voice decoder's inverse transform (relocmod_008f7300, the stage at 0x3650) natively (agent se3, 2026-12-01;
 * docs/AUDIO_TIMING.md section 12). Region natives (natives/spu/natives.txt), each exact bit for bit:
 *
 * The bit-reversal 0x3D48..0x3DF4 and its swap 0x40AC..0x411C (PS3_NATIVE_BITREV), an integer loop:
 *     i = r16, p = r9:   rev = t[i & 15] << 8 | t[(i & 240) >> 4] << 4 | t[i >> 8]   (t = the bytes at r14: a nibble
 *     reversal table), a = r32 + 4 * (rev >> r39); p -= 8; i += 1; if (p > a) swap the 8 bytes at a and p;
 *     while p > r32 (unsigned)
 * The swap (0x40AC) is a general unaligned one: two 16-byte windows read whole, the 8 bytes exchanged by the pattern in
 * r22, written back through masks made from r21. With r22 the game's pattern and r21 all ones, and a < p inside the
 * local store, its effect on memory is exactly: x = the 8 bytes at a, y = the 8 at p; the 8 at a = y; then the 8 at
 * p = x (the bytes around are written back as they were read, and nothing in between changes them). The swap leaves
 * ~20 registers as the LAST swap that ran set them, so the native runs in two passes:
 *   1. the iteration count n and the last iteration L < n - 1 that swaps (integer only: the table is read once; the
 *      native declines unless no swap before the last iteration touches the table and every such swap lies inside the
 *      local store with a < p);
 *   2. the swaps of iterations 0 .. L - 1 as plain 8-byte exchanges; iteration L in the lift's own statements (the body
 *      and the swap: audio_xform_tr_3d48 / 40ac.inc, from work/bench/se3/gen_tr3.py) from its own r16 / r9; iterations
 *      L + 1 .. n - 2 neither swap nor store (their registers are all rewritten by the last one); the last iteration in
 *      the lift's statements (and its swap if it has one).
 *   The loop leaves either by its own back edge's fall-through (0x3DF4 -> 0x3DF8) or by the swap's `br 0x3DF8` (0x411C):
 *   natives.txt's `+0x411C` puts the live check's probe on that second way out too.
 *
 * The transform's post loops (PS3_NATIVE_POST), four float lanes of data an SPU iteration, in place:
 *   0x3E90..0x3F54: A = the quadword at r20 (up 16), B = the one at r19 - 16 (down 16), T1 at r25 and T2 at r23 (both
 *                   up r24); 16 word shuffles (patterns r27 r28 r31 r33 r36 r38 r39 r40 r41 r42 r43 r46), 17 float ops
 *                   (fm / fa / fma with the constants r21 r26 r29); A' to A, B' to B; while r30 > r22 + r34 (r22 up r24)
 *   0x3F68..0x4024: the same shape with U at r22 + r25 + r17 and V at r56 + r25 + r17 (r17 up r18); while r19 > r20
 *   0x4068..0x40A4: X = the quadword at r32 (up 16), T1 at r7 + r8, T2 at r10 + r7 + r8 (r7 up r9):
 *                   X' = X * r21 * shuf(T1, T2, r33) - shuf(X, X, r27) * shuf(T1, T2, r31) (fm, fm, fms); while r44 > r32
 * The shuffles: each pattern word must pick a whole word (the game's do): done as word permutes from the registers' own
 * values. Each op in single precision under the SPU threads' MXCSR (round toward zero, FTZ, DAZ) is the SPU's while its
 * result stays below FLT_MAX in magnitude (an exponent-255 operand gives Inf / NaN, which fails the same test): every
 * result of an iteration is tested before its stores; an iteration that fails is not stored, and it and the rest run
 * in the lift's statements (audio_xform_tr_3e90 / 3f68 / 4068.inc), as does always the last one; a stored zero is +0.
 * Each iteration reads all its quadwords before its stores and stores in the SPU's order, as the SPU code does, so any
 * overlap between the pointers is the SPU's. Every loop declines (the lifted loop runs) unless the code words match
 * this game's (the natives are registered for any image), MXCSR is the SPU threads' and the patterns pick whole words.
 *
 * The output stage's two loops (0x4398's 0x45F8..0x46AC and 0x4728..0x47E8; PS3_NATIVE_PCM): four samples of one channel
 * an SPU iteration, float to 16-bit PCM into an interleaved buffer:
 *   0x45F8: y = (T * shuf(P, Q, r30) + shuf(W * D, r32, r31)) * r29   (fm, fma, fm; the quadwords W, D at r15 / r24 (down
 *           16), P, Q at r19 - 16 / r19 - 32 (r19 down 32), T at r22 (up 16)); clamped to [r27, r26] (fcgt / selb),
 *           cflts (scale 0), each lane's low halfword stored at r16 + r13 + (0, r17, r21, r18) (chx / shufb / stqx, in
 *           that order; r13 up r23); while r15 > r28
 *   0x4728: y = (C * shuf(U, r34, r33) - E * shuf(R, S, r32)) * r31   (fm, fms, fm; C at r17 and E at r23 (up 16), U at
 *           r22 - 16 (down 16), R, S at r19 / r19 + 16 (up 32)), clamped to [r29, r27], the halfwords at r15 + (0, r18,
 *           r21) and r16 + r26 + r20 (r15, r20 up r25); while r28 > r17 (r17 up 16)
 * The float ops as the post loops (every result tested below FLT_MAX before the iteration's stores); the clamp as the
 * SPU's fcgt / selb on ordinary values (a denormal or zero compares as 0 under DAZ, as the lifted fcgt's key does), the
 * clamp constants must not have exponent 255 and must lie below 2^31 in magnitude, so the conversion (truncation) is
 * the SPU's cflts; the halfwords are written in the SPU's order after the iteration's loads, as the SPU code's
 * read-modify-write of their quadwords does (nothing else is stored in between). The patterns must pick whole words.
 *
 * PS3_NATIVE_BITREV (default 1; 0 = the lifted loop, as before). PS3_NATIVE_BITREV_STATS=<n>: a line every n calls.
 * PS3_NATIVE_POST (default 1; 0 = the three lifted loops). PS3_NATIVE_POST_STATS=<n>: a line every n calls.
 * PS3_NATIVE_PCM (default 1; 0 = the two lifted loops). PS3_NATIVE_PCM_STATS=<n>: a line every n calls. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register_ex(int image_id, uint32_t addr, int (*fn)(spu_context*), uint32_t ck_flags, const char* name);
#define XF_ANY_IMAGE (-1)
#define XF_NCK_REGION 1u

static int s_xf = -1, s_br, s_po, s_pc;
static unsigned long long s_br_stats, s_br_calls, s_br_decl, s_br_iters, s_br_swaps, s_br_exact;
static unsigned long long s_po_stats, s_po_calls[3], s_po_decl[3], s_po_iters[3], s_po_exact[3];
static unsigned long long s_pc_stats, s_pc_calls[2], s_pc_decl[2], s_pc_iters[2], s_pc_exact[2];
static unsigned long long s_pc_why[6];   /* 0x45F8's declines by reason: MXCSR, r30, r31, r27, r26, the code */

static void xf_init(void)
{
    const char* b = getenv("PS3_NATIVE_BITREV");
    const char* bs = getenv("PS3_NATIVE_BITREV_STATS");
    const char* p = getenv("PS3_NATIVE_POST");
    const char* ps = getenv("PS3_NATIVE_POST_STATS");
    const char* c = getenv("PS3_NATIVE_PCM");
    const char* cs = getenv("PS3_NATIVE_PCM_STATS");
    s_pc = !(c && c[0] == '0');
    s_pc_stats = cs ? strtoull(cs, NULL, 10) : 0;
    s_br = !(b && b[0] == '0');
    s_po = !(p && p[0] == '0');
    s_br_stats = bs ? strtoull(bs, NULL, 10) : 0;
    s_po_stats = ps ? strtoull(ps, NULL, 10) : 0;
    __atomic_store_n(&s_xf, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[xform-native] PS3_NATIVE_BITREV: the voice decoder's bit-reversal 008f7300:0x3D48 (its swap 0x40AC) %s; "
            "PS3_NATIVE_POST: its transform's post loops 0x3E90 / 0x3F68 / 0x4068 %s; PS3_NATIVE_PCM: its output loops 0x45F8 / 0x4728 %s\n",
            s_br ? "native" : "lifted", s_po ? "native" : "lifted", s_pc ? "native" : "lifted");
}

static inline uint32_t xf_w(const spu_context* ctx, uint32_t a) { uint32_t v; memcpy(&v, &ctx->ls_store[a], 4); return __builtin_bswap32(v); }
static inline __m128i xf_gpr(const spu_context* ctx, int r) { return _mm_loadu_si128((const __m128i*)(const void*)ctx->gpr[r]._u8); }
static inline void xf_sgpr(spu_context* ctx, int r, __m128i v) { _mm_storeu_si128((__m128i*)(void*)ctx->gpr[r]._u8, v); }
/* the n code words at code_base + lo are these (four at a time) */
static int xf_code_ok(const spu_context* ctx, uint32_t lo, const uint32_t* words, int n)
{
    if (ctx->code_base + lo + 4u * (uint32_t)n > SPU_LS_SIZE) return 0;
    const uint8_t* c = &ctx->ls_store[ctx->code_base + lo];
    const __m128i bsw = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    __m128i d = _mm_setzero_si128();
    int i = 0;
    for (; i + 4 <= n; i += 4)
        d = _mm_or_si128(d, _mm_xor_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)(c + 4 * i)), bsw),
                                          _mm_loadu_si128((const __m128i*)(const void*)(words + i))));
    if (!_mm_testz_si128(d, d)) return 0;
    for (; i < n; i++)
        if (xf_w(ctx, ctx->code_base + lo + 4u * (uint32_t)i) != words[i]) return 0;
    return 1;
}
/* lane-wise r + k * step (the SPU's a / ai in every lane, k times) */
static inline __m128i xf_step(__m128i r, __m128i step, uint32_t k) { return _mm_add_epi32(r, _mm_mullo_epi32(step, _mm_set1_epi32((int)k))); }
static inline __m128i xf_addk(__m128i r, int32_t d) { return _mm_add_epi32(r, _mm_set1_epi32(d)); }
static inline int xf_mxcsr_ok(void) { return (_mm_getcsr() & 0xE040u) == 0xE040u; }

/* ---- 0x3D48: the bit-reversal ---- */
static void br_exact_body(spu_context* ctx)
{
#include "audio_xform_tr_3d48.inc"
}
static void br_exact_swap(spu_context* ctx)
{
#include "audio_xform_tr_40ac.inc"
}
static void br_exact_iter(spu_context* ctx)
{
    br_exact_body(ctx);
    if (ctx->gpr[23]._u32[0] != 0) br_exact_swap(ctx);   /* 0x3DEC brnz $r23, 0x40AC */
}
static int br_3d48(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_xf, __ATOMIC_ACQUIRE) < 0, 0)) xf_init();
    if (!s_br) return 0;
    static const uint32_t wb[44] = {   /* 0x3D48..0x3DF4 */
        0x143C082Bu, 0x127FFFAAu, 0x1403C82Au, 0x0F5F15A8u, 0x0F5E0836u, 0x388A8737u, 0x180A8729u, 0x0C00139Bu,
        0x1C0354A4u, 0x388A0732u, 0x180A0735u, 0x388D872Fu, 0x180D8734u, 0x00200000u, 0x1C035AB3u, 0x3B891BB1u,
        0x1C035A30u, 0x1CFE0489u, 0x1C004818u, 0x3B8CD92Eu, 0x143FD894u, 0x3B8C17A2u, 0x1403C48Bu, 0x3FE00C10u,
        0x0F620A1Fu, 0x143FD721u, 0x143FD11Eu, 0x0F61109Cu, 0x0827CF1Du, 0x0C000591u, 0x1CFC0594u, 0x08274E1Au,
        0x58080492u, 0x3BA44A93u, 0x0B46CD19u, 0x0F608C8Cu, 0x1803100Au, 0x1403C505u, 0x58028497u, 0x1CFC028Du,
        0x0C00028Fu, 0x21005817u, 0x4020007Fu, 0x217FEA92u
    };
    static const uint32_t ws[29] = {   /* 0x40AC..0x411C */
        0x3400454Eu, 0x3883104Du, 0x340044CCu, 0x340004CBu, 0x127F9196u, 0x3BA3CAC2u, 0x3BA3674Au, 0x3BE166C9u,
        0x3BA52648u, 0x3BE2E5C7u, 0x0832A48Bu, 0x083223C6u, 0xB8B18596u, 0xB102E316u, 0x3B83E2C1u, 0x3B84443Du,
        0x881066C2u, 0x81B3A0C2u, 0x28831040u, 0x2400450Du, 0x340004BFu, 0x340044BEu, 0x878F5F93u, 0x876F9E93u,
        0x240004BCu, 0x240044BBu, 0x217F8692u, 0x4020007Fu, 0x327F9B80u
    };
    const unsigned long long nc = ++s_br_calls;
    if (s_br_stats && nc % s_br_stats == 0)
        fprintf(stderr, "[xform-native] bit-reversal 0x3D48: %llu calls, %llu declined, %llu iterations, %llu swaps natively, "
                "%llu iterations in the exact form\n", nc, s_br_decl, s_br_iters, s_br_swaps, s_br_exact);
    const uint32_t* q = ctx->gpr[22]._u32;
    const uint32_t* o = ctx->gpr[21]._u32;
    const uint32_t i0 = ctx->gpr[16]._u32[0], p0 = ctx->gpr[9]._u32[0], r32 = ctx->gpr[32]._u32[0];
    const uint32_t tba = ctx->gpr[14]._u32[0] & SPU_LS_MASK, sh = ctx->gpr[39]._u32[0] & 63u;
    if (!(q[0] == 0x10111213u && q[1] == 0x14151617u && q[2] == 0x08090A0Bu && q[3] == 0x0C0D0E0Fu &&
          (o[0] & o[1] & o[2] & o[3]) == 0xFFFFFFFFu && i0 < 4096u && tba + 16u <= SPU_LS_SIZE &&
          xf_code_ok(ctx, 0x3D48, wb, 44) && xf_code_ok(ctx, 0x40AC, ws, 29))) {
        s_br_decl++;
        return 0;
    }
    uint8_t tb[16];
    memcpy(tb, &ctx->ls_store[tba], 16);
#define BR_A(i) (r32 + ((sh >= 32u ? 0u : ((uint32_t)tb[(i) & 15u] << 8 | (uint32_t)tb[((i) >> 4) & 15u] << 4 | (uint32_t)tb[(i) >> 8]) >> sh) << 2))
    /* pass 1: n, and the last iteration before the last one that swaps */
    uint32_t n = 0, last = UINT32_MAX;
    for (uint32_t k = 0;; k++) {
        if (i0 + k >= 4096u) { s_br_decl++; return 0; }   /* the table index would pass 15 */
        const uint32_t i = i0 + k, p = p0 - 8u * (k + 1u), a = BR_A(i);
        const int more = p > r32;                         /* 0x3DC8 clgt $r18, $r9, $r32 */
        if (!more) { n = k + 1u; break; }
        if (p > a) {                                      /* 0x3DE0 clgt $r23, $r9, $r10 */
            if (a > SPU_LS_SIZE - 8u || p > SPU_LS_SIZE - 8u || (a < tba + 16u && a + 8u > tba) || (p < tba + 16u && p + 8u > tba)) {
                s_br_decl++;
                return 0;
            }
            last = k;
        }
    }
    s_br_iters += n;
    uint8_t* ls = ctx->ls_store;
    const __m128i R16 = xf_gpr(ctx, 16), R9 = xf_gpr(ctx, 9);
    unsigned long long ne = 0;
    if (last != UINT32_MAX) {
        for (uint32_t k = 0; k < last; k++) {
            const uint32_t i = i0 + k, p = p0 - 8u * (k + 1u), a = BR_A(i);
            if (p > a) {
                uint64_t x, y;
                memcpy(&x, ls + a, 8);
                memcpy(&y, ls + p, 8);
                memcpy(ls + a, &y, 8);
                memcpy(ls + p, &x, 8);
                s_br_swaps++;
            }
        }
        xf_sgpr(ctx, 16, xf_addk(R16, (int32_t)last));
        xf_sgpr(ctx, 9, xf_addk(R9, -(int32_t)(8u * last)));
        br_exact_iter(ctx);   /* iteration `last`, its swap included: the swap's registers */
        ne++;
    }
    xf_sgpr(ctx, 16, xf_addk(R16, (int32_t)(n - 1u)));
    xf_sgpr(ctx, 9, xf_addk(R9, -(int32_t)(8u * (n - 1u))));
    do { br_exact_iter(ctx); ne++; } while (ctx->gpr[18]._u32[0] != 0);
    s_br_exact += ne;
#undef BR_A
    return 1;
}

/* ---- the post loops ---- */
static void po_exact_3e90(spu_context* ctx)
{
#include "audio_xform_tr_3e90.inc"
}
static void po_exact_3f68(spu_context* ctx)
{
#include "audio_xform_tr_3f68.inc"
}
static void po_exact_4068(spu_context* ctx)
{
#include "audio_xform_tr_4068.inc"
}
static inline __m128i po_bsw(void) { return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline __m128 po_ld(const spu_context* ctx, uint32_t a)   /* the quadword at a (aligned), lane i = SPU word i */
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)&ctx->ls_store[a]), po_bsw()));
}
static inline void po_st(spu_context* ctx, uint32_t a, __m128 v)
{
    _mm_storeu_si128((__m128i*)(void*)&ctx->ls_store[a], _mm_shuffle_epi8(_mm_castps_si128(v), po_bsw()));
}
static inline void po_out(__m128 r, __m128i* acc) { *acc = _mm_max_epu32(*acc, _mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7FFFFFFF))); }
static inline int po_bad(__m128i acc) { return !_mm_testz_si128(_mm_cmpgt_epi32(acc, _mm_set1_epi32(0x7F7FFFFE)), _mm_set1_epi32(-1)); }
static inline __m128 po_fl(__m128 r) { return _mm_add_ps(r, _mm_setzero_ps()); }   /* -0 -> +0 (round toward zero) */
/* a shuffle pattern whose every word picks a whole word j (0..7) of the 32-byte pair: the word indices; else 0 */
static int po_pat(const spu_context* ctx, int r, __m256i* idx)
{
    int32_t v[8] = { 0 };
    for (int w = 0; w < 4; w++) {
        const uint32_t x = ctx->gpr[r]._u32[w], j = x >> 26;
        if (j > 7u || x != 0x00010203u + 0x04040404u * j) return 0;
        v[w] = (int32_t)j;
    }
    *idx = _mm256_loadu_si256((const __m256i*)(const void*)v);
    return 1;
}
#define PO_PERM(v, i) _mm256_castps256_ps128(_mm256_permutevar8x32_ps((v), (i)))
static inline __m256i po_swp(__m256i i) { return _mm256_xor_si256(i, _mm256_set1_epi32(4)); }               /* shufb(Y, X, p) on (X, Y) */
static inline __m256i po_lo(__m256i i) { return _mm256_and_si256(i, _mm256_set1_epi32(3)); }               /* shufb(X, X, p) on (X, Y) */
static inline __m256i po_hi(__m256i i) { return _mm256_or_si256(po_lo(i), _mm256_set1_epi32(4)); }        /* shufb(Y, Y, p) on (X, Y) */
static int po_stat(int i)
{
    static const char* const nm[3] = { "0x3E90", "0x3F68", "0x4068" };
    if (__builtin_expect(__atomic_load_n(&s_xf, __ATOMIC_ACQUIRE) < 0, 0)) xf_init();
    if (!s_po) return 0;
    const unsigned long long nc = ++s_po_calls[i];
    if (s_po_stats && nc % s_po_stats == 0)
        fprintf(stderr, "[xform-native] post loop %s: %llu calls, %llu declined, %llu iterations, %llu in the exact form\n",
                nm[i], nc, s_po_decl[i], s_po_iters[i], s_po_exact[i]);
    return 1;
}
static const uint32_t po_w1[50] = {   /* 0x3E90..0x3F54 */
    0x1CFC0993u, 0x34000A4Du, 0x18060B16u, 0x34000CCCu, 0x18060C99u, 0x340009C8u, 0x18088B0Du, 0x34000BCBu,
    0x18060B97u, 0x58034F3Au, 0xB873669Cu, 0xB833669Bu, 0xB25226AEu, 0xB15226A4u, 0xB13226A6u, 0xB9D226A7u,
    0x4020007Fu, 0xB8F226ABu, 0xE1054512u, 0xB95226A8u, 0x4020007Fu, 0xB93226A9u, 0xE886A709u, 0xB17226AAu,
    0xB8D2E61Fu, 0xB8B2E621u, 0xE7C564CAu, 0xB7B325A1u, 0xE786A38Bu, 0xB852241Bu, 0x58D1843Bu, 0xB7F3259Fu,
    0x58D16237u, 0xB812241Cu, 0xE6C56143u, 0x58CFDF35u, 0x58CF5E34u, 0xE6456041u, 0xE6655BBBu, 0x58C55B31u,
    0xE6055A35u, 0x588CD92Fu, 0xE1E69831u, 0x58C7578Eu, 0x58C74785u, 0x24000A0Eu, 0x1C040A14u, 0x24000985u,
    0x4020007Fu, 0x217FE7BAu
};
static const uint32_t po_w2[48] = {   /* 0x3F68..0x4024 */
    0x1CFC0993u, 0x34000A42u, 0x18044CC6u, 0x00200000u, 0x18048891u, 0x340009B5u, 0x38918B37u, 0x38919C3Bu,
    0xB1F0A11Cu, 0xB630A11Bu, 0xB10D612Eu, 0xB8AD6124u, 0xB88D6126u, 0xB86D6127u, 0x4020007Fu, 0xB7CD612Bu,
    0xE7856288u, 0xB82D6128u, 0x4020007Fu, 0xB80D6129u, 0xE0A6A1C4u, 0xB7ED612Au, 0xB7ADDDA1u, 0xB6CDDD9Fu,
    0xE6456041u, 0xB1CEDB9Fu, 0xE0869F3Fu, 0xB68D5A9Bu, 0x58CF5E2Fu, 0xB66EDBA1u, 0x58CD82BAu, 0xB60D5A9Cu,
    0xE7255A0Fu, 0x58CCD907u, 0x58C3820Cu, 0xE0455831u, 0xE2055D2Fu, 0x58C55C86u, 0xE0654607u, 0x58840122u,
    0xE3C68186u, 0x58C75118u, 0x58C74F17u, 0x24000A18u, 0x1C040A14u, 0x580509A5u, 0x24000997u, 0x217FE8A5u
};
static const uint32_t po_w3[16] = {   /* 0x4068..0x40A4 */
    0x18020396u, 0x3400102Bu, 0x4020007Fu, 0x388203A9u, 0x18024387u, 0x3885852Au, 0x58C5559Du, 0xB48AD59Bu,
    0xB50A949Fu, 0xB28A94A1u, 0x58CA122Eu, 0xF3850EAEu, 0x2400101Cu, 0x1C041020u, 0x5808164Fu, 0x217FF8CFu
};
/* the twelve patterns of 0x3E90 / 0x3F68 */
typedef struct { __m256i p27, p28, p31, p33, p36, p38, p39, p40, p41, p42, p43, p46; } po_pats;
static int po_pats_get(const spu_context* ctx, po_pats* P)
{
    return po_pat(ctx, 27, &P->p27) && po_pat(ctx, 28, &P->p28) && po_pat(ctx, 31, &P->p31) && po_pat(ctx, 33, &P->p33) &&
           po_pat(ctx, 36, &P->p36) && po_pat(ctx, 38, &P->p38) && po_pat(ctx, 39, &P->p39) && po_pat(ctx, 40, &P->p40) &&
           po_pat(ctx, 41, &P->p41) && po_pat(ctx, 42, &P->p42) && po_pat(ctx, 43, &P->p43) && po_pat(ctx, 46, &P->p46);
}
#define PO_M (SPU_LS_MASK & ~15u)

/* the game's twelve patterns (the module's table at 0x5AE0..0x5BC0): the loops then use fixed shuffles */
static int po_game(const po_pats* P)
{
#define PO_EQ(v, a, b, c, d) (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm256_castsi256_si128(v), _mm_setr_epi32(a, b, c, d))) == 0xFFFF)
    return PO_EQ(P->p27, 1, 0, 3, 2) && PO_EQ(P->p28, 3, 2, 1, 0) && PO_EQ(P->p31, 1, 1, 5, 5) && PO_EQ(P->p33, 0, 0, 4, 4) &&
           PO_EQ(P->p36, 6, 1, 4, 3) && PO_EQ(P->p38, 7, 0, 5, 2) && PO_EQ(P->p39, 1, 6, 3, 4) && PO_EQ(P->p40, 2, 5, 0, 7) &&
           PO_EQ(P->p41, 4, 3, 6, 1) && PO_EQ(P->p42, 5, 2, 7, 0) && PO_EQ(P->p43, 3, 4, 1, 6) && PO_EQ(P->p46, 0, 7, 2, 5);
#undef PO_EQ
}
/* shufb(X, Y, pattern): with g (the game's patterns) the fixed word shuffle, else the permute of (X, Y) = V by the
 * pattern's indices I */
#define PO_SH(V, I, X, Y, a, b, c, d) (g ? __builtin_shufflevector((X), (Y), a, b, c, d) : PO_PERM((V), (I)))

static inline __attribute__((always_inline)) uint32_t po_l1(spu_context* ctx, const po_pats* Pp, const int g)
{
    const po_pats P = *Pp;
    const __m128 c21 = _mm_castsi128_ps(xf_gpr(ctx, 21)), c26 = _mm_castsi128_ps(xf_gpr(ctx, 26)), c29 = _mm_castsi128_ps(xf_gpr(ctx, 29));
    const __m256i i28a = po_lo(P.p28), i27a = po_lo(P.p27), i27b = po_hi(P.p27), i28b = po_hi(P.p28);
    const __m256i i31x = po_swp(P.p31), i33x = po_swp(P.p33);
    const uint32_t p20 = ctx->gpr[20]._u32[0], p19 = ctx->gpr[19]._u32[0], p25 = ctx->gpr[25]._u32[0], p23 = ctx->gpr[23]._u32[0];
    const uint32_t st = ctx->gpr[24]._u32[0], r22 = ctx->gpr[22]._u32[0], r34 = ctx->gpr[34]._u32[0], r30 = ctx->gpr[30]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        if (!(r30 > r22 + st * (k + 1u) + r34)) break;   /* the last iteration: exactly */
        const uint32_t a = (p20 + 16u * k) & PO_M, b = (p19 - 16u * (k + 1u)) & PO_M;
        const uint32_t t1 = (p25 + st * k) & PO_M, t2 = (p23 + st * k) & PO_M;
        const __m128 A = po_ld(ctx, a), T1 = po_ld(ctx, t1), B = po_ld(ctx, b), T2 = po_ld(ctx, t2);
        const __m256 AB = _mm256_set_m128(B, A), TT = _mm256_set_m128(T2, T1);
        const __m128 r67 = PO_SH(AB, i28a, A, A, 3, 2, 1, 0), r65 = PO_SH(AB, i27a, A, A, 1, 0, 3, 2);
        const __m128 r18 = PO_SH(AB, P.p46, A, B, 0, 7, 2, 5), r10 = PO_SH(AB, P.p36, A, B, 6, 1, 4, 3);
        const __m128 r9 = PO_SH(AB, P.p38, A, B, 7, 0, 5, 2), r78 = PO_SH(AB, P.p39, A, B, 1, 6, 3, 4);
        const __m128 r71 = PO_SH(AB, P.p43, A, B, 3, 4, 1, 6), r74 = PO_SH(AB, P.p40, A, B, 2, 5, 0, 7);
        const __m128 r73 = PO_SH(AB, P.p41, A, B, 4, 3, 6, 1), r11 = PO_SH(AB, P.p42, A, B, 5, 2, 7, 0);
        const __m128 r70 = PO_SH(TT, P.p31, T1, T2, 1, 1, 5, 5), r69 = PO_SH(TT, P.p33, T1, T2, 0, 0, 4, 4);
        const __m128 r61 = PO_SH(TT, i33x, T2, T1, 0, 0, 4, 4), r63 = PO_SH(TT, i31x, T2, T1, 1, 1, 5, 5);
        const __m128 r66 = PO_SH(AB, i27b, B, B, 1, 0, 3, 2), r64 = PO_SH(AB, i28b, B, B, 3, 2, 1, 0);
        __m128i acc = _mm_setzero_si128();
        const __m128 r8 = _mm_fmadd_ps(r10, c21, r18), r68 = _mm_fmadd_ps(r78, c26, r9);
        const __m128 r62 = _mm_fmadd_ps(r73, c21, r74), r60 = _mm_fmadd_ps(r71, c26, r11);
        const __m128 r59 = _mm_mul_ps(r8, r70), r55 = _mm_mul_ps(r68, r69), r54 = _mm_fmadd_ps(r66, c21, r67);
        const __m128 r53 = _mm_mul_ps(r62, r63), r52 = _mm_mul_ps(r60, r61), r50 = _mm_fmadd_ps(r64, c21, r65);
        const __m128 r51 = _mm_fmadd_ps(r55, c21, r59), r49 = _mm_mul_ps(r54, c21), r48 = _mm_fmadd_ps(r52, c21, r53);
        const __m128 r47 = _mm_add_ps(r50, r51), r15 = _mm_fmadd_ps(r48, c26, r49);
        const __m128 r14 = _mm_mul_ps(r47, c29), r5 = _mm_mul_ps(r15, c29);
        po_out(r8, &acc); po_out(r68, &acc); po_out(r62, &acc); po_out(r60, &acc); po_out(r59, &acc); po_out(r55, &acc);
        po_out(r54, &acc); po_out(r53, &acc); po_out(r52, &acc); po_out(r50, &acc); po_out(r51, &acc); po_out(r49, &acc);
        po_out(r48, &acc); po_out(r47, &acc); po_out(r15, &acc); po_out(r14, &acc); po_out(r5, &acc);
        if (__builtin_expect(po_bad(acc), 0)) break;
        po_st(ctx, a, po_fl(r14));
        po_st(ctx, b, po_fl(r5));
    }
    return k;
}
static int po_3e90(spu_context* ctx)
{
    if (!po_stat(0)) return 0;
    po_pats P;
    if (!xf_mxcsr_ok() || !po_pats_get(ctx, &P) || !xf_code_ok(ctx, 0x3E90, po_w1, 50)) { s_po_decl[0]++; return 0; }
    const uint32_t k = po_game(&P) ? po_l1(ctx, &P, 1) : po_l1(ctx, &P, 0);
    s_po_iters[0] += k;
    const __m128i R24 = xf_gpr(ctx, 24);
    xf_sgpr(ctx, 19, xf_addk(xf_gpr(ctx, 19), -(int32_t)(16u * k)));
    xf_sgpr(ctx, 20, xf_addk(xf_gpr(ctx, 20), (int32_t)(16u * k)));
    xf_sgpr(ctx, 22, xf_step(xf_gpr(ctx, 22), R24, k));
    xf_sgpr(ctx, 25, xf_step(xf_gpr(ctx, 25), R24, k));
    xf_sgpr(ctx, 23, xf_step(xf_gpr(ctx, 23), R24, k));
    unsigned long long ne = 0;
    do { po_exact_3e90(ctx); ne++; } while (ctx->gpr[58]._u32[0] != 0);
    s_po_exact[0] += ne; s_po_iters[0] += ne;
    return 1;
}

static inline __attribute__((always_inline)) uint32_t po_l2(spu_context* ctx, const po_pats* Pp, const int g)
{
    const po_pats P = *Pp;
    const __m128 c21 = _mm_castsi128_ps(xf_gpr(ctx, 21)), c26 = _mm_castsi128_ps(xf_gpr(ctx, 26)), c29 = _mm_castsi128_ps(xf_gpr(ctx, 29));
    const __m256i i28a = po_lo(P.p28), i27a = po_lo(P.p27), i27b = po_hi(P.p27), i28b = po_hi(P.p28);
    const __m256i i31x = po_swp(P.p31), i33x = po_swp(P.p33);
    const uint32_t p20 = ctx->gpr[20]._u32[0], p19 = ctx->gpr[19]._u32[0], r25 = ctx->gpr[25]._u32[0], r17 = ctx->gpr[17]._u32[0];
    const uint32_t st = ctx->gpr[18]._u32[0], r22 = ctx->gpr[22]._u32[0], r56 = ctx->gpr[56]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        if (!(p19 - 16u * (k + 1u) > p20 + 16u * (k + 1u))) break;   /* the last iteration: exactly */
        const uint32_t a = (p20 + 16u * k) & PO_M, b = (p19 - 16u * (k + 1u)) & PO_M, r70 = r25 + r17 + st * k;
        const uint32_t u = (r22 + r70) & PO_M, v = (r56 + r70) & PO_M;
        const __m128 A = po_ld(ctx, a), B = po_ld(ctx, b), U = po_ld(ctx, u), V = po_ld(ctx, v);
        const __m256 AB = _mm256_set_m128(B, A), UV = _mm256_set_m128(V, U);
        const __m128 r15 = PO_SH(AB, i28a, A, A, 3, 2, 1, 0), r49 = PO_SH(AB, i27a, A, A, 1, 0, 3, 2);
        const __m128 r8 = PO_SH(AB, P.p46, A, B, 0, 7, 2, 5), r69 = PO_SH(AB, P.p36, A, B, 6, 1, 4, 3);
        const __m128 r68 = PO_SH(AB, P.p38, A, B, 7, 0, 5, 2), r67 = PO_SH(AB, P.p39, A, B, 1, 6, 3, 4);
        const __m128 r62 = PO_SH(AB, P.p43, A, B, 3, 4, 1, 6), r65 = PO_SH(AB, P.p40, A, B, 2, 5, 0, 7);
        const __m128 r64 = PO_SH(AB, P.p41, A, B, 4, 3, 6, 1), r63 = PO_SH(AB, P.p42, A, B, 5, 2, 7, 0);
        const __m128 r61 = PO_SH(UV, i33x, V, U, 0, 0, 4, 4), r54 = PO_SH(UV, i31x, V, U, 1, 1, 5, 5);
        const __m128 r14 = PO_SH(UV, P.p31, U, V, 1, 1, 5, 5), r51 = PO_SH(UV, P.p33, U, V, 0, 0, 4, 4);
        const __m128 r52 = PO_SH(AB, i27b, B, B, 1, 0, 3, 2), r48 = PO_SH(AB, i28b, B, B, 3, 2, 1, 0);
        __m128i acc = _mm_setzero_si128();
        const __m128 r60 = _mm_fmadd_ps(r69, c21, r8), r5 = _mm_fmadd_ps(r67, c26, r68);
        const __m128 r50 = _mm_fmadd_ps(r64, c21, r65), r4 = _mm_fmadd_ps(r62, c26, r63);
        const __m128 r47 = _mm_mul_ps(r60, r61), r58 = _mm_mul_ps(r5, r54), r7 = _mm_mul_ps(r50, r51), r12 = _mm_mul_ps(r4, r14);
        const __m128 r57 = _mm_fmadd_ps(r52, c21, r15), r2 = _mm_fmadd_ps(r48, c21, r49), r16 = _mm_fmadd_ps(r58, c21, r47);
        const __m128 r6 = _mm_mul_ps(r57, c21), r3 = _mm_fmadd_ps(r12, c21, r7), r34 = _mm_add_ps(r2, r16);
        const __m128 r30 = _mm_fmadd_ps(r3, c26, r6);
        const __m128 r24 = _mm_mul_ps(r34, c29), r23 = _mm_mul_ps(r30, c29);
        po_out(r60, &acc); po_out(r5, &acc); po_out(r50, &acc); po_out(r4, &acc); po_out(r47, &acc); po_out(r58, &acc);
        po_out(r7, &acc); po_out(r12, &acc); po_out(r57, &acc); po_out(r2, &acc); po_out(r16, &acc); po_out(r6, &acc);
        po_out(r3, &acc); po_out(r34, &acc); po_out(r30, &acc); po_out(r24, &acc); po_out(r23, &acc);
        if (__builtin_expect(po_bad(acc), 0)) break;
        po_st(ctx, a, po_fl(r24));
        po_st(ctx, b, po_fl(r23));
    }
    return k;
}
static int po_3f68(spu_context* ctx)
{
    if (!po_stat(1)) return 0;
    po_pats P;
    if (!xf_mxcsr_ok() || !po_pats_get(ctx, &P) || !xf_code_ok(ctx, 0x3F68, po_w2, 48)) { s_po_decl[1]++; return 0; }
    const uint32_t k = po_game(&P) ? po_l2(ctx, &P, 1) : po_l2(ctx, &P, 0);
    s_po_iters[1] += k;
    xf_sgpr(ctx, 19, xf_addk(xf_gpr(ctx, 19), -(int32_t)(16u * k)));
    xf_sgpr(ctx, 20, xf_addk(xf_gpr(ctx, 20), (int32_t)(16u * k)));
    xf_sgpr(ctx, 17, xf_step(xf_gpr(ctx, 17), xf_gpr(ctx, 18), k));
    unsigned long long ne = 0;
    do { po_exact_3f68(ctx); ne++; } while (ctx->gpr[37]._u32[0] != 0);
    s_po_exact[1] += ne; s_po_iters[1] += ne;
    return 1;
}

static int po_4068(spu_context* ctx)
{
    if (!po_stat(2)) return 0;
    __m256i p27, p31, p33;
    if (!xf_mxcsr_ok() || !po_pat(ctx, 27, &p27) || !po_pat(ctx, 31, &p31) || !po_pat(ctx, 33, &p33) ||
        !xf_code_ok(ctx, 0x4068, po_w3, 16)) {
        s_po_decl[2]++;
        return 0;
    }
    const __m128 c21 = _mm_castsi128_ps(xf_gpr(ctx, 21));
    const __m256i i27a = po_lo(p27);
    const uint32_t p32 = ctx->gpr[32]._u32[0], r7 = ctx->gpr[7]._u32[0], r8 = ctx->gpr[8]._u32[0], r9 = ctx->gpr[9]._u32[0];
    const uint32_t r10 = ctx->gpr[10]._u32[0], r44 = ctx->gpr[44]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        if (!(r44 > p32 + 16u * (k + 1u))) break;   /* the last iteration: exactly */
        const uint32_t x = (p32 + 16u * k) & PO_M, r22 = r7 + r9 * k + r8;
        const __m128 X = po_ld(ctx, x), T1 = po_ld(ctx, r22 & PO_M), T2 = po_ld(ctx, (r10 + r22) & PO_M);
        const __m256 XX = _mm256_set_m128(X, X), TT = _mm256_set_m128(T2, T1);
        __m128i acc = _mm_setzero_si128();
        const __m128 r29 = _mm_mul_ps(X, c21);
        const __m128 r36 = PO_PERM(XX, i27a), r40 = PO_PERM(TT, p31), r20 = PO_PERM(TT, p33);
        const __m128 r46 = _mm_mul_ps(r36, r40);
        const __m128 r28 = _mm_fmsub_ps(r29, r20, r46);
        po_out(r29, &acc); po_out(r46, &acc); po_out(r28, &acc);
        if (__builtin_expect(po_bad(acc), 0)) break;
        po_st(ctx, x, po_fl(r28));
    }
    s_po_iters[2] += k;
    xf_sgpr(ctx, 32, xf_addk(xf_gpr(ctx, 32), (int32_t)(16u * k)));
    xf_sgpr(ctx, 7, xf_step(xf_gpr(ctx, 7), xf_gpr(ctx, 9), k));
    unsigned long long ne = 0;
    do { po_exact_4068(ctx); ne++; } while (ctx->gpr[79]._u32[0] != 0);
    s_po_exact[2] += ne; s_po_iters[2] += ne;
    return 1;
}

/* ---- the output stage's loops: float to 16-bit PCM ---- */
static void pc_exact_45f8(spu_context* ctx)
{
#include "audio_xform_tr_45f8.inc"
}
static void pc_exact_4728(spu_context* ctx)
{
#include "audio_xform_tr_4728.inc"
}
static const uint32_t pc_w1[46] = {   /* 0x45F8..0x46AC */
    0x1CFC078Fu, 0x34FFC9C1u, 0x1CFC0C18u, 0x34000B3Fu, 0x1CF80993u, 0x340007C3u, 0x18034827u, 0x34000C44u,
    0x580707A5u, 0x340009C2u, 0x1C040B16u, 0x388406B6u, 0x3AA406B8u, 0x3AA9C8B3u, 0x3AA9CAAFu, 0x58D121C0u,
    0xB7D0A09Eu, 0x3AA9C92Bu, 0xB7A8201Fu, 0xE78F9FBDu, 0x58C75E3Bu, 0x5846DD8Cu, 0x814ECD8Cu, 0x5846850Bu,
    0x8106850Bu, 0x762B4407u, 0x55C003B7u, 0x3F8103BAu, 0x3F8203B9u, 0xB68D9BB8u, 0x3F8303B5u, 0x55C01D32u,
    0x55C01CAEu, 0x288406B4u, 0x55C01AAAu, 0x3889C8B1u, 0x1805C68Du, 0xB60C5933u, 0x2889C8B0u, 0x3889CAADu,
    0xB58B572Fu, 0x2889CAACu, 0x3889C929u, 0xB50A552Bu, 0x2889C928u, 0x217FE9A5u
};
static const uint32_t pc_w2[49] = {   /* 0x4728..0x47E8 */
    0x1CFC0B16u, 0x340049B9u, 0x18050D47u, 0x340009B8u, 0x18064A14u, 0x34000BB5u, 0x1C080993u, 0x34000B37u,
    0x1C040B97u, 0x340008B4u, 0x1C040891u, 0x340007A8u, 0x4020007Fu, 0x3EA00789u, 0x58044E46u, 0xB6CE5C20u,
    0x3AA487A7u, 0xB6689BA1u, 0x3AA547CFu, 0x58CD9AB2u, 0x3AB1C84Bu, 0xF62CDA32u, 0x58C7D8B0u, 0x5847582Fu,
    0x85AC0EAFu, 0x5846D6AEu, 0x8586D6AEu, 0x762B562Bu, 0x55C015A9u, 0x3F8115AAu, 0x3F821584u, 0xB30A1489u,
    0x3F831585u, 0x55C01503u, 0x55C0024Eu, 0x24000798u, 0x55C002CAu, 0x38848786u, 0xB04181A7u, 0x28848782u,
    0x388547CDu, 0xB993674Fu, 0x4020007Fu, 0x288547CCu, 0x1806478Fu, 0x3891C849u, 0xB912654Bu, 0x2891C848u,
    0x217FE846u
};
static int pc_stat(int i)
{
    static const char* const nm[2] = { "0x45F8", "0x4728" };
    if (__builtin_expect(__atomic_load_n(&s_xf, __ATOMIC_ACQUIRE) < 0, 0)) xf_init();
    if (!s_pc) return 0;
    const unsigned long long nc = ++s_pc_calls[i];
    if (s_pc_stats && nc % s_pc_stats == 0)
        fprintf(stderr, "[xform-native] output loop %s: %llu calls, %llu declined (MXCSR %llu, r30 %llu, r31 %llu, r27 %llu, r26 %llu, "
                "code %llu), %llu iterations, %llu in the exact form\n", nm[i], nc, s_pc_decl[i], i ? 0ull : s_pc_why[0],
                i ? 0ull : s_pc_why[1], i ? 0ull : s_pc_why[2], i ? 0ull : s_pc_why[3], i ? 0ull : s_pc_why[4], i ? 0ull : s_pc_why[5],
                s_pc_iters[i], s_pc_exact[i]);
    return 1;
}
/* a clamp constant: no lane with exponent 255 or of magnitude 2^31 or more (the clamped value then converts as cflts) */
static int pc_clamp_ok(const spu_context* ctx, int r)
{
    for (int w = 0; w < 4; w++)
        if (((ctx->gpr[r]._u32[w] >> 23) & 0xFFu) >= 158u) return 0;
    return 1;
}
/* fcgt / selb clamp to [lo, hi] as the SPU code: v = v > lo ? v : lo; v = v > hi ? hi : v; then cflts (scale 0) */
static inline __m128i pc_cvt(__m128 y, __m128 lo, __m128 hi)
{
    const __m128 v = _mm_blendv_ps(lo, y, _mm_cmpgt_ps(y, lo));
    return _mm_cvttps_epi32(_mm_blendv_ps(v, hi, _mm_cmpgt_ps(v, hi)));
}
static inline void pc_hw(spu_context* ctx, uint32_t a, uint32_t v)   /* the halfword at a (chx / shufb / stqx) */
{
    a &= SPU_LS_MASK & ~1u;
    ctx->ls_store[a] = (uint8_t)(v >> 8);
    ctx->ls_store[a + 1u] = (uint8_t)v;
}
static int pc_45f8(spu_context* ctx)
{
    if (!pc_stat(0)) return 0;
    __m256i p30, p31;
    const int why = !xf_mxcsr_ok() ? 0 : !po_pat(ctx, 30, &p30) ? 1 : !po_pat(ctx, 31, &p31) ? 2 : !pc_clamp_ok(ctx, 27) ? 3 :
                    !pc_clamp_ok(ctx, 26) ? 4 : !xf_code_ok(ctx, 0x45F8, pc_w1, 46) ? 5 : -1;
    if (why >= 0) {
        s_pc_decl[0]++;
        s_pc_why[why]++;
        return 0;
    }
    const __m128 c29 = _mm_castsi128_ps(xf_gpr(ctx, 29)), lo = _mm_castsi128_ps(xf_gpr(ctx, 27)), hi = _mm_castsi128_ps(xf_gpr(ctx, 26));
    const __m128 R32 = _mm_castsi128_ps(xf_gpr(ctx, 32));
    const uint32_t r15 = ctx->gpr[15]._u32[0], r24 = ctx->gpr[24]._u32[0], r19 = ctx->gpr[19]._u32[0], r22 = ctx->gpr[22]._u32[0];
    const uint32_t r13 = ctx->gpr[13]._u32[0], r16 = ctx->gpr[16]._u32[0], r23 = ctx->gpr[23]._u32[0], r28 = ctx->gpr[28]._u32[0];
    const uint32_t r17 = ctx->gpr[17]._u32[0], r21 = ctx->gpr[21]._u32[0], r18 = ctx->gpr[18]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        const uint32_t q15 = r15 - 16u * (k + 1u);
        if (!(q15 > r28)) break;   /* the last iteration: exactly */
        const uint32_t q19 = r19 - 32u * k, q13 = r13 + r23 * k;
        const __m128 P = po_ld(ctx, (q19 - 16u) & PO_M), T = po_ld(ctx, (r22 + 16u * k) & PO_M), W = po_ld(ctx, q15 & PO_M);
        const __m128 D = po_ld(ctx, (r24 - 16u * (k + 1u)) & PO_M), Q = po_ld(ctx, (q19 - 32u) & PO_M);
        const __m128 r64 = _mm_mul_ps(W, D);
        const __m128 r62 = PO_PERM(_mm256_set_m128(Q, P), p30), r61 = PO_PERM(_mm256_set_m128(R32, r64), p31);
        const __m128 r60 = _mm_fmadd_ps(T, r62, r61), r59 = _mm_mul_ps(r60, c29);
        __m128i acc = _mm_setzero_si128();
        po_out(r64, &acc); po_out(r60, &acc); po_out(r59, &acc);
        if (__builtin_expect(po_bad(acc), 0)) break;
        const __m128i y = pc_cvt(r59, lo, hi);
        const uint32_t r39 = r16 + q13;
        pc_hw(ctx, q13 + r16, (uint32_t)_mm_extract_epi32(y, 0));
        pc_hw(ctx, r17 + r39, (uint32_t)_mm_extract_epi32(y, 1));
        pc_hw(ctx, r21 + r39, (uint32_t)_mm_extract_epi32(y, 2));
        pc_hw(ctx, r18 + r39, (uint32_t)_mm_extract_epi32(y, 3));
    }
    s_pc_iters[0] += k;
    xf_sgpr(ctx, 15, xf_addk(xf_gpr(ctx, 15), -(int32_t)(16u * k)));
    xf_sgpr(ctx, 24, xf_addk(xf_gpr(ctx, 24), -(int32_t)(16u * k)));
    xf_sgpr(ctx, 19, xf_addk(xf_gpr(ctx, 19), -(int32_t)(32u * k)));
    xf_sgpr(ctx, 22, xf_addk(xf_gpr(ctx, 22), (int32_t)(16u * k)));
    xf_sgpr(ctx, 13, xf_step(xf_gpr(ctx, 13), xf_gpr(ctx, 23), k));
    unsigned long long ne = 0;
    do { pc_exact_45f8(ctx); ne++; } while (ctx->gpr[37]._u32[0] != 0);
    s_pc_exact[0] += ne; s_pc_iters[0] += ne;
    return 1;
}
static int pc_4728(spu_context* ctx)
{
    if (!pc_stat(1)) return 0;
    __m256i p32, p33;
    if (!xf_mxcsr_ok() || !po_pat(ctx, 32, &p32) || !po_pat(ctx, 33, &p33) || !pc_clamp_ok(ctx, 29) || !pc_clamp_ok(ctx, 27) ||
        !xf_code_ok(ctx, 0x4728, pc_w2, 49)) {
        s_pc_decl[1]++;
        return 0;
    }
    const __m128 c31 = _mm_castsi128_ps(xf_gpr(ctx, 31)), lo = _mm_castsi128_ps(xf_gpr(ctx, 29)), hi = _mm_castsi128_ps(xf_gpr(ctx, 27));
    const __m128 R34 = _mm_castsi128_ps(xf_gpr(ctx, 34));
    const uint32_t r22 = ctx->gpr[22]._u32[0], r19 = ctx->gpr[19]._u32[0], r23 = ctx->gpr[23]._u32[0], r17 = ctx->gpr[17]._u32[0];
    const uint32_t r15 = ctx->gpr[15]._u32[0], r20 = ctx->gpr[20]._u32[0], r25 = ctx->gpr[25]._u32[0], r26 = ctx->gpr[26]._u32[0];
    const uint32_t r16 = ctx->gpr[16]._u32[0], r18 = ctx->gpr[18]._u32[0], r21 = ctx->gpr[21]._u32[0], r28 = ctx->gpr[28]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        if (!(r28 > r17 + 16u * (k + 1u))) break;   /* the last iteration: exactly */
        const uint32_t q19 = r19 + 32u * k, q15 = r15 + r25 * k, r71 = r26 + r20 + r25 * k;
        const __m128 S = po_ld(ctx, (q19 + 16u) & PO_M), R = po_ld(ctx, q19 & PO_M), E = po_ld(ctx, (r23 + 16u * k) & PO_M);
        const __m128 U = po_ld(ctx, (r22 - 16u * (k + 1u)) & PO_M), C = po_ld(ctx, (r17 + 16u * k) & PO_M);
        const __m128 r54 = PO_PERM(_mm256_set_m128(S, R), p32), r51 = PO_PERM(_mm256_set_m128(R34, U), p33);
        const __m128 r50 = _mm_mul_ps(E, r54), r49 = _mm_fmsub_ps(C, r51, r50), r48 = _mm_mul_ps(r49, c31);
        __m128i acc = _mm_setzero_si128();
        po_out(r50, &acc); po_out(r49, &acc); po_out(r48, &acc);
        if (__builtin_expect(po_bad(acc), 0)) break;
        const __m128i y = pc_cvt(r48, lo, hi);
        pc_hw(ctx, q15, (uint32_t)_mm_extract_epi32(y, 0));
        pc_hw(ctx, q15 + r18, (uint32_t)_mm_extract_epi32(y, 1));
        pc_hw(ctx, q15 + r21, (uint32_t)_mm_extract_epi32(y, 2));
        pc_hw(ctx, r16 + r71, (uint32_t)_mm_extract_epi32(y, 3));
    }
    s_pc_iters[1] += k;
    xf_sgpr(ctx, 22, xf_addk(xf_gpr(ctx, 22), -(int32_t)(16u * k)));
    xf_sgpr(ctx, 19, xf_addk(xf_gpr(ctx, 19), (int32_t)(32u * k)));
    xf_sgpr(ctx, 23, xf_addk(xf_gpr(ctx, 23), (int32_t)(16u * k)));
    xf_sgpr(ctx, 17, xf_addk(xf_gpr(ctx, 17), (int32_t)(16u * k)));
    xf_sgpr(ctx, 20, xf_step(xf_gpr(ctx, 20), xf_gpr(ctx, 25), k));
    xf_sgpr(ctx, 15, xf_step(xf_gpr(ctx, 15), xf_gpr(ctx, 25), k));
    unsigned long long ne = 0;
    do { pc_exact_4728(ctx); ne++; } while (ctx->gpr[70]._u32[0] != 0);
    s_pc_exact[1] += ne; s_pc_iters[1] += ne;
    return 1;
}

__attribute__((constructor)) static void xf_register(void)
{
    spu_native_register_ex(XF_ANY_IMAGE, 0x3D48u, br_3d48, XF_NCK_REGION, "bit-reversal relocmod_008f7300:0x3D48");
    spu_native_register_ex(XF_ANY_IMAGE, 0x3E90u, po_3e90, XF_NCK_REGION, "post loop relocmod_008f7300:0x3E90");
    spu_native_register_ex(XF_ANY_IMAGE, 0x3F68u, po_3f68, XF_NCK_REGION, "post loop relocmod_008f7300:0x3F68");
    spu_native_register_ex(XF_ANY_IMAGE, 0x4068u, po_4068, XF_NCK_REGION, "post loop relocmod_008f7300:0x4068");
    spu_native_register_ex(XF_ANY_IMAGE, 0x45F8u, pc_45f8, XF_NCK_REGION, "output loop relocmod_008f7300:0x45F8");
    spu_native_register_ex(XF_ANY_IMAGE, 0x4728u, pc_4728, XF_NCK_REGION, "output loop relocmod_008f7300:0x4728");
}
