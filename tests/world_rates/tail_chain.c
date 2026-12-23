/* test_springs.cpp's coat tail: links of 20 units on a body that starts, runs and stops, moved by chain() of job218_ops.h. */
#include <math.h>
#include "../../engine/libs/spurs/native_jobs/job218_ops.h"

static void wu(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); WW(p, v); }
typedef struct { int links, steps; float stiff, drag, dragp, limit; } Tail;
int tail_chain(int fps, const Tail* s, double* out)
{
    enum { kMost = 8 };
    static jnt lp[kMost + 3], mp[kMost + 3];
    const int n = s->links, tot = n + 2;
    static uint8_t par[2 * (kMost + 3)], comp[4], h[16 + 28 * kMost + 64], g[64], rest[80 * kMost], st[16 + 32 * kMost];
    memset(comp, 0, sizeof comp); memset(h, 0, sizeof h); memset(g, 0, sizeof g); memset(st, 0, sizeof st);
    for (int i = 0; i < tot; i++) wu(par + 2 * i, (uint32_t)(i - 1) & 0xFFFF);
    wu(h, n); wu(h + 2, 16); wu(h + 6, 16 + 28 * n);
    for (int i = 0; i < n; i++) {
        uint8_t* l = h + 16 + 28 * i;
        wf(l + 4, -s->limit); wf(l + 8, -s->limit); wf(l + 16, s->limit); wf(l + 20, s->limit);
        wu(l + 24, i + 1); wu(l + 26, 0xFFFF);
        mat one = {{V(1, 0, 0, 0), V(0, 1, 0, 0), V(0, 0, 1, 0), V(0, 0, 0, 1)}};
        for (int k = 0; k < 4; k++) WV(rest + 80 * i + 16 * k, one.r[k]);
        WV(rest + 80 * i + 64, V(20, 0, 0, 0));            /* along the joint's own x */
    }
    WV(g, V(0, 0, -980, 0)); WV(g + 16, V(20, 0, 0, 0)); WW(g + 32, (uint32_t)s->steps);
    wf(g + 36, s->stiff); wf(g + 40, s->drag); wf(g + 44, s->dragp); wf(g + 48, 2.5f); wf(g + 52, 1.0f / (float)fps);
    anim a;
    memset(&a, 0, sizeof a);
    a.lp = lp; a.mp = mp; a.tot = a.N = tot; a.par = par; a.comp = comp; a.b1_end = h + sizeof h;
    int kept = 0;
    double x = 0;
    for (int f = 0; f <= 4 * fps; f++) {
        const double t = (double)f / fps;
        /* 0.3 s to 500 a second, runs to 1.5 s, stands within 0.2 s: the place itself, not a sum */
        const double v = 500;
        x = t < 0.5 ? 0 : t < 0.8 ? v * (t - 0.5) * (t - 0.5) / 0.6 : t < 1.5 ? v * 0.15 + v * (t - 0.8) : t < 1.7 ? v * 0.85 + v * ((t - 1.5) - (t - 1.5) * (t - 1.5) / 0.4) : v * 0.95;
        a.root.r[0] = V(1, 0, 0, 0); a.root.r[1] = V(0, 1, 0, 0); a.root.r[2] = V(0, 0, 1, 0); a.root.r[3] = V((float)x, 0, 100, 1);
        /* the pose the clip gives: hanging straight down (joint 1 turned about y, x -> -z) */
        for (int i = 0; i < tot + 1; i++) { lp[i] = s_idj; mp[i] = s_idj; }
        const float r = 0.70710678f;
        lp[1].q = mp[1].q = V(0, r, 0, r);
        for (int i = 1; i < tot; i++) { if (i > 1) { lp[i].t = V(20, 0, 0, 0); mp[i].q = mp[1].q; } mp[i].t = V(0, 0, -20.0f * (float)(i - 1), 0); }
        if (!f) {                                          /* it hangs at rest */
            WV(st, V((float)x, 0, 100, 1));
            for (int i = 0; i < n; i++) { WV(st + 16 + 32 * i, V((float)x, 0, 100 - 20.0f * (float)(i + 1), 1)); WV(st + 32 + 32 * i, V(0, 0, 0, 0)); }
        }
        chain(&a, h, g, rest, st);
        /* how far behind its end hangs, after this frame */
        if (f % (fps / 30) == 0) out[kept++] = X(RV(st + 16 + 32 * (n - 1))) - x;
    }
    return kept;
}
