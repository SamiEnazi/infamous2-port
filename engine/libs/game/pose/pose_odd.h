/* pose_odd.h -- rigs with poses neither the evaluator nor job 218's PC function could make (part of pose_system.c).
 *
 * A step or a rig nobody knows will not be known in the next frame either: the job has it from then on. Anything else (one bad
 * number, an address) may be gone in the next frame: the eighth time counts.
 * The key is the rig's address and some of its words: after a load another rig may lie there, and it starts from nothing. When all
 * places are taken, one that nobody posed for 3600 frames is given away; are there none, so much is wrong that the job does
 * whoever is new. Main asks (no lock), pool threads note under the caller's lock. */
#ifndef POSE_ODD_H
#define POSE_ODD_H
#define ODD_RIGS 64u
#define ODD_MOST 8u
#define ODD_KEPT 3600
static struct { volatile uint32_t rig, sign, times, asked; } s_odd[ODD_RIGS];
static volatile uint32_t s_nodd;

static uint32_t odd_oldest(uint32_t frame)            /* ODD_RIGS: every one was posed lately */
{
    uint32_t at = ODD_RIGS; int32_t most = ODD_KEPT - 1;
    for (uint32_t i = 0; i < ODD_RIGS; i++) { const int32_t age = (int32_t)(frame - s_odd[i].asked); if (age > most) { most = age; at = i; } }
    return at;
}
static int odd_is_out(uint32_t rig, uint32_t frame, uint32_t (*sign)(uint32_t))
{
    const uint32_t n = __atomic_load_n(&s_nodd, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        if (s_odd[i].rig != rig) continue;
        const uint32_t times = __atomic_load_n(&s_odd[i].times, __ATOMIC_ACQUIRE);
        if (!times || s_odd[i].sign != sign(rig)) return 0;
        s_odd[i].asked = frame;
        return times >= ODD_MOST;
    }
    if (n < ODD_RIGS || odd_oldest(frame) < ODD_RIGS) return 0;
    static int said;
    if (!said) { said = 1; fprintf(stderr, "[pose-host] %u rigs at once with poses nothing here can make: the job makes those of every other new rig\n", ODD_RIGS); }
    return 1;
}
/* one more failure of it (more: how many it counts for); returns how many there were before, -1 = no place */
static int odd_failed(uint32_t rig, uint32_t sign, uint32_t frame, uint32_t more)
{
    uint32_t i = 0;
    while (i < s_nodd && s_odd[i].rig != rig) i++;
    const int is_new = i == s_nodd || s_odd[i].sign != sign;
    if (i == ODD_RIGS && (i = odd_oldest(frame)) == ODD_RIGS) return -1;
    const uint32_t was = is_new ? 0u : s_odd[i].times;
    if (is_new) {
        __atomic_store_n(&s_odd[i].times, 0u, __ATOMIC_RELEASE);
        s_odd[i].rig = rig; s_odd[i].sign = sign;
    }
    s_odd[i].asked = frame;
    __atomic_store_n(&s_odd[i].times, was + more, __ATOMIC_RELEASE);
    if (i == s_nodd) __atomic_store_n(&s_nodd, i + 1u, __ATOMIC_RELEASE);
    return (int)was;
}
#endif
