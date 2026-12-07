/*
 * stderr relay (fix/open-stall, 2026-12-07): the game's stderr never makes a game
 * thread wait for whoever reads it.
 *
 * play.ps1 and the test runner (native_run.ps1) give the game a pipe as stderr and
 * copy it to a log file on disk. A Windows pipe holds about 4 KB. When that reader
 * stops for a while -- the disk is busy, an antivirus scans the log, the PC is
 * loaded -- the pipe fills, and the next fprintf(stderr) blocks inside WriteFile
 * until the reader reads again. Most of the engine's reports are printed by the
 * thread that does the work: every 600 frames the present prints ~8 KB of
 * [pcr-native] / [spoonfix] / [gpuskin] lines. The suite's open route (refresh 10,
 * r064r10) stood still for 12.6 s that way: the reader's live log got nothing from
 * +9 s to +23 s, rsx_backend_present sat in a write for 12.6 s, and the main thread
 * polled the flip in a million 3 us sleeps (freezes.json us=1022128/12247).
 * fix/stutter-171's open run: the same at frame 31800, 615 ms.
 *
 * Here stderr becomes a pipe of our own (1 MB) read at once by a thread of ours into
 * memory (up to 64 MB); a second thread writes that to the real stderr at the
 * reader's pace. A slow reader now delays the log, not the game. 64 MB behind (hours
 * of log), our reader stops reading and the writers wait, as before: nothing is ever
 * dropped. At exit (and before ExitProcess / a restart, ps3_stderr_relay_flush) the
 * game waits up to 1 s for the bytes still held to be written.
 *
 * PS3_STDERR_RELAY=0: off (stderr as before). A console stderr is left alone.
 * PS3_STDERR_RELAY_TEST_STALL=<s>:<ms> (test aid): <s> seconds after the start the
 * relay's writer stops for <ms> ms, as a stuck reader of the log would.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>

void ps3_stderr_relay_start(void);
void ps3_stderr_relay_flush(unsigned ms);
void* ps3_stderr_relay_original(void);
static void rl_atexit(void);

#define RL_PIPE_BYTES (1u << 20)
#define RL_HOLD_MAX   (64u << 20)

static struct {
    volatile LONG on;                /* 1: stderr goes through the relay */
    HANDLE orig;                     /* the stderr handle the game was started with */
    int orig_fd;                     /* a C runtime fd on it (keeps the handle open) */
    int mode;                        /* fd 2's text/binary mode */
    HANDLE rd;                       /* our pipe's read end */
    HANDLE th_r, th_w;
    SRWLOCK lock;
    CONDITION_VARIABLE cv_data, cv_room;
    char* buf; size_t n, cap;        /* read, not written yet (under the lock) */
    int eof;                         /* the reader saw every write end close */
    volatile LONG writing;           /* the writer has bytes out of the buffer */
    volatile LONG said_end;          /* the totals line was queued (ps3_stderr_relay_flush) */
    volatile LONG in_read;           /* the reader is inside ReadFile (blocked there = the pipe is empty) */
    volatile LONG reads;             /* ReadFiles that returned bytes */
    int dead;                        /* the real stderr refused a write: what follows is dropped */
    size_t held_max;                 /* most bytes ever held */
    unsigned long long write_ns_max; /* longest WriteFile on the real stderr (what a game thread would have waited) */
    unsigned long long slow_writes;  /* WriteFiles over 50 ms */
    unsigned long long t0_ms;        /* start (GetTickCount64) */
    unsigned long long stall_at_ms, stall_ms;   /* PS3_STDERR_RELAY_TEST_STALL */
} s_rl;

static unsigned long long rl_now_ns(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (unsigned long long)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}

/* Append bytes to the held buffer; the caller holds the lock. 0: no memory. */
static int rl_put_locked(const char* s, size_t k)
{
    if (s_rl.n + k > s_rl.cap) {
        size_t c = s_rl.cap ? s_rl.cap : (size_t)65536u;
        while (c < s_rl.n + k) c *= 2u;
        char* b = (char*)realloc(s_rl.buf, c);
        if (!b) return 0;
        s_rl.buf = b; s_rl.cap = c;
    }
    memcpy(s_rl.buf + s_rl.n, s, k);
    s_rl.n += k;
    if (s_rl.n > s_rl.held_max) s_rl.held_max = s_rl.n;
    return 1;
}

static DWORD WINAPI rl_reader(LPVOID unused)
{
    (void)unused;
    static char tmp[65536];
    for (;;) {
        DWORD got = 0;
        InterlockedExchange(&s_rl.in_read, 1);
        const BOOL ok = ReadFile(s_rl.rd, tmp, sizeof tmp, &got, NULL);
        InterlockedExchange(&s_rl.in_read, 0);
        if (!ok) break;                                     /* every write end closed */
        if (!got) continue;
        InterlockedIncrement(&s_rl.reads);
        AcquireSRWLockExclusive(&s_rl.lock);
        /* 64 MB behind: stop reading, so the writers wait (nothing is dropped) */
        while (s_rl.n && s_rl.n + got > RL_HOLD_MAX)
            SleepConditionVariableSRW(&s_rl.cv_room, &s_rl.lock, INFINITE, 0);
        while (!rl_put_locked(tmp, got))   /* no memory: wait for the writer to free some */
            SleepConditionVariableSRW(&s_rl.cv_room, &s_rl.lock, 100, 0);
        WakeConditionVariable(&s_rl.cv_data);
        ReleaseSRWLockExclusive(&s_rl.lock);
    }
    AcquireSRWLockExclusive(&s_rl.lock);
    s_rl.eof = 1;
    WakeConditionVariable(&s_rl.cv_data);
    ReleaseSRWLockExclusive(&s_rl.lock);
    return 0;
}

static DWORD WINAPI rl_writer(LPVOID unused)
{
    (void)unused;
    char* mine = NULL; size_t mcap = 0;
    for (;;) {
        AcquireSRWLockExclusive(&s_rl.lock);
        while (!s_rl.n && !s_rl.eof)
            SleepConditionVariableSRW(&s_rl.cv_data, &s_rl.lock, INFINITE, 0);
        if (!s_rl.n && s_rl.eof) { ReleaseSRWLockExclusive(&s_rl.lock); break; }
        /* take the bytes, leave the other buffer */
        char* b = s_rl.buf; const size_t len = s_rl.n, cap = s_rl.cap;
        s_rl.buf = mine; s_rl.cap = mcap; s_rl.n = 0;
        mine = b; mcap = cap;
        InterlockedExchange(&s_rl.writing, 1);
        WakeConditionVariable(&s_rl.cv_room);
        ReleaseSRWLockExclusive(&s_rl.lock);

        if (s_rl.stall_ms && GetTickCount64() - s_rl.t0_ms >= s_rl.stall_at_ms) {
            const unsigned long long ms = s_rl.stall_ms;
            s_rl.stall_ms = 0;
            Sleep((DWORD)ms);                  /* (test) a reader of the log that stopped */
        }
        const unsigned long long t0 = rl_now_ns();
        size_t off = 0;
        while (off < len && !s_rl.dead) {
            DWORD w = 0;
            const DWORD part = (DWORD)((len - off) > (1u << 30) ? (1u << 30) : (len - off));
            if (!WriteFile(s_rl.orig, mine + off, part, &w, NULL)) { s_rl.dead = 1; break; }
            off += w;
        }
        const unsigned long long d = rl_now_ns() - t0;
        if (d > s_rl.write_ns_max) s_rl.write_ns_max = d;
        if (d > 50000000ull) {
            s_rl.slow_writes++;
            /* said through the relay itself (into the buffer, not fprintf: never wait on our own pipe) */
            char line[200];
            const int k = snprintf(line, sizeof line,
                "[stderr] the log's reader took %.0f ms to take %llu KB (the game did not wait: relay, PS3_STDERR_RELAY)\n",
                (double)d / 1e6, (unsigned long long)(len / 1024u));
            AcquireSRWLockExclusive(&s_rl.lock);
            if (k > 0) rl_put_locked(line, (size_t)k);
            ReleaseSRWLockExclusive(&s_rl.lock);
        }
        InterlockedExchange(&s_rl.writing, 0);
    }
    free(mine);
    return 0;
}

void ps3_stderr_relay_start(void)
{
    if (s_rl.on) return;
    const char* e = getenv("PS3_STDERR_RELAY");
    if (e && e[0] == '0') return;
    const intptr_t h = _get_osfhandle(2);     /* fd 2's own (a launcher's freopen may have moved it) */
    if (h == -1 || h == -2) return;
    const DWORD type = GetFileType((HANDLE)h);
    if (type != FILE_TYPE_PIPE && type != FILE_TYPE_DISK) return;   /* a console (or nothing): as it is */

    fflush(stderr);
    s_rl.orig_fd = _dup(2);                                          /* keeps the original open */
    if (s_rl.orig_fd < 0) return;
    s_rl.orig = (HANDLE)_get_osfhandle(s_rl.orig_fd);
    HANDLE wr = NULL;
    if (!CreatePipe(&s_rl.rd, &wr, NULL, RL_PIPE_BYTES)) { _close(s_rl.orig_fd); return; }
    s_rl.mode = _setmode(2, _O_BINARY);                              /* fd 2's mode, kept on the new fd */
    if (s_rl.mode != -1) _setmode(2, s_rl.mode);
    const int nfd = _open_osfhandle((intptr_t)wr, _O_WRONLY | (s_rl.mode == -1 ? _O_TEXT : s_rl.mode));
    if (nfd < 0) { CloseHandle(wr); CloseHandle(s_rl.rd); _close(s_rl.orig_fd); return; }

    InitializeSRWLock(&s_rl.lock);
    InitializeConditionVariable(&s_rl.cv_data);
    InitializeConditionVariable(&s_rl.cv_room);
    s_rl.t0_ms = GetTickCount64();
    const char* st = getenv("PS3_STDERR_RELAY_TEST_STALL");
    if (st && *st) {
        const char* c = strchr(st, ':');
        s_rl.stall_at_ms = (unsigned long long)(atof(st) * 1000.0);
        s_rl.stall_ms = c ? strtoull(c + 1, NULL, 10) : 0;
    }
    s_rl.th_r = CreateThread(NULL, 0, rl_reader, NULL, 0, NULL);
    s_rl.th_w = s_rl.th_r ? CreateThread(NULL, 0, rl_writer, NULL, 0, NULL) : NULL;
    if (!s_rl.th_w) {   /* no threads: stderr stays as it was */
        if (s_rl.th_r) { CloseHandle(wr); _close(nfd); WaitForSingleObject(s_rl.th_r, 1000); CloseHandle(s_rl.th_r); }
        else _close(nfd);
        CloseHandle(s_rl.rd); _close(s_rl.orig_fd);
        memset(&s_rl, 0, sizeof s_rl);
        return;
    }
    /* the reader drains the pipe at once: above the game's threads, which only ever fill it */
    SetThreadPriority(s_rl.th_r, THREAD_PRIORITY_ABOVE_NORMAL);
    if (_dup2(nfd, 2) != 0) {
        _close(nfd);                          /* the only write end: the reader sees the end */
        WaitForSingleObject(s_rl.th_r, 1000); WaitForSingleObject(s_rl.th_w, 1000);
        CloseHandle(s_rl.th_r); CloseHandle(s_rl.th_w); CloseHandle(s_rl.rd); _close(s_rl.orig_fd);
        memset(&s_rl, 0, sizeof s_rl);
        return;
    }
    _close(nfd);                              /* fd 2 holds its own handle on the write end */
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
    InterlockedExchange(&s_rl.on, 1);
    atexit(rl_atexit);
    fprintf(stderr, "[stderr] relay on: the log goes through a %u KB pipe and up to %u MB of memory, so a slow reader "
                    "(a busy disk, an antivirus scan) no longer stops the game's threads (PS3_STDERR_RELAY=0: off; stderr is a %s)%s\n",
            RL_PIPE_BYTES / 1024u, RL_HOLD_MAX >> 20, type == FILE_TYPE_PIPE ? "pipe" : "file",
            s_rl.stall_ms ? " -- TEST: its writer stops once (PS3_STDERR_RELAY_TEST_STALL)" : "");
}

/* Until what was printed so far has reached the real stderr, at most `ms` (1 s by
 * default: at exit, before ExitProcess -- which ends our threads with the bytes they
 * hold -- and before the in-game restart). Any thread, any number of times. Nothing is
 * closed or swapped back: the relay keeps running until the process ends, so a
 * thread still printing during exit never meets a closed stderr. */
void ps3_stderr_relay_flush(unsigned ms)
{
    if (s_rl.on != 1) return;
    if (!ms) ms = 1000;
    if (InterlockedExchange(&s_rl.said_end, 1) == 0) {   /* the totals, once, through the relay */
        char line[200];
        const int k = snprintf(line, sizeof line,
            "[stderr] relay at its end: most held %llu KB, the log's reader's longest take %.1f ms, %llu over 50 ms\n",
            (unsigned long long)(s_rl.held_max / 1024u), (double)s_rl.write_ns_max / 1e6, s_rl.slow_writes);
        fflush(stderr);
        AcquireSRWLockExclusive(&s_rl.lock);
        if (k > 0) rl_put_locked(line, (size_t)k);
        WakeConditionVariable(&s_rl.cv_data);
        ReleaseSRWLockExclusive(&s_rl.lock);
    }
    fflush(stderr);
    /* Drained = the reader sits in ReadFile (which returns at once while the pipe holds
     * anything), nothing is held, the writer is idle -- seen twice 2 ms apart with no read
     * in between. NOT PeekNamedPipe on the read end: on this synchronous handle it waits
     * behind the reader's ReadFile until more log arrives (the exit hang of suite
     * openstall2 boat / openstall3 fly, cdb: host_quit_thread in PeekNamedPipe). */
    const ULONGLONG until = GetTickCount64() + ms;
    int calm = 0;
    LONG seen = -1;
    for (;;) {
        AcquireSRWLockExclusive(&s_rl.lock);
        const int busy = s_rl.n || s_rl.writing;   /* both under the lock: the writer takes the bytes and says so at once */
        ReleaseSRWLockExclusive(&s_rl.lock);
        const LONG r = s_rl.reads;
        if (!busy && s_rl.in_read && r == seen) { if (++calm >= 2) break; }
        else calm = 0;
        seen = r;
        if (GetTickCount64() >= until) break;
        Sleep(2);
    }
}
static void rl_atexit(void) { ps3_stderr_relay_flush(1000); }

/* The stderr the game was started with (a restart hands it to the new game, not our
 * pipe, which ends with this process); NULL when the relay is off. */
void* ps3_stderr_relay_original(void) { return s_rl.on == 1 ? (void*)s_rl.orig : NULL; }

#else   /* not Windows: stderr as it is (play.sh writes its own log) */
void ps3_stderr_relay_start(void) {}
void ps3_stderr_relay_flush(unsigned ms) { (void)ms; }
void* ps3_stderr_relay_original(void) { return NULL; }
#endif
