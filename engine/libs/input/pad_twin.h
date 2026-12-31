/* pad_twin.h -- the same press twice (GitHub #36).
 *
 * Some programs turn a controller into a keyboard and a mouse for the desktop (Steam's desktop layout, DS4Windows'
 * touchpad): the game then gets every button once from the controller and once more as a key or a click. Windows
 * says which keys and clicks a program made (raw input without a device). They are not wrong by themselves: a remote
 * desktop, a key remapper and gyro aiming as mouse motion make them too. So they are compared first: only when nearly
 * all of them came together with a press on the controller (PT_MIN of them, 9 in 10) are they twins, and from then on
 * they do not count while the controller is in use. No game, no Windows in here: libs/input/tests/test_pad_twin.c.
 *
 * Threads: pt_made on the thread that gets the raw input, the rest on the thread that reads the pad. */
#ifndef PS3EMU_PAD_TWIN_H
#define PS3EMU_PAD_TWIN_H
#include <stdint.h>

#define PT_RING   16u
#define PT_NEAR   40000ull      /* us: this far apart is the same press (the pad is read once a frame) */
#define PT_REST   3000000ull    /* us: the controller was put down */
#define PT_MIN    12u

typedef struct {
    uint64_t made[PT_RING];     /* when a program pressed a key or a button */
    uint32_t n_made, n_done;    /* written by pt_made; by pt_step */
    uint64_t press[PT_RING];    /* when the controller's buttons went down (0 = it has its twin) */
    uint32_t n_press;
    uint32_t seen, twins;
    uint64_t used, last_made;   /* the controller's last use; the last of made[] */
    int      on;                /* they are twins */
} PadTwin;

static inline void pt_made(PadTwin* t, uint64_t now)
{
    const uint32_t n = __atomic_load_n(&t->n_made, __ATOMIC_RELAXED);
    __atomic_store_n(&t->made[n % PT_RING], now, __ATOMIC_RELAXED);
    __atomic_store_n(&t->last_made, now, __ATOMIC_RELAXED);
    __atomic_store_n(&t->n_made, n + 1u, __ATOMIC_RELEASE);
}

/* One read of the pad: presses = how many buttons went down since the last one, in_use = a button, a trigger or a stick
 * is held. 1 when they were just found to be twins (the caller's line in the log). */
static inline int pt_step(PadTwin* t, uint64_t now, unsigned presses, int in_use)
{
    if (in_use || presses) __atomic_store_n(&t->used, now, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < presses && i < 4u; i++) t->press[t->n_press++ % PT_RING] = now;
    const uint32_t n = __atomic_load_n(&t->n_made, __ATOMIC_ACQUIRE);
    if (n - t->n_done > PT_RING) t->n_done = n - PT_RING;
    int found = 0;
    while (t->n_done != n) {
        const uint64_t m = __atomic_load_n(&t->made[t->n_done % PT_RING], __ATOMIC_RELAXED);
        if (now < m + PT_NEAR + PT_NEAR / 2u) break;           /* its press may still be on the way */
        int best = -1; uint64_t bd = PT_NEAR + 1u;
        for (unsigned i = 0; i < PT_RING; i++) {
            const uint64_t p = t->press[i], d = p > m ? p - m : m - p;
            if (p && d < bd) { bd = d; best = (int)i; }
        }
        t->n_done++; t->seen++;
        if (best >= 0) { t->press[best] = 0; t->twins++; }
        if (!t->on && t->seen >= PT_MIN && t->twins * 10u >= t->seen * 9u) t->on = found = 1;
        else if (t->on && t->twins * 2u < t->seen) t->on = 0;  /* no longer: another program, or none */
        if (t->seen >= 32u) { t->seen /= 2u; t->twins /= 2u; }
    }
    return found;
}

/* May what a program pressed count now? */
static inline int pt_counts(const PadTwin* t, uint64_t now)
{
    if (!t->on) return 1;
    const uint64_t u = __atomic_load_n(&t->used, __ATOMIC_RELAXED), m = __atomic_load_n(&t->last_made, __ATOMIC_RELAXED);
    return now > u + PT_REST && now > m + PT_NEAR;             /* (the first press after a rest: the controller's comes after it) */
}
#endif
