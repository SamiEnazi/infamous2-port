/* The scene's transforms (transforms.h). */
#include <stdio.h>
#include <stdlib.h>

#include "transforms.h"
#include "scene_nodes.h"
#include "trail.h"
#include "entity_tick.h"
#include "xform_store.h"
#include "nan_check.h"
#include "../../engine/libs/game/inf2_transforms.h"

namespace game {
namespace {

enum : uint32_t { kNodeWorld = 0x004AB698, kStateMachine = 0x004A95A4, kVisibilityItem = 0x004A9EB0, kItemThunk = 0x006E3250 };
bool s_on, s_count;
xf::Store s_store;                                               /* the main thread's */
bool s_made;

struct Counts { uint64_t calls, still, followed, moved, refused, stamped, other, lists, items, notDue, now, after, inTurn, active, gone; };
Counts s_n;
#define COUNT(x, k) do { if (__builtin_expect(s_count, 0)) s_n.x += (uint64_t)(k); } while (0)

PC_INLINE __m128i rawAt(Addr a) { return _mm_loadu_si128((const __m128i*)(vm_base + (a & ~15u))); }
PC_INLINE xf::RawMat rawMatAt(Addr a) { return xf::RawMat{{rawAt(a), rawAt(a + 16), rawAt(a + 32), rawAt(a + 48)}}; }

PC_INLINE void newStamp(Addr node)
{
    const uint32_t serial = load32(kTransformSerial) + 1;
    store32(kTransformSerial, serial);
    store32(node + 0xF0, serial);
}
/* do the node's joints change only with its matrix? (its kind by its getMotion, vt+0x64: the plain node, or an entity: then
 * nothing may drive its joints and it must have no more than its own) */
PC_INLINE bool jointsFollow(Addr node)
{
    const uint32_t kind = method(node, kGetMotion).code;
    if (kind == kNodeMotionCode) return true;
    if (kind != kSkinnedMotionCode) return false;
    return (int32_t)load32(node + 0xFC) <= 1 && !(load32(node + 0x190) | load32(node + 0x1D8) | load32(node + 0x1B4) | load32(node + 0x1B8) | load32(node + 0x1BC));
}

/* A plain local matrix: through the store. */
void updatePlain(Addr at)
{
    const Node n = Node{at};
    s_store.now = load32(kFrameClock + 4);                       /* (only says which rows are old) */
    const int32_t r = s_store.rowOf(at);
    if (__builtin_expect(r < 0, 0)) {                            /* (no memory for a row: as without the store) */
        const Mat4 l = plainLocalMatrix(n);
        const Addr joint = n.parentJointMatrix();
        storeMat4(n.world(), joint ? compose(loadMat4(joint), l) : l);
        newStamp(at);
        return;
    }
    const Addr pivot = n.pivotData(), joint = n.parentJointMatrix();
    const xf::Raw in = {{rawAt(at + 0x70), rawAt(at + 0x80), rawAt(at + 0x90), rawAt(pivot + 0x70), rawAt(pivot + 0x80)}};
    xf::RawMat parent;
    if (joint) parent = rawMatAt(joint);
    const xf::Outcome o = s_store.update((uint32_t)r, in, joint ? &parent : 0);
    COUNT(calls, 1); COUNT(still, o == xf::kStill); COUNT(followed, o == xf::kFollowed); COUNT(moved, o == xf::kMoved); COUNT(refused, o == xf::kRefused);
    /* the matrix in the game's memory is the one it reads: put back when something else wrote there (or the memory is a new node's) */
    const bool there = xf::same(rawMatAt(n.world()), s_store.out[r]);
    if (!there) storeMat4(n.world(), s_store.world[r]);
    if (there && load32(at + 0xF0) != 0 && jointsFollow(at)) return;
    COUNT(stamped, 1);
    newStamp(at);
    nanVecs(kTransformsGroup, "transform_update", "world matrix", n.world(), 4);
}

/* ---- the pass over a tick list ---- */
struct Scratch {
    uint8_t *passive, *due, *when, *below;
    int32_t room;
    bool fit(int32_t n)
    {
        if (n <= room) return true;
        int32_t want = room ? room : 4096;
        while (want < n) want *= 2;
        uint8_t* p = (uint8_t*)realloc(passive, (size_t)want * 4);
        if (!p) return false;
        passive = p; due = p + want; when = p + 2 * (size_t)want; below = p + 3 * (size_t)want; room = want;
        return true;
    }
};
Scratch s_pass;
bool s_planned;

/* the item tables whose tick (vt+8) is the visibility item's (0x6E3250: this - 0xA0, then 0x4A9EB0), by their address */
struct ItemKind { uint32_t table; bool visibility; };
ItemKind s_kinds[256];
PC_INLINE bool visibilityItem(Addr item)
{
    const uint32_t table = load32(item);
    ItemKind& k = s_kinds[(table >> 2) * 2654435761u >> 24];
    if (__builtin_expect(k.table != table, 0)) {
        const uint32_t code = load32(load32(table + 8));
        k.table = table;
        k.visibility = code == kItemThunk;
    }
    return k.visibility;
}
/* is the item's whole tick its transform and its visibility state? */
bool isPassive(Addr item)
{
    if (!item || !visibilityItem(item)) return false;
    const Addr e = item - 0xA0u;
    if (load32(e + 0xF4) && (int32_t)load32(e + 0xA8) == 1) return false;        /* its controller runs */
    return method(e, 0xA4).code == kStateMachine && method(e, 0xA8).code == kNodeWorld && method(e, kGetLocalMatrix).code == kLocalMatrixCode;
}
PC_INLINE void lookAhead(const inf2_xf_list* l, int32_t k)
{
    if (k + 3 >= l->n) return;
    const Addr e = l->items[k + 3] - 0xA0u;
    prefetch(e + 0x40); prefetch(e + 0x80); prefetch(e + 0xC0);
}
/* the item's tick: 0x4A9EB0 without its dispatch */
void tickPassive(ppu_context* c, Addr item)
{
    const Addr e = item - 0xA0u;
    updatePlain(e);
    c->gpr[3] = e;
    c->lr = 0x004A9EF4;
    visibility_state(c);
}
void passBegin(inf2_xf_list* l)
{
    ppu_context* c = (ppu_context*)l->ctx;
    s_planned = false;
    if (!s_pass.fit(l->n)) return;                               /* (no memory: everything ticks) */
    const int32_t n = l->n;
    uint8_t* due = l->due;
    if (!due) { due = s_pass.due; memset(due, 1, (size_t)n); }
    for (int32_t k = 0; k < n; k++) {
        if (!due[k] && l->parents[k] < 0 && l->items[k]) {
            /* its parent is in the other list: it follows when that one's matrix is not the one it was made from */
            const Addr e = l->items[k] - 0xA0u;
            const int32_t r = s_store.find(e);                   /* (what hangs on nothing: no look at the game's memory) */
            if (r >= 0 && s_store.hung[r]) {
                const Addr joint = Node{e}.parentJointMatrix();
                if (joint && !xf::same(rawMatAt(joint), s_store.joint[r])) due[k] = 1;
            }
        }
        /* (a tick not due and under nothing due is never looked at) */
        const int32_t p = l->parents[k];
        if (p >= 0 && p < k && due[p]) due[k] = 1;
        s_pass.passive[k] = due[k] && isPassive(l->items[k]);
    }
    xf::plan(n, l->parents, s_pass.passive, due, s_pass.when, s_pass.below);
    s_planned = true;
    const uint64_t lr = c->lr;
    COUNT(lists, 1); COUNT(items, n);
    for (int32_t k = 0; k < n; k++) {
        switch (s_pass.when[k]) {
        case xf::kNot: l->done[k] = 1; COUNT(notDue, 1); break;
        case xf::kNow: lookAhead(l, k); tickPassive(c, l->items[k]); l->done[k] = 1; COUNT(now, 1); break;
        case xf::kAfter: l->done[k] = 1; COUNT(after, 1); break;
        case xf::kInTurn: COUNT(inTurn, 1); break;
        default: COUNT(active, 1); break;
        }
    }
    c->lr = lr;
}
void passEnd(inf2_xf_list* l)
{
    if (!s_planned) return;
    s_planned = false;
    ppu_context* c = (ppu_context*)l->ctx;
    const uint64_t lr = c->lr;
    for (int32_t k = 0; k < l->n; k++) {
        if (s_pass.when[k] != xf::kAfter) continue;
        /* a tick may have taken it out of the list, or given it a controller */
        if (k >= (int32_t)load32(l->list + 8) || load32(load32(l->list + 4) + 4u * (uint32_t)k) != l->items[k]) { COUNT(gone, 1); continue; }
        lookAhead(l, k);
        if (__builtin_expect(isPassive(l->items[k]), 1)) { tickPassive(c, l->items[k]); continue; }
        c->gpr[3] = l->items[k];
        call(c, method(l->items[k], 8), 0x0032E764);
    }
    c->lr = lr;
}
}   /* namespace */

void transform_update(ppu_context* c)
{
    const Addr at = argInt(c, 3);
    if (!s_made || !mainThread(c)) { node_update_world_matrix(c); return; }
    if (method(at, kGetLocalMatrix).code != kLocalMatrixCode) {  /* a matrix of the class's own: made as before, new only when it is */
        const Node n = Node{at};
        const Mat4 w = worldMatrix(c, n, 0x004AB6E8);
        COUNT(other, 1);
        if (xf::same(xf::raw(w), rawMatAt(n.world())) && load32(at + 0xF0) != 0 && jointsFollow(at)) return;
        storeMat4(n.world(), w);
        newStamp(at);
        return;
    }
    updatePlain(at);
}

void transforms_install(bool on, bool count)
{
    s_count = count;
    if (!on) return;
    s_made = s_store.make(xf::Store::kFirstRows);
    s_on = s_made;
    if (s_on) inf2_xf_install(passBegin, passEnd);
    fprintf(stderr, "[xf] transforms: a world matrix is made when its node moved%s\n", s_on ? "" : " (no memory: off)");
}
void transforms_report()
{
    if (!s_count || !s_on) return;
#define N(x) (unsigned long long)s_n.x
    fprintf(stderr, "[xf] plain nodes %llu: %llu still, %llu followed their parent, %llu moved, %llu refused (not a number); %llu new stamps; %llu with a matrix of their own; %u rows\n", N(calls), N(still), N(followed),
            N(moved), N(refused), N(stamped), N(other), s_store.used);
    fprintf(stderr, "[xf] lists %llu, items %llu: %llu not due, %llu done before the ticks, %llu after, %llu in turn, %llu tick; %llu gone meanwhile\n", N(lists), N(items), N(notDue), N(now), N(after), N(inTurn),
            N(active), N(gone));
#undef N
}

}   /* namespace game */
