/* natives/main/pc_physics_solver.cpp on made-up piles: no NaN from any input, and the answer is one (what pushes does not
 * separate, what separates does not push, nothing kept moves into its contact, friction inside its limit).
 * clang++ -O2 -std=c++20 -msse4.1 tests/pc_physics/test_solver.cpp -o test_solver && ./test_solver */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <chrono>
#include <vector>
#include "../../natives/main/pc_physics_solver.cpp"
#include "../../natives/main/pc_physics_pile.cpp"
using namespace game::phys;

static uint32_t s_r = 12345;
static float rnd(float a, float b) { s_r = s_r * 1664525u + 1013904223u; return a + (b - a) * (float)(s_r >> 8) / 16777216.0f; }
static __m128 vec(float x, float y, float z) { return _mm_setr_ps(x, y, z, 0); }
/* (three calls as arguments of one function would come in another order from another compiler: other piles) */
static __m128 rvec(float a, float b, float c, float d, float e, float f) { const float x = rnd(a, b), y = rnd(c, d), z = rnd(e, f); return vec(x, y, z); }
static float at(__m128 v, int i) { alignas(16) float f[4]; _mm_store_ps(f, v); return f[i]; }
static int s_bad;
static void bad(const char* what, int seed, double a, double b) { if (s_bad++ < 20) printf("BAD %s (pile %d): %g %g\n", what, seed, a, b); }

struct Made { std::vector<__m128> pushes; std::vector<SolveBody> bodies; std::vector<SolveContact> contacts; std::vector<SolveResult> places, speeds; std::vector<float> left; std::vector<char> room; Pile p; };
/* a tower / heap of boxes on the ground, four contacts a face, and a few sideways ones */
static void make(Made& m, int nb, int extra, bool ranked, float fall)
{
    m.bodies.clear(); m.contacts.clear();
    for (int i = 0; i < nb; i++) {
        SolveBody b;
        const float mass = rnd(20, 2000), half = 50;
        b.center = _mm_add_ps(rvec(-5, 5, -5, 5, 0, 0), vec(0, 0, 50.0f + 100.0f * (float)i));
        const float inertia = mass * (2 * half * 2 * half) / 6.0f;
        b.turn[0] = vec(1 / inertia, 0, 0); b.turn[1] = vec(0, 1 / inertia, 0); b.turn[2] = vec(0, 0, 1 / inertia);
        b.push = 1 / mass; b.mass = mass;
        m.bodies.push_back(b);
    }
    auto contact = [&](int a, int b, __m128 p, __m128 n) {
        SolveContact k;
        k.point[0] = k.point[1] = p; k.normal = n; k.relative = rvec(-60, 60, -60, 60, -fall, 5);
        k.separation = rnd(-8, 1); k.friction = rnd(0, 1); k.restitution = rnd(0, 0.5f);
        k.priority = ranked ? (int)rnd(0, 3.99f) : 0; k.flags = 7; k.body[0] = a; k.body[1] = b;
        k.lessMass = b < 0 ? m.bodies[a].mass : minf(m.bodies[a].mass, m.bodies[b].mass);
        m.contacts.push_back(k);
    };
    for (int i = 0; i < nb; i++)
        for (int q = 0; q < 4; q++) contact(i, i - 1, vec(q & 1 ? 50.f : -50.f, q & 2 ? 50.f : -50.f, 100.0f * (float)i), vec(0, 0, 1));
    for (int i = 0; i < extra; i++) {
        float x = rnd(-1, 1), y = rnd(-1, 1), z = rnd(-1, 1), l = sqrtf(x * x + y * y + z * z + 1e-6f);
        const int a = (int)rnd(0, (float)nb - 0.01f), b = (int)rnd(-1, (float)nb - 0.01f);
        contact(a, b == a ? -1 : b, rvec(-50, 50, -50, 50, 0, 100.f * (float)nb), vec(x / l, y / l, z / l));
    }
}
/* the contacts' speeds from speeds of the bodies, as in the game (make's own fit no bodies: such a pile may have no answer) */
static void moving(Made& m)
{
    std::vector<__m128> v, w;
    for (size_t i = 0; i < m.bodies.size(); i++) { v.push_back(rvec(-300, 300, -300, 300, -600, 100)); w.push_back(rvec(-3, 3, -3, 3, -3, 3)); }
    for (SolveContact& k : m.contacts) {
        __m128 r[2];
        for (int q = 0; q < 2; q++) { const int o = k.body[q]; r[q] = o < 0 ? _mm_setzero_ps() : _mm_add_ps(v[(size_t)o], crossed(w[(size_t)o], _mm_sub_ps(k.point[q], m.bodies[(size_t)o].center))); }
        k.relative = _mm_sub_ps(r[0], r[1]);
    }
}
static void prepare(Made& m, uint32_t flags, bool large = false)
{
    const uint32_t n = (uint32_t)m.contacts.size();
    m.places.assign(m.bodies.size(), SolveResult{}); m.speeds.assign(m.bodies.size(), SolveResult{}); m.left.assign(n, 0);
    m.pushes.resize(n, _mm_setzero_ps());
    m.room.assign((large ? solve_large_room(n, (uint32_t)m.bodies.size()) : solve_room(n)) + 16 + 64, 0x5A);
    m.p = Pile{m.bodies.data(), m.contacts.data(), m.places.data(), m.speeds.data(), m.left.data(), (void*)(((uintptr_t)m.room.data() + 15) & ~(uintptr_t)15),
               (uint32_t)m.bodies.size(), n, flags, 77, false, 0, 0, large ? m.pushes.data() : 0, false};
}
static void finite(Made& m, int seed, bool large = false)
{
    for (auto* r : {&m.places, &m.speeds}) for (auto& o : *r) for (int i = 0; i < 3; i++)
        if (!(fabsf(at(o.linear, i)) < 1e20f) || !(fabsf(at(o.angular, i)) < 1e3f)) bad("not finite", seed, at(o.linear, i), at(o.angular, i));
    const char* end = (const char*)m.p.room + (large ? solve_large_room(m.p.contactCount, m.p.bodyCount) : solve_room(m.p.contactCount));
    for (int i = 0; i < 32 && end + i < m.room.data() + m.room.size(); i++) if (end[i] != 0x5A) { bad("room", seed, i, 0); break; }
}
/* 150 balls of different weights fall into a pit, roll and come to rest: the solver with turning, step after step as the driver
 * does it (speeds after the update, then impacts and places), its impulses kept from step to step */
static void balls()
{
    struct Ball { float p[3], v[3], w[3], r, m; };
    std::vector<Ball> ball;
    for (int i = 0; i < 150; i++) { Ball b{}; b.r = rnd(15, 35); b.m = b.r * b.r * b.r * 0.004f * rnd(0.3f, 3); b.p[0] = rnd(-120, 120); b.p[1] = rnd(-120, 120); b.p[2] = 60.0f + 25.0f * (float)i; ball.push_back(b); }
    struct Key { int a, b; };
    std::vector<Key> keys, before; std::vector<__m128> pushed;
    Made m; const float dt = 1.0f / 60, wall = 160;
    uint32_t most = 0, stuck = 0, open = 0; uint64_t sweeps = 0, solves = 0;
    float deepest = 0, energy = 0;
    auto look = [&] {
        m.bodies.clear(); m.contacts.clear(); keys.clear();
        for (const Ball& b : ball) { SolveBody o; const float i = 1 / (0.4f * b.m * b.r * b.r); o.center = vec(b.p[0], b.p[1], b.p[2]); o.turn[0] = vec(i, 0, 0); o.turn[1] = vec(0, i, 0); o.turn[2] = vec(0, 0, i); o.push = 1 / b.m; o.mass = b.m; m.bodies.push_back(o); }
        auto put = [&](int a, int b, const float n[3], float sep) {
            SolveContact k; const Ball& x = ball[(size_t)a];
            float rel[3], p[3];
            for (int c = 0; c < 3; c++) p[c] = x.p[c] - n[c] * x.r;
            auto speed = [&](const Ball& o, float out[3]) { const float q[3] = {p[0] - o.p[0], p[1] - o.p[1], p[2] - o.p[2]}; for (int c = 0; c < 3; c++) out[c] = o.v[c] + o.w[(c + 1) % 3] * q[(c + 2) % 3] - o.w[(c + 2) % 3] * q[(c + 1) % 3]; };
            speed(x, rel);
            if (b >= 0) { float other[3]; speed(ball[(size_t)b], other); for (int c = 0; c < 3; c++) rel[c] -= other[c]; }
            k.point[0] = k.point[1] = vec(p[0], p[1], p[2]); k.normal = vec(n[0], n[1], n[2]); k.relative = vec(rel[0], rel[1], rel[2]);
            k.separation = sep; k.friction = 0.6f; k.restitution = 0.3f; k.lessMass = b < 0 ? x.m : fminf(x.m, ball[(size_t)b].m); k.priority = 0; k.flags = 7;
            k.body[0] = a; k.body[1] = b < 0 ? -1 : b;
            m.contacts.push_back(k); keys.push_back(Key{a, b});
        };
        for (int i = 0; i < (int)ball.size(); i++) {
            const Ball& x = ball[(size_t)i];
            const float n0[5][3] = {{0, 0, 1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}}, d0[5] = {x.p[2] - x.r, x.p[0] + wall - x.r, wall - x.p[0] - x.r, x.p[1] + wall - x.r, wall - x.p[1] - x.r};
            for (int k = 0; k < 5; k++) if (d0[k] < 0.5f) put(i, -1 - k, n0[k], d0[k]);
            for (int j = 0; j < i; j++) {
                const Ball& y = ball[(size_t)j];
                float d[3]; float q = 0; for (int c = 0; c < 3; c++) { d[c] = x.p[c] - y.p[c]; q += d[c] * d[c]; }
                const float reach = x.r + y.r + 0.5f;
                if (q > reach * reach || q < 1e-6f) continue;
                q = sqrtf(q); for (int c = 0; c < 3; c++) d[c] /= q;
                put(i, j, d, q - x.r - y.r);
            }
        }
        if (m.contacts.size() > most) most = (uint32_t)m.contacts.size();
    };
    auto apply = [&](const std::vector<SolveResult>& g, float place) {
        for (size_t i = 0; i < ball.size(); i++) for (int c = 0; c < 3; c++) {
            if (place > 0) { ball[i].p[c] += at(g[i].linear, c); continue; }
            ball[i].v[c] += at(g[i].linear, c); ball[i].w[c] += at(g[i].angular, c); ball[i].p[c] -= place * at(g[i].linear, c);
        }
    };
    for (int frame = 0; frame < 1500; frame++) {
        for (Ball& b : ball) { b.v[2] -= 980.0f * dt; for (int c = 0; c < 3; c++) b.p[c] += b.v[c] * dt; }
        look();
        if (m.contacts.empty()) continue;
        m.pushes.assign(m.contacts.size(), _mm_setzero_ps());
        for (size_t i = 0; i < keys.size(); i++) for (size_t j = 0; j < before.size(); j++) if (keys[i].a == before[j].a && keys[i].b == before[j].b) { m.pushes[i] = pushed[j]; break; }
        prepare(m, 1, true); solve_large(m.p); finite(m, frame, true);
        sweeps += m.p.steps; solves++; open += m.p.givenUp;
        apply(m.speeds, -dt); before = keys; pushed = m.pushes;
        look();
        prepare(m, 6, true); solve_large(m.p); finite(m, frame, true);
        sweeps += m.p.steps; solves++; open += m.p.givenUp;
        if (m.p.stuck) stuck++;
        apply(m.places, 1); apply(m.speeds, 0);
        if (frame >= 1200) {
            for (const SolveContact& k : m.contacts) if (k.separation < deepest) deepest = k.separation;
            float e = 0, w = 0; for (const Ball& b : ball) { e += b.m * (b.v[0] * b.v[0] + b.v[1] * b.v[1] + b.v[2] * b.v[2]); w += b.m; }
            energy = fmaxf(energy, sqrtf(e / w));
        }
    }
    float top = 0; for (const Ball& b : ball) { top = fmaxf(top, b.p[2]); if (b.p[2] < b.r - 3 || fabsf(b.p[0]) > wall || fabsf(b.p[1]) > wall) bad("a ball left the pit", 0, b.p[2], b.p[0]); }
    printf("150 balls in a pit: up to %u contacts, %.1f sweeps a solve, %u of %llu not still, stuck %u; at rest: deepest %.2f cm, speed %.2f cm/s, top %.0f\n", most, (double)sweeps / (double)solves, open, (unsigned long long)solves, stuck, deepest, energy, top);
    if (stuck) bad("balls are called stuck", 0, stuck, 0);
    if (deepest < -3 || energy > 2.5f) bad("the balls do not come to rest", 0, deepest, energy);
}
int main()
{
    /* 1. the normals alone: the conditions of the answer, on the solver's own state, with speeds that bodies can have. A held contact
     * is at 0 but for the rounding of what cancels out there (a wedge's bodies push each other with thousands), one that is not
     * held may not move in at all, however fast the pile is. The second time with the way out of a circle alone (relax) */
    for (int way = 0; way < 2; way++) {
        uint64_t gone = 0, nodes = 0, steps = 0, held = 0; uint32_t circles = 0, open = 0;
        double most = 0, off = 0, lowest = 0;
        for (int seed = 0; seed < (way ? 4000 : 120000); seed++) {
            Made m; make(m, 1 + seed % 6, seed % 13 + (seed % 7 ? 0 : 20), seed % 3 == 0, 300); moving(m);
            prepare(m, kSolveRest);
            Solver s(m.p);
            for (uint32_t i = 0; i < s.n; i++) s.b[i] = dotf(m.contacts[i].relative, m.contacts[i].normal);
            const std::vector<float> b0(s.b, s.b + s.n);
            if (way) s.relax(1); else s.settle(1);
            circles += s.loose; open += s.loose && m.p.givenUp;
            gone += s.gone.n; nodes += s.n; steps += m.p.steps;
            std::vector<char> where(s.n, 0);               /* 0 not held, 1 held, 2 given up (the game's rule: what can't join is left out) */
            for (uint32_t a = 0; a < s.active.n; a++) where[s.active.at[a]] = 1;
            for (uint32_t a = 0; a < s.gone.n; a++) where[s.gone.at[a]] = 2;
            for (uint32_t i = 0; i < s.n; i++) {
                double again = b0[i];
                for (uint32_t j = 0; j < s.n; j++) if (s.built[j]) again += (double)s.f[j] * s.columns[(size_t)j * s.stride + i];
                const double b = s.b[i];
                off = fmax(off, fabs(again - b));
                if (s.f[i] < (s.loose ? 0.0f : -20.0f)) bad("pulls", seed, s.f[i], 0);
                if (fabs(again - b) > 1.0) bad("drift", seed, again, b);      /* (a third of a millimetre in a 30 Hz step; most have none) */
                if (s.loose) { if (b < -1.0 && !m.p.givenUp) bad("moves in, and nobody was told", seed, b, 0); continue; }
                if (where[i] == 1) { held++; most = fmax(most, fabs(b)); if (fabs(b) > 0.5) bad("set not still", seed, b, 0); }
                if (where[i] == 0) { lowest = fmin(lowest, b); if (b < -0.0101) bad("moves in", seed, b, 0); }
            }
        }
        printf("normals%s: %llu contacts, %llu given up, %llu steps; held %llu, at most %.3f cm/s from still; not held: lowest %.4f; drift %.3f; circles %u, not ended %u\n", way ? ", relaxed" : "",
               (unsigned long long)nodes, (unsigned long long)gone, (unsigned long long)steps, (unsigned long long)held, most, lowest, off, circles, open);
        if (!circles) bad("no pile went round in circles: that way out is not looked at", 0, 0, 0);
    }
    /* 2. whole piles, every kind */
    for (int seed = 0; seed < 4000; seed++) {
        Made m; make(m, 1 + seed % 9, seed % 40, seed % 2 == 0, seed % 5 ? 200.f : 5000.f);
        prepare(m, seed % 4 == 0 ? 1 : seed % 4 == 1 ? 2 : seed % 4 == 2 ? 4 : 6);
        solve_pile(m.p); finite(m, seed);
    }
    /* 3. a box at rest with gravity's push: it stops, and does not turn */
    {
        Made m; make(m, 1, 0, false, 0);
        m.bodies[0].center = vec(0, 0, 50);
        for (auto& k : m.contacts) { k.relative = vec(0, 0, -16); k.friction = 0.5f; }
        prepare(m, 1); solve_pile(m.p);
        if (fabsf(at(m.speeds[0].linear, 2) - 16) > 0.02f || fabsf(at(m.speeds[0].angular, 0)) > 1e-3f) bad("box at rest", 0, at(m.speeds[0].linear, 2), at(m.speeds[0].angular, 0));
        /* sliding at 100 with friction 0.5: slows by half of what holds it up */
        for (auto& k : m.contacts) k.relative = vec(100, 0, -16);
        prepare(m, 1); solve_pile(m.p);
        printf("sliding box: gains %.2f along, %.2f up, turns %.4f\n", at(m.speeds[0].linear, 0), at(m.speeds[0].linear, 2), at(m.speeds[0].angular, 1));
        if (at(m.speeds[0].linear, 0) > -4 || at(m.speeds[0].linear, 0) < -12) bad("sliding box", 0, at(m.speeds[0].linear, 0), 0);
    }
    /* 4. bad input: masses of zero, zero normals, NaN and huge numbers */
    const float evil[] = {0, -0.0f, 1e38f, -1e38f, INFINITY, -INFINITY, NAN, 1e-42f, 1e20f};
    for (int seed = 0; seed < 4000; seed++) {
        Made m; make(m, 1 + seed % 5, seed % 9, seed % 2 == 0, 200);
        for (int q = 0; q < 1 + seed % 4; q++) {
            const float e = evil[(int)rnd(0, 8.99f)];
            SolveContact& k = m.contacts[(size_t)rnd(0, (float)m.contacts.size() - 0.01f)];
            SolveBody& b = m.bodies[(size_t)rnd(0, (float)m.bodies.size() - 0.01f)];
            switch ((int)rnd(0, 8.99f)) {
            case 0: b.push = e; break;           case 1: b.turn[(int)rnd(0, 2.99f)] = vec(e, 0, e); break;
            case 2: k.normal = vec(e, e, e); break; case 3: k.relative = vec(e, 0, 0); break;
            case 4: k.separation = e; break;     case 5: k.friction = e; break;
            case 6: k.restitution = e; break;    case 7: k.lessMass = e; break;
            default: k.point[0] = vec(0, e, 0);
            }
        }
        prepare(m, seed % 4 == 0 ? 1 : seed % 4 == 1 ? 2 : seed % 4 == 2 ? 4 : 6);
        solve_pile(m.p); finite(m, 100000 + seed);
    }
    /* 4a. the way out with a reach, any contact being one that yields: numbers, and never farther than the reach or what the world wants */
    for (int seed = 0; seed < 8000; seed++) {
        Made m; make(m, 1 + seed % 9, seed % 40, seed % 2 == 0, 200);
        const bool large = seed % 3 == 0, evils = seed % 5 == 0;
        for (SolveContact& k : m.contacts) { k.separation = rnd(-60, 1); if (k.body[1] < 0 ? rnd(0, 1) < 0.5f : true) k.flags |= kSolveLoose; }
        if (evils) for (int q = 0; q < 3; q++) {
            const float e = evil[(int)rnd(0, 8.99f)];
            SolveContact& k = m.contacts[(size_t)rnd(0, (float)m.contacts.size() - 0.01f)];
            switch ((int)rnd(0, 3.99f)) { case 0: k.separation = e; break; case 1: k.point[1] = vec(e, 0, e); break; case 2: k.normal = vec(0, e, 0); break; default: k.priority = e < 0 ? INT32_MIN : INT32_MAX; }
        }
        prepare(m, seed % 4 ? 6 : 4, large);
        m.p.reach = seed % 7 ? 20.0f : evil[seed / 7 % 9];
        if (large) solve_large(m.p); else solve_pile(m.p);
        finite(m, 150000 + seed, large);
        if (evils || !(m.p.reach == 20.0f) || m.p.stuck) continue;
        for (size_t o = 0; o < m.bodies.size(); o++) {
            float most = 20.0f;
            for (const SolveContact& k : m.contacts) if ((k.body[0] == (int)o || k.body[1] == (int)o) && !(k.flags & kSolveLoose)) most = fmaxf(most, 2.0f * fabsf(k.separation));
            const float way = sqrtf(dotf(m.places[o].linear, m.places[o].linear));
            if (way > most * 1.001f) bad("farther than its reach", seed, way, most);
        }
    }
    /* 4a'. between the floor and a body of a lower rank 40 cm in it: the floor has its way, in any order; and the first correction from above
     * the floor goes 20 cm. 1 kg under 1000 kg is held */
    for (int large = 0; large < 2; large++) for (int turned = 0; turned < 2; turned++) {
        Made m; make(m, 1, 0, false, 0);
        for (auto& k : m.contacts) { k.relative = _mm_setzero_ps(); k.separation = -1.5f; }
        const std::vector<SolveContact> floor = m.contacts;
        std::vector<SolveContact> above = floor;
        for (auto& k : above) { k.point[0] = k.point[1] = _mm_add_ps(k.point[0], vec(0, 0, 100)); k.normal = vec(0, 0, -1); k.separation = -40; k.relative = vec(0, 0, 1500); k.flags |= kSolveLoose; }
        m.contacts.insert(turned ? m.contacts.begin() : m.contacts.end(), above.begin(), above.end());
        prepare(m, 4, large); m.p.reach = 20;
        if (large) solve_large(m.p); else solve_pile(m.p);
        if (!m.p.stuck) bad("a contradiction is none", large, turned, 0);
        float left[2] = {0, 0};                            /* the floor's, the body's. (Its sweeps leave the large one's floor a little open; the driver lets go what yields) */
        for (size_t i = 0; i < m.contacts.size(); i++) { float& l = left[yields(m.contacts[i])]; l = fminf(l, m.left[i]); }
        if (!(left[1] < -5) || !(left[1] < left[0]) || (!large && left[0] < -1)) bad("the wrong one lets go", large, left[0], left[1]);
        m.contacts = above; prepare(m, 4, large); m.p.reach = 20;
        if (large) solve_large(m.p); else solve_pile(m.p);
        if (fabsf(at(m.places[0].linear, 2) + 20) > 0.01f) bad("not by its reach", large, at(m.places[0].linear, 2), 0);
    }
    for (float heavy : {50.0f, 200.0f, 1000.0f, 5000.0f}) {
        Made m; make(m, 2, 0, false, 0);
        for (int i = 0; i < 2; i++) { SolveBody& b = m.bodies[(size_t)i]; const float mass = i ? heavy : 1.0f, t = 6.0f / (mass * 10000.0f); b.mass = mass; b.push = 1 / mass; b.turn[0] = vec(t, 0, 0); b.turn[1] = vec(0, t, 0); b.turn[2] = vec(0, 0, t); }
        for (auto& k : m.contacts) { k.relative = _mm_setzero_ps(); k.separation = k.body[1] < 0 ? -1.0f : -9.0f; k.lessMass = 1; }
        prepare(m, 4); m.p.reach = 20;
        solve_pile(m.p);
        if (m.p.stuck || fabsf(at(m.places[0].linear, 2)) > 0.1f || fabsf(at(m.places[1].linear, 2) - 8) > 0.2f) bad("something light under something heavy", (int)heavy, at(m.places[0].linear, 2), at(m.places[1].linear, 2));
    }
    /* 4b. the same for the iterative one, and with starts that are nonsense */
    for (int seed = 0; seed < 4000; seed++) {
        Made m; make(m, 1 + seed % 25, seed % 60, seed % 2 == 0, seed % 5 ? 200.f : 5000.f);
        if (seed & 1) for (int q = 0; q < 1 + seed % 7; q++) {
            const float e = evil[(int)rnd(0, 8.99f)];
            SolveContact& k = m.contacts[(size_t)rnd(0, (float)m.contacts.size() - 0.01f)];
            SolveBody& b = m.bodies[(size_t)rnd(0, (float)m.bodies.size() - 0.01f)];
            switch ((int)rnd(0, 10.99f)) {
            case 0: b.push = e; break;           case 1: b.turn[(int)rnd(0, 2.99f)] = vec(e, 0, e); break;
            case 2: k.normal = vec(e, e, e); break; case 3: k.relative = vec(e, 0, 0); break;
            case 4: k.separation = e; break;     case 5: k.friction = e; break;
            case 6: k.restitution = e; break;    case 7: k.lessMass = e; break;
            case 8: b.center = vec(e, 0, 0); break; case 9: k.priority = e < 0 ? INT32_MIN : INT32_MAX; break;
            default: k.point[0] = vec(0, e, 0);
            }
            m.pushes.resize(m.contacts.size(), _mm_setzero_ps());
            m.pushes[(size_t)rnd(0, (float)m.contacts.size() - 0.01f)] = _mm_setr_ps(e, 1, e, rnd(0, 1) < 0.5f ? e : 1e6f);
        }
        prepare(m, seed % 4 == 0 ? 1 : seed % 4 == 1 ? 2 : seed % 4 == 2 ? 4 : 6, true);
        solve_large(m.p); finite(m, 200000 + seed, true);
        if (m.p.flags & kSolveRest) for (const __m128& v : m.pushes) if (!(fabsf(at(v, 3)) < 1e30f)) bad("a push that is no number", seed, at(v, 3), 0);
        uint32_t wrong = 0;
        const float in = solve_check(m.p, false, wrong);
        if (wrong || !(in >= 0)) bad("the check", seed, wrong, in);
    }
    /* 4c. piles without evil: nothing goes in any more, nothing pulls, friction inside its cone */
    for (int seed = 0; seed < 1500; seed++) {
        Made m; make(m, 5 + seed % 30, seed % 20, false, 300);
        prepare(m, 1, true);
        solve_large(m.p); finite(m, 300000 + seed, true);
        uint32_t wrong = 0;
        const float in = solve_check(m.p, false, wrong);
        if (in > 5.0f && !m.p.givenUp) bad("still goes in", seed, in, m.p.steps);
        for (size_t i = 0; i < m.contacts.size(); i++) {
            const float f = at(m.pushes[i], 3), g = sqrtf(dotf(m.pushes[i], m.pushes[i]));
            if (f < 0 || g > f * m.contacts[i].friction * 1.001f + 1e-2f) bad("friction", seed, g, f * m.contacts[i].friction);
        }
    }
    /* 4d. which one for which size: a wall of bricks that gravity pulled for one step, solved from nothing and from its own last answer */
    printf("contacts | direct: ms, left | iterative from nothing: ms, sweeps, left | from the last answer: ms, sweeps, left\n");
    for (int size : {1, 2, 3, 5, 8, 12, 18, 40, 90}) {
        Made m;
        const int wide = size < 4 ? 1 : 3, high = (size + wide - 1) / wide;
        std::vector<float> xs;
        for (int z = 0; z < high; z++) for (int x = 0; x < wide; x++) {
            SolveBody b; const float mass = rnd(50, 500), i = 6.0f / (mass * 10000.0f);
            xs.push_back(101.0f * (float)x + (z & 1 ? 45.0f : 0.0f));
            b.center = vec(xs.back(), 0, 50.0f + 100.0f * (float)z); b.turn[0] = vec(i, 0, 0); b.turn[1] = vec(0, i, 0); b.turn[2] = vec(0, 0, i); b.push = 1 / mass; b.mass = mass;
            m.bodies.push_back(b);
        }
        auto touch = [&](int a, int b, float x0, float x1, float z) {
            for (int q = 0; q < 4; q++) {
                SolveContact k;
                k.point[0] = k.point[1] = vec(q & 1 ? x0 : x1, q & 2 ? 50.f : -50.f, z); k.normal = vec(0, 0, 1); k.relative = b < 0 ? vec(0, 0, -16.3f) : vec(0, 0, 0);
                k.separation = 0; k.friction = 0.5f; k.restitution = 0; k.priority = 0; k.flags = 7; k.body[0] = a; k.body[1] = b; k.lessMass = 50;
                m.contacts.push_back(k);
            }
        };
        for (int z = 0; z < high; z++) for (int x = 0; x < wide; x++) {
            const int a = z * wide + x; const float X = xs[(size_t)a];
            if (!z) { touch(a, -1, X - 50, X + 50, 0); continue; }
            for (int o = 0; o < wide; o++) { const int b = (z - 1) * wide + o; const float Y = xs[(size_t)b], x0 = fmaxf(X, Y) - 50, x1 = fminf(X, Y) + 50; if (x1 > x0) touch(a, b, x0, x1, 100.0f * (float)z); }
        }
        auto timed = [&](bool large, float& left) {
            double sum = 0; const int times = 20;
            for (int i = 0; i < times; i++) {
                const std::vector<__m128> had = m.pushes;
                prepare(m, 1, large);
                const auto t0 = std::chrono::steady_clock::now();
                if (large) solve_large(m.p); else solve_pile(m.p);
                sum += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (i + 1 < times) m.pushes = had;
            }
            uint32_t wrong = 0; left = solve_check(m.p, false, wrong);
            return sum / times;
        };
        const uint32_t n = (uint32_t)m.contacts.size();
        float l0 = 0, l1, l2; double t0 = 0;
        if (n <= 200) t0 = timed(false, l0);
        m.pushes.assign(n, _mm_setzero_ps());
        const double t1 = timed(true, l1); const uint32_t s1 = m.p.steps;
        const double t2 = timed(true, l2);
        printf("%8u | %.3f %.3f | %.3f %u %.3f | %.3f %u %.3f\n", n, t0, l0, t1, s1, l1, t2, m.p.steps, l2);
        if (l1 > 1 || l2 > 1) bad("the wall is not held", size, l1, l2);
    }
    balls();
    /* 5. the largest pile the driver hands over to the direct one (76 contacts) */
    Made m; make(m, 13, 24, false, 200);
    double worst = 0, sum = 0;
    for (int i = 0; i < 50; i++) {
        prepare(m, 6); m.p.seed = (uint32_t)i;
        const auto t0 = std::chrono::steady_clock::now();
        solve_pile(m.p);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        sum += ms; if (ms > worst) worst = ms;
    }
    printf("76 contacts: %u steps, %u given up, %.3f ms (worst %.3f) on this machine\n", m.p.steps, m.p.givenUp, sum / 50, worst);
    printf(s_bad ? "FAILED: %d\n" : "ok\n", s_bad);
    return s_bad != 0;
}
