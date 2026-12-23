/* job213.c -- job module 213 (jobmod_8fd02a060da4_ef430), the per-body narrowphase against the static collision world,
 * as a PC function on the job runner (wws_njob.h, Track B2): no SPU, no local store, no DMA, no channels.
 *
 * One job = one physics body that 0x4B902C kicked (work/maps/critical-jobs/physics.md "Job 213"). The job (driver 0xD258)
 *   1. starts its 16-byte result record: word 0 = P+0x40 (the body), the rest 0;
 *   2. walks the world's broadphase tree for the body's box P+0x00..0x1F (0x103B8, the same walk as job 220's 0x6BA0:
 *      32-byte nodes, kind 0 child page / 1 object / 2 nested tree with its matrices; the SPU job's exact page order is
 *      kept). Which subtrees: P+0x50 == 255 and P[0x58] == 0 -> one walk from the node at P+0x20 (the world root), mode 2;
 *      else the root's 8 children (256 bytes GOT from P+0x3C), child i when bit i of P+0x50 is set, in bit order, with
 *      mode 0 for bits 0/2/3/6 and else P[0x58] ? 3 : 2. A nested tree whose page flag & mode is set has a swept box:
 *      the union of its node boxes through the matrix and through the matrix nmat further on (the second transform);
 *   3. per object the walk finds, in batches of 512 (the pair callback 0x6230): its 32-byte record and the records it
 *      names (A 48 bytes at +8, B 16 at +4, C 80 at +0; the SPU job GETs A and B only when A's EA changed, and B only
 *      when B's changed too: stale A / B are the SPU's, kept here), the A+12 > P+0x54 test, the body's filter program
 *      (0x130A8: the same 15-op bit-stack bytecode as job 220's, the program = the list's third element, P+0x68
 *      bytes), the layer test (0x12F48 with the bit closure 0x12D70), then a 16-byte candidate {B, object, A+0x14, 0}
 *      (at most 512; one more = overflow, result byte 8 = 1);
 *   4. the signature 0x59A8: the candidates sorted by (word 0, word 1) with the job's own quicksort (0x5858 / 0x5450,
 *      ported exactly: its signed-difference compares and its median-of-three), then a byte hash h = h * 997 + b from
 *      the seed P+0x60 (0 -> 1); result word 1 = the signature;
 *   5. signature == P+0x5C (the contact set the body has is still right), or no candidates: no contacts. The job adds
 *      0 bytes to the contact cursor at P+0x6C (an atomic add) and PUTs the record to P+0x74.
 *      Otherwise it makes the contacts of the body's shapes with the candidates (job213_contact.h), takes their place
 *      in the shared buffer with that atomic add, PUTs them there (256 bytes each) and then the record.
 * Inputs: the descriptor's list load (buffer set 1): P (0x80 bytes), the shape pointers (P+0x64 of them), the body's
 * filter program.
 *
 * Floats (the walk's box tests and node transforms): the SPU's single precision through the runtime's lean helpers
 * under the SPU threads' MXCSR, as job204.c / job220.c: the candidates and the signature are the lifted job's bit for
 * bit. The contacts are plain floats (equal to the lifted job's but for rounding).
 *
 * PS3_NATIVE_J213=0: off (the SPU job runs; PS3_NATIVE_CULL=0 turns every native job module off). */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <math.h>
#include <smmintrin.h>
#if defined(_WIN32)
#include <malloc.h>
#endif
/* job213_v3.c: this file again for a processor with AVX2 and FMA3 */
#if defined(J13_V3) && defined(__clang__)
#include <immintrin.h>
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#endif

#if defined(_WIN32)
#define J13_TLS __declspec(thread)
#else
#define J13_TLS __thread
#endif

#define FA   spu_fa_lean
#define FS   spu_fs_lean
#define FM   spu_fm_lean
#define FMA  spu_fma_lean
#define FCGT spu_fcgt_lean

#define HALF 0x3F000000u

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline u128 V4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
static inline u128 LQ(const uint8_t* p) { return V4(R32(p), R32(p + 4), R32(p + 8), R32(p + 12)); }
static inline u128 SPL(uint32_t x) { return V4(x, x, x, x); }
static inline u128 splat(u128 v, int i) { return SPL(v._u32[i]); }
static inline int32_t i32(uint32_t v) { return (int32_t)v; }

/* Fallback reasons */
enum { FB_LIST = 1, FB_EA = 2, FB_PAGE = 4, FB_MATRIX = 8, FB_POOL = 16, FB_CAND = 32, FB_PROG = 64, FB_MEM = 128,
       FB_PARAM = 256 };
static const char* const s_reasons[] = { "LIST", "EA", "PAGE", "MATRIX", "POOL", "CAND", "PROG", "MEM", "PARAM", NULL };

#define PAGES_MAX 65536u
#define CAP 512            /* the walk's object buffer (0xD258 passes 512) and the candidate list (state +0x2AC <= 511) */

typedef struct { uint32_t size, ea; int ctx; } Req;   /* a tree page; ctx -1 = none (a nested tree's root page) */
typedef struct { uint32_t objs, flag, nmat, mat_ea; uint32_t h12, h14; int next; } Ctx;

typedef struct {
    wws_njob* nj;
    uint32_t fb, bad_ea, bad_size;
    const uint8_t *P, *PROG, *SHAPES;
    uint32_t prog_avail;
    u128 qmin, qmax;
    /* the tree walk */
    Req N; int busy;
    Req S[260]; uint32_t ns;
    Ctx ctx[3]; uint32_t pool_n, pool_bump; int pool_free;
    uint32_t obj[CAP];
    /* the candidates (big-endian, as the SPU job hashes them) */
    uint32_t nc;
    uint8_t cand[CAP * 16];
} J;

/* ---------------- guest memory ---------------- */
static const uint8_t* G(J* j, uint32_t ea, uint32_t size)
{
    static const uint8_t zero[4096];
    const uint8_t* p = j->nj->read(j->nj, ea, size);
    if (__builtin_expect(!p, 0)) {
        if (!(j->fb & FB_EA)) { j->bad_ea = ea; j->bad_size = size; }
        j->fb |= FB_EA; return zero;
    }
    return p;
}
/* a record the SPU job GETs into a 16-aligned local-store slot: a 16-aligned EA (else the MFC copies nothing) */
static const uint8_t* GA(J* j, uint32_t ea, uint32_t size)
{
    if (ea & 15u) { if (!(j->fb & FB_EA)) { j->bad_ea = ea; j->bad_size = size | 0x80000000u; } j->fb |= FB_EA; }
    return G(j, ea, size);
}

/* ======================================================================================================== */
/* 3. the pair callback 0x6230: the object filters and the candidate list                                   */
/* ======================================================================================================== */
static const uint8_t s_step[15] = { 4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 12, 12, 4, 4, 8 };   /* LS 0x13BE0 */

/* 0x130A8: 1 = the object passes the body's filter program (job 220's 0x9670 with the program in the list) */
static int filter(J* j, const uint8_t* P, uint32_t len, uint32_t avail, uint32_t cand, const uint8_t* rec, const uint8_t* A,
                  const uint8_t* B, const uint8_t* C)
{
    if (R32(rec + 4) == 0) return 0;
    if (len == 0) return 1;
    if (len > avail) { j->fb |= FB_PROG; return 0; }
    uint32_t pc = 0, acc = 0;
    for (;;) {
        if (pc + 4 > avail) { j->fb |= FB_PROG; return 0; }
        const uint32_t op = R32(P + pc);
        if (op > 14) return 0;
        if (pc + s_step[op] > avail && s_step[op] > 4) { j->fb |= FB_PROG; return 0; }
        const uint32_t w1 = s_step[op] > 4 ? R32(P + pc + 4) : 0, w2 = s_step[op] > 8 ? R32(P + pc + 8) : 0;
        switch (op) {
        case 0: acc = (acc >> 1) & (acc | ~1u); break;                                /* and */
        case 1: acc = (acc & 1u) | (acc >> 1); break;                                 /* or */
        case 2: acc = (~acc & 1u) | (acc & ~1u); break;                               /* not */
        case 3: acc = acc + acc; break;                                               /* push 0 */
        case 4: acc = (acc + acc) | ((C[0x3F] & w1) != 0); break;
        case 5: acc = (acc + acc) | (w1 == cand); break;
        case 6: acc = (acc + acc) | ((((R32(C + 0x40) & R32(A + 0x10)) >> 8) & w1) != 0); break;
        case 7: acc = (acc + acc) | (w1 == R32(rec + 4)); break;
        case 8: acc = (acc + acc) | (R32(rec + 8) == w1); break;
        case 9: acc = (acc + acc) | ((A[0x13] & w1) != 0); break;
        case 10: { const int32_t v = (int32_t)(int8_t)B[10] >> 2;
                   acc = (acc + acc) | (i32(w1) <= v && v < i32(w2)); break; }
        case 11: { const int32_t v = (int16_t)R16(B + 8);
                   acc = (acc + acc) | (i32(w1) <= v && v <= i32(w2)); break; }
        case 12: acc = (acc + acc) | A[0x20]; break;
        case 13: acc = (acc + acc) | A[0x21]; break;
        case 14: { const uint32_t sh = R32(B + 4) & 63u;
                   acc = (acc + acc) | ((uint32_t)(sh > 31 ? i32(w1) >> 31 : i32(w1) >> sh) & 1u); break; }
        }
        pc += s_step[op];
        if (!(len > pc)) break;
    }
    return acc != 0;
}

/* 0x12D70: the closure of a layer set under the image's two implications (LS 0x13A60: bit 0 -> 0xA000, bit 1 -> 0x4000) */
static uint32_t closure(uint32_t x)
{
    for (;;) {
        uint32_t y = (x & 1u) ? x | 0xA000u : x;
        y = (y & 2u) ? y | 0x4000u : y;
        if (y == x) return x;
        x = y;
    }
}
/* 0x12F48: nonzero = the object's layers (c = C+0x3C, d = C+0x40 & A+0x10) meet the body's (a = P+0x48, b = P+0x4C) */
static uint32_t layer(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const uint32_t B2 = (closure(b >> 8) << 8) | (b & 255u), D2 = (closure(d >> 8) << 8) | (d & 255u);
    const uint32_t x = B2 & c, y = D2 & a;
    uint32_t r = ((x & 3u) && (y & 3u)) ? 1u : 0u;
    if ((x & ~255u) && (y & 3u)) r |= 2u;
    if ((y & ~255u) && (x & 3u)) r |= 4u;
    if (a & 4u) {
        if (c & 1u) return r | 8u;
        if ((d & 4u) && (c & 2u)) return r | 8u;
    }
    if (!(c & 4u)) return r;
    if (a & 1u) return r | 8u;
    if (!(a & 2u)) return r;
    return (b & 4u) ? r | 8u : r;
}

/* 0x6230: the walk's objects obj[0, n) through the filters into the candidate list; 0, or -1 = the list is full */
static int32_t callback(J* j, uint32_t n)
{
    const uint8_t* P = j->P;
    const uint32_t plen = R32(P + 0x68);
    uint32_t lastA = 0, lastB = 0;
    const uint8_t *A = NULL, *B = NULL;
    if (__builtin_expect(t_wws_touch != NULL, 0)) {     /* (pc/phys) pc_phys_host.c: what this walk's result depends on */
        wws_touch* t = t_wws_touch;
        for (uint32_t i = 0; i < n; i++, t->n++) if (t->n < t->room) t->at[t->n] = j->obj[i];
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t oea = j->obj[i];
        const uint8_t* rec = GA(j, oea, 32);
        if (j->fb) return 0;
        const uint32_t bea = R32(rec + 4), aea = R32(rec + 8);
        if (!bea) continue;
        if (aea != lastA) {
            A = GA(j, aea, 48);
            if (bea != lastB) B = GA(j, bea, 16);
            lastB = bea;
        }
        lastA = aea;
        /* the first object of a batch with A at EA 0: the SPU job uses its slot's stale bytes */
        if (!A || !B) { j->fb |= FB_CAND; j->bad_ea = oea; return 0; }
        const uint8_t* C = GA(j, R32(rec), 80);
        if (j->fb) return 0;
        if (!(i32(R32(A + 12)) > i32(R32(P + 0x54)))) continue;
        if (!filter(j, j->PROG, plen, j->prog_avail, oea, rec, A, B, C)) { if (j->fb) return 0; continue; }
        if (!layer(R32(P + 0x48), R32(P + 0x4C), R32(C + 0x3C), R32(C + 0x40) & R32(A + 0x10))) continue;
        if (i32(j->nc) > CAP - 1) return -1;
        uint8_t* e = j->cand + 16u * j->nc++;
        P32(e, bea); P32(e + 4, oea); P32(e + 8, R32(A + 0x14)); P32(e + 12, 0);
    }
    return 0;
}

/* ======================================================================================================== */
/* 2. the broadphase walk 0x103B8 (job220.c's walk: the same tree, pages, stack, context pool)                  */
/* ======================================================================================================== */
static void push(J* j, Req r)                          /* 0xFC80 */
{
    if (j->busy) j->S[j->ns++] = r;
    else { j->N = r; j->busy = r.ea != 0; }
}
static void insert(J* j, uint32_t pos, Req r)          /* 0xFA38 */
{
    if (!j->busy) { j->N = r; j->busy = r.ea != 0; return; }
    for (uint32_t k = j->ns; i32(k) > i32(pos); k--) j->S[k] = j->S[k - 1];
    j->S[pos] = r; j->ns++;
}

/* a node box through a 64-byte matrix (center / half extent, |M| for the extent) */
static void xbox(const uint8_t* M, u128 q0, u128 q1, u128* mn, u128* mx)
{
    const u128 M0 = LQ(M), M1 = LQ(M + 16), M2 = LQ(M + 32), M3 = LQ(M + 48);
    const u128 c = FM(FA(q0, q1), SPL(HALF));
    const u128 e = FS(q1, c);
    const u128 sm = SPL(0x80000000u);
    const u128 a0 = spu_andc(M0, sm), a1 = spu_andc(M1, sm), a2 = spu_andc(M2, sm);
    const u128 ct = FA(FMA(M2, splat(c, 2), FMA(M1, splat(c, 1), FM(M0, splat(c, 0)))), M3);
    const u128 ex = FMA(splat(e, 2), a2, FMA(splat(e, 0), a0, FM(splat(e, 1), a1)));
    *mx = FA(ct, ex); *mn = FS(ct, ex);
}

/* one walk from `node` (32 bytes) with `mode`: 0, or -1 (the stack, a buffer or the candidate list ran over) */
static int32_t walk(J* j, const uint8_t* node, uint32_t mode)
{
    memset(j->ctx, 0, sizeof j->ctx);
    j->ctx[0].h12 = 2;                                  /* the root's record (the walker's stack quad) */
    j->ctx[1].h14 = j->ctx[2].h14 = 256;               /* the pool's two records */
    j->pool_n = 0; j->pool_bump = 1; j->pool_free = 0;
    j->ns = 0; j->busy = 0;
    uint32_t cnt = 0, pages = 0;
    push(j, (Req){ (R32(node + 12) & 0xFFFFu) << 5, R32(node + 28), 0 });
    const u128 qmn = j->qmin, qmx = j->qmax;
    while (j->busy) {
        const Req cur = j->N;                           /* the page in flight; the stack's top goes next */
        if (j->ns) { j->N = j->S[--j->ns]; j->busy = j->N.ea != 0; }
        else j->busy = 0;
        int ctx = cur.ctx;
        /* a root child of size 0 is pushed and fetched as it is (a 0-byte GET): an empty page */
        if ((!cur.size && ctx < 0) || (cur.size & 15u) || cur.size > 4096 || (cur.ea & 15u)) {
            j->fb |= FB_PAGE; j->bad_ea = cur.ea; j->bad_size = cur.size; return 0;
        }
        if (++pages > PAGES_MAX) { j->fb |= FB_PAGE; j->bad_ea = cur.ea; return 0; }   /* a tree that leads back into itself */
        static const uint8_t none[16];
        const uint8_t* pg = cur.size ? G(j, cur.ea, cur.size) : none;
        if (j->fb) return 0;
        uint32_t count, nmat, mat_ea, flag, objs_hdr = 0, matsz;
        const uint8_t* nodes;
        if (ctx >= 0) {
            count = cur.size >> 5; nodes = pg;
            nmat = j->ctx[ctx].nmat; mat_ea = j->ctx[ctx].mat_ea; flag = j->ctx[ctx].flag;
            matsz = ctx ? nmat * 128u : 0;               /* the root's record has no matrices (stale stack) */
        } else {
            count = R32(pg + 12); nmat = R16(pg + 10); flag = R16(pg + 8); objs_hdr = R32(pg + 4);
            mat_ea = cur.ea + 16; matsz = nmat * 128u;
            if ((uint64_t)16 + matsz + (uint64_t)count * 32u > cur.size) { j->fb |= FB_PAGE; j->bad_ea = cur.ea; return 0; }
            nodes = pg + 16 + matsz;
        }
        const int swept = (flag & mode) != 0;
        for (uint32_t k = 0; k < count; k++) {
            const uint8_t* nd = nodes + 32u * k;
            const u128 q0 = LQ(nd), q1 = LQ(nd + 16);
            const int mi = (int8_t)nd[13];
            u128 mn = q0, mx = q1;
            if (mi >= 0) {
                if ((uint32_t)mi * 64u + 64u > matsz) { j->fb |= FB_MATRIX; j->bad_ea = cur.ea; j->bad_size = (uint32_t)mi; return 0; }
                const uint8_t* M = G(j, mat_ea + 64u * (uint32_t)mi, 64);
                if (j->fb) return 0;
                xbox(M, q0, q1, &mn, &mx);
                if (swept) {                            /* the second transform (nmat matrices further on) */
                    const uint32_t m2 = (uint32_t)mi + nmat;
                    if (m2 * 64u + 64u > matsz) { j->fb |= FB_MATRIX; j->bad_ea = cur.ea; j->bad_size = m2; return 0; }
                    const uint8_t* M2 = G(j, mat_ea + 64u * m2, 64);
                    if (j->fb) return 0;
                    u128 mn2, mx2;
                    xbox(M2, q0, q1, &mn2, &mx2);
                    mx = spu_selb(mx2, mx, FCGT(mx, mx2));
                    mn = spu_selb(mn, mn2, FCGT(mn, mn2));
                }
            }
            const u128 nmn = V4(mn._u32[0], mn._u32[1], mn._u32[2], mn._u32[2]);
            const u128 nmx = V4(mx._u32[0], mx._u32[1], mx._u32[2], mx._u32[2]);
            const u128 t1 = FCGT(qmx, nmn), t2 = FCGT(nmx, qmn);
            if (!(t1._u32[0] & t1._u32[1] & t1._u32[2] & t2._u32[0] & t2._u32[1] & t2._u32[2])) continue;
            const uint32_t kind = nd[12];
            if (kind == 1) {
                if (cnt == CAP) {
                    const int32_t r = callback(j, cnt);
                    if (j->fb) return 0;
                    if (r < 0 || (uint32_t)r == cnt) return -1;
                    cnt = (uint32_t)r;
                }
                const uint32_t base = ctx >= 0 ? j->ctx[ctx].objs : objs_hdr;
                j->obj[cnt++] = base + (q1._u32[3] << 5);
            } else if (kind == 2) {
                if (i32(j->ns) > 255) return -1;
                uint32_t pos = j->ns;
                if (i32(pos) > i32(j->ctx[1].h14)) pos = j->ctx[1].h14;
                if (i32(pos) > i32(j->ctx[2].h14)) pos = j->ctx[2].h14;
                insert(j, pos, (Req){ R16(nd + 14), q1._u32[3], -1 });
            } else if (kind == 0) {
                if (!R16(nd + 14)) continue;
                if (i32(j->ns) > 255) return -1;
                if (ctx < 0) {                          /* the nested tree's record, from the pool */
                    int c;
                    if (j->pool_free) { c = j->pool_free; j->pool_free = j->ctx[c].next; }
                    else if (j->pool_bump < 3) c = (int)j->pool_bump++;
                    else { j->fb |= FB_POOL; return 0; }
                    j->pool_n++;
                    if (matsz > 3968u) { j->fb |= FB_POOL; return 0; }   /* the copy would run past the record */
                    Ctx* x = &j->ctx[c];
                    x->h12 = 1; x->nmat = nmat; x->objs = objs_hdr; x->flag = flag; x->mat_ea = mat_ea;
                    ctx = c;
                }
                push(j, (Req){ R16(nd + 14) << 5, q1._u32[3], ctx });
                Ctx* x = &j->ctx[ctx];
                if (x->h12 == 1) x->h14 = (j->ns - 1u) & 0xFFFFu;
                x->h12 = (x->h12 + 1u) & 0xFFFFu;
            }
        }
        if (ctx >= 0) {                                 /* the page's reference on its record */
            Ctx* x = &j->ctx[ctx];
            x->h12 = (x->h12 - 1u) & 0xFFFFu;
            if (!x->h12) {
                if (ctx == 0) { j->fb |= FB_POOL; return 0; }   /* the root's record is never freed on the SPU either */
                x->h14 = 256; j->pool_n--; x->next = j->pool_free; j->pool_free = ctx;
            }
        }
    }
    if (cnt) { const int32_t r = callback(j, cnt); if (j->fb) return 0; return r; }
    return 0;
}

/* ======================================================================================================== */
/* 4. the signature 0x59A8: quicksort 0x5858 / partition 0x5450 on (word 0, word 1), then the byte hash 0x12CA0  */
/* ======================================================================================================== */
typedef struct { uint32_t w[4]; } E;
static inline int32_t ecmp(const E* a, const E* b)  /* the SPU job's compare: signed differences, word 0 then word 1 */
{
    const int32_t d0 = (int32_t)(a->w[0] - b->w[0]);
    return d0 ? d0 : (int32_t)(a->w[1] - b->w[1]);
}
static int32_t part5450(E* a, int32_t n)
{
    if (n == 2) {
        if (ecmp(&a[0], &a[1]) >= 0) { const E t = a[0]; a[0] = a[1]; a[1] = t; }
        return 0;
    }
    const int32_t mid = n / 2, last = n - 1;
    E* pv;
    if (ecmp(&a[mid], &a[0]) >= 0) {
        if (ecmp(&a[last], &a[0]) < 0) pv = &a[0];
        else pv = ecmp(&a[mid], &a[last]) < 0 ? &a[mid] : &a[last];
    } else {
        if (ecmp(&a[0], &a[last]) < 0) pv = &a[0];
        else pv = ecmp(&a[last], &a[mid]) < 0 ? &a[mid] : &a[last];
    }
    const E piv = *pv;
    *pv = a[n - 1];
    int32_t lo = 0, hi = n - 1;
    while (hi > lo) {
        if (ecmp(&a[lo], &piv) < 0) { lo++; continue; }
        if (ecmp(&a[hi - 1], &piv) > 0) { hi--; continue; }
        const E t = a[lo]; a[lo] = a[hi - 1]; a[hi - 1] = t;
        lo++; hi--;
    }
    a[n - 1] = a[lo]; a[lo] = piv;
    return lo;
}
static void sort5858(E* a, int32_t n)
{
    while (n > 1) {
        const int32_t p = part5450(a, n);
        const int32_t r = n - p;                        /* the right part is r - 1 long */
        if (r > p) { sort5858(a, p); n = r - 1; a += p + 1; }
        else { sort5858(a + p + 1, r - 1); n = p; }
    }
}

#include "job213_contact.h"

/* ======================================================================================================== */
/* the module                                                                                              */
/* ======================================================================================================== */
static J13_TLS J* t_j;
static J13_TLS E* t_e;
static J13_TLS Arena t_a;
static J13_TLS uint8_t* t_out;                          /* the result record and the contacts */

static int body213(J* j, wws_njob* nj, unsigned csr);
static int run213(wws_njob* nj)
{
    /* the SPU threads' float mode for the lean ops: RZ + FTZ + DAZ when the runtime runs SPU code that way */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    if (!t_j) t_j = (J*)malloc(sizeof(J));
    if (!t_e) t_e = (E*)malloc(CAP * sizeof(E));
    if (!t_out) t_out = (uint8_t*)malloc(16 + 256 * CONTACTS_MAX);
    const int r = (t_j && t_e && t_out) ? body213(t_j, nj, csr) : (nj->fallback = FB_MEM, 0);
    _mm_setcsr(csr);
    return r;
}
static int body213(J* j, wws_njob* nj, unsigned csr)
{
    j->nj = nj; j->fb = 0; j->bad_ea = j->bad_size = 0;
    /* the inputs: set 1's list (P 0x80, the shape pointers, the filter program) */
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 16 || (b->size & 7u) || b->size > 256) { nj->fallback = FB_LIST; return 0; }
    const uint8_t* l = nj->read(nj, b->ea, b->size);
    if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    const uint32_t s0 = R32(l) & 0x7FFFu, e0 = R32(l + 4), s1 = R32(l + 8) & 0x7FFFu, e1 = R32(l + 12);
    const uint32_t s2 = b->size >= 24 ? R32(l + 16) & 0x7FFFu : 0, e2 = b->size >= 24 ? R32(l + 20) : 0;
    if (s0 != 0x80u || (e0 & 15u)) { nj->fallback = FB_LIST; return 0; }
    const uint8_t* P = nj->read(nj, e0, 0x80);
    if (!P) { nj->fallback = FB_EA; nj->bad_ea = e0; nj->bad_size = 0x80; return 0; }
    j->P = P;
    /* the job finds the program at P + 128 + the shape pointers rounded up to 16: the list must have put it there */
    const uint32_t nsh = R32(P + 0x64);
    if (nsh > 1024u || ((s1 + 15u) & ~15u) != ((4u * nsh + 15u) & ~15u) || (s1 && (e1 & 15u)) || (s2 && (e2 & 15u))) {
        nj->fallback = FB_LIST; return 0;
    }
    j->PROG = j->SHAPES = NULL; j->prog_avail = 0;
    if (nsh) {
        j->SHAPES = nj->read(nj, e1, 4u * nsh);
        if (!j->SHAPES) { nj->fallback = FB_EA; nj->bad_ea = e1; nj->bad_size = 4u * nsh; return 0; }
    }
    if (s2) {
        j->PROG = nj->read(nj, e2, s2);
        if (!j->PROG) { nj->fallback = FB_EA; nj->bad_ea = e2; nj->bad_size = s2; return 0; }
        j->prog_avail = s2;
    }
    /* the scratch layout (set 3) the job builds from P+0x78: queue, lists and arrays must fit */
    const uint32_t scr = R32(P + 0x78), out_ea = R32(P + 0x74);
    if (scr < 0x10000u || scr > 0x25000u || (out_ea & 15u)) { nj->fallback = FB_PARAM; return 0; }

    {   /* the body's box, lane 3 = lane 2 (the walk's compare) */
        const u128 a = LQ(P), c = LQ(P + 16);
        j->qmin = V4(a._u32[0], a._u32[1], a._u32[2], a._u32[2]);
        j->qmax = V4(c._u32[0], c._u32[1], c._u32[2], c._u32[2]);
    }
    /* 2.-3. the walks */
    j->nc = 0;
    int32_t wr = 0;
    const uint32_t m50 = R32(P + 0x50);
    if (m50 == 255u && P[0x58] == 0) {
        wr = walk(j, P + 0x20, 2);
    } else {
        const uint8_t* root = GA(j, R32(P + 0x3C), 256);
        for (uint32_t bit = 0; bit < 8 && !j->fb; bit++) {
            if (!(m50 >> bit & 1u)) continue;
            const uint32_t mode = (0x4Du >> bit & 1u) ? 0u : (P[0x58] ? 3u : 2u);
            wr = walk(j, root + 32u * bit, mode);
            if (wr < 0) break;
        }
    }
    if (j->fb) { nj->fallback = j->fb; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }

    /* 4. the signature */
    const uint32_t n = j->nc;
    E* e = t_e;
    for (uint32_t i = 0; i < n; i++)
        for (int w = 0; w < 4; w++) e[i].w[w] = R32(j->cand + 16u * i + 4u * w);
    sort5858(e, (int32_t)n);
    uint32_t h = R32(P + 0x60);
    for (uint32_t i = 0; i < n; i++)
        for (int w = 0; w < 4; w++) {
            const uint32_t v = e[i].w[w];
            h = h * 997u + (v >> 24); h = h * 997u + (v >> 16 & 255u); h = h * 997u + (v >> 8 & 255u); h = h * 997u + (v & 255u);
        }
    if (!h) h = 1;

    /* 5. the contacts, unless the signature is the body's or nothing was found */
    uint8_t* out = t_out;
    memset(out, 0, 16);
    P32(out, R32(P + 0x40)); P32(out + 4, h);
    uint32_t status = wr < 0, count = 0;
    if (h != R32(P + 0x5C) && n && nsh) {
        Ctc c = { j, &t_a, out, 0 };
        t_a.cur = NULL;
        _mm_setcsr(csr);                                /* plain floats, as the caller has them */
        status = contacts(&c, status);
        if (j->fb) { nj->fallback = j->fb; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }
        count = c.n;
    }
    /* their place in the shared contact buffer; full: the PPU side makes this body's contacts again (status 4) */
    const uint32_t bytes = count * 256u, at = nj->atomic_add(nj, R32(P + 0x6C), bytes);
    if (bytes) {
        if (at + bytes > R32(P + 0x70) || !at) { status = 4; count = 0; }
        else { P32(out + 12, at); nj->put(nj, at, out + 16, bytes, NULL); }
    }
    out[8] = (uint8_t)status; out[10] = (uint8_t)(count >> 8); out[11] = (uint8_t)count;
    nj->put(nj, out_ea, out, 16, NULL);
    return 1;
}

const wws_nmod wws_nmod_213 = { 213, "body narrowphase", run213, NULL, s_reasons, 0x2u };
#if defined(J13_V3) && defined(__clang__)
#pragma clang attribute pop
#endif
