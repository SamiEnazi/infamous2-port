/*
 * ps3recomp - Edge Geometry segments made on the GPU: the engine's half
 * (rsx_edge_gpu.h). The switch, the upload ring the SPU threads write the
 * segments' inputs into, the record table the draw engine looks draws up in,
 * mode 2's check queue and the report.
 *
 * Upload ring: one host-coherent buffer of the backend's (edge_init), handed
 * out as contiguous runs at a running 64-bit position (an allocation never
 * wraps: it skips the ring's tail). A run may be reused once the backend has
 * retired a position past it: at each submission the backend takes the head
 * (rsx_edge_gpu_upload_head) and hands it back when that submission's fence has
 * signalled (rsx_edge_gpu_retire). An allocation that would run more than half
 * the ring past the retired mark fails (the segment then runs on the CPU), and
 * a draw whose record ends more than a quarter of the ring behind the head is
 * refused (RSX_EDGE_C_STALE): together a record's bytes are never rewritten
 * before the GPU has read them, whatever the order segments are drawn in.
 *
 * Records: a ring of RSX_EDGE_RECS copies; the table maps a key (a 16-byte
 * slot in the window the module gave) to a record index + 1. publish writes the
 * record seqlock-style (serial 0 while written) and then the table entry;
 * find reads the entry, the record, and the serial again. clear stores 0. The
 * job's own label protocol makes this race-free per key: a ring offset is
 * reused only after the RSX passed the old segment's hole, and the new
 * segment's record is published before its hole's commands are PUT.
 */
#include "rsx_edge_gpu.h"
#include "rsx_vertex_compact.h"
#include "rsx_vertex_formats.h"
#include "../../include/ps3emu/ps3_liveab.h"   /* (edge2) PS3_LIVEAB flips the SPU side of mode 1 */
#include "../../include/ps3emu/ps3_ftrace.h"   /* (st1) ps3_ft_now: the fills' time for the HITCH line */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_rsx_edge_mode;                       /* effective: 0 off, 1 GPU, 2 check */
static int s_want = -1;                    /* the switch */
static int s_dbg_words;                    /* PS3RECOMP_EDGE_GPU_DBG=words: the draw engine makes the records */

static u8* s_up;                           /* the upload ring (the backend's mapping) */
static u64 s_up_size;
static volatile u64 s_up_head;             /* running position of the next allocation */
static volatile u64 s_up_retired;          /* positions below this may be rewritten */

#define RSX_EDGE_RECS 16384u
static rsx_edge_seg* s_rec;
static volatile u32 s_rec_head, s_serial;
static u32 s_win_lo, s_win_hi;
static volatile u32* s_tab;                /* (key - lo) / 16 -> record index + 1 */

/* mode 2 */
#define RSX_EDGE_CHECKQ 8192u
static rsx_edge_seg* s_chk;
static volatile u32 s_chk_lock;
#define RSX_EDGE_CHKW (32u << 20)          /* the CPU's words of the queued checks: a heap ring (the upload ring is
                                            * write-combined memory: reading it back on the CPU crawls) */
static u8* s_chkw;
static u64 s_chkw_head;
static u32 s_chk_n;
static u32 s_chk_every = 30, s_chk_frame;
static volatile int s_chk_open;

static volatile u64 s_cnt[RSX_EDGE_C_N];
static volatile u64 s_note[64];            /* the module's reasons (rsx_edge_api.note; edge3: 16.. the plan's; fe1: 32.. the native loop's) */
static volatile u64 s_alloc_n, s_alloc_fail, s_pub_n, s_pub_out, s_clear_n, s_chk_sent, s_chk_drop;

/* check stats: words compared by kind (0..2 position x/y/z, 3 first CMP, 4 second CMP) */
static struct {
    u64 words[5], same[5], maxulp[3], segs, segs_same, verts;
    u32 maxlsb[2][3];
    u32 shown;
} s_cs;
static volatile u32 s_cs_lock;

static void lk(volatile u32* l) { while (__atomic_exchange_n(l, 1u, __ATOMIC_ACQUIRE)) { } }
static void ulk(volatile u32* l) { __atomic_store_n(l, 0u, __ATOMIC_RELEASE); }

/* (st1) PS3RECOMP_EDGE_GPU_ODD=1: the odd draws' parity. An odd draw (8.5, 9.6, 10.1) reads a GPU segment's vertex
 * area as float4s; mode 1 never PUT those bytes. Its mesh (stream A's guest EA, from the record's stream-cache entry)
 * goes into the odd set, and the module keeps that mesh's later segments on the SPU path (the job PUTs its words: the
 * ring holds what mode 0 holds). The check: a kept segment's first bytes as the module PUT them, against the ring's
 * bytes at the first draw that reads the segment. */
#define ODD_SET 4096u
#define ODD_CHK 512u
static int s_odd_on;
static volatile u32 s_odd_ea[ODD_SET];
static volatile u64 s_odd_marks, s_odd_nomark, s_odd_kept, s_odd_ok, s_odd_bad, s_odd_lost;
static u32 s_odd_last_ent = ~0u;         /* the RSX thread: the last record rsx_edge_gpu_find returned */
static struct { u32 key, n; u64 h; } s_odd_chk[ODD_CHK];
static volatile u32 s_odd_chk_lock;
static inline u64 odd_hash(const u8* p, u32 n) { u64 h = 1469598103934665603ull; for (u32 i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static int odd_has(u32 ea)
{
    u32 i = (ea * 2654435761u) >> 20;
    for (u32 k = 0; k < 32u; k++, i = (i + 1u) & (ODD_SET - 1u)) {
        const u32 v = __atomic_load_n(&s_odd_ea[i], __ATOMIC_ACQUIRE);
        if (v == ea) return 1;
        if (!v) return 0;
    }
    return 0;
}
static void odd_add(u32 ea)
{
    u32 i = (ea * 2654435761u) >> 20;
    for (u32 k = 0; k < 32u; k++, i = (i + 1u) & (ODD_SET - 1u)) {
        u32 v = __atomic_load_n(&s_odd_ea[i], __ATOMIC_ACQUIRE);
        if (v == ea) return;
        if (!v && __atomic_compare_exchange_n(&s_odd_ea[i], &v, ea, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_add_fetch(&s_odd_marks, 1, __ATOMIC_RELAXED); return;
        }
        if (v == ea) return;
    }
}
static void ec_odd_mark(u32 ent);   /* below: the entry's EA into the set */
void rsx_edge_gpu_count(int which, uint64_t n)
{
    if (which >= 0 && which < RSX_EDGE_C_N) __atomic_add_fetch(&s_cnt[which], n, __ATOMIC_RELAXED);
    if (which == RSX_EDGE_C_MISS_FMT && s_odd_on) ec_odd_mark(s_odd_last_ent);   /* (st1) an odd draw on a GPU segment */
}
static int api_odd(uint32_t ea) { if (!s_odd_on || !odd_has(ea)) return 0; __atomic_add_fetch(&s_odd_kept, 1, __ATOMIC_RELAXED); return 1; }
static void api_oddput(uint32_t key, const void* words, uint32_t n)
{
    if (!s_odd_on || !n) return;
    if (n > 256u) n = 256u;
    const u64 h = odd_hash((const u8*)words, n);
    lk(&s_odd_chk_lock);
    u32 i = (key >> 4) & (ODD_CHK - 1u);
    if (s_odd_chk[i].key && s_odd_chk[i].key != key) __atomic_add_fetch(&s_odd_lost, 1, __ATOMIC_RELAXED);   /* never drawn */
    s_odd_chk[i].key = key; s_odd_chk[i].n = n; s_odd_chk[i].h = h;
    ulk(&s_odd_chk_lock);
}
u32 cellGcmResolveLocated(int local, u32 offset);
extern uint8_t* vm_base;
#ifdef ST1_ODD_DRAWCHECK
static volatile u64 s_odd_dok, s_odd_dbad;
/* the RSX thread, a draw whose array 0 is a CPU segment's vertex area: a kept segment's bytes as its PUT wrote them? */
static __attribute__((noinline)) void odd_draw_check(u32 key)
{
    if (!s_odd_on || !vm_base) return;
    u32 n = 0; u64 h = 0;
    lk(&s_odd_chk_lock);
    const u32 i = (key >> 4) & (ODD_CHK - 1u);
    if (s_odd_chk[i].key == key) { n = s_odd_chk[i].n; h = s_odd_chk[i].h; s_odd_chk[i].key = 0; }
    ulk(&s_odd_chk_lock);
    if (!n) return;
    const u32 ea = cellGcmResolveLocated(1, key);
    if (ea) __atomic_add_fetch(odd_hash(vm_base + ea, n) == h ? &s_odd_dok : &s_odd_dbad, 1, __ATOMIC_RELAXED);
}
#endif
/* the RSX thread at the present (the frame's draws are done): the kept segments' ring bytes against what their PUT
 * wrote (the next frame's segments go to new ring offsets; a slot whose key is not read back is counted lost) */
static void odd_frame_check(void)
{
    if (!s_odd_on || !vm_base) return;
    lk(&s_odd_chk_lock);
    for (u32 i = 0; i < ODD_CHK; i++) {
        if (!s_odd_chk[i].key) continue;
        const u32 ea = cellGcmResolveLocated(1, s_odd_chk[i].key);
        if (ea) __atomic_add_fetch(odd_hash(vm_base + ea, s_odd_chk[i].n) == s_odd_chk[i].h ? &s_odd_ok : &s_odd_bad, 1, __ATOMIC_RELAXED);
        s_odd_chk[i].key = 0;
    }
    ulk(&s_odd_chk_lock);
}

/* ---- the module's interface ------------------------------------------------ */
/* The mode the SPU side runs new segments in: the run's, or PS3_LIVEAB's 0 / 1 in a mode-1 run (the draw engine
 * and publish keep the run's mode: a segment started on the GPU is drawn from the GPU whatever the flip). */
static int api_mode(void)
{
    const int m = __atomic_load_n(&g_rsx_edge_mode, __ATOMIC_ACQUIRE);
    const int lab = __atomic_load_n(&g_ps3_lab[PS3_LAB_EDGE_GPU], __ATOMIC_RELAXED);
    return (m == 1 && lab == 0) ? 0 : m;
}
static void* api_alloc(uint32_t bytes, rsx_edge_seg* seg)
{
    const int m = api_mode();
    if (!m || !s_up || !bytes) return NULL;
    if (m == 2 && !__atomic_load_n(&s_chk_open, __ATOMIC_RELAXED)) return NULL;   /* not a checked frame */
    const u64 n = ((u64)bytes + 15u) & ~15ull;
    if (n > s_up_size / 8u) { __atomic_add_fetch(&s_alloc_fail, 1, __ATOMIC_RELAXED); return NULL; }
    u64 h = __atomic_load_n(&s_up_head, __ATOMIC_RELAXED);
    for (;;) {
        const u64 off = h % s_up_size;
        const u64 start = off + n > s_up_size ? h + (s_up_size - off) : h;
        const u64 end = start + n;
        if (end - __atomic_load_n(&s_up_retired, __ATOMIC_ACQUIRE) > s_up_size / 2u) {
            __atomic_add_fetch(&s_alloc_fail, 1, __ATOMIC_RELAXED);
            return NULL;
        }
        if (__atomic_compare_exchange_n(&s_up_head, &h, end, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            seg->up_off = (u32)(start % s_up_size);
            seg->up_len = (u32)n;
            seg->up_end = end;
            __atomic_add_fetch(&s_alloc_n, 1, __ATOMIC_RELAXED);
            return s_up + seg->up_off;
        }
    }
}
static inline int key_slot(u32 key, u32* slot)
{
    if (!s_tab || key < s_win_lo || key >= s_win_hi || (key & 15u)) return 0;
    *slot = (key - s_win_lo) >> 4;
    return 1;
}
static void api_publish(const rsx_edge_seg* seg)
{
    u32 slot;
    if (__atomic_load_n(&g_rsx_edge_mode, __ATOMIC_ACQUIRE) != 1 || !s_rec) return;
    if (!key_slot(seg->key, &slot)) {   /* outside the window: its draw reads the ring (stale); cannot be with fixed rings */
        if (!__atomic_fetch_add(&s_pub_out, 1, __ATOMIC_RELAXED))
            fprintf(stderr, "[edge-gpu] WARNING: a GPU segment's key 0x%08X is outside the window 0x%08X-0x%08X\n", seg->key, s_win_lo, s_win_hi);
        return;
    }
    const u32 i = __atomic_fetch_add(&s_rec_head, 1u, __ATOMIC_RELAXED) & (RSX_EDGE_RECS - 1u);
    rsx_edge_seg* r = &s_rec[i];
    u32 ser = __atomic_add_fetch(&s_serial, 1u, __ATOMIC_RELAXED);
    if (!ser) ser = __atomic_add_fetch(&s_serial, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&r->serial, 0u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(r, seg, offsetof(rsx_edge_seg, serial));
    memcpy(&r->bk, &seg->bk, sizeof *r - offsetof(rsx_edge_seg, bk));   /* (edge3) the fields after the serial too */
    __atomic_store_n(&r->serial, ser, __ATOMIC_RELEASE);
    __atomic_store_n(&s_tab[slot], i + 1u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_pub_n, 1, __ATOMIC_RELAXED);
}
static void api_clear(uint32_t key)
{
    u32 slot;
    if (!key_slot(key, &slot)) return;
    if (__atomic_load_n(&s_tab[slot], __ATOMIC_RELAXED)) __atomic_store_n(&s_tab[slot], 0u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_clear_n, 1, __ATOMIC_RELAXED);
}
static void api_check(const rsx_edge_seg* seg, const void* cpu_words, uint32_t bytes)
{
    if (api_mode() != 2 || !s_chk || !s_chkw || bytes > RSX_EDGE_CHKW / 8u) return;
    lk(&s_chk_lock);
    if (s_chk_n < RSX_EDGE_CHECKQ) {
        u64 off = s_chkw_head % RSX_EDGE_CHKW;
        if (off + bytes > RSX_EDGE_CHKW) { s_chkw_head += RSX_EDGE_CHKW - off; off = 0; }
        memcpy(s_chkw + off, cpu_words, bytes);
        s_chkw_head += (bytes + 15u) & ~15u;
        s_chk[s_chk_n] = *seg; s_chk[s_chk_n].serial = 1; s_chk[s_chk_n].o_cpu = (u32)off; s_chk_n++;
        __atomic_add_fetch(&s_chk_sent, 1, __ATOMIC_RELAXED);
    } else __atomic_add_fetch(&s_chk_drop, 1, __ATOMIC_RELAXED);
    ulk(&s_chk_lock);
}
static void api_window(uint32_t lo, uint32_t hi)
{
    if (s_tab || hi <= lo || hi - lo > (64u << 20) || (lo & 15u)) return;
    const u32 n = (hi - lo) >> 4;
    volatile u32* t = (volatile u32*)calloc(n, sizeof(u32));
    if (!t) return;
    s_win_lo = lo; s_win_hi = hi;
    __atomic_store_n(&s_tab, t, __ATOMIC_RELEASE);
    fprintf(stderr, "[edge-gpu] key window 0x%08X-0x%08X (%u slots)\n", lo, hi, n);
}
static void api_note(uint32_t reason) { if (reason < 64u) __atomic_add_fetch(&s_note[reason], 1, __ATOMIC_RELAXED); }

/* ---- (edge3) parts B and C: the stream cache and the index cache -----------------------------------------------
 *
 * Entries keyed by (guest EA, bytes, kind[, count, flavor]): a stream's copy in the cache region of the buffer the
 * compute pass reads (s_up + s_up_size ...), or an index list's big-endian u16 words in host memory. An entry is
 * filled by arming its guest pages with rsx_wtrack FIRST (protect, then read the version sum) and copying the bytes
 * after: every later write to those pages faults and bumps a version. A lookup takes an entry only while every page
 * is still protected with the version sum of its fill; anything else (a write, a page the tracker rests or a kernel
 * write pinned) drops the entry and fills a new one. So an entry is never used after its bytes changed unless a
 * write reached the pages without the tracker seeing it, which the tracker's own design excludes (a write through
 * the protection faults; a kernel write either is bracketed by g_vm_host_io_hook or fails on the read-only page).
 * Mode 2 runs the job's DMA as always and compares what it read with the entries (the audit counters) and the GPU's
 * output from the entries with the SPU's (the word check).
 *
 * Lifetime: the GPU reads a stream's block in the submission after the one current when a draw bound its record
 * (rsx_edge_gpu_use marks last_sub), and the draw engine reads an index list while it processes the draw, within a
 * few presented frames of the job's lookup. An entry is freed (or its block reused) only when it is cold (no lookup
 * for EC_COLD presented frames) AND its last reading submission has completed. One lock (s_ec_lock) guards the
 * table, the allocator and the state changes; the copies run outside it with the entry FILLING (a lookup of a
 * FILLING entry does not wait: that segment takes its old path). */
#include "rsx_wtrack.h"
extern uint8_t* vm_base;
#define EC_ENTS   65536u
#define EC_HASH   131072u
#define EC_CHUNK  (256u << 10)
#define EC_MINCLS 7u                 /* blocks of 128 B ... */
#define EC_NCLS   11u                /* ... to 128 KB */
#define EC_MAXSTREAM (128u << 10)
#define EC_IDX_BUDGET (64ull << 20)
#define EC_COLD   16u                /* presented frames without a lookup before an entry may go */
#define EC_SWEEP  1800u              /* ... before the sweep frees an entry nobody asks for */
#define EC_NEGF   240u               /* a span the tracker would not arm: not tried again for this long */
enum { EC_FREE = 0, EC_FILLING, EC_READY, EC_DEAD, EC_NEG };
typedef struct {
    u32 ea, bytes, nidx;
    u8 kind, state, cls, flavor;
    u32 off, meta;
    u64 stamp, id;
    u8* host;                        /* index list, or (mode 2) a stream's shadow */
    volatile u32 last_frame;
    volatile u64 last_sub;
    u32 born;                        /* FILLING: when; NEG: until when */
    u32 link;                        /* free list / graveyard */
} ec_ent;
static ec_ent* s_ec;
static u32* s_ech;                   /* hash slot -> entry + 1 */
static u32 s_ec_free = ~0u, s_ec_used;
static u32 s_ec_grave = ~0u, s_ec_ngrave;
static volatile u32 s_ec_lock;
static int s_ec_want = -1;           /* PS3RECOMP_EDGE_GPU_CACHE */
static int s_ec_ok;                  /* the region and the tracker are there */
static u8* s_ecr;                    /* the cache region (mapped) */
static u32 s_ecr_size, s_ecr_next;   /* chunks handed out */
static u32* s_ecb[EC_NCLS]; static u32 s_ecb_n[EC_NCLS], s_ecb_cap[EC_NCLS];
static u64 s_ec_idx_bytes, s_ec_id;
static volatile u32 s_frames;        /* presented frames (rsx_edge_gpu_frame) */
static volatile u64 s_sub_seq, s_done_seq;
static u32 s_ec_sweep;
enum { EC_C_SL = 0, EC_C_SHIT, EC_C_SFILL, EC_C_SINV, EC_C_SNEG, EC_C_SFULL, EC_C_SBUSY, EC_C_IL, EC_C_IHIT, EC_C_IFILL,
       EC_C_IINV, EC_C_IAB, EC_C_IBUSY, EC_C_IFULL, EC_C_EVICT, EC_C_REAP, EC_C_SWEPT, EC_C_N };
static volatile u64 s_ecc[EC_C_N], s_ecn[RSX_EDGE_N_N];
#define ECC(i) __atomic_add_fetch(&s_ecc[i], 1, __ATOMIC_RELAXED)

static inline u32 ec_hash(u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor)
{
    u64 h = ((u64)ea << 32 | bytes) * 0x9E3779B97F4A7C15ull;
    h ^= ((u64)kind << 56 | (u64)flavor << 48 | nidx) * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 29;
    return (u32)h & (EC_HASH - 1u);
}
static inline int ec_is(const ec_ent* E, u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor)
{
    return E->ea == ea && E->bytes == bytes && E->kind == kind && E->nidx == nidx && E->flavor == flavor;
}
static int ec_find(u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor)
{
    for (u32 p = ec_hash(ea, bytes, kind, nidx, flavor), n = 0; n < EC_HASH; n++, p = (p + 1) & (EC_HASH - 1u)) {
        const u32 v = s_ech[p];
        if (!v) return -1;
        if (ec_is(&s_ec[v - 1u], ea, bytes, kind, nidx, flavor)) return (int)(v - 1u);
    }
    return -1;
}
static void ec_unhash(u32 e)
{
    const ec_ent* E = &s_ec[e];
    u32 p = ec_hash(E->ea, E->bytes, E->kind, E->nidx, E->flavor);
    while (s_ech[p] != e + 1u) { if (!s_ech[p]) return; p = (p + 1) & (EC_HASH - 1u); }
    /* backward-shift deletion (linear probing) */
    u32 q = p;
    for (;;) {
        __atomic_store_n(&s_ech[p], 0u, __ATOMIC_RELEASE);   /* (fe1) slots stored atomically: lock-free readers */
        for (;;) {
            q = (q + 1) & (EC_HASH - 1u);
            const u32 v = s_ech[q];
            if (!v) return;
            const ec_ent* F = &s_ec[v - 1u];
            const u32 h = ec_hash(F->ea, F->bytes, F->kind, F->nidx, F->flavor);
            /* may v move to p? only if its home h is not in (p, q] (cyclically) */
            if (p <= q ? (h <= p || h > q) : (h <= p && h > q)) { __atomic_store_n(&s_ech[p], v, __ATOMIC_RELEASE); p = q; break; }
        }
    }
}
static int ec_new(u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor)
{
    if (s_ec_free == ~0u || s_ec_used >= EC_HASH / 2u) return -1;
    const u32 e = s_ec_free;
    s_ec_free = s_ec[e].link;
    ec_ent* E = &s_ec[e];
    memset(E, 0, sizeof *E);
    E->ea = ea; E->bytes = bytes; E->kind = (u8)kind; E->nidx = nidx; E->flavor = (u8)flavor;
    E->cls = 0xFF; E->link = ~0u;
    u32 p = ec_hash(ea, bytes, kind, nidx, flavor);
    while (s_ech[p]) p = (p + 1) & (EC_HASH - 1u);
    __atomic_store_n(&s_ech[p], e + 1u, __ATOMIC_RELEASE);   /* (fe1) after the entry's key (a lock-free probe) */
    s_ec_used++;
    return (int)e;
}
static u32 ec_blk_alloc(u32 cls)
{
    if (s_ecb_n[cls]) return s_ecb[cls][--s_ecb_n[cls]];
    if (s_ecr_next + EC_CHUNK > s_ecr_size) return ~0u;
    const u32 bs = 1u << (EC_MINCLS + cls), n = EC_CHUNK / bs, c = s_ecr_next;
    if (s_ecb_cap[cls] < s_ecb_n[cls] + n) {
        const u32 cap = s_ecb_cap[cls] ? s_ecb_cap[cls] * 2u + n : n * 4u;
        u32* q = (u32*)realloc(s_ecb[cls], (size_t)cap * sizeof *q);
        if (!q) return ~0u;
        s_ecb[cls] = q; s_ecb_cap[cls] = cap;
    }
    s_ecr_next += EC_CHUNK;
    for (u32 i = n; i-- > 1u; ) s_ecb[cls][s_ecb_n[cls]++] = c + i * bs;
    return c;
}
static void ec_blk_free(u32 cls, u32 off) { if (cls < EC_NCLS && s_ecb_n[cls] < s_ecb_cap[cls]) s_ecb[cls][s_ecb_n[cls]++] = off; }
/* the entry's memory back, the entry free (it is out of the hash already) */
static void ec_release(u32 e)
{
    ec_ent* E = &s_ec[e];
    if (E->kind == RSX_EDGE_K_IDX) { if (E->host) { free(E->host); s_ec_idx_bytes -= 2ull * E->nidx; } }
    else { if (E->cls < EC_NCLS) ec_blk_free(E->cls, E->off); free(E->host); }
    E->host = NULL; E->state = EC_FREE; E->cls = 0xFF;
    E->link = s_ec_free; s_ec_free = e; s_ec_used--;
}
static inline int ec_safe(const ec_ent* E)
{
    return s_frames - E->last_frame >= EC_COLD && __atomic_load_n(&E->last_sub, __ATOMIC_ACQUIRE) <= __atomic_load_n(&s_done_seq, __ATOMIC_ACQUIRE);
}
/* (fe1) a READY entry freed at once (cold: evicted or swept) is marked DEAD first, then its use mark read again: a
 * lock-free hit (api_stream / api_ilookup) stores the mark and then reads the state, so one of the two sees the other's
 * store (seq_cst fences on both sides) and the entry is either kept or not used. 0 = a hit marked it meanwhile: kept. */
static int ec_take(ec_ent* E, u32 cold)
{
    __atomic_store_n(&E->state, (u8)EC_DEAD, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (s_frames - __atomic_load_n(&E->last_frame, __ATOMIC_RELAXED) < cold) { __atomic_store_n(&E->state, (u8)EC_READY, __ATOMIC_RELEASE); return 0; }
    return 1;
}
/* drop a READY entry: out of the hash now, its memory once it is safe (a draw may still read it) */
static void ec_kill(u32 e)
{
    ec_ent* E = &s_ec[e];
    ec_unhash(e);
    E->state = EC_DEAD;
    E->link = s_ec_grave; s_ec_grave = e; s_ec_ngrave++;
}
static void ec_reap(void)
{
    u32* pp = &s_ec_grave;
    while (*pp != ~0u) {
        const u32 e = *pp;
        if (ec_safe(&s_ec[e])) { *pp = s_ec[e].link; s_ec_ngrave--; ec_release(e); ECC(EC_C_REAP); }
        else pp = &s_ec[e].link;
    }
}
/* room for a block of class cls (or index bytes): free cold entries of that kind */
static u32 s_ec_cursor;
static int ec_evict(int idx, u32 cls)
{
    int freed = 0;
    for (u32 n = 0; n < EC_ENTS && freed < 8; n++) {
        const u32 e = s_ec_cursor; s_ec_cursor = (s_ec_cursor + 1u) & (EC_ENTS - 1u);
        ec_ent* E = &s_ec[e];
        if (E->state != EC_READY || (idx ? E->kind != RSX_EDGE_K_IDX : (E->kind == RSX_EDGE_K_IDX || E->cls != cls))) continue;
        if (!ec_safe(E) || !ec_take(E, EC_COLD)) continue;
        ec_unhash(e); ec_release(e); freed++; ECC(EC_C_EVICT);
    }
    return freed;
}
static int ec_on(void)
{
    if (!s_ec_ok) return 0;
    const int lab = __atomic_load_n(&g_ps3_lab[PS3_LAB_EDGE_GPU_CACHE], __ATOMIC_RELAXED);
    return lab >= 0 ? lab != 0 : s_ec_want != 0;
}
static int api_cache_on(void) { return ec_on() && __atomic_load_n(&g_rsx_edge_mode, __ATOMIC_ACQUIRE) != 0; }
/* (st1) the odd draws' parity: the stream-A entry's guest EA into the odd set */
static void ec_odd_mark(u32 ent)
{
    if (!s_ec || ent >= EC_ENTS) { __atomic_add_fetch(&s_odd_nomark, 1, __ATOMIC_RELAXED); return; }
    lk(&s_ec_lock);
    const u32 ea = s_ec[ent].kind == RSX_EDGE_K_A ? s_ec[ent].ea : 0u;
    ulk(&s_ec_lock);
    if (ea) odd_add(ea); else __atomic_add_fetch(&s_odd_nomark, 1, __ATOMIC_RELAXED);
}
static u32 odd_count(void) { u32 n = 0; for (u32 i = 0; i < ODD_SET; i++) n += s_odd_ea[i] != 0; return n; }
static _Thread_local u8* t_ec_buf;   /* a stream's bytes on their way (per thread, EC_MAXSTREAM) */
static void api_iabandon(const rsx_edge_iref* r);
/* (st1) the caches' fills (stream fills, index-list arms + fills) since the start, on every thread: the HITCH
 * line's eg= (count, ms: arming the pages = mprotect, the copy, the scan) */
static volatile unsigned long long s_fill_n, s_fill_ns;
void rsx_edge_gpu_fill_totals(unsigned long long* n, unsigned long long* ns)
{ *n = __atomic_load_n(&s_fill_n, __ATOMIC_RELAXED); *ns = __atomic_load_n(&s_fill_ns, __ATOMIC_RELAXED); }
static inline void ec_fill_note(uint64_t t0)
{ __atomic_add_fetch(&s_fill_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&s_fill_ns, ps3_ft_now() - t0, __ATOMIC_RELAXED); }
/* (fe1) the hit path without the lock: a READY entry with the key, its fields, the use mark, a fence, the state and the
 * fill's id read again (a refill or a free in between is seen), then the tracker's query as on the locked path.
 * Anything else takes the locked path. The lookup / hit counters per thread, added up every 256. */
static _Thread_local u32 t_ecc[4];
static int s_lf = 1;   /* PS3RECOMP_EDGE_GPU_LOCKFREE (read once in ec_setup): 0 = every lookup under the lock, as before */
static inline void ecc_tl(int k, int which)
{
    if (__builtin_expect(++t_ecc[k] >= 256u, 0)) { __atomic_add_fetch(&s_ecc[which], t_ecc[k], __ATOMIC_RELAXED); t_ecc[k] = 0; }
}
static inline int ec_find_lf(u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor)
{
    u32 p = ec_hash(ea, bytes, kind, nidx, flavor);
    for (u32 n = 0; n < 16u; n++, p = (p + 1) & (EC_HASH - 1u)) {
        const u32 v = __atomic_load_n(&s_ech[p], __ATOMIC_ACQUIRE);
        if (!v) return -1;
        if (v - 1u < EC_ENTS) {
            const ec_ent* E = &s_ec[v - 1u];
            if (__atomic_load_n(&E->ea, __ATOMIC_RELAXED) == ea && __atomic_load_n(&E->bytes, __ATOMIC_RELAXED) == bytes &&
                __atomic_load_n(&E->kind, __ATOMIC_RELAXED) == kind && __atomic_load_n(&E->nidx, __ATOMIC_RELAXED) == nidx &&
                __atomic_load_n(&E->flavor, __ATOMIC_RELAXED) == flavor) return (int)(v - 1u);
        }
    }
    return -1;
}
/* 1 = a valid hit: *off_meta / *host / *id filled */
static inline int ec_hit_lf(int e, u32 ea, u32 bytes, u32 kind, u32 nidx, u32 flavor, u32 now, u32* off, u32* meta, u8** host, u64* id)
{
    ec_ent* E = &s_ec[e];
    if (__atomic_load_n(&E->state, __ATOMIC_ACQUIRE) != EC_READY) return 0;
    const u64 i0 = __atomic_load_n(&E->id, __ATOMIC_RELAXED), st0 = __atomic_load_n(&E->stamp, __ATOMIC_RELAXED);
    const u32 o = __atomic_load_n(&E->off, __ATOMIC_RELAXED), m = __atomic_load_n(&E->meta, __ATOMIC_RELAXED);
    u8* h = __atomic_load_n(&E->host, __ATOMIC_RELAXED);
    /* marked this frame already: an eviction's ec_take sees that mark (stored before this load), no handshake needed */
    if (__atomic_load_n(&E->last_frame, __ATOMIC_RELAXED) != now) {
        __atomic_store_n(&E->last_frame, now, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    } else __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&E->state, __ATOMIC_RELAXED) != EC_READY || __atomic_load_n(&E->id, __ATOMIC_RELAXED) != i0 ||
        __atomic_load_n(&E->ea, __ATOMIC_RELAXED) != ea || __atomic_load_n(&E->bytes, __ATOMIC_RELAXED) != bytes ||
        __atomic_load_n(&E->kind, __ATOMIC_RELAXED) != kind || __atomic_load_n(&E->nidx, __ATOMIC_RELAXED) != nidx ||
        __atomic_load_n(&E->flavor, __ATOMIC_RELAXED) != flavor) return 0;
    u64 st = 0;
    if (!rsx_wt_query(vm_base + ea, bytes, &st) || st != st0) return 0;
    *off = o; *meta = m; *host = h; *id = i0;
    return 1;
}
static int api_stream(uint32_t ea, uint32_t bytes, uint32_t kind, rsx_edge_sref* r)
{
    if (!ec_on() || !bytes || bytes > EC_MAXSTREAM || kind > RSX_EDGE_K_W || !vm_base) return 0;
    const u32 now = s_frames;
    if (!s_lf) ECC(EC_C_SL);
    else {   /* (fe1) without the lock */
        ecc_tl(0, EC_C_SL);
        const int ef = ec_find_lf(ea, bytes, kind, 0, 0);
        u32 o, m; u8* h; u64 id;
        if (ef >= 0 && ec_hit_lf(ef, ea, bytes, kind, 0, 0, now, &o, &m, &h, &id)) {
            r->off = s_up_size + o; r->ent = (u32)ef; r->meta = m; r->pad = 0; r->host = h;
            ecc_tl(1, EC_C_SHIT);
            return 1;
        }
    }
    lk(&s_ec_lock);
    int e = ec_find(ea, bytes, kind, 0, 0);
    if (e >= 0) {
        ec_ent* E = &s_ec[e];
        if (E->state == EC_NEG) {
            if ((int32_t)(now - E->born) < 0) { ulk(&s_ec_lock); ECC(EC_C_SNEG); return 0; }
            ec_unhash((u32)e); ec_release((u32)e); e = -1;
        } else if (E->state != EC_READY) { ulk(&s_ec_lock); ECC(EC_C_SBUSY); return 0; }
        else {
            E->last_frame = now;
            const u64 st0 = E->stamp, id = E->id;
            r->off = s_up_size + E->off; r->ent = (u32)e; r->meta = E->meta; r->pad = 0; r->host = E->host;
            ulk(&s_ec_lock);
            u64 st = 0;
            if (rsx_wt_query(vm_base + ea, bytes, &st) && st == st0) { ECC(EC_C_SHIT); return 1; }
            ECC(EC_C_SINV);
            lk(&s_ec_lock);
            if (E->state == EC_READY && E->id == id) ec_kill((u32)e);
            e = ec_find(ea, bytes, kind, 0, 0);
            if (e >= 0) { ulk(&s_ec_lock); ECC(EC_C_SBUSY); return 0; }   /* another thread refills it now */
        }
    }
    /* a new entry and a block */
    u32 cls = 0;
    while ((1u << (EC_MINCLS + cls)) < bytes) cls++;
    u32 off = ec_blk_alloc(cls);
    if (off == ~0u && ec_evict(0, cls)) off = ec_blk_alloc(cls);
    if (off == ~0u) { ulk(&s_ec_lock); ECC(EC_C_SFULL); return 0; }
    e = ec_new(ea, bytes, kind, 0, 0);
    if (e < 0) { ec_blk_free(cls, off); ulk(&s_ec_lock); ECC(EC_C_SFULL); return 0; }
    ec_ent* E = &s_ec[e];
    E->state = EC_FILLING; E->cls = (u8)cls; E->off = off; E->born = now; E->last_frame = now;
    ulk(&s_ec_lock);
    const uint64_t ft0 = ps3_ft_now();   /* (st1) */
    /* protect first, then read: a write after this faults and bumps a version */
    u64 st = 0;
    const int armed = rsx_wt_arm(vm_base + ea, bytes, &st);
    u8* buf = t_ec_buf;
    if (!buf) buf = t_ec_buf = (u8*)malloc(EC_MAXSTREAM + 64u);
    u8* sh = (armed && buf && g_rsx_edge_mode == 2) ? (u8*)malloc(bytes) : NULL;
    if (!armed || !buf || (g_rsx_edge_mode == 2 && !sh)) {
        free(sh);
        lk(&s_ec_lock);
        ec_blk_free(E->cls, E->off); E->cls = 0xFF;
        E->state = EC_NEG; E->born = now + EC_NEGF;   /* stays in the hash: not tried again for a while */
        ulk(&s_ec_lock);
        ECC(EC_C_SNEG);
        ec_fill_note(ft0);
        return 0;
    }
    memcpy(buf, vm_base + ea, bytes);
    u32 meta = 0;
    if (kind == RSX_EDGE_K_A) { for (u32 i = 8; i < bytes; i += 9) if ((buf[i] & 15u) > meta) meta = buf[i] & 15u; }
    else if (kind == RSX_EDGE_K_B) { for (u32 i = 2; i < bytes; i += 3) if ((buf[i] & 15u) > meta) meta = buf[i] & 15u; }
    else {
        u32 m4 = 0, m1 = 0;
        for (u32 i = 0; i + 1 < bytes; i += 2) if (buf[i] && buf[i + 1] > m4) m4 = buf[i + 1];
        for (u32 i = 0; i < bytes; i++) if (buf[i] > m1) m1 = buf[i];
        meta = m4 | m1 << 16;
    }
    memcpy(s_up + s_up_size + off, buf, bytes);
    if (sh) memcpy(sh, buf, bytes);
    lk(&s_ec_lock);
    E->stamp = st; E->meta = meta; E->host = sh; E->id = ++s_ec_id; E->last_frame = now;
    __atomic_store_n(&E->state, (u8)EC_READY, __ATOMIC_RELEASE);
    ulk(&s_ec_lock);
    ECC(EC_C_SFILL);
    ec_fill_note(ft0);
    r->off = s_up_size + off; r->ent = (u32)e; r->meta = meta; r->pad = 0; r->host = sh;
    return 1;
}
static int api_ilookup(uint32_t ea, uint32_t bytes, uint32_t nidx, uint32_t flavor, rsx_edge_iref* r)
{
    if (!ec_on() || !bytes || !nidx || nidx > 65536u || !vm_base) return 0;
    const u32 now = s_frames;
    if (!s_lf) ECC(EC_C_IL);
    else {   /* (fe1) without the lock */
        ecc_tl(2, EC_C_IL);
        const int ef = ec_find_lf(ea, bytes, RSX_EDGE_K_IDX, nidx, flavor);
        u32 o, m; u8* h; u64 id;
        if (ef >= 0 && ec_hit_lf(ef, ea, bytes, RSX_EDGE_K_IDX, nidx, flavor, now, &o, &m, &h, &id) && h) {
            r->list = h; r->id = id; r->ent = (u32)ef; r->nidx = nidx;
            ecc_tl(3, EC_C_IHIT);
            return 1;
        }
    }
    lk(&s_ec_lock);
    int e = ec_find(ea, bytes, RSX_EDGE_K_IDX, nidx, flavor);
    if (e >= 0) {
        ec_ent* E = &s_ec[e];
        if (E->state == EC_NEG) {
            if ((int32_t)(now - E->born) < 0) { ulk(&s_ec_lock); ECC(EC_C_IBUSY); return 0; }
            ec_unhash((u32)e); ec_release((u32)e); e = -1;
        } else if (E->state != EC_READY) { ulk(&s_ec_lock); ECC(EC_C_IBUSY); return 0; }
        else {
            E->last_frame = now;
            const u64 st0 = E->stamp, id = E->id;
            r->list = E->host; r->id = id; r->ent = (u32)e; r->nidx = nidx;
            ulk(&s_ec_lock);
            u64 st = 0;
            if (rsx_wt_query(vm_base + ea, bytes, &st) && st == st0) { ECC(EC_C_IHIT); return 1; }
            ECC(EC_C_IINV);
            lk(&s_ec_lock);
            if (E->state == EC_READY && E->id == id) ec_kill((u32)e);
            e = ec_find(ea, bytes, RSX_EDGE_K_IDX, nidx, flavor);
            if (e >= 0) { ulk(&s_ec_lock); ECC(EC_C_IBUSY); return 0; }
        }
    }
    if (s_ec_idx_bytes + 2ull * nidx > EC_IDX_BUDGET) ec_evict(1, 0);
    if (s_ec_idx_bytes + 2ull * nidx > EC_IDX_BUDGET) { ulk(&s_ec_lock); ECC(EC_C_IFULL); return 0; }
    e = ec_new(ea, bytes, RSX_EDGE_K_IDX, nidx, flavor);
    if (e < 0) { ulk(&s_ec_lock); ECC(EC_C_IFULL); return 0; }
    ec_ent* E = &s_ec[e];
    E->state = EC_FILLING; E->born = now; E->last_frame = now; E->id = ++s_ec_id;
    const u64 id = E->id;
    ulk(&s_ec_lock);
    u64 st = 0;
    const uint64_t ft0 = ps3_ft_now();   /* (st1) */
    const int armed_ok = rsx_wt_arm(vm_base + ea, bytes, &st);
    ec_fill_note(ft0);
    if (!armed_ok) {
        lk(&s_ec_lock);
        if (E->state == EC_FILLING && E->id == id) { E->state = EC_NEG; E->born = now + EC_NEGF; }
        ulk(&s_ec_lock);
        return 0;
    }
    lk(&s_ec_lock);
    if (E->state != EC_FILLING || E->id != id) { ulk(&s_ec_lock); return 0; }
    E->stamp = st;
    ulk(&s_ec_lock);
    r->list = NULL; r->id = id; r->ent = (u32)e; r->nidx = nidx;
    return 2;
}
static int api_ifill(rsx_edge_iref* r, const uint8_t* be16, uint32_t nidx)
{
    if (!s_ec || r->ent >= EC_ENTS || nidx != r->nidx) return 0;
    u8* h = (u8*)malloc(2u * (size_t)nidx);
    if (!h) { api_iabandon(r); return 0; }
    memcpy(h, be16, 2u * (size_t)nidx);
    lk(&s_ec_lock);
    ec_ent* E = &s_ec[r->ent];
    if (E->state != EC_FILLING || E->id != r->id || E->nidx != nidx) { ulk(&s_ec_lock); free(h); return 0; }
    E->host = h; s_ec_idx_bytes += 2ull * nidx; E->last_frame = s_frames;
    __atomic_store_n(&E->state, (u8)EC_READY, __ATOMIC_RELEASE);
    ulk(&s_ec_lock);
    ECC(EC_C_IFILL);
    r->list = h;
    return 1;
}
static void api_iabandon(const rsx_edge_iref* r)
{
    if (!s_ec || r->ent >= EC_ENTS) return;
    lk(&s_ec_lock);
    ec_ent* E = &s_ec[r->ent];
    if (E->state == EC_FILLING && E->id == r->id) { ec_unhash(r->ent); ec_release(r->ent); ECC(EC_C_IAB); }
    ulk(&s_ec_lock);
}
static void api_cnote(uint32_t what, uint64_t n) { if (what < RSX_EDGE_N_N) __atomic_add_fetch(&s_ecn[what], n, __ATOMIC_RELAXED); }
static int api_sampled(void) { return api_mode() != 2 || __atomic_load_n(&s_chk_open, __ATOMIC_RELAXED); }
/* (fe1) part D: PS3RECOMP_EDGE_GPU_NATIVE (default 1; PS3_LIVEAB flips it) */
static int s_nat_want = 1;
static int api_native(void)
{
    const int lab = __atomic_load_n(&g_ps3_lab[PS3_LAB_EDGE_GPU_NATIVE], __ATOMIC_RELAXED);
    return lab >= 0 ? lab : s_nat_want;
}

uint64_t rsx_edge_gpu_submitting(void) { return __atomic_add_fetch(&s_sub_seq, 1, __ATOMIC_ACQ_REL); }
void rsx_edge_gpu_completed_seq(uint64_t seq)
{
    u64 d = __atomic_load_n(&s_done_seq, __ATOMIC_RELAXED);
    while (seq > d && !__atomic_compare_exchange_n(&s_done_seq, &d, seq, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) { }
}
void rsx_edge_gpu_use(const rsx_edge_seg* seg)
{
    if (!s_ec || !(seg->cflags & RSX_EDGE_CF_B)) return;
    const u64 next = __atomic_load_n(&s_sub_seq, __ATOMIC_ACQUIRE) + 1u;
    for (int k = 0; k < 3; k++) {
        const u32 e = seg->sent[k];
        if (e >= EC_ENTS) continue;
        u64 v = __atomic_load_n(&s_ec[e].last_sub, __ATOMIC_RELAXED);
        while (next > v && !__atomic_compare_exchange_n(&s_ec[e].last_sub, &v, next, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) { }
    }
}
const uint8_t* rsx_edge_gpu_ilist(const rsx_edge_seg* seg)
{
    if (!s_ec || !seg->nidx || seg->ient >= EC_ENTS) return NULL;
    const ec_ent* E = &s_ec[seg->ient];
    const u8 st = __atomic_load_n(&E->state, __ATOMIC_ACQUIRE);
    if ((st != EC_READY && st != EC_DEAD) || E->id != ((u64)seg->iid_hi << 32 | seg->iid_lo) || E->nidx < seg->nidx) return NULL;
    return E->host;
}
/* once a frame (rsx_edge_gpu_frame): the graveyard, a slice of the table for entries nobody asked for in a while,
 * FILLING index entries their segment never finished */
static void ec_frame(void)
{
    __atomic_add_fetch(&s_frames, 1u, __ATOMIC_RELEASE);
    if (!s_ec) return;
    lk(&s_ec_lock);
    ec_reap();
    const u32 now = s_frames;
    for (u32 n = 0; n < 1024u; n++) {
        const u32 e = s_ec_sweep; s_ec_sweep = (s_ec_sweep + 1u) & (EC_ENTS - 1u);
        ec_ent* E = &s_ec[e];
        if (E->state == EC_READY && now - E->last_frame >= EC_SWEEP && ec_safe(E) && ec_take(E, EC_SWEEP)) { ec_unhash(e); ec_release(e); ECC(EC_C_SWEPT); }
        else if (E->state == EC_FILLING && E->kind == RSX_EDGE_K_IDX && now - E->born >= 120u) { ec_unhash(e); ec_release(e); ECC(EC_C_IAB); }
        else if (E->state == EC_NEG && (int32_t)(now - E->born) >= 0) { ec_unhash(e); ec_release(e); }
    }
    ulk(&s_ec_lock);
}
static void ec_setup(const rsx_edge_mem* mem)
{
    const char* c = getenv("PS3RECOMP_EDGE_GPU_CACHE");
    s_ec_want = c && *c ? atoi(c) != 0 : 1;
    { const char* lf = getenv("PS3RECOMP_EDGE_GPU_LOCKFREE"); s_lf = lf && *lf ? atoi(lf) != 0 : 1; }   /* (fe1) */
    s_ec = (ec_ent*)calloc(EC_ENTS, sizeof *s_ec);
    s_ech = (u32*)calloc(EC_HASH, sizeof *s_ech);
    if (!s_ec || !s_ech) { free(s_ec); free((void*)s_ech); s_ec = NULL; s_ech = NULL; return; }
    for (u32 i = EC_ENTS; i-- > 0; ) { s_ec[i].link = s_ec_free; s_ec_free = i; }
    s_ecr = s_up + s_up_size; s_ecr_size = mem->cache_size & ~(EC_CHUNK - 1u);
    const int wt = rsx_wt_mode();
    s_ec_ok = s_ecr_size >= (8u << 20) && wt == 1;
    fprintf(stderr, "[edge-gpu] parts B + C (input caches): %s%s; stream cache %u MB, index lists up to %u MB; hits %s\n",
            !s_ec_ok ? "unavailable" : s_ec_want ? "on" : "off (PS3RECOMP_EDGE_GPU_CACHE=0: part A)",
            !s_ec_ok ? (wt != 1 ? " (needs rsx_wtrack on: PS3RECOMP_WTRACK=1)" : " (no cache region)") : "",
            s_ecr_size >> 20, (unsigned)(EC_IDX_BUDGET >> 20),
            s_lf ? "without the lock (PS3RECOMP_EDGE_GPU_LOCKFREE=1)" : "under the lock (PS3RECOMP_EDGE_GPU_LOCKFREE=0)");
}
static void ec_report(void)
{
    if (!s_ec) return;
    u64 c[EC_C_N], m[RSX_EDGE_N_N];
    for (int i = 0; i < EC_C_N; i++) c[i] = __atomic_exchange_n(&s_ecc[i], 0, __ATOMIC_RELAXED);
    for (int i = 0; i < RSX_EDGE_N_N; i++) m[i] = __atomic_exchange_n(&s_ecn[i], 0, __ATOMIC_RELAXED);
    u32 used, grave; u64 ib; u32 blocks = s_ecr_next >> 20;
    lk(&s_ec_lock); used = s_ec_used; grave = s_ec_ngrave; ib = s_ec_idx_bytes; ulk(&s_ec_lock);
    fprintf(stderr, "[edge-gpu] cache 5 s: streams %llu lookups, %llu hits, %llu filled, %llu invalidated (written), %llu not trackable, "
                    "%llu full, %llu busy; index lists %llu lookups, %llu hits, %llu filled, %llu invalidated, %llu abandoned, %llu busy, %llu full; "
                    "evicted %llu, swept %llu, reaped %llu; %u entries (%u dead), region %u MB of %u, lists %.1f MB; "
                    "module: B segments %llu, no plan %llu, late fetches %llu, DMA skipped %.1f MB, index work skipped %llu, lists made %llu",
            (unsigned long long)c[EC_C_SL], (unsigned long long)c[EC_C_SHIT], (unsigned long long)c[EC_C_SFILL],
            (unsigned long long)c[EC_C_SINV], (unsigned long long)c[EC_C_SNEG], (unsigned long long)c[EC_C_SFULL],
            (unsigned long long)c[EC_C_SBUSY], (unsigned long long)c[EC_C_IL], (unsigned long long)c[EC_C_IHIT],
            (unsigned long long)c[EC_C_IFILL], (unsigned long long)c[EC_C_IINV], (unsigned long long)c[EC_C_IAB],
            (unsigned long long)c[EC_C_IBUSY], (unsigned long long)c[EC_C_IFULL], (unsigned long long)c[EC_C_EVICT],
            (unsigned long long)c[EC_C_SWEPT], (unsigned long long)c[EC_C_REAP], used, grave, blocks, s_ecr_size >> 20, ib / 1e6,
            (unsigned long long)m[RSX_EDGE_N_PLAN_B], (unsigned long long)m[RSX_EDGE_N_NOPLAN], (unsigned long long)m[RSX_EDGE_N_LATE],
            m[RSX_EDGE_N_SKIPPED_BYTES] / 1e6, (unsigned long long)m[RSX_EDGE_N_IDX_SKIP], (unsigned long long)m[RSX_EDGE_N_IDX_FILL]);
    if (m[RSX_EDGE_N_NAT_JOBS] || m[RSX_EDGE_N_NAT_DECL] || m[RSX_EDGE_N_NAT_CHK])   /* (fe1) part D */
        fprintf(stderr, "; native loop: %llu jobs, %llu segments made, %llu passes left to the job, %llu claimed then handed to the job; "
                        "check: %llu segments compared, %llu differ, %llu raced, %llu label reads apart; ring free %llu compared, %llu differ",
                (unsigned long long)m[RSX_EDGE_N_NAT_JOBS], (unsigned long long)m[RSX_EDGE_N_NAT_SEG], (unsigned long long)m[RSX_EDGE_N_NAT_DECL],
                (unsigned long long)m[RSX_EDGE_N_NAT_REST], (unsigned long long)m[RSX_EDGE_N_NAT_CHK], (unsigned long long)m[RSX_EDGE_N_NAT_BAD],
                (unsigned long long)m[RSX_EDGE_N_NAT_RACE], (unsigned long long)m[RSX_EDGE_N_NAT_LABEL],
                (unsigned long long)m[RSX_EDGE_N_NAT_FREE_CHK], (unsigned long long)m[RSX_EDGE_N_NAT_FREE_BAD]);
    if (m[RSX_EDGE_N_NAT_TSC])
        fprintf(stderr, "; native loop TSC %.1f Mcycles (%.0f a job, %.0f a segment)", m[RSX_EDGE_N_NAT_TSC] / 1e6,
                m[RSX_EDGE_N_NAT_JOBS] ? (double)m[RSX_EDGE_N_NAT_TSC] / (double)m[RSX_EDGE_N_NAT_JOBS] : 0.0,
                m[RSX_EDGE_N_NAT_SEG] ? (double)m[RSX_EDGE_N_NAT_TSC] / (double)m[RSX_EDGE_N_NAT_SEG] : 0.0);
    if (m[RSX_EDGE_N_AUDIT_S] || m[RSX_EDGE_N_AUDIT_I])
        fprintf(stderr, "; audit (mode 2): streams %llu compared, %llu differ; index lists %llu compared, %llu differ",
                (unsigned long long)m[RSX_EDGE_N_AUDIT_S], (unsigned long long)m[RSX_EDGE_N_AUDIT_S_BAD],
                (unsigned long long)m[RSX_EDGE_N_AUDIT_I], (unsigned long long)m[RSX_EDGE_N_AUDIT_I_BAD]);
    fprintf(stderr, "\n");
}

static const rsx_edge_api s_api = {
    RSX_EDGE_API_VERSION, (uint32_t)sizeof(rsx_edge_api),
    api_mode, api_alloc, api_publish, api_clear, api_check, api_window, api_note,
    api_cache_on, api_sampled, api_stream, api_ilookup, api_ifill, api_iabandon, api_cnote,   /* (edge3) */
    api_odd, api_oddput,  /* (st1) */
    api_native            /* (fe1) */
};
_Static_assert(sizeof(rsx_edge_seg) == 128, "rsx_edge_seg is the compute pass's 128-byte job record");
const rsx_edge_api* rsx_edge_gpu_api(void) { return &s_api; }

/* ---- the engine's side ------------------------------------------------------ */
int rsx_edge_gpu_in_window(uint32_t key) { return s_tab && key >= s_win_lo && key < s_win_hi; }

int rsx_edge_gpu_find(uint32_t key, rsx_edge_seg* out)
{
    u32 slot;
    if (!key_slot(key, &slot)) return 0;
    const u32 e = __atomic_load_n(&s_tab[slot], __ATOMIC_ACQUIRE);
#ifdef ST1_ODD_DRAWCHECK   /* (st1) a verification build only: the kept segments' ring bytes at their first draw */
    if (!e) { odd_draw_check(key); return 0; }
#else
    if (!e) return 0;
#endif
    const rsx_edge_seg* r = &s_rec[e - 1u];
    const u32 s1 = __atomic_load_n(&r->serial, __ATOMIC_ACQUIRE);
    if (!s1) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
    memcpy(out, r, sizeof *out);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&r->serial, __ATOMIC_RELAXED) != s1 || out->key != key) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
    /* (edge3) a record with no upload (part B, unskinned: its streams are the cache's) has nothing to go stale */
    if (out->up_len && __atomic_load_n(&s_up_head, __ATOMIC_RELAXED) - out->up_end > s_up_size / 4u) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
    s_odd_last_ent = out->sent[0];   /* (st1) the odd draws' parity: the record's stream A */
    return 1;
}
uint64_t rsx_edge_gpu_upload_head(void) { return __atomic_load_n(&s_up_head, __ATOMIC_ACQUIRE); }
void rsx_edge_gpu_retire(uint64_t upto)
{
    u64 r = __atomic_load_n(&s_up_retired, __ATOMIC_RELAXED);
    while (upto > r && !__atomic_compare_exchange_n(&s_up_retired, &r, upto, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) { }
}
const uint8_t* rsx_edge_gpu_upload_base(void) { return s_up; }

uint32_t rsx_edge_gpu_take_checks(rsx_edge_seg* out, uint32_t max)
{
    if (!s_chk) return 0;
    lk(&s_chk_lock);
    const u32 n = s_chk_n < max ? s_chk_n : max;
    memcpy(out, s_chk, (size_t)n * sizeof *out);
    if (n < s_chk_n) memmove(s_chk, s_chk + n, (size_t)(s_chk_n - n) * sizeof *s_chk);
    s_chk_n -= n;
    ulk(&s_chk_lock);
    return n;
}
static u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u64 ulp_diff(u32 a, u32 b)
{
    const int64_t x = (a >> 31) ? -(int64_t)(a & 0x7FFFFFFFu) : (int64_t)a;
    const int64_t y = (b >> 31) ? -(int64_t)(b & 0x7FFFFFFFu) : (int64_t)b;
    return (u64)(x > y ? x - y : y - x);
}
static u32 fld(u32 w, int c) { return c == 0 ? (w & 0x7FFu) : c == 1 ? ((w >> 11) & 0x7FFu) : (w >> 22); }
static u32 fdiff(u32 a, u32 b, int c)
{
    const int bits = c == 2 ? 10 : 11;
    int x = (int)fld(a, c), y = (int)fld(b, c);
    if (x & (1 << (bits - 1))) x -= 1 << bits;
    if (y & (1 << (bits - 1))) y -= 1 << bits;
    return (u32)(x > y ? x - y : y - x);
}
void rsx_edge_gpu_check_result(const rsx_edge_seg* seg, const uint32_t* words)
{
    const u32 per = seg->outfmt == RSX_EDGE_OUT_F3_2CMP ? 5u : seg->outfmt == RSX_EDGE_OUT_F3_CMP ? 4u : 3u;   /* (fe1) */
    const u8* cpu = s_chkw + seg->o_cpu;   /* (32 MB of later checks before it is reused: ~6 checked frames) */
    u32 bad = 0;
    lk(&s_cs_lock);
    for (u32 v = 0; v < seg->nverts; v++)
        for (u32 k = 0; k < per; k++) {
            const u32 c = be32(cpu + 4u * (per * v + k)), g = words[per * v + k];
            s_cs.words[k]++;
            if (c == g) { s_cs.same[k]++; continue; }
            bad++;
            if (k < 3) { const u64 d = ulp_diff(c, g); if (d > s_cs.maxulp[k]) s_cs.maxulp[k] = d; }
            else for (int f = 0; f < 3; f++) { const u32 d = fdiff(c, g, f); if (d > s_cs.maxlsb[k - 3][f]) s_cs.maxlsb[k - 3][f] = d; }
            if (s_cs.shown < 12) {
                s_cs.shown++;
                fprintf(stderr, "[edge-gpu] check DIFF key 0x%08X n %u fmt %u flags 0x%03X nmat %u bits %u noff %08X: vertex %u word %u cpu %08X gpu %08X\n",
                        seg->key, seg->nverts, seg->outfmt, seg->flags, seg->nmat, seg->bits, seg->noff, v, k, c, g);
            }
        }
    s_cs.segs++; s_cs.verts += seg->nverts;
    if (!bad) s_cs.segs_same++;
    ulk(&s_cs_lock);
    /* PS3RECOMP_EDGE_GPU_DUMP=<dir>: the first 64 differing segments (record, inputs, matrices, the GPU's words) for
     * work/bench/edge2/segtest (the shader on them, off-line) */
    static int dump = -1; static const char* dir; static volatile u32 ndump;
    if (dump < 0) { dir = getenv("PS3RECOMP_EDGE_GPU_DUMP"); dump = dir && *dir; }
    if (bad && dump) {
        const u32 k = __atomic_fetch_add(&ndump, 1u, __ATOMIC_RELAXED);
        if (k < 64u) {
            char path[512]; snprintf(path, sizeof path, "%s/seg%03u.bin", dir, k);
            FILE* f = fopen(path, "wb");
            if (f && (seg->cflags & RSX_EDGE_CF_B)) {   /* (edge3) the streams from the cache: written as part A lays them out */
                const u32 n = seg->nverts, la = (9u * n + 15u) & ~15u, lb = (seg->flags & RSX_EDGE_F_TANGENT) ? (3u * n + 15u) & ~15u : 0u;
                const u32 lw = (seg->flags & 2u) ? ((seg->flags & 4u) ? 8u : 1u) * ((n + 3u) & ~3u) : 0u;
                rsx_edge_seg c = *seg; c.up_off = 0; c.o_a = 0; c.o_b = la; c.o_w = la + lb; c.up_len = la + lb + lw;
                const u32 mbytes = (seg->flags & 2u) ? seg->nmat * 48u : 0u, wbytes = per * n * 4u;
                c.o_m = c.up_len;
                const u32 hdr[4] = { 0x47534745u, c.up_len, mbytes, wbytes };
                static const u8 z[16];
                fwrite(hdr, 4, 4, f); fwrite(&c, sizeof c, 1, f);
                fwrite(s_up + seg->o_a, 1, 9u * n, f); fwrite(z, 1, la - 9u * n, f);
                if (lb) { fwrite(s_up + seg->o_b, 1, 3u * n, f); fwrite(z, 1, lb - 3u * n, f); }
                if (lw) fwrite(s_up + seg->o_w, 1, lw, f);
                if (mbytes) fwrite(s_up + seg->o_m, 1, mbytes, f);
                fwrite(words, 1, wbytes, f);
                fwrite(cpu, 1, wbytes, f);
                fclose(f);
                f = NULL;
            }
            if (f) {
                const u32 mbytes = (seg->flags & 2u) ? seg->nmat * 48u : 0u, wbytes = per * seg->nverts * 4u;
                const u32 hdr[4] = { 0x47534745u /* EGSG */, seg->up_len, mbytes, wbytes };
                fwrite(hdr, 4, 4, f); fwrite(seg, sizeof *seg, 1, f);
                fwrite(s_up + seg->up_off, 1, seg->up_len, f);
                if (mbytes) fwrite(s_up + (u32)(seg->up_off + seg->o_m), 1, mbytes, f);
                fwrite(words, 1, wbytes, f);
                fwrite(cpu, 1, wbytes, f);   /* the CPU's words (big-endian) */
                fclose(f);
            }
        }
    }
}

void rsx_edge_gpu_cmp_table(float* x2048, float* z1024)
{
    for (u32 i = 0; i < 2048u; i++) {
        const u8 w[4] = { 0, 0, (u8)(i >> 8), (u8)i };   /* big-endian word: x = i, y = z = 0 */
        float o[4];
        rsx_vertex_decode_element(RSX_VTX_TYPE_CMP32, 1, w, o);
        x2048[i] = o[0];
    }
    for (u32 i = 0; i < 1024u; i++) {
        const u32 word = i << 22;
        const u8 w[4] = { (u8)(word >> 24), (u8)(word >> 16), (u8)(word >> 8), (u8)word };
        float o[4];
        rsx_vertex_decode_element(RSX_VTX_TYPE_CMP32, 1, w, o);
        z1024[i] = o[2];
    }
}

void rsx_edge_gpu_setup(int (*edge_init)(void* user, rsx_edge_mem* mem), void* user)
{
    if (s_want >= 0) return;
    const char* e = getenv("PS3RECOMP_EDGE_GPU");
    s_want = e && *e ? atoi(e) : 0;
    if (s_want < 0 || s_want > 2) s_want = 0;
    const char* d = getenv("PS3RECOMP_EDGE_GPU_DBG");
    s_dbg_words = d && !strncmp(d, "words", 5);
    if (s_dbg_words && !s_want) s_want = 1;
    const char* ce = getenv("PS3RECOMP_EDGE_GPU_CHECK_EVERY");
    if (ce && *ce) s_chk_every = (u32)atoi(ce) ? (u32)atoi(ce) : 1u;
    if (!s_want) return;
    { const char* oe = getenv("PS3RECOMP_EDGE_GPU_ODD"); s_odd_on = oe && *oe == '1'; }   /* (st1) default off */
    { const char* ne = getenv("PS3RECOMP_EDGE_GPU_NATIVE"); s_nat_want = ne && *ne ? atoi(ne) : 1; if (s_nat_want < 0 || s_nat_want > 3) s_nat_want = 1; }   /* (fe1) */
    rsx_edge_mem mem; memset(&mem, 0, sizeof mem);
    if (!edge_init || !edge_init(user, &mem) || !mem.upload || mem.upload_size < (8u << 20)) {
        fprintf(stderr, "[edge-gpu] PS3RECOMP_EDGE_GPU=%d: the backend has no Edge compute path; the SPU path stays (mode 0)\n", s_want);
        return;
    }
    s_up = (u8*)mem.upload; s_up_size = mem.upload_size;
    ec_setup(&mem);   /* (edge3) parts B + C */
    s_rec = (rsx_edge_seg*)calloc(RSX_EDGE_RECS, sizeof *s_rec);
    if (s_want == 2) { s_chk = (rsx_edge_seg*)calloc(RSX_EDGE_CHECKQ, sizeof *s_chk); s_chkw = (u8*)malloc(RSX_EDGE_CHKW); }
    if (!s_rec || (s_want == 2 && (!s_chk || !s_chkw))) { fprintf(stderr, "[edge-gpu] out of memory: off\n"); return; }
    if (s_dbg_words) {   /* PS3RECOMP_EDGE_GPU_DBG=words:<lo>-<hi>: the window by hand (no module records) */
        const char* c = strchr(d, ':');
        if (c) { char* p = NULL; const u32 lo = (u32)strtoul(c + 1, &p, 16); const u32 hi = p && *p == '-' ? (u32)strtoul(p + 1, NULL, 16) : 0; api_window(lo, hi); }
    }
    s_chk_open = 1;
    __atomic_store_n(&g_rsx_edge_mode, s_want, __ATOMIC_RELEASE);
    fprintf(stderr, "[edge-gpu] mode %d (%s)%s: upload ring %u MB\n", s_want, s_want == 1 ? "the GPU makes Edge's vertices" : "check: both paths, compared",
            s_dbg_words ? ", DEBUG words (the draw engine copies the job's output)" : "", (unsigned)(s_up_size >> 20));
}
int rsx_edge_gpu_dbg_words(void) { return s_dbg_words; }
void* rsx_edge_gpu_alloc(uint32_t bytes, rsx_edge_seg* seg) { return api_alloc(bytes, seg); }

/* Mode 2: which frames are checked (PS3RECOMP_EDGE_GPU_CHECK_EVERY, default 30). */
static u64 s_rep_t0;
extern unsigned long long ps3_ms_now(void);   /* the engine's clock (every platform) */
__attribute__((noinline)) void rsx_edge_gpu_frame(void)
{
    if (__builtin_expect(!g_rsx_edge_mode, 1)) return;
    odd_frame_check();   /* (st1) PS3RECOMP_EDGE_GPU_ODD's check */
    ec_frame();   /* (edge3) */
    s_chk_frame++;
    __atomic_store_n(&s_chk_open, s_chk_every <= 1u || (s_chk_frame % s_chk_every) == 0u, __ATOMIC_RELAXED);
    const u64 t = ps3_ms_now();
    if (!s_rep_t0) { s_rep_t0 = t; return; }
    if (t - s_rep_t0 < 5000ull) return;
    s_rep_t0 = t;
    u64 c[RSX_EDGE_C_N];
    for (int i = 0; i < RSX_EDGE_C_N; i++) c[i] = __atomic_exchange_n(&s_cnt[i], 0, __ATOMIC_RELAXED);
    u64 nt[64]; for (int i = 0; i < 64; i++) nt[i] = __atomic_exchange_n(&s_note[i], 0, __ATOMIC_RELAXED);
    fprintf(stderr, "[edge-gpu] 5 s: alloc %llu (failed %llu), published %llu (outside the window %llu), cleared %llu; draws %llu (%llu vertices), "
                    "misses fmt %llu range %llu shape %llu stale %llu; foreign ring arrays fetched %llu; ring draws of CPU segments %llu, "
                    "skipped without binding 1 %llu; "
                    "dispatched %llu segs / %llu vertices, arena full %llu, dbg-words %llu; "
                    "cpu reasons", (unsigned long long)__atomic_exchange_n(&s_alloc_n, 0, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_exchange_n(&s_alloc_fail, 0, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_exchange_n(&s_pub_n, 0, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s_pub_out, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_exchange_n(&s_clear_n, 0, __ATOMIC_RELAXED),
            (unsigned long long)c[RSX_EDGE_C_DRAW], (unsigned long long)c[RSX_EDGE_C_DRAW_VERTS],
            (unsigned long long)c[RSX_EDGE_C_MISS_FMT], (unsigned long long)c[RSX_EDGE_C_MISS_RANGE],
            (unsigned long long)c[RSX_EDGE_C_MISS_SHAPE], (unsigned long long)c[RSX_EDGE_C_STALE],
            (unsigned long long)c[RSX_EDGE_C_FOREIGN],
            (unsigned long long)c[RSX_EDGE_C_RING_CPU], (unsigned long long)c[RSX_EDGE_C_NO_B1],
            (unsigned long long)c[RSX_EDGE_C_DISPATCH_SEGS], (unsigned long long)c[RSX_EDGE_C_DISPATCH_VERTS],
            (unsigned long long)c[RSX_EDGE_C_ARENA_FULL], (unsigned long long)c[RSX_EDGE_C_DBG_WORDS]);
    for (int i = 0; i < 32; i++) if (nt[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)nt[i]);
    { int any = 0; for (int i = 32; i < 64; i++) any |= nt[i] != 0;   /* (fe1) the native loop's reasons */
      if (any) { fprintf(stderr, "; native loop left to the job:"); for (int i = 32; i < 64; i++) if (nt[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)nt[i]); } }
    fprintf(stderr, "; index lists drawn %llu (%llu indexes), not the record's %llu, gone %llu\n",
            (unsigned long long)c[RSX_EDGE_C_IDX_DRAW], (unsigned long long)c[RSX_EDGE_C_IDX_IDX],
            (unsigned long long)c[RSX_EDGE_C_IDX_MISS], (unsigned long long)c[RSX_EDGE_C_IDX_GONE]);
    ec_report();   /* (edge3) */
#ifdef ST1_ODD_DRAWCHECK
    if (s_odd_on)
        fprintf(stderr, "[edge-gpu] odd draws' parity, at the draw: ring bytes = the job's PUT %llu, differ %llu\n",
                (unsigned long long)__atomic_exchange_n(&s_odd_dok, 0, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_exchange_n(&s_odd_dbad, 0, __ATOMIC_RELAXED));
#endif
    if (s_odd_on)   /* (st1) */
        fprintf(stderr, "[edge-gpu] odd draws' parity 5 s: meshes marked %llu (no stream entry %llu), %llu in the set; "
                        "segments kept on the SPU path %llu; at the frame's end their ring bytes = the job's PUT %llu, differ %llu (slots reused before: %llu)\n",
                (unsigned long long)__atomic_exchange_n(&s_odd_marks, 0, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_exchange_n(&s_odd_nomark, 0, __ATOMIC_RELAXED), (unsigned long long)odd_count(),
                (unsigned long long)__atomic_exchange_n(&s_odd_kept, 0, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_exchange_n(&s_odd_ok, 0, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_exchange_n(&s_odd_bad, 0, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_exchange_n(&s_odd_lost, 0, __ATOMIC_RELAXED));
    if (g_rsx_edge_mode == 2) {
        lk(&s_cs_lock);
        fprintf(stderr, "[edge-gpu] check: %llu segments (%llu all words equal), %llu vertices; sent %llu, dropped %llu; "
                        "words equal pos %llu/%llu %llu/%llu %llu/%llu cmp1 %llu/%llu cmp2 %llu/%llu; max ulp pos %llu %llu %llu; "
                        "max lsb cmp1 %u %u %u cmp2 %u %u %u\n",
                (unsigned long long)s_cs.segs, (unsigned long long)s_cs.segs_same, (unsigned long long)s_cs.verts,
                (unsigned long long)s_chk_sent, (unsigned long long)s_chk_drop,
                (unsigned long long)s_cs.same[0], (unsigned long long)s_cs.words[0], (unsigned long long)s_cs.same[1], (unsigned long long)s_cs.words[1],
                (unsigned long long)s_cs.same[2], (unsigned long long)s_cs.words[2], (unsigned long long)s_cs.same[3], (unsigned long long)s_cs.words[3],
                (unsigned long long)s_cs.same[4], (unsigned long long)s_cs.words[4],
                (unsigned long long)s_cs.maxulp[0], (unsigned long long)s_cs.maxulp[1], (unsigned long long)s_cs.maxulp[2],
                s_cs.maxlsb[0][0], s_cs.maxlsb[0][1], s_cs.maxlsb[0][2], s_cs.maxlsb[1][0], s_cs.maxlsb[1][1], s_cs.maxlsb[1][2]);
        ulk(&s_cs_lock);
    }
}
