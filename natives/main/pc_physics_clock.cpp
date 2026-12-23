/* Which steps the bodies get (pc_physics.h). A body is moved by its object's own update, and the world clock
 * (inf2_worldclock.h) says when that comes: every drawn frame for Cole and what is near or fast, 30 times a second for
 * the rest, less for the far ones. Here is what only the physics knows: who touches whom. Two bodies that touch must
 * not live in two different times, or one pushes into the other between its steps. So
 *   - everything Cole touches, and a pile near him, with something in it that has to be updated in every drawn frame, or
 *     with anything but loose things in it (people, cars), gets the drawn frames' steps, all of it;
 *   - every other pile shares one step, the PS3's 30 a second: its members follow one of them (wc_lead), which is kept from
 *     being updated less often (wc_steady). Between two steps nothing of the pile moves, so it is not solved either; the
 *     drawing blends it. What promotes one member (a hit, an event, Cole) promotes them all, by the clock's own rule.
 *
 * No time may be lost or given twice when a body changes steps. The clock knows when an object's own turn last came, not that
 * it was updated with another one since. So who follows whom only changes in a frame in which all of them were updated (they
 * are put on every drawn frame until that is so, which takes one or two), here after the frame's updates; and one that
 * is let go is new to the clock (wc_forget): it runs in the next frame, with that frame's step.
 * A pile that falls apart follows its lead for kApart longer (it may only have bounced); what is still a pile without the
 * lead then finds one of its own. So a lead is always in the pile it leads, and nothing that rolls from one to the next
 * ties the two together.
 * The world's tick (inf2_tick_core.h) names leads too: the top of what hangs together. Whatever hangs on something, or has
 * something of the clock's hanging on it, is left to it: its pile gets the drawn frames' steps. */
#include <stdio.h>
#include "pc_physics.h"

namespace game {
namespace phys {

static const Addr kCole = 0x00A6E9E4, kClock = 0x00A2C500;
static const float kHold = 0.25f;                          /* seconds; a pile that stays one says so in every frame */
static const float kOnce = 0.02f;                          /* as short as it gets: to be updated in the same frame */
static const double kApart = 0.35;
static const double kGone = 2.0;                           /* nobody updates it any more: it sleeps, or is no more */
static const double kSlow = 1.5;                           /* seconds: so long ago at most the clock had it below every frame by
                                                            * itself. (Our own kHold and the clock's 0.5 s after it are shorter) */
static const float kNear = 1600.0f;                        /* cm from Cole; the clock's own 8 m from him or the camera, and room for it */
static const uint32_t kMostShares = 4096;

struct Share {                                             /* an object that is, or just was, in a pile that can share its steps */
    Addr key;
    Addr lead;                                             /* it is updated with this one; 0: by itself */
    uint32_t members;                                      /* that follow it */
    uint32_t serial, ran;                                  /* the clock's count, and the frame (s_frame) it last went up in */
    uint32_t inCall, out;                                  /* out: the frame it was let go in */
    double seen, with, slow;                               /* s_now: last in such a pile; in one with its lead; slower than every frame */
    bool steady;                                           /* that was the second frame in a row */
    bool hung;                                             /* on something, or something the clock knows hangs on it */
};
struct Where { Addr key; uint32_t at; };
static Array<Share> s_shares;
static Table<Where> s_where;
static Array<uint32_t> s_pile;                             /* places in s_shares */
static double s_now;
static uint32_t s_frame, s_inCall;

uint32_t clock_serial(Addr object) { return g_on.clock ? g_host->wc_serial(object) : 0; }

static Share* shareOf(Addr object) { const Where* w = s_where.find(object); return w ? &s_shares[w->at] : 0; }
/* (told before its time is over: told after it, it has missed a frame that the others had. One that was let go in this frame runs
 * in the next ones by itself; the clock would begin its time now, before the frame that it has had) */
static void withTheFrame(Addr object, float seconds)
{
    if (object < 0x10000u) return;
    if (const Share* const q = shareOf(object)) if (q->out == s_frame) return;
    g_counts.together += g_host->wc_tier(object) != 0;
    g_host->wc_promote(object, seconds);
}

/* ---- who follows whom ---- */
static void follow(Share& q, Share& lead)
{
    if (Share* const was = q.lead ? shareOf(q.lead) : 0) was->members--;
    q.lead = lead.key; q.with = s_now;
    lead.members++;
    g_host->wc_lead(q.key, q.lead);
    q.serial = g_host->wc_serial(q.key);
}
PC_INLINE bool hangsOn(Addr object) { return load8(object + 0x64) && load32(object + 0x1C); }
static void letGo(Share& q)
{
    if (Share* const was = shareOf(q.lead)) was->members--;
    q.lead = 0; q.out = s_frame;
    if (!hangsOn(q.key)) g_host->wc_forget(q.key);         /* (else the tick has told the clock, or will, whom it follows) */
    q.serial = g_host->wc_serial(q.key);
}
/* once a frame, after its updates */
static void upkeep()
{
    for (uint32_t i = 0; i < s_shares.n; i++) {
        Share& q = s_shares[i];
        const uint32_t serial = g_host->wc_serial(q.key);
        if (serial != q.serial) { q.serial = serial; q.steady = q.ran == s_frame - 1; q.ran = s_frame; }
    }
    bool dropped = false;
    for (uint32_t i = 0; i < s_shares.n; i++) {
        Share& q = s_shares[i];
        const bool runs = q.ran == s_frame, gone = s_now - q.seen > kGone;
        if (q.lead) {
            Share* const lead = shareOf(q.lead);
            /* (updated without its lead: the clock was told otherwise, one of the two died or hangs on something now) */
            if (gone || !lead || (runs && (lead->ran != s_frame || s_now - q.with > kApart))) letGo(q);
        }
        if (gone && !q.lead && !q.members) { q.key = 0; dropped = true; }
    }
    if (!dropped) return;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < s_shares.n; i++) if (s_shares[i].key) s_shares[kept++] = s_shares[i];
    s_shares.n = kept;
    memset((void*)s_where.at, 0, s_where.size * sizeof(Where)); s_where.used = 0;
    for (uint32_t i = 0; i < kept; i++) s_where.add(s_shares[i].key)->at = i;
}
/* does it hang on something, or does something hang on it that has its own place on the clock? That one would go on by the
 * object's own turns (children: +0x34, the next +0x24; a parent: +0x1C when the byte +0x64 is set) */
static bool hangs(Addr object)
{
    if (hangsOn(object)) return true;
    uint32_t guard = 0;
    for (Addr child = load32(object + 0x34); child >= 0x10000u && guard < 64; child = load32(child + 0x24), guard++)
        if (load32(child + 0x1C) == object && g_host->wc_serial(child)) return true;
    return guard == 64;
}
static float fromCole(Addr object, Vec cole) { const Vec d = sub(loadVec(object + 0xE0), cole); return first(dot3(d, d)); }

/* the pile's members into s_pile */
enum Steps { kDrawn, kWait, kWorld };                      /* the drawn frames' steps; those until it is known who is hot; the shared ones */
static Steps stepsFor(const Addr* objects, uint32_t n)
{
    const Addr coleAt = load32(kCole);
    if (!g_on.share || coleAt < 0x10000u) return kDrawn;
    if (s_shares.n + n > kMostShares) {
        static bool said;
        if (!said) { said = true; fprintf(stderr, "[phys-clock] %u things share the world's steps: the next ones take every drawn frame's\n", s_shares.n); }
        return kDrawn;
    }
    const Vec cole = _mm_setr_ps(loadFloat(coleAt + 0x1560), loadFloat(coleAt + 0x1564), loadFloat(coleAt + 0x1568), 0.0f);
    Steps steps = kWorld;
    s_pile.clear();
    s_inCall++;
    for (uint32_t i = 0; i < n; i++) {
        Where* w = s_where.find(objects[i]);
        if (!w) {
            w = s_where.add(objects[i]);
            w->at = s_shares.n;
            s_shares.push(Share{objects[i], 0, 0, g_host->wc_serial(objects[i]), 0, 0, 0, s_now, 0.0, -1.0e9, false, false});
        }
        Share& q = s_shares[w->at];
        if (q.inCall == s_inCall) continue;
        q.inCall = s_inCall;
        s_pile.push(w->at);
        q.seen = s_now;
        if (q.out == s_frame) { if (steps == kWorld) steps = kWait; }
        else if (g_host->wc_tier(q.key)) q.slow = s_now;        /* (one that follows: its lead) */
        if (!q.lead && !q.members && s_now - q.slow > kSlow && steps == kWorld) steps = kWait;
        if (!q.lead || ((s_frame + w->at) & 15u) == 0) q.hung = hangs(q.key);
        if (q.hung) { steps = kDrawn; g_counts.hung++; }
        const float d2 = fromCole(q.key, cole);
        if (!(d2 > kNear * kNear)) steps = kDrawn;         /* (or it is no number) */
    }
    return steps;
}
/* updated in this frame with this frame's step: not the first one after a sleep, whose rest the clock gives it next time */
PC_INLINE bool inStepNow(const Share& q) { return q.ran == s_frame && q.steady; }

void clock_together(const Addr* objects, uint32_t n, bool loose)
{
    if (!g_on.clock) return;
    const Steps steps = loose ? stepsFor(objects, n) : kDrawn;
    if (steps == kDrawn) {
        for (uint32_t i = 0; i < n; i++) withTheFrame(objects[i], kHold);
        return;
    }
    if (s_pile.n < 2) return;
    if (steps == kWait) {                                  /* the clock has one on every frame for its own reasons: that one is left alone, to see when they end */
        for (uint32_t i = 0; i < s_pile.n; i++) {
            Share& q = s_shares[s_pile[i]];
            if (!q.lead && !q.members && s_now - q.slow > kSlow) continue;
            withTheFrame(q.key, kHold);
            if (!q.lead) q.slow = s_now;
        }
        return;
    }
    /* the lead most of them have, if it is one of them; without one: who is nearest to Cole, the first the clock has to put on
     * every frame */
    Share *lead = 0, *away = 0;
    bool bounced = true;                                   /* all follow the same one, which was here a moment ago */
    for (uint32_t i = 0; i < s_pile.n; i++) {
        Share& q = s_shares[s_pile[i]];
        Share* const l = q.lead ? shareOf(q.lead) : q.members ? &q : 0;
        if (l && l->inCall == s_inCall) { if (!lead || l->members > lead->members) lead = l; continue; }
        if (l && !away) away = l;
        bounced &= l && l == away && s_now - q.with <= kApart;
    }
    if (!lead && away) {
        if (bounced) { g_host->wc_steady(away->key, 2.0f * kHold); g_counts.shared++; }
        else for (uint32_t i = 0; i < s_pile.n; i++) withTheFrame(s_shares[s_pile[i]].key, kOnce);       /* (until upkeep has let go of them) */
        return;
    }
    if (!lead) {
        const Addr at = load32(kCole);
        const Vec cole = _mm_setr_ps(loadFloat(at + 0x1560), loadFloat(at + 0x1564), loadFloat(at + 0x1568), 0.0f);
        float nearest = 0.0f;
        for (uint32_t i = 0; i < s_pile.n; i++) {
            Share& q = s_shares[s_pile[i]];
            const float d2 = fromCole(q.key, cole);
            if (!lead || d2 < nearest) { lead = &q; nearest = d2; }
        }
    }
    bool whole = true, inStep = inStepNow(*lead);
    for (uint32_t i = 0; i < s_pile.n; i++) {
        const Share& q = s_shares[s_pile[i]];
        if (&q == lead || q.lead == lead->key) continue;
        whole = false;
        inStep &= inStepNow(q);
    }
    if (!whole && inStep) {
        for (uint32_t i = 0; i < s_pile.n; i++) {
            Share& q = s_shares[s_pile[i]];
            if (&q == lead || q.lead == lead->key) continue;
            for (uint32_t k = 0; k < s_shares.n && q.members; k++) if (s_shares[k].lead == q.key) follow(s_shares[k], *lead);     /* two piles met */
            follow(q, *lead);
        }
    } else if (!whole)
        for (uint32_t i = 0; i < s_pile.n; i++) withTheFrame(s_shares[s_pile[i]].key, kOnce);
    for (uint32_t i = 0; i < s_pile.n; i++) {
        Share& q = s_shares[s_pile[i]];
        if (q.lead != lead->key) continue;
        q.with = s_now;
        if (lead->ran != s_frame) continue;
        if (q.ran == s_frame) g_host->wc_lead(q.key, q.lead);       /* (nothing, unless the clock forgot it: another one lives here now) */
        else withTheFrame(q.key, kOnce);
    }
    g_host->wc_steady(lead->key, 2.0f * kHold);
    g_counts.shared++;
}

/* what Cole touches is updated with him */
static void player()
{
    const Addr cole = load32(kCole);
    if (cole < 0x10000u) return;
    const Addr body = load32(cole + 0x138);
    if (body < 0x10000u || load32(body) < 0x10000u || load32(load32(body) + 0x24) != cole) return;
    uint32_t guard = 0;
    for (Addr link = load32(body + 0x7C); link && guard < 256; link = load32(link + 8), guard++) {
        const Addr contact = load32(load32(link)), other = load32(link + 4);
        if (!contact || load32(other + 4) - 5u > 2u) continue;                                    /* (the world does not move) */
        const Addr side = load32(contact + 0xC) == cole ? contact + 0x50 : contact;
        withTheFrame(load32(side + 8), kHold);
    }
}
void clock_frame()
{
    if (!g_on.clock) return;
    s_frame++;
    const float real = loadFloat(kClock), world = loadFloat(kClock + 8);        /* (the clock's time stands in a pause, too) */
    if (real > 0.0f && real < 1.0f && world > 0.0f) s_now += real;
    if (g_on.share) upkeep();
    player();
}

}   /* namespace phys */
}   /* namespace game */
