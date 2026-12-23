/* (prep-ahead, GitHub #171, 2026-12-08) PS3_PC_PREP_AHEAD (default 1; 0 = before): work for a list draw done before
 * the draw thread meets it. Included by rsx_draw_engine.c after eng_hash_span.
 *
 * At every camera cut and when a busy view opens, the draw thread (rsx_exec) spent one 25-60 ms frame on the draws it
 * had no objects for: each went the engine's whole way -- among the rest, the guest indices decoded into references
 * (dc_decode_indices), their range found and the triangle list's indices made from it (rsx_vertex_remap_build_range),
 * written out (rsx_draw_engine_write_topology_indices). Those three passes read only the index bytes, and a native
 * list's draw names its index array itself (PCR_OP_DRAW: offset, format, count) -- final when the job submits the list.
 *
 *  1. Index lists made ahead. rsx_pcr_list_submit (the SPU job worker) hands every plain draw's (offset, format,
 *     count) to one background thread, which maps the run, hashes its bytes (the index cache's hash), decodes it once
 *     and keeps a record: the raw range [lo, hi] and the triangle list (index - lo, u32) -- what the range remap and
 *     the topology writer would make. A record is immutable once published; a newer one replaces it and the old is
 *     freed four frames later (the draw thread uses one within one draw). Memory: its own size classes (never handed
 *     back to the process heap mid-game: GitHub #171's heap-lock waits), at most PP_BYTES_MAX live.
 *     The draw thread, on the whole way of a single-run indexed draw (dc_fetch), looks the run up: the record's hash
 *     must equal the bytes' hash now (the index cache's own when it made one, else hashed here: one read pass) and
 *     the restart index must be outside [lo, hi]; then the references are the run lo..hi and the topology writer
 *     copies the record's list. Anything else (no record yet, bytes changed, a restart value inside the range, a
 *     range wider than the count, more than one run) is the old way, which stays the fallback.
 *  2. Objects kept longer. The vertex and index caches dropped a resident buffer 60 frames (1 s) after its last draw
 *     (15 when the table was 5/8 full): a cutscene cutting back to a shot, or the camera turning back at a tower top,
 *     made every one again (the whole way twice: a buffer is made at the second sighting) and the native executor's
 *     objects with them. Now kept PP_KEEP frames while the caches are under 3/4 of their byte budgets and fewer than
 *     PP_KEEP_BUFS buffers live (the backend has 131,072 handles); the tables take twice the RAM share so they stay
 *     under the 5/8 mark. Both still verify their bytes on every use, as before.
 * Counted in the [pcr-native] 600-frame line (prep-ahead: ...).
 *
 * What does NOT move (inputs not final at submit): the vertex side (the layout comes from the vertex program and
 * format registers the FIFO may set before the list runs; the vertex cache's key and spans need it), materials
 * (pipelines, textures, programs: the backend's objects, made on this thread), the native executor's objects
 * themselves (they hold the engine caches' entries, which only the draw thread may touch). */

extern int g_pcr_in_list;          /* rsx_draw_engine.c: the draw being run is a native list's */
#define PP_TAB_N      (1u << 18)       /* record slots (2 MB of pointers) */
#define PP_WIN        16u              /* probe window */
#define PP_RING_N     (1u << 16)       /* draws waiting for the thread */
#define PP_BYTES_MAX  (256ull << 20)   /* live records */
#define PP_RECHECK    30u              /* a record met again within this many frames is not hashed again */
#define PP_KEEP       900u             /* (2) cache buffers kept this many frames since their last draw (was 60) */
#define PP_KEEP_BUFS  65536u           /* ... while fewer buffers than this live in both caches */
#define PP_IC_SEED    0x2B992DDFA23249D6ull   /* eng_ic_probe's hash seed: one run hashes the same */

static int s_pp_on = -1;
static inline int pp_on(void)
{
    if (__builtin_expect(s_pp_on < 0, 0)) {
        const char* e = getenv("PS3_PC_PREP_AHEAD");
        const int on = !(e && *e == '0');
        int was = -1;
        if (__atomic_compare_exchange_n(&s_pp_on, &was, on, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            fprintf(stderr, "[pcr-native] prep-ahead (PS3_PC_PREP_AHEAD): %s -- list draws' index lists made at submit on a"
                    " background thread; cache buffers kept %u frames\n", on ? "on" : "OFF", on ? PP_KEEP : 60u);
    }
    return s_pp_on;
}

typedef struct pp_rec {
    const u8* run;          /* the index bytes (host pointer) */
    u32 count;              /* indices */
    u8 is_u32, ok;          /* ok: rangeable (hi - lo < count); 0: a record that says "the old way" */
    u8 stale;               /* the draw thread found other bytes (the thread hashes again at the next sighting) */
    u8 cls;                 /* size class */
    u32 lo, hi;             /* the raw indices' range */
    u32 seen;               /* the frame the thread last met it (thread only) */
    u64 hash;               /* eng_hash_span(run, bytes, PP_IC_SEED) */
    u32 map[];              /* ok: index - lo, count entries (the triangle list for TRIANGLES) */
} pp_rec;

static pp_rec** s_pp_tab;                     /* published records (atomic pointers) */
static struct { u32 off, fmt, n; } s_pp_ring[PP_RING_N];
static u32 s_pp_rh, s_pp_rt;                  /* ring head (write), tail (read); under s_pp_lk */
static int s_pp_started;
static pthread_mutex_t s_pp_lk = PTHREAD_MUTEX_INITIALIZER;
/* The thread sleeps until a list brings work (a wake signal, not a 1 ms nap: an idle thread waking 1000 times a second
 * costs weak CPUs); every 100 ms it wakes anyway for its reclaim and sweep. */
#ifdef _WIN32
static void* s_pp_ev;
static void pp_wake(void) { if (s_pp_ev) SetEvent(s_pp_ev); }
static void pp_idle(void)
{
    if (s_pp_ev) WaitForSingleObject(s_pp_ev, 100u);
    else usleep(1000);
}
#else
static pthread_cond_t s_pp_cv = PTHREAD_COND_INITIALIZER;
static void pp_wake(void) { pthread_mutex_lock(&s_pp_lk); pthread_cond_signal(&s_pp_cv); pthread_mutex_unlock(&s_pp_lk); }
static void pp_idle(void)
{
    pthread_mutex_lock(&s_pp_lk);
    if (s_pp_rh == s_pp_rt) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&s_pp_cv, &s_pp_lk, &ts);
    }
    pthread_mutex_unlock(&s_pp_lk);
}
#endif
static u64 s_pp_bytes;                        /* live record bytes (thread only) */
/* counters: draw thread [0] prepared found, [1] made here (no record), [2] stale, [3] not usable (range / restart / ok=0),
 * [4] cache buffers drawn again after more than 60 frames (kept by (2)); thread [5] records made, [6] dropped
 * (ring full), [7] refused (memory cap), [8] lists scanned */
static u64 s_pp_st[9];

/* ---- the thread's memory: power-of-two classes (256 B .. 64 MB), free blocks kept ---------------------------- */
#define PP_CLS_MIN 8u
#define PP_CLS_MAX 26u
static void* s_pp_free[PP_CLS_MAX + 1u];     /* singly linked through the block's first word */
static void* pp_alloc(size_t bytes, u8* cls)
{
    u32 c = PP_CLS_MIN;
    while (c <= PP_CLS_MAX && ((size_t)1 << c) < bytes) c++;
    if (c > PP_CLS_MAX) return NULL;
    void* b = s_pp_free[c];
    if (b) s_pp_free[c] = *(void**)b;
    else b = malloc((size_t)1 << c);
    if (b) { *cls = (u8)c; s_pp_bytes += (u64)1 << c; }
    return b;
}
static void pp_release(pp_rec* r)
{
    s_pp_bytes -= (u64)1 << r->cls;
    *(void**)r = s_pp_free[r->cls]; s_pp_free[r->cls] = r;
}
/* retired records: freed once the draw thread is four frames past (it holds one only within a draw) */
static struct { pp_rec* r; u32 f; }* s_pp_ret;
static u32 s_pp_ret_n, s_pp_ret_cap;
static inline u32 pp_frame(void) { return __atomic_load_n(&g.frames, __ATOMIC_RELAXED); }
static void pp_retire(pp_rec* r)
{
    if (s_pp_ret_n == s_pp_ret_cap) {
        const u32 nc = s_pp_ret_cap ? s_pp_ret_cap * 2u : 4096u;
        void* n = realloc(s_pp_ret, (size_t)nc * sizeof *s_pp_ret);
        if (!n) return;   /* leaked rather than freed early */
        s_pp_ret = n; s_pp_ret_cap = nc;
    }
    s_pp_ret[s_pp_ret_n].r = r; s_pp_ret[s_pp_ret_n].f = pp_frame(); s_pp_ret_n++;
}
static void pp_reclaim(void)
{
    const u32 now = pp_frame();
    u32 k = 0;
    for (u32 i = 0; i < s_pp_ret_n; i++) {
        if ((u32)(now - s_pp_ret[i].f) >= 4u) pp_release(s_pp_ret[i].r);
        else s_pp_ret[k++] = s_pp_ret[i];
    }
    s_pp_ret_n = k;
}

static inline u32 pp_slot(const u8* run, u32 count, int is_u32)
{
    u64 h = ((u64)(uintptr_t)run * 0x9E3779B97F4A7C15ull) ^ ((u64)count << 1 | (u64)is_u32) * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 29;
    return (u32)h & (PP_TAB_N - 1u);
}
/* the draw thread: the record for these bytes, or NULL */
static const pp_rec* pp_find(const u8* run, u32 count, int is_u32)
{
    if (!s_pp_tab) return NULL;
    u32 p = pp_slot(run, count, is_u32);
    for (u32 i = 0; i < PP_WIN; i++, p = (p + 1u) & (PP_TAB_N - 1u)) {
        const pp_rec* r = __atomic_load_n(&s_pp_tab[p], __ATOMIC_ACQUIRE);
        if (r && r->run == run && r->count == count && r->is_u32 == (u8)is_u32) return r;
    }
    return NULL;
}

/* the thread: one draw's index run */
static void pp_prep_one(u32 off, u32 fmt, u32 count)
{
    const int is_u32 = ((fmt >> 4) & 0xFFu) == 0;
    const u32 esz = is_u32 ? 4u : 2u;
    if (!count || count > (1u << 22) || (u64)off + (u64)count * esz > 0x100000000ull) return;
    const u32 bytes = count * esz;
    const u8* run = eng_guest_ptr(NULL, (fmt & 0xFu) ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL, off, bytes);
    if (!run) return;
    const u32 now = pp_frame();
    u32 p = pp_slot(run, count, is_u32), at = ~0u, victim = ~0u, empty = ~0u;
    pp_rec* old = NULL;
    for (u32 i = 0; i < PP_WIN; i++, p = (p + 1u) & (PP_TAB_N - 1u)) {
        pp_rec* r = s_pp_tab[p];   /* this thread is the only writer */
        if (!r) { if (empty == ~0u) empty = p; continue; }
        if (r->run == run && r->count == count && r->is_u32 == (u8)is_u32) { old = r; at = p; break; }
        if (victim == ~0u || (u32)(now - r->seen) > (u32)(now - s_pp_tab[victim]->seen)) victim = p;
    }
    if (old && !__atomic_load_n(&old->stale, __ATOMIC_RELAXED) && (u32)(now - old->seen) < PP_RECHECK) { old->seen = now; return; }
    const u64 h = eng_hash_span(run, bytes, PP_IC_SEED);
    if (old && old->hash == h) { old->seen = now; __atomic_store_n(&old->stale, 0, __ATOMIC_RELAXED); return; }
    if (s_pp_bytes > PP_BYTES_MAX) { s_pp_st[7]++; return; }
    /* decode once: the range, then the list relative to it */
    u32 lo = ~0u, hi = 0;
    if (is_u32) for (u32 i = 0; i < count; i++) { u32 v; memcpy(&v, run + 4u * i, 4); v = __builtin_bswap32(v); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    else        for (u32 i = 0; i < count; i++) { u16 v; memcpy(&v, run + 2u * i, 2); v = __builtin_bswap16(v); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    const int ok = (u64)hi - lo + 1u <= count;
    u8 cls = 0;
    pp_rec* r = (pp_rec*)pp_alloc(sizeof(pp_rec) + (ok ? (size_t)count * 4u : 0u), &cls);
    if (!r) { s_pp_st[7]++; return; }
    r->run = run; r->count = count; r->is_u32 = (u8)is_u32; r->ok = (u8)ok; r->stale = 0; r->cls = cls;
    r->lo = lo; r->hi = hi; r->seen = now; r->hash = h;
    if (ok) {
        if (is_u32) for (u32 i = 0; i < count; i++) { u32 v; memcpy(&v, run + 4u * i, 4); r->map[i] = __builtin_bswap32(v) - lo; }
        else        for (u32 i = 0; i < count; i++) { u16 v; memcpy(&v, run + 2u * i, 2); r->map[i] = (u32)__builtin_bswap16(v) - lo; }
        /* the bytes moved under the decode (a job writing them now): not kept */
        if (eng_hash_span(run, bytes, PP_IC_SEED) != h) { pp_release(r); return; }
    }
    if (at == ~0u) at = empty != ~0u ? empty : victim;
    if (at == ~0u) { pp_release(r); return; }
    pp_rec* prev = __atomic_exchange_n(&s_pp_tab[at], r, __ATOMIC_ACQ_REL);
    if (prev) pp_retire(prev);
    s_pp_st[5]++;
}
/* the thread: a slice of the table a round, records nobody met for long (or any, over the cap) out */
static u32 s_pp_sweep;
static void pp_sweep(void)
{
    const u32 now = pp_frame();
    /* a record only has to bridge submit -> draw (and keep its run's next check cheap): 10 s unmet, 2 s near the cap */
    const u32 age = s_pp_bytes > PP_BYTES_MAX / 4u * 3u ? 120u : 600u;
    for (u32 i = 0; i < 2048u; i++, s_pp_sweep = (s_pp_sweep + 1u) & (PP_TAB_N - 1u)) {
        pp_rec* r = s_pp_tab[s_pp_sweep];
        if (r && (u32)(now - r->seen) > age) { __atomic_store_n(&s_pp_tab[s_pp_sweep], (pp_rec*)NULL, __ATOMIC_RELEASE); pp_retire(r); }
    }
}
#ifdef _WIN32
static void __cdecl pp_thread(void* arg)
#else
static void* pp_thread(void* arg)
#endif
{
    (void)arg;
    static struct { u32 off, fmt, n; } batch[4096];
    for (;;) {
        if (__atomic_load_n(&s_pp_rh, __ATOMIC_ACQUIRE) == __atomic_load_n(&s_pp_rt, __ATOMIC_RELAXED)) {
            pp_idle();
            pp_reclaim();
            pp_sweep();
            continue;
        }
        pthread_mutex_lock(&s_pp_lk);
        u32 n = 0;
        while (s_pp_rt != s_pp_rh && n < 4096u) { batch[n].off = s_pp_ring[s_pp_rt].off; batch[n].fmt = s_pp_ring[s_pp_rt].fmt;
                                                  batch[n].n = s_pp_ring[s_pp_rt].n; n++; s_pp_rt = (s_pp_rt + 1u) & (PP_RING_N - 1u); }
        pthread_mutex_unlock(&s_pp_lk);
        for (u32 i = 0; i < n; i++) pp_prep_one(batch[i].off, batch[i].fmt, batch[i].n);
        pp_reclaim();
        pp_sweep();
    }
#ifndef _WIN32
    return NULL;
#endif
}
static void pp_start(void)
{
    int z = 0;
    if (!__atomic_compare_exchange_n(&s_pp_started, &z, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    pp_rec** t = (pp_rec**)calloc(PP_TAB_N, sizeof *t);
    if (!t) { s_pp_on = 0; return; }
    __atomic_store_n(&s_pp_tab, t, __ATOMIC_RELEASE);
#ifdef _WIN32
    s_pp_ev = CreateEventA(NULL, 0, 0, NULL);   /* auto-reset */
    if (_beginthread(pp_thread, 0, NULL) == (uintptr_t)-1L) s_pp_on = 0;
#else
    pthread_t th;
    if (pthread_create(&th, NULL, pp_thread, NULL) == 0) pthread_detach(th); else s_pp_on = 0;
#endif
}

static void pp_push(u32 (*loc)[3], u32 k)
{
    u32 dropped = 0;
    pthread_mutex_lock(&s_pp_lk);
    for (u32 i = 0; i < k; i++) {
        const u32 nh = (s_pp_rh + 1u) & (PP_RING_N - 1u);
        if (nh == s_pp_rt) { dropped = k - i; break; }
        s_pp_ring[s_pp_rh].off = loc[i][0]; s_pp_ring[s_pp_rh].fmt = loc[i][1]; s_pp_ring[s_pp_rh].n = loc[i][2]; s_pp_rh = nh;
    }
    pthread_mutex_unlock(&s_pp_lk);
    if (k > dropped) pp_wake();
    if (dropped) __atomic_fetch_add(&s_pp_st[6], dropped, __ATOMIC_RELAXED);
}
/* rsx_pcr_lists.c, on the submitting worker: the list's plain draws (a skinned or owned-mesh draw's indices are not
 * the guest's array) to the thread. A full ring drops the rest (the draw thread then makes them, as before). */
void rsx_pcr_prep_draws(const u32 (*loc)[3], u32 n)   /* (native/lists) a list whose producer kept its draws */
{
    if (!pp_on() || s_guest_reader || !n) return;
    if (__builtin_expect(!__atomic_load_n(&s_pp_started, __ATOMIC_ACQUIRE), 0)) pp_start();
    if (!__atomic_load_n(&s_pp_tab, __ATOMIC_ACQUIRE)) return;
    pp_push((u32 (*)[3])loc, n);
    __atomic_fetch_add(&s_pp_st[8], 1, __ATOMIC_RELAXED);
}
void rsx_pcr_prep_note(const u32* ops, u32 nwords)
{
    if (!pp_on() || s_guest_reader) return;
    if (__builtin_expect(!__atomic_load_n(&s_pp_started, __ATOMIC_ACQUIRE), 0)) pp_start();
    if (!__atomic_load_n(&s_pp_tab, __ATOMIC_ACQUIRE)) return;
    u32 loc[256][3];
    u32 k = 0;
    int special = 0;
    const u32* w = ops; const u32* end = ops + nwords;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, n = h & 0xFFFFFFu;
        if (w + n > end || op == PCR_OP_END) break;
        if (op == PCR_OP_SKIN || op == PCR_OP_MESH || op == PCR_OP_POSE) special = 1;
        else if (op == PCR_OP_DRAW) {
            if (n >= 3 && !special && w[2]) { loc[k][0] = w[0]; loc[k][1] = w[1]; loc[k][2] = w[2]; k++; }
            special = 0;
        }
        w += n;
        if (k == 256u) { pp_push(loc, k); k = 0; }
    }
    if (k) pp_push(loc, k);
    __atomic_fetch_add(&s_pp_st[8], 1, __ATOMIC_RELAXED);
}

/* (2) the caches' keep window for a resident buffer (eng_cache_sweep) */
static u32 s_vc_nb, s_ic_nb;   /* resident buffers in the vertex / index cache */
static inline u32 pp_keep(u32 old_keep, u64 bytes, u64 budget)
{
    if (old_keep < 60u || !pp_on() || bytes > budget / 4u * 3u || s_vc_nb + s_ic_nb >= PP_KEEP_BUFS) return old_keep;
    return PP_KEEP;
}

/* rsx_pcr_lists.c's [pcr-native] line: per frame over the last 600 */
void rsx_pcr_prep_counts(double* out, double frames)
{
    static u64 p[9];
    u64 c[9];
    for (int i = 0; i < 9; i++) c[i] = __atomic_load_n(&s_pp_st[i], __ATOMIC_RELAXED);
    for (int i = 0; i < 9; i++) out[i] = (double)(c[i] - p[i]) / frames;
    out[9] = (double)__atomic_load_n(&s_pp_bytes, __ATOMIC_RELAXED) / 1048576.0;
    out[10] = (double)(s_vc_nb + s_ic_nb);
    memcpy(p, c, sizeof p);
}
