/* The characters on the world clock: char_clock.h. */
#include "char_clock.h"
#include "scene_nodes.h"
#include "characters_s4a.h"
#include <stdlib.h>
#include <string.h>

namespace game {

ClockCounts g_clockCounts;

namespace {

const float kLongestStep = 0.25f;        /* seconds: a character's step is never longer (a load, a stall) */
const float kWaits = 1.0f / 7.5f;        /* seconds between the runs of one that only waits */
const float kStarved = 0.2f;             /* seconds without a run: it runs, whatever the clock says (the slowest tier is 7.5 Hz) */
const float kAlert = 1.0f, kBusy = 0.25f, kOrdered = 0.05f;       /* seconds of every-frame updates: hit or changed (every frame), not calm (30 Hz), new orders */

/* the drawn frame: a new one when the game clock's last-tick timebase (+0xE0, 64 bits) changed; that stands still within a frame */
uint32_t s_frame = 1, s_stamp[2];
double s_time;                           /* game seconds, the frames' lengths added up */
float s_length;                          /* this frame's length, as the game's functions see it (+8) */

bool finite(float f) { return f - f == 0.0f; }

void newFrame()
{
    const uint32_t hi = load32(kFrameClock + 0xE0), lo = load32(kFrameClock + 0xE4);
    if (__builtin_expect(hi == s_stamp[0] && lo == s_stamp[1], 1)) return;
    s_stamp[0] = hi; s_stamp[1] = lo;
    if (++s_frame == 0) s_frame = 1;
    /* +8 = +0 (the real length) * +0x10 (the scale); if it is not, someone's wc_enter is on or the game set it by hand */
    const float seen = loadFloat(kFrameClock + 8), made = loadFloat(kFrameClock) * loadFloat(kFrameClock + 0x10);
    const float d = seen - made;
    s_length = d < 1e-6f && d > -1e-6f ? seen : made;
    if (!finite(s_length) || s_length < 0.0f) s_length = 0.0f;
    if (s_length > kLongestStep) s_length = kLongestStep;
    s_time += s_length;
}

const bool s_stats = [] { const char* e = getenv("PS3_PC_S4A_STATS"); return e && *e && *e != '0'; }();
Person s_people[1024];
const uint32_t kRowMask = 1023;

/* what others do to it. Only words that nobody writes on the side: +0x11E, in the middle of its flags, is the palette its pose is
 * in. Every new pose flips it, and read as an event it kept all people at every frame. */
void readEvents(Addr n, uint32_t (&w)[kEventWords])
{
    w[0] = load32(n + 0x7F0);                                    /* health (0x363904 sets it) */
    w[1] = load32(n + 0x118);                                    /* its flags */
    w[2] = load32(n + 0x11C) & 0xFFFF00FFu;
    w[3] = load32(n + 0x1C) + load8(n + 0x64);                   /* what it hangs on: carried, riding */
    w[4] = load8(n + 0x375);                                     /* switched off */
    w[5] = load32(n + 0x1E18);                                   /* its target's record */
    w[6] = load32(n + 0x1E74); w[7] = load32(n + 0x1E78);        /* the last hit and its record (0x364044) */
    w[8] = load32(n + 0x1F80);
    w[9] = load32(n + 0x1E70); w[10] = load32(n + 0x378); w[11] = load32(n + 0x3C0);     /* off its feet (0x204B0C), its states, its body */
    w[12] = load32(n + 0x1FA0);                                  /* its point of interest (0x36D168) */
}
bool sameEvents(const Person& p)
{
    uint32_t w[kEventWords];
    readEvents(p.entity, w);
    return memcmp(w, p.seen, sizeof w) == 0;
}

float step(Person::Half& half)
{
    /* it ran in the frame before: exactly the frame's length, so the every-frame ones see the game's own number */
    float d = half.ran + 1 == s_frame ? s_length : (float)(s_time - half.at);
    half.at = s_time; half.ran = s_frame;
    if (!(d >= 0.0f)) d = 0.0f;
    return d < kLongestStep ? d : kLongestStep;
}

/* asked about in every frame; if not (new, its controller was off, no brain for a while) it starts as if it ran in the frame before */
bool resumed(Person::Half& half)
{
    const bool gap = s_frame - half.asked > 1u;
    half.asked = s_frame;
    if (gap) { half.ran = s_frame - 1; half.at = s_time - s_length; }
    return gap;
}

}   /* namespace */

uint32_t ordersOf(Addr controller)
{
    uint32_t h = 2166136261u;
    h = fold(h, load32(controller + 0x784));                     /* its settings */
    h = fold(h, load32(controller + 0x788));                     /* wanted at all */
    h = fold(h, load32(controller + 0x7C4));                     /* the path's next point */
    h = fold(h, load32(controller + 0x778));
    h = fold(h, load32(controller + 0x798));                     /* the walk's clips */
    h = fold(h, load32(controller + 0x7CC));                     /* its mode (1: asked to step aside, 2: a place in a group) */
    return h;
}

void ordersSeen(Person& p, Addr controller) { p.orders = ordersOf(controller); }

OwnDoing::OwnDoing(Person& who) : p(who), clean(sameEvents(who)) {}
OwnDoing::~OwnDoing() { if (clean) readEvents(p.entity, p.seen); }

Person& person(Addr n)
{
    newFrame();
    const uint32_t row = (n >> 4) * 2654435761u >> 22;
    Person* p = 0;
    Person* oldest = &s_people[row];
    for (uint32_t k = 0; k < 16; k++) {
        Person& q = s_people[(row + k) & kRowMask];
        if (q.entity == n) { p = &q; break; }
        if (!q.entity) { oldest = &q; break; }
        if ((int32_t)(q.frame - oldest->frame) < 0) oldest = &q;
    }
    /* new, or not seen for a while (another one may live at its address now) */
    if (!p || s_frame - p->frame > 30u) {
        if (!p) p = oldest;
        *p = Person();
        p->entity = n;
        p->move.asked = p->think.asked = s_frame - 2;           /* (resumed() starts them) */
        p->move.at = p->think.at = s_time - s_length;
        readEvents(n, p->seen);
        p->frame = s_frame - 1;
    }
    if (p->frame == s_frame) return *p;
    p->frame = s_frame;
    if ((++g_clockCounts.asked & 0x3FFFF) == 0 && s_stats) s4a_report();
    uint32_t now[kEventWords];
    readEvents(n, now);
    p->eventful = memcmp(now, p->seen, sizeof now) != 0;
    if (p->eventful) {
        for (int k = 0; k < kEventWords; k++) if (now[k] != p->seen[k]) { g_clockCounts.word[k]++; p->seen[k] = now[k]; }
        g_clockCounts.byEvent++;
        wc_promote(n, kAlert);
    } else if (!p->calm || s_frame - p->think.asked > 2u) wc_steady(n, kBusy);       /* no behaviour that says it is calm (scripted): the PS3's own rate */
    float unused = 0.0f;
    p->due = wc_due(n, &unused) != 0;                            /* (the steps are the two halves' own) */
    const double longest = s_time - (p->move.at > p->think.at ? p->move.at : p->think.at);
    if (!p->due && longest > kStarved) { p->due = true; g_clockCounts.starved++; }
    if (p->due) g_clockCounts.due++;
    return *p;
}

bool dueToMove(Person& p, Addr controller)
{
    const bool starts = resumed(p.move);
    const uint32_t orders = ordersOf(controller);
    if (orders == p.orders) return p.due || starts;
    p.orders = orders;
    if (!p.due) { g_clockCounts.byOrder++; wc_promote(p.entity, kOrdered); }
    return true;
}
bool dueToThink(Person& p, uint32_t mind, bool waiting)
{
    const bool starts = resumed(p.think);
    if (mind == p.mind) return starts || (waiting ? p.eventful || s_time - p.think.at >= kWaits : p.due);
    p.mind = mind;
    if (!p.due) { g_clockCounts.byMind++; wc_promote(p.entity, kAlert); }
    return true;
}
bool isCalm(Addr n)
{
    newFrame();
    const uint32_t row = (n >> 4) * 2654435761u >> 22;
    for (uint32_t k = 0; k < 16; k++) {
        const Person& q = s_people[(row + k) & kRowMask];
        if (q.entity == n) return q.calm && s_frame - q.think.asked <= 2u;
        if (!q.entity) break;
    }
    return false;
}
float stepToMove(Person& p) { return step(p.move); }
float stepToThink(Person& p) { return step(p.think); }

OwnTime::OwnTime(float step) : entered(false)
{
    if (step == s_length) return;
    if (loadFloat(kFrameClock + 8) != s_length) return;          /* (a scheduler above: the object's time is on already) */
    wc_enter(step);
    entered = true;
}

}   /* namespace game */
