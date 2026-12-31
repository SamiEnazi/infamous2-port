/* pc_hits_game.inc -- (pc_hits.h) the game's side. Part of pc_guns_game.c: its ray, its lists */
#include "pc_hits.h"
pc_hit g_pc_hit[PC_HITS];
volatile uint32_t g_pc_hit_n;
static struct { pc_mover m[PC_MOVERS]; int n; } s_mv[4];
static volatile uint32_t s_mv_at;
int pc_movers_get(pc_mover out[PC_MOVERS])
{
    const uint32_t k = __atomic_load_n(&s_mv_at, __ATOMIC_ACQUIRE) & 3u;       /* (three frames until it is written again) */
    int n = s_mv[k].n; if (n < 0 || n > PC_MOVERS) n = 0;
    memcpy(out, s_mv[k].m, sizeof(pc_mover) * (size_t)n);
    return n;
}
static int hits_log(void) { static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_FX_HIT_LOG"); on = e && *e == '1'; } return on; }
static struct { int power[8], n; float at[3], v[3]; int32_t until;
               struct { float at[3], way[3]; int32_t from, until; } bolt[4]; uint32_t n_bolt; } s_hq;      /* bolt: his bolts on their way, for the smoke they go through */
static void hits_event(uint32_t event, uint32_t power) { if (event == 80 && s_hq.n < 8) s_hq.power[s_hq.n++] = (int)power; }
static float hit_big(int p) { return p == 3 ? 1.7f : p >= 1 && p <= 8 ? 1.0f : p == 50 || p == 90 ? 1.8f : p >= 11 && p <= 17 ? 1.5f : 0.0f; }     /* docs/GAME_MAP.md, "Power numbers" */
/* a place that was hit, with what is there (cls) -> the draw thread */
static void hit_put(const float at[3], const float n_[3], const float from[3], int cls, float big, float delay, int lit, int shock)
{
    const uint32_t n = g_pc_hit_n; pc_hit* h = &g_pc_hit[n % PC_HITS];
    if (hits_log() && s_met_shape && cls != 51) {        /* the triangle that was hit, as it is in the game: somewhere in it is what it is made of */
        const uint32_t t = ok(R32(s_met_shape), 0x44u) ? R32(R32(s_met_shape) + 0x24u) + 16u * s_met_tri : 0;
        if (ok(t, 16u)) fprintf(stderr, "[hits] %u: triangle %u of %08X: %08X %08X %08X %08X\n", n, s_met_tri, R32(s_met_shape), R32(t), R32(t + 4u), R32(t + 8u), R32(t + 12u));
    }
    memset(h, 0, sizeof *h);
    memcpy(h->at, at, 12); memcpy(h->n, n_, 12); memcpy(h->from, from, 12);
    h->kind = cls == 51 ? PC_HIT_WATER : cls == 6 ? PC_HIT_STONE : PC_HIT_THING;
    h->cls = cls; h->shock = shock; h->big = big; h->delay = delay; h->id = n + 1u;
    h->lit = lit; h->floor = h->at[2] - 4000.0f;
    if (h->kind == PC_HIT_WATER) { h->floor = h->at[2]; h->wet = 1; }
    float out[3] = { h->n[0], h->n[1], 0 }; const float X[3] = { 1, 0, 0 };
    if (fabsf(h->n[0]) + fabsf(h->n[1]) < 0.2f) { out[0] = from[0] - at[0]; out[1] = from[1] - at[1]; } pcg_unit(out, X);
    for (int i = 0; i < 6; i++) {                        /* near the wall and a step before it; to the left, here, to the right */
        const float o = i < 3 ? 30.0f : 160.0f, side = (float)(i % 3 - 1) * 130.0f; pcg_hit f;
        float a[3], b[3]; pcg_mad(a, h->at, h->n, 8.0f);
        a[0] += out[0] * o - out[1] * side; a[1] += out[1] * o + out[0] * side; a[2] += 6.0f; memcpy(b, a, 12); b[2] -= 4000.0f;
        h->spot[i][0] = a[0]; h->spot[i][1] = a[1]; h->spot[i][2] = h->floor;
        if (h->kind != PC_HIT_WATER && ray(0, a, b, 0, &f)) { h->spot[i][2] = f.at[2]; if (i == 1) { h->floor = f.at[2]; h->wet = class_at(s_met) == 51; } }
    }
    if (hits_log()) fprintf(stderr, "[hits] %u: class %d kind %d at %.0f %.0f %.0f n %.2f %.2f %.2f, floor %.0f%s, in %.2f s\n", n, cls, h->kind, h->at[0], h->at[1], h->at[2], h->n[0], h->n[1], h->n[2], h->floor, h->wet ? " (water)" : "", h->delay);
    __atomic_store_n(&g_pc_hit_n, n + 1u, __ATOMIC_RELEASE);
}
/* the port's own guns: what their shots have met since the last frame */
static void hits_guns(uint32_t cole)
{
    float from[3]; if (!place_of(cole + O_PLACE, from)) return;
    from[2] += (float)SHOULDER;
    static uint32_t last; uint32_t top = last;
    for (int i = 0; i < s_sim.n_shot; i++) {
        const pc_shot* q = &s_sim.shot[i];
        if ((int32_t)(q->id - last) <= 0) continue;
        if ((int32_t)(q->id - top) > 0) top = q->id;
        const int burst = q->kind == PC_SHOT_BURST;
        if (!burst && (q->kind != PC_SHOT_HIT || !(q->what & PC_HIT_WORLD) || (q->what & PC_HIT_ENEMY))) continue;
        float n[3] = { q->dir[0], q->dir[1], q->dir[2] }, a[3], b[3]; const float X[3] = { 0, 0, 1 }; pcg_hit h;
        if (burst) memcpy(n, X, 12); pcg_unit(n, X);
        pcg_mad(a, q->a, n, 12.0f); pcg_mad(b, q->a, n, burst ? -400.0f : -15.0f);
        if (!ray(0, a, b, 0, &h)) { if (burst) continue; memcpy(h.at, q->a, 12); memcpy(h.n, n, 12); s_met = 0; }
        const int cls = s_met ? class_at(s_met) : 6;
        if (is_person(cls) || cls == 127) continue;      /* (127: a blast's wave, no thing) */
        hit_put(h.at, h.n, from, cls, burst ? 3.0f : 0.9f + (q->power > 0.0f ? 0.9f * pcg_clamp(q->power, 0.0f, 1.0f) : 0.0f), 0.02f, 1, 0);      /* (its lightning is pc_guns_fx.c's) */
    }
    last = top;
}
static void hits_shots(uint32_t cole)
{
    for (int i = 0; i < s_hq.n; i++) {
        const int p = s_hq.power[i], blast = p >= 11 && p <= 17; const float big = hit_big(p);
        if (hits_log()) fprintf(stderr, "[hits] power %d\n", p);
        if (!(big > 0.0f)) continue;
        pcg_weapon w; memset(&w, 0, sizeof w); w.range = blast ? 1100.0f : 12000.0f;
        pcg_aim aim; memset(&aim, 0, sizeof aim); float eye[3], c[3];
        if (!place_of(cole + O_PLACE, c) || !under_ring(cole, &w, 0.0f, &aim, eye)) continue;
        c[2] += (float)SHOULDER;
        if (blast) { memcpy(s_hq.at, c, 12); for (int k = 0; k < 3; k++) s_hq.v[k] = aim.ahead[k] * 2600.0f; s_hq.until = pc_fx_now() + 500; }
        else if (pc_fx_movers_on()) {
            const float far_ = pcg_clamp(aim.hits ? pcg_apart(c, aim.under.at) : 4000.0f, 0.0f, 4000.0f); const uint32_t k = s_hq.n_bolt++ & 3u;
            memcpy(s_hq.bolt[k].at, c, 12); for (int q = 0; q < 3; q++) s_hq.bolt[k].way[q] = aim.hits ? (aim.under.at[q] - c[q]) / (far_ > 1.0f ? pcg_apart(c, aim.under.at) : 1.0f) : aim.ahead[q];
            s_hq.bolt[k].from = pc_fx_now(); s_hq.bolt[k].until = s_hq.bolt[k].from + (int32_t)(far_ / 8000.0f * 1440.0f) + 60;
        }
        if (!aim.hits || !pc_fx_impact_on()) continue;
        const int cls = class_at(s_met);
        if (is_person(cls) || cls == 127) continue;      /* (127: a blast's wave, no thing) */
        hit_put(aim.under.at, aim.under.n, c, cls, big, pcg_apart(c, aim.under.at) / (blast ? 3000.0f : 8000.0f), 0, 1);
    }
    s_hq.n = 0;
}
/* who moves: the people (Cole among them), the things and the cars in the game's lists; speed = way / the effects' time since the last look */
#define MV_CAP 1024u
static void movers(uint32_t cole)
{
    static struct { uint32_t o; int32_t t; float at[3], v[3]; } was[MV_CAP];
    const int32_t now = pc_fx_now();
    const uint32_t to = (s_mv_at + 1u) & 3u; int n = 0; float dist[PC_MOVERS], c[3];
    if (!place_of(cole + O_PLACE, c)) return;
    uint32_t seen = 0;
    for (uint32_t cls = 8; cls <= 72; cls++) {                                  /* people; rockets and grenades; things and cars */
        if (cls == 13) cls = 54;
        if (cls == 56) cls = 61;
        for (uint32_t o = R32(CLASS_LISTS + 8u * cls), g = 0; ok(o, 0x140) && g < 600u; o = R32(o + NEXT), g++) {
            float p[3]; if (!place_of(o + O_PLACE, p)) continue;
            const float d = pcg_apart(p, c); if (!(d < 5000.0f)) continue;
            seen++;
            uint32_t h = (o * 2654435761u) >> 22, k = 0;
            for (; k < 6u && was[(h + k) & (MV_CAP - 1u)].o && was[(h + k) & (MV_CAP - 1u)].o != o && now - was[(h + k) & (MV_CAP - 1u)].t < 1440; k++) ;
            if (k == 6u) continue;
            h = (h + k) & (MV_CAP - 1u);
            const int32_t dt = now - was[h].t;
            if (was[h].o != o || dt < 0 || dt > 288) { was[h].o = o; was[h].t = now; memcpy(was[h].at, p, 12); memset(was[h].v, 0, 12); continue; }
            if (dt > 0) {
                float v[3], l = 0; for (int q = 0; q < 3; q++) { v[q] = (p[q] - was[h].at[q]) * 1440.0f / (float)dt; l += v[q] * v[q]; }
                if (l > 6000.0f * 6000.0f) memset(v, 0, 12);                   /* put there, not moved */
                for (int q = 0; q < 3; q++) was[h].v[q] += 0.6f * (v[q] - was[h].v[q]);
                memcpy(was[h].at, p, 12); was[h].t = now;
            }
            const float sp = pcg_len(was[h].v); const int he = o == cole; if (!(sp > 50.0f) && !he) continue;      /* (he is always in it: smoke is thin round him where he stands, too) */
            int i = n; if (n < PC_MOVERS) n++; else { i = 0; for (int q = 1; q < n; q++) if (dist[q] > dist[i]) i = q; if (dist[i] <= d) continue; }
            pc_mover* m = &s_mv[to].m[i]; const int man = is_person((int)cls);
            dist[i] = d; memcpy(m->at, p, 12); memcpy(m->v, was[h].v, 12);
            m->r = man ? 45.0f : cls < 56 ? 40.0f : cls == 68 || cls == 67 ? 120.0f : 70.0f; m->half = man ? 60.0f : cls < 56 ? 0.0f : 30.0f; m->at[2] += man ? 95.0f : cls < 56 ? 0.0f : 40.0f;
        }
    }
    if (s_hq.until - now > 0 && s_hq.until - now <= 500) {                      /* a blast: a ball of air that goes ahead */
        const float t = (float)(500 - (s_hq.until - now)) / 1440.0f; const int i = n < PC_MOVERS ? n++ : 0;
        pc_mover* m = &s_mv[to].m[i];
        for (int k = 0; k < 3; k++) { m->at[k] = s_hq.at[k] + s_hq.v[k] * t; m->v[k] = s_hq.v[k] * 0.5f; }
        m->r = 120.0f + 500.0f * t; m->half = 0.0f;
    }
    for (int k = 0; k < 4 && n < PC_MOVERS; k++) {                              /* a bolt: it tears a way through */
        const int32_t t = now - s_hq.bolt[k].from; if (!s_hq.bolt[k].until || t < 0 || now >= s_hq.bolt[k].until) continue;
        const float end = (float)(s_hq.bolt[k].until - s_hq.bolt[k].from - 60) / 1440.0f, on = pcg_clamp((float)t / 1440.0f, 0.0f, end); pc_mover* m = &s_mv[to].m[n++];
        for (int q = 0; q < 3; q++) { m->at[q] = s_hq.bolt[k].at[q] + s_hq.bolt[k].way[q] * 8000.0f * on; m->v[q] = s_hq.bolt[k].way[q] * 1400.0f; }
        m->r = 60.0f; m->half = 0.0f;
    }
    s_mv[to].n = n; __atomic_store_n(&s_mv_at, to, __ATOMIC_RELEASE);
    if (hits_log()) { static uint32_t f; static int most; if (n > most) most = n; if (++f % 300u == 0) { fprintf(stderr, "[movers] %u near, %d move (most %d)", seen, n, most); if (n) fprintf(stderr, "; one at %.0f cm/s, r %.0f", pcg_len(s_mv[to].m[0].v), s_mv[to].m[0].r); fputc('\n', stderr); most = 0; } }
}
/* grenades (class 55) and rockets (class 54), anybody's: one that is gone from the game's list has burst where it was last. The nearest surface there, on its way
 * or around, is what it hit */
static void hits_blasts(uint32_t cole)
{
    static struct { uint32_t o; float p[3], v[3]; int seen; } fly[24]; static int nf; static int32_t last;
    const int32_t now = pc_fx_now(), dt = now - last; last = now;
    float from[3]; if (!place_of(cole + O_PLACE, from)) { nf = 0; return; }
    if (dt == 0) return;                                                       /* a pause */
    if (dt < 0 || dt > 288) nf = 0;                                            /* a load, another world */
    for (int i = 0; i < nf; i++) fly[i].seen = 0;
    for (uint32_t cls = 54; cls <= 55; cls++) for (uint32_t o = R32(CLASS_LISTS + 8u * cls), g = 0; ok(o, 0x140) && g < 64u; o = R32(o + NEXT), g++) {
        float p[3]; if (!place_of(o + O_PLACE, p)) continue;
        int i = 0; while (i < nf && fly[i].o != o) i++;
        if (i == nf) { if (nf == 24) continue; nf++; fly[i].o = o; memcpy(fly[i].p, p, 12); memset(fly[i].v, 0, 12); }
        const float way = pcg_apart(p, fly[i].p);
        if (way > 1.0f) for (int k = 0; k < 3; k++) fly[i].v[k] = (p[k] - fly[i].p[k]) / way;
        memcpy(fly[i].p, p, 12); fly[i].seen = 1;
    }
    for (int i = 0; i < nf; i++) {
        if (fly[i].seen) continue;
        const float* p = fly[i].p; pcg_hit h, best; int cls = 0; float near_ = 1.0e9f;
        for (int d = 0; d < 7 && pcg_apart(p, from) < 9000.0f; d++) {         /* on its way, down, up, to the sides */
            float w[3] = { 0, 0, 0 }, a[3], b[3];
            if (d == 0) memcpy(w, fly[i].v, 12); else if (d < 3) w[2] = d == 1 ? -1.0f : 1.0f; else w[(d - 3) >> 1] = d & 1 ? 1.0f : -1.0f;
            if (pcg_len(w) < 0.5f) continue;
            pcg_mad(a, p, w, d ? -5.0f : -30.0f); pcg_mad(b, p, w, 170.0f);
            if (!ray(0, a, b, 0, &h)) continue;
            const int c = class_at(s_met); const float l = pcg_apart(p, h.at) + (d ? 30.0f : 0.0f);
            if ((c == 6 || c == 51) && l < near_) { near_ = l; best = h; cls = c; }
        }
        if (hits_log()) fprintf(stderr, "[hits] a blast at %.0f %.0f %.0f: %s\n", p[0], p[1], p[2], cls ? cls == 51 ? "water" : "stone" : "in the air");
        if (cls) hit_put(best.at, best.n, p, cls, 2.4f, 0.0f, 0, 0);
        fly[i--] = fly[--nf];
    }
}
static void hits_frame(uint32_t cole)                    /* s_ctx, s_cole are set */
{
    if (pc_fx_impact_on()) hits_blasts(cole);
    if (s_hq.n) hits_shots(cole);
    if (pc_guns_on() && pc_fx_impact_on()) hits_guns(cole);
    if (pc_fx_movers_on()) movers(cole); else if (s_mv[s_mv_at & 3u].n) s_mv[s_mv_at & 3u].n = 0;
}
