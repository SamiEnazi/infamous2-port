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
#include "../game/inf2_ab.h"
#include "rsx_dispatch.h"
#include "rsx_split.h"
#include "pc_draws.h"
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
u64 g_pcr_mesh_uid, g_pcr_mesh_guid;   /* (skin-store) that mesh, its content (pcr_mesh); read only with g_pcr_skin_static */
/* (pc/skin) the draw's character poses (PCR_OP_POSE; then g_pcr_skin_pal is NULL: the matrices are in the skinning buffer) */
const pcr_pose* g_pcr_pose;
/* (models) counts the moments when guest mesh bytes were replaced in place (a live mod's switch, ppu_fs_mods_place.h):
 * an owned mesh learned before the last one compares its streams' bytes before it is used again (edge223_lists_native.c) */
volatile u32 g_rsx_pcr_mesh_gen;
const volatile u32* rsx_pcr_mesh_gen_ptr(void) { return &g_rsx_pcr_mesh_gen; }
static pcr_skin s_mesh_sk;   /* an owned mesh seen as a skin block: what the draw engine checks (numv, npal, pad) */

rsx_dispatch* rsx_draw_engine_dsp(void);
int rsx_draw_engine_ready(void);
unsigned long long rsx_eng_ram_bytes(void);   /* rsx_draw_engine.c: the PC's memory (PS3_PC_SIZE_RAM_MB: as if) */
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

/* ---- (skin-store) the producer's mesh memory (ps3_pcr.h) ------------------------------------------------------- */
#ifdef _WIN32
#include <windows.h>
static HANDLE mesh_heap(void)
{
    static HANDLE s_h;
    HANDLE h = __atomic_load_n(&s_h, __ATOMIC_ACQUIRE);
    if (!h) {
        HANDLE n = HeapCreate(0, 4u << 20, 0), z = NULL;
        if (!n) n = GetProcessHeap();
        if (__atomic_compare_exchange_n(&s_h, &z, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) h = n;
        else { if (n != GetProcessHeap()) HeapDestroy(n); h = z; }
    }
    return h;
}
void* rsx_pcr_mesh_alloc(size_t bytes) { return HeapAlloc(mesh_heap(), 0, bytes); }
void rsx_pcr_mesh_free(void* p)
{
    static int s_poison = -1;   /* (skin-store) PS3_PC_GPUSKIN_CHECK: freed memory is overwritten, a late reader shows */
    if (!p) return;
    if (s_poison < 0) { const char* e = getenv("PS3_PC_GPUSKIN_CHECK"); s_poison = e && (*e == '1' || *e == '2'); }
    if (s_poison) { const SIZE_T n = HeapSize(mesh_heap(), 0, p); if (n != (SIZE_T)-1) memset(p, 0xDD, n); }
    HeapFree(mesh_heap(), 0, p);
}
#else
void* rsx_pcr_mesh_alloc(size_t bytes) { return malloc(bytes); }
void rsx_pcr_mesh_free(void* p) { free(p); }
#endif
uint64_t rsx_pcr_mesh_budget(uint64_t old)
{
    const char* e = getenv("PS3_PC_GPUSKIN_MB");
    if (e && atoi(e) > 0) return (uint64_t)atoi(e) << 20;
    if (old) return old;
    u64 b = rsx_eng_ram_bytes() / 32u;
    if (b < 128ull << 20) b = 128ull << 20;
    if (b > 1024ull << 20) b = 1024ull << 20;
    return b;
}

/* ---- storage: one slot per id (mod LS_N); the draw thread takes a list once ------------------------------------ */
typedef struct { u32 id, nwords, ndraws, pad, flags, pad2, pcl, pad3; u32 w[]; } pcr_list;   /* pcl: where in w[] its compiled form is, 0 = none */
                                                                                        /* flags 1: an inline native block (PPU);
                                                                                      * 2: pad2 words of final state after the ops */
#define LS_N 65536u
static pcr_list* s_ls[LS_N];
static u32 s_next = 1;
static u64 s_st[12];   /* submitted, refused, taken, missing (token without list), stale dropped, draws run, words, native, sinks */

/* (skin-store) the engine-sink draws by kind: plain ones the executor declined (its "declined" line says why), skin
 * blocks (PCR_OP_SKIN: an Edge segment job 223 ran itself this frame -- unknown to the mesh store, or its learning: the
 * executor never takes those), owned meshes the executor declined (the [pcr-skin] line says why) */
static u64 s_sink_why[3];
static void sink_why_report(double f)
{
    static u64 q[3];
    fprintf(stderr, "[pcr-native] engine-sink draws per frame: plain, declined %.1f | skin blocks (Edge segments the job ran: not in the mesh store) %.1f"
              " | owned meshes, declined %.1f\n", (double)(s_sink_why[0] - q[0]) / f, (double)(s_sink_why[1] - q[1]) / f, (double)(s_sink_why[2] - q[2]) / f);
    memcpy(q, s_sink_why, sizeof q);
}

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
/* (skin-store) a list that names an owned mesh (Edge's stand-in: registers, PCR_OP_MESH, the draw) holds it until the
 * list ran or was dropped; both end here */
static void list_mesh_release(const pcr_list* l)
{
    const u32 h = l->nwords ? l->w[0] : 0, n = h & 0xFFFFFFu;
    if (h >> 24 != PCR_OP_REGS || (u64)n + 5u > l->nwords || (l->w[1u + n] >> 24 != PCR_OP_MESH && l->w[1u + n] >> 24 != PCR_OP_POSE)) return;
    const u32* w = l->w + n + 2u;
    pcr_mesh* m = (pcr_mesh*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32);
    if (m) __atomic_fetch_sub(&m->refs, 1u, __ATOMIC_ACQ_REL);
}
static void pool_put(pcr_list* l)
{
    list_mesh_release(l);
    const u32 c = l->pad;
    if (c < POOL_MIN || c > POOL_MAX) { free(l); return; }
    u32 keep = (u32)(((size_t)16 << 20) >> c) | 1u;   /* up to 16 MB kept per class (~110 MB at most: RAM is plentiful) */
    if (keep > POOL_KEEP) keep = POOL_KEEP;
    pool_lock(&s_pool[c].lock);
    if (s_pool[c].n < keep) { s_pool[c].b[s_pool[c].n++] = l; l = NULL; }
    __atomic_store_n(&s_pool[c].lock, 0L, __ATOMIC_RELEASE);
    if (l) free(l);
}

void rsx_pcr_prep_draws(const u32 (*loc)[3], u32 n);
static u32 pcl_compile(const u32* ops, u32 nwords, const u32** out);   /* (pc_draws) pc_draws_lists.inc */
static uint32_t pcr_submit_f(const uint32_t* ops, uint32_t nwords, uint32_t ndraws, u32 flags, const uint32_t (*loc)[3],
                             const uint32_t* fin, uint32_t nfin)
{
    if (!rsx_pcr_lists_on() || !ops || !nwords || nwords > (1u << 22) || nfin > PCR_FIN_MAX || (nfin && !fin)) {
        __atomic_fetch_add(&s_st[1], 1, __ATOMIC_RELAXED); return 0;
    }
    u32 cls;
    const u32* cp = NULL;
    const u32 cn = flags & 1u ? 0u : pcl_compile(ops, nwords, &cp), ca = (nwords + nfin + 1u) & ~1u;
    pcr_list* l = pool_get(sizeof(pcr_list) + ((size_t)ca + cn) * 4u, &cls);
    if (!l) { __atomic_fetch_add(&s_st[1], 1, __ATOMIC_RELAXED); return 0; }
    u32 id = __atomic_fetch_add(&s_next, 1u, __ATOMIC_RELAXED);
    if (!id) id = __atomic_fetch_add(&s_next, 1u, __ATOMIC_RELAXED);
    l->id = id; l->nwords = nwords; l->ndraws = ndraws; l->pad = cls; l->flags = flags | (nfin ? 2u : 0u); l->pad2 = nfin;
    l->pcl = cn ? ca : 0u; l->pad3 = 0;
    memcpy(l->w, ops, (size_t)nwords * 4u);
    if (cn) memcpy(l->w + ca, cp, (size_t)cn * 4u);
    if (nfin) memcpy(l->w + nwords, fin, (size_t)nfin * 4u);
    pcr_list* old = __atomic_exchange_n(&s_ls[id & (LS_N - 1u)], l, __ATOMIC_ACQ_REL);
    if (old) { pool_put(old); __atomic_fetch_add(&s_st[4], 1, __ATOMIC_RELAXED); }   /* never run: its block was not executed */
    __atomic_fetch_add(&s_st[0], 1, __ATOMIC_RELAXED);
    if (loc) rsx_pcr_prep_draws(loc, ndraws);
    else rsx_pcr_prep_note(ops, nwords);   /* (prep-ahead) PS3_PC_PREP_AHEAD: index lists made before the draw thread runs it */
    return id;
}
static uint32_t pcr_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws, u32 flags, const uint32_t (*loc)[3])
{
    return pcr_submit_f(ops, nwords, ndraws, flags, loc, NULL, 0u);
}
uint32_t rsx_pcr_list_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws) { return pcr_submit(ops, nwords, ndraws, 0u, NULL); }
uint32_t rsx_pcr_list_submit_prep(const uint32_t* ops, uint32_t nwords, uint32_t ndraws, const uint32_t (*loc)[3]) { return pcr_submit(ops, nwords, ndraws, 0u, loc); }
uint32_t rsx_pcr_list_submit_fin(const uint32_t* ops, uint32_t nwords, uint32_t ndraws, const uint32_t (*loc)[3],
                                 const uint32_t* fin, uint32_t nfin)
{
    return pcr_submit_f(ops, nwords, ndraws, 0u, loc, fin, nfin);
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
extern int g_np_stats; extern u64 g_nst[12], g_nsk[16];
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
/* (native/gfx, 2026-12-09) The list being run is an INLINE NATIVE BLOCK: ops the game's PPU submission recorded straight
 * into the command buffer (engine/libs/game/inf2_gfx.c, PS3_PC_PPU_NATIVE; ps3_pcr.h). Job 204's lists change only what
 * the native executor's objects are keyed by (texture units, stencil, polygon offset, vertex and index arrays,
 * constants); the PPU's objects change anything (blend, depth, programs, viewport, ...). So in a block the executor may
 * take a draw only on what its objects are keyed by, the contract job lists keep: a block starts like a list (its pass
 * looked up from the registers as they are); a change of a register of the material key (texture units, stencil,
 * polygon offset, depth bounds) or the mesh key (vertex array offsets, index array) needs nothing; a change of a
 * register of the PASS key (surface, blend, alpha, depth, colour masks, viewport, programs, cull) makes the next draw
 * look its pass up again (as at a list's start); any other register change, an immediate attribute, and any method
 * the dispatcher acts on (uploads, BEGIN/END, clears) sends the next draw the engine's way, whose capture then
 * re-derives the pass and material from the engine's own state. */
static int s_inl;          /* the list being run is an inline block */
static int s_inl_force;    /* its next draw goes the engine's way */
static int s_inl_pass;     /* a register of the executor's pass key changed: its next draw looks the pass up again */
void rsx_pcr_native_pass_moved(void);    /* rsx_pcr_native.inc */
static u64 s_ist[16];      /* blocks, op words, replayed as PS3 methods (lists off / engine not ready / inside BEGIN), submit refused,
                              draws native, draws by the engine, walker waits for put, sealed blocks met again, draws,
                              (stage B) prepared programs, of them changing the program memory, other draws (PCR_OP_DRAWX),
                              (stage C) immediate-mode draws (PCR_OP_IMM), of them stale / bad records */
extern u32 g_eng_city_due;               /* rsx_draw_engine.c: the city material (+ 1, | pass << 31) of the next draw, 0 none */
void rsx_pcr_native_engine_drew(void);   /* rsx_pcr_native.inc: the backend holds an engine draw's state now */
static void pcr_draw(rsx_dispatch* e, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    if (__builtin_expect(s_ld > 0, 0)) ld_note(e, ix_off, nidx);
    const int force = s_inl && s_inl_force;
    if (s_inl) {
        if (!force && s_inl_pass) rsx_pcr_native_pass_moved();
        s_inl_force = 0; s_inl_pass = 0; s_ist[8]++;
    }
    /* (m4) a GPU-skinned draw goes the engine's way (its pipeline is the skinning twin) and leaves no object */
    if (!force && !g_pcr_skin && rsx_pcr_native_draw(e, ix_off, ix_fmt, nidx)) { s_st[7]++; if (s_inl) s_ist[4]++; return; }
    if (!force && g_pcr_skin_static && g_pcr_mesh_idx && rsx_pcr_native_skin_draw(nidx)) { s_st[7]++; s_st[11]++; return; }   /* (small spoons 2) */
    if (s_inl) s_ist[5]++;
    const u64 t0 = g_np_stats > 0 ? __builtin_ia32_rdtsc() : 0;
    rsx_dispatch_method(e, 0x181Cu, ix_off);
    rsx_dispatch_method(e, 0x1820u, ix_fmt);
    rsx_dispatch_method(e, 0x1808u, 5u);                       /* BEGIN_END TRIANGLES */
    const u32 full = nidx >> 8;
    for (u32 i = 0; i < full; i++) rsx_dispatch_method(e, 0x1824u, 0xFF000000u + 256u * i);
    if (nidx & 255u) rsx_dispatch_method(e, 0x1824u, (((nidx & 255u) - 1u) << 24) | ((256u * full) & 0x00FFFF00u));
    rsx_dispatch_method(e, 0x1808u, 0u);                       /* END */
    s_st[8]++;
    s_sink_why[!g_pcr_skin ? 0 : !g_pcr_skin_static ? 1 : 2]++;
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
        npk_range(0x0328, 0x032C); npk_range(0x1830, 0x1830);   /* stencil test, its write mask, the drawn side: job 204 sets them per lamp, inside a list
                                                                 * (they were the pass key's, which a list looks up once: 2026-12-22) */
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
/* (native/gfx) a register write of an INLINE block (the game's PPU submission): uploads, draw methods, clears and
 * immediate attributes through the dispatcher (the PPU writes methods job lists never do), plain state as pcr_reg
 * stores it; the material key's register part kept, and the executor gate (pcr_draw) set as the register is keyed */
/* the registers the executor's PASS key reads (rsx_pcr_native.inc np_pass_key: each np_regs_hash(m0, m1) range reads
 * m0 .. m1 + 4); a change of one of them makes the next draw look its pass up again, as a list's start does */
static inline int pcr_pass_reg(u32 m)
{
    return (m >= 0x0180u && m <= 0x01C0u) || (m >= 0x0200u && m <= 0x0230u) || (m >= 0x0280u && m <= 0x0290u) ||
           (m >= 0x0300u && m <= 0x032Cu) || (m >= 0x0340u && m <= 0x034Cu) || (m >= 0x0360u && m <= 0x0378u) ||
           (m >= 0x0A00u && m <= 0x0A40u) || (m >= 0x0A6Cu && m <= 0x0A78u) || m == 0x08E4u || m == 0x1EA0u ||
           m == 0x1D60u || m == 0x1FECu || m == 0x1478u || m == 0x1D78u || m == 0x1830u || m == 0x1834u || m == 0x183Cu;
}
/* methods the dispatcher does more with than store (rsx_dispatch.c imm_method: immediate vertex attributes) */
static inline int pcr_imm_reg(u32 m)
{
    return (m >= 0x0A80u && m < 0x0B00u) || (m >= 0x1500u && m < 0x15C0u) || (m >= 0x1880u && m < 0x1A00u) ||
           (m >= 0x1C00u && m < 0x1D00u) || (m >= 0x1E40u && m < 0x1E80u);
}
/* (gfx2, 2026-12-19) PS3_PC_GFX2_NANCHECK=1: an immediate attribute's float word in a list (job 216's light volumes,
 * the PPU's immediate draws) that is NaN / infinity is logged (the first 16). Read once, here and in rsx_pcr_token. */
static int s_fin_nck = -1;
static u64 s_imm_nan;
static inline int nck_on(void)
{
    if (__builtin_expect(s_fin_nck < 0, 0)) { const char* e = getenv("PS3_PC_GFX2_NANCHECK"); s_fin_nck = e && *e == '1'; }
    return s_fin_nck;
}
static void imm_nck(u32 m, u32 v)
{
    const int fl = (m >= 0x1500u && m < 0x15C0u) || (m >= 0x1880u && m < 0x1900u) || (m >= 0x1C00u && m < 0x1D00u) ||
                   (m >= 0x1E40u && m < 0x1E80u);
    if (fl && (v & 0x7F800000u) == 0x7F800000u && s_imm_nan++ < 16u)
        fprintf(stderr, "[nancheck] list immediate attribute method 0x%04X = 0x%08X (NaN / infinity)\n", m, v);
}
static void pcr_reg_inl(rsx_dispatch* e, u32 m, u32 v)
{
    if (m >= 0x1FFCu || (m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) || m == 0x1808u || m == 0x1814u ||
        m == 0x1818u || m == 0x1824u || m == 0x1D94u || (m & 3u)) {
        rsx_dispatch_method(e, m, v);
        s_inl_force = 1; rsx_pcr_native_engine_drew();   /* an upload / draw / clear of the block's own */
        return;
    }
    if (pcr_imm_reg(m)) { if (__builtin_expect(s_fin_nck > 0, 0)) imm_nck(m, v); rsx_dispatch_method(e, m, v); s_inl_force = 1; return; }
    const u32 idx = m >> 2;
    u32* r = &e->regs[idx];
    if (*r == v) return;
    if (npk_has(idx)) { if (g_npk_on > 0) g_npk_h += npk_term(idx, v) - npk_term(idx, *r); }   /* the material key */
    else if ((idx - (0x1680u >> 2)) < 16u || idx == (0x181Cu >> 2) || idx == (0x1820u >> 2)) {}   /* the mesh key */
    else if (pcr_pass_reg(m)) s_inl_pass = 1;
    else s_inl_force = 1;   /* a register no executor object is keyed by: the next draw is the engine's */
    if ((idx - (0x1840u >> 2)) < 16u || (idx - (0x1A00u >> 2)) < 128u) ++*(e->tgen ? e->tgen : &g_rsx_dsp_tex_gen);
    else if ((idx - (0x0900u >> 2)) < 32u || idx == (0x1478u >> 2)) ++*(e->mgen ? e->mgen : &g_rsx_dsp_misc_gen);
    *r = v;
    pcr_dirty(e, idx >> 4);
}
/* (native/gfx stage B) PCR_OP_VPROG: the prepared program a block hands over (ps3_pcr.h pcr_vprog), if it is one */
static inline const pcr_vprog* vprog_at(const u32* w, u32 n)
{
    const pcr_vprog* p = n >= 2u ? (const pcr_vprog*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
    return (p && p->magic == PCR_VPROG_MAGIC && p->ninst && p->ninst <= RSX_DSP_VP_INSTR && p->load < RSX_DSP_VP_INSTR) ? p : NULL;
}
/* The program into instance e (the draw thread's, or the walker's: rsx_split.c). The same record again on the same
 * instance with nothing moving its program memory since (vp_gen) skips the compare. -1 = not a record, 0 = the
 * program memory already held it, 1 = changed. */
static _Thread_local struct { const rsx_dispatch* e; const pcr_vprog* p; u32 gen; } t_vpl;
/* (native/gfx stage C) PCR_OP_IMM: the producer's prepared immediate-mode draw, if it is still that record */
static inline const pcr_imm* imm_at(const u32* w, u32 n)
{
    const pcr_imm* p = n >= 3u ? (const pcr_imm*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
    if (!p || __atomic_load_n(&p->magic, __ATOMIC_ACQUIRE) != PCR_IMM_MAGIC || p->seq != w[2] || p->npairs > (1u << 20)) return NULL;
    return p;
}
const pcr_imm* rsx_pcr_imm_at(const u32* w, u32 n) { return imm_at(w, n); }
int rsx_pcr_vprog_apply(rsx_dispatch* e, const u32* w, u32 n)
{
    const pcr_vprog* p = vprog_at(w, n);
    if (!p) return -1;
    const int same = t_vpl.e == e && t_vpl.p == p && t_vpl.gen == e->vp_gen;
    const int ch = rsx_dispatch_vp_words(e, p->load, PCR_VPROG_WORDS(p), p->ninst, same);
    t_vpl.e = e; t_vpl.p = p; t_vpl.gen = e->vp_gen;
    return ch;
}
static int s_list_imm = -1;
static inline void pcr_reg(rsx_dispatch* e, u32 m, u32 v)
{
    if (s_inl) { pcr_reg_inl(e, m, v); return; }
    if (m >= 0x1FFCu || (m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) || m == 0x1808u || m == 0x1814u ||
        m == 0x1818u || m == 0x1824u || m == 0x1D94u || (m & 3u)) {
        rsx_dispatch_method(e, m, v); g_pcd_higen++;
        if (m == 0x1808u && !v) rsx_pcr_native_engine_drew();   /* (gfx2) an END of the list's own (DRAWX, an immediate
                                                                  * draw): the engine drew, as an inline block's does */
        return;
    }
    /* (gfx2, 2026-12-19) PS3_PC_LIST_IMM (default 1; 0 = stored as before): an immediate vertex attribute word is the
     * dispatcher's (imm_method: the attribute's current value, and inside BEGIN .. END a vertex of the draw), not a
     * register to store: lists now carry immediate-mode draws (job 216's light volumes; PCR_OP_IMM outside inline
     * blocks). Before, a list never held one. */
    if (pcr_imm_reg(m) && s_list_imm) { if (__builtin_expect(s_fin_nck > 0, 0)) imm_nck(m, v); rsx_dispatch_method(e, m, v); return; }
    const u32 idx = m >> 2;
    u32* r = &e->regs[idx];
    if (*r == v) return;
    if (g_npk_on > 0 && npk_has(idx)) g_npk_h += npk_term(idx, v) - npk_term(idx, *r);
    else if (pcr_pass_reg(m) && m != 0x08E4u && m != 0x1D78u) rsx_pcr_native_pass_moved();   /* (2026-12-22) in the middle of a list too: the next draw looks its
                                                                              * pass up again (0x08E4: its place, not its program; 0x1D78: sent per draw) */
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
            e->const_gen++; if (s >= RSX_BE_VSC_HI) g_pcd_higen++;
            pcr_dirty(e, RSX_DSP_BLK_CONST0 + s / 4u);
        }
    }
    e->regs[0x1EFCu >> 2] = slot;                              /* the load id, as the burst leaves it */
}

static u32 s_epoch;
/* (native/gfx stage B) PCR_OP_DRAWX: a draw the executor does not take (another primitive, a first element, no index
 * array): the methods the game's setter wrote (cellGcmSetDrawArrays 0x54A220 / SetDrawIndexArray 0x54A340), through
 * the block's register path (BEGIN / batches: the dispatcher, the engine draws; the block's next draw is the engine's) */
int rsx_draw_engine_fx_begin(u32 handle, u32 span);   /* (pc/fx) rsx_draw_engine.c */
void rsx_draw_engine_fx_end(void);
static void pcr_drawx(rsx_dispatch* e, const u32* w)
{
    const u32 prim = w[0], first = w[1], count = w[2], off = w[3], fmt = w[4];
    if (!count) return;
    const int idx = fmt != ~0u;
    if (s_inl) { s_ist[8]++; s_ist[5]++; s_ist[11]++; }
    if (idx) { pcr_reg(e, 0x181Cu, off); pcr_reg(e, 0x1820u, fmt); }
    else for (int i = 0; i < 3; i++) pcr_reg(e, 0x1714u, 0u);
    pcr_reg(e, 0x1808u, prim);
    const u32 m = idx ? 0x1824u : 0x1814u, full = count >> 8;
    u32 v = first | 0xFF000000u;
    for (u32 i = 0; i < full; i++, v += 0x100u) pcr_reg(e, m, v);
    if (count & 255u) pcr_reg(e, m, (((count & 255u) - 1u) << 24) | (v & 0x00FFFFFFu));
    pcr_reg(e, 0x1808u, 0u);
}

#include "pc_gun_draw.inc"       /* (guns) Cole's gun, drawn as one more piece of his */
/* (first person) his electric shell, a hull around him that is made to be seen from some metres away */
static int s_shell_had;                                  /* once a list */
#include "../game/pc_guns_fx.h"
static void drawn_view(rsx_dispatch* e)                  /* (guns, first person) a piece of Cole, just before it is drawn: the view it gets */
{
    const pcr_pose* const ps = g_pcr_pose; pc_gfx_view v;
    if (!ps || (g_pcr_skin_key >> 4 & 0xFFu) == 0xFFu || (ps->bones != g_pc_gun_bones && !(g_pc_fp_body && pc_fp_mine(ps->cur) == 1))) return;      /* (from his eyes the current needs it without a gun too) */
    const int fine_ = pc_gfx_drawn_of((const uint32_t (*)[4])&e->constants[256], ps->org, &v);
    if (fine_) pc_gfx_drawn_at(&v);
    { static int log = -1; static u32 n, bad; if (log < 0) { const char* q = getenv("PS3_PC_FP_LOG"); log = q && atoi(q) > 1; }
      if (log) { bad += !fine_; if (++n % 600u == 0) { float m[4][4]; memcpy(m, e->constants[256], sizeof m);
          fprintf(stderr, "[first-person] the view of his pieces: %u of 600 not read; key %08X org %.1f %.1f %.1f eye %.1f %.1f %.1f moved %.2f %.2f %.2f | x %.3f %.3f %.3f %.2f y %.3f %.3f %.3f %.2f z %.3f %.3f %.3f %.2f w %.3f %.3f %.3f %.2f\n", bad, g_pcr_skin_key, ps->org[0], ps->org[1], ps->org[2], fine_ ? v.eye[0] : 0, fine_ ? v.eye[1] : 0, fine_ ? v.eye[2] : 0, ps->move[0], ps->move[1], ps->move[2],
              m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3], m[2][0], m[2][1], m[2][2], m[2][3], m[3][0], m[3][1], m[3][2], m[3][3]); bad = 0; } } }
}
static int fp_shell(rsx_dispatch* e)
{
    { const pcr_pose* const p = g_pcr_pose; pc_gfx_view v;
      if ((g_pcr_skin_key >> 4 & 0xFFu) != 0xFFu && pc_gfx_drawn_of((const uint32_t (*)[4])&e->constants[256], p->org, &v)) pc_fp_seen_from(p, v.eye); }
    const u32* r = e->regs; const pcr_pose* ps = g_pcr_pose;
    static int log = -1; if (log < 0) { const char* v = getenv("PS3_PC_FP_LOG"); log = v && atoi(v) > 2; }
    static int shell = -1; if (shell < 0) { const char* v = getenv("PS3_PC_FP_SHELL"); shell = v ? atoi(v) : 0; }
    /* all his pieces once more, blown up, the current cut out by the alpha test; they ask for fewer of a vertex' values than his own pieces do */
    if (shell == 0 && (r[0x0304 >> 2] & 1u) && (g_pcr_skin_key >> 8 & 0xFu) == 0xFu && (g_pcr_skin_key >> 4 & 0xFFu) != 0xFFu && pc_fp_mine(ps->cur) == 1) {
        if (!s_shell_had) { s_shell_had = 1; g_pc_fp_shell++; }
        return 1;
    }
    if (!log || (g_pcr_skin_key >> 4 & 0xFFu) == 0xFFu ) return 0;
    const int whose = pc_fp_mine(ps->cur); if (!whose) return 0;
    if (whose > 1) {                                     /* (for the preview, this PC only: what he carries, as it is modelled) */
        static u32 had[32], k_; int seen_ = 0; for (u32 i = 0; i < k_; i++) seen_ |= had[i] == s_gun_piece->numv + s_gun_piece->nidx;
        const char* v = getenv("PS3_PC_FP_DUMP"); char f_[600];
        if (!seen_ && k_ < 32u && v && (size_t)snprintf(f_, sizeof f_, "%s.piece%u", v, k_) < sizeof f_) {
            had[k_++] = s_gun_piece->numv + s_gun_piece->nidx; FILE* o = fopen(f_, "wb");
            if (o) { const u32 h[4] = { s_gun_piece->numv, s_gun_piece->nidx, (u32)whose, g_pcr_skin_key }; fwrite(h, sizeof h, 1, o); fwrite(s_gun_piece->vtx, 64, h[0], o); fwrite(s_gun_piece->idx, sizeof *s_gun_piece->idx, h[1], o); fclose(o); }
        }
    }
    static struct { u32 fp, blend, f, n; } seen[600]; static u32 count;
    const u32 fp = r[0x08E4 >> 2], blend = (r[0x0310 >> 2] & 1u) | g_pcr_skin_key << 3 ^ r[0x0304 >> 2] << 1 ^ r[0x0318 >> 2] << 4 ^ r[0x0324 >> 2] << 1 ^ r[0x0A6C >> 2] << 8 ^ r[0x183C >> 2] << 20 ^ r[0x1830 >> 2] << 21, f = r[0x0314 >> 2];
    for (u32 k = 0; k < count; k++) if (seen[k].blend == blend && seen[k].f == f && seen[k].n == s_gun_piece->numv) return 0;
    if (count >= 600u) return 0;
    seen[count].fp = fp; seen[count].blend = blend; seen[count].f = f; seen[count++].n = s_gun_piece->numv;
    fprintf(stderr, "[fp-piece] %u of %d: fp %08X vps %u numv %u key %08X blend %u %08X %08X mask %08X ztest %u zwrite %u zfunc %X alpha %u cull %u %X |", count, whose, fp, r[0x1EA0 >> 2], s_gun_piece->numv, g_pcr_skin_key, blend, f, r[0x0318 >> 2], r[0x0324 >> 2], r[0x0A74 >> 2], r[0x0A70 >> 2], r[0x0A6C >> 2], r[0x0304 >> 2], r[0x183C >> 2], r[0x1830 >> 2]);
    for (u32 u = 0; u < 16u; u++) if (r[(0x1A0C + 32 * u) >> 2] >> 31) fprintf(stderr, " %u:%08X/%08X", u, r[(0x1A04 + 32 * u) >> 2], r[(0x1A18 + 32 * u) >> 2]);
    fprintf(stderr, "\n");
    return 0;
}
/* a piece without his pose's name: its matrices tell (pc_fp.c pc_fp_palette) */
static void fp_palette(void)
{
    /* a block's own matrices are always the game's; those that came after it (PCR_OP_SKPAL) may be ours already, and would be moved twice */
    const float* const game = g_pcr_skin_static ? g_pcr_skin_pal : (const float*)((const u8*)g_pcr_skin + g_pcr_skin->pal_off); const int shadow = (g_pcr_skin_key >> 4 & 0xFFu) == 0xFFu;
    if (shadow && game == g_pcr_skin_pal) return;
    const float* const own = pc_fp_palette(game, g_pcr_skin->npal);
    if (shadow) { if (own) g_pcr_skin_pal = game; return; }      /* his shadow has a head */
    { static int log = -1; static u32 n[4]; if (log < 0) { const char* v = getenv("PS3_PC_FP_LOG"); log = v && atoi(v) > 0; }
      if (log) { n[(own ? 2 : 0) + (g_pcr_skin_static ? 1 : 0)]++; if (own && ((n[2] + n[3]) & (n[2] + n[3] - 1u)) == 0) {
          fprintf(stderr, "[first-person] his pieces that came without his pose's name: %u skinned by the job, %u owned meshes, now drawn with ours (others': %u, %u); this one key %08X, %u vertices, %u matrices\n", n[2], n[3], n[0], n[1], g_pcr_skin_key, g_pcr_skin->numv, g_pcr_skin->npal); } } }
    if (own) g_pcr_skin_pal = own;
}
/* his arms while he climbs: before the stone (pc_fp.c pc_fp_over): the draw's depth range, for this piece */
static int fp_over(rsx_dispatch* e, u32 was[2])
{
    const float r = pc_fp_over(g_pcr_pose, s_gun_piece); if (!(r < 1.0f)) return 0;
    float at, by; was[0] = e->regs[0x0A28u >> 2]; was[1] = e->regs[0x0A38u >> 2]; memcpy(&at, &was[0], 4); memcpy(&by, &was[1], 4);
    if (!(at >= 0.0f && at <= 1.0f && by > 0.0f && by <= 1.0f)) { static int said; if (!said++) fprintf(stderr, "[first-person] an odd depth range (%g + %g): his arms stay behind the stone\n", (double)at, (double)by); return 0; }
    at *= r; by *= r; u32 v[2]; memcpy(&v[0], &at, 4); memcpy(&v[1], &by, 4);
    pcr_reg(e, 0x0A28u, v[0]); pcr_reg(e, 0x0A38u, v[1]);
    return 1;
}
#include "pc_draws_lists.inc"   /* (pc_draws) PS3_PC_DRAWS_LISTS: compiled lists */

void rsx_pcr_exec_list(rsx_dispatch* e, u32 id)
{
    if (!e || !rsx_draw_engine_ready()) return;
    const u64 tl = g_np_stats > 0 ? __builtin_ia32_rdtsc() : 0;   /* (skin-store) PS3_PC_NATIVE_STATS: a skinned list whole */
    u64 tp = 0; int skl = 0; s_shell_had = 0;
    pcr_list* l = pcr_take(id);
    if (!l) {
        s_st[3]++;
        static int n;
        if (PS3_LOG_FIRST(n, 16))
            fprintf(stderr, "[pcr-native] token for list %u has no list (lost: its draws are not drawn)\n", id);
        return;
    }
    s_st[2]++;
    s_inl = (l->flags & 1u) != 0; s_inl_force = 0; s_inl_pass = 0;   /* (native/gfx) a block starts as a list does */
    if (__builtin_expect(s_list_imm < 0, 0)) { const char* ev = getenv("PS3_PC_LIST_IMM"); s_list_imm = !(ev && *ev == '0'); (void)nck_on(); }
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
    if (tl) tp = __builtin_ia32_rdtsc();
    if (__builtin_expect(s_pcl < 0, 0)) pcl_init();
    if (l->pcl && s_pcl > 0 && s_ld <= 0) { draws = pcl_run(e, l); w = end; }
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
            if (__builtin_expect(g_pcr_skin_static, 0) && g_pcr_pose) drawn_view(e);
            const int whole = !(__builtin_expect(g_pc_fp_body, 0) && g_pcr_pose && fp_shell(e)); u32 z_was[2]; int over = 0;
            if (__builtin_expect(g_pc_fp_body, 0) && g_pcr_pose && whole && n >= 3) over = fp_over(e, z_was);
            if (__builtin_expect(g_pc_fp_body, 0) && g_pcr_skin && !g_pcr_pose && g_pcr_skin_pal) fp_palette();
            if (n >= 3 && whole) { pcr_draw(e, w[0], w[1], w[2]); draws++; }
            if (over) { pcr_reg(e, 0x0A28u, z_was[0]); pcr_reg(e, 0x0A38u, z_was[1]); }
            g_eng_city_due = 0;
            if (g_pcr_mesh_idx) s_st[9]++;
            if (__builtin_expect(g_pcr_skin_static, 0) && s_gun_piece && n >= 3) { gun_piece_log(e, g_pcr_pose, s_gun_piece, w[2]); gun_draw(e, w[0], w[1], w[2]); }   /* (guns) */
            g_pcr_skin = NULL; g_pcr_skin_key = 0; g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0; g_pcr_pose = NULL;
        } else if (op == PCR_OP_SKIN) {   /* (m4) PS3_PC_GPUSKIN: the next draw's skin block, if it is still that block */
            const pcr_skin* sk = n >= 4 ? (const pcr_skin*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
            g_pcr_skin = (sk && __atomic_load_n(&sk->magic, __ATOMIC_ACQUIRE) == PCR_SKIN_MAGIC && sk->seq == w[2]) ? sk : NULL;
            g_pcr_skin_key = g_pcr_skin ? w[3] : 0;
            g_pcr_skin_pal = g_pcr_skin ? (const float*)((const u8*)sk + sk->pal_off) : NULL;
            g_pcr_skin_vtx = g_pcr_skin ? (const float*)((const u8*)sk + sk->vtx_off) : NULL;
            g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0; g_pcr_pose = NULL;
        } else if (op == PCR_OP_SKPAL) {   /* (pc/skin) that block's palette, blended */
            if (n && g_pcr_skin && !g_pcr_skin_static && w[0] == g_pcr_skin->npal && 1u + 12u * w[0] <= n) g_pcr_skin_pal = (const float*)(w + 1);
        } else if (op == PCR_OP_POSE) {   /* (pc/skin) the next draw is an owned mesh with its character's poses */
            const pcr_pose* ps = (const pcr_pose*)w;
            const pcr_mesh* m = n >= PCR_POSE_WORDS ? (const pcr_mesh*)(uintptr_t)((u64)ps->mesh_lo | (u64)ps->mesh_hi << 32) : NULL;
            if (m && m->magic == PCR_MESH_MAGIC && m->idx && m->vtx && ps->npal && ps->cur) {
                s_mesh_sk.magic = PCR_SKIN_MAGIC; s_mesh_sk.numv = m->numv; s_mesh_sk.npal = ps->npal; s_mesh_sk.key = m->key; s_mesh_sk.pad = 1u;
                g_pcr_skin = &s_mesh_sk; g_pcr_skin_key = ps->key;
                g_pcr_skin_pal = NULL; g_pcr_skin_vtx = m->vtx; g_pcr_pose = ps;
                g_pcr_mesh_idx = m->idx; g_pcr_mesh_nidx = m->nidx; g_pcr_skin_static = 1;
                g_pcr_mesh_uid = m->uid; g_pcr_mesh_guid = m->guid;
                skl = 1; s_gun_piece = m;   /* (guns) */
                if (__builtin_expect(g_pc_fp_body, 0)) { const pcr_pose* mine = pc_fp_pose(ps, ps->key); if (mine) g_pcr_pose = mine; }   /* (first person) */
            } else {
                g_pcr_skin = NULL; g_pcr_skin_key = 0; g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0; g_pcr_pose = NULL;
                s_st[10]++;
            }
        } else if (op == PCR_OP_MESH) {   /* (m4c) PS3_PC_GPUSKIN=4: the next draw is an owned mesh with this palette */
            const pcr_mesh* m = n >= 4 ? (const pcr_mesh*)(uintptr_t)((u64)w[0] | (u64)w[1] << 32) : NULL;
            if (m && m->magic == PCR_MESH_MAGIC && m->idx && m->vtx && w[3] && 4u + 12u * w[3] <= n) {
                s_mesh_sk.magic = PCR_SKIN_MAGIC; s_mesh_sk.numv = m->numv; s_mesh_sk.npal = w[3]; s_mesh_sk.key = m->key;
                s_mesh_sk.pad = 1u;   /* no CPU-skinned vertices exist: not skinned on the GPU = skinned on the CPU or lost */
                g_pcr_skin = &s_mesh_sk; g_pcr_skin_key = w[2];
                g_pcr_skin_pal = (const float*)(w + 4); g_pcr_skin_vtx = m->vtx; g_pcr_pose = NULL;
                g_pcr_mesh_idx = m->idx; g_pcr_mesh_nidx = m->nidx; g_pcr_skin_static = 1;
                skl = 1; s_gun_piece = m;   /* (guns) */
                g_pcr_mesh_uid = m->uid; g_pcr_mesh_guid = m->guid;
            } else {
                g_pcr_skin = NULL; g_pcr_skin_key = 0; g_pcr_mesh_idx = NULL; g_pcr_mesh_nidx = 0; g_pcr_skin_static = 0; g_pcr_pose = NULL;
                s_st[10]++;
            }
        } else if (op == PCR_OP_CITY) {   /* (city) the next draw, once it is sent, tells what its material is */
            if (n >= 2) g_eng_city_due = (w[0] + 1u) | w[1] << 31;
        } else if (op == PCR_OP_VPROG) {   /* (native/gfx stage B) a prepared program; changed: the next draw's pass looked up again */
            const int r = rsx_pcr_vprog_apply(e, w, n);
            if (s_inl) { s_ist[9]++; if (r > 0) { s_ist[10]++; s_inl_pass = 1; } else if (r < 0) s_inl_force = 1; }
        } else if (op == PCR_OP_DRAWX) {
            if (n >= 5) pcr_drawx(e, w);
        } else if (op == PCR_OP_FX) {   /* (pc/fx) a particle emitter: a quad's way through the engine, the GPU's own vertices */
            static const u32 quad[5] = { 8u, 0u, 4u, 0u, ~0u };
            if (n >= 2 && rsx_draw_engine_fx_begin(w[0], w[1])) { pcr_drawx(e, quad); rsx_draw_engine_fx_end(); }
        } else if (op == PCR_OP_IMM) {   /* (native/gfx stage C) a whole immediate draw: its words through the block's path */
            const pcr_imm* p = imm_at(w, n);
            if (s_inl) { s_ist[12]++; if (!p) s_ist[13]++; else { s_ist[8]++; s_ist[5]++; } }
            if (p) { const u32* pp = PCR_IMM_PAIRS(p); for (u32 i = 0; i < p->npairs; i++) pcr_reg(e, pp[2 * i], pp[2 * i + 1]); }
        } else if (op == PCR_OP_END) break;
        if (to && op != PCR_OP_DRAW) g_nst[8] += __builtin_ia32_rdtsc() - to;   /* PS3_PC_NATIVE_STATS: the list's state */
        w += n;
        s_st[6] += 1u + n;
    }
    s_st[5] += draws;
    rsx_pcr_list_done(e, draws);
    g_pcr_in_list = 0;
    s_inl = 0; s_inl_force = 0; s_inl_pass = 0;
    pool_put(l);
    if (tl && skl) { g_nsk[10] += __builtin_ia32_rdtsc() - tl; g_nsk[11]++; g_nsk[12] += tp - tl; }
}

/* ---- (native/gfx) inline native blocks: the walker met one (cellGcmSys.c) ------------------------------------------ */
/* A block the native path cannot take now is replayed as the PS3 methods its ops stand for, through the walker's usual
 * route: the same register writes, constant uploads and draws its words would have been. */
void rsx_draw_engine_method(u32 method, u32 arg);
void rsx_pcr_exec_list_here(u32 id);
static void inl_method(int split, u32 m, u32 v) { if (split) rsx_split_method(m, v); else rsx_draw_engine_method(m, v); }
static void inl_replay(const u32* w, u32 n, int split)
{
    const u32* end = w + n;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, k = h & 0xFFFFFFu;
        if (w + k > end) break;
        if (op == PCR_OP_REGS) {
            const u32 c = k ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < k; i++) inl_method(split, w[1 + 2 * i], w[2 + 2 * i]);
        } else if (op == PCR_OP_CONST) {
            if (k >= 2u && 2u + 4u * w[1] <= k) {
                const u32 nw = 4u * w[1];
                for (u32 i = 0; i < nw; i++) {
                    if (!(i & 31u)) inl_method(split, 0x1EFCu, w[0] + i / 4u);
                    inl_method(split, 0x1F00u + 4u * (i & 31u), w[2 + i]);
                }
                inl_method(split, 0x1EFCu, w[0]);
            }
        } else if (op == PCR_OP_DRAW) {
            if (k >= 3u) {
                const u32 nidx = w[2];
                inl_method(split, 0x181Cu, w[0]); inl_method(split, 0x1820u, w[1]); inl_method(split, 0x1808u, 5u);
                const u32 full = nidx >> 8;
                for (u32 i = 0; i < full; i++) inl_method(split, 0x1824u, 0xFF000000u + 256u * i);
                if (nidx & 255u) inl_method(split, 0x1824u, (((nidx & 255u) - 1u) << 24) | ((256u * full) & 0x00FFFFFFu));
                inl_method(split, 0x1808u, 0u);
            }
        } else if (op == PCR_OP_VPROG) {
            const pcr_vprog* p = vprog_at(w, k);
            if (p) {
                const u32* pw = PCR_VPROG_WORDS(p);
                inl_method(split, 0x1E9Cu, p->load);
                for (u32 i = 0; i < 4u * p->ninst; i++) inl_method(split, 0x0B80u + 4u * (i & 31u), pw[i]);
            }
        } else if (op == PCR_OP_IMM) {
            const pcr_imm* p = imm_at(w, k);
            if (p) { const u32* pp = PCR_IMM_PAIRS(p); for (u32 i = 0; i < p->npairs; i++) inl_method(split, pp[2 * i], pp[2 * i + 1]); }
        } else if (op == PCR_OP_DRAWX) {
            if (k >= 5u && w[2]) {
                const u32 count = w[2], full = count >> 8, idx = w[4] != ~0u, m = idx ? 0x1824u : 0x1814u;
                if (idx) { inl_method(split, 0x181Cu, w[3]); inl_method(split, 0x1820u, w[4]); }
                else for (int i = 0; i < 3; i++) inl_method(split, 0x1714u, 0u);
                inl_method(split, 0x1808u, w[0]);
                u32 v = w[1] | 0xFF000000u;
                for (u32 i = 0; i < full; i++, v += 0x100u) inl_method(split, m, v);
                if (count & 255u) inl_method(split, m, (((count & 255u) - 1u) << 24) | (v & 0x00FFFFFFu));
                inl_method(split, 0x1808u, 0u);
            }
        } else if (op == PCR_OP_END) break;
        w += k;
    }
}
/* (native/gfx, 2026-12-09 fix) PS3_PC_PPU_LISTS (default 0): how an op block is executed.
 * 0 = by the walker, on its own instance (the split's A; the engine's without the split), as the words it replaces would
 *     be: plain registers stored (compare, store, generation, dirty block -- what the dispatcher's plain path does,
 *     without the header decode and the per-word call), constants compared and stored, a prepared program by pointer
 *     (one compare, no 4 x n upload-window words), and the draws through the dispatcher's BEGIN / DRAW_INDEX_ARRAY / END
 *     -- so the draw thread gets the same state blocks and draw events it gets from PS3 words, and nothing more: no list
 *     start, no pass lookup, no op words applied on the draw thread (measured on native/all: a list per block cost the
 *     flight ~10%, 238 -> 1,168 lists a frame).
 * 1 = the 2026-12-09 stage A path: each block a native list run on the draw thread (rsx_pcr_exec_list). */
static int s_ppu_lists = -1;
static inline void pcr_reg_w(rsx_dispatch* e, u32 m, u32 v)
{
    if (m >= 0x1FFCu || (m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) || m == 0x1808u || m == 0x1814u ||
        m == 0x1818u || m == 0x1824u || m == 0x1D94u || (m & 3u) || pcr_imm_reg(m)) { rsx_dispatch_method(e, m, v); return; }
    const u32 idx = m >> 2;
    u32* r = &e->regs[idx];
    if (*r == v) return;
    if ((idx - (0x1840u >> 2)) < 16u || (idx - (0x1A00u >> 2)) < 128u) ++*(e->tgen ? e->tgen : &g_rsx_dsp_tex_gen);
    else if ((idx - (0x0900u >> 2)) < 32u || idx == (0x1478u >> 2)) ++*(e->mgen ? e->mgen : &g_rsx_dsp_misc_gen);
    *r = v;
    pcr_dirty(e, idx >> 4);
}
static void pcr_ops_walk(rsx_dispatch* e, const u32* w, u32 n)
{
    const u32* end = w + n;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, k = h & 0xFFFFFFu;
        if (w + k > end) break;
        if (op == PCR_OP_REGS) {
            const u32 c = k ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < k; i++) pcr_reg_w(e, w[1 + 2 * i], w[2 + 2 * i]);
        } else if (op == PCR_OP_CONST) {
            if (k >= 2u && 2u + 4u * w[1] <= k) {
                pcr_const(e, w[0], w + 2, w[1]);
                pcr_dirty(e, 0x1EFCu >> 6);                     /* the load id pcr_const leaves */
            }
        } else if (op == PCR_OP_DRAW) {
            if (k >= 3u) {
                const u32 nidx = w[2], full = nidx >> 8;
                pcr_reg_w(e, 0x181Cu, w[0]); pcr_reg_w(e, 0x1820u, w[1]);
                rsx_dispatch_method(e, 0x1808u, 5u);
                for (u32 i = 0; i < full; i++) rsx_dispatch_method(e, 0x1824u, 0xFF000000u + 256u * i);
                if (nidx & 255u) rsx_dispatch_method(e, 0x1824u, (((nidx & 255u) - 1u) << 24) | ((256u * full) & 0x00FFFFFFu));
                rsx_dispatch_method(e, 0x1808u, 0u);
                s_ist[14]++;
            }
        } else if (op == PCR_OP_VPROG) {
            if (rsx_pcr_vprog_apply(e, w, k) >= 0) s_ist[9]++;
        } else if (op == PCR_OP_DRAWX) {
            if (k >= 5u && w[2]) {
                const u32 count = w[2], full = count >> 8, idx = w[4] != ~0u, m = idx ? 0x1824u : 0x1814u;
                if (idx) { pcr_reg_w(e, 0x181Cu, w[3]); pcr_reg_w(e, 0x1820u, w[4]); }
                else for (int i = 0; i < 3; i++) rsx_dispatch_method(e, 0x1714u, 0u);
                rsx_dispatch_method(e, 0x1808u, w[0]);
                u32 v = w[1] | 0xFF000000u;
                for (u32 i = 0; i < full; i++, v += 0x100u) rsx_dispatch_method(e, m, v);
                if (count & 255u) rsx_dispatch_method(e, m, (((count & 255u) - 1u) << 24) | (v & 0x00FFFFFFu));
                rsx_dispatch_method(e, 0x1808u, 0u);
                s_ist[11]++;
            }
        } else if (op == PCR_OP_IMM) {
            const pcr_imm* p = imm_at(w, k);
            s_ist[12]++;
            if (p) { const u32* pp = PCR_IMM_PAIRS(p); for (u32 i = 0; i < p->npairs; i++) pcr_reg_w(e, pp[2 * i], pp[2 * i + 1]); }
            else s_ist[13]++;
        } else if (op == PCR_OP_END) break;
        w += k;
    }
}
rsx_dispatch* rsx_split_instance(void);   /* rsx_split.c: the walker's instance (NULL without the split) */
void rsx_pcr_inline_run(const u32* ops, u32 n, int split)
{
    s_ist[0]++; s_ist[1] += n;
    if (!n) return;
    if (__builtin_expect(s_ppu_lists < 0, 0)) { const char* v = getenv("PS3_PC_PPU_LISTS"); s_ppu_lists = v && *v == '1'; }
    if (!s_ppu_lists) {
        rsx_dispatch* e = split ? rsx_split_instance() : (rsx_draw_engine_ready() ? rsx_draw_engine_dsp() : NULL);
        if (e) { s_ist[15]++; pcr_ops_walk(e, ops, n); return; }
        s_ist[2]++; inl_replay(ops, n, split); return;
    }
    u32 nd = 0;
    for (const u32* w = ops; w < ops + n; ) { const u32 h = *w++; if ((h >> 24) == PCR_OP_DRAW) nd++; w += h & 0xFFFFFFu; }
    if (!rsx_pcr_lists_on() || !rsx_draw_engine_ready() || (split && rsx_split_in_begin())) {
        s_ist[2]++; inl_replay(ops, n, split); return;
    }
    const u32 id = pcr_submit(ops, n, nd, 1u, NULL);
    if (!id) { s_ist[3]++; inl_replay(ops, n, split); return; }
    if (split) { rsx_split_native(id); rsx_split_apply_ops(ops, n); }
    else rsx_pcr_exec_list_here(id);
}
/* (native/gfx stage D) host op blocks (ps3_pcr.h): the pool, handed out in turn; a block is free again once the
 * walker has taken it */
static pcr_hblk* s_hb;
static u32 s_hb_next;
static u64 s_hbst[4];   /* handed out, none free, run by the walker, stale markers */
pcr_hblk* rsx_pcr_hblk_get(uint32_t* id)
{
    pcr_hblk* hb = __atomic_load_n(&s_hb, __ATOMIC_ACQUIRE);
    if (!hb) {
        hb = (pcr_hblk*)calloc(PCR_HBLK_N, sizeof(pcr_hblk));
        if (!hb) return NULL;
        for (u32 i = 0; i < PCR_HBLK_N; i++) hb[i].done = 1;
        __atomic_store_n(&s_hb, hb, __ATOMIC_RELEASE);
    }
    /* a block still out is stepped over (4 at most): one whose marker a FIFO resync skipped is never given back, and it
     * used to stop the pool for the session once the turn came round to it */
    u32 i = 0;
    pcr_hblk* b = NULL;
    for (int t = 0; t < 4 && !b; t++) {
        i = s_hb_next++ & (PCR_HBLK_N - 1u);
        if (__atomic_load_n(&hb[i].done, __ATOMIC_ACQUIRE)) b = &hb[i];
    }
    if (!b) { s_hbst[1]++; return NULL; }
    /* (native/main1) ~600 blocks a frame, each cold here: the walker's core had it last. The next one's head and first
     * words are asked for now, ~1 us before they are needed (the miss was ~60 us of the main thread's frame) */
    if (INF2_AB_ON("rec", 31)) { const char* q = (const char*)&hb[s_hb_next & (PCR_HBLK_N - 1u)]; for (int l = 0; l < 6; l++) __builtin_prefetch(q + 64 * l, 1, 3); }
    u32 g = (b->gen + 1u) & 0x1FFFFFu; if (!g) g = 1u;
    b->gen = g; b->done = 0;
    __atomic_store_n(&b->S, 0u, __ATOMIC_RELEASE);
    *id = (g << 11) | i;
    s_hbst[0]++;
    return b;
}
/* the walker met a block's marker: seal it, hand its ops over as an inline block's, give it back to the pool */
void rsx_pcr_hblk_run(u32 id, int split)
{
    pcr_hblk* hb = __atomic_load_n(&s_hb, __ATOMIC_ACQUIRE);
    pcr_hblk* b = hb ? &hb[id & (PCR_HBLK_N - 1u)] : NULL;
    if (!b || b->gen != (id >> 11)) { s_hbst[3]++; return; }
    const u32 sv = __atomic_fetch_or(&b->S, PCR_INLINE_SEALED, __ATOMIC_ACQ_REL);
    if (sv & PCR_INLINE_SEALED) s_ist[7]++;
    const u32 n = sv & ~PCR_INLINE_SEALED;
    if (n <= PCR_HBLK_WORDS) rsx_pcr_inline_run(b->w, n, split);
    s_hbst[2]++;
    __atomic_store_n(&b->done, 1u, __ATOMIC_RELEASE);
}
void rsx_pcr_inline_note(int what) { s_ist[what == 1 ? 6 : 7]++; }   /* the walker: 1 waited for put, 2 met a block it had sealed */

/* The walker without the split: the engine's instance is the walker's own. */
void rsx_pcr_exec_list_here(u32 id) { rsx_pcr_exec_list(rsx_draw_engine_dsp(), id); }

/* ---- (gfx2, 2026-12-19) a list's final state, from the list, not from PS3 words after its token ----------------------
 * Job 204 used to leave, after each list's token, the value of every register and constant row the list wrote (~285
 * lists and ~9,000 register words a frame the walker read, byte-swapped and dispatched). Now the list carries them as ops
 * (rsx_pcr_list_submit_fin) and the walker applies them where the words stood: on its own instance after the list's
 * record (split: rsx_split_apply_ops, as an inline native block's state), or on the engine's after the list ran. The
 * same methods in the same order: registers in first-touch order, then each constant row with its load slot.
 * The walker takes the list for the copy and puts it straight back (nothing else reads the slot before the list's
 * record, which is committed after). PS3_PC_GFX2_NANCHECK=1: the final constant rows are checked for NaN / infinity. */
void rsx_split_apply_ops(const u32* w, u32 n);   /* rsx_split.c */
void rsx_split_native(u32 id);                   /* rsx_split.c */
static _Thread_local u32 t_fin[PCR_FIN_MAX];
static u64 s_fin_st[3];   /* lists with a final state, its words, NaN / infinity words */
static void fin_apply_engine(const u32* w, u32 n)
{
    const u32* end = w + n;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, k = h & 0xFFFFFFu;
        if (w + k > end) break;
        if (op == PCR_OP_REGS) {
            const u32 c = k ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < k; i++) rsx_draw_engine_method(w[1 + 2 * i] & 0x1FFCu, w[2 + 2 * i]);
        } else if (op == PCR_OP_CONST) {
            if (k >= 2u && 2u + 4u * w[1] <= k) {
                const u32 nw = 4u * w[1];
                for (u32 i = 0; i < nw; i++) {
                    if (!(i & 31u)) rsx_draw_engine_method(0x1EFCu, w[0] + i / 4u);
                    rsx_draw_engine_method(0x1F00u + 4u * (i & 31u), w[2 + i]);
                }
                rsx_draw_engine_method(0x1EFCu, w[0]);
            }
        } else if (op == PCR_OP_END) break;
        w += k;
    }
}
static void fin_nancheck(u32 id, const u32* w, u32 n)
{
    const u32* end = w + n;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, k = h & 0xFFFFFFu;
        if (w + k > end) break;
        if (op == PCR_OP_CONST && k >= 2u && 2u + 4u * w[1] <= k)
            for (u32 i = 0; i < 4u * w[1]; i++)
                if ((w[2 + i] & 0x7F800000u) == 0x7F800000u && s_fin_st[2]++ < 16u)
                    fprintf(stderr, "[nancheck] list %u final constant row %u word %u = 0x%08X (NaN / infinity)\n",
                            id, w[0] + i / 4u, i & 3u, w[2 + i]);
        w += k;
    }
}
void rsx_pcr_token(u32 id, int split)
{
    u32 nf = 0;
    pcr_list* l = pcr_take(id);
    if (l) {
        if ((l->flags & 2u) && l->pad2 <= PCR_FIN_MAX) { nf = l->pad2; memcpy(t_fin, l->w + l->nwords, (size_t)nf * 4u); }
        pcr_list* back = __atomic_exchange_n(&s_ls[id & (LS_N - 1u)], l, __ATOMIC_ACQ_REL);
        if (back) { pool_put(back); __atomic_fetch_add(&s_st[4], 1, __ATOMIC_RELAXED); }   /* (a newer list on a wrapped id) */
    }
    if (split) rsx_split_native(id);
    else rsx_pcr_exec_list_here(id);
    if (!nf) return;
    s_fin_st[0]++; s_fin_st[1] += nf;
    static int said;
    if (__builtin_expect(!said, 0)) {
        said = 1; (void)nck_on();
        fprintf(stderr, "[pcr-native] lists' final state from the lists, not PS3 words (jobs 203, 204, 216, Edge)%s\n",
                s_fin_nck ? "; final constant rows checked for NaN / infinity" : "");
    }
    if (s_fin_nck) fin_nancheck(id, t_fin, nf);
    if (split) rsx_split_apply_ops(t_fin, nf);
    else fin_apply_engine(t_fin, nf);
}

/* The [pcr-native] line (rsx_draw_engine.c, every 600 frames). */
void rsx_pcr_lists_report(u32 frame)
{
    rsx_pcr_ld_window(frame);
    if (!rsx_pcr_lists_on() || frame % 600u) return;
    sink_why_report(600.0);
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
    { static u64 q[16];   /* (native/gfx) the PPU submission's inline blocks */
      if (s_ist[0] != q[0])
          fprintf(stderr, "[pcr-ppu] 600 frames, per frame: inline native blocks %.1f (%.0f op words), draws %.1f: native executor %.1f,"
                  " engine %.1f (other draws %.1f) | prepared programs %.1f (%.1f changed the program memory) | immediate draws %.2f (stale %.2f) | replayed as PS3 methods %.2f, refused %.2f | walker waited for put %.2f, sealed blocks met again %.2f\n",
                  (double)(s_ist[0] - q[0]) / f, (double)(s_ist[1] - q[1]) / f, (double)(s_ist[8] - q[8]) / f, (double)(s_ist[4] - q[4]) / f,
                  (double)(s_ist[5] - q[5]) / f, (double)(s_ist[11] - q[11]) / f, (double)(s_ist[9] - q[9]) / f,
                  (double)(s_ist[10] - q[10]) / f, (double)(s_ist[12] - q[12]) / f, (double)(s_ist[13] - q[13]) / f, (double)(s_ist[2] - q[2]) / f, (double)(s_ist[3] - q[3]) / f,
                  (double)(s_ist[6] - q[6]) / f, (double)(s_ist[7] - q[7]) / f);
      if (s_ist[15] != q[15])
          fprintf(stderr, "[pcr-ppu] op blocks applied by the walker (PS3_PC_PPU_LISTS=0) per frame: %.1f, their draws %.1f\n",
                  (double)(s_ist[15] - q[15]) / f, (double)(s_ist[14] - q[14]) / f);
      memcpy(q, s_ist, sizeof q); }
    { static u64 q[4];   /* (native/gfx stage D) host op blocks */
      if (s_hbst[0] != q[0])
          fprintf(stderr, "[pcr-ppu] host op blocks per frame: handed out %.1f, run %.1f | none free %.2f, stale markers %.2f\n",
                  (double)(s_hbst[0] - q[0]) / f, (double)(s_hbst[2] - q[2]) / f, (double)(s_hbst[1] - q[1]) / f, (double)(s_hbst[3] - q[3]) / f);
      memcpy(q, s_hbst, sizeof q); }
    pcl_report(f);
    rsx_pcr_native_report(frame);
}
