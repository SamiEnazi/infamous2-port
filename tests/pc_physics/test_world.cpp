/* The physics step, the piles, the solver and the clock (natives/main/pc_physics_step / _islands / _solver / _clock .cpp)
 * in a small made-up world: boxes on a floor, in memory laid out as the game's, with stand-ins for the game's functions
 * they call. Looked at in every frame: nothing left out by the quiet test changed (each body's signature against a fresh
 * one), no NaN, nothing falls through or hangs in the air, piles come to rest and then cost nothing, and wake as one.
 * Not the game: no rotation, contacts made here, no margins (pc_physics_boxes.cpp is not in it).
 * And the same at 30, 60, 120 and 300 frames a second: a box that tips over slowly does not fall asleep on its edge, one that
 * lies still does; a large heap starts from its last pushes; the turns of what is quiet come by the clock.
 * And things that a body of a lower rank comes down on, or that weigh a 1000th of what lies on them, keep the floor.
 * tests/pc_physics/run_tests.py builds and runs it. With the argument `old`: as with PS3_PC_PHYS_SLEEPTIME=0 (fails at 120 and 300);
 * `nofloor`: as with PS3_PC_PHYS_FLOOR=0 (fails: the game's own rules lose boxes through the floor).
 * A second argument: how many heaps of anything at each frame rate (12). */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <map>
#include <string>
#include <vector>
#include "../../natives/main/pc_physics.h"

using namespace game;
using namespace game::phys;

/* ---- what the engine and the module give ---- */
extern "C" {
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
void ppu_store_pm_recheck(uint32_t, uint32_t) {}
}
static const uint32_t kMemory = 640u << 20;                /* (only what is used of it is touched) */
static int s_bad;
static uint32_t s_frame;
static const char* s_scene = "";
static std::map<std::string, int> s_said;
static void bad(const char* what, double a = 0, double b = 0) { s_bad++; if (s_said[std::string(s_scene) + what]++ < 3) printf("BAD %s, frame %u: %s (%g %g)\n", s_scene, s_frame, what, a, b); }
namespace game {
bool g_nanCheck = true;
void nanHitAt(int, const char* fn, const char* field, Addr at, uint32_t bits) { bad(fn, at, bits); (void)field; }
namespace phys {
const pc_phys_host* g_host; Switches g_on; Counts g_counts;
Array<ChangedBox> g_changed; bool g_changedAll = true;
void count_frame() {}
}
}

/* ---- the made-up world ---- */
static Addr s_top = 0x02000000;
static Addr take(uint32_t bytes) { const Addr a = s_top; s_top += (bytes + 31) & ~15u; if (s_top >= kMemory) { printf("out of memory\n"); exit(1); } memset(vm_base + a, 0, bytes); return a; }
static void put(Addr a, float x, float y, float z, float w = 0) { storeVec(a, _mm_setr_ps(x, y, z, w)); }
static const Addr P = 0x01000000, kData = 0x009B8194, kToc = 0x009DB730, kColePointer = 0x00A6E9E4, kClock = 0x00A2C500;
enum : uint32_t { kNodeChanged = 0xF0000010, kNodeClass = 0xF0000020 };
struct Box { Addr body, part, node, shape, link, motion; float half[3]; bool fixed, gone, tips; float lean, turn; };     /* tips: about an edge; lean: rad past the balance, turn: rad/s */
static std::vector<Box> s_boxes;
static Addr s_vtable, s_class;
static std::map<Addr, uint32_t> s_serial, s_promoted, s_lead, s_ran;      /* s_ran: the frame of its last update */
static uint64_t s_calls;
static float s_dt = 1.0f / 60;
/* a contact's priority: the lower of its two objects' bytes at +0x158 (0x4B7DD8), and that is 0 for all but what is dying or done for. With
 * s_dying all loose things here are, and yield to the world */
static bool s_dying;

static bool nonzero(Vec v) { return (_mm_movemask_ps(_mm_cmpneq_ps(v, zero())) & 7) != 0; }
static float get(Addr a, int i) { return loadFloat(a + 4 * i); }
static void boxOf(const Box& b, Vec& lo, Vec& hi)
{
    const Vec p = loadVec(b.node + 0x90), h = _mm_setr_ps(b.half[0], b.half[1], b.half[2], 0);
    lo = w0(sub(p, h)); hi = w0(add(p, h));
}
static const Box* boxOfPart(Addr part) { for (const Box& b : s_boxes) if (b.part == part) return &b; return 0; }
static const Box* boxOfBody(Addr body) { for (const Box& b : s_boxes) if (b.body == body) return &b; return 0; }
static void unlist(Addr body)
{
    for (uint32_t t = 0; t < 8; t++) for (Addr at = P + 0x90 + 8 * t; load32(at); at = load32(at) + 0x58) if (load32(at) == body) { store32(at, load32(body + 0x58)); return; }
}
static void enlist(Addr body, uint32_t type) { store32(body + 4, type); store32(body + 0x58, load32(P + 0x90 + 8 * type)); store32(P + 0x90 + 8 * type, body); }
static void moved(const Box& b, Vec lo0, Vec hi0)         /* 0x294BB8 and the box trees */
{
    Vec lo, hi; boxOf(b, lo, hi);
    store32(b.part + 0x14, load32(b.part + 0x14) + 1);
    storeVec(b.node + 0xE0, loadVec(b.node + 0x90));
    g_changed.push(ChangedBox{_mm_min_ps(lo, lo0), _mm_max_ps(hi, hi0)});
}
static Box& add(float x, float y, float z, float hx, float hy, float hz, uint32_t type, int kind, float mass)
{
    Box b; memset(&b, 0, sizeof b);
    b.half[0] = hx; b.half[1] = hy; b.half[2] = hz; b.fixed = type < 6;
    b.node = take(0x1600); b.body = take(0x90); b.part = take(0x60); b.shape = take(0x20); b.link = take(0x10); b.motion = take(0x40);
    const Addr owner = take(0x30), def = take(0x60), rigid = take(0xC0), leaf = take(0x20), local = take(0x90);
    store32(b.node, s_vtable); store32(b.node + 0x14, local);
    put(b.node + 0x90, x, y, z, 1); put(b.node + 0xB0, 1, 0, 0); put(b.node + 0xC0, 0, 1, 0); put(b.node + 0xD0, 0, 0, 1);
    store32(b.node + 0xF4, b.motion); store32(b.node + 0x130, rigid); store32(b.node + 0x138, b.body); store8(b.node + 0x152, 1);
    store32(b.node + 0x154, b.node); storeFloat(b.node + 0x15C, 1.0f);
    storeFloat(rigid + 0xA0, mass); for (int i = 0; i < 3; i++) storeFloat(rigid + 0x60 + 20 * i, 1e-4f);
    store32(owner + 0x24, b.node); store8(owner + 0x28, 1);
    store32(b.body, owner); store32(b.body + 8, (uint32_t)(kind & 63) << 10); store32(b.body + 0x50, b.part); store32(b.body + 0x64, 0x7FFFFFFFu); store32(b.body + 0x6C, 0xFF); store32(b.body + 0x70, 0xFFFFFFFFu);      /* 0x292340 */
    store32(b.part + 4, b.link); store32(b.part + 8, b.body); store32(b.part + 0xC, 0x7FFFFFFFu); store32(b.part + 0x14, 1); store32(b.part + 0x18, 1);
    store32(b.part + 0x24, b.node); store32(b.part + 0x40, b.shape); store32(b.part + 0x44, 1);
    store32(b.link, leaf);
    store32(b.shape, def); store32(b.shape + 4, b.body); store32(b.shape + 8, b.part);
    store32(def + 0x3C, 1); store32(def + 0x40, 1);
    enlist(b.body, type);
    s_boxes.push_back(b);
    moved(b, w0(loadVec(b.node + 0x90)), w0(loadVec(b.node + 0x90)));
    return s_boxes.back();
}
static void offTheWorld(Box& b)                            /* a body whose shape goes away */
{
    Vec lo, hi; boxOf(b, lo, hi);
    g_changed.push(ChangedBox{lo, hi});
    store32(b.link, 0); store32(b.part + 0x44, 0); b.gone = true;
}
namespace game { namespace phys {
bool boxes_exact(Addr part, Vec& lo, Vec& hi) { const Box* b = boxOfPart(part); if (!b || b->gone) return false; boxOf(*b, lo, hi); return true; }
} }

/* ---- the look at one body: what job 213 does, for boxes ---- */
static void be(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static void bef(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); be(p, v); }
static uint32_t look(Addr body, pc_narrow* q)              /* its signature, and with q its contacts */
{
    const Box& me = *boxOfBody(body);
    Vec lo, hi; boxOf(me, lo, hi);
    uint32_t stamp = body ^ load32(me.part + 0x14) * 2654435761u;
    uint32_t used = 0;
    static uint8_t out[63 * 256];
    for (const Box& b : s_boxes) {
        if (b.body == body || b.gone) continue;
        Vec l, h; boxOf(b, l, h);
        if (!boxesMeet(lo, hi, l, h)) continue;
        if (q) { if (q->touched && q->touchedCount < q->touchedRoom) q->touched[q->touchedCount] = b.shape; q->touchedCount++; }
        const uint32_t type = load32(b.body + 4);
        if (type < 6 && load32(body + 4) < 6) continue;
        if (type >= 5 && (int32_t)load32(b.part + 0xC) < (int32_t)load32(me.part + 0xC)) continue;      /* that one finds the pair */
        stamp = (stamp ^ b.shape) * 16777619u ^ load32(b.part + 0x14);
        if (!q) continue;
        /* the axis with the least overlap, four corners */
        alignas(16) float a0[4], a1[4], b0[4], b1[4];
        _mm_store_ps(a0, lo); _mm_store_ps(a1, hi); _mm_store_ps(b0, l); _mm_store_ps(b1, h);
        int axis = 2; float least = 1e9f, sign = 1;
        for (int i = 0; i < 3; i++) {
            const float up = b1[i] - a0[i], down = a1[i] - b0[i], d = up < down ? up : down;
            if (d < least) { least = d; axis = i; sign = up < down ? 1.f : -1.f; }
        }
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (int k = 0; k < 4 && used < 63; k++) {
            uint8_t* const r = out + 256 * used++;
            memset(r, 0, 256);
            float p[3], n[3] = {0, 0, 0};
            n[axis] = sign;
            p[axis] = sign > 0 ? a0[axis] : a1[axis];
            p[u] = k & 1 ? fminf(a1[u], b1[u]) : fmaxf(a0[u], b0[u]);
            p[v] = k & 2 ? fminf(a1[v], b1[v]) : fmaxf(a0[v], b0[v]);
            const Box* s[2] = {&me, &b};
            for (int i = 0; i < 2; i++) {
                be(r + 0x50 * i, s[i]->shape); be(r + 0x50 * i + 8, s[i]->node); be(r + 0x50 * i + 0xC, s[i]->node);
                for (int c = 0; c < 3; c++) {
                    bef(r + 0x50 * i + 0x10 + 4 * c, p[c]);
                    const float speed = get(s[i]->motion + 0x10, c);
                    bef(r + 0x50 * i + 0x30 + 4 * c, speed);
                }
            }
            for (int c = 0; c < 3; c++) { const float d = get(me.motion + 0x10, c) - get(b.motion + 0x10, c); bef(r + 0xB0 + 4 * c, d); bef(r + 0xA0 + 4 * c, n[c]); }
            be(r + 0xC0, 7);                               /* (as the look gives every contact but a swept one: job213_contact.h) */ bef(r + 0xC4, -least); bef(r + 0xC8, 0.5f); bef(r + 0xCC, 0.1f); be(r + 0xD4, type >= 6 && s_dying ? 1u : 0u);
            be(r + 0xE8, b.shape * 31 + (uint32_t)k); be(r + 0xEC, 1);
        }
    }
    if (q) {
        q->stamp = stamp; q->count = (uint16_t)used; q->status = 0; q->declined = 0;
        const uint32_t at = __atomic_fetch_add(q->contactsUsed, used * 256, __ATOMIC_ACQ_REL);
        if (at + used * 256 > q->contactsRoom) { q->status = 1; return stamp; }
        q->firstContact = at;
        memcpy(q->contacts + at, out, used * 256);
    }
    return stamp;
}
static void hostRun(pc_batch_fn fn, void* arg, uint32_t n) { for (uint32_t i = n; i--;) fn(arg, i); }     /* (any order: the last first) */
static uint32_t hostThreads() { return 0; }
static void hostNarrow(pc_narrow* q) { q->touchedCount = 0; q->count = 0; look(__builtin_bswap32(*(const uint32_t*)(q->record + 0x40)), q); }
static int yes() { return 1; }
/* (the clock, in short: every frame while promoted and half a second longer, else every s_beat-th, each object in its own frames;
 * tests/pc_physics/test_clock.cpp has the real one) */
static uint32_t leadOf(uint32_t o) { auto l = s_lead.find(o); return l != s_lead.end() && l->second ? l->second : o; }
static int tierOf(uint32_t o) { o = leadOf(o); return s_promoted.count(o) && s_promoted[o] > s_frame ? 0 : 1; }
static void promote(uint32_t o, float s) { o = leadOf(o); const uint32_t until = s_frame + 1 + (uint32_t)((s + 0.5f) / s_dt); if (until > s_promoted[o]) s_promoted[o] = until; }
static void setLead(uint32_t o, uint32_t l) { s_lead[o] = l == o ? 0 : l; }
static void steady(uint32_t, float) {}
static void forget(uint32_t o) { s_lead[o] = 0; s_promoted[o] = 0; promote(o, 0); }
static bool s_noSerial;
static uint32_t serialOf(uint32_t o) { return s_noSerial ? 0 : s_serial[o]; }
static std::map<Addr, float> s_step;                       /* an object's last step */
static bool s_oddDue; static float s_dueStep;
static int due(uint32_t o, float* dt) { if (s_oddDue) { *dt = s_dueStep; return 1; } if (s_ran[o] != s_frame) { *dt = 0; return 0; } *dt = s_step[o]; return 1; }
static int s_entered;
static void enterTime(float dt) { if (s_entered++ || !(dt > 0)) bad("another's time is on, or none", s_entered, dt); storeFloat(kClock + 8, dt); }
static void leaveTime() { if (--s_entered) bad("nobody's time was on"); storeFloat(kClock + 8, s_dt); }

static bool s_oddClock; static float s_oddStep;

/* ---- the game's functions the code calls ---- */
static Addr s_pairs;                                       /* free pairs */
static Addr pairOf(Addr a, Addr b)
{
    for (Addr l = load32(a + 0x7C); l; l = load32(l + 8)) if (load32(l + 4) == b) return load32(l);
    Addr p = s_pairs;
    if (p) s_pairs = load32(p); else p = take(0x30);
    memset(vm_base + p, 0, 0x30);
    /* a body's list: links {pair, the other body, next} */
    store32(p + 4, p); store32(p + 8, b); store32(p + 0xC, load32(a + 0x7C)); store32(a + 0x7C, p + 4);
    store32(p + 0x10, p); store32(p + 0x14, a); store32(p + 0x18, load32(b + 0x7C)); store32(b + 0x7C, p + 0x10);
    return p;
}
static const Addr kWalkers = 0x01E00000;                   /* the game's list of {where, next}: the walks that are on */
static void unlinkPair(Addr at, Addr pair)
{
    for (; load32(at); at = load32(at) + 8) {
        const Addr link = load32(at);
        if (load32(link) != pair) continue;
        for (Addr w = load32(kWalkers); w; w = load32(w + 4)) if (load32(w) == link + 8) store32(w, at);
        store32(at, load32(link + 8));
        return;
    }
    bad("a pair that is not in its body's list");
}
/* (vtable +0x94 with 1, 0x325958: the object is updated again. Its next update wakes the body, 0x324388) */
static std::map<Addr, bool> s_active;
static void wakeBody(Addr body) { s_active[body] = true; if (load32(body + 4) != 6) return; unlist(body); enlist(body, 7); store8(body + 0x78, 0); }
static void freeContact(Addr k) { store32(k, load32(P + 0x20)); store32(P + 0x20, k); store32(P + 0x3C, load32(P + 0x3C) - 1); }
static void shift(Addr body, int with)                     /* with 1: velocity and the way it makes in a step; 2: velocity; 3: place */
{
    const Box& b = *boxOfBody(body);
    Vec lo, hi; boxOf(b, lo, hi);
    const Vec d = loadVec(body + 0x30);
    if (!finite3(d)) bad("a push that is no number");
    if (with != 3) storeVec(b.motion + 0x10, w0(add(loadVec(b.motion + 0x10), d)));
    if (with != 2) { storeVec(b.node + 0x90, add(loadVec(b.node + 0x90), w0(with == 1 ? mul(d, splat(loadFloat(kClock + 8))) : d))); moved(b, lo, hi); }
    put(body + 0x30, 0, 0, 0); put(body + 0x40, 0, 0, 0);
    s_active[body] = true;
}
namespace game {
void call(ppu_context* c, Method m, uint32_t)
{
    s_calls++;
    const Addr a = argInt(c, 3), b = argInt(c, 4);
    switch (m.code) {
    case kNodeChanged: return;
    case kNodeClass: c->gpr[3] = s_class; return;
    case 0x004B863C: {                                     /* a contact into its pair */
        const Addr p = pairOf(load32(load32(b) + 4), load32(load32(b + 0x50) + 4));
        store32(b + 0xF0, load32(p)); store32(p, b); return;
    }
    case 0x004B8410: {                                     /* a pair is freed (r4: the pair) */
        for (Addr k = load32(b), next; k; k = next) { next = load32(k + 0xF0); freeContact(k); }
        unlinkPair(load32(b + 8) + 0x7C, b); unlinkPair(load32(b + 0x14) + 0x7C, b);
        store32(b, s_pairs); s_pairs = b; return;
    }
    case 0x00292934: wakeBody(a); return;
    case 0x004E8198: for (int i = 0; i < 64; i++) { const Addr k = take(0x100); store32(k, load32(P + 0x20)); store32(P + 0x20, k); } return;
    case 0x004B1CDC: return;
    case 0x004B1B04:                                       /* a contact's velocities as they are now */
        for (int s = 0; s < 2; s++) storeVec(a + 0x50 * s + 0x30, w0(loadVec(load32(load32(a + 0x50 * s + 0xC) + 0xF4) + 0x10)));
        storeVec(a + 0xB0, w0(sub(loadVec(a + 0x30), loadVec(a + 0x80)))); return;
    case 0x00295BF0: shift(a, 1); return;
    case 0x002960D0: shift(a, 2); return;
    case 0x002963B8: shift(a, 3); return;
    case 0x004AB0E8:
        if (s_oddClock) storeFloat(kClock + 8, s_oddStep);     /* (the clock reads nonsense when the time of the update is asked for) */
        returnVec(c, loadVec(load32(a + 0xF4) + 0x10)); return;
    case 0x004ACB98: returnVec(c, loadVec(load32(a + 0xF4) + 0x20)); return;
    case 0x00294E94:                                       /* asleep */
        if (load32(a + 4) != 7) return;
        unlist(a); enlist(a, 6); store8(a + 0x78, 1); s_active[a] = false; put(boxOfBody(a)->motion + 0x10, 0, 0, 0); return;
    case 0x0029AE50: {                                     /* the deepest one of the first priority: its pair lets go */
        const uint32_t n = argInt(c, 6); const Addr list = argInt(c, 7), nodes = argInt(c, 8);
        float deepest = (float)c->fpr[1]; int32_t prio = 3; Addr one = 0;
        for (uint32_t i = 0; i < n; i++) {
            const Addr k = load32(list + 4 * i); const float d = loadFloat(nodes + 44 * i + 0x14); const int32_t q = (int32_t)load32(k + 0xD4);
            if (!(load32(k + 0xC0) & b) || q > prio) continue;
            if (d < (q < prio ? (float)c->fpr[1] : deepest)) { one = k; deepest = d; prio = q; }
        }
        if (!one) { c->gpr[3] = 0xFFFFFFFFu; return; }
        const Addr p1 = load32(one + 0xC), p2 = load32(one + 0x5C);
        uint32_t left = n;
        for (uint32_t i = 0; i < left;) {
            const Addr k = load32(list + 4 * i), a1 = load32(k + 0xC), a2 = load32(k + 0x5C);
            if (!((p1 == a1 || p1 == a2) && (p2 == a1 || p2 == a2))) { i++; continue; }
            left--; store32(list + 4 * i, load32(list + 4 * left)); store32(list + 4 * left, k);
        }
        const Addr pair = pairOf(load32(p1 + 0x138), load32(p2 + 0x138));
        store8(pair + 0x1C, 1);
        for (Addr k = load32(pair), next; k; k = next) { next = load32(k + 0xF0); store32(k + 0xF0, 0); freeContact(k); }
        store32(pair, 0);
        c->gpr[3] = left; return;
    }
    case 0x006637F8: case 0x004E73F8: case 0x004E7568: case 0x001BF4C4: return;
    default: printf("the test has no function %08X\n", m.code); exit(1);
    }
}
}
extern "C" void ppu_lean_st32(uint32_t a, uint32_t v) { (void)a; (void)v; abort(); }
extern "C" void ppu_lean_st8(uint32_t a, uint8_t v) { (void)a; (void)v; abort(); }
extern "C" void ppu_lean_st16(uint32_t a, uint16_t v) { (void)a; (void)v; abort(); }

/* ---- a frame as the world's tick makes it ---- */
static ppu_context s_c;
static void enter(uint32_t r4) { s_c.gpr[1] = 0x01F00000; s_c.gpr[2] = kToc; s_c.gpr[3] = P; s_c.gpr[4] = r4; }
static void step()
{
    enter(0);
    if (!step_run(&s_c)) bad("the step did not run");
    /* every body's signature is what a fresh look finds, with the order made here again */
    std::vector<const Box*> order;
    for (const Box& b : s_boxes) if (!b.gone && load32(b.body + 4) >= 5) order.push_back(&b);
    auto before = [](const Box* x, const Box* y) { const int kx = (int32_t)(load32(x->body + 8) << 16) >> 26, ky = (int32_t)(load32(y->body + 8) << 16) >> 26; return kx != ky ? kx < ky : load32(x->body) < load32(y->body); };
    for (size_t i = 1; i < order.size(); i++) for (size_t j = i; j && before(order[j], order[j - 1]); j--) std::swap(order[j], order[j - 1]);
    for (size_t i = 0; i < order.size(); i++) store32(order[i]->part + 0xC, (uint32_t)i);
    for (const Box* b : order) if (look(b->body, 0) != load32(b->body + 0x60)) bad("a body was left alone and something had changed", b->body, load32(b->body + 4));
    for (const Box* b : order) store32(b->part + 0xC, 0x7FFFFFFFu);
}
static void pass(uint32_t flags)
{
    enter(flags);
    if (!islands_run(&s_c)) bad("the piles did not run");
    if (s_c.gpr[1] != 0x01F00000) bad("the stack");
}
static uint64_t s_waited, s_updates;
static uint32_t s_beat = 1;                                /* bodies are updated every so many frames */
static void frame()
{
    s_frame++;
    storeFloat(kClock, s_dt); storeFloat(kClock + 8, s_dt);
    static double left; left += 1440.0 * s_dt; const uint32_t ticks = (uint32_t)left; left -= ticks; store32(kClock + 4, load32(kClock + 4) + ticks);      /* 0x89610 */
    step();
    for (Box& b : s_boxes) if (!b.gone) store32(b.part + 0x18, load32(b.part + 0x14));
    for (Box& b : s_boxes) {
        if (b.gone) continue;
        if (load32(b.body + 4) == 6 && s_active[b.body]) wakeBody(b.body);
        const uint32_t type = load32(b.body + 4);
        if (type != 7 && type != 5) continue;
        if (type == 7 && (s_frame + (leadOf(b.node) >> 5)) % s_beat && tierOf(b.node)) { s_waited++; continue; }
        const uint32_t since = s_frame - s_ran[b.node];
        const float dt = s_dt * (float)(since <= s_beat ? since : 1u);     /* (it slept) */
        s_ran[b.node] = s_frame; s_updates++; s_step[b.node] = dt;
        s_serial[b.node]++;
        Vec v = loadVec(b.motion + 0x10);
        if (type == 7) v = add(v, _mm_setr_ps(0, 0, -980.0f * dt, 0));
        storeVec(b.motion + 0x10, v);
        if (b.tips) {                                      /* a cube of 1 m about its edge: 3 g / (4 r) sin(lean); exact enough at any step */
            for (int k = 0; k < 64; k++) { const float h = dt / 64, was = b.turn; b.turn += 10.4f * sinf(b.lean) * h; b.lean += 0.5f * (was + b.turn) * h; }
            put(b.motion + 0x20, 0, b.turn, 0);
        }
        if (type == 5 && !nonzero(v)) continue;
        Vec lo, hi; boxOf(b, lo, hi);
        storeVec(b.node + 0x90, add(loadVec(b.node + 0x90), w0(mul(v, splat(dt)))));
        moved(b, lo, hi);
    }
    pass(1);
    step();
    pass(6);
    static std::map<Addr, int> hanging;
    for (const Box& b : s_boxes) {
        if (b.gone) continue;
        const Vec p = loadVec(b.node + 0x90), v = loadVec(b.motion + 0x10);
        if (!finite3(p) || !finite3(v)) { bad("no number", b.body); continue; }
        if (!b.fixed && get(b.node + 0x90, 2) - b.half[2] < -30) bad("through the floor", get(b.node + 0x90, 2), b.half[2]);
        if (load32(b.body + 4) != 6) { hanging[b.body] = 0; continue; }
        Vec lo, hi; boxOf(b, lo, hi);
        bool held = false;
        for (const Box& o : s_boxes) {
            if (o.body == b.body || o.gone) continue;
            Vec l, h; boxOf(o, l, h);
            held |= boxesMeet(lo, hi, l, h) && get(o.node + 0x90, 2) < get(b.node + 0x90, 2);
        }
        if (held) hanging[b.body] = 0;
        else if (++hanging[b.body] > 3) bad("asleep in the air", get(b.node + 0x90, 2), hanging[b.body]);
    }
}
static void putPlace(Addr cole, float x, float y, float z) { storeFloat(cole + 0x1560, x); storeFloat(cole + 0x1564, y); storeFloat(cole + 0x1568, z); }
static uint32_t awake() { uint32_t n = 0; for (const Box& b : s_boxes) n += !b.gone && load32(b.body + 4) == 7; return n; }
static void clear(const char* name)
{
    s_scene = name; s_boxes.clear(); s_promoted.clear(); s_active.clear(); s_lead.clear(); s_ran.clear();
    memset(vm_base + P, 0, 0x70000);
    store32(P + 0xC, 1); store32(P + 0x20, 0); s_pairs = 0;
    static const Addr far = take(0x1600);                  /* Cole, a kilometre away and in nobody's lists */
    putPlace(far, 100000, 0, 0); store32(kColePointer, far);
    g_changed.n = 0; g_changedAll = true; s_beat = 1; s_dying = false;
    g_counts = Counts{};
    add(0, 0, -50, 50000, 50000, 50, 1, 0, 1e6f);          /* the floor (wide: a thrown box slides 100 m) */
}
static void run(uint32_t n) { for (uint32_t i = 0; i < n; i++) frame(); }
static void rest(const char* what)                         /* everything sleeps and costs nothing */
{
    if (awake()) bad(what, awake());
    run(4);
    const Counts k = g_counts; const uint64_t calls = s_calls;
    run(60);
    if (g_counts.islandsSolved != k.islandsSolved) bad("a sleeping pile is solved", (double)(g_counts.islandsSolved - k.islandsSolved));
    if (g_counts.looked - k.looked > (g_counts.bodies - k.bodies) / 30) bad("quiet bodies are looked at", (double)(g_counts.looked - k.looked), (double)(g_counts.bodies - k.bodies));
    if (s_calls != calls) bad("game calls at rest", (double)(s_calls - calls));
    printf("%-34s at rest: 60 frames, %llu bodies, looked at %llu, in piles %llu, solved %llu, game calls %llu\n", s_scene, (unsigned long long)(g_counts.bodies - k.bodies),
           (unsigned long long)(g_counts.looked - k.looked), (unsigned long long)(g_counts.bodiesInPiles - k.bodiesInPiles), (unsigned long long)(g_counts.islandsSolved - k.islandsSolved), (unsigned long long)(s_calls - calls));
}
/* the direct solver's steps a pile, the sweeps of a large one: of this scene, added to these */
struct Effort { uint64_t small, steps, large, sweeps, unstuck; };
static void add(Effort& e) { const Counts& k = g_counts; e.small += k.islandsSolved - k.large; e.steps += k.smallSteps; e.large += k.large; e.sweeps += k.largeSweeps; e.unstuck += k.unstuck; }
static void say(const char* what, const Effort& e) { printf("%-34s %llu small piles, %.3f steps each; %llu large ones, %.3f sweeps; %llu pairs let go\n", what, (unsigned long long)e.small, e.small ? (double)e.steps / (double)e.small : 0.0, (unsigned long long)e.large, e.large ? (double)e.sweeps / (double)e.large : 0.0, (unsigned long long)e.unstuck); }
static float rnd(float a, float b) { static uint32_t r = 99; r = r * 1664525u + 1013904223u; return a + (b - a) * (float)(r >> 8) / 16777216.0f; }

/* ---- the same at every frame rate ---- */
static const uint32_t kRates[] = {30, 60, 120, 300};
/* boxes on their edge, let go past the balance or coming up to it and turning round before it */
static void tipping()
{
    struct Start { float past, turnsAt; };                 /* degrees; turnsAt: 0 = let go there, else it comes from there up to `past` and falls back */
    for (const uint32_t fps : kRates) for (int near = 0; near < 2; near++) for (const Start& s : {Start{2, 0}, Start{3, 0}, Start{5, 0}, Start{4, 6}, Start{6, 9}}) {
        clear("a box that tips over slowly");
        s_dt = 1.0f / (float)fps;
        if (near) putPlace(load32(kColePointer), 900, 0, 100);
        { Box& b = add(0, 0, 50, 50, 50, 50, 7, 1, 100); run(1); b.tips = true; const float at = (s.turnsAt ? s.turnsAt : s.past) * 0.0174533f, to = s.past * 0.0174533f;
          b.lean = at; b.turn = s.turnsAt ? -sqrtf(2 * 10.4f * (cosf(to) - cosf(at))) : 0.0f; }
        uint32_t frames = 0;
        const Box& b = s_boxes[1];
        while (b.lean < 0.785f && load32(b.body + 4) == 7 && frames < 5 * fps) { frame(); frames++; }
        if (b.lean < 0.785f) bad(load32(b.body + 4) == 6 ? "it sleeps on its edge" : "it does not fall", fps, b.lean / 0.0174533f);
    }
    /* what lies still sleeps soon, and at the same time at 60 and above */
    for (const uint32_t fps : kRates) {
        clear("a box that lies still");
        s_dt = 1.0f / (float)fps;
        add(0, 0, 50, 50, 50, 50, 7, 1, 100);
        uint32_t frames = 0;
        while (awake() && frames < 5 * fps) { frame(); frames++; }
        const float took = (float)frames * s_dt;
        printf("%-34s %3u frames a second: asleep after %u frames, %.3f s\n", s_scene, fps, frames, took);
        if (took < 0.099f || took > 0.27f) bad("it takes another time to sleep", fps, took);
    }
    /* the clock without a number, or with one that is none of a frame; objects the clock does not know */
    for (const float step : {NAN, 0.0f, -1.0f, INFINITY, 1e30f}) {
        clear("a clock that is wrong");
        s_dt = 1.0f / 300;
        add(0, 0, 50, 50, 50, 50, 7, 1, 100);
        s_noSerial = s_oddClock = true; s_oddStep = step;
        run(4);
        if (!awake()) bad("asleep after four updates", step);
        run(60);
        if (step > 0 ? awake() != 0 : awake() != 1) bad("a time that is none counts, or a long one does not", step, awake());
        s_oddClock = false;
        run(60);
        if (awake()) bad("it never sleeps after that", step);
        s_noSerial = false;
    }
    s_dt = 1.0f / 60;
}
/* a heap of more than 76 contacts away from Cole: 30 updates a second, whatever the screen. Every solve starts from the last one's pushes */
static void heaps()
{
    double first = 0;
    for (const uint32_t fps : kRates) {
        clear("a heap away from Cole");
        s_dt = 1.0f / (float)fps; s_beat = fps / 30;
        for (int i = 0; i < 30; i++) { const int z = i / 5, x = i % 5; add(101.0f * (float)x + (z & 1 ? 45.0f : 0.0f), 0, 51.0f + 101.5f * (float)z, 50, 50, 50, 7, 1, 50.0f + 13.0f * (float)i); }
        for (uint32_t f = 0; f < 500 * s_beat; f++) {
            if (f == 300 * s_beat) g_counts = Counts{};
            put(s_boxes.back().motion + 0x20, 0, 0, 0.05f);     /* the last one turns a little for ever: nobody sleeps */
            frame();
        }
        const double warm = (double)g_counts.warm / (double)(g_counts.warm + g_counts.late + !g_counts.warm), sweeps = g_counts.large ? (double)g_counts.largeSweeps / (double)g_counts.large : 0.0;
        printf("%-34s %3u frames a second: %llu solves of up to %u contacts, %.1f%% of the kept pushes are used, %.1f sweeps, %llu not still, worst %.2f\n", s_scene, fps, (unsigned long long)g_counts.large, g_counts.contactsMost, 100 * warm, sweeps, (unsigned long long)g_counts.largeOpen, (double)g_counts.checkWorst);
        if (!g_counts.large || g_counts.contactsMost <= 76) bad("no large heap", g_counts.contactsMost);
        if (warm < 0.9) bad("the last pushes are thrown away", fps, warm);
        if (fps == 30) first = sweeps; else if (sweeps > 1.5 * first + 1) bad("more sweeps than at 30", sweeps, first);
        for (const Box& b : s_boxes) if (!b.fixed && get(b.node + 0x90, 2) - b.half[2] < -3) bad("pressed into the floor", get(b.node + 0x90, 2) - b.half[2]);
        put(s_boxes.back().motion + 0x20, 0, 0, 0);
        run(30 * s_beat);
        rest("still awake");
    }
    s_dt = 1.0f / 60; s_beat = 1;
}
/* ten seconds of sleep: a body's turn comes every 1 to 1.35 s, not every so many frames */
static void turns()
{
    for (const uint32_t fps : kRates) {
        clear("the turns of what sleeps");
        s_dt = 1.0f / (float)fps;
        for (int i = 0; i < 8; i++) add(300.0f * (float)i, 0, 50, 50, 50, 50, 7, 1, 100);
        run(fps);
        if (awake()) bad("still awake", awake());
        const Counts k = g_counts;
        run(10 * fps);
        const double looks = (double)(g_counts.looked - k.looked) / 8, piles = (double)(g_counts.bodiesInPiles - k.bodiesInPiles) / 8;
        printf("%-34s %3u frames a second: in 10 s each is looked at %.1f times, its pile %.1f\n", s_scene, fps, looks, piles);
        if (looks < 6 || looks > 10.5 || piles < 12 || piles > 21) bad("not by the clock", looks, piles);      /* (a pile: in both passes) */
    }
    s_dt = 1.0f / 60;
}
/* what a body of a lower rank does to one of a higher rank: it is a wall to it */
static float bottom(const Box& b) { return get(b.node + 0x90, 2) - b.half[2]; }
static void pressed()
{
    for (const uint32_t fps : kRates) for (int dying = 0; dying < 2; dying++) for (float above : {0.0f, 3.0f, 7.0f, 15.0f}) for (float in : {5.0f, 25.0f, 45.0f}) for (float speed : {-300.0f, -1500.0f, -3000.0f}) {
        if (-speed / (float)fps > 60) continue;            /* (the floor is 1 m thick, and what is that fast the game sweeps, 0x4B7AC4: there is none of it here) */
        clear("a heavy one comes down on it");
        s_dt = 1.0f / (float)fps; s_dying = dying;
        const Box thing = add(0, 0, 30 + above, 40, 40, 30, 7, 2, 200);
        const Box heavy = add(10, 5, 60 + above + 50 - in, 50, 50, 50, 7, 0, 900);
        put(heavy.motion + 0x10, 0, 0, speed);
        float lowest = 0;
        for (uint32_t f = 0; f < 3 * fps; f++) { frame(); lowest = fminf(lowest, fminf(bottom(thing), bottom(heavy))); }
        if (lowest < -21) bad("pressed into the floor", fps, lowest);
        if (bottom(thing) < -3 || bottom(heavy) < -3) bad("it lost the floor", bottom(thing), bottom(heavy));
    }
    /* the same, one pile: 1 kg under a ton */
    for (const uint32_t fps : kRates) for (float mass : {1.0f, 5.0f, 50.0f}) {
        clear("a ton on something light");
        s_dt = 1.0f / (float)fps;
        const Box thing = add(0, 0, 21, 20, 20, 20, 7, 1, mass);
        const Box heavy = add(5, 0, 140, 60, 60, 60, 7, 1, 1000);
        put(heavy.motion + 0x10, 0, 0, -400);
        float lowest = 0;
        for (uint32_t f = 0; f < 5 * fps; f++) { frame(); lowest = fminf(lowest, bottom(thing)); }
        if (lowest < -21 || bottom(thing) < -3) bad("it lost the floor", lowest, bottom(thing));
        if (bottom(heavy) < 30) bad("it does not carry", mass, bottom(heavy));
    }
    /* a fast screen, and updates 30 times a second: an impact is answered once, not in every frame until the next update */
    for (const uint32_t fps : kRates) for (int kind : {0, 1, 2}) for (float speed : {-300.0f, -1200.0f}) {
        clear("hit between its updates");
        s_dt = 1.0f / (float)fps; s_beat = fps / 30;
        add(0, 0, 40, 60, 60, 40, 7, 1, 150);
        run(fps / 2);
        const Box b = add(20, 0, 200, 40, 40, 40, 7, kind, 400);
        put(b.motion + 0x10, 0, 0, speed);
        float up = 0;
        for (uint32_t f = 0; f < 2 * fps; f++) { frame(); for (const Box& o : s_boxes) if (!o.fixed) up = fmaxf(up, get(o.motion + 0x10, 2)); }
        if (up > 0.35f * -speed + 60) bad("thrown", up, speed);
    }
    s_beat = 1;
    /* 3.5 cm too little room under something that rests on others: nothing can be done about it, and nothing is */
    for (const uint32_t fps : kRates) {
        clear("squeezed");
        s_dt = 1.0f / (float)fps;
        for (int side = -1; side < 2; side += 2) add(150.0f * (float)side, 0, 50, 30, 60, 50, 7, 0, 400);
        add(0, 0, 111, 200, 60, 12, 7, 0, 300);
        run(fps);
        add(0, 0, 51, 40, 40, 51, 7, 2, 100);
        run(3 * fps); rest("still awake");
        if (bottom(s_boxes.back()) < -1.5f) bad("it is the floor that gives", bottom(s_boxes.back()));
    }
    /* steps of its updates that are none, in a heap that is hit */
    for (const float step : {NAN, 0.0f, -1.0f, INFINITY, 1e30f}) {
        clear("steps that are none");
        for (int i = 0; i < 24; i++) add(rnd(-200, 200), rnd(-200, 200), rnd(60, 900), rnd(20, 60), rnd(20, 60), rnd(20, 60), 7, i % 3, rnd(1, 1000));
        run(60);
        s_oddDue = true; s_dueStep = step;
        run(120);
        s_oddDue = false;
        run(600);
        for (const Box& b : s_boxes) if (!b.fixed && bottom(b) < -3) bad("it lost the floor", step, bottom(b));
    }
    s_dt = 1.0f / 60;
}
/* anything, thrown together: of three ranks or one, dying or not, updated in every frame or 30 times a second */
static void anything(int seeds)
{
    for (const uint32_t fps : kRates) {
        Effort e{};
        float deepest = 0, up = 0;
        for (int seed = 0; seed < seeds; seed++) {
            const bool wild = seed & 1;
            clear(wild ? "anything, of any weight" : "anything");
            s_dying = seed >> 1 & 1; s_dt = 1.0f / (float)fps; s_beat = seed % 3 ? fps / 30 : 1;
            for (int i = 0; i < 40; i++) {
                const float h = rnd(20, 60);
                const Addr m = add(rnd(-400, 400), rnd(-400, 400), rnd(50, 1500), h, rnd(20, 60), rnd(20, 60), 7, seed % 5 == 4 ? 1 : (int)rnd(0, 2.99f), wild ? rnd(1, 1000) : rnd(150, 500)).motion;
                put(m + 0x10, rnd(-500, 500), rnd(-500, 500), rnd(-500, 500));
            }
            auto look = [&](uint32_t n) { for (uint32_t i = 0; i < n; i++) { frame(); for (const Box& b : s_boxes) if (!b.fixed && !b.gone) { deepest = fminf(deepest, bottom(b)); up = fmaxf(up, get(b.motion + 0x10, 2)); } } };
            for (int k = 0; k < 6; k++) {
                look(50 * fps / 30);
                Box& b = s_boxes[1 + (size_t)rnd(0, 38.9f)];
                if (b.gone) continue;
                if (k == 2) { put(b.motion + 0x10, 1e9f, NAN, -1e30f); wakeBody(b.body); offTheWorld(b); }      /* nonsense, and gone in the same frame */
                else if (k & 1) offTheWorld(b);
                else { wakeBody(b.body); put(b.motion + 0x10, rnd(-2000, 2000), rnd(-2000, 2000), 500); }
            }
            look(450 * fps / 30);
            for (const Box& b : s_boxes) if (!b.fixed && !b.gone && bottom(b) < -6) bad("it lost the floor", b.node, bottom(b));
            add(e);
            /* (what is dying may push a heavy one only so hard, the game's rule for all contacts but the most important: what lies on something
             * 20 times lighter sinks into it, is put back and never sleeps) */
            if (!wild || !awake()) rest("still awake");
        }
        char what[64]; snprintf(what, sizeof what, "%d heaps, %u frames a second", seeds, fps);
        say(what, e); printf("%-34s the deepest in the floor %.1f cm, the fastest upwards %.0f cm/s\n", what, (double)-deepest, (double)up);
    }
    s_dt = 1.0f / 60; s_beat = 1;
}

int main(int argc, char** argv)
{
    vm_base = (uint8_t*)_aligned_malloc(kMemory, 65536);
    memset(vm_base, 0, s_top);                             /* (take clears the rest) */
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    /* the game's variables they read */
    store32(kToc - 0x7944, kData); store32(kToc - 0x7AAC, kData); store32(kToc - 0x7D28, 0x01E18000); store32(0x01E18000 - 0x7FCC, 0x01E00010);
    store32(kData - 0x7FFC, kWalkers); store32(kData - 0x7FD0, 0x01E00020); store32(0x01E00020, 0x004B75A0); store32(kData - 0x7FC0, 0x01E00024); store32(0x01E00024, 0x0001DF74);
    store32(kData - 0x7FC8, 0x01E00040); store32(kData - 0x7FC4, 0x01E00050); put(0x01E00040, 3e38f, 3e38f, 3e38f); put(0x01E00050, -3e38f, -3e38f, -3e38f);
    storeFloat(kData - 0x7F48, -2.0f);
    s_vtable = take(0x100); s_class = take(0x10); store32(s_class + 4, 61);
    const Addr d1 = take(8), d2 = take(8); store32(d1, kNodeChanged); store32(d1 + 4, kToc); store32(d2, kNodeClass); store32(d2 + 4, kToc);
    store32(s_vtable + 0xD4, d1); store32(s_vtable + 0x10, d2);
    static pc_phys_host host;
    host.size = sizeof host; host.run = hostRun; host.threads = hostThreads; host.narrow_on = yes; host.query_on = yes; host.narrow = hostNarrow;
    host.wc_on = yes; host.wc_tier = tierOf; host.wc_promote = promote; host.wc_serial = serialOf; host.wc_lead = setLead; host.wc_steady = steady; host.wc_forget = forget; host.wc_due = due; host.wc_enter = enterTime; host.wc_leave = leaveTime;
    g_host = &host;
    g_on = Switches{true, true, true, true, false, true, false, true, true, true, !(argc > 1 && !strcmp(argv[1], "old")), !(argc > 1 && !strcmp(argv[1], "nofloor"))};
    store32(kClock + 4, 0xFFFFF000u);                      /* (the count goes round on the way) */

    clear("a tower of six");
    for (int i = 0; i < 6; i++) add(rnd(-5, 5), rnd(-5, 5), 55.0f + 105.0f * (float)i, 50, 50, 50, 7, 1, 100);
    run(600); rest("still awake");
    offTheWorld(s_boxes[1]);
    run(3);
    if (awake() < 5) bad("its support is gone and part of the tower sleeps", awake());
    run(400); rest("still awake after its bottom went");

    clear("a wall that is hit");
    for (int z = 0; z < 3; z++) for (int x = 0; x < 4; x++) add(-300.0f + 101.0f * (float)x, 0, 50.5f + 101.0f * (float)z, 50, 50, 50, 7, 1, 100);
    run(400); rest("still awake");
    { const Addr m = add(3000, 0, 60, 40, 40, 40, 7, 1, 300).motion; put(m + 0x10, -2500, 0, 200); }
    uint32_t most = 0;
    for (int i = 0; i < 120; i++) { frame(); if (awake() > most) most = awake(); }
    if (most < 5) bad("the wall was not woken", most);
    run(900); rest("still awake after the hit");

    clear("more than 76 contacts");
    for (int z = 0; z < 3; z++) for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) add(100.0f * (float)x, 100.0f * (float)y, 50.0f + 100.0f * (float)z, 50, 50, 50, 7, 1, rnd(50, 500));
    run(900); rest("still awake");

    /* one pile of about this many contacts, laid like bricks, masses of 20 to 2000 in any order */
    struct Heap { const char* name; int wide, deep, high; uint32_t from, to; };
    for (const Heap& h : {Heap{"76 contacts", 3, 1, 4, 60, 76}, Heap{"200 contacts", 5, 1, 6, 180, 230}, Heap{"500 contacts", 4, 3, 4, 450, 600}, Heap{"1500 contacts", 5, 5, 5, 1100, 2000}}) {
        clear(h.name);
        for (int z = 0; z < h.high; z++) for (int y = 0; y < h.deep; y++) for (int x = 0; x < h.wide; x++)
            add(101.0f * (float)x + (z & 1 ? 45.0f : 0.0f), 101.0f * (float)y + (z & 1 && h.deep > 1 ? 40.0f : 0.0f), 51.0f + 101.5f * (float)z, 50, 50, 50, 7, 1, rnd(1, 10) * rnd(20, 200));
        run(700);
        const uint32_t contacts = g_counts.contactsMost;
        if (contacts < h.from || contacts > h.to) bad("the scene has another number of contacts", contacts);
        printf("%-34s largest pile %u contacts, %.1f sweeps a solve, %llu of %llu not still, too deep %llu, worst left %.2f\n", s_scene, contacts, g_counts.large ? (double)g_counts.largeSweeps / (double)g_counts.large : 0.0,
               (unsigned long long)g_counts.largeOpen, (unsigned long long)g_counts.large, (unsigned long long)g_counts.unstuck, (double)g_counts.checkWorst);
        float top = 0;
        for (const Box& b : s_boxes) if (!b.fixed) { const float low = get(b.node + 0x90, 2) - b.half[2]; if (low < -3) bad("pressed into the floor", low); if (get(b.node + 0x90, 2) > top) top = get(b.node + 0x90, 2); }
        if (top < 50.0f + 97.0f * (float)(h.high - 1)) bad("the heap sank", top);
        if (g_counts.unstuck) bad("a contact of a heap at rest is called stuck", (double)g_counts.unstuck);
        rest("still awake");
        { const Addr m = add(2000, 20, 150, 40, 40, 40, 7, 1, 500).motion; put(m + 0x10, -1500, 0, 100); }     /* and is hit */
        run(900); rest("still awake after the hit");
        for (const Box& b : s_boxes) if (!b.fixed && get(b.node + 0x90, 2) - b.half[2] < -3) bad("pressed into the floor by the hit", get(b.node + 0x90, 2) - b.half[2]);
    }

    clear("a lift");
    { Box& lift = add(0, 0, 100, 200, 200, 10, 5, 0, 1e6f); lift.fixed = true; const Addr m = lift.motion; add(0, 0, 165, 50, 50, 50, 7, 1, 100); add(0, 0, 270, 50, 50, 50, 7, 1, 100);
      run(200); rest("still awake");
      put(m + 0x10, 0, 0, 100); run(100);
      const float z = get(s_boxes[2].node + 0x90, 2);
      if (z < 280) bad("the lift left them behind", z);
      put(m + 0x10, 0, 0, -100); run(100); put(m + 0x10, 0, 0, 0); run(200); rest("still awake on the lift");
      offTheWorld(s_boxes[1]); run(300); rest("still awake under the lift");
      if (get(s_boxes[2].node + 0x90, 2) > 60) bad("did not come down", get(s_boxes[2].node + 0x90, 2)); }

    clear("ranks");                                        /* the lower rank pushes the higher one, not the other way round */
    { add(0, 0, 50, 50, 50, 50, 7, 1, 100); add(0, 0, 155, 50, 50, 50, 7, 2, 1000); add(0, 0, 260, 50, 50, 50, 7, 3, 10); run(400); rest("still awake"); }

    /* the frames of a fast screen: away from Cole a body is updated in every 2nd, 4th, 8th of them. A pile has one step: it is
     * solved when that comes and not in between, stands as it does with every frame, and near Cole it gets every frame */
    for (int size : {5, 24, 60}) for (uint32_t beat : {2u, 4u, 8u}) for (int near = 0; near < 2; near++) {
        clear(near ? "a pile near Cole, some of the frames" : "a pile, some of the frames");
        s_dt = 1.0f / (30.0f * (float)beat); s_beat = beat;
        if (near) putPlace(load32(kColePointer), 900, 0, 100);
        const int wide = size == 5 ? 1 : 4, deep = size == 60 ? 3 : 1;
        for (int i = 0; i < size; i++) { const int z = i / (wide * deep), x = i % wide, y = i / wide % deep; add(101.0f * (float)x + (z & 1 ? 45.0f : 0.0f), 101.0f * (float)y, 53.0f + 104.0f * (float)z, 50, 50, 50, 7, 1, rnd(50, 500)); }
        uint64_t solved = 0, pushed = 0; uint32_t frames = 0;
        for (uint32_t f = 0; f < 50 * 30 * beat; f++) {
            const uint64_t was = g_counts.islandsSolved, still = g_counts.islandsStill, w = s_waited;
            if (f >= 100 * beat && f % (4 * beat) == 0 && f < 40 * 30 * beat)       /* the last box is nudged again and again: nobody sleeps */
                for (const Box& b : s_boxes) if (!b.fixed) { wakeBody(b.body); if (&b == &s_boxes.back()) put(b.motion + 0x10, f / (4 * beat) & 1 ? 15.0f : -15.0f, 0, 0); }
            std::vector<bool> up;                          /* (not those that wake in this frame) */
            for (const Box& b : s_boxes) up.push_back(load32(b.body + 4) == 7);
            frame();
            if (f < 200 * beat || f >= 40 * 30 * beat) continue;
            solved += g_counts.islandsSolved - was; pushed += g_counts.islandsStill - still; frames++;
            const bool some = s_waited != w;
            for (int y = 0; y < deep; y++) {               /* (the rows do not touch) */
                uint32_t ran = 0, waited = 0;
                for (int i = 0; i < size; i++) if (i / wide % deep == y && up[1 + i]) (s_ran[s_boxes[1 + i].node] == s_frame ? ran : waited)++;
                if (ran && waited && ran + waited == (uint32_t)(size / deep)) bad("some of a pile are updated and some are not", ran, waited);
            }
            if (near && some) bad("near Cole it misses a frame", (double)(s_waited - w));
        }
        float top = 0, lowest = 1e9f;
        for (const Box& b : s_boxes) if (!b.fixed) { const float z = get(b.node + 0x90, 2); if (z > top) top = z; if (z < lowest) lowest = z; }
        if (lowest < 47) bad("pressed into the floor", lowest);
        if (top < 50.0f + 97.0f * (float)((size - 1) / (wide * deep))) bad("the pile sank", top);
        printf("%-34s %2d boxes, every %u: solved %.2f a frame, left alone %.2f, piles that share %llu, largest %u contacts\n", s_scene, size, beat, (double)solved / frames, (double)pushed / frames, (unsigned long long)g_counts.shared, g_counts.contactsMost);
        if (!near && (!g_counts.shared || !pushed)) bad("its members do not share a step", (double)g_counts.shared, (double)pushed);
        rest("still awake");
        s_dt = 1.0f / 60;
    }

    clear("Cole's box");
    { Box& cole = add(0, 0, 90, 30, 30, 90, 5, 0, 100); cole.fixed = true; store32(kColePointer, cole.node); putPlace(cole.node, 0, 0, 90); const Addr m = cole.motion; add(-100, 0, 60, 50, 50, 50, 7, 1, 100);
      run(100); put(m + 0x10, -200, 0, 0); s_beat = 2; g_counts = Counts{}; run(60); put(m + 0x10, 0, 0, 0);
      if (!g_counts.together) bad("what Cole pushes is not updated with him");
      if (get(s_boxes[2].node + 0x90, 0) > -200) bad("Cole could not push it", get(s_boxes[2].node + 0x90, 0));
      run(300); rest("still awake"); }

    pressed();
    anything(argc > 2 ? atoi(argv[2]) : 12);
    tipping(); heaps(); turns();
    printf(s_bad ? "FAILED: %d\n" : "ok\n", s_bad);
    return s_bad != 0;
}
