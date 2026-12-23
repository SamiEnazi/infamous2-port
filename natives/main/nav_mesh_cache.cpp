/* S6 group 75 PS3_PC_MESHCACHE (native/left1): the obstacles' collision meshes kept while their source is unchanged.
 *
 * What the game does (0x2827D4 character / obstacle collision, once a frame): an obstacle entity whose node update
 * 0x289990 runs with its byte +0x100 set queues itself (0x278224, add-unique) on the obstacle system's list +0x23C
 * (system = 0xA784F0; 3.4 / 2.2 / 3.7 a frame crowd / fly / fight), every frame, moved or not. 0x27632C then, for the
 * whole list: matches the listeners of +0x1D0 to their entity, removes every queued entity's mesh from the
 * triangulator 0xA3C8F0 (0xD3E7C by the region record's id +8), sorts the list (0x629138, comparator 0xD1A64), and
 * for each entity: copies its matrix into its region slot (0x2762C0 -> 0x275D6C: the slot's geometry into world space),
 * builds the collision mesh per layer bit of [0x74986C] (0x273F74: 0x272970 topology, 0x2702A0, 0x270B10, then
 * 0xD40C8 into the triangulator) and triangulates it (0xD312C -> 0xD28E8 ear clipping); then the list is emptied and
 * the listeners told (vt+8 with the entity, or 0 when the triangulator has nothing for it, 0xD193C).
 *
 * Here: 0x27632C as PC code, the same calls in the same order, except that an entity whose build would read exactly
 * what its last build read, and whose mesh nobody touched since, keeps its mesh: no removal, no slot copy, no build,
 * no triangulation (its listeners are told as before; 0xD193C sees the same mesh).
 *
 * What the build reads (from the code of 0x2762C0, 0x275D6C, 0x273F74, 0x273F34, 0x272970, 0x2702A0, 0x270B10,
 * 0xD40C8, 0xD312C, 0x26D060 / 0x26D09C / 0x26D134), and how each is covered:
 *   a. the entity, its handle +0x104, the region record from the system's pool +0x60 (0x4E84D4), the record's id +8
 *      and slot index +0x10                                                          -> compared (key)
 *   b. the matrix the slot copies: [[slot+0x40]+4]+0xB0, 64 bytes                     -> compared byte for byte
 *   c. the region slot [world+0x14] + 160 x index, all 160 bytes (the copied matrix, the asset +0x44, the record
 *      bases +0x4C / +0x50, the world-space arrays' headers +0x54..)                  -> compared byte for byte
 *   d. the region's own link records: 112-byte ones [world+0x24] from slot+0x4C, [asset+0xD8+0x28] of them, and 72-byte
 *      ones [world+0x34] from slot+0x50, [asset+0xD8+0x30] of them (positions 0x275D6C writes and 0x272970 reads, link
 *      partners +0x24)                                                               -> compared byte for byte
 *   e. the world's header words +0x14..+0x44 (the three arrays' bases and counts)    -> compared
 *   f. the layer mask word [0x74986C] and the entity's type (vt+0x10 -> +4: 177 takes 0x26DF6C, never cached)
 *                                                                                    -> compared
 *   g. the asset's own tables (+0xD8.. arrays, +0xFC, +0x104: level data, written only when the region is loaded) and
 *      the link partners' slot fields +0x44 / +0x4C / +0x50 and records +0x20 / +0x24 (0x26D134): changed only when
 *      regions are added, removed or linked, which is 0x2777FC's work (+0x198 / +0x18C count differs), always
 *      followed by 0x2755E0's rebuild branch (byte +0x218), which runs 0xD3844 over the whole triangulator ->
 *      every kept mesh dropped (the epoch below)
 *   h. the triangulator itself: its mesh for the id. Every function that changes a mesh is hooked here (attempt:
 *      counted, then the game's own runs): 0xD3E7C remove (one id, or all with -1), 0xD40C8 add (an id), 0xD3844
 *      remap (all), 0xD312C triangulate (outside this pass: all). Each bumps the id's stamp or the epoch; a kept mesh
 *      needs its stamp and the epoch unchanged since its build, and the triangulator's slot for the id still holding
 *      the block it built.
 *   Floats are compared as bits (-0 / +0 or two NaNs with other bits: rebuilt). Nothing here computes a float.
 * Not the same bytes: a kept mesh stays where it is in the triangulator's arrays instead of moving to their end (the
 * game removes and appends every queued one each frame); the meshes, ids and answers are the same.
 *
 * Declined (the game's own 0x27632C runs, every kept mesh dropped): an entry 0, a handle -1 or a record 0 in the list
 * (the game's removal with id -1 clears the whole triangulator), more than 4,096 entries. Not kept (always rebuilt):
 * type 177, two queued entities with the same id, records past 4,096, ids past 65,535.
 *
 * Check (PS3_PC_S6_CHECK=1): a mesh that would be kept is rebuilt anyway and its faces (count, the 16-byte points of
 * each, the face words), meshes (flags, ranges, the 80-byte edges, the items' counts) compared with the kept one;
 * lines "[s6-check] mesh cache". PS3_PC_MAIN3_STATS=1: "s6 mesh cache" (entities, rebuilt). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "physics_s6.h"
#include "host_array.h"
#include "main3_stats.h"

namespace game {
namespace {

enum : uint32_t {
    kRemove = 0x000D3E7C, kSort = 0x00629138, kSlotMatrix = 0x002762C0, kBuildMesh = 0x00273F74, kBuildSpline = 0x0026DF6C,
    kTriangulate = 0x000D312C, kSetCount = 0x0068C150, kLayerBit = 0x002836D8, kTriHas = 0x000D193C, kListFree = 0x0068B9D8,
    kBitIndex = 0x004F3210,
};
const Addr kTriAt = 0x009A8424;          /* -> the triangulator (0xA3C8F0) */
const Addr kWorldAt = 0x009A8450;        /* -> the nav world (0xA78440) */
const Addr kCompareAt = 0x009A84D8;      /* the sort's comparator descriptor (0xD1A64) */
const Addr kMaskAt = 0x009A84DC;         /* -> the layer mask word */
const Addr kHandlePoolAt = 0x009A87A8;   /* -> the handle pool 0x286140 reads (the system's +0x60) */
enum { kMaxList = 4096, kMaxRecords = 4096, kMaxId = 65536 };

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* 0x4E84D4 (a read-only leaf of S0's, copied): the pool's element for a handle, 0 outside */
Addr poolAt(Addr pool, uint32_t handle)
{
    const int32_t d = (int32_t)(handle - load32(pool + 0x34));
    const int32_t blocks = (int32_t)load32(pool + 0x28);
    if (d < 0 || blocks == 0) return 0;
    const int32_t first = (int32_t)load32(pool + 4);
    const int32_t rest = d - first;
    const Addr table = load32(pool + 0x24);
    if (rest < 0) return (uint32_t)d * load32(pool + 0x18) + load32(table);
    const int32_t per = (int32_t)load32(pool + 0xC);
    const int32_t q = (per == 0 || (rest == INT32_MIN && per == -1)) ? 0 : rest / per;
    const int32_t at = q + (first != 0);
    if (at >= blocks) return 0;
    return ((uint32_t)rest - (uint32_t)q * (uint32_t)per) * load32(pool + 0x18) + load32(table + 4u * (uint32_t)at);
}

/* ---- the triangulator's change stamps ---- */
uint32_t s_epoch = 1;                                    /* every kept mesh is dropped when this moves */
uint32_t s_idStamp[kMaxId];                              /* per id: bumped by every removal / add of that id */
__thread int t_inPass;                                   /* inside this file's 0x27632C: its own triangulate calls */
PC_INLINE void bumpAll() { __atomic_add_fetch(&s_epoch, 1, __ATOMIC_ACQ_REL); }
PC_INLINE void bumpId(int32_t id)
{
    if (id >= 0 && id < kMaxId) __atomic_add_fetch(&s_idStamp[id], 1, __ATOMIC_ACQ_REL); else bumpAll();
}

/* ---- what an entity's last build read ---- */
struct Key {
    Addr entity, handle, record, slots, slot, asset, matrixAt;
    int32_t id, index;
    uint32_t mask, type, first112, n112, first72, n72;
    uint32_t header[12];                                 /* world +0x14 .. +0x44 */
    uint8_t slotBytes[160], matrix[64];
};
struct Kept {
    Key key;
    Array<uint8_t> records;                        /* the 112-byte, then the 72-byte link records */
    uint32_t epoch, stamp;
    Addr block;                                          /* the triangulator's slot for the id after the build (0: none) */
};
/* the kept meshes by entity: a flat list (at most kKeptMost, emptied when full), its keys apart so a look-up reads 4 bytes each */
constexpr uint32_t kKeptMost = 1024;
struct KeptList {
    Addr key[kKeptMost + 1];
    Kept* at[kKeptMost + 1];
    uint32_t n;
    int32_t place(Addr e) const { for (uint32_t i = 0; i < n; i++) if (key[i] == e) return (int32_t)i; return -1; }
    Kept* find(Addr e) { const int32_t i = place(e); return i < 0 ? nullptr : at[i]; }
    static void drop(Kept* m) { m->records.release(); free(m); }
    void erase(Addr e) { const int32_t i = place(e); if (i < 0) return; drop(at[i]); n--; key[i] = key[n]; at[i] = at[n]; }
    void clear() { for (uint32_t i = 0; i < n; i++) drop(at[i]); n = 0; }
    Kept& make(Addr e)                                   /* the entity's, a zeroed one when it had none */
    {
        if (Kept* m = find(e)) return *m;
        if (n >= kKeptMost) clear();
        Kept* m = (Kept*)calloc(1, sizeof(Kept));
        if (!m) abort();
        key[n] = e; at[n] = m; n++;
        return *m;
    }
};
KeptList s_kept;

PC_INLINE void copyGuest(uint8_t* to, Addr from, uint32_t n) { memcpy(to, vm_base + from, n); }

/* the key of entity e; false = not to be kept (type 177, sizes past the limits) */
bool makeKey(ppu_context* c, Addr system, Addr e, Key* k, uint32_t typeReturn)
{
    memset(k, 0, sizeof *k);
    k->entity = e;
    k->handle = load32(e + 0x104);
    k->record = poolAt(system + 0x60, k->handle);
    if (!k->record) return false;
    k->id = (int32_t)load32(k->record + 8);
    k->index = (int32_t)load32(k->record + 0x10);
    if (k->id < 0 || k->id >= kMaxId || k->index < 0) return false;
    const Addr world = load32(kWorldAt);
    for (int i = 0; i < 12; i++) k->header[i] = load32(world + 0x14 + 4 * i);
    k->slots = load32(world + 0x14);
    k->slot = k->slots + 160u * (uint32_t)k->index;
    copyGuest(k->slotBytes, k->slot, 160);
    k->asset = load32(k->slot + 0x44);
    k->matrixAt = load32(load32(k->slot + 0x40) + 4) + 0xB0;
    copyGuest(k->matrix, k->matrixAt & ~15u, 64);
    k->mask = load32(load32(kMaskAt));
    c->gpr[3] = e;
    call(c, method(e, 0x10), typeReturn);                /* the type getter, as the build loop calls it */
    k->type = load32((Addr)c->gpr[3] + 4);
    if (k->type == 177) return false;
    k->first112 = load32(k->slot + 0x4C); k->n112 = load32(k->asset + 0xD8 + 0x28);
    k->first72 = load32(k->slot + 0x50);  k->n72 = load32(k->asset + 0xD8 + 0x30);
    return k->n112 <= kMaxRecords && k->n72 <= kMaxRecords;
}
void recordBytes(const Key& k, Array<uint8_t>* out)
{
    const Addr world = load32(kWorldAt);
    out->resize(112u * k.n112 + 72u * k.n72);
    if (k.n112) copyGuest(out->data(), load32(world + 0x24) + 112u * k.first112, 112u * k.n112);
    if (k.n72) copyGuest(out->data() + 112u * k.n112, load32(world + 0x34) + 72u * k.first72, 72u * k.n72);
}
PC_INLINE Addr triSlot(Addr tri, int32_t id)
{
    if (id < 0 || (uint32_t)id >= load32(tri + 0x50)) return 0;
    return load32(load32(tri + 0x4C) + 4u * (uint32_t)id);
}

/* ---- the check's digest of a mesh block (faces, meshes) ---- */
struct Digest { int32_t id; Array<uint32_t> words; };
void digest(Addr tri, Addr block, Array<uint32_t>* d)
{
    d->clear();
    if (!block) return;
    const uint32_t b = load32(block + 0xB8), e = load32(block + 0xBC);
    d->push_back(e - b);
    for (uint32_t f = b; f < e && f - b < 4096; f++) {
        const Addr face = load32(tri + 0x5C) + 64u * f;
        const uint32_t n = load32(face + 4);
        d->push_back(n);
        for (uint32_t w = 0x10; w < 0x40; w += 4) d->push_back(load32(face + w));
        const Addr pts = load32(face);
        for (uint32_t i = 0; i < n && i < 4096; i++)
            for (uint32_t w = 0; w < 16; w += 4) d->push_back(load32(pts + 16u * i + w));
    }
    for (Addr m = block + 64; m <= block + 124; m += 60) {
        d->push_back(load32(m + 0x38));
        if (!load32(m + 0x38)) continue;
        d->push_back(load32(m + 0x34) - load32(m + 0x30));
        const uint32_t edges = load32(m + 0x14), items = load32(m + 4);
        d->push_back(edges); d->push_back(items);
        for (uint32_t i = 0; i < edges && i < 4096; i++)
            for (uint32_t w = 0; w < 80; w += 4) d->push_back(load32(load32(m + 0x10) + 80u * i + w));
        for (uint32_t i = 0; i < items && i < 4096; i++) {
            const Addr it = load32(m) + 56u * i;
            d->push_back(load32(it + 4)); d->push_back(load32(it + 12)); d->push_back(load32(it + 28));
            d->push_back(load32(it + 40)); d->push_back(load32(it + 44));
        }
    }
}

bool s_check;
struct CheckCounts { uint64_t kept, same, differ, shown; };
CheckCounts s_ck;
Main3Stat s_stat = {"s6 mesh cache: queued entities (items), rebuilt (game)"};

PC_INLINE bool sameKey(const Key& a, const Key& b) { return memcmp(&a, &b, sizeof a) == 0; }

}   /* namespace */

void s6_mesh_cache_check_mode(bool on) { s_check = on; }

/* 0xD3E7C / 0xD40C8 / 0xD3844 / 0xD312C: counted, then the game's own */
bool nav_tri_remove(ppu_context* c)
{
    const int32_t id = (int32_t)argInt(c, 4);
    if (id == -1) bumpAll(); else bumpId(id);
    return false;
}
bool nav_tri_add(ppu_context* c) { bumpId((int32_t)argInt(c, 7)); return false; }
bool nav_tri_remap(ppu_context*) { bumpAll(); return false; }
bool nav_tri_triangulate(ppu_context*) { if (!t_inPass) bumpAll(); return false; }

/* 0x27632C (r3 the obstacle system) */
bool nav_mesh_rebuild(ppu_context* c)
{
    const Addr sys = argInt(c, 3), list = sys + 0x23C;
    const uint32_t n = load32(list + 4);
    if (!n) return true;                                         /* (r3 stays the system, as the game leaves it) */
    if ((int32_t)n < 0 || n > kMaxList || load32(kHandlePoolAt) != sys + 0x60) { bumpAll(); return false; }
    {
        const Addr data = load32(list);
        for (uint32_t k = 0; k < n; k++) {
            const Addr e = load32(data + 4 * k);
            if (!e || load32(e + 0x104) == 0xFFFFFFFFu || !poolAt(sys + 0x60, load32(e + 0x104))) { bumpAll(); return false; }
        }
    }
    const uint64_t lr = c->lr;
    StackFrame f(c, 0x20);
    const Addr records = f.room(), chain = f.room() + 0x10;      /* the build's one-record array; the listeners' chain */
    const Addr tri = load32(kTriAt);
    t_inPass = 1;
    uint64_t game = 0;
    /* 1. the listeners: each one's id against the list, from its end; a match is chained (+0xC) with its entity (+0x14) */
    store32(chain, 0);
    for (Addr at = sys + 0x1D0;;) {
        const Addr l = load32(at);
        if (!l) break;
        at = l + 4;
        c->gpr[3] = l;
        call(c, method(l, 4), 0x002763C4); game++;
        const int32_t want = (int32_t)c->gpr[3];
        if (want == -1) continue;
        const Addr data = load32(list);
        for (int32_t i = (int32_t)load32(list + 4) - 1; i >= 0; i--) {
            const Addr e = load32(data + 4u * (uint32_t)i);
            const int32_t id = (!e || load32(e + 0x104) == 0xFFFFFFFFu) ? -1 : (int32_t)load32(poolAt(load32(kHandlePoolAt), load32(e + 0x104)) + 8);   /* 0x286140 */
            if (id == want) {
                store32(l + 0xC, load32(chain));
                store32(chain, l);
                store32(l + 0x14, load32(data + 4u * (uint32_t)i));
                break;
            }
        }
    }
    /* which entities keep their mesh: decided before anything is removed */
    Array<Addr> keep;
    Array<Key> keys(n);
    Array<uint8_t> cacheable(n);
    {
        const Addr data = load32(list);
        for (uint32_t k = 0; k < n; k++) cacheable[k] = makeKey(c, sys, load32(data + 4 * k), &keys[k], 0x002765A4);
        game += n;
        for (uint32_t k = 0; k < n; k++)                         /* two queued entities with one id: both rebuilt */
            for (uint32_t j = k + 1; j < n && cacheable[k]; j++)
                if (keys[j].record && keys[j].id == keys[k].id) cacheable[k] = cacheable[j] = 0;
        const uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
        Array<uint8_t> now;
        for (uint32_t k = 0; k < n; k++) {
            if (!cacheable[k]) continue;
            const Kept* had = s_kept.find(keys[k].entity);
            if (!had) continue;
            const Kept& m = *had;
            if (m.epoch != epoch || m.stamp != __atomic_load_n(&s_idStamp[keys[k].id], __ATOMIC_ACQUIRE) || !sameKey(m.key, keys[k])
                || triSlot(tri, keys[k].id) != m.block) continue;
            now.clear();
            recordBytes(keys[k], &now);
            if (!now.sameBytes(m.records)) continue;
            keep.push_back(keys[k].entity);
        }
    }
    auto kept = [&](Addr e) { for (Addr x : keep) if (x == e) return true; return false; };
    /* the check: a kept mesh is rebuilt anyway, its digest compared */
    Array<Digest> before;
    if (s_check) {
        for (Addr e : keep) { Digest& d = before.add(); d.id = s_kept.find(e)->key.id; digest(tri, triSlot(tri, d.id), &d.words); }
        keep.clear();
    }
    /* 2. the removals, in list order */
    {
        for (uint32_t k = 0; k < load32(list + 4); k++) {
            const Addr e = load32(load32(list) + 4 * k);
            if (kept(e)) continue;
            int32_t id = -1;
            if (e && load32(e + 0x104) != 0xFFFFFFFFu) id = (int32_t)load32(poolAt(sys + 0x60, load32(e + 0x104)) + 8);
            c->gpr[3] = tri; c->gpr[4] = (uint64_t)(int64_t)id;
            callGame(c, kRemove, 0x002764B8); game++;
        }
    }
    /* 3. the sort */
    c->gpr[3] = load32(list); c->gpr[4] = load32(list + 4); c->gpr[5] = 4; c->gpr[6] = load32(kCompareAt);
    callGame(c, kSort, 0x002764DC); game++;
    /* 4. the builds, in sorted order */
    uint64_t rebuilt = 0;
    const uint32_t mask = load32(load32(kMaskAt));
    const uint32_t bits = (mask & 2) ? ((mask & ~2u) | 4u) : mask;
    for (uint32_t k = 0; k < load32(list + 4); k++) {
        const Addr e = load32(load32(list) + 4 * k);
        if (kept(e)) continue;
        rebuilt++;
        const Addr rec = poolAt(sys + 0x60, load32(e + 0x104));
        store32(records, rec);
        c->gpr[3] = load32(kWorldAt) + 0x14; c->gpr[4] = (uint64_t)(int64_t)(int32_t)load32(rec + 0x10);
        callGame(c, kSlotMatrix, 0x00276558); game++;
        for (uint32_t rest = bits; rest;) {
            const uint32_t bit = rest & (0u - rest);
            rest &= rest - 1;
            c->gpr[3] = bit;
            callGame(c, kBitIndex, 0x0027673C); game++;
            const int32_t layer = (int32_t)c->gpr[3];
            c->gpr[3] = e;
            call(c, method(e, 0x10), 0x002765A4); game++;
            const bool spline = load32((Addr)c->gpr[3] + 4) == 177;
            c->gpr[3] = sys; c->gpr[4] = 1; c->gpr[5] = records; c->gpr[6] = (uint64_t)(int64_t)layer;
            c->gpr[7] = (uint64_t)(int64_t)(int32_t)load32(rec + 8);
            callGame(c, spline ? kBuildSpline : kBuildMesh, spline ? 0x00276758 : 0x002765E0); game++;
            if (const Addr mesh = (Addr)c->gpr[3]) {
                c->gpr[3] = load32(kTriAt); c->gpr[4] = mesh;
                callGame(c, kTriangulate, 0x002765F4); game++;
            }
        }
    }
    /* what was built is kept for next time (an entity not cacheable: forgotten) */
    {
        const uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
        for (uint32_t k = 0; k < n; k++) {
            if (kept(keys[k].entity)) continue;
            if (!cacheable[k]) { s_kept.erase(keys[k].entity); continue; }
            Key now;
            if (!makeKey(c, sys, keys[k].entity, &now, 0x002765A4)) { s_kept.erase(keys[k].entity); continue; }   /* (the slot as the build left it) */
            game++;
            Kept& m = s_kept.make(keys[k].entity);
            m.key = now;
            recordBytes(now, &m.records);
            m.epoch = epoch;
            m.stamp = __atomic_load_n(&s_idStamp[now.id], __ATOMIC_ACQUIRE);
            m.block = triSlot(tri, now.id);
        }
    }
    /* the check's comparison */
    for (auto& b : before) {
        Array<uint32_t> after;
        digest(tri, triSlot(tri, b.id), &after);
        s_ck.kept++;
        if (after.sameBytes(b.words)) s_ck.same++;
        else {
            s_ck.differ++;
            if (s_ck.shown++ < 8) {
                uint32_t i = 0;
                while (i < after.size() && i < b.words.size() && after[i] == b.words[i]) i++;
                fprintf(stderr, "[s6-check] mesh cache: id %d kept mesh not as the rebuild made it (digest word %u of %u / %u: kept %08X rebuilt %08X)\n", b.id, i,
                        b.words.size(), after.size(), i < b.words.size() ? b.words[i] : 0, i < after.size() ? after[i] : 0);
            }
        }
    }
    /* 5. the list emptied, the listeners told */
    c->gpr[3] = list; c->gpr[4] = 0;
    callGame(c, kSetCount, 0x00276630); game++;
    for (Addr l; (l = load32(chain)) != 0;) {
        const Addr e = load32(l + 0x14);
        store32(chain, load32(l + 0xC));
        store32(l + 0x14, 0);
        store32(l + 0xC, 0);
        int32_t id = -1;                                         /* 0x286140 */
        if (e && load32(e + 0x104) != 0xFFFFFFFFu) id = (int32_t)load32(poolAt(load32(kHandlePoolAt), load32(e + 0x104)) + 8);
        Addr arg = 0;
        if (id != -1) {
            c->gpr[3] = (uint64_t)(int64_t)(int32_t)load32(l + 0x10);
            callGame(c, kLayerBit, 0x00276644); game++;
            const uint64_t layerBit = c->gpr[3];
            c->gpr[3] = load32(kTriAt); c->gpr[4] = (uint64_t)(int64_t)id; c->gpr[5] = layerBit;
            callGame(c, kTriHas, 0x00276658); game++;
            if ((uint32_t)c->gpr[3] != 0) arg = e;
        }
        c->gpr[3] = l; c->gpr[4] = arg;
        call(c, method(l, 8), 0x00276688); game++;
    }
    c->gpr[3] = chain;
    callGame(c, kListFree, 0x002766F0); game++;
    t_inPass = 0;
    c->lr = lr;
    main3Count(s_stat, n, rebuilt);
    (void)game;
    return true;
}

void s6_mesh_cache_check_report()
{
    if (s_ck.kept)
        fprintf(stderr, "[s6-check] mesh cache: %llu kept meshes rebuilt anyway, %llu the same, %llu not the same\n", (unsigned long long)s_ck.kept,
                (unsigned long long)s_ck.same, (unsigned long long)s_ck.differ);
}

}   /* namespace game */
