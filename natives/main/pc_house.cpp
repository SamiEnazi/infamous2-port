/* Track C5, the house: script waits and wake-ups (pc_house.h has the switches).
 *
 * Why waits: a script that polls a condition does "wait(0)": a timer due one tick later (0x54FEC game clock, 0x547B8 the
 * other clock, both through 0x379E8 -> 0x79D34), whose action (0x38758) wakes the scripts, which wait again. The clocks
 * move 1440 ticks a second, once a frame: on the PS3 (30 frames a second) the timer fires 48 ticks later; drawn at 240
 * fps it fires 6 ticks later and the script asks 8 times as often. Here a wait of d ticks, 0 < d < 48, ends at
 * now + 43 + 5 d / 48 (43..47: the next PS3 frame, also with a frame a few ticks short; the order of deadlines kept).
 * Waits of 48 ticks and more, waits already due, and every other timer of the game are untouched. Outside the player's
 * camera (a cutscene, a scripted shot, or a title that says nothing) nothing is moved.
 *
 * Why the wake: 25 a frame in play (the three count routes), each with a heap array for one script.
 *
 * Game code is not restated here beyond what its functions do to the game's own data. */
#include <stdio.h>
#include <stdlib.h>

#include "pc_house.h"
#include "ps3emu/ps3_title_view.h"
#include "../../engine/libs/game/inf2_worldclock.h"

extern "C" unsigned long long ps3_ms_now(void);

namespace game {
namespace {

const uint32_t kToc = 0x009DB730;
const Addr kClock = 0x00A2C500;                 /* +4 the game's ticks (1440 a second), +8 the frame's seconds, +0x24 the other clock */
const uint32_t kWaitStartReturn = 0x00037A24;   /* 0x379E8's call of 0x79D34 */
const int32_t kPs3Frame = 48, kHeldMin = 43;

bool s_poll, s_press, s_wake, s_timerSkip, s_idleSkip;

struct Counts { uint64_t waits, held, heldRun, pressed, wakes, wakeIds, wakeLeft, states, statesGame; };
Counts s_n;
#define COUNT(x, n) __atomic_fetch_add(&s_n.x, (uint64_t)(n), __ATOMIC_RELAXED)

/* held waits, by timer id (main thread only): a slot taken over by a later id only loses that one's frame length */
struct Held { uint32_t id, start, clockOff, due; };         /* due: the wait's own time, before it was moved */
Held s_held[1024];
const uint32_t kHeldMask = 1023;

/* the pads, 0x690 bytes each: +0x24 the tick (of the other clock) each of 32 buttons went down at, written by 0x1963DC in
 * that frame and compared with "now" by 0x1983F0: IS_BUTTON_DOWN and IS_BTNK_DOWN are true in that one frame */
const Addr kPads = 0x00A73130;

/* ---- 0x1081B8 ------------------------------------------------------------------------------------------------- */
const Addr kScriptToc = 0x009AA958;         /* the script functions' r30: +(-0x7FFC) the script lists, +(-0x7FB4) the free list */

void destroyScript(ppu_context* c, Addr S)      /* nobody holds it: destroyed, its memory to the free list */
{
    c->gpr[3] = S;
    call(c, Method{0x00102B50, kToc}, 0x001082E8);
    const Addr pool = load32(kScriptToc - 0x7FB4), next = load32(pool + 0x20), used = load32(pool + 0x3C);
    store32(pool + 0x20, S);
    store32(S, next);
    store32(pool + 0x3C, used - 1);
}
/* S to state `to` (1 = run now, 2 = run in the next pass). From 4 (waiting on a timer, what a wake finds) here; any other
 * state is the game's function */
void wakeScript(ppu_context* c, Addr S, uint32_t to)
{
    const uint32_t from = load32(S + 0x6C);
    if (from == to) return;
    if (from != 4) {
        COUNT(statesGame, 1);
        c->gpr[3] = S;
        c->gpr[4] = to;
        call(c, Method{0x001081B8, kToc}, 0x00109048);
        return;
    }
    COUNT(states, 1);
    store32(S, load32(S) + 1);                  /* held while it changes */
    const uint32_t left = load32(S) - 1;        /* the wait no longer holds it */
    store32(S + 0x74, 0);
    store32(S, left);
    if (!left) destroyScript(c, S);             /* (the game goes on with it too; the caller holds a reference) */
    store32(S + 0x84, 0);
    store32(S + 0x80, 0);
    store32(S + 0x6C, to);
    if (to == 1) {
        c->gpr[3] = S;
        call(c, Method{0x00104718, kToc}, 0x00108584);
    } else {                                    /* the list of the next pass, which holds it */
        const Addr lists = load32(kScriptToc - 0x7FFC), head = load32(lists + 0x24);
        if (head) {
            store32(head + 0x90, S);
            store32(S + 0x94, load32(lists + 0x24));
        } else {
            store32(lists + 0x20, S);
        }
        store32(lists + 0x24, S);
        store32(S, load32(S) + 1);
    }
    const uint32_t end = load32(S) - 1;
    store32(S, end);
    if (!end) destroyScript(c, S);
}

/* 0x100F04: the script object with this id (+0x78) in the list (next +0x88), 0 = none */
Addr findScript(uint32_t id)
{
    const Addr lists = load32(kScriptToc - 0x7FFC);
    uint32_t steps = 0;
    for (Addr n = load32(lists + 4); n && steps < (1u << 16); n = load32(n + 0x88), steps++)
        if (load32(n + 0x78) == id) return n;
    return 0;
}

/* 0x38758 (r3 the wake action: +4 {ids, count}, +0x14 an argument, +0x24 its type, +0x28 "next pass" inverted) */
enum { kMaxWake = 64 };
void script_wake(ppu_context* c, ppu_hook_body body)
{
    const Addr self = argInt(c, 3);
    const int32_t n = (int32_t)load32(self + 8);
    Addr obj[kMaxWake];
    bool here = n <= kMaxWake;
    if (here && n > 0) {
        const Addr ids = load32(self + 4);
        for (int32_t i = 0; i < n && here; i++) here = (obj[i] = findScript(load32(ids + 4u * i))) != 0;   /* (a gone one: the game's) */
    }
    if (!here) { COUNT(wakeLeft, 1); runBody(c, body); return; }
    COUNT(wakes, 1);
    const uint64_t lr = c->lr;
    {
        StackFrame f(c, 0x40);
        if (n > 0) {
            COUNT(wakeIds, n);
            for (int32_t i = 0; i < n; i++) store32(obj[i], load32(obj[i]) + 1);
            c->gpr[3] = load32(self + 4);                       /* 0x648A74: the id array freed before any script runs */
            call(c, Method{0x004CF0A4, kToc}, 0x00648A90);
            store32(self + 8, 0);
            store32(self + 0x10, 0);
            store32(self + 4, 0);
            for (int32_t i = 0; i < n; i++) {
                if (load32(obj[i] + 0x84)) {                    /* it takes the wake's argument */
                    c->gpr[3] = obj[i];
                    c->gpr[4] = self + 0x14;
                    c->gpr[5] = (uint64_t)(int64_t)(int32_t)load32(self + 0x24);
                    call(c, Method{0x001017C4, kToc}, 0x000388F4);
                }
                const uint32_t to = load8(self + 0x28) ^ 1u ? 2u : 1u;
                wakeScript(c, obj[i], to);
                if (load32(obj[i] + 0x6C) == 7) {               /* 0x109010: an ended one's stream starts over */
                    c->gpr[3] = obj[i] + 0x14; c->gpr[4] = 0; c->gpr[5] = 0; c->gpr[6] = 0;
                    call(c, Method{0x00101C60, kToc}, 0x00109048);
                }
            }
            for (int32_t i = 0; i < n; i++) {                   /* 0x648D2C */
                const uint32_t left = load32(obj[i]) - 1;
                store32(obj[i], left);
                if (!left) destroyScript(c, obj[i]);
            }
        }
        c->gpr[3] = self;
        call(c, Method{0x00037C7C, kToc}, 0x00038924);
    }
    c->lr = lr;
}

bool on(const char* name)
{
    const char* e = getenv(name);
    return !(e && e[0] == '0' && !e[1]);
}

}   /* namespace */

uint32_t script_wait_due(const ppu_context* c, uint32_t time, int32_t which, uint32_t id)
{
    if (!s_poll || (uint32_t)c->lr != kWaitStartReturn || (which != 0 && which != 1)) return time;
    COUNT(waits, 1);
    const uint32_t off = which ? 0x24u : 4u, now = load32(kClock + off);
    const int32_t d = (int32_t)(time - now);
    if (d <= 0 || d >= kPs3Frame) return time;
    if (ps3_title_view_gameplay(ps3_ms_now()) != 1) return time;
    COUNT(held, 1);
    s_held[id & kHeldMask] = Held{id, now, off, time};
    return now + kHeldMin + (uint32_t)(d * (kPs3Frame - kHeldMin) / kPs3Frame);
}
bool held_wait_enter(Addr timer)
{
    if (!s_poll) return false;
    const uint32_t id = load32(timer + 0x14);
    Held& h = s_held[id & kHeldMask];
    if (h.id != id || !h.clockOff) return false;
    const float dt = (float)(int32_t)(load32(kClock + h.clockOff) - h.start) * (1.0f / 1440.0f), frame = loadFloat(kClock + 8);
    h.clockOff = 0;
    COUNT(heldRun, 1);
    if (!(dt > frame * 1.25f) || !(dt < 0.1f)) return false;    /* one frame, or nonsense: the frame's own length */
    wc_enter(dt);
    return true;
}
void held_wait_leave() { wc_leave(); }
bool held_waits_press()
{
    if (!s_poll || !s_press) return false;
    const uint32_t now = load32(kClock + 0x24);
    for (uint32_t pad = 0; pad < 2; pad++)
        for (uint32_t b = 0; b < 32; b++)
            if (load32(kPads + 0x690 * pad + 0x24 + 4 * b) == now) return true;
    return false;
}
bool held_wait_over(Addr timer)
{
    const uint32_t id = load32(timer + 0x14);
    const Held& h = s_held[id & kHeldMask];
    if (h.id != id || !h.clockOff || (int32_t)(h.due - load32(kClock + h.clockOff)) > 0) return false;
    COUNT(pressed, 1);
    return true;
}
bool timer_skip_on() { return s_timerSkip; }
bool idle_skip_on() { return s_idleSkip; }

void pc_house_install()
{
    s_poll = on("PS3_PC_SCRIPTPOLL");
    s_press = on("PS3_PC_SCRIPTPRESS");
    s_wake = on("PS3_PC_SCRIPTWAKE");
    s_timerSkip = on("PS3_PC_TIMERSKIP");
    s_idleSkip = on("PS3_PC_IDLESKIP");
    if (s_wake) ppu_hook_set(0x00038758, script_wake);
    fprintf(stderr, "[house] script waits at 30 Hz %d (ended by a press %d), script wake %d, empty timer lists %d, idle updaters %d\n", s_poll, s_press, s_wake, s_timerSkip, s_idleSkip);
}
void pc_house_report()
{
    fprintf(stderr, "[house] script waits %llu (%llu held to the next PS3 frame, %llu of them run, %llu at once for a press); wakes %llu (%llu scripts, %llu the game's), states %llu here + %llu the game's\n",
            (unsigned long long)s_n.waits, (unsigned long long)s_n.held, (unsigned long long)s_n.heldRun, (unsigned long long)s_n.pressed, (unsigned long long)s_n.wakes,
            (unsigned long long)s_n.wakeIds, (unsigned long long)s_n.wakeLeft, (unsigned long long)s_n.states, (unsigned long long)s_n.statesGame);
}

}   /* namespace game */
