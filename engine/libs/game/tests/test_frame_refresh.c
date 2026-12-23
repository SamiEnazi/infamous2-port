/* The display's refresh rate (inf2_frame.c): in play the main thread never asks Windows for it, and a new rate or a cap
 * still reaches the frame's target time. The real hook and the real thread; the clock and Windows' answers are the test's.
 *   clang -std=gnu17 -O1 -msse4.1 -I engine/include engine/libs/game/tests/test_frame_refresh.c -o t.exe -lm && t.exe
 * (Windows: elsewhere nothing is asked) */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile LONG s_hz_now = 144, s_asked_main, s_asked_other, s_naps;
static volatile LONG64 s_clock = 1;                /* ms */
static DWORD s_main;
static void WINAPI real_sleep(DWORD ms) { Sleep(ms); }
static BOOL WINAPI t_enum(LPCWSTR d, DWORD m, DEVMODEW* dm)
{
    (void)d; (void)m;
    InterlockedIncrement(GetCurrentThreadId() == s_main ? &s_asked_main : &s_asked_other);
    dm->dmDisplayFrequency = (DWORD)s_hz_now;
    return TRUE;
}
static BOOL WINAPI t_qpc(LARGE_INTEGER* c) { c->QuadPart = s_clock; return TRUE; }
static BOOL WINAPI t_qpf(LARGE_INTEGER* c) { c->QuadPart = 1000; return TRUE; }
static void WINAPI t_sleep(DWORD ms) { const LONG64 to = s_clock + ms; while (s_clock < to) real_sleep(1); InterlockedIncrement(&s_naps); }
#define EnumDisplaySettingsW t_enum
#define QueryPerformanceCounter t_qpc
#define QueryPerformanceFrequency t_qpf
#define Sleep t_sleep
#include "../inf2_frame.c"
#undef Sleep

uint8_t* vm_base;
void (*g_ps3_frame_point)(void);
volatile unsigned long long g_ps3_pace_wait_us;
int pc_bench_active(void) { return 0; }
void pc_bench_clock(void) { }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
void ppu_lean_st64(uint32_t ea, uint64_t v) { v = __builtin_bswap64(v); memcpy(vm_base + ea, &v, 8); }
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; (void)f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }
static void body(ppu_context* c) { (void)c; }

static int s_bad;
static void play(int seconds)                      /* 100 frames a second */
{
    static ppu_context c;
    for (int i = 0; i < seconds * 100; i++) { s_clock += 10; hook_slice(&c, body); if (i % 20 == 0) Sleep(1); }
}
static void want(const char* what, double ms)
{
    const double t = inf2_frame_target_ms();
    const int ok = t > ms - 0.01 && t < ms + 0.01;
    printf("  [%s] %s: target %.2f ms (wanted %.2f)\n", ok ? "ok" : "FAIL", what, t, ms);
    s_bad += !ok;
}

int main(void)
{
    s_main = GetCurrentThreadId();
    vm_base = (uint8_t*)calloc(1, 0x1000000);
    freopen("NUL", "w", stderr);
    _putenv("PS3RECOMP_FPS_CAP=");
    ppu_lean_st32(0x009A14A8u, 0x3DCCCCCDu);
    inf2_frame_install();
    const LONG first = s_asked_main;
    want("at install, 144 Hz", 1000.0 / 144.0);
    play(10); want("play", 1000.0 / 144.0);
    s_hz_now = 60; play(10); want("the display is now at 60 Hz", 1000.0 / 60.0);
    _putenv("PS3RECOMP_FPS_CAP=90"); play(5); want("a cap of 90", 1000.0 / 90.0);
    _putenv("PS3RECOMP_FPS_CAP="); s_hz_now = 240; play(10); want("no cap, 240 Hz", 1000.0 / 240.0);
    s_hz_now = 1; play(10); want("an answer that makes no sense", 1000.0 / 60.0);
    const LONG in_play = s_asked_main - first;
    printf("  [%s] 45 s of play: the main thread asked Windows %ld times, the other thread %ld times\n", in_play ? "FAIL" : "ok", in_play, s_asked_other);
    s_bad += in_play != 0 || first != 1;
    printf("frame refresh: %s\n", s_bad ? "FAILED" : "all right");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), s_bad != 0);
}
