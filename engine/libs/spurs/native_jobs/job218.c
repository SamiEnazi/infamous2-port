/* job218.c -- job module 218 (jobmod_ab654d30fd90_efe70), the per-object skeletal animation, as a PC function on the job
 * runner (wws_njob.h, Track B2). STAGE 0: the inputs are found and checked in guest memory and the object's animation
 * program is walked; nothing is computed yet, every job declines (the lifted job runs) with one reason bit per program
 * opcode it holds, so the replay prints the opcode coverage. Off in the game (PS3_NATIVE_J218=1 turns it on there: it
 * only declines); the replay runs it always. work/maps/native-port-plan.md, the 218 entry, says what is left.
 *
 * What the job is (read from the SPU code, LS addresses = the module's; checked on the 95 recorded jobs of spu3-p2,
 * ck-rec2, ck-rec3: 17 rigs, every program walks to its end with the lengths below):
 *  - entry 0x13E70 -> main 0x4FE0 (frame 672 B; the job state S = sp+160, 400 bytes zeroed, S+0x50 = the 160-byte kick
 *    record copied from the parameters). getbuf (job context +52) of sets 1, 2, 3.
 *  - buffers: set 1 = the rig (plain load, shared: the job manager keeps it between jobs of the same rig; 0x120..0x3A70 B),
 *    set 2 = the command list (plain load, 16 B per layer: clip header EA, u16 clip header size | u16 flags, float frame,
 *    word), set 3 = scratch (no load).
 *  - parameters (the 160-byte kick record): +0x40 the root 4x4 (world), +0x80 EA of the 4x4 per bone output (N x 64 B),
 *    +0x84 EA of the 3x4 palette (N x 48 B), +0x88 EA of the 32-byte record; +0x8C, +0x90.. owner fields.
 *  - rig: u16 offsets from its start; rig+0x30 = the Edge skeleton ("ES03", rig+4+u16(rig+4)), bone count u16 at rig+2
 *    (0xC6 = 198 in the first recording); rig+16+u16(rig+16) = the animation program.
 *  - phase A, 0x14088 / 0x4568 / 0x14450 / 0x14950: the clip headers and clip data GETs (the job's own fetches), Edge's
 *    evaluate per layer (0x18EC0 + decoders; natives/spu/job218_clip_native.c is its LS port) and the layer blend 0x16320
 *    (job218_native.c / native_218.c); then a GET at 0x5638 and the stream reader set up by 0x6648 (sp+32: per-job values
 *    the program's ops read, u16 cursor at +8).
 *  - phase B, the program: one op byte at the step, dispatch 0x56A8 (table 0x56CC, ops 0..17; 1 and 2 hang = unused).
 *    op : handler   length (bytes)                                     jobs using it (of 95)
 *     0 : 0x578C    end: pose -> 3x4 0x17780, root 0x5814, palette 0x18B80, 4x4 0x4F60, the PUTs   95
 *     3 : 0x4200    8   FK 0x179C0 (u16 +4 = first joint, u16 +6 = count / 4)                          95
 *     4 : 0x4160    8   0x186A0, same arguments as op 3                                                58
 *     5 : 0xF0E0    al4(6+2n) + (n>1 ? 4n : 0) + (fl&8 ? 12 : 0)  weighted point constraint          0
 *     6 : 0xF328    al4(6+2n) + (n>1 ? 4n : 0) + (fl&8 ? 16 : 0)                                   58
 *     7 : 0xF758    al4(6+2n) + 32n                                                                58
 *     8 : 0x11330   al4(8 + 8*b3 + 16*u16(+4) + 2*(b1+b2))                                         58
 *     9 : 0x6CE0    4   reads up to 2 stream values (0x66F8 gate)                                  68
 *    10 : 0x7220    4                                                                              58
 *    11 : 0xB2D0    4                                                                              39
 *    12 : 0x6810    16                                                                             20
 *    13 : 0xB258    4                                                                              58
 *    14 : 0xEFD0    4                                                                               6
 *    15 : 0xA420    180                                                                            58
 *    16 : 0xA828    84  (0x66F8 gate, then 0x8608)                                                 58
 *    17 : 0xBE58    4                                                                              58
 *    (fl = byte +1, n = u16 +4, b1..b3 = bytes +1..+3, al4 = round up to 4; lengths count from the op byte)
 *    Props (37 jobs) run "9 3 0" or "3 0"; characters (58) run ~30 steps with ops 3,4,6-13,15-17.
 *
 * STAGE 1 (this file + job218_kernels.h): a job with ONE animation leaf (kick +0x8C == 1, one command-list entry)
 * whose program is "3 0" or "9 3 0" -- the props -- runs whole here, on host buffers; every other job declines.
 * The leaf (read from the SPU code with an SPU interpreter over the recordings; offsets = the Edge "EA05" header):
 *  - cl entry: +0 header EA, +4 u16 header bytes, +6 u16 (0), +8 float time, +12 (0).
 *  - header H: +8 float frequency, +0xE u16 joints, +0x12 u16 frame sets + 1, +0x30 u32 user channels, +0x38 /
 *    +0x3C self-relative offsets of the frame-set DMA array {u32 size, u32 offset from H} and info array {u16 base
 *    frame, u16 intervals}.
 *  - t = time * frequency (< 0 -> 0); frame = (u32)t; the frame set by the job's binary search on the base frames;
 *    t -= base; f = (u32)t; f > n -> f = n, frac = 1.0, else frac = t - f. Pose = the skeleton's default pose
 *    (skel +0x18 self-relative), then the clip sampler (0x18EC0) over the frame set's data (H EA + offset, size).
 *    The job requires skeleton joints == clip joints and skeleton user channels == H +0x30 (else it stops: declined).
 *  - op 9: reads the per-job stream past the command list; for these jobs the stream lies past the loaded buffer
 *    (stale local store on the PS3), taken as empty: op 9 does nothing (it did nothing in every recording).
 *  - op 3: FK 0x179C0 of the pair list rig +6 (self-relative) + 16 * u16(+4), 4 * u16(+6) pairs; the root's parent is
 *    the identity joint (q 0,0,0,1, t 0, s 1).
 *  - op 0: pose -> 3x4 (0x17780), M = root x [M; 0 0 0 1] (0x5814, the kick's 4x4 at +0x40, w of rows 0-2 = 0 and
 *    of row 3 = 1), palette = M x inverse bind (0x18B80; inverse binds N x 48 at the EA rig +0x24), 4x4 = the 3x4
 *    transposed with 0 0 0 1 (0x4F60). PUTs: palette N x 48 -> kick +0x84, the user channels (16-byte rounded) ->
 *    kick +0x88 if nonzero, 4x4 N x 64 -> kick +0x80. A list output (kick +0x98) declines.
 * The kernels work in a per-thread scratch buffer (J218_AR bytes) at fixed offsets; their dummy "sp" points into
 * an unused part of it. Characters (ops 4, 6-8, 10-17) still decline.
 *
 * STAGE 1b: the props' blend trees. Buffer set 2 is a LIST load (the descriptor's list flag; stage 1 took it for a
 * plain 16-byte load, which only the replay's rebuilt inputs made true: in the game it declined every job).
 * Element 0 = the command list: 16 B per leaf (as above), then 16 B per blend node {u16 type, u16 left, u16 right,
 * u16 0, float factor, u32 0}, a child = 0x8000 | leaf or 0x4000 | node; kick +0x8C = nodes << 16 | leaves. The
 * other elements are the program's streams (kick +0x98 / +0x9A: their sizes).
 *  - the evaluator (0x14D78 walk, 0x145CC node): every recorded prop tree is a chain of type-0 nodes, node k =
 *    blend(k ? node k-1 : leaf 0, leaf k+1): leaf 0 into the result slot, each further leaf into a second slot
 *    (default pose first), then the pose blend 0x16320 over the joints and the channel blend 0x17280 over the user
 *    channels, in place in the result slot, by the node's factor.
 *  - weight bytes: a clip with header +0x28 != 0 brings that many bytes at header EA + (+0x34): one per joint
 *    (rounded up to 4 joints), then one per user channel; a slot without them counts as all 255, a blend's result
 *    always has them. A weight 0 keeps the other slot's value. Channels whose flag byte (skeleton +0x2C,
 *    self-relative) has bit 0 are kept in 0..1.
 *  - a clip with no frame set (header +0x12 == 1, data size 0) is sampled like the others (constants only).
 * Other tree shapes, node types 1-6 (0x16A30 / 0x17500), leaves with flags (the characters') decline.
 *
 * PS3_NATIVE_J218=0: off in the game (wws_njob.c; default on: a declined job runs lifted). The replay runs it always.
 * Replay (spu3-p2, ck-rec2, ck-rec3): 37 exact (every prop: 22 single-leaf, 15 trees), 58 declined (the
 * characters), 0 wrong; 3.1 / 9.7 us/job warm (spu3-p2 / ck-rec2).
 * (2026-12-10) Stage 2 below runs the 58 characters whole (PS3_NATIVE_J218_CHAR=0: lifted in the game): replay 95 of
 * 95 exact (FTOL 256), 0 wrong; warm best us/job, all 218 jobs of a set, native vs lifted: AVX2 build 17 / 27 / 46
 * vs 27 / 42 / 69, SSE4.1 build ~29 / 45 / 80 vs 46 / 69 / 118 (spu3-p2 / ck-rec2 / ck-rec3). */
/* (2026-12-10) built twice, as the cull jobs (cull_core.h): here for AVX2 + FMA3 (the lifted SPU code this exe runs
 * on such a CPU needs them already; spu_helpers.h's fused multiply-add is then one vfmadd instead of two doubles),
 * job218_v2.c again for SSE4.1 (NJ_V2, wws_nmod_218_v2); wws_njob.c takes the table by cpuid. */
#if !defined(NJ_V2) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#define J218_PUSHED 1
#ifndef __FMA__
#define __FMA__ 1
#endif
#endif
/* (native/spu3, 2026-12-10) job218_avx.c: the SSE4.1 twin's formulas compiled for AVX without AVX2 / FMA3 (Sandy /
 * Ivy Bridge, e.g. the i7-3770 of GitHub #15, which runs the v2 module): VEX encoding and the fused multiply-add's
 * doubles four lanes in one 256-bit op (spu_helpers.h SPU_XFMA_AVX1; the same truncations, so the v2 twin's bits). */
#if defined(NJ_V2) && defined(NJ_AVX1) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx,sse4.2,popcnt"))), apply_to = function)
#define J218_PUSHED 1
#define SPU_XFMA_AVX1 1
#endif
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include <immintrin.h>

/* the lean SPU float ops under the SPU threads' MXCSR (as job204.c) */
#define spu_fa   spu_fa_lean
#define spu_fs   spu_fs_lean
#define spu_fm   spu_fm_lean
#define spu_fma  spu_fma_lean
#define spu_fms  spu_fms_lean
#define spu_fnms spu_fnms_lean
#define J218_AR 0x40000u
#include "job218_kernels.h"

static inline uint32_t R16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }

/* Fallback reasons: the input checks, "the program holds op N" (not ported yet), then the stage-1 leaf checks */
enum { FB_BUF = 1u << 0, FB_EA = 1u << 1, FB_PROG = 1u << 2, FB_TREE = 1u << 3, FB_OP0 = 1u << 4 };
#define FB_OP(n) (FB_OP0 << (n))          /* bits 4..21 */
enum { FB_CLIP = 1u << 22, FB_RIG = 1u << 23, FB_LIST = 1u << 24, FB_KERN = 1u << 25, FB_CHAR = 1u << 26, FB_OPN = 1u << 27,
       FB_LAY = 1u << 28, FB_A = 1u << 29 };
static const char* const s_reasons[] = { "BUF", "EA", "PROG", "TREE",
    "OP0", "OP1", "OP2", "OP3", "OP4", "OP5", "OP6", "OP7", "OP8", "OP9", "OP10", "OP11", "OP12", "OP13", "OP14", "OP15",
    "OP16", "OP17", "CLIP", "RIG", "LIST", "KERN", "CHAR", "OPNAT", "LAYOUT", "PHASEA", NULL };

#define MAX_STEPS 1024
#define MAX_BONES 512u

static inline uint32_t al4(uint32_t x) { return (x + 3u) & ~3u; }
static inline uint32_t al16(uint32_t x) { return (x + 15u) & ~15u; }
static inline void W32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* the length of the step at p (bytes from the op byte), 0 = an op the job does not run */
static uint32_t step_len(const uint8_t* p)
{
    const uint32_t n = R16(p + 4);
    switch (p[0]) {
    case 3: case 4: return 8;
    case 9: case 10: case 11: case 13: case 14: case 17: return 4;
    case 12: return 16;
    case 15: return 180;
    case 16: return 84;
    case 5: return al4(6 + 2 * n) + (n > 1 ? 4 * n : 0) + ((p[1] & 8) ? 12 : 0);
    case 6: return al4(6 + 2 * n) + (n > 1 ? 4 * n : 0) + ((p[1] & 8) ? 16 : 0);
    case 7: return al4(6 + 2 * n) + 32 * n;
    case 8: return al4(8 + 8 * (uint32_t)p[3] + 16 * n + 2 * ((uint32_t)p[1] + p[2]));
    default: return 0;
    }
}

/* the scratch buffer's layout (offsets; the kernels address it as their working memory) */
enum { A_ID = 0x100u, A_H = 0x1000u, A_C = 0x5000u, A_POSE = 0xE000u, A_MP = 0x16000u, A_M = 0x1E000u, A_M4 = 0x26000u,
       A_PAL = 0x2E000u, A_PL = 0x36000u, A_T = 0x38000u, A_SP = 0x3FE00u };
/* a pose slot at P: 48 bytes a joint (rounded up to 4 joints), the user channels (16-rounded + 16), the weight bytes
 * (joints rounded to 4, then channels rounded to 4) -- the job's own layout */
#define TREE_MAX_N 320u                  /* a tree's second slot (A_T .. A_SP - 0x600) holds this much */
#define TREE_MAX_U 256u
#if defined(_WIN32)
static __declspec(thread) uint8_t* t_ar;
#else
static __thread uint8_t* t_ar;
#endif

/* the leaf: clip header / frame set -> local pose (slot P) + user channels in L; *has_w = the clip brought weight
 * bytes (header +0x28 bytes at header EA + (+0x34)), copied behind the channels. 0 = done, else a reason */
static uint32_t leaf218(wws_njob* nj, uint8_t* L, const uint8_t* cl, uint32_t N, uint32_t skelU, const uint8_t* dpose,
                        uint32_t P, uint32_t* has_w)
{
    const uint32_t hEA = R32(cl), hsz = R16(cl + 4), time = R32(cl + 8);
    if (R16(cl + 6) || R32(cl + 12) || (hEA & 15u) || hsz < 0x60u || hsz > 0x4000u) return FB_CLIP;
    const uint8_t* H = nj->read(nj, hEA, hsz);
    if (!H) { nj->bad_ea = hEA; nj->bad_size = hsz; return FB_EA; }
    if (R32(H) != 0x45413035u) return FB_CLIP;                                       /* "EA05" */
    const uint32_t freq = R32(H + 8), cJ = R16(H + 0xE), nfs = R16(H + 0x12);
    if (cJ != N || R32(H + 0x30) != skelU || nfs < 1u || nfs > 0x400u) return FB_CLIP;
    const uint32_t od = R32(H + 0x38), oi = R32(H + 0x3C);
    if (!od || !oi || od > hsz || oi > hsz) return FB_CLIP;
    const uint32_t dma = 0x38u + od, info = 0x3Cu + oi;
    if (dma + 8u * nfs > hsz || info + 4u * nfs > hsz) return FB_CLIP;
    /* time -> frame set, (n, f, frac): 0x153B4 / 0x15928 */
    const u128 z = S(0);
    u128 t = spu_fm(S(time), S(freq));
    t = spu_selb(t, z, spu_fcgt_lean(z, t));
    const uint32_t frame = spu_cfltu(t, 173)._u32[0] & 0xFFFFu;
    uint32_t lo = 0, hi = nfs - 1u, r9 = 1;
    while (hi > r9) {
        const uint32_t mid = (lo + hi) >> 1;
        if (R16(H + info + 4u * mid) > frame) hi = mid; else { lo = mid; r9 = mid + 1u; }
    }
    const uint32_t base = R16(H + info + 4u * lo), n = R16(H + info + 4u * lo + 2u);
    const u128 t2 = spu_fs(t, spu_cuflt(S(base), 155));
    uint32_t f = spu_cfltu(t2, 173)._u32[0], frac;
    if (f > n) { f = n; frac = 0x3F800000u; }
    else frac = spu_fs(t2, spu_cuflt(S(f), 155))._u32[0];
    /* the frame set's data */
    const uint32_t dsz = R32(H + dma + 8u * lo) & 0x7FFFu, dEA = hEA + R32(H + dma + 8u * lo + 4u);
    const uint8_t* D = dsz ? nj->read(nj, dEA, dsz) : NULL;       /* a clip of constants only has no frame-set data */
    if (dsz && !D) { nj->bad_ea = dEA; nj->bad_size = dsz; return FB_EA; }
    const uint32_t g4 = (N + 3u) & ~3u, chan = P + 48u * g4, wgt = chan + al16(4u * skelU) + 16u;
    const uint32_t wsz = R32(H + 0x28), wn = g4 + ((skelU + 3u) & ~3u);
    *has_w = wsz != 0;
    if (wsz) {
        const uint32_t wEA = hEA + R32(H + 0x34);
        if (wsz < wn || wsz > 0x600u || (wEA & 15u)) return FB_CLIP;
        const uint8_t* Wb = nj->read(nj, wEA, wsz);
        if (!Wb) { nj->bad_ea = wEA; nj->bad_size = wsz; return FB_EA; }
        memcpy(L + wgt, Wb, wn);
    }
    const uint32_t C = A_C + (dEA & 127u);
    memcpy(L + A_H, H, hsz); memset(L + A_H + hsz, 0, 16);
    if (dsz) memcpy(L + C, D, dsz);
    memset(L + C + dsz, 0, 16);
    /* the default pose, then the sampler */
    memcpy(L + P, dpose, 48u * N);
    memset(L + P + 48u * N, 0, 48u * (g4 - N) + al16(4u * skelU) + 16u);
    u128 g[10];
    memset(g, 0, sizeof g);
    g[1]._u32[0] = A_SP; g[3]._u32[0] = P; g[4]._u32[0] = chan; g[5]._u32[0] = A_H; g[6]._u32[0] = C;
    g[7]._u32[0] = n; g[8]._u32[0] = f; g[9]._u32[0] = frac;
    if (!clip_core(L, g)) return FB_KERN;
    return 0;
}

/* ---- the blend node (0x145CC, type 0): slot B (the left child, the result in place) with slot C by the node's
 * factor T and the slots' weight bytes (mb / mc = 0: that slot has none = all 255). The pose blend 0x16320
 * (natives/spu/job218_native.c's exact math: slerp by the module's acos / sin polynomials, lerp of translation and
 * scale) and the channel blend 0x17280 (the same factor s, lerp, the rig's clamp flag). Lane = joint / channel. */
#define BK255 0x3F808081u     /* 256/255 */
#define BQ0   0x3F7F0000u     /* 255/256 */
#define BQ1   0x3B000000u     /* 1/512 */
static inline u128 bl_sin(u128 x)
{
    const u128 x2 = spu_fm(x, x);
    return spu_fm(spu_fma(spu_fma(spu_fma(spu_fma(S(S4), x2, S(S3)), x2, S(S2)), x2, S(S1)), x2, S(ONE)), x);
}
/* the blend factor s of each lane (and the lanes' weights as floats) */
static inline u128 bl_factor(u128 vmB, u128 vmC, u128 T, u128* wBo, u128* wCo)
{
    const u128 one = S(ONE);
    const u128 wB = spu_fm(spu_cuflt(vmB, 147), S(BK255));
    const u128 wC = spu_fm(spu_cuflt(vmC, 147), S(BK255));
    const u128 gt = spu_fcgt_lean(wC, wB);
    const u128 mx = spu_selb(wB, wC, gt);
    const u128 r = spu_fi(mx, spu_frest(mx));
    const u128 rc = spu_fma(spu_fnms(mx, r, one), r, r);
    const u128 u = spu_selb(spu_fm(T, wC), spu_fs(spu_fma(T, wB, wC), wB), gt);
    *wBo = wB; *wCo = wC;
    return spu_fm(u, rc);
}
static inline void bl_wout(uint8_t* w, u128 wB, u128 wC, u128 s)
{
    const u128 wo = spu_fnms(wB, s, spu_fma(wC, s, wB));
    const u128 qb = spu_cflts(spu_fma(wo, S(BQ0), S(BQ1)), 165);
    for (int j = 0; j < 4; j++) {
        const int32_t q = (int32_t)qb._u32[j];
        w[j] = (uint8_t)(q > 255 ? 255 : q < 0 ? 0 : q);
    }
}
/* 4 joints (48 B each, big-endian) <-> 12 vectors, vector k = word k of the 4 joints */
static inline __m128i bl_bswap(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3));
}
static inline void bl_ld4(const uint8_t* p, u128 V[12])
{
    for (int g = 0; g < 3; g++) {
        __m128 r0 = _mm_castsi128_ps(bl_bswap(_mm_loadu_si128((const __m128i*)(p + 16 * g))));
        __m128 r1 = _mm_castsi128_ps(bl_bswap(_mm_loadu_si128((const __m128i*)(p + 48 + 16 * g))));
        __m128 r2 = _mm_castsi128_ps(bl_bswap(_mm_loadu_si128((const __m128i*)(p + 96 + 16 * g))));
        __m128 r3 = _mm_castsi128_ps(bl_bswap(_mm_loadu_si128((const __m128i*)(p + 144 + 16 * g))));
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        V[4 * g + 0] = spu__xs(_mm_castps_si128(r0)); V[4 * g + 1] = spu__xs(_mm_castps_si128(r1));
        V[4 * g + 2] = spu__xs(_mm_castps_si128(r2)); V[4 * g + 3] = spu__xs(_mm_castps_si128(r3));
    }
}
static inline void bl_st4(uint8_t* p, const u128 V[12])
{
    for (int g = 0; g < 3; g++) {
        __m128 r0 = _mm_castsi128_ps(spu__xl(V[4 * g + 0])), r1 = _mm_castsi128_ps(spu__xl(V[4 * g + 1]));
        __m128 r2 = _mm_castsi128_ps(spu__xl(V[4 * g + 2])), r3 = _mm_castsi128_ps(spu__xl(V[4 * g + 3]));
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        _mm_storeu_si128((__m128i*)(p + 16 * g), bl_bswap(_mm_castps_si128(r0)));
        _mm_storeu_si128((__m128i*)(p + 48 + 16 * g), bl_bswap(_mm_castps_si128(r1)));
        _mm_storeu_si128((__m128i*)(p + 96 + 16 * g), bl_bswap(_mm_castps_si128(r2)));
        _mm_storeu_si128((__m128i*)(p + 144 + 16 * g), bl_bswap(_mm_castps_si128(r3)));
    }
}
static inline u128 bl_w4(const uint8_t* p, int m)      /* 4 weight bytes as words (255 when not masked) */
{
    if (!m) return S(255u);
    uint32_t w; memcpy(&w, p, 4);
    return spu__xs(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)w)));
}
static void blend_pose(uint8_t* L, uint32_t B, uint32_t MB, int mb, uint32_t C, uint32_t MC, int mc, uint32_t Tw, uint32_t n)
{
    const u128 one = S(ONE), zero = S(0), T = S(Tw);
    for (uint32_t i0 = 0; i0 < n; i0 += 4) {
        u128 Bv[12], Cv[12], O[12], vmB, vmC, wB, wC;
        bl_ld4(L + B + 48u * i0, Bv);
        bl_ld4(L + C + 48u * i0, Cv);
        vmB = bl_w4(L + MB + i0, mb);
        vmC = bl_w4(L + MC + i0, mc);
        const u128 s = bl_factor(vmB, vmC, T, &wB, &wC);
        const u128 d = spu_fma(Bv[3], Cv[3], spu_fma(Bv[2], Cv[2], spu_fma(Bv[1], Cv[1], spu_fm(Bv[0], Cv[0]))));
        const u128 oms = spu_fs(one, s);
        const u128 sg = spu_selb(one, S(MONE), spu_fcgt_lean(zero, d));
        const u128 ad = spu_fm(d, sg);
        const u128 p = spu_fnms(ad, spu_fnms(ad, spu_fnms(ad, spu_fm(ad, S(A3)), S(A2)), S(A1)), S(A0));
        const u128 e = spu_fs(one, ad);
        const u128 y = spu_fi(e, spu_frsqest(e));
        const u128 th = spu_fm(p, spu_fnms(y, ad, y));
        const u128 sth = bl_sin(th), sa = bl_sin(spu_fm(oms, th)), sb = bl_sin(spu_fm(s, th));
        const u128 ri = spu_fi(sth, spu_frest(sth));
        const u128 lin = spu_fcgt_lean(ad, S(LIN));
        const u128 kB = spu_selb(spu_fm(sa, ri), oms, lin);
        const u128 kC = spu_selb(spu_fm(sb, ri), s, lin);
        for (int k = 0; k < 4; k++) O[k] = spu_fma(spu_fm(Cv[k], sg), kC, spu_fm(Bv[k], kB));
        for (int k = 4; k < 12; k++) O[k] = spu_fnms(Bv[k], s, spu_fma(Cv[k], s, Bv[k]));
        /* a weight byte 0: that joint is the other slot's raw bits (C's 0 first, then B's 0 wins) */
        const __m128i z0 = _mm_setzero_si128(), b0 = _mm_cmpeq_epi32(spu__xl(vmB), z0), c0 = _mm_cmpeq_epi32(spu__xl(vmC), z0);
        for (int k = 0; k < 12; k++)
            O[k] = spu__xs(_mm_blendv_epi8(_mm_blendv_epi8(spu__xl(O[k]), spu__xl(Bv[k]), c0), spu__xl(Cv[k]), b0));
        bl_st4(L + B + 48u * i0, O);
        bl_wout(L + MB + i0, wB, wC, s);
    }
}
/* blend_pose for the characters, in plain SSE under the SPU threads' MXCSR: the same formulas; fma fused through
 * doubles (spu__xfma_rz: multiply then add moved palettes past the replay's tolerance), no SPU range fix-ups (the poses are unit quaternions and metres); the SPU's estimates
 * (frsqest / frest + fi, ~15 bits) kept, as IEEE sqrt / divide moved the palettes by 1e-4. Groups whose
 * 8 weight bytes are all 255 take the node's one factor (computed once by the exact bl_factor). */
static inline __m128 pc_f(uint32_t x) { return _mm_castsi128_ps(_mm_set1_epi32((int)x)); }
static inline __m128 pc_fma(__m128 a, __m128 b, __m128 c) { return spu__xfma_rz(a, b, c); }
static inline __m128 pc_fnms(__m128 a, __m128 b, __m128 c) { return spu__xfma_rz(_mm_xor_ps(a, pc_f(0x80000000u)), b, c); }   /* c - a b */
/* spu_frsqest / spu_frest without the u128 round trip (the same tables and exponent rules) */
static inline __m128i pc_frsqest(__m128i a)
{
    const __m128i ix = _mm_and_si128(_mm_srli_epi32(a, 18), _mm_set1_epi32(0x3F));
    const __m128i ex = _mm_and_si128(_mm_srli_epi32(a, 23), _mm_set1_epi32(0xFF));
    const __m128i fr = _mm_set_epi32((int)spu_frsqest_fraction_lut[_mm_extract_epi32(ix, 3)], (int)spu_frsqest_fraction_lut[_mm_extract_epi32(ix, 2)],
                                     (int)spu_frsqest_fraction_lut[_mm_extract_epi32(ix, 1)], (int)spu_frsqest_fraction_lut[_mm_cvtsi128_si32(ix)]);
    __m128i re = _mm_sub_epi32(_mm_set1_epi32(190), _mm_srli_epi32(_mm_add_epi32(ex, _mm_set1_epi32(1)), 1));
    re = _mm_blendv_epi8(re, _mm_set1_epi32(0xFF), _mm_cmpeq_epi32(ex, _mm_setzero_si128()));
    return _mm_or_si128(_mm_slli_epi32(re, 23), _mm_and_si128(fr, _mm_set1_epi32(0x7FFFFF)));
}
static inline __m128i pc_frest(__m128i a)
{
    const __m128i ix = _mm_and_si128(_mm_srli_epi32(a, 18), _mm_set1_epi32(0x1F));
    const __m128i ex = _mm_and_si128(_mm_srli_epi32(a, 23), _mm_set1_epi32(0xFF));
    const __m128i fr = _mm_set_epi32((int)spu_frest_fraction_lut[_mm_extract_epi32(ix, 3)], (int)spu_frest_fraction_lut[_mm_extract_epi32(ix, 2)],
                                     (int)spu_frest_fraction_lut[_mm_extract_epi32(ix, 1)], (int)spu_frest_fraction_lut[_mm_cvtsi128_si32(ix)]);
    __m128i re = _mm_sub_epi32(_mm_set1_epi32(253), ex);
    re = _mm_andnot_si128(_mm_cmpgt_epi32(ex, _mm_set1_epi32(252)), re);                 /* exp >= 253: 0 */
    re = _mm_blendv_epi8(re, _mm_set1_epi32(0xFF), _mm_cmpeq_epi32(ex, _mm_setzero_si128()));
    return _mm_or_si128(_mm_or_si128(_mm_and_si128(a, _mm_set1_epi32((int)0x80000000u)), _mm_slli_epi32(re, 23)),
                        _mm_and_si128(fr, _mm_set1_epi32(0x7FFFFF)));
}
static inline __m128 pc_sin(__m128 x)
{
    const __m128 x2 = _mm_mul_ps(x, x);
    return _mm_mul_ps(pc_fma(pc_fma(pc_fma(pc_fma(pc_f(S4), x2, pc_f(S3)), x2, pc_f(S2)), x2, pc_f(S1)), x2, pc_f(ONE)), x);
}
static void blend_pose_pc(uint8_t* L, uint32_t B, uint32_t MB, uint32_t C, uint32_t MC, uint32_t Tw, uint32_t n)
{
    const __m128 one = pc_f(ONE);
    u128 wF, wF2;
    const u128 sFu = bl_factor(S(255u), S(255u), S(Tw), &wF, &wF2);
    uint8_t wFb[4];
    bl_wout(wFb, wF, wF2, sFu);
    const __m128 sF = _mm_castsi128_ps(spu__xl(sFu));
    for (uint32_t i0 = 0; i0 < n; i0 += 4) {
        u128 Bu[12], Cu[12], O[12];
        bl_ld4(L + B + 48u * i0, Bu);
        bl_ld4(L + C + 48u * i0, Cu);
        __m128 Bv[12], Cv[12];
        for (int k = 0; k < 12; k++) { Bv[k] = _mm_castsi128_ps(spu__xl(Bu[k])); Cv[k] = _mm_castsi128_ps(spu__xl(Cu[k])); }
        uint32_t wb4, wc4;
        memcpy(&wb4, L + MB + i0, 4); memcpy(&wc4, L + MC + i0, 4);
        __m128 s;
        __m128i b0 = _mm_setzero_si128(), c0 = _mm_setzero_si128();
        u128 wB, wC, su;
        const int full = (wb4 & wc4) == 0xFFFFFFFFu;
        if (full) s = sF;
        else {
            const u128 vmB = bl_w4(L + MB + i0, 1), vmC = bl_w4(L + MC + i0, 1);
            su = bl_factor(vmB, vmC, S(Tw), &wB, &wC);
            s = _mm_castsi128_ps(spu__xl(su));
            b0 = _mm_cmpeq_epi32(spu__xl(vmB), _mm_setzero_si128()); c0 = _mm_cmpeq_epi32(spu__xl(vmC), _mm_setzero_si128());
        }
        const __m128 d = pc_fma(Bv[3], Cv[3], pc_fma(Bv[2], Cv[2], pc_fma(Bv[1], Cv[1], _mm_mul_ps(Bv[0], Cv[0]))));
        const __m128 oms = _mm_sub_ps(one, s);
        const __m128 neg = _mm_cmplt_ps(d, _mm_setzero_ps());
        const __m128 sg = _mm_blendv_ps(one, pc_f(MONE), neg);
        const __m128 ad = _mm_mul_ps(d, sg);
        const __m128 p = pc_fnms(ad, pc_fnms(ad, pc_fnms(ad, _mm_mul_ps(ad, pc_f(A3)), pc_f(A2)), pc_f(A1)), pc_f(A0));
        const __m128 e = _mm_sub_ps(one, ad);
        const u128 eu = spu__xs(_mm_castps_si128(e));
        const __m128 y = _mm_castsi128_ps(spu__xl(spu_fi(eu, spu__xs(pc_frsqest(_mm_castps_si128(e))))));
        const __m128 th = _mm_mul_ps(p, pc_fnms(y, ad, y));
        const __m128 sth = pc_sin(th), sa = pc_sin(_mm_mul_ps(oms, th)), sb = pc_sin(_mm_mul_ps(s, th));
        const u128 su_ = spu__xs(_mm_castps_si128(sth));
        const __m128 ri = _mm_castsi128_ps(spu__xl(spu_fi(su_, spu__xs(pc_frest(_mm_castps_si128(sth))))));
        const __m128 lin = _mm_cmpgt_ps(ad, pc_f(LIN));
        const __m128 kB = _mm_blendv_ps(_mm_mul_ps(sa, ri), oms, lin);
        const __m128 kC = _mm_blendv_ps(_mm_mul_ps(sb, ri), s, lin);
        for (int k = 0; k < 4; k++) O[k] = spu__xs(_mm_castps_si128(pc_fma(_mm_mul_ps(Cv[k], sg), kC, _mm_mul_ps(Bv[k], kB))));
        for (int k = 4; k < 12; k++)
            O[k] = spu__xs(_mm_castps_si128(pc_fnms(Bv[k], s, pc_fma(Cv[k], s, Bv[k]))));
        if (!full)
            for (int k = 0; k < 12; k++)
                O[k] = spu__xs(_mm_blendv_epi8(_mm_blendv_epi8(spu__xl(O[k]), spu__xl(Bu[k]), c0), spu__xl(Cu[k]), b0));
        bl_st4(L + B + 48u * i0, O);
        if (full) memcpy(L + MB + i0, wFb, 4);
        else bl_wout(L + MB + i0, wB, wC, su);
    }
}
static void blend_chan(uint8_t* L, uint32_t B, uint32_t MB, int mb, uint32_t C, uint32_t MC, int mc, const uint8_t* fl,
                       uint32_t Tw, uint32_t n)
{
    const u128 one = S(ONE), zero = S(0), T = S(Tw);
    for (uint32_t i0 = 0; i0 < n; i0 += 4) {
        u128 wB, wC;
        const u128 Bv = spu__xs(bl_bswap(_mm_loadu_si128((const __m128i*)(L + B + 4u * i0))));
        const u128 Cv = spu__xs(bl_bswap(_mm_loadu_si128((const __m128i*)(L + C + 4u * i0))));
        const u128 vmB = bl_w4(L + MB + i0, mb), vmC = bl_w4(L + MC + i0, mc);
        const u128 s = bl_factor(vmB, vmC, T, &wB, &wC);
        const u128 O = spu_fnms(Bv, s, spu_fma(Cv, s, Bv));
        const __m128i z0 = _mm_setzero_si128();
        const u128 v = spu__xs(_mm_blendv_epi8(_mm_blendv_epi8(spu__xl(O), spu__xl(Bv), _mm_cmpeq_epi32(spu__xl(vmC), z0)), spu__xl(Cv),
                                               _mm_cmpeq_epi32(spu__xl(vmB), z0)));
        u128 cl = spu_selb(v, one, spu_fcgt_lean(v, one));          /* flag bit 0: the channel is kept in 0..1 */
        cl = spu_selb(cl, zero, spu_fcgt_lean(zero, v));
        for (int j = 0; j < 4; j++)
            W32(L + B + 4u * (i0 + j), i0 + j < n && (fl[i0 + j] & 1) ? cl._u32[j] : v._u32[j]);
        bl_wout(L + MB + i0, wB, wC, s);
    }
}

/* ==== STAGE 2: the characters, whole, on an LS-shaped mirror ====
 * The character jobs' program ops (4, 6-17) exist as native C over the SPU's local-store layout (natives/spu/
 * job218_ops_native.c: plain C for ops 8 and 9; the others: the handler this PC translated, step_lifted below). Their
 * inputs are LS addresses (the job state S, the stream state R, the pose arrays S points at), so the whole job runs
 * here on a per-thread 256 KB buffer laid out as the SPU's local store: the job code at 0x4000 (read once from the
 * code buffer's EA), the buffer sets at the LSAs the job manager gives them, main's frame at the SPU's own sp. No SPU
 * runs: the program VM is a C loop calling the ops through spu_native_entry on a context whose local store is the
 * mirror; op 3 (FK) and op 0 are the exact kernels of job218_kernels.h on the mirror; the PUTs come last, so any
 * decline (an op path no recording had, an unread shape) leaves nothing written. */
#define C_SP 0x3F690u         /* main's sp: the job starts at r1 0x3F990 (every recording), entry 0x13E70 -0x60, main -0x2A0 */
#define C_S  (C_SP + 160u)    /* the job state S (400 B) */
#define C_R  (C_SP + 32u)     /* the stream state R (0x6648) */
static SPU_THREAD_LOCAL spu_context* t_mc;
static SPU_THREAD_LOCAL uint32_t t_mc_code;          /* bytes of job code in the mirror (0: not loaded) */
int spu_native_entry(spu_context* ctx, uint32_t addr);
/* the VM's handlers (dispatch 0x56A8, table 0x56CC; the stubs 0x5B10.. pass r3 = step, r4 = S, r5 = R) */
static const uint32_t s_oph[18] = { 0, 0, 0, 0x4200, 0x4160, 0xF0E0, 0xF328, 0xF758, 0x11330, 0x6CE0, 0x7220, 0xB2D0,
                                    0x6810, 0xB258, 0xEFD0, 0xA420, 0xA828, 0xBE58 };
/* (2026-12-14) One step runs lifted, not the whole job. A step without a native (since 2026-12-15 all but
 * ops 3, 8, 9 and 0), or one on an unread path: natives leave the local store and the registers as they were and return 0. Until now
 * that dropped the whole job: in the crowd (m07, v2, 4C/8T) 62% of the ~6,000 pose jobs a second ran again from the start
 * in SPU form, ~230 us against ~48, 93% of them for one step of op 10, 15 or 17. The job's context here (t_mc) is a whole
 * SPU context with module 218's code in its local store, the caller's registers set per step, so the lifted handler of that
 * one step runs on it and the next step is native again. Not op 9: its jump table leaves the C function for the
 * dispatcher (job218_ops_native.c, nochk). On since 2026-12-14: replay 95 of 95 exact on v3 and v2 with every step but op 9 forced through here; crowd corner, v2,
 * 4C/8T: 117.4 -> 128.6 fps, low 110.5 -> 123.4. PS3_NATIVE_J218_STEP=0: the whole job runs lifted, as before. */
typedef void (*spu_fn218)(spu_context*);
extern spu_fn218 spu_lookup(uint32_t addr, int image_id);
static int s_step = -1;
static volatile long long s_stepn[18], s_steps_all;
static int step_lifted(spu_context* ctx, uint32_t op, uint32_t step, uint32_t S, uint32_t R, uint32_t sp)
{
    if (__builtin_expect(s_step < 0, 0)) { const char* e = getenv("PS3_NATIVE_J218_STEP"); s_step = !(e && e[0] == '0'); }
    if (!s_step || op == 9u) return 0;
    const spu_fn218 fn = spu_lookup(s_oph[op], 218);
    if (!fn) return 0;
    memset(ctx->gpr, 0, 16 * 12);
    ctx->gpr[0] = spu_link(0x56C8u);
    ctx->gpr[1]._u32[0] = sp; ctx->gpr[3]._u32[0] = step; ctx->gpr[4]._u32[0] = S; ctx->gpr[5]._u32[0] = R;
    ctx->gpr[6]._u32[0] = step;
    const int32_t si = (int32_t)ctx->image_id;
    ctx->host_depth++;                                   /* a call made from C, as the lifted code makes one */
    fn(ctx);
    spu_drain_call(ctx, 0x56C8u);
    ctx->host_depth--;
    spu_img_restore(ctx, si);
    if (ctx->gpr[1]._u32[0] != sp) return 0;             /* it did not come back as a call does: the whole job lifted */
    __atomic_add_fetch(&s_stepn[op], 1, __ATOMIC_RELAXED);
    const long long n = __atomic_add_fetch(&s_steps_all, 1, __ATOMIC_RELAXED);
    if (n == 1 || (n & 0x1FFFF) == 0) {
        char b[300]; int k = 0;
        for (int i = 4; i < 18; i++) if (s_stepn[i]) k += snprintf(b + k, sizeof b - (size_t)k, " op%d:%lld", i, s_stepn[i]);
        fprintf(stderr, "[j218] single steps run lifted inside native pose jobs (PS3_NATIVE_J218_STEP): %lld%s\n", n, b);
    }
    return 1;
}
static inline uint32_t C32(const uint8_t* L, uint32_t a) { return R32(L + (a & 0x3FFFFu)); }
static uint32_t fnv32(const uint8_t* p, uint32_t n)
{
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x01000193u;
    return h;
}
/* J218_VMSTATE=<dir> (replay diagnostics): the local store at the VM's first dispatch, as the SPU interpreter left
 * it (tools/spuemu/t_vmdump.py: <dir>/<FNV-1a of the kick record>.A.ls), replaces phase A: checks the VM + op 0 alone */
static const char* s_vmstate;
static int s_vmstate_init;

/* ---- phase A for the characters (0x4FE0 .. the VM's first dispatch), on the mirror at the SPU's addresses ----
 * The job state S (400 B at sp+160): +0x50 the kick record, +0xF0 the identity joint, +0x120.. main's locals (rig,
 * skeleton, counts, rig tables, the set-2 stream pointers, set 3, then the buffers op 0 and the ops use); the Edge
 * context S+0..0x4F is phase A's own (the VM never reads it: not built here). The blend tree is Edge's walk 0x14D78
 * over the command list 0x42A0 compiles: post-order, left child first, each leaf sampled into a new pose slot (slot k
 * at e0 + k * slot size, e0 = set 3 + 3 clip buffers of 0x2100), each type-0 node blending the two top slots into the
 * lower one (0x145C8 with slots (1, 1, 0)), so the result is slot 0 = e0. A leaf (0x15180..0x15C1C, 0x15F84..):
 * the clip's joints of the default pose, its channels zeroed, the sampler 0x18EC0, the skeleton's joints / channels
 * the clip lacks = default pose / 0, weight bytes (the clip's, else 255 for its joints / channels and 0 past them);
 * then the leaf callback 0x4828 (phase 0): the rig's channel-threshold table (rig +24 entries at rig +26, 20 B each:
 * channel c; c < 0.99 -> c = 0 and the joints of list A get weight 0, else c = 1 and list B's), and when the leaf
 * word +12 has flag bit 0, the rig's channel program 0x4680 / 0x4030 (rig +14: 8-byte steps {1, -, -, negate, u16
 * c0, u16 c1}: swap channels c0 / c1, negated when asked, and their weight bytes; c0 == c1: negate); then a leaf with
 * entry +6 == 1 is mirrored, 0x18CA0 (rig +10 pair table, rig +12 pairs). After the walk (0x53E0..0x56A8): the
 * buffers op 0 and the ops use, allocated in set 3 around the result (0x5400 loop), the first al16(4 U) bytes of the
 * result's channels copied to the channel record, the joints the clips never animate (rig +0 total > N) GET from
 * the EA at rig +0x20 behind the result's N joints, the inverse binds GET from rig +0x24, the stream state R (0x6648). */
/* -DJ218_PROFILE: cycle counts per part of the character jobs, printed every 500 jobs (J218_PROF=1) */
#ifdef J218_PROFILE
static SPU_THREAD_LOCAL unsigned long long t_pr[24]; static SPU_THREAD_LOCAL unsigned t_prn;
#define PR_AT(v) const unsigned long long v = __rdtsc()
#define PR_ADD(i, v) (t_pr[i] += __rdtsc() - (v))
#else
#define PR_AT(v) ((void)0)
#define PR_ADD(i, v) ((void)0)
#endif
#define J218_TH 0x3F7D70A3u           /* 0.99 (0x4B08: written to 0x1E9D0 at the first call) */
typedef struct { uint32_t P, ch, jw, cw, end; } cslot;
/* 0x18CA0: mirror the pose (and joint weights) in slot s by the rig's pair table: per 8-byte entry {u16 hi, u16 lo,
 * 4 flag bytes}, pose[hi] = f(pose[lo]), pose[lo] = f(pose[hi]) (lane j of q = component (f_j >> 4) & 3, negated by
 * bit 7; of t = component f_j & 3, negated by bit 3; scale as is), the weight bytes swapped */
static uint32_t c_mirror(uint8_t* L, const cslot* s, uint32_t tab, uint32_t cnt, uint32_t NJ)
{
    const uint8_t* P200 = L + 0x1E200; const uint8_t* P260 = L + 0x1E260;
    for (uint32_t k = 0; k < cnt; k++) {
        const uint32_t ad = tab + 8u * k;
        uint8_t q[16], r51[16];
        memcpy(q, L + (ad & ~15u), 16);
        for (int i = 0; i < 16; i++) r51[i] = q[(ad + (uint32_t)i) & 15u];
        const uint32_t w = R32(r51), lo = w & 0xFFFFu;
        const int32_t hi = (int32_t)w >> 16;
        if (hi < 0 || (uint32_t)hi >= NJ || lo >= NJ) return FB_A;
        /* the shuffle controls of q (per byte ((f >> 2) & 12) + byte-in-word) and t ((f << 2) & 12 + ...), the sign
         * masks (bit 7 / bit 3 of each word's first byte); f = the entry's flag bytes 4..7, one per lane */
        const __m128i f = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)r51), _mm_loadu_si128((const __m128i*)P260));
        const __m128i bw = _mm_loadu_si128((const __m128i*)P200), c12 = _mm_set1_epi8(12);
        const __m128i pq = _mm_add_epi8(_mm_and_si128(_mm_srli_epi16(f, 2), c12), bw);
        const __m128i pt = _mm_add_epi8(_mm_and_si128(_mm_slli_epi16(f, 2), c12), bw);
        const __m128i hb = _mm_set1_epi32(0x80);                    /* byte 0 of each word (memory order) */
        const __m128i sq = _mm_and_si128(f, hb), st = _mm_and_si128(_mm_slli_epi16(f, 4), hb);
        const uint32_t A = s->P + 48u * lo, B = s->P + 48u * (uint32_t)hi;
        const __m128i qa = _mm_loadu_si128((const __m128i*)(L + A)), ta = _mm_loadu_si128((const __m128i*)(L + A + 16)),
                      sa = _mm_loadu_si128((const __m128i*)(L + A + 32)), qb = _mm_loadu_si128((const __m128i*)(L + B)),
                      tb = _mm_loadu_si128((const __m128i*)(L + B + 16)), sbv = _mm_loadu_si128((const __m128i*)(L + B + 32));
        const uint8_t wa = L[s->jw + lo], wb = L[s->jw + (uint32_t)hi];
        L[s->jw + (uint32_t)hi] = wa;
        _mm_storeu_si128((__m128i*)(L + B), _mm_xor_si128(_mm_shuffle_epi8(qa, pq), sq));
        _mm_storeu_si128((__m128i*)(L + B + 16), _mm_xor_si128(_mm_shuffle_epi8(ta, pt), st));
        _mm_storeu_si128((__m128i*)(L + B + 32), sa);
        _mm_storeu_si128((__m128i*)(L + A), _mm_xor_si128(_mm_shuffle_epi8(qb, pq), sq));
        _mm_storeu_si128((__m128i*)(L + A + 16), _mm_xor_si128(_mm_shuffle_epi8(tb, pt), st));
        L[s->jw + lo] = wb;
        _mm_storeu_si128((__m128i*)(L + A + 32), sbv);
    }
    return 0;
}
/* 0x4828 (phase 0) on the top slot: the rig's channel-threshold table, then the leaf word +12's channel program */
static uint32_t c_leafcb(uint8_t* L, const cslot* s, uint32_t rig, uint32_t lw12, uint32_t NJ, uint32_t NU)
{
    const uint32_t n = U16(L, rig + 24u), to = U16(L, rig + 26u);
    if (n && !to) return FB_A;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t e = rig + 26u + to + 20u * i, c = U16(L, e);
        if (c >= NU) return FB_A;
        const int lt = spu_fcgt_lean(S(J218_TH), S(C32(L, s->ch + 4u * c)))._u32[0] != 0;
        const uint32_t cntj = lt ? L[e + 3u] : L[e + 2u], lst = lt ? e + 16u : e + 4u;
        for (uint32_t j = 0; j < cntj; j++) {
            const int32_t jx = (int16_t)U16(L, lst + 2u * j);
            if (jx < 0 || (uint32_t)jx >= NJ) return FB_A;
            L[s->jw + (uint32_t)jx] = 0;
        }
        W32(L + s->ch + 4u * c, lt ? 0u : 0x3F800000u);
    }
    if (!lw12) return 0;
    if ((lw12 >> 24) & ~1u) return FB_A;      /* bit 1: the 0x5F58 loop over a stream (never recorded) */
    const uint32_t po = U16(L, rig + 14u);
    if (!po) return FB_A;                      /* the program would come from LS 0 */
    uint32_t P = rig + 14u + po;
    for (int k = 0;; k++) {
        if (k > 256) return FB_A;
        const uint32_t op = L[P];
        if (op == 0) break;
        if (op != 1) return FB_A;              /* the SPU loops forever */
        const uint32_t c0 = U16(L, P + 4u), c1 = U16(L, P + 6u);
        if (c0 >= NU || c1 >= NU) return FB_A;
        if (c0 == c1) W32(L + s->ch + 4u * c1, C32(L, s->ch + 4u * c1) ^ 0x80000000u);
        else {
            const uint32_t ng = L[P + 3u] ? 0x80000000u : 0u, v1 = C32(L, s->ch + 4u * c1), v0 = C32(L, s->ch + 4u * c0);
            W32(L + s->ch + 4u * c0, v1 ^ ng);
            W32(L + s->ch + 4u * c1, v0 ^ ng);
            const uint8_t w0 = L[s->cw + c0], w1 = L[s->cw + c1];
            L[s->cw + c0] = w1; L[s->cw + c1] = w0;
        }
        P += 8u;
    }
    return 0;
}
/* a leaf: the clip at the command-list entry ce (mirror address) sampled into slot s; header / data staged at stg */
static uint32_t c_leaf(wws_njob* nj, uint8_t* L, uint32_t ce, const cslot* s, uint32_t NJ, uint32_t NU, uint32_t dpose,
                       uint32_t stg)
{
    const uint32_t hEA = C32(L, ce), hsz = U16(L, ce + 4u), time = C32(L, ce + 8u);
    if ((hEA & 15u) || hsz < 0x60u || hsz > 0x2000u) return FB_CLIP;
    const uint8_t* H = nj->read(nj, hEA, hsz);
    if (!H) { nj->bad_ea = hEA; nj->bad_size = hsz; return FB_EA; }
    if (R32(H) != 0x45413035u) return FB_CLIP;                                       /* "EA05" */
    const uint32_t freq = R32(H + 8), cJ = R16(H + 0xE), nfs = R16(H + 0x12), cU = R32(H + 0x30);
    if (cJ > NJ || cU > NU || nfs < 1u || nfs > 0x400u) return FB_CLIP;
    const uint32_t od = R32(H + 0x38), oi = R32(H + 0x3C);
    if (!od || !oi || od > hsz || oi > hsz) return FB_CLIP;
    const uint32_t dma = 0x38u + od, info = 0x3Cu + oi;
    if (dma + 8u * nfs > hsz || info + 4u * nfs > hsz) return FB_CLIP;
    const u128 z = S(0);
    u128 t = spu_fm(S(time), S(freq));
    t = spu_selb(t, z, spu_fcgt_lean(z, t));
    const uint32_t frame = spu_cfltu(t, 173)._u32[0] & 0xFFFFu;
    uint32_t lo = 0, hi = nfs - 1u, r9 = 1;
    while (hi > r9) {
        const uint32_t mid = (lo + hi) >> 1;
        if (R16(H + info + 4u * mid) > frame) hi = mid; else { lo = mid; r9 = mid + 1u; }
    }
    const uint32_t base = R16(H + info + 4u * lo), n = R16(H + info + 4u * lo + 2u);
    const u128 t2 = spu_fs(t, spu_cuflt(S(base), 155));
    uint32_t f = spu_cfltu(t2, 173)._u32[0], frac;
    if (f > n) { f = n; frac = 0x3F800000u; }
    else frac = spu_fs(t2, spu_cuflt(S(f), 155))._u32[0];
    const uint32_t dsz = R32(H + dma + 8u * lo) & 0x7FFFu, dEA = hEA + R32(H + dma + 8u * lo + 4u);
    const uint8_t* D = dsz ? nj->read(nj, dEA, dsz) : NULL;
    if (dsz && !D) { nj->bad_ea = dEA; nj->bad_size = dsz; return FB_EA; }
    const uint32_t wsz = R32(H + 0x28), C = stg + al16(hsz + 16u) + 128u + (dEA & 127u);
    if (C + dsz + 16u > stg + 0x6300u) return FB_CLIP;
    const uint8_t* Wb = NULL;
    if (wsz) {
        const uint32_t wEA = hEA + R32(H + 0x34);
        if (s->jw + wsz > s->end || (wEA & 15u)) return FB_CLIP;
        Wb = nj->read(nj, wEA, wsz);
        if (!Wb) { nj->bad_ea = wEA; nj->bad_size = wsz; return FB_EA; }
    }
    memcpy(L + stg, H, hsz); memset(L + stg + hsz, 0, 16);
    if (dsz) memcpy(L + C, D, dsz);
    memset(L + C + dsz, 0, 16);
    memmove(L + s->P, L + dpose, 48u * cJ);
    memset(L + s->ch, 0, 4u * cU);
    u128 g[10];
    memset(g, 0, sizeof g);
    g[1]._u32[0] = C_SP - 0x400u; g[3]._u32[0] = s->P; g[4]._u32[0] = s->ch; g[5]._u32[0] = stg; g[6]._u32[0] = C;
    g[7]._u32[0] = n; g[8]._u32[0] = f; g[9]._u32[0] = frac;
    PR_AT(TC);
    const int cok = clip_core(L, g);
    PR_ADD(18, TC);
    if (!cok) return FB_KERN;
    if (NJ > cJ) memmove(L + s->P + 48u * cJ, L + dpose + 48u * cJ, 48u * (NJ - cJ));
    if (NU > cU) memset(L + s->ch + 4u * cU, 0, 4u * (NU - cU));
    if (!wsz) {
        memset(L + s->jw, 0xFF, cJ); memset(L + s->jw + cJ, 0, NJ - cJ);
        memset(L + s->cw, 0xFF, cU); memset(L + s->cw + cU, 0, NU - cU);
    } else {
        memcpy(L + s->jw, Wb, wsz);
        if (NJ > cJ) {                         /* 0x16228: the clip's channel weights to their place, the missing joints 0 */
            const uint32_t a4 = s->jw + ((cJ + 3u) & ~3u);
            memmove(L + s->cw, L + a4, cU);
            if (s->cw > a4) memset(L + a4, 0, s->cw - a4);
        }
        if (NU > cU) memset(L + s->cw + cU, 0, NU - cU);
    }
    return 0;
}

typedef struct { uint32_t l1, l2, l3, e3; } clay;   /* the rig, set 2, set 3, set 3's end */
static uint32_t char_phaseA(wws_njob* nj, uint8_t* L, const clay* ly)
{
    const uint32_t S = C_S, rig = ly->l1, skel = rig + 4u + U16(L, rig + 4u);
    const uint8_t* kp = nj->params;
    /* S: 0, the kick record, the identity joint (0x5334), main's locals (0x50C0..0x5310) */
    memset(L + S, 0, 400);
    /* the image's bss 0x1E9A0..0x1EAEF as phase A leaves it in every recorded job (lazy constants, op 12's zeroed
     * accumulators, masks): the rest of the bss is never read before it is written */
    {
        static const uint32_t bss[21][4] = {
            { 0x1330u, 0x1330u, 0x1330u, 0x1330u }, { 1u, 1u, 1u, 1u }, { 0x01000000u, 0, 0, 0 }, { J218_TH, J218_TH, J218_TH, J218_TH },
            { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 },
            { 0, 0x3F800000u, 0x3F800000u, 0x3F800000u }, { 0xBF800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u },
            { 0xFFFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu }, { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu },
            { 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu }, { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu },
            { 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu }, { 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu },
            { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu } };
        for (uint32_t i = 0; i < 21u; i++)
            for (uint32_t j = 0; j < 4u; j++) W32(L + 0x1E9A0u + 16u * i + 4u * j, bss[i][j]);
    }
    memcpy(L + S + 0x50u, kp, 0xA0u);
    W32(L + S + 0xFCu, 0x3F800000u);
    for (uint32_t k = 0; k < 4; k++) W32(L + S + 0x110u + 4u * k, 0x3F800000u);
    const uint32_t tot = (uint32_t)(int32_t)(int16_t)U16(L, rig), N = U16(L, rig + 2u);
    W32(L + S + 0x128u, rig); W32(L + S + 0x12Cu, skel); W32(L + S + 0x130u, tot); W32(L + S + 0x134u, N);
    W32(L + S + 0x138u, rig + 0x12u + U16(L, rig + 0x12u)); W32(L + S + 0x13Cu, rig + 0x16u + U16(L, rig + 0x16u));
    W32(L + S + 0x140u, U16(L, rig + 0x14u) ? rig + 0x14u + U16(L, rig + 0x14u) : 0u);
    W32(L + S + 0x144u, U16(L, rig + 8u) ? rig + 8u + U16(L, rig + 8u) : 0u);
    const uint32_t nl = R16(kp + 0x8E), nn = R16(kp + 0x8C);
    const uint32_t s50 = ly->l2 + 16u * nl + 16u * nn, s54 = s50 + R16(kp + 0x90), s58 = s54 + R16(kp + 0x92),
                   s5c = s58 + R16(kp + 0x94), s60 = s5c + R16(kp + 0x96);
    W32(L + S + 0x148u, ly->l2); W32(L + S + 0x14Cu, ly->l2 + 16u * nl); W32(L + S + 0x150u, s50); W32(L + S + 0x154u, s54);
    W32(L + S + 0x158u, s58); W32(L + S + 0x15Cu, s5c); W32(L + S + 0x160u, s60);
    W32(L + S + 0x164u, ly->l3); W32(L + S + 0x168u, ly->e3 - ly->l3); W32(L + S + 0x16Cu, 0x1Fu);
    /* the skeleton and the pose stack's geometry (0x14088: Edge's context) */
    const uint32_t NJ = U16(L, skel + 0x10u), NU = U16(L, skel + 0x12u), dpo = C32(L, skel + 0x18u), cfo = C32(L, skel + 0x2Cu);
    if (NJ != N || !N || N > MAX_BONES || NU > 64u || !dpo || (NU && !cfo) || tot < N || tot > MAX_BONES || !nl ||
        nl > 64u || nn != nl - 1u) return FB_A;
    const uint32_t dpose = skel + 0x18u + dpo, PB = 48u * ((N + 4u) & ~3u), CB = al16(4u * NU) + 16u,
                   JB = (N + 3u) & ~3u, UB = (NU + 3u) & ~3u, SL = al16(PB + CB + JB + UB + 16u);
    const uint32_t e0 = ly->l3 + 0x6300u;
    if (ly->e3 < e0 + SL || dpose + 48u * N > ly->l2) return FB_A;
    const uint32_t nslot = (ly->e3 - e0) / SL;
    /* the walk: post-order, left first, on an explicit stack of (child, visited) */
    uint32_t stk[64], sst[64], sp_ = 0, depth = 0, fb = 0;
    stk[sp_] = nn ? (0x4000u | (nn - 1u)) : 0x8000u; sst[sp_++] = 0;
    while (sp_ && !fb) {
        const uint32_t c = stk[sp_ - 1];
        if (c & 0x8000u) {                                   /* a leaf: a new slot */
            const uint32_t li = c & 0x3FFFu, ce = ly->l2 + 16u * li;
            sp_--;
            if (li >= nl || depth >= nslot || U16(L, ce + 6u) > 1u) { fb = FB_A; break; }
            const uint32_t P = e0 + SL * depth;
            const cslot s = { P, P + PB, P + PB + CB, P + PB + CB + JB, P + SL };
            fb = c_leaf(nj, L, ce, &s, N, NU, dpose, ly->l3);
            PR_AT(TM);
            if (!fb) fb = c_leafcb(L, &s, rig, C32(L, ce + 12u), N, NU);
            if (!fb && U16(L, ce + 6u) == 1u) {
                const uint32_t to = U16(L, rig + 10u);
                fb = to ? c_mirror(L, &s, rig + 10u + to, U16(L, rig + 12u), N) : FB_A;
            }
            PR_ADD(23, TM);
            depth++;
            continue;
        }
        const uint32_t ni = c & 0x3FFFu, nd = ly->l2 + 16u * (nl + ni);
        if (!(c & 0x4000u) || ni >= nn || U16(L, nd) || U16(L, nd + 6u) || C32(L, nd + 12u)) { fb = FB_A; break; }
        if (sst[sp_ - 1] == 0) {                             /* its children, left on top */
            if (sp_ + 2u > 64u) { fb = FB_A; break; }
            sst[sp_ - 1] = 1;
            stk[sp_] = U16(L, nd + 4u); sst[sp_++] = 0;
            stk[sp_] = U16(L, nd + 2u); sst[sp_++] = 0;
            continue;
        }
        sp_--;                                               /* 0x145C8 (1, 1, 0): the two top slots into the lower */
        if (depth < 2) { fb = FB_A; break; }
        const uint32_t Pb = e0 + SL * (depth - 2u), Pc = e0 + SL * (depth - 1u), T = C32(L, nd + 8u);
        PR_AT(TB);
        blend_pose_pc(L, Pb, Pb + PB + CB, Pc, Pc + PB + CB, T, N);
        if (NU) blend_chan(L, Pb + PB, Pb + PB + CB + JB, 1, Pc + PB, Pc + PB + CB + JB, 1, L + skel + 0x2Cu + cfo, T, NU);
        PR_ADD(19, TB);
        depth--;
    }
    if (fb) return fb;
    if (depth != 1) return FB_A;
    /* 0x5400: the buffers in set 3 around the result (its region 48 * al4(tot)): 4x4s, model pose, palette, list data,
     * list, channel record -- each below the result when it fits, else after it */
    const uint32_t g4 = (tot + 3u) & ~3u;
    const uint32_t sz[7] = { 48u * g4, 64u * g4, 48u * g4, 48u * g4, R16(kp + 0x98), 8u * R16(kp + 0x9A), al16(4u * NU) };
    uint32_t ad[7], lo = ly->l3, hi = e0 + sz[0];
    ad[0] = e0;
    for (int k = 1; k < 7; k++) {
        if (e0 > lo + sz[k]) { ad[k] = lo; lo += sz[k]; }
        else { ad[k] = hi; hi += sz[k]; }
    }
    if (hi > ly->e3) return FB_A;                            /* 0x5718: another layout (not recorded) */
    W32(L + S + 0x170u, ad[0]); W32(L + S + 0x174u, ad[2]); W32(L + S + 0x178u, ad[1]); W32(L + S + 0x17Cu, ad[3]);
    W32(L + S + 0x180u, ad[6]); W32(L + S + 0x184u, sz[6]); W32(L + S + 0x188u, ad[4]); W32(L + S + 0x18Cu, ad[5]);
    /* 0x5584: the channel record = the result's first channels; 0x5C58: the joints no clip animates; 0x5638: the
     * inverse binds */
    memmove(L + ad[6], L + e0 + PB, sz[6]);
    if (tot > N) {
        const uint32_t ea = C32(L, rig + 0x20u), n3 = 48u * (tot - N);
        const uint8_t* src = nj->read(nj, ea, n3);
        if (!src) { nj->bad_ea = ea; nj->bad_size = n3; return FB_EA; }
        memcpy(L + e0 + 48u * N, src, n3);
    }
    {
        const uint32_t ea = C32(L, rig + 0x24u), n3 = 48u * N;
        const uint8_t* src = nj->read(nj, ea, n3);
        if (!src || (ea & 15u)) { nj->bad_ea = ea; nj->bad_size = n3; return FB_EA; }
        memcpy(L + ad[3], src, n3);
    }
    /* 0x6648: the stream state R */
    W32(L + C_R, S); W32(L + C_R + 4u, 0xFFFFFFFFu); W32(L + C_R + 8u, R16(kp + 0x94) ? s58 : 0u);
    W32(L + C_R + 12u, s5c); W32(L + C_R + 16u, ad[4]);
    return 0;
}

static int run218_char(wws_njob* nj, const uint8_t* rig)
{
    PR_AT(T0);
    const wws_nbuf* b0 = &nj->buf[0];
    const wws_nbuf* rb = &nj->buf[1];
    const wws_nbuf* cb = &nj->buf[2];
    const wws_nbuf* sb = &nj->buf[3];
    /* the layout: sets 0..3 in order from 0x4000, one buffer each (what every recording shows) */
    if (!b0->used || !b0->load || b0->list || b0->size < 0x18000u || b0->size > 0x1B000u || !sb->used || sb->load ||
        b0->nbufs != 1 || rb->nbufs != 1 || cb->nbufs != 1 || sb->nbufs != 1) { nj->fallback = FB_LAY; return 0; }
    const uint32_t l1 = 0x4000u + ((uint32_t)b0->pages << 10), l2 = l1 + ((uint32_t)rb->pages << 10),
                   l3 = l2 + ((uint32_t)cb->pages << 10), e3 = l3 + ((uint32_t)sb->pages << 10);
    if (0x4000u + b0->size > l1 || l1 + rb->size > l2 || cb->size > ((uint32_t)cb->pages << 10) || e3 > 0x3E000u) {
        nj->fallback = FB_LAY; return 0;
    }
    if (!t_mc) {
        t_mc = (spu_context*)calloc(1, sizeof(spu_context));
        if (!t_mc) { nj->fallback = FB_KERN; return 0; }
        t_mc->ls = t_mc->ls_store;
        t_mc->image_id = 218; t_mc->resident_ovl = 218;
        t_mc_code = 0;
    }
    spu_context* ctx = t_mc;
    uint8_t* L = ctx->ls_store;
    if (t_mc_code != b0->size) {                         /* the job code: module 218's image, the same every job */
        const uint8_t* code = nj->read(nj, b0->ea, b0->size);
        if (!code) { nj->fallback = FB_EA; nj->bad_ea = b0->ea; nj->bad_size = b0->size; return 0; }
        memcpy(L + 0x4000u, code, b0->size);
        t_mc_code = b0->size;
    }
    /* the inputs at their LSAs: the rig (set 1), set 2's list elements gathered from the set's start, the list at its end */
    memcpy(L + l1, rig, rb->size);
    const uint8_t* dl = nj->read(nj, cb->ea, cb->size);
    if (!dl) { nj->fallback = FB_EA; nj->bad_ea = cb->ea; nj->bad_size = cb->size; return 0; }
    memcpy(L + l3 - cb->size, dl, cb->size);
    for (uint32_t o = 0, dest = l2; o + 8u <= cb->size; o += 8u) {
        const uint32_t sz = R32(dl + o) & 0x7FFFu, ea = R32(dl + o + 4);
        if (!sz) continue;
        const uint32_t tl = (dest & ~15u) | (ea & 15u);
        if (tl + sz > l3 - cb->size) { nj->fallback = FB_LAY; return 0; }
        const uint8_t* src = nj->read(nj, ea, sz);
        if (!src) { nj->fallback = FB_EA; nj->bad_ea = ea; nj->bad_size = sz; return 0; }
        memcpy(L + tl, src, sz);
        dest = (dest & ~15u) + ((sz + 15u) & ~15u);
    }
    PR_ADD(20, T0);
    PR_AT(T0a);
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    uint32_t fb = 0;
    if (!s_vmstate_init) { s_vmstate = getenv("J218_VMSTATE"); s_vmstate_init = 1; }
    if (s_vmstate && *s_vmstate) {
        char p[600];
        snprintf(p, sizeof p, "%s/%08X.A.ls", s_vmstate, fnv32(nj->params, 0xA0));
        FILE* f = fopen(p, "rb");
        if (!f || fread(L, 1, 0x40000, f) != 0x40000) fb = FB_A;
        if (f) fclose(f);
    } else {
        const clay ly = { l1, l2, l3, e3 };
        fb = char_phaseA(nj, L, &ly);
        /* J218_VMCMP=<dir> (diagnostics): phase A's state against the SPU interpreter's (t_vmdump.py), per region */
        static const char* s_cmp; static int s_cmp_init;
        if (!s_cmp_init) { s_cmp = getenv("J218_VMCMP"); s_cmp_init = 1; }
        if (!fb && s_cmp && *s_cmp) {
            char p[600];
            const uint32_t key = fnv32(nj->params, 0xA0);
            snprintf(p, sizeof p, "%s/%08X.A.ls", s_cmp, key);
            FILE* f = fopen(p, "rb");
            static uint8_t* ref;
            if (!ref) ref = (uint8_t*)malloc(0x40000);
            if (f && ref && fread(ref, 1, 0x40000, f) == 0x40000) {
                const uint32_t S0 = C_S, N0 = C32(L, S0 + 0x134), T0 = C32(L, S0 + 0x130);
                const struct { const char* nm; uint32_t a, n; } rg[] = {
                    { "S", S0 + 0x50u, 0x140u }, { "R", C_R, 0x14u }, { "pose", C32(L, S0 + 0x170), 48u * N0 },
                    { "extra", C32(L, S0 + 0x170) + 48u * N0, 48u * (T0 - N0) }, { "rec", C32(L, S0 + 0x180), C32(L, S0 + 0x184) },
                    { "ib", C32(L, S0 + 0x17C), 48u * N0 } };
                for (unsigned k = 0; k < sizeof rg / sizeof rg[0]; k++) {
                    uint32_t nd = 0, first = 0, maxu = 0;
                    for (uint32_t o = 0; o + 4u <= rg[k].n; o += 4u) {
                        const uint32_t x = C32(L, rg[k].a + o), y = C32(ref, rg[k].a + o);
                        if (x == y) continue;
                        const uint32_t u = x > y ? x - y : y - x;
                        if (!nd++) first = o;
                        if (u > maxu) maxu = u;
                    }
                    if (nd) fprintf(stderr, "[j218cmp] %08X %s @%05X: %u words differ, first +0x%X (%08X vs %08X), max raw diff %u\n", key,
                                    rg[k].nm, rg[k].a, nd, first, C32(L, rg[k].a + first), C32(ref, rg[k].a + first), maxu);
                }
                /* every differing run of 16-byte lines from the image's bss up (J218_VMCMP_ALL=1; =2 also writes the mirror
                 * to <dir>/<key>.M.ls) */
                if (getenv("J218_VMCMP_ALL")) {
                    if (getenv("J218_VMCMP_ALL")[0] == '2') {
                        snprintf(p, sizeof p, "%s/%08X.M.ls", s_cmp, key);
                        FILE* g = fopen(p, "wb");
                        if (g) { fwrite(L, 1, 0x40000, g); fclose(g); }
                    }
                    uint32_t a = 0x1E9A0u, runs = 0;
                    while (a < 0x40000u && runs < 24u) {
                        if (!memcmp(L + a, ref + a, 16)) { a += 16u; continue; }
                        uint32_t b = a;
                        while (b < 0x40000u && memcmp(L + b, ref + b, 16)) b += 16u;
                        fprintf(stderr, "[j218cmp] %08X run %05X..%05X\n", key, a, b);
                        runs++; a = b;
                    }
                }
            } else fprintf(stderr, "[j218cmp] %08X: no dump\n", key);
            if (f) fclose(f);
        }
    }
    PR_ADD(21, T0a);
    /* phase B: the program VM */
    const uint32_t S = C_S, R = C_R, rigl = C32(L, S + 0x128);
    uint32_t step = rigl + 16u + U16(L, rigl + 16u), nsteps = 0;
    while (!fb) {
        if (++nsteps > MAX_STEPS || step < rigl || step >= l2) { fb = FB_PROG; break; }
        const uint32_t op = L[step];
        if (op == 0) break;
        if (op > 17 || !s_oph[op] || op == 5) { fb = FB_OP(op > 17 ? 1 : op); break; }
        PR_AT(T1);
        if (op == 3) {                                   /* 0x4200: FK 0x179C0 over the rig's pair list */
            const uint32_t rg = C32(L, S + 0x128), pl = rg + 6u + U16(L, rg + 6u) + 16u * U16(L, step + 4u);
            if (!fk_core(L, NULL, C32(L, S + 0x174), C32(L, S + 0x170), S + 0xF0u, pl, 4u * U16(L, step + 6u), C_SP - 48u)) {
                fb = FB_KERN; break;
            }
            step += 8u;
            PR_ADD(3, T1);
            continue;
        }
        memset(ctx->gpr, 0, 16 * 12);
        ctx->gpr[1]._u32[0] = C_SP; ctx->gpr[3]._u32[0] = step; ctx->gpr[4]._u32[0] = S; ctx->gpr[5]._u32[0] = R;
        ctx->gpr[6]._u32[0] = step;
        if (!spu_native_entry(ctx, s_oph[op]) && !step_lifted(ctx, op, step, S, R, C_SP)) { fb = FB_OPN | FB_OP(op); break; }
        step = ctx->gpr[3]._u32[0] & 0x3FFFFu;
        PR_ADD(op, T1);
    }
    PR_AT(T0b);
    /* op 0 (0x578C): model pose -> 3x4 at S+0x178, x the root (the kick's 4x4), the palette on the inverse binds
     * (S+0x17C, GET by main), the 4x4s in place (0x4F60) */
    const uint32_t N = C32(L, S + 0x134), M3 = C32(L, S + 0x178), PAL = C32(L, S + 0x17C);
    if (!fb && (!N || N > MAX_BONES || (M3 & 15u) || (PAL & 15u) || M3 < l3 || M3 + 64u * N > e3 || PAL < l3 || PAL + 48u * N > e3))
        fb = FB_LAY;
    if (!fb) {
        u128 Rw[4];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) Rw[r]._u32[c] = c == 3 ? (r == 3 ? 0x3F800000u : 0u) : C32(L, S + 0x90u + 16u * (uint32_t)r + 4u * (uint32_t)c);
        if (!mat_core(L, M3, C32(L, S + 0x174), N) || !root_core(L, M3, M3 + 48u * N, Rw, V4(0, 0, 0, 0x3F800000u)) ||
            !skin_core(L, PAL, M3, PAL, N))
            fb = FB_KERN;
    }
    _mm_setcsr(csr);
    if (fb) { nj->fallback = fb; return 0; }
    for (uint32_t i = N; i-- > 0; ) {                    /* 0x4F60: [3x4; 0 0 0 1] transposed, in place from the end */
        uint32_t m[12];
        for (int k = 0; k < 12; k++) m[k] = C32(L, M3 + 48u * i + 4u * (uint32_t)k);
        uint8_t* o = L + M3 + 64u * i;
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 3; r++) W32(o + 16 * c + 4 * r, m[4 * r + c]);
            W32(o + 16 * c + 12, c == 3 ? 0x3F800000u : 0u);
        }
    }
    const uint32_t o4 = C32(L, S + 0xD0), o3 = C32(L, S + 0xD4), orec = C32(L, S + 0xD8);
    const uint32_t rl = C32(L, S + 0x180), rs = C32(L, S + 0x184);
    if ((o4 | o3 | orec | rl) & 15u || rs > 0x400u || (rs & 15u)) { nj->fallback = FB_LIST; return 0; }
    /* kick +0x9A = n: the list output: 0x13FC0 copies (n >> 1) quads of list elements from S+0x160 to S+0x18C, then a
     * PUTL of n elements {u32 size, u32 EA} from the data at S+0x188 (0x5CFC, 0x5A8C) */
    const uint32_t nl = U16(L, S + 0xEAu), lsrc = C32(L, S + 0x160), ldst = C32(L, S + 0x18C), ldat = C32(L, S + 0x188);
    if (nl) {
        const uint32_t nq = (nl >> 1) & 0x7FFFu;
        if (nl > 64u || ((lsrc | ldst | ldat) & 15u) || lsrc + 16u * nq > 0x3E000u || ldst + 8u * nl > 0x3E000u || ldat >= 0x3E000u) {
            nj->fallback = FB_LIST; return 0;
        }
        memmove(L + ldst, L + lsrc, 16u * nq);
        for (uint32_t k = 0, d = ldat; k < nl; k++) {      /* the MFC's list walk (sizes 16-aligned on the LS side) */
            const uint32_t sz = C32(L, ldst + 8u * k) & 0x7FFFu, ea = C32(L, ldst + 8u * k + 4u);
            const uint32_t tl = (d & ~15u) | (ea & 15u);
            if (sz > 0x4000u || tl + sz > 0x3E000u) { nj->fallback = FB_LIST; return 0; }
            d = (d & ~15u) + ((sz + 15u) & ~15u);
        }
    }
    nj->put(nj, o3, L + PAL, 48u * N, NULL);
    if (orec && rs) nj->put(nj, orec, L + rl, rs, NULL);
    for (uint32_t k = 0, d = ldat; k < nl; k++) {
        const uint32_t sz = C32(L, ldst + 8u * k) & 0x7FFFu, ea = C32(L, ldst + 8u * k + 4u);
        const uint32_t tl = (d & ~15u) | (ea & 15u);
        if (sz) nj->put(nj, ea, L + tl, sz, NULL);
        d = (d & ~15u) + ((sz + 15u) & ~15u);
    }
    nj->put(nj, o4, L + M3, 64u * N, NULL);
#ifdef J218_PROFILE
    PR_ADD(22, T0b);
    if (getenv("J218_PROF") && ++t_prn % 500u == 0) {
        fprintf(stderr, "[j218prof] n %u kcyc/job: load %.1f A %.1f op0+put %.1f clip %.1f blend %.1f cb+mirror %.1f |", t_prn, t_pr[20] / 1e3 / t_prn, t_pr[21] / 1e3 / t_prn, t_pr[22] / 1e3 / t_prn, t_pr[18] / 1e3 / t_prn, t_pr[19] / 1e3 / t_prn, t_pr[23] / 1e3 / t_prn);
        for (int k = 1; k < 18; k++) if (t_pr[k]) fprintf(stderr, " op%d %.1f", k, t_pr[k] / 1e3 / t_prn);
        fputc('\n', stderr);
    }
#endif
    return 1;
}

static int run218(wws_njob* nj)
{
    const wws_nbuf* rb = &nj->buf[1];
    const wws_nbuf* cb = &nj->buf[2];
    if (!rb->used || !rb->load || rb->list || rb->size < 0x40 || rb->size > 0x10000 ||
        !cb->used || !cb->load || !cb->list || cb->size < 8u || (cb->size & 7u) || cb->size > 0x400 ||
        !nj->params || nj->params_len < 0xA0) { nj->fallback = FB_BUF; return 0; }
    const uint8_t* rig = nj->read(nj, rb->ea, rb->size);
    if (!rig) { nj->fallback = FB_EA; nj->bad_ea = rb->ea; nj->bad_size = rb->size; return 0; }
    /* set 2 is a list load: element 0 = the command list (16 B per leaf, then 16 B per blend node), the others the
     * program's streams */
    const uint8_t* dl = nj->read(nj, cb->ea, cb->size);
    if (!dl) { nj->fallback = FB_EA; nj->bad_ea = cb->ea; nj->bad_size = cb->size; return 0; }
    const uint32_t clsz = R32(dl) & 0x7FFFu, clEA = R32(dl + 4);
    if (!clsz || (clsz & 15u) || clsz > 0x400u || (clEA & 15u)) { nj->fallback = FB_BUF; return 0; }
    const uint8_t* cl = nj->read(nj, clEA, clsz);
    if (!cl) { nj->fallback = FB_EA; nj->bad_ea = clEA; nj->bad_size = clsz; return 0; }
    /* the program: rig + 16 + u16(rig + 16), steps until op 0; stage 1 runs 9, 3 (once), 0 */
    uint32_t fb = 0, op3 = 0, n3 = 0;
    uint32_t s = 16u + R16(rig + 16);
    for (uint32_t k = 0;; k++) {
        if (k >= MAX_STEPS || s + 8u > rb->size) { fb |= FB_PROG; break; }
        const uint8_t op = rig[s];
        if (op > 17) { fb |= FB_PROG; break; }
        if (op == 0) break;
        if (op == 3) { op3 = s; n3++; }
        else if (op != 9) fb |= FB_OP(op);
        const uint32_t len = step_len(rig + s);
        if (!len) { fb |= FB_PROG; break; }
        s += len;
    }
    if (!fb && n3 != 1) fb |= FB_OP(3);
    if (fb && !(fb & FB_PROG)) {                         /* a character's program: stage 2 */
        /* on by default (0 wrong in the replay, faster warm than the lifted job on both builds);
         * PS3_NATIVE_J218_CHAR=0 runs the characters lifted in the game; the replay (no job entry) runs them always */
        static int s_char = -1;
        if (s_char < 0) { const char* e = getenv("PS3_NATIVE_J218_CHAR"); s_char = !(e && e[0] == '0'); }
        if (nj->job && !s_char) { nj->fallback = FB_CHAR; return 0; }
        return run218_char(nj, rig);
    }
    if (fb) { nj->fallback = fb; return 0; }
    const uint8_t* kp = nj->params;
    /* the tree (kick +0x8C: blend nodes << 16 | leaves): a chain, node k = blend(k ? node k-1 : leaf 0, leaf k+1) of
     * type 0 -- every prop's shape; no list output (kick +0x9A) */
    const uint32_t nl = R16(kp + 0x8E), nn = R16(kp + 0x8C);
    if (!nl || nn != nl - 1u || clsz != 16u * (nl + nn)) { nj->fallback = FB_TREE; return 0; }
    for (uint32_t k = 0; k < nn; k++) {
        const uint8_t* nd = cl + 16u * (nl + k);
        if (R16(nd) || R16(nd + 2) != (k ? (0x4000u | (k - 1u)) : 0x8000u) || R16(nd + 4) != (0x8000u | (k + 1u)) ||
            R16(nd + 6) || R32(nd + 12)) { nj->fallback = FB_TREE; return 0; }
    }
    if (R16(kp + 0x9A)) { nj->fallback = FB_LIST; return 0; }
    /* the rig: bones, the Edge skeleton ("ES03"), its default pose, the FK pair list, the inverse binds */
    const uint32_t N = R16(rig + 2), so = 4u + R16(rig + 4);
    if (!N || N > MAX_BONES || so + 0x20u > rb->size) { nj->fallback = FB_RIG; return 0; }
    const uint8_t* skel = rig + so;
    const uint32_t skelJ = R16(skel + 0x10), skelU = R16(skel + 0x12), dpo = R32(skel + 0x18);
    if (R32(skel) != 0x45533033u || skelJ != N || skelU > 0x400u || !dpo || dpo > rb->size ||
        so + 0x18u + dpo + 48u * N > rb->size) { nj->fallback = FB_RIG; return 0; }
    const uint32_t plo = 6u + R16(rig + 6) + 16u * R16(rig + op3 + 4), npairs = 4u * R16(rig + op3 + 6);
    const uint32_t ibEA = R32(rig + 0x24);
    if (!npairs || npairs > 4u * MAX_BONES || plo + 4u * npairs > rb->size || (ibEA & 15u)) { nj->fallback = FB_RIG; return 0; }
    for (uint32_t k = 0; k < npairs; k++) {
        const uint32_t p = R32(rig + plo + 4u * k), par = p & 0x7FFFu;
        if ((p >> 16) >= MAX_BONES || (par <= 0x3FFFu && par >= MAX_BONES)) { nj->fallback = FB_RIG; return 0; }
    }
    const uint8_t* ib = nj->read(nj, ibEA, 48u * N);
    if (!ib) { nj->fallback = FB_EA; nj->bad_ea = ibEA; nj->bad_size = 48u * N; return 0; }
    const uint32_t o4 = R32(kp + 0x80), o3 = R32(kp + 0x84), orec = R32(kp + 0x88), usz = al16(4u * skelU);
    const uint32_t g4 = (N + 3u) & ~3u, chan = A_POSE + 48u * g4, wgt = chan + usz + 16u;
    const uint32_t tchan = A_T + 48u * g4, twgt = tchan + usz + 16u;
    const uint32_t cfo = R32(skel + 0x2C);                    /* the channels' flag bytes (self-relative) */
    if (nn && (N > TREE_MAX_N || skelU > TREE_MAX_U || (skelU && (!cfo || so + 0x2Cu + cfo + skelU > rb->size)))) {
        nj->fallback = FB_TREE; return 0;
    }
    if ((o4 | o3 | orec) & 15u) { nj->fallback = FB_LIST; return 0; }
    if (!t_ar && !(t_ar = (uint8_t*)calloc(1, J218_AR + 64u))) { nj->fallback = FB_KERN; return 0; }
    uint8_t* L = t_ar;

    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    uint32_t pw = 0;
    fb = leaf218(nj, L, cl, N, skelU, skel + 0x18u + dpo, A_POSE, &pw);
    for (uint32_t k = 0; k < nn && !fb; k++) {
        uint32_t tw = 0;
        fb = leaf218(nj, L, cl + 16u * (k + 1u), N, skelU, skel + 0x18u + dpo, A_T, &tw);
        if (fb) break;
        const uint32_t T = R32(cl + 16u * (nl + k) + 8u);
        blend_pose(L, A_POSE, wgt, (int)pw, A_T, twgt, (int)tw, T, N);
        if (skelU) blend_chan(L, chan, wgt + g4, (int)pw, tchan, twgt + g4, (int)tw, skel + 0x2Cu + cfo, T, skelU);
        pw = 1;
    }
    if (!fb) {
        /* op 3: FK, the identity joint as the root's parent */
        memset(L + A_ID, 0, 48); W32(L + A_ID + 12, 0x3F800000u);
        for (int k = 0; k < 4; k++) W32(L + A_ID + 32 + 4 * k, 0x3F800000u);
        memcpy(L + A_PL, rig + plo, 4u * npairs); memset(L + A_PL + 4u * npairs, 0, 32);
        if (!fk_core(L, NULL, A_MP, A_POSE, A_ID, A_PL, npairs, A_SP)) fb = FB_KERN;
    }
    if (!fb) {
        /* op 0: model pose -> 3x4, x the root, the palette (in place on the inverse binds) */
        u128 R[4];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) R[r]._u32[c] = c == 3 ? (r == 3 ? 0x3F800000u : 0u) : R32(kp + 0x40 + 16 * r + 4 * c);
        memcpy(L + A_PAL, ib, 48u * N); memset(L + A_PAL + 48u * N, 0, 48);
        if (!mat_core(L, A_M, A_MP, N) || !root_core(L, A_M, A_M + 48u * N, R, V4(0, 0, 0, 0x3F800000u)) ||
            !skin_core(L, A_PAL, A_M, A_PAL, N))
            fb = FB_KERN;
    }
    _mm_setcsr(csr);
    if (fb) { nj->fallback = fb; return 0; }
    /* 0x4F60: the 4x4 = [row0; row1; row2; 0 0 0 1] transposed */
    uint8_t* M4 = L + A_M4;
    for (uint32_t i = 0; i < N; i++) {
        const uint8_t* m = L + A_M + 48u * i;
        uint8_t* o = M4 + 64u * i;
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 3; r++) memcpy(o + 16 * c + 4 * r, m + 16 * r + 4 * c, 4);
            W32(o + 16 * c + 12, c == 3 ? 0x3F800000u : 0u);
        }
    }
    /* the PUTs, in the job's order; the channel record's padding words are never written by the job: don't care */
    nj->put(nj, o3, L + A_PAL, 48u * N, NULL);
    if (orec && usz) {
        uint8_t dc[0x1000];
        memset(dc, 0, usz); memset(dc + 4u * skelU, 1, usz - 4u * skelU);
        nj->put(nj, orec, L + chan, usz, dc);
    }
    nj->put(nj, o4, M4, 64u * N, NULL);
    return 1;
}

const wws_nmod wws_nmod_218 = { 218, "skeletal animation", run218, NULL, s_reasons, 1u << 2 };
#if defined(J218_PUSHED)
#pragma clang attribute pop
#endif
