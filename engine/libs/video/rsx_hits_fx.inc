/* rsx_hits_fx.inc -- (pc_hits.h) chips and dust off a wall, drops and rings on water, where Cole's bolts hit. Part of rsx_guns_fx.inc, whose pass draws
 * them (kinds 10 .. 12). Their colour is the wall's own: a few points round the place are copied out of the lit picture when the bolt sets off (it
 * is not there yet: no flash on it), into a cell of a small picture that the shader reads. Their time is the effects' clock: a pause holds them. */
#include "../game/pc_hits.h"
enum { HX_CHIP = 10, HX_DUST = 11, HX_RIPPLE = 12, HX_DROP = 13, HX_CRATER = 14, HX_CRATERS = 32, HX_RIPPLES = 24, HX_PICTURE = 16, HX_N = 1400, HX_CELLS = 15, HX_RING = 15 };                      /* cell 15: the wall at the reticle, as it was before the gun lit it */
typedef struct { float p[3], v[3], ax[3], ang, turn, size, life, shade, sh[6]; const pc_hit* h; int32_t born; uint8_t kind, cell, wet, rest; } hx_piece;
static struct {
    hx_piece q[HX_N]; int n;
    pc_hit wait[PC_HITS]; int32_t due[PC_HITS]; uint8_t cell[PC_HITS]; int nw;
    uint32_t got, rnd, cells, made; int32_t now; float grab[HX_CELLS + 1][2]; u32 want, want_pic;       /* want: cells to copy in this picture */
    int has[HX_CELLS + 1];
    struct { float at[3], big, seed; int32_t born; } rip[HX_RIPPLES]; int n_rip;                /* rings on water */
    struct { float at[3], n[3], r, seed; int32_t born; } cra[HX_CRATERS]; int n_cra;       /* craters in stone: only drawn, the wall is whole */
    pc_hit kept[64]; u32 n_kept; int32_t ring_at; u32 ring_shots;
} s_hx;
static float hx_r(void) { s_hx.rnd = s_hx.rnd * 1664525u + 1013904223u; return (float)(s_hx.rnd >> 8) * (1.0f / 16777216.0f); }
static float hx_s(void) { return hx_r() * 2.0f - 1.0f; }
/* the floor under a piece: the nearest of the six places that is not above it already (a bag, a kerb beside it) */
static float hx_floor(const hx_piece* q)
{
    float best = 1.0e18f, z = q->h->floor, low = 1.0e18f; int got = 0;
    for (int i = 0; i < 6; i++) {
        const float* s = q->h->spot[i]; const float dx = s[0] - q->p[0], dy = s[1] - q->p[1], d = dx * dx + dy * dy;
        if (s[2] < low) low = s[2];
        if (s[2] <= q->p[2] + 14.0f && d < best) { best = d; z = s[2]; got = 1; }
    }
    return got ? z : low;
}
/* a point of the world -> where it is on the picture (0 .. 1, y down) */
static int hx_seen(const pc_gfx_view* c, const float at[3], float o[2])
{
    float x = 0, y = 0, z = 0; for (int k = 0; k < 3; k++) { const float d = at[k] - c->eye[k]; x += d * c->right[k]; y += d * c->up[k]; z += d * c->ahead[k]; }
    if (!(z > 20.0f)) return 0;
    x /= z * c->tan[0]; y /= z * c->tan[1]; o[0] = x * 0.5f + 0.5f; o[1] = 0.5f - y * 0.5f;
    return fabsf(x) < 0.97f && fabsf(y) < 0.97f;
}
static hx_piece* hx_new(const pc_hit* h, int kind, int cell)
{
    if (s_hx.n >= HX_N) return NULL;
    hx_piece* q = &s_hx.q[s_hx.n++];
    memset(q, 0, sizeof *q);
    q->kind = (uint8_t)kind; q->cell = (uint8_t)cell; q->born = s_hx.now; q->h = h; q->wet = (uint8_t)h->wet;
    for (int k = 0; k < 3; k++) { q->p[k] = h->at[k] + h->n[k] * 2.0f + hx_s() * 5.0f * h->big; q->ax[k] = hx_s(); }
    const float l = sqrtf(q->ax[0] * q->ax[0] + q->ax[1] * q->ax[1] + q->ax[2] * q->ax[2]) + 1e-3f; for (int k = 0; k < 3; k++) q->ax[k] /= l;
    return q;
}
/* (g_pc_gfx_wet) did a bolt just meet water there? */
static int hx_wet(const float at[3])
{
    const uint32_t have = __atomic_load_n(&g_pc_hit_n, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < PC_HITS / 2u && i < have; i++) {
        const pc_hit* h = &g_pc_hit[(have - 1u - i) % PC_HITS]; const float x = h->at[0] - at[0], y = h->at[1] - at[1], z = h->at[2] - at[2];
        if (h->kind == PC_HIT_WATER && x * x + y * y + z * z < 60.0f * 60.0f) return 1;
    }
    return 0;
}
#define HX_LIFE 5.5f                /* s a ring goes on */
static float hx_reach(float t, float b) { return 60.0f + 190.0f * t + 60.0f * b; }
#define HX_CRATER_LIFE 30.0f        /* s a crater stays; it fades over the last 5 */
static void hx_crater(const pc_hit* h)
{
    const float R = h->big >= 1.4f ? 31.0f * h->big : 11.0f * h->big;          /* a blast's; a bolt's is a small one */
    for (int i = 0; i < s_hx.n_cra; i++) {                                     /* the same place again: it gets wider, not one more */
        float d = 0; for (int k = 0; k < 3; k++) d += (s_hx.cra[i].at[k] - h->at[k]) * (s_hx.cra[i].at[k] - h->at[k]);
        if (d > 0.36f * s_hx.cra[i].r * s_hx.cra[i].r) continue;
        s_hx.cra[i].r = R > s_hx.cra[i].r ? R : s_hx.cra[i].r * 1.06f < 95.0f && s_hx.cra[i].r < 2.0f * R ? s_hx.cra[i].r * 1.06f : s_hx.cra[i].r;
        s_hx.cra[i].born = s_hx.now; return;
    }
    if (s_hx.n_cra == HX_CRATERS) memmove(&s_hx.cra[0], &s_hx.cra[1], sizeof s_hx.cra[0] * (size_t)--s_hx.n_cra);
    memcpy(s_hx.cra[s_hx.n_cra].at, h->at, 12); memcpy(s_hx.cra[s_hx.n_cra].n, h->n, 12);
    s_hx.cra[s_hx.n_cra].r = R; s_hx.cra[s_hx.n_cra].seed = 1.0f + hx_r() * 50.0f; s_hx.cra[s_hx.n_cra++].born = s_hx.now;
}
static void hx_burst(const pc_hit* h, int cell)
{
    const float b = h->big; hx_piece* q;
    float back[3], l = 0; for (int k = 0; k < 3; k++) { back[k] = h->from[k] - h->at[k]; l += back[k] * back[k]; }
    l = sqrtf(l) + 1.0f; for (int k = 0; k < 3; k++) back[k] /= l;
    if (h->kind == PC_HIT_WATER) {
        for (int i = 0, n = (int)(70.0f * b); i < n && (q = hx_new(h, HX_DROP, cell)); i++) {       /* a crown and a jet in its middle */
            const float a = hx_r() * 6.2831853f, jet = i % 4 == 0, out = jet ? 40.0f * hx_r() : 90.0f + 170.0f * hx_r();
            q->v[0] = cosf(a) * out; q->v[1] = sinf(a) * out; q->v[2] = (jet ? 330.0f + 330.0f * hx_r() : 170.0f + 260.0f * hx_r()) * sqrtf(b);
            q->size = 1.8f + 4.2f * hx_r() * hx_r(); q->life = 2.5f; q->shade = 0.9f + 0.3f * hx_r();
        }
        /* a place that is hit again and again is one ring that goes on */
        for (int i = 0; i < s_hx.n_rip; i++) { const float x = s_hx.rip[i].at[0] - h->at[0], y = s_hx.rip[i].at[1] - h->at[1]; if (s_hx.now - s_hx.rip[i].born < 400 && x * x + y * y < 60.0f * 60.0f) return; }
        if (s_hx.n_rip == HX_RIPPLES) memmove(&s_hx.rip[0], &s_hx.rip[1], sizeof s_hx.rip[0] * (size_t)--s_hx.n_rip);
        memcpy(s_hx.rip[s_hx.n_rip].at, h->at, 12); s_hx.rip[s_hx.n_rip].big = b; s_hx.rip[s_hx.n_rip].seed = hx_r() * 50.0f; s_hx.rip[s_hx.n_rip++].born = s_hx.now;
        return;
    }
    const int stone = h->kind == PC_HIT_STONE;
    if (stone) hx_crater(h);
    for (int i = 0, n = (int)((stone ? 46.0f : 14.0f) * b); i < n && (q = hx_new(h, HX_CHIP, cell)); i++) {
        const float s = (110.0f + 330.0f * hx_r()) * (0.7f + 0.3f * b);
        for (int k = 0; k < 3; k++) q->v[k] = (h->n[k] * (0.55f + 0.6f * hx_r()) + back[k] * 0.25f + hx_s() * 0.65f) * s;
        q->v[2] += 70.0f * hx_r();
        const float r = hx_r(); q->size = (1.3f + 5.2f * r * r * r) * (stone ? 1.0f : 0.6f) * (0.8f + 0.25f * b);
        q->life = 2.2f + 2.0f * hx_r(); q->ang = hx_r() * 6.28f; q->turn = hx_s() * 22.0f; q->shade = 0.8f + 0.5f * hx_r();
        for (int k = 0; k < 6; k++) q->sh[k] = 0.5f + 0.7f * hx_r();
    }
    for (int i = 0, n = stone ? 3 + (int)(2.0f * b) : 1; i < n && (q = hx_new(h, HX_DUST, cell)); i++) {
        for (int k = 0; k < 3; k++) q->v[k] = h->n[k] * (30.0f + 100.0f * hx_r()) + hx_s() * 38.0f;
        q->size = (9.0f + 9.0f * hx_r()) * b; q->life = 0.7f + 0.8f * hx_r(); q->shade = 1.15f; q->ang = hx_r() * 60.0f;
    }
}
/* the clock goes on: 1 = there is something to draw or to copy */
static int hx_step(const pc_gfx_view* c)
{
    const uint32_t have = __atomic_load_n(&g_pc_hit_n, __ATOMIC_ACQUIRE);
    const int32_t now = pc_fx_now(); const int32_t dt = now - s_hx.now;
    if (!pc_fx_impact_on()) { s_hx.got = have; s_hx.n = s_hx.nw = s_hx.n_rip = s_hx.n_cra = 0; s_hx.want = 0; s_hx.now = now; g_pc_gfx_wet = NULL; return 0; }
    s_hx.now = now; s_hx.want = 0; g_pc_gfx_wet = hx_wet;
    if (dt < 0 || dt > 2880) s_hx.n = s_hx.nw = s_hx.n_rip = s_hx.n_cra = 0;                                /* another world, a load */
    if (have - s_hx.got > PC_HITS / 2u) s_hx.got = have - PC_HITS / 2u;
    for (; s_hx.got != have && s_hx.nw < (int)PC_HITS; s_hx.got++) {
        const pc_hit* h = &g_pc_hit[s_hx.got % PC_HITS]; const int i = s_hx.nw++; const u32 cell = s_hx.cells++ % HX_CELLS;
        s_hx.wait[i] = *h; s_hx.due[i] = now + (int32_t)(h->delay * 1440.0f); s_hx.cell[i] = (uint8_t)cell; s_hx.rnd ^= h->id * 2654435761u;
        if (h->lit) { s_hx.has[cell] = 0; if (s_hx.has[HX_RING] && now - s_hx.ring_at < 4320) s_hx.cell[i] = HX_RING; }
        else if ((s_hx.has[cell] = hx_seen(c, h->at, s_hx.grab[cell])) != 0) s_hx.want |= 1u << cell;
    }
    {   /* while he aims a gun and has not fired for a moment: what the reticle is on, eight times a second */
        pc_guns_state g_; static int32_t fired, last;
        if (pc_guns_on() && pc_guns_read(&g_) && g_.out && g_.aiming && g_.reticle_hit) {
            if (g_.shot_count != s_hx.ring_shots) { s_hx.ring_shots = g_.shot_count; fired = now; }
            if ((now - fired > 500 || now < fired || !s_hx.has[HX_RING]) && (now - last >= 180 || now < last) && hx_seen(c, g_.reticle, s_hx.grab[HX_RING])) { last = s_hx.ring_at = now; s_hx.has[HX_RING] = 1; s_hx.want |= 1u << HX_RING; }
        }
    }
    int k = 0;
    for (int i = 0; i < s_hx.nw; i++) {
        if (now - s_hx.due[i] >= 0) { pc_hit* o = &s_hx.kept[s_hx.n_kept++ & 63u]; *o = s_hx.wait[i]; hx_burst(o, s_hx.cell[i]); s_hx.made++; }
        else { s_hx.wait[k] = s_hx.wait[i]; s_hx.due[k] = s_hx.due[i]; s_hx.cell[k++] = s_hx.cell[i]; }
    }
    s_hx.nw = k;
    float t = dt > 0 && dt <= 2880 ? (float)dt / 1440.0f : 0.0f; if (t > 0.1f) t = 0.1f;
    k = 0;
    for (int i = 0; i < s_hx.n; i++) {
        hx_piece* q = &s_hx.q[i]; const float age = (float)(now - q->born) / 1440.0f;
        if (age >= q->life) continue;
        if (!q->rest) {
            if (q->kind == HX_DUST) { const float f = 1.0f - 3.0f * t; for (int a = 0; a < 3; a++) q->v[a] *= f > 0.0f ? f : 0.0f; q->v[2] += 12.0f * t; }
            else q->v[2] -= 980.0f * t;
            for (int a = 0; a < 3; a++) q->p[a] += q->v[a] * t;
            q->ang += q->turn * t;
            const float fl = q->kind != HX_DUST ? hx_floor(q) : 0.0f;
            if (q->kind != HX_DUST && q->p[2] < fl + q->size * 0.4f && q->v[2] < 0.0f) {
                if (q->wet) { if (age > 0.05f) continue; }         /* into the water */
                else { q->p[2] = fl + q->size * 0.4f; q->v[2] *= -0.32f; q->v[0] *= 0.55f; q->v[1] *= 0.55f; q->turn *= 0.5f; if (q->v[2] < 35.0f) { q->rest = 1; } }
            }
        }
        if (k != i) s_hx.q[k] = *q;
        k++;
    }
    s_hx.n = k; k = 0;
    for (int i = 0; i < s_hx.n_rip; i++) if ((float)(now - s_hx.rip[i].born) < HX_LIFE * 1440.0f) s_hx.rip[k++] = s_hx.rip[i];
    if ((s_hx.n_rip = k) != 0) s_hx.want |= 1u << HX_PICTURE;                      /* what is seen in the water: the rings bend it */
    k = 0;
    for (int i = 0; i < s_hx.n_cra; i++) if ((float)(now - s_hx.cra[i].born) < HX_CRATER_LIFE * 1440.0f) s_hx.cra[k++] = s_hx.cra[i];
    s_hx.n_cra = k; k = 0;
    for (int i = 0; i < s_hx.n_cra && !k; i++) { float o[2]; k = hx_seen(c, s_hx.cra[i].at, o); }
    if (k) s_hx.want |= 1u << HX_PICTURE;                                          /* the stone in it has the wall's own colour and light */
    s_hx.want_pic = s_hx.want >> HX_PICTURE & 1u;                                  /* (`want` is gone when it is copied) */
    return k || s_hx.n_rip || s_hx.n || s_hx.nw || s_hx.want;
}
static pc_gfx_vert* hx_vert(pc_gfx_vert* v, const float p[3], float u, float w, float shade, float a, int kind, float cell, float r)
{
    v->x = p[0]; v->y = p[1]; v->z = p[2]; v->u = u; v->v = w; v->r = v->g = v->b = shade; v->a = a; v->kind = (float)kind; v->p = cell; v->q = r;
    return v + 1;
}
/* into the scene's list, behind all that is there: the rings (a draw of their own: `calm`), then the pieces */
static void hx_rings(const pc_gfx_view* c, pc_gfx_scene* s)
{
    if (s_hx.want_pic) for (int i = 0; i < s_hx.n_cra; i++) {                      /* flat on the wall: u, v in cm, v up; the colour's place holds the way to the eye, in the wall's own axes */
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        const float* n = s_hx.cra[i].n; const float R = s_hx.cra[i].r * 1.6f, age = (float)(s_hx.now - s_hx.cra[i].born) / 1440.0f, fade = age > HX_CRATER_LIFE - 5.0f ? (HX_CRATER_LIFE - age) / 5.0f : 1.0f;
        float Y[3] = { -n[0] * n[2], -n[1] * n[2], 1.0f - n[2] * n[2] }, l = sqrtf(Y[0] * Y[0] + Y[1] * Y[1] + Y[2] * Y[2]);
        if (l < 0.2f) { Y[0] = 1.0f - n[0] * n[0]; Y[1] = -n[0] * n[1]; Y[2] = -n[0] * n[2]; l = sqrtf(Y[0] * Y[0] + Y[1] * Y[1] + Y[2] * Y[2]); }
        for (int k = 0; k < 3; k++) Y[k] /= l;
        const float X[3] = { Y[1] * n[2] - Y[2] * n[1], Y[2] * n[0] - Y[0] * n[2], Y[0] * n[1] - Y[1] * n[0] };
        const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni]; int seen = 0;
        for (int k = 0; k < 4; k++) {
            const float u = k & 1 ? R : -R, w = k & 2 ? R : -R; float p[3] = { 0, 0, 0 }, e[3] = { 0, 0, 0 };
            for (int q = 0; q < 3; q++) { const float d = s_hx.cra[i].at[q] + X[q] * u + Y[q] * w + n[q] * 0.5f - c->eye[q]; p[0] += d * c->right[q]; p[1] += d * c->up[q]; p[2] += d * c->ahead[q]; e[0] -= d * X[q]; e[1] -= d * Y[q]; e[2] -= d * n[q]; }
            if (p[2] > 5.0f && p[2] < 6000.0f && e[2] > 1.0f) seen = 1;
            v = hx_vert(v, p, u, w, 0.0f, fade, HX_CRATER, s_hx.cra[i].r, s_hx.cra[i].seed); v[-1].r = e[0]; v[-1].g = e[1]; v[-1].b = e[2];
        }
        if (!seen) continue;
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
    for (int i = 0; i < s_hx.n_rip; i++) {                                         /* flat on the water, u to the right, v away from us */
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        const float age = (float)(s_hx.now - s_hx.rip[i].born) / 1440.0f, R = hx_reach(age, s_hx.rip[i].big); float X[2] = { c->right[0], c->right[1] }, l = sqrtf(X[0] * X[0] + X[1] * X[1]);
        if (!(l > 0.01f)) continue;
        X[0] /= l; X[1] /= l; const float Y[2] = { -X[1], X[0] }; const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni]; int seen = 0;
        for (int k = 0; k < 4; k++) {
            const float u = k & 1 ? R : -R, w = k & 2 ? R : -R, d[3] = { s_hx.rip[i].at[0] + X[0] * u + Y[0] * w - c->eye[0], s_hx.rip[i].at[1] + X[1] * u + Y[1] * w - c->eye[1], s_hx.rip[i].at[2] + 1.0f - c->eye[2] };
            float p[3] = { 0, 0, 0 }; for (int q = 0; q < 3; q++) { p[0] += d[q] * c->right[q]; p[1] += d[q] * c->up[q]; p[2] += d[q] * c->ahead[q]; }
            if (p[2] > 5.0f && p[2] < 12000.0f) seen = 1;
            v = hx_vert(v, p, u, w, age, 1.0f, HX_RIPPLE, R, s_hx.rip[i].seed); v[-1].g = s_hx.rip[i].big;
        }
        if (!seen) continue;
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
    for (int i = 0; i < s_hx.n; i++) {                                             /* a drop: drawn out along its way */
        const hx_piece* q = &s_hx.q[i]; if (q->kind != HX_DROP) continue;
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        float e[3] = { 0, 0, 0 }, f[2] = { 0, 0 }; for (int k = 0; k < 3; k++) { const float d = q->p[k] - c->eye[k]; e[0] += d * c->right[k]; e[1] += d * c->up[k]; e[2] += d * c->ahead[k]; f[0] += q->v[k] * c->right[k]; f[1] += q->v[k] * c->up[k]; }
        if (e[2] < 15.0f || e[2] > 7000.0f) continue;
        const float px = c->px * 0.5f / (c->tan[1] * e[2]), cell = s_hx.has[q->cell] ? (float)q->cell : -1.0f; float r = q->size * 0.5f, a = 0.85f; if (r * px < 0.6f) { a *= r * px / 0.6f; r = 0.6f / px; }
        const float l = sqrtf(f[0] * f[0] + f[1] * f[1]) + 1e-3f, lg = (r + l * 0.010f) / l, X[2] = { -f[1] / l * r, f[0] / l * r }, Y[2] = { f[0] * lg, f[1] * lg };
        const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni];
        for (int k = 0; k < 4; k++) { const float u = k & 1 ? 1.0f : -1.0f, w = k & 2 ? 1.0f : -1.0f, p[3] = { e[0] + X[0] * u + Y[0] * w, e[1] + X[1] * u + Y[1] * w, e[2] }; v = hx_vert(v, p, u, w, q->shade, a, HX_DROP, cell, 0.0f); }
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
}
static void hx_build(const pc_gfx_view* c, pc_gfx_scene* s)
{
    static const float T[6][3] = { { 1.0f, 0.15f, 0.1f }, { -1.0f, 0.1f, -0.15f }, { 0.1f, 0.85f, 0.1f }, { -0.15f, -0.85f, 0.1f }, { 0.2f, 0.1f, 0.6f }, { -0.1f, -0.15f, -0.6f } };
    static const uint8_t F[8][3] = { { 0, 2, 4 }, { 2, 1, 4 }, { 1, 3, 4 }, { 3, 0, 4 }, { 2, 0, 5 }, { 1, 2, 5 }, { 3, 1, 5 }, { 0, 3, 5 } };
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < s_hx.n; i++) {
        const hx_piece* q = &s_hx.q[i];
        if (q->kind == HX_DROP || (q->kind == HX_DUST) != (pass == 0)) continue;
        if (s->nv + 24 > PC_GFX_VERTS || s->ni + 24 > PC_GFX_IDX) return;
        float d[3], e[3] = { 0, 0, 0 }; for (int k = 0; k < 3; k++) { d[k] = q->p[k] - c->eye[k]; e[0] += d[k] * c->right[k]; e[1] += d[k] * c->up[k]; e[2] += d[k] * c->ahead[k]; }
        if (e[2] < 15.0f || e[2] > 7000.0f || fabsf(e[0]) > e[2] * c->tan[0] * 1.1f + 40.0f || fabsf(e[1]) > e[2] * c->tan[1] * 1.1f + 40.0f) continue;
        const float age = (float)(s_hx.now - q->born) / 1440.0f, x = age / q->life, px = c->px * 0.5f / (c->tan[1] * e[2]);
        const float cell = s_hx.has[q->cell] ? (float)q->cell : -1.0f; const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni];
        if (q->kind == HX_CHIP) {
            float sz = q->size * (x > 0.75f ? (1.0f - x) * 4.0f : 1.0f), a = 1.0f; if (sz * px < 0.7f) { a = sz * px / 0.7f; sz = 0.7f / px; }
            if (a < 0.08f) continue;
            float w[6][3]; const float co = cosf(q->ang), si = sinf(q->ang);
            for (int k = 0; k < 6; k++) {
                const float* t = T[k]; const float* ax = q->ax; const float m = sz * q->sh[k], dt = (ax[0] * t[0] + ax[1] * t[1] + ax[2] * t[2]) * (1.0f - co);
                const float r[3] = { t[0] * co + (ax[1] * t[2] - ax[2] * t[1]) * si + ax[0] * dt, t[1] * co + (ax[2] * t[0] - ax[0] * t[2]) * si + ax[1] * dt, t[2] * co + (ax[0] * t[1] - ax[1] * t[0]) * si + ax[2] * dt };
                for (int o = 0; o < 3; o++) { const float* y = o == 0 ? c->right : o == 1 ? c->up : c->ahead; w[k][o] = e[o] + m * (r[0] * y[0] + r[1] * y[1] + r[2] * y[2]); }
                if (w[k][2] < 5.0f) w[k][2] = 5.0f;
            }
            int nv = 0;
            for (int f = 0; f < 8; f++) {                                          /* the faces turned to us; a face looks up: brighter */
                const float *A = w[F[f][0]], *B = w[F[f][1]], *C = w[F[f][2]]; float n[3], mid[3]; const float u[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, z[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
                n[0] = u[1] * z[2] - u[2] * z[1]; n[1] = u[2] * z[0] - u[0] * z[2]; n[2] = u[0] * z[1] - u[1] * z[0];
                float o = 0; for (int k = 0; k < 3; k++) { mid[k] = (w[0][k] + w[1][k] + w[2][k] + w[3][k] + w[4][k] + w[5][k]) * (1.0f / 6.0f); o += n[k] * (A[k] - mid[k]); }
                if (o < 0.0f) for (int k = 0; k < 3; k++) n[k] = -n[k];
                if (n[0] * A[0] + n[1] * A[1] + n[2] * A[2] >= 0.0f) continue;
                const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-6f, up = (n[0] * c->right[2] + n[1] * c->up[2] + n[2] * c->ahead[2]) / l, sh = q->shade * (0.85f + 0.4f * up) * (0.7f + 0.35f * q->sh[f % 6]);
                for (int k = 0; k < 3; k++) { ix[nv] = (uint16_t)(b + nv); v = hx_vert(v, w[F[f][k]], (q->sh[0] - 0.9f), (q->sh[1] - 0.9f), sh, a, HX_CHIP, cell, sz); nv++; }
            }
            s->nv += nv; s->ni += nv;
            continue;
        }
        const float r = q->size * (1.0f + 3.2f * sqrtf(x)), a = 0.42f * (1.0f - x) * (1.0f - x) * (x < 0.08f ? x / 0.08f : 1.0f), X[3] = { r, 0, 0 }, Y[3] = { 0, r, 0 };
        if (r > e[2] * 0.7f) continue;
        for (int k = 0; k < 4; k++) { const float u = k & 1 ? 1.0f : -1.0f, w = k & 2 ? 1.0f : -1.0f; const float p[3] = { e[0] + X[0] * u + Y[0] * w, e[1] + X[1] * u + Y[1] * w, e[2] }; v = hx_vert(v, p, u, w, q->shade, a, q->kind, cell, q->kind == HX_DUST ? q->ang : r); }
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
}
