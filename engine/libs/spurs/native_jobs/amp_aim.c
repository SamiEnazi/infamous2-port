/* amp_aim.c -- Cole's Amp aim: when it is on, how far it is blended in, the pose's numbers (engine/docs/AMP_AIM.md).
 * The pose itself is job218_aim.h, inside the skeletal animation job.
 *
 *   PS3_AMP_AIM=1              on all the time (tests); 0 = never, whatever is held
 *   PS3_AMP_AIM_KEY / _PAD     what is held to aim (cellPad.c, cellPad_amp_aim_held: default the G key, or R3)
 *   PS3_AMP_AIM_POSE=<file>    the pose's numbers, `name = value` lines (tools/amp_aim_pose.txt has them all); read
 *                              again when the file changes, so a pose can be tuned while the game runs
 *   PS3_AMP_AIM_NANCHECK=1     every value of Cole's pose checked before it leaves the job; a count in the log
 *
 * The blend follows the job's own clock (the game's time, 1440 a second), so it pauses with the game. Every number of a
 * pose file is checked: not a number, or out of its range, and the default stays (the log says which). */
#include "amp_aim.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int cellPad_amp_aim_held(void);     /* libs/input/cellPad.c */

/* the presets (PS3_AMP_AIM_PRESET=<name>, or `preset = <name>` as the first line of a pose file; default amp) */
#define AMP_BASE .blend_in = 0.2f, .blend_out = 0.2f, .spine_share = { 0.25f, 0.35f, 0.4f }, .amp_fwd = { -1, 0, 0 }, .amp_up = { 0, 0, 1 }, .reach = 0.97f, .index_curl = -1, .thumb_curl = -1, .curl_share = { 0.25f, 1.0f, 0.9f }, \
                 .holster_joint = 12, .holster_pos = { -3.0f, -22.0f, 93.0f }, .holster_fwd = { 0, 0, -1 }, .holster_up = { 1, 0, 0 }, \
                 .motion_keep = 0.8f, .motion_smooth = 0.5f, .motion_max = 15.0f, .sway_hz = 3.5f, .sway_damp = 0.55f, .sway_max = 6.0f, .sway_turn_max = 8.0f, \
                 .walk_speed = 200.0f, .run_speed = 550.0f, .run_pitch = -35.0f, .run_drop = 12.0f, .run_arm = 0.6f, .run_chest = 0.5f, \
                 .recoil_back = 4.0f, .recoil_up = 1.5f, .recoil_deg = 7.0f, \
                 .clip_slot = -1, .clip_spine = 0.33f, .clip_spine_max = 20.0f, .clip_rate = 1.0f, .clip_motion = 1.0f, \
                 .elbow_pole = { -0.2f, -0.3f, -1.0f }, .left_elbow_pole = { -0.2f, 0.3f, -1.0f }
static const struct { const char* name; amp_pose p; } s_presets[] = {
    /* the Amp in both hands like a rifle: right fist at the shoulder's height, the left one far along the Amp */
    { "amp", { AMP_BASE, .chest_follow = 1.0f, .chest_yaw = -20.0f, .chest_pitch = 4.0f, .head_follow = 0.8f, .head_pitch = -4.0f,
               .hand_fwd = 24.0f, .hand_side = -12.0f, .hand_up = 14.0f, .hand_thumb = { 1, 0, 0 }, .hand_bone = { 0, 0.6f, 0.8f },
               .left_hand = 1.0f, .left_grip = 30.0f, .left_thumb = { 1, 0, 0 }, .left_bone = { 0, -0.9f, 0.3f }, .left_off = { 0, 0, -2.0f }, .hand_curl = 30.0f, .left_curl = 30.0f } },
    /* a rifle (a long gun in the Amp's model): stock at the right shoulder, the left hand on the fore-grip */
    { "rifle", { AMP_BASE, .chest_follow = 1.0f, .chest_yaw = -25.0f, .chest_pitch = 2.0f, .head_follow = 0.9f, .head_pitch = -6.0f, .head_yaw = 6.0f,
                 .hand_fwd = 20.0f, .hand_side = -14.0f, .hand_up = 16.0f, .hand_thumb = { 1, 0, 0 }, .hand_bone = { 0, 0.6f, 0.8f },
                 .left_hand = 1.0f, .left_grip = 26.0f, .left_thumb = { 1, 0, 0 }, .left_bone = { 0, -0.9f, 0.3f }, .left_off = { 0, 0, -3.0f }, .hand_curl = 30.0f, .left_curl = 35.0f } },
    /* a handgun, one-handed: the right arm out along the aim at the shoulder's height, the wrist straight, the left arm the game's */
    /* (12-20: the fist 44 cm out locked the elbow straight, a stiff arm; 36 leaves it a little bent) */
    { "pistol", { AMP_BASE, .chest_follow = 1.0f, .chest_yaw = -15.0f, .head_follow = 0.9f, .head_pitch = -2.0f,
                  .hand_fwd = 36.0f, .hand_side = -8.0f, .hand_up = 10.0f, .hand_thumb = { 0, 0, 1 }, .hand_bone = { 1, 0, 0 },
                  .left_hand = 0, .left_thumb = { 1, 0, 0 }, .left_bone = { 0.5f, -0.75f, 0.3f }, .hand_curl = 30.0f } },
};
#undef AMP_BASE
#define N_PRESETS (int)(sizeof s_presets / sizeof s_presets[0])
static int s_preset_env;                    /* PS3_AMP_AIM_PRESET's preset */
static volatile int s_preset_cur;           /* the one the pose in use started from */
static int preset_of(const char* n)
{
    for (int i = 0; i < N_PRESETS; i++) if (!strcmp(s_presets[i].name, n)) return i;
    return -1;
}
/* name, place in amp_pose, how many floats, range */
typedef struct { const char* name; size_t off; int n; float lo, hi; } field;
#define F(m, n_, lo, hi) { #m, offsetof(amp_pose, m), n_, lo, hi }
static const field s_fields[] = {
    F(blend_in, 1, 0.01f, 5), F(blend_out, 1, 0.01f, 5), F(aim_yaw, 1, -90, 90), F(aim_pitch, 1, -80, 80),
    F(chest_follow, 1, 0, 1), F(chest_yaw, 1, -90, 90), F(chest_pitch, 1, -60, 60), F(chest_roll, 1, -60, 60),
    F(spine_share, 3, 0, 1), F(head_follow, 1, 0, 1), F(head_yaw, 1, -90, 90), F(head_pitch, 1, -60, 60),
    F(hand_fwd, 1, -100, 100), F(hand_side, 1, -100, 100), F(hand_up, 1, -100, 100), F(hand_thumb, 3, -1, 1), F(hand_bone, 3, -1, 1),
    F(amp_fwd, 3, -1, 1), F(amp_up, 3, -1, 1), F(amp_roll, 1, -180, 180), F(amp_shift, 1, -60, 60),
    F(left_hand, 1, 0, 1), F(left_grip, 1, -60, 80), F(left_off, 3, -40, 40), F(left_thumb, 3, -1, 1), F(left_bone, 3, -1, 1), F(hand_curl, 1, -120, 120), F(left_curl, 1, -120, 120), F(index_curl, 1, -120, 120), F(thumb_curl, 1, -120, 120), F(curl_share, 3, 0, 2), F(hand_hold, 3, -20, 20), F(reach, 1, 0.5f, 0.995f),
    F(gun, 1, 0, 1), F(holster_joint, 1, 0, 285), F(holster_pos, 3, -200, 250), F(holster_fwd, 3, -1, 1), F(holster_up, 3, -1, 1),
    F(motion_keep, 1, 0, 1), F(motion_smooth, 1, 0.05f, 3), F(motion_max, 1, 0, 45), F(sway_hz, 1, 0.5f, 20), F(sway_damp, 1, 0.1f, 2),
    F(sway_max, 1, 0, 30), F(sway_turn_max, 1, 0, 30), F(walk_speed, 1, 0, 5000), F(run_speed, 1, 1, 5000), F(run_pitch, 1, -80, 30),
    F(run_drop, 1, -30, 60), F(run_arm, 1, 0, 1), F(run_chest, 1, 0, 1), F(recoil_back, 1, 0, 20), F(recoil_up, 1, -10, 10), F(recoil_deg, 1, 0, 30), F(gun_hand, 1, 0, 1),
    F(clips, 1, 0, 1), F(clip_set, 1, 0, AMP_CLIP_SETS - 1), F(clip_slot, 1, -1, AMP_CLIP_SLOTS - 1), F(clip_spine, 1, 0, 1), F(clip_spine_max, 1, 0, 45),
    F(clip_rate, 1, 0.1f, 4), F(clip_motion, 1, 0, 2), F(elbow_pole, 3, -1, 1), F(left_elbow_pole, 3, -1, 1),
};
static const char* const s_set_names[] = { "pistol", "rifle", "pistol_b" };     /* the sets of tools/gun_clip_pack.py, in its order */
#undef F

static amp_pose s_pose[2];                  /* (set by init) */
static volatile int s_cur;                  /* which of the two is read */
static volatile int s_gun = -1;            /* PS3_AMP_AIM_GUN: 1 / 0, -1 the pose's `gun` */
static volatile int s_init, s_force = -1, s_nan;   /* (written under the lock) */
static const char* s_file;
static long long s_file_stamp = -1;
static int32_t s_last, s_next_look;
static int s_have;
static volatile float s_w;
static volatile int s_any;                  /* s_w > 0 */
static volatile char s_lock;
static void lock(void) { while (__atomic_test_and_set(&s_lock, __ATOMIC_ACQUIRE)) { } }
static void unlock(void) { __atomic_clear(&s_lock, __ATOMIC_RELEASE); }

static long long stamp_of(const char* f)
{
#if defined(_WIN32)
    struct _stat64 st;
    if (_stat64(f, &st)) return -1;
#else
    struct stat st;
    if (stat(f, &st)) return -1;
#endif
    return (long long)st.st_mtime * 1000003LL + (long long)st.st_size;
}

static int finite_f(float x) { return x == x && x - x == 0; }
static void norm_axis(float v[3], const float d[3])
{
    const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 0.1f) || !finite_f(l)) { memcpy(v, d, 12); return; }
    for (int i = 0; i < 3; i++) v[i] /= l;
}
/* the per-rig lines of "Cole with pistol" (amp_rig): `rig = <hash, hex>` starts a block (before any: Cole's, 03727786);
 * `fist = <joint> x y z w`, `gun_joint = <joint>`, `gun_at = x y z`, `gun_q = x y z w`, `sockets = <joint> <joint>`.
 * 1: the line was one of them (a bad one is logged and left out) */
static int rig_line(amp_pose* p, const char* name, const char* s, int* cur, const char* fn, int at)
{
    static const char* const names[] = { "rig", "fist", "gun_joint", "gun_at", "gun_q", "sockets" };
    int k = 0;
    while (k < 6 && strcmp(name, names[k])) k++;
    if (k == 6) return 0;
    if (k != 0 && *cur == -2) return 1;         /* (the lines of a bad block) */
    if (k == 0 || *cur < 0) {                   /* a block: an empty slot, or the one of that hash */
        unsigned long h = 0x03727786ul;
        if (k == 0) { char* e; h = strtoul(s, &e, 16); if (e == s || !h || h > 0xFFFFFFFFul) { fprintf(stderr, "[amp-aim] %s line %d: rig wants a hash (hex)\n", fn, at); *cur = -2; return 1; } }
        int r = 0;
        while (r < AMP_RIGS && p->rig[r].hash && p->rig[r].hash != (uint32_t)h) r++;
        if (r == AMP_RIGS) { fprintf(stderr, "[amp-aim] %s line %d: at most %d rigs\n", fn, at, AMP_RIGS); *cur = -2; return 1; }
        if (!p->rig[r].hash) { memset(&p->rig[r], 0, sizeof p->rig[r]); p->rig[r].hash = (uint32_t)h; p->rig[r].hand = -1; p->rig[r].sheath = 35; p->rig[r].carried = 188; p->rig[r].gq[3] = 1; }
        *cur = r;
        if (k == 0) return 1;
    }
    amp_rig* R = &p->rig[*cur];
    float v[5]; int n = 0; const char* c = s;
    for (; n < 5; n++) { char* e; v[n] = strtof(c, &e); if (e == c) break; c = e; }
    int ok = 1;
    for (int i = 0; i < n; i++) ok &= finite_f(v[i]);
    const int want[6] = { 0, 5, 1, 3, 4, 2 };
    ok &= n == want[k];
    if (ok && (k == 1 || k == 2 || k == 5)) ok = v[0] >= 0 && v[0] < 512 && v[0] == (float)(int)v[0] && (k != 5 || (v[1] >= 0 && v[1] < 512 && v[1] == (float)(int)v[1]));
    if (ok && k == 3) ok = fabsf(v[0]) <= 100 && fabsf(v[1]) <= 100 && fabsf(v[2]) <= 100;
    const float* q = k == 1 ? v + 1 : v;
    if (ok && (k == 1 || k == 4)) { const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); ok = l > 0.5f && l < 2.0f; }
    if (ok && k == 1 && R->nf >= AMP_FIST_MAX) ok = 0;
    if (!ok) { fprintf(stderr, "[amp-aim] %s line %d: %s wants %d number(s) in range; left out\n", fn, at, name, want[k]); return 1; }
    switch (k) {
    case 1: { const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
              R->fj[R->nf] = (int32_t)v[0]; for (int i = 0; i < 4; i++) R->fq[R->nf][i] = q[i] / l; R->nf++; break; }
    case 2: R->hand = (int32_t)v[0]; break;
    case 3: memcpy(R->gt, v, 12); break;
    case 4: { const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); for (int i = 0; i < 4; i++) R->gq[i] = q[i] / l; break; }
    case 5: R->sheath = (int32_t)v[0]; R->carried = (int32_t)v[1]; break;
    }
    return 1;
}

/* the file into p (p starts as the defaults); 0: it could not be read */
static int load(amp_pose* p, const char* fn)
{
    FILE* f = fopen(fn, "r");
    if (!f) return 0;
    *p = s_presets[s_preset_env].p;
    int pre = s_preset_env;
    int rig = -1;                               /* the `rig =` block the lines are in (-1: none yet: Cole's) */
    char ln[256]; int at = 0;
    while (fgets(ln, sizeof ln, f)) {
        at++;
        char* c = strchr(ln, '#'); if (c) *c = 0;
        char* eq = strchr(ln, '='); if (!eq) continue;
        *eq = 0;
        char name[64]; if (sscanf(ln, " %63s", name) != 1) continue;
        if (!strcmp(name, "preset")) {           /* (the lines before it are dropped: put it first) */
            char v[64]; const int k = sscanf(eq + 1, " %63s", v) == 1 ? preset_of(v) : -1;
            if (k < 0) fprintf(stderr, "[amp-aim] %s line %d: no preset of that name (amp, rifle, pistol)\n", fn, at);
            else { *p = s_presets[k].p; pre = k; rig = -1; }
            continue;
        }
        if (rig_line(p, name, eq + 1, &rig, fn, at)) continue;
        const field* fd = NULL;
        for (size_t i = 0; i < sizeof s_fields / sizeof s_fields[0]; i++) if (!strcmp(s_fields[i].name, name)) fd = &s_fields[i];
        if (!fd) { fprintf(stderr, "[amp-aim] %s line %d: no setting '%s'\n", fn, at, name); continue; }
        float v[3]; char* s = eq + 1; int n = 0;
        if (!strcmp(name, "clip_set")) {            /* a set by its name */
            char w[32];
            if (sscanf(s, " %31[a-z_]", w) == 1) {
                const int nk = (int)(sizeof s_set_names / sizeof s_set_names[0]);
                int k = 0;
                while (k < nk && strcmp(w, s_set_names[k])) k++;
                if (k < nk) p->clip_set = (float)k;
                else fprintf(stderr, "[amp-aim] %s line %d: no clip set '%s' (pistol, rifle, pistol_b)\n", fn, at, w);
                continue;
            }
        }
        for (; n < fd->n; n++) { char* e; v[n] = strtof(s, &e); if (e == s) break; s = e; }
        int ok = n == fd->n;
        for (int i = 0; ok && i < n; i++) ok = finite_f(v[i]) && v[i] >= fd->lo && v[i] <= fd->hi;
        if (!ok) { fprintf(stderr, "[amp-aim] %s line %d: %s wants %d number(s) in %g .. %g; the default stays\n", fn, at, name, fd->n, fd->lo, fd->hi); continue; }
        memcpy((char*)p + fd->off, v, 4 * (size_t)n);
    }
    fclose(f);
    /* each pair of directions: unit length, and not the same line (else the pair's defaults) */
    float* pr[4][2] = { { p->amp_fwd, p->amp_up }, { p->hand_thumb, p->hand_bone }, { p->left_thumb, p->left_bone }, { p->holster_fwd, p->holster_up } };
    const float* df[4][2] = { { s_presets[pre].p.amp_fwd, s_presets[pre].p.amp_up }, { s_presets[pre].p.hand_thumb, s_presets[pre].p.hand_bone },
                              { s_presets[pre].p.left_thumb, s_presets[pre].p.left_bone }, { s_presets[pre].p.holster_fwd, s_presets[pre].p.holster_up } };
    static const char* const nm[4] = { "amp_fwd / amp_up", "hand_thumb / hand_bone", "left_thumb / left_bone", "holster_fwd / holster_up" };
    for (int k = 0; k < 4; k++) {
        norm_axis(pr[k][0], df[k][0]); norm_axis(pr[k][1], df[k][1]);
        const float* a = pr[k][0]; const float* u = pr[k][1];
        if (fabsf(a[0] * u[0] + a[1] * u[1] + a[2] * u[2]) > 0.95f) {
            fprintf(stderr, "[amp-aim] %s: %s point the same way; their defaults stay\n", fn, nm[k]);
            memcpy(pr[k][0], df[k][0], 12); memcpy(pr[k][1], df[k][1], 12);
        }
    }
    float t = p->spine_share[0] + p->spine_share[1] + p->spine_share[2];
    if (!(t > 0.01f)) memcpy(p->spine_share, s_presets[pre].p.spine_share, 12), t = 1;
    for (int i = 0; i < 3; i++) p->spine_share[i] /= t;
    s_preset_cur = pre;
    return 1;
}
static void look_at_file(void)              /* (under the lock) */
{
    if (!s_file) return;
    const long long st = stamp_of(s_file);
    if (st == s_file_stamp) return;
    s_file_stamp = st;
    const int nx = !s_cur;
    if (st < 0 || !load(&s_pose[nx], s_file)) {
        fprintf(stderr, "[amp-aim] PS3_AMP_AIM_POSE=%s cannot be read: the preset %s\n", s_file, s_presets[s_preset_env].name);
        s_pose[nx] = s_presets[s_preset_env].p; s_preset_cur = s_preset_env;
    }
    else fprintf(stderr, "[amp-aim] pose read from %s\n", s_file);
    __atomic_store_n(&s_cur, nx, __ATOMIC_RELEASE);
}
static char s_mod_file[1024];               /* amp_aim_set_pose_file's (a game mod's) */
void amp_aim_set_pose_file(const char* path)
{
    if (!path || !*path || strlen(path) >= sizeof s_mod_file) return;
    lock();
    const char* e = getenv("PS3_AMP_AIM_POSE");
    if (!(e && *e)) {
        strcpy(s_mod_file, path);
        fprintf(stderr, "[amp-aim] a game mod brings the pose file %s\n", s_mod_file);
        if (s_init) { s_file = s_mod_file; s_file_stamp = -1; look_at_file(); }
    }
    unlock();
}
static void init(void)                      /* (under the lock) */
{
    if (s_init) return;
    s_init = 1;
    const char* e = getenv("PS3_AMP_AIM");
    s_force = e && *e ? (e[0] == '1' ? 1 : e[0] == '0' ? 0 : -1) : 0;      /* (guns) not set = off: the key and the buttons are the guns' */
    e = getenv("PS3_AMP_AIM_NANCHECK"); s_nan = e && e[0] == '1';
    e = getenv("PS3_AMP_AIM_GUN"); s_gun = e && *e ? e[0] == '1' : -1;
    e = getenv("PS3_AMP_AIM_PRESET");
    if (e && *e) {
        const int k = preset_of(e);
        if (k < 0) fprintf(stderr, "[amp-aim] PS3_AMP_AIM_PRESET=%s: no such preset (amp, rifle, pistol); amp\n", e);
        s_preset_env = k < 0 ? 0 : k;
    }
    s_pose[0] = s_pose[1] = s_presets[s_preset_env].p; s_preset_cur = s_preset_env;
    e = getenv("PS3_AMP_AIM_POSE"); s_file = e && *e ? e : s_mod_file[0] ? s_mod_file : NULL;
    look_at_file();
}

/* the game's own aim (cheats.cpp, the aim camera's step: once a frame while the player aims): with a gun, aiming is the
 * game's aim (L1 / the right mouse button), the gun's pitch the camera's. The renderer's clock tells "this frame" */
unsigned long long ps3_ms_now(void);        /* libs/video/cellGcmSys.c */
static volatile uint32_t s_game_pitch_bits;
static volatile unsigned long long s_game_aim_ms;
static volatile int32_t s_fired;
void amp_aim_game_aim(float pitch_rad)
{
    if (!(pitch_rad == pitch_rad) || pitch_rad < -1.6f || pitch_rad > 1.6f) return;
    uint32_t b; memcpy(&b, &pitch_rad, 4);
    __atomic_store_n(&s_game_pitch_bits, b, __ATOMIC_RELAXED);
    __atomic_store_n(&s_game_aim_ms, ps3_ms_now(), __ATOMIC_RELEASE);
}
void amp_aim_game_fired(int power)
{
    (void)power;
    if (amp_aim_game_aiming(NULL)) __atomic_fetch_add(&s_fired, 1, __ATOMIC_RELAXED);
}
int amp_aim_game_aiming(float* pitch_deg)
{
    if (!amp_aim_gun()) return 0;
    const unsigned long long t = __atomic_load_n(&s_game_aim_ms, __ATOMIC_ACQUIRE);
    if (!t || ps3_ms_now() - t > 150) return 0;
    if (pitch_deg) {
        const uint32_t b = __atomic_load_n(&s_game_pitch_bits, __ATOMIC_RELAXED);
        float p; memcpy(&p, &b, 4);
        *pitch_deg = p * 57.2957795f;
    }
    return 1;
}
int32_t amp_aim_shots(void) { return __atomic_load_n(&s_fired, __ATOMIC_RELAXED); }

int amp_aim_maybe(void)
{
    if (s_force < 0 && !s_init) { lock(); init(); unlock(); }
    if (s_force == 0) return 0;
    return s_force == 1 || s_any || cellPad_amp_aim_held() || amp_aim_gun();
}

float amp_aim_weight(int32_t now)
{
    lock();
    init();
    const int on = s_force == 1 || (s_force != 0 && (cellPad_amp_aim_held() || amp_aim_game_aiming(NULL)));
    float dt = 0;
    if (s_have && now != s_last) {
        const int32_t d = (int32_t)((uint32_t)now - (uint32_t)s_last);
        dt = d > 0 ? (float)d * (1.0f / 1440.0f) : 0;          /* the game's clock went back (a load): no step */
        if (dt > 0.1f) dt = 0.1f;                                   /* a long gap: one frame's step */
    }
    if (!s_have || (int32_t)((uint32_t)now - (uint32_t)s_next_look) >= 0) { look_at_file(); s_next_look = now + 1440; }
    s_have = 1; s_last = now;
    const amp_pose* P = &s_pose[s_cur];
    float w = s_w + (on ? dt / P->blend_in : -dt / P->blend_out);
    w = w > 0 ? (w < 1 ? w : 1) : 0;
    if (!(w == w)) w = 0;
    s_w = w; s_any = w > 0;
    static int said;
    if (on && !said) { said = 1; fprintf(stderr, "[amp-aim] aiming (%s), preset %s\n", s_force == 1 ? "PS3_AMP_AIM=1" : "held", s_presets[s_preset_cur].name); }
    unlock();
    return w;
}

const amp_pose* amp_aim_pose(void)
{
    if (!s_init) { lock(); init(); unlock(); }
    return &s_pose[__atomic_load_n(&s_cur, __ATOMIC_ACQUIRE)];
}
int amp_aim_nancheck(void) { return s_nan; }
const char* amp_aim_preset(void) { return s_presets[s_preset_cur].name; }
int amp_aim_gun(void)
{
    if (!s_init) { lock(); init(); unlock(); }
    if (s_force == 0) return 0;
    if (s_gun >= 0) return s_gun;
    return amp_aim_pose()->gun > 0.5f;
}
static FILE* s_dump;
static volatile int s_dump_on = -1;
static volatile char s_dump_lock;
int amp_aim_dump_on(void)
{
    if (s_dump_on < 0) {
        while (__atomic_test_and_set(&s_dump_lock, __ATOMIC_ACQUIRE)) { }
        if (s_dump_on < 0) {
            const char* e = getenv("PS3_AMP_AIM_DUMP");
            s_dump = e && *e ? fopen(e, "wb") : NULL;
            if (e && *e) fprintf(stderr, "[amp-aim] PS3_AMP_AIM_DUMP=%s: %s\n", e, s_dump ? "every big rig's pose goes there" : "cannot be written");
            __atomic_store_n(&s_dump_on, s_dump ? 1 : 0, __ATOMIC_RELEASE);
        }
        __atomic_clear(&s_dump_lock, __ATOMIC_RELEASE);
    }
    return s_dump_on;
}
void amp_aim_dump_write(const void* p, size_t n)
{
    if (amp_aim_dump_on() != 1) return;
    while (__atomic_test_and_set(&s_dump_lock, __ATOMIC_ACQUIRE)) { }
    fwrite(p, 1, n, s_dump);
    fflush(s_dump);
    __atomic_clear(&s_dump_lock, __ATOMIC_RELEASE);
}
int amp_aim_find(void)
{
    static int f = -1;
    if (f < 0) { const char* e = getenv("PS3_AMP_AIM_FIND"); f = e && e[0] == '1'; }
    return f;
}

/* ---- the clip pack (tools/gun_clip_pack.py): PS3_AMP_AIM_CLIPS=<file>, read once, every part checked; bad = none ---- */
static amp_clips s_clips;
static volatile int s_clips_state;          /* 0 not read yet, 1 good, -1 none or bad */
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static float qlen(const float* q) { return sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); }
static int clips_load(void)
{
    const char* fn = getenv("PS3_AMP_AIM_CLIPS");
    if (!fn || !*fn) return 0;
    const char* why = NULL;
    FILE* f = fopen(fn, "rb");
    uint8_t* d = NULL; long n = 0;
    if (!f) why = "cannot be read";
    else {
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        if (n < 32 || n > (16 << 20)) why = "has a wrong size";
        else if (!(d = (uint8_t*)malloc((size_t)n))) why = "does not fit in memory";
        else if (fread(d, 1, (size_t)n, f) != (size_t)n) why = "cannot be read";
        fclose(f);
    }
    if (!why) {
        uint32_t h = 2166136261u;
        for (long i = 16; i < n; i++) h = (h ^ d[i]) * 16777619u;
        const uint32_t ncl = le32(d + 16), nst = le32(d + 20), o_clips = le32(d + 24), o_sets = le32(d + 28);
        const uint64_t N = (uint64_t)n;
        if (memcmp(d, "GCLP", 4) || le32(d + 4) != 2) why = "is not a clip pack of version 2 (tools/gun_clip_pack.py)";
        else if (le32(d + 8) != (uint32_t)n || le32(d + 12) != h) why = "is damaged (size or checksum)";
        else if (!ncl || ncl > AMP_CLIP_MAX || !nst || nst > AMP_CLIP_SETS) why = "has counts out of range";
        else if ((o_clips | o_sets) & 15 || o_clips + 16ull * ncl > N || o_sets + 32ull * nst > N) why = "has a part outside the file";
        else {
            amp_clips* K = &s_clips;
            memset(K, 0, sizeof *K);
            K->nclips = ncl; K->nsets = nst;
            for (uint32_t k = 0; k < ncl && !why; k++) {
                const uint8_t* e = d + o_clips + 16 * k;
                const uint32_t ot = le32(e), last = le32(e + 4);
                if ((ot & 15) || last > 4096 || ot + 4ull * AMP_CLIP_TRACK * (last + 1) > N) { why = "has a clip outside the file"; break; }
                const float* x = (const float*)(d + ot);
                for (uint32_t i = 0; i < AMP_CLIP_TRACK * (last + 1) && !why; i++) if (!finite_f(x[i]) || fabsf(x[i]) > 100) why = "has a value not finite or out of range";
                for (uint32_t fr = 0; fr <= last && !why; fr++) {
                    const float* r = x + AMP_CLIP_TRACK * fr;
                    if (fabsf(qlen(r) - 1) > 1e-2f || fabsf(qlen(r + 4) - 1) > 1e-2f) why = "has a turn that is not a unit quaternion";
                }
                K->clip[k].track = x; K->clip[k].last = last;
            }
            for (uint32_t s = 0; s < nst && !why; s++) {
                const uint8_t* e = d + o_sets + 32 * s;
                memcpy(K->set_name[s], e, 11); K->set_name[s][11] = 0;
                for (int i = 0; i < AMP_CLIP_SLOTS; i++) {
                    const int32_t v = (int32_t)le32(e + 12 + 4 * i);
                    if (v < -1 || v >= (int32_t)ncl || (i == 0 && v < 0)) why = "has a set of clips out of range";
                    K->slot[s][i] = v;
                }
            }
        }
    }
    if (why) {
        fprintf(stderr, "[amp-aim] PS3_AMP_AIM_CLIPS=%s %s: no clips (the aim pose as without them)\n", fn, why);
        free(d);
        return 0;
    }
    fprintf(stderr, "[amp-aim] clips read from %s: %u clips, %u sets\n", fn, s_clips.nclips, s_clips.nsets);
    return 1;                                   /* (the file's bytes stay: the tracks are read where they lie) */
}
const amp_clips* amp_aim_clips(void)
{
    if (!s_clips_state) {
        lock();
        if (!s_clips_state) __atomic_store_n(&s_clips_state, clips_load() ? 1 : -1, __ATOMIC_RELEASE);
        unlock();
    }
    return __atomic_load_n(&s_clips_state, __ATOMIC_ACQUIRE) > 0 ? &s_clips : NULL;
}

void amp_aim_count(int on, int bad)
{
    static unsigned n, n_on, n_bad;
    lock();
    n++; n_on += on != 0; n_bad += bad != 0;
    const int say = n % 600 == 0 || (bad && n_bad == 1);
    const unsigned a = n, b = n_on, c = n_bad;
    unlock();
    if (say) fprintf(stderr, "[amp-aim] nancheck: %u of Cole's jobs while aiming or blending out, %u with the aim pose, %u with a value not finite%s\n", a, b, c, c ? " (!)" : "");
}
