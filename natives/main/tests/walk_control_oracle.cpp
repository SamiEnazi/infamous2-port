/* Host test of walk_clips.cpp and walk_control.h's lean against the game's translated functions (0x2498C, 0x2521C, 0x4A398) on made-up
 * characters. Not part of the build: it needs those functions cut out of work/port/recompiled and the game's ELF (argument 1).
 * Exit 0 = good. */
#include "ppu_recomp.h"
#include <stdio.h>
/* (the module's own small C headers are in the way of the compiler's: what they leave out) */
extern "C" { int __cdecl rand(void); size_t __cdecl fread(void*, size_t, size_t, FILE*); int __cdecl fclose(FILE*); FILE* __cdecl fopen(const char*, const char*); }
#define RAND_MAX 0x7fff
static float fabsf(float x) { return __builtin_fabsf(x); }
static float fmaxf(float a, float b) { return a > b ? a : b; }
#include "../walk_clips.h"
#include "../walk_control.h"
#include "../world_rates.h"

using namespace game;
void func_0002498C(ppu_context*); void func_0002521C(ppu_context*); void func_0004A398(ppu_context*);

static float s_got[64]; static uint32_t s_count; static Vec s_profile, s_scale;
static float s_mine[64]; static bool s_done, s_fell;
void func_0001F5C4(ppu_context* c) { returnVec(c, s_scale); }
void func_0001FD5C(ppu_context* c)
{
    s_count = argInt(c, 7);
    for (uint32_t k = 0; k < s_count; k++) s_got[k] = loadFloat(argInt(c, 8) + 4 * k);
    s_profile = argVec(c, 2);
}
void func_004EA0F8(ppu_context* c) { storeMat4(argInt(c, 3), orthonormalize(loadMat4(argInt(c, 4)))); }
void func_00630538(ppu_context* c) { memset(vm_base + argInt(c, 3), (int)argInt(c, 4), argInt(c, 5)); }
namespace game {
bool groupOn(int) { return true; }
bool world_rate_on(WorldRate) { return false; }
void world_rate_walk_met(float, float) {}
Vec entityScale(Addr, Addr) { return s_scale; }
bool moveBlendWeights(Addr, const float* w, uint32_t n, Vec) { memcpy(s_mine, w, 4 * n); s_done = true; return true; }
void call(ppu_context*, Method, uint32_t) { s_fell = true; }
}
static float rnd(float a, float b) { return a + (b - a) * (float)rand() / RAND_MAX; }
static Vec rndVec(float m) { return _mm_setr_ps(rnd(-m, m), rnd(-m, m), rnd(-m, m), rnd(-9, 9)); }
static ppu_context* s_c;
static void fresh() { s_c->gpr[1] = 0x20100000; s_c->gpr[2] = 0x009DB730; s_done = s_fell = false; s_count = 0; }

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
    s_c = &context;
    const Addr blend = 0x20000000, clips = 0x20001000, rows = 0x20002000, table = 0x20004000, a1 = 0x20006000, a2 = 0x20006100, self = 0x20007000, node = 0x20008000;
    double worstLean = 0, worstWalk = 0, worstSpring = 0;
    int bad = 0, fell = 0, noNumber = 0;
    for (int n = 0; n < 200000; n++) {
        const int rowCount = 1 + rand() % 4;
        store32(blend + 0x14, clips); store32(blend + 0x1C, 0x20009000); store8(blend + 0xAE, rand() % 4 == 0);
        store32(clips + 0x34, a1); store32(a1, a2); store32(a2, 0x2000A000); store32(0x2000A000 + 0x40, table);
        store32(clips + 0x64, 32); store32(clips + 0x7C, rows); store32(clips + 0x80, rowCount);
        const bool forward = rand() & 1, back = rand() & 1;
        float key = rnd(0, 1);
        for (int r = 0; r < rowCount; r++, key += rnd(0.1f, 2)) {
            storeFloat(rows + 80 * r + 0x20, key);
            for (int d = 0; d < 11; d++) {
                const bool none = d == 5 ? !forward : d == 8 ? !back : d == 6 || d == 7 ? forward : d == 9 || d == 10 ? back : false;
                store32(rows + 80 * r + 0x24 + 4 * d, none ? 0xFFFFFFFFu : (uint32_t)(rand() % 32));
            }
        }
        for (int k = 0; k < 32; k++) { storeFloat(table + 48 * k + 4, rnd(0.3f, 2)); storeVec(table + 48 * k + 0x10, rndVec(5)); }
        s_scale = _mm_mul_ps(one(), splat(rnd(0.5f, 1.5f)));
        const float speed = rnd(-1, 8);
        const bool walk = n & 1;
        const Vec value = walk ? rndVec(6) : _mm_mul_ps(rndVec(1), splat(0.9f)), profile = _mm_setr_ps(1, 2, 3, 0);
        fresh();
        s_c->gpr[3] = blend; s_c->fpr[1] = speed;
        returnVec(s_c, profile);
        _mm_storeu_si128((__m128i*)&s_c->vr[3], swapWords(_mm_castps_si128(value)));
        walk ? func_0002521C(s_c) : func_0002498C(s_c);
        fresh();
        walk ? walkClips(s_c, blend, profile, value, speed) : leanClips(s_c, blend, profile, value, speed);
        if (s_fell || !s_done) { fell++; continue; }
        bool theirs = false, ours = false;                       /* a triangle without area: the game gets NaN, the PC code must not */
        for (int k = 0; k < 32; k++) { theirs |= !(fabsf(s_got[k]) < 1e30f); ours |= !(fabsf(s_mine[k]) < 1e30f); }
        if (ours) { bad++; continue; }
        if (theirs) { noNumber++; continue; }
        float most = 0, off = 0;
        for (int k = 0; k < 32; k++) { most = fmaxf(most, fabsf(s_got[k])); off = fmaxf(off, fabsf(s_got[k] - s_mine[k])); if (!(fabsf(s_got[k] - s_mine[k]) < 1e30f)) off = 1e30f; }
        off /= fmaxf(most, 1.0f);
        double& w = walk ? worstWalk : worstLean;
        if (off > w) w = off;
        if (off > 0.01f && bad++ < 6) {
            printf("%s case %d off %g\n", walk ? "walk" : "lean", n, off);
            for (int k = 0; k < 32; k++) if (s_got[k] != 0 || s_mine[k] != 0) printf("  %d: %g %g\n", k, s_got[k], s_mine[k]);
        }
    }
    const Addr tuning = 0x00743CB0;
    const auto curve = [](Addr p) { return Curve{loadFloat(p), loadFloat(p + 4), loadFloat(p + 8), loadFloat(p + 16), loadFloat(p + 20)}; };
    const LeanTuning k = {curve(tuning), curve(tuning + 0x20), curve(tuning + 0x50), curve(tuning + 0x70)};
    store32(rows + 0x24, 0);
    for (int n = 0; n < 200000; n++) {
        const float dt = rnd(0.004f, 0.0333f), top = rand() % 8 ? rnd(1, 8) : 0.0f, push = rnd(1, 20);
        storeFloat(0x00A2C508, dt);
        store32(self + 4, node); store32(self + 8, blend);
        for (int r = 0; r < 4; r++) storeVec(node + 0xB0 + 16 * r, rndVec(2));
        Lean l = {_mm_mul_ps(rndVec(1), splat(0.7f)), rndVec(3)};
        storeVec(self + 0x10, l.place); storeVec(self + 0x20, l.speed);
        const Vec have = rand() % 6 ? rndVec(6) : zero(), want = rand() % 6 ? rndVec(6) : rand() % 2 ? zero() : have;
        storeFloat(self + 0x100, top); storeFloat(self + 0x104, push);
        fresh();
        s_c->gpr[3] = self; s_c->gpr[9] = self + 0x100;
        returnVec(s_c, have);
        _mm_storeu_si128((__m128i*)&s_c->vr[3], swapWords(_mm_castps_si128(want)));
        func_0004A398(s_c);
        float pace;
        const Vec to = leanFor(k, have, want, top, push, dt, &pace);
        leanStep(k, &l, to, pace, dt);
        const Vec d1 = absolute(sub(l.place, loadVec(self + 0x10))), d2 = absolute(sub(l.speed, loadVec(self + 0x20)));
        float o[8]; _mm_storeu_ps(o, d1); _mm_storeu_ps(o + 4, d2);
        float off = 0;
        for (int i = 0; i < 7; i++) if (i != 3) off = o[i] < 1e30f ? fmaxf(off, o[i]) : 1e30f;
        if (off > worstSpring) worstSpring = off;
        if (off > 0.001f && bad++ < 9) printf("lean step case %d off %g\n", n, off);
    }
    printf("lean shares off by at most %g, walk shares %g, lean step %g; %d cases left to the game, %d where only the game gets NaN, %d bad\n", worstLean, worstWalk, worstSpring, fell, noNumber, bad);
    return bad != 0;
}
