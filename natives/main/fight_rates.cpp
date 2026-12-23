/* The fight at any frame rate: fight_rates.h says what and why, fight_rates_math.h has the arithmetic. Main thread only. */
#include <stdio.h>
#include <stdlib.h>

#include "fight_rates.h"
#include "fight_rates_math.h"
#include "ps3emu/pc_stats.h"

namespace game {
namespace {

using namespace rates;

const uint32_t kFnShake = 0x00175280, kFnImpact = 0x0048A494, kFnContactGone = 0x0048A2FC, kFnWander = 0x001D3E84, kFnTurret = 0x003C1EBC;
const Addr kClock = 0x00A2C500;                             /* +4 the game's ticks, +8 the frame's seconds */

bool s_on, s_left[kRateCount];                              /* s_left: named in PS3_PC_FIGHTRATE_OFF */
const char* const kNames[kRateCount] = {"choice", "shake", "impact", "wander", "turret"};

PC_INLINE uint32_t now() { return load32(kClock + 4); }
PC_INLINE float frameSeconds() { return loadFloat(kClock + 8); }

/* ---- 0x175280 (r3 the gun skill: +0x1C Cole, his +0x2B4 the controller; +0xF60 the sample of the last call) ----
 * The game: length of (sample - last sample) / frame seconds > 10. At 300 frames a second that is a move of 0.03 g and any hand
 * does it; at 30 it takes 0.33. The last sample is put where the same division gives the change over the last 1/30 s. */
const uint32_t kPadSample = 0x18, kReadsSample = 0x38000340u, kReadsSample2 = 0x7C4300CEu;   /* li r0, 0x340; lvx v2, r3, r0 */
TiltPast s_tilt;
Addr s_tiltOf;

void shake(ppu_context* c, ppu_hook_body body)
{
    if (fight_rate_on(kRateShake)) {
        const Addr self = argInt(c, 3), pad = load32(load32(self + 0x1C) + 0x2B4);
        if (pad) {
            const uint32_t code = method(pad, kPadSample).code;
            if (code >= 0x10000u && code < 0x00760000u && load32(code) == kReadsSample && load32(code + 4) == kReadsSample2) {
                const Tilt v{loadFloat(pad + 0x340), loadFloat(pad + 0x344), loadFloat(pad + 0x348)};
                const uint32_t t = now();
                const float dt = frameSeconds();
                if (s_tiltOf != pad) { s_tiltOf = pad; s_tilt.clear(); }
                if (finite(v.x) && finite(v.y) && finite(v.z)) {
                    if (shortFrame(dt)) {
                        Tilt old;
                        uint32_t age = 0;
                        if (!s_tilt.before(t, old, age)) { old = v; age = kPs3Ticks; }   /* (nothing to compare with yet: no shake) */
                        storeFloat(self + 0xF60, asLastSample(v.x, old.x, dt, age));
                        storeFloat(self + 0xF64, asLastSample(v.y, old.y, dt, age));
                        storeFloat(self + 0xF68, asLastSample(v.z, old.z, dt, age));
                    }
                    if (!s_tilt.n || s_tilt.s[s_tilt.head].tick != t) s_tilt.add(t, v);
                } else {
                    s_tilt.clear();
                }
            }
        }
    }
    runBody(c, body);
}

/* ---- 0x48A494 (r3 the contacts, r4 the kind, r5 the thing hit; on the caller's stack +0x74 the contact, 0 = a shot's impact) ----
 * A kind's effects: contacts + 0xF0 + 176 kind = {array, count}, 16 bytes each, +4 births a second (below 0: one that lasts as
 * long as the contact, not touched here). The contact: +0xC the sums, one float an effect. */
const uint32_t kKinds = 8, kMostEffects = 10;
const uint32_t kStays = 58;                                 /* ticks a contact outlives its last touch: the next step of the 30 a second, and a frame that comes late */
struct Looked { Addr contact; uint32_t tick; };
Looked s_looked[64];                                        /* (the game's pool of contacts: 32) */
Looked* lookedAt(Addr contact)
{
    for (Looked& l : s_looked) if (l.contact == contact) return &l;
    return nullptr;
}
Looked* lookAt(Addr contact, uint32_t t)                    /* a place for a new one: a free one, or one nobody has looked at for a second */
{
    for (Looked& l : s_looked) if (!l.contact || t - l.tick > 1440u) { l = Looked{contact, t}; return &l; }
    static bool said;
    if (!said) { said = true; fprintf(stderr, "[fightrate] 64 contacts at once: the effects of the next ones are born the game's way\n"); }
    return nullptr;
}
uint32_t s_ratesTold;

void impact(ppu_context* c, ppu_hook_body body)
{
    const float dt = frameSeconds();
    const uint32_t kind = argInt(c, 4);
    if (!fight_rate_on(kRateImpact) || kind >= kKinds) { runBody(c, body); return; }
    const Addr list = argInt(c, 3) + 0xF0 + 176 * kind, effects = load32(list), contact = load32((Addr)c->gpr[1] + 0x74);
    uint32_t n = load32(list + 4);
    if ((int32_t)n <= 0 || !effects) { runBody(c, body); return; }
    if (n > kMostEffects) n = kMostEffects;
    for (uint32_t i = 0; i < n && s_ratesTold < 8; i++) {
        const float rate = loadFloat(effects + 16 * i + 4);
        if (!(rate >= 0.0f)) continue;
        s_ratesTold++;
        fprintf(stderr, "[fightrate] an impact effect of kind %u, %g births a second (%s), frame %.2f ms\n", kind, (double)rate, contact ? "contact" : "shot", (double)dt * 1000.0);
    }
    if (contact) {
        const uint32_t t = now();
        Looked* l = lookedAt(contact);
        const uint32_t age = l ? t - l->tick : 0;
        if (!l) l = lookAt(contact, t);
        if (!l) { runBody(c, body); return; }               /* no room to remember it: as the game does it, not a new one every frame */
        l->tick = t;
        for (uint32_t i = 0; i < n; i++) {
            const float missed = birthsMissed(loadFloat(effects + 16 * i + 4), dt, age);
            const Addr sum = contact + 0xC + 4 * i;
            if (missed > 0.0f && finite(loadFloat(sum))) storeFloat(sum, loadFloat(sum) + missed);
        }
        runBody(c, body);
        return;
    }
    uint32_t was[kMostEffects], put[kMostEffects];          /* the rates are the game's data: put back after the call */
    for (uint32_t i = 0; i < n; i++) {
        const Addr at = effects + 16 * i + 4;
        was[i] = put[i] = load32(at);
        const float rate = loadFloat(at), once = rateOfOnce(rate, dt);
        if (once > rate) { memcpy(&put[i], &once, 4); store32(at, put[i]); }
    }
    runBody(c, body);
    for (uint32_t i = 0; i < n; i++)
        if (put[i] != was[i] && load32(effects + 16 * i + 4) == put[i]) store32(effects + 16 * i + 4, was[i]);
}
/* 0x48A2FC (r3 the contacts, r4 the contact): it ends. Asked by the walk 0x48AAE4 in the first frame without a touch (+0x68
 * == 0): the walk is past it already, so leaving it is safe. It stays for a PS3 frame, as it would have at 30. */
const uint32_t kRetNoTouch = 0x0048AEDC;
void contactGone(ppu_context* c, ppu_hook_body body)
{
    const Addr contact = argInt(c, 4);
    if (Looked* l = contact ? lookedAt(contact) : nullptr) {
        if (fight_rate_on(kRateImpact) && (uint32_t)c->lr == kRetNoTouch && load32(contact + 0x68) << 1 == 0 && load32(contact) != 0 &&
            shortFrame(frameSeconds()) && now() - l->tick < kStays) return;
        *l = Looked{0, 0};
    }
    runBody(c, body);
}

/* ---- 0x1D3E84 (r3 the missile: +0x590 {least, most} and +0x5A0 growth a second of the radius +0x648, +0x660 its stray velocity) ----
 * Outside the radius it rolls a new direction in every frame. Between two rolls 1/30 s apart the radius is out of reach for the
 * call, and grown afterwards as the game does it. */
struct Rolled { Addr missile; uint32_t tick; };
Rolled s_rolled[64];
PC_INLINE Rolled& rolledAt(Addr missile) { return s_rolled[(missile >> 4) * 2654435761u >> 26]; }

void wander(ppu_context* c, ppu_hook_body body)
{
    const Addr missile = argInt(c, 3);
    const float dt = frameSeconds(), radius = loadFloat(missile + 0x648), growth = loadFloat(missile + 0x5A0);
    if (!fight_rate_on(kRateWander) || !shortFrame(dt) || !finite(radius) || !finite(growth)) { runBody(c, body); return; }
    Rolled& r = rolledAt(missile);
    if (r.missile == missile && now() - r.tick < kAlmostPs3) {
        storeFloat(missile + 0x648, 3.0e38f);
        runBody(c, body);
        const float least = loadFloat(missile + 0x590), most = loadFloat(missile + 0x594), grown = radius + growth * dt;
        storeFloat(missile + 0x648, least > grown ? least : most >= grown ? grown : most);
        return;
    }
    uint32_t before[3], after[3];
    for (int i = 0; i < 3; i++) before[i] = load32(missile + 0x660 + 4 * i);
    runBody(c, body);
    for (int i = 0; i < 3; i++) after[i] = load32(missile + 0x660 + 4 * i);
    if (memcmp(before, after, sizeof before)) r = Rolled{missile, now()};
}

/* ---- 0x3C1EBC (r3 the turret's skill, r5 a target): how good a target? ----
 * One random number, 0 to 1: at most 0.05 lets through what it would refuse. The generator: +0x40C the next one's index, +0x410 a table
 * of 256. The same question within 1/30 s finds the number of the first time in the table; the generator is left as if nobody had asked. */
const Addr kRandomState = 0x00B76350;
const uint32_t kNext = 0x40C, kTable = 0x410, kTableSize = 256;
struct TurretRoll { HeldRoll held; bool drew; uint32_t number; };
TurretRoll s_turret[64];

void turret(ppu_context* c, ppu_hook_body body)
{
    const uint32_t skill = argInt(c, 3), target = argInt(c, 5);
    if (!target || !shortFrame(frameSeconds()) || !fight_rate_on(kRateTurret)) { runBody(c, body); return; }
    TurretRoll& r = s_turret[((skill >> 4) * 31u + (target >> 4)) * 2654435761u >> 26];
    const uint32_t next = load32(kRandomState + kNext);
    const uint32_t slot = next < kTableSize ? next : 0;     /* (at the end the table is made anew: then the first one) */
    if (r.held.due(skill, target, now()) || !r.drew) {
        runBody(c, body);
        r.drew = load32(kRandomState + kNext) == slot + 1;
        if (r.drew) r.number = load32(kRandomState + kTable + 4 * slot);
        return;
    }
    const Addr at = kRandomState + kTable + 4 * slot;
    const uint32_t was = load32(at);
    store32(at, r.number);
    store32(kRandomState + kNext, slot);
    runBody(c, body);
    if (load32(kRandomState + kNext) <= slot + 1) {         /* (more than one number drawn: they are gone, as in the game) */
        store32(at, was);
        store32(kRandomState + kNext, next);
    }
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
void setLive(int on) { s_on = on != 0; }                    /* (each hook looks at it once a call and keeps nothing that would then be wrong) */

}   /* namespace */

bool fight_rate_on(FightRate which) { return s_on && !s_left[which]; }

void fight_rates_install()                                  /* (before the game is loaded: no game memory here) */
{
    const char* e = getenv("PS3_PC_FIGHTRATE");
    s_on = !(e && e[0] == '0' && !e[1]);
    const char* off = getenv("PS3_PC_FIGHTRATE_OFF");
    for (int i = 0; i < kRateCount; i++) s_left[i] = named(off, kNames[i]);
    ppu_hook_set(kFnShake, shake);
    ppu_hook_set(kFnImpact, impact);
    ppu_hook_set(kFnContactGone, contactGone);
    ppu_hook_set(kFnWander, wander);
    ppu_hook_set(kFnTurret, turret);
    pc_switch_add("PS3_PC_FIGHTRATE", "People", "fights go as at 30 frames a second, however many are drawn", s_on, setLive);
    fprintf(stderr, "[fightrate] %s: choice %d, shake %d, impact %d, wander %d, turret %d\n", s_on ? "on" : "off (PS3_PC_FIGHTRATE=0)",
            fight_rate_on(kRateChoice), fight_rate_on(kRateShake), fight_rate_on(kRateImpact), fight_rate_on(kRateWander), fight_rate_on(kRateTurret));
}

}   /* namespace game */
