/* job220.c -- job module 220 (jobmod_cbb4b5c85d75_e59f8), the batched segment queries against the static collision
 * world, as a PC function on the job runner (wws_njob.h, Track B2): no SPU, no local store, no DMA, no channels.
 *
 * One job = one query that the PPU kicked (0x298FF4, work/maps/critical-jobs/physics.md "Job 220"): 1-4 segments in
 * the query's space. The job
 *   1. takes the segments' box in world space (0x6088: through the query's matrix, the 2n end points);
 *   2. walks the world's broadphase tree for that box (0x6BA0): 32-byte nodes in pages the tree names by (size, EA);
 *      node byte 12 = kind (0 a child page of the same tree, 1 an object, 2 the root page of a nested tree with its
 *      own header and matrices), byte 13 = the matrix (signed, < 0 = the box is in world space already), +14 the child
 *      page's size, +28 the child page's EA or the object's index. The SPU job fetched one page at a time, the next
 *      one in flight and the rest on a 256-deep stack; the order it takes them in (the in-flight page first, then the
 *      stack's top; a nested tree's root goes in below the pages of the trees still open) is the order objects come
 *      out in, so it is kept here exactly (Walk: the slot N and the stack S), with no data moved;
 *   3. filters each object (the callback 0x41B8 / 0x9670): its 32-byte record, three more records it points to (48,
 *      16, 80 bytes), and the query's filter program (a bit-stack bytecode of 15 ops: layer masks, ids, ranges);
 *   4. clips the segments through each object's BSP tree and sorts / merges the hits (0x7470: the port of
 *      natives/spu/job220_native.c, which was checked exact against the lifted function on 320,000 live calls; here
 *      on plain arrays instead of the local store, its GETs plain reads);
 *   5. writes the hits (0x8B48): one atomic add on the query buffer's cursor for the room, a table of the first hit
 *      per segment, the hit records (48 bytes: point, plane, t / object / plane index) chained per segment, and the
 *      16-byte status the drain 0x29A8EC reads (count, overflow flag, the two EAs).
 * Inputs: the descriptor's list load (buffer set 1): element 0 = the 0x90-byte query header (matrix +0x00, flags
 * +0x40, the tree root's size +0x5E and EA +0x6C, segment count +0x70, filter length +0x74, the cursor EA +0x78 and
 * its limit +0x7C, the status EA +0x80), element 1 = the segments (32 bytes each), element 2 = the filter program.
 *
 * Floats: the SPU's single precision through the runtime's lean helpers (one packed op under the SPU threads' MXCSR,
 * set for the run as job204.c does). Every output byte is the lifted job's (the replay checks them all).
 * Declined (the lifted job runs, nothing written): objects without a BSP tree (the box / sphere shapes of 0x7470's
 * other paths), a tree page or record the SPU would read from stale local store (bad size / alignment, a matrix
 * past the page's), full plane list / fragment ring / hit list, an empty context pool, an input layout other than
 * the kick's.
 *
 * PS3_NATIVE_J220=0: off (the SPU job runs; PS3_NATIVE_CULL=0 turns every native job module off). */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <xmmintrin.h>

#if defined(_WIN32)
#define J20_TLS __declspec(thread)
#else
#define J20_TLS __thread
#endif

#define FA   spu_fa_lean
#define FS   spu_fs_lean
#define FM   spu_fm_lean
#define FMA  spu_fma_lean
#define FNMS spu_fnms_lean
#define FCGT spu_fcgt_lean

#define ONE  0x3F800000u
#define HALF 0x3F000000u
#define M32  0xFFFFFFFFu
#define THR6140 0x0DA2425Fu

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline u128 V4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
static inline u128 LQ(const uint8_t* p) { return V4(R32(p), R32(p + 4), R32(p + 8), R32(p + 12)); }
static inline void SQ(uint8_t* p, u128 v) { for (int i = 0; i < 4; i++) P32(p + 4 * i, v._u32[i]); }
static inline u128 SPL(uint32_t x) { return V4(x, x, x, x); }
static inline u128 splat(u128 v, int i) { return SPL(v._u32[i]); }
static inline int32_t i32(uint32_t v) { return (int32_t)v; }
static inline int32_t i16(uint32_t v) { return (int16_t)(uint16_t)v; }
static inline uint32_t cmod(uint32_t x, uint32_t m)       /* C signed x % m (m a power of two), as compiled */
{
    const int32_t sx = (int32_t)x; const uint32_t r = (uint32_t)(sx < 0 ? -sx : sx) & (m - 1u);
    return sx < 0 ? (uint32_t)(-(int32_t)r) : r;
}

/* Fallback reasons */
enum { FB_LIST = 1, FB_EA = 2, FB_SHAPE = 4, FB_PAGE = 8, FB_MATRIX = 16, FB_POOL = 32, FB_PLANES = 64, FB_RING = 128,
       FB_HITS = 256, FB_PROG = 512, FB_MEM = 1024, FB_CAND = 2048 };
static const char* const s_reasons[] = { "LIST", "EA", "SHAPE", "PAGE", "MATRIX", "POOL", "PLANES", "RING", "HITS", "PROG",
                                         "MEM", "CAND", NULL };

/* ---------------- the job's state ---------------- */
#define QN   256           /* the BSP walk's node queue */
#define FN   1024          /* the fragment ring */
#define PLN  1024          /* the plane list */
#define HN   1024          /* the hit list */
#define CN   1024          /* the candidate buffer */
/* Damaged data can lead a tree back into itself, and then neither walk below would end. No tree of the game comes near
 * these: 65536 pages of 4 KB are the PS3's whole 256 MB; a BSP names its nodes with 15 bits, so it has at most 32768, and
 * the walk comes past each one once per object. */
#define PAGES_MAX 65536u   /* tree pages of one query (job 213 has the same) */
#define STEPS_MAX 65536u   /* BSP nodes of one object */
#define SEGB 0x20u         /* a segment's code in fragments and hits: SEGB + 32 * index (the SPU had its LS address) */

typedef struct { uint32_t size, ea; int ctx; } Req;   /* a tree page; ctx -1 = none (a nested tree's root page) */
typedef struct { uint32_t objs, flag, nmat, mat_ea; uint32_t h12, h14; int next; } Ctx;

typedef struct {
    wws_njob* nj;
    uint32_t fb, bad_ea, bad_size;
    int endless;                                        /* a walk was cut off at PAGES_MAX or STEPS_MAX */
    /* inputs */
    const uint8_t *H, *SEG, *PROG;
    uint32_t nseg, prog_avail;
    u128 qmin, qmax;
    /* the tree walk */
    Req N; int busy;
    Req S[260]; uint32_t ns;
    Ctx ctx[3]; uint32_t pool_n, pool_bump; int pool_free;
    uint32_t cand[CN];
    /* the BSP walk (0x7470) */
    struct { uint8_t side; uint32_t node, fb, fe; } q[QN];
    u128 frag[FN];
    uint32_t pl_n, pl_ea[PLN]; uint16_t pl_idx[PLN];
    uint32_t tp_n; u128 tp[PLN];
    uint32_t nh; u128 hit[HN];
    /* output */
    uint8_t out[0x8000];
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
/* A walk that would not end: the query is answered with "nothing hit". Not declined, and not "ran out of room": the lifted
 * job and the game's own version of the query (0x29A6A4) would then walk the same data, without a limit. */
static void endless(J* j, const char* what, uint32_t ea)
{
    static int said;
    j->endless = 1;
    if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "[njob] 220: %s at 0x%08X leads back into itself (damaged data): the query is answered with no hit "
                        "(said once)\n", what, ea);
}
/* a record the SPU job GETs into a 16-aligned local-store slot: a 16-aligned EA (else the MFC copies nothing) */
static const uint8_t* GA(J* j, uint32_t ea, uint32_t size)
{
    if (ea & 15u) { if (!(j->fb & FB_EA)) { j->bad_ea = ea; j->bad_size = size | 0x80000000u; } j->fb |= FB_EA; }
    return G(j, ea, size);
}

/* ======================================================================================================== */
/* 2. the broadphase walk (0x6BA0 with 0x6468 / 0x6220 / 0x65E8 / 0x4B88), the filter callback (0x41B8, 0x9670)  */
/* ======================================================================================================== */
static const uint8_t s_step[15] = { 4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 12, 12, 4, 4, 8 };   /* LS 0xA160 */

/* 0x9670: 1 = the object passes the query's filter */
static int filter(J* j, uint32_t cand, const uint8_t* rec, const uint8_t* A, const uint8_t* B, const uint8_t* C)
{
    const uint32_t len = R32(j->H + 0x74);
    if (R32(rec + 4) == 0) return 0;
    if (len == 0) return 1;
    if (len > j->prog_avail) { j->fb |= FB_PROG; return 0; }
    const uint8_t* P = j->PROG;
    uint32_t pc = 0, acc = 0;
    for (;;) {
        if (pc + 4 > j->prog_avail) { j->fb |= FB_PROG; return 0; }
        const uint32_t op = R32(P + pc);
        if (op > 14) return 0;
        if (pc + s_step[op] > j->prog_avail && s_step[op] > 4) { j->fb |= FB_PROG; return 0; }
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

/* 0x41B8: filter cand[from, n) in place; the new count */
static uint32_t callback(J* j, uint32_t from, uint32_t n)
{
    uint32_t o = from;
    if (i32(n - from) <= -2) return from;
    for (uint32_t i = from; i32(i) < i32(n); i++) {
        const uint32_t c = j->cand[i];
        const uint8_t* rec = GA(j, c, 32);
        if (j->fb) return o;
        if (R32(rec + 4) == 0) continue;
        /* the SPU job GETs this record only when its EA differs from the last one it got, 0 at the start: 0 = a
         * stale slot */
        if (!R32(rec + 8)) { j->fb |= FB_CAND; j->bad_ea = c; return o; }
        const uint8_t* A = GA(j, R32(rec + 8), 48);
        const uint8_t* B = GA(j, R32(rec + 4), 16);
        const uint8_t* C = GA(j, R32(rec), 80);
        if (j->fb) return o;
        if (filter(j, c, rec, A, B, C)) j->cand[o++] = c;
        if (j->fb) return o;
    }
    return o;
}

static void push(J* j, Req r)                          /* 0x6468 */
{
    if (j->busy) j->S[j->ns++] = r;
    else { j->N = r; j->busy = r.ea != 0; }
}
static void insert(J* j, uint32_t pos, Req r)          /* 0x6220 */
{
    if (!j->busy) { j->N = r; j->busy = r.ea != 0; return; }
    for (uint32_t k = j->ns; i32(k) > i32(pos); k--) j->S[k] = j->S[k - 1];
    j->S[pos] = r; j->ns++;
}

/* 0x6BA0: the objects whose boxes meet the query's, filtered; the count, or -1 (the stack or the buffer ran over) */
static int32_t walk(J* j)
{
    const uint8_t* H = j->H;
    memset(j->ctx, 0, sizeof j->ctx);
    j->ctx[0].h12 = 2;                                  /* the root's record (the walker's stack quad) */
    j->ctx[1].h14 = j->ctx[2].h14 = 256;               /* the pool's two records (W+0x2C80, W+0x3C10) */
    j->pool_n = 0; j->pool_bump = 1; j->pool_free = 0;
    j->ns = 0; j->busy = 0;
    uint32_t cnt = 0, done = 0, pages = 0;
    push(j, (Req){ (R32(H + 0x5C) & 0xFFFFu) << 5, R32(H + 0x6C), 0 });
    const u128 qmn = V4(j->qmin._u32[0], j->qmin._u32[1], j->qmin._u32[2], j->qmin._u32[2]);
    const u128 qmx = V4(j->qmax._u32[0], j->qmax._u32[1], j->qmax._u32[2], j->qmax._u32[2]);
    while (j->busy) {
        const Req cur = j->N;                           /* 0x65E8: the page in flight; the stack's top goes next */
        if (j->ns) { j->N = j->S[--j->ns]; j->busy = j->N.ea != 0; }
        else j->busy = 0;
        if (!cur.size || (cur.size & 15u) || cur.size > 4096 || (cur.ea & 15u)) {
            j->fb |= FB_PAGE; j->bad_ea = cur.ea; j->bad_size = cur.size; return 0;
        }
        if (++pages > PAGES_MAX) { endless(j, "the tree page", cur.ea); return 0; }
        const uint8_t* pg = G(j, cur.ea, cur.size);
        if (j->fb) return 0;
        /* 0x4B88: the page's record */
        int ctx = cur.ctx;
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
        (void)flag;                                     /* the swept box (flag & the walk's r6, 0 in this job) */
        for (uint32_t k = 0; k < count; k++) {
            const uint8_t* nd = nodes + 32u * k;
            const u128 q0 = LQ(nd), q1 = LQ(nd + 16);
            const int mi = (int8_t)nd[13];
            u128 mn = q0, mx = q1;
            if (mi >= 0) {
                if ((uint32_t)mi * 64u + 64u > matsz) { j->fb |= FB_MATRIX; j->bad_ea = cur.ea; j->bad_size = (uint32_t)mi; return 0; }
                const uint8_t* M = G(j, mat_ea + 64u * (uint32_t)mi, 64);
                if (j->fb) return 0;
                const u128 M0 = LQ(M), M1 = LQ(M + 16), M2 = LQ(M + 32), M3 = LQ(M + 48);
                const u128 c = FM(FA(q0, q1), SPL(HALF));
                const u128 e = FS(q1, c);
                const u128 sm = SPL(0x80000000u);
                const u128 a0 = spu_andc(M0, sm), a1 = spu_andc(M1, sm), a2 = spu_andc(M2, sm);
                const u128 ct = FA(FMA(M2, splat(c, 2), FMA(M1, splat(c, 1), FM(M0, splat(c, 0)))), M3);
                const u128 ex = FMA(splat(e, 2), a2, FMA(splat(e, 0), a0, FM(splat(e, 1), a1)));
                mx = FA(ct, ex); mn = FS(ct, ex);
            }
            const u128 nmn = V4(mn._u32[0], mn._u32[1], mn._u32[2], mn._u32[2]);
            const u128 nmx = V4(mx._u32[0], mx._u32[1], mx._u32[2], mx._u32[2]);
            const u128 t1 = FCGT(qmx, nmn), t2 = FCGT(nmx, qmn);
            if (!(t1._u32[0] & t1._u32[1] & t1._u32[2] & t2._u32[0] & t2._u32[1] & t2._u32[2])) continue;
            const uint32_t kind = nd[12];
            if (kind == 1) {
                if (cnt == CN) {
                    const uint32_t r = callback(j, done, cnt);
                    if (j->fb) return 0;
                    if (i32(r) < 0 || r == cnt) return -1;
                    cnt = done = r;
                }
                const uint32_t base = ctx >= 0 ? j->ctx[ctx].objs : objs_hdr;
                j->cand[cnt++] = base + (q1._u32[3] << 5);
            } else if (kind == 2) {
                if (i32(j->ns) > 255) return -1;
                uint32_t pos = j->ns;
                if (i32(pos) > i32(j->ctx[1].h14)) pos = j->ctx[1].h14;
                if (i32(pos) > i32(j->ctx[2].h14)) pos = j->ctx[2].h14;
                insert(j, pos, (Req){ R16(nd + 14), q1._u32[3], -1 });
            } else if (kind == 0) {
                if (!R16(nd + 14)) continue;
                if (i32(j->ns) > 255) return -1;
                if (ctx < 0) {                          /* 0x7310: the nested tree's record, from the pool */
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
        if (ctx > 0 || (ctx == 0)) {                     /* 0x7010: the page's reference on its record */
            Ctx* x = &j->ctx[ctx];
            x->h12 = (x->h12 - 1u) & 0xFFFFu;
            if (!x->h12) {
                if (ctx == 0) { j->fb |= FB_POOL; return 0; }   /* the root's record is never freed on the SPU either */
                x->h14 = 256; j->pool_n--; x->next = j->pool_free; j->pool_free = ctx;
            }
        }
    }
    if (i32(cnt) > i32(done)) { done = callback(j, done, cnt); if (j->fb) return 0; }
    return (int32_t)done;
}

/* ======================================================================================================== */
/* 4. the BSP clip and the hit sort / merge (0x7470; natives/spu/job220_native.c's port, on arrays)             */
/* ======================================================================================================== */
static inline u128 vsel(u128 a, u128 b, u128 m) { return spu_selb(a, b, m); }
static inline u128 vand(u128 a, u128 b) { return V4(a._u32[0] & b._u32[0], a._u32[1] & b._u32[1], a._u32[2] & b._u32[2], a._u32[3] & b._u32[3]); }
static inline u128 yzxx(u128 v) { return V4(v._u32[1], v._u32[2], v._u32[0], v._u32[0]); }
static inline u128 P70(u128 a, u128 b) { return V4(a._u32[1], a._u32[2], a._u32[3], b._u32[0]); }
static inline u128 P80(u128 a, u128 b) { return V4(a._u32[2], a._u32[3], b._u32[0], b._u32[1]); }
static inline u128 P90(u128 a, u128 b) { return V4(a._u32[0], b._u32[0], a._u32[1], b._u32[1]); }
static inline u128 PA0(u128 a, u128 b) { return V4(a._u32[2], b._u32[2], a._u32[3], b._u32[3]); }
static inline u128 xneg(u128 v) { return V4(v._u32[0] ^ 0x80000000u, v._u32[1] ^ 0x80000000u, v._u32[2] ^ 0x80000000u, v._u32[3] ^ 0x80000000u); }
static inline u128 vrcp(u128 x) { return spu_fi(x, spu_frest(x)); }
static inline u128 vrsq(u128 x) { return spu_fi(x, spu_frsqest(x)); }
#define LANE3   V4(0, 0, 0, M32)
#define LANE012 V4(M32, M32, M32, 0)
#define SPL1    SPL(ONE)
#define Z4      V4(0, 0, 0, 0)
static inline uint32_t fa1(uint32_t a, uint32_t b) { return FA(SPL(a), SPL(b))._u32[0]; }
static inline uint32_t fs1(uint32_t a, uint32_t b) { return FS(SPL(a), SPL(b))._u32[0]; }
static inline uint32_t fm1(uint32_t a, uint32_t b) { return FM(SPL(a), SPL(b))._u32[0]; }
static inline uint32_t fma1(uint32_t a, uint32_t b, uint32_t c) { return FMA(SPL(a), SPL(b), SPL(c))._u32[0]; }
static inline uint32_t fnms1(uint32_t a, uint32_t b, uint32_t c) { return FNMS(SPL(a), SPL(b), SPL(c))._u32[0]; }
static inline int gt1(uint32_t a, uint32_t b) { return FCGT(SPL(a), SPL(b))._u32[0] != 0; }

static void inv_affine(const u128 R[4], u128 out[4])           /* 0x6A98 */
{
    const u128 r0 = R[0], r1 = R[1], r2 = R[2], r3 = R[3];
    const u128 a1 = yzxx(r1), a0 = yzxx(r0), a2 = yzxx(r2);
    const u128 r59 = FM(r0, a1), r56 = FM(r2, a0), r53 = FM(r1, a2);
    const u128 n3 = xneg(r3);
    const u128 r48 = FNMS(r1, a0, r59), r47 = FNMS(r0, a2, r56), r45 = FNMS(r2, a1, r53);
    const u128 c01 = yzxx(r48), c20 = yzxx(r47), c12 = yzxx(r45);
    const u128 r29 = FM(c01, r2);
    const u128 r36 = P90(c20, Z4), r35 = P90(c12, c01), r31 = PA0(c12, c01), r32 = PA0(c20, Z4);
    const u128 r19 = P90(r35, r36), r17 = PA0(r35, r36), r13 = P90(r31, r32);
    const u128 det = splat(FA(FA(r29, P70(r29, r29)), P80(r29, r29)), 0);
    const u128 r8 = FMA(r13, splat(n3, 2), FMA(r17, splat(n3, 1), FM(r19, splat(n3, 0))));
    const u128 y = vrcp(det);
    const u128 inv = vand(FMA(FNMS(y, det, SPL1), y, y), LANE012);
    out[0] = FM(r19, inv); out[1] = FM(r17, inv); out[2] = FM(r13, inv); out[3] = FMA(r8, inv, V4(0, 0, 0, ONE));
}
static u128 plane_xform(u128 p, const u128 Mx[4])                /* 0x6140 */
{
    const u128 n = vand(p, LANE012);
    const u128 n2 = FMA(Mx[2], splat(n, 2), FMA(Mx[1], splat(n, 1), FM(Mx[0], splat(n, 0))));
    const u128 t = FM(vsel(Mx[3], SPL1, LANE3), vand(n2, LANE012));
    const u128 s = FA(FA(t, P70(t, t)), P80(t, t));
    const u128 w = FA(splat(p, 3), splat(s, 0));
    const u128 r6 = vsel(n2, w, LANE3);
    const u128 q2 = FM(r6, r6);
    const u128 l2 = splat(FA(FA(q2, P70(q2, q2)), P80(q2, q2)), 0);
    const u128 big = FCGT(l2, SPL(THR6140));
    const u128 y = vrsq(l2);
    const u128 r = FMA(FNMS(l2, FM(y, y), SPL1), FM(y, SPL(HALF)), y);
    return vsel(r6, FM(r6, r), big);
}
static int cmp4D00(u128 a, u128 b)
{
    const uint32_t d = a._u32[0] - b._u32[0];
    if (d) return i32(d) < 0 ? -1 : 1;
    const uint32_t f = fs1(a._u32[1], b._u32[1]);
    if (gt1(0, f)) return -1;
    return gt1(f, 0) ? 1 : 0;
}
static uint32_t part5350(u128* X, uint32_t n)
{
    if (n == 2) {
        if (cmp4D00(X[0], X[1]) > -1) { const u128 a = X[0]; X[0] = X[1]; X[1] = a; }
        return 0;
    }
    uint32_t jj = n - 1u;
    const int32_t sn = i32(n);
    const uint32_t m = (uint32_t)((sn + (sn < 0 ? 1 : 0)) >> 1), last = n - 1u;
    uint32_t piv;
    if (cmp4D00(X[m], X[0]) > -1) {
        if (cmp4D00(X[last], X[0]) < 0) piv = 0;
        else if (cmp4D00(X[m], X[last]) < 0) piv = m;
        else piv = last;
    } else {
        if (cmp4D00(X[0], X[last]) < 0) piv = 0;
        else if (cmp4D00(X[last], X[m]) > -1) piv = last;
        else piv = m;
    }
    const u128 P = X[piv];
    X[piv] = X[last];
    uint32_t i = 0;
    if (i32(jj) > 0) {
        for (;;) {
            if (cmp4D00(X[i], P) > -1) {
                if (cmp4D00(X[jj - 1u], P) > 0) jj -= 1u;
                else { const u128 a = X[i]; X[i] = X[jj - 1u]; X[jj - 1u] = a; i += 1u; jj -= 1u; }
                if (!(i32(jj) > i32(i))) break;
            } else {
                i += 1u;
                if (!(i32(jj) > i32(i))) break;
            }
        }
    }
    X[n - 1u] = X[i];
    X[i] = P;
    return i;
}
static void qsort55C0(u128* X, uint32_t n, uint32_t thr)
{
    for (;;) {
        if (!(i32(n) > i32(thr))) return;
        const uint32_t p = part5350(X, n);
        if (i32(n - p) > i32(p)) { qsort55C0(X, p, thr); n = n - p - 1u; X = X + p + 1u; }
        else { qsort55C0(X + p + 1u, n - p - 1u, thr); n = p; }
        if (!(i32(n) > i32(thr))) return;
    }
}
static uint32_t compact5210(J* j, uint32_t b, uint32_t e)
{
#define FLAG(k) ((j->frag[k]._u32[3] >> 11) & 1u)
    if (b == e) return e;
    uint32_t k = b, jj = e;
    for (;;) {
        if (FLAG(k)) k = cmod(k + 1u, FN);
        else {
            for (;;) { jj = cmod(jj + (FN - 1u), FN); if (jj == k) return k; if (FLAG(jj)) break; }
            const u128 x = j->frag[jj]; j->frag[jj] = j->frag[k]; j->frag[k] = x;
            k = cmod(k + 1u, FN);
        }
        if (k == jj) return k;
    }
#undef FLAG
}
static inline u128 segpt(J* j, uint32_t code, int end) { return LQ(j->SEG + (code - SEGB) + (end ? 16u : 0u)); }

/* one object with a BSP tree (0x7F10 .. 0x8B40): its fragments of the segments, clipped node by node */
static void instance(J* j, uint32_t ea, const uint8_t* C, const uint8_t* T, uint32_t root)
{
    const uint32_t M = j->nseg;
    u128 R[4], I[4], B[4], Tt[4];
    for (int k = 0; k < 4; k++) R[k] = LQ(j->H + 16 * k);
    inv_affine(R, I);
    for (int k = 0; k < 4; k++) B[k] = LQ(T + 16 * k);
    for (int k = 0; k < 4; k++) {
        const u128 b = B[k];
        u128 t = FMA(I[2], splat(b, 2), FMA(I[1], splat(b, 1), FM(I[0], splat(b, 0))));
        if (k == 3) t = FA(t, I[3]);
        Tt[k] = t;
    }
    const u128 T0 = Tt[0], T1 = Tt[1], T2 = Tt[2], T3 = Tt[3];
    const u128 c01 = yzxx(FNMS(T1, yzxx(T0), FM(T0, yzxx(T1))));
    const u128 c20 = yzxx(FNMS(T0, yzxx(T2), FM(T2, yzxx(T0))));
    const u128 c12 = yzxx(FNMS(T2, yzxx(T1), FM(T1, yzxx(T2))));
    const u128 r7 = FM(c01, T2);
    const u128 det = splat(FA(FA(r7, P70(r7, r7)), P80(r7, r7)), 0);
    const u128 r8 = P90(c12, c01), r13 = P90(c20, Z4), r73 = PA0(c12, c01), r74 = PA0(c20, Z4);
    const u128 r63 = P90(r8, r13), r62 = PA0(r8, r13), r61 = P90(r73, r74);
    const u128 nT3 = xneg(T3);
    const u128 r59 = FMA(r61, splat(nT3, 2), FMA(r62, splat(nT3, 1), FM(r63, splat(nT3, 0))));
    const u128 y = vrcp(det);
    const u128 inv = vand(FMA(FNMS(y, det, SPL1), y, y), LANE012);
    const u128 r99 = vand(FM(r63, inv), LANE012), r97 = vand(FM(r62, inv), LANE012), r100 = vand(FM(r61, inv), LANE012);
    const u128 r98 = vsel(FMA(r59, inv, V4(0, 0, 0, ONE)), SPL1, LANE3);
    const u128 r91 = P90(r99, r100), r92 = P90(r97, r98), r96 = PA0(r99, r100), r95 = PA0(r97, r98);
    const u128 MP[4] = { P90(r91, r92), PA0(r91, r92), P90(r96, r95), vsel(T3, SPL1, LANE3) };
    /* 0x6088 with the identity rows: the AABB of the 2m end points */
    u128 bmin = SPL(0x7FFFFFFFu), bmax = SPL(M32);
    if (i32(2u * M) > 0) {
        const u128 ID[4] = { V4(ONE, 0, 0, 0), V4(0, ONE, 0, 0), V4(0, 0, ONE, 0), V4(0, 0, 0, ONE) };
        for (uint32_t k = 0; k < 2u * M; k++) {
            const u128 p = vsel(LQ(j->SEG + 16u * k), SPL1, LANE3);
            const u128 v = FA(FMA(ID[2], splat(p, 2), FMA(ID[1], splat(p, 1), FM(ID[0], splat(p, 0)))), ID[3]);
            bmin = vsel(v, bmin, FCGT(v, bmin));
            bmax = vsel(bmax, v, FCGT(v, bmax));
        }
    }
    /* 0x5EE0 and the object's plane-list entry */
    const uint32_t nodes = R32(C + 0x30), planes = R32(C + 0x34);
    if ((nodes & 1u) || (planes & 15u)) { j->fb |= FB_SHAPE; j->bad_ea = ea; return; }   /* the SPU's quad-wrapped loads */
    uint32_t pl_n = j->pl_n;
    if (i32(pl_n + 1u) > PLN) { j->fb |= FB_PLANES; return; }
    j->pl_n = pl_n + 1u; j->pl_ea[pl_n] = ea; j->pl_idx[pl_n] = 0xFFFFu;
    j->tp[j->tp_n++] = Z4;
    uint32_t idx = pl_n & 1023u;
    for (int32_t jx = 0; jx < i32(M); jx++) j->frag[jx] = V4(SEGB + 32u * (uint32_t)jx, 0, ONE, idx << 22 | idx << 12);
    /* 0x8258: the root entry, the queue indices */
    j->q[0].side = 0; j->q[0].node = root; j->q[0].fb = 0; j->q[0].fe = M;
    uint32_t qr = 0, qw = 1, fr = 0, fw = M, steps = 0;
    int first = 1;
    for (;;) {
        if (!first && qw == qr) return;
        first = 0;
        const uint32_t nxt = cmod(qr + 1u, QN);
        const int32_t node = i32(j->q[qr].node);
        if (node >= 0) {
            if (++steps > STEPS_MAX) { endless(j, "the BSP tree of the object", ea); return; }
            const uint8_t* nr = G(j, nodes + 6u * (uint32_t)node, 6);
            if (j->fb) return;
            const uint32_t pidx = R16(nr), cpos = R16(nr + 2), cneg = R16(nr + 4);
            const uint8_t* pp = G(j, planes + 16u * pidx, 16);
            if (j->fb) return;
            const u128 tp = plane_xform(LQ(pp), MP);
            const u128 a = FM(tp, bmin), b = FM(tp, bmax);
            const u128 g = FCGT(a, b);
            const u128 hi = vsel(b, a, g), lo = vsel(a, b, g);
            const uint32_t smin = fa1(fa1(lo._u32[0], lo._u32[1]), lo._u32[2]), smax = fa1(fa1(hi._u32[0], hi._u32[1]), hi._u32[2]);
            const uint32_t dmin = fs1(smin, tp._u32[3]), dmax = fs1(smax, tp._u32[3]);
            if (!gt1(0, dmin)) { j->q[qr].side = 0; j->q[qr].node = (uint32_t)i16(cneg); continue; }
            if (!gt1(dmax, 0)) { j->q[qr].side = 1; j->q[qr].node = (uint32_t)i16(cpos); continue; }
            /* 0x86C8: split the fragments of the entry at the plane */
            pl_n = j->pl_n;
            if (i32(pl_n + 1u) > PLN) { j->fb |= FB_PLANES; return; }
            j->pl_n = pl_n + 1u; j->pl_ea[pl_n] = ea; j->pl_idx[pl_n] = (uint16_t)pidx;
            j->tp[j->tp_n++] = tp;
            idx = pl_n & 1023u;
            uint32_t k = j->q[qr].fb;
            uint32_t wi = fw;
            if (k != j->q[qr].fe) {
                for (;;) {
                    const u128 fq = j->frag[k];
                    const u128 p0 = segpt(j, fq._u32[0], 0), p1 = segpt(j, fq._u32[0], 1);
                    const u128 d = FS(p1, p0);
                    const u128 A = FMA(d, SPL(fq._u32[2]), p0), Bp = FMA(d, SPL(fq._u32[1]), p0);
                    const u128 ma = FM(tp, A), mb = FM(tp, Bp);
                    const uint32_t d1 = fs1(fa1(fa1(ma._u32[0], ma._u32[1]), ma._u32[2]), tp._u32[3]);
                    const uint32_t d0 = fs1(fa1(fa1(mb._u32[0], mb._u32[1]), mb._u32[2]), tp._u32[3]);
                    const uint32_t w1 = cmod(wi + 1u, FN);
                    if (fr == w1) { j->fb |= FB_RING; return; }
                    const int pos0 = gt1(d0, 0), pos1 = gt1(d1, 0);
                    if (!pos0 && !pos1) {
                        u128 q = j->frag[k]; q._u32[3] |= 0x800u; j->frag[wi] = q; wi = w1;
                    } else if (!gt1(0, d0) && !gt1(0, d1)) {
                        u128 q = j->frag[k]; q._u32[3] &= ~0x800u; j->frag[wi] = q; wi = w1;
                    } else {
                        const uint32_t w2 = cmod(w1 + 1u, FN);
                        const uint32_t dd = fs1(d0, d1);
                        const uint32_t yy = vrcp(SPL(dd))._u32[0];
                        const uint32_t rc = fma1(fnms1(yy, dd, ONE), yy, yy);
                        const uint32_t tm = fma1(fs1(fq._u32[2], fq._u32[1]), fm1(rc, d0), fq._u32[1]);
                        if (fr == w2) { j->fb |= FB_RING; return; }
                        const uint32_t f0 = pos0 ? 0u : 1u;
                        u128 q = j->frag[k]; q._u32[2] = tm;
                        q._u32[3] = (q._u32[3] & ~0x003FF800u) | idx << 12 | f0 << 11;
                        j->frag[wi] = q;
                        q = j->frag[k]; q._u32[1] = tm;
                        q._u32[3] = (q._u32[3] & ~0xFFC00800u) | idx << 22 | (f0 ^ 1u) << 11;
                        j->frag[w1] = q;
                        wi = w2;
                    }
                    k = cmod(k + 1u, FN);
                    if (k == j->q[qr].fe) break;
                }
            }
            const uint32_t mid = compact5210(j, fw, wi);
            if (fw != mid) {
                const uint32_t e2 = qw;
                j->q[e2].side = 1; qw = cmod(qw + 1u, QN);
                j->q[e2].node = (uint32_t)i16(cpos); j->q[e2].fb = fw; j->q[e2].fe = mid;
            }
            if (wi != mid) {
                const uint32_t e2 = qw;
                j->q[e2].side = 0; qw = cmod(qw + 1u, QN);
                j->q[e2].node = (uint32_t)i16(cneg); j->q[e2].fb = mid; j->q[e2].fe = wi;
            }
            fw = wi;
            fr = j->q[qr].fe;
            qr = nxt;
        } else {
            /* 0x85D8: leaf */
            if (j->q[qr].side == 0) { fr = j->q[qr].fe; qr = nxt; continue; }
            uint32_t e = j->q[qr].fe, k = j->q[qr].fb;
            if (e != k) {
                uint32_t n = j->nh;
                if (i32(n) > HN - 1) { j->fb |= FB_HITS; return; }
                for (;;) {
                    j->hit[n] = j->frag[k];
                    n = n + 1u; j->nh = n;
                    k = cmod(k + 1u, FN);
                    e = j->q[qr].fe;
                    if (k == e) break;
                    if (i32(n) > HN - 1) { j->fb |= FB_HITS; return; }
                }
            }
            fr = e; qr = nxt;
        }
    }
}

/* 0x7470: the objects' hits, sorted and merged; the number of groups */
static uint32_t core7470(J* j, uint32_t N)
{
    const uint32_t FL = R32(j->H + 0x40);
    j->pl_n = 0; j->tp_n = 0; j->nh = 0;
    for (uint32_t i = 0; i < N; i++) {
        const uint32_t ea = j->cand[i];
        const uint8_t* rec = GA(j, ea, 32);
        if (j->fb) return 0;
        const uint8_t* C = GA(j, R32(rec), 80);
        const uint8_t* T = GA(j, R32(rec + 12), 64);
        if (j->fb) return 0;
        const int32_t root = i16(R16(C + 0x38));
        if (root < 0) { j->fb |= FB_SHAPE; j->bad_ea = ea; return 0; }   /* a box / sphere shape: 0x7470's other paths */
        instance(j, ea, C, T, (uint32_t)root);
        if (j->fb || j->endless) return 0;
    }
    /* 0x7B3C: sort the hits, merge them per segment */
    qsort55C0(j->hit, j->nh, 1);
    const int32_t n = i32(j->nh);
    uint32_t groups = 0; int prev = -1;
    for (int32_t k = 0; n > k; k++) {
        u128* cur = &j->hit[k];
        if (prev < 0) { groups++; prev = k; continue; }
        u128* pv = &j->hit[prev];
        if (pv->_u32[0] != cur->_u32[0] || gt1(cur->_u32[1], pv->_u32[2])) { groups++; prev = k; continue; }
        int same = 1;
        if (FL & 2u) {
            const uint32_t ex = (pv->_u32[3] >> 12) & 0x3FFu, en = cur->_u32[3] >> 22;
            same = j->pl_ea[ex] == j->pl_ea[en];
        }
        if (!same) { groups++; prev = k; continue; }
        cur->_u32[0] = 0;
        if (gt1(cur->_u32[2], pv->_u32[2])) {
            pv->_u32[2] = cur->_u32[2];
            pv->_u32[3] = (pv->_u32[3] & ~0x003FF000u) | (((cur->_u32[3] >> 12) & 0x3FFu) << 12);
        }
    }
    return groups;
}

/* 0x5FE0: one hit record (48 bytes): the point, the plane, t / object / plane index */
static void hitrec(J* j, uint8_t* d, uint32_t seg, uint32_t t, uint32_t pidx)
{
    const u128 p0 = segpt(j, seg, 0), p1 = segpt(j, seg, 1);
    SQ(d, FMA(FS(p1, p0), SPL(t), p0));
    SQ(d + 16, j->tp[pidx]);
    P32(d + 32, t); P32(d + 36, j->pl_ea[pidx]); P32(d + 40, (uint32_t)j->pl_idx[pidx] << 16); P32(d + 44, 0);
}

/* ======================================================================================================== */
/* the module                                                                                              */
/* ======================================================================================================== */
static J20_TLS J* t_j;

static int body220(J* j, wws_njob* nj, unsigned csr);
static int run220(wws_njob* nj)
{
    /* the SPU threads' float mode for the lean ops: RZ + FTZ + DAZ when the runtime runs SPU code that way */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    if (!t_j) t_j = (J*)malloc(sizeof(J));
    const int r = t_j ? body220(t_j, nj, csr) : (nj->fallback = FB_MEM, 0);
    _mm_setcsr(csr);
    return r;
}
static int body220(J* j, wws_njob* nj, unsigned csr)
{
    (void)csr;
    j->nj = nj; j->fb = 0; j->bad_ea = j->bad_size = 0; j->endless = 0;
    /* the inputs: set 1's list (query header 0x90, the segments, the filter program) */
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 24 || (b->size & 7u) || b->size > 256) { nj->fallback = FB_LIST; return 0; }
    const uint8_t* l = nj->read(nj, b->ea, b->size);
    if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    const uint32_t s0 = R32(l) & 0x7FFFu, e0 = R32(l + 4), s1 = R32(l + 8) & 0x7FFFu, e1 = R32(l + 12);
    const uint32_t s2 = R32(l + 16) & 0x7FFFu, e2 = R32(l + 20);
    if (s0 != 0x90u || ((e0 | e1 | e2) & 15u) || !s1 || (s1 & 15u)) { nj->fallback = FB_LIST; return 0; }
    j->H = nj->read(nj, e0, 0x90); j->SEG = nj->read(nj, e1, s1);
    j->PROG = s2 ? nj->read(nj, e2, s2) : NULL; j->prog_avail = s2;
    if (!j->H || !j->SEG || (s2 && !j->PROG)) { nj->fallback = FB_EA; nj->bad_ea = !j->H ? e0 : !j->SEG ? e1 : e2; return 0; }
    const uint8_t* H = j->H;
    j->nseg = R32(H + 0x70);
    if (i32(j->nseg) < 0 || j->nseg > 4 || 32u * j->nseg != s1) { nj->fallback = FB_LIST; return 0; }
    const uint32_t st_ea = R32(H + 0x80);
    if (st_ea & 15u) { nj->fallback = FB_LIST; return 0; }

    /* 1. 0x6088: the segments' box through the query's matrix */
    {
        u128 mn = SPL(0x7FFFFFFFu), mx = SPL(M32);
        const u128 Q0 = LQ(H), Q1 = LQ(H + 16), Q2 = LQ(H + 32), Q3 = LQ(H + 48);
        for (uint32_t k = 0; k < 2u * j->nseg; k++) {
            const u128 p = vsel(LQ(j->SEG + 16u * k), SPL1, LANE3);
            const u128 v = FA(FMA(Q2, splat(p, 2), FMA(Q1, splat(p, 1), FM(Q0, splat(p, 0)))), Q3);
            mn = vsel(v, mn, FCGT(v, mn));
            mx = vsel(mx, v, FCGT(v, mx));
        }
        j->qmin = mn; j->qmax = mx;
    }
    /* 2.-3. the walk and the filter */
    const int32_t N = walk(j);
    /* 4. 0x8B48: the BSP clips, the output */
    uint8_t status[16] __attribute__((aligned(16)));
    memset(status, 0, sizeof status);
    uint32_t G = 0;
    if (!j->fb && N >= 0) G = core7470(j, (uint32_t)N);
    if (j->fb) { nj->fallback = j->fb; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }

    if (N < 0) { status[4] = 1; nj->put(nj, st_ea, status, 16, NULL); return 1; }
    P32(status, G);
    if (i32(G) <= 0) {
        if (G) status[4] = 1;
        nj->put(nj, st_ea, status, 16, NULL);
        return 1;
    }
    /* the room in the job's 32 KB output buffer (status 16, the table, the hits, the PUT list), then the query
     * buffer's cursor: the SPU job adds its bytes even when the room check fails */
    const uint32_t tsz = (j->nseg * 4u + 15u) & ~15u, hsz = G * 96u, lsz = (((hsz >> 14) << 3) + 23u) & ~15u;
    uint32_t cur = 16; int fail = 0;
    if (cur + tsz > 0x8000u) fail = 1; else cur += tsz;
    const uint32_t hoff = cur;
    if (cur + hsz > 0x8000u) fail = 1; else cur += hsz;
    if (cur + lsz > 0x8000u) fail = 1;
    const uint32_t old = nj->atomic_add(nj, R32(H + 0x78), tsz + hsz);
    if (fail || old + tsz + hsz > R32(H + 0x7C) || !old) {
        status[4] = 1;
        nj->put(nj, st_ea, status, 16, NULL);
        return 1;
    }
    P32(status + 8, old); P32(status + 12, old + tsz);
    uint8_t* tab = j->out; uint8_t* hits = j->out + hoff;
    memset(tab, 0, tsz);
    uint32_t off = 0; int prev = -1;
    for (uint32_t k = 0; i32(j->nh) > i32(k); k++) {
        const u128 e = j->hit[k];
        if (!e._u32[0]) continue;
        hitrec(j, hits + off, e._u32[0], e._u32[1], e._u32[3] >> 22);
        hitrec(j, hits + off + 48, e._u32[0], e._u32[2], (e._u32[3] >> 12) & 0x3FFu);
        const uint32_t hea = old + tsz + off;
        if (prev >= 0 && j->hit[prev]._u32[0] == e._u32[0]) P32(hits + off - 4, hea);   /* the previous group's link */
        else P32(tab + 4u * ((e._u32[0] - SEGB) >> 5), hea);
        prev = (int)k; off += 96;
    }
    nj->put(nj, old, tab, tsz, NULL);
    for (uint32_t o = 0; o < hsz; o += 16384u)
        nj->put(nj, old + tsz + o, hits + o, hsz - o > 16384u ? 16384u : hsz - o, NULL);
    nj->put(nj, st_ea, status, 16, NULL);
    return 1;
}

const wws_nmod wws_nmod_220 = { 220, "segment queries", run220, NULL, s_reasons, 0x2u };
