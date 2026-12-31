/* Somebody presses against the border of the walkable ground at a slant, from rest, for 6 seconds (GitHub issue 233: the Beast at a kerb, at 144
 * pictures a second). The real step() of native_jobs/job200.c; round it the game's rule for standing and walking (0x1DCBCC), as in natives/main/walk_control.cpp.
 * What has to come out: at every rate he gets as far as at 30, give or take a tenth, and one who stands at 30 stands at all of them.
 * Built and run by job200_border_host.py; the code before the fix: 93 of 281 wrong, nobody moves at all. */
#include <stdio.h>
#include JOB200
static uint8_t M[1 << 16] __attribute__((aligned(16)));
static void w32(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(M + a, &v, 4); }
static void w16(uint32_t a, uint16_t v) { M[a] = (uint8_t)(v >> 8); M[a + 1] = (uint8_t)v; }
static void wf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); w32(a, v); }
static int s_recording;                                 /* 1: as in a recording, the settings cannot be read */
static const uint8_t* rd(wws_njob* n, uint32_t ea, uint32_t size) { (void)n; return s_recording && ea >= 0x3000 && ea < 0x4000 ? NULL : ea < sizeof M && size <= sizeof M - ea ? M + ea : NULL; }
static J s_j __attribute__((aligned(16)));
static const float X0 = -51253.0f, Y0 = -26414.0f;      /* far from 0, as in the game */
enum { TILES = 0x1000, TILE = 0x1100, POLY = 0x1200, NODE = 0x1300, EDGE = 0x1400, PTS = 0x1500, SETTINGS = 0x3000, HIM = 0x4000 };
static void world(void)                                 /* one tile, one polygon, walkable for y < Y0 */
{
    const float b[4][2] = { { X0 - 4000, Y0 }, { X0 + 4000, Y0 }, { X0 + 4000, Y0 - 4000 }, { X0 - 4000, Y0 - 4000 } };
    w32(TILES, TILE);
    wf(TILE, X0 - 5000); wf(TILE + 4, Y0 - 5000); wf(TILE + 8, X0 + 5000); wf(TILE + 12, Y0 + 5000);
    M[TILE + 16] = 15; M[TILE + 17] = 1; w16(TILE + 18, 1); w16(TILE + 20, 0); w16(TILE + 22, 8); w32(TILE + 24, POLY); w32(TILE + 28, EDGE);
    w32(POLY, NODE);
    wf(NODE, 0); wf(NODE + 4, 1); wf(NODE + 8, Y0); w16(NODE + 12, 0x8001); w16(NODE + 14, 0xFFFF);
    wf(EDGE, X0 - 4000); wf(EDGE + 4, Y0 - 4000); wf(EDGE + 8, X0 + 4000); wf(EDGE + 12, Y0); w32(EDGE + 16, 4); w32(EDGE + 20, PTS);
    for (int i = 0; i < 4; i++) { wf(PTS + 8 * i, b[i][0]); wf(PTS + 8 * i + 4, b[i][1]); }
}
static float len(float x, float y) { return sqrtf(x * x + y * y); }
typedef struct { float way, most; int stops; } Got;     /* most: the fastest, cm/s */
static Got run(float fps, float deg, float speed, float push, float least)
{
    J* j = &s_j; static wws_njob nj; nj.read = rd; memset(j, 0, sizeof *j); j->nj = &nj; j->tiles_ea = TILES; j->tiles_n = 1; j->tile = -1; j->dt = 1.0f / fps;
    memset(M + HIM, 0, 2048); wf(SETTINGS + 0x24, least);
    const float a = deg * PI_F / 180.0f, fx = speed * sinf(a), fy = speed * cosf(a), dt = 1.0f / fps;
    float x = X0, y = Y0 + 1.2f, gx = 0, gy = 0, left = 1.0f, patience = 1.0f, begun = 0; int state = 0; Got r = { 0, 0, 0 };
    for (float t = 0; t < 6.0f; t += dt) {
        wf(HIM, x); wf(HIM + 4, y); wf(HIM + 12, 1); wf(HIM + 16, gx); wf(HIM + 20, gy);
        w32(HIM + 52, 7); wf(HIM + 72, 180); w32(HIM + 76, 3); w32(HIM + 88, 0xFFFFFFFFu); M[HIM + 92] = 1; w32(HIM + 1096, 0xFFFFFFFFu);
        wf(HIM + 1100, speed); wf(HIM + 1104, push); wf(HIM + 1108, 1000); w32(HIM + 1860, SETTINGS); w32(HIM + 1868, (uint32_t)state);
        Man m; memset(&m, 0, sizeof m); m.g = M + HIM; m.pos = RV3(M + HIM); m.posw = 1; m.flags = 64 | 128 | 1; PLACE_EA(m);
        OQ(&m, 1728) = _mm_setr_ps(fx, fy, 0, 0); OF(&m, 1788) = left; OF(&m, 1792) = patience;
        step(j, &m, OQ(&m, 1728));
        if (j->fb) { printf("the job declined: %x\n", j->fb); r.way = -1e9f; return r; }
        left = OF(&m, 1788); patience = OF(&m, 1792);
        float wx = OF(&m, 1808), wy = OF(&m, 1812);
        const int moves = len(wx, wy) > least * (state == 2 ? 0.5f : 1.0f);
        if (state == 2 && !moves) { state = 0; r.stops++; }
        else if (state == 0 && moves) { state = 1; begun = 0; }
        else if (state == 1) { if (!moves) state = 0; else if ((begun += dt) >= 0.5f) state = 2; }
        if (state != 2) wx = wy = 0;
        x += wx * dt; y += wy * dt; gx = wx; gy = wy; r.most = maxf(r.most, len(wx, wy));
    }
    r.way = x - X0;
    return r;
}
int main(void)
{
    _mm_setcsr((_mm_getcsr() & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u);
    world();
    static const float deg[] = { 0, 1, 3, 5, 8, 10, 15, 20, 25, 30, 45, 60, 80, 90 }, rate[] = { 60, 75, 144, 240, 300 };
    static const struct { const char* who; float speed, push, least; } who[] = { { "one of the crowd", 300, 1000, 5 }, { "a slow one", 80, 400, 5 }, { "a giant", 600, 1000, 20 }, { "a heavy giant", 400, 700, 15 } };
    int checks = 0, wrong = 0;
    for (int w = 0; w < 4; w++)
        for (unsigned d = 0; d < sizeof deg / sizeof *deg; d++) {
            const Got a = run(30, deg[d], who[w].speed, who[w].push, who[w].least);
            for (unsigned k = 0; k < sizeof rate / sizeof *rate; k++) {
                const Got b = run(rate[k], deg[d], who[w].speed, who[w].push, who[w].least);
                const int ok = fabsf(b.way - a.way) <= maxf(0.1f * fabsf(a.way), 12.0f) && b.most <= maxf(a.most * 1.02f, who[w].least * 1.02f) + 0.004f * rate[k];     /* (a float is 0.004 cm coarse out there: so much a frame) */
                checks++;
                if (!ok) { wrong++; if (wrong <= 12) printf("WRONG %s, %2.0f degrees: %4.0f cm at 30, %4.0f at %.0f (fastest %.0f and %.0f cm/s, %d stops)\n", who[w].who, deg[d], a.way, b.way, rate[k], a.most, b.most, b.stops); }
            }
        }
    /* a recording: the settings are not there, the answer has to be the job's own */
    s_recording = 1;
    const Got o = run(144, 15, 300, 1000, 5); s_recording = 0;
    checks++; if (o.way > 1.0f) { wrong++; printf("WRONG: it changed an answer without the settings\n"); }
    printf("%d checks, %d wrong\n", checks, wrong);
    return wrong != 0;
}
