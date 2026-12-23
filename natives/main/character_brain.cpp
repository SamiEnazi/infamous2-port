/* Row 81 PS3_PC_CHARRATE: a character's behaviour (0x314E04) on the world clock, PC code from its root down to the brain.
 *
 * What the PS3 does, for every character in every frame (crowd ~52): takes the behaviour's list of states (+0x38, next +0x28), holds
 * a reference on each while the one before it runs, calls its update (vtable +0x20) and looks whether it is still in the list; then
 * the behaviour's end test (+0x70, vtable +0x1C). The list is a script's state (0x3109A4) or an empty one (0x6A5CE0), then the
 * AI character's (0x20E268): nine updates in a row, most with nothing to do, of which the state machine 0x20D610 asks the brain
 * (0x389E28, move_choice.cpp) for the next move. About 150 kinds of functions run below it.
 *
 * Here:
 *   - it runs when the world clock says so (char_clock.h), with the character's own step as the clock's frame length;
 *   - only two kinds of character are ever left out (rateOf; work/maps/character-behaviours.md has the table):
 *     calm: nothing but idle script states before the AI's, the state machine "thinks for itself" (11), the plain brain
 *       (0x389E28), and its move is one of three: 0x216ABC, the last in the list, taken when all others say no (a place at a point
 *       of interest), 0x3A2660 (walks along with another character; every frame while that one is not calm) or 0x3A8600 (walks
 *       a route, with pauses). It follows its tier;
 *     waiting: it lies on the ground (the state 0x311C78) and its state machine only asks whether that is over. It runs when a
 *       word of that state changes or one of its times has come, else 7.5 times a second.
 *     Everything else (the other moves, cover, performances (0x3A2E68), falling, scripted, thrown, dead) follows its tier too, but
 *       never below 30 Hz (wc_steady): the PS3 ran it no more often. The player and the bosses are every frame by the clock;
 *   - the empty states and the idle ones of the nine updates are not called; the state machine 0x20D610 is PC code for the states
 *     that ask the brain, wait or do nothing.
 * Still the game's own functions: the other states and updates, the moves.
 *
 * Why no time is lost: of the functions under the tick that read the clock, all compare its ticks (+4) with a stamp or use the
 * frame's length (+8), which reads the character's own step here; none tests "in this very frame". Why the feel stays: 30 a second
 * is the rate these were made for; at 30 drawn frames a second nothing is left out at all. */
#include "ps3emu/pc_stats.h"
#include <stdio.h>

#include "char_clock.h"
#include "characters_s4a.h"
#include "scene_nodes.h"
#include "trail.h"

namespace game {
namespace {

enum : uint32_t { kEmptyState = 0x006A5CE0, kScriptState = 0x003109A4, kAiState = 0x0020E268, kDownState = 0x00311C78,
                   kPlainBrain = 0x00389E28, kAtPlace = 0x00216ABC, kAlong = 0x003A2660, kRoute = 0x003A8600 };
enum : uint32_t { kUpdate = 0x20, kEndTest = 0x1C, kEnd = 0x28 };             /* the virtual methods */
const uint32_t kThinks = 11;                                                 /* the state machine's state "its brain decides" */

struct Counts { uint64_t calls, ran, leftOut, waited, notCalm, emptyStates, idleParts, brains, toGame; } s_n;

PC_INLINE void gameFunction(ppu_context* c, uint32_t code, Addr self, uint32_t returnAddress)
{
    c->gpr[3] = self;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}
/* a reference let go; the last one deletes the object */
void release(ppu_context* c, Addr object, uint32_t returnAddress)
{
    const uint32_t left = load32(object + 4) - 1;
    store32(object + 4, left);
    if (!left) gameFunction(c, 0x0004C80C, object, returnAddress);
}

void setState(ppu_context* c, Addr e, int32_t state, uint32_t returnAddress)
{
    c->gpr[4] = (uint64_t)(int64_t)state;
    gameFunction(c, 0x0020C038, e, returnAddress);
}
/* 0x30B1B4: is what it does (the state before it in the list) over? Nothing before it: yes */
bool over(ppu_context* c, Addr e, uint32_t returnAddress)
{
    const Addr before = load32(e + 0x24);
    if (!before) return true;
    c->gpr[3] = before;
    call(c, method(before, kEndTest), returnAddress);
    return (c->gpr[3] & 0xFF) != 0;
}

/* the state machine 0x20D610 of an AI character e: runs its state, and goes on while that changes */
void think(ppu_context* c, Addr e)
{
    if (load8(e + 0x5D0)) {                                      /* asked to start anew */
        store8(e + 0x5D0, 0);
        setState(c, e, -1, 0x0020DA0C);
        setState(c, e, 1, 0x0020DA18);
    }
    for (;;) {
        const uint32_t state = load32(e + 0x340);
        const bool waits = state == 0 || state == 3 || state == 5 || state == 6, rests = state - 8u <= 2u, thinks = state == kThinks;
        if (!waits && !rests && !thinks) {
            /* the game's, from this state on. It starts with the request to start anew, which the PS3 looks at once a frame,
             * before its loop: one made just now waits for the next frame there, so it is kept from it here */
            const bool asked = load8(e + 0x5D0) != 0;
            if (asked) store8(e + 0x5D0, 0);
            gameFunction(c, 0x0020D610, e, 0x0020E2B8);
            if (asked) store8(e + 0x5D0, 1);
            s_n.toGame++;
            return;
        }
        if (!thinks || !load8(e + 0x3EC)) gameFunction(c, 0x0020D44C, e, 0x0020D698);      /* off its feet without a state for it: starts one */
        switch (load32(e + 0x340)) {
        case 0: case 3: if (over(c, e, 0x0020D6F8)) setState(c, e, (int32_t)kThinks, 0x0020D8F8); break;
        case 5: case 6: if (over(c, e, 0x0020D960)) setState(c, e, 3, 0x0020D97C); break;
        case kThinks: {
            const Addr brain = load32(e + 0x350);
            const Method choose = method(brain, 0x1C);
            c->gpr[3] = brain;
            call(c, choose, 0x0020D87C);
            s_n.brains++;
            break;
        }
        default: break;                                          /* 8..10: nothing. (0x20D44C went to another: the next round runs it) */
        }
        if (load32(e + 0x340) == state) return;
    }
}

/* 0x20E268: the AI character's update */
void aiUpdate(ppu_context* c, Addr e)
{
    StackFrame frame(c, 0x20);
    const Addr n = load32(e + 0x1C), goal = e + 0x730;
    if (load8(goal + 0x78) || load32(goal + 0x60) != 0xFFFFFFFFu || load32(goal + 4) == 4) {
        c->gpr[4] = n;
        gameFunction(c, 0x00208B28, goal, 0x0020E2A0);
    } else s_n.idleParts++;
    if (load32(e + 0x630) <= 1) { c->gpr[4] = 1; gameFunction(c, 0x0020E1A8, e, 0x0020E2A8); }
    else s_n.idleParts++;
    if (load32(e + 0x340) != 1 && load32(n + 0x3C0)) gameFunction(c, 0x00204C40, e, 0x0020E2B0);
    else s_n.idleParts++;
    think(c, e);
    gameFunction(c, 0x0020BCC4, e, 0x0020E2C0);
    gameFunction(c, 0x0020B79C, e, 0x0020E2C8);
    if (load32(e + 0x3E4) && load32(e + 0x3B0)) gameFunction(c, 0x002044E8, e, 0x0020E2D0);
    else s_n.idleParts++;
    gameFunction(c, 0x002070D0, e, 0x0020E2D0);
}

/* the AI character's part at the end of the behaviour's list, when all before it is idle or, *down, lying on the ground; else 0 */
Addr aiCharacter(Addr behaviour, Addr* down)
{
    *down = 0;
    Addr s = load32(behaviour + 0x38);
    for (int k = 0; s && k < 8; k++) {
        const uint32_t code = method(s, kUpdate).code;
        const Addr next = load32(s + 0x28);
        if (code == kAiState) return next ? 0 : s;
        if (code == kScriptState) { if (load32(s + 0x12C) || (load32(s + 0x160) << 1)) return 0; }
        else if (code == kDownState) *down = s;
        else if (code != kEmptyState) return 0;
        s = next;
    }
    return 0;
}
/* the words of its mind that others may change (0x20C038 sets the state from hits, scripts and the physics), with those the
 * moves' tests ask about (move_choice.cpp): a better move is seen in the frame it becomes possible */
uint32_t mindOf(Addr behaviour, Addr e, Addr down)
{
    const Addr n = load32(e + 0x1C);
    uint32_t h = fold(2166136261u, load32(behaviour + 0x38));
    h = fold(h, load32(behaviour + 0x70));
    h = fold(h, load32(e + 0x340)); h = fold(h, load8(e + 0x5D0) * 2u + (load8(e + 0x3EC) != 0));
    h = fold(h, load32(e + 0x24)); h = fold(h, load32(e + 0x350)); h = fold(h, load32(e + 0x738));
    h = fold(h, load32(e + 0x734)); h = fold(h, load8(e + 0x740) * 2u + load8(e + 0x780));       /* what it knows of its target */
    h = fold(h, load32(e + 0x7A0)); h = fold(h, load32(e + 0x7B0)); h = fold(h, load8(e + 0x7D0) * 2u + load8(e + 0x7D8));
    h = fold(h, load32(e + 0x710)); h = fold(h, load32(e + 0x6F8)); h = fold(h, load32(e + 0x670)); h = fold(h, load8(e + 0x348));
    h = fold(h, load32(n + 0x1F54)); h = fold(h, load32(n + 0x1F5C)); h = fold(h, load32(n + 0x1F78)); h = fold(h, load8(n + 0x1FF4));
    if (down) {
        h = fold(h, load32(down + 0x5C)); h = fold(h, load8(down + 0x57)); h = fold(h, load32(down + 0x50));
        h = fold(h, load32(down + 0x64)); h = fold(h, load32(down + 0x68)); h = fold(h, load32(down + 0x6C)); h = fold(h, load32(n + 0x7F8));
    }
    if (const Addr brain = load32(e + 0x350)) h = fold(h, load32(brain + 0xD4));
    return h;
}
enum Rate { kEveryFrame, kCalm, kWaiting };
Rate rateOf(Addr e, Addr down)
{
    if (load8(e + 0x5D0)) return kEveryFrame;
    const uint32_t state = load32(e + 0x340);
    if (down) return state == 0 || state == 3 || state == 5 || state == 6 ? kWaiting : kEveryFrame;
    if (state != kThinks) return kEveryFrame;
    const Addr brain = load32(e + 0x350);
    const Addr move = brain ? load32(brain + 0xD4) : 0;
    if (!move || method(brain, 0x1C).code != kPlainBrain) return kEveryFrame;
    const uint32_t act = method(move, 0x24).code;
    if (act == kAtPlace || act == kRoute) return kCalm;
    if (act != kAlong) return kEveryFrame;
    const Addr with = load32(move + 0x54), other = with ? load32(with + 0x1C) : 0;       /* the AI part of the one it walks along with */
    return other && isCalm(other) ? kCalm : kEveryFrame;
}
/* lying: has one of the state's times come since it ran last? (0x311ABC: the end +0x6C; +0x64 and the entity's +0x7F8, both, to
 * get up; 0x310E24: the call for help +0x68.) A time that stays behind (no one near) does not count again. */
bool timeHasCome(Addr down, Addr n, uint32_t ranAt)
{
    const uint32_t now = load32(kFrameClock + 4), passed = now - ranAt;
    const uint32_t at[] = {load32(down + 0x6C) + 1, load32(down + 0x64), load32(n + 0x7F8), load32(down + 0x68)};
    for (uint32_t t : at) if (now - t < passed) return true;     /* ranAt < t <= now */
    return false;
}

/* pc_stats.h: summed once per tick of the frame clock */
uint64_t *s_stRan, *s_stOut;
void statsFrame()
{
    static uint32_t at;
    static uint64_t ran, out;
    const uint32_t now = load32(kFrameClock + 4);
    if (now == at) return;
    at = now;
    if (!s_stRan) {
        s_stRan = pc_stat_slot("People", "behaviour updates run", "times a character thought about what to do", PC_STAT_COUNT);
        s_stOut = pc_stat_slot("People", "behaviour updates left out", "times a calm character did not need to think", PC_STAT_COUNT);
    }
    pc_stat_add(s_stRan, s_n.ran - ran); pc_stat_add(s_stOut, s_n.leftOut - out);
    ran = s_n.ran; out = s_n.leftOut;
}

/* 0x314E04 itself */
void behaviourUpdate(ppu_context* c, Addr b)
{
    StackFrame frame(c, 0x20);
    store32(b + 4, load32(b + 4) + 1);
    for (Addr s = load32(b + 0x38); s;) {
        const Addr next = load32(s + 0x28);
        const Method update = method(s, kUpdate);
        if (update.code == kEmptyState) { s_n.emptyStates++; s = next; continue; }
        if (next) store32(next + 4, load32(next + 4) + 1);       /* (this update may take it out of the list) */
        if (update.code == kAiState) aiUpdate(c, s);
        else { c->gpr[3] = s; call(c, update, next ? 0x00314EB0 : 0x00314F20); }
        if (!next) break;
        const bool gone = !load32(next + 0x24) && load32(load32(next + 0x14) + 0x38) != next;    /* 0x30B168: no state before it, and not the first */
        release(c, next, 0x00314FB4);
        if (gone) break;
        s = next;
    }
    if (const Addr test = load32(b + 0x70)) {
        c->gpr[3] = test;
        call(c, method(test, kEndTest), 0x00314F58);
        if (c->gpr[3] & 0xFF) { c->gpr[3] = b; call(c, method(b, kEnd), 0x00315018); }
    }
    release(c, b, 0x00314FCC);
}

}   /* namespace */

bool character_behaviour(ppu_context* c)
{
    if (!mainThread(c) || !wc_on()) return false;
    const Addr b = argInt(c, 3), n = load32(b + 0x30);
    if (!n) return false;                                        /* no entity: not on the clock */
    if (load8(n + 0x375)) return true;                           /* switched off: the game's does nothing either */
    statsFrame();
    s_n.calls++;
    Person& p = person(n);
    Addr down;
    const Addr e = aiCharacter(b, &down);
    const bool wasCalm = p.calm;
    const Rate rate = e ? rateOf(e, down) : kEveryFrame;
    p.calm = rate != kEveryFrame;
    const bool due = dueToThink(p, e ? mindOf(b, e, down) : 0, rate == kWaiting);
    if (!due && (wasCalm || !p.calm) && !(down && timeHasCome(down, n, p.ticks))) { s_n.leftOut++; s_n.waited += rate == kWaiting; return true; }
    if (!p.calm) s_n.notCalm++;
    s_n.ran++;
    p.ticks = load32(kFrameClock + 4);
    {
        const OwnDoing doing(p);
        const OwnTime time(stepToThink(p));
        behaviourUpdate(c, b);
    }
    /* its new state is its own doing, too. (It may be gone: then the next one at its address starts anew, char_clock.cpp) */
    if (const Addr after = e && load32(b + 0x30) == n ? aiCharacter(b, &down) : 0) {
        p.mind = mindOf(b, after, down);
        p.calm = rateOf(after, down) != kEveryFrame;
    } else { p.mind = 0; p.calm = false; }
    return true;
}

void s4a_report()
{
    s4a_ground_report();
    s4a_moves_report();
    s4a_blend_report();
    s4a_path_report();
    s4a_locomotion_report();
    s4a_walk_report();
    s4a_prepare_report();
    if (s_n.calls)
        fprintf(stderr, "[s4a] behaviour (PS3_PC_CHARRATE): %llu calls, %llu ran (%llu not calm), %llu left out (%llu of them lying); %llu empty states and %llu idle parts not called; %llu brains asked, %llu other states by the game\n",
                (unsigned long long)s_n.calls, (unsigned long long)s_n.ran, (unsigned long long)s_n.notCalm, (unsigned long long)s_n.leftOut, (unsigned long long)s_n.waited,
                (unsigned long long)s_n.emptyStates, (unsigned long long)s_n.idleParts, (unsigned long long)s_n.brains, (unsigned long long)s_n.toGame);
    const ClockCounts& k = g_clockCounts;
    if (k.asked)
        fprintf(stderr, "[s4a] characters on the world clock: %llu asked, %llu due; run early: %llu for an event, %llu for new orders, %llu for a new state; %llu waited too long\n",
                (unsigned long long)k.asked, (unsigned long long)k.due, (unsigned long long)k.byEvent, (unsigned long long)k.byOrder,
                (unsigned long long)k.byMind, (unsigned long long)k.starved);
    if (k.byEvent) {
        static const char* const what[kEventWords] = {"health", "flags", "flags 2", "what it hangs on", "switched off", "target", "last hit", "its record", "1F80",
            "off its feet", "states", "body", "point of interest"};
        fprintf(stderr, "[s4a] events by word:");
        for (int i = 0; i < kEventWords; i++) if (k.word[i]) fprintf(stderr, " %s %llu", what[i], (unsigned long long)k.word[i]);
        fprintf(stderr, "\n");
    }
}

}   /* namespace game */
