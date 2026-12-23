/* The table of the views with a decision (engine/libs/game/pc_walk_views.h): deaths and loads build the views anew.
 *   sh tools/tests/pc_walk/run.sh        (with -DPWV_OLD=0xFFFFFFFFu it is the table as it was: the first part fails) */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
struct city_cull_view { float vp[16]; };
#include "../../../engine/libs/game/pc_walk_views.h"

static int s_bad;
#define CHECK(x, ...) do { if (!(x)) { s_bad++; printf("  WRONG line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define KEY_OF(view) ((view) * 2u + 1u)

/* one frame as pc_walk.c asks it. How many of its views got a decision */
static int frame(pwv_table* t, const uint32_t* view, int n)
{
    int got = 0;
    for (int i = 0; i < n; i++) {
        decision_t* d = pwv_ask(t, view[i]);
        if (d) { d->armed = 0; __atomic_store_n(&d->key, 0u, __ATOMIC_RELEASE); }
        if (!d) d = pwv_add(t, view[i]);
        if (!d) continue;
        d->armed = 1; __atomic_store_n(&d->key, KEY_OF(view[i]), __ATOMIC_RELEASE);
        got++;
    }
    return got;
}

/* 1. 40 loads, each with four views at new addresses, 300 frames in between */
static void loads(void)
{
    static pwv_table t;
    int first_lost = 0;
    for (uint32_t load = 1; load <= 40u; load++) {
        const uint32_t v[4] = { load << 16, load << 16 | 0x100u, load << 16 | 0x200u, load << 16 | 0x300u };
        for (int f = 0; f < 300; f++) if (frame(&t, v, 4) != 4 && !first_lost) first_lost = (int)load;
        for (int k = 0; k < 4; k++) CHECK(first_lost || pwv_key(&t, v[k]) == KEY_OF(v[k]), "load %u view %d has another's key", load, k);
    }
    CHECK(!first_lost, "from load %d on a view got no decision", first_lost);
    CHECK(!t.full, "%u turned away", t.full);
    CHECK(pwv_in_use(&t) == 4u, "%u in use", pwv_in_use(&t));
    printf("40 loads: %u places taken over, %u turned away\n", t.reused, t.full);
}
/* 2. more views at once than places: those in use are never put out, the 17th is turned away and counted, every frame alike */
static void crowd(void)
{
    static pwv_table t;
    uint32_t v[17];
    for (uint32_t i = 0; i < 17u; i++) v[i] = 0x1000u + i;
    for (int f = 0; f < 500; f++) CHECK(frame(&t, v, 17) == 16, "frame %d", f);
    for (int i = 0; i < 16; i++) CHECK(pwv_key(&t, v[i]) == KEY_OF(v[i]), "view %d was put out", i);
    CHECK(!t.reused && t.full == 500u && !pwv_key(&t, v[16]), "reused %u full %u", t.reused, t.full);
}
/* 3. threads that ask for keys while places change hands: the key of the view asked about, or 0 */
static pwv_table s_t; static volatile int s_end; static volatile uint32_t s_wrong, s_hits;
#define ADDRS 40u
static void* reader(void* a)
{
    uint32_t x = (uint32_t)(uintptr_t)a, hits = 0;
    while (!s_end) {
        x = x * 1664525u + 1013904223u;
        const uint32_t view = 0x2000u + (x >> 16) % ADDRS, key = pwv_key(&s_t, view);
        if (key && key != KEY_OF(view)) __atomic_add_fetch(&s_wrong, 1u, __ATOMIC_RELAXED);
        hits += key != 0;
    }
    __atomic_add_fetch(&s_hits, hits, __ATOMIC_RELAXED);
    return NULL;
}
static void threads(void)
{
    pthread_t th[3];
    for (uintptr_t i = 0; i < 3u; i++) pthread_create(&th[i], NULL, reader, (void*)(i + 1u));
    for (uint32_t k = 0; k < 3000000u; k++) {
        const uint32_t view = 0x2000u + k % ADDRS;
        s_t.asks += PWV_OLD;                            /* the one asked longest ago is always old enough */
        frame(&s_t, &view, 1);
    }
    s_end = 1;
    for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    CHECK(!s_wrong, "%u keys of another view", s_wrong);
    printf("threads: %u places changed hands, %u keys read, %u wrong\n", s_t.reused, s_hits, s_wrong);
}
int main(void)
{
    loads(); crowd(); threads();
    printf(s_bad ? "FAIL (%d)\n" : "the views' table: all right\n", s_bad);
    return s_bad != 0;
}
