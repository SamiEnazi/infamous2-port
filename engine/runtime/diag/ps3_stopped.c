/* ps3_stopped.c -- [debug] the game stands still: no frame was finished for 3 seconds. Then, once a run, where every thread
 * is goes into <report folder>/stopped.txt (the run before's is kept as stopped-before.txt), so that a player's report of
 * "it froze" says where.
 *
 * The thread sleeps a second at a time and compares one number (pc_stats_frames); nothing else runs until a stop. The places
 * come from PS3_STALL_MS's snapshots (ps3_limits.c): the game's functions by their address, the wait or call each thread is in,
 * the draw thread's stack. A thread is stopped only for a register read and an 8 KB copy. Several looks a fifth of a second
 * apart, with the main thread's processor time between them: a loop shows as one, a wait as a wait.
 * It counts its own wake-ups, not the clock: a PC that slept is no stop. PS3_STOPPED=0 = off, PS3_STOPPED=<seconds> (1-60).
 * A long drag of the window's title bar may stop the frames too: the last line then says that they went on. */
#include "ps3emu/pc_debug.h"
#include "ps3emu/pc_stats.h"
#include "ps3emu/ps3_stopped.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
static void nap(unsigned ms) { Sleep(ms); }
#else
#  include <pthread.h>
#  include <unistd.h>
static void nap(unsigned ms) { usleep(ms * 1000u); }
#endif

int ps3_stall_text(char* buf, int size);                /* ps3_limits.c: every thread, a few lines */
int ppu_stall_main_where(char* buf, int size, int depth);       /* ppu_loader.cpp: the main thread alone */
double ppu_stall_main_cpu_ms(void);                     /* its processor time so far, -1 = not known */

static char s_dir[1024];
static volatile int s_dir_set, s_seen, s_hold;

void ps3_stopped_dir(const char* dir)
{
    if (s_dir_set || !dir || !*dir || strlen(dir) >= sizeof s_dir - 32) return;
    strcpy(s_dir, dir);
    __atomic_store_n(&s_dir_set, 1, __ATOMIC_RELEASE);
}
void ps3_stopped_hold(int on) { __atomic_store_n(&s_hold, on, __ATOMIC_RELEASE); }
int ps3_stopped_seen(void) { return __atomic_load_n(&s_seen, __ATOMIC_ACQUIRE); }

static char s_text[64 * 1024];
static size_t s_n;
#define PUT(...) do { const int k_ = snprintf(s_text + s_n, sizeof s_text - s_n, __VA_ARGS__); \
                      if (k_ > 0) s_n = s_n + (size_t)k_ < sizeof s_text ? s_n + (size_t)k_ : sizeof s_text - 1; } while (0)

/* the text goes out as a whole: nothing is written while a thread is looked at */
static int save(void)
{
    char a[1100], b[1100];
    if (!__atomic_load_n(&s_dir_set, __ATOMIC_ACQUIRE)) return 0;
    snprintf(a, sizeof a, "%s/stopped.txt", s_dir);
    snprintf(b, sizeof b, "%s/stopped-before.txt", s_dir);
    static int renamed;
    if (!renamed) { renamed = 1; remove(b); rename(a, b); }
    ps3_stopped_mkdir(s_dir);
    FILE* f = fopen(a, "wb");
    if (!f) return 0;
    const int ok = fwrite(s_text, 1, s_n, f) == s_n;
    fclose(f);
    return ok;
}

static void look(unsigned secs, unsigned long long frames)
{
    static char line[8192];
    char when[32] = "";
    const time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    if (localtime_s(&tm, &now) == 0) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
#else
    if (localtime_r(&now, &tm)) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
#endif
    s_n = 0;
    PUT("inFAMOUS 2 PC port: the game stood still\n%s, no frame was finished for %u seconds, after %llu frames\n\nThe main thread, looked at 6 times in a second:\n",
        when, secs, frames);
    const double c0 = ppu_stall_main_cpu_ms();
    for (int i = 0; i < 6; i++) {
        if (i) nap(200);
        line[0] = 0;
        ppu_stall_main_where(line, (int)sizeof line, 12);
        PUT(" %s\n", line[0] ? line : " (not known on this system)");
    }
    const double c1 = ppu_stall_main_cpu_ms();
    if (c0 >= 0.0 && c1 >= c0) PUT("It used the processor for %.0f ms of that second: %s.\n", c1 - c0, c1 - c0 > 500.0 ? "it is going round in a loop" : c1 - c0 < 50.0 ? "it is waiting" : "it works and waits");
    line[0] = 0;
    ps3_stall_text(line, (int)sizeof line);
    PUT("\nEvery thread:\n%s\n\n", line);
    pc_dbg_text t = { s_text, sizeof s_text, s_n };
    pc_dbg_report_switches(&t);
    pc_dbg_report_stats(&t);
    s_n = t.n;
}

#ifdef _WIN32
static DWORD WINAPI stopped_thread(LPVOID p)
#else
static void* stopped_thread(void* p)
#endif
{
    const unsigned limit = (unsigned)(size_t)p;
    unsigned long long last = 0;
    unsigned still = 0;
    int done = 0;
    while (done < 2) {
        nap(1000);
        const unsigned long long f = pc_stats_frames();
        if (!f || f != last || __atomic_load_n(&s_hold, __ATOMIC_ACQUIRE)) {
            if (done == 1) {
                PUT("\nThe frames went on again after about %u seconds.\n", still);
                save();
                fprintf(stderr, "[stopped] the frames went on again after about %u s\n", still);
                done = 2;
            }
            last = f; still = 0;
            continue;
        }
        if (++still < limit || done) continue;
        look(still, f);
        still++;                                        /* the looks took a second */
        done = 1;
        const int ok = save();
        __atomic_store_n(&s_seen, 1, __ATOMIC_RELEASE);
        fprintf(stderr, "[stopped] no frame for %u s%s\n%s", limit, ok ? ": stopped.txt is in the report folder" : "", s_text);     /* after the file: the log may be what is stuck */
        fflush(stderr);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

void ps3_stopped_start(void)
{
    static int once;
    if (once) return;
    once = 1;
    const char* e = getenv("PS3_STOPPED");
    long s = e && *e ? atol(e) : 3;
    if (s <= 0) return;
    if (s > 60) s = 60;
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 256u * 1024u, stopped_thread, (LPVOID)(size_t)s, 0, NULL);
    if (h) CloseHandle(h);
#else
    pthread_t t;
    if (pthread_create(&t, NULL, stopped_thread, (void*)(size_t)s) == 0) pthread_detach(t);
#endif
}
