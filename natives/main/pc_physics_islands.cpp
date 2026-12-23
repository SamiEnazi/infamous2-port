/* The piles (pc_physics.h; 0x4BB070, twice a frame: flags 1 = what rests on what, flags 6 = impacts and overlaps).
 *
 * A pile is what holds together through contacts: awake or sleeping bodies of one rank (`kind`, 6 bits of body +8). A
 * contact between two ranks pushes the higher one only, after the lower one's pile is done.
 *
 * The PS3 made all piles of all bodies, sorted them, gathered every pile's contacts and looked through them, in both
 * passes of every frame. Here:
 *   - piles grow from the bodies something can be wrong with: the awake ones, sleeping ones they touch, and sleeping ones
 *     whose contacts changed (islands_touched) or that needed something the last time. A sleeping pile that needed nothing
 *     is `calm`: nobody reads its contacts until it is touched. A calm body's turn comes after 1 to 1.35 s all the same; what
 *     that finds is counted (missedPiles).
 *   - a pile none of whose bodies was updated since it was last solved (the world clock) is not solved again;
 *   - all piles of a rank are solved in one batch on host arrays (pc_physics_solver.h); this thread reads them before and
 *     applies the results after.
 * Waking: when a member of a pile really moves, its sleeping members are woken with it (0x292934, the game's own), so
 * a pile never has a part that hangs while the rest goes. Falling asleep is the game's rule (every member slow, 0x294E94), six updates in a row
 * and a tenth of a second of them.
 *
 * More than 76 contacts in a pile: its debris (entity classes 70 and 71) is taken out of the world, as in the game. The game
 * then cut what was left into halves, heavy ones first; here it is solved whole (solve_large), and starts from what each
 * contact pushed with the last time (s_pushes).
 * Still the game's own code: the pending pairs 0x4B8A74, a rest contact's points and velocities 0x4B1CDC / 0x4B1B04 (the
 * bodies' virtual methods), 0x29AE50 (a contact that stays too deep: the hit events), a body's result put into its object
 * 0x295BF0 / 0x2960D0 / 0x2963B8, falling asleep 0x294E94. */
#include <stdio.h>
#include "pc_physics.h"
#include "physics_step_parts.h"
#include "pc_physics_solver.h"

namespace game {
namespace phys {
namespace {

enum : uint32_t {
    kPending = 0x004B8A74, kPlaces = 0x004B1CDC, kSpeeds = 0x004B1B04, kStuck = 0x0029AE50, kApplyRest = 0x00295BF0,
    kApplySpeed = 0x002960D0, kApplyPlace = 0x002963B8, kSleep = 0x00294E94, kNodeSpeed = 0x004AB0E8, kNodeSpin = 0x004ACB98,
    kHold = 0x004E73F8, kLetGo = 0x004E7568, kTakeOut = 0x001BF4C4, kResizeHandles = 0x006637F8,
};
static const Addr kConsts = 0x009B8194;
static const uint32_t kMost = 76;                          /* contacts of a pile the game solves together */
static const uint32_t kMostRead = 512;                     /* (it read no more than these) */
static const uint32_t kMostLarge = 8192;                   /* g_on.piles: solved together all the same (pc_physics_pile.cpp); more: halves */
static const uint8_t kSlowFor = 6;                         /* updates a pile has to be slow before it sleeps: maybeSleep */
static const float kSlowTime = 0.0995f;                    /* and seconds of its own steps (g_on.seconds): what six are at 60 frames a second */
static const float kReach = 20.0f;                         /* cm: Pile::reach. What lies in a pile is moved by 2 or 3 */
static const float kSlow = 6.25f, kSlowSpin = 0.000625f;   /* 0x9B0244, 0x9B0210: the squares under which a pile may sleep */

struct Member;
enum Kind : uint8_t { kOther = 1, kDebris = 2, kLoose = 3 };       /* entity classes 70 and 71; what lies about in the world */
struct Book {                                              /* what is kept of a body from call to call */
    Addr key;
    uint32_t call;                                         /* the pass it was last in the lists of */
    uint32_t member;                                       /* its place in s_members then */
    uint32_t serial;                                       /* the clock's count of its updates when its pile was last solved */
    uint8_t calm;                                          /* bit 0: the flags-1 pass needs nothing from it, bit 1: the flags-6 pass */
    uint32_t due[2];                                       /* when it is looked at all the same (turnOf) */
    uint8_t again[2];                                      /* the same in passes, without g_on.seconds */
    uint8_t slow;                                          /* updates in a row its pile was slow in */
    float slowTime;                                        /* and the seconds they took */
    uint8_t kind;                                          /* Kind of the object `node`; 0: not asked yet */
    Addr node;
    bool touched;                                          /* since its pile was last solved */
    uint32_t stepped;                                      /* the pass `step` was found out in */
    uint32_t held;                                         /* the contacts its sleeping pile was solved with to no effect (stampOf); 0: none */
    float step;                                            /* the seconds it was updated with in this frame; 0: it was not; kAnyStep: not known */
    uint32_t spedCall, spedAt;                             /* the pass that gave it a speed and no way to go with it, and its shape's version then */
};
static const float kAnyStep = -1.0f;
enum State : int8_t { kDone = 0, kNow = 1, kWaits = 2, kLater = 3, kOut = 4 };
struct Member {
    Addr body;
    Book* book;
    int32_t kind;
    float mass;
    int32_t slot;                                          /* its place among the pile's SolveBody */
    int8_t state;
    bool awake, queued;
    bool turn;                                             /* here only because its turn came */
};
struct Island { uint32_t first, end, at; int32_t kind; bool awake; };
struct Work {                                              /* one pile handed to the solver */
    Pile pile;
    uint32_t island, first, end;                           /* its members in s_order */
    uint32_t contact, contacts;                            /* in s_contacts */
    uint32_t held;                                         /* Book::held, if nothing comes of it */
};

struct Push {                                              /* what a contact pushed with, from step to step */
    Addr key;                                              /* made of its two bodies and its place on them (+0xE8) */
    uint32_t written, read;                                /* the passes */
    uint32_t when;                                         /* it was written at (ticksNow) */
    float force[4];
};

static Table<Book> s_books;
static Array<Member> s_members;
static Array<uint32_t> s_queue, s_order;
static Array<Island> s_islands;
static Array<Work> s_work;
static Array<Addr> s_contactAt;
static Array<SolveContact> s_contacts;
static Array<SolveBody> s_bodies;
static Array<SolveResult> s_results;
static Array<float> s_left;
static Array<__m128> s_pushes;                             /* one a contact of s_contacts: Pile::pushes */
static Table<Push> s_pushed;
static uint8_t* s_room;
static size_t s_roomSize;
static uint32_t s_call, s_now;                             /* the pass; its time (ticksNow) */
static bool s_inside, s_everything = true;

PC_INLINE float value(Vec v, int i) { alignas(16) float f[4]; _mm_store_ps(f, v); return f[i]; }
PC_INLINE float square3(Vec v) { return first(dot3(v, v)); }
PC_INLINE bool finite1(float f) { return f > -3.0e38f && f < 3.0e38f; }
PC_INLINE bool nonzero3(Vec v) { return (_mm_movemask_ps(_mm_cmpneq_ps(v, zero())) & 7) != 0; }
PC_INLINE Addr nodeOf(Addr body) { return load32(load32(body) + 0x24); }

/* ---- the bodies ---- */
static void enqueue(uint32_t m) { if (!s_members[m].queued) { s_members[m].queued = true; s_queue.push(m); } }

static void listBodies(Addr physics, uint32_t bit)
{
    s_members.clear(); s_queue.clear(); s_order.clear(); s_islands.clear();
    const bool sleeping = g_on.sleep && !s_everything;
    if (s_books.used > 0x4000u) {
        static bool said;
        if (!said) { said = true; fprintf(stderr, "[phys-solve] %u bodies seen: the list starts anew, everything that sleeps is looked at once\n", s_books.used); }
        memset((void*)s_books.at, 0, s_books.size * sizeof(Book)); s_books.used = 0;
    }
    for (uint32_t list = 0xC0; list <= 0xC8; list += 8)
        for (Addr b = load32(physics + list); b && s_members.n < 0x10000u; b = load32(b + 0x58)) {
            Member& m = s_members.push();
            m = Member{b, 0, kindOf(b), 0.0f, -1, kWaits, list == 0xC8, false, false};
        }
    s_books.reserveMore(s_members.n + 256);
    if (s_pushed.used > 0x8000u) {
        static bool said;
        if (!said) { said = true; fprintf(stderr, "[phys-solve] %u contacts' last pushes kept: all let go, the next step starts without them\n", s_pushed.used); }
        memset((void*)s_pushed.at, 0, s_pushed.size * sizeof(Push)); s_pushed.used = 0;
    }
    for (uint32_t i = 0; i < s_members.n; i++) {
        Member& m = s_members[i];
        Book& k = *s_books.add(m.body);
        m.book = &k;
        k.call = s_call; k.member = i;
        const int which = bit == 1 ? 0 : 1;
        if (m.awake) { k.calm = 0; k.again[0] = k.again[1] = 0; k.due[0] = k.due[1] = 0; }
        else if (sleeping && (k.calm & bit)) {
            if (g_on.seconds) { if (waitsStill(k.due[which], s_now, kTurnMost)) continue; }
            else if (k.again[which]) { k.again[which]--; continue; }
            m.turn = true;
        }
        enqueue(i);
    }
    s_everything = false;
}
PC_INLINE Member* memberOf(Addr body)
{
    const Book* k = s_books.find(body);
    return k && k->call == s_call ? &s_members[k->member] : 0;
}
/* the piles of everything queued */
static void growIslands()
{
    for (uint32_t q = 0; q < s_queue.n; q++) {
        const uint32_t seed = s_queue[q];
        if (s_members[seed].slot != -1) continue;          /* (-1: in no pile yet; -2: in one) */
        Island isle{s_order.n, 0, 0, s_members[seed].kind, false};
        s_members[seed].slot = -2;
        s_order.push(seed);
        for (uint32_t at = isle.first; at < s_order.n; at++) {
            const Member m = s_members[s_order[at]];
            isle.awake |= m.awake;
            uint32_t guard = 0;
            for (Addr link = load32(m.body + 0x7C); link && guard < 0x10000u; link = load32(link + 8), guard++) {
                if (!load32(load32(link))) continue;
                const Addr other = load32(link + 4);
                if (load32(other + 4) - 6u > 1u) continue;
                Member* const o = memberOf(other);
                if (!o) continue;
                if (o->kind != m.kind) { if (m.awake && !o->awake) enqueue((uint32_t)(o - s_members.at)); continue; }
                if (o->slot != -1) continue;
                o->slot = -2;
                s_order.push((uint32_t)(o - s_members.at));
            }
        }
        isle.end = s_order.n; isle.at = isle.first;
        s_islands.push(isle);
    }
}

/* A look holds the speeds of its moment. In the game everything moves in every frame, and is looked at anew; what is updated 30 times a second on a
 * faster screen stays where it is for some frames. A speed that a pass gave it then is in none of its contacts: the same impact was answered
 * again in each of these frames, and threw it (13 m/s, four times over) */
static uint32_t versionOf(Addr body) { const Addr part = load32(body + 0x50); return part < 0x10000u ? 0u : load32(part + 0x14); }
static void sped(const Member& m) { m.book->spedCall = s_call; m.book->spedAt = versionOf(m.body); }
PC_INLINE bool speedIsNew(const Member& m) { return m.book->spedCall && m.book->spedCall != s_call && m.book->spedAt == versionOf(m.body); }

/* ---- the contacts of s_order[first, end) (0x4B7690) ---- */
static uint32_t gather(ppu_context* c, uint32_t flags, uint32_t first, uint32_t end)
{
    const uint32_t from = s_contactAt.n, most = g_on.piles ? kMostLarge : kMostRead;
    for (uint32_t i = first; i < end; i++) {
        const Member& m = s_members[s_order[i]];
        const Addr b = m.body;
        const bool ask = (flags & 2) && g_on.floor, anew = ask && speedIsNew(m);
        for (Addr link = load32(b + 0x7C); link; link = load32(link + 8)) {
            const Addr list = load32(link), other = load32(link + 4);
            if (!load32(list)) continue;
            const Member* const o = memberOf(other);
            int32_t state = -1;
            if (o) state = o->slot == -1 ? (o->kind > m.kind ? kWaits : kDone) : o->state;   /* (one in no pile: calm) */
            if (state > kNow || (state == kNow && b > other)) continue;
            const bool again = anew || (ask && o && speedIsNew(*o));
            for (Addr k = load32(list); k; k = load32(k + 0xF0)) {
                if (!(flags & load32(k + 0xC0)) || load32(k + 0xD0) == 0x15) continue;
                const Addr b1 = load32(load32(k) + 4), b2 = load32(load32(k + 0x50) + 4);
                if (!b1 || !b2 || !((b == b1 && other == b2) || (other == b1 && b == b2))) continue;
                if (nodeOf(b1) != load32(k + 0xC) || nodeOf(b2) != load32(k + 0x5C)) continue;
                if (s_contactAt.n - from >= most) return most;
                if (again) { c->gpr[3] = k; callGame(c, kSpeeds, 0x004BA930); g_counts.speedsAnew++; }
                s_contactAt.push(k);
            }
        }
    }
    return s_contactAt.n - from;
}
/* what the contacts need (0x4BAB04) */
static uint32_t needed(uint32_t flags, bool awake, uint32_t from, uint32_t count)
{
    if (flags & 1) return awake && count ? flags : 0;
    const float deep = loadFloat(kConsts - 0x7F48);        /* -2 */
    uint32_t found = 0;
    for (uint32_t i = from; i < from + count && found != (flags & 6); i++) {
        const Addr k = s_contactAt[i];
        const uint32_t f = load32(k + 0xC0);
        if ((f & 4) && loadFloat(k + 0xC4) < deep) found |= 4;
        if ((f & 2) && first(dot3(loadVec(k + 0xB0), loadVec(k + 0xA0))) < -5.0f) found |= 2;
    }
    return flags & found;
}

/* What a sleeping pile's contacts say. Something squeezed between the floor and a body of a lower rank by 2 to 5 cm needs a solve that cannot
 * do anything: as long as they say the same, once is enough */
static uint32_t stampOf(uint32_t from, uint32_t count)
{
    uint64_t sum = count;
    for (uint32_t i = from; i < from + count; i++) {
        const Addr k = s_contactAt[i];
        uint64_t h = ((uint64_t)load32(k + 0xC0) << 32) | load32(k + 0xC4);
        for (uint32_t w = 0xA0; w < 0xC0; w += 8) h = mix(h, ((uint64_t)load32(k + w) << 32) | load32(k + w + 4));
        sum += h;                                          /* (in any order) */
    }
    return (uint32_t)(sum >> 32) ^ (uint32_t)sum | 1u;
}

/* ---- a pile's bodies and contacts as the solver takes them ---- */
static float massOf(Addr node)
{
    const Addr def = load32(node + 0x130);
    if (def < 0x10000u) return 3.0e38f;
    const float m = loadFloat(def + 0xA0) * loadFloat(node + 0x130 + 0x2C);
    return m > 1.0e-6f && m < 3.0e38f ? m : 3.0e38f;       /* (0 or nonsense: as heavy as the world, it does not move) */
}
static void readBody(Member& m, SolveBody& o)
{
    const Addr node = nodeOf(m.body), rigid = node + 0x130, def = load32(rigid);
    o.center = zero(); o.turn[0] = o.turn[1] = o.turn[2] = zero(); o.push = 0.0f;
    o.mass = m.mass = massOf(node);
    if (def < 0x10000u) return;
    /* 0x4AAF28: the center of mass, through the joint it hangs on */
    Vec center = w1(add(loadVec(node + 0x90), w0(loadVec(load32(node + 0x14) + 0x80))));
    if (load8(node + 0x64) && load32(node + 0x1C))
        center = transform(loadMat4(load32(load32(node + 0x1C) + 0xF8) + 64 * (load32(node + 0x60) + 1)), center);
    if (!finite3(center)) return;
    o.center = w0(center);
    /* 0x2952B8, 0x295760: mass and inertia grow with the object's scale */
    const Mat4 axes = loadMat4(load32(rigid + 0x24) + 0xB0);
    const Vec squares = _mm_setr_ps(square3(axes.x), square3(axes.y), square3(axes.z), 1.0f), lengths = _mm_sqrt_ps(squares);
    const float lx = value(lengths, 0), ly = value(lengths, 1), lz = value(lengths, 2), volume = lx * ly * lz;
    if (!(volume > 1.0e-9f) || !(volume < 1.0e18f)) return;
    if (o.mass < 3.0e38f) o.push = 1.0f / (o.mass * volume);
    const float factor = loadFloat(rigid + 0x2C), longest = lx > ly ? (lx > lz ? lx : lz) : (ly > lz ? ly : lz);
    const float k = 1.0f / (factor * longest * longest * volume);
    if (load8(rigid + 0x22) || !(factor > 0.0f) || !finite1(k)) return;
    const Mat4 r = orthonormalize(axes);
    const Vec ix = w0(loadVec(def + 0x60)), iy = w0(loadVec(def + 0x70)), iz = w0(loadVec(def + 0x80));
    Vec turn[3];
    for (int c = 0; c < 3; c++) {                          /* R I R^T k, by columns */
        const Vec t = _mm_setr_ps(value(r.x, c), value(r.y, c), value(r.z, c), 0.0f);
        const Vec u = add(add(mul(ix, lane<0>(t)), mul(iy, lane<1>(t))), mul(iz, lane<2>(t)));
        turn[c] = mul(w0(rotate(r, u)), splat(k));
        if (!finite3(turn[c])) return;
    }
    for (int c = 0; c < 3; c++) o.turn[c] = turn[c];
}
static float bounded(float f, float lo, float hi) { return f > lo ? (f < hi ? f : hi) : lo; }     /* (a NaN: lo) */
/* false: not a contact anything can be made of */
static bool readContact(Addr k, SolveContact& c)
{
    c.point[0] = w0(loadVec(k + 0x10)); c.point[1] = w0(loadVec(k + 0x60));
    c.normal = w0(loadVec(k + 0xA0)); c.relative = w0(loadVec(k + 0xB0));
    if (!finite3(c.point[0]) || !finite3(c.point[1]) || !finite3(c.normal) || !finite3(c.relative)) return false;
    const float length = square3(c.normal);
    if (!(length > 0.25f && length < 4.0f)) return false;
    if (length < 0.98f || length > 1.02f) c.normal = w0(mul(c.normal, splat(1.0f / first(_mm_sqrt_ss(_mm_set_ss(length))))));
    const float speed = square3(c.relative);
    if (speed > 1.0e10f) c.relative = mul(c.relative, splat(1.0e5f / first(_mm_sqrt_ss(_mm_set_ss(speed)))));      /* 1 km/s */
    c.separation = bounded(loadFloat(k + 0xC4), -1.0e4f, 1.0e4f);
    c.friction = bounded(loadFloat(k + 0xC8), 0.0f, 100.0f);
    c.restitution = bounded(loadFloat(k + 0xCC), 0.0f, 2.0f);
    c.priority = (int32_t)load32(k + 0xD4);
    if (c.priority > 0x1000000 || c.priority < -0x1000000) c.priority = c.priority > 0 ? 0x1000000 : -0x1000000;
    c.flags = load32(k + 0xC0) & 7;
    float mass[2];
    bool loose = g_on.floor;
    for (int s = 0; s < 2; s++) {
        const Addr node = load32(k + 0xC + 0x50 * s);
        mass[s] = massOf(node);
        const Member* const m = memberOf(load32(node + 0x138));
        c.body[s] = m && m->state == kNow && m->slot >= 0 ? m->slot : -1;
        loose = loose && m;                                /* (every loose body is one, asleep or not) */
    }
    if (loose) c.flags |= kSolveLoose;
    c.lessMass = mass[0] < mass[1] ? mass[0] : mass[1];
    if (c.body[0] == c.body[1]) return false;              /* nobody to move, or a body against itself */
    return true;
}
/* what this contact pushed with the last time, and what it does now. Several with one key take the places behind it in turn */
static Addr pushKey(Addr k)
{
    const uint64_t h = mix(mix(load32(k + 0xE8), ((uint64_t)load32(k) << 32) | load32(k + 0x50)), 0x51u);
    return (Addr)(h >> 32) | 1u;
}
static const uint32_t kPushStep = 0x9E3779B0u, kPushTries = 8, kPushOld = 16;      /* (bit 0 stays set: no key is 0) */
/* the eight frames that these 16 passes are at 30 a second. A pile that shares the world's step is solved 30 times a second: on a
 * screen of 300 that is every 20th pass, and counted in passes nothing it pushed with was ever good for the next time */
static const uint32_t kPushTime = 389;                     /* 0.27 s */
PC_INLINE bool pushIsOld(const Push& e) { return g_on.seconds ? s_now - e.when > kPushTime : s_call - e.written > kPushOld; }
static __m128 pushedBefore(Addr k)
{
    const Addr key = pushKey(k);
    for (uint32_t t = 0; t < kPushTries; t++) {
        Push* const e = s_pushed.find(key + kPushStep * t);
        if (!e) break;
        if (e->read == s_call) continue;
        e->read = s_call;
        const bool old = pushIsOld(*e);
        (old ? g_counts.late : g_counts.warm)++;
        return old ? zero() : _mm_loadu_ps(e->force);
    }
    return zero();
}
static void keepPush(Addr k, __m128 force)
{
    const Addr key = pushKey(k);
    for (uint32_t t = 0; t < kPushTries; t++) {
        Push* const e = s_pushed.add(key + kPushStep * t);
        if (e->written == s_call) continue;
        e->written = s_call; e->read = 0; e->when = s_now;
        _mm_storeu_ps(e->force, force);
        return;
    }
}
/* s_order[first, end) with the contacts s_contactAt[from, +count) into s_work */
static void makeWork(uint32_t island, uint32_t first, uint32_t end, uint32_t from, uint32_t count, uint32_t need, bool accept = false)
{
    Work w;
    memset((void*)&w, 0, sizeof w);
    w.island = island; w.first = first; w.end = end; w.pile.flags = need; w.pile.seed = s_call * 2654435761u + from;
    w.pile.bodyCount = end - first;
    const uint32_t body = s_bodies.n;
    s_bodies.reserve(body + end - first); s_bodies.n += end - first;
    for (uint32_t i = first; i < end; i++) { Member& m = s_members[s_order[i]]; m.slot = (int32_t)(i - first); readBody(m, s_bodies[body + i - first]); }
    s_contacts.reserve(s_contactAt.n); s_contacts.n = s_contactAt.n;                             /* (the same places in both) */
    w.contact = from;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (i + 2 < count) prefetch(s_contactAt[from + i + 2]);
        const Addr k = s_contactAt[from + i];
        if (readContact(k, s_contacts[from + kept])) s_contactAt[from + kept++] = k;
        else g_counts.solverRepairs++;
    }
    w.contacts = kept;
    w.pile.contactCount = kept;
    w.pile.accept = accept;
    w.held = 0;
    w.pile.reach = g_on.floor ? kReach : 0.0f;
    if (kept > kMost && (need & kSolveRest)) {
        s_pushes.reserve(s_contactAt.n); s_pushes.n = s_contactAt.n;
        for (uint32_t i = 0; i < kept; i++) s_pushes[from + i] = pushedBefore(s_contactAt[from + i]);
    }
    w.pile.bodies = (const SolveBody*)(uintptr_t)body;     /* (places in the arrays: they may still move) */
    s_work.push(w);
}
PC_INLINE bool isLarge(uint32_t contacts) { return contacts > kMost; }      /* (without g_on.piles there are none) */
PC_INLINE size_t roomOf(const Work& w) { return isLarge(w.contacts) ? solve_large_room(w.contacts, w.pile.bodyCount) : solve_room(w.contacts); }
static void solveOne(void* arg, uint32_t i) { Pile& p = ((Work*)arg)[i].pile; if (isLarge(p.contactCount)) solve_large(p); else solve_pile(p); }
/* every pile of s_work[from..) */
static void solveAll(uint32_t from)
{
    size_t room = 0;
    uint32_t bodies = 0, contacts = 0;
    for (uint32_t i = from; i < s_work.n; i++) { room += roomOf(s_work[i]); bodies += s_work[i].pile.bodyCount; contacts += s_work[i].contacts; }
    if (room + 16 > s_roomSize) {
        free(s_room);
        s_roomSize = 2 * room + 0x10000;
        s_room = (uint8_t*)malloc(s_roomSize);
        if (!s_room) abort();
    }
    s_results.reserve(2 * bodies); s_left.reserve(s_contactAt.n + 1);
    uint8_t* at = (uint8_t*)(((uintptr_t)s_room + 15) & ~(uintptr_t)15);
    SolveResult* out = s_results.at;
    for (uint32_t i = from; i < s_work.n; i++) {
        Pile& p = s_work[i].pile;
        p.bodies = s_bodies.at + (uintptr_t)p.bodies;
        p.contacts = s_contacts.at + s_work[i].contact;
        p.left = s_left.at + s_work[i].contact;
        p.places = out; p.speeds = out + p.bodyCount; out += 2 * p.bodyCount;
        for (uint32_t b = 0; b < 2 * p.bodyCount; b++) p.places[b].linear = p.places[b].angular = zero();
        p.pushes = isLarge(p.contactCount) && (p.flags & kSolveRest) ? s_pushes.at + s_work[i].contact : 0;
        p.room = at; at += roomOf(s_work[i]);
    }
    const uint32_t n = s_work.n - from;
    if (n > 1 && contacts >= 24) g_host->run(solveOne, s_work.at + from, n);     /* (less than that is done before a thread wakes) */
    else for (uint32_t i = 0; i < n; i++) solveOne(s_work.at + from, i);
}

/* ---- results into the game's objects ---- */
static bool give(ppu_context* c, Addr body, const SolveResult& r, uint32_t code, uint32_t returnAddress)
{
    if (!nonzero3(r.linear) && !nonzero3(r.angular)) return false;
    storeVecWords(body + 0x30, w0(r.linear));
    storeVecWords(body + 0x40, w0(r.angular));
    nanVecs(72, "pc_physics_islands", "a body's push", body + 0x30, 2);
    c->gpr[3] = body;
    callGame(c, code, returnAddress);
    return true;
}
/* the end of 0x4B9FCC with flag 1: a pile whose every member is slow falls asleep. The game did so at once, which at
 * the top of a flight leaves two bodies that touch each other (or a wall) asleep in the air. Falling adds g dt to the speed at
 * every update, so nothing that falls is slow kSlowFor times in a row (5 cm/s wide, 5 steps: true below ~980 updates a second) */
static bool slowPile(ppu_context* c, const Work& w)
{
    for (uint32_t i = w.first; i < w.end; i++) {
        const Addr body = s_members[s_order[i]].body, node = nodeOf(body), motion = load32(node + 0xF4);
        if (!(square3(loadVec(body + 0x10)) <= kSlow) || !(square3(loadVec(body + 0x20)) <= kSlowSpin) || !motion || load8(motion + 0x30)) return false;
    }
    for (uint32_t i = w.first; i < w.end; i++) {
        const Addr node = nodeOf(s_members[s_order[i]].body);
        c->gpr[3] = node; callGame(c, kNodeSpeed, 0x004BA814);
        if (!(square3(argVec(c, 2)) <= kSlow)) return false;
        c->gpr[3] = node; callGame(c, kNodeSpin, 0x004BA84C);
        if (!(square3(argVec(c, 2)) <= kSlowSpin)) return false;
    }
    return true;
}
/* the seconds of an update; not a number, none or less: 0 */
PC_INLINE float secondsOf(float step) { return step > 0.0f ? (step < 0.25f ? step : 0.25f) : 0.0f; }
static void maybeSleep(ppu_context* c, const Work& w)
{
    const bool slow = slowPile(c, w);
    const float frame = secondsOf(loadFloat(0x00A2C508));  /* (nobody's own time is on) */
    bool long_ = true;                                     /* and all of it was updated just now: what lost its support shows that only then */
    for (uint32_t i = w.first; i < w.end; i++) {
        Book& k = *s_members[s_order[i]].book;
        const bool updated = k.stepped != s_call || k.step != 0.0f;
        k.slow = !slow ? 0 : updated && k.slow < kSlowFor ? (uint8_t)(k.slow + 1) : k.slow;
        /* On a fast screen six updates are nothing: what turns round slowly on its edge would stay there */
        if (!slow) k.slowTime = 0.0f;
        else if (updated && k.slowTime < 1.0f) k.slowTime += k.stepped == s_call && k.step != kAnyStep ? secondsOf(k.step) : frame;
        long_ &= updated && k.slow >= kSlowFor && (!g_on.seconds || k.slowTime >= kSlowTime);
    }
    if (!slow || !long_) return;
    for (uint32_t i = w.first; i < w.end; i++) {
        const Member& m = s_members[s_order[i]];
        m.book->slow = 0; m.book->slowTime = 0.0f;
        c->gpr[3] = m.body; callGame(c, kSleep, 0x004BAAF0);
    }
    g_counts.asleep += w.end - w.first;
}
static void finish(ppu_context* c, const Work& w)
{
    const Pile& p = w.pile;
    if (isLarge(p.contactCount)) {
        g_counts.large++; g_counts.largeSweeps += p.steps; g_counts.largeOpen += p.givenUp != 0;
        if (p.pushes) for (uint32_t i = 0; i < p.contactCount; i++) keepPush(s_contactAt[w.contact + i], p.pushes[i]);
    } else g_counts.smallSteps += p.steps;
    if (p.contactCount > g_counts.contactsMost) g_counts.contactsMost = p.contactCount;
    if (g_on.check) {
        uint32_t wrong = 0;
        float in = 0.0f;
        if (p.flags & kSolveDeep) in = solve_check(p, true, wrong);
        if (p.flags != kSolveDeep) { const float v = solve_check(p, false, wrong); if (v > in) in = v; }
        g_counts.checked++; g_counts.checkWrong += wrong; g_counts.checkIn += in > 5.0f;
        if (in > g_counts.checkWorst) g_counts.checkWorst = in;
    }
    g_counts.islandsSolved++; g_counts.bodiesSolved += p.bodyCount; g_counts.contactsSolved += p.contactCount; g_counts.givenUp += p.givenUp;
    bool any = false;
    if (p.flags & kSolveDeep)
        for (uint32_t b = 0; b < p.bodyCount; b++) if (give(c, s_members[s_order[w.first + b]].body, p.places[b], kApplyPlace, 0x004BAA94)) { g_counts.placed++; any = true; }
    if (p.flags & kSolveRest) {
        /* 0x295BF0 gives the speed and the way it makes in a step: the body's own, or what rests on the ground sinks in with its
         * step and comes back by the frame's. One that was not updated since has made no way: the speed alone */
        float on = kAnyStep;
        for (uint32_t b = 0; b < p.bodyCount; b++) {
            const Member& m = s_members[s_order[w.first + b]];
            const float step = m.book->stepped == s_call ? m.book->step : kAnyStep;
            if (step != 0.0f && step != on) {
                if (on > 0.0f) g_host->wc_leave();
                if (step > 0.0f) g_host->wc_enter(step);
                on = step;
            }
            if (give(c, m.body, p.speeds[b], step != 0.0f ? kApplyRest : kApplySpeed, step != 0.0f ? 0x004BA7B8 : 0x004BA9A0) && step == 0.0f) sped(m);
        }
        if (on > 0.0f) g_host->wc_leave();
        maybeSleep(c, w);
    } else if (p.flags & kSolveImpact)
        for (uint32_t b = 0; b < p.bodyCount; b++) {
            const Member& m = s_members[s_order[w.first + b]];
            if (give(c, m.body, p.speeds[b], kApplySpeed, 0x004BA9A0)) { sped(m); any = true; }
        }
    if (w.held && !any) for (uint32_t i = w.first; i < w.end; i++) s_members[s_order[i]].book->held = w.held;
}

/* 0x29AE50: the deepest contact that stays is reported to its two objects, and their pair lets go; the rest is solved
 * again, on this thread. After every other pile of the batch is finished: the results' room is used anew. */
static void unstick(ppu_context* c, Addr physics, uint32_t index)
{
    static const uint32_t kReported = 128, kMostLargeTimes = 6;
    const bool large = isLarge(s_work[index].contacts);
    for (uint32_t guard = 0; guard < kMost; guard++) {
        const Work w = s_work[index];                      /* (a copy: the arrays grow here) */
        const uint32_t n = w.contacts, from = s_contactAt.n;
        Addr one = 0, two = 0;                             /* the pair that lets go */
        {
            Addr held[kReported];
            uint32_t m = 0;
            StackFrame frame(c, 0x10 + 4 * kReported + ((44 * kReported + 15) & ~15u));
            const Addr list = frame.room(), nodes = list + 4 * kReported;
            bool walled = false;                           /* a body of a lower rank is in the way: it lets go, not the floor */
            for (uint32_t i = 0; i < n; i++) walled |= s_left[w.contact + i] < -5.0f && (s_contacts[w.contact + i].flags & kSolveDeep) && yields(s_contacts[w.contact + i]);
            for (uint32_t i = 0; i < n && m < kReported; i++) {      /* (only these can be the one) */
                const Addr k = s_contactAt[w.contact + i];
                if (!(load32(k + 0xC0) & 4) || !(s_left[w.contact + i] < -5.0f) || (walled && !yields(s_contacts[w.contact + i]))) continue;
                store32(list + 4 * m, k); storeFloat(nodes + 44 * m + 0x14, s_left[w.contact + i]); store32(k + 0xE4, m);
                held[m++] = k;
            }
            c->gpr[3] = physics; c->gpr[4] = 4; c->fpr[1] = -5.0; c->gpr[6] = m; c->gpr[7] = list; c->gpr[8] = nodes;
            if (m) callGame(c, kStuck, 0x004BA338);
            const uint32_t left = m ? (uint32_t)c->gpr[3] : 0;
            if (left < m) {                                /* (-1: nobody to report, which `stuck` ruled out) */
                const Addr k = load32(list + 4 * left);
                for (uint32_t i = 0; i < m; i++) if (held[i] == k) { one = load32(k + 0xC); two = load32(k + 0x5C); }
            }
        }
        g_counts.unstuck++;
        for (uint32_t i = 0; i < n && one; i++) {
            const Addr k = s_contactAt[w.contact + i], a = load32(k + 0xC), b = load32(k + 0x5C);
            if (!((a == one && b == two) || (a == two && b == one))) s_contactAt.push(k);
        }
        index = s_work.n;
        makeWork(w.island, w.first, w.end, from, s_contactAt.n - from, w.pile.flags, large && guard + 1 >= kMostLargeTimes);
        solveAll(index);
        if (!s_work[index].pile.stuck) break;
    }
    finish(c, s_work[index]);                              /* (still stuck: nothing in it) */
}

/* ---- a pile too large to be solved together (0x4B8D80) ---- */
/* (loose: the classes the world clock calls so, inf2_worldclock.c kind_of; no person, car, platform or thing of a mission) */
static Kind kindOfObject(ppu_context* c, Book& k, Addr node)
{
    if (!k.kind || k.node != node) {
        c->gpr[3] = node;
        callMethod(c, method(node, 0x10), 0x004B8E04);
        const uint32_t id = load32((Addr)c->gpr[3] + 4);
        k.kind = id == 70 || id == 71 ? kDebris : id == 61 || (id >= 63 && id <= 66) || (id >= 83 && id <= 122) ? kLoose : kOther;
        k.node = node;
    }
    return (Kind)k.kind;
}
/* debris leaves the world; false: there is none in it */
static bool debrisOut(ppu_context* c, Addr physics, Island& isle, uint32_t end)
{
    const uint32_t at = isle.at;
    for (uint32_t i = isle.at; i < end; i++) {
        Member& m = s_members[s_order[i]];
        const Addr node = nodeOf(m.body);
        if (kindOfObject(c, *m.book, node) != kDebris) continue;
        m.state = kOut;
        const Addr list = physics + 0x54;                  /* {handles, count, 5, room} */
        const uint32_t count = load32(list + 4);
        if ((int32_t)load32(list + 0xC) < (int32_t)count + 1) { c->gpr[3] = list; c->gpr[4] = count + 1; callGame(c, kResizeHandles, 0x004B8FB0); }
        const Addr handle = load32(list) + 4 * count;
        store32(handle, node);
        c->gpr[3] = node + 8; c->gpr[4] = handle;
        callGame(c, kHold, 0x004B8E94);
        store32(list + 4, count + 1);
        g_counts.debris++;
        const uint32_t t = s_order[i]; s_order[i] = s_order[isle.at]; s_order[isle.at] = t;      /* (the one from there was looked at) */
        isle.at++;
    }
    return isle.at != at;
}
/* heavy ones first, the lighter half after them (PS3_PC_PHYS_PILES=0, or more than kMostLarge) */
static void halve(Island& isle, uint32_t& end)
{
    for (uint32_t i = isle.at; i < end; i++) { Member& m = s_members[s_order[i]]; m.mass = massOf(nodeOf(m.body)); }
    for (uint32_t i = isle.at + 1; i < end; i++) {
        const uint32_t x = s_order[i];
        uint32_t j = i;
        for (; j > isle.at && s_members[s_order[j - 1]].mass < s_members[x].mass; j--) s_order[j] = s_order[j - 1];
        s_order[j] = x;
    }
    const uint32_t half = isle.at + (end - isle.at + 1) / 2;
    for (uint32_t i = half; i < end; i++) s_members[s_order[i]].state = kLater;
    end = half;
}

/* ---- what else a pile gets before it is solved ---- */
/* its sleeping members wake when one that is awake really moves */
static void wakeWhole(ppu_context* c, Island& isle)
{
    bool asleep = false, moves = false;
    for (uint32_t i = isle.first; i < isle.end; i++) {
        const Member& m = s_members[s_order[i]];
        if (!m.awake) { asleep = true; continue; }
        const Addr motion = load32(nodeOf(m.body) + 0xF4);
        if (motion) moves |= !(square3(loadVec(motion + 0x10)) <= kSlow) || !(square3(loadVec(motion + 0x20)) <= kSlowSpin);
    }
    if (!asleep || !moves) return;
    for (uint32_t i = isle.first; i < isle.end; i++) {
        Member& m = s_members[s_order[i]];
        if (m.awake || load32(m.body + 4) != 6) continue;
        c->gpr[3] = m.body;
        callGame(c, kRelease, 0x004B7FA8);
        m.awake = true; m.book->calm = 0;
        g_counts.woken++;
    }
}
/* flags 1: was anything of it updated, pushed or moved since it was last solved? Its bodies keep one step together, too */
static bool ticked(ppu_context* c, uint32_t from, uint32_t count, bool several)
{
    bool any = false, loose = true;
    static Array<Addr> objects;
    objects.reserve(2 * count);
    uint32_t n = 0;
    for (uint32_t i = from; i < from + count; i++)
        for (int s = 0; s < 2; s++) {
            const Addr k = s_contactAt[i] + 0x50 * s, object = load32(k + 8), body = load32(load32(k + 0xC) + 0x138);
            const uint32_t type = load32(body + 4);
            if ((type != 7 && type != 5) || object < 0x10000u) continue;      /* (the world, the sleeping: updates do not move them) */
            const uint32_t serial = clock_serial(object);
            Book* b = s_books.find(body);
            if (!b && type == 5 && 2 * (s_books.used + 2) < s_books.size) b = s_books.add(body);      /* (room was made: nothing moves) */
            if (!b || !serial || b->serial != serial || b->touched) any = true;
            if (b && b->stepped != s_call) {
                b->stepped = s_call; b->step = serial ? 0.0f : kAnyStep;
                if (serial && b->serial != serial && !(g_host->wc_due(object, &b->step) && b->step >= 0.0f)) b->step = 0.0f;      /* (its answer for this frame, again) */
                if (b->step > 0.25f) b->step = 0.25f;
            }
            if (b) { b->serial = serial; if (type == 5) b->touched = false; }
            if (type == 5) loose = false;                  /* (it stands on something that goes its own way: a lift, a car) */
            if (type != 7 || !several || (n && objects[n - 1] == object)) continue;
            loose = loose && b && nodeOf(body) == object && kindOfObject(c, *b, object) != kOther;
            objects[n++] = object;
        }
    if (n > 1) clock_together(objects.at, n, loose);
    return any;
}
static void untouch(uint32_t first, uint32_t end) { for (uint32_t i = first; i < end; i++) s_members[s_order[i]].book->touched = false; }

/* the woken list P+0x54 {handles, count}: what 0x4BAC94 ends with */
static void emptyHandles(ppu_context* c, Addr physics)
{
    const Addr list = physics + 0x54;
    if (!load32(list + 4)) return;
    StackFrame frame(c, 0x10);
    const Addr own = frame.room();
    for (uint32_t left, guard = 0; (left = load32(list + 4)) != 0 && guard < 0x10000u; guard++) {
        Addr top = load32(list) + 4 * left - 4;
        const Addr e = load32(top);
        store32(own, e);
        if (e) { c->gpr[3] = e + 8; c->gpr[4] = own; callGame(c, kHold, 0x004BAF20); left = load32(list + 4); }
        top = load32(list) + 4 * left - 4;
        if (const Addr f = load32(top)) { c->gpr[3] = f + 8; c->gpr[4] = top; callGame(c, kLetGo, 0x004BAF58); left = load32(list + 4); }
        const Addr x = load32(own);
        store32(list + 4, left - 1);
        if (!x) continue;
        c->gpr[3] = x + 8; c->gpr[4] = own; callGame(c, kLetGo, 0x004BAF84);
        c->gpr[3] = x; callGame(c, kTakeOut, 0x004BAF90);
    }
}

}   /* namespace */

void islands_touched(Addr body)
{
    if (Book* k = s_books.find(body)) { k->calm = 0; k->touched = true; k->again[0] = k->again[1] = 0; k->due[0] = k->due[1] = 0; }
}

bool islands_run(ppu_context* c)
{
    { static uint32_t seen; g_counts.gameCalls += s_gameCalls - seen; seen = s_gameCalls; }
    if (s_inside) return false;
    s_inside = true;
    const uint64_t lr = c->lr;
    StackFrame frame(c, 0x10);
    const Addr physics = argInt(c, 3);
    const uint32_t flags = argInt(c, 4), bit = flags & 1 ? 1u : 2u;
    s_call++;
    s_now = ticksNow();
    g_counts.solves++;
    if (load32(physics + 393708)) {                        /* pairs whose shape went to another body: the game's */
        s_everything = true;
        c->gpr[3] = physics;
        callGame(c, kPending, 0x004BB0E4);
    }
    if (bit == 1) clock_frame();
    listBodies(physics, bit);
    growIslands();
    g_counts.islands += s_islands.n; g_counts.bodiesInPiles += s_order.n; g_counts.bodiesCalm += s_members.n - s_order.n;

    for (uint32_t rank = 0; rank < 64; rank++) {           /* rank by rank, the lowest first */
        int32_t kind = INT32_MAX;
        for (uint32_t i = 0; i < s_islands.n; i++) if (s_islands[i].at < s_islands[i].end && s_islands[i].kind < kind) kind = s_islands[i].kind;
        if (kind == INT32_MAX) break;
        for (uint32_t round = 0; round < 0x10000u; round++) {      /* (a pile in parts: one part a round) */
            s_work.clear(); s_contactAt.clear(); s_contacts.clear(); s_bodies.clear();
            bool more = false;
            for (uint32_t i = 0; i < s_islands.n; i++) {
                Island& isle = s_islands[i];
                if (isle.kind != kind || isle.at >= isle.end) continue;
                if (!round && bit == 1 && g_on.sleep && isle.awake) wakeWhole(c, isle);
                uint32_t end = isle.end, from = s_contactAt.n, count = 0;
                for (uint32_t m = isle.at; m < end; m++) s_members[s_order[m]].state = kNow;
                while (isle.at < end && (count = gather(c, flags, isle.at, end)) > kMost) {
                    if (g_on.piles && count < kMostLarge) {        /* all of it at once */
                        const uint32_t was = s_contactAt.n;
                        s_contactAt.n = from;
                        if (debrisOut(c, physics, isle, end)) { count = 0; continue; }
                        s_contactAt.n = was;
                        break;
                    }
                    if (end - isle.at == 1) {              /* one body: its most important ones */
                        for (uint32_t a = from + 1; a < from + count; a++) {
                            const Addr x = s_contactAt[a];
                            const int32_t rank = (int32_t)load32(x + 0xD4);
                            uint32_t b = a;
                            for (; b > from && (int32_t)load32(s_contactAt[b - 1] + 0xD4) > rank; b--) s_contactAt[b] = s_contactAt[b - 1];
                            s_contactAt[b] = x;
                        }
                        count = kMost; s_contactAt.n = from + count;
                        break;
                    }
                    s_contactAt.n = from; count = 0;
                    if (!debrisOut(c, physics, isle, end)) halve(isle, end);
                }
                const uint32_t first = isle.at;
                isle.at = end;                             /* what comes after it is the next round's */
                if (isle.at < isle.end) more = true;
                if (first >= end) continue;
                bool awake = false, turn = true;
                for (uint32_t m = first; m < end; m++) { awake |= s_members[s_order[m]].awake; turn &= s_members[s_order[m]].turn || !s_members[s_order[m]].queued; }
                uint32_t need = needed(flags, awake, from, count), held = 0;
                if (need && !awake && g_on.floor && (held = stampOf(from, count)) == s_members[s_order[first]].book->held) need = 0;
                if (need && bit == 1 && !ticked(c, from, count, end - first > 1) && g_on.clock) { need = 0; g_counts.islandsStill++; }
                if (!need) {
                    s_contactAt.n = from;
                    /* its contacts are new since its update, and nothing in them hits or is too deep: they are for its next update.
                     * (On a fast screen a frame without one would solve them for nothing) */
                    if (bit == 2 && awake && g_on.clock) untouch(first, end);
                    if (bit == 1 && awake && !count)       /* it flies */
                        for (uint32_t m = first; m < end; m++) { Book& q = *s_members[s_order[m]].book; q.slow = 0; q.slowTime = 0.0f; }
                    if (!awake)
                        for (uint32_t m = first; m < end; m++) {
                            Member& q = s_members[s_order[m]];
                            q.book->calm |= (uint8_t)bit;
                            q.book->again[bit - 1] = (uint8_t)(150 + ((q.body >> 4) & 63));
                            q.book->due[bit - 1] = turnOf(q.body, s_now);
                        }
                    for (uint32_t m = first; m < end; m++) s_members[s_order[m]].state = kDone;
                    continue;
                }
                if (!awake && turn) g_counts.missedPiles++;
                if (need & 1) {
                    for (uint32_t k = from; k < from + count; k++) {
                        c->gpr[3] = s_contactAt[k]; callGame(c, kPlaces, 0x004BA924);
                        c->gpr[3] = s_contactAt[k]; callGame(c, kSpeeds, 0x004BA930);
                    }
                    untouch(first, end);
                }
                makeWork(i, first, end, from, count, need);
                s_work[s_work.n - 1].held = held;
            }
            solveAll(0);
            const uint32_t made = s_work.n;
            for (uint32_t i = 0; i < made; i++) if (!s_work[i].pile.stuck) finish(c, s_work[i]);
            for (uint32_t i = 0; i < made; i++) if (s_work[i].pile.stuck) unstick(c, physics, i);
            for (uint32_t i = 0; i < s_order.n; i++) if (s_members[s_order[i]].state == kNow) s_members[s_order[i]].state = kDone;
            if (!more) break;
        }
    }
    emptyHandles(c, physics);
    c->lr = lr;
    s_inside = false;
    return true;
}

}   /* namespace phys */
}   /* namespace game */
