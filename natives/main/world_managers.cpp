/* S4c, the world managers, as PC code (native/s4c, 2026-12-22). See s4c.h for the groups and the plan (work/maps/main-thread-systems-plan.md 6.4).
 *
 * What is gone, per group (counts in PS3_PC_MAIN3_STATS=1):
 *  - SKIN: 0x32D444 ran a 0xD0-byte frame and two loads to learn "nothing changed" (+0x1D4 == +0xF0: the stamp the function writes
 *    itself when it re-skins; its only input is +0xF0, which whoever changes the skin's state bumps). Clean: no call at all.
 *  - ATTACH: the translated 0x32771C, its thunk 0x4A8E0C (vt+0xA8), the thunk 0x4A8DCC (vt+0x98) of 0x325514, the visibility chain
 *    0x1BDB68 (a loop over the owner chain, inline in the lift too), the children loop's type call (vt+0x10 one-line getters
 *    read from the table of contents instead of called); what stays: the virtual calls that do the work, 0x139350, 0x294BB8.
 *  - GRID: 0x278C04's frame, its 0x283850 per cell, its iterator (0x4D9024 / 0x4D9070) in guest memory.
 * Same calls with the same arguments in the same order, same stores. No float is computed; the only floats written are the bone
 * matrices 0x325514 copies (as they are: NaN-looked-at, nan_check.h).
 *
 * Check (PS3_PC_S4C_CHECK=1): SKIN: the game's body runs on a snapshot of the entity when the PC decides "clean" and must not change
 * it; ATTACH: every PC decision that is not a copy of the game's own reads (the chain 0x1BDB68, the type getters) is also asked
 * of the game, and 0x325514's copy is recomputed from what the game left; GRID: the PC pass runs first (its one lasting write, the
 * mark of an object that did not fit, is taken back), then the game's, and the count, the list and that mark are compared. */
#include <stdio.h>
#include <stdlib.h>

#include "s4c_common.h"
#include "trail.h"

namespace game {
namespace {

enum : uint32_t { kChainVisible = 0x001BDB68, kVisibilityUpdate = 0x00139350, kRefreshBones = 0x00294BB8, kScriptQueueFlush = 0x00324388 };
const Addr kTypesAt = kToc - 0x77FC;                              /* the type getters' base: lwz r30,-0x77FC(r2) */

bool s_check;


/* 16-byte blocks of guest memory copied as they are (lvx / stvx: both addresses rounded down to 16) */
PC_INLINE void copyBlocks(Addr to, Addr from, uint32_t blocks)
{
    to &= ~15u; from &= ~15u;
    for (uint32_t k = 0; k < blocks; k++, to += 16, from += 16) {
        if (__builtin_expect(g_ppu_st_pmap[to >> 12] == 1, 1)) {
            memmove(vm_base + to, vm_base + from, 16);
            __atomic_signal_fence(__ATOMIC_SEQ_CST);
            if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[to >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(to, 16);
        } else
            for (uint32_t w = 0; w < 16; w += 4) ppu_lean_st32(to + w, load32(from + w));
    }
}

/* ---- the check's tallies ---- */
struct Tally { const char* name; uint64_t calls, off, skipped; int shown; };
Tally s_ckSkin = {"skin dirty (0x32D444): clean, the game's body left the entity alone"},
      s_ckChain = {"chain visible (0x1BDB68)"}, s_ckType = {"children's type getter (vt+0x10 one-liners)"},
      s_ckBones = {"post destroy (0x325514): second bone set = the skeleton's"},
      s_ckGather = {"gather_visible_objects (0x278C04): count, list, overflow mark"};
void tally(Tally& t, bool same, Addr at, uint32_t pc, uint32_t game)
{
    t.calls++;
    if (same) return;
    t.off++;
    if (t.shown < 12) { t.shown++; fprintf(stderr, "[s4c-check] %s at %08X: pc %08X, game %08X\n", t.name, at, pc, game); }
}

Main3Stat s_statSkin = {"skin_dirty: entities (items = clean, game = dirty, to the game)"},
          s_statAttach = {"attach_children: entities (items = children walked)"},
          s_statPost = {"post_destroy: entities (items = bones copied)"},
          s_statGather = {"gather_objects: queries (items = objects gathered)"};

/* ---- the children's type (vt+0x10): the game's one-line getters
 *   std r30,-16(r1); lwz r30,-0x77FC(r2); lwz r3,D(r30); ld r30,-16(r1); blr     -> [[TOC-0x77FC] + D]
 * (their save of r30 below the stack pointer is dead); their words are compared before one is read natively. ---- */
enum Kind : uint8_t { kCall = 0, kTypeGetter };
struct Devirt { uint32_t code; uint8_t kind; int16_t d; };
__thread Devirt t_devirt[512];
PC_INLINE const Devirt& devirt(Method m)
{
    Devirt& d = t_devirt[(m.code >> 2) & 511u];
    if (__builtin_expect(d.code == m.code && m.code, 1)) return d;
    d.code = m.code; d.kind = kCall; d.d = 0;
    if (m.toc != kToc) return d;
    if (m.code >= 0x10000u && m.code < 0x00918000u && !(m.code & 3u)) {
        const uint32_t w2 = load32(m.code + 8);
        if (load32(m.code) == 0xFBC1FFF0u && load32(m.code + 4) == 0x83C28804u && (w2 & 0xFFFF0000u) == 0x807E0000u &&
            load32(m.code + 12) == 0xEBC1FFF0u && load32(m.code + 16) == 0x4E800020u) {
            d.kind = kTypeGetter; d.d = (int16_t)(w2 & 0xFFFFu);
        }
    }
    return d;
}
Addr typeOf(ppu_context* c, Addr object, uint32_t returnAddress)
{
    const Method m = method(object, 0x10);
    const Devirt& d = devirt(m);
    if (d.kind == kTypeGetter) {
        const Addr pc = load32(load32(kTypesAt) + (uint32_t)(int32_t)d.d);
        if (__builtin_expect(!s_check, 1)) return pc;
        c->gpr[3] = object;
        callMethod(c, m, returnAddress);
        tally(s_ckType, (Addr)c->gpr[3] == pc, object, pc, (Addr)c->gpr[3]);
        return (Addr)c->gpr[3];
    }
    c->gpr[3] = object;
    callMethod(c, m, returnAddress);
    return (Addr)c->gpr[3];
}

/* 0x1BDB68: 1 when no node of the owner chain (+0x1C) has its byte +0x58 set (a null start: 1) */
PC_INLINE bool chainClear(Addr a)
{
    if (!a) return true;
    if (load8(a + 0x58)) return false;
    for (;;) {
        a = load32(a + 0x1C);
        if (!a) return true;
        if (load8(a + 0x58)) return false;
    }
}

}   /* namespace */

/* ======================================== SKIN: 0x32D444 ======================================== */
bool skin_dirty(ppu_context* c)
{
    const Addr e = argInt(c, 3);
    const bool clean = (int32_t)load32(e + 0x1D4) == (int32_t)load32(e + 0xF0);
    main3Count(s_statSkin, clean ? 1 : 0, clean ? 0 : 1);
    return clean;
}
void skin_dirty_check(ppu_context* c, ppu_hook_body body)
{
    const Addr e = argInt(c, 3);
    if (!skin_dirty(c)) { runBody(c, body); return; }            /* dirty: the game's */
    enum { kBytes = 0x300 };
    static uint8_t before[kBytes];
    memcpy(before, vm_base + e, kBytes);
    const uint64_t r3 = c->gpr[3];
    runBody(c, body);
    tally(s_ckSkin, !memcmp(before, vm_base + e, kBytes) && c->gpr[3] == r3, e, (uint32_t)r3, (uint32_t)c->gpr[3]);
}

/* ======================================== ATTACH: 0x32771C, 0x325514 ======================================== */
void attach_children(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr self = argInt(c, 3);
    uint32_t walked = 0;
    const uint32_t calls0 = t_gameCalls;
    {
        StackFrame f(c, 0x20);
        c->gpr[3] = self;                                        /* 0x4A8E0C: vt+0xA8 */
        callMethod(c, method(self, 0xA8), 0x00327748);
        c->gpr[3] = self;                                        /* vt+0x124 */
        callMethod(c, method(self, 0x124), 0x0032776C);
        const Addr owner = load32(self + 0x190);
        if (owner) {
            const Addr set = load32(owner + 0x614);
            if (set && load16(set)) {
                c->gpr[3] = self; c->gpr[4] = 0;                 /* vt+0x94 (0x32D444 in most classes) */
                callMethod(c, method(self, 0x94), 0x003278C0);
            }
        }
        const bool clear = chainClear(self);
        if (__builtin_expect(s_check, 0)) {
            c->gpr[3] = self;
            callGame(c, kChainVisible, 0x003277A4);
            tally(s_ckChain, ((uint8_t)c->gpr[3] != 0) == clear, self, clear, (uint8_t)c->gpr[3]);
        }
        if (clear) {
            c->gpr[3] = load32(self + 0x128);
            callGame(c, kVisibilityUpdate, 0x00327884);
            c->gpr[3] = self + 0x130;
            callGame(c, kRefreshBones, 0x00327894);
        }
        /* the children: a list from +0x110, each link at +0x20 of its node, ended by the node in +0x118 */
        Addr p = self + 0x110;
        uint32_t end = load32(self + 0x118);
        Addr child = 0;
        for (;;) {
            child = load32(p);
            p = child + 0x20;
            if ((int32_t)end == (int32_t)child) break;
            if (!child) continue;                                /* (the game reads [0x20] then) */
            const Addr type = typeOf(c, child, 0x003277F8);
            const int32_t id = (int32_t)load32(type + 4);
            if (id > 4 && id <= 0xD9) {
                c->gpr[3] = child;
                callMethod(c, method(child, 0x98), 0x00327834);
                walked++;
            }
            end = load32(self + 0x118);
        }
        c->gpr[3] = child;
    }
    c->lr = lr;
    main3Count(s_statAttach, walked, t_gameCalls - calls0);
}

void post_destroy(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr self = argInt(c, 3);
    const uint32_t calls0 = t_gameCalls;
    uint32_t bones = 0;
    {
        StackFrame f(c, 0x20);
        c->gpr[3] = self;                                        /* 0x4A8DCC: vt+0x98 */
        callMethod(c, method(self, 0x98), 0x0032553C);
        if (load8(self + 0x59)) {                                /* 0x294C88: the second set of bone matrices */
            const Addr proxy = self + 0x130, skeleton = load32(proxy + 0x24), set = load32(proxy + 4);
            store32(proxy + 0x18, load32(skeleton + 0xF0));
            if (set) {
                const uint32_t n = load16(set + 0xA);
                if (n) {
                    const Addr index = load32(load32(proxy) + 0xBC), bonesAt = load32(skeleton + 0xF8);
                    const Addr first = (set + 0x10 + (n << 6)) & ~15u;
                    for (uint32_t i = 0; i < n; i++) copyBlocks(first + 64u * i, bonesAt + ((load32(index + 4 * i) + 1u) << 6), 4);
                    bones = n;
                    nanVecs(kS4cAttachGroup, "post_destroy", "bone matrix (second set)", first, 4 * n);
                }
            }
        }
    }
    c->gpr[3] = self;                                            /* b 0x324388, from 0x325514's caller */
    callGame(c, kScriptQueueFlush, (uint32_t)lr);
    c->lr = lr;
    main3Count(s_statPost, bones, t_gameCalls - calls0);
}
void post_destroy_check(ppu_context* c, ppu_hook_body body)
{
    const Addr self = argInt(c, 3);
    runBody(c, body);
    if (!load8(self + 0x59)) return;
    const Addr proxy = self + 0x130, skeleton = load32(proxy + 0x24), set = load32(proxy + 4);
    if (!set || !load16(set + 0xA)) return;
    const uint32_t n = load16(set + 0xA);
    const Addr index = load32(load32(proxy) + 0xBC), bonesAt = load32(skeleton + 0xF8), first = (set + 0x10 + (n << 6)) & ~15u;
    bool same = load32(proxy + 0x18) == load32(skeleton + 0xF0);
    for (uint32_t i = 0; i < n && same; i++)
        same = !memcmp(vm_base + first + 64u * i, vm_base + ((bonesAt + ((load32(index + 4 * i) + 1u) << 6)) & ~15u), 64);
    tally(s_ckBones, same, self, 0, 0);
}

/* ======================================== GRID: 0x278C04 ======================================== */
namespace {
Addr s_overflow;                                                 /* the object marked that did not fit (the game leaves its mark set) */
int32_t gatherPc(Addr grid, int32_t n, Addr cells, uint32_t layer, int32_t max, Addr out)
{
    if (layer > 2) layer = 0;
    s_overflow = 0;
    int32_t count = 0;
    if (n <= 0) return 0;
    const Addr base = grid + 0x10, cellTable = load32(base + 8);
    bool full = false;
    for (int32_t i = 0; i != n && !full; i++) {
        const uint32_t id = load32(cells + 4u * (uint32_t)i);
        const Addr slot = 12u * ((id & 0x3Fu) + (((id >> 16) & 0x3Fu) << 6)) + cellTable;
        Cursor it;
        it.start(slot + 4 * layer);
        for (Addr o = it.next(); (int32_t)o != 0; o = it.next()) {
            if (load8(o + 0x54)) continue;
            store8(o + 0x54, 1);
            if (!(count < max)) { s_overflow = o; full = true; break; }
            store32(out + 4u * (uint32_t)count, o);
            count++;
        }
    }
    for (int32_t k = 0; k < count; k++) store8(load32(out + 4u * (uint32_t)k) + 0x54, 0);
    return count;
}
}   /* namespace */

void gather_objects(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const int32_t n = gatherPc(argInt(c, 3), (int32_t)argInt(c, 4), argInt(c, 5), argInt(c, 6), (int32_t)argInt(c, 7), argInt(c, 8));
    c->lr = lr;
    returnInt(c, n);
    main3Count(s_statGather, n > 0 ? (uint64_t)n : 0, 0);
}
void gather_objects_check(ppu_context* c, ppu_hook_body body)
{
    const ppu_context entry = *c;
    const Addr out = argInt(c, 8);
    const int32_t max = (int32_t)argInt(c, 7);
    if (max < 0 || max > 256) { gather_objects(c); return; }     /* (beyond what the check keeps: the PC pass alone) */
    static uint32_t before[256], pc[256];
    for (int32_t k = 0; k < max; k++) before[k] = load32(out + 4u * (uint32_t)k);
    gather_objects(c);
    const int32_t pcCount = (int32_t)(uint32_t)c->gpr[3];
    for (int32_t k = 0; k < max; k++) pc[k] = load32(out + 4u * (uint32_t)k);
    const Addr overflow = s_overflow;
    if (overflow) store8(overflow + 0x54, 0);                    /* take back the one lasting write */
    for (int32_t k = 0; k < max; k++) store32(out + 4u * (uint32_t)k, before[k]);
    *c = entry;
    runBody(c, body);
    const int32_t gameCount = (int32_t)(uint32_t)c->gpr[3];
    bool same = pcCount == gameCount;
    for (int32_t k = 0; same && k < (gameCount < max ? gameCount : max); k++) same = pc[k] == load32(out + 4u * (uint32_t)k);
    if (same && overflow) same = load8(overflow + 0x54) == 1;    /* the game leaves it marked, too */
    tally(s_ckGather, same, entry.gpr[3], (uint32_t)pcCount, (uint32_t)gameCount);
}

/* ======================================== install, report ======================================== */
bool s4c_install(bool check)
{
    /* (no guest memory here: this runs before the game is loaded) */
    s_check = check;
    world_traffic_install();
    world_zones_install();
    return true;
}
void s4c_check_report()
{
    const Tally* all[] = {&s_ckSkin, &s_ckChain, &s_ckType, &s_ckBones, &s_ckGather};
    for (const Tally* t : all)
        if (t->calls || t->skipped)
            fprintf(stderr, "[s4c-check] %-70s %10llu compared, %llu not the same, %llu not comparable\n", t->name,
                    (unsigned long long)t->calls, (unsigned long long)t->off, (unsigned long long)t->skipped);
}

}   /* namespace game */
