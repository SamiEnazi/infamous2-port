/* The rigs whose poses go back to the job (pose/pose_odd.h): over 50 loads, each with a few such rigs at other addresses, a good
 * rig never goes to the job with them, and a good rig at a bad one's old address does not either.
 *   clang -std=gnu17 -O1 engine/libs/game/tests/test_pose_odd.c -o t.exe && t.exe */
#include <stdint.h>
#include <stdio.h>
#include "../pose/pose_odd.h"

static uint32_t s_load;                             /* what lies at an address is another rig after a load */
static uint32_t sign(uint32_t rig) { return rig * 31u + s_load; }
static int s_bad;
static void check(int ok, const char* what) { printf("  [%s] %s\n", ok ? "ok" : "FAIL", what); s_bad += !ok; }

int main(void)
{
    uint32_t frame = 1;
    int good_out = 0, reused_out = 0, odd_in = 0;
    for (s_load = 0; s_load < 50; s_load++) {
        const uint32_t base = 0x20000000u + s_load * 0x10000u;
        if (s_load) for (uint32_t i = 0; i < 3; i++) reused_out += odd_is_out(base - 0x10000u + i * 0x100u, frame, sign);      /* the last load's bad ones: others now */
        for (uint32_t i = 0; i < 3; i++) odd_failed(base + i * 0x100u, sign(base + i * 0x100u), frame, ODD_MOST);
        for (int f = 0; f < 4000; f++, frame++) {
            for (uint32_t i = 0; i < 3; i++) odd_in += !odd_is_out(base + i * 0x100u, frame, sign);
            good_out += odd_is_out(base + 0x8000u, frame, sign);
        }
    }
    check(!good_out, "good rigs stay with the PC's own code");
    check(!reused_out, "a good rig at a bad one's old address too");
    check(!odd_in, "the bad ones of each load go to the job, in every frame");
    s_load = 1000; frame += 10000;
    int before = 0;
    for (uint32_t i = 0; i < 7; i++) before += odd_failed(0x30000000u, sign(0x30000000u), frame, 1) != (int)i || odd_is_out(0x30000000u, frame, sign);
    odd_failed(0x30000000u, sign(0x30000000u), frame, 1);
    check(!before && odd_is_out(0x30000000u, frame, sign), "a pose that fails now and then: the eighth time");
    for (uint32_t i = 0; i < 80; i++) odd_failed(0x40000000u + i * 0x100u, sign(0x40000000u + i * 0x100u), frame, ODD_MOST);
    check(odd_is_out(0x50000000u, frame, sign), "64 at once: whoever is new goes to the job (said once)");
    frame += 5000;
    check(!odd_is_out(0x50000000u, frame, sign), "and not any more when they are gone");
    puts(s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
