/* Host test of walk_prepare.cpp and walk_jobs.cpp against the game's translated functions on made-up controllers: 0x1DBFA0 (with 0x1D9F90,
 * 0x1D9EB4, 0x1DAE50, 0x1DABF0, 0x269774, 0x27BB14), 0x1DB1CC, 0x1DE860's short way, 0x277F3C + 0x1DD4D0 over several frames, 0x352758.
 * Compared: the calls into the rest of the game with their values, and all memory after. Not part of the build: it needs those functions cut
 * out of work/port/recompiled and the game's ELF (argument 1). Exit 0 = good. */
#include "ppu_recomp.h"
#include <stdio.h>
#include "../characters_s4a.h"
#include "../containers.h"
#include "../game_functions.h"
#include "../math_leaves.h"
#include "../scene_nodes.h"
#include "../walk_clips.h"
#include "../walk_control.h"
#include "../walk_prepare.h"
extern "C" { int __cdecl rand(void); size_t __cdecl fread(void*, size_t, size_t, FILE*); int __cdecl fclose(FILE*); FILE* __cdecl fopen(const char*, const char*); }
using namespace game;
void func_001DBFA0(ppu_context*); void func_001DB1CC(ppu_context*); void func_00277F3C(ppu_context*); void func_001DD4D0(ppu_context*);
void func_00352758(ppu_context*); void func_001D9C80(ppu_context*); void func_001DE860(ppu_context*); void func_001DABF0(ppu_context*);

enum : uint32_t { MEM = 0x20000000, SIZE = 0x40000, A = MEM, N = MEM + 0x3000, SET = MEM + 0x6000, VT = MEM + 0x6400, PATH = MEM + 0x6800, POOL = MEM + 0x7000, ACT = MEM + 0x9000,
                  CLIPS = MEM + 0xC000, NAV = MEM + 0xE000, THINGS = MEM + 0x10000, M = MEM + 0x18000, RECORDS = MEM + 0x20000, RING = MEM + 0x1A000, RINGMEM = MEM + 0x30000 };
struct Call { uint32_t code; float v[12]; };
struct Log { Call c[96]; int n; } s_log, s_theirs;
static Call* note(uint32_t code, float a = 0, float b = 0, float d = 0)
{
    static Call none;
    if (s_log.n >= 96) return &none;
    Call* k = &s_log.c[s_log.n++];
    memset(k, 0, sizeof *k);
    k->code = code; k->v[0] = a; k->v[1] = b; k->v[2] = d;
    return k;
}
static int s_seed, s_outlines;
static uint32_t s_used = 0xE800;                                 /* how much of the memory the cases touch */
static uint32_t mix(uint32_t x) { return (uint32_t)(s_seed * 7919 + (int)x * 104729) * 2654435761u >> 16; }
static void outlineOf(ppu_context* c)                            /* a stand-in for 0x28CC30: records that depend on the thing's place and mesh */
{
    const Addr thing = argInt(c, 3), m = argInt(c, 4);
    s_outlines++;
    const Vec at = loadVec(thing + 0xE0);
    const uint32_t shape = load32(load32(thing + 0x14) + 0xB0), records = shape % 4;
    for (uint32_t r = 0; r < records; r++) {
        const uint32_t points = 3 + (shape >> (4 * r)) % 9;
        c->gpr[3] = m; c->gpr[4] = load32(thing + 0x100); c->gpr[5] = points;
        func_001D9C80(c);
        const Addr rec = (Addr)c->gpr[3];
        storeVec(rec, at); storeVec(rec + 0x10, add(at, one()));
        for (uint32_t k = 0; k < points; k++) { storeFloat(load32(rec + 0x2C) + 8 * k, first(at) + (float)(k * (r + 1))); storeFloat(load32(rec + 0x2C) + 8 * k + 4, first(lane<1>(at))); }
        if (points & 1) { store32(rec + 0x80 + 8 * points, 0); store32(rec + 0x84 + 8 * points, 0); }        /* (padding) */
    }
}
static void outlet(uint32_t code, ppu_context* c)
{
    const uint32_t r3 = argInt(c, 3), r4 = argInt(c, 4), r5 = argInt(c, 5), r6 = argInt(c, 6);
    const auto vec = [&](Call* k, int at, int reg) { float o[4]; _mm_storeu_ps(o, argVec(c, reg)); for (int i = 0; i < 3; i++) k->v[at + i] = o[i]; };
    switch (code) {
    case 0x27902C: note(code, (float)(r4 - MEM)); if (mix(1) & 1) store32(A + 0x7C4, 0); else store32(r4 + 0x10, 7); return;
    case 0x266E5C: { Call* k = note(code, (float)(r3 - MEM), (float)r4, (float)(r5 - MEM)); for (int i = 0; i < 4; i++) k->v[3 + i] = first(argVec(c, 2 + i)); return; }
    case 0x266DB8: vec(note(code, (float)(r3 - MEM), (float)(argInt(c, 7) - MEM)), 3, 2); store32(argInt(c, 7), 2); return;
    case 0x323C14: note(code, (float)r4, (float)r5, (float)r6); c->gpr[3] = mix(2) % 5 ? CLIPS : 0; return;
    case 0x21818: note(code, (float)(r3 - MEM), (float)(r4 - MEM), (float)c->fpr[1]); returnVec(c, splat((float)(mix(3) % 700) * 0.01f)); return;
    case 0x1F5C4: returnVec(c, _mm_setr_ps(1.1f, 1.2f, 0.9f, 1)); return;
    case 0x288EA8: vec(note(code, (float)(r3 - MEM)), 3, 2); c->gpr[3] = mix(4) % 5; return;
    case 0x324268: { Call* k = note(code, (float)r4, (float)(int32_t)r5, (float)r6); k->v[3] = (float)(r3 - MEM); const uint32_t w = mix(r4 + r5) % 9; c->gpr[3] = w > 5 ? 0 : ACT + 0x400 * w; return; }
    case 0x20368: { note(code, (float)(r3 - MEM));                /* an ended action's places let go of it */
        for (uint32_t s = 0x79C; s <= 0x7AC; s += 4) if (load32(A + s) == r3 && mix(r3 + s) % 4) { c->gpr[3] = A + s; const ppu_context k = *c; setHandle(c, A + s, 0); *c = k; }
        return; }
    case 0x26938: case 0x288B8: note(code, (float)(r3 - MEM), (float)(int32_t)r4); return;
    case 0x49990: note(code, (float)(r3 - MEM), (float)(r4 - MEM), (float)r5); return;
    case 0x1DDAC: note(code, (float)r3, (float)r4, (float)r5); c->fpr[1] = 1.25; return;
    case 0x2016C: note(code, (float)(r3 - MEM), (float)c->fpr[1]); return;
    case 0x4F2BC4: note(code, (float)r3); c->gpr[3] = mix(9) * 77777u; return;
    case 0x4E84D4: c->gpr[3] = MEM + 0x17000 + 16 * (r4 & 0xFF); return;
    case 0x38AC78: note(code, (float)(r3 - MEM)); return;
    case 0x777000: c->gpr[3] = load32(r3 + 0xC); return;
    case 0x670C24: c->gpr[3] = load32(r3 + 0x34); return;
    case 0x696994: c->gpr[3] = load32(r3 + 0x44); return;
    case 0x28D448: { const uint64_t r = c->gpr[1]; outlineOf(c); c->gpr[1] = r; return; }
    case 0x32B4FC: { Mat4 m = loadMat4(r4 + 0xB0); m.pos = add(m.pos, mul(loadVec(r4 + 0x200), splat((float)c->fpr[1]))); if ((int32_t)r6 != -1) note(code, -5); storeMat4(r3, m); return; }
    case 0x67A61C: return;
    default: note(code, -77); return;
    }
}
#define OUT(x) void func_00##x(ppu_context* c) { outlet(0x##x, c); }
OUT(27902C) OUT(266E5C) OUT(266DB8) OUT(323C14) OUT(021818) OUT(01F5C4) OUT(288EA8) OUT(324268) OUT(020368) OUT(026938) OUT(0288B8) OUT(049990) OUT(01DDAC) OUT(02016C) OUT(4F2BC4) OUT(4E84D4) OUT(38AC78)
OUT(38AE0C) OUT(6B486C) OUT(38AEB4) OUT(38ABA4) OUT(38B21C) OUT(0263D4) OUT(020430) OUT(277A00) OUT(277B58) OUT(4E7440) OUT(38B0EC)
/* 0x1DE860's cover curve: never on the short way */
OUT(1AD49C) OUT(04C80C) OUT(35AC44) OUT(1AD218) OUT(4E8064) OUT(1DE7E4) OUT(4F41C8) OUT(4F6B54) OUT(4EA460) OUT(35A608) OUT(324A00) OUT(4EB51C) OUT(547D00) OUT(1AD96C) OUT(1AEF1C) OUT(1AEC58)
OUT(62418C) OUT(38AAB8) OUT(634A20) OUT(4EC53C)
void func_004AB0E8(ppu_context* c) { node_get_velocity(c); }
void func_004AAF28(ppu_context* c) { node_get_position(c); }
void func_004AED48(ppu_context* c) { node_change_space(c); }
#undef ps3_indirect_call
extern "C" void ps3_indirect_call(ppu_context* c)
{
    if ((uint32_t)c->ctr == kNodeMotionCode) { storeMat4(argInt(c, 3), nodeMotion(c, Node{argInt(c, 4)})); return; }
    outlet((uint32_t)c->ctr, c);
}
namespace game {
bool g_nanCheck;
void nanHitAt(int, const char*, const char*, Addr, uint32_t) {}
bool groupOn(int) { return true; }
void heapFreeGlobal(ppu_context*, Addr) {}
Mat4 skinnedJointMotion(ppu_context* c, Node n, int32_t) { return nodeMotion(c, n); }
Vec entityScale(Addr, Addr) { return _mm_setr_ps(1.1f, 1.2f, 0.9f, 1); }
void ground_query_layer(ppu_context* c) { outlet(0x288EA8, c); }
void leanClips(ppu_context*, Addr, Vec, Vec, float) {}
void walkClips(ppu_context*, Addr, Vec, Vec, float) {}
void call(ppu_context* c, Method m, uint32_t) { outlet(m.code, c); }
}
static float rnd(float a, float b) { return a + (b - a) * (float)rand() / 0x7fff; }
static Vec rndVec(float m) { return _mm_setr_ps(rnd(-m, m), rnd(-m, m), rnd(-m, m), 1); }
static bool one_in(int n) { return rand() % n == 0; }
static uint32_t below(int n) { return (uint32_t)(rand() % n); }

static void makeNode(Addr n)
{
    store32(n, VT); store32(n + 0xC, n + 0x300); store32(n + 0x304, 20);
    store32(n + 0x14, n + 0x320); storeVec(n + 0x390, zero()); storeVec(n + 0x3A0, zero());
    storeVec(n + 0x90, rndVec(20));
    const Mat4 m = rotationScale(normalize4(rndVec(1)), splat(rnd(0.5f, 2)));
    storeVec(n + 0xB0, m.x); storeVec(n + 0xC0, m.y); storeVec(n + 0xD0, m.z); storeVec(n + 0xE0, w1(loadVec(n + 0x90)));
    store32(n + 0xF4, n + 0x450); store32(n + 0x454, n); storeVec(n + 0x460, one_in(3) ? zero() : rndVec(4)); storeVec(n + 0x470, rndVec(1));
}
static void methodAt(uint32_t slot, uint32_t code) { store32(VT + slot, VT + 0x200 + 2 * slot); store32(VT + 0x200 + 2 * slot, code); store32(VT + 0x204 + 2 * slot, 0x009DB730); }
static void world()
{
    memset(vm_base + MEM, 0, s_used);
    methodAt(4, 0x670C24); methodAt(0xC, 0x696994); methodAt(0x10, 0x777000); methodAt(0x58, 0x32B4FC); methodAt(0x64, kNodeMotionCode); methodAt(0xAC, 0x28D448);
    store32(0x00A2C504, 1000 + below(200)); storeFloat(0x00A2C508, rnd(0.004f, 0.033f));
    /* the handles' pool: free chunks */
    const Addr pool = MEM + 0x6F00;
    store32(load32(0x009DB730 - 0x7870) - 0x8000, pool);
    store32(pool + 0x20, POOL);
    for (uint32_t k = 0; k < 64; k++) store32(POOL + 16 * k, k < 63 ? POOL + 16 * (k + 1) : 0);
}
static void person()
{
    makeNode(N); makeNode(N + 0x1000);
    if (one_in(3)) { store32(N + 0x3C0, N + 0x1000); store32(N + 0x3C4, MEM + 0x6E00); store32(MEM + 0x6E00, MEM + 0x6E10); storeVec(N + 0x3D0, rndVec(9)); }
    if (!one_in(6)) { store32(N + 0x320 + 0x24, MEM + 0x6D00); store32(MEM + 0x6D00, 321); }
    store32(N + 0x11C, one_in(4) ? 0x80000000u : 0x7FFFFFFF);
    store32(N + 0x520, VT); store32(N + 0x554, one_in(4) ? 0xFFFFFFFFu : below(5)); store32(N + 0x564, 99);
    storeFloat(N + 0x7DC, rnd(0, 2)); storeFloat(N + 0x7E0, rnd(0, 2)); store32(N + 0x7E4, below(5)); store32(N + 0x7E8, below(9));
    store32(0x00A3C8F0 + 0x4C, NAV); store32(0x00A3C8F0 + 0x50, 4);
    for (uint32_t k = 0; k < 4; k++) { const Addr i = NAV + 0x100 + 0x100 * k; store32(NAV + 4 * k, i); store32(i + 0x78, below(16)); store32(i + 0xB4, below(16)); store32(i + 0x44, 2 + below(2)); store32(i + 0x80, 2 + below(2)); }
    store32(A + 0x74, N); store32(A + 4, 17); store32(A + 8, A); store32(A + 0x784, SET);
    for (uint32_t k = 0; k < 7; k++) store32(SET + 4 * k, one_in(4) ? 0xFFFFFFFFu : below(9));
    if (load32(SET) == 0xFFFFFFFFu) store32(SET, 3);
    storeFloat(SET + 0x1C, one_in(3) ? 0 : one_in(3) ? 1.0f : rnd(0.01f, 0.9f));
    for (uint32_t k = 0x28; k < 0x70; k += 4) storeFloat(SET + k, rnd(0.3f, 6));
    for (uint32_t k = 0x90; k < 0x9A; k++) store8(SET + k, one_in(2));
    store32(CLIPS + 0x34, CLIPS + 0x100); if (!one_in(9)) store32(CLIPS + 0x100, CLIPS + 0x110); store32(CLIPS + 0x110, 0); store32(CLIPS + 0x110, CLIPS + 0x120); store32(CLIPS + 0x160, CLIPS + 0x800);
    store32(CLIPS + 0x7C, CLIPS + 0x400); store32(CLIPS + 0x80, below(4));
    for (uint32_t r = 0; r < 3; r++) for (uint32_t k = 0; k < 11; k++) store32(CLIPS + 0x400 + 80 * r + 0x24 + 4 * k, one_in(3) ? 0xFFFFFFFFu : below(20));
    for (uint32_t k = 0; k < 20; k++) { storeVec(CLIPS + 0x800 + 48 * k + 0x10, rndVec(5)); storeFloat(CLIPS + 0x800 + 48 * k + 4, rnd(0.2f, 2)); }
    for (uint32_t k = 0; k < 6; k++) {
        const Addr x = ACT + 0x400 * k;
        store32(x, VT); store32(x + 0xC, x + 0x120); store32(x + 0x124, one_in(2) ? 0x10A : 0x108); store32(x + 0x14, x + 0x140); store32(x + 0x140 + 0x88, one_in(2) ? 0xFFFFFFFFu : below(9));
        store32(x + 0x74, 1);                                  /* (none playing: the PS3 goes on with address 0) */ store32(x + 0x60, x + 0x240); store32(x + 0x244, x + 0x260); store32(x + 0x260 + 0x14, 5); store32(x + 0x260 + 0x1C, x + 0x300); store32(x + 0x398, 6); store32(x + 0x39C, 7);
    }
}
static ppu_context* s_c;
static void hold(Addr place, Addr object) { setHandle(s_c, place, object); }

static uint8_t s_before[SIZE], s_after[SIZE];
static int s_bad;
static double s_worst;
static void compare(const char* name, int n, const uint32_t* skip = 0, int skips = 0)
{
    const char* what = 0;
    const auto differ = [&](float x, float y) { const float d = __builtin_fabsf(x - y), m = __builtin_fabsf(y); const float r = d / (m > 1 ? m : 1); if (!(r < 1e-3f)) return true; if (r > s_worst) s_worst = r; return false; };
    if (s_log.n != s_theirs.n) what = "number of calls";
    for (int k = 0; !what && k < s_log.n; k++) {
        if (s_log.c[k].code != s_theirs.c[k].code) what = "a call";
        for (int i = 0; i < 12 && !what; i++) if (differ(s_log.c[k].v[i], s_theirs.c[k].v[i])) what = "a value";
    }
    for (uint32_t k = 0; !what && k < s_used; k += 4) {
        uint32_t w; memcpy(&w, s_after + k, 4); w = __builtin_bswap32(w);
        const uint32_t m = load32(MEM + k);
        if (w == m) continue;
        bool left = false;
        for (int i = 0; i < skips; i++) left |= k == skip[i];
        if (left) continue;
        float x, y; memcpy(&x, &w, 4); memcpy(&y, &m, 4);
        if (differ(x, y)) { what = "memory"; if (s_bad < 6) printf("at +%x: %x %g, ours %x %g\n", k, w, x, m, y); }
    }
    if (what && s_bad++ < 6) {
        printf("%s case %d: %s\n", name, n, what);
        for (int k = 0; k < s_log.n || k < s_theirs.n; k++)
            printf("   %s%x %g %g %g %g | %s%x %g %g %g %g\n", k < s_theirs.n ? "" : "-", s_theirs.c[k].code, s_theirs.c[k].v[0], s_theirs.c[k].v[1], s_theirs.c[k].v[2], s_theirs.c[k].v[3],
                   k < s_log.n ? "" : "-", s_log.c[k].code, s_log.c[k].v[0], s_log.c[k].v[1], s_log.c[k].v[2], s_log.c[k].v[3]);
    }
}
template <class T, class O> static void both(const char* name, int n, T theirs, O ours, const uint32_t* skip = 0, int skips = 0)
{
    memcpy(s_before, vm_base + MEM, s_used);
    const auto regs = [] { s_log.n = 0; s_c->gpr[1] = 0x20100000; s_c->gpr[2] = 0x009DB730; };
    regs(); theirs();
    s_theirs = s_log;
    memcpy(s_after, vm_base + MEM, s_used);
    memcpy(vm_base + MEM, s_before, s_used);
    regs(); ours();
    compare(name, n, skip, skips);
}

int main(int argc, char** argv)
{
    FILE* f = fopen(argv[1], "rb");
    static uint8_t e[40 << 20];
    const size_t size = fread(e, 1, sizeof e, f);
    fclose(f);
    const auto be = [&](size_t at, int n) { uint64_t v = 0; for (int k = 0; k < n; k++) v = v << 8 | e[at + k]; return v; };
    for (size_t p = be(32, 8), k = be(56, 2); k--; p += 56)
        if (be(p, 4) == 1 && be(p + 32, 8) && be(p + 8, 8) + be(p + 32, 8) <= size && be(p + 16, 8) < 0x40000000u) memcpy(vm_base + be(p + 16, 8), e + be(p + 8, 8), be(p + 32, 8));
    alignas(64) static ppu_context context;
    ppu_context* c = s_c = &context;
    c->thread_id = 1;
    const auto self = [&](uint32_t a) { c->gpr[3] = a; };
    long paths = 0, calls = 0;

    for (int n = 0; n < 60000; n++) {                           /* 0x1DBFA0 */
        world(); person(); s_seed = n; c->gpr[1] = 0x20100000; c->gpr[2] = 0x009DB730;
        store8(A + 0x780, one_in(3)); store32(A + 0x7B4, one_in(2) ? load32(SET + 8) : 77); store32(A + 0x798, one_in(5) ? 0 : CLIPS); storeFloat(A + 0x7B8, rnd(0, 5));
        storeFloat(A + 0x48C, rnd(0.5f, 5)); storeFloat(A + 0x490, 3); storeFloat(A + 0x494, 2); store8(A + 0x781, one_in(3));
        store32(A + 0x470, one_in(4) ? 0xFFFFFFFFu : below(3)); storeFloat(A + 0x73C, rnd(0, 1)); storeFloat(A + 0x740, 0.3f); store32(A + 0xA0, below(8)); store32(A + 0x710, below(8));
        store32(A + 0x7C8, below(4) - 1); store32(A + 0x7CC, below(4) - 1); storeVec(A + 0x7E0, rndVec(9)); store32(A + 0x7BC, below(99)); store32(A + 0x720, below(2)); store32(A + 0x740, 0);
        if (one_in(2)) hold(A + 0x7D4, ACT + 0x400 * below(3));
        if (!one_in(5)) {
            paths++;
            store32(A + 0x7C4, PATH); store8(PATH + 0x18, one_in(2)); store32(PATH + 0x14, one_in(5) ? 0xFFFFFFFFu : below(3)); store32(PATH + 0x1C, one_in(2) ? 0 : N + 0x1000); store32(PATH + 0x30, below(5));
        }
        both("prepare", n, [&] { self(A); func_001DBFA0(c); }, [&] { prepareWalk(c, A); });
        calls += s_log.n;
    }
    printf("prepare: %ld with a path, %ld calls, %d bad so far, worst %g\n", paths, calls, s_bad, s_worst);

    long made = 0;
    for (int n = 0; n < 60000; n++) {                           /* 0x1DB1CC */
        world(); person(); s_seed = n; c->gpr[1] = 0x20100000; c->gpr[2] = 0x009DB730;
        const int32_t was = (int32_t)below(6) - 1, to = (int32_t)below(6) - 1;
        store32(A + 0x78C, (uint32_t)was); store32(A + 0x18, one_in(2) ? 0 : ACT + 0x1400);
        for (uint32_t k = 0x79C; k <= 0x7AC; k += 4) if (one_in(2)) hold(A + k, ACT + 0x400 * below(6));
        if (one_in(4)) hold(A + 0x8B4, ACT);
        store8(A + 0x780, one_in(4)); store32(A + 0x798, CLIPS); store32(A + 0x7B4, load32(SET + 8)); storeFloat(A + 0x7B8, rnd(0, 5)); storeFloat(A + 0x48C, one_in(2) ? rnd(0, 900) : rnd(0, 6));
        both("state", n, [&] { self(A); c->gpr[4] = (uint64_t)(int64_t)to; func_001DB1CC(c); }, [&] { setWalkState(c, A, to); });
        made += s_log.n;
    }
    printf("states: %ld calls, %d bad so far, worst %g\n", made, s_bad, s_worst);

    for (int n = 0; n < 10000; n++) {                            /* 0x1DABF0, 0x1DE860 */
        world(); person(); s_seed = n; c->gpr[1] = 0x20100000; c->gpr[2] = 0x009DB730;
        store32(A + 0x7C8, below(4) - 1); store32(A + 0x7CC, below(5) - 1); store32(A + 0x720, below(2));
        if (one_in(2)) hold(A + 0x7D4, ACT + 0x400 * below(3));
        const int32_t rank = (int32_t)below(4) - 1, mode = (int32_t)below(5) - 1;
        const Addr thing = one_in(3) ? 0 : ACT + 0x400 * below(3);
        both("aside", n, [&] { self(A); c->gpr[4] = (uint64_t)(int64_t)rank; c->gpr[5] = (uint64_t)(int64_t)mode; c->gpr[6] = thing; func_001DABF0(c); }, [&] { setAside(c, A, rank, mode, thing); });
        store32(A + 0x814, below(5)); const int32_t to = one_in(2) ? 0 : 2 + (int32_t)below(3);
        both("body", n, [&] { self(A + 0x800); c->gpr[4] = (uint64_t)to; func_001DE860(c); }, [&] { setBodyMode(c, A + 0x800, to); });
    }
    printf("aside and body: %d bad so far\n", s_bad);

    s_used = SIZE;
    long asked = 0, theirsAsked = 0;                             /* 0x277F3C + 0x1DD4D0: the same things over 6 frames, some move, change or go */
    for (int n = 0; n < 500; n++) {
        world(); s_seed = n;
        const Addr W = MEM + 0x1C000, list = MEM + 0x1D000;
        store32(0x009A61D4, W); store32(W + 0x1B8, list);
        const uint32_t things = below(14);
        store32(W + 0x1C8, things); store32(M, VT);
        methodAt(0, 0x1D9C80);
        for (uint32_t k = 0; k < things; k++) {
            const Addr t = THINGS + 0x800 * k;
            makeNode(t); store32(t + 0x100, k + 1); store32(t + 0x3D0, below(65536)); storeVec(t + 0x200, one_in(2) ? zero() : w0(rndVec(8)));
            store32(list + 4 * k, list + 0x100 + 16 * k); store32(list + 0x104 + 16 * k, t); store32(MEM + 0x17000 + 16 * (k + 1) + 4, t);
        }
        for (int frame = 0; frame < 6; frame++) {
            for (uint32_t k = 0; k < things; k++) if (one_in(5)) { const Addr t = THINGS + 0x800 * k; if (one_in(2)) storeVec(t + 0xE0, rndVec(30)); else store32(t + 0x3D0, below(65536)); }
            store32(M + 0x1C4, 0); store32(M + 0x1C8, 0); store32(M + 0x1CC, 0); store32(M + 0x1D4, RECORDS + 16 * below(8));
            memset(vm_base + RECORDS, 0x55, 0x8000);
            const int at = s_outlines; int mid = 0;
            both("obstacles", n * 6 + frame, [&] { self(W); c->gpr[4] = M; func_00277F3C(c); self(M); func_001DD4D0(c); mid = s_outlines; }, [&] { gatherObstacles(c, M); });
            theirsAsked += mid - at; asked += s_outlines - mid;
        }
    }
    printf("obstacles: %ld outlines worked out by the PS3's way, %ld by ours, %d bad so far, worst %g\n", theirsAsked, asked, s_bad, s_worst);

    for (int n = 0; n < 3000; n++) {                            /* 0x352758 */
        world(); s_seed = n;
        const Addr held = MEM + 0x1B000;
        store32(load32(0x009AB9B4), RING);
        store32(RING + 0xE4, RINGMEM); store32(RING + 0xE8, 0x8000); store32(RING + 0xEC, 0x40 * below(64)); store32(RING + 0xF0, 0x8000); store32(RING + 0xF4, 0); store32(RING + 0xF8, 0);
        store8(RING + 0xFF, below(30)); store32(RING + 0x100, below(2)); store8(RING + 0x104, below(256));
        for (uint32_t k = 0; k < 2; k++) { store32(RING + 0xA4 + 28 * k, held + 0x400 * k); store32(RING + 0xA8 + 28 * k, 128); store32(RING + 0xAC + 28 * k, below(100)); }
        store32(RING + 0x108, held + 0x800); store32(RING + 0x114, 64);
        const uint32_t jobs = 1 + below(8), bytes = one_in(4) ? 0 : 16 * (1 + below(0x7FF));
        for (uint32_t k = 0; k < jobs; k++) { store32(M + 0x10 + 48 * k, 1 + below(200)); store32(M + 0x20 + 48 * k, bytes); }
        both("jobs", n, [&] {
            for (uint32_t k = 0; k < jobs; k++) { self(0x200FF000); c->gpr[4] = M + 0x10 + 48 * k; c->gpr[5] = MEM + 0x2000; c->gpr[6] = RECORDS; func_00352758(c); store32(M + 0x190 + 4 * k, load32(0x200FF000)); }
            if (s_log.n != (int)jobs) printf("wake-ups %d\n", s_log.n);
            s_log.n = 1; }, [&] { kickWalkers(c, M + 0x10, jobs, MEM + 0x2000, RECORDS, M + 0x190); });
    }
    printf("jobs: %d bad in all, worst difference %g\n", s_bad, s_worst);
    return s_bad != 0;
}
