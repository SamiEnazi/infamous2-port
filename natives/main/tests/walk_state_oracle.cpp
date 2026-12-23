/* Host test of walk_control.cpp's finishWalk against the game's translated 0x1DF860 (with 0x1DCBCC, 0x1DC910, 0x1DAD34, 0x1DF7FC,
 * 0x1DAA68, 0x4A398, 0x14850C, 0x6222A0) on made-up controllers: the calls both make, with their values, and the controller's memory after. Not part of the
 * build: it needs those functions cut out of work/port/recompiled and the game's ELF (argument 1). Exit 0 = good. */
#include "ppu_recomp.h"
#include <stdio.h>
#include "../characters_s4a.h"
#include "../math_leaves.h"
#include "../scene_nodes.h"
#include "../walk_clips.h"
#include "../walk_control.h"
extern "C" { int __cdecl rand(void); size_t __cdecl fread(void*, size_t, size_t, FILE*); int __cdecl fclose(FILE*); FILE* __cdecl fopen(const char*, const char*); }
static float fabsf(float x) { return __builtin_fabsf(x); }
static float fmaxf(float a, float b) { return a > b ? a : b; }

using namespace game;
void func_001DF860(ppu_context*);

enum : uint32_t { A = 0x20000000, N = 0x20003000, BODY = 0x20004000, SET = 0x20006000, VT = 0x20006400, ACT = 0x20007000, PATH = 0x20009000, OTHER = 0x2000A000, LOOK = 0x20010000, MEM = 0x20000000, SIZE = 0x18000 };
struct Call { uint32_t code; float v[9]; };
struct Log { Call c[64]; int n; } s_log, s_theirs;
static void note(uint32_t code, float a = 0, float b = 0, Vec p = zero(), Vec q = zero())
{
    if (s_log.n >= 64) return;
    Call& k = s_log.c[s_log.n++];
    k.code = code; k.v[0] = a; k.v[1] = b;
    float o[8]; _mm_storeu_ps(o, p); _mm_storeu_ps(o + 4, q);
    for (int i = 0; i < 3; i++) { k.v[2 + i] = o[i]; k.v[5 + i] = o[4 + i]; }
    k.v[8] = 0;
}
static int s_joint, s_wrongJoint;                                /* the ground's joint: a skinned node's in our code, so that it is asked with it */
static int s_seed;                                               /* what a new state's actions look like: the same for both */
static void outlet(uint32_t code, ppu_context* c)
{
    const uint32_t r3 = argInt(c, 3), r4 = argInt(c, 4);
    switch (code) {
    case 0x1DB1CC: {
        if (load32(A + 0x78C) == r4) return;                     /* (the game's: nothing to do; not a difference) */
        note(code, (float)(int32_t)r4);
        store32(A + 0x78C, r4);
        const uint32_t h = (uint32_t)(s_seed * 7919 + (int)r4 * 104729 + s_log.n * 31) * 2654435761u >> 16;
        if (r4 == 2) { store32(A + 0x7A0, h % 8 ? ACT + 0x200 : 0); store32(load32(ACT + 0x214) + 0x10, h % 3 ? load32(SET + 8) : 5); store32(A + 0x794, h % 5 ? 5000 : 10); }
        if (r4 == 0) { store32(A + 0x79C, h % 6 ? ACT : 0); store32(load32(ACT + 0x14) + 0x10, h % 3 ? load32(SET) : 5); }
        if (r4 == 1) store32(A + 0x7A8, h % 6 ? ACT + 0x400 : 0);
        if (r4 == 4) { store32(A + 0x7A0, h % 4 ? ACT + 0x200 : 0); store8(ACT + 0x25A, h % 3 == 0); }
        return;
    }
    case 0x2498C: case 0x2521C: note(code, (float)(r3 - ACT), (float)c->fpr[1], argVec(c, 2), argVec(c, 3)); return;
    case 0x20100: if (loadFloat(r3 + 0x90) == (float)c->fpr[1]) return;      /* (the game's: nothing to do; walk_control.cpp does not call it then) */
        note(code, (float)(r3 - ACT), (float)c->fpr[1]); storeFloat(r3 + 0x90, (float)c->fpr[1]); return;
    case 0x219E4: note(code, (float)(r3 - ACT)); c->gpr[3] = load8(r3 + 0x100); return;
    case 0x21BDC: note(code, (float)(r3 - ACT), (float)r4); c->gpr[3] = load8(r3 + 0x101); return;
    case 0x288B8: note(code, (float)(r3 - ACT), (float)r4); if (load8(r3 + 0x102)) store32(A + 0x79C, 0); return;
    case 0x1D9F90: if (load8(A + 0x780)) { note(code); store8(A + 0x780, 0); } return;
    case 0x1DABF0: note(code, (float)(r3 - OTHER), (float)(int32_t)r4, _mm_setr_ps((float)argInt(c, 5), (float)argInt(c, 6), 0, 0)); return;
    case 0x1DE860: note(code, (float)(r3 - BODY), (float)r4); return;
    case 0x4E7568: note(code, (float)(r3 - LOOK), (float)(r4 - BODY)); return;     /* (walk_control.cpp: setHandle) */
    default: note(code, -77); return;
    }
}
#define OUT(x) void func_00##x(ppu_context* c) { outlet(0x##x, c); }
OUT(1DB1CC) OUT(02498C) OUT(02521C) OUT(020100) OUT(0219E4) OUT(021BDC) OUT(0288B8) OUT(1D9F90) OUT(1DABF0) OUT(1DE860) OUT(4E7568)
OUT(352B84) OUT(1D9880) OUT(025078) OUT(14A360) OUT(4E73F8) OUT(4EC53C)
void func_00630538(ppu_context* c) { memset(vm_base + argInt(c, 3), (int)argInt(c, 4), argInt(c, 5)); }
void func_004AB0E8(ppu_context* c) { node_get_velocity(c); }
void func_004AAF28(ppu_context* c) { node_get_position(c); }
void func_004AED48(ppu_context* c) { node_change_space(c); }
void func_004AB55C(ppu_context* c) { node_get_world_matrix(c); }
void func_004EB51C(ppu_context* c) { matrix_decompose(c); }
void func_004EA0F8(ppu_context* c) { matrix_orthonormalize(c); }
void func_004ACB98(ppu_context* c) { node_get_spin(c); }
void func_004ECA60(ppu_context* c)
{
    float s, k;
    sin_cos_scalar((float)c->fpr[1], &s, &k);
    returnVec(c, _mm_setr_ps(k * (float)c->fpr[2], s * (float)c->fpr[2], (float)c->fpr[3], (float)c->fpr[3]));
}
#undef ps3_indirect_call
extern "C" void ps3_indirect_call(ppu_context* c)                /* getType and getMotion(out, node, joint), the only ones */
{
    if ((uint32_t)c->ctr != kNodeMotionCode) { c->gpr[3] = load32(argInt(c, 3) + 0xC); return; }
    if ((int32_t)argInt(c, 5) != s_joint) s_wrongJoint++;
    storeMat4(argInt(c, 3), nodeMotion(c, Node{argInt(c, 4)}));
}
namespace game {
bool g_nanCheck;
bool groupOn(int) { return false; }                              /* row 87 off: the calls it replaces are looked at (walk_prepare_oracle.cpp has its own) */
void setHandle(ppu_context*, Addr place, Addr object)
{
    const Addr had = load32(place);
    if (had && had != object) note(0x4E7568, (float)(had + 8 - LOOK), (float)(place - BODY));
    store32(place, object);
}
void setWalkState(ppu_context*, Addr, int32_t) {}
void setAside(ppu_context*, Addr, int32_t, int32_t, Addr) {}
void setBodyMode(ppu_context*, Addr, int32_t) {}
void loadSettings(ppu_context*, Addr) {}
void nanHitAt(int, const char*, const char*, Addr, uint32_t) {}
Mat4 skinnedJointMotion(ppu_context* c, Node n, int32_t) { return nodeMotion(c, n); }
void leanClips(ppu_context*, Addr b, Vec p, Vec v, float f) { note(0x2498C, (float)(b - ACT), f, p, v); }
void walkClips(ppu_context*, Addr b, Vec p, Vec v, float f) { note(0x2521C, (float)(b - ACT), f, p, v); }
void call(ppu_context* c, Method m, uint32_t) { if (m.code == 0x777000) c->gpr[3] = load32(argInt(c, 3) + 0xC); else outlet(m.code, c); }
}
static float rnd(float a, float b) { return a + (b - a) * (float)rand() / 0x7fff; }
static Vec rndVec(float m) { return _mm_setr_ps(rnd(-m, m), rnd(-m, m), rnd(-m, m), 1); }
static bool one_in(int n) { return rand() % n == 0; }

static void makeNode(Addr n)
{
    store32(n, VT); store32(n + 0xC, n + 0x300); store32(n + 0x304, 20);
    store32(n + 0x14, n + 0x320); storeVec(n + 0x390, zero()); storeVec(n + 0x3A0, zero());
    storeVec(n + 0x90, rndVec(20));
    const Mat4 m = rotationScale(normalize4(rndVec(1)), splat(rnd(0.5f, 2)));
    storeVec(n + 0xB0, m.x); storeVec(n + 0xC0, m.y); storeVec(n + 0xD0, m.z); storeVec(n + 0xE0, w1(loadVec(n + 0x90)));
    store32(n + 0xF4, n + 0x400); store32(n + 0x404, n); storeVec(n + 0x410, one_in(3) ? zero() : rndVec(4)); storeVec(n + 0x420, rndVec(1));
}

int main(int argc, char** argv)
{
    FILE* f = fopen(argv[1], "rb");
    static uint8_t e[40 << 20], before[SIZE], theirs[SIZE];
    const size_t size = fread(e, 1, sizeof e, f);
    fclose(f);
    const auto be = [&](size_t at, int n) { uint64_t v = 0; for (int k = 0; k < n; k++) v = v << 8 | e[at + k]; return v; };
    for (size_t p = be(32, 8), k = be(56, 2); k--; p += 56)
        if (be(p, 4) == 1 && be(p + 32, 8) && be(p + 8, 8) + be(p + 32, 8) <= size && be(p + 16, 8) < 0x40000000u) memcpy(vm_base + be(p + 16, 8), e + be(p + 8, 8), be(p + 32, 8));
    alignas(64) static ppu_context context;
    ppu_context* c = &context;
    int bad = 0, states[6] = {}, after[6] = {}, faced = 0, calls = 0;
    double worst = 0;
    for (int n = 0; n < 300000; n++) {
        memset(vm_base + MEM, 0, SIZE);
        s_seed = n;
        store32(VT + 0x10, 0x20006500); store32(0x20006500, 0x777000);
        store32(VT + 0x64, 0x20006510); store32(0x20006510, kNodeMotionCode);
        store32(0x00A2C504, 1000 + rand() % 200); storeFloat(0x00A2C508, rnd(0.004f, 0.033f));
        makeNode(N); makeNode(N + 0x800);
        store8(N + 0x375, one_in(40)); store8(N + 0x58, one_in(40));
        if (one_in(3)) { store32(N + 0x3C0, N + 0x800); store32(N + 0x3C4, 0x20006600); store32(0x20006600, 0x20006610); s_joint = rand() % 500 - 1; store32(0x20006658, (uint32_t)s_joint << 22 | (uint32_t)(rand() & 0x3FFF)); storeVec(N + 0x3D0, rndVec(9)); }
        const int32_t state = rand() % 6 - 1;
        states[state + 1]++;
        store32(A + 0x74, N); store32(A + 8, one_in(2) ? A : BODY);
        const Addr body = load32(A + 8);
        store32(BODY + 0x78C, (uint32_t)(rand() % 6 - 1));
        store32(A + 0x78C, (uint32_t)state); store32(A + 0x788, !one_in(40)); store32(A + 0x784, SET); store8(A + 0x780, one_in(4));
        store32(body + 0x8E0, (uint32_t)(rand() % 3)); store8(body + 0x810, one_in(2)); store32(body + 0x814, (uint32_t)(rand() % 4));
        if (one_in(4)) store32(body + 0x8B4, LOOK);
        store32(A + 0x794, one_in(5) ? 900 : 1100);
        store32(A + 0x718, 77); storeVec(A + 0x6F0, rndVec(9));
        for (int k = 0; k < 4; k++) {
            const Addr a = ACT + 0x200 * k;
            store32(a, VT); store32(a + 0xC, a + 0x120); store32(a + 0x124, k == 0 && one_in(3) ? 0x10A : k == 0 && one_in(3) ? 0x10B : 0x108);
            store32(a + 0x14, a + 0x140); store32(a + 0x150, (uint32_t)(4 + rand() % 3));
            store8(a + 0x5A, one_in(3)); storeFloat(a + 0x90, one_in(2) ? 1.0f : 2.0f); storeFloat(a + 0x190, rnd(0, 5));
            store8(a + 0x100, one_in(2)); store8(a + 0x101, one_in(2)); store8(a + 0x102, one_in(2));
        }
        store32(A + 0x79C, one_in(4) ? 0 : ACT); store32(A + 0x7A0, one_in(4) ? 0 : ACT + 0x200); store32(A + 0x7A8, one_in(4) ? 0 : ACT + 0x400); store32(A + 0x7AC, one_in(3) ? 0 : ACT + 0x600);
        store32(A + 0x18, one_in(5) ? 0 : ACT + 0x600); store32(A + 0x14, N); store32(A + 0x470, one_in(6) ? 0xFFFFFFFFu : 3);
        storeFloat(A + 0x7B0, rnd(0, 1)); storeFloat(A + 0x48C, one_in(5) ? 0 : rnd(1, 6)); storeFloat(A + 0x490, rnd(1, 20)); storeFloat(A + 0x494, rnd(1, 20));
        storeVec(A + 0x20, mul(rndVec(0.6f), _mm_setr_ps(1, 1, 1, 0))); storeVec(A + 0x30, rndVec(2)); storeVec(A + 0x40, rndVec(20)); storeVec(A + 0x50, rndVec(4));
        storeVec(A + 0x750, one_in(3) ? zero() : rndVec(one_in(2) ? 5.0f : 0.6f)); storeFloat(A + 0x760, rnd(-3, 3)); storeFloat(A + 0x740, one_in(3) ? 0.9f : 0.3f);
        for (int k = 0; k < 3; k++) store32(SET + 4 * k, (uint32_t)(4 + rand() % 3));
        storeFloat(SET + 0x24, 0.5f); storeFloat(SET + 0x30, rnd(0, 3)); storeFloat(SET + 0x34, rnd(0.2f, 2)); storeFloat(SET + 0x6C, one_in(3) ? 0 : rnd(0, 40));
        store32(SET + 0x74, one_in(2) ? 0 : N + 0x800); storeVec(SET + 0x80, rndVec(20)); store8(SET + 0x92, one_in(2)); store8(SET + 0x93, one_in(2));
        if (!one_in(4)) {
            store32(A + 0x7C4, PATH); store8(PATH + 0x18, one_in(5)); store32(PATH + 0x14, one_in(5) ? 0xFFFFFFFFu : 2); store32(PATH + 0x1C, one_in(2) ? 0 : N + 0x800);
            store32(PATH + 0x30, (uint32_t)(rand() % 4));
            for (int k = 1; k < 5; k++) storeVec(PATH + 0x30 + 16 * k, one_in(3) ? add(loadVec(N + 0x90), rndVec(1)) : rndVec(20));
        }
        store32(A + 0x7CC, (uint32_t)(rand() % 3)); storeVec(A + 0x7E0, rndVec(20)); store32(A + 0x7C8, (uint32_t)(rand() % 4 - 1)); store32(A + 0x7D4, 9);
        const int near = rand() % 4;
        store32(A + 0x768, (uint32_t)near);
        for (int k = 0; k < near; k++) {
            const Addr o = OTHER + 0x2000 * k;
            store32(A + 0x76C + 4 * k, o); store32(o + 0x1520 + 0x7C8, (uint32_t)(rand() % 4 - 1)); store32(o + 0x1520 + 0x784, SET + 0x100 + 0x100 * k); store8(SET + 0x190 + 0x100 * k, one_in(2));
        }
        memcpy(before, vm_base + MEM, SIZE);
        for (int pass = 0; pass < 2; pass++) {
            s_log.n = 0;
            c->gpr[1] = 0x20100000; c->gpr[2] = 0x009DB730; c->gpr[3] = A;
            if (!pass) {
                func_001DF860(c);
                s_theirs = s_log;
                memcpy(theirs, vm_base + MEM, SIZE);
                memcpy(vm_base + MEM, before, SIZE);
            } else if (!finishWalk(c, A)) { printf("left to the game\n"); return 1; }
        }
        calls += s_log.n;
        after[(int32_t)load32(A + 0x78C) + 1]++;
        faced += load32(body + 0x8B0) == 2;
        /* the angle conversion and a distance may differ in the last digits: both sides' numbers to 0.1 % */
        const char* what = 0;
        double off = 0;
        if (s_log.n != s_theirs.n) what = "number of calls";
        for (int k = 0; !what && k < s_log.n; k++) {
            if (s_log.c[k].code != s_theirs.c[k].code) what = "a call";
            for (int i = 0; i < 9 && !what; i++) { const float x = s_log.c[k].v[i], y = s_theirs.c[k].v[i], d = fabsf(x - y) / fmaxf(1, fabsf(y)); if (!(d < 1e-3f)) what = "a value"; else if (d > off) off = d; }
        }
        for (uint32_t k = 0; !what && k < SIZE; k += 4) {
            uint32_t w; memcpy(&w, theirs + k, 4); w = __builtin_bswap32(w);
            const uint32_t m = load32(MEM + k);
            if (w == m || (k & 15) == 12) continue;              /* (a vector's 4th number is not looked at) */
            float x, y; memcpy(&x, &w, 4); memcpy(&y, &m, 4);
            const float d = fabsf(x - y) / fmaxf(1, fabsf(y));
            if (!(d < 1e-3f)) { what = "memory"; printf("at +%x: %g, ours %g\n", k, x, y); } else if (d > off) off = d;
        }
        if (off > worst) worst = off;
        if (what && bad++ < 6) {
            printf("case %d, state %d: %s\n", n, state, what);
            for (int k = 0; k < s_log.n || k < s_theirs.n; k++)
                printf("   %s%x %g %g %g | %s%x %g %g %g\n", k < s_theirs.n ? "" : "-", s_theirs.c[k].code, s_theirs.c[k].v[0], s_theirs.c[k].v[2], s_theirs.c[k].v[5],
                       k < s_log.n ? "" : "-", s_log.c[k].code, s_log.c[k].v[0], s_log.c[k].v[2], s_log.c[k].v[5]);
        }
    }
    printf("states before %d %d %d %d %d %d, after %d %d %d %d %d %d; %d calls, %d faced a way; worst difference %g; %d bad\n", states[0], states[1], states[2], states[3], states[4], states[5],
           after[0], after[1], after[2], after[3], after[4], after[5], calls, faced, worst, bad);
    if (s_wrongJoint) printf("%d times another joint\n", s_wrongJoint);
    return bad != 0 || s_wrongJoint;
}
