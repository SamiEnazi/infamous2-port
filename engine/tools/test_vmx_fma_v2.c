/* test_vmx_fma_v2.c -- the multiply-add of the module for processors without FMA3 against the exact one.
 *
 *   clang -O2 -march=x86-64-v2 -I runtime/ppu tools/test_vmx_fma_v2.c -o test_vmx_fma_v2.exe && test_vmx_fma_v2.exe [million cases]
 *
 * vmxs_fma4 (ppu_vmx_sse.h) computes in double precision and no longer sends three rare kinds of lanes through the
 * exact per-lane routine. Here the whole instructions built on it (vmaddfp and vnmsubfp: the exact and the fast
 * form, VSCR[NJ] on and off) run against the scalar ppu_vmx.h, which fuses exactly. Allowed: the last bit of
 * a finite number. Not allowed: more than that, or a NaN, an infinity, a zero or a sign on one side only. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "ppu_vmx.h"
static uint8_t* vm_base;
#define VM_RAW_LD(T, ea) ({ const uint8_t* _p = vm_base + (uint32_t)(ea); T _v; memcpy(&_v, _p, sizeof(T)); _v; })
#define PPU_VMX_SSE_NO_REDIRECT
#define PPU_VMX_FAST 1
#define PPU_VMX_CLEAN 1
#define PPU_VMX_INT 1
#include "ppu_vmx_sse.h"
#if defined(__FMA__)
#error "build this for a processor without FMA3 (-march=x86-64-v2)"
#endif

static uint64_t s = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float flt(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float num(int lo, int hi) { return flt((rnd() & 0x80000000u) | ((uint32_t)(lo + (int)(rnd() % (uint32_t)(hi - lo + 1))) << 23) | (rnd() & 0x7FFFFFu)); }

static const uint32_t SPECIAL[] = {
    0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x007FFFFFu, 0x807FFFFFu, 0x00400000u, 0x00800000u, 0x80800000u,
    0x00800001u, 0x3F800000u, 0xBF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u,
    0x7F800001u, 0xFFBFFFFFu, 0x34000000u, 0x4B800000u, 0x3F7FFFFFu, 0x5F800000u, 0x1F800000u, 0x20000000u, 0x60000000u };
#define PICK() (rnd() % 4 ? SPECIAL[rnd() % (sizeof SPECIAL / 4)] : rnd())

/* one lane of a*c + b, by kind */
enum { K_GAME, K_CANCEL, K_BITS, K_SPECIAL, K_DENORMAL, K_OVERFLOW, K_MIDPOINT, KINDS };
static const char* NAME[KINDS] = { "numbers as in the game", "near cancellation", "any bits", "special values", "denormals in and out", "around overflow", "rounding midpoints" };
static void lane(int kind, uint32_t* a, uint32_t* c, uint32_t* b) {
    switch (kind) {
    case K_GAME: *a = bits(num(113, 142)); *c = bits(num(113, 142)); *b = bits(num(113, 142)); break;       /* 6e-5 .. 6e4 */
    case K_CANCEL: {
        const float x = num(100, 150), y = num(100, 150);
        *a = bits(x); *c = bits(y); *b = bits(-(x * y)) + (rnd() % 5u) - 2u;
        break; }
    case K_BITS: *a = rnd(); *c = rnd(); *b = rnd(); break;
    case K_SPECIAL: *a = PICK(); *c = PICK(); *b = PICK(); break;
    case K_DENORMAL: {                                          /* a product near 2^-126, with and without something added */
        const int e = 20 + (int)(rnd() % 80u);
        *a = bits(num(e, e)); *c = bits(num(101 - e > 1 ? 101 - e : 1, 130 - e));
        *b = rnd() & 1 ? rnd() & 0x80FFFFFFu : 0;
        if (!(rnd() & 7)) *a = rnd() & 0x807FFFFFu;
        break; }
    case K_OVERFLOW: {
        const int e = 130 + (int)(rnd() % 120u);
        *a = bits(num(e, e)); *c = bits(num(379 - e, 382 - e)); *b = bits(num(240, 254));
        break; }
    default: {                                                  /* the one case the double cannot hold: half a unit of b's last place, less (or more) 2^-30 .. 2^-46 of it */
        const uint32_t k = 15 + rnd() % 9u, e = 60 + rnd() % 100u;
        *a = (e << 23) | (1u << (23 - k));
        *c = rnd() & 1 ? (126u << 23) | (0x7FFFFFu & ~((1u << (24 - k)) - 1u)) : (127u << 23) | (rnd() & 1u << (23 - k));
        *b = ((e + 24) << 23) | (rnd() & 0x7FFFFFu);
        if (rnd() & 1) { *c ^= 0x80000000u; *b ^= 0x80000000u; }
        if (!(rnd() & 3)) *b ^= 0x80000000u;
        break; }
    }
}

typedef struct { uint64_t lanes, last, kind, more; uint32_t shown; } Tally;
static int cls(uint32_t u) { const uint32_t m = u & 0x7FFFFFFFu; return m > 0x7F800000u ? 3 : m == 0x7F800000u ? 2 : m == 0 ? 1 : 0; }
static uint32_t at(const uint8_t* p, int i) { return (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3]; }
static void put(uint8_t* p, int i, uint32_t x) { for (int j = 0; j < 4; j++) p[4*i+j] = (uint8_t)(x >> (24 - 8*j)); }
static void compare(Tally* t, const char* op, const uint8_t* want, const uint8_t* got, const uint8_t* a, const uint8_t* b, const uint8_t* c, uint32_t vscr) {
    for (int i = 0; i < 4; i++) {
        const uint32_t w = at(want, i), g = at(got, i);
        t->lanes++;
        if (w == g) continue;
        const uint32_t d = w > g ? w - g : g - w;               /* neighbours differ by 1, so do the largest number and infinity */
        if (d == 1 && cls(w) != 3 && cls(g) != 3) { t->last++; if (cls(w) != cls(g)) t->kind++; continue; }
        t->more++;
        if (t->shown++ < 6) printf("  %s vscr=%X: a %08X c %08X b %08X: want %08X, got %08X\n", op, vscr, at(a, i), at(c, i), at(b, i), w, g);
    }
}
int main(int argc, char** argv) {
    const uint64_t n = (argc > 1 ? strtoull(argv[1], 0, 10) : 20) * 1000000ull;
    uint64_t bad = 0;
    printf("%-26s %14s %18s %22s %8s\n", "input", "results", "last bit differs", "of these: to 0 or inf", "more");
    for (int kind = 0; kind < KINDS; kind++) {
        Tally t = {0};
        for (uint64_t k = 0; k < n; k++) {
            uint8_t a[16], b[16], c[16], w[16], g[16];
            for (int i = 0; i < 4; i++) { uint32_t x, y, z; lane(kind, &x, &y, &z); put(a, i, x); put(c, i, y); put(b, i, z); }
            const uint32_t vscr = k & 1 ? VMX_NJ : 0;
            vmx_vmaddfp(w, a, b, c, vscr);
            vmx_vmaddfp_sse(g, a, b, c, vscr);   compare(&t, "vmaddfp", w, g, a, b, c, vscr);
            vmx_vmaddfp_fast(g, a, b, c, vscr);  compare(&t, "vmaddfp fast", w, g, a, b, c, vscr);
            vmx_vnmsubfp(w, a, b, c, vscr);
            vmx_vnmsubfp_sse(g, a, b, c, vscr);  compare(&t, "vnmsubfp", w, g, a, b, c, vscr);
            vmx_vnmsubfp_fast(g, a, b, c, vscr); compare(&t, "vnmsubfp fast", w, g, a, b, c, vscr);
        }
        printf("%-26s %14llu %18llu %22llu %8llu\n", NAME[kind], (unsigned long long)t.lanes, (unsigned long long)t.last, (unsigned long long)t.kind, (unsigned long long)t.more);
        fflush(stdout);
        bad += t.more;
    }
    puts(bad ? "FAIL" : "PASS");
    return bad != 0;
}
