/* pc_debug_things.c -- the debug tool's world page without the game: the published copies, what is chosen, the words
 * (pc_debug_world.h). */
#include "../../include/ps3emu/pc_debug_world.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

volatile int g_pc_debug_world;

/* ---- the copies: four places, written round; a place's number is odd while it is written ------------------------------- */
enum { PLACES = 4 };
static struct { volatile uint32_t seq; double t; pc_dbg_world w; } s_place[PLACES];
static volatile uint32_t s_newest;                      /* the serial of the last whole one, 0 = none */
static double secs(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

pc_dbg_world* pc_dbg_world_next(void)
{
    const uint32_t s = s_newest + 1u ? s_newest + 1u : 1u;
    __atomic_add_fetch(&s_place[s % PLACES].seq, 1u, __ATOMIC_SEQ_CST);
    pc_dbg_world* w = &s_place[s % PLACES].w;
    w->serial = s;
    return w;
}
void pc_dbg_world_done(void)
{
    const uint32_t s = s_newest + 1u ? s_newest + 1u : 1u;
    s_place[s % PLACES].t = secs();
    __atomic_add_fetch(&s_place[s % PLACES].seq, 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_newest, s, __ATOMIC_RELEASE);
}
int pc_dbg_world_get(pc_dbg_world* out, int back)
{
    if (back < 0 || back > PLACES - 2) return 0;
    for (int tries = 0; tries < 3; tries++) {
        const uint32_t s = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
        if (!s || s <= (uint32_t)back) return 0;
        const uint32_t p = (s - (uint32_t)back) % PLACES, a = __atomic_load_n(&s_place[p].seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        const double age = secs() - s_place[p].t;
        const int n = s_place[p].w.n;
        const size_t size = offsetof(pc_dbg_world, t) + sizeof(pc_dbg_thing) * (size_t)(n < 0 ? 0 : n > PC_DBG_THINGS ? PC_DBG_THINGS : n);
        memcpy(out, &s_place[p].w, size);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_place[p].seq, __ATOMIC_RELAXED) != a) continue;
        return age > -1.0 && age < 1.0 && out->n >= 0 && out->n <= PC_DBG_THINGS;
    }
    return 0;
}

/* ---- the picture's own camera (the presenting thread writes and reads it) ------------------------------------------------ */
static pc_dbg_camera s_shown;
static double s_shown_t;
/* clip.x = right . (p - eye) / tan_x, clip.y = up . (p - eye) / tan_y, clip.w = ahead . (p - eye) */
int pc_dbg_camera_from(const float vp[16], float tan_x, float tan_y, pc_dbg_camera* c)
{
    memset(c, 0, sizeof *c);
    for (int k = 0; k < 3; k++) { c->right[k] = vp[4 * k] * tan_x; c->up[k] = vp[4 * k + 1] * tan_y; c->ahead[k] = vp[4 * k + 3]; }
    for (int k = 0; k < 3; k++) c->eye[k] = -(vp[12] * tan_x * c->right[k] + vp[13] * tan_y * c->up[k] + vp[15] * c->ahead[k]);
    c->tan_x = tan_x; c->tan_y = tan_y; c->ok = 1;
    return c->ok = pc_dbg_camera_ok(c);
}
void pc_dbg_world_shown(const float vp[16], float tan_x, float tan_y)
{
    if (pc_dbg_camera_from(vp, tan_x, tan_y, &s_shown)) s_shown_t = secs();
}
int pc_dbg_shown_camera(pc_dbg_camera* out) { *out = s_shown; return s_shown.ok && secs() - s_shown_t < 0.25; }   /* (the presenting thread) */
static float apart(const pc_dbg_camera* a, const pc_dbg_camera* b)      /* cm, a turn counted as the way it moves something 10 m off */
{
    float d = 0.0f;
    for (int k = 0; k < 3; k++) { const float e = a->eye[k] - b->eye[k], h = 1000.0f * (a->ahead[k] - b->ahead[k]); d += e * e + h * h; }
    return d;
}
int pc_dbg_world_for_picture(pc_dbg_world* out)
{
    const double age = secs() - s_shown_t;
    if (s_shown.ok && age >= 0.0 && age < 0.25) {       /* the copy made with this camera; the objects are drawn by the picture's */
        int best = -1; float d = 0.0f;
        for (int back = 0; back < PLACES - 1; back++) {
            const uint32_t s = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
            if (s <= (uint32_t)back) break;
            const pc_dbg_camera c = s_place[(s - (uint32_t)back) % PLACES].w.cam;      /* (torn at worst: a worse choice) */
            const float e = pc_dbg_camera_ok(&c) ? apart(&c, &s_shown) : 1.0e30f;
            if (best < 0 || e < d) { best = back; d = e; }
        }
        if (best < 0 || !pc_dbg_world_get(out, best)) return 0;
        out->cam = s_shown;
        return 1;
    }
    return pc_dbg_world_get(out, 1) || pc_dbg_world_get(out, 0);        /* the game is about one frame ahead of the picture */
}

/* ---- choosing ------------------------------------------------------------------------------------------------------------ */
static void sink(pc_dbg_pick* h, int n, int i)
{
    for (;;) {
        int k = 2 * i + 1;
        if (k >= n) return;
        if (k + 1 < n && h[k + 1].score > h[k].score) k++;
        if (!(h[k].score > h[i].score)) return;
        const pc_dbg_pick t = h[i]; h[i] = h[k]; h[k] = t;
        i = k;
    }
}
int pc_dbg_keep(pc_dbg_pick* h, int n, int cap, float score, int index)
{
    if (!(score >= 0.0f && score < 1.0e30f) || cap <= 0) return n;
    if (n < cap) {
        int i = n;
        h[i].score = score; h[i].index = index;
        while (i && h[(i - 1) / 2].score < h[i].score) { const pc_dbg_pick t = h[i]; h[i] = h[(i - 1) / 2]; h[(i - 1) / 2] = t; i = (i - 1) / 2; }
        return n + 1;
    }
    if (score < h[0].score) { h[0].score = score; h[0].index = index; sink(h, n, 0); }
    return n;
}
void pc_dbg_keep_sort(pc_dbg_pick* h, int n)
{
    for (int m = n - 1; m > 0; m--) { const pc_dbg_pick t = h[0]; h[0] = h[m]; h[m] = t; sink(h, m, 0); }
}
float pc_dbg_score(const pc_dbg_camera* c, const float at[3], float size)
{
    float d2 = 0.0f, r[4], z;
    for (int k = 0; k < 3; k++) d2 += (at[k] - c->eye[k]) * (at[k] - c->eye[k]);
    const float d = sqrtf(d2);
    if (!(d < 1.0e8f)) return -1.0f;                    /* no number: left out */
    return pc_dbg_box(c, at, size, size, size, r, &z) ? d : d + 1.0e9f;
}

int pc_dbg_shown(const pc_dbg_thing* t, int filter)
{
    return filter == PCW_SHOW_PEOPLE ? t->kind == PCW_PERSON : filter == PCW_SHOW_THINGS ? t->kind != PCW_PERSON : filter == PCW_SHOW_EVERY ? !t->tier : 1;
}
/* the nearest whose box holds the middle, else the one whose middle is nearest to it (at most a twelfth of the screen off) */
int pc_dbg_middle(const pc_dbg_world* w, int filter)
{
    int in = -1, by = -1;
    float in_z = 0.0f, by_d = 1.0f / 144.0f;
    for (int i = 0; i < w->n; i++) {
        const pc_dbg_thing* t = &w->t[i];
        float r[4], z;
        if (!pc_dbg_shown(t, filter) || !pc_dbg_box(&w->cam, t->at, t->half, t->below, t->above, r, &z)) continue;
        if (r[0] <= 0.5f && r[2] >= 0.5f && r[1] <= 0.5f && r[3] >= 0.5f && (in < 0 || z < in_z)) { in = i; in_z = z; }
        const float x = 0.5f * (r[0] + r[2]) - 0.5f, y = 0.5f * (r[1] + r[3]) - 0.5f, d = x * x + y * y;
        if (d < by_d) { by = i; by_d = d; }
    }
    return in >= 0 ? in : by;
}

/* ---- words ----------------------------------------------------------------------------------------------------------------- */
const char* pc_dbg_tier_name(int t)
{
    static const char* const k[] = { "every frame", "30 a second", "15 a second", "out of view, 7.5 a second" };
    return t >= 0 && t < 4 ? k[t] : "?";
}
const char* pc_dbg_kind_name(int kind, int many)
{
    static const char* const k[][2] = { { "person", "People" }, { "car", "Cars" }, { "thing", "Things" } };
    return kind >= 0 && kind < PCW_KINDS ? k[kind][many != 0] : "?";
}
static const char* const kWhy[][2] = {                 /* a short name; a sentence */
    { "the world clock is off", "The world clock is off: everything is updated in every frame." },
    { "not on the clock", "The world clock does not know it, so it is updated in every frame." },
    { "the game stands", "The game's own time stands still." },
    { "a scene or a menu", "A scene, a menu or a scripted camera is on: everything is updated in every frame." },
    { "something just happened", "Something happened to it" },
    { "Cole is on it", "Cole is on it." },
    { "a story character", "It is a story character." },
    { "its place is not known", "Its place is not known." },
    { "its kind always is", "Things of its kind are updated in every frame." },
    { "smoothing is off", "Nothing is smoothed between two updates now, so nothing is slowed down." },
    { "smoothing of bodies is off", "People are not smoothed between two updates now, so nobody is slowed down." },
    { "it drives", "It drives and is not one of the street's cars." },
    { "it is after Cole", "It is after Cole." },
    { "a fighter near Cole", "It can fight and is less than 60 m from Cole." },
    { "near or aimed at", "It is near, large on the screen, or aimed at." },
    { "as what it hangs on", "It is updated together with what it hangs on." },
    { "hangs on something off the clock", "It hangs on something that is updated in every frame." },
    { "about to slow down", "It may be updated less often in a moment" },
    { "asked to stay at 30", "A part of the game wants it 30 times a second at least" },
    { "never below 30", "Its kind is never updated less often than on the PS3." },
    { "in view", "It is in view." },
    { "in view, far off", "It is in view, but far off or small." },
    { "out of view", "It is out of view and not near." } };
_Static_assert(sizeof kWhy / sizeof kWhy[0] == PCW_WHY_N, "a reason without words");
static const char* const* why_row(int why) { return why >= 0 && why < PCW_WHY_N ? kWhy[why] : NULL; }
const char* pc_dbg_why_short(int why) { const char* const* r = why_row(why); return r ? r[0] : "?"; }
void (*pc_dbg_code_name)(const void*, char*, size_t);
void pc_dbg_by_text(int by, const void* caller, char* out, size_t cap)
{
    if (by == PCW_BY_CALL) {
        char code[80] = "";
        if (caller && pc_dbg_code_name) pc_dbg_code_name(caller, code, sizeof code);
        snprintf(out, cap, "asked for by the PC code%s%s", code[0] ? " at " : "", code);
    }
    else if (by == PCW_BY_HEALTH) snprintf(out, cap, "its health changed");
    else if (by >= 0) snprintf(out, cap, "the game's event %d", by);
    else snprintf(out, cap, "not known by whom");
}
void pc_dbg_why_text(const pc_dbg_thing* t, char* out, size_t cap)
{
    const char* const* r = why_row(t->why);
    if (!cap) return;
    snprintf(out, cap, "%s", r ? r[1] : "?");
    const size_t n = strlen(out);
    if (!n || out[n - 1] == '.' || out[n - 1] == '?') return;           /* the sentences that go on */
    char by[128];
    pc_dbg_by_text(t->by, t->caller, by, sizeof by);
    if (t->why == 4) snprintf(out + n, cap - n, " (%s): every frame for %.1f s more.", by, t->left);
    else if (t->left > 0.0f) snprintf(out + n, cap - n, " (%.1f s more).", t->left);
    else snprintf(out + n, cap - n, ".");
}
void pc_dbg_drawn_text(const pc_dbg_thing* t, char* out, size_t cap)
{
    static const char* const k[PCW_SAY_N] = { "Smoothing is off.", "No need to: it is updated in every frame.", "Nothing is drawn of it.", "It is hidden.",
        "It was not drawn yet.", "No: its place is not known.", "No: something else moves it in every frame", "Not yet: it needs two updates first.",
        "No need to: it did not move.", "Yes" };
    if (t->drawn == 9) snprintf(out, cap, "Yes, %.0f%% of the way from its last update to the newest.", 100.0f * t->share);
    else if (t->drawn == 6) snprintf(out, cap, "%s (%u frames more).", k[6], t->live);
    else snprintf(out, cap, "%s", t->drawn < PCW_SAY_N ? k[t->drawn] : "?");
}
const char* pc_dbg_body_text(int body)
{
    static const char* const k[] = { "no body of its own", "moved by the game", "asleep", "awake" };
    return body >= 0 && body < 4 ? k[body] : "?";
}
int pc_dbg_top_why(const pc_dbg_world* w, int kind, int skip, uint32_t* n)
{
    uint32_t left[PCW_WHY_N];
    int at = -1;
    *n = 0;
    if (kind < 0 || kind >= PCW_KINDS) return -1;
    memcpy(left, w->whys[kind], sizeof left);
    for (; skip >= 0; skip--) {
        at = -1;
        for (int i = 0; i < PCW_WHY_N; i++) if (left[i] && (at < 0 || left[i] > left[at])) at = i;
        if (at < 0) return -1;
        *n = left[at]; left[at] = 0;
    }
    return at;
}
void pc_dbg_report_world(pc_dbg_text* t, const pc_dbg_world* w)
{
    pc_dbg_put(t, "\n== The world: how often things are updated, and why\n");
    if (!w) { pc_dbg_put(t, "  not known (no scene was drawn while the report was made)\n"); return; }
    if (!w->clock) { pc_dbg_put(t, "  the world clock is off: everything in every frame\n"); return; }
    pc_dbg_put(t, "  %d on the clock; looking at them cost the main thread %.2f ms\n", w->total, w->cost_us / 1000.0f);
    for (int k = 0; k < PCW_KINDS; k++) {
        pc_dbg_put(t, "  %-7s %u every frame, %u at 30, %u at 15, %u at 7.5 a second\n", pc_dbg_kind_name(k, 1), w->tiers[k][0], w->tiers[k][1], w->tiers[k][2], w->tiers[k][3]);
        uint32_t n;
        for (int i = 0, y; (y = pc_dbg_top_why(w, k, i, &n)) >= 0; i++) pc_dbg_put(t, "      %5u  every frame: %s\n", n, pc_dbg_why_short(y));
    }
    for (int i = 0; i < PCW_BYS; i++) if (w->by[i]) {
        char by[64];
        pc_dbg_by_text(i == 0 ? PCW_BY_CALL : i == 1 ? PCW_BY_HEALTH : i - 2, NULL, by, sizeof by);
        pc_dbg_put(t, "      %5u  kept at every frame: %s\n", w->by[i], by);
    }
    pc_dbg_put(t, "  the %d nearest, those on the screen first:\n", w->n);
    for (int i = 0; i < w->n; i++) {
        const pc_dbg_thing* o = &w->t[i];
        char why[200], drawn[120];
        pc_dbg_why_text(o, why, sizeof why); pc_dbg_drawn_text(o, drawn, sizeof drawn);
        pc_dbg_put(t, "  %08X %-22s %6.1f m  %-12s last %.3f s ago  %s  Smoothed: %s  Physics: %s\n", o->key, o->name[0] ? o->name : "?", o->dist / 100.0f,
                   o->tier < 3 ? pc_dbg_tier_name(o->tier) : "7.5 a second", o->since, why, drawn, pc_dbg_body_text(o->body));
    }
}
