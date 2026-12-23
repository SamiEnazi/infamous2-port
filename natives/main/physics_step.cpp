/* The physics step's main-thread part: 0x4B902C (r3 = the physics object, world+51264), twice a frame.
 *
 * 1. The bodies of the physics object's lists 5, 6 and 7 (+0xB8, +0xC0, +0xC8, linked by +0x58; at most 0x500) are
 *    sorted by their kind (6 bits of +8) and then by +0 (the game's qsort; the same algorithm here, so ties keep
 *    the game's order). A body's place in that order is its index (+0x64, and +0xC of each of its parts).
 * 2. Per body: its parts (+0x50, linked by +0x54) give a box (the min and max of each part's bounds) and a list of
 *    shapes (32 bytes each, not the switched-off ones), sorted by definition and hashed. A body with shapes gets an
 *    output slot (an atomic add on physics+0x40158) and, if there was room, a job record on the job ring: the box,
 *    the world's settings (physics+0x70..0x8F), the body's fields, the hash and the shape list at +0x80; 0x4BB2D0
 *    kicks it (job 213/200). Then 0x4B7AC4.
 * 3. Per body in the same order: wait for its job (0x38B43C), or let the game find its contacts on this thread
 *    (0x4BCE44) when there was no slot or the job gave up; then the contact lists are brought up to date: contacts
 *    of the old frame that the job found again are dropped from the new ones, the rest of the old ones are applied
 *    (0x4B863C), the new ones are copied into nodes of the pool (physics+0x20) and applied, the body's contact pairs
 *    are re-hashed and the dead ones freed. The bodies that changed are woken at the end (their node's +0xD4).
 * 4. The indices go back to 0x7FFFFFFF and every list is freed.
 *
 * The order of the kicks and the indices must not change: each job snapshots the parts, whose +0xC index the kick
 * loop gives them, and the jobs' output is read in kick order (work/maps/physics-rewrite.md).
 * Calls the game for: the allocator, the job ring and kick (0x38ACAC, 0x4BB2D0: their engine hooks run), the waits,
 * 0x4B7AC4, the contact functions 0x4BCE44 / 0x4B863C / 0x4B8410 / 0x292934 / 0x4E8198, and the wake method.
 * Written here: the gather, both sorts, the box, the shape hash, the record, the list work, 0x4B0FF8 (contacts back
 * to the pool), 0x4B7EF4 (re-hash of a pair's contacts) and the iterator fix-ups of 0x676ECC / 0x676F20 / 0x6B1640.
 * The guest's own stack frame (0x2B0 bytes) is kept: the game's functions get the same pointers into it. */
#include <stdio.h>

#include "math3d.h"
#include "physics_step.h"
#include "nan_check.h"
#include "main3_stats.h"
#include "physics_step_parts.h"
#include "physics_s6.h"
#include "pc_physics.h"

namespace game {

/* ---- 0x4B902C ---- */
static int s_busy;
static uint32_t s_statBodies, s_statShapes;
static BodyKey s_bodies[kPartRoom];
static Shapes s_shapes;
static ShapeKey s_shapeKeys[kShapeRoom];

bool physics_step(ppu_context* c)
{
    if (phys::g_on.step && phys::step_run(c)) return true;      /* (pc/phys) only the bodies something happened around */
    if (__atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQUIRE)) return false;
    const Addr physics = argInt(c, 3);
    const Addr data = load32((Addr)c->gpr[2] - 0x7944);
    const uint64_t lr = c->lr;
    {
        StackFrame frame(c, 0x2B0 - 0x70);                  /* the game's own frame: the callees get the same places */
        const Addr sp = (Addr)c->gpr[1];
        c->gpr[3] = load32(data - 0x8000);
        callGame(c, kPushBlock, 0x004B90BC);
        const Addr allocator = load32(data - 0x8000);

        /* the lists on the stack: {elements, count, 5, room}, each allocated with {1, 0, allocator, bytes, 16} */
        auto header = [&](Addr at, uint32_t room) { store32(sp + at, 0); store32(sp + at + 4, 0); store32(sp + at + 8, 5); store32(sp + at + 12, room); };
        auto allocate = [&](Addr at, Addr desc, uint32_t bytes, uint32_t returnAddress) {
            store32(sp + desc, 1); store32(sp + desc + 4, 0); store32(sp + desc + 8, allocator); store32(sp + desc + 12, bytes); store32(sp + desc + 16, 0x10);
            c->gpr[3] = allocator; c->gpr[4] = sp + desc + 12;
            callMethod(c, method(allocator, 0), returnAddress);
            store32(sp + at, (uint32_t)c->gpr[3]);
        };
        header(0x100, 0x500); header(0xF0, 0x500); header(0xE0, 0x400); header(0xD0, 0x500); header(0x84, 0x500); header(0x94, 0x40);
        allocate(0x100, 0x174, 0x1400, 0x004B9164);         /* A: the bodies */
        allocate(0xF0, 0x160, 0x1400, 0x004B91AC);          /* B: every body's parts */
        allocate(0xE0, 0x14C, 0x1000, 0x004B91FC);          /* C: one body's shapes */
        allocate(0xD0, 0x138, 0x3C00, 0x004B9248);          /* D: the kicks {token, body, output slot} */
        allocate(0x84, 0x124, 0x1400, 0x004B929C);          /* E: the bodies to wake */
        allocate(0x94, 0x110, 0x100, 0x004B92F8);           /* F: the flagged shapes */

        /* 1: the bodies, sorted */
        BodyKey* const bodies = s_bodies;
        uint32_t n;
        const bool ours = gatherBodies(physics, data, bodies, n);
        {
            const Addr a = load32(sp + 0x100);
            for (uint32_t i = 0; i < n; i++) store32(a + 4 * i, bodies[i].body);
            store32(sp + 0x104, n);
            if (!ours) {                                    /* (not this game's comparators: its own sort) */
                c->gpr[3] = a; c->gpr[4] = n; c->gpr[5] = 4; c->gpr[6] = load32(data - 0x7FD0);
                callGame(c, kQsort, 0x004B93B0);
                for (uint32_t i = 0; i < n; i++) bodies[i].body = load32(a + 4 * i);
            }
        }

        /* 2: per body its box and shapes, its job kicked (with S6's body kicks, PS3_PC_BODYKICKS: a flush every n-th job
         * and one after the loop, physics_s6.h) */
        s6_body_kicks_open();
        if (n) {
            const Addr ring = load32(load32(data - 0x7FCC));
            const Vec loStart = ps3Flush(loadVec(load32(data - 0x7FC8))), hiStart = ps3Flush(loadVec(load32(data - 0x7FC4)));
            Walk w{0, 0, false};
            Shapes& shapes = s_shapes;
            uint32_t index = 0;                             /* counts the bodies with shapes only (the lift's r15; r17 = i) */
            for (uint32_t i = 0; i < n; i++) {
                const Addr body = bodies[i].body;
                store32(body + 0x64, index);
                BodyOut o;
                shapes.clear();
                walkBody<true>(body, (int32_t)index, loStart, hiStart, sp, w, o, shapes);
                const uint32_t count = shapes.n;            /* (the list at sp+0xE0 and its count are written as in the game) */
                s_statBodies++; s_statShapes += count;
                if (!count) {
                    for (Addr pairs; (pairs = load32(body + 0x7C)) != 0;) { c->gpr[3] = physics; c->gpr[4] = load32(pairs); callGame(c, kFreePair, 0x004B95E4); }
                    continue;
                }
                const Addr list = load32(sp + 0xE0);
                uint32_t hash;
                if (ours && !shapes.over) {
                    sortShapes(s_shapeKeys, shapes);
                    storeMany(list, shapes.s, count);
                    hash = shapeHash(shapes.s, count, body);
                } else {                                    /* (never seen: the game's sort and hash on its list) */
                    c->gpr[3] = list; c->gpr[4] = count; c->gpr[5] = 4; c->gpr[6] = load32(data - 0x7FC0);
                    callGame(c, kQsort, 0x004B9DC0);
                    c->gpr[3] = count; c->gpr[4] = list; c->gpr[5] = body;
                    callGame(c, 0x004B80D8, 0x004B9DD8);
                    hash = (uint32_t)c->gpr[3];
                    if (!shapes.over) for (uint32_t k = 0; k < count; k++) shapes.s[k] = load32(list + 4 * k);
                }

                /* the output slot: 16 bytes of physics+0x40158's area, if there is room (lwarx / stwcx. as in the game) */
                const Addr top = physics + 0x40158;
                const uint32_t end = load32(physics + 0x4015C);
                uint32_t old;
                for (;;) {
                    old = load32(top);
                    c->reserve_addr = top; c->reserve_value = old;
                    ppu_resv_line_note(top);
                    const int done = c->reserve_addr == top && ppu_stwcx32(top, old, old + 0x10);
                    c->reserve_addr = 0;
                    if (done) break;
                }
                const Addr slot = old + 0x10 > end ? 0 : old;

                /* the kick's entry: {token (0xFF = none), body, slot} */
                const uint32_t kicks = load32(sp + 0xD4);
                const Addr entry = load32(sp + 0xD0) + 12 * kicks;
                store8(entry, 0xFF); store8(entry + 1, 0); storeHalf(entry + 2, 0);
                store32(sp + 0xD4, kicks + 1);
                store32(entry + 8, slot);
                store32(entry + 4, body);
                if (slot) {
                    c->gpr[3] = ring; c->gpr[4] = (count * 4 + 0x80) & ~3u; c->gpr[5] = 0x10;
                    callGame(c, kRingAlloc, 0x004B9EA8);
                    const Addr record = (Addr)c->gpr[3];
                    if (!shapes.over) storeMany(record + 0x80, shapes.s, count);
                    else for (uint32_t k = 0; k < count; k++) store32(record + 0x80 + 4 * k, load32(list + 4 * k));
                    storeVecWords(slot, zero());
                    uint32_t rw[29];
                    makeRecord(physics, body, (int32_t)index, o, count, hash, rw);
                    storeWords(record, rw, 22);
                    nanFloats(kGroup, kFn, "job record body box min", record, 4);
                    nanFloats(kGroup, kFn, "job record body box max", record + 0x10, 4);
                    store8(record + 0x58, w.changed ? 1 : 0);
                    storeWords(record + 0x5C, rw + 23, 6);
                    store32(record + 0x74, slot);
                    c->gpr[3] = sp + 0x1A0; c->gpr[4] = record; c->gpr[5] = record + 0x80; c->gpr[6] = load32(body + 0xC);
                    callGame(c, kKick, 0x004B9F90);
                    store32(entry, load32(sp + 0x1A0));
                }
                store32(sp + 0xE4, 0);
                index++;                                    /* (0x4B9F9C: r15 + 1, kicked or not) */
            }
        }
        s6_body_kicks_close(c);
        store32(sp + 0x74, 0);
        c->gpr[3] = physics; c->gpr[4] = sp + 0x94; c->gpr[5] = sp + 0x74; c->gpr[6] = sp + 0x84;
        callGame(c, kAfterKicks, 0x004B9628);
        c->gpr[3] = load32(data - 0x8000);
        callGame(c, kPushBlock, 0x004B9634);
        store32(sp + 0xA8, 0); store32(sp + 0xAC, 5); store32(sp + 0xB0, 0xFFFFFFFFu); store32(sp + 0xA4, 0);   /* G: the contacts found here */

        auto wake = [&](Addr body) {                        /* E: once */
            if (load8(body + 0x79)) return;
            const uint32_t k = load32(sp + 0x88);
            store8(body + 0x79, 1);
            store32(sp + 0x88, k + 1);
            store32(load32(sp + 0x84) + 4 * k, body);
        };

        /* 3: per kick, in kick order: the job's output applied */
        while (load32(sp + 0xD4)) {
            for (int32_t j = 0; j < (int32_t)load32(sp + 0xD4); j++) {
                const Addr entry = load32(sp + 0xD0) + 12u * (uint32_t)j;
                const int32_t pool = (int8_t)load8(entry);
                if (pool >= 0) {
                    c->gpr[3] = load32(data - 0x7FBC) + (uint32_t)pool * 384u; c->gpr[4] = entry; c->gpr[5] = load64(load32(data - 0x7FB8));
                    callGame(c, kWait, 0x004B96B8);
                }
                storeVecWords(sp + 0xC0, zero());
                const Addr slot = load32(entry + 8), body = load32(entry + 4);
                Addr out = slot;
                if (!slot || load8(slot + 8)) {             /* no job, or it gave up: found here */
                    if ((int32_t)load32(sp + 0xB0) <= 0) {
                        store32(sp + 0x18C, 0); store32(sp + 0xB0, 0x80); store32(sp + 0x188, 1);
                        store32(sp + 0x194, 0x8000); store32(sp + 0x198, 0x10); store32(sp + 0x190, allocator);
                        c->gpr[3] = allocator; c->gpr[4] = sp + 0x194;
                        callMethod(c, method(allocator, 0), 0x004B9D98);
                        store32(sp + 0xA4, (uint32_t)c->gpr[3]);
                    }
                    c->gpr[3] = sp + 0xA4; c->gpr[4] = 0;
                    callGame(c, kResize80, 0x004B970C);
                    store32(sp + 0x78, 0);
                    c->gpr[3] = physics; c->gpr[4] = body; c->gpr[5] = sp + 0xC4; c->gpr[6] = sp + 0xA4;
                    callGame(c, kSweep, 0x004B972C);
                    store32(sp + 0xCC, load32(sp + 0xA4));
                    storeHalf(sp + 0xCA, (uint16_t)load32(sp + 0xA8));
                    out = sp + 0xC0;
                    clearList(c, sp + 0x78);
                }
                store32(sp + 0x70, 0);

                /* the old contacts of this body's pairs (0x4B7AC4's list at sp+0x74) move to sp+0x70 */
                {
                    Addr prev = 0;
                    for (Addr cur = load32(sp + 0x74); cur;) {
                        const Addr a = load32(load32(cur) + 4), b = load32(load32(cur + 0x50) + 4);
                        if (a == body || body == b) {
                            const Addr at = prev ? prev + 0xF0 : sp + 0x74;
                            store32(at, load32(cur + 0xF0));
                            store32(cur + 0xF0, 0);
                            moveIterators(c, cur + 0xF0, at);
                            store32(cur + 0xF0, load32(sp + 0x70));
                            store32(sp + 0x70, cur);
                            cur = load32(at);
                        } else {
                            prev = cur;
                            cur = load32(cur + 0xF0);
                        }
                    }
                }
                const uint32_t stamp = load32(out + 4);
                if (load32(body + 0x60) == stamp) {         /* nothing new: the old ones go back to the pool */
                    freeContacts(physics, sp + 0x70);
                    clearList(c, sp + 0x70);
                    continue;
                }
                store32(body + 0x60, stamp);
                wake(body);
                for (Addr at = body + 0x7C;;) {             /* the contacts of pairs with bodies stepped after this one: dropped */
                    const Addr node = load32(at);
                    if (!node) break;
                    at = node + 8;
                    if ((int32_t)load32(load32(node + 4) + 0x64) >= (int32_t)load32(body + 0x64)) freeContacts(physics, load32(node));
                }
                /* old contacts found again are not added twice; the old ones are applied */
                if (Addr node = load32(sp + 0x70)) {
                    const Addr found = load32(out + 0xC);
                    for (uint32_t k = 0; k < load16(out + 0xA); k++) {
                        const Addr rec = found + 256 * k;
                        const uint32_t key = load32(rec + 0xC), other = load32(rec + 0x5C);
                        for (Addr m = load32(sp + 0x70); m; m = load32(m + 0xF0)) {
                            const uint32_t mk = load32(m + 0xC), mo = load32(m + 0x5C);
                            if ((mk == key || key == mo) && other == mo) { store32(rec + 0xEC, 0); break; }
                        }
                    }
                    while (node) {
                        store32(sp + 0x70, load32(node + 0xF0));
                        store32(node + 0xF0, 0);
                        c->gpr[3] = physics; c->gpr[4] = node;
                        callGame(c, kApplyPair, 0x004B98CC);
                        node = load32(sp + 0x70);
                    }
                }
                /* the new ones: into nodes of the pool, applied */
                for (uint32_t k = 0; k < load16(out + 0xA); k++) {
                    const Addr rec = load32(out + 0xC) + 256 * k;
                    if (!load32(rec + 0xEC)) continue;
                    Addr node = load32(physics + 0x20);
                    if (!node) {
                        if (!load32(physics + 0xC)) break;
                        c->gpr[3] = physics;
                        callGame(c, kGrowPool, 0x004B9970);
                        if (!(node = load32(physics + 0x20))) break;
                    }
                    store32(physics + 0x3C, load32(physics + 0x3C) + 1);
                    store32(physics + 0x20, load32(node));
                    uint32_t copy[61];
                    for (int q = 0; q < 61; q++) copy[q] = load32(rec + 4 * q);
                    storeMany(node, copy, 61);
                    if (g_nanCheck) {                       /* the job's contact as copied: the two shapes' vectors, the normal */
                        nanFloats(kGroup, kFn, "contact shape A vectors", node + 0x10, 12);
                        nanFloats(kGroup, kFn, "contact shape B vectors", node + 0x60, 12);
                        nanFloats(kGroup, kFn, "contact normal", node + 0xA0, 4);
                    }
                    c->gpr[3] = physics; c->gpr[4] = node;
                    callGame(c, kApplyPair, 0x004B9924);
                }
                /* the body's pairs: re-hashed, the empty and the finished ones freed. The walk's place is an iterator
                 * {where, next} at sp+0x7C on the game's list of them (the frees move it) */
                {
                    const Addr walkers = load32(data - 0x7FFC), it = sp + 0x7C;
                    store32(it, body + 0x7C);
                    const Addr first = load32(walkers);
                    store32(walkers, it);
                    store32(it + 4, first);
                    for (Addr at = body + 0x7C;;) {
                        const Addr node = load32(at);
                        store32(it, node + 8);
                        if (!node) break;
                        const Addr other = load32(node + 4);
                        if ((int32_t)load32(other + 0x64) < (int32_t)load32(body + 0x64)) { at = node + 8; continue; }
                        wake(other);
                        const Addr pair = load32(node);
                        rehashPair(c, pair);
                        if (!load32(pair)) { c->gpr[3] = physics; c->gpr[4] = pair; callGame(c, kFreePair, 0x004B9CFC); }
                        else if (load8(pair + 0x1C)) freeContacts(physics, pair);
                        at = load32(it);
                    }
                    /* 0x6B1640: off the list of iterators */
                    const Addr list = load32(load32((Addr)c->gpr[2] - 0x7AAC) - 0x7FFC);
                    if (Addr e = load32(list)) {
                        if (e == it) store32(list, load32(it + 4));
                        else
                            for (Addr link = e + 4; (e = load32(link)) != 0; link = e + 4)
                                if (e == it) { store32(link, load32(it + 4)); break; }
                    }
                }
                clearList(c, sp + 0x70);
            }
            /* 0x6E4270 (D, 0) */
            if ((int32_t)load32(sp + 0xD4) <= 0) { c->gpr[3] = sp + 0xD0; c->gpr[4] = 0; callGame(c, kResize12, 0x004B9A98); }
            else store32(sp + 0xD4, 0);
        }
        c->gpr[3] = sp + 0xA4; callGame(c, kFreeArray, 0x004B9AB0);
        c->gpr[3] = load32(data - 0x8000); callGame(c, kPopBlock, 0x004B9ABC);

        /* 4: the output area emptied, the indices back to "none", the woken bodies told */
        store32(physics + 0x40158, load32(physics + 0x40154));
        {
            const Addr a = load32(sp + 0x100);
            for (int32_t i = 0, m = (int32_t)load32(sp + 0x104); i < m; i++) store32(load32(a + 4u * (uint32_t)i) + 0x64, 0x7FFFFFFFu);
            const Addr b = load32(sp + 0xF0);
            for (int32_t i = 0, m = (int32_t)load32(sp + 0xF4); i < m; i++) store32(load32(b + 4u * (uint32_t)i) + 0xC, 0x7FFFFFFFu);
        }
        for (int32_t i = 0; i < (int32_t)load32(sp + 0x88); i++) {
            const Addr body = load32(load32(sp + 0x84) + 4u * (uint32_t)i);
            const Addr owner = load32(body);
            store8(body + 0x79, 0);
            const Addr node = load32(owner + 0x24);
            c->gpr[3] = node;
            callMethod(c, method(node, 0xD4), 0x004B9B90);
        }
        clearList(c, sp + 0x74);
        static const uint16_t kFree[] = {0x94, 0x84, 0xD0, 0xE0, 0xF0, 0x100};
        static const uint32_t kFreeAt[] = {0x004B9BB0, 0x004B9BBC, 0x004B9BC8, 0x004B9BD4, 0x004B9BE0, 0x004B9BEC};
        for (int k = 0; k < 6; k++) { c->gpr[3] = sp + kFree[k]; callGame(c, kFreeArray, kFreeAt[k]); }
        c->gpr[3] = load32(data - 0x8000);
        callGame(c, kPopBlock, 0x004B9BFC);
    }
    c->lr = lr;
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
    {
        static Main3Stat bodiesStat = {"physics_step: bodies (game calls: all)"}, shapesStat = {"physics_step: shapes hashed (items: lists already sorted)"};
        main3Count(bodiesStat, s_statBodies, s_gameCalls);
        main3Count(shapesStat, s_shapesSorted, 0, 4ull * s_statShapes);
        s_statBodies = s_statShapes = 0; s_shapesSorted = s_shapesResorted = 0; s_gameCalls = 0;
    }
    return true;
}

/* ---- the check: the records the game kicks against the ones planned here (reads only) before it runs ---- */
PhysStepCheck g_physStepCheck;
namespace {
struct Planned { uint32_t w[29]; uint8_t changed; bool kick, seen, unchecked; uint32_t r6, first, count; };
struct Plan {
    enum { kShapes = 0x10000 };
    uint32_t bodies, used;
    const ppu_context* c;
    bool skip;
    Planned body[kPartRoom];
    uint32_t shapes[kShapes];
};
}
static Plan s_plan;
static Plan* volatile s_active;
static BodyKey s_planBodies[kPartRoom];
static Shapes s_planShapes;

static void plan(ppu_context* c, Plan& p)
{
    const Addr physics = argInt(c, 3), data = load32((Addr)c->gpr[2] - 0x7944);
    p.bodies = 0; p.used = 0; p.c = c;
    uint32_t n;
    p.skip = !gatherBodies(physics, data, s_planBodies, n);
    if (p.skip) return;
    const Vec loStart = ps3Flush(loadVec(load32(data - 0x7FC8))), hiStart = ps3Flush(loadVec(load32(data - 0x7FC4)));
    Walk w{0, 0, false};
    Shapes& shapes = s_planShapes;
    /* the index (+0x64, the parts' +0xC, the record's +0x54) counts only the bodies with shapes (the lift's r15 goes on
     * at 0x4B9F9C only; r17 counts every body): the plan is kept by that index */
    uint32_t index = 0;
    for (uint32_t i = 0; i < n; i++) {
        const Addr body = s_planBodies[i].body;
        Planned& k = p.body[index];
        BodyOut o;
        shapes.clear();
        walkBody<false>(body, (int32_t)index, loStart, hiStart, 0, w, o, shapes);
        k.kick = shapes.n != 0; k.seen = false;
        if (!k.kick) continue;
        index++;
        k.unchecked = shapes.over || p.used + shapes.n > Plan::kShapes;
        if (k.unchecked) continue;
        sortShapes(s_shapeKeys, shapes);
        makeRecord(physics, body, (int32_t)(index - 1), o, shapes.n, shapeHash(shapes.s, shapes.n, body), k.w);
        k.changed = w.changed ? 1 : 0;
        k.r6 = load32(body + 0xC);
        k.first = p.used; k.count = shapes.n;
        memcpy(p.shapes + p.used, shapes.s, 4 * shapes.n);
        p.used += shapes.n;
    }
    p.bodies = index;
}

static bool sameFloatWord(uint32_t a, uint32_t b) { return a == b || ((a & 0x7FFFFFFFu) > 0x7F800000u && (b & 0x7FFFFFFFu) > 0x7F800000u); }

void physics_step_kick_seen(ppu_context* c)
{
    Plan* p = s_active;
    if (!p || p->c != c || p->skip) return;
    PhysStepCheck& k = g_physStepCheck;
    const Addr record = argInt(c, 4), list = argInt(c, 5);
    const uint32_t index = load32(record + 0x54);
    k.seen++;
    if (index < p->bodies && p->body[index].unchecked) { p->body[index].seen = true; k.unchecked++; return; }
    if (index >= p->bodies || !p->body[index].kick || p->body[index].seen) {
        k.extra++;
        if (k.shown++ < 12) fprintf(stderr, "[main1-check] physics_step: a kick for body index %u that was not planned (body %08X)\n", index, load32(record + 0x40));
        return;
    }
    Planned& e = p->body[index];
    e.seen = true;
    int bad = -1;
    for (int w = 0; w < 29 && bad < 0; w++) {
        if (w == 22) { if (load8(record + 0x58) != e.changed) bad = 0x58; continue; }
        const uint32_t g = load32(record + 4 * w);
        if (w < 8 ? !sameFloatWord(g, e.w[w]) : g != e.w[w]) bad = 4 * w;
    }
    if (bad < 0 && argInt(c, 6) != e.r6) bad = 0x1000;
    if (bad < 0 && list != record + 0x80) bad = 0x1001;
    for (uint32_t s = 0; bad < 0 && s < e.count; s++)
        if (load32(list + 4 * s) != p->shapes[e.first + s]) bad = 0x2000 + (int)s;
    if (bad < 0) return;
    k.wrong++;
    if (k.shown++ < 12) {
        if (bad < 0x74) fprintf(stderr, "[main1-check] physics_step: kick %u (body %08X): record +%02X game %08X, pc %08X\n", index, e.w[16], bad,
                                bad == 0x58 ? load8(record + 0x58) : load32(record + bad), bad == 0x58 ? e.changed : e.w[bad / 4]);
        else if (bad == 0x1000) fprintf(stderr, "[main1-check] physics_step: kick %u (body %08X): r6 game %08X, pc %08X\n", index, e.w[16], argInt(c, 6), e.r6);
        else if (bad == 0x1001) fprintf(stderr, "[main1-check] physics_step: kick %u: the shape list is not at the record's +0x80\n", index);
        else fprintf(stderr, "[main1-check] physics_step: kick %u (body %08X, %u shapes): shape %d game %08X, pc %08X\n", index, e.w[16], e.count, bad - 0x2000,
                     load32(list + 4 * (uint32_t)(bad - 0x2000)), p->shapes[e.first + (uint32_t)(bad - 0x2000)]);
    }
}

void physics_step_check(ppu_context* c, ppu_hook_body body)
{
    PhysStepCheck& k = g_physStepCheck;
    if (__atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQUIRE)) { body(c); return; }
    k.calls++;
    plan(c, s_plan);
    if (s_plan.skip) k.unchecked++;
    s_active = &s_plan;
    body(c);
    s_active = 0;
    for (uint32_t i = 0; i < s_plan.bodies; i++) {
        const Planned& e = s_plan.body[i];
        if (e.kick) { k.planned++; if (!e.seen) k.notKicked++; }
    }
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
}

void physics_step_check_report()
{
    const PhysStepCheck& k = g_physStepCheck;
    if (!k.calls) return;
    fprintf(stderr, "[main1-check] physics_step: %llu steps, %llu steps or kicks not checked, %llu kicks planned, %llu kicked by the game, %llu not the same, %llu not planned,"
                    " %llu planned but not kicked (no room in the output area)\n",
            (unsigned long long)k.calls, (unsigned long long)k.unchecked, (unsigned long long)k.planned, (unsigned long long)k.seen,
            (unsigned long long)k.wrong, (unsigned long long)k.extra, (unsigned long long)k.notKicked);
}

}   /* namespace game */
