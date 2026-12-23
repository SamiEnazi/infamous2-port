/* pc_fpslab.c -- the frame-rate lab's scenes, their clock and what is written down (pc_fpslab.h says who calls what).
 * No game in here: tests/test_pc_fpslab.c plays it against a small made-up world. */
#include "../../include/ps3emu/pc_fpslab.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

/* ---- THE SCENES --------------------------------------------------------------------------------------------------------------
 * World units are about 1 cm, z is up, angles are radians. Times of presses and lengths are in 1/30 s. The street point is the
 * benchmark's: a straight free path along a wall at 75 degrees. A place is corrected without a build in fpslab.ini. */
enum { B_L1 = 1 << 10, B_R1 = 1 << 11, B_CIRCLE = 1 << 13, B_CROSS = 1 << 14, B_SQUARE = 1 << 15 };
#define STREET { -51253.0f, -26414.0f, 0.0f }
#define ALONG 1.309f
#define ROAD { -52009.0f, -21345.6f, 0.0f }                /* on a lane, flat and straight for 25 m; what drives there comes from behind him */
#define DOWN_THE_ROAD -1.8326f
#define ROOF { -43695.0f, -22816.0f, 7786.0f }              /* the cathedral's top; he is let fall 28 m west of it, 79 m up */
#define WEST 3.1416f
#define OFF_THE_ROOF { -46500.0f, -22816.0f, 7900.0f }
#define FORWARD(a, b) { a, b, 0, 0, 0, 0, -127, 0, 0, 0 }
static fpl_scene s_scene[FPL_SCENES] = {
    { "jump", "a jump from standing", 66, 2.0f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { { 6, 36, 0, 0, B_CROSS, 0, 0, 0, 0, 1 } } },
    { "runjump", "a jump while running", 90, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { FORWARD(0, 75), { 36, 66, 0, 0, B_CROSS, 0, 0, 0, 0, 1 } } },
    { "run", "run straight for two seconds, then let go", 105, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { FORWARD(0, 60) } },
    { "fall", "a fall of 20 m", 84, 0.8f, STREET, ALONG, 1, { -51253.0f, -26414.0f, 2000.0f }, 0.2f, FPL_NEED_NOTHING, 0, 0, { { 0 } } },
    { "climb", "up a pole", 120, 0.8f, { -51355.0f, -26497.0f, 0.0f }, -2.461f, 0, { 0 }, 0.1f, FPL_NEED_NOTHING, 0, 0,
      { FORWARD(0, 120), { 8, 38, 0, 0, B_CROSS, 0, 0, 0, 0, 1 } } },
    { "camera", "the right stick: full for a second, half for a second", 75, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { { 0, 30, 0, 0, 0, 0, 0, 127, 0, 0 }, { 42, 72, 0, 0, 0, 0, 0, 64, 0, 0 } } },
    { "bolts", "bolts: tapped for two seconds, then held", 150, 0.8f, STREET, ALONG, 0, { 0 }, 0.05f, FPL_NEED_NOTHING, 0, 0,
      { { 0, 150, 0, 0, B_L1, 0, 0, 0, 0, 0 }, { 15, 75, 4, 4, B_R1, 0, 0, 0, 0, 0 }, { 102, 144, 0, 0, B_R1, 0, 0, 0, 0, 0 } } },      /* a shot every 0.67 s at most: held after that pause */
    { "grenade", "one grenade", 105, 0.8f, STREET, ALONG, 0, { 0 }, 0.0f, FPL_NEED_SHOTS, 0, 0,
      { { 0, 45, 0, 0, B_L1, 0, 0, 0, 0, 0 }, { 20, 24, 0, 0, B_SQUARE, 0, 0, 0, 0, 0 } } },
    { "blast", "a blast into a car on the road", 135, 2.5f, ROAD, DOWN_THE_ROAD, 0, { 0 }, 0.12f, FPL_NEED_CAR, 0, 0,
      { { 0, 45, 0, 0, B_L1, 0, 0, 0, 0, 0 }, { 20, 24, 0, 0, B_CROSS, 0, 0, 0, 0, 0 } } },
    { "ragdoll", "a person falls 4 m, lifeless, pushed on the way", 105, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_PERSON, 0, 0, { { 0 } } },
    { "street", "health and energy come back; the cars; the day", 600, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_TRAFFIC, 1, 0, { { 0 } } },
    { "glide", "Static Thrusters from the cathedral's top", 132, 2.0f, ROOF, WEST, 1, OFF_THE_ROOF, 0.2f, FPL_NEED_NOTHING, 0, 1,
      { FORWARD(6, 129), { 6, 129, 0, 0, B_R1, 0, 0, 0, 0, 0 } } },
    { "lateglide", "Static Thrusters after a second's fall", 105, 2.0f, ROOF, WEST, 1, OFF_THE_ROOF, 0.2f, FPL_NEED_NOTHING, 0, 1,
      { FORWARD(6, 99), { 36, 99, 0, 0, B_R1, 0, 0, 0, 0, 0 } } },
    { "steer", "Static Thrusters: ahead, to the right, ahead and to the left", 105, 0.8f, ROOF, WEST, 1, OFF_THE_ROOF, 0.2f, FPL_NEED_NOTHING, 0, 1,
      { FORWARD(6, 36), { 36, 66, 0, 0, 0, 127, 0, 0, 0, 0 }, { 66, 99, 0, 0, 0, -90, -90, 0, 0, 0 }, { 6, 99, 0, 0, B_R1, 0, 0, 0, 0, 0 } } },
    { "shortjump", "a jump, the button tapped", 66, 2.0f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { { 6, 8, 0, 0, B_CROSS, 0, 0, 0, 0, 0 } } },
    { "longjump", "a jump, the button held until he stands again", 66, 0.8f, STREET, ALONG, 0, { 0 }, 0.2f, FPL_NEED_NOTHING, 0, 0,
      { { 6, 60, 0, 0, B_CROSS, 0, 0, 0, 0, 0 } } },
};
#undef STREET
#undef ALONG
#undef ROAD
#undef DOWN_THE_ROAD
#undef ROOF
#undef WEST
#undef OFF_THE_ROOF
#undef FORWARD

enum { BEAT = 30, TEXT = 3 << 20 };
#define MIDDLE 0x80808080u                        /* the four sticks let go */
#define SEED 0x1F2B0A5Du
#define SLOW (1.0f / 60.0f)                       /* the step while a scene is made ready: the same at every rate */
#define LIFT 5.0f                                 /* put down this much above the ground, as Go to saved spot does */
#define EXTRA 6.0f                                /* the most seconds a scene waits for the loader and the ground */
#define EXTRA_CAMERA 1.0f                         /* ... and when only the camera is not where it should be */
#define WARM_FOR 0.4                              /* seconds at the lab's own step before time 0 */
#define QUIET 2.999                               /* seconds of play before the first scene */
#define LOST_MS 30000.0
#define CAR_AHEAD 800.0f                          /* the car stands before Cole, with 20 m of free road behind it */
#define CAR_UP 65.0f                              /* its middle above the ground, and a little */
#define TRAFFIC_GOES 20.0f                        /* the most seconds to wait for a free road */
#define PUSH_AT 6                                 /* 1/30 s: he is senseless by then; before it his own walk decides how far he flies */
#define PUSH 150.0f

static double now_ms(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}
static int fine(float v, float limit) { return isfinite(v) && v >= -limit && v <= limit; }
static float turn_of(float a) { a = fmodf(a, 6.2831853f); return a > 3.1415927f ? a - 6.2831853f : a < -3.1415927f ? a + 6.2831853f : a; }
static float apart(const float a[3], const float b[3])
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
const fpl_scene* pc_fpslab_scene(int i) { return i >= 0 && i < FPL_SCENES ? &s_scene[i] : NULL; }

/* ---- the state ---------------------------------------------------------------------------------------------------------------- */
enum { OFF, WAIT, SETTLE, WARM, RUN, OVER };
static volatile int s_state, s_kept;
static volatile double s_tick_ms;
static const char* volatile s_stop;
static const char* s_said = "";
static const char* s_refusal;
static int s_fps, s_only;                         /* the rate; the scenes that run, a bit each */
static int s_at, s_k, s_replaced, s_new_area;
static double s_quiet;                            /* seconds */
static int s_want;                                /* Cole holds on to something: he lets go before he is put anywhere */
static int s_pick;                                /* 0 not yet, 1 asked, 2 answered */
static int s_found, s_moved;                      /* how many things there are; 1 the car was put before Cole, 2 Cole next to the car */
static float s_car[3];
static float s_found_at[3], s_place[3], s_face;
static float s_t, s_extra, s_off;
static double s_enter_ms, s_run_ms;
static int s_wrong, s_scaled, s_next;             /* frames of another length; with the world's time scaled; the next sample */
static int s_own, s_up;                           /* frames in which Cole's own length was another; he is in the air */
static float s_least;                             /* the slowest the world went */
static int s_least_by, s_falling;                 /* by which factor of the clock; frames of the game's slow motion of a fast fall */
static float s_scale_was;
static double s_longest, s_before_ms;             /* the longest frame by the wall clock */
static int s_fast;
static uint32_t s_skip, s_now_b, s_now_st;        /* presses let go already, a bit each; what is pressed in the frame that runs */
static uint32_t s_held; static int s_leans;       /* what the game had read in the frame before */
static struct { uint32_t bits; int frames, first; float most, x, y; int most_first; } s_pad[2];     /* what the script presses, what the game saw */
static float s_was[3];                            /* the last sample's place */
static double s_was_t;
static pc_fpslab_in s_last;                       /* the frame before */
static struct { uint32_t key; float at[3]; double t; } s_thing_was[FPL_THINGS];
static struct { uint32_t key; int flying; float at[3]; } s_shot[16];
static int s_shots, s_top_open;
static float s_top[3];
static double s_top_t;

/* ---- the text ------------------------------------------------------------------------------------------------------------------ */
static char* s_text;
static size_t s_len;
static size_t s_mark; static int s_over_n;        /* up to the last scene that is over; how many they are */
static int s_full;
static void put(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void put(const char* fmt, ...)             /* a line that does not fit is left out whole, and the file says so */
{
    if (!s_text || s_full) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s_text + s_len, TEXT - s_len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= TEXT - s_len) { s_text[s_len] = 0; s_full = 1; return; }
    s_len += (size_t)n;
}
void pc_fpslab_note(const char* fmt, ...)
{
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    for (char* p = line; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    put("# %s\n", line);
}
static double seconds(int k) { return (double)k / (double)s_fps; }
static void event(double t, const char* what, double value, const float at[3], uint32_t key)
{
    put("!%s\t%.5f\t%s\t%.6g\t%.2f\t%.2f\t%.2f\t%08x\n", s_scene[s_at].name, t, what, value, (double)at[0], (double)at[1], (double)at[2], key);
}

/* ---- asking -------------------------------------------------------------------------------------------------------------------- */
void pc_fpslab_fast(int on) { s_fast = on != 0; }
int pc_fpslab_ask(int fps, const char* scenes, const char** why)
{
    *why = NULL;
    if (s_state != OFF) { *why = "it was asked already"; return 0; }
    if (fps != 30 && fps != 60 && fps != 120 && fps != 300 && fps != 1000) { *why = "PS3_FPSLAB must be 30, 60, 120, 300 or 1000"; return 0; }
    int only = 0;
    for (const char* p = scenes; p && *p; ) {
        p += strspn(p, ", ");
        const size_t l = strcspn(p, ", ");
        if (!l) break;
        int i = 0;
        while (i < FPL_SCENES && (strlen(s_scene[i].name) != l || memcmp(s_scene[i].name, p, l))) i++;
        if (i == FPL_SCENES) { *why = "PS3_FPSLAB_SCENES has a scene that is not known"; return 0; }
        only |= 1 << i;
        p += l;
    }
    if (!s_text && !(s_text = (char*)malloc(TEXT))) { *why = "no memory"; return 0; }
    s_text[0] = 0; s_len = 0; s_full = 0; s_mark = 0; s_over_n = 0;
    s_only = only ? only : (1 << FPL_SCENES) - 1;
    s_fps = fps;
    s_tick_ms = now_ms();
    put("# fpslab 1\n# fps %d\n# pace %s\n", fps, s_fast ? "fast" : "real");
    __atomic_store_n(&s_state, WAIT, __ATOMIC_RELEASE);
    return 1;
}
int pc_fpslab_places(const char* ini, const char** why)
{
    fpl_scene t[FPL_SCENES];
    memcpy(t, s_scene, sizeof t);
    *why = NULL;
    if (s_state > WAIT) { *why = "the lab is running"; return 0; }
    while (*ini) {
        char line[200], name[24];
        const size_t l = strcspn(ini, "\r\n"), c = l < sizeof line - 1 ? l : sizeof line - 1;
        memcpy(line, ini, c); line[c] = 0;
        ini += l; ini += strspn(ini, "\r\n");
        const char* s = line + strspn(line, " \t");
        if (!*s || *s == ';' || *s == '#') continue;
        float v[4] = { 0, 0, 0, 0 };
        const int n = sscanf(s, "%23[a-z.] = %f %f %f %f", name, &v[0], &v[1], &v[2], &v[3]);
        char* dot = strchr(name, '.');
        const int from = n > 0 && dot && !strcmp(dot, ".from");
        if (from) *dot = 0;
        int i = 0;
        while (n > 0 && i < FPL_SCENES && strcmp(t[i].name, name)) i++;
        if (n < 4 || i == FPL_SCENES) { *why = "a line is not \"scene = x y z facing\""; return 0; }
        if (from && !t[i].air) { *why = "this scene does not begin in the air"; return 0; }
        for (int k = 0; k < 3; k++) if (!fine(v[k], 1e5f)) { *why = "a place is outside the city"; return 0; }
        memcpy(from ? t[i].from : t[i].at, v, 12);
        if (!from && n > 4) { if (!fine(v[3], 7.0f)) { *why = "facing is an angle in radians"; return 0; } t[i].face = v[3]; }
    }
    memcpy(s_scene, t, sizeof t);
    return 1;
}
int  pc_fpslab_asked(void) { return s_fps; }
void pc_fpslab_stop(const char* why) { s_stop = why; }
int  pc_fpslab_need(void) { const int s = s_state; return s >= SETTLE && s <= RUN ? s_scene[s_at].need : FPL_NEED_NOTHING; }
static void finish(const char* said)
{
    if (*said) put("# stopped %s\n", said); else put("# complete\n");
    s_said = said;
    __atomic_store_n(&s_state, OVER, __ATOMIC_RELEASE);
}
int pc_fpslab_over(const char** said)
{
    const int s = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
    if (s >= SETTLE && s <= RUN && now_ms() - s_tick_ms > LOST_MS) { finish("The game left play."); s_kept = 0; }
    if (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != OVER || s_kept) return 0;
    if (said) *said = s_said;
    return 1;
}
size_t pc_fpslab_so_far(int* scenes, char* out, size_t cap)           /* (the text only grows: what is before the mark stays) */
{
    if (scenes) *scenes = __atomic_load_n(&s_over_n, __ATOMIC_ACQUIRE);
    const size_t n = __atomic_load_n(&s_mark, __ATOMIC_ACQUIRE);
    if (out && s_text && n < cap) { memcpy(out, s_text, n); out[n] = 0; }
    return n;
}
size_t pc_fpslab_text(char* out, size_t cap)
{
    if (!s_text) return 0;
    static const char cut[] = "# cut the text did not fit\n";
    const size_t n = s_len + (s_full ? sizeof cut - 1 : 0);
    if (out && n < cap) { memcpy(out, s_text, s_len); memcpy(out + s_len, cut, n - s_len); out[n] = 0; }
    return n;
}

/* ---- the script ---------------------------------------------------------------------------------------------------------------- */
static void script(const fpl_scene* s, int tick, int fps, uint32_t skip, uint32_t* buttons, uint32_t* sticks)
{
    int v[4] = { 0, 0, 0, 0 };
    *buttons = 0;
    const long long now = (long long)tick * BEAT - (s->heard ? fps - BEAT : 0);   /* in 1/30 s, times fps: whole numbers, no rounding; `heard`: 1/30 s - a frame later */
    for (int i = 0; i < FPL_PRESSES; i++) {
        const fpl_press* p = &s->press[i];
        if (now < (long long)p->from * fps || now >= (long long)p->to * fps || (skip >> i & 1u)) continue;
        if (p->on > 0 && (now - (long long)p->from * fps) % ((long long)(p->on + p->off) * fps) >= (long long)p->on * fps) continue;
        *buttons |= p->buttons;
        v[0] += p->lx; v[1] += p->ly; v[2] += p->rx; v[3] += p->ry;
    }
    *sticks = 0;
    for (int i = 0; i < 4; i++) *sticks |= (uint32_t)(v[i] < -127 ? 1 : v[i] > 127 ? 255 : v[i] + 128) << (8 * i);
}

void pc_fpslab_script(const fpl_scene* s, int tick, int fps, uint32_t* buttons, uint32_t* sticks) { script(s, tick, fps, 0, buttons, sticks); }

/* ---- what is written down ------------------------------------------------------------------------------------------------------- */
static void columns(void)
{
    put("scene\tt\tx\ty\tz\tvx\tvy\tvz\town_speed\tcam_yaw\tcam_pitch\tenergy\thealth\tground\tjump\tfall\tstate\tclimb\tday\tworld_ticks\tbuttons"
        "\town_step\tpad_held\tpad_lx\tpad_ly\tpad_rx\tpad_ry");
    for (int i = 1; i <= FPL_THINGS; i++) put("\tid%d\tclass%d\tbody%d\tx%d\ty%d\tz%d\tspeed%d", i, i, i, i, i, i, i);
    put("\n");
}
static void sample(const pc_fpslab_in* in, double t, uint32_t buttons)
{
    float v[3] = { 0, 0, 0 };
    const double dt = t - s_was_t;
    if (dt > 0.0) for (int i = 0; i < 3; i++) v[i] = (float)((double)(in->pos[i] - s_was[i]) / dt);
    memcpy(s_was, in->pos, sizeof s_was); s_was_t = t;
    const float* o = in->own_speed;
    put("%s\t%.5f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.5f\t%.5f\t%.4f\t%.4f\t%d\t%d\t%d\t%d\t%d\t%.4f\t%u\t%04x\t%.5f\t%08x\t%.2f\t%.2f\t%.2f\t%.2f", s_scene[s_at].name, t,
        (double)in->pos[0], (double)in->pos[1], (double)in->pos[2], (double)v[0], (double)v[1], (double)v[2],
        (double)sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]), (double)in->cam_yaw, (double)in->cam_pitch, (double)in->energy, (double)in->hp,
        in->ground, in->jump, in->fall, in->state, in->climb, (double)in->day, in->world_ticks, buttons,
        (double)in->own_step, in->pad, (double)in->stick[0], (double)in->stick[1], (double)in->stick[2], (double)in->stick[3]);
    for (int i = 0; i < in->things && i < FPL_THINGS; i++) {
        const fpl_thing* q = &in->thing[i];
        if (s_scene[s_at].need == FPL_NEED_SHOTS) {                   /* only what flies, not what lies ready somewhere */
            int on = 0;
            for (int j = 0; j < s_shots; j++) on |= s_shot[j].key == q->key && s_shot[j].flying;
            if (!on) continue;
        }
        double speed = 0.0;
        int j = 0;
        while (j < FPL_THINGS && s_thing_was[j].key != q->key) j++;
        if (j < FPL_THINGS && t > s_thing_was[j].t) speed = (double)apart(q->at, s_thing_was[j].at) / (t - s_thing_was[j].t);
        if (j == FPL_THINGS) {                                        /* a new one: the place of the one seen longest ago */
            j = 0;
            for (int k = 1; k < FPL_THINGS; k++) if (s_thing_was[k].t < s_thing_was[j].t) j = k;
        }
        s_thing_was[j].key = q->key; s_thing_was[j].t = t;
        memcpy(s_thing_was[j].at, q->at, sizeof q->at);
        put("\t%08x\t%d\t%d\t%.2f\t%.2f\t%.2f\t%.2f", q->key, q->cls, q->body, (double)q->at[0], (double)q->at[1], (double)q->at[2], speed);
    }
    put("\n");
}
static void shots(const pc_fpslab_in* in, double t, int first)        /* thrown things: when one starts to fly, when it is gone */
{
    enum { ROOM = (int)(sizeof s_shot / sizeof s_shot[0]) };
    if (first) s_shots = 0;
    const int n = in->things < FPL_THINGS ? in->things : FPL_THINGS;
    for (int j = 0; j < s_shots; j++) {
        int i = 0;
        while (i < n && in->thing[i].key != s_shot[j].key) i++;
        if (i < n && apart(in->thing[i].at, s_shot[j].at) < 500.0f) continue;
        if (s_shot[j].flying) event(t, "gone", 0.0, s_shot[j].at, s_shot[j].key);     /* (or back at the place where they lie ready) */
        s_shot[j] = s_shot[--s_shots]; j--;
    }
    for (int i = 0; i < n; i++) {
        const fpl_thing* q = &in->thing[i];
        int j = 0;
        while (j < s_shots && s_shot[j].key != q->key) j++;
        const int known = j < s_shots;
        if (!known) { if (s_shots >= ROOM) continue; s_shots++; s_shot[j].key = q->key; s_shot[j].flying = 0; }
        if (!first && !s_shot[j].flying && (!known || apart(q->at, s_shot[j].at) > 0.5f)) { s_shot[j].flying = 1; event(t - seconds(1), "thrown", q->cls, q->at, q->key); }
        memcpy(s_shot[j].at, q->at, sizeof q->at);
    }
}
static void changes(const pc_fpslab_in* in, double t)                 /* what begins is dated at its frame's start, what ends at its frame's end: */
{                                                                     /* a jump is then not a frame shorter at 30 than at 300 */
    const pc_fpslab_in* was = &s_last;
    const int up = !in->ground || fabsf(in->own_speed[2]) > (s_up ? 100.0f : 150.0f);     /* (`ground` stays set until half a metre above it) */
    if (up != s_up) {
        if (!up && s_top_open) event(s_top_t, "top", (double)s_top[2], s_top, 0);
        if (!up) event(t, "on_ground", 0.0, in->pos, 0); else event(t - seconds(1), "off_ground", 0.0, was->pos, 0);
        s_up = s_top_open = up;
        if (s_top_open) { memcpy(s_top, was->pos, sizeof s_top); s_top_t = t; }
    }
    if (s_top_open && in->pos[2] > s_top[2]) { memcpy(s_top, in->pos, sizeof s_top); s_top_t = t; }
    if (in->jump != was->jump) event(t, "jump_state", in->jump, in->pos, 0);
    if (in->fall != was->fall) event(t, "fall_state", in->fall, in->pos, 0);
    if (in->climb != was->climb) event(t, in->climb ? "climb_on" : "climb_off", 0.0, in->pos, 0);
}
void pc_fpslab_bus(int ev, int n, const uint32_t kind[], const uint32_t value[])
{
    static const struct { int ev; const char* name; } k[] = { { 11, "hit" }, { 12, "npc_beaten" }, { 14, "npc_dead" }, { 37, "fell_far" }, { 65, "jumped" },
        { 66, "landed" }, { 67, "hold_changed" }, { 68, "hold_left" }, { 69, "hold_reached" }, { 80, "power" }, { 107, "npc_down" } };
    if (s_state != RUN) return;
    int i = 0;
    while (i < (int)(sizeof k / sizeof k[0]) && k[i].ev != ev) i++;
    if (i == (int)(sizeof k / sizeof k[0])) return;
    double v = 0.0;
    uint32_t who = 0;
    int have = 0;
    for (int j = 0; j < n && j < 16; j++) {
        if (kind[j] <= 1u && !who) who = value[j];
        else if (kind[j] == 4u && !have) { v = (int32_t)value[j]; have = 1; }
    }
    event(seconds(s_k + 1), k[i].name, v, s_last.pos, who);           /* raised inside the frame that ends then */
}

static void pad_seen(int who, uint32_t bits, float x, float y)       /* 0 the script's, 1 the game's: of the frame that ends now */
{
    if (bits) { if (!s_pad[who].frames++) s_pad[who].first = s_k - 1; s_pad[who].bits |= bits; }
    const float l = sqrtf(x * x + y * y);
    if (l > s_pad[who].most + 0.01f) { if (s_pad[who].most <= 0.0f) s_pad[who].most_first = s_k - 1; s_pad[who].most = l; s_pad[who].x = x; s_pad[who].y = y; }
}
static void reads(const pc_fpslab_in* in)                             /* when the game's own code has a press: delays are counted from there */
{
    const uint32_t b = in->pad & ~s_held;
    const float l = sqrtf(in->stick[0] * in->stick[0] + in->stick[1] * in->stick[1]);
    if (b) event(seconds(s_k - 1), "read", 0.0, s_last.pos, b);
    if (l > 0.5f && !s_leans) event(seconds(s_k - 1), "read_stick", (double)l, s_last.pos, 0);
    s_held = in->pad; s_leans = l > 0.5f;
}
static void pad_said(void)
{
    static const char* const name[2] = { "script", "game" };
    put("# pad %s", s_scene[s_at].name);
    for (int i = 0; i < 2; i++)
        put(" %s %x from %.3f for %.3f stick %.2f %.2f from %.3f", name[i], s_pad[i].bits, s_pad[i].frames ? seconds(s_pad[i].first) : -1.0, seconds(s_pad[i].frames),
            (double)s_pad[i].x, (double)s_pad[i].y, s_pad[i].most > 0.0f ? seconds(s_pad[i].most_first) : -1.0);
    put("\n");
}

/* ---- a frame --------------------------------------------------------------------------------------------------------------------- */
static void to_place(pc_fpslab_out* o)
{
    o->place = 1; o->turn = 1; o->yaw = s_face; o->pitch = s_scene[s_at].pitch;
    memcpy(o->pos, s_place, sizeof o->pos);
    o->pos[2] += LIFT;
}
static void enter(int at, const pc_fpslab_in* in, pc_fpslab_out* o)
{
    const fpl_scene* s = &s_scene[at];
    s_at = at; s_t = s_extra = 0.0f; s_replaced = s_pick = s_found = s_moved = 0;
    s_new_area = !s_kept || apart(in->pos, s->at) > 5000.0f;
    memcpy(s_place, s->at, sizeof s_place); s_face = s->face;
    s_enter_ms = s_tick_ms;
    s_state = SETTLE;
    o->seed = 1; o->seed_value = SEED + 2u * (uint32_t)at;
    o->full = 1;
    s_want = in->held || in->climb;
    if (!s_want) to_place(o);
}
static const char* interrupted(const pc_fpslab_in* in, float dt)
{
    if (s_stop) return s_stop;
    if (in->mission) return "A mission began.";
    if (in->down) return "Cole went down.";
    s_off = in->scripted || !in->gameplay ? s_off + dt : 0.0f;        /* (a camera cut can read as "not play" for a moment) */
    return s_off > 0.75f ? "A cutscene began." : NULL;
}
void pc_fpslab_picked(int found, const float at[3])
{
    if (s_pick != 1) return;
    s_pick = 2;
    s_found = found > 0 && fine(at[0], 1e5f) && fine(at[1], 1e5f) && fine(at[2], 1e5f) ? found : 0;
    if (s_found) memcpy(s_found_at, at, sizeof s_found_at);
    else put("# missing %s nothing was found near it\n", s_scene[s_at].name);
}
static void settle(const pc_fpslab_in* in, pc_fpslab_out* o, float dt)
{
    const fpl_scene* s = &s_scene[s_at];
    s_t += dt;
    if (s_want) {                                                     /* let go first */
        if (!in->held && !in->climb) { s_want = 0; s_t = 0.0f; to_place(o); return; }
        if (s_t > 8.0f) { finish("Cole held on to something and could not be moved."); return; }
        o->buttons = (int)(s_t * 60.0f + 0.5f) % 16 < 8 ? B_CIRCLE : 0u;
        return;
    }
    if (in->pos[2] < s_place[2] - 150.0f && s_replaced < 600 && s_replaced++ % 6 == 0) { to_place(o); return; }    /* the ground was not there yet */
    if ((s->need == FPL_NEED_CAR || s->need == FPL_NEED_PERSON) && !s_pick && s_t >= 0.3f && !in->streaming) {
        if (in->driving && s_extra < TRAFFIC_GOES) { s_extra += dt; return; }                                       /* the road is not free yet */
        if (in->driving) put("# %s: %d cars drive there\n", s->name, in->driving);
        s_extra = 0.0f;
        s_pick = 1;
        o->pick = s->need; memcpy(o->pos, s->at, sizeof o->pos);
        return;
    }
    if (s->need == FPL_NEED_CAR && s_pick == 2 && s_found && !s_moved) {
        s_moved = 1;
        o->lift = 1; o->yaw = s->face;
        o->pos[0] = s->at[0] + CAR_AHEAD * cosf(s->face); o->pos[1] = s->at[1] + CAR_AHEAD * sinf(s->face); o->pos[2] = in->pos[2] + CAR_UP;
        memcpy(s_car, o->pos, sizeof s_car);
        s_t = 0.0f;
        return;
    }
    if (s_moved == 1 && s_t >= 1.0f && in->things > 0 && apart(in->thing[0].at, s_car) > 300.0f) {                  /* it would not be moved: Cole goes there, 4.5 m from it, on his side */
        s_moved = 2;
        put("# car not moved: it is at %.0f %.0f %.0f\n", (double)in->thing[0].at[0], (double)in->thing[0].at[1], (double)in->thing[0].at[2]);
        float dx = s->at[0] - s_found_at[0], dy = s->at[1] - s_found_at[1];
        const float l = sqrtf(dx * dx + dy * dy);
        if (l > 1.0f) { dx /= l; dy /= l; } else { dx = 1.0f; dy = 0.0f; }
        s_place[0] = s_found_at[0] + dx * 450.0f; s_place[1] = s_found_at[1] + dy * 450.0f;
        s_face = atan2f(-dy, -dx);
        s_t = 0.0f;
        to_place(o);
        return;
    }
    if (s_t < s->settle || (s_new_area && s_tick_ms - s_enter_ms < (double)s->settle * 1000.0)) return;           /* the disk is no faster on a fast PC */
    const int ready = !in->streaming && in->ground && fabsf(turn_of(in->cam_yaw - s_face)) < 0.03f;
    if (!ready && s_extra < (in->streaming || !in->ground ? EXTRA : EXTRA_CAMERA)) { s_extra += dt; return; }
    if (!ready) put("# unready %s streaming %d ground %d camera %.3f instead of %.3f\n", s->name, in->streaming, in->ground, (double)in->cam_yaw, (double)s_face);
    s_state = WARM; s_k = 0;
}
static void begin(const pc_fpslab_in* now, pc_fpslab_out* o)          /* time 0 of a scene */
{
    const fpl_scene* s = &s_scene[s_at];
    pc_fpslab_in in = *now;                                           /* what is done now is not in it yet */
    o->seed = 1; o->seed_value = SEED + 2u * (uint32_t)s_at + 1u;
    if (s->air) {
        o->place = 1; o->yaw = s->face;
        memcpy(o->pos, s->from, sizeof o->pos); memcpy(in.pos, s->from, sizeof in.pos);
        in.ground = 0;
    }
    if (s->low) { o->low = 1; in.hp = 0.4f * in.hp_max; in.energy = 0.1f * in.energy_max; }
    if (s->need == FPL_NEED_PERSON && s_found) {
        o->lift = o->kill = 1; o->yaw = s->face;
        o->pos[0] = s->at[0] + 400.0f * cosf(s->face); o->pos[1] = s->at[1] + 400.0f * sinf(s->face); o->pos[2] = s->at[2] + 400.0f;
        if (in.things > 0) memcpy(in.thing[0].at, o->pos, sizeof o->pos);
    }
    s_state = RUN; s_k = 0; s_next = 1; s_wrong = s_scaled = s_own = 0; s_least = 1.0f; s_least_by = -1; s_falling = 0; s_scale_was = in.scale; s_longest = 0.0; s_run_ms = s_before_ms = s_tick_ms;
    s_skip = 0; s_held = in.pad; s_leans = sqrtf(in.stick[0] * in.stick[0] + in.stick[1] * in.stick[1]) > 0.5f;
    memset(s_pad, 0, sizeof s_pad);
    memcpy(s_was, in.pos, sizeof s_was); s_was_t = 0.0;
    memset(s_thing_was, 0, sizeof s_thing_was);
    s_top_open = s_up = s->air;
    memcpy(s_top, in.pos, sizeof s_top); s_top_t = 0.0;
    if (s->need == FPL_NEED_SHOTS) shots(&in, 0.0, 1);
    event(0.0, "start", (double)s_face, in.pos, in.cole);
    event(0.0, "world_ticks", in.world_ticks, in.pos, 0);
    event(0.0, "day", (double)in.day, in.pos, 0);
    s_last = in;
    uint32_t b, st;
    pc_fpslab_script(s, 0, s_fps, &b, &st);
    sample(&in, 0.0, b);
}
static void leave(const pc_fpslab_in* in, pc_fpslab_out* o)           /* a scene is over */
{
    const double t = seconds(s_k);
    if (s_top_open) event(s_top_t, "top", (double)s_top[2], s_top, 0);
    event(t, "world_ticks", in->world_ticks, in->pos, 0);
    event(t, "day", (double)in->day, in->pos, 0);
    event(t, "end", 0.0, in->pos, 0);
    put("# frames %s %d wrong %d scaled %d real %.2f own %d least %.3f by %d longest %.1f falling %d\n", s_scene[s_at].name, s_k, s_wrong, s_scaled, (s_tick_ms - s_run_ms) / 1000.0, s_own,
        (double)s_least, s_least_by, s_longest, s_falling);
    pad_said();
    __atomic_store_n(&s_mark, s_len, __ATOMIC_RELEASE);
    __atomic_store_n(&s_over_n, s_over_n + 1, __ATOMIC_RELEASE);
    int at = s_at + 1;
    while (at < FPL_SCENES && !(s_only >> at & 1)) at++;
    if (at < FPL_SCENES) enter(at, in, o); else finish("");
}
void pc_fpslab_tick(const pc_fpslab_in* in, pc_fpslab_out* o)
{
    memset(o, 0, sizeof *o);
    o->step = SLOW; o->sticks = MIDDLE;
    if (s_state == OFF) return;
    s_tick_ms = now_ms();
    const float dt = in->dt > 0.0f && in->dt < 0.2f ? in->dt : 0.0f;
    const float step = (float)(1.0 / (double)s_fps);
    if (s_state == WAIT) {                                            /* three quiet seconds of play first */
        if (s_stop) { finish(s_stop); return; }
        s_quiet = in->refusal ? 0.0 : s_quiet + (double)dt;
        if (in->refusal && in->refusal != s_refusal) { s_refusal = in->refusal; fprintf(stderr, "[fpslab] waits: %s\n", s_refusal); }
        if (s_quiet < QUIET) return;
        for (int i = 0; i < FPL_SCENES; i++) if (s_only >> i & 1)
            put("# scene %s length %.3f at %.1f %.1f %.1f facing %.4f: %s\n", s_scene[i].name, s_scene[i].length / (double)BEAT, (double)s_scene[i].at[0],
                (double)s_scene[i].at[1], (double)s_scene[i].at[2], (double)s_scene[i].face, s_scene[i].says);
        put("# camera one frame older than its row\n");
        columns();
        o->keep = 1;
        int at = 0;
        while (!(s_only >> at & 1)) at++;
        enter(at, in, o);
        s_kept = 1;
    } else if (s_state != OVER) {
        const char* why = interrupted(in, dt);
        const fpl_scene* s = &s_scene[s_at];
        if (why) finish(why);
        else if (s_state == SETTLE) settle(in, o, dt);
        else if (s_state == WARM) {                                   /* the lab's step already: what is smoothed over frames gets used to it */
            if (++s_k >= (int)(WARM_FOR * s_fps)) begin(in, o);
        } else {
            s_k++;
            const double t = seconds(s_k);
            const long long now = (long long)s_k * BEAT;
            s_wrong += !(fabsf(in->dt - step) < 1e-5f);
            const int falls = in->fall_scale > 0.1f && in->fall_scale < 0.9999f;
            s_falling += falls;
            s_scaled += !(fabsf(in->scale / (falls ? in->fall_scale : 1.0f) - 1.0f) < 1e-3f);      /* by anything else */
            if (in->scale < s_least) { s_least = in->scale; s_least_by = in->slow_by; }
            if (s_tick_ms - s_before_ms > s_longest) s_longest = s_tick_ms - s_before_ms;
            s_before_ms = s_tick_ms;
            s_own += !(fabsf(in->own_step - in->dt * in->scale) < 0.02f * step || fabsf(in->own_step - in->dt * s_scale_was) < 0.02f * step);     /* (the frame's length was made before he fell faster or landed) */
            s_scale_was = in->scale;
            pad_seen(0, s_now_b, (float)((int)(s_now_st & 255u) - 128) / 127.0f, (float)((int)(s_now_st >> 8 & 255u) - 128) / 127.0f);
            pad_seen(1, in->pad, in->stick[0], in->stick[1]);
            reads(in);
            changes(in, t);
            if (s->need == FPL_NEED_SHOTS) shots(in, t, 0);
            s_last = *in;
            const int row = now >= (long long)s_next * s_fps;
            if (row && (s_up || in->climb)) for (int i = 0; i < FPL_PRESSES; i++) if (s->press[i].air && now > (long long)s->press[i].from * s_fps) s_skip |= 1u << i;
            script(s, s_k, s_fps, s_skip, &o->buttons, &o->sticks);
            if (s->need == FPL_NEED_PERSON && s_found && now >= (long long)PUSH_AT * s_fps && now - BEAT < (long long)PUSH_AT * s_fps) {
                o->push = 1; o->speed[0] = PUSH * cosf(s->face); o->speed[1] = PUSH * sinf(s->face);
            }
            if (row) { sample(in, t, o->buttons); s_next++; }
            if (now >= (long long)s->length * s_fps) { o->buttons = 0; o->sticks = MIDDLE; leave(in, o); }
        }
        if (s_state == RUN && s_k == 0) script(s, 0, s_fps, 0, &o->buttons, &o->sticks);
        s_now_b = o->buttons; s_now_st = o->sticks;
    }
    if (s_state == OVER) {
        o->buttons = 0; o->sticks = MIDDLE;
        if (s_kept) { o->restore = 1; __atomic_store_n(&s_kept, 0, __ATOMIC_RELEASE); }
        return;
    }
    o->on = 1;
    o->step = s_state == SETTLE ? SLOW : step;
}
