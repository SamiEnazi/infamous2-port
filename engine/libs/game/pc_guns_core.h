/* pc_guns_core.h -- how Cole's guns shoot: the trigger, the bullets, the fence. No game in here, no files, no globals: pc_guns.c
 * keeps one pcg_sim and pc_guns_game.c is its world (rays, enemies, damage). tests/guns/test_pc_guns.c plays it at 30, 60 and 300
 * frames a second and compares.
 *
 * Every rate is in seconds. A frame covers (now - dt, now]; what happens inside it (a second shot, a bullet's third bounce) is worked
 * out at its own moment, in order, so the same trigger gives the same shots at any frame rate.
 *
 *   Zap       straight and at once: from the muzzle to the point under the reticle
 *   Pinball   a ball that flies; at every hit it turns to the nearest enemy it can see, else it bounces off as a ball does
 *   Tripwire  sticks where it hits (to a thing that moves too: it goes with it). Two of them = a fence between them: an enemy who
 *             touches or crosses it is shocked, again every `fence_every` seconds while he is in it
 *
 * What a gun may have beside its plain shot (a number of 0 = it has not):
 *   charge    M16Hz: a pull shoots at once, the trigger held after it loads; let go = one strong shot that jumps from enemy to enemy
 *   ball      ColeRay: a slow ball that goes to the point under the reticle, drags everybody near it to itself and bursts
 *   pierce    Bolt Action: a laser, there at once, through people and thin things
 *   zoom      Bolt Action: aiming looks through a scope
 *
 * Numbers that come in are bounded, directions have length 1 or are none: no NaN, no infinity goes out. */
#ifndef PC_GUNS_CORE_H
#define PC_GUNS_CORE_H
#include "pc_guns.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the numbers of the files ---------------------------------------------------------------------------------------------------- */
typedef struct {
    float rate, tap_rate;           /* shots a second: trigger held / pulled again and again (the most) */
    float autofire;                 /* 1: it goes on while the trigger is held */
    float damage;                   /* health points of a plain hit */
    float energy;                   /* what a shot takes from the meter */
    float spread, spread_move;      /* degrees at most off the reticle: standing / at full run, in the air or riding */
    float range;                    /* cm */
    float push;                     /* cm/s: the blow */
    float head;                     /* a head hit counts so many times */
    float kick;                     /* 0..1: shot_strength */
    float burst;                    /* one pull = so many shots, `rate` apart */
    float charge;                   /* seconds until a held trigger is fully loaded */
    float charge_damage, charge_energy;     /* a full load counts and costs so many times a plain shot */
    float chain, chain_keep, chain_seek;    /* it jumps so many times, keeps that share of its force at each, looks so far for the next (cm) */
    float ball;                     /* cm/s */
    float ball_life, ball_hold;     /* seconds it flies at most, seconds it stands at its end before it bursts */
    float pull_reach, pull, pull_damage;    /* whom it drags (cm), how fast (cm/s), health points a second meanwhile */
    float burst_reach;              /* cm: `damage` in the middle, half of it at the rim */
    float pierce, pierce_keep, thin;        /* people it goes through, the share it keeps each time, how thick a wall may be (cm) */
    float zoom;                     /* times nearer in the scope */
    float kick_body;                /* degrees his shoulders and head go with a kick of 1 (0: the arm and a little of the chest only) */
    float kick_series;              /* 0..1: a shot right after another kicks so much of `kick` */
    float kick_back;                /* seconds until such a kick is over */
} pcg_weapon;
typedef struct {
    float damage, energy;           /* times the weapon's */
    float speed;                    /* cm/s: what is seen (Zap), how it flies (Pinball) */
    float bounces, keep, seek;      /* Pinball: how many, the share of its force it keeps at each, how far it looks for the next (cm) */
    float life, reach, fences;      /* Tripwire: seconds a fence stands, how far apart its ends may be (cm), how many at once */
    float fence_damage, fence_every;        /* health points a shock, seconds between two on the same enemy */
} pcg_bullet;
typedef struct { pcg_weapon w[PC_GUN_COUNT]; pcg_bullet b[PC_BULLET_COUNT]; } pcg_rules;

typedef struct { const char* name; int at; float lo, hi; } pcg_field;
#define PCG_AT(t, f) (int)(offsetof(t, f) / sizeof(float))
static const pcg_field kPcgWeapon[] = {
    { "rate", PCG_AT(pcg_weapon, rate), 0.1f, 60 }, { "tap_rate", PCG_AT(pcg_weapon, tap_rate), 0.1f, 60 }, { "autofire", PCG_AT(pcg_weapon, autofire), 0, 1 },
    { "damage", PCG_AT(pcg_weapon, damage), 0, 100000 }, { "energy", PCG_AT(pcg_weapon, energy), 0, 1000 }, { "spread", PCG_AT(pcg_weapon, spread), 0, 30 },
    { "spread_move", PCG_AT(pcg_weapon, spread_move), 0, 30 }, { "range", PCG_AT(pcg_weapon, range), 100, 50000 }, { "push", PCG_AT(pcg_weapon, push), 0, 10000 },
    { "head", PCG_AT(pcg_weapon, head), 0, 100 }, { "kick", PCG_AT(pcg_weapon, kick), 0, 1 },
    { "burst", PCG_AT(pcg_weapon, burst), 1, 8 }, { "charge", PCG_AT(pcg_weapon, charge), 0, 10 }, { "charge_damage", PCG_AT(pcg_weapon, charge_damage), 1, 100 },
    { "charge_energy", PCG_AT(pcg_weapon, charge_energy), 0, 100 }, { "chain", PCG_AT(pcg_weapon, chain), 0, 12 }, { "chain_keep", PCG_AT(pcg_weapon, chain_keep), 0, 1 },
    { "chain_seek", PCG_AT(pcg_weapon, chain_seek), 0, 20000 }, { "ball", PCG_AT(pcg_weapon, ball), 0, 20000 }, { "ball_life", PCG_AT(pcg_weapon, ball_life), 0.1f, 20 },
    { "ball_hold", PCG_AT(pcg_weapon, ball_hold), 0, 20 }, { "pull_reach", PCG_AT(pcg_weapon, pull_reach), 0, 5000 }, { "pull", PCG_AT(pcg_weapon, pull), 0, 3000 },
    { "pull_damage", PCG_AT(pcg_weapon, pull_damage), 0, 10000 }, { "burst_reach", PCG_AT(pcg_weapon, burst_reach), 1, 5000 }, { "pierce", PCG_AT(pcg_weapon, pierce), 0, 16 },
    { "pierce_keep", PCG_AT(pcg_weapon, pierce_keep), 0, 1 }, { "thin", PCG_AT(pcg_weapon, thin), 0, 200 }, { "zoom", PCG_AT(pcg_weapon, zoom), 1, 12 },
    { "kick_body", PCG_AT(pcg_weapon, kick_body), 0, 8 }, { "kick_series", PCG_AT(pcg_weapon, kick_series), 0, 1 },
    { "kick_back", PCG_AT(pcg_weapon, kick_back), 0.05f, 0.19f }, { 0, 0, 0, 0 } };
static const pcg_field kPcgBullet[] = {
    { "damage", PCG_AT(pcg_bullet, damage), 0, 1000 }, { "energy", PCG_AT(pcg_bullet, energy), 0, 1000 }, { "speed", PCG_AT(pcg_bullet, speed), 500, 1000000 },
    { "bounces", PCG_AT(pcg_bullet, bounces), 0, 16 }, { "keep", PCG_AT(pcg_bullet, keep), 0, 2 }, { "seek", PCG_AT(pcg_bullet, seek), 0, 20000 },
    { "life", PCG_AT(pcg_bullet, life), 0.5f, 600 }, { "reach", PCG_AT(pcg_bullet, reach), 50, 20000 }, { "fences", PCG_AT(pcg_bullet, fences), 1, 8 },
    { "fence_damage", PCG_AT(pcg_bullet, fence_damage), 0, 100000 }, { "fence_every", PCG_AT(pcg_bullet, fence_every), 0.05f, 60 }, { 0, 0, 0, 0 } };
static const char* const kPcgWeaponName[PC_GUN_COUNT] = { "amp", "short_fuse", "m16hz", "coleray", "boltaction" };
static const char* const kPcgBulletName[PC_BULLET_COUNT] = { "zap", "pinball", "tripwire" };

static inline void pcg_defaults(pcg_rules* r)
{
#define PCG_PLAIN .kick_body = 2.5f, .kick_series = 0.5f, .kick_back = 0.1f, .burst = 1, .charge_damage = 1, .charge_energy = 1, .ball_life = 1, .burst_reach = 1, .zoom = 1
    static const pcg_weapon short_fuse = { .rate = 4.5f, .tap_rate = 9, .autofire = 1, .damage = 75, .energy = 1.2f, .spread = 0, .spread_move = 0.5f, .range = 10000, .push = 8000, .head = 2.5f, .kick = 1, PCG_PLAIN };
    static const pcg_weapon m16hz = { .rate = 14, .tap_rate = 5, .autofire = 0, .damage = 45, .energy = 0.7f, .spread = 0.15f, .spread_move = 0.8f, .range = 12000, .push = 6000, .head = 2, .kick = 0.35f, .kick_body = 2.5f, .kick_series = 0.5f, .kick_back = 0.1f,
        .burst = 3, .charge = 0.8f, .charge_damage = 9, .charge_energy = 14, .chain = 4, .chain_keep = 0.85f, .chain_seek = 1500, .ball_life = 1, .burst_reach = 1, .zoom = 1 };
    static const pcg_weapon coleray = { .rate = 1.1f, .tap_rate = 1.1f, .autofire = 0, .damage = 420, .energy = 16, .spread = 0, .spread_move = 0.5f, .range = 8000, .push = 9000, .head = 1, .kick = 0.8f, .kick_body = 2.5f, .kick_series = 0.5f, .kick_back = 0.1f,
        .burst = 1, .charge_damage = 1, .charge_energy = 1, .ball = 1600, .ball_life = 2.5f, .ball_hold = 0.9f, .pull_reach = 900, .pull = 750, .pull_damage = 40, .burst_reach = 650, .zoom = 1 };
    static const pcg_weapon boltaction = { .rate = 0.75f, .tap_rate = 0.75f, .autofire = 0, .damage = 600, .energy = 22, .spread = 0, .spread_move = 0.1f, .range = 20000, .push = 10000, .head = 4, .kick = 1, .kick_body = 2.5f, .kick_series = 0.5f, .kick_back = 0.1f,
        .burst = 1, .charge_damage = 1, .charge_energy = 1, .ball_life = 1, .burst_reach = 1, .pierce = 4, .pierce_keep = 0.85f, .thin = 40, .zoom = 4 };
#undef PCG_PLAIN
    r->w[PC_GUN_AMP] = r->w[PC_GUN_SHORT_FUSE] = short_fuse; r->w[PC_GUN_M16HZ] = m16hz; r->w[PC_GUN_COLERAY] = coleray; r->w[PC_GUN_BOLTACTION] = boltaction;
    static const pcg_bullet b[PC_BULLET_COUNT] = {
        { 1, 1, 30000, 0, 0, 0, 1, 100, 1, 0, 1 },
        { 0.85f, 1.5f, 7000, 4, 0.9f, 2500, 1, 100, 1, 0, 1 },
        { 0.4f, 3, 20000, 0, 0, 0, 14, 2500, 3, 150, 0.5f } };
    memcpy(r->b, b, sizeof b);
}
/* "name = number" lines, # begins a remark. A bad line is said and left out, a number is put inside its bounds. Returns how many
 * were taken; err gets the first thing that is wrong ("" = nothing) */
static inline int pcg_parse(const pcg_field* f, float* to, const char* text, char* err, size_t n_err)
{
    int got = 0, line = 0;
    if (n_err) err[0] = 0;
    while (*text) {
        char l[160]; size_t n = 0;
        while (*text && *text != '\n') { if (n < sizeof l - 1) l[n++] = *text; text++; }
        if (*text) text++;
        l[n] = 0; line++;
        char* h = strchr(l, '#'); if (h) *h = 0;
        char name[40]; float v; int used = 0;
        const char* s = l; while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (!*s) continue;
        if (sscanf(s, "%39[a-z_] = %f%n", name, &v, &used) != 2 || !used || !isfinite(v)) {
            if (n_err && !err[0]) snprintf(err, n_err, "line %d is not \"name = number\"", line);
            continue;
        }
        const pcg_field* k = f; while (k->name && strcmp(k->name, name)) k++;
        if (!k->name) { if (n_err && !err[0]) snprintf(err, n_err, "line %d: no \"%s\" here", line, name); continue; }
        if (v < k->lo || v > k->hi) { if (n_err && !err[0]) snprintf(err, n_err, "line %d: %s goes from %g to %g", line, name, (double)k->lo, (double)k->hi); }
        to[k->at] = v < k->lo ? k->lo : v > k->hi ? k->hi : v;
        got++;
    }
    return got;
}

/* ---- vectors --------------------------------------------------------------------------------------------------------------------- */
static inline float pcg_dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void pcg_sub(float* o, const float* a, const float* b) { for (int k = 0; k < 3; k++) o[k] = a[k] - b[k]; }
static inline void pcg_mad(float* o, const float* a, const float* d, float t) { for (int k = 0; k < 3; k++) o[k] = a[k] + d[k] * t; }
static inline void pcg_lerp(float* o, const float* a, const float* b, float t) { for (int k = 0; k < 3; k++) o[k] = a[k] + (b[k] - a[k]) * t; }
static inline float pcg_len(const float* a) { return sqrtf(pcg_dot(a, a)); }
static inline float pcg_apart(const float* a, const float* b) { float d[3]; pcg_sub(d, a, b); return pcg_len(d); }
static inline int pcg_fine(const float* a) { return fabsf(a[0]) < 1.0e7f && fabsf(a[1]) < 1.0e7f && fabsf(a[2]) < 1.0e7f; }      /* (0 for a NaN) */
/* length 1, or the other one when it has no length. `other` has length 1 */
static inline void pcg_unit(float* v, const float* other)
{
    const float l = pcg_fine(v) ? pcg_len(v) : 0.0f;
    if (l > 1.0e-3f) { for (int k = 0; k < 3; k++) v[k] /= l; } else { const float o[3] = { other[0], other[1], other[2] }; memcpy(v, o, 12); }
}
static inline float pcg_clamp(float v, float lo, float hi) { return v >= lo ? (v <= hi ? v : hi) : lo; }      /* NaN -> lo */
static inline float pcg_random(uint32_t* s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return (float)(*s >> 8) * (1.0f / 16777216.0f); }

/* the nearest two points of two pieces of line; returns their distance, *s = where on the first (0..1) */
static inline float pcg_segments(const float a[3], const float b[3], const float c[3], const float d[3], float* s_out)
{
    float u[3], v[3], w[3];
    pcg_sub(u, b, a); pcg_sub(v, d, c); pcg_sub(w, a, c);
    const float A = pcg_dot(u, u), B = pcg_dot(u, v), C = pcg_dot(v, v), D = pcg_dot(u, w), E = pcg_dot(v, w), det = A * C - B * B;
    float s = det > 1.0e-3f * A * C ? pcg_clamp((B * E - C * D) / det, 0, 1) : 0.0f;      /* (side by side: any) */
    float t = C > 1.0e-6f ? pcg_clamp((B * s + E) / C, 0, 1) : 0.0f;
    s = A > 1.0e-6f ? pcg_clamp((B * t - D) / A, 0, 1) : 0.0f;
    float p[3], q[3];
    pcg_mad(p, a, u, s); pcg_mad(q, c, v, t);
    *s_out = s;
    return pcg_apart(p, q);
}

/* ---- the trigger ----------------------------------------------------------------------------------------------------------------- */
/* A pull while the gun is away for a moment only (or out and not raised yet) waits for it, one of them, so long. soon: it comes at once;
 * can: it shoots now. -> the pulls that count in this frame */
#define PCG_WAIT 1.2
typedef struct { int n; double at; } pcg_wait;
static inline int pcg_wait_step(pcg_wait* w, double now, int pulls, int can, int soon)
{
    if (can) { const int n = pulls > 0 ? pulls : w->n && now - w->at <= PCG_WAIT; w->n = 0; return n; }
    if (!soon) { w->n = 0; return 0; }
    if (pulls > 0) { w->n = 1; w->at = now; }
    return 0;
}
#define PCG_BUFFER 0.15             /* a pull a little too early still counts */
typedef struct { double last, pulled; int waiting, left; } pcg_trigger;     /* last: the moment of the last shot; left: of a burst that runs */
static inline void pcg_trigger_reset(pcg_trigger* g) { g->last = -1.0e9; g->pulled = 0; g->waiting = 0; g->left = 0; }
/* how many shots fall into (now - dt, now]. can = 0: none, and what waits is forgotten */
static inline int pcg_trigger_step(pcg_trigger* g, const pcg_weapon* w, double now, double dt, int pulls, int held, int can)
{
    if (!can) { g->waiting = g->left = 0; return 0; }
    const double from = now - dt, tap = 1.0 / pcg_clamp(w->tap_rate, 0.1f, 60), hold = 1.0 / pcg_clamp(w->rate, 0.1f, 60);
    if (pulls > 0) { g->waiting = pulls < 3 ? pulls : 3; g->pulled = now; }
    int shots = 0;
    while (shots < 8) {
        if (g->left) {
            const double t = g->last + hold > from ? g->last + hold : from;
            if (t > now + 1e-9) break;
            g->last = t; g->left--; shots++;
        } else if (g->waiting) {
            const double t = g->last + tap > from ? g->last + tap : from;
            if (t > now + 1e-9) { if (now - g->pulled > PCG_BUFFER) g->waiting = 0; if (g->waiting) break; continue; }
            g->last = t; g->waiting--; shots++; g->left = (int)pcg_clamp(w->burst, 1, 8) - 1;
        } else if (held && w->autofire > 0.5f) {
            const double t = g->last + hold > from ? g->last + hold : from;
            if (t > now + 1e-9) break;
            g->last = t; shots++;
        } else break;
    }
    return shots;
}

/* A gun that loads: from the moment it can (the pull's own shots go first and do not wait for it). Let go -> how much it is loaded, 0..1,
 * once; 0 = nothing, or too little to count. Away, or no aim: it is lost */
#define PCG_LEAST 0.35f
typedef struct { double since; int on; float level; } pcg_load;
static inline float pcg_load_step(pcg_load* l, const pcg_weapon* w, double now, int pulls, int held, int can)
{
    if (!can || !(w->charge > 0.0f)) { l->on = 0; l->level = 0; return 0; }
    float shot = 0;
    if (l->on) l->level = pcg_clamp((float)((now - l->since) / (double)w->charge), 0, 1);
    if (l->on && (!held || pulls > 0)) { shot = l->level >= PCG_LEAST ? l->level : 0; l->on = 0; l->level = 0; }
    if (!l->on && held) { l->on = 1; l->since = now; l->level = 0; }
    return shot;
}
/* what a shot takes from the meter; load 0: a plain one. And how far a load may count with so much left in it */
static inline float pcg_cost(const pcg_weapon* w, const pcg_bullet* b, float load) { return load > 0.0f ? w->energy * w->charge_energy * load : w->energy * b->energy; }
static inline float pcg_afford(const pcg_weapon* w, float load, float energy)
{
    const float whole = w->energy * w->charge_energy, most = whole > 0.0f ? pcg_clamp(energy / whole, 0, 1) : 1.0f;
    return load <= most ? load : most >= PCG_LEAST ? most : 0;
}
/* the scope: k goes 0 -> 1 while he aims, quickly back. -> how many times nearer, 1 = none; each moment of it looks as long as the others */
static inline float pcg_scope_step(float* k, const pcg_weapon* w, int aiming, double dt)
{
    const float z = pcg_clamp(w->zoom, 1, 12), t = pcg_clamp((float)dt, 0, 1);
    *k = pcg_clamp(aiming && z > 1.0f ? *k + t / 0.16f : *k - t / 0.08f, 0, 1);
    return *k > 0.0f ? expf(*k * *k * (3.0f - 2.0f * *k) * logf(z)) : 1.0f;
}

/* ---- the world the bullets fly in ------------------------------------------------------------------------------------------------ */
typedef struct { float at[3], n[3]; uint32_t object; int enemy, head; } pcg_hit;     /* n: length 1 */
typedef struct { uint32_t key; float at[3]; } pcg_foe;       /* the middle of his body */
#define PCG_FOE_HALF 85.0f          /* his body: so far up and down from there ... */
#define PCG_FOE_WIDE 40.0f          /* ... and so far around */
typedef struct {
    void* user;
    int (*ray)(void* user, const float a[3], const float b[3], uint32_t skip, pcg_hit* h);     /* 1 = something is there. skip: that object is not */
    /* health points taken from it; returns PC_HIT_* */
    int (*hurt)(void* user, uint32_t object, const float from[3], const float at[3], const float n[3], const float dir[3], float points, float push, int weapon, int bullet);
    /* a thing's place and turn (3 rows of 3, then the place); 0 = it does not move, or is gone */
    int (*frame)(void* user, uint32_t object, float m[12]);
    /* somebody is dragged by so much over the ground (never through a wall: then less, or not at all). at: where the middle of his body
     * is now. 0 = he stays. May be 0 itself */
    int (*drag)(void* user, uint32_t object, const float by[3], float at[3]);
} pcg_world;

#define PCG_FOES 64
#define PCG_BALLS 24
#define PCG_MINES 20
#define PCG_FENCES 8
#define PCG_MARKS 24
#define PCG_CHAINS 8
#define PCG_ORBS 6
#define PCG_LATE 32
typedef struct {
    int live, weapon, left, n;      /* left: bounces it has still */
    float p[3], d[3], points, push, range, head;      /* head: only the shot itself, no bounce */
    double t, t_end;                /* when it left p, when it is at the hit */
    pcg_hit h; int hits;            /* what this leg ends at (hits 0: nothing) */
    int bent;                       /* the shot itself came round an edge: p is where it bent */
    uint32_t met[20]; int n_met;
} pcg_ball;
typedef struct { int live, fence; uint32_t shot, object; float at[3], n[3], local[3], local_n[3]; double born, dies; int weapon;
                 int kind; float was[3]; double seen; /* the object it hangs on: what it is, where it was, when */ } pcg_mine;
typedef struct { int live, a, b; uint32_t shot; double born, dies; float was_a[3], was_b[3], points; int weapon;
                 struct { uint32_t key; double next; } mark[PCG_MARKS]; } pcg_fence;
typedef struct { int live, weapon, left, n; float at[3], points, push, keep, seek; double next; uint32_t met[14]; int n_met; } pcg_chain;       /* at: whom it met last, there */
typedef struct {
    int live, weapon, bullet, left, n, wall, held;      /* wall: it ends at one; held: it stands */
    uint32_t shot; float p[3], d[3], end[3], n_[3], points, push;
    int bend, then_got; pcg_hit then; float then_end[3];      /* a shot round an edge: the way after the bend */
    double born, t, t_end, dies;    /* t, t_end: this leg, when it left p, when it is at the end; dies: when it bursts */
    struct { uint32_t key; double look, next; int sees; } mark[PCG_FOES];         /* one for everybody there may be: a man never has two */
} pcg_orb;
typedef struct { pcg_hit h; float from[3], dir[3], points, push; int weapon, bullet, n; uint32_t tracer; double at; } pcg_blow;
typedef struct {
    double now, was; uint32_t next_id, seed;
    uint32_t n_bent, n_cover;       /* shots that went round an edge, that hit his cover */
    int later, n_late; pcg_blow late[PCG_LATE];     /* later: what is hit now is hurt at the next pcg_land (the shot is fired where nobody may be hurt) */
    pc_shot shot[PC_SHOTS_MAX]; double shot_born[PC_SHOTS_MAX]; int n_shot;
    pcg_ball ball[PCG_BALLS]; pcg_mine mine[PCG_MINES]; pcg_fence fence[PCG_FENCES]; int waiting;     /* the mine that waits for its second, + 1 */
    pcg_foe foe[PCG_FOES], foe_was[PCG_FOES]; int n_foe, n_foe_was;
    pcg_chain chain[PCG_CHAINS]; pcg_orb orb[PCG_ORBS];
    uint32_t n_hit, n_down, n_bounce, n_shock, n_sought, n_link, n_drag, n_burst, n_through;        /* counts, for the log and the tests */
} pcg_sim;

static inline void pcg_sim_reset(pcg_sim* s) { const uint32_t id = s->next_id; const double now = s->now; memset(s, 0, sizeof *s); s->next_id = id ? id : 1; s->now = s->was = now; s->seed = 0x2F6E2B1u; }

/* a new entry of the effects' list; the oldest short-lived one goes when it is full */
static inline pc_shot* pcg_emit(pcg_sim* s, int kind, int bullet, int weapon, const float a[3], const float b[3], const float dir[3], float life, double at)
{
    int i = s->n_shot;
    if (i == PC_SHOTS_MAX) {
        for (i = 0; i < PC_SHOTS_MAX - 1; i++) if (s->shot[i].kind != PC_SHOT_MINE && s->shot[i].kind != PC_SHOT_FENCE && s->shot[i].kind != PC_SHOT_BALL) break;
        memmove(&s->shot[i], &s->shot[i + 1], sizeof s->shot[0] * (size_t)(PC_SHOTS_MAX - 1 - i));
        memmove(&s->shot_born[i], &s->shot_born[i + 1], sizeof s->shot_born[0] * (size_t)(PC_SHOTS_MAX - 1 - i));
        i = PC_SHOTS_MAX - 1;
    } else s->n_shot++;
    pc_shot* e = &s->shot[i];
    memset(e, 0, sizeof *e);
    e->id = s->next_id++; if (!s->next_id) s->next_id = 1;
    e->kind = (int16_t)kind; e->bullet = (int16_t)bullet; e->weapon = (int16_t)weapon; e->life = life;
    memcpy(e->a, a, 12); memcpy(e->b, b, 12); memcpy(e->dir, dir, 12);
    s->shot_born[i] = at;
    e->age = (float)(s->now - at) > 0.0f ? (float)(s->now - at) : 0.0f;
    return e;
}
static inline pc_shot* pcg_shot_of(pcg_sim* s, uint32_t id) { for (int i = 0; i < s->n_shot; i++) if (s->shot[i].id == id) return &s->shot[i]; return 0; }

static inline int pcg_strike(pcg_sim* s, const pcg_world* w, const pcg_hit* h, const float from[3], const float dir[3], float points, float push, int weapon, int bullet, int n, double at)
{
    if (s->later) {
        if (s->n_late >= PCG_LATE) return 0;
        pcg_blow* l = &s->late[s->n_late++];
        l->h = *h; memcpy(l->from, from, 12); memcpy(l->dir, dir, 12);
        l->points = points; l->push = push; l->weapon = weapon; l->bullet = bullet; l->n = n; l->tracer = 0; l->at = at;
        return 0;
    }
    int what = PC_HIT_WORLD;
    if (h->object && points > 0.0f) what = w->hurt(w->user, h->object, from, h->at, h->n, dir, points, push, weapon, bullet);
    if (!what) what = PC_HIT_WORLD;
    if (what & PC_HIT_ENEMY) { s->n_hit++; if (h->head) what |= PC_HIT_HEAD; }
    if (what & PC_HIT_DEFEATED) s->n_down++;
    pc_shot* e = pcg_emit(s, PC_SHOT_HIT, bullet, weapon, h->at, h->at, h->n, 0.5f, at);
    e->what = (int16_t)what; e->n = n; e->object = h->object;
    return what;
}

/* what was shot with `later`: now it hits */
static inline void pcg_land(pcg_sim* s, const pcg_world* w)
{
    const int n = s->n_late;
    s->later = 0; s->n_late = 0;
    for (int i = 0; i < n; i++) {
        const pcg_blow l = s->late[i];
        const int what = pcg_strike(s, w, &l.h, l.from, l.dir, l.points, l.push, l.weapon, l.bullet, l.n, l.at);
        pc_shot* e = pcg_shot_of(s, l.tracer); if (e && (e->kind == PC_SHOT_TRACER || e->kind == PC_SHOT_BEAM)) e->what = (int16_t)what;
    }
}

/* ---- the camera comes in ---------------------------------------------------------------------------------------------------------- */
/* Aiming brings the camera over his shoulder. A shot before it is there goes where the ring is at that moment, and then the picture moves
 * on: it looks like a miss. So the first one waits until the camera is nearly there, never longer than PCG_COME */
#define PCG_COME 0.15               /* s */
#define PCG_REST 12.0f              /* pixels of a picture 1280 wide that it still goes, at the ring's distance: near enough */
#define PCG_STILL 0.05              /* s it has to be so slow: it also starts slowly */
typedef struct { int up, there, have; double since, still; float off[3], rest; } pcg_come;
/* up: he aims and the gun is raised. off: the eye seen from him, along the camera's own axes (cm): turning does not change it. px: pixels a
 * cm is at the ring. -> 1 = there */
static inline int pcg_come_step(pcg_come* c, double now, double dt, int up, const float off[3], float px)
{
    if (!up) { memset(c, 0, sizeof *c); return 0; }
    if (!c->up) { c->up = 1; c->since = now; }
    if (dt > 0.0 && pcg_fine(off)) {
        /* it slows down on its way: at this speed for another 0.08 s is about what is left */
        if (c->have) { const float d = pcg_apart(off, c->off) / (float)dt * 0.08f * pcg_clamp(px, 0.0f, 100.0f); c->rest = d; c->still = d < PCG_REST ? c->still + dt : 0; if (c->still >= PCG_STILL - 1e-9) c->there = 1; }
        memcpy(c->off, off, 12); c->have = 1;
    }
    if (now - c->since >= PCG_COME - 1e-9) c->there = 1;
    return c->there;
}

/* ---- where a shot goes ----------------------------------------------------------------------------------------------------------- */
#define PCG_CLEAR 130.0f            /* on a wire: what is so close to the muzzle does not catch the shot (the wire itself) */
typedef struct {
    float muzzle[3], aim[3], ahead[3];      /* ahead: the camera's direction, for an aim point on top of the muzzle */
    pcg_hit under;                  /* what the reticle is on */
    int hits;                       /* 1: `under` is something, aim = its point */
    float wide;                     /* degrees at most off the point */
    float eyes[3]; int has_eyes;    /* Cole's */
    int wire;                       /* he rides or walks on one */
} pcg_aim;
/* from the muzzle to the point under the reticle: what is in between is hit; nothing in between = exactly what the reticle is on.
 * Off the point (spread) = whatever is on that way. Returns 1 = it hits h; end = where it ends */
/* The ring is a promise: what the camera sees there is hit. When something stands between the barrel and it, the shot goes past that if Cole's
 * eyes see the point (lightning may: it bends once, at `via`); when they do not either he stands behind cover, and the cover is hit. A person
 * in the way always catches it */
#define PCG_AGREE 30.0f             /* cm: so near to the point the way is not blocked, it is there */
typedef struct { float out[3], via[3], dir[3], end[3]; int bent, cover; } pcg_way;      /* out: from the barrel; dir: how it arrives */
static inline int pcg_blocked(const pcg_world* w, const float from[3], const float at[3], const pcg_hit* who, pcg_hit* h)     /* 0 free, 1 by the world, 2 by a person; who: the ring is on (himself he is not in the way: his shoulder before his head) */
{
    float d[3]; pcg_sub(d, at, from); const float l = pcg_len(d);
    if (!(l > 25.0f)) return 0;
    float to[3]; pcg_mad(to, from, d, (l - 20.0f) / l);
    if (!w->ray(w->user, from, to, 0, h)) return 0;
    if (h->enemy) return who && who->enemy && who->object == h->object ? 0 : 2;
    return pcg_apart(h->at, at) > PCG_AGREE;
}
static inline int pcg_trace(pcg_sim* s, const pcg_world* w, const pcg_aim* m, float range, pcg_hit* h, pcg_way* y)
{
    memset(y, 0, sizeof *y);
    float d[3]; pcg_sub(d, m->aim, m->muzzle);
    const float far_ = pcg_fine(d) ? pcg_len(d) : 0.0f;
    pcg_unit(d, m->ahead);
    memcpy(y->out, d, 12);
    int exact = m->hits && far_ <= range;
    if (exact && far_ < 30.0f) { memcpy(y->dir, d, 12); *h = m->under; memcpy(y->end, m->aim, 12); return 1; }        /* the muzzle is at it */
    /* the way: from the barrel, else from the eyes */
    float from[3]; memcpy(from, m->muzzle, 12);
    pcg_hit b; memset(&b, 0, sizeof b);
    const pcg_hit* const who = m->hits ? &m->under : 0;
    int in_way = far_ > 30.0f ? pcg_blocked(w, from, m->aim, who, &b) : 0;
    if (in_way == 1 && m->wire && pcg_apart(b.at, from) < PCG_CLEAR && far_ > PCG_CLEAR + 60.0f) {      /* the wire he is on */
        float on[3]; pcg_mad(on, from, d, PCG_CLEAR);
        pcg_hit g; const int again = pcg_blocked(w, on, m->aim, who, &g);
        if (!again || pcg_apart(g.at, on) > 1.0f) { memcpy(from, on, 12); in_way = again; b = g; }
    }
    if (in_way == 1 && m->has_eyes && pcg_fine(m->eyes)) {
        pcg_hit g; const int also = pcg_blocked(w, m->eyes, m->aim, who, &g);
        float u[3]; pcg_sub(u, also == 2 ? g.at : m->aim, m->eyes); const float l = pcg_len(u);
        if (also != 1 && l > 30.0f) {
            pcg_unit(u, m->ahead);
            /* where it bends: on the eyes' way, beside the edge; nearer to him when the barrel does not see that either */
            float r[3]; pcg_sub(r, b.at, m->eyes);
            const float beside = pcg_clamp(pcg_dot(r, u), 15.0f, l - 10.0f);
            for (int k = 0; k < 4; k++) {
                static const float part[4] = { 1.0f, 0.75f, 0.5f, 0.25f };
                pcg_hit x; pcg_mad(y->via, m->eyes, u, beside * part[k]);
                if (pcg_apart(from, y->via) < 1.0f || !w->ray(w->user, from, y->via, 0, &x)) break;
            }
            y->bent = 1; s->n_bent++; memcpy(from, m->eyes, 12); memcpy(d, u, 12); in_way = also; b = g;
        } else { y->cover = 1; s->n_cover++; }
    }
    if (in_way) exact = 0;
    int got;
    if (m->wide > 0.0f) {                   /* beside it, as the gun spreads */
        const float up[3] = { 0, 0, 1 }, side0[3] = { 1, 0, 0 };
        float side[3] = { d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0] };
        pcg_unit(side, side0);
        const float top[3] = { side[1] * d[2] - side[2] * d[1], side[2] * d[0] - side[0] * d[2], side[0] * d[1] - side[1] * d[0] };
        const float r = tanf(m->wide * 0.0174533f) * sqrtf(pcg_random(&s->seed)), a = 6.2831853f * pcg_random(&s->seed);
        pcg_mad(d, d, side, r * cosf(a)); pcg_mad(d, d, top, r * sinf(a));
        pcg_unit(d, m->ahead);
        exact = 0;
    } else if (in_way) { *h = b; memcpy(y->end, b.at, 12); }
    if (exact) { got = 1; *h = m->under; memcpy(y->end, m->aim, 12); }
    else if (in_way && !(m->wide > 0.0f)) got = 1;
    else {
        float to[3]; pcg_mad(to, from, d, range);
        got = w->ray(w->user, from, to, 0, h);
        memcpy(y->end, got ? h->at : to, 12);
    }
    float last[3]; pcg_sub(last, y->end, y->bent ? y->via : m->muzzle); pcg_unit(last, d); memcpy(y->dir, last, 12);
    return got;
}
/* the part of a shot from the barrel to where it bends; returns its length (0: straight), from: where the rest begins */
static inline float pcg_bend(pcg_sim* s, int bullet, int weapon, const pcg_aim* m, const pcg_way* y, float speed, double at, float from[3])
{
    if (!y->bent) { memcpy(from, m->muzzle, 12); return 0.0f; }
    memcpy(from, y->via, 12);
    float d[3]; pcg_sub(d, y->via, m->muzzle); const float l = pcg_len(d); pcg_unit(d, y->out);
    pc_shot* e = pcg_emit(s, PC_SHOT_TRACER, bullet, weapon, m->muzzle, y->via, d, l / speed + 0.2f, at);
    e->speed = speed;
    return l;
}

/* the nearest enemy that can be seen from there within `seek`: not `off` (whom the ray leaves out too), none of `met`; n: only in front of
 * that surface, 0 = all around. h: where on him */
static inline int pcg_next(const pcg_sim* s, const pcg_world* w, const float from[3], const float* n, uint32_t off, uint32_t skip, const uint32_t* met, int n_met, float seek, pcg_hit* h)
{
    int order[PCG_FOES], c = 0; float far_[PCG_FOES];
    for (int i = 0; i < s->n_foe; i++) {
        float d[3]; pcg_sub(d, s->foe[i].at, from);
        const float l = pcg_len(d);
        int was = 0; for (int k = 0; k < n_met; k++) was |= met[k] == s->foe[i].key;
        if (!(l < seek) || l < 20.0f || s->foe[i].key == off || was) continue;
        if (n && pcg_dot(d, n) < 0.0f) continue;
        int k = c++; for (; k > 0 && far_[k - 1] > l; k--) { far_[k] = far_[k - 1]; order[k] = order[k - 1]; }
        far_[k] = l; order[k] = i;
    }
    for (int i = 0; i < c && i < 8; i++) {
        const pcg_foe* f = &s->foe[order[i]];
        const int got = w->ray(w->user, from, f->at, skip, h);
        if (got && h->object != f->key) continue;
        if (!got) {
            const float up[3] = { 0, 0, 1 };
            memset(h, 0, sizeof *h); memcpy(h->at, f->at, 12); h->object = f->key; h->enemy = 1;
            pcg_sub(h->n, from, f->at); pcg_unit(h->n, up);
        }
        return 1;
    }
    return 0;
}

/* ---- Pinball --------------------------------------------------------------------------------------------------------------------- */
static inline void pcg_leg(pcg_sim* s, pcg_ball* b, int got, const float end[3], float speed)
{
    b->hits = got;
    if (!got) memcpy(b->h.at, end, 12);
    const float far_ = pcg_apart(b->p, end), wait = b->t > s->now ? (float)(b->t - s->now) : 0.0f;      /* (it is not there yet) */
    b->range -= far_;
    b->t_end = b->t + (double)(far_ / speed);
    pc_shot* e = pcg_emit(s, PC_SHOT_TRACER, PC_BULLET_PINBALL, b->weapon, b->p, end, b->d, (float)(b->t_end - b->t) + 0.25f + wait, b->t - (double)wait);
    e->n = b->n ? b->n : b->bent; e->start = wait; e->speed = speed; e->what = (int16_t)(!got ? 0 : b->h.enemy ? PC_HIT_ENEMY : PC_HIT_WORLD); e->object = got ? b->h.object : 0;
}
/* the ball is at its hit: strike, then on to the next one. */
static inline void pcg_bounce(pcg_sim* s, const pcg_world* w, const pcg_bullet* r, pcg_ball* b)
{
    if (!b->hits) { b->live = 0; return; }
    pcg_strike(s, w, &b->h, b->p, b->d, !b->n && b->h.head ? b->points * b->head : b->points, b->push, b->weapon, PC_BULLET_PINBALL, b->n, b->t_end);
    const uint32_t off = b->h.object;
    if (b->h.enemy && b->n_met < (int)(sizeof b->met / sizeof b->met[0])) b->met[b->n_met++] = off;
    b->t = b->t_end;
    if (b->left <= 0 || b->range < 50.0f) { b->live = 0; return; }
    b->left--; b->n++; s->n_bounce++;
    b->points *= r->keep; b->push *= r->keep;
    float from[3]; pcg_mad(from, b->h.at, b->h.n, 8.0f);
    const uint32_t skip = b->h.enemy ? off : 0;
    /* the nearest enemy it can see from here, one it has not met, in front of the surface */
    pcg_hit to_him;
    if (pcg_next(s, w, from, b->h.enemy ? 0 : b->h.n, off, skip, b->met, b->n_met, r->seek, &to_him)) {
        float d[3]; pcg_sub(d, to_him.at, from); pcg_unit(d, b->h.n);
        memcpy(b->p, from, 12); memcpy(b->d, d, 12); b->h = to_him; s->n_sought++;
        pcg_leg(s, b, 1, to_him.at, r->speed);
        return;
    }
    float d[3]; const float in = pcg_dot(b->d, b->h.n);          /* nobody: as a ball does */
    if (in < 0.0f) pcg_mad(d, b->d, b->h.n, -2.0f * in); else memcpy(d, b->h.n, 12);
    pcg_unit(d, b->h.n);
    float to[3]; pcg_mad(to, from, d, b->range);
    pcg_hit h; const int got = w->ray(w->user, from, to, skip, &h);
    memcpy(b->p, from, 12); memcpy(b->d, d, 12);
    if (got) b->h = h;
    pcg_leg(s, b, got, got ? h.at : to, r->speed);
}

/* ---- Tripwire -------------------------------------------------------------------------------------------------------------------- */
static inline void pcg_mine_off(pcg_sim* s, int i)
{
    pcg_mine* m = &s->mine[i];
    if (!m->live) return;
    m->live = 0;
    if (s->waiting == i + 1) s->waiting = 0;
    pc_shot* e = pcg_shot_of(s, m->shot); if (e) e->life = e->age;
}
static inline void pcg_fence_off(pcg_sim* s, int i)
{
    pcg_fence* f = &s->fence[i];
    if (!f->live) return;
    f->live = 0;
    pc_shot* e = pcg_shot_of(s, f->shot); if (e) e->life = e->age;
    pcg_mine_off(s, f->a); pcg_mine_off(s, f->b);
}
/* An object may be freed and another one made at its address: another kind, or in another place at once. What goes faster than 40 m/s is not the
 * same one; far things are moved on by the game only every 0.13 s */
static inline void pcg_mine_place(pcg_mine* m, const pcg_world* w, double now)
{
    float t[12];
    const int kind = m->object ? w->frame(w->user, m->object, t) : 0;
    const float dt = pcg_clamp((float)(now - m->seen), 0.0f, 0.25f);
    if (!kind || kind != m->kind || !(pcg_apart(&t[9], m->was) < 50.0f + 4000.0f * (dt + 0.14f))) { m->object = 0; return; }     /* gone: it stays where it was */
    memcpy(m->was, &t[9], 12); m->seen = now;
    for (int k = 0; k < 3; k++) {
        m->at[k] = t[9 + k] + m->local[0] * t[k] + m->local[1] * t[3 + k] + m->local[2] * t[6 + k];
        m->n[k] = m->local_n[0] * t[k] + m->local_n[1] * t[3 + k] + m->local_n[2] * t[6 + k];
    }
    const float up[3] = { 0, 0, 1 }; pcg_unit(m->n, up);
}
static inline void pcg_stick(pcg_sim* s, const pcg_world* w, const pcg_bullet* r, const pcg_hit* h, int weapon, float points)
{
    int i = 0; for (int k = 0; k < PCG_MINES; k++) { if (!s->mine[k].live) { i = k; break; } if (s->mine[k].born < s->mine[i].born) i = k; }
    if (s->mine[i].live) { if (s->mine[i].fence) pcg_fence_off(s, s->mine[i].fence - 1); pcg_mine_off(s, i); }
    pcg_mine* m = &s->mine[i];
    memset(m, 0, sizeof *m);
    m->live = 1; m->weapon = weapon; m->born = s->now; m->dies = s->now + r->life;
    pcg_mad(m->at, h->at, h->n, 3.0f); memcpy(m->n, h->n, 12);
    float t[12];
    const int kind = h->object ? w->frame(w->user, h->object, t) : 0;
    if (kind) {
        m->object = h->object; m->kind = kind; memcpy(m->was, &t[9], 12); m->seen = s->now;
        float d[3]; pcg_sub(d, m->at, &t[9]);
        for (int k = 0; k < 3; k++) { m->local[k] = pcg_dot(d, &t[3 * k]); m->local_n[k] = pcg_dot(m->n, &t[3 * k]); }
    }
    pc_shot* e = pcg_emit(s, PC_SHOT_MINE, PC_BULLET_TRIPWIRE, weapon, m->at, m->at, m->n, r->life, s->now);
    m->shot = e->id; e->object = m->object;
    const int other = s->waiting - 1;
    if (other >= 0 && s->mine[other].live) {
        pcg_mine* o = &s->mine[other];
        float a[3], b[3]; pcg_mad(a, o->at, o->n, 5.0f); pcg_mad(b, m->at, m->n, 5.0f);
        pcg_hit g; const float far_ = pcg_apart(a, b);
        const int wall = far_ > 1.0f && w->ray(w->user, a, b, o->object, &g) && !g.enemy && pcg_apart(g.at, b) > 25.0f;
        if (far_ <= r->reach && far_ > 20.0f && !wall) {
            int live = 0, old = -1, at = -1;
            for (int k = 0; k < PCG_FENCES; k++) { if (s->fence[k].live) { live++; if (old < 0 || s->fence[k].born < s->fence[old].born) old = k; } }
            if (live >= (int)r->fences || live >= PCG_FENCES) pcg_fence_off(s, old);
            for (int k = 0; k < PCG_FENCES && at < 0; k++) if (!s->fence[k].live) at = k;
            pcg_fence* f = &s->fence[at];
            memset(f, 0, sizeof *f);
            f->live = 1; f->a = other; f->b = i; f->born = s->now; f->dies = s->now + r->life; f->points = points; f->weapon = weapon;
            memcpy(f->was_a, o->at, 12); memcpy(f->was_b, m->at, 12);
            o->fence = m->fence = at + 1; o->dies = m->dies = f->dies + 0.01;
            float d[3]; pcg_sub(d, m->at, o->at); pcg_unit(d, o->n);
            pc_shot* x = pcg_emit(s, PC_SHOT_FENCE, PC_BULLET_TRIPWIRE, weapon, o->at, m->at, d, r->life, s->now);
            f->shot = x->id;
            pc_shot* q = pcg_shot_of(s, o->shot); if (q) q->life = (float)(o->dies - o->born);
            s->waiting = 0;
            return;
        }
        /* too far, or a wall between: the new one is the first of the next fence */
    }
    s->waiting = i + 1;
}
/* does his body touch the fence between two moments? Both may move: looked at in steps of half his width */
static inline int pcg_fence_touch(const float a0[3], const float b0[3], const float a1[3], const float b1[3], const float p0[3], const float p1[3], float at[3])
{
    float m = pcg_apart(p0, p1) + (pcg_apart(a0, a1) > pcg_apart(b0, b1) ? pcg_apart(a0, a1) : pcg_apart(b0, b1));
    if (!(m < 2000.0f)) m = 0.0f;                        /* put somewhere else: only where he is now */
    const int n = m > 0.0f ? (int)(m / PCG_FOE_WIDE) + 1 : 1;
    for (int i = 1; i <= n; i++) {
        const float t = (float)i / (float)n;
        float a[3], b[3], p[3], s;
        pcg_lerp(a, a0, a1, t); pcg_lerp(b, b0, b1, t); pcg_lerp(p, p0, p1, t);
        const float lo[3] = { p[0], p[1], p[2] - PCG_FOE_HALF + PCG_FOE_WIDE }, hi[3] = { p[0], p[1], p[2] + PCG_FOE_HALF - PCG_FOE_WIDE };
        if (pcg_segments(a, b, lo, hi, &s) <= PCG_FOE_WIDE + 5.0f) { pcg_lerp(at, a, b, s); return 1; }
    }
    return 0;
}
static inline void pcg_fence_step(pcg_sim* s, const pcg_world* w, const pcg_bullet* r, int i)
{
    pcg_fence* f = &s->fence[i];
    const pcg_mine *A = &s->mine[f->a], *B = &s->mine[f->b];
    if (s->now >= f->dies || !A->live || !B->live || pcg_apart(A->at, B->at) > 1.6f * r->reach) { pcg_fence_off(s, i); return; }
    pc_shot* e = pcg_shot_of(s, f->shot);
    if (e) { memcpy(e->a, A->at, 12); memcpy(e->b, B->at, 12); }
    for (int k = 0; k < s->n_foe; k++) {
        const pcg_foe* p = &s->foe[k];
        if (p->key == A->object || p->key == B->object) continue;        /* it hangs on him */
        const float* was = p->at;
        for (int j = 0; j < s->n_foe_was; j++) if (s->foe_was[j].key == p->key) { was = s->foe_was[j].at; break; }
        float at[3];
        if (!pcg_fence_touch(f->was_a, f->was_b, A->at, B->at, was, p->at, at)) continue;
        int m = -1, oldest = 0;
        for (int j = 0; j < PCG_MARKS; j++) { if (f->mark[j].key == p->key) m = j; if (f->mark[j].next < f->mark[oldest].next) oldest = j; }
        if (m >= 0 && s->now < f->mark[m].next) continue;
        if (m < 0) m = oldest;
        f->mark[m].next = (f->mark[m].key == p->key && s->now - f->mark[m].next < r->fence_every ? f->mark[m].next : s->now) + r->fence_every;
        f->mark[m].key = p->key;
        float d[3]; pcg_sub(d, p->at, was); const float up[3] = { 0, 0, 1 }; pcg_unit(d, up);
        const float n[3] = { -d[0], -d[1], -d[2] };
        const int what = w->hurt(w->user, p->key, at, at, n, d, f->points, 0.0f, f->weapon, PC_BULLET_TRIPWIRE);
        s->n_shock++; if (what & PC_HIT_DEFEATED) s->n_down++;
        pc_shot* z = pcg_emit(s, PC_SHOT_ZAPPED, PC_BULLET_TRIPWIRE, f->weapon, at, p->at, d, 0.4f, s->now);
        z->what = (int16_t)(what ? what : PC_HIT_ENEMY); z->object = p->key;
    }
    memcpy(f->was_a, A->at, 12); memcpy(f->was_b, B->at, 12);
}

/* ---- the loaded shot of the M16Hz ------------------------------------------------------------------------------------------------ */
#define PCG_LINK 0.05               /* seconds from one jump to the next: seen as one bolt that runs on */
static inline void pcg_chain_step(pcg_sim* s, const pcg_world* w, pcg_chain* c)
{
    while (c->live && c->next <= s->now) {
        pcg_hit h; const uint32_t off = c->met[c->n_met - 1];
        if (c->left <= 0 || c->n_met >= (int)(sizeof c->met / sizeof c->met[0]) || !pcg_next(s, w, c->at, 0, off, off, c->met, c->n_met, c->seek, &h)) { c->live = 0; return; }
        const float up[3] = { 0, 0, 1 }; float d[3]; pcg_sub(d, h.at, c->at); pcg_unit(d, up);
        c->left--; c->n++; c->points *= c->keep; c->push *= c->keep; s->n_link++;
        pc_shot* e = pcg_emit(s, PC_SHOT_CHAIN, PC_BULLET_ZAP, c->weapon, c->at, h.at, d, 0.35f, c->next);
        const uint32_t id = e->id; e->n = c->n; e->object = h.object; e->power = pcg_clamp(powf(c->keep, (float)c->n), 0, 1);
        const int what = pcg_strike(s, w, &h, c->at, d, c->points, c->push, c->weapon, PC_BULLET_ZAP, c->n, c->next);
        e = pcg_shot_of(s, id); if (e) e->what = (int16_t)what;
        c->met[c->n_met++] = h.object; memcpy(c->at, h.at, 12);
        c->next += PCG_LINK;
    }
}
/* load: 0..1. Straight and at once whatever the bullet is; from the first enemy it hits it runs on */
static inline void pcg_fire_loaded(pcg_sim* s, const pcg_world* w, const pcg_rules* rules, int weapon, const pcg_aim* aim, float load, double at)
{
    const pcg_weapon* g = &rules->w[weapon];
    load = pcg_clamp(load, 0, 1);
    pcg_hit h; pcg_way y; float dir[3], end[3]; memset(&h, 0, sizeof h);
    const int got = pcg_trace(s, w, aim, g->range, &h, &y); memcpy(dir, y.dir, 12); memcpy(end, y.end, 12);
    const float points = g->damage * (1.0f + (g->charge_damage - 1.0f) * load), speed = rules->b[PC_BULLET_ZAP].speed;
    pc_shot* e = pcg_emit(s, PC_SHOT_FLASH, PC_BULLET_ZAP, weapon, aim->muzzle, aim->muzzle, y.out, 0.2f, at); e->power = load;
    float from[3]; const float first = pcg_bend(s, PC_BULLET_ZAP, weapon, aim, &y, speed, at, from); if (y.bent) s->shot[s->n_shot - 1].power = load;
    e = pcg_emit(s, PC_SHOT_TRACER, PC_BULLET_ZAP, weapon, from, end, dir, (first + pcg_apart(from, end)) / speed + 0.3f, at);
    const uint32_t id = e->id; e->speed = speed; e->n = y.bent; e->start = first / speed; e->object = h.object; e->power = load;
    if (!got) return;
    const int what = pcg_strike(s, w, &h, aim->muzzle, dir, h.head ? points * g->head : points, g->push, weapon, PC_BULLET_ZAP, 0, at);
    if (s->later && s->n_late) s->late[s->n_late - 1].tracer = id;
    e = pcg_shot_of(s, id); if (e) e->what = (int16_t)what;
    const int left = (int)(g->chain * load + 0.5f);
    if (!h.enemy || left <= 0) return;
    int i = 0; for (int k = 0; k < PCG_CHAINS; k++) { if (!s->chain[k].live) { i = k; break; } if (s->chain[k].next < s->chain[i].next) i = k; }
    pcg_chain* c = &s->chain[i];
    memset(c, 0, sizeof *c);
    c->live = 1; c->weapon = weapon; c->left = left; c->points = points; c->push = g->push; c->keep = g->chain_keep; c->seek = g->chain_seek;
    memcpy(c->at, h.at, 12); c->met[0] = h.object; c->n_met = 1; c->next = at + PCG_LINK;
}

/* ---- the laser of the Bolt Action ------------------------------------------------------------------------------------------------ */
/* is the wall at h thinner than `thin`? Looked at from behind: a face there on the way back = where the laser comes out. Nothing there: it is
 * inside something thick (or a sheet without a back, which cannot be told from that: it holds) */
static inline int pcg_thin(const pcg_world* w, const pcg_hit* h, const float dir[3], float thin, float out[3])
{
    if (!(thin > 1.0f)) return 0;
    float a[3], b[3]; pcg_mad(a, h->at, dir, thin); pcg_mad(b, h->at, dir, 1.0f);
    pcg_hit g; uint32_t skip = 0;
    for (int i = 0; i < 3; i++) {
        if (!w->ray(w->user, a, b, skip, &g)) return 0;
        if (!g.enemy) { pcg_mad(out, g.at, dir, 1.0f); return 1; }
        skip = g.object;                                 /* somebody leans on it */
    }
    return 0;
}
#define PCG_WALLS 4
static inline void pcg_laser(pcg_sim* s, const pcg_world* w, const pcg_rules* rules, int weapon, int bullet, const pcg_aim* aim, double at)
{
    const pcg_weapon* g = &rules->w[weapon]; const pcg_bullet* r = &rules->b[bullet];
    pcg_hit h; pcg_way y; float dir[3], end[3]; memset(&h, 0, sizeof h);
    int got = pcg_trace(s, w, aim, g->range, &h, &y); memcpy(dir, y.dir, 12); memcpy(end, y.end, 12);
    pc_shot* e = pcg_emit(s, PC_SHOT_FLASH, bullet, weapon, aim->muzzle, aim->muzzle, y.out, 0.25f, at); e->power = 1;
    float points = g->damage * r->damage, push = g->push, range = g->range, start[3], p[3];
    uint32_t met[24]; int n_met = 0, people = (int)g->pierce, walls = 0, legs = bullet == PC_BULLET_PINBALL ? (int)r->bounces : 0;
    memcpy(start, aim->muzzle, 12);
    if (y.bent) {                                       /* round an edge first */
        float d[3]; pcg_sub(d, y.via, start); pcg_unit(d, y.out);
        e = pcg_emit(s, PC_SHOT_BEAM, bullet, weapon, start, y.via, d, 0.4f, at); e->power = 1;
        range -= pcg_apart(start, y.via); memcpy(start, y.via, 12);
    }
    memcpy(p, start, 12);
    for (int leg = 0; leg < 17; leg++) {
        int held = 0, what = 0;                         /* held: something stopped it, h */
        e = pcg_emit(s, PC_SHOT_BEAM, bullet, weapon, start, end, dir, 0.4f, at);
        const uint32_t id = e->id; e->n = leg + y.bent; e->power = 1; const int late = s->n_late;
        for (int k = 0; k < 40; k++) {
            if (!got) { pcg_mad(end, p, dir, range); break; }
            range -= pcg_apart(p, h.at); memcpy(end, h.at, 12);
            uint32_t skip = 0; int again = 0;
            for (int i = 0; i < n_met; i++) again |= h.object && met[i] == h.object;
            if (!again) {
                what = pcg_strike(s, w, &h, start, dir, h.head ? points * g->head : points, push, weapon, bullet, leg, at);
                if (h.object && n_met < 24) met[n_met++] = h.object;
            }
            if (h.enemy) {
                if (!again && people-- <= 0) { held = 1; break; }
                skip = h.object; pcg_mad(p, h.at, dir, 5.0f);
            } else {
                if (walls >= PCG_WALLS || !pcg_thin(w, &h, dir, g->thin, p)) { held = 1; break; }
                walls++;
            }
            if (!again) { points *= g->pierce_keep; push *= g->pierce_keep; s->n_through++; }
            range -= pcg_apart(p, h.at);
            if (range < 50.0f) break;
            float to[3]; pcg_mad(to, p, dir, range);
            got = w->ray(w->user, p, to, skip, &h);
        }
        for (int k = late; k < s->n_late; k++) s->late[k].tracer = id;
        e = pcg_shot_of(s, id); if (e) { memcpy(e->b, end, 12); e->what = (int16_t)what; e->object = held ? h.object : 0; }
        if (!held) return;
        if (bullet == PC_BULLET_TRIPWIRE) { pcg_stick(s, w, r, &h, weapon, g->damage > 0.0f ? r->fence_damage : 0.0f); return; }
        if (legs-- <= 0 || range < 50.0f) return;
        /* Pinball: on from the wall, to the next enemy or as light does */
        float d[3]; const float in = pcg_dot(dir, h.n);
        pcg_mad(p, h.at, h.n, 8.0f); points *= r->keep; push *= r->keep; s->n_bounce++;
        const uint32_t off = h.enemy ? h.object : 0;
        pcg_hit to_him;
        if (pcg_next(s, w, p, h.enemy ? 0 : h.n, off, off, met, n_met, r->seek, &to_him)) { pcg_sub(d, to_him.at, p); s->n_sought++; }
        else if (in < 0.0f) pcg_mad(d, dir, h.n, -2.0f * in); else memcpy(d, h.n, 12);
        pcg_unit(d, h.n); memcpy(dir, d, 12); memcpy(start, p, 12);
        float to[3]; pcg_mad(to, p, dir, range);
        got = w->ray(w->user, p, to, off, &h);
    }
}

/* ---- the ball of the ColeRay ----------------------------------------------------------------------------------------------------- */
#define PCG_TICK 0.25               /* seconds between two small shocks of the same man while he is dragged */
#define PCG_LOOK 0.2                /* ... between two looks whether a wall is between */
#define PCG_CORE 50.0f              /* cm: nobody is dragged nearer */
static inline void pcg_orb_leg(pcg_orb* o, int got, const pcg_hit* h, const float end[3], float speed)
{
    o->wall = got && !h->enemy;
    memcpy(o->end, end, 12); memcpy(o->n_, o->d, 12);
    const float room = pcg_apart(o->p, end);
    if (o->wall) { memcpy(o->n_, h->n, 12); pcg_mad(o->end, end, h->n, room < 60.0f ? room * 0.5f : 30.0f); }     /* it has a size */
    pcg_sub(o->d, o->end, o->p); pcg_unit(o->d, o->n_);
    o->t_end = o->t + (double)(pcg_apart(o->p, o->end) / speed);
}
static inline void pcg_throw(pcg_sim* s, const pcg_world* w, const pcg_rules* rules, int weapon, int bullet, const pcg_aim* aim, double at)
{
    const pcg_weapon* g = &rules->w[weapon]; const pcg_bullet* r = &rules->b[bullet];
    pcg_hit h; pcg_way y; memset(&h, 0, sizeof h);
    const int got = pcg_trace(s, w, aim, g->range, &h, &y);
    pc_shot* e = pcg_emit(s, PC_SHOT_FLASH, bullet, weapon, aim->muzzle, aim->muzzle, y.out, 0.25f, at); e->power = 1;
    int i = 0; for (int k = 0; k < PCG_ORBS; k++) { if (!s->orb[k].live) { i = k; break; } if (s->orb[k].dies < s->orb[i].dies) i = k; }
    pcg_orb* o = &s->orb[i];
    if (o->live) { e = pcg_shot_of(s, o->shot); if (e) e->life = e->age; }
    memset(o, 0, sizeof *o);
    o->live = 1; o->weapon = weapon; o->bullet = bullet; o->left = bullet == PC_BULLET_PINBALL ? (int)r->bounces : 0; o->points = g->damage * r->damage; o->push = g->push;
    o->born = o->t = at; o->dies = at + (double)g->ball_life; memcpy(o->p, aim->muzzle, 12); memcpy(o->d, y.dir, 12);
    if (y.bent) { o->bend = 1; o->then_got = got; o->then = h; memcpy(o->then_end, y.end, 12); pcg_orb_leg(o, 0, &h, y.via, g->ball); }      /* round an edge first */
    else pcg_orb_leg(o, got, &h, y.end, g->ball);
    e = pcg_emit(s, PC_SHOT_BALL, bullet, weapon, aim->muzzle, o->end, o->d, g->ball_life + g->ball_hold + 1.0f, at);
    o->shot = e->id; e->speed = g->ball; e->size = g->pull_reach;
}
static inline void pcg_orb_step(pcg_sim* s, const pcg_world* w, const pcg_rules* rules, pcg_orb* o)
{
    const pcg_weapon* g = &rules->w[o->weapon]; const pcg_bullet* r = &rules->b[o->bullet];
    const double from = o->born > s->was ? o->born : s->was;
    for (int k = 0; k < 20 && !o->held && o->t_end <= s->now && o->t_end < o->dies; k++) {
        if (o->bend) { o->bend = 0; memcpy(o->p, o->end, 12); o->t = o->t_end; pcg_orb_leg(o, o->then_got, &o->then, o->then_end, g->ball); continue; }
        if (!(o->wall && o->left > 0)) {                /* it stays here, and then bursts */
            o->held = 1; o->dies = o->t_end + (double)(g->ball_hold * (o->bullet == PC_BULLET_TRIPWIRE ? 4.0f : 1.0f));
            memcpy(o->p, o->end, 12); o->t = o->t_end;
            break;
        }
        o->left--; o->n++; s->n_bounce++;
        float d[3], n[3]; const float in = pcg_dot(o->d, o->n_); memcpy(n, o->n_, 12);
        memcpy(o->p, o->end, 12); o->t = o->t_end;
        pcg_hit h; memset(&h, 0, sizeof h); int got;
        if (pcg_next(s, w, o->p, n, 0, 0, 0, 0, r->seek, &h)) { pcg_sub(d, h.at, o->p); got = 1; s->n_sought++; pcg_unit(d, n); memcpy(o->d, d, 12); }
        else {
            if (in < 0.0f) pcg_mad(d, o->d, n, -2.0f * in); else memcpy(d, n, 12);
            pcg_unit(d, n); memcpy(o->d, d, 12);
            float to[3]; pcg_mad(to, o->p, d, g->range);
            got = w->ray(w->user, o->p, to, 0, &h); if (!got) memcpy(h.at, to, 12);
        }
        pcg_orb_leg(o, got, &h, h.at, g->ball);
    }
    const double t = s->now < o->dies ? s->now : o->dies;
    float at[3]; if (o->held) memcpy(at, o->end, 12); else pcg_mad(at, o->p, o->d, pcg_clamp((float)(t - o->t), 0, 60) * g->ball);
    const float step = g->pull * pcg_clamp((float)(t - from), 0, 0.25f);
    pc_shot* e = pcg_shot_of(s, o->shot);
    if (e) { memcpy(e->a, at, 12); memcpy(e->b, o->end, 12); memcpy(e->dir, o->d, 12); e->n = o->n; e->what = (int16_t)(o->held ? PC_HIT_WORLD : 0); e->power = o->held ? pcg_clamp(1.0f - (float)(o->dies - t) / (g->ball_hold > 0.01f ? g->ball_hold : 0.01f), 0, 1) : 0; }
    for (int k = 0; k < s->n_foe; k++) {
        pcg_foe* f = &s->foe[k];
        float d[3]; pcg_sub(d, at, f->at);
        const float far_ = pcg_len(d);
        if (!(far_ <= g->pull_reach)) continue;
        int m = -1, old = 0;
        for (int j = 0; j < PCG_FOES; j++) { if (o->mark[j].key == f->key) m = j; if (o->mark[j].look < o->mark[old].look) old = j; }
        if (m < 0) { m = old; o->mark[m].key = f->key; o->mark[m].look = 0; o->mark[m].next = s->now; o->mark[m].sees = 0; }
        if (s->now >= o->mark[m].look) {
            pcg_hit h; o->mark[m].look = s->now + PCG_LOOK;
            o->mark[m].sees = !w->ray(w->user, at, f->at, 0, &h) || h.enemy;        /* (another man between is no wall) */
        }
        if (!o->mark[m].sees) continue;
        const float up[3] = { 0, 0, 1 }, flat = sqrtf(d[0] * d[0] + d[1] * d[1]), go = flat - PCG_CORE < step ? flat - PCG_CORE : step;
        if (go > 0.0f && w->drag) {
            const float by[3] = { d[0] / flat * go, d[1] / flat * go, 0 };
            float now_at[3];
            if (w->drag(w->user, f->key, by, now_at) && pcg_fine(now_at)) { memcpy(f->at, now_at, 12); s->n_drag++; }
        }
        if (s->now < o->dies && s->now >= o->mark[m].next && g->pull_damage > 0.0f) {
            o->mark[m].next = (s->now - o->mark[m].next < PCG_TICK ? o->mark[m].next : s->now) + PCG_TICK;
            pcg_unit(d, up); const float n[3] = { -d[0], -d[1], -d[2] };
            const uint32_t key = f->key; float where[3]; memcpy(where, f->at, 12);
            const int what = w->hurt(w->user, key, where, where, n, d, g->pull_damage * (float)PCG_TICK, g->pull, o->weapon, o->bullet);
            s->n_shock++; if (what & PC_HIT_DEFEATED) s->n_down++;
            pc_shot* z = pcg_emit(s, PC_SHOT_ZAPPED, o->bullet, o->weapon, where, at, d, 0.3f, s->now);
            z->what = (int16_t)(what ? what : PC_HIT_ENEMY); z->object = key;
        }
    }
    if (s->now < o->dies) return;
    /* it bursts: everybody near and in sight of it is thrown away from it */
    o->live = 0; s->n_burst++;
    e = pcg_shot_of(s, o->shot); if (e) e->life = e->age;
    const float up[3] = { 0, 0, 1 };
    e = pcg_emit(s, PC_SHOT_BURST, o->bullet, o->weapon, at, at, o->wall ? o->n_ : up, 0.7f, o->dies); e->size = g->burst_reach; e->power = 1;
    for (int k = 0; k < s->n_foe; k++) {
        const pcg_foe f = s->foe[k];
        float d[3]; pcg_sub(d, f.at, at);
        const float far_ = pcg_len(d);
        if (!(far_ <= g->burst_reach)) continue;
        pcg_hit h;
        if (far_ > 5.0f && w->ray(w->user, at, f.at, 0, &h) && !h.enemy) continue;
        pcg_unit(d, up); d[2] += 0.35f; pcg_unit(d, up);
        memset(&h, 0, sizeof h); memcpy(h.at, f.at, 12); for (int j = 0; j < 3; j++) h.n[j] = -d[j];
        h.object = f.key; h.enemy = 1;
        const float share = 1.0f - 0.5f * far_ / g->burst_reach;
        pcg_strike(s, w, &h, at, d, o->points * share, o->push * share, o->weapon, o->bullet, o->n, o->dies);
    }
}

/* ---- the sim --------------------------------------------------------------------------------------------------------------------- */
/* one shot, at the moment `at` (inside this frame) */
static inline void pcg_fire(pcg_sim* s, const pcg_world* w, const pcg_rules* rules, int weapon, int bullet, const pcg_aim* aim, double at)
{
    const pcg_weapon* g = &rules->w[weapon];
    const pcg_bullet* r = &rules->b[bullet];
    if (g->ball > 0.0f) { pcg_throw(s, w, rules, weapon, bullet, aim, at); return; }
    if (g->pierce > 0.0f) { pcg_laser(s, w, rules, weapon, bullet, aim, at); return; }
    pcg_hit h; pcg_way y;
    memset(&h, 0, sizeof h);
    const int got = pcg_trace(s, w, aim, g->range, &h, &y);
    const float* const dir = y.dir; const float* const end = y.end;
    const float points = g->damage * r->damage;
    pc_shot* e = pcg_emit(s, PC_SHOT_FLASH, bullet, weapon, aim->muzzle, aim->muzzle, y.out, 0.12f, at);
    float from[3]; const float first = pcg_bend(s, bullet, weapon, aim, &y, r->speed, at, from);
    if (bullet == PC_BULLET_PINBALL) {
        int i = 0; for (int k = 0; k < PCG_BALLS; k++) { if (!s->ball[k].live) { i = k; break; } if (s->ball[k].t < s->ball[i].t) i = k; }
        pcg_ball* b = &s->ball[i];
        memset(b, 0, sizeof *b); b->head = g->head;
        b->live = 1; b->weapon = weapon; b->left = (int)r->bounces; b->points = points; b->push = g->push; b->range = g->range - first; b->t = at + (double)(first / r->speed); b->bent = y.bent;
        memcpy(b->p, from, 12); memcpy(b->d, dir, 12); b->h = h;
        pcg_leg(s, b, got, end, r->speed);
        return;
    }
    const float far_ = first + pcg_apart(from, end);
    e = pcg_emit(s, PC_SHOT_TRACER, bullet, weapon, from, end, dir, far_ / r->speed + 0.2f, at);
    e->speed = r->speed; e->object = h.object; e->n = y.bent; e->start = first / r->speed;
    const uint32_t tracer = e->id;
    if (!got) return;
    const int what = pcg_strike(s, w, &h, aim->muzzle, dir, h.head ? points * g->head : points, g->push, weapon, bullet, 0, at);
    if (s->later && s->n_late) s->late[s->n_late - 1].tracer = tracer;
    e = pcg_shot_of(s, tracer); if (e && e->kind == PC_SHOT_TRACER) e->what = (int16_t)what;
    if (bullet == PC_BULLET_TRIPWIRE) pcg_stick(s, w, r, &h, weapon, g->damage > 0.0f ? r->fence_damage : 0.0f);
}
/* the frame's new moment, before its shots; foes = the enemies now */
static inline void pcg_begin(pcg_sim* s, double now, const pcg_foe* foe, int n)
{
    s->was = s->now > 0.0 && s->now < now ? s->now : now; s->now = now;
    memcpy(s->foe_was, s->foe, sizeof s->foe[0] * (size_t)s->n_foe); s->n_foe_was = s->n_foe;
    s->n_foe = n < PCG_FOES ? n : PCG_FOES;
    memcpy(s->foe, foe, sizeof *foe * (size_t)s->n_foe);
}
static inline void pcg_step(pcg_sim* s, const pcg_world* w, const pcg_rules* rules)
{
    const pcg_bullet* p = &rules->b[PC_BULLET_PINBALL];
    for (int i = 0; i < PCG_BALLS; i++)
        for (int k = 0; k < 20 && s->ball[i].live && s->ball[i].t_end <= s->now; k++) pcg_bounce(s, w, p, &s->ball[i]);
    for (int i = 0; i < PCG_CHAINS; i++) if (s->chain[i].live) pcg_chain_step(s, w, &s->chain[i]);
    for (int i = 0; i < PCG_ORBS; i++) if (s->orb[i].live) pcg_orb_step(s, w, rules, &s->orb[i]);
    for (int i = 0; i < PCG_MINES; i++) if (s->mine[i].live) {
        if (s->now >= s->mine[i].dies) { if (s->mine[i].fence) pcg_fence_off(s, s->mine[i].fence - 1); pcg_mine_off(s, i); continue; }
        pcg_mine_place(&s->mine[i], w, s->now);
        pc_shot* e = pcg_shot_of(s, s->mine[i].shot);
        if (e) { memcpy(e->a, s->mine[i].at, 12); memcpy(e->b, e->a, 12); memcpy(e->dir, s->mine[i].n, 12); }
    }
    for (int i = 0; i < PCG_FENCES; i++) if (s->fence[i].live) pcg_fence_step(s, w, &rules->b[PC_BULLET_TRIPWIRE], i);
    int n = 0;
    for (int i = 0; i < s->n_shot; i++) {
        pc_shot* e = &s->shot[i];
        e->age = (float)(s->now - s->shot_born[i]); if (!(e->age >= 0.0f)) e->age = 0.0f;
        if (e->age >= e->life) continue;
        if (n != i) { s->shot[n] = *e; s->shot_born[n] = s->shot_born[i]; }
        n++;
    }
    s->n_shot = n;
}
/* something for the main thread to do? (nothing flies, stands or fades) */
static inline int pcg_busy(const pcg_sim* s)
{
    if (s->n_shot) return 1;
    for (int i = 0; i < PCG_BALLS; i++) if (s->ball[i].live) return 1;
    for (int i = 0; i < PCG_MINES; i++) if (s->mine[i].live) return 1;
    for (int i = 0; i < PCG_CHAINS; i++) if (s->chain[i].live) return 1;
    for (int i = 0; i < PCG_ORBS; i++) if (s->orb[i].live) return 1;
    return 0;
}
#endif
