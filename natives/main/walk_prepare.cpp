/* Row 87 PS3_PC_WALKPREPARE: what the walkers' job reads of a character, and the changes of its walk state.
 *
 * prepareWalk (0x1DBFA0 with 0x1DAE50, 0x269774, 0x27BB14, 0xD193C, 0x2836D8), for every character that is due (locomotion.cpp):
 *   new settings, the path's end, where it is and how it moves over its ground, the path it follows, the way it faces, the layer of the
 *   nav object it stands on, and flags. Left out against the PS3: the character's thing on its second list (0x269774 asks for it, nobody
 *   reads it), the search for a layer in an object that has only one, everything of the settings and of the path while they are the same.
 * loadSettings (0x1D9F90): the settings' speeds and, for each row of the walk's clips, their steps. Only when they are marked new.
 * setWalkState (0x1DB1CC): frees the actions the new state has no use for and starts its own.
 * They write the controller's fields the job and the rest of the game read, so those stay in the game's memory.
 * The game's own still: the smoothed path (0x266E5C: row 84 keeps it), the place on it (0x266DB8), ending a path (0x27902C, ~1 a frame), the
 * cover curve (0x1DE860 when one is made or dropped, ~0), and the actions themselves (0x324268, 0x323C14, 0x20368, 0x26938, 0x49990, ...).
 * NaN: every quotient's divisor is tested; a place that is not finite leaves the last one, a velocity that is not is none. */
#include <math.h>
#include <stdio.h>

#include "characters_s4a.h"
#include "containers.h"
#include "game_functions.h"
#include "math_leaves.h"
#include "nan_check.h"
#include "scene_nodes.h"
#include "trig.h"
#include "walk_clips.h"
#include "walk_control.h"
#include "walk_prepare.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */
namespace {

enum : uint32_t {                                                /* the controller */
    kNumber = 0x04, kBody = 0x08, kLean = 0x10, kPlace = 0x40, kGoing = 0x50, kNode = 0x74, kNavObject = 0x78, kHeading = 0x7C,
    kSmoothPath = 0xA0, kPathNumber = 0x470, kPathSpace = 0x474, kFlags = 0x480, kReach = 0x484, kLayer = 0x488, kTopSpeed = 0x48C, kTopPush = 0x490,
    kBraking = 0x494, kRows = 0x4A8, kRow = 0x4AC, kGoalPush = 0x6F0, kFreeWay = 0x700, kOnPath = 0x710, kLeft = 0x73C, kPatience = 0x740,
    kSettingsNew = 0x780, kPathOld = 0x781, kSettings = 0x784, kState = 0x78C, kStateSince = 0x790, kStateEnds = 0x794,
    kClips = 0x798, kIdleAction = 0x79C, kWalkAction = 0x7A0, kExtraAction = 0x7A4, kStartAction = 0x7A8, kLeanAction = 0x7AC, kLeanMost = 0x7B0,
    kClipsOf = 0x7B4, kClipSpeed = 0x7B8, kPath = 0x7C4, kAsideFor = 0x7C8, kAsideMode = 0x7CC, kAsideSince = 0x7D0, kAsideThing = 0x7D4, kAsideTo = 0x7E0,
};
enum { kMostRows = 3 };                                          /* the controller has room for no more */
const uint32_t kNone = 0xFFFFFFFFu;
const Addr kNavWorldAt = 0x009A61D4, kNavTable = 0x00A3C8F0 + 0x4C, kRandom = 0x00B76350, kTuning = 0x00747B30;
const float kFar = 3.40282347e+38f;

struct Counts { uint64_t prepared, settings, paths, places, ended, layers, oneLayer, states, actions, aside, curves; } s_n;

PC_INLINE void gameFunction(ppu_context* c, uint32_t code, Addr self, uint32_t returnAddress)
{
    c->gpr[3] = self;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}
PC_INLINE void giveVec(ppu_context* c, int reg, Vec v) { _mm_storeu_si128((__m128i*)&c->vr[reg], swapWords(_mm_castps_si128(v))); }
PC_INLINE bool finite(Vec v) { return (_mm_movemask_ps(_mm_cmpeq_ps(sub(v, v), zero())) & 7) == 7; }
PC_INLINE uint32_t now() { return load32(kFrameClock + 4); }

/* the group of clips a character's definition names (0: none) */
PC_INLINE Addr clipOwner(Addr entity)
{
    const Addr d = load32(load32(entity + 0x14) + 0x24);
    return d ? load32(d) : 0;
}

void endPath(ppu_context* c, Addr path)
{
    s_n.ended++;
    c->gpr[4] = path;
    gameFunction(c, 0x0027902C, load32(kNavWorldAt), 0x001DC270);
}

/* 0x1DAE50: the smoothed path is made again for another path or new settings; then where on it the character is */
void followPath(ppu_context* c, Addr a, Vec place)
{
    const Addr path = load32(a + kPath);
    if (!path) return;
    const uint32_t number = load32(path + 0x14);
    if (number == kNone) return;
    const bool another = number != load32(a + kPathNumber);
    if (!another && !load8(a + kPathOld)) return;
    s_n.paths++;
    store32(a + kPathNumber, number);
    storeFloat(a + kPatience, 1.0f);
    store8(a + kPathOld, 0);
    storeFloat(a + kLeft, 1.0f);
    if (!load32(a + kAsideMode)) setAside(c, a, -1, -1, 0);
    const Addr settings = load32(a + kSettings);
    const Vec speed = splat(loadFloat(a + kTopSpeed));
    giveVec(c, 2, splat(loadFloat(settings + 0x64)));
    giveVec(c, 3, speed);
    giveVec(c, 4, splat(loadFloat(a + kBraking)));
    giveVec(c, 5, !load8(path + 0x18) && load8(settings + 0x92) ? zero() : speed);             /* the speed at its end */
    c->gpr[4] = load32(path + 0x30);
    c->gpr[5] = path + 0x40;
    gameFunction(c, 0x00266E5C, a + kSmoothPath, 0x001DAF60);
    const Addr space = load32(path + 0x1C);
    store32(a + kPathSpace, space ? space + 0xB0 : 0);
    if (another) { store32(a + kOnPath, 1); store32(a + kOnPath + 4, 0); return; }
    s_n.places++;
    giveVec(c, 2, place);
    c->gpr[3] = 0;
    c->gpr[4] = space;
    node_change_space(c);                                        /* v2: the place in the space the path is kept in */
    c->gpr[7] = a + kOnPath;
    gameFunction(c, 0x00266DB8, a + kSmoothPath, 0x001DB0A0);
}

/* 0x269774's first question: the number of the nav object it stands on (-1 none) */
uint32_t navObjectOf(ppu_context* c, Addr entity)
{
    const Addr self = entity + 0x520;
    const Method m = method(self, 4);
    if (__builtin_expect(m.code == 0x00670C24, 1)) return load32(self + 0x34);
    c->gpr[3] = self;
    call(c, m, 0x00269808);
    return (uint32_t)c->gpr[3];
}
/* 0x27BB14: the nav object with that number that people of this kind (0..3) may walk on, or 0 */
Addr navObject(uint32_t number, uint32_t kind)
{
    if (number >= load32(kNavTable + 4)) return 0;
    const Addr item = load32(load32(kNavTable) + 4 * number);
    if (!item) return 0;                                         /* (the PS3 reads address 0x78 there) */
    const uint32_t mask = kind <= 3 ? 1u << kind : 0;
    if (load32(item + 0x78) & mask) return item + 0x40;
    if (load32(item + 0x7C + 0x38) & mask) return item + 0x7C;
    return 0;
}
int32_t layerOf(ppu_context* c, Addr object, Vec place)
{
    if (load32(object + 4) == 1) { s_n.oneLayer++; return -1; }
    s_n.layers++;
    giveVec(c, 2, place);
    c->gpr[3] = object;
    if (groupOn(kS4aGroundGroup)) ground_query_layer(c);
    else gameFunction(c, 0x00288EA8, object, 0x001DC164);
    return (int32_t)c->gpr[3];
}

/* a new action of the character in the controller's slot (0x324268 makes it) */
Addr startAction(ppu_context* c, Addr slot, Addr entity, uint32_t kind, uint32_t clip)
{
    s_n.actions++;
    c->gpr[4] = kind;
    c->gpr[5] = clip;
    c->gpr[6] = clipOwner(entity);
    gameFunction(c, 0x00324268, entity, 0x001DB480);
    setHandle(c, slot, (Addr)c->gpr[3]);
    return load32(slot);
}
/* 0x269D4: the action ends the way it was made to: at once, or into another clip */
void endAction(ppu_context* c, Addr action)
{
    const uint32_t into = load32(load32(action + 0x14) + 0x88);
    if (into == kNone) { gameFunction(c, 0x00020368, action, 0x001DB518); return; }
    c->gpr[4] = (uint64_t)(int64_t)(int32_t)into;
    gameFunction(c, 0x00026938, action, 0x001DB518);
}
/* the share of the lean it may use at its speed, by a tuned line {x0, x1, y0, y1} */
void setLeanMost(ppu_context* c, Addr a, Addr line)
{
    loadSettings(c, a);
    storeFloat(a + kLeanMost, between(loadFloat(a + kTopSpeed), loadFloat(line), loadFloat(line + 4), loadFloat(line + 8), loadFloat(line + 12)));
}
/* when a walk ends by itself: each second with the chance the settings give (0 never), as the PS3 draws it */
uint32_t walkEnds(ppu_context* c, float chance)
{
    if (!(chance > 0.0f)) return 0x7FFFFFFF;                     /* (NaN: never) */
    if (chance > 0.9999f) return now() + 1440;
    gameFunction(c, 0x004F2BC4, kRandom, 0x001DB968);
    const float drawn = (float)((uint32_t)c->gpr[3] % 1000u + 1u) * 0.001f, stays = 1.0f - chance;
    if (!(stays < 1.0f)) return 0x7FFFFFFF;                      /* (a chance too small to count: the PS3 divides by 0) */
    const float ticks = log2f(drawn) / log2f(stays) * 1440.0f + 0.5f;
    return ticks < 1e9f ? now() + (uint32_t)(ticks > 0.0f ? ticks : 0.0f) : 0x7FFFFFFF;
}

}   /* namespace */

/* 0x1D9F90 */
void loadSettings(ppu_context* c, Addr a)
{
    if (!load8(a + kSettingsNew)) return;
    s_n.settings++;
    store8(a + kSettingsNew, 0);
    const Addr entity = load32(a + kNode);
    Addr s = load32(a + kSettings);
    const uint32_t walk = load32(s + 8);
    if (load32(a + kClipsOf) != walk) {                          /* 0x1D9EB4: another walk: its clips and their fastest */
        storeFloat(a + kClipSpeed, 0.0f);
        store32(a + kClipsOf, walk);
        if (walk != kNone) {
            c->gpr[4] = 0x35A;
            c->gpr[5] = walk;
            c->gpr[6] = clipOwner(entity);
            c->gpr[7] = 1;
            gameFunction(c, 0x00323C14, entity, 0x001D9F3C);
            const Addr clips = (Addr)c->gpr[3];
            store32(a + kClips, clips);
            if (clips) {
                c->gpr[4] = entity;
                c->fpr[1] = 1.0;
                gameFunction(c, 0x00021818, clips, 0x001D9F60);
                const float fastest = first(argVec(c, 2));
                storeFloat(a + kClipSpeed, __builtin_isfinite(fastest) ? fastest : 0.0f);
            }
        }
        s = load32(a + kSettings);
    }
    const float pace = loadFloat(s + 0x30), wanted = loadFloat(s + 0x28), clip = loadFloat(a + kClipSpeed) * pace;
    storeFloat(a + 0x80, loadFloat(s + 0x68));
    storeFloat(a + 0x498, loadFloat(s + 0x54));
    storeFloat(a + 0x49C, loadFloat(s + 0x58));
    storeFloat(a + 0x4A0, loadFloat(s + 0x5C));
    storeFloat(a + 0x4A4, loadFloat(s + 0x60));
    storeFloat(a + kTopSpeed, wanted >= clip ? clip : wanted);
    storeFloat(a + kTopPush, loadFloat(s + 0x2C));
    storeFloat(a + kBraking, loadFloat(s + 0x2C) * 0.75f);
    const bool held = (load32(entity + 0x11C) & 0x80000000u) != 0;
    store8(a + 0x9C, held ? 0 : load8(s + 0x91));
    if (held) store8(a + 0x9D, 0);
    store8(a + kPathOld, 1);
    const Addr clips = load32(a + kClips);
    if (!clips) { store32(a + kRows, 0); return; }
    /* per row of clips: the box of their steps (from 0), then {velocity x y, seconds, clip} of each of the 11 directions */
    int32_t rows = (int32_t)load32(clips + 0x80);
    if (rows > kMostRows) rows = kMostRows;
    store32(a + kRows, (uint32_t)rows);
    if (rows <= 0) return;
    const Vec stretch = mul(entityScale(clips, entity), splat(pace));
    const Addr names = load32(clips + 0x7C), bank = load32(load32(clips + 0x34)), records = bank ? load32(load32(bank) + 0x40) : 0;
    const bool moves = pace > 1e-6f;                             /* (the PS3 divides by 0) */
    for (int r = 0; r < rows; r++) {
        const Addr out = a + kRow + 0xC0u * (uint32_t)r;
        Vec least = zero(), most = zero();
        for (uint32_t k = 0; k < kDirections; k++) {
            const Addr at = out + 0x10 + 16 * k;
            const uint32_t name = load32(names + 80u * (uint32_t)r + 0x24 + 4 * k);
            uint32_t step[4] = {0, 0, 0, name};                  /* (only 4-byte aligned there) */
            if ((int32_t)name >= 0 && records) {
                const Addr record = records + 48 * name;
                const Vec v = mul(loadVec(record + 0x10), stretch);
                least = _mm_min_ps(v, least);
                most = _mm_max_ps(v, most);
                float going[4];
                _mm_storeu_ps(going, v);
                going[2] = moves ? loadFloat(record + 4) / pace : 0.0f;
                memcpy(step, going, 12);
            }
            storeWords(at, step, 4);
        }
        float box[4];
        _mm_storeu_ps(box, _mm_movelh_ps(least, most));
        for (uint32_t k = 0; k < 4; k++) storeFloat(out + 4 * k, box[k]);
    }
    nanFloats(kS4aPrepareGroup, "loadSettings", "speeds", a + kTopSpeed, 3);
}

/* 0x1DABF0: who it steps aside for (rank, mode -1 nobody, 0 its path, 1 asked to, 2 to a place) */
void setAside(ppu_context* c, Addr a, int32_t rank, int32_t mode, Addr thing)
{
    if ((int32_t)load32(a + kAsideFor) == rank && (int32_t)load32(a + kAsideMode) == mode && load32(a + kAsideThing) == thing) return;
    s_n.aside++;
    store32(a + kAsideFor, (uint32_t)rank);
    store32(a + kAsideMode, (uint32_t)mode);
    store32(a + kAsideSince, now());
    setHandle(c, a + kAsideThing, thing);
    if ((uint32_t)mode <= 2 && load32(a + 0x720)) { store32(a + 0x720, 0); store32(a + 0x724, now()); }
    if (mode == -1 || mode == 1 || mode == 2) storeFloat(a + kPatience, 1.0f);
}

/* 0x1DE860: mode 1 follows a cover's curve; without a curve there is only the mode to note */
void setBodyMode(ppu_context* c, Addr p, int32_t mode)
{
    const int32_t was = (int32_t)load32(p + 0x14);
    if (was == mode) return;
    if (mode == 1 || (was == 1 && load32(p + 0xC))) {
        s_n.curves++;
        c->gpr[4] = (uint64_t)(int64_t)mode;
        gameFunction(c, 0x001DE860, p, 0x001DF7F0);
        return;
    }
    store32(p + 0x14, (uint32_t)mode);
    store32(p + 0x18, now());
}

/* 0x1DB1CC: -1 none, 0 stands, 1 starts, 2 walks, 3 stops, 4 a start of its own. Freeing or making an action may run the game's code on
 * this controller, so its fields are read again after each, as the PS3 does. */
void setWalkState(ppu_context* c, Addr a, int32_t state)
{
    if ((int32_t)load32(a + kState) == state) return;
    s_n.states++;
    const Addr entity = load32(a + kNode);
    const auto stateNow = [&] { return (int32_t)load32(a + kState); };
    const auto free = [&](uint32_t slot, uint32_t returnAddress) { if (const Addr action = load32(a + slot)) gameFunction(c, 0x00020368, action, returnAddress); };
    const auto lineOf = [&](Addr line) { setLeanMost(c, a, line); };
    const auto walks = [](int32_t s) { return s >= 2 && s <= 4; };
    if (state != 0 && state != 1) free(kIdleAction, 0x001DB418);
    if (state != 2 && state != 3) free(kWalkAction, 0x001DB408);
    if (state != 1 && state != 2) free(kStartAction, 0x001DB3F8);
    if (state != 0 && state != 3) free(kLeanAction, 0x001DB3B4);
    if (stateNow() == -1) { c->gpr[4] = entity; c->gpr[5] = 0; gameFunction(c, 0x00049990, a + kLean, 0x001DB3D8); }
    else if (stateNow() != 4 && state == 4) free(kExtraAction, 0x001DB440);
    if (walks(stateNow()) && !walks(state)) setFacing(c, load32(a + kBody), -1, zero());
    const int32_t before = stateNow();
    store32(a + kState, (uint32_t)state);
    store32(a + kStateSince, now());
    const auto settings = [&](uint32_t at) { return load32(load32(a + kSettings) + at); };
    switch (state) {
    case -1:                                                     /* 0x493C8: the lean lets go of its clips */
        if (const Addr blend = load32(a + kLean + 8)) gameFunction(c, 0x00020368, blend, 0x000493F0);
        store32(a + kLean + 4, 0);
        return;
    case 0: case 1:
        if (!load32(a + kIdleAction)) {
            const Addr action = startAction(c, a + kIdleAction, entity, 0x356, settings(0));
            if (action) {
                gameFunction(c, method(action, kGetType).code, action, 0x001DB7C8);
                const Addr made = load32(a + kIdleAction);
                if (load32((Addr)c->gpr[3] + 4) == 0x10A && made) {
                    c->gpr[4] = before == 2 || before == 4;      /* it comes from walking */
                    gameFunction(c, 0x000288B8, made, 0x001DB814);
                }
            }
        }
        if (stateNow() == 1) {
            if (!load32(a + kStartAction) && settings(4) != kNone) startAction(c, a + kStartAction, entity, 0x35C, settings(4));
            lineOf(kTuning + 0x28);
        }
        if (const Addr action = load32(a + kLeanAction)) endAction(c, action);
        break;
    case 2: case 3: {
        if (!load32(a + kWalkAction)) startAction(c, a + kWalkAction, entity, 0x35A, settings(8));
        store32(a + kStateEnds, stateNow() == 2 ? walkEnds(c, loadFloat(load32(a + kSettings) + 0x1C)) : 0x7FFFFFFF);
        if (const Addr action = load32(a + kStartAction)) endAction(c, action);
        if (stateNow() != 3) break;
        Addr action = load32(a + kLeanAction);
        if (!action && settings(0xC) != kNone) action = startAction(c, a + kLeanAction, entity, 0x35D, settings(0xC));
        const int32_t playing = action ? (int32_t)load32(action + 0x74) : -1;
        if (const Addr clip = playing >= 0 ? load32(load32(action + 0x60) + 4 * (uint32_t)playing) : 0) {              /* it starts at twice the clips' length */
            const Addr shares = load32(clip + 0x1C) + 0x98;
            c->gpr[4] = load32(shares + 4);
            c->gpr[5] = load32(shares);
            gameFunction(c, 0x0001DDAC, load32(clip + 0x14), 0x001DB590);
            const float length = (float)c->fpr[1] * 2.0f;
            c->fpr[1] = __builtin_isfinite(length) ? length : 0.0f;
            gameFunction(c, 0x0002016C, clip, 0x001DB5A0);
        }
        lineOf(kTuning + 0x38);
        break;
    }
    case 4:
        startAction(c, a + kWalkAction, entity, 0x35A, settings(0x10));
        return;
    }
    const int32_t is = stateNow();
    if ((is == 0 || is == 2) && settings(0x18) != kNone && !load32(a + kExtraAction)) startAction(c, a + kExtraAction, entity, 0x356, settings(0x18));
}

/* 0x1DBFA0 */
void prepareWalk(ppu_context* c, Addr a)
{
    s_n.prepared++;
    const Node n = Node{load32(a + kNode)};
    loadSettings(c, a);
    store32(a + 0x47C, load32(a + kNumber));
    const auto onIt = [&](Addr path) { const uint32_t k = load32(path + 0x14); return k != kNone && k == load32(a + kPathNumber); };
    Addr path = load32(a + kPath);
    if (path && load8(path + 0x18) && onIt(path) && (int32_t)load32(a + kOnPath) >= (int32_t)load32(a + kSmoothPath) - 2) {
        endPath(c, path);                                        /* an open path whose last piece it has reached */
        path = load32(a + kPath);
    }
    if (path && onIt(path) && loadFloat(a + kLeft) < 0.35f) endPath(c, path);

    Vec place = nodePlace(n), going = ownVelocity(c, n);
    if (!finite(place)) place = loadVec(a + kPlace);
    if (!finite(going)) going = zero();
    followPath(c, a, place);
    storeVec(a + kPlace, place);
    storeVec(a + kGoing, going);
    const Addr x = n.world();
    const float heading = atan2_scalar(loadFloat(x + 4), loadFloat(x));
    if (__builtin_isfinite(heading)) storeFloat(a + kHeading, heading);

    const uint32_t number = navObjectOf(c, n.at), kind = load32(n.at + 0x7E4);
    store32(a + 0x84, load32(n.at + 0x7DC));
    store32(a + 0x88, load32(n.at + 0x7E0));
    store32(a + 0x8C, kind);
    store32(a + 0x90, load32(n.at + 0x7E8));
    store32(a + kNavObject, number);
    const Addr object = number == kNone ? 0 : navObject(number, kind);
    store32(a + kLayer, object ? (uint32_t)layerOf(c, object, place) : kNone);

    const Addr s = load32(a + kSettings);
    store32(a + 0x94, load32(a + 0x7BC));
    uint32_t flags = load8(s + 0x94) ? 0xE0 : 0x60;
    if (load8(s + 0x90)) flags |= 8;
    if (load8(s + 0x98)) flags |= 0x10;
    if (load8(s + 0x93)) flags |= 0x200;
    const uint32_t mode = load32(a + kAsideMode);
    Vec to = zero(), freely = zero();
    if (mode == 2) { flags |= 2; to = loadVec(a + kAsideTo); }
    else if (load32(a + kPathNumber) == kNone) { flags |= 4; freely = going; }
    else flags |= 1;
    storeVec(a + kGoalPush, to);
    storeVec(a + kFreeWay, freely);
    store32(a + kFlags, flags);
    storeFloat(a + kReach, mode ? kFar : 0.75f);
    nanVecs(kS4aPrepareGroup, "prepareWalk", "place and velocity", a + kPlace, 2);
}

void s4a_prepare_report()
{
    if (s_n.prepared)
        fprintf(stderr, "[s4a] walk prepare (PS3_PC_WALKPREPARE): %llu characters, %llu new settings, %llu paths attached (%llu places on them), %llu paths ended, %llu layers searched (%llu with one), %llu state changes, %llu actions started, %llu aside, %llu curves by the game\n",
                (unsigned long long)s_n.prepared, (unsigned long long)s_n.settings, (unsigned long long)s_n.paths, (unsigned long long)s_n.places, (unsigned long long)s_n.ended,
                (unsigned long long)s_n.layers, (unsigned long long)s_n.oneLayer, (unsigned long long)s_n.states, (unsigned long long)s_n.actions, (unsigned long long)s_n.aside, (unsigned long long)s_n.curves);
    s4a_walk_jobs_report();
}

}   /* namespace game */
