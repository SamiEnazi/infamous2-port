/* pc_guns.c -- Cole's guns: what is published (pc_guns.h), the weapon files, the trigger. No game in here (pc_guns_game.c).
 *
 *   PS3_PC_GUNS=0          off (F2 > Mods > Cole's guns). On, nothing of it runs in the pose, the pad or the picture until a gun is picked (pc_guns_awake)
 *   PS3_PC_GUNS_DIR=<dir>  the weapon files (else the folder "guns" beside the program, else the shipped assets/guns beside it or up to four folders above; without files the built-in numbers)
 *   PS3_PC_GUNS_START=w,b  the gun and the bullet he starts with (tests)
 *
 * The files are looked at every half second by a thread of their own; the game's thread only takes over a finished copy. */
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif
#include <sys/stat.h>

unsigned long long ps3_ms_now(void);

static int s_on = -1;
static volatile int s_awake;
int pc_guns_awake(void) { return __atomic_load_n(&s_awake, __ATOMIC_RELAXED); }
static volatile int s_weapon, s_bullet;
static void start(void);
int pc_guns_on(void)
{
    if (__builtin_expect(s_on < 0, 0)) {
        const char* e = getenv("PS3_PC_GUNS");
        const char* b = getenv("PS3_PC_GUNS_START");
        int w = 0, k = 0;
        if (b && sscanf(b, "%d,%d", &w, &k) >= 1) pc_guns_choose(w, k);
        const int on = !(e && e[0] == '0' && !e[1]);
        __atomic_store_n(&s_on, on, __ATOMIC_RELEASE);
        fprintf(stderr, "[guns] %s\n", on ? "on" : "off (PS3_PC_GUNS=0)");
    }
    return s_on;
}

/* ---- whole copies, no lock for the readers ---------------------------------------------------------------------------------------- */
static struct { volatile uint32_t seq; pc_guns_state s; int n; pc_shot shot[PC_SHOTS_MAX]; } s_pub[2];
static volatile uint32_t s_newest;                       /* 1 + which; 0 = nothing yet */
static void fresh(int gun);
void pc_guns_publish(const pc_guns_state* s, const pc_shot* shots, int n)
{
    const uint32_t k = s_newest == 1u ? 1u : 0u;         /* the one nobody is sent to */
    __atomic_store_n(&s_pub[k].seq, s_pub[k].seq + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    s_pub[k].s = *s;
    s_pub[k].n = n = n < 0 ? 0 : n < PC_SHOTS_MAX ? n : PC_SHOTS_MAX;
    memcpy(s_pub[k].shot, shots, sizeof *shots * (size_t)n);
    __atomic_store_n(&s_pub[k].seq, s_pub[k].seq + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_newest, k + 1u, __ATOMIC_RELEASE);
    fresh(s->weapon != PC_GUN_AMP);
}
/* ---- is it still so? ----------------------------------------------------------------------------------------------------------------
 * In some films Cole's own update does not run, and the last state would stay for as long as they last: a gun in his hand, the tick, the
 * dimmed glow. So a state that is 0.25 s old is no gun for everybody who reads it, until the next one comes. Not while the game's clock
 * stands (a pause: the picture stands still with it), and not in a hitch: there the camera does not move on either. Said of one
 * publication by its number, so nobody who was slow can say it of a newer one. */
static volatile uint32_t s_pub_no, s_old_no, s_beats;
static volatile int s_pub_gun;                           /* the newest one has a gun: with the AMP nothing comes, and nothing can be old */
static volatile unsigned long long s_fresh_at, s_beat_at;
static int (*volatile s_stands)(void);
void pc_guns_clock(int (*stands)(void)) { __atomic_store_n(&s_stands, stands, __ATOMIC_RELEASE); }
void pc_guns_beat(void)                                  /* the game's camera has moved on (more than one camera in a frame count as one) */
{
    const unsigned long long now = ps3_ms_now();
    if (now - __atomic_load_n(&s_beat_at, __ATOMIC_RELAXED) < 5ull) return;
    __atomic_store_n(&s_beat_at, now, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_beats, 1u, __ATOMIC_RELAXED);
}
static void fresh(int gun)
{
    __atomic_store_n(&s_pub_gun, gun, __ATOMIC_RELAXED);
    __atomic_store_n(&s_fresh_at, ps3_ms_now(), __ATOMIC_RELAXED);
    __atomic_store_n(&s_beats, 0u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_pub_no, 1u, __ATOMIC_RELEASE);
}
void pc_guns_forget(void) { __atomic_store_n(&s_old_no, __atomic_load_n(&s_pub_no, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE); }      /* the world it was in is gone */
int pc_guns_old(void)
{
    const uint32_t no = __atomic_load_n(&s_pub_no, __ATOMIC_ACQUIRE);
    if (!no || !__atomic_load_n(&s_pub_gun, __ATOMIC_RELAXED)) return 0;
    if (__atomic_load_n(&s_old_no, __ATOMIC_ACQUIRE) == no) return 1;
    const unsigned long long now = ps3_ms_now();
    int (*const stands)(void) = __atomic_load_n(&s_stands, __ATOMIC_ACQUIRE);
    if (stands && stands()) { __atomic_store_n(&s_fresh_at, now, __ATOMIC_RELAXED); __atomic_store_n(&s_beats, 0u, __ATOMIC_RELAXED); return 0; }
    const long long age = (long long)(now - __atomic_load_n(&s_fresh_at, __ATOMIC_RELAXED));       /* (below 0: somebody was quicker) */
    if (age <= 250 || (age <= 1000 && __atomic_load_n(&s_beats, __ATOMIC_RELAXED) < 3u)) return 0;
    if (__atomic_exchange_n(&s_old_no, no, __ATOMIC_ACQ_REL) != no) {
        static volatile uint32_t said;
        if (__atomic_add_fetch(&said, 1u, __ATOMIC_RELAXED) <= 40u) fprintf(stderr, "[guns] Cole's update has not come for %lld ms: no gun for anybody until it does\n", age);
    }
    return 1;
}
static int take(pc_guns_state* s, pc_shot* shots, int max, int* n)
{
    for (int tries = 0; tries < 64; tries++) {
        const uint32_t k = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
        if (!k) return 0;
        const uint32_t q = __atomic_load_n(&s_pub[k - 1u].seq, __ATOMIC_ACQUIRE);
        if (q & 1u) continue;
        if (s) *s = s_pub[k - 1u].s;
        if (shots) {
            int m = s_pub[k - 1u].n; m = m < 0 ? 0 : m < max ? m : max; m = m < PC_SHOTS_MAX ? m : PC_SHOTS_MAX;
            memcpy(shots, s_pub[k - 1u].shot, sizeof *shots * (size_t)m); *n = m;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_pub[k - 1u].seq, __ATOMIC_RELAXED) == q) return 1;
    }
    return 0;
}
int pc_guns_read(pc_guns_state* out)
{
    const int old = pc_guns_old();
    if (!take(out, 0, 0, 0)) { memset(out, 0, sizeof *out); return 0; }
    if (old) { out->weapon = PC_GUN_AMP; out->out = out->aiming = 0; out->away = PC_AWAY_CUTSCENE; out->charge = 0; out->scoped = 0; out->zoom = 1.0f; }
    return 1;
}
int pc_guns_shots_read(pc_shot* out, int max, uint32_t* frame)
{
    pc_guns_state s; int n = 0;
    const int old = pc_guns_old();
    if (max <= 0 || !take(&s, out, max, &n)) { s.frame = 0; n = 0; }
    if (old) n = 0;
    if (frame) *frame = s.frame;
    return n;
}

static struct { volatile uint32_t seq; float pos[3], dir[3]; uint32_t frame; } s_muzzle;
static volatile uint32_t s_led;                          /* 1 + the last frame in which first person said it */
static void muzzle_is(const float pos[3], const float dir[3], uint32_t frame)
{
    if (!pos || !dir || !pcg_fine(pos) || !pcg_fine(dir) || pcg_len(dir) < 1.0e-3f) return;
    uint32_t q = __atomic_load_n(&s_muzzle.seq, __ATOMIC_RELAXED);
    if ((q & 1u) || !__atomic_compare_exchange_n(&s_muzzle.seq, &q, q + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;   /* another job writes it */
    memcpy(s_muzzle.pos, pos, 12); memcpy(s_muzzle.dir, dir, 12); s_muzzle.frame = frame;
    __atomic_store_n(&s_muzzle.seq, q + 2u, __ATOMIC_RELEASE);
}
void pc_guns_set_muzzle(const float pos[3], const float dir[3], uint32_t frame)
{
    const uint32_t led = __atomic_load_n(&s_led, __ATOMIC_ACQUIRE);
    if (led && frame - (led - 1u) + 1u < 5u) return;
    muzzle_is(pos, dir, frame);
}
void pc_guns_lead_muzzle(const float pos[3], const float dir[3], uint32_t frame) { __atomic_store_n(&s_led, frame + 1u, __ATOMIC_RELEASE); muzzle_is(pos, dir, frame); }
int pc_guns_muzzle(float pos[3], float dir[3], uint32_t* frame)
{
    for (int tries = 0; tries < 16; tries++) {
        const uint32_t q = __atomic_load_n(&s_muzzle.seq, __ATOMIC_ACQUIRE);
        if (!q) return 0;
        if (q & 1u) continue;
        memcpy(pos, s_muzzle.pos, 12); memcpy(dir, s_muzzle.dir, 12); *frame = s_muzzle.frame;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_muzzle.seq, __ATOMIC_RELAXED) == q) return 1;
    }
    return 0;
}

/* ---- choosing --------------------------------------------------------------------------------------------------------------------- */
void pc_guns_choose(int weapon, int bullet)
{
    if (weapon > PC_GUN_AMP && weapon < PC_GUN_COUNT) __atomic_store_n(&s_awake, 1, __ATOMIC_RELEASE);     /* (before the gun is there) */
    if (weapon >= 0 && weapon < PC_GUN_COUNT) __atomic_store_n(&s_weapon, weapon, __ATOMIC_RELAXED);
    if (bullet >= 0 && bullet < PC_BULLET_COUNT) __atomic_store_n(&s_bullet, bullet, __ATOMIC_RELAXED);
}
void pc_guns_chosen(int* weapon, int* bullet) { *weapon = __atomic_load_n(&s_weapon, __ATOMIC_RELAXED); *bullet = __atomic_load_n(&s_bullet, __ATOMIC_RELAXED); }

/* ---- the trigger: read where the title reads its pad ------------------------------------------------------------------------------- */
static struct { volatile unsigned long long until; volatile int air, soon, held, pulls; uint16_t was; int ours, early; } s_pad;
static volatile uint32_t s_press;
void pc_guns_live(int out, int in_air)                   /* out: 0 away, 1 out, 2 away for a moment. (Real time: in a menu no frame comes and it runs out by itself) */
{
    s_pad.air = in_air; s_pad.soon = out == 2;
    __atomic_store_n(&s_pad.until, out ? ps3_ms_now() + 250ull : 0ull, __ATOMIC_RELEASE);
}
int pc_guns_trigger(int* pulls) { *pulls = __atomic_exchange_n(&s_pad.pulls, 0, __ATOMIC_ACQ_REL); return s_pad.held; }
static volatile unsigned long long s_press_until;         /* (in a menu no frame comes: a test's press lets go by itself) */
/* ... or stays down until the next call (0 lets go): for a test that holds the aim button. Whoever holds must let go */
void pc_guns_test_hold(uint16_t buttons) { __atomic_store_n(&s_press_until, buttons ? ~0ull : 0ull, __ATOMIC_RELAXED); __atomic_store_n(&s_press, buttons, __ATOMIC_RELAXED); }
void pc_guns_test_press(uint16_t buttons) { __atomic_store_n(&s_press_until, ps3_ms_now() + 300ull, __ATOMIC_RELAXED); __atomic_store_n(&s_press, buttons, __ATOMIC_RELAXED); }
/* While a gun is out, R1 pulled with L1 held is the gun's and the title never sees it: so its bolt does not start. R1 that was down
 * before L1 stays the title's in the air (he glides with it); on the ground it is the gun's from then on. Away for a moment is the same: the
 * pull waits for the gun. Does it stay away after all (he hangs on a ledge), an R1 that is still down goes to the title, late */
uint16_t pc_guns_pad(uint16_t b, uint16_t* add)
{
    *add = 0;
    if (!pc_guns_on()) return 0;
    *add = ps3_ms_now() < __atomic_load_n(&s_press_until, __ATOMIC_RELAXED) ? (uint16_t)__atomic_load_n(&s_press, __ATOMIC_RELAXED) : 0;
    b |= *add;
    const int live = ps3_ms_now() < __atomic_load_n(&s_pad.until, __ATOMIC_ACQUIRE);
    const int l1 = (b & PC_GUNS_L1) != 0, r1 = (b & PC_GUNS_R1) != 0, was_l1 = (s_pad.was & PC_GUNS_L1) != 0, was_r1 = (s_pad.was & PC_GUNS_R1) != 0;
    if (!r1) s_pad.ours = 0;
    else if (s_pad.ours && s_pad.early && !live) s_pad.ours = 0;
    else if (live && l1 && !s_pad.ours && (!was_r1 || (!was_l1 && !s_pad.air))) { s_pad.ours = 1; s_pad.early = 1; __atomic_fetch_add(&s_pad.pulls, 1, __ATOMIC_ACQ_REL); }
    if (live && !s_pad.soon) s_pad.early = 0;
    s_pad.was = b;
    s_pad.held = s_pad.ours && l1;
    return s_pad.ours ? PC_GUNS_R1 : 0;
}

/* ---- the files -------------------------------------------------------------------------------------------------------------------- */
static pcg_rules s_read[2];
static volatile uint32_t s_read_n;                       /* how many times they were read; the newest is in s_read[s_read_n & 1] */
static volatile uint32_t s_taken;                        /* the one the game's thread has: not written over */
static pcg_rules s_rules;
static char s_dir[700];
#define FILES (PC_GUN_COUNT - 1 + PC_BULLET_COUNT)
static const char* file_name(int i) { return i < PC_GUN_COUNT - 1 ? kPcgWeaponName[i + 1] : kPcgBulletName[i - (PC_GUN_COUNT - 1)]; }
static char s_base[600];                                 /* the program's folder with its slash; empty: s_dir is given */
static int holds(const char* dir) { char p[800]; struct stat st; snprintf(p, sizeof p, "%s/short_fuse.txt", dir); return !stat(p, &st); }
static void find_dir(void)                               /* the reader's thread */
{
    char d[700], up[16] = "";
    snprintf(s_dir, sizeof s_dir, "%sguns", s_base);     /* a player's own */
    for (int i = 0; i < 5 && !holds(s_dir); i++) {
        snprintf(d, sizeof d, "%s%sassets/guns", s_base, up);
        if (holds(d)) { snprintf(s_dir, sizeof s_dir, "%s", d); break; }
        strcat(up, "../");
    }
}
static void look(void)
{
    if (s_base[0]) { find_dir(); }
    static long long when[FILES]; static long size[FILES]; static int changed = 1;       /* (stays until they were read) */
    for (int i = 0; i < FILES; i++) {
        char p[800]; struct stat st;
        snprintf(p, sizeof p, "%s/%s.txt", s_dir, file_name(i));
        long long t = 0; long z = -1;
        if (!stat(p, &st)) { t = (long long)st.st_mtime; z = (long)st.st_size; }
        if (t != when[i] || z != size[i]) { when[i] = t; size[i] = z; changed = 1; }
    }
    if (!changed || __atomic_load_n(&s_taken, __ATOMIC_ACQUIRE) != s_read_n) return;       /* (the last one is not fetched yet: later) */
    changed = 0;
    pcg_rules r; pcg_defaults(&r);
    int files = 0;
    for (int i = 0; i < FILES; i++) {
        char p[800], text[8192], err[160];
        snprintf(p, sizeof p, "%s/%s.txt", s_dir, file_name(i));
        FILE* f = fopen(p, "rb");
        if (!f) continue;
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        files++;
        if (i < PC_GUN_COUNT - 1) pcg_parse(kPcgWeapon, &r.w[i + 1].rate, text, err, sizeof err);
        else pcg_parse(kPcgBullet, &r.b[i - (PC_GUN_COUNT - 1)].damage, text, err, sizeof err);
        if (err[0]) fprintf(stderr, "[guns] %s: %s\n", p, err);
    }
    s_read[(s_read_n + 1u) & 1u] = r;
    __atomic_store_n(&s_read_n, s_read_n + 1u, __ATOMIC_RELEASE);
    fprintf(stderr, "[guns] %d weapon files read from %s\n", files, s_dir);
}
#ifdef _WIN32
static DWORD WINAPI reader(LPVOID u) { (void)u; for (;;) { look(); Sleep(500); } }
#else
static void* reader(void* u) { (void)u; for (;;) { look(); usleep(500000); } }
#endif
static void start(void)
{
    const char* e = getenv("PS3_PC_GUNS_DIR");
    if (e && *e) snprintf(s_dir, sizeof s_dir, "%s", e);
    else {
        snprintf(s_base, sizeof s_base, "./");
#ifdef _WIN32
        char x[600]; const DWORD k = GetModuleFileNameA(NULL, x, sizeof x);
        char* c = k && k < sizeof x ? strrchr(x, '\\') : 0;
        if (c) { c[1] = 0; snprintf(s_base, sizeof s_base, "%s", x); }
#else
        char x[600]; const ssize_t k = readlink("/proc/self/exe", x, sizeof x - 1);
        if (k > 0) { x[k] = 0; char* c = strrchr(x, '/'); if (c) { c[1] = 0; snprintf(s_base, sizeof s_base, "%s", x); } }
#endif
    }
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 0, reader, NULL, 0, NULL); if (h) CloseHandle(h);
#else
    pthread_t t; if (!pthread_create(&t, NULL, reader, NULL)) pthread_detach(t);
#endif
}
const pcg_rules* pc_guns_rules(void)
{
    static int started; static uint32_t have;
    if (!started) { started = 1; pcg_defaults(&s_rules); start(); }
    const uint32_t n = __atomic_load_n(&s_read_n, __ATOMIC_ACQUIRE);
    if (n != have) { s_rules = s_read[n & 1u]; have = n; __atomic_store_n(&s_taken, n, __ATOMIC_RELEASE); }
    return &s_rules;
}
