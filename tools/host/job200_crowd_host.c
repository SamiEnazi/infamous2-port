/* Host test: the walking people's "who is near me" (engine/libs/spurs/native_jobs/job200.c: crowd_sort() and avoid(), track
 * C1b) by strips against everybody asked: the same answer, the same velocity to the bit, the same people named. People
 * stand in squares and rows, at one place, far out, at places that are no number; some off, on other tiles. Prints how many
 * groups of four are tested as the crowd grows. Usage: python -I tools/host/job200_crowd_host.py */
#include <stdio.h>
#include <stdint.h>
static unsigned long long s_tested;
#define TESTED() (s_tested++)
#include "job200.c"

static uint32_t s_seed = 5;
static uint32_t rnd(void) { s_seed ^= s_seed << 13; s_seed ^= s_seed >> 17; s_seed ^= s_seed << 5; return s_seed; }
static float in(float a, float b) { return a + (b - a) * ((float)(rnd() >> 8) / 16777216.0f); }
static void w32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static void wf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); w32(p, v); }

static uint8_t s_rec[PEOPLE][96];
static uint8_t s_own[1808];
static J s_j __attribute__((aligned(16)));

static void people(uint32_t n, float span, int odd)
{
    J* j = &s_j;
    const int shape = odd ? (int)(rnd() % 5) : 0;
    j->n = n; j->n_obst = 0; j->obst = NULL; j->obst_size = 0; j->fb = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* g = s_rec[i];
        memset(g, 0, 96);
        float x = in(-span, span), y = in(-span, span);
        if (shape == 1) y = 7.0f;
        if (shape == 2) { x = 3.0f; y = 4.0f; }
        if (shape == 3 && i % 3) { x = 100000.0f + in(-50, 50); y = -100000.0f + in(-50, 50); }
        if (odd && rnd() % 40 == 0) x = rnd() % 3 == 0 ? NAN : rnd() % 2 ? INFINITY : 2e30f;
        if (odd && rnd() % 60 == 0) y = rnd() % 2 ? NAN : -3e38f;
        wf(g, x); wf(g + 4, y); wf(g + 8, in(-60, 60));
        wf(g + 32, in(-span, span)); wf(g + 36, in(-span, span)); wf(g + 40, 0.0f);
        w32(g + 48, rnd() % 4); w32(g + 52, 100 + i); w32(g + 56, odd ? rnd() % 2 : 0);
        wf(g + 68, 0.0f); wf(g + 72, 90.0f); w32(g + 84, rnd() % 8 ? 0xFFFFFFFFu : 100 + rnd() % n);
        g[92] = !odd || rnd() % 12 != 0;
        j->gm[i] = g; j->x[i] = x; j->y[i] = y; j->grp[i] = R32(g + 56); j->on[i] = g[92] ? ~0u : 0u;
    }
    for (uint32_t i = n; i < ((n + 3) & ~3u); i++) { j->on[i] = 0; j->x[i] = j->y[i] = 0.0f; j->grp[i] = 0; }
}
int main(void)
{
    _mm_setcsr((_mm_getcsr() & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u);
    unsigned long long asked = 0, wrong = 0, blocked = 0;
    for (int world = 0; world < 1500; world++) {
        const uint32_t n = world < 40 ? (uint32_t)world : 1 + rnd() % (world % 10 ? 300 : PEOPLE);
        people(n, world % 3 ? 3000.0f : 500.0f, 1);
        for (int q = 0; q < 60 && n; q++) {
            const uint32_t self = rnd() % n;
            Man m;
            memset(&m, 0, sizeof m);
            memset(s_own, 0, sizeof s_own);
            memcpy(s_own, s_rec[self], 96);
            m.g = s_own; m.pos = RV3(s_own);
            const float a = in(0, 6.28f), far = rnd() % 5 ? in(0, 400) : rnd() % 9 ? in(0, 9000) : rnd() % 2 ? 1e20f : NAN;
            OQ(&m, 1728) = _mm_setr_ps(cosf(a) * 80.0f, sinf(a) * 80.0f, 0.0f, 0.0f);
            OF(&m, 1712) = m.pos.x + cosf(a) * far; OF(&m, 1716) = m.pos.y + sinf(a) * far; OF(&m, 1720) = m.pos.z;
            __m128 va = _mm_setzero_ps(), vb = va;
            uint32_t wa[4] = { 0, 0, 0, 0 }, wb[4] = { 0, 0, 0, 0 };
            s_j.sorted = 0;
            const int ra = avoid(&s_j, &m, (int)self, &k_care[q % 3], &va, wa);
            crowd_sort(&s_j);
            const int rb = avoid(&s_j, &m, (int)self, &k_care[q % 3], &vb, wb);
            asked++; blocked += ra != 0;
            if (ra != rb || memcmp(&va, &vb, 16) || memcmp(wa, wb, 16)) { if (wrong++ < 5) printf("  world %d, %u people: asked all %d, strips %d\n", world, n, ra, rb); }
        }
    }
    printf("%llu questions, %llu not the same, %llu with somebody in the way\n", asked, wrong, blocked);
    for (uint32_t n = 26; n <= 832; n *= 2) {               /* as dense at every size: a person each 4 x 4 m */
        people(n, 200.0f * sqrtf((float)n), 0);
        unsigned long long groups[2] = { 0, 0 };
        for (int k = 0; k < 2; k++) {
            s_tested = 0;
            s_j.sorted = 0;
            if (k) crowd_sort(&s_j);
            for (uint32_t self = 0; self < n; self++) {
                Man m;
                memset(&m, 0, sizeof m);
                m.g = s_rec[self]; m.pos = RV3(s_rec[self]);
                OF(&m, 1712) = m.pos.x + 200.0f; OF(&m, 1716) = m.pos.y; OF(&m, 1720) = m.pos.z;
                OQ(&m, 1728) = _mm_setr_ps(80.0f, 0.0f, 0.0f, 0.0f);
                __m128 v = _mm_setzero_ps(); uint32_t who[4] = { 0, 0, 0, 0 };
                avoid(&s_j, &m, (int)self, &k_care[1], &v, who);
            }
            groups[k] = s_tested;
        }
        printf("  %3u people: groups of four tested %6llu asking all, %5llu by strips (%.1f a person)\n", n, groups[0], groups[1], (double)groups[1] / n);
    }
    printf(wrong || !blocked ? "WRONG\n" : "all the same\n");
    return wrong || !blocked;
}
