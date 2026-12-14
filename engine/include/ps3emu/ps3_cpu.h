/* ps3_cpu.h -- what this PC's processor can run (cpu-compat, 2026-11-30).
 *
 * The lifted game module is built for x86-64-v3 (AVX2, FMA3, BMI1/2, LZCNT, MOVBE, F16C: clang-cl
 * /arch:AVX2 = -march=haswell), the engine itself for SSE4.1. A processor without what a binary
 * was built for stops on the first such instruction with an illegal-instruction crash and no
 * word. So the engine asks cpuid (and xgetbv: the OS must save the YMM registers) once, at start:
 *   - level 3 (x86-64-v3): the default module, Infamous2Game.dll / libInfamous2Game.so;
 *   - level 2 (x86-64-v2: SSE4.2, POPCNT, CX16; no AVX): the fallback module built for it,
 *     Infamous2Game_v2.dll / libInfamous2Game_v2.so (tools/build_module.py --isa v2), and the
 *     engine's own AVX2 code (the native cull jobs, libs/spurs/native_jobs) stays off;
 *   - level 1: below that; the engine itself may not run: a message and an exit, before main.
 * PS3_CPU_LEVEL=2 pretends a v2 processor (tests of the fallback on an AVX2 PC). On a host that
 * is not x86-64 the level is 3 (nothing to check). */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ps3_cpu_info {
    int  level;              /* 1, 2 or 3 (see above), after PS3_CPU_LEVEL */
    int  real_level;         /* what cpuid said */
    char vendor[13];         /* "GenuineIntel", "AuthenticAMD", ... */
    char brand[49];          /* "Intel(R) Core(TM) i7-...", trimmed */
    char missing_v3[128];    /* "AVX2 FMA3 BMI2" ... ("" = none) */
    char missing_v2[128];    /* "SSE4.2 POPCNT" ... ("" = none) */
    int  avx;                /* (native/spu3) AVX usable (cpuid + the OS saves YMM), whatever the level: a level-2 CPU
                                with AVX (Sandy / Ivy Bridge) takes the engine's AVX twins of some native jobs */
} ps3_cpu_info;

const ps3_cpu_info* ps3_cpu_get(void);   /* filled on first call (thread-safe enough: idempotent) */
static inline int ps3_cpu_has_v3(void) { return ps3_cpu_get()->level >= 3; }
/* The engine's start check: below level 2, a message box (Windows) or stderr line and exit(4).
 * Runs as an early initialiser before main; ps3_module_attach calls it again (no-op). */
void ps3_cpu_require_engine(void);
/* "PS3_CPU_QUERY=1": the exe prints "x86-64-v<level>" and exits at once (tools/build_module.py
 * --isa auto asks the engine which module this PC needs). Handled by the early initialiser. */

#ifdef __cplusplus
}
#endif
