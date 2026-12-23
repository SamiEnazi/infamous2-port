/* Host test: the game's translated float_to_half and move_toward_point against natives/main's PC versions (see
 * nan_leaves_host.py). float_to_half: every float word. move_toward_point: edge cases and random inputs, every lane
 * compared bit for bit (w too: the NaN check's hits at 0x46D0B8 were all-ones words in w). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lifted.inc"
#include "../../natives/main/math_leaves.cpp"

extern "C" { uint8_t* vm_base; int vm_inline_ok = 1; uint32_t ppu_vm_size = 0; uint32_t ppu_hle_inject_base = 0xFFFFFFF0u; }
namespace game { bool g_nanCheck = false; void nanHitAt(int, const char*, const char*, Addr, uint32_t) {} }
extern "C" {
unsigned char g_ppu_toc_ok[4096]; unsigned char g_ppu_st_pmap[1u << 20];
void ppu_lean_st16(uint32_t, uint16_t) {} void ppu_lean_st32(uint32_t, uint32_t) {} void ppu_lean_st64(uint32_t, uint64_t) {}
void ppu_store_pm_recheck(uint32_t, uint32_t) {}
int ppu_hook_register(uint32_t, ppu_hook_fn volatile*) { return 0; }
}
using game::Addr;
static uint32_t B(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static const uint32_t STK = 0x03F00000u, OUT = 0x03E00000u;

/* f1 as the PPU holds a single loaded with lfs: the word's value as a double, NaN payloads kept (not quieted) */
static double lfs(uint32_t w)
{
    if ((w & 0x7F800000u) == 0x7F800000u) {
        const uint64_t d = ((uint64_t)(w >> 31) << 63) | (0x7FFull << 52) | ((uint64_t)(w & 0x7FFFFFu) << 29);
        double x; memcpy(&x, &d, 8); return x;
    }
    float f; memcpy(&f, &w, 4); return (double)f;
}
static ppu_context base()
{
    ppu_context c; memset(&c, 0, sizeof c);
    c.gpr[1] = STK; c.gpr[2] = 0x9DB730ull;
    return c;
}

static void halfAll()
{
    uint64_t diff = 0, nonFinite = 0, nonFiniteDiff = 0, shown = 0;
    uint64_t s = 0x243F6A8885A308D3ull;
    for (uint64_t w = 0; w <= 0xFFFFFFFFull; w++) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        ppu_context a = base(), b = base();
        a.gpr[0] = b.gpr[0] = s;                                 /* (r0 on entry: random, the game's code must not depend on it) */
        a.fpr[1] = b.fpr[1] = lfs((uint32_t)w);
        func_004F2D34_lifted(&a);
        game::float_to_half(&b);
        const bool nf = ((uint32_t)w & 0x7F800000u) == 0x7F800000u;
        nonFinite += nf;
        if ((uint32_t)a.gpr[3] != (uint32_t)b.gpr[3]) {
            diff++; nonFiniteDiff += nf;
            if (shown++ < 8) printf("  float_to_half %08X: game %08X pc %08X\n", (uint32_t)w, (uint32_t)a.gpr[3], (uint32_t)b.gpr[3]);
        }
        if (w == 0x7F800000u || w == 0xFF800000u || w == 0x7FC00000u || w == 0xFFFFFFFFu)
            printf("  float_to_half %08X -> game %04X pc %04X\n", (uint32_t)w, (uint32_t)a.gpr[3] & 0xFFFF, (uint32_t)b.gpr[3] & 0xFFFF);
    }
    printf("float_to_half: 4294967296 words, %llu not the same (%llu of the %llu NaN/inf words)\n", (unsigned long long)diff,
           (unsigned long long)nonFiniteDiff, (unsigned long long)nonFinite);
}

struct Move { bool taken; uint32_t v2[4], out[4]; };
static void setVec(ppu_vr& v, const uint32_t* w) { for (int i = 0; i < 4; i++) v.w[i] = __builtin_bswap32(w[i]); }
static void getVec(const ppu_vr& v, uint32_t* w) { for (int i = 0; i < 4; i++) w[i] = __builtin_bswap32(v.w[i]); }
static void sentinel() { for (int i = 0; i < 4; i++) game::store32(OUT + 4 * i, 0xDEADBEEFu); }
static Move moveOne(bool game, const uint32_t* from, const uint32_t* to, const uint32_t* prof, uint32_t limit, bool withOut)
{
    ppu_context c = base();
    setVec(c.vr[2], from); setVec(c.vr[3], to); setVec(c.vr[4], prof);
    c.fpr[1] = lfs(limit);
    game::store32(STK + 0x74, withOut ? OUT : 0);
    sentinel();
    Move m;
    if (game) { func_004EFEAC_lifted(&c); m.taken = true; }
    else m.taken = game::move_toward_point(&c);
    getVec(c.vr[2], m.v2);
    for (int i = 0; i < 4; i++) m.out[i] = game::load32(OUT + 4 * i);
    return m;
}
static uint64_t g_valueDiff, g_valueShown, g_valueDiffFinite;
static uint64_t g_cases, g_taken, g_diff, g_wDiff, g_xyzNaN, g_wNaNIn, g_wKept, g_shown;
static void moveCase(const char* name, const uint32_t* from, const uint32_t* to, const uint32_t* prof, uint32_t limit, bool withOut)
{
    const Move g = moveOne(true, from, to, prof, limit, withOut), p = moveOne(false, from, to, prof, limit, withOut);
    g_cases++;
    if (!p.taken) return;                                        /* the game's own runs */
    g_taken++;
    bool same = true, wSame = g.v2[3] == p.v2[3] && g.out[3] == p.out[3];
    for (int i = 0; i < 3; i++) same &= g.v2[i] == p.v2[i] && g.out[i] == p.out[i];
    if (!same) g_diff++;
    /* the same value: bits, or both NaN, or both zero (+0 / -0) */
    auto sameValue = [](uint32_t a, uint32_t b) { return a == b || (game::nanBits(a) && game::nanBits(b) && (a & 0x7FFFFFu) && (b & 0x7FFFFFu)) || !((a | b) & 0x7FFFFFFFu); };
    bool value = true;
    for (int i = 0; i < 3; i++) value &= sameValue(g.v2[i], p.v2[i]) && sameValue(g.out[i], p.out[i]);
    bool finiteIn = !game::nanBits(limit);
    for (int i = 0; i < 3; i++) finiteIn &= !game::nanBits(from[i]) && !game::nanBits(to[i]) && !game::nanBits(prof[i]);
    if (!value && finiteIn) g_valueDiffFinite++;
    if (!value) { g_valueDiff++; if (finiteIn && g_valueShown++ < 12) printf("  VALUE-DIFF from %08X %08X %08X %08X to %08X %08X %08X %08X prof %08X %08X %08X lim %08X | game %08X %08X %08X out %08X %08X %08X | pc %08X %08X %08X out %08X %08X %08X\n",
        from[0], from[1], from[2], from[3], to[0], to[1], to[2], to[3], prof[0], prof[1], prof[2], limit, g.v2[0], g.v2[1], g.v2[2], g.out[0], g.out[1], g.out[2], p.v2[0], p.v2[1], p.v2[2], p.out[0], p.out[1], p.out[2]); }
    if (!wSame) g_wDiff++;
    const bool wIn = game::nanBits(from[3]) || game::nanBits(to[3]);
    if (wIn) { g_wNaNIn++; if (g.v2[3] == p.v2[3]) g_wKept++; }
    bool xyzNaN = false;
    for (int i = 0; i < 3; i++) xyzNaN |= game::nanBits(g.v2[i]);
    g_xyzNaN += xyzNaN;
    if (name || ((!same || !wSame) && g_shown++ < 4))
        printf("  %-36s from %08X %08X %08X %08X to %08X %08X %08X %08X | game %08X %08X %08X %08X pc %08X %08X %08X %08X %s\n", name ? name : "random",
               from[0], from[1], from[2], from[3], to[0], to[1], to[2], to[3], g.v2[0], g.v2[1], g.v2[2], g.v2[3], p.v2[0], p.v2[1], p.v2[2], p.v2[3],
               same && wSame ? "bit-equal" : same ? "w differs" : "DIFF");
    if (name || ((!same || !wSame) && g_shown <= 4))
        printf("  %-36s out%s game %08X %08X %08X %08X pc %08X %08X %08X %08X\n", "", withOut ? "" : "(none)", g.out[0], g.out[1], g.out[2], g.out[3], p.out[0], p.out[1], p.out[2], p.out[3]);
}

int main()
{
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    vm_base = (uint8_t*)calloc(1, 0x04000000);
    FILE* f = fopen("image.bin", "rb"); if (!f || fread(vm_base, 1, 0xB00000, f) != 0xB00000) return 2; fclose(f);

    if (!getenv("NO_HALF")) halfAll();

    /* move_toward_point: the profile at 0x46D0B8 is the TOC's vector (r30 - 0x7FD0); use it and others */
    const uint32_t prof[4] = {B(8.0f), B(2.0f), B(0.5f), B(0.0f)}, profSlow[4] = {B(0.0f), B(1.0f), B(1.0f), 0};
    const uint32_t limit = B(1.0f / 30.0f);
    const uint32_t zero[4] = {0, 0, 0, 0};
    struct { const char* n; uint32_t from[4], to[4]; } T[] = {
        {"plain", {B(3), B(4), B(0), B(0)}, {0, 0, 0, 0}},
        {"w all ones (the hits at 0x46D0B8)", {B(3), B(-4), B(1), 0xFFFFFFFFu}, {0, 0, 0, 0}},
        {"w FFFF0000 (the other hit)", {B(0.5f), B(0.25f), B(-2), 0xFFFF0000u}, {0, 0, 0, 0}},
        {"w all ones, near (below 1e-4)", {B(1e-5f), 0, 0, 0xFFFFFFFFu}, {0, 0, 0, 0}},
        {"w all ones in to", {B(3), B(4), 0, 0}, {0, 0, 0, 0xFFFFFFFFu}},
        {"w +inf", {B(3), B(4), 0, 0x7F800000u}, {0, 0, 0, 0}},
        {"w NaN payload 7FC00123", {B(3), B(4), 0, 0x7FC00123u}, {0, 0, 0, 0}},
        {"w NaN payload in to", {B(3), B(4), 0, 0}, {0, 0, 0, 0x7FC00123u}},
        {"w sNaN 7F800001", {B(3), B(4), 0, 0x7F800001u}, {0, 0, 0, 0}},
        {"w denormal", {B(3), B(4), 0, 0x00000001u}, {0, 0, 0, 0}},
        {"x NaN", {0xFFFFFFFFu, B(4), 0, 0}, {0, 0, 0, 0}},
        {"x inf", {0x7F800000u, B(4), 0, 0}, {0, 0, 0, 0}},
        {"far 1e30", {B(1e30f), B(1e30f), 0, 0}, {0, 0, 0, 0}},
    };
    for (auto& t : T) { moveCase(t.n, t.from, t.to, prof, limit, false); moveCase(t.n, t.from, t.to, prof, limit, true); moveCase(t.n, t.from, t.to, profSlow, limit, true); }
    printf("move_toward_point edge cases: %llu, PC took %llu, xyz not the same %llu, w not the same %llu\n", (unsigned long long)g_cases,
           (unsigned long long)g_taken, (unsigned long long)g_diff, (unsigned long long)g_wDiff);
    g_cases = g_taken = g_diff = g_wDiff = g_xyzNaN = g_wNaNIn = g_wKept = 0;
    const uint32_t special[] = {0, 0x80000000u, 1, 0x007FFFFFu, 0x00800000u, 0x3F800000u, 0xBF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u,
                                0xFF800000u, 0x7FC00000u, 0xFFC00000u, 0xFFFFFFFFu, 0xFFFF0000u, 0x7F800001u, 0x5F000000u, 0x1F000000u};
    const int NS = sizeof special / 4;
    uint64_t s = 0x9E3779B97F4A7C15ull; auto rnd = [&]() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; };
    for (int it = 0; it < 2000000; it++) {
        uint32_t v[3][4], lim;
        const int mode = it % 4;
        for (int k = 0; k < 3; k++) for (int l = 0; l < 4; l++) {
            const uint64_t r = rnd();
            if (mode == 0) v[k][l] = l == 3 ? special[r % NS] : B((float)((int)(r % 2001) - 1000) * 0.05f);   /* real moves, any w */
            else if (mode == 1) v[k][l] = special[r % NS];
            else if (mode == 2) v[k][l] = (uint32_t)(r >> 32);
            else v[k][l] = (r & 8) ? B(ldexpf((float)((int)(r % 2001) - 1000), (int)(r >> 20) % 40 - 20)) : special[(r >> 3) % NS];
        }
        if (mode == 0) { v[2][0] = B(8.0f); v[2][1] = B(2.0f); v[2][2] = B(0.5f); }
        lim = mode == 0 ? limit : (uint32_t)rnd();
        moveCase(0, v[0], v[1], v[2], lim, (it & 1) != 0);
    }
    printf("move_toward_point random: %llu cases, PC took %llu, xyz not the same %llu, w not the same %llu; w NaN/inf in from or to %llu, "
           "w out = game's %llu; xyz NaN/inf out %llu; xyz values not the same (+0 = -0, NaN = NaN) %llu, of them with x, y, z, profile and limit finite %llu\n", (unsigned long long)g_cases, (unsigned long long)g_taken, (unsigned long long)g_diff,
           (unsigned long long)g_wDiff, (unsigned long long)g_wNaNIn, (unsigned long long)g_wKept, (unsigned long long)g_xyzNaN, (unsigned long long)g_valueDiff, (unsigned long long)g_valueDiffFinite);
    return 0;
}
