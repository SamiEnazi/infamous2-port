/*
 * inf2_script.c -- the script host: events in, checked calls out, one bad script off (inf2_script.h; docs/SCRIPTING.md).
 *
 * Threads: hooks may queue events from any guest thread (s_q, a spin lock held for a few stores). Files are read and
 * compiled on a short-lived loader thread, one per change of the list, so turning a mod on never reads the disk on the
 * game's main thread. Everything else runs in inf2_script_tick() on the main thread.
 *
 * Test knobs (not for players):
 *   PS3_SCRIPT=0                   no scripts at all
 *   PS3_SCRIPT_FILES=<a.lua;b.lua> run these files without a mod around them
 *   PS3_SCRIPT_SELFTEST=1          the built-in self-test (inf2_script_test.c)
 *   PS3_SCRIPT_LOG=1               log every event (not tick)
 */
#include "inf2_script.h"
#include "../../include/ps3emu/ps3_game_mods.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* The mods side (runtime/ppu/ppu_fs_mods.h; the branch feat/mod-kit). Optional at link time: a build without it runs no mod
 * scripts. Both strings of ps3_game_mods_scripts stay valid for the session. */
int      ps3_game_mods_scripts(int i, const char** mod, const char** path);
unsigned ps3_game_mods_scripts_gen(void);
void     ps3_game_mods_script_note(const char* mod, const char* text);
int      inf2_none_scripts(int i, const char** mod, const char** path) { (void)i; (void)mod; (void)path; return 0; }
unsigned inf2_none_scripts_gen(void) { return 0; }
void     inf2_none_script_note(const char* mod, const char* text) { (void)mod; (void)text; }
#ifdef _WIN32
#pragma comment(linker, "/alternatename:ps3_game_mods_scripts=inf2_none_scripts")
#pragma comment(linker, "/alternatename:ps3_game_mods_scripts_gen=inf2_none_scripts_gen")
#pragma comment(linker, "/alternatename:ps3_game_mods_script_note=inf2_none_script_note")
#define mods_scripts ps3_game_mods_scripts
#define mods_scripts_gen ps3_game_mods_scripts_gen
#define mods_script_note ps3_game_mods_script_note
#else
#pragma weak ps3_game_mods_scripts
#pragma weak ps3_game_mods_scripts_gen
#pragma weak ps3_game_mods_script_note
#define mods_scripts (ps3_game_mods_scripts ? ps3_game_mods_scripts : inf2_none_scripts)
#define mods_scripts_gen (ps3_game_mods_scripts_gen ? ps3_game_mods_scripts_gen : inf2_none_scripts_gen)
#define mods_script_note (ps3_game_mods_script_note ? ps3_game_mods_script_note : inf2_none_script_note)
#endif

#define N(a) (int)(sizeof(a) / sizeof((a)[0]))
#define MAX_SCRIPTS 32
#define MAX_OPTS 48
#define MAX_FILE (1024 * 1024)

const inf2_ev_desc inf2_ev_descs[INF2_EV_COUNT] = {
    [INF2_EV_TICK]    = { "tick",           { { "dt", 'n' } } },
    [INF2_EV_SPAWNED] = { "spawned",        { { "respawn", 'b' } } },
    [INF2_EV_DIED]    = { "died",           { { 0 } } },
    [INF2_EV_DAMAGED] = { "damaged",        { { "amount", 'n' }, { "health", 'n' } } },
    [INF2_EV_HEALED]  = { "healed",         { { "amount", 'n' }, { "health", 'n' } } },
    [INF2_EV_HIT]     = { "hit",            { { "amount", 'n' }, { "health", 'n' }, { "melee", 'b' }, { "civilian", 'b' } } },
    [INF2_EV_DEFEATED] = { "defeated",      { { "by_player", 'b' }, { "civilian", 'b' }, { "kind", 'n' } } },
    [INF2_EV_JUMPED]  = { "jumped",         { { 0 } } },
    [INF2_EV_LANDED]  = { "landed",         { { "air_time", 'n' }, { "height", 'n' }, { "speed", 'n' } } },
    [INF2_EV_POWER_USED] = { "power_used",  { { "power", 'n' } } },
    [INF2_EV_KARMA]   = { "karma_changed",  { { "old", 'n' }, { "new", 'n' } } },
    [INF2_EV_XP]      = { "xp_changed",     { { "old", 'n' }, { "new", 'n' } } },
    [INF2_EV_POWER]   = { "power_changed",  { { "power", 'n' }, { "owned", 'b' } } },
    [INF2_EV_ENERGY]  = { "energy_spent",   { { "amount", 'n' }, { "energy", 'n' } } },
    [INF2_EV_MISSION_STARTED]  = { "mission_started",  { { "retry", 'b' } } },
    [INF2_EV_MISSION_FINISHED] = { "mission_finished", { { 0 } } },
    [INF2_EV_MISSION_FAILED]   = { "mission_failed",   { { "abandoned", 'b' } } },
    [INF2_EV_CHECKPOINT]       = { "checkpoint",       { { 0 } } },
    [INF2_EV_PICKUP]           = { "pickup",           { { "kind", 'n' } } },
};

struct inf2_script {
    const inf2_script_lang* lang;
    void* inst;
    char mod[128], file[200], path[640];
    uint32_t hash;                     /* of the file's text */
    uint32_t want;                     /* events it listens to */
    int started, off, builtin;
    int n_opt;
    struct { char id[64]; int picked; } opt[MAX_OPTS];
    char err[400];                     /* the loader's: it could not be read or compiled */
    /* limits, main thread */
    int heavy, log_n, log_dropped;
    double log_t, msg_t;
    double slow_s; int slow_n, slow_said, slow_over;   /* its time in the last SLOW_N frames; how often in a row that was over SLOW_MS */
};

/* A script inside every single limit can still eat most of each frame: over SLOW_MS a frame for two lots of SLOW_N frames, off. */
#ifndef SLOW_N
#define SLOW_N 300
#endif
#define SLOW_MS 8.0

volatile uint32_t g_inf2_script_mask;
static volatile uint32_t s_live;                 /* the tick has something to do */
static const inf2_script_game* s_game;
static inf2_script* s_run[MAX_SCRIPTS];
static int s_n;
static int s_in_tick, s_log_ev, s_enabled = -1;
static double s_last, s_play;                    /* the last tick; seconds of play */

static double now_s(void)
{
#ifdef _WIN32
    static double k;
    LARGE_INTEGER q;
    if (k == 0.0) { QueryPerformanceFrequency(&q); k = 1.0 / (double)q.QuadPart; }
    QueryPerformanceCounter(&q);
    return (double)q.QuadPart * k;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
#endif
}
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

void inf2_script_set_game(const inf2_script_game* g) { s_game = g; }
const char* inf2_script_mod(const inf2_script* s) { return s->mod; }
void inf2_script_listen(inf2_script* s, int ev) { if (ev >= 0 && ev < INF2_EV_COUNT) s->want |= INF2_EVM(ev); }

void inf2_script_log(inf2_script* s, const char* text)
{
    const double t = now_s();
    if (t - s->log_t >= 1.0) {
        if (s->log_dropped) fprintf(stderr, "[script] %s: (%d more lines not shown: 20 a second at most)\n", s->mod, s->log_dropped);
        s->log_t = t; s->log_n = 0; s->log_dropped = 0;
    }
    if (s->log_n >= 20) { s->log_dropped++; return; }
    s->log_n++;
    char b[500];
    int n = 0;
    for (; text[n] && n < (int)sizeof b - 1; n++) b[n] = (unsigned char)text[n] < 32 ? ' ' : text[n];
    b[n] = 0;
    fprintf(stderr, "[script] %s: %s\n", s->mod, b);
}

/* ---- events: the queue -------------------------------------------------------------------------------------- */
#define QN 128
static inf2_event s_q[QN];
static int s_qn;
static long s_qlost;
static volatile char s_qlock;
static double s_heal_sum, s_heal_hp, s_heal_t;   /* healing is gathered: regeneration is a little every frame */
static double s_dmg_sum, s_dmg_hp, s_dmg_t;      /* and damage within 0.1 s: drowning and fire do the same */
static int s_saw_zero;                           /* Cole's health was 0, or the game said he died, since the last tick */

static void lock(void)   { while (__atomic_test_and_set(&s_qlock, __ATOMIC_ACQUIRE)) { } }
static void unlock(void) { __atomic_clear(&s_qlock, __ATOMIC_RELEASE); }
void inf2_script_post(const inf2_event* e)
{
    if (!(g_inf2_script_mask & INF2_EVM(e->type))) return;
    lock();
    if (s_qn < QN) s_q[s_qn++] = *e; else s_qlost++;
    unlock();
}
static void post(int type, double a, double b, double c) { const inf2_event e = { type, { a, b, c } }; inf2_script_post(&e); }

void inf2_script_on_died(void) { lock(); s_saw_zero = 1; unlock(); }
void inf2_script_on_health(float before, float after)
{
    if (after < 0.0f) after = 0.0f;                          /* the game lets it go below */
    lock();
    if (before > 0.0f && after < before) { s_dmg_sum += before - after; s_dmg_hp = after; }
    if (after <= 0.0f && before > 0.0f) s_saw_zero = 1;
    if (after > before) { s_heal_sum += after - before; s_heal_hp = after; }
    unlock();
}

/* ---- events: what is read once a tick ------------------------------------------------------------------------ */
static struct {
    uint32_t cole;
    int dead, in_air;
    double air_t0, top;
    float vz;
    int karma_ok; float karma;
    int xp_ok; uint32_t xp;
    int en_ok; float en; double en_sum, en_t;
    int pw_ok; signed char pw[96];
} s_w;

static void poll_events(double t)
{
    const uint32_t m = g_inf2_script_mask;
    const uint32_t c = s_game->player();
    float hp = 1, mx = 1;
    s_game->health(&hp, &mx);
    lock();
    const int zero = s_saw_zero;
    double heal = 0, heal_hp = 0, dmg = 0, dmg_hp = 0;
    s_saw_zero = 0;
    if (s_heal_sum > 0.0 && (t - s_heal_t >= 0.5 || s_heal_hp >= mx)) { heal = s_heal_sum; heal_hp = s_heal_hp; s_heal_sum = 0.0; s_heal_t = t; }
    if (s_dmg_sum > 0.0 && (t - s_dmg_t >= 0.1 || s_dmg_hp <= 0.0)) { dmg = s_dmg_sum; dmg_hp = s_dmg_hp; s_dmg_sum = 0.0; s_dmg_t = t; }
    unlock();
    if (dmg > 0.0) post(INF2_EV_DAMAGED, dmg, dmg_hp, 0);
    if (heal > 0.0) post(INF2_EV_HEALED, heal, heal_hp, 0);

    /* death and (re)spawn. After a death the game makes a new Cole; a new one without a death = another game was loaded */
    if (c != s_w.cole) {
        if (s_w.cole) post(INF2_EV_SPAWNED, s_w.dead, 0, 0);
        s_w.cole = c; s_w.dead = 0; s_w.in_air = 0;
        s_w.karma_ok = s_w.xp_ok = s_w.en_ok = s_w.pw_ok = 0;
    }
    if (!s_w.dead && (zero || hp <= 0.0f)) { s_w.dead = 1; post(INF2_EV_DIED, 0, 0, 0); }
    else if (s_w.dead && hp > 0.0f && !zero) { s_w.dead = 0; post(INF2_EV_SPAWNED, 1, 0, 0); }

    if (m & INF2_EVM(INF2_EV_LANDED)) {
        const int air = !s_game->grounded();
        float p[3] = { 0, 0, 0 }, f = 0, v[3] = { 0, 0, 0 };
        s_game->position(p, &f);
        s_game->velocity(v);
        if (air && !s_w.in_air) {
            s_w.in_air = 1; s_w.air_t0 = t; s_w.top = p[2]; s_w.vz = 0;
        } else if (!air && s_w.in_air) {
            s_w.in_air = 0;
            if (t - s_w.air_t0 >= 0.1) post(INF2_EV_LANDED, t - s_w.air_t0, s_w.top > p[2] ? s_w.top - p[2] : 0, s_w.vz < 0 ? -s_w.vz : 0);
        }
        if (air) { if (p[2] > s_w.top) s_w.top = p[2]; s_w.vz = v[2]; }
    } else s_w.in_air = 0;
    if (m & INF2_EVM(INF2_EV_KARMA)) {
        const float k = s_game->karma();
        if (s_w.karma_ok && k != s_w.karma) post(INF2_EV_KARMA, s_w.karma, k, 0);
        s_w.karma = k; s_w.karma_ok = 1;
    } else s_w.karma_ok = 0;
    if (m & INF2_EVM(INF2_EV_XP)) {
        uint32_t a = 0, e = 0;
        s_game->xp(&a, &e);
        if (s_w.xp_ok && a != s_w.xp) post(INF2_EV_XP, s_w.xp, a, 0);
        s_w.xp = a; s_w.xp_ok = 1;
    } else s_w.xp_ok = 0;
    if (m & INF2_EVM(INF2_EV_ENERGY)) {
        float e = 0, emax = 0;
        s_game->energy(&e, &emax);
        if (s_w.en_ok && e < s_w.en) s_w.en_sum += s_w.en - e;
        if (s_w.en_sum > 0.0 && t - s_w.en_t >= 0.1) { post(INF2_EV_ENERGY, s_w.en_sum, e, 0); s_w.en_sum = 0.0; s_w.en_t = t; }
        s_w.en = e; s_w.en_ok = 1;
    } else s_w.en_ok = 0;
    if (m & INF2_EVM(INF2_EV_POWER)) {
        for (int i = 0; i < N(s_w.pw); i++) {
            const int o = s_game->power(i) == 1;
            if (s_w.pw_ok && o != s_w.pw[i]) post(INF2_EV_POWER, i, o, 0);
            s_w.pw[i] = (signed char)o;
        }
        s_w.pw_ok = 1;
    } else s_w.pw_ok = 0;
}

/* ---- the API's functions ------------------------------------------------------------------------------------- */
static int num(inf2_val* r, double v) { r->t = 'n'; r->n = v; r->s = NULL; return 1; }
static int yes(inf2_val* r, int v) { r->t = 'b'; r->n = v ? 1 : 0; r->s = NULL; return 1; }
static int str(inf2_val* r, const char* v) { r->t = 's'; r->n = 0; r->s = v; return 1; }
static int done(inf2_val* r, const char* why) { yes(r, why == NULL); return why ? 1 + str(r + 1, why) : 1; }
#define FN(name) static int name(inf2_script* s, const inf2_val* a, int na, inf2_val* r, char* err, size_t cap)
#define UNUSED (void)s, (void)a, (void)na, (void)r, (void)err, (void)cap

FN(f_health)     { UNUSED; float c = 0, m = 0; s_game->health(&c, &m); return num(r, c) + num(r + 1, m); }
FN(f_energy)     { UNUSED; float c = 0, m = 0; s_game->energy(&c, &m); return num(r, c) + num(r + 1, m); }
FN(f_set_health)
{
    UNUSED;
    float c = 0, m = 0;
    s_game->health(&c, &m);
    if (c <= 0.0f) return done(r, "Cole is down");
    s_game->set_health((float)clampd(a[0].n, 1.0, m));      /* a script cannot kill Cole: not proven safe */
    return done(r, NULL);
}
FN(f_set_energy)
{
    UNUSED;
    float c = 0, m = 0;
    s_game->energy(&c, &m);
    s_game->set_energy((float)clampd(a[0].n, 0.0, m));
    return done(r, NULL);
}
FN(f_position)
{
    UNUSED;
    float p[3] = { 0, 0, 0 }, f = 0;
    s_game->position(p, &f);
    return num(r, p[0]) + num(r + 1, p[1]) + num(r + 2, p[2]) + num(r + 3, f * 57.29577951308232);
}
FN(f_set_position)
{
    UNUSED;
    const float p[3] = { (float)a[0].n, (float)a[1].n, (float)a[2].n };
    if (fabs(a[0].n) > 200000.0 || fabs(a[1].n) > 200000.0 || a[2].n < -5000.0 || a[2].n > 100000.0)
        return done(r, "outside the map");
    const float f = na > 3 ? (float)(fmod(a[3].n, 360.0) / 57.29577951308232) : 0.0f;
    return done(r, s_game->place(p, na > 3 ? &f : NULL));
}
FN(f_velocity)   { UNUSED; float v[3] = { 0, 0, 0 }; s_game->velocity(v); return num(r, v[0]) + num(r + 1, v[1]) + num(r + 2, v[2]); }
FN(f_on_ground)  { UNUSED; return yes(r, s_game->grounded()); }
FN(f_karma)      { UNUSED; return num(r, s_game->karma()) + str(r + 1, s_game->karma_rank()); }
FN(f_add_karma)
{
    UNUSED;
    const double k = s_game->karma(), to = clampd(k + a[0].n, -3200.0, 3200.0);   /* the game's seven ranks end there */
    if (to != k) s_game->add_karma((float)(to - k));
    return num(r, s_game->karma());
}
FN(f_xp)         { UNUSED; uint32_t v = 0, e = 0; s_game->xp(&v, &e); return num(r, v) + num(r + 1, e); }
FN(f_add_xp)
{
    UNUSED;
    s_game->add_xp((int)clampd(a[0].n, -1000000.0, 1000000.0));
    uint32_t v = 0, e = 0;
    s_game->xp(&v, &e);
    return num(r, v);
}
FN(f_has_power)  { UNUSED; return yes(r, s_game->power((int)a[0].n) == 1); }
FN(f_set_power)  { UNUSED; return done(r, s_game->set_power((int)a[0].n, a[1].n != 0.0)); }

static const struct { const char* name; uint32_t bit; } kPad[] = {
    { "up", INF2_PAD_UP }, { "down", INF2_PAD_DOWN }, { "left", INF2_PAD_LEFT }, { "right", INF2_PAD_RIGHT },
    { "cross", INF2_PAD_CROSS }, { "circle", INF2_PAD_CIRCLE }, { "square", INF2_PAD_SQUARE }, { "triangle", INF2_PAD_TRIANGLE },
    { "l1", INF2_PAD_L1 }, { "r1", INF2_PAD_R1 }, { "l2", INF2_PAD_L2 }, { "r2", INF2_PAD_R2 }, { "l3", INF2_PAD_L3 }, { "r3", INF2_PAD_R3 },
};
FN(f_held)
{
    UNUSED;
    for (int i = 0; i < N(kPad); i++) if (!strcmp(kPad[i].name, a[0].s)) return yes(r, (s_game->pad() & kPad[i].bit) != 0);
    snprintf(err, cap, "pad.held: no button is called \"%.20s\" (up, down, left, right, cross, circle, square, triangle, l1, l2, l3, r1, r2, r3)", a[0].s);
    return -1;
}

FN(f_in_mission) { UNUSED; return yes(r, s_game->in_mission()); }
FN(f_time)       { UNUSED; return num(r, s_play); }
FN(f_message)
{
    UNUSED;
    const double t = now_s();
    if (t - s->msg_t < 0.5) return yes(r, 0);           /* two a second and script at most */
    s->msg_t = t;
    char b[124];
    size_t n = 0;
    for (const char* p = a[0].s; *p && n < sizeof b - 1; p++) b[n++] = (unsigned char)*p < 32 ? ' ' : *p;
    if (a[0].s[n]) {                                        /* cut: not in the middle of a character (UTF-8) */
        while (n > 0 && ((unsigned char)b[n - 1] & 0xC0) == 0x80) n--;
        if (n > 0 && ((unsigned char)b[n - 1] & 0x80)) n--;
    }
    b[n] = 0;
    s_game->message(b, na > 1 ? clampd(a[1].n, 1.0, 10.0) : 4.0);
    return yes(r, 1);
}
FN(f_option)
{
    UNUSED;
    for (int i = 0; i < s->n_opt; i++) if (!strcmp(s->opt[i].id, a[0].s)) return yes(r, s->opt[i].picked);
    r->t = 0; r->n = 0; r->s = NULL;                        /* nil: the mod has no such option */
    return 1;
}
FN(f_log)        { UNUSED; inf2_script_log(s, a[0].s); return 0; }

static const inf2_fn_desc kFn[] = {
    { "player", "health", "", 0, f_health },               { "player", "set_health", "n", 1, f_set_health },
    { "player", "energy", "", 0, f_energy },               { "player", "set_energy", "n", 0, f_set_energy },
    { "player", "position", "", 0, f_position },           { "player", "set_position", "nnn?n", 1, f_set_position },
    { "player", "velocity", "", 0, f_velocity },
    { "player", "on_ground", "", 0, f_on_ground },
    { "player", "karma", "", 0, f_karma },                 { "player", "add_karma", "n", 1, f_add_karma },
    { "player", "xp", "", 0, f_xp },                       { "player", "add_xp", "i", 0, f_add_xp },
    { "player", "has_power", "i", 0, f_has_power },        { "player", "set_power", "ib", 1, f_set_power },
    { "pad", "held", "s", 0, f_held },
    { "game", "time", "", 0, f_time },                     { "game", "message", "s?n", 0, f_message },
    { "game", "in_mission", "", 0, f_in_mission },
    { "game", "option", "s", 0, f_option },                { "game", "log", "s", 0, f_log },
};
int inf2_script_fn_count(void) { return N(kFn); }
const inf2_fn_desc* inf2_script_fn(int i) { return i >= 0 && i < N(kFn) ? &kFn[i] : NULL; }
int inf2_script_fn_find(const char* table, const char* name)
{
    for (int i = 0; i < N(kFn); i++) if (!strcmp(kFn[i].table, table) && !strcmp(kFn[i].name, name)) return i;
    return -1;
}

int inf2_script_call(inf2_script* s, int i, const inf2_val* a, int na, inf2_val* r, char* err, size_t cap)
{
    static const char* const what[] = { "a number", "a whole number", "true or false", "text" };
    if (i < 0 || i >= N(kFn)) { snprintf(err, cap, "no such function"); return -1; }
    const inf2_fn_desc* f = &kFn[i];
    int k = 0, optional = 0;
    for (const char* p = f->args; *p; p++) {
        if (*p == '?') { optional = 1; continue; }
        if (k >= na || !a[k].t) {
            if (!optional) { snprintf(err, cap, "%s.%s: argument %d is missing", f->table, f->name, k + 1); return -1; }
            na = k;                                          /* nil for an optional one = not given */
            break;
        }
        const int w = *p == 'n' ? 0 : *p == 'i' ? 1 : *p == 'b' ? 2 : 3;
        int ok = a[k].t == (*p == 'i' ? 'n' : *p);
        if (ok && w < 2) ok = isfinite(a[k].n) && (w == 0 || (a[k].n == floor(a[k].n) && fabs(a[k].n) < 2147483648.0));
        if (!ok) { snprintf(err, cap, "%s.%s: argument %d must be %s", f->table, f->name, k + 1, what[w]); return -1; }
        k++;
    }
    if (na > k) { snprintf(err, cap, "%s.%s: too many arguments (%d; it takes %d)", f->table, f->name, na, k); return -1; }
    if (!s_in_tick || !s_game || !s_game->player()) { snprintf(err, cap, "%s.%s: only while playing", f->table, f->name); return -1; }
    if (f->heavy && ++s->heavy > INF2_HEAVY_PER_FRAME) return done(r, "too many calls in one frame");
    return f->fn(s, a, na, r, err, cap);
}

/* ---- loading ---------------------------------------------------------------------------------------------------- */
typedef struct { inf2_script* s; int keep; } Item;       /* keep: the running script of that index goes on (s = its options) */
typedef struct {
    int n_old; struct { char path[640]; char mod[128]; uint32_t hash; } old[MAX_SCRIPTS];
    int n; Item it[MAX_SCRIPTS];
} Job;
static Job* volatile s_done_job;
static int s_job_runs;
static unsigned s_gen;
static int s_gen_ok;                                     /* -1: look once even though no mod has a script (tests) */

static uint32_t fnv(const char* p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h ? h : 1;
}

static char* read_file(const char* path, size_t* n, char* err, size_t cap)
{
    FILE* f = NULL;
#ifdef _WIN32
    wchar_t w[640];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, N(w))) f = _wfopen(w, L"rb");
#else
    f = fopen(path, "rb");
#endif
    if (!f) { snprintf(err, cap, "the file cannot be opened"); return NULL; }
    char* b = (char*)malloc(MAX_FILE + 1);
    const size_t k = b ? fread(b, 1, MAX_FILE + 1, f) : 0;
    fclose(f);
    if (!b) { snprintf(err, cap, "not enough memory"); return NULL; }
    if (k > MAX_FILE) { snprintf(err, cap, "the file is larger than 1 MB"); free(b); return NULL; }
    if ((k && b[0] == 0x1B) || memchr(b, 0, k)) { snprintf(err, cap, "not a text file (compiled scripts are not allowed)"); free(b); return NULL; }
    *n = k;
    if (k >= 3 && !memcmp(b, "\xEF\xBB\xBF", 3)) { memmove(b, b + 3, k - 3); *n = k - 3; }
    b[*n] = 0;
    return b;
}

static void load_one(Job* j, const char* mod, const char* path)
{
    if (j->n >= MAX_SCRIPTS) {
        char m[160];
        fprintf(stderr, "[script] %s: not run, %d scripts are on already\n", mod, MAX_SCRIPTS);
        snprintf(m, sizeof m, "Script off: %d scripts are on already. Turn another script mod off", MAX_SCRIPTS);
        mods_script_note(mod, m);
        return;
    }
    inf2_script* s = (inf2_script*)calloc(1, sizeof *s);
    if (!s) return;
    Item* it = &j->it[j->n++];
    it->s = s; it->keep = -1;
    snprintf(s->mod, sizeof s->mod, "%s", mod);
    snprintf(s->path, sizeof s->path, "%s", path);
    const char* rel = path;                                   /* the name in errors: the path inside the mod's folder */
    const size_t ml = strlen(mod);
    for (const char* p = path; *p; p++)
        if ((p == path || p[-1] == '/' || p[-1] == '\\') && !strncmp(p, mod, ml) && (p[ml] == '/' || p[ml] == '\\')) rel = p + ml + 1;
    if (rel == path) for (const char* p = path; *p; p++) if (*p == '/' || *p == '\\') rel = p + 1;
    snprintf(s->file, sizeof s->file, "%s", rel);
    /* the mod's own options (modular.json: the rows on its page in F2 > Mods) */
    ps3_game_mod* m = (ps3_game_mod*)malloc(sizeof *m);
    for (int i = 0, n = m ? ps3_game_mods_count() : 0; i < n; i++) {
        if (!ps3_game_mods_get(i, m) || strcmp(m->folder, mod)) continue;
        ps3_game_mod_option o;
        for (int k = 0; k < m->n_modules && s->n_opt < MAX_OPTS; k++)
            if (ps3_game_mods_option(i, k, &o)) { snprintf(s->opt[s->n_opt].id, sizeof s->opt[0].id, "%s", o.id); s->opt[s->n_opt++].picked = o.picked; }
        break;
    }
    free(m);
    size_t n = 0;
    char* text = read_file(path, &n, s->err, sizeof s->err);
    if (!text) return;
    s->hash = fnv(text, n);
    for (int i = 0; i < j->n_old; i++)
        if (j->old[i].hash == s->hash && !strcmp(j->old[i].path, path) && !strcmp(j->old[i].mod, mod)) { it->keep = i; free(text); return; }
    s->lang = inf2_script_lua();
    if (!s->lang) snprintf(s->err, sizeof s->err, "this build of the port cannot run scripts (no Lua in it)");
    else s->inst = s->lang->compile(s, s->file, text, n, s->err, sizeof s->err);
    free(text);
}

#ifdef _WIN32
static DWORD WINAPI loader(LPVOID arg)
#else
static void* loader(void* arg)
#endif
{
    Job* j = (Job*)arg;
    const char* mod = NULL; const char* path = NULL;
    for (int i = 0; i < 4096 && mods_scripts(i, &mod, &path); i++) if (mod && path) load_one(j, mod, path);
    if (getenv("PS3_SCRIPT_FILES")) {
        char b[2000];
        snprintf(b, sizeof b, "%s", getenv("PS3_SCRIPT_FILES"));
        for (char *p = b, *e; p && *p; p = e) { e = strchr(p, ';'); if (e) *e++ = 0; if (*p) load_one(j, "test", p); }
    }
    __atomic_store_n(&s_done_job, j, __ATOMIC_RELEASE);
    __atomic_store_n(&s_live, 1, __ATOMIC_RELEASE);
    return 0;
}

static void start_job(void)
{
    Job* j = (Job*)calloc(1, sizeof *j);
    if (!j) return;
    for (int i = 0; i < s_n; i++) if (!s_run[i]->builtin) {
        const int k = j->n_old++;
        snprintf(j->old[k].path, sizeof j->old[k].path, "%s", s_run[i]->path);
        snprintf(j->old[k].mod, sizeof j->old[k].mod, "%s", s_run[i]->mod);
        j->old[k].hash = s_run[i]->hash;
    }
    s_job_runs = 1;
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 1u << 20, loader, j, 0, NULL);
    if (h) CloseHandle(h); else s_job_runs = 0;
#else
    pthread_t t;
    if (pthread_create(&t, NULL, loader, j) == 0) pthread_detach(t); else s_job_runs = 0;
#endif
    if (!s_job_runs) free(j);
}

static void close_script(inf2_script* s)
{
    if (s->inst) s->lang->close(s->inst);
    s->inst = NULL;
    s->want = 0;
}

/* A script's error: said once in the log, on screen and on the mod's row; only this script stops. */
static void fail(inf2_script* s, const char* err)
{
    char m[700];
    fprintf(stderr, "[script] ERROR %s: %s -- this script is off now (turn the mod off and on to try again)\n", s->mod, err);
    snprintf(m, sizeof m, "Script off: %s", err);
    mods_script_note(s->mod, m);
    snprintf(m, sizeof m, "Mod script off: %.50s: %.90s", s->mod, err);
    s_game->message(m, 8.0);
    close_script(s);
    s->off = 1;
}

static void take_job(void)
{
    Job* j = __atomic_exchange_n(&s_done_job, NULL, __ATOMIC_ACQ_REL);
    if (!j) return;
    s_job_runs = 0;
    inf2_script* now[MAX_SCRIPTS];
    inf2_script* old[MAX_SCRIPTS];
    int n = 0, n_old = 0;
    for (int i = 0; i < s_n; i++) { if (s_run[i]->builtin) now[n++] = s_run[i]; else old[n_old++] = s_run[i]; }
    for (int i = 0; i < j->n; i++) {
        inf2_script* s = j->it[i].s;
        const int k = j->it[i].keep;
        if (k >= 0 && k < n_old && old[k]) {                  /* the same text: it goes on, with the options picked now */
            memcpy(old[k]->opt, s->opt, sizeof s->opt); old[k]->n_opt = s->n_opt;
            free(s);
            s = old[k]; old[k] = NULL;
        }
        if (n < MAX_SCRIPTS) now[n++] = s; else { close_script(s); free(s); }
    }
    for (int i = 0; i < n_old; i++) if (old[i]) {
        fprintf(stderr, "[script] %s: %s stopped\n", old[i]->mod, old[i]->file);
        mods_script_note(old[i]->mod, "");
        close_script(old[i]); free(old[i]);
    }
    memcpy(s_run, now, sizeof now[0] * (size_t)n);
    s_n = n;
    free(j);
}

int inf2_script_add_builtin(const inf2_script_lang* lang, const char* mod, const char* file)
{
    if (s_n >= MAX_SCRIPTS) return 0;
    inf2_script* s = (inf2_script*)calloc(1, sizeof *s);
    if (!s) return 0;
    s->lang = lang; s->builtin = 1;
    snprintf(s->mod, sizeof s->mod, "%s", mod);
    snprintf(s->file, sizeof s->file, "%s", file);
    s->inst = lang->compile(s, file, "", 0, s->err, sizeof s->err);
    s_run[s_n++] = s;
    s_live = 1;
    return 1;
}
int inf2_script_running(const char* mod)
{
    int n = 0;
    for (int i = 0; i < s_n; i++) n += !strcmp(s_run[i]->mod, mod) && s_run[i]->started && !s_run[i]->off;
    return n;
}

/* ---- the tick ---------------------------------------------------------------------------------------------------- */
static void give(inf2_script* s, const inf2_event* e)
{
    if (s->off || !s->started || !(s->want & INF2_EVM(e->type))) return;
    char err[400] = "";
    const double t = now_s();
    if (!s->lang->event(s->inst, e, err, sizeof err)) { fail(s, err[0] ? err : "unknown error"); return; }
    s->slow_s += now_s() - t;
}

static void start_script(inf2_script* s)
{
    char err[400] = "", m[640];
    if (s->err[0]) {                                          /* it could not be read or compiled (Lua's text names the file) */
        const int named = strstr(s->err, s->file) != NULL;
        snprintf(m, sizeof m, "%s%s%s", named ? "" : s->file, named ? "" : ": ", s->err);
        fail(s, m);
        return;
    }
    if (!s->inst || !s->lang->start(s->inst, err, sizeof err)) { fail(s, err[0] ? err : "it did not start"); return; }
    s->started = 1;
    fprintf(stderr, "[script] %s: %s runs\n", s->mod, s->file);
    mods_script_note(s->mod, "");
    const inf2_event e = { INF2_EV_SPAWNED, { 0 } };
    give(s, &e);
}

static void update_mask(void)
{
    uint32_t m = 0;
    for (int i = 0; i < s_n; i++) if (!s_run[i]->off) m |= s_run[i]->want;
    if (m != g_inf2_script_mask) { g_inf2_script_mask = m; if (s_game->want) s_game->want(m); }
}

int inf2_script_wanted(void)
{
    if (s_enabled < 0) {
        const char* e = getenv("PS3_SCRIPT");
        s_enabled = !(e && e[0] == '0');
        e = getenv("PS3_SCRIPT_LOG");
        s_log_ev = e && e[0] == '1';
        if (s_enabled) inf2_script_selftest_init();
        if (getenv("PS3_SCRIPT_FILES")) s_gen_ok = -1;
    }
    return s_enabled && (s_live || s_gen_ok < 0 || mods_scripts_gen() != s_gen);
}

void inf2_script_hold(void)
{
    s_last = 0.0;                                             /* the time until the next tick is no play time either */
    lock();
    s_qn = 0; s_qlost = 0;
    unlock();
}

void inf2_script_tick(void)
{
    if (!s_game || s_in_tick) return;
    const double t = now_s();
    const double dt = s_last > 0.0 ? clampd(t - s_last, 0.0, 0.1) : 0.0;   /* a pause or a loading screen is no play time */
    s_last = t;
    s_play += dt;

    take_job();
    const unsigned gen = mods_scripts_gen();
    if ((gen != s_gen || s_gen_ok < 0) && !s_job_runs) { s_gen = gen; s_gen_ok = 1; start_job(); }
    if (!s_n) {
        if (g_inf2_script_mask) update_mask();
        __atomic_store_n(&s_live, 0, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_done_job, __ATOMIC_SEQ_CST)) s_live = 1;   /* the loader finished just now */
        return;
    }

    s_in_tick = 1;
    for (int i = 0; i < s_n; i++) s_run[i]->heavy = 0;
    if (g_inf2_script_mask) poll_events(t);
    /* what is queued now; what the scripts cause below comes at the next tick, so two scripts cannot loop in one frame */
    static inf2_event q[QN];
    lock();
    const int n = s_qn;
    const long lost = s_qlost;
    memcpy(q, s_q, sizeof q[0] * (size_t)n);
    s_qn = 0; s_qlost = 0;
    unlock();
    if (lost) fprintf(stderr, "[script] %ld event(s) lost: more than %d in one frame\n", lost, QN);
    for (int k = 0; k < n; k++) {
        if (s_log_ev) {
            const inf2_ev_desc* d = &inf2_ev_descs[q[k].type];
            char b[200];
            int w = snprintf(b, sizeof b, "[script] event %s", d->name);
            for (int f = 0; f < INF2_EV_FIELDS && d->f[f].name; f++) w += snprintf(b + w, sizeof b - (size_t)w, " %s=%g", d->f[f].name, q[k].v[f]);
            fprintf(stderr, "%s (t=%.2f)\n", b, s_play);
        }
        for (int i = 0; i < s_n; i++) give(s_run[i], &q[k]);
    }
    for (int i = 0; i < s_n; i++) if (!s_run[i]->started && !s_run[i]->off) start_script(s_run[i]);
    const inf2_event e = { INF2_EV_TICK, { dt } };
    for (int i = 0; i < s_n; i++) {
        inf2_script* s = s_run[i];
        give(s, &e);
        if (++s->slow_n >= SLOW_N) {
            const double ms = 1000.0 * s->slow_s / s->slow_n;
            s->slow_over = ms > SLOW_MS ? s->slow_over + 1 : 0;
            if (s->slow_over >= 2 && !s->off) {      /* (twice in a row: the PC stalling inside a script once is not the script's fault) */
                char m[200];
                snprintf(m, sizeof m, "%.100s: it takes %.0f ms of every frame", s->file, ms);
                fail(s, m);
                continue;
            }
            if (ms > 1.0 && !s->slow_said) { s->slow_said = 1; fprintf(stderr, "[script] %s: %s is slow: %.2f ms a frame\n", s->mod, s->file, ms); }
            s->slow_s = 0.0; s->slow_n = 0;
        }
    }
    update_mask();
    s_in_tick = 0;
}
