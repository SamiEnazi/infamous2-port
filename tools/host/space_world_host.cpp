/* Host test: the spatial service's game side against the game's translated functions (space_world_host.py says how it is
 * built). The worlds are made up: meshes with trees, polygons (slivers among them), boxes, records, regions, nav layers;
 * characters with goals and groups. What reaches far into the game (line of sight, the way to the target, the ground
 * under a point, the state's reference counts) is answered here, the same for both sides. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <vector>
#include "lifted.inc"
#include "ps3emu/ppu_hooks.h"
#include "space_world.h"
#include "characters_s4a.h"
#include "scene_nodes.h"
#include "space_queries.h"

extern "C" { uint8_t* vm_base; int vm_inline_ok = 1; uint32_t ppu_vm_size = 0; uint32_t ppu_hle_inject_base = 0xFFFFFFF0u; }
using game::Addr;
using game::load32;
using game::loadFloat;

static std::map<uint32_t, ppu_hook_fn> s_hooks;
extern "C" {
unsigned char g_ppu_toc_ok[4096]; unsigned char g_ppu_st_pmap[1u << 20];
void ppu_lean_st8(uint32_t, uint8_t) {} void ppu_lean_st16(uint32_t, uint16_t) {} void ppu_lean_st32(uint32_t, uint32_t) {} void ppu_lean_st64(uint32_t, uint64_t) {}
void ppu_store_pm_recheck(uint32_t, uint32_t) {}
uint64_t g_ppu_icall_tbl[8192];                 /* (empty: every call by address comes to ps3_indirect_call) */
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
int ppu_hook_register(uint32_t, ppu_hook_fn volatile*) { return 0; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { s_hooks[a] = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t) { return 0; }
}
extern const func_entry function_table[] = {{0, 0, 0}};
void unexpected(unsigned f, ppu_context*) { printf("unexpected call of %08X\n", f); exit(3); }
namespace game {
bool g_nanCheck = false;
void nanHitAt(int, const char*, const char*, Addr, uint32_t) {}
void s4a_report() {}
int ai_target_grid_test();
bool matrix_longest_axis(ppu_context*) { unexpected(2, 0); return false; }
Mat4 skinnedJointMotion(ppu_context*, Node, int) { unexpected(1, 0); return identity(); }
}
void func_004EC53C(ppu_context* c) { unexpected(0x004EC53C, c); }

/* ---- the world clock ---- */
static int s_clock, s_tier;
static uint32_t s_serial;
extern "C" { int wc_on(void) { return s_clock; } int wc_tier(uint32_t) { return s_tier; } uint32_t wc_serial(uint32_t) { return s_serial; } }

void ai_target_grid_clock(int on, int tier) { s_clock = on; s_tier = tier; }

/* ---- random ---- */
static uint32_t s_seed = 7;
static uint32_t rnd() { s_seed ^= s_seed << 13; s_seed ^= s_seed >> 17; s_seed ^= s_seed << 5; return s_seed; }
static float in(float a, float b) { return a + (b - a) * ((rnd() >> 8) / 16777216.0f); }
static bool oneIn(uint32_t n) { return rnd() % n == 0; }

/* ---- game memory ---- */
static const Addr kStack = 0x0F000000, kFirst = 0x01000000, kTicks = 0x00A2C504, kWorld = 0x00A784F0, kPool = 0x00A78550;
static Addr s_next;
static Addr room(uint32_t bytes) { s_next = (s_next + 15) & ~15u; const Addr a = s_next; s_next += bytes; if (s_next > 0x0E000000) { printf("no room\n"); exit(4); } memset(vm_base + a, 0, bytes); return a; }
static void w32(Addr a, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + a, &v, 4); }
static void wf(Addr a, float f) { uint32_t v; memcpy(&v, &f, 4); w32(a, v); }
static void w16(Addr a, uint32_t v) { vm_base[a] = (uint8_t)(v >> 8); vm_base[a + 1] = (uint8_t)v; }
static void wv(Addr a, float x, float y, float z, float w) { wf(a, x); wf(a + 4, y); wf(a + 8, z); wf(a + 12, w); }

static ppu_context base()
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    for (int r = 0; r < 32; r++) for (int k = 0; k < 4; k++) c.vr[r].w[k] = rnd();      /* what is left in a register must not count */
    for (int r = 4; r < 13; r++) c.gpr[r] = rnd();
    c.gpr[1] = kStack; c.gpr[2] = 0x9DB730; c.thread_id = 1;
    c.vscr = 0x00010000;
    return c;
}
static void setVec(ppu_context& c, int r, float x, float y, float z, float w)
{
    const float f[4] = {x, y, z, w};
    for (int k = 0; k < 4; k++) { uint32_t v; memcpy(&v, &f[k], 4); c.vr[r].w[k] = __builtin_bswap32(v); }
}
static float laneOf(const ppu_context& c, int r, int k) { const uint32_t v = __builtin_bswap32(c.vr[r].w[k]); float f; memcpy(&f, &v, 4); return f; }

/* ---- the functions answered here ---- */
static uint32_t s_sees, s_ways;
static bool s_madeUp;                                          /* the first run: the look into the world is answered here, for both sides */
static uint32_t s_lookNoNumber;                                /* the way ran along a line to the letter: the PS3 divides 0 by 0 */
/* the PS3's walk reads the line a part begins at also where the part begins at none, that is whatever its scratch held: here a line that leads nowhere */
void func_006ED854(ppu_context* c)
{
    const Addr list = load32((Addr)c->gpr[1] + 0xC4), tree = (Addr)c->gpr[6];
    func_006ED854_game(c);
    for (int32_t k = 0; k < (int32_t)c->gpr[3]; k++) if (load32(list + 32 * k + 4) >> 16 == 0xFFFF) w32(list + 32 * k + 8, tree + 16 * 69);
    for (int32_t k = 0; k < (int32_t)c->gpr[3]; k++) if (!isfinite(loadFloat(list + 32 * k)) || !isfinite(loadFloat(list + 32 * k + 16))) s_lookNoNumber++;
}
static uint32_t s_atZero, s_placesAtZero;                      /* every side of the thing he is in is closed: the game's place is 0, 0, the PC lets him be. Or a sliver of ground gives no height: no number */
void func_00280F18(ppu_context* c)
{
    if (!s_madeUp) {
        const Addr to = (Addr)c->gpr[9];
        const bool there = laneOf(*c, 2, 0) == 0.0f && laneOf(*c, 2, 1) == 0.0f;
        func_00280F18_game(c);
        s_atZero += (!there && loadFloat(to) == 0.0f && loadFloat(to + 4) == 0.0f) || !isfinite(loadFloat(to) + loadFloat(to + 4) + loadFloat(to + 8));
        return;
    }
    game::storeVec((Addr)c->gpr[9], _mm_setr_ps(laneOf(*c, 2, 0), laneOf(*c, 2, 1), laneOf(*c, 2, 2) - 3.0f, 1.0f));
    c->gpr[3] = 1;
}
void func_00278800(ppu_context* c)
{
    s_sees++;
    if (!s_madeUp) { func_00278800_game(c); return; }
    const Addr hit = load32((Addr)c->gpr[1] + 0x7C);
    const float dx = laneOf(*c, 3, 0) - laneOf(*c, 2, 0), dy = laneOf(*c, 3, 1) - laneOf(*c, 2, 1);
    const float s = sinf(laneOf(*c, 3, 0) * 0.011f + (float)(c->gpr[4] & 3)) + cosf(laneOf(*c, 3, 1) * 0.013f) + (dx + dy) * 1e-4f;
    const bool ok = load32((Addr)c->gpr[1] + 0x74) == 1 && load32((Addr)c->gpr[5]) == 0x51C0FFEE;
    wf(hit, s > -0.2f ? 0.0f : 0.5f);
    wf(hit + 16, s > 1.5f ? 0.5f : 1.0f);
    c->gpr[3] = ok ? 1 : 0;
}
void func_001DBA0C(ppu_context* c)
{
    s_ways++;
    if (!s_madeUp) { func_001DBA0C_game(c); return; }
    const Addr node = load32((Addr)c->gpr[3] + 0x74);
    const float dx = laneOf(*c, 2, 0) - loadFloat(node + 0x90) - 40.0f, dy = laneOf(*c, 2, 1) - loadFloat(node + 0x94);
    if (c->gpr[7]) wv((Addr)c->gpr[7], 0, 0, 0, 0);
    if (c->gpr[8]) wf((Addr)c->gpr[8], sqrtf(dx * dx + dy * dy));
}
void func_00269774(ppu_context* c) { if (!s_madeUp) { func_00269774_game(c); return; } memset(vm_base + (Addr)c->gpr[3], 0, 32); w32((Addr)c->gpr[3], 0x51C0FFEE); }
void func_001DABF0(ppu_context* c)              /* (without the target's reference count) */
{
    const Addr m = (Addr)c->gpr[3];
    const int32_t mode = (int32_t)c->gpr[5];
    if ((int32_t)load32(m + 0x7CC) == mode && load32(m + 0x7D4) == (uint32_t)c->gpr[6]) return;
    w32(m + 0x7C8, (uint32_t)c->gpr[4]); w32(m + 0x7CC, (uint32_t)mode); w32(m + 0x7D0, load32(kTicks)); w32(m + 0x7D4, (uint32_t)c->gpr[6]);
    if ((uint32_t)(mode + 1) < 4 && (0xD >> (mode + 1) & 1)) wf(m + 0x740, 1.0f);
}
enum : uint32_t { kGetType = 0x00F00010, kGetThing = 0x00F00020, kGetRegion = 0x00F00030, kGetClass = 0x00F00040, kTypeData = 0x00F01000 };
static bool mine(ppu_context* c, uint32_t code);
static void byAddress(ppu_context* c, uint32_t code)
{
    switch (code) {
        case kGetType: c->gpr[3] = kTypeData; return;
        case kGetThing: c->gpr[3] = (uint32_t)c->gpr[3] + 0x40; return;
        case kGetRegion: c->gpr[3] = (uint64_t)(int64_t)(int32_t)load32((Addr)c->gpr[3] + 4); return;
        case kGetClass: w32((Addr)c->gpr[3] + 8, load32((Addr)c->gpr[4] + 8)); return;
        case 0x001DABF0: func_001DABF0(c); return;
        case 0x001DA5F4: c->gpr[3] = (uint64_t)(int64_t)(int32_t)(load32((Addr)c->gpr[3] + 0x7D4) - load32((Addr)c->gpr[4] + 0x7D4)); return;
        case 0x0027EA44: func_0027EA44(c); return;
        case 0x002803F4: func_002803F4(c); return;
    }
    if (mine(c, code)) return;
    for (const auto& l : kLifted) if (l.a == code) { l.f(c); return; }
    unexpected(code, c);
}
extern "C" void ps3_indirect_call(ppu_context* c) { byAddress(c, (uint32_t)c->ctr); }
namespace game { void call(ppu_context* c, Method m, uint32_t) { const uint64_t toc = c->gpr[2]; c->gpr[2] = m.toc; byAddress(c, m.code); c->gpr[2] = toc; } }

static int s_bad;
struct Tally { const char* name; uint64_t calls, differ, some; };
static void report(const Tally& t, const char* some) { printf("%-28s %8llu questions, %llu not the same, %s %llu\n", t.name, (unsigned long long)t.calls, (unsigned long long)t.differ, some, (unsigned long long)t.some); if (t.differ) s_bad++; if (!t.some) { printf("  the test asked nothing worth asking\n"); s_bad++; } }

/* ---- a world ---- */
struct Mesh { Addr at, record; uint32_t handle; float x, y, z, size; };
static std::vector<Mesh> s_mesh;
static float s_span;
static uint32_t s_listRoom, s_records;

static int32_t tree(Addr nodes, uint32_t* used, int depth, float x, float y, float size, uint32_t polygons)
{
    if (depth == 0 || *used >= 60) return oneIn(5) ? -1 : (int32_t)(int16_t)(0x8000u | rnd() % polygons);
    const uint32_t k = (*used)++;
    const float a = in(0, 6.2831853f), nx = cosf(a), ny = sinf(a);
    wf(nodes + 16 * k, nx); wf(nodes + 16 * k + 4, ny); wf(nodes + 16 * k + 8, nx * (x + in(-size, size) * 0.7f) + ny * (y + in(-size, size) * 0.7f));
    const int32_t l = tree(nodes, used, depth - 1, x, y, size, polygons), r = tree(nodes, used, depth - 1, x, y, size, polygons);
    w16(nodes + 16 * k + 12, (uint32_t)(l < 0 ? l : l - (int32_t)k)); w16(nodes + 16 * k + 14, (uint32_t)(r < 0 ? r : r - (int32_t)k));   /* (links count from the node itself) */
    return (int32_t)k;
}
static void boxAround(const Mesh& m, bool odd)
{
    const float h = 0.8660254f * m.size + 0.5f * m.size, ax = 0.8660254f * m.x + 0.5f * m.y, bx = 0.8660254f * m.x - 0.5f * m.y;
    wv(m.at + 0x130, ax - h, bx - h, m.y - m.size, m.z - 400.0f);
    wv(m.at + 0x140, ax + h, bx + h, m.y + m.size, m.z + 400.0f);
    if (odd) wf(m.at + 0x130 + 4 * (rnd() % 8), oneIn(2) ? NAN : INFINITY);
}
static Mesh newMesh(uint32_t handle)
{
    Mesh m;
    m.x = in(-s_span, s_span); m.y = in(-s_span, s_span); m.z = in(-300, 300); m.size = in(60, s_span * 0.25f);
    m.at = room(0x180); m.handle = handle;
    w32(m.at + 0x104, handle);
    const Addr d = room(0xE0);
    w32(m.at + 0x14, d); w32(m.at + 0x1C, rnd() % 5);
    const bool inWorld = oneIn(2);
    const float a = oneIn(4) ? 0.0f : in(0, 6.28f), s = oneIn(3) ? in(0.5f, 2) : 1.0f, ca = cosf(a) * s, sa = sinf(a) * s;
    wv(m.at + 0xB0, ca, sa, 0, 0); wv(m.at + 0xC0, -sa, ca, 0, 0); wv(m.at + 0xD0, 0, 0, s, 0); wv(m.at + 0xE0, m.x, m.y, m.z, 1);
    const uint32_t polygons = 1 + rnd() % 8;
    const Addr vertices = room(12 * 64), indices = room(4 * 64), starts = room(2 * 16);
    uint32_t nv = 0, ni = 0;
    for (uint32_t p = 0; p < polygons; p++) {
        w16(starts + 2 * p, ni);
        const uint32_t n = oneIn(9) ? rnd() % 3 : 3 + rnd() % 4;
        const float sx = in(-0.6f, 0.6f), sy = in(-0.6f, 0.6f), z0 = in(-80, 80);
        for (uint32_t k = 0; k < n && nv < 60; k++) {
            const float t = 6.2831853f * (float)(oneIn(6) && k ? k - 1 : k) / (float)n, r = m.size / s;      /* (some corners twice: slivers) */
            const float x = cosf(t) * r, y = sinf(t) * r;
            wf(vertices + 12 * nv, x); wf(vertices + 12 * nv + 4, y); wf(vertices + 12 * nv + 8, oneIn(40) ? in(-500, 500) : z0 + sx * x + sy * y);
            w16(indices + 4 * ni, nv); w16(indices + 4 * ni + 2, rnd());
            nv++; ni++;
        }
    }
    w16(starts + 2 * polygons, ni);
    w32(d + 0x90, vertices); w32(d + 0x98, starts); w32(d + 0xA0, indices);
    vm_base[d + 0xC0] = oneIn(6);
    wf(d + 0xCC, oneIn(3) ? in(-10, 10) : 0.0f);
    w32(d + 0xD0, inWorld); w32(d + 0xD4, oneIn(8) ? 0 : 1 + rnd() % 15);
    const Addr nodes = room(16 * 64), head = room(16);
    w32(head, nodes); w32(m.at + 0x108, head);
    uint32_t used = 0;
    tree(nodes, &used, 1 + rnd() % 4, inWorld ? m.x : 0, inWorld ? m.y : 0, inWorld ? m.size : m.size / s, polygons);
    boxAround(m, oneIn(40));
    return m;
}
/* the pool: a first block of 64 records, then blocks of 32; the first handle is 0x500 */
static Addr recordAt(uint32_t k) { return k < 64 ? load32(load32(kPool + 0x24)) + 20 * k : load32(load32(kPool + 0x24) + 4 * (1 + (k - 64) / 32)) + 20 * ((k - 64) % 32); }
static void append(const Mesh& m)
{
    const uint32_t n = load32(kWorld + 0x220);
    w32(load32(kWorld + 0x21C) + 4 * n, m.record);
    w32(kWorld + 0x220, n + 1);
}
static void newRecord(Mesh& m) { m.record = recordAt(m.handle - 0x500); w32(m.record + 4, m.at); }
static uint32_t s_regions;
static void makeWorld(uint32_t n, float span)
{
    s_next = kFirst; s_mesh.clear(); s_span = span;
    memset(vm_base + kWorld, 0, 0x600);
    s_records = 2048;
    const Addr table = room(4 * 80);
    w32(kPool + 0x24, table); w32(kPool + 4, 64); w32(kPool + 0xC, 32); w32(kPool + 0x18, 20); w32(kPool + 0x34, 0x500); w32(kPool + 0x28, 1 + (s_records - 64) / 32);
    for (uint32_t b = 0; b < 1 + (s_records - 64) / 32; b++) w32(table + 4 * b, room(20 * 64));
    s_listRoom = 4096;
    w32(kWorld + 0x21C, room(4 * s_listRoom));
    for (uint32_t k = 0; k < n; k++) { Mesh m = newMesh(0x500 + k); newRecord(m); s_mesh.push_back(m); append(m); }
    s_regions = 1 + rnd() % 6;
    const Addr regions = room(8 * 16);
    w32(kWorld + 0x22C, regions);
    uint32_t at = 0;
    for (uint32_t r = 0; r <= s_regions; r++) { w32(regions + 8 * r, r == s_regions ? n : at); const uint32_t left = n - at; at += oneIn(3) ? (left ? 1 : 0) : left ? rnd() % left : 0; }
    w32(kTicks, 100000 + rnd() % 1000);
}
static Mesh s_adding;
static uint32_t s_movingMesh;
/* what streaming and moving platforms do between two questions, through the hooks as in the game */
static void change()
{
    ppu_context c = base();
    if (oneIn(2)) w32(kTicks, load32(kTicks) + 24);
    const uint32_t k = rnd() % 60;
    if (s_mesh.empty()) return;
    if (k < 8) {                                 /* a mesh moves */
        s_movingMesh = rnd() % (uint32_t)s_mesh.size();
        c.gpr[3] = s_mesh[s_movingMesh].at;
        s_hooks[0x00289990](&c, [](ppu_context*) {
            Mesh& m = s_mesh[s_movingMesh];
            const float dx = in(-200, 200), dy = in(-200, 200), dz = in(-20, 20);
            m.x += dx; m.y += dy; m.z += dz;
            wv(m.at + 0xE0, m.x, m.y, m.z, 1);
            boxAround(m, oneIn(30));
        });
    } else if (k == 8) w32(s_mesh[rnd() % s_mesh.size()].record + 4, 0);                           /* one is gone */
    else if (k == 9 && load32(kWorld + 0x220)) w32(load32(kWorld + 0x21C) + 4 * (rnd() % load32(kWorld + 0x220)), 0);
    else if (k == 10 && s_mesh.size() < s_records - 1) {                                            /* one is added, at a new or a used record */
        const uint32_t old = rnd() % (uint32_t)s_mesh.size();
        const bool again = load32(s_mesh[old].record + 4) == 0;
        s_adding = newMesh(again ? s_mesh[old].handle : 0x500 + (uint32_t)s_mesh.size());
        s_hooks[0x0027C2E4](&c, [](ppu_context*) { newRecord(s_adding); append(s_adding); });
        s_mesh.push_back(s_adding);
    }
}
static void somewhere(float p[4])
{
    p[3] = 1.0f;
    if (s_mesh.empty() || oneIn(6)) { p[0] = in(-s_span, s_span); p[1] = in(-s_span, s_span); p[2] = in(-400, 400); }
    else { const Mesh& m = s_mesh[rnd() % s_mesh.size()]; p[0] = m.x + in(-1, 1) * m.size; p[1] = m.y + in(-1, 1) * m.size; p[2] = m.z + in(-150, 150); }
    if (oneIn(400)) p[rnd() % 3] = oneIn(2) ? NAN : INFINITY;
}

static Tally s_polygon = {"0x287B5C a mesh's polygon"}, s_height = {"0x2881C4 its height"};
static Tally s_ground = {"0x27C6D8 ground at a point"}, s_stand = {"0x28859C where he stands"}, s_goal = {"0x1DC330 near his goal"}, s_reached = {"0x1DC884 reached it"},
             s_places = {"0x1DD7F0 places"}, s_kept = {"kept answers"};

static void leaves(int rounds)
{
    for (int q = 0; q < rounds && !s_mesh.empty(); q++) {
        const Mesh& m = s_mesh[rnd() % s_mesh.size()];
        const float x = m.x + in(-1, 1) * m.size, y = m.y + in(-1, 1) * m.size, z = m.z + in(-150, 150);
        ppu_context c = base();
        setVec(c, 2, x, y, z, 1);
        c.gpr[3] = m.at;
        func_00287B5C(&c);
        const Addr game = (Addr)c.gpr[3], pc = game::ground::polygonAt(m.at, _mm_setr_ps(x, y, z, 1));
        s_polygon.calls++;
        s_polygon.some += game != 0;
        if (game != pc && s_polygon.differ++ < 6) printf("  polygon of %08X (tree in world space: %u) at %g %g: game %08X, PC %08X\n", m.at, load32(load32(m.at + 0x14) + 0xD0), x, y, game, pc);
        if (!game) continue;
        c = base();
        setVec(c, 2, x, y, z, 1);
        c.gpr[3] = m.at; c.gpr[7] = game;
        func_002881C4(&c);
        const float gz = laneOf(c, 2, 2);
        float pz;
        const bool fine = game::ground::heightAt(m.at, game, _mm_setr_ps(x, y, z, 1), &pz);
        s_height.calls++;
        s_height.some += gz != z;
        /* (a sliver's plane goes far up: fewer digits) */
        const bool same = isfinite(gz) ? fine && fabsf(gz - pz) <= 0.02f + fabsf(gz - z) * (fabsf(gz) > 1e5f ? 2e-3f : 2e-4f) : !fine;
        if (!same && s_height.differ++ < 6) printf("  height of %08X polygon %08X (%u corners) at %g %g %g: game %g, PC %g %d\n", m.at, game, (vm_base[game + 2] << 8 | vm_base[game + 3]) - (vm_base[game] << 8 | vm_base[game + 1]), x, y, z, gz, pz, fine);
    }
}
static void grounds(int rounds)
{
    for (int q = 0; q < rounds; q++) {
        change();
        float p[4];
        somewhere(p);
        ppu_context a = base(), b;
        a.gpr[3] = kWorld; a.gpr[7] = oneIn(3) ? (uint64_t)(rnd() % s_regions) : ~0ull; a.gpr[8] = oneIn(20) ? 0 : 1 + rnd() % 15;
        setVec(a, 2, p[0], p[1], p[2], p[3]);
        b = a;
        const int region = (int)a.gpr[7];
        func_0027C6D8(&a);
        s_hooks[0x0027C6D8](&b, func_0027C6D8);
        s_ground.calls++;
        s_ground.some += (uint32_t)a.gpr[3] != 0;
        if ((uint32_t)a.gpr[3] != (uint32_t)b.gpr[3] && s_ground.differ++ < 6) printf("  ground at %g %g %g region %d: game %08X, PC %08X\n", p[0], p[1], p[2], region, (uint32_t)a.gpr[3], (uint32_t)b.gpr[3]);
    }
}

/* a nav object: layers of 56 bytes, each a tree and the handles of its meshes */
static void stands(int rounds)
{
    const Addr object = room(64);
    const uint32_t layers = 2 + rnd() % 3;
    const Addr layer = room(56 * layers);
    w32(object, layer); w32(object + 4, layers); w32(object + 0x30, 0); w32(object + 0x34, 0x7FFF);
    for (uint32_t l = 0; l < layers; l++) {
        const Addr nodes = room(16 * 64);
        uint32_t used = 0;
        tree(nodes, &used, 3, 0, 0, s_span, 9);
        w32(layer + 56 * l, nodes);
        const uint32_t n = s_mesh.empty() ? 0 : oneIn(4) ? rnd() % 7 : (uint32_t)s_mesh.size();
        const Addr list = room(4 * n + 16);
        for (uint32_t k = 0; k < n; k++) w32(list + 4 * k, oneIn(30) ? 0xFFFFFFFFu : s_mesh[rnd() % s_mesh.size()].handle);
        w32(layer + 56 * l + 0x28, list); w32(layer + 56 * l + 0x2C, n);
    }
    const Addr out = room(16);
    for (int q = 0; q < rounds; q++) {
        change();
        float p[4];
        somewhere(p);
        ppu_context a = base(), b;
        a.gpr[3] = object; a.gpr[7] = 0; a.gpr[8] = 0; a.gpr[9] = out; a.gpr[10] = out + 4;
        w32(kStack + 0x74, out + 8); w32(kStack + 0x7C, out + 12);
        setVec(a, 2, 1, 1, 1, 1); setVec(a, 3, p[0], p[1], p[2], p[3]);
        b = a;
        memset(vm_base + out, 0x55, 16);
        if (!game::ground_sphere_cast(&b)) continue;                       /* (a layer whose meshes all miss: the game's own way) */
        uint32_t pc[4], g[4];
        memcpy(pc, vm_base + out, 16);
        memset(vm_base + out, 0x55, 16);
        func_0028859C(&a);
        memcpy(g, vm_base + out, 16);
        s_stand.calls++;
        s_stand.some += g[2] != 0;
        if (memcmp(pc, g, 16) && s_stand.differ++ < 6) printf("  stands at %g %g %g: game %08X %08X %08X %08X, PC %08X %08X %08X %08X\n", p[0], p[1], p[2], load32(out), load32(out + 4), load32(out + 8), load32(out + 12),
                                                              __builtin_bswap32(pc[0]), __builtin_bswap32(pc[1]), __builtin_bswap32(pc[2]), __builtin_bswap32(pc[3]));
    }
}

/* ---- characters ---- */
static Addr s_nodeTable, s_targetTable;
static void tables()
{
    s_nodeTable = room(0x120); s_targetTable = room(0x20);
    const Addr d = room(64);
    const uint32_t code[4] = {kGetType, kGetThing, kGetRegion, kGetClass};
    for (int k = 0; k < 4; k++) { w32(d + 8 * k, code[k]); w32(d + 8 * k + 4, 0x9DB730); }
    w32(s_nodeTable + 0x10, d);
    w32(s_targetTable, d + 8); w32(s_targetTable + 0xC, d + 16); w32(s_targetTable + 8, d + 24);
    w32(kTypeData + 4, 10);
}
static Addr node(uint32_t bytes, float x, float y, float z)
{
    const Addr n = room(bytes), pivot = room(0xA0);
    w32(n, s_nodeTable); w32(n + 0x14, pivot);
    const float ox = in(-5, 5);
    wv(pivot + 0x80, ox, 0, 0, 0);
    wv(n + 0x90, x - ox, y, z, 1);
    const float a = in(0, 6.28f);
    wv(n + 0xB0, cosf(a), sinf(a), 0, 0); wv(n + 0xC0, -sinf(a), cosf(a), 0, 0); wv(n + 0xD0, 0, 0, 1, 0); wv(n + 0xE0, x, y, z, 1);
    return n;
}
static Addr mover(float x, float y, float z)
{
    const Addr m = room(0x900), rules = room(0xA0);
    w32(m + 0x74, node(0x600, x, y, z));
    const Mesh* under = 0;
    for (const Mesh& k : s_mesh) if (fabsf(k.x - x) < k.size && fabsf(k.y - y) < k.size) under = &k;
    w32(load32(m + 0x74) + 0x550, !under || oneIn(12) ? 0xFFFFFFFFu : under->handle);
    w32(m + 0x470, oneIn(12) ? 0xFFFFFFFFu : 3);
    w32(m + 0x784, rules);
    wf(rules + 0x20, in(0, 8)); wf(rules + 0x3C, in(50, 900)); wf(rules + 0x40, in(-200, 0)); wf(rules + 0x44, in(0, 200));
    vm_base[rules + 0x92] = oneIn(2);
    w32(m + 0x78C, oneIn(3)); w32(m + 0x7AC, oneIn(4)); w32(m + 0x790, load32(kTicks) - rnd() % 9000);
    if (!oneIn(10)) {
        const Addr goal = room(0x130), target = room(0x60);
        w32(m + 0x7C4, goal);
        vm_base[goal + 0x18] = oneIn(12); vm_base[goal + 0x124] = oneIn(12);
        w32(goal + 8, target);
        w32(target, s_targetTable); w32(target + 0x40, s_targetTable); w32(target + 0x44, oneIn(3) ? rnd() % s_regions : 0xFFFFFFFFu); w32(target + 0x48, oneIn(10) ? 7 : rnd() % 4);
        const uint32_t index = 1 + rnd() % 3;
        w32(goal + 0x30, index);
        const float gx = in(-300, 300), gy = in(-300, 300);
        if (oneIn(3)) { const Addr n = node(0x100, x, y, z); w32(goal + 0x1C, n); wv(goal + 0x30 + 16 * index, gx, gy, 0, 1); }
        else wv(goal + 0x30 + 16 * index, x + gx, y + gy, z + in(-30, 30), 1);
    }
    return m;
}
static int ask(uint32_t f, Addr m, bool pc)
{
    ppu_context c = base();
    c.gpr[3] = m;
    const ppu_hook_body body = f == 0x001DC330 ? func_001DC330 : func_001DC884;
    if (pc) s_hooks[f](&c, body); else body(&c);
    return (int)(int64_t)c.gpr[3];
}
static void goals(int rounds)
{
    std::vector<Addr> who;
    for (int k = 0; k < 40; k++) { float p[4]; somewhere(p); if (isfinite(p[0] + p[1] + p[2])) who.push_back(mover(p[0], p[1], p[2])); }
    for (int q = 0; q < rounds; q++) {
        change();
        const Addr m = who[rnd() % who.size()], n = load32(m + 0x74);
        if (oneIn(4)) wf(n + 0x90, loadFloat(n + 0x90) + in(-20, 20));
        const uint32_t f = oneIn(2) ? 0x001DC330 : 0x001DC884;
        Tally& t = f == 0x001DC330 ? s_goal : s_reached;
        const int g = ask(f, m, false), pc = ask(f, m, true), pcAgain = ask(f, m, true);
        t.calls++;
        t.some += g != 0;
        if ((g != pc || g != pcAgain) && t.differ++ < 6) printf("  near goal %08X (%08X): game %d, PC %d %d\n", m, f, g, pc, pcAgain);
    }
    /* with the clock: the answer stands until his next update, but never for one who is updated every frame */
    s_clock = 1;
    for (int q = 0; q < rounds; q++) {
        const Addr m = who[rnd() % who.size()], n = load32(m + 0x74);
        s_tier = rnd() % 4;
        static uint32_t serial;
        const bool offClock = oneIn(6);                                      /* not on the clock: its number stays 0 */
        s_serial = offClock ? 0 : ++serial;
        const int before = ask(0x001DC330, m, false);
        if (before != ask(0x001DC330, m, true)) s_kept.differ++;             /* a new update: asked anew */
        w32(kTicks, load32(kTicks) + 24);
        wf(n + 0x98, loadFloat(n + 0x98) + in(-60, 60));                    /* he goes up or down */
        const int now = ask(0x001DC330, m, false), pc = ask(0x001DC330, m, true);
        s_kept.calls++;
        if (now != before) s_kept.some++;
        if (pc != now && (s_tier == 0 || offClock || pc != before)) s_kept.differ++;
        w32(kTicks, load32(kTicks) + 200);                                   /* too long ago */
        if (ask(0x001DC330, m, false) != ask(0x001DC330, m, true)) s_kept.differ++;
    }
    s_clock = 0;
}

static void asTarget(Addr target, float x, float y);
static uint32_t s_outlines, s_lands;                           /* (space_queries_host.h) */
static void places(int rounds)
{
    for (int q = 0; q < rounds; q++) {
        const Addr mark = s_next;
        const uint32_t made = s_outlines;
        const Addr manager = room(0x200);
        const uint32_t n = rnd() % 14, targets = 1 + rnd() % 3;
        const Addr list = room(4 * n + 4);
        w32(manager + 0x1E4, list); w32(manager + 0x1E8, n);
        Addr target[3];
        for (uint32_t t = 0; t < targets; t++) {
            const float x = in(-500, 500), y = in(-500, 500);
            target[t] = node(0x2100, x, y, 0);
            w32(target[t] + 0x554, rnd() % 3); w32(target[t] + 0x1CEC, oneIn(4));
            w32(target[t] + 0x1520 + 0x74, target[t]);
            if (!s_madeUp) asTarget(target[t], x, y);
        }
        std::vector<Addr> who;
        for (uint32_t k = 0; k < n; k++) {
            const Addr t = target[rnd() % targets], m = mover(loadFloat(t + 0x90) + in(-400, 400), loadFloat(t + 0x94) + in(-400, 400), 0);
            const int32_t mode = (int32_t)(rnd() % 5) - 1;
            w32(m + 0x7C8, k); w32(m + 0x7CC, (uint32_t)mode); w32(m + 0x7D0, load32(kTicks) - rnd() % (oneIn(4) ? 14000 : 400));
            w32(m + 0x7D4, oneIn(12) ? 0 : t);
            wf(m + 0x740, in(0, 1));
            wv(m + 0x7E0, loadFloat(t + 0x90) + in(-500, 500), loadFloat(t + 0x94) + in(-500, 500), 0, 1);
            who.push_back(m);
            w32(list + 4 * k, oneIn(15) ? 0 : m);
        }
        const std::vector<uint8_t> before(vm_base + mark, vm_base + s_next);
        const uint32_t number = load32(0x00A766A0);
        ppu_context a = base(), b;
        a.gpr[3] = manager;
        b = a;
        s_sees = 0;
        const uint32_t atZero = s_atZero;
        func_001DD7F0(&a);
        const uint32_t sees = s_sees, numberAfter = load32(0x00A766A0);
        const std::vector<uint8_t> game(vm_base + mark, vm_base + s_next);
        memcpy(vm_base + mark, before.data(), before.size());
        w32(0x00A766A0, number);
        s_sees = 0;
        const uint64_t sights = game::space::g_n.sights;
        s_hooks[0x001DD7F0](&b, func_001DD7F0);
        s_sees += (uint32_t)(game::space::g_n.sights - sights);
        if (s_atZero != atZero) { s_placesAtZero++; w32(kTicks, load32(kTicks) + 24); continue; }
        s_places.calls++;
        s_places.some += sees != 0;
        bool same = numberAfter == load32(0x00A766A0) && sees == s_sees;
        for (const Addr m : who) {
            for (uint32_t o = 0; o < 0x900 && same; o += 4) {
                uint32_t g;
                memcpy(&g, game.data() + (m + o - mark), 4);
                g = __builtin_bswap32(g);
                const uint32_t p = load32(m + o);
                if (g == p) continue;
                float gf, pf;
                memcpy(&gf, &g, 4); memcpy(&pf, &p, 4);
                same = o >= 0x7E0 && o < 0x7F0 && fabsf(gf - pf) < 0.01f;       /* a place: the same to the last digits */
                if (!same && s_places.differ < 6) printf("  places: %u characters, mover %08X +%X game %08X (%g) PC %08X (%g), looked %u / %u times\n", n, m, o, g, gf, p, pf, sees, s_sees);
            }
        }
        if (!same) { if (s_places.differ < 6) printf("  places: numbers %u %u, looked %u %u\n", numberAfter, load32(0x00A766A0), sees, s_sees); s_places.differ++; }
        if (made == s_outlines) s_next = mark;                               /* (things' outlines made on the way stay) */
        w32(kTicks, load32(kTicks) + 24);
    }
}

#include "space_queries_host.h"

int main(int n, char** arg)                                    /* (arg: other numbers to begin with) */
{
    if (n > 1) s_seed = (uint32_t)atoi(arg[1]);
    s_madeUp = getenv("PS3_PC_SPACE_SIGHT") && atoi(getenv("PS3_PC_SPACE_SIGHT")) == 0;
    setvbuf(stdout, 0, _IONBF, 0);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    vm_base = (uint8_t*)calloc(1, 0x10000000);
    FILE* f = fopen("image.bin", "rb");
    if (!f || fread(vm_base, 1, 0xB00000, f) != 0xB00000) return 2;
    fclose(f);
    game::space_install();
    for (int world = 0; world < 60; world++) {
        makeWorld(world < 3 ? (uint32_t)world * 4 : 10 + rnd() % 500, world & 1 ? 12000.0f : 1500.0f);
        ppu_context c = base();
        s_hooks[0x00279BFC](&c, [](ppu_context*) {});
        tables();
        if (!s_madeUp) queries();
        leaves(3000);
        grounds(3000);
        stands(1500);
        goals(1500);
        places(300);
    }
    if (!s_madeUp) queriesReport();
    report(s_polygon, "found one");
    report(s_height, "not the point's own");
    report(s_ground, "found some ground");
    report(s_stand, "on a mesh");
    report(s_goal, "yes");
    report(s_reached, "yes");
    report(s_places, "looked for a place in");
    report(s_kept, "would have changed in between");
    /* the work: meshes looked at for a question about the ground, as dense at every size */
    for (uint32_t n = 50; n <= 1600; n *= 2) {
        makeWorld(n, 400.0f * sqrtf((float)n));
        for (Mesh& m : s_mesh) { m.size = in(60, 700); boxAround(m, false); }
        ppu_context c = base();
        s_hooks[0x00279BFC](&c, [](ppu_context*) {});
        const game::BoxGrid* g = game::space_ground(&c, load32(kWorld + 0x21C), (int32_t)n, false);
        uint64_t looked = 0;
        for (int q = 0; q < 4000 && g; q++) {
            float hex[4];
            _mm_storeu_ps(hex, game::ground::onHexAxes(_mm_setr_ps(in(-s_span, s_span), in(-s_span, s_span), 0, 1), 0.8660254f, true));
            g->at(hex[0], hex[2], [&](uint32_t) { looked++; });
        }
        printf("  %4u meshes: %.1f looked at a question\n", n, g ? (double)looked / 4000.0 : -1.0);
        if (!g) s_bad++;
    }
    s_bad += game::ai_target_grid_test();
    printf(s_bad ? "WRONG\n" : "all the same\n");
    return s_bad != 0;
}
