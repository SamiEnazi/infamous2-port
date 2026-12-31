/* pc_fp.c -- first person (pc_fp.h has the idea). On the game's thread, except pc_fp_pose (the draw thread) and the choice.
 *
 * A frame: Cole's update (his place and pose are done) .. the camera mode's step (pc_fp_turn round it: the player's turn) .. the camera's
 * update 0x480750 (pc_fp_eye round it) .. the scene walk 0x2E7BEC (pc_fp_walk) .. the next frame's modes (pc_fp_put_back). */
#include "../../runtime/ppu/ppu_context.h"
#include "pc_fp.h"
#include "pc_fp_hands.h"
#include "pc_fp_climb.h"
#include "pc_fp_sparks.h"
#include "pc_fp_rush.h"
#include "pc_gun_model.h"
#include "pc_guns_game.h"
#include "../video/pc_fx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_module.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../include/ps3emu/ps3_pcr.h"
#include "../../include/ps3emu/ps3_title_view.h"
#include "../../include/ps3emu/pc_stats.h"

extern uint8_t* vm_base;
#include "pc_player.h"
int wc_class(uint32_t vtable);                           /* inf2_worldclock.c */
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
unsigned long long ps3_ms_now(void);
float pc_guns_way(struct ppu_context* ctx, uint32_t cole, const float a[3], const float b[3]);      /* pc_guns_game.c */

enum { COLE_AT = 0x00A6E9E4, CAMERA_AT = 0x00AA12A0, CLOCK = 0x00A2C500, TOC_ = 0x009DB730, VT_COLE = 0x0093E1E0, IMAGE_END = 0x00BA4000 };
enum { FN_SET_MATRIX = 0x00480B54, FN_SET_FOV = 0x0047D820, FN_SET_NEAR = 0x0047D094, FN_CUT = 0x0047D320, FN_SKILL = 0x0030EFF0, FN_SET_YAW = 0x00364BF8, FN_GHOST = 0x0007BC8C };
enum { C_MATRIX = 0x70, C_NEAR = 0x290, C_FOV = 0x29C, C_CUT = 0x8974 };
enum { D_VIEW_YAW = 0x180, D_VIEW_PITCH = 0x184, D_VIEW_RATE = 0x190, D_MANUAL = 0x1A8, D_YAW = 0x1C0, D_PITCH = 0x1C4, D_GHOST = 0x280, A_YAW = 0x254, A_PITCH = 0x258 };
enum { O_ANIM = 0x190, O_OFF = 0x58, O_WORLD = 0xB0, O_JOINTS = 0xF8, C_HP = 0x7F0, C_PAD = 0x2B4, C_YAW = 0x334, C_SKILLS = 0x378, C_SPEED = 0x1570, G_STATE = 0x724, G_ON = 0x24 };
enum { ON_LEDGE = 400, ON_POLE = 401, ON_SCONCE = 402, ON_WIRE = 446, UNDER_WIRE = 447, ON_WALL = 448 };       /* the class of what he moves on */
enum { J_PELVIS = 12, J_BELLY = 36, J_WAIST = 37, J_CHEST = 38, J_NECK = 102, J_HEAD = 104, J_HEAD_FIRST = 103, J_HEAD_LAST = 174, J_BACK = 35, J_CARRIED = 188, J_PALM_R = 82 };
enum { O_CHILD = 0x110, O_PARENT = 0x1C, O_NEXT = 0x20, O_PIN = 0x60, O_PINNED = 0x64 };

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static inline uint32_t R16(uint32_t ea) { return ok(ea, 2) ? (uint32_t)vm_base[ea] << 8 | vm_base[ea + 1u] : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline void W32(uint32_t ea, uint32_t v)         /* the lift's own store (inf2_dlogic.c) */
{
    if (__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u) {
        *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 1u) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline void WF(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); if (isfinite(f)) W32(ea, u); }
static int fine(const float* v, int n) { for (int i = 0; i < n; i++) if (!(fabsf(v[i]) < 1e8f)) return 0; return 1; }
static int read3(uint32_t ea, float v[3]) { for (uint32_t k = 0; k < 3; k++) v[k] = RF(ea + 4u * k); return fine(v, 3); }
static float turn(float a) { return remainderf(a, 6.28318531f); }
static float clamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float ease(float x) { x = clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

/* ---- the choice ------------------------------------------------------------------------------------------------------------------- */
static volatile int s_want = -1, s_inside;
static int s_on = -1, s_log;
static float s_sit_on = 1.0f;                                /* PS3_PC_FP_SIT=0 (tests): he doesn't sit back from the view, so that his neck is seen */
static float s_near = 4.0f, s_close = 0.3f, s_dim = 0.8f, s_over = 0.5f; static int s_arms_over;
static volatile float s_felt = 1.0f;                     /* 0 .. 1: how much of his speed is felt (pc_fp_rush.h) */
static volatile float s_fov = 1.05f, s_move = 1.0f;      /* upright, radians; 0 .. 1: how much of steps, landings and blows is seen */
static volatile int s_fov_across = 92;
static float env(const char* name, float otherwise, float a, float b) { const char* e = getenv(name); const float v = e && *e ? (float)atof(e) : otherwise; return isfinite(v) ? clamp(v, a, b) : otherwise; }
static float up_of(int across) { return 2.0f * atanf(tanf((float)across * 0.00872665f) * 9.0f / 16.0f); }
static int fov_apply(const char* v) { int a = v && *v ? atoi(v) : 100; a = a < 60 ? 60 : a > 120 ? 120 : a; s_fov_across = a; s_fov = up_of(a); return 1; }
static int move_apply(const char* v) { const int a = v && *v ? atoi(v) : 100; s_move = a < 0 ? 0.0f : a > 100 ? 1.0f : (float)a / 100.0f; return 1; }
static int felt_apply(const char* v) { const int a = v && *v ? atoi(v) : 100; s_felt = a < 0 ? 0.0f : a > 100 ? 1.0f : (float)a / 100.0f; return 1; }
static int want_apply(const char* v) { if (v && *v) s_want = *v == '1'; return 1; }
static void first(void)
{
    if (s_on >= 0) return;
    s_dim = env("PS3_PC_FP_DIM", s_dim, 0.0f, 1.0f); s_sit_on = env("PS3_PC_FP_SIT", s_sit_on, 0.0f, 1.0f);
    const char* e = getenv("PS3_PC_FP");                 /* 0: not there; 1: from the start; unset: as the player left it */
    const char* v = getenv("PS3_FIRST_PERSON");
    s_want = (e && *e == '1') || (v && *v == '1');
    fov_apply(getenv("PS3_FIRST_PERSON_FOV")); move_apply(getenv("PS3_FIRST_PERSON_MOVE")); felt_apply(getenv("PS3_FIRST_PERSON_SPEED"));
    if (!(e && *e == '0')) {
        ps3_setting_register("PS3_FIRST_PERSON", want_apply);
        ps3_setting_register("PS3_FIRST_PERSON_FOV", fov_apply);
        ps3_setting_register("PS3_FIRST_PERSON_MOVE", move_apply);
        ps3_setting_register("PS3_FIRST_PERSON_SPEED", felt_apply);
    }
    s_log = (int)env("PS3_PC_FP_LOG", 0, 0, 3);
    s_near = env("PS3_PC_FP_NEAR", 4.0f, 2.0f, 10.0f); s_close = env("PS3_PC_FP_CLOSE", 0.3f, 0.2f, 1.0f); s_over = env("PS3_PC_FP_OVER", 0.5f, 0.1f, 1.0f);
    s_on = !(e && *e == '0');
}
int pc_fp_on(void) { first(); return s_on; }
int pc_fp_wanted(void) { first(); return s_on && s_want > 0; }
void pc_fp_settings(int* on, int* fov, int* move, int* speed) { *on = pc_fp_wanted(); *fov = s_fov_across; *move = (int)(s_move * 100.0f + 0.5f); *speed = (int)(s_felt * 100.0f + 0.5f); }
static fpr s_rush; static pc_fp_rush s_told;             /* how fast he goes; the same for the other threads */
int pc_fp_rushes(pc_fp_rush* o) { *o = s_told; return o->fast > 0.0f; }
static volatile float s_near_now = 10.0f;
static float s_up_now = 1.05f;                           /* the picture's own angle upright, now */
float pc_fp_near(void) { return s_near_now; }
int pc_fp_inside(void) { return s_inside; }
static int s_sideways, s_ends;                           /* he walks with his front to the view (patches.txt slot 43 is on); the view was cut away: the last poses from his eyes are only for the pictures on their way */
static volatile int s_noway;                             /* pictures in a row without a pose of his to draw from his eyes (a body we do not know, no room for it): then the view stays outside */
void pc_fp_set(int want)
{
    first(); const int was = s_want > 0;
    s_want = want == 2 ? !(s_want > 0) : want > 0; s_noway = 0;
    if (was != (s_want > 0)) fprintf(stderr, "[fp] first person %s\n", was ? "off" : "on");      /* (a player's log should say it was used) */
}
/* he plays: not a menu, a map, a scene */
static int plays(void) { return vm_base && ps3_title_view_gameplay(ps3_ms_now()) != 0 && RF(CLOCK + 8u) > 0.0f; }
#define PAD_L3 0x0002u
#define PAD_R3 0x0004u
#define PAD_L1 0x0400u
static volatile unsigned long long s_touched;            /* when a button of the pad was last down, ms */
static volatile int s_own_button;                        /* a controller has a button of its own for it: then R3 is only the game's */
void pc_fp_button(int from, int down, int own)
{
    static int was[9], owned[9];
    if (from < 0 || from > 8 || !pc_fp_on()) return;
    if (from && own != owned[from]) { owned[from] = own; int any = 0; for (int i = 1; i < 9; i++) any |= owned[i]; s_own_button = any; }
    if (down && !was[from] && plays()) pc_fp_set(2);
    was[from] = down;
}
uint16_t pc_fp_pad(uint16_t b)               /* R3, let go within 0.45 s, L3 not held (that is the port's menu); aiming in third person it is the game's */
{
    static uint16_t was; static unsigned long long at; static int ours;
    if (!pc_fp_on()) return 0;
    const int down = (b & PAD_R3) != 0, before = (was & PAD_R3) != 0;
    if (down && !before) { at = ps3_ms_now(); ours = !(b & PAD_L3) && (s_inside || !(b & PAD_L1)) && plays(); }
    if (down && (b & PAD_L3)) ours = 0;
    if (s_own_button) ours = 0;
    if (s_log > 1 && down != before) fprintf(stderr, "[first-person] R3 %s: ours %d, held %u ms, view %d, clock %g, %04X\n", down ? "down" : "up", ours, (unsigned)(ps3_ms_now() - at), ps3_title_view_gameplay(ps3_ms_now()), (double)RF(CLOCK + 8u), b);
    if (!down && before && ours && ps3_ms_now() - at < 450u && plays()) pc_fp_set(2);
    was = b; if (b) s_touched = ps3_ms_now();
    return down && ours ? PAD_R3 : 0;
}

/* ---- calls into the game ---------------------------------------------------------------------------------------------------------- */
static ppu_hook_body fn(uint32_t at)
{
    static struct { uint32_t at; ppu_hook_body f; } kept[8];
    int i = 0;
    for (; i < 8 && kept[i].at; i++) if (kept[i].at == at) return kept[i].f;
    ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(at);
    if (!f) { fprintf(stderr, "[first-person] the game module has no function at 0x%08X: off\n", at); s_on = 0; }
    if (i < 8) { kept[i].at = at; kept[i].f = f; }
    return f;
}
static uint32_t call(struct ppu_context* x, uint32_t at, uint32_t r3, uint32_t r4, float f1)
{
    static ppu_context was;                              /* one thread runs the camera */
    const ppu_hook_body f = fn(at);
    if (!f) return 0;
    was = *x;
    x->gpr[1] = (was.gpr[1] & ~15ull) - 0x200u; x->gpr[2] = TOC_; x->gpr[3] = r3; x->gpr[4] = r4; x->fpr[1] = (double)f1;
    ppu_hook_call(x, f);
    const uint32_t r = (uint32_t)x->gpr[3];
    *x = was;
    return r;
}
static void set_matrix(struct ppu_context* x, uint32_t cam, const uint32_t m[16])
{
    const uint32_t at = ((uint32_t)x->gpr[1] & ~15u) - 0x100u;       /* (the stack below r1 is free here) */
    for (uint32_t i = 0; i < 16; i++) W32(at + 4u * i, m[i]);
    call(x, FN_SET_MATRIX, cam, at, 0.0f);
}

/* ---- where he looks --------------------------------------------------------------------------------------------------------------- *
 * yaw as the way ahead in the world, pitch up. The free camera holds the way from Cole to itself: the other way round */
static float s_yaw, s_pitch;
static float s_turned;                                   /* how much the player turned it since the last picture */
static float s_hold, s_front; static int s_on_class;     /* the most the view may be from his front, 0 = any; his front */
static struct { int on; float much, now; fph_mat m; } s_chest; static int s_fp_state, s_fp_ours, s_fp_cast;      /* cast: a power of his own is in his hand or has just left it */
static struct { float at[2][3], left; } s_game_amp;          /* the Amp the game still has in his hand, or on the way to his back, while the picture has put it away: between where, and for how long yet (s) */
static struct { int on; float game[3], ours[3], way[3]; } s_hands[2];      /* where the game has his hand and where the picture has it (left, right), and where its palm looks */
static struct { int on; float at[3], yaw; } s_palm[2];       /* he draws current into these: from the eye, and how the view stood then */
static struct { int on; float from[3], by[3]; } s_lead;      /* the game's hand that fires, and from there to the one in the picture */
                                                              /* ours: his hands are ours, by the last picture's word */
static int s_state = -1; static float s_state_for;       /* what he is doing (the game's number), and for how long, s */
static int s_own;                                        /* these two are the truth (else they follow the game's camera) */
static uint32_t s_free;                                  /* the free camera's object */
static int s_mode, s_since = 100;                        /* which camera's step ran last: 1 free, 2 aim, 3 the move camera (a blow); pictures since */
#define PITCH_MOST 1.35f
/* The game's camera behind him swings by itself while nobody turns it, and keeps how fast (radians a second, for yaw and pitch). The player's first touch
 * of the stick goes on from that speed (0x7AD94), against a view that is put back to his own in every picture: tens of radians a second, and then
 * seconds until it has run down. From his eyes nothing swings: his turn begins from rest */
static void at_rest(uint32_t cam) { if (s_own && R32(cam + D_MANUAL) != 1u) { WF(cam + D_VIEW_RATE, 0.0f); WF(cam + D_VIEW_RATE + 4u, 0.0f); } }
void pc_fp_turn(uint32_t cam, int aim, int after)
{
    if (!pc_fp_on() || !ok(cam, 0x280u)) return;
    const uint32_t y = cam + (aim ? A_YAW : D_YAW), p = cam + (aim ? A_PITCH : D_PITCH);
    if (!after) {
        if (!s_own) return;
        const float yaw = aim ? s_yaw : turn(s_yaw + 3.14159265f), pitch = aim ? s_pitch : -s_pitch;
        WF(y, yaw); WF(p, pitch);
        if (!aim) { WF(cam + D_VIEW_YAW, yaw); WF(cam + D_VIEW_PITCH, pitch); at_rest(cam); }
        return;
    }
    if (__builtin_expect(pc_player_on(), 0)) {           /* (a film: somebody plays by himself, pc_player.c) */
        float a = aim ? RF(y) : turn(RF(y) + 3.14159265f), b = aim ? RF(p) : -RF(p);
        if (s_own && !aim && R32(cam + D_MANUAL) != 1u) { a = s_yaw; b = s_pitch; }
        if (isfinite(a) && isfinite(b)) { const float a0 = a, b0 = b; pc_player_turn(&a, &b);
            if (a != a0 || b != b0) { WF(y, aim ? a : turn(a + 3.14159265f)); WF(p, aim ? b : -b); s_turned += fabsf(turn(a - a0)) + fabsf(b - b0); if (s_own) { s_yaw = turn(a); s_pitch = clamp(b, -PITCH_MOST, PITCH_MOST); } } }
    }
    const float yaw = RF(y), pitch = RF(p);
    if (!(fabsf(yaw) < 100.0f) || !(fabsf(pitch) < 10.0f)) return;
    /* the free camera turns by itself too (behind him, into a place's own view): from his eyes only the player turns it */
    if (aim || !s_own || R32(cam + D_MANUAL) == 1u) {
        const float a = aim ? turn(yaw) : turn(yaw + 3.14159265f), b = clamp(aim ? pitch : -pitch, -PITCH_MOST, PITCH_MOST);
        s_turned += fabsf(turn(a - s_yaw)) + fabsf(b - s_pitch);
        s_yaw = a; s_pitch = b;
    }
    if (s_own && s_hold > 0.0f && isfinite(s_front)) {   /* a spring at the edge, no wall */
        const float d = turn(s_yaw - s_front), over = fabsf(d) - s_hold;
        if (over > 0.0f) s_yaw = turn(s_front + copysignf(s_hold + over * expf(-9.0f * clamp(RF(CLOCK), 0.0f, 0.1f)), d));
    }
    s_mode = aim ? 2 : 1; s_since = 0;
    if (!aim) s_free = cam;
}

/* Round the free camera's whole frame. In a blow the game does not run its own step but the move camera's (in what he fights with, skill 406; its
 * view at +0x30, the goal of its spring at +0x50, both as the free camera holds them): that one gets the player's view, and what he turned comes
 * out of it */
enum { G_MOVE_CAM = 0x7C0, M_YAW = 0x30, M_GOAL = 0x50, FN_MOVE_CAM = 0x97A08 };
static uint32_t s_gun;
/* A table of the game's own program. Any number may stand where one is looked for, and ok() can't tell whether it leads to memory: the page map
 * it asks is the store path's, 1 for every page up to 0xDFFFF000, the closed pages under the threads' stacks too (issue 237: a read there ended
 * the game on Linux). The program's own pages are always there. */
static inline int in_image(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < IMAGE_END - len && !(ea & 3u); }
static int is_move_cam(uint32_t m)
{
    if ((m & 3u) || !ok(m, 0x60u)) return 0;
    const uint32_t vt = R32(m); if (!in_image(vt, 12u)) return 0;
    const uint32_t fn = R32(vt + 8u); return in_image(fn, 4u) && R32(fn) == FN_MOVE_CAM;
}
static uint32_t move_cam(void)
{
    static uint32_t of, at;
    if (of == s_gun && is_move_cam(at)) return at;
    of = s_gun; at = 0;
    if (!ok(s_gun, 0x1180u)) return 0;
    if (is_move_cam(s_gun + G_MOVE_CAM)) return at = s_gun + G_MOVE_CAM;
    for (uint32_t o = 0; o < 0x1100u && !at; o += 4u) if (is_move_cam(s_gun + o)) at = s_gun + o;
    if (s_log) fprintf(stderr, at ? "[first-person] the move camera is at +0x%X\n" : "[first-person] no move camera (%X)\n", at - s_gun);
    return at;
}
void pc_fp_free_frame(uint32_t cam, int after)
{
    static int ran; static float yaw0, pitch0;
    if (!pc_fp_on() || !ok(cam, 0x280u)) return;
    const uint32_t cole = R32(COLE_AT);
    if (!ok(cole, 0x2600u) || R32(cole) != VT_COLE) return;
    const uint32_t m = move_cam();                       /* (0 in third person: s_gun is only kept while the view is his, pc_fp_frame) */
    if (!after) {
        at_rest(cam);
        ran = s_since;
        yaw0 = turn(s_yaw + 3.14159265f); pitch0 = -s_pitch;
        if (m && s_own && s_mode == 3) { WF(m + M_YAW, yaw0); WF(m + M_YAW + 4u, pitch0); WF(m + M_GOAL, yaw0); WF(m + M_GOAL + 4u, pitch0); }
        s_since = -1;                                    /* (its own step sets it to 0) */
        return;
    }
    if (s_since == 0) return;
    s_since = ran;
    if (!m) return;
    const float yaw = RF(m + M_YAW), pitch = RF(m + M_YAW + 4u);
    if (s_log > 1) { static int n; if (n < 40) { n++; fprintf(stderr, "[first-person] no step of its own: state %d, mode %d, move camera %.3f %.3f (goal %.3f %.3f), mine %.3f %.3f\n", s_state, s_mode, (double)yaw, (double)pitch, (double)RF(m + M_GOAL), (double)RF(m + M_GOAL + 4u), (double)yaw0, (double)pitch0); } }
    if (s_state != 15 && s_mode != 3) return;
    if (!(fabsf(yaw) < 100.0f) || !(fabsf(pitch) < 10.0f)) return;
    if (s_log > 2) fprintf(stderr, "[first-person] move camera: %.3f %.3f, was %.3f %.3f\n", (double)yaw, (double)pitch, (double)yaw0, (double)pitch0);
    if (s_own && s_mode == 3) { s_turned += fabsf(turn(yaw - yaw0)) + fabsf(pitch - pitch0); s_yaw = turn(yaw + 3.14159265f); s_pitch = clamp(-pitch, -PITCH_MOST, PITCH_MOST); }
    else if (!s_own) { s_yaw = turn(yaw + 3.14159265f); s_pitch = clamp(-pitch, -PITCH_MOST, PITCH_MOST); }
    s_mode = 3; s_since = 0;
}

/* ---- the place of the eye --------------------------------------------------------------------------------------------------------- */
typedef struct { float x, v; } soft;
static float follow(soft* s, float to, float hz, float dt)          /* critically damped, exact for any step */
{
    const float w = 6.28318531f * hz, d = s->x - to, c = s->v + w * d, e = expf(-w * dt);
    s->x = to + (d + c * dt) * e;
    s->v = (s->v - w * c * dt) * e;
    return s->x;
}
/* His neck goes where his body takes it: ahead when he runs or aims, down when he crouches. The eye goes there too, but slowly, and without
 * the steps, but for a trace of them: then what he does with his hands is where the game has it, and the view is calm */
#define REACH 36.0f                                      /* cm the neck may be from above his feet: no further, there may be a wall */
#define LOWEST 25.0f
#define HIGHEST 178.0f
static struct {
    float yaw, pitch;                                    /* the picture's own */
    soft o[3]; int set;                                  /* the neck against the root, smoothed */
    float root[3];
    float neck[3], eye[3];                               /* where the picture has his neck; the eye */
    float shift[3];                                      /* what his upper body is moved by in the picture */
    uint32_t cole; int body, hide, gone;                 /* this frame's body: whose, a pose of its own, and without a head; gone: the camera is on its way through him, he is not drawn */
    float in, w;                                         /* 0 the game's camera .. 1 his eyes; eased */
    float clear;                                         /* how much of the way from above his feet to the eye is free */
    unsigned long long out_at;
    uint32_t frame;
} s_b;
static float s_speed;                                    /* along the ground, cm/s */
static int s_way;                                        /* FPR_*: how he goes (what his speed counts for) */
/* ---- what he feels ------------------------------------------------------------------------------------------------------------------ *
 * short soft kicks, all of them times the player's "View movement" (0 = a still view): a landing presses the eye down, a blow knocks the
 * view, running out of breath he breathes; none of it turns the horizon. Springs that always come back to nothing */
static struct { int on; float w, gone, by[3]; } s_hang;    /* he hangs by his hands; how much the eye goes by them now; s since they were not enough for it */
static int s_dives;                                      /* the game's word: the thunder drop has begun and is not over */
static struct { int on, mine, burst; float t, hit, soon, from; soft up; } s_drop;      /* the thunder drop: 1 he falls, 2 he has struck; the view is still ours to lead; s in it, since the strike, until it; how he looked before */
static void act_land(float fall);
static void act_frame(uint32_t cole, uint32_t gun, int state, int fresh, int on, float dt);
static struct {
    soft down, pitch, yaw;                               /* cm, radians */
    float fall;                                          /* the fastest he fell in this jump, cm/s */
    float hp, since_blow;                                /* his health at the last picture; s since the last blow that was felt */
    float effort, breath, quiet;                         /* 0 rested .. 1 out of breath; the breath's phase; s without anything done */
    uint32_t blows;
} s_feel;
static float along(const float v[3]) { return sqrtf(clamp(v[0] * v[0] + v[1] * v[1], 0.0f, 1e8f)); }
static float stick_far(void);
static uint32_t chance(void) { static uint32_t x = 0x2F6E2B1u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }       /* (our own: the game's stays as it is) */
static void kick(soft* s, float most, float hz) { s->v += most * 6.28318531f * hz * 2.71828f; }        /* goes as far as `most`, then back */
static struct { float from[3], age; int on, seen; } s_hit;     /* the last hit's place of origin */
void pc_fp_hit(uint32_t damage)
{
    float v[3];
    if (!pc_fp_on() || !ok(damage, 0x80u) || !read3(damage + 0x20u, v) || (v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f)) return;
    memcpy(s_hit.from, v, 12); s_hit.age = 0.0f; s_hit.on = s_hit.seen = 1;
}
static void feel(uint32_t cole, int state, float dt)
{
    static int was_air;
    float v[3] = { 0, 0, 0 };
    if (!read3(cole + C_SPEED, v)) v[0] = v[1] = v[2] = 0.0f;
    const float hp = RF(cole + C_HP);
    const int air = state == 7, there = s_b.in > 0.5f;
    if (air) s_feel.fall = fmaxf(s_feel.fall, -v[2]);
    else if (was_air) {
        const float f = clamp(s_feel.fall, 0.0f, 4000.0f);
        if (there && f > 250.0f && state != 13 && state != 14) { const float k = clamp((f - 250.0f) / 2400.0f, 0.0f, 1.0f); kick(&s_feel.down, -(2.0f + 13.0f * k), 2.1f); kick(&s_feel.pitch, -(0.006f + 0.055f * k), 2.4f); }
        if (s_log > 1) fprintf(stderr, "[first-person] on his feet again (state %d) after a fall of %.0f cm/s\n", state, (double)f);
        if (there) act_land(f);
        s_feel.fall = 0.0f;
    }
    was_air = air;
    s_feel.since_blow += dt; s_hit.age += dt;
    if (isfinite(hp) && s_feel.hp > 0.0f && hp < s_feel.hp - 0.5f && hp > 0.0f && s_feel.since_blow > 0.12f && there) {
        const float k = clamp((s_feel.hp - hp) / 40.0f, 0.35f, 1.0f) * (s_mode == 2 ? 0.4f : 1.0f);
        /* away from where it came: from the left the head goes to the right, from the front up, from behind down */
        float ahead = 1.0f, left = chance() & 1u ? 0.7f : -0.7f;
        if (s_hit.on && s_hit.age < 0.3f) {
            const float x = s_hit.from[0] - s_b.eye[0], y = s_hit.from[1] - s_b.eye[1], far_ = sqrtf(x * x + y * y);
            if (far_ > 10.0f && far_ < 1e6f) { const float cy = cosf(s_yaw), sy = sinf(s_yaw); ahead = (x * cy + y * sy) / far_; left = (y * cy - x * sy) / far_; }
            s_hit.on = 0;
        }
        kick(&s_feel.pitch, 0.030f * (ahead > 0.0f ? 0.35f + 0.65f * ahead : 0.9f * ahead) * k, 4.0f); kick(&s_feel.yaw, -0.034f * left * k, 4.0f); kick(&s_feel.down, -1.6f * k, 3.5f);
        if (s_log > 1) fprintf(stderr, "[first-person] hit from %.2f ahead, %.2f to the left\n", (double)ahead, (double)left);
        s_feel.since_blow = 0.0f; s_feel.blows++;
        if (s_log > 1) fprintf(stderr, "[first-person] a blow: %.0f of %.0f\n", (double)(s_feel.hp - hp), (double)s_feel.hp);
    }
    s_feel.hp = isfinite(hp) ? hp : 0.0f;
    follow(&s_feel.down, 0.0f, 2.1f, dt); follow(&s_feel.pitch, 0.0f, 3.0f, dt); follow(&s_feel.yaw, 0.0f, 4.0f, dt);
    s_feel.down.x = clamp(s_feel.down.x, -18.0f, 4.0f); s_feel.pitch.x = clamp(s_feel.pitch.x, -0.08f, 0.08f); s_feel.yaw.x = clamp(s_feel.yaw.x, -0.05f, 0.05f);
    s_feel.effort = clamp(s_feel.effort + (state == 2 && along(v) > 600.0f ? dt / 14.0f : -dt / 9.0f), 0.0f, 1.0f);
    s_feel.breath += dt * (0.24f + 0.36f * s_feel.effort); if (s_feel.breath > 1.0f) s_feel.breath -= 1.0f;
    const int busy = state != 0 || !there || stick_far() > 0.1f || fabsf(s_turned) > 0.0008f || ps3_ms_now() - s_touched < 120u || s_feel.since_blow < 4.0f;
    s_turned = 0.0f;
    s_feel.quiet = busy ? 0.0f : clamp(s_feel.quiet + dt, 0.0f, 1e6f);
}
static struct { int has; uint32_t cam, m[16]; float fov, near_; } s_kept;       /* the game's own camera */

/* he hangs by his hands (pc_fp_climb.h): how much, and where the eye is then */
static float hang_eye(uint32_t cole, int under, float eye[3])
{
    const uint32_t js = R32(cole + O_JOINTS); float l[3], r[3], n[3];
    if (!ok(js, 64u * 176u) || !isfinite(s_front) || !read3(js + 64u * (51u + 1u) + 0x30u, l) || !read3(js + 64u * (82u + 1u) + 0x30u, r) || !read3(js + 64u * (J_NECK + 1u) + 0x30u, n)) return 0.0f;
    const float w = fpl_eye(l, r, n, s_front, under, eye);
    return fine(eye, 3) ? w : 0.0f;
}
static void hangs(uint32_t cole, int state, int cls, float dt)
{
    float e[3]; const int was = s_hang.on;
    if ((state != 13 && state != 14) || cls == ON_WIRE) { s_hang.on = 0; s_hang.gone = 0.0f; }
    else {
        const float w = hang_eye(cole, cls == UNDER_WIRE, e);
        if (w > 0.3f) { s_hang.on = 1; s_hang.gone = 0.0f; }
        else if (w < 0.05f && state == 14 && s_mode != 2) { s_hang.gone += dt; if (s_hang.gone > 0.13f) s_hang.on = 0; }      /* (between two holds they are not enough for a moment; aiming one of them is away) */
    }
    if (s_log > 1 && was != s_hang.on) fprintf(stderr, "[first-person] %s by his hands (state %d, class %d)\n", s_hang.on ? "hangs" : "no more", state, cls);
}
static int place(struct ppu_context* ctx, uint32_t cole, float dt)
{
    const uint32_t joints = R32(cole + O_JOINTS);
    float root[3], neck[3];
    if (!ok(joints, 64u * 176u) || !read3(cole + O_WORLD + 0x30u, root) || !read3(joints + 64u * (J_HEAD + 1u) + 0x30u, neck)) return 0;
    float o[3], jump = 0.0f;
    for (int k = 0; k < 3; k++) { o[k] = neck[k] - root[k]; jump = fmaxf(jump, fabsf(root[k] - s_b.root[k])); }
    if (fabsf(o[0]) > 300.0f || fabsf(o[1]) > 300.0f || fabsf(o[2]) > 300.0f) return 0;     /* (his joints are of another place) */
    /* on his feet the eye stays near above them. Where he holds on to something he leans out half a metre to aim and to strike: there the eye goes with
     * his head, else his Amp comes through the view and his hands are beside it */
    static float held; static int held_on;               /* (a moment longer than the game says: on a bench's thin back it lets him hop off and on again twice a second) */
    if (s_state == 13 || s_state == 14) { held = 0.3f; held_on = s_on_class; } else held = fmaxf(held - dt, 0.0f);
    const int holds = held > 0.0f, by_wall = holds && held_on != ON_WIRE && held_on != UNDER_WIRE && isfinite(s_front);
    if (by_wall) {     /* and towards what he holds on to only a little: a front's ornaments are no wall to the feeler below */
        const float fx = cosf(s_front), fy = sinf(s_front), at_ = o[0] * fx + o[1] * fy, over = at_ - (held_on == ON_SCONCE ? 4.0f : 20.0f);
        if (over > 0.0f && over < 300.0f) { o[0] -= over * fx; o[1] -= over * fy; }
    }
    const float far_ = sqrtf(o[0] * o[0] + o[1] * o[1]), reach = holds ? 95.0f : REACH, k = far_ > reach ? reach / far_ : 1.0f;
    const float haste = holds ? 1.0f + 1.8f * clamp((far_ - 30.0f) / 25.0f, 0.0f, 1.0f) : 1.0f;
    float to[3] = { o[0] * k, o[1] * k, holds ? clamp(o[2], -160.0f, 290.0f) : clamp(o[2], LOWEST, HIGHEST) };      /* (he pulls himself up on a ledge: his head is 2.5 m above the place the game counts from) */
    {   /* he hangs by his hands: the eye goes to where they are, an arm's length off the wall. Not when he looks away from it, nor when he aims */
        float e[3]; const float w = holds && s_hang.on && s_mode != 2 ? hang_eye(cole, held_on == UNDER_WIRE, e) : 0.0f;
        s_hang.w += (w * (1.0f - fpl_ramp(fabsf(turn(s_yaw - s_front)), 1.2f, 1.7f)) - s_hang.w) * (1.0f - expf(-10.0f * dt));
        if (!(s_hang.w > 0.002f) || !(s_hang.w <= 1.0f)) s_hang.w = 0.0f;
        if (w > 0.0f) {
            e[0] -= root[0] + 5.9f * cosf(s_yaw); e[1] -= root[1] + 5.9f * sinf(s_yaw); e[2] -= root[2] + 6.5f;
            if (e[2] > o[2] + 4.0f) {                    /* is there room up there? (a balcony over him) */
                const float top[3] = { root[0] + e[0], root[1] + e[1], root[2] + e[2] + 21.0f }, f = clamp(pc_guns_way(ctx, cole, neck, top), 0.0f, 1.0f);
                if (f < 1.0f) e[2] = fmaxf(o[2], o[2] + f * (e[2] + 21.0f - o[2]) - 21.0f);
            }
            for (int a = 0; a < 3; a++) s_hang.by[a] = clamp(e[a] - to[a], -120.0f, 120.0f);
        }
        if (s_hang.w > 0.0f && fine(s_hang.by, 3)) for (int a = 0; a < 3; a++) to[a] += s_hang.w * s_hang.by[a];
    }
    const int deep = s_drop.on == 2 && s_drop.hit < 0.42f;      /* the thunder drop: down on one knee */
    if (deep) to[2] -= fmaxf(to[2] - 58.0f, 0.0f) * clamp(s_move, 0.0f, 1.0f);
    if (!s_b.set || jump > 300.0f) { for (int a = 0; a < 3; a++) s_b.o[a] = (soft){ to[a], 0.0f }; s_b.set = 1; }
    for (int a = 0; a < 3; a++) {
        const float hz = (a == 2 ? 1.2f : 1.0f) * haste, slow = follow(&s_b.o[a], to[a], a == 2 && s_drop.on ? deep ? 4.5f : 1.7f : hz + (2.3f - hz) * s_hang.w, dt);
        const float quick = clamp(0.3f * (to[a] - slow), -3.0f, 3.0f) * s_move;                     /* the steps are felt, no more */
        s_b.root[a] = root[a];
        s_b.neck[a] = root[a] + slow + quick;
    }
    const float up = 6.5f, ahead = 5.9f;                 /* from there to between his eyes; turned by yaw only: looking down the chest stays away */
    s_b.eye[0] = s_b.neck[0] + ahead * cosf(s_yaw); s_b.eye[1] = s_b.neck[1] + ahead * sinf(s_yaw); s_b.eye[2] = s_b.neck[2] + up;
    {   /* the landing's dip, and his breath: more of it when he has run */
        const float calm = clamp(1.0f - s_speed / 300.0f, 0.0f, 1.0f), z = (s_feel.down.x + (0.35f + 0.75f * s_feel.effort) * calm * sinf(6.28318531f * s_feel.breath)) * s_move;
        const float low = fmaxf(z, fminf(0.0f, root[2] + LOWEST - s_b.eye[2]));
        s_b.eye[2] += low; s_b.neck[2] += low;
    }
    if (!fine(s_b.eye, 3)) return 0;
    /* never into a wall: from above his feet, where he fits, to the eye and a hand's breadth on */
    const float mid[3] = { root[0], root[1], s_b.eye[2] }, way[2] = { s_b.eye[0] - root[0], s_b.eye[1] - root[1] };
    const float l = sqrtf(way[0] * way[0] + way[1] * way[1]);
    float open = 1.0f;
    if (l > 2.0f) {
        const float room = 13.0f, k2 = (l + room) / l, end[3] = { root[0] + way[0] * k2, root[1] + way[1] * k2, s_b.eye[2] };
        open = clamp((pc_guns_way(ctx, cole, mid, end) * (l + room) - room) / l, 0.0f, 1.0f);
    }
    s_b.clear = open < s_b.clear ? open : clamp(s_b.clear + 3.0f * dt, 0.0f, open);     /* back at once, out again softly */
    for (int a = 0; a < 2; a++) { const float back = way[a] * (1.0f - s_b.clear); s_b.eye[a] -= back; s_b.neck[a] -= back; }
    {   /* he hangs with his face at the wall: he leans back from it as far as his arms let him, else there is only stone before the eye */
        static soft lean;
        const float fx = cosf(s_front), fy = sinf(s_front);
        float want = 0.0f;
        for (int side = by_wall ? -1 : 2; side < 2; side++) {  /* ahead and to both sides of his face: he may hang at a corner */
            const float to2[3] = { s_b.eye[0] + 50.0f * fx - 22.0f * (float)side * fy, s_b.eye[1] + 50.0f * fy + 22.0f * (float)side * fx, s_b.eye[2] };
            want = fmaxf(want, clamp(32.0f - 50.0f * clamp(pc_guns_way(ctx, cole, s_b.eye, to2), 0.0f, 1.0f), 0.0f, 20.0f));
        }
        if (jump > 300.0f) lean = (soft){ 0.0f, 0.0f };
        if (s_log > 1 && by_wall) { static float said; said += dt; if (said > 1.0f) { said = 0.0f; fprintf(stderr, "[first-person] hangs (class %d): his neck %.0f %.0f %.0f from above his feet, %.2f of the way to it is free; from the wall it wants %.0f cm back, is at %.0f; front %.2f, view %.2f\n",
            s_on_class, (double)o[0], (double)o[1], (double)o[2], (double)open, (double)want, (double)lean.x, (double)s_front, (double)s_yaw); } }
        const float l_ = clamp(follow(&lean, want, 1.3f, dt), 0.0f, 22.0f);
        if (l_ > 0.05f && isfinite(fx + fy)) { s_b.eye[0] -= l_ * fx; s_b.eye[1] -= l_ * fy; s_b.neck[0] -= l_ * fx; s_b.neck[1] -= l_ * fy; }
    }
    for (int a = 0; a < 3; a++) s_b.shift[a] = s_b.neck[a] - neck[a];
    if (!fine(s_b.eye, 3) || !fine(s_b.shift, 3)) return 0;
    return 1;
}
/* ---- what he is doing -------------------------------------------------------------------------------------------------------------- *
 * the numbers are the game's own (its gun skill holds them). Most things are seen from his eyes; a few are made to be seen from outside, or
 * can only be read so: those go out to the game's camera, softly, and come back when they are over. A finisher or a stun that takes the
 * camera for itself needs no number: neither the free nor the aim camera runs then (may() sees that) */
static float s_outside;                                  /* s until it may go in again */
static int s_big;                                        /* the blow is one with the full meter: made to be seen from outside */
enum { ON_MELEE = 387, L_BLOW = 0x1A0, BLOW_BIG = 0x54 };                 /* the blows' own object; its running blow -> .. -> +0x80 what kind: 0x44 a finisher, 0x10 the strongest (0x3BD78) */
static uint32_t blow_kind(uint32_t gun)
{
    const uint32_t on = R32(gun + G_ON); if (!ok(on, 0x1C0u) || wc_class(R32(on)) != ON_MELEE) return 0;
    const uint32_t node = R32(on + L_BLOW), one = ok(node, 4u) ? R32(node) : 0u;
    return ok(one, 0x90u) ? R32(one + 0x80u) : 0u;
}
static int s_lies;                                       /* a stumble that threw him down, until he is up again */
static int lies(uint32_t cole)                           /* his neck hardly above his hips (upright 40 to 46 cm) */
{
    const uint32_t j = R32(cole + O_JOINTS); if (!ok(j, 64u * 176u)) return 0;
    const float up = RF(j + 64u * (J_NECK + 1u) + 0x38u) - RF(j + 64u * (J_PELVIS + 1u) + 0x38u);
    return isfinite(up) && up < 30.0f && up > -80.0f;
}
static int from_outside(int state, float since)
{
    if (state == 15 && s_big) return 1;
    switch (state) {
    case -1: case 28:                                    /* he is not there yet, or is put back */
    case 17:                                             /* dead */
    case 19: case 25:                                    /* a small game with the buttons; in a big one's claw */
    case 22: case 23: case 24: return 1;                 /* kneeling over somebody: he drains them, heals them, ties them up */
    case 1: return s_lies;                               /* a small stumble is only felt; thrown over he rolls on the ground for two seconds, his hips where the eye is */
    case 16: return since > 0.5f;                        /* knocked down for long */
    default: return 0;
    }
}
/* ---- walking ------------------------------------------------------------------------------------------------------------------------ *
 * The stick is read against the view by the game itself. Running he turns to where the stick points; aiming he faces the view and steps
 * sideways and back. From his eyes he does the second whenever the stick points away from ahead (patches.txt slot 43), and the first, which
 * is faster, else. Standing he turns after the view when it has gone far from his front */
enum { SLOT_SIDEWAYS = 43 };
static float s_stick, s_stick_way;                       /* how far; and which way: 0 ahead, left is positive */
static float stick_far(void) { return s_stick; }
static void walk(struct ppu_context* ctx, uint32_t cole, int state, float dt)
{
    static int turning, how = -1;
    if (how < 0) { how = (int)env("PS3_PC_FP_WALK", 1, 0, 2); if (how && !ppu_patch_lifted(SLOT_SIDEWAYS)) { how = 0; fprintf(stderr, "[first-person] this game module has no slot %d: he turns to where he walks\n", SLOT_SIDEWAYS); } }
    { float v[3]; const float to = read3(cole + C_SPEED, v) ? clamp(sqrtf(v[0] * v[0] + v[1] * v[1]), 0.0f, 5000.0f) : 0.0f; s_speed += (to - s_speed) * (1.0f - expf(-10.0f * dt)); }
    const uint32_t pad = R32(cole + C_PAD);
    const float x = RF(pad + 4u), y = RF(pad + 8u);
    s_stick = fabsf(x) < 2.0f && fabsf(y) < 2.0f ? sqrtf(x * x + y * y) : 0.0f;
    s_stick_way = s_stick > 0.05f ? atan2f(-x, y) : 0.0f;
    const int mine = s_b.in > 0.5f && s_own, on_foot = state == 0 || state == 2 || state == 3;
    if (!mine || !on_foot || s_stick < 0.1f) s_sideways = 0;
    else if (how == 2) s_sideways = 1;
    else s_sideways = fabsf(s_stick_way) > (s_sideways ? 0.79f : 0.96f);
    if (how) ppu_patch_set(SLOT_SIDEWAYS, s_sideways);
    if (s_log > 1) {
        static float at; static uint32_t said; at += dt;
        if (at > 0.25f && s_stick > 0.1f && said++ < 400u) {
            float v[3]; read3(cole + C_SPEED, v); at = 0.0f;
            fprintf(stderr, "[first-person] walk: stick %.2f way %.0f, state %d, sideways %d, speed %.0f cm/s, his front %.0f from the view\n", (double)s_stick, (double)(s_stick_way * 57.3f), state, s_sideways,
                    (double)sqrtf(v[0] * v[0] + v[1] * v[1]), (double)(turn(RF(cole + C_YAW) - s_yaw) * 57.3f));
        }
    }
    if (!mine || state != 0 || s_stick >= 0.1f) { turning = 0; return; }
    const float off = turn(s_yaw - RF(cole + C_YAW));
    if (!isfinite(off)) return;
    if (fabsf(off) > 1.05f) turning = 1;
    if (fabsf(off) < 0.26f) turning = 0;
    if (turning) call(ctx, FN_SET_YAW, cole, 0, turn(RF(cole + C_YAW) + clamp(off, -6.0f * dt, 6.0f * dt)));
}
/* He takes hold of something with his hands before him: the view comes round to it by itself, softly, so that he sees what he holds. Only until the
 * player looks elsewhere: from then on it is the player's again */
static void settle(uint32_t cole, int holds, int drains, float dt)
{
    static int had; static float left; static soft off, up;
    const uint32_t js = R32(cole + 0xF8u);
    if (holds) {
        const uint32_t l = js + 64u * (51u + 1u), r = js + 64u * (82u + 1u), n = js + 64u * (102u + 1u);
        const float low = ok(js, 64u * 110u) ? fminf(RF(l + 0x38u), RF(r + 0x38u)) - RF(n + 0x38u) : -1000.0f;
        holds = low > (had ? -45.0f : -25.0f);           /* (a ledge he stands on is no such thing) */
    }
    if (holds && !had) { left = 1.3f; off.x = turn(s_yaw - s_front); off.v = 0.0f; up.x = s_pitch; up.v = 0.0f; if (s_log > 1) fprintf(stderr, "[first-person] takes hold: the view is %.2f from it\n", (double)off.x); }
    /* and to what he draws current from, no further than that it is well in the picture; up and down stays the player's */
    static int drew; if (drains && drains != drew) { left = 1.1f; off.v = 0.0f; up.x = s_pitch; up.v = 0.0f; } drew = drains;
    had = holds;
    if (!(holds || drains) || !(left > 0.0f)) return;
    if (!s_own || s_mode != 1 || fabsf(s_turned) > 0.004f || !isfinite(s_front)) { left = 0.0f; return; }
    left -= dt;
    if (drains) { off.x = turn(s_yaw - s_front); follow(&off, clamp(off.x, -0.26f, 0.26f), 0.95f, dt); s_yaw = turn(s_front + off.x);
        if (drains == 2) { follow(&up, clamp(up.x, -0.95f, -0.55f), 0.95f, dt); s_pitch = clamp(up.x, -PITCH_MOST, PITCH_MOST); }      /* somebody lies before him: he looks down */
        return; }
    follow(&off, clamp(off.x, -0.12f, 0.12f), 0.95f, dt); follow(&up, clamp(up.x, 0.0f, 0.20f), 1.1f, dt);
    s_yaw = turn(s_front + off.x); s_pitch = clamp(up.x, -PITCH_MOST, PITCH_MOST);
}
/* The thunder drop: he turns to the ground with his whole weight behind the Amp. The view goes down with him, stays a moment where it struck, and comes
 * up again to where he looked; the player who moves it has it at once */
static int s_lands;                                      /* he is about to be on his feet */
static void drops(struct ppu_context* ctx, uint32_t cole, uint32_t gun, int state, float dt)
{
    const uint32_t how = state == 7 ? R32(gun + G_ON) : 0u; const int jumps = ok(how, 0x130u) && wc_class(R32(how)) == 408; const uint32_t kind = jumps ? R32(how + 0x120u) : 0u;
    if (state != 7) s_dives = 0;
    s_lands = 0;
    if (jumps && !s_dives && R32(how + 0x118u) == 4u) {   /* the jump's last part: it is about to catch something, or only to stand on the ground */
        float v[3], at[3];
        if (read3(cole + C_SPEED, v) && read3(cole + O_WORLD + 0x30u, at) && v[2] < -60.0f && v[2] > -6000.0f) {
            const float a[3] = { at[0], at[1], at[2] + 30.0f }, b[3] = { at[0] + 0.25f * v[0], at[1] + 0.25f * v[1], at[2] + 0.25f * v[2] - 25.0f };
            s_lands = pc_guns_way(ctx, cole, a, b) < 1.0f;
        }
    }
    const int falls = kind == 4u || kind == 8u || s_dives;      /* (its last tenth of a second the game's jump is of another kind) */
    s_drop.t += dt; s_drop.hit += dt;
    if (falls && s_drop.on != 1) {
        memset(&s_drop, 0, sizeof s_drop); s_drop.on = 1; s_drop.soon = 9.0f; s_drop.mine = s_b.in > 0.5f && s_own; s_drop.from = clamp(s_pitch, -0.25f, 0.12f); s_drop.up.x = s_pitch;
        if (s_log > 1) fprintf(stderr, "[first-person] thunder drop\n");
    } else if (falls) {
        float v[3], at[3];
        s_drop.soon = 9.0f; s_drop.hit = 0.0f;
        if (read3(cole + C_SPEED, v) && read3(cole + O_WORLD + 0x30u, at) && v[2] < -100.0f) {
            const float down = fminf(-v[2] * 0.3f + 60.0f, 3000.0f), a[3] = { at[0], at[1], at[2] + 30.0f }, b[3] = { at[0], at[1], at[2] - down }, f = pc_guns_way(ctx, cole, a, b);
            if (f < 1.0f) s_drop.soon = fmaxf(f * (down + 30.0f) - 30.0f, 0.0f) / -v[2] + 0.055f;      /* (the game sets him down three pictures later than the way and his speed say) */
        }
    } else if (s_drop.on == 1) {
        if (state != 7) { s_drop.on = 2; s_drop.hit = 0.0f; s_drop.burst = 1; if (s_log > 1) fprintf(stderr, "[first-person] thunder drop: down after %.2f s (state %d)\n", (double)s_drop.t, state); }
        else if (s_drop.hit > 0.12f) s_drop.on = 0;
    }
    if (s_drop.on == 2 && s_drop.hit > 1.3f) s_drop.on = 0;
    if (!s_drop.on) return;
    if (!s_own || s_mode == 2 || fabsf(s_turned) > 0.004f || !(s_b.in > 0.5f)) s_drop.mine = 0;
    if (!s_drop.mine) return;
    const float most = clamp(s_move, 0.0f, 1.0f), low = s_drop.from + (-1.02f - s_drop.from) * most, up = s_drop.on == 1 || s_drop.hit < 0.42f ? low : s_drop.from;
    follow(&s_drop.up, up, s_drop.on == 1 ? 1.7f : s_drop.hit < 0.42f ? 3.5f : 1.0f, dt);
    s_pitch = clamp(s_drop.up.x, -PITCH_MOST, PITCH_MOST);
}
/* Is there something in front of him that hands could take hold of? A wall, a ledge, a post: looked for from his hips to over his head, as far as he
 * gets in the next moment. Over a roof, in the open and coming down on a cable there is not, and then his hands stay down, whatever the game calls it */
static float s_wall;                                     /* s since there was one */
static void looks_ahead(struct ppu_context* ctx, uint32_t cole, int state, float dt)
{
    s_wall = fminf(s_wall + dt, 9.0f);
    if (state != 7) { if (state == 13 || state == 14) s_wall = 0.0f; return; }      /* (from hold to hold: the wall he comes from) */
    float v[3], at[3];
    if (!isfinite(s_front) || !read3(cole + C_SPEED, v) || !read3(cole + O_WORLD + 0x30u, at)) return;
    const float fx = cosf(s_front), fy = sinf(s_front), on = clamp(v[0] * fx + v[1] * fy, 0.0f, 900.0f), up = clamp(v[2], -900.0f, 900.0f) * 0.12f, reach = 85.0f + 0.16f * on;
    static const float kAt[7][2] = { { 165, 0 }, { 125, 0 }, { 205, 0 }, { 165, 14 }, { 165, -14 }, { 85, 0 }, { 235, 0 } };      /* cm over his feet, to the left */
    for (int i = 0; i < 7; i++) {
        const float a[3] = { at[0] - fy * kAt[i][1], at[1] + fx * kAt[i][1], at[2] + kAt[i][0] + up }, b[3] = { a[0] + fx * reach, a[1] + fy * reach, a[2] };
        if (pc_guns_way(ctx, cole, a, b) < 1.0f) { s_wall = 0.0f; return; }
    }
}
static void act_left(void);
void pc_fp_frame(struct ppu_context* ctx, uint32_t cole)
{
    if (!pc_fp_wanted() && !(s_b.in > 0.0f)) {
        act_left();
        s_gun = 0;                                       /* the game may free it now: nobody looks at it any more (issue 237) */
        s_drop.on = 0; s_dives = 0; s_hang.on = 0; s_hang.w = 0.0f; s_state = -1; s_state_for = 0.0f;      /* he may be anywhere when it is switched on again */
        if (s_sideways) { s_sideways = 0; ppu_patch_set(SLOT_SIDEWAYS, 0); }
        if (s_log > 1 && ok(cole, 0x2600u) && R32(cole) == VT_COLE) {        /* a test's log: what the game does by itself, to compare with */
            static int was = -1; static float since; since += clamp(RF(CLOCK), 0.0f, 0.1f);
            const uint32_t g = call(ctx, FN_SKILL, R32(cole + C_SKILLS), 406u, 0.0f); const int st = ok(g, 0x1180u) ? (int32_t)R32(g + G_STATE) : -1;
            if (st != was) { fprintf(stderr, "[third-person] state %d after %.2f s of %d\n", st, (double)since, was); was = st; since = 0.0f; }
        }
        return;
    }
    if (!ok(cole, 0x2600u) || R32(cole) != VT_COLE) { s_gun = 0; return; }
    const float dt = clamp(RF(CLOCK), 0.0f, 0.1f);
    const uint32_t gun = call(ctx, FN_SKILL, R32(cole + C_SKILLS), 406u, 0.0f);
    const int state = ok(gun, 0x1180u) ? (int32_t)R32(gun + G_STATE) : -1;
    s_gun = gun;
    const int fresh = state != s_state;
    if (fresh) {
        if (s_log > 1) fprintf(stderr, "[first-person] state %d after %.2f s of %d\n", state, (double)s_state_for, s_state);
        s_state = state; s_state_for = 0.0f;
    } else s_state_for += dt;
    if (state == 15) {
        const uint32_t blow = blow_kind(gun);
        if (blow & BLOW_BIG) s_big = 1;
        if (s_log > 1) { static uint32_t was; if (fresh || blow != was) fprintf(stderr, "[first-person] blow: flags %08X, %.2f s in, meter %d\n", blow, (double)s_state_for, (int)R32(cole + 0x1F48u)); was = blow; }
    } else s_big = 0;
    if (s_log > 1 && s_b.in > 0.5f) {                    /* the light the game sums up for him */
        static float was; static int left = 400; float c[7]; for (int k = 0; k < 7; k++) c[k] = RF(cole + 0x1E8Cu + 4u * (uint32_t)k); const float d = RF(cole + 0x1EA4u), e = RF(cole + 0x1EC0u), all = fabsf(c[0]) + fabsf(c[1]) + fabsf(c[2]);
        if (left > 0 && isfinite(all) && fabsf(all - was) > 0.25f * (was + 0.02f)) { left--; was = all; fprintf(stderr, "[first-person] his light: frame %u now %u, %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f\n", R32(cole + 0x1E88u), R32(R32(0x009A5508u) + 0x24u), (double)c[0], (double)c[1], (double)c[2],
            (double)c[3], (double)c[4], (double)c[5], (double)d, (double)RF(cole + 0x1EA8u), (double)RF(cole + 0x1EACu), (double)RF(cole + 0x1EB0u), (double)RF(cole + 0x1EB4u), (double)RF(cole + 0x1EB8u), (double)RF(cole + 0x1EBCu), (double)e); }
    }
    /* out until it is over and 0.3 s more, and 0.8 s in all: two of them in a row are one way out and back */
    static float out_for;
    s_lies = state == 1 && (s_lies || lies(cole));
    if (from_outside(state, s_state_for)) { out_for = s_outside > 0.0f ? out_for + dt : 0.0f; s_outside = fmaxf(0.3f, 0.8f - out_for); }
    else s_outside = clamp(s_outside - dt, 0.0f, 0.8f);
    /* what he holds on to: there the stick is read against the view, so "up" is up only while the view stays with the wall */
    const uint32_t on = state == 13 || state == 14 ? R32(gun + G_ON) : 0u;
    const int cls = ok(on, 0x40u) ? wc_class(R32(on)) : 0;
    s_hold = cls == ON_WALL || cls == ON_SCONCE ? 1.25f : cls == ON_POLE || cls == ON_LEDGE || cls == UNDER_WIRE ? 1.75f : 0.0f;
    s_front = RF(cole + C_YAW);
    if (s_log > 1 && cls != s_on_class) fprintf(stderr, "[first-person] on class %d (state %d)\n", cls, state);
    s_on_class = cls;
    settle(cole, cls != 0 && cls != ON_WIRE && cls != UNDER_WIRE, state == 21 ? 1 : state == 23 || state == 24 ? 2 : 0, dt);
    hangs(cole, state, cls, dt);
    drops(ctx, cole, gun, state, dt); looks_ahead(ctx, cole, state, dt);
    walk(ctx, cole, state, dt);
    feel(cole, state, dt);
    act_frame(cole, gun, state, fresh, cls, dt);
}
/* is it his to look? */
static int may(uint32_t cole, uint32_t cam)
{
    if (s_want <= 0 || s_noway > 20 || s_since > 2 || cam != R32(CAMERA_AT)) return 0;      /* (neither ran: a finisher's camera, a scene) */
    if (!ok(cole, 0x2600u) || R32(cole) != VT_COLE || vm_base[cole + O_OFF] || !(RF(cole + C_HP) > 0.0f)) return 0;
    return !(s_outside > 0.0f) && ps3_title_view_gameplay(ps3_ms_now()) != 0;
}
/* ---- the game shakes its camera ------------------------------------------------------------------------------------------------------ *
 * for an eye 5 m behind him: a blast turns that one by 20 degrees and back four times a second. His own eyes feel a jolt, a degree or so. Each shake is a
 * record in a list (+0x48, the next at +4) with its strength at +0x104: less of it while the picture is taken from his eyes */
enum { SHAKES_AT = 0x009AF450, SH_FIRST = 0x48, SH_NEXT = 4, SH_MUCH = 0x104, C_VIEW = 0x180, C_SEEN = 0x170 };
static struct { uint32_t n; struct { uint32_t at; float was, now; } of[32]; } s_less;
static uint32_t shakes(void) { const uint32_t m = R32(SHAKES_AT); return ok(m, 0x60u) ? m + SH_FIRST : 0u; }
static void shake_again(void)                            /* as the game has them; one that ended since may be another by now */
{
    uint32_t link = s_less.n ? shakes() : 0u;            /* (one that is not in the list any more is not looked at: its memory is somebody else's) */
    for (uint32_t k = 0; link && k < 64u; k++) {
        const uint32_t n = R32(link); if (!ok(n, 0x110u)) break;
        for (uint32_t i = 0; i < s_less.n; i++) if (s_less.of[i].at == n && RF(n + SH_MUCH) == s_less.of[i].now) WF(n + SH_MUCH, s_less.of[i].was);
        link = n + SH_NEXT;
    }
    s_less.n = 0;
}
static void shake_less(float to)
{
    shake_again();
    uint32_t link = shakes();
    for (uint32_t i = 0; link && i < 32u; i++) {
        const uint32_t n = R32(link); if (!ok(n, 0x110u)) break;
        const float was = RF(n + SH_MUCH); link = n + SH_NEXT;
        if (!(fabsf(was) < 1e6f)) continue;
        s_less.of[s_less.n].at = n; s_less.of[s_less.n].was = was; WF(n + SH_MUCH, was * to); s_less.of[s_less.n++].now = RF(n + SH_MUCH);
    }
}
/* how far the picture is off what he looks at: the angle, and the eye's way. The view's last column (its w) is the way ahead */
static int shaken(uint32_t cam, const float o[16], float* by, float* far_)
{
    float w[3], e[3], l = 0;
    for (uint32_t a = 0; a < 3; a++) { w[a] = RF(cam + C_VIEW + 16u * a + 12u); e[a] = RF(cam + C_SEEN + 4u * a) - o[12 + a]; l += w[a] * w[a]; }
    if (!fine(w, 3) || !fine(e, 3) || !(l > 1e-6f)) return 0;
    l = 1.0f / sqrtf(l); *by = acosf(clamp((w[0] * o[0] + w[1] * o[1] + w[2] * o[2]) * l, -1.0f, 1.0f)); *far_ = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
    return 1;
}
void pc_fp_put_back(struct ppu_context* ctx, uint32_t cam)
{
    shake_again();
    if (!s_kept.has) return;
    s_kept.has = 0;
    if (cam != s_kept.cam || !ok(cam, 0x400u)) return;
    set_matrix(ctx, cam, s_kept.m);
    call(ctx, FN_SET_FOV, cam, 0, s_kept.fov);
    call(ctx, FN_SET_NEAR, cam, 0, s_kept.near_);
}
/* The broad bright band the game draws behind the Amp in a blow is an object of its own on the Amp: a list (+0x344, next +0x34) of paths, each a ring
 * of the places it has been at (+0x10: how many). They are places of the Amp another player sees; from his eyes the current on his own Amp shows the
 * way it goes. Without places there is nothing to draw */
enum { VT_SWISH = 0x00948340, SWISH_PATHS = 0x344 };
static int no_swish(uint32_t o, int deep)
{
    int n = 0;
    for (uint32_t c = R32(o + O_CHILD), i = 0; ok(c, 0x350u) && i < 64u; c = R32(c + O_NEXT), i++) {
        if (R32(c) == VT_SWISH) {
            for (uint32_t p = R32(c + SWISH_PATHS), k = 0; ok(p, 0x38u) && k < 16u; p = R32(p + 0x34u), k++) if (R32(p + 0x10u)) { W32(p + 0x10u, 0); n++; }
            if (s_log > 1) { static int said; if (said < 2) { said++; fprintf(stderr, "[first-person] the band behind the Amp: %08X, %d deep\n", c, deep); } }
        }
        if (deep < 3) n += no_swish(c, deep + 1);
    }
    return n;
}
void pc_fp_eye(struct ppu_context* ctx, uint32_t cam, int after)
{
    static int live;
    if (!pc_fp_on()) return;
    if (after) {
        if (!live) { s_near_now = 10.0f; return; }
        s_kept.fov = RF(cam + C_FOV); s_kept.near_ = RF(cam + C_NEAR);
        const float w = ease(s_b.in);
        if (!(s_kept.fov > 0.05f && s_kept.fov < 3.0f) || !(s_kept.near_ > 0.1f)) return;
        /* rushing along the view opens a little: from 100 degrees across to 105 at most, 109 in the drop; aiming less */
        const float still_ = s_mode == 2 ? s_fov * (0.75f / 1.05f) : s_fov, mine = fminf(2.0f * atanf(tanf(0.5f * still_) * (1.0f + (s_mode == 2 ? 0.04f : 0.10f) * s_told.fast + 0.15f * fmaxf(s_told.fast - 1.0f, 0.0f))), 1.9f);
        static float zoom; if (!(zoom > 0.0f)) zoom = mine;
        zoom += (mine - zoom) * (1.0f - expf(-clamp(RF(CLOCK), 0.0f, 0.1f) * 14.0f)); if (isfinite(zoom)) s_up_now = zoom;
        /* the scope of his gun: the same picture, that many times nearer. (The game's own view behind him is that much nearer already) */
        const float near_ = s_mode == 2 ? pc_guns_zoom_now() : 1.0f, seen = near_ > 1.0f ? 2.0f * atanf(tanf(0.5f * zoom) / near_) : zoom;
        call(ctx, FN_SET_FOV, cam, 0, s_kept.fov + (seen - s_kept.fov) * w);
        s_near_now = s_kept.near_ + (s_near - s_kept.near_) * w;
        call(ctx, FN_SET_NEAR, cam, 0, s_near_now);
        /* (how much detail far away: the game's factor stays, made just now from its own field of view and the player's setting) */
        live = 0;
        return;
    }
    if (cam != R32(CAMERA_AT)) return;                   /* (another camera's update) */
    s_b.frame++;
    const uint32_t cole = R32(COLE_AT);
    const float dt = clamp(RF(CLOCK), 0.0f, 0.1f);
    if (s_since < 100) s_since++;
    if (s_log > 1) {
        static int was; const int is = may(cole, cam);
        if (is != was) fprintf(stderr, "[first-person] may %d: the camera's step %d pictures ago (%d), out for %.2f s, view %d, there %d, health %.0f, state %d, mode %08X\n", is, s_since, s_mode, (double)s_outside,
                               ps3_title_view_gameplay(ps3_ms_now()), !vm_base[cole + O_OFF], (double)RF(cole + C_HP), s_state, R32(cam + 0x318u));
        was = is;
    }
    { static int combo = -1; if (combo < 0) combo = (int)env("PS3_PC_FP_COMBO", 0.0f, 0.0f, 99.0f); if (combo > 0 && ok(cole, 0x2600u) && R32(cole) == VT_COLE) W32(cole + 0x1F48u, (uint32_t)combo); }      /* tests: the melee meter stays so full */
    const int in = may(cole, cam), cut = R32(cam + C_CUT) != 0u;
    live = 0; s_b.body = s_b.hide = 0;
    const int before = s_b.in > 0.0f;
    if (cut) s_b.in = in ? 1.0f : 0.0f;
    else s_b.in = clamp(s_b.in + (in ? dt / 0.35f : -dt / 0.30f), 0.0f, 1.0f);
    if (!in && (s_state == 1 || s_state == 16)) s_b.in = 0.0f;      /* blown over: seen from outside at once, the way out led right through his back */
    if (ps3_title_view_gameplay(ps3_ms_now()) == 0 && !(s_hit.seen && s_hit.age < 0.6f)) s_b.in = 0.0f;   /* a scene: its own camera at once; not when a blow just knocked him over: he feels it, then we see him fly */
    if (!(s_b.in > 0.0f) || !ok(cole, 0x2600u) || !place(ctx, cole, dt)) {
        fpr_stop(&s_rush); s_told.fast = 0.0f;
        s_b.in = 0.0f; s_b.set = 0; s_own = 0; s_inside = 0; s_ends = 1; g_pc_fx_near = 0.0f;      /* (g_pc_fp_body: pc_fp_walk, when the pictures on their way are drawn) */
        return;
    }
    if (cut) fpr_cut(&s_rush);
    fpr_step(&s_rush, s_b.eye, s_drop.on == 1 ? FPR_DROP : s_drop.on == 2 ? FPR_STRUCK : s_way, s_mode == 2, dt);
    g_pc_fx_near = s_dim * s_b.in;                           /* the game's flashes are made for an eye 5 m away: at arm's length they are a white screen */
    uint32_t m[16]; float g[16];
    for (uint32_t i = 0; i < 16; i++) { m[i] = R32(cam + C_MATRIX + 4u * i); memcpy(&g[i], &m[i], 4); }
    if (!fine(g, 15)) return;
    memcpy(s_kept.m, m, sizeof m); s_kept.cam = cam; s_kept.has = 1;
    const float w = ease(s_b.in);
    const float gy = atan2f(g[1], g[0]), gp = asinf(clamp(g[2], -1.0f, 1.0f));
    if (s_log && (!before || s_b.frame % 240u == 0u))
        fprintf(stderr, "[first-person] %s: the game's camera looks %.3f %.3f, mine %.3f %.3f (step %d); eye %.0f %.0f %.0f, his neck moved by %.0f %.0f %.0f, root %.0f %.0f %.0f\n", before ? "in" : "goes in", (double)gy, (double)gp,
                (double)s_yaw, (double)s_pitch, s_mode, (double)s_b.eye[0], (double)s_b.eye[1], (double)s_b.eye[2], (double)s_b.shift[0], (double)s_b.shift[1], (double)s_b.shift[2], (double)s_b.root[0], (double)s_b.root[1], (double)s_b.root[2]);
    s_own = 1;
    const float hit = s_drop.on == 2 ? 0.016f * expf(-s_drop.hit / 0.11f) * s_move : 0.0f;      /* the ground shakes with it, not for long */
    float air[2]; fpr_shiver(&s_rush, air); { const float a = s_felt * s_move; air[0] *= a; air[1] *= a; }
    const float yaw = gy + turn(s_yaw + (s_feel.yaw.x * s_move + air[0] + 0.6f * hit * sinf(83.0f * s_drop.hit)) - gy) * w, pitch = clamp(gp + (s_pitch + s_feel.pitch.x * s_move + air[1] + hit * sinf(112.0f * s_drop.hit) - gp) * w, -1.45f, 1.45f);
    const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    const float lean = s_rush.lean * s_felt * s_move * w, cl = cosf(lean), sl = sinf(lean);      /* (to the left: the top of his head goes there) */
    { const float f = clamp(s_rush.fast * s_felt * w, 0.0f, FPR_MOST), l = fpr_speed(&s_rush); if (dt > 1e-4f) s_told.alive++;
      if (!fine(s_rush.go, 3) || !(f >= 0.0f)) { fpr_stop(&s_rush); s_told.fast = 0.0f; }
      else { memcpy(s_told.go, s_rush.go, 12); s_told.side = l > 100.0f ? clamp((s_rush.go[0] * sy - s_rush.go[1] * cy) / l, -1.0f, 1.0f) : 0.0f; s_told.fast = f; } }
    const float o[16] = { cp * cy, cp * sy, sp, 0, -sy * cl + sp * cy * sl, cy * cl + sp * sy * sl, -cp * sl, 0, -sp * cy * cl - sy * sl, -sp * sy * cl + cy * sl, cp * cl, 0,
                          g[12] + (s_b.eye[0] - g[12]) * w, g[13] + (s_b.eye[1] - g[13]) * w, g[14] + (s_b.eye[2] - g[14]) * w, 0 };
    if (!fine(o, 16)) { s_kept.has = 0; return; }
    if (s_fp_ours && s_b.in > 0.3f) (void)no_swish(cole, 0);
    const float away[3] = { o[12] - s_b.neck[0], o[13] - s_b.neck[1], o[14] - s_b.neck[2] };
    s_b.cole = cole; s_b.yaw = yaw; s_b.pitch = pitch;
    s_b.hide = away[0] * away[0] + away[1] * away[1] + away[2] * away[2] < 35.0f * 35.0f;
    s_inside = s_b.hide; s_b.body = 1; s_b.w = w;
    /* on the way between his eyes and the camera behind him it goes through his neck and what he has on his back: nothing of him for these two or three pictures */
    { const float l[3] = { o[12] - s_b.eye[0], o[13] - s_b.eye[1], o[14] - s_b.eye[2] }, far_ = l[0] * l[0] + l[1] * l[1] + l[2] * l[2]; const int on_way = w < 0.999f && far_ > 9.0f * 9.0f;
      s_b.gone = on_way && far_ < 78.0f * 78.0f;
      if (s_mode == 2 && w >= 0.999f && pc_guns_zoom_now() > 1.3f) s_b.gone = 1;      /* (the scope is at his eye: the gun and his hands are round it, not in it) */
      if (on_way && !s_b.gone) s_b.body = 0; }           /* and from there on the game's own pose, whole: it leaves out the triangles that look away in that one */
    /* the camera behind him, which nobody sees, may be pushed into him by a wall: then the game draws him as a ghost */
    if (ok(s_free, 0x300u) && vm_base[s_free + D_GHOST]) call(ctx, FN_GHOST, s_free, 0, 0.0f);
    memcpy(m, o, sizeof m); m[3] = s_kept.m[3]; m[7] = s_kept.m[7]; m[11] = s_kept.m[11]; m[15] = s_kept.m[15];
    set_matrix(ctx, cam, m);
    float by, far_;
    if (R32(shakes()) && shaken(cam, o, &by, &far_) && (by > 1e-3f || far_ > 0.1f)) {
        /* of a small one a third is left, of the largest never more than 1.3 degrees and 2 cm */
        const float a = 0.35f * by, b = 0.35f * far_, to = s_move * fminf(by > 1e-3f ? a / (1.0f + a / 0.023f) / by : 1.0f, far_ > 0.1f ? b / (1.0f + b / 2.0f) / far_ : 1.0f);
        shake_less(1.0f + (to - 1.0f) * w); set_matrix(ctx, cam, m);
        if (s_log > 1) { static unsigned said; static float most, left; float n = 0, d = 0; (void)shaken(cam, o, &n, &d); if (by > most) most = by; if (n > left) left = n;
            if (said++ < 40u || said % 200u == 0) { fprintf(stderr, "[first-person] the game shakes the view by %.2f degrees and %.1f cm: %.2f and %.1f are left (most so far %.1f, left %.2f)\n", (double)(by * 57.2958f), (double)far_, (double)(n * 57.2958f), (double)d, (double)(most * 57.2958f), (double)(left * 57.2958f)); } }
    }
    live = 1;
}

/* ---- the second pose --------------------------------------------------------------------------------------------------------------- *
 * Only for the picture: a copy of his joints' matrices with the head drawn to the neck and the upper body moved with the eye. The last 16
 * of them; a list on its way to the graphics card finds the one that was made from the pose it names */
volatile int g_pc_fp_body;
#define PARTS 5                                          /* himself, and what hangs on him with joints of its own (the Amp) */
static struct { volatile uint32_t of, seq; uint32_t frame, n; int gun, over; float eye[3], close; const float* ram; struct { uint32_t of, row, bones, ea; int arm; } part[PARTS]; } s_ring[PC_SKIN_PLACES];      /* ea: the palette the game's pose came from */
static uint32_t s_seq;
static struct { uint32_t rig; uint32_t bones; float w[PC_SKIN_PLACE_BONES], rest[PC_SKIN_PLACE_BONES][12]; uint8_t arm[PC_SKIN_PLACE_BONES]; } s_rig;      /* rest: where each joint stands as he was modelled; arm: 1 2 3 the left upper arm, forearm, hand; 5 6 7 the right */
static const uint16_t kArm[2][3] = { { 40, 41, 46 }, { 71, 72, 77 } };
static int rig_read(uint32_t cole, uint32_t bones)       /* how much of the shift each joint takes: by its nearest ancestor on the spine */
{
    const uint32_t rig = R32(R32(R32(cole + O_ANIM) + 0x614u) + 0x14u);       /* (the pose job's, as inf2_pose_rate.c finds it) */
    if (rig == s_rig.rig && bones == s_rig.bones) return 1;
    if (bones <= J_HEAD_LAST || bones > PC_SKIN_PLACE_BONES || !ok(rig, 0x40u) || R16(rig + 2u) != bones) return 0;
    const uint32_t par = rig + 0x12u + R16(rig + 0x12u);
    s_rig.rig = 0;                                       /* (until it is whole) */
    for (uint32_t j = 0; j < bones; j++) {
        float w = 0.0f;
        int32_t a = (int32_t)j;
        for (int k = 0; k < 64 && a >= 0; k++) {
            if (a == J_CHEST) { w = 1.0f; break; }
            if (a == J_WAIST) { w = 0.55f; break; }
            if (a == J_BELLY) { w = 0.25f; break; }
            if (a == J_PELVIS) break;
            a = (int16_t)R16(par + 2u * (uint32_t)a);
        }
        s_rig.w[j] = w;
        uint8_t part = 0;
        a = (int32_t)j;
        for (int k = 0; k < 64 && a >= 0 && !part; k++) {
            for (int side = 0; side < 2 && !part; side++) for (int p = 2; p >= 0; p--) if (a == kArm[side][p]) { part = (uint8_t)(4 * side + p + 1); break; }
            a = (int16_t)R16(par + 2u * (uint32_t)a);
        }
        s_rig.arm[j] = part;
    }
    if (s_rig.w[J_HEAD] != 1.0f) {                       /* not the skeleton we know: third person */
        static uint32_t said;
        if (said != rig && s_log) {
            said = rig; fprintf(stderr, "[first-person] a body I do not know: rig %08X, %u joints, %u posed, parents at +%X; the head hangs on", rig, R16(rig), bones, par - rig);
            for (int32_t a = J_HEAD, k = 0; k < 12 && a >= 0; k++) { a = (int16_t)R16(par + 2u * (uint32_t)a); fprintf(stderr, " %d", a); }
            fprintf(stderr, "\n");
        }
        return 0;
    }
    /* a row of the palette is (the joint in the world) x (the inverse of its place in the rest pose): with the rest pose the picture's own pose
     * says where a joint is. The game's list of joints is of another moment while he moves: arms led by it were stretched */
    const uint32_t ib = R32(rig + 0x24u);
    if (!ok(ib, 48u * bones)) return 0;
    for (uint32_t j = 0; j < bones; j++) {
        fph_mat m, r; for (uint32_t i = 0; i < 12u; i++) m.m[i] = RF(ib + 48u * j + 4u * i);
        if (!fine(m.m, 12) || !fph_inv(&m, &r) || !fine(r.m, 12)) memset(&r, 0, sizeof r);
        memcpy(s_rig.rest[j], r.m, 48);
    }
    s_rig.rig = rig; s_rig.bones = bones;
    return 1;
}
static fph_mat drawn(const float* pal, uint32_t j)       /* joint j of a palette, in the world */
{
    fph_mat a, b; memcpy(a.m, pal + 12u * j, 48); memcpy(b.m, s_rig.rest[j], 48);
    return fph_mul(&a, &b);
}
/* PS3_PC_FP_DUMP=<file>: every pose of the picture, the game's own and what was made of it, for the test that measures the skin (work/hands/deep.py) */
static void dump(const float* own, const float* made, uint32_t bones);
static void dump_part(uint32_t pin, const float* own, const float* made, uint32_t bones);
/* the Amp against his right palm, when he holds it: cm and turns, in the palm's own space */
static const fph_mat kAmpGrip = { { 0.4034f, -0.0013f, 0.9150f, -6.3253f,  -0.0474f, -0.9987f, 0.0195f, 4.1454f,  0.9138f, -0.0513f, -0.4030f, -23.2077f } };
/* ---- his arms ----------------------------------------------------------------------------------------------------------------------- */
/* His arms reach further than his body keeps from a wall: they, what they hold and the current on them are drawn on the same lines from the eye, only
 * nearer and as much smaller. It looks the same and nothing stands in front of them. Not when the hands are the game's: those hold on to something */
static float s_by = 1.0f; static float s_away[3];        /* how near his arms are drawn; and how much further from the eye than they are, in the world */
/* Standing and walking his body comes round to where he looks. On a cable and in the air the game holds it to the way he goes: who looks back there would see
 * his own shoulder and the inside of his jacket. So the body in the picture is never further from the view than this: the rest it is turned along, all of it */
#define BODY_MOST 1.12f
static float body_turn(const float* p, float dt)
{
    static float by;
    const fph_mat l = drawn(p, 40), r = drawn(p, 71); const float x = r.m[3] - l.m[3], y = r.m[7] - l.m[7];
    /* less when he looks far down: he sees himself from the chest to the feet, and a shoulder would be in the way there (on a cable his feet stay on it) */
    const float most = BODY_MOST - (BODY_MOST - 0.40f) * (s_fp_state == 13 || s_fp_state == 14 ? 0.0f : fpl_ramp(-s_pitch, 0.75f, 1.20f));
    float to = 0.0f, off = 0.0f; int sure = 0;
    if (s_fp_ours && s_b.w > 0.0f) { if (x * x + y * y > 25.0f) { off = turn(s_yaw - atan2f(x, -y)); to = off - clamp(off, -most, most); sure = 1; } else to = by; }
    if (!isfinite(to) || !isfinite(by) || !isfinite(off)) by = to = off = 0.0f;
    by = turn(by + turn(to - by) * (1.0f - expf(-16.0f * dt)));     /* (from one side to the other it goes round behind him) */
    if (sure) { const float seen = turn(off - by), lim = most + 0.2f; if (fabsf(seen) > lim) by = turn(off - clamp(seen, -lim, lim)); }      /* the game turns him round in one picture where he lands: not through the view after it */
    if (to == 0.0f && fabsf(by) < 0.002f) by = 0.0f;
    return turn(by * s_b.w);
}
/* In a blow and a dive the game's body spins and doubles up: made to be seen from outside. The eye does not go along, so his chest would pass right
 * before it. Then he stays upright under the eye, his chest to where he looks */
static float s_along;                                    /* he holds on to something: how far all of him comes along with the eye, not his chest and arms only */
static void chest_steady(const float* p, const float at[3], float dt)
{
    /* the eye keeps off the wall and his real head may be half a metre before it: with his hips where the game has them the eye would be inside his back */
    { const float all = (s_fp_state == 13 || s_fp_state == 14) && !s_fp_ours ? 1.0f : 0.0f; s_along += (all - s_along) * (1.0f - expf(-14.0f * dt)); if (!(s_along > 0.002f)) s_along = 0.0f; }
    /* on guard after a blow and while he aims he stands bent, a leg and a hip forward; on a cable he rides crouched, his body along it wherever he looks; in the
     * air and where he lands it is thrown about: the same */
    static int bent;                                     /* and whenever his back is far from upright: he crouches flat for two seconds after a long fall */
    { const fph_mat n = drawn(p, J_NECK), h = drawn(p, J_PELVIS); const float x = n.m[3] - h.m[3], y = n.m[7] - h.m[7], z = n.m[11] - h.m[11], l = sqrtf(x * x + y * y + z * z);
      if (l > 5.0f) bent = z < (bent ? 0.90f : 0.82f) * l; }
    const float to = s_fp_state == 15 || s_fp_state == 5 || (s_fp_ours && (bent || s_fp_state == 1 || s_fp_state == 3 || (s_fp_state >= 7 && s_fp_state <= 14) || s_fp_state == 21)) ? 1.0f : 0.0f;
    s_chest.much += (to - s_chest.much) * (1.0f - expf(-(to > 0.0f ? 16.0f : 6.0f) * dt)); s_chest.on = 0;
    const float round_ = body_turn(p, dt), c = cosf(round_), s = sinf(round_);
    const float much = s_chest.now = s_chest.much * s_b.w;
    if (!(much > 0.004f)) {
        s_chest.now = 0.0f; if (round_ == 0.0f) return;
        const float m[12] = { c, -s, 0, at[0] - c * at[0] + s * at[1], s, c, 0, at[1] - s * at[0] - c * at[1], 0, 0, 1, 0 };
        memcpy(s_chest.m.m, m, 48); s_chest.on = fine(m, 12); return;
    }
    const fph_mat l = drawn(p, 40), r = drawn(p, 71), n = drawn(p, J_NECK), h = drawn(p, J_PELVIS);
    float x[3], u[3], f[3];
    for (int a = 0; a < 3; a++) { x[a] = r.m[4 * a + 3] - l.m[4 * a + 3]; u[a] = n.m[4 * a + 3] - h.m[4 * a + 3]; }
    { const float x0 = x[0], u0 = u[0]; x[0] = c * x0 - s * x[1]; x[1] = s * x0 + c * x[1]; u[0] = c * u0 - s * u[1]; u[1] = s * u0 + c * u[1]; }
    if (!(fpa_unit(x) > 5.0f)) return;
    const float in = u[0] * x[0] + u[1] * x[1] + u[2] * x[2]; for (int a = 0; a < 3; a++) u[a] -= x[a] * in;
    if (!(fpa_unit(u) > 5.0f)) return;
    fpa_cross(f, u, x);
    const float cy = cosf(s_yaw), sy = sinf(s_yaw), lean = 0.12f, k = 1.0f / sqrtf(1.0f + lean * lean);
    const float x1[3] = { sy, -cy, 0.0f }, u1[3] = { lean * k * cy, lean * k * sy, k }; float f1[3]; fpa_cross(f1, u1, x1);
    fpa_rot m; for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) m.r[3 * a + b] = x1[a] * x[b] + u1[a] * u[b] + f1[a] * f[b];
    if (much < 0.999f) m = fpa_part(&m, much);
    if (round_ != 0.0f) { const fpa_rot o = m; for (int a = 0; a < 3; a++) { m.r[3 * a] = o.r[3 * a] * c + o.r[3 * a + 1] * s; m.r[3 * a + 1] = o.r[3 * a + 1] * c - o.r[3 * a] * s; } }
    /* and the neck where it is on one who stands: under the eye and a little behind it, however he has doubled up */
    const float hang[3] = { s_b.neck[0] - 5.5f * cy, s_b.neck[1] - 5.5f * sy, s_b.neck[2] - 11.7f }; float by[3], to_[3]; fpa_turn(by, &m, at);
    for (int a = 0; a < 3; a++) to_[a] = at[a] + (hang[a] - at[a]) * much;
    for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) s_chest.m.m[4 * a + b] = m.r[3 * a + b]; s_chest.m.m[4 * a + 3] = to_[a] - by[a]; }
    s_chest.on = fine(s_chest.m.m, 12);
}
static float s_sit[3], s_lean = 1.0f;                    /* in the world; how much of it is a lean from his hips: the rest is all of him (his shirt would gape) */
static void with_chest(float* row, float w, const float shift[3])
{
    const float spine = w;                               /* (his legs stay when he leans back) */
    w += (1.0f - w) * s_along * s_b.w;
    if (s_chest.on) w += (1.0f - w) * s_chest.now;
    if (w > 0.0f) for (int a = 0; a < 3; a++) row[4 * a + 3] += w * shift[a];
    if (s_chest.on) {                                    /* all of him turns as one piece, on the way there and back too: nothing can twist or tear */
        fph_mat was; memcpy(was.m, row, 48); const fph_mat now = fph_mul(&s_chest.m, &was); memcpy(row, now.m, 48);
    }
    for (int a = 0; a < 3; a++) row[4 * a + 3] += (1.0f + (spine - 1.0f) * s_lean) * s_sit[a];
}
/* Who looks far down sees his chest and never his own neck: his head bends out over it. Here the eye stays where it is and he leans back from his hips, as far
 * as his collar (10 cm before his neck) needs to stay under the picture's lower edge: 6 cm at 100 degrees across, 11 at 120, more where a landing or a blow
 * brings his neck forward */
static void sit_back(const float neck[3], const float shift[3])
{
    const float past = clamp(0.5f * s_up_now - s_b.pitch - 1.5707963f, -1.2f, 0.9f), c = cosf(s_b.yaw), n = sinf(s_b.yaw);     /* so far behind straight down looks the lower edge */
    float at[12] = { 1, 0, 0, neck[0], 0, 1, 0, neck[1], 0, 0, 1, neck[2] };
    memset(s_sit, 0, sizeof s_sit); with_chest(at, 1.0f, shift);
    const float ahead = (at[3] - s_b.eye[0]) * c + (at[7] - s_b.eye[1]) * n, under = clamp(s_b.eye[2] - at[11], 15.0f, 35.0f);
    const float by = clamp(ahead + 10.0f + under * tanf(past), 0.0f, 16.0f) * clamp(s_b.w, 0.0f, 1.0f);
    s_sit[0] = -by * c; s_sit[1] = -by * n; s_lean = by > 7.0f ? 7.0f / by : 1.0f;
    if (!fine(s_sit, 3) || s_sit_on < 0.5f) memset(s_sit, 0, sizeof s_sit);
}
/* On a ledge the game has him crouch against the wall, a foot beside his hands: from his eyes that is a shoe before his face. There his legs hang, each
 * turned down round its hip as one piece until the foot is well under it */
static const uint16_t kLeg[2][3] = { { 14, 23, 17 }, { 24, 33, 27 } };      /* the thigh, the last joint below it, the ball of the foot */
static void legs_down(float* q, uint32_t bones, float dt)
{
    static float by[2];
    const int on = (s_fp_state == 13 || s_fp_state == 14) && (s_on_class == ON_LEDGE || s_on_class == ON_WALL);
    if (bones <= kLeg[1][1]) return;
    for (int i = 0; i < 2; i++) {
        const fph_mat hip = drawn(q, kLeg[i][0]), foot = drawn(q, kLeg[i][2]);
        const float d[3] = { foot.m[3] - hip.m[3], foot.m[7] - hip.m[7], foot.m[11] - hip.m[11] }, l = sqrtf(d[0] * d[0] + d[1] * d[1]);
        const float up = atan2f(d[2], l > 1e-3f ? l : 1e-3f), low = -0.95f, to = on && l > 4.0f && up > low ? (up - low) * 0.88f : 0.0f;
        by[i] += (to - by[i]) * (1.0f - expf(-(on ? 12.0f : 4.0f) * dt));      /* (from one hold to the next they stay low) */
        const float a = by[i] * s_b.w;
        if (!isfinite(a) || !(l > 1e-3f)) { by[i] = 0.0f; continue; }
        if (!(a > 0.002f)) continue;
        /* round the level line across the way from the hip to the foot */
        const float x[3] = { d[1] / l, -d[0] / l, 0.0f }, c = cosf(-a), s = sinf(-a), k = 1.0f - c;
        fph_mat m = { { c + x[0] * x[0] * k, x[0] * x[1] * k, x[1] * s, 0,  x[0] * x[1] * k, c + x[1] * x[1] * k, -x[0] * s, 0,  -x[1] * s, x[0] * s, c, 0 } };
        for (int r = 0; r < 3; r++) m.m[4 * r + 3] = hip.m[4 * r + 3] - (m.m[4 * r] * hip.m[3] + m.m[4 * r + 1] * hip.m[7] + m.m[4 * r + 2] * hip.m[11]);
        if (!fine(m.m, 12)) continue;
        for (uint32_t j = kLeg[i][0]; j <= kLeg[i][1]; j++) { fph_mat was; memcpy(was.m, q + 12u * j, 48); was = fph_mul(&m, &was); memcpy(q + 12u * j, was.m, 48); }
    }
}
static pc_fp_sparks s_sparks; volatile uint32_t g_pc_fp_shell;
static float close_by(void) { return s_by; }
static void from_eye(const float w[3], float o[3])       /* right, up, ahead */
{
    const float cy = cosf(s_b.yaw), sy = sinf(s_b.yaw), cp = cosf(s_b.pitch), si = sinf(s_b.pitch), d[3] = { w[0] - s_b.eye[0], w[1] - s_b.eye[1], w[2] - s_b.eye[2] };
    o[0] = d[0] * sy - d[1] * cy; o[1] = -d[0] * si * cy - d[1] * si * sy + d[2] * cp; o[2] = d[0] * cp * cy + d[1] * cp * sy + d[2] * si;
}
static void nearer(float* rows, uint32_t n)
{
    if (!(s_by < 0.999f)) return;
    for (uint32_t j = 0; j < n; j++) for (int a = 0; a < 3; a++) {
        float* const r = rows + 12u * j + 4 * a;
        r[0] *= s_by; r[1] *= s_by; r[2] *= s_by; r[3] = s_b.eye[a] + (r[3] - s_b.eye[a]) * s_by;
    }
}
/* how near: where the camera's near plane would cut through an arm in sight, the lines stay longer (at 1 it is where it really is) */
static int cut_open(const float a[3], const float b[3], float thick, float d)
{
    if ((a[2] - d) * (b[2] - d) > 0.0f) return 0;
    const float u = (d - a[2]) / (fabsf(b[2] - a[2]) > 1e-3f ? b[2] - a[2] : 1e-3f), x = a[0] + (b[0] - a[0]) * u, y = a[1] + (b[1] - a[1]) * u;
    return fabsf(x) < 1.35f * d + thick && fabsf(y) < 0.75f * d + thick;
}
typedef struct { float a[3], b[3], thick; } bar;
static float not_cut(const bar* of, int n, float k)
{
    for (; k < 1.0f; k += 0.05f) { int any = 0; for (int i = 0; i < n && !any; i++) any = cut_open(of[i].a, of[i].b, of[i].thick, s_near_now / k); if (!any) return k; }
    return 1.0f;
}
#include "pc_fp_act.inc"
/* the gun's parts in the pose q, on the hand's row as it is there. say: and tell where it is (before anything goes nearer) */
static int gun_parts(float* q, uint32_t bones, int say)
{
    if (bones != g_pc_gun_bones || bones <= kGunJoint[PC_GUN_PART_GUN]) return 0;
    float rows[PC_GUN_PARTS][12];
    pc_gun_move still; memset(&still, 0, sizeof still);
    const int ours = s_act.p.clip >= 0 && s_act.p.gun;
    if (!pc_gun_model_rows(s_act.p.which, q + 12u * PC_GUN_HAND, ours ? &s_act.p.move : &s_act.shot, rows, 0)) return 0;
    for (int k = 0; k < PC_GUN_PARTS; k++) if (k != PC_GUN_PART_HOLSTER) memcpy(q + 12u * kGunJoint[k], rows[k], 48);
    if (say && ours) pc_guns_lead_muzzle(s_act.muzzle, s_act.way, s_act.frame);
    return 1;
}
/* PS3_PC_FP_LOG: where the body's own pose goes: walks without one (why), with one; pieces asked for, not his, shadows, drawn from it */
static volatile uint32_t s_n[8];
enum { N_OFF, N_NOW, N_RIG, N_MADE, N_ASKED, N_SHADOW, N_OTHER, N_DRAWN };
static void count_say(void)
{
    static unsigned long long at; const unsigned long long now = ps3_ms_now();
    if (!s_log || now - at < 2000u) return;
    at = now;
    if (s_n[N_MADE] + s_n[N_NOW] + s_n[N_RIG]) fprintf(stderr, "[first-person] body: %u walks off, %u without his pose, %u not his rig, %u made | pieces %u asked, %u shadows, %u others', %u drawn from it\n", s_n[0], s_n[1], s_n[2], s_n[3], s_n[4], s_n[5], s_n[6], s_n[7]);
    for (int i = 0; i < 8; i++) s_n[i] = 0;
}
/* The game leaves out what it thinks is not in the view, and it has the Amp behind the eye. Bit 0x10 of a draw instance's +0x59: it is always asked
 * for (0x139460). Ours for as long as he holds it; a bit that was there before stays. Job 210 judges the others by a copy of their place, 4 x 3
 * floats at +0x10 of the records at +0x7C .. +0x8C (0x2EC588 writes them anew with every update): it gets the place in the hand, m x the game's */
static struct { uint32_t node, inst; int seen; } s_shown[4];
static void keep_in_view(uint32_t node, const fph_mat* m)
{
    const uint32_t inst = R32(node + 0x128u), ms = R32(node + 0xF8u);
    if (!ok(inst, 0xC0u) || R32(inst + 0x50u) != node) return;
    int judged = 0;
    const uint32_t j = (uint32_t)((int32_t)(int16_t)(R32(inst + 0x5Cu) >> 16) + 1);
    if (j < R32(node + 0xFCu) && ok(ms, 64u * (j + 1u))) for (uint32_t s = 0x7Cu; s <= 0x8Cu; s += 4u) {
        const uint32_t d = R32(inst + s);
        if (!ok(d, 0x40u)) continue;
        judged = 1;
        for (uint32_t r = 0; r < 4u; r++) {
            const float v[3] = { RF(ms + 64u * j + 16u * r), RF(ms + 64u * j + 16u * r + 4u), RF(ms + 64u * j + 16u * r + 8u) };
            for (uint32_t a = 0; a < 3u; a++) { const float x = m->m[4 * a] * v[0] + m->m[4 * a + 1] * v[1] + m->m[4 * a + 2] * v[2] + (r == 3u ? m->m[4 * a + 3] : 0.0f); if (isfinite(x)) WF(d + 0x10u + 12u * r + 4u * a, x); }
        }
    }
    if (judged) return;
    for (int i = 0; i < 4; i++) if (s_shown[i].node == node && s_shown[i].inst == inst) { s_shown[i].seen = 1; return; }
    if (vm_base[inst + 0x59u] & 0x10u) return;
    for (int i = 0; i < 4; i++) if (!s_shown[i].node) {
        s_shown[i].node = node; s_shown[i].inst = inst; s_shown[i].seen = 1; vm_base[inst + 0x59u] |= 0x10u;
        if (s_log > 1) fprintf(stderr, "[first-person] kept in view: %08X, instance %08X, flags %08X, records %08X %08X %08X %08X %08X\n", node, inst, R32(inst + 0x58u), R32(inst + 0x7Cu), R32(inst + 0x80u), R32(inst + 0x84u), R32(inst + 0x88u), R32(inst + 0x8Cu));
        return;
    }
}
static void keep_no_more(void)                           /* whoever was not asked for since the last time */
{
    for (int i = 0; i < 4; i++) {
        if (s_shown[i].node && !s_shown[i].seen) {
            const uint32_t n = s_shown[i].node, in = s_shown[i].inst;
            if (ok(n, 0x240u) && R32(n + 0x128u) == in && ok(in, 0xC0u) && R32(in + 0x50u) == n) vm_base[in + 0x59u] &= (uint8_t)~0x10u;
            s_shown[i].node = 0;
        }
        s_shown[i].seen = 0;
    }
}
/* The Amp: what hangs on Cole is an empty mount (on his back or by his right hand); on that hang the Amp itself and its two arcs, each with a pose
 * of its own. In his right hand it stands as he holds it, whatever joint the game has it on by now; on his back it is left out, bent ahead it
 * would stand in the view. One pose more a piece in q; returns how many */
typedef struct { uint32_t of, bones, at; } amp_part;
static int the_amp(uint32_t mount, uint32_t pin, const float* p, const float shift[3], const float neck[3], const act_arm* arm, float* q, uint32_t used, amp_part out[4])
{
    const float on_amp = s_sparks.amp; s_sparks.amp = 0.0f;
    int n = 0; fph_mat m; int have = 0;
    if (!(s_b.w > 0.3f) || (!s_act.p.hold && pin != J_BACK && !arm->on)) return 0;
    for (uint32_t c = R32(mount + O_CHILD), i = 0; ok(c, 0x240u) && i < 32u && n < 4 && R32(c + O_PARENT) == mount; c = R32(c + O_NEXT), i++) {
        uint32_t of, bones;
        pc_skin_follow(c);
        const float* r = pc_skin_now(c, &of, &bones);
        if (!r || bones > 64u || used + bones > PC_SKIN_PLACE_BONES) continue;
        fph_mat at, back; memcpy(at.m, r, 48);
        if (!have) {                                     /* the first is the Amp; the arcs go with it */
            have = 1;
            if (s_act.p.hold) {
                fph_mat palm = drawn(p, J_PALM_R), grip = kAmpGrip;
                for (int a = 0; a < 3; a++) palm.m[4 * a + 3] += shift[a];
                if (s_chest.on) palm = fph_mul(&s_chest.m, &palm);
                for (int a = 0; a < 3; a++) palm.m[4 * a + 3] += s_sit[a];
                if (arm->on) { for (int a = 0; a < 3; a++) palm.m[4 * a + 3] += s_away[a]; palm = fph_mul(&arm->tip, &palm); }
                const float size = sqrtf(at.m[0] * at.m[0] + at.m[4] * at.m[4] + at.m[8] * at.m[8]), of_ = sqrtf(palm.m[0] * palm.m[0] + palm.m[4] * palm.m[4] + palm.m[8] * palm.m[8]);
                if (!(of_ > 1e-4f) || !fph_inv(&at, &back)) return 0;
                for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) grip.m[4 * a + b] *= size / of_;
                m = fph_mul(&palm, &grip); m = fph_mul(&m, &back);
            } else { memset(&m, 0, sizeof m); for (int a = 0; a < 3; a++) m.m[4 * a + 3] = neck[a] + shift[a]; }
        }
        float* const o = q + 12u * used;
        for (uint32_t j = 0; j < bones; j++) { fph_mat was; memcpy(was.m, r + 12u * j, 48); was = fph_mul(&m, &was); memcpy(o + 12u * j, was.m, 48); }
        if (!fine(o, (int)(12u * bones))) return n;
        if (s_act.p.hold) keep_in_view(c, &m);
        if (n == 0 && s_act.p.hold && arm->on) {         /* its two prongs, as it is modelled (cm) */
            for (int e = 0; e < 2; e++) for (int k = 0; k < 3; k++) {
                const float v[3] = { k == 0 ? -24.0f : k == 1 ? -44.0f : -64.0f, 0.0f, e ? -6.6f : 6.6f }; float w[3];
                for (int a = 0; a < 3; a++) w[a] = o[4 * a] * v[0] + o[4 * a + 1] * v[1] + o[4 * a + 2] * v[2] + o[4 * a + 3];
                from_eye(w, s_sparks.prong[e][k]);
            }
            s_sparks.amp = on_amp;
        }
        dump_part(pin, r, o, bones);
        out[n++] = (amp_part){ of, bones, used }; used += bones;
    }
    return n;
}
static volatile int s_made;                               /* the walk made one: else the picture is the game's again, him and all, and an old one of ours must not be found for a new one of his */
void pc_fp_walk(void)
{
    static uint32_t frame;
    frame++;
    keep_no_more();
    if (s_log) count_say();
    int left = 0;
    for (uint32_t k = 0; k < PC_SKIN_PLACES; k++) if (s_ring[k].of) { if (frame - s_ring[k].frame > (s_ends ? 3u : 12u)) __atomic_store_n(&s_ring[k].of, 0u, __ATOMIC_RELEASE); else left = 1; }
    if (!s_b.body || !s_b.cole) {
        s_n[N_OFF]++; s_made = 0; if (!left) g_pc_fp_body = 0;
        if (s_sparks.time > 0.0) { memset(&s_sparks, 0, sizeof s_sparks); pc_fp_sparks_set(&s_sparks); }
        if (s_noway > 20 && s_noway < 1000 && s_want > 0) {      /* another body by now? */
            const uint32_t cole = R32(COLE_AT); uint32_t r, n;
            if (ok(cole, 0x2600u) && R32(cole) == VT_COLE) { pc_skin_follow(cole); if (pc_skin_now(cole, &r, &n) && rig_read(cole, n)) s_noway = 0; }
        }
        return;
    }
    s_ends = 0;
    uint32_t row, bones;
    pc_skin_follow(s_b.cole);
    const float* p = pc_skin_now(s_b.cole, &row, &bones);
    if (!p || !rig_read(s_b.cole, bones)) {
        s_n[p ? N_RIG : N_NOW]++;
        if (++s_noway == 21) fprintf(stderr, "[first-person] not with this body (%s): the view stays outside\n", p ? "its joints are others" : "its pose is not to be had");
        return;
    }
    /* the pose may have been finished after the camera looked: from the one that is drawn */
    float neck[3], top[3], shift[3], sunk[3];
    const uint32_t joints = R32(s_b.cole + O_JOINTS);
    { const fph_mat n = drawn(p, J_NECK), h = drawn(p, J_HEAD); for (int a = 0; a < 3; a++) { neck[a] = n.m[4 * a + 3]; top[a] = h.m[4 * a + 3]; } }
    { const fph_mat n = drawn(p, J_CHEST); for (int a = 0; a < 3; a++) sunk[a] = n.m[4 * a + 3] - neck[a]; }      /* what is left of the head goes down into the collar: it hangs on the neck too, and on a body that is not Cole's all of it does */
    if (!fine(neck, 3) || !fine(top, 3) || !fine(sunk, 3)) return;
    for (int a = 0; a < 3; a++) shift[a] = clamp((s_b.neck[a] - top[a]) * s_b.w, -80.0f, 80.0f);
    { const float at[3] = { neck[0] + shift[0], neck[1] + shift[1], neck[2] + shift[2] }; chest_steady(p, at, s_act.dt); }
    sit_back(neck, shift);
    const uint32_t k = ++s_seq % PC_SKIN_PLACES;
    __atomic_store_n(&s_ring[k].of, 0u, __ATOMIC_RELEASE);
    uint32_t mine; uint8_t* gpu;
    float* const q = pc_skin_place(k, R32(s_b.cole + 0x1F0u + 96u * (vm_base[s_b.cole + 0x11Eu] & 1u) + 0x48u), &mine, &gpu);
    static int noplace;
    if (!q) { if (++noplace == 20) { noplace = 0; s_noway = 1000; fprintf(stderr, "[first-person] no room for his pose: the view stays outside\n"); } return; }
    noplace = 0; s_noway = 0;
    memcpy(q, p, 48u * bones);
    for (uint32_t j = 0; j < bones; j++) {
        float* const t = q + 12u * j;
        if (s_b.hide && j >= J_HEAD_FIRST && j <= J_HEAD_LAST) { memset(t, 0, 48); for (int a = 0; a < 3; a++) t[4 * a + 3] = neck[a] + 0.55f * sunk[a]; with_chest(t, 1.0f, shift); }     /* (on the neck wherever the body stands: its skin hangs on both. What is left there gets no light, so it has to stay out of the picture: sit_back) */
        else if (s_b.hide && j == J_NECK) { for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) t[4 * a + b] *= 0.6f; t[4 * a + 3] = neck[a] + 0.6f * (t[4 * a + 3] - neck[a]) + 0.35f * sunk[a]; } with_chest(t, s_rig.w[j], shift); }
        else with_chest(t, s_rig.w[j], shift);
    }
    legs_down(q, bones, s_act.dt);
    static act_arm arm[2];                               /* his arms are led; what they hold goes along (below) */
    const int led = act_arms(s_b.cole, joints, p, shift, bones, q, arm);
    if (!fine(q, (int)(12u * bones))) return;
    const int gun = gun_parts(q, bones, led);
    s_sparks.row = mine;
    dump(p, q, bones);
    uint32_t used = bones, parts = 1, most = 0;
    int amp = 0, nears = 0;
    struct { float* rows; uint32_t n; } near_[PARTS];    /* what goes nearer with his arms */
    s_ring[k].ram = q;
    s_ring[k].part[0].of = row; s_ring[k].part[0].row = mine; s_ring[k].part[0].bones = bones;
    for (uint32_t c = R32(s_b.cole + O_CHILD); ok(c, 0x240u) && most < 64u && parts < PARTS; c = R32(c + O_NEXT), most++) {
        if (!vm_base[c + O_PINNED] || R32(c + O_PARENT) != s_b.cole) continue;
        const uint32_t pin = R32(c + O_PIN);
        if (pin >= bones) continue;
        if (pin == J_BACK || pin == J_CARRIED) {
            amp_part a[4]; const int had = the_amp(c, pin, p, shift, neck, &arm[1], q, used, a);
            if (s_act.p.hold && arm[1].on) for (int i = 0; i < had && nears < PARTS; i++) { near_[nears].rows = q + 12u * a[i].at; near_[nears++].n = a[i].bones; }
            amp = pin == J_CARRIED ? 2 : 1;
            for (int i = 0; i < had && parts < PARTS; i++) { s_ring[k].part[parts].of = a[i].of; s_ring[k].part[parts].row = mine + 3u * a[i].at; s_ring[k].part[parts].bones = a[i].bones; s_ring[k].part[parts].arm = 0; parts++; used = a[i].at + a[i].bones; }
            continue;
        }
        uint32_t its, n;
        pc_skin_follow(c);
        const float* r = pc_skin_now(c, &its, &n);
        if (!r || used + n > PC_SKIN_PLACE_BONES) continue;
        float* const o = q + 12u * used;
        memcpy(o, r, 48u * n);
        const uint32_t part = led ? s_rig.arm[pin] : 0u;
        for (uint32_t j = 0; j < n; j++) with_chest(o + 12u * j, s_rig.w[pin], shift);
        if (part && arm[part >> 2].on) for (uint32_t j = 0; j < n; j++) {
            for (int a = 0; a < 3; a++) o[12u * j + 4u * (uint32_t)a + 3u] += s_away[a];
            if ((part & 3u) != 3u) { fpa_apply(o + 12u * j, (int)(part & 3u), &arm[part >> 2].a, &arm[part >> 2].m); continue; }
            fph_mat was; memcpy(was.m, o + 12u * j, 48); was = fph_mul(&arm[part >> 2].tip, &was); memcpy(o + 12u * j, was.m, 48);
        }
        if (!fine(o, (int)(12u * n))) continue;
        dump_part(pin, r, o, n);
        if (part && arm[part >> 2].on && nears < PARTS) { near_[nears].rows = o; near_[nears++].n = n; }
        s_ring[k].part[parts].of = its; s_ring[k].part[parts].row = mine + 3u * used; s_ring[k].part[parts].bones = n; s_ring[k].part[parts].arm = part && arm[part >> 2].on;
        parts++; used += n;
    }
    s_act.amp = amp;
    if (led) {
        bar of[9]; int n = 0;
        for (int i = 0; i < 2; i++) if (arm[i].on) {
            float at[4][3]; from_eye(arm[i].a.shoulder, at[0]); from_eye(arm[i].pts.elbow, at[1]); from_eye(arm[i].pts.wrist, at[2]); from_eye(arm[i].pts.mid[2], at[3]);
            for (int k_ = 0; k_ < 3; k_++) { memcpy(of[n].a, at[k_], 12); memcpy(of[n].b, at[k_ + 1], 12); of[n++].thick = k_ == 0 ? 8.0f : 6.0f; }
        }
        if (s_sparks.amp > 0.0f) { for (int a = 0; a < 3; a++) { const float t = 0.5f * (s_sparks.prong[0][2][a] + s_sparks.prong[1][2][a]), f = 0.5f * (s_sparks.prong[0][0][a] + s_sparks.prong[1][0][a]); of[n].b[a] = t; of[n].a[a] = f + (f - t) * 1.87f; } of[n++].thick = 9.0f; }
        if (gun && s_sparks.gun) { memcpy(of[n].a, s_sparks.drum, 12); memcpy(of[n].b, s_sparks.muzzle, 12); of[n++].thick = 5.0f; }
        s_by = not_cut(of, n, s_by); s_sparks.close = s_by;
        pc_fp_sparks_set(&s_sparks);
        for (int i = 0; i < nears; i++) nearer(near_[i].rows, near_[i].n);
    }
    if (led) for (uint32_t j = 0; j < bones; j++) if (s_rig.arm[j] && arm[s_rig.arm[j] >> 2].on) nearer(q + 12u * j, 1);
    if (gun) gun_parts(q, bones, 0);                     /* (as near as the hand is by now) */
    if (s_b.gone) {
        for (uint32_t j = 0; j < used; j++) { float* const t = q + 12u * j; memset(t, 0, 48); for (int a = 0; a < 3; a++) t[4 * a + 3] = neck[a] + shift[a]; }
        pc_fp_sparks none; memset(&none, 0, sizeof none); none.row = mine; pc_fp_sparks_set(&none);
    }
    memcpy(gpu, q, 48u * used);
    s_ring[k].gun = s_b.gone ? PC_GUN_AT_NONE : led && s_act.p.clip >= 0 ? s_act.p.gun ? PC_GUN_AT_HAND | s_act.p.which << 8 : PC_GUN_AT_BELT : PC_GUN_AT_NONE;
    memcpy(s_ring[k].eye, s_b.eye, 12); s_ring[k].close = led ? s_by : 1.0f; s_ring[k].over = led && s_arms_over && s_b.in >= 1.0f;
    for (uint32_t i = 0; i < parts; i++) s_ring[k].part[i].ea = pc_skin_row_ea(s_ring[k].part[i].of);
    s_ring[k].n = parts; s_ring[k].frame = frame;
    __atomic_store_n(&s_ring[k].seq, s_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s_ring[k].of, row + 1u, __ATOMIC_RELEASE); s_made = 1;
    g_pc_fp_body = 1; s_n[N_MADE]++;
}
static FILE* s_dump;
static void dump_part(uint32_t pin, const float* own, const float* made, uint32_t bones)      /* the Amp and the like: after its own pose's record */
{
    if (!s_dump) return;
    const struct { char magic[4]; uint32_t pin, bones; } h = { { 'F', 'P', 'C', '1' }, pin, bones };
    fwrite(&h, sizeof h, 1, s_dump); fwrite(own, 48u, bones, s_dump); fwrite(made, 48u, bones, s_dump);
}
static void dump(const float* own, const float* made, uint32_t bones)
{
    FILE* f = s_dump; static int off;
    if (off) return;
    if (!f) { const char* e = getenv("PS3_PC_FP_DUMP"); if (!e || !*e || !(f = fopen(e, "wb"))) { off = 1; return; } setvbuf(f, NULL, _IOFBF, 1u << 20); s_dump = f; }
    struct { char magic[4]; uint32_t bytes, bones; int32_t clip, state, amp, gun, moment; double ms; float t, w[2], bw, eye[3], yaw, pitch, twist[2], bend[2], shown[2 * FPC_N]; } h;
    memset(&h, 0, sizeof h); memcpy(h.magic, "FPD1", 4); h.bytes = (uint32_t)sizeof h; h.bones = bones; h.clip = s_act.p.clip; h.state = s_act.state; h.amp = s_act.amp; h.gun = s_act.p.gun; h.moment = s_act.p.moment;
    h.ms = (double)ps3_ms_now(); h.t = s_act.p.t; h.w[0] = s_act.p.w; h.w[1] = s_act.p.w; h.bw = s_b.w; memcpy(h.eye, s_b.eye, 12); h.yaw = s_b.yaw; h.pitch = s_b.pitch;
    memcpy(h.shown, s_act.shown, sizeof h.shown);
    fwrite(&h, sizeof h, 1, f); fwrite(own, 48u, bones, f); fwrite(made, 48u, bones, f);
}
static uint32_t find(uint32_t row, uint32_t bones)       /* the newest place of that pose; 0 = none */
{
    uint32_t at = 0, seq = 0; const uint32_t ea = pc_skin_row_ea(row);      /* (the place may be somebody else's by now) */
    for (int k = 0; k < PC_SKIN_PLACES; k++) {
        if (!__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE) || (at && (int32_t)(s_ring[k].seq - seq) <= 0)) continue;
        for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) if (s_ring[k].part[p].of == row && s_ring[k].part[p].bones == bones && s_ring[k].part[p].ea == ea) { at = s_ring[k].part[p].row; seq = s_ring[k].seq; break; }
    }
    return at;
}
/* A pose of his none of ours was made from: the picture is late and the game has made him again since. The newest of ours from the same palette, for he must
 * not stand there for one picture as the game has him, an arm cut off right before the eye. -> 0 = it is not his */
static uint32_t find_his(uint32_t row, uint32_t bones)
{
    if (!s_made) return 0;
    const uint32_t ea = pc_skin_row_ea(row); uint32_t at = 0, seq = 0;
    for (int k = 0; ea && k < PC_SKIN_PLACES; k++) {
        if (!__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE) || (at && (int32_t)(s_ring[k].seq - seq) <= 0)) continue;
        for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) if (s_ring[k].part[p].ea == ea && s_ring[k].part[p].bones == bones) { at = s_ring[k].part[p].row; seq = s_ring[k].seq; break; }
    }
    if (at && s_log) {
        static uint32_t n; if (n++ < 12u || n % 500u == 0) {
            fprintf(stderr, "[first-person] late: a pose of his (row %u, %u joints, palette %08X) none of ours was made from, %u so far; ours:", row, bones, ea, n);
            for (int k = 0; k < PC_SKIN_PLACES; k++) if (s_ring[k].of) fprintf(stderr, " %u/%u", s_ring[k].seq, s_ring[k].part[0].of);
            fprintf(stderr, "\n"); }
    }
    return at;
}
int pc_fp_gun_at(uint32_t row)
{
    for (int k = 0; row && k < PC_SKIN_PLACES; k++) if (__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE) && s_ring[k].part[0].row == row) return s_ring[k].gun;
    return PC_GUN_AT_NONE;
}
int pc_fp_mine(uint32_t row)
{
    for (int k = 0; row && k < PC_SKIN_PLACES; k++) if (__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE)) for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) if (s_ring[k].part[p].row == row) return (int)p + 1;
    return 0;
}
volatile uint32_t g_pc_fp_drawn; float g_pc_fp_moved[3];
/* tests: every effect near him in a blow, with its time (the log's own first column), so that it can be laid beside the film */
static void say_effect(const char* what, uint32_t def, uint32_t node, int his, uint32_t o, float d, float big, int out)
{
    static struct { uint32_t def, node; double at; } said[64]; static unsigned n;
    const double now = (double)s_act.p.time * 1000.0; unsigned k = 0;
    while (k < 64u && !(said[k].def == def && said[k].node == node)) k++;
    if (k < 64u && now >= said[k].at && now - said[k].at < 45.0) return;
    if (k == 64u) k = n++ & 63u;
    said[k].def = def; said[k].node = node; said[k].at = now;
    fprintf(stderr, "[first-person] fx %s %08X node %08X %s %.0f..%.0f cm, clip %d %.2f: %s\n", what, def, node, his ? "his" : o ? "somebody's" : "nobody's", (double)d, (double)big, s_act.p.clip, (double)s_act.p.t, out ? "out" : "drawn");
}
/* The game's current starts at the hands of its own pose. Where the picture has them elsewhere it starts at those: out of the palm that holds him up in the
 * air, off the Amp in the thunder drop, and nowhere in the empty air */
static int in_the_air(void) { return s_fp_ours && s_fp_state == 7 && !s_fp_cast; }
static int he_drops(void) { return s_fp_ours && s_act.p.hold && (s_act.p.clip == FPC_DROP || s_act.p.clip == FPC_SLAM); }
static float at_hand(const float lo[3], const float hi[3])      /* how far a box is from the nearer of the game's two hands */
{
    float best = 1e9f;
    for (int h = 0; h < 2; h++) if (s_hands[h].on) { float d = 0; for (int k = 0; k < 3; k++) { const float g = s_hands[h].game[k], x = g < lo[k] ? lo[k] - g : g > hi[k] ? g - hi[k] : 0.0f; d += x * x; } d = sqrtf(d); if (d < best) best = d; }
    return best;
}
static void from_view(const float o[3], float w[3])      /* right, up, ahead: back into the world */
{
    const float cy = cosf(s_b.yaw), sy = sinf(s_b.yaw), cp = cosf(s_b.pitch), si = sinf(s_b.pitch);
    w[0] = s_b.eye[0] + o[0] * sy - o[1] * si * cy + o[2] * cp * cy; w[1] = s_b.eye[1] - o[0] * cy - o[1] * si * sy + o[2] * cp * sy; w[2] = s_b.eye[2] + o[1] * cp + o[2] * si;
}
/* the box of its lightning, for the test whether it is in view: his hands may be in the picture where the game's are not */
void pc_fp_arc_box(float lo[3], float hi[3])
{
    if (!g_pc_fp_body || !(s_b.w > 0.3f) || !(in_the_air() || he_drops()) || !(at_hand(lo, hi) < 60.0f)) return;
    for (int h = 0; h < 2; h++) if (s_hands[h].on) for (int k = 0; k < 3; k++) { const float a = s_hands[h].ours[k] - 120.0f, b = s_hands[h].ours[k] + 120.0f; if (a < lo[k]) lo[k] = a; if (b > hi[k]) hi[k] = b; }
}
static void to_his_hands(float (*row)[4], uint32_t arcs, uint32_t rows)
{
    if (s_fp_state == 15 || !(s_hands[0].on || s_hands[1].on)) return;
    const int air = in_the_air(), drop = he_drops();
    const int amp = s_act.p.hold && fine(&s_sparks.prong[0][0][0], 18) && s_sparks.prong[0][2][0] * s_sparks.prong[0][2][0] + s_sparks.prong[0][2][1] * s_sparks.prong[0][2][1] + s_sparks.prong[0][2][2] * s_sparks.prong[0][2][2] > 1.0f;
    for (uint32_t i = 0; i < arcs; i++) {
        float (*const r)[4] = row + i * rows, best = 1e9f; int hand = 0, end = 0;
        for (int h = 0; h < 2; h++) if (s_hands[h].on) for (int e = 0; e < 2; e++) { float d = 0; for (int k = 0; k < 3; k++) { const float x = r[e][k] - s_hands[h].game[k]; d += x * x; } if (d < best) { best = d; hand = h; end = e; } }
        best = sqrtf(best);
        if (s_game_amp.left > 0.0f && !drop && best < 130.0f) { r[3][3] = 0.0f; continue; }      /* off the Amp that goes over his shoulder: it would cross the picture right before the eye */
        const int all_ = drop && s_fp_state == 7;        /* (in the drop it wraps all of him) */
        if (!(best < (all_ ? 260.0f : 45.0f))) continue;      /* (all of it or nothing: half way is the empty air) */
        const float w = s_b.w;
        uint32_t seed; memcpy(&seed, &r[0][3], 4); seed = (seed ^ seed >> 15) * 0x9E3779B1u; seed ^= seed >> 13;
        float rnd[3]; for (int k = 0; k < 3; k++) rnd[k] = (float)(seed >> (8 * k) & 255u) / 127.5f - 1.0f;
        float d[3], at[3], to[3]; for (int k = 0; k < 3; k++) d[k] = r[!end][k] - r[end][k];
        const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), u = len > 1.0f ? 1.0f / len : 0.0f;
        if (amp && (drop || hand == 1)) {                /* off the Amp: along one of its prongs, most at the tip */
            const float (*const g)[3] = s_sparks.prong[seed >> 24 & 1u]; const float t = 1.0f - 0.9f * (float)(seed >> 25) / 127.0f * (float)(seed >> 25) / 127.0f; float v[3];
            for (int k = 0; k < 3; k++) v[k] = g[0][k] + (g[2][k] - g[0][k]) * t;
            from_view(v, at);
            const float most = len < 150.0f ? len : 150.0f; for (int k = 0; k < 3; k++) to[k] = at[k] + d[k] * u * most;
        } else if (air) {                                /* out of his palm, the way it looks: what crackles stays on the hand, what pushes is an arm's length */
            float v[3]; for (int k = 0; k < 3; k++) v[k] = 0.95f * s_hands[hand].way[k] + 0.45f * rnd[k] + 0.20f * d[k] * u;
            if (!(fpa_unit(v) > 0.05f)) memcpy(v, s_hands[hand].way, 12);
            const float l = len < 40.0f ? 5.0f + 0.30f * len : 17.0f + 0.65f * ((len < 140.0f ? len : 140.0f) - 40.0f);
            for (int k = 0; k < 3; k++) { at[k] = s_hands[hand].ours[k] + 2.0f * s_hands[hand].way[k] + 3.5f * rnd[k]; to[k] = at[k] + v[k] * l; }
            if (r[2][3] > 1.6f) r[2][3] = 1.6f;
        } else for (int k = 0; k < 3; k++) { at[k] = r[end][k] + s_hands[hand].ours[k] - s_hands[hand].game[k]; to[k] = at[k] + d[k]; }
        if (!fine(at, 3) || !fine(to, 3)) continue;
        for (int k = 0; k < 3; k++) { r[end][k] += w * (at[k] - r[end][k]); r[!end][k] += w * (to[k] - r[!end][k]); }
    }
}
/* and the soft balls of light it hangs there: his hands in the picture have a light of their own. (The hands are those of the last picture: at speed they lag) */
float pc_fp_glow(const float at[3], uint32_t def, int hangs)
{
    if (!g_pc_fp_body || !(s_b.w > 0.3f) || !fine(at, 3)) return 1.0f;
    if (s_game_amp.left > 0.0f) {                        /* its light belongs to an Amp that is not in the picture */
        float e[2] = { 0, 0 }; for (int j = 0; j < 2; j++) for (int k = 0; k < 3; k++) e[j] += (at[k] - s_game_amp.at[j][k]) * (at[k] - s_game_amp.at[j][k]);
        const float d = e[0] < e[1] ? e[0] : e[1];
        if (s_log > 1) { static struct { uint32_t def; int out; } said[32]; static int n; const int out = d < 130.0f * 130.0f; int k = 0; while (k < n && !(said[k].def == def && said[k].out == out)) k++; if (k == n && n < 32) { said[n].def = def; said[n++].out = out; fprintf(stderr, "[first-person] a glow %.0f cm from the Amp the game still holds: effect %08X, %s: %s\n", (double)sqrtf(d), def, hangs ? "hangs on it" : "loose", out ? "left out" : "drawn"); } }
        if (d < 130.0f * 130.0f) return 1.0f - s_b.w;
    }
    if (!(in_the_air() || he_drops())) return 1.0f;
    const float d = at_hand(at, at), by = 45.0f + 0.035f * clamp(s_speed, 0.0f, 2500.0f); const int out = d < by;
    if (s_log > 1 && d < 400.0f) {
        static struct { uint32_t def; int out; } said[32]; static int n; int k = 0; while (k < n && !(said[k].def == def && said[k].out == out)) k++;
        if (k == n && n < 32) { said[n].def = def; said[n++].out = out; fprintf(stderr, "[first-person] a glow near his hands: effect %08X, %s, %.0f cm from the nearer, state %d, %.0f cm/s: %s\n", def, hangs ? "hangs on it" : "loose", (double)d, s_fp_state, (double)s_speed, out ? "left out" : "drawn"); }
    }
    return out ? 1.0f - s_b.w : 1.0f;
}
int pc_fp_arc(uint32_t e, uint32_t node)
{
    if (!g_pc_fp_body || !(s_b.w > 0.3f) || !s_b.cole || !ok(e, 0x150u) || !ok(node, 0x20u)) return 0;
    const uint32_t owner = R32(e + 0x34u);
    uint32_t o = ok(owner, 0x190u) ? R32(owner + 0x180u) : 0u; int up = 0;
    for (; o != s_b.cole && up < 4 && ok(o, 0x240u); up++) o = R32(o + O_PARENT);
    float lo[3], hi[3], d = 0, big = 0; if (!read3(node, lo) || !read3(node + 0xCu, hi)) return 0;
    if ((in_the_air() || he_drops()) && at_hand(lo, hi) < 60.0f) return 0;      /* (it goes to his hands) */
    for (int k = 0; k < 3; k++) { const float a = fabsf(lo[k] - s_b.eye[k]), b = fabsf(hi[k] - s_b.eye[k]), far_ = a > b ? a : b, near_ = lo[k] > s_b.eye[k] || hi[k] < s_b.eye[k] ? (a < b ? a : b) : 0.0f; big += far_ * far_; d += near_ * near_; }
    /* a bolt to somebody goes on past his reach: it stays */
    /* and what crackles where the game holds his hand up belongs to nobody: small, and right before the eye */
    const float most = s_fp_cast ? 130.0f : s_fp_state == 15 ? 800.0f : 210.0f;      /* a bolt on something near is short: it stays; what crackles on the hand is ours */
    const int low = lo[2] < hi[2] ? hi[2] < s_b.eye[2] - 95.0f : lo[2] < s_b.eye[2] - 95.0f;       /* at his feet, on a cable: there it belongs */
    const int his = o == s_b.cole, out = s_fp_ours && !low && ((his && big < (s_fp_cast ? 130.0f * 130.0f : 260.0f * 260.0f)) || (!o && s_b.in > 0.0f && d < 60.0f * 60.0f && big < most * most));      /* (with the game's own hands before him it is where it belongs) */      /* (a blow's discharge starts at his chest and fills the picture) */
    if (s_log > 2 && s_fp_state == 15) say_effect("arc", R32(e + 0x14u), node, his, o, sqrtf(d), sqrtf(big), out);
    if (s_log > 1 && d < 300.0f * 300.0f) {
        static struct { uint32_t def; int his, out; } said[24]; static int n; const uint32_t def = R32(e + 0x14u); int k = 0; while (k < n && !(said[k].def == def && said[k].his == his && said[k].out == out)) k++;
        if (k == n && n < 24) { said[n].def = def; said[n].his = his; said[n++].out = out; fprintf(stderr, "[first-person] lightning near him: effect %08X, %s (%d up, joint %d), %.0f to %.0f cm from the eye, state %d, gun %d: %s\n", def, his ? "his" : o ? "somebody's" : "nobody's", up, ok(owner, 0x190u) ? (int)R32(owner + 0x184u) : -1, (double)sqrtf(d), (double)sqrtf(big), s_act.state, s_act.p.gun, out ? "left out" : "drawn"); }
    }
    return out;
}
void pc_fp_arc_lead(float (*row)[4], uint32_t arcs, uint32_t rows)
{
    if (s_log > 2 && s_b.w > 0.3f) for (uint32_t i = 0; i < arcs; i++) {
        float a[3], b[3]; from_eye(row[i * rows], a); from_eye(row[i * rows + 1u], b);
        if (a[0] * a[0] + a[1] * a[1] + a[2] * a[2] < 9e4f || b[0] * b[0] + b[1] * b[1] + b[2] * b[2] < 9e4f)
            fprintf(stderr, "[first-person] arc cast %d state %d: %.0f %.0f %.0f to %.0f %.0f %.0f (right, up, ahead), half %.1f, strength %.2f\n", s_fp_cast, s_fp_state, (double)a[0], (double)a[1], (double)a[2], (double)b[0], (double)b[1], (double)b[2], (double)row[i * rows + 2u][3], (double)row[i * rows + 3u][3]);
    }
    if (s_log > 2 && s_b.w > 0.3f) for (uint32_t i = 0; i < arcs; i++) {
        const float *p = row[i * rows], *q = row[i * rows + 1u]; float g[2][2]; for (int h = 0; h < 2; h++) for (int e = 0; e < 2; e++) { float d = 0; for (int k = 0; k < 3; k++) { const float x = (e ? q : p)[k] - s_hands[h].game[k]; d += x * x; } g[h][e] = sqrtf(d); }
        float a[3], b[3], l[3], r[3]; from_eye(p, a); from_eye(q, b); from_eye(s_hands[0].game, l); from_eye(s_hands[1].game, r);
        if (a[0] * a[0] + a[1] * a[1] + a[2] * a[2] < 9e4f || b[0] * b[0] + b[1] * b[1] + b[2] * b[2] < 9e4f)
            fprintf(stderr, "[fp-hands] state %d clip %d: %.0f %.0f %.0f to %.0f %.0f %.0f | left hand %.0f %.0f %.0f: %.0f, %.0f away | right %.0f %.0f %.0f: %.0f, %.0f\n", s_fp_state, s_act.p.clip, (double)a[0], (double)a[1], (double)a[2], (double)b[0], (double)b[1], (double)b[2],
                (double)l[0], (double)l[1], (double)l[2], (double)g[0][0], (double)g[0][1], (double)r[0], (double)r[1], (double)r[2], (double)g[1][0], (double)g[1][1]);
    }
    if (!s_fp_ours || !(s_b.w > 0.3f)) return;
    if (!s_fp_cast) to_his_hands(row, arcs, rows);
    /* made to be seen from four metres off: a strike right before the eye is no thicker than one there */
    for (uint32_t i = 0; i < arcs; i++) {
        float (*const r)[4] = row + i * rows, a[3], d[3], l = 0, u = 0, n = 0;
        for (int k = 0; k < 3; k++) { a[k] = r[0][k] - s_b.eye[k]; d[k] = r[1][k] - r[0][k]; l += d[k] * d[k]; u -= a[k] * d[k]; }
        u = l > 1.0f ? clamp(u / l, 0.0f, 1.0f) : 0.0f; for (int k = 0; k < 3; k++) n += (a[k] + u * d[k]) * (a[k] + u * d[k]);
        const float most = 1.0f + 0.055f * sqrtf(n); if (r[2][3] > most) r[2][3] = most;
    }
    if (!s_fp_cast) return;
    if (s_fp_cast == FPC_DRAIN) {                        /* what comes from the place he drains runs into his palms; what crackles about him in the game's pose is not in the picture */
        for (uint32_t i = 0; i < arcs; i++) {
            float (*const r)[4] = row + i * rows, d[2] = { 0, 0 }; for (int end = 0; end < 2; end++) for (int k = 0; k < 3; k++) { const float x = r[end][k] - s_b.eye[k]; d[end] += x * x; }
            const int end = d[1] < d[0]; const float near_ = d[end], far_ = d[!end];
            if (!(near_ < 230.0f * 230.0f)) continue;
            uint32_t seed; memcpy(&seed, &r[0][3], 4); seed = (seed ^ seed >> 15) * 0x9E3779B1u; int hand = (int)(seed >> 31);
            if (!s_palm[hand].on) hand = !hand;
            if (far_ < 190.0f * 190.0f || !s_palm[hand].on) { r[3][3] = 0.0f; continue; }
            const float* const h = s_palm[hand].at; const float by = turn(s_b.yaw - s_palm[hand].yaw), c = cosf(by), s = sinf(by), at[3] = { s_b.eye[0] + c * h[0] - s * h[1], s_b.eye[1] + s * h[0] + c * h[1], s_b.eye[2] + h[2] };
            for (int k = 0; k < 3; k++) r[end][k] += s_b.w * (at[k] + 3.0f * ((float)(seed >> (8 * k) & 255u) / 255.0f - 0.5f) - r[end][k]);
        }
        return;
    }
    /* one that crackles about the hand of the game's pose is not in the picture: that hand is not there. The trail of what he throws leaves out its first metres, it begins behind him */
    const float least = s_fp_cast == FPC_THROW ? 330.0f : 150.0f;
    for (uint32_t i = 0; i < arcs; i++) {
        float d[2] = { 0, 0 }; for (int end = 0; end < 2; end++) for (int k = 0; k < 3; k++) { const float x = row[i * rows + (uint32_t)end][k] - s_b.eye[k]; d[end] += x * x; }
        const float far_ = d[0] > d[1] ? d[0] : d[1], near_ = d[0] > d[1] ? d[1] : d[0];
        if (near_ < 150.0f * 150.0f && far_ < least * least) row[i * rows + 3u][3] = 0.0f;       /* (its strength) */
    }
    if (s_lead.on) for (uint32_t i = 0; i < arcs; i++) for (int end = 0; end < 2; end++) {
        float* p = row[i * rows + (uint32_t)end]; float d = 0.0f; for (int k = 0; k < 3; k++) d += (p[k] - s_lead.from[k]) * (p[k] - s_lead.from[k]);
        const float u = 1.0f - sqrtf(d) / 320.0f; if (!(u > 0.0f)) continue;
        const float w = u * u * (3.0f - 2.0f * u) * s_b.w; for (int k = 0; k < 3; k++) p[k] += w * s_lead.by[k];
    }
}
int pc_fp_ribbon(uint32_t e, uint32_t from, uint32_t node)
{
    if (!g_pc_fp_body || !(s_b.w > 0.3f) || !s_b.cole || !ok(e, 0x40u)) return 0;
    const uint32_t owner = R32(e + 0x34u); const int flat = from == 0x002CD6DCu;
    uint32_t o = ok(owner, 0x190u) ? R32(owner + 0x180u) : 0u; int up = 0;
    for (; o != s_b.cole && up < 4 && ok(o, 0x240u); up++) o = R32(o + O_PARENT);
    const int his = o == s_b.cole; if (!flat) node = R32(e + 0x60u);
    /* how near its box comes to the eye */
    float lo[3], hi[3], d = 0; const int box = ok(node, 0x20u) && read3(node, lo) && read3(node + 0xCu, hi);
    if (box) for (int k = 0; k < 3; k++) { const float x = lo[k] > s_b.eye[k] ? lo[k] - s_b.eye[k] : hi[k] < s_b.eye[k] ? s_b.eye[k] - hi[k] : 0.0f; d += x * x; }
    /* what a hit throws off hangs on nobody: broad streaks through the whole picture when it is right before the eye */
    const int near_ = box && d < 220.0f * 220.0f, low = box && lo[2] < s_b.eye[2] - 95.0f && hi[2] < s_b.eye[2] - 95.0f, out = !low && (his || (!o && s_b.in > 0.0f && near_));
    if (s_log > 2 && s_fp_state == 15) {
        float big = 0; if (box) for (int k = 0; k < 3; k++) { const float x = fabsf(lo[k] - s_b.eye[k]), y = fabsf(hi[k] - s_b.eye[k]); big += (x > y ? x : y) * (x > y ? x : y); }
        say_effect(flat ? "flat" : "ribbon", R32(e + 0x14u), node, his, o, box ? sqrtf(d) : -1.0f, sqrtf(big), out);
    }
    if (s_log > 1 && (out || near_ || flat)) {
        static struct { uint32_t def; int his, out; } said[48]; static int n; const uint32_t def = R32(e + 0x14u); int k = 0; while (k < n && !(said[k].def == def && said[k].his == his && said[k].out == out)) k++;
        if (k == n && n < 48) { said[n].def = def; said[n].his = his; said[n++].out = out; fprintf(stderr, "[first-person] a %s near him: effect %08X, %s (%d up, joint %d), %.0f cm from the eye, state %d, Amp held %d: %s\n", flat ? "flat piece of light" : "ribbon", def, his ? "his" : o ? "somebody's" : "nobody's", up, ok(owner, 0x190u) ? (int)R32(owner + 0x184u) : -1, box ? (double)sqrtf(d) : -1.0, s_act.state, s_act.p.hold, out ? "left out" : "drawn"); }
    }
    return out;
}
/* He climbs: his arms are drawn before the stone, whatever it is. The game's feelers know a front's wall, not what is carved out of it: his hands would be
 * inside of it, and the picture knows nothing else. All of an arm lies within 25 cm of the eye (nearer), so its depth is taken nearer to the eye as one:
 * r times what it was. -> that, 1 = this piece as it is */
static int arm_piece(const pcr_mesh* m)                  /* most of its skin hangs on his arms (the head, which is not to be seen, does not count) */
{
    static struct { uint64_t uid; int is; } had[64]; static unsigned n;
    for (unsigned i = 0; i < 64u && i < n; i++) if (had[i].uid == m->uid) return had[i].is;
    const uint32_t bones = s_rig.bones; if (!s_rig.rig || !m->vtx || !m->numv) return 0;
    uint32_t its = 0, all = 0;
    for (uint32_t v = 0; v < m->numv; v++) {
        uint8_t w[4]; uint16_t b[4]; memcpy(w, m->vtx + 16u * v + 13u, 4); memcpy(b, m->vtx + 16u * v + 14u, 8);
        int k = 0; for (int i = 1; i < 4; i++) if (w[i] > w[k]) k = i;
        if (b[k] >= bones || (b[k] >= J_HEAD_FIRST && b[k] <= J_HEAD_LAST)) continue;
        all++; its += s_rig.arm[b[k]] != 0;
    }
    const unsigned at = n++ & 63u; had[at].uid = m->uid; had[at].is = all && its * 2u >= all;
    if (s_log) fprintf(stderr, "[first-person] a piece of him, %u vertices: %u of %u not his head's are his arms'%s\n", m->numv, its, all, had[at].is ? ": drawn before the stone he climbs" : "");
    return had[at].is;
}
/* (a worker) a piece the game's own job skins, because its shape changes (a face) or it is not known yet, takes its matrices from ordinary memory: ours for it,
 * else his head is back, right before the eye, for as long as he makes a face. -> 1: rows = the matrices of the pose drawn instead of the one at `cur` */
int pc_fp_own(uint32_t cur, uint32_t bones, const float** rows)
{
    int had = 0; uint32_t seq = 0;                       /* (the newest, as find) */
    for (int k = 0; k < PC_SKIN_PLACES; k++) {
        if (!__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE) || !s_ring[k].ram || (had && (int32_t)(s_ring[k].seq - seq) <= 0)) continue;
        const uint32_t first_ = s_ring[k].part[0].row;
        for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) if (s_ring[k].part[p].of == cur && s_ring[k].part[p].bones == bones) { *rows = s_ring[k].ram + 4u * (s_ring[k].part[p].row - first_); seq = s_ring[k].seq; had = 1; break; }
    }
    return had;
}
static pcr_pose s_mine; static float s_mine_move[3], s_said_move[3];
float pc_fp_over(const struct pcr_pose* ps, const struct pcr_mesh* m)
{
    if (ps != &s_mine || !(s_over < 1.0f)) return 1.0f;
    for (int k = 0; k < PC_SKIN_PLACES; k++) {
        if (!s_ring[k].over || !__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE)) continue;
        for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) if (s_ring[k].part[p].row == ps->cur) return (p ? s_ring[k].part[p].arm : m && arm_piece(m)) ? s_over : 1.0f;
    }
    return 1.0f;
}
const struct pcr_pose* pc_fp_pose(const struct pcr_pose* ps, uint32_t key)
{
    s_n[N_ASKED]++;
    if ((key >> 4 & 0xFFu) == 0xFFu) { s_n[N_SHADOW]++; return NULL; }        /* only the place is skinned: a shadow map's piece. His shadow has a head */
    uint32_t at = find(ps->cur, ps->bones); if (!at) at = find_his(ps->cur, ps->bones);
    if (!at) { s_n[N_OTHER]++; return NULL; }
    s_n[N_DRAWN]++;
    if (ps->bones > J_CARRIED) {                         /* his own pose: the current and the gun's light belong to the same. How far the picture's eye took his arms along
                                                          * (pc_fp_seen_from) stays with it: not every piece asked for here is drawn, and not every one is drawn for this eye */
        if (at != g_pc_fp_drawn || memcmp(s_said_move, ps->move, 12)) { memcpy(s_said_move, ps->move, 12); memcpy(g_pc_fp_moved, ps->move, 12); }
        __atomic_store_n(&g_pc_fp_drawn, at, __ATOMIC_RELEASE);
    }
    s_mine = *ps; memcpy(s_mine_move, ps->move, 12);
    s_mine.cur = s_mine.prev = at; s_mine.w = 1.0f;
    s_mine.lcur = s_mine.lprev = ps->lcur ? find(ps->lcur, ps->bones) : 0u; s_mine.lw = 1.0f;
    return &s_mine;
}
/* (draw thread) A piece that comes with matrices of its own, because nobody could say in time whose pose it has (a job that runs late), would be drawn as the game
 * has him: an arm cut off, right before the eye. The matrices say whose they are: each is one of his joints', less one and the same place. -> ours for them */
const float* pc_fp_palette(const float* pal, uint32_t n)
{
    static float out[12u * 256u]; uint32_t last = 0;
    static struct { uint32_t seq; float org[3]; int set; } sure;      /* one matrix says nothing: a lamp may be turned like his hand. Then the same place must be left out as from a piece of his that was sure */
    if (!pal || !n || n > 256u || !s_made) return NULL;
    int one = 1; for (uint32_t i = 1; i < n && one; i++) one = !memcmp(pal, pal + 12u * i, 48);
    for (int tries = 0; tries < 5; tries++) {            /* (none is later than that) */
        int k = -1;                                      /* the newest first */
        for (int i = 0; i < PC_SKIN_PLACES; i++) if (__atomic_load_n(&s_ring[i].of, __ATOMIC_ACQUIRE) && s_ring[i].ram && (!tries || (int32_t)(s_ring[i].seq - last) < 0) && (k < 0 || (int32_t)(s_ring[i].seq - s_ring[k].seq) > 0)) k = i;
        if (k < 0) return NULL;
        last = s_ring[k].seq;
        for (uint32_t p = 0; p < s_ring[k].n && p < PARTS; p++) {
            const float* const c = pc_skin_ram(s_ring[k].part[p].of); const float* const q = s_ring[k].ram + 4u * (s_ring[k].part[p].row - s_ring[k].part[0].row); const uint32_t bones = s_ring[k].part[p].bones;
            if (!c || !bones || bones > PC_SKIN_PLACE_BONES || pc_skin_row_ea(s_ring[k].part[p].of) != s_ring[k].part[p].ea) continue;
            if (one && !(sure.set && sure.seq == last)) continue;
#define SAME_TURN(a, b) (fabsf((a)[0] - (b)[0]) < 2e-3f && fabsf((a)[0] - (b)[0]) + fabsf((a)[1] - (b)[1]) + fabsf((a)[2] - (b)[2]) + fabsf((a)[4] - (b)[4]) + fabsf((a)[5] - (b)[5]) + fabsf((a)[6] - (b)[6]) + fabsf((a)[8] - (b)[8]) + fabsf((a)[9] - (b)[9]) + fabsf((a)[10] - (b)[10]) < 2e-3f)
            for (uint32_t b0 = 0; b0 < bones; b0++) {
                if (!SAME_TURN(c + 12u * b0, pal)) continue;
                float org[3]; for (int a = 0; a < 3; a++) org[a] = c[12u * b0 + 4u * (uint32_t)a + 3u] - pal[4 * a + 3];
                if (one && fabsf(org[0] - sure.org[0]) + fabsf(org[1] - sure.org[1]) + fabsf(org[2] - sure.org[2]) > 0.06f) continue;
                uint32_t i = 0;
                for (; i < n; i++) {
                    const float* const m = pal + 12u * i; uint32_t b = i ? 0u : b0;
                    for (; b < bones; b++) { const float* const g = c + 12u * b; if (SAME_TURN(g, m) && fabsf(g[3] - org[0] - m[3]) + fabsf(g[7] - org[1] - m[7]) + fabsf(g[11] - org[2] - m[11]) < 0.06f) break; }
                    if (b == bones) break;
                    memcpy(out + 12u * i, q + 12u * b, 48); for (int a = 0; a < 3; a++) out[12u * i + 4u * (uint32_t)a + 3u] -= org[a];
                }
                if (i == n) { if (!one) { sure.seq = last; memcpy(sure.org, org, 12); sure.set = 1; } return fine(out, (int)(12u * n)) ? out : NULL; }
            }
#undef SAME_TURN
        }
    }
    return NULL;
}
/* The game shakes the eye after the pose was made for it. His arms are drawn nearer than they are (s_by), so a shake of 3 cm would throw them about like one of
 * 10: they go along with the eye for that part */
void pc_fp_seen_from(const struct pcr_pose* ps, const float eye[3])
{
    if (ps != &s_mine) return;
    const int his = ps->bones > J_CARRIED; int seen = 0; float d[3] = { 0, 0, 0 };
    for (int k = 0; k < PC_SKIN_PLACES; k++) {
        if (!__atomic_load_n(&s_ring[k].of, __ATOMIC_ACQUIRE)) continue;
        int in = 0; for (uint32_t p = 0; p < s_ring[k].n && p < PARTS && !in; p++) in = s_ring[k].part[p].row == ps->cur;
        if (!in) continue;
        const float close = s_ring[k].close; float l = 0;
        for (int a = 0; a < 3; a++) { d[a] = eye[a] - s_ring[k].eye[a] - s_mine_move[a]; l += d[a] * d[a]; }
        seen = l < 40.0f * 40.0f;                        /* (else another eye than his: a mirror) */
        if (!(close > 0.05f && close < 1.0f) || !seen) memset(d, 0, sizeof d);
        for (int a = 0; a < 3; a++) d[a] *= 1.0f - close;
        break;
    }
    for (int a = 0; a < 3; a++) s_mine.move[a] = s_mine_move[a] + d[a];
    if (his && seen) {
        if (s_log > 1) {
            static unsigned n, off; static float most; const float b[3] = { g_pc_fp_moved[0] - s_mine.move[0], g_pc_fp_moved[1] - s_mine.move[1], g_pc_fp_moved[2] - s_mine.move[2] }, l = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
            off += l > 0.2f; if (l > most) most = l;
            if (++n % 6000u == 0) { fprintf(stderr, "[first-person] his pieces and the picture's eye: %u of 6000 moved on by more than 2 mm, %.2f cm at most\n", off, (double)most); off = 0; most = 0; }
        }
        memcpy(g_pc_fp_moved, s_mine.move, 12);
    }
}
/* for pc_player.c, a film's player: where he looks from and to; and the current in his hands now, not in ten seconds (1 one hand, 2 the ball) */
int pc_fp_looks(float eye[3], float* yaw, float* pitch)
{
    *yaw = s_yaw; *pitch = s_pitch;
    if (!(s_b.w > 0.0f) || !isfinite(s_b.eye[0] + s_b.eye[1] + s_b.eye[2])) return 0;
    memcpy(eye, s_b.eye, 12); return 1;
}
int pc_fp_state(void) { return s_state; }                     /* (pc_player.c) */
void pc_fp_play_now(int which)
{
    act_there();
    s_act.p.last = which == 2 ? FPC_SPARK : FPC_BALL; if (s_act.p.have) s_act.p.last = which == 2 ? FPC_GUN_TWIRL : FPC_GUN_CHARGE;
    s_act.p.next = 0.0f;
}
