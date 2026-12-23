/* The world's spatial service, the game's side (space_world.h says what it is).
 *
 * The ground. The PS3 keeps its ground meshes in plain lists: the world's (0xA784F0 +0x21C: a record per mesh, the
 * regions one after another) and one per layer of a nav object (handles). A question walks a list: box test of each mesh,
 * then the polygon and its height for the ones that hold the point. The lists change when the game streams (0x27C2E4 adds
 * a mesh, 0x279BFC empties the world, a removed one leaves a 0 behind), the boxes when a mesh's update 0x289990 runs (3 a
 * frame: moving platforms). So a list's grid is kept for as long as
 *   - no mesh was added or the world emptied since (s_epoch), and
 *   - the list's words are the ones it was made from (compared each question: a memcmp; a long list once a game tick);
 * a mesh that 0x289990 moved is put aside in it (BoxGrid::moved) and asked by every question until the grid is made anew.
 * Should anything else ever move a box, a look at four meshes of each list a tick finds it (counted, told once).
 * The grid only leaves meshes out; the game's own test is made on the rest in the list's order, so the answer is the
 * same mesh.
 *
 * The cover part of the characters' update (0x1DDFA4): 0x1DD7F0, once a frame for all characters.
 *   each character's state (+0x7CC): -1 on the way with no place in a group, 0 near enough to join, 1 wants a place around
 *   his target (+0x7D4), 2 has one (+0x7E0); by target, the ones who want a place look on rings around where they are
 *   (75, 175 .. 475 units, a place every 2 pi / count) for the first that keeps 125 units from the target's body and the
 *   others' places and that the target's side can see; then pairs swap places while that shortens the ways.
 *   Here: the members' positions are read once, the pairs' work is on arrays; the look into the world (space_contact.cpp,
 *   space_sight.cpp) is made last, for places that passed all other tests. One who found nothing does not look again
 *   before his next update. */
#include <stdio.h>
#include <stdlib.h>

#include "space_world.h"
#include "space_queries.h"
#include "scene_nodes.h"
#include "trail.h"
#include "ps3emu/ppu_hooks.h"
#include "ps3emu/ps3_module.h"

/* The world clock is another part of the engine (inf2_worldclock.c); the game module reaches it only through the import
 * list of ps3_module.h. Whoever adds F(wc_on) F(wc_tier) F(wc_serial) there defines PS3_MODULE_HAS_WORLDCLOCK beside it;
 * until then nothing is kept over an update: every question is answered every frame, as without the clock. */
#ifdef PS3_MODULE_HAS_WORLDCLOCK
#include "../../engine/libs/game/inf2_worldclock.h"
#endif

namespace game {
namespace {

using namespace ground;
using space::KeepLink;
using space::callGame;

const Addr kTicksAt = 0x00A2C504;                /* the game clock's ticks (1440 a second) */
const Addr kGroupSerialAt = 0x00A76400 + 0x2A0;  /* [0x9A61B8] + 672: the next number for one who sets out */
const float kPerTick = 1.0f / 1440.0f;
const float kHex = 0.8660254f;                   /* 0x9A856C / 0x9A87D0 */
const uint32_t kKeptTicks = 192;                 /* the slowest tier's update (1/7.5 s): nothing is kept longer */
enum : uint32_t {
    kFnGround = 0x0027C6D8, kFnNearGoal = 0x001DC330, kFnReached = 0x001DC884, kFnPlaces = 0x001DD7F0, kFnAdded = 0x0027C2E4,
    kFnEmptied = 0x00279BFC, kFnMeshMoves = 0x00289990, kFnSetMode = 0x001DABF0, kFnQueryOf = 0x00269774, kFnGroundUnder = 0x00280F18,
    kFnWayTo = 0x001DBA0C, kFnSees = 0x00278800, kFnOnPath = 0x00266898, kFnSweep = 0x00285CC4,
};

struct Settings { bool read, on[kSpaceSwitches], check, stats; } s_set;
bool isOn(const char* name) { const char* e = getenv(name); return !(e && e[0] == '0' && !e[1]); }
void readSettings()
{
    static const char* const names[kSpaceSwitches] = {"PS3_PC_SPACE_GROUND", "PS3_PC_SPACE_COVER", "PS3_PC_SPACE_TARGETS", "PS3_PC_SPACE_FILTER", "PS3_PC_SPACE_KEEP",
                                                       "PS3_PC_SPACE_CONTACT", "PS3_PC_SPACE_SIGHT"};
    const bool all = isOn("PS3_PC_SPACE");
    for (int k = 0; k < kSpaceSwitches; k++) {
        s_set.on[k] = all && isOn(names[k]);
        if (!s_set.on[k]) fprintf(stderr, "[space] %s is off: the code before it runs\n", names[k]);
    }
    const char* e = getenv("PS3_PC_SPACE_CHECK");
    s_set.check = e && *e && *e != '0';
    e = getenv("PS3_PC_SPACE_STATS");
    s_set.stats = e && *e && *e != '0';
    if (s_set.check) s_set.on[kSpaceKeep] = false;
    s_set.read = true;
}

struct Counts {
    uint64_t frames, asked, inLists, looked, held, made, movedAside, caught, characters, goals, goalsAgain, goalsKept, searches, searchesKept, places, worldLooks;
} s_n;

/* ==== the ground's lists ========================================================================================== */

uint32_t s_epoch = 1;                            /* a mesh was added or the world emptied (any thread) */
enum : uint32_t { kMoveLog = 256 };
Addr s_moved[kMoveLog];                          /* the last meshes that moved (main thread) */
uint32_t s_moves;

struct MeshList {
    Addr array;
    int32_t n;
    bool handles, grid;                          /* grid: the cells are good (else no memory: ask each one) */
    uint32_t epoch, moves, tick, look, sinceCompared;
    BoxGrid cells;
    Grown<uint8_t> words;                        /* the list as it was, raw */
    Grown<Addr> mesh;
    Grown<FlatBox> box;
    Grown<uint32_t> byMesh;                      /* mesh -> its entries, open addressing (an entry's number + 1) */
    uint32_t byMeshMask;
};
Grown<MeshList*> s_lists;                        /* one per list in use; one not asked for 20 s of game time is used again */
uint32_t s_listCount;
MeshList* s_listAt[64];

PC_INLINE Addr meshOfWord(uint32_t word, bool handles)
{
    if (handles) return word == 0xFFFFFFFFu ? 0 : load32(recordOf(kPool, word) + 4);
    return word ? load32(word + 4) : 0;
}
FlatBox flatBox(Addr mesh)
{
    if (!mesh) return FlatBox{1, 0, 1, 0};       /* holds nothing */
    Vec lo, hi;
    boxOf(mesh, true, &lo, &hi);
    return FlatBox{first(lo), first(hi), first(lane<2>(lo)), first(lane<2>(hi))};
}

void makeList(MeshList& l, uint32_t epoch, uint32_t tick)
{
    const uint32_t n = (uint32_t)l.n;
    l.epoch = epoch; l.moves = s_moves; l.tick = tick; l.look = 0; l.sinceCompared = 0; l.grid = false;
    s_n.made++;
    uint32_t size = 16;
    while (size < 2 * n) size *= 2;
    if (!l.words.reserve(4 * n) || !l.mesh.reserve(n) || !l.box.reserve(n) || !l.byMesh.reserve(size)) { l.n = -1; return; }
    memcpy(l.words.at, vm_base + l.array, 4 * n);
    memset(l.byMesh.at, 0, 4 * size);
    l.byMeshMask = size - 1;
    for (uint32_t j = 0; j < n; j++) {
        uint32_t word;
        memcpy(&word, l.words.at + 4 * j, 4);
        const Addr mesh = meshOfWord(__builtin_bswap32(word), l.handles);
        l.mesh[j] = mesh;
        l.box[j] = flatBox(mesh);
        if (!mesh) continue;
        uint32_t k = (mesh >> 4) * 2654435761u >> 8 & l.byMeshMask;
        while (l.byMesh[k]) k = (k + 1) & l.byMeshMask;
        l.byMesh[k] = j + 1;
    }
    l.grid = l.cells.make(l.box.at, n);
}
bool sameBox(const FlatBox& a, const FlatBox& b) { return !memcmp(&a, &b, sizeof a); }

void bringUp(MeshList& l, uint32_t tick)         /* the list as it is now */
{
    const uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    const uint32_t n = (uint32_t)l.n;
    if (l.epoch != epoch) { makeList(l, epoch, tick); return; }
    if (n <= 256 || l.tick != tick || ++l.sinceCompared >= 64) {
        l.sinceCompared = 0;
        if (memcmp(l.words.at, vm_base + l.array, 4 * n)) { makeList(l, epoch, tick); return; }
    }
    if (l.moves != s_moves) {
        const uint32_t behind = s_moves - l.moves;
        l.moves = s_moves;
        if (behind > kMoveLog) {                 /* too long ago: look at all of them */
            for (uint32_t j = 0; j < n; j++) if (!sameBox(l.box[j], flatBox(l.mesh[j]))) { l.cells.moved(j); s_n.movedAside++; }
        } else for (uint32_t m = s_moves - behind; m != s_moves; m++) {
            const Addr mesh = s_moved[m % kMoveLog];
            for (uint32_t k = (mesh >> 4) * 2654435761u >> 8 & l.byMeshMask; l.byMesh[k]; k = (k + 1) & l.byMeshMask) {
                const uint32_t j = l.byMesh[k] - 1;
                if (l.mesh[j] == mesh && !sameBox(l.box[j], flatBox(mesh))) { l.cells.moved(j); s_n.movedAside++; }
            }
        }
        if (l.cells.worthMakingAnew()) { makeList(l, epoch, tick); return; }
    }
    if (l.tick != tick) {                        /* four of them, in turn: is each where the grid has it? */
        l.tick = tick;
        for (int k = 0; k < 4 && n; k++) {
            const uint32_t j = l.look = l.look + 1 < n ? l.look + 1 : 0;
            const Addr mesh = meshOfWord(load32(l.array + 4 * j), l.handles);
            if (!mesh || (mesh == l.mesh[j] && (l.cells.isLoose(j) || sameBox(l.box[j], flatBox(mesh))))) continue;
            if (!s_n.caught++) fprintf(stderr, "[space] ground mesh %08X (entry %u of list %08X) moved or changed without its update: its grid is made anew\n", mesh, j, l.array);
            makeList(l, epoch, tick);
            return;
        }
    }
}

const BoxGrid* listCells(const ppu_context* c, Addr array, int32_t n, bool handles)
{
    if (n < 8 || n > 0x00FFFFFF || !mainThread(c)) return 0;
    const uint32_t tick = load32(kTicksAt);
    MeshList*& at = s_listAt[(array >> 2) * 2654435761u >> 26];
    MeshList* l = at;
    if (!l || l->array != array || l->handles != handles) {
        l = 0;
        MeshList* old = 0;
        for (uint32_t k = 0; k < s_listCount; k++) {
            MeshList* o = s_lists[k];
            if (o->array == array && o->handles == handles) { l = o; break; }
            if (tick - o->tick > 20 * 1440) old = o;
        }
        if (!l && !(l = old)) {
            if (!s_lists.reserve(s_listCount + 1) || !(l = (MeshList*)calloc(1, sizeof(MeshList)))) return 0;
            s_lists[s_listCount++] = l;
        }
        if (l->array != array || l->handles != handles) { l->array = array; l->handles = handles; l->n = -1; }
        at = l;
    }
    if (l->n != n) { l->n = n; makeList(*l, __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE), tick); }
    else bringUp(*l, tick);
    return l->n == n && l->grid ? &l->cells : 0;
}

/* 0x27C6D8: the ground of these layers (mask) under / over p among the meshes of a region (-1 all of them): the
 * highest at or below it, else the lowest above. A region of one mesh is that mesh, unasked, as in the game. */
Addr groundAt(const ppu_context* c, Addr world, Vec p, int32_t region, uint32_t mask, space::GroundHit* found = 0)
{
    if (found) found->asked = false;
    if (!mask) return 0;
    const Addr array = load32(world + 0x21C);
    const int32_t all = (int32_t)load32(world + 0x220);
    int32_t from = 0, end = all;
    if (region != -1) {
        const Addr r = load32(world + 0x22C) + 8u * (uint32_t)region;
        from = (int32_t)load32(r);
        end = (int32_t)load32(r + 8);
        if (end - from == 1) { const Addr record = load32(array + 4u * (uint32_t)from); return record ? load32(record + 4) : 0; }
    }
    s_n.asked++;
    if (end <= from) return 0;
    s_n.inLists += (uint64_t)(end - from);
    const bool njOn = (c->vscr & 0x00010000u) != 0;
    const Vec at = onHexAxes(p, kHex, njOn);
    if (!finite(at)) return 0;
    const float pz = first(lane<2>(p));
    float above = 3.40282347e+38f, below = -3.40282347e+38f;
    Addr aboveMesh = 0, belowMesh = 0, abovePolygon = 0, belowPolygon = 0;
    auto ask = [&](uint32_t j) {
        const Addr record = load32(array + 4u * j);
        const Addr mesh = record ? load32(record + 4) : 0;
        if (!mesh) return;
        s_n.looked++;
        const Addr description = load32(mesh + 0x14);
        if (!(load32(description + 0xD4) & mask) || !boxHolds(mesh, at, njOn)) return;
        if (region == -1 && load8(description + 0xC0)) return;
        s_n.held++;
        const Addr polygon = polygonAt(mesh, p);
        float z;
        if (!polygon || !heightAt(mesh, polygon, p, &z)) return;
        if (z > pz) { if (above > z) { above = z; aboveMesh = mesh; abovePolygon = polygon; } }
        else if (z > below) { below = z; belowMesh = mesh; belowPolygon = polygon; }
    };
    const BoxGrid* g = from >= 0 && end <= all && end - from >= 8 ? listCells(c, array, all, false) : 0;
    if (g) g->at(first(at), first(lane<2>(at)), (uint32_t)from, (uint32_t)end, ask);
    else for (int32_t j = from; j < end; j++) ask((uint32_t)j);
    if (found) *found = belowMesh ? space::GroundHit{true, belowPolygon, below} : space::GroundHit{aboveMesh != 0, abovePolygon, above};
    return belowMesh ? belowMesh : aboveMesh;
}

/* ==== the cover part ============================================================================================== */

/* the fields of a character's mover ("m") */
enum : uint32_t {
    kNode = 0x74, kPath = 0x470, kProgress = 0x740, kRules = 0x784, kBusy = 0x78C, kSince = 0x790, kHeld = 0x7AC, kGoal = 0x7C4,
    kNumber = 0x7C8, kMode = 0x7CC, kModeSince = 0x7D0, kTarget = 0x7D4, kPlace = 0x7E0,
};

Vec placeOf(ppu_context* c, Addr node) { c->gpr[3] = node; node_get_position(c); return argVec(c, 2); }
PC_INLINE float across(Vec a, Vec b)             /* the distance in x and y */
{
    const Vec d = sub(a, b), q = mul(d, d);
    const float l2 = first(q) + first(lane<1>(q));
    return l2 > 1.17549435e-38f ? __builtin_sqrtf(l2) : 0.0f;
}
PC_INLINE float across2(Vec a, Vec b) { const Vec d = sub(a, b), q = mul(d, d); return first(q) + first(lane<1>(q)); }
PC_INLINE float seconds(uint32_t now, uint32_t then) { return (float)(int32_t)(now - then) * kPerTick; }

struct Level {                                   /* a character's last answer to "is my goal on my level" */
    Addr mover, goal, target;
    uint32_t index, handle, changes;
    SpaceStamp stamp;
    float me[3], there[3];
    int answer;
};
Level s_levels[1024];

bool samePlace(const float a[3], Vec b) { float v[4]; _mm_storeu_ps(v, b); return !memcmp(a, v, 12); }
bool closeTo(const float a[3], Vec b)            /* within 64 units: the kept answer is still about here */
{
    const Vec d = sub(_mm_setr_ps(a[0], a[1], a[2], 0.0f), w0(b));
    return first(dot3(d, d)) <= 64.0f * 64.0f;
}

/* 0x1DC330 is the character near his goal and is the goal on his level? 1 yes (or nothing to say against it), 0 no */
int nearGoal(ppu_context* c, Addr m)
{
    s_n.goals++;
    const Addr goal = load32(m + kGoal);
    if (!goal) return 1;
    if (load32(m + kPath) == 0xFFFFFFFFu || load8(goal + 0x18) || load8(goal + 0x124)) return 0;
    const Addr rules = load32(m + kRules);
    const uint32_t now = load32(kTicksAt);
    if (!load32(m + kBusy) && seconds(now, load32(m + kSince)) > loadFloat(rules + 0x20)) return 1;
    const Addr node = load32(m + kNode);
    const Vec me = placeOf(c, node);
    const uint32_t index = load32(goal + 0x30);
    returnVec(c, loadVec(goal + 0x30 + (index << 4)));                       /* (v2: the point it takes) */
    c->gpr[3] = load32(goal + 0x1C); c->gpr[4] = 0;
    node_change_space(c);
    const Vec there = argVec(c, 2);
    if (across(there, me) > loadFloat(rules + 0x3C)) return 0;
    const uint32_t handle = load32(node + 0x550);
    if (handle == 0xFFFFFFFFu) return 1;
    const Addr mesh = load32(recordOf(kPool, handle) + 4);
    if (!mesh) return 1;
    /* the rest is the ground under both and the target's layer: the dear part */
    const Addr target = load32(goal + 8);
    const uint32_t changes = s_moves + __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    Level& l = s_levels[(m >> 4) * 2654435761u >> 22];
    if (l.mover == m && l.goal == goal && l.target == target && l.index == index && l.handle == handle) {
        if (l.stamp.tick == now && l.changes == changes && samePlace(l.me, me) && samePlace(l.there, there)) { s_n.goalsAgain++; return l.answer; }
        if (space_still_holds(node, l.stamp, now) && closeTo(l.me, me) && closeTo(l.there, there)) { s_n.goalsKept++; return l.answer; }
    }
    int answer = 1;
    float mine, theirs;
    const Addr polygon = polygonAt(mesh, me);
    if (polygon) {
        const bool fine = heightAt(mesh, polygon, me, &mine);
        uint32_t region, layer;
        {
            StackFrame f(c, 0x20);
            c->gpr[3] = target;
            call(c, method(target, 0), 0x001DC534);
            const Addr thing = (Addr)c->gpr[3];
            c->gpr[3] = thing;
            call(c, method(thing, 0xC), 0x001DC55C);
            region = (uint32_t)c->gpr[3];
            c->gpr[3] = f.room(); c->gpr[4] = thing;
            call(c, method(thing, 8), 0x001DC588);
            layer = load32(f.room() + 8);
        }
        const Addr mesh2 = groundAt(c, 0x00A784F0, there, (int32_t)region, layer <= 3 ? 1u << layer : 0);
        const Addr polygon2 = mesh2 ? polygonAt(mesh, there) : 0;            /* (of HIS mesh, as the game asks) */
        if (polygon2) {
            const float dz = heightAt(mesh2, polygon2, there, &theirs) && fine ? theirs - mine : __builtin_inff();
            answer = dz >= loadFloat(rules + 0x40) && dz <= loadFloat(rules + 0x44);
        }
    }
    l.mover = m; l.goal = goal; l.target = target; l.index = index; l.handle = handle; l.changes = changes; l.answer = answer;
    l.stamp = space_stamp(node, now);
    float v[4];
    _mm_storeu_ps(v, me); memcpy(l.me, v, 12);
    _mm_storeu_ps(v, there); memcpy(l.there, v, 12);
    return answer;
}

void setMode(ppu_context* c, Addr m, int32_t number, int32_t mode, Addr target, uint32_t returnAddress)
{
    c->gpr[3] = m; c->gpr[4] = (uint64_t)(int64_t)number; c->gpr[5] = (uint64_t)(int64_t)mode; c->gpr[6] = target;
    callGame(c, kFnSetMode, returnAddress);
}

/* 0x1DC6B4 a character's state, until it stays */
void stepState(ppu_context* c, Addr m)
{
    s_n.characters++;
    for (int turn = 0; turn < 8; turn++) {       /* (at most 0 -> -1 -> 0 -> ..: a way round ends by itself; a bound all the same) */
        const int32_t mode = (int32_t)load32(m + kMode);
        const uint32_t now = load32(kTicksAt);
        if (mode == 1 || mode == 2) {
            const Addr target = load32(m + kTarget);
            const float age = seconds(now, load32(m + kModeSince));
            if (target && !(age > 3.0f) && (!load32(target + 0x1CEC) || !(age > 0.3f))) return;
            setMode(c, m, -1, -1, 0, 0x001DC7A4);
        } else if (mode == 0) {
            if (!(seconds(now, load32(m + kModeSince)) > 8.0f) && !nearGoal(c, m) && !(loadFloat(m + kProgress) > 0.8f)) return;
            setMode(c, m, -1, -1, 0, 0x001DC7A4);
        } else if (mode == -1) {
            if (!(loadFloat(m + kProgress) < 0.2f)) return;
            const uint32_t number = load32(kGroupSerialAt);
            store32(kGroupSerialAt, number + 1);
            setMode(c, m, (int32_t)number, 0, load32(m + kNode), 0x001DC87C);
        } else return;
        if ((int32_t)load32(m + kMode) == mode) return;
    }
}

/* the game's sort of the ones with a place or in want of one, by target (0x67D178 with the partition 0x67CE6C and the
 * order 0x1DA5F4): the same steps, so those of one target keep the order the game has them in */
struct Member { Addr m; int32_t target; };
PC_INLINE int32_t order(const Member& a, const Member& b) { return (int32_t)((uint32_t)a.target - (uint32_t)b.target); }
int32_t split(int32_t n, Member* a)
{
    if (n == 2) {
        if (order(a[0], a[1]) >= 0) { const Member t = a[0]; a[0] = a[1]; a[1] = t; }
        return 0;
    }
    const int32_t mid = n / 2, last = n - 1;
    int32_t pivot;
    if (order(a[mid], a[0]) < 0) pivot = order(a[0], a[last]) < 0 ? 0 : order(a[last], a[mid]) < 0 ? mid : last;
    else pivot = order(a[last], a[0]) < 0 ? 0 : order(a[mid], a[last]) < 0 ? mid : last;
    const Member p = a[pivot];
    a[pivot] = a[last];
    int32_t lo = 0, hi = last;
    while (hi > lo) {
        if (order(a[lo], p) < 0) { lo++; continue; }
        if (order(a[hi - 1], p) > 0) { hi--; continue; }
        hi--;
        const Member t = a[lo]; a[lo] = a[hi]; a[hi] = t;
        lo++;
    }
    a[last] = a[lo];
    a[lo] = p;
    return lo;
}
void sortMembers(int32_t n, Member* a)
{
    while (n > 1) {
        const int32_t p = split(n, a), right = n - p - 1;
        if (p < n - p) { sortMembers(p, a); a += p + 1; n = right; }
        else { sortMembers(right, a + p + 1); n = p; }
    }
}

struct Failed { Addr mover, target; SpaceStamp stamp; };
Failed s_failed[256];                            /* who found no place, and when */

struct Placed { Addr m; Vec at, place; int32_t mode; bool moved; };
Grown<Member> s_members;
Grown<Placed> s_group;

/* the three questions to the world of the look below: PC code, or the game's with that part switched off (f: 0x80 bytes) */
bool ready();
float wayLength(ppu_context* c, Addr mover, Vec p, const StackFrame& f)
{
    if (space_on(kSpaceContact) && ready()) { Vec point; float d; space::way_to(c, mover, p, &point, &d); return d; }
    c->gpr[3] = mover; c->gpr[7] = f.room() + 0x60; c->gpr[8] = f.room() + 0x70;
    returnVec(c, p);
    callGame(c, kFnWayTo, 0x001DDCF0);
    return loadFloat(f.room() + 0x70);
}
Vec placeUnder(ppu_context* c, Vec p, int32_t region, Addr query, const StackFrame& f)
{
    if (space_on(kSpaceContact) && ready()) return space::ground_under(c, load32(kWorldAt), p, region, query, 0).place;
    store32(f.room(), 0); store32(f.room() + 4, 0);
    c->gpr[3] = load32(kWorldAt); c->gpr[4] = (uint64_t)(int64_t)region; c->gpr[5] = query; c->gpr[6] = 0; c->gpr[9] = f.room() + 0x30; c->gpr[10] = 0;
    returnVec(c, p);
    callGame(c, kFnGroundUnder, 0x001DDB04);
    return loadVec(f.room() + 0x30);
}
bool inSight(ppu_context* c, Vec from, Vec to, int32_t region, Addr query, const StackFrame& f)
{
    if (space_on(kSpaceSight) && ready()) {
        space::Stretch s;
        return space::sees(c, load32(kWorldAt), from, to, region, query, 1, &s) == 1 && s.from.t == 0.0f && s.to.t == 1.0f;
    }
    const Addr room = f.room(), hit = room + 0x40;
    store32(room, 0); store32(room + 4, 1); store32(room + 8, 0); store32(room + 12, hit);
    c->gpr[3] = load32(kWorldAt); c->gpr[4] = (uint64_t)(int64_t)region; c->gpr[5] = query;
    returnVec(c, from);
    _mm_storeu_si128((__m128i*)&c->vr[3], swapWords(_mm_castps_si128(to)));
    callGame(c, kFnSees, 0x001DDD2C);
    return (uint32_t)c->gpr[3] == 1 && loadFloat(hit) == 0.0f && loadFloat(hit + 0x10) == 1.0f;
}

/* the look for a place on the rings around g[k], for a target at `there` -> found */
bool findPlace(ppu_context* c, Placed* g, uint32_t n, uint32_t k, Vec there, Addr target, int32_t region, Addr query, const StackFrame& f)
{
    const Vec at = g[k].at;
    Vec under = at;
    bool haveUnder = false;
    s_n.searches++;
    if (!finite(at) || !finite(there)) return false;
    for (int ring = 0; ring <= 4; ring++) {
        const float radius = (float)ring * 100.0f + 75.0f;
        const int count = (int)(radius * 0.0502654827f);
        const float step = 6.28318548f / (float)count;                       /* (3, 8, 13, 18, 23) */
        float angle = ring & 1 ? 0.0f : step * 0.5f;
        for (int i = 0; i < count; i++, angle += step) {
            s_n.places++;
            const SinCos t = sinCos(angle);
            const float dx = radius * t.c, dy = radius * t.s;
            const Vec p = add(at, _mm_setr_ps(dx, dy, 0.0f, 0.0f));
            /* the way there must keep clear of the target (0x4F004C: the point of the way nearest to him) */
            const Vec e = sub(there, at);
            float part = (first(e) * dx + first(lane<1>(e)) * dy) / (radius * radius);
            part = part > 0.0f ? part < 1.0f ? part : 1.0f : 0.0f;
            if (part != 0.0f && across(there, add(at, _mm_setr_ps(dx * part, dy * part, 0.0f, 0.0f))) < 125.0f) continue;
            /* 125 from the places of the others */
            bool room125 = true;
            for (uint32_t o = 0; o < n && room125; o++) if (o != k && g[o].mode == 2 && across(g[o].place, p) < 125.0f) room125 = false;
            if (!room125) continue;
            /* and what only the world knows: 125 from the target's way, and in sight */
            s_n.worldLooks++;
            if (wayLength(c, target + 0x1520, p, f) < 125.0f) continue;
            if (!haveUnder) { haveUnder = true; under = placeUnder(c, at, region, query, f); }   /* where he stands, on the ground: once a look */
            if (!inSight(c, under, p, region, query, f)) continue;
            g[k].place = p;
            return true;
        }
    }
    return false;
}

/* 0x1DD7F0 (r3 the characters' manager: +0x1E4 the movers, +0x1E8 their number) */
void placesAround(ppu_context* c)
{
    const Addr list = argInt(c, 3) + 0x1E0;
    uint32_t count = 0;
    for (int32_t k = 0; k < (int32_t)load32(list + 8); k++) {
        const Addr m = load32(load32(list + 4) + 4u * (uint32_t)k);
        if (!m) continue;
        stepState(c, m);
        const uint32_t mode = load32(m + kMode);
        if (mode != 1 && mode != 2) continue;
        if (!s_members.reserve(count + 1)) break;
        s_members[count++] = Member{m, (int32_t)load32(m + kTarget)};
    }
    if (count == 0) return;                      /* (nearly every frame) */
    sortMembers((int32_t)count, s_members.at);
    StackFrame f(c, 0x80);
    const Addr query = f.room() + 0x10;
    const uint32_t now = load32(kTicksAt);
    for (uint32_t i = 0, end; i < count; i = end) {
        const Addr target = (Addr)s_members[i].target;
        for (end = i + 1; end < count && s_members[end].target == s_members[i].target; end++) {}
        const uint32_t n = end - i;
        if (!s_group.reserve(n)) return;
        Placed* g = s_group.at;
        bool wants = false;
        for (uint32_t k = 0; k < n; k++) {
            const Addr m = s_members[i + k].m;
            g[k] = Placed{m, placeOf(c, load32(m + kNode)), loadVec(m + kPlace), (int32_t)load32(m + kMode), false};
            wants |= g[k].mode == 1;
        }
        if (!wants) continue;                    /* all have their places: nothing to do, no pairs either */
        const int32_t region = (int32_t)load32(target + 0x554);
        Vec there = zero();
        bool ready = false;
        for (uint32_t k = 0; k < n; k++) {
            if (g[k].mode != 1) continue;
            Failed& no = s_failed[(g[k].m >> 4) * 2654435761u >> 24];
            if (no.mover == g[k].m && no.target == target && space_still_holds(load32(g[k].m + kNode), no.stamp, now)) { s_n.searchesKept++; continue; }
            if (!ready) {
                ready = true;
                c->gpr[3] = query; c->gpr[4] = target;
                callGame(c, kFnQueryOf, 0x001DD9D0);
                there = placeOf(c, target);
            }
            if (!findPlace(c, g, n, k, there, target, region, query, f)) { no = Failed{g[k].m, target, space_stamp(load32(g[k].m + kNode), now)}; continue; }
            if (no.mover == g[k].m) no.mover = 0;
            storeVec(g[k].m + kPlace, g[k].place);
            setMode(c, g[k].m, (int32_t)load32(g[k].m + kNumber), 2, load32(g[k].m + kTarget), 0x001DDD7C);
            g[k].mode = (int32_t)load32(g[k].m + kMode);
        }
        /* two whose ways get shorter by it swap their places, until none do (each swap shortens the sum; bounded all the same) */
        bool swapped = true;
        for (uint32_t round = 0; swapped && round < 64; round++) {
            swapped = false;
            for (uint32_t a = 0; a + 1 < n; a++) {
                for (uint32_t b = a + 1; b < n; b++) {
                    const float as = across2(g[a].at, g[a].place) + across2(g[b].at, g[b].place);
                    const float other = across2(g[a].at, g[b].place) + across2(g[b].at, g[a].place);
                    if (!(as > other)) continue;
                    const Vec t = g[a].place; g[a].place = g[b].place; g[b].place = t;
                    g[a].moved = g[b].moved = swapped = true;
                }
            }
        }
        for (uint32_t k = 0; k < n; k++) if (g[k].moved) { storeVec(g[k].m + kPlace, g[k].place); storeFloat(g[k].m + kProgress, 1.0f); }
    }
}

/* ==== the hooks =================================================================================================== */

int s_ready;                                     /* 1 the v1.04 code this was written for, -1 another */
bool ready()
{
    if (__builtin_expect(s_ready > 0, 1)) return true;
    if (s_ready < 0) return false;
    static const uint32_t code[][2] = {{0x0027C6D8, 0x7D800026}, {0x0027C8CC, 0x101F05C6}, {0x0027C8B4, 0x7F490038}, {0x001DC330, 0x380000A0}, {0x001DC884, 0x7C691B78},
                                       {0x001DD7F0, 0x38000380}, {0x001DDD28, 0x4809AAD9}, {0x001DC6B4, 0xF821FF11}, {0x00287B5C, 0xF821FF71}, {0x00287BD0, 0x54690C3C},
                                       {0x00287D20, 0x38000090}, {0x0027C2E4, 0xF821FF31}, {0x00279BFC, 0xF821FF31}, {0x001DABF0, 0xF821FF51}, {0x0067CE6C, 0x2F830002},
                                       {0x00289990, 0x38000100}, {0x00269774, 0xF821FF51}, {0x00280F18, 0xF821FF61}, {0x002807E0, 0x7D800026}, {0x001DBA0C, 0x38000090},
                                       {0x00266898, 0x38000120}, {0x00278800, 0x380000C0}, {0x00285CC4, 0xF821ED21}, {0x00690CF4, 0x38000370}, {0x00288C0C, 0x38000080},
                                       {0x0027E4B4, 0x38000120}, {0x002870D8, 0x38000110}, {0x006ED854, 0x380000D0}, {0x006909D4, 0x7D800026}, {0x00285374, 0x7D800026},
                                       {0x00269690, 0x7C6B1B78}, {0x009D8794, 0x41F00000}, {0x009D87A0, 0x447A0000}, {0x009DB1E0, 0x3F800000}, {0x009A84E4, 0x00A784E0},
                                       {0x009A8504, space::kNav}, {0x009A851C, space::kUsualReach}, {0x009A87A8, space::kMeshes}};
    bool same = true;
    for (const auto& w : code) if (load32(w[0]) != w[1]) { same = false; fprintf(stderr, "[space] %08X is %08X, not %08X\n", w[0], load32(w[0]), w[1]); }
    s_ready = same ? 1 : -1;
    if (!same) fprintf(stderr, "[space] not the v1.04 code this was written for: the game's functions run\n");
    return same;
}

struct Check { const char* name; uint64_t calls, differ; } s_checkGround = {"the ground at a point", 0, 0}, s_checkGoal = {"near his goal", 0, 0};
void compare(Check& k, uint32_t game, uint32_t pc, Addr who)
{
    k.calls++;
    if (game != pc && k.differ++ < 12) fprintf(stderr, "[space-check] %s (%08X): game %08X, PC %08X\n", k.name, who, game, pc);
    if ((k.calls & 0x3FFF) == 0) fprintf(stderr, "[space-check] %s: %llu compared, %llu not the same\n", k.name, (unsigned long long)k.calls, (unsigned long long)k.differ);
}

void hookGround(ppu_context* c, ppu_hook_body body)          /* 0027C6D8 (r3 world, v2 point, r7 region, r8 layers) -> r3 the mesh */
{
    if (!ready()) { runBody(c, body); return; }
    const Addr world = argInt(c, 3);
    const Vec p = argVec(c, 2);
    const int32_t region = (int32_t)argInt(c, 7);
    const uint32_t mask = argInt(c, 8);
    if (!s_set.check) { returnAddr(c, groundAt(c, world, p, region, mask)); return; }
    runBody(c, body);
    compare(s_checkGround, (uint32_t)c->gpr[3], groundAt(c, world, p, region, mask), (uint32_t)c->lr);
}
void hookNearGoal(ppu_context* c, ppu_hook_body body)        /* 001DC330 (r3 mover) -> r3 0 / 1 (asked here only by the check: its callers are PC code) */
{
    if (!ready() || !mainThread(c)) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr m = argInt(c, 3);
    if (!s_set.check) { returnInt(c, nearGoal(c, m)); return; }
    runBody(c, body);
    const uint32_t game = (uint32_t)c->gpr[3];
    compare(s_checkGoal, game, (uint32_t)nearGoal(c, m), m);
    returnInt(c, (int32_t)game);
}
void hookReached(ppu_context* c, ppu_hook_body body)         /* 001DC884 (r3 mover) -> r3 0 / 1 */
{
    if (!ready() || !mainThread(c)) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr m = argInt(c, 3), rules = load32(m + kRules);
    if (rules && load8(rules + 0x92) && (load32(m + kBusy) || load32(m + kHeld))) { returnInt(c, 0); return; }
    returnInt(c, nearGoal(c, m));
}

/* ---- where one can stand, the way there, what is in sight ---- */
PC_INLINE bool closeBy(Vec a, Vec b)             /* the check's: within a unit in all three */
{
    const Vec d = absolute(sub(a, b));
    return (_mm_movemask_ps(_mm_cmple_ps(d, one())) & 7) == 7;
}
Check s_checkUnder = {"the place to stand at a point", 0, 0}, s_checkPath = {"the nearest point of a path", 0, 0}, s_checkSight = {"the free parts of a way", 0, 0};

void hookQueryOf(ppu_context* c, ppu_hook_body body)         /* 00269774 (r3 question object, r4 entity or 0) */
{
    if (!ready()) { runBody(c, body); return; }
    KeepLink keep(c);
    space::make_filter(c, argInt(c, 3), argInt(c, 4));
}
void hookGroundUnder(ppu_context* c, ppu_hook_body body)     /* 00280F18 (r3 world, v2 point, r4 region, r5 filter, r6 mesh; r9 / r10 / r1+0x74 -> place, mesh, polygon) */
{
    if (!ready()) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr world = argInt(c, 3), filter = argInt(c, 5), hint = argInt(c, 6), place = argInt(c, 9), mesh = argInt(c, 10), polygon = load32((Addr)c->gpr[1] + 0x74);
    const int32_t region = (int32_t)argInt(c, 4);
    const Vec p = argVec(c, 2);
    if (s_set.check) runBody(c, body);
    const space::Standing s = space::ground_under(c, world, p, region, filter, hint);
    if (s_set.check) {
        if (mesh && place) compare(s_checkUnder, load32(mesh) * 2, s.mesh * 2 + !closeBy(loadVec(place), s.place), (uint32_t)keep.lr);
        return;
    }
    if (mesh) store32(mesh, s.mesh);
    if (polygon) store32(polygon, s.polygon);
    if (place) storeVec(place, s.place);
}
void hookWayTo(ppu_context* c, ppu_hook_body body)           /* 001DBA0C (r3 mover, v2 place; r7 / r8 -> the nearest point of his path, how far) */
{
    if (!ready() || s_set.check) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr point = argInt(c, 7), distance = argInt(c, 8);
    Vec at;
    float d;
    space::way_to(c, argInt(c, 3), argVec(c, 2), &at, &d);
    if (point) storeVec(point, at);
    if (distance) storeFloat(distance, d);
}
void hookOnPath(ppu_context* c, ppu_hook_body body)          /* 00266898 (r3 path, r4 = 1, v3 point; r9 / r10 / r1+0x74 -> point, distance, {stretch, on a bend}) */
{
    if (!ready() || argInt(c, 4) != 1) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr path = argInt(c, 3), point = argInt(c, 9), distance = argInt(c, 10), index = load32((Addr)c->gpr[1] + 0x74);
    const Vec p = argVec(c, 3);
    if (s_set.check) runBody(c, body);
    const space::PathPoint n = space::nearest_on_path(path, p);
    if (s_set.check) { if (index) compare(s_checkPath, load32(index), (uint32_t)n.stretch, path); return; }
    if (point) storeVec(point, n.at);
    if (distance) storeFloat(distance, n.distance);
    if (index) { store32(index, (uint32_t)n.stretch); store32(index + 4, (uint32_t)n.onArc); }
}
enum { kMostParts = 64 };
void giveParts(ppu_context* c, Addr hits, const space::Stretch* s, int n)
{
    static_assert(sizeof(space::Stretch) == 32, "a part is the game's record");
    for (int k = 0; k < n; k++) {
        uint32_t w[8];
        memcpy(w, &s[k], 32);
        storeWords(hits + 32u * (uint32_t)k, w, 8);
    }
    returnInt(c, n);
}
void compareParts(ppu_context* c, Addr hits, const space::Stretch* s, int n, Addr who)
{
    uint32_t same = (int32_t)c->gpr[3] == n;
    for (int k = 0; k < n && same; k++) same = __builtin_fabsf(loadFloat(hits + 32u * (uint32_t)k) - s[k].from.t) < 0.001f && __builtin_fabsf(loadFloat(hits + 32u * (uint32_t)k + 16) - s[k].to.t) < 0.001f;
    compare(s_checkSight, 1, same, who);
}
void hookSees(ppu_context* c, ppu_hook_body body)            /* 00278800 (r3 world, v2 from, v3 to, r4 region, r5 filter; r1+0x74 how many, r1+0x7C -> parts) -> r3 the parts */
{
    if (!ready()) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr world = argInt(c, 3), filter = argInt(c, 5), hits = load32((Addr)c->gpr[1] + 0x7C);
    const int32_t region = (int32_t)argInt(c, 4), asked = (int32_t)load32((Addr)c->gpr[1] + 0x74);
    const Vec from = argVec(c, 2), to = argVec(c, 3);
    if (s_set.check) { runBody(c, body); return; }           /* (0x285CC4 below it is compared) */
    space::Stretch s[kMostParts];
    giveParts(c, hits, s, space::sees(c, world, from, to, region, filter, asked < kMostParts ? asked : (int32_t)kMostParts, s));
}
void hookSweep(ppu_context* c, ppu_hook_body body)           /* 00285CC4 (r3 world + 0x10, v2 from, v3 to, r4 region, r5 piece or -1, r6 leaves, r7 filter, r8 reach; r1+0x84 how many, +0x8C -> parts, +0x94 -> pieces or 0) */
{
    if (!ready()) { runBody(c, body); return; }
    KeepLink keep(c);
    const Addr grid = argInt(c, 3), leavesAt = argInt(c, 6), filterAt = argInt(c, 7), reachAt = argInt(c, 8), hits = load32((Addr)c->gpr[1] + 0x8C), pieces = load32((Addr)c->gpr[1] + 0x94);
    const int32_t region = (int32_t)argInt(c, 4), start = (int32_t)argInt(c, 5), asked = (int32_t)load32((Addr)c->gpr[1] + 0x84);
    const Vec from = argVec(c, 2), to = argVec(c, 3);
    const space::Reach reach = {loadFloat(reachAt), loadFloat(reachAt + 4), (int32_t)load32(reachAt + 8), load32(reachAt + 12)};
    if (s_set.check) runBody(c, body);
    const uint64_t game = c->gpr[3];
    space::Leaves leaves(leavesAt);
    space::Stretch s[kMostParts];
    int32_t of[kMostParts];
    const int n = space::sweep(c, grid, from, to, region, start, leaves, space::Filter(filterAt), reach, asked < kMostParts ? asked : (int32_t)kMostParts, s, pieces ? of : 0);
    if (s_set.check) { c->gpr[3] = game; compareParts(c, hits, s, n, (uint32_t)keep.lr); c->gpr[3] = game; return; }
    giveParts(c, hits, s, n);
    for (int k = 0; pieces && k < n; k++) store32(pieces + 4u * (uint32_t)k, (uint32_t)of[k]);
}

void report()
{
    const double f = s_n.frames ? 1.0 / (double)s_n.frames : 0.0;
    fprintf(stderr, "[space] a frame: %.1f questions for the ground (%.0f meshes in their lists, %.1f looked at, %.1f held the point), grids made %.3f, meshes put aside %.2f, found moved unannounced %llu;"
                    " %.1f characters, %.1f asked about their goal (%.1f the same again, %.1f kept); looks for a place %.2f (%.2f kept, %.1f places, %.1f asked the world)\n",
            f * s_n.asked, f * s_n.inLists, f * s_n.looked, f * s_n.held, f * s_n.made, f * s_n.movedAside, (unsigned long long)s_n.caught, f * s_n.characters, f * s_n.goals,
            f * s_n.goalsAgain, f * s_n.goalsKept, f * s_n.searches, f * s_n.searchesKept, f * s_n.places, f * s_n.worldLooks);
    const space::Counts& q = space::g_n;
    fprintf(stderr, "[space] a frame: %.1f question objects; %.1f places to stand (%.1f put on a floor plan: %.0f edges measured, %.0f passed over; %.2f put out of a thing); %.1f ways to a path (%.1f bends, %.1f passed over);"
                    " %.1f ways looked along (%.1f from piece to piece; %.0f lines of the plans, %.1f things, %.2f in the way); %.2f in sight? (%.2f the same again, %.2f kept)\n",
            f * q.filters, f * q.under, f * q.snapped, f * q.edges, f * q.edgesSkipped, f * q.underThings, f * q.ways, f * q.bends, f * q.bendsSkipped, f * q.sweeps, f * q.walks, f * q.nodes, f * q.things, f * q.clipped,
            f * q.sights, f * q.sightsAgain, f * q.sightsKept);
    space::g_n = space::Counts{};
    s_n = Counts{};
}
void hookPlaces(ppu_context* c, ppu_hook_body body)          /* 001DD7F0 (r3 the characters' manager) */
{
    if (++s_n.frames >= 2048 && s_set.stats) report();
    if (!ready() || !mainThread(c) || s_set.check || !space_on(kSpaceCover)) { runBody(c, body); return; }
    KeepLink keep(c);
    placesAround(c);
}
void hookChanged(ppu_context* c, ppu_hook_body body)         /* 0027C2E4 a ground mesh was added, 00279BFC the world is emptied */
{
    runBody(c, body);
    __atomic_fetch_add(&s_epoch, 1, __ATOMIC_RELEASE);
}
ppu_hook_fn s_meshMovesBefore;
void hookMeshMoves(ppu_context* c, ppu_hook_body body)       /* 00289990 (r3 mesh): its box is computed anew */
{
    const Addr mesh = argInt(c, 3);
    if (s_meshMovesBefore) s_meshMovesBefore(c, body); else runBody(c, body);
    if (!mainThread(c)) { __atomic_fetch_add(&s_epoch, 1, __ATOMIC_RELEASE); return; }
    s_moved[s_moves % kMoveLog] = mesh;
    s_moves++;
}

MovingGrid s_things;

}   /* namespace */

namespace space {
Addr ground_at(const ppu_context* c, Addr world, Vec p, int32_t region, uint32_t mask, GroundHit* hit) { return groundAt(c, world, p, region, mask, hit); }
uint32_t ground_changes() { return s_moves + __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE); }
}   /* namespace space */

bool space_on(SpaceSwitch s)
{
    if (__builtin_expect(!s_set.read, 0)) readSettings();
    return s_set.on[s];
}
const BoxGrid* space_ground(const ppu_context* c, Addr array, int32_t n, bool handles) { return listCells(c, array, n, handles); }
MovingGrid& space_things() { return s_things; }

bool space_still_holds(Addr asker, const SpaceStamp& s, uint32_t now)     /* (serial 0: he is not on the clock) */
{
#ifdef PS3_MODULE_HAS_WORLDCLOCK
    return s.serial != 0 && s_set.on[kSpaceKeep] && wc_on() && now - s.tick <= kKeptTicks && wc_tier(asker) != WC_EVERY_FRAME && wc_serial(asker) == s.serial;
#else
    (void)asker; (void)s; (void)now;
    return false;
#endif
}
bool space_rests(Addr asker, uint32_t asked, uint32_t now, uint32_t ticks)
{
#ifdef PS3_MODULE_HAS_WORLDCLOCK
    return now - asked < ticks && space_on(kSpaceKeep) && wc_on() && wc_tier(asker) != WC_EVERY_FRAME;
#else
    (void)asker; (void)asked; (void)now; (void)ticks;
    return false;
#endif
}
SpaceStamp space_stamp(Addr asker, uint32_t now)
{
#ifdef PS3_MODULE_HAS_WORLDCLOCK
    return SpaceStamp{now, s_set.on[kSpaceKeep] && wc_on() ? wc_serial(asker) : 0};
#else
    (void)asker;
    return SpaceStamp{now, 0};
#endif
}

void space_install()                             /* (before the game is loaded: no game memory here) */
{
    const bool ground = space_on(kSpaceGround), cover = space_on(kSpaceCover), contact = space_on(kSpaceContact), sight = space_on(kSpaceSight);
    if (ground || cover || contact || sight) {
        ppu_hook_set(kFnAdded, hookChanged);
        ppu_hook_set(kFnEmptied, hookChanged);
        s_meshMovesBefore = ppu_hook_get(kFnMeshMoves);
        ppu_hook_set(kFnMeshMoves, hookMeshMoves);
    }
    if (ground) ppu_hook_set(kFnGround, hookGround);
    if (cover) {
        ppu_hook_set(kFnNearGoal, hookNearGoal);
        if (!s_set.check) ppu_hook_set(kFnReached, hookReached);
    }
    if (cover || s_set.stats) ppu_hook_set(kFnPlaces, hookPlaces);           /* (once a frame: the counts' frame) */
    if (contact) {
        if (!s_set.check) ppu_hook_set(kFnQueryOf, hookQueryOf);
        ppu_hook_set(kFnGroundUnder, hookGroundUnder);
        ppu_hook_set(kFnWayTo, hookWayTo);
        ppu_hook_set(kFnOnPath, hookOnPath);
    }
    if (sight) {
        ppu_hook_set(kFnSees, hookSees);
        ppu_hook_set(kFnSweep, hookSweep);
    }
    fprintf(stderr, "[space] the world's grids: ground %d, cover %d, targets %d, filter %d, where to stand %d, what is in sight %d, kept answers %d%s\n", ground, cover, space_on(kSpaceTargets), space_on(kSpaceFilter), contact, sight,
#ifdef PS3_MODULE_HAS_WORLDCLOCK
            space_on(kSpaceKeep),
#else
            0,
#endif
            s_set.check ? "; checked against the game's" : "");
}

}   /* namespace game */
