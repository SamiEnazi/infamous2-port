#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lifted.inc"
#include "../../natives/main/math_leaves.cpp"

extern "C" { uint8_t* vm_base; int vm_inline_ok = 1; uint32_t ppu_vm_size = 0; uint32_t ppu_hle_inject_base = 0xFFFFFFF0u; }
namespace game { bool g_nanCheck = false; void nanHitAt(int, const char*, const char*, Addr, uint32_t) {} }

static uint32_t B(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float F(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
struct Res { int r3; uint32_t w[4]; bool wrote; };
static const uint32_t OUT = 0x03E00000u, STK = 0x03F00000u;
static void fillSent() { for (int i = 0; i < 4; i++) { uint32_t s = __builtin_bswap32(0xDEADBEEFu); memcpy(vm_base + OUT + 4 * i, &s, 4); } }
using game::Addr;
static Res grab(ppu_context& c) { Res r; r.r3 = (int)(int32_t)c.gpr[3]; r.wrote = false; for (int i = 0; i < 4; i++) { r.w[i] = game::load32(OUT + 4 * i); if (r.w[i] != 0xDEADBEEFu) r.wrote = true; } return r; }
static ppu_context mk(const uint32_t a[4], const uint32_t b[4], const uint32_t cc[4])
{
    ppu_context c; memset(&c, 0, sizeof c);
    c.gpr[1] = STK; c.gpr[2] = 0x9DB730ull; c.gpr[3] = OUT;
    for (int i = 0; i < 4; i++) { c.vr[2].w[i] = __builtin_bswap32(a[i]); c.vr[3].w[i] = __builtin_bswap32(b[i]); c.vr[4].w[i] = __builtin_bswap32(cc[i]); }
    return c;
}
static const char* cls(uint32_t u) { uint32_t e = u & 0x7F800000u, m = u & 0x7FFFFFu; if (e == 0x7F800000u) return m ? "NaN" : "inf"; if (e == 0) return m ? "den" : "0"; return "fin"; }
static int g_diff = 0, g_gameNaN = 0, g_pcNaN = 0, g_n = 0;
static void run(const char* name, const uint32_t a[4], const uint32_t b[4], const uint32_t cc[4], bool quiet = false)
{
    ppu_context c1 = mk(a, b, cc), c2 = mk(a, b, cc);
    fillSent(); lifted_triangle_plane(&c1); Res g = grab(c1);
    fillSent(); game::triangle_plane(&c2); Res p = grab(c2);
    bool gn = false, pn = false; for (int i = 0; i < 4; i++) { gn |= g.wrote && game::nanBits(g.w[i]); pn |= p.wrote && game::nanBits(p.w[i]); }
    bool same = g.r3 == p.r3 && g.wrote == p.wrote; for (int i = 0; i < 4; i++) same &= (g.w[i] == p.w[i]);
    bool classSame = g.r3 == p.r3 && g.wrote == p.wrote; for (int i = 0; i < 4; i++) classSame &= !strcmp(cls(g.w[i]), cls(p.w[i]));
    g_n++; g_gameNaN += gn; g_pcNaN += pn; if (!same) g_diff++;
    if (!quiet || !classSame)
        printf("%-34s game r3=%d %s [%08X %08X %08X %08X]  pc r3=%d %s [%08X %08X %08X %08X]  %s\n", name, g.r3, g.wrote ? "w" : "-", g.w[0], g.w[1], g.w[2], g.w[3],
               p.r3, p.wrote ? "w" : "-", p.w[0], p.w[1], p.w[2], p.w[3], same ? "bit-equal" : classSame ? "same-class" : "DIFF");
}
#define V(x, y, z) {B(x), B(y), B(z), B(0.f)}
extern "C" unsigned char g_ppu_st_pmap[1u << 20];
extern "C" int ppu_hook_register(uint32_t, ppu_hook_fn volatile*) { return 0; }
int main()
{
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    vm_base = (uint8_t*)calloc(1, 0x04000000);
    FILE* f = fopen("image.bin", "rb"); if (!f || fread(vm_base, 1, 0xB00000, f) != 0xB00000) return 2; fclose(f);
    const float INF = INFINITY, NAN_ = NAN, BIG = 1e19f, HUGE_ = 3e38f, TINY = 1e-30f, DEN = 1e-40f;
    struct { const char* n; uint32_t a[4], b[4], c[4]; } T[] = {
        {"unit right triangle", V(0,0,0), V(1,0,0), V(0,1,0)},
        {"big good triangle", V(0,0,0), V(100,0,0), V(0,100,5)},
        {"zero area (all same)", V(1,2,3), V(1,2,3), V(1,2,3)},
        {"collinear", V(0,0,0), V(1,1,1), V(2,2,2)},
        {"dup a=b", V(0,0,0), V(0,0,0), V(0,1,0)},
        {"dup b=c", V(0,0,0), V(1,0,0), V(1,0,0)},
        {"tiny edges 1e-30", V(0,0,0), V(TINY,0,0), V(0,TINY,0)},
        {"denormal edges", V(0,0,0), V(DEN,0,0), V(0,DEN,0)},
        {"sliver 1e-3 apart", V(0,0,0), V(100,0,0), V(50,1e-6f,0)},
        {"edge product ~0.1", V(0,0,0), V(0.3162f,0,0), V(0,0.3162f,0)},
        {"big 1e19 edges", V(0,0,0), V(BIG,0,0), V(0,BIG,0)},
        {"big 1e19 collinear-ish", V(0,0,0), V(BIG,BIG,0), V(BIG,BIG*0.99f,0)},
        {"huge 3e38 edges", V(0,0,0), V(HUGE_,0,0), V(0,HUGE_,0)},
        {"huge 2e19 diag", V(0,0,0), V(2e19f,2e19f,2e19f), V(-2e19f,2e19f,0)},
        {"e1e2 ~1e13 (n.n overflows)", V(0,0,0), V(1e13f,0,0), V(0,1e13f,1e12f)},
        {"e1e2 ~1e10 ok", V(0,0,0), V(1e10f,0,0), V(0,1e10f,0)},
        {"inf in b", V(0,0,0), V(INF,0,0), V(0,1,0)},
        {"inf in a", V(INF,0,0), V(0,0,0), V(0,1,0)},
        {"inf in c.z", V(0,0,0), V(1,0,0), V(0,1,INF)},
        {"NaN in b.x", V(0,0,0), V(NAN_,0,0), V(0,1,0)},
        {"NaN in c.y", V(0,0,0), V(1,0,0), V(0,NAN_,0)},
        {"all-ones (FFFFFFFF) in c.z", V(0,0,0), V(1,0,0), {B(0),B(0),0xFFFFFFFFu,B(0)}},
        {"all-ones in a.x", {0xFFFFFFFFu,B(0),B(0),B(0)}, V(1,0,0), V(0,1,0)},
        {"NaN only in w lanes", {B(0),B(0),B(0),0xFFFFFFFFu}, {B(1),B(0),B(0),0xFFFFFFFFu}, {B(0),B(1),B(0),0xFFFFFFFFu}},
        {"w lanes huge", {B(0),B(0),B(0),B(INF)}, {B(1),B(0),B(0),B(1e30f)}, {B(0),B(1),B(0),B(-INF)}},
        {"negative -0 zeros", V(-0.f,-0.f,-0.f), V(1,0,0), V(0,1,0)},
        {"a far (1e6) good tri", V(1e6f,1e6f,1e6f), V(1e6f+2,1e6f,1e6f), V(1e6f,1e6f+2,1e6f)},
    };
    for (auto& t : T) run(t.n, t.a, t.b, t.c);
    /* random sweep: every class of float in every lane */
    uint64_t s = 0x9E3779B97F4A7C15ull; auto rnd = [&]() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; };
    const uint32_t special[] = {0, 0x80000000u, 1, 0x007FFFFFu, 0x00800000u, 0x3F800000u, 0xBF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u, 0xFFFFFFFFu, 0x7F800001u, 0x5F000000u, 0x1F000000u, 0x4B000000u};
    int NS = sizeof special / 4; g_n = 0; g_diff = 0; g_gameNaN = g_pcNaN = 0;
    int diffClass = 0, ngame = 0, npc = 0, gnotpc = 0, pcnotg = 0;
    for (int it = 0; it < 4000000; it++) {
        uint32_t v[3][4];
        int mode = it % 6;
        for (int k = 0; k < 3; k++) for (int l = 0; l < 4; l++) {
            uint64_t r = rnd();
            if (mode == 0) v[k][l] = special[r % NS];
            else if (mode == 1) v[k][l] = B((float)((int)(r % 2001) - 1000) * (l == 3 ? 1e30f : 1.0f));
            else if (mode == 2) v[k][l] = (uint32_t)(r >> 32);
            else if (mode == 4) v[k][l] = l == 3 ? special[r % NS] : (k == 0 ? B((float)((int)(r % 201) - 100) * 0.5f) : (((r >> 40) & 3) == 0 ? B(0.f) : B((float)((int)(r % 201) - 100) * 0.5f)));
            else if (mode == 5) { static uint32_t base[3]; float t = (float)((int)(r % 2001) - 1000) * 0.37f; v[k][l] = l == 3 ? 0 : B(k == 0 ? t : (k == 1 ? t + (float)((r >> 32) & 7) * 1e-3f : t * (1.0f + (float)((r >> 36) & 3) * 1e-4f))); }
            else v[k][l] = (r & 8) ? B(ldexpf((float)((int)(r % 2001) - 1000), (int)(r >> 20) % 70 - 35)) : special[(r >> 3) % NS];
        }
        ppu_context c1 = mk(v[0], v[1], v[2]), c2 = mk(v[0], v[1], v[2]);
        fillSent(); lifted_triangle_plane(&c1); Res g = grab(c1);
        fillSent(); game::triangle_plane(&c2); Res p = grab(c2);
        bool gn = false, pn = false; for (int i = 0; i < 4; i++) { gn |= g.wrote && game::nanBits(g.w[i]); pn |= p.wrote && game::nanBits(p.w[i]); }
        static int modeN[6], modeD[6], modeGN[6], modePN[6], modeR3[6]; modeN[mode]++; modeGN[mode] += gn; modePN[mode] += pn;
        ngame += gn; npc += pn; gnotpc += gn && !pn; pcnotg += pn && !gn;
        bool cs = g.r3 == p.r3 && g.wrote == p.wrote; for (int i = 0; i < 4; i++) cs &= !strcmp(cls(g.w[i]), cls(p.w[i]));
        if (pn && p.w[0] != 0x7FC00000u && p.w[0] != 0xFFC00000u) { static int shown = 0; if (shown++ < 8) printf("PCNAN-PAYLOAD it=%d a=%08X %08X %08X %08X b=%08X %08X %08X %08X c=%08X %08X %08X %08X | game r3=%d [%08X %08X %08X %08X] pc [%08X %08X %08X %08X]\n", it, v[0][0],v[0][1],v[0][2],v[0][3],v[1][0],v[1][1],v[1][2],v[1][3],v[2][0],v[2][1],v[2][2],v[2][3], g.r3,g.w[0],g.w[1],g.w[2],g.w[3],p.w[0],p.w[1],p.w[2],p.w[3]); }
        if (!cs) modeD[mode]++;
        if (it == 3999999) for (int m = 0; m < 6; m++) printf("mode %d: %d cases, class diffs %d, game NaN %d, pc NaN %d\n", m, modeN[m], modeD[m], modeGN[m], modePN[m]);
        if (!cs) { bool gNanPcSkip = gn && p.r3 == 0 && !p.wrote; static int cat1 = 0, cat2 = 0; if (gNanPcSkip) cat1++; else { cat2++; if (cat2 <= 6) printf("OTHER-DIFF it=%d a=%08X %08X %08X %08X b=%08X %08X %08X %08X c=%08X %08X %08X %08X | game r3=%d [%08X %08X %08X %08X] pc r3=%d [%08X %08X %08X %08X]\n", it, v[0][0],v[0][1],v[0][2],v[0][3],v[1][0],v[1][1],v[1][2],v[1][3],v[2][0],v[2][1],v[2][2],v[2][3], g.r3,g.w[0],g.w[1],g.w[2],g.w[3],p.r3,p.w[0],p.w[1],p.w[2],p.w[3]); } if (it == 3999999) printf("class diffs: game writes NaN plane (r3=1) but pc returns 0: %d; other: %d\n", cat1, cat2); if (diffClass++ < 0) printf("DIFFCLASS it=%d mode=%d a=%08X %08X %08X %08X b=%08X %08X %08X %08X c=%08X %08X %08X %08X | game r3=%d [%08X %08X %08X %08X] pc r3=%d [%08X %08X %08X %08X]\n", it, mode, v[0][0],v[0][1],v[0][2],v[0][3],v[1][0],v[1][1],v[1][2],v[1][3],v[2][0],v[2][1],v[2][2],v[2][3], g.r3,g.w[0],g.w[1],g.w[2],g.w[3],p.r3,p.w[0],p.w[1],p.w[2],p.w[3]); }
    }
    printf("random: 4000000 cases, game NaN/inf output %d, pc NaN/inf output %d, game-only %d, pc-only %d, class differences %d\n", ngame, npc, gnotpc, pcnotg, diffClass);
    return 0;
}
extern "C" {
unsigned char g_ppu_toc_ok[4096]; unsigned char g_ppu_st_pmap[1u << 20];
void ppu_lean_st16(uint32_t, uint16_t) {} void ppu_lean_st32(uint32_t, uint32_t) {} void ppu_lean_st64(uint32_t, uint64_t) {}
void ppu_store_pm_recheck(uint32_t, uint32_t) {}
}
