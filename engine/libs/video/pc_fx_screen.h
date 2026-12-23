/* pc_fx_screen.h -- (pc/fx) what a particle emitter covers on the screen, for the effects' smaller layer and the skipping of
 * unseen draws (rsx_post.inc): its particles are on the GPU, so the box and the size its packet carries stand for them.
 * The box is never too small (pc_fx.c, bounds()). The size is that of a usual large particle, not of the largest: a wrong
 * guess leaves a draw sharp, never a small spark blurred. */
#ifndef PC_FX_SCREEN_H
#define PC_FX_SCREEN_H
#include "pc_fx.h"
#include "rsx_post_table.h"

/* 1 = known (b filled, as rsx_fx_card fills it for each card), 0 = numbers that are none */
static inline int pc_fx_screen(const pc_fx_box* e, float share, const rsx_fx_view* v, rsx_fx_bounds* b)
{
    float half2 = 0;
    for (int c = 0; c < 3; c++) {
        if (!(fabsf(e->at[c]) < 1e8f) || !(e->half[c] >= 0.0f && e->half[c] < 1e8f)) return 0;
        half2 += e->half[c] * e->half[c];
    }
    if (!(e->size >= 0.0f && e->size < 1e6f)) return 0;
    b->n += e->live;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, w0 = 1e30f, w1 = -1e30f;
    for (int k = 0; k < 8; k++) {
        const float x = e->at[0] + (k & 1 ? e->half[0] : -e->half[0]), y = e->at[1] + (k & 2 ? e->half[1] : -e->half[1]),
                    z = e->at[2] + (k & 4 ? e->half[2] : -e->half[2]);
        const float w = x * v->m[0][3] + y * v->m[1][3] + z * v->m[2][3] + v->m[3][3];
        if (!(fabsf(w) < 1e30f)) return 0;
        if (w < w0) w0 = w;
        if (w > w1) w1 = w;
        if (!(w > 1.0f)) continue;
        const float px = v->vt[0] + (x * v->m[0][0] + y * v->m[1][0] + z * v->m[2][0] + v->m[3][0]) * v->vs[0] / w;
        const float py = v->vt[1] + (x * v->m[0][1] + y * v->m[1][1] + z * v->m[2][1] + v->m[3][1]) * v->vs[1] / w;
        if (!(fabsf(px) < 1e30f) || !(fabsf(py) < 1e30f)) return 0;
        if (px < x0) x0 = px;
        if (px > x1) x1 = px;
        if (py < y0) y0 = py;
        if (py > y1) y1 = py;
    }
    if (w1 <= 0.0f) return 1;                                         /* wholly behind the camera */
    if (!(w0 > 1.0f)) { x0 = v->sx0; y0 = v->sy0; x1 = v->sx1; y1 = v->sy1; w0 = 1.0f; }   /* it reaches the camera: anywhere */
    const float full = (x1 - x0) * (y1 - y0);
    if (x0 < v->sx0) x0 = v->sx0;
    if (y0 < v->sy0) y0 = v->sy0;
    if (x1 > v->sx1) x1 = v->sx1;
    if (y1 > v->sy1) y1 = v->sy1;
    if (!(x1 > x0) || !(y1 > y0)) return 1;                           /* off the screen */
    b->shown += e->live ? e->live : 1u;
    if (w0 < b->w0) b->w0 = w0;
    if (w1 > b->w1) b->w1 = w1;
    if (x0 < b->x0) b->x0 = x0;
    if (y0 < b->y0) b->y0 = y0;
    if (x1 > b->x1) b->x1 = x1;
    if (y1 > b->y1) b->y1 = y1;
    /* a particle in the middle; the camera inside the box: one half the box away */
    float cw = e->at[0] * v->m[0][3] + e->at[1] * v->m[1][3] + e->at[2] * v->m[2][3] + v->m[3][3];
    const float far_enough = 0.5f * sqrtf(half2) * v->nw;
    if (cw < far_enough) cw = far_enough;
    if (cw < 100.0f) cw = 100.0f;
    const float s = 0.5f * (v->nx + v->ny) / cw, a = e->size * s;     /* guest pixels per unit there; its side */
    if (a * v->k > b->big) b->big = a * v->k;
    if (a * v->k > b->thin) b->thin = a * v->k;
    if (full > 0.0f) {
        const float area = (float)e->live * share * a * a * ((x1 - x0) * (y1 - y0) / full) / (v->w * v->h);
        b->area += area < 8.0f ? area : 8.0f;
    }
    return 1;
}
#endif
