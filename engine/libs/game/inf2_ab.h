/* inf2_ab.h -- measuring many small changes of the main thread in one run (PS3_PC_MAIN1_AB, natives/main/main_thread.cpp).
 *
 * Time is cut into blocks of ~0.04 s. In every block each change is on or off by its own bit of a number made from the
 * block's, so all of them are measured at once; tools/main1_ab.py takes the frame times apart again. Run to run noise
 * (2-3%) drops out. Without the variable a change is always on. */
#ifndef INF2_AB_H
#define INF2_AB_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <x86intrin.h>
#define INF2_AB_SHIFT 27
static inline uint32_t inf2_ab_mask(uint64_t tsc)
{
    uint64_t x = (tsc >> INF2_AB_SHIFT) * 0x9E3779B97F4A7C15ull;
    x ^= x >> 29; x *= 0xBF58476D1CE4E5B9ull; x ^= x >> 32;
    return (uint32_t)x;
}
#ifndef __cplusplus
/* the engine's changes: bits 28-31, by name in the variable */
static inline int inf2_ab_named(const char* name) { const char* e = getenv("PS3_PC_MAIN1_AB"); return e && strstr(e, name) != 0; }
#define INF2_AB_ON(name, bit) ({ static int ab_ = -1; if (__builtin_expect(ab_ < 0, 0)) ab_ = inf2_ab_named(name); !__builtin_expect(ab_, 0) || (inf2_ab_mask(__rdtsc()) >> (bit) & 1u); })
#endif
#endif
