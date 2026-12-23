/* Row 87 PS3_PC_WALKPREPARE: what the walkers' jobs (job 200) are given besides the people: the things in their way, and the jobs.
 *
 * gatherObstacles (0x277F3C, 0x1D9C80, 0x1DD4D0): each thing in the nav world (~14 in a crowd: cars, crates) adds its outline seen from
 *   above, a record of 128 bytes and its corners. The PS3 works every outline out again in every frame (0x28CC30: all faces of the thing's
 *   mesh, their edges, the corners through its matrix). An outline depends on the thing's mesh and place alone, so here it is kept and
 *   copied while both are the same; only what moved is worked out again, by the game's 0x28CC30.
 *   0x1DD4D0 then gives the records the thing's movement in the next half second. Its loop never goes on to the next record, so the PS3
 *   works out the first one's as often as there are records and leaves the others at none: here it is done once, with the same result.
 * kickWalkers (0x352758): the jobs' descriptions in one go and one wake-up of the job manager for all of them, not one each. */
#include <stdio.h>

#include "characters_s4a.h"
#include "containers.h"
#include "host_array.h"
#include "nan_check.h"
#include "scene_nodes.h"
#include "walk_prepare.h"

namespace game {
namespace {

enum : uint32_t { kCount = 0x1C4, kFirst = 0x1C8, kLast = 0x1CC, kEnd = 0x1D4 };         /* the manager's list of records */
enum : uint32_t { kNext = 0x34, kAhead = 0x38, kMove = 0x40, kThing = 0x24, kPoints = 0x2C, kRecordBytes = 0x80 };
const Addr kThings = 0x00A78594, kRingAt = 0x009AB9B4, kCodeAt = 0x009AB9A0;

struct Counts { uint64_t frames, things, kept, records, jobs, wakes; } s_n;

PC_INLINE void gameFunction(ppu_context* c, uint32_t code, Addr self, uint32_t returnAddress)
{
    c->gpr[3] = self;
    call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
}

struct Outline {
    Addr thing;                                                  /* 0: free */
    uint32_t mesh[8], handle, meshAt;
    Mat4 world;
    uint32_t records;
    Array<uint32_t> words;                                       /* the records as they were added, one after the other */
};
enum { kKept = 128 };
Outline* s_kept;                                                 /* made at the first use, never freed: the module has no atexit for its arrays */

struct Seen { uint32_t mesh[8], handle, meshAt; Mat4 world; };
void look(Addr thing, Seen* s)
{
    s->meshAt = load32(thing + 0x14) + 0xB0;
    for (uint32_t k = 0; k < 8; k++) s->mesh[k] = load32(s->meshAt + 4 * k);
    s->handle = load32(thing + 0x100);
    s->world = loadMat4(thing + 0xB0);
}
bool same(const Outline& o, Addr thing, const Seen& s)
{
    return o.thing == thing && o.handle == s.handle && o.meshAt == s.meshAt && !memcmp(o.mesh, s.mesh, sizeof s.mesh) && !memcmp(&o.world, &s.world, sizeof s.world);
}
/* the kept records at the end of the list; their corners' address and the link from the one before are this frame's */
void addKept(Addr m, const Outline& o)
{
    const uint32_t bytes = 4 * o.words.size();
    if (!bytes) return;
    const Addr at = load32(m + kEnd);
    storeWords(at, o.words.data(), o.words.size());
    if (load32(m + kFirst)) { const Addr last = load32(m + kLast); store32(last + kNext, at - last); }
    else store32(m + kFirst, at);
    Addr record = at;
    for (uint32_t k = 0; k < o.records; k++) {
        store32(record + kPoints, record + kRecordBytes);
        if (k + 1 < o.records) record += load32(record + kNext);
    }
    store32(m + kLast, record);
    store32(m + kCount, load32(m + kCount) + o.records);
    store32(m + kEnd, at + bytes);
}
void keep(Addr m, Addr thing, const Seen& s, Addr from, uint32_t before, Outline* o)
{
    o->thing = thing;
    o->handle = s.handle;
    o->meshAt = s.meshAt;
    memcpy(o->mesh, s.mesh, sizeof s.mesh);
    o->world = s.world;
    o->records = load32(m + kCount) - before;
    const uint32_t words = (load32(m + kEnd) - from) / 4;
    o->words.resize(words);
    for (uint32_t k = 0; k < words; k++) o->words[k] = load32(from + 4 * k);
}

/* where the first thing goes in half a second, in its own space */
void moveFirst(ppu_context* c, Addr m)
{
    const Addr record = load32(m + kFirst);
    if ((int32_t)load32(m + kCount) <= 0 || !record) return;
    storeFloat(record + kAhead, 0.5f);
    c->gpr[4] = load32(record + kThing);
    gameFunction(c, 0x004E84D4, kThings, 0x001DD5B8);
    const Addr entry = (Addr)c->gpr[3], thing = entry ? load32(entry + 4) : 0;
    if (!thing) { storeMat4(record + kMove, identity()); return; }                       /* (the PS3 reads address 0xB0) */
    StackFrame f(c, 64);
    const Method where = method(thing, 0x58);
    c->gpr[3] = f.room();
    c->gpr[4] = thing;
    c->fpr[1] = 0.5;
    c->gpr[6] = (uint64_t)(int64_t)-1;
    call(c, where, 0x001DD614);
    const Mat4 move = compose(loadMat4(f.room()), inverse(loadMat4(thing + 0xB0)));
    const Vec sum = add(add(move.x, move.y), add(move.z, move.pos));
    storeMat4(record + kMove, _mm_movemask_ps(_mm_cmpeq_ps(sub(sum, sum), zero())) == 15 ? move : identity());
    nanVecs(kS4aPrepareGroup, "gatherObstacles", "movement", record + kMove, 4);
}

PC_INLINE void store64(Addr a, uint64_t v) { store32(a, (uint32_t)(v >> 32)); store32(a + 4, (uint32_t)v); }

}   /* namespace */

void gatherObstacles(ppu_context* c, Addr m)
{
    const Addr world = load32(0x009A61D4);
    s_n.frames++;
    if (!s_kept && !(s_kept = (Outline*)calloc(kKept, sizeof(Outline)))) abort();              /* (zero bytes: free, no words) */
    for (uint32_t i = 0; (int32_t)i < (int32_t)load32(world + 0x1C8); i++) {
        const Addr thing = load32(load32(load32(world + 0x1B8) + 4 * i) + 4);
        const Method outline = method(thing, 0xAC);
        s_n.things++;
        const bool usual = outline.code == 0x0028D448;           /* -> 0x28CC30 */
        Outline& o = s_kept[(thing >> 4) * 2654435761u >> 25];
        static_assert(kKept == 1 << 7, "25 = 32 - 7");
        Seen s;
        if (usual) {
            look(thing, &s);
            if (same(o, thing, s)) { addKept(m, o); s_n.kept++; continue; }
        }
        const Addr from = load32(m + kEnd);
        const uint32_t before = load32(m + kCount);
        c->gpr[3] = thing;
        c->gpr[4] = m;
        call(c, outline, 0x00277FAC);
        if (usual) keep(m, thing, s, from, before, &o);
    }
    s_n.records += load32(m + kCount);
    moveFirst(c, m);
}

/* The descriptions d (48 bytes each: +0 people, +0x10 the outlines' bytes) -> jobs; fences: what the finish waits for */
void kickWalkers(ppu_context* c, Addr jobs, uint32_t count, Addr people, Addr outlines, Addr fences)
{
    if (!count) return;
    const Addr ring = load32(load32(kRingAt)), pair = load32(kCodeAt), code = load32(pair);
    const uint32_t kb = (load32(code + 0x14) + load32(code + 0x18) + 0x3FFu) >> 10;       /* 0x54D598 */
    for (uint32_t i = 0; i < count; i++) {
        const Addr d = jobs + 48 * i;
        const uint32_t bytes = load32(d + 0x10), pieces = bytes ? (bytes + 0x3FFFu) >> 14 : 0;
        const uint32_t inputs = (2 + pieces + 1) & ~1u;
        /* (the PS3 asks for 160 bytes always: room for 2 pieces of outlines) */
        c->gpr[3] = ring;
        c->gpr[4] = 0x80 + 8 * inputs > 0xA0 ? (0x80 + 8 * inputs + 0x7F) & ~0x7Fu : 0xA0;
        c->gpr[5] = 0x80;
        if (!ring_buffer_alloc(c)) gameFunction(c, 0x0038ACAC, ring, 0x003527BC);         /* full: the game waits for room */
        const Addr job = (Addr)c->gpr[3], list = job + 0x80;
        const auto input = [&](uint32_t k, uint32_t size, Addr at) { store32(list + 8 * k, size); store32(list + 8 * k + 4, at); };
        input(0, 0x30, d);
        input(1, (4 * load32(d) + 15) & ~15u, people);
        for (uint32_t k = 0; k < pieces; k++) input(2 + k, k + 1 < pieces ? 0x4000 : bytes - 0x4000 * k, outlines + 0x4000 * k);
        if (pieces & 1) input(2 + pieces, 0, 0);
        const uint32_t room = 0xF8 - (kb + 0x31);                /* KB of its local store that are left for the inputs */
        store32(d + 0x20, room << 10);
        store64(job + 0x00, (uint64_t)kb << 16 | 0x20010000100ull);
        store64(job + 0x08, (uint64_t)(kb + 0x10) << 24 | 0x22000210100ull);
        store64(job + 0x10, (uint64_t)(kb + 0x31) << 24 | 0x24000000100ull | (uint64_t)room << 16);
        store64(job + 0x18, (uint64_t)code | 0x200000000000ull | 0x840000000000ull | (uint64_t)load32(pair + 4) << 46);
        store64(job + 0x20, (uint64_t)inputs << 49 | 0xC42000000000ull | list);
        store64(job + 0x28, 0x44000000000ull);
        store64(job + 0x30, 0x60000000007ull);
        store64(job + 0x38, 0xA0000000000ull);
        c->gpr[3] = fences + 4 * i;                              /* the token's bytes are the fence's */
        c->gpr[4] = ring;
        c->gpr[5] = 9;
        c->gpr[6] = 0x40000100000000ull | job;
        gcm_command_alloc(c);
    }
    gameFunction(c, 0x0038AC78, ring, 0x0035292C);
    s_n.jobs += count;
    s_n.wakes++;
}

void s4a_walk_jobs_report()
{
    if (s_n.frames)
        fprintf(stderr, "[s4a] walkers' obstacles (PS3_PC_WALKPREPARE): %llu frames, %llu things, %llu outlines kept, %llu worked out by the game, %llu records; %llu jobs, %llu wake-ups\n",
                (unsigned long long)s_n.frames, (unsigned long long)s_n.things, (unsigned long long)s_n.kept, (unsigned long long)(s_n.things - s_n.kept), (unsigned long long)s_n.records,
                (unsigned long long)s_n.jobs, (unsigned long long)s_n.wakes);
}

}   /* namespace game */
