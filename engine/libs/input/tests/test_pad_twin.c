/* pad_twin.h: which keys and clicks a program made are the controller's own presses once more (GitHub #36).
 *   clang -I . libs/input/tests/test_pad_twin.c -o test_pad_twin && ./test_pad_twin */
#include "../pad_twin.h"
#include <stdio.h>
#include <string.h>
static int bad;
static void want(int ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "BAD ", what); bad += !ok; }
static PadTwin t;
static uint64_t now = 1000000;
/* time goes on in reads of the pad, 7 ms apart */
static int run_ms(unsigned ms, int in_use)
{
    int f = 0;
    for (unsigned i = 0; i < ms; i += 7) { now += 7000; f |= pt_step(&t, now, 0, in_use); }
    return f;
}
/* a press on the controller and its twin, d us later (or before); returns whether the twin counted at any read */
static int press(int d, int* found)
{
    int counted = 0;
    if (d < 0) { pt_made(&t, now); for (int i = 0; i < -d; i += 7000) { now += 7000; *found |= pt_step(&t, now, 0, 0); counted |= pt_counts(&t, now); } }
    now += 7000;
    *found |= pt_step(&t, now, 1, 1);
    if (d >= 0) pt_made(&t, now + (uint64_t)d);
    for (int i = 0; i < 12; i++) { now += 7000; *found |= pt_step(&t, now, 0, 1); counted |= pt_counts(&t, now); }
    *found |= run_ms(200, 0);
    return counted;
}
int main(void)
{
    int f = 0, c = 0;
    memset(&t, 0, sizeof t);
    for (int i = 0; i < 11; i++) c += press(i % 3 * 5000, &f);
    want(!f && c == 11, "eleven twins: they still count, nothing is decided");
    press(2000, &f);
    want(f && t.on, "the twelfth: they are twins");
    c = 0; for (int i = 0; i < 20; i++) c += press(i % 2 ? 4000 : -14000, &f);
    want(!c, "none of the next twenty counts");
    run_ms(5000, 0);
    want(pt_counts(&t, now), "the controller at rest: what a program presses counts again");
    want(!press(-14000, &f), "the first press after a rest: its twin comes first and does not count");
    run_ms(5000, 0);
    c = 0; for (int i = 0; i < 30; i++) { pt_made(&t, now); run_ms(300, 0); c += pt_counts(&t, now); }
    want(!t.on && c == 30, "a remote keyboard alone afterwards: all of it counts");

    memset(&t, 0, sizeof t); f = 0; c = 0;
    for (int i = 0; i < 40; i++) { pt_made(&t, now); c += pt_counts(&t, now); f |= run_ms(250, 0); }
    want(!f && c == 40, "a remote keyboard, the controller not used: all of it counts");

    memset(&t, 0, sizeof t); f = 0; c = 0;
    unsigned r = 12345;
    for (int i = 0; i < 4000; i++) {             /* a paddle that a program turns into a key, in a fight: five presses a second on the pad */
        r = r * 1103515245u + 12345u;
        const unsigned gap = 90 + (r >> 20) % 220, at = (r >> 8) % gap;
        f |= run_ms(at, 1);
        if ((r >> 16) % 3 == 0) pt_made(&t, now);
        f |= run_ms(gap - at, 1);
        now += 7000; f |= pt_step(&t, now, 1, 1);
        c += !pt_counts(&t, now);
    }
    want(!f && !c, "keys from a paddle between other presses: never taken for twins");

    memset(&t, 0, sizeof t); f = 0;
    for (int i = 0; i < 100; i++) pt_made(&t, now + (uint64_t)i);
    f |= run_ms(500, 0);
    want(!f && t.n_done == t.n_made, "more at once than the ring holds: the oldest are dropped");
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
