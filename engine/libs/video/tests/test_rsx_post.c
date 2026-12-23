/* The rules of rsx_post_table.h: knobs and presets, the draws' classes, the sprites' boxes against a brute-force
 * projection, the layer's order against a per-pixel reference, hidden layers, pass chains. No game, no GPU.
 *   cc -O2 -msse4.1 -I ../../../include test_rsx_post.c -o test_rsx_post && ./test_rsx_post */
#include "../rsx_post_table.h"

static uint32_t s_rng = 1u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static int s_fail;
#define CHECK(x) do { if (!(x)) { printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #x); s_fail++; } } while (0)

static void put32(uint8_t* p, float f) { uint32_t u; memcpy(&u, &f, 4); p[0] = (uint8_t)(u >> 24); p[1] = (uint8_t)(u >> 16); p[2] = (uint8_t)(u >> 8); p[3] = (uint8_t)u; }
static void put16(uint8_t* p, float f)
{
    uint32_t u, h = 0; memcpy(&u, &f, 4);
    const int e = (int)(u >> 23 & 255u) - 112;
    if (e > 0) h = (e >= 31 ? 0x7BFFu : (uint32_t)e << 10 | (u >> 13 & 1023u)) | (u >> 16 & 0x8000u);
    p[0] = (uint8_t)(h >> 8); p[1] = (uint8_t)h;
}

static void t_knobs(void)
{
    rsx_post_init(0, 0);
    CHECK(rsx_post_knob(RSX_PK_LAYER) == 1 && rsx_post_knob(RSX_PK_SSAO_HALF) == 0);
    CHECK(rsx_post_level_auto(4096, 0) == RSX_POST_LOW && rsx_post_level_auto(6144, 0) == RSX_POST_MEDIUM);
    CHECK(rsx_post_level_auto(8192, 0) == RSX_POST_HIGH && rsx_post_level_auto(12288, 0) == RSX_POST_ULTRA);
    CHECK(rsx_post_level_auto(16384, 1) == RSX_POST_LOW);
    CHECK(rsx_post_apply_fx("ultra") && rsx_post_knob(RSX_PK_LAYER) == 0);
    CHECK(rsx_post_apply_ao("low") && rsx_post_knob(RSX_PK_SSAO_HALF) == 1 && rsx_post_knob(RSX_PK_LAYER) == 0);
    CHECK(rsx_post_apply_fx("medium,PS3_FX_LAYER_RES=40") && rsx_post_knob(RSX_PK_LAYER_RES) == 40 && rsx_post_knob(RSX_PK_LAYER) == 1);
    CHECK(rsx_post_apply_fx("medium,PS3_FX_LAYER_RES=1") && rsx_post_knob(RSX_PK_LAYER_RES) == 25);   /* bounded */
    CHECK(!rsx_post_apply_fx("medium,PS3_NO_SUCH=1") && !rsx_post_apply_fx("PS3_POST_SSAO_HALF=1"));
    CHECK(rsx_post_apply_fx("auto") && rsx_post_knob(RSX_PK_LAYER_RES) == 50);
    for (int i = 0; i < RSX_PK_COUNT; i++) for (int l = 0; l < 4; l++)
        CHECK(k_rsx_post_knobs[i].lv[l] >= k_rsx_post_knobs[i].lo && k_rsx_post_knobs[i].lv[l] <= k_rsx_post_knobs[i].hi);
}

static rsx_fx_state st(uint32_t sf, uint32_t df) { const rsx_fx_state s = { 1, sf, df, 0x80068006u, 0x01010101u, 1, 0, 0, 1, 0x0203u, 0 }; return s; }
static void t_state(void)
{
    rsx_fx_state s = st(0x03050302u, 0x00010303u);
    CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_COVER && rsx_fx_state_ok(&s));
    s = st(0x03050001u, 0x00010303u); CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_COVER);
    s = st(0x00000302u, 0x00010001u); CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_ADD);
    s = st(0x03030302u, 0x03030303u); CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_NONE);
    s = st(0x03020302u, 0x00000000u); CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_NONE);
    s = st(0x00010001u, 0x00010001u); CHECK(rsx_fx_blend_kind(&s) == RSX_FXB_NONE);
    s = st(0x03050302u, 0x00010303u); s.zwrite = 1; CHECK(!rsx_fx_state_ok(&s));
    s.zwrite = 0; s.zfunc = 0x0204u; CHECK(!rsx_fx_state_ok(&s));
    s.zfunc = 0x0203u; s.stencil = 1; CHECK(!rsx_fx_state_ok(&s));
    s.stencil = 0; s.cmask = 0x00010101u; CHECK(!rsx_fx_state_ok(&s));
}

/* random cards through a random camera: every pixel centre inside the drawn quad must be inside the box; a card
 * reported as showing nothing must have none */
static void t_cards(void)
{
    int hidden = 0, shown = 0, wild = 0;
    double loose = 0.0;
    for (int it = 0; it < 60000; it++) {
        rsx_fx_view v; memset(&v, 0, sizeof v);
        const float yaw = rf(-3.1f, 3.1f), pit = rf(-1.2f, 1.2f), f = rf(0.8f, 2.4f);
        const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pit), sp = sinf(pit);
        const float R[3] = { cy, 0, -sy }, U[3] = { sy * sp, cp, cy * sp }, D[3] = { sy * cp, -sp, cy * cp };
        const float eye[3] = { rf(-5e4f, 5e4f), rf(-5e3f, 5e3f), rf(-5e4f, 5e4f) };
        for (int k = 0; k < 3; k++) { v.m[k][0] = R[k] * f; v.m[k][1] = U[k] * f * 1.777f; v.m[k][2] = D[k]; v.m[k][3] = D[k]; }
        for (int k = 0; k < 3; k++) { v.m[3][0] -= eye[k] * v.m[k][0]; v.m[3][1] -= eye[k] * v.m[k][1]; v.m[3][3] -= eye[k] * v.m[k][3]; }
        v.m[3][2] = v.m[3][3] - 10.0f;
        v.vs[0] = 256; v.vs[1] = -144; v.vt[0] = 256; v.vt[1] = 144; v.w = 512; v.h = 288; v.sx1 = 512; v.sy1 = 288; v.k = (it & 1) ? 3.75f : 1.0f;
        rsx_fx_view_make(&v);
        const float dist = expf(rf(1.0f, 10.0f)), sx = rf(-1.3f, 1.3f), sy2 = rf(-1.3f, 1.3f);
        float pos[3], a[3], b[3], n;
        for (int k = 0; k < 3; k++) pos[k] = eye[k] + D[k] * dist + R[k] * dist * sx / f + U[k] * dist * sy2 / (f * 1.777f);
        for (int k = 0; k < 3; k++) a[k] = rf(-1, 1);
        n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) + 1e-6f;
        const float len = expf(rf(-1.0f, 6.0f)), wid = expf(rf(-1.0f, 6.0f));
        for (int k = 0; k < 3; k++) a[k] *= len / n;
        uint8_t r[36] = { 0 };
        for (int k = 0; k < 3; k++) { put32(r + 4 * k, pos[k]); put16(r + 16 + 2 * k, a[k]); }
        put16(r + 22, wid);
        for (int k = 0; k < 3; k++) { pos[k] = rsx_fx_bef(r + 4 * k); a[k] = rsx_fx_beh(r + 16 + 2 * k); }
        const float w2 = rsx_fx_beh(r + 22);
        float d[3] = { pos[0] - eye[0], pos[1] - eye[1], pos[2] - eye[2] };
        b[0] = d[1] * a[2] - d[2] * a[1]; b[1] = d[2] * a[0] - d[0] * a[2]; b[2] = d[0] * a[1] - d[1] * a[0];
        n = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]) + 1e-9f;
        for (int k = 0; k < 3; k++) b[k] *= w2 / n;
        rsx_fx_bounds bd; rsx_fx_bounds_init(&bd);
        float box[6] = { 0 };
        const int got = rsx_fx_card(&v, r, &bd, box, NULL);
        if (got == 2) { wild++; continue; }
        /* the quad on the screen */
        double qx[4], qy[4]; int behind = 0;
        for (int c = 0; c < 4; c++) {
            const float s = (c == 0 || c == 3) ? -0.5f : 0.5f, t = c < 2 ? -0.5f : 0.5f;
            double p[3], q[4];
            for (int k = 0; k < 3; k++) p[k] = (double)pos[k] + s * a[k] + t * b[k];
            for (int j = 0; j < 4; j++) q[j] = p[0] * v.m[0][j] + p[1] * v.m[1][j] + p[2] * v.m[2][j] + v.m[3][j];
            if (q[3] <= 0.01) { behind++; continue; }
            qx[c] = (q[0] / q[3] * v.vs[0] + v.vt[0]) * v.k; qy[c] = (q[1] / q[3] * v.vs[1] + v.vt[1]) * v.k;
        }
        if (behind) { CHECK(behind == 4 && got == 0); hidden++; continue; }
        double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
        for (int c = 0; c < 4; c++) { if (qx[c] < x0) x0 = qx[c]; if (qx[c] > x1) x1 = qx[c]; if (qy[c] < y0) y0 = qy[c]; if (qy[c] > y1) y1 = qy[c]; }
        int hits = 0, out = 0;
        const int px0 = (int)fmax(0, ceil(x0 - 0.5)), px1 = (int)fmin(512 * v.k - 1, floor(x1 - 0.5));
        const int py0 = (int)fmax(0, ceil(y0 - 0.5)), py1 = (int)fmin(288 * v.k - 1, floor(y1 - 0.5));
        const int stx = px1 - px0 > 40 ? (px1 - px0) / 40 : 1, sty = py1 - py0 > 40 ? (py1 - py0) / 40 : 1;
        for (int y = py0; y <= py1; y += sty) for (int x = px0; x <= px1; x += stx) {
            const double cxp = x + 0.5, cyp = y + 0.5; int pos_ = 0, neg = 0;
            for (int c = 0; c < 4; c++) {
                const int e = (c + 1) & 3;
                const double z = (qx[e] - qx[c]) * (cyp - qy[c]) - (qy[e] - qy[c]) * (cxp - qx[c]);
                if (z > 0) pos_++; else if (z < 0) neg++;
            }
            if (pos_ && neg) continue;
            hits++;
            if (cxp < box[0] * v.k - 1e-2 || cxp > box[2] * v.k + 1e-2 || cyp < box[1] * v.k - 1e-2 || cyp > box[3] * v.k + 1e-2) out++;
        }
        if (got == 0) { CHECK(!hits); hidden++; }
        else {
            CHECK(!out); shown++;
            const double ar = fabs((qx[2] - qx[0]) * (qy[3] - qy[1]) - (qx[3] - qx[1]) * (qy[2] - qy[0])) * 0.5;
            loose += (box[2] - box[0]) * (box[3] - box[1]) * v.k * v.k / (ar + 1.0);
        }
    }
    printf("cards: %d shown, %d hidden, %d at the camera; the box is %.1fx the sprite on average\n", shown, hidden, wild, loose / shown);
    CHECK(shown > 5000 && hidden > 5000);
    /* numbers that are none never skip a draw */
    rsx_fx_view v; memset(&v, 0, sizeof v); v.m[0][0] = v.m[1][1] = v.m[2][3] = 1; v.vs[0] = 256; v.vs[1] = -144; v.vt[0] = 256; v.vt[1] = 144; v.w = v.sx1 = 512; v.h = v.sy1 = 288; v.k = 1;
    rsx_fx_view_make(&v);
    const float bad[5] = { NAN, INFINITY, -INFINITY, 3e38f, -3e38f };
    for (int i = 0; i < 5; i++) for (int k = 0; k < 3; k++) {
        uint8_t r[36] = { 0 }; put32(r + 8, 100.0f); put16(r + 16, 5.0f); put16(r + 22, 5.0f); put32(r + 4 * k, bad[i]);
        rsx_fx_bounds b; rsx_fx_bounds_init(&b);
        const int got = rsx_fx_card(&v, r, &b, NULL, NULL);
        if (got == 0) CHECK(k == 2 && bad[i] < 0);            /* only a finite place behind the camera */
        else CHECK(got == 2 && b.wild);
    }
}

/* the layer against drawing straight into the effects buffer: every pixel, float math, no clamp */
typedef struct { double c[4]; } px;
static px blend(px d, const double* s, int kind)    /* s: premultiplied rgb, alpha */
{
    const double a = kind == RSX_FXB_ADD ? 0.0 : s[3];
    for (int k = 0; k < 3; k++) d.c[k] = s[k] + (1.0 - a) * d.c[k];
    if (kind != RSX_FXB_ADD) d.c[3] = 1.0 - (1.0 - a) * (1.0 - d.c[3]);
    return d;
}
static void t_order(void)
{
    enum { W = 32, H = 18 };
    static px direct[H][W], full[H][W], lay[H][W];
    rsx_fx_layer l; memset(&l, 0, sizeof l);
    l.mode = 1; l.on_pct = 150; l.off_pct = 75; l.flushes = 4; l.switches = 24;
    int frames_on = 0, flushes = 0, closed = 0;
    for (int fr = 0; fr < 400; fr++) {
        const int heavy = (fr / 50) & 1, odd = fr % 7 == 0;
        rsx_fx_layer_frame(&l, 1);
        frames_on += l.active;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int k = 0; k < 4; k++) direct[y][x].c[k] = full[y][x].c[k] = k == 3 ? 0.0 : 0.1, lay[y][x].c[k] = 0.0;
        const int n = heavy ? 120 : 6;
        for (int i = 0; i <= n; i++) {
            rsx_fx_draw d; memset(&d, 0, sizeof d);
            uint32_t act;
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0; double s[4] = { 0 };
            if (i < n) {
                x0 = (int)(rnd() % W); y0 = (int)(rnd() % H); x1 = x0 + 1 + (int)(rnd() % 12); y1 = y0 + 1 + (int)(rnd() % 8);
                if (x1 > W) x1 = W;
                if (y1 > H) y1 = H;
                const uint32_t q = rnd() % 100u;
                d.cls = q < 60 ? RSX_FX_SOFT : q < 85 ? RSX_FX_WEAK : (q < (odd ? 97 : 87)) ? RSX_FX_SHARP : RSX_FX_SKIP;
                d.kind = rnd() % 3 ? RSX_FXB_COVER : RSX_FXB_ADD;
                d.zwrite = d.cls == RSX_FX_SHARP && rnd() % 8 == 0;
                d.x0 = (float)x0 * 16; d.y0 = (float)y0 * 16; d.x1 = (float)x1 * 16; d.y1 = (float)y1 * 16;
                d.area = (float)((x1 - x0) * (y1 - y0)) / (W * H);
                if (d.cls == RSX_FX_SHARP && rnd() % 2) rsx_fx_tiles_all(&d.tiles);
                else rsx_fx_tiles_make(&d.tiles, d.x0, d.y0, d.x1, d.y1, 512, 288);
                s[3] = rf(0.0f, 1.0f);
                for (int k = 0; k < 3; k++) s[k] = s[3] * rf(0, 1);
                act = rsx_fx_layer_draw(&l, &d);
            } else act = l.pending ? RSX_LA_FLUSH : 0;        /* the frame's reader */
            if (act & RSX_LA_FLUSH) {
                flushes++;
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                    for (int k = 0; k < 4; k++) full[y][x].c[k] = lay[y][x].c[k] + (1.0 - lay[y][x].c[3]) * full[y][x].c[k];
                    memset(&lay[y][x], 0, sizeof(px));
                }
            }
            if (i == n || (act & RSX_LA_SKIP)) continue;
            CHECK(l.active || !(act & RSX_LA_LAYER));
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                direct[y][x] = blend(direct[y][x], s, d.kind);
                if (act & RSX_LA_LAYER) lay[y][x] = blend(lay[y][x], s, d.kind); else full[y][x] = blend(full[y][x], s, d.kind);
            }
        }
        closed += l.closed;
        double worst = 0.0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int k = 0; k < 4; k++) worst = fmax(worst, fabs(direct[y][x].c[k] - full[y][x].c[k]));
        CHECK(worst < 1e-9);
    }
    printf("order: %d of 400 frames through the layer, %d flushes, %d frames ran out of them; the picture is the direct one\n", frames_on, flushes, closed);
    CHECK(frames_on > 100 && frames_on < 300 && closed > 0);
}

static void t_tiles(void)
{
    rsx_fx_tiles a, b, all; rsx_fx_tiles_all(&all);
    int n = 0; for (int i = 0; i < 3; i++) n += __builtin_popcountll(all.t[i]);
    CHECK(n == RSX_FXT_N);
    CHECK(rsx_fx_tiles_make(&a, 0, 0, 512, 288, 512, 288) == RSX_FXT_N && !memcmp(&a, &all, sizeof a));
    CHECK(rsx_fx_tiles_make(&a, -1e9f, -1e9f, 1e9f, 1e9f, 512, 288) == RSX_FXT_N);
    CHECK(rsx_fx_tiles_make(&a, 600, 0, 700, 20, 512, 288) == 0 && rsx_fx_tiles_make(&a, NAN, 0, 5, 5, 512, 288) == 0);
    for (int i = 0; i < 20000; i++) {
        const float x0 = rf(0, 500), y0 = rf(0, 280), x1 = x0 + rf(0.1f, 100), y1 = y0 + rf(0.1f, 60), p0 = rf(0, 500), q0 = rf(0, 280), p1 = p0 + rf(0.1f, 100), q1 = q0 + rf(0.1f, 60);
        rsx_fx_tiles_make(&a, x0, y0, x1, y1, 512, 288); rsx_fx_tiles_make(&b, p0, q0, p1, q1, 512, 288);
        if (x0 < p1 && p0 < x1 && y0 < q1 && q0 < y1 && x0 < 512 && p0 < 512 && y0 < 288 && q0 < 288) CHECK(rsx_fx_tiles_meet(&a, &b));
    }
}

static void t_stack(void)
{
    static rsx_fx_stack s; memset(&s, 0, sizeof s);
    rsx_fx_tiles mid, edge;
    rsx_fx_tiles_make(&mid, 200, 120, 260, 160, 512, 288); rsx_fx_tiles_make(&edge, 0, 0, 20, 20, 512, 288);
    const float core[4] = { 150, 90, 330, 200 };
    int drawn[2] = { 0, 0 }, last_hidden = -1;
    for (int f = 0; f < 2; f++) {
        rsx_fx_stack_frame(&s);
        for (int i = 0; i < 40; i++) {                                 /* 0.2 a layer = 0.223 of depth: 14 make 3.0 */
            const float w = 3000.0f - 20.0f * (float)i;
            const int h = rsx_fx_stack_hidden(&s, &mid, w - 10.0f, 3.0f);
            CHECK(!rsx_fx_stack_hidden(&s, &edge, w, 3.0f));
            CHECK(!rsx_fx_stack_hidden(&s, &mid, 300.0f, 3.0f));       /* nearer than all of them: never hidden */
            if (h) { CHECK(last_hidden == i - 1); last_hidden = i; } else drawn[f]++;
            rsx_fx_stack_add(&s, core, w + 10.0f, 0.2f, 512, 288);
        }
    }
    CHECK(drawn[0] == 40 && drawn[1] >= 13 && drawn[1] <= 24);
    printf("stack: %d of 40 layers of 0.2 drawn\n", drawn[1]);
    CHECK(rsx_fx_stack_bin(NAN) == 0 && rsx_fx_stack_bin(1e30f) == RSX_FXS_BINS - 1 && rsx_fx_stack_bin(-5.0f) == 0);
    for (float w = 1.0f, p = 0.0f; w < 1e6f; w *= 1.01f) { const float b = (float)rsx_fx_stack_bin(w); CHECK(b >= p && b <= p + 1.0f); p = b; }
    rsx_fx_stack_add(&s, core, 100.0f, NAN, 512, 288);
    for (int i = 0; i < RSX_FXT_N; i++) for (int k = 0; k < RSX_FXS_BINS; k++) CHECK(s.cur[i][k] == s.cur[i][k]);
}

static void t_chain(void)
{
    static const rsx_chain_step cs[3] = { { 11, 1280, 720, 1, 1 }, { 22, 320, 180, 1, 0 }, { 33, 320, 180, 7, 0 } };
    rsx_chain c; memset(&c, 0, sizeof c); c.s = cs; c.n = 3; c.need = 4;
    int broke = 0;
    for (int f = 0; f < 10; f++) {
        const int live = f >= 4;
        CHECK(rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 0x100u + (uint32_t)(f & 1), &broke) == (live ? RSX_CH_SKIP : RSX_CH_STEP));
        CHECK(rsx_chain_feed(&c, 1, 22, 320, 180, 1, 0x500, &broke) == (live ? RSX_CH_SKIP : RSX_CH_STEP));
        CHECK(rsx_chain_feed(&c, 1, 33, 320, 180, 7, 0x500, &broke) == (live ? RSX_CH_RUN : RSX_CH_STEP));
        CHECK(!rsx_chain_other(&c) && !broke);
    }
    /* switched off: watched, never replaced */
    CHECK(rsx_chain_feed(&c, 0, 11, 1280, 720, 1, 0x100, &broke) == RSX_CH_STEP && rsx_chain_feed(&c, 1, 22, 320, 180, 1, 0x500, &broke) == RSX_CH_STEP);
    CHECK(rsx_chain_feed(&c, 1, 33, 320, 180, 7, 0x500, &broke) == RSX_CH_STEP);
    /* a target moved: watched again for `need` runs */
    CHECK(rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 0x100, &broke) == RSX_CH_SKIP);
    CHECK(rsx_chain_feed(&c, 1, 22, 320, 180, 1, 0x900, &broke) == RSX_CH_STEP && !broke);
    CHECK(rsx_chain_feed(&c, 1, 33, 320, 180, 7, 0x900, &broke) == RSX_CH_STEP);
    for (int f = 0; f < 6; f++) { rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 0x100, &broke); rsx_chain_feed(&c, 1, 22, 320, 180, 1, 0x900, &broke); rsx_chain_feed(&c, 1, 33, 320, 180, 7, 0x900, &broke); }
    /* something in between: for good */
    CHECK(rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 0x100, &broke) == RSX_CH_SKIP && rsx_chain_other(&c) == 1 && c.dead);
    CHECK(rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 0x100, &broke) == RSX_CH_NO);
    /* another program in a watched run only starts it over */
    memset(&c, 0, sizeof c); c.s = cs; c.n = 3; c.need = 4; broke = 0;
    rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 1, &broke);
    CHECK(rsx_chain_feed(&c, 1, 11, 1280, 720, 1, 1, &broke) == RSX_CH_STEP && c.at == 1 && !c.dead && !broke);
}

static void t_tex(void)
{
    uint8_t soft[64 * 16], hard[64 * 16];
    for (int i = 0; i < 64; i++) {
        memset(soft + i * 16, 0, 16); memset(hard + i * 16, 0, 16);
        soft[i * 16] = (uint8_t)(i * 3); soft[i * 16 + 1] = (uint8_t)(i * 3 + 9);
        hard[i * 16] = 255; hard[i * 16 + 1] = i & 1 ? 0 : 200; hard[i * 16 + 8] = hard[i * 16 + 9] = 0xFF;
    }
    CHECK(rsx_fx_dxt_stat(soft, 64, 1, 0).contrast < 12.0f && rsx_fx_dxt_stat(hard, 64, 1, 0).contrast > 200.0f);
    CHECK(rsx_fx_dxt_stat(hard, 64, 1, 8).contrast > 200.0f && rsx_fx_dxt_stat(hard, 0, 1, 8).contrast == 0.0f);
    CHECK(rsx_fx_mip(64, 200) == -1 && rsx_fx_mip(64, 64) == 0 && rsx_fx_mip(64, 30) == 1 && rsx_fx_mip(64, 0) == -1 && rsx_fx_mip(64, NAN) == -1);
}

int main(void)
{
    t_knobs(); t_state(); t_cards(); t_tiles(); t_order(); t_stack(); t_chain(); t_tex();
    printf(s_fail ? "%d checks FAILED\n" : "rsx_post: every check passed\n", s_fail);
    return s_fail != 0;
}
