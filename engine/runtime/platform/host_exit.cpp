/*
 * The one place that ends the process (ps3emu/ps3_host_exit.h says why).
 *
 * What the C runtime would still do after the last atexit handler, and where it
 * went:
 *  - flush and close every FILE: flushed here (fflush(NULL)), closed by the OS;
 *  - the static destructors of objects made before main(): memory and locks
 *    that other threads are still using; none of them writes anything;
 *  - the clang profile runtime's writers (the engine's, registered before main(),
 *    and the game module's, at its unload): called here in a training build;
 *  - DLL_PROCESS_DETACH (SDL, the Vulkan loader and driver, the upscalers): the
 *    OS takes back what they hold, as for any process that ends.
 */
#include "ps3emu/ps3_host_exit.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

extern "C" {
void ps3_stderr_relay_flush(unsigned ms);   /* runtime/platform/stderr_relay.c */
int  ps3_savedata_busy(void);               /* libs/system/cellSaveData.c */
int  ps3_host_exit_status(int code);        /* libs/system/cellSysutil.c */
int  ps3_module_profile_dump(void);         /* runtime/module/ps3_module_host.c: -1 = the module counts nothing */
int  ps3_stall_text(char* buf, int size);   /* runtime/diag/ps3_limits.c: where every thread is */
#ifdef PORT_PGO_GEN
int  __llvm_profile_write_file(void);
#endif
}

static std::atomic<int> s_ending{0};        /* 1: ps3_host_end has been called */
static std::atomic<int> s_code{0};
static thread_local bool t_ender;           /* this thread is the one ending the process */

static void sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

[[noreturn]] static void end_now(int code)
{
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    for (;;) Sleep(1000);
#else
    _exit(code);
#endif
}

static void last_handler(void)
{
    if (!s_ending.load()) return;           /* a plain exit() or a return from main: its status is not known here */
#ifdef PORT_PGO_GEN
    __llvm_profile_write_file();
#endif
    if (getenv("PS3_PGO_DUMP_AT")) ps3_module_profile_dump();   /* the game module's own writer runs at its unload: never now */
    fflush(NULL);
    ps3_stderr_relay_flush(1000);
    int waited = 0;
    while (ps3_savedata_busy() && waited < 10000) { sleep_ms(10); waited += 10; }
    if (waited) {
        fprintf(stderr, "[exit] waited %d ms for a save being written%s\n", waited,
                ps3_savedata_busy() ? " -- gave up" : "");
        ps3_stderr_relay_flush(200);
    }
    end_now(s_code.load());
}

extern "C" void ps3_host_exit_arm(void)
{
    static std::atomic<int> armed{0};
    if (!armed.exchange(1)) atexit(last_handler);
}

static unsigned s_limit_ms;
#ifdef _WIN32
static DWORD WINAPI limit_main(LPVOID)
#else
static void* limit_main(void*)
#endif
{
    sleep_ms(s_limit_ms);
    end_now(s_code.load());
}

static void limit_start(void)
{
    const char* e = getenv("PS3_EXIT_LIMIT_MS");
    const int v = (e && *e) ? atoi(e) : 30000;
    if (v <= 0) return;
    s_limit_ms = (unsigned)v;
#ifdef _WIN32
    if (HANDLE h = CreateThread(NULL, 0, limit_main, NULL, 0, NULL)) CloseHandle(h);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, limit_main, NULL) == 0) pthread_detach(th);
#endif
}

/* The limit of a close the player asked for, from that moment on (ps3_host_quit): the limit above only starts once
 * something calls ps3_host_end. Two sleeping threads and nothing that takes a lock on the way to the end. */
static unsigned s_quit_ms;
#ifdef _WIN32
static DWORD WINAPI quit_report_main(LPVOID)
#else
static void* quit_report_main(void*)
#endif
{
    sleep_ms(s_quit_ms / 3 * 2);            /* past the 3 s for the game and the 10 s for a save */
    static char where[16 * 1024];
    where[0] = 0;
    ps3_stall_text(where, (int)sizeof where);
    fprintf(stderr, "[exit] still closing after %u s; where every thread is:\n%s\n", s_quit_ms / 3 * 2 / 1000, where);
    fflush(stderr);
    ps3_stderr_relay_flush(1000);
    return 0;
}
#ifdef _WIN32
static DWORD WINAPI quit_limit_main(LPVOID)
#else
static void* quit_limit_main(void*)
#endif
{
    sleep_ms(s_quit_ms);
    for (int w = 0; ps3_savedata_busy() && w < 10000; w += 50) sleep_ms(50);
    end_now(s_code.load());
}

extern "C" void ps3_host_quit_limit(void)
{
    static std::atomic<int> once{0};
    if (once.exchange(1)) return;
    const char* e = getenv("PS3_QUIT_LIMIT_MS");
    int v = (e && *e) ? atoi(e) : 20000;
    const char* l = getenv("PS3_EXIT_LIMIT_MS");
    if (v <= 0 || (l && *l && atoi(l) <= 0) || getenv("PS3_PGO_DUMP_AT")) return;     /* a training run writes its profile for longer */
#ifdef PORT_PGO_GEN
    return;
#endif
    if (v < 1000) v = 1000;
    if (v > 600000) v = 600000;
    s_quit_ms = (unsigned)v;
#ifdef _WIN32
    if (HANDLE h = CreateThread(NULL, 0, quit_limit_main, NULL, 0, NULL)) CloseHandle(h);
    if (HANDLE h = CreateThread(NULL, 0, quit_report_main, NULL, 0, NULL)) CloseHandle(h);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, quit_limit_main, NULL) == 0) pthread_detach(th);
    if (pthread_create(&th, NULL, quit_report_main, NULL) == 0) pthread_detach(th);
#endif
}

extern "C" void ps3_host_end(int code)
{
    if (t_ender) end_now(s_code.load());    /* asked again by a handler this call is running */
    if (s_ending.exchange(1))
        for (;;) sleep_ms(1000);            /* another thread is ending it */
    t_ender = true;
    s_code.store(code);
    limit_start();
    code = ps3_host_exit_status(code);      /* a restart without a launcher starts the new game here */
    s_code.store(code);
    exit(code);
}
