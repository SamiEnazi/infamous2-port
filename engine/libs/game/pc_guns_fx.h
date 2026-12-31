/* pc_guns_fx.h -- how Cole's guns look: lightning, flashes, fences, sparks, light. Our own drawing, nothing of the game's.
 *
 * Out of what pc_guns.h publishes (the state, everything that flies) and the camera of the picture being drawn, one call makes one
 * list of triangles, a few marks on surfaces, a few lights and the tick at the reticle. No memory is asked for, nothing is loaded:
 * every shape comes out of numbers, every number out of a shot's id and the game's clock, so 30 and 300 pictures a second show the
 * same. rsx_guns_fx.inc calls it on the draw thread, vk_guns_fx.inc draws it.
 *
 * The look of a bullet or a gun is a row of numbers (k_look in pc_guns_fx.c): a new one is a new row. */
#ifndef PC_GUNS_FX_H
#define PC_GUNS_FX_H
#include "pc_guns.h"

#ifdef __cplusplus
extern "C" {
#endif

/* the camera of the picture: ahead, right, up of length 1; tan = tangents of half the view; px = the picture's height in pixels */
typedef struct { float eye[3], ahead[3], right[3], up[3], tan[2], px; } pc_gfx_view;
/* (draw thread) the view a draw call really has, out of its own matrix (rows x, y, w; places are against org): the game shakes the eye a few cm after its
 * camera is written down, and at arm's length that is half a hand. 0 = not a view. pc_gfx_drawn_at: Cole was drawn with it; pc_gfx_drawn_is: c -> that view,
 * when it is the same camera; pc_gfx_drawn_none: a new picture begins */
int pc_gfx_drawn_of(const uint32_t rows[4][4], const float org[3], pc_gfx_view* o);
void pc_gfx_drawn_at(const pc_gfx_view* v);
int pc_gfx_drawn_is(pc_gfx_view* c);
void pc_gfx_drawn_none(void);

/* what a triangle is of (`kind`) */
enum { PC_GFX_BOLT,                 /* a piece of a line of light: v -1 .. 1 across, p = the core's share of the half width */
       PC_GFX_GLOW,                 /* round: u, v -1 .. 1, p = how pointed, q = its radius (soft where it meets things) */
       PC_GFX_BURST,                /* a flash with rays: p = which one, q = its radius */
       PC_GFX_RING,                 /* round, only the edge: p = thickness (share), q = its radius */
       PC_GFX_MARK,                 /* on a surface: p = which mark; the pixel's own place decides (pc_gfx_mark) */
       PC_GFX_FLAT,                 /* on the finished picture: x, y in -1 .. 1 (y up), v across, no depth */
       PC_GFX_LIVE,                 /* a ribbon in which strands run (../video/pc_fp_fx_eval.h): u = cm along it, v -1 .. 1 across, p = its half width, q = how much hair */
       PC_GFX_BALL,                 /* round: a ball of strands of half that radius; p = how wild, q = its radius */
       PC_GFX_ORB,                  /* the ColeRay's ball: dark, with a burning rim and arms that turn into it. a = how close to its burst, p = seconds, q = its radius */
       PC_GFX_SCOPE };              /* the scope, on the finished picture: u, v in half heights from the middle; p = how open, q = how far the gun is again, a = seconds since the shot */
typedef struct { float x, y, z;     /* from the camera: right, up, ahead (cm) */
                 float u, v, r, g, b;    /* light it adds; above 1 = burnt out */
                 float a;           /* how much of the picture behind it goes away at the middle (0 .. 1) */
                 float kind, p, q; } pc_gfx_vert;
/* a mark on whatever surface is there: from the camera as above; kind 0 a scorch with dying sparks in it, 1 a wave going out,
 * 2 current under the skin (along: which way it runs) */
typedef struct { float at[3], radius; float n[3], seed; float col[3], kind; float t, wide, along, from; } pc_gfx_mark;      /* from: what is nearer to the eye than this is not marked (0: all is) */
/* a round light in the world. in: full up to there, out: nothing from there on */
typedef struct { float at[3], in, out, col[3]; } pc_gfx_light;

/* what colour Cole's electricity has (any thread): 0 = as it was made, blue; else 0x01RRGGBB: what is blue in all this takes that colour, with its whites kept.
 * The game's side sets it: the player's lightning colour, else red-orange while he is infamous. Bullets with a colour of their own keep it */
extern volatile uint32_t g_pc_gfx_tint;
extern int (*g_pc_gfx_wet)(const float at[3]);     /* (rsx_hits_fx.inc) is that place on water? NULL: nobody knows */

#define PC_GFX_VERTS 12288
#define PC_GFX_IDX   36864
#define PC_GFX_MARKS 16
#define PC_GFX_LIGHTS 8
typedef struct {
    pc_gfx_vert* v; uint16_t* ix; int nv, ni;               /* the world's */
    int tick_i, tick_n;                                     /* the reticle's: behind them in ix, `tick_n` indexes from tick_i on */
    pc_gfx_mark mark[PC_GFX_MARKS]; int n_mark;
    pc_gfx_light light[PC_GFX_LIGHTS]; int n_light;
    float time;                                             /* 0 .. 64 s, for what moves in the shader */
    int lost;                                               /* there was no room for some of it (a count for the log) */
} pc_gfx_scene;

/* ---- the draw thread, once a picture ---- */
/* what is newest in pc_guns.h; 0 = nothing to draw at all, and nothing below has to be called */
int pc_guns_fx_take(double wall);      /* wall: seconds of any clock that never stands */
/* picks the frame this picture shows (its camera), then the lights and shapes. s->v and s->ix are given */
void pc_guns_fx_build(const pc_gfx_view* view, pc_gfx_scene* s);
/* (rsx_hits_fx.inc) current that runs over what was hit: `count` crooked arcs from `at` along the surface with the normal n, `leaps` of them through the air. They are put behind
 * what is in s already. i: how bright, now: seconds, `seed`: which hit */
void pc_guns_fx_arcs(const pc_gfx_view* view, pc_gfx_scene* s, const float at[3], const float n[3], uint32_t seed, int count, int leaps, float reach, float i, double now);
/* the same out of values that are handed in (the tests): `keep` is the marks' memory, all zero at first */
typedef struct pc_gfx_keep pc_gfx_keep;
/* how much of the game's own glow at his gun hand is to be drawn (1 = all of it, no gun is out), and where that hand is; any thread */
float pc_guns_fx_hand(float hand[3]);
int pc_guns_fx_on_him(const float p[3], const float hand[3]);
void pc_guns_fx_make(const pc_gfx_view* view, const pc_guns_state* st, const pc_shot* shot, int n, pc_gfx_keep* keep, pc_gfx_scene* s);
unsigned pc_guns_fx_keep_bytes(void);

/* ---- Cole's arm, for the lightning that runs down it: the pose may tell it every frame (any thread), in the world, in cm; `frame` as
 * pc_guns_set_muzzle's. Nobody tells: it is guessed from the muzzle and from where he stands ---- */
void pc_guns_fx_set_arm(const float shoulder[3], const float elbow[3], const float hand[3], uint32_t frame);

/* ---- PS3_PC_GUNS_FX_TEST=<steps>: made-up shots in a made-up street in front of the camera, without the shooting (pc_guns_fx_test.c) */
typedef struct { pc_guns_state st; int n; pc_shot shot[PC_SHOTS_MAX]; float muzzle[3], dir[3], foe[3], cole[3], back; int step; int more; float foes[2][3]; } pc_guns_fx_play;      /* foes: two more people, when `more` */
int pc_guns_fx_test_on(void);
/* the street's corner is under the first camera it sees. now: seconds (< 0: the computer's clock); steps: NULL = the switch's */
void pc_guns_fx_test_play(const pc_gfx_view* view, double now, const char* steps, pc_guns_fx_play* out);
void pc_guns_fx_test_keep(pc_gfx_keep* keep, const pc_guns_fx_play* t);        /* the muzzle of the made-up picture */

#ifdef __cplusplus
}
#endif
#endif
