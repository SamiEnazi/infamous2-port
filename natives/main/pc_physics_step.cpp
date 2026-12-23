/* What every body touches (pc_physics.h; 0x4B902C, twice a frame).
 *
 * The PS3 way (physics_step.cpp has it): every body of the lists 5 (moved by the game), 6 (asleep) and 7 (awake) gets a
 * record and a job, in every call; the job walks the box trees, makes a signature of what the body meets, and most of
 * the time finds the signature of last time: 60-90% of the jobs end there.
 *
 * Here a body keeps what its last look depended on: its own parts and shapes (their versions, flags, places), and every
 * shape its box met, with everything the filters read of it. A body is looked at again only when
 *   - something of its own changed (moved, a shape on or off, its type, its owner, its filter), or
 *   - a shape it met changed (moved, flags, type, order), or
 *   - a part anywhere moved, appeared or went, and its box before or after meets the body's (g_changed), or
 *   - its contacts changed in the last two calls, or
 *   - its turn has come (after 1 to 1.35 s): a net under the rules above; what it catches is counted (missedWakes).
 * The result is the same as looking: the signature is a function of exactly these things.
 *
 * The looks run in one batch on the pool, the contacts land in host memory, and this thread applies them in the game's
 * order (kind, owner): old contacts found again are kept, new ones linked, empty pairs freed, the piles told.
 * Still the game's own code: 0x4B7AC4 (fast shapes' swept queries, only when one moved), 0x4BCE44 (a body's sweep, only
 * when the batch could not hold its contacts), 0x4B863C / 0x4B8410 / 0x292934 (a contact into its pair, a pair freed,
 * a body woken) and the nodes' own "contacts changed" method. */
#include "pc_physics.h"
#include "ps3emu/pc_stats.h"
#include "physics_step_parts.h"

namespace game {
namespace phys {
namespace {

/* one shape a body's box met, with what the filters and the order read (job213.c callback()) */
struct Near {
    Addr shape, part, owner, def;
    uint32_t partFlags, version, last, more;               /* part +0x10, +0x14, +0x18, +0x20 */
    uint32_t type, kind, key;                              /* the other body's +4, +8, +0 */
    uint32_t layers, mask;                                 /* def +0x3C, +0x40 */
};
struct Rec {
    Addr key;                                              /* the body */
    uint32_t stamp;                                        /* the signature it had after its last look */
    uint64_t own;                                          /* a hash of its own state then */
    Vec lo, hi;
    Near* near;
    uint32_t nearCount, nearRoom;
    uint32_t seen;                                         /* the call it was last in a list */
    uint32_t due;                                          /* when its turn comes anyway (turnOf) */
    uint16_t again;                                        /* the same in calls, without g_on.seconds */
    uint8_t linger;
    bool valid;
};
struct Item {                                              /* one body of this call */
    Addr body;
    Rec* rec;
    uint64_t own;
    BodyOut out;
    uint32_t first, count;                                 /* its shapes in s_shapes */
    uint32_t looked;                                       /* 1 + its place in s_look, 0 = not looked at */
    bool latch;
    bool turn;                                             /* looked at only because its turn came */
};
struct Look {
    alignas(16) uint8_t record[0x80];
    pc_narrow q;
    Item* item;
};

static Table<Rec> s_recs;
static Array<BodyKey> s_order;
static Array<Item> s_items;
static Array<uint32_t> s_shapes, s_shapesBe;
static Array<Look> s_look;
static Array<uint8_t> s_contacts;
static Array<Addr> s_fast, s_woken, s_empty;
static uint32_t s_call;
static volatile uint32_t s_contactsUsed;
static uint32_t s_chunk;
static int s_busy;
static const uint32_t kTouched = 2048;                     /* shapes one body's box may meet and still be left alone later */
static const uint32_t kContactBytes = 256, kMostContacts = 63;

PC_INLINE void swapInto(uint8_t* to, uint32_t v) { v = __builtin_bswap32(v); memcpy(to, &v, 4); }
PC_INLINE uint32_t beWord(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
PC_INLINE float beFloat(const uint8_t* p) { const uint32_t v = beWord(p); float f; memcpy(&f, &v, 4); return f; }

static void sortAddresses(uint32_t* a, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        const uint32_t v = a[i];
        uint32_t j = i;
        for (; j && a[j - 1] > v; j--) a[j] = a[j - 1];
        a[j] = v;
    }
}

/* A body as it is now: its box, its shapes, the hash of all of its own that a look depends on. latch: the game's
 * "something moved" flag, which stays on from the first moved body to the last (the look walks more trees then) */
static void readBody(Item& it, bool& latch, Vec loStart, Vec hiStart)
{
    const Addr body = it.body;
    Vec lo = loStart, hi = hiStart;
    it.first = s_shapes.n;
    it.out.shapeFlags = 0; it.out.partFlags = 0;
    uint64_t h = mix(load32(body + 4), load32(body + 8));
    h = mix(h, load32(body));
    h = mix(h, ((uint64_t)load32(body + 0xC) << 32) | load32(body + 0x6C));
    h = mix(h, load8(load32(body) + 0x28));
    for (Addr part = load32(body + 0x50); part; part = load32(part + 0x54)) {
        const uint32_t count = load32(part + 0x44), flags = load32(part + 0x10), version = load32(part + 0x14);
        const Addr link = load32(part + 4), leaf = (int32_t)count > 0 ? load32(link) : 0;
        if (load32(part + 0x1C) != version) store32(part + 0x1C, version);
        it.out.partFlags |= flags;
        h = mix(h, ((uint64_t)part << 32) | flags);
        h = mix(h, ((uint64_t)version << 32) | load32(part + 0x18));
        h = mix(h, ((uint64_t)link << 32) | count);
        h = mix(h, ((uint64_t)load32(part + 0x40) << 32) | ((uint32_t)load8(part + 0x29) << 1) | (leaf != 0));
        if (!leaf) continue;
        h = mix(h, load32(link + 8));
        Vec l, u;
        if (!boxes_exact(part, l, u)) { l = loadVec(leaf); u = loadVec(leaf + 16); }
        lo = ps3Min(lo, ps3Flush(l)); hi = ps3Max(hi, ps3Flush(u));
        const Addr shapes = load32(part + 0x40);
        const bool moved = partChanged(part);
        for (uint32_t j = 0; j < count; j++) {
            const Addr s = shapes + 32 * j;
            const uint8_t off = load8(s + 0x11);
            h = mix(h, off);
            if (off) continue;
            const Addr def = load32(s);
            const uint8_t bits = load8(def + 0x49);
            const uint32_t layers = load32(def + 0x3C);
            h = mix(h, ((uint64_t)def << 32) | layers);
            h = mix(h, bits);
            if ((bits & 0x20) && moved) s_fast.push(s);
            if ((bits & 0x1F) && moved) latch = true;
            it.out.shapeFlags |= layers;
            s_shapes.push(s);
        }
    }
    it.count = s_shapes.n - it.first;
    it.latch = latch;
    it.own = mix(h, latch);
    it.out.lo = lo; it.out.hi = hi;
}

static void noteNear(Near& k, Addr s)
{
    k.shape = s;
    k.def = load32(s); k.owner = load32(s + 4); k.part = load32(s + 8);
    k.partFlags = load32(k.part + 0x10); k.version = load32(k.part + 0x14); k.last = load32(k.part + 0x18); k.more = load32(k.part + 0x20);
    if (k.owner) { k.type = load32(k.owner + 4); k.kind = load32(k.owner + 8); k.key = load32(k.owner); }
    else { k.type = k.kind = k.key = 0; }
    k.layers = load32(k.def + 0x3C); k.mask = load32(k.def + 0x40);
}
/* the shape is still what it was. Its pointers are compared before anything is read through them: a shape whose
 * memory went to something else since differs in one of the three */
static bool sameNear(const Near& k)
{
    if (load32(k.shape) != k.def || load32(k.shape + 4) != k.owner || load32(k.shape + 8) != k.part) return false;
    uint32_t d = (load32(k.part + 0x10) ^ k.partFlags) | (load32(k.part + 0x14) ^ k.version) | (load32(k.part + 0x18) ^ k.last) | (load32(k.part + 0x20) ^ k.more);
    if (k.owner) d |= (load32(k.owner + 4) ^ k.type) | (load32(k.owner + 8) ^ k.kind) | (load32(k.owner) ^ k.key);
    d |= (load32(k.def + 0x3C) ^ k.layers) | (load32(k.def + 0x40) ^ k.mask);
    return d == 0;
}
static bool sameSurroundings(const Rec& r)
{
    for (uint32_t i = 0; i < r.nearCount; i++) {
        if (i + 4 < r.nearCount) prefetch(r.near[i + 4].shape);
        if (!sameNear(r.near[i])) return false;
    }
    return true;
}
static bool meetsAChange(Vec lo, Vec hi)
{
    for (uint32_t i = 0; i < g_changed.n; i++) if (boxesMeet(lo, hi, g_changed[i].lo, g_changed[i].hi)) return true;
    return false;
}

/* the batch: a few bodies per index */
static void lookAt(void*, uint32_t index)
{
    const uint32_t from = index * s_chunk, to = from + s_chunk < s_look.n ? from + s_chunk : s_look.n;
    uint32_t touched[kTouched];
    for (uint32_t k = from; k < to; k++) {
        Look& l = s_look[k];
        Rec& r = *l.item->rec;
        l.q.touched = g_on.sleep ? touched : 0; l.q.touchedRoom = kTouched;
        g_host->narrow(&l.q);
        r.valid = false; r.nearCount = 0;
        if (l.q.declined || l.q.status || !g_on.sleep || l.q.touchedCount > kTouched) continue;
        if (r.nearRoom < l.q.touchedCount) {
            const uint32_t room = l.q.touchedCount + 16;
            free((void*)r.near);
            r.near = (Near*)malloc(room * sizeof(Near));
            r.nearRoom = r.near ? room : 0;
            if (!r.near) continue;
        }
        for (uint32_t i = 0; i < l.q.touchedCount; i++) noteNear(r.near[i], touched[i]);
        r.nearCount = l.q.touchedCount;
        r.valid = true;
    }
}

/* a new contact is only taken with numbers the solver can use */
static bool goodContact(const uint8_t* k)
{
    for (uint32_t o = 0x10; o < 0x30; o += 4) if ((o & 15) != 12 && !(__builtin_fabsf(beFloat(k + o)) < 1.0e18f && __builtin_fabsf(beFloat(k + 0x50 + o)) < 1.0e18f)) return false;
    float n2 = 0;
    for (uint32_t o = 0xA0; o < 0xAC; o += 4) { const float f = beFloat(k + o); n2 += f * f; }
    return n2 > 1.0e-6f && n2 < 1.0e6f && __builtin_fabsf(beFloat(k + 0xC4)) < 1.0e18f;
}

static void dropOld()                                      /* records of bodies that are gone give their memory back */
{
    for (uint32_t i = 0; i < s_recs.size; i++) {
        Rec& r = s_recs.at[i];
        if (!r.key || !r.near || s_call - r.seen < 2048) continue;
        free((void*)r.near);
        r.near = 0; r.nearRoom = r.nearCount = 0; r.valid = false;
    }
}

}   /* namespace */

void step_forget() { g_changedAll = true; }

bool step_run(ppu_context* c)
{
    if (__atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQUIRE)) return false;
    const Addr physics = argInt(c, 3), data = load32((Addr)c->gpr[2] - 0x7944);
    if (load32(load32(data - 0x7FD0)) != kBodyOrder || load32(load32(data - 0x7FC0)) != kShapeOrder) {
        g_changedAll = true;
        __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
        return false;
    }
    const uint64_t lr = c->lr;
    s_call++;
    { static uint32_t seen; g_counts.gameCalls += s_gameCalls - seen; seen = s_gameCalls; }
    count_frame();

    /* 1. the bodies in the game's order, as they are now */
    s_order.clear(); s_items.clear(); s_shapes.clear(); s_look.clear(); s_fast.clear(); s_woken.clear(); s_empty.clear();
    for (uint32_t k = 5; k <= 7; k++)
        for (Addr b = load32(physics + 0x90 + 8 * k); b && s_order.n < 0x10000u; b = load32(b + 0x58)) s_order.push(BodyKey{b, kindOf(b), load32(b)});
    const uint32_t n = s_order.n;
    {
        static uint64_t *awake, *asleep;              /* pc_stats.h: the game's lists 7 and 6 as they are */
        if (!awake) {
            awake = pc_stat_slot("Physics", "bodies awake", "loose bodies that are moving", PC_STAT_LEVEL);
            asleep = pc_stat_slot("Physics", "bodies asleep", "loose bodies at rest", PC_STAT_LEVEL);
        }
        uint32_t in[2] = { 0, 0 };
        for (uint32_t k = 6; k <= 7; k++)
            for (Addr b = load32(physics + 0x90 + 8 * k); b && in[k - 6] < 0x10000u; b = load32(b + 0x58)) in[k - 6]++;
        pc_stat_set(asleep, in[0]); pc_stat_set(awake, in[1]);
    }
    { GameSort<BodyKey, BodyOrder> sort{s_order.at, BodyOrder{}}; sort.sort(0, n, n); }
    s_recs.sweep(n, [](const Rec& r) { return s_call - r.seen < 2048; }, [](Rec& r) { free((void*)r.near); });
    s_recs.reserveMore(n);
    s_items.reserve(n);
    const Vec loStart = ps3Flush(loadVec(load32(data - 0x7FC8))), hiStart = ps3Flush(loadVec(load32(data - 0x7FC4)));
    bool latch = false;
    for (uint32_t i = 0; i < n; i++) {
        if (i + 1 < n) { prefetch(s_order[i + 1].body); prefetch(s_order[i + 1].body + 0x40); }
        Item& it = s_items.push();
        it.body = s_order[i].body; it.looked = 0; it.turn = false;
        readBody(it, latch, loStart, hiStart);
        it.rec = s_recs.add(it.body);
        it.rec->seen = s_call;
    }

    /* 2. who is looked at */
    if (g_changed.n > 4096) g_changedAll = true;           /* (a piece of the world came or went) */
    uint32_t looks = 0, neighbours = 0;
    const uint32_t now = ticksNow();
    for (uint32_t i = 0; i < n; i++) {
        Item& it = s_items[i];
        Rec& r = *it.rec;
        if (!it.count) { r.valid = false; if (load32(it.body + 0x7C)) s_empty.push(it.body); continue; }
        bool look = !g_on.sleep || g_changedAll || !r.valid || r.own != it.own || r.stamp != load32(it.body + 0x60) || r.linger;
        if (!look) {
            neighbours += r.nearCount;
            look = meetsAChange(it.out.lo, it.out.hi) || !sameSurroundings(r);
        }
        if (!look && (g_on.seconds ? !waitsStill(r.due, now, kTurnMost) : !r.again--)) { look = true; it.turn = true; }
        if (look) it.looked = ++looks;
    }
    g_changed.clear();
    g_changedAll = false;
    g_counts.steps++; g_counts.bodies += n; g_counts.looked += looks; g_counts.kept += n - looks; g_counts.neighbours += neighbours;
    if ((s_call & 4095) == 0) dropOld();

    if (looks || s_fast.n || s_empty.n) {
        StackFrame frame(c, 0x2B0 - 0x70 + ((4 * s_fast.n + 15) & ~15u) + 0x1400 + 0x20);   /* the game's frame, then the lists 0x4B7AC4 gets */
        const Addr sp = (Addr)c->gpr[1];
        /* a body with no shape left has no pairs */
        for (uint32_t i = 0; i < s_empty.n; i++)
            for (Addr pairs; (pairs = load32(s_empty[i] + 0x7C)) != 0;) {
                const Addr other = load32(pairs + 4);
                islands_touched(other);
                c->gpr[3] = physics; c->gpr[4] = load32(pairs);
                callGame(c, kFreePair, 0x004B95E4);
                if (g_on.sleep && load32(other + 4) == 6) {        /* (the game left it asleep: what it lay on is gone) */
                    c->gpr[3] = other;
                    callGame(c, kRelease, 0x004B7FA8);
                    g_counts.wokenAlone++;
                }
            }
        /* 3. the order, as the looks and the game's functions read it: a pair belongs to the body that comes first */
        uint32_t index = 0;
        for (uint32_t i = 0; i < n; i++) {
            const Item& it = s_items[i];
            store32(it.body + 0x64, index);
            for (Addr part = load32(it.body + 0x50); part; part = load32(part + 0x54)) store32(part + 0xC, index);
            if (it.count) index++;
        }
        /* 4. the looks: records in host memory, one batch */
        s_look.reserve(looks); s_look.n = looks;
        s_shapesBe.reserve(s_shapes.n); s_shapesBe.n = s_shapes.n;
        s_contacts.reserve(looks * kMostContacts * kContactBytes);
        s_contactsUsed = 0;
        for (uint32_t i = 0; i < n; i++) {
            Item& it = s_items[i];
            if (!it.looked) continue;
            Look& l = s_look[it.looked - 1];
            uint32_t* const shapes = s_shapes.at + it.first;
            sortAddresses(shapes, it.count);
            for (uint32_t k = 0; k < it.count; k++) s_shapesBe[it.first + k] = __builtin_bswap32(shapes[k]);
            uint32_t w[29];
            makeRecord(physics, it.body, (int32_t)load32(it.body + 0x64), it.out, it.count, shapeHash(shapes, it.count, it.body), w);
            memset(l.record, 0, sizeof l.record);
            for (uint32_t k = 0; k < 29; k++) swapInto(l.record + 4 * k, w[k]);
            l.record[0x58] = it.latch ? 1 : 0; l.record[0x59] = l.record[0x5A] = l.record[0x5B] = 0;
            l.item = &it;
            l.q.record = l.record;
            l.q.shapes = (const uint8_t*)(s_shapesBe.at + it.first); l.q.nshapes = it.count;
            l.q.program = load32(it.body + 0xC); l.q.programBytes = w[26];
            l.q.contacts = s_contacts.at; l.q.contactsUsed = &s_contactsUsed; l.q.contactsRoom = looks * kMostContacts * kContactBytes;
        }
        uint32_t batch = 0, tasks = 0;
        if (looks) {
            const uint32_t helpers = g_host->threads();
            s_chunk = 1 + looks / (8 * (helpers + 1));     /* (few indices a thread: each is a handful of bodies) */
            tasks = (looks + s_chunk - 1) / s_chunk;
            if (s_fast.n && helpers) batch = g_host->begin(lookAt, 0, tasks);
        }
        /* fast shapes that moved: the game's swept queries, while the looks run; their contacts at sp+0x74 */
        store32(sp + 0x74, 0);
        if (s_fast.n) {
            const Addr fast = sp + 0x2B0, wokenList = fast + 4 * s_fast.n;
            storeMany(fast, s_fast.at, s_fast.n);
            store32(sp + 0x94, fast); store32(sp + 0x98, s_fast.n); store32(sp + 0x9C, 5); store32(sp + 0xA0, s_fast.n);
            store32(sp + 0x84, wokenList); store32(sp + 0x88, 0); store32(sp + 0x8C, 5); store32(sp + 0x90, 0x500);
            c->gpr[3] = physics; c->gpr[4] = sp + 0x94; c->gpr[5] = sp + 0x74; c->gpr[6] = sp + 0x84;
            callGame(c, kAfterKicks, 0x004B9628);
            for (uint32_t i = 0, m = load32(sp + 0x88); i < m && i < 0x500; i++) s_woken.push(load32(wokenList + 4 * i));
        }
        if (batch) g_host->end(batch); else if (tasks) g_host->run(lookAt, 0, tasks);

        /* 5. what was found, in the game's order */
        auto wake = [&](Addr body) {
            if (load8(body + 0x79)) return;
            store8(body + 0x79, 1);
            s_woken.push(body);
        };
        const Addr allocator = load32(data - 0x8000);
        bool sweeps = false;
        for (uint32_t i = 0; i < looks; i++) sweeps |= s_look[i].q.declined || s_look[i].q.status;
        if (sweeps) {
            c->gpr[3] = allocator;
            callGame(c, kPushBlock, 0x004B9634);
            store32(sp + 0xA8, 0); store32(sp + 0xAC, 5); store32(sp + 0xB0, 0xFFFFFFFFu); store32(sp + 0xA4, 0);
        }
        store32(sp + 0x70, 0); store32(sp + 0x78, 0);
        for (uint32_t i = 0; i < n; i++) {
            Item& it = s_items[i];
            if (!it.count || (!it.looked && !load32(sp + 0x74))) continue;
            const Addr body = it.body;
            /* the fast shapes' contacts of this body's pairs move to sp+0x70 */
            for (Addr prev = 0, cur = load32(sp + 0x74); cur;) {
                const Addr a = load32(load32(cur) + 4), b = load32(load32(cur + 0x50) + 4);
                if (a != body && b != body) { prev = cur; cur = load32(cur + 0xF0); continue; }
                const Addr at = prev ? prev + 0xF0 : sp + 0x74;
                store32(at, load32(cur + 0xF0));
                store32(cur + 0xF0, 0);
                moveIterators(c, cur + 0xF0, at);
                store32(cur + 0xF0, load32(sp + 0x70));
                store32(sp + 0x70, cur);
                cur = load32(at);
            }
            if (!it.looked) { freeContacts(physics, sp + 0x70); clearList(c, sp + 0x70); continue; }

            Look& l = s_look[it.looked - 1];
            Rec& r = *it.rec;
            uint32_t stamp = l.q.stamp, count = l.q.count;
            const uint8_t* found = s_contacts.at + l.q.firstContact;
            if (l.q.declined || l.q.status) {              /* more contacts than the look holds: the game's sweep */
                g_counts.sweeps++;
                if ((int32_t)load32(sp + 0xB0) <= 0) {
                    store32(sp + 0x18C, 0); store32(sp + 0xB0, 0x80); store32(sp + 0x188, 1);
                    store32(sp + 0x194, 0x8000); store32(sp + 0x198, 0x10); store32(sp + 0x190, allocator);
                    c->gpr[3] = allocator; c->gpr[4] = sp + 0x194;
                    callMethod(c, method(allocator, 0), 0x004B9D98);
                    store32(sp + 0xA4, (uint32_t)c->gpr[3]);
                }
                c->gpr[3] = sp + 0xA4; c->gpr[4] = 0;
                callGame(c, kResize80, 0x004B970C);
                store32(sp + 0x78, 0);
                storeVecWords(sp + 0xC0, zero());
                c->gpr[3] = physics; c->gpr[4] = body; c->gpr[5] = sp + 0xC4; c->gpr[6] = sp + 0xA4;
                callGame(c, kSweep, 0x004B972C);
                clearList(c, sp + 0x78);
                stamp = load32(sp + 0xC4);
                count = load32(sp + 0xA8) & 0xFFFFu;
                found = vm_base + load32(sp + 0xA4);
            }
            const bool same = load32(body + 0x60) == stamp;
            r.own = it.own; r.stamp = stamp; r.lo = it.out.lo; r.hi = it.out.hi;
            r.linger = same ? (r.linger ? r.linger - 1 : 0) : 2;
            r.again = (uint16_t)(64 + ((body >> 4) & 31));
            r.due = turnOf(body, now);
            if (same) { freeContacts(physics, sp + 0x70); clearList(c, sp + 0x70); continue; }
            if (it.turn) g_counts.missedWakes++;
            g_counts.changedStamps++;
            store32(body + 0x60, stamp);
            wake(body);
            islands_touched(body);
            for (Addr at = body + 0x7C;;) {                /* the contacts of pairs with bodies that come after this one: made anew */
                const Addr node = load32(at);
                if (!node) break;
                at = node + 8;
                if ((int32_t)load32(load32(node + 4) + 0x64) >= (int32_t)load32(body + 0x64)) freeContacts(physics, load32(node));
            }
            /* a fast shape's contact stands for the one the look found between the same two */
            const uint32_t contacts = count < 0x400 ? count : 0x400;
            static uint8_t s_drop[0x400];
            for (uint32_t k = 0; k < contacts; k++) s_drop[k] = beWord(found + 256 * k + 0xEC) == 0;
            if (Addr node = load32(sp + 0x70)) {
                for (uint32_t k = 0; k < contacts; k++) {
                    const uint32_t key = beWord(found + 256 * k + 0xC), other = beWord(found + 256 * k + 0x5C);
                    for (Addr m = load32(sp + 0x70); m; m = load32(m + 0xF0)) {
                        const uint32_t mk = load32(m + 0xC), mo = load32(m + 0x5C);
                        if ((mk == key || key == mo) && other == mo) { s_drop[k] = 1; break; }
                    }
                }
                while (node) {
                    store32(sp + 0x70, load32(node + 0xF0));
                    store32(node + 0xF0, 0);
                    c->gpr[3] = physics; c->gpr[4] = node;
                    callGame(c, kApplyPair, 0x004B98CC);
                    node = load32(sp + 0x70);
                }
            }
            /* the new ones into the game's contacts, linked to their pairs */
            for (uint32_t k = 0; k < contacts; k++) {
                const uint8_t* rec = found + 256 * k;
                if (s_drop[k] || !goodContact(rec)) continue;
                Addr node = load32(physics + 0x20);
                if (!node) {
                    if (!load32(physics + 0xC)) break;
                    c->gpr[3] = physics;
                    callGame(c, kGrowPool, 0x004B9970);
                    if (!(node = load32(physics + 0x20))) break;
                }
                store32(physics + 0x3C, load32(physics + 0x3C) + 1);
                store32(physics + 0x20, load32(node));
                uint32_t copy[61];
                for (int q = 0; q < 61; q++) copy[q] = beWord(rec + 4 * q);
                storeMany(node, copy, 61);
                c->gpr[3] = physics; c->gpr[4] = node;
                callGame(c, kApplyPair, 0x004B9924);
                g_counts.contactsNew++;
            }
            /* the body's pairs: hashed again, the empty and the finished ones freed (an iterator {where, next} at sp+0x7C on
             * the game's list of them: the frees move it) */
            const Addr walkers = load32(data - 0x7FFC), at0 = sp + 0x7C;
            store32(at0, body + 0x7C);
            const Addr first = load32(walkers);
            store32(walkers, at0);
            store32(at0 + 4, first);
            for (Addr at = body + 0x7C;;) {
                const Addr node = load32(at);
                store32(at0, node + 8);
                if (!node) break;
                const Addr other = load32(node + 4);
                if ((int32_t)load32(other + 0x64) < (int32_t)load32(body + 0x64)) { at = node + 8; continue; }
                wake(other);
                islands_touched(other);
                const Addr pair = load32(node);
                rehashPair(c, pair);
                if (!load32(pair)) { c->gpr[3] = physics; c->gpr[4] = pair; callGame(c, kFreePair, 0x004B9CFC); }
                else if (load8(pair + 0x1C)) freeContacts(physics, pair);
                at = load32(at0);
            }
            const Addr list = load32(load32((Addr)c->gpr[2] - 0x7AAC) - 0x7FFC);
            if (Addr e = load32(list)) {
                if (e == at0) store32(list, load32(at0 + 4));
                else
                    for (Addr link = e + 4; (e = load32(link)) != 0; link = e + 4)
                        if (e == at0) { store32(link, load32(at0 + 4)); break; }
            }
            clearList(c, sp + 0x70);
        }
        if (sweeps) {
            c->gpr[3] = sp + 0xA4; callGame(c, kFreeArray, 0x004B9AB0);
            c->gpr[3] = allocator; callGame(c, kPopBlock, 0x004B9ABC);
        }

        /* 6. no order outside of the step; the bodies whose contacts changed are told */
        for (uint32_t i = 0; i < n; i++) {
            store32(s_items[i].body + 0x64, 0x7FFFFFFFu);
            for (Addr part = load32(s_items[i].body + 0x50); part; part = load32(part + 0x54)) store32(part + 0xC, 0x7FFFFFFFu);
        }
        for (uint32_t i = 0; i < s_woken.n; i++) {
            const Addr body = s_woken[i];
            store8(body + 0x79, 0);
            const Addr node = load32(load32(body) + 0x24);
            c->gpr[3] = node;
            callMethod(c, method(node, 0xD4), 0x004B9B90);
        }
        clearList(c, sp + 0x74);
    }
    c->lr = lr;
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
    return true;
}

}   /* namespace phys */
}   /* namespace game */
