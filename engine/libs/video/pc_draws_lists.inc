/*
 * (pc_draws, 2026-12-22) PS3_PC_DRAWS_LISTS (default 1; 0 = every op word applied on the draw thread, as before;
 * 2 = both, compared): a job's draw list is compiled by the worker that submits it. Included by rsx_pcr_lists.c.
 *
 * BEFORE the draw thread applied a list's register writes one by one to its register file (~60 words a draw), kept the
 * material key as they changed, and hashed the vertex-array registers into a mesh key at every draw. NOW the worker does
 * that arithmetic: a draw arrives as a record {material key part, mesh key part, dynamic state, its constant rows}, and
 * the draw thread looks the two objects up and collects the draw (rsx_pcl_draw, pc_draws_fast.inc).
 *
 * THE KEYS. Both are sums over registers of a hash of (register, value) (npk_term), so the part a list writes can be
 * summed without knowing what the registers held when it starts: with k registers written so far,
 *     key = (sum of the terms of the values written) + C[k],   C[k] = (sum at the list's start) - (start terms of those k)
 * C is made once per list on the draw thread. The material key is the very number g_npk_h would be, so the objects are
 * those the old way captured, and the old way finds them too.
 *
 * WHAT IS NOT COMPILED AWAY. The few registers the executor reads at a draw besides (PCL_EAGER: the fragment program's
 * address and location, the window, an attribute's current value) come with the record and are written before the draw,
 * as its constant rows are. All others are written late: a draw the executor cannot answer from its record (an object
 * unknown or stale) first gets every register write up to it (pcl_sync), then goes the old way; at the list's end the
 * register file is given each written register's last value once.
 * A list with anything but REGS / CONST / DRAW ops, or an upload / immediate word, is not compiled ([lists] says which).
 */
#define PCL_KEY   1u     /* in the material key (npk) */
#define PCL_GEO   2u     /* vertex arrays, base, index: the mesh key */
#define PCL_DYN   4u     /* dynamic state: pcl_dynr[] */
#define PCL_EAGER 8u     /* read at a draw, in no key: written before it */
#define PCL_NO    16u    /* the dispatcher acts on it: not a list to compile */
#define PCL_NDYN  9u
static const u16 pcl_dynr[PCL_NDYN] = { 0x08C0, 0x08C4, 0x0334, 0x0A68, 0x0A78, 0x0A7C, 0x1D78, 0x0384, 0x0388 };   /* pcd_dyn's order */

typedef struct { u64 k, g; u32 at, c0, e0; u16 nk, ng, dyn, nc, ne, pad; } pcl_rec;   /* at: the DRAW op's payload in w[] */
typedef struct { u32 mask, v[PCL_NDYN]; } pcl_dyn;
typedef struct { u32 nrec, ndyn, nfin, ncop, ctail, neag, nfk, nfg; } pcl_hdr;
/* after the header: pcl_rec[nrec], pcl_dyn[ndyn], (register, value)[nfin], (method, value)[neag], CONST ops' places[ncop], u16 key registers in
 * the order first written [nfk], u16 mesh registers [nfg] */

static int s_pcl = -1;                    /* PS3_PC_DRAWS_LISTS; -1 = not read */
static volatile int s_pcl_go;             /* the tables below are filled: workers may compile */
static u8 s_pcl_cls[2048];
static u8 s_pcl_di[2048];                 /* a dynamic register's place in pcl_dynr */
static u16 s_npk_pos[2048];               /* a key register's place in s_npk_idx */
static u16 s_geo_idx[64]; static u8 s_geo_pos[2048];
static u32 s_geo_n, s_geo_val[64]; static u64 s_geo_term[64], s_geo_sum; static int s_geo_primed;
static u64 s_pcl_st[8];                   /* lists run compiled, draws from their record, eager register writes, draws synced for an object,
                                           * op words not applied, compared, different */
static volatile u64 s_pcl_no[4];          /* lists not compiled: an op, a register, too big / no memory, compiled */
static volatile u32 s_pcl_nor[2];         /* the first such op / register */

typedef struct {
    u32 cur, stamp[2048], val[2048]; u64 term[2048];
    u16 seen[2048], fk[2048], fg[64];
    pcl_rec* rec; u32 crec; pcl_dyn* dyn; u32 cdyn; u32* cop; u32 ccop; u32* eag; u32 ceag;
    u32* out; u32 cout;
} pcl_ws;
static _Thread_local pcl_ws* t_pcl;
static int pcl_grow(void** p, u32* cap, u32 need, size_t each)
{
    if (need <= *cap) return 1;
    u32 c = *cap ? *cap : 256u;
    while (c < need) c *= 2u;
    void* q = realloc(*p, (size_t)c * each);
    if (!q) return 0;
    *p = q; *cap = c;
    return 1;
}
static u32 pcl_no(int why, u32 what)
{
    __atomic_fetch_add(&s_pcl_no[why], 1, __ATOMIC_RELAXED);
    if (why < 2 && !__atomic_load_n(&s_pcl_nor[why], __ATOMIC_RELAXED)) __atomic_store_n(&s_pcl_nor[why], what | 0x80000000u, __ATOMIC_RELAXED);
    return 0;
}

/* The worker: the list's compiled form in *out (this thread's, until its next call), its words; 0 = not compiled. */
static u32 pcl_compile(const u32* ops, u32 nwords, const u32** out)
{
    if (!__atomic_load_n(&s_pcl_go, __ATOMIC_ACQUIRE)) return 0;
    pcl_ws* const t = t_pcl ? t_pcl : (t_pcl = (pcl_ws*)calloc(1, sizeof(pcl_ws)));
    if (!t) return pcl_no(2, 0);
    if (++t->cur == 0) { memset(t->stamp, 0, sizeof t->stamp); t->cur = 1; }
    const u32 cur = t->cur;
    u32 nrec = 0, ndyn = 0, ncop = 0, c0 = 0, nseen = 0, nfk = 0, nfg = 0, neag = 0, e0 = 0, dynch = 1;
    u64 k = 0, g = 0;
    pcl_dyn d; memset(&d, 0, sizeof d);
    const u32 *w = ops, *end = ops + nwords;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, n = h & 0xFFFFFFu;
        if (n > (u32)(end - w)) break;                       /* cut short: as the walk below ends */
        if (op == PCR_OP_REGS) {
            const u32 c = n ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < n; i++) {
                const u32 m = w[1u + 2u * i], v = w[2u + 2u * i], x = m >> 2;
                const u32 cls = (m & 3u) || x >= 2048u ? PCL_NO : s_pcl_cls[x];
                if (cls & PCL_NO) return pcl_no(1, m);
                const int first = t->stamp[x] != cur;
                if (first) { t->stamp[x] = cur; t->seen[nseen++] = (u16)x; }
                else if (t->val[x] == v) continue;
                t->val[x] = v;
                if (cls & (PCL_KEY | PCL_GEO)) {
                    const u64 q = npk_term(x, v), o = first ? 0u : t->term[x];
                    t->term[x] = q;
                    if (cls & PCL_KEY) { k += q - o; if (first) t->fk[nfk++] = (u16)x; }
                    else { g += q - o; if (first) t->fg[nfg++] = (u16)x; }
                }
                if (cls & PCL_DYN) { const u32 q = s_pcl_di[x]; d.mask |= 1u << q; d.v[q] = v; dynch = 1; }
                if (cls & PCL_EAGER) {
                    if (!pcl_grow((void**)&t->eag, &t->ceag, 2u * neag + 2u, 4u)) return pcl_no(2, 0);
                    t->eag[2u * neag] = m; t->eag[2u * neag + 1u] = v; neag++;
                }
            }
        } else if (op == PCR_OP_CONST) {
            if (n < 2u || w[1] > RSX_DSP_NUM_CONSTANTS || w[0] >= RSX_DSP_NUM_CONSTANTS || w[0] + w[1] > RSX_DSP_NUM_CONSTANTS || 2u + 4u * w[1] > n)
                return pcl_no(0, op);
            if (!pcl_grow((void**)&t->cop, &t->ccop, ncop + 1u, 4u)) return pcl_no(2, 0);
            t->cop[ncop++] = (u32)(w - ops);
        } else if (op == PCR_OP_DRAW) {
            if (n < 3u || ncop - c0 > 0xFFFFu || neag - e0 > 0xFFFFu) return pcl_no(0, op);
            if (dynch) {
                if (ndyn >= 0xFFFFu || !pcl_grow((void**)&t->dyn, &t->cdyn, ndyn + 1u, sizeof(pcl_dyn))) return pcl_no(2, 0);
                t->dyn[ndyn++] = d; dynch = 0;
            }
            if (!pcl_grow((void**)&t->rec, &t->crec, nrec + 1u, sizeof(pcl_rec))) return pcl_no(2, 0);
            t->rec[nrec++] = (pcl_rec){ k, g, (u32)(w - ops), c0, e0, (u16)nfk, (u16)nfg, (u16)(ndyn - 1u), (u16)(ncop - c0), (u16)(neag - e0), 0u };
            c0 = ncop; e0 = neag;
        } else if (op == PCR_OP_END) break;
        else return pcl_no(0, op);                           /* (PCR_OP_CITY too: a list that teaches a city material is walked, until it is known) */
        w += n;
    }
    if (!nrec) return pcl_no(0, 0);
    const u32 words = (u32)((sizeof(pcl_hdr) + nrec * sizeof(pcl_rec) + ndyn * sizeof(pcl_dyn)) / 4u) + 2u * nseen + 2u * neag + ncop + (nfk + 1u) / 2u + (nfg + 1u) / 2u;
    if (!pcl_grow((void**)&t->out, &t->cout, words, 4u)) return pcl_no(2, 0);
    pcl_hdr* const H = (pcl_hdr*)t->out;
    *H = (pcl_hdr){ nrec, ndyn, nseen, ncop, c0, neag, nfk, nfg };
    u32* q = (u32*)(H + 1);
    memcpy(q, t->rec, nrec * sizeof(pcl_rec)); q += nrec * (sizeof(pcl_rec) / 4u);
    memcpy(q, t->dyn, ndyn * sizeof(pcl_dyn)); q += ndyn * (sizeof(pcl_dyn) / 4u);
    for (u32 i = 0; i < nseen; i++) { *q++ = t->seen[i]; *q++ = t->val[t->seen[i]]; }
    if (neag) memcpy(q, t->eag, neag * 8u);
    q += 2u * neag;
    if (ncop) memcpy(q, t->cop, ncop * 4u);
    q += ncop;
    memcpy(q, t->fk, nfk * 2u); q += (nfk + 1u) / 2u;
    memcpy(q, t->fg, nfg * 2u);
    __atomic_fetch_add(&s_pcl_no[3], 1, __ATOMIC_RELAXED);
    *out = t->out;
    return words;
}

int rsx_pcl_can(void);                                        /* pc_draws_fast.inc: the executor collects draws; -1 = there is none yet */
int rsx_pcl_draw(u64 k, u64 g, u32 ix_off, u32 ix_fmt, u32 nidx, const u32* dyn);
void rsx_pcl_learn(u64 g, u32 ix_off, u32 ix_fmt, u32 nidx);
/* The draw thread, once, after the key registers are known (rsx_pcr_npk_reset). */
static __attribute__((noinline)) void pcl_init(void)
{
    const int can = rsx_pcl_can();
    if (can < 0) return;
    const char* e = getenv("PS3_PC_DRAWS_LISTS"); s_pcl = (e && *e) ? atoi(e) : 1;
    if (g_npk_on != 1 || !can) s_pcl = 0;
    if (s_pcl > 0) {
        for (u32 i = 0; i < s_npk_n; i++) { s_pcl_cls[s_npk_idx[i]] |= PCL_KEY; s_npk_pos[s_npk_idx[i]] = (u16)i; }
        for (u32 a = 0; a < 16u; a++) { s_geo_idx[s_geo_n++] = (u16)((0x1680u >> 2) + a); s_geo_idx[s_geo_n++] = (u16)((0x1740u >> 2) + a); }
        static const u16 more[] = { 0x1738, 0x173C, 0x1FC0, 0x1DAC, 0x1DB0 };
        for (u32 i = 0; i < 5u; i++) s_geo_idx[s_geo_n++] = (u16)(more[i] >> 2);
        for (u32 i = 0; i < s_geo_n; i++) { s_pcl_cls[s_geo_idx[i]] |= PCL_GEO; s_geo_pos[s_geo_idx[i]] = (u8)i; }
        for (u32 i = 0; i < PCL_NDYN; i++) { s_pcl_cls[pcl_dynr[i] >> 2] |= PCL_DYN; s_pcl_di[pcl_dynr[i] >> 2] = (u8)i; }
        for (u32 m = 0x0180u; m < 0x0238u; m += 4u) s_pcl_cls[m >> 2] |= PCL_EAGER;      /* the target set: rsx_pcl_draw's post_np looks at it */
        for (u32 m = 0x0280u; m < 0x0290u; m += 4u) s_pcl_cls[m >> 2] |= PCL_EAGER;
        s_pcl_cls[0x08E4u >> 2] |= PCL_EAGER; s_pcl_cls[0x1EA0u >> 2] |= PCL_EAGER; s_pcl_cls[0x1D88u >> 2] |= PCL_EAGER;
        for (u32 x = 0; x < 2048u; x++) {
            const u32 m = x << 2;                             /* the words pcr_reg hands to the dispatcher */
            if (m >= 0x1FFCu || (m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) || m == 0x1808u || m == 0x1814u ||
                m == 0x1818u || m == 0x1824u || m == 0x1D94u || pcr_imm_reg(m)) s_pcl_cls[x] = PCL_NO;
            if (m >= 0x1C00u && m < 0x1D00u) s_pcl_cls[x] = PCL_EAGER;   /* an attribute's current value, whole words */
            /* A register of the pass (np_pass_key) in none of the classes: which target, blend, mask a draw has. A record does not
             * say it, so such a list goes the old way (pcr_reg makes the next draw look its pass up again). */
            else if (!s_pcl_cls[x] && pcr_pass_reg(m)) s_pcl_cls[x] = PCL_NO;
        }
        __atomic_store_n(&s_pcl_go, 1, __ATOMIC_RELEASE);
    }
    fprintf(stderr, "[lists] draw lists compiled by the worker that submits them (PS3_PC_DRAWS_LISTS): %s\n",
            s_pcl > 1 ? "on, and compared with the registers" : s_pcl > 0 ? "on" : "off");
}

static void pcl_geo_reset(const u32* R)                       /* as rsx_pcr_npk_reset, for the vertex-array registers */
{
    for (u32 i = 0; i < s_geo_n; i++) {
        const u32 x = s_geo_idx[i], v = R[x];
        if (s_geo_primed && v == s_geo_val[i]) continue;
        const u64 t = npk_term(x, v);
        s_geo_sum += t - s_geo_term[i]; s_geo_term[i] = t; s_geo_val[i] = v;
    }
    s_geo_primed = 1;
}
/* the constant rows of one CONST op, whole: no compare per row */
static inline void pcl_const(rsx_dispatch* e, const u32* w)
{
    const u32 slot = w[0], n = w[1];
    e->regs[0x1EFCu >> 2] = slot;
    if (!n) return;
    memcpy(e->constants[slot], w + 2, (size_t)n * 16u);
    s_st[6] += 3u + 4u * n; s_pcl_st[4] -= 3u + 4u * n;
    e->const_gen++;
    if (slot + n > RSX_BE_VSC_HI) g_pcd_higen++;
    for (u32 b = slot / 4u; b <= (slot + n - 1u) / 4u; b++) pcr_dirty(e, RSX_DSP_BLK_CONST0 + b);
}
/* the register writes from *at up to word `to`, as the old walk makes them */
static void pcl_sync(rsx_dispatch* e, const pcr_list* l, u32* at, u32 to)
{
    const u32 *w = l->w + *at, *end = l->w + to;
    while (w < end) {
        const u32 h = *w++, n = h & 0xFFFFFFu;
        if (n > l->nwords - (u32)(w - l->w)) break;
        if (h >> 24 == PCR_OP_REGS) {
            const u32 c = n ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < n; i++) pcr_reg(e, w[1u + 2u * i], w[2u + 2u * i]);
            s_st[6] += 1u + n; s_pcl_st[4] -= 1u + n;
        }
        w += n;
    }
    *at = to;
}
static u32 pcl_run(rsx_dispatch* e, const pcr_list* l)
{
    const pcl_hdr* const H = (const pcl_hdr*)(l->w + l->pcl);
    const pcl_rec* r = (const pcl_rec*)(H + 1);
    const pcl_dyn* const D = (const pcl_dyn*)(r + H->nrec);
    const u32* const fin = (const u32*)(D + H->ndyn);
    const u32* const eag = fin + 2u * H->nfin;
    const u32* const cop = eag + 2u * H->neag;
    const u16* const fk = (const u16*)(cop + H->ncop);
    const u16* const fg = fk + ((H->nfk + 1u) & ~1u);
    static u64 ck[2049], cg[65];
    u32 *const R = e->regs, dv0[PCL_NDYN], dv[PCL_NDYN], di = ~0u, at = 0;
    pcl_geo_reset(R);
    ck[0] = g_npk_h; for (u32 i = 0; i < H->nfk; i++) ck[i + 1u] = ck[i] - s_npk_term[s_npk_pos[fk[i]]];
    cg[0] = s_geo_sum; for (u32 i = 0; i < H->nfg; i++) cg[i + 1u] = cg[i] - s_geo_term[s_geo_pos[fg[i]]];
    for (u32 i = 0; i < PCL_NDYN; i++) dv0[i] = R[pcl_dynr[i] >> 2];
    s_pcl_st[0]++; s_pcl_st[4] += l->nwords;
    for (u32 i = 0; i < H->nrec; i++, r++) {
        const u32* const d = l->w + r->at;
        const u64 k = r->k + ck[r->nk], g = r->g + cg[r->ng];
        for (u32 c = 0; c < r->nc; c++) pcl_const(e, l->w + cop[r->c0 + c]);
        for (u32 c = 0; c < r->ne; c++) pcr_reg(e, eag[2u * (r->e0 + c)], eag[2u * (r->e0 + c) + 1u]);
        s_pcl_st[2] += r->ne;
        if (r->dyn != di) {
            di = r->dyn;
            for (u32 q = 0; q < PCL_NDYN; q++) dv[q] = D[di].mask >> q & 1u ? D[di].v[q] : dv0[q];
        }
        if (__builtin_expect(s_pcl > 1, 0)) {                 /* the check: the registers, now, say the same */
            pcl_sync(e, l, &at, r->at - 1u);
            u64 gs = 0; for (u32 q = 0; q < s_geo_n; q++) gs += npk_term(s_geo_idx[q], R[s_geo_idx[q]]);
            int bad = k != rsx_pcr_npk_full(R) || k != g_npk_h || g != gs;
            for (u32 q = 0; q < PCL_NDYN; q++) bad |= dv[q] != R[pcl_dynr[q] >> 2];
            s_pcl_st[5]++;
            if (bad && s_pcl_st[6]++ < 8u) fprintf(stderr, "[lists] CHECK: list %u draw %u: its record is not what the registers say\n", l->id, i);
        }
        if (rsx_pcl_draw(k, g, d[0], d[1], d[2], dv)) { s_st[7]++; s_pcl_st[1]++; continue; }
        s_pcl_st[3]++;
        pcl_sync(e, l, &at, r->at - 1u);
        pcr_draw(e, d[0], d[1], d[2]);
        rsx_pcl_learn(g, d[0], d[1], d[2]);
    }
    for (u32 c = H->ctail; c < H->ncop; c++) pcl_const(e, l->w + cop[c]);
    if (__builtin_expect(s_pcl > 1, 0)) {
        pcl_sync(e, l, &at, l->nwords);
        for (u32 i = 0; i < H->nfin; i++) if (R[fin[2u * i]] != fin[2u * i + 1u]) {
            if (s_pcl_st[6]++ < 8u) fprintf(stderr, "[lists] CHECK: list %u leaves register 0x%04X = 0x%08X, not 0x%08X\n", l->id, fin[2u * i] << 2, fin[2u * i + 1u], R[fin[2u * i]]);
            break;
        }
    }
    for (u32 i = 0; i < H->nfin; i++) pcr_reg(e, fin[2u * i] << 2, fin[2u * i + 1u]);
    return H->nrec;
}
static void pcl_report(double f)
{
    if (s_pcl <= 0) return;
    static u64 p[8], pn[4];
    u64 n[4]; for (int i = 0; i < 4; i++) n[i] = __atomic_load_n(&s_pcl_no[i], __ATOMIC_RELAXED);
    fprintf(stderr, "[lists] per frame: compiled %.1f, run %.1f: draws from their record %.0f, after their registers %.0f; registers"
                    " written before a draw %.0f; op words not applied %.0f | not compiled: another op %.1f (first 0x%X), a register %.1f (first 0x%04X), no memory %.1f\n",
            (double)(n[3] - pn[3]) / f, (double)(s_pcl_st[0] - p[0]) / f, (double)(s_pcl_st[1] - p[1]) / f,
            (double)(s_pcl_st[3] - p[3]) / f, (double)(s_pcl_st[2] - p[2]) / f,
            (double)(s_pcl_st[4] - p[4]) / f, (double)(n[0] - pn[0]) / f, s_pcl_nor[0] & 0x7FFFFFFFu, (double)(n[1] - pn[1]) / f,
            s_pcl_nor[1] & 0x7FFFFFFFu, (double)(n[2] - pn[2]) / f);
    if (s_pcl > 1) fprintf(stderr, "[lists] CHECK: %llu draws compared, %llu different\n", (unsigned long long)s_pcl_st[5], (unsigned long long)s_pcl_st[6]);
    memcpy(p, s_pcl_st, sizeof p); memcpy(pn, n, sizeof pn);
}
