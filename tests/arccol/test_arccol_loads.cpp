/* test_arccol_loads.cpp -- the lightning colours over 50 loads (see the .py): arcs, particles and textures the game puts at
 * other addresses each time. The part of cheats.cpp under test is cut out of it (arccol_part.inc). */
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ppu_context.h"
#include "ps3emu/ppu_hooks.h"
#include "ps3emu/ps3_cheats.h"
extern "C" { uint8_t* vm_base; void (*g_vm_host_io_hook)(uint32_t, uint32_t, int); }
extern "C" void ppu_hook_call(struct ppu_context*, ppu_hook_body) {}
static double s_now = 1000.0;
static bool s_bound = true;
extern "C" uint32_t rsx_draw_engine_tex_bound_age(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { return s_bound ? 0u : ~0u; }
static uint32_t vm_read32(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
static void vm_write32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
namespace {
bool gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u && !(a & 3u); }
double now_s() { return s_now; }
#include "arccol_part.inc"

int s_bad;
void check(bool ok, const char* what, long a = 0, long b = 0) { printf("  [%s] %s", ok ? "ok" : "FAIL", what); if (a || b) printf(" (%ld of %ld)", a, b); puts(""); s_bad += !ok; }
const uint32_t kBlue[8] = { 0x3F3F7CEE, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
void game_arc(uint32_t def, uint32_t tint) { for (int k = 0; k < 8; k++) vm_write32(def + 0x1F0 + 4 * k, kBlue[k] ^ tint); }
bool grey(uint32_t def) { const uint32_t v = vm_read32(def + 0x1F0); return (v >> 24) == ((v >> 16) & 0xFF) && (v >> 24) == ((v >> 8) & 0xFF); }
void draw(uint32_t def, uint32_t ref)
{
    static struct ppu_context c;
    vm_write32(0x20000 + 0x14, def);
    c.gpr[3] = 0x20000; c.gpr[7] = ref;
    arccol_draw(&c);
}
void game_fx(uint32_t def)      /* a 3B9: evil reddish, good bluish */
{
    vm_write32(def, 0x3B9);
    vm_write32(def + 0x130, 0x9B190FFF); vm_write32(def + 0x134, 0xFFFFFFFF); vm_write32(def + 0x138, 0x4080FFFF); vm_write32(def + 0x13C, 0xFFFFFFFF);
}
constexpr uint32_t kTexLen = 64 * 32;            /* 64x32 DXT5, one level */
void game_tex(uint32_t off, uint8_t seed) { for (uint32_t i = 0; i < kTexLen; i++) vm_base[0xC0000000u + off + i] = (uint8_t)(i * 7 + seed); }
void ref_to(uint32_t ref, uint32_t off) { vm_write32(ref + 0x38, off); vm_write32(ref + 0x3C, 1u << 16 | 0x88u << 8 | 1u); vm_write32(ref + 0x50, 64u << 16 | 32u); }
}
int main()
{
    vm_base = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!vm_base || !VirtualAlloc(vm_base, 0x4000000, MEM_COMMIT, PAGE_READWRITE) || !VirtualAlloc(vm_base + 0xC0000000u, 0x4000000, MEM_COMMIT, PAGE_READWRITE)) return 2;
    g_arccol[0].store(2);                        /* red */
    long arcs = 0, fx = 0, tex = 0, n = 0;
    for (uint32_t load = 0; load < 50; load++) {
        s_now += 100;                            /* the loads are far apart; what was there before is not drawn again */
        for (uint32_t i = 0; i < 30; i++, n++) {
            const uint32_t def = 0x1000000u + (load * 30 + i) * 0x400, fdef = 0x2000000u + (load * 30 + i) * 0x400, off = 0x100000u + (load * 30 + i) * 0x1000;
            game_arc(def, 0); game_fx(fdef);
            ref_to(0x30000, i < 4 ? off : 0x90000u); if (i < 4) game_tex(off, (uint8_t)(load + i));
            s_now += 0.3;
            draw(def, 0x30000); arccol_fx(fdef);
            arcs += grey(def); fx += vm_read32(fdef + 0x130) >> 8 != 0x9B190Fu;
            if (i < 4) { bool had = false; for (ArcTex& t : s_arccol_tex) had |= t.ea == 0xC0000000u + off && !t.put.empty(); tex += had; }
        }
    }
    check(arcs == n, "every arc in 50 loads has the chosen colour", arcs, n);
    check(fx == n, "every particle definition too", fx, n);
    check(tex == 200, "every arc's texture too", tex, 200);

    /* the same address, another definition after a load */
    const uint32_t def = 0x1000000u + (49 * 30 + 5) * 0x400;
    draw(def, 0x30000);
    game_arc(def, 0x00301000);
    draw(def, 0x30000);
    check(grey(def), "an arc loaded again at the same place is coloured again");
    const uint32_t gone = 0x1000000u + (49 * 30 + 6) * 0x400;
    for (int k = 0; k < 8; k++) vm_write32(gone + 0x1F0 + 4 * k, 0x11111111u * (uint32_t)(k + 1));      /* the game has something else there now */
    g_arccol[0].store(0);
    arccol_restore();
    bool own = true, others = true;
    for (int k = 0; k < 8; k++) { own &= vm_read32(def + 0x1F0 + 4 * k) == (kBlue[k] ^ 0x00301000u); others &= vm_read32(gone + 0x1F0 + 4 * k) == 0x11111111u * (uint32_t)(k + 1); }
    check(own, "the game's own colours again: this load's keys, not the ones from before");
    check(others, "memory that is something else now is left alone");
    long back = 0, texb = 0;
    for (uint32_t i = 0; i < 1500; i++) {
        const uint32_t d = 0x1000000u + i * 0x400, f = 0x2000000u + i * 0x400;
        back += (d == def || d == gone || vm_read32(d + 0x1F0) == kBlue[0]) && vm_read32(f + 0x130) == 0x9B190FFFu;
    }
    for (uint32_t load = 0; load < 50; load++) for (uint32_t i = 0; i < 4; i++) {
        const uint8_t* m = vm_base + 0xC0100000u + (load * 30 + i) * 0x1000; bool ok = true;
        for (uint32_t k = 0; k < kTexLen; k++) ok &= m[k] == (uint8_t)(k * 7 + load + i);
        texb += ok;
    }
    check(back == 1500, "everything ever coloured has its own keys back", back, 1500);
    check(texb == 200, "and the textures their own bytes", texb, 200);
    puts(s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
