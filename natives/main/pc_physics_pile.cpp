/* The large piles (pc_physics_solver.h: solve_large): projected Gauss-Seidel over the contacts, the way PC physics engines
 * do it. A contact's impulse is corrected again and again until its points do not move into each other; the impulse never
 * pulls, and friction stays inside its cone. Cost: contacts x sweeps, both bounded; memory: contacts + bodies.
 *
 * What makes it settle in few sweeps:
 *   - the start: the impulses of the last time (Pile::pushes, kept by the driver), so a pile at rest is right at once;
 *   - the order: contacts by how many bodies they are away from something that does not move. Sweeps go to it and back, and the
 *     last one ends there, with the most important contacts (the lowest priority) of all at the very end: if something is
 *     left over, it is left between two loose bodies and not between a body and the floor;
 *   - the end: when the sweeps ran out before it was still, one pass from the ground up in which the lower body of a
 *     contact stays where it is. That one cannot leave anything sinking into what it lies on.
 *
 * Every input is looked at when a contact's rows are made; a contact that is no use (no weight, no direction, a NaN) is left out. */
#include <string.h>

#include "pc_physics_solver_math.h"

namespace game {
namespace phys {
namespace {

static const uint32_t kSweeps = 48;                        /* for speeds; for places up to four times as many, if a contact is too deep */
static const float kStillSpeed = 0.02f, kStillPlace = 0.01f;   /* cm/s and cm: a sweep that corrects less is the last one */
static const uint32_t kFarAway = 0xFFFF;
static const uint32_t kWork = 48 * 1024;                   /* contacts x sweeps of one solve at most (but 12 sweeps for any) */

struct alignas(16) Moving { V linear, angular; };          /* what a body gained so far */
struct alignas(16) Row {                                   /* one direction of a contact */
    V along, arm[2];                                       /* the direction; what turning does along it */
    V turn[2];                                             /* what a unit of impulse turns */
    float push[2];                                         /* and moves */
    float share;                                           /* the impulse that changes the speed by one; 0: this row is no use */
    float before;                                          /* the speed (or gap) before the solve */
};
struct alignas(16) Block {                                 /* a contact: its normal, and two directions along the surface */
    Row row[3];
    float f[3], most;                                      /* the impulses; the most the normal one may be */
    float friction;
    uint32_t body[2];                                      /* the last of the array: the world */
    bool slides;
};

inline float sum3(V v)
{
    const V y = _mm_shuffle_ps(v, v, 0x55), z = _mm_movehl_ps(v, v);
    return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(v, y), z));
}
inline float speedAlong(const Row& r, const Moving& a, const Moving& b)
{
    return sum3(_mm_add_ps(_mm_mul_ps(r.along, _mm_sub_ps(a.linear, b.linear)), _mm_add_ps(_mm_mul_ps(r.arm[0], a.angular), _mm_mul_ps(r.arm[1], b.angular))));
}
inline void pushAlong(const Row& r, Moving& a, Moving& b, float f)
{
    const V q = _mm_set1_ps(f);
    a.linear = _mm_add_ps(a.linear, _mm_mul_ps(r.along, _mm_set1_ps(f * r.push[0])));
    a.angular = _mm_add_ps(a.angular, _mm_mul_ps(r.turn[0], q));
    b.linear = _mm_sub_ps(b.linear, _mm_mul_ps(r.along, _mm_set1_ps(f * r.push[1])));
    b.angular = _mm_add_ps(b.angular, _mm_mul_ps(r.turn[1], q));
}

inline V xyz(V v) { return _mm_insert_ps(v, v, 0x08); }
inline bool below(V v, float most) { return (_mm_movemask_ps(_mm_cmplt_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), v), _mm_set1_ps(most))) & 7) == 7; }

struct Large {
    Pile& p;
    uint32_t n, m;                                         /* contacts, bodies */
    Block* blocks;
    Moving* moving;                                        /* m + 1: the last one is the world */
    uint32_t *order, *depth, *next, *first, *fill;
    uint32_t *used, usedCount;                             /* order, only what this solve is about */
    uint32_t most;                                         /* sweeps */
    float sweepMost;                                       /* the largest correction of the last sweep */

    explicit Large(Pile& pile) : p(pile), n(pile.contactCount), m(pile.bodyCount)
    {
        uint8_t* at = (uint8_t*)p.room;
        auto take = [&](size_t bytes) { uint8_t* r = at; at += (bytes + 15) & ~(size_t)15; return (void*)r; };
        blocks = (Block*)take(n * sizeof(Block)); moving = (Moving*)take((m + 1) * sizeof(Moving));
        order = (uint32_t*)take(n * 4); depth = (uint32_t*)take((m + 1) * 4);
        next = (uint32_t*)take(2 * n * 4); first = (uint32_t*)take((m + 2) * 4); fill = (uint32_t*)take((m + 1) * 4);
        used = (uint32_t*)take(n * 4); usedCount = 0;
        most = n * kSweeps <= kWork ? kSweeps : kWork / n < 12 ? 12 : kWork / n;
        for (uint32_t i = 0; i < n; i++) make(i);
        sort();
        sweepMost = 0.0f;
    }
    void row(Row& r, const SolveContact& c, V along)
    {
        r.along = xyz(along);
        r.before = 0.0f; r.share = 0.0f;
        float each = 0.0f;
        bool fine = below(r.along, 1.1f);
        for (int s = 0; s < 2; s++) {
            r.push[s] = 0.0f; r.arm[s] = r.turn[s] = _mm_setzero_ps();
            if (c.body[s] < 0 || (uint32_t)c.body[s] >= m) continue;
            const SolveBody& o = p.bodies[c.body[s]];
            const V a = xyz(crossed(_mm_sub_ps(c.point[s], o.center), s ? _mm_sub_ps(_mm_setzero_ps(), r.along) : r.along)), t = xyz(times3(o.turn, a));
            const float turned = dotf(a, t);
            fine &= below(a, 1.0e9f) && below(t, 1.0e9f) && turned >= 0.0f && turned < 1.0e12f && o.push >= 0.0f && o.push < 1.0e12f;
            r.arm[s] = a; r.turn[s] = t; r.push[s] = o.push;
            each += turned + o.push * dotf(r.along, r.along);
        }
        if (fine && each > 1.0e-12f && each < 1.0e12f) r.share = 1.0f / each;
        else { r.push[0] = r.push[1] = 0.0f; r.along = r.arm[0] = r.arm[1] = r.turn[0] = r.turn[1] = _mm_setzero_ps(); }   /* (nothing of it is ever read as a number) */
    }
    void make(uint32_t i)
    {
        const SolveContact& c = p.contacts[i];
        Block& b = blocks[i];
        for (int s = 0; s < 2; s++) b.body[s] = c.body[s] < 0 || (uint32_t)c.body[s] >= m ? m : (uint32_t)c.body[s];
        row(b.row[0], c, c.normal);
        b.f[0] = b.f[1] = b.f[2] = 0.0f; b.most = 1.0e30f; b.slides = false;
        b.friction = c.friction > 0.0f && c.friction < 1.0e6f ? c.friction : 0.0f;
    }
    /* s: along the normal's surface, in the direction it slides and across it */
    void slides(uint32_t i)
    {
        const SolveContact& c = p.contacts[i];
        Block& b = blocks[i];
        b.slides = false;
        if (!(b.friction > 0.0f) || !(b.row[0].share > 0.0f)) return;
        V v = _mm_sub_ps(c.relative, _mm_mul_ps(c.normal, dot(c.relative, c.normal)));
        const float square = dotf(v, v);
        v = square > 1.0e-6f && good(square) ? _mm_mul_ps(v, splat4(1.0f / rootf(square))) : anyAlong(c.normal);
        row(b.row[1], c, v);
        row(b.row[2], c, crossed(c.normal, v));
        b.row[1].before = dotf(c.relative, b.row[1].along); b.row[2].before = dotf(c.relative, b.row[2].along);
        b.slides = b.row[1].share > 0.0f && b.row[2].share > 0.0f && good(b.row[1].before) && good(b.row[2].before);
    }
    /* depth of a body: how many contacts it is away from what does not move; the order: see above */
    void sort()
    {
        memset(first, 0, (m + 2) * 4);
        for (uint32_t i = 0; i < n; i++) for (int s = 0; s < 2; s++) if (blocks[i].body[s] < m) first[blocks[i].body[s] + 1]++;
        for (uint32_t b = 0; b < m; b++) first[b + 1] += first[b];
        memcpy(fill, first, m * 4);
        for (uint32_t i = 0; i < n; i++) for (int s = 0; s < 2; s++) if (blocks[i].body[s] < m) next[fill[blocks[i].body[s]]++] = i;
        for (uint32_t b = 0; b < m; b++) depth[b] = kFarAway;
        depth[m] = 0;
        uint32_t head = 0, tail = 0;                       /* (fill is the queue now) */
        for (uint32_t i = 0; i < n; i++) {
            if (!(blocks[i].row[0].share > 0.0f)) continue;
            const uint32_t a = blocks[i].body[0], b = blocks[i].body[1], loose = a == m ? b : b == m ? a : m;
            if (loose != m && depth[loose] == kFarAway) { depth[loose] = 1; fill[tail++] = loose; }
        }
        while (head < tail) {
            const uint32_t b = fill[head++];
            for (uint32_t k = first[b]; k < first[b + 1]; k++)
                for (int s = 0; s < 2; s++) {
                    const uint32_t o = blocks[next[k]].body[s];
                    if (o < m && depth[o] == kFarAway) { depth[o] = depth[b] + 1; fill[tail++] = o; }
                }
        }
        /* least important first, then farthest first (a merge sort, in `next` and back: equal ones keep their order) */
        for (uint32_t i = 0; i < n; i++) order[i] = i;
        auto before = [&](uint32_t x, uint32_t y) {
            const int32_t px = p.contacts[x].priority, py = p.contacts[y].priority;
            const uint32_t lx = level(x), ly = level(y);
            return px != py ? px > py : lx != ly ? lx > ly : rankOf(p.contacts[x]) > rankOf(p.contacts[y]);
        };
        uint32_t *from = order, *to = next;
        for (uint32_t w = 1; w < n; w *= 2) {
            for (uint32_t lo = 0; lo < n; lo += 2 * w) {
                const uint32_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
                uint32_t a = lo, b = mid;
                for (uint32_t k = lo; k < hi; k++) to[k] = b >= hi || (a < mid && !before(from[b], from[a])) ? from[a++] : from[b++];
            }
            uint32_t* const t = from; from = to; to = t;
        }
        if (from != order) memcpy(order, from, n * 4);
    }
    uint32_t level(uint32_t i) const { const uint32_t a = depth[blocks[i].body[0]], b = depth[blocks[i].body[1]]; return a < b ? a : b; }

    inline void one(Block& b)
    {
        Row& r = b.row[0];
        if (!(r.share > 0.0f)) return;
        Moving &x = moving[b.body[0]], &y = moving[b.body[1]];
        const float v = r.before + speedAlong(r, x, y);
        if (!good(v)) return;
        float f = b.f[0] - v * r.share;
        f = f > 0.0f ? (f < b.most ? f : b.most) : 0.0f;
        const float d = f - b.f[0], by = absf(d) / r.share;
        b.f[0] = f;
        if (by > sweepMost) sweepMost = by;
        if (d != 0.0f) pushAlong(r, x, y, d);
        if (!b.slides) return;
        const float s = b.row[1].before + speedAlong(b.row[1], x, y), t = b.row[2].before + speedAlong(b.row[2], x, y);
        if (!good(s) || !good(t)) return;
        float g = b.f[1] - s * b.row[1].share, h = b.f[2] - t * b.row[2].share;
        const float most = f * b.friction, square = g * g + h * h;
        if (square > most * most) { const float q = square < 1.0e30f ? most / rootf(square) : 0.0f; g *= q; h *= q; }
        const float dg = g - b.f[1], dh = h - b.f[2];
        b.f[1] = g; b.f[2] = h;
        const float bg = absf(dg) / b.row[1].share, bh = absf(dh) / b.row[2].share;
        if (bg > sweepMost) sweepMost = bg;
        if (bh > sweepMost) sweepMost = bh;
        if (dg != 0.0f) pushAlong(b.row[1], x, y, dg);
        if (dh != 0.0f) pushAlong(b.row[2], x, y, dh);
    }
    void sweep(bool toTheGround)
    {
        if (toTheGround) for (uint32_t k = 0; k < usedCount; k++) { if (k + 4 < usedCount) _mm_prefetch((const char*)&blocks[used[k + 4]], _MM_HINT_T0); one(blocks[used[k]]); }
        else for (uint32_t k = usedCount; k--;) { if (k >= 4) _mm_prefetch((const char*)&blocks[used[k - 4]], _MM_HINT_T0); one(blocks[used[k]]); }
        p.steps++;
    }
    /* there and back until a round corrects less than `still`; false: `most` sweeps were not enough */
    bool sweeps(float still)
    {
        for (uint32_t k = 0; k < most; k += 2) {
            sweepMost = 0.0f;
            sweep(false); sweep(true);
            if (sweepMost < still) return true;
        }
        return false;
    }
    /* the contacts this solve is about, nothing pushed yet */
    void begin(uint32_t flags)
    {
        memset((void*)moving, 0, (m + 1) * sizeof(Moving));
        usedCount = 0;
        for (uint32_t k = 0; k < n; k++) {
            Block& b = blocks[order[k]];
            b.f[0] = b.f[1] = b.f[2] = 0.0f;
            if ((p.contacts[order[k]].flags & flags) && b.row[0].share > 0.0f && good(b.row[0].before)) used[usedCount++] = order[k];
        }
    }
    void limits(float reach)                               /* contacts of several priorities: only the first may push without limit */
    {
        int32_t least = INT32_MAX;
        for (uint32_t i = 0; i < n; i++) if (p.contacts[i].priority < least) least = p.contacts[i].priority;
        for (uint32_t i = 0; i < n; i++) {
            const float most = p.contacts[i].lessMass * reach;
            blocks[i].most = p.contacts[i].priority != least && most >= 0.0f && most < 1.0e30f ? most : 1.0e30f;
        }
    }
    void start()                                           /* from what each contact pushed with the last time */
    {
        for (uint32_t k = 0; k < usedCount; k++) {
            Block& b = blocks[used[k]];
            const V had = p.pushes[used[k]];
            float f = _mm_cvtss_f32(_mm_shuffle_ps(had, had, 0xFF));
            if (!(f > 0.0f) || !(f < 1.0e15f) || !below(had, 1.0e15f)) continue;
            if (f > b.most) f = b.most;
            Moving &x = moving[b.body[0]], &y = moving[b.body[1]];
            b.f[0] = f; pushAlong(b.row[0], x, y, f);
            if (!b.slides) continue;
            float g = dotf(had, b.row[1].along), h = dotf(had, b.row[2].along);
            const float most = f * b.friction, square = g * g + h * h;
            if (square > most * most) { const float q = square < 1.0e30f ? most / rootf(square) : 0.0f; g *= q; h *= q; }
            b.f[1] = g; b.f[2] = h;
            pushAlong(b.row[1], x, y, g); pushAlong(b.row[2], x, y, h);
        }
    }
    float leftOf(uint32_t i) const { const Block& b = blocks[i]; return b.row[0].before + speedAlong(b.row[0], moving[b.body[0]], moving[b.body[1]]); }
    /* from the ground up, the body nearer to it stays as it is: what is left of the others going into it goes. They are not
     * turned: with turning, what is left over grows from level to level */
    void upwards(float still)
    {
        for (uint32_t end = usedCount; end;) {
            const uint32_t at = level(used[end - 1]);
            const int32_t rank = p.contacts[used[end - 1]].priority;
            uint32_t from = end - 1;
            while (from && level(used[from - 1]) == at && p.contacts[used[from - 1]].priority == rank) from--;
            for (int round = 0; round < 8; round++) {
                float most = 0.0f;
                for (uint32_t k = end; k-- > from;) {
                    Block& b = blocks[used[k]];
                    const Row& r = b.row[0];
                    Moving &x = moving[b.body[0]], &y = moving[b.body[1]];
                    const float v = r.before + speedAlong(r, x, y);
                    if (!(v < 0.0f) || !good(v)) continue;
                    const uint32_t dx = depth[b.body[0]], dy = depth[b.body[1]];
                    const bool moveX = dx >= dy, moveY = dy >= dx;
                    const float px = moveX ? r.push[0] : 0.0f, py = moveY ? r.push[1] : 0.0f, each = px + py;
                    if (!(each > 0.0f)) continue;
                    x.linear = _mm_add_ps(x.linear, _mm_mul_ps(r.along, splat4(-v * (px / each))));
                    y.linear = _mm_sub_ps(y.linear, _mm_mul_ps(r.along, splat4(-v * (py / each))));
                    if (-v > most) most = -v;
                }
                if (most < still) break;
            }
            end = from;
        }
        p.steps += 2;
    }
    void result(SolveResult* out, float mostLinear, float mostAngular)
    {
        for (uint32_t b = 0; b < m; b++) { out[b].linear = moving[b].linear; out[b].angular = moving[b].angular; bound(out[b], mostLinear, mostAngular); }
    }
};

}   /* namespace */

uint32_t solve_large_room(uint32_t contacts, uint32_t bodies)
{
    return (contacts * ((uint32_t)sizeof(Block) + 16) + (bodies + 2) * ((uint32_t)sizeof(Moving) + 12) + 16 * 16 + 15) & ~15u;
}

void solve_large(Pile& p)
{
    p.stuck = false; p.steps = p.givenUp = 0;
    if (!p.contactCount) return;
    Large s(p);
    const uint32_t n = p.contactCount;

    if (p.flags & kSolveDeep) {
        float deepest = 0.0f;
        for (uint32_t i = 0; i < n; i++) {
            const float d = p.contacts[i].separation;
            s.blocks[i].row[0].before = d + 1.0f;
            if (absf(d) > deepest) deepest = absf(d);
        }
        deepest = minf(deepest, kFar);
        s.limits(5.0f * deepest);
        s.begin(kSolveDeep);
        bool still = s.sweeps(kStillPlace);
        /* too deep after that: is it held there, or only not done? What is held does not get better */
        auto worst = [&]() {
            float w = 0.0f;
            for (uint32_t k = 0; k < s.usedCount; k++) if (p.contacts[s.used[k]].priority <= 3) w = minf(w, s.leftOf(s.used[k]));
            return w;
        };
        float held = worst();
        bool isHeld = still && held < -5.0f;               /* (all settled: what pushes there may not push harder) */
        while (!still && held < -5.0f && p.steps < 4 * s.most) {
            still = s.sweeps(kStillPlace);
            const float now = worst();
            if (now < -5.0f && (still || now < 0.98f * held)) { isHeld = true; break; }
            held = now;
        }
        for (uint32_t i = 0; i < n; i++) {
            const float left = s.leftOf(i);
            if (p.left) p.left[i] = good(left) && s.blocks[i].row[0].share > 0.0f ? left : 0.0f;
        }
        p.stuck = isHeld && !p.accept;                     /* (the game makes a hit of it: never because the sweeps ran out) */
        if (p.stuck) return;
        if (!still || isHeld) { p.givenUp++; s.upwards(kStillPlace); }
        s.result(p.places, minf(2.0f * deepest, kFar), 0.5f);
        withinReach(p, p.places);
        if (p.flags == kSolveDeep) return;
    }
    float fastest = 0.0f;
    uint32_t random = p.seed | 1u;
    for (uint32_t i = 0; i < n; i++) {
        const SolveContact& c = p.contacts[i];
        float v = dotf(c.relative, c.normal);
        const float square = dotf(c.relative, c.relative);
        if (square > fastest) fastest = square;
        if (!(p.flags & kSolveRest) && v < -150.0f) {      /* it bounces, as in solve_pile */
            random ^= random << 13; random ^= random >> 17; random ^= random << 5;
            const float back = c.restitution > 0.0f && c.restitution < 2.0f ? c.restitution : 0.0f;
            v += v * ((float)(random >> 1) * 4.656613e-11f + 0.9f) * back;
        }
        s.blocks[i].row[0].before = v;
        s.slides(i);
    }
    fastest = minf(rootf(fastest), kFast);
    const float still = fastest * 1.0e-4f > kStillSpeed ? fastest * 1.0e-4f : kStillSpeed;
    s.limits(5.0f * fastest);
    s.begin(p.flags & ~(uint32_t)kSolveDeep);
    if (p.pushes && (p.flags & kSolveRest)) s.start();
    if (!s.sweeps(still)) { p.givenUp++; s.upwards(still); }
    s.result(p.speeds, minf(2.0f * fastest, kFast), 50.0f);
    if (p.pushes)
        for (uint32_t i = 0; i < n; i++) {
            const Block& b = s.blocks[i];
            V f = _mm_setzero_ps();
            if (b.slides) f = _mm_add_ps(_mm_mul_ps(b.row[1].along, splat4(b.f[1])), _mm_mul_ps(b.row[2].along, splat4(b.f[2])));
            if (!good(b.f[0]) || !good3(f)) { p.pushes[i] = _mm_setzero_ps(); continue; }
            p.pushes[i] = _mm_insert_ps(f, _mm_set_ss(b.f[0]), 0x30);
        }
}

float solve_check(const Pile& p, bool places, uint32_t& wrong)
{
    const SolveResult* const got = places ? p.places : p.speeds;
    for (uint32_t b = 0; b < p.bodyCount; b++) if (!good3(got[b].linear) || !good3(got[b].angular)) wrong++;
    float worst = 0.0f;
    for (uint32_t i = 0; i < p.contactCount; i++) {
        const SolveContact& c = p.contacts[i];
        if (!(c.flags & (places ? (uint32_t)kSolveDeep : p.flags & ~(uint32_t)kSolveDeep))) continue;
        V v = _mm_setzero_ps();
        bool loose = false;
        for (int s = 0; s < 2; s++) {
            if (c.body[s] < 0 || (uint32_t)c.body[s] >= p.bodyCount) continue;
            const SolveBody& o = p.bodies[c.body[s]];
            const V at = _mm_add_ps(got[c.body[s]].linear, crossed(got[c.body[s]].angular, _mm_sub_ps(c.point[s], o.center)));
            v = s ? _mm_sub_ps(v, at) : _mm_add_ps(v, at);
            loose |= o.push > 0.0f;
        }
        const float left = (places ? c.separation + 1.0f : dotf(c.relative, c.normal)) + dotf(v, c.normal);
        if (loose && good(left) && -left > worst) worst = -left;
    }
    return worst;
}

}   /* namespace phys */
}   /* namespace game */
