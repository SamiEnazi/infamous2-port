/* pc_fp_show.h -- first person: what the current does while he plays with it, step by step beside the clip (pc_fp_clips.h): where the single spark is
 * on his fingers or in the air, where the ball is, what bursts when. In: a clip's time and where his hands are; out: pc_fp_sparks. The preview
 * runs the same. */
#ifndef PC_FP_SHOW_H
#define PC_FP_SHOW_H
#include "pc_fp_clips.h"
#include "pc_fp_sparks.h"
typedef struct { float trail[PC_FP_TRAIL][3], launch[3], since, v[9]; int trails, events; pc_fp_event ev[PC_FP_EVENTS]; uint32_t count; } fps_show;

/* a place on the hand: -1 between thumb and first finger, 0 .. 3 on the back of the fingers, 4 on the thumb's nail, 5 in the palm */
static inline void fps_place(const pc_fp_hand_at* h, int k, float o[3])
{
    for (int i = 0; i < 3; i++) {
        if (k < 0) o[i] = 0.5f * (h->tip[0][i] + h->tip[1][i]);
        else if (k < 4) o[i] = 0.42f * h->knuckle[1 + k][i] + 0.58f * h->mid[1 + k][i] - 1.75f * h->way[i];
        else if (k == 4) o[i] = h->tip[0][i] + (i == 1 ? 1.5f : i == 2 ? -0.5f : 0.0f);
        else o[i] = h->palm[i] + 2.2f * h->way[i];
    }
}
static inline void fps_burst(fps_show* w, int kind, float power, const float at[3], const float way[3])
{
    int to = w->events < PC_FP_EVENTS ? w->events++ : 0;
    if (to == 0 && w->events == PC_FP_EVENTS) for (int i = 1; i < PC_FP_EVENTS; i++) if (w->ev[i].age > w->ev[to].age) to = i;
    pc_fp_event* e = &w->ev[to]; e->kind = kind; e->age = 0.0f; e->power = power; e->seed = 0x9E37u * ++w->count;
    for (int i = 0; i < 3; i++) { e->at[i] = at[i]; e->way[i] = way[i]; }
}
/* before it: o->gun, .muzzle, .way, .drum say where the gun is. c = NULL: nothing runs, what is there dies away. t: the clip's time now, was dt ago. on: which hands are in the picture */
static inline void fps_step(fps_show* w, const fpc_clip* c, float t, float dt, int mirror, const pc_fp_hand_at hand[2], int on, pc_fp_sparks* o)
{
    static const fpc_glow none; const fpc_glow g = c && c->glow ? fpc_glow_at(c->glow, c->glows, c->loop ? 1.0f : t) : none;
    const float k = 1.0f - expf(-26.0f * dt), to[9] = { g.left, g.right, g.vein * (g.left > 0.0f ? 1.0f : 0.0f), g.vein * (g.right > 0.0f ? 1.0f : 0.0f), g.ball, g.wild, g.bead, 0.0f, o->gun ? g.feed : 0.0f };
    for (int i = 0; i < 9; i++) if (i != 7) w->v[i] += (to[i] - w->v[i]) * k;
    const int a = mirror ? 1 : 0;                        /* the hand that is written as the left one */
    o->power[a] = w->v[0]; o->power[!a] = w->v[1]; o->vein[a] = w->v[2]; o->vein[!a] = w->v[3];
    o->ball = w->v[4]; o->wild = w->v[5]; o->bead = w->v[6]; if (g.radius > 0.0f) w->v[7] = g.radius; o->radius = w->v[7]; o->feed = w->v[8] > 0.02f && on >> 1 & 1 && o->gun ? w->v[8] : 0.0f;
    for (int i = 0; i < w->events; i++) { w->ev[i].age += dt; if (w->ev[i].age > 1.3f) { w->ev[i] = w->ev[--w->events]; i--; } }
    /* the ball: between the palms, or riding on one of them */
    float centre[3], seat[2][3];
    for (int h = 0; h < 2; h++) for (int i = 0; i < 3; i++) seat[h][i] = hand[h].palm[i] + (o->radius * 0.92f + 1.2f) * hand[h].way[i];
    { const float s = mirror ? -g.side : g.side, u = 0.5f + 0.5f * s, b = 1.0f - fabsf(s);
      for (int i = 0; i < 3; i++) centre[i] = b * (0.5f * (hand[0].palm[i] + hand[1].palm[i]) + 0.45f * (hand[0].way[i] + hand[1].way[i])) + (1.0f - b) * (u < 0.5f ? seat[0][i] : seat[1][i]) + (i == 1 ? g.hop : 0.0f); }
    for (int i = 0; i < 3; i++) o->centre[i] = centre[i];
    if (on != 3) o->ball = 0.0f;
    /* the single spark */
    if (on & (1 << a)) {
        float p[3], q[3]; const float r = g.run < -1.0f ? -1.0f : g.run > 5.0f ? 5.0f : g.run; const int n = (int)floorf(r); const float u = r - (float)n;
        fps_place(&hand[a], n, p); fps_place(&hand[a], n < 5 ? n + 1 : 5, q);
        if (n < 4 || u < 0.02f) for (int i = 0; i < 3; i++) w->launch[i] = n == 4 ? p[i] : w->launch[i];
        else for (int i = 0; i < 3; i++) p[i] = w->launch[i];             /* it has left the hand */
        const float up = r > 0.0f && r < 3.0f ? 0.30f * cosf(6.2831853f * r) : 0.0f, e = n == 4 ? u : u * u * (3.0f - 2.0f * u);
        for (int i = 0; i < 3; i++) p[i] += (q[i] - p[i]) * e - up * hand[a].way[i] + (i == 1 && r > 4.0f ? g.hop : 0.0f);
        w->since += dt; int steps = (int)(w->since * 60.0f); w->since -= (float)steps / 60.0f; if (steps > PC_FP_TRAIL) steps = PC_FP_TRAIL;
        if (!w->trails || g.bead < 0.01f) { for (int j = 0; j < PC_FP_TRAIL; j++) for (int i = 0; i < 3; i++) w->trail[j][i] = p[i]; w->trails = 1; }
        for (; steps > 0; steps--) { for (int j = PC_FP_TRAIL - 1; j > 0; j--) for (int i = 0; i < 3; i++) w->trail[j][i] = w->trail[j - 1][i]; }
        for (int i = 0; i < 3; i++) w->trail[0][i] = p[i];
    } else o->bead = 0.0f;
    for (int j = 0; j < PC_FP_TRAIL; j++) for (int i = 0; i < 3; i++) o->trail[j][i] = w->trail[j][i];
    /* what bursts */
    if (c && !c->loop) for (int i = 0; i < c->events; i++) {
        const fpc_event* e = &c->event[i]; if (!(e->t <= t && e->t > t - dt)) continue;
        if (e->hand == 2) { if (on == 3) { const float up[3] = { 0, 1, 0 }; fps_burst(w, e->kind, e->power, centre, up); } continue; }
        if (e->hand >= 4) { if (o->gun) { const float up[3] = { 0, 1, 0 }; fps_burst(w, e->kind, e->power, e->hand == 4 ? o->muzzle : o->drum, e->hand == 4 ? o->way : up); } continue; }
        for (int h = 0; h < 2; h++) {
            if (e->hand < 2 ? h != (e->hand ^ a) : 0) continue;           /* 3 = each of them */
            if (!(on & (1 << h))) continue;
            const pc_fp_hand_at* s = &hand[h]; float at[3], way[3];
            if (e->kind == PC_FP_SNAP) fps_place(s, -1, at); else if (e->kind == PC_FP_SHAKE) for (int k2 = 0; k2 < 3; k2++) at[k2] = 0.5f * (s->tip[2][k2] + s->tip[3][k2]); else fps_place(s, 5, at);
            for (int k2 = 0; k2 < 3; k2++) way[k2] = e->kind == PC_FP_SHAKE ? s->tip[2][k2] - s->knuckle[2][k2] : s->way[k2] + (s->tip[2][k2] - s->knuckle[2][k2]) * 0.06f;
            fps_burst(w, e->kind, e->power, at, way);
        }
    }
    o->events = w->events; for (int i = 0; i < w->events; i++) o->ev[i] = w->ev[i];
    for (int h = 0; h < 2; h++) { o->hand[h] = hand[h]; if (!(on & (1 << h)) || o->power[h] < 0.01f) o->power[h] = o->vein[h] = 0.0f; }
    if (o->ball < 0.01f) o->ball = 0.0f;
    if (o->bead < 0.01f) o->bead = 0.0f;
}
/* his hands are never quite still, less so when it is hard to hold: on top of the clip */
static inline void fps_alive(float h[2 * FPC_N], float tense, float t)
{
    if (!(tense > 0.001f)) return;
    for (int s = 0; s < 2; s++) {
        float* o = h + s * FPC_N; const float f = s ? 1.9f : 0.0f;
        o[0] += 0.10f * tense * sinf(t * 83.0f + f); o[1] += 0.15f * tense * sinf(t * 71.0f + 1.3f + f) * (0.6f + 0.4f * sinf(t * 9.0f + f)); o[2] += 0.14f * tense * sinf(t * 91.0f + 2.1f + f) * (0.6f + 0.4f * sinf(t * 7.0f));
        o[3] += 0.012f * tense * sinf(t * 77.0f + f); o[4] += 0.010f * tense * sinf(t * 89.0f + 0.7f + f); fpc_unit4(o + 3);
        for (int k = 0; k < 4; k++) o[10 + k] += 0.022f * tense * sinf(t * (64.0f + 9.0f * (float)k) + 2.0f * (float)k + f);
    }
}
#endif
