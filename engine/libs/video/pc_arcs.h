/* pc_arcs.h -- lightning arcs as small records (pc/arcs, track E1b; PS3_PC_ARCS, default 1).
 *
 * The game side (engine/libs/game/inf2_arcs.c) keeps the arcs' births, lives and ends and publishes ONE record per arc
 * node and drawn frame; everything between an arc's two ends -- the curve, the zigzag, the jitter, the branches' places,
 * the ribbon's width, colours and texture -- is made from the record where it is needed:
 *   on the GPU    one compute invocation per arc or branch (vk_arcs.inc, vulkan/rsx_vk_arcs_glsl.h)
 *   on the CPU    pc_arcs_eval (pc_arcs.cpp, SSE4.1), for a backend without the compute pass and for the odd draw the
 *                 pass is not armed for
 * from ONE source of the maths, pc_arc_eval.h, compiled as GLSL and as C++.
 *
 * A record is an array of 4-float rows ("bits" = the uint's bit pattern in a float):
 *   row 0   bits: arcs in it | bits: whole arcs drawn (they come first) | bits: branches drawn (behind them) | bits: flicker tick
 *   row 1   width polynomial w0 w1 w2 | cosine of the zigzag's cone
 *   row 2   segment length lo, hi - lo | jitter polynomial j0 j1
 *   row 3   j2 | zigzag in: mul, add | zigzag out: mul
 *   row 4   zigzag out: add | texture repeats | texture span | colours (0 = each arc has its own, fixed)
 *   row 5   the ribbon's two corner values | 0 | 0
 *   row 6-7 bits: 8 colours, r in the low byte
 *   then PC_ARC_ROWS rows for each arc: the whole arcs drawn, the branches drawn, arcs only other arcs need
 *   arc 0   start xyz | bits: the seed of its shape
 *   arc 1   end xyz | bits: segments | whole << 8 | colour << 9 | parent's joint << 12 | parent's place in the record << 20
 *   arc 2   direction at the start xyz | half width
 *   arc 3   direction at the end xyz | strength
 *   arc 4   glow | texture position | where on its parent it starts, 0 .. 1 | 0
 *
 * Trails and streaks (PS3_PC_TRAILS; the game side: inf2_trails.c) are records of the same ring, maths in pc_trail_eval.h:
 *   row 0   bits: pieces | kind << 24 | bits: steps of a trail (its points - 1) | bits: the fade picture's record, 0 = none
 *           (in the GPU's copy: its row) | bits: 1 fade by depth, 2 a colour each, 4 turns on and on, colours << 8
 *   row 1   the eye | bits: the game clock
 *   row 2   size polynomial | smallest size / length of the trail (s)
 *   row 3   strength polynomial | largest size          / the pull on the pieces | 0
 *   row 4   fade by distance: far end, 1 / span | turns a second | 0
 *   row 5-7 the view's depth axis | depth fade: mul, add, scale | its polynomial
 *   streak  rows 8-11 the four corners, then PC_STREAK_ROWS a piece: place, bits: when it began | side, life | other side, turn
 *   trail   row 8 the two corners, rows 9-23 bits: 57 colours, then PC_TRAIL_ROWS a piece: place, bits: ticks from now to when
 *           it began (24 bits) | its colour << 24 | speed, life
 *   fade    row 0 bits: PC_REC_FADE << 24, then the projection (3 rows), sub, mul, polynomial, 64 x 36 texels (4 to a row)
 */
#ifndef PC_ARCS_H
#define PC_ARCS_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define PC_ARC_REG        0x0700u   /* the unused graphics register that carries a record's id to the draw */
#define PC_ARC_HEAD       8u        /* rows before the arcs */
#define PC_ARC_ROWS       5u        /* rows of an arc */
#define PC_ARC_MAX        128u      /* arcs in one record */
#define PC_ARC_SEGS       21u       /* segments of a whole arc / of a branch */
#define PC_ARC_BSEGS      7u
#define PC_ARC_WVERTS     (2u * (PC_ARC_SEGS + 1u))
#define PC_ARC_BVERTS     (2u * (PC_ARC_BSEGS + 1u))
#define PC_ARC_WIDX       (6u * PC_ARC_SEGS)
#define PC_ARC_BIDX       (6u * PC_ARC_BSEGS)
#define PC_ARC_TICK       48u       /* game clock units (1/1440 s) the jitter is held for: the 1/30 s of the original */
#define PC_ARC_RECROWS(n) (PC_ARC_HEAD + PC_ARC_ROWS * (n))

/* what a record is: pc_arcs_counts */
enum { PC_REC_ARCS = 1, PC_REC_STREAKS = 2, PC_REC_TRAILS = 3, PC_REC_FADE = 4 };
#define PC_REC_ROWS       1168u     /* rows of the largest record */
#define PC_STREAK_HEAD    12u
#define PC_STREAK_ROWS    3u
#define PC_TRAIL_HEAD     24u
#define PC_TRAIL_ROWS     2u
#define PC_PIECE_MAX      384u      /* pieces in one record: as many as a node ever holds */
#define PC_TRAIL_STEPS    255u
#define PC_FADE_RECROWS   (7u + 576u)
#define PC_REC_LIMIT      1.0e7f    /* no number in a record is larger (the city is 60000 across) */
#define PC_ARC_LEN_LIMIT  8.0f      /* a segment's length factor: the next segment aims from where this one ended, so it multiplies 21 times over */

int pc_arcs_on(void);                                          /* PS3_PC_ARCS (default 1) */
int pc_trails_on(void);                                        /* PS3_PC_TRAILS (default 1) */

/* ---- records from the game's thread to the draw thread. An id stays good for PC_ARC_KEEP further publishes. */
#define PC_ARC_KEEP 4096u
uint32_t pc_arcs_publish(const float (*rows)[4], uint32_t nrows);      /* the record's id; 0 = none (out of memory) */
int      pc_arcs_fresh(uint32_t id);                                   /* 1 = at least half its life is left */
uint32_t pc_arcs_take(uint32_t id, float (*dst)[4], uint32_t cap);     /* a copy; its rows, 0 = gone */
/* what record `id` is (PC_REC_..), 0 = gone. Arcs: a whole arcs, b branches; pieces: a of them, b steps of a trail */
int      pc_arcs_counts(uint32_t id, uint32_t* a, uint32_t* b);
/* the vertices of one piece (of an arc record: 0) and of the whole record, the indices */
uint32_t pc_rec_unit(int kind, uint32_t b);
uint32_t pc_rec_verts(int kind, uint32_t a, uint32_t b);
uint32_t pc_rec_index_count(int kind, uint32_t a, uint32_t b);
/* Every number of a record is made finite and at most PC_REC_LIMIT when it is published, whatever the game's data was: NaN
 * becomes 0. PS3_PC_ARCS_NANCHECK=1 (debug, off) says where that changed anything and looks at the vertices as well.
 * Returns how many numbers were changed. */
uint32_t pc_rec_bound(float (*rows)[4], uint32_t nrows);

/* ---- the CPU's way: the drawn arcs' vertices, whole arcs first. slot[4]: the place (in 4-float units) of the position,
 * colour, direction and corner in a vertex, -1 = the vertex has none; nslots 4-float units to a vertex (the others are
 * 0 0 0 1). Returns the vertices written; 0 = does not fit. */
uint32_t pc_arcs_eval(const float (*rec)[4], uint32_t nrows, const int8_t slot[4], uint32_t nslots, float* out, uint32_t cap_verts);
/* the triangle list for those vertices; returns the indices */
uint32_t pc_arcs_indices(uint32_t whole, uint32_t branches, uint32_t* out);
uint32_t pc_rec_indices(int kind, uint32_t a, uint32_t b, uint32_t* out);      /* of any record */

/* ---- what the game side keeps of a new arc's shape (constant for its life): the joints of arc `idx` without jitter,
 * how far the zigzag leaves the curve and, at joint `light`, the curve parameter and the offset from the curve */
typedef struct {
    float joint[PC_ARC_SEGS + 1u][4];
    float zig;                  /* furthest distance from the curve, as a part of the curve's length */
    float light_t, light_off[3], length;
} pc_arc_shape;
void pc_arcs_shape(const float (*rec)[4], uint32_t nrows, uint32_t idx, uint32_t light, pc_arc_shape* out);

/* the jitter's three numbers (-1 .. 1) of a joint in a tick: what the shaders use */
void pc_arcs_jitter(uint32_t seed, uint32_t tick, uint32_t joint, float out[3]);

#ifdef __cplusplus
}
#endif
#endif
