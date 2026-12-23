/* The physics' tables by game address (natives/main/pc_physics.h Table) over 50 loads and trips through the map, each with its own
 * bodies: what is in play is found with its values, the table stays of the size that needs, and what goes gives its memory back.
 * tests/pc_physics/run_tests.py builds and runs it. */
#include <stdio.h>
#include "../../natives/main/pc_physics.h"
using namespace game::phys;
struct Rec { game::Addr key; uint32_t seen, value; void* more; };
static uint32_t s_call, s_freed, s_made;
int main()
{
    static Table<Rec> t;
    const uint32_t kLive = 1500;
    uint32_t wrong = 0, most = 0, seed = 1;
    static uint32_t body[kLive];
    for (uint32_t load = 0; load < 50; load++) {
        for (uint32_t& b : body) { seed = seed * 1664525u + 1013904223u; b = 0x20000000u + (seed >> 8) * 16u; }
        for (uint32_t frame = 0; frame < 2100; frame += 1 + (frame > 3) * 60) {
            s_call += 1 + (frame > 3) * 60;
            t.sweep(kLive, [](const Rec& r) { return s_call - r.seen < 2048; }, [](Rec& r) { s_freed++; free(r.more); });
            t.reserveMore(kLive);
            const Rec* before = t.at;
            for (uint32_t i = 0; i < kLive; i++) {
                Rec* r = t.add(body[i]);
                if (!r->more) { s_made++; r->more = malloc(16); r->value = body[i] * 3u; if (frame) wrong++; }
                wrong += r->value != body[i] * 3u || r->key != body[i];
                r->seen = s_call;
            }
            wrong += t.at != before;                       /* add() moved nothing */
            if (t.size > most) most = t.size;
        }
    }
    uint32_t in = 0;
    for (uint32_t i = 0; i < t.size; i++) in += t.at[i].key != 0;
    const bool ok = !wrong && in == t.used && s_made - s_freed == in && most <= 16384;
    printf("50 loads of %u bodies: at most %u places, %u in it at the end, %u of %u given back, %u wrong: %s\n", kLive, most, in, s_freed, s_made, wrong, ok ? "all right" : "FAILED");
    return !ok;
}
