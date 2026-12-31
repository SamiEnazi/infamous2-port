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
#include "ps3emu/ps3_edge223.h"
#include "ps3emu/pc_skin.h"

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
    uint32_t ops[6144]; uint32_t nops;   /* (pc/skin: room for a blended palette) */
    uint32_t regv[2048]; uint16_t regi[2048]; uint8_t regt[2048]; uint32_t nreg;   /* final values, first-touch order */
    uint32_t regs_at;
    uint32_t out[1100]; uint32_t nout;
    const pcr_skin* sk; uint32_t sk_key, d_ixoff, d_ixfmt, d_nidx;   /* (m4c) the draw's skin block and index array */
} EdgeConv;
static _Thread_local EdgeConv* t_ec;

static int ec_put(EdgeConv* c, uint32_t w) { if (c->nops >= 6144u) return 0; c->ops[c->nops++] = w; return 1; }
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

/* (gfx2, 2026-12-19) PS3_PC_LIST_FINAL_HOST (default 1; 0 = as before; the same switch as job 204's): the registers
 * the hole leaves behind go with the list as one PCR_OP_REGS (rsx_pcr_list_submit_fin, applied where the walker meets
 * the token), so the hole is the token and the NOP skip only -- no register words after the token for the walker. */
static int s_efin = -1;
static _Thread_local uint32_t* t_efin;
static inline int efin_on(void)
{
    if (__builtin_expect(s_efin < 0, 0)) { const char* e = getenv("PS3_PC_LIST_FINAL_HOST"); s_efin = !(e && *e == '0'); }
    return s_efin;
}
/* n registers, register i's index ri(i) and value rv(i), as one PCR_OP_REGS in t_efin; its words (0 = none, write them) */
#define EFIN_BUILD(n_, ri_, rv_) ({ \
    uint32_t nf_ = 0; \
    if (efin_on() && (n_) && 2u + 2u * (n_) <= PCR_FIN_MAX && (t_efin || (t_efin = (uint32_t*)malloc(PCR_FIN_MAX * 4u)))) { \
        t_efin[nf_++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * (n_)); t_efin[nf_++] = (n_); \
        for (uint32_t r_ = 0; r_ < (n_); r_++) { t_efin[nf_++] = (uint32_t)(ri_(r_)) << 2; t_efin[nf_++] = (rv_(r_)); } \
    } \
    nf_; })

/* (pc/skin) A piece the job itself still skins the old way (its mesh is not known yet, or never will be) carries the game's
 * own palette: the newest pose. While its character is shown between two poses, such a piece would run ahead of the rest
 * of the body, so its list also gets the same matrices blended (PCR_OP_SKPAL). A matrix that is not the character's own
 * (the extra one of descriptor word 3) stays as the job made it.
 * s_pose: pieces drawn from poses, pieces from the game's palette, job pieces given a blended palette, matrices left */
static uint64_t s_pose[5];
#define POADD(i, n) __atomic_fetch_add(&s_pose[i], (uint64_t)(n), __ATOMIC_RELAXED)
static inline uint32_t G32(uint32_t ea);
static void edge_blend_pal(EdgeConv* c, const uint32_t took[8], const pcr_skin* bk)
{
    pc_skin_ref r;
    const uint32_t ib = took[1], npal = bk->npal;
    if (!pc_skin_on() || !ib || (ib & 15u) || !spu_native_ea_ok(ib, 0x50) || !spu_native_ea_ok(took[5], 0x80) || !npal || npal > 255u) return;
    if (!pc_skin_find(0, took[2], took[3] ? 0u : 48u, &r) || !pc_skin_moves(&r)) return;
    const uint32_t i12 = G32(ib + 48u), i13 = G32(ib + 52u), i14 = G32(ib + 56u);   /* (edge_capture_body: the palette's two runs) */
    const uint32_t off1 = i12 & 0xFFFFu, n1 = (i13 & 0xFFFFu) / 48u, off2 = i13 >> 16, n2 = (i14 >> 16) / 48u;
    float org[3];
    for (uint32_t k = 0; k < 3u; k++) { const uint32_t u = G32(took[5] + 0x74u + 4u * k); memcpy(&org[k], &u, 4); }
    if (c->nops + 2u + 12u * npal + 8u > 6144u) return;
    const float* kp = (const float*)((const uint8_t*)bk + bk->pal_off);
    uint32_t* o = &c->ops[c->nops];
    o[0] = ((uint32_t)PCR_OP_SKPAL << 24) | (1u + 12u * npal); o[1] = npal;
    uint32_t left = 0;
    for (uint32_t i = 0; i < npal; i++) {
        const uint32_t off = i < n1 ? off1 + 48u * i : off2 + 48u * (i - n1);
        const float* k = kp + 12u * i;
        float m[12];
        int same = i < n1 + n2 && !(off & 3u) && off + 48u <= r.bones * 48u;
        for (uint32_t e = 0; e < 12u && same; e++) {
            const float g = r.c[off / 4u + e] - ((e & 3u) == 3u ? org[e >> 2] : 0.0f), d = g - k[e], a = fabsf(k[e]);
            same = fabsf(d) <= 1e-3f * (a > 1.0f ? a : 1.0f);   /* (0 for a value that is not finite) */
        }
        if (!same || !pc_skin_palette(&r, &off, 1u, org, m)) { memcpy(m, k, 48); left++; }
        memcpy(&o[2u + 12u * i], m, 48);
    }
    if (left == npal) { POADD(3, left); return; }
    c->nops += 2u + 12u * npal;
    POADD(2, 1); POADD(3, left);
}

/* hole words [b, b + 4n) of ls into c's list + output block; 1 = converted (c->out / c->nout hold the new words)
 * took: the descriptor of the segment at hole_ea */
static int edge_convert(EdgeConv* c, const uint8_t* ls, uint32_t b, uint32_t nw, uint32_t* ndraws_out, uint32_t hole_ea, const uint32_t took[8])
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
                        if (took[0] == hole_ea) edge_blend_pal(c, took, bk);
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
#define EC_RI(r) (c->regi[r])
#define EC_RV(r) (c->regv[c->regi[r]])
    const uint32_t nfin = EFIN_BUILD(c->nreg, EC_RI, EC_RV);
#undef EC_RI
#undef EC_RV
    uint32_t need = pad + 3;
    if (!nfin) for (uint32_t r = 0; r < c->nreg; ) {
        uint32_t k = 1;
        while (r + k < c->nreg && c->regi[r + k] == c->regi[r] + k && k < 2047u) k++;
        need += 1 + k; r += k;
    }
    if (need > nw || need > 1100u) { t_why = 7; t_word = need; return 0; }
    const uint32_t id = nfin ? rsx_pcr_list_submit_fin(c->ops, c->nops, ndraws, NULL, t_efin, nfin)
                             : rsx_pcr_list_submit(c->ops, c->nops, ndraws);
    if (!id) { t_why = 8; return 0; }
    for (uint32_t i = 0; i < pad; i++) c->out[c->nout++] = 0;
    c->out[c->nout++] = 0x00080100u; c->out[c->nout++] = PCR_TOKEN_MAGIC; c->out[c->nout++] = id;
    if (!nfin) for (uint32_t r = 0; r < c->nreg; ) {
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
 * Key: the info block and what the job reads of the descriptor (seg_key); the bytes of the index, vertex and weight
 * streams are checked again every 64th stand-in and after a second without one.
 * [edge-mesh] line every 16384 claim calls.
 *
 * THE MESH STORE (skin-store, 2026-12-14; PS3_PC_GPUSKIN_STORE=0 = as before it). Before: the key also held descriptor
 * word 7, which the job never reads: the high half is the batch's place in the frame's draw order (0x351D88, then remapped and the array sorted by it: 0xF444C), the low half
 * the segment's number in the batch. Every time an NPC came or went, everything after it in the list got new numbers and
 * its meshes were learned again as new ones; the store filled its 768 MB in ~5 minutes of city (39,680 "meshes"), learned
 * nothing more for the rest of the session, and job 223 went back to the CPU (GitHub #15's 17-minute log). Those copies
 * also shared half their hash, so the 128-probe chains ran full long before that. Now:
 *  - the key is what the job really reads; the table's place comes from all the bits of the key;
 *  - the vertex rows + indexes (EdgeGeom) are kept once per CONTENT: segments at other addresses (a model streamed in
 *    again, another output format: the shadow passes) share them;
 *  - a lifetime: over 7/8 of its budget (a share of the PC's RAM: rsx_pcr_mesh_budget) the store drops what was not used
 *    for the longest, at most 64 meshes a step and a step per 4 ms, until it is under 3/4;
 *  - reclamation: a mesh taken out of the table is freed when (1) every thread that was inside a claim at that moment has
 *    left it (s_rd: an epoch per reader) and (2) no list that names it is waiting for the draw thread (pcr_mesh.refs:
 *    taken at submission, given back by rsx_pcr_lists.c when the list ran or was dropped). The GPU never reads this
 *    memory: the renderer's copies have their own lifetime, keyed by uid / guid, which are never used twice. */
extern uint8_t* vm_base;
#include <immintrin.h>
extern int  spu_coh_is_reserved(uint32_t);
extern void spu_coh_notify_write_except(uint32_t, const void*);
extern uint64_t spu_lockline_mask_ea(uint32_t);
extern void spu_lockline_lock_mask(uint64_t);
extern void spu_lockline_unlock_mask(uint64_t);
extern void (*g_spu_put_hook)(uint32_t ea, uint32_t size);
/* the engine's count of "mesh bytes were replaced in place" (a live mod; rsx_pcr_lists.c), from mesh_init_once on */
static const volatile uint32_t s_gen_none;
static const volatile uint32_t* s_gen = &s_gen_none;
/* 1: m was last compared before such a moment. (No branch of its own at its users: their speed profile stays theirs.) */
#define MESH_OLD(m) (__atomic_load_n(&(m)->gen, __ATOMIC_RELAXED) != __atomic_load_n(s_gen, __ATOMIC_ACQUIRE))
extern unsigned long long ps3_ms_now(void);

#define EDGE_CLAIM 0x5428u   /* claim the next segment: GETLLAR / PUTLLC on the work-queue line, the descriptor GET */
static int s_mesh = -1;
#define EDGE_RUN_MAX 64u
static uint32_t s_run = 16;   /* (m4f) PS3_PC_GPUSKIN_RUN: known segments claimed with one PUTLLC */
enum { MS_CALLS, MS_STOOD, MS_UNKNOWN, MS_NOTYET, MS_LEARN, MS_KNOWN, MS_VHOLE, MS_VIDX, MS_PALBAD, MS_PALLAY, MS_BIG,
       MS_LOST, MS_RETRY, MS_PEEKMISS, MS_NOREAD, MS_ORG, MS_STALE, MS_RETRY2, MS_RUNS, MS_N };
static uint64_t s_ms[MS_N];
/* (skin-store) */
enum { SS_SAMESEG, SS_SAMEGEO, SS_SAMEGEO_B, SS_NOSLOT, SS_EVICT, SS_EVICT_B, SS_FREED, SS_STEPS, SS_N };
static uint64_t s_ss[SS_N];
#define SSADD(i, n) __atomic_fetch_add(&s_ss[i], (uint64_t)(n), __ATOMIC_RELAXED)
/* PS3_PC_GPUSKIN_CENSUS=1 (pc-port-design M4b): how many segments make a mesh (one palette, one stream description, info
 * blocks in a row: the PPU's loop in 0x184170), a palette and a batch (descriptor word 7's high half), and where a
 * stood-in segment's time goes (TSC): [edge-census] with every [edge-mesh] line */
enum { CS_SEG, CS_MESH, CS_PAL, CS_BATCH, CS_NPAL, CS_T_LOOK, CS_T_CLAIM, CS_T_PAL, CS_T_SUBMIT, CS_T_HOLE, CS_T_ALL, CS_CALLS, CS_W3, CS_BIAS, CS_N };
static uint64_t s_cs[CS_N];
static int s_census;
#define CSADD(i, n) __atomic_fetch_add(&s_cs[i], (uint64_t)(n), __ATOMIC_RELAXED)
static inline uint64_t cs_t(void) { return s_census ? __builtin_ia32_rdtsc() : 0u; }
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
    uint32_t last;       /* (skin-store) ms of the last stand-in */
    uint32_t gen;        /* *s_gen when its streams were last compared */
    uint64_t sig2;       /* (skin-store) the store's key, whatever the switch (the counters) */
    uint64_t epoch;      /* retired at */
    struct EdgeMesh* rnext;
    struct EdgeGeom* geo;   /* the shared rows + indexes (NULL: its own, pm.vtx / pm.idx) */
    uint32_t* pal_off;   /* per matrix: byte offset from the descriptor's palette base (word 2) */
    uint32_t pal_end;    /* (pc/skin) the last of them + 48; 0 = the vertex rows do not name the character's bones */
    uint16_t* regi; uint32_t* regv;
} EdgeMesh;
#define MT_N 65536u
static EdgeMesh* s_mt[MT_N];
static uint64_t s_mt_bytes;
#define MT_CAP (768ull << 20)

static inline uint32_t G32(uint32_t ea) { const uint8_t* p = vm_base + ea; return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline uint32_t G16(uint32_t ea) { const uint8_t* p = vm_base + ea; return (uint32_t)p[0] << 8 | p[1]; }

/* ---- (skin-store) the store: see the header above ---------------------------------------------------------------- */
typedef struct EdgeGeom {
    struct EdgeGeom* next;
    uint64_t h, guid;
    uint32_t numv, nidx, refs, pad;   /* refs: meshes that use it (under s_st_lk) */
    float* vtx; uint8_t* idx;
} EdgeGeom;
#define GT_N 16384u
#define MT_GONE ((EdgeMesh*)(uintptr_t)1)   /* a slot whose mesh was taken out: readers go past it */
#define ST_IDLE_MAX 60000u                  /* ms unused before a mesh may go; halved per pass over the table while over budget */
#define ST_IDLE_MIN 1000u
static int s_store = -1;                    /* PS3_PC_GPUSKIN_STORE (default 1) */
static uint64_t s_budget = MT_CAP;          /* PS3_PC_GPUSKIN_MB=<n>: a small one (tests) */
static EdgeGeom* s_gt[GT_N];
static uint32_t s_gt_n, s_mt_used;          /* contents, segments (under s_st_lk) */
static uint64_t s_uid = 1;
static volatile long s_st_lk;               /* writers of the tables; readers take no lock */
static void st_lock(void) { while (__atomic_exchange_n(&s_st_lk, 1L, __ATOMIC_ACQUIRE)) while (__atomic_load_n(&s_st_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); }
static void st_unlock(void) { __atomic_store_n(&s_st_lk, 0L, __ATOMIC_RELEASE); }
static inline void* st_alloc(size_t n) { return s_store > 0 ? rsx_pcr_mesh_alloc(n) : _aligned_malloc(n, 64); }
static inline void st_free(void* p) { if (!p) return; if (s_store > 0) rsx_pcr_mesh_free(p); else _aligned_free(p); }

/* readers: the epoch a thread entered its claim at, 0 = outside */
#define RD_N 256u
static struct { _Alignas(64) uint64_t e; } s_rd[RD_N];
static uint32_t s_rd_n;
static uint64_t s_epoch = 1;
static _Thread_local uint32_t t_rd;         /* slot + 1; ~0: none left (that thread stands nothing in) */
static int rd_enter(void)
{
    if (__builtin_expect(!t_rd, 0)) { const uint32_t i = __atomic_fetch_add(&s_rd_n, 1u, __ATOMIC_SEQ_CST); t_rd = i < RD_N ? i + 1u : ~0u;
        if (i == RD_N) fprintf(stderr, "[edge-lists] %u threads have read the kept meshes: the job itself runs on new ones\n", RD_N); }
    if (t_rd == ~0u) return 0;
    __atomic_store_n(&s_rd[t_rd - 1u].e, __atomic_load_n(&s_epoch, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* the table is read after the epoch is seen */
    return 1;
}
static void rd_leave(void) { __atomic_store_n(&s_rd[t_rd - 1u].e, 0u, __ATOMIC_RELEASE); }
static int rd_past(uint64_t e)   /* nobody inside who entered before e */
{
    const uint32_t n = __atomic_load_n(&s_rd_n, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < n && i < RD_N; i++) { const uint64_t v = __atomic_load_n(&s_rd[i].e, __ATOMIC_SEQ_CST); if (v && v < e) return 0; }
    return 1;
}

static inline uint32_t mt_home(uint64_t sig)
{
    return s_store > 0 ? (uint32_t)((sig * 0x9E3779B97F4A7C15ull) >> 48) & (MT_N - 1u) : (uint32_t)(sig >> 32) & (MT_N - 1u);
}
static EdgeMesh* mt_find(uint64_t sig)
{
    uint32_t i = mt_home(sig);
    for (uint32_t p = 0; p < 128u; p++, i = (i + 1u) & (MT_N - 1u)) {
        EdgeMesh* m = __atomic_load_n(&s_mt[i], __ATOMIC_ACQUIRE);
        if (!m) return NULL;
        if (m != MT_GONE && m->sig == sig) return m;
    }
    return NULL;
}
static int mt_insert(EdgeMesh* m)
{
    uint32_t i = mt_home(m->sig), at = ~0u;
    int r = 0;
    st_lock();
    for (uint32_t p = 0; p < 128u; p++, i = (i + 1u) & (MT_N - 1u)) {
        EdgeMesh* cur = s_mt[i];
        if (cur == MT_GONE) { if (at == ~0u) at = i; continue; }
        if (!cur) { if (at == ~0u) at = i; break; }
        if (cur->sig == m->sig) { at = ~1u; break; }
    }
    if (at < MT_N) { __atomic_store_n(&s_mt[at], m, __ATOMIC_SEQ_CST); s_mt_used++; r = 1; }
    st_unlock();
    if (at == ~0u) SSADD(SS_NOSLOT, 1);
    return r;
}
static EdgeMesh* s_ret;                      /* retired, not freed yet (under s_st_lk) */
/* out of the table (under the lock): readers inside now may still hold it */
static void mt_retire_at(uint32_t i)
{
    EdgeMesh* m = s_mt[i];
    if (s_mt[(i + 1u) & (MT_N - 1u)]) __atomic_store_n(&s_mt[i], MT_GONE, __ATOMIC_SEQ_CST);
    else {   /* the end of its chain: this slot and the GONE ones before it are empty again */
        __atomic_store_n(&s_mt[i], (EdgeMesh*)NULL, __ATOMIC_SEQ_CST);
        for (uint32_t q = (i - 1u) & (MT_N - 1u); s_mt[q] == MT_GONE; q = (q - 1u) & (MT_N - 1u)) __atomic_store_n(&s_mt[q], (EdgeMesh*)NULL, __ATOMIC_SEQ_CST);
    }
    s_mt_used--;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m->epoch = __atomic_add_fetch(&s_epoch, 1u, __ATOMIC_SEQ_CST);
    m->rnext = s_ret; s_ret = m;
}
/* (always_inline: a second caller must not take it out of edge_claim_any, or the release's profile no longer fits that one) */
static inline __attribute__((always_inline)) void mt_retire(EdgeMesh* m)
{
    st_lock();
    uint32_t i = mt_home(m->sig);
    for (uint32_t p = 0; p < 128u; p++, i = (i + 1u) & (MT_N - 1u)) {
        if (s_mt[i] == m) { mt_retire_at(i); break; }
        if (!s_mt[i]) break;   /* another thread took it out */
    }
    st_unlock();
}
/* a content is kept once: the mesh takes the rows + indexes already there, or gives its own */
static uint64_t geo_hash(const pcr_mesh* pm)
{
    uint32_t a = pm->numv * 2654435761u, b = pm->nidx ^ 0x5A5A5A5Au;
    const uint8_t* p = (const uint8_t*)pm->vtx;
    uint64_t v[2];
    for (size_t n = 64u * (size_t)pm->numv; n; n -= 16u, p += 16) { memcpy(v, p, 16); a = (uint32_t)_mm_crc32_u64(a, v[0]); b = (uint32_t)_mm_crc32_u64(b, v[1]); }
    p = pm->idx;
    for (uint32_t i = 0; i < pm->nidx; i++) { uint16_t x; memcpy(&x, p + 2u * i, 2); a = _mm_crc32_u16(a, x); if (i & 1u) b = _mm_crc32_u32(b, a); }
    return (uint64_t)a << 32 | b;
}
static void geo_share(EdgeMesh* m)
{
    const uint64_t h = geo_hash(&m->pm), bytes = 64ull * m->pm.numv + 2ull * m->pm.nidx;
    EdgeGeom* ng = (EdgeGeom*)st_alloc(sizeof *ng);
    if (!ng) return;
    void *fv = NULL, *fi = NULL;
    st_lock();
    EdgeGeom** hd = &s_gt[(uint32_t)(h ^ h >> 32) & (GT_N - 1u)];
    EdgeGeom* q = *hd;
    while (q && !(q->h == h && q->numv == m->pm.numv && q->nidx == m->pm.nidx && !memcmp(q->vtx, m->pm.vtx, 64u * (size_t)q->numv) &&
                  !memcmp(q->idx, m->pm.idx, 2u * (size_t)q->nidx))) q = q->next;
    if (q) { q->refs++; fv = (void*)m->pm.vtx; fi = (void*)m->pm.idx; m->pm.vtx = q->vtx; m->pm.idx = q->idx; }
    else {
        q = ng; ng = NULL;
        q->next = *hd; q->h = h; q->guid = __atomic_fetch_add(&s_uid, 1u, __ATOMIC_RELAXED);
        q->numv = m->pm.numv; q->nidx = m->pm.nidx; q->refs = 1u; q->pad = 0u; q->vtx = (float*)m->pm.vtx; q->idx = (uint8_t*)m->pm.idx;
        *hd = q; s_gt_n++;
    }
    m->geo = q; m->pm.guid = q->guid;
    st_unlock();
    if (fv) { __atomic_fetch_sub(&s_mt_bytes, bytes, __ATOMIC_RELAXED); SSADD(SS_SAMEGEO, 1); SSADD(SS_SAMEGEO_B, bytes); }
    st_free(fv); st_free(fi); st_free(ng);
}
static void mesh_free(EdgeMesh* m)
{
    void *fv = NULL, *fi = NULL;
    EdgeGeom* g = m->geo;
    if (g) {
        st_lock();
        if (--g->refs) g = NULL;
        else {
            for (EdgeGeom** p = &s_gt[(uint32_t)(g->h ^ g->h >> 32) & (GT_N - 1u)]; *p; p = &(*p)->next) if (*p == g) { *p = g->next; break; }
            s_gt_n--; fv = g->vtx; fi = g->idx;
        }
        st_unlock();
    } else { fv = (void*)m->pm.vtx; fi = (void*)m->pm.idx; }
    const uint64_t b = (fv ? 64ull * m->pm.numv : 0u) + (fi ? 2ull * m->pm.nidx : 0u);
    if (b) { __atomic_fetch_sub(&s_mt_bytes, b, __ATOMIC_RELAXED); SSADD(SS_EVICT_B, b); }
    st_free(fv); st_free(fi); st_free(g); st_free(m);
    SSADD(SS_FREED, 1);
}
/* One small step, by whichever worker ends a claim: free what is retired and no longer held, and while the store is over
 * its mark look at 1,024 slots and take out the meshes unused for s_idle ms. */
static uint32_t s_step_at, s_idle = ST_IDLE_MAX, s_sweep_at;
static int s_sweeping;
static void store_step(uint32_t now)
{
    uint32_t t = __atomic_load_n(&s_step_at, __ATOMIC_RELAXED);
    if (now - t < 4u || !__atomic_compare_exchange_n(&s_step_at, &t, now, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    const uint64_t live = __atomic_load_n(&s_mt_bytes, __ATOMIC_RELAXED);
    const int over = live > s_budget / 8u * 7u || __atomic_load_n(&s_mt_used, __ATOMIC_RELAXED) > MT_N / 2u;
    if (!s_sweeping && !over && !__atomic_load_n(&s_ret, __ATOMIC_RELAXED)) return;
    EdgeMesh* out[64]; uint32_t k = 0;
    st_lock();
    for (EdgeMesh** p = &s_ret; *p && k < 64u; ) {
        EdgeMesh* m = *p;
        if (!__atomic_load_n(&m->pm.refs, __ATOMIC_ACQUIRE) && rd_past(m->epoch) && !__atomic_load_n(&m->pm.refs, __ATOMIC_ACQUIRE)) { *p = m->rnext; out[k++] = m; }
        else p = &m->rnext;
    }
    if (!s_sweeping && over) { s_sweeping = 1; s_idle = ST_IDLE_MAX; }
    else if (s_sweeping && live < s_budget / 4u * 3u && s_mt_used < MT_N / 8u * 3u) s_sweeping = 0;
    if (s_sweeping) {
        uint32_t gone = 0;
        for (uint32_t c = 0; c < 1024u && gone < 64u; c++) {
            EdgeMesh* m = s_mt[s_sweep_at];
            if (m && m != MT_GONE && __atomic_load_n(&m->state, __ATOMIC_ACQUIRE) != 0u &&
                (int32_t)(now - __atomic_load_n(&m->last, __ATOMIC_RELAXED)) > (int32_t)s_idle) { mt_retire_at(s_sweep_at); gone++; }
            s_sweep_at = (s_sweep_at + 1u) & (MT_N - 1u);
            if (!s_sweep_at) s_idle = s_idle / 2u < ST_IDLE_MIN ? ST_IDLE_MIN : s_idle / 2u;   /* a whole pass: not enough yet */
        }
        if (gone) SSADD(SS_EVICT, gone);
    }
    st_unlock();
    for (uint32_t i = 0; i < k; i++) mesh_free(out[i]);
    SSADD(SS_STEPS, 1);
}
/* sets of 64-bit values (65,536 slots): was this one seen before? */
static int seen_before(uint64_t* set, uint64_t v)
{
    if (!v) v = 1;
    uint32_t i = (uint32_t)((v * 0x9E3779B97F4A7C15ull) >> 48) & 65535u;
    for (uint32_t p = 0; p < 64u; p++, i = (i + 1u) & 65535u) {
        uint64_t c = __atomic_load_n(&set[i], __ATOMIC_RELAXED);
        if (c == v) return 1;
        if (!c) { if (__atomic_compare_exchange_n(&set[i], &c, v, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 0; if (c == v) return 1; }
    }
    return 0;
}
static uint64_t s_seen_seg[65536], s_seen_geo[65536], s_seen_stale[65536];

typedef struct { uint32_t desc[8], info[20]; uint64_t sig, sig2; int valid; uint32_t ls, ea; } EdgePeek;   /* ls: the claim's descriptor buffer in LS */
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
/* The signature of the segment whose descriptor words are in pk->desc (and its info block into pk->info).
 * What the job reads of a descriptor: w0 the hole; w1 the info block; w2 the palette base; w3 (if set) one more matrix
 * for the palette; w4 the stream descriptions; w5 the viewport block; w6 bits 8-15 the cull flavour, bits 16-31 a
 * half-float the skinned positions are moved along their normals by (0x598C; not in the captured rows). The hole's
 * length is the info block's (byte 1, in 16-byte units). w7 = the batch's number << 16 | the segment's number in it, counted by the PPU as it adds
 * descriptors (0x351D88, job object +0x144 / +0x148); the high half is then remapped to the batch's place in the draw
 * order and the array sorted by it (0xF4568 / 0xF444C): never read by the job. */
static int seg_key(EdgePeek* pk)
{
    const uint32_t ib = pk->desc[1];
    if (!ib || (ib & 15u) || !spu_native_ea_ok(ib, 0x50)) return 0;
    for (int i = 0; i < 20; i++) pk->info[i] = G32(ib + 4u * i);
    uint32_t a = 0x12345678u, b = 0x9ABCDEF0u;
    const uint32_t h2[4] = { pk->desc[1], pk->desc[4], pk->desc[6] & 0xFFFFu, pk->desc[3] != 0u };
    crc_bytes(&a, &b, (const uint8_t*)h2, sizeof h2);
    crc_bytes(&a, &b, vm_base + ib, 0x50);
    pk->sig2 = ((uint64_t)a << 32 | b) ^ 0x5EC0000000000000ull;
    if (!pk->sig2) pk->sig2 = 1;
    if (s_store > 0) { pk->sig = pk->sig2; return 1; }
    a = 0x12345678u; b = 0x9ABCDEF0u;
    const uint32_t hd[4] = { pk->desc[1], pk->desc[4], pk->desc[6], pk->desc[7] };
    crc_bytes(&a, &b, (const uint8_t*)hd, sizeof hd);
    crc_bytes(&a, &b, vm_base + ib, 0x50);
    pk->sig = ((uint64_t)a << 32 | b) ^ 0x5EC0000000000000ull;
    if (!pk->sig) pk->sig = 1;
    return 1;
}
/* the segment at descriptor ea */
static int seg_read(uint32_t desc_ea, EdgePeek* pk)
{
    if (!spu_native_ea_ok(desc_ea, 32)) return 0;
    for (int i = 0; i < 8; i++) pk->desc[i] = G32(desc_ea + 4u * i);
    pk->ea = desc_ea;
    return seg_key(pk);
}
/* the index, vertex and weight streams' bytes (0 = unreadable); (skin-store) and the stream descriptions */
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
    const uint32_t tb = pk->desc[4];
    if (s_store > 0 && tb) {   /* size, EA, size, EA, size, EA, EA, count */
        if (!spu_native_ea_ok(tb, 32)) return 0;
        crc_bytes(&a, &b, vm_base + tb, 32);
        for (uint32_t s = 0; s < 3u; s++) {
            const uint32_t n = G32(tb + 8u * s), ea = G32(tb + 8u * s + 4u);
            if (!ea || !n || n > 0x400u) continue;
            if (!spu_native_ea_ok(ea, n)) return 0;
            crc_bytes(&a, &b, vm_base + ea, n);
        }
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
    /* GitHub #157 / #162: and the GPU vertex conversion works here (the skinning twins are raw draws) */
    return !(e && *e == '0') && rsx_pcr_lists_on() && rsx_pcr_raw_on() && !g_spu_jobrec_mode ? 4 : 0;
}

static void mesh_init_once(void)
{
    const char* e = getenv("PS3_PC_GPUSKIN");
    const int on = e && *e ? atoi(e) == 4 : edge_gskin_default() == 4;
    const char* r = getenv("PS3_PC_GPUSKIN_RUN");
    if (r && *r) { const int v = atoi(r); s_run = v < 1 ? 1u : v > (int)EDGE_RUN_MAX ? EDGE_RUN_MAX : (uint32_t)v; }
    const char* st = getenv("PS3_PC_GPUSKIN_STORE");
    s_store = !(st && *st == '0');
    const char* cn = getenv("PS3_PC_GPUSKIN_CENSUS");
    s_census = cn && *cn == '1';
    s_budget = rsx_pcr_mesh_budget(s_store ? 0u : MT_CAP);
    s_gen = rsx_pcr_mesh_gen_ptr();
    if (on) fprintf(stderr, "[edge-mesh] PS3_PC_GPUSKIN=4: known Edge segments skip the job (owned meshes, GPU skinning), runs of %u a claim; "
                    "mesh store (PS3_PC_GPUSKIN_STORE) %s, %llu MB\n", s_run, s_store ? "on: one copy per content, the least used dropped" :
                    "off: as before it, nothing freed", (unsigned long long)(s_budget >> 20));
    __atomic_store_n(&s_mesh, on, __ATOMIC_RELEASE);
}
static void mesh_init(void)   /* (several workers may come first at once) */
{
    st_lock();
    if (s_mesh < 0) mesh_init_once();
    st_unlock();
}
static void mesh_report(void)
{
    char bb[900]; int bp = 0;
    for (int i = 0; i < MS_N && bp < 820; i++) bp += snprintf(bb + bp, sizeof bb - (size_t)bp, "%s %s %llu", i ? "," : "", k_ms[i], (unsigned long long)s_ms[i]);
    if (s_census && s_cs[CS_SEG]) {
        const double n = (double)s_cs[CS_SEG];
        fprintf(stderr, "[edge-census] %llu segments claimed: %.2f a mesh, %.2f a palette, %.2f a batch, %.1f matrices a segment, %llu with an extra matrix, %llu moved along normals"
                " | TSC a segment: look-up %.0f, claim %.0f, palette %.0f, submit %.0f, hole %.0f | claim hook %.0f a call, %.2f segments a call\n",
                (unsigned long long)s_cs[CS_SEG], n / (double)(s_cs[CS_MESH] | 1u), n / (double)(s_cs[CS_PAL] | 1u), n / (double)(s_cs[CS_BATCH] | 1u),
                (double)s_cs[CS_NPAL] / n, (unsigned long long)s_cs[CS_W3], (unsigned long long)s_cs[CS_BIAS], (double)s_cs[CS_T_LOOK] / n, (double)s_cs[CS_T_CLAIM] / n,
                (double)s_cs[CS_T_PAL] / n, (double)s_cs[CS_T_SUBMIT] / n, (double)s_cs[CS_T_HOLE] / n, (double)s_cs[CS_T_ALL] / (double)(s_cs[CS_CALLS] | 1u),
                n / (double)(s_cs[CS_CALLS] | 1u));
    }
    uint32_t wait = 0;
    st_lock();
    for (const EdgeMesh* m = s_ret; m && wait < 10000u; m = m->rnext) wait++;
    st_unlock();
    if (pc_skin_on())
        fprintf(stderr, "[pc-skin] pieces: %llu named their character's poses, %llu carried their own palette (%llu KB gathered); %llu of the job's got a blended palette, %llu matrices were not the character's\n",
                (unsigned long long)s_pose[0], (unsigned long long)s_pose[1], (unsigned long long)(s_pose[4] >> 10), (unsigned long long)s_pose[2], (unsigned long long)s_pose[3]);
    fprintf(stderr, "[edge-mesh]%s | %llu MB owned | store: of %llu MB, %u segments, %u contents, evicted %llu (%llu MB freed, %u waiting), "
            "unused limit %u ms%s, not kept twice %llu MB, no slot %llu | learned again: %llu the same segment, %llu the same content\n", bb,
            (unsigned long long)(s_mt_bytes >> 20), (unsigned long long)(s_budget >> 20), s_mt_used, s_gt_n, (unsigned long long)s_ss[SS_EVICT],
            (unsigned long long)(s_ss[SS_EVICT_B] >> 20), wait, s_idle, s_sweeping ? " (sweeping)" : "", (unsigned long long)(s_ss[SS_SAMEGEO_B] >> 20),
            (unsigned long long)s_ss[SS_NOSLOT], (unsigned long long)s_ss[SS_SAMESEG], (unsigned long long)s_ss[SS_SAMEGEO]);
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
    uint32_t nh = 0, id = 0, nfin = 0;
    int fresh = 1;
    const uint64_t c0 = cs_t();
    uint64_t c1 = c0, c2 = c0;
    if (s_store <= 0 && (((__atomic_fetch_add(&m->uses, 1u, __ATOMIC_RELAXED) & 63u) == 0) | MESH_OLD(m)) && seg_crc(pk) != m->scrc) {
        fresh = 0; __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); MSADD(MS_STALE);
    }
    if (s_store <= 0) __atomic_store_n(&m->gen, __atomic_load_n(s_gen, __ATOMIC_ACQUIRE), __ATOMIC_RELAXED);
    if (fresh && t_mops && t_mhole) {
        uint32_t* o = t_mops; uint32_t n = 0;
        o[n++] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * m->nreg); o[n++] = m->nreg;
        for (uint32_t r = 0; r < m->nreg; r++) { o[n++] = (uint32_t)m->regi[r] << 2; o[n++] = m->regv[r]; }
        const uint64_t pv = (uint64_t)(uintptr_t)&m->pm;
        int ok = 1;
        const uint32_t base = pk->desc[2];
        float org[3] = { 0, 0, 0 };
        if (m->org) {
            const uint32_t oa = pk->desc[5] + m->org - 1u;
            if (!spu_native_ea_ok(oa, 2u * m->org_st + 4u)) ok = 0;
            else for (int r = 0; r < 3; r++) { const uint32_t u = G32(oa + (uint32_t)r * m->org_st); memcpy(&org[r], &u, 4); }
        }
        pc_skin_ref r;
        const int pose = ok && m->pal_end && pc_skin_find(pk->ea, base, m->pal_end, &r);
        int mine = pose;   /* the matrices are taken care of */
        if (pose) {   /* (pc/skin) the character's poses are in the skinning buffer: name them */
            pcr_pose p;
            p.mesh_lo = (uint32_t)pv; p.mesh_hi = (uint32_t)(pv >> 32); p.key = m->pm.key; p.npal = m->npal;
            p.cur = r.cur; p.prev = r.prev; p.w = r.w; memcpy(p.org, org, sizeof org);
            memcpy(p.move, r.move, sizeof p.move); memcpy(p.lmove, r.lmove, sizeof p.lmove);
            p.lcur = r.lcur; p.lprev = r.lprev; p.lw = r.lw; p.bones = r.bones;
            _Static_assert(sizeof p == 4u * PCR_POSE_WORDS, "pcr_pose");
            o[n++] = ((uint32_t)PCR_OP_POSE << 24) | PCR_POSE_WORDS;
            memcpy(&o[n], &p, sizeof p); n += PCR_POSE_WORDS;
            POADD(0, 1);
        } else {
            o[n++] = ((uint32_t)PCR_OP_MESH << 24) | (4u + 12u * m->npal);
            o[n++] = (uint32_t)pv; o[n++] = (uint32_t)(pv >> 32); o[n++] = m->pm.key; o[n++] = m->npal;
            POADD(1, 1); POADD(4, 48u * m->npal);
            /* rows that do not name the character's bones: a palette of its own, but blended as the rest of the body is */
            if (ok && !m->pal_end && pc_skin_find(pk->ea, base, 48u, &r) && pc_skin_moves(&r) && pc_skin_palette(&r, m->pal_off, m->npal, org, (float*)&o[n])) {
                n += 12u * m->npal; mine = 1;
            }
        }
        for (uint32_t i = 0; i < m->npal && ok && !mine; i++) {
            const uint32_t ea = base + m->pal_off[i];
            if (!spu_native_ea_ok(ea, 48)) { ok = 0; break; }
            for (uint32_t k = 0; k < 12u; k++) o[n++] = G32(ea + 4u * k);
            if (m->org) for (int r = 0; r < 3; r++) {   /* row r's translation, relative to the origin as the job makes it */
                float t; memcpy(&t, &o[n - 12u + 4u * r + 3u], 4); t -= org[r]; memcpy(&o[n - 12u + 4u * r + 3u], &t, 4);
            }
        }
        o[n++] = ((uint32_t)PCR_OP_DRAW << 24) | 3u; o[n++] = m->ix_off; o[n++] = m->ix_fmt; o[n++] = m->pm.nidx;
        o[n++] = (uint32_t)PCR_OP_END << 24;
        c1 = cs_t();
        if (ok) {
            __atomic_fetch_add(&m->pm.refs, 1u, __ATOMIC_ACQ_REL);   /* (skin-store) the list's: rsx_pcr_lists.c gives it back */
            /* the list's own REGS op is the state the hole leaves behind (nothing after it writes a register) */
#define EM_RI(r) (m->regi[r])
#define EM_RV(r) (m->regv[r])
            nfin = EFIN_BUILD(m->nreg, EM_RI, EM_RV);
#undef EM_RI
#undef EM_RV
            id = nfin ? rsx_pcr_list_submit_fin(o, n, 1, NULL, t_efin, nfin) : rsx_pcr_list_submit(o, n, 1);
            if (!id) __atomic_fetch_sub(&m->pm.refs, 1u, __ATOMIC_ACQ_REL);
        }
        c2 = cs_t();
        if (id) {
            t_mhole[nh++] = 0x00080100u; t_mhole[nh++] = PCR_TOKEN_MAGIC; t_mhole[nh++] = id;
            if (!nfin) for (uint32_t r = 0; r < m->nreg; ) {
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
    if (s_census) { CSADD(CS_NPAL, m->npal); CSADD(CS_T_PAL, c1 - c0); CSADD(CS_T_SUBMIT, c2 - c1); CSADD(CS_T_HOLE, cs_t() - c2); }
}

/* What the check below reads is guest memory the game uses again: this thread's next claim can come so late that another
 * list lies there by then. That says nothing about the mesh, so it is forgotten and learned again at its next draw; only
 * one that fails every time stays the job's. (Marked at the first failure, one draw of one piece was the job's for the whole
 * session while the piece's other passes came from the character's pose: two ways to the same place that round differently,
 * and the later pass left dark patches where it lay behind the first -- Cole's face in cutscenes. Which piece it hit was
 * chance: 0 to 4 of them a start.) */
#define MESH_TRIES 8u
static void mesh_unproven(EdgeMesh* m)
{
    static uint8_t tries[65536];
    uint8_t* const t = &tries[(uint32_t)((m->sig * 0x9E3779B97F4A7C15ull) >> 48)];
    const uint32_t n = __atomic_load_n(t, __ATOMIC_RELAXED);
    if (s_store <= 0 || n >= MESH_TRIES) { __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE); return; }
    __atomic_store_n(t, (uint8_t)(n + 1u), __ATOMIC_RELAXED);
    mt_retire(m);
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
    if (!ok || p != nw || last != 0x0100u) { MSADD(MS_VHOLE); mesh_unproven(m); return; }
    const uint32_t ea = 0xC0000000u + m->ix_off, bytes = 2u * m->pm.nidx;
    uint8_t* ix = ((m->ix_fmt & 15u) == 0 && (m->ix_fmt & 0x10u) && m->ix_off < 0x10000000u && spu_native_ea_ok(ea, bytes)) ? (uint8_t*)st_alloc(bytes) : NULL;
    if (!ix) { MSADD(MS_VIDX); mesh_unproven(m); return; }
    memcpy(ix, vm_base + ea, bytes);
    for (uint32_t i = 0; i < m->pm.nidx; i++)
        if (((uint32_t)ix[2 * i] << 8 | ix[2 * i + 1]) >= m->pm.numv) { st_free(ix); MSADD(MS_VIDX); mesh_unproven(m); return; }
    m->pm.idx = ix;
    __atomic_fetch_add(&s_mt_bytes, bytes, __ATOMIC_RELAXED);
    if (seen_before(s_seen_seg, m->sig2)) SSADD(SS_SAMESEG, 1);
    if (s_store > 0) geo_share(m);
    else if (seen_before(s_seen_geo, geo_hash(&m->pm))) SSADD(SS_SAMEGEO, 1);
    __atomic_store_n(&m->state, 1u, __ATOMIC_RELEASE);
    MSADD(MS_KNOWN);
}

static void mesh_never(uint64_t sig)
{
    EdgeMesh* m = (EdgeMesh*)st_alloc(sizeof(EdgeMesh));
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->sig = sig; m->state = 2; m->last = (uint32_t)ps3_ms_now();
    if (!mt_insert(m)) st_free(m);
}
/* a converted hole of the peeked segment: a candidate mesh */
/* took: the descriptor of the segment at hole_ea */
static void edge_capture_body(uint32_t hole_ea, const uint32_t took[8], const EdgeConv* c, uint32_t hole_bytes)
{
    EdgePeek* pk = &t_peek;
    if (pk->valid && hole_ea != pk->desc[0] && s_store > 0) {
        /* (skin-store) another SPU took the segment the hook peeked at and the lifted claim the one after it (one in six
         * at #15's) */
        memcpy(pk->desc, took, sizeof pk->desc);
        if (hole_ea != pk->desc[0] || !seg_key(pk)) pk->valid = 0;
    }
    if (!pk->valid || hole_ea != pk->desc[0]) { MSADD(MS_PEEKMISS); return; }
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
    /* (skin-store) the job's rule (0x5490): always minus the three floats at +0x74 of the viewport block. So a mesh
     * learned while that origin is (0,0,0) subtracts it too when it is not any more */
    if (s_store > 0 && !org && spu_native_ea_ok(pk->desc[5], 0x80) &&
        !((G32(pk->desc[5] + 0x74u) | G32(pk->desc[5] + 0x78u) | G32(pk->desc[5] + 0x7Cu)) & 0x7FFFFFFFu)) { org = 1u + 0x74u; org_st = 4u; }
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
    if (__atomic_load_n(&s_mt_bytes, __ATOMIC_RELAXED) + vbytes > s_budget) { MSADD(MS_BIG); return; }
    const size_t mbytes = sizeof(EdgeMesh) + 4u * npal + 6u * c->nreg + 8u;
    EdgeMesh* m = (EdgeMesh*)st_alloc(mbytes);
    float* vtx = (float*)st_alloc((size_t)vbytes);
    if (!m || !vtx) { st_free(m); st_free(vtx); return; }
    memset(m, 0, mbytes);
    m->pal_off = (uint32_t*)(m + 1);
    m->regv = m->pal_off + npal;
    m->regi = (uint16_t*)(m->regv + c->nreg);
    memcpy(m->pal_off, pal_off, 4u * npal);
    for (uint32_t r = 0; r < c->nreg; r++) { m->regi[r] = c->regi[r]; m->regv[r] = c->regv[c->regi[r]]; }
    memcpy(vtx, (const uint8_t*)bk + bk->vtx_off, (size_t)vbytes);
    if (pc_skin_on() && org == 1u + 0x74u && org_st == 4u) {   /* (pc/skin) the matrices by the character's bone numbers, for its poses */
        uint32_t end = 0;
        for (uint32_t i = 0; i < npal; i++) {
            if (pal_off[i] % 48u || pal_off[i] >= 48u * 65535u) { end = 0; break; }
            if (pal_off[i] + 48u > end) end = pal_off[i] + 48u;
        }
        for (uint32_t v = 0; v < numv && end; v++) {
            float* r = vtx + 16u * (size_t)v + 12u;
            uint8_t bi[4]; uint16_t bone[4];
            memcpy(bi, r, 4);
            for (int j = 0; j < 4; j++) bone[j] = (uint16_t)(bi[j] < npal ? pal_off[bi[j]] / 48u : 0u);
            memcpy(r + 2, bone, 8);
        }
        m->pal_end = end;
    }
    m->pm.magic = PCR_MESH_MAGIC; m->pm.numv = numv; m->pm.nidx = nidx; m->pm.key = c->sk_key; m->pm.vtx = vtx; m->pm.idx = NULL;
    m->pm.uid = m->pm.guid = __atomic_fetch_add(&s_uid, 1u, __ATOMIC_RELAXED);
    m->sig2 = pk->sig2; m->last = (uint32_t)ps3_ms_now();
    m->sig = pk->sig; m->state = 0; m->hole_bytes = hole_bytes; m->npal = npal; m->nreg = c->nreg;
    m->ix_off = c->d_ixoff; m->ix_fmt = c->d_ixfmt; m->org = org; m->org_st = org_st;
    m->scrc = seg_crc(pk);
    m->gen = __atomic_load_n(s_gen, __ATOMIC_ACQUIRE);
    if (org) MSADD(MS_ORG);
    __atomic_fetch_add(&s_mt_bytes, vbytes, __ATOMIC_RELAXED);
    if (!mt_insert(m)) { __atomic_fetch_sub(&s_mt_bytes, vbytes, __ATOMIC_RELAXED); st_free(vtx); st_free(m); return; }
    MSADD(MS_LEARN);
    t_ver.m = m; t_ver.hole_ea = pk->desc[0];
}

static void edge_capture(uint32_t hole_ea, const uint32_t took[8], const EdgeConv* c, uint32_t hole_bytes)
{
    if (!rd_enter()) return;
    edge_capture_body(hole_ea, took, c, hole_bytes);
    rd_leave();
}

/* a run of known segments claimed for the whole-job function (native_jobs/job223.c): entries idx .. idx + k of the queue,
 * less those another thread took meanwhile */
typedef struct { uint32_t base, idx, k, from, to; } EdgeRun;
static void run_fn(uint8_t* l, void* a)
{
    EdgeRun* r = (EdgeRun*)a;
    const uint32_t cnt = ER32(l, 0) & 0xFFFFu, idx = ER32(l, 4) >> 16;
    r->from = r->to = 0;
    if (ER32(l, 12) != r->base || idx < r->idx || idx >= r->idx + r->k || cnt <= idx) return;
    r->from = idx; r->to = r->idx + r->k < cnt ? r->idx + r->k : cnt;
    l[4] = (uint8_t)(r->to >> 8); l[5] = (uint8_t)r->to;
}

/* ctx: the lifted job's claim (through its channels; line and dls from its registers); NULL: the whole-job function's,
 * through nj and update */
static int edge_claim_body(spu_context* ctx, struct wws_njob* nj, edge_line_update update, uint32_t line, uint32_t dls, uint32_t now)
{
    if ((MSADD(MS_CALLS) & 0x3FFFu) == 0x3FFFu) mesh_report();
    if (t_ver.m) mesh_verify();
    t_peek.valid = 0;
    uint8_t* ls = ctx ? ctx->ls : NULL;
    if (!line || (line & 127u) || !spu_native_ea_ok(line, 128)) return 0;
    /* (m4f) a RUN of consecutive known segments with one GETLLAR / PUTLLC (PS3_PC_GPUSKIN_RUN=<n>, default 16, 1 = one
     * segment a claim as before): if another SPU took the first ones meanwhile, the rest of the run is still claimed */
    EdgePeek pk[EDGE_RUN_MAX];
    EdgeMesh* ms[EDGE_RUN_MAX];
    for (int it = 0; it < 4096; it++) {
        const uint32_t cnt = G16(line + 2u), idx = G16(line + 4u), base = G32(line + 12u);
        if (cnt <= idx) return 0;                       /* nothing left: the lifted claim finds the same */
        uint32_t k = 0;
        const uint64_t c0 = cs_t();
        while (k < s_run && idx + k < cnt) {
            if (!seg_read(base + 32u * (idx + k), &pk[k])) { if (!k) { MSADD(MS_NOREAD); return 0; } break; }
            EdgeMesh* m = mt_find(pk[k].sig);
            if (!m || __atomic_load_n(&m->state, __ATOMIC_ACQUIRE) != 1u) {
                if (k) break;
                MSADD(m ? MS_NOTYET : MS_UNKNOWN);
                pk[0].valid = 1; pk[0].ls = dls; t_peek = pk[0];
                return 0;                               /* the lifted claim takes it (or whatever is next by then) */
            }
            if (s_store > 0) {
                /* (skin-store) the streams' bytes: every 64th use, and after a second unused (a level may have loaded
                 * something else there). Others now: the mesh goes, and the job, and the learning, take the segment; a
                 * second time while in use (streams the game rewrites): the job's for as long as it is used */
                const uint32_t l = __atomic_load_n(&m->last, __ATOMIC_RELAXED);
                const uint32_t gen = __atomic_load_n(s_gen, __ATOMIC_ACQUIRE);
                const int cold = ((int32_t)(now - l) > 1000) | (__atomic_load_n(&m->gen, __ATOMIC_RELAXED) != gen);
                if (((__atomic_fetch_add(&m->uses, 1u, __ATOMIC_RELAXED) & 63u) == 0 || cold) && seg_crc(&pk[k]) != m->scrc) {
                    MSADD(MS_STALE);
                    if (!cold && seen_before(s_seen_stale, m->sig)) __atomic_store_n(&m->state, 2u, __ATOMIC_RELEASE);
                    else mt_retire(m);
                    if (k) break;
                    MSADD(MS_UNKNOWN); pk[0].valid = 1; pk[0].ls = dls; t_peek = pk[0];
                    return 0;
                }
                __atomic_store_n(&m->gen, gen, __ATOMIC_RELAXED);      /* (the line is this thread's: uses, just now) */
                if (now - l > 50u) __atomic_store_n(&m->last, now, __ATOMIC_RELAXED);
            }
            ms[k++] = m;
        }
        const uint64_t c1 = cs_t();
        uint32_t idx2, end;
        if (!ctx) {
            EdgeRun r = { base, idx, k, 0, 0 };
            update(nj, line, run_fn, &r);
            if (r.to <= r.from) { MSADD(MS_RETRY); continue; }   /* another thread took them */
            idx2 = r.from; end = r.to;
        } else {
            (void)mfc_atomic(ctx, line, 0xD0u);         /* GETLLAR */
            const uint32_t cnt2 = (uint32_t)ls[0x82] << 8 | ls[0x83], base2 = ER32(ls, 0x8Cu);
            idx2 = (uint32_t)ls[0x84] << 8 | ls[0x85];
            if (base2 != base || idx2 < idx || idx2 >= idx + k || cnt2 <= idx2) { MSADD(MS_RETRY); continue; }   /* another SPU took them */
            end = idx + k < cnt2 ? idx + k : cnt2;
            ls[0x84] = (uint8_t)(end >> 8); ls[0x85] = (uint8_t)end;
            if (mfc_atomic(ctx, line, 0xB4u) != 0) { MSADD(MS_RETRY2); continue; }   /* PUTLLC lost: again */
        }
        MSADD(MS_RUNS);
        if (s_census) {
            CSADD(CS_T_LOOK, c1 - c0); CSADD(CS_T_CLAIM, cs_t() - c1); CSADD(CS_SEG, end - idx2);
            for (uint32_t j = idx2; j < end; j++) {
                const uint32_t* d = pk[j - idx].desc;
                uint32_t q[8] = { 0 };
                if (j) for (int w = 0; w < 8; w++) q[w] = G32(base + 32u * (j - 1u) + 4u * w);
                if (d[2] != q[2] || d[4] != q[4] || d[1] != q[1] + 0x50u) CSADD(CS_MESH, 1);
                if (d[2] != q[2] || d[5] != q[5]) CSADD(CS_PAL, 1);
                if (d[7] >> 16 != q[7] >> 16) CSADD(CS_BATCH, 1);
                if (d[3]) CSADD(CS_W3, 1);
                if (d[6] >> 16) CSADD(CS_BIAS, 1);
            }
        }
        for (uint32_t j = idx2 - idx; j < end - idx; j++) edge_standin(ctx, ms[j], &pk[j]);
    }
    return 0;
}

static int edge_claim_any(spu_context* ctx, struct wws_njob* nj, edge_line_update update, uint32_t line, uint32_t dls)
{
    if (__builtin_expect(__atomic_load_n(&s_mesh, __ATOMIC_ACQUIRE) < 0, 0)) mesh_init();
    if (!s_mesh || g_spu_jobrec_mode || !rsx_pcr_lists_on()) return 0;
    if (!rd_enter()) return 0;
    const uint32_t now = (uint32_t)ps3_ms_now();
    const uint64_t c0 = cs_t();
    const int r = edge_claim_body(ctx, nj, update, line, dls, now);
    rd_leave();
    if (s_census) { CSADD(CS_CALLS, 1); CSADD(CS_T_ALL, cs_t() - c0); }
    if (s_store > 0) store_step(now);
    return r;
}

static int edge_claim(spu_context* ctx)
{
    return edge_claim_any(ctx, NULL, NULL, ER32(ctx->ls, ctx->gpr[3]._u32[0] + 4u), ctx->gpr[4]._u32[0] /* where the lifted claim GETs its descriptor */);
}
static void edge223_known(struct wws_njob* nj, edge_line_update update, uint32_t line) { (void)edge_claim_any(NULL, nj, update, line, 0); }

static void lists_init(void)
{
    if (__builtin_expect(s_on < 0, 0)) {
        const char* e = getenv("PS3_PC_EDGE_LISTS");
        const char* d = getenv("PS3_PC_EDGE_DUMP");
        s_dump = d && *d ? atoi(d) : 0;
        s_on = !(e && *e == '0');
        fprintf(stderr, "[edge-lists] Edge Geometry's draws as native lists (PS3_PC_EDGE_LISTS): %s%s\n", s_on ? "on" : "off",
                s_on && !rsx_pcr_lists_on() ? " (but the engine's lists are off: PS3_PC_RENDER bit 4)" : "");
    }
}
/* the commands at buf + b .. buf + cur, in a place of `len` bytes at hole_ea, as a native list: 1 = they are now the
 * list's token and the registers (c->nout words), 0 = they stay */
static int hole_list(uint8_t* buf, uint32_t b, uint32_t cur, uint32_t hole_ea, uint32_t len, const uint32_t took[8])
{
    if (!t_ec) { t_ec = (EdgeConv*)calloc(1, sizeof(EdgeConv)); if (!t_ec) return 0; }
    EdgeConv* c = t_ec;
    const uint32_t nw = (cur - b) >> 2;
    uint32_t nd = 0;
    const int ok = edge_convert(c, buf, b, nw, &nd, hole_ea, took);
    if (s_dump > 0) {
        static int nd_; if (__atomic_fetch_add(&nd_, 1, __ATOMIC_RELAXED) < s_dump) {
            char line[4096]; int lp = 0;
            lp += snprintf(line, sizeof line, "[edge-lists] hole ea 0x%08X at 0x%05X..0x%05X (0x%X bytes) %s:", hole_ea, b, cur, len, ok ? "converted" : "kept");
            for (uint32_t i = 0; i < nw && lp < 3900; i++) lp += snprintf(line + lp, sizeof line - (size_t)lp, " %08X", ER32(buf, b + 4 * i));
            if (!ok) lp += snprintf(line + lp, sizeof line - (size_t)lp, " | why %u word 0x%X", t_why, t_word);
            fprintf(stderr, "%s\n", line);
        }
    }
    if (!ok) {
        if (t_why < 16) { __atomic_fetch_add(&s_why[t_why], 1, __ATOMIC_RELAXED); s_wm[t_why] = t_word; }
        t_why = 0;
        edge_note(2);
        return 0;
    }
    edge_fmt_census(c);
    if (s_mesh > 0 && nd == 1) edge_capture(hole_ea, took, c, len);   /* (m4c) c keeps the draw's registers and skin block */
    t_peek.valid = 0;
    for (uint32_t i = 0; i < c->nout; i++) EP32(buf, b + 4 * i, c->out[i]);
    __atomic_fetch_add(&s_draws, nd, __ATOMIC_RELAXED);
    edge_note(1);
    return 1;
}
/* the same for the whole-job function (ps3_edge223.h) */
static uint32_t edge223_list(const uint8_t* desc, uint8_t* buf, uint32_t at, uint32_t cur, uint32_t len)
{
    lists_init();
    if (!s_on || g_spu_jobrec_mode || !rsx_pcr_lists_on() || cur <= at || cur - at > len) return cur;
    uint32_t took[8];
    for (uint32_t i = 0; i < 8u; i++) took[i] = ER32(desc, 4u * i);
    return hole_list(buf, at, cur, took[0], len, took) ? at + 4u * t_ec->nout : cur;
}

static int edge_endhole(spu_context* ctx)
{
    lists_init();
    if (!s_on || g_spu_jobrec_mode || !rsx_pcr_lists_on()) return 0;
    if (ctx->gpr[0]._u32[0] != EDGE_DRAWRET || !ctx->gpr[5]._u32[0]) { edge_note(3); return 0; }
    uint8_t* ls = ctx->ls;
    const uint32_t rec = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~3u;
    const uint32_t b = ER32(ls, rec), e = ER32(ls, rec + 4), cur = ER32(ls, rec + 8);
    if ((b & 3u) || (cur & 3u) || b >= cur || cur > e || e > SPU_LS_SIZE || cur - b > 0x4000u) {
        __atomic_fetch_add(&s_why[9], 1, __ATOMIC_RELAXED); s_wm[9] = cur - b;
        edge_note(2);
        return 0;
    }
    uint32_t took[8];
    for (uint32_t i = 0; i < 8u; i++) took[i] = ER32(ls, t_peek.ls + 4u * i);   /* the claim's LS buffer */
    if (hole_list(ls, b, cur, ctx->gpr[5]._u32[0], e - b, took)) EP32(ls, rec + 8, b + 4 * t_ec->nout);
    return 0;   /* the lifted 0x7EC0 ends the hole as before */
}

int edge223_geometry(const edge_seg* s, edge_geo* out);   /* edge223_native.c */
static const edge223_ops s_ops223 = { edge223_geometry, edge223_known, edge223_list };
__attribute__((constructor)) static void edge_lists_register(void)
{
    spu_native_register(EDGE_IMAGE, EDGE_ENDHOLE, edge_endhole);
    spu_native_register(EDGE_IMAGE, EDGE_CLAIM, edge_claim);   /* (m4c) PS3_PC_GPUSKIN=4 */
    edge223_register(&s_ops223);                               /* the whole job in PC code (native_jobs/job223.c) */
}
