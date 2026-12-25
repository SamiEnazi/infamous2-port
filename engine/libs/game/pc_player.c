/* pc_player.c -- somebody plays: for filming and for test runs on a COPY of a save, never for a player. PS3_PC_PLAYER=<file> says where he goes and
 * what he looks at; how he gets there is a person's way: the eyes lead the feet, a turn starts late, goes a little too far and is corrected, a
 * stick is pushed with a thumb, no two pauses are alike. Everything goes through the sticks, the buttons and the player's own view.
 *
 *   one action a line, one after the other ("&" before it: the next one does not wait for it)
 *   place x y z yaw [pitch]     he stands there (a cut; degrees)          roof x y [yaw]    on whatever is highest there
 *   walk x y [near]  run x y [near]     he goes there, near = close enough, cm (120)
 *   look x y z [pace]           he looks at a place in the world (pace 1; 2 = twice as slow)      turn yaw pitch [pace]
 *   glance dyaw dpitch s        a look aside while he goes on              watch class s [far]      the nearest moving thing of that class, s seconds
 *   foe [s]                     he turns to the nearest one to fight (then: pull)     people [s]     to the nearest one of the street
 *   press what [s]              cross circle square triangle l1 r1 l2 r2 l3 r3 up down left right start      hold what   free what
 *   pull n [every]              n shots                                    wait s [more]        s seconds, up to `more` longer
 *   until ground|air|hold|ride|state=n [s]       at most s seconds (6)      until train cm [s]      it comes nearer than that
 *   watch train s [far]         the streetcar: the one vehicle whose place is its wheels
 *   ride s                      s seconds along the wire or rail he is on: the stick forward, the eyes where it takes him
 *   climb s                     straight ahead at the wall and up, hold after hold, until he stands on top (at most s seconds)
 *   fetch x y z                 a fighter from elsewhere in the town comes to stand there
 *   thumb yaw pitch [s] [most]  the right stick, until the camera behind him looks there
 *   person 1|3                  whose eyes                                 idle 1|2             he plays with the current now: one hand, or the ball
 *   gun n                       the weapon in his hand (0 none)            sky n                the light: the n-th sky of the place, sorted by number
 *   round n [s] [pitch]         n views round him, s seconds each, a picture of each (PS3_PC_PLAYER_SHOTS=<path and start of the names>)
 *   roll name [pictures]        the film starts (PS3_PC_FILM=1, PS3_PC_FILM_DIR=<path and start of the names>)      cut     and ends
 *   shot name                   a picture                                  say text             into the log, with the time
 *   set PS3_NAME value          a setting that can change while the game runs
 *   find class s                where the things of that class are, once a second, into the log
 *   movers s [fast] [far]       what moves faster than <fast> cm/s (300) within <far> (15000) of him, twice a second, into the log
 *   grid x0 y0 x1 y1 step from  the ground's height below z = from, in decimetres, a row of the map a line (.. nothing)
 *   seed n                      another evening                            list                 rails and wires near him, into the log */
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#include "pc_fp.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ps3_title_view.h"
#include "pc_player.h"
#include "../../include/ps3emu/ps3_settings.h"

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
extern volatile int g_gun_show_stick, g_gun_show_look;
unsigned long long ps3_ms_now(void);
uint32_t pc_guns_test_place(const float p[3], float yaw);
int pc_guns_test_ground(const float p[3], float* z);
int pc_guns_test_state(void);
int pc_guns_people(const float from[3], int all, pcg_foe* out, int cap);
int pc_guns_test_sees(const float at[3], uint32_t who);
void pc_guns_test_rails(const float from[3]);
int pc_guns_test_fetch(float x, float y, float z, const float him[3]);
uint32_t wc_objects(uint32_t* keys, uint32_t cap, int held);
int wc_class(uint32_t vtable);
void pc_fp_play_now(int which);
int pc_fp_state(void);
int pc_fp_looks(float eye[3], float* yaw, float* pitch);
void pc_guns_test_fill(int health, float energy);
void pc_guns_test_press(uint16_t buttons);

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static int ok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u && !(ea & 3u) && (ea < 0x00BA4000u || g_ppu_st_pmap[ea >> 12] != 0u); }
static uint32_t R32(uint32_t ea) { return ok(ea) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static void W32(uint32_t ea, uint32_t v) { if (ok(ea)) *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
#define RAD 0.01745329f
static float wrap(float a) { return remainderf(a, 6.2831853f); }

enum { LINES = 400 };
typedef struct { char what[10], word[40]; float v[6]; int n, along; } line_t;
static line_t s_line[LINES]; static int s_lines, s_at, s_new = 1;
static uint32_t s_rand = 0x2545F491u;
static float chance(void) { s_rand ^= s_rand << 13; s_rand ^= s_rand >> 17; s_rand ^= s_rand << 5; return (float)(s_rand >> 8) / 16777216.0f; }      /* 0 .. 1 */
static float about(float a, float b) { return a + (b - a) * chance(); }

int pc_player_on(void)
{
    static int on = -1;
    if (on >= 0) return on;
    const char* e = getenv("PS3_PC_PLAYER"); on = 0;
    FILE* f = e && *e ? fopen(e, "rb") : 0; if (!f) return 0;
    char l[256];
    while (s_lines < LINES && fgets(l, sizeof l, f)) {
        char* p = l + strspn(l, " \t"); line_t* q = &s_line[s_lines]; memset(q, 0, sizeof *q);
        if (*p == '&') { q->along = 1; p++; p += strspn(p, " \t"); }
        if (*p == '#' || *p == ';' || *p == '\r' || *p == '\n' || !*p) continue;
        int used = 0; if (sscanf(p, "%9s%n", q->what, &used) != 1) continue;
        p += used; p += strspn(p, " \t");
        snprintf(q->word, sizeof q->word, "%.*s", (int)strcspn(p, "\r\n"), p);
        if (*p >= 'a' && *p <= 'z') p += strcspn(p, " \t\r\n");
        for (char* end; q->n < 6; p = end) { const float x = strtof(p, &end); if (end == p || !isfinite(x)) break; q->v[q->n++] = x; }
        s_lines++;
    }
    fclose(f); on = s_lines > 0;
    fprintf(stderr, "[player] %d actions\n", s_lines);
    return on;
}

/* ---- his eyes: a turn begins after a moment, is quick in the middle and slow at its end, a little off, and then put right */
enum { E_REST, E_WAY, E_POINT, E_ANGLE, E_THING };
static struct {
    int mode; float to[3], yaw, pitch, pace; uint32_t thing;                 /* what he wants to see */
    int moves; float t, T, y0, p0, dy, dp, arc, wait;                        /* the turn he is in */
    float vy, vp, ny, np, side, up, glance;                                  /* walking: a soft pursuit and the thumb's unrest; a look aside */
    float addy, addp, settled;                                               /* for the view of this picture; how long he has been where he wanted */
} E;
static float s_eye[3], s_yaw, s_pitch, s_dt;
static void wants(float* y, float* p)
{
    float d[3] = { E.to[0] - s_eye[0], E.to[1] - s_eye[1], E.to[2] - s_eye[2] };
    if (E.mode == E_ANGLE) { *y = E.yaw; *p = E.pitch; return; }
    *y = atan2f(d[1], d[0]); *p = E.mode == E_WAY ? E.pitch : atan2f(d[2], hypotf(d[0], d[1]));
}
static void eyes(void)
{
    if (E.mode == E_REST || !(s_dt > 0)) return;
    float gy, gp; wants(&gy, &gp);
    if (E.glance > 0) { E.glance -= s_dt; gy += E.side; gp += E.up; }
    gp = pcg_clamp(gp, -1.2f, 1.2f);
    const float dy = wrap(gy - s_yaw), dp = gp - s_pitch, far_ = hypotf(dy, dp);
    if (E.mode == E_WAY || E.mode == E_THING) {                              /* going somewhere, or after something: a thumb on a stick */
        const float w = E.mode == E_THING ? 5.5f : 3.4f, most = 2.3f;
        E.ny += (-1.1f * E.ny) * s_dt + 0.045f * sqrtf(s_dt) * (chance() - 0.5f) * 3.4f; E.np += (-1.3f * E.np) * s_dt + 0.026f * sqrtf(s_dt) * (chance() - 0.5f) * 3.4f;
        const float ay = w * w * (dy + E.ny) - 2 * w * E.vy, ap = w * w * (dp + E.np) - 2 * w * E.vp;
        E.vy = pcg_clamp(E.vy + ay * s_dt, -most, most); E.vp = pcg_clamp(E.vp + ap * s_dt, -most, most);
        E.addy = E.vy * s_dt; E.addp = E.vp * s_dt; E.moves = 0; E.settled = far_ < 0.12f ? E.settled + s_dt : 0; E.wait = 0.05f;
        return;
    }
    E.vy = E.vp = 0;
    if (E.moves) {
        E.t += s_dt; const float u = pcg_clamp(E.t / E.T, 0, 1), s = u * u * u * (10 + u * (-15 + 6 * u)), b = E.arc * sinf(3.14159f * u);
        const float len = fmaxf(hypotf(E.dy, E.dp), 1e-4f), y = E.y0 + E.dy * s - b * E.dp / len, p = E.p0 + E.dp * s + b * E.dy / len;
        E.addy = wrap(y - s_yaw); E.addp = p - s_pitch;
        if (u >= 1) { E.moves = 0; E.wait = about(0.10f, 0.26f); }
        return;
    }
    if (far_ < 0.014f) { E.settled += s_dt; return; }                        /* 0.8 degrees: good enough for anybody */
    if ((E.wait -= s_dt) > 0) return;
    const float gain = far_ > 0.1f ? about(0.93f, 1.045f) : about(0.96f, 1.0f);
    E.moves = 1; E.t = 0; E.y0 = s_yaw; E.p0 = s_pitch; E.dy = dy * gain; E.dp = dp * gain * about(0.95f, 1.02f); E.arc = far_ * about(-0.05f, 0.05f);
    E.T = pcg_clamp((0.26f + 0.17f * log2f(1.0f + far_ / 0.09f)) * E.pace, 0.22f, 2.6f);
}
static float s_pace;                                     /* walking: cm/s, the thumb finds it */
static void see(int mode, float pace) { E.mode = mode; E.pace = pace > 0 ? pace : 1; E.moves = 0; E.settled = 0; E.wait = about(0.12f, 0.30f); }
void pc_player_turn(float* yaw, float* pitch)            /* (pc_fp.c) once a picture, after the player's own turn */
{
    if (E.addy || E.addp) { *yaw = wrap(*yaw + E.addy); *pitch = pcg_clamp(*pitch + E.addp, -1.3f, 1.3f); E.addy = E.addp = 0; }
}

/* ---- his thumb and his fingers */
static float s_goal[2], s_near, s_push, s_stick[2], s_sway; static int s_goes;
static uint16_t s_held; static uint16_t s_tap; static float s_tap_for;
static void feet(const float at[3])
{
    float x = 0, y = 0;
    if (s_goes) {
        const float dx = s_goal[0] - at[0], dy = s_goal[1] - at[1], d = hypotf(dx, dy);
        if (d < s_near) s_goes = 0;
        else {
            s_sway += (-0.8f * s_sway) * s_dt + 0.20f * sqrtf(s_dt) * (chance() - 0.5f) * 3.4f;
            const float r = wrap(atan2f(dy, dx) + (d > 300 ? s_sway : 0) - s_yaw), m = s_push * (s_push < 0.9f && d < s_near + 90 ? 0.75f : 1);
            x = -sinf(r) * m; y = cosf(r) * m;
        }
    }
    const float k = 1.0f - expf(-s_dt / 0.085f); s_stick[0] += (x - s_stick[0]) * k; s_stick[1] += (y - s_stick[1]) * k;
    const float m = hypotf(s_stick[0], s_stick[1]);
    g_gun_show_stick = m < 0.03f && !s_goes ? -1 : (int)pcg_clamp(128 + 127 * s_stick[0], 0, 255) | (int)pcg_clamp(128 - 127 * s_stick[1], 0, 255) << 8;
}
static uint16_t button(const char* w)
{
    static const struct { const char* n; uint16_t m; } k[] = { { "cross", 0x4000 }, { "circle", 0x2000 }, { "square", 0x8000 }, { "triangle", 0x1000 }, { "l1", 0x400 }, { "r1", 0x800 }, { "l2", 0x100 }, { "r2", 0x200 },
        { "l3", 2 }, { "r3", 4 }, { "up", 0x10 }, { "right", 0x20 }, { "down", 0x40 }, { "left", 0x80 }, { "start", 8 } };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) { const size_t n = strlen(k[i].n); if (!strncmp(w, k[i].n, n) && (!w[n] || w[n] == ' ')) return k[i].m; }
    return 0;
}

int vk_debug_shot(const char* path) __attribute__((weak));     /* 0: the last one is not taken yet */
static int shot(const char* name)
{
    static const char* dir; static int asked; if (!asked) { asked = 1; dir = getenv("PS3_PC_PLAYER_SHOTS"); }
    char f[600]; if (!dir || !*dir || !vk_debug_shot) return 1;
    snprintf(f, sizeof f, "%s%s.png", dir, name); return vk_debug_shot(f);
}

int vk_film_roll(const char* file, int pictures) __attribute__((weak)); void vk_film_cut(void) __attribute__((weak));
static int roll(const char* name, int pictures)
{
    const char* dir = getenv("PS3_PC_FILM_DIR"); char f[600]; if (!dir || !*dir || !vk_film_roll) return 1;
    snprintf(f, sizeof f, "%s%.*s.raw", dir, (int)strcspn(name, " "), name); return vk_film_roll(f, pictures > 0 ? pictures : 7200);
}

/* the world's skies, sorted by number (cheats.cpp, bench_skies) */
static void sky(int want)
{
    enum { SKY = 0x00B33860 }; uint32_t id[64]; int n = 0; const uint32_t chains = R32(SKY + 0x10u), first = R32(SKY + 0x14u);
    for (uint32_t i = 0; i < chains && i < 4096u; i++) { uint32_t k = R32(first + 4u * i); for (int g = 0; ok(k) && g < 256 && n < 64; g++, k = R32(k + 0xCu)) if (ok(R32(k + 8u))) id[n++] = R32(k + 4u); }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (id[j] < id[i]) { const uint32_t t = id[i]; id[i] = id[j]; id[j] = t; }
    fprintf(stderr, "[player] sky %d of %d (number %u)\n", want, n, want >= 0 && want < n ? id[want] : 0u);
    if (want >= 0 && want < n) W32(SKY + 4u, id[want]);
}
/* the nearest thing of a class that moves */
static uint32_t thing(int cls, const float at[3], float far_)            /* cls 0: the streetcar */
{
    const int train = cls == 0; if (train) cls = 68;
    static uint32_t key[8192]; static struct { uint32_t o; float p[3]; } was[256]; static int had; int m = 0; uint32_t best = 0; float d0 = far_;
    const uint32_t n = wc_objects(key, 8192, 0);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t o = key[i], vt = R32(o); if (vt < 0x00930000u || vt > 0x00BA0000u || wc_class(vt) != cls) continue;
        const float p[3] = { RF(o + 0xE0u), RF(o + 0xE4u), RF(o + 0xE8u) }; if (!pcg_fine(p) || (train && fabsf(p[2]) > 30)) continue;
        const float d = pcg_apart(p, at); if (d > far_) continue;
        for (int k = 0; k < had; k++) if (was[k].o == o && pcg_apart(was[k].p, p) > 0.5f && d < d0) { d0 = d; best = o; }
        if (m < 256) { was[m].o = o; memcpy(was[m++].p, p, 12); }
    }
    had = m; return best;
}

static double s_t, s_began; static int s_step; static float s_until;
static int player(uint32_t c)
{
    const float step = RF(0x00A2C508u); s_dt = 0;
    if (!(step > 0.0f && step < 0.5f) || vm_base[c + 0x58u] || ps3_title_view_gameplay(ps3_ms_now()) == 0) { pc_guns_test_press(0); g_gun_show_stick = -1; return 1; }
    s_dt = fminf(step, 0.05f); s_t += (double)s_dt; E.addy = E.addp = 0;
    float at[3]; for (uint32_t k = 0; k < 3; k++) at[k] = RF(c + 0xE0u + 4u * k);
    if (!pcg_fine(at)) return 1;
    if (!pc_fp_looks(s_eye, &s_yaw, &s_pitch)) { memcpy(s_eye, at, 12); s_eye[2] += 70; }
    pc_guns_test_fill(2, 1.0f);
    { static float was[2], v; const float now = hypotf(at[0] - was[0], at[1] - was[1]) / fmaxf(s_dt, 0.004f); was[0] = at[0]; was[1] = at[1]; if (now < 3000) v += (now - v) * (1 - expf(-s_dt / 0.15f));
      if (s_goes && s_pace > 0) s_push = pcg_clamp(s_push + (s_pace - v) * 0.0022f * s_dt, 0.22f, 0.7f); }
    const int state = pc_guns_test_state() >= 0 ? pc_guns_test_state() : pc_fp_state();
    if (s_t < 1.0) return 1;
    for (int guard = 0; s_at < s_lines && guard < 20; guard++) {
        line_t* q = &s_line[s_at]; const float* v = q->v; const char* w = q->what; int done = 1; const int fresh = s_new; if (fresh) { s_began = s_t; s_step = 0; s_new = 0; }
        const double t = s_t - s_began;
        if (!strcmp(w, "place")) {
            if (fresh) { const float p[3] = { v[0], v[1], v[2] }; pc_guns_test_place(p, v[3] * RAD); s_goes = 0; E.mode = E_REST; }
            if (t < 0.35) { E.addy = wrap(v[3] * RAD - s_yaw); E.addp = v[4] * RAD - s_pitch; }
            done = t > 0.5;
        } else if (!strcmp(w, "roof")) {                                     /* held up high until the ground is there */
            float p[3] = { v[0], v[1], 9000 }, z = -1e9f; int hit = 0; s_goes = 0; E.mode = E_REST;
            for (int i = 0; i < 3 && !hit; i++) { const float from[3] = { v[0], v[1], 9000.0f - 5900.0f * (float)i }; hit = pc_guns_test_ground(from, &z); }
            if (!s_step) { if (hit && t > 1.6) { s_step = 1; s_until = (float)t; p[2] = z + 5; pc_guns_test_place(p, v[2] * RAD); fprintf(stderr, "[player] roof %.0f %.0f %.0f\n", (double)p[0], (double)p[1], (double)z); } else if (fresh || fmod(t, 0.25) < (double)s_dt) pc_guns_test_place(p, v[2] * RAD); }
            if (t > 4.5 && !s_step) { fprintf(stderr, "[player] roof %.0f %.0f: nothing there\n", (double)v[0], (double)v[1]); while (s_at + 1 < s_lines && strcmp(s_line[s_at + 1].what, "roof")) s_at++; }
            done = s_step ? t > (double)s_until + 0.6 : t > 4.5;
        } else if (!strcmp(w, "walk") || !strcmp(w, "run")) {
            if (fresh) { s_goal[0] = v[0]; s_goal[1] = v[1]; s_near = q->n > 2 ? v[2] : 120; s_push = *w == 'r' ? 1 : 0.42f; s_pace = *w == 'r' ? 0 : about(175, 215); s_goes = 1; if (!E.moves || E.mode != E_POINT) { see(E_WAY, 1); E.pitch = *w == 'r' ? -0.05f : -0.09f; } }
            if (E.mode == E_WAY) { const float dx = v[0] - at[0], dy = v[1] - at[1], d = fmaxf(hypotf(dx, dy), 1); if (d > 260) { E.to[0] = at[0] + dx * (1 + 400 / d); E.to[1] = at[1] + dy * (1 + 400 / d); } }
            else if (E.mode != E_THING && E.settled > 0.5f && !E.moves) { see(E_WAY, 1); E.pitch = -0.08f; }
            done = !s_goes || t > 40;
        } else if (!strcmp(w, "look")) { if (fresh) { memcpy(E.to, v, 12); see(E_POINT, q->n > 3 ? v[3] : 1); } done = E.settled > 0.05f || t > 5;
        } else if (!strcmp(w, "turn")) { if (fresh) { E.yaw = v[0] * RAD; E.pitch = v[1] * RAD; see(E_ANGLE, q->n > 2 ? v[2] : 1); } done = E.settled > 0.05f || t > 5;
        } else if (!strcmp(w, "glance")) { if (fresh) { E.side = v[0] * RAD; E.up = v[1] * RAD; E.glance = v[2]; } done = 1;
        } else if (!strcmp(w, "watch")) {
            const int tr = !strncmp(q->word, "train", 5); const int cls = tr ? 0 : (int)v[0]; const float secs = tr ? v[0] : v[1], far_ = tr ? (q->n > 1 ? v[1] : 12000) : q->n > 2 ? v[2] : 12000;
            if (E.mode != E_THING || fmod(t, 0.5) < (double)s_dt) { const uint32_t o = thing(cls, s_eye, far_); if (o && (E.mode != E_THING || !ok(E.thing))) { E.thing = o; see(E_THING, 1); fprintf(stderr, "[player] watches %08X\n", o); } }
            done = t > (double)secs; if (done && E.mode == E_THING) E.mode = E_REST;
        } else if (!strcmp(w, "foe") || !strcmp(w, "people")) {
            pcg_foe f[PCG_FOES]; const int n = pc_guns_people(at, *w == 'p', f, PCG_FOES); int best = -1; float d = 1e9f;
            for (int i = 0; i < n; i++) { const float l = pcg_apart(f[i].at, at) + 900 * fabsf(wrap(atan2f(f[i].at[1] - at[1], f[i].at[0] - at[0]) - s_yaw)); if (l > 150 && l < d && pc_guns_test_sees(f[i].at, f[i].key)) { d = l; best = i; } }
            if (best >= 0) { memcpy(E.to, f[best].at, 12); E.to[2] += 22; if (fresh || E.mode != E_POINT) see(E_POINT, 1); }
            done = E.mode == E_POINT && (E.settled > 0.05f || t > (double)(q->n ? v[0] : 3)); if (t > (double)(q->n ? v[0] : 3) + 1) done = 1;
        } else if (!strcmp(w, "thumb")) {                                    /* the right stick, for the camera behind him: yaw pitch [s] [how far the stick] */
            static float x, y; const float most = q->n > 3 ? v[3] : 0.55f, dy = wrap(v[0] * RAD - s_yaw), dp = v[1] * RAD - s_pitch; if (fresh) { x = y = 0; E.mode = E_REST; }
            const float gx = fabsf(dy) < 0.02f ? 0 : pcg_clamp(-dy * 1.6f + (dy > 0 ? -0.24f : 0.24f), -most, most), gy = fabsf(dp) < 0.02f ? 0 : pcg_clamp(dp * 1.6f + (dp > 0 ? 0.24f : -0.24f), -most, most), k = 1 - expf(-s_dt / 0.22f);
            x += (gx - x) * k; y += (gy - y) * k; done = t > (double)(q->n > 2 ? v[2] : 3) || (t > 0.4 && !gx && !gy && hypotf(x, y) < 0.1f);
            g_gun_show_look = done ? -1 : (int)pcg_clamp(128 + 127 * x, 0, 255) | (int)pcg_clamp(128 - 127 * y, 0, 255) << 8;
            if (done) fprintf(stderr, "[player] the camera: %.0f, %.0f (wanted %.0f, %.0f)\n", (double)(s_yaw / RAD), (double)(s_pitch / RAD), (double)v[0], (double)v[1]);
        } else if (!strcmp(w, "press")) { if (fresh) { s_tap = button(q->word); s_tap_for = q->n ? v[0] : about(0.07f, 0.12f); } done = t > (double)s_tap_for;
        } else if (!strcmp(w, "hold")) s_held |= button(q->word);
        else if (!strcmp(w, "free")) s_held &= (uint16_t)~button(q->word);
        else if (!strcmp(w, "pull")) {
            if (fresh) s_until = 0;
            if (t >= (double)s_until && s_step < (int)v[0]) { s_step++; s_tap = 0x800; s_tap_for = about(0.05f, 0.08f); s_until = (float)t + (q->n > 1 ? v[1] : 0.45f) * about(0.8f, 1.3f); }
            done = s_step >= (int)v[0] && t >= (double)s_until;
        } else if (!strcmp(w, "wait")) { if (fresh) s_until = v[0] + (q->n > 1 ? v[1] * chance() : 0); done = t >= (double)s_until;
        } else if (!strcmp(w, "until") && !strncmp(q->word, "train", 5)) {
            static float near_, last; if (fresh) { near_ = 1e9f; last = 0; }
            if (fresh || fmod(t, 0.25) < (double)s_dt) { const uint32_t o = thing(0, at, 60000); if (o) { const float p[3] = { RF(o + 0xE0u), RF(o + 0xE4u), RF(o + 0xE8u) }, d = pcg_apart(p, at); const int comes = last - d > 40; last = d; if (fabsf(d - near_) > 1000) { near_ = d; fprintf(stderr, "[player] train %08X at %.0f %.0f %.0f, %.0f away\n", o, (double)p[0], (double)p[1], (double)p[2], (double)d); } done = d < v[0] && comes; } else done = 0; } else done = 0;
            if (t > (double)(q->n > 1 ? v[1] : 90)) done = 1;
        } else if (!strcmp(w, "climb")) {
            static float way, high; static int held; const int holds = state == 13 || state == 14;
            if (fresh) { way = s_yaw; high = at[2]; held = 0; s_until = about(0.5f, 0.8f); see(E_ANGLE, 1.2f); E.yaw = way; E.pitch = 0.42f; }
            s_goal[0] = at[0] + 900 * cosf(way); s_goal[1] = at[1] + 900 * sinf(way); s_near = 50; s_push = 1; s_pace = 0; s_goes = 1;
            { static int was; if (holds && !was) { held = 1; s_until = (float)t + about(0.22f, 0.5f); } was = holds; }      /* a hold is felt before the next pull */
            if (t > (double)s_until && (holds || (!held && state != 7))) { s_tap = 0x4000; s_tap_for = about(0.07f, 0.11f); s_until = (float)t + about(0.55f, 0.95f); }
            done = (held && (state == 0 || state == 2) && at[2] > high + 250) || t > (double)(q->n ? v[0] : 25);
            if (done) { s_goes = 0; s_tap = 0; fprintf(stderr, "[player] climbed %.0f cm in %.1f s\n", (double)(at[2] - high), t); }
        } else if (!strcmp(w, "ride")) {
            static float was[3], v[3]; if (fresh) { memcpy(was, at, 12); v[0] = 300 * cosf(s_yaw); v[1] = 300 * sinf(s_yaw); v[2] = 0; if (E.mode != E_POINT) { see(E_WAY, 1); } }
            for (int k = 0; k < 3; k++) { const float now = (at[k] - was[k]) / fmaxf(s_dt, 0.004f); if (fabsf(now) < 4000) v[k] += (now - v[k]) * (1 - expf(-s_dt / 0.25f)); was[k] = at[k]; }
            const float l = hypotf(v[0], v[1]); s_push = 1; s_pace = 0; s_near = 10; s_goes = 1;
            if (l > 60) { s_goal[0] = at[0] + 900 * v[0] / l; s_goal[1] = at[1] + 900 * v[1] / l; if (E.mode == E_WAY) { E.to[0] = at[0] + 2500 * v[0] / l; E.to[1] = at[1] + 2500 * v[1] / l; E.pitch = pcg_clamp(atan2f(v[2], l) * 0.7f - 0.13f, -0.6f, 0.3f); } }
            done = t > (double)q->v[0]; if (done) s_goes = 0;
        } else if (!strcmp(w, "until")) {
            const char* k = q->word; const int is = !strncmp(k, "ground", 6) ? state == 0 || state == 2 : !strncmp(k, "air", 3) ? state == 7 : !strncmp(k, "hold", 4) || !strncmp(k, "ride", 4) ? state == 13 || state == 14 : !strncmp(k, "state=", 6) ? state == atoi(k + 6) : 1;
            done = (is && t > 0.05) || t > (double)(q->n ? v[0] : 6);
        } else if (!strcmp(w, "person")) { if (fresh) pc_fp_set(v[0] < 2); done = t > 0.05;
        } else if (!strcmp(w, "idle")) { E.mode = E_REST; if (fresh) s_step = 0; if (!s_step && t > 0.4) { s_step = 1; pc_fp_play_now((int)v[0]); } done = s_step && t > 0.6;
        } else if (!strcmp(w, "gun")) pc_guns_choose((int)v[0], 0);
        else if (!strcmp(w, "sky")) sky((int)v[0]);
        else if (!strcmp(w, "seed")) s_rand = 0x2545F491u ^ (uint32_t)v[0] * 0x9E3779B9u;
        else if (!strcmp(w, "fetch")) { if (!pc_guns_test_fetch(v[0], v[1], v[2], at)) fprintf(stderr, "[player] nobody to fetch\n"); }
        else if (!strcmp(w, "list")) pc_guns_test_rails(at);
        else if (!strcmp(w, "grid")) {                                       /* four rows a frame */
            const float d = fmaxf(v[4], 10); const int cols = (int)((v[2] - v[0]) / d) + 1; if (fresh) { s_step = 0; fprintf(stderr, "[player] grid x from %.0f, %d columns, %.0f apart\n", (double)v[0], cols, (double)d); }
            for (int k = 0; k < 4 && v[1] + (float)s_step * d <= v[3]; k++, s_step++) {
                char l[400]; int n = 0; const float y = v[1] + (float)s_step * d;
                for (int i = 0; i < cols && n < 380; i++) { const float p[3] = { v[0] + (float)i * d, y, v[5] }; float z; n += pc_guns_test_ground(p, &z) ? snprintf(l + n, sizeof l - (size_t)n, "%4.0f", (double)z * 0.1) : snprintf(l + n, sizeof l - (size_t)n, "  .."); }
                l[n] = 0; fprintf(stderr, "[player] y %6.0f %s\n", (double)y, l);
            }
            done = v[1] + (float)s_step * d > v[3];
        }
        else if (!strcmp(w, "find")) {                                       /* where the things of a class are, once a second */
            if ((int)t + 1 > s_step) {
                static uint32_t key[8192]; const uint32_t n = wc_objects(key, 8192, 0); s_step = (int)t + 1;
                for (uint32_t i = 0; i < n; i++) { const uint32_t o = key[i], vt = R32(o); if (vt < 0x00930000u || vt > 0x00BA0000u || wc_class(vt) != (int)v[0]) continue; fprintf(stderr, "[player] find %d: %08X at %.0f %.0f %.0f\n", (int)v[0], o, (double)RF(o + 0xE0u), (double)RF(o + 0xE4u), (double)RF(o + 0xE8u)); }
            }
            done = t > (double)v[1];
        } else if (!strcmp(w, "movers")) {
            static struct { uint32_t o; float p[3]; } was[8192]; static double then;
            if (fresh) { memset(was, 0, sizeof was); then = t; }
            if (fresh || t - then >= 0.5) {
                static uint32_t key[8192]; const uint32_t n = wc_objects(key, 8192, 0); const float gone = (float)(t - then), fast = q->n > 1 ? v[1] : 300, reach = q->n > 2 ? v[2] : 15000; then = t;
                for (uint32_t i = 0; i < n; i++) {
                    const uint32_t o = key[i], vt = R32(o), h = (o >> 4) * 2654435761u >> 19; if (vt < 0x00930000u || vt > 0x00BA0000u) continue;
                    const float p[3] = { RF(o + 0xE0u), RF(o + 0xE4u), RF(o + 0xE8u) }; if (!isfinite(p[0] + p[1] + p[2]) || hypotf(p[0] - at[0], p[1] - at[1]) > reach) { was[h].o = 0; continue; }
                    if (was[h].o == o && gone > 0.1f && was[h].p[2] > -1e6f) { const float d = pcg_apart(p, was[h].p) / gone; if (d > fast && d < 9000) fprintf(stderr, "[player] mover class %d vt %08X obj %08X at %.0f %.0f %.0f, %.0f cm/s, %.0f away\n", wc_class(vt), vt, o, (double)p[0], (double)p[1], (double)p[2], (double)d, (double)pcg_apart(p, at)); }
                    was[h].o = o; memcpy(was[h].p, p, 12);
                }
            }
            done = t > (double)v[0];
        } else if (!strcmp(w, "round")) {
            const int n = (int)v[0] > 0 ? (int)v[0] : 4; const float each = q->n > 1 ? v[1] : 0.5f; const int k = (int)(t / (double)each); if (fresh) { E.mode = E_REST; s_until = s_yaw; }
            if (k < n) { E.addy = wrap(s_until + 6.2831853f * (float)k / (float)n - s_yaw); E.addp = (q->n > 2 ? v[2] * RAD : -0.06f) - s_pitch; if (k + 1 != s_step) { s_step = k + 1; fprintf(stderr, "[player] view %d of %d at %.0f %.0f %.0f, yaw %.0f\n", k, n, (double)at[0], (double)at[1], (double)at[2], (double)((s_until + 6.2831853f * (float)k / (float)n) / RAD)); } }
            static int views; if (k < n && fmod(t, (double)each) > 0.6 * (double)each && s_goal[0] != (float)(1 + k + 100 * s_at)) { char name[40]; snprintf(name, sizeof name, "%03d_%d", views / n, k); if (shot(name)) { s_goal[0] = (float)(1 + k + 100 * s_at); views++; fprintf(stderr, "[player] picture %s\n", name); } }
            done = k >= n;
        } else if (!strcmp(w, "roll")) done = roll(q->word, (int)v[0]) || t > 3;
        else if (!strcmp(w, "cut")) { if (vk_film_cut) vk_film_cut(); }
        else if (!strcmp(w, "set")) {                        /* a setting that can change while the game runs */
            char k[40]; snprintf(k, sizeof k, "%s", q->word); char* v = strchr(k, ' ');
            if (v) { *v++ = 0; ps3_setting_apply(k, v); }
            done = 1;
        }
        else if (!strcmp(w, "shot")) done = shot(q->word) || t > 2;
        else if (strcmp(w, "say")) fprintf(stderr, "[player] not known: %s\n", w);
        if (fresh) fprintf(stderr, "[player] ms %llu: %s %s (at %.0f %.0f %.0f, state %d)\n", ps3_ms_now(), w, q->word, (double)at[0], (double)at[1], (double)at[2], state);
        if (!done && !q->along) break;
        s_at++; s_new = 1;
        if (!strcmp(w, "place") || !strcmp(w, "roof")) break;
    }
    if (E.mode == E_THING) { if (ok(E.thing)) for (uint32_t k = 0; k < 3; k++) E.to[k] = RF(E.thing + 0xE0u + 4u * k); if (!pcg_fine(E.to)) E.mode = E_REST; }
    eyes(); feet(at);
    if (s_tap_for > 0) s_tap_for -= s_dt; else s_tap = 0;
    pc_guns_test_press((uint16_t)(s_held | s_tap));
    return 1;
}
int pc_player_frame(uint32_t cole) { return pc_player_on() ? player(cole) : 0; }
