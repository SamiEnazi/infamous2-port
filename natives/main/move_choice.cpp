/* 0x389E28 (row 82 PS3_PC_MOVECHOICE): once a frame a character's brain (r3) picks the move it does next.
 *
 * The PS3: every move of the character's list (+0xF4, next +0x18, priority +0x40, highest first; ~18 of them) gets a
 * virtual update (+0x20; ~14 of 18 are empty) and a virtual test "can this one run now?" (+0x14); the first that says
 * yes wins. Each of the 23 kinds of test starts with the same questions through calls of their own: is the move active,
 * is it the one running, does the character see or have a target (0x388830, 0x389008, 0x2032B0, 0x205D80 ...).
 * Here: the kind is known from the method's address, so the empty updates are not called and the tests' cheap part
 * (words of the move and of its character; nothing is written, no random number drawn) is answered in place: no, yes or
 * "ask". Only "ask" (a ray, a distance, a timer that starts anew) calls the game's own test, exactly where the PS3 does.
 *
 * Words: the brain +0xD0 its character's state e, +0xD4 the running move, +0xDC "walking the list", +0xE0..+0xE8 the
 * target's side (0x1F5E6C). A move +0x14 its brain, +0x24 3 = active. e +0x1C the character's entity n, +0x24 what it
 * does (0 = nothing), +0x348 thinks for itself, +0x734 / +0x738 / +0x740 / +0x780 what it knows about the target. */
#include <stdio.h>

#include "characters_s4a.h"
#include "game_functions.h"
#include "trail.h"

namespace game {
namespace {

const Addr kTicksAt = 0x00A2C504, kPerTickAt = 0x009A68D4;      /* game time in 1/1440 s; the float 1/1440 */
const Addr kStatesAt = 0x009A6DF0, kPoolAt = 0x009AF5E4;        /* 0x21097C's table (+64, +68 its two states); 0x20F5C0's list */
enum Answer { kNo = 0, kYes = 1, kAsk = 2 };
PC_INLINE Answer yes(bool b) { return b ? kYes : kNo; }

struct Counts { uint64_t calls, toGame, moves, updatesLeftOut, updatesAsked, testsAnswered, testsAsked, sameMove; } s_n;
struct Checked { uint64_t updates, updatesOff, tests, testsOff, choices, choicesOff, sides, sidesOff; int shown; } s_ck;
bool s_compare;                                /* check mode: ask the game's method too and compare */

/* a move with what its tests ask about */
struct Asked {
    Addr m, brain, e, n;
    explicit Asked(Addr move) : m(move), brain(load32(move + 0x14)), e(load32(brain + 0xD0)), n(load32(e + 0x1C)) {}
    bool active() const { return load32(m + 0x24) == 3; }
    bool running() const { return load32(brain + 0xD4) == m; }
    Addr target() const { const Addr p = load32(n + 0x1E18); return p ? load32(p + 0x14) : 0; }
    uint32_t mind() const { return load32(e + 0x738); }
    bool knows() const { return load32(e + 0x734) - 2u <= 1u && load8(e + 0x740) && load8(e + 0x780); }
    Answer near() const                                          /* 0x205D80 */
    {
        const uint32_t v = mind();
        return v == 4 ? kYes : v != 3 ? kNo : knows() ? kAsk : kYes;
    }
    Answer done() const { return load32(e + 0x24) == 0 ? kYes : kAsk; }                                     /* 0x30B1B4 */
    Answer free() const { const uint32_t v = load32(e + 0x670); return v == 0 || v == 10 ? done() : kYes; }  /* 0x202F7C */
    Answer open() const { const uint32_t v = load32(e + 0x670); return v <= 13 && ((0x3A3Eu >> v) & 1) ? done() : kYes; }   /* 0x202FDC */
    bool later(uint32_t field) const { return (int32_t)load32(m + field) > (int32_t)load32(kTicksAt); }
};
PC_INLINE Answer opposite(Answer a) { return a == kAsk ? kAsk : a == kYes ? kNo : kYes; }

/* the virtual update (+0x20): true = it would do nothing now */
bool idleUpdate(uint32_t code, Addr m)
{
    switch (code) {
    case 0x006B31DC: case 0x006B7824: return true;               /* empty */
    case 0x003A1078: return true;                                /* (writes 0 over a 0) */
    case 0x003A3000: {
        if (load32(m + 0x4C)) return true;
        const Asked a(m);
        return !load32(a.e + 0x24) && (load32(a.n + 0x1F54) || load32(a.n + 0x1F5C));
    }
    case 0x003A517C: {
        const Addr with = load32(m + 0x54);
        return !with || !load32(load32(with + 0x1C) + 0x1FDC);
    }
    case 0x003A93D8: {
        const Asked a(m);
        if (!a.target()) return true;
        const Answer near = a.near();
        return near == kNo || (near == kYes && a.later(0x54));
    }
    case 0x003A6938: return Asked(m).later(0xC8);
    case 0x003A45E0: return load32(m + 0x70) != 0xFFFFFFFFu || Asked(m).later(0x78);
    default: return false;
    }
}

/* the virtual test (+0x14) */
Answer quickTest(uint32_t code, Addr m)
{
    if (load32(m + 0x24) != 3) {                                 /* not active: every kind named below says no */
        switch (code) {
        case 0x003A0FD0: case 0x0039F57C: case 0x0020FB94: case 0x003A7178: case 0x00215F64: case 0x0020FD88: case 0x003A59B0:
        case 0x0039FA1C: case 0x0021097C: case 0x003A2694: case 0x0020F87C: case 0x003A0C9C: case 0x0020FA70: case 0x0021DEAC:
        case 0x0021DCB0: case 0x0020F5C0: case 0x002102BC: case 0x0039F8B0: case 0x0039F51C: case 0x00376DBC: case 0x00322B20:
        case 0x003A0D48: case 0x00375588: case 0x0031B188: return kNo;
        default: return kAsk;
        }
    }
    const Asked a(m);
    const uint32_t none = 0xFFFFFFFFu;
    switch (code) {
    case 0x003A0FD0: return yes(load8(a.n + 0x1FF4) && a.target());
    case 0x0039F57C: return yes(load32(m + 0xA8) != 0);
    case 0x0020FB94: {
        if (a.running()) return opposite(a.open());
        const int32_t until = (int32_t)load32(a.e + 0x7D4);
        if (until != -14400 && !((int32_t)load32(kTicksAt) < until)) return kNo;
        return yes((load32(a.e + 0x7B0) || load8(a.e + 0x7D0)) && !a.mind());
    }
    case 0x003A7178:
        if (a.running()) return kAsk;
        return load32(a.brain + 0xF0) == 3 || a.later(0x60) || a.target() == load32(m + 0x54) ? kNo : kAsk;
    case 0x00215F64: {
        if (a.mind()) return kNo;
        if (load32(a.n + 0x1F78)) return kAsk;
        if (!a.running()) return a.later(0x4C) ? kNo : kAsk;
        const uint32_t v = load32(m + 0x50);
        return v == none ? kNo : v != 6 ? kYes : opposite(a.free());
    }
    case 0x0020FD88:
        if (!load8(a.e + 0x7D8)) return a.mind() != 1 ? kNo : kAsk;
        return a.running() ? opposite(a.free()) : kYes;
    case 0x003A59B0: {
        const Answer near = a.near();
        if (near != kYes) return near;
        if (!a.running()) return yes((int32_t)load32(kTicksAt) < (int32_t)load32(a.e + 0x710) && load32(a.e + 0x6F8) != none);
        const uint32_t v = load32(m + 0x1470);
        return v == 2 ? kAsk : v == 1 ? opposite(a.open()) : kYes;
    }
    case 0x0039FA1C: return yes(a.running() ? load32(m + 0x4C) != none : load32(a.n + 0x1F54) || load32(a.n + 0x1F5C));
    case 0x0021097C: {
        const Addr states = load32(kStatesAt);
        const uint32_t v = a.mind();
        if (v != load32(states + 0x40) && v != load32(states + 0x44)) return kNo;
        return !a.running() && a.later(0x4C) ? kNo : kAsk;
    }
    case 0x003A2694: {
        if (a.running()) return yes(load32(m + 0x4C) != none);
        const Addr with = load32(m + 0x54);
        return with && load32(with + 0x350) ? kAsk : kNo;
    }
    case 0x0020F87C: return !load32(a.n + 0x1F78) ? kNo : !a.running() ? kYes : opposite(a.done());
    case 0x003A0C9C: return yes(load32(a.e + 0x7A0) && (!a.running() || load32(m + 0x4C) != 2));
    case 0x0020FA70: {
        if (!a.target()) return kNo;
        const Answer near = a.near();
        return near != kYes ? near : a.knows() ? kAsk : kYes;
    }
    case 0x0021DEAC: {
        const uint32_t v = load32(a.e + 0x734);
        if (v != 0 && v - 2u > 1u) return kNo;
        const bool knows = a.knows();
        if (!knows && !a.target()) return kNo;
        if (!a.running()) return a.later(0x50) ? kNo : kAsk;
        return load32(m + 0x1368) == none ? kNo : knows ? kAsk : kYes;
    }
    case 0x0021DCB0:
        if (!load8(a.e + 0x348)) return kYes;
        if (!a.knows()) return kNo;
        if (a.running()) return yes(load32(m + 0x1368) != none);
        return a.later(0x50) ? kNo : kAsk;
    case 0x0020F5C0: return yes(load32(a.e + 0x734) == 1 && load32(load32(kPoolAt)));
    case 0x002102BC: return a.running() ? a.free() : a.later(0x4C) ? kNo : kAsk;
    case 0x0039F8B0: return yes(load32(m + (a.running() ? 0xC0 : 0xCC)) != none);
    case 0x0039F51C: return yes(load32(m + 0x80) <= 2);
    case 0x003A0D48: {
        if (a.running()) return yes(load32(m + 0x70) != none);
        const uint32_t v = a.mind();
        return yes((v == 3 || v == 4) && load8(m + 0x7C));
    }
    case 0x00376DBC: case 0x00322B20: case 0x0031B188:
        return !load8(a.e + 0x348) ? kYes : !a.target() ? kNo : kAsk;
    case 0x00375588: {
        if (!load8(a.e + 0x348)) return kYes;
        if (!a.target()) return kNo;
        const uint32_t v = a.mind();
        return v == 3 || v == 4 ? kAsk : kNo;
    }
    default: return kAsk;
    }
}

PC_INLINE void ask(ppu_context* c, Method f, Addr object, uint32_t returnAddress) { c->gpr[3] = object; call(c, f, returnAddress); }

void update(ppu_context* c, Addr m, uint32_t returnAddress)
{
    const Method f = method(m, 0x20);
    if (!idleUpdate(f.code, m)) { s_n.updatesAsked++; ask(c, f, m, returnAddress); return; }
    s_n.updatesLeftOut++;
    if (__builtin_expect(!s_compare, 1) || f.code == 0x006B31DC) return;
    static uint8_t move[0x100], state[0x200];                   /* check: the game's update may change nothing */
    const Addr e = load32(load32(m + 0x14) + 0xD0);
    memcpy(move, vm_base + m, sizeof move);
    memcpy(state, vm_base + e + 0x600, sizeof state);
    ask(c, f, m, returnAddress);
    s_ck.updates++;
    if ((memcmp(move, vm_base + m, sizeof move) || memcmp(state, vm_base + e + 0x600, sizeof state)) && (s_ck.updatesOff++, s_ck.shown++ < 24))
        fprintf(stderr, "[s4a-check] move choice: the update %08X of move %08X changed something\n", f.code, m);
}
bool test(ppu_context* c, Addr m, uint32_t returnAddress)
{
    const Method f = method(m, 0x14);
    const Answer quick = quickTest(f.code, m);
    if (quick == kAsk) { s_n.testsAsked++; ask(c, f, m, returnAddress); return (c->gpr[3] & 0xFF) != 0; }
    s_n.testsAnswered++;
    if (__builtin_expect(s_compare, 0)) {
        ask(c, f, m, returnAddress);
        const bool game = (c->gpr[3] & 0xFF) != 0;
        s_ck.tests++;
        if (game != (quick == kYes) && (s_ck.testsOff++, s_ck.shown++ < 24))
            fprintf(stderr, "[s4a-check] move choice: test %08X of move %08X: game %d, PC %d\n", f.code, m, game, quick == kYes);
        return game;
    }
    return quick == kYes;
}

/* the target's side against the character's (0x1F5E6C on the brain's +0xE0: +4 0 = same, 1 = other, 2 = lost, 3 = lost
 * for longer than +0; +8 the time it was last known). false = a target of another kind: the game's own version */
struct Side { uint32_t state, since; bool setSince; };
bool sideOf(ppu_context* c, Addr brain, Addr e, Side* s)
{
    const Addr n = load32(e + 0x1C), link = load32(n + 0x1E18), target = link ? load32(link + 0x14) : 0;
    const Addr at = brain + 0xE0;
    s->setSince = false; s->since = load32(at + 8);
    if (!target) { s->state = 0xFFFFFFFFu; return true; }
    ask(c, method(target, 0x10), target, 0x003444A8);
    const int32_t kind = (int32_t)load32((Addr)c->gpr[3] + 4);
    if (kind <= 7 || kind > 12) return false;
    const uint32_t theirs = load32(target + 0x554), ours = load32(n + 0x554), now = load32(kTicksAt);
    if (theirs != 0xFFFFFFFFu) { s->state = theirs != ours; s->since = now; s->setSince = true; return true; }
    const uint32_t was = load32(at + 4);
    if (was == 3) { s->state = 3; return true; }
    if (was == 1 || was == 0xFFFFFFFFu) { s->state = 3; return true; }
    s->state = (float)(int32_t)(now - s->since) * loadFloat(kPerTickAt) > loadFloat(at) ? 3 : 2;
    return true;
}

}   /* namespace */

bool character_choose_move(ppu_context* c)
{
    if (!mainThread(c)) return false;
    const uint64_t lr = c->lr, r3 = c->gpr[3], r4 = c->gpr[4];
    const Addr brain = argInt(c, 3), e = load32(brain + 0xD0);
    s_n.calls++;
    character_moves_ahead(c);                                    /* (the list's next nodes into the cache) */
    if (!load8(e + 0x348) && !load32(brain + 0xD4)) { s_n.toGame++; return false; }
    Side side;
    {
        StackFrame frame(c, 0x20);
        if (sideOf(c, brain, e, &side)) goto known;
    }
    c->lr = lr; c->gpr[3] = r3; c->gpr[4] = r4;
    s_n.toGame++;
    return false;
known:
    StackFrame frame(c, 0x20);
    if (side.setSince) store32(brain + 0xE8, side.since);
    store32(brain + 0xE4, side.state);
    Addr best = 0;
    if (!load8(load32(brain + 0xD0) + 0x348)) {                 /* it does not think for itself: the move stays */
        update(c, load32(brain + 0xD4), 0x0038A0CC);
        test(c, load32(brain + 0xD4), 0x0038A0F4);
        best = load32(brain + 0xD4);
    } else {
        store32(brain + 0xDC, load32(brain + 0xDC) + 1);
        int32_t bestPriority = -1;
        for (Addr m = load32(brain + 0xF4); m; m = load32(m + 0x18)) {
            const int32_t priority = (int32_t)load32(m + 0x40);
            if (bestPriority > priority) break;
            s_n.moves++;
            update(c, m, 0x00389F80);
            if (bestPriority == priority && load32(brain + 0xD4) != m) continue;   /* a tie: only the running move takes it */
            if (test(c, m, 0x00389FB4)) { best = m; bestPriority = priority; }
        }
        store32(brain + 0xDC, load32(brain + 0xDC) - 1);
    }
    const Method change = method(brain, 0x3C);
    if (change.code == 0x00388C18 && best == load32(brain + 0xD4)) s_n.sameMove++;       /* (it would return at once) */
    else { c->gpr[4] = best; ask(c, change, brain, 0x0038A014); }
    if (const Addr m = load32(brain + 0xD4)) {
        const Method act = method(m, 0x24);
        if (act.code != 0x006B31DC) ask(c, act, m, 0x0038A048);
    }
    return true;
}

/* ---- the check. Every other call: the PC version runs, and each answer it gives itself is asked of the game too. The
 * others: when every update and test of the call has an answer here, the winner is worked out without a write, then the
 * game's whole version runs and has to come to the same move and side. ---- */
void character_choose_move_check(ppu_context* c, ppu_hook_body body)
{
    if (!mainThread(c)) { runBody(c, body); return; }
    static uint64_t calls;
    if ((++calls & 0x3FFF) == 0) s4a_report();
    if (calls & 1) {
        s_compare = true;
        const bool done = character_choose_move(c);
        s_compare = false;
        if (!done) runBody(c, body);
        return;
    }
    const Addr brain = argInt(c, 3), e = load32(brain + 0xD0);
    const ppu_context entry = *c;
    Side side;
    bool sideKnown;
    { StackFrame frame(c, 0x20); sideKnown = sideOf(c, brain, e, &side); }
    *c = entry;                                                  /* the real context, as it was (game_memory.h: check passes) */
    const bool keeps = !load8(e + 0x348);
    bool all = true;
    Addr best = keeps ? load32(brain + 0xD4) : 0;
    int32_t bestPriority = -1;
    if (!keeps)
        for (Addr m = load32(brain + 0xF4); m && all; m = load32(m + 0x18)) {
            const int32_t priority = (int32_t)load32(m + 0x40);
            if (bestPriority > priority) break;
            if (!idleUpdate(method(m, 0x20).code, m)) { all = false; break; }
            if (bestPriority == priority && load32(brain + 0xD4) != m) continue;
            const Answer a = quickTest(method(m, 0x14).code, m);
            if (a == kAsk) all = false;
            if (a == kYes) { best = m; bestPriority = priority; }
        }
    runBody(c, body);
    if (sideKnown) {
        s_ck.sides++;
        if ((load32(brain + 0xE4) != side.state || load32(brain + 0xE8) != side.since) && (s_ck.sidesOff++, s_ck.shown++ < 24))
            fprintf(stderr, "[s4a-check] move choice: brain %08X side: game %d since %u, PC %d since %u\n", brain, (int32_t)load32(brain + 0xE4), load32(brain + 0xE8),
                    (int32_t)side.state, side.since);
    }
    if (!all) return;
    s_ck.choices++;
    if (load32(brain + 0xD4) != best && (s_ck.choicesOff++, s_ck.shown++ < 24))
        fprintf(stderr, "[s4a-check] move choice: brain %08X: game %08X, PC %08X\n", brain, load32(brain + 0xD4), best);
}

void s4a_moves_report()
{
    typedef unsigned long long U;
    if (s_n.calls)
        fprintf(stderr, "[s4a] move choice: %llu calls (%llu left to the game), %llu moves looked at; updates left out %llu, run %llu; tests answered here %llu, asked of the game %llu; the move stayed %llu\n",
                (U)s_n.calls, (U)s_n.toGame, (U)s_n.moves, (U)s_n.updatesLeftOut, (U)s_n.updatesAsked, (U)s_n.testsAnswered, (U)s_n.testsAsked, (U)s_n.sameMove);
    if (s_ck.tests)
        fprintf(stderr, "[s4a-check] move choice: tests %llu, %llu not the same; idle updates %llu, %llu not idle; whole choices %llu, %llu not the same; sides %llu, %llu not the same\n",
                (U)s_ck.tests, (U)s_ck.testsOff, (U)s_ck.updates, (U)s_ck.updatesOff, (U)s_ck.choices, (U)s_ck.choicesOff, (U)s_ck.sides, (U)s_ck.sidesOff);
}

}   /* namespace game */
