/* inFAMOUS 2: Edge Geometry's draws as native draw lists (job module 223, jobmod_d0d15ec83992_ea2a0; pc-port-design M2).
 *
 * The PS3 design: per mesh segment the Edge job fills a command-buffer HOLE the PPU reserved in its command buffer
 * with the segment's draw -- the vertex data arrays of its output streams (0x1680.. offsets, 0x1740.. formats, written
 * by 0x6A40), INVALIDATE_VERTEX_CACHE_FILE 0x1714, the index array 0x181C / 0x1820, BEGIN_END 5, DRAW_INDEX_ARRAY
 * batches (the first up to the index buffer's 128-byte line, then 256 each), BEGIN_END 0 (inline in 0x5740) -- and
 * the hole's end (0x7EC0, called from 0x5E7C) appends the output ring's label writes, splits commands that cross a
 * 128-byte line, NOP-skips the rest of the hole and PUTs it. The FIFO walker then decodes those words per draw.
 *
 * The PC design: at 0x7EC0's entry the hole's words are in the local store ([begin, current) of the hole record at
 * r4: begin, end, current). They are read into a native list (PCR_OP_REGS / PCR_OP_DRAW, include/ps3emu/ps3_pcr.h:
 * the same ops as job 204's lists), the list goes to the engine (rsx_pcr_list_submit), and the hole's words are
 * replaced IN THE LOCAL STORE by the token (NOP x2 = 'PCRN', id: the walker hands the list to the draw thread in
 * stream order) and the final value of every register the hole wrote, as compact incrementing headers (so the
 * PS3-side state after the hole is what it was). The record's current pointer follows; then 0x7EC0 itself runs
 * as before on the shorter content (labels, line splits, NOP skip, PUT). This hook never takes the function: it
 * returns 0, the lifted 0x7EC0 always runs.
 *
 * Kept as PS3 commands (counted, logged): a hole with a method outside the draw's set (labels, semaphores, ...),
 * no draw, a block that does not fit in the original words, a refused list. The token never crosses a 128-byte
 * line (0x7EC0 would split it into two NOPs): zero words (count-0 headers) pad it to the next line.
 *
 * PS3_PC_EDGE_LISTS=0: off (default 1; also needs the engine's lists, PS3_PC_RENDER bit 4). PS3_PC_EDGE_DUMP=<n>:
 * the first n holes' words to stderr. [edge-lists] line every 65536 holes. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"
#include "ps3emu/ps3_pcr.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));

#define EDGE_IMAGE   223
#define EDGE_ENDHOLE 0x7EC0u   /* the hole's end: labels, line splits, NOP skip, PUT */
#define EDGE_DRAWRET 0x5E7Cu   /* its call after the segment's draw (0x5740 / 0x5A98) */

static inline uint32_t ER32(const uint8_t* ls, uint32_t a) { const uint8_t* p = ls + (a & SPU_LS_MASK); return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline void EP32(uint8_t* ls, uint32_t a, uint32_t v) { uint8_t* p = ls + (a & SPU_LS_MASK); p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* the methods a hole may hold for the list: the draw's own state */
static int edge_method_ok(uint32_t m)
{
    return (m >= 0x1680u && m <= 0x16BCu) ||   /* VERTEX_DATA_ARRAY_OFFSET 0..15 */
           (m >= 0x1740u && m <= 0x177Cu) ||   /* VERTEX_DATA_ARRAY_FORMAT 0..15 */
           m == 0x1710u || m == 0x1714u ||     /* INVALIDATE_VERTEX_CACHE_FILE / _FILE */
           m == 0x181Cu || m == 0x1820u;       /* INDEX_ARRAY_ADDRESS / _DMA */
}

typedef struct {
    uint32_t ops[2048]; uint32_t nops;
    uint32_t regv[2048]; uint16_t regi[2048]; uint8_t regt[2048]; uint32_t nreg;   /* final values, first-touch order */
    uint32_t regs_at;
    uint32_t out[1100]; uint32_t nout;
    const pcr_skin* sk; uint32_t sk_key, d_ixoff, d_ixfmt, d_nidx;   /* (m4c) the draw's skin block and index array */
} EdgeConv;
static _Thread_local EdgeConv* t_ec;

static int ec_put(EdgeConv* c, uint32_t w) { if (c->nops >= 2048u) return 0; c->ops[c->nops++] = w; return 1; }
static void ec_close_regs(EdgeConv* c)
{
    if (c->regs_at == ~0u) return;
    c->ops[c->regs_at - 1] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * c->ops[c->regs_at]);
    c->regs_at = ~0u;
}
static int ec_reg(EdgeConv* c, uint32_t reg, uint32_t v)
{
    if (c->regs_at == ~0u) {
        if (!ec_put(c, 0) || !ec_put(c, 0)) return 0;
        c->regs_at = c->nops - 1;
    }
    if (!ec_put(c, reg) || !ec_put(c, v)) return 0;
    c->ops[c->regs_at]++;
    const uint32_t i = (reg >> 2) & 2047u;
    if (!c->regt[i]) { c->regt[i] = 1; c->regi[c->nreg++] = (uint16_t)i; }
    c->regv[i] = v;
    return 1;
}

static int s_on = -1, s_dump;
/* (m4) the output vertex formats of the converted holes: 20-byte (float3 + CMP + CMP), 12-byte (float3), other */
static uint64_t s_fmt[3];
static char s_fmt_other[160];
/* (m4) PS3_PC_GPUSKIN=1: the segment's skin block (edge223_native.c) for the hole's draw. The output vertex arrays
 * name the program inputs: the float3 at the lowest offset is the position, the CMP at +12 stream A, at +16 stream B
 * (the job writes them in its stream order). 0 = not a layout the GPU skins. */
int edge_gskin_on(void);
const pcr_skin* edge_gskin_take(uint32_t* seq);
static uint64_t s_gk[4];   /* draws: skinned on the GPU, no block, other layout, block too small */
static uint32_t edge_skin_key(const EdgeConv* c, uint32_t blk_key)
{
    uint32_t n = 0, pa = 16, a12 = 16, a16 = 16, lo = ~0u, ty[16], sz[16], at[16], of[16];
    for (uint32_t q = 0; q < c->nreg; q++) {
        const uint32_t reg = (uint32_t)c->regi[q] << 2;
        if (reg < 0x1740u || reg > 0x177Cu) continue;
        const uint32_t f = c->regv[c->regi[q]], slot = (reg - 0x1740u) >> 2;
        if (!((f >> 4) & 15u)) continue;
        const uint32_t ri = (0x1680u + 4u * slot) >> 2;
        if (!c->regt[ri]) return 0;
        ty[n] = f & 15u; sz[n] = (f >> 4) & 15u; at[n] = slot; of[n] = c->regv[ri] & 0x0FFFFFFFu;
        if (of[n] < lo) lo = of[n];
        n++;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (ty[i] == 2 && sz[i] == 3 && of[i] == lo) pa = at[i];
        else if (ty[i] == 6 && sz[i] == 1 && of[i] == lo + 12) a12 = at[i];
        else if (ty[i] == 6 && sz[i] == 1 && of[i] == lo + 16) a16 = at[i];
        else return 0;
    }
    if (pa > 15) return 0;
    /* a stream the output has must be one the block has */
    if ((a12 <= 15 && ((blk_key >> 4) & 15u) == 15u) || (a16 <= 15 && ((blk_key >> 8) & 15u) == 15u)) return 0;
    /* (GitHub #178) a stream the output lacks is attribute 15 (none). It was a12 & 15 = 0: a position-only output (the
     * 12-byte float3 format: hair cards, glasses lenses, beards, parts of Cole) had its stream A and B results written
     * over attribute 0, the position, and the mesh collapsed to unit vectors around the origin. */
    return 0x80000000u | (blk_key & 0x7000u) | pa | (a12 > 15u ? 15u : a12) << 4 | (a16 > 15u ? 15u : a16) << 8;
}
static void edge_fmt_census(const EdgeConv* c)
{
    uint32_t n = 0, ty[16], sz[16], stv[16], of[16], lo = ~0u;
    for (uint32_t q = 0; q < c->nreg; q++) {
        const uint32_t reg = (uint32_t)c->regi[q] << 2;
        if (reg < 0x1740u || reg > 0x177Cu) continue;
        const uint32_t f = c->regv[c->regi[q]], slot = (reg - 0x1740u) >> 2;
        if (!((f >> 4) & 15u)) continue;
        ty[n] = f & 15u; sz[n] = (f >> 4) & 15u; stv[n] = (f >> 8) & 0xFFu;
        const uint32_t ri = (0x1680u + 4u * slot) >> 2;
        of[n] = c->regt[ri] ? (c->regv[ri] & 0x0FFFFFFFu) : 0u;
        if (of[n] < lo) lo = of[n];
        n++;
    }
    int cls = 2;
    if (n == 3 && stv[0] == 20) {
        int f3 = 0, cmp = 0;
        for (uint32_t i = 0; i < 3; i++) { f3 += ty[i] == 2 && sz[i] == 3 && of[i] == lo; cmp += ty[i] == 6 && sz[i] == 1 && stv[i] == 20; }
        if (f3 == 1 && cmp == 2) cls = 0;
    } else if (n == 1 && ty[0] == 2 && sz[0] == 3 && stv[0] == 12) cls = 1;
    __atomic_fetch_add(&s_fmt[cls], 1, __ATOMIC_RELAXED);
    if (cls == 2 && !s_fmt_other[0]) {
        int bp = 0;
        for (uint32_t i = 0; i < n && bp < 140; i++) bp += snprintf(s_fmt_other + bp, sizeof s_fmt_other - (size_t)bp, " t%u s%u st%u +%u", ty[i], sz[i], stv[i], of[i] - lo);
        if (!bp) snprintf(s_fmt_other, sizeof s_fmt_other, " none");
    }
}
static uint64_t s_n[4], s_draws, s_why[16], s_wm[16];   /* holes: tried, converted, kept, other caller */
static uint32_t t_why, t_word;
static const char* k_why[16] = { "-", "bad header", "method", "begin_end", "batch", "in-draw word", "no draw / open draw",
                                 "too big", "refused", "range", "ops full" };

/* hole words [b, b + 4n) of ls into c's list + output block; 1 = converted (c->out / c->nout hold the new words) */
static int edge_convert(EdgeConv* c, const uint8_t* ls, uint32_t b, uint32_t nw, uint32_t* ndraws_out)
{
    for (uint32_t q = 0; q < c->nreg; q++) c->regt[c->regi[q]] = 0;
    c->nops = 0; c->nreg = 0; c->regs_at = ~0u; c->nout = 0; c->sk = NULL; c->sk_key = 0;
    uint32_t ndraws = 0, ix_off = 0, ix_fmt = 0, in_draw = 0, nidx = 0;
    uint32_t p = 0;
    while (p < nw) {
        const uint32_t w = ER32(ls, b + 4 * p); p++;
        const uint32_t type = w >> 29, count = (w >> 18) & 0x7FFu, m = w & 0x1FFCu;
        if ((type != 0 && type != 2) || (w & 3u) || ((w >> 13) & 7u) || p + count > nw) { t_why = 1; t_word = w; return 0; }
        const uint32_t a = b + 4 * p; p += count;
        if (!count) continue;                                  /* count-0 header: a skip */
        if (m == 0x0100u) continue;                            /* NO_OPERATION */
        if (m == 0x1808u && count == 1) {                      /* BEGIN_END */
            const uint32_t prim = ER32(ls, a);
            if (prim == 5 && !in_draw) { in_draw = 1; nidx = 0; continue; }
            if (prim == 0 && in_draw) {
                ec_close_regs(c);
                if (edge_gskin_on() && ndraws == 0) {   /* (m4) the segment's one draw */
                    uint32_t seq = 0;
                    const pcr_skin* bk = edge_gskin_take(&seq);
                    const uint32_t key = bk ? edge_skin_key(c, bk->key) : 0;
                    if (key) {
                        const uint64_t pv = (uint64_t)(uintptr_t)bk;
                        if (!ec_put(c, ((uint32_t)PCR_OP_SKIN << 24) | 4) || !ec_put(c, (uint32_t)pv) || !ec_put(c, (uint32_t)(pv >> 32)) ||
                            !ec_put(c, seq) || !ec_put(c, key)) { t_why = 10; return 0; }
                        __atomic_fetch_add(&s_gk[0], 1, __ATOMIC_RELAXED);
                        c->sk = bk; c->sk_key = key;
                    } else __atomic_fetch_add(&s_gk[bk ? 2 : 1], 1, __ATOMIC_RELAXED);
                }
                if (!nidx || !ec_put(c, ((uint32_t)PCR_OP_DRAW << 24) | 3) || !ec_put(c, ix_off) || !ec_put(c, ix_fmt) || !ec_put(c, nidx)) { t_why = 10; return 0; }
                c->d_ixoff = ix_off; c->d_ixfmt = ix_fmt; c->d_nidx = nidx;
                in_draw = 0; ndraws++;
                continue;
            }
            t_why = 3; t_word = prim; return 0;
        }
        if (m == 0x1824u) {                                    /* DRAW_INDEX_ARRAY batches, consecutive from 0 */
            if (!in_draw) { t_why = 4; t_word = w; return 0; }
            for (uint32_t i = 0; i < count; i++) {
                const uint32_t bt = ER32(ls, a + 4 * i), first = bt & 0x00FFFFFFu, n = (bt >> 24) + 1;
                if (first != nidx) { t_why = 4; t_word = bt; return 0; }
                nidx += n;
            }
            continue;
        }
        if (in_draw) { t_why = 5; t_word = w; return 0; }
        for (uint32_t i = 0; i < count; i++) {
            const uint32_t reg = type == 0 ? m + 4 * i : m, v = ER32(ls, a + 4 * i);
            if (!edge_method_ok(reg)) { t_why = 2; t_word = reg; return 0; }
            if (reg == 0x181Cu) ix_off = v;
            if (reg == 0x1820u) ix_fmt = v;
            if (!ec_reg(c, reg, v)) { t_why = 10; return 0; }
        }
    }
    ec_close_regs(c);
    if (in_draw || !ndraws || !ec_put(c, ((uint32_t)PCR_OP_END << 24))) { t_why = 6; return 0; }
    /* the new words: [zero pad] token, then the final registers as incrementing runs (first-touch order) */
    uint32_t pad = 0;
    if (((b & 127u) + 12u) > 128u) pad = (128u - (b & 127u)) / 4u;
    uint32_t need = pad + 3;
    for (uint32_t r = 0; r < c->nreg; ) {
        uint32_t k = 1;
        while (r + k < c->nreg && c->regi[r + k] == c->regi[r] + k && k < 2047u) k++;
        need += 1 + k; r += k;
    }
    if (need > nw || need > 1100u) { t_why = 7; t_word = need; return 0; }
    const uint32_t id = rsx_pcr_list_submit(c->ops, c->nops, ndraws);
    if (!id) { t_why = 8; return 0; }
    for (uint32_t i = 0; i < pad; i++) c->out[c->nout++] = 0;
    c->out[c->nout++] = 0x00080100u; c->out[c->nout++] = PCR_TOKEN_MAGIC; c->out[c->nout++] = id;
    for (uint32_t r = 0; r < c->nreg; ) {
        uint32_t k = 1;
        while (r + k < c->nreg && c->regi[r + k] == c->regi[r] + k && k < 2047u) k++;
        c->out[c->nout++] = (k << 18) | ((uint32_t)c->regi[r] << 2);
        for (uint32_t i = 0; i < k; i++) c->out[c->nout++] = c->regv[c->regi[r + i]];
        r += k;
    }
    *ndraws_out = ndraws;
    return 1;
}

static void edge_note(int idx)
{
    const uint64_t n = __atomic_add_fetch(&s_n[idx], 1, __ATOMIC_RELAXED);
    (void)n;
    const uint64_t tot = __atomic_add_fetch(&s_n[0], 1, __ATOMIC_RELAXED);
    if ((tot & 0xFFFFu) == 0) {
        char bb[700]; int bp = 0;
        for (int i = 1; i < 16; i++) if (s_why[i] && bp < 600)
            bp += snprintf(bb + bp, sizeof bb - (size_t)bp, " %s x%llu (0x%X)", k_why[i] ? k_why[i] : "?", (unsigned long long)s_why[i], (unsigned)s_wm[i]);
        fprintf(stderr, "[edge-lists] last 65536 holes: %llu as native lists (%llu draws), %llu kept their PS3 commands, %llu not a draw's hole | kept:%s"
                " | formats: 20-byte %llu, 12-byte %llu, other %llu (first:%s) | GPU skin: %llu draws, %llu without a block, %llu other layout\n",
                (unsigned long long)s_n[1], (unsigned long long)s_draws, (unsigned long long)s_n[2], (unsigned long long)s_n[3], bp ? bb : " none",
                (unsigned long long)s_fmt[0], (unsigned long long)s_fmt[1], (unsigned long long)s_fmt[2], s_fmt_other[0] ? s_fmt_other : " -",
                (unsigned long long)s_gk[0], (unsigned long long)s_gk[1], (unsigned long long)s_gk[2]);
        memset(s_n, 0, sizeof s_n); s_draws = 0; memset(s_why, 0, sizeof s_why);
    }
}

/* ==== (m4c, 2026-11-28) PS3_PC_GPUSKIN=4: the job stand-in for known segments (pc-port-design M4 (c)) =============
 * PS3 design: per mesh segment the job decompresses the segment's streams, skins, compresses, allocates in its output
 * ring, PUTs index + vertex data to RSX memory and fills the command-buffer hole with the draw (work/spire/job223.md 7).
 * PC design: the renderer owns the segment's mesh (unskinned vertex rows + indexes, built once from the job's own run,
 * pcr_mesh in ps3_pcr.h); per frame only the palette goes to the draw thread, inside the list op PCR_OP_MESH.
 *
 * Learning (the lifted path, as PS3_PC_GPUSKIN=3): the claim hook peeks at the next segment (descriptor + 0x50-byte info
 * block, read from guest memory) and keeps it on the thread; the hole end (edge_endhole) of that segment, converted with
 * a skin block and one draw, makes a CANDIDATE: the block's vertex rows, the draw's final registers, the hole length
 * (the LS record's end - begin) and where each palette matrix comes from (the info block's two matrix runs, checked
 * bit for bit against the kernel's converted palette). The next claim on the thread VERIFIES it: the hole as 0x7EC0 left
 * it in guest memory must be commands that end exactly at that length with the NOP skip last, and the indexes the job
 * PUT are read from RSX memory (all below the vertex count). Then the mesh is KNOWN.
 * Stand-in (the claim hook 0x5428, which never takes the function): while the next segment is known, claim it with the
 * job's own GETLLAR / PUTLLC on the work-queue line (index + 1; the same LS line 0x80), fill its hole in guest memory
 * (token + the draw's final registers + NOP skip, top-down, the first word last) and submit the list; no decompression,
 * no skinning, no ring allocation (put == consumer stays consistent: no label needed), no data PUTs. The lifted claim
 * then takes the next unknown segment or finds none and the job ends as always (done counter +1 per call).
 * Key: the info block and descriptor words 1/4/6/7 (crc32c x2); the bytes of the index, vertex and weight streams are
 * checked again every 64th stand-in (after the claim: a mesh loaded again at the same addresses with other contents
 * loses that frame's draw and is never stood in again).
 * [edge-mesh] line every 16384 claim calls. */
extern uint8_t* vm_base;
#include <immintrin.h>
extern int  spu_coh_is_reserved(uint32_t);
extern void spu_coh_notify_write_except(uint32_t, const void*);
extern uint64_t spu_lockline_mask_ea(uint32_t);
extern void spu_lockline_lock_mask(uint64_t);
extern void spu_lockline_unlock_mask(uint64_t);
extern void (*g_spu_put_hook)(uint32_t ea, uint32_t size);

#define EDGE_CLAIM 0x5428u   /* claim the next segment: GETLLAR / PUTLLC on the work-queue line, the descriptor GET */
static int s_mesh = -1;
#define EDGE_RUN_MAX 64u
static uint32_t s_run = 16;   /* (m4f) PS3_PC_GPUSKIN_RUN: known segments claimed with one PUTLLC */
enum { MS_CALLS, MS_STOOD, MS_UNKNOWN, MS_NOTYET, MS_LEARN, MS_KNOWN, MS_VHOLE, MS_VIDX, MS_PALBAD, MS_PALLAY, MS_BIG,
       MS_LOST, MS_RETRY, MS_PEEKMISS, MS_NOREAD, MS_ORG, MS_STALE, MS_RETRY2, MS_RUNS, MS_N };
static uint64_t s_ms[MS_N];
static const char* k_ms[MS_N] = { "claim calls", "segments stood in", "declined: unknown", "declined: not yet known", "learned",
    "verified", "verify: hole", "verify: indexes", "palette differs", "palette layout", "too big / full", "stand-in lost",
    "claim retries (taken)", "hole without peek", "segment unreadable", "learned with an origin", "streams changed", "PUTLLC lost",
    "claimed runs" };
#define MSADD(i) __atomic_fetch_add(&s_ms[i], 1, __ATOMIC_RELAXED)

typedef struct EdgeMesh {
    pcr_mesh pm;
    uint64_t sig;
    uint32_t state;   /* 0 candidate, 1 known, 2 never */
    uint32_t hole_bytes, npal, nreg, ix_off, ix_fmt;
    uint32_t org;        /* translation origin the job subtracts: 0 none, else 1 + byte offset in the viewport block
                          * (descriptor word 5) of its x, org_st the byte stride to y and z */
    uint32_t org_st;
    uint64_t scrc;       /* the streams' bytes (seg_crc) when learned: checked again every 64th stand-in */
    uint32_t uses;
    uint32_t* pal_off;   /* per matrix: byte offset from the descriptor's palette base (word 2) */
    uint16_t* regi; uint32_t* regv;
} EdgeMesh;
#define MT_N 65536u
static EdgeMesh* s_mt[MT_N];
static uint64_t s_mt_bytes;
#define MT_CAP (768ull << 20)

static inline uint32_t G32(uint32_t ea) { const uint8_t* p = vm_base + ea; return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline uint32_t G16(uint32_t ea) { const uint8_t* p = vm_base + ea; return (uint32_t)p[0] << 8 | p[1]; }

static EdgeMesh* mt_find(uint64_t sig)
{
    uint32_t i = (uint32_t)(sig >> 32) & (MT_N - 1u);
    for (uint32_t p = 0; p < 128u; p++, i = (i + 1u) & (MT_N - 1u)) {
        EdgeMesh* m = __atomic_load_n(&s_mt[i], __ATOMIC_ACQUIRE);
        if (!m) return NULL;
        if (m->sig == sig) return m;
    }
    return NULL;
}
static int mt_insert(EdgeMesh* m)
{
    uint32_t i = (uint32_t)(m->sig >> 32) & (MT_N - 1u);
    for (uint32_t p = 0; p < 128u; p++, i = (i + 1u) & (MT_N - 1u)) {
        EdgeMesh* cur = __atomic_load_n(&s_mt[i], __ATOMIC_ACQUIRE);
        if (!cur) {
            EdgeMesh* exp = NULL;
            if (__atomic_compare_exchange_n(&s_mt[i], &exp, m, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
            cur = exp;
        }
        if (cur->sig == m->sig) return 0;
    }
    return 0;
}

typedef struct { uint32_t desc[8], info[20]; uint64_t sig; int valid; } EdgePeek;
static _Thread_local EdgePeek t_peek;
static _Thread_local struct { EdgeMesh* m; uint32_t hole_ea; } t_ver;

static inline void crc_bytes(uint32_t* a, uint32_t* b, const uint8_t* p, uint32_t n)
{
    uint32_t x = *a, y = *b;
    while (n >= 16u) { uint64_t u, v; memcpy(&u, p, 8); memcpy(&v, p + 8, 8);
                       x = (uint32_t)_mm_crc32_u64(x, u); y = (uint32_t)_mm_crc32_u64(y, v); p += 16; n -= 16u; }
    while (n--) { x = _mm_crc32_u8(x, *p++); y = _mm_crc32_u8(y, (uint8_t)(x >> 3)); }
    *a = x; *b = y;
}
/* the segment at descriptor ea: descriptor, info block, signature */
static int seg_read(uint32_t desc_ea, EdgePeek* pk)
{
    if (!spu_native_ea_ok(desc_ea, 32)) return 0;
    for (int i = 0; i < 8; i++) pk->desc[i] = G32(desc_ea + 4u * i);
    const uint32_t ib = pk->desc[1];
    if (!ib || (ib & 15u) || !spu_native_ea_ok(ib, 0x50)) return 0;
    for (int i = 0; i < 20; i++) pk->info[i] = G32(ib + 4u * i);
    uint32_t a = 0x12345678u, b = 0x9ABCDEF0u;
    const uint32_t hd[4] = { pk->desc[1], pk->desc[4], pk->desc[6], pk->desc[7] };
    crc_bytes(&a, &b, (const uint8_t*)hd, sizeof hd);
    crc_bytes(&a, &b, vm_base + ib, 0x50);
    pk->sig = ((uint64_t)a << 32 | b) ^ 0x5EC0000000000000ull;
    if (!pk->sig) pk->sig = 1;
    return 1;
}
/* the index, vertex and weight streams' bytes (0 = unreadable) */
static uint64_t seg_crc(const EdgePeek* pk)
{
    uint32_t a = 0x2468ACE0u, b = 0x13579BDFu;
    const uint32_t* in = pk->info;
    const uint32_t st[4][2] = { { in[4], in[9] >> 16 }, { in[5], in[9] & 0xFFFFu }, { in[6], in[10] >> 16 }, { in[8], in[12] >> 16 } };
    for (int s = 0; s < 4; s++) {
        const uint32_t ea = st[s][0], n = st[s][1];
        if (!ea || !n) continue;
        if (!spu_native_ea_ok(ea, n)) return 0;
        crc_bytes(&a, &b, vm_base + ea, n);
    }
    return ((uint64_t)a << 32 | b) | 1u;
}

/* (npc-cost, 2026-12-04) PS3_PC_GPUSKIN's default when it is unset: 4 (owned meshes, skinning on the GPU) whenever the
 * skinned draws can reach the renderer as native lists -- the engine's lists (PS3_PC_RENDER bit 4, on by default) and
 * Edge's (PS3_PC_EDGE_LISTS, on by default) -- and this is not a job replay (which compares the job's own CPU skinning);
 * else 0 (the job skins on the CPU, as before). Also 0 when the GPU vertex conversion is off or not offered
 * (rsx_pcr_raw_on: PS3_PC_RENDER without bit 32, Intel GPUs, no dynamic vertex input; GitHub #157 / #162). Measured on a crowded street (m07, NPCs held in view): the draw thread
 * 7.0 -> 5.5 ms a frame, fps +11%, 1% low +15%. PS3_PC_GPUSKIN=0 is the old path. */
int edge_gskin_default(void)
{
    const char* e = getenv("PS3_PC_EDGE_LISTS");
    /* (mg64) not with edge-gpu's GPU Edge (PS3RECOMP_EDGE_GPU set and not 0): the two do the same job two ways, and its
     * check mode (=2) found the stand-in's segments compared against words the job never made; PS3_PC_GPUSKIN=4 set
     * by hand still turns the stand-in on */
    const char* g = getenv("PS3RECOMP_EDGE_GPU");
    if (g && *g && *g != '0') return 0;
    /* GitHub #157 / #162: and the GPU vertex conversion works here (the skinning twins are raw draws) */
    return !(e && *e == '0') && rsx_pcr_lists_on() && rsx_pcr_raw_on() && !g_spu_jobrec_mode ? 4 : 0;
}

static void mesh_init(void)
{
    const char* e = getenv("PS3_PC_GPUSKIN");
    s_mesh = e && *e ? atoi(e) == 4 : edge_gskin_default() == 4;
    const char* r = getenv("PS3_PC_GPUSKIN_RUN");
    if (r && *r) { const int v = atoi(r); s_run = v < 1 ? 1u : v > (int)EDGE_RUN_MAX ? EDGE_RUN_MAX : (uint32_t)v; }
    if (s_mesh) fprintf(stderr, "[edge-mesh] PS3_PC_GPUSKIN=4: known Edge segments skip the job (owned meshes, GPU skinning), runs of %u a claim\n", s_run);
}
static void mesh_report(void)
{
    char bb[900]; int bp = 0;
    for (int i = 0; i < MS_N && bp < 820; i++) bp += snprintf(bb + bp, sizeof bb - (size_t)bp, "%s %s %llu", i ? "," : "", k_ms[i], (unsigned long long)s_ms[i]);
    fprintf(stderr, "[edge-mesh]%s | %llu MB owned\n", bb, (unsigned long long)(s_mt_bytes >> 20));
}

/* the job's own atomic, through its channels (LS 0x80, as 0x5398) */
static inline uint32_t mfc_atomic(spu_context* ctx, uint32_t ea, uint32_t cmd)
{
    u128 v;
    v._u32[0] = v._u32[1] = v._u32[2] = v._u32[3] = 0x80u; spu_wrch(ctx, MFC_LSA, v);
    v._u32[0] = v._u32[1] = v._u32[2] = v._u32[3] = ea;    spu_wrch(ctx, MFC_EAL, v);
    v._u32[0] = v._u32[1] = v._u32[2] = v._u32[3] = cmd;   spu_wrch(ctx, MFC_Cmd, v);
    const u128 r = spu_rdch(ctx, MFC_RdAtomicStat);
    return r._u32[0];
}

/* guest command-buffer words as an SPU PUT leaves them: top-down (the first word last), reservations told */
static void guest_words(spu_context* ctx, uint32_t ea, const uint32_t* w, uint32_t n)
{
    uint8_t* d = vm_base + ea;
    for (uint32_t i = n; i-- > 1u; ) { const uint32_t be = __builtin_bswap32(w[i]); memcpy(d + 4u * i, &be, 4); }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((uint32_t*)d, __builtin_bswap32(w[0]), __ATOMIC_RELEASE);
    const uint32_t a0 = ea & ~127u, a1 = (ea + 4u * n - 1u) & ~127u;
    for (uint32_t a = a0; ; a += 128u) {
        if (spu_coh_is_reserved(a)) {
            const uint64_t m = spu_lockline_mask_ea(a);
            spu_lockline_lock_mask(m);
            spu_coh_notify_write_except(a, ctx);
            spu_lockline_unlock_mask(m);
        }
        if (a == a1) break;
    }
    if (g_spu_put_hook) g_spu_put_hook(ea, 4u * n);
}

static _Thread_local uint32_t* t_mops;   /* 4096 words */
static _Thread_local uint32_t* t_mhole;  /* 4096 words */
static void edge_standin(spu_context* ctx, EdgeMesh* m, const EdgePeek* pk)
{
    if (!t_mops) t_mops = (uint32_t*)malloc(4096u * 4u);
    if (!t_mhole) t_mhole = (uint32_t*)malloc(4096u * 4u);
    const uint32_t nw = m->hole_bytes >> 2;
    uint32_t nh = 0, id = 0;
    int fresh = 1;
    if ((__atomic_fetch_add(&m->uses, 1u, __ATOMIC_RELAXED) & 63u) == 0 && seg_crc(pk) != m->scrc) {
        fresh = 0; __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); MSADD(MS_STALE);
    }
    if (fresh && t_mops && t_mhole) {
        uint32_t* o = t_mops; uint32_t n = 0;
        o[n++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * m->nreg); o[n++] = m->nreg;
        for (uint32_t r = 0; r < m->nreg; r++) { o[n++] = (uint32_t)m->regi[r] << 2; o[n++] = m->regv[r]; }
        const uint64_t pv = (uint64_t)(uintptr_t)&m->pm;
        o[n++] = ((uint32_t)PCR_OP_MESH << 24) | (4u + 12u * m->npal);
        o[n++] = (uint32_t)pv; o[n++] = (uint32_t)(pv >> 32); o[n++] = m->pm.key; o[n++] = m->npal;
        int ok = 1;
        const uint32_t base = pk->desc[2];
        float org[3] = { 0, 0, 0 };
        if (m->org) {
            const uint32_t oa = pk->desc[5] + m->org - 1u;
            if (!spu_native_ea_ok(oa, 2u * m->org_st + 4u)) ok = 0;
            else for (int r = 0; r < 3; r++) { const uint32_t u = G32(oa + (uint32_t)r * m->org_st); memcpy(&org[r], &u, 4); }
        }
        for (uint32_t i = 0; i < m->npal && ok; i++) {
            const uint32_t ea = base + m->pal_off[i];
            if (!spu_native_ea_ok(ea, 48)) { ok = 0; break; }
            for (uint32_t k = 0; k < 12u; k++) o[n++] = G32(ea + 4u * k);
            if (m->org) for (int r = 0; r < 3; r++) {   /* row r's translation, relative to the origin as the job makes it */
                float t; memcpy(&t, &o[n - 12u + 4u * r + 3u], 4); t -= org[r]; memcpy(&o[n - 12u + 4u * r + 3u], &t, 4);
            }
        }
        o[n++] = ((uint32_t)PCR_OP_DRAW << 24) | 3u; o[n++] = m->ix_off; o[n++] = m->ix_fmt; o[n++] = m->pm.nidx;
        o[n++] = (uint32_t)PCR_OP_END << 24;
        if (ok) id = rsx_pcr_list_submit(o, n, 1);
        if (id) {
            t_mhole[nh++] = 0x00080100u; t_mhole[nh++] = PCR_TOKEN_MAGIC; t_mhole[nh++] = id;
            for (uint32_t r = 0; r < m->nreg; ) {
                uint32_t k = 1;
                while (r + k < m->nreg && m->regi[r + k] == m->regi[r] + k && k < 2047u) k++;
                t_mhole[nh++] = (k << 18) | ((uint32_t)m->regi[r] << 2);
                for (uint32_t i = 0; i < k; i++) t_mhole[nh++] = m->regv[r + i];
                r += k;
            }
            if (nh > nw) { nh = 0; id = 0; }
        }
    }
    if (!id) MSADD(MS_LOST);
    if (!t_mhole) return;   /* (only if the first malloc failed) */
    /* the rest of the hole: NOP skips (count <= 2047) */
    while (nh < nw) {
        const uint32_t k = (nw - nh - 1u) > 2047u ? 2047u : (nw - nh - 1u);
        t_mhole[nh++] = 0x40000100u | (k << 18);
        for (uint32_t i = 0; i < k; i++) t_mhole[nh++] = 0;
    }
    guest_words(ctx, pk->desc[0], t_mhole, nw);
    MSADD(MS_STOOD);
}

/* the previous capture on this thread, now that its hole and index data are in guest memory */
static void mesh_verify(void)
{
    EdgeMesh* m = t_ver.m;
    const uint32_t hea = t_ver.hole_ea;
    t_ver.m = NULL;
    const uint32_t nw = m->hole_bytes >> 2;
    uint32_t p = 0, last = 0;
    int ok = spu_native_ea_ok(hea, m->hole_bytes);
    while (ok && p < nw) {
        const uint32_t w = G32(hea + 4u * p), type = w >> 29;
        if ((type != 0 && type != 2) || (w & 3u) || ((w >> 13) & 7u)) { ok = 0; break; }
        last = w & 0x1FFCu; p += 1u + ((w >> 18) & 0x7FFu);
    }
    if (!ok || p != nw || last != 0x0100u) { MSADD(MS_VHOLE); __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); return; }
    const uint32_t ea = 0xC0000000u + m->ix_off, bytes = 2u * m->pm.nidx;
    uint8_t* ix = ((m->ix_fmt & 15u) == 0 && (m->ix_fmt & 0x10u) && m->ix_off < 0x10000000u && spu_native_ea_ok(ea, bytes)) ? (uint8_t*)malloc(bytes) : NULL;
    if (!ix) { MSADD(MS_VIDX); __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); return; }
    memcpy(ix, vm_base + ea, bytes);
    for (uint32_t i = 0; i < m->pm.nidx; i++)
        if (((uint32_t)ix[2 * i] << 8 | ix[2 * i + 1]) >= m->pm.numv) { free(ix); MSADD(MS_VIDX); __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); return; }
    m->pm.idx = ix;
    __atomic_fetch_add(&s_mt_bytes, bytes, __ATOMIC_RELAXED);
    __atomic_store_n(&m->state, 1u, __ATOMIC_RELEASE);
    MSADD(MS_KNOWN);
}

static void mesh_never(uint64_t sig)
{
    EdgeMesh* m = (EdgeMesh*)calloc(1, sizeof(EdgeMesh));
    if (!m) return;
    m->sig = sig; m->state = 2;
    if (!mt_insert(m)) free(m);
}
/* a converted hole of the peeked segment: a candidate mesh */
static void edge_capture(spu_context* ctx, const EdgeConv* c, uint32_t hole_bytes)
{
    const EdgePeek* pk = &t_peek;
    if (!pk->valid || ctx->gpr[5]._u32[0] != pk->desc[0]) { MSADD(MS_PEEKMISS); return; }
    if (mt_find(pk->sig)) return;
    const pcr_skin* bk = c->sk;
    if (!bk || !c->sk_key || !(bk->pad & 1u)) return;
    const uint32_t numv = bk->numv, npal = bk->npal, nidx = c->d_nidx;
    if (!numv || numv > 65536u || !npal || npal > 255u || !nidx || nidx > 3u * 65536u || (hole_bytes & 3u) || hole_bytes > 0x4000u ||
        c->nreg > 256u) { MSADD(MS_BIG); mesh_never(pk->sig); return; }
    /* the palette: matrix i of the kernel's palette = run 1 (info word 12 low = offset, word 13 low = bytes), then run 2
     * (word 13 high = offset, word 14 high = bytes), 48 bytes (3 rows) each, from the descriptor's palette base */
    const uint32_t* in = pk->info;
    const uint32_t off1 = in[12] & 0xFFFFu, n1 = (in[13] & 0xFFFFu) / 48u, off2 = in[13] >> 16, n2 = (in[14] >> 16) / 48u;
    if (npal > n1 + n2) { MSADD(MS_PALLAY); mesh_never(pk->sig); return; }
    uint32_t pal_off[256];
    const uint32_t* bp = (const uint32_t*)((const uint8_t*)bk + bk->pal_off);
    /* the translations: the job's = the guest's - an origin (camera-relative), found in the viewport block (descriptor
     * word 5, 0x80 bytes) as three floats, contiguous or a 4x4 matrix's column; none if they are equal */
    uint32_t org = 0, org_st = 0;
    for (uint32_t i = 0; i < npal; i++) {
        const uint32_t ea = pk->desc[2] + (i < n1 ? off1 + 48u * i : off2 + 48u * (i - n1));
        if (!spu_native_ea_ok(ea, 48)) break;
        for (int r = 0; r < 3 && !org; r++) if (G32(ea + 16u * r + 12u) != bp[12u * i + 4u * r + 3u]) org = ~0u;
    }
    if (org == ~0u) {
        org = 0;
        const uint32_t vb = pk->desc[5];
        for (uint32_t st = 4; st <= 16u && !org && spu_native_ea_ok(vb, 0x80); st += 12u)
            for (uint32_t x = 0; x + 2u * st + 4u <= 0x80u && !org; x += 4u) {
                float c[3];
                for (int r = 0; r < 3; r++) { const uint32_t u = G32(vb + x + (uint32_t)r * st); memcpy(&c[r], &u, 4); }
                int good = 1;
                for (uint32_t i = 0; i < npal && good; i++) {
                    const uint32_t ea = pk->desc[2] + (i < n1 ? off1 + 48u * i : off2 + 48u * (i - n1));
                    for (int r = 0; r < 3 && good; r++) {
                        const uint32_t gu = G32(ea + 16u * r + 12u), ku = bp[12u * i + 4u * r + 3u];
                        float g, k; memcpy(&g, &gu, 4); memcpy(&k, &ku, 4);
                        const float d = (g - c[r]) - k, tol = 1e-3f * (fabsf(k) > 1.0f ? fabsf(k) : 1.0f);
                        good = d <= tol && d >= -tol;
                    }
                }
                if (good) { org = 1u + x; org_st = st; }
            }
        if (!org) {
            static int nlo;
            if (__atomic_fetch_add(&nlo, 1, __ATOMIC_RELAXED) < 3 && spu_native_ea_ok(pk->desc[5], 0x80)) {
                char l[700]; int lp = snprintf(l, sizeof l, "[edge-mesh] no origin for the translations in the viewport block 0x%08X:", pk->desc[5]);
                for (uint32_t k = 0; k < 32u; k++) lp += snprintf(l + lp, sizeof l - (size_t)lp, " %08X", G32(pk->desc[5] + 4u * k));
                fprintf(stderr, "%s\n", l);
            }
        }
    }
    for (uint32_t i = 0; i < npal; i++) {
        pal_off[i] = i < n1 ? off1 + 48u * i : off2 + 48u * (i - n1);
        const uint32_t ea = pk->desc[2] + pal_off[i];
        int same = spu_native_ea_ok(ea, 48);
        for (uint32_t k = 0; same && k < 12u; k++) same = G32(ea + 4u * k) == bp[12u * i + k] || (org && (k & 3u) == 3u);
        if (!same) {
            static int nlog;
            if (__atomic_fetch_add(&nlog, 1, __ATOMIC_RELAXED) < 4) {
                char l[600]; int lp = snprintf(l, sizeof l, "[edge-mesh] palette differs: matrix %u of %u (runs 0x%X x%u, 0x%X x%u), base 0x%08X: guest",
                                               i, npal, off1, n1, off2, n2, pk->desc[2]);
                for (uint32_t k = 0; k < 12u && spu_native_ea_ok(ea, 48); k++) lp += snprintf(l + lp, sizeof l - (size_t)lp, " %08X", G32(ea + 4u * k));
                lp += snprintf(l + lp, sizeof l - (size_t)lp, " | kernel");
                for (uint32_t k = 0; k < 12u; k++) lp += snprintf(l + lp, sizeof l - (size_t)lp, " %08X", bp[12u * i + k]);
                fprintf(stderr, "%s\n", l);
            }
            MSADD(MS_PALBAD); mesh_never(pk->sig); return;
        }
    }
    const uint64_t vbytes = 64ull * numv;
    if (__atomic_load_n(&s_mt_bytes, __ATOMIC_RELAXED) + vbytes > MT_CAP) { MSADD(MS_BIG); return; }
    EdgeMesh* m = (EdgeMesh*)calloc(1, sizeof(EdgeMesh) + 4u * npal + 6u * c->nreg + 8u);
    float* vtx = (float*)_aligned_malloc((size_t)vbytes, 64);
    if (!m || !vtx) { free(m); if (vtx) _aligned_free(vtx); return; }
    m->pal_off = (uint32_t*)(m + 1);
    m->regv = m->pal_off + npal;
    m->regi = (uint16_t*)(m->regv + c->nreg);
    memcpy(m->pal_off, pal_off, 4u * npal);
    for (uint32_t r = 0; r < c->nreg; r++) { m->regi[r] = c->regi[r]; m->regv[r] = c->regv[c->regi[r]]; }
    memcpy(vtx, (const uint8_t*)bk + bk->vtx_off, (size_t)vbytes);
    m->pm.magic = PCR_MESH_MAGIC; m->pm.numv = numv; m->pm.nidx = nidx; m->pm.key = c->sk_key; m->pm.vtx = vtx; m->pm.idx = NULL;
    m->sig = pk->sig; m->state = 0; m->hole_bytes = hole_bytes; m->npal = npal; m->nreg = c->nreg;
    m->ix_off = c->d_ixoff; m->ix_fmt = c->d_ixfmt; m->org = org; m->org_st = org_st;
    m->scrc = seg_crc(pk);
    if (org) MSADD(MS_ORG);
    if (!mt_insert(m)) { _aligned_free(vtx); free(m); return; }
    __atomic_fetch_add(&s_mt_bytes, vbytes, __ATOMIC_RELAXED);
    MSADD(MS_LEARN);
    t_ver.m = m; t_ver.hole_ea = pk->desc[0];
}

static int edge_claim(spu_context* ctx)
{
    if (__builtin_expect(s_mesh < 0, 0)) mesh_init();
    if (!s_mesh || g_spu_jobrec_mode || !rsx_pcr_lists_on()) return 0;
    if ((MSADD(MS_CALLS) & 0x3FFFu) == 0x3FFFu) mesh_report();
    if (t_ver.m) mesh_verify();
    t_peek.valid = 0;
    uint8_t* ls = ctx->ls;
    const uint32_t line = ER32(ls, ctx->gpr[3]._u32[0] + 4u);
    if (!line || (line & 127u) || !spu_native_ea_ok(line, 128)) return 0;
    /* (m4f) a RUN of consecutive known segments with one GETLLAR / PUTLLC (PS3_PC_GPUSKIN_RUN=<n>, default 16, 1 = one
     * segment a claim as before): if another SPU took the first ones meanwhile, the rest of the run is still claimed */
    EdgePeek pk[EDGE_RUN_MAX];
    EdgeMesh* ms[EDGE_RUN_MAX];
    for (int it = 0; it < 4096; it++) {
        const uint32_t cnt = G16(line + 2u), idx = G16(line + 4u), base = G32(line + 12u);
        if (cnt <= idx) return 0;                       /* nothing left: the lifted claim finds the same */
        uint32_t k = 0;
        while (k < s_run && idx + k < cnt) {
            if (!seg_read(base + 32u * (idx + k), &pk[k])) { if (!k) { MSADD(MS_NOREAD); return 0; } break; }
            EdgeMesh* m = mt_find(pk[k].sig);
            if (!m || __atomic_load_n(&m->state, __ATOMIC_ACQUIRE) != 1u) {
                if (k) break;
                MSADD(m ? MS_NOTYET : MS_UNKNOWN);
                pk[0].valid = 1; t_peek = pk[0];
                return 0;                               /* the lifted claim takes it (or whatever is next by then) */
            }
            ms[k++] = m;
        }
        (void)mfc_atomic(ctx, line, 0xD0u);             /* GETLLAR */
        const uint32_t cnt2 = (uint32_t)ls[0x82] << 8 | ls[0x83], idx2 = (uint32_t)ls[0x84] << 8 | ls[0x85], base2 = ER32(ls, 0x8Cu);
        if (base2 != base || idx2 < idx || idx2 >= idx + k || cnt2 <= idx2) { MSADD(MS_RETRY); continue; }   /* another SPU took them */
        const uint32_t end = idx + k < cnt2 ? idx + k : cnt2;
        ls[0x84] = (uint8_t)(end >> 8); ls[0x85] = (uint8_t)end;
        if (mfc_atomic(ctx, line, 0xB4u) != 0) { MSADD(MS_RETRY2); continue; }   /* PUTLLC lost: again */
        MSADD(MS_RUNS);
        for (uint32_t j = idx2 - idx; j < end - idx; j++) edge_standin(ctx, ms[j], &pk[j]);
    }
    return 0;
}

static int edge_endhole(spu_context* ctx)
{
    if (__builtin_expect(s_on < 0, 0)) {
        const char* e = getenv("PS3_PC_EDGE_LISTS");
        const char* d = getenv("PS3_PC_EDGE_DUMP");
        s_dump = d && *d ? atoi(d) : 0;
        s_on = !(e && *e == '0');
        fprintf(stderr, "[edge-lists] Edge Geometry's draws as native lists (PS3_PC_EDGE_LISTS): %s%s\n", s_on ? "on" : "off",
                s_on && !rsx_pcr_lists_on() ? " (but the engine's lists are off: PS3_PC_RENDER bit 4)" : "");
    }
    if (!s_on || g_spu_jobrec_mode || !rsx_pcr_lists_on()) return 0;
    if (ctx->gpr[0]._u32[0] != EDGE_DRAWRET || !ctx->gpr[5]._u32[0]) { edge_note(3); return 0; }
    uint8_t* ls = ctx->ls;
    const uint32_t rec = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~3u;
    const uint32_t b = ER32(ls, rec), e = ER32(ls, rec + 4), cur = ER32(ls, rec + 8);
    if ((b & 3u) || (cur & 3u) || b >= cur || cur > e || e > SPU_LS_SIZE || cur - b > 0x4000u) { t_why = 9; t_word = cur - b; goto kept; }
    {
        if (!t_ec) { t_ec = (EdgeConv*)calloc(1, sizeof(EdgeConv)); if (!t_ec) return 0; }
        EdgeConv* c = t_ec;
        const uint32_t nw = (cur - b) >> 2;
        uint32_t nd = 0;
        const int ok = edge_convert(c, ls, b, nw, &nd);
        if (s_dump > 0) {
            static int nd_; if (__atomic_fetch_add(&nd_, 1, __ATOMIC_RELAXED) < s_dump) {
                char line[4096]; int lp = 0;
                lp += snprintf(line, sizeof line, "[edge-lists] hole ea 0x%08X ls 0x%05X..0x%05X (end 0x%05X) %s:", ctx->gpr[5]._u32[0], b, cur, e, ok ? "converted" : "kept");
                for (uint32_t i = 0; i < nw && lp < 3900; i++) lp += snprintf(line + lp, sizeof line - (size_t)lp, " %08X", ER32(ls, b + 4 * i));
                if (!ok) lp += snprintf(line + lp, sizeof line - (size_t)lp, " | why %u word 0x%X", t_why, t_word);
                fprintf(stderr, "%s\n", line);
            }
        }
        if (!ok) goto kept;
        edge_fmt_census(c);
        if (s_mesh > 0 && nd == 1) edge_capture(ctx, c, e - b);   /* (m4c) c keeps the draw's registers and skin block */
        t_peek.valid = 0;
        for (uint32_t i = 0; i < c->nout; i++) EP32(ls, b + 4 * i, c->out[i]);
        EP32(ls, rec + 8, b + 4 * c->nout);
        __atomic_fetch_add(&s_draws, nd, __ATOMIC_RELAXED);
        edge_note(1);
        return 0;   /* the lifted 0x7EC0 ends the hole as before */
    }
kept:
    if (t_why < 16) { __atomic_fetch_add(&s_why[t_why], 1, __ATOMIC_RELAXED); s_wm[t_why] = t_word; }
    t_why = 0;
    edge_note(2);
    return 0;
}

__attribute__((constructor)) static void edge_lists_register(void)
{
    spu_native_register(EDGE_IMAGE, EDGE_ENDHOLE, edge_endhole);
    spu_native_register(EDGE_IMAGE, EDGE_CLAIM, edge_claim);   /* (m4c) PS3_PC_GPUSKIN=4 */
}
