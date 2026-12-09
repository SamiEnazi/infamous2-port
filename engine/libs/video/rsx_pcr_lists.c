/* PC renderer, native draw lists (PS3_PC_RENDER bit 4; include/ps3emu/ps3_pcr.h).
 *
 * Producers (the game module's native job 204) submit lists from SPU threads; the walker meets each list's token
 * in the command stream and hands its id to the draw thread (rsx_split.c SP_NATIVE, or directly without the split),
 * which runs it here: the list's state goes into the engine's own register file in order (its dispatcher: the
 * same register semantics, sinks and generations as a FIFO word), and each draw goes to the draw engine -- no
 * PS3 command for these draws passes the FIFO walk, the dispatcher on the walker or the ring.
 * Stage A (this): the draw itself is the engine's (sink_end). Stage B: the native executor with built-once
 * objects (rsx_draw_engine.c, rsx_pcr_native.inc) takes the draws it can.
 */
#include "rsx_georeg.h"
#include "rsx_dispatch.h"
#include "../../include/ps3emu/ps3_pcr.h"
#include "../../include/ps3emu/log_first.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (m4) PS3_PC_GPUSKIN: the skin block of the draw being run (rsx_draw_engine.c reads it), set by PCR_OP_SKIN */
const pcr_skin* g_pcr_skin;
u32 g_pcr_skin_key;
/* the skinned draw's palette and vertex rows (a skin block's, or (m4c) PCR_OP_MESH's palette words and the owned
 * mesh's rows); g_pcr_mesh_idx: the owned mesh's indexes (big-endian u16) the draw reads instead of the guest's index
 * array; g_pcr_skin_static: the rows never change (the backend uploads them once) */
const float* g_pcr_skin_pal;
const float* g_pcr_skin_vtx;
const u8* g_pcr_mesh_idx;
u32 g_pcr_mesh_nidx;
int g_pcr_skin_static;
static pcr_skin s_mesh_sk;   /* an owned mesh seen as a skin block: what the draw engine checks (numv, npal, pad) */

rsx_dispatch* rsx_draw_engine_dsp(void);
int rsx_draw_engine_ready(void);
/* rsx_draw_engine.c: a native draw (stage B; 0 = not taken: the engine's sinks draw it) and the end of a list */
int rsx_pcr_native_draw(rsx_dispatch* e, u32 ix_off, u32 ix_fmt, u32 nidx);
void rsx_pcr_list_done(rsx_dispatch* e, u32 ndraws);
void rsx_pcr_native_list_begin(void);
void rsx_pcr_native_capture(u32 ix_off, u32 ix_fmt, u32 nidx);
int rsx_pcr_native_skin_draw(u32 nidx);        /* (small spoons 2) PS3_PC_NP_SKIN */
void rsx_pcr_native_skin_capture(u32 nidx);
void rsx_pcr_native_report(u32 frame);
void rsx_pcr_prep_note(const u32* ops, u32 nwords);   /* (prep-ahead) rsx_pcr_prep.inc: the list's draws to the prep thread */
void rsx_pcr_prep_counts(double* out, double frames);

int rsx_pcr_lists_on(void) { return (rsx_pcr_mask() & 4) != 0; }
/* GitHub #157 / #162: the GPU vertex conversion (bit 32) really works on this device: the Vulkan backend sets this
 * once it knows (dynamic vertex input loaded, every guest format read, no PS3_PC_RAW_FORMATS test mask). GPU
 * skinning's default (edge_gskin_default) needs it: its owned meshes are skinned only by the raw draws' twins, and
 * without them (PS3_PC_RENDER=12, Intel's default, a device without VK_EXT_vertex_input_dynamic_state) ~300 draws a
 * frame went out unskinned (spiked geometry). 0 until set, so an unknown backend keeps the job's own skinning. */
int g_pcr_raw_ready;
int rsx_pcr_raw_on(void) { return (rsx_pcr_mask() & 32) && __atomic_load_n(&g_pcr_raw_ready, __ATOMIC_ACQUIRE) > 0; }

/* ---- storage: one slot per id (mod LS_N); the draw thread takes a list once ------------------------------------ */
typedef struct { u32 id, nwords, ndraws, pad; u32 w[]; } pcr_list;
#define LS_N 65536u
static pcr_list* s_ls[LS_N];
static u32 s_next = 1;
static u64 s_st[12];   /* submitted, refused, taken, missing (token without list), stale dropped, draws run, words, native, sinks */

/* (GitHub #171, 2026-12-08) The lists' memory is reused, not malloc'd and freed: 300-950 lists a frame (~8 KB each, up to
 * MBs at the top of a tower) went through the process heap from the job workers, the draw thread and the main thread
 * at once, and a free that gave pages back to Windows (NtFreeVirtualMemory) held the heap's lock while the main
 * thread's own malloc waited: 12 of the 54 caught hitches of a player's 2.3 h session (40-60 ms, the tower top) had
 * that wait. Blocks come in power-of-two classes (4 KB .. 4 MB; bigger ones still use malloc), each class keeps up to
 * 16 MB of free blocks (at most POOL_KEEP; ~110 MB at most) behind its own tiny lock. The same bytes go to the same draws.
 * PS3RECOMP_PCR_LIST_POOL=0: malloc and free per list, as before. pad = the block's class (0 = malloc'd). */
#define POOL_MIN 12u
#define POOL_MAX 22u
#define POOL_KEEP 256u
static struct { volatile long lock; u32 n; void* b[POOL_KEEP]; } s_pool[POOL_MAX + 1u];
static int s_pool_on = -1;
static void pool_lock(volatile long* l)
{
    while (__atomic_exchange_n(l, 1L, __ATOMIC_ACQUIRE)) while (__atomic_load_n(l, __ATOMIC_RELAXED)) __builtin_ia32_pause();
}
/* Filled once, the first time lists are on: the classes a frame's ~1000 lists use (4-64 KB) start with their blocks
 * ready, so even the first busy view never asks the heap (~20 MB). */
static void pool_fill(void)
{
    static const u16 n[POOL_MAX + 1u] = { [12] = 256, [13] = 256, [14] = 192, [15] = 96, [16] = 48, [17] = 16, [18] = 8 };
    for (u32 c = POOL_MIN; c <= POOL_MAX; c++)
        for (u32 i = 0; i < n[c] && s_pool[c].n < POOL_KEEP; i++) {
            void* b = malloc((size_t)1 << c);
            if (!b) return;
            s_pool[c].b[s_pool[c].n++] = b;
        }
}
static pcr_list* pool_get(size_t bytes, u32* cls)
{
    if (__builtin_expect(s_pool_on < 0, 0)) {
        static volatile long once;
        pool_lock(&once);   /* (several workers may submit the first lists at once) */
        if (s_pool_on < 0) {
            const char* v = getenv("PS3RECOMP_PCR_LIST_POOL");
            const int on = !(v && *v == '0');
            if (on) pool_fill();
            __atomic_store_n(&s_pool_on, on, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&once, 0L, __ATOMIC_RELEASE);
    }
    u32 c = POOL_MIN;
    while (c <= POOL_MAX && ((size_t)1 << c) < bytes) c++;
    if (!s_pool_on || c > POOL_MAX) { *cls = 0; return (pcr_list*)malloc(bytes); }
    *cls = c;
    void* b = NULL;
    pool_lock(&s_pool[c].lock);
    if (s_pool[c].n) b = s_pool[c].b[--s_pool[c].n];
    __atomic_store_n(&s_pool[c].lock, 0L, __ATOMIC_RELEASE);
    return (pcr_list*)(b ? b : malloc((size_t)1 << c));
}
static void pool_put(pcr_list* l)
{
    const u32 c = l->pad;
    if (c < POOL_MIN || c > POOL_MAX) { free(l); return; }
    u32 keep = (u32)(((size_t)16 << 20) >> c) | 1u;   /* up to 16 MB kept per class (~110 MB at most: RAM is plentiful) */
    if (keep > POOL_KEEP) keep = POOL_KEEP;
    pool_lock(&s_pool[c].lock);
    if (s_pool[c].n < keep) { s_pool[c].b[s_pool[c].n++] = l; l = NULL; }
    __atomic_store_n(&s_pool[c].lock, 0L, __ATOMIC_RELEASE);
    if (l) free(l);
}

uint32_t rsx_pcr_list_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws)
{
    if (!rsx_pcr_lists_on() || !ops || !nwords || nwords > (1u << 22)) { __atomic_fetch_add(&s_st[1], 1, __ATOMIC_RELAXED); return 0; }
    u32 cls;
    pcr_list* l = pool_get(sizeof(pcr_list) + (size_t)nwords * 4u, &cls);
    if (!l) { __atomic_fetch_add(&s_st[1], 1, __ATOMIC_RELAXED); return 0; }
    u32 id = __atomic_fetch_add(&s_next, 1u, __ATOMIC_RELAXED);
    if (!id) id = __atomic_fetch_add(&s_next, 1u, __ATOMIC_RELAXED);
    l->id = id; l->nwords = nwords; l->ndraws = ndraws; l->pad = cls;
    memcpy(l->w, ops, (size_t)nwords * 4u);
    pcr_list* old = __atomic_exchange_n(&s_ls[id & (LS_N - 1u)], l, __ATOMIC_ACQ_REL);
    if (old) { pool_put(old); __atomic_fetch_add(&s_st[4], 1, __ATOMIC_RELAXED); }   /* never run: its block was not executed */
    __atomic_fetch_add(&s_st[0], 1, __ATOMIC_RELAXED);
    rsx_pcr_prep_note(ops, nwords);   /* (prep-ahead) PS3_PC_PREP_AHEAD: index lists made before the draw thread runs it */
    return id;
}

static pcr_list* pcr_take(u32 id)
{
    pcr_list* l = __atomic_exchange_n(&s_ls[id & (LS_N - 1u)], (pcr_list*)NULL, __ATOMIC_ACQ_REL);
    if (l && l->id != id) {   /* a newer list took the slot: this token's is gone */
        pcr_list* back = __atomic_exchange_n(&s_ls[id & (LS_N - 1u)], l, __ATOMIC_ACQ_REL);
        if (back) pool_put(back);
        return NULL;
    }
    return l;
}

/* The draw: the engine's BEGIN / DRAW_INDEX_ARRAY / END, through its dispatcher (batches of 256 as the job
 * writes them), unless the native executor took it. */
extern int g_np_stats; extern u64 g_nst[12];
/* (race hunt, 2026-11-28) PS3_PC_LISTDRAW_LOG=1: list draws keyed by (vertex program start 0x1EA0, index count,
 * vertex format of slot 0); every 150 frames the keys that drew in the previous window and not in this one (and
 * the reverse) are printed with their counts ([pcr-ld] lines): what stops being drawn when Cole's body vanishes. */
static int s_ld = -1;
#define LD_N 8192u
static struct { u32 key, cur, prev, ix; } s_ldt[LD_N];
static void ld_note(rsx_dispatch* e, u32 ix_off, u32 nidx)
{
    const u32 key = (e->regs[0x1EA0u >> 2] << 20) ^ (nidx << 4) ^ (e->regs[0x1740u >> 2] & 0xFFFFu) * 2654435761u;
    u32 i = (key * 2654435761u) >> 19 & (LD_N - 1u);
    for (u32 p = 0; p < 16u; p++, i = (i + 1u) & (LD_N - 1u)) {
        if (s_ldt[i].key == key && (s_ldt[i].cur || s_ldt[i].prev)) { s_ldt[i].cur++; return; }
        if (!s_ldt[i].cur && !s_ldt[i].prev) { s_ldt[i].key = key; s_ldt[i].cur = 1; s_ldt[i].ix = ix_off; return; }
    }
}
void rsx_pcr_ld_window(u32 frame)
{
    if (s_ld < 0) { const char* v = getenv("PS3_PC_LISTDRAW_LOG"); s_ld = v && *v == '1'; }
    if (s_ld <= 0 || frame % 150u) return;
    int gone = 0, came = 0; u64 tot = 0;
    for (u32 i = 0; i < LD_N; i++) {
        tot += s_ldt[i].cur;
        if (s_ldt[i].prev >= 20u && !s_ldt[i].cur && gone < 24) {
            fprintf(stderr, "[pcr-ld] frame %u: GONE key %08X (vp %u, nidx %u, ix 0x%08X) drew %u in the last window\n",
                    frame, s_ldt[i].key, s_ldt[i].key >> 20, (s_ldt[i].key >> 4) & 0xFFFFu, s_ldt[i].ix, s_ldt[i].prev);
            gone++;
        }
        if (!s_ldt[i].prev && s_ldt[i].cur >= 20u && came < 8 && frame > 300u) came++;
        s_ldt[i].prev = s_ldt[i].cur; s_ldt[i].cur = 0;
    }
    fprintf(stderr, "[pcr-ld] frame %u: %llu list draws in 150 frames, %d keys gone, %d new\n", frame, (unsigned long long)tot, gone, came);
}
static void pcr_draw(rsx_dispatch* e, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    if (__builtin_expect(s_ld > 0, 0)) ld_note(e, ix_off, nidx);
    /* (m4) a GPU-skinned draw goes the engine's way (its pipeline is the skinning twin) and leaves no object */
    if (!g_pcr_skin && rsx_pcr_native_draw(e, ix_off, ix_fmt, nidx)) { s_st[7]++; return; }
    if (g_pcr_skin_static && g_pcr_mesh_idx && rsx_pcr_native_skin_draw(nidx)) { s_st[7]++; s_st[11]++; return; }   /* (small spoons 2) */
    const u64 t0 = g_np_stats > 0 ? __builtin_ia32_rdtsc() : 0;
    rsx_dispatch_method(e, 0x181Cu, ix_off);
    rsx_dispatch_method(e, 0x1820u, ix_fmt);
    rsx_dispatch_method(e, 0x1808u, 5u);                       /* BEGIN_END TRIANGLES */
    const u32 full = nidx >> 8;
    for (u32 i = 0; i < full; i++) rsx_dispatch_method(e, 0x1824u, 0xFF000000u + 256u * i);
    if (nidx & 255u) rsx_dispatch_method(e, 0x1824u, (((nidx & 255u) - 1u) << 24) | ((256u * full) & 0x00FFFF00u));
    rsx_dispatch_method(e, 0x1808u, 0u);                       /* END */
    s_st[8]++;
    if (!g_pcr_skin) rsx_pcr_native_capture(ix_off, ix_fmt, nidx);   /* its finished state: objects for the next draws */
    else if (g_pcr_skin_static && g_pcr_mesh_idx) rsx_pcr_native_skin_capture(nidx);   /* (small spoons 2) an owned mesh */
    if (t0) g_nst[9] += __builtin_ia32_rdtsc() - t0;
}

/* A plain register write as the dispatcher's generic path makes it (the texture / misc generations, the store,
 * the dirty block), inline: one store instead of a dispatcher call per word (~258k words a frame at m08 went
 * through rsx_dispatch_method on the draw thread, the thread that limits the frame). The methods the dispatcher
 * acts on (upload windows, BEGIN_END, batches, inline arrays, clears, past the class) still go through it. */
static inline void pcr_dirty(rsx_dispatch* e, u32 blk)
{
    u64* d = e->dirty;
    if (!d) return;
    d[blk >> 6] |= 1ull << (blk & 63u);
    d[RSX_DSP_DIRTY_WORDS] |= 1ull << (blk >> 6);
}
/* (pcr, 2026-11-28) PS3_PC_NPK (default 1): the material key's register part kept as it changes. The native
 * executor's material key covers the texture units (0x1A00..0x1BFC, 0x1840..0x187C, 0x0900..0x097C,
 * 0x0380..0x038C) and the render state a job writes (0x0330..0x033C, 0x0350..0x035C, 0x0A68..0x0A7C): it hashed
 * those ~180 registers on every draw of a list (~7,200 a frame). Here the key is a sum over the registers of a
 * strong per-(register, value) hash: set in full once per list (rsx_pcr_npk_reset), then each list write of one of
 * them swaps that register's term (two hashes) -- the same set of values, the same key, at no per-draw cost. */
int g_npk_on = -1;
extern int g_rsx_dbounds_native;   /* (M3) rsx_draw_engine.c: the backend draws depth bounds itself */
u64 g_npk_h;
static u8 s_npk_bits[2048u / 8u];
static inline u64 npk_term(u32 idx, u32 v)
{
    u64 x = ((u64)idx << 32 | v) ^ 0x9E3779B97F4A7C15ull;
    x ^= x >> 33; x *= 0xFF51AFD7ED558CCDull; x ^= x >> 33; x *= 0xC4CEB9FE1A85EC53ull; x ^= x >> 33;
    return x;
}
static void npk_range(u32 m0, u32 m1) { for (u32 m = m0; m <= m1; m += 4u) s_npk_bits[(m >> 2) >> 3] |= (u8)(1u << ((m >> 2) & 7u)); }
static inline int npk_has(u32 idx) { return idx < 2048u && (s_npk_bits[idx >> 3] >> (idx & 7u) & 1u); }
/* (small spoons 5) the key registers as a list, with the values and terms of the last reset: a reset compares ~190
 * words and hashes only the registers that changed since (it walked all 2048 bits and hashed ~190 terms: 4.8% of
 * rsx_exec in flight). The same sum of the same terms, so the same key. */
static u16 s_npk_idx[2048];
static u32 s_npk_n, s_npk_val[2048];
static u64 s_npk_term[2048], s_npk_sum;
static int s_npk_primed;
u64 rsx_pcr_npk_full(const u32* R)   /* the key part from scratch (PS3_PC_NPK=2 checks every draw with it) */
{
    u64 h = 0;
    for (u32 i = 0; i < s_npk_n; i++) h += npk_term(s_npk_idx[i], R[s_npk_idx[i]]);
    return h;
}
void rsx_pcr_npk_reset(const u32* R)
{
    if (g_npk_on < 0) {
        const char* e = getenv("PS3_PC_NPK"); g_npk_on = (e && *e) ? atoi(e) : 1;
        npk_range(0x1A00, 0x1BFC); npk_range(0x1840, 0x187C); npk_range(0x0900, 0x097C);
        if (g_rsx_dbounds_native) { npk_range(0x0380, 0x0380); npk_range(0x038C, 0x038C); }   /* (M3) the bounds: per draw */
        else npk_range(0x0380, 0x038C);
        npk_range(0x0330, 0x034C); npk_range(0x0350, 0x0364);   /* (M3) + front zfail/zpass, two-sided, back mask / zfail / zpass: light-volume lists write them */ npk_range(0x0A68, 0x0A7C);
        for (u32 i = 0; i < 2048u; i++) if (npk_has(i)) s_npk_idx[s_npk_n++] = (u16)i;
        fprintf(stderr, "[pcr-native] material key kept as registers change (PS3_PC_NPK): %s, %u registers\n", g_npk_on ? "on" : "off (hashed per draw)",
                (unsigned)s_npk_n);
    }
    if (!g_npk_on) return;
    if (!s_npk_primed) {
        s_npk_primed = 1; s_npk_sum = 0;
        for (u32 i = 0; i < s_npk_n; i++) {
            const u32 x = s_npk_idx[i];
            s_npk_val[i] = R[x]; s_npk_term[i] = npk_term(x, R[x]); s_npk_sum += s_npk_term[i];
        }
    } else {
        for (u32 i = 0; i < s_npk_n; i++) {
            const u32 x = s_npk_idx[i], v = R[x];
            if (__builtin_expect(v != s_npk_val[i], 0)) {
                const u64 t = npk_term(x, v);
                s_npk_sum += t - s_npk_term[i]; s_npk_term[i] = t; s_npk_val[i] = v;
            }
        }
    }
    g_npk_h = s_npk_sum;
}
static inline void pcr_reg(rsx_dispatch* e, u32 m, u32 v)
{
    if (m >= 0x1FFCu || (m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) || m == 0x1808u || m == 0x1814u ||
        m == 0x1818u || m == 0x1824u || m == 0x1D94u || (m & 3u)) { rsx_dispatch_method(e, m, v); return; }
    const u32 idx = m >> 2;
    u32* r = &e->regs[idx];
    if (*r == v) return;
    if (g_npk_on > 0 && npk_has(idx)) g_npk_h += npk_term(idx, v) - npk_term(idx, *r);
    if ((idx - (0x1840u >> 2)) < 16u || (idx - (0x1A00u >> 2)) < 128u) ++*(e->tgen ? e->tgen : &g_rsx_dsp_tex_gen);
    else if ((idx - (0x0900u >> 2)) < 32u || idx == (0x1478u >> 2)) ++*(e->mgen ? e->mgen : &g_rsx_dsp_misc_gen);
    *r = v;
    pcr_dirty(e, idx >> 4);
}
static inline void pcr_const(rsx_dispatch* e, u32 slot, const u32* w, u32 nvec)
{
    for (u32 v = 0; v < nvec; v++, w += 4) {
        const u32 s = slot + v;
        if (s >= RSX_DSP_NUM_CONSTANTS) return;
        u32* c = e->constants[s];
        if (c[0] != w[0] || c[1] != w[1] || c[2] != w[2] || c[3] != w[3]) {
            c[0] = w[0]; c[1] = w[1]; c[2] = w[2]; c[3] = w[3];
            e->const_gen++;
            pcr_dirty(e, RSX_DSP_BLK_CONST0 + s / 4u);
        }
    }
    e->regs[0x1EFCu >> 2] = slot;                              /* the load id, as the burst leaves it */
}

static u32 s_epoch;
void rsx_pcr_exec_list(rsx_dispatch* e, u32 id)
{
    if (!e || !rsx_draw_engine_ready()) return;
    pcr_list* l = pcr_take(id);
    if (!l) {
        s_st[3]++;
        static int n;
        if (PS3_LOG_FIRST(n, 16))
            fprintf(stderr, "[pcr-native] token for list %u has no list (lost: its draws are not drawn)\n", id);
        return;
    }
    s_st[2]++;
    rsx_pcr_native_list_begin();
    extern int g_pcr_in_list; g_pcr_in_list = 1;   /* (pcr) PS3_PC_RING_STATS: these draws are the list's */
    /* generations of the draw thread's own (high bit): never equal to a value the walker's instance hands over
     * later, so no cache keyed on them can take this list's state for a later one */
    ++s_epoch;
    e->const_gen = 0x80000000u | ((s_epoch & 0x7FFu) << 20);
    extern u32 g_rsx_dsp_tex_gen, g_rsx_dsp_misc_gen;
    g_rsx_dsp_tex_gen = 0x80000000u | ((s_epoch & 0x7FFu) << 20);
    g_rsx_dsp_misc_gen = 0x80000000u | ((s_epoch & 0x7FFu) << 20);
    rsx_pcr_npk_reset(e->regs);   /* the material key's register part, in full once per list */
    const u32* w = l->w;
    const u32* end = w + l->nwords;
    u32 draws = 0;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, n = h & 0xFFFFFFu;
        if (w + n > end) break;
        const u64 to = g_np_stats > 0 ? __builtin_ia32_rdtsc() : 0;
        if (op == PCR_OP_REGS) {
            const u32 k = n ? w[0] : 0;
            for (u32 i = 0; i < k && 2u + 2u * i < n; i++) pcr_reg(e, w[1 + 2 * i], w[2 + 2 * i]);
        } else if (op == PCR_OP_CONST) {
            if (n >= 2 && 2u + 4u * w[1] <= n) pcr_const(e, w[0], w + 2, w[1]);
        } else if (op == PCR_OP_DRAW) {
            if (n >= 3) { pcr_draw(e, w[0], w[1], w[2]); draws++; }
            if (g_pcr_mesh_idx) s_st[9]++;
            g_pcr_skin = NULL; g_pcr_skin_key = 0; g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0;
        } else if (op == PCR_OP_SKIN) {   /* (m4) PS3_PC_GPUSKIN: the next draw's skin block, if it is still that block */
            const pcr_skin* sk = n >= 4 ? (const pcr_skin*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
            g_pcr_skin = (sk && __atomic_load_n(&sk->magic, __ATOMIC_ACQUIRE) == PCR_SKIN_MAGIC && sk->seq == w[2]) ? sk : NULL;
            g_pcr_skin_key = g_pcr_skin ? w[3] : 0;
            g_pcr_skin_pal = g_pcr_skin ? (const float*)((const u8*)sk + sk->pal_off) : NULL;
            g_pcr_skin_vtx = g_pcr_skin ? (const float*)((const u8*)sk + sk->vtx_off) : NULL;
            g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0;
        } else if (op == PCR_OP_MESH) {   /* (m4c) PS3_PC_GPUSKIN=4: the next draw is an owned mesh with this palette */
            const pcr_mesh* m = n >= 4 ? (const pcr_mesh*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
            if (m && m->magic == PCR_MESH_MAGIC && m->idx && m->vtx && w[3] && 4u + 12u * w[3] <= n) {
                s_mesh_sk.magic = PCR_SKIN_MAGIC; s_mesh_sk.numv = m->numv; s_mesh_sk.npal = w[3]; s_mesh_sk.key = m->key;
                s_mesh_sk.pad = 1u;   /* no CPU-skinned vertices exist: not skinned on the GPU = skinned on the CPU or lost */
                g_pcr_skin = &s_mesh_sk; g_pcr_skin_key = w[2];
                g_pcr_skin_pal = (const float*)(w + 4); g_pcr_skin_vtx = m->vtx;
                g_pcr_mesh_idx = m->idx; g_pcr_mesh_nidx = m->nidx; g_pcr_skin_static = 1;
            } else {
                g_pcr_skin = NULL; g_pcr_skin_key = 0; g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0;
                s_st[10]++;
            }
        } else if (op == PCR_OP_END) break;
        if (to && op != PCR_OP_DRAW) g_nst[8] += __builtin_ia32_rdtsc() - to;   /* PS3_PC_NATIVE_STATS: the list's state */
        w += n;
        s_st[6] += 1u + n;
    }
    s_st[5] += draws;
    rsx_pcr_list_done(e, draws);
    g_pcr_in_list = 0;
    pool_put(l);
}

/* The walker without the split: the engine's instance is the walker's own. */
void rsx_pcr_exec_list_here(u32 id) { rsx_pcr_exec_list(rsx_draw_engine_dsp(), id); }

/* The [pcr-native] line (rsx_draw_engine.c, every 600 frames). */
void rsx_pcr_lists_report(u32 frame)
{
    rsx_pcr_ld_window(frame);
    if (!rsx_pcr_lists_on() || frame % 600u) return;
    static u64 p[12];
    u64 c[12];
    for (int i = 0; i < 12; i++) c[i] = __atomic_load_n(&s_st[i], __ATOMIC_RELAXED);
    const double f = 600.0;
    double pp[11]; rsx_pcr_prep_counts(pp, f);   /* (prep-ahead) */
    fprintf(stderr, "[pcr-native] 600 frames (frame %u), per frame: lists submitted %.1f (refused %.1f), run %.1f, lost %.2f, "
            "never run %.2f | draws %.0f: native executor %.0f, engine sinks %.0f (owned meshes %.1f, refused %.2f) | %.0f op words"
            " | prep-ahead: index lists prepared %.1f, made on the draw thread %.1f, stale %.2f, not usable %.2f; thread made %.1f,"
            " dropped %.2f, refused %.2f (%.0f MB); cache buffers kept past 1 s and drawn again %.1f (%.0f live)\n", frame,
            (double)(c[0] - p[0]) / f, (double)(c[1] - p[1]) / f, (double)(c[2] - p[2]) / f, (double)(c[3] - p[3]) / f,
            (double)(c[4] - p[4]) / f, (double)(c[5] - p[5]) / f, (double)(c[7] - p[7]) / f, (double)(c[8] - p[8]) / f,
            (double)(c[9] - p[9]) / f, (double)(c[10] - p[10]) / f,
            (double)(c[6] - p[6]) / f, pp[0], pp[1], pp[2], pp[3], pp[5], pp[6], pp[7], pp[9], pp[4], pp[10]);
    memcpy(p, c, sizeof p);
    rsx_pcr_native_report(frame);
}
