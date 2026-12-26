/* test_pc_guns_game.c -- the guns' frame (pc_guns_game.c) over a small made-up memory of the game: Cole stands, his gun skill is idle, the
 * camera looks ahead, nothing is hit.
 *   clang --target=x86_64-w64-mingw32 -std=gnu11 -O1 -Wall -Wextra -o test_game tests/guns/test_pc_guns_game.c engine/libs/game/pc_guns.c && ./test_game
 * (gcc for Windows cannot do the weak object of ps3_title_view.h) */
#include "../../engine/libs/game/pc_guns_game.c"

uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static unsigned long long s_now = 1000;
unsigned long long ps3_ms_now(void) { return s_now; }
int pc_guns_test_frame(uint32_t cole, pc_guns_state* s) { (void)cole; (void)s; return 0; }
static uint32_t s_posed; uint32_t pc_gun_model_times(void) { return s_posed++; }
int pc_fp_inside(void) { return 0; }
int pc_fp_amp(uint32_t cole) { (void)cole; return 1; }
void wc_promote(uint32_t obj, float seconds) { (void)obj; (void)seconds; }
int wc_class(uint32_t vt) { return vt == VT_COLE ? CLS_COLE : vt == 0x00B88500u ? 61 : vt == 0x00B88600u ? CLS_NPC : -1; }

/* the game's functions */
enum { COLE = 0x00B00000, SKILLS = 0x00B80000, GUN = 0x00B82000, VIEW = 0x00B84000 };      /* (inside the image: every page may be read) */
static void g_none(ppu_context* c) { c->gpr[3] = 0; }
static uint32_t s_gun = GUN;
static void g_skill(ppu_context* c) { c->gpr[3] = s_gun; }
static void g_view(ppu_context* c) { c->gpr[3] = VIEW; }
static void g_point(ppu_context* c) { const float v[3] = { (float)c->fpr[1], 0, 145 }; to_reg(c, 2, v); }
/* a thing 300 cm ahead, once there is one, and what the hits say */
enum { THING = 0x00B86000, THING_2 = 0x00B87000, SHAPE = 0x00B88000, SHAPE_2 = 0x00B88100, BODY = 0x00B88200, BODY_2 = 0x00B88300, SHAPE_KIND = 0x00B88400, VT_THING = 0x00B88500, VT_NPC_ = 0x00B88600 };
static uint32_t s_there, s_hit[0x78 / 4], s_n_hits;     /* the shape a ray meets (0 = nothing); the last hit sent */
static void g_ray(ppu_context* c)
{
    c->gpr[3] = 0;
    if (!s_there) return;
    const uint32_t f = (uint32_t)c->gpr[1], n = R32(f + 0x74u); const float at[3] = { 300, 0, 145 }, no[3] = { -1, 0, 0 };
    W3((uint32_t)c->gpr[10], at); W3(n, no); W32(R32(f + 0x7Cu), s_there); W32(R32(f + 0x84u), 0x00030000u);
    c->gpr[3] = 1;
}
static void g_hit(ppu_context* c) { s_n_hits++; for (uint32_t k = 0; k < 0x78u; k += 4u) s_hit[k / 4u] = R32((uint32_t)c->gpr[5] + k); }
void* ps3_module_ppu_fn(uint32_t at) { return (void*)(at == FN_SKILL ? g_skill : at == FN_VIEW ? g_view : at == FN_VIEW_POINT ? g_point : at == FN_RAY ? g_ray : at == FN_HIT ? g_hit : g_none); }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { b(c); }

static int s_n, s_bad;
#define OK(c, ...) do { s_n++; if (!(c)) { s_bad++; printf("WRONG (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static ppu_context s_c;
static pc_guns_state play(double seconds)               /* 60 frames a second */
{
    for (int i = 0; i < (int)(seconds * 60.0 + 0.5); i++) { s_now += 16; pc_guns_game_frame(&s_c, COLE); }
    pc_guns_state s; pc_guns_read(&s); return s;
}
static void state(int k) { W32(GUN + 0x724u, (uint32_t)k); }

/* the gun, a blow, the AMP, the gun again: it has to come out as it did the first time */
static void test_again(void)
{
    pc_guns_choose(PC_GUN_SHORT_FUSE, 0);
    pc_guns_state s = play(120);
    OK(s.out && s.time > 119 && s.time < 121, "the gun is not out at first (away %d)", s.away);
    state(11); s = play(0.5); OK(!s.out && s.away == PC_AWAY_MELEE, "it is out in a swing");
    state(0); s = play(2); OK(s.out, "it does not come back after a swing");
    pc_guns_choose(PC_GUN_AMP, 0);
    s = play(1); OK(!s.out && !s.weapon, "the AMP is chosen and the gun is out");
    pc_guns_choose(PC_GUN_SHORT_FUSE, 0);
    s = play(1); OK(s.out, "chosen again it does not come out (away %d, its clock %.1f s)", s.away, s.time);
    OK(s.aim_time >= 0 && s.out_time >= 0, "a time below zero: aim %.1f out %.1f", (double)s.aim_time, (double)s.out_time);
    uint16_t add; pc_guns_pad(0, &add); OK(pc_guns_pad(PC_GUNS_L1 | PC_GUNS_R1, &add) == PC_GUNS_R1, "L1 + R1 is not the gun's");
}
/* a load or a respawn where Cole's object keeps its address: nothing of the old world is left, for the readers at once */
static void test_new_world(void)
{
    pc_shot l[PC_SHOTS_MAX]; float a[3] = { 100, 0, 100 }, b[3] = { 100, 900, 100 }, n[3] = { 1, 0, 0 };
    for (int how = 0; how < 3; how++) {
        pc_guns_choose(PC_GUN_SHORT_FUSE, PC_BULLET_TRIPWIRE);
        pc_guns_state s = play(1);
        s_sim.mine[0].live = s_sim.mine[1].live = 1; s_sim.mine[0].dies = s_sim.mine[1].dies = s_sim.now + 14; memcpy(s_sim.mine[0].at, a, 12); memcpy(s_sim.mine[1].at, b, 12);
        memcpy(s_sim.mine[0].n, n, 12); memcpy(s_sim.mine[1].n, n, 12);
        s_sim.fence[0] = (pcg_fence){ .live = 1, .a = 0, .b = 1, .born = s_sim.now, .dies = s_sim.now + 14, .points = 1 };
        s_sim.ball[0].live = 1; s_sim.ball[0].t_end = s_sim.now + 9;
        pcg_emit(&s_sim, PC_SHOT_FENCE, PC_BULLET_TRIPWIRE, PC_GUN_SHORT_FUSE, a, b, n, 14, s_sim.now);
        s = play(0.1); OK(s_sim.fence[0].live && pc_guns_shots_read(l, PC_SHOTS_MAX, 0) > 0, "no fence to begin with");
        s_due.n = 1; s_sim.n_late = 1;
        if (how == 0) pc_guns_game_new_world(); else if (how == 1) pc_guns_game_event(&s_c, 88, 0, 0); else { W32(COLE + 0x3000u, VT_COLE); s_cole = COLE + 0x3000u; }
        if (how < 2) { pc_guns_read(&s); OK(!s.out && !s.weapon && !pc_guns_shots_read(l, PC_SHOTS_MAX, 0), "%d: the old world is still shown", how); }
        pc_guns_game_view(&s_c, 1);                     /* the camera moves before Cole does: nothing may be fired */
        s = play(1.0 / 60);
        OK(!s_sim.fence[0].live && !s_sim.mine[0].live && !s_sim.mine[1].live && !s_sim.ball[0].live && !s_sim.n_late && !s_due.n && !pc_guns_shots_read(l, PC_SHOTS_MAX, 0), "%d: something is left", how);
        s = play(1); OK(s.out && s.weapon == PC_GUN_SHORT_FUSE, "%d: the gun does not come back (away %d)", how, s.away);
    }
}
/* a film in which Cole's update does not run; a pause; a hitch */
static void wait(int ms, int step, int camera) { for (int t = 0; t < ms; t += step) { s_now += (unsigned)step; if (camera) pc_guns_game_view(&s_c, 1); pc_guns_state s; pc_guns_read(&s); } }
static void test_film(void)
{
    pc_guns_choose(PC_GUN_SHORT_FUSE, 0);
    pc_guns_state s = play(2); OK(s.out && !pc_guns_old(), "not out");
    wait(200, 16, 1); pc_guns_read(&s); OK(s.out, "gone after 0.2 s");
    wait(150, 16, 1); pc_guns_read(&s); OK(!s.out && !s.weapon && !s.aiming && s.away == PC_AWAY_CUTSCENE, "a film: the gun stays");
    s = play(1.0 / 60); OK(s.weapon == PC_GUN_SHORT_FUSE && !pc_guns_old(), "it does not come back at once after a film");
    s = play(1);
    WF(CLOCK + 8, 0); wait(60000, 16, 1); pc_guns_read(&s); OK(s.out, "a pause of a minute: the gun goes out of the picture");
    WF(CLOCK + 8, 1.0f / 60); s = play(1.0 / 60); OK(s.out, "after a pause");
    wait(300, 16, 1); WF(CLOCK + 8, 0); wait(3000, 16, 1); pc_guns_read(&s); OK(!s.out, "a pause in a film brings the gun");
    WF(CLOCK + 8, 1.0f / 60); wait(32, 16, 1); pc_guns_read(&s); OK(!s.out, "the end of a pause in a film brings the gun");
    s = play(1); OK(s.out, "after the film");
    s_now += 700; pc_guns_read(&s); OK(s.out, "a hitch of 0.7 s: the gun is gone for a picture");
    s_now += 400; pc_guns_read(&s); OK(!s.out, "no camera and no Cole for more than a second");
    s = play(1); pc_guns_choose(PC_GUN_AMP, 0); s = play(1); wait(5000, 16, 1); pc_guns_read(&s);
    OK(!s.out && !s.weapon && s.away != PC_AWAY_CUTSCENE, "with the AMP it says a film: the next gun could not be chosen");
}
/* his gun skill in the game's heap, on pages with every mark there is: only 0 is no memory (a page keeps mark 2 for good once a lock was taken
 * on it: the gun was gone until 2026-12-23) */
static void test_page(void)
{
    enum { HEAP = 0x00BA6800 };                          /* outside the image, over a page's end */
    pc_guns_choose(PC_GUN_SHORT_FUSE, 0); W32(HEAP + 0xBD8u, ~0u); s_gun = HEAP;
    static const unsigned char kMark[][2] = { { 1, 1 }, { 3, 1 }, { 1, 3 }, { 3, 3 }, { 2, 2 }, { 4, 4 }, { 0, 1 }, { 1, 0 } };
    for (unsigned i = 0; i < sizeof kMark / sizeof *kMark; i++) {
        g_ppu_st_pmap[HEAP >> 12] = kMark[i][0]; g_ppu_st_pmap[(HEAP >> 12) + 1u] = kMark[i][1];
        const pc_guns_state s = play(2); const int there = kMark[i][0] && kMark[i][1];
        OK(s.out == there, there ? "his gun skill lies on a page with a lock: no gun" : "a gun from memory that is not there");
    }
    s_gun = GUN; play(2);
}
/* the tests' placing: never a dead Cole, never while his world is made anew */
static void test_place(void)
{
    pc_guns_choose(PC_GUN_SHORT_FUSE, 0); play(1);
    const float p[3] = { 1, 2, 3 }; s_ctx = &s_c;
    OK(pc_guns_test_place(p, 0), "a living Cole is not placed");
    WF(COLE + C_HP, 0); OK(!pc_guns_test_place(p, 0), "a dead Cole is placed"); WF(COLE + C_HP, 100);
    s_ctx = 0; state(17); play(0.1); s_ctx = &s_c; OK(!pc_guns_test_place(p, 0), "placed in state 17 (dead)"); s_ctx = 0; state(0); play(1); s_ctx = &s_c;
    pc_guns_game_new_world(); OK(!pc_guns_test_place(p, 0), "placed while the world is made anew"); s_ctx = 0; play(1);
}
/* the trigger held until the meter is empty, held on, and the energy comes back: never silent */
static void test_dry(void)
{
    uint16_t add; pc_guns_choose(PC_GUN_SHORT_FUSE, 0); W32(GUN + 0xBD8u, 0); pc_guns_pad(PC_GUNS_L1, &add); play(1);         /* he aims */
    WF(COLE + COLE_ENERGY, 12); pc_guns_state s = play(0.1); const uint32_t n0 = s.shot_count, d0 = s.dry_count;
    uint32_t n = n0, d = d0; double quiet = 0, longest = 0; int first_dry = -1;
    for (int i = 0; i < 60 * 12; i++) {
        pc_guns_pad(PC_GUNS_L1 | PC_GUNS_R1, &add); if (i == 60 * 8) WF(COLE + COLE_ENERGY, 6);
        s = play(1.0 / 60);
        if (s.shot_count != n || s.dry_count != d) { if (first_dry < 0 && s.dry_count != d) first_dry = (int)(s.shot_count - n0); n = s.shot_count; d = s.dry_count; quiet = 0; } else quiet += 1.0 / 60;
        if (i > 60 && quiet > longest) longest = quiet;
    }
    const float e = RF(COLE + COLE_ENERGY);
    OK(first_dry == 10, "12 of energy: %d shots before the first dry one, not 10", first_dry);
    OK(n - n0 == 15, "%u shots with 18 of energy at 1.2 each", n - n0);
    OK(d - d0 > 25, "only %u dry clicks", d - d0);
    OK(longest < 0.26, "silent for %.2f s with the trigger held", longest);
    OK(e >= 0 && e < 1.2f, "the meter is at %g", (double)e);
    pc_guns_pad(0, &add); W32(GUN + 0xBD8u, ~0u); play(0.5); WF(COLE + COLE_ENERGY, 100);
}
/* a thing is told which of its shapes was hit, as the game's own shots tell it: without it the pier's gate stayed shut (2026-12-23) */
static void thing(uint32_t shape, uint32_t body, uint32_t o, uint32_t vt) { W32(o, vt); W32(shape, SHAPE_KIND); W32(shape + 8u, body); W32(body + 0x24u, o); W32(o + O_PARENT, 0); }
static void test_thing(void)
{
    const float a[3] = { 0, 0, 145 }, b[3] = { 900, 0, 145 }, d[3] = { 1, 0, 0 }; pcg_hit h;
    play(0.1); s_ctx = &s_c; s_cole = COLE;
    thing(SHAPE, BODY, THING, VT_THING); thing(SHAPE_2, BODY_2, THING_2, VT_THING);
    s_there = SHAPE; s_n_hits = 0;
    OK(ray(0, a, b, 0, &h) && h.object == THING && !h.enemy, "the ray does not meet the thing");
    hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP);
    OK(s_n_hits == 1 && s_hit[0x4C / 4] == THING && s_hit[0x50 / 4] == SHAPE, "the hit names the thing %08X, shape %08X", s_hit[0x4C / 4], s_hit[0x50 / 4]);
    OK(s_hit[0x44 / 4] == COLE && s_hit[0x58 / 4] == BOLT_TYPE && s_hit[0x54 / 4] == ~0u, "the hit is not Cole's bolt");
    hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP);
    OK(s_n_hits == 2 && s_hit[0x50 / 4] == 0, "a shape is used twice");
    /* another thing met last, or the shape given to another thing: no shape rather than a wrong one */
    ray(0, a, b, 0, &h); s_there = SHAPE_2; ray(0, a, b, 0, &h);
    hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP); OK(s_hit[0x50 / 4] == 0, "the shape of another thing");
    s_there = SHAPE; ray(0, a, b, 0, &h); W32(BODY + 0x24u, THING_2);
    hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP); OK(s_hit[0x50 / 4] == 0, "a shape that is another's by now");
    W32(BODY + 0x24u, THING);
    /* the Pinball looks again when it lands: the shape it finds then; gone: no hit at all */
    s_n_hits = 0; hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL); OK(s_n_hits == 1 && s_hit[0x50 / 4] == SHAPE, "the Pinball's hit has no shape");
    s_there = 0; hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL); OK(s_n_hits == 1, "a hit on a thing that is gone");
    s_why = PC_AWAY_CUTSCENE; s_n_hits = 0; hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_COLERAY, PC_BULLET_ZAP); OK(s_n_hits == 0, "a scene: a ball that still flies hurt somebody");
    s_why = PC_AWAY_NO; hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_COLERAY, PC_BULLET_ZAP); OK(s_n_hits == 1, "after the scene it hurts nobody"); s_n_hits = 1;
    /* people as before: the place on the body, no shape */
    W32(THING, VT_NPC_); WF(THING + C_HP, 300); s_there = SHAPE;
    OK(ray(0, a, b, 0, &h) && h.enemy, "the ray does not meet the person");
    hurt(0, THING, a, h.at, h.n, d, 75, 8000, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP); OK(s_n_hits == 2 && s_hit[0x50 / 4] == 0 && s_hit[0x54 / 4] == 0x00030003u, "a person's hit: shape %08X, part %08X", s_hit[0x50 / 4], s_hit[0x54 / 4]);
    s_there = 0; W32(THING, 0); s_ctx = 0;
}
int main(void)
{
#ifdef _WIN32
    _putenv("PS3_PC_GUNS=1"); _putenv("PS3_PC_GUNS_DIR=none");
#else
    setenv("PS3_PC_GUNS", "1", 1); setenv("PS3_PC_GUNS_DIR", "none", 1);
#endif
    if (!(vm_base = calloc(1, IMAGE_END + 0x8000u))) return 2;
    s_c.gpr[1] = 0x00B9F000;
    W32(COLE, VT_COLE); W32(COLE + C_SKILLS, SKILLS); W32(COLE + C_GROUND, 1); WF(COLE + C_HP, 100); WF(COLE + C_HP_MAX, 100);
    WF(COLE + COLE_ENERGY, 100); WF(COLE + COLE_ENERGY_MAX, 100); WF(COLE + O_WORLD, 1); WF(CLOCK + 8, 1.0f / 60); W32(GUN + 0xBD8u, ~0u);
    test_again();
    test_new_world();
    test_film();
    test_page();
    test_place();
    test_thing();
    test_dry();
    printf("%s: %d checks, %d wrong\n", s_bad ? "FAIL" : "PASS", s_n, s_bad);
    return s_bad != 0;
}
