/* inFAMOUS 2: the title's audio writer (Wwise on the second SPURS instance's SPU, host thread ps3-spu2) -- an integer loop
 * of its voice decoder relocmod_008f7300 natively (agent se3, 2026-12-01; docs/AUDIO_TIMING.md section 12):
 *
 * 0x1B10..0x1B6C (in 0x1888's unpack stage), a scatter-add, one word an SPU iteration:
 *     x = the word at r10; b = the word at r82 + 4 * r81; the word at b + 4 * r80 += x;
 *     r80 += r81; r81 = (r81 + 1) & 1; r10 += 4; r11 += 1, while r12 > r11 (signed)
 * (r81 alternates 0 / 1: the words go to two arrays in turn, the second one's index advancing.) Integer only, so exact
 * by construction: every iteration but the last does the same loads and the one store in the SPU's order (each read
 * after the previous iteration's store), on word-aligned addresses (the SPU's rotqby / cwx then pick exactly that word;
 * an iteration whose address is not word-aligned stops the native and it and the rest run in the lift's statements,
 * audio_unpack_tr_1b10.inc, as does always the last one). The registers the loop carries (r10 r11 r80 r81, every lane)
 * are stepped as the SPU would; everything else the loop writes is rewritten by the last iteration.
 * Declines (the lifted loop runs) unless the code words match this game's (the native is registered for any image),
 * r10 and r82 are word-aligned and the loop runs at least twice.
 *
 * PS3_NATIVE_SCATTER (default 1; 0 = the lifted loop, as before). PS3_NATIVE_SCATTER_STATS=<n>: a line every n calls. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register_ex(int image_id, uint32_t addr, int (*fn)(spu_context*), uint32_t ck_flags, const char* name);
#define UP_ANY_IMAGE (-1)
#define UP_NCK_REGION 1u

static int s_up = -1, s_sa;
static unsigned long long s_sa_stats, s_sa_calls, s_sa_decl, s_sa_iters, s_sa_exact;

static void up_init(void)
{
    const char* e = getenv("PS3_NATIVE_SCATTER");
    const char* st = getenv("PS3_NATIVE_SCATTER_STATS");
    s_sa = !(e && e[0] == '0');
    s_sa_stats = st ? strtoull(st, NULL, 10) : 0;
    __atomic_store_n(&s_up, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[unpack-native] PS3_NATIVE_SCATTER: the voice decoder's scatter-add loop 008f7300:0x1B10 %s\n",
            s_sa ? "native" : "lifted");
}
static inline uint32_t up_w(const spu_context* ctx, uint32_t a) { uint32_t v; memcpy(&v, &ctx->ls_store[a & (SPU_LS_MASK & ~3u)], 4); return __builtin_bswap32(v); }
static inline void up_ww(spu_context* ctx, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(&ctx->ls_store[a & (SPU_LS_MASK & ~3u)], &v, 4); }
static inline __m128i up_gpr(const spu_context* ctx, int r) { return _mm_loadu_si128((const __m128i*)(const void*)ctx->gpr[r]._u8); }
static inline void up_sgpr(spu_context* ctx, int r, __m128i v) { _mm_storeu_si128((__m128i*)(void*)ctx->gpr[r]._u8, v); }
/* the n code words (n a multiple of 4) at code_base + lo are these, four at a time */
static int up_code_ok(const spu_context* ctx, uint32_t lo, const uint32_t* words, int n)
{
    if (ctx->code_base + lo + 4u * (uint32_t)n > SPU_LS_SIZE || (n & 3)) return 0;
    const uint8_t* c = &ctx->ls_store[ctx->code_base + lo];
    const __m128i bsw = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    __m128i d = _mm_setzero_si128();
    for (int i = 0; i < n; i += 4)
        d = _mm_or_si128(d, _mm_xor_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)(c + 4 * i)), bsw),
                                          _mm_loadu_si128((const __m128i*)(const void*)(words + i))));
    return _mm_testz_si128(d, d);
}

static void sa_exact_1b10(spu_context* ctx)
{
#include "audio_unpack_tr_1b10.inc"
}
static int sa_1b10(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_up, __ATOMIC_ACQUIRE) < 0, 0)) up_init();
    if (!s_sa) return 0;
    static const uint32_t words[24] = {   /* 0x1B10..0x1B6C */
        0x0F60A8A6u, 0x34000525u, 0x0F60A819u, 0x1C00458Bu, 0x1C0068A4u, 0x00200000u, 0x18149323u, 0x38949322u,
        0x4802C617u, 0x00200000u, 0x18146850u, 0x3B82929Fu, 0x14005251u, 0x1C01050Au, 0x4020007Fu, 0x3B88D118u,
        0x18060CA1u, 0x38860CA0u, 0x3AC60C9Du, 0x3B88501Eu, 0x1807CF1Cu, 0xB3480E1Du, 0x28860C9Au, 0x217FF497u
    };
    const unsigned long long nc = ++s_sa_calls;
    if (s_sa_stats && nc % s_sa_stats == 0)
        fprintf(stderr, "[unpack-native] scatter-add 0x1B10: %llu calls, %llu declined, %llu iterations, %llu in the exact form\n",
                nc, s_sa_decl, s_sa_iters, s_sa_exact);
    const uint32_t p10 = ctx->gpr[10]._u32[0], r82 = ctx->gpr[82]._u32[0], r11 = ctx->gpr[11]._u32[0];
    const int32_t r12 = (int32_t)ctx->gpr[12]._u32[0];
    if ((p10 & 3u) || (r82 & 3u) || !(r12 > (int32_t)(r11 + 1u)) || !up_code_ok(ctx, 0x1B10, words, 24)) {
        s_sa_decl++;
        return 0;
    }
    uint32_t r80 = ctx->gpr[80]._u32[0], r81 = ctx->gpr[81]._u32[0];
    uint32_t k = 0;
    for (; k < 65536u; k++) {
        if (!(r12 > (int32_t)(r11 + k + 1u))) break;      /* 0x1B30 cgt $r23, $r12, $r11: the last iteration, exactly */
        const uint32_t pb = r82 + 4u * r81;               /* the base word (r81's lane 0 is 0 / 1 after the first iteration) */
        if (pb & 3u) break;
        const uint32_t x = up_w(ctx, p10 + 4u * k);       /* lqd r37 at r10; rotqby: the word at r10 */
        const uint32_t b = up_w(ctx, pb);                 /* lqx r34; rotqby: the word at r82 + 4 * r81 */
        const uint32_t t = 4u * r80 + b;                  /* lqx r32 / cwx / stqx at r25 + r24 */
        if (t & 3u) break;
        up_ww(ctx, t, up_w(ctx, t) + x);
        r80 += r81;
        r81 = (r81 + 1u) & 1u;
    }
    s_sa_iters += k;
    /* the carried registers, every lane, k steps */
    __m128i R80 = up_gpr(ctx, 80), R81 = up_gpr(ctx, 81);
    const __m128i one = _mm_set1_epi32(1);
    for (uint32_t i = 0; i < k && i < 2u; i++) { R80 = _mm_add_epi32(R80, R81); R81 = _mm_and_si128(_mm_add_epi32(R81, one), one); }
    if (k > 2u) {   /* from the third step on, every lane alternates 0 / 1: two steps add (0 + 1) to r80 */
        const uint32_t m = k - 2u;
        R80 = _mm_add_epi32(R80, _mm_add_epi32(_mm_mullo_epi32(_mm_set1_epi32((int)(m / 2u)), one), _mm_and_si128(R81, _mm_set1_epi32(-(int)(m & 1u)))));
        if (m & 1u) R81 = _mm_xor_si128(R81, one);
    }
    up_sgpr(ctx, 80, R80);
    up_sgpr(ctx, 81, R81);
    up_sgpr(ctx, 10, _mm_add_epi32(up_gpr(ctx, 10), _mm_set1_epi32((int)(4u * k))));
    up_sgpr(ctx, 11, _mm_add_epi32(up_gpr(ctx, 11), _mm_set1_epi32((int)k)));
    unsigned long long ne = 0;
    do { sa_exact_1b10(ctx); ne++; } while (ctx->gpr[23]._u32[0] != 0);
    s_sa_exact += ne; s_sa_iters += ne;
    return 1;
}

__attribute__((constructor)) static void up_register(void)
{
    spu_native_register_ex(UP_ANY_IMAGE, 0x1B10u, sa_1b10, UP_NCK_REGION, "scatter-add relocmod_008f7300:0x1B10");
}
