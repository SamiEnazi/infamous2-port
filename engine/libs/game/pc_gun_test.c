/* pc_gun_test.c -- (guns) a show for the camera: moments of the gun's pose put on by a script and photographed, so the same pictures
 * can be made again after every change. Tests only: PS3_PC_GUN_SHOW=<file> (read at boot); nothing of it runs without.
 *
 *   a line: <seconds after the world mark (PS3RECOMP_ENG_WORLD_MARK's file)> <what> [<value>]
 *     weapon n, out 0/1, aim 0/1, yaw d, pitch d (from his facing; it gets there at 400 degrees a second)
 *     age s    the moment s seconds into a shot, held; -1 = none          fire  one shot        rate n  so many shots a second, 0 = stop
 *     way s    the moment s seconds out of the holster, held; -1 = as it goes
 *     cam y,p  the player's camera y degrees round him from straight behind (+: to his right), p up; held until "cam off"
 *     stick x,y  the left stick (x right, y forward, -100..100), held until "stick off"; look: the right one      press m  buttons held (CELL_PAD_CTRL bits), 0 = none
 *     up h     he is put h cm higher (and falls)          ride  waits until he grinds (PS3_PC_GUNS_TEST=gx), at most 75 s; the clock stands
 *     live 0/1  1: the game's own state (its aim, its reticle, its shots) with only age and way held; press 0x400 = L1
 *     clip n,ms,f   n pictures ms apart while it goes on (f_00.png ..)
 *     shot f   a picture of the game's own image to <dir of PS3_PC_GUN_SHOW_OUT>/f.png */
#include "pc_guns.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define PATH_SEP '\\'
#else
#include <pthread.h>
#include <unistd.h>
#endif
unsigned long long ps3_ms_now(void);
int vk_debug_shot(const char* path) __attribute__((weak));     /* 0: the last one is not taken yet */

enum { LINES = 600 };
static struct { double at; char what[12]; char arg[64]; } s_line[LINES];
static int s_n;
static volatile float s_kick = 1;                       /* the strength of the show's shots (a real one: the weapon file's) */
static volatile int s_on, s_weapon = 1, s_out, s_aim, s_live;
static volatile float s_yaw_to, s_pitch_to, s_rate;
static volatile uint32_t s_fired;
static volatile unsigned long long s_fired_ms;
volatile float g_gun_show_age = -1.0f, g_gun_show_way = -1.0f;
static char s_dir[500], s_mark[600];
volatile int g_gun_show_look = -1;                /* the right stick, the same */
volatile int g_gun_show_stick = -1;              /* cellPad.c: x | y << 8, 128 = the middle; -1 = the player's own */
static volatile int s_cam_on; static volatile float s_cam_yaw, s_cam_pitch, s_lift;
void pc_guns_test_hold(uint16_t buttons);

static void nap(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}
static void fire(void) { s_fired_ms = ps3_ms_now(); __atomic_fetch_add(&s_fired, 1u, __ATOMIC_RELEASE); }
static void show(void)
{
    for (;;) { FILE* f = fopen(s_mark, "rb"); if (f) { fclose(f); break; } nap(50); }
    unsigned long long t0 = ps3_ms_now(), next = 0;
    fprintf(stderr, "[gun-show] starts: %d lines\n", s_n);
    __atomic_store_n(&s_on, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < s_n;) {
        const unsigned long long now = ps3_ms_now();
        if (s_rate > 0 && now >= next) { fire(); next = now + (unsigned long long)(1000.0f / s_rate); }
        if ((double)(now - t0) * 0.001 < s_line[i].at) { nap(3); continue; }
        const char *w = s_line[i].what, *v = s_line[i].arg; const float x = (float)atof(v);
        if (!strcmp(w, "weapon")) s_weapon = atoi(v);
        else if (!strcmp(w, "out")) s_out = atoi(v);
        else if (!strcmp(w, "aim")) s_aim = atoi(v);
        else if (!strcmp(w, "live")) s_live = atoi(v);
        else if (!strcmp(w, "yaw")) s_yaw_to = x;
        else if (!strcmp(w, "pitch")) s_pitch_to = x;
        else if (!strcmp(w, "age")) g_gun_show_age = x;
        else if (!strcmp(w, "way")) g_gun_show_way = x;
        else if (!strcmp(w, "rate")) { s_rate = x; next = 0; }
        else if (!strcmp(w, "fire")) fire();
        else if (!strcmp(w, "cam")) { float y = 0, q = 0; const int n = sscanf(v, "%f,%f", &y, &q); s_cam_yaw = y; s_cam_pitch = q; s_cam_on = n >= 1; }
        else if (!strcmp(w, "stick") || !strcmp(w, "look")) {
            float a = 0, c = 0; const int n = sscanf(v, "%f,%f", &a, &c);
            const int X = (int)(128 + 1.27f * a), Y = (int)(128 - 1.27f * c);
            *(w[0] == 's' ? &g_gun_show_stick : &g_gun_show_look) = n < 2 ? -1 : (X < 0 ? 0 : X > 255 ? 255 : X) | (Y < 0 ? 0 : Y > 255 ? 255 : Y) << 8;
        }
        else if (!strcmp(w, "press")) pc_guns_test_hold((uint16_t)strtoul(v, NULL, 0));       /* down until the next one */
        else if (!strcmp(w, "kick")) s_kick = x;
        else if (!strcmp(w, "up")) s_lift = x;
        else if (!strcmp(w, "ride")) {
            pc_guns_state g; const unsigned long long a = ps3_ms_now(); int on = 0;
            while (!on && ps3_ms_now() - a < 75000ull) { on = pc_guns_read(&g) && (*v == 'w' ? g.balancing : g.grinding); if (!on) nap(5); }
            fprintf(stderr, "[gun-show] %s after %.1f s\n", !on ? "no ride" : *v == 'w' ? "he stands on a wire" : "he rides", (double)(ps3_ms_now() - a) * 0.001);
            t0 += ps3_ms_now() - a;
        }
        else if (!strcmp(w, "shot") && vk_debug_shot) { char p[700]; snprintf(p, sizeof p, "%s/%s.png", s_dir, v); const unsigned long long a = ps3_ms_now();
            remove(p);
            for (int k = 0; k < 200 && !vk_debug_shot(p); k++) nap(5);
            /* the picture is taken when the writer comes to it: the show stands still until the file is there */
            for (int k = 0; k < 400; k++) { FILE* f = fopen(p, "rb"); if (f) { fclose(f); break; } nap(5); }
            t0 += ps3_ms_now() - a;
        }
        else if (!strcmp(w, "clip")) {          /* as it goes, half size: the writer's own clips, asked for as a driver does */
            int n = 0, ms = 0; char name[40], tmp[640]; const char* q = getenv("PS3RECOMP_SHOT_REQ");
            if (q && sscanf(v, "%d,%d,%39s", &n, &ms, name) == 3) {
                snprintf(tmp, sizeof tmp, "%s.t", q);
                FILE* f = fopen(tmp, "wb"); if (f) { fprintf(f, "clip %d %d %s/%s", n, ms, s_dir, name); fclose(f); rename(tmp, q); }
            }
        }
        i++;
    }
    pc_guns_test_hold(0);
    fprintf(stderr, "[gun-show] over\n");
}
#ifdef _WIN32
static DWORD WINAPI show_main(LPVOID u) { (void)u; show(); return 0; }
#else
static void* show_main(void* u) { (void)u; show(); return NULL; }
#endif
void pc_gun_test_install(void)
{
    const char *e = getenv("PS3_PC_GUN_SHOW"), *o = getenv("PS3_PC_GUN_SHOW_OUT"), *m = getenv("PS3RECOMP_ENG_WORLD_MARK");
    if (!e || !*e || !m || !*m || !pc_guns_on()) return;
    snprintf(s_dir, sizeof s_dir, "%s", o && *o ? o : "."); snprintf(s_mark, sizeof s_mark, "%s", m);
    FILE* f = fopen(e, "rb");
    if (!f) { fprintf(stderr, "[gun-show] %s: not there\n", e); return; }
    char l[200];
    while (s_n < LINES && fgets(l, sizeof l, f)) {
        s_line[s_n].arg[0] = 0;
        if (l[0] != '#' && sscanf(l, "%lf %11s %63s", &s_line[s_n].at, s_line[s_n].what, s_line[s_n].arg) >= 2) s_n++;
    }
    fclose(f);
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 0, show_main, NULL, 0, NULL); if (h) CloseHandle(h);
#else
    pthread_t t; if (!pthread_create(&t, NULL, show_main, NULL)) pthread_detach(t);
#endif
}

/* the game's side of it, once a frame in Cole's update (cheats.cpp): 1 = turn the camera (from his facing, radians, 0 = behind him);
 * 2 = put him `lift` cm higher; 0 = nothing */
int pc_gun_test_game(float* yaw, float* pitch, float* lift)
{
    if (!__atomic_load_n(&s_on, __ATOMIC_ACQUIRE)) return 0;
    const float up = s_lift; int k = 0;
    if (s_cam_on) { *yaw = s_cam_yaw * 0.0174533f; *pitch = s_cam_pitch * 0.0174533f; k |= 1; }
    if (up != 0) { s_lift = 0; *lift = up; k |= 2; }
    return k;
}
/* the pose asks: the show's state over the game's. root: his place, rows forward / left / up / where. 1 = the show runs */
int pc_gun_test(pc_guns_state* s, const float root[4][4])
{
    static float yaw, pitch; static double was; static uint32_t frame;
    if (!__atomic_load_n(&s_on, __ATOMIC_ACQUIRE)) return 0;
    if (s_live) return s->weapon > 0 ? 2 : 0;
    const double now = (double)(ps3_ms_now() % 100000000ull) * 0.001;
    const float step = (float)(now - was) * 400.0f, most = step > 0 && step < 400.0f ? step : 0;
    const float dy = s_yaw_to - yaw, dp = s_pitch_to - pitch;
    yaw += fabsf(dy) < most ? dy : dy > 0 ? most : -most; pitch += fabsf(dp) < most ? dp : dp > 0 ? most : -most;
    was = now;
    s->frame = ++frame; s->time = now; s->weapon = s_weapon; s->out = s_out; s->aiming = s_aim;
    s->aim_yaw = fmodf(yaw + 540.0f, 360.0f) - 180.0f; s->aim_pitch = pitch;
    const float y = yaw * 0.0174533f, p = pitch * 0.0174533f, d[3] = { cosf(p) * cosf(y), cosf(p) * sinf(y), sinf(p) };
    for (int k = 0; k < 3; k++) {
        s->cole[k] = root[3][k];
        s->reticle[k] = root[3][k] + 145.0f * root[2][k] + 1500.0f * (d[0] * root[0][k] + d[1] * root[1][k] + d[2] * root[2][k]);
    }
    s->shot_count = __atomic_load_n(&s_fired, __ATOMIC_ACQUIRE);
    s->shot_age = s->shot_count ? (float)(ps3_ms_now() - s_fired_ms) * 0.001f : 1.0e9f; s->shot_strength = s_kick;
    return 1;
}
