/* S0 shared runtime, part 2 (runtime_s0.h): the copies and small container functions every system calls.
 *
 * COPIES. memcpy 0x626900 (memory_copy, MAIN1) left every copy over 4 KB and every copy into a page the engine watches
 * to the game's Altivec loops, a translated store per 16 bytes (13% of the calls, most of the bytes). memmove 0x626EC4
 * (231 calls a frame, ~1,200 instructions each) was translated whole. Here both are one host copy per run of plain
 * pages; a watched page (an SPU reservation, the table of contents) gets its stores through the engine, a word at a
 * time, as the game's stores went. Overlapping memcpy stays the game's (its direction is its own rule).
 *
 * LEAVES. Handles to pointers, the n-th node of a list, the job buffer's size, the stream ring's write, an array's
 * insert and find: the game's functions over its own data, a few loads and stores each. */
#include <stdio.h>

#include "runtime_s0.h"

namespace game {
namespace {

PC_INLINE Addr tocWord(const ppu_context* c, int32_t at) { return load32((Addr)c->gpr[2] + (uint32_t)at); }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }

struct Counts { uint64_t copies, copyBytes, copyWatched, copyGame, moves, moveBytes, moveGame, rings, ringGame; };
Counts s_n;
#define COUNT(x) __atomic_fetch_add(&s_n.x, 1, __ATOMIC_RELAXED)

/* every page of [a, a + n) needs nothing of the engine (n > 0) */
PC_INLINE bool plainPages(Addr a, uint32_t n)
{
    for (uint32_t p = a >> 12, last = (a + n - 1) >> 12; p <= last; p++)
        if (g_ppu_st_pmap[p] != 1) return false;
    return true;
}
/* after host stores to plain pages: a page the engine started to watch meanwhile gets its check */
PC_INLINE void recheck(Addr a, uint32_t n)
{
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    for (uint32_t p = a >> 12, last = (a + n - 1) >> 12; p <= last; p++)
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[p], __ATOMIC_RELAXED) != 1, 0)) { ppu_store_pm_recheck(a, n); return; }
}
/* [to, to + n) from [from, from + n) through the engine's stores (they do not overlap) */
void copyWatched(Addr to, Addr from, uint32_t n)
{
    uint32_t k = 0;
    for (; k < n && ((to + k) & 3); k++) ppu_lean_st8(to + k, load8(from + k));
    for (; k + 8 <= n && !((to + k) & 7) ; k += 8) {
        uint64_t v; memcpy(&v, vm_base + from + k, 8);
        ppu_lean_st64(to + k, __builtin_bswap64(v));
    }
    for (; k + 4 <= n; k += 4) ppu_lean_st32(to + k, load32(from + k));
    for (; k < n; k++) ppu_lean_st8(to + k, load8(from + k));
}

}   /* namespace */

/* a copy that does not overlap: plain pages by one host copy, watched ones through the engine */
bool copyGuest(Addr to, Addr from, uint32_t n)
{
    if (!n) return true;
    if (to - from < n || from - to < n) return false;
    if (__builtin_expect(plainPages(to, n), 1)) {
        memcpy(vm_base + to, vm_base + from, n);
        recheck(to, n);
        return true;
    }
    COUNT(copyWatched);
    for (uint32_t k = 0; k < n;) {                               /* page by page */
        const uint32_t room = 0x1000u - ((to + k) & 0xFFFu), step = room < n - k ? room : n - k;
        if (g_ppu_st_pmap[(to + k) >> 12] == 1) { memcpy(vm_base + to + k, vm_base + from + k, step); recheck(to + k, step); }
        else copyWatched(to + k, from + k, step);
        k += step;
    }
    return true;
}

/* 0x626900 memcpy(to, from, bytes) -> to, any size (32-bit) */
bool memory_copy_any(ppu_context* c)
{
    const Addr to = argInt(c, 3), from = argInt(c, 4);
    if (c->gpr[5] >> 32) { COUNT(copyGame); return false; }
    const uint32_t n = (uint32_t)c->gpr[5];
    if (!copyGuest(to, from, n)) { COUNT(copyGame); return false; }
    COUNT(copies);
    __atomic_fetch_add(&s_n.copyBytes, n, __ATOMIC_RELAXED);
    returnAddr(c, to);
    return true;
}

/* 0x626EC4 memmove(to, from, bytes) -> to */
bool memory_move(ppu_context* c)
{
    const Addr to = argInt(c, 3), from = argInt(c, 4);
    if (c->gpr[5] >> 32) { COUNT(moveGame); return false; }
    const uint32_t n = (uint32_t)c->gpr[5];
    if (n && to != from) {
        if (to - from < n || from - to < n) {                    /* overlapping: one host memmove, plain pages only */
            if (!plainPages(to, n)) { COUNT(moveGame); return false; }
            memmove(vm_base + to, vm_base + from, n);
            recheck(to, n);
        } else
            copyGuest(to, from, n);
    }
    COUNT(moves);
    __atomic_fetch_add(&s_n.moveBytes, n, __ATOMIC_RELAXED);
    returnAddr(c, to);
    return true;
}
/* the check of both: the PC copy, then its bytes against the source as it was */
void copy_check(ppu_context* c, ppu_hook_body body, bool move)
{
    static uint8_t source[1 << 16];
    static uint64_t calls, off;
    static int shown;
    const Addr to = argInt(c, 3), from = argInt(c, 4);
    const uint64_t n = c->gpr[5];
    if (n > sizeof source || n == 0) { runBody(c, body); return; }
    memcpy(source, vm_base + from, (size_t)n);
    const bool taken = move ? memory_move(c) : memory_copy_any(c);
    if (!taken) { runBody(c, body); return; }
    calls++;
    if (memcmp(vm_base + to, source, (size_t)n) || (Addr)c->gpr[3] != to) {
        off++;
        if (shown++ < 12) fprintf(stderr, "[s0-check] %s(%08X, %08X, %u): the bytes are not the source's\n", move ? "memmove" : "memcpy", to, from, (uint32_t)n);
    }
    if ((calls & 0xFFFFF) == 0) fprintf(stderr, "[s0-check] copies: %llu checked, %llu not the same\n", (unsigned long long)calls, (unsigned long long)off);
}
void memcpy_check(ppu_context* c, ppu_hook_body body) { copy_check(c, body, false); }
void memmove_check(ppu_context* c, ppu_hook_body body) { copy_check(c, body, true); }

/* ---- leaves ---- */

/* 0x4E84D4 (pool, pointer) -> the element's place: blocks of [pool+0xC] elements of [pool+0x18] bytes; the first
 * [pool+4] elements in the first block, the rest in [pool+0x24][1 ...]; 0 outside */
void heap_ptr_to_index_fast(ppu_context* c)
{
    const Addr pool = argInt(c, 3);
    const int32_t d = (int32_t)(argInt(c, 4) - load32(pool + 0x34));
    uint32_t r = 0;
    const int32_t blocks = (int32_t)load32(pool + 0x28);
    if (d >= 0 && blocks != 0) {
        const int32_t first = (int32_t)load32(pool + 4);
        const int32_t rest = d - first;
        const Addr table = load32(pool + 0x24);
        if (rest < 0)
            r = (uint32_t)d * load32(pool + 0x18) + load32(table);
        else {
            const int32_t per = (int32_t)load32(pool + 0xC);
            const int32_t q = (per == 0 || (rest == INT32_MIN && per == -1)) ? 0 : rest / per;
            const int32_t at = q + (first != 0);
            if (at < blocks) r = ((uint32_t)rest - (uint32_t)q * (uint32_t)per) * load32(pool + 0x18) + load32(table + 4u * (uint32_t)at);
        }
    }
    c->gpr[3] = r;
}

/* 0x100E48 (owner, n) -> the n-th node from [owner+0x48] through +0xC */
void nth_linked_node(ppu_context* c)
{
    Addr node = load32(argInt(c, 3) + 0x48);
    for (int32_t n = (int32_t)argInt(c, 4); n > 0; n--) node = load32(node + 0xC);
    c->gpr[3] = node;
}

/* 0x21E904 (object): handle [object+0x164] (none below 0) -> its place relative to the base [[toc]+...]: written to
 * object + 0x2C + 4 * handle and to the 48-byte record [object+0x60] + 48 * handle */
static bool handleValue(const ppu_context* c, Addr o, int32_t* handle, uint32_t* value)
{
    const int32_t h = (int32_t)load32(o + 0x164);
    if (h < 0) return false;
    const Addr t = tocWord(c, -0x7C78);
    const Addr desc = load32(load32(t - 0x8000) + 0x630) + 0xC;
    const Addr bases = load32(t - 0x7FFC);
    const uint32_t word = load32(desc + 0x20);
    uint32_t place = 0;
    if (load32(desc + 0x30) == 0xFEED0000u) place = word + load32(bases);
    else {
        const uint32_t page = load16(load32(bases + 0x38) + ((word >> 19) & 0x1FFEu));
        if (page <= 0xFFF) place = (page << 20) | (word & 0xFFFFFu);
    }
    *handle = h;
    *value = place - load32(bases);
    return true;
}
void resolve_pointer_handle(ppu_context* c)
{
    const Addr o = argInt(c, 3);
    int32_t h;
    uint32_t v;
    if (!handleValue(c, o, &h, &v)) return;
    store32(o + 0x20 + 4u * (uint32_t)h + 0xC, v);
    store32(load32(o + 0x60) + 48u * (uint32_t)h, v);
}
/* the check: the game's version, then what the PC version would have written */
void resolve_pointer_handle_check(ppu_context* c, ppu_hook_body body)
{
    static uint64_t calls, off;
    static int shown;
    const Addr o = argInt(c, 3);
    runBody(c, body);
    int32_t h;
    uint32_t v;
    if (!handleValue(c, o, &h, &v)) return;
    calls++;
    const uint32_t a = load32(o + 0x20 + 4u * (uint32_t)h + 0xC), b = load32(load32(o + 0x60) + 48u * (uint32_t)h);
    if (a != v || b != v) {
        off++;
        if (shown++ < 12) fprintf(stderr, "[s0-check] resolve_pointer_handle(%08X): the game wrote %08X / %08X, the PC version %08X\n", o, a, b, v);
    }
    if ((calls & 0xFFFF) == 0) fprintf(stderr, "[s0-check] resolve_pointer_handle: %llu checked, %llu not the same\n", (unsigned long long)calls, (unsigned long long)off);
}

/* 0x6AD358 (array {data, count, -, capacity}, at, &8 bytes): the 8-byte item inserted at `at` */
void array_insert_at(ppu_context* c)
{
    const Addr a = argInt(c, 3), item = argInt(c, 5);
    const int32_t at = (int32_t)argInt(c, 4);
    int32_t n = (int32_t)load32(a + 4);
    if ((int32_t)load32(a + 0xC) < n + 1) {
        KeepLink keep(c);
        StackFrame f(c, 0x20);
        c->gpr[3] = a;
        c->gpr[4] = (uint64_t)(int64_t)(n + 1);
        callGame(c, 0x006AD2F0, 0x006AD444);
        n = (int32_t)load32(a + 4);
    }
    const Addr data = load32(a);
    if (n != at) {
        const Addr top = data + 8u * (uint32_t)n;
        if (__builtin_expect(at < n - 1 && plainPages(data + 8u * (uint32_t)at, 8u * (uint32_t)(n - at) + 8u), 1)) {
            memmove(vm_base + data + 8u * (uint32_t)at + 8, vm_base + data + 8u * (uint32_t)at, 8u * (uint32_t)(n - at));
            recheck(data + 8u * (uint32_t)at + 8, 8u * (uint32_t)(n - at));
        } else {
            store32(top, load32(top - 8));
            store32(top + 4, load32(top - 4));
            for (int32_t k = n - 2; k >= at && at < n - 1; k--) {
                const Addr e = data + 8u * (uint32_t)k;
                store32(e + 8, load32(e));
                store32(e + 0xC, load32(e + 4));
            }
        }
    }
    const Addr e = data + 8u * (uint32_t)at;
    store32(e, load32(item));
    store32(e + 4, load32(item + 4));
    store32(a + 4, (uint32_t)n + 1);
}

/* 0x6460F8 (array {data, count}, &key) -> the first index whose word is the key, -1 if none */
void array_find_dword(ppu_context* c)
{
    const Addr a = argInt(c, 3);
    const int32_t n = (int32_t)load32(a + 4);
    int32_t r = -1;
    if (n > 0) {
        const uint32_t key = load32(argInt(c, 4));
        const Addr data = load32(a);
        for (int32_t k = 0; k < n; k++)
            if (load32(data + 4u * (uint32_t)k) == key) { r = k; break; }
    }
    returnInt(c, r);
}

/* 0x5D5948 (ring, from, bytes) -> 1: the bytes fit in the current 2 KB block ([ring] {block, used} x 8 bytes, the
 * current [ring+0x18], its fill [ring+0x1C]). false: a new block (the game's) */
bool ringbuf_write(ppu_context* c)
{
    const Addr r = argInt(c, 3), from = argInt(c, 4);
    const uint32_t n = argInt(c, 5), used = load32(r + 0x1C);
    if (0x800u - used < n) { COUNT(ringGame); return false; }
    const Addr slot = load32(r) + 8u * load32(r + 0x18);
    const Addr to = load32(slot) + used;
    if (!copyGuest(to, from, n)) {
        KeepLink keep(c);
        StackFrame f(c, 0x60);
        c->gpr[3] = to; c->gpr[4] = from; c->gpr[5] = n;
        callGame(c, 0x00626900, 0x005D5AC8);
    }
    const uint32_t fill = n + load32(r + 0x1C);
    store32(r + 0x1C, fill);
    store32(load32(r) + 8u * load32(r + 0x18) + 4, fill);
    COUNT(rings);
    returnInt(c, 1);
    return true;
}

void runtime_leaves_report()
{
    const Counts& n = s_n;
    fprintf(stderr, "[s0] memcpy %llu (%llu bytes, %llu into watched pages, %llu the game's), memmove %llu (%llu bytes, %llu the game's), stream ring writes %llu (%llu new blocks: the game's)\n",
            (unsigned long long)n.copies, (unsigned long long)n.copyBytes, (unsigned long long)n.copyWatched, (unsigned long long)n.copyGame,
            (unsigned long long)n.moves, (unsigned long long)n.moveBytes, (unsigned long long)n.moveGame, (unsigned long long)n.rings, (unsigned long long)n.ringGame);
}

}   /* namespace game */
