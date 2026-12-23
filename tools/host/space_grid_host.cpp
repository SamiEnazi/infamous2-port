/* Host test of natives/main/space_grid.h: every question against a walk over everything, on random worlds with the bad
 * numbers the game can have (NaN, infinite, empty and huge boxes, negative sizes). Exit 0 = all the same. */
#include <math.h>
#include <stdio.h>
#include <vector>
#include <algorithm>
#include "space_grid.h"
using namespace game;

static uint32_t s_seed = 1;
static uint32_t rnd() { s_seed ^= s_seed << 13; s_seed ^= s_seed >> 17; s_seed ^= s_seed << 5; return s_seed; }
static float unit() { return (rnd() >> 8) / 16777216.0f; }
static float in(float a, float b) { return a + (b - a) * unit(); }
static int s_bad;
static void check(bool ok, const char* what, int round) { if (!ok && s_bad++ < 20) printf("  WRONG: %s (round %d)\n", what, round); }

static FlatBox randomBox(float world, int odd)
{
    const float x = in(-world, world), y = in(-world, world), w = in(0, world / 20), h = in(0, world / 20);
    FlatBox b = {x, x + w, y, y + h};
    if (odd && rnd() % 12 == 0) switch (rnd() % 7) {
        case 0: b.lo0 = NAN; break;
        case 1: b.hi1 = INFINITY; break;
        case 2: b.lo0 = -INFINITY; b.hi0 = INFINITY; break;
        case 3: b.lo0 = -world * 2; b.hi0 = world * 2; b.lo1 = -world; b.hi1 = world; break;
        case 4: std::swap(b.lo0, b.hi0); break;
        case 5: b.hi0 = b.lo0; b.hi1 = b.lo1; break;
        case 6: b = {-3.4e38f, 3.4e38f, y, y + h}; break;
    }
    return b;
}
static bool holds(const FlatBox& b, float a, float c) { return b.lo0 <= a && a <= b.hi0 && b.lo1 <= c && c <= b.hi1; }
static bool touch(const FlatBox& b, const FlatBox& q) { return BoxGrid::holdsAnything(b) && BoxGrid::holdsAnything(q) && b.lo0 <= q.hi0 && q.lo0 <= b.hi0 && b.lo1 <= q.hi1 && q.lo1 <= b.hi1; }

static void boxes()
{
    static BoxGrid g;
    uint64_t asked = 0, all = 0;
    for (int round = 0; round < 400; round++) {
        const uint32_t n = round < 4 ? (uint32_t)round : rnd() % 700;
        const float world = round & 1 ? 40000.0f : 900.0f;
        std::vector<FlatBox> b(n);
        for (auto& x : b) x = randomBox(world, round % 3);
        check(g.make(b.data(), n), "make", round);
        for (int q = 0; q < 120; q++) {
            if (q % 10 == 9 && n) { const uint32_t j = rnd() % n; b[j] = randomBox(world, 1); g.moved(j); }
            float x = in(-world * 1.1f, world * 1.1f), y = in(-world * 1.1f, world * 1.1f);
            if (q == 5) x = NAN;
            if (q == 6) y = INFINITY;
            if (n && q % 4 == 0) { const FlatBox& e = b[rnd() % n]; if (isfinite(e.lo0) && isfinite(e.hi1)) { x = e.lo0; y = e.hi1; } }     /* on a corner */
            const uint32_t first = q % 3 ? 0 : rnd() % (n + 1), end = q % 3 ? n : first + (n - first) / 2;
            std::vector<uint32_t> want, got;
            for (uint32_t j = first; j < end; j++) if (holds(b[j], x, y)) want.push_back(j);
            uint32_t before = 0; bool rising = true, any = false;
            g.at(x, y, first, end, [&](uint32_t j) {
                asked++;
                if (any && j <= before) rising = false;
                any = true; before = j;
                if (holds(b[j], x, y)) got.push_back(j);
            });
            all += end - first;
            check(rising, "boxes at a point: in order, each once", round);
            check(want == got, "boxes at a point", round);
            const FlatBox w = {x, x + in(0, world / 5), y, y + in(0, world / 5)};
            std::vector<uint32_t> t, u;
            for (uint32_t j = 0; j < n; j++) if (touch(b[j], w)) t.push_back(j);
            std::vector<int> seen(n);
            g.touching(w, [&](uint32_t j) { seen[j]++; if (touch(b[j], w)) u.push_back(j); });
            std::sort(u.begin(), u.end());
            check(t == u, "boxes touching a box", round);
            check(std::all_of(seen.begin(), seen.end(), [](int k) { return k < 2; }), "boxes touching a box: each once", round);
            /* a segment: against the four-lane slab test on all boxes */
            const float x1 = in(-world, world), y1 = in(-world, world);
            std::vector<uint8_t> passed(n);
            g.along(x, y, x1, y1, [&](uint32_t j) { passed[j]++; });
            const float from[3] = {x, y, 5}, to[3] = {x1, y1, q & 1 ? 5.0f : 9.0f};
            for (uint32_t j = 0; j < n; j++) {
                Boxes4 four;
                four.lo[0] = _mm_set1_ps(b[j].lo0); four.hi[0] = _mm_set1_ps(b[j].hi0); four.lo[1] = _mm_set1_ps(b[j].lo1); four.hi[1] = _mm_set1_ps(b[j].hi1);
                four.lo[2] = _mm_setr_ps(0, 0, 20, 7); four.hi[2] = _mm_setr_ps(10, 5, 30, 6);
                __m128 t0;
                const int hit = isfinite(x) && isfinite(y) ? segmentHits4(four, from, to, &t0) : 0;
                check(!(hit & 1) || passed[j] == 1, "boxes along a segment", round);
                check(passed[j] < 2, "boxes along a segment: each once", round);
                check(!(hit & 12), "a box above the segment and an empty box are not hit", round);
                if (hit & 1) {                                   /* the way in is on the box */
                    float t[4]; _mm_storeu_ps(t, t0);
                    const double px = x + ((double)x1 - x) * t[0], e = world * 1e-4;
                    check(t[0] >= 0 && t[0] <= 1 && px >= b[j].lo0 - e && px <= b[j].hi0 + e, "the way in", round);
                }
            }
        }
    }
    printf("boxes: %llu asked where a walk asks %llu\n", (unsigned long long)asked, (unsigned long long)all);
}

struct T { uint32_t id, kinds; float x, y, z, r; bool live; };
static void things()
{
    static MovingGrid g;
    uint64_t tested = 0, all = 0, moves = 0;
    for (int round = 0; round < 120; round++) {
        const uint32_t n = round < 3 ? (uint32_t)round * 3 + 1 : 1 + rnd() % 1500;
        const float world = round & 1 ? 20000.0f : 300.0f, cell = round % 5 == 4 ? 7.0f : 250.0f;
        check(g.begin(cell), "begin", round);
        std::vector<T> t(n);
        auto place = [&](T& a) {
            a.x = in(-world, world); a.y = in(-world, world); a.z = in(-200, 200); a.r = in(0, 120);
            a.kinds = 1u << (rnd() % 4);
            if (rnd() % 40 == 0) switch (rnd() % 5) { case 0: a.x = NAN; break; case 1: a.r = 3 * cell; break; case 2: a.y = INFINITY; break; case 3: a.r = NAN; break; case 4: a.x = 3e30f; break; }
        };
        for (uint32_t i = 0; i < n; i++) { t[i].id = 0x30000000u + i * 0x40; t[i].live = true; place(t[i]); g.put(t[i].id, t[i].kinds, t[i].x, t[i].y, t[i].z, t[i].r); }
        for (int step = 0; step < 40; step++) {
            for (auto& a : t) {
                const uint32_t k = rnd() % 20;
                if (k == 0) { check(g.drop(a.id) == a.live, "drop", round); a.live = false; }
                else if (k < 6) { if (k == 1 || !a.live) place(a); else { a.x += in(-9, 9); a.y += in(-9, 9); } a.live = true; g.put(a.id, a.kinds, a.x, a.y, a.z, a.r); moves++; }
            }
            if (step == 20) {                                    /* an owner's pass: half of them are gone */
                g.mark();
                for (auto& a : t) if (a.live) { if (rnd() & 1) g.see(g.put(a.id, a.kinds, a.x, a.y, a.z, a.r)); else a.live = false; }
                g.dropUnseen();
            }
            uint32_t live = 0;
            for (auto& a : t) {
                live += a.live;
                const uint32_t s = g.find(a.id);
                check((s != MovingGrid::kNone) == a.live, "find", round);
                if (s != MovingGrid::kNone) { float p[4]; g.placeOf(s, p); check(g.idOf(s) == a.id && !memcmp(p, &a.x, 16), "the thing's own numbers", round); }
            }
            check(live == g.count(), "count", round);
            const float x = in(-world, world), y = in(-world, world), z = in(-200, 200), R = step % 7 == 0 ? in(0, world) : in(0, 300);
            const uint32_t kinds = step % 3 ? kSpaceAll : 1u + rnd() % 15;
            std::vector<uint32_t> want, got;
            auto d2 = [&](const T& a) { const float dx = a.x - x, dy = a.y - y, dz = a.z - z; return dx * dx + dy * dy + dz * dz; };
            for (auto& a : t) if (a.live && (a.kinds & kinds) && d2(a) <= (a.r + R) * (a.r + R)) want.push_back(a.id);
            tested += g.sphere(x, y, z, R, kinds, [&](uint32_t s, float) { got.push_back(g.idOf(s)); });
            all += live;
            std::sort(got.begin(), got.end());
            check(want == got, "sphere", round);
            const float lo[3] = {x, y, z}, hi[3] = {x + in(0, 400), y + in(0, 400), z + in(0, 50)};
            want.clear(); got.clear();
            for (auto& a : t) {
                if (!a.live || !(a.kinds & kinds) || !(isfinite(a.x) || isinf(a.x)) || a.r != a.r) continue;
                float s = 0; const float c[3] = {a.x, a.y, a.z};
                for (int k = 0; k < 3; k++) { const float o = std::max(std::max(lo[k] - c[k], c[k] - hi[k]), 0.0f); s += o * o; }
                if (s <= a.r * a.r) want.push_back(a.id);
            }
            g.box(lo, hi, kinds, [&](uint32_t s) { got.push_back(g.idOf(s)); });
            std::sort(got.begin(), got.end());
            check(want == got, "box", round);
            /* the nearest 5 with an even number */
            std::vector<std::pair<float, uint32_t>> o;
            for (auto& a : t) if (a.live && (a.kinds & kinds) && d2(a) <= R * R && !(a.id & 0x40) && a.r == a.r) o.push_back({d2(a), g.find(a.id)});
            std::sort(o.begin(), o.end());
            MovingGrid::Near near[5];
            const uint32_t m = g.nearest(x, y, z, R, kinds, 5, near, [&](uint32_t s) { return !(g.idOf(s) & 0x40); });
            bool same = m == std::min<size_t>(5, o.size());
            for (uint32_t k = 0; same && k < m; k++) same = near[k].slot == o[k].second && near[k].d2 == o[k].first;
            check(same, "nearest", round);
            /* a segment */
            const float from[3] = {x, y, z}, to[3] = {step % 5 == 0 ? x : in(-world, world), step % 6 == 0 ? y : in(-world, world), z}, thick = step & 1 ? 0.0f : 30.0f;
            std::vector<int> hit(n);
            g.ray(from, to, thick, kinds, [&](uint32_t s, float at) { hit[(g.idOf(s) - 0x30000000u) / 0x40]++; check(at >= 0 && at <= 1, "ray: its place", round); });
            for (uint32_t i = 0; i < n; i++) {
                const T& a = t[i];
                bool h = false, sure = false;
                if (a.live && (a.kinds & kinds) && isfinite(a.x) && isfinite(a.y) && a.r == a.r) {
                    const double ex = (double)a.x - x, ey = (double)a.y - y, ez = (double)a.z - z, dx = (double)to[0] - x, dy = (double)to[1] - y, dd = dx * dx + dy * dy;
                    double u = dd > 1e-12 ? (ex * dx + ey * dy) / dd : 0; u = u < 0 ? 0 : u > 1 ? 1 : u;
                    const double d = sqrt((ex - u * dx) * (ex - u * dx) + (ey - u * dy) * (ey - u * dy) + ez * ez), reach = (double)a.r + thick;
                    h = d <= reach; sure = fabs(d - reach) > 0.05 && fabs(a.x) < 1e6;
                }
                check(hit[i] < 2, "ray: each once", round);
                if (sure || !h) check(!sure || hit[i] == (h ? 1 : 0), "ray", round);
            }
        }
    }
    printf("things: %llu lanes tested where a walk tests %llu; %llu puts, %llu of them into another cell\n", (unsigned long long)tested, (unsigned long long)all,
           (unsigned long long)moves, (unsigned long long)g.changedCell());
}

/* the tests a question needs in a crowd that grows at the same density */
static void growth()
{
    static MovingGrid g;
    printf("n characters, 2 m apart on average, each asks who is within 4 m:\n");
    for (uint32_t n = 25; n <= 1600; n *= 2) {
        g.begin(400);
        const float side = 200.0f * sqrtf((float)n);
        std::vector<float> x(n), y(n);
        for (uint32_t i = 0; i < n; i++) { x[i] = in(0, side); y[i] = in(0, side); g.put(16 * i + 16, 1, x[i], y[i], 0, 40); }
        uint64_t lanes = 0, found = 0;
        for (uint32_t i = 0; i < n; i++) lanes += g.sphere(x[i], y[i], 0, 400, 1, [&](uint32_t, float) { found++; });
        printf("  n %4u: a walk %8u, the cells %6llu lanes (%.1f a question), %.1f in reach\n", n, n * n, (unsigned long long)lanes, (double)lanes / n, (double)found / n);
    }
}

int main()
{
    boxes();
    things();
    growth();
    printf(s_bad ? "%d WRONG\n" : "all the same\n", s_bad);
    return s_bad != 0;
}
