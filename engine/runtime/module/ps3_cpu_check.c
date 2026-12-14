/* ps3_cpu_check.c -- the processor check (ps3emu/ps3_cpu.h; cpu-compat, 2026-11-30).
 *
 * Plain integer C on purpose: this runs before main on any x86-64 processor, including those
 * that cannot run the rest of the engine. No SSE4/AVX intrinsics here. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_cpu.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#  define PS3_CPU_X86 1
static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(sub));
    r[0] = a; r[1] = b; r[2] = c; r[3] = d;
}
/* xgetbv(0) spelt as bytes: _xgetbv needs the xsave target feature, which this file must not
 * assume. Only called when cpuid says OSXSAVE. */
static uint64_t xgetbv0(void)
{
    uint32_t lo, hi;
    __asm__ volatile(".byte 0x0f, 0x01, 0xd0" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}
#endif

static ps3_cpu_info s_cpu;
static volatile int s_done;

static void add(char* list, size_t n, const char* what)
{
    size_t l = strlen(list);
    snprintf(list + l, n - l, "%s%s", l ? " " : "", what);
}

static void detect(ps3_cpu_info* c)
{
    memset(c, 0, sizeof *c);
#if PS3_CPU_X86
    uint32_t r[4], max, maxx;
    cpuid(0, 0, r);
    max = r[0];
    memcpy(c->vendor, &r[1], 4); memcpy(c->vendor + 4, &r[3], 4); memcpy(c->vendor + 8, &r[2], 4);
    cpuid(0x80000000u, 0, r);
    maxx = r[0];
    if (maxx >= 0x80000004u) {
        char b[49] = { 0 };
        for (uint32_t i = 0; i < 3; i++) { cpuid(0x80000002u + i, 0, r); memcpy(b + 16 * i, r, 16); }
        const char* s = b;
        while (*s == ' ') s++;
        snprintf(c->brand, sizeof c->brand, "%s", s);
        for (size_t l = strlen(c->brand); l && c->brand[l - 1] == ' '; ) c->brand[--l] = 0;
    }
    if (!c->brand[0]) snprintf(c->brand, sizeof c->brand, "%s processor", c->vendor[0] ? c->vendor : "unknown");
    uint32_t ecx1 = 0, ebx7 = 0, ecxx = 0;
    if (max >= 1) { cpuid(1, 0, r); ecx1 = r[2]; }
    if (max >= 7) { cpuid(7, 0, r); ebx7 = r[1]; }
    if (maxx >= 0x80000001u) { cpuid(0x80000001u, 0, r); ecxx = r[2]; }
#define BIT(v, n) (((v) >> (n)) & 1u)
    /* x86-64-v2 */
    if (!BIT(ecx1, 0))  add(c->missing_v2, sizeof c->missing_v2, "SSE3");
    if (!BIT(ecx1, 9))  add(c->missing_v2, sizeof c->missing_v2, "SSSE3");
    if (!BIT(ecx1, 19)) add(c->missing_v2, sizeof c->missing_v2, "SSE4.1");
    if (!BIT(ecx1, 20)) add(c->missing_v2, sizeof c->missing_v2, "SSE4.2");
    if (!BIT(ecx1, 23)) add(c->missing_v2, sizeof c->missing_v2, "POPCNT");
    if (!BIT(ecx1, 13)) add(c->missing_v2, sizeof c->missing_v2, "CMPXCHG16B");
    if (!BIT(ecxx, 0))  add(c->missing_v2, sizeof c->missing_v2, "LAHF");
    /* x86-64-v3 (and what -march=haswell may emit on its own) */
    const int osymm = BIT(ecx1, 27) && (xgetbv0() & 6u) == 6u;   /* OSXSAVE, XCR0: SSE + AVX state */
    if (!BIT(ecx1, 28)) add(c->missing_v3, sizeof c->missing_v3, "AVX");
    if (!BIT(ebx7, 5))  add(c->missing_v3, sizeof c->missing_v3, "AVX2");
    if (!BIT(ecx1, 12)) add(c->missing_v3, sizeof c->missing_v3, "FMA3");
    if (!BIT(ebx7, 3))  add(c->missing_v3, sizeof c->missing_v3, "BMI1");
    if (!BIT(ebx7, 8))  add(c->missing_v3, sizeof c->missing_v3, "BMI2");
    if (!BIT(ecxx, 5))  add(c->missing_v3, sizeof c->missing_v3, "LZCNT");
    if (!BIT(ecx1, 22)) add(c->missing_v3, sizeof c->missing_v3, "MOVBE");
    if (!BIT(ecx1, 29)) add(c->missing_v3, sizeof c->missing_v3, "F16C");
    if (BIT(ecx1, 28) && !osymm)
        add(c->missing_v3, sizeof c->missing_v3, "AVX-enabled-by-the-OS");
    c->avx = BIT(ecx1, 28) && osymm;
#undef BIT
    c->real_level = c->missing_v2[0] ? 1 : c->missing_v3[0] ? 2 : 3;
#else
    snprintf(c->vendor, sizeof c->vendor, "%s", "non-x86");
    snprintf(c->brand, sizeof c->brand, "%s", "non-x86-64 host");
    c->real_level = 3;
#endif
    c->level = c->real_level;
    const char* e = getenv("PS3_CPU_LEVEL");      /* test: pretend a lower level, never a higher one */
    if (e && (e[0] == '1' || e[0] == '2') && !e[1] && e[0] - '0' < c->level) c->level = e[0] - '0';
}

const ps3_cpu_info* ps3_cpu_get(void)
{
    if (!s_done) { detect(&s_cpu); s_done = 1; }
    return &s_cpu;
}

static void say(const char* msg)
{
    fprintf(stderr, "%s\n", msg);
    fflush(stderr);
#if defined(_WIN32)
    const char* quiet = getenv("PS3_NO_MSGBOX");
    if (!(quiet && *quiet == '1')) MessageBoxA(NULL, msg, "inFAMOUS 2 port", MB_OK | MB_ICONERROR);
#endif
}

void ps3_cpu_require_engine(void)
{
    static int checked;
    if (checked) return;
    checked = 1;
    const ps3_cpu_info* c = ps3_cpu_get();
    fprintf(stderr, "[cpu] %s (%s): x86-64-v%d%s%s%s%s\n", c->brand, c->vendor, c->real_level,
            c->level != c->real_level ? ", run as v" : "", c->level != c->real_level ? (c->level == 2 ? "2 (PS3_CPU_LEVEL)" : "1 (PS3_CPU_LEVEL)") : "",
            c->missing_v3[0] ? "; missing for v3: " : "", c->missing_v3);
    if (c->level >= 2) return;
    char msg[1024];
    snprintf(msg, sizeof msg,
             "The inFAMOUS 2 port cannot run on this processor.\n\n"
             "Processor: %s\nMissing: %s\n\n"
             "It needs a 64-bit processor with SSE4.2 and POPCNT (x86-64-v2): Intel Core from 2009 "
             "(Nehalem) on, AMD from 2011 (Bulldozer, Jaguar) on. AVX2 is not required, but it is "
             "much faster.",
             c->brand, c->missing_v2[0] ? c->missing_v2 : "(see the log)");
    say(msg);
#if defined(_WIN32)
    ExitProcess(4);
#else
    _exit(4);
#endif
}

/* ---- before main ------------------------------------------------------------------------- */
static void early_init(void)
{
    const char* q = getenv("PS3_CPU_QUERY");
    if (q && *q == '1') {
        const ps3_cpu_info* c = ps3_cpu_get();
        printf("x86-64-v%d\n%s\n%s\n", c->level, c->brand, c->missing_v3);
        fflush(stdout);
#if defined(_WIN32)
        ExitProcess(0);
#else
        _exit(0);
#endif
    }
    ps3_cpu_require_engine();
}

#if defined(_MSC_VER)
/* .CRT$XCB: the C++ initialisers are .CRT$XCU, so this runs before every engine constructor.
 * ps3_module_attach references ps3_cpu_get, which keeps this object (and the entry) in the exe. */
typedef void (__cdecl* ps3_pvfv)(void);
#pragma section(".CRT$XCB", long, read)
__declspec(allocate(".CRT$XCB")) __attribute__((used)) static const ps3_pvfv s_early_init = early_init;
#else
__attribute__((constructor(101))) static void early_init_ctor(void) { early_init(); }
#endif
