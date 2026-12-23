/* The transform store against a plain recompute, and the plan's promises, on random scenes (xform_store_host.py). */
#include <stdio.h>
#include <math.h>
#include <vector>
#include "xform_store.h"
extern "C" { uint8_t* vm_base; }
using namespace game;
static uint64_t s_x = 88172645463325252ull;
static uint32_t rnd() { s_x ^= s_x << 13; s_x ^= s_x >> 7; s_x ^= s_x << 17; return (uint32_t)(s_x >> 16); }
static float f(float a) { return a * ((float)(rnd() & 0xFFFFFF) / 8388607.5f - 1.0f); }
static int s_bad;
#define CHECK(x) do { if (!(x)) { if (s_bad++ < 10) printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static xf::Raw randomIn()
{
    xf::Raw in;
    in.v[xf::kScale] = xf::raw(_mm_setr_ps(1, 1, 1, 0));
    in.v[xf::kRotation] = xf::raw(normalize4(_mm_setr_ps(f(1), f(1), f(1), f(1) + 1.5f)));
    in.v[xf::kOffset] = xf::raw(_mm_setr_ps(f(100), f(100), f(100), 0));
    in.v[xf::kPivot] = xf::raw(_mm_setr_ps(f(1), f(1), f(1), 0));
    in.v[xf::kPlace] = xf::raw(_mm_setr_ps(f(1), f(1), f(1), 0));
    return in;
}
static double worst(const Mat4& a, const Mat4& b)
{
    float x[16], y[16]; memcpy(x, &a, 64); memcpy(y, &b, 64);
    double w = 0;
    for (int k = 0; k < 16; k++) { const double d = fabs(x[k] - y[k]); if (!(d <= w)) w = d; }
    return w;
}
static void scenes()
{
    enum { N = 3000, FRAMES = 200 };
    std::vector<xf::Raw> in(N); std::vector<int> parent(N); std::vector<uint32_t> at(N);
    std::vector<Mat4> truth(N); std::vector<uint8_t> moved(N);
    xf::Store s; s.now = 1;
    CHECK(s.make(1024));                                                   /* has to grow */
    for (int k = 0; k < N; k++) { in[k] = randomIn(); parent[k] = k && rnd() % 3 ? (int)(rnd() % (uint32_t)k) : -1; if (k > 2000) parent[k] = k - 1 - (int)(rnd() % 40); at[k] = 0x40000000u + 0x130u * (uint32_t)k; }
    uint64_t still = 0, followed = 0, made = 0, expected = 0;
    double off = 0;
    for (int fr = 0; fr < FRAMES; fr++) {
        s.now++;
        for (int k = 0; k < N; k++) {
            const bool own = fr == 0 || rnd() % 20 == 0;
            if (own && fr) in[k] = randomIn();
            const Mat4 l = xf::localOf(in[k]);
            truth[k] = parent[k] < 0 ? l : compose(truth[parent[k]], l);
            moved[k] = own || (parent[k] >= 0 && moved[parent[k]]);
            const int32_t r = s.rowOf(at[k]);
            CHECK(r >= 0);
            xf::RawMat p;
            if (parent[k] >= 0) p = s.out[s.find(at[parent[k]])];
            const xf::Outcome o = s.update((uint32_t)r, in[k], parent[k] >= 0 ? &p : 0);
            CHECK((o != xf::kStill) == (moved[k] != 0));
            still += o == xf::kStill; followed += o == xf::kFollowed; made += o == xf::kMoved; expected += moved[k];
            const double d = worst(s.world[r], truth[k]);
            if (!(d <= off)) off = d;
            const Mat4 back = xf::host(s.out[r]);
            CHECK(!memcmp(&back, &s.world[r], 64));
        }
    }
    CHECK(off == 0.0);
    CHECK(followed + made == expected);
    printf("scenes: %d nodes x %d frames, still %llu, followed %llu, made %llu, worst difference %g, rows %u of %u\n", N, FRAMES, (unsigned long long)still, (unsigned long long)followed, (unsigned long long)made, off, s.used, s.rows);
    /* a number that is none: the last good matrix stays, and comes right when the input does */
    const int32_t r = s.find(at[0]);
    const Mat4 good = s.world[r];
    xf::Raw broken = in[0]; broken.v[xf::kOffset] = xf::raw(_mm_setr_ps(NAN, 0, 0, 0));
    CHECK(s.update((uint32_t)r, broken, 0) == xf::kRefused); CHECK(!memcmp(&good, &s.world[r], 64));
    broken.v[xf::kOffset] = xf::raw(_mm_setr_ps(0, INFINITY, 0, 0));
    CHECK(s.update((uint32_t)r, broken, 0) == xf::kRefused);
    CHECK(s.update((uint32_t)r, in[0], 0) == xf::kStill);
    xf::Raw z = in[0]; z.v[xf::kRotation] = _mm_setzero_si128(); z.v[xf::kScale] = _mm_setzero_si128();
    CHECK(s.update((uint32_t)r, z, 0) == xf::kMoved); CHECK(xf::finite(s.world[r]));
    /* old rows go before the table grows */
    const uint32_t rows = s.rows;
    s.now += xf::Store::kOld + 1;
    for (uint32_t k = 0; k < rows; k++) CHECK(s.rowOf(0x50000000u + 0x130u * k) >= 0);
    CHECK(s.rows == rows); CHECK(s.find(at[5]) < 0 || s.used <= rows);
    s.drop();
}
static void plans()
{
    uint64_t seen[5] = {};
    for (int t = 0; t < 20000; t++) {
        const int n = 1 + (int)(rnd() % 60);
        std::vector<int32_t> p(n); std::vector<uint8_t> passive(n), due(n), was(n), when(n), scratch(n);
        for (int k = 0; k < n; k++) { p[k] = k && rnd() % 4 ? (int)(rnd() % (uint32_t)k) : -1; passive[k] = rnd() % 3 != 0; due[k] = rnd() % 3 != 0; }
        was = due;
        xf::plan(n, p.data(), passive.data(), due.data(), when.data(), scratch.data());
        /* the time each one is done at: now = its index, the tick loop = n + index, after = 2n + index */
        std::vector<int> time(n);
        for (int k = 0; k < n; k++) { seen[when[k]]++; time[k] = when[k] == xf::kNow ? k : when[k] == xf::kAfter ? 2 * n + k : n + k; }
        for (int k = 0; k < n; k++) {
            CHECK(due[k] >= was[k]);
            CHECK((when[k] == xf::kNot) == !due[k]);
            CHECK(when[k] != xf::kActive || !passive[k]);
            if (passive[k] == 0 && due[k]) CHECK(when[k] == xf::kActive);
            if (p[k] < 0) continue;
            if (due[p[k]]) { CHECK(due[k]); CHECK(time[p[k]] < time[k]); }     /* a child follows, after its parent */
        }
    }
    printf("plans: 20000 lists, not due %llu, tick %llu, before %llu, after %llu, in turn %llu\n", (unsigned long long)seen[0], (unsigned long long)seen[1], (unsigned long long)seen[2], (unsigned long long)seen[3], (unsigned long long)seen[4]);
}
int main() { scenes(); plans(); printf(s_bad ? "%d FAILED\n" : "all right\n", s_bad); return s_bad != 0; }
