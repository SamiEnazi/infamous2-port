/* pc_fp_sparks.inc -- the current on his hands (pc_fp_sparks.h), with the pen of pc_guns_fx.c, which includes this */
static struct { volatile uint32_t seq; pc_fp_sparks s; volatile int any; } s_spk[4];
static volatile uint32_t s_spk_at;
void pc_fp_sparks_set(const pc_fp_sparks* s)             /* (the game's thread only) */
{
    const int any = s->power[0] > 0.01f || s->power[1] > 0.01f || s->ball > 0.01f || s->bead > 0.01f || s->amp > 0.01f || s->events > 0 || s->gun;
    const uint32_t k = (s_spk_at + 1u) & 3u;
    if (!any && !s_spk[s_spk_at & 3u].any) return;
    __atomic_store_n(&s_spk[k].seq, s_spk[k].seq + 1u, __ATOMIC_RELEASE); __atomic_thread_fence(__ATOMIC_SEQ_CST);
    s_spk[k].s = *s; s_spk[k].any = any;
    __atomic_store_n(&s_spk[k].seq, s_spk[k].seq + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_spk_at, k, __ATOMIC_RELEASE);
}
int pc_fp_sparks_get(pc_fp_sparks* s, uint32_t row)
{
    for (int n = 0; n < 3; n++) {
        uint32_t k = __atomic_load_n(&s_spk_at, __ATOMIC_ACQUIRE) & 3u;
        for (uint32_t i = 0; row && i < 3u; i++) if (s_spk[(k - i) & 3u].s.row == row) { k = (k - i) & 3u; break; }
        const uint32_t q = __atomic_load_n(&s_spk[k].seq, __ATOMIC_ACQUIRE);
        if (!q) return 0;
        if (q & 1u) continue;
        const int any = s_spk[k].any; *s = s_spk[k].s;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_spk[k].seq, __ATOMIC_RELAXED) == q) return any;
    }
    return 0;
}
static const float k_spk[3] = { 0.26f, 0.58f, 1.00f }, k_spk_hot[3] = { 0.62f, 0.85f, 1.00f };
static void near_by(float o[3], const float p[3], float cm)      /* that much nearer to the eye: over the skin, not in it */
{
    const float l = pcg_len(p), k = l > 8.0f ? 1.0f - cm / l : 1.0f;
    for (int i = 0; i < 3; i++) o[i] = p[i] * k;
}
static line live_line(uint32_t seed, float hair) { line l; line_begin(&l, k_spk, 0.0f, 0.55f, 2.6f); l.live = 1; l.hair = hair; l.run = 40.0f * h01(seed, 91); return l; }
/* one living strand from a to b, bent towards `bow` (cm) in its middle; crooked: cm; w: half of the ribbon. ends: how bright it is there; whip: its far end is loose */
static void strand(pen* g, uint32_t seed, const float a[3], const float b[3], const float bow[3], float crooked, float w, float i, float hair, int whip)
{
    const float len = pcg_apart(a, b); if (!(len > 0.35f) || len > 90.0f || !(i > 0.01f)) return;
    float d[3], u[3], v[3]; pcg_sub(d, b, a); const float x1[3] = { 1, 0, 0 }; pcg_unit(d, x1); sides(d, u, v);
    int n = 6 + (int)(len * 0.9f); if (n > 22) n = 22;
    line l = live_line(seed, hair);
    for (int k = 0; k <= n; k++) {
        const float y = (float)k / (float)n, m = 4.0f * y * (1.0f - y), e = whip ? pcg_clamp(y * 3.0f, 0, 1) : pcg_clamp(m * 1.4f, 0, 1);
        const float sx = crooked * e * (0.75f * jagged(seed, y * len * 0.30f + 0.5f) + 0.40f * jagged(seed + 3u, y * len * 0.85f)), sy = crooked * e * (0.75f * jagged(seed + 5u, y * len * 0.30f + 0.5f) + 0.40f * jagged(seed + 7u, y * len * 0.85f));
        float p[3]; for (int c = 0; c < 3; c++) p[c] = a[c] + (b[c] - a[c]) * y + bow[c] * (whip ? y * y : m) + u[c] * sx + v[c] * sy;
        line_to(g, &l, p, w * (whip ? 1.0f - 0.6f * y : 1.0f), i * (whip ? 1.0f - 0.9f * y : 1.0f));
    }
    line_end(g, &l);
}
static void finger_at(const pc_fp_hand_at* h, int f, float y, float o[3]) { const float z = pcg_clamp(y, 0, 1) * 2.0f; if (z < 1.0f) pcg_lerp(o, h->knuckle[f], h->mid[f], z); else pcg_lerp(o, h->mid[f], h->tip[f], z - 1.0f); }
/* it takes hold low between two fingers, climbs up to their tips, bows out over them, and tears */
static void ladder(pen* g, const pc_fp_hand_at* h, int f, float p, uint32_t seed)
{
    const float rate = 1.15f + 1.1f * h01(seed, 1); const double x = g->now * (double)rate + 7.0 * (double)h01(seed, 2), fl = floor(x);
    const float u = (float)(x - fl); const uint32_t s = mix(seed + (uint32_t)(int64_t)fl * 7919u);
    if (h01(s, 1) > 0.12f + 0.75f * p || u > 0.95f) return;
    const float from = 0.10f + 0.35f * h01(s, 2), k = pcg_clamp(u / 0.72f, 0, 1), y = from + (1.0f - from) * k * k * (3.0f - 2.0f * k), over = smooth(0.62f, 0.95f, u);
    float a[3], b[3], bow[3], way[3]; finger_at(h, f, y, a); finger_at(h, f + 1, y, b); near_by(a, a, 0.75f); near_by(b, b, 0.75f);
    const float apart = pcg_apart(a, b); if (apart > 9.5f || apart < 0.7f) return;
    for (int c = 0; c < 3; c++) way[c] = h->tip[f][c] - h->knuckle[f][c] + h->tip[f + 1][c] - h->knuckle[f + 1][c];
    const float up[3] = { 0, 1, 0 }; pcg_unit(way, up);
    /* it jumps to another shape some 13 times a second, the light of a jump is brightest at once */
    uint32_t hit; const float fresh = beat(g->now + (double)h01(s, 5), 13.0f, 0.45f, &hit); const uint32_t q = mix(s + hit * 131u);
    const float lift = (0.25f + 0.25f * apart) * (0.4f + 0.8f * h01(q, 1)) + 3.4f * over;
    for (int c = 0; c < 3; c++) bow[c] = way[c] * lift;
    const float i = p * (0.75f + 0.7f * h01(s, 3)) * fresh * smooth(0.0f, 0.05f, u) * (u > 0.88f ? 1.7f : 1.0f);
    strand(g, q, a, b, bow, 0.10f * apart + 0.12f, 0.62f, i, 0.35f + 0.65f * h01(q, 2), 0);
    glow(g, a, 0.75f, k_spk_hot, 0.9f * i, 1.6f, 1.5f); glow(g, b, 0.75f, k_spk_hot, 0.9f * i, 1.6f, 1.5f);
}
/* it winds round his forearm, over the back of the hand and out along a finger */
static void winding(pen* g, const pc_fp_hand_at* h, float p, uint32_t seed)
{
    const float rate = 0.95f + 0.7f * h01(seed, 1); const double x = g->now * (double)rate + 5.0 * (double)h01(seed, 2), fl = floor(x);
    const float u = (float)(x - fl); const uint32_t s = mix(seed + (uint32_t)(int64_t)fl * 7919u);
    if (h01(s, 1) > 0.10f + 0.85f * p) return;
    const int f = 1 + (int)(h01(s, 2) * 3.99f); const float* way[5] = { h->elbow, h->wrist, h->knuckle[f], h->mid[f], h->tip[f] };
    static const float thick[5] = { 4.0f, 2.7f, 1.25f, 0.85f, 0.65f };
    uint32_t hit; const float fresh = beat(g->now + (double)h01(s, 3), 15.0f, 0.5f, &hit); const uint32_t q = mix(s + hit * 131u);
    const float head = 0.25f + 1.25f * u, tail = head - 0.50f, swirl = (h01(s, 4) < 0.5f ? -1.0f : 1.0f) * (2.6f + 2.2f * h01(s, 5)), turn0 = 6.2831853f * h01(s, 6);
    line l = live_line(q, 0.8f);
    for (int k = 0; k <= 26; k++) {
        const float y = tail + (head - tail) * (float)k / 26.0f; if (y < 0.10f) continue; if (y > 1.0f) break;
        const float z = y * 4.0f; int j = (int)z; if (j > 3) j = 3; const float e = z - (float)j;
        float c[3], along[3], eye[3], side[3]; pcg_lerp(c, way[j], way[j + 1], e); pcg_sub(along, way[j + 1], way[j]);
        const float up[3] = { 0, 1, 0 }; pcg_unit(along, up); for (int m = 0; m < 3; m++) eye[m] = -c[m];
        cross3(side, along, eye); pcg_unit(side, up); cross3(eye, side, along);
        const float r = thick[j] + (thick[j + 1] - thick[j]) * e, a = turn0 + swirl * y + 0.55f * jagged(q, (float)k * 0.45f) + 0.30f * jagged(q + 3u, (float)k * 1.1f), over = cosf(a);
        for (int m = 0; m < 3; m++) c[m] += r * 1.10f * (sinf(a) * side[m] + (over > 0.0f ? over : 0.0f) * eye[m]);
        const float ends = pcg_clamp((float)k / 9.0f, 0, 1) * (0.35f + 0.65f * (float)k / 26.0f), seen = smooth(-0.15f, 0.40f, over);
        line_to(g, &l, c, 0.55f, 1.25f * p * fresh * ends * seen);
    }
    line_end(g, &l);
}
static void under_skin(pen* g, const pc_fp_hand_at* h, float p, uint32_t seed)
{
    if (!(p > 0.02f)) return;
    const float* ends[2][2] = { { h->wrist, h->knuckle[2] }, { h->elbow, h->wrist } };
    for (int k = 0; k < 2; k++) {
        float at[3], al[3], n[3], s[3], w[3]; pcg_lerp(at, ends[k][0], ends[k][1], k ? 0.62f : 0.70f); pcg_sub(al, ends[k][1], ends[k][0]); const float up[3] = { 0, 1, 0 }, ax[3] = { 1, 0, 0 };
        pcg_unit(al, up); for (int c = 0; c < 3; c++) n[c] = -at[c];
        const float in = pcg_dot(n, al); for (int c = 0; c < 3; c++) n[c] -= al[c] * in;
        pcg_unit(n, ax); near_by(at, at, k ? 2.6f : 1.0f);
        const int was = g->s->n_mark; mark(g, 2, at, n, k ? 11.5f : 9.5f, k_spk, p, 0.0f, 0.0f, seed + 31u * (uint32_t)k);
        if (g->s->n_mark == was) continue;
        cross3(s, n, fabsf(n[1]) < 0.8f ? up : ax); pcg_unit(s, ax); cross3(w, s, n);        /* (the shader's own two directions) */
        g->s->mark[was].along = atan2f(pcg_dot(al, w), pcg_dot(al, s));
    }
}
static void hand_sparks(pen* g, const pc_fp_hand_at* h, float p, float vein, uint32_t seed)
{
    if (!pcg_fine(h->palm)) return;
    under_skin(g, h, vein, seed + 3u);
    if (!(p > 0.01f)) return;
    float a[3], b[3]; near_by(a, h->palm, 1.5f); glow(g, a, 13.0f, k_spk, 0.07f * p, 1.4f, 2.0f);
    for (int f = 0; f < 4; f++) ladder(g, h, f, p, seed + 101u * (uint32_t)f);
    if (p > 0.45f) { ladder(g, h, 1, p - 0.3f, seed + 677u); ladder(g, h, 2, p - 0.3f, seed + 733u); }
    for (int n = 0; n < 3; n++) winding(g, h, p, seed + 977u + 37u * (uint32_t)n);
    for (int f = 0; f < 5; f++) {                        /* out of the tips into the air */
        uint32_t hit; const float fresh = beat(g->now + (double)h01(seed, 300u + (uint32_t)f), 9.0f + (float)f, 0.0f, &hit); const uint32_t s = mix(seed + 40u + (uint32_t)f + hit * 911u);
        if (h01(s, 1) > 0.42f * p) continue;
        float d[3], w[3]; pcg_sub(d, h->tip[f], h->mid[f]); const float up[3] = { 0, 1, 0 }; pcg_unit(d, up); away_from(w, s, d, 0.35f);
        near_by(a, h->tip[f], 0.7f); const float r = 2.2f + 3.6f * h01(s, 7); for (int c = 0; c < 3; c++) b[c] = a[c] + w[c] * r;
        const float bow[3] = { h11(s, 8), h11(s, 9) + 0.6f, h11(s, 10) };
        strand(g, s, a, b, bow, 0.5f, 0.55f, 1.2f * p * fresh, 1.0f, 1);
    }
}
/* between the Amp's prongs, as between two rods: it strikes low, climbs, bows out over the tips and tears; hairs that creep up a prong and off its tip */
static void prong_at(const pc_fp_sparks* s, int n, float y, float o[3]) { const float z = pcg_clamp(y, 0, 1) * 2.0f; if (z < 1.0f) pcg_lerp(o, s->prong[n][0], s->prong[n][1], z); else pcg_lerp(o, s->prong[n][1], s->prong[n][2], z - 1.0f); near_by(o, o, 2.2f); }
static void amp_sparks(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    const float p = pcg_clamp(s->amp, 0, 1);
    if (!(p > 0.02f)) return;
    for (int n = 0; n < 2; n++) for (int k = 0; k < 3; k++) if (!pcg_fine(s->prong[n][k])) return;
    float up[3]; pcg_sub(up, s->prong[0][2], s->prong[0][0]); const float y1[3] = { 0, 1, 0 }; if (pcg_len(up) < 5.0f) return; pcg_unit(up, y1);
    const int rungs = p > 0.55f ? 3 : 2;
    for (int n = 0; n < rungs; n++) {
        const uint32_t own = seed + 251u * (uint32_t)n;
        const float rate = 0.85f + 0.5f * h01(own, 1) + 0.9f * p; const double x = g->now * (double)rate + (double)n / (double)rungs + (double)h01(own, 2), fl = floor(x);
        const float u = (float)(x - fl); const uint32_t q = mix(own + (uint32_t)(int64_t)fl * 7919u);
        if (h01(q, 1) > 0.45f + 0.75f * p || u > 0.96f) continue;
        const float k = pcg_clamp(u / 0.80f, 0, 1), from = 0.35f * h01(q, 2), y = from + (1.0f - from) * k * k * (3.0f - 2.0f * k), over = smooth(0.74f, 0.96f, u);
        float a[3], b[3], bow[3]; prong_at(s, 0, y, a); prong_at(s, 1, pcg_clamp(y + 0.05f * h11(q, 3), 0, 1), b);
        uint32_t hit; const float fresh = beat(g->now + (double)h01(q, 5), 15.0f, 0.42f, &hit); const uint32_t w = mix(q + hit * 131u);
        const float lift = 1.2f + 2.4f * h01(w, 1) + 9.0f * over;
        for (int c = 0; c < 3; c++) bow[c] = up[c] * lift + 0.8f * h11(w, 6u + (uint32_t)c);
        const float i = (0.45f + 0.85f * p) * (0.7f + 0.6f * h01(q, 4)) * fresh * smooth(0.0f, 0.05f, u) * (u > 0.88f ? 1.7f : 1.0f);
        strand(g, w, a, b, bow, 0.10f * pcg_apart(a, b) + 0.2f, 0.95f, i, 0.55f, 0);
        if (p > 0.5f) strand(g, w + 5u, a, b, bow, 0.17f * pcg_apart(a, b) + 0.2f, 0.7f, 0.6f * i, 1.0f, 0);
        glow(g, a, 1.7f, k_spk_hot, 0.8f * i, 1.6f, 1.5f); glow(g, b, 1.7f, k_spk_hot, 0.8f * i, 1.6f, 1.5f);
    }
    for (int n = 0; n < 4; n++) {
        const uint32_t own = seed + 5003u + 97u * (uint32_t)n; uint32_t hit; const float fresh = beat(g->now + (double)h01(own, 1), 6.5f + 1.3f * (float)n, 0.0f, &hit); const uint32_t q = mix(own + hit * 911u);
        if (h01(q, 1) > 0.10f + 0.75f * p) continue;
        const int side = n & 1; float a[3], b[3], bow[3];
        if (n < 2) {                                     /* up the prong */
            const float y = 0.8f * h01(q, 2); prong_at(s, side, y, a); prong_at(s, side, y + 0.18f + 0.25f * h01(q, 3), b);
            for (int c = 0; c < 3; c++) bow[c] = 1.6f * h11(q, 4u + (uint32_t)c);
            strand(g, q, a, b, bow, 0.9f, 0.6f, (0.5f + 0.6f * p) * fresh, 0.6f, 0);
        } else {                                         /* off its tip */
            float w[3]; prong_at(s, side, 1.0f, a); away_from(w, q, up, 0.55f); const float r = (3.0f + 6.0f * h01(q, 7)) * (0.6f + 0.7f * p);
            for (int c = 0; c < 3; c++) { b[c] = a[c] + w[c] * r; bow[c] = 1.4f * h11(q, 8u + (uint32_t)c); }
            strand(g, q, a, b, bow, 0.8f, 0.65f, 1.1f * p * fresh, 1.0f, 1);
        }
    }
}
/* the single spark that runs over his fingers and flies */
static void bead(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    const float i = s->bead; const float* c = s->trail[0];
    if (!(i > 0.01f) || !pcg_fine(c) || c[2] < 10.0f) return;
    uint32_t hit; const float fresh = beat(g->now, 19.0f, 0.6f, &hit);
    float p[3]; near_by(p, c, 0.8f);
    glow(g, p, 5.5f, k_spk, 0.30f * i, 1.6f, 2.0f); glow(g, p, 1.5f, k_spk, 1.5f * i * fresh, 0.8f, 2.0f); glow(g, p, 0.62f, k_spk_hot, 3.2f * i, 0.8f, 2.0f);
    for (int n = 0; n < 3; n++) {                        /* small loops around it */
        const uint32_t q = mix(seed + hit * 977u + (uint32_t)n * 53u); float ax[3] = { h11(q, 1), h11(q, 2), h11(q, 3) }, u[3], v[3]; const float x1[3] = { 0, 1, 0 }; pcg_unit(ax, x1); sides(ax, u, v);
        const float r = 0.62f + 0.55f * h01(q, 4), a0 = 6.2831853f * h01(q, 5), len = 1.8f + 3.0f * h01(q, 6);
        line l = live_line(q, 0.4f);
        for (int k = 0; k <= 10; k++) { const float a = a0 + len * (float)k / 10.0f, ro = r * (1.0f + 0.25f * jagged(q + 9u, (float)k * 0.8f)); float o[3]; for (int m = 0; m < 3; m++) o[m] = p[m] + ro * (u[m] * cosf(a) + v[m] * sinf(a)); line_to(g, &l, o, 0.34f, 1.1f * i * pcg_clamp((float)(k < 5 ? k : 10 - k) / 3.0f, 0.05f, 1.0f)); }
        line_end(g, &l);
    }
    if (pcg_apart(s->trail[0], s->trail[PC_FP_TRAIL - 1]) > 0.8f) {
        line l = live_line(seed, 0.9f);
        for (int k = PC_FP_TRAIL - 1; k >= 0; k--) { const float y = 1.0f - (float)k / (float)(PC_FP_TRAIL - 1); float o[3]; near_by(o, s->trail[k], 0.8f); line_to(g, &l, o, 0.25f + 0.50f * y, 1.6f * i * y * y); }
        line_end(g, &l);
    }
    if (i > 1.35f) for (int h = 0; h < 2; h++) {           /* shut in the fist: it comes out between the fingers */
        const pc_fp_hand_at* H = &s->hand[h]; if (!(pcg_dot(H->palm, H->palm) > 1.0f) || pcg_apart(H->palm, c) > 6.0f) continue;
        for (int f = 0; f < 4; f++) for (int n = 0; n < 2; n++) {
            const uint32_t q = mix(seed + hit * 577u + 91u * (uint32_t)f + 7u * (uint32_t)n); if (h01(q, 1) > 0.30f + 0.35f * (i - 1.0f)) continue;
            float gap[3], d[3], w[3], b[3]; for (int m = 0; m < 3; m++) gap[m] = 0.5f * (H->mid[f][m] + H->mid[f + 1][m]);
            pcg_sub(d, gap, H->palm); const float up[3] = { 0, 1, 0 }; pcg_unit(d, up); away_from(w, q, d, 0.45f); near_by(gap, gap, 0.8f);
            const float r = (2.5f + 5.5f * h01(q, 2)) * (0.5f + 0.35f * i); for (int m = 0; m < 3; m++) b[m] = gap[m] + w[m] * r;
            const float bow[3] = { 0.2f * r * h11(q, 3), 0.2f * r * h11(q, 4), 0.2f * r * h11(q, 5) };
            strand(g, q, gap, b, bow, 0.12f * r, 0.6f, 0.9f * i * fresh, 1.0f, 1);
            glow(g, gap, 1.7f, k_spk_hot, 0.55f * i * fresh, 1.3f, 2.0f);
        }
    }
    for (int h = 0; h < 2; h++) for (int f = 0; f < 5; f++) {       /* it holds on to what is near */
        const float d = pcg_apart(s->hand[h].mid[f], c), e = pcg_apart(s->hand[h].tip[f], c), m = d < e ? d : e; if (m > 4.5f || m < 0.8f || !(pcg_dot(s->hand[h].palm, s->hand[h].palm) > 1.0f)) continue;
        const uint32_t q = mix(seed + hit * 389u + 11u * (uint32_t)(5 * h + f)); if (h01(q, 1) > 0.6f) continue;
        float a[3]; near_by(a, d < e ? s->hand[h].mid[f] : s->hand[h].tip[f], 0.8f); const float bow[3] = { 0, 0.5f * h01(q, 2), 0 };
        strand(g, q, p, a, bow, 0.25f, 0.42f, 0.9f * i * fresh, 0.4f, 0);
    }
}
static void ball_sparks(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    const float* c = s->centre; const float r = s->radius, i = s->ball, wild = pcg_clamp(s->wild, 0, 1);
    if (!(i > 0.01f) || !(r > 0.15f) || !pcg_fine(c) || c[2] < 12.0f) return;
    uint32_t hit; const float hum = 1.0f + (0.02f + 0.05f * wild) * (sinf((float)fmod(g->now * 53.0, 6.2831853)) + sinf((float)fmod(g->now * 83.3, 6.2831853)));
    glow(g, c, r * 4.2f, k_spk, (0.07f + 0.05f * wild) * i, 1.8f, 2.0f);          /* (the game's own bloom comes on top of all this) */
    round_(g, PC_GFX_BALL, c, r * 2.0f * hum, k_spk, 0.52f * i, 0.75f, wild, 2.0f);
    for (int h = 0; h < 2; h++) for (int f = 0; f < 5; f++) {       /* it holds on to his fingers */
        const uint32_t s0 = seed + 401u + 29u * (uint32_t)(5 * h + f); const float fresh = beat(g->now + (double)h01(s0, 1), 12.0f, 0.35f, &hit); const uint32_t q = mix(s0 + hit * 911u);
        float a[3], d[3], b[3], bow[3]; near_by(a, s->hand[h].tip[f], 0.7f); pcg_sub(d, a, c); const float far1 = pcg_len(d), up[3] = { 0, 1, 0 }; pcg_unit(d, up);
        if (far1 > r + 12.0f || far1 < r * 0.8f || h01(q, 1) > 0.40f + 0.35f * wild) continue;
        for (int k = 0; k < 3; k++) { b[k] = c[k] + d[k] * r * 0.80f; bow[k] = 0.16f * far1 * h11(q, 5u + (uint32_t)k); }
        strand(g, q, b, a, bow, 0.12f * far1, 0.60f, (0.9f + 0.7f * h01(q, 2)) * fresh * i, 0.7f, 0);
        glow(g, a, 0.95f, k_spk_hot, 1.3f * fresh * i, 1.4f, 1.5f);
    }
    for (int n = 0; n < 2 + (int)(3.0f * wild); n++) {       /* large loops that leave it and fall back */
        const uint32_t s0 = seed + 53u * (uint32_t)n; const double x = g->now * (double)(1.6f + 1.4f * h01(s0, 1)) + (double)h01(s0, 2), fl = floor(x); const float u = (float)(x - fl); const uint32_t q = mix(s0 + (uint32_t)(int64_t)fl * 257u);
        uint32_t jig; const float fresh = beat(g->now, 14.0f, 0.5f, &jig);
        float ax[3] = { h11(q, 1), h11(q, 2), h11(q, 3) }, b1[3], v[3], a[3], b[3], bow[3]; const float x1[3] = { 0, 1, 0 }; pcg_unit(ax, x1); sides(ax, b1, v);
        const float half = 0.45f + 0.45f * h01(q, 4), out = r * (0.45f + 0.55f * wild) * sinf(3.1415927f * u) * (0.7f + 0.6f * h01(q, 5));      /* (never longer than it is wide: a loop, no spike) */
        for (int k = 0; k < 3; k++) { a[k] = c[k] + r * 0.95f * (ax[k] * cosf(half) + b1[k] * sinf(half)); b[k] = c[k] + r * 0.95f * (ax[k] * cosf(half) - b1[k] * sinf(half)); bow[k] = ax[k] * out; }
        strand(g, mix(q + jig * 17u), a, b, bow, 0.10f * r + 0.05f * out, 0.55f, 1.5f * i * fresh * sinf(3.1415927f * u), 0.8f, 0);
    }
}
/* hot crumbs that fly off, fall and cool */
static void crumbs(pen* g, uint32_t seed, const float p[3], const float way[3], int count, float fast, float open, float t, float i)
{
    static const float hot[3] = { 0.85f, 0.93f, 1.0f };
    for (int k = 0; k < count; k++) {
        const uint32_t s = mix(seed + 17u * (uint32_t)k); const float life = 0.28f + 0.75f * h01(s, 3) * h01(s, 6); if (t >= life) continue;
        float d[3]; away_from(d, s, way, open); const float v = fast * (0.25f + 1.0f * h01(s, 4)), left = 1.0f - t / life;
        const float* tint = left > 0.55f ? hot : k_spk; line l; line_begin(&l, tint, 0.45f, 0.3f, 1.3f); const float tail = t < 0.022f ? t : 0.022f;
        for (int j = 0; j <= 2; j++) { const float y = 0.5f * (float)j, x = t - tail * (1.0f - y), run = v * (1.0f - expf(-3.5f * x)) / 3.5f, fall = 0.5f * 420.0f * x * x; float q[3]; for (int c = 0; c < 3; c++) q[c] = p[c] + d[c] * run + g->down[c] * fall; line_to(g, &l, q, 0.075f * (0.35f + 0.65f * y), i * (0.2f + 0.8f * y) * left * left * 3.0f); }
        line_end(g, &l);
    }
}
static float happens(pen* g, const pc_fp_event* e)       /* returns the light of it */
{
    const float t = e->age, p = e->power; if (!pcg_fine(e->at) || e->at[2] < 8.0f || !(t >= 0.0f)) return 0.0f;
    float way[3]; memcpy(way, e->way, 12); const float up[3] = { 0, 1, 0 }; pcg_unit(way, up);
    float at[3]; near_by(at, e->at, 1.2f);
    static const struct { float flash, reach, gone, fast, open; int arms, crumbs; } k[6] = { { 0 }, { 5.0f, 5.5f, 0.11f, 95.0f, 0.75f, 5, 9 }, { 8.0f, 6.5f, 0.10f, 70.0f, 1.0f, 5, 8 }, { 13.0f, 15.0f, 0.20f, 150.0f, 0.75f, 11, 26 }, { 0.0f, 5.0f, 0.10f, 130.0f, 0.35f, 3, 10 }, { 30.0f, 27.0f, 0.24f, 230.0f, 1.0f, 17, 54 } };
    const int kind = e->kind > 0 && e->kind < 6 ? e->kind : 1;
    if (t < 0.16f && k[kind].flash > 0.0f) { const float y = expf(-t * 26.0f) * p; glow(g, at, k[kind].flash * (0.8f + 2.0f * t), k_spk, 1.5f * y, 1.8f, 3.0f); glow(g, at, k[kind].flash * 0.30f, k_spk_hot, 3.5f * y, 1.3f, 2.0f); }
    if (t < k[kind].gone) {                              /* torn strands, each way out; they stand for two or three pictures and thin out */
        const uint32_t jig = (uint32_t)(t * 24.0f); const float left = 1.0f - t / k[kind].gone;
        for (int n = 0; n < k[kind].arms; n++) {
            const uint32_t s = mix(e->seed + 71u * (uint32_t)n), q = mix(s + jig * 13u); float d[3], b[3]; away_from(d, s, way, k[kind].open);
            const float r = k[kind].reach * (0.40f + 0.85f * h01(s, 7)) * (0.55f + 0.45f * pcg_clamp(t / 0.05f, 0, 1)); for (int c = 0; c < 3; c++) b[c] = at[c] + d[c] * r;
            const float bow[3] = { 0.16f * r * h11(s, 8), 0.16f * r * h11(s, 9), 0.16f * r * h11(s, 10) };
            strand(g, q, at, b, bow, 0.10f * r, 0.50f + 0.012f * r, (0.9f + 1.5f * h01(s, 11)) * left * p, 1.0f, 1);
        }
    }
    if (kind == PC_FP_CLAP && t < 0.30f) {               /* a hoop of it goes out, about level, and tears as it grows */
        const float y = t / 0.30f, ro = 5.0f + 62.0f * (1.0f - (1.0f - y) * (1.0f - y)), u[3] = { 1, 0, 0 }, v[3] = { 0, 0.40f, 0.92f };
        for (int band = 0; band < 2; band++) {
            const uint32_t q = mix(e->seed + 997u * (uint32_t)band + 31u * (uint32_t)(t * 24.0f)); line l = live_line(q, 1.0f);
            for (int k2 = 0; k2 <= 56; k2++) {
                const float a = 6.2831853f * (float)k2 / 56.0f, c0 = 6.0f * (float)k2 / 56.0f, r = ro * (1.0f - 0.13f * (float)band) * (1.0f + 0.05f * jagged(q, (float)(k2 % 56) * 0.5f) + 0.03f * jagged(q + 3u, (float)(k2 % 56) * 1.4f)), torn = pcg_clamp(1.5f - 2.2f * y + 0.9f * jagged(e->seed + (uint32_t)band, c0), 0, 1);
                float o[3]; for (int c = 0; c < 3; c++) o[c] = at[c] + r * (u[c] * cosf(a) + v[c] * sinf(a));
                line_to(g, &l, o, 0.55f + 0.020f * ro, (band ? 0.7f : 1.5f) * (1.0f - y) * torn * p);
            }
            line_end(g, &l);
        }
    }
    crumbs(g, e->seed, at, way, k[kind].crumbs, k[kind].fast, k[kind].open, t, p);
    return p * expf(-t * 15.0f) * (kind == PC_FP_CLAP ? 3.2f : kind == PC_FP_OPEN ? 1.6f : 0.9f);
}
/* the gun's muzzle is a fork: small arcs climb from its foot to its tips and tear there, as between the Amp's prongs. The M16Hz' lies flat; the ColeRay has a ball in a dish: they
 * creep out over the mirror to its rim; the Bolt Action a needle in a ring. a: the angle they stand at there, radians */
static void fork_at(const pc_fp_sparks* s, float side, float y, float a, float o[3])      /* 0 its foot .. 1 its tip */
{
    if (s->gun > 1) {
        float l[3], back_, off_; cross3(l, s->over, s->way);
        if (s->gun == 2) { back_ = 7.2f - 6.8f * y; off_ = 1.30f * side; a = 0; }
        else if (s->gun == 3) { const float r = 1.6f + 4.9f * y; if (side > 0) { back_ = 0.95f; off_ = 0.9f; } else { back_ = 33.65f - (24.4f + 7.0f * powf(r / 6.75f, 2.25f) + 0.7f); off_ = r; } }
        else if (side > 0) { back_ = 6.0f - 5.6f * y; off_ = 0.15f; } else { back_ = 6.4f; off_ = 1.8f; }
        const float c = cosf(a), n = sinf(a); for (int k = 0; k < 3; k++) o[k] = s->muzzle[k] - s->way[k] * back_ + (l[k] * c + s->over[k] * n) * off_;
        return;
    }
    const float back = y < 0.5f ? 5.8f - 5.4f * y : 3.1f - 5.8f * (y - 0.5f), off = y < 0.5f ? 1.75f - 0.2f * y : 1.65f - 1.6f * (y - 0.5f);
    for (int k = 0; k < 3; k++) o[k] = s->muzzle[k] - s->way[k] * back + s->over[k] * off * side;
}
static float fork_sparks(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    const float p = pcg_clamp(s->fork, 0, 1);
    if (!s->gun || !(p > 0.02f) || !pcg_fine(s->muzzle) || !pcg_fine(s->way) || !pcg_fine(s->over)) return 0.0f;
    float sum = 0;
    for (int n = 0; n < 3; n++) {
        const uint32_t own = seed + 251u * (uint32_t)n;
        const float rate = 1.1f + 0.8f * h01(own, 1) + 1.6f * p; const double x = g->now * (double)rate + (double)n / 3.0 + (double)h01(own, 2), fl = floor(x);
        const float u = (float)(x - fl); const uint32_t q = mix(own + (uint32_t)(int64_t)fl * 7919u);
        if (h01(q, 1) > 0.18f + 0.95f * p || u > 0.95f) continue;
        const float k = pcg_clamp(u / 0.78f, 0, 1), from = 0.4f * h01(q, 2), y = from + (1.0f - from) * k * k * (3.0f - 2.0f * k), over = smooth(0.72f, 0.95f, u);
        float a[3], b[3], bow[3]; const float turn_ = 6.2831853f * h01(q, 9); fork_at(s, 1.0f, y, turn_, a); fork_at(s, -1.0f, pcg_clamp(y + 0.06f * h11(q, 3), 0, 1), turn_, b);
        uint32_t hit; const float fresh = beat(g->now + (double)h01(q, 5), 16.0f, 0.42f, &hit); const uint32_t w = mix(q + hit * 131u);
        const float lift = 0.25f + 0.7f * h01(w, 1) + 2.6f * over; for (int c = 0; c < 3; c++) bow[c] = s->way[c] * lift + 0.22f * h11(w, 6u + (uint32_t)c);
        const float i = (0.55f + 0.85f * p) * (0.7f + 0.6f * h01(q, 4)) * fresh * smooth(0.0f, 0.05f, u) * (u > 0.88f ? 1.6f : 1.0f);
        strand(g, w, a, b, bow, 0.16f * pcg_apart(a, b) + 0.06f, 0.34f, i, 0.6f, 0);
        glow(g, a, 0.7f, k_spk_hot, 0.8f * i, 1.6f, 1.2f); glow(g, b, 0.7f, k_spk_hot, 0.8f * i, 1.6f, 1.2f); sum += i;
    }
    return 0.10f * sum;
}
/* from the tip of his right first finger into the gun's drum, and round its fuses */
static float feed_sparks(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    const float p = pcg_clamp(s->feed, 0, 1.5f); const pc_fp_hand_at* h = &s->hand[1];
    if (!(p > 0.02f) || !s->gun || !pcg_fine(s->drum) || !pcg_fine(h->tip[1])) return 0.0f;
    float a[3], to[3], side[3], c[3]; near_by(a, h->tip[1], 0.5f); pcg_sub(to, a, s->drum); const float x1[3] = { 1, 0, 0 };
    if (pcg_len(to) > 14.0f) return 0.0f;
    pcg_unit(to, x1); cross3(side, s->way, to); pcg_unit(side, x1); near_by(c, s->drum, 0.6f);
    float sum = 0;
    for (int n = 0; n < 4; n++) {
        const uint32_t own = seed + 131u * (uint32_t)n; uint32_t hit; const float fresh = beat(g->now + (double)h01(own, 1), 13.0f + 3.0f * (float)n, 0.35f, &hit); const uint32_t q = mix(own + hit * 517u);
        if (h01(q, 1) > 0.45f + 0.5f * p) continue;
        const float turn = 1.5f * h11(q, 2), along = 2.2f * h11(q, 3); float b[3], bow[3];
        for (int k = 0; k < 3; k++) { b[k] = c[k] + 2.7f * (to[k] * cosf(turn) + side[k] * sinf(turn)) + s->way[k] * along; bow[k] = side[k] * 0.9f * h11(q, 4) + s->over[k] * 0.9f * h11(q, 5); }
        const float i = (0.6f + 0.9f * h01(q, 6)) * p * fresh;
        strand(g, q, a, b, bow, 0.45f, 0.55f, i, 0.7f, 0); glow(g, b, 1.5f, k_spk_hot, 0.9f * i, 1.6f, 1.5f); sum += i;
        /* on round the drum */
        float e[3], up[3]; const float t2 = turn + (h01(q, 7) < 0.5f ? -1.0f : 1.0f) * (0.7f + 0.7f * h01(q, 8));
        for (int k = 0; k < 3; k++) { e[k] = c[k] + 2.7f * (to[k] * cosf(t2) + side[k] * sinf(t2)) - s->way[k] * along * 0.6f; up[k] = to[k] * 0.9f; }
        strand(g, q + 9u, b, e, up, 0.35f, 0.42f, 0.8f * i, 0.8f, 0);
    }
    glow(g, a, 2.6f, k_spk_hot, 0.9f * p, 1.7f, 2.0f); glow(g, c, 6.0f, k_spk, 0.35f * p, 2.0f, 2.0f);
    return pcg_clamp(0.35f * sum, 0, 1.4f);
}
/* into a scene that has what the guns drew. The light goes into the world: walls, his own arms and the ground have it too */
/* What a fast Amp leaves in the air: threads of current that begin at the prongs of this very picture and lie where the prongs have been in the last
 * moment. The places are kept against his eye, in the world's directions, so a turn of the view does not bend them */
#define SWING_KEPT 12
#define SWING_S    0.085f                                /* s: how long the air keeps it */
static void swing_sparks(pen* g, const pc_fp_sparks* s, uint32_t seed)
{
    static struct { float p[2][2][3]; double t; } was[SWING_KEPT]; static int n;
    int good = s->amp > 0.0f;
    for (int e = 0; e < 2 && good; e++) for (int k = 0; k < 3; k++) if (!pcg_fine(s->prong[e][k])) good = 0;
    for (int a = 0; a < 3 && good; a++) if (!pcg_fine(s->ax[a])) good = 0;
    if (!good) { n = 0; return; }
    if (n && (s->time < was[0].t || s->time > was[0].t + 0.1)) n = 0;
    if (!n || s->time > was[0].t + 1.0e-5) { memmove(was + 1, was, sizeof was[0] * (SWING_KEPT - 1)); if (n < SWING_KEPT) n++; }
    was[0].t = s->time;
    for (int e = 0; e < 2; e++) for (int k = 0; k < 2; k++) for (int c = 0; c < 3; c++) {
        const float* p = s->prong[e][k + 1]; was[0].p[e][k][c] = s->ax[0][c] * p[0] + s->ax[1][c] * p[1] + s->ax[2][c] * p[2];
    }
    if (n < 3) return;
    float past = 0; int m = 1;
    while (m < n && s->time - was[m].t < (double)SWING_S + 0.017) { past += pcg_apart(was[m].p[0][1], was[m - 1].p[0][1]); m++; }
    const float span = (float)(s->time - was[m - 1].t), speed = span > 1.0e-4f ? past / span : 0.0f, i = smooth(420.0f, 1500.0f, speed) * pcg_clamp(0.35f + 0.8f * s->amp, 0, 1.15f);
    if (m < 3 || !(i > 0.02f)) return;
    for (int l = 0; l < 6; l++) {                        /* 0, 1: the tips; 2, 3: half way down; 4: between the tips; 5: the air between the prongs, faint and wide */
        const float across = l < 4 ? (float)(l & 1) : 0.5f, tip = l < 2 || l > 3 ? 1.0f : 0.25f, own = l == 5 ? 0.16f : l < 2 ? 1.25f : 0.6f, wide = l == 5 ? 5.0f : l < 2 ? 0.85f : 0.55f;
        line L; line_begin(&L, l == 5 ? k_spk : k_spk_hot, l == 5 ? 0.0f : 0.30f, 0.0f, 1.0f);
        for (int k = 0; k + 1 < m; k++) {
            const int a = k ? k - 1 : 0, d = k + 2 < m ? k + 2 : m - 1;
            for (int q = 0; q < 5; q++) {
                const float u = 0.2f * (float)q, u2 = u * u, u3 = u2 * u; const float age = (float)(s->time - was[k].t) * (1.0f - u) + (float)(s->time - was[k + 1].t) * u, left = 1.0f - age / SWING_S;
                if (left <= 0.0f) { k = m; break; }
                float w[3], p[3]; const float shake = l == 5 ? 0.0f : 2.4f * age / SWING_S; const uint32_t h = mix(seed + 977u * (uint32_t)l + (uint32_t)(int64_t)((s->time - (double)age) * 300.0));
                for (int c = 0; c < 3; c++) {
                    float y[4]; const int at[4] = { a, k, k + 1, d };
                    for (int z = 0; z < 4; z++) { const float* A = was[at[z]].p[0][0], *B = was[at[z]].p[1][0], *TA = was[at[z]].p[0][1], *TB = was[at[z]].p[1][1]; const float ca = A[c] + (TA[c] - A[c]) * tip, cb = B[c] + (TB[c] - B[c]) * tip; y[z] = ca + (cb - ca) * across; }
                    w[c] = 0.5f * (2.0f * y[1] + (y[2] - y[0]) * u + (2.0f * y[0] - 5.0f * y[1] + 4.0f * y[2] - y[3]) * u2 + (3.0f * y[1] - y[0] - 3.0f * y[2] + y[3]) * u3) + shake * h11(h, 3u + (uint32_t)c);
                }
                for (int c = 0; c < 3; c++) p[c] = pcg_dot(w, s->ax[c]);
                line_to(g, &L, p, wide * (0.35f + 0.65f * left), i * own * left * left * (l == 5 ? 1.0f : 0.7f + 0.6f * h01(h, 9)));
            }
        }
        line_end(g, &L);
    }
}
static void fp_sparks(const pc_gfx_view* view, const pc_fp_sparks* s, pc_gfx_scene* sc)
{
    if (!view_ok(view) || !(s->time >= 0.0) || !(s->time < 1.0e9)) return;
    const float close = s->close > 0.05f && s->close < 1.0f ? s->close : 1.0f; const int v0 = sc->nv, m0 = sc->n_mark;
    pen P, *g = &P; memset(g, 0, sizeof *g);
    g->s = sc; g->w = view; g->now = s->time; g->cm = 0.5f * view->px / view->tan[1];
    { const float down[3] = { 0, 0, -1 }; see_dir(g, down, g->down); }
    sc->time = (float)fmod(s->time, 64.0);
    /* the light stumbles as the strands do: quick jumps down, never a smooth wave */
    uint32_t hit; const float f = beat(s->time, 17.0f, 0.72f, &hit), wob = f * (0.65f + 0.6f * h01(mix(hit), 1)) * (h01(mix(hit), 2) < 0.12f ? 0.35f : 1.0f);
    float at[3] = { 0, 0, 0 }, all = 0, flash = 0;
    for (int h = 0; h < 2; h++) { const float p = pcg_clamp(s->power[h], 0, 1); hand_sparks(g, &s->hand[h], p, pcg_clamp(s->vein[h], 0, 1), 0x51u + 7000u * (uint32_t)h); if (p > 0.0f && pcg_fine(s->hand[h].palm)) { for (int k = 0; k < 3; k++) at[k] += s->hand[h].palm[k] * p; all += p; } }
    ball_sparks(g, s, 0xBA11u); bead(g, s, 0xBEADu); amp_sparks(g, s, 0xA39Du); swing_sparks(g, s, 0x5719u);
    { const float w = fork_sparks(g, s, 0xF07Cu); if (w > 0.0f) { for (int k = 0; k < 3; k++) at[k] += w * s->muzzle[k]; all += w; } }
    { const float w = feed_sparks(g, s, 0xFEEDu); if (w > 0.0f) { for (int k = 0; k < 3; k++) at[k] += w * s->drum[k]; all += w; } }
    if (s->amp > 0.02f && pcg_fine(s->prong[0][2]) && pcg_fine(s->prong[1][2])) { const float w = 0.9f * pcg_clamp(s->amp, 0, 1); for (int k = 0; k < 3; k++) at[k] += w * 0.5f * (s->prong[0][2][k] + s->prong[1][2][k]); all += w; }
    if (s->ball > 0.0f && pcg_fine(s->centre)) { const float w = s->ball * (1.2f + 1.6f * pcg_clamp(s->wild, 0, 1)); for (int k = 0; k < 3; k++) at[k] += w * s->centre[k]; all += w; }
    if (s->bead > 0.0f && pcg_fine(s->trail[0])) { const float w = 0.8f * s->bead; for (int k = 0; k < 3; k++) at[k] += w * s->trail[0][k]; all += w; }
    for (int n = 0; n < s->events && n < PC_FP_EVENTS; n++) { const float w = happens(g, &s->ev[n]); flash += w; for (int k = 0; k < 3 && w > 0.0f; k++) at[k] += w * s->ev[n].at[k]; all += w; }
    /* where his arms are drawn: on the same lines from the eye, only nearer */
    scene_nearer(sc, v0, m0, close); scene_true(view, s, sc, v0, m0);
    if (!(all > 0.02f)) return;
    float w[3]; for (int k = 0; k < 3; k++) at[k] *= close / all;
    for (int k = 0; k < 3; k++) w[k] = s->eye[k] + g_pc_fp_moved[k] + s->ax[0][k] * at[0] + s->ax[1][k] * at[1] + s->ax[2][k] * (at[2] - 6.0f * close);
    light(g, w, 170.0f + 60.0f * pcg_clamp(all, 0, 4), k_spk, pcg_clamp(0.24f * (all - flash), 0, 0.8f) * wob + 0.60f * flash);
}
