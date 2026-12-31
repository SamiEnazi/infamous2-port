/* job201_fx.c -- what job 201 (the particle emitters, job201.c) does before its particle loop, for the particles that
 * live on the GPU (pc/fx, track E1a: libs/video/pc_fx.c, pc_fx_gpu.h). One S block (the job's 1024 bytes of frame,
 * effect and emitter) becomes one fxg_em; the births and trail particles are job201.c's own functions, so what is born,
 * where, when and with which random numbers is the game's. The loop, the order and the records are the shader's. */
#define wws_nmod_201 wws_nmod_201_fx
#include "job201.c"
#include "../../video/pc_fx_gpu.h"
#include "../../video/pc_fx_build.h"

static J* fx_j(void)
{
    static J201_TLS J* t_j;
    if (!t_j) { t_j = (J*)_mm_malloc(sizeof(J), 64); if (t_j) memset(t_j, 0, sizeof *t_j); }
    return t_j;
}
static int fx_finite(const float* f, uint32_t n)
{
    uint32_t bad = 0;
    for (uint32_t k = 0; k < n; k++) bad |= (FB(f[k]) & 0x7F800000u) == 0x7F800000u;
    return !bad;
}
/* columns -> rows (x, y, z, translation) */
static void fx_rows(float o[3][4], const Mx* m)
{
    float c[4][4];
    for (int k = 0; k < 4; k++) st4(c[k], m->c[k]);
    for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) o[r][k] = c[k][r];
}
/* positions counted from org: m takes such positions (add = m's turn of org), or gives them (sub) */
static void fx_from(float o[3][4], const double* org)
{
    for (int r = 0; r < 3; r++) o[r][3] = (float)((double)o[r][3] + (double)o[r][0] * org[0] + (double)o[r][1] * org[1] + (double)o[r][2] * org[2]);
}
static void fx_to(float o[3][4], const double* org) { for (int r = 0; r < 3; r++) o[r][3] = (float)((double)o[r][3] - org[r]); }

void pc_fx_build_globals(const uint8_t* S, fxg_globals* g)
{
#define GF(o) BF(R32(S + (o)))
    memset(g, 0, sizeof *g);
    for (int k = 0; k < 4; k++) {
        g->eye[k] = GF(0x110 + 4 * k); g->look[k] = GF(0xF0 + 4 * k); g->axis[k] = GF(0xE0 + 4 * k);
        for (int p = 0; p < 4; p++) { g->plane[p][k] = GF(0xA0 + 16 * p + 4 * k); g->proj[p][k] = GF(0x10 + 16 * p + 4 * k); }
        g->pic_off[k] = GF(0x50 + 4 * k); g->pic_scale[k] = GF(0x60 + 4 * k);
    }
    for (int k = 0; k < 3; k++) { g->depth[k] = GF(4 * k); g->pic_poly[k] = GF(0x70 + 4 * k); g->ramp1[k] = GF(0x8C + 4 * k); }
    g->ramp0[0] = GF(0x84); g->ramp0[1] = GF(0x80); g->ramp0[2] = GF(0x88); g->ramp0[3] = GF(0x124);
    g->misc[0] = (int32_t)R32(S + 0x120);
    g->misc[2] = (S[0x7C] ? (int32_t)FXG_PIC : 0) | (S[0x7D] ? (int32_t)FXG_RAMP : 0);
    for (uint32_t k = 0; k < 256; k++) g->perm[k >> 4][k >> 2 & 3] |= (uint32_t)s_perm[k] << (8 * (k & 3));
#undef GF
}

int pc_fx_build_matrices(fxg_em* e, const float lm_rows[3][4], const double* org)
{
    F4 a = _mm_loadu_ps(lm_rows[0]), b = _mm_loadu_ps(lm_rows[1]), c = _mm_loadu_ps(lm_rows[2]), d = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
    _MM_TRANSPOSE4_PS(a, b, c, d);
    const Mx m = { { a, b, c, d } }, inv = inverse(&m);
    memcpy(e->lm, lm_rows, sizeof e->lm);
    fx_rows(e->inv, &inv);
    if (!fx_finite(e->lm[0], 12) || !fx_finite(e->inv[0], 12)) return 0;
    fx_from(e->lm, org); fx_to(e->inv, org);
    float s = 0;
    for (int k = 0; k < 3; k++) { const float q = lane0(d3(m.c[k], m.c[k])); s = q > s ? q : s; }
    e->mixb[2] = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(s)));
    return 1;
}

int pc_fx_build(const pc_fx_src* in, fxg_em* e, float* coll, uint32_t* fresh_out)
{
    J* const j = fx_j();
    if (!j) return -1;
    j->nj = NULL; j->fb = 0;
    uint8_t* const S = j->S;
    memcpy(S, in->S, 0x400);
    if (in->dt > 0.0f) P32(S + 0x124, FB(in->dt));           /* its own step, not the frame's (pc_fx_build.h) */
    for (int k = 0; k < 0x400; k += 16) _mm_storeu_si128((I4*)&j->W[k / 4], lq(S + k));
    const uint32_t ncol = S[0x3E1], npl = S[0x3E0], nborn = in->blk ? H16(S + 0x3B4) : 0, ntrail = in->trail ? H16(S + 0x3B6) : 0;
    const uint32_t type = j->W[0x274 >> 2], spin = j->W[0x1E8 >> 2];
    if (ncol > 32u || npl > 2u || type > 5u || nborn + ntrail > FXG_SLOT || in->n_old > FXG_SLOT - nborn - ntrail || (type == 2 && spin > 2u)) return -1;

    /* ---- the emitter ---- */
    memset(e, 0, offsetof(fxg_em, a));
    const Mx lm = rows(S + 0x300);
    float r[3][4];
    fx_rows(r, &lm);
    if (!pc_fx_build_matrices(e, (const float(*)[4])r, in->org)) return -1;
    j->inv = inverse(&lm);
    {
        const Mx d = rows(S + 0x360), a = mulm(&d, &lm), em = mulm(&j->inv, &a);
        fx_rows(e->em, &em);
        /* (mulm carries a point: the speed at the origin has the inverse's translation in it, as the job has) */
        fx_from(e->em, in->org);
    }
    if (in->motion) { memcpy(e->acc, in->motion, 16); memcpy(e->spin, in->motion + 4, 16); }
    else {                                                   /* a recorded job: its speed matrix is (1 + dt drag) turn, dt acceleration */
        const Mx v = rows(S + 0x330);
        const float dt = WF(0x124), idt = dt > 0.0f ? 1.0f / dt : 0.0f;
        float q[4], m[3][4];
        fx_rows(m, &v);
        st4(q, v.c[3]);
        for (int k = 0; k < 3; k++) e->acc[k] = q[k] * idt;
        const float s = _mm_cvtss_f32(_mm_sqrt_ss(d3(v.c[0], v.c[0])));
        e->acc[3] = (s - 1.0f) * idt;
        const float ax[3] = { m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1] };   /* 2 s sin(a) axis */
        const float n = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2])));
        if (n > 1e-6f && s > 0.0f) {
            const float sn = n / (2.0f * s);
            for (int k = 0; k < 3; k++) e->spin[k] = ax[k] / n;
            e->spin[3] = (sn + sn * sn * sn * (1.0f / 6.0f)) * idt;                         /* asin, small angles */
        }
    }
    const int wind = S[0x3BA] != 0;
    float w3[4] = { 0, 0, 0, 0 };
    if (wind) {
        st4(w3, rot4(&j->inv, _mm_setr_ps(WF(0x390), WF(0x394), WF(0x398), 0)));
        w3[3] = WF(0x3A4) > 0.0f ? WF(0x3A4) : 0.0f;
        e->noise[0] = w3[3] > 0.0f ? lane0(rcp4(_mm_set1_ps(WF(0x39C)))) : 0.0f;
        e->noise[1] = WF(0x3A0) * BF(0x3A360B60u);
        for (int k = 0; k < 3; k++) {
            double o = in->org[k] * (double)e->noise[0] * (1.0 / 256.0);
            if (!(o > -1e9 && o < 1e9)) o = 0;
            o -= (double)(int64_t)o; if (o < 0) o += 1.0;
            e->org[k] = (float)(o * 256.0);
        }
    }
    memcpy(e->wind, w3, 16);
    e->noise[3] = WF(0x270);
#define P3(dst, o, last) do { dst[0] = WF(o); dst[1] = WF((o) + 4); dst[2] = WF((o) + 8); dst[3] = (last); } while (0)
    P3(e->size, 0x164, WF(0x1AC)); P3(e->grav, 0x2A0, WF(0x1B0)); P3(e->carry, 0x2CC, WF(0x2C4)); P3(e->push, 0x2B8, WF(0x2C8));
    P3(e->alpha, 0x170, WF(0x180)); P3(e->sp, 0x1E0, 0.0f); P3(e->pa, 0x280, 0.0f); P3(e->pb, 0x2AC, 0.0f); P3(e->pc, 0x28C, 0.0f);
#undef P3
    if (type == 2) e->sp[2] = 0.0f;                          /* its third word is the kind of spin, not a number */
    {
        const float f = WF(0x180) - WF(0x17C), b = WF(0x3AC) - WF(0x3A8);
        e->fade[0] = 1.0f / (f > 1.0f ? f : 1.0f); e->fade[1] = 1.0f / (b > 1.0f ? b : 1.0f); e->fade[2] = WF(0x3AC); e->fade[3] = WF(0x138);
    }
    e->mixb[0] = WF(0x298); e->mixb[1] = WF(0x29C); { const float d = type == 2 ? in->smoke_dim : in->dim; e->mixb[3] = d > 0.0f ? d < 1.0f ? d : 1.0f : 0.0f; }
    for (uint32_t k = 0; k < npl; k++) {
        double w = WF(0x3CC + 16 * k);
        for (int q = 0; q < 3; q++) { e->cplane[k][q] = WF(0x3C0 + 16 * k + 4 * q); w -= (double)e->cplane[k][q] * in->org[q]; }
        e->cplane[k][3] = (float)w;
    }
    e->a[2] = type | (type == 2 ? spin : 0u) << 4 | ((wind ? FXG_WIND : 0u) | npl << 1) << 8;
    /* smoke and dust: spinning cards that give no light of their own (fire has 0.6 and more there), not the small bits */
    if (in->real && type == 2 && fabsf(e->pa[0]) < 0.15f && fabsf(e->pa[0] + 0.5f * e->pa[1] + 0.25f * e->pa[2]) < 0.15f && fabsf(e->pa[0] + e->pa[1] + e->pa[2]) < 0.15f && e->grav[3] >= 30.0f) e->a[2] |= FXG_SMOKE << 8;
    e->b[2] = ncol;
    memcpy(e->keys, &j->W[0x1F0 >> 2], sizeof e->keys);
    if (!fx_finite(e->em[0], (uint32_t)((offsetof(fxg_em, a) - offsetof(fxg_em, em)) / 4u))) return -1;

    /* ---- the colliders ---- */
    for (uint32_t k = 0; k < ncol; k++) {
        const Mx m = cols(in->coll + 64u * k);
        j->cfwd[k] = mulm(&j->inv, &m);
        j->cinv[k] = inverse(&j->cfwd[k]);
        float a[3][4], b[3][4];
        fx_rows(a, &j->cfwd[k]); fx_rows(b, &j->cinv[k]);
        fx_to(a, in->org); fx_from(b, in->org);
        if (!fx_finite(a[0], 12) || !fx_finite(b[0], 12)) { memset(a, 0, sizeof a); memset(b, 0, sizeof b); }   /* a flat one pushes nothing (q = 0) */
        memcpy(coll + FXG_COLL_WORDS * k, a, sizeof a); memcpy(coll + FXG_COLL_WORDS * k + 12, b, sizeof b);
    }

    /* ---- the new particles ---- */
    const uint32_t fresh = nborn + ntrail;
    if (!fresh && !in->n_old) return 0;
    if (!room(j, fresh + 2 * N)) return -1;
    j->rs = j->W[0x2F8 >> 2]; j->rok = 0;
    uint32_t got = 0;
    if (nborn && births(j, nborn, in->blk, in->pts, in->tri, j->born)) got = nborn;
    if (ntrail && in->trail_bytes % 48u == 0 && trail(j, in->trail, in->trail_bytes, j->born + 32u * got, ntrail) == ntrail) got += ntrail;
    uint32_t n = 0;
    /* when the new ones are born (pc_fx_build.h). All at once (a burst: no time between them) is at once */
    const float every = nborn && in->blk ? BF(R32(in->blk + 0xE4)) : 0.0f;
    const int spread = in->birth_scale > 0.0f && every < 0.0f;
    for (uint32_t k = 0; k < got; k++) {
        const uint8_t* p = j->born + 32u * k;
        uint32_t* w = fresh_out + FXG_BIRTH_WORDS * n;
        float q[3];
        for (int c = 0; c < 3; c++) q[c] = (float)((double)BF(R32(p + 4 * c)) - in->org[c]);
        if (!fx_finite(q, 3)) continue;
        memcpy(w, q, 12);
        for (int c = 3; c < 8; c++) w[c] = R32(p + 4 * c);
        w[7] &= ~3u;                                        /* (the shader's mark of an extra spark; the byte is not used) */
        if (k < nborn && spread) {                           /* (a trail's particle is born where and when its parent was) */
            const float at = pc_fx_birth(in, (float)(int32_t)(w[3] - j->W[0x120 >> 2]));
            w[3] = j->W[0x120 >> 2] + (uint32_t)(int32_t)(at > -1440.0f ? at < 1440.0f ? at + (at < 0.0f ? -0.5f : 0.5f) : 1440.0f : -1440.0f);
        }
        w[8] = n++;
    }
    /* ---- (more particles) extra ones: the game's own births() again, with the next random numbers, so each has its own place,
     * way, speed, size and life. Round r of m stands r / (m + 1) of the way between two of the game's: in time, along the
     * emitter's way and round its axis. Not for what shows one or two at a time (a mission's sign, a flash). ---- */
    if (in->added) *in->added = 0;
    const float most = e->a[2] >> 8 & FXG_SMOKE ? 0.0f : in->smoke_more;
    const int split = (e->a[2] >> 8 & FXG_SMOKE) && in->split > 0.0f;          /* (the air is a fluid) one card becomes several small ones, which it can pull apart */
    const float more = split ? in->split : type == 2 && in->smoke_more > 0.0f && in->more > most ? most : in->more;
    if (more > 0.0f && nborn && got >= nborn && (type == 1 || type == 3 || type == 5 || split || (type == 2 && in->smoke))
        && (every < 0.0f ? WF(0x1A0) > -3.0f * every : nborn >= 3u)) {
        const uint32_t own = n, turns = (uint32_t)ceilf(more);
        const int whole = own == got;                        /* (then new one k is the game's k) */
        uint8_t blk[256];
        for (uint32_t t = 1; t <= turns; t++) {
            const float part = (float)t / (float)(turns + 1u), left = more - (float)(t - 1u);
            const uint32_t odds = left >= 1.0f ? 1024u : (uint32_t)(left * 1024.0f);
            memcpy(blk, in->blk, sizeof blk);
            for (int c = 0; c < 3; c++) P32(blk + 0xC0 + 4 * c, FB(BF(R32(in->blk + 0xC0 + 4 * c)) + part * BF(R32(in->blk + 0xD0 + 4 * c))));
            P32(blk + 0xE0, FB(BF(R32(in->blk + 0xE0)) + part * every));
            P32(blk + 0xF0, FB(BF(R32(in->blk + 0xF0)) + part * BF(R32(in->blk + 0xF4))));
            if (!births(j, nborn, blk, in->pts, in->tri, j->born)) break;
            for (uint32_t k = 0; k < nborn && n + in->n_old < in->max_all && n + in->n_old < FXG_SLOT; k++) {
                if (odds < 1024u && (rnd(j) & 1023u) >= odds) continue;
                const uint8_t* p = j->born + 32u * k;
                uint32_t* w = fresh_out + FXG_BIRTH_WORDS * n;
                float q[3];
                for (int c = 0; c < 3; c++) q[c] = (float)((double)BF(R32(p + 4 * c)) - in->org[c]);
                if (!fx_finite(q, 3)) continue;
                memcpy(w, q, 12);
                for (int c = 3; c < 8; c++) w[c] = R32(p + 4 * c);
                w[7] = (w[7] & ~3u) | 1u;
                if (type != 2u && in->life > 1.0f) {         /* a longer life, each its own */
                    const uint32_t h = w[4] >> 16;
                    const float was = h & 0x7FFFu ? BF(((h & 0x7FFFu) << 13) + 0x38000000u) : 0.0f;
                    if (was > 0.0f && was < 4.0f) {
                        const float f = was * (1.0f + (in->life - 1.0f) * (float)(rnd(j) & 1023u) * (1.0f / 1023.0f));
                        w[4] = (w[4] & 0xFFFFu) | ((FB(f) - 0x38000000u) >> 13) << 16;
                    }
                }
                if (spread) {
                    const float at = pc_fx_birth(in, (float)(int32_t)(w[3] - j->W[0x120 >> 2]));
                    w[3] = j->W[0x120 >> 2] + (uint32_t)(int32_t)(at > -1440.0f ? at < 1440.0f ? at + (at < 0.0f ? -0.5f : 0.5f) : 1440.0f : -1440.0f);
                }
                if (!split && whole && !memcmp(w, fresh_out + FXG_BIRTH_WORDS * k, 24)) continue;   /* nothing random in it: it would only be brighter */
                w[8] = n++;
            }
        }
        if (split) {                                         /* all small, or (no room for the pieces) whole ones as ever */
            if (n - own >= 2u * own) for (uint32_t k = 0; k < n; k++) fresh_out[FXG_BIRTH_WORDS * k + 7u] |= 2u;
            else n = own;
        }
        if (in->added) *in->added = n - own;
    }
    if (e->a[2] >> 8 & FXG_SMOKE)                            /* (realistic smoke) an explosion's was gone within a second: short-lived smoke hangs in the air
                                                              * two to three times as long, each puff its own time; less so where an emitter has many already */
        for (uint32_t k = 0; k < n; k++) {
            uint32_t* w = fresh_out + FXG_BIRTH_WORDS * k;
            const uint32_t h = w[4] >> 16;
            const float was = h & 0x7FFFu ? BF(((h & 0x7FFFu) << 13) + 0x38000000u) : 0.0f;
            const float few = in->max_all ? (in->max_all > 100u ? (float)(in->max_all - 100u) * (1.0f / 300.0f) : 0.0f) : 1.0f;
            const float brief = (was < 1.2f ? 1.0f : was < 3.2f ? (3.2f - was) * 0.5f : 0.0f) * (few < 1.0f ? few : 1.0f);
            if (was > 0.0f && brief > 0.0f) w[4] = (w[4] & 0xFFFFu) | ((FB(was * (1.0f + brief * (0.8f + 1.4f * (float)((w[3] * 2654435761u + k * 40503u) >> 24) * (1.0f / 255.0f)))) - 0x38000000u) >> 13) << 16;
        }
    /* ---- the living ones of an emitter that comes from the CPU: the job writes them in the form it gives to new ones ---- */
    for (uint32_t k = 0; k < in->n_old; k++) {
        const uint8_t* p = in->old + 32u * k;
        uint32_t* w = fresh_out + FXG_BIRTH_WORDS * n;
        float q[3];
        for (int c = 0; c < 3; c++) q[c] = (float)((double)BF(R32(p + 4 * c)) - in->org[c]);
        if (!fx_finite(q, 3)) continue;
        memcpy(w, q, 12);
        for (int c = 3; c < 8; c++) w[c] = R32(p + 4 * c);
        w[7] &= ~3u;                                        /* (the shader's mark of an extra spark; the byte is not used) */
        w[8] = n++;
    }
    return (int)n;
}
