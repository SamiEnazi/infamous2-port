/* pad_triggers.h -- the DualSense's trigger motors (GitHub #36): what the two triggers should feel like, and the bytes for it.
 *
 *   game thread        libs/game/inf2_triggers.c   what Cole is doing, once a frame    -> ptg_put
 *   controller thread  pad_triggers_sdl.h          reads it, decides, sends the report (the only thread that talks to a pad)
 *
 * Plain C with no SDL and no game in it, so the tests can run all of it (tests/test_pad_triggers.c). One weak object holds what the
 * two sides share, as in ps3_pad_icons.h: neither needs the other to link.
 *
 * THE REPORT. SDL_SendGamepadEffect takes the 47 bytes SDL calls DS5EffectsState_t and adds the report's number and checksum itself,
 * for the cable and for Bluetooth alike:
 *   [0]  what the pad should take from this report: 0x01 rumble (old firmware), 0x02 no audio haptics, 0x04 right trigger, 0x08 left
 *   [2] [3]  right and left motor    [10..20] right trigger    [21..31] left trigger    [38]  0x04 rumble (firmware 2.24 and later)
 * Everything whose bit is 0 stays as it is on the pad: the lights are SDL's.
 *
 * AN EFFECT is 11 bytes: the mode, then its numbers. The trigger's way is cut into ten zones, 0 (let go) .. 9 (pressed); a set of zones
 * is a 16-bit mask, a strength for each zone is 3 bits (0..7 = 1..8), lowest zone first, all little-endian:
 *   0x05  nothing: the motor goes back to its rest
 *   0x21  weight from one zone on:    [1..2] zones, [3..6] strengths
 *   0x25  a click between two zones:  [1..2] the two zones, [3] strength - 1
 *   0x26  a pulse from one zone on:   [1..2] zones, [3..6] strengths, [9] how many a second
 * The pad's own firmware does these and keeps the motor inside its limits. Its other modes (raw force, test and calibration) are never
 * used. */
#ifndef PAD_TRIGGERS_H
#define PAD_TRIGGERS_H
#include <stdint.h>
#include <string.h>

#if defined(_MSC_VER)
#  define PTG_SHARED __declspec(selectany)
#else
#  define PTG_SHARED __attribute__((weak))
#endif

/* ---- an effect --------------------------------------------------------------------------------------------------------------------- */
enum { PTG_OFF, PTG_WEIGHT, PTG_CLICK, PTG_PULSE };
typedef struct {
    uint8_t mode;
    uint8_t from;        /* the zone it begins in: weight and pulse 0..9, click 2..7 */
    uint8_t to;          /* click: the zone it gives way in, from + 1 .. 8 */
    uint8_t strength;    /* 1..8 */
    uint8_t hz;          /* pulse: 1..255 */
} ptg_effect;
enum { PTG_BYTES = 11, PTG_REPORT = 47 };

static inline int ptg_same(const ptg_effect* a, const ptg_effect* b)
{
    return a->mode == b->mode && (a->mode == PTG_OFF || (a->from == b->from && a->to == b->to && a->strength == b->strength && a->hz == b->hz));
}
/* the 11 bytes; numbers the pad does not know give "nothing" */
static inline void ptg_encode(const ptg_effect* e, uint8_t o[PTG_BYTES])
{
    memset(o, 0, PTG_BYTES);
    o[0] = 0x05;
    if (e->mode == PTG_OFF || e->strength < 1 || e->strength > 8) return;
    if (e->mode == PTG_CLICK) {
        if (e->from < 2 || e->from > 7 || e->to <= e->from || e->to > 8) return;
        const uint32_t z = 1u << e->from | 1u << e->to;
        o[0] = 0x25; o[1] = (uint8_t)z; o[2] = (uint8_t)(z >> 8); o[3] = (uint8_t)(e->strength - 1);
        return;
    }
    if (e->from > 9 || (e->mode != PTG_WEIGHT && e->mode != PTG_PULSE) || (e->mode == PTG_PULSE && !e->hz)) return;
    uint32_t z = 0, s = 0;
    for (uint32_t i = e->from; i < 10; i++) { z |= 1u << i; s |= (uint32_t)(e->strength - 1) << (3u * i); }
    o[0] = e->mode == PTG_WEIGHT ? 0x21 : 0x26;
    o[1] = (uint8_t)z; o[2] = (uint8_t)(z >> 8);
    for (int k = 0; k < 4; k++) o[3 + k] = (uint8_t)(s >> (8 * k));
    if (e->mode == PTG_PULSE) o[9] = e->hz;
}
/* The whole report. Both triggers go into every one: SDL replaces a report that still waits by a newer one with the same bits, so one
 * trigger alone could take the other's change away. lo/hi: what the motors are doing now (0..65535). A report without the rumble bits
 * gives the motors back to the pad's sound and would cut a rumble off, so a running one is said again, in SDL's own way. */
static inline void ptg_report(uint8_t r[PTG_REPORT], const ptg_effect e[2] /* left, right */, uint32_t lo, uint32_t hi, int new_rumble)
{
    memset(r, 0, PTG_REPORT);
    r[0] = 0x04 | 0x08;
    ptg_encode(&e[1], r + 10);
    ptg_encode(&e[0], r + 21);
    if (!lo && !hi) return;
    r[0] |= 0x02;
    if (new_rumble) { r[38] |= 0x04; r[3] = (uint8_t)(lo >> 8); r[2] = (uint8_t)(hi >> 8); }
    else            { r[0] |= 0x01;  r[3] = (uint8_t)(lo >> 9); r[2] = (uint8_t)(hi >> 9); }
}

/* ---- what Cole is doing ------------------------------------------------------------------------------------------------------------ */
enum { PTG_KIN_NONE, PTG_KIN_OWNED, PTG_KIN_REACHING, PTG_KIN_HOLDS };
typedef struct {
    uint8_t drain;       /* 1: energy flows into him */
    uint8_t source;      /* 1: something to drain is in reach, and he has room for it */
    uint8_t charge;      /* 0..100: his meter */
    uint8_t kinetic;     /* PTG_KIN_*: the kinetic pulse */
    uint8_t gun;         /* 1: one of the port's own guns is in his hand */
} ptg_game;

typedef struct {
    volatile int level;             /* PS3_TRIGGER_EFFECTS: 0 off, 1 light, 2 full */
    volatile int log;               /* PS3_TRIGGER_EFFECTS_LOG */
    volatile uint64_t game;         /* ptg_put: one word, so nobody reads half of it. 0 = nothing yet */
    volatile int quit;              /* the process is about to end: let go, for good */
    volatile int live;              /* the controller thread: a trigger is held by us now */
} ptg_shared;
PTG_SHARED ptg_shared g_ptg = { 0, 0, 0, 0, 0 };

enum { PTG_STALE_MS = 250, PTG_GAP_MS = 50 };

/* game thread, once a frame while he can play. When it stops coming (a pause, a film, a load, the title) the triggers let go */
static inline void ptg_put(const ptg_game* g, uint32_t now)
{
    const uint64_t w = (uint64_t)now << 32 | 1u << 31 | (g->drain ? 1u : 0u) | (g->source ? 2u : 0u) | (g->gun ? 4u : 0u)
                     | (uint32_t)(g->kinetic & 3u) << 4 | (uint32_t)(g->charge > 100 ? 100 : g->charge) << 8;
    __atomic_store_n(&g_ptg.game, w, __ATOMIC_RELEASE);
}
static inline void ptg_none(void) { if (__atomic_load_n(&g_ptg.game, __ATOMIC_RELAXED)) __atomic_store_n(&g_ptg.game, (uint64_t)0, __ATOMIC_RELEASE); }
static inline int ptg_get(ptg_game* g, uint32_t now)       /* -> 1: he can play now */
{
    const uint64_t w = __atomic_load_n(&g_ptg.game, __ATOMIC_ACQUIRE);
    memset(g, 0, sizeof *g);
    /* (a time a moment ahead of ours is the other thread's clock reading: it is new) */
    if (!(w & 1u << 31) || (int32_t)(now - (uint32_t)(w >> 32)) > PTG_STALE_MS) return 0;
    g->drain = w & 1u; g->source = w >> 1 & 1u; g->gun = w >> 2 & 1u;
    g->kinetic = w >> 4 & 3u; g->charge = w >> 8 & 0x7Fu;
    return 1;
}

/* a yes that comes late and goes later: sources come into reach and leave it with every step in a street */
typedef struct { uint32_t since; uint8_t raw, out; } ptg_calm;
static inline int ptg_calm_step(ptg_calm* c, int raw, uint32_t now, uint32_t on_ms, uint32_t off_ms)
{
    if ((raw != 0) != c->raw) { c->raw = raw != 0; c->since = now; }
    if (c->raw != c->out && now - c->since >= (c->raw ? on_ms : off_ms)) c->out = c->raw;
    return c->out;
}

/* ---- the feel ---------------------------------------------------------------------------------------------------------------------- */
/* what the player has put on a trigger, by the game's names */
enum { PTG_DRAIN = 1 /* L2 */, PTG_KINETIC = 2 /* R2 */, PTG_FIRE = 4 /* R1 */, PTG_AIM = 8 /* L1 */ };
enum { PTG_HZ_EMPTY = 6, PTG_HZ_FULL = 22, PTG_HZ_STEPS = 8 };

static inline uint8_t ptg_drain_hz(uint32_t charge)        /* quicker the fuller he is, in 8 steps: a change is a report */
{
    const uint32_t s = charge >= 100u ? PTG_HZ_STEPS - 1u : charge * PTG_HZ_STEPS / 100u;
    return (uint8_t)(PTG_HZ_EMPTY + s * (PTG_HZ_FULL - PTG_HZ_EMPTY) / (PTG_HZ_STEPS - 1u));
}
/* Soft on purpose: nobody has felt it yet. The pad knows strengths 1..8; nothing here goes above 4. */
static inline ptg_effect ptg_feel(uint32_t on_it, const ptg_game* g, int level)
{
    const int full = level > 1;
    ptg_effect e = { PTG_OFF, 0, 0, 0, 0 };
#define PTG_IS(m, f, t, s, h) do { e.mode = (m); e.from = (f); e.to = (t); e.strength = (uint8_t)(s); e.hz = (h); return e; } while (0)
    if ((on_it & PTG_DRAIN) && g->drain)                            PTG_IS(PTG_PULSE, 2, 0, full ? 4 : 2, ptg_drain_hz(g->charge));
    if ((on_it & PTG_KINETIC) && g->kinetic == PTG_KIN_HOLDS)       PTG_IS(PTG_WEIGHT, 2, 0, full ? 4 : 2, 0);
    if ((on_it & PTG_KINETIC) && g->kinetic == PTG_KIN_REACHING)    PTG_IS(PTG_WEIGHT, 2, 0, full ? 2 : 1, 0);
    if ((on_it & PTG_FIRE) && g->gun)                               PTG_IS(PTG_CLICK, 2, 5, full ? 4 : 2, 0);
    if ((on_it & PTG_FIRE))                                         PTG_IS(PTG_CLICK, 2, 5, full ? 2 : 1, 0);
    if ((on_it & PTG_KINETIC) && g->kinetic == PTG_KIN_OWNED)       PTG_IS(PTG_CLICK, 2, 5, full ? 2 : 1, 0);
    if ((on_it & PTG_DRAIN) && g->source)                           PTG_IS(PTG_WEIGHT, 3, 0, full ? 2 : 1, 0);
    if ((on_it & PTG_AIM))                                          PTG_IS(PTG_WEIGHT, 3, 0, full ? 2 : 1, 0);
#undef PTG_IS
    return e;
}

/* ---- one pad: when to send --------------------------------------------------------------------------------------------------------- */
typedef struct {
    ptg_effect on[2];    /* left, right: what the pad has */
    uint8_t known;       /* 0: it may still have something from before (a game that crashed): the first report says all of it */
    uint8_t dead;        /* it does not take reports: left alone */
    uint8_t misses;
    uint32_t next_ms;    /* not before this */
    uint32_t sent;       /* how many */
} ptg_pad;

static inline int ptg_pad_held(const ptg_pad* p) { return !p->dead && p->known && (p->on[0].mode != PTG_OFF || p->on[1].mode != PTG_OFF); }
/* -> 1: want[] is not what the pad has, and it may be sent now. At most 20 a second; letting go never waits, what comes after it does */
static inline int ptg_due(const ptg_pad* p, const ptg_effect want[2], uint32_t now)
{
    if (p->dead) return 0;
    if (p->known && ptg_same(&p->on[0], &want[0]) && ptg_same(&p->on[1], &want[1])) return 0;
    const int let_go = want[0].mode == PTG_OFF && want[1].mode == PTG_OFF;
    return (let_go && !p->misses) || (int32_t)(now - p->next_ms) >= 0;
}
static inline void ptg_sent(ptg_pad* p, const ptg_effect want[2], uint32_t now, int went)
{
    if (!went) {                                             /* three tries, a second apart */
        if (++p->misses >= 3) p->dead = 1;
        p->next_ms = now + 1000u;
        return;
    }
    const uint32_t early = p->sent && (int32_t)(p->next_ms - now) > 0 ? p->next_ms - now : 0u;
    p->on[0] = want[0]; p->on[1] = want[1];
    p->known = 1; p->misses = 0; p->sent++;
    p->next_ms = now + PTG_GAP_MS + early;
}
#endif
