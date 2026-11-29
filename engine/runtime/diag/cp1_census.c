/*
 * cp1_census.c (agent cp1, 2026-11-29; CP1_DIAG builds only -- a normal build compiles this file to nothing):
 * who reads a job module's output, the method of sz3's part D for job 218 (work/bench/sz3-hooks.patch) for any
 * set of producer modules.
 *
 * PS3_CP1_CENSUS=<mod>[,<mod>...]   the producers (job module ids 200..226, up to 8)
 * PS3_CP1_CENSUS_MODE=1|2           1 = every SPU DMA GET (all jobs, raw SPU threads; the lifted paths, the lean
 *     paths, the sync GET) checked against a map of the bytes the producers PUT (16-byte cells: producer + time
 *     stamp); 2 (default) = also page protection: the pages a producer wrote are made PROT_NONE at its job's end;
 *     an access from a job (pool or a waiter running one) opens the page until that job ends (one count per page
 *     per job); any other thread (PPU, RSX, ...) is single-stepped over the access (TF) and the page re-armed; each
 *     access is counted by thread class, read / write, whether its address holds producer output (the map) and, for
 *     non-job threads, its host PC. A natives' direct guest read (vm_base + ea) shows as a page fault of its job.
 * A PUT by any other writer clears the cells it covers (they are no producer output any more). Atomic line writes
 * (PUTLLC / PUTLLUC) are not tracked. Report every 5 s: "[cp1c] ..." lines.
 */
#ifdef CP1_DIAG
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <pthread.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include "../spu/spu_context.h"

extern uint8_t* vm_base;
extern void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end);
int rsx_wt_page_ro(uint32_t page);          /* rsx_wtrack.c (CP1_DIAG): 1 = the tracker has the page read-only now */

volatile int g_cp1_dma;                     /* nonzero: the transfer paths call cp1_dma */
__thread int t_cp1_mod = -1;                /* the module of the job this thread runs now (run_one), -1 none */

#define NP 9                                /* producer slots 1..8; 0 = none */
static int s_cfg = -1, s_mode, s_np;
static unsigned char s_pidx[256];           /* module -> producer slot */
static int s_pmod[NP];
static uint32_t* s_kmap;                    /* one word per 16 guest bytes: slot << 27 | ms (27 bits) */
#define MS_MASK 0x07FFFFFFu
static uint64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + t.tv_nsec / 1000000u; }

#define RD_N 512                            /* readers: job module (0..255) | 256 + raw SPU image id */
static volatile unsigned long long s_get_n[RD_N][NP][3], s_get_b[RD_N][NP], s_get_all[RD_N];
static volatile unsigned long long s_put_n[NP], s_put_b[NP], s_cleared, s_jobs_n[NP];

static void cfg_init(void);
extern volatile int g_cp1_ib;
static volatile unsigned long long s_ib_jobs[256];
static int kmap_init(void)
{
    if (s_kmap) return 1;
    static volatile int lk;
    while (__atomic_exchange_n(&lk, 1, __ATOMIC_ACQUIRE)) { }
    if (!s_kmap) {
        void* m = mmap(NULL, (size_t)1 << 30, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m != MAP_FAILED) __atomic_store_n(&s_kmap, (uint32_t*)m, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&lk, 0, __ATOMIC_RELEASE);
    return s_kmap != NULL;
}

/* the producer job's PUT ranges, armed at its end */
#define TPUT 256
static __thread uint32_t t_put_ea[TPUT], t_put_sz[TPUT]; static __thread uint32_t t_nput; static __thread int t_put_over;

/* every SPU DMA transfer (mfc_do_transfer_raw / _lean / _lean_x, spu_native_get_sync), before it moves data */
void cp1_dma(spu_context* spu, uint32_t lsa, uint64_t ea64, uint32_t size, uint32_t cmd)
{
    (void)lsa;
    if (!size || !kmap_init()) return;
    const uint32_t ea = (uint32_t)ea64;
    const int put = (cmd & 0x20u) && !(cmd & 0x40u) && cmd < 0x80u, get = (cmd & 0x40u) && cmd < 0x80u;
    const int jm = t_cp1_mod;
    const int me = jm >= 0 && jm < 256 ? s_pidx[jm] : 0;
    if (put) {
        if (me) {
            const uint32_t cell = ((uint32_t)me << 27) | ((uint32_t)now_ms() & MS_MASK);
            for (uint32_t a = ea >> 4; a <= (ea + size - 1u) >> 4; a++) s_kmap[a] = cell;
            __atomic_add_fetch(&s_put_n[me], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&s_put_b[me], size, __ATOMIC_RELAXED);
            if (t_nput < TPUT) { t_put_ea[t_nput] = ea; t_put_sz[t_nput] = size; t_nput++; } else t_put_over = 1;
        } else {
            for (uint32_t a = ea >> 4; a <= (ea + size - 1u) >> 4; a++) if (s_kmap[a]) { s_kmap[a] = 0; __atomic_add_fetch(&s_cleared, 1, __ATOMIC_RELAXED); }
        }
        return;
    }
    if (!get) return;
    const int rd = jm >= 0 && jm < 256 ? jm : 256 + (spu->image_id & 255);
    __atomic_add_fetch(&s_get_all[rd], 1, __ATOMIC_RELAXED);
    unsigned seen = 0; uint32_t bytes[NP] = { 0 }; uint32_t age_ms[NP] = { 0 };
    const uint32_t nowm = (uint32_t)now_ms() & MS_MASK;
    for (uint32_t a = ea >> 4; a <= (ea + size - 1u) >> 4; a++) {
        const uint32_t c = s_kmap[a];
        if (!c) continue;
        const int p = (int)(c >> 27);
        if (p <= 0 || p >= NP) continue;
        const uint32_t age = (nowm - (c & MS_MASK)) & MS_MASK;
        if (!(seen & (1u << p)) || age < age_ms[p]) age_ms[p] = age;
        seen |= 1u << p; bytes[p] += 16u;
    }
    for (int p = 1; p < NP; p++) {
        if (!(seen & (1u << p))) continue;
        const int b = age_ms[p] < 50u ? 0 : age_ms[p] < 500u ? 1 : 2;
        __atomic_add_fetch(&s_get_n[rd][p][b], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_get_b[rd][p], bytes[p], __ATOMIC_RELAXED);
    }
}

/* ---------------------------------------------------------------- page protection (mode 2) */
#define NPAGES (1u << 20)
static uint8_t* s_arm;          /* 0 no, 1 armed (PROT_NONE), 2 open, 3 open until the next producer write re-arms it */
static uint32_t* s_pgms;        /* the last producer write to the page (ms) */
static uint8_t* s_pgp;          /* the producer slot that armed the page last */
static volatile uint32_t s_armlist[65536]; static volatile uint32_t s_narm;
enum { C_MAIN = 0, C_PPU, C_JOB, C_RSX, C_SPU, C_REC, C_OTHER, C_N };
static const char* const c_name[C_N] = { "main PPU thread", "other PPU threads", "jobs", "RSX thread", "raw SPU threads", "vk recorder", "other threads" };
static volatile unsigned long long s_acc[C_N][NP][2][2];       /* [class][producer][write][hit] */
static volatile unsigned long long s_acc_job[256][NP][2][2];
static volatile unsigned long long s_steps, s_budget_off, s_arms, s_io_disarm;
#define PCS 4096u
static volatile uint64_t s_pc[PCS]; static volatile unsigned long long s_pc_n[PCS]; static volatile uint8_t s_pc_cls[PCS], s_pc_p[PCS];
static __thread int t_cls = -1;
static __thread uint32_t t_pend[8]; static __thread uint32_t t_npend;   /* single-step: pages to re-arm at the trap */
static __thread uint32_t t_jobopen[64]; static __thread uint32_t t_njobopen;   /* pages opened by this thread's job */
static struct sigaction s_prev_segv, s_prev_trap;
static volatile int s_sig_on;
static void (*s_prev_io)(uint32_t, uint32_t, int);

static int cls_of_thread(void)
{
    if (t_cls >= 0) return t_cls;
    char nm[17] = { 0 };
    prctl(PR_GET_NAME, nm, 0, 0, 0);
    int c;
    if ((pid_t)syscall(SYS_gettid) == getpid()) c = C_MAIN;
    else if (!strncmp(nm, "ps3-spuj", 8)) c = C_JOB;           /* a pool thread outside a job: counted as a job */
    else if (!strncmp(nm, "ps3-spu", 7)) c = C_SPU;
    else if (!strncmp(nm, "ps3-rsx", 7)) c = C_RSX;
    else if (!strncmp(nm, "rsx_vk_record", 13)) c = C_REC;
    else if (!strncmp(nm, "Infamous2Recom", 14)) c = C_PPU;
    else c = C_OTHER;
    t_cls = c;
    return c;
}
static inline int page_open_prot(uint32_t P) { return rsx_wt_page_ro(P) ? PROT_READ : (PROT_READ | PROT_WRITE); }
static inline void* page_addr(uint32_t P) { return vm_base + ((size_t)P << 12); }
static void page_arm(uint32_t P)
{
    uint8_t cur = __atomic_load_n(&s_arm[P], __ATOMIC_ACQUIRE);
    if (cur == 1) return;
    if (mprotect(page_addr(P), 4096, PROT_NONE) != 0) return;
    if (cur == 0) { const uint32_t i = __atomic_fetch_add(&s_narm, 1, __ATOMIC_RELAXED); if (i < 65536u) s_armlist[i] = P; else { mprotect(page_addr(P), 4096, page_open_prot(P)); return; } }
    __atomic_store_n(&s_arm[P], 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_arms, 1, __ATOMIC_RELAXED);
}
static void page_open(uint32_t P, int forget)
{
    __atomic_store_n(&s_arm[P], forget ? 3 : 2, __ATOMIC_RELEASE);
    mprotect(page_addr(P), 4096, page_open_prot(P));
}
static void cp1_io_hook(uint32_t ea, uint32_t len, int end)
{
    if (!end && s_arm && len) {
        for (uint32_t P = ea >> 12; P <= (ea + len - 1u) >> 12 && P < NPAGES; P++)
            if (__atomic_load_n(&s_arm[P], __ATOMIC_ACQUIRE) == 1) { page_open(P, 1); __atomic_add_fetch(&s_io_disarm, 1, __ATOMIC_RELAXED); }
    }
    if (s_prev_io) s_prev_io(ea, len, end);
}
static void chain(struct sigaction* prev, int sig, siginfo_t* si, void* uv)
{
    if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) { prev->sa_sigaction(sig, si, uv); return; }
    if (prev->sa_handler == SIG_IGN) return;
    if (prev->sa_handler != SIG_DFL && prev->sa_handler) { prev->sa_handler(sig); return; }
    struct sigaction dfl; memset(&dfl, 0, sizeof dfl); dfl.sa_handler = SIG_DFL; sigaction(sig, &dfl, NULL);
}
static void pc_note(uint64_t pc, int cls, int p)
{
    uint32_t i = (uint32_t)((pc * 0x9E3779B97F4A7C15ull) >> 52) & (PCS - 1u);
    for (uint32_t n = 0; n < 64u; n++, i = (i + 1u) & (PCS - 1u)) {
        uint64_t v = __atomic_load_n(&s_pc[i], __ATOMIC_ACQUIRE);
        if (v == pc) { __atomic_add_fetch(&s_pc_n[i], 1, __ATOMIC_RELAXED); return; }
        if (!v && __atomic_compare_exchange_n(&s_pc[i], &v, pc, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { s_pc_cls[i] = (uint8_t)cls; s_pc_p[i] = (uint8_t)p; __atomic_add_fetch(&s_pc_n[i], 1, __ATOMIC_RELAXED); return; }
        if (v == pc) { __atomic_add_fetch(&s_pc_n[i], 1, __ATOMIC_RELAXED); return; }
    }
}
static void cp1_segv(int sig, siginfo_t* si, void* uv)
{
    ucontext_t* uc = (ucontext_t*)uv;
    const uintptr_t a = (uintptr_t)si->si_addr, base = (uintptr_t)vm_base;
    if (!s_arm || !base || a < base || a - base >= ((uint64_t)NPAGES << 12)) { chain(&s_prev_segv, sig, si, uv); return; }
    const uint32_t ea = (uint32_t)(a - base), P = ea >> 12;
    const uint8_t st = __atomic_load_n(&s_arm[P], __ATOMIC_ACQUIRE);
    const int wr = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
    if (st != 1) {
        if (st >= 2 && !(wr && rsx_wt_page_ro(P))) return;          /* opened by another thread meanwhile: retry */
        chain(&s_prev_segv, sig, si, uv); return;                     /* not ours */
    }
    uint8_t one = 1;
    if (!__atomic_compare_exchange_n(&s_arm[P], &one, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;   /* raced: retry */
    const int jm = t_cp1_mod;
    const int cls = jm >= 0 ? C_JOB : cls_of_thread();
    const uint32_t c = s_kmap ? s_kmap[ea >> 4] : 0;
    const int cp = (int)(c >> 27);
    const uint32_t age = ((uint32_t)now_ms() - (c & MS_MASK)) & MS_MASK;
    const int hit = c && cp > 0 && cp < NP && age < 2000u;
    const int p = hit ? cp : (s_pgp ? s_pgp[P] : 0);
    __atomic_add_fetch(&s_acc[cls][p][wr][hit], 1, __ATOMIC_RELAXED);
    if (jm >= 0 && jm < 256) __atomic_add_fetch(&s_acc_job[jm][p][wr][hit], 1, __ATOMIC_RELAXED);
    mprotect(page_addr(P), 4096, page_open_prot(P));
    if (jm >= 0 || cls == C_JOB) {                                    /* a job: open until it ends */
        if (t_njobopen < 64u) t_jobopen[t_njobopen++] = P; else __atomic_store_n(&s_arm[P], 3, __ATOMIC_RELEASE);
        return;
    }
    if (hit) pc_note((uint64_t)uc->uc_mcontext.gregs[REG_RIP], cls, p);
    if (__atomic_add_fetch(&s_steps, 1, __ATOMIC_RELAXED) > 400000ull) {   /* the budget of a 5 s window */
        __atomic_store_n(&s_arm[P], 3, __ATOMIC_RELEASE); __atomic_add_fetch(&s_budget_off, 1, __ATOMIC_RELAXED); return;
    }
    if (t_npend < 8u) t_pend[t_npend++] = P; else { __atomic_store_n(&s_arm[P], 3, __ATOMIC_RELEASE); return; }
    uc->uc_mcontext.gregs[REG_EFL] |= 0x100;                          /* TF: trap after this instruction */
}
static void cp1_trap(int sig, siginfo_t* si, void* uv)
{
    ucontext_t* uc = (ucontext_t*)uv;
    if (!t_npend) { chain(&s_prev_trap, sig, si, uv); return; }
    for (uint32_t i = 0; i < t_npend; i++) {
        const uint32_t P = t_pend[i];
        uint8_t two = 2;
        if (__atomic_compare_exchange_n(&s_arm[P], &two, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) mprotect(page_addr(P), 4096, PROT_NONE);
    }
    t_npend = 0;
    uc->uc_mcontext.gregs[REG_EFL] &= ~(greg_t)0x100;
}
static void sig_init(void)
{
    static volatile int lk;
    if (__atomic_load_n(&s_sig_on, __ATOMIC_ACQUIRE)) return;
    while (__atomic_exchange_n(&lk, 1, __ATOMIC_ACQUIRE)) { }
    if (!s_sig_on) {
        s_arm = (uint8_t*)mmap(NULL, NPAGES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        s_pgp = (uint8_t*)mmap(NULL, NPAGES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        s_pgms = (uint32_t*)mmap(NULL, (size_t)NPAGES * 4u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = cp1_segv; sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV, &sa, &s_prev_segv);
        sa.sa_sigaction = cp1_trap;
        sigaction(SIGTRAP, &sa, &s_prev_trap);
        s_prev_io = __atomic_load_n(&g_vm_host_io_hook, __ATOMIC_ACQUIRE);
        __atomic_store_n(&g_vm_host_io_hook, cp1_io_hook, __ATOMIC_RELEASE);
        fprintf(stderr, "[cp1c] page protection on (SIGSEGV / SIGTRAP handlers in front, the kernel-write hook wrapped)\n");
        __atomic_store_n(&s_sig_on, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&lk, 0, __ATOMIC_RELEASE);
}

/* run_one, before the job: which module this thread runs */
void cp1_job_begin(int mod)
{
    if (__builtin_expect(s_cfg < 0, 0)) cfg_init();
    t_cp1_mod = mod & 255;
    t_nput = 0; t_put_over = 0;
    if (g_cp1_ib > 0) __atomic_add_fetch(&s_ib_jobs[mod & 255], 1, __ATOMIC_RELAXED);
}
/* run_one, after every job: arm the producer's pages, re-arm what this thread's job opened */
void cp1_job_end(void)
{
    const int jm = t_cp1_mod;
    const int me = jm >= 0 && jm < 256 ? s_pidx[jm] : 0;
    if (me) __atomic_add_fetch(&s_jobs_n[me], 1, __ATOMIC_RELAXED);
    if (s_mode >= 2 && me && t_nput && vm_base) {
        sig_init();
        if (s_arm && s_pgms && s_pgp) {
            const uint32_t t = (uint32_t)now_ms();
            for (uint32_t i = 0; i < t_nput; i++) {
                const uint32_t ea = t_put_ea[i], size = t_put_sz[i];
                for (uint32_t P = ea >> 12; P <= (ea + size - 1u) >> 12 && P < NPAGES; P++) {
                    s_pgms[P] = t; s_pgp[P] = (uint8_t)me;
                    /* the producer's own page stays open until this job's re-arm below */
                    uint8_t cur = __atomic_load_n(&s_arm[P], __ATOMIC_ACQUIRE);
                    if (cur != 1) page_arm(P);
                }
            }
        }
    }
    t_nput = 0;
    if (t_njobopen) {
        for (uint32_t i = 0; i < t_njobopen; i++) {
            const uint32_t P = t_jobopen[i];
            uint8_t two = 2;
            if (__atomic_compare_exchange_n(&s_arm[P], &two, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) mprotect(page_addr(P), 4096, PROT_NONE);
        }
        t_njobopen = 0;
    }
    t_cp1_mod = -1;
}

/* ---------------------------------------------------------------- the 5 s report */
static void* reporter(void* arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "cp1-census", 0, 0, 0);
    char line[8192];
    for (;;) {
        sleep(5);
        int n = snprintf(line, sizeof line, "[cp1c] 5 s: producer jobs / PUTs:");
        for (int p = 1; p <= s_np; p++)
            n += snprintf(line + n, sizeof line - n, " %d: %llu jobs, %llu PUTs (%.0f KB);", s_pmod[p],
                          (unsigned long long)__atomic_exchange_n(&s_jobs_n[p], 0, __ATOMIC_RELAXED),
                          (unsigned long long)__atomic_exchange_n(&s_put_n[p], 0, __ATOMIC_RELAXED),
                          __atomic_exchange_n(&s_put_b[p], 0, __ATOMIC_RELAXED) / 1024.0);
        fprintf(stderr, "%s cells cleared by other PUTs %llu\n", line, (unsigned long long)__atomic_exchange_n(&s_cleared, 0, __ATOMIC_RELAXED));
        for (int r = 0; r < RD_N; r++) {
            unsigned long long any = 0;
            for (int p = 1; p < NP; p++) for (int b = 0; b < 3; b++) any += s_get_n[r][p][b];
            const unsigned long long all = __atomic_exchange_n(&s_get_all[r], 0, __ATOMIC_RELAXED);
            if (!any) continue;
            n = snprintf(line, sizeof line, "[cp1c] GETs of %s %d reading producer output (of %llu GETs):", r < 256 ? "job" : "raw SPU image", r < 256 ? r : r - 256, all);
            for (int p = 1; p <= s_np; p++) {
                const unsigned long long a0 = __atomic_exchange_n(&s_get_n[r][p][0], 0, __ATOMIC_RELAXED), a1 = __atomic_exchange_n(&s_get_n[r][p][1], 0, __ATOMIC_RELAXED), a2 = __atomic_exchange_n(&s_get_n[r][p][2], 0, __ATOMIC_RELAXED);
                const unsigned long long by = __atomic_exchange_n(&s_get_b[r][p], 0, __ATOMIC_RELAXED);
                if (a0 + a1 + a2) n += snprintf(line + n, sizeof line - n, " | of %d: %llu GETs (written <50 ms before %llu, <500 ms %llu, older %llu), %.0f KB", s_pmod[p], a0 + a1 + a2, a0, a1, a2, by / 1024.0);
            }
            fprintf(stderr, "%s\n", line);
        }
        if (s_sig_on) {
            fprintf(stderr, "[cp1c] pages 5 s: armed %llu times, %u pages listed, single steps %llu, budget stops %llu, kernel-write disarms %llu\n",
                    (unsigned long long)__atomic_exchange_n(&s_arms, 0, __ATOMIC_RELAXED), (unsigned)s_narm,
                    (unsigned long long)__atomic_exchange_n(&s_steps, 0, __ATOMIC_RELAXED), (unsigned long long)__atomic_exchange_n(&s_budget_off, 0, __ATOMIC_RELAXED),
                    (unsigned long long)__atomic_exchange_n(&s_io_disarm, 0, __ATOMIC_RELAXED));
            for (int c = 0; c < C_N; c++)
                for (int p = 0; p <= s_np; p++) {
                    unsigned long long v[2][2];
                    for (int w = 0; w < 2; w++) for (int h = 0; h < 2; h++) v[w][h] = __atomic_exchange_n(&s_acc[c][p][w][h], 0, __ATOMIC_RELAXED);
                    if (!(v[0][0] | v[0][1] | v[1][0] | v[1][1])) continue;
                    fprintf(stderr, "[cp1c] accesses by %s on %d's pages: reads of its output %llu, writes of its output %llu, reads of other bytes %llu, writes %llu\n",
                            c_name[c], p ? s_pmod[p] : -1, v[0][1], v[1][1], v[0][0], v[1][0]);
                }
            for (int m = 0; m < 256; m++)
                for (int p = 0; p <= s_np; p++) {
                    unsigned long long v[2][2];
                    for (int w = 0; w < 2; w++) for (int h = 0; h < 2; h++) v[w][h] = __atomic_exchange_n(&s_acc_job[m][p][w][h], 0, __ATOMIC_RELAXED);
                    if (v[0][0] | v[0][1] | v[1][0] | v[1][1])
                        fprintf(stderr, "[cp1c] page faults by job %d on %d's pages: output read %llu write %llu, other bytes read %llu write %llu\n", m, p ? s_pmod[p] : -1, v[0][1], v[1][1], v[0][0], v[1][0]);
                }
            int shown = 0; static uint8_t done[PCS]; memset(done, 0, sizeof done);
            while (shown < 32) {
                int bi = -1; unsigned long long bn = 0;
                for (uint32_t i = 0; i < PCS; i++) if (!done[i] && s_pc[i] && s_pc_n[i] > bn) { bn = s_pc_n[i]; bi = (int)i; }
                if (bi < 0) break;
                done[bi] = 1; shown++;
                Dl_info di; memset(&di, 0, sizeof di);
                const uint64_t pc = s_pc[bi];
                const int ok = dladdr((void*)(uintptr_t)pc, &di);
                fprintf(stderr, "[cp1c] pc %s on %d's output: %llu accesses at %s+0x%llx (%s)\n", c_name[s_pc_cls[bi]], s_pmod[s_pc_p[bi]], bn,
                        ok && di.dli_fname ? di.dli_fname : "?", (unsigned long long)(ok ? pc - (uint64_t)(uintptr_t)di.dli_fbase : pc), ok && di.dli_sname ? di.dli_sname : "-");
            }
            /* sweep: pages no producer job wrote for 3 s are given back */
            const uint32_t t = (uint32_t)now_ms();
            const uint32_t na = s_narm < 65536u ? s_narm : 65536u;
            for (uint32_t i = 0; i < na; i++) {
                const uint32_t P = s_armlist[i];
                const uint8_t stp = __atomic_load_n(&s_arm[P], __ATOMIC_ACQUIRE);
                if ((stp == 1 || stp == 3) && t - s_pgms[P] > 3000u) page_open(P, 1);
            }
        }
    }
    return NULL;
}
/* ---------------------------------------------------------------- PS3_CP1_IBSTAT=1: spu_indirect_branch by (job, target) */
volatile int g_cp1_ib = -1;
#define IBN 16384u
static volatile uint32_t s_ib_key[IBN]; static volatile unsigned long long s_ib_n[IBN];
static volatile unsigned long long s_ib_all[256];
void cp1_ib_note(uint32_t pc)
{
    const int jm = t_cp1_mod;
    const uint32_t m = jm >= 0 && jm < 256 ? (uint32_t)jm : 255u;
    __atomic_add_fetch(&s_ib_all[m], 1, __ATOMIC_RELAXED);
    const uint32_t key = (m << 20) | (pc & 0xFFFFFu) | 0x80000000u;
    uint32_t i = (key * 0x9E3779B1u) >> 18;
    for (uint32_t n = 0; n < 64u; n++, i = (i + 1u) & (IBN - 1u)) {
        uint32_t v = __atomic_load_n(&s_ib_key[i], __ATOMIC_ACQUIRE);
        if (v == key) { __atomic_add_fetch(&s_ib_n[i], 1, __ATOMIC_RELAXED); return; }
        if (!v && __atomic_compare_exchange_n(&s_ib_key[i], &v, key, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { __atomic_add_fetch(&s_ib_n[i], 1, __ATOMIC_RELAXED); return; }
        if (v == key) { __atomic_add_fetch(&s_ib_n[i], 1, __ATOMIC_RELAXED); return; }
    }
}
static void* ib_reporter(void* arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "cp1-ibstat", 0, 0, 0);
    for (int round = 1;; round++) {
        sleep(10);
        unsigned long long jobs[256];
        for (int m = 0; m < 256; m++) jobs[m] = __atomic_load_n(&s_ib_jobs[m], __ATOMIC_RELAXED);
        for (int m = 0; m < 256; m++) if (s_ib_all[m] > 1000)
            fprintf(stderr, "[cp1ib] %d s: module %d: %llu indirect branches in %llu jobs (cumulative)\n", round * 10, m, s_ib_all[m], jobs[m]);
        static uint8_t done[IBN];
        memset(done, 0, sizeof done);
        for (int shown = 0; shown < 160; shown++) {
            int bi = -1; unsigned long long bn = 0;
            for (uint32_t i = 0; i < IBN; i++) if (!done[i] && s_ib_key[i] && s_ib_n[i] > bn) { bn = s_ib_n[i]; bi = (int)i; }
            if (bi < 0) break;
            done[bi] = 1;
            const uint32_t k = s_ib_key[bi];
            fprintf(stderr, "[cp1ib] %d s: target module %u pc 0x%05X: %llu\n", round * 10, (k >> 20) & 255u, k & 0xFFFFFu, bn);
        }
    }
    return NULL;
}
void cp1_ib_init(void)
{
    const char* e = getenv("PS3_CP1_IBSTAT");
    const int on = e && *e == '1';
    if (on) { pthread_t th; pthread_create(&th, NULL, ib_reporter, NULL); pthread_detach(th); fprintf(stderr, "[cp1ib] indirect-branch census on\n"); }
    __atomic_store_n(&g_cp1_ib, on, __ATOMIC_RELEASE);
}
static void cfg_init(void)
{
    static volatile int lk;
    while (__atomic_exchange_n(&lk, 1, __ATOMIC_ACQUIRE)) { }
    if (s_cfg < 0) {
        const char* e = getenv("PS3_CP1_CENSUS");
        if (e && *e) {
            const char* m = getenv("PS3_CP1_CENSUS_MODE");
            s_mode = m ? atoi(m) : 2;
            for (const char* q = e; *q && s_np < NP - 1; ) {
                const int v = atoi(q);
                if (v > 0 && v < 256 && !s_pidx[v]) { s_np++; s_pidx[v] = (unsigned char)s_np; s_pmod[s_np] = v; }
                while (*q && *q != ',') q++;
                if (*q == ',') q++;
            }
            if (s_np && kmap_init()) {
                pthread_t th; pthread_create(&th, NULL, reporter, NULL); pthread_detach(th);
                fprintf(stderr, "[cp1c] census of %s (mode %d: %s)\n", e, s_mode, s_mode >= 2 ? "GET map + page protection" : "GET map");
                __atomic_store_n(&g_cp1_dma, 1, __ATOMIC_RELEASE);
            }
        }
        cp1_ib_init();
        __atomic_store_n(&s_cfg, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&lk, 0, __ATOMIC_RELEASE);
}
#endif /* CP1_DIAG */
