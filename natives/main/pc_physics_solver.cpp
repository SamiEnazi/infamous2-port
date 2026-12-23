/* See pc_physics_solver.h. The numbers (tolerances, limits, the order of things) are the game's: 0x4B9FCC the frame of it,
 * 0xF29FC the choice of the next contact, 0x4DEA74 a contact joining the set, 0xF2C88 friction, 0xF31A8 the result. */
#include <float.h>
#include <string.h>

#include "pc_physics_solver_math.h"

namespace game {
namespace phys {
namespace {

static const float kNone = FLT_MAX;                        /* no limit */
static const float kPicked = -0.01f;                       /* violated enough to be taken */
static const float kFlat = 0.01f, kFlatter = 1.0e-4f;      /* a pivot this small against its row: singular; the same when that lost something its hold */
static const float kStill = 1.0e-4f;
static const int kRounds = 80, kRetries = 5;     /* (the game stopped after 9: a set left half settled) */

/* sum of a[i] * b[i] */
inline float dotN(const float* a, const float* b, uint32_t n)
{
    V s = _mm_setzero_ps();
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(a + i), _mm_loadu_ps(b + i)));
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    float r = _mm_cvtss_f32(_mm_add_ss(s, _mm_shuffle_ps(s, s, 1)));
    for (; i < n; i++) r += a[i] * b[i];
    return r;
}
/* y[i] += k * x[i] */
inline void addN(float* y, const float* x, float k, uint32_t n)
{
    const V q = _mm_set1_ps(k);
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) _mm_storeu_ps(y + i, _mm_add_ps(_mm_loadu_ps(y + i), _mm_mul_ps(q, _mm_loadu_ps(x + i))));
    for (; i < n; i++) y[i] += k * x[i];
}

struct Order {                                             /* node numbers in the order they came */
    uint16_t* at;
    uint32_t n;
    void put(uint32_t v) { at[n++] = (uint16_t)v; }
    uint32_t drop(uint32_t v)                              /* returns where it was */
    {
        uint32_t i = 0;
        while (i < n && at[i] != v) i++;
        if (i < n) { memmove(at + i, at + i + 1, (n - i - 1) * sizeof *at); n--; }
        return i;
    }
};

struct Solver {
    Pile& p;
    uint32_t n, room;                                      /* contacts; nodes there is room for (2 a contact) */
    uint32_t count, stride;                                /* nodes; floats a column */
    /* a node: a contact's normal (node i = contact i), then a sliding direction */
    int32_t* priority; float *lo, *hi, *f, *b, *db;
    uint32_t* contact; uint8_t *built, *sliding;
    V* dir;
    SolveResult* gives;                                    /* 2 a node: what a unit of it does to its two bodies */
    float* columns;                                        /* [node][other]: what a unit of node does along other */
    V* moves;                                              /* [node][contact]: what a unit of node does between the contact's points */
    float *L, *D, *x, *y;                                  /* the set's factors, row by row; its forces */
    Order active, lower, upper, waiting, gone;
    uint32_t factored;                                     /* leading rows of L, D that are right */
    int retries;
    uint32_t random;
    float flat;                                            /* kFlat, or kFlatter */
    bool loose;                                            /* the set went round in circles: relax() has the forces, there are no factors */

    explicit Solver(Pile& pile) : p(pile)
    {
        n = p.contactCount; room = 2 * n; stride = (room + 3) & ~3u;
        uint8_t* at = (uint8_t*)p.room;
        auto take = [&](size_t bytes) { uint8_t* r = at; at += (bytes + 15) & ~(size_t)15; return (void*)r; };
        dir = (V*)take(room * sizeof(V)); gives = (SolveResult*)take(2 * room * sizeof(SolveResult));
        columns = (float*)take((size_t)room * stride * 4); moves = (V*)take((size_t)room * n * sizeof(V));
        L = (float*)take((size_t)room * stride * 4);
        D = (float*)take(stride * 4); x = (float*)take(stride * 4); y = (float*)take(stride * 4);
        lo = (float*)take(stride * 4); hi = (float*)take(stride * 4); f = (float*)take(stride * 4); b = (float*)take(stride * 4); db = (float*)take(stride * 4);
        priority = (int32_t*)take(room * 4); contact = (uint32_t*)take(room * 4);
        built = (uint8_t*)take(room); sliding = (uint8_t*)take(room);
        Order* const lists[5] = {&active, &lower, &upper, &waiting, &gone};
        for (Order* o : lists) { o->at = (uint16_t*)take(room * 2); o->n = 0; }
        count = 0; factored = 0; retries = kRetries; loose = false; flat = kFlat;
        random = p.seed | 1u;
        for (uint32_t i = 0; i < n; i++) node(i, p.contacts[i].normal, 0.0f, kNone, rankOf(p.contacts[i]), false);
    }
    void node(uint32_t k, V direction, float low, float high, int32_t prio, bool slides)
    {
        const uint32_t i = count++;
        dir[i] = direction; lo[i] = low; hi[i] = high; f[i] = 0.0f; b[i] = 0.0f; db[i] = 0.0f;
        priority[i] = prio; contact[i] = k; built[i] = 0; sliding[i] = slides;
        for (uint32_t j = 0; j < i; j++) if (built[j]) columns[(size_t)j * stride + i] = dotf(direction, moves[(size_t)j * n + k]);
        waiting.put(i);
    }
    uint32_t roll() { random ^= random << 13; random ^= random >> 17; random ^= random << 5; return random; }
    void again()                                           /* 0x4DE960: the same nodes, nothing pushed yet */
    {
        active.n = lower.n = upper.n = waiting.n = gone.n = 0;
        factored = 0; retries = kRetries; loose = false;
        for (uint32_t i = 0; i < count; i++) { f[i] = b[i] = 0.0f; waiting.put(i); }
    }

    /* 0xF2618: what a unit along this node does to its bodies, and through them to every contact */
    void build(uint32_t i)
    {
        const SolveContact& k = p.contacts[contact[i]];
        SolveResult* const g = gives + 2 * (size_t)i;
        for (int s = 0; s < 2; s++) {
            g[s].linear = g[s].angular = _mm_setzero_ps();
            if (k.body[s] < 0) continue;
            const SolveBody& o = p.bodies[k.body[s]];
            const V d = s ? _mm_sub_ps(_mm_setzero_ps(), dir[i]) : dir[i];
            g[s].linear = _mm_mul_ps(d, splat4(o.push));
            g[s].angular = times3(o.turn, crossed(_mm_sub_ps(k.point[s], o.center), d));
        }
        V* const m = moves + (size_t)i * n;
        for (uint32_t j = 0; j < n; j++) {
            const SolveContact& c = p.contacts[j];
            V side[2];
            for (int s = 0; s < 2; s++) {
                const int32_t o = c.body[s];
                const int from = o < 0 ? -1 : o == k.body[0] ? 0 : o == k.body[1] ? 1 : -1;
                side[s] = from < 0 ? _mm_setzero_ps() : _mm_add_ps(g[from].linear, crossed(g[from].angular, _mm_sub_ps(c.point[s], p.bodies[o].center)));
            }
            m[j] = _mm_sub_ps(side[0], side[1]);
        }
        float* const col = columns + (size_t)i * stride;
        for (uint32_t j = 0; j < count; j++) col[j] = dotf(dir[j], m[contact[j]]);
        built[i] = 1;
    }

    /* the factors of the set's matrix up to its last node; false: it is singular */
    bool factor()
    {
        for (uint32_t k = factored; k < active.n; k++) {
            const float* const col = columns + (size_t)active.at[k] * stride;
            float* const row = L + (size_t)k * stride;
            float most = 0.0f, own = col[active.at[k]];
            for (uint32_t j = 0; j < k; j++) {             /* y = L D l first, then l */
                const float a = col[active.at[j]];
                const float m = absf(a);
                if (m > most) most = m;
                y[j] = a - dotN(L + (size_t)j * stride, y, j);
            }
            if (absf(own) > most) most = absf(own);
            for (uint32_t j = 0; j < k; j++) row[j] = y[j] * D[j];          /* (D holds the inverses) */
            own -= dotN(row, y, k);
            if (!(own > flat * most) || !good(own)) { factored = k; return false; }
            D[k] = 1.0f / own;
        }
        factored = active.n;
        return true;
    }
    void forces()                                          /* A x = -b on the set */
    {
        const uint32_t k = active.n;
        for (uint32_t i = 0; i < k; i++) x[i] = -b[active.at[i]] - dotN(L + (size_t)i * stride, x, i);
        for (uint32_t i = 0; i < k; i++) x[i] *= D[i];
        for (uint32_t i = k; i-- > 1;) addN(x, L + (size_t)i * stride, -x[i], i);
    }

    /* 0x4DEA74: a waiting node joins; true: it could not */
    bool join(uint32_t nu)
    {
        waiting.drop(nu);
        active.put(nu);
        bool refused = false, disturbed = false;       /* disturbed: a force was taken out, the rest of the set moves again */
        for (int round = 0; round <= kRounds;) {
            if (!factor()) {                               /* the least important of the set goes back to wait */
                retries--;
                uint32_t out = nu, ties = 0;
                int32_t worst = INT32_MIN;
                for (uint32_t a = 0; a < active.n; a++) {
                    const uint32_t i = active.at[a];
                    const int32_t q = priority[i] + (i == nu ? (retries >= 0 ? -1 : 1) : 0);
                    if (q > worst) { worst = q; out = i; ties = 1; }
                    else if (q == worst && roll() % ++ties == 0) out = i;
                }
                addN(b, columns + (size_t)out * stride, -f[out], count);
                f[out] = 0.0f;
                const uint32_t was = active.drop(out);
                if (was < factored) factored = was;
                waiting.put(out);
                if (out == nu) refused = true;
                round = 1; disturbed = true;
                if (!active.n) return refused;
                continue;
            }
            p.steps++;
            forces();
            memset(db, 0, count * sizeof *db);
            for (uint32_t a = 0; a < active.n; a++) addN(db, columns + (size_t)active.at[a] * stride, x[a], count);
            float t = 1.0f;
            int event = 0;
            uint32_t who = 0;
            auto at = [&](float when, int what, uint32_t i) { if (t > when) { t = when; event = what; who = i; } };
            for (uint32_t a = 0; a < active.n; a++) {
                const uint32_t i = active.at[a];
                if (x[a] > kStill) { if (hi[i] != kNone) at((hi[i] - f[i]) / x[a], 4, i); }
                else if (x[a] < -kStill && lo[i] != -kNone) at((lo[i] - f[i]) / x[a], 2, i);
            }
            for (uint32_t a = 0; a < lower.n; a++) if (db[lower.at[a]] <= -kStill) at(-b[lower.at[a]] / db[lower.at[a]], 1, lower.at[a]);
            for (uint32_t a = 0; a < upper.n; a++) if (db[upper.at[a]] >= kStill) at(-b[upper.at[a]] / db[upper.at[a]], 3, upper.at[a]);
            if (!(t > 0.0f)) t = 0.0f;
            addN(b, db, t, count);
            for (uint32_t a = 0; a < active.n; a++) f[active.at[a]] += t * x[a];
            if (!event) return refused;
            if (event == 1 || event == 3) { (event == 1 ? lower : upper).drop(who); active.put(who); }
            else {
                const uint32_t was = active.drop(who);
                if (was < factored) factored = was;
                (event == 2 ? lower : upper).put(who);
                if ((who == nu && !disturbed) || !active.n) return refused;     /* (the game left a disturbed set as it was here) */
            }
            round++;
        }
        return refused;
    }
    /* Contacts that depend on each other can throw one another out of the set for ever (the game had no way out of it but
     * running out of room). Then every node is brought to its own answer in turn, over and over, the most important last:
     * slower to be exact, but no set can be singular for it. */
    void relax(uint32_t flags)
    {
        loose = true;
        active.n = lower.n = upper.n = waiting.n = gone.n = 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!(p.contacts[contact[i]].flags & flags)) { waiting.put(i); continue; }
            if (!built[i]) build(i);
            uint32_t a = active.n++;
            for (; a && priority[active.at[a - 1]] < priority[i]; a--) active.at[a] = active.at[a - 1];
            active.at[a] = (uint16_t)i;
        }
        const uint32_t sweeps = active.n ? 60000u / active.n + 1u : 0u;        /* (at most what a large pile gets, pc_physics_pile.cpp) */
        for (uint32_t sweep = 0; sweep < sweeps; sweep++) {
            float most = 0.0f;
            for (uint32_t a = 0; a < active.n; a++) {
                const uint32_t i = active.at[a];
                const float* const col = columns + (size_t)i * stride;
                if (!(col[i] > 1.0e-30f)) continue;
                const float by = maxf(lo[i], minf(hi[i], f[i] - b[i] / col[i])) - f[i];
                if (by == 0.0f || !good(by)) continue;
                f[i] += by;
                addN(b, col, by, count);
                most = maxf(most, absf(by * col[i]));
            }
            p.steps++;
            if (!(most > -kPicked)) break;
        }
        uint32_t kept = 0;
        for (uint32_t a = 0; a < active.n; a++) {
            const uint32_t i = active.at[a];
            if (b[i] < -1.0f && f[i] < hi[i] && !sliding[i]) p.givenUp++;
            if (f[i] == 0.0f) waiting.put(i);
            else if (f[i] >= hi[i]) upper.put(i);
            else active.at[kept++] = (uint16_t)i;
        }
        active.n = kept;
    }
    bool stuck(uint32_t i) const { const SolveContact& c = p.contacts[i]; return (c.flags & kSolveDeep) && c.priority <= 3 && b[i] < -5.0f; }
    /* 0xF29FC: until no waiting contact of these kinds is violated */
    void settle(uint32_t flags)
    {
        if (loose) { relax(flags); return; }
        for (uint32_t guard = 4 * count + 32; true; guard--) {
            if (!guard) { relax(flags); return; }          /* (a set that finds its end needs 3 joins a contact at most, most of them 1) */
            uint32_t best = ~0u;
            int32_t bestPriority = INT32_MAX;
            float bestValue = 0.0f;
            for (uint32_t a = 0; a < waiting.n; a++) {
                const uint32_t i = waiting.at[a];
                if (!(p.contacts[contact[i]].flags & flags)) continue;
                const float v = sliding[i] ? -absf(b[i]) : b[i];
                if (priority[i] < bestPriority ? v < kPicked : priority[i] == bestPriority && v < bestValue) { best = i; bestPriority = priority[i]; bestValue = v; }
            }
            if (best == ~0u) return;
            if (!built[best]) build(best);
            const int before = retries;
            if (join(best)) { waiting.drop(best); gone.put(best); p.givenUp++; }
            if (retries != before)                         /* a force was taken out: one at its limit may be on the wrong side of it now */
                for (int l = 0; l < 2; l++)
                    for (Order& o = l ? upper : lower; true;) {
                        uint32_t a = 0;
                        while (a < o.n && (l ? b[o.at[a]] <= -kPicked : b[o.at[a]] >= kPicked)) a++;
                        if (a == o.n) break;
                        const uint32_t i = o.at[a];
                        o.drop(i); waiting.put(i);
                    }
        }
    }
    /* 0xF2C88: every contact that pushes slides along its surface as little as its friction allows */
    void friction(uint32_t flags)
    {
        settle(flags);
        const Order* const pushing[2] = {&active, &upper};
        uint32_t from[2] = {active.n, upper.n}, made = 0;
        for (int l = 0; l < 2; l++) for (uint32_t a = 0; a < from[l]; a++) if (f[pushing[l]->at[a]] > 0.0f && p.contacts[contact[pushing[l]->at[a]]].friction > 0.0f) made++;
        if (!made) return;
        for (int l = 0; l < 2; l++)
            for (uint32_t a = 0; a < from[l] && count < room; a++) {
                const uint32_t i = pushing[l]->at[a], k = contact[i];
                const SolveContact& c = p.contacts[k];
                if (!(f[i] > 0.0f) || !(c.friction > 0.0f)) continue;
                V v = c.relative;
                for (uint32_t q = 0; q < from[0]; q++) v = _mm_add_ps(v, _mm_mul_ps(splat4(f[active.at[q]]), moves[(size_t)active.at[q] * n + k]));
                v = _mm_sub_ps(v, _mm_mul_ps(c.normal, dot(v, c.normal)));
                const float square = dotf(v, v);
                V along;
                float speed = 0.0f;
                if (square > 1.0e-12f && good(square)) { speed = rootf(square); along = _mm_mul_ps(v, splat4(1.0f / speed)); }
                else along = anyAlong(c.normal);
                const float most = minf(absf(f[i]) * c.friction, 1.0e30f);
                node(k, along, -most, most, rankOf(c), true);
                b[count - 1] = speed;
            }
        settle(flags);
    }
    /* 0xF31A8 */
    void result(SolveResult* out, float mostLinear, float mostAngular)
    {
        for (uint32_t o = 0; o < p.bodyCount; o++) out[o].linear = out[o].angular = _mm_setzero_ps();
        for (uint32_t i = 0; i < count; i++) {
            if (f[i] == 0.0f || !built[i] || !good(f[i])) continue;
            const SolveContact& k = p.contacts[contact[i]];
            const V q = splat4(f[i]);
            for (int s = 0; s < 2; s++) {
                if (k.body[s] < 0) continue;
                SolveResult& r = out[k.body[s]];
                r.linear = _mm_add_ps(r.linear, _mm_mul_ps(q, gives[2 * (size_t)i + s].linear));
                r.angular = _mm_add_ps(r.angular, _mm_mul_ps(q, gives[2 * (size_t)i + s].angular));
            }
        }
        for (uint32_t o = 0; o < p.bodyCount; o++) bound(out[o], mostLinear, mostAngular);
    }
};

}   /* namespace */

uint32_t solve_room(uint32_t contacts)
{
    const uint32_t room = 2 * contacts, stride = (room + 3) & ~3u;
    const uint32_t bytes = room * 16 + 2 * room * (uint32_t)sizeof(SolveResult) + 2 * room * stride * 4 + room * contacts * 16 + 8 * stride * 4 + 2 * room * 4 +
                           2 * room + 5 * room * 2 + 24 * 16;
    return (bytes + 15) & ~15u;                            /* (the next pile's begins there) */
}

void solve_pile(Pile& p)
{
    p.stuck = false; p.steps = p.givenUp = 0;
    if (!p.contactCount) return;
    Solver s(p);
    const uint32_t n = p.contactCount;
    int32_t first = p.contacts[0].priority;
    bool ranked = false;                                   /* contacts of several priorities: only the first may push without limit */
    for (uint32_t i = 1; i < n; i++) { ranked |= p.contacts[i].priority != p.contacts[0].priority; if (p.contacts[i].priority < first) first = p.contacts[i].priority; }

    if (p.flags & kSolveDeep) {
        float deepest = 0.0f;
        for (uint32_t i = 0; i < n; i++) {
            const float d = p.contacts[i].separation;
            s.b[i] = d + 1.0f;
            if (absf(d) > deepest) deepest = absf(d);
        }
        if (ranked)
            for (uint32_t i = 0; i < n; i++) if (p.contacts[i].priority != first) s.hi[i] = minf(5.0f * p.contacts[i].lessMass * deepest, 1.0e30f);
        s.settle(kSolveDeep);
        bool walled = false;                               /* it is a body of a lower rank that is in the way */
        for (uint32_t i = 0; i < n; i++) {
            if (p.left) p.left[i] = s.b[i];
            if (!s.stuck(i)) continue;
            p.stuck = true;
            walled |= yields(p.contacts[i]);
        }
        /* Something light between the floor and what weighs 100 times as much is a contradiction only to the test for one: the game let go of
         * the floor there, too. Looked at more closely there are forces that hold it */
        if (p.stuck && !walled && p.reach > 0.0f) {
            s.again();
            s.flat = kFlatter;                             /* (for the speeds, too) */
            for (uint32_t i = 0; i < n; i++) s.b[i] = p.contacts[i].separation + 1.0f;
            s.settle(kSolveDeep);
            p.stuck = false;
            for (uint32_t i = 0; i < n; i++) p.stuck |= s.stuck(i);
            if (!p.stuck && p.left) for (uint32_t i = 0; i < n; i++) p.left[i] = s.b[i];
        }
        if (p.stuck) return;
        s.result(p.places, minf(2.0f * deepest, kFar), 0.5f);
        withinReach(p, p.places);
        if (p.flags == kSolveDeep) return;
        s.again();
    }
    float fastest = 0.0f;
    for (uint32_t i = 0; i < n; i++) {
        const SolveContact& c = p.contacts[i];
        float v = dotf(c.relative, c.normal);
        const float square = dotf(c.relative, c.relative);
        if (square > fastest) fastest = square;
        if (!(p.flags & kSolveRest) && v < -150.0f)        /* it bounces */
            v += v * ((float)(s.roll() >> 1) * 4.656613e-11f + 0.9f) * c.restitution;
        s.b[i] = v;
    }
    fastest = rootf(fastest);
    if (ranked)
        for (uint32_t i = 0; i < n; i++) if (p.contacts[i].priority != first) s.hi[i] = minf(p.contacts[i].lessMass * fastest * 5.0f, 1.0e30f);
    s.friction(p.flags & ~(uint32_t)kSolveDeep);
    s.result(p.speeds, minf(2.0f * fastest, kFast), 50.0f);
}

}   /* namespace phys */
}   /* namespace game */
