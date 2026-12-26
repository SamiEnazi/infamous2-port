/* pc_guns_test.c -- the guns play by themselves, for test runs on a COPY of a save (never for a player): goes to people he fights, turns the
 * aim camera to them, pulls the trigger through the same pad path as a player's, one bullet after the other, standing and riding.
 *
 *   PS3_PC_GUNS_TEST=<steps>   any of: b (the game's own bolt, weapon 0), z p t (Zap, Pinball, Tripwire standing), g (find a rail or a
 *                              wire he can ride; after it Z P T = the same riding), j (Zap in the air), m (melee with
 *                              the gun chosen), k (Zap in the thickest crowd, at anybody), e (Zap until the meter is empty), c (climbs, and
 *                              pulls the trigger there), w (after g: Zap standing on a wire), d (Zap with 1 health until he dies, then until he is back), x (weapon 0 and hands off), i (stands on a wire with the gun, hands off),
 *                              v (knocks people of the street down with his bolt and helps them up, ties them or drains them: what the game offers)
 *                              2 3 4 = M16Hz (held until it is loaded), ColeRay, Bolt Action standing; after g: 6 7 8 = the same riding
 *                              where he stands (see PS3_PC_GUNS_RING): q quick taps (L1 and R1 together, or R1 up to 0.3 s after it), a one shot
 *                              after the other all around, the camera at rest, u turning fast, n running, y looks for near edges and shoots
 *                              there; h: the trigger held until the energy is gone, and longer
 *                              e.g. "bzptgZPT". Each lasts PS3_PC_GUNS_TEST_S seconds (12), from 3 s after play begins
 *   PS3_PC_GUNS_TEST_FULL=1    every step lasts its whole time (else a step ends when two are down)
 *   PS3_PC_GUNS_TEST_BRING=1   on the wires: where no fighter is in sight of one, the nearest fighter is put beside it
 *   PS3_PC_GUNS_TEST_AB=1      the first half of a step shoots as before the camera counted, to compare
 *   PS3_PC_GUNS_TEST_ALL=1     the people of the street are targets too, where nobody is there to fight */
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ps3_title_view.h"
#include "pc_player.h"
#include <ctype.h>

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
unsigned long long ps3_ms_now(void);
int pc_guns_people(const float from[3], int all, pcg_foe* out, int cap);
uint32_t pc_guns_test_place(const float p[3], float yaw);
void pc_guns_test_fill(int health, float energy);
int pc_guns_test_sees(const float at[3], uint32_t who);
uint32_t pc_guns_test_down(void);
int pc_guns_test_clear(const float a[3], const float b[3], uint32_t who);
int pc_guns_test_state(void);
uint32_t pc_guns_test_offer(void);
uint32_t pc_guns_test_put(uint32_t who, const float p[3], float yaw);
int pc_guns_test_ground(const float p[3], float* z);

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static int ok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u && !(ea & 3u) && (ea < 0x00BA4000u || g_ppu_st_pmap[ea >> 12] != 0u); }
static uint32_t R32(uint32_t ea) { return ok(ea) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }

static const char* s_steps; static int s_at = -1, s_all, s_left;
static double s_t0, s_t, s_each = 12;
static float s_target[3]; static int s_have; static uint32_t s_key;
static double s_went = -100;
static float s_turn_yaw, s_turn_pitch; static int s_turn;

/* Rails and wires: a part of an object's shape can be a line he holds on to or rides (read off 0x2559BC, the game's point on such a line):
 * a list of holders from [[0x9D3AEC] - 0x7FB8], the next at +0x38; holder +0 its object, +4 {parts, how many}
 * (0x28 bytes each) or, if there is one, +8 {pointers to parts, how many}; a part: +4 its data, +8 (s16) its node, +0xE its kind, 1 = a line; the data:
 * a matrix (4 rows), +0x40 {uses, how many}, 0x28 bytes each, the first word = what it is good for; +0x64 {points, how many}. The
 * node's matrix: object +0xF8 -> 64 bytes each, from the second on */
enum { LISTS = 0x00A94E80 + 0xA06C, NEXT = 0x38 };
int wc_class(uint32_t vtable);
typedef struct { float at[3], along[3], len, sort; uint32_t uses, object; int cls; } rail;
static rail s_edge[200]; static int s_edges, s_full, s_bring;       /* edges he only climbs */
static rail s_rail[600]; static int s_rails, s_try = -1, s_good = -1; static double s_try_t;
static void through(uint32_t m, const float v[3], float o[3])
{
    float r[3]; for (uint32_t k = 0; k < 3; k++) r[k] = v[0] * RF(m + 4u * k) + v[1] * RF(m + 16u + 4u * k) + v[2] * RF(m + 32u + 4u * k) + RF(m + 48u + 4u * k);
    memcpy(o, r, 12);
}
static void find_rails(const float from[3])
{
    int objects = 0, shapes = 0, parts = 0, kinds[4] = { 0 }, said = 0;
    s_rails = 0; s_edges = 0;
    for (uint32_t b = R32(R32(R32(0x009D3AECu) - 0x7FB8u)); ok(b) && shapes < 20000; b = R32(b + 0x38u)) {
        {
            shapes++;
            const uint32_t o = R32(b), alt = R32(b + 8u), own = R32(b + 4u), nodes = R32(o + 0xF8u), from_ = alt ? alt : own, list = R32(from_), cls = (uint32_t)(wc_class(R32(o)) + 1) - 1u;
            if (!ok(o) || !ok(from_) || !ok(list)) continue;
            objects++;
            uint32_t count = R32(from_ + 4u);
            if (shapes < 4) fprintf(stderr, "[guns-test] holder %08X: object %08X class %d, parts %08X x %u (%s)\n", b, o, (int)cls, list, count, alt ? "by pointer" : "its own");
            if (count > 5000u) count = 5000u;
            for (uint32_t i = 0; i < count; i++) {
                const uint32_t e = alt ? R32(list + 4u * i) : list + 0x28u * i; if (!ok(e)) break;
                const int kind = vm_base[e + 0xEu]; parts++;
                kinds[kind < 3 ? kind : 3]++;
                if (kind != 1) continue;
                const uint32_t d = R32(e + 4u), pts = R32(d + 0x64u), np = R32(d + 0x68u), node = nodes + 64u * (uint32_t)((int16_t)(R32(e + 8u) >> 16) + 1);
                if (said < 6) { said++; fprintf(stderr, "[guns-test] a line: class %d, uses %X (%u), %u points at %X, node %d\n", (int)cls, R32(R32(d + 0x40u)), R32(d + 0x44u), np, pts, (int16_t)(R32(e + 8u) >> 16)); }
                if (!ok(pts) || np < 2u || np > 500u || !ok(node)) continue;
                rail r; memset(&r, 0, sizeof r);
                for (uint32_t k = 0; k + 1u < np; k++) {
                    const float u[3] = { RF(pts + 16u * k), RF(pts + 16u * k + 4u), RF(pts + 16u * k + 8u) }, v[3] = { RF(pts + 16u * k + 16u), RF(pts + 16u * k + 20u), RF(pts + 16u * k + 24u) };
                    float a[3], b[3], w[3]; through(d, u, a); through(node, a, a); through(d, v, b); through(node, b, b); pcg_sub(w, b, a);
                    if (!pcg_fine(a) || !pcg_fine(b)) break;
                    if (k == 0u) { memcpy(r.at, a, 12); const float X[3] = { 1, 0, 0 }; memcpy(r.along, w, 12); pcg_unit(r.along, X); }
                    if (k == (np - 1u) / 4u) pcg_lerp(r.at, a, b, 0.5f);
                    r.len += pcg_len(w);
                }
                if (r.len < 900.0f || fabsf(r.along[2]) > 0.4f || pcg_apart(r.at, from) > 30000.0f || s_rails >= 600) continue;
                r.uses = R32(R32(d + 0x40u)); r.object = o; r.cls = (int)cls;
                if ((r.uses & 0x50u) != 0x50u) { if (s_edges < 200) s_edge[s_edges++] = r; continue; }        /* (0x50: a rail or a wire; the others are edges he only climbs) */
                s_rail[s_rails++] = r;
            }
        }
    }
    for (int i = 0; i < s_rails; i++) for (int k = i + 1; k < s_rails; k++) if (s_rail[k].len > s_rail[i].len) { const rail t = s_rail[i]; s_rail[i] = s_rail[k]; s_rail[k] = t; }      /* the longest first */
    fprintf(stderr, "[guns-test] %d objects, %d shapes, %d parts (kinds %d %d %d %d), %d long lines\n", objects, shapes, parts, kinds[0], kinds[1], kinds[2], kinds[3], s_rails);
    for (int i = 0; i < s_rails && i < 10; i++) fprintf(stderr, "[guns-test] line %d: class %d, uses %X, %.0f m at %.0f %.0f %.0f\n", i, s_rail[i].cls, s_rail[i].uses, (double)s_rail[i].len / 100, (double)s_rail[i].at[0], (double)s_rail[i].at[1], (double)s_rail[i].at[2]);
}
/* the nearest one to fight, wherever: Cole is put 9 m from him */
static int go_to_enemy(const float at[3])
{
    float best = 1e9f, to[3] = { 0, 0, 0 }; int n = 0;
    for (uint32_t o = R32(0x00A94E80u + 0xA06Cu + 8u * 9u); ok(o) && n < 4000; o = R32(o + NEXT), n++) {
        float p[3]; for (uint32_t k = 0; k < 3; k++) p[k] = RF(o + 0xE0u + 4u * k);
        pcg_foe f[1];
        if (!pcg_fine(p) || !pc_guns_people(p, 0, f, 1)) continue;        /* (one to fight is at that place) */
        const float d = pcg_apart(p, at);
        if (d < best) { best = d; memcpy(to, f[0].at, 12); }
    }
    fprintf(stderr, "[guns-test] the nearest one to fight is %.0f m away\n", (double)best / 100);
    if (best > 1e8f) return 0;
    if (best < 1e8f) {      /* (nobody is in sight: another side of him each time) */
        static int side; const float a = 0.8f * (float)side++; to[0] += 900 - 900 * cosf(a); to[1] += 900 * sinf(a); const float p[3] = { to[0] - 900, to[1], to[2] - 60 }; pc_guns_test_place(p, 0); }
    return 1;
}
/* the place with the most people around it */
static void go_to_crowd(const float at[3])
{
    static float e[400][3]; int m = 0, n = 0, best = -1, most = -1;
    for (uint32_t o = R32(LISTS + 8u * 9u); ok(o) && n < 4000 && m < 400; o = R32(o + NEXT), n++) { for (uint32_t k = 0; k < 3; k++) e[m][k] = RF(o + 0xE0u + 4u * k); if (pcg_fine(e[m]) && pcg_apart(e[m], at) < 40000.0f) m++; }
    for (int i = 0; i < m; i++) { int c = 0; for (int k = 0; k < m; k++) c += pcg_apart(e[i], e[k]) < 1500.0f; if (c > most) { most = c; best = i; } }
    fprintf(stderr, "[guns-test] %d people, the thickest crowd has %d within 15 m\n", m, most);
    if (best >= 0) { const float p[3] = { e[best][0] + 250, e[best][1], e[best][2] + 40 }; pc_guns_test_place(p, 3.14f); }
}
static int near_first(const void* a, const void* b) { const float x = ((const rail*)a)->sort, y = ((const rail*)b)->sort; return x < y ? -1 : x > y; }
/* the lines that are nearest to somebody he fights, those first from where one can be seen */
static void sort_rails(void)
{
    float e[64][3]; uint32_t key[64]; int m = 0, n = 0, rays = 0, see = 0;
    for (uint32_t o = R32(LISTS + 8u * 9u); ok(o) && n < 4000 && m < 64; o = R32(o + NEXT), n++) {
        float p[3]; for (uint32_t k = 0; k < 3; k++) p[k] = RF(o + 0xE0u + 4u * k);
        pcg_foe f[1]; if (pcg_fine(p) && pc_guns_people(p, 0, f, 1)) { key[m] = f[0].key; memcpy(e[m++], f[0].at, 12); }
    }
    for (int i = 0; i < s_rails; i++) { s_rail[i].sort = 1e9f; for (int k = 0; k < m; k++) { const float d = pcg_apart(s_rail[i].at, e[k]); float up[3] = { s_rail[i].at[0], s_rail[i].at[1], s_rail[i].at[2] + 160.0f }; const int sees = d < 4500.0f && rays < 3000 && (rays++, pc_guns_test_clear(up, e[k], key[k])); if (sees) see++; const float q = sees ? d : d + 100000.0f; if (q < s_rail[i].sort) s_rail[i].sort = q; } if (!m) s_rail[i].sort = -s_rail[i].len; }
    qsort(s_rail, (size_t)s_rails, sizeof *s_rail, near_first);
    if (s_rails) fprintf(stderr, "[guns-test] %d to fight; the best line is %.0f m from one (over 1000: not in sight), %d pairs in sight\n", m, (double)s_rail[0].sort / 100, see);
}
/* the nearest fighter, put 9 m ahead and 9 m beside the line's start, on the ground there, in sight of it */
static void bring(const rail* r)
{
    uint32_t who = 0; float best = 1e9f; int n = 0;
    for (uint32_t o = R32(LISTS + 8u * 9u); ok(o) && n < 4000; o = R32(o + NEXT), n++) {
        float p[3]; for (uint32_t k = 0; k < 3; k++) p[k] = RF(o + 0xE0u + 4u * k);
        pcg_foe f[1]; if (!pcg_fine(p) || !pc_guns_people(p, 0, f, 1)) continue;
        const float d = pcg_apart(p, r->at); if (d < best) { best = d; who = f[0].key; }
    }
    const float X[3] = { 1, 0, 0 }, up[3] = { r->at[0], r->at[1], r->at[2] + 160.0f };
    for (int side = -1; who && side <= 1; side += 2) {
        float u[3] = { -r->along[1] * (float)side, r->along[0] * (float)side, 0 }, p[3], z; pcg_unit(u, X);
        pcg_mad(p, r->at, u, 900.0f); pcg_mad(p, p, r->along, 900.0f); p[2] = r->at[2] + 120.0f;
        if (!pc_guns_test_ground(p, &z)) continue;
        const float body[3] = { p[0], p[1], z + 95.0f }; if (!pc_guns_test_clear(up, body, who)) continue;
        p[2] = z + 5.0f; pc_guns_test_put(who, p, atan2f(-u[1], -u[0])); s_key = who;
        fprintf(stderr, "[guns-test] a fighter was put beside the line, from %.0f m away, %.0f m below it\n", (double)best / 100, (double)(r->at[2] - z) / 100);
        return;
    }
}
/* (pc_player.c) the nearest fighter not fetched yet, from anywhere, onto the ground at x y (below z), looking at him */
int pc_guns_test_fetch(float x, float y, float z, const float him[3])
{
    static uint32_t had[16]; static int hads; uint32_t who = 0; float best = 1e9f, g; int n = 0; const float p0[3] = { x, y, z };
    if (!pc_guns_test_ground(p0, &g)) return 0;
    for (uint32_t o = R32(LISTS + 8u * 9u); ok(o) && n < 4000; o = R32(o + NEXT), n++) {
        float p[3]; for (uint32_t k = 0; k < 3; k++) p[k] = RF(o + 0xE0u + 4u * k);
        pcg_foe f[1]; if (!pcg_fine(p) || !pc_guns_people(p, 0, f, 1)) continue;
        int old = 0; for (int i = 0; i < hads; i++) old |= had[i] == f[0].key; if (old) continue;
        const float d = pcg_apart(p, him); if (d < best) { best = d; who = f[0].key; }
    }
    if (!who) return 0;
    const float to[3] = { x, y, g + 5.0f }; pc_guns_test_put(who, to, atan2f(him[1] - y, him[0] - x)); if (hads < 16) had[hads++] = who;
    fprintf(stderr, "[player] a fighter from %.0f m away now at %.0f %.0f %.0f\n", (double)best / 100, (double)x, (double)y, (double)g); return 1;
}
/* on its top, looking across it: he stands there and does not ride */
static void stand(int i) { float p[3]; memcpy(p, s_rail[i].at, 12); p[2] += 120.0f; pc_guns_test_place(p, atan2f(s_rail[i].along[0], -s_rail[i].along[1])); }
static void ride(int i) { float p[3]; pcg_mad(p, s_rail[i].at, s_rail[i].along, 0); p[2] += 150.0f; pc_guns_test_place(p, atan2f(s_rail[i].along[1], s_rail[i].along[0])); }

/* One of the street knocked down, he beside them: the game picks who can be helped (the skill's +0xC2C, its own 0x175420); then what the picture says: lock on (R1, or L1), held, and one of the four buttons */
static int help(uint32_t c, const float at[3], uint16_t* press)
{
    static uint32_t who, had; static double put = -100, since = -100; static float full; static int state_, k_;
    const int state = pc_guns_test_state(); const uint32_t chosen = pc_guns_test_offer(); (void)c;
    if (state != state_) { if ((state >= 21 && state <= 24) || (state_ >= 21 && state_ <= 24)) fprintf(stderr, "[guns-test] help: state %d > %d\n", state_, state); state_ = state; }
    if (chosen != had) { had = chosen; since = s_t; fprintf(stderr, "[guns-test] help: the game offers %08X, %.0f cm away\n", chosen, chosen ? (double)pcg_apart((const float[3]){ RF(chosen + 0xE0u), RF(chosen + 0xE4u), RF(chosen + 0xE8u) }, at) : 0.0); }
    *press = 0;
    if (state >= 21 && state <= 24) return 1;
    if (chosen) { const double p = s_t - since; if (p > 0.5) { static const uint16_t kKey[3] = { 0x1000, 0x8000, 0x2000 }; const int n = (int)((p - 0.5) / 2.6); const double q = fmod(p - 0.5, 2.6); if (q < 2.3) *press = (uint16_t)(((k_ + n) & 1 ? 0x400u : 0x800u) | (q > 0.6 && q < 1.9 ? kKey[((k_ + n) >> 1) % 3] : 0u)); } if (p > 8.2) { since = s_t; k_ += 3; } return 1; }
    if (s_t - put < 2.5) return 1;
    /* one he has brought down lies where the blow threw them: there, a moment later, and six seconds for the game to offer them */
    static uint32_t last, seen; static double fell = -1;
    if (s_have && ok(s_key) && s_key != seen) last = s_key;
    if (last && ok(last) && !(RF(last + 0x7F0u) > 0.0f)) { if (fell < 0 || s_t < fell) fell = s_t; if (s_t - fell < 1.6) return 1; }
    if (fell >= 0 && s_t - fell >= 1.6 && last) {
        const float to[3] = { RF(last + 0xE0u), RF(last + 0xE4u), RF(last + 0xE8u) }; seen = last; last = 0; fell = -1;
        if (pcg_fine(to) && pcg_apart(to, at) < 6000) {
            float u[3]; pcg_sub(u, at, to); u[2] = 0; const float X[3] = { 1, 0, 0 }; pcg_unit(u, X); float p[3], z; pcg_mad(p, to, u, 95.0f); p[2] += 60.0f; if (pc_guns_test_ground(p, &z)) p[2] = z + 5.0f;
            fprintf(stderr, "[guns-test] help: %08X is down: beside them\n", seen); pc_guns_test_place(p, atan2f(-u[1], -u[0])); put = s_t + 3.5; return 1;
        }
    }
    if (!s_have || !ok(s_key)) return 0;
    const float h = RF(s_key + 0x7F0u); if (s_key != who) { who = s_key; full = h; }
    if (h < 0.7f * full || !(h > 0.0f)) {                /* hit hard enough: he is beside them */
        const float to[3] = { RF(who + 0xE0u), RF(who + 0xE4u), RF(who + 0xE8u) }; if (!pcg_fine(to)) return 0;
        float u[3]; pcg_sub(u, at, to); u[2] = 0; const float X[3] = { 1, 0, 0 }; pcg_unit(u, X); float p[3], z; pcg_mad(p, to, u, 110.0f); p[2] += 60.0f; if (pc_guns_test_ground(p, &z)) p[2] = z + 5.0f;
        fprintf(stderr, "[guns-test] help: %08X has %.0f of %.0f health: beside them\n", who, (double)h, (double)full);
        pc_guns_test_place(p, atan2f(-u[1], -u[0])); put = s_t; who = 0; s_key = 0; s_have = 0; return 1;
    }
    return 0;
}
int pc_guns_test_aim(uint32_t cam, float* yaw, float* pitch)
{
    (void)cam;
    if (!s_steps || !s_turn) return 0;
    *yaw += s_turn_yaw; *pitch += s_turn_pitch;
    s_turn = 0;
    return 1;
}
extern volatile int g_gun_show_stick, g_gun_show_look;   /* pc_gun_test.c, cellPad.c: a test's sticks */
void pc_guns_test_rails(const float from[3])
{
    find_rails(from);
    for (int i = 0; i < s_rails; i++) fprintf(stderr, "[player] rail %d: %.0f %.0f %.0f along %.3f %.3f %.3f, %.0f cm, uses %X class %d\n", i, (double)s_rail[i].at[0], (double)s_rail[i].at[1], (double)s_rail[i].at[2], (double)s_rail[i].along[0], (double)s_rail[i].along[1], (double)s_rail[i].along[2], (double)s_rail[i].len, s_rail[i].uses, s_rail[i].cls);
}
int pc_guns_test_frame(uint32_t c, pc_guns_state* st)
{
    if (__builtin_expect(pc_player_on(), 0)) return pc_player_frame(c);
    static int asked, s_ab;
    if (!asked) { asked = 1; { const char* q = getenv("PS3_PC_GUNS_TEST_AB"); s_ab = q && *q == '1'; } s_steps = getenv("PS3_PC_GUNS_TEST"); if (s_steps && !*s_steps) s_steps = 0; const char* e = getenv("PS3_PC_GUNS_TEST_S"); if (e && atof(e) > 1) s_each = atof(e); e = getenv("PS3_PC_GUNS_TEST_ALL"); s_all = e && *e == '1'; e = getenv("PS3_PC_GUNS_TEST_FULL"); s_full = e && *e == '1'; e = getenv("PS3_PC_GUNS_TEST_BRING"); s_bring = e && *e == '1'; }
    if (!s_steps) return 0;
    const float step = RF(0x00A2C508u);
    if (!(step > 0.0f && step < 0.5f) || vm_base[c + 0x58u] || ps3_title_view_gameplay(ps3_ms_now()) == 0) { pc_guns_test_press(0); return 1; }
    s_t += (double)step;
    float at[3]; for (uint32_t k = 0; k < 3; k++) at[k] = RF(c + 0xE0u + 4u * k);
    if (!pcg_fine(at)) return 1;
    if (s_at < 0) { if (s_t < 3) return 1; s_at = 0; s_t0 = s_t; s_have = 0; s_left = 0; }
    const char w = s_steps[s_at];
    const int other = isdigit((unsigned char)w), rides = isupper((unsigned char)w) || (other && w >= '6'), walks = islower((unsigned char)w) || (other && w < '6');
    if (!w) { pc_guns_test_press(0); g_pc_guns_test_old = 0; return 1; }
    const double t = s_t - s_t0;
    pc_guns_test_fill(w == 'd' ? 1 : 2, w == 'e' ? (t < 0.5 ? 0.04f : -1.0f) : w == 'h' ? -1.0f : 1.0f);
    static int began = -1; static uint32_t down0;
    static double hung = -1;                             /* (a test that hangs on a ledge says nothing about the guns: he lets go after 6 s) */
    { const int state = pc_guns_test_state(); if (w == 'c' || st->grinding || (w == 'i' && st->balancing) || !(state == 13 || state == 14)) hung = -1; else if (hung < 0 || s_t < hung) hung = s_t; }
    if (hung >= 0 && s_t - hung > 10.0) {                /* he did not: down to the street with him, 3 m from the wall */
        const float yaw = st->cole_yaw * 0.0174533f; float p[3] = { at[0] - 300.0f * cosf(yaw), at[1] - 300.0f * sinf(yaw), at[2] }, z;
        if (pc_guns_test_ground(p, &z)) p[2] = z + 5.0f;
        pc_guns_test_place(p, yaw); hung = -1;
        fprintf(stderr, "[guns-test] he hung on a ledge for 10 s: put down\n");
    }
    if (hung >= 0 && s_t - hung > 6.0) { pc_guns_test_press(fmod(s_t - hung, 1.0) < 0.15 ? 0x2000u : 0u); return 1; }
    g_pc_guns_test_old = s_ab && w != 'y' && t < 0.5 * s_each;
    if (began != s_at) {
        g_gun_show_stick = g_gun_show_look = -1;
        began = s_at; down0 = pc_guns_test_down();
        fprintf(stderr, "[guns-test] step '%c' begins at %.0f %.0f %.0f\n", w, (double)at[0], (double)at[1], (double)at[2]);
        const int k = tolower(w);
        if (isdigit((unsigned char)w)) pc_guns_choose(w >= '6' ? w - '4' : w - '0', 0); else
        pc_guns_choose(k == 'b' || k == 'x' || k == 'v' ? 0 : 1, k == 'p' ? 1 : k == 't' ? 2 : 0);
        s_have = 0; s_turn = 0;
        if (w == 'g') { find_rails(at); sort_rails(); s_try = -1; s_good = -1; }
        if ((w == 'c' && !s_edges) || (w == 'i' && !s_rails)) find_rails(at);
        if (w == 'c') fprintf(stderr, "[guns-test] %d edges to climb\n", s_edges);
        if (w == 'k') go_to_crowd(at);
        static int counted;
        pcg_foe f[PCG_FOES]; const int foes = pc_guns_people(at, 0, f, PCG_FOES), all = pc_guns_people(at, 1, f, PCG_FOES);
        if (!counted++) for (int i = 0; i < all && i < 12; i++) fprintf(stderr, "[guns-test] person %08X kind %d faction %X at %.0f %.0f %.0f, %.0f m, health %.0f\n", f[i].key, (int)R32(f[i].key + 0x12B0u), R32(f[i].key + 0x12ACu),
                (double)f[i].at[0], (double)f[i].at[1], (double)f[i].at[2], (double)pcg_apart(f[i].at, at) / 100, (double)RF(f[i].key + 0x7F0u));
        fprintf(stderr, "[guns-test] %d to fight within 200 m, %d people within 80 m\n", foes, all);
        if (!s_at) fprintf(stderr, "[guns-test] his bolt costs %.2f of %.0f\n", (double)RF(c + 0x1F74u + 16u * 5u), (double)RF(c + 0x1F70u));
    }
    uint16_t helps = 0;
    if (w == 'v' && help(c, at, &helps)) {
        pc_guns_test_press(helps);
    } else if (w == 'g') {                               /* one rail after the other until he rides */
        pc_guns_test_press(0);
        if (s_good < 0 && s_try >= 0 && st->grinding) { s_good = s_try; fprintf(stderr, "[guns-test] he rides line %d (class %d, uses %X) at %.0f %.0f %.0f, %.0f cm long\n", s_try, s_rail[s_try].cls, s_rail[s_try].uses, (double)at[0], (double)at[1], (double)at[2], (double)s_rail[s_try].len); s_t0 = s_t - 1000; }
        else if (s_t - s_try_t > 0.9) { if (++s_try >= s_rails) { fprintf(stderr, "[guns-test] nothing to ride found\n"); s_t0 = s_t - 1000; } else { ride(s_try); s_try_t = s_t; } }
    } else if (w == 'm') {                               /* the gun is out; he hits with the staff */
        pc_guns_test_press(fmod(t, 1.5) < 0.1 ? 0x8000u : 0u);
    } else if (w == 'c') {                               /* beside an edge, a little above it, falling: he catches it; then pulls of the trigger, then a jump */
        static double put = -100, held = -1; static int k_, caught;
        const int state = pc_guns_test_state(), hangs = (state == 13 || state == 14) && !st->grinding;
        if (hangs && held < 0) { held = s_t; fprintf(stderr, "[guns-test] he climbs (state %d) at %.0f %.0f %.0f, caught %d\n", state, (double)at[0], (double)at[1], (double)at[2], ++caught); }
        if (!hangs) held = -1;
        if (s_t < put) put = -100;
        if (s_edges && ((!hangs && s_t - put > 1.5) || s_t - put > 7.0)) {
            const rail* r = &s_edge[k_ / 2 % s_edges]; const float side = k_ & 1 ? 1.0f : -1.0f, X[3] = { 1, 0, 0 }; k_++;
            float u[3] = { -r->along[1] * side, r->along[0] * side, 0 }, p[3]; pcg_unit(u, X);
            pcg_mad(p, r->at, u, 60.0f); p[2] += 40.0f; pc_guns_test_place(p, atan2f(-u[1], -u[0])); put = s_t; held = -1;
        }
        pc_guns_test_press((uint16_t)(PC_GUNS_L1 | (hangs && held >= 0 && fmod(s_t - held, 0.4) < 0.06 ? PC_GUNS_R1 : 0u) | (hangs && held >= 0 && s_t - held > 4.5 && s_t - held < 4.7 ? 0x4000u : 0u)));
    } else if (w == 'h') {                               /* the trigger held until the energy is gone, 3 s longer, then three single pulls with none left */
        static double first, last, gap, empty, up; static uint32_t shots0, shots, dry0, dry; static int stage; static float left;
        if (t < 0.3) { pc_guns_test_fill(2, 0.15f); stage = 0; shots0 = shots = st->shot_count; dry0 = dry = st->dry_count; gap = 0; first = last = empty = up = -1; left = 0; }
        if (st->shot_count != shots) { if (first < 0) first = s_t; else if (empty < 0 && s_t - last > gap) gap = s_t - last; last = s_t; shots = st->shot_count; }
        if (st->dry_count != dry) { dry = st->dry_count; if (empty < 0) { empty = s_t; left = st->energy; } }
        uint16_t press = PC_GUNS_L1;
        if (stage == 0 && t > 1.0) { press |= PC_GUNS_R1; if (empty >= 0 && s_t - empty > 3) { stage = 1; up = s_t;
            fprintf(stderr, "[guns-test] held: %u shots in %.2f s (%.2f a second), the longest gap %.3f s; empty after %.2f s with %.4f of the energy left; %u dry clicks in the 3 s after that, %u shots by then\n",
                    shots - shots0, last - first, last > first ? (double)(shots - shots0 - 1u) / (last - first) : 0, gap, empty - first, (double)left, dry - dry0, st->shot_count - shots0); dry0 = dry; } }
        else if (stage == 1) { const double p = s_t - up; for (int k = 1; k <= 3; k++) if (p > k * 0.8 && p < k * 0.8 + 0.06) press |= PC_GUNS_R1;
            if (p > 3.5) { stage = 2; fprintf(stderr, "[guns-test] three pulls with nothing left: %u dry clicks, %.4f of the energy\n", dry - dry0, (double)st->energy); } }
        pc_guns_test_press(press);
    } else if (w == 'y') {                               /* near edges: he runs somewhere else, then looks all around and shoots where something is in the way */
        static double last, shot, from; static float turned; static int k_;
        if (s_t < last || s_t - last > 60) { last = s_t; turned = 9; }
        if (turned > 6.4f || s_t - last > 11) { last = s_t; turned = 0; k_++; from = s_t; }
        const int runs = s_t - from < 1.3;
        g_gun_show_stick = runs ? 128 | 1 << 8 : -1;
        const float d = runs ? (s_t - from < 0.2 ? 11.0f * step : 0.0f) : s_t - from < 1.7 || s_t - shot < 0.12 ? 0.0f : (g_pc_guns_way ? 0.25f : 1.6f) * step;
        if (!runs) turned += d;
        s_turn_yaw = d; s_turn_pitch = runs || s_t - from > 1.7 ? 0 : (k_ % 3 - 1) * 0.35f * step; s_turn = 1;
        if (!runs && s_t - from > 1.9 && g_pc_guns_way && s_t - shot > 0.3) shot = s_t;
        pc_guns_test_press((uint16_t)(runs ? 0 : PC_GUNS_L1 | (s_t - shot < 0.06 ? PC_GUNS_R1 : 0)));
    } else if (w == 'q' || w == 'a' || w == 'u' || w == 'n') {
        static double last; static int k_; static float turned;
        uint16_t press = PC_GUNS_L1;
        const double long_ = w == 'q' ? 1.7 : w == 'a' ? 1.3 : w == 'u' ? 0.27 : 0.4;
        if (s_t < last || s_t - last > 5) last = s_t;
        if (s_t - last >= long_) { last += long_; k_++; turned = 0; }
        const double p = s_t - last;
        if (w == 'q') {                                  /* the view turns a little in between; L1 at 1.0, R1 with it or 0.1, 0.2, 0.3 s later */
            const double r1 = 1.0 + 0.1 * (double)(k_ & 3);
            g_gun_show_look = p > 0.1 && p < 0.4 ? (k_ % 5 ? 200 : 40) | 128 << 8 : -1;
            press = (uint16_t)((p >= 1.0 && p < 1.55 ? PC_GUNS_L1 : 0) | (p >= r1 && p < r1 + 0.06 ? PC_GUNS_R1 : 0));
        } else if (w == 'a') {
            if (turned < 0.7f) { const float d = pcg_clamp(4.0f * step, 0, 0.7f - turned); turned += d; s_turn_yaw = d; s_turn_pitch = (k_ & 3 ? 0.02f : -0.06f) * d / 0.7f; s_turn = 1; }
            if (p >= 0.9 && p < 0.96 && t > 1.5) press |= PC_GUNS_R1;
        } else {
            s_turn_yaw = (w == 'u' ? 2.5f : 0.5f) * step; s_turn_pitch = 0; s_turn = 1;
            if (w == 'n') g_gun_show_stick = 128 | 1 << 8;
            if (p < 0.06 && t > 1.0) press |= PC_GUNS_R1;
        }
        pc_guns_test_press(press);
    } else if (w == 'i') {                               /* he stands on a wire with the gun and nothing is pressed: for a show that presses by itself */
        static double again; static int kth;
        static int stood;
        if (s_t < again) again = 0;
        if (st->balancing != stood) { stood = st->balancing; fprintf(stderr, "[guns-test] %s\n", stood ? "he stands on a wire" : "off the wire"); }
        pc_guns_test_press(st->balancing ? 0 : PC_GUNS_L1);     /* (aiming he comes down on it, else past it) */
        if (s_rails && !st->balancing && !st->grinding && s_t - again > 2.5) {
            sort_rails(); const int i = kth++ % (s_rails < 6 ? s_rails : 6);
            fprintf(stderr, "[guns-test] at %.0f %.0f %.0f, state %d; now to a wire at %.0f %.0f %.0f\n", (double)at[0], (double)at[1], (double)at[2], pc_guns_test_state(), (double)s_rail[i].at[0], (double)s_rail[i].at[1], (double)s_rail[i].at[2]);
            if (s_bring && s_rail[i].sort > 100000.0f) bring(&s_rail[i]);
            stand(i); again = s_t;
        }
    } else if (w != 'x') {
        static double again;
        static double seen; static int rode, saw;
        if (st->grinding) { rode = 1; if (s_have) { saw = 1; seen = s_t; } }
        if (rides && s_rails && ((!st->grinding && s_t - again > 1.2) || (st->grinding && s_t - seen > 3 && s_t - again > 3))) {        /* a line with somebody in sight, or the next one */
            static int kth; kth = rode && saw ? 0 : (kth + 1) % (s_rails < 12 ? s_rails : 12); sort_rails(); s_good = kth;
            if (s_bring && s_rail[s_good].sort > 100000.0f) bring(&s_rail[s_good]);
            ride(s_good); again = seen = s_t; rode = saw = 0;
        }
        if (w == 'w' && s_rails && !st->balancing && !st->grinding && s_t - again > 2.5) { static int kth; sort_rails(); const int i = kth++ % (s_rails < 6 ? s_rails : 6); if (s_bring && s_rail[i].sort > 100000.0f) bring(&s_rail[i]); stand(i); again = s_t; }
        if (st->away == PC_AWAY_DEAD) s_went = s_t;      /* (and 4 s after his return) */
        if (w != 'w' && walks && !s_have && s_t - s_went > 4.0) { s_went = s_t; go_to_enemy(at); }
        if (w == 'j' && !st->in_air && s_t - again > 1.0) { float p[3] = { at[0], at[1], at[2] + 900 }; pc_guns_test_place(p, st->cole_yaw * 0.0174533f); again = s_t; }
        /* the nearest one he fights */
        pcg_foe f[PCG_FOES]; int n = w == 'k' ? 0 : pc_guns_people(at, 0, f, PCG_FOES); if (!n && (s_all || w == 'k')) n = pc_guns_people(at, 1, f, PCG_FOES);
        int best = -1; float d = 1e9f;
        for (int i = 0; i < n; i++) { const float far_ = pcg_apart(f[i].at, at), l = far_ - (f[i].key == s_key ? st->grinding ? 5000.0f : 300.0f : 0.0f); if (far_ > 150.0f && l < d && (far_ < 200.0f || pc_guns_test_sees(f[i].at, f[i].key))) { d = l; best = i; } }
        s_have = best >= 0;
        if (s_have) {
            memcpy(s_target, f[best].at, 12); s_key = f[best].key;
            s_target[2] += 25.0f;
            if (tolower(w) == 't') {                     /* a fence across him: left of him, right of him, on the ground */
                float v[3]; pcg_sub(v, f[best].at, at); const float side[3] = { -v[1], v[0], 0 }, X[3] = { 1, 0, 0 }; float u[3]; memcpy(u, side, 12); pcg_unit(u, X);
                pcg_mad(s_target, f[best].at, u, (st->shot_count & 1u) ? 130.0f : -130.0f); s_target[2] = f[best].at[2] - 90.0f;
            }
        }
        /* turn: from the camera to him against where the reticle is; then a pull five times a second */
        uint16_t press = PC_GUNS_L1;
        const uint32_t cam = R32(0x00AA12A0u);
        float ahead[3], eye[3], to[3]; for (uint32_t k = 0; k < 3; k++) { ahead[k] = RF(cam + 0x70u + 4u * k); eye[k] = RF(cam + 0xA0u + 4u * k); }
        if (s_have && pcg_fine(ahead) && pcg_fine(eye) && pcg_len(ahead) > 0.5f) {
            pcg_sub(to, s_target, eye); const float X[3] = { 1, 0, 0 }; pcg_unit(to, X); pcg_unit(ahead, X);
            const float dy = remainderf(atan2f(to[1], to[0]) - atan2f(ahead[1], ahead[0]), 6.2831853f), dp = asinf(pcg_clamp(to[2], -1, 1)) - asinf(pcg_clamp(ahead[2], -1, 1));
            s_turn_yaw = 0.6f * dy; s_turn_pitch = 0.6f * dp; s_turn = 1;
            static double pulled;
            /* M16Hz: held until it is loaded; the ball and the laser: as fast as they go */
            const double every = other ? 1.5 : w == 'v' ? 1.2 : tolower(w) == 't' ? 0.35 : 0.2, press_s = w == '2' || w == '6' ? 0.95 : 0.05;
            if (s_t < pulled) pulled = 0;
            if (s_t - pulled < press_s) press |= PC_GUNS_R1;        /* (a pull: 50 ms) */
            else if (s_t - pulled > every && fabsf(dy) < 0.02f && fabsf(dp) < 0.02f && t > 1.0) { pulled = s_t; press |= PC_GUNS_R1; }
        }
        static double said;
        if (s_t - said > 2) { said = s_t; float l[3]; pcg_sub(l, s_target, at); fprintf(stderr, "[guns-test] %c: %d to shoot at, the nearest %.0f cm away, off by %.3f %.3f, aiming %d\n", w, n, s_have ? (double)pcg_len(l) : -1.0, (double)s_turn_yaw / 0.6, (double)s_turn_pitch / 0.6, st->aiming); }
        pc_guns_test_press(press);
    }
    if (w == 'd') { static int died; const int dead = st->away == PC_AWAY_DEAD; if (dead && !died) { died = 1; fprintf(stderr, "[guns-test] he is dead\n"); } if (died && !dead && st->out) { died = 0; fprintf(stderr, "[guns-test] he is back, the gun is out\n"); s_t0 = s_t - 1000; } }
    if (!s_full && w != 'k' && w != 'e' && w != 'h' && w != 'y' && w != 'c' && w != 'd' && w != 'g' && w != 'x' && w != 'i' && w != 'b' && w != 'v' && w != 'j' && w != 'm' && w != 'q' && w != 'a' && w != 'u' && w != 'n' && pc_guns_test_down() - down0 >= 2u && t < s_each - 1.5) s_t0 = s_t - (s_each - 1.5);      /* two are down: 1.5 s more */
    if (t > (w == 'g' || w == 'd' ? 60.0 : s_each)) { pc_guns_test_press(0); if (s_t - s_t0 > 500 || t > s_each) { s_at++; s_t0 = s_t; g_gun_show_stick = g_gun_show_look = -1; if (!s_steps[s_at]) { pc_guns_choose(0, 0); fprintf(stderr, "[guns-test] done\n"); } } }
    return 1;
}
