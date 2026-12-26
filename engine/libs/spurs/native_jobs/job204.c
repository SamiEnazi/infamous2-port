/* job204.c -- job module 204 (jobmod_3af9ed8fe0d4_e14ff0), the render-list builder, whole as a PC function.
 *
 * One job per (render pass, material bucket): it walks the pass's queue records, takes this job's share of each
 * bucket's item range, and for every visible object emits the GPU commands of its draw (texture units, material
 * constants, object matrices, per-object constants, vertex streams, the indexed draw). A 32-byte record (first block,
 * bytes, draws, triangles, ...) goes back to the game.
 *
 * Where the commands go: pass types 0 and 2 straight into a native draw list for the engine's renderer
 * (rsx_pcr_list_submit_prep, ps3_pcr.h; the frame's ring gets one small block with the list's token), type 4 as command
 * words turned into such a list where its lights allow it (pcr_convert), types 1 and 3 as command words in 4 KB blocks
 * linked into the frame's ring, where the engine's command reader takes them (job 223 writes into their holes).
 *
 * The pass types (IN1+4):
 *   0  (0x11580)  objects: matrices, per-object constants, distance fade and tint, small lights, animated materials
 *   1  (0x10E48)  the same for objects Edge skins or culls: per segment a hole in the commands and a record for job 223
 *   2  (0xBCD0)   depth only;   3 (0xBB60) depth only through Edge
 *   4  (0xC368)   the lights' volumes; a far light becomes a vertex of one point draw instead
 * A bucket may also bring a fragment program with constants inside its words: "the fragment program's constants".
 *
 * Inputs: the descriptor's one list load, IN (0x380 bytes: the pass's queue/ring words, view matrices, texture
 * descriptors), IN1 (0x180: the material bucket's layout, slots, ops), IN2 (0x10: N jobs, this job's part, the share
 * of objects to thin out), the fog table (9216), the small lights (3072), and, where the bucket has one, the fragment
 * program (256 + 3072). The RunJob parameters' first word is the EA of the 32-byte record.
 * Everything shared (ring, program heap, Edge queue, point heap) is taken once for the whole job, when it is known to
 * be whole: the inputs are read straight from the game's memory, nothing is copied to or run in an SPU's form.
 *
 * Floats: plain single precision, four lanes at a time, rounding toward zero with denormals 0 as the SPU has it (so
 * the results stay within a few units of the last place of the PS3's; its 12-bit estimates with one Newton step are
 * plain divisions here). Not the same bytes either: words the SPU job left to whatever its local store held before
 * (slot 12's y..w, words past a block's end, two fields of a light's point) are 0; the checks skip them.
 *
 * PS3_PC_J204 (default 3; bits): 1 = a pass's entries as one batch (wws_runner.c), 2 = types 0 and 2 straight to a native
 * list (0: command words, then the converter below), + 8 = one job in 4 is made both ways and compared ([j204b] lines).
 * PS3_NATIVE_J204=0: the whole job off (the lifted SPU job runs; PS3_NATIVE_CULL=0 turns every native job module off).
 *
 * Three builds of this file: this one (SSE4.1), job204_avx.c (AVX, no FMA3: Sandy / Ivy Bridge), job204_v3.c (AVX2 +
 * FMA3). They differ by the fused multiply-add's rounding only, and never in an object's matrices.
 *
 * Where an object is (object_matrix, f_mvp) is computed as a shader computes it: every product and every sum rounded to
 * nearest. The city (video/pc_city_hlsl.h) works its matrices out on the GPU, from the same numbers in the same order: a
 * surface it draws and one of this job right behind it then get the very same depth, to the last bit. The SPU's rounding
 * toward zero put half of all pixels a step or more off: a light panel behind a freight car's door shone through
 * (GitHub issue 210). video/tests/test_pc_city_vk.c counts such pixels. */
#if defined(J4_TWIN_V3)
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#endif
#elif defined(J4_TWIN_AVX)
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx,sse4.2,popcnt"))), apply_to = function)
#endif
#endif
#include "../wws_njob.h"
#include "../../../include/ps3emu/ps3_pcr.h"
#include "../../video/pc_backing.h"
#include <math.h>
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
#define J4_CSR 0x9FC0u       /* to nearest, flush to zero, denormals are zero, no traps */
#define J4_CSR_SPU 0xFFC0u   /* the same, toward zero: as the SPU rounded (PS3_PC_J204_NEAREST=0) */

extern volatile int g_spu_jobrec_mode;

#ifndef J4_ASSERT              /* a test build's checks of the writes into this file's own arrays */
#define J4_ASSERT(x) ((void)0)
#endif
#define F1 0x3F800000u
#define J204_HDR_MAX 4096u   /* batch headers a job takes (the SPU job: 100) */

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint16_t R16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline int16_t S16(const uint8_t* p) { return (int16_t)R16(p); }
static inline void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void P16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

/* What is left to decline, all of it input no job of the game has been seen with (the first of each is logged by name): OP4 =
 * a pass texture past the pass's seven, TYPE = a pass type above 4 or a split over no jobs, EA = an input not readable or a
 * size no bucket has, MEM = no memory, STALE = a constant outside its material, or a table the descriptor does not name (the
 * SPU job would go on with what its local store held before), LIST = not the descriptor's list, RING = the command ring's
 * cursor not readable */
enum { FB_OP4 = 8, FB_TYPE = 4096, FB_EA = 8192, FB_MEM = 16384, FB_STALE = 32768, FB_LIST = 65536, FB_RING = 131072 };
static const char* const s_reasons[] = { "?", "?", "?", "OP4", "?", "?", "?", "?", "?", "?", "?", "?", "TYPE", "EA", "MEM", "STALE", "LIST", "RING", NULL };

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
/* a light of the pass (slots 8, 9), an uploaded version of the fragment program and the places that name it */
typedef struct Lamp { __m128 pos, col, dir, inv[4], ax[3], ext; float n, f, c0, c1, rad; uint32_t kind, side; } Lamp;
#define FPT_SIZE (256u + 3072u)
typedef struct FpUp { uint32_t at, size, off, ea; } FpUp;   /* bytes in j->fps, its offset in the heap's take, its address (0 = no room) */
typedef struct FpSite { uint32_t blk, at, up; } FpSite;     /* a SET_SHADER_PROGRAM's value word and the version it names */
#define J4_OBJ_WORDS 4096u   /* room kept before each object: 14 textures, 17 constants, 20 ops, the matrices, the streams */

typedef struct {
    /* reset for every job */
    wws_njob* nj;
    PcrConv* pc;         /* (native/lists) not NULL: the emitters write ops, no PS3 words (PS3_PC_J204 bit 2) */
    const uint8_t* vb;   /* (native/lists) guest address 0 in host memory when the job reads the game's memory itself, else NULL */
    uint32_t nes, nem, ectr, eq8;   /* (native/lists) types 1 / 3: see "the Edge draws" */
    uint32_t one;        /* the replay, the verify mode: every shared cursor moved step by step where the SPU job moves it */
    uint32_t ext[4];     /* the descriptor's tables: the fog (9216 bytes), the lights (3072), the fragment program's header and code */
    uint32_t px_max, npx, px_base;                                /* type 4: the lights stored as points */
    uint32_t fp_on, fp_dirty, fp_id, fp_bound, fp_have, fp_nup, fp_nsite, fp_bytes, fp_heap, fp_taken, fp_base;
    uint32_t rng_on, rng_x, rng_last, rng_t[32], nlamp, lamps_have, view_have;
    const uint8_t* fog;
    uint32_t bail;       /* a word the list form has no place for: the job again as PS3 blocks */
    uint32_t nitems, nrange, nq;
    uint64_t pt1, pts;   /* PS3_J204_PROF: the draw loop's start; cycles in the list submit */
    const uint8_t *IN, *IN1, *IN2;
    uint32_t fallback;
    uint32_t bad_ea, bad_size;
    uint32_t in1_ea; wws_learn_fn learn;       /* (city) the pass block's address; who asks for materials (NULL: nobody) */
    uint32_t matsz;
    uint32_t rec[8];
    /* command buffer */
    uint32_t cursor, has_block, ring_ea, delta, limit, done, nblocks;
    uint8_t* cb;
    /* job scratch (the SPU job's LS 0x27000) */
    __m128 prevM[4], box[2], ivp[4], vz, pz, pw; __m128i tex[16]; float op5cache[2];
    uint8_t texon[16], need_mat;
    uint32_t vfmt, streams[3], stencil, tex194;
    /* kept */
    Block* blocks; uint32_t cap;
    struct EdgeSeg* es; uint32_t escap; struct EdgeMat* em; uint32_t emcap;
    uint32_t qrb[J204_HDR_MAX], qre[J204_HDR_MAX];   /* the selected item ranges, one per batch header (not reset) */
    FpUp* fp_up; uint32_t* fp_ids; FpSite* fp_site; uint8_t* fps; uint32_t fp_cup, fp_csite, fp_cbytes;
    Lamp* lamp; uint8_t* px; uint32_t px_cap;
    uint8_t fpt[FPT_SIZE];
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
static void W(J* j, uint32_t v) { J4_ASSERT(j->cb && j->cursor + 4 <= 4096); P32(j->cb + j->cursor, v); j->cursor += 4; }
static uint32_t ring_take(J* j)
{
    const uint32_t off = j->nj->atomic_add(j->nj, j->ring_ea, 4096);
    return off + 4096 > j->limit ? j->limit - 4096 : off;
}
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
    b->any_dc = 0; b->ea = 0;
    if (j->one) b->ea = ring_take(j);
    j->cb = b->data;
}
/* the next `n` words written are don't-care to the checks (a stale local-store quad's lanes on the SPU) */
static void W_dc(J* j, uint32_t v)
{
    if (j->one && j->cb != j->spill && j->nblocks) {
        Block* b = &j->blocks[j->nblocks - 1];
        if (!b->any_dc) { memset(b->dc, 0, sizeof b->dc); b->any_dc = 1; }
        memset(b->dc + j->cursor, 1, 4);
    }
    W(j, v);
}
/* (native/lists) the Edge draws of pass types 1 and 3 (0x69B0): per segment a run of stream registers, a hole in the
 * commands that Edge's job 223 fills with the draw, and a 32-byte work record in the pass's Edge queue. Kept here until
 * the job's blocks have their ring addresses. */
typedef struct EdgeSeg { uint32_t blk, off, bytes, tri, qea; int32_t mat; uint8_t q[32]; } EdgeSeg;   /* qea: its record (0 = no room, not drawn) */
typedef struct EdgeMat { uint32_t ea; uint8_t m[48]; } EdgeMat;
/* a hole's words: each 128-byte line of it starts with a JUMP to itself (the GPU waits there until it is filled) */
static void edge_holes(J* j)
{
    for (uint32_t i = 0; i < j->nes; i++) {
        EdgeSeg* e = &j->es[i];
        Block* b = &j->blocks[e->blk];
        if (!e->qea) continue;
        const uint32_t ea = b->ea + e->off;
#define HOLE_LINES(o) for (uint32_t o = 0; o < e->bytes; o += 128u - ((ea + o) & 127u))    /* by offset: no address can wrap it */
        if (j->one && e->bytes) {                       /* the checks: the words between are the SPU job's leftovers */
            if (!b->any_dc) { memset(b->dc, 0, sizeof b->dc); b->any_dc = 1; }
            memset(b->dc + e->off, 1, e->bytes);
            HOLE_LINES(o) memset(b->dc + e->off + o, 0, 4);
        }
        HOLE_LINES(o) P32(b->data + e->off + o, 0x20000000u | (ea + o + j->delta));
#undef HOLE_LINES
        P32(e->q, ea);
    }
}
/* The ring slots, as the job's allocations would return them one by one (clamped to the limit), the links, the
 * PUTs. Block k ends in a JUMP to block k+1, or in zeros when k+1 follows it in memory. */
static void publish(J* j)
{
    wws_njob* nj = j->nj;
    const uint32_t n = j->nblocks;
    for (uint32_t k = 0; k < n && !j->one; k++) j->blocks[k].ea = ring_take(j);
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
        if (size < 4096 && j->one) {
            if (!b->any_dc) { memset(b->dc, 0, size); b->any_dc = 1; }
            memset(b->dc + size, 1, 4096 - size);
        }
        nj->put(nj, b->ea, b->data, 4096, j->one && b->any_dc ? b->dc : NULL);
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
    J4_ASSERT(c->nops + 2 <= c->cap);
    c->ops[c->nops] = reg; c->ops[c->nops + 1] = v; c->nops += 2;
    c->ops[c->regs_at]++;
    d_track(c, reg, v);
}
/* a constant burst: the caller fills the returned 4 * nvec words, then d_const_end */
static inline uint32_t* d_const(J* j, uint32_t slot, uint32_t nvec)
{
    PcrConv* c = j->pc;
    static J4_TLS uint32_t spill[64];
    if (slot >= 512u || slot + nvec > 512u) { j->bail = 1; return spill; }
    d_close(c);
    uint32_t* o = c->ops + c->nops;
    o[0] = ((uint32_t)PCR_OP_CONST << 24) | (2 + 4 * nvec); o[1] = slot; o[2] = nvec;
    c->nops += 3 + 4 * nvec;
    J4_ASSERT(c->nops <= c->cap);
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

/* ---- numbers ---------------------------------------------------------------------------------------------------------
 * Plain IEEE single precision, four lanes at a time, rounded to nearest, denormals 0. Where
 * the SPU's estimate instructions gave a large ordinary number for a division by 0, the largest float stands in (v_rcp):
 * no infinity or NaN ever goes to a shader from here. */
typedef __m128 v4;
#define vM _mm_mul_ps
#define vA _mm_add_ps
#define vS _mm_sub_ps
#define vL(v, i) _mm_shuffle_ps(v, v, (i) * 0x55)
static inline v4 vF(v4 x, v4 y, v4 z)       /* x * y + z */
{
#if defined(J4_TWIN_V3)
    return _mm_fmadd_ps(x, y, z);
#else
    return _mm_add_ps(_mm_mul_ps(x, y), z);
#endif
}
/* the same, rounded twice, as the GPU does it for the city: for where an object is, and nothing else */
static inline v4 vFG(v4 x, v4 y, v4 z) { return _mm_add_ps(_mm_mul_ps(x, y), z); }
static inline float RF(const uint8_t* p) { const uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t UF(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static inline v4 vLD(const uint8_t* p)      /* four big-endian floats */
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
static inline v4 vK(float f) { return _mm_set1_ps(f); }
static inline v4 v3S(float x, float y, float z, float w) { return _mm_setr_ps(x, y, z, w); }
static inline v4 vABS(v4 v) { return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }
static inline v4 vNEG(v4 v) { return _mm_xor_ps(v, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
static inline v4 vXYZ0(v4 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
static inline v4 vXYZ1(v4 v) { return _mm_blend_ps(v, _mm_set1_ps(1.0f), 8); }
static inline v4 vYZX(v4 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 2, 1)); }
static inline v4 vCROSS(v4 a, v4 b) { return vYZX(vS(vM(a, vYZX(b)), vM(b, vYZX(a)))); }
static inline float vX(v4 v) { return _mm_cvtss_f32(v); }
static inline float vLANE(v4 v, int i) { float f[4]; _mm_storeu_ps(f, v); return f[i]; }
static inline float vSUM3(v4 v) { return vX(_mm_add_ss(_mm_add_ss(v, vL(v, 1)), _mm_movehl_ps(v, v))); }
static inline float vDOT3(v4 a, v4 b) { return vSUM3(vM(a, b)); }
#define FBIG 3.40282347e38f
static inline v4 vFIN(v4 v) { return _mm_max_ps(_mm_min_ps(v, _mm_set1_ps(FBIG)), _mm_set1_ps(-FBIG)); }   /* (a NaN: FBIG) */
static inline v4 vRCP(v4 v) { return vFIN(_mm_div_ps(_mm_set1_ps(1.0f), v)); }
static inline float fRCP(float f) { return vX(vRCP(_mm_set_ss(f))); }
static inline float fDIV(float n, float d) { return n == 0.0f ? 0.0f : vX(vFIN(_mm_div_ss(_mm_set_ss(n), _mm_set_ss(d)))); }
static inline float fSQRT(float f) { return f > 0.0f ? vX(_mm_sqrt_ss(_mm_set_ss(f))) : 0.0f; }
static inline float vLEN3(v4 v) { return fSQRT(vDOT3(v, v)); }
static inline v4 vNORM(v4 v) { const float l = vDOT3(v, v); return l > 0.0f ? vM(v, vK(fRCP(fSQRT(l)))) : _mm_setzero_ps(); }   /* all four lanes scaled */
static inline float fC01(float f) { f = f > 1.0f ? 1.0f : f; return f > 0.0f ? f : 0.0f; }
static inline float fTRUNC(float f) { return f < 2147483520.0f && f > -2147483520.0f ? (float)(int32_t)f : f; }
/* the point p (w = 1) through the affine rows M */
static inline v4 vPT(const v4 M[4], v4 p) { return vA(vF(M[2], vL(p, 2), vF(M[1], vL(p, 1), vM(M[0], vL(p, 0)))), M[3]); }
/* A * B (row vectors) */
static inline void vMUL44(v4 o[4], const v4 A[4], const v4 B[4])
{
    for (int r = 0; r < 4; r++) {
        const v4 a = A[r];
        o[r] = vF(B[3], vL(a, 3), vF(B[2], vL(a, 2), vF(B[1], vL(a, 1), vM(B[0], vL(a, 0)))));
    }
}
/* the affine rows' inverse; N (if any) = the rows of the transposed inverse, w 0 */
static inline void vINV(const v4 M[4], v4 I[4], v4 N[3])
{
    const v4 A = vCROSS(M[1], M[2]), B = vCROSS(M[2], M[0]), C = vCROSS(M[0], M[1]);
    const v4 iv = vXYZ0(vRCP(vK(vDOT3(C, M[2]))));
    const v4 a = vFIN(vM(A, iv)), b = vFIN(vM(B, iv)), c = vFIN(vM(C, iv));
    if (N) { N[0] = a; N[1] = b; N[2] = c; }
    v4 r0 = a, r1 = b, r2 = c, r3 = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
    I[0] = r0; I[1] = r1; I[2] = r2;
    I[3] = vXYZ1(vNEG(vF(r2, vL(M[3], 2), vF(r1, vL(M[3], 1), vM(r0, vL(M[3], 0))))));
}
/* three rows (x, y, z of the four rows of M) */
static inline void vT3(const v4 M[4], v4 o[3])
{
    v4 a = M[0], b = M[1], c = M[2], d = M[3];
    _MM_TRANSPOSE4_PS(a, b, c, d);
    o[0] = a; o[1] = b; o[2] = c;
}
/* a 4 x 4 inverse (a view or projection matrix: once a job) */
static void vINV44(const v4 M[4], v4 o[4])
{
    float m[16]; double r[16];
    for (int i = 0; i < 4; i++) _mm_storeu_ps(m + 4 * i, M[i]);
#define A_(i, j) ((double)m[4 * (i) + (j)])
    const double s0 = A_(0, 0) * A_(1, 1) - A_(1, 0) * A_(0, 1), s1 = A_(0, 0) * A_(1, 2) - A_(1, 0) * A_(0, 2);
    const double s2 = A_(0, 0) * A_(1, 3) - A_(1, 0) * A_(0, 3), s3 = A_(0, 1) * A_(1, 2) - A_(1, 1) * A_(0, 2);
    const double s4 = A_(0, 1) * A_(1, 3) - A_(1, 1) * A_(0, 3), s5 = A_(0, 2) * A_(1, 3) - A_(1, 2) * A_(0, 3);
    const double c5 = A_(2, 2) * A_(3, 3) - A_(3, 2) * A_(2, 3), c4 = A_(2, 1) * A_(3, 3) - A_(3, 1) * A_(2, 3);
    const double c3 = A_(2, 1) * A_(3, 2) - A_(3, 1) * A_(2, 2), c2 = A_(2, 0) * A_(3, 3) - A_(3, 0) * A_(2, 3);
    const double c1 = A_(2, 0) * A_(3, 2) - A_(3, 0) * A_(2, 2), c0 = A_(2, 0) * A_(3, 1) - A_(3, 0) * A_(2, 1);
    const double det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0, d = det != 0.0 ? 1.0 / det : 0.0;
    r[0] = (A_(1, 1) * c5 - A_(1, 2) * c4 + A_(1, 3) * c3) * d;    r[1] = (-A_(0, 1) * c5 + A_(0, 2) * c4 - A_(0, 3) * c3) * d;
    r[2] = (A_(3, 1) * s5 - A_(3, 2) * s4 + A_(3, 3) * s3) * d;    r[3] = (-A_(2, 1) * s5 + A_(2, 2) * s4 - A_(2, 3) * s3) * d;
    r[4] = (-A_(1, 0) * c5 + A_(1, 2) * c2 - A_(1, 3) * c1) * d;   r[5] = (A_(0, 0) * c5 - A_(0, 2) * c2 + A_(0, 3) * c1) * d;
    r[6] = (-A_(3, 0) * s5 + A_(3, 2) * s2 - A_(3, 3) * s1) * d;   r[7] = (A_(2, 0) * s5 - A_(2, 2) * s2 + A_(2, 3) * s1) * d;
    r[8] = (A_(1, 0) * c4 - A_(1, 1) * c2 + A_(1, 3) * c0) * d;    r[9] = (-A_(0, 0) * c4 + A_(0, 1) * c2 - A_(0, 3) * c0) * d;
    r[10] = (A_(3, 0) * s4 - A_(3, 1) * s2 + A_(3, 3) * s0) * d;   r[11] = (-A_(2, 0) * s4 + A_(2, 1) * s2 - A_(2, 3) * s0) * d;
    r[12] = (-A_(1, 0) * c3 + A_(1, 1) * c1 - A_(1, 2) * c0) * d;  r[13] = (A_(0, 0) * c3 - A_(0, 1) * c1 + A_(0, 2) * c0) * d;
    r[14] = (-A_(3, 0) * s3 + A_(3, 1) * s1 - A_(3, 2) * s0) * d;  r[15] = (A_(2, 0) * s3 - A_(2, 1) * s1 + A_(2, 2) * s0) * d;
#undef A_
    for (int i = 0; i < 4; i++) o[i] = vFIN(v3S((float)r[4 * i], (float)r[4 * i + 1], (float)r[4 * i + 2], (float)r[4 * i + 3]));
}
/* x ^ p for x > 0 (0 for 0): 2 ^ (p * log2 x), the game's own series */
static v4 vPOW(v4 x, float p)
{
    const v4 one = vK(1.0f);
    const __m128i xb = _mm_castps_si128(x);
    v4 m = _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(xb, _mm_set1_epi32(0x807FFFFF)), _mm_set1_epi32(0x3F000000)));
    const v4 lt = _mm_cmplt_ps(m, vK(0.70710677f));
    const __m128i e = _mm_add_epi32(_mm_sub_epi32(_mm_srli_epi32(_mm_and_si128(xb, _mm_set1_epi32(0x7F800000)), 23), _mm_set1_epi32(126)), _mm_castps_si128(lt));
    m = vA(m, _mm_and_ps(lt, m));
    const v4 f = vS(m, one), s = _mm_div_ps(f, vA(m, one)), z = vM(s, s);
    const v4 R = vF(vF(vK(0.29884398f), z, vK(0.399765491f)), z, vK(0.666667879f));
    const v4 t = vM(s, vS(vM(R, z), f));
    const v4 lg = vA(vA(vM(f, vK(1.4426949f)), _mm_cvtepi32_ps(e)), vF(t, vK(1.44269502f), vM(f, vK(1.92596286e-8f))));
    v4 y = vM(lg, vK(p));
    y = _mm_max_ps(_mm_min_ps(y, vK(127.9f)), vK(-126.0f));
    const __m128i i = _mm_cvttps_epi32(_mm_ceil_ps(y));
    const v4 g = vM(vS(_mm_cvtepi32_ps(i), y), vK(0.693147123f));            /* 0 .. ln 2: e ^ -g */
    const v4 a = vF(g, vF(g, vF(g, vK(-0.000141316094f), vK(0.00132988195f)), vK(-0.0083013596f)), vK(0.0416573472f));
    const v4 b = vF(g, vF(g, vF(g, vK(-0.166665301f), vK(0.499999911f)), vK(-1.0f)), one);
    const v4 g2 = vM(g, g), q = vF(vM(g2, g2), a, b);
    const v4 two = _mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(i, _mm_set1_epi32(126)), 23));
    return _mm_and_ps(_mm_cmpgt_ps(x, _mm_setzero_ps()), vM(q, vA(two, two)));
}
static v4 vLINEAR(v4 c)      /* sRGB -> linear */
{
    const v4 hi = vPOW(vF(c, vK(0.947867334f), vK(0.0521326996f)), 2.39999986f);
    return _mm_blendv_ps(vM(c, vK(0.0773993805f)), hi, _mm_cmpgt_ps(c, vK(0.0392799973f)));
}
static v4 vGAMMA(v4 c)       /* linear -> sRGB */
{
    const v4 hi = vF(vPOW(c, 0.416666687f), vK(1.05499995f), vK(-0.0549999997f));
    return _mm_blendv_ps(vM(c, vK(12.9199991f)), hi, _mm_cmpgt_ps(c, vK(0.00313079986f)));
}
static void fSINCOS(float x, float* sn, float* cs)
{
    if (!(x < 1.0e9f && x > -1.0e9f)) x = 0.0f;          /* past where an angle means anything (or no number) */
    const int32_t q = (int32_t)(x * 0.636619747f + (x < 0.0f ? -0.5f : 0.5f));
    const float r = (float)((double)x - (double)q * 1.57079620758), z = r * r;    /* the game's own pi / 2 */
    const float s = ((z * -0.000195072687f + 0.00833207555f) * z - 0.166666523f) * (z * r) + r;
    const float c = ((z * -0.00136022479f + 0.0416566916f) * z - 0.499999017f) * z + 1.0f;
    const float a = q & 1 ? c : s, b = q & 1 ? s : c;
    *sn = q & 2 ? -a : a; *cs = (q + 1) & 2 ? -b : b;
}
static inline uint32_t f_unhalf(uint32_t h)      /* 0x18FC0: a half's float (no infinities: exponent 31 is a number) */
{
    const uint32_t v = h & 0x7FFFu;
    return (v ? (v << 13) + 0x38000000u : 0u) | ((h & 0x8000u) << 16);
}
static inline float RH(const uint8_t* p) { const uint32_t v = f_unhalf(R16(p)); float f; memcpy(&f, &v, 4); return f; }

static void emit_raw(J* j, int slot, const v4* r, int nvec)
{
    if (j->pc) {
        uint32_t* o = d_const(j, (uint32_t)slot, (uint32_t)nvec);
        for (int i = 0; i < nvec; i++) _mm_storeu_ps((float*)(o + 4 * i), r[i]);
        d_const_end(j->pc, (uint32_t)slot, (uint32_t)nvec, o);
        return;
    }
    room(j, 8 + 16 * (uint32_t)nvec);
    W(j, ((1 + 4 * (uint32_t)nvec) << 18) | 0x1EFC); W(j, (uint32_t)slot);
    for (int i = 0; i < nvec; i++) { J4_ASSERT(j->cursor + 16 <= 4096); _mm_storeu_ps((float*)(j->cb + j->cursor), vLD((const uint8_t*)&r[i])); j->cursor += 16; }
}
static inline void emit_rows(J* j, int slot, const v4* r, int nvec)     /* computed: no -0, no denormals */
{
    v4 o[4];
    for (int i = 0; i < nvec; i++) o[i] = _mm_add_ps(r[i], _mm_setzero_ps());
    emit_raw(j, slot, o, nvec);
}
static inline void emit_v(J* j, int slot, v4 v) { emit_rows(j, slot, &v, 1); }
static inline void reg1(J* j, uint32_t m, uint32_t v) { room(j, 8); M1(j, m, v); }

/* ---- the fragment program's constants --------------------------------------------------------------------------------
 * A material bucket may bring a fragment program of its own whose constants sit inside the program's words (the PS3's
 * GPU has no constant registers for it): the job patches them in a copy and uploads the copy whenever a draw needs
 * another version. The header (256 bytes): word 0 the program's size, words +0x18.. per constant the offset of its list
 * {u16 n, n x u16 quad index}; the program follows it. The versions are kept here (j->fps) until the job is done, the
 * room for all of them taken from the pass's heap at once (fp_commit) and the program address put into the commands. */
static int fp_load(J* j)
{
    if (j->fp_have) return 1;
    if (!j->ext[2] || !j->ext[3]) { j->bad_ea = 0; j->bad_size = 0xF8; j->fallback |= FB_STALE; return 0; }   /* none named: the SPU would patch leftovers */
    const uint8_t* h = G(j, j->ext[2], 256); const uint8_t* c = G(j, j->ext[3], 3072);
    if (j->fallback) return 0;
    memcpy(j->fpt, h, 256); memcpy(j->fpt + 256, c, 3072);
    j->fp_have = 1;
    return 1;
}
/* constant `idx` = v (0x15310, 0x15A10, 0x14A10 one row at a time); idmask: 0 = the version is no material's own */
static void fp_set(J* j, int idx, v4 v, uint32_t idmask)
{
    if (!j->fp_on || !fp_load(j)) return;
    uint8_t* const h = j->fpt;
    if (idx < 0 || 0x1Cu + 4u * (uint32_t)idx > 256u) { j->bad_size = 0xF9; j->fallback |= FB_STALE; return; }
    const uint32_t lo = R32(h + 0x18 + 4 * idx);
    j->fp_id &= idmask;
    if (lo > FPT_SIZE - 2u) return;
    const uint32_t n = R16(h + lo);
    if (lo + 2u + 2u * n > FPT_SIZE) return;
    const __m128i w = _mm_shuffle_epi8(_mm_castps_si128(v), _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t q = 256u + 16u * (R16(h + lo + 2 + 2 * i) & 255u);
        if (q + 16u > FPT_SIZE) continue;
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)(h + q)), w)) == 0xFFFF) continue;
        _mm_storeu_si128((__m128i*)(h + q), w);
        j->fp_dirty = 1;
    }
}
static inline void fp_rows(J* j, int idx, const v4* r, int n, uint32_t idmask) { for (int i = 0; i < n; i++) fp_set(j, idx + i, r[i], idmask); }
static void fp_site(J* j, uint32_t up)
{
    if (j->fp_nsite == j->fp_csite) {
        const uint32_t nc = j->fp_csite ? 2 * j->fp_csite : 64;
        FpSite* n = (FpSite*)realloc(j->fp_site, nc * sizeof *n);
        if (!n) { j->fallback |= FB_MEM; return; }
        j->fp_site = n; j->fp_csite = nc;
    }
    reg1(j, 0x08E4, 0);
    if (j->fallback) return;
    j->fp_site[j->fp_nsite++] = j->pc ? (FpSite){ ~0u, j->pc->nops - 1u, up } : (FpSite){ j->nblocks - 1u, j->cursor - 4u, up };
}
/* 0x62F0: the program as it is now is the one the next draw uses */
static void fp_bind(J* j)
{
    if (!j->fp_on || !j->fp_dirty) return;
    j->fp_dirty = 0;
    if (!fp_load(j)) return;
    if (j->fp_id)
        for (uint32_t i = j->fp_nup, k = 0; i-- > 0 && k < 64u; k++)        /* this material's own version, made before */
            if (j->fp_ids[i] == j->fp_id) { if (j->fp_bound != i + 1u) { fp_site(j, i); j->fp_bound = i + 1u; } return; }
    const uint32_t size = (R32(j->fpt) + 15u) & ~15u;
    if (!size) return;
    if (size > 3072u) { j->bad_ea = j->ext[2]; j->bad_size = size; j->fallback |= FB_STALE; return; }
    if (j->fp_nup == j->fp_cup) {
        const uint32_t nc = j->fp_cup ? 2 * j->fp_cup : 64;
        FpUp* n = (FpUp*)realloc(j->fp_up, nc * sizeof *n);
        if (n) j->fp_up = n;
        uint32_t* d = n ? (uint32_t*)realloc(j->fp_ids, nc * 4u) : NULL;
        if (!d) { j->fallback |= FB_MEM; return; }
        j->fp_ids = d; j->fp_cup = nc;
    }
    if (j->fp_bytes + size > j->fp_cbytes) {
        const uint32_t nc = j->fp_cbytes ? 2 * j->fp_cbytes : 65536u;
        uint8_t* n = (uint8_t*)realloc(j->fps, nc);
        if (!n) { j->fallback |= FB_MEM; return; }
        j->fps = n; j->fp_cbytes = nc;
    }
    const uint32_t asz = (size + 127u) & ~127u;
    uint32_t ea = 0;
    if (j->one) {
        ea = j->nj->atomic_add(j->nj, R32(IN + 0x20), asz);
        if (!ea || (uint64_t)ea + asz > R32(IN + 0x28)) return;      /* no room: the program bound before stays */
    }
    const uint32_t u = j->fp_nup++;
    j->fp_up[u] = (FpUp){ j->fp_bytes, size, j->fp_heap, ea }; j->fp_ids[u] = j->fp_id;
    memcpy(j->fps + j->fp_bytes, j->fpt + 256, size); j->fp_bytes += size;
    j->fp_heap += asz;
    fp_site(j, u); j->fp_bound = u + 1u;
}
/* the job is whole: the heap's room in one take, the versions written, the addresses into the commands. A version the
 * heap has no room for is not made (as the SPU job): its draws keep the program bound before them. */
static void fp_commit(J* j)
{
    if (!j->fp_nup) return;
    wws_njob* nj = j->nj;
    const uint32_t lim = R32(IN + 0x28), delta = R32(IN + 0x24);
    if (!j->one && !j->fp_taken) j->fp_base = nj->atomic_add(nj, R32(IN + 0x20), j->fp_heap);
    for (uint32_t i = 0; i < j->fp_nup; i++) {
        FpUp* u = &j->fp_up[i];
        const uint32_t asz = (u->size + 127u) & ~127u;
        if (!j->one) u->ea = j->fp_base && (uint64_t)j->fp_base + u->off + asz <= lim ? j->fp_base + u->off : 0u;
        if (!u->ea) continue;
        if (!j->fp_taken) nj->put(nj, u->ea, j->fps + u->at, u->size, NULL);
        j->rec[3]++; j->rec[4] += asz;
    }
    j->fp_taken = 1;
    uint32_t was = 0;
    for (uint32_t i = 0; i < j->fp_nsite; i++) {
        const FpSite* s = &j->fp_site[i];
        uint32_t v = was;
        if (j->fp_up[s->up].ea) v = was = (j->fp_up[s->up].ea + delta) | 2u;
        if (s->blk == ~0u) {
            if (!v) j->pc->ops[s->at - 1u] = 0x0100u;       /* nothing bound here yet: a NOP */
            j->pc->ops[s->at] = v;
        } else {
            uint8_t* d = j->blocks[s->blk].data + s->at;
            if (!v) P32(d - 4, 0x00040100u);
            P32(d, v);
        }
    }
    if (j->pc && j->fp_nsite) {                                 /* the state the list leaves behind */
        PcrConv* c = j->pc;
        if (was) c->regv[0x08E4u >> 2] = was;
        else for (uint32_t r = 0; r < c->nreg; r++)
            if (c->regi[r] == 0x08E4u >> 2) { c->regi[r] = 0x0100u >> 2; c->regv[0x0100u >> 2] = 0; c->regt[0x08E4u >> 2] = 0; c->regt[0x0100u >> 2] = 1; }
    }
}

/* Is [p, p+n) inside the material the job fetched? Past it the SPU reads stale local store: decline. */
static inline int inmat(J* j, const uint8_t* mat, const uint8_t* p, uint32_t n)
{
    if (mat && p >= mat && (uint64_t)(p - mat) + n <= j->matsz) return 1;
    j->bad_ea = (uint32_t)(p - mat); j->bad_size = j->matsz;
    j->fallback |= FB_STALE;
    return 0;
}

/* 0x143F0: textures */
static void f_textures(J* j, const uint8_t* mat)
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
        const __m128i key = _mm_setr_epi32((int)w0, (int)w8, (int)w12, (int)w20);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(key, j->tex[unit])) == 0xFFFF) continue;
        j->tex[unit] = key;
        if (!j->texon[unit]) { room(j, 8); M1(j, 0x0B00 + 4 * unit, 0x2DC4); j->texon[unit] = 1; }
        room(j, 40);
        { const uint32_t tw[7] = { w0, w4, w8, w12, w16, w20, w24 }; MN(j, 0x1A00 + 0x20 * unit, 7, tw); }
        M1(j, 0x1840 + 4 * unit, w32);
        if ((w8 & 15) == 4 || ((w8 >> 8) & 15) == 4 || ((w8 >> 16) & 15) == 4) {
            room(j, 8); M1(j, 0x1A1C + 0x20 * unit, w28);
        }
    }
}

/* 0x15ED8: material constants, by the bucket's list {slot:16, sRGB:1, type:5, word offset:10}: types 0..5 to the vertex
 * constants, 6..11 the same shapes into the fragment program */
static inline int same_w(const uint8_t* a, const uint8_t* b, uint32_t n)     /* the first n words, as numbers */
{
    for (uint32_t q = 0; q < n; q++) if (RF(a + 4 * q) != RF(b + 4 * q)) return 0;
    return 1;
}
static void f_consts(J* j, const uint8_t* mat, const uint8_t* old, uint32_t matid)
{
    static const uint8_t k_cmp[12] = { 1, 2, 3, 4, 4, 0, 1, 2, 3, 4, 4, 0 }, k_len[12] = { 1, 2, 3, 4, 4, 9, 1, 2, 3, 4, 4, 9 };
    uint32_t n = R32(IN1 + 0x9C), ntex = R32(IN1 + 0xB4);
    if (n > 17) n = 17;
    if (ntex > 16) { j->fallback |= FB_STALE; return; }
    const uint32_t base = 8 + 44 * ntex;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t e = R32(IN1 + 0x58 + 4 * i); const int slot = (int16_t)(e >> 16);
        const uint32_t type = (e >> 10) & 31, at = base + 4 * (e & 1023);
        if (type > 11) continue;
        if (type >= 6 && !j->fp_on) continue;                   /* a pass that binds no program of its own */
        if (at + 4u * k_len[type] > j->matsz) { j->bad_size = at; j->fallback |= FB_STALE; return; }
        const uint8_t* np = mat + at; const uint8_t* op = old ? old + at : NULL;
        if (op && k_cmp[type] && same_w(np, op, k_cmp[type])) continue;
        const uint32_t k = type % 6u;
        v4 r[3];
        int nr = 1;
        if (k <= 3) {
            uint8_t t[16] = { 0 };                              /* past the material's end: 0 (the SPU took leftovers; no shader reads them) */
            const uint32_t in = j->matsz - at >= 16u ? 16u : j->matsz - at;
            memcpy(t, np, in);
            r[0] = vLD(t);
            if ((e & 0x8000u) && (k == 0 || k == 2)) r[0] = vLINEAR(k == 0 ? vL(r[0], 0) : _mm_shuffle_ps(r[0], r[0], _MM_SHUFFLE(2, 2, 1, 0)));
            else if (in < 16u && type < 6 && !j->pc) {
                room(j, 24);
                W(j, (5u << 18) | 0x1EFC); W(j, (uint32_t)slot);
                for (uint32_t q = 0; q < 4; q++) if (4 * q < in) W(j, R32(t + 4 * q)); else W_dc(j, 0);
                continue;
            }
        } else if (k == 4) {
            r[0] = v3S(RF(np), RF(np + 4), 0, 1.0f); r[1] = v3S(RF(np + 8), RF(np + 12), 0, 1.0f); nr = 2;
        } else {
            for (int q = 0; q < 3; q++) r[q] = v3S(RF(np + 12 * q), RF(np + 12 * q + 4), RF(np + 12 * q + 8), 1.0f);
            nr = 3;
        }
        if (type < 6) emit_raw(j, slot, r, nr); else fp_rows(j, slot, r, nr, matid);
    }
}

/* 0x47E8: one animation axis, a hold/loop timeline of a frames, b rate, c, d length */
static float f_axis(float a, float b, float c, float d)
{
    const int run = d >= 30.0f && b >= 0.0f;
    const float s = (run ? 0.0f : fDIV(c, d)) + b, q = fDIV(a, s);
    const int small = q < 8388608.0f && q > -8388608.0f;
    const float t = small ? (float)(int32_t)q : q, t1 = small ? (float)((int32_t)q - 1) : q;
    const float f = t > q ? t1 : t;
    const float hi = f * c, lo = run ? 0.0f : d * ((-1.0f - f) * b + a);
    return hi > lo ? hi : lo;
}
/* 0x48C8: both axes of a two-phase timeline */
static void f_axes(float a, float b, float c, float d, float e, float f, float g, float* A, float* B)
{
    const float p = fDIV(c, d) + b, r = fDIV(f, g) + e, per = p + r;
    const float n = fTRUNC(fDIV(a, per)), n1 = n + 1.0f, pn = per * n;
    const int late = p + pn > a, early = per * n1 > a;
    *A = (late || !early) ? f_axis(a - r * n, b, c, d) : c * n1;
    *B = (!(pn > a) && late) ? f * n : f_axis(a - p * n1, e, f, g);
}
/* 0x4A60: a scrolling UV offset: the rates, whether the object's own phase (E[1]) counts, the hold times, the time at
 * IN+0x160 (objects with E[2]) */
static void f_uv(J* j, const uint8_t* E, float d0, float d1, int phase, float d3, float d4, float d5, float* ox, float* oy)
{
    const float a0 = d0 < 0.0f ? -d0 : d0, a1 = d1 < 0.0f ? -d1 : d1;
    const uint32_t e1 = E[1];
    const float s0 = phase ? (float)e1 * (1.0f / 256.0f) : 0.0f, s1 = phase ? (float)((e1 << 4) + (e1 >> 4)) * (1.0f / 256.0f) : 0.0f;
    const float tt = E[2] ? RF(IN + 0x160) : 0.0f;
    const float u0 = a0 == 0.0f ? 0.0f : fDIV(s0 * (d3 + fRCP(a0)), d4), w0 = a1 == 0.0f ? 0.0f : fDIV(s1 * (d3 + fRCP(a1)), d5);
    const float u = u0 + tt, w = w0 + tt;
    float x, y;
    if (d3 == 0.0f) { x = a0 * u; y = a1 * w; }
    else if (a0 == 0.0f) { x = 0.0f; y = f_axis(w, d3, d5, a1); }
    else if (a1 == 0.0f) { x = f_axis(u, d3, d4, a0); y = 0.0f; }
    else f_axes(w0 + u, d3, d4, a0, d3, d5, a1, &x, &y);
    if (d0 < 0.0f) x = -x;
    if (d1 < 0.0f) y = -y;
    *ox = x - fTRUNC(x); *oy = y - fTRUNC(y);
}
/* 0x4158: the object's own matrix of this material (64-byte records {key, 3 x 3 floats}; key -1 = any material) */
static const uint8_t* f_extra(const uint8_t* extra, uint32_t nx, uint32_t key)
{
    const uint8_t* hit = NULL;
    for (uint32_t q = 0; q < nx && extra; q++) {
        const uint32_t k = R32(extra + 64 * q);
        if (k == key) return extra + 64 * q;
        if (k == 0xFFFFFFFFu) hit = extra + 64 * q;
    }
    return hit;
}
static inline void mat33(const uint8_t* s, v4 m[3])      /* the 9 floats at s + 4; none: the unit matrix */
{
    if (!s) { m[0] = v3S(1, 0, 0, 0); m[1] = v3S(0, 1, 0, 0); m[2] = v3S(0, 0, 1, 0); return; }
    for (int r = 0; r < 3; r++) m[r] = v3S(RF(s + 4 + 12 * r), RF(s + 8 + 12 * r), RF(s + 12 + 12 * r), 0);
}
/* a 44-byte texture descriptor into unit u whole; `fix` = op 14's address mode */
static void f_texunit(J* j, int u, const uint8_t* t, int fix)
{
    uint32_t a = R32(t + 8);
    if (fix) a = (a & 0xFF0FFFFFu) | 0x00700000u;
    room(j, 60);
    const uint32_t tw[8] = { R32(t), R32(t + 4), a, R32(t + 12), R32(t + 16), R32(t + 20), R32(t + 24), R32(t + 28) };
    MN(j, 0x1A00 + 32 * (uint32_t)u, 8, tw);
    M1(j, 0x1840 + 4 * (uint32_t)u, R32(t + 32)); M1(j, 0x0B00 + 4 * (uint32_t)u, R32(t + 36)); M1(j, 0x1D00 + 4 * (uint32_t)u, R32(t + 40));
}
static inline v4 cell_of(uint32_t f, uint32_t a, uint32_t b, float* y)  /* frame f of an a x b sheet: (column / a, row / b) */
{
    const float x = fDIV((float)(f % a), (float)a); *y = fDIV((float)(f / a), (float)b);
    return v3S(x, *y, *y, *y);
}
/* 0x7C58: the material's animated constants, per object: up to 20 ops, their numbers one after the other in the material */
static void f_ops(J* j, const uint8_t* mat, const uint8_t* E, const uint8_t* extra, uint32_t nx)
{
    static const uint8_t k_len[15] = { 24, 32, 12, 24, 4, 8, 12, 16, 4, 32, 4, 40, 4, 4, 4 };
    uint32_t nops = R32(IN1 + 0xC0);
    if (nops > 20) nops = 20;
    const uint32_t ntex = R32(IN1 + 0xB4);
    if (!mat || ntex > 16 || R32(IN1 + 0xB8) > 0x100) { j->fallback |= FB_STALE; return; }
    const uint8_t* d = mat + 8 + 44 * ntex + 4 * R32(IN1 + 0xB8);
    const int sA4 = S16(IN1 + 0xA4), sA6 = S16(IN1 + 0xA6), sA8 = S16(IN1 + 0xA8), sAA = S16(IN1 + 0xAA), sAC = S16(IN1 + 0xAC);
    const int sAE = S16(IN1 + 0xAE), sB0 = S16(IN1 + 0xB0);
    for (uint32_t i = 0; i < nops; i++) {
        const uint32_t op = R32(IN1 + 0xC4 + 4 * i);
        if (op > 14) continue;
        if (!inmat(j, mat, d, k_len[op])) return;
        const uint8_t* const q = d; d += k_len[op];
        float x, y;
        switch (op) {
        case 0:                                         /* scrolling UVs */
            if (sA4 == -1) break;
            f_uv(j, E, RF(q), RF(q + 4), R32(q + 8) & 1, RF(q + 12), RF(q + 16), RF(q + 20), &x, &y);
            emit_v(j, sA4, v3S(x, y, 0, 0));
            break;
        case 1: {                                       /* the same in whole steps of a d[6] x d[7] grid */
            if (sA4 == -1) break;
            const float g = fRCP(RF(q + 24)), h = fRCP(RF(q + 28));
            f_uv(j, E, g * RF(q), h * RF(q + 4), R32(q + 8) & 1, RF(q + 12), RF(q + 16), RF(q + 20), &x, &y);
            x = g * fTRUNC(fDIV(g * 0.5f + x, g)); y = h * fTRUNC(fDIV(h * 0.5f + y, h));
            emit_v(j, sA4, v3S(x, y, 0, 0));
            break; }
        case 2:                                         /* without hold times */
            if (sA4 == -1) break;
            f_uv(j, E, RF(q), RF(q + 4), R32(q + 8) & 1, 0.0f, 1.0f, 1.0f, &x, &y);
            emit_v(j, sA4, v3S(x, y, 0, 0));
            break;
        case 3: {                                       /* swinging: turned, scaled and moved by three sines */
            if (sA4 == -1) break;
            const float t = RF(IN + 0x160) * 6.28318501f;
            float s1, s2, s3, sn, cs, c_;
            fSINCOS(t * RF(q + 4), &s1, &c_); fSINCOS(t * RF(q + 12), &s2, &c_); fSINCOS(t * RF(q + 20), &s3, &c_);
            fSINCOS(RF(q) * s1, &sn, &cs);
            const float sc = RF(q + 8) * s2 + 1.0f, tr = RF(q + 16) * s3;
            const v4 r[2] = { v3S(cs * sc, -sn * sc, tr, 0), v3S(sn * sc, cs * sc, tr, 0) };
            emit_rows(j, sA4, r, 2);
            break; }
        case 4: case 14: {                              /* texture d[0] of the pass's own to unit A6 */
            const uint32_t idx = R32(q);
            if (sA6 < 0 || j->tex194 == idx) break;
            j->tex194 = idx;
            if (idx > 6) { j->fallback |= FB_OP4; return; }     /* past the 7 descriptors in IN */
            f_texunit(j, sA6, IN + 0x24C + 44 * idx, op == 14);
            if (sAC >= 0) emit_v(j, sAC, v3S(R32(IN + 0x2FC + 4 * idx) == 1 ? 1.0f : 0.0f, 0, 0, 0));
            break; }
        case 5: {                                       /* the sheet cell of frame E[1] */
            const uint32_t a = R32(q), b = R32(q + 4);
            if (sA8 < 0 || a * b == 0) break;           /* (the SPU halts on a 0) */
            const v4 v = cell_of(E[1] % (a * b), a, b, &y);
            if (vX(v) == j->op5cache[0] && y == j->op5cache[1]) break;
            j->op5cache[0] = vX(v); j->op5cache[1] = y;
            emit_v(j, sA8, v);
            break; }
        case 6: {                                       /* a colour through the object's own matrix */
            if (sAA < 0) break;
            v4 m[3]; mat33(f_extra(extra, nx, R32(mat)), m);
            const v4 v = vF(m[2], vK(RF(q + 8)), vF(m[1], vK(RF(q + 4)), vM(m[0], vK(RF(q)))));
            emit_v(j, sAA, _mm_max_ps(_mm_min_ps(v, vK(1.0f)), _mm_setzero_ps()));
            break; }
        case 7: {                                       /* a sheet played at a rate between d[0] and d[1], from a phase, both by E[1] */
            if (sA4 < 0) break;
            const float t = (float)E[1] * 0.00392156839f, w = RF(q + 8), h = RF(q + 12);
            const float rate = (t * (RF(q + 4) - RF(q)) + RF(q)) * RF(IN + 0x170);
            if (!(w >= 1.0f && w < 65536.0f && h >= 1.0f && h < 32768.0f)) break;    /* (the SPU halts on a 0) */
            const int32_t a = (int32_t)w, b = (int32_t)h, ab = a * b;
            const float ff = t * (w * h) + rate;
            const int32_t f = (int32_t)(ff < 2147483520.0f && ff > -2147483520.0f ? ff : 0.0f) % ab;
            emit_v(j, sA4, v3S(fDIV((float)(f % a), w), fDIV((float)(f / b), h), 0, 0));
            break; }
        case 8: {                                       /* a colour of the pass: 1 = the grey at IN+0x184, 2 = the colour at IN+0x180 */
            if (sAC < 0) break;
            uint32_t c = 0xFFFFFFFFu; const uint32_t which = R32(q);
            if (which == 1) {
                const float g = RF(IN + 0x184) * 255.0f + 0.5f;
                const uint32_t k = g > 0.0f ? (g < 4294967040.0f ? (uint32_t)(int64_t)g & 255u : 255u) : 0u;
                c = k << 24 | k << 16 | k << 8 | 255u;
            } else if (which == 2) c = R32(IN + 0x180);
            emit_v(j, sAC, vM(v3S((float)(c >> 24), (float)(c >> 16 & 255), (float)(c >> 8 & 255), (float)(c & 255)), vK(0.00392156839f)));
            break; }
        case 9: {                                       /* op 5's cell, and which of three rows the object's kind (E[7]) takes */
            const uint32_t a = R32(q), b = R32(q + 4);
            if (sA8 < 0 || a * b == 0) break;
            emit_v(j, sA8, cell_of(E[1] % (a * b), a, b, &y));
            if (sAC < 0) break;
            const uint32_t kind = E[7] & 15u;
            const float inv = fRCP((float)(int32_t)R32(q + 8));
            const float row = kind == 1 ? (float)(int32_t)R32(q + 16) : kind == 2 ? (float)(int32_t)R32(q + 20) : kind == 4 ? (float)(int32_t)R32(q + 24) : 0.0f;
            const float r9 = fDIV(row * inv, (float)(int32_t)b);
            emit_v(j, sAC, R32(q + 8) == R32(q + 12) ? v3S(inv, r9, inv, r9) : v3S(inv, r9, 1.0f, 0));
            break; }
        case 10: {                                      /* three textures of the material from d[0] on (+3 for kind 4) */
            if (sA4 < 0) break;
            const uint32_t idx = R32(q) + ((E[7] & 15u) == 4 ? 3u : 0u);
            const int un[3] = { sA4, sA6, sAC };
            if (idx > 64) { j->bad_size = idx; j->fallback |= FB_STALE; return; }
            if (!inmat(j, mat, mat + 8 + 44 * idx, 132)) return;
            for (int k = 0; k < 3; k++) f_texunit(j, un[k] & 15, mat + 8 + 44 * (idx + (uint32_t)k), 0);
            break; }
        case 11: {                                      /* a 3 x 3 matrix: the material's, or (flag) the object's own */
            if (sAE < 0 && sB0 < 0) break;
            const int own = R32(q) != 0;
            v4 m[3]; mat33(own ? f_extra(extra, nx, R32(mat)) : q, m);
            if (sAE >= 0) emit_rows(j, sAE, m, 3);
            if (sB0 >= 0) fp_rows(j, sB0, m, 3, own ? 0u : R32(E + 12));
            break; }
        case 12: {                                      /* a phase: rate x time + E[1] / 256, its fraction */
            if (sAC < 0) break;
            x = RF(q) * RF(IN + 0x160) + (float)E[1] * (1.0f / 256.0f);
            x = x < 1048576.0f && x > -1048576.0f ? x - fTRUNC(x) : 0.0f;
            emit_v(j, sAC, v3S(x, 0, 0, 0));
            break; }
        default: break;                                 /* 13: nothing */
        }
        if (j->fallback) return;
    }
}

/* ---- the object's matrices ---- */
static void object_matrix(J* j, v4 M[4], const uint8_t* rec, const uint8_t* T, const uint8_t* S)
{
    const v4 T0 = vLD(T), T1 = vLD(T + 16), T2 = vLD(T + 32);
    const v4 S0 = vLD(S), S1 = vLD(S + 16), S2 = vLD(S + 32), S3 = vLD(S + 48);
    const v4 A0 = vFG(S2, vL(T2, 0), vFG(S1, vL(T1, 0), vM(S0, vL(T0, 0))));
    const v4 A1 = vFG(S2, vL(T2, 1), vFG(S1, vL(T1, 1), vM(S0, vL(T0, 1))));
    const v4 A2 = vFG(S2, vL(T2, 2), vFG(S1, vL(T1, 2), vM(S0, vL(T0, 2))));
    const v4 A3 = vA(vFG(S2, vL(T2, 3), vFG(S1, vL(T1, 3), vM(S0, vL(T0, 3)))), S3);
    const v4 sk = vM(vK(RF(rec + 0x34)), vLD(IN + 0x340));
    M[0] = vM(A0, vL(sk, 0)); M[1] = vM(A1, vL(sk, 1)); M[2] = vM(A2, vL(sk, 2));
    v4 m3 = vA(A3, vFG(A2, vK(RF(rec + 0x30)), vFG(A1, vK(RF(rec + 0x2C)), vM(A0, vK(RF(rec + 0x28))))));
    if (IN1[0x178]) m3 = vS(m3, vLD(IN + 0xC0));
    M[3] = vXYZ1(m3);
}
static inline int m_changed(J* j, const v4 M[4])     /* xyz of the 4 rows against the last object's; kept when they differ */
{
    int same = 7;
    for (int r = 0; r < 4; r++) same &= _mm_movemask_ps(_mm_cmpeq_ps(M[r], j->prevM[r]));
    if (same == 7) return 0;
    for (int r = 0; r < 4; r++) j->prevM[r] = M[r];
    return 1;
}
static void f_mvp(J* j, const v4 M[4])               /* slot 1: M (w = 0, 0, 0, 1) x the view-projection at IN+0x80 */
{
    const v4 P0 = vLD(IN + 0x80), P1 = vLD(IN + 0x90), P2 = vLD(IN + 0xA0), P3 = vLD(IN + 0xB0);
    v4 r[4];
    for (int i = 0; i < 4; i++) r[i] = vFG(P2, vL(M[i], 2), vFG(P1, vL(M[i], 1), vM(P0, vL(M[i], 0))));
    r[3] = vA(r[3], P3);
    emit_rows(j, SLOT(1), r, 4);
}
static inline v4 unit3(v4 v)                         /* xyz normalized, w 0; a 0 stays 0 */
{
    const float l = vDOT3(v, v);
    return l > 1e-30f ? vXYZ0(vM(v, vK(fRCP(fSQRT(l))))) : _mm_setzero_ps();
}
/* slot 11: the three directions at IN+0xD0 in object space, normalized */
static void f_kind11(J* j, const v4 I[4], int neg01)
{
    const v4 sg = vK(((IN1[0x179] != 0) ^ (neg01 != 0)) ? -1.0f : 1.0f);
    v4 w[3];
    for (int r = 0; r < 3; r++) {
        const v4 d = vLD(IN + 0xD0 + 16 * r);
        w[r] = unit3(vF(I[2], vL(d, 2), vF(I[1], vL(d, 1), vM(I[0], vL(d, 0)))));
        if (r < 2) w[r] = vM(sg, w[r]);
    }
    emit_rows(j, SLOT(11), w, 3);
}
/* A flat wall with a part of the same object right in front of it, far away: a few depth steps farther than it is, where it
 * is on the screen (../../video/pc_backing.h; GitHub issue 210). The whole matrix grows as seen from the camera, at its
 * origin. What a wall is gets worked out once and kept: by its entry's address, good while its records say the same. */
typedef struct { uint32_t ea, sig, val, chk; } BackSlot;
static BackSlot s_back[16384];
static const uint8_t* back_get(void* user, uint32_t ea, uint32_t size)
{
    J* const j = (J*)user;
    return size - 1u < 0x10000u && ea >= 0x10000u && ea + size > ea && pg_ok(ea) && pg_ok(ea + size - 1u) ? j->vb + ea : NULL;
}
static int backing_on(void)
{
    static int s_on = -1;
    if (__builtin_expect(s_on < 0, 0)) { const char* e = getenv("PS3_PC_BACKING"); s_on = !(e && *e == '0'); }
    return s_on;
}
static __attribute__((noinline)) int f_backing(J* j, const v4 M[4], v4 B[4], uint32_t e_ea, uint32_t h_ea, const uint8_t* E, const uint8_t* rec)
{
    const float d2 = vDOT3(M[3], M[3]);
    if (!backing_on() || !(d2 >= PC_BACKING_FROM * PC_BACKING_FROM && d2 < 1e12f)) return 0;
    const float sc = RF(rec + 0x34), x = (RF(rec + 0x1C) - RF(rec + 0x10)) * sc, y = (RF(rec + 0x20) - RF(rec + 0x14)) * sc, z = (RF(rec + 0x24) - RF(rec + 0x18)) * sc;
    if (!(x < 1.02f || y < 1.02f || z < 1.02f)) return 0;       /* flat along no axis */
    uint32_t w[8]; memcpy(w, E + 4, 12); memcpy(w + 3, rec + 0x10, 20);
    uint32_t sig = h_ea * 0x9E3779B1u;
    for (int k = 0; k < 8; k++) sig = (sig ^ w[k]) * 0x01000193u ^ sig >> 15;
    BackSlot* const c = &s_back[(e_ea >> 4) * 0x9E3779B1u >> 18];
    const uint32_t cea = __atomic_load_n(&c->ea, __ATOMIC_RELAXED), csig = __atomic_load_n(&c->sig, __ATOMIC_RELAXED), cv = __atomic_load_n(&c->val, __ATOMIC_RELAXED);
    uint32_t val = cv;
    if (cea != e_ea || csig != sig || __atomic_load_n(&c->chk, __ATOMIC_RELAXED) != (cea ^ csig ^ cv ^ 0x5A5A5A5Au)) {
        val = pc_backing_of(back_get, j, h_ea, e_ea);
        __atomic_store_n(&c->ea, e_ea, __ATOMIC_RELAXED); __atomic_store_n(&c->sig, sig, __ATOMIC_RELAXED);
        __atomic_store_n(&c->val, val, __ATOMIC_RELAXED); __atomic_store_n(&c->chk, e_ea ^ sig ^ val ^ 0x5A5A5A5Au, __ATOMIC_RELAXED);
    }
    if (!val) return 0;
    /* the camera's side of it: where the camera is along the axis, against the wall, in the object's own numbers */
    const uint32_t a = val >> 2 & 3u;
    const float at = 0.5f * (RF(rec + 0x10 + 4 * a) + RF(rec + 0x1C + 4 * a));
    const int plus = -vDOT3(M[3], M[a]) > at * vDOT3(M[a], M[a]);
    if (!(val & (plus ? PC_BACKING_PLUS : PC_BACKING_MINUS))) return 0;
    const v4 f = vK(1.0f + PC_BACKING_PER_UNIT * fSQRT(d2));
    for (int r = 0; r < 4; r++) B[r] = vM(M[r], f);
    B[3] = vXYZ1(B[3]);
    return 1;
}
/* Is this pass one of the pictures on walls (pc_backing.h)? */
static __attribute__((noinline)) int is_picture(J* j)
{
    const uint8_t* const c = j->vb && IN1[0x178] && SLOT(0) >= 0 && SLOT(1) < 0 && backing_on() ? back_get(j, j->in1_ea - PC_BACKING_CLASS, 0x3Cu) : NULL;
    return c && pc_backing_is_picture(c, j->in1_ea);
}
/* ... then its object comes PC_BACKING_PICTURE depth steps nearer: everything seen from the camera a bit smaller, so nothing moves
 * on the screen */
static __attribute__((noinline)) int f_picture(const v4 M[4], v4 B[4])
{
    const float d2 = vDOT3(M[3], M[3]);
    if (!(d2 > 0.0f && d2 < 1e12f)) return 0;
    const v4 f = vK(pc_backing_picture_scale(fSQRT(d2)));
    for (int r = 0; r < 4; r++) B[r] = vM(M[r], f);
    B[3] = vXYZ1(B[3]);
    return 1;
}
/* 0xBDD8 / 0xFC80: the matrices of types 0 and 1 */
static void f_matrices(J* j, const v4 M[4])
{
    if (!m_changed(j, M)) return;
    if (SLOT(0) >= 0) emit_rows(j, SLOT(0), M, 4);
    if (SLOT(1) >= 0) f_mvp(j, M);
    v4 I[4], N[3];
    if (SLOT(2) >= 0 || SLOT(10) >= 0 || SLOT(11) >= 0) vINV(M, I, N);
    if (SLOT(2) >= 0) emit_rows(j, SLOT(2), N, 3);
    if (SLOT(3) >= 0) {
        const v4 r[3] = { vNORM(vXYZ0(M[0])), vNORM(vXYZ0(M[1])), vNORM(vXYZ0(M[2])) };
        emit_rows(j, SLOT(3), r, 3);
    }
    if (SLOT(10) >= 0) emit_v(j, SLOT(10), vPT(I, vLD(IN + 0x110)));      /* the point IN+0x110 in object space */
    if (SLOT(11) >= 0) f_kind11(j, I, 1);
}
/* 0xB010: the matrices of types 2 and 3 and the polygon offset; returns whether the offset is on */
static int f_matrices_z(J* j, const v4 M[4], const uint8_t* E)
{
    if ((SLOT(11) >= 0 || SLOT(1) >= 0) && m_changed(j, M)) {
        if (SLOT(1) >= 0) f_mvp(j, M);
        if (SLOT(11) >= 0) { v4 I[4]; vINV(M, I, NULL); f_kind11(j, I, 0); }
    }
    if ((E[0] & IN1[0x10F] & 4) && IN[0x153] == 0) {
        reg1(j, 0x0A68, 1);
        room(j, 12); { const uint32_t po[2] = { F1, 0x44FA0000 }; MN(j, 0x0A78, 2, po); }
        return 1;
    }
    return 0;
}
/* 0x18720: the record's box (+0x10 .. +0x24) through M */
static inline void f_box(const v4 M[4], const uint8_t* rec, v4* mn, v4* mx)
{
    const v4 lo = v3S(RF(rec + 0x10), RF(rec + 0x14), RF(rec + 0x18), 0), hi = v3S(RF(rec + 0x1C), RF(rec + 0x20), RF(rec + 0x24), 0);
    const v4 c = vM(vA(lo, hi), vK(0.5f)), h = vS(hi, c);
    const v4 w = vPT(M, c), e = vF(vL(h, 2), vABS(M[2]), vF(vL(h, 0), vABS(M[0]), vM(vL(h, 1), vABS(M[1]))));
    *mn = vS(w, e); *mx = vA(w, e);
}
static inline int box_hits(v4 amn, v4 amx, v4 bmn, v4 bmx)
{
    return (_mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(amx, bmn), _mm_cmpgt_ps(bmx, amn))) & 7) == 7;
}
/* IN1[9]: an object whose box meets the previous one's waits for the GPU (0x51D8: idle, then 0x1FD8) */
static void f_overlap(J* j, const v4 M[4], const uint8_t* rec)
{
    v4 mn, mx;
    f_box(M, rec, &mn, &mx);
    if (box_hits(j->box[0], j->box[1], mn, mx)) { reg1(j, 0x0110, 0); reg1(j, 0x1FD8, 1); j->rec[6]++; }
    j->box[0] = mn; j->box[1] = mx;
}
/* type 0, slot 43: the distance fade; 0 = faded out, not drawn */
static int f_fade43(J* j, const v4 M[4])
{
    const float n = RF(IN + 0x330), f = RF(IN + 0x334), t = fC01(fDIV(f - vLEN3(M[3]), f - n));
    if (t < 9.99999975e-5f) return 0;
    fp_set(j, SLOT(43), vK(t), 0);
    return 1;
}
/* type 0: per-object vectors from E, H and IN by slots 12, 4, 17, 13, 14 and the box of 45 (44) */
static void f_side(J* j, const uint8_t* E, const uint8_t* H, const v4 M[4], const uint8_t* rec)
{
    const float e2 = (float)E[2] * (1.0f / 64.0f);
    if (SLOT(12) >= 0) {                               /* y..w: the SPU's stale stack quad (don't-care) */
        if (j->pc) emit_v(j, SLOT(12), v3S(e2, 0, 0, 0));
        else {
            room(j, 24);
            W(j, (5u << 18) | 0x1EFC); W(j, (uint32_t)SLOT(12));
            W(j, UF(e2)); W_dc(j, 0); W_dc(j, 0); W_dc(j, 0);
        }
    }
    if (SLOT(4) >= 0) emit_v(j, SLOT(4), (E[0] & 1) ? v3S(1.0f, -e2, -e2, -e2) : e2 == 1.0f ? v3S(0, 1.0f, 0, 0) : v3S(-1.0f, e2, e2, e2));
    if (SLOT(17) >= 0) emit_v(j, SLOT(17), vK((float)E[1] * (1.0f / 256.0f)));
    if (SLOT(13) >= 0) {                               /* sprite-sheet cell of frame H[8] in an a x b grid */
        const uint32_t a = R32(IN + 0x240), b = R32(IN + 0x244), ab = a * b;
        if (ab) {                                      /* (the SPU halts on a 0) */
            const uint32_t fr = R32(H + 8) % ab;
            const float ia = fRCP((float)(int32_t)a), ib = fRCP((float)(int32_t)b);
            emit_v(j, SLOT(13), v3S(ia * (float)(fr % a), ib * (float)(fr / a), ia, ib));
            if (SLOT(14) >= 0) emit_v(j, SLOT(14), v3S(RF(IN + 0x248), RF(H + 4), 0, 0));
        }
    }
    if (SLOT(45) >= 0) {                               /* the record's box as a matrix, its inverse, and the depths it spans */
        const v4 lo = v3S(RF(rec + 0x10), RF(rec + 0x14), RF(rec + 0x18), 1.0f);
        const v4 X[4] = { vM(M[0], vK(RF(rec + 0x1C) - RF(rec + 0x10))), vM(M[1], vK(RF(rec + 0x20) - RF(rec + 0x14))),
                          vM(M[2], vK(RF(rec + 0x24) - RF(rec + 0x18))), vPT(M, lo) };
        v4 I[4], t[3];
        if (SLOT(44) >= 0) fp_rows(j, SLOT(44), X, 3, 0);
        vINV(X, I, NULL); vT3(I, t);
        fp_rows(j, SLOT(45), t, 3, 0);
        const v4 dir = vLD(IN + 0x120); const float n = RF(IN + 0x130), f = RF(IN + 0x134);   /* 0x4ED8 */
        const float d0 = vDOT3(dir, vS(X[3], vLD(IN + 0x110))), dx = vDOT3(dir, X[0]), dy = vDOT3(dir, X[1]), dz = vDOT3(dir, X[2]);
        float mn = 1.0f, mx = 0.0f;
        for (int c = 0; c < 8; c++) {
            float d = d0 + (c & 1 ? dx : 0.0f) + (c & 2 ? dy : 0.0f) + (c & 4 ? dz : 0.0f);
            d = n > d ? n : d > f ? f : d;
            const float z = fDIV(d * (n + f) + f * (n * -2.0f), d * (f - n)) * 0.5f + 0.5f;
            mx = z > mx ? z : mx; mn = mn > z ? z : mn;
        }
        room(j, 12); { const uint32_t db[2] = { UF(mn), UF(mx) }; MN(j, 0x0384, 2, db); }
    }
}
/* types 0 and 1, slots 5..7: the object's tint by its distance (0x7AA0, 0x5F38) */
static void f_tint(J* j, const uint8_t* H, const v4 M[4], const uint8_t* rec)
{
    if (SLOT(5) < 0 && SLOT(6) < 0 && SLOT(7) < 0) return;
    v4 col = _mm_setzero_ps(); float w = 0.0f;
    if (R32(H + 8) | R32(H + 12)) {
        float dist;
        if (R32(rec + 4) & 0x100u) {                   /* a skinned object: the place of its bone H[2] */
            const uint8_t* b = G(j, R32(H + 4) + 48u * H[2], 48);
            if (j->fallback) return;
            dist = vLEN3(vS(vA(vLD(IN + 0x100), vLD(IN + 0xC0)), v3S(RF(b + 12), RF(b + 28), RF(b + 44), 0)));
        } else dist = vLEN3(M[3]);
        float n = RH(H + 0x10), f = RH(H + 0x12);
        if (f - n == 0.0f) { n = RF(IN + 0x230); f = RF(IN + 0x234); }
        const float t = f - n >= 9.99999975e-5f ? fC01(fDIV(dist - n, f - n)) : dist > n ? 1.0f : 0.0f;
        const v4 k = vK(0.00392156839f);
        const v4 a = vM(v3S(H[8], H[9], H[10], H[11]), k), b = vM(v3S(H[12], H[13], H[14], H[15]), k);
        const v4 c = vF(vS(b, a), vK(t), a); const float s = (float)H[3] * 0.00392156839f;
        col = vM(c, vK(s * 4.0f)); w = vLANE(c, 3) * s;
    }
    if (SLOT(5) >= 0) emit_v(j, SLOT(5), col);
    if (SLOT(6) >= 0) emit_v(j, SLOT(6), vLINEAR(col));
    if (SLOT(7) >= 0) emit_v(j, SLOT(7), v3S(w, 0, 0, 0));
}
/* types 0 and 1, slots 8 and 9 (0xA4A8): the light the pass's small lights (IN+0x350 of them, 64 bytes each) leave at the
 * object: the mean place of it by brightness, and its colour; none past 2000 units */
static int f_lamps_load(J* j)
{
    uint32_t n = R32(IN + 0x350);
    j->nlamp = 0; j->lamps_have = 1;
    if ((int32_t)n <= 0) return 1;
    if (n > 48) n = 48;
    if (!j->ext[1]) { j->bad_size = 0xFA; j->fallback |= FB_STALE; return 0; }
    const uint8_t* t = G(j, j->ext[1], 64 * n);
    if (j->fallback) return 0;
    if (!j->lamp) { j->lamp = (Lamp*)_mm_malloc(48 * sizeof(Lamp), 16); if (!j->lamp) { j->fallback |= FB_MEM; return 0; } }
    for (uint32_t i = 0; i < n; i++, t += 64) {
        Lamp* l = &j->lamp[i];
        l->pos = v3S(RF(t), RF(t + 4), RF(t + 8), RF(t + 8)); l->col = v3S(RH(t + 12), RH(t + 14), RH(t + 16), RH(t + 16));
        l->kind = R32(t + 0x14); l->side = R32(t + 0x18);
        l->n = RH(t + 0x20); l->f = RH(t + 0x22); l->c0 = RH(t + 0x24); l->c1 = RH(t + 0x26);
        if (l->kind == 2) l->dir = v3S(RH(t + 0x28), RH(t + 0x2A), RH(t + 0x2C), RH(t + 0x2E));
        else if (l->kind == 3) {
            l->ax[0] = v3S(RH(t + 0x20), RH(t + 0x22), RH(t + 0x24), 0); l->ax[1] = v3S(RH(t + 0x26), RH(t + 0x28), RH(t + 0x2A), 0);
            l->ax[2] = v3S(RH(t + 0x2C), RH(t + 0x2E), RH(t + 0x30), 0); l->ext = v3S(RH(t + 0x32), RH(t + 0x34), RH(t + 0x36), 0);
            l->rad = RH(t + 0x38);
            const v4 b[4] = { l->ax[0], l->ax[1], l->ax[2], vXYZ1(l->pos) };
            vINV(b, l->inv, NULL);
        }
    }
    j->nlamp = n;
    return 1;
}
static void f_lamps(J* j, const uint8_t* E, const v4 M[4])
{
    if (SLOT(8) < 0 && SLOT(9) < 0) return;
    if (!j->lamps_have && !f_lamps_load(j)) return;
    v4 sum = _mm_setzero_ps(), at = sum; float lum = 0.0f;
    const float fade = fC01((2000.0f - vLEN3(vS(vLD(IN + 0x100), M[3]))) * 0.001f);
    const uint32_t two = E[0] >> 7, n = fade > 0.0f ? j->nlamp : 0u;
    for (uint32_t i = 0; i < n; i++) {
        const Lamp* l = &j->lamp[i];
        if (l->side && (l->side == 2u) != (two != 0u)) continue;
        float k = 1.0f;
        if (l->kind == 1 || l->kind == 2) {
            const v4 d = vS(M[3], l->pos); const float d2 = vDOT3(d, d), r = fSQRT(d2);
            const float w = l->f - l->n, t = w >= 9.99999975e-5f ? fC01(fDIV(r - l->n, w)) : r > l->n ? 1.0f : 0.0f;
            if (t >= 1.0f) continue;
            if (l->kind == 2) {
                const v4 u = d2 > 1e-30f ? vM(d, vK(fRCP(r))) : l->dir;
                k = fC01(fDIV(l->c1 - vDOT3(u, l->dir), l->c1 - l->c0));
            }
            k *= 1.0f - t; k *= k;
        } else if (l->kind == 3) {
            v4 p = _mm_min_ps(vPT(l->inv, M[3]), l->ext); p = _mm_max_ps(p, vNEG(l->ext));
            const v4 w = vA(vF(l->ax[2], vL(p, 2), vF(l->ax[1], vL(p, 1), vM(l->ax[0], vL(p, 0)))), l->pos);
            k = 1.0f - fC01(fDIV(vLEN3(vS(w, M[3])), l->rad)); k *= k;
        }
        const v4 c = vM(l->col, vK(k));
        const float y = vDOT3(c, v3S(0.212599993f, 0.715199947f, 0.0721999928f, 0));
        sum = vA(sum, c); at = vF(l->pos, vK(y), at); lum += y;
    }
    if (SLOT(8) >= 0) emit_v(j, SLOT(8), lum > 0.0f ? vM(at, vK(fRCP(lum))) : _mm_setzero_ps());
    if (SLOT(9) >= 0) emit_v(j, SLOT(9), vM(sum, vK(fade)));
}
/* 0x5B60: vertex attribute 0 format */
static void f_vfmt(J* j, uint32_t id)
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
static void f_draw(J* j, const uint8_t* rec)
{
    const uint8_t* L = IN1 + 0xD8;
    if (j->vfmt != R32(rec + 0x4C)) { f_vfmt(j, R32(rec + 0x4C)); j->vfmt = R32(rec + 0x4C); }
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
            J4_ASSERT(c->nops <= c->cap && c->nloc < c->loccap);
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
/* ---- pass type 4 (0xC368): the lights, one draw of a light's volume per object ------------------------------------- */
/* the pass's view and projection, once a job */
static void view_load(J* j)
{
    if (j->view_have) return;
    const v4 VP[4] = { vLD(IN + 0x80), vLD(IN + 0x90), vLD(IN + 0xA0), vLD(IN + 0xB0) };
    const v4 P[4] = { vLD(IN + 0x40), vLD(IN + 0x50), vLD(IN + 0x60), vLD(IN + 0x70) };
    v4 a, b, c, d, ip[4], V[4];
    vINV44(VP, j->ivp); vINV44(P, ip); vMUL44(V, VP, ip);
    a = V[0]; b = V[1]; c = V[2]; d = V[3];
    _MM_TRANSPOSE4_PS(a, b, c, d);
    j->vz = c; j->pz = P[2]; j->pw = P[3];
    j->view_have = 1;
}
/* a view depth's window depth */
static inline float ndc_z(const J* j, float z)
{
    const v4 c = vF(j->pz, vK(z), j->pw);
    return fDIV(vLANE(c, 2) * 0.5f, vLANE(c, 3)) + 0.5f;
}
/* 0x18B50: the fog at p between the camera and it: 64 x 36 texels of four depths each (table A), and a curve over them */
static float f_fog_a(J* j, v4 p)
{
    const uint8_t* F = IN + 0x190;
    if (!j->fog) {
        if (!j->ext[0]) { j->bad_size = 0xFB; j->fallback |= FB_STALE; return 0.0f; }
        j->fog = G(j, j->ext[0], 9216);
        if (j->fallback) return 0.0f;
    }
    const float d = vDOT3(p, vLD(F));
    const v4 q = vF(vLD(F + 0x30), vL(p, 2), vF(vLD(F + 0x20), vL(p, 1), vM(vLD(F + 0x10), vL(p, 0))));
    const float w = vLANE(q, 3);
    float u = fDIV(vX(q), w) * 0.5f + 0.5f, v = fDIV(vLANE(q, 1), w) * -0.5f + 0.5f;
    u = u > 0.0078125f ? u : 0.0078125f; u = u < 0.9921875f ? u : 0.9921875f;
    v = v > 0.0138888881f ? v : 0.0138888881f; v = v < 0.986111104f ? v : 0.986111104f;
    const uint8_t* t = j->fog + 4 * ((int)(v * 36.0f) * 64 + (int)(u * 64.0f));
    const v4 k = vM(v3S(t[0], t[1], t[2], t[3]), vK(0.00392156839f));
    v4 s = vM(vS(vK(d), vLD(F + 0x50)), vLD(F + 0x60));
    s = vM(k, _mm_max_ps(_mm_min_ps(s, vK(1.0f)), _mm_setzero_ps()));
    const float e = fC01(vSUM3(s) + vLANE(s, 3));
    return fC01(RF(F + 0x70) + RF(F + 0x74) * e + RF(F + 0x78) * (e * e));
}
/* 0x18CB8: the plain distance fog */
static float f_fog_b(J* j, v4 p)
{
    const uint8_t* F = IN + 0x190;
    const float e = fC01(vDOT3(p, vLD(F)) * RF(F + 0x84) + RF(F + 0x80)) * RF(F + 0x88);
    return fC01(RF(F + 0x8C) + RF(F + 0x90) * e + RF(F + 0x94) * (e * e));
}
/* 0x72B0: a light far enough to be a point of light: 1 = not drawn (hidden by its mask, or its point stored) */
static int f_point(J* j, const v4 M[4], const uint8_t* mat, const uint8_t* rec, v4 col)
{
    if (((int32_t)R32(rec + 0xA4) >> (R32(IN + 0x354) & 31u)) & 1) return 1;
    if (!IN1[0x0B] || R32(rec + 0x54)) return 0;
    const int two = IN1[0x0C] != 0;
    const uint32_t sz = two ? 96u : 48u, i = j->npx;
    uint32_t at = 0;
    if (j->one) {                                       /* one by one, as the SPU job takes them */
        at = j->nj->atomic_add(j->nj, R32(IN + 0x18), sz);
        if (!at || (uint64_t)at + sz > R32(IN + 0x1C)) return 0;
    } else if (i >= j->px_max) return 0;                /* (a second pass: the heap had room for px_max of them) */
    if ((i + 1) * sz > j->px_cap) {
        const uint32_t nc = j->px_cap ? 2 * j->px_cap : 4096u;
        uint8_t* n = (uint8_t*)realloc(j->px, nc);
        if (!n) { j->fallback |= FB_MEM; return 1; }
        j->px = n; j->px_cap = nc;
    }
    float off = 0.0f;
    if (two) {
        const uint8_t* q = mat ? mat + 8 + 44 * R32(IN1 + 0xB4) + 4 * R32(IN1 + 0xA0) : NULL;
        if (R32(IN1 + 0xB4) > 16 || !inmat(j, mat, q, 4)) { j->fallback |= FB_STALE; return 1; }
        off = 0.5f * RF(q);
    }
    const float c = RF(rec + 0x74), r = vLEN3(M[2]) * RF(rec + 0x88);
    const v4 h1 = v3S(r * RF(rec + 0x80), r * RF(rec + 0x84), fRCP(c - RF(rec + 0x70)), c);
    const v4 h2 = _mm_blend_ps(vNORM(vNEG(vXYZ0(M[2]))), vK(RF(rec + 0x7C)), 8);
    const v4 ax = vM(vNORM(vXYZ0(M[1])), vK(off));
    uint8_t* d = j->px + i * sz;
    memset(d, 0, sz);
    if (j->one) P32(d + 0x1C, at);                      /* (px_commit: its address; a field no one reads) */
    for (int k = 0; k <= two; k++, d += 48) {
        const v4 p = !two ? M[3] : k ? vA(M[3], ax) : vS(M[3], ax);
        for (int l = 0; l < 3; l++) P32(d + 4 * l, UF(vLANE(p, l)));
        for (int l = 0; l < 3; l++) P16(d + 0x0C + 2 * l, f_half(UF(vLANE(col, l))));
        P32(d + 0x14, R32(IN1 + 0x10)); P32(d + 0x18, R32(rec + 0x54));
        for (int l = 0; l < 4; l++) { P16(d + 0x20 + 2 * l, f_half(UF(vLANE(h1, l)))); P16(d + 0x28 + 2 * l, f_half(UF(vLANE(h2, l)))); }
    }
    j->npx = i + 1;
    return 1;
}
static void px_commit(J* j)
{
    static const uint8_t dc1[48] = { [0x12] = 1, 1, [0x1C] = 1, 1, 1, 1 };     /* the two fields the SPU job leaves unset */
    const int two = IN1[0x0C] != 0; const uint32_t sz = two ? 96u : 48u;
    uint8_t dc[96]; memcpy(dc, dc1, 48); memcpy(dc + 48, dc1, 48);
    if (j->one) for (uint32_t i = 0; i < j->npx; i++) j->nj->put(j->nj, R32(j->px + i * sz + 0x1C), j->px + i * sz, sz, dc);
    else for (uint32_t at = 0, all = j->npx * sz; at < all; at += 0x4000u)          /* (a PUT moves 16 KB at most; more is dropped) */
        j->nj->put(j->nj, j->px_base + at, j->px + at, all - at < 0x4000u ? all - at : 0x4000u, NULL);
}
/* slots 36 / 37 (0xBE58): the light's projected picture: window position -> its 4 x 4 texture matrix */
static void f_gobo(J* j, const v4 M[4], float tn, float c, float n7C, float f, v4 o[4])
{
    const float nn = n7C * c, nf = f * 0.0199999996f, n = nn > nf ? nn : nf;
    const float it = fRCP(tn), a = fDIV(f + n, f - n), b = fDIV(n * f * -2.0f, f - n);
    v4 X[4], r[4];
    vINV(M, X, NULL);
    for (int k = 0; k < 4; k++) {
        const float x = vX(X[k]) * it, y = vLANE(X[k], 1) * it, zz = -vLANE(X[k], 2), z = zz * a + vLANE(X[k], 3) * b;
        r[k] = v3S(x + zz, y + zz, z, zz + zz);
    }
    v4 e[4];
    vMUL44(e, j->ivp, r);
    o[0] = e[0]; o[1] = e[1]; o[2] = vA(e[2], e[2]); o[3] = vS(e[3], e[2]);
}
/* returns 1 = drawn */
static int f_light(J* j, const v4 M[4], const uint8_t* E, const uint8_t* mat, const uint8_t* rec)
{
    const float near_ = RF(rec + 0x9C) * RF(IN + 0x320), far_ = RF(rec + 0xA0) * RF(IN + 0x324);
    const float fade = fC01(fDIV(far_ - vLEN3(M[3]), far_ - near_)) * ((float)E[2] * (1.0f / 64.0f));
    if (!(fade > 0.0f)) return 0;
    const uint8_t* cw = IN[0x152] ? rec + 0x58 : rec + 0x64;
    v4 col = vM(vLINEAR(v3S(RF(cw), RF(cw + 4), RF(cw + 8), RF(cw + 8))), vK(fade));
    if ((_mm_movemask_ps(_mm_cmpeq_ps(col, _mm_setzero_ps())) & 7) == 7) return 0;
    if (f_point(j, M, mat, rec, col)) return 0;

    if (m_changed(j, M)) {
        if (SLOT(0) >= 0) emit_rows(j, SLOT(0), M, 4);
        if (SLOT(1) >= 0) f_mvp(j, M);
    }
    const float c74 = RF(rec + 0x74), r7C = RF(rec + 0x7C), r84 = RF(rec + 0x84);
    const float rad = vLEN3(M[2]) * RF(rec + 0x88);
    if (SLOT(38) < 0) {
        if (SLOT(15) >= 0) emit_v(j, SLOT(15), col);
        if (SLOT(16) >= 0) fp_set(j, SLOT(16), col, 0);
    }
    if (SLOT(17) >= 0) emit_v(j, SLOT(17), vK((float)E[1] * (1.0f / 256.0f)));
    if (SLOT(18) >= 0 || SLOT(19) >= 0) {               /* where it is, its reach, the depths it spans */
        const float k = IN1[8] ? 1.0f : rad, a = RF(rec + 0x80) * k, b = r84 * k, w = b - a;
        const v4 q = v3S(fRCP(1.0f > w ? 1.0f : w), b, b, b);
        if (SLOT(18) >= 0) {
            emit_v(j, SLOT(18), M[3]);
            if (SLOT(20) >= 0) emit_v(j, SLOT(20), q);
            if (SLOT(22) >= 0) emit_v(j, SLOT(22), vLD(rec + 0x7C));
        } else {
            fp_set(j, SLOT(19), M[3], 0);
            if (SLOT(21) >= 0) fp_set(j, SLOT(21), q, 0);
            if (SLOT(23) >= 0) fp_set(j, SLOT(23), vLD(rec + 0x7C), 0);
        }
        if (!IN1[8]) {
            view_load(j);
            const float z = vSUM3(vM(M[3], j->vz)) + vLANE(j->vz, 3), n = RF(IN + 0x130), f = RF(IN + 0x134);
            float z0 = z - b, z1 = z + b;
            z0 = z0 > f ? f : z0; z0 = z0 > n ? z0 : n; z1 = z1 > f ? f : z1; z1 = z1 > n ? z1 : n;
            float d0 = ndc_z(j, z0), d1 = ndc_z(j, z1);
            d0 = 0.0f > d0 ? 0.0f : d0; d1 = 1.0f > d1 ? d1 : 1.0f;
            reg1(j, 0x0380, 1);
            room(j, 12); { const uint32_t db[2] = { UF(d0), UF(d1) }; MN(j, 0x0384, 2, db); }
        }
    }
    if (SLOT(26) >= 0 || SLOT(27) >= 0) {               /* a cone: its edges and its way */
        const v4 dir = vNORM(vNEG(vXYZ0(M[2])));
        if (SLOT(26) >= 0) {
            emit_v(j, SLOT(26), v3S(fRCP(c74 - RF(rec + 0x70)), c74, c74, c74));
            if (SLOT(28) >= 0) emit_v(j, SLOT(28), dir);
            if (SLOT(30) >= 0) emit_v(j, SLOT(30), vNORM(vXYZ0(M[1])));
        } else {
            fp_set(j, SLOT(27), vLD(rec + 0x70), 0);
            if (SLOT(29) >= 0) fp_set(j, SLOT(29), dir, 0);
            if (SLOT(31) >= 0) fp_set(j, SLOT(31), vNORM(vXYZ0(M[1])), 0);
        }
    }
    const float tn = fDIV(fSQRT(1.0f - c74 * c74), c74);
    if (SLOT(36) >= 0 || SLOT(37) >= 0) {
        v4 o[4];
        view_load(j);
        f_gobo(j, M, tn, c74, r7C, r84, o);
        if (SLOT(36) >= 0) emit_rows(j, SLOT(36), o, 4);
        if (SLOT(37) >= 0) fp_rows(j, SLOT(37), o, 4, 0);
    }
    v4 I[4]; int have_i = 0;
    if (SLOT(24) >= 0 || SLOT(25) >= 0) {               /* a box: the world into it, 0..1, and back */
        vINV(M, I, NULL); have_i = 1;
        const v4 ext = _mm_max_ps(v3S(RF(rec + 0x90), RF(rec + 0x94), RF(rec + 0x98), 1.0f), vK(0.000999999931f));
        const v4 s = _mm_blend_ps(vM(vRCP(ext), vK(0.5f)), vK(1.0f), 8);
        const v4 B[4] = { vM(I[0], s), vM(I[1], s), vM(I[2], s), vA(vM(I[3], s), v3S(0.5f, 0.5f, 0.5f, 0)) };
        v4 bi[4], t0[3], t1[3];
        vINV(B, bi, NULL); vT3(B, t0); vT3(bi, t1);
        if (SLOT(24) >= 0) {
            emit_v(j, SLOT(24), vLD(rec + 0x8C));
            if (SLOT(32) >= 0) emit_rows(j, SLOT(32), t0, 3);
            if (SLOT(34) >= 0) emit_rows(j, SLOT(34), t1, 3);
        } else {
            fp_set(j, SLOT(25), vLD(rec + 0x8C), 0);
            if (SLOT(33) >= 0) fp_rows(j, SLOT(33), t0, 3, 0);
            if (SLOT(35) >= 0) fp_rows(j, SLOT(35), t1, 3, 0);
        }
    }
    if (SLOT(38) >= 0) {                                /* a shaft turned about its axis towards the eye, in the fog */
        if (!have_i) vINV(M, I, NULL);
        const v4 p = vPT(I, vLD(IN + 0x100));
        float th = atan2f(vLANE(p, 1), vX(p)); if (th != th) th = 0.0f;
        float sn, cs; fSINCOS(th, &sn, &cs);
        const float sz = fRCP(r84), sx = fRCP(tn) * sz;
        const v4 S[4] = { v3S(cs * sx, -sn * sx, 0, 0), v3S(sn * sx, cs * sx, 0, 0), v3S(0, 0, sz, 0), v3S(0, 0, 0, 1.0f) };
        const v4 R[3] = { v3S(cs, sn, 0, 0), v3S(-sn, cs, 0, 0), v3S(0, 0, 1.0f, 0) };
        v4 si[4], t[3];
        vINV(S, si, NULL); vT3(si, t);
        emit_rows(j, SLOT(38), S, 3);
        if (SLOT(39) >= 0) emit_rows(j, SLOT(39), t, 3);
        if (SLOT(40) >= 0) emit_v(j, SLOT(40), vPT(S, p));
        if (SLOT(41) >= 0) emit_v(j, SLOT(41), v3S(th, 0, 0, 0));
        if (SLOT(42) >= 0) emit_rows(j, SLOT(42), R, 3);
        if (IN[0x20C]) col = vM(col, vK(1.0f - f_fog_a(j, M[3])));
        if (IN[0x20D]) col = vM(col, vK(1.0f - f_fog_b(j, M[3])));
        if (SLOT(15) >= 0) emit_v(j, SLOT(15), vGAMMA(col));
    }
    int inside = 0;                                     /* the eye in its volume: the far sides, whatever is in front of them */
    if (!IN1[8]) {
        v4 mn, mx; f_box(M, rec, &mn, &mx);
        const v4 eye = vLD(IN + 0x110), r = vK(RF(IN + 0x14C));
        inside = box_hits(mn, mx, vS(eye, r), vA(eye, r));
    }
    if (inside) reg1(j, 0x0A6C, 0x204); else reg1(j, 0x1830, 0x404);
    const uint32_t st = R32(rec + 0x54);
    if (st) {                                           /* only where the stencil holds 0x80 (1) / does not (2) */
        reg1(j, 0x0328, 1); reg1(j, 0x0348, 1);
        room(j, 16); M1(j, 0x032C, 0); M1(j, 0x034C, 0);
        if (st == 1 || st == 2) {
            const uint32_t v[3] = { st == 1 ? 0x205u : 0x202u, 0x80, 0x80 };
            room(j, 32); MN(j, 0x0330, 3, v); MN(j, 0x0350, 3, v);
        }
    }
    fp_bind(j);
    f_draw(j, rec);
    j->rec[2] += 1; j->rec[5] += R16(rec + 4);
    if (st) { reg1(j, 0x0328, 0); reg1(j, 0x0348, 0); }
    if (inside) reg1(j, 0x0A6C, 0x203); else reg1(j, 0x1830, 0x405);
    if (SLOT(18) >= 0 || SLOT(19) >= 0) reg1(j, 0x0380, 0);
    return 1;
}
/* 0x69B0 (pass types 1 and 3): an object Edge skins or culls per segment */
/* 0x4740, for n records at once: header {u16 next, u16 kept copy of it until closed, .., u16 +6 closed, u16 +8 room,
 * .., u32 +12 base}. As many as there is room for. */
typedef struct { uint32_t n, ea; } eq_arg;
static void eq_fn(uint8_t* l, void* a)
{
    eq_arg* x = (eq_arg*)a;
    const uint32_t i = R16(l), cap = R16(l + 8), left = cap > i ? cap - i : 0u;
    if (x->n > left) x->n = left;
    x->ea = x->n ? R32(l + 12) + 32u * i : 0u;
    if (!x->n) return;
    const uint32_t k = i + x->n;
    l[0] = (uint8_t)(k >> 8); l[1] = (uint8_t)k;
    if (!R16(l + 6)) { l[2] = l[0]; l[3] = l[1]; }
}
static uint32_t eq_take(J* j, uint32_t n, uint32_t* got)
{
    wws_njob* nj = j->nj;
    eq_arg a = { n, 0 };
    const uint32_t h = R32(IN + 0x14);
    if (nj->line) nj->line(nj, h, eq_fn, &a); else wws_line_update(h, eq_fn, &a);
    *got = a.ea && !(a.ea & 15u) ? a.n : 0u;
    return a.ea;
}
static void f_edge(J* j, const v4 M[4], const uint8_t* rec, const uint8_t* H)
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
        m->ea = 0;
        if (j->one) {
            const uint32_t at = j->nj->atomic_add(j->nj, R32(IN + 0x20), 128);
            if (!at || (uint64_t)at + 128u > R32(IN + 0x28)) return;       /* no room: not drawn */
            m->ea = at;
        }
        v4 t[3]; vT3(M, t);
        for (int c = 0; c < 3; c++) _mm_storeu_ps((float*)(m->m + 16 * c), vLD((const uint8_t*)&t[c]));
        mat = (int32_t)j->nem++;                        /* its address: edge_reserve */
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
        const uint32_t tri = R16(s + 10) / 3u;
        j->rec[2] += 1; j->rec[5] += tri;
        const uint32_t n = L[0] > 16u ? 16u : L[0];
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
        const uint32_t was = j->cursor;
        while (j->cursor & 15u) W(j, 0);
        if (j->nes == j->escap) {
            const uint32_t nc = j->escap ? 2 * j->escap : 128;
            EdgeSeg* ne = (EdgeSeg*)realloc(j->es, nc * sizeof *ne);
            if (!ne) { j->fallback |= FB_MEM; return; }
            j->es = ne; j->escap = nc;
        }
        EdgeSeg* e = &j->es[j->nes++];
        e->blk = j->nblocks - 1u; e->off = j->cursor; e->bytes = bytes; e->mat = mat; e->tri = tri; e->qea = 0;
        memset(j->cb + j->cursor, 0, bytes); j->cursor += bytes;
        if (j->one) {
            uint32_t got; const uint32_t at = eq_take(j, 1, &got);
            if (!got) { j->nes--; j->cursor = was; continue; }      /* (the checks: the SPU job takes the hole back) */
            e->qea = at;
        }
        P32(q + 4, segs + 80u * (uint32_t)i);
        j->ectr++; q[30] = (uint8_t)(j->ectr >> 8); q[31] = (uint8_t)j->ectr;
        memcpy(e->q, q, 32);
    }
}
/* the matrix ring and the Edge queue taken for the whole job at once. What finds no room is not drawn (as the SPU
 * job's: an object without its matrix, a segment without its record): its hole stays zeros, which the GPU passes over. */
static void edge_reserve(J* j)
{
    wws_njob* nj = j->nj;
    if (j->nem && !j->one) {
        const uint32_t lim = R32(IN + 0x28), at = nj->atomic_add(nj, R32(IN + 0x20), 128u * j->nem);
        for (uint32_t i = 0; i < j->nem; i++) {
            j->em[i].ea = at && (uint64_t)at + 128u * (i + 1) <= lim ? at + 128u * i : 0u;
            if (!j->em[i].ea) { j->rec[3]--; j->rec[4] -= 128; }
        }
    }
    uint32_t lost = 0, want = 0, got = 0, at = 0;
    for (uint32_t i = 0; i < j->nes; i++) if (j->es[i].mat < 0 || j->em[j->es[i].mat].ea) want++;
    if (want && !j->one) at = eq_take(j, want, &got);
    for (uint32_t i = 0, k = 0; i < j->nes; i++) {
        EdgeSeg* e = &j->es[i];
        const int has = e->mat < 0 || j->em[e->mat].ea;
        if (!j->one) { e->qea = has && k < got ? at + 32u * k : 0u; k += (uint32_t)has; }
        else if (!has) e->qea = 0;
        if (!e->qea) lost++;
        if (!has) { j->rec[2]--; j->rec[5] -= e->tri; }
    }
    if (lost) {
        static volatile uint32_t n, told;
        const uint32_t all = __atomic_add_fetch(&n, lost, __ATOMIC_RELAXED);
        if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED)) fprintf(stderr, "[j204] the pass's Edge queue or matrix heap is full: %u segments not drawn\n", all);
    }
}
static void edge_put(J* j)     /* after the blocks have their addresses (edge_holes wrote q[0]) */
{
    wws_njob* nj = j->nj;
    for (uint32_t i = 0; i < j->nem; i++) if (j->em[i].ea) nj->put(nj, j->em[i].ea, j->em[i].m, 48, NULL);
    for (uint32_t i = 0; i < j->nes; i++) {
        EdgeSeg* e = &j->es[i];
        if (!e->qea) continue;
        if (e->mat >= 0) P32(e->q + 12, j->em[e->mat].ea);
        static const uint8_t dc[32] = { [8] = 1, 1, 1, 1 };             /* no bones: the SPU job leaves the last object's there */
        nj->put(nj, e->qea, e->q, 32, j->one && e->mat >= 0 ? dc : NULL);
    }
}

/* 0x6FE0: stencil reference */
static void f_stencil(J* j, const uint8_t* E)
{
    if ((IN1[0x10F] & 0xE0) == 0) return;
    uint32_t ref = E[0] & 0xE0;
    if (j->stencil == ref) return;
    room(j, 32);
    { const uint32_t st[3] = { 0x207, ref, 0xFF }; MN(j, 0x0330, 3, st); MN(j, 0x0350, 3, st); }
    j->stencil = ref;
}

/* 0x19490: the SPU library's shuffled generator, from its start (so a job thins its objects the same way every time
 * it is asked; the SPU's went on from job to job while the module stayed loaded) */
static uint32_t f_rand(J* j)
{
#define LCG(x) ((x) * 0x19660Du + 0x3C6EF35Fu)
    if (!j->rng_on) {
        uint32_t x = 1;
        for (int i = 0; i < 8; i++) x = LCG(x);
        for (int i = 0; i < 32; i++) { x = LCG(x); j->rng_t[i] = x; }
        j->rng_x = x; j->rng_last = x; j->rng_on = 1;
    }
    const uint32_t i = j->rng_last & 31u, v = j->rng_t[i] & 0x3FFFFFFFu;
    j->rng_x = LCG(j->rng_x); j->rng_t[i] = j->rng_x; j->rng_last = v;
    return v;
#undef LCG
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

/* (city) the renderer wants to know what this object's material is on the GPU: its number goes into the list right in front
 * of the object's draw (ps3_pcr.h PCR_OP_CITY). pass: 0 the picture, 1 a shadow map */
static void f_city(J* j, uint32_t entry, const uint8_t* rec, uint32_t pass)
{
    const uint32_t m = R16(rec + 4) ? j->learn(entry, pass, j->in1_ea) : 0u;       /* (no triangles: no draw follows) */
    if (!m) return;
    PcrConv* c = j->pc;
    d_close(c);
    c->ops[c->nops] = (uint32_t)PCR_OP_CITY << 24 | 2u; c->ops[c->nops + 1u] = m - 1u; c->ops[c->nops + 2u] = pass;
    c->nops += 3u;
    J4_ASSERT(c->nops <= c->cap);
}

/* The job's main (0x12C50): range selection, the per-object loop, the final block */
static void run_main(J* j)
{
    uint32_t type = R32(IN1 + 4);
    const uint8_t* D = IN1 + 0x1C;
    const int mat_on = R32(D + 0x38) || R32(D + 0x80) || S16(IN1 + 0xA4) >= 0 || S16(IN1 + 0xA6) >= 0 ||
                       S16(IN1 + 0xA8) >= 0 || S16(IN1 + 0xAC) >= 0 || S16(IN1 + 0xAA) >= 0 ||
                       S16(IN1 + 0xAE) >= 0 || S16(IN1 + 0xB0) >= 0 || (type == 4 && IN1[0x0B] && IN1[0x0C]);

    /* 0x4328: range selection */
    uint32_t cur = R32(G(j, R32(IN + 4), 4));
    /* (native/spu2, 2026-12-10) the SPU job takes at most 100 batch headers (its local-store buffer); here every
     * header the pass gave it (the cursor's count), up to J204_HDR_MAX; more, or a cursor below the base: decline */
    const int32_t nh = (int32_t)(cur - R32(IN + 0)) >> 9;
    if (nh < 0 || nh > (int32_t)J204_HDR_MAX) { j->bad_ea = cur; j->bad_size = 0xF5; j->fallback |= FB_EA; return; }
    uint32_t n = (uint32_t)nh;
    j->nq = n;
    const uint8_t* Q = n ? G(j, R32(IN + 0), n * 512) : 0;
    if (j->fallback) return;
    uint32_t* rb = j->qrb; uint32_t* re = j->qre; int front = 0, back = (int)n;
    uint32_t b = R32(IN1 + 0) & 0xFF;
    if (b > 247u) { j->bad_ea = b; j->bad_size = 0xF1; j->fallback |= FB_EA; return; }     /* no such bucket in a 512-byte header */
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t* r = Q + 512 * k;
        if (R32(r) != R32(IN + 0x2C) || R32(r + 4) != R32(IN + 0x30)) continue;
        int32_t s = R16(r + 0x0E + 2 * b), e = R16(r + 0x10 + 2 * b);
        if (IN1[0x0A] == 0) {
            int32_t N = (int32_t)R32(IN2), i = (int32_t)R32(IN2 + 4);
            if (N <= 0) { j->fallback |= FB_TYPE; return; }
            int32_t c = (int32_t)(((int64_t)e - s + N - 1) / N); int32_t s2 = (int32_t)((uint32_t)s + (uint32_t)c * (uint32_t)i); if (!(e > s2)) s2 = e;
            int32_t e2 = (int32_t)((uint32_t)s2 + (uint32_t)c); if (!(e > e2)) e2 = e; s = s2; e = e2;
        }
        if (s == e) continue;
        int idx = r[12] ? --back : front++;
        rb[idx] = R32(r + 8) + 8u * (uint32_t)s; re[idx] = R32(r + 8) + 8u * (uint32_t)e;
    }
    int nr = front;
    for (int i = back; i < (int)n; i++) { rb[nr] = rb[i]; re[nr] = re[i]; nr++; }
    if (!nr) return;

    j->ring_ea = R32(IN + 8); j->delta = R32(IN + 0xC); j->limit = R32(IN + 0x10);
    j->op5cache[0] = j->op5cache[1] = 1.0f; j->streams[0] = j->streams[1] = j->streams[2] = 0x7FFFFFFF; j->stencil = 0xFFFFFFFF; j->tex194 = 0xFFFFFFFF;
    j->need_mat = SLOT(0) >= 0 || SLOT(1) >= 0 || SLOT(2) >= 0 || SLOT(3) >= 0 || SLOT(10) >= 0 || SLOT(11) >= 0;
    j->fp_on = type == 0 || type == 1 || type == 4;
    j->fp_dirty = j->fp_on && (IN1[0xD4] || IN1[0x17A]);
    const uint32_t matsz = (R32(IN1 + 0xBC) + 15) & ~15u, thin = R32(IN2 + 0xC);
    j->matsz = matsz;
    int started = 0;
    const int picture = type == 0 && is_picture(j);
    j->pt1 = j4p_tsc();
    /* (city) only draws of the size the city has: the pass's scale is the game's own 1.00005 (0x9DA390) in every pass seen, and
     * the city's matrices are made with it */
    j->learn = NULL;
    if (j->pc && (type == 0 || type == 2)) {
        const uint32_t sc = g_wws_draw_learn_scale;
        if (R32(IN + 0x340) == sc && R32(IN + 0x344) == sc && R32(IN + 0x348) == sc) j->learn = g_wws_draw_learn;
    }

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
            if (__builtin_expect(thin != 0, 0) && (int32_t)thin > (int32_t)(f_rand(j) % 0x401u)) reject = 1;
            if (reject) continue;
            if (!started) {
                started = 1;
                if (type > 4) { j->bad_ea = type; j->fallback |= FB_TYPE; }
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
            j->fp_id = 0xFFFFFFFFu;
            if (mat_on) {
                if (changed) { f_textures(j, mat); f_consts(j, mat, old_mat, R32(E + 12)); old_mat = mat; }
                if ((int32_t)R32(IN1 + 0xC0) > 0) f_ops(j, mat, E, extra, nx);
            }
            v4 M[4];
            object_matrix(j, M, rec, T, S);
            switch (type) {
            case 0:
                if (SLOT(43) >= 0 && !f_fade43(j, M)) break;
                if (j->need_mat) {
                    v4 B[4];
                    const int back = picture ? f_picture(M, B) : j->vb && R16(rec + 4) <= PC_BACKING_TRIS && IN1[0x178] &&
                                     f_backing(j, M, B, R32(items + 8 * k), R32(items + 8 * k + 4), E, rec);
                    f_matrices(j, back ? B : M);
                }
                if (IN1[9]) f_overlap(j, M, rec);
                f_side(j, E, H, M, rec);
                f_tint(j, H, M, rec);
                f_lamps(j, E, M);
                f_stencil(j, E);
                fp_bind(j);
                if (__builtin_expect(j->learn != NULL, 0)) f_city(j, R32(items + 8 * k), rec, 0);
                f_draw(j, rec);
                j->rec[2] += 1; j->rec[5] += R16(rec + 4);
                break;
            case 1:                                     /* 0x10E48 */
                if (j->need_mat) f_matrices(j, M);
                f_tint(j, H, M, rec);
                f_lamps(j, E, M);
                f_stencil(j, E);
                fp_bind(j);
                f_edge(j, M, rec, H);
                break;
            case 2: case 3: {                           /* 0xBCD0, 0xBB60 */
                const int po = f_matrices_z(j, M, E);
                if (type == 2) { if (__builtin_expect(j->learn != NULL, 0)) f_city(j, R32(items + 8 * k), rec, 1); f_draw(j, rec); j->rec[2] += 1; j->rec[5] += R16(rec + 4); } else f_edge(j, M, rec, H);
                if (po) reg1(j, 0x0A68, 0);
                break; }
            default:                                    /* 0xC368 */
                f_light(j, M, E, mat, rec);
                break;
            }
            if (j->fallback) return;
        }
    }
    if (j->pc) { if (j->vfmt) f_vfmt(j, 0); return; }   /* (native/lists) the rest: d_finish */
    j->rec[1] = j->has_block ? j->done + j->cursor - 4096 : 0xFFFFFFFCu;
    if (j->nblocks) {
        if (j->vfmt) f_vfmt(j, 0);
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
/* (gfx2, 2026-12-19) PS3_PC_LIST_FINAL_HOST (default 1; 0 = as before): the state the job leaves behind goes with the
 * list as ops (rsx_pcr_list_submit_fin), applied where the walker meets the token (rsx_pcr_lists.c rsx_pcr_token); the
 * block is the token and RETURN only. Before: every register and constant row the list wrote, again as PS3 words after
 * the token (~285 lists, ~9,000 words a frame the walker read). The same methods in the same order. */
static int s_finhost = -1;
static J4_TLS uint32_t* t_fin;
static uint32_t fin_ops(const PcrConv* c)
{
    if (!t_fin) { t_fin = (uint32_t*)malloc(PCR_FIN_MAX * 4u); if (!t_fin) return 0; }
    const uint32_t need = (c->nreg ? 2u + 2u * c->nreg : 0u) + 7u * c->nc;
    if (!need || need > PCR_FIN_MAX) return 0;
    uint32_t n = 0;
    if (c->nreg) {
        t_fin[n++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * c->nreg); t_fin[n++] = c->nreg;
        for (uint32_t r = 0; r < c->nreg; r++) { const uint32_t i = c->regi[r]; t_fin[n++] = i << 2; t_fin[n++] = c->regv[i]; }
    }
    for (uint32_t q = 0; q < c->nc; q++) {
        const uint32_t sl = c->ci[q];
        t_fin[n++] = ((uint32_t)PCR_OP_CONST << 24) | 6u; t_fin[n++] = sl; t_fin[n++] = 1u;
        for (int x = 0; x < 4; x++) t_fin[n++] = c->cv[sl][x];
    }
    return n;
}
static inline int fin_host_on(void)
{
    if (__builtin_expect(s_finhost < 0, 0)) { const char* e = getenv("PS3_PC_LIST_FINAL_HOST"); s_finhost = !(e && *e == '0'); }
    return s_finhost;
}

/* 1: the job's blocks are now one block (token + final state + RETURN) and its draws a submitted list.
 * A list's draws are all of one pass to the executor (rsx_pcr_native.inc np_pass_key, looked up once a list), and type 4
 * writes registers of it per light (depth test, cull, stencil on): a job whose lights differ in them keeps its words. */
/* (gfx2, 2026-12-19) PS3_PC_J204_SPLIT (default 1; 0 = as before): such a job (type 4, the lights' volumes: ~13 draws a
 * frame on the crowd route, cull face / depth test toggled per light) is no longer kept as PS3 words: its list is cut
 * where those registers change, each piece one pass, one token each, back to back in the block (the walker meets them
 * in order; nothing is between them, so each list starts on the state the one before left). The final state goes with
 * the last. At most J4_SPLIT_MAX pieces. */
#define J4_SPLIT_MAX 32u
static int s_j4split = -1;
static int pcr_convert(J* j)
{
    static const uint16_t k_pr[6] = { 0x0328, 0x032C, 0x0348, 0x034C, 0x0A6C, 0x1830 };
    if (__builtin_expect(s_j4split < 0, 0)) { const char* e = getenv("PS3_PC_J204_SPLIT"); s_j4split = !(e && *e == '0'); }
    uint32_t cut_at[J4_SPLIT_MAX + 1], cut_nd[J4_SPLIT_MAX + 1], ncut = 0, prev_end = 0, seg_nd = 0;   /* ops index where a piece starts, its draws */
    uint32_t pr[6] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u }, pr1[6] = { 0 };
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
                if (slot >= 512 || slot + nvec > 512) return 0;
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
                    if (!ndraws) memcpy(pr1, pr, sizeof pr1);
                    else if (memcmp(pr1, pr, sizeof pr1)) {
                        if (!s_j4split || ncut >= J4_SPLIT_MAX) return 0;
                        cut_at[ncut] = prev_end; cut_nd[ncut] = seg_nd; ncut++;   /* the piece so far ends after the draw before */
                        seg_nd = 0; memcpy(pr1, pr, sizeof pr1);
                    }
                    in_draw = 0; ndraws++; seg_nd++; prev_end = c->nops;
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
                for (int q = 0; q < 6; q++) if (reg == k_pr[q]) pr[q] = v;
                if (!pcr_reg(c, reg, v)) return 0;
            }
        }
    }
    pcr_close_regs(c);
    if (!ret || in_draw || !ndraws || !pcr_put(c, ((uint32_t)PCR_OP_END << 24))) return 0;
    const uint32_t words = 3u * (ncut + 1u) + 2 * c->nreg + 6 * c->nc + 1;
    if (words * 4 > 4092) return 0;
    const uint64_t ps0 = j4p_tsc();
    const uint32_t nfin = fin_host_on() ? fin_ops(c) : 0u;
    uint32_t ids[J4_SPLIT_MAX + 1];
    if (ncut) {   /* (gfx2) the pieces before the last: their ops and an END each (the ops array holds the whole list) */
        static J4_TLS uint32_t* pb; static J4_TLS uint32_t pbcap;
        for (uint32_t k = 0; k < ncut; k++) {
            const uint32_t a0 = k ? cut_at[k - 1] : 0u, a1 = cut_at[k], n = a1 - a0 + 1u;
            if (n > pbcap) { uint32_t* nb = (uint32_t*)realloc(pb, (size_t)n * 4u * 2u); if (!nb) return 0; pb = nb; pbcap = n * 2u; }
            memcpy(pb, c->ops + a0, (size_t)(a1 - a0) * 4u); pb[a1 - a0] = (uint32_t)PCR_OP_END << 24;
            if (!(ids[k] = rsx_pcr_list_submit(pb, n, cut_nd[k]))) return 0;   /* (ones handed over already are dropped unrun) */
        }
    }
    const uint32_t l0 = ncut ? cut_at[ncut - 1] : 0u;
    const uint32_t id = nfin ? rsx_pcr_list_submit_fin(c->ops + l0, c->nops - l0, seg_nd, NULL, t_fin, nfin)
                             : rsx_pcr_list_submit(c->ops + l0, c->nops - l0, seg_nd);
    if (ps0) { j->pts = j4p_tsc() - ps0; J4P_ADD(words, c->nops); }
    if (!id) return 0;
    uint8_t* b = j->blocks[0].data;
    uint32_t q = 0;
    for (uint32_t k = 0; k < ncut; k++) { P32(b + q, 0x00080100u); q += 4; P32(b + q, PCR_TOKEN_MAGIC); q += 4; P32(b + q, ids[k]); q += 4; }
    P32(b + q, 0x00080100u); q += 4; P32(b + q, PCR_TOKEN_MAGIC); q += 4; P32(b + q, id); q += 4;
    if (!nfin) for (uint32_t r = 0; r < c->nreg; r++) {
        const uint32_t i = c->regi[r];
        P32(b + q, 0x00040000u | (i << 2)); q += 4; P32(b + q, c->regv[i]); q += 4;
    }
    if (!nfin) for (uint32_t s = 0; s < c->nc; s++) {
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
        else if (op != PCR_OP_CITY) break;
        p += 1 + n;
    }
#undef CK_SET
    uint64_t e = 0;
    for (uint32_t r = 0; r < c->nreg; r++) e += ck_mix(c->regi[r] + 1u, c->regv[c->regi[r]]);
    for (uint32_t r = 0; r < c->nc; r++) for (int x = 0; x < 4; x++) e += ck_mix(5000u + 4u * c->ci[r] + (uint32_t)x, c->cv[c->ci[r]][x]);
    *nd = draws;
    return ck_mix(h, e);
}
static volatile uint32_t s_ck_turn, s_ckt_n[8], s_ckt_bad[8], s_ck_all;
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
        fprintf(stderr, "[j204b] check, jobs made both ways (differing) by pass type: 0: %u (%u), 1: %u (%u), 2: %u (%u), 3: %u (%u), 4: %u (%u)\n",
                s_ckt_n[0], s_ckt_bad[0], s_ckt_n[1], s_ckt_bad[1], s_ckt_n[2], s_ckt_bad[2], s_ckt_n[3], s_ckt_bad[3], s_ckt_n[4], s_ckt_bad[4]);
    return b;
}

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
    const uint32_t nfin = fin_host_on() ? fin_ops(c) : 0u;
    const uint32_t id = nfin ? rsx_pcr_list_submit_fin(c->ops, c->nops, c->nloc, c->loc, t_fin, nfin)
                             : rsx_pcr_list_submit_prep(c->ops, c->nops, c->nloc, c->loc);
    if (ps0) { j->pts = j4p_tsc() - ps0; J4P_ADD(words, c->nops); }
    if (!id) return 0;
    uint32_t* q = (uint32_t*)b;
#define Q(v) (*q++ = __builtin_bswap32(v))
    Q(0x00080100u); Q(PCR_TOKEN_MAGIC); Q(id);
    if (!nfin) for (uint32_t r = 0; r < c->nreg; r++) { const uint32_t i = c->regi[r]; Q(0x00040000u | (i << 2)); Q(c->regv[i]); }
    if (!nfin) for (uint32_t s = 0; s < c->nc; s++) {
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
static int s_ptypes = -1, s_pskip, s_pon, s_dir, s_chk;

static void j4_cfg(void)
{
    const char* e = getenv("PS3_PC_J204");
    const int v = e && *e ? (int)strtol(e, NULL, 0) : W204_DEFAULT;
    const char* t = getenv("PS3_PC_LIST_TYPES"); const char* k = getenv("PS3_PC_LIST_SKIP");
    s_dir = (v >> 1) & 1; s_chk = (v >> 3) & 1;
    s_pskip = k && *k ? (int)strtol(k, NULL, 0) : 0;
    s_pon = rsx_pcr_lists_on();
    __atomic_store_n(&s_ptypes, t && *t ? (int)strtol(t, NULL, 0) & 0xFF : 0x15, __ATOMIC_RELEASE);
}
static int run204_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea, const uint32_t ext[4]);
static int run204(wws_njob* nj)
{
    /* the inputs: the one list load whose first elements are IN, IN1, IN2 (0x380 / 0x180 / 0x10 bytes) */
    uint32_t in = 0, in1 = 0, in2 = 0, ext[4] = { 0, 0, 0, 0 };
    int found = 0;
    for (int s = 1; s < WWS_NJOB_SETS; s++) {
        const wws_nbuf* b = &nj->buf[s];
        if (!b->used || !b->load || !b->list || b->size < 24) continue;
        const uint32_t ls = b->size < 56 ? b->size & ~7u : 56u;
        const uint8_t* l = nj->read(nj, b->ea, ls);
        if (!l) { nj->fallback = FB_EA; nj->bad_ea = b->ea; nj->bad_size = ls; return 0; }
        if ((R32(l) & 0x7FFFu) != 0x380u || (R32(l + 8) & 0x7FFFu) != 0x180u || (R32(l + 16) & 0x7FFFu) != 0x10u) continue;
        if (found++) break;
        in = R32(l + 4); in1 = R32(l + 12); in2 = R32(l + 20);
        wws_204_tables(l, ls, ext);
    }
    if (found != 1 || !nj->params || nj->params_len < 4 || ((in | in1 | in2) & 15)) { nj->fallback = FB_LIST; return 0; }
    const uint32_t rec_ea = R32(nj->params);
    if (rec_ea & 15) { nj->fallback = FB_LIST; return 0; }
    return run204_at(nj, in, in1, in2, rec_ea, ext);
}
/* the job with its inputs known (a batch reads them from the descriptor itself) */
static int j4_decline(const J* j)
{
    j->nj->fallback = j->fallback; j->nj->bad_ea = j->bad_ea; j->nj->bad_size = j->bad_size;
    return 0;
}
/* a pass over the items from a clean state; what the job has taken for good already (a second pass) stays taken */
static void j4_pass(J* j, wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, const uint32_t ext[4], PcrConv* pc)
{
    const uint32_t ft = j->fp_taken, fb = j->fp_base, pm = j->px_max, pb = j->px_base;
    memset(j, 0, offsetof(J, blocks));
    j->fp_taken = ft; j->fp_base = fb; j->px_max = pm; j->px_base = pb;
    j->nj = nj; j->in1_ea = in1; j->one = !nj->job || nj->capture;
    memcpy(j->ext, ext, sizeof j->ext);
    j->IN = nj->read(nj, in, 0x380); j->IN1 = nj->read(nj, in1, 0x180); j->IN2 = nj->read(nj, in2, 0x10);
    j->vb = nj->job && !nj->capture && j->IN ? j->IN - in : NULL;
    if (!j->IN || !j->IN1 || !j->IN2) { j->fallback = FB_EA; j->bad_ea = !j->IN ? in : !j->IN1 ? in1 : in2; return; }
    j->pc = pc;
    if (pc) d_begin(pc);
    static int s_near = -1;
    if (__builtin_expect(s_near < 0, 0)) { const char* e = getenv("PS3_PC_J204_NEAREST"); s_near = !(e && *e == '0'); }
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(s_near ? J4_CSR : J4_CSR_SPU);
    run_main(j);
    _mm_setcsr(csr);
}
/* every cursor this job will move is there (nothing has been written yet) */
static int j4_cursors(J* j)
{
    wws_njob* nj = j->nj;
    if (j->one) return 1;                               /* (the replay serves what the recording has) */
    uint32_t bad = 0;
    if (((j->pc && j->rec[2]) || j->nblocks) && (!nj->read(nj, j->ring_ea & ~127u, 128) || j->limit < 4096)) bad = j->ring_ea | 1u;
    if ((j->nem || j->fp_nup) && ((R32(j->IN + 0x20) & 3u) || !nj->read(nj, R32(j->IN + 0x20) & ~127u, 128))) bad = R32(j->IN + 0x20) | 1u;
    if (j->npx && ((R32(j->IN + 0x18) & 3u) || !nj->read(nj, R32(j->IN + 0x18) & ~127u, 128))) bad = R32(j->IN + 0x18) | 1u;
    if (j->nes && ((R32(j->IN + 0x14) & 127u) || !nj->read(nj, R32(j->IN + 0x14), 128))) bad = R32(j->IN + 0x14) | 1u;
    if (bad) { j->bad_ea = bad & ~1u; j->bad_size = j->limit; j->fallback |= FB_RING; }
    return !bad;
}
static void j4_record(J* j, uint32_t rec_ea)
{
    uint8_t rb[32] __attribute__((aligned(16)));
    for (int i = 0; i < 8; i++) P32(rb + 4 * i, j->rec[i]);
    j->nj->put(j->nj, rec_ea, rb, 32, NULL);
}
static void j4_stats(const J* j, uint32_t ty, uint32_t nbl, uint64_t p0, uint64_t p2, uint64_t p3)
{
    const uint64_t p4 = j4p_tsc(), l0 = j->pt1 ? j->pt1 : p2;
    J4P_ADD(nat_n, 1); J4P_ADD(nat_cyc, p4 - p0); J4P_ADD(nat_draws, j->rec[2]);
    if (!j->rec[2]) J4P_ADD(nat_zero, 1);
    J4P_ADD(ph[1], l0 - p0); J4P_ADD(ph[2], p2 - l0);
    J4P_ADD(ph[3], p3 - p2 - j->pts); J4P_ADD(ph[4], j->pts); J4P_ADD(ph[5], p4 - p3);
    J4P_ADD(ty_n[ty & 7u], 1); J4P_ADD(ty_draws[ty & 7u], j->rec[2]); J4P_ADD(ty_cyc[ty & 7u], p4 - p0);
    J4P_ADD(items, j->nitems); J4P_ADD(blocks, nbl);
}
static int run204_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea, const uint32_t ext[4])
{
    if (!t_j) { t_j = (J*)_mm_malloc(sizeof(J), 64); if (!t_j) { nj->fallback = FB_MEM; return 0; } memset(t_j, 0, sizeof(J)); }
    if (!t_pc) { t_pc = (PcrConv*)calloc(1, sizeof(PcrConv)); if (!t_pc) { nj->fallback = FB_MEM; return 0; } }
    if (__builtin_expect(__atomic_load_n(&s_ptypes, __ATOMIC_ACQUIRE) < 0, 0)) j4_cfg();
    J* j = t_j;
    const uint64_t p0 = j4p_tsc();
    const uint8_t* const I1 = nj->read(nj, in1, 0x180);
    const uint32_t jt = I1 ? R32(I1 + 4) : 0u;
    /* a native list (not in the replay, a verify capture or while jobs are recorded: those hold command words) */
    const int lists = s_pon && nj->job && !nj->capture && !(g_spu_jobrec_mode & 1) && (jt == 0 || jt == 2 || jt == 4) && ((s_ptypes >> jt) & 1);
    int ck = 0; uint64_t ck_h = 0; uint32_t ck_nd = 0, ck_rec[2] = { 0, 0 }, ck_w = 0;
    j->fp_taken = 0; j->px_max = ~0u;
    if (lists && s_dir && !s_pskip && jt != 4) {                   /* straight to a native list: no command words, one ring block */
        j4_pass(j, nj, in, in1, in2, ext, t_pc);
        const uint64_t p2 = j4p_tsc();
        if (j->fallback || !j4_cursors(j)) { if (p0) J4P_ADD(dec_cyc, p2 - p0); return j4_decline(j); }
        uint32_t used = 0;
        uint8_t blk[4096] __attribute__((aligned(64)));
        int made = !j->bail;
        if (made && j->rec[2]) { d_close(j->pc); fp_commit(j); }
        if (__builtin_expect(s_chk, 0) && made && j->rec[2] && j->pc->nloc && !(__atomic_fetch_add(&s_ck_turn, 1, __ATOMIC_RELAXED) & 3u)) {
            PcrConv* c = t_pc;
            ck_rec[0] = j->rec[2]; ck_rec[1] = j->rec[5]; ck_w = 3 + 2 * c->nreg + 6 * c->nc + 1;
            if (!c->regt[0x181C >> 2]) { d_reg(c, 0x181Cu, c->loc[c->nloc - 1][0]); d_reg(c, 0x1820u, c->loc[c->nloc - 1][1]); d_close(c); }
            ck_h = ck_hash(c, &ck_nd); ck = 1; made = 0;       /* the block path below makes the job */
        }
        if (made && j->rec[2]) made = d_finish(j, blk, &used);
        else if (made) j->rec[1] = 0xFFFFFFFCu;
        if (made) {
            const uint64_t p3 = j4p_tsc();
            if (j->rec[2]) {
                const uint32_t off = ring_take(j), sz = (used + 15u) & ~15u;
                if (sz > used) memset(blk + used, 0, sz - used);
                nj->put(nj, off, blk, sz, NULL);
                j->rec[0] = off;
            }
            j4_record(j, rec_ea);
            if (p0) j4_stats(j, jt, j->rec[2] ? 1 : 0, p0, p2, p3);
            return 1;
        }
        J4P_ADD(redo, 1);                               /* again, as command words (then the converter, then the blocks themselves) */
    }
    j4_pass(j, nj, in, in1, in2, ext, NULL);
    if (j->npx && !j->fallback && !j->one) {            /* type 4: room for the lights that become points, all at once */
        const uint32_t sz = j->IN1[0x0C] ? 96u : 48u, n = j->npx, lim = R32(j->IN + 0x1C);
        if (!j4_cursors(j)) return j4_decline(j);
        const uint32_t at = nj->atomic_add(nj, R32(j->IN + 0x18), n * sz);
        const uint32_t fit = at && lim > at ? (lim - at) / sz : 0u;
        j->px_base = at;
        if (fit < n) { j->px_max = fit; j4_pass(j, nj, in, in1, in2, ext, NULL); }   /* the ones past it are drawn */
    }
    const uint64_t p2 = j4p_tsc();
    if (j->fallback || !j4_cursors(j)) { if (p0) J4P_ADD(dec_cyc, p2 - p0); return j4_decline(j); }
    const uint32_t nbl = j->nblocks;
    fp_commit(j);
    if (j->nblocks && lists) {                          /* the command words as a native list, the ring gets the token block */
        int conv_ok = 1;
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
                if (df && bad <= 20)
                    fprintf(stderr, "[j204b] check DIFFERS #%u: type %u, draws %u / %u, converted %d, direct %016llX blocks %016llX, state words %u\n",
                            bad, jt, ck_nd, nd, cv, (unsigned long long)ck_h, (unsigned long long)h, ck_w);
            }
        }
    }
    const uint64_t p3 = j4p_tsc();
    if (j->nes || j->nem) edge_reserve(j);
    if (j->npx) px_commit(j);
    if (j->nblocks) publish(j);
    if (j->nes || j->nem) edge_put(j);
    j4_record(j, rec_ea);
    if (p0) j4_stats(j, jt, nbl, p0, p2, p3);
    return 1;
}

int wws_204_run_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea, const uint32_t ext[4]) { return run204_at(nj, in, in1, in2, rec_ea, ext); }

const wws_nmod wws_nmod_204 = { 204, "render lists", run204, NULL, s_reasons, 0xFFFEu, 0, WWS_NMOD_ANY_ORDER | WWS_NMOD_FPCODE };
#if defined(__clang__) && (defined(J4_TWIN_V3) || defined(J4_TWIN_AVX))
#pragma clang attribute pop
#endif
