/* Row 87 PS3_PC_WALKPREPARE: a character's controller before and after the walkers' job (walk_prepare.cpp), and what the job is given
 * (walk_jobs.cpp). Called by rows 85 and 86 only; no hooks of its own. */
#pragma once
#include "math3d.h"
#include "char_steps.h"

namespace game {

/* walk_prepare.cpp */
void prepareWalk(ppu_context* c, Addr controller);                                       /* 0x1DBFA0 */
void loadSettings(ppu_context* c, Addr controller);                                      /* 0x1D9F90, 0x1D9EB4: only when they are new */
void setAside(ppu_context* c, Addr controller, int32_t rank, int32_t mode, Addr thing);  /* 0x1DABF0 */
void setBodyMode(ppu_context* c, Addr cover, int32_t mode);                              /* 0x1DE860 (r3 = body + 0x800) */
void setWalkState(ppu_context* c, Addr controller, int32_t state);                       /* 0x1DB1CC */
/* walk_jobs.cpp */
void gatherObstacles(ppu_context* c, Addr manager);                                      /* 0x277F3C with 0x1D9C80, 0x1DD4D0 */
void kickWalkers(ppu_context* c, Addr jobs, uint32_t count, Addr people, Addr outlines, Addr fences);     /* 0x352758, count times */
void s4a_prepare_report();
void s4a_walk_jobs_report();

/* 0x4F34C4: x from {x0, x1} to {y0, y1}, kept between them (no way between x0 and x1: y0; NaN: y0) */
PC_INLINE float between(float x, float x0, float x1, float y0, float y1)
{
    const float way = x1 - x0;
    float t = way != 0.0f ? (x - x0) / way : 0.0f;
    if (t > 1.0f) t = 1.0f;
    if (!(t > 0.0f)) t = 0.0f;
    return y0 + t * (y1 - y0);
}

}   /* namespace game */
