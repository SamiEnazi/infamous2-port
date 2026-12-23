/* rsx_wtrack.c -- see rsx_wtrack.h. Windows and Linux (through the Win32 layer); elsewhere every query
 * says "not clean" and the caches hash as before. */
#include "rsx_wtrack.h"
#include "../../include/ps3emu/ps3_slowframe.h"   /* (freeze-events) PS3_SLOWFRAME */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The hook the kernel-write paths (cellFs / sys_fs reads, socket receives)
 * call, defined in ppu_loader.cpp: (ea, len, 0) before the call, (ea, len, 1)
 * after it. */
#ifdef __cplusplus
extern "C" {
#endif
extern void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end);
extern uint8_t* vm_base;
#ifdef __cplusplus
}
#endif

int g_rsx_wt_mode = -1;   /* -1 until rsx_wt_mode() has run */

#if defined(_WIN32) || defined(__linux__)
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else   /* Linux (Steam Deck work): the engine's Win32 layer -- VirtualProtect is mprotect, the vectored
         * handler runs on SIGSEGV/SIGBUS (win32_compat.c), ahead of the engine's own handlers, which chain */
#include "../../runtime/platform/win32_compat.h"
#endif

#define WT_SHIFT  12u
#define WT_PAGE   (1u << WT_SHIFT)
#define WT_PAGES  (1u << (32u - WT_SHIFT))   /* the 4 GB guest space */
#define WT_REST   240u                       /* frames a hot page is left alone */
/* Faults this close together (frames) count toward "hot".
 * (rsx5) PS3RECOMP_WTRACK_HOT_GAP (default 16; 4 = before), read at init: a
 * page the SPUs rewrite on a cycle longer than 4 frames (edge2: Edge job 223's
 * vertex output) never counted as hot, so it was protected, faulted on and
 * protected again for ever. Resting a page only means its spans are hashed. */
static uint32_t s_hot_gap = 16u;
/* (hitch20) PS3RECOMP_WTRACK_ARM_MAX (default 256; 0 = no limit, as before), read at init: at most this many protect
 * calls in one frame. The world's first two frames see every mesh and texture of the place for the first time and made
 * 700-1,160 of them, about 6 ms (4 % of the samples in 15 recorded first frames, 2026-12-22); play makes 0-64. A span that
 * finds no room is "not armed", like one over a page that rests: its entry is hashed at its next sighting, and armed then
 * or a frame or two later. Pages already protected need no call and no room. */
static uint32_t s_arm_max = 256u, s_arm_n, s_arm_f;   /* n: calls in frame f (under s_lock) */

/* Per-page state (lazily committed zero pages: only pages in use cost):
 * ver   bumped after every unprotect (fault or kernel write);
 * prot  bit 0 = protected by us now, bit 1 = ever protected by us;
 * pin   kernel writes in flight (not to be protected);
 * lastf / streak / rest: the hot-page heuristic. */
static volatile LONG*  s_ver;
static volatile char*  s_prot;
static volatile SHORT* s_pin;
static uint32_t*       s_lastf;
static uint8_t*        s_streak;
static uint32_t*       s_rest;
static volatile LONG   s_frame = 1;
static SRWLOCK s_lock = SRWLOCK_INIT;    /* arm vs kernel-write bracketing */
#define s_mode g_rsx_wt_mode      /* (drawfast) rsx_wtrack.h reads it inline (rsx_wt_mode_fast) */
static volatile LONG s_faults, s_arms, s_rests, s_misses, s_ios, s_verified;
/* (freeze-events) PS3_SLOWFRAME: running totals (the STATS counters above are reset every 600 frames) */
static volatile uint64_t s_tot_faults, s_tot_arms;
void rsx_wt_totals(uint64_t* faults, uint64_t* arms)
{
    *faults = __atomic_load_n(&s_tot_faults, __ATOMIC_RELAXED);
    *arms = __atomic_load_n(&s_tot_arms, __ATOMIC_RELAXED);
}

/* (gpuvtx) one generation per 64 KB block of the guest space, bumped with every page version bump in it
 * (rsx_wtrack.h, g_rsx_wt_blkgen) */
volatile uint32_t g_rsx_wt_blkgen[1u << (32u - RSX_WT_BLK_SHIFT)];
uintptr_t g_rsx_wt_base;          /* (wtblk) rsx_wt_blk_sum: vm_base once tracking is on */
/* (M1, 2026-11-28) renderer-owned pages (rsx_wtrack.h): every version bump of an owned page also goes into the
 * dirty ring, from whatever thread wrote it, before the write lands (the fault) or right after (kernel IO). */
volatile uint8_t  g_rsx_wt_owned[WT_PAGES];
volatile uint32_t g_rsx_wt_dirty[RSX_WT_DIRTY_N];
volatile uint32_t g_rsx_wt_dirty_head;
static inline void wt_own_note(uint32_t P)
{
    if (!__atomic_load_n(&g_rsx_wt_owned[P], __ATOMIC_RELAXED)) return;
    const uint32_t i = __atomic_fetch_add(&g_rsx_wt_dirty_head, 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_rsx_wt_dirty[i & (RSX_WT_DIRTY_N - 1u)], (P + 1u) | RSX_WT_DIRTY_LAP(i), __ATOMIC_RELEASE);
}
#define WT_BLK_BUMP(P) (wt_own_note((uint32_t)(P)), __atomic_fetch_add(&g_rsx_wt_blkgen[(uint32_t)(P) >> (RSX_WT_BLK_SHIFT - WT_SHIFT)], 1u, __ATOMIC_SEQ_CST))

/* (2026-11-29 ice) PS3_VRAMWATCH=<local offset>,<bytes> (Windows): a tracked write into that range of RSX local
 * memory logs the writer -- thread, its description, and the faulting code's stack (module+offset, symbolize with the
 * PDB) -- the first write after each protection ([vramwatch]). Who tramples the 0x01DC.... texture pool? */
/* (native/gfx textures, 2026-12-09) PS3_VRAMWATCH=all: the texture-source probe -- every tracked write into RSX
 * local memory, or into a page rsx_wt_probe_page flagged (the texture unit descriptors inf2_gfx.c sees bound), logs
 * its writer once per distinct writer (stack signature): host stack (module+offset, symbolize with the PDBs: lifted
 * functions are func_<guest address>) and, on a PPU thread, the guest lr and back-chain return addresses. Kernel
 * writes (file reads) into those ranges are logged too ([vramwatch] kernel write). */
#ifdef _WIN32
#include "../../runtime/ppu/ppu_context.h"
extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;   /* runtime/host/host_stubs.c: the PPU context of this thread */
uint32_t cellGcmResolveLocated(int location, uint32_t offset);
static int s_vw_on = -1; static uint64_t s_vw_lo, s_vw_hi; static volatile LONG s_vw_n;
static volatile uint8_t* s_probe;          /* PS3_VRAMWATCH=all: pages flagged by rsx_wt_probe_page */
static volatile uint64_t s_vw_sig[1024];   /* writer signatures seen (all mode) */
static volatile LONG s_vw_sign[1024];
static int vw_sig_new(uint64_t sig)        /* 1 = log this hit (first two of a signature) */
{
    if (!sig) sig = 1;
    for (uint32_t i = (uint32_t)(sig * 0x9E3779B97F4A7C15ull >> 54), k = 0; k < 1024u; k++, i = (i + 1u) & 1023u) {
        uint64_t cur = __atomic_load_n(&s_vw_sig[i], __ATOMIC_ACQUIRE);
        if (!cur) {
            uint64_t z = 0;
            if (!__atomic_compare_exchange_n(&s_vw_sig[i], &z, sig, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) cur = z;
            else cur = sig;
        }
        if (cur == sig) return InterlockedIncrement(&s_vw_sign[i]) <= 2;
    }
    return 0;
}
static int vw_guest_chain(char* out, size_t n)   /* the PPU thread's guest return addresses */
{
    ppu_context* g = g_active_ctx;
    if (!g || !vm_base) return 0;
    int o = snprintf(out, n, " guest lr 0x%08X", (uint32_t)g->lr);
    uint64_t r = (uint32_t)g->gpr[1];
    for (int i = 0; i < 6 && r >= 0x10000u && r < 0xF0000000u && o < (int)n - 24; i++) {
        const uint64_t bc = __builtin_bswap64(*(const uint64_t*)(vm_base + (uint32_t)r)) & 0xFFFFFFFFu;
        if (bc <= r || bc >= 0xF0000000u) break;
        const uint32_t lr = (uint32_t)__builtin_bswap64(*(const uint64_t*)(vm_base + (uint32_t)bc + 16u));
        o += snprintf(out + o, n - o, " <- 0x%08X", lr);
        r = bc;
    }
    return o;
}
static void vw_init(void)
{
    s_vw_on = 0;
    const char* e = getenv("PS3_VRAMWATCH"); if (!e || !*e) return;
    if (!strcmp(e, "all")) {
        s_probe = (volatile uint8_t*)VirtualAlloc(NULL, WT_PAGES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        s_vw_lo = 0xC0000000u; s_vw_hi = 0xD0000000u; s_vw_on = s_probe ? 2 : 0;
        fprintf(stderr, "[vramwatch] texture-source probe: writers of RSX local memory and of probed descriptor pages\n");
        return;
    }
    unsigned long off = strtoul(e, NULL, 0), sz = 0x10000; const char* c = strchr(e, ',');
    if (c) sz = strtoul(c + 1, NULL, 0);
    const uint32_t ea = cellGcmResolveLocated(1, (uint32_t)off);
    if (!ea) return;
    s_vw_lo = ea; s_vw_hi = (uint64_t)ea + sz; s_vw_on = 1;
    fprintf(stderr, "[vramwatch] local 0x%08lX +0x%lX = guest 0x%08X..0x%08llX" "\n", off, sz, ea, (unsigned long long)s_vw_hi);
}
static void vw_mod(uint64_t a, char* out, size_t n)
{
    HMODULE m = NULL; char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)a, &m) && m) {
        GetModuleFileNameA(m, name, sizeof name);
        const char* b = strrchr(name, '\\'); b = b ? b + 1 : name;
        snprintf(out, n, "%s+0x%llX", b, (unsigned long long)(a - (uint64_t)(uintptr_t)m));
    } else snprintf(out, n, "0x%llX", (unsigned long long)a);
}
static void vw_log(EXCEPTION_POINTERS* ep, uint64_t gaddr)
{
    if (s_vw_on == 2) {   /* all mode: once per writer signature (the first four frames) */
        CONTEXT c = *ep->ContextRecord; uint64_t sig = 0;
        for (int i = 0; i < 4 && c.Rip; i++) {
            sig = (sig ^ c.Rip) * 0x100000001B3ull;
            DWORD64 img = 0; PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &img, NULL);
            if (!f) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
            else { PVOID hd; DWORD64 ef; RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, c.Rip, f, &c, &hd, &ef, NULL); }
        }
        if (!vw_sig_new(sig)) return;
    }
    if (InterlockedIncrement(&s_vw_n) > 3000) return;
    CONTEXT c = *ep->ContextRecord;
    char line[1800]; int o = snprintf(line, sizeof line, "[vramwatch] frame %ld write guest 0x%08llX (%s) tid %lu:",
                                      (long)s_frame, (unsigned long long)gaddr,
                                      gaddr >= 0xC0000000u && gaddr < 0xD0000000u ? "local" : "probed page", (unsigned long)GetCurrentThreadId());
    for (int i = 0; i < 10 && c.Rip && o < (int)sizeof line - 200; i++) {
        char m[160]; vw_mod(c.Rip, m, sizeof m);
        o += snprintf(line + o, sizeof line - o, " %s", m);
        DWORD64 img = 0; PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &img, NULL);
        if (!f) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
        else { PVOID hd; DWORD64 ef; RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, c.Rip, f, &c, &hd, &ef, NULL); }
    }
    o += vw_guest_chain(line + o, sizeof line - (size_t)o);
    fprintf(stderr, "%s" "\n", line);
}
/* all mode: a kernel write (file read) into local memory or a probed page */
static void vw_kernel(uint32_t ea, uint32_t len)
{
    if (s_vw_on < 0) vw_init();
    if (s_vw_on != 2 || !len) return;
    int hit = (uint64_t)ea + len > s_vw_lo && ea < s_vw_hi;
    for (uint32_t P = ea >> WT_SHIFT, Q = (uint32_t)(((uint64_t)ea + len - 1u) >> WT_SHIFT); !hit && P <= Q && P < WT_PAGES; P++) hit = s_probe[P] != 0;
    if (!hit) return;
    char g[400]; g[0] = 0; vw_guest_chain(g, sizeof g);
    ppu_context* c = g_active_ctx;
    if (!vw_sig_new(0x4B45524E00000000ull ^ (c ? (uint32_t)c->lr : 0u))) return;
    if (InterlockedIncrement(&s_vw_n) > 3000) return;
    fprintf(stderr, "[vramwatch] frame %ld kernel write (file read) guest 0x%08X +0x%X tid %lu:%s\n",
            (long)s_frame, ea, len, (unsigned long)GetCurrentThreadId(), g);
}
/* (native/gfx textures) flag a page for the probe and protect it (its writers then log); off unless all mode */
void rsx_wt_probe_page(const void* p)
{
    if (s_vw_on < 0) vw_init();
    if (s_vw_on != 2 || !vm_base || s_mode <= 0) return;
    const uintptr_t a = (uintptr_t)p, base = (uintptr_t)vm_base;
    if (a < base || a - base >= ((uint64_t)WT_PAGES << WT_SHIFT)) return;
    s_probe[(a - base) >> WT_SHIFT] = 1;
    uint64_t st = 0; rsx_wt_arm((const void*)(a & ~(uintptr_t)(WT_PAGE - 1u)), WT_PAGE, &st);
}
#else
void rsx_wt_probe_page(const void* p) { (void)p; }
#endif
static LONG CALLBACK wt_veh(EXCEPTION_POINTERS* ep)
{
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2 ||
        er->ExceptionInformation[0] != 1 /* write */ || !vm_base)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t a = (uintptr_t)er->ExceptionInformation[1], base = (uintptr_t)vm_base;
    if (a < base || a - base >= ((uint64_t)WT_PAGES << WT_SHIFT)) return EXCEPTION_CONTINUE_SEARCH;
    const uint32_t P = (uint32_t)((a - base) >> WT_SHIFT);
    if (!(s_prot[P] & 2)) return EXCEPTION_CONTINUE_SEARCH;   /* never ours */
    const uint64_t sf0 = ps3_sf_main() ? ps3_sf_tsc() : 0;   /* (freeze-events) a fault taken on main */
#ifdef _WIN32
    if (s_vw_on < 0) vw_init();
    if (s_vw_on && (((uint64_t)(a - base) >= s_vw_lo && (uint64_t)(a - base) < s_vw_hi) || (s_vw_on == 2 && s_probe[P])))
        vw_log(ep, (uint64_t)(a - base));
#endif
    DWORD old = 0;
    if (!VirtualProtect(vm_base + ((size_t)P << WT_SHIFT), WT_PAGE, PAGE_READWRITE, &old))
        return EXCEPTION_CONTINUE_SEARCH;
    if (old != PAGE_READONLY && old != PAGE_READWRITE) {      /* not our protection: put it back */
        DWORD o2; VirtualProtect(vm_base + ((size_t)P << WT_SHIFT), WT_PAGE, old, &o2);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    InterlockedIncrement(&s_ver[P]); WT_BLK_BUMP(P);
    __atomic_fetch_and(&s_prot[P], (char)~1, __ATOMIC_SEQ_CST);
    InterlockedIncrement(&s_faults);
    __atomic_fetch_add(&s_tot_faults, 1u, __ATOMIC_RELAXED);
    if (sf0) ps3_sf_wtfault(ps3_sf_tsc() - sf0);
    /* Hot page: three faults with no more than s_hot_gap frames between
     * them (double-buffered data is written every other frame, a ring of
     * dynamic buffers every third or fourth). */
    const uint32_t f = (uint32_t)s_frame;
    if (s_lastf[P] && f - s_lastf[P] <= s_hot_gap) { if (++s_streak[P] >= 3u) { s_rest[P] = f + WT_REST; s_streak[P] = 0; InterlockedIncrement(&s_rests); } }
    else s_streak[P] = 1;
    s_lastf[P] = f;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void* wt_zalloc(size_t bytes)
{
    return VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static void wt_hook(uint32_t ea, uint32_t len, int end)
{
#ifdef _WIN32
    if (!end && s_vw_on) vw_kernel(ea, len);
#endif
    if (end) rsx_wt_host_io_end(ea, len);
    else     rsx_wt_host_io_begin(ea, len);
}

int rsx_wt_mode(void)
{
    if (__builtin_expect(s_mode >= 0, 1)) return s_mode;
    const char* e = getenv("PS3RECOMP_WTRACK");
    int m = e ? atoi(e) : 1;
    { const char* g = getenv("PS3RECOMP_WTRACK_HOT_GAP"); if (g && *g) { long v = atol(g); s_hot_gap = v < 1 ? 1u : v > 240 ? 240u : (uint32_t)v; } }
    { const char* g = getenv("PS3RECOMP_WTRACK_ARM_MAX"); if (g && *g) { long v = atol(g); s_arm_max = v < 1 ? 0u : v > 65536 ? 65536u : (uint32_t)v; } }
    if (m < 0 || m > 2) m = 1;
    if (m && vm_base) {
        s_ver = (volatile LONG*)wt_zalloc((size_t)WT_PAGES * 4u);
        s_prot = (volatile char*)wt_zalloc(WT_PAGES);
        s_pin = (volatile SHORT*)wt_zalloc((size_t)WT_PAGES * 2u);
        s_lastf = (uint32_t*)wt_zalloc((size_t)WT_PAGES * 4u);
        s_streak = (uint8_t*)wt_zalloc(WT_PAGES);
        s_rest = (uint32_t*)wt_zalloc((size_t)WT_PAGES * 4u);
        if (!s_ver || !s_prot || !s_pin || !s_lastf || !s_streak || !s_rest) m = 0;
        /* First in the chain: ahead of the guest VM's commit-on-access handler,
         * which would otherwise re-commit (and so unprotect) a whole 64 KB. */
        else if (!AddVectoredExceptionHandler(1, wt_veh)) m = 0;
    } else m = 0;
    fprintf(stderr, "[wtrack] page-protection write tracking: %s\n",
            m == 2 ? "SHADOW (track and hash, report misses)" : m ? "on" : "off");
    if (m) __atomic_store_n(&g_rsx_wt_base, (uintptr_t)vm_base, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_mode, m, __ATOMIC_SEQ_CST);
    /* After the mode: a kernel write bracketed through the hook sees it on. */
    if (m) __atomic_store_n(&g_vm_host_io_hook, wt_hook, __ATOMIC_SEQ_CST);
    return m;
}

static inline int wt_range(const void* p, size_t n, uint32_t* p0, uint32_t* p1)
{
    if (!n || !vm_base) return 0;
    const uintptr_t a = (uintptr_t)p, base = (uintptr_t)vm_base;
    if (a < base || a - base + n > ((uint64_t)WT_PAGES << WT_SHIFT)) return 0;
    *p0 = (uint32_t)((a - base) >> WT_SHIFT);
    *p1 = (uint32_t)((a - base + n - 1u) >> WT_SHIFT);
    return 1;
}

int rsx_wt_query(const void* p, size_t n, uint64_t* stamp)
{
    uint32_t p0, p1;
    if (s_mode <= 0 || !wt_range(p, n, &p0, &p1)) return 0;
    uint64_t s = 0;
    for (uint32_t P = p0; P <= p1; P++) {
        if (!(__atomic_load_n(&s_prot[P], __ATOMIC_SEQ_CST) & 1)) return 0;
        s += (uint32_t)__atomic_load_n(&s_ver[P], __ATOMIC_SEQ_CST);
    }
    *stamp += s;
    return 1;
}

int rsx_wt_arm(const void* p, size_t n, uint64_t* stamp)
{
    uint32_t p0, p1;
    if (s_mode <= 0 || !wt_range(p, n, &p0, &p1)) return 0;
    const uint32_t f = (uint32_t)s_frame;
    /* A resting page means the span cannot be clean: protect none of it. */
    for (uint32_t P = p0; P <= p1; P++) if (s_rest[P] > f) return 0;
    int all = 1;
    AcquireSRWLockExclusive(&s_lock);
    if (s_arm_f != f) { s_arm_f = f; s_arm_n = 0; }
    for (uint32_t P = p0; P <= p1; ) {
        if (s_pin[P] || s_rest[P] > f) { all = 0; P++; continue; }
        if (s_prot[P] & 1) { P++; continue; }
        if (s_arm_max && s_arm_n >= s_arm_max) { all = 0; break; }
        /* a run of pages to protect: one call */
        uint32_t Q = P;
        while (Q + 1u <= p1 && !s_pin[Q + 1u] && s_rest[Q + 1u] <= f && !(s_prot[Q + 1u] & 1)) Q++;
        for (uint32_t k = P; k <= Q; k++) __atomic_fetch_or(&s_prot[k], (char)3, __ATOMIC_SEQ_CST);
        DWORD old;
        if (!VirtualProtect(vm_base + ((size_t)P << WT_SHIFT), (size_t)(Q - P + 1u) << WT_SHIFT, PAGE_READONLY, &old)) {
            /* A run over an uncommitted page (or another allocation): page by page. */
            s_arm_n += Q - P + 1u;
            for (uint32_t k = P; k <= Q; k++)
                if (!VirtualProtect(vm_base + ((size_t)k << WT_SHIFT), WT_PAGE, PAGE_READONLY, &old)) {
                    __atomic_fetch_and(&s_prot[k], (char)~1, __ATOMIC_SEQ_CST);
                    all = 0;
                }
        }
        s_arm_n++;
        InterlockedIncrement(&s_arms);
        __atomic_fetch_add(&s_tot_arms, 1u, __ATOMIC_RELAXED);
        P = Q + 1u;
    }
    ReleaseSRWLockExclusive(&s_lock);
    uint64_t s = 0;
    for (uint32_t P = p0; P <= p1; P++) s += (uint32_t)__atomic_load_n(&s_ver[P], __ATOMIC_SEQ_CST);
    *stamp += s;
    return all;
}

void rsx_wt_host_io_begin(uint32_t ea, uint32_t len)
{
    if (s_mode <= 0 || !len) return;
    const uint64_t last = (uint64_t)ea + len - 1u;
    const uint32_t p0 = ea >> WT_SHIFT, p1 = last >> 32 ? WT_PAGES - 1u : (uint32_t)(last >> WT_SHIFT);
    InterlockedIncrement(&s_ios);
    AcquireSRWLockExclusive(&s_lock);
    for (uint32_t P = p0; P <= p1; P++) {
        __atomic_fetch_add(&s_pin[P], (SHORT)1, __ATOMIC_SEQ_CST);
        if (s_prot[P] & 1) {
            DWORD old;
            VirtualProtect(vm_base + ((size_t)P << WT_SHIFT), WT_PAGE, PAGE_READWRITE, &old);
            InterlockedIncrement(&s_ver[P]); WT_BLK_BUMP(P);
            __atomic_fetch_and(&s_prot[P], (char)~1, __ATOMIC_SEQ_CST);
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
}

void rsx_wt_host_io_end(uint32_t ea, uint32_t len)
{
    if (s_mode <= 0 || !len) return;
    const uint64_t last = (uint64_t)ea + len - 1u;
    const uint32_t p0 = ea >> WT_SHIFT, p1 = last >> 32 ? WT_PAGES - 1u : (uint32_t)(last >> WT_SHIFT);
    AcquireSRWLockExclusive(&s_lock);
    for (uint32_t P = p0; P <= p1; P++) {
        InterlockedIncrement(&s_ver[P]); WT_BLK_BUMP(P);       /* the bytes changed under no fault */
        if (s_pin[P] > 0) __atomic_fetch_sub(&s_pin[P], (SHORT)1, __ATOMIC_SEQ_CST);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

void rsx_wt_frame(uint32_t frame)
{
    InterlockedExchange(&s_frame, (LONG)(frame ? frame : 1u));
    /* PS3RECOMP_WTRACK_STATS=1: every 600 frames, what the tracker did. */
    static int stats = -1;
    if (stats < 0) stats = getenv("PS3RECOMP_WTRACK_STATS") ? 1 : 0;
    if (stats && s_mode > 0 && frame % 600u == 0u) {
        fprintf(stderr, "[wtrack] frame %u: %ld write faults, %ld protect calls, %ld pages rested, %ld kernel writes, %ld shadow misses, %ld shadow checks passed\n",
                frame, (long)s_faults, (long)s_arms, (long)s_rests, (long)s_ios, (long)s_misses, (long)s_verified);
        s_faults = s_arms = s_rests = s_ios = s_verified = 0;
    }
}

void rsx_wt_note_verified(void) { InterlockedIncrement(&s_verified); }

void rsx_wt_report_miss(const char* what, const void* p, size_t n)
{
    const long k = InterlockedIncrement(&s_misses);
    static volatile LONG told;
    if (InterlockedIncrement(&told) <= 64)
        fprintf(stderr, "[wtrack] MISSED WRITE #%ld: %s at guest 0x%08X (+%zu bytes) called clean but its bytes changed\n",
                k, what, (unsigned)((const uint8_t*)p - vm_base), n);
}

#else  /* neither Windows nor Linux: no tracking */
volatile uint8_t  g_rsx_wt_owned[1u << 20];
volatile uint32_t g_rsx_wt_dirty[RSX_WT_DIRTY_N];
volatile uint32_t g_rsx_wt_dirty_head;

volatile uint32_t g_rsx_wt_blkgen[1u << (32u - RSX_WT_BLK_SHIFT)];
uintptr_t g_rsx_wt_base;

int  rsx_wt_mode(void) { g_rsx_wt_mode = 0; return 0; }
int  rsx_wt_query(const void* p, size_t n, uint64_t* stamp) { (void)p; (void)n; (void)stamp; return 0; }
int  rsx_wt_arm(const void* p, size_t n, uint64_t* stamp) { (void)p; (void)n; (void)stamp; return 0; }
void rsx_wt_frame(uint32_t frame) { (void)frame; }
void rsx_wt_report_miss(const char* what, const void* p, size_t n) { (void)what; (void)p; (void)n; }
void rsx_wt_note_verified(void) {}
void rsx_wt_host_io_begin(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void rsx_wt_host_io_end(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void rsx_wt_totals(uint64_t* faults, uint64_t* arms) { *faults = 0; *arms = 0; }
void rsx_wt_probe_page(const void* p) { (void)p; }

#endif
