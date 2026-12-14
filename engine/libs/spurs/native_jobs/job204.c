/* job204.c -- job module 204 (jobmod_3af9ed8fe0d4_e14ff0), the render-list builder, as a PC function.
 *
 * One job per (render pass, material bucket): it walks the pass's queue records, takes this job's share of each
 * bucket's item range, and for every visible object emits the GPU commands of its draw (texture units, material
 * constants, object matrices, per-object constants, vertex streams, the indexed draw) into 4 KB command blocks it
 * links into the frame's ring; a 32-byte record (first block, bytes, draws, triangles, ...) goes back to the PPU.
 *
 * natives/spu/job204_native_win.c is the same job as a rewrite of the SPU job's main (LS 0x12C60): it still ran
 * inside the SPU job (the wrapper's buffers staged in an emulated local store, its tags, the record left in LS for
 * the wrapper's PUT). This file is the whole job on the runner (wws_njob.h, Track B2): the inputs read straight
 * from guest memory where the descriptor names them, the ring slots taken with one lock-line add each, the blocks
 * and the record written with the MFC's PUT rules. No SPU context, no local store, no DMA, no channels. The
 * command logic is job204_native_win.c's (Thiago's ec5f model, MIT; see that file's header and licence), unchanged
 * but for where it reads and writes; that file stays as the fallback inside the SPU job (a job this one declines
 * runs lifted, and there its main is still the rewrite, with its m2 path for the job types modelled nowhere).
 *
 * Inputs: the descriptor's one list load of three elements, IN (0x380 bytes: the pass's queue/ring words, view
 * matrices, texture descriptors), IN1 (0x180: the material bucket's layout, slots, ops), IN2 (0x10: N jobs, this
 * job's part). The RunJob parameters' first word is the EA of the 32-byte record.
 * Outputs, in the job's order: for each block an atomic add of 4096 on the ring cursor (IN+8), then each block's
 * 4096-byte PUT, then the record's PUT.
 * Floats: the SPU's single precision through the runtime's lean helpers (runtime/spu/spu_helpers.h: one packed op
 * under the SPU threads' MXCSR, the exact path for a lane out of range); MXCSR is set for the run as the SPU
 * threads have it and put back after.
 * Not the same bytes: slot 12's constant row has y..w from a stale stack quad in the SPU job (what the job's own
 * callee left there, or the local store before it); those 12 bytes are marked don't-care to the checks (the PS3
 * sent whatever was there, so the vertex program cannot depend on them) and written as 0.
 *
 * PS3_NATIVE_J204=0: off (the SPU job runs; PS3_NATIVE_CULL=0 turns every native job module off). */
/* the SSE4.1 SIMD forms of spu_helpers.h's lean float ops (the engine's own TUs keep the scalar forms; this name
 * only picks the helpers' x86 SIMD branch, as the x86-64-v2 game module has it): runs on every supported CPU */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
/* (native/lists, 2026-12-14) three builds of this file: this one (SSE4.1), job204_avx.c (AVX, no FMA3: Sandy / Ivy Bridge),
 * job204_v3.c (AVX2 + FMA3). The same results bit for bit: only the fused multiply-add's form differs. */
#if defined(J4_TWIN_V3)
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#ifndef __FMA__
#define __FMA__ 1   /* (as job218.c) spu_helpers.h's fused multiply-add: one vfmadd */
#endif
#endif
#elif defined(J4_TWIN_AVX)
#define SPU_XFMA_AVX1 1
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx,sse4.2,popcnt"))), apply_to = function)
#endif
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include "../../../include/ps3emu/ps3_pcr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <immintrin.h>

#if defined(_WIN32)
#define J4_TLS __declspec(thread)
#else
#define J4_TLS __thread
#endif

extern volatile int g_spu_jobrec_mode;

/* the lean SPU float ops (spu_helpers.h; = the reference forms where the build has no SIMD forms) */
#define spu_fa   spu_fa_lean
#define spu_fs   spu_fs_lean
#define spu_fm   spu_fm_lean
#define spu_fma  spu_fma_lean
#define spu_fms  spu_fms_lean
#define spu_fnms spu_fnms_lean

#define F1 0x3F800000u
#define J204_HDR_MAX 4096u   /* batch headers a job takes (the SPU job: 100) */

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint16_t R16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline int16_t S16(const uint8_t* p) { return (int16_t)R16(p); }
static inline void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline u128 V4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
static inline u128 LQ(const uint8_t* p) { return V4(R32(p), R32(p + 4), R32(p + 8), R32(p + 12)); }
static inline u128 SPL(u128 v, int i) { return V4(v._u32[i], v._u32[i], v._u32[i], v._u32[i]); }
static inline u128 SPLW(uint32_t x) { return V4(x, x, x, x); }

/* Fallback reasons (job204_native_win.c's bits, the same values; EA = an input not readable, LIST = the
 * descriptor is not the three-element input list, RING = the ring cursor not readable / a limit under a block) */
enum { FB_SRGB = 1, FB_CONST = 2, FB_OP11B = 4, FB_OP4 = 8, FB_OP = 16, FB_KIND2 = 32, FB_KIND10 = 64,
       FB_KIND11 = 128, FB_SIDE = 256, FB_IN1_9 = 512, FB_FPUPLOAD = 1024, FB_OP5 = 2048,
       FB_TYPE = 4096, FB_EA = 8192, FB_MEM = 16384, FB_STALE = 32768, FB_LIST = 65536, FB_RING = 131072 };
static const char* const s_reasons[] = { "SRGB", "CONST", "OP11B", "OP4", "OP", "KIND2", "KIND10", "KIND11", "SIDE",
                                         "IN1_9", "FPUPLOAD", "OP5", "TYPE", "EA", "MEM", "STALE", "LIST", "RING", NULL };

typedef struct {
    uint32_t ea, used;
    uint8_t any_dc;
    uint8_t data[4096];
    uint8_t dc[4096];          /* bytes the checks skip (any_dc: filled) */
} Block;

/* the native list being made (ps3_pcr.h ops) and the state the job leaves behind */
typedef struct {
    uint32_t* ops; uint32_t nops, cap;
    uint32_t regv[2048]; uint16_t regi[2048]; uint8_t regt[2048]; uint32_t nreg;
    uint32_t cv[512][4]; uint16_t ci[512]; uint8_t ct[512]; uint32_t nc;
    uint32_t regs_at;
    uint32_t (*loc)[3]; uint32_t nloc, loccap;     /* each draw's index offset, format, count (the prep thread's) */
} PcrConv;
#define J4_OBJ_WORDS 4096u   /* room kept before each object: 14 textures, 17 constants, 20 ops, the matrices, the streams */

typedef struct {
    /* reset for every job */
    wws_njob* nj;
    PcrConv* pc;         /* (native/lists) not NULL: the emitters write ops, no PS3 words (PS3_PC_J204 bit 2) */
    const uint8_t* vb;   /* (native/lists) guest address 0 in host memory when the job reads the game's memory itself, else NULL */
    uint32_t edge_ok, nes, nem, ectr, eq8;   /* (native/lists) types 1 / 3: see "the Edge draws" */
    uint32_t bail;       /* a word the list form has no place for: the job again as PS3 blocks */
    uint32_t nitems, nrange, nq;
    uint64_t pt1, pts;   /* PS3_J204_PROF: the draw loop's start; cycles in the list submit */
    const uint8_t *IN, *IN1, *IN2;
    uint32_t fallback;
    uint32_t bad_ea, bad_size;
    uint32_t matsz;
    uint32_t rec[8];
    /* command buffer */
    uint32_t cursor, has_block, ring_ea, delta, limit, done, nblocks;
    uint8_t* cb;
    /* job scratch (the SPU job's LS 0x27000) */
    u128 prevM[4], op5cache, tex[16], box[2];
    uint8_t texon[16], need_mat;
    uint32_t vfmt, streams[3], stencil, tex194;
    /* kept */
    Block* blocks; uint32_t cap;
    struct EdgeSeg* es; uint32_t escap; struct EdgeMat* em; uint32_t emcap;
    uint32_t qrb[J204_HDR_MAX], qre[J204_HDR_MAX];   /* the selected item ranges, one per batch header (not reset) */
    uint8_t spill[4096];
} J;

/* ---------------- guest memory ---------------- */
extern uint8_t g_vm_page_bitmap[65536 / 8];
static inline int pg_ok(uint32_t ea) { return (__atomic_load_n(&g_vm_page_bitmap[ea >> 19], __ATOMIC_RELAXED) >> ((ea >> 16) & 7)) & 1; }
static const uint8_t* G_slow(J* j, uint32_t ea, uint32_t size);
static inline const uint8_t* G(J* j, uint32_t ea, uint32_t size)
{
    /* both ends on pages known to be there: no call (anything longer than a page goes the long way) */
    if (j->vb && size - 1u < 0x10000u && ea >= 0x10000u && ea + size > ea && pg_ok(ea) && pg_ok(ea + size - 1u)) return j->vb + ea;
    return G_slow(j, ea, size);
}
static __attribute__((noinline)) const uint8_t* G_slow(J* j, uint32_t ea, uint32_t size)
{
    static const uint8_t zero[0x10000];     /* covers every read but a range's items, checked at the call */
    const uint8_t* p = size ? j->nj->read(j->nj, ea, size) : zero;
    if (__builtin_expect(!p, 0)) {
        if (!(j->fallback & FB_EA)) { j->bad_ea = ea; j->bad_size = size; }
        j->fallback |= FB_EA; return zero;
    }
    return p;
}

/* ---------------- command buffer ---------------- */
static void W(J* j, uint32_t v) { P32(j->cb + j->cursor, v); j->cursor += 4; }
static void next_block(J* j)
{
    if (j->has_block && j->nblocks) j->blocks[j->nblocks - 1].used = j->cursor;
    j->done += 4096; j->cursor = 0; j->has_block = 1;
    if (j->nblocks == j->cap) {
        uint32_t nc = j->cap ? 2 * j->cap : 16;
        Block* nb = (Block*)realloc(j->blocks, nc * sizeof *nb);
        if (!nb) { j->fallback |= FB_MEM; j->cb = j->spill; return; }
        j->blocks = nb; j->cap = nc;
    }
    Block* b = &j->blocks[j->nblocks++];
    b->any_dc = 0;
    j->cb = b->data;
}
/* the next `n` words written are don't-care to the checks (a stale local-store quad's lanes on the SPU) */
static void W_dc(J* j, uint32_t v)
{
    if (j->cb != j->spill && j->nblocks) {
        Block* b = &j->blocks[j->nblocks - 1];
        if (!b->any_dc) { memset(b->dc, 0, sizeof b->dc); b->any_dc = 1; }
        memset(b->dc + j->cursor, 1, 4);
    }
    W(j, v);
}
/* (native/lists) the Edge draws of pass types 1 and 3 (0x69B0): per segment a run of stream registers, a hole in the
 * commands that Edge's job 223 fills with the draw, and a 32-byte work record in the pass's Edge queue. Kept here until
 * the job's blocks have their ring addresses. */
typedef struct EdgeSeg { uint32_t blk, off, bytes; int32_t mat; uint8_t q[32]; } EdgeSeg;
typedef struct EdgeMat { uint32_t ea; uint8_t m[48]; } EdgeMat;
/* a hole's words: each 128-byte line of it starts with a JUMP to itself (the GPU waits there until it is filled) */
static void edge_holes(J* j)
{
    for (uint32_t i = 0; i < j->nes; i++) {
        EdgeSeg* e = &j->es[i];
        Block* b = &j->blocks[e->blk];
        const uint32_t ea = b->ea + e->off, end = ea + e->bytes;
        for (uint32_t a = ea; a < end; a = (a + 128u) & ~127u) P32(b->data + (a - b->ea), 0x20000000u | (a + j->delta));
        P32(e->q, ea);
    }
}
/* The ring slots, as the job's allocations would return them one by one (clamped to the limit), the links, the
 * PUTs. Block k ends in a JUMP to block k+1, or in zeros when k+1 follows it in memory. */
static void publish(J* j)
{
    wws_njob* nj = j->nj;
    const uint32_t n = j->nblocks;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t off = nj->atomic_add(nj, j->ring_ea, 4096);
        if (off + 4096 > j->limit) off = j->limit - 4096;
        j->blocks[k].ea = off;
    }
    if (j->nes) edge_holes(j);
    for (uint32_t k = 0; k < n; k++) {
        Block* b = &j->blocks[k];
        uint32_t size = b->used;
        if (k + 1 < n) {
            if (j->blocks[k + 1].ea == b->ea + 4096) { memset(b->data + b->used, 0, 4096 - b->used); size = 4096; }
            else { P32(b->data + b->used, 0x20000000u | (j->blocks[k + 1].ea + j->delta)); size = b->used + 4; }
        }
        if (size < 4096) memset(b->data + size, 0, 4096 - size);
        if (b->any_dc && size > b->used) memset(b->dc + b->used, 0, 4096 - b->used);
        /* past a block's last word (its RETURN or JUMP) the SPU job PUTs whatever its local-store staging buffer
         * held (an earlier block's words): the GPU never reads there, so the checks skip those bytes (0 here) */
        if (size < 4096) {
            if (!b->any_dc) { memset(b->dc, 0, size); b->any_dc = 1; }
            memset(b->dc + size, 1, 4096 - size);
        }
        nj->put(nj, b->ea, b->data, 4096, b->any_dc ? b->dc : NULL);
    }
    j->rec[0] = j->blocks[0].ea;
}
/* ---- (native/lists) the emitters' native form ---- */
static inline void d_close(PcrConv* c)
{
    if (c->regs_at == ~0u) return;
    c->ops[c->regs_at - 1] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * c->ops[c->regs_at]);
    c->regs_at = ~0u;
}
static inline void d_track(PcrConv* c, uint32_t reg, uint32_t v)
{
    const uint32_t i = (reg >> 2) & 2047u;
    if (!c->regt[i]) { c->regt[i] = 1; c->regi[c->nreg++] = (uint16_t)i; }
    c->regv[i] = v;
}
static inline void d_reg(PcrConv* c, uint32_t reg, uint32_t v)
{
    if (c->regs_at == ~0u) { c->regs_at = c->nops + 1; c->ops[c->nops + 1] = 0; c->nops += 2; }
    c->ops[c->nops] = reg; c->ops[c->nops + 1] = v; c->nops += 2;
    c->ops[c->regs_at]++;
    d_track(c, reg, v);
}
/* a constant burst: the caller fills the returned 4 * nvec words, then d_const_end */
static inline uint32_t* d_const(J* j, uint32_t slot, uint32_t nvec)
{
    PcrConv* c = j->pc;
    static J4_TLS uint32_t spill[64];
    if (slot + nvec > 512u) { j->bail = 1; return spill; }
    d_close(c);
    uint32_t* o = c->ops + c->nops;
    o[0] = ((uint32_t)PCR_OP_CONST << 24) | (2 + 4 * nvec); o[1] = slot; o[2] = nvec;
    c->nops += 3 + 4 * nvec;
    return o + 3;
}
static inline void d_const_end(PcrConv* c, uint32_t slot, uint32_t nvec, const uint32_t* w)
{
    for (uint32_t v = 0; v < nvec && slot + v < 512u; v++) {
        const uint32_t s = slot + v;
        if (!c->ct[s]) { c->ct[s] = 1; c->ci[c->nc++] = (uint16_t)s; }
        memcpy(c->cv[s], w + 4 * v, 16);
    }
}
static int d_room(PcrConv* c)
{
    if (c->nops + J4_OBJ_WORDS > c->cap) {
        const uint32_t nc = c->cap ? 2 * c->cap : 32768u;
        uint32_t* n = (uint32_t*)realloc(c->ops, (size_t)nc * 4u);
        if (!n) return 0;
        c->ops = n; c->cap = nc;
    }
    if (c->nloc + 1u > c->loccap) {
        const uint32_t nc = c->loccap ? 2 * c->loccap : 1024u;
        uint32_t (*n)[3] = (uint32_t (*)[3])realloc(c->loc, (size_t)nc * sizeof *n);
        if (!n) return 0;
        c->loc = n; c->loccap = nc;
    }
    return 1;
}
static void d_begin(PcrConv* c)
{
    for (uint32_t q = 0; q < c->nreg; q++) c->regt[c->regi[q]] = 0;
    for (uint32_t q = 0; q < c->nc; q++) c->ct[c->ci[q]] = 0;
    c->nops = 0; c->nreg = 0; c->nc = 0; c->regs_at = ~0u; c->nloc = 0;
}

/* every emitter's room check: cursor + bytes > end (end = base + 4092; 0 before the first block) */
static inline void room(J* j, uint32_t bytes)
{
    if (j->pc) return;
    if (j->has_block ? j->cursor + bytes > 4092 : bytes > 0) next_block(j);
}

#define IN  (j->IN)
#define IN1 (j->IN1)
#define IN2 (j->IN2)
#define SLOT(kind) S16(IN1 + 0x110 + 2 * (kind))

/* one method, n words (incrementing) */
static inline void M1(J* j, uint32_t m, uint32_t v)
{
    if (j->pc) { d_reg(j->pc, m, v); return; }
    W(j, 0x00040000u | m); W(j, v);
}
static inline void MN(J* j, uint32_t m, uint32_t n, const uint32_t* v)
{
    if (j->pc) { for (uint32_t i = 0; i < n; i++) d_reg(j->pc, m + 4 * i, v[i]); return; }
    W(j, (n << 18) | m); for (uint32_t i = 0; i < n; i++) W(j, v[i]);
}

static void emit_vec(J* j, int slot, const uint32_t* w, int nvec)   /* 0x1EFC burst */
{
    if (j->pc) {
        uint32_t* o = d_const(j, (uint32_t)slot, (uint32_t)nvec);
        memcpy(o, w, 16u * (uint32_t)nvec);
        d_const_end(j->pc, (uint32_t)slot, (uint32_t)nvec, w);
        return;
    }
    room(j, 8 + 16 * nvec);
    W(j, ((1 + 4 * nvec) << 18) | 0x1EFC); W(j, (uint32_t)slot);
    for (int i = 0; i < 4 * nvec; i++) W(j, w[i]);
}
static void emit_v(J* j, int slot, u128 v)
{
    uint32_t w[4] = { v._u32[0], v._u32[1], v._u32[2], v._u32[3] };
    emit_vec(j, slot, w, 1);
}
/* Is [p, p+n) inside the material the job fetched? Past it the SPU reads stale local store: decline. */
static inline int inmat(J* j, const uint8_t* mat, const uint8_t* p, uint32_t n)
{
    if (p >= mat && (uint64_t)(p - mat) + n <= j->matsz) return 1;
    j->fallback |= FB_STALE;
    return 0;
}

/* 0x143F0: textures */
static void f_143F0(J* j, const uint8_t* mat)
{
    const uint8_t* D = IN1 + 0x1C;
    uint32_t n = R32(D + 0x38);
    if (n > 14) n = 14;
    for (uint32_t i = 0; i < n; i++) {
        int unit = S16(D + 4 * i) & 15; uint16_t ti = R16(D + 4 * i + 2);
        const uint8_t* t = mat + 8 + 44 * (uint32_t)ti;
        if (!inmat(j, mat, t, 36)) return;
        uint32_t w0 = R32(t), w4 = R32(t + 4), w8 = R32(t + 8), w12 = R32(t + 12), w16 = R32(t + 16),
                 w20 = R32(t + 20), w24 = R32(t + 24), w28 = R32(t + 28), w32 = R32(t + 32);
        u128* c = &j->tex[unit];
        if (c->_u32[0] == w0 && c->_u32[1] == w8 && c->_u32[2] == w12 && c->_u32[3] == w20) continue;
        *c = V4(w0, w8, w12, w20);
        if (!j->texon[unit]) { room(j, 8); M1(j, 0x0B00 + 4 * unit, 0x2DC4); j->texon[unit] = 1; }
        room(j, 40);
        { const uint32_t tw[7] = { w0, w4, w8, w12, w16, w20, w24 }; MN(j, 0x1A00 + 0x20 * unit, 7, tw); }
        M1(j, 0x1840 + 4 * unit, w32);
        if ((w8 & 15) == 4 || ((w8 >> 8) & 15) == 4 || ((w8 >> 16) & 15) == 4) {
            room(j, 8); M1(j, 0x1A1C + 0x20 * unit, w28);
        }
    }
}

/* 0x15E78: material constants */
static void f_15E78(J* j, const uint8_t* mat, const uint8_t* old)
{
    uint32_t n = R32(IN1 + 0x9C), ntex = R32(IN1 + 0xB4);
    if (n > 17) n = 17;
    if (ntex > 16) { j->fallback |= FB_STALE; return; }
    const uint8_t* nb = mat + 8 + 44 * ntex; const uint8_t* ob = old ? old + 8 + 44 * ntex : 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = R32(IN1 + 0x58 + 4 * i); int slot = (int16_t)(e >> 16);
        uint32_t type = (e >> 10) & 31, off = e & 1023;
        const uint8_t* np = nb + 4 * off; const uint8_t* op = ob ? ob + 4 * off : 0;
        if (type > 11) continue;
        uint8_t nt[16], ot[16]; uint32_t in_w = 4;     /* words of the constant inside the material */
        if (type <= 3 && np >= mat && (uint64_t)(np - mat) + 16u > j->matsz) {
            /* (native/lists) a 1..3-word constant at the very end: the SPU job takes four words all the same, the ones
             * past the end out of stale local store, which no shader reads (it is compared by its own words only) */
            in_w = (uint64_t)(np - mat) < j->matsz ? (uint32_t)((j->matsz - (uint32_t)(np - mat)) >> 2) : 0u;
            if (in_w < type + 1u) { j->fallback |= FB_STALE; return; }
            memset(nt, 0, 16); memcpy(nt, np, 4u * in_w); np = nt;
            if (op) { memset(ot, 0, 16); memcpy(ot, op, 4u * in_w); op = ot; }
        } else if (!inmat(j, mat, np, 16)) return;
        if (type <= 3) {                                /* skipped when words 0..type are unchanged */
            if (op) { u128 m = spu_fceq(LQ(np), LQ(op)); uint32_t same = ~0u;
                for (uint32_t q = 0; q <= type; q++) same &= m._u32[q];
                if (same) continue; }
            if ((type == 0 || type == 2) && (e & 0x8000)) { j->fallback |= FB_SRGB; continue; }
            uint32_t w[4] = { R32(np), R32(np + 4), R32(np + 8), R32(np + 12) };
            if (in_w < 4u && !j->pc) {
                room(j, 24);
                W(j, (5u << 18) | 0x1EFC); W(j, (uint32_t)slot);
                for (uint32_t q = 0; q < 4; q++) if (q < in_w) W(j, w[q]); else W_dc(j, 0);
            } else emit_vec(j, slot, w, 1);
        } else if (type == 4) {
            if (op) { u128 m = spu_fceq(LQ(np), LQ(op));
                if (m._u32[0] && m._u32[1] && m._u32[2] && m._u32[3]) continue; }
            uint32_t w[8] = { R32(np), R32(np + 4), 0, F1, R32(np + 8), R32(np + 12), 0, F1 };
            emit_vec(j, slot, w, 2);
        } else j->fallback |= FB_CONST;
    }
}

/* Scalar float helpers for ops 0 and 12, lane 0 of splats. dv: n/d with frest/fi and one Newton step. */
static inline u128 dv(u128 n, u128 d)
{
    u128 e = spu_fi(d, spu_frest(d)), q = spu_fm(n, e);
    return spu_fma(spu_fnms(q, d, n), e, q);
}
static inline int GT(u128 a, u128 b) { return spu_fcgt(a, b)._u32[0] != 0; }
static inline u128 IFL(u128 v, int i) { return spu_csflt(SPLW(spu_cflts(v, 173)._u32[0] + (uint32_t)i), 155); }
/* 0x47E8: one animation axis, a hold/loop timeline of a frames, b rate, c, d length */
static u128 f_47E8(u128 a, u128 b, u128 c, u128 d)
{
    const int run = !(GT(SPLW(0x41F00000u), d) || GT(SPLW(0), b));     /* d >= 30 and b >= 0 */
    u128 s = spu_fa(run ? SPLW(0) : dv(c, d), b), q = dv(a, s);
    const int small = spu_fcmgt(SPLW(0x4B000000u), q)._u32[0] != 0;
    u128 t = small ? IFL(q, 0) : q, t1 = small ? IFL(q, -1) : q;
    u128 f = GT(t, q) ? t1 : t;
    u128 hi = spu_fm(f, c), lo = run ? SPLW(0) : spu_fm(d, spu_fma(b, spu_fs(SPLW(0xBF800000u), f), a));
    return GT(hi, lo) ? hi : lo;
}
/* 0x48C8: both axes of a two-phase timeline */
static void f_48C8(u128 a, u128 b, u128 c, u128 d, u128 e, u128 f, u128 g, u128* A, u128* B)
{
    u128 p = spu_fa(dv(c, d), b), r = spu_fa(dv(f, g), e), per = spu_fa(p, r);
    u128 n = IFL(dv(a, per), 0), n1 = IFL(dv(a, per), 1);
    u128 pn = spu_fm(per, n);
    const int late = GT(spu_fa(p, pn), a), early = GT(spu_fm(per, n1), a);
    *A = (late || !early) ? f_47E8(spu_fnms(r, n, a), b, c, d) : spu_fm(c, n1);
    *B = (!GT(pn, a) && late) ? spu_fm(f, n) : f_47E8(spu_fnms(p, n1, a), e, f, g);
}
/* 7C18 op 0 (0x8098, 0x4A60): scrolling UV offset from 6 material floats, E[1], E[2] and the time at IN+0x160 */
static void op0_uv(J* j, const uint8_t* E, const uint8_t* d, uint32_t* ox, uint32_t* oy)
{
    const u128 z = SPLW(0), one = SPLW(F1), sm = SPLW(0x80000000u);
    u128 d0 = SPLW(R32(d)), d1 = SPLW(R32(d + 4)), d3 = SPLW(R32(d + 12)), d4 = SPLW(R32(d + 16)), d5 = SPLW(R32(d + 20));
    const int n0 = GT(z, d0), n1 = GT(z, d1), fl = R32(d + 8) & 1;
    u128 a0 = spu_andc(d0, sm), a1 = spu_andc(d1, sm);
    const uint32_t e1 = E[1];
    u128 s0 = fl ? spu_csflt(SPLW(e1), 147) : z, s1 = fl ? spu_csflt(SPLW((e1 << 4) + (e1 >> 4)), 147) : z;
    u128 tt = E[2] ? SPLW(R32(IN + 0x160)) : z;
    u128 u0 = spu_fceq(a0, z)._u32[0] ? z : dv(spu_fm(s0, spu_fa(d3, dv(one, a0))), d4);
    u128 v0 = spu_fceq(a1, z)._u32[0] ? z : dv(spu_fm(s1, spu_fa(d3, dv(one, a1))), d5);
    u128 u = spu_fa(u0, tt), v = spu_fa(v0, tt), x, y;
    if (spu_fceq(d3, z)._u32[0]) { x = spu_fm(a0, u); y = spu_fm(a1, v); }
    else if (spu_fceq(a0, z)._u32[0]) { x = z; y = f_47E8(v, d3, d5, a1); }
    else if (spu_fceq(a1, z)._u32[0]) { x = f_47E8(u, d3, d4, a0); y = z; }
    else f_48C8(spu_fa(v0, u), d3, d4, a0, d3, d5, a1, &x, &y);
    if (n0) x = spu_xor(x, sm);
    if (n1) y = spu_xor(y, sm);
    *ox = spu_fs(x, IFL(x, 0))._u32[0]; *oy = spu_fs(y, IFL(y, 0))._u32[0];
}
/* 7C18 op 12 (0x9F38): x = rate * time + E[1]/256, less its nearest integer */
static uint32_t op12_phase(J* j, const uint8_t* E, uint32_t rate)
{
    const u128 sm = SPLW(0x80000000u);
    u128 x = spu_fma(SPLW(rate), SPLW(R32(IN + 0x160)), spu_csflt(SPLW(E[1]), 147));
    u128 ax = spu_andc(x, sm), x2 = spu_fa(ax, ax);
    u128 y = spu_fm(x, SPLW(0x3F7FF800u)); y = spu_fma(y, SPLW(0x39002000u), y);
    const int ok = spu_fcmgt(SPLW(0x7F800000u), x)._u32[0] && spu_fcmgt(SPLW(0x49800000u), y)._u32[0];
    u128 ay = spu_andc(y, sm), n = IFL(ay, 0), np = IFL(ay, 1), nm = IFL(ay, -1);
    u128 r = GT(ax, spu_fs(x2, n)) ? nm : n;
    if (!GT(ax, spu_fs(x2, np))) r = np;
    r = spu_or(spu_andc(r, sm), spu_and(y, sm));
    return ok ? spu_fs(x, r)._u32[0] : 0;
}
/* 0x7C18: per-object constants */
static void f_7C18(J* j, const uint8_t* mat, const uint8_t* E, const uint8_t* extra, uint32_t nx)
{
    uint32_t nops = R32(IN1 + 0xC0);
    if (nops > 20) nops = 20;
    if (R32(IN1 + 0xB4) > 16 || R32(IN1 + 0xB8) > 0x100) { j->fallback |= FB_STALE; return; }
    const uint8_t* d = mat + 8 + 44 * R32(IN1 + 0xB4) + 4 * R32(IN1 + 0xB8);
    for (uint32_t i = 0; i < nops; i++) {
        uint32_t op = R32(IN1 + 0xC4 + 4 * i);
        if (op > 14) continue;
        if (op == 0) {
            if (!inmat(j, mat, d, 24)) return;
            const uint8_t* dd = d; d += 24;
            if (R16(IN1 + 0xA4) == 0xFFFF) continue;    /* only -1 skips */
            uint32_t w[4] = { 0, 0, 0, 0 };
            op0_uv(j, E, dd, &w[0], &w[1]);
            emit_vec(j, S16(IN1 + 0xA4), w, 1);
        } else if (op == 12) {
            if (!inmat(j, mat, d, 4)) return;
            const uint32_t rate = R32(d); d += 4;
            if (S16(IN1 + 0xAC) < 0) continue;
            uint32_t w[4] = { op12_phase(j, E, rate), 0, 0, 0 };
            emit_vec(j, S16(IN1 + 0xAC), w, 1);
        } else if (op == 5) {
            if (!inmat(j, mat, d, 8)) return;
            int slot = S16(IN1 + 0xA8); int32_t a = (int32_t)R32(d), b = (int32_t)R32(d + 4); d += 8;
            if (slot < 0) continue;
            int32_t k = E[1], ab = (int32_t)((uint32_t)a * (uint32_t)b);
            if (!ab || !a) { j->fallback |= FB_OP5; continue; }
            int32_t frame = k % ab, row = frame / a, col = frame % a;
            u128 fa = spu_csflt(SPLW((uint32_t)a), 155), fb = spu_csflt(SPLW((uint32_t)b), 155);
            u128 ra = spu_fi(fa, spu_frest(fa)), rb = spu_fi(fb, spu_frest(fb));
            u128 fc = spu_csflt(SPLW((uint32_t)col), 155), fr = spu_csflt(SPLW((uint32_t)row), 155);
            u128 q1 = spu_fm(fc, ra); u128 x = spu_fma(spu_fnms(q1, fa, fc), ra, q1);
            u128 q2 = spu_fm(fr, rb); u128 y = spu_fma(spu_fnms(q2, fb, fr), rb, q2);
            uint32_t w[4] = { x._u32[0], y._u32[0], y._u32[0], y._u32[0] };
            u128 c = j->op5cache;
            if (spu_fceq(SPLW(w[0]), SPLW(c._u32[0]))._u32[0] && spu_fceq(SPLW(w[1]), SPLW(c._u32[1]))._u32[0]) continue;
            j->op5cache = V4(w[0], w[1], w[2], w[3]);
            emit_vec(j, slot, w, 1);
        } else if (op == 11) {
            if (!inmat(j, mat, d, 40)) return;
            int s3 = S16(IN1 + 0xAE), sB0 = S16(IN1 + 0xB0); uint32_t flag = R32(d); const uint8_t* dd = d; d += 40;
            if (s3 < 0 && sB0 < 0) continue;
            uint32_t m[12];
            const uint8_t* src = dd;
            if (flag != 0) {
                uint32_t key = R32(mat); const uint8_t* hit = 0;
                for (uint32_t q = 0; q < nx && extra; q++) {
                    uint32_t k0 = R32(extra + 64 * q);
                    if (k0 == key) { hit = extra + 64 * q; break; }
                    if (k0 == 0xFFFFFFFFu) hit = extra + 64 * q;
                }
                src = hit;
            }
            if (!src) { const uint32_t I[12] = { F1, 0, 0, 0, 0, F1, 0, 0, 0, 0, F1, 0 }; memcpy(m, I, sizeof m); }
            else for (int r = 0; r < 3; r++) {
                for (int c = 0; c < 3; c++) m[4 * r + c] = R32(src + 4 + 12 * r + 4 * c);
                m[4 * r + 3] = 0;
            }
            if (s3 >= 0) emit_vec(j, s3, m, 3);
            if (sB0 >= 0) j->fallback |= FB_OP11B;
        } else if (op == 4 || op == 14) {                 /* 0x9BA0: bind texture idx of IN+0x24C to unit A6 */
            if (!inmat(j, mat, d, 4)) return;
            const uint32_t idx = R32(d); d += 4;
            const int unit = S16(IN1 + 0xA6);
            if (unit < 0 || j->tex194 == idx) continue;   /* scr+0x194, -1 at job start */
            j->tex194 = idx;
            if (idx > 6) { j->fallback |= FB_OP4; return; }   /* past the 7 descriptors in IN */
            const uint8_t* t = IN + 0x24C + 44 * idx;
            uint32_t a = R32(t + 8);
            if (op == 14) a = (a & 0xFF0FFFFFu) | 0x00700000u;
            room(j, 60);
            { const uint32_t tw[8] = { R32(t), R32(t + 4), a, R32(t + 12), R32(t + 16), R32(t + 20), R32(t + 24), R32(t + 28) };
              MN(j, 0x1A00 + 32 * unit, 8, tw); }
            M1(j, 0x1840 + 4 * unit, R32(t + 32)); M1(j, 0x0B00 + 4 * unit, R32(t + 36));
            M1(j, 0x1D00 + 4 * unit, R32(t + 40));
            if (S16(IN1 + 0xAC) >= 0) { uint32_t w[4] = { R32(IN + 0x2FC + 4 * idx) == 1 ? F1 : 0, 0, 0, 0 }; emit_vec(j, S16(IN1 + 0xAC), w, 1); }
        } else j->fallback |= FB_OP;
    }
}

/* ---- (native/lists) the matrices as plain vector code ---------------------------------------------------------------
 * The same formulas and roundings as the SPU forms below (the job runs under the SPU threads' MXCSR: one truncation per
 * op, denormals zero), without what each SPU-op helper adds around its one instruction: the per-op range check and the
 * -0 -> +0 rule are applied once to the result (a -0 inside changes no later value), and a product by a constant 0 / 1
 * row is left out. A result that is not an ordinary number (NaN / Inf / past 1e30: no game matrix) takes the SPU form. */
static inline __m128 vF(__m128 x, __m128 y, __m128 z) { return spu__xfma_rz(x, y, z); }
#define vM _mm_mul_ps
#define vA _mm_add_ps
#define vL(v, i) _mm_shuffle_ps(v, v, (i) * 0x55)
static inline __m128 vLD(const uint8_t* p)
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
static inline __m128 vS1(uint32_t x) { return _mm_castsi128_ps(_mm_set1_epi32((int)x)); }
static inline __m128 vU(u128 a) { return _mm_loadu_ps((const float*)a._u32); }
static inline u128 vP(__m128 v)      /* out: -0 and what the SPU reads as 0 -> +0 */
{
    u128 r; _mm_storeu_si128((__m128i*)r._u32, spu__xflush(_mm_castps_si128(v))); return r;
}
static inline int vOK(__m128 acc) { return _mm_movemask_ps(_mm_cmplt_ps(acc, _mm_set1_ps(1e30f))) == 15; }   /* acc = max |x| */
static inline __m128 vABS(__m128 v) { return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }
static int s_vec = -1;
static void object_matrix(J* j, u128 M[4], const uint8_t* rec, const uint8_t* T, const uint8_t* S);
static void mvp(J* j, uint32_t out[16], const u128 M[4]);
static void v_object_matrix(J* j, u128 M[4], const uint8_t* rec, const uint8_t* T, const uint8_t* S)
{
    const __m128 T0 = vLD(T), T1 = vLD(T + 16), T2 = vLD(T + 32);
    const __m128 S0 = vLD(S), S1 = vLD(S + 16), S2 = vLD(S + 32), S3 = vLD(S + 48);
    const __m128 A0 = vF(S2, vL(T2, 0), vF(S1, vL(T1, 0), vM(S0, vL(T0, 0))));
    const __m128 A1 = vF(S2, vL(T2, 1), vF(S1, vL(T1, 1), vM(S0, vL(T0, 1))));
    const __m128 A2 = vF(S2, vL(T2, 2), vF(S1, vL(T1, 2), vM(S0, vL(T0, 2))));
    const __m128 A3 = vA(vF(S2, vL(T2, 3), vF(S1, vL(T1, 3), vM(S0, vL(T0, 3)))), S3);
    const __m128 sk = vM(vS1(R32(rec + 0x34)), vLD(IN + 0x340));
    const __m128 M0 = vM(A0, vL(sk, 0)), M1_ = vM(A1, vL(sk, 1)), M2 = vM(A2, vL(sk, 2));
    const __m128 t = vF(A2, vS1(R32(rec + 0x30)), vF(A1, vS1(R32(rec + 0x2C)), vM(A0, vS1(R32(rec + 0x28)))));
    __m128 m3 = vA(A3, t);
    const __m128 one = _mm_set1_ps(1.0f);
    if (IN1[0x178]) m3 = _mm_sub_ps(m3, vLD(IN + 0xC0));
    m3 = _mm_blend_ps(m3, one, 8);
    __m128 acc = _mm_max_ps(_mm_max_ps(vABS(M0), vABS(M1_)), _mm_max_ps(vABS(M2), vABS(m3)));
    acc = _mm_add_ps(acc, vABS(vM(A3, _mm_setzero_ps())));          /* a NaN / Inf anywhere shows */
    if (__builtin_expect(!vOK(acc), 0)) { object_matrix(j, M, rec, T, S); return; }
    M[0] = vP(M0); M[1] = vP(M1_); M[2] = vP(M2); M[3] = vP(m3);
}
static void v_mvp(J* j, uint32_t out[16], const u128 M[4])
{
    const __m128 P0 = vLD(IN + 0x80), P1 = vLD(IN + 0x90), P2 = vLD(IN + 0xA0), P3 = vLD(IN + 0xB0);
    __m128 acc = _mm_setzero_ps(), r[4];
    for (int i = 0; i < 4; i++) {
        const __m128 m = vU(M[i]);
        __m128 a = vF(P2, vL(m, 2), vF(P1, vL(m, 1), vM(P0, vL(m, 0))));
        if (i == 3) a = vA(a, P3);
        r[i] = a; acc = _mm_add_ps(acc, vABS(a));
    }
    if (__builtin_expect(!vOK(acc), 0)) { mvp(j, out, M); return; }
    for (int i = 0; i < 4; i++) _mm_storeu_si128((__m128i*)(out + 4 * i), spu__xflush(_mm_castps_si128(r[i])));
}
static inline int v_changed(const J* j, const u128 M[4])     /* xyz of the 4 rows against the kept ones */
{
    int same = 7;
    for (int r = 0; r < 4; r++) same &= _mm_movemask_ps(_mm_cmpeq_ps(vU(M[r]), vU(j->prevM[r])));
    return same != 7;
}

/* object matrix (main 0x136E0..0x13924, 0x13CA8) */
static void object_matrix(J* j, u128 M[4], const uint8_t* rec, const uint8_t* T, const uint8_t* S)
{
    u128 T0 = LQ(T), T1 = LQ(T + 16), T2 = LQ(T + 32);
    u128 S0 = LQ(S), S1 = LQ(S + 16), S2 = LQ(S + 32), S3 = LQ(S + 48);
    u128 A[4];
    for (int c = 0; c < 4; c++)
        A[c] = spu_fma(S2, SPLW(T2._u32[c]), spu_fma(S1, SPLW(T1._u32[c]), spu_fm(S0, SPLW(T0._u32[c]))));
    A[3] = spu_fa(A[3], S3);
    u128 p = V4(R32(rec + 0x28), R32(rec + 0x2C), R32(rec + 0x30), 0);
    u128 sk = spu_fm(SPLW(R32(rec + 0x34)), LQ(IN + 0x340));
    u128 D[3] = { spu_fm(sk, V4(F1, 0, 0, 0)), spu_fm(sk, V4(0, F1, 0, 0)), spu_fm(sk, V4(0, 0, F1, 0)) };
    for (int r = 0; r < 3; r++)
        M[r] = spu_fma(A[2], SPLW(D[r]._u32[2]), spu_fma(A[1], SPLW(D[r]._u32[1]), spu_fm(A[0], SPLW(D[r]._u32[0]))));
    u128 t = spu_fma(A[2], SPL(p, 2), spu_fma(A[1], SPL(p, 1), spu_fm(A[0], SPL(p, 0))));
    u128 m3 = spu_fa(A[3], t); m3._u32[3] = F1;
    if (IN1[0x178]) { m3 = spu_fs(m3, LQ(IN + 0xC0)); m3._u32[3] = F1; }
    M[3] = m3;
}
static int m_changed(J* j, const u128 M[4])     /* xyz of the 4 rows against scr+0 */
{
    if (s_vec > 0) return v_changed(j, M);
    for (int r = 0; r < 4; r++) {
        u128 a = M[r], b = j->prevM[r]; a._u32[3] = a._u32[2]; b._u32[3] = b._u32[2];
        u128 m = spu_fceq(a, b);
        if (!(m._u32[0] && m._u32[1] && m._u32[2] && m._u32[3])) return 1;
    }
    return 0;
}
static inline void do_mvp(J* j, uint32_t out[16], const u128 M[4]) { if (s_vec > 0) v_mvp(j, out, M); else mvp(j, out, M); }
static void mvp(J* j, uint32_t out[16], const u128 M[4])
{
    u128 VP0 = LQ(IN + 0x80), VP1 = LQ(IN + 0x90), VP2 = LQ(IN + 0xA0), VP3 = LQ(IN + 0xB0);
    for (int r = 0; r < 4; r++) {
        u128 m = M[r]; uint32_t w = r == 3 ? F1 : 0;
        u128 acc = spu_fm(VP0, SPLW(m._u32[0]));
        acc = spu_fma(VP1, SPLW(m._u32[1]), acc);
        acc = spu_fma(VP2, SPLW(m._u32[2]), acc);
        acc = spu_fma(VP3, SPLW(w), acc);
        for (int i = 0; i < 4; i++) out[4 * r + i] = acc._u32[i];
    }
}
static inline u128 YZX(u128 v) { return V4(v._u32[1], v._u32[2], v._u32[0], v._u32[0]); }
static inline u128 CROSS(u128 a, u128 b) { return YZX(spu_fnms(b, YZX(a), spu_fm(a, YZX(b)))); }
/* The inverse of M's 3x3: c[k] = lane k of the cross products; iv3 = 1/det in xyz. */
/* (native/lists) the same as plain vector code (see v_object_matrix); 0 = not ordinary numbers: the form below */
static inline __m128 vYZX(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 2, 1)); }
static inline __m128 vCROSS(__m128 a, __m128 b)
{
    return vYZX(vF(_mm_xor_ps(b, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))), vYZX(a), vM(a, vYZX(b))));
}
static int v_minv(const u128 M[4], u128 c[3], u128* iv3)
{
    const __m128 m0 = vU(M[0]), m1 = vU(M[1]), m2 = vU(M[2]), w0 = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
    const __m128 A = vCROSS(m1, m2), B = vCROSS(m2, m0), C = vCROSS(m0, m1), P = vM(C, m2);
    const __m128 d = vA(vA(vL(P, 0), vL(P, 1)), vL(P, 2));
    if (!vOK(_mm_add_ps(_mm_add_ps(vABS(A), vABS(B)), _mm_add_ps(vABS(C), vABS(d))))) return 0;
    const u128 det = vP(d), es_ = spu_fi(det, spu_frest(det));
    const __m128 es = vU(es_), nes = _mm_xor_ps(es, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u)));
    const __m128 iv = vF(vF(nes, vU(det), _mm_set1_ps(1.0f)), es, es);
    if (!vOK(vABS(iv)) || !vOK(vABS(es))) return 0;
    const __m128 t0 = _mm_unpacklo_ps(A, B), t1 = _mm_unpackhi_ps(A, B);
    c[0] = vP(_mm_and_ps(_mm_movelh_ps(t0, C), w0));
    c[1] = vP(_mm_and_ps(_mm_shuffle_ps(t0, C, _MM_SHUFFLE(3, 1, 3, 2)), w0));
    c[2] = vP(_mm_and_ps(_mm_shuffle_ps(t1, C, _MM_SHUFFLE(3, 2, 1, 0)), w0));
    *iv3 = vP(_mm_and_ps(iv, w0));
    return 1;
}
static void minv(const u128 M[4], u128 c[3], u128* iv3)
{
    if (s_vec > 0 && v_minv(M, c, iv3)) return;
    const u128 A = CROSS(M[1], M[2]), B = CROSS(M[2], M[0]), C = CROSS(M[0], M[1]), P = spu_fm(C, M[2]);
    for (int k = 0; k < 3; k++) c[k] = V4(A._u32[k], B._u32[k], C._u32[k], 0);
    const u128 det = spu_fa(spu_fa(SPLW(P._u32[0]), SPLW(P._u32[1])), SPLW(P._u32[2]));
    const u128 es = spu_fi(det, spu_frest(det)), iv = spu_fma(spu_fnms(es, det, SPLW(F1)), es, es);
    *iv3 = V4(iv._u32[0], iv._u32[0], iv._u32[0], 0);
}
/* Matrix kind 11: the rows of IN+0xD0 (3 directions) in object space, normalized */
static void f_kind11(J* j, const u128 c[3], u128 iv3, int neg01)
{
    const u128 i0 = spu_fm(c[0], iv3), i1 = spu_fm(c[1], iv3), i2 = spu_fm(c[2], iv3);
    const u128 sgn = SPLW(IN1[0x179] ? 0xBF800000u : F1), sm = SPLW(0x80000000u);
    uint32_t w[12];
    for (int r = 0; r < 3; r++) {
        u128 Wr = LQ(IN + 0xD0 + 16 * r);
        u128 q = spu_fma(i2, SPL(Wr, 2), spu_fma(i1, SPL(Wr, 1), spu_fm(i0, SPL(Wr, 0))));
        if (neg01 && r < 2) q = spu_xor(q, sm);
        u128 sq = spu_fm(q, q), l = SPLW(spu_fa(spu_fa(SPLW(sq._u32[0]), SPLW(sq._u32[1])), SPLW(sq._u32[2]))._u32[0]);
        u128 rs = spu_fi(l, spu_frsqest(l));
        rs = spu_fma(spu_fnms(l, spu_fm(rs, rs), SPLW(F1)), spu_fm(rs, SPLW(0x3F000000u)), rs);
        u128 n = spu_fcgt(l, SPLW(0x0DA2425Fu))._u32[0] ? spu_fm(q, rs) : SPLW(0);
        if (r < 2) n = spu_fm(sgn, n);
        w[4 * r] = n._u32[0]; w[4 * r + 1] = n._u32[1]; w[4 * r + 2] = n._u32[2]; w[4 * r + 3] = 0;
    }
    emit_vec(j, SLOT(11), w, 3);
}
/* 0xBDD8: type-0 matrices */
static void f_BDD8(J* j, const u128 M[4])
{
    if (!m_changed(j, M)) return;
    for (int r = 0; r < 4; r++) j->prevM[r] = M[r];
    if (SLOT(0) >= 0) {
        uint32_t w[16];
        for (int r = 0; r < 4; r++) for (int i = 0; i < 4; i++) w[4 * r + i] = M[r]._u32[i];
        emit_vec(j, SLOT(0), w, 4);
    }
    if (SLOT(1) >= 0) { uint32_t w[16]; do_mvp(j, w, M); emit_vec(j, SLOT(1), w, 4); }
    u128 c[3], iv3; minv(M, c, &iv3);
    const u128 c0 = c[0], c1 = c[1], c2 = c[2];
    if (SLOT(2) >= 0) {                                 /* 0xC4E8: rows (A, B, C) / det, w a signed zero */
        const u128 nz = SPLW(0x80000000u);
        u128 t = spu_fma(spu_fma(c2, nz, spu_fma(c1, nz, spu_fm(c0, nz))), iv3, V4(0, 0, 0, F1));
        u128 r0 = spu_fm(c0, iv3), r1 = spu_fm(c1, iv3), r2 = spu_fm(c2, iv3);
        uint32_t w[12];
        for (int r = 0; r < 3; r++) {
            w[4 * r] = r0._u32[r]; w[4 * r + 1] = r1._u32[r]; w[4 * r + 2] = r2._u32[r]; w[4 * r + 3] = t._u32[r];
        }
        emit_vec(j, SLOT(2), w, 3);
    }
    if (SLOT(3) >= 0) {
        uint32_t w[12];
        for (int r = 0; r < 3; r++) {
            u128 v = M[r]; v._u32[3] = 0;
            u128 sq = spu_fm(v, v);
            u128 l = spu_fa(spu_fa(sq, V4(sq._u32[1], sq._u32[2], sq._u32[3], 0)), V4(sq._u32[2], sq._u32[3], 0, 0));
            l = SPL(l, 0);
            u128 rs = spu_fi(l, spu_frsqest(l));
            u128 nr = spu_fma(spu_fnms(l, spu_fm(rs, rs), SPLW(F1)), spu_fm(rs, SPLW(0x3F000000u)), rs);
            u128 o = spu_fm(v, nr); o._u32[3] = 0;
            for (int i = 0; i < 4; i++) w[4 * r + i] = o._u32[i];
        }
        emit_vec(j, SLOT(3), w, 3);
    }
    if (SLOT(10) >= 0) {                                /* 0xCA08: the point IN+0x110 in object space */
        const u128 nT = spu_xor(M[3], SPLW(0x80000000u));
        u128 r3 = spu_fma(spu_fma(c2, SPL(nT, 2), spu_fma(c1, SPL(nT, 1), spu_fm(c0, SPL(nT, 0)))), iv3, V4(0, 0, 0, F1));
        u128 p = LQ(IN + 0x110);
        u128 v = spu_fa(spu_fma(spu_fm(c2, iv3), SPL(p, 2), spu_fma(spu_fm(c1, iv3), SPL(p, 1), spu_fm(spu_fm(c0, iv3), SPL(p, 0)))), r3);
        emit_v(j, SLOT(10), v);
    }
    if (SLOT(11) >= 0) f_kind11(j, c, iv3, 1);
}
/* 0xB010: type-2 matrix and polygon offset; returns whether the offset is on */
static int f_B010(J* j, const u128 M[4], const uint8_t* E)
{
    if (SLOT(11) >= 0 || SLOT(1) >= 0) {
        if (m_changed(j, M)) {
            for (int r = 0; r < 4; r++) j->prevM[r] = M[r];
            if (SLOT(1) >= 0) { uint32_t w[16]; do_mvp(j, w, M); emit_vec(j, SLOT(1), w, 4); }
            if (SLOT(11) >= 0) { u128 c[3], iv3; minv(M, c, &iv3); f_kind11(j, c, iv3, 0); }
        }
    }
    if ((E[0] & IN1[0x10F] & 4) && IN[0x153] == 0) {
        room(j, 8); M1(j, 0x0A68, 1);
        room(j, 12); { const uint32_t po[2] = { F1, 0x44FA0000 }; MN(j, 0x0A78, 2, po); }
        return 1;
    }
    return 0;
}
/* 0x5488: wait for idle, then method 0x1FD8 = 1 */
static void f_5488(J* j)
{
    room(j, 8); M1(j, 0x0110, 0);
    room(j, 8); M1(j, 0x1FD8, 1);
}
/* D6D8 0xEAF8 with 0x186C0, when IN1[9]: the record's box through M against the previous object's */
static void f_overlap(J* j, const u128 M[4], const uint8_t* rec)
{
    u128 lo = V4(R32(rec + 0x10), R32(rec + 0x14), R32(rec + 0x18), R32(rec + 0x18));
    u128 hi = V4(R32(rec + 0x1C), R32(rec + 0x20), R32(rec + 0x24), R32(rec + 0x24));
    u128 c = spu_fm(spu_fa(lo, hi), SPLW(0x3F000000u)), h = spu_fs(hi, c);
    const u128 sm = SPLW(0x80000000u);
    u128 wc = spu_fa(spu_fma(M[2], SPL(c, 2), spu_fma(M[1], SPL(c, 1), spu_fm(M[0], SPL(c, 0)))), M[3]);
    u128 e = spu_fma(SPL(h, 2), spu_andc(M[2], sm), spu_fma(SPL(h, 0), spu_andc(M[0], sm), spu_fm(SPL(h, 1), spu_andc(M[1], sm))));
    u128 mn = spu_fs(wc, e), mx = spu_fa(wc, e);
    u128 a = mx, b = j->box[0], q = j->box[1], d = mn;
    a._u32[3] = a._u32[2]; b._u32[3] = b._u32[2]; q._u32[3] = q._u32[2]; d._u32[3] = d._u32[2];
    u128 t1 = spu_fcgt(a, b), t2 = spu_fcgt(q, d);
    if (t1._u32[0] & t1._u32[1] & t1._u32[2] & t1._u32[3] & t2._u32[0] & t2._u32[1] & t2._u32[2] & t2._u32[3]) {
        f_5488(j); j->rec[6]++;
    }
    j->box[0] = mn; j->box[1] = mx;
}
/* D6D8 0xDAB0..0xE0B0: per-object vectors from E, H and IN by slots 12, 4, 17, 13, 14 */
static void f_side(J* j, const uint8_t* E, const uint8_t* H)
{
    if (SLOT(12) >= 0) {                               /* E[2]/64 in x; y..w: the SPU's stale stack quad (don't-care) */
        if (j->pc) { emit_v(j, SLOT(12), V4(spu_csflt(SPLW(E[2]), 149)._u32[0], 0, 0, 0)); }
        else {
        room(j, 24);
        W(j, (5u << 18) | 0x1EFC); W(j, (uint32_t)SLOT(12));
        W(j, spu_csflt(SPLW(E[2]), 149)._u32[0]); W_dc(j, 0); W_dc(j, 0); W_dc(j, 0);
        }
    }
    if (SLOT(4) >= 0) {
        const uint32_t f = spu_csflt(SPLW(E[2]), 149)._u32[0], nf = f ^ 0x80000000u;
        u128 v = (E[0] & 1) ? V4(F1, nf, nf, nf)
               : spu_fceq(SPLW(f), SPLW(F1))._u32[0] ? V4(0, F1, 0, 0) : V4(0xBF800000u, f, f, f);
        emit_v(j, SLOT(4), v);
    }
    if (SLOT(17) >= 0) emit_v(j, SLOT(17), SPLW(spu_csflt(SPLW(E[1]), 147)._u32[0]));   /* E[1]/256 */
    if (SLOT(13) >= 0) {                               /* sprite-sheet cell of frame H[8] in an a x b grid */
        const uint32_t a = R32(IN + 0x240), b = R32(IN + 0x244), ab = a * b;
        if (!ab) { j->fallback |= FB_SIDE; return; }   /* the SPU halts (heqi) on a zero divisor */
        const uint32_t fr = R32(H + 8) % ab, row = fr / a, col = fr % a;
        const u128 one = SPLW(F1), fa = spu_csflt(SPLW(a), 155), fb = spu_csflt(SPLW(b), 155);
        u128 ea = spu_fi(fa, spu_frest(fa)), eb = spu_fi(fb, spu_frest(fb));
        u128 qa = spu_fm(one, ea), qb = spu_fm(one, eb);
        u128 ia = spu_fma(spu_fnms(qa, fa, one), ea, qa), ib = spu_fma(spu_fnms(qb, fb, one), eb, qb);
        u128 x = spu_fm(ia, spu_cuflt(SPLW(col), 155)), y = spu_fm(ib, spu_cuflt(SPLW(row), 155));
        emit_v(j, SLOT(13), V4(x._u32[0], y._u32[0], ia._u32[0], ib._u32[0]));
        if (SLOT(14) >= 0) emit_v(j, SLOT(14), V4(R32(IN + 0x248), R32(H + 4), 0, 0));
    }
}
/* 0x5B60: vertex attribute 0 format */
static void f_5B60(J* j, uint32_t id)
{
    uint32_t v;
    switch (id) {
    case 0: case 2: v = 0x0C32; break;
    case 1: case 3: case 5: v = 0x0630 | id; break;
    default: return;
    }
    room(j, 8); M1(j, 0x1740, v);
}
/* 0x5C98: streams and the draw */
static void f_5C98(J* j, const uint8_t* rec)
{
    const uint8_t* L = IN1 + 0xD8;
    if (j->vfmt != R32(rec + 0x4C)) { f_5B60(j, R32(rec + 0x4C)); j->vfmt = R32(rec + 0x4C); }
    if (j->streams[0] != R32(rec + 0x38) || j->streams[1] != R32(rec + 0x3C) || j->streams[2] != R32(rec + 0x40)) {
        uint32_t n = L[0];
        if (n > 16) n = 16;
        room(j, 8 * n);
        for (uint32_t q = 0; q < n; q++) {
            uint32_t base = R32(rec + 0x38 + 4 * (L[17 + q] & 3));
            M1(j, 0x1680 + 4 * L[1 + q], base + L[33 + q]);
        }
        for (int i = 0; i < 3; i++) j->streams[i] = R32(rec + 0x38 + 4 * i);
    }
    uint32_t nidx = 3 * R16(rec + 4);
    if (nidx) {
        uint32_t nw = (nidx + 255) >> 8, ix = R32(rec + 0x44);
        if (j->pc) {
            PcrConv* c = j->pc;
            d_close(c);
            uint32_t* o = c->ops + c->nops;
            o[0] = ((uint32_t)PCR_OP_DRAW << 24) | 3; o[1] = ix & 0x7FFFFFFF; o[2] = 0x10 | (ix >> 31); o[3] = nidx;
            c->nops += 4;
            memcpy(c->loc[c->nloc++], o + 1, 12);
            return;
        }
        room(j, 4 * (nw + 8));
        W(j, 0x0008181C); W(j, ix & 0x7FFFFFFF); W(j, 0x10 | (ix >> 31));
        W(j, 0x00041808); W(j, 5); W(j, 0x40001824 | (nw << 18));
        uint32_t full = nidx >> 8, i;
        for (i = 0; i < full; i++) W(j, 0xFF000000u + 256 * i);
        if (nidx & 255) W(j, (((nidx & 255) - 1) << 24) | ((256 * full) & 0x00FFFF00));
        W(j, 0x00041808); W(j, 0);
    }
}
/* 0x18F10: a float's half (sign kept, below the smallest normal 0, above the largest 0x7BFF) */
static uint32_t f_half(uint32_t f)
{
    const uint32_t a = (f >> 16) & 0x7FFFu;
    if (a < 0x3800u) return 0;
    return (a < 0x4780u ? ((f - 0x38000000u) << 3) >> 16 & 0x7FFFu : 0x7BFFu) | ((f >> 16) & 0x8000u);
}
/* 0x69B0 (pass types 1 and 3): an object Edge skins or culls per segment */
static void f_69B0(J* j, const u128 M[4], const uint8_t* rec, const uint8_t* H)
{
    const uint8_t* L = IN1 + 0xD8;
    int32_t mat = -1;
    if (R32(rec + 4) & 0x100u) j->eq8 = R32(H + 4);
    else {                                              /* the object's matrix goes along: three rows of M transposed */
        if (j->nem == j->emcap) {
            const uint32_t nc = j->emcap ? 2 * j->emcap : 64;
            EdgeMat* n = (EdgeMat*)realloc(j->em, nc * sizeof *n);
            if (!n) { j->fallback |= FB_MEM; return; }
            j->em = n; j->emcap = nc;
        }
        EdgeMat* m = &j->em[j->nem];
        for (int c = 0; c < 3; c++) for (int r = 0; r < 4; r++) P32(m->m + 16 * c + 4 * r, M[r]._u32[c]);
        mat = (int32_t)j->nem++;                        /* its ring address: edge_reserve */
        j->rec[3] += 1; j->rec[4] += 128;
    }
    const uint32_t segs = R32(rec + 0x38); const int32_t ns = (int32_t)R32(rec + 0x3C);
    if (ns > 4096) { j->bad_ea = (uint32_t)ns; j->bad_size = 0xF6; j->fallback |= FB_EA; return; }
    uint8_t q[32];
    P32(q, 0); P32(q + 8, j->eq8); P32(q + 12, 0); P32(q + 16, R32(IN1 + 0x18)); P32(q + 20, R32(IN + 0x310));
    const uint32_t h = R32(IN1 + 4) == 3u ? f_half(R32(IN + 0x30C)) : 0u;
    q[24] = (uint8_t)(h >> 8); q[25] = (uint8_t)h;
    q[26] = (R32(IN1 + 0x14) & 1u) ? 1 : IN[0x150] ? 3 : 2; q[27] = H[1];
    q[28] = IN2[10]; q[29] = IN2[11];
    for (int32_t i = 0; i < ns; i++) {
        const uint8_t* s = G(j, segs + 80u * (uint32_t)i, 80);
        if (j->fallback) return;
        j->rec[2] += 1; j->rec[5] += R16(s + 10) / 3u;
        const uint32_t n = L[0];
        if (n) {
            room(j, 8 * n);
            for (uint32_t k = 0; k < n; k++) {
                const uint32_t o = 28u + 4u * L[17 + k];
                if (o + 4u > 80u) { j->bad_ea = segs; j->bad_size = 0xF7; j->fallback |= FB_EA; return; }
                W(j, 0x00040000u | (0x1680u + 4u * L[1 + k]));
                W(j, R32(s + o) + L[33 + k]);
            }
        }
        /* 0x5068: the hole, 16-aligned, 16 bytes per unit of the segment's byte 1 */
        const uint32_t bytes = 16u * s[1];
        room(j, bytes + 12u);
        if (!j->has_block || j->fallback || bytes > 4064u) { j->fallback |= FB_MEM; return; }
        while (j->cursor & 15u) W(j, 0);
        if (j->nes == j->escap) {
            const uint32_t nc = j->escap ? 2 * j->escap : 128;
            EdgeSeg* ne = (EdgeSeg*)realloc(j->es, nc * sizeof *ne);
            if (!ne) { j->fallback |= FB_MEM; return; }
            j->es = ne; j->escap = nc;
        }
        EdgeSeg* e = &j->es[j->nes++];
        e->blk = j->nblocks - 1u; e->off = j->cursor; e->bytes = bytes; e->mat = mat;
        memset(j->cb + j->cursor, 0, bytes); j->cursor += bytes;
        P32(q + 4, segs + 80u * (uint32_t)i);
        j->ectr++; q[30] = (uint8_t)(j->ectr >> 8); q[31] = (uint8_t)j->ectr;
        memcpy(e->q, q, 32);
    }
}
/* 0x4740, for n records at once: header {u16 next, u16 kept copy of it until closed, .., u16 +6 closed, u16 +8 room,
 * .., u32 +12 base} */
typedef struct { uint32_t n, ea; } eq_arg;
static void eq_fn(uint8_t* l, void* a)
{
    eq_arg* x = (eq_arg*)a;
    const uint32_t i = R16(l), cap = R16(l + 8);
    x->ea = 0;
    if (i + x->n > cap) return;
    x->ea = R32(l + 12) + 32u * i;
    const uint32_t k = i + x->n;
    l[0] = (uint8_t)(k >> 8); l[1] = (uint8_t)k;
    if (!R16(l + 6)) { l[2] = l[0]; l[3] = l[1]; }
}
/* the matrix ring and the Edge queue taken for the whole job at once, before anything else is written: 1 ok, 0 = full
 * or not readable (the job declines; the lifted one copes with a full queue draw by draw) */
static int edge_reserve(J* j, uint32_t* qea)
{
    wws_njob* nj = j->nj;
    *qea = 0;
    if (j->nem) {
        const uint32_t r = R32(IN + 0x20), lim = R32(IN + 0x28);
        if ((r & 3u) || !nj->read(nj, r & ~127u, 128)) { j->bad_ea = r; j->fallback |= FB_RING; return 0; }
        const uint32_t at = nj->atomic_add(nj, r, 128u * j->nem);
        if (!at || (at & 15u) || (uint64_t)at + 128u * j->nem > lim) { j->bad_ea = at; j->bad_size = lim; j->fallback |= FB_RING; return 0; }
        for (uint32_t i = 0; i < j->nem; i++) j->em[i].ea = at + 128u * i;
    }
    if (j->nes) {
        const uint32_t h = R32(IN + 0x14);
        if ((h & 127u) || !nj->read(nj, h, 128)) { j->bad_ea = h; j->fallback |= FB_RING; return 0; }
        eq_arg a = { j->nes, 0 };
        wws_line_update(h, eq_fn, &a);
        if (!a.ea || (a.ea & 15u)) { j->bad_ea = h; j->bad_size = j->nes; j->fallback |= FB_RING; return 0; }
        *qea = a.ea;
    }
    return 1;
}
static void edge_put(J* j, uint32_t qea)     /* after the blocks have their addresses (edge_holes wrote q[0]) */
{
    wws_njob* nj = j->nj;
    for (uint32_t i = 0; i < j->nem; i++) nj->put(nj, j->em[i].ea, j->em[i].m, 48, NULL);
    for (uint32_t i = 0; i < j->nes; i++) {
        EdgeSeg* e = &j->es[i];
        if (e->mat >= 0) P32(e->q + 12, j->em[e->mat].ea);
        nj->put(nj, qea + 32u * i, e->q, 32, NULL);
    }
}

/* 0x6FE0: stencil reference */
static void f_6FE0(J* j, const uint8_t* E)
{
    if ((IN1[0x10F] & 0xE0) == 0) return;
    uint32_t ref = E[0] & 0xE0;
    if (j->stencil == ref) return;
    room(j, 32);
    { const uint32_t st[3] = { 0x207, ref, 0xFF }; MN(j, 0x0330, 3, st); MN(j, 0x0350, 3, st); }
    j->stencil = ref;
}

/* The branches the model lacks that IN1 alone decides, checked at the first object that passes the filter */
static void precheck(J* j, uint32_t type, int mat_on)
{
    if (mat_on) {
        uint32_t n = R32(IN1 + 0x9C);
        if (n > 17) n = 17;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t e = R32(IN1 + 0x58 + 4 * i), t = (e >> 10) & 31;
            if (t > 11) continue;
            if ((t == 0 || t == 2) && (e & 0x8000)) j->fallback |= FB_SRGB;
            else if (t > 4) j->fallback |= FB_CONST;
        }
        if ((int32_t)R32(IN1 + 0xC0) > 0) {
            uint32_t nops = R32(IN1 + 0xC0);
            if (nops > 20) nops = 20;
            for (uint32_t i = 0; i < nops; i++) {
                uint32_t op = R32(IN1 + 0xC4 + 4 * i);
                if (op > 14 || op == 5 || op == 0 || op == 12) continue;
                if (op == 11) { if (S16(IN1 + 0xB0) >= 0) j->fallback |= FB_OP11B; }
                else if (op == 4 || op == 14) continue;
                else j->fallback |= FB_OP;
            }
        }
    }
    if (type == 0 || type == 1) {
        static const int ks[] = { 43, 45, 7, 6, 5, 9, 8 };
        for (unsigned i = type == 1 ? 2 : 0; i < sizeof ks / sizeof *ks; i++) if (SLOT(ks[i]) >= 0) j->fallback |= FB_SIDE;
        if (IN1[0xD4] ? 1 : IN1[0x17A]) j->fallback |= FB_FPUPLOAD;
    }
}

/* (native/lists) an object's five inputs lie apart in the game's memory: they are asked for a few objects ahead (a hint;
 * nothing is used before its turn) */
static inline void look_ahead(const J* j, const uint8_t* items, uint32_t k, uint32_t cnt)
{
    const uint8_t* const vb = j->vb;
#define PF(p) _mm_prefetch((const char*)(p), _MM_HINT_T0)
    if (k + 8 < cnt) { PF(vb + R32(items + 8 * k + 64)); PF(vb + R32(items + 8 * k + 68)); PF(vb + R32(items + 8 * k + 68) + 32); }
    if (k + 4 < cnt) {
        const uint32_t e = R32(items + 8 * k + 32), h = R32(items + 8 * k + 36);
        if (e >= 0x10000u && h >= 0x10000u && pg_ok(e) && pg_ok(e + 15u) && pg_ok(h) && pg_ok(h + 47u)) {
            const uint8_t* E = vb + e; const uint8_t* H = vb + h;
            const uint8_t* rec = vb + (R32(E + 4) & ~15u);
            const uint8_t* S = vb + (uint32_t)(R32(H + 0x1C) + 64u * R16(E + 10));
            PF(rec); PF(rec + 64); PF(S); PF(S + 63);
            PF(vb + (uint32_t)(R32(H + 0x14) + 48u * R16(E + 8)));
        }
    }
#undef PF
}

/* The job's main (0x12C50): range selection, the per-object loop, the final block */
static void run_main(J* j)
{
    uint32_t type = R32(IN1 + 4);
    const uint8_t* D = IN1 + 0x1C;
    const int mat_on = R32(D + 0x38) || R32(D + 0x80) || S16(IN1 + 0xA4) >= 0 || S16(IN1 + 0xA6) >= 0 ||
                       S16(IN1 + 0xA8) >= 0 || S16(IN1 + 0xAC) >= 0 || S16(IN1 + 0xAA) >= 0 ||
                       S16(IN1 + 0xAE) >= 0 || S16(IN1 + 0xB0) >= 0;

    /* 0x4328: range selection */
    uint32_t cur = R32(G(j, R32(IN + 4), 4));
    /* (native/spu2, 2026-12-10) the SPU job takes at most 100 batch headers (its local-store buffer); here every
     * header the pass gave it (the cursor's count), up to J204_HDR_MAX; more, or a cursor below the base: decline */
    const int32_t nh = (int32_t)(cur - R32(IN + 0)) >> 9;
    if (nh < 0 || nh > J204_HDR_MAX) { j->bad_ea = cur; j->bad_size = 0xF5; j->fallback |= FB_EA; return; }
    uint32_t n = (uint32_t)nh;
    j->nq = n;
    const uint8_t* Q = n ? G(j, R32(IN + 0), n * 512) : 0;
    if (j->fallback) return;
    uint32_t* rb = j->qrb; uint32_t* re = j->qre; int front = 0, back = (int)n;
    uint32_t b = R32(IN1 + 0) & 0xFF;
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t* r = Q + 512 * k;
        if (R32(r) != R32(IN + 0x2C) || R32(r + 4) != R32(IN + 0x30)) continue;
        int32_t s = R16(r + 0x0E + 2 * b), e = R16(r + 0x10 + 2 * b);
        if (IN1[0x0A] == 0) {
            int32_t N = (int32_t)R32(IN2), i = (int32_t)R32(IN2 + 4);
            if (N <= 0) { j->fallback |= FB_TYPE; return; }
            int32_t c = (e - s + N - 1) / N; int32_t s2 = (int32_t)((uint32_t)s + (uint32_t)c * (uint32_t)i); if (!(e > s2)) s2 = e;
            int32_t e2 = (int32_t)((uint32_t)s2 + (uint32_t)c); if (!(e > e2)) e2 = e; s = s2; e = e2;
        }
        if (s == e) continue;
        int idx = r[12] ? --back : front++;
        rb[idx] = R32(r + 8) + 8 * s; re[idx] = R32(r + 8) + 8 * e;
    }
    int nr = front;
    for (int i = back; i < (int)n; i++) { rb[nr] = rb[i]; re[nr] = re[i]; nr++; }
    if (!nr) return;

    j->ring_ea = R32(IN + 8); j->delta = R32(IN + 0xC); j->limit = R32(IN + 0x10);
    j->op5cache = SPLW(F1); j->streams[0] = j->streams[1] = j->streams[2] = 0x7FFFFFFF; j->stencil = 0xFFFFFFFF; j->tex194 = 0xFFFFFFFF;
    j->need_mat = SLOT(0) >= 0 || SLOT(1) >= 0 || SLOT(2) >= 0 || SLOT(3) >= 0 || SLOT(10) >= 0 || SLOT(11) >= 0;
    const uint32_t matsz = (R32(IN1 + 0xBC) + 15) & ~15u;
    j->matsz = matsz;
    int started = 0;
    j->pt1 = j4p_tsc();

    for (int r = 0; r < nr; r++) {
        if (re[r] < rb[r] || re[r] - rb[r] > 0x100000) { j->bad_ea = rb[r]; j->bad_size = 0xF3; j->fallback |= FB_EA; return; }
        const uint8_t* items = G(j, rb[r], re[r] - rb[r]);
        if (j->fallback) return;
        uint32_t cnt = (re[r] - rb[r]) >> 3; j->nitems += cnt; j->nrange++;
        uint32_t last_mat = 0; const uint8_t* old_mat = 0; const uint8_t* mat = 0;
        for (uint32_t k = 0; k < cnt; k++) {
            if (j->vb) look_ahead(j, items, k, cnt);
            const uint8_t* E = G(j, R32(items + 8 * k), 16);
            const uint8_t* H = G(j, R32(items + 8 * k + 4), 48);
            uint32_t ew0 = R32(E), hw0 = R32(H);
            int reject = ((hw0 & 0x40000000) && IN[0x151]) || (hw0 & 0x80000000) || (ew0 & 0x08000000) ||
                         (IN1[0x0A] && ((ew0 >> 5) & 7) != R32(IN2 + 4));
            if (reject) continue;
            if (!started) {
                started = 1;
                if (type != 0 && type != 2 && !(j->edge_ok && (type == 1 || type == 3))) { j->fallback |= FB_TYPE; return; }
                precheck(j, type, mat_on);
                if (matsz > 0x300) { j->bad_ea = matsz; j->bad_size = 0xF2; j->fallback |= FB_EA; }
                if (j->fallback) return;
            }
            if (j->pc && !d_room(j->pc)) { j->fallback |= FB_MEM; return; }
            int changed = 0;
            if (mat_on && R32(E + 12) != last_mat) { mat = G(j, R32(E + 12), matsz); last_mat = R32(E + 12); changed = 1; }
            const uint8_t* rec = G(j, R32(E + 4) & ~15u, 0xB0);
            const uint8_t* T = G(j, R32(H + 0x14) + 48 * R16(E + 8), 48);
            const uint8_t* S = G(j, R32(H + 0x1C) + 64 * R16(E + 10), 64);
            uint32_t nx = R32(H + 0x20);
            if (nx > 16) { j->bad_ea = nx; j->bad_size = 0xF4; j->fallback |= FB_EA; return; }
            const uint8_t* extra = nx ? G(j, R32(H + 0x24), 64 * nx) : 0;
            if (j->fallback) return;
            if (mat_on) {
                if (changed) { f_143F0(j, mat); f_15E78(j, mat, old_mat); old_mat = mat; }
                if ((int32_t)R32(IN1 + 0xC0) > 0) f_7C18(j, mat, E, extra, nx);
            }
            u128 M[4];
            if (s_vec > 0) v_object_matrix(j, M, rec, T, S); else object_matrix(j, M, rec, T, S);
            if (type == 0) {
                if (j->need_mat) f_BDD8(j, M);
                if (IN1[9]) f_overlap(j, M, rec);
                f_side(j, E, H);
                f_6FE0(j, E);
                f_5C98(j, rec);
            } else if (type == 1) {                     /* (native/lists) 0x10E48 */
                if (j->need_mat) f_BDD8(j, M);
                f_6FE0(j, E);
                f_69B0(j, M, rec, H);
                if (j->fallback) return;
                continue;
            } else if (type == 3) {                     /* 0xBB60 */
                const int po = f_B010(j, M, E);
                f_69B0(j, M, rec, H);
                if (po) { room(j, 8); M1(j, 0x0A68, 0); }
                if (j->fallback) return;
                continue;
            } else {
                int po = f_B010(j, M, E);
                f_5C98(j, rec);
                if (po) { room(j, 8); M1(j, 0x0A68, 0); }
            }
            j->rec[2] += 1; j->rec[5] += R16(rec + 4);
            if (j->fallback) return;
        }
    }
    if (j->pc) { if (j->vfmt) f_5B60(j, 0); return; }   /* (native/lists) the rest: d_finish */
    j->rec[1] = j->has_block ? j->done + j->cursor - 4096 : 0xFFFFFFFCu;
    if (j->nblocks) {
        if (j->vfmt) f_5B60(j, 0);
        W(j, 0x00020000);
        j->blocks[j->nblocks - 1].used = j->cursor;
    }
}


#undef IN
#undef IN1
#undef IN2

/* ---- (pcr) PS3_PC_RENDER bit 4: the job's draws as a native list (job204_native_win.c's converter, the same) ---- */
static J4_TLS PcrConv* t_pc;
static int pcr_put(PcrConv* c, uint32_t w)
{
    if (c->nops == c->cap) {
        uint32_t nc = c->cap ? 2 * c->cap : 4096;
        uint32_t* n = (uint32_t*)realloc(c->ops, nc * 4u);
        if (!n) return 0;
        c->ops = n; c->cap = nc;
    }
    c->ops[c->nops++] = w;
    return 1;
}
static void pcr_close_regs(PcrConv* c)
{
    if (c->regs_at == ~0u) return;
    const uint32_t k = c->ops[c->regs_at];
    c->ops[c->regs_at - 1] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * k);
    c->regs_at = ~0u;
}
static int pcr_reg(PcrConv* c, uint32_t reg, uint32_t v)
{
    if (c->regs_at == ~0u) {
        if (!pcr_put(c, 0) || !pcr_put(c, 0)) return 0;
        c->regs_at = c->nops - 1;
    }
    if (!pcr_put(c, reg) || !pcr_put(c, v)) return 0;
    c->ops[c->regs_at]++;
    const uint32_t i = (reg >> 2) & 2047u;
    if (reg != 0x1808u && reg != 0x1824u) {
        if (!c->regt[i]) { c->regt[i] = 1; c->regi[c->nreg++] = (uint16_t)i; }
        c->regv[i] = v;
    }
    return 1;
}
/* 1: the job's blocks are now one block (token + final state + RETURN) and its draws a submitted list */
static int pcr_convert(J* j)
{
    if (!t_pc) { t_pc = (PcrConv*)calloc(1, sizeof(PcrConv)); if (!t_pc) return 0; }
    PcrConv* c = t_pc;
    for (uint32_t q = 0; q < c->nreg; q++) c->regt[c->regi[q]] = 0;
    for (uint32_t q = 0; q < c->nc; q++) c->ct[c->ci[q]] = 0;
    c->nops = 0; c->nreg = 0; c->nc = 0; c->regs_at = ~0u;
    uint32_t ndraws = 0, ix_off = 0, ix_fmt = 0, in_draw = 0, nidx = 0, ret = 0;
    for (uint32_t k = 0; k < j->nblocks && !ret; k++) {
        const uint8_t* d = j->blocks[k].data;
        const uint32_t used = j->blocks[k].used;
        uint32_t p = 0;
        while (p + 4 <= used) {
            const uint32_t w = R32(d + p); p += 4;
            if (w == 0x00020000u) { ret = 1; break; }
            const uint32_t type = w >> 29, count = (w >> 18) & 0x7FFu, m = w & 0x1FFCu;
            if ((type != 0 && type != 2) || (w & 3u) || ((w >> 13) & 7u) || p + 4 * count > used) return 0;
            const uint8_t* a = d + p; p += 4 * count;
            if (type == 0 && m == 0x1EFCu) {
                if (count < 5 || (count - 1) % 4) return 0;
                pcr_close_regs(c);
                const uint32_t slot = R32(a), nvec = (count - 1) / 4;
                if (slot + nvec > 512) return 0;
                if (!pcr_put(c, ((uint32_t)PCR_OP_CONST << 24) | (2 + 4 * nvec)) || !pcr_put(c, slot) || !pcr_put(c, nvec)) return 0;
                for (uint32_t i = 0; i < 4 * nvec; i++) if (!pcr_put(c, R32(a + 4 + 4 * i))) return 0;
                for (uint32_t v = 0; v < nvec; v++) {
                    const uint32_t s = slot + v;
                    if (!c->ct[s]) { c->ct[s] = 1; c->ci[c->nc++] = (uint16_t)s; }
                    for (int q = 0; q < 4; q++) c->cv[s][q] = R32(a + 4 + 16 * v + 4 * q);
                }
                continue;
            }
            if (m == 0x1808u && count == 1) {
                const uint32_t prim = R32(a);
                if (prim == 5 && !in_draw) { in_draw = 1; nidx = 0; continue; }
                if (prim == 0 && in_draw) {
                    pcr_close_regs(c);
                    if (!nidx || !pcr_put(c, ((uint32_t)PCR_OP_DRAW << 24) | 3) || !pcr_put(c, ix_off) || !pcr_put(c, ix_fmt) || !pcr_put(c, nidx)) return 0;
                    in_draw = 0; ndraws++;
                    continue;
                }
                return 0;
            }
            if (m == 0x1824u && type == 2) {
                if (!in_draw) return 0;
                for (uint32_t i = 0; i < count; i++) {
                    const uint32_t b = R32(a + 4 * i), first = b & 0x00FFFFFFu, n = (b >> 24) + 1;
                    if (first != nidx) return 0;
                    nidx += n;
                }
                continue;
            }
            if (in_draw) return 0;
            for (uint32_t i = 0; i < count; i++) {
                const uint32_t reg = type == 0 ? m + 4 * i : m, v = R32(a + 4 * i);
                if (reg == 0x181Cu) ix_off = v;
                if (reg == 0x1820u) ix_fmt = v;
                if (!pcr_reg(c, reg, v)) return 0;
            }
        }
    }
    pcr_close_regs(c);
    if (!ret || in_draw || !ndraws || !pcr_put(c, ((uint32_t)PCR_OP_END << 24))) return 0;
    const uint32_t words = 3 + 2 * c->nreg + 6 * c->nc + 1;
    if (words * 4 > 4092) return 0;
    const uint64_t ps0 = j4p_tsc();
    const uint32_t id = rsx_pcr_list_submit(c->ops, c->nops, ndraws);
    if (ps0) { j->pts = j4p_tsc() - ps0; J4P_ADD(words, c->nops); }
    if (!id) return 0;
    uint8_t* b = j->blocks[0].data;
    uint32_t q = 0;
    P32(b + q, 0x00080100u); q += 4; P32(b + q, PCR_TOKEN_MAGIC); q += 4; P32(b + q, id); q += 4;
    for (uint32_t r = 0; r < c->nreg; r++) {
        const uint32_t i = c->regi[r];
        P32(b + q, 0x00040000u | (i << 2)); q += 4; P32(b + q, c->regv[i]); q += 4;
    }
    for (uint32_t s = 0; s < c->nc; s++) {
        const uint32_t sl = c->ci[s];
        P32(b + q, (5u << 18) | 0x1EFCu); q += 4; P32(b + q, sl); q += 4;
        for (int x = 0; x < 4; x++) { P32(b + q, c->cv[sl][x]); q += 4; }
    }
    j->rec[1] = q;
    P32(b + q, 0x00020000u); q += 4;
    j->blocks[0].used = q;
    j->blocks[0].any_dc = 0;
    j->nblocks = 1;
    return 1;
}

/* (native/lists) PS3_PC_J204 bit 8, the check: what a list draws, as one number: every draw with the whole register and
 * constant state it is drawn with, plus the state left at the end. The index array registers only count at the end (the
 * draws carry them). */
static inline uint64_t ck_mix(uint64_t a, uint64_t b) { a = (a ^ (b * 0x9E3779B97F4A7C15ull)) * 0xC2B2AE3D27D4EB4Full; return a ^ (a >> 29); }
static uint64_t ck_hash(const PcrConv* c, uint32_t* nd)
{
    static J4_TLS uint32_t* st;      /* 2048 registers, 512 x 4 constants */
    if (!st) { st = (uint32_t*)malloc(4096 * 4); if (!st) return 0; }
    memset(st, 0, 4096 * 4);
    uint64_t h = 0, sum = 0; uint32_t draws = 0;
#define CK_SET(k, v) do { const uint32_t k_ = (k), v_ = (v); sum -= ck_mix(k_ + 1, st[k_]); st[k_] = v_; sum += ck_mix(k_ + 1, v_); } while (0)
    for (uint32_t p = 0; p < c->nops; ) {
        const uint32_t op = c->ops[p] >> 24, n = c->ops[p] & 0xFFFFFFu; const uint32_t* a = c->ops + p + 1;
        if (op == PCR_OP_REGS) { for (uint32_t i = 0; i < a[0]; i++) if (a[1 + 2 * i] != 0x181Cu && a[1 + 2 * i] != 0x1820u) CK_SET((a[1 + 2 * i] >> 2) & 2047u, a[2 + 2 * i]); }
        else if (op == PCR_OP_CONST) { for (uint32_t i = 0; i < 4 * a[1]; i++) CK_SET(2048u + ((4 * a[0] + i) & 2047u), a[2 + i]); }
        else if (op == PCR_OP_DRAW) { h = ck_mix(ck_mix(h, sum), ((uint64_t)a[0] << 32) ^ ((uint64_t)a[1] << 27) ^ a[2]); draws++; }
        else break;
        p += 1 + n;
    }
#undef CK_SET
    uint64_t e = 0;
    for (uint32_t r = 0; r < c->nreg; r++) e += ck_mix(c->regi[r] + 1u, c->regv[c->regi[r]]);
    for (uint32_t r = 0; r < c->nc; r++) for (int x = 0; x < 4; x++) e += ck_mix(5000u + 4u * c->ci[r] + (uint32_t)x, c->cv[c->ci[r]][x]);
    *nd = draws;
    return ck_mix(h, e);
}
static volatile uint32_t s_ck_turn, s_ck_hw, s_ck_hwok, s_ckt_n[8], s_ckt_bad[8], s_ck_all;
/* one job compared: its count by pass type; the line at 1, 2, 4 .. and every 2048 jobs. Returns the differing ones so far */
static uint32_t ck_count(uint32_t type, int bad)
{
    type &= 7u;
    __atomic_add_fetch(&s_ckt_n[type], 1, __ATOMIC_RELAXED);
    uint32_t b = 0;
    if (bad) __atomic_add_fetch(&s_ckt_bad[type], 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 8; i++) b += s_ckt_bad[i];
    const uint32_t n = __atomic_add_fetch(&s_ck_all, 1, __ATOMIC_RELAXED);
    if (!(n & (n - 1)) || !(n & 2047u))
        fprintf(stderr, "[j204b] check, jobs made both ways (differing) by pass type: 0: %u (%u), 1: %u (%u), 2: %u (%u), 3: %u (%u), 4: %u (%u); hole wait words %u, seen unfilled and equal %u\n",
                s_ckt_n[0], s_ckt_bad[0], s_ckt_n[1], s_ckt_bad[1], s_ckt_n[2], s_ckt_bad[2], s_ckt_n[3], s_ckt_bad[3], s_ckt_n[4], s_ckt_bad[4], s_ck_hw, s_ck_hwok);
    return b;
}
static J4_TLS int t_ck_edge;

/* (native/lists) the direct path's end: the list handed over, one block = token + the state the job leaves + RETURN.
 * 0 = it does not fit one block (or nothing drawn): the job is made again as PS3 blocks. */
static int d_finish(J* j, uint8_t* b, uint32_t* used)
{
    PcrConv* c = j->pc;
    d_close(c);
    if (!c->nloc) return 0;
    if (c->nops + 16u > c->cap) return 0;
    /* the index array registers: the list's draws carry them; here once, the last draw's, as the PS3 words left them */
    const uint32_t* ld = c->loc[c->nloc - 1];
    d_reg(c, 0x181Cu, ld[0]); d_reg(c, 0x1820u, ld[1]); d_close(c);
    c->ops[c->nops++] = (uint32_t)PCR_OP_END << 24;
    const uint32_t words = 3 + 2 * c->nreg + 6 * c->nc + 1;
    if (words * 4 > 4092) return 0;
    const uint64_t ps0 = j4p_tsc();
    const uint32_t id = rsx_pcr_list_submit_prep(c->ops, c->nops, c->nloc, c->loc);
    if (ps0) { j->pts = j4p_tsc() - ps0; J4P_ADD(words, c->nops); }
    if (!id) return 0;
    uint32_t* q = (uint32_t*)b;
#define Q(v) (*q++ = __builtin_bswap32(v))
    Q(0x00080100u); Q(PCR_TOKEN_MAGIC); Q(id);
    for (uint32_t r = 0; r < c->nreg; r++) { const uint32_t i = c->regi[r]; Q(0x00040000u | (i << 2)); Q(c->regv[i]); }
    for (uint32_t s = 0; s < c->nc; s++) {
        const uint32_t sl = c->ci[s];
        Q((5u << 18) | 0x1EFCu); Q(sl);
        for (int x = 0; x < 4; x++) Q(c->cv[sl][x]);
    }
    j->rec[1] = (uint32_t)((uint8_t*)q - b);
    Q(0x00020000u);
#undef Q
    *used = (uint32_t)((uint8_t*)q - b);
    return 1;
}

/* ---- the module --------------------------------------------------------------------------------------------- */
static J4_TLS J* t_j;
static int s_ptypes = -1, s_pskip = -1, s_pon = -1, s_dir, s_chk, s_edge;

/* PS3_PC_J204 (default 7: 16 waits for a clean check of type 3): 1 = a pass's 204 entries are one batch (wws_runner.c), 2 = the draws as native ops directly,
 * 4 = the matrices as vector code, 16 = pass types 1 and 3 (the objects Edge draws) too; + 8 = one job in 4 is made both ways and compared ([j204b] lines) */
static void j4_cfg(void)
{
    const char* e = getenv("PS3_PC_J204");
    const int v = e && *e ? (int)strtol(e, NULL, 0) : W204_DEFAULT;
    s_dir = (v >> 1) & 1; s_chk = (v >> 3) & 1; s_edge = (v >> 4) & 1;
    __atomic_store_n(&s_vec, ((v >> 2) & 1) && g_spu_float_rz, __ATOMIC_RELEASE);   /* the vector forms need the truncating MXCSR */
}
static int run204_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea);
static int run204(wws_njob* nj)
{
    /* the inputs: the one list load whose elements are IN, IN1, IN2 (0x380 / 0x180 / 0x10 bytes) */
    uint32_t in = 0, in1 = 0, in2 = 0;
    int found = 0;
    for (int s = 1; s < WWS_NJOB_SETS; s++) {
        const wws_nbuf* b = &nj->buf[s];
        if (!b->used || !b->load || !b->list || b->size < 24) continue;
        const uint8_t* l = nj->read(nj, b->ea, 24);
        if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = 24; return 0; }
        if ((R32(l) & 0x7FFFu) != 0x380u || (R32(l + 8) & 0x7FFFu) != 0x180u || (R32(l + 16) & 0x7FFFu) != 0x10u) continue;
        if (found++) break;
        in = R32(l + 4); in1 = R32(l + 12); in2 = R32(l + 20);
    }
    if (found != 1 || !nj->params || nj->params_len < 4 || ((in | in1 | in2) & 15)) { nj->fallback = FB_LIST; return 0; }
    const uint32_t rec_ea = R32(nj->params);
    if (rec_ea & 15) { nj->fallback = FB_LIST; return 0; }
    return run204_at(nj, in, in1, in2, rec_ea);
}
/* the job with its inputs known (a batch reads them from the descriptor itself) */
static int run204_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea)
{
    if (!t_j) { t_j = (J*)calloc(1, sizeof(J)); if (!t_j) { nj->fallback = FB_MEM; return 0; } }
    if (!t_pc) { t_pc = (PcrConv*)calloc(1, sizeof(PcrConv)); if (!t_pc) { nj->fallback = FB_MEM; return 0; } }
    if (__builtin_expect(s_vec < 0, 0)) j4_cfg();
    J* j = t_j;
    const uint64_t p0 = j4p_tsc();
    memset(j, 0, offsetof(J, blocks));
    j->nj = nj;
    j->IN = nj->read(nj, in, 0x380); j->IN1 = nj->read(nj, in1, 0x180); j->IN2 = nj->read(nj, in2, 0x10);
    t_ck_edge = 0;
    const uint8_t* const vb = s_vec > 0 && nj->job && !nj->capture && j->IN ? j->IN - in : NULL;
    j->vb = vb;
    if (!j->IN || !j->IN1 || !j->IN2) { nj->fallback = FB_EA; nj->bad_ea = !j->IN ? in : !j->IN1 ? in1 : in2; return 0; }

    /* the SPU threads' float mode for the lean ops: RZ + FTZ + DAZ when the runtime runs SPU code that way */
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    const uint64_t p1 = j4p_tsc();
    /* (native/lists) straight to a native list: no PS3 words, one ring block */
    const uint32_t jt = R32(j->IN1 + 4);
    int ck = 0; uint64_t ck_h = 0; uint32_t ck_nd = 0, ck_rec[2] = { 0, 0 }, ck_w = 0;
    if (__builtin_expect(s_pon < 0, 0)) {
        const char* t = getenv("PS3_PC_LIST_TYPES"); s_ptypes = t && *t ? (int)strtol(t, NULL, 0) : 0x5;
        const char* k = getenv("PS3_PC_LIST_SKIP"); s_pskip = k && *k ? (int)strtol(k, NULL, 0) : 0;
        s_pon = rsx_pcr_lists_on();
    }
    if (s_dir && s_pon && nj->job && !nj->capture && !(g_spu_jobrec_mode & 1) && !s_pskip && (jt == 0 || jt == 2) && ((s_ptypes >> jt) & 1)) {
        j->pc = t_pc; d_begin(t_pc);
        run_main(j);
        _mm_setcsr(csr);
        const uint64_t p2 = j4p_tsc();
        if (p0 && j->fallback) J4P_ADD(dec_cyc, p2 - p0);
        if (j->fallback) { nj->fallback = j->fallback; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }
        uint32_t used = 0;
        uint8_t blk[4096] __attribute__((aligned(64)));
        int made = !j->bail;
        if (__builtin_expect(s_chk, 0) && made && j->rec[2] && !(__atomic_fetch_add(&s_ck_turn, 1, __ATOMIC_RELAXED) & 3u)) {
            PcrConv* c = t_pc;
            d_close(c);
            ck_rec[0] = j->rec[2]; ck_rec[1] = j->rec[5]; ck_w = 3 + 2 * c->nreg + 6 * c->nc + 1;
            if (!c->regt[0x181C >> 2]) { d_reg(c, 0x181Cu, c->loc[c->nloc - 1][0]); d_reg(c, 0x1820u, c->loc[c->nloc - 1][1]); d_close(c); }
            ck_h = ck_hash(c, &ck_nd); ck = 1; made = 0;       /* the block path below makes the job */
        }
        if (made && j->rec[2]) {
            if (!nj->read(nj, j->ring_ea & ~127u, 128) || j->limit < 4096) {
                nj->fallback = FB_RING; nj->bad_ea = j->ring_ea; nj->bad_size = j->limit; return 0;
            }
            made = d_finish(j, blk, &used);
        } else if (made) j->rec[1] = 0xFFFFFFFCu;
        if (made) {
            const uint64_t p3 = j4p_tsc();
            if (j->rec[2]) {
                uint32_t off = nj->atomic_add(nj, j->ring_ea, 4096);
                if (off + 4096 > j->limit) off = j->limit - 4096;
                const uint32_t sz = (used + 15u) & ~15u;
                if (sz > used) memset(blk + used, 0, sz - used);
                nj->put(nj, off, blk, sz, NULL);
                j->rec[0] = off;
            }
            uint8_t rb[32] __attribute__((aligned(16)));
            for (int i = 0; i < 8; i++) P32(rb + 4 * i, j->rec[i]);
            nj->put(nj, rec_ea, rb, 32, NULL);
            if (p0) {
                const uint64_t p4 = j4p_tsc(), l0 = j->pt1 ? j->pt1 : p2;
                J4P_ADD(nat_n, 1); J4P_ADD(nat_cyc, p4 - p0); J4P_ADD(nat_draws, j->rec[2]);
                if (!j->rec[2]) J4P_ADD(nat_zero, 1);
                J4P_ADD(ph[0], p1 - p0); J4P_ADD(ph[1], l0 - p1); J4P_ADD(ph[2], p2 - l0);
                J4P_ADD(ph[3], p3 - p2 - j->pts); J4P_ADD(ph[4], j->pts); J4P_ADD(ph[5], p4 - p3);
                J4P_ADD(ty_n[jt], 1); J4P_ADD(ty_draws[jt], j->rec[2]); J4P_ADD(ty_cyc[jt], p4 - p0);
                J4P_ADD(items, j->nitems); J4P_ADD(blocks, j->rec[2] ? 1 : 0);
            }
            return 1;
        }
        J4P_ADD(redo, 1);
        memset(j, 0, offsetof(J, blocks));   /* again, as PS3 blocks (then the converter, then the blocks themselves) */
        j->nj = nj; j->vb = vb;
        j->IN = nj->read(nj, in, 0x380); j->IN1 = nj->read(nj, in1, 0x180); j->IN2 = nj->read(nj, in2, 0x10);
        _mm_setcsr(g_spu_float_rz ? ((csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u) : 0x1F80u);
    }
    j->edge_ok = s_edge && s_pon && nj->job && !nj->capture && !(g_spu_jobrec_mode & 1);
    run_main(j);
    _mm_setcsr(csr);
    const uint64_t p2 = j4p_tsc();
    if (p0 && j->fallback) J4P_ADD(dec_cyc, p2 - p0);
    const int edge = j->nes || j->nem;
    if (__builtin_expect(s_chk, 0) && edge && !j->fallback && !(__atomic_fetch_add(&s_ck_turn, 1, __ATOMIC_RELAXED) & 3u)) {
        t_ck_edge = 1; nj->fallback = 0; return 0;       /* the lifted job runs, wws_204_check compares */
    }

    if (j->fallback) { nj->fallback = j->fallback; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }
    if (j->nblocks && (!nj->read(nj, j->ring_ea & ~127u, 128) || j->limit < 4096)) {   /* nothing written yet */
        nj->fallback = FB_RING; nj->bad_ea = j->ring_ea; nj->bad_size = j->limit; return 0;
    }
    /* (pcr) the draws to the engine as a native list, the ring gets the token block (not while the job recorder
     * runs, nor in the replay or a verify capture: those hold the job's own words) */
    if (j->nblocks && nj->job && !nj->capture && !(g_spu_jobrec_mode & 1)) {
        const uint8_t* I1 = j->IN1;
        int conv_ok = s_pon && (jt == 0 || jt == 2) && ((s_ptypes >> jt) & 1);
        if ((s_pskip & 1) && (int32_t)R32(I1 + 0xC0) > 0) conv_ok = 0;
        if ((s_pskip & 2) && I1[9]) conv_ok = 0;
        if ((s_pskip & 4) && (R32(I1 + 0x1C + 0x38) || S16(I1 + 0xA6) >= 0)) conv_ok = 0;
        if ((s_pskip & 8) && I1[0x178]) conv_ok = 0;
        if ((s_pskip & 16) && (I1[0x10F] & 0xE0)) conv_ok = 0;
        if (conv_ok) {
            const int cv = pcr_convert(j);
            if (__builtin_expect(ck, 0)) {
                uint32_t nd = 0; const uint64_t h = cv ? ck_hash(t_pc, &nd) : 0;
                const int df = !cv || h != ck_h || nd != ck_nd || ck_rec[0] != j->rec[2] || ck_rec[1] != j->rec[5];
                const uint32_t bad = ck_count(jt, df);
                if (df) {
                    if (bad <= 20) fprintf(stderr, "[j204b] check DIFFERS #%u: type %u, draws %u / %u, converted %d, direct %016llX blocks %016llX, state words %u\n",
                                           bad, jt, ck_nd, nd, cv, (unsigned long long)ck_h, (unsigned long long)h, ck_w);
                }
            }
        }
    }
    const uint64_t p3 = j4p_tsc();
    const uint32_t nbl = j->nblocks;
    uint32_t qea = 0;
    if (edge && !edge_reserve(j, &qea)) { nj->fallback = j->fallback; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }
    if (j->nblocks) publish(j);
    if (edge) edge_put(j, qea);
    uint8_t rb[32] __attribute__((aligned(16)));
    for (int i = 0; i < 8; i++) P32(rb + 4 * i, j->rec[i]);
    nj->put(nj, rec_ea, rb, 32, NULL);
    if (p0) {
        const uint64_t p4 = j4p_tsc(), l0 = j->pt1 ? j->pt1 : p2;
        const uint32_t ty = R32(j->IN1 + 4) & 7u;
        J4P_ADD(nat_n, 1); J4P_ADD(nat_cyc, p4 - p0); J4P_ADD(nat_draws, j->rec[2]);
        if (!j->rec[2]) J4P_ADD(nat_zero, 1);
        J4P_ADD(ph[0], p1 - p0); J4P_ADD(ph[1], l0 - p1); J4P_ADD(ph[2], p2 - l0);
        J4P_ADD(ph[3], p3 - p2 - j->pts); J4P_ADD(ph[4], j->pts); J4P_ADD(ph[5], p4 - p3);
        J4P_ADD(ty_n[ty], 1); J4P_ADD(ty_draws[ty], j->rec[2]); J4P_ADD(ty_cyc[ty], p4 - p0);
        J4P_ADD(items, j->nitems); J4P_ADD(blocks, nbl);
    }
    return 1;
}

/* (native/lists) PS3_PC_J204 bit 8 for types 1 / 3: the lifted job ran after a native one that wrote nothing: its
 * record, blocks (the holes aside: job 223 may have filled them), Edge records and matrices against the native ones */
static int edge_cmp(J* j, uint32_t rec_ea, uint32_t* at)
{
    wws_njob* nj = j->nj;
#define RD(ea, n) nj->read(nj, (ea), (n))
    const uint8_t* r = RD(rec_ea, 32);
    if (!r) return 1;
    for (int i = 1; i < 8; i++) if (R32(r + 4 * i) != j->rec[i]) { *at = (uint32_t)i; return 2; }
    const uint32_t hq = R32(j->IN + 0x14); const uint8_t* H = RD(hq, 128);
    if (!H) return 3;
    const uint32_t qn = R16(H); const uint8_t* Q = RD(R32(H + 12), 32u * (qn ? qn : 1u));
    if (!Q) return 4;
    uint32_t ea = R32(r), si = 0;
    for (uint32_t k = 0; k < j->nblocks; k++) {
        const Block* b = &j->blocks[k];
        const uint8_t* g = RD(ea, 4096);
        if (!g) return 5;
        for (uint32_t p = 0; p < b->used; p += 4) {
            if (si < j->nes && j->es[si].blk == k && p == j->es[si].off) {
                const EdgeSeg* e = &j->es[si++];
                uint32_t x = 0;
                while (x < qn && R32(Q + 32 * x) != ea + p) x++;
                if (x == qn) { *at = p; return 6; }
                const uint8_t* q = Q + 32 * x;
                for (int i = 4; i < 32; i++) {
                    if (e->mat >= 0 && i >= 8 && i < 16) continue;
                    if (q[i] != e->q[i]) { *at = (uint32_t)i; return 7; }
                }
                if (e->mat >= 0) { const uint8_t* m = RD(R32(q + 12), 48); if (!m || memcmp(m, j->em[e->mat].m, 48)) return 8; }
                /* the hole's waiting words, where job 223 has not filled it yet (a filled one may hold anything) */
                for (uint32_t w = ea + p; w < ea + p + e->bytes; w = (w + 128u) & ~127u) {
                    __atomic_add_fetch(&s_ck_hw, 1, __ATOMIC_RELAXED);
                    if (R32(g + (w - ea)) == (0x20000000u | (w + j->delta))) __atomic_add_fetch(&s_ck_hwok, 1, __ATOMIC_RELAXED);
                }
                if (e->bytes) { p += e->bytes - 4; continue; }
            }
            if (b->any_dc && b->dc[p]) continue;
            if (R32(g + p) != R32(b->data + p)) { *at = k << 16 | p; return 9; }
        }
        if (k + 1 < j->nblocks) {
            const uint32_t t = b->used < 4096 ? R32(g + b->used) : 0;
            ea = (t & 0xE0000000u) == 0x20000000u ? (t & 0x1FFFFFFFu) - j->delta : ea + 4096;
        }
    }
#undef RD
    return si == j->nes ? 0 : 10;
}
int wws_204_check(wws_njob* nj, uint32_t rec_ea)
{
    if (!t_ck_edge) return 0;
    t_ck_edge = 0;
    J* j = t_j; j->nj = nj;
    uint32_t at = 0;
    const int bad = edge_cmp(j, rec_ea, &at);
    const uint32_t k = ck_count(R32(j->IN1 + 4), bad != 0);
    if (bad) {
        if (k <= 20) fprintf(stderr, "[j204b] Edge check DIFFERS #%u: why %d at 0x%X, type %u, draws %u, segments %u, blocks %u, matrices %u\n",
                             k, bad, at, R32(j->IN1 + 4), j->rec[2], j->nes, j->nblocks, j->nem);
    }
    return 1;
}

int wws_204_run_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea) { return run204_at(nj, in, in1, in2, rec_ea); }

const wws_nmod wws_nmod_204 = { 204, "render lists", run204, NULL, s_reasons, 0xFFFEu };
#if defined(__clang__) && (defined(J4_TWIN_V3) || defined(J4_TWIN_AVX))
#pragma clang attribute pop
#endif
