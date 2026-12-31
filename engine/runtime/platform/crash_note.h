/* crash_note.h -- the game's last words on Linux.
 *
 * A fault nobody handles ended the process without a line in the log: Windows keeps its own record of a crash, here a
 * player's report just stopped in the middle of play. win32_compat.c calls crash_note() once, right before the signal goes
 * on to end the process as it would have. What it writes ([CRASH] ..., to stderr):
 *   the signal, the address (and the game's own address, inside the guest window), the thread's name
 *   where: module+offset of the instruction and of its callers (llvm-symbolizer --obj=<module> <offset>)
 *   the nearest exported names, last: that asks the loader, which may be the very thing that broke
 *
 * The first two use system calls and static memory only. An alarm ends the process should the rest get stuck. */
#ifndef PS3_CRASH_NOTE_H
#define PS3_CRASH_NOTE_H
#if defined(__linux__)
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if defined(__GLIBC__)
#  include <execinfo.h>
#endif

enum { CN_FRAMES = 24, CN_LINE = 256 };
static struct {
    int state;                                       /* 0 nothing yet, 1 being written, 2 done (atomic) */
    void* at[CN_FRAMES]; int n;
    uint64_t off[CN_FRAMES]; char name[CN_FRAMES][40];
    char line[CN_LINE]; unsigned len;
    char map[8192], row[CN_LINE], file[CN_LINE]; uint64_t base;
} s_cn;

static void cn_s(const char* s) { while (*s && s_cn.len < CN_LINE - 1u) s_cn.line[s_cn.len++] = *s++; }
static void cn_u(uint64_t v, unsigned radix)
{
    char b[24]; int i = 24;
    do { b[--i] = "0123456789ABCDEF"[v % radix]; v /= radix; } while (v);
    if (radix == 16) cn_s("0x");
    while (i < 24 && s_cn.len < CN_LINE - 1u) s_cn.line[s_cn.len++] = b[i++];
}
static void cn_end(void)
{
    s_cn.line[s_cn.len++] = '\n';
    for (unsigned at = 0; at < s_cn.len;) {
        const ssize_t w = write(2, s_cn.line + at, s_cn.len - at);
        if (w <= 0) break;
        at += (unsigned)w;
    }
    s_cn.len = 0;
}
static uint64_t cn_hexin(const char** p)
{
    uint64_t v = 0;
    for (;; ++*p) {
        const char c = **p;
        if (c >= '0' && c <= '9') v = v * 16u + (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16u + (uint64_t)(c - 'a' + 10);
        else return v;
    }
}
/* one line of /proc/self/maps: "start-end perms offset dev inode   path" */
static void cn_row(const char* p)
{
    const uint64_t a = cn_hexin(&p); if (*p++ != '-') return;
    const uint64_t b = cn_hexin(&p);
    if (*p) p++;                                     /* to the permissions, over them, to the offset */
    while (*p && *p != ' ') p++;
    if (*p) p++;
    const uint64_t o = cn_hexin(&p);
    const char* path = strchr(p, '/');
    if (path) {
        if (!o || strcmp(path, s_cn.file)) { strncpy(s_cn.file, path, sizeof s_cn.file - 1u); s_cn.base = a - o; }
    }
    for (int i = 0; i < s_cn.n; i++) {
        const uint64_t x = (uint64_t)(uintptr_t)s_cn.at[i];
        if (x < a || x >= b) continue;
        const char* const cut = path ? strrchr(path, '/') : NULL;
        strncpy(s_cn.name[i], cut ? cut + 1 : "memory", sizeof s_cn.name[i] - 1u);
        s_cn.off[i] = path ? x - s_cn.base : x;
    }
}
static void cn_places(void)
{
    const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    unsigned n = 0; ssize_t got;
    s_cn.file[0] = 0;
    while ((got = read(fd, s_cn.map, sizeof s_cn.map)) > 0)
        for (ssize_t i = 0; i < got; i++) {
            if (s_cn.map[i] != '\n') { if (n < CN_LINE - 1u) s_cn.row[n++] = s_cn.map[i]; continue; }
            s_cn.row[n] = 0; n = 0; cn_row(s_cn.row);
        }
    close(fd);
}
static void cn_place(int i)
{
    cn_s(s_cn.name[i][0] ? s_cn.name[i] : "?"); cn_s("+");
    cn_u(s_cn.name[i][0] ? s_cn.off[i] : (uint64_t)(uintptr_t)s_cn.at[i], 16);
}

/* before any fault: backtrace(3) loads its helper library on its first call, which a broken process should not do */
static void crash_note_ready(void)
{
#if defined(__GLIBC__)
    void* b[2]; (void)backtrace(b, 2);
#endif
}

/* pc: the instruction; window: the guest window's start, 0 = not known */
static void crash_note(int sig, const siginfo_t* si, uint64_t pc, int is_write, uint64_t window)
{
    int none = 0;
    if (!__atomic_compare_exchange_n(&s_cn.state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* another thread is writing: this one must not end the process under it */
        const struct timespec t = { 0, 10000000 };
        for (int i = 0; i < 300 && __atomic_load_n(&s_cn.state, __ATOMIC_ACQUIRE) == 1; i++) nanosleep(&t, NULL);
        return;
    }
    signal(SIGALRM, SIG_DFL); alarm(5);

    char who[17] = { 0 }; prctl(PR_GET_NAME, who, 0, 0, 0);
    const uint64_t at = (uint64_t)(uintptr_t)(si ? si->si_addr : NULL);
    cn_end();
    cn_s("[CRASH] the game ends here: signal "); cn_u((unsigned)sig, 10);
    cn_s(sig == SIGSEGV || sig == SIGBUS ? (is_write ? ", write to " : ", read of ") : ", at "); cn_u(at, 16);
    if (window && at >= window && at - window < 0x100000000ull) { cn_s(" (the game's "); cn_u(at - window, 16); cn_s(")"); }
    cn_s(", code "); cn_u((unsigned)(si ? si->si_code : 0), 10);
    cn_s(", thread \""); cn_s(who); cn_s("\" "); cn_u((uint64_t)syscall(SYS_gettid), 10);
    cn_end();

    s_cn.at[0] = (void*)(uintptr_t)pc; s_cn.n = 1;
    cn_places();
    cn_s("[CRASH] in "); cn_place(0); cn_end();
#if defined(__GLIBC__)
    void* bt[CN_FRAMES + 8]; const int k = backtrace(bt, CN_FRAMES + 8);
    int from = 0; for (int i = 0; i < k; i++) if ((uint64_t)(uintptr_t)bt[i] == pc) { from = i + 1; break; }
    for (int i = from; i < k && s_cn.n < CN_FRAMES; i++) s_cn.at[s_cn.n++] = bt[i];
    cn_places();
    for (int i = 1; i < s_cn.n; i++) { cn_s("[CRASH]   from "); cn_place(i); cn_end(); }
#endif
    for (int i = 0; i < s_cn.n && i < 8; i++) {
        Dl_info d;
        if (!dladdr(s_cn.at[i], &d) || !d.dli_sname) continue;
        cn_s("[CRASH]   near "); cn_s(d.dli_sname); cn_s("+"); cn_u((uint64_t)((uintptr_t)s_cn.at[i] - (uintptr_t)d.dli_saddr), 16); cn_end();
    }
    alarm(0);
    __atomic_store_n(&s_cn.state, 2, __ATOMIC_RELEASE);
}
#endif
#endif
