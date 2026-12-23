/* Row 86 PS3_PC_WALKCONTROL: after the walkers' job has worked out a character's wanted velocity, what its animations make of it
 * (0x1DF860 with 0x1DCBCC, 0x1DC910, 0x1DAD34, 0x1DF7FC, 0x1DAB2C, 0x4A398, 0x4A108; the clips' weights: walk_clips.cpp).
 *
 * Every frame, for every character whose controller is finished (locomotion.cpp):
 *   - its walk state (+0x78C: -1 none, 0 stands, 1 starts, 2 walks, 3 stops, 4 a start of its own) from the wish's length, the way left
 *     and its action's clip;
 *   - in 2 to 4 the velocity in its own space picks the walk's clips; in 0 and 1 its direction those of the start;
 *   - where it faces, and the lean into the change of speed.
 * The PS3 works out the character's whole matrix, its rotation without scale and the inverse, its own and its ground's velocity and the
 * distance to go for all of them. Here each is worked out when a state asks: one that stands asks for none of it.
 * The controller, the leans and the slots stay in the game's memory (others read them); in between everything is host floats.
 * Starting and ending a state, new settings, stepping aside and the body's mode (0x1DB1CC, 0x1D9F90, 0x1DABF0, 0x1DE860) are row 87's
 * (walk_prepare.cpp; off: the game's). The game's own still: an action's end test in state 1 (0x219E4, ~3), and an action of kind 0x10C
 * (never seen).
 * NaN: every quotient's divisor is tested; a lean that is not finite starts again from none. */
#include <stdio.h>

#include "characters_s4a.h"
#include "containers.h"
#include "math_leaves.h"
#include "nan_check.h"
#include "scene_nodes.h"
#include "trig.h"
#include "walk_clips.h"
#include "walk_control.h"
#include "walk_prepare.h"
#include "world_rates.h"
#include "world_rates_math.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */
namespace {

enum : uint32_t {                                                /* the controller */
    kBody = 0x08, kLean = 0x10, kLeanBlend = 0x18, kPlace = 0x40, kGoing = 0x50, kNode = 0x74, kSettingsNew = 0x780, kSettings = 0x784,
    kTopPush = 0x490, kFreeWay = 0x700,                          /* the job's: the most it changes the velocity a second; the velocity he would like */
    kState = 0x78C, kStateEnds = 0x794, kIdleAction = 0x79C, kWalkAction = 0x7A0, kStartAction = 0x7A8, kLeanAction = 0x7AC, kLeanMost = 0x7B0,
    kPath = 0x7C4, kAsideFor = 0x7C8, kAsideMode = 0x7CC, kAsideTo = 0x7E0, kWish = 0x750, kFacing = 0x760, kNear = 0x768,
};
const Addr kLeanTuning = 0x00743CB0, kRates = 0x00747B30;       /* +0x50 the walk's {rise, fall, slope}, +0x60 the start's */
const float kFar = 3.40282347e+38f;

struct Counts { uint64_t calls, off, still, moving, states, matrices, distances, toGame; } s_n;

void gameFunction(ppu_context* c, uint32_t code, Addr self, uint32_t returnAddress)
{
    c->gpr[3] = self;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}
void setState(ppu_context* c, Addr a, int32_t state)
{
    s_n.states++;
    if (groupOn(kS4aPrepareGroup)) { setWalkState(c, a, state); return; }
    c->gpr[4] = (uint64_t)(int64_t)state;
    gameFunction(c, 0x001DB1CC, a, 0x001DD3CC);
}
PC_INLINE int32_t stateOf(Addr a) { return (int32_t)load32(a + kState); }
PC_INLINE bool playing(Addr action) { return load8(action + 0x5A) != 1; }                         /* 0x1DF88 */
PC_INLINE uint32_t clipKind(Addr action) { return load32(load32(action + 0x14) + 0x10); }
int32_t kindOf(ppu_context* c, Addr object, uint32_t returnAddress)
{
    c->gpr[3] = object;
    call(c, method(object, kGetType), returnAddress);
    return (int32_t)load32((Addr)c->gpr[3] + 4);
}
/* 0x1BDB68 and the entity's own switch */
bool shown(Addr n)
{
    if (load8(n + 0x375)) return false;
    for (Addr p = n; p; p = load32(p + 0x1C)) if (load8(p + 0x58)) return false;
    return true;
}
PC_INLINE float flatLength(Vec v)                                /* 0 below the smallest normal square */
{
    const Vec f = _mm_blend_ps(v, zero(), 4 | 8);
    return first(safeLength3(f));
}
PC_INLINE bool finite(Vec v) { return (_mm_movemask_ps(_mm_cmpeq_ps(sub(v, v), zero())) & 7) == 7; }

}   /* namespace */
Vec ownVelocity(ppu_context* c, Node n)
{
    const Vec v = nodeVelocity(c, n);
    const Addr ground = load32(n.at + 0x3C0);
    if (!ground) return v;
    const int32_t joint = (int32_t)load32(load32(load32(n.at + 0x3C4)) + 0x48) >> 22;
    return sub(v, transform(nodeMotionAt(c, Node{ground}, joint), loadVec(n.at + 0x3D0)));
}
namespace {
/* the path's last point */
Vec pathEnd(ppu_context* c, Addr path)
{
    const Addr points = path + 0x30;
    return nodePointToWorld(c, Node{load32(path + 0x1C)}, loadVec(points + 16 * load32(points)));
}
/* 0x1DC910: the seconds it needs to stop, or to its goal */
float secondsLeft(ppu_context* c, Addr a, Node n)
{
    s_n.distances++;
    if (!shown(n.at)) return kFar;
    const Addr path = load32(a + kPath);
    Vec goal;
    if (load32(a + kAsideMode) == 2) goal = loadVec(a + kAsideTo);
    else if (path && load8(path + 0x18)) return kFar;
    else if (path && load32(path + 0x30)) goal = pathEnd(c, path);
    else return flatLength(ownVelocity(c, n)) / loadFloat(a + 0x490);
    const float way = flatLength(sub(nodePlace(n), goal));
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss((way + way) / loadFloat(a + 0x494))));
}

/* the first half of 0x1DCBCC: which state follows from the wish. wanted: how long the wish is after a PS3 frame (world_rates.h, walk) */
void chooseState(ppu_context* c, Addr a, Node n, Vec wish, float wanted, float push)
{
    float least = loadFloat(load32(a + kSettings) + 0x24);
    if (stateOf(a) == 2) least *= 0.5f;
    bool moving = flatLength(wish) > least;
    if (!moving && wanted > least) {
        world_rate_walk_met(least, push);
        moving = world_rate_on(kWorldWalk);
    }
    float left = -1.0f;                                          /* worked out once, when asked */
    const auto timeLeft = [&] { if (left < 0.0f) left = secondsLeft(c, a, n); return left; };
    for (int rounds = 0; rounds < 10; rounds++) {
        const int32_t state = stateOf(a);
        const Addr settings = load32(a + kSettings);
        switch (state) {
        case -1: setState(c, a, flatLength(ownVelocity(c, n)) > least ? 2 : 0); break;
        case 0: {
            if (moving) { setState(c, a, 1); break; }
            const Addr action = load32(a + kIdleAction);
            if (action && clipKind(action) == load32(settings)) return;
            bool keep = false;
            if (action && kindOf(c, action, 0x001DCED0) == 0x10A) {              /* an action that ends by itself */
                c->gpr[4] = 2;
                gameFunction(c, 0x00021BDC, action, 0x001DD48C);
                if (!(c->gpr[3] & 0xFF)) { c->gpr[4] = 2; gameFunction(c, 0x000288B8, action, 0x001DD4B0); }
                keep = load32(a + kIdleAction) != 0;
            }
            if (!keep) { setState(c, a, -1); setState(c, a, 0); }
            break;
        }
        case 1: {
            if (!moving) { setState(c, a, 0); break; }
            const Addr action = load32(a + kStartAction);
            bool ended = !action;
            if (action) { gameFunction(c, 0x000219E4, action, 0x001DCF28); ended = (c->gpr[3] & 0xFF) != 0; }
            if (ended) setState(c, a, 2);
            break;
        }
        case 2: {
            if (!moving) { setState(c, a, 0); break; }
            if (load8(settings + 0x92) && timeLeft() < 0.5f) { setState(c, a, 3); break; }
            if ((int32_t)load32(kFrameClock + 4) >= (int32_t)load32(a + kStateEnds)) { setState(c, a, 4); break; }
            const Addr action = load32(a + kWalkAction);
            if (action && clipKind(action) == load32(settings + 8)) return;
            setState(c, a, -1);
            setState(c, a, 2);
            break;
        }
        case 3:
            if (!moving) { setState(c, a, 0); break; }
            if (load8(settings + 0x92) && !(timeLeft() > 0.75f)) return;
            setState(c, a, 2);
            break;
        case 4: {
            const Addr action = load32(a + kWalkAction);
            if (!action || !playing(action)) setState(c, a, 2);
            break;
        }
        default: return;
        }
        if (stateOf(a) == state) return;
    }
}

/* the second half: the clips. toOwn: the inverse of the character's rotation */
void moveClips(ppu_context* c, Addr a, Node n, Vec wish)
{
    const int32_t state = stateOf(a);
    const bool walks = state == 2 || state == 3, starts = state == 0 || state == 1;
    Addr action = load32(a + (starts ? kStartAction : kWalkAction));
    if (!(walks || starts || state == 4) || (!action && !(walks && load32(a + kLeanAction)))) return;
    s_n.matrices++;
    const Vec own = rotate(inverseAxes(nodeRotation(c, n)), w0(wish));
    if (!finite(own)) return;
    const float most = loadFloat(a + kLeanMost);
    const auto direction = [&](float least) {
        const Vec l2 = dot3(own, own);
        return first(l2) > least ? mul(mul(own, inverseSqrt(l2)), splat(most)) : zero();
    };
    if (starts) { leanClips(c, action, loadVec(kRates + 0x60), direction(1e-30f), 1.0f); return; }

    const Addr settings = load32(a + kSettings);
    const float quick = loadFloat(settings + 0x34);
    const Vec rates = mul(loadVec(kRates + 0x50), _mm_setr_ps(quick, quick, 1.0f, quick));
    if (walks && action) {
        const float rate = loadFloat(settings + 0x30), playRate = rate - 1.0f >= 0.0f ? rate : 1.0f;
        if (loadFloat(action + 0x90) != playRate) {
            c->fpr[1] = playRate;
            gameFunction(c, 0x00020100, action, 0x001DD08C);
            action = load32(a + kWalkAction);
        }
    }
    if (action) walkClips(c, action, rates, own, loadFloat(action + 0x190));
    if (walks)
        if (const Addr lean = load32(a + kLeanAction)) leanClips(c, lean, _mm_setr_ps(most * 4.0f, 0.0f, 0.5f, 0.5f), direction(1e-30f), 1.0f);
}

}   /* namespace */
/* 0x1DAB2C: slot 1 of what the body should do: how (2 a direction, -1 nothing) and where to */
void setFacing(ppu_context* c, Addr body, int32_t how, Vec to)
{
    const Addr slot = body + 0x880 + 48;
    store32(slot, (uint32_t)how);
    setHandle(c, slot + 4, 0);                                   /* a thing it looked at: let go of it */
    storeVec(slot + 0x10, to);
}
namespace {
void face(ppu_context* c, Addr a)
{
    const Addr settings = load32(a + kSettings), path = load32(a + kPath);
    const float within = loadFloat(settings + 0x6C);
    bool turns = load8(settings + 0x93) != 0;
    if (within > 0.0f && path && !load8(path + 0x18) && load32(path + 0x14) != 0xFFFFFFFFu) {
        const Vec place = loadVec(a + kPlace);
        if (flatLength(sub(pathEnd(c, path), place)) < within) {          /* near the goal: turned as the goal wants it */
            const Vec to = sub(nodePointToWorld(c, Node{load32(settings + 0x74)}, loadVec(settings + 0x80)), place);
            const float angle = atan2_scalar(first(lane<1>(to)), first(to));
            if (__builtin_isfinite(angle)) storeFloat(a + kFacing, angle);
            turns = true;
        }
    }
    if (!turns) { setFacing(c, load32(a + kBody), -1, zero()); return; }
    float sine, cosine;
    sin_cos_scalar(loadFloat(a + kFacing), &sine, &cosine);
    setFacing(c, load32(a + kBody), 2, _mm_setr_ps(cosine, sine, 0.0f, 0.0f));
}

/* 0x1DAD34: others that stand in its way are asked to step aside */
void askAside(ppu_context* c, Addr a)
{
    const uint32_t mode = load32(a + kAsideMode);
    if (loadFloat(a + 0x740) > 0.6f || (mode != 0 && mode != 2)) return;
    for (int32_t i = 0; i < (int32_t)load32(a + kNear); i++) {
        const Addr other = load32(a + kNear + 4 + 4 * (uint32_t)i) + 0x1520;
        const int32_t rank = (int32_t)load32(other + kAsideFor), own = (int32_t)load32(a + kAsideFor);
        if ((rank != -1 && own >= rank) || !load8(load32(other + kSettings) + 0x90)) continue;
        if (groupOn(kS4aPrepareGroup)) { setAside(c, other, own, 1, load32(a + 0x7D4)); continue; }
        c->gpr[4] = (uint64_t)(int64_t)own;
        c->gpr[5] = 1;
        c->gpr[6] = load32(a + 0x7D4);
        gameFunction(c, 0x001DABF0, other, 0x001DADF4);
    }
}

Curve curveAt(Addr p) { return Curve{loadFloat(p), loadFloat(p + 4), loadFloat(p + 8), loadFloat(p + 16), loadFloat(p + 20)}; }

void lean(ppu_context* c, Addr a)
{
    const Addr self = a + kLean, blend = load32(a + kLeanBlend);
    if (!blend || load32(a + 0x470) == 0xFFFFFFFFu) return;
    const LeanTuning k = {curveAt(kLeanTuning), curveAt(kLeanTuning + 0x20), curveAt(kLeanTuning + 0x50), curveAt(kLeanTuning + 0x70)};
    const float step = loadFloat(kFrameClock + 8);
    float pace;
    const Vec target = leanFor(k, loadVec(a + kGoing), loadVec(a + kWish), loadFloat(a + 0x48C), loadFloat(a + 0x490), step, &pace);
    Lean l = {loadVec(self + 0x10), loadVec(self + 0x20)};
    worldrate::SpringStep s;
    if (worldrate::springStep(at(k.pull, pace), at(k.brake, pace), step, world_rate_lean(), &s)) leanStepAs(s, &l, target);
    else leanStep(k, &l, target, pace, step);
    if (!finite(l.place) || !finite(l.speed)) l = Lean{zero(), zero()};
    storeVec(self + 0x10, l.place);
    storeVec(self + 0x20, l.speed);
    const Mat4 world = orthonormalize(loadMat4(load32(self + 4) + 0xB0));
    const Vec own = _mm_movelh_ps(_mm_unpacklo_ps(dot3(world.x, l.place), dot3(world.y, l.place)), _mm_unpacklo_ps(dot3(world.z, l.place), zero()));
    leanClips(c, blend, loadVec(kLeanTuning + 0x40), own, loadFloat(blend + 0x190));
}

/* 0x1DF7FC: does the body move by itself (its own state, not this controller's) */
void setMoves(ppu_context* c, Addr body)
{
    const uint32_t state = load32(body + kState), forced = load32(body + 0x8E0);
    const uint8_t moves = state - 2u <= 2u || forced == 1 || (forced != 0 && state == 0xFFFFFFFFu);
    const Addr flag = body + 0x810;
    if (load8(flag) == moves) return;
    store8(flag, moves);
    if (load32(flag + 4) - 1u > 1u) return;
    if (groupOn(kS4aPrepareGroup)) { setBodyMode(c, body + 0x800, 0); return; }
    c->gpr[4] = 0;
    gameFunction(c, 0x001DE860, body + 0x800, 0x001DF7F0);
}

}   /* namespace */

bool finishWalk(ppu_context* c, Addr a)
{
    const Node n = Node{load32(a + kNode)};
    const Addr walk = load32(a + kWalkAction);
    if (load32(a + 0x778) || (walk && kindOf(c, walk, 0x001DD0C0) == 0x10C)) { s_n.toGame++; return false; }     /* (neither ever seen) */
    s_n.calls++;
    store32(a + 0x70, load32(a + 0x718));
    storeVec(a + 0x60, loadVec(a + 0x6F0));
    if (!load32(a + 0x788) || !shown(n.at)) {
        s_n.off++;
        setState(c, a, -1);
        setMoves(c, load32(a + kBody));
        return true;
    }
    if (stateOf(a) == 2 && (int32_t)load32(kFrameClock + 4) >= (int32_t)load32(a + kStateEnds)) setState(c, a, 4);
    if (stateOf(a) == 2 || stateOf(a) == 4) {
        const Addr action = load32(a + kWalkAction);
        if (!action || !playing(action)) setState(c, a, 2);
    }
    askAside(c, a);
    const Vec wish = loadVec(a + kWish);
    const float push = loadFloat(a + kTopPush);                  /* (the job's: new settings bring another) */
    const float wanted = worldrate::wishAfterPs3Frame({loadFloat(a + kGoing), loadFloat(a + kGoing + 4)}, {loadFloat(a + kWish), loadFloat(a + kWish + 4)},
                                                      {loadFloat(a + kFreeWay), loadFloat(a + kFreeWay + 4)}, push, loadFloat(kFrameClock + 8));
    if (load8(a + kSettingsNew) && shown(n.at)) {
        if (groupOn(kS4aPrepareGroup)) loadSettings(c, a);
        else gameFunction(c, 0x001D9F90, a, 0x001DC9A8);
    }
    chooseState(c, a, n, wish, wanted, push);
    moveClips(c, a, n, wish);
    const int32_t state = stateOf(a);
    if (state == 0 || state == 1) { storeVec(a + kWish, zero()); s_n.still++; }
    else if (state == 2 || state == 3) { face(c, a); s_n.moving++; }
    lean(c, a);
    setMoves(c, load32(a + kBody));
    return true;
}

void s4a_walk_report()
{
    if (s_n.calls)
        fprintf(stderr, "[s4a] walk control (PS3_PC_WALKCONTROL): %llu characters: %llu stand, %llu walk, %llu switched off; %llu state changes, %llu matrices, %llu times left, %llu by the game\n",
                (unsigned long long)s_n.calls, (unsigned long long)s_n.still, (unsigned long long)s_n.moving, (unsigned long long)s_n.off, (unsigned long long)s_n.states,
                (unsigned long long)s_n.matrices, (unsigned long long)s_n.distances, (unsigned long long)s_n.toGame);
}

}   /* namespace game */
