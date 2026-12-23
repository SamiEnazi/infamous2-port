/* The zones around Cole at the world's rate (track C2, "city life"; group 106 PS3_PC_S4C_ZONES).
 *
 * 0x16B674 runs once per DRAWN frame: it sorts the zones (hexagons of the city) near Cole by what is asked for and how far they
 * are, loads the ones that are missing, lets go of the farthest, moves finished loads on, and fades the lights of three of them.
 * Nearly always the answer is the one of the frame before: the zones are hundreds of metres wide.
 *
 * Here its main loop call runs 30 times a second of game time, as on the PS3, and 7.5 times while there is nothing to wait for:
 * no switch of it is set, no list of asked-for zones changed, every zone is either in or out (not on its way), no zone record
 * fades, and the last runs changed nothing. The PC code reads that from the manager in every frame, so something new is seen in
 * the frame it is asked for and handled in at most a thirtieth of a second. Cole far from where the last run saw him (a jump
 * of the story, a respawn): at once. The two other callers (a video, the mission screens) and a paused clock: always.
 *
 * Nothing is lost between runs: the function works from states that stay until it has handled them (its lists, the loads'
 * reference counts, the fades' start times), not from events of one frame. Its body is the game's. */
#include <stdio.h>

#include "s4c_common.h"
#include "city_rates.h"
#include "draw_dispatch.h"          /* groupOn */
#include "world_clock.h"

namespace game {
namespace {

enum : uint32_t { kZones = 0x0016B674, kMainLoop = 0x001EF3AC };
const Addr kPlayer = 0x00AA12A0, kClock = 0x00A2C500;
const float kCalmStep = 4.0f / 30.0f, kJump = 1000.0f;          /* 7.5 a second; 10 m from the last run's place */

Main3Stat s_stat = {"city zones: frames (items = runs of the manager, game = the same)"};

struct State {
    Addr manager;
    Rate rate;
    uint32_t seen;                                              /* the manager's state after the last run */
    uint32_t calm;                                              /* runs in a row that changed nothing */
    float x, y;
};
State s_state;
ppu_hook_fn s_before;

PC_INLINE uint32_t mix(uint32_t h, uint32_t v) { h = (h ^ v) * 0x9E3779B1u; return h ^ (h >> 15); }
uint32_t mixList(uint32_t h, Addr list, uint32_t most)          /* a list {address, count} of words */
{
    const uint32_t n = load32(list + 4), at = load32(list);
    h = mix(h, n);
    for (uint32_t i = 0; at && i < n && i < most; i++) h = mix(h, load32(at + 4 * i));
    return h;
}

/* everything the next run would act on, but Cole's place -> one number; settled: nothing in it is on its way */
uint32_t look(Addr a, bool& settled)
{
    settled = !(load8(a + 0x20) | load8(a + 0x21) | load8(a + 0x22) | load8(a + 0x28)) && !load32(a + 0x2C) && load32(a + 0x34) && !load32(a + 0x40);
    uint32_t h = mix(load32(a + 0x20), load32(a + 0x24));
    h = mix(mix(mix(mix(h, load32(a + 0x28)), load32(a + 0x2C)), load32(a + 0x30)), load32(a + 0x34));
    h = mix(h, load32(a + 0x40));
    h = mixList(h, a + 0x60, 64);                               /* zones asked for */
    h = mixList(h, a + 0x90, 64);                               /* zones that must be whole */
    const uint32_t n = load32(a + 0x50);
    const Addr entries = load32(a + 0x4C);
    if (n > 64) settled = false;
    for (uint32_t i = 0; entries && i < n && i < 64; i++) {
        const Addr e = load32(entries + 4 * i);
        const uint32_t state = load32(e + 0x18), id = load32(e + 0x1C);
        h = mix(mix(h, state), id);
        if ((state != 0 && state != 2 && state != 4) || load32(e + 0x20)) settled = false;      /* (+0x20: a load it waits for) */
    }
    const uint32_t waiting = load32(a + 0x4124);                /* loads whose last user has yet to go: a count over 2 = act */
    const Addr list = load32(a + 0x4120);
    h = mix(h, waiting);
    if (waiting > 64) settled = false;
    for (uint32_t i = 0; list && i < waiting && i < 64; i++) {
        const Addr load = load32(list + 12 * i + 4);
        if (load && (int32_t)load32(load + 8) > 2) settled = false;
    }
    for (uint32_t k = 0; k < 3; k++) {                          /* the zone records: 0 none, 3 and 4 shown, the rest on their way */
        const Addr rec = a + 0x4370 + 0x2C * k;
        const uint32_t state = load32(rec);
        h = mix(mix(h, state), load32(rec + 4));
        if (state != 0 && state != 3 && state != 4) settled = false;
    }
    return h;
}

void zonesHook(ppu_context* c, ppu_hook_body body)
{
    State& s = s_state;
    const Addr a = argInt(c, 3), player = load32(kPlayer);
    const float dt = cleanStep(loadFloat(kClock + 8));
    bool run = (uint32_t)c->lr != kMainLoop || !wc_on() || !player || dt == 0.0f;
    if (s.manager != a) { s = State{}; s.manager = a; run = true; }
    bool settled;
    const uint32_t now = look(a, settled);
    const float x = player ? loadFloat(player + 0xA0) : 0.0f, y = player ? loadFloat(player + 0xA4) : 0.0f, dx = x - s.x, dy = y - s.y;
    if (now != s.seen) s.calm = 0;
    const float period = settled && s.calm >= 4 ? kCalmStep : kWorldStep;
    if (!run && !(dx * dx + dy * dy < kJump * kJump)) run = true;               /* (no number: run) */
    if (run) s.rate.ranNow();
    else run = s.rate.due(dt, period);
    main3Count(s_stat, run, run);
    if (!run) return;
    s.x = x; s.y = y;
    if (s_before) s_before(c, body); else runBody(c, body);
    const uint32_t after = look(a, settled);
    s.calm = after == now && settled ? s.calm + 1 : 0;
    s.seen = after;
}

}   /* namespace */

void world_zones_install()
{
    if (!groupOn(kS4cZonesGroup)) return;
    s_before = ppu_hook_get(kZones);
    ppu_hook_set(kZones, zonesHook);
}

}   /* namespace game */
