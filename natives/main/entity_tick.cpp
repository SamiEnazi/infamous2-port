/* S3, the entity + animation update of the world tick, as PC code (native/sys3, 2026-12-21; work/maps/main-thread-systems-plan.md §3.5).
 *
 * The world tick 0x32E030 (engine/libs/game/inf2_dlogic.c, already PC: the parent-first order is kept across frames there,
 * D_ORDER) calls every item of its two lists through item->vt[+8]. Two kinds of items are nearly all of them (crowd: 384 + 342
 * a frame; 3.3 + 4.9 more per character): an entity's visibility item (thunk 0x6E3250 -> 0x4A9EB0) and an animated entity
 * (thunk 0x6AA824 -> 0x323D8C). On the PS3 each one is a chain of small translated functions and virtual calls:
 *
 *   0x4A9EB0 -> vt+0xA4 = 0x4A95A4 (state machine: its controller's tick, then vt+0xA8 = 0x4AB698 / 0x2BB630, the node's world
 *               matrix) -> 0x4A9CFC (visibility state: vt+0x80 = 0x4A9980 the parent's item, vt+0x10 a one-line type getter,
 *               0x2CFA0 "anim ready", then vt+0x90 only when the state changes)
 *   0x323D8C -> 0x32F24 (the anim job: poll its token, or the owner's update + the pose kick 0x32C04 + 0x2CC34 "fades done")
 *               or vt+0xA4 (0x32557C / 0x35C8D4, PC already) -> 0x4A9CFC -> 0x1BDB68 (no hidden parent) -> 0x139350 + 0x294BB8
 *
 * Here those chains are one PC function per item kind. What is the game's own work stays a call into it (the controller's
 * tick, the world matrix (PC: group 0), the owner's update, the pose kick (PC: POSE), the state setter, the bones); what was
 * only the PS3's way to get there is gone: the thunks (the engine's tick calls past them), the dispatch functions, the
 * getters that only read a field (read here: their code is checked word by word, or their address is one of the
 * game's known one-liners), the "not done" and "nothing changed" answers. Same decisions, same calls with the same arguments
 * in the same order, same stores; no floats are written (0x2CC34 compares two, as the PS3 does: NaN = not equal).
 *
 * Group 41: the pose job's per-frame bookkeeping that 0x32C04 (POSE, PC) still called in the game (0xF35E0 -> 0xF3540 ->
 * 4 x 0x663F48; 0xF38B8 -> 0x33B04 -> 0x647CC8 + 2 x 0x647E1C), and 0x323C8's leaf calls (0x2CA48 the weights record,
 * 0x2C234 the LOD timer, the model's type getter).
 *
 * Check (PS3_PC_MAIN1_CHECK=1): the visibility state (0x4A9CFC) is decided here without any call, then the game's own runs
 * and the state it leaves (+0xA8, which its setter writes) is compared; 0x2CC34 likewise (+0x62C); every getter read here
 * (parent item, type, anim ready, chain visible) is also called in the game and compared, and the game's answer is used;
 * 0xF3540 and 0x33B04 run both ways on the same input (main_thread.cpp's table). Lines "[sys3-check]".
 * Counts (PS3_PC_MAIN3_STATS=1): per kind of item, the items and the calls still made into translated code. */
#include <stdio.h>
#include <stdlib.h>

#include "entity_tick.h"
#include "main3_stats.h"
#include "nan_check.h"
#include "pc_house.h"
#include "trail.h"
#include "updaters_u1.h"
#include "transforms.h"

namespace game {
namespace {

const uint32_t kToc = 0x009DB730;
enum : uint32_t {
    kStateMachine = 0x004A95A4, kParentItem = 0x004A9980, kNodeWorld = 0x004AB698, kNodeWorldIndexed = 0x002BB630,
    kAnimReady = 0x0002CFA0, kVisibilityState = 0x004A9CFC, kHeapKey = 0x001E8ACC, kPoseKick = 0x00032C04,
    kJobDone = 0x0038ABF8, kVisibilityUpdate = 0x00139350, kRefreshBones = 0x00294BB8, kAnimUpdate = 0x00032F24,
    kFadesDone = 0x0002CC34, kChainVisible = 0x001BDB68, kGone1 = 0x001273C4, kGone2 = 0x001266BC, kGone3 = 0x000ADFF4,
    kNodeReset = 0x000F3540, kListReset = 0x00033B04, kLodTimer = 0x0002C1B8,
};
/* globals the functions reach through the table of contents, read through it as the game does (an address of a word of
 * the game's data: the TOC holds a base, the code adds a fixed offset; in this game 0x9A75F8 / 0x9B1394 / 0x9A757C) */
PC_INLINE Addr viaToc(int32_t entry, int32_t d) { return load32(kToc - (uint32_t)entry) + (uint32_t)d; }
#define kJobManagers viaToc(0x7F78, -0x7F60)   /* -> the job managers, 384 bytes each (0x32F24) = 0x99F698 */
#define kClockAt viaToc(0x7F78, -0x7FE8)       /* -> the clock: +4 ticks, +0x24 the other ticks (0x2CC34) = 0x99F610 */
#define kIdleRate viaToc(0x7F78, -0x7FE4)      /* a clip's rate when it stands still, 0.0 (0x2CC34: lfs) = 0x99F614 */
#define kIndexHeapAt viaToc(0x7BB0, -0x7FFC)   /* -> the indexed nodes' heap; +0xB0 (0x2BB630) = 0x9A9398 */
#define kLodStepAt viaToc(0x7F80, -0x7FEC)     /* 0.2, the LOD timer's step (0x2C234: lfs) = 0x99F590 */
const Addr kTypesAt = kToc - 0x77FC;    /* the type getters' base: lwz r30,-0x77FC(r2) */

bool s_check, s_tickOn, s_listsOn;

__thread uint32_t t_gameCalls;                                   /* calls made into translated code (PS3_PC_MAIN3_STATS) */
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { t_gameCalls++; call(c, Method{code, kToc}, returnAddress); }
PC_INLINE void callMethod(ppu_context* c, Method m, uint32_t returnAddress) { t_gameCalls++; call(c, m, returnAddress); }
PC_INLINE uint64_t wide(int32_t v) { return (uint64_t)(int64_t)v; }

/* ---- virtual calls this code answers itself ----
 * Per code address (a descriptor of the module's TOC): one of the game's functions these functions run as PC code, or a
 * one-line type getter, or a call. The type getters (vt+0x10 of every scene object: 0x51216C, 0x512E50, ...) are
 *   std r30,-16(r1); lwz r30,-0x77FC(r2); lwz r3,D(r30); ld r30,-16(r1); blr     -> [[TOC-0x77FC] + D]
 * (their save of r30 below the stack pointer is dead). Their words are compared before one is read natively. */
enum Kind : uint8_t { kCall = 0, kParentGetter, kTypeGetter, kStateMachineKind, kWorldIndexedKind };
struct Devirt { uint32_t code; uint8_t kind; int16_t d; };
__thread Devirt t_devirt[512];
PC_INLINE const Devirt& devirt(Method m)
{
    Devirt& d = t_devirt[(m.code >> 2) & 511u];
    if (__builtin_expect(d.code == m.code && m.code, 1)) return d;
    d.code = m.code; d.kind = kCall; d.d = 0;
    if (m.toc != kToc) return d;
    switch (m.code) {
    case kParentItem: d.kind = kParentGetter; return d;
    case kStateMachine: d.kind = kStateMachineKind; return d;
    case kNodeWorldIndexed: d.kind = kWorldIndexedKind; return d;
    default: break;
    }
    if (m.code >= 0x10000u && m.code < 0x00918000u && !(m.code & 3u)) {
        const uint32_t w2 = load32(m.code + 8);
        if (load32(m.code) == 0xFBC1FFF0u && load32(m.code + 4) == 0x83C28804u && (w2 & 0xFFFF0000u) == 0x807E0000u &&
            load32(m.code + 12) == 0xEBC1FFF0u && load32(m.code + 16) == 0x4E800020u) {
            d.kind = kTypeGetter; d.d = (int16_t)(w2 & 0xFFFFu);
        }
    }
    return d;
}

/* ---- the check's tallies ---- */
struct Tally { const char* name; uint64_t calls, off, skipped; int shown; };
Tally s_ckParent = {"parent item (vt+0x80 = 0x4A9980)"}, s_ckType = {"type getter (vt+0x10 one-liners)"},
      s_ckReady = {"anim ready (0x2CFA0)"}, s_ckChain = {"chain visible (0x1BDB68)"},
      s_ckState = {"visibility state (0x4A9CFC): state after"}, s_ckFades = {"fades done (0x2CC34): +0x62C after"};
const Tally* s_ckLists;                                          /* command_list_reset_check's (once it ran) */
void tally(Tally& t, bool same, Addr at, uint32_t pc, uint32_t game)
{
    t.calls++;
    if (same) return;
    t.off++;
    if (t.shown < 12) { t.shown++; fprintf(stderr, "[sys3-check] %s at %08X: pc %08X, game %08X\n", t.name, at, pc, game); }
}

/* ---- the getters ---- */
PC_INLINE Addr parentItemPc(Addr e)                              /* 0x4A9980 */
{
    const Addr p = load32(e + 0x1C);
    return p && load32(p + 0xA8) != 0xFFFFFFFFu ? p + 0xA0u : 0;
}
/* vt+0x80, from 0x4A9DD8 */
Addr parentItem(ppu_context* c, Addr e)
{
    const Method m = method(e, 0x80);
    if (devirt(m).kind == kParentGetter) {
        const Addr pc = parentItemPc(e);
        if (__builtin_expect(!s_check, 1)) return pc;
        c->gpr[3] = e;
        callMethod(c, m, 0x004A9DDC);
        tally(s_ckParent, (Addr)c->gpr[3] == pc, e, pc, (Addr)c->gpr[3]);
        return (Addr)c->gpr[3];
    }
    c->gpr[3] = e;
    callMethod(c, m, 0x004A9DDC);
    return (Addr)c->gpr[3];
}
PC_INLINE Addr typePc(const Devirt& d) { return load32(load32(kTypesAt) + (uint32_t)(int32_t)d.d); }
bool animReadyPc(Addr a)                                         /* 0x2CFA0 */
{
    if (!load32(a + 0x61C) || !load32(a + 0x62C)) return true;
    return load32(a + 0x614) == 0;                               /* (|x| - 1) >> 31 */
}
bool animReady(ppu_context* c, Addr a)
{
    const bool pc = animReadyPc(a);
    if (__builtin_expect(!s_check, 1)) return pc;
    c->gpr[3] = a;
    callGame(c, kAnimReady, 0x004A9E64);
    const bool game = (uint8_t)c->gpr[3] != 0;
    tally(s_ckReady, game == pc, a, pc, game);
    return game;
}
bool chainVisiblePc(Addr e)                                      /* 0x1BDB68: no one up the parent chain is hidden (+0x58) */
{
    if (!e) return true;
    if (load8(e + 0x58)) return false;
    uint32_t n = 0;
    for (Addr p = load32(e + 0x1C); p && n < (1u << 20); p = load32(p + 0x1C), n++)
        if (load8(p + 0x58)) return false;
    return true;
}
bool chainVisible(ppu_context* c, Addr e)
{
    const bool pc = chainVisiblePc(e);
    if (__builtin_expect(!s_check, 1)) return pc;
    c->gpr[3] = e;
    callGame(c, kChainVisible, 0x00323E4C);
    const bool game = (uint8_t)c->gpr[3] != 0;
    tally(s_ckChain, game == pc, e, pc, game);
    return game;
}

/* ======================================== 0x4A9CFC: the visibility state ========================================
 * 1: its controller (+0xF4) says so (its vt+8 answers 0), or its parent's item is there with a state (+8) of at least
 *    (own +0x60 == -1); 0: a scene object of type 6..170 whose animation is not ready or that has one of the three
 *    objects +0x1B4/+0x1B8/+0x1BC; else -1. Only a change calls the setter (vt+0x90), which writes it at +0xA8 (the item's
 *    +8) and puts the item in or out of the world's tick list.
 * dry: no call at all (false: one would be needed) */
bool decide(ppu_context* c, Addr e, bool dry, int32_t* v)
{
    if (const Addr ctl = load32(e + 0xF4)) {
        if (dry) return false;
        c->gpr[3] = ctl;
        callMethod(c, method(ctl, 8), 0x004A9D50);
        if ((uint8_t)c->gpr[3] == 0) { *v = 1; return true; }
    }
    Addr p;
    if (dry) {
        if (devirt(method(e, 0x80)).kind != kParentGetter) return false;
        p = parentItemPc(e);
    } else
        p = parentItem(c, e);
    if (p) {
        const int32_t own = load32(e + 0x60) == 0xFFFFFFFFu;
        if ((int32_t)load32(p + 8) >= own) { *v = 1; return true; }
    }
    Addr type;
    if (dry) {
        const Devirt& d = devirt(method(e, 0x10));
        if (d.kind != kTypeGetter) return false;
        type = typePc(d);
    } else
        type = object_type(c, e, 0x004A9E34);
    const int32_t k = (int32_t)load32(type + 4);
    if (k > 5 && k <= 170) {
        const Addr a = load32(e + 0x190);
        if ((a && !(dry ? animReadyPc(a) : animReady(c, a))) || load32(e + 0x1B4) || load32(e + 0x1B8) || load32(e + 0x1BC)) { *v = 0; return true; }
    }
    *v = -1;
    return true;
}
void visibilityStatePc(ppu_context* c, Addr e)
{
    int32_t v;
    decide(c, e, false, &v);
    if ((int32_t)load32(e + 0xA8) != v) {
        c->gpr[3] = e;
        c->gpr[4] = wide(v);
        callMethod(c, method(e, 0x90), 0x004A9D98);
    }
}
/* from this file's items: in the check, through the hook (its check runs) */
PC_INLINE void visibilityState(ppu_context* c, Addr e, uint32_t returnAddress)
{
    if (__builtin_expect(s_check, 0)) { c->gpr[3] = e; callGame(c, kVisibilityState, returnAddress); return; }
    visibilityStatePc(c, e);
}

/* ======================================== 0x2CC34: the clips' fades done ========================================
 * +0x62C counts down to 0; it is set to 2 again while one clip of the list +0x61C still moves (bit 0x20 of +0x10 clear and
 * a rate +0x38 not the idle one; a NaN rate moves) or ends later (+0x1C) than now (the clock's ticks, or the other ticks
 * when the animation's +0x614 says so). value: what +0x62C becomes */
uint32_t fadesDoneValue(Addr a)
{
    const int32_t left = (int32_t)load32(a + 0x62C);
    const uint32_t after = left > 0 ? (uint32_t)(left - 1) : (uint32_t)left;
    const Addr clock = load32(kClockAt), x = load32(a + 0x614);
    const int32_t now = (int32_t)load32(clock + (x && load8(x + 0x10) ? 0x24u : 4u));
    const float idle = loadFloat(kIdleRate);
    uint32_t n = 0;
    for (Addr k = load32(a + 0x61C); k && n < (1u << 20); k = load32(k + 8), n++) {
        if (!(load8(k + 0x10) & 0x20) && !(loadFloat(k + 0x38) == idle)) return 2;
        if (!((int32_t)load32(k + 0x1C) < now)) return 2;
    }
    return after;
}
PC_INLINE void fadesDone(ppu_context* c, Addr a)
{
    if (__builtin_expect(s_check, 0)) { c->gpr[3] = a; callGame(c, kFadesDone, 0x00032F94); return; }
    const uint32_t before = load32(a + 0x62C), v = fadesDoneValue(a);
    if (v != before) store32(a + 0x62C, v);                     /* (the game stores the count down, then 2: the same last word) */
}

/* ======================================== 0x32F24: the animation's job ======================================== */
int32_t animUpdate(ppu_context* c, Addr a)
{
    if (load8(a + 0x66C)) {                                      /* a job is out: its token (+0x610: the manager's slot) */
        const int8_t slot = (int8_t)load8(a + 0x610);
        if (slot != -1) {
            c->gpr[3] = (uint32_t)(384 * (int32_t)slot) + load32(kJobManagers);
            c->gpr[4] = a + 0x610;
            callGame(c, kJobDone, 0x00032FFC);
            if ((uint8_t)c->gpr[3] == 0) return 1;               /* not done yet */
        }
        store8(a + 0x66C, 0);
        return 2;
    }
    const Addr owner = load32(a + 0x618);
    c->gpr[3] = owner;
    c->gpr[4] = a + 0x610;
    callMethod(c, method(owner, 0xA4), 0x00032F80);
    c->gpr[3] = a;
    callGame(c, kPoseKick, 0x00032F8C);
    fadesDone(c, a);
    return load8(a + 0x66C) == 0 ? 2 : 0;
}

/* ======================================== 0x2BB630: an indexed node's world matrix ======================================== */
void worldIndexed(ppu_context* c, Addr e)
{
    c->gpr[3] = e;
    callGame(c, kNodeWorld, 0x002BB658);
    if (load8(e + 0x1B1) && ((int32_t)load32(e + 0x118) >= 0 || (int32_t)load32(e + 0x114) >= 0)) {
        c->gpr[3] = load32(kIndexHeapAt) + 0xB0u;
        c->gpr[4] = e + 0x110;
        callGame(c, kHeapKey, 0x002BB688);
    }
}

/* ======================================== the two items ======================================== */
/* another group's PC function called as a function (its hook, with the check or the NaN check, when one of those is on) */
PC_INLINE bool direct(int group) { return !s_check && !g_nanCheck && !u1_checked() && groupOn(group); }
/* 0x4A95A4 -> 2: the controller's tick when it is in state 1, then the node (vt+0xA8) */
int32_t stateMachine(ppu_context* c, Addr e)
{
    uint32_t lr = 0x004A9600;
    const Addr ctl = load32(e + 0xF4);
    if (ctl && (int32_t)load32(e + 0xA8) == 1) {
        c->gpr[3] = ctl;
        const Method tick = method(ctl, 0xC);
        if (tick.code == 0x004A63A0 && direct(kU1BodiesGroup)) { c->lr = 0x004A963C; body_tick(c); }     /* (updaters_u1.cpp) */
        else callMethod(c, tick, 0x004A963C);
        lr = 0x004A9660;
    }
    const Method m = method(e, 0xA8);
    if (devirt(m).kind == kWorldIndexedKind) worldIndexed(c, e);
    else if (m.code == kNodeWorld && direct(kTransformsGroup)) { c->gpr[3] = e; c->lr = lr; transform_update(c); }     /* (transforms.cpp) */
    else { c->gpr[3] = e; callMethod(c, m, lr); }
    return 2;
}
/* 0x4A9EB0: vt+0xA4, then the visibility state; its result is vt+0xA4's */
int32_t tickVisibility(ppu_context* c, Addr e)
{
    const Method m = method(e, 0xA4);
    int32_t r;
    if (devirt(m).kind == kStateMachineKind) r = stateMachine(c, e);
    else { c->gpr[3] = e; callMethod(c, m, 0x004A9EE4); r = (int32_t)c->gpr[3]; }
    visibilityState(c, e, 0x004A9EF4);
    return r;
}
/* 0x323D8C: its update (vt+0xB4 while +0x1D8 is set, its animation's job, or vt+0xA4); once that says 2 (done): the visibility
 * state, the bones when no one up the chain is hidden, the three objects' own updates */
int32_t entityUpdate(ppu_context* c, Addr e)
{
    int32_t r;
    if (load32(e + 0x1D8)) { c->gpr[3] = e; callMethod(c, method(e, 0xB4), 0x00323DE0); r = (int32_t)c->gpr[3]; }
    else if (const Addr a = load32(e + 0x190)) r = animUpdate(c, a);
    else { c->gpr[3] = e; callMethod(c, method(e, 0xA4), 0x00323DE0); r = (int32_t)c->gpr[3]; }
    if (r != 2) return r;
    visibilityState(c, e, 0x00323E40);
    if (chainVisible(c, e)) {
        c->gpr[3] = load32(e + 0x128);
        callGame(c, kVisibilityUpdate, 0x00323ED0);
        c->gpr[3] = e + 0x130;
        callGame(c, kRefreshBones, 0x00323EE0);
    }
    if (const Addr x = load32(e + 0x1B4)) { c->gpr[3] = x; callGame(c, kGone1, 0x00323E70); }
    if (const Addr x = load32(e + 0x1B8)) { c->gpr[3] = x; callGame(c, kGone2, 0x00323E88); }
    if (const Addr x = load32(e + 0x1BC)) { c->gpr[3] = x; callGame(c, kGone3, 0x00323EA0); }
    return 2;
}

/* ======================================== group 41 ======================================== */
void nodeReset(Addr p)                                           /* 0xF3540 (with 0x663F48: count = 0) */
{
    store32(p, 0);
    store32(p + 0x08, 0); store32(p + 0x18, 0); store32(p + 0x38, 0); store32(p + 0x28, 0);
    store32(p + 0x50, 0); store32(p + 0x44, 0); store32(p + 0x48, 0); store32(p + 0x4C, 0);
}
/* 0x33B04: count 0 in its three arrays (0x647CC8, 2 x 0x647E1C), four words 0. false: one of the arrays would grow first
 * (0x647E1C to 0 with a negative count and capacity: 0x647DB4), which is the game's work */
bool listReset(Addr l)
{
    if ((int32_t)load32(l + 0x14) < 0 && (int32_t)load32(l + 0x1C) < 0) return false;
    if ((int32_t)load32(l + 0x28) < 0 && (int32_t)load32(l + 0x30) < 0) return false;
    store32(l + 0x04, 0); store32(l + 0x14, 0); store32(l + 0x20, 0); store32(l + 0x28, 0);
    store32(l + 0x3C, 0); store32(l + 0x34, 0); store32(l + 0x38, 0);
    return true;
}

/* ======================================== group 42: a character's frame, 0x1F4298 ========================================
 * The phase lists (0x46B7EC, PC) call it through the thunk 0x67F484 (r3 - 0x314) once a frame per character (crowd ~51):
 *   0x367674 the actor's frame (its scripts, transforms, timers, fade, anim time, emitters, animation, AI, bounds, the node
 *            tree under an iterator guard, visibility), 0x1F4084 its timers, 0x1F1764 a state pick, 0x1F0790 a health timer,
 *            0x1EFD44 a colour byte, then (a tail jump) 0x1F2088.
 * The game's work in it stays calls; the dispatch, the guard push / pop (0x6AFC5C), the small tests (0x1EFECC, 0x1EFE88,
 * 0x1BDB68) and the float glue (fmuls, fnmsubs, fctiwz, as the PS3 does them) are here. */
enum : uint32_t {
    kCharScripts = 0x00361B3C, kCharTransform = 0x00362BB0, kCharTimers = 0x00360F90, kCharFade = 0x0010AE24,
    kCharAnimTime = 0x000220B8, kCharEmitters = 0x00367554, kCharAnim = 0x001C0C64, kCharAi = 0x00045DF8, kCharBounds = 0x001DF4DC,
    kNodeAnim = 0x001AE8D4, kCharVisibility = 0x0035D6F4, kCharTimer8108 = 0x001F4084, kCharStateA = 0x001F02A8,
    kCharStateB = 0x001F0254, kFindKey = 0x006494AC, kSetHealth = 0x00363904, kCharEnd = 0x001F2088,
    kTimerUp = 0x001EFECC, kFlagSet = 0x001EFE88, kHealthTimer = 0x001F0790, kColourByte = 0x001EFD44, kActorFrame = 0x00367674,
};
#define kGuardHeadAt viaToc(0x7AB8, -0x7FE4)    /* -> the iterator guards' list head (0x367674) = 0x9ABD58 */
#define kAnimOneAt viaToc(0x7AB8, -0x7FBC)      /* 1.0  (0x367674: lfs) = 0x9ABD80 */
#define kAnimMinusOneAt viaToc(0x7AB8, -0x7E88) /* -1.0 (0x367674: lfs) = 0x9ABEB4 */
#define kByteScaleAt viaToc(0x7CA0, -0x7FFC)    /* 255.0 (0x1EFD44: lfs) = 0x9A6778 */
bool s_charOn;
const int kCharGroup = 42;
const Addr kFadeClockAt = 0x00A2C504, kProximityAt = 0x009A67B0;   /* (C5) the idle tests' globals */

/* fnmsubs (single): -(a * c - b), one rounding where the processor fuses; a NaN is not negated (the FPU's) */
PC_INLINE float fnmsubs(float a, float c, float b)
{
#if defined(__FMA__)
    const float r = _mm_cvtss_f32(_mm_fmsub_ss(_mm_set_ss(a), _mm_set_ss(c), _mm_set_ss(b)));
#else
    const float r = (float)((double)a * (double)c - (double)b);
#endif
    return r != r ? r : -r;
}
/* fctiwz: toward zero, saturated; NaN -> 0x80000000 */
PC_INLINE int32_t fctiwz(double d)
{
    if (d != d) return INT32_MIN;
    if (d >= 2147483647.0) return INT32_MAX;
    if (d <= -2147483648.0) return INT32_MIN;
    return (int32_t)d;
}
PC_INLINE bool timerUpPc(Addr e) { return load8(e + 0x2044) && !(loadFloat(e + 0x2040) < loadFloat(e + 0x2048)); }   /* 0x1EFECC */
PC_INLINE bool flagSetPc(Addr e) { return load32(e + 0x1FDC) != 0; }                                                     /* 0x1EFE88 */

/* 0x6AFC5C: the guard record out of the guards' list */
void guardPop(Addr rec)
{
    const Addr head = load32(kGuardHeadAt);
    Addr p = load32(head);
    if (!p) return;
    if (p == rec) { store32(head, load32(rec + 4)); return; }
    for (uint32_t n = 0; n < (1u << 20); n++) {
        const Addr link = p + 4;
        p = load32(link);
        if (!p) return;
        if (p == rec) { store32(link, load32(rec + 4)); return; }
    }
}
/* 0x367674 (the actor: a character, Cole included through 0x1578F8) */
void actorFrame(ppu_context* c, Addr e)
{
    StackFrame f(c, 0x50);
    c->gpr[3] = e;
    callGame(c, kCharScripts, 0x003676B8);
    for (uint32_t i = 0; (int32_t)load32(e + 0x1274) > (int32_t)i; i++) {   /* the count read again after each */
        c->gpr[3] = e;
        c->gpr[4] = load32(e + 0x1270) + 0x70u * i;
        callGame(c, kCharTransform, 0x003676E8);
    }
    c->gpr[3] = e;
    callGame(c, kCharTimers, 0x00367700);
    {                                                            /* (C5) 0x10AE24: off (mode not 0..2), or waiting */
        const uint32_t mode = load32(e + 0x1434);
        if (!idle_skip_on() || (mode <= 2 && !(mode == 0 && (int32_t)load32(kFadeClockAt) < (int32_t)load32(e + 0x143C)))) {
            c->gpr[3] = e + 0x1410;
            callGame(c, kCharFade, 0x00367708);
        }
    }
    if (const Addr x = load32(e + 0x1450)) {
        const float t = fnmsubs(loadFloat(e + 0x1444), loadFloat(e + 0x1440), loadFloat(kAnimOneAt));
        if (__builtin_expect(g_nanCheck, 0) && t != t) nanHitAt(kCharGroup, "actor_frame", "anim time 1 - a * b (f1 of 0x220B8)", e + 0x1440, __builtin_bit_cast(uint32_t, t));
        c->gpr[3] = x;
        c->fpr[1] = (double)t;
        c->fpr[2] = (double)loadFloat(kAnimMinusOneAt);
        callGame(c, kCharAnimTime, 0x00367734);
    }
    store32(e + 0x7F4, load32(e + 0x7F0));                       /* lfs / stfs: the word as it is */
    c->gpr[3] = e + 0x590;
    callGame(c, kCharEmitters, 0x0036774C);
    c->gpr[3] = e + 0x690;
    callGame(c, kCharAnim, 0x00367758);
    if (const Addr x = load32(e + 0x1E18)) { c->gpr[3] = x; callGame(c, kCharAi, 0x00367770); }
    c->gpr[3] = e + 0x1520;
    callGame(c, kCharBounds, 0x00367784);
    /* the node tree +0x1EC4 (next at +0x64) under an iterator guard in this frame: {cursor = the next link's address, next
     * guard}; a node taken out meanwhile moves the cursor on (the game's own removal walks the guards) */
    const Addr rec = f.room(), head = load32(kGuardHeadAt);
    Addr n = load32(e + 0x1EC4);
    store32(rec, n + 0x64);
    store32(rec + 4, load32(head));
    store32(head, rec);
    while (n) {
        c->gpr[3] = n;
        callGame(c, kNodeAnim, 0x003677B4);
        n = load32(load32(rec));
        store32(rec, n + 0x64);
    }
    c->gpr[3] = e;
    callGame(c, kCharVisibility, 0x003677D8);
    guardPop(rec);
}
/* 0x1F1764: 0x1F02A8 when key 720 of its table +0x12C0 holds a value other than 6 / -1, +0x12AC is not 724, +0x1FF5 is set, no
 * one up its chain is hidden, +0x1FDC is 0 and bit 31 of +0x11C is clear; else 0x1F0254 */
void charDispatch(ppu_context* c, Addr e)
{
    StackFrame f(c, 0x30);
    const Addr key = f.room();
    store32(key, 720);
    c->gpr[3] = e + 0x12C0;
    c->gpr[4] = key;
    callGame(c, kFindKey, 0x001F179C);
    const int32_t i = (int32_t)c->gpr[3];
    bool a = false;
    if (i >= 0) {
        const int32_t v = (int32_t)load32(load32(e + 0x12C0) + 8u * (uint32_t)i + 4u);
        if (v != 6 && v != -1 && load32(e + 0x12AC) != 0x2D4u && load8(e + 0x1FF5) && chainVisible(c, e)) {
            bool flag;
            if (__builtin_expect(s_check, 0)) { c->gpr[3] = e; callGame(c, kFlagSet, 0x001F1810); flag = (uint8_t)c->gpr[3] != 0; }
            else flag = flagSetPc(e);
            a = !flag && !(load32(e + 0x11C) >> 31);
        }
    }
    c->gpr[3] = e;
    if (a) callGame(c, kCharStateA, 0x001F1834);
    else callGame(c, kCharStateB, 0x001F1844);
}
/* 0x1F0790: the health timer: once up (0x1EFECC), health = +0x7EC * +0x2064 when +0x7F0 is above that (SetHealth 0x363904) */
bool healthDue(Addr e, float* h)
{
    *h = loadFloat(e + 0x7EC) * loadFloat(e + 0x2064);           /* fmuls */
    return loadFloat(e + 0x7F0) > *h;
}
void healthTimer(ppu_context* c, Addr e)
{
    bool up;
    if (__builtin_expect(s_check, 0)) { c->gpr[3] = e; callGame(c, kTimerUp, 0x001F07B8); up = (uint8_t)c->gpr[3] != 0; }
    else up = timerUpPc(e);
    float h;
    if (!up || !healthDue(e, &h)) return;
    if (__builtin_expect(g_nanCheck, 0) && h != h) nanHitAt(kCharGroup, "health_timer", "new health (+0x7EC * +0x2064)", e + 0x7EC, __builtin_bit_cast(uint32_t, h));
    StackFrame f(c, 0x20);
    c->gpr[3] = e;
    c->gpr[5] = 0;
    c->fpr[1] = (double)h;
    callGame(c, kSetHealth, 0x001F0808);
}
/* 0x1EFD44: vt+0x188's x * 255, toward zero, its low byte into byte 3 of the record +0x128 */
uint8_t colourOf(ppu_context* c, Addr e)
{
    c->gpr[3] = e;
    callMethod(c, method(e, 0x188), 0x001EFD7C);
    const float x = _mm_cvtss_f32(argVec(c, 2)) * loadFloat(kByteScaleAt);   /* fmuls */
    return (uint8_t)fctiwz((double)x);
}
void colourByte(ppu_context* c, Addr e)
{
    StackFrame f(c, 0x40);
    const uint8_t b = colourOf(c, e);
    store8(load32(e + 0x128) + 3, b);
}
/* 0x1F4298 (the character) -> 0x1F2088's result */
void charFrame(ppu_context* c, Addr e, uint64_t lr)
{
    {
        StackFrame f(c, 0x20);
        actorFrame(c, e);
        if (!idle_skip_on() || load32(e + 0x1FAC) != (uint32_t)-14400) {   /* (C5) 0x1F4084: no timer set */
            c->gpr[3] = e;
            callGame(c, kCharTimer8108, 0x001F42BC);
        }
        charDispatch(c, e);
        if (__builtin_expect(s_check, 0)) {                      /* their checks run in their hooks */
            c->gpr[3] = e; callGame(c, kHealthTimer, 0x001F42CC);
            c->gpr[3] = e; callGame(c, kColourByte, 0x001F42D4);
        } else {
            healthTimer(c, e);
            colourByte(c, e);
        }
    }
    /* (C5) 0x1F2088's three early returns */
    if (!idle_skip_on() || (load32(e + 0x12AC) != 0x2D4 && load32(load32(kProximityAt)) != 0 && (int32_t)load32(e + 0x1E70) <= 0)) {
        c->gpr[3] = e;                                           /* b 0x1F2088: from 0x1F4298's caller */
        callGame(c, kCharEnd, (uint32_t)lr);
    } else {                                                     /* r3 as each early return leaves it */
        c->gpr[3] = load32(e + 0x12AC) == 0x2D4 ? (uint64_t)e : (uint64_t)load32(load32(kProximityAt));
    }
}

/* ---- counts ---- */
Main3Stat s_statVis = {"tick_visibility: items"}, s_statEntity = {"entity_update: items"}, s_statState = {"visibility_state: calls from the game"},
          s_statAnim = {"anim_poll_or_update: calls from the game"}, s_statIndexed = {"node_update_world_indexed: nodes"},
          s_statFades = {"fades_update (sys3 lists): owners"}, s_statChar = {"char_frame: characters"}, s_statActor = {"actor_frame: actors (Cole's update included)"};
struct Counting {
    Main3Stat& stat;
    uint32_t game;
    Counting(Main3Stat& s) : stat(s), game(t_gameCalls) {}
    ~Counting() { main3Count(stat, 1, t_gameCalls - game); }
};

}   /* namespace */

/* ---- the hooks ---- */
Addr object_type(ppu_context* c, Addr object, uint32_t returnAddress)
{
    const Method m = method(object, 0x10);
    const Devirt& d = devirt(m);
    if (d.kind == kTypeGetter) {
        const Addr pc = typePc(d);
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

void tick_visibility(ppu_context* c)
{
    Counting k(s_statVis);
    const uint64_t lr = c->lr;
    const Addr e = argInt(c, 3);
    int32_t r;
    {
        StackFrame f(c, 0x20);
        r = tickVisibility(c, e);
    }
    c->lr = lr;
    returnInt(c, r);
}
void entity_update(ppu_context* c)
{
    Counting k(s_statEntity);
    const uint64_t lr = c->lr;
    const Addr e = argInt(c, 3);
    int32_t r;
    {
        StackFrame f(c, 0x30);
        r = entityUpdate(c, e);
    }
    c->lr = lr;
    returnInt(c, r);
}
void visibility_state(ppu_context* c)
{
    Counting k(s_statState);
    const uint64_t lr = c->lr;
    const Addr e = argInt(c, 3);
    {
        StackFrame f(c, 0x20);
        visibilityStatePc(c, e);
    }
    c->lr = lr;
}
void visibility_state_check(ppu_context* c, ppu_hook_body body)
{
    const Addr e = argInt(c, 3);
    const ppu_context entry = *c;
    int32_t v = 0;
    const bool comparable = decide(c, e, true, &v);
    if (comparable) {                                            /* the getters it read natively, against the game's own (they write nothing) */
        StackFrame f(c, 0x20);
        (void)parentItem(c, e);
        (void)object_type(c, e, 0x004A9E34);
        if (const Addr a = load32(e + 0x190)) (void)animReady(c, a);
    }
    *c = entry;
    runBody(c, body);
    if (!comparable) { s_ckState.skipped++; return; }
    const int32_t now = (int32_t)load32(e + 0xA8);
    tally(s_ckState, now == v, e, (uint32_t)v, (uint32_t)now);
}
void anim_poll_or_update(ppu_context* c)
{
    Counting k(s_statAnim);
    const uint64_t lr = c->lr;
    const Addr a = argInt(c, 3);
    int32_t r;
    {
        StackFrame f(c, 0x20);
        r = animUpdate(c, a);
    }
    c->lr = lr;
    returnInt(c, r);
}
void anim_fades_done(ppu_context* c)
{
    const Addr a = argInt(c, 3);
    const uint32_t before = load32(a + 0x62C), v = fadesDoneValue(a);
    if (v != before) store32(a + 0x62C, v);
}
void anim_fades_done_check(ppu_context* c, ppu_hook_body body)
{
    const Addr a = argInt(c, 3);
    const uint32_t v = fadesDoneValue(a);
    runBody(c, body);
    tally(s_ckFades, load32(a + 0x62C) == v, a, v, load32(a + 0x62C));
}
void node_update_world_indexed(ppu_context* c)
{
    Counting k(s_statIndexed);
    const uint64_t lr = c->lr;
    const Addr e = argInt(c, 3);
    {
        StackFrame f(c, 0x20);
        worldIndexed(c, e);
    }
    c->lr = lr;
}

void visibility_node_reset(ppu_context* c)
{
    const Addr p = argInt(c, 3);
    nodeReset(p);
    returnAddr(c, p + 0x24);
}
void visibility_node_free(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr x = argInt(c, 3);
    if (__builtin_expect(s_check, 0)) {                          /* the check of 0xF3540 runs in its hook */
        StackFrame f(c, 0x20);
        c->gpr[3] = load32(x + 0x44);
        callGame(c, kNodeReset, 0x000F35FC);
    } else
        nodeReset(load32(x + 0x44));
    c->lr = lr;
    returnAddr(c, load32(x + 0x44));
}
bool command_list_reset_attempt(ppu_context* c)
{
    const Addr l = argInt(c, 3);
    if (!listReset(l)) return false;
    returnAddr(c, l + 0x24);
    return true;
}
/* the check of 0x33B04: the PC version on the list, its words kept and taken back, then the game's; compared. A list that
 * would grow is the game's alone (not compared: its 0x647DB4 allocates) */
void command_list_reset_check(ppu_context* c, ppu_hook_body body)
{
    static Tally t = {"command_list_reset (0x33B04): +0..+0x40"};
    const Addr l = argInt(c, 3);
    uint8_t before[0x40], pc[0x40];
    memcpy(before, vm_base + l, sizeof before);
    if (!listReset(l)) { t.skipped++; runBody(c, body); return; }
    memcpy(pc, vm_base + l, sizeof pc);
    memcpy(vm_base + l, before, sizeof before);
    runBody(c, body);
    const bool same = !memcmp(pc, vm_base + l, sizeof pc);
    uint32_t at = 0;
    while (at < sizeof pc && pc[at] == vm_base[l + at]) at++;
    uint32_t pcWord = 0;
    if (!same) { memcpy(&pcWord, pc + (at & ~3u), 4); pcWord = __builtin_bswap32(pcWord); }
    tally(t, same, l + (at & ~3u), pcWord, same ? 0 : load32(l + (at & ~3u)));
    s_ckLists = &t;
}
void command_list_release(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr x = argInt(c, 3), l = load32(x + 0x48);
    if (__builtin_expect(s_check, 0) || !listReset(l)) {
        StackFrame f(c, 0x20);
        c->gpr[3] = l;
        callGame(c, kListReset, 0x000F38D4);
    }
    c->lr = lr;
    returnAddr(c, l);
}

/* 0x323C8's PC version (phase_lists.cpp) with this group on: the weights record 0x2CA48 written here; the LOD timer 0x2C234 is
 * 0x2C1B8 with f1 = 0.2 (called directly) */
void fades_weights_record(Addr rec, Addr owner)                  /* 0x2CA48 */
{
    store32(rec + 0x08, 0xFFFFFFFFu);
    store32(rec + 0x20, rec + 0x30);
    store32(rec + 0x04, 0xFFFFFFFFu);
    store8(rec + 0x0C, 0);
    store32(rec + 0x10, 0);
    store32(rec, owner);
    store32(rec + 0x24, 0);
}
void fades_lod_timer(ppu_context* c, Addr model, uint32_t returnAddress)
{
    c->gpr[3] = model + 0x750;
    c->fpr[1] = (double)loadFloat(kLodStepAt);
    callGame(c, kLodTimer, returnAddress);
}
void fades_count(uint32_t gameCallsBefore) { main3Count(s_statFades, 1, t_gameCalls - gameCallsBefore); }
uint32_t fades_game_calls() { return t_gameCalls; }

void char_frame(ppu_context* c)
{
    Counting k(s_statChar);
    const uint64_t lr = c->lr;
    charFrame(c, argInt(c, 3), lr);
    c->lr = lr;
}
void char_frame_thunk(ppu_context* c)                            /* 0x67F484: addi r3,r3,-0x314; b 0x1F4298 */
{
    c->gpr[3] = (uint32_t)(argInt(c, 3) - 0x314u);
    char_frame(c);
}
void actor_frame(ppu_context* c)
{
    Counting k(s_statActor);
    const uint64_t lr = c->lr;
    actorFrame(c, argInt(c, 3));
    c->lr = lr;
}
void char_state_pick(ppu_context* c)
{
    const uint64_t lr = c->lr;
    charDispatch(c, argInt(c, 3));
    c->lr = lr;
}
void health_timer(ppu_context* c)
{
    const uint64_t lr = c->lr;
    healthTimer(c, argInt(c, 3));
    c->lr = lr;
}
void colour_byte(ppu_context* c)
{
    const uint64_t lr = c->lr;
    colourByte(c, argInt(c, 3));
    c->lr = lr;
}
void timer_up(ppu_context* c) { returnInt(c, timerUpPc(argInt(c, 3))); }
void flag_set(ppu_context* c) { returnInt(c, flagSetPc(argInt(c, 3))); }
void guard_pop(ppu_context* c) { guardPop(argInt(c, 3)); }

/* the checks of 0x1F0790 (SetHealth's call and value, seen in its hook slot while the game's runs) and 0x1EFD44 (the byte
 * the game wrote against vt+0x188 asked again: a getter) */
namespace {
Tally s_ckHealth = {"health_timer (0x1F0790): SetHealth called, value"}, s_ckColour = {"colour_byte (0x1EFD44): byte 3 of +0x128"};
__thread bool t_healthSeen;
__thread double t_healthValue;
ppu_hook_fn s_healthBefore;
void healthSeen(ppu_context* c, ppu_hook_body body)
{
    if ((uint32_t)c->lr == 0x001F0808u) { t_healthSeen = true; t_healthValue = c->fpr[1]; }
    if (s_healthBefore) s_healthBefore(c, body); else runBody(c, body);
}
}
void health_timer_check(ppu_context* c, ppu_hook_body body)
{
    const Addr e = argInt(c, 3);
    float h = 0;
    const bool due = timerUpPc(e) && healthDue(e, &h);
    const ppu_hook_fn now = ppu_hook_get(kSetHealth);
    if (now != healthSeen) { s_healthBefore = now; ppu_hook_set(kSetHealth, healthSeen); }
    t_healthSeen = false;
    runBody(c, body);
    const bool same = t_healthSeen == due && (!due || (float)t_healthValue == h || (h != h && t_healthValue != t_healthValue));
    tally(s_ckHealth, same, e, due ? __builtin_bit_cast(uint32_t, h) : 0xFFFFFFFFu, t_healthSeen ? __builtin_bit_cast(uint32_t, (float)t_healthValue) : 0xFFFFFFFFu);
}
void colour_byte_check(ppu_context* c, ppu_hook_body body)
{
    const Addr e = argInt(c, 3);
    runBody(c, body);
    const uint64_t lr = c->lr;
    uint8_t b;
    {
        StackFrame f(c, 0x40);
        b = colourOf(c, e);
    }
    c->lr = lr;
    const uint8_t game = load8(load32(e + 0x128) + 3);
    tally(s_ckColour, b == game, e, b, game);
}

bool entity_tick_install(bool check, bool tickOn, bool listsOn, bool charOn)
{
    /* (no guest memory here: this runs before the game is loaded) */
    s_check = check; s_tickOn = tickOn; s_listsOn = listsOn; s_charOn = charOn;
    if (tickOn || listsOn || charOn)
        fprintf(stderr, "[sys3] entity + anim update as PC code:%s%s%s%s\n", tickOn ? " ENTITYTICK (the world tick's items)" : "",
                listsOn ? " ANIMLISTS (the pose job's lists, the fades' record)" : "", charOn ? " CHARFRAME (the characters' frame)" : "",
                check ? ", checked" : "");
    return true;
}

void entity_tick_check_report()
{
    const Tally* all[] = {&s_ckParent, &s_ckType, &s_ckReady, &s_ckChain, &s_ckState, &s_ckFades, s_ckLists, &s_ckHealth, &s_ckColour};
    for (const Tally* t : all)
        if (t && (t->calls || t->skipped))
            fprintf(stderr, "[sys3-check] %-44s %10llu compared, %llu not the same, %llu not comparable\n", t->name,
                    (unsigned long long)t->calls, (unsigned long long)t->off, (unsigned long long)t->skipped);
}

}   /* namespace game */
