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
static volatile u64 s_note[16];            /* the module's reasons (rsx_edge_api.note) */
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

void rsx_edge_gpu_count(int which, uint64_t n)
{
    if (which >= 0 && which < RSX_EDGE_C_N) __atomic_add_fetch(&s_cnt[which], n, __ATOMIC_RELAXED);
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
static void api_note(uint32_t reason) { if (reason < 16u) __atomic_add_fetch(&s_note[reason], 1, __ATOMIC_RELAXED); }

static const rsx_edge_api s_api = {
    RSX_EDGE_API_VERSION, (uint32_t)sizeof(rsx_edge_api),
    api_mode, api_alloc, api_publish, api_clear, api_check, api_window, api_note
};
const rsx_edge_api* rsx_edge_gpu_api(void) { return &s_api; }

/* ---- the engine's side ------------------------------------------------------ */
int rsx_edge_gpu_in_window(uint32_t key) { return s_tab && key >= s_win_lo && key < s_win_hi; }

int rsx_edge_gpu_find(uint32_t key, rsx_edge_seg* out)
{
    u32 slot;
    if (!key_slot(key, &slot)) return 0;
    const u32 e = __atomic_load_n(&s_tab[slot], __ATOMIC_ACQUIRE);
    if (!e) return 0;
    const rsx_edge_seg* r = &s_rec[e - 1u];
    const u32 s1 = __atomic_load_n(&r->serial, __ATOMIC_ACQUIRE);
    if (!s1) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
    memcpy(out, r, sizeof *out);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&r->serial, __ATOMIC_RELAXED) != s1 || out->key != key) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
    if (__atomic_load_n(&s_up_head, __ATOMIC_RELAXED) - out->up_end > s_up_size / 4u) { rsx_edge_gpu_count(RSX_EDGE_C_STALE, 1); return 0; }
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
    const u32 per = seg->outfmt == RSX_EDGE_OUT_F3_2CMP ? 5u : 3u;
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
    rsx_edge_mem mem; memset(&mem, 0, sizeof mem);
    if (!edge_init || !edge_init(user, &mem) || !mem.upload || mem.upload_size < (8u << 20)) {
        fprintf(stderr, "[edge-gpu] PS3RECOMP_EDGE_GPU=%d: the backend has no Edge compute path; the SPU path stays (mode 0)\n", s_want);
        return;
    }
    s_up = (u8*)mem.upload; s_up_size = mem.upload_size;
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
    s_chk_frame++;
    __atomic_store_n(&s_chk_open, s_chk_every <= 1u || (s_chk_frame % s_chk_every) == 0u, __ATOMIC_RELAXED);
    const u64 t = ps3_ms_now();
    if (!s_rep_t0) { s_rep_t0 = t; return; }
    if (t - s_rep_t0 < 5000ull) return;
    s_rep_t0 = t;
    u64 c[RSX_EDGE_C_N];
    for (int i = 0; i < RSX_EDGE_C_N; i++) c[i] = __atomic_exchange_n(&s_cnt[i], 0, __ATOMIC_RELAXED);
    u64 nt[16]; for (int i = 0; i < 16; i++) nt[i] = __atomic_exchange_n(&s_note[i], 0, __ATOMIC_RELAXED);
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
    for (int i = 0; i < 16; i++) if (nt[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)nt[i]);
    fprintf(stderr, "\n");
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
