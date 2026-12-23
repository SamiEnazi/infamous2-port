/* Characters that move this frame, put together by the length of their step (locomotion.cpp).
 *
 * The walkers' job (engine native_jobs/job200.c) gets the whole list of characters, a range of it to move and ONE time step.
 * With the world clock each character has a step of its own, so the ones that move are sorted by it and each range holds one
 * step. The clock's tiers give two to four different steps in a frame; if there are more (an uneven frame rate) the nearest
 * ones are joined and use their mean, weighted by how many they are.
 * Host code only (no guest memory, no C++ library: the Windows module has none): tests/char_steps_test.cpp. */
#pragma once
#include <stdint.h>

namespace game {

enum { kMostRanges = 8 };                                        /* the kicker has room for 8 jobs (0x1DDFA4) */

struct StepRange { uint32_t first, count; float step; };

/* steps[0..n): sorted. Fills out[] with at most kMostRanges ranges that cover 0..n in order, about `wanted` of them, each with one
 * step; returns how many. */
inline uint32_t splitBySteps(const float* steps, uint32_t n, uint32_t wanted, StepRange out[kMostRanges])
{
    if (!n) return 0;
    struct Group { uint32_t first, count; float step; } g[kMostRanges + 1];
    uint32_t groups = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t k = i + 1;
        while (k < n && steps[k] - steps[i] < 1e-4f) k++;        /* (0.1 ms: the same step) */
        g[groups++] = Group{i, k - i, steps[i]};
        i = k;
        if (groups > kMostRanges) {                              /* join the two nearest */
            uint32_t best = 0;
            for (uint32_t a = 1; a + 1 < groups; a++)
                if (g[a + 1].step - g[a].step < g[best + 1].step - g[best].step) best = a;
            Group& l = g[best]; const Group& r = g[best + 1];
            l.step = (l.step * (float)l.count + r.step * (float)r.count) / (float)(l.count + r.count);
            l.count += r.count;
            for (uint32_t a = best + 1; a + 1 < groups; a++) g[a] = g[a + 1];
            groups--;
        }
    }
    /* the jobs left over go to the groups with the most characters a job */
    uint32_t parts[kMostRanges], total = groups;
    for (uint32_t a = 0; a < groups; a++) parts[a] = 1;
    if (wanted > kMostRanges) wanted = kMostRanges;
    while (total < wanted) {
        uint32_t best = 0;
        for (uint32_t a = 1; a < groups; a++) if (g[a].count * parts[best] > g[best].count * parts[a]) best = a;
        if (g[best].count <= parts[best]) break;                 /* one character a job already */
        parts[best]++; total++;
    }
    uint32_t k = 0;
    for (uint32_t a = 0; a < groups; a++) {
        uint32_t first = g[a].first, left = g[a].count;
        for (uint32_t p = parts[a]; p; p--) {
            const uint32_t some = left / p;
            out[k++] = StepRange{first, some, g[a].step};
            first += some; left -= some;
        }
    }
    return k;
}

}   /* namespace game */
