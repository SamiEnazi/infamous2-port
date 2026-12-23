/*
 * inf2_script_test.c -- PS3_SCRIPT_SELFTEST=1: the script host's self-test in the game, without Lua (tests only;
 * docs/SCRIPTING.md). The sandbox is tested without the game: tests/script_host.
 *
 * Two scripts written in C go through the same path as a mod's: "selftest" calls every function of the API and counts
 * every event, "selftest-bad" fails on purpose (it must be switched off, alone). Lines "[script] selftest: PASS/FAIL ...",
 * a summary of the events seen at the end. It runs from the moment the world runs, or when the file PAD_SCRIPT_WAIT names
 * exists (the fast driver's anchor). It puts back what it changes; use a copy of a save.
 */
#include "inf2_script.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    inf2_script* s;
    double t;                          /* seconds since the start, by the tick's dt */
    int step, on, pass, fail;
    long n[INF2_EV_COUNT], at_step[INF2_EV_COUNT];
    inf2_event last[INF2_EV_COUNT];
    double a, b, c, d;                 /* what a step keeps for the next one */
    int p;
} T;

/* the check first, then the text with the values it left (C does not say which argument is made first) */
#define say(ok, ...) do { const int ok_ = (ok); say_(ok_, __VA_ARGS__); } while (0)
static void say_(int ok, const char* fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (ok) T.pass++; else T.fail++;
    fprintf(stderr, "[script] selftest: %s %s\n", ok ? "PASS" : "FAIL", b);
}

static inf2_val R[INF2_MAX_RESULTS];
static char E[200];
/* call("player.set_position", "nnn", x, y, z): the number of results, -1 = an error (E) */
static int call(const char* name, const char* types, ...)
{
    char tab[32];
    const char* dot = strchr(name, '.');
    snprintf(tab, sizeof tab, "%.*s", (int)(dot - name), name);
    inf2_val a[INF2_MAX_ARGS + 2];
    int na = 0;
    va_list ap;
    va_start(ap, types);
    for (; *types && na < INF2_MAX_ARGS + 2; types++, na++) {
        a[na].t = *types == 'i' ? 'n' : *types; a[na].n = 0; a[na].s = NULL;
        if (*types == 's') a[na].s = va_arg(ap, const char*);
        else if (*types == 'b') a[na].n = va_arg(ap, int);
        else a[na].n = va_arg(ap, double);
    }
    va_end(ap);
    E[0] = 0;
    memset(R, 0, sizeof R);
    return inf2_script_call(T.s, inf2_script_fn_find(tab, dot + 1), a, na, R, E, sizeof E);
}
static int seen(int ev) { return T.n[ev] > T.at_step[ev]; }
static double get(const char* name) { call(name, ""); return R[0].n; }

static void s_read(void)
{
    say(call("player.health", "") == 2 && R[0].n > 0 && R[1].n >= R[0].n, "player.health %.1f of %.1f", R[0].n, R[1].n);
    say(call("player.energy", "") == 2 && R[1].n > 0, "player.energy %.1f of %.1f", R[0].n, R[1].n);
    say(call("player.position", "") == 4 && (R[0].n != 0 || R[1].n != 0), "player.position %.1f %.1f %.1f facing %.1f", R[0].n, R[1].n, R[2].n, R[3].n);
    say(call("player.velocity", "") == 3, "player.velocity %.1f %.1f %.1f", R[0].n, R[1].n, R[2].n);
    say(call("player.karma", "") == 2 && R[1].t == 's', "player.karma %.1f (%s)", R[0].n, R[1].s ? R[1].s : "?");
    say(call("player.xp", "") == 2, "player.xp %.0f, earned %.0f", R[0].n, R[1].n);
    char own[400] = ""; int n = 0;
    for (int p = 0; p < 96; p++) if (call("player.has_power", "n", (double)p) == 1 && R[0].n) { n++; snprintf(own + strlen(own), sizeof own - strlen(own), " %d", p); }
    say(n > 0, "player.has_power: %d owned:%s", n, own);
    say(call("game.time", "") == 1 && R[0].n > 0, "game.time %.2f", R[0].n);
    say(call("game.option", "s", "no_such") == 1 && R[0].t == 0, "game.option of none = nil");
    say(call("player.on_ground", "") == 1 && R[0].t == 'b', "player.on_ground %d", (int)R[0].n);
    say(call("game.in_mission", "") == 1 && R[0].t == 'b', "game.in_mission %d", (int)R[0].n);
    say(call("pad.held", "s", "cross") == 1 && R[0].t == 'b', "pad.held cross %d", (int)R[0].n);
    say(call("game.message", "sn", "Script self-test: this message is the test's", 3.0) == 1 && R[0].n == 1, "game.message shown");
    say(call("game.message", "s", "not this one") == 1 && R[0].n == 0, "game.message: a second one at once is dropped");
}
static void s_bad_args(void)
{
    struct { const char* what; int r; } k[8]; int n = 0;
#define BAD(w, ...) do { k[n].r = call(__VA_ARGS__); k[n].what = w; say(k[n].r < 0 && E[0], "refused %s: \"%s\"", k[n].what, E); n++; } while (0)
    BAD("no argument", "player.set_health", "");
    BAD("text for a number", "player.set_health", "s", "full");
    BAD("not a number (NaN)", "player.set_health", "n", (double)NAN);
    BAD("infinite", "player.set_position", "nnn", 0.0, (double)INFINITY, 0.0);
    BAD("too many", "player.set_health", "nn", 1.0, 2.0);
    BAD("a broken whole number", "player.has_power", "n", 1.5);
    BAD("an unknown button", "pad.held", "s", "home");
    say(call("player.set_position", "nnn", 9e9, 0.0, 0.0) == 2 && R[0].n == 0, "set_position far away = false, \"%s\"", R[1].s ? R[1].s : "");
    say(call("player.set_power", "nb", 95.0, 1) >= 1, "set_power 95 = %d, \"%s\"", (int)R[0].n, R[1].s ? R[1].s : "");
    say(call("player.set_power", "nb", 500.0, 1) == 2 && R[0].n == 0, "set_power 500 = false, \"%s\"", R[1].s ? R[1].s : "");
}
static void s_energy(void)
{
    call("player.energy", "");
    T.a = R[0].n; T.b = R[1].n;
    call("player.set_energy", "n", 0.5 * T.b);
    const double e = get("player.energy");
    say(fabs(e - 0.5 * T.b) < 0.6, "set_energy half: %.1f -> %.1f", T.a, e);
}
static void s_energy2(void)
{
    say(T.a <= 0.5 * T.b || seen(INF2_EV_ENERGY), "event energy_spent (%.1f)", T.last[INF2_EV_ENERGY].v[0]);
    call("player.set_energy", "n", 1e6);
    const double e = get("player.energy");
    say(fabs(e - T.b) < 0.6, "set_energy above the battery = full: %.1f", e);
}
static void s_health(void)
{
    call("player.health", "");
    T.a = R[0].n; T.b = R[1].n;
    call("player.set_health", "n", 0.6 * T.b);
    const double h = get("player.health");
    say(fabs(h - 0.6 * T.b) < 1.0, "set_health 60%%: %.1f -> %.1f of %.1f", T.a, h, T.b);
}
static void s_health2(void)
{
    say(seen(INF2_EV_DAMAGED), "event damaged (amount %.1f, left %.1f)", T.last[INF2_EV_DAMAGED].v[0], T.last[INF2_EV_DAMAGED].v[1]);
    call("player.set_health", "n", 1e6);
    const double h = get("player.health");
    say(fabs(h - T.b) < 1.0, "set_health above the most = full: %.1f", h);
}
static void s_health3(void) { say(seen(INF2_EV_HEALED), "event healed (amount %.1f, now %.1f)", T.last[INF2_EV_HEALED].v[0], T.last[INF2_EV_HEALED].v[1]); }
static void s_karma(void)
{
    T.a = get("player.karma");
    call("player.add_karma", "n", 25.0);
    T.b = get("player.karma");
    say(T.b != T.a, "add_karma 25: %.1f -> %.1f", T.a, T.b);
}
static void s_karma2(void)
{
    say(seen(INF2_EV_KARMA), "event karma_changed (%.1f -> %.1f)", T.last[INF2_EV_KARMA].v[0], T.last[INF2_EV_KARMA].v[1]);
    call("player.add_karma", "n", T.a - T.b);
    say(fabs(get("player.karma") - T.a) < 0.5, "add_karma back: %.1f", R[0].n);
}
static void s_xp(void)
{
    T.a = get("player.xp");
    call("player.add_xp", "n", 100.0);
    say(get("player.xp") == T.a + 100, "add_xp 100: %.0f -> %.0f", T.a, R[0].n);
}
static void s_xp2(void)
{
    say(seen(INF2_EV_XP), "event xp_changed (%.0f -> %.0f)", T.last[INF2_EV_XP].v[0], T.last[INF2_EV_XP].v[1]);
    call("player.add_xp", "n", -100.0);
    say(get("player.xp") == T.a, "add_xp -100: %.0f", R[0].n);
}
static void s_power(void)
{
    T.p = -1;
    for (int p = 2; p < 96 && T.p < 0; p++) {
        call("player.has_power", "n", (double)p);
        if (R[0].n) continue;
        call("player.set_power", "nb", (double)p, 1);
        if (R[0].n) T.p = p;
    }
    call("player.has_power", "n", (double)T.p);
    say(T.p >= 0 && R[0].n == 1, "set_power: power %d given", T.p);
}
static void s_power2(void)
{
    say(seen(INF2_EV_POWER), "event power_changed (%.0f, %.0f)", T.last[INF2_EV_POWER].v[0], T.last[INF2_EV_POWER].v[1]);
    call("player.set_power", "nb", (double)T.p, 0);
    const double ok = R[0].n;
    call("player.has_power", "n", (double)T.p);
    say(ok == 1 && R[0].n == 0, "set_power: power %d taken back", T.p);
}
static void s_place(void)
{
    call("player.position", "");
    T.a = R[0].n; T.b = R[1].n; T.c = R[2].n; T.d = R[3].n;
    const int n = call("player.set_position", "nnnn", T.a, T.b, T.c + 500.0, T.d + 90.0);
    const double ok = R[0].n; const char* why = n > 1 ? R[1].s : "";
    call("player.position", "");
    say(ok == 1 && fabs(R[2].n - T.c - 500.0) < 30.0, "set_position 5 m up, turned 90: z %.1f -> %.1f, facing %.1f -> %.1f %s", T.c, R[2].n, T.d, R[3].n, why);
}
static void s_place2(void)
{
    call("player.position", "");
    say(seen(INF2_EV_LANDED), "event landed (air %.2f s, height %.0f, speed %.0f) at z %.1f", T.last[INF2_EV_LANDED].v[0],
        T.last[INF2_EV_LANDED].v[1], T.last[INF2_EV_LANDED].v[2], R[2].n);
    call("player.set_position", "nnnn", T.a, T.b, T.c, T.d);
}
static void s_heavy(void)
{
    int refused = 0;
    for (int i = 0; i < INF2_HEAVY_PER_FRAME + 8; i++) { call("player.set_health", "n", 1e6); refused += R[0].n == 0; }
    say(refused > 0, "too many game calls in one frame: %d of %d refused (\"%s\")", refused, INF2_HEAVY_PER_FRAME + 8, R[1].s ? R[1].s : "");
}
static int s_bad_go;
static void s_bad(void) { say(inf2_script_running("selftest-bad") == 1, "the bad script runs"); s_bad_go = 1; }
static void s_bad2(void)
{
    say(inf2_script_running("selftest-bad") == 0 && inf2_script_running("selftest") == 1, "the bad script is off, this one goes on");
}
static void s_sum(void)
{
    char b[500] = "";
    for (int i = 0; i < INF2_EV_COUNT; i++) snprintf(b + strlen(b), sizeof b - strlen(b), " %s=%ld", inf2_ev_descs[i].name, T.n[i]);
    fprintf(stderr, "[script] selftest: %.0f s: %d passed, %d failed; events:%s\n", T.t, T.pass, T.fail, b);
}

static const struct { double t; void (*fn)(void); } kStep[] = {
    { 1, s_read }, { 1.5, s_bad_args }, { 2, s_energy }, { 3, s_energy2 }, { 4, s_health }, { 4.5, s_health2 }, { 5.5, s_health3 },
    { 6, s_karma }, { 7, s_karma2 }, { 8, s_xp }, { 8.5, s_xp2 }, { 9, s_power }, { 10, s_power2 }, { 11, s_place }, { 14, s_place2 },
    { 18, s_heavy }, { 19, s_bad }, { 19.5, s_bad2 }, { 20.5, s_sum }, { 45, s_sum }, { 60, s_sum }, { 90, s_sum },
    { 120, s_sum }, { 180, s_sum },
};

static void* t_compile(inf2_script* s, const char* file, const char* text, size_t n, char* err, size_t cap)
{
    (void)file; (void)text; (void)n; (void)err; (void)cap;
    if (!strcmp(inf2_script_mod(s), "selftest")) { T.s = s; return &T; }
    return s;
}
static int t_start(void* inst, char* err, size_t cap)
{
    (void)err; (void)cap;
    inf2_script* s = inst == &T ? T.s : (inf2_script*)inst;
    for (int i = 0; i < INF2_EV_COUNT; i++) if (inst == &T || i == INF2_EV_TICK) inf2_script_listen(s, i);
    return 1;
}
static int t_event(void* inst, const inf2_event* e, char* err, size_t cap)
{
    if (inst != &T) {
        if (s_bad_go) { snprintf(err, cap, "scripts/bad.lua:12: attempt to index a nil value (a test: this error is on purpose)"); return 0; }
        return 1;
    }
    T.n[e->type]++;
    T.last[e->type] = *e;
    if (e->type != INF2_EV_TICK) return 1;
    if (!T.on) {
        static int every;
        const char* w = getenv("PAD_SCRIPT_WAIT");
        if (w && every++ % 20 == 0) { FILE* f = fopen(w, "rb"); if (f) { fclose(f); T.on = 1; } }
        if (!w) T.on = 1;
        if (T.on) fprintf(stderr, "[script] selftest: starts\n");
        return 1;
    }
    T.t += e->v[0];
    if (T.step < (int)(sizeof kStep / sizeof kStep[0]) && T.t >= kStep[T.step].t) {
        kStep[T.step++].fn();
        memcpy(T.at_step, T.n, sizeof T.n);
    }
    return 1;
}
static void t_close(void* inst) { (void)inst; }
static const inf2_script_lang kTest = { "c", t_compile, t_start, t_event, t_close };

void inf2_script_selftest_init(void)
{
    const char* e = getenv("PS3_SCRIPT_SELFTEST");
    if (!e || e[0] != '1') return;
    inf2_script_add_builtin(&kTest, "selftest", "selftest.c");
    inf2_script_add_builtin(&kTest, "selftest-bad", "bad.lua");
    fprintf(stderr, "[script] selftest: on\n");
}
