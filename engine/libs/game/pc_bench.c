/* pc_bench.c -- the benchmark's tour, its clock and its numbers (pc_bench.h says who calls what).
 * Title knowledge for the v1.04 EBOOT. Host tests: tests/test_pc_bench.c. */
#include "../../include/ps3emu/pc_bench.h"
#include "../../include/ps3emu/pc_stats.h"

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

/* ---- THE TOUR: every place and camera point is here --------------------------------------------------------------------
 * To correct a place without a build: <port folder>/work/benchmarks/tour.ini (F2 > Benchmark writes it as "tour_example.ini").
 * A look point is where the camera looks at. T(...) = stand still and look around: a direction and how far down. */
#define T(t, x, y, z, c, s, down) { t, { x, y, z }, { (x) + 1000.0f * (c), (y) + 1000.0f * (s), (z) - (down) } }
#define D7 0.7071f
#define AROUND(sec, x, y, z, down) \
    T(0.0f, x, y, z, 1, 0, down), T((sec) * 0.125f, x, y, z, D7, D7, down), T((sec) * 0.25f, x, y, z, 0, 1, down), \
    T((sec) * 0.375f, x, y, z, -D7, D7, down), T((sec) * 0.5f, x, y, z, -1, 0, down), T((sec) * 0.625f, x, y, z, -D7, -D7, down), \
    T((sec) * 0.75f, x, y, z, 0, -1, down), T((sec) * 0.875f, x, y, z, D7, -D7, down), T(sec, x, y, z, 1, 0, down)

static pcb_station s_tour[PCB_STATIONS_MAX] = {
    { "Street", "people and traffic near the cathedral", 6.0f, 20.0f, { -51253.0f, -26414.0f, 0.0f }, 0.0f, 0, PCB_PAD_NONE, 0.0f,
      9, { AROUND(20.0f, -51253.0f, -26414.0f, 330.0f, 120.0f) } },
    { "Rooftop view", "the whole city from the cathedral's top", 3.0f, 20.0f, { -43695.0f, -22816.0f, 7786.0f }, 0.0f, 0, PCB_PAD_NONE, 0.0f,
      9, { AROUND(20.0f, -43695.0f, -22816.0f, 8200.0f, 250.0f) } },
    { "Fight", "lightning, blasts and smoke", 3.0f, 22.0f, { -42397.0f, -42952.0f, -12.0f }, 1.0663f, 0, PCB_PAD_FIGHT, 0.0f,
      5, { {  0.0f, { -42614.0f, -43346.0f, 248.0f }, { -42107.0f, -42427.0f, 150.0f } },
           {  5.5f, { -42745.0f, -43274.0f, 268.0f }, { -42107.0f, -42427.0f, 150.0f } },
           { 11.0f, { -42614.0f, -43346.0f, 288.0f }, { -42107.0f, -42427.0f, 150.0f } },
           { 16.5f, { -42483.0f, -43418.0f, 268.0f }, { -42107.0f, -42427.0f, 150.0f } },
           { 22.0f, { -42614.0f, -43346.0f, 248.0f }, { -42107.0f, -42427.0f, 150.0f } } } },
    { "Flight", "fast over the city, which loads on the way", 3.0f, 24.0f, { -39150.0f, -49251.0f, 1400.0f }, 1.5708f, 1, PCB_PAD_NONE, 1.2f,
      9, { {  0.0f, { -39150.0f, -49251.0f, 1800.0f }, { 0, 0, 0 } },
           {  3.0f, { -41500.0f, -41000.0f, 2600.0f }, { 0, 0, 0 } },
           {  6.0f, { -47500.0f, -32000.0f, 3400.0f }, { 0, 0, 0 } },
           {  9.0f, { -49500.0f, -22000.0f, 3600.0f }, { 0, 0, 0 } },
           { 12.0f, { -44000.0f, -11000.0f, 3400.0f }, { 0, 0, 0 } },
           { 15.0f, { -34926.0f,  -4893.0f, 3000.0f }, { 0, 0, 0 } },
           { 18.0f, { -24000.0f,  -8500.0f, 2800.0f }, { 0, 0, 0 } },
           { 21.0f, { -17309.0f, -15161.0f, 2900.0f }, { 0, 0, 0 } },
           { 24.0f, { -21500.0f, -23000.0f, 3400.0f }, { 0, 0, 0 } } } },
    { "Cars and loose things", "blasts into the traffic", 3.0f, 20.0f, { -17309.0f, -15161.0f, 0.0f }, 0.0f, 0, PCB_PAD_CARS, 0.0f,
      5, { {  0.0f, { -17859.0f, -15161.0f, 420.0f }, { -16709.0f, -15161.0f, 100.0f } },
           {  5.0f, { -17309.0f, -15711.0f, 460.0f }, { -17309.0f, -14561.0f, 100.0f } },
           { 10.0f, { -16759.0f, -15161.0f, 500.0f }, { -17909.0f, -15161.0f, 100.0f } },
           { 15.0f, { -17309.0f, -14611.0f, 460.0f }, { -17309.0f, -15761.0f, 100.0f } },
           { 20.0f, { -17859.0f, -15161.0f, 420.0f }, { -16709.0f, -15161.0f, 100.0f } } } },
};
#undef T
/* A tour of pictures (PS3_BENCH_SHOTS) may have 1 to PCB_STATIONS_MAX stations; it is not measured. The benchmark keeps its five. */
static int s_ntour = PCB_STATIONS, s_shots;
#undef D7
#undef AROUND

#define STEP (1.0f / 60.0f)
#define FOV 0.9f                                  /* the player's camera in open play, up and down, radians */
#define SEED 0x1F2B0A5Du
#define LOAD_EXTRA 6.0f                           /* the most seconds added to a settling for the city loader */
#define HELD_EXTRA 8.0f                           /* ... for Cole, who may hold on to something and must let go first */
#define PLACE_EVERY 6                             /* carried along: Cole is put at his place this often, in frames */
#define LOST_MS 20000.0

/* ---- what a frame's work is: the rows of pc_stats the result keeps ---- */
static const struct { const char *key, *label, *group, *name, *group2, *name2; int main; } kWork[] = {
    { "objects_updated", "Objects updated",        "World", "object updates run", 0, 0, 1 },
    { "objects_left_out", "Updates left out",      "World", "object updates left out", 0, 0, 0 },
    { "entities",        "Entities",               "World", "entities", 0, 0, 0 },
    { "people",          "People in the city",     "World", "people", 0, 0, 1 },
    { "characters_drawn", "Characters drawn",      "People", "characters drawn", 0, 0, 1 },
    { "poses_made",      "Poses made",             "People", "poses made", 0, 0, 0 },
    { "poses_kept",      "Poses kept",             "People", "poses kept", 0, 0, 0 },
    { "behaviour",       "Behaviour updates",      "People", "behaviour updates run", 0, 0, 0 },
    { "bodies_awake",    "Loose bodies moving",    "Physics", "bodies awake", 0, 0, 1 },
    { "bodies_looked_at", "Bodies looked at",      "Physics", "bodies looked at", 0, 0, 0 },
    { "contacts",        "Contacts solved",        "Physics", "contacts solved", 0, 0, 1 },
    { "game_draws",      "Draws asked for",        "Drawing", "game draws", 0, 0, 0 },
    { "draw_calls",      "Draw calls",             "Drawing", "draw calls", 0, 0, 1 },
    { "triangles",       "Triangles",              "Drawing", "triangles (about)", 0, 0, 1 },
    { "render_passes",   "Render passes",          "Drawing", "render passes", 0, 0, 0 },
    { "shader_switches", "Shader switches",        "Drawing", "shader switches", 0, 0, 0 },
    { "texture_switches", "Texture switches",      "Drawing", "texture switches", 0, 0, 0 },
    { "mesh_switches",   "Mesh switches",          "Drawing", "mesh switches", 0, 0, 0 },
    { "lights",          "Lights",                 "Lights and shadows", "lights", 0, 0, 1 },
    { "lights_drawn",    "Lights drawn",           "Lights and shadows", "lights drawn", 0, 0, 0 },
    { "shadows_redrawn", "Shadow maps redrawn",    "Lights and shadows", "shadow maps redrawn whole", 0, 0, 0 },
    { "city_walked",     "City pieces looked at",  "City", "pieces walked", 0, 0, 0 },
    { "city_drawn",      "City pieces drawn",      "City", "pieces drawn", 0, 0, 0 },
    { "bytes_sent",      "Bytes sent to the card", "Drawing", "texture bytes sent", "People", "pose bytes sent", 1 },
    { "textures_sent",   "Textures sent",          "Drawing", "textures uploaded", 0, 0, 0 },
    { "bytes_read",      "Bytes read from disk",   "Loading", "bytes read", 0, 0, 0 },
    { "shaders_built",   "Shaders built",          "Loading", "shaders built during play", 0, 0, 0 },
    { "pipelines_built", "Pipelines built",        "Drawing", "pipelines built", 0, 0, 0 },
    { "jobs_pc",         "Jobs as PC code",        "Jobs", "as PC code", 0, 0, 0 },
    { "jobs_ps3",        "Jobs as PS3 code",       "Jobs", "as translated code", 0, 0, 0 },
    { "shadow_draws",    "Shadow draws",           "Lights and shadows", "shadow draws", 0, 0, 0 },
};
enum { NWORK = (int)(sizeof kWork / sizeof kWork[0]) };
_Static_assert(NWORK <= PCB_WORK_MAX, "PCB_WORK_MAX");
const char* pc_bench_work(int i, const char** key, int* main)
{
    if (i < 0 || i >= NWORK) return NULL;
    if (key) *key = kWork[i].key;
    if (main) *main = kWork[i].main;
    return kWork[i].label;
}
static const char* const kLimit[] = { "processor", "graphics card", "screen", "not known" };
const char* pc_bench_limit_name(int l) { return kLimit[l >= 0 && l <= PCB_LIMIT_UNKNOWN ? l : PCB_LIMIT_UNKNOWN]; }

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

/* ---- the camera's path: a smooth curve through the points (cubic, the speed at a point from its neighbours) ---- */
static void curve(const pcb_station* s, float t, int look, float out[3])
{
    const pcb_key* k = s->key;
    const int n = s->nkeys;
    if (n < 1) { out[0] = out[1] = out[2] = 0.0f; return; }
#define P(i) (look ? k[i].at : k[i].eye)
    if (!(t > k[0].t) || n == 1) { memcpy(out, P(0), 12); return; }
    if (t >= k[n - 1].t) { memcpy(out, P(n - 1), 12); return; }
    int i = 0;
    while (i + 2 < n && t >= k[i + 1].t) i++;
    const float len = k[i + 1].t - k[i].t, u = (t - k[i].t) / len, u2 = u * u, u3 = u2 * u;
    const int a = i > 0 ? i - 1 : i, b = i + 2 < n ? i + 2 : i + 1;
    for (int c = 0; c < 3; c++) {
        const float p0 = P(i)[c], p1 = P(i + 1)[c];
        const float m0 = (P(i + 1)[c] - P(a)[c]) / (k[i + 1].t - k[a].t) * len, m1 = (P(b)[c] - P(i)[c]) / (k[b].t - k[i].t) * len;
        out[c] = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (3 * u2 - 2 * u3) * p1 + (u3 - u2) * m1;
    }
#undef P
}
void pc_bench_path(const pcb_station* s, float t, float eye[3], float at[3])
{
    if (!(t >= 0.0f)) t = 0.0f;
    if (t > s->length) t = s->length;
    curve(s, t, 0, eye);
    if (s->ahead <= 0.0f) { curve(s, t, 1, at); return; }
    const float end = s->key[s->nkeys - 1].t;
    float t1 = t + s->ahead;
    if (t1 <= end) { curve(s, t1, 0, at); return; }
    /* past the last point: straight on, the way it goes there */
    float a[3], b[3];
    curve(s, end - 0.1f, 0, a);
    curve(s, end, 0, b);
    for (int c = 0; c < 3; c++) at[c] = b[c] + (b[c] - a[c]) * (t1 - end) * 10.0f;
}

const pcb_station* pc_bench_tour(int i) { return i >= 0 && i < s_ntour ? &s_tour[i] : NULL; }
int pc_bench_count(void) { return s_ntour; }

static int put(char* out, size_t cap, size_t* n, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
static int put(char* out, size_t cap, size_t* n, const char* fmt, ...)      /* 0 = full, and stays so */
{
    if (*n >= cap) return 0;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= cap - *n) { *n = cap; return 0; }
    *n += (size_t)k;
    return 1;
}

int pc_bench_tour_text(char* out, size_t cap)
{
    size_t n = 0;
    put(out, cap, &n, "; The benchmark's places. World units are about 1 cm, z is up, angles are radians.\n"
                      "; Save this as tour.ini in the same folder and the next benchmark uses it.\n"
                      "; cole = x y z facing     cam = second  camera x y z  look at x y z     flight = 1: Cole goes with the camera\n");
    for (int i = 0; i < s_ntour; i++) {
        const pcb_station* s = &s_tour[i];
        put(out, cap, &n, "\n[%s]\nsays = %s\nsettle = %g\nlength = %g\ncole = %.1f %.1f %.1f %.4f\nflight = %d\nahead = %g\npad = %d\n",
            s->name, s->says, (double)s->settle, (double)s->length, (double)s->cole[0], (double)s->cole[1], (double)s->cole[2],
            (double)s->face, s->carry, (double)s->ahead, s->pad);
        for (int k = 0; k < s->nkeys; k++)
            put(out, cap, &n, "cam = %g  %.1f %.1f %.1f  %.1f %.1f %.1f\n", (double)s->key[k].t, (double)s->key[k].eye[0],
                (double)s->key[k].eye[1], (double)s->key[k].eye[2], (double)s->key[k].at[0], (double)s->key[k].at[1], (double)s->key[k].at[2]);
    }
    if (n >= cap) { if (cap) out[0] = 0; return 0; }
    return (int)n;
}
static const char* station_wrong(const pcb_station* s)
{
    if (!s->name[0]) return "a station has no name";
    if (!(s->settle >= 0.5f && s->settle <= 30.0f)) return "settle must be 0.5 to 30 seconds";
    if (!(s->length >= 2.0f && s->length <= 60.0f)) return "length must be 2 to 60 seconds";
    if (!(s->ahead >= 0.0f && s->ahead <= 5.0f)) return "ahead must be 0 to 5 seconds";
    if (s->pad < PCB_PAD_NONE || s->pad > PCB_PAD_CARS) return "pad must be 0, 1 or 2";
    if (!fine(s->face, 7.0f)) return "facing must be an angle in radians";
    if (s->nkeys < (s->ahead > 0.0f ? 2 : 1)) return "a station needs camera points";
    for (int c = 0; c < 3; c++) if (!fine(s->cole[c], 1e5f)) return "Cole's place is outside the city";
    for (int k = 0; k < s->nkeys; k++) {
        for (int c = 0; c < 3; c++) if (!fine(s->key[k].eye[c], 1e5f) || !fine(s->key[k].at[c], 1e5f)) return "a camera point is outside the city";
        if (!fine(s->key[k].t, 60.0f) || (k && s->key[k].t < s->key[k - 1].t + 0.1f)) return "camera points must be in order of time";
        float d = 0.0f;
        for (int c = 0; c < 3; c++) d += (s->key[k].at[c] - s->key[k].eye[c]) * (s->key[k].at[c] - s->key[k].eye[c]);
        if (s->ahead <= 0.0f && d < 100.0f) return "a camera point looks at itself";
        if (s->ahead > 0.0f && k) {
            d = 0.0f;
            for (int c = 0; c < 3; c++) d += (s->key[k].eye[c] - s->key[k - 1].eye[c]) * (s->key[k].eye[c] - s->key[k - 1].eye[c]);
            if (d < 100.0f) return "two camera points of a flight are the same";
        }
    }
    return NULL;
}
int pc_bench_tour_parse(const char* text, const char** why)
{
    static pcb_station t[PCB_STATIONS_MAX];
    const int most = s_shots ? PCB_STATIONS_MAX : PCB_STATIONS;
    int n = -1;
    const char* bad = NULL;
    memset(t, 0, sizeof t);
    if (pc_bench_active()) bad = "the benchmark is running";
    for (const char* p = text; !bad && p && *p; ) {
        char line[256];
        size_t l = strcspn(p, "\r\n");
        const size_t c = l < sizeof line - 1 ? l : sizeof line - 1;
        memcpy(line, p, c); line[c] = 0;
        p += l; p += strspn(p, "\r\n");
        char* s = line + strspn(line, " \t");
        for (size_t e = strlen(s); e && (s[e - 1] == ' ' || s[e - 1] == '\t'); ) s[--e] = 0;
        if (!*s || *s == ';' || *s == '#') continue;
        if (*s == '[') {
            char* e = strchr(s, ']');
            if (++n >= most) { bad = s_shots ? "more than 24 stations" : "more than five stations"; break; }
            if (e) *e = 0;
            snprintf(t[n].name, sizeof t[n].name, "%s", s + 1);
            continue;
        }
        char* v = strchr(s, '=');
        if (!v || n < 0) { bad = "a line is not \"name = value\""; break; }
        *v++ = 0;
        v += strspn(v, " \t");
        for (size_t e = strlen(s); e && (s[e - 1] == ' ' || s[e - 1] == '\t'); ) s[--e] = 0;
        pcb_station* q = &t[n];
        if (!strcmp(s, "says")) snprintf(q->says, sizeof q->says, "%s", v);
        else if (!strcmp(s, "settle")) q->settle = (float)atof(v);
        else if (!strcmp(s, "length")) q->length = (float)atof(v);
        else if (!strcmp(s, "ahead")) q->ahead = (float)atof(v);
        else if (!strcmp(s, "flight")) q->carry = atoi(v) != 0;
        else if (!strcmp(s, "pad")) q->pad = atoi(v);
        else if (!strcmp(s, "cole")) { if (sscanf(v, "%f %f %f %f", &q->cole[0], &q->cole[1], &q->cole[2], &q->face) < 4) bad = "cole needs four numbers"; }
        else if (!strcmp(s, "cam")) {
            if (q->nkeys >= PCB_KEYS) { bad = "too many camera points in a station"; break; }
            pcb_key* k = &q->key[q->nkeys++];
            if (sscanf(v, "%f %f %f %f %f %f %f", &k->t, &k->eye[0], &k->eye[1], &k->eye[2], &k->at[0], &k->at[1], &k->at[2]) < 7) bad = "cam needs seven numbers";
        } else bad = "a name is not known";
    }
    if (!bad && (s_shots ? n < 0 : n != PCB_STATIONS - 1)) bad = s_shots ? "it has no station" : "it needs five stations";
    for (int i = 0; !bad && i <= n; i++) bad = station_wrong(&t[i]);
    if (why) *why = bad;
    if (bad) return 0;
    memcpy(s_tour, t, sizeof s_tour);
    s_ntour = n + 1;
    return 1;
}
uint32_t pc_bench_tour_id(void)
{
    static char text[16384];                      /* (the numbers as written: the same from a file and from the table) */
    const int n = pc_bench_tour_text(text, sizeof text);
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (unsigned char)text[i]) * 16777619u;
    return h;
}

/* ---- the tour as it runs -------------------------------------------------------------------------------------------------- */
enum { IDLE, SETTLE, RUN, DONE };
static volatile int s_state, s_at, s_phase;       /* the station; measuring: station + 1 (the draw thread reads it) */
static volatile int s_ask, s_kept, s_steps, s_saves;
static const char* volatile s_stop;
static const char* volatile s_said = "";
static volatile uint32_t s_ticks;
static volatile double s_tick_ms;
static float s_t, s_extra;                        /* the game's thread: seconds into the settling or the station */
static int s_cut, s_wait_ok, s_off, s_replaced;
static long long s_measured, s_exact;
static float s_day;
static int s_held, s_want, s_loads[PCB_STATIONS_MAX];  /* Cole holds on to something; he is not at his place yet; frames with loads waiting */
static double s_enter_ms, s_real = 1000.0;        /* a settling is as long on the wall clock too: the disk is no faster on a fast PC */
/* the frame-rate lab (pc_fpslab.h) plays its own scenes and borrows the hold on the clock, the pad and the saves */
static volatile int s_guest, s_guest_saves;
static volatile uint32_t s_guest_step, s_guest_buttons, s_guest_sticks;

/* Pictures of the same places from two builds or two settings (PS3_BENCH_SHOTS): the camera and the tour's clock stand still for
 * SHOT_HOLD frames at every SHOT_EVERY steps, so the picture is of that place however late it is taken. People and cars go on. */
enum { SHOT_EVERY = 150, SHOT_FROM = 75, SHOT_HOLD = 120, SHOT_ASK = 60 };
static volatile int s_hold;                       /* (the game's thread writes it) */
/* PS3_BENCH_FLIP: a second picture (number + 50) of the same still moment with a live switch the other way round: the same cars,
 * lamps and smoke, so what differs is that switch's own */
int pc_bench_shot_flip(void) { return s_shots == 2 && s_hold > SHOT_HOLD; }
static volatile int s_shot_due;                   /* 1 + station * 1000 + number, 0 = none */
void pc_bench_shots(int on) { s_shots = on; }
int pc_bench_shot_due(int* station, int* n)
{
    const int d = __atomic_exchange_n(&s_shot_due, 0, __ATOMIC_ACQ_REL);
    if (!d) return 0;
    *station = (d - 1) / 1000; *n = (d - 1) % 1000;
    return 1;
}

void pc_bench_ask(int script)
{
    if (pc_bench_active() || s_state == DONE) return;
    s_said = "";
    s_stop = NULL;
    s_tick_ms = now_ms();
    s_ask = script ? 2 : 1;
}
void pc_bench_stop(const char* why) { if (pc_bench_active()) s_stop = why; else s_ask = 0; }
static int touring(void) { const int s = s_state; return s == SETTLE || s == RUN; }
int  pc_bench_active(void) { return touring() || s_guest; }
int  pc_bench_waiting(void) { return s_ask != 0; }
const char* pc_bench_message(void) { return s_said; }
int pc_bench_station(int* measuring, float* part)
{
    if (!touring()) return -1;
    const int at = s_at;
    float all = 0.0f, done = 0.0f;
    for (int i = 0; i < s_ntour; i++) {
        const float l = s_tour[i].settle + s_tour[i].length;
        all += l;
        if (i < at) done += l;
    }
    done += (s_state == RUN ? s_tour[at].settle : 0.0f) + s_t;
    if (measuring) *measuring = s_state == RUN;
    if (part) *part = done < all ? done / all : 1.0f;
    return at;
}

const char* pc_bench_refusal(const pc_bench_in* in)
{
    if (!in->camera_ok) return "This copy of the game cannot drive the camera, so there is no benchmark here.";
    if (in->mission)    return "Not during a mission. Finish or leave the mission first.";
    if (in->scripted || !in->gameplay) return "Not during a cutscene. Wait until you can move Cole.";
    if (in->down)       return "Not now: Cole is down.";
    if (in->held)       return "Cole is holding on to something. Stand on the ground first.";
    if (in->saving)     return "The game is saving. Try again in a moment.";
    return NULL;
}
static const char* interrupted(const pc_bench_in* in)
{
    if (s_stop) return s_stop;
    if (in->mission) return "A mission began, so the benchmark stopped.";
    if (in->down) return "Cole went down, so the benchmark stopped.";
    s_off = in->scripted || !in->gameplay ? s_off + 1 : 0;      /* (a camera cut can read as "not play" for a moment) */
    return s_off > 45 ? "A cutscene began, so the benchmark stopped." : NULL;
}
static void enter(int at, const pc_bench_in* in, pc_bench_out* o)
{
    const pcb_station* s = &s_tour[at];
    s_at = at; s_t = 0.0f; s_extra = 0.0f; s_cut = 1; s_replaced = 0; s_steps = 0;
    s_state = SETTLE; s_enter_ms = s_tick_ms; s_loads[at] = 0;
    o->seed = 1; o->seed_value = SEED + 2u * (uint32_t)at;
    s_want = in->held;
    if (!s_want) { o->place = 1; o->turn = 1; memcpy(o->pos, s->cole, 12); o->yaw = s->face; }
}
static void leave(int state, const char* said, pc_bench_out* o)
{
    s_phase = 0;
    s_state = state;
    s_stop = NULL;
    s_said = said;
    if (s_kept) { s_kept = 0; o->restore = 1; }
}
/* a little behind the camera and below it: out of its sight */
static void carry_cole(const pcb_station* s, pc_bench_out* o)
{
    float eye[3], at[3];
    pc_bench_path(s, s_state == RUN ? s_t : 0.0f, eye, at);
    const float dx = at[0] - eye[0], dy = at[1] - eye[1], l = sqrtf(dx * dx + dy * dy);
    const float ux = l > 1.0f ? dx / l : 1.0f, uy = l > 1.0f ? dy / l : 0.0f;
    o->place = 1; o->turn = 0;
    o->pos[0] = eye[0] - ux * 350.0f; o->pos[1] = eye[1] - uy * 350.0f; o->pos[2] = eye[2] - 300.0f;
    o->yaw = atan2f(uy, ux);
}
void pc_bench_tick(const pc_bench_in* in, pc_bench_out* o)
{
    memset(o, 0, sizeof *o);
    __atomic_store_n(&s_ticks, s_ticks + 1u, __ATOMIC_RELEASE);
    s_tick_ms = now_ms();
    s_held = in->held;
    if (!pc_bench_active()) {
        if (s_kept) { s_kept = 0; o->restore = 1; return; }     /* stopped while Cole was away (a loading screen) */
        if (!s_ask || s_state == DONE) return;
        const char* no = pc_bench_refusal(in);
        if (s_ask == 2) {                                       /* a script: three quiet seconds of play first */
            s_wait_ok = no ? 0 : s_wait_ok + 1;
            if (s_wait_ok < 180) return;
        } else if (no) { s_ask = 0; s_said = no; return; }
        s_ask = 0; s_wait_ok = 0; s_off = 0; s_saves = 0; s_measured = s_exact = 0;
        s_kept = 1;
        s_day = in->day;
        o->keep = 1;
        enter(0, in, o);
        return;
    }
    const char* why = interrupted(in);
    if (why) { leave(IDLE, why, o); return; }
    const float dt = in->dt > 0.0f && in->dt < 0.2f ? in->dt : 0.0f;
    const pcb_station* s = &s_tour[s_at];
    if (s_shots && s_state == RUN && s_steps % SHOT_EVERY == SHOT_FROM && s_hold < (s_shots == 2 ? 2 * SHOT_HOLD : SHOT_HOLD)) {
        s_hold = s_hold + 1;
        if (s_hold % SHOT_HOLD == SHOT_ASK) __atomic_store_n(&s_shot_due, 1 + s_at * 1000 + s_steps / SHOT_EVERY + (s_hold > SHOT_HOLD ? 50 : 0), __ATOMIC_RELEASE);
        if (s->carry && s_hold % PLACE_EVERY == 0) carry_cole(s, o);      /* he would fall for as long as the picture takes */
        return;
    }
    s_hold = 0;
    s_t += dt;
    if (s_state == RUN) {
        s_measured++;
        s_exact += fabsf(dt - STEP) < 1e-5f;
        s_steps = s_steps + 1;
        s_loads[s_at] += in->streaming != 0;
        if (s_t >= s->length - 0.5f * STEP) {
            s_phase = 0;
            if (s_at + 1 >= s_ntour) {        /* a picture tour of its own length has no result */
                if (s_ntour == PCB_STATIONS) leave(DONE, "", o);
                else leave(IDLE, "The pictures are taken.", o);
                return;
            }
            enter(s_at + 1, in, o);
            return;
        }
    } else {
        if (s_want && !in->held) { s_want = 0; o->place = 1; o->turn = 1; memcpy(o->pos, s->cole, 12); o->yaw = s->face; return; }
        if (s_want && s_t >= s->settle + HELD_EXTRA) { leave(IDLE, "Cole held on to something and could not be moved, so the benchmark stopped.", o); return; }
        if (s_want) return;
        if (s_t >= s->settle && s_tick_ms - s_enter_ms < (double)s->settle * s_real) s_t = s->settle;
        else if (in->streaming && s_t >= s->settle && s_extra < LOAD_EXTRA) { s_extra += dt; s_t = s->settle; }
        else if (s_t >= s->settle) {
            s_t = 0.0f; s_steps = 0;
            s_state = RUN;
            if (s_ntour == PCB_STATIONS) __atomic_store_n(&s_phase, s_at + 1, __ATOMIC_RELEASE);      /* measured */
            o->seed = 1; o->seed_value = SEED + 2u * (uint32_t)s_at + 1u;
        }
    }
    const int k = s_state == RUN ? s_steps : (int)(s_t * 60.0f + 0.5f);
    if (s->carry && k % PLACE_EVERY == 0) carry_cole(s, o);
    else if (!s->carry && in->pos[2] < s->cole[2] - 150.0f && s_state == SETTLE && s_replaced < 60 && k % PLACE_EVERY == 0) {
        s_replaced++;                                           /* the ground was not there yet: he fell through */
        o->place = 1; memcpy(o->pos, s->cole, 12); o->yaw = s->face;
    }
}

int pc_bench_camera(float eye[3], float at[3], float* fov, int* cut)
{
    if (!touring()) return 0;
    pc_bench_path(&s_tour[s_at], s_state == RUN ? s_t : 0.0f, eye, at);
    *fov = FOV;
    *cut = s_cut;
    s_cut = 0;
    return 1;
}

/* What Cole does in the two stations with effects: the same presses on the same frames. Cole aims all the time. */
enum { B_L1 = 1 << 10, B_R1 = 1 << 11, B_CIRCLE = 1 << 13, B_CROSS = 1 << 14, B_SQUARE = 1 << 15 };
uint32_t pc_bench_pad(void)
{
    uint32_t b = 0, x = 128;
    if (s_guest) return (s_guest_buttons & 0xFFFFu) | (s_guest_sticks & 0xFF0000u);
    if (s_held && pc_bench_active()) return (s_ticks % 16u < 8u ? B_CIRCLE : 0u) | x << 16;     /* let go: he is needed elsewhere */
    if (s_state == RUN) {
        const int n = s_steps, kind = s_tour[s_at].pad;
        if (kind != PCB_PAD_NONE && n >= 20) b |= B_L1;
        if (kind == PCB_PAD_FIGHT && n >= 50) {                 /* bolts, a blast every 3 s, a grenade every 4 */
            const int blast = n % 180, nade = (n + 90) % 240;
            if (blast < 8) b |= B_CROSS;
            else if (nade < 8) b |= B_SQUARE;
            else if (blast > 40 && n % 14 < 7) b |= B_R1;
        } else if (kind == PCB_PAD_CARS && n >= 50) {           /* a blast every 0.8 s, all around him */
            if (n % 48 < 8) b |= B_CROSS;
            x = 176;
        }
    }
    return b | x << 16;
}

uint32_t pc_bench_sticks(void)
{
    return s_guest ? s_guest_sticks : 0x80008080u | (pc_bench_pad() & 0xFF0000u);
}
const char* pc_bench_guest(int on, float step, uint32_t buttons, uint32_t sticks)
{
    if (touring() || s_ask) return NULL;
    const char* why = s_guest ? s_stop : NULL;
    s_stop = NULL;
    if (!on) { s_guest = 0; return why; }
    s_tick_ms = now_ms();
    s_guest_buttons = buttons; s_guest_sticks = sticks;
    if (!(step >= 0.0009f && step <= 0.034f)) step = STEP;
    uint32_t bits;
    memcpy(&bits, &step, 4);
    s_guest_step = bits;
    __atomic_store_n(&s_ticks, s_ticks + 1u, __ATOMIC_RELEASE);
    s_guest = 1;
    return why;
}
void pc_bench_guest_saves(int held) { s_guest_saves = held; }
static int s_guest_real;
void pc_bench_guest_real(int on) { s_guest_real = on; }

int pc_bench_save_blocked(void)
{
    if (!pc_bench_active() && !s_guest_saves) return 0;
    __atomic_add_fetch(&s_saves, 1, __ATOMIC_RELAXED);
    return 1;
}

/* ---- the game's clock: 0x89610 takes min(time since the last frame, the most a frame may be) once a frame. While the tour
 * runs "the last frame" was half a second ago and the most is 1/60 s, so every frame is 1/60 s exactly (24 of the game's ticks).
 * The two constants are read by 0x89610 alone; they go back in the first main loop pass without a world frame of the tour.
 * The stamp of the last frame is set right BEFORE the tick (pc_bench_frame_start) and is the tick's own again after it: the world
 * clock (inf2_worldclock.c), the people's clock and the emitters know a new frame by it. It was set to 0 behind the tick once: for
 * them the whole tour was one frame, and everything in the world went on with the last real frame's length. ---- */
#ifndef PC_BENCH_HOST_TEST
extern uint8_t* vm_base;
void ppu_lean_st32(uint32_t ea, uint32_t v);
typedef uint32_t __attribute__((aligned(1), may_alias)) bench_u32u;
static uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const bench_u32u*)(vm_base + ea)); }
static void W32(uint32_t ea, uint32_t v) { ppu_lean_st32(ea, v); }
extern volatile unsigned long long g_ps3_pace_wait_us;
uint64_t inf2_rthread_main_wait_ns(void);
double inf2_frame_target_ms(void);
#endif
enum { CLOCK_LAST = 0x00A2C500 + 0xE0, MOST_A = 0x009A0AD4, MOST_B = 0x009A0ADC };
#define HALF_A_SECOND 39900000ull                 /* of the timebase: more than any step, less than what the world clock takes for a new game */
static int s_starts, s_holds;                     /* the main loop has said where a frame starts; its next one is ours */
double pc_bench_beat(void)
{
    if (!s_holds || !s_guest || !s_guest_real) return 0.0;
    const uint32_t bits = s_guest_step;
    float f;
    memcpy(&f, &bits, 4);
    return (double)f;
}
int pc_bench_frame_start(unsigned long long now)
{
    s_starts = 1;
    if (!s_holds || now < HALF_A_SECOND) return 0;
    const unsigned long long last = now - HALF_A_SECOND;
    W32(CLOCK_LAST, (uint32_t)(last >> 32)); W32(CLOCK_LAST + 4, (uint32_t)last);
    return 1;
}
int pc_bench_clock_held(void) { return s_holds; }
static const uint32_t kMostA = 0x3D888889u, kMostB = 0x3D088889u, kStep = 0x3C888889u;      /* 1/15, 1/30, 1/60 */
void pc_bench_clock(void)
{
    static uint32_t seen;
    static int ours, off = -1;
    if (off < 0) { const char* e = getenv("PS3_BENCH_STEP"); off = e && e[0] == '0' && !e[1]; }     /* 0: the game's own time; the result says so */
    const uint32_t n = __atomic_load_n(&s_ticks, __ATOMIC_ACQUIRE);
    int on = pc_bench_active() && n != seen && !off;
    seen = n;
    s_holds = 0;
    if (on && !s_starts) {                        /* (the result says so too: fixed_step) */
        static int said;
        if (!said++) fprintf(stderr, "[bench] the clock is not held: nobody says where a frame starts (hook 002BBE3C)\n");
        on = 0;
    }
    if (on) {
        if (!ours && (R32(MOST_A) != kMostA || R32(MOST_B) != kMostB)) return;       /* not the game this was made for */
        const uint32_t step = s_guest ? s_guest_step : kStep;
        if (!ours || R32(MOST_A) != step) { W32(MOST_A, step); W32(MOST_B, step); ours = 1; }
        s_holds = 1;
    } else if (ours) { W32(MOST_A, kMostA); W32(MOST_B, kMostB); ours = 0; }
    if ((pc_bench_active() || s_ask == 1) && now_ms() - s_tick_ms > (s_ask ? 3000.0 : LOST_MS)) {
        if (s_ask) { s_ask = 0; s_said = "The game is not in play. Load your game or close its menu first."; return; }
        s_phase = 0;
        if (s_guest) { s_guest = 0; return; }     /* (the lab sees for itself that no frame comes) */
        s_state = IDLE;
        s_said = "The game left play, so the benchmark stopped.";
    }
}

/* ---- the draw thread's side ------------------------------------------------------------------------------------------------- */
enum { FRAMES = 4096 };
static float s_ms[PCB_STATIONS][FRAMES];
static struct { int n; double first, last, cpu, gpu, wait; int gpu_n; uint64_t from[NWORK][2]; double sum[NWORK]; int row[NWORK][2], level[NWORK]; } s_st[PCB_STATIONS];
static int s_open;                                /* the station being measured + 1 */
static volatile int s_closed = 1;
static unsigned long long s_wait0;
static uint64_t s_main0;

static uint64_t row_total(int r) { struct pc_stat_view v; return r >= 0 && pc_stats_get(r, &v) ? v.total : 0; }
static void bench_frame(void)
{
    const int ph = __atomic_load_n(&s_phase, __ATOMIC_ACQUIRE);
    if (!ph && !s_open) return;
    const double t = now_ms();
    if (s_open) {
        const int k = s_open - 1;
        const double ms = t - s_st[k].last;
        if (s_st[k].n < FRAMES) s_ms[k][s_st[k].n] = (float)ms;
        s_st[k].n++;
        s_st[k].last = t;
        for (int i = 0; i < NWORK; i++) if (s_st[k].level[i]) s_st[k].sum[i] += (double)row_total(s_st[k].row[i][0]);
        if (ph != s_open) {                       /* its last frame */
            const double own = (double)(inf2_rthread_main_wait_ns() - s_main0) / 1e6;
            s_st[k].wait = (double)(g_ps3_pace_wait_us - s_wait0) / 1000.0;
            s_st[k].cpu = s_st[k].last - s_st[k].first - s_st[k].wait - own;
            for (int i = 0; i < NWORK; i++) if (!s_st[k].level[i])
                s_st[k].sum[i] = (double)(row_total(s_st[k].row[i][0]) - s_st[k].from[i][0]) + (double)(row_total(s_st[k].row[i][1]) - s_st[k].from[i][1]);
            s_open = 0;
            __atomic_store_n(&s_closed, 1, __ATOMIC_RELEASE);
        }
    }
    if (ph && !s_open) {                          /* a station begins: this frame is its zero */
        const int k = ph - 1;
        s_closed = 0;
        memset(&s_st[k], 0, sizeof s_st[k]);
        for (int i = 0; i < NWORK; i++) {
            struct pc_stat_view v;
            s_st[k].row[i][0] = pc_stats_find(kWork[i].group, kWork[i].name);
            s_st[k].row[i][1] = kWork[i].group2 ? pc_stats_find(kWork[i].group2, kWork[i].name2) : -1;
            for (int j = 0; j < 2; j++) s_st[k].from[i][j] = row_total(s_st[k].row[i][j]);
            s_st[k].level[i] = s_st[k].row[i][0] >= 0 && pc_stats_get(s_st[k].row[i][0], &v) && v.kind == PC_STAT_LEVEL;
        }
        s_wait0 = g_ps3_pace_wait_us;
        s_main0 = inf2_rthread_main_wait_ns();
        s_st[k].first = s_st[k].last = t;
        s_open = ph;
    }
}
void pc_bench_gpu_ms(double ms)
{
    if (!s_open || !(ms > 0.0 && ms < 2000.0)) return;
    s_st[s_open - 1].gpu += ms;
    s_st[s_open - 1].gpu_n++;
}
#ifndef PC_BENCH_HOST_TEST
__attribute__((constructor)) static void bench_init(void) { pc_stats_on_frame(bench_frame); }
#endif

/* ---- the sums --------------------------------------------------------------------------------------------------------------- */
static int by_size(const void* a, const void* b) { const float x = *(const float*)a, y = *(const float*)b; return x < y ? 1 : x > y ? -1 : 0; }
float pcb_low1(const float* ms, int n)
{
    if (n <= 0) return 0.0f;
    float* v = (float*)malloc(sizeof(float) * (size_t)n);
    if (!v) return 0.0f;
    memcpy(v, ms, sizeof(float) * (size_t)n);
    qsort(v, (size_t)n, sizeof(float), by_size);
    const int k = (n + 99) / 100;
    double sum = 0.0;
    for (int i = 0; i < k; i++) sum += v[i];
    free(v);
    return sum > 0.0 ? (float)(1000.0 * k / sum) : 0.0f;
}
/* cpu: the game thread without its waits. The card is the limit when it is busy nearly the whole frame; the screen (or the
 * frame limit) when neither is and the frame is as long as it should be; else the processor. */
int pcb_limit(float frame, float cpu, float gpu, float wait, float target)
{
    if (!(frame > 0.0f)) return PCB_LIMIT_UNKNOWN;
    const float busy = gpu > cpu ? gpu : cpu;
    if (busy < 0.92f * frame && (wait > 0.08f * frame || fabsf(frame - target) < 0.03f * target)) return PCB_LIMIT_SCREEN;
    if (gpu >= 0.85f * frame) return PCB_LIMIT_GPU;
    return gpu >= 0.0f || cpu >= 0.92f * frame ? PCB_LIMIT_CPU : PCB_LIMIT_UNKNOWN;
}

int pc_bench_ready(void) { return s_state == DONE && __atomic_load_n(&s_closed, __ATOMIC_ACQUIRE) && !s_phase; }
void pc_bench_take(pcb_run* r)
{
    memset(r, 0, sizeof *r);
    r->tour = pc_bench_tour_id();
    r->fixed_step = s_measured > 0 && s_exact * 100 >= s_measured * 99;
    r->saves_held = s_saves;
    r->nparts = PCB_STATIONS + 1;
    if (s_day != 0.0f && fine(s_day, 1e6f)) { char t[24]; snprintf(t, sizeof t, "%.2f", (double)s_day); pc_bench_info(r, "Time of day in the game", t); }
    const float target = (float)inf2_frame_target_ms();
    static float all[PCB_STATIONS * FRAMES];
    float loads = 0.0f;
    int n_all = 0, n_sum = 0, gpu_n = 0, votes[4] = { 0 };
    double sec = 0, cpu = 0, gpu = 0, wait = 0, work[NWORK] = { 0 };
    int has[NWORK] = { 0 };
    for (int k = 0; k < PCB_STATIONS; k++) {
        pcb_part* p = &r->part[k];
        const int n = s_st[k].n, kept = n < FRAMES ? n : FRAMES;
        snprintf(p->name, sizeof p->name, "%s", s_tour[k].name);
        for (int i = 0; i < PCB_WORK_MAX; i++) p->work[i] = -1.0f;
        p->gpu_ms = -1.0f; p->limit = PCB_LIMIT_UNKNOWN;
        if (n <= 0) continue;
        p->loading = 100.0f * (float)s_loads[k] / (float)(int)(s_tour[k].length * 60.0f + 0.5f);
        if (p->loading > 100.0f) p->loading = 100.0f;
        loads += p->loading * (float)n;
        const double t = s_st[k].last - s_st[k].first;
        p->frames = n;
        p->seconds = (float)(t / 1000.0);
        p->fps = t > 0.0 ? (float)(1000.0 * n / t) : 0.0f;
        p->low1 = pcb_low1(s_ms[k], kept);
        for (int i = 0; i < kept; i++) if (s_ms[k][i] > p->freeze_ms) p->freeze_ms = s_ms[k][i];
        p->cpu_ms = (float)(s_st[k].cpu > 0.0 ? s_st[k].cpu / n : 0.0);
        p->wait_ms = (float)(s_st[k].wait / n);
        if (s_st[k].gpu_n) p->gpu_ms = (float)(s_st[k].gpu / s_st[k].gpu_n);
        p->limit = pcb_limit((float)(t / n), p->cpu_ms, p->gpu_ms, p->wait_ms, target);
        votes[p->limit]++;
        for (int i = 0; i < NWORK; i++) if (s_st[k].row[i][0] >= 0) { p->work[i] = (float)(s_st[k].sum[i] / n); work[i] += s_st[k].sum[i]; has[i] = 1; }
        memcpy(all + n_all, s_ms[k], sizeof(float) * (size_t)kept);
        n_all += kept; n_sum += n; sec += t; cpu += s_st[k].cpu; wait += s_st[k].wait; gpu += s_st[k].gpu; gpu_n += s_st[k].gpu_n;
    }
    pcb_part* p = &r->part[PCB_STATIONS];
    snprintf(p->name, sizeof p->name, "All");
    for (int i = 0; i < PCB_WORK_MAX; i++) p->work[i] = i < NWORK && has[i] ? (float)(work[i] / n_sum) : -1.0f;
    p->gpu_ms = gpu_n ? (float)(gpu / gpu_n) : -1.0f;
    p->frames = n_sum;
    p->limit = PCB_LIMIT_UNKNOWN;
    if (n_sum) {
        p->seconds = (float)(sec / 1000.0);
        p->loading = loads / (float)n_sum;
        p->fps = sec > 0.0 ? (float)(1000.0 * n_sum / sec) : 0.0f;
        p->low1 = pcb_low1(all, n_all);
        for (int i = 0; i < n_all; i++) if (all[i] > p->freeze_ms) p->freeze_ms = all[i];
        p->cpu_ms = (float)(cpu > 0.0 ? cpu / n_sum : 0.0);
        p->wait_ms = (float)(wait / n_sum);
        p->limit = 0;
        for (int i = 1; i < 4; i++) if (votes[i] > votes[p->limit]) p->limit = i;
    }
    s_state = IDLE;
}

/* ---- the files -------------------------------------------------------------------------------------------------------------- */
void pc_bench_info(pcb_run* r, const char* key, const char* value)
{
    if (r->ninfo >= PCB_INFO_MAX || !key || !value || !*value) return;
    pcb_info* i = &r->info[r->ninfo++];
    snprintf(i->key, sizeof i->key, "%s", key);
    snprintf(i->value, sizeof i->value, "%s", value);
    for (char* p = i->value; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
}
const char* pc_bench_info_get(const pcb_run* r, const char* key)
{
    for (int i = 0; i < r->ninfo; i++) if (!strcmp(r->info[i].key, key)) return r->info[i].value;
    return "";
}
static void put_str(char* out, size_t cap, size_t* n, const char* s)
{
    put(out, cap, n, "\"");
    for (; *s; s++)
        if (*s == '"' || *s == '\\') put(out, cap, n, "\\%c", *s);
        else if ((unsigned char)*s >= 32) put(out, cap, n, "%c", *s);
    put(out, cap, n, "\"");
}
int pc_bench_json(const pcb_run* r, char* out, size_t cap)
{
    size_t n = 0;
    put(out, cap, &n, "{\n  \"what\": \"inFAMOUS 2 port benchmark\",\n  \"format\": 1,\n  \"when\": ");
    put_str(out, cap, &n, r->when);
    put(out, cap, &n, ",\n  \"tour\": \"%08x\",\n  \"fixed_step\": %s,\n  \"saves_held\": %d,\n  \"info\": {", r->tour, r->fixed_step ? "true" : "false", r->saves_held);
    for (int i = 0; i < r->ninfo; i++) {
        put(out, cap, &n, "%s\n    ", i ? "," : "");
        put_str(out, cap, &n, r->info[i].key);
        put(out, cap, &n, ": ");
        put_str(out, cap, &n, r->info[i].value);
    }
    put(out, cap, &n, "\n  },\n  \"stations\": [");
    for (int k = 0; k < r->nparts; k++) {
        const pcb_part* p = &r->part[k];
        put(out, cap, &n, "%s\n    { \"name\": ", k ? "," : "");
        put_str(out, cap, &n, p->name);
        put(out, cap, &n, ", \"frames\": %d, \"seconds\": %.3f, \"fps\": %.2f, \"low1\": %.2f, \"freeze_ms\": %.2f, \"limit\": \"%s\",\n"
                          "      \"game_ms\": %.3f, \"gpu_ms\": %.3f, \"wait_ms\": %.3f, \"loading\": %.1f,\n      \"work\": {",
            p->frames, (double)p->seconds, (double)p->fps, (double)p->low1, (double)p->freeze_ms, pc_bench_limit_name(p->limit),
            (double)p->cpu_ms, (double)p->gpu_ms, (double)p->wait_ms, (double)p->loading);
        int first = 1;
        for (int i = 0; i < NWORK; i++) if (p->work[i] >= 0.0f) { put(out, cap, &n, "%s\"%s\": %.3f", first ? " " : ", ", kWork[i].key, (double)p->work[i]); first = 0; }
        put(out, cap, &n, " } }");
    }
    put(out, cap, &n, "\n  ]\n}\n");
    if (n >= cap) { if (cap) out[0] = 0; return 0; }
    return (int)n;
}

/* a small reader for the files above; anything odd in one reads as "not there" */
static const char* js_ws(const char* p) { return p + strspn(p, " \t\r\n"); }
static const char* js_skip(const char* p, int depth)             /* past one value, NULL = broken */
{
    p = js_ws(p);
    if (depth > 8) return NULL;
    if (*p == '"') {
        for (p++; *p && *p != '"'; p++) if (*p == '\\' && !*++p) return NULL;
        return *p ? p + 1 : NULL;
    }
    if (*p == '{' || *p == '[') {
        const char open = *p, close = open == '{' ? '}' : ']';
        p = js_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (open == '{') { p = js_skip(p, depth + 1); if (!p) return NULL; p = js_ws(p); if (*p++ != ':') return NULL; }
            p = js_skip(p, depth + 1);
            if (!p) return NULL;
            p = js_ws(p);
            if (*p == close) return p + 1;
            if (*p++ != ',') return NULL;
            p = js_ws(p);
        }
    }
    const size_t l = strcspn(p, ",}] \t\r\n");
    return l ? p + l : NULL;
}
static void js_text(const char* p, char* out, size_t cap)        /* a string's text */
{
    size_t n = 0;
    p = js_ws(p);
    if (*p == '"') for (p++; *p && *p != '"' && n + 1 < cap; p++) { if (*p == '\\' && !*++p) break; if ((unsigned char)*p >= 32) out[n++] = *p; }
    if (cap) out[n] = 0;
}
static const char* js_member(const char* p, int i, char* key, size_t cap)    /* the i-th member's value; its name in key */
{
    p = js_ws(p);
    if (*p != '{') return NULL;
    p = js_ws(p + 1);
    for (int k = 0; *p == '"'; k++) {
        if (k == i) js_text(p, key, cap);
        p = js_skip(p, 0);
        if (!p) return NULL;
        p = js_ws(p);
        if (*p++ != ':') return NULL;
        if (k == i) return js_ws(p);
        p = js_skip(p, 0);
        if (!p) return NULL;
        p = js_ws(p);
        if (*p++ != ',') return NULL;
        p = js_ws(p);
    }
    return NULL;
}
static const char* js_get(const char* p, const char* name)
{
    char key[40];
    const char* v;
    for (int i = 0; i < 200 && (v = js_member(p, i, key, sizeof key)) != NULL; i++) if (!strcmp(key, name)) return v;
    return NULL;
}
static float js_num(const char* p, const char* name, float none)
{
    const char* v = js_get(p, name);
    if (!v) return none;
    const float f = (float)atof(v);
    return fine(f, 1e15f) ? f : none;
}
int pc_bench_json_read(const char* text, pcb_run* r)
{
    memset(r, 0, sizeof *r);
    if (!text || !js_skip(text, 0) || (int)js_num(text, "format", 0.0f) != 1) return 0;
    const char* v = js_get(text, "when");
    if (v) js_text(v, r->when, sizeof r->when);
    v = js_get(text, "tour");
    if (v) { char t[12]; js_text(v, t, sizeof t); r->tour = (uint32_t)strtoul(t, NULL, 16); }
    v = js_get(text, "fixed_step");
    r->fixed_step = v && *v == 't';
    r->saves_held = (int)js_num(text, "saves_held", 0.0f);
    v = js_get(text, "info");
    if (v) {
        char key[32], val[64];
        const char* w;
        for (int i = 0; i < PCB_INFO_MAX && (w = js_member(v, i, key, sizeof key)) != NULL; i++) { js_text(w, val, sizeof val); pc_bench_info(r, key, val); }
    }
    v = js_get(text, "stations");
    if (!v || *v != '[') return 0;
    for (v = js_ws(v + 1); *v == '{' && r->nparts <= PCB_STATIONS; ) {
        pcb_part* p = &r->part[r->nparts++];
        const char* w = js_get(v, "name");
        if (w) js_text(w, p->name, sizeof p->name);
        p->frames = (int)js_num(v, "frames", 0.0f);
        p->seconds = js_num(v, "seconds", 0.0f); p->fps = js_num(v, "fps", 0.0f); p->low1 = js_num(v, "low1", 0.0f);
        p->freeze_ms = js_num(v, "freeze_ms", 0.0f); p->cpu_ms = js_num(v, "game_ms", 0.0f);
        p->gpu_ms = js_num(v, "gpu_ms", -1.0f); p->wait_ms = js_num(v, "wait_ms", 0.0f); p->loading = js_num(v, "loading", 0.0f);
        p->limit = PCB_LIMIT_UNKNOWN;
        w = js_get(v, "limit");
        if (w) { char t[24]; js_text(w, t, sizeof t); for (int i = 0; i < PCB_LIMIT_UNKNOWN; i++) if (!strcmp(t, kLimit[i])) p->limit = i; }
        w = js_get(v, "work");
        for (int i = 0; i < PCB_WORK_MAX; i++) p->work[i] = w && i < NWORK ? js_num(w, kWork[i].key, -1.0f) : -1.0f;
        v = js_skip(v, 0);
        if (!v) return 0;
        v = js_ws(v);
        if (*v == ',') v = js_ws(v + 1);
    }
    return r->nparts > 0;
}

static const char* num(float v, char b[16])                      /* 1.21 M, 45.3 k, 312, 3.2 */
{
    if (v < 0.0f) return "-";
    if (v >= 999500.0f) snprintf(b, 16, "%.2f M", (double)v / 1e6);
    else if (v >= 9999.5f) snprintf(b, 16, "%.1f k", (double)v / 1e3);
    else if (v >= 99.95f) snprintf(b, 16, "%.0f", (double)v);
    else snprintf(b, 16, "%.1f", (double)v);
    return b;
}
int pc_bench_text(const pcb_run* r, char* out, size_t cap)
{
    size_t n = 0;
    char b[16];
    put(out, cap, &n, "inFAMOUS 2 port benchmark, %s\n", r->when);
    for (int i = 0; i < r->ninfo; i++) put(out, cap, &n, "%s: %s\n", r->info[i].key, r->info[i].value);
    put(out, cap, &n, "Tour: %08x, %s\n", r->tour, r->fixed_step ? "every frame is 1/60 s of game time, the same frames on every PC"
                                                              : "NOT the same frames as on other PCs (the game's clock could not be held)");
    if (r->saves_held) put(out, cap, &n, "The game wanted to save %d time(s) meanwhile; nothing was written.\n", r->saves_held);
    put(out, cap, &n, "\n%-24s%8s%8s%12s%10s%10s  %s\n", "Speed", "fps", "1% low", "freeze ms", "game ms", "card ms", "limited by          loads waiting");
    for (int k = 0; k < r->nparts; k++) {
        const pcb_part* p = &r->part[k];
        put(out, cap, &n, "%-24s%8.1f%8.1f%12.1f%10.2f%10s  %-20s%.0f%% of the frames\n", p->name, (double)p->fps, (double)p->low1, (double)p->freeze_ms,
            (double)p->cpu_ms, p->gpu_ms < 0.0f ? "-" : (snprintf(b, sizeof b, "%.2f", (double)p->gpu_ms), b), pc_bench_limit_name(p->limit), (double)p->loading);
    }
    put(out, cap, &n, "\n%-24s", "Work a frame");
    for (int k = 0; k < r->nparts; k++) put(out, cap, &n, "%10.9s", r->part[k].name);
    put(out, cap, &n, "\n");
    for (int i = 0; i < NWORK; i++) {
        int any = 0;
        for (int k = 0; k < r->nparts; k++) any |= r->part[k].work[i] >= 0.0f;
        if (!any) continue;
        put(out, cap, &n, "%-24s", kWork[i].label);
        for (int k = 0; k < r->nparts; k++) put(out, cap, &n, "%10s", num(r->part[k].work[i], b));
        put(out, cap, &n, "\n");
    }
    if (n >= cap) { if (cap) out[0] = 0; return 0; }
    return (int)n;
}
static void change(char* out, size_t cap, size_t* n, const char* label, float a, float b, float least)
{
    char x[16], y[16];
    if (a < 0.0f || b < 0.0f || fabsf(b - a) < least || fabsf(b - a) < 0.03f * (a > b ? a : b)) return;
    if (a > 0.0f && b < 10.0f * a) put(out, cap, n, "%s: %s -> %s (%+.0f%%)\n", label, num(a, x), num(b, y), (double)((b - a) / a * 100.0f));
    else put(out, cap, n, "%s: %s -> %s\n", label, num(a, x), num(b, y));
}
int pc_bench_changes(const pcb_run* was, const pcb_run* now, int part, char* out, size_t cap)
{
    size_t n = 0;
    if (cap) out[0] = 0;
    if (was->tour != now->tour) put(out, cap, &n, "The tour itself changed: do not compare the two.\n");
    if (was->fixed_step != now->fixed_step) put(out, cap, &n, "One of the two could not hold the game's clock: the frames differ.\n");
    if (part >= 0 && part < was->nparts && part < now->nparts) {
        const pcb_part *a = &was->part[part], *b = &now->part[part];
        for (int i = 0; i < NWORK; i++) change(out, cap, &n, kWork[i].label, a->work[i], b->work[i], 0.5f);
    }
    for (int i = 0; i < now->ninfo; i++) {
        const char* a = pc_bench_info_get(was, now->info[i].key);
        if (strcmp(a, now->info[i].value)) put(out, cap, &n, "%s: %s -> %s\n", now->info[i].key, *a ? a : "(not set)", now->info[i].value);
    }
    for (int i = 0; i < was->ninfo; i++) if (!*pc_bench_info_get(now, was->info[i].key)) put(out, cap, &n, "%s: %s -> (not set)\n", was->info[i].key, was->info[i].value);
    if (part >= 0 && part < was->nparts && part < now->nparts) {
        const pcb_part *a = &was->part[part], *b = &now->part[part];
        change(out, cap, &n, "Average fps", a->fps, b->fps, 0.5f);
        change(out, cap, &n, "1% low fps", a->low1, b->low1, 0.5f);
        change(out, cap, &n, "Longest freeze, ms", a->freeze_ms, b->freeze_ms, 2.0f);
        if (a->limit != b->limit) put(out, cap, &n, "Limited by: %s -> %s\n", pc_bench_limit_name(a->limit), pc_bench_limit_name(b->limit));
    }
    if (n >= cap) n = cap ? strlen(out) : 0;
    return (int)n;
}
