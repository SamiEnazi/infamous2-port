/* pc_blend.h -- where an object is DRAWN (work/maps/pc-game-blueprint.md, track W2a).
 *
 * With the world clock (inf2_worldclock.h) an object is updated 30, 15 or 7.5 times a second and drawn at the screen's
 * rate. Drawing therefore shows a blend of the object's last two states. This file owns that blend for places (position,
 * rotation, scale, and the matrices of a model's joints). The skin palettes are track W2b's; what they share is below.
 *
 * How the renderer gets the blended place without any reader being changed: the game's draw code never holds a matrix, it
 * follows one of two pointers to it (a job's list has a third).
 *   node + 0xF8       -> the node's matrices, 64 bytes each: [0] the node itself, [joint + 1] a joint (world space)
 *   instance + 0x1C   -> the same array, copied when the draw instance is made (0x4A91EC)
 * For a blended object both are pointed at a block of ours that holds the blended matrices:
 *   instance + 0x1C   from the start of the scene walk (or the object's first cull in it) until the next walk. Only
 *                     drawing reads it; the one other reader (0x66BDDC, an object's box) is given the game's own.
 *   node + 0xF8       only while the scene walk 0x2E7BEC runs (lights, emitters, ribbons, attached things look here).
 *   list entry + 8    of a zone's flat list (0x2EC214), as long as instance + 0x1C: only the jobs 208 and 209 read it.
 * The game's own matrices (node + 0xB0, the joint array) are never written, so its code cannot read a blended place.
 *
 * Everything that is updated every frame, did not move or stands still in its parent keeps the game's pointers: it is drawn
 * from the same bytes as before.
 */
#ifndef PC_BLEND_H
#define PC_BLEND_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void pcb_install(void);                 /* PS3_PC_BLEND (default 1; 0 = no hooks at all), one call from inf2_dlogic_install */

/* Main thread, around the scene walk (called by this file's own hook of 0x2E7BEC). dt = this drawn frame's game seconds. */
void pcb_walk_begin(float dt);
void pcb_walk_end(void);

/* Main thread, inside the walk: this draw instance is about to be culled or drawn. Cheap when called again. A PC cull that
 * replaces 0x139460 / 0x183ABC (tracks R1b, R1c) must call it before it, or a job, reads instance + 0x1C. What the world
 * clock holds back, and what hangs on it, is done before the walk starts and needs no call: the jobs draw most of it from
 * lists nobody on the main thread goes through. */
void pcb_touch(uint32_t instance);
void pcb_forget(uint32_t instance);     /* the draw instance is about to be freed (0x138288); any thread */

/* ---- for the skin palettes (track W2b, branch pc/skin) ----------------------------------------------------------------
 *
 * WHICH ROOT: a skinned object's root is the matrix its pose was made with: entry 0 of *(node + 0xF8), the same one that is
 * kept in front of each palette (model + 0x1F0 + 96 * which). It is NOT node + 0xB0, which may already be ahead of the pose.
 *
 * HOW: there is no separate root blend. The palette's matrices are in the world, so are the joints here, and both take
 *
 *     drawn = lerp(older, newer, t) + move     each matrix element, straight; t = pcb_share(wc_alpha(pcb_clock(the model)))
 *
 * for the root, every bone, every rigid part and every joint something hangs on. With the same t the body and what it holds
 * are one, because a palette matrix is a constant times its joint and the lerp is linear. What both sides need for it is
 * below and nowhere else: pcb_share (t), pcb_put_there ("it was put there, do not blend"), pcb_clock (whose updates).
 *
 * pc_skin.c calls pcb_skin once per character and drawn frame (its first draw, on the main thread, after its cull). What
 * it says is final: below 1 the body is blended by it, whatever pc_skin.c measures itself. `move` eases a step out: when a
 * character changes its tier (hit, aimed at: every frame from now on) the picture is up to one update behind and the body
 * would jump ahead by that. As long as nobody calls it, move is 0 here as well and both stay together. */
typedef struct {
    float t;                            /* 0..1; 1 = only the newer pose */
    float move[3];                      /* cm, world: added to the drawn place of every bone */
    uint32_t serial;                    /* wc_serial of the newer state */
} pcb_skin_t;
int pcb_skin(uint32_t node, pcb_skin_t* out);           /* 0 = not followed here: what it holds is in its newer state, so is the body */
int pcb_on(void);                                       /* 0 = switched off or no hook slots: nothing is blended */

/* Whose updates an object follows: itself, or the first of what it hangs on that the world clock knows (the world tick
 * runs what hangs together in one frame). None of them known: the node. */
uint32_t pcb_clock(uint32_t node);

/* How much of the newer state is drawn, for skinned objects; not a number: all of it */
static inline float pcb_share(float t) { return t > 0.9995f ? 1.0f : t > 0.0f ? t : t == t ? 0.0f : 1.0f; }

/* Did a skinned object's root do something between two states that no body does? 60 m/s and a metre to spare; more than 60
 * degrees about any axis (half way a blend of matrices is as thin as the cosine of half the angle); more than 0.25 s. Not
 * finite: yes. Row matrices as the game keeps them, the place in row 3, cm; seconds = the game's time between them. */
enum { PCB_GOES_ON = 0, PCB_LATE, PCB_FAR, PCB_TURNED };
static inline int pcb_put_there(const float from[4][4], const float to[4][4], float seconds)
{
    if (seconds < 0.0f) seconds = 0.0f;
    if (!(seconds <= 0.25f)) return PCB_LATE;
    const float x = to[3][0] - from[3][0], y = to[3][1] - from[3][1], z = to[3][2] - from[3][2], far_ = 100.0f + 6000.0f * seconds;
    if (!(x * x + y * y + z * z <= far_ * far_)) return PCB_FAR;
    for (int i = 0; i < 3; i++) {
        const float* a = from[i]; const float* b = to[i];
        const float ab = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        const float aa = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], bb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
        if (!(ab > 0.0f) || !(ab * ab >= 0.25f * aa * bb)) return PCB_TURNED;
    }
    return PCB_GOES_ON;
}

/* ---- for everybody else that wants to know where something is on the screen (sound, PC effects, PC lights) ----
 * joint -1 = the node itself. Row matrix as the game keeps it, in host floats. 1 = blended, 0 = the game's own matrix.
 * Main thread; it is the place of the last drawn frame. */
int pcb_drawn_matrix(uint32_t node, int32_t joint, float m[4][4]);

/* [debug] is this object drawn between two updates now, and why not? For the debug tool (F4), main thread, after the walk.
 * *share: how much of the newer state is drawn; *left: frames that PCB_SAY_LIVE still lasts */
enum { PCB_SAY_OFF, PCB_SAY_EVERY, PCB_SAY_BARE, PCB_SAY_HIDDEN, PCB_SAY_NOT_SEEN,       /* switched off; updated every frame; nothing is */
       PCB_SAY_NO_PLACE, PCB_SAY_LIVE, PCB_SAY_FIRST, PCB_SAY_STILL, PCB_SAY_BLENDED };  /* drawn of it; hidden; nobody drew it yet; its */
int pcb_explain(uint32_t node, float* share, uint32_t* left);   /* place is no number; moved every frame by something else; no two states yet; did not move */

/* counts since the start (tests, the [pcblend] line) */
typedef struct {
    uint64_t frames, tracked, moved, joints, snaps, teleports, eased, attached, lost;
    uint64_t listed;                    /* entries of the zones' flat lists (jobs 208, 209) pointed at a block */
} pcb_stats_t;
void pcb_stats(pcb_stats_t* out);

#ifdef __cplusplus
}
#endif
#endif
