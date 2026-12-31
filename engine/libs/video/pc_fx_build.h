/* pc_fx_build.h -- from the game's particle data to the GPU's (native_jobs/job201_fx.c), engine only. */
#ifndef PC_FX_BUILD_H
#define PC_FX_BUILD_H
#include "pc_fx_gpu.h"

typedef struct pc_fx_src {
    const uint8_t* S;              /* job 201's block as in guest memory, 1024 bytes */
    const uint8_t* coll;           /* the colliders: 64 bytes each, S + 0x3E1 of them */
    const uint8_t *blk, *pts, *tri;/* the birth block (or NULL), a mesh's points and triangles */
    const uint8_t* trail; uint32_t trail_bytes;   /* the trail entries, 48 bytes each, or NULL */
    const float* motion;           /* acceleration xyz, drag; axis xyz, turn rate. NULL: out of S + 0x330 */
    double org[3];                 /* the point the positions are counted from */
    float dt;                      /* the emitter's OWN step in seconds (its owner's turn on the world clock). S + 0x124 is the
                                    * effects manager's copy of the frame's length (0xA7FA80 + 0x1B4), written once for all
                                    * emitters, and wc_enter does not replace it: it is not read here. 0 = take that copy
                                    * (a recorded job, the tests) */
    /* When its new particles are born. The game counts them (n = whole part of what was left + rate x step) and gives each the
     * moment its count passed a whole number: now - (left + i) x T, T = the time between two (block +0xE0 = -left x T, +0xE4 = -T:
     * both negative). Those moments are T apart whatever the steps, but they lie in the step that has passed: with a turn every
     * frame a particle shows a frame late, with one every 48 to 192 ticks that much late, and the one before it may be gone by
     * then. A mission's sign (one at a time, for 0.1 s) was missing half of the time, more the further away it was (v0.7.0).
     * So the step's births are laid over the time to come, in their order and as far apart:
     * birth = now + birth_at + (the game's moment - now + birth_step) x birth_scale; at a steady rate of turns the scale is 1.
     * birth_scale 0 = the game's moments. (pc_fx_births works them out) */
    float birth_at, birth_scale, birth_step;
    /* An emitter that comes from the CPU: its living particles as job 201 left them (guest memory, 32 bytes each), standing at
     * tick old_at. They come behind the new ones in births[], where and as fast as they are. */
    const uint8_t* old; uint32_t n_old; int32_t old_at;
    /* (more particles) more: so many extra ones for each the game has born (0 = the game's own number, 0.5, 1, 2 .. 7), of the kinds
     * that fly along their speed (sparks, embers, drops); smoke: the spinning cards too (smoke, dust, debris). max_all: extra
     * ones are only added while a step's particles are fewer than this. added: how many it were (or NULL) */
    float more; int smoke; uint32_t max_all; uint32_t* added;
    /* dim = how much of the extra ones' light is taken away (0 .. 1), smoke_dim: the spinning cards'; smoke_more: the most extra
     * cards a card (they fill the screen: fire turns white, and the fps go there). life: each extra spark (not smoke) lives
     * 1 .. so many times as long (0 or 1 = the game's time), so it falls further and bounces more often */
    float dim, smoke_dim, smoke_more, life;
    /* split: with the air as a fluid, so many extra ones for each card of smoke; all of them are small then (the mark 2 in word 7) */
    float split;
    int real;                      /* 1 = smoke and dust move and shade as FXG_SMOKE says (pc_fx_gpu.h). It gets no extra cards: its puffs
                                    * have wisps of their own and stay longer, and three times the cards cost 9 of 57 fps on a Radeon 660M */
} pc_fx_src;

void pc_fx_build_globals(const uint8_t* S, fxg_globals* g);
/* e: everything but slot, indexes, births' place, colliders' place, ticks, edges and mask. coll: FXG_COLL_WORDS a
 * collider. births: FXG_BIRTH_WORDS each, numbered from 0. Returns how many there are; -1 = not on the GPU. */
int pc_fx_build(const pc_fx_src* in, fxg_em* e, float* coll, uint32_t* births);
/* lm (rows; the particles' space -> the world) and its inverse alone. 0 = not a usable matrix. */
int pc_fx_build_matrices(fxg_em* e, const float lm_rows[3][4], const double* org);
/* A birth, in ticks from now: its moment = the game's, in ticks from now (0 or less) */
static inline float pc_fx_birth(const pc_fx_src* q, float moment) { return q->birth_at + (moment + q->birth_step) * q->birth_scale; }
/* *until = the tick the emitter's births reach to (0 = its first turn); now, its own step and its expected next step in ticks,
 * and a frame's. The births of a step of n ticks fill n ticks, so none comes early or late for a turn that did; they reach a
 * frame further than the next turn is expected. Only when that is not so (the first turn, another rate of turns) they are
 * spread or drawn together */
static inline void pc_fx_births(pc_fx_src* q, int32_t* until, int32_t now, int32_t step, int32_t next, int32_t frame)
{
    if (step < 1) step = 1;
    if (next < 1) next = step;
    if (frame < 1) frame = 1;
    if (frame > next) frame = next;
    int32_t from = *until ? *until - now : 0;
    if (from < -720 || from > 720) from = 0;                 /* the clock was put back, or it slept: start again */
    int32_t len = step;
    if (from + step < next || from + step > next + 3 * frame) {
        len = next + frame - from;                           /* at least three quarters of its time, at most eight times */
        if (len < step - step / 4) len = step - step / 4;
        if (len > 8 * step) len = 8 * step;
    }
    q->birth_at = (float)from; q->birth_scale = (float)len / (float)step; q->birth_step = (float)step;
    *until = now + from + len;
    if (!*until) *until = 1;
}
#endif
