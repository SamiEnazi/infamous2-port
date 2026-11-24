/* ================================================================== (fe1) part D: job 223's loop as native code
 *
 * Included by edge223_native.c (the PS3RECOMP_EDGE_GPU section). docs/EDGE_GPU.md section 12.
 *
 * Where it sits. The job's main (0x5E98) keeps its lifted prologue (the job manager's buffers and tags, the start
 * time) and epilogue (0x61D8: the tag freed, the registers restored). Its loop head 0x6020 is a native chunk
 * (natives.txt 0x6020:0x61D8): every pass of the loop enters it, and it either runs passes itself or leaves the
 * pass to the lifted loop body (returns 0), which then runs exactly as before with the edge2/edge3 hooks.
 *
 * One pass of the job's loop (0x6020 .. 0x61B8):
 *   1. r84 (the ring's free bytes as the job tracks them) <= 0xBFFF: 0x5210 reads the ring's info line and the
 *      RSX's label -> r84; still <= 0xBFFF: leave the loop with the completion (0x61BC).
 *   2. 0x5428 claims the next segment of the work queue (a lock-line update of the queue line: h2 += 1 while h2 < h1)
 *      and GETs its 32-byte work record; none: leave without the completion (0x61D8).
 *   3. 0x4DF8 the descriptors and the two DMA lists, the GETLs, the tag waits, 0x5740 the segment.
 *   4. r84 -= the segment's ring allocation (0 if it is larger); 0x5740 returned 0: leave with the completion.
 *   5. The time budget (the job's parameter +12 against the decrementer): spent: leave with the completion.
 * The native pass does 1, 4 and 5 itself, and 2 + 3 for a segment it can make: it reads the queue line, the record
 * and everything the segment's descriptors name straight from guest memory (no local store, no DMA, no channels),
 * decides with the same rules as edge3's plan and edge2's hooks whether the segment is a GPU segment with cached
 * inputs, and only then claims it (conditionally: the index it read; another job took it: read again). Then:
 *   - the skinning matrices from guest memory, 0x5490's adjustment (the translation minus the camera position of the
 *     viewport info, fs), 0xD0A8's layout, into the upload ring;
 *   - the ring allocation (0x7860 / 0x6608 with the first try's rules: the cached label, then a fresh one) as one
 *     lock-line update of the ring's info line;
 *   - the record (as eg_dec_begin, eg_skin_snap, eg_hook_noff, eg_hook_iput and eg_hook_vput make it), published;
 *   - the hole: 0x7B70's invalidate prefix after a wrap, 0x6A40's vertex arrays, the inline invalidate / index
 *     array / BEGIN / draw packets / END, 0x7EC0's semaphore, its split of every command that crosses a 128-byte
 *     line, its NOP to the hole's end, the PUT (the DMA engine's own, from a dead stack area of the local store).
 * A segment it cannot make (another output format, an odd draw's mesh, a cache miss, an extra matrix, ...) is left
 * to the lifted loop before anything is claimed. A failure after the claim (the upload ring full, a ring allocation
 * that needs 0x68C0's spill buffer) hands the claimed segment to the job's own steps from 0x4DF8 on (nat_rest).
 *
 * Exactness. Everything another agent sees is the lifted path's: the queue line, the ring's info line (current,
 * the label last read), the hole's bytes (the RSX), the record (the draw engine), the completion counter (lifted
 * 0xE3E8). Not reproduced: the local store (the descriptors, the lists, the stack frames: dead at the loop head,
 * every lifted pass fetches and rebuilds what it reads), the NOP's argument words in the hole (stale local store
 * in the job; the RSX skips them: the native writes zeros), the job's own reservations (no later PUTLLC of the job
 * relies on them), the 4-byte GETF before the hole's PUT (a fence; its bytes go to a dead LS quad).
 * Mode 2 / 3 of the switch check it: the native predicts a segment, the lifted steps make it, and the hole, the
 * info line, the allocation size, the record and the matrices are compared. */
#include "spu_dma.h"     /* mfc_do_transfer_lean: the hole's PUT */
#include "spu_jobrec.h"  /* spu_native_atomic_line (the mode-2 claims go through the job's own code) */
void wws_line_update(uint32_t ea, void (*fn)(uint8_t* line, void* arg), void* arg);   /* (engine) a successful lock-line write */

void jobmod_d0d15ec83992_ea2a0_spu_func_00005210(spu_context* ctx);
void jobmod_d0d15ec83992_ea2a0_spu_func_00005428(spu_context* ctx);
void jobmod_d0d15ec83992_ea2a0_spu_func_000041B0(spu_context* ctx);
void jobmod_d0d15ec83992_ea2a0_spu_func_00004168(spu_context* ctx);
void jobmod_d0d15ec83992_ea2a0_spu_func_00005740(spu_context* ctx);
void jobmod_d0d15ec83992_ea2a0_spu_func_0000E3E8(spu_context* ctx);
#define EG_CALL(FN, RET) do { ctx->gpr[0] = spu_link(RET); const int32_t _si = (int32_t)ctx->image_id; ctx->host_depth++; \
                              FN(ctx); spu_drain_call(ctx, (RET)); ctx->host_depth--; spu_img_restore(ctx, _si); } while (0)

/* why a pass went to the lifted loop (api->note 32..63, the 5 s report's "native loop left to the job") */
enum { EGD_REC = 32, EGD_CFG, EGD_LIST, EGD_MATCH, EGD_ODD, EGD_INFMT, EGD_OUTFMT, EGD_FLAG, EGD_TRIM, EGD_NUMV, EGD_NOTAN,
       EGD_SIZES, EGD_STREAM, EGD_SEL, EGD_IDX, EGD_IFILL, EGD_SKIN, EGD_MAT, EGD_XMAT, EGD_HOLE, EGD_ALIGN, EGD_TAB,
       EGD_ALLOC, EGD_RING, EGD_QUEUE, EGD_VP };

static inline const uint8_t* eg_g(uint32_t ea, uint32_t n) { return (ea >= 0x10000u && spu_native_ea_ok(ea, n)) ? vm_base + ea : NULL; }
static inline uint32_t gbe16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void pbe32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }

typedef struct {
    uint32_t rec_ea, hole_ea, pal, vp_ea;
    uint8_t rec[32], cfg[80], fi[24];
    const uint8_t *da, *db, *dout;    /* input descriptors A (>= 32 bytes) / B (or NULL), the output descriptor */
    uint32_t dout_n;
    uint32_t fmt, rawfmt, numv, nidx, flavor, type, mfmt, b0, bits, half, tan, skinned, multi, nonuni, renorm;
    int32_t X[4];
    uint32_t nm, cnt, maxi;           /* matrices: the palette's (0x5740's count), the record's, the largest bone */
    uint32_t m1, m1n, m2, m2n;        /* the palette's two slices (EA, bytes) */
    uint32_t cam[3];                  /* the viewport info's +116 / +120 / +124 (float bits) */
    uint32_t xm;                      /* the work record's +12: an extra matrix (0 = none) */
    int tab_ok;                       /* the job's LS holds the selector table at 0xF380 (eg_dec_begin's check) */
    uint32_t skinflags;
    uint32_t stride, astride, size, n16, nattr;
    uint8_t at[16][4];                /* the hole's vertex arrays: RSX attribute, offset, components, type */
    rsx_edge_sref sr[3];
    rsx_edge_iref ir;
    uint32_t skb;                     /* the DMA the job no longer does: the streams, weights, index stream */
} EgNat;

/* ---- 1. the ring's free bytes (0x5210: the info line and the label, no write) ---- */
static int nat_ring_free(uint32_t base, uint32_t spu, uint32_t* out)
{
    const uint32_t line = base + 128u + 128u * spu;
    const uint8_t* L = (line & 127u) ? NULL : eg_g(line, 128);
    if (!L) return 0;
    const uint32_t start = be32(L), end = be32(L + 8), cur = be32(L + 12), lab_ea = be32(L + 20);
    const uint8_t* lp = (lab_ea & 3u) ? NULL : eg_g(lab_ea, 4);
    if (!lp) return 0;
    const uint32_t lab = __builtin_bswap32(__atomic_load_n((const uint32_t*)lp, __ATOMIC_ACQUIRE));
    const uint32_t r7 = end - cur, r8 = lab - start;
    *out = lab > cur ? lab - cur : (r8 > r7 ? r8 : r7);
    return 1;
}

/* ---- 2. the claim (0x5398: the queue line's h2 += 1 while h2 < h1; stored either way) ---- */
typedef struct { uint32_t idx; int r; uint32_t rec; } EgClaim;
static void nat_claim_fn(uint8_t* line, void* a_)
{
    EgClaim* a = (EgClaim*)a_;
    const uint32_t h1 = gbe16(line + 2), h2 = gbe16(line + 4), base = be32(line + 12);
    if (h1 <= h2) { a->r = 0; return; }                 /* empty: the job's claim stores the line as read too */
    if (h2 != a->idx) { a->r = 2; return; }             /* another job took it: stored as read (read again) */
    line[4] = (uint8_t)((h2 + 1u) >> 8); line[5] = (uint8_t)(h2 + 1u);
    a->rec = base + 32u * h2; a->r = 1;
}

/* ---- 3a. the plan: the segment's inputs from guest memory, the rules of eg_plan / eg_dec_begin / eg_skin_snap ---- */
/* one element of the job's DMA lists as 0x4030 adds them (16 KB pieces) and eg_plan checks them; 0 = no plan */
typedef struct { uint32_t cur, n; } EgList;
static int nat_el(EgList* l, uint32_t ea, uint32_t size)
{
    uint32_t left = size, e = ea;
    while (left) {
        const uint32_t sz = left > 16383u ? 16384u : left;
        left -= sz;
        if (++l->n > 24u) return 0;
        const uint32_t lsa = (l->cur & ~15u) | (e & 15u);
        if ((sz >= 16u && (sz & 15u)) || lsa + sz > SPU_LS_SIZE || e < 0x10000u || !spu_native_ea_ok(e, sz)) return 0;
        l->cur = (l->cur & ~15u) + ((sz + 15u) & ~15u);
        e += (sz + 15u) & ~15u;
    }
    return 1;
}
/* identified by eg_plan (its EA, size and LS place = the list's place): 16-aligned, one piece */
static inline int nat_ident(uint32_t ea, uint32_t size) { return size && size <= 16384u && !(ea & 15u); }

static int nat_plan(spu_context* ctx, EgNat* N, uint32_t rec_ea, int culls_off)
{
    const rsx_edge_api* api = eg_api();
    const uint8_t* ls = ctx->ls;
    const uint8_t* p = (rec_ea & 15u) ? NULL : eg_g(rec_ea, 32);
    if (!p) return EGD_REC;
    memcpy(N->rec, p, 32);
    N->rec_ea = rec_ea;
    N->hole_ea = be32(N->rec);
    const uint32_t cfg_ea = be32(N->rec + 4), xm = be32(N->rec + 12), fi_ea = be32(N->rec + 16);
    N->pal = be32(N->rec + 8); N->vp_ea = be32(N->rec + 20);
    N->xm = xm;                                          /* 0x5490's extra matrix (D+32), used by a skinned segment */
    if (!N->hole_ea) return EGD_HOLE;                    /* 0x7EC0 writes no hole */
    if ((cfg_ea & 15u) || !(p = eg_g(cfg_ea, 80))) return EGD_CFG;
    memcpy(N->cfg, p, 80);
    { const uint32_t a0 = fi_ea & ~15u, a1 = (fi_ea + 24u + 15u) & ~15u;   /* 0x6358: the aligned span */
      if (!eg_g(a0, a1 - a0)) return EGD_CFG; }
    memcpy(N->fi, vm_base + fi_ea, 24);
    const uint8_t* C = N->cfg;
    const uint32_t fa_n = be32(N->fi), fa = be32(N->fi + 4), fb_n = be32(N->fi + 8), fb = be32(N->fi + 12);
    const uint32_t fo_n = be32(N->fi + 16), fo = be32(N->fi + 20);
    N->type = C[6] & 15u; N->flavor = (C[6] >> 4) & 15u; N->mfmt = C[7]; N->b0 = C[0];
    N->numv = gbe16(C + 8); N->nidx = gbe16(C + 10); N->n16 = C[1];
    const uint32_t i_ea = be32(C + 0x10), a_ea = be32(C + 0x14), b_ea = be32(C + 0x18), w_ea = be32(C + 0x20);
    const uint32_t i_n = gbe16(C + 0x24), a_n = gbe16(C + 0x26), b_n = gbe16(C + 0x28), w_n = gbe16(C + 0x30);
    const uint32_t x_ea = be32(C + 0x3C), x_n = C[0x3A];
    N->m1 = N->pal + gbe16(C + 0x32); N->m1n = gbe16(C + 0x36);
    N->m2 = N->pal + gbe16(C + 0x34); N->m2n = gbe16(C + 0x38);
    /* the two lists as 0x4DF8 builds them, from D+0 (main: buffer A + 160), and eg_plan's element rules */
    const uint32_t D = ctx->gpr[89]._u32[0];
    if ((D & 15u) || D + 64u > SPU_LS_SIZE) return EGD_LIST;
    EgList l = { word_at(ls, D) & LSM, 0 };
    if (l.cur & 15u) return EGD_LIST;
    if (!nat_el(&l, fo, (fo_n + 15u) & ~15u) || !nat_el(&l, i_ea, i_n)) return EGD_LIST;
    N->skinned = N->type != 0;
    if (N->skinned && (!nat_el(&l, N->m1, N->m1n) || !nat_el(&l, N->m2, N->m2n))) return EGD_LIST;
    if (!nat_el(&l, w_ea, w_n)) return EGD_LIST;
    EgList l2 = { l.cur, 0 };
    if (!nat_el(&l2, a_ea, a_n) || (fb && !nat_el(&l2, b_ea, b_n)) || !nat_el(&l2, N->vp_ea, 128) ||
        (xm && !nat_el(&l2, xm, 48)) || !nat_el(&l2, x_ea, x_n) || !nat_el(&l2, fa, (fa_n + 15u) & ~15u) || !nat_el(&l2, fb, (fb_n + 15u) & ~15u)) return EGD_LIST;
    /* eg_plan's identification */
    if (!nat_ident(a_ea, a_n)) return EGD_MATCH;
    const int iB = fb && nat_ident(b_ea, b_n), iI = nat_ident(i_ea, i_n), iW = N->skinned && nat_ident(w_ea, w_n);
    if (api->odd && api->odd(a_ea)) return EGD_ODD;     /* (st1) kept on the SPU path: the lifted plan marks it */
    /* the descriptors as the LS holds them (D+44, D+48, D+4, D+40 are the lists' places: 16-aligned EAs only) */
    if ((fa & 15u) || (fb && (fb & 15u)) || (fo & 15u) || (x_ea & 15u) || (N->vp_ea & 15u)) return EGD_ALIGN;
    if (((fa_n + 15u) & ~15u) < 32u || !(N->da = eg_g(fa, 32))) return EGD_INFMT;
    N->tan = fb_n != 0;                                  /* F2 = D+48: 0 when its size is 0 */
    N->db = NULL;
    if (N->tan && !(N->db = eg_g(fb, 16))) return EGD_INFMT;
    if (N->da[0] != 2 || N->da[11] != 1 || N->da[19] != 2) return EGD_INFMT;
    if (N->db && (N->db[0] != 1 || N->db[11] != 3)) return EGD_INFMT;
    /* the output descriptor (D+4): 0x42E8 resolves a custom format with it, and 0x6A40 always builds the hole's vertex
     * arrays from its attribute list (0x5740 stores 0xFF at S+4 before it calls 0x6A40) */
    N->rawfmt = C[4]; N->dout_n = (fo_n + 15u) & ~15u;
    if (N->dout_n < 16u || !(N->dout = eg_g(fo, N->dout_n))) return EGD_OUTFMT;
    uint32_t fmt = C[4];
    if (fmt == 0xFF) {
        const uint8_t* q0 = N->dout;
        if (q0[0] == 1) { if (q0[11] == 1) fmt = 0; }
        else {
            if (N->dout_n < 32u) return EGD_OUTFMT;
            const uint8_t* q1 = q0 + 16;
            if (q0[0] == 3 && q0[11] == 1 && q1[3] == 2 && q1[11] == 3 && q0[9] == 2 && q1[9] == 6 && q1[1] == 6) fmt = 1;
            else if (eg_fmt2(q0, q1)) fmt = 2;           /* piece 3 */
        }
    }
    if (fmt > 2) {                                       /* a format the GPU does not make */
        static int lim = -1; static volatile int said;   /* PS3RECOMP_EDGE_NATIVE_LOG=<n>: the first n such descriptors */
        if (lim < 0) { const char* le = getenv("PS3RECOMP_EDGE_NATIVE_LOG"); lim = le ? atoi(le) : 0; }
        if (lim > 0 && __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < lim) {
            fprintf(stderr, "[edge-gpu] native: output format %02X (%u vertices, %u indexes, type %u, n16 %u), descriptor %u bytes:",
                    C[4], gbe16(C + 8), gbe16(C + 10), C[6] & 15u, C[1], N->dout_n);
            for (uint32_t k = 0; k < N->dout_n && k < 48u; k++) fprintf(stderr, "%s%02X", (k & 7) ? "" : " ", N->dout[k]);
            fprintf(stderr, "\n");
        }
        return EGD_OUTFMT;
    }
    N->fmt = fmt;
    if (C[0] & 0x10) return EGD_FLAG;
    if (!culls_off && N->rec[0x1A]) return EGD_TRIM;
    if (!N->numv) return EGD_NUMV;
    if (fmt == 1 && (!N->tan || !iB)) return EGD_NOTAN;
    if (!N->tab_ok) return EGD_TAB;                      /* the module's selector table (checked once a job) */
    N->multi = (uint8_t)(N->type - 4u) > 2u;
    if (a_n < 9u * N->numv || (fmt == 1 && b_n < 3u * N->numv) || (N->skinned && (!iW || w_n < (N->multi ? 8u : 1u) * N->numv)))
        return EGD_SIZES;
    if (!(x_n >= 16u) || !eg_g(x_ea, 16)) return EGD_ALIGN;
    for (int k = 0; k < 4; k++) N->X[k] = (int32_t)be32(vm_base + x_ea + 4 * k);
    N->bits = N->rec[0x1B];
    N->half = gbe16(N->rec + 0x18);
    /* the hole's vertex arrays: 0x6A40 with S+4 = 0xFF, S+0xA8 = 0 (no function): the descriptor's list, its stride */
    {
        const uint8_t* q = N->dout;
        N->astride = q[1]; N->nattr = q[0];
        if (N->nattr > 16u || 8u + 8u * N->nattr > N->dout_n) return EGD_OUTFMT;
        for (uint32_t i = 0; i < N->nattr; i++) {
            const uint8_t* e = q + 8 + 8 * i;
            N->at[i][0] = e[5]; N->at[i][1] = e[0]; N->at[i][2] = e[2]; N->at[i][3] = e[1];
        }
    }
    /* the output stride of the allocation (0x6E08 -> 0x83C8 with the config's id: 12 / 20, a custom one the descriptor's) */
    N->stride = C[4] == 0 ? 12u : C[4] == 1 ? 20u : N->dout[1];
    if (N->n16 == 0 || N->n16 > 64u || !N->nidx || N->nidx > 0x7FF00u) return EGD_HOLE;   /* the PUT's LS area (nat_put_hole) */
    /* 0x6E08: the ring allocation */
    N->size = ((((N->stride * N->numv) & 0xFFFFFFFFu) + 15u) & ~15u) + 2u * ((N->nidx + 7u) & ~7u) + 127u;
    N->size &= ~127u;
    /* the skinning (eg_skin_snap's rules; 0x5740 calls 0x5490 + 0xD0A8 only with D+12, i.e. a skinning type) */
    N->skinflags = 0; N->nm = 0; N->cnt = 0;
    if (N->skinned) {
        N->nm = (N->m1n + N->m2n) / 48u;
        const int body = !(N->b0 & 0x10) && N->nm && N->type;
        if (body) {
            if (!(N->b0 & 0x80)) return EGD_SKIN;
            if (N->mfmt != 0) return EGD_MAT;
            if ((N->m1n & 15u) || (N->m1 & 15u) || (N->m2n && (N->m2 & 15u))) return EGD_MAT;
            N->nonuni = N->type == 3 || N->type == 6;
            N->renorm = !(N->type == 4 || N->type == 1);
            uint32_t fl = RSX_EDGE_F_SKIN;
            if (N->multi) fl |= RSX_EDGE_F_MULTI;
            if (N->renorm) fl |= RSX_EDGE_F_RENORM;
            fl |= N->nonuni ? RSX_EDGE_F_COFACTOR : RSX_EDGE_F_XFNORM;
            if (N->tan) fl |= RSX_EDGE_F_XFTAN;
            N->skinflags = fl;
            const uint8_t* vp = eg_g(N->vp_ea, 128);
            if (!vp || (N->m1n && !eg_g(N->m1, N->m1n)) || (N->m2n && !eg_g(N->m2, N->m2n))) return EGD_VP;
            N->cam[0] = be32(vp + 116); N->cam[1] = be32(vp + 120); N->cam[2] = be32(vp + 124);
            if (N->xm && ((N->xm & 15u) || !eg_g(N->xm, 48))) return EGD_XMAT;
        }
    }
    /* the caches: streams A, B (format 1), the weights; the index list (cached, flavors 2 / 3) */
    for (int k = 0; k < 3; k++) { N->sr[k].ent = RSX_EDGE_NOENT; N->sr[k].off = 0; N->sr[k].host = NULL; }
    if (!api->stream(a_ea, a_n, RSX_EDGE_K_A, &N->sr[0])) return EGD_STREAM;
    if (N->sr[0].meta >= 12) return EGD_SEL;
    if (fmt == 1) {
        if (!api->stream(b_ea, b_n, RSX_EDGE_K_B, &N->sr[1])) return EGD_STREAM;
        if (N->sr[1].meta >= 12) return EGD_SEL;
    }
    if (N->skinned && !api->stream(w_ea, w_n, RSX_EDGE_K_W, &N->sr[2])) return EGD_STREAM;
    if (N->skinflags) {
        N->maxi = N->multi ? (N->sr[2].meta & 0xFFFFu) : (N->sr[2].meta >> 16);
        if (N->maxi + 1u > N->nm) return EGD_MAT;        /* the kernel would read past the palette (stale LS) */
        N->cnt = N->nm;
    }
    if (!iI || (N->flavor != 2 && N->flavor != 3)) return EGD_IDX;
    const int r = api->ilookup(i_ea, i_n, N->nidx, N->flavor, &N->ir);
    if (r != 1) { if (r == 2) api->iabandon(&N->ir); return r == 2 ? EGD_IFILL : EGD_IDX; }
    N->skb = a_n + (fmt == 1 ? b_n : 0u) + (N->skinned ? w_n : 0u) + i_n;
    return 0;
}

/* ---- 3b. the matrices: 0x5490 (translation -= the camera, fs) and 0xD0A8's layout (a0 b1 c2 a3)(a1 b2 c0 b3)(a2 b0 c1 c3) ---- */
static void nat_mats(const EgNat* N, uint32_t* out)
{
    const u128 cx = V4(N->cam[0], N->cam[0], N->cam[0], N->cam[0]);
    const u128 cy = V4(N->cam[1], N->cam[1], N->cam[1], N->cam[1]);
    const u128 cz = V4(N->cam[2], N->cam[2], N->cam[2], N->cam[2]);
    const uint32_t n1 = N->m1n / 48u;   /* m1n is a multiple of 16: a matrix may straddle the slices (contiguous in the LS) */
    for (uint32_t i = 0; i < N->cnt; i++) {
        _Alignas(16) uint32_t w[12];
        const uint32_t o = 48u * i;
        if (g_nat_fast && (o + 48u <= N->m1n || o >= N->m1n)) {   /* the matrix in one slice: three quads, byte-swapped */
            const uint8_t* src = vm_base + (o < N->m1n ? N->m1 + o : N->m2 + (o - N->m1n));
            const __m128i bs = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
            for (int k = 0; k < 3; k++) _mm_store_si128((__m128i*)(w + 4 * k), _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(src + 16 * k)), bs));
        } else for (int j = 0; j < 12; j++) {
            const uint32_t b = o + 4u * (uint32_t)j;
            w[j] = b < N->m1n ? be32(vm_base + N->m1 + b) : be32(vm_base + N->m2 + (b - N->m1n));
        }
        (void)n1;
        const u128 t = spu_fs(V4(w[3], w[7], w[11], 0), V4(cx._u32[0], cy._u32[0], cz._u32[0], 0));
        w[3] = t._u32[0]; w[7] = t._u32[1]; w[11] = t._u32[2];
        if (N->xm) {
            /* 0x55E0: M = X x M, column by column in the job's order: lane k of new column c =
             * fma(X[k][2], M[2][c], fma(X[k][1], M[1][c], fm(X[k][0], M[0][c]))), column 3 + X's translation (fa) */
            const uint8_t* xb = vm_base + N->xm;
            uint32_t X[12];
            for (int k = 0; k < 12; k++) X[k] = be32(xb + 4 * k);
            const u128 c0 = V4(X[0], X[4], X[8], 0), c1 = V4(X[1], X[5], X[9], 0), c2 = V4(X[2], X[6], X[10], 0);
            const u128 c3 = V4(X[3], X[7], X[11], 0x3F800000u);
            u128 nc[4];
            for (int c = 0; c < 4; c++) {
                const u128 p = V4(w[c], w[c], w[c], w[c]), q = V4(w[4 + c], w[4 + c], w[4 + c], w[4 + c]);
                const u128 r = V4(w[8 + c], w[8 + c], w[8 + c], w[8 + c]);
                nc[c] = spu_fma(c2, r, spu_fma(c1, q, spu_fm(c0, p)));
            }
            nc[3] = spu_fa(nc[3], c3);
            for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) w[4 * k + c] = nc[c]._u32[k];
        }
        const uint32_t q[12] = { w[0], w[5], w[10], w[3], w[1], w[6], w[8], w[7], w[2], w[4], w[9], w[11] };
        memcpy(out + 12u * i, q, sizeof q);
    }
}

/* ---- 3c. the ring allocation (0x7860 with 0x6608's first try, flag 0), on the info line ---- */
typedef struct {
    uint32_t size;
    int ok;                       /* 1 allocated, 0 = the lifted 0x7860 (0x68C0's spill buffer, a ring not set up) */
    int fresh;                    /* a label was read */
    uint32_t ea, off, loc, wrapped, lab_ea, end, lab, w3;
    int predict;                  /* modes 2 / 3: the line is left as read */
} EgAlloc;
static uint32_t nat_alloc_fn(uint8_t* L, void* a_)
{
    EgAlloc* a = (EgAlloc*)a_;
    a->ok = 0; a->fresh = 0;
    const uint32_t start = be32(L), end = be32(L + 8), cur = be32(L + 12), lab_ea = be32(L + 20);
    if (end == start) return 0;                          /* 0x7B38: 0x68C0 */
    const uint32_t size = a->size;
    if (2u * size > end - start) return 0;               /* 0x6608 returns 0 */
    const uint32_t r19 = start + size;
    uint32_t r7 = be32(L + 24), r13 = cur, r10 = cur + size;
    int r17 = r7 == 0;
    for (int pass = 0; pass < 2; pass++) {
        if (r17) {
            const uint8_t* lp = (lab_ea & 3u) ? NULL : eg_g(lab_ea, 4);
            if (!lp) return 0;
            r7 = __builtin_bswap32(__atomic_load_n((const uint32_t*)lp, __ATOMIC_ACQUIRE));
            a->fresh = 1;
        }
        const int conflict = (r7 > r13 && r7 <= r10) || (r10 > end && !(r7 > r19));
        if (!conflict) {
            uint32_t wrapped = 0;
            if (r10 > end) { r13 = start; wrapped = 1; r10 = r19; }
            a->ea = r13; a->off = be32(L + 4) + (r13 - start); a->loc = be32(L + 16); a->wrapped = wrapped;
            a->lab_ea = lab_ea; a->end = r13 + size; a->ok = 1; a->lab = r7; a->w3 = r10;
            if (!a->predict) { pbe32(L + 12, r10); if (a->fresh) pbe32(L + 24, r7); }
            return 1;
        }
        if (r17) return 0;                               /* flag 0: 0x6608 returns 0 -> 0x68C0 (the lifted path) */
        r17 = 1;
    }
    return 0;
}

/* ---- 3d. the hole (0x7B70 .. 0x7EC0): built at buffer offset 0 = LS address H, H = hole EA (mod 128) ---- */
#define EG_HB 2048u
static inline uint32_t hb_r(const uint8_t* hb, uint32_t H, uint32_t a) { return be32(hb + (a - H)); }
static inline void hb_w(uint8_t* hb, uint32_t H, uint32_t a, uint32_t v) { pbe32(hb + (a - H), v); }
/* the command words; returns the PUT size, 0 = does not fit (the native leaves the segment) */
static uint32_t nat_hole(const EgNat* N, const EgAlloc* A, uint8_t* hb, uint32_t* dc_lo, uint32_t* dc_hi)
{
    const uint32_t H = 0x10000u + (N->hole_ea & 127u);  /* any LS-like address with the EA's 128-byte phase */
    const uint32_t E = H + 16u * N->n16, put = 16u * N->n16;
    memset(hb, 0, put + 512u <= EG_HB ? put + 512u : EG_HB);   /* the commands, their shifts, the NOP's words */
    uint32_t W = H;
#define CW(v) do { if (W + 4u > H + EG_HB - 256u) return 0; hb_w(hb, H, W, (v)); W += 4u; } while (0)
    /* 0x7B70: after a wrap (alloc +0x14) the vertex cache invalidated (labelEA != 0, +0x15 set by the PUTs) */
    if (A->wrapped && A->lab_ea) { CW(0x00041710u); CW(0); CW(0x00041714u); CW(0); CW(0x00041714u); CW(0); CW(0x00041714u); CW(0); }
    /* 0x6A40 + 0x6528: the vertex arrays (the vertex area: after the indexes) */
    const uint32_t iarea = 2u * ((N->nidx + 7u) & ~7u);
    const uint32_t voff = A->off + iarea, loc = A->loc;
    for (uint32_t i = 0; i < N->nattr; i++) {
        const uint32_t attr = N->at[i][0], o = N->at[i][1], comps = N->at[i][2], type = N->at[i][3];
        CW(0x00040000u | ((attr << 2) + 0x1740u));
        CW(((N->astride & 255u) << 8) | ((comps & 255u) << 4) | (type & 255u));
        CW(0x00040000u | ((attr << 2) + 0x1680u));
        CW((voff + o) | (loc << 31));
    }
    /* 0x5B18..: invalidate, the index array, BEGIN, the draw packets, END */
    const uint32_t r34 = A->off & 0x1FFFFFFFu;
    CW(0x00041714u); CW(0);
    CW(0x0008181Cu); CW(r34); CW((loc & 255u) | 16u);
    CW(0x00041808u); CW(5);
    uint32_t cnt = N->nidx, first = 0;
    const uint32_t r19 = (((r34 + 127u) & ~127u) - r34) >> 1;
    if (r19 != 0 && cnt > r19) { CW(0x00041824u); CW((r19 - 1u) << 24); cnt -= r19; first = r19; }
    if (cnt > 0x7FF00u) return 0;
    CW(0x40001824u | (((cnt + 255u) >> 8) << 18));
    while (cnt > 256u) { CW(first | 0xFF000000u); cnt -= 256u; first += 256u; }
    if (cnt) CW(((cnt - 1u) << 24) | first);
    CW(0x00041808u); CW(0);
    /* 0x7EC0: the semaphore (the ring's label: the end of this allocation) */
    if (A->lab_ea) { CW(0x00041D6Cu); CW(A->lab_ea & 0xFF0u); CW(0x00041D74u); CW(A->end); }
#undef CW
    /* 0x81F8: a command whose arguments cross a 128-byte line is split there (the rest shifted by a word) */
    const uint32_t r27 = W - H;
    uint32_t inserted = 0;
    if (r27) {
        uint32_t r9 = H, r12 = 0, r11 = 0, r17 = 0, r16 = 0, r18 = 0, r30 = r27, r19e = H + (r27 & ~3u);
        uint32_t r15 = 0, r10 = 0, r14 = 0, r8 = 0, r20 = 0, r21 = 0, r2 = 0;
        for (int guard = 0; ; guard++) {
            if (guard > 4096) return 0;
            const int r36 = r19e > r12;
            const int r3 = r18 == r11;
            r18 = r9 & ~127u;
            if (!r36) break;
            if (r9 + 4u > H + EG_HB - 256u) return 0;
            r15 = r16; r10 = r12;
            r16 = hb_r(hb, H, r9); r12 = r9;
            r14 = (r10 + 128u) & ~127u;
            r8 = r14 - (r10 + 4u);
            r20 = r17 - r8;
            const uint32_t r40 = r8 >> 2, r42 = (r15 >> 28) & 4u;
            r17 = (r16 >> 16) & 0x1FFCu;
            const uint32_t r39 = r42 ^ 4u, r38 = r9 + r17;
            r21 = (r39 & 0xFFFFu) * (r40 & 0xFFFFu);
            r2 = r8 << 16;
            r11 = r38 & ~127u;
            r9 = r38 + 4u;
            if (r3) continue;
            /* 0x82D0: split the command at r10 at the line r14 */
            if (r10 < H || r14 < H) return 0;
            const uint32_t r54 = (r15 & 0xE003FFFFu) | (r2 & ~0xE003FFFFu);
            const uint32_t r50 = r8 == 0 ? 0u : r54;
            const uint32_t r49 = (r19e - r14) & ~127u;
            if (r14 + r49 + 128u + 16u > H + EG_HB) return 0;
            hb_w(hb, H, r10, r50);
            memmove(hb + (r14 - H) + 4, hb + (r14 - H), r49 + 128u - 4u);
            const uint32_t r77 = (r15 & 0xE003FFFFu) | ((r20 << 16) & ~0xE003FFFFu);
            hb_w(hb, H, r14, r77 + r21);
            r9 = r14; r12 = r14; r19e += 4u; r11 = r18; r30 += 4u;
            inserted += 4u;
        }
        (void)r30;
    }
    W += inserted;
    /* 0x7FC0: one NOP over the rest of the hole; its argument words are stale local store in the job */
    const int32_t nw = (int32_t)(E - W) >> 2;
    if (nw < 0) return 0;
    if (nw) {
        hb_w(hb, H, W, 0x40000100u | ((uint32_t)(nw - 1) << 18));
        *dc_lo = W - H + 4u; *dc_hi = E - H;
        memset(hb + (W - H) + 4, 0, E - W - 4u);
    } else { *dc_lo = *dc_hi = 0; }
    return put;
}

/* ---- 3e. the record (eg_dec_begin + eg_skin_snap + eg_hook_noff + eg_hook_iput + eg_hook_vput, plan path, mode 1) ---- */
static void nat_record(const EgNat* N, const EgAlloc* A, const rsx_edge_seg* mtmp, rsx_edge_seg* s)
{
    memset(s, 0, sizeof *s);
    s->sent[0] = s->sent[1] = s->sent[2] = RSX_EDGE_NOENT; s->ient = RSX_EDGE_NOENT;
    s->o_a = N->sr[0].off; s->sent[0] = N->sr[0].ent;
    if (N->fmt == 1) { s->o_b = N->sr[1].off; s->sent[1] = N->sr[1].ent; }
    if (N->skinned) { s->o_w = N->sr[2].off; s->sent[2] = N->sr[2].ent; }
    s->cflags = RSX_EDGE_CF_B;
    s->nverts = N->numv; s->outfmt = N->fmt; s->bits = N->bits;
    s->flags = N->fmt == 1 ? RSX_EDGE_F_TANGENT : 0u;
    for (int k = 0; k < 4; k++) s->X[k] = N->X[k];
    if (N->skinflags && mtmp) {
        s->o_m = mtmp->up_off; s->up_end = mtmp->up_end; s->nmat = N->cnt; s->up_len = mtmp->up_len;
        s->flags |= N->skinflags;
    }
    if (N->half && !(N->half & 0x8000u)) { s->flags |= RSX_EDGE_F_NOFF; s->noff = (N->half << 13) + 0x38000000u; }   /* 0xE200 + fcgt 0 */
    const uint32_t iarea = 2u * ((N->nidx + 7u) & ~7u);
    s->key = A->off + iarea;
    s->ikey = A->off; s->nidx = N->ir.nidx; s->ient = N->ir.ent;
    s->iid_lo = (uint32_t)N->ir.id; s->iid_hi = (uint32_t)(N->ir.id >> 32);
}

/* ---- check mode (2, 3): what the lifted steps of one segment must leave (eg_skin_snap and eg_hook_vput compare) ---- */
struct EgExpect {
    int armed, rec_seen, rec_bad, mat_seen, mat_bad;
    uint32_t rec_k, rec_job, mat_k, mat_cnt, mat_job;
    rsx_edge_seg seg;
    uint32_t cnt;
    uint32_t mats[12u * 256u];
};
static volatile int s_nat_said;
static NOINL void eg_exp_mats(const float* mo, uint32_t cnt)
{
    EgExpect* x = t_exp;
    if (!x || !x->armed) return;
    x->mat_seen = 1;
    if (cnt != x->cnt || (cnt && memcmp(mo, x->mats, 48u * cnt))) {
        x->mat_bad = 1;
        uint32_t k = 0; while (k < 12u * cnt && k < 12u * x->cnt && ((const uint32_t*)mo)[k] == x->mats[k]) k++;
        x->mat_k = k; x->mat_cnt = cnt;
        x->mat_job = k < 12u * cnt ? ((const uint32_t*)mo)[k] : 0u;
    }
}
static NOINL void eg_exp_rec(const rsx_edge_seg* s)
{
    EgExpect* x = t_exp;
    if (!x || !x->armed) return;
    x->rec_seen = 1;
    rsx_edge_seg a = *s, b = x->seg;
    a.up_off = b.up_off = 0; a.up_len = b.up_len = 0; a.up_end = b.up_end = 0; a.o_m = b.o_m = 0;   /* the matrices' allocation */
    a.serial = b.serial = 0; a.bk[0] = a.bk[1] = b.bk[0] = b.bk[1] = 0;
    if (memcmp(&a, &b, sizeof a)) {
        x->rec_bad = 1;
        const uint32_t* pa = (const uint32_t*)&a, *pb = (const uint32_t*)&b;
        uint32_t k = 0; while (k < sizeof a / 4 && pa[k] == pb[k]) k++;
        x->rec_k = k; x->rec_job = k < sizeof a / 4 ? pa[k] : 0u;
    }
}

/* ---- the job's own steps of one pass (0x6060 .. 0x6170), with the claim (claimed = 0) or after the native's claim ---- */
static int nat_lifted_pass(spu_context* ctx, uint32_t claimed)
{
    u128* g = ctx->gpr;
    const uint32_t sp = g[1]._u32[0];
    if (!claimed) {
        g[4] = spu_ori(g[81], 0); g[3] = spu_shlqbyi(g[82], 0);
        EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_00005428, 0x6070);
        if (!g[3]._u32[0]) return -1;                    /* the queue is empty: 0x61D8, no completion */
    } else spu_native_get(ctx, g[81]._u32[0] & LSM, claimed, 32);   /* 0x5428's 0x62D8: the work record */
    g[4] = spu_ori(g[90], 0); g[9] = spu_cwd(g[1], 8); g[5] = spu_ori(g[89], 0); g[3] = spu_shlqbyi(g[81], 0);
    g[6] = spu_ai(g[1], 288); g[7] = spu_ai(g[1], 192);
    { u128 q = spu_ls_read128(ctx, sp + 0x120); q._u32[2] = 0; q._u32[0] = 0; spu_ls_write128(ctx, sp + 0x120, q);
      q = spu_ls_read128(ctx, sp + 0xC0); q._u32[2] = 0; q._u32[0] = 0; spu_ls_write128(ctx, sp + 0xC0, q); }
    EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_00004DF8, 0x60C0);
    g[3] = spu_ori(g[85], 0);
    EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_000041B0, 0x60C8);
    g[49] = spu_ls_read128(ctx, sp + 0x120); g[48] = spu_rotqbyi(g[49], 8); g[46] = spu_shli(g[48], 3);
    ctx->int_enable = 0;
    spu_wrch(ctx, MFC_LSA, g[49]); spu_wrch(ctx, MFC_EAL, g[87]); spu_wrch(ctx, MFC_Size, g[46]);
    spu_wrch(ctx, MFC_TagID, g[92]); spu_wrch(ctx, MFC_Cmd, g[88]);
    ctx->int_enable = 1;
    g[45] = spu_ls_read128(ctx, sp + 0xC0); g[44] = spu_rotqbyi(g[45], 8); g[42] = spu_shli(g[44], 3);
    ctx->int_enable = 0;
    spu_wrch(ctx, MFC_LSA, g[45]); spu_wrch(ctx, MFC_EAL, g[86]); spu_wrch(ctx, MFC_Size, g[42]);
    spu_wrch(ctx, MFC_TagID, g[91]); spu_wrch(ctx, MFC_Cmd, g[88]);
    ctx->int_enable = 1;
    g[3] = spu_ori(g[93], 0);
    EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_00004168, 0x6140);
    g[5] = spu_ori(g[90], 0); g[3] = spu_ori(g[82], 0);
    { u128 q = spu_ls_read128(ctx, sp + 0x20); q._u32[0] = 0; spu_ls_write128(ctx, sp + 0x20, q); }
    g[4] = spu_ori(g[81], 0); g[6] = spu_shlqbyi(g[85], 0); g[7] = spu_ori(g[89], 0); g[8] = spu_shlqbyi(g[94], 0);
    g[9] = spu_ai(g[1], 32);
    EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_00005740, 0x6170);
    const uint32_t ret = g[3]._u32[0];
    g[39] = spu_ls_read128(ctx, sp + 0x20);
    g[38] = spu_clgt(g[39], g[84]); g[36] = spu_sf(g[39], g[84]); g[35] = spu_ceqi(g[38], 0);
    g[84] = spu_and(g[36], g[35]);
    return ret ? 1 : 0;
}

/* ---- the native's PUT of the hole: the DMA engine's PUTF, from a dead stack area below the loop's frame ---- */
static void nat_put_hole(spu_context* ctx, const uint8_t* hb, uint32_t hole_ea, uint32_t put)
{
    const uint32_t sp = ctx->gpr[1]._u32[0] & LSM;
    const uint32_t lsa = ((sp - 0x500u) & ~127u) | (hole_ea & 127u);
    memcpy(ctx->ls + lsa, hb, put);
    if (spu_dma_fast()) mfc_do_transfer_lean(ctx, lsa, hole_ea, put, 0x22);
    else mfc_do_transfer_raw(ctx, lsa, hole_ea, put, 0x22);
}

/* ---- per-thread state, the job's counters (one atomic add each per job) ---- */
typedef struct {
    EgNat n;
    uint8_t hb[EG_HB];
    uint32_t dc_lo, dc_hi, put;
    EgAlloc a;
    EgExpect x;
    uint64_t seg, decl, rest, skb, chk, bad, race, label, fchk, fbad, tsc, t0;
    uint32_t mix;
} EgJob;
static _Thread_local EgJob* t_job;

/* the ring's lock-line update (wws_line_update: the line locked, changed, the reservations on it broken) */
typedef struct { EgAlloc* a; uint32_t w3, w6; } EgRing;
static void nat_ring_fn(uint8_t* L, void* p)
{
    EgRing* x = (EgRing*)p;
    x->w3 = be32(L + 12); x->w6 = be32(L + 24);
    (void)nat_alloc_fn(L, x->a);
}
static void nat_ring_undo_fn(uint8_t* L, void* p)   /* (a hole that did not fit) the line as it was */
{
    const EgRing* x = (const EgRing*)p;
    pbe32(L + 12, x->w3); pbe32(L + 24, x->w6);
}
/* PS3RECOMP_EDGE_NATIVE_FAST=0: the lock-line updates through the DMA engine's GETLLAR / PUTLLC (spu_native_atomic_line) */
static uint32_t nat_claim_fn_a(uint8_t* L, void* p) { nat_claim_fn(L, p); return 0; }
static uint32_t nat_ring_fn_a(uint8_t* L, void* p) { nat_ring_fn(L, p); return 0; }
static uint32_t nat_ring_undo_fn_a(uint8_t* L, void* p) { nat_ring_undo_fn(L, p); return 0; }
static inline void nat_line(spu_context* ctx, uint32_t ea, void (*fn)(uint8_t*, void*), uint32_t (*fa)(uint8_t*, void*), void* arg)
{
    if (g_nat_fast) wws_line_update(ea, fn, arg);
    else (void)spu_native_atomic_line(ctx, ea, fa, arg);
}

static void nat_flush(EgJob* j, int job_end)
{
    const rsx_edge_api* api = eg_api();
    if (job_end) api->cnote(RSX_EDGE_N_NAT_JOBS, 1);
    if (j->seg) { api->cnote(RSX_EDGE_N_NAT_SEG, j->seg); api->cnote(RSX_EDGE_N_PLAN_B, j->seg); api->cnote(RSX_EDGE_N_IDX_SKIP, j->seg); }
    if (j->skb) api->cnote(RSX_EDGE_N_SKIPPED_BYTES, j->skb);
    if (j->decl) api->cnote(RSX_EDGE_N_NAT_DECL, j->decl);
    if (j->rest) api->cnote(RSX_EDGE_N_NAT_REST, j->rest);
    if (j->chk) api->cnote(RSX_EDGE_N_NAT_CHK, j->chk);
    if (j->bad) api->cnote(RSX_EDGE_N_NAT_BAD, j->bad);
    if (j->race) api->cnote(RSX_EDGE_N_NAT_RACE, j->race);
    if (j->label) api->cnote(RSX_EDGE_N_NAT_LABEL, j->label);
    if (j->fchk) api->cnote(RSX_EDGE_N_NAT_FREE_CHK, j->fchk);
    if (j->fbad) api->cnote(RSX_EDGE_N_NAT_FREE_BAD, j->fbad);
    if (j->t0) { j->tsc += __rdtsc() - j->t0; j->t0 = 0; }
    if (j->tsc) api->cnote(RSX_EDGE_N_NAT_TSC, j->tsc);
    j->tsc = 0;
    j->seg = j->decl = j->rest = j->skb = j->chk = j->bad = j->race = j->label = j->fchk = j->fbad = 0;
}
/* the loop's end: 0x61BC (the completion counter += 1, the job's own 0xE3E8) when `completion`, then 0x61D8 */
static int nat_finish(spu_context* ctx, EgJob* j, int completion)
{
    u128* g = ctx->gpr;
    if (completion) {
        g[64] = spu_il(8); g[63] = spu_ai(g[82], 8); g[4] = spu_il(1);
        g[62] = spu_ls_read128(ctx, g[82]._u32[0] + g[64]._u32[0]);
        g[3] = spu_rotqby(g[62], g[63]);
        EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_0000E3E8, 0x61D8);
    }
    nat_flush(j, 1);
    return 1;
}

/* mode 2 / 3: one segment checked: the native's prediction, the job's steps, the comparison */
static int nat_check_pass(spu_context* ctx, EgJob* j, int planned, uint32_t ring_line)
{
    EgNat* N = &j->n;
    EgExpect* x = &j->x;
    int predicted = 0;
    uint8_t L0[128];
    rsx_edge_seg mt;
    if (planned) {
        const uint8_t* L = eg_g(ring_line, 128);
        if (L && (!N->cnt || N->cnt <= 256u)) {
            memcpy(L0, L, 128);
            uint8_t Lp[128]; memcpy(Lp, L0, 128);
            j->a.size = N->size; j->a.predict = 1;
            if (nat_alloc_fn(Lp, &j->a)) {
                j->put = nat_hole(N, &j->a, j->hb, &j->dc_lo, &j->dc_hi);
                if (j->put) {
                    memset(&mt, 0, sizeof mt);
                    nat_record(N, &j->a, N->skinflags ? &mt : NULL, &x->seg);
                    x->cnt = N->cnt;
                    if (N->cnt) nat_mats(N, x->mats);
                    x->armed = 1; x->rec_seen = x->rec_bad = x->mat_seen = x->mat_bad = 0;
                    t_exp = x;
                    predicted = 1;
                }
            }
            j->a.predict = 0;
        }
    }
    const int r = nat_lifted_pass(ctx, 0);
    t_exp = NULL;
    if (!predicted) return r;
    x->armed = 0;
    if (r < 0 || memcmp(ctx->ls + (ctx->gpr[81]._u32[0] & LSM), N->rec, 32)) { j->race++; return r; }   /* it took another segment */
    j->chk++;
    int bad = 0;
    const uint8_t* L1 = vm_base + ring_line;
    const uint32_t w3 = be32(L1 + 12), w6 = be32(L1 + 24);
    const uint32_t size = spu_ls_read128(ctx, ctx->gpr[1]._u32[0] + 0x20)._u32[0];
    const uint32_t pw3 = j->a.w3, pw6 = j->a.fresh ? j->a.lab : be32(L0 + 24);
    if (w6 != pw6) bad |= 32;
    if (size != N->size) bad |= 1;
    if (w3 != pw3) bad |= 2;
    if (!x->rec_seen || x->rec_bad) bad |= 4;
    if (N->cnt && (!x->mat_seen || x->mat_bad)) bad |= 8;
    {
        const uint8_t* h = eg_g(N->hole_ea, j->put);
        if (!h) bad |= 16;
        else for (uint32_t k = 0; k < j->put; k++) {
            if (k >= j->dc_lo && k < j->dc_hi) continue;    /* the NOP's arguments (stale local store in the job) */
            if (h[k] != j->hb[k]) {
                bad |= 16;
                if (__atomic_fetch_add(&s_nat_said, 1, __ATOMIC_RELAXED) < 8) {
                    fprintf(stderr, "[edge-gpu] NATIVE CHECK: hole %08X byte %u: job %02X native %02X (put %u, nop args %u-%u, wrapped %u)\n",
                            N->hole_ea, k, h[k], j->hb[k], j->put, j->dc_lo, j->dc_hi, j->a.wrapped);
                    fprintf(stderr, "[edge-gpu]   job   :"); for (uint32_t q = 0; q < j->put && q < 256u; q += 4) fprintf(stderr, " %08X", be32(h + q)); fprintf(stderr, "\n");
                    fprintf(stderr, "[edge-gpu]   native:"); for (uint32_t q = 0; q < j->put && q < 256u; q += 4) fprintf(stderr, " %08X", be32(j->hb + q)); fprintf(stderr, "\n");
                }
                break;
            }
        }
    }
    if (bad && (j->a.fresh || w6 != pw6)) { j->label++; return r; }   /* both read the RSX's label, at different moments */
    if (bad == 4 && x->rec_seen && (x->rec_k == 8 || x->rec_k == 9 || x->rec_k == 10 || (x->rec_k >= 23 && x->rec_k <= 25) || (x->rec_k >= 28 && x->rec_k <= 30))) {
        j->race++; return r;                             /* o_a / o_b / o_w / sent / ient: a cache entry refilled between the lookups */
    }
    if (bad) {
        j->bad++;
        if (__atomic_fetch_add(&s_nat_said, 1, __ATOMIC_RELAXED) < 8)
        {
            const uint32_t* pb = (const uint32_t*)&x->seg;
            fprintf(stderr, "[edge-gpu] NATIVE CHECK: segment %08X differs (bits %X: size %u/%u, line w3 %08X/%08X w6 %08X/%08X, "
                            "record seen %d differs %d (word %u: job %08X native %08X), matrices seen %d differ %d (%u/%u, word %u: job %08X native %08X), "
                            "fmt %u raw %02X nattr %u xm %08X)\n",
                    N->rec_ea, bad, size, N->size, w3, pw3, w6, pw6, x->rec_seen, x->rec_bad, x->rec_k, x->rec_job,
                    x->rec_k < sizeof x->seg / 4 ? pb[x->rec_k] : 0u, x->mat_seen, x->mat_bad, x->mat_cnt, x->cnt, x->mat_k, x->mat_job,
                    x->mat_k < 12u * x->cnt ? x->mats[x->mat_k] : 0u, N->fmt, N->rawfmt, N->nattr, N->xm);
        }
    }
    return r;
}

/* ---- 0x6020: the loop ---- */
static int eg_loop(spu_context* ctx)
{
    if (unlikely(__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0)) edge_init();
    const rsx_edge_api* api = eg_api();
    if (api->size < offsetof(rsx_edge_api, native) + sizeof api->native || !api->native) return 0;
    const int nm = api->native();
    if (nm <= 0 || nm > 3 || api->mode() != 1 || !api->cache_on() || g_spu_jobrec_mode) return 0;
    if (!t_job) { t_job = (EgJob*)calloc(1, sizeof(EgJob)); if (!t_job) return 0; }
    EgJob* j = t_job;
    EgNat* N = &j->n;
    {   /* PS3RECOMP_EDGE_NATIVE_TSC=1: the cycles inside the loop (diagnostic) */
        static int tsc = -1;
        if (unlikely(tsc < 0)) { const char* te = getenv("PS3RECOMP_EDGE_NATIVE_TSC"); tsc = te && *te == '1'; }
        j->t0 = tsc ? __rdtsc() : 0;
    }
    u128* g = ctx->gpr;
    const uint8_t* ls = ctx->ls;
    const uint32_t A = g[82]._u32[0] & LSM, sp = g[1]._u32[0] & LSM;
    if ((A & 15u) || A + 16u > SPU_LS_SIZE || sp < 0x4000u) return 0;
    const uint32_t ring_base = word_at(ls, A), qline = word_at(ls, A + 4u) & ~127u;
    const uint32_t spu = word_at(ls, word_at(ls, 0xF6B0) & LSQ);
    const uint32_t ring_line = ring_base + 128u + 128u * spu;
    if ((ring_line & 127u) || !eg_g(ring_line, 128) || !eg_g(qline, 128)) return 0;
    const int culls_off = edge_cull_trim_off();
    N->tab_ok = !memcmp(ls + DEC_TAB, k_dec_tab_be, sizeof k_dec_tab_be);
    eg_window();
    for (;;) {
        /* 1. the ring's free bytes */
        if (!(g[84]._u32[0] > 0xBFFFu)) {
            uint32_t fr = 0;
            const int ok = nat_ring_free(ring_base, spu, &fr);
            if (nm >= 2) {   /* the job's own 0x5210 as well: the check */
                g[3] = spu_ori(g[85], 0); g[30] = spu_ls_read128(ctx, 0xF6B0); g[31] = spu_ls_read128(ctx, g[82]._u32[0]);
                g[5] = spu_ls_read128(ctx, g[30]._u32[0]); g[4] = spu_rotqby(g[31], g[82]);
                EG_CALL(jobmod_d0d15ec83992_ea2a0_spu_func_00005210, 0x6050);
                j->fchk++;
                if (!ok || g[3]._u32[0] != fr) j->fbad++;
                fr = g[3]._u32[0];
            } else if (!ok) { nat_flush(j, 0); return 0; }   /* the lifted pass reads them */
            g[84]._u32[0] = fr;
            if (!(fr > 0xBFFFu)) return nat_finish(ctx, j, 1);
        }
        /* 2. the next segment: read, planned, claimed */
        uint32_t claimed = 0;
        int planned = 0;
        for (int tries = 0; ; tries++) {
            const uint8_t* q = vm_base + qline;
            const uint32_t h1 = gbe16(q + 2), h2 = gbe16(q + 4), base = be32(q + 12);
            if (h1 <= h2 || tries > 64) {
                if (nm >= 2) break;                          /* the job's claim below */
                EgClaim c = { h2, 0, 0 };
                nat_line(ctx, qline, nat_claim_fn, nat_claim_fn_a, &c);
                if (c.r == 0) return nat_finish(ctx, j, 0);
                if (c.r == 1) { claimed = c.rec; planned = 0; break; }   /* (h1 grew meanwhile) the job's path for it */
                continue;
            }
            const uint32_t rec_ea = base + 32u * h2;
            const int why = nat_plan(ctx, N, rec_ea, culls_off);
            if (why) {
                api->note((uint32_t)why);
                if (nm == 1) { j->decl++; nat_flush(j, 0); return 0; }   /* the job's lifted pass makes this segment */
                break;
            }
            planned = 1;
            if (nm == 2 || (nm == 3 && (++j->mix & 1u))) break;    /* checked: the job's own claim and steps */
            EgClaim c = { h2, 0, 0 };
            nat_line(ctx, qline, nat_claim_fn, nat_claim_fn_a, &c);
            if (c.r == 0) return nat_finish(ctx, j, 0);
            if (c.r == 1) { claimed = c.rec; break; }
            planned = 0;                                     /* another job took it: read the queue again */
        }
        int ret;
        if (!claimed) {                                      /* modes 2 / 3: the job's steps, compared */
            ret = nat_check_pass(ctx, j, planned, ring_line);
            if (ret < 0) return nat_finish(ctx, j, 0);
        } else if (!planned) { j->rest++; ret = nat_lifted_pass(ctx, claimed); }
        else {
            /* 3. the segment natively */
            rsx_edge_seg mt; float* mo = NULL;
            int fail = 0;
            if (N->cnt) {
                memset(&mt, 0, sizeof mt);
                mo = (float*)api->alloc(48u * N->cnt, &mt);
                if (!mo) fail = EGD_ALLOC;
                else nat_mats(N, (uint32_t*)mo);
            }
            if (!fail) {
                j->a.size = N->size; j->a.predict = 0;
                EgRing rg = { &j->a, 0, 0 };
                nat_line(ctx, ring_line, nat_ring_fn, nat_ring_fn_a, &rg);
                if (!j->a.ok) fail = EGD_RING;
                else if (!(j->put = nat_hole(N, &j->a, j->hb, &j->dc_lo, &j->dc_hi))) {
                    nat_line(ctx, ring_line, nat_ring_undo_fn, nat_ring_undo_fn_a, &rg);   /* only this SPU's jobs use the line */
                    fail = EGD_HOLE;
                }
            }
            if (fail) { api->note((uint32_t)fail); j->rest++; ret = nat_lifted_pass(ctx, claimed); }
            else {
                rsx_edge_seg s;
                nat_record(N, &j->a, N->cnt ? &mt : NULL, &s);
                api->publish(&s);                            /* before the hole: the RSX parks at it until then */
                nat_put_hole(ctx, j->hb, N->hole_ea, j->put);
                j->seg++; j->skb += N->skb;
                /* 4. main's bookkeeping of the ring's free bytes (0x6170) */
                const uint32_t r84 = g[84]._u32[0];
                g[84]._u32[0] = N->size > r84 ? 0u : r84 - N->size;
                ret = 1;                                     /* 0x5740's return: the label EA is set */
            }
        }
        if (!ret) return nat_finish(ctx, j, 1);
        /* 5. the time budget */
        const uint32_t budget = word_at(ls, (A + 12u) & LSM);
        if (budget) {
            const uint32_t now = ~spu_rdch(ctx, SPU_RdDec)._u32[0];
            if (!(budget > now - g[96]._u32[0])) return nat_finish(ctx, j, 1);
        }
    }
}
