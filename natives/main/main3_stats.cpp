/* PS3_PC_MAIN3_STATS (main3_stats.h): the list of counters and their report */
#include <stdio.h>
#include <stdlib.h>
#include <immintrin.h>

#include "main3_stats.h"

namespace game {

static bool statsOn()
{
    const char* e = getenv("PS3_PC_MAIN3_STATS");
    return e && *e && *e != '0';
}
bool g_main3Stats = statsOn();

static Main3Stat* s_first;
static int s_lock;
static uint64_t s_frames;

void main3_stat_list(Main3Stat* s)
{
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) _mm_pause();
    if (!s->listed) { s->next = s_first; s_first = s; s->listed = true; }
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

void main3_stats_frame()
{
    static uint64_t next;
    s_frames++;
    const uint64_t now = __rdtsc();
    if (now < next) return;
    if (next && s_frames) {
        const double f = (double)s_frames;
        fprintf(stderr, "[main3-stats] %llu frames; per frame: calls, items, calls into translated code, KB of guest memory; per call: items, game calls\n", (unsigned long long)s_frames);
        for (Main3Stat* s = s_first; s; s = s->next) {
            const uint64_t c = s->calls;
            fprintf(stderr, "[main3-stats] %-44s calls %9.2f items %10.2f game %9.2f KB %8.2f | per call: items %8.2f game %6.2f\n", s->name, c / f, s->items / f, s->game / f,
                    s->bytes / f / 1024.0, c ? (double)s->items / c : 0.0, c ? (double)s->game / c : 0.0);
        }
        fflush(stderr);
    }
    next = now + 35000000000ull;
}

}   /* namespace game */
