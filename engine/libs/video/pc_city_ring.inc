/* pc_city_ring.inc -- the way of the city's geometry from the registry's worker to the graphics card: a ring of host memory and
 * the list of the copies out of it (PS3_PC_CITY; included by pc_city_vk.inc, and by tests/test_pc_city_ring.c, which has no
 * Vulkan and no game).
 *
 * THREADS. cv_write, cv_done: the registry's worker. The rest: the presenting thread. What both touch is under s_cv.lk; the
 * worker gives the lock away while it copies (CV_GAP), and nothing it saw before that is true behind it: the presenting
 * thread may have swapped the two lists (the other one starts as NULL), taken from the ring, or stopped the city. */
#ifndef CV_GAP
#define CV_GAP() ((void)0)          /* the test's: the lock is given away here */
#define CV_REALLOC realloc
#endif

/* n bytes of it, whole; keep: what must stay free behind them. ~0 = no room now. Locked. */
static u64 cv_ring_take(u64 n, u64 keep)
{
    const u64 size = s_cv.ring.size;
    u64 at = (s_cv.head + 15u) & ~15ull;
    if (at % size + n > size) at += size - at % size;
    if (n > size || at + n + keep > s_cv.tail + size) return ~0ull;
    s_cv.head = at + n;
    return at;
}
/* Room for one more copy in the list being filled? Locked, and to be asked every time the lock was taken. */
static int cv_in_room(void)
{
    if (s_cv.nin == s_cv.capin) {
        const u32 nc = s_cv.capin ? 2u * s_cv.capin : 256u;
        cv_copy* q = (cv_copy*)CV_REALLOC(s_cv.in, nc * sizeof *q);
        if (!q) return 0;
        s_cv.in = q; s_cv.capin = nc;
    }
    return 1;
}
/* the registry's worker (one thread): geometry for the vertex (0) or index (1) buffer */
static int cv_write(void* user, int index, uint64_t offset, const void* src, uint32_t bytes, uint64_t* ticket)
{
    (void)user;
    city_lock_take(&s_cv.lk);
    u64 at = ~0ull;
    if (s_cv.state > 0 && bytes && offset + bytes <= s_cv.buf[index ? CV_IDX : CV_VTX].size) {
        if (cv_in_room()) at = cv_ring_take(bytes, CV_KEEP);
        if (at != ~0ull) s_cv.busy = at;
    }
    city_lock_give(&s_cv.lk);
    if (at == ~0ull) return 0;
    memcpy((u8*)s_cv.ring.ptr + at % s_cv.ring.size, src, bytes);
    CV_GAP();
    city_lock_take(&s_cv.lk);
    const int room = cv_in_room();                      /* again: cv_upload may have swapped the lists meanwhile, and the other one starts as NULL */
    if (room) {
        if (!s_cv.nin) s_cv.first = at;
        s_cv.in[s_cv.nin++] = (cv_copy){ (u8)(index ? CV_IDX : CV_VTX), at % s_cv.ring.size, offset, bytes };
        *ticket = ++s_cv.seq;
    }                                                   /* (no memory: its bytes of the ring come back with the next mark) */
    s_cv.busy = ~0ull;
    city_lock_give(&s_cv.lk);
    return room;
}
static int cv_done(void* user, uint64_t ticket) { (void)user; return __atomic_load_n(&s_cv.done_seq, __ATOMIC_ACQUIRE) >= ticket; }

/* what the worker has brought: n copies, the caller's until its next call; they are all there once done_seq is *seq */
static const cv_copy* cv_in_swap(u32* n, u64* seq)
{
    city_lock_take(&s_cv.lk);
    cv_copy* const q = s_cv.in; const u32 cap = s_cv.capin;
    *n = s_cv.nin; *seq = s_cv.seq;
    s_cv.in = s_cv.out; s_cv.capin = s_cv.capout; s_cv.nin = 0; s_cv.out = q; s_cv.capout = cap;
    city_lock_give(&s_cv.lk);
    return q;
}
/* Frame `serial` reads of the ring what lies in front of here: of the bytes being copied just now, and of the copies that came
 * in since the swap. Those are a later frame's, and nobody knows how much later: it may fail to begin. */
static void cv_ring_mark(u32 serial)
{
    city_lock_take(&s_cv.lk);
    const u32 m = s_cv.m1 % (CV_RING * 2u);
    s_cv.mark[m].head = s_cv.nin ? s_cv.first : s_cv.busy != ~0ull ? s_cv.busy : s_cv.head; s_cv.mark[m].serial = serial; s_cv.m1++;
    city_lock_give(&s_cv.lk);
}
/* frames that are over give their part back; the copies waiting now */
static u32 cv_ring_age(u32 now)
{
    city_lock_take(&s_cv.lk);
    while (s_cv.m0 != s_cv.m1 && now - s_cv.mark[s_cv.m0 % (CV_RING * 2u)].serial >= CV_RING) s_cv.tail = s_cv.mark[s_cv.m0++ % (CV_RING * 2u)].head;
    const u32 nin = s_cv.nin;
    city_lock_give(&s_cv.lk);
    return nin;
}
/* the end: nothing goes in any more. 1 = the worker is still copying, ask again */
static int cv_ring_close(void)
{
    city_lock_take(&s_cv.lk);
    s_cv.state = -1;
    const int busy = s_cv.busy != ~0ull && s_cv.ring.ptr;
    city_lock_give(&s_cv.lk);
    return busy;
}
