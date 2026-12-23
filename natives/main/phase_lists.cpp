/* The lists of things that do their work of the frame, phase by phase. */
#include "scene_nodes.h"
#include "trail.h"
#include "entity_tick.h"
#include "../../engine/libs/game/inf2_tick.h"

namespace game {

enum { kRunPhase = 8 };                                          /* a member's method */
static const uint32_t kFadesCode = 0x000323C8;

/* a list of members: first, count; a member's +4 is its place. A member that leaves puts 0 in its place. */
struct PhaseList {
    Addr at;
    Addr member(int32_t i) const { return load32(load32(at) + 4u * (uint32_t)i); }
    int32_t count() const { return (int32_t)load32(at + 4); }

    /* the member at i; an empty place gets the last member. 0 = the list ends here */
    Addr take(int32_t i) const
    {
        if (const Addr m = member(i)) return m;
        int32_t n = count();
        while (n > 0 && !member(n - 1)) n--;
        store32(at + 4, (uint32_t)n);
        if (n <= i) return 0;
        const Addr last = member(n - 1);
        store32(load32(at) + 4u * (uint32_t)i, last);
        store32(last + 4, (uint32_t)i);
        store32(at + 4, (uint32_t)n - 1);
        return last;
    }
};

static void runPhase(ppu_context* c, Addr state, uint32_t phase, PhaseList list, uint32_t returnAddress)
{
    if (inf2_tick_phase(c, state, phase, returnAddress)) return;     /* only who is due, on the world clock (PS3_PC_TICK) */
    for (int32_t i = 0; i < list.count(); i++) {
        const Addr m = list.take(i);
        if (!m) break;
        /* while this one works, the next ones come into the cache */
        const int32_t n = list.count();
        if (i + 2 < n) prefetch(list.member(i + 2));
        if (i + 1 < n)
            if (const Addr next = list.member(i + 1)) {
                prefetch(next + 0x40); prefetch(next + 0x80);
                if (method(next, kRunPhase).code == kFadesCode) { prefetch(next + 0x600); prefetch(next + 0x780); }
            }
        store32(state + 4, load32(m + 4));                       /* the place of the one at work */
        c->gpr[3] = m;
        call(c, method(m, kRunPhase), returnAddress);
    }
}
static void runPart(ppu_context* c, uint32_t code, Addr object, uint32_t returnAddress)
{
    c->gpr[3] = object;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}

/* 0x46B7EC, 0x46B9E4 (world): the phases before and after the entities' turn */
void world_run_first_phases(ppu_context* c)
{
    const Addr world = argInt(c, 3) + 0x10000, state = world - 0x38C0, lists = world - 0x38B4;
    StackFrame f(c, 64);
    store32(state, 0);
    for (uint32_t phase = 0; phase < 5; phase++) {
        runPhase(c, state, phase, PhaseList{lists + phase * 20u}, 0x0046B880);
        if (phase == 0) {
            runPart(c, 0x002827D4, 0x00A784F0, 0x0046B9B4);
            runPart(c, 0x00261AA0, 0x00A78350, 0x0046B9C0);
        } else if (phase == 2) {
            runPart(c, 0x001DDFA4, 0x00A76400, 0x0046B9DC);
        }
        store32(state, phase + 1);
    }
    store32(state + 4, 0xFFFFFFFFu);
    runPart(c, 0x001350F4, 0x00A6E110, 0x0046B97C);
}
void world_run_last_phases(ppu_context* c)
{
    const Addr self = argInt(c, 3), world = self + 0x10000, state = world - 0x38C0, lists = world - 0x38B4;
    StackFrame f(c, 64);
    runPart(c, 0x0033AB9C, 0x00A933B0, 0x0046BA28);
    const bool moving = !(loadFloat(kFrameClock + 0x18) == 0);
    for (uint32_t phase = 5; phase < (moving ? 10u : 6u); phase++) {
        store32(state, phase);
        runPhase(c, state, phase, PhaseList{lists + phase * 20u}, 0x0046BAA4);
    }
    store32(state + 4, 0xFFFFFFFFu);
    store32(state, 10);
    runPart(c, 0x001986A0, 0x00A73E94, 0x0046BB94);
    runPart(c, 0x001E73E4, 0x00A766C0, 0x0046BBA0);
    if (!(loadFloat(kFrameClock + 0x18) == 0)) runPart(c, 0x0007C67C, self, 0x0046BBBC);
    runPart(c, 0x001E4220, 0x00A76720, 0x0046BBC8);
    runPart(c, 0x0010DCEC, 0x00A433A0, 0x0046BBD4);
}

/* ---- the fades of a model's clips ---- */
struct Fade {                                                    /* one that runs: in the owner's list at +0x788 */
    Addr at;
    bool done() const { return !((int16_t)(load32(at + 0xC) & 0xFFFF) > 0 && load32(at + 4)); }
    Addr next() const { return load32(at + 0x10); }
};

/* 0x323C8 (owner). false: a fade is over and has to leave the list, which is the game's work.
 * lists (native/sys3, group 41 PS3_PC_ANIMLISTS): its leaves as PC code too (entity_tick.cpp): the model's type getter read
 * natively, the weights record 0x2CA48 written here, the LOD timer 0x2C234 = 0x2C1B8 with f1 = 0.2 called directly */
static bool fadesUpdate(ppu_context* c, bool lists)
{
    static Trail<4, 12> trail;
    const bool ahead = mainThread(c);
    const Addr owner = argInt(c, 3);
    for (Fade e = {load32(owner + 0x788)}; e.at; e = Fade{e.next()}) {
        if (const Addr soon = ahead ? trail.visit(e.at) : 0) prefetch(soon);
        if (e.done()) return false;
    }
    clips_ahead(c, owner);
    const uint32_t toc = (uint32_t)c->gpr[2];
    const uint32_t gameCalls = lists ? fades_game_calls() : 0;
    StackFrame f(c, 0x290);
    if (const Addr model = load32(owner + 0x618)) {
        Addr type;
        if (lists) type = object_type(c, model, 0x00032438);
        else {
            c->gpr[3] = model;
            call(c, method(model, kGetType), 0x00032438);
            type = (Addr)c->gpr[3];
        }
        const int32_t kind = (int32_t)load32(type + 4);
        if (kind > 7 && kind <= 12) {
            if (lists) fades_lod_timer(c, model, 0x0003262C);
            else {
                c->gpr[3] = model + 0x750;
                call(c, Method{0x0002C234, toc}, 0x0003262C);
            }
        }
    }
    const Addr weights = f.room() + 16;                          /* 0x280 bytes: what the clips add up to */
    if (lists) fades_weights_record(weights, owner);
    else {
        c->gpr[3] = weights;
        c->gpr[4] = owner;
        call(c, Method{0x0002CA48, toc}, 0x00032550);
    }
    c->gpr[3] = weights;
    call(c, Method{0x0002E644, toc}, 0x00032558);
    for (Addr n = load32(owner + 0x61C); n; n = load32(n + 8)) {
        const Addr clip = load32(n);
        if (!clip || !load8(clip + 0xBC)) continue;
        c->gpr[3] = clip;
        c->gpr[4] = n;
        call(c, method(clip, 0x5C), 0x000325B8);
    }
    if (lists) fades_count(gameCalls);
    return true;
}
bool fades_update(ppu_context* c) { return fadesUpdate(c, false); }
bool fades_update_lists(ppu_context* c) { return fadesUpdate(c, true); }

}   /* namespace game */
