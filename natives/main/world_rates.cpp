/* Broken pieces, people on foot, falls, springs and clouds at any frame rate: world_rates.h says what and why, world_rates_math.h has the
 * arithmetic. Main thread only. */
#include <stdio.h>
#include <stdlib.h>

#include "ps3emu/pc_stats.h"
#include "math3d.h"
#include "world_rates.h"
#include "world_rates_math.h"

namespace game {
namespace {

using namespace worldrate;

const uint32_t kFnPiecesFrame = 0x000621D8, kFnPieceTouched = 0x00063DFC, kFnClouds = 0x0031F83C, kFnVelocityNow = 0x004A8778, kFnCameraSpring = 0x002A657C, kFnFallPace = 0x0019BAB8;
const Addr kClock = 0x00A2C500;                             /* +0 the frame's seconds, +4 the world's ticks, +8 its seconds (an object's own ones in its update), +0x10 its pace */
const Addr kPieces = 0x00A2BF20;                            /* +0 the farthest piece's distance in the last frame, +4 in this one so far, +0x18 how many */
const Addr kSky = 0x00B33860;                               /* +0x30, +0x34 the two sky settings, +0x38 how far from one to the other */
const float kFar = 3.0e38f;

bool s_on, s_left[kWorldRateCount];                         /* s_left: named in PS3_PC_WORLDRATE_OFF, or being checked */
const char* const kNames[kWorldRateCount] = {"debris", "siblings", "walk", "clouds", "fall", "springs", "slowmo"};
bool s_walkChecked;

bool s_log;
struct Met { uint32_t frames, crowded, kept, mostPieces, siblings, walkers, falls, springs, stiff, paces; float least, push, clouds, way[4], paceMost; } s_met;
uint32_t s_told;

PC_INLINE uint32_t now() { return load32(kClock + 4); }
PC_INLINE float ps3Frame() { return worldrate::ps3Frame(loadFloat(kClock), loadFloat(kClock + 0x10)); }     /* in the world's time; 0 = the frame is no shorter */

void tell(uint32_t t)
{
    if (t - s_told < 14400u) return;
    s_told = t;
    fprintf(stderr, "[worldrate] %u frames; pieces: at most %u, %u frames with more than 20, none taken in %u of them; sibling pieces touched after their first frame, within 1/30 s: %u; "
            "walkers who would have stood: %u (least %g cm/s, push %g cm/s2); steps of a fall: %u; spring steps: %u, too stiff %u; frames of a fall's slow motion put right: %u, by %.4f at most; clouds: speed %g, ways %g %g %g %g\n",
            s_met.frames, s_met.mostPieces, s_met.crowded, s_met.kept, s_met.siblings, s_met.walkers, (double)s_met.least, (double)s_met.push,
            s_met.falls, s_met.springs, s_met.stiff, s_met.paces, (double)s_met.paceMost, (double)s_met.clouds, (double)s_met.way[0], (double)s_met.way[1], (double)s_met.way[2], (double)s_met.way[3]);
    s_met = Met{};
}

/* ---- 0x621D8 (no arguments, once a frame): "farthest in the last frame" = "in this one", which begins again at 0 ----
 * A piece's own tick (0x63C24) takes it away when there are more than 20 and it is not nearer than the farthest was. Between two
 * turns 1/30 s apart nothing is that far. */
PerPs3Frame s_pieces;

void piecesFrame(ppu_context* c, ppu_hook_body body)
{
    const uint32_t t = now(), many = load32(kPieces + 0x18);
    const bool due = s_pieces.due(t), crowded = (int32_t)many > 20;
    const bool hold = !due && world_rate_on(kWorldDebris);
    runBody(c, body);
    if (hold) storeFloat(kPieces, kFar);
    if (s_log) {
        s_met.frames++; s_met.crowded += crowded; s_met.kept += crowded && hold;
        if ((int32_t)many > (int32_t)s_met.mostPieces) s_met.mostPieces = many;
        tell(t);
    }
}

/* ---- 0x63DFC (r3 a piece: +0x340 what it broke off, +0x344 the tick of its first turn, -0x3840 = none yet) ----
 * Its contacts changed: those with its siblings and with what it broke off are dropped, but only while "now" is still that tick. */
const uint32_t kNoTick = (uint32_t)-0x3840;

void pieceTouched(ppu_context* c, ppu_hook_body body)
{
    const Addr made = argInt(c, 3) + 0x344;
    const uint32_t t = now(), was = load32(made);
    if (was == kNoTick || was == t || !stillThatFrame(t, was)) { runBody(c, body); return; }
    s_met.siblings++;
    if (!world_rate_on(kWorldSiblings)) { runBody(c, body); return; }
    store32(made, t);
    runBody(c, body);
    if (load32(made) == t) store32(made, was);
}

/* ---- 0x31F83C (r3 the sky: +0x360 four places 0..1, +0x370 and +0x380 their ways a day, x and y) ----
 * places += ways * (dt / 86400) * the setting's speed (+0x184), each fmod 1 */
Drift s_cloud[4];
Addr s_cloudsOf;

void clouds(ppu_context* c, ppu_hook_body body)
{
    const Addr sky = argInt(c, 3), at = sky + 0x360, from = load32(kSky + 0x30), to = load32(kSky + 0x34);
    if (!from || !to) { runBody(c, body); return; }
    float was[4];
    for (int i = 0; i < 4; i++) was[i] = loadFloat(at + 4 * i);
    runBody(c, body);
    const float a = loadFloat(from + 0x184), b = loadFloat(to + 0x184), dt = loadFloat(kClock + 8);
    const float speed = (b - a) * loadFloat(kSky + 0x38) + a;
    const float way[4] = {loadFloat(sky + 0x370), loadFloat(sky + 0x374), loadFloat(sky + 0x380), loadFloat(sky + 0x384)};
    s_met.clouds = speed;
    for (int i = 0; i < 4; i++) s_met.way[i] = way[i];
    if (!world_rate_on(kWorldClouds) || !(dt >= 0.0f && dt < 1.0f)) { s_cloudsOf = 0; return; }
    if (s_cloudsOf != sky) { s_cloudsOf = sky; for (int i = 0; i < 4; i++) s_cloud[i] = Drift{was[i], was[i]}; }
    for (int i = 0; i < 4; i++) {
        const double step = (double)way[i] * speed * dt / 86400.0;
        if (step > -1.0 && step < 1.0 && was[i] > -1.0f && was[i] <= 1.0f) storeFloat(at + 4 * i, s_cloud[i].next(was[i], step));    /* (else the game's own) */
    }
}

/* ---- 0x4A8778 (r3 a body, v2 a velocity in the world): the body's velocity "now", +0x10 ----
 * 0x367810 (everybody's step; 0x366258, the hovering things' own, the same) calls it for a body with no ground under it with the velocity after
 * gravity, then 0x4A7A28 with the same as the "next" one, which moves the body by the mean of both. */
const uint32_t kRetPeopleFall = 0x00367AD0, kRetHoverFall = 0x00366A0C;
const Addr kFallGravity = 0x007CD4F0;                       /* -1500 cm/s2 (its first number) */

void velocityNow(ppu_context* c, ppu_hook_body body)
{
    const uint32_t from = (uint32_t)c->lr;
    if (from == kRetPeopleFall || from == kRetHoverFall) {
        const float gravity = loadFloat(kFallGravity), dt = loadFloat(kClock + 8), ps3 = ps3Frame();
        const Addr b = argInt(c, 3);
        if (fallStep(gravity, dt, ps3) && world_rate_on(kWorldFall)) {
            alignas(16) float v[4];
            _mm_store_ps(v, argVec(c, 2));
            if (isGravityStep(loadFloat(b + 0x18), v[2], gravity, dt)) {     /* (not gravity's: a mode without it, or a moving thing carries him) */
                v[2] = fallNow(v[2], gravity, dt, ps3);
                returnVec(c, _mm_load_ps(v));
                s_met.falls++;
            }
        }
    }
    runBody(c, body);
}

/* ---- 0x2A657C (f1 -brake, f2 pull, f3 seconds, v2 the target, r8 -> place, r9 -> speed): one step of the camera's spring ---- */
void cameraSpring(ppu_context* c, ppu_hook_body body)
{
    SpringStep s;
    const float dt = (float)c->fpr[3], ps3 = ps3Frame();
    if (!world_rate_on(kWorldSprings) || !partOfPs3Frame(dt, ps3)) { runBody(c, body); return; }
    if (!springStep((float)c->fpr[2], (float)-c->fpr[1], dt, ps3, &s)) { s_met.stiff++; runBody(c, body); return; }
    s_met.springs++;
    const Addr place = argInt(c, 8), speed = argInt(c, 9);
    const Vec target = argVec(c, 2), off = sub(loadVec(place), target), v = loadVec(speed);
    storeVec(place, add(target, add(mul(off, splat(s.pp)), mul(v, splat(s.ps)))));
    storeVec(speed, add(mul(off, splat(s.sp)), mul(v, splat(s.ss))));
}

/* ---- 0x19BAB8 (r3 the jump skill): the clock's factor 17 from Cole's speed downwards, once a frame while he is in the air ----
 * The clock has 19 factors at +0x34 and their product, the world's pace, at +0x10 (0x89008 makes it; +0x20 is that of the first 6, which 17 is
 * not of). Whoever wants to hear of a factor's change has a function at +0x80; nobody asked for 17: if so, it stays the game's. */
const uint32_t kFactors = 19, kFallFactor = 17;
PaceOfPs3 s_pace;

void fallPace(ppu_context* c, ppu_hook_body body)
{
    const Addr factor = kClock + 0x34 + 4 * kFallFactor;
    const float before = loadFloat(factor);
    runBody(c, body);
    if (!world_rate_on(kWorldSlowmo)) { s_pace.begun = false; return; }
    const float set = loadFloat(factor), to = s_pace.next(set, before, loadFloat(kClock), now());
    if (to == set || !(to > 0.1f && to <= 1.0f)) return;
    float all = 1.0f;
    for (uint32_t i = 0; i < kFactors; i++) all *= i == kFallFactor ? to : loadFloat(kClock + 0x34 + 4 * i);
    if (!(all >= 0.0f && all <= 64.0f) || load32(kClock + 0x80 + 4 * kFallFactor)) { s_pace.begun = false; return; }
    storeFloat(factor, to);
    storeFloat(kClock + 0x10, all);
    const float by = __builtin_fabsf(to - set);
    s_met.paces++;
    if (by > s_met.paceMost) s_met.paceMost = by;
}

bool named(const char* list, const char* name)
{
    const size_t n = strlen(name);
    for (const char* p = list; p && *p;) {
        const char* e = p;
        while (*e && *e != ',') e++;
        if ((size_t)(e - p) == n && !memcmp(p, name, n)) return true;
        p = *e ? e + 1 : e;
    }
    return false;
}
void setLive(int on) { s_on = on != 0; }                    /* (each looks at it once a call and keeps nothing that would then be wrong) */

}   /* namespace */

bool world_rate_on(WorldRate which) { return s_on && !s_left[which]; }

float world_rate_lean() { return world_rate_on(kWorldSprings) && !s_walkChecked ? ps3Frame() : 0.0f; }

void world_rate_walk_met(float least, float push) { s_met.walkers++; s_met.least = least; s_met.push = push; }

void world_rates_install(bool walkIsChecked)                /* (before the game is loaded: no game memory here) */
{
    const char* e = getenv("PS3_PC_WORLDRATE");
    s_on = !(e && e[0] == '0' && !e[1]);
    const char* off = getenv("PS3_PC_WORLDRATE_OFF");
    for (int i = 0; i < kWorldRateCount; i++) s_left[i] = named(off, kNames[i]);
    if (walkIsChecked) s_left[kWorldWalk] = true;
    s_walkChecked = walkIsChecked;
    e = getenv("PS3_PC_WORLDRATE_LOG");
    s_log = e && *e && *e != '0';
    ppu_hook_set(kFnPiecesFrame, piecesFrame);
    ppu_hook_set(kFnPieceTouched, pieceTouched);
    ppu_hook_set(kFnClouds, clouds);
    ppu_hook_set(kFnVelocityNow, velocityNow);
    ppu_hook_set(kFnCameraSpring, cameraSpring);
    const bool fallSlot = ppu_hook_set(kFnFallPace, fallPace) != 0;   /* (0: no such slot; ppu_hook_exists is not among the module's imports) */
    pc_switch_add("PS3_PC_WORLDRATE", "World", "broken pieces, walkers, falls and clouds go as at 30 frames a second", s_on, setLive);
    fprintf(stderr, "[worldrate] %s: debris %d, siblings %d, walk %d%s, clouds %d, fall %d, springs %d, slowmo %d%s\n", s_on ? "on" : "off (PS3_PC_WORLDRATE=0)", world_rate_on(kWorldDebris),
            world_rate_on(kWorldSiblings), world_rate_on(kWorldWalk), walkIsChecked ? " (its row is being checked)" : "", world_rate_on(kWorldClouds),
            world_rate_on(kWorldFall), world_rate_on(kWorldSprings), world_rate_on(kWorldSlowmo), fallSlot ? "" : " (not in this build's hooks.txt)");
}

}   /* namespace game */
