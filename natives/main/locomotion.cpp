/* Row 85 PS3_PC_CHARMOVE: the characters' controllers (0x1DDFA4 -> the walkers' job -> 0x1DFE78) on the world clock, PC code.
 *
 * A controller turns "go there" (a path, its settings) into a wanted velocity and turn, and those into which walk clips play how fast.
 * The clips move the character; they, the physics and the drawing are not touched here, so a character whose controller is left out
 * goes on walking as it was told last.
 *
 * What the PS3 does in every frame, for every character near enough to have one (crowd ~50):
 *   0x1DDFA4: prepare each controller (0x1DBFA0: path, place, facing, the ground's layer), list them, let the nav world's objects
 *             add themselves as obstacles, cut the list into at most 8 jobs (0x352758, job 200) that all get the frame's length;
 *   0x1DFE78: wait for the jobs, then for each: the answer to clips, walk states, turning (0x1DF860 with 0x1DCBCC, 0x1DC910, 0x4A398).
 * Here only the characters that are due (char_clock.h) are prepared, moved by the jobs and finished, each with its own step:
 *   - the list has the due ones first, sorted by their step, then all others. A job gets the whole list, a range of it to move and one
 *     step, so the ranges cover the due ones only and each holds one step (char_steps.h);
 *   - the others stay in the list because the job steers people round each other: only their place is brought up to date;
 *   - nobody due: no obstacles gathered, no jobs, nothing to wait for;
 *   - finishing runs with the character's step as the clock's frame length (its blends and turns use it).
 * What a controller is asked for is kept until it runs: the "settings changed" byte +0x780, the path +0x7C4, "step aside" +0x7C8..
 * +0x7D4 are only cleared by its own update; new orders run it in the same frame (char_clock.cpp ordersOf).
 * Preparing one, the obstacles and the jobs (0x1DBFA0, 0x277F3C, 0x1DD4D0, 0x352758) are row 87 (walk_prepare.cpp, walk_jobs.cpp; off: the
 * game's), finishing one (0x1DF860) row 86 (walk_control.cpp). 0x1DD7F0 (places in a group, every frame) is track C1b's. */
#include <stdio.h>

#include "char_clock.h"
#include "char_steps.h"
#include "characters_s4a.h"
#include "math3d.h"
#include "nan_check.h"
#include "scene_nodes.h"
#include "trail.h"
#include "walk_control.h"
#include "walk_prepare.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */
namespace {

/* the controllers' manager (r3 of both, 0xA76400) */
enum : uint32_t {
    kJobs = 0x10, kFences = 0x190, kJobCount = 0x1B0,            /* 8 x 48 bytes, 8 x 4 */
    kList = 0x1B4, kListCount = 0x1B8, kListRoom = 0x1C0,        /* the characters' records (controller + 0x40) */
    kObstacles = 0x1C4, kOutlines = 0x1C8, kOutlinesEnd = 0x1D4,
    kSlots = 0x1E4, kSlotCount = 0x1E8,                          /* all controllers by their number; 0 = given back */
};
enum : uint32_t { kSelf = 0x40, kPlace = 0x40, kEntity = 0x74, kNumber = 0x04, kRecordNumber = 0x43C };
const Addr kNavWorldAt = 0x009A61D4, kMeshAt = 0x009A62E0, kFenceRingsAt = 0x009A6330, kFenceTagAt = 0x009A6334, kJobTableAt = 0x009A6184;
const uint32_t kMost = 1024;                                     /* the job takes no more people */

struct Mover { Addr controller; Person* who; float step; };
Mover s_due[kMost];
uint32_t s_dueCount;
bool s_kicked;

struct Counts { uint64_t frames, quiet, all, moved, jobs, most; } s_n;

PC_INLINE void gameFunction(ppu_context* c, uint32_t code, Addr self, uint32_t returnAddress)
{
    c->gpr[3] = self;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}

/* The controller in slot i; a slot given back is filled with the last one (its number changes with it). 0: no more. */
Addr controllerAt(Addr m, uint32_t i)
{
    const Addr slots = load32(m + kSlots);
    int32_t count = (int32_t)load32(m + kSlotCount);
    if ((int32_t)i >= count) return 0;
    if (const Addr a = load32(slots + 4 * i)) return a;
    while (count > 0 && !load32(slots + 4u * (uint32_t)(count - 1))) count--;
    if (count <= (int32_t)i) { store32(m + kSlotCount, (uint32_t)count); return 0; }
    const Addr last = load32(slots + 4u * (uint32_t)(count - 1));
    store32(slots + 4 * i, last);
    store32(last + kNumber, i);
    store32(m + kSlotCount, (uint32_t)(count - 1));
    return last;
}

PC_INLINE Vec placeOf(Addr entity)                               /* 0x4AAF28 */
{
    const Node n = Node{entity};
    const Addr joint = n.parentJointMatrix();
    const Vec place = n.placeInParent();
    return joint ? transform(loadMat4(joint), place) : place;
}
PC_INLINE bool finite(Vec v) { return (_mm_movemask_ps(_mm_cmpeq_ps(sub(v, v), zero())) & 7) == 7; }

/* how many jobs the game would make for so many characters (its table, thresholds rising) */
uint32_t jobsFor(uint32_t people)
{
    const Addr table = load32(kJobTableAt) + 0x70;
    uint32_t k = 8;
    while (k > 1 && (int32_t)load32(table + 4 * (k - 1)) >= (int32_t)people) k--;
    return k;
}

}   /* namespace */

/* 0x1DDFA4 */
bool controllers_kick(ppu_context* c)
{
    s_kicked = false;
    if (!mainThread(c) || !wc_on()) return false;
    const Addr m = argInt(c, 3);
    if ((int32_t)load32(m + kSlotCount) > (int32_t)kMost) return false;
    StackFrame frame(c, 0x20);
    gameFunction(c, 0x001DD7F0, m, 0x001DDFF4);
    static Addr others[kMost];
    const bool prepares = groupOn(kS4aPrepareGroup);
    uint32_t due = 0, rest = 0;
    for (uint32_t i = 0; due + rest < kMost; i++) {
        const Addr a = controllerAt(m, i);
        if (!a) break;
        const Addr entity = load32(a + kEntity);
        if (!entity) continue;                                   /* (never seen: a controller has its character from the start) */
        Person& p = person(entity);
        if (dueToMove(p, a)) {
            s_due[due++] = Mover{a, &p, stepToMove(p)};
            const OwnDoing doing(p);
            if (prepares) prepareWalk(c, a);
            else gameFunction(c, 0x001DBFA0, a, 0x001DE060);
            ordersSeen(p, a);                                    /* (it drops path points it has reached) */
        } else {
            others[rest++] = a;
            const Vec place = placeOf(entity);                   /* the others walk round where it is, not where it was */
            if (finite(place)) storeVec(a + kPlace, place);
        }
    }
    s_dueCount = due;
    s_kicked = true;
    s_n.frames++; s_n.all += due + rest; s_n.moved += due;
    if (due > s_n.most) s_n.most = due;
    if (!due) {                                                  /* nothing to do: the lists stay empty */
        s_n.quiet++;
        gameFunction(c, 0x001DA798, m, 0x001DE0D0);
        return true;
    }
    for (uint32_t i = 1; i < due; i++) {                         /* by step; few different ones, the order among equals kept */
        const Mover x = s_due[i];
        uint32_t k = i;
        for (; k && s_due[k - 1].step > x.step; k--) s_due[k] = s_due[k - 1];
        s_due[k] = x;
    }

    const uint32_t people = due + rest;
    if ((int32_t)load32(m + kListRoom) < (int32_t)people) { c->gpr[4] = people; gameFunction(c, 0x0067D3A4, m + kList, 0x001DE080); }
    const Addr list = load32(m + kList);
    for (uint32_t i = 0; i < due; i++) store32(list + 4 * i, s_due[i].controller + kSelf);
    for (uint32_t i = 0; i < rest; i++) store32(list + 4 * (due + i), others[i] + kSelf);
    store32(m + kListCount, people);

    if (prepares) gatherObstacles(c, m);
    else {
        c->gpr[4] = m;
        gameFunction(c, 0x00277F3C, load32(kNavWorldAt), 0x001DE1BC);    /* the obstacles add themselves */
        gameFunction(c, 0x001DD4D0, m, 0x001DE1C8);
    }

    static float steps[kMost];
    for (uint32_t i = 0; i < due; i++) steps[i] = s_due[i].step;
    StepRange ranges[kMostRanges];
    const uint32_t jobs = splitBySteps(steps, due, jobsFor(due), ranges);
    store32(m + kJobCount, jobs);
    const Addr outlines = load32(m + kOutlines);
    for (uint32_t k = 0; k < jobs; k++) {
        const Addr d = m + kJobs + 48 * k;
        store32(d, people);
        store32(d + 4, ranges[k].first);
        store32(d + 8, ranges[k].count);
        store32(d + 12, outlines ? load32(m + kObstacles) : 0);
        store32(d + 16, outlines ? load32(m + kOutlinesEnd) - outlines : 0);
        store32(d + 20, load32(kFrameClock + 4));
        storeFloat(d + 24, ranges[k].step);
        store32(d + 28, load32(kMeshAt));
        for (uint32_t w = 32; w < 48; w += 4) store32(d + w, 0);
    }
    if (prepares) kickWalkers(c, m + kJobs, jobs, list, outlines, m + kFences);
    else for (uint32_t k = 0; k < jobs; k++) {
        StackFrame out(c, 0x20);
        c->gpr[4] = m + kJobs + 48 * k;
        c->gpr[5] = list;
        c->gpr[6] = outlines;
        gameFunction(c, 0x00352758, out.room(), 0x001DE2A8);
        store32(m + kFences + 4 * k, load32(out.room()));
    }
    s_n.jobs += jobs;
    return true;
}

/* 0x1DFE78 */
bool controllers_finish(ppu_context* c)
{
    if (!s_kicked || !mainThread(c)) return false;               /* (the game's kick ran: its own finish) */
    s_kicked = false;
    const Addr m = argInt(c, 3);
    StackFrame frame(c, 0x20);
    const uint32_t jobs = load32(m + kJobCount);
    for (uint32_t k = 0; k < jobs && k < kMostRanges; k++) {
        const Addr fence = m + kFences + 4 * k;
        const int32_t ring = (int8_t)load8(fence);
        if (ring < 0) continue;                                  /* done */
        const Addr tag = load32(kFenceTagAt);
        c->gpr[4] = fence;
        c->gpr[5] = (uint64_t)load32(tag) << 32 | load32(tag + 4);
        gameFunction(c, 0x0038B43C, load32(kFenceRingsAt) + 384u * (uint32_t)ring, 0x001DFF04);
    }
    for (uint32_t i = 0; i < s_dueCount; i++) {
        const Addr record = s_due[i].controller + kSelf;
        /* its slot, not the pointer: finishing one before may have given it back */
        const Addr a = load32(load32(m + kSlots) + 4 * load32(record + kRecordNumber));
        if (!a) continue;
        nanVecs(kS4aMoveGroup, "controllers_finish", "velocity", a + 0x750, 1);
        Person& p = *s_due[i].who;
        const bool clean = ordersOf(a) == p.orders;              /* (else: new orders since the kick, for the next frame) */
        {
            const OwnDoing doing(p);
            const OwnTime time(s_due[i].step);
            if (!groupOn(kS4aWalkGroup) || !finishWalk(c, a)) gameFunction(c, 0x001DF860, a, 0x001DFF68);
        }
        if (clean) ordersSeen(p, a);
    }
    s_dueCount = 0;
    gameFunction(c, 0x001DA798, m, 0x001DFF9C);
    return true;
}

void s4a_locomotion_report()
{
    if (s_n.frames)
        fprintf(stderr, "[s4a] controllers (PS3_PC_CHARMOVE): %llu frames (%llu with nobody due), %llu characters, %llu moved, %llu left out, at most %llu at once, %llu jobs\n",
                (unsigned long long)s_n.frames, (unsigned long long)s_n.quiet, (unsigned long long)s_n.all, (unsigned long long)s_n.moved,
                (unsigned long long)(s_n.all - s_n.moved), (unsigned long long)s_n.most, (unsigned long long)s_n.jobs);
}

}   /* namespace game */
