/* Small container, memory and lookup functions of the game's main thread, written as PC code: hash maps keyed by one
 * or four words, sorted arrays of {key, value} pairs, a singly linked list, the 16-byte chunks that hold small sets
 * of handles (with their pool), a ring buffer for the GPU's commands, memset, and a few table lookups.
 *
 * Exact effects: every word the game's version writes is written here, in the same order, through store32/store16/
 * store8 (pages the engine watches stay right); the same r3; the same calls into the game with the same arguments and
 * return addresses (a callee gets a frame the size of the original's, so its stack places are the same). None of
 * these functions has an lwarx/stwcx of its own: the atomic step of 0x351D88 (0x6AF654) and the job queue push of
 * 0x38B644 (0x54D348) stay the game's, called through game::call. A bool function returns false having changed
 * nothing, for a rare case the game's version then does (a full ring buffer, an empty pool, a key not in the map).
 * Known leaves are inlined: 0x4CE6F0 (handle > 18), 0x6AD120 (erase from an array of 8-byte pairs), 0x2C91C. */
#include "containers.h"
#include "runtime_s0.h"

namespace game {
namespace {

PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void store16(Addr a, uint16_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* the original leaves with its caller's link register: so does the PC version, after its calls into the game */
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};

/* pointers the game reaches through its table of contents (r2) */
PC_INLINE Addr tocWord(const ppu_context* c, int32_t at) { return load32((Addr)c->gpr[2] + (uint32_t)at); }

/* ---- a hash map keyed by four words: {buckets, table}; an entry {hash, key[4], value, next} ---- */
Addr quadLookup(Addr map, const uint32_t k[4])
{
    const uint32_t n = load32(map);
    if (!n) return 0;
    const uint32_t hash = (k[0] ^ k[1]) ^ (k[2] ^ k[3]);
    for (Addr e = load32(load32(map + 4) + 4u * (hash % n)); e; e = load32(e + 0x18))
        if (load32(e) == hash && load32(e + 4) == k[0] && load32(e + 8) == k[1] && load32(e + 0xC) == k[2] && load32(e + 0x10) == k[3])
            return e + 0x14;
    return 0;
}

/* ---- an array {data, count} of 8-byte pairs {key, value}: 0x6AD120 erase(array, at, n) ---- */
void eraseAt(Addr array, int32_t at, int32_t n)
{
    const int32_t end = (int32_t)((uint32_t)at + (uint32_t)n), count = (int32_t)load32(array + 4);
    if (end < count) {
        const Addr data = load32(array);
        for (uint32_t k = 0; k < (uint32_t)(count - end); k++) {
            const Addr from = data + 8u * ((uint32_t)end + k), to = data + 8u * ((uint32_t)at + k);
            store32(to, load32(from));
            store32(to + 4, load32(from + 4));
        }
    }
    store32(array + 4, (uint32_t)count - (uint32_t)n);
}

/* 0x2C91C: a skeleton's table of 16-bit links: entry i of the part that starts at its +0x12 */
PC_INLINE int32_t adjacency(Addr owner, uint32_t i)
{
    const Addr t = load32(owner + 0x14);
    return (int16_t)load16(2u * i + t + load16(t + 0x12) + 0x12);
}

/* every page of [a, a + n) needs nothing of the engine */
bool plainPages(Addr a, uint32_t n)
{
    for (uint32_t p = a >> 12, last = (a + n - 1) >> 12; p <= last; p++)
        if (g_ppu_st_pmap[p] != 1) return false;
    return true;
}

}   /* namespace */

/* 0x65EF90 (map, key[4]) -> the value's place, 0 = none. Called by 0xCDC40 only. */
void hashmap_lookup_quad(ppu_context* c)
{
    const Addr map = argInt(c, 3), key = argInt(c, 4);
    if (!load32(map)) { returnAddr(c, 0); return; }
    const uint32_t k[4] = {load32(key), load32(key + 4), load32(key + 8), load32(key + 0xC)};
    returnAddr(c, quadLookup(map, k));
}

/* 0xCDC40 (self, a[2], b[2], item[2]): adds the 8-byte item to the bucket of the key {b0, b1, a0, a1} in the map at
 * self+0x24: the bucket's last block (+0x70) holds 8 items {data, count, ..., +0x50 next}; a full one gets a new block of
 * 0x60 bytes from the allocator at self+0x34 (0x4CF538). false: the key has no bucket yet (the game makes it). */
bool insert_bucket_item(ppu_context* c)
{
    const Addr self = argInt(c, 3), a = argInt(c, 4), b = argInt(c, 5), item = argInt(c, 6);
    const uint32_t k[4] = {load32(b), load32(b + 4), load32(a), load32(a + 4)};
    const Addr found = quadLookup(self + 0x24, k);
    if (!found) return false;
    const Addr bucket = load32(found);
    Addr block = load32(bucket + 0x70);
    uint64_t r3 = 0x60;
    if ((int32_t)load32(block + 4) > 7) {
        KeepLink keep(c);
        StackFrame f(c, 0xE0 - 0x70);
        c->gpr[3] = 0x60;
        c->gpr[4] = self + 0x34;
        callGame(c, 0x004CF538, 0x000CDD04);
        const Addr fresh = (Addr)c->gpr[3];
        store32(fresh + 0x50, 0);
        const Addr last = load32(bucket + 0x70);
        store32(fresh + 4, 0);
        store32(fresh, fresh + 0x10);
        store32(last + 0x50, fresh);
        store32(bucket + 0x70, fresh);
        block = fresh;
        r3 = c->gpr[3];
    }
    const uint32_t count = load32(block + 4);
    const Addr slot = load32(block) + 8u * count;
    store32(slot, load32(item));
    store32(slot + 4, load32(item + 4));
    store32(block + 4, count + 1);
    c->gpr[3] = r3;
    return true;
}

/* 0x625868 bsearch(key, base, count, size, compare) -> the element compare(key, element) calls 0, or 0. compare is a
 * function descriptor {code, toc}; it runs as the game's. false: a count of more than 32 bits (never seen). */
bool binary_search_callback(ppu_context* c)
{
    if (c->gpr[5] >> 32) return false;
    uint32_t n = (uint32_t)c->gpr[5];
    Addr result = 0;
    if (n) {
        const Addr key = argInt(c, 3), compare = argInt(c, 7);
        const uint32_t size = (uint32_t)c->gpr[6];
        Addr low = argInt(c, 4);
        KeepLink keep(c);
        StackFrame f(c, 0xB0 - 0x70);
        while (n) {
            const uint32_t half = n >> 1;
            const Addr mid = low + half * size;
            c->gpr[3] = key;
            c->gpr[4] = mid;
            call(c, Method{load32(compare), load32(compare + 4)}, 0x006258EC);
            const int32_t order = (int32_t)(uint32_t)c->gpr[3];
            if (order == 0) { result = mid; break; }
            if (order > 0) { low = mid + size; n = n - half - 1; }
            else n = half;
        }
    }
    returnAddr(c, result);
    return true;
}

/* 0x38ACAC (ring, bytes, alignment) -> a place for that many bytes in the ring {+0xE4 its address, +0xE8 size,
 * +0xEC next byte, +0xF0 the byte the reader is at, +0xF4 the start of this lap}, at an aligned offset that does not
 * cross the end. false: the reader has not freed enough (the game waits for it), or a ring of size 0. */
/* true: the room is there. false: the game's version pops its list of kicked blocks (+0x108), waits for them and moves
 * +0xF0 (a ring of size 0 too): that can run only once, so the check runs it once and does not compare it */
bool ring_buffer_fits(const ppu_context* c)
{
    const Addr ring = argInt(c, 3);
    const uint32_t bytes = argInt(c, 4), mask = argInt(c, 5) - 1;
    const uint32_t size = load32(ring + 0xE8), start = load32(ring + 0xF4);
    if (!size) return false;
    uint32_t at = (load32(ring + 0xEC) + mask) & ~mask;
    const uint32_t offset = (at - start) % size;
    if (offset + bytes > size) at += size - offset;
    return load32(ring + 0xF0) - (at + bytes) <= size;
}
bool ring_buffer_alloc(ppu_context* c)
{
    const Addr ring = argInt(c, 3);
    const uint32_t bytes = argInt(c, 4), mask = argInt(c, 5) - 1;
    const uint32_t size = load32(ring + 0xE8), start = load32(ring + 0xF4);
    if (!size) return false;
    uint32_t at = (load32(ring + 0xEC) + mask) & ~mask;
    const uint32_t offset = (at - start) % size;
    if (offset + bytes > size) at += size - offset;              /* to the start of the next lap */
    const uint32_t end = at + bytes;
    if (load32(ring + 0xF0) - end > size) return false;
    store32(ring + 0xEC, end);
    const uint32_t ahead = at - start;
    if (ahead >= size) store32(ring + 0xF4, start + ahead / size * size);
    returnAddr(c, load32(ring + 0xE4) + ahead % size);
    return true;
}

/* 0x484AD4 (&block, &bytes, &header) -> 1 and the block's header and size (cells * cell bytes + 8), or 0 and zeros */
void get_alloc_block_info(ppu_context* c)
{
    const Addr block = load32(argInt(c, 3)), bytes = argInt(c, 4), header = argInt(c, 5);
    if (!block) {
        store32(bytes, 0);
        store32(header, 0);
        returnInt(c, 0);
        return;
    }
    const Addr h = load32(block);
    store32(header, h);
    store32(bytes, (uint32_t)load8(h + 1) * load8(h + 2) + 8);
    returnInt(c, 1);
}

/* 0x30EFF0 (object, id) -> the first child (list at +0x34, next at +0x24) whose type (its method 0x10) has the id at +4 */
void find_child_by_type_id(ppu_context* c)
{
    const Addr object = argInt(c, 3);
    const uint32_t id = argInt(c, 4);
    Addr child = load32(object + 0x34);
    if (child) {
        KeepLink keep(c);
        StackFrame f(c, 0x90 - 0x70);
        for (; child; child = load32(child + 0x24)) {
            c->gpr[3] = child;
            call(c, method(child, 0x10), 0x0030F04C);
            if (load32((Addr)c->gpr[3] + 4) == id) break;
        }
    }
    returnAddr(c, child);
}

/* 0x65F0A8 (node): takes the node out of the game's global singly linked list (next at +4) */
void list_remove_node(ppu_context* c)
{
    const Addr node = argInt(c, 3);
    for (Addr link = load32(tocWord(c, -0x7E58) - 0x7FE0);;) {
        const Addr e = load32(link);
        if (!e) return;
        if (e == node) { store32(link, load32(node + 4)); return; }
        link = e + 4;
    }
}

/* 0x671A34 (map, &key) -> the value's place (entry +8) of the key in a map {buckets, table}, entries {key, key, value,
 * next at +0xC}, or 0 */
void hashmap_find(ppu_context* c)
{
    const Addr map = argInt(c, 3);
    const uint32_t n = load32(map);
    Addr result = 0;
    if (n) {
        const uint32_t key = load32(argInt(c, 4));
        for (Addr e = load32(load32(map + 4) + 4u * (key % n)); e; e = load32(e + 0xC))
            if (load32(e) == key && load32(e + 4) == key) { result = e + 8; break; }
    }
    returnAddr(c, result);
}

/* 0x33B85C (list, address, handle) -> the handle the place had before, -1 = none. list {origin, pairs {data, count}}
 * sorted by key = address - origin. A handle > 18 is set (inserted at its sorted place by the game's 0x6AD358, which
 * may grow the array); another one takes the place out. */
void handle_binary_search_insert(ppu_context* c)
{
    const Addr list = argInt(c, 3), pairs = list + 4;
    const int32_t key = (int32_t)(argInt(c, 4) - load32(list));
    const uint32_t handle = argInt(c, 5);
    const bool keepIt = (int32_t)handle > 18;                    /* 0x4CE6F0 */
    int32_t low = 0, high = (int32_t)load32(pairs + 4);
    while (low < high) {
        const int32_t mid = (int32_t)((uint32_t)low + (uint32_t)high) / 2;
        const int32_t k = (int32_t)load32(load32(pairs) + 8u * (uint32_t)mid);
        if (key > k) { low = mid + 1; continue; }
        high = mid;
        if (key < k) continue;
        const int32_t before = (int32_t)load32(load32(pairs) + 8u * (uint32_t)mid + 4);
        if (keepIt) store32(load32(pairs) + 8u * (uint32_t)mid + 4, handle);
        else eraseAt(pairs, mid, 1);
        returnInt(c, before);
        return;
    }
    if (keepIt) {
        KeepLink keep(c);
        StackFrame f(c, 0xC0 - 0x70);
        const Addr pair = f.room();                              /* the original's sp+0x70 */
        store32(pair, (uint32_t)key);
        store32(pair + 4, handle);
        c->gpr[3] = pairs;
        c->gpr[4] = (uint64_t)(int64_t)high;
        c->gpr[5] = pair;
        callGame(c, 0x006AD358, 0x0033B9C8);
    }
    returnInt(c, -1);
}

/* 0x33B614 (list, address, bytes): every pair of the list (as above) whose key lies in [address, address + bytes) -
 * origin, from the last one down, goes to 0x33DA50 (origin + key, handle) and leaves the list. Nothing for 3 bytes or
 * fewer. */
void render_list_remove_range(ppu_context* c)
{
    const Addr list = argInt(c, 3), pairs = list + 4;
    const uint32_t bytes = argInt(c, 5);
    if ((int32_t)bytes <= 3) return;
    const int32_t low = (int32_t)(argInt(c, 4) - load32(list)), high = (int32_t)(bytes + (uint32_t)low);
    int32_t i = (int32_t)load32(pairs + 4) - 1;
    if (i < 0) return;
    KeepLink keep(c);
    StackFrame f(c, 0xB0 - 0x70);
    for (;; i--) {
        const Addr e = load32(pairs) + 8u * (uint32_t)i;
        const int32_t k = (int32_t)load32(e), handle = (int32_t)load32(e + 4);
        if (k < high) {
            if (k < low) return;
            c->gpr[3] = (uint32_t)k + load32(list);
            c->gpr[4] = (uint64_t)(int64_t)handle;
            callGame(c, 0x0033DA50, 0x0033B6B0);
            eraseAt(pairs, i, 1);
        }
        if (i == 0) return;
    }
}

/* 0x630538 memset(to, byte, bytes) -> to. false: more than 1 MB, a block past the end of the 32-bit space, or a page
 * the engine watches (the game's version stores through the engine). */
bool memset_impl(ppu_context* c)
{
    if (c->gpr[5] >> 32) return false;
    const Addr to = argInt(c, 3);
    const uint32_t n = (uint32_t)c->gpr[5];
    if (!n) return true;
    if (n > (1u << 20) || to + n < to) return false;
    if (!plainPages(to, n)) return false;
    memset(vm_base + to, (int)(uint8_t)c->gpr[4], n);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    const uint64_t stop = (uint64_t)to + n;
    for (uint32_t p = to >> 12, last = (to + n - 1) >> 12; p <= last; p++)
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[p], __ATOMIC_RELAXED) != 1, 0)) {
            /* the page became watched while we wrote: tell the engine, line (128 bytes) by line */
            const uint64_t pageEnd = ((uint64_t)p + 1) << 12;
            const uint64_t end = pageEnd < stop ? pageEnd : stop;
            for (uint64_t a = (uint64_t)p << 12 > to ? (uint64_t)p << 12 : to; a < end;) {
                const uint64_t lineEnd = (a & ~(uint64_t)127) + 128, upTo = lineEnd < end ? lineEnd : end;
                ppu_store_pm_recheck((uint32_t)a, (uint32_t)(upTo - a));
                a = upTo;
            }
        }
    return true;                                                 /* r3 = to, as it came */
}

/* ---- small sets of handles: {first, chunks}; a chunk of 16 bytes {handle, handle, handle, next}, from a pool
 * {+0x20 free chunks (linked by their +0), +0x3C chunks in use} ---- */

/* 0x4E73F8 (set, handle): into the first free place: the set's first word, the first chunk's +4, its +0, or a new
 * chunk in front (the handle at its +8). false: the pool has no free chunk (the game refills it or runs out). */
bool heap_alloc_slot(ppu_context* c)
{
    const Addr set = argInt(c, 3);
    const uint32_t handle = argInt(c, 4);
    if (!load32(set)) { store32(set, handle); return true; }
    const Addr chunk = load32(set + 4);
    if (chunk) {
        if (!load32(chunk + 4)) { store32(chunk + 4, handle); return true; }
        if (!load32(chunk)) { store32(chunk, handle); return true; }
    }
    const Addr pool = load32(tocWord(c, -0x7870) - 0x8000);
    const Addr fresh = load32(pool + 0x20);
    if (!fresh) return false;
    store32(pool + 0x3C, load32(pool + 0x3C) + 1);
    store32(pool + 0x20, load32(fresh));
    store32(fresh + 4, 0);
    store32(fresh, 0);
    store32(fresh + 8, handle);
    store32(fresh + 0xC, chunk);
    store32(set + 4, fresh);
    return true;
}

/* 0x4E7568 (set, handle): takes the handle out; the last one of the first chunk (its first non-zero of +0, +4, +8,
 * those read cleared) fills its place. A first chunk left with nothing at +8 goes back to the pool. */
void heap_remove_slot(ppu_context* c)
{
    const Addr set = argInt(c, 3);
    const uint32_t handle = argInt(c, 4);
    const Addr first = load32(set + 4);
    uint32_t last = 0;
    if (first) {
        last = load32(first);
        store32(first, 0);
        if (!last) {
            last = load32(first + 4);
            store32(first + 4, 0);
            if (!last) {
                last = load32(first + 8);
                store32(first + 8, 0);
            }
        }
    }
    if (load32(set) == handle) store32(set, last);
    else if (last != handle) {
        if (!first) return;
        for (Addr k = first; k; k = load32(k + 0xC)) {
            const int place = load32(k) == handle ? 0 : load32(k + 4) == handle ? 1 : load32(k + 8) == handle ? 2 : -1;
            if (place >= 0) { store32(k + 4u * (uint32_t)place, last); break; }
        }
    }
    if (!first || load32(first + 8)) return;
    const Addr pool = load32(tocWord(c, -0x7870) - 0x8000);
    store32(set + 4, load32(first + 0xC));
    const uint32_t used = load32(pool + 0x3C) - 1;
    const Addr freeChunks = load32(pool + 0x20);
    store32(pool + 0x20, first);
    store32(pool + 0x3C, used);
    store32(first, freeChunks);
}

void setHandle(ppu_context* c, Addr place, Addr object)
{
    const Addr had = load32(place);
    if (had == object) return;
    if (had) { c->gpr[3] = had + 8; c->gpr[4] = place; heap_remove_slot(c); }
    store32(place, object);
    if (!object) return;
    c->gpr[3] = object + 8;
    c->gpr[4] = place;
    if (!heap_alloc_slot(c)) callGame(c, 0x004E73F8, 0x001DB4D4);
}

/* 0x4CF0A4 free(p): nothing for 0 or a block inside the fixed arena [range[0], range[1]); others go to 0x4CF080 (a jump:
 * it returns to our caller) */
void free_ptr(ppu_context* c)
{
    const Addr p = argInt(c, 3);
    if (!p) return;
    c->gpr[3] = p;
    const Addr range = load32(tocWord(c, -0x78FC) - 0x7FE4);
    if (p >= load32(range) && p < load32(range + 4)) return;
    if (groupOn(kHeapGroup)) { heapFreeGlobal(c, p); return; }        /* (S0: the heap's free as PC code) */
    callGame(c, 0x004CF080, (uint32_t)c->lr);
}

/* 0x38BED4 (&owner, node, &first, &end): a node's children in the global table of 16-bit indices: first = table[node
 * +0x12], end = first + the node's count (+8). -1, -1 without an owner or children; node 0 = the owner's root (+0x10). */
void get_child_range(ppu_context* c)
{
    const Addr owner = load32(argInt(c, 3)), first = argInt(c, 5), end = argInt(c, 6);
    if (!owner) {
        store16(first, 0xFFFF);
        store16(end, 0xFFFF);
        returnAddr(c, 0);
        return;
    }
    returnAddr(c, owner);
    const Addr node = argInt(c, 4) ? argInt(c, 4) : load32(owner + 0x10);
    const int16_t count = (int16_t)load16(node + 8);
    if (!count) {
        store16(first, 0xFFFF);
        store16(end, 0xFFFF);
        return;
    }
    const Addr table = load32(load32(tocWord(c, -0x7A78) - 0x8000));
    const int16_t at = (int16_t)load16(2u * load16(node + 0x12) + table);
    store16(first, (uint16_t)at);
    store16(end, (uint16_t)(count + at));
}

/* 0x2C91C (owner, i) -> link i of its part (16-bit, signed) */
void get_adjacency_link(ppu_context* c) { returnInt(c, adjacency(argInt(c, 3), argInt(c, 4))); }

/* 0x324310 (object, bone): bones from 1000 on are counted from the part's own first one (+2 of the table at
 * object+0x190 -> +0x614): such a number goes through the link table and comes back counted from 1000 again */
void bone_index_remap(ppu_context* c)
{
    const Addr table = load32(load32(argInt(c, 3) + 0x190) + 0x614);
    int32_t bone = (int32_t)argInt(c, 4);
    if ((int32_t)((uint32_t)bone - 1000u) >= 0) bone = (int32_t)((uint32_t)bone - 1000u + (uint32_t)(int32_t)(int16_t)load16(table + 2));
    const int32_t link = adjacency(table, (uint32_t)bone);
    const int32_t own = (int32_t)((uint32_t)link - (uint32_t)(int32_t)(int16_t)load16(table + 2));
    returnInt(c, own >= 0 ? (int32_t)((uint32_t)own + 1000u) : link);
}

/* 0x38B644 (out, ring, -, word): a GPU command: the qword goes to the job array of the ring's current half (0x54D348,
 * the game's; a full half first swaps them, 0x38AE0C). out = {+0 ring+0xFF, +1 ring+0x104, +2 the array's count};
 * when the ring has moved on more than a quarter since the last mark (+0xF8), a mark {out's word, ring end} goes to the
 * ring's list at +0x108 (grown by the game's 0x6B486C). -> out */
void gcm_command_alloc(ppu_context* c)
{
    const Addr out = argInt(c, 3), ring = argInt(c, 4), marks = ring + 0x108;
    const uint64_t word = c->gpr[6];
    KeepLink keep(c);
    StackFrame f(c, 0xA0 - 0x70);
    uint32_t half = load32(ring + 0x100);
    {
        const Addr jobs = ring + 28u * half + 0xA4;
        if (load32(jobs + 8) >= load32(jobs + 4) - 2) {           /* r4..r6 are still the caller's */
            c->gpr[3] = ring;
            callGame(c, 0x0038AE0C, 0x0038B7B8);
            half = load32(ring + 0x100);
        }
    }
    uint32_t queued;
    if (groupOn(kJobRingGroup)) {                                /* (S0) 0x54D348 job_array_push_qword: the queue's word */
        const Addr jobs = ring + 28u * half + 0xA4;
        const uint32_t n = load32(jobs + 8);
        store32(jobs + 8, n + 1);
        const Addr at = load32(jobs) + 8u * n;                   /* one 8-byte store, as the game's std */
        if (__builtin_expect(g_ppu_st_pmap[at >> 12] == 1 && !vm_st_resv(at), 1)) {
            const uint64_t v = __builtin_bswap64(word);
            memcpy(vm_base + at, &v, 8);
            __atomic_signal_fence(__ATOMIC_SEQ_CST);
            if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[at >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(at, 8);
        } else
            ppu_lean_st64(at, word);
        queued = n + 1;
        c->gpr[3] = queued;
    } else {
        c->gpr[3] = ring + 28u * half + 0xA4;
        c->gpr[4] = word;
        callGame(c, 0x0054D348, 0x0038B6CC);
        queued = (uint32_t)c->gpr[3];
    }
    const uint8_t lap = load8(ring + 0x104), tag = load8(ring + 0xFF);
    store8(out + 1, lap);
    store8(out, tag);
    const uint32_t next = load32(ring + 0xEC), mark = load32(ring + 0xF8), quarter = load32(ring + 0xE8) >> 2;
    store16(out + 2, (uint16_t)queued);
    if (next - mark > quarter) {
        store32(ring + 0xF8, next);
        uint32_t count = load32(marks + 4);
        if ((int32_t)load32(marks + 0xC) < (int32_t)(count + 1)) {
            c->gpr[3] = marks;
            c->gpr[4] = (uint64_t)(int64_t)(int32_t)(count + 1);
            callGame(c, 0x006B486C, 0x0038B7A8);
            count = load32(marks + 4);
        }
        const Addr e = load32(marks) + 8u * count;
        store8(e, 0xFF);
        store8(e + 1, 0);
        const uint32_t count2 = load32(marks + 4);
        const Addr e2 = load32(marks) + 8u * count2;
        store32(marks + 4, count2 + 1);
        store16(e + 2, 0);
        store32(e2, load32(out));
        store32(e2 + 4, load32(ring + 0xE8) + load32(ring + 0xEC));
    }
    returnAddr(c, out);
}

/* 0x351D88 (queue, r4..r10, f1, 10th argument on the stack) -> 1 and a job entry of 32 bytes filled, or 0 when the
 * queue's list is full. The index comes from the game's atomic 0x6AF654; f1 becomes a half by the game's 0x4F2D34.
 * false: queue+0x90 < 0 (the queue first waits and pushes, 0x351B2C: the game's). */
bool spu_job2_alloc_entry(ppu_context* c)
{
    const Addr queue = argInt(c, 3);
    if ((int32_t)load32(queue + 0x90) < 0) return false;
    const uint32_t r4 = argInt(c, 4), r5 = argInt(c, 5), r6 = argInt(c, 6), r7 = argInt(c, 7), r8 = argInt(c, 8), r9 = argInt(c, 9), r10 = argInt(c, 10);
    const double f1 = c->fpr[1];
    const Addr callerStack = (Addr)c->gpr[1];
    KeepLink keep(c);
    StackFrame f(c, 0xD0 - 0x70);
    c->gpr[3] = queue + (load32(queue + 0x504) << 7) + 0x580;
    callGame(c, 0x006AF654, 0x00351E14);
    c->fpr[1] = f1;
    const Addr e = (Addr)c->gpr[3];
    if (!e) { returnInt(c, 0); return true; }
    store32(e, load32(callerStack + 0x7C));
    store16(e + 0x1C, load16(queue + 0x92));
    const uint32_t serial = load32(queue + 0x94);
    store16(e + 0x1E, (uint16_t)serial);
    store32(queue + 0x94, serial + 1);
    store8(e + 0x1A, (uint8_t)r10);
    store8(e + 0x1B, (uint8_t)r5);
    callGame(c, 0x004F2D34, 0x00351E58);
    store16(e + 0x18, (uint16_t)c->gpr[3]);
    store32(e + 0x10, r4);
    store32(e + 4, r6);
    if (r8) store32(e + 8, r8);
    store32(e + 0x14, r9);
    store32(e + 0xC, r7);
    returnInt(c, 1);
    return true;
}

}   /* namespace game */
