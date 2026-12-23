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
    /* When its new particles are born. The job lays them over the step to come, now .. now + dt; with steps of differing length
     * that leaves gaps and clumps. Here they go on where the emitter's last ones ended and reach to its next expected turn:
     * birth = now + birth_at + (the job's birth - now) * birth_scale. At a constant rate that is 0 and 1, the job's own times;
     * birth_scale 0 = the job's. (pc_fx_births works the two out) */
    float birth_at, birth_scale;
    /* An emitter that comes from the CPU: its living particles as job 201 left them (guest memory, 32 bytes each), standing at
     * tick old_at. They come behind the new ones in births[], where and as fast as they are. */
    const uint8_t* old; uint32_t n_old; int32_t old_at;
} pc_fx_src;

void pc_fx_build_globals(const uint8_t* S, fxg_globals* g);
/* e: everything but slot, indexes, births' place, colliders' place, ticks, edges and mask. coll: FXG_COLL_WORDS a
 * collider. births: FXG_BIRTH_WORDS each, numbered from 0. Returns how many there are; -1 = not on the GPU. */
int pc_fx_build(const pc_fx_src* in, fxg_em* e, float* coll, uint32_t* births);
/* lm (rows; the particles' space -> the world) and its inverse alone. 0 = not a usable matrix. */
int pc_fx_build_matrices(fxg_em* e, const float lm_rows[3][4], const double* org);
/* *until = the tick the emitter's births reach to (0 = its first turn); now, its own step and its expected next step in ticks */
static inline void pc_fx_births(pc_fx_src* q, int32_t* until, int32_t now, int32_t step, int32_t next)
{
    if (step < 1) step = 1;
    if (next < 1) next = step;
    int32_t from = *until ? *until - now : 0;
    if (from < -720 || from > 720) from = 0;                 /* the clock was put back, or it slept: start again */
    int32_t len = next - from;                               /* at least a quarter of its time, at most eight times */
    if (len < step / 4 + 1) len = step / 4 + 1;
    if (len > 8 * step) len = 8 * step;
    q->birth_at = (float)from; q->birth_scale = (float)len / (float)step;
    *until = now + from + len;
    if (!*until) *until = 1;
}
#endif
