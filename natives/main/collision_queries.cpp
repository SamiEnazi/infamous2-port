/* S6's job kicks and the query drain as PC code (physics_s6.h says what and why): the collision-query kick 0x298FF4,
 * the query drain 0x29A8EC, the physics body-job kick 0x4BB2D0, and the stream poll 0x1E2810.
 *
 * The kicks are the game's, word for word: the same pool node, the same bump allocation of the query record (an lwarx /
 * stwcx. add on the physics object's word +0xF8, which the job 220 itself bumps too: the lift's reservation protocol
 * here), the same ring allocation (0x38ACAC), description and queue push (0x38B644), the same token bytes; only the
 * flush (0x38AC78) waits for every n-th job or for the drain / the end of 0x4B902C's kick loop. Nothing here computes
 * a float: the record's 64 bytes of query shape and the physics settings are copied as they are. */
#include <stdio.h>
#include <stdlib.h>

#include "physics_s6.h"
#include "pc_physics.h"
#include "main3_stats.h"

namespace game {
namespace {

enum : uint32_t {
    kRingAlloc = 0x0038ACAC, kQueuePush = 0x0038B644, kFlush = 0x0038AC78, kTokenWait = 0x0038B43C, kMemcpy = 0x00626900,
    kGrowPool = 0x004E8198, kPushBlock = 0x004CF5A4, kPopBlock = 0x004CF884, kAllocVia = 0x004CF4E4, kRequery = 0x0029A6A4,
};
/* the table-of-contents words these functions read (v1.04 EBOOT; r2-relative in the game, fixed for the main module) */
static const Addr kQueryManagerAt = 0x009A8C74;   /* -> -> the queries' job manager (0x298FF4: [0x9B0C5C - 0x7FE8]) */
static const Addr kQueryCodeAt = 0x009A8C60;      /* -> job 220's {code, high} (0x298FF4: [0x9B0C5C - 0x7FFC]) */
static const Addr kIteratorsAt = 0x009A8C7C;      /* -> the head of the list iterators' registry (0x29A8EC: [0x9B0C78 - 0x7FFC]) */
static const Addr kManagersAt = 0x009A8CB8;       /* -> the job managers, 384 bytes each (0x29A8EC: [0x9B0C78 - 0x7FC0]) */
static const Addr kAllocatorAt = 0x009A8C78;      /* -> the allocator the callbacks run under (0x29A8EC: [0x9B0C78 - 0x8000]) */
static const Addr kRequeryWordAt = 0x009A8CBC;    /* the word 0x29A8EC passes to its re-query 0x29A6A4 ([0x9B0C78 - 0x7FBC]) */
static const Addr kBodyManagerAt = 0x009B027C;    /* -> -> the body jobs' manager (0x4BB2D0: [0x9B825C - 0x7FE0]) */
static const Addr kBodyCodeAt = 0x009B026C;       /* -> job 213's {code, high} (0x4BB2D0: [0x9B825C - 0x7FF0]) */

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void put64(Addr a, uint64_t v) { const uint32_t w[2] = {(uint32_t)(v >> 32), (uint32_t)v}; storeWords(a, w, 2); }
PC_INLINE void store16(Addr a, uint16_t v)
{
    if (g_ppu_st_pmap[a >> 12] == 1) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}
/* guest memory to guest memory; a page the engine watches goes through the game's memcpy (S0's) */
static void guestCopy(ppu_context* c, Addr to, Addr from, uint32_t n, uint32_t returnAddress)
{
    if (!n) return;
    bool plain = true;
    for (uint32_t p = to >> 12; p <= (to + n - 1) >> 12 && plain; p++) plain = g_ppu_st_pmap[p] == 1;
    if (plain) {
        memmove(vm_base + to, vm_base + from, n);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        bool still = true;
        for (uint32_t p = to >> 12; p <= (to + n - 1) >> 12 && still; p++) still = __atomic_load_n(&g_ppu_st_pmap[p], __ATOMIC_RELAXED) == 1;
        if (!still) ppu_store_pm_recheck(to, n);
        return;
    }
    c->gpr[3] = to; c->gpr[4] = from; c->gpr[5] = n;
    callGame(c, kMemcpy, returnAddress);
}

/* ---- the job description's common words (as effect_kicks.cpp) ---- */
struct Code { uint32_t code, high, kb; };
PC_INLINE Code jobCode(Addr pair)                       /* 0x54D598: the code's size in KB, rounded up */
{
    const uint32_t code = load32(pair), high = load32(pair + 4);
    return Code{code, high, (load32(code + 0x14) + 0x3FFu + load32(code + 0x18)) >> 10};
}
PC_INLINE uint64_t place(uint32_t kb, uint32_t after, uint64_t low) { return (((uint64_t)(kb + after) << 24) & 0xFFFFFFFFFF000000ull) | low; }
PC_INLINE uint64_t codeWord(const Code& k) { return (uint64_t)k.code | 0x200000000000ull | (((uint64_t)k.high << 46) & 0xFFFFC00000000000ull) | 0x840000000000ull; }

/* ---- the check's dry builds: the words a function would write (address, value) ---- */
struct Words { enum { kRoom = 256 }; uint32_t n; uint32_t at[kRoom]; uint32_t w[kRoom]; };
struct Out {
    Words* dry;
    void put(Addr a, uint64_t v) { if (!dry) put64(a, v); else { add(a, (uint32_t)(v >> 32)); add(a + 4, (uint32_t)v); } }
    void put32(Addr a, uint32_t v) { if (!dry) store32(a, v); else add(a, v); }
    void add(Addr a, uint32_t v) { if (dry->n < Words::kRoom) { dry->at[dry->n] = a; dry->w[dry->n++] = v; } }
};

/* ---- the flushes: every n-th job, and the rest at the end of their batch ---- */
static int envInt(const char* name, int fallback) { const char* e = getenv(name); return e && *e ? atoi(e) : fallback; }
static const bool s_nativeJobs = envInt("PS3_NATIVE_JOBS", 1) != 0;   /* (the PS3's SPURS: its waits do not claim queued jobs) */
static const int s_flushEvery = s_nativeJobs ? envInt("PS3_PC_S6_FLUSHN", 0) : 1;   /* 0: the drain's one flush only (native/left1) */
static const int s_bodyFlushEvery = s_nativeJobs ? envInt("PS3_PC_S6_BODY_FLUSHN", 8) : 1;   /* (0x4B902C's kick loop: sys6's every 8) */
static int s_queryPending;                               /* query jobs queued and not flushed (any thread) */
static __thread int t_bodyScope, t_bodyPending;
static __thread Addr t_bodyManager;
static Main3Stat s_statQueries = {"s6 query kicks: jobs (items), flushes (game)"};
static Main3Stat s_statDrains = {"s6 query drains: queries finished (items), callbacks (game)"};
static Main3Stat s_statBodies = {"s6 body kicks: jobs (items), flushes (game)"};

static void flushNow(ppu_context* c, Addr manager, uint32_t returnAddress, Main3Stat& stat)
{
    c->gpr[3] = manager;
    callGame(c, kFlush, returnAddress);
    main3Count(stat, 0, 1);
}
static void queryFlush(ppu_context* c, Addr manager)
{
    if (s_flushEvery == 0 || s_flushEvery > 1) {
        const int pending = __atomic_add_fetch(&s_queryPending, 1, __ATOMIC_ACQ_REL);
        if (s_flushEvery == 0 || pending < s_flushEvery) return;
    }
    __atomic_store_n(&s_queryPending, 0, __ATOMIC_RELEASE);
    flushNow(c, manager, 0x00299410, s_statQueries);
}
static void queryFlushPending(ppu_context* c)
{
    if (__atomic_exchange_n(&s_queryPending, 0, __ATOMIC_ACQ_REL) == 0) return;
    flushNow(c, load32(load32(kQueryManagerAt)), 0x00299410, s_statQueries);
}

/* lwarx / stwcx. add on a word, as the lift does it (the job 220 bumps the same word from the SPU side) */
static uint32_t reservedAdd(ppu_context* c, Addr word, uint32_t add)
{
    for (;;) {
        const uint32_t old = load32(word);
        c->reserve_addr = word; c->reserve_value = old;
        ppu_resv_line_note(word);
        const int ok = c->reserve_addr == word && ppu_stwcx32(word, old, old + add);
        c->reserve_addr = 0;
        if (ok) return old;
    }
}

/* ================================================================================================================
 * 0x298FF4 (r3 physics P, r4 flags, r5 the query's 64-byte shape S, r6 n, r7 n 32-byte items (flag 0x10: copied),
 * r8 extra bytes, r9 the extra block (flag 0x20: copied), r10 the callback object) -> r3 the query's id.
 * A pending node from P's pool (+0x40100: free list +0x20, count +0x3C, grown by 0x4E8198 when +0xC says so), a record
 * of 0xA0 + copies bumped off P+0xF8 (limit P+0xFC; out of room: the game's own address 0), a 0xA0-byte job 220
 * (its list: the record's 0x90, the items, the extra block), queued with 0xA, the node linked at the pending list's tail.
 * ================================================================================================================ */
static const Addr kNoJob = 0xFFFFFFFFu;
struct QueryIn { Addr phys; uint32_t flags; Addr shape; uint32_t n, items, extraBytes, extra, callback; };
static QueryIn queryInputs(const ppu_context* c)
{
    return QueryIn{argInt(c, 3), argInt(c, 4), argInt(c, 5), argInt(c, 6), argInt(c, 7), argInt(c, 8), argInt(c, 9), argInt(c, 10)};
}
/* the words of the record, the job and the node, once their addresses and the copies' places are known */
static void queryWords(Out& o, const QueryIn& in, Addr node, Addr record, Addr job, uint32_t counter, Addr items, Addr extra, Addr header)
{
    o.put32(record + 0x40, in.flags);
    for (uint32_t k = 0; k < 32; k += 4) o.put32(record + 0x50 + k, load32(in.phys + 0x70 + k));
    o.put32(record + 0x70, in.n);
    o.put32(record + 0x74, in.extraBytes);
    o.put32(record + 0x78, in.phys + 0xF8);
    o.put32(record + 0x7C, load32(in.phys + 0xFC));
    o.put32(record + 0x80, header);
    o.put32(node + 0x00, counter);
    o.put32(node + 0x04, in.n);
    o.put32(node + 0x08, items);
    o.put32(node + 0x0C, in.extraBytes);
    o.put32(node + 0x10, extra);
    o.put32(node + 0x14, in.callback);
    if (job == kNoJob) return;                           /* (pc/phys) answered in the batch */
    const Addr list = job + 0x80;
    o.put32(list + 0x00, 0x90); o.put32(list + 0x04, record);
    o.put32(list + 0x08, in.n << 5); o.put32(list + 0x0C, items);
    o.put32(list + 0x10, (in.extraBytes + 0xFu) & ~0xFu); o.put32(list + 0x14, extra);
    o.put32(list + 0x18, 0); o.put32(list + 0x1C, 0);
    const Code k = jobCode(load32(kQueryCodeAt));
    o.put(job + 0x00, ((uint64_t)k.kb << 16) | 0x20010000100ull);
    o.put(job + 0x08, place(k.kb, 0x10, 0x22000060200ull));
    o.put(job + 0x10, place(k.kb, 0x1C, 0x240004A0100ull));
    o.put(job + 0x18, place(k.kb, 0x66, 0x26000200200ull));
    o.put(job + 0x20, codeWord(k));
    o.put(job + 0x28, (uint64_t)list | 0x8C42000000000ull);
    o.put(job + 0x30, 0x44000000000ull);
    o.put(job + 0x38, 0x46000000000ull);
    o.put(job + 0x40, 0x6000000000Full);
    o.put(job + 0x48, 0xA0000000000ull);
}
PC_INLINE uint32_t queryBytes(const QueryIn& in, uint32_t* listBytes, uint32_t* extraBytes)
{
    *listBytes = (in.flags & 0x10) ? in.n << 5 : 0;
    *extraBytes = (in.flags & 0x20) ? in.extraBytes : 0;
    return 0xA0 + *extraBytes + *listBytes;
}

}   /* namespace */

void query_kick(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const QueryIn in = queryInputs(c);
    const Addr pool = in.phys + 0x40100;
    StackFrame f(c, 0x120 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    /* the pending node */
    Addr node = load32(pool + 0x20);
    if (!node && load32(pool + 0xC)) {
        c->gpr[3] = pool; c->gpr[4] = (uint64_t)(int64_t)(int32_t)load32(pool + 0xC);
        callGame(c, kGrowPool, 0x00299534);
        node = load32(pool + 0x20);
    }
    if (node) { store32(pool + 0x3C, load32(pool + 0x3C) + 1); store32(pool + 0x20, load32(node)); }
    for (uint32_t k = 0; k <= 0x24; k += 4) store32(node + k, 0);
    /* the record: 0xA0 bytes, the extra block, the items, 16-aligned */
    uint32_t listBytes, extraBytes;
    const uint32_t bytes = queryBytes(in, &listBytes, &extraBytes);
    const uint32_t limit = load32(in.phys + 0xFC);
    const uint32_t old = reservedAdd(c, in.phys + 0xF8, (bytes + 0xFu) & ~0xFu);
    const Addr record = old + ((bytes + 0xFu) & ~0xFu) <= limit ? old : 0;
    const Addr header = record + 0x90, copies = record + 0xA0;
    Addr items = in.items, extra = in.extra;
    if (listBytes) { guestCopy(c, copies, in.items, listBytes & ~31u, 0x002994EC); items = copies; }
    if (extraBytes) { const Addr to = copies + listBytes; guestCopy(c, to, in.extra, extraBytes, 0x00299514); extra = to; }
    guestCopy(c, record & ~15u, in.shape & ~15u, 64, 0x002991B8);
    const uint32_t id = load32(in.phys + 0xE0);
    bool batched = false;
    if (phys::g_on.queries && record) {                  /* (pc/phys) into the batch: the record's words, no job */
        Out w{0};
        queryWords(w, in, node, record, kNoJob, id, items, extra, header);
        batched = phys::queries_take(record, items, in.n << 5, extra, in.extraBytes);
    }
    if (batched) {
        store32(in.phys + 0xE0, id + 2);
        store8(node + 0x18, 0xFF); store8(node + 0x19, 0); store16(node + 0x1A, 0);      /* no token: the drain ends the batch */
    } else {
    /* the job */
    const Addr manager = load32(load32(kQueryManagerAt));
    c->gpr[3] = manager; c->gpr[4] = 0xA0; c->gpr[5] = 0x80;
    callGame(c, kRingAlloc, 0x00299244);
    const Addr job = (Addr)c->gpr[3];
    const uint32_t counter = load32(in.phys + 0xE0);
    store32(in.phys + 0xE0, counter + 2);
    Out o{0};
    queryWords(o, in, node, record, job, counter, items, extra, header);
    c->gpr[3] = sp + 0x70; c->gpr[4] = manager; c->gpr[5] = 0xA; c->gpr[6] = job | 0x0050000100000000ull;
    callGame(c, kQueuePush, 0x00299400);
    const uint32_t token = load32(sp + 0x70);
    queryFlush(c, manager);
    store8(node + 0x18, (uint8_t)(token >> 24));
    store8(node + 0x19, (uint8_t)(token >> 16));
    store16(node + 0x1A, (uint16_t)token);
    }
    store32(node + 0x1C, header);
    /* at the pending list's tail */
    const Addr list = in.phys + 0x40144, tail = load32(list + 4);
    if (tail) { store32(tail + 0x20, node); store32(node + 0x24, tail); store32(list + 4, node); }
    else { store32(list, node); store32(list + 4, node); }
    c->gpr[3] = (uint64_t)(int64_t)(int32_t)load32(node);
    c->lr = lr;
    main3Count(s_statQueries, 1, 0);
}

/* ================================================================================================================
 * 0x29A8EC (r3 physics P): every pending query (list P+0x40144 / +0x40148, linked by +0x20 / +0x24) is waited for and
 * taken off the list, its callback object's first method run (r4 its id | 1, r5 n, r6 the items, r7..r9 the result
 * header's +8, +0, +0xC) under the allocator 0x9A8C78; a result whose hits touch an object flagged +0x5A (or that ran
 * out of room, header byte +4) is queried again on this thread first (0x29A6A4 into 96 KB and 4 x n bytes of that
 * allocator); the node goes back to the pool. At the end the records' bump word goes back to its start (+0xF8 = +0xF4).
 * ================================================================================================================ */
void query_drain(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr phys = argInt(c, 3), list = phys + 0x40144, pool = phys + 0x40100;
    queryFlushPending(c);
    phys::queries_finish();
    StackFrame f(c, 0xE0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const Addr managers = load32(kManagersAt), allocator = load32(kAllocatorAt), iterators = load32(kIteratorsAt);
    uint64_t done = 0, callbacks = 0;
    for (Addr node; (node = load32(list)) != 0;) {
        const int8_t slot = (int8_t)load8(node + 0x18);
        if (slot == -1) phys::queries_finish();                 /* (asked by a callback just now) */
        if (slot != -1) {
            c->gpr[3] = (Addr)(managers + 384 * slot); c->gpr[4] = node + 0x18;
            callGame(c, kTokenWait, 0x0029A9A4);
            if (load32(list) != node) continue;                 /* (nothing runs game code in a wait; kept for safety) */
        }
        done++;
        /* 0x697720: an iterator parked on this node's link moves to the one before it (or to the list's head) */
        const Addr link = node + 0x20, before = load32(node + 0x24), after = load32(node + 0x20);
        for (Addr it = load32(iterators); it; it = load32(it + 4))
            if (load32(it) == link) store32(it, before ? before + 0x20 : list);
        if (before) store32(before + 0x20, after); else store32(list, after);
        if (after) store32(after + 0x24, before); else store32(list + 4, before);
        store32(node + 0x24, 0); store32(node + 0x20, 0);
        if (const Addr object = load32(node + 0x14)) {
            const Addr header = load32(node + 0x1C);
            bool again = load8(header + 4) != 0;
            if (!again) {
                const uint32_t hits = load32(header);
                Addr h = load32(header + 0xC);
                for (uint32_t k = 0; k < hits && k < 0x100000u && !again; k++, h += 0x60)
                    for (Addr e = h; e <= h + 0x30 && !again; e += 0x30)
                        if (load16(e + 0x2A) == 0 && load8(load32(load32(load32(e + 0x24) + 8) + 0x24) + 0x5A) != 0) again = true;
            }
            c->gpr[3] = allocator;
            callGame(c, kPushBlock, again ? 0x0029ABA4 : 0x0029AAA8);
            if (again) {
                c->gpr[3] = 0x18000; c->gpr[4] = allocator;
                callGame(c, kAllocVia, 0x0029ABBC);
                store32(header + 0xC, (uint32_t)c->gpr[3]);
                c->gpr[3] = load32(node + 4) << 2; c->gpr[4] = allocator;
                callGame(c, kAllocVia, 0x0029ABD4);
                const Addr ids = (Addr)c->gpr[3];
                store32(header + 8, ids);
                store32(sp + 0x70, load32(kRequeryWordAt));
                store32(sp + 0x74, node);
                c->gpr[3] = phys; c->gpr[4] = (uint64_t)(int64_t)(int32_t)load32(node + 4); c->gpr[5] = load32(node + 8);
                c->gpr[6] = sp + 0x70; c->gpr[7] = ids; c->gpr[8] = 0x400; c->gpr[9] = load32(header + 0xC);
                callGame(c, kRequery, 0x0029AC14);
                store32(header, (uint32_t)c->gpr[3]);
            }
            c->gpr[3] = object; c->gpr[4] = (uint64_t)(int64_t)(int32_t)(load32(node) | 1); c->gpr[5] = load32(node + 4);
            c->gpr[6] = load32(node + 8); c->gpr[7] = load32(header + 8); c->gpr[8] = (uint64_t)(int64_t)(int32_t)load32(header);
            c->gpr[9] = load32(header + 0xC);
            call(c, method(object, 0), 0x0029AAF4);
            c->gpr[3] = allocator;
            callGame(c, kPopBlock, 0x0029AB00);
            callbacks++;
        }
        const uint32_t freeHead = load32(pool + 0x20), count = load32(pool + 0x3C) - 1;
        store32(pool + 0x20, node);
        store32(pool + 0x3C, count);
        store32(node, freeHead);
    }
    store32(phys + 0xF8, load32(phys + 0xF4));
    c->lr = lr;
    main3Count(s_statDrains, done, callbacks);
}

/* ================================================================================================================
 * 0x4BB2D0 (r3 -> the token out, r4 the body's job record R, r5 its pairs, r6 its output) -> r3 the token's place.
 * A 0xA0-byte job 213: list {0x80, R}, {4 x R+0x64 words, pairs}, {R+0x68 bytes, output}; R+0x78 = its output room.
 * ================================================================================================================ */
namespace {
static void bodyWords(Out& o, Addr record, Addr pairs, Addr output, Addr job)
{
    const Code k = jobCode(load32(kBodyCodeAt));
    const uint64_t room = 0xF8ull - (uint64_t)(k.kb + 0x24);
    o.put32(record + 0x78, (uint32_t)(room << 10) & 0xFFFFFC00u);
    const Addr list = job + 0x80;
    o.put32(list + 0x00, 0x80); o.put32(list + 0x04, record);
    o.put32(list + 0x08, (4 * load32(record + 0x64) + 0xFu) & ~0xFu); o.put32(list + 0x0C, pairs);
    o.put32(list + 0x10, (load32(record + 0x68) + 0xFu) & ~0xFu); o.put32(list + 0x14, output);
    o.put32(list + 0x18, 0); o.put32(list + 0x1C, 0);
    o.put(job + 0x00, ((uint64_t)k.kb << 16) | 0x20010000100ull);
    o.put(job + 0x08, place(k.kb, 0x10, 0x22000020200ull));
    o.put(job + 0x10, place(k.kb, 0x14, 0x24000100100ull));
    o.put(job + 0x18, ((room << 16) & 0x0000FFFFFFFF0000ull) | place(k.kb, 0x24, 0x26000000100ull));
    o.put(job + 0x20, codeWord(k));
    o.put(job + 0x28, (uint64_t)list | 0x8C42000000000ull);
    o.put(job + 0x30, 0x44000000000ull);
    o.put(job + 0x38, 0x46000000000ull);
    o.put(job + 0x40, 0x6000000000Full);
    o.put(job + 0x48, 0xA0000000000ull);
}
}   /* namespace */

void body_job_kick(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr out = argInt(c, 3), record = argInt(c, 4), pairs = argInt(c, 5), output = argInt(c, 6);
    const Addr manager = load32(load32(kBodyManagerAt));
    StackFrame f(c, 0xE0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    c->gpr[3] = manager; c->gpr[4] = 0xA0; c->gpr[5] = 0x80;
    callGame(c, kRingAlloc, 0x004BB334);
    const Addr job = (Addr)c->gpr[3];
    Out o{0};
    bodyWords(o, record, pairs, output, job);
    c->gpr[3] = sp + 0x70; c->gpr[4] = manager; c->gpr[5] = 0xB; c->gpr[6] = job | 0x0050000100000000ull;
    callGame(c, kQueuePush, 0x004BB4DC);
    const uint32_t token = load32(sp + 0x70);
    if (t_bodyScope && s_bodyFlushEvery > 1 && (!t_bodyPending || t_bodyManager == manager) && t_bodyPending + 1 < s_bodyFlushEvery) {
        t_bodyPending++; t_bodyManager = manager;                /* (0x4B902C's kick loop: the flush waits) */
    } else {
        t_bodyPending = 0; t_bodyManager = 0;                    /* (one flush starts every job queued on the manager) */
        flushNow(c, manager, 0x004BB4F4, s_statBodies);
    }
    store8(out + 1, (uint8_t)(token >> 16));
    store8(out, (uint8_t)(token >> 24));
    store16(out + 2, (uint16_t)token);
    c->gpr[3] = out;
    c->lr = lr;
    main3Count(s_statBodies, 1, 0);
}
void s6_body_kicks_open() { t_bodyScope = 1; t_bodyPending = 0; t_bodyManager = 0; }
void s6_body_kicks_close(ppu_context* c)
{
    t_bodyScope = 0;
    if (!t_bodyPending) return;
    const uint64_t r3 = c->gpr[3], lr = c->lr;
    flushNow(c, t_bodyManager, 0x004BB4F4, s_statBodies);
    t_bodyPending = 0; t_bodyManager = 0;
    c->gpr[3] = r3; c->lr = lr;
}

/* 0x1E2810 (r3 a stream request): 1 when its error word +0x58 is set or its state +0x1C is past 4 (signed) */
void stream_request_done(ppu_context* c)
{
    const Addr request = argInt(c, 3);
    const uint32_t error = __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + request + 0x58), __ATOMIC_ACQUIRE));
    const int32_t state = (int32_t)__builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + request + 0x1C), __ATOMIC_ACQUIRE));
    returnInt(c, error != 0 || state > 4);
}

/* ---- the kicks' check: the PC words built dry, before the game's version runs, compared where it put them ---- */
namespace {
struct KickCheck { uint64_t calls, words, wrong, skipped, shown; };
static KickCheck s_qCheck, s_bCheck;
static const Addr kShift = 0x10000000u;

/* the job the game just allocated: the last one of the manager's ring (as effect_kicks.cpp finds it) */
static bool lastJob(Addr manager, uint32_t bytes, Addr* job)
{
    const uint32_t base = load32(manager + 0xE4), size = load32(manager + 0xE8), head = load32(manager + 0xEC), origin = load32(manager + 0xF4);
    if (!size || head - bytes - origin >= size) return false;
    *job = base + (head - bytes - origin) % size;
    return true;
}
/* a word that moves with the job's address by kShift is the job's address plus that much */
static uint32_t compareWords(const Words& a, const Words& b, Addr job, uint32_t* want)
{
    for (uint32_t i = 0; i < a.n; i++) {
        const bool inJob = b.at[i] != a.at[i];                  /* (built at job 0 and at kShift: the job's own words) */
        const Addr at = inJob ? job + a.at[i] : a.at[i];
        *want = b.w[i] - a.w[i] == kShift ? a.w[i] + job : a.w[i];
        if (load32(at) != *want) return i;
    }
    return a.n;
}
}   /* namespace */

void query_kick_check(ppu_context* c, ppu_hook_body body)
{
    KickCheck& k = s_qCheck;
    const ppu_context entry = *c;
    const QueryIn in = queryInputs(c);
    const Addr pool = in.phys + 0x40100;
    /* where the game's version will put things, if nothing else moves them first */
    const Addr node = load32(pool + 0x20);
    uint32_t listBytes, extraBytes;
    const uint32_t bytes = queryBytes(in, &listBytes, &extraBytes);
    const uint32_t old = load32(in.phys + 0xF8), limit = load32(in.phys + 0xFC);
    const Addr record = old + ((bytes + 0xFu) & ~0xFu) <= limit ? old : 0;
    const Addr items = listBytes ? record + 0xA0 : in.items, extra = extraBytes ? record + 0xA0 + listBytes : in.extra;
    const uint32_t counter = load32(in.phys + 0xE0);
    static Words dry[2];
    for (int s = 0; s < 2; s++) { dry[s].n = 0; Out o{&dry[s]}; queryWords(o, in, node, record, s ? kShift : 0, counter, items, extra, record + 0x90); }
    uint8_t shape[64];
    memcpy(shape, vm_base + (in.shape & ~15u), 64);
    runBody(c, body);
    const Addr manager = load32(load32(kQueryManagerAt));
    k.calls++;
    Addr job;
    const Addr tail = load32(in.phys + 0x40148);
    if (!node || tail != node || load32(node + 0x1C) != record + 0x90 || !lastJob(manager, 0xA0, &job)) { k.skipped++; return; }
    uint32_t want = 0;
    const uint32_t bad = compareWords(dry[0], dry[1], job, &want);
    k.words += dry[0].n + 16;
    const bool shapeBad = record && memcmp(shape, vm_base + record, 64) != 0;
    if (bad != dry[0].n || shapeBad || dry[0].n == Words::kRoom) {
        k.wrong++;
        if (k.shown++ < 8) {
            const bool inJob = bad < dry[0].n && dry[1].at[bad] != dry[0].at[bad];
            const Addr at = bad < dry[0].n ? (inJob ? job + dry[0].at[bad] : dry[0].at[bad]) : record;
            fprintf(stderr, "[s6-check] query_kick(%08X, flags %X, n %u) from %08X: %s word at %08X game %08X pc %08X (node %08X record %08X job %08X)\n", in.phys, in.flags, in.n,
                    (uint32_t)entry.lr, shapeBad ? "shape" : "a", at, load32(at), want, node, record, job);
        }
    }
}
void body_job_kick_check(ppu_context* c, ppu_hook_body body)
{
    KickCheck& k = s_bCheck;
    const ppu_context entry = *c;
    const Addr record = argInt(c, 4), pairs = argInt(c, 5), output = argInt(c, 6);
    static Words dry[2];
    for (int s = 0; s < 2; s++) { dry[s].n = 0; Out o{&dry[s]}; bodyWords(o, record, pairs, output, s ? kShift : 0); }
    runBody(c, body);
    k.calls++;
    Addr job;
    if (!lastJob(load32(load32(kBodyManagerAt)), 0xA0, &job)) { k.skipped++; return; }
    uint32_t want = 0;
    const uint32_t bad = compareWords(dry[0], dry[1], job, &want);
    k.words += dry[0].n;
    if (bad != dry[0].n) {
        k.wrong++;
        if (k.shown++ < 8) {
            const Addr at = dry[1].at[bad] != dry[0].at[bad] ? job + dry[0].at[bad] : dry[0].at[bad];
            fprintf(stderr, "[s6-check] body_job_kick(%08X) from %08X: word at %08X game %08X pc %08X (job %08X)\n", record, (uint32_t)entry.lr, at, load32(at), want, job);
        }
    }
}
void s6_kicks_check_report()
{
    const KickCheck* k[2] = {&s_qCheck, &s_bCheck};
    const char* name[2] = {"query_kick", "body_job_kick"};
    for (int i = 0; i < 2; i++)
        if (k[i]->calls)
            fprintf(stderr, "[s6-check] %s: %llu calls, %llu words compared, %llu not the same, %llu not found (moved by another thread)\n", name[i],
                    (unsigned long long)k[i]->calls, (unsigned long long)k[i]->words, (unsigned long long)k[i]->wrong, (unsigned long long)k[i]->skipped);
}

}   /* namespace game */
