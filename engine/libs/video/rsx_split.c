/*
 * ps3recomp - (rsx-par) the RSX thread's frame on two threads
 * (PS3RECOMP_RSX_SPLIT, default 1; 0 = one thread, as before).
 *
 * Before: one thread walked the GCM FIFO, ran the register dispatcher on every
 * method word and, at every draw, the draw engine (vertex/index fetch,
 * textures, programs, pipeline, the Vulkan backend's recording). The walk and
 * the dispatch were ~20% of it at the city dock (rsx5 profile b3: walker self
 * 7.6%, dispatch ~13%), the engine the rest.
 *
 * Now the thread that drains (the walker, "A") keeps the walk and runs the
 * dispatcher on an instance of its own; the draw engine runs on an exec thread
 * ("B") on the engine's instance (g.rsx in rsx_draw_engine.c), which follows
 * A's state through a single-producer ring:
 *
 *  - A's instance tracks the 64-byte blocks of regs / vp / constants it writes
 *    (rsx_dispatch.dirty). Before every event, the changed ones are copied into
 *    the ring (a block whose bytes are what B already holds is not sent), so at
 *    every point where B runs engine code, B's regs/vp/constants equal A's --
 *    except the two upload windows' own registers (0x0B80.., 0x1F00..), which
 *    nothing but the dispatcher reads.
 *  - Events are A's dispatcher's sink calls (clear, begin, draw arrays, draw
 *    index array, inline array, end, flip), with the scalars the engine reads
 *    (current_primitive, in_begin_end, pair_packets, vp_gen) and the texture /
 *    misc generation counters (A's instance keeps its own; B writes them into
 *    g_rsx_dsp_tex_gen / g_rsx_dsp_misc_gen before each sink call, so the
 *    engine's caches key on the state they were built from). An inline array's
 *    bytes travel in the event and land in g.rsx.inline_data, where the
 *    engine's sink expects them to stay until END.
 *  - Walker actions (cellGcmSys.c: gcm_split_run) are everything the walk
 *    itself did with a word that is guest-visible -- semaphore releases,
 *    back-end labels, SET_REFERENCE fences, reports, user commands, flip
 *    requests and FIFO flip words, the 2D / memory-copy subchannels. They run on
 *    B in FIFO order, behind the draws before them, so the guest sees a label,
 *    a fence or a flip exactly when everything before it has been executed, as
 *    before.
 *  - A waits for B (rsx_split_wait_labels) before it reads a label for a
 *    semaphore acquire -- only as far as the last queued action, which may be
 *    the release it waits for -- and for everything (rsx_split_sync) at the end
 *    of a drain, so the GET pointer, the fence publication, the ring recycle,
 *    the present, the window pump and every other caller between drains see a
 *    quiet engine, as before.
 *
 * Ownership: the full dispatcher state lives in one instance at a time. A
 * drain that cannot take the split path (a FIFO diagnostic, lean state off,
 * the old live renderer) first gives it back (rsx_split_release: everything
 * queued has run, the whole struct copied over), so the old path continues
 * exactly where the split one stopped; the next split drain takes it again.
 */
#include "rsx_split.h"
#include "rsx_dispatch.h"
#include "pc_draws.h"   /* (pc_draws) the draws the engine holds back */
#include "rsx_tc.h"
#include "../../include/ps3emu/ps3_pcr.h"   /* (native/gfx) pcr_imm */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* rsx_draw_engine.c */
rsx_dispatch* rsx_draw_engine_dsp(void);
int rsx_draw_engine_ready(void);
void rsx_pcr_exec_list(rsx_dispatch* e, u32 id);   /* (pcr) rsx_pcr_lists.c */

void (*g_rsx_drain_end_hook)(void);   /* rsx_split.h */

#if defined(_WIN32) || defined(__linux__)
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#pragma comment(lib, "synchronization.lib")   /* WaitOnAddress / WakeByAddressSingle */
#else   /* Linux (Steam Deck work): the same code through the engine's Win32 layer */
#include "../../runtime/platform/win32_compat.h"
#include "../../runtime/platform/msvc_compat.h"
#include <x86intrin.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/syscall.h>
#endif
#include "../../runtime/platform/host_place.h"
#include "../../include/ps3emu/ps3_ftrace.h"   /* (mainperf) PS3_FT_EXEC_IDLE */
#include "../../include/ps3emu/ps3_hitchcatch.h"   /* (mainperf) rsx_exec in the hitch catcher */
#include "../../include/ps3emu/ps3_liveab.h"   /* (drawfast) PS3RECOMP_DRAWFAST flips live with PS3_LIVEAB */

_Static_assert(offsetof(rsx_dispatch, vp) == offsetof(rsx_dispatch, regs) + sizeof(u32) * RSX_DSP_NUM_REGS,
               "rsx_split: regs and vp must be one run");
_Static_assert(offsetof(rsx_dispatch, constants) == offsetof(rsx_dispatch, vp) + sizeof(u32) * RSX_DSP_VP_WORDS,
               "rsx_split: vp and constants must be one run");
_Static_assert(RSX_DSP_DIRTY_WORDS < 64, "rsx_split: the summary word");

#define SP_RING  (16u << 20)     /* bytes; a power of two */
#define SP_PUB   (16u << 10)     /* the walker publishes at least every 16 KB (and at every draw's END) */

enum { SP_WRAP = 0, SP_STATE, SP_EVENT, SP_ACT, SP_LIMIT, SP_NATIVE };   /* SP_NATIVE: (pcr) a native draw list (rsx_pcr_lists.c) */
enum { EV_CLEAR = 1, EV_BEGIN, EV_END, EV_ARRAYS, EV_INDEX, EV_INLINE, EV_FLIP };

typedef struct { u16 type, kind; u32 size; } sp_hdr;            /* size: the whole record, 8-aligned */
typedef struct { sp_hdr h; u32 n, pad; } sp_state;              /* then n sp_blk */
typedef struct { u32 id, pad; u8 b[RSX_DSP_BLK_BYTES]; } sp_blk;
typedef struct { u32 current_primitive, in_begin_end, pair_packets, vp_gen, tgen, mgen, const_gen, pad; } sp_scal;   /* const_gen: (merge) rsx-vtx's PS3RECOMP_VK_CONST_REUSE */
typedef struct { sp_hdr h; u32 a, b; sp_scal s; u64 dg; } sp_event_rec; /* EV_INLINE: then a bytes; dg: (track C) PS3_RSX_DIGEST=check, the walker's state hash at END (0 = none) */
typedef struct { sp_hdr h; u32 a, b, c, pad; } sp_act_rec;      /* SP_ACT, SP_LIMIT */

static struct {
    int inited, failed, owner;   /* owner 1: the walker's instance holds the state */
    rsx_dispatch* a;             /* the walker's instance */
    u8* ring;
    u8* sent;                    /* what the engine's instance holds (RSX_DSP_BLK_COUNT blocks) */
    HANDLE thread;
    u64 wl, rc, pub;             /* walker: write position, last seen consumed position, last published */
    u64 label_pos;               /* walker: the end of the last queued action */
    u32 tgen, mgen;              /* the walker's instance's generation counters */
    u64 ticks_us;                /* rdtsc ticks per microsecond */
    /* PS3RECOMP_RSX_SPLIT_STATS: per report, walker side */
    u64 n_rec, n_blk, n_same, n_wait, wait_ticks, n_full, n_wake, n_drain;
    unsigned long long t_report;
} s_sp;
static u64 s_sp_dirty[RSX_DSP_DIRTY_WORDS + 1];
/* (S3, budget) PS3RECOMP_RSX_WALKER_MASK (default on; PS3RECOMP_DRAWFAST bit 1024 in the in-run A/B): the delta
 * engine's register groups (rsx_draw_delta.inc, s_dl_rg) of every register whose value changed, found here where the
 * walker compares each written block with what the engine's instance holds anyway (sp_flush_state), and handed over
 * with each END (sp_event_rec.b, bit 31 = a mask). The exec thread then neither marks the blocks it applies nor
 * diffs them against its snapshot at the draw (dl_scan: ~3.4% of its time at m08). */
const u8* rsx_draw_engine_dl_groups(const u8** blocks);   /* rsx_draw_delta.inc: per register / per block, NULL before init */
static const u8* s_sp_grp;                 /* walker: the register group map */
static const u8* s_sp_grpb;                /* ... per 64-byte block */
static u32 s_sp_gacc;                      /* walker: the groups changed since the last END */
volatile u32 g_rsx_split_wmask;            /* exec thread: groups handed over since the delta engine took them */
volatile u32 g_rsx_split_wend;             /* exec thread: 1 while an END from the ring runs (its mask is in) */
int g_rsx_wm_verify;                       /* PS3RECOMP_RSX_WALKER_MASK_VERIFY=1 (read by the engine's dl_init): the
                                              exec thread diffs too and checks its groups are in the walker's */
/* (track C) PS3_RSX_LBLWAIT: per word of the label window (label base + 0..0xFFFF) the
 * ring position at the end of the last queued action that writes it, and the end of the
 * last action whose target the walker cannot name (a 2D / memory-copy word, a flip).
 * An acquire waits for the exec thread only up to those two positions. */
#define SP_LBL_WORDS (0x10000u >> 2)
static u64 s_sp_lbl[SP_LBL_WORDS];
static u64 s_sp_lbl_any;
u32 gcm_label_base(void);   /* cellGcmSys.c: the label window's guest address */
static __declspec(align(64)) volatile LONG64 s_sp_w;     /* published write position (walker) */
static __declspec(align(64)) volatile LONG64 s_sp_r;     /* consumed position (exec thread) */
static __declspec(align(64)) volatile LONG   s_sp_bsleep; /* the exec thread is (about to be) asleep */
static __declspec(align(64)) volatile LONG   s_sp_await;  /* the walker waits for s_sp_r */
/* (track C) PS3_RSX_SPWAKE: the position the waiting walker needs s_sp_r to reach (written
 * before s_sp_await is raised); 0 = wake at every END as before */
static __declspec(align(64)) volatile LONG64 s_sp_await_tgt;
static int s_sp_wake_tgt = -1;
/* (mainperf) PS3RECOMP_RSX_SPLIT_STATS=1: the exec thread's time by what it did, rdtsc ticks
 * (0 spin idle, 1 asleep, 2 state blocks, 3 END = the draw, 4 other events, 5 actions/limits) */
static volatile u64 s_sp_bt[8];   /* (gfx2) + 6 native lists, 7 flips (5: other actions / limits) */
static int s_sp_bt_on = -1;

extern u32 g_rsx_dsp_tex_gen, g_rsx_dsp_misc_gen;
extern void (*g_rsx_dsp_limit_hook)(int what, u32 n);

static int sp_switch(void)
{
    static int on = -1;
    /* (next) default OFF: the critic measured it a net loss (semaphore stalls, sync points); =1 opts in.
     * (track C) PS3RECOMP_RSX_SPLIT wins when set; else PS3_RSX_SPLIT (rsx_tc.c's table). */
    if (on < 0) { const char* e = getenv("PS3RECOMP_RSX_SPLIT"); on = (e && *e) ? (*e != '0') : rsx_tc(TC_SPLIT); }
    return on;
}

static inline u64 sp_load_r(void) { return (u64)__atomic_load_n(&s_sp_r, __ATOMIC_ACQUIRE); }


#ifdef _WIN32
/* ---- (rsx-par2) PS3_STALL_MS: the RSX side's threads -------------------------
 * Each thread that matters registers itself (rsx_diag_thread_here) and marks
 * its long waits (rsx_diag_wait). The stall thread then prints, per thread,
 * the marked wait and its age, the host RIP and the first return addresses on
 * its stack that fall in the exe's code (exe+offset, resolved offline with the
 * PDB). The target is suspended only for the register read and an 8 KB stack
 * copy: nothing that takes a lock or allocates runs while it is stopped. */
static const char* const s_diag_name[RSX_DIAG_N] = { "walker", "rsx_exec", "rsx_vk_record" };
static struct { HANDLE h; DWORD tid; const char* volatile what; volatile ULONGLONG since; } s_diag[RSX_DIAG_N];
static __declspec(thread) int t_diag_who = -1;
int (*g_rsx_diag_backend)(char* buf, int size);   /* rsx_split.h */

void rsx_diag_thread_here(int who)
{
    if (who < 0 || who >= RSX_DIAG_N || s_diag[who].h) { if (who >= 0 && who < RSX_DIAG_N) t_diag_who = who; return; }
    HANDLE h = NULL;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
        s_diag[who].tid = GetCurrentThreadId();
        __atomic_store_n(&s_diag[who].h, h, __ATOMIC_RELEASE);
    }
    t_diag_who = who;
}
void rsx_diag_wait(const char* what)
{
    const int who = t_diag_who;
    if (who < 0) return;
    if (what) s_diag[who].since = GetTickCount64();
    __atomic_store_n(&s_diag[who].what, what, __ATOMIC_RELEASE);
}

static uintptr_t s_exe_lo, s_exe_hi, s_exe_base;
static void diag_exe_range(void)
{
    if (s_exe_hi) return;
    const u8* b = (const u8*)GetModuleHandleA(NULL);
    if (!b) return;
    const IMAGE_DOS_HEADER* d = (const IMAGE_DOS_HEADER*)(const void*)b;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(const void*)(b + d->e_lfanew);
    const IMAGE_SECTION_HEADER* sh = IMAGE_FIRST_SECTION(nt);
    uintptr_t lo = ~(uintptr_t)0, hi = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (sh[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            const uintptr_t a = (uintptr_t)b + sh[i].VirtualAddress;
            if (a < lo) lo = a;
            if (a + sh[i].Misc.VirtualSize > hi) hi = a + sh[i].Misc.VirtualSize;
        }
    s_exe_base = (uintptr_t)b; s_exe_lo = lo; s_exe_hi = hi;
}
static int diag_addr(char* buf, int size, uintptr_t a)
{
    if (a >= s_exe_lo && a < s_exe_hi) return snprintf(buf, (size_t)size, "exe+%llX", (unsigned long long)(a - s_exe_base));
    HMODULE m = NULL; char nm[64] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)a, &m) && m) {
        char path[MAX_PATH];
        if (GetModuleFileNameA(m, path, sizeof path)) { const char* s = strrchr(path, '\\'); snprintf(nm, sizeof nm, "%s", s ? s + 1 : path); }
    }
    return snprintf(buf, (size_t)size, "%s+%llX", nm, (unsigned long long)(a - (uintptr_t)m));
}

int rsx_stall_snapshot(char* buf, int size)
{
    if (size < 256) return 0;
    diag_exe_range();
    static uint64_t stk[1024];
    int k = snprintf(buf, (size_t)size, "split: %s owner=%d wl=%llu pub=%llu w=%llu r=%llu rc=%llu label_pos=%llu bsleep=%ld await=%ld;",
                     s_sp.inited ? "on" : "off", s_sp.owner, (unsigned long long)s_sp.wl, (unsigned long long)s_sp.pub,
                     (unsigned long long)s_sp_w, (unsigned long long)s_sp_r, (unsigned long long)s_sp.rc,
                     (unsigned long long)s_sp.label_pos, (long)s_sp_bsleep, (long)s_sp_await);
    if (g_rsx_diag_backend && k < size - 200) k += g_rsx_diag_backend(buf + k, size - k - 100);
    const ULONGLONG now = GetTickCount64();
    for (int who = 0; who < RSX_DIAG_N && k < size - 200; who++) {
        HANDLE h = __atomic_load_n(&s_diag[who].h, __ATOMIC_ACQUIRE);
        if (!h) continue;
        const char* what = __atomic_load_n(&s_diag[who].what, __ATOMIC_ACQUIRE);
        k += snprintf(buf + k, (size_t)(size - k), " %s(tid %lu): wait=%s", s_diag_name[who], (unsigned long)s_diag[who].tid,
                      what ? what : "-");
        if (what) k += snprintf(buf + k, (size_t)(size - k), " for %llu ms", (unsigned long long)(now - s_diag[who].since));
        if (s_diag[who].tid == GetCurrentThreadId()) { k += snprintf(buf + k, (size_t)(size - k), ";"); continue; }
        CONTEXT c; memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        SIZE_T got = 0;
        if (SuspendThread(h) == (DWORD)-1) { k += snprintf(buf + k, (size_t)(size - k), " (no suspend);"); continue; }
        const BOOL ok = GetThreadContext(h, &c);
        if (ok) ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)c.Rsp, stk, sizeof stk, &got);
        ResumeThread(h);
        if (!ok) { k += snprintf(buf + k, (size_t)(size - k), " (no context);"); continue; }
        k += snprintf(buf + k, (size_t)(size - k), " rip=");
        k += diag_addr(buf + k, size - k, (uintptr_t)c.Rip);
        k += snprintf(buf + k, (size_t)(size - k), " stack=");
        int n = 0;
        uintptr_t last = 0;
        for (size_t i = 0; i < got / 8 && n < 8 && k < size - 40; i++) {
            const uintptr_t a = (uintptr_t)stk[i];
            if (a < s_exe_lo || a >= s_exe_hi || a == last) continue;
            last = a;
            k += snprintf(buf + k, (size_t)(size - k), "%s", n ? "<" : "");
            k += diag_addr(buf + k, size - k, a);
            n++;
        }
        k += snprintf(buf + k, (size_t)(size - k), ";");
    }
    return k;
}

#else   /* Linux: no thread suspension / module walk; the diagnostic is off */
int (*g_rsx_diag_backend)(char* buf, int size);
void rsx_diag_thread_here(int who) { (void)who; }
void rsx_diag_wait(const char* what) { (void)what; }
int  rsx_stall_snapshot(char* buf, int size) { (void)buf; (void)size; return 0; }
#endif

/* ---- the walker's side ------------------------------------------------- */

static void sp_publish(void)
{
    if (s_sp.pub == s_sp.wl) return;
    s_sp.pub = s_sp.wl;
    InterlockedExchange64(&s_sp_w, (LONG64)s_sp.wl);    /* full barrier: published before the flag is read */
    if (s_sp_bsleep) { s_sp.n_wake++; WakeByAddressSingle((PVOID)&s_sp_w); }
}

/* Until the exec thread has consumed everything before `target`. */
static void sp_wait_r(u64 target)
{
    u64 r = sp_load_r();
    if (r >= target) { s_sp.rc = r; return; }
    s_sp.n_wait++;
    const uint64_t fw0 = PS3_FT_ON() ? ps3_ft_now() : 0;   /* (jw) PS3_FT_SP_WAIT */
    const u64 fwb = target - r;
    const u64 t0 = __rdtsc(), spin = s_sp.ticks_us * 20u;
    rsx_diag_wait("sp_wait_r: the split ring (rsx_exec runs the queue)");
    for (;;) {
        r = sp_load_r();
        if (r >= target) break;
        if (__rdtsc() - t0 < spin) { _mm_pause(); continue; }
        if (s_sp_wake_tgt < 0) s_sp_wake_tgt = rsx_tc(TC_SPWAKE);
        InterlockedExchange64(&s_sp_await_tgt, s_sp_wake_tgt ? (LONG64)target : 0);
        InterlockedExchange(&s_sp_await, 1);
        r = sp_load_r();
        if (r < target) {
            LONG64 seen = (LONG64)r;
            WaitOnAddress((volatile VOID*)&s_sp_r, &seen, sizeof seen, 4);
        }
        InterlockedExchange(&s_sp_await, 0);
    }
    rsx_diag_wait(NULL);
    if (fw0) ps3_ft_span(PS3_FT_SP_WAIT, 0, 0, fwb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)fwb, fw0, ps3_ft_now());
    { const u64 dt = __rdtsc() - t0;
      s_sp.wait_ticks += dt;
      rsx_tc_count(TCC_WAIT_US, s_sp.ticks_us ? dt / s_sp.ticks_us : 0); }
    s_sp.rc = r;
}

/* Room for a record of `bytes` (header included): its header, size filled in. */
static u8* sp_alloc(u32 bytes)
{
    bytes = (bytes + 7u) & ~7u;
    u64 pos = s_sp.wl;
    const u32 off = (u32)(pos & (SP_RING - 1u));
    const u32 fill = off + bytes > SP_RING ? SP_RING - off : 0u;
    const u64 need = pos + fill + bytes;
    if (need - s_sp.rc > SP_RING) {
        s_sp.rc = sp_load_r();
        if (need - s_sp.rc > SP_RING) { s_sp.n_full++; sp_publish(); sp_wait_r(need - SP_RING); }
    }
    if (fill) {                                   /* the rest of the lap: skipped */
        sp_hdr* f = (sp_hdr*)(s_sp.ring + off);
        f->type = SP_WRAP; f->kind = 0; f->size = fill;
        pos += fill;
        s_sp.wl = pos;
    }
    sp_hdr* h = (sp_hdr*)(s_sp.ring + (pos & (SP_RING - 1u)));
    h->size = bytes;
    return (u8*)h;
}
static void sp_commit(const u8* rec)
{
    s_sp.wl += ((const sp_hdr*)rec)->size;
    s_sp.n_rec++;
    if (s_sp.wl - s_sp.pub >= SP_PUB) sp_publish();
}

static inline int sp_blk_same(const u8* a, const u8* b)
{
    u64 x[8], y[8];
    memcpy(x, a, 64); memcpy(y, b, 64);
    return !((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) |
             (x[4] ^ y[4]) | (x[5] ^ y[5]) | (x[6] ^ y[6]) | (x[7] ^ y[7]));
}

/* (pcr, 2026-11-29) PS3_PC_SPLIT_LISTSYNC (below): from a native list's token to the walker's next draw event,
 * every dirty block is sent, also one whose bytes equal s_sp.sent. s_sp.sent is what the walker last SENT, but the
 * list changed the engine's instance on the draw thread since: the token block's final-state replay sets the
 * walker to the list's values and the command stream then often sets some of them back (a texture unit, the
 * per-object constants, 0x0334 / 0x0354) before the next flush -- the block then equals s_sp.sent and was not sent,
 * so the engine's instance kept the list's values (PS3_PC_SPLIT_LISTCHK: ~28% of the lists began on such a
 * state; Cole's body gone, dark characters). Every block the list wrote is dirty here (the replay names them all). */
static int s_sp_lforce;                   /* walker: a list's token since the last draw event */

/* The blocks written since the last flush whose bytes the engine's instance
 * does not hold yet. */
static void sp_flush_state(void)
{
    if (__builtin_expect(!s_sp_grp, 0)) s_sp_grp = rsx_draw_engine_dl_groups(&s_sp_grpb);   /* (S3) once the engine has it */
    u64 sum = s_sp_dirty[RSX_DSP_DIRTY_WORDS];
    if (!sum) return;
    s_sp_dirty[RSX_DSP_DIRTY_WORDS] = 0;
    u32 nd = 0;
    for (u64 m = sum; m; m &= m - 1u) nd += (u32)__builtin_popcountll(s_sp_dirty[__builtin_ctzll(m)]);
    sp_state* rec = (sp_state*)sp_alloc((u32)(sizeof(sp_state) + (size_t)nd * sizeof(sp_blk)));
    sp_blk* b = (sp_blk*)(rec + 1);
    const u8* cur = (const u8*)s_sp.a->regs;
    u32 n = 0;
    while (sum) {
        const u32 w = (u32)__builtin_ctzll(sum);
        sum &= sum - 1u;
        u64 m = s_sp_dirty[w];
        s_sp_dirty[w] = 0;
        while (m) {
            const u32 id = w * 64u + (u32)__builtin_ctzll(m);
            m &= m - 1u;
            if (id >= RSX_DSP_BLK_COUNT) continue;
            const u8* src = cur + (size_t)id * RSX_DSP_BLK_BYTES;
            u8* have = s_sp.sent + (size_t)id * RSX_DSP_BLK_BYTES;
            if (!s_sp_lforce && sp_blk_same(src, have)) { s_sp.n_same++; continue; }
            if (s_sp_grpb && id < 128u && s_sp_grpb[id]) {   /* (S3) the changed registers' groups (the class: 128 blocks) */
                const u32* x = (const u32*)(const void*)src; const u32* y = (const u32*)(const void*)have;
                const u8* gm = s_sp_grp + (size_t)id * 16u;
                for (u32 i = 0; i < 16u; i++) if (x[i] != y[i]) s_sp_gacc |= gm[i];
            }
            memcpy(have, src, RSX_DSP_BLK_BYTES);
            b[n].id = id; b[n].pad = 0;
            memcpy(b[n].b, src, RSX_DSP_BLK_BYTES);
            n++;
        }
    }
    if (!n) return;                               /* nothing changed: not committed */
    rec->h.type = SP_STATE; rec->h.kind = 0;
    rec->h.size = (u32)(sizeof(sp_state) + (size_t)n * sizeof(sp_blk));
    rec->n = n; rec->pad = 0;
    s_sp.n_blk += n;
    sp_commit((const u8*)rec);
}

static void sp_event(u32 kind, u32 a, u32 b, const u8* data, u32 bytes)
{
    sp_flush_state();
    s_sp_lforce = 0;                  /* (pcr) the state the walker sent is the engine's again */
    sp_event_rec* e = (sp_event_rec*)sp_alloc((u32)sizeof(sp_event_rec) + bytes);
    e->h.type = SP_EVENT; e->h.kind = (u16)kind;
    e->a = a; e->b = b;
    if (kind == EV_END) {                         /* (S3) the groups changed since the last END */
        e->b = s_sp_grp ? (s_sp_gacc | 0x80000000u) : 0u;
        s_sp_gacc = 0;
    }
    const rsx_dispatch* r = s_sp.a;
    e->s.current_primitive = r->current_primitive;
    e->s.in_begin_end = (u32)r->in_begin_end;
    e->s.pair_packets = r->pair_packets;
    e->s.vp_gen = r->vp_gen;
    e->s.tgen = s_sp.tgen;
    e->s.mgen = s_sp.mgen;
    e->s.const_gen = r->const_gen; e->s.pad = g_rsx_tc_src;   /* (track C) the draw's source */
    /* (track C) PS3_RSX_DIGEST=check: the walker's state as the engine must see it at this END */
    e->dg = (kind == EV_END && rsx_tc_digest_mode() == 2) ? ((rsx_tc_state_hash(r) ^ rsx_tc_pair_hash(1)) | 1u) : 0u;
    if (bytes) memcpy(e + 1, data, bytes);
    sp_commit((const u8*)e);
    if (kind == EV_END || kind == EV_CLEAR || kind == EV_FLIP) sp_publish();   /* one draw's worth at a time */
}

/* The walker's instance's sinks: the engine's, as events. */
static void rec_clear(void* u, const rsx_dispatch* r, u32 mask) { (void)u; (void)r; sp_event(EV_CLEAR, mask, 0, NULL, 0); }
static void rec_begin(void* u, const rsx_dispatch* r, u32 prim) { (void)u; (void)r; rsx_tc_pair_reset(1); sp_event(EV_BEGIN, prim, 0, NULL, 0); }
static void rec_end(void* u, const rsx_dispatch* r) { (void)u; (void)r; sp_event(EV_END, 0, 0, NULL, 0); }
static void rec_arrays(void* u, const rsx_dispatch* r, u32 first, u32 count) { (void)u; (void)r; rsx_tc_pair_note(1, 1, first, count); sp_event(EV_ARRAYS, first, count, NULL, 0); }
static void rec_index(void* u, const rsx_dispatch* r, u32 first, u32 count) { (void)u; (void)r; rsx_tc_pair_note(1, 2, first, count); sp_event(EV_INDEX, first, count, NULL, 0); }
static void rec_inline(void* u, const rsx_dispatch* r, const u8* data, u32 bytes)
{
    (void)u; (void)r;
    if (bytes > RSX_DSP_INLINE_MAX_BYTES) bytes = RSX_DSP_INLINE_MAX_BYTES;   /* cannot happen: the dispatcher's cap */
    rsx_tc_pair_note(1, 3, bytes, 0);
    sp_event(EV_INLINE, bytes, 0, data, bytes);
}
static void rec_flip(void* u, const rsx_dispatch* r, u32 arg) { (void)u; (void)r; sp_event(EV_FLIP, arg, 0, NULL, 0); }
static void rec_limit(int what, u32 n)
{
    sp_act_rec* a = (sp_act_rec*)sp_alloc((u32)sizeof(sp_act_rec));
    a->h.type = SP_LIMIT; a->h.kind = 0;
    a->a = (u32)what; a->b = n; a->c = 0; a->pad = 0;
    sp_commit((const u8*)a);
}

/* ---- the exec thread ---------------------------------------------------- */

static int s_sp_wm_on = -1;
int rsx_split_wmask_on(void)              /* (S3) read on the exec thread only */
{
    const int lab = g_ps3_lab[PS3_LAB_DRAWFAST];
    if (__builtin_expect(lab >= 0, 0)) return (lab & 1024) != 0;
    if (__builtin_expect(s_sp_wm_on < 0, 0)) { const char* e = getenv("PS3RECOMP_RSX_WALKER_MASK"); s_sp_wm_on = !(e && *e == '0'); }
    return s_sp_wm_on;
}

/* (pcr, 2026-11-29) PS3_PC_SPLIT_LISTSYNC (default 1; 0 = as before): native lists and the walker's mask.
 * With the mask (S3) the blocks from the ring were not marked dirty here: the groups they change arrive with the
 * next END from the ring, and the delta engine trusts that mask instead of diffing. A native list's draws run
 * between ENDs and diff (dl_scan) only the blocks marked dirty, so the walker's state between two lists back to
 * back (no END of the ring between them) reached the second list unmarked: its first draw took the first list's
 * render state / programs as unchanged (Cole's body gone in stretches, dark characters with black stripes in the
 * boat cutscene; any PS3 draw between the lists hid it). Now the blocks are marked while lists are on, and the
 * first END from the ring after a list diffs too (the mask is relative to what the walker sent, not to the list's
 * last draw, so a register the list set back after its last draw is not in it). */
static int s_sp_lsync = -1;
static int s_sp_list_ran;                 /* exec thread: a native list ran since the last END from the ring */
static inline int sp_lsync_on(void)
{
    if (__builtin_expect(s_sp_lsync < 0, 0)) {
        extern int rsx_pcr_lists_on(void);
        const char* v = getenv("PS3_PC_SPLIT_LISTSYNC");
        s_sp_lsync = !(v && *v == '0') && rsx_pcr_lists_on();
        fprintf(stderr, "[rsx split] native lists and the walker's mask (PS3_PC_SPLIT_LISTSYNC): %s\n",
                s_sp_lsync ? "ring blocks marked, the first END after a list diffs" : "off (as before)");
    }
    return s_sp_lsync;
}

/* (pcr, 2026-11-29) PS3_PC_SPLIT_LISTCHK=<n> (debug, default off): every n-th list token carries the walker's whole
 * register / vp / constant run; the exec thread compares it with its own instance just before the list runs and
 * logs the words that differ ([split-listchk]). The upload windows' own registers are left out (only the
 * dispatcher reads them). */
static int s_sp_lchk = -1;
static u64 s_lchk_n[3];                   /* checked, with a difference, words different */
static void sp_listchk(const rsx_dispatch* e, const u8* w, u32 id)
{
    const u32* a = (const u32*)(const void*)w;
    const u32* b = e->regs;
    const u32 nw = (u32)(RSX_DSP_BLK_COUNT * RSX_DSP_BLK_BYTES / 4u);
    u32 nd = 0, shown = 0;
    char buf[1024]; int bp = 0;
    for (u32 i = 0; i < nw; i++) {
        if (a[i] == b[i]) continue;
        const u32 m = i * 4u;
        if (i < RSX_DSP_NUM_REGS && ((m >= 0x0B80u && m < 0x0C00u) || (m >= 0x1EFCu && m < 0x1F80u) ||
                                     m == 0x1808u || m == 0x1824u || m == 0x1814u || m == 0x1818u)) continue;
        nd++;
        if (shown < 12u && bp < (int)sizeof buf - 80) {
            if (i < RSX_DSP_NUM_REGS) bp += snprintf(buf + bp, sizeof buf - (size_t)bp, " reg %04X w %08X e %08X", m, a[i], b[i]);
            else if (i < RSX_DSP_BLK_CONST0 * 16u) bp += snprintf(buf + bp, sizeof buf - (size_t)bp, " vp[%u] w %08X e %08X", i - RSX_DSP_NUM_REGS, a[i], b[i]);
            else bp += snprintf(buf + bp, sizeof buf - (size_t)bp, " c%u.%u w %08X e %08X", (i - RSX_DSP_BLK_CONST0 * 16u) / 4u, (i - RSX_DSP_BLK_CONST0 * 16u) & 3u, a[i], b[i]);
            shown++;
        }
    }
    s_lchk_n[0]++;
    if (nd) {
        s_lchk_n[1]++; s_lchk_n[2] += nd;
        if (s_lchk_n[1] <= 200u || !(s_lchk_n[1] & 1023u))
            fprintf(stderr, "[split-listchk] list %u: %u words differ (walker w, engine e):%s\n", id, nd, buf);
    }
    if (!(s_lchk_n[0] & 4095u))
        fprintf(stderr, "[split-listchk] %llu lists checked, %llu with a difference, %llu words\n",
                (unsigned long long)s_lchk_n[0], (unsigned long long)s_lchk_n[1], (unsigned long long)s_lchk_n[2]);
}

/* (pc_draws) labels only (NV406E release, NV4097 0x1D6C..0x1D74: a word the game's CPU side reads) */
static inline int sp_act_ends_batch(const sp_act_rec* r)
{
    const u32 m = r->a & 0x1FFCu;
    return r->h.kind != RSX_SPLIT_ACT_SEMA && !(r->h.kind == RSX_SPLIT_ACT_WORD && !(r->a >> 13) && m >= 0x1D6Cu && m <= 0x1D74u);
}
static void sp_exec(const u8* p, rsx_dispatch* e)
{
    const sp_hdr* h = (const sp_hdr*)p;
    switch (h->type) {
    case SP_WRAP: break;
    case SP_STATE: {
        const sp_state* r = (const sp_state*)p;
        const sp_blk* b = (const sp_blk*)(r + 1);
        u8* base = (u8*)e->regs;
        u64* const d = (rsx_split_wmask_on() && !g_rsx_wm_verify && !sp_lsync_on()) ? NULL : e->dirty;   /* (rnd1) PS3RECOMP_ENG_DELTA: the engine's instance tracks them too; (S3) not with the walker's mask, (pcr) unless lists run */
        for (u32 i = 0; i < r->n; i++) {
            const u32 id = b[i].id;
            memcpy(base + (size_t)id * RSX_DSP_BLK_BYTES, b[i].b, RSX_DSP_BLK_BYTES);
            if (d) { d[id >> 6] |= 1ull << (id & 63u); d[RSX_DSP_DIRTY_WORDS] |= 1ull << (id >> 6); }
        }
        break; }
    case SP_EVENT: {
        const sp_event_rec* r = (const sp_event_rec*)p;
        e->current_primitive = r->s.current_primitive;
        e->in_begin_end = (int)r->s.in_begin_end;
        e->pair_packets = r->s.pair_packets;
        e->vp_gen = r->s.vp_gen;
        e->const_gen = r->s.const_gen;   /* the walker's instance bumped it (constants arrive as blocks) */
        g_rsx_dsp_tex_gen = r->s.tgen;
        g_rsx_dsp_misc_gen = r->s.mgen;
        const rsx_dispatch_sink* k = &e->sink;
        switch (h->kind) {
        case EV_CLEAR:  if (k->clear) k->clear(k->user, e, r->a); break;
        case EV_BEGIN:  if (k->begin) k->begin(k->user, e, r->a); break;
        case EV_END:    g_rsx_tc_ref = r->dg; g_rsx_tc_src_exec = r->s.pad;
                        if (r->b >> 31) { g_rsx_split_wmask |= r->b & 0x7FFFFFFFu; g_rsx_split_wend = !s_sp_list_ran; }   /* (S3); (pcr) after a list: the diff */
                        s_sp_list_ran = 0;
                        if (k->end) k->end(k->user, e);
                        g_rsx_split_wend = 0;
                        g_rsx_tc_ref = 0; g_rsx_tc_src_exec = ~0u; break;
        case EV_ARRAYS: if (k->draw_arrays) k->draw_arrays(k->user, e, r->a, r->b); break;
        case EV_INDEX:  if (k->draw_index_array) k->draw_index_array(k->user, e, r->a, r->b); break;
        case EV_INLINE: {
            /* where the dispatcher keeps it: the engine's sink holds the pointer until END */
            const u32 n = r->a <= RSX_DSP_INLINE_MAX_BYTES ? r->a : RSX_DSP_INLINE_MAX_BYTES;
            memcpy(e->inline_data, r + 1, n);
            if (k->inline_array) k->inline_array(k->user, e, e->inline_data, n);
            break; }
        case EV_FLIP:   if (k->flip) k->flip(k->user, e, r->a); break;
        default: break;
        }
        break; }
    case SP_ACT: {
        const sp_act_rec* r = (const sp_act_rec*)p;
        {   /* (sortstat) the walker actions run between draws, by kind (rsx_draw_sortstat.inc: a sort must not cross them) */
            extern unsigned g_sst_act[6];
            const unsigned m = r->a & 0x1FFCu;
            g_sst_act[h->kind == RSX_SPLIT_ACT_SEMA ? 0 : h->kind == RSX_SPLIT_ACT_FLIP ? 4
                      : (m >= 0x1D6Cu && m <= 0x1D74u) ? 1 : m == 0x1800u ? 2 : (r->a >> 13) ? 5 : 3]++;
        }
        gcm_split_run(h->kind, r->a, r->b, r->c);
        break; }
    case SP_LIMIT: {
        const sp_act_rec* r = (const sp_act_rec*)p;
        if (g_rsx_dsp_limit_hook) g_rsx_dsp_limit_hook((int)r->a, r->b);
        break; }
    case SP_NATIVE: {   /* (pcr) the walker's scalars as an event sets them, then the list */
        const sp_event_rec* r = (const sp_event_rec*)p;
        if (h->kind == 1) sp_listchk(e, (const u8*)(r + 1), r->a);   /* PS3_PC_SPLIT_LISTCHK: the walker's state follows */
        e->current_primitive = r->s.current_primitive; e->in_begin_end = (int)r->s.in_begin_end;
        e->pair_packets = r->s.pair_packets; e->vp_gen = r->s.vp_gen; e->const_gen = r->s.const_gen;
        g_rsx_dsp_tex_gen = r->s.tgen; g_rsx_dsp_misc_gen = r->s.mgen;
        if (sp_lsync_on()) s_sp_list_ran = 1;
        rsx_pcr_exec_list(e, r->a);
        break; }
    default: break;
    }
}

/* (drawfast) PS3RECOMP_DRAWFAST_AB="<maskA>|<maskB>[;<frames>]" (bench only, default off): an A/B inside one run on
 * this thread -- PS3RECOMP_DRAWFAST (g_ps3_lab, the draw fast-path bits; every one is read on this thread) flips
 * between the two masks every <frames> flips (default 60); each block's first 10 frames are left out. Every 20
 * blocks a [drawfast-ab] line: per arm this thread's busy time (wall minus spin-idle and asleep) per draw and per
 * frame, and the frame rate. PS3_LIVEAB does the same on Linux only. */
static struct {
    int on, m[2], arm;
    u32 nfr, cnt, blocks;
    u64 t0, i0, d0, draws;
    u64 wall[2], idle[2], nd[2], nf[2];
    u64 start_tsc;                             /* no block counts before this (the third field: seconds, default 40) */
} s_dfab;
static void dfab_init(void)
{
    const char* e = getenv("PS3RECOMP_DRAWFAST_AB");
    if (!e || !*e) return;
    char* q = NULL;
    s_dfab.m[0] = (int)strtol(e, &q, 0);
    if (!q || *q != '|') return;
    s_dfab.m[1] = (int)strtol(q + 1, &q, 0);
    s_dfab.nfr = (q && *q == ';') ? (u32)strtoul(q + 1, &q, 0) : 60u;
    const double st = (q && *q == ';') ? atof(q + 1) : 40.0;
    s_dfab.start_tsc = __rdtsc() + (u64)(st * 1e6 * (double)(s_sp.ticks_us ? s_sp.ticks_us : 3000u));
    if (s_dfab.nfr < 20u) s_dfab.nfr = 20u;
    s_dfab.on = 1; s_dfab.arm = 0;
    g_ps3_lab[PS3_LAB_DRAWFAST] = s_dfab.m[0];
    fprintf(stderr, "[drawfast-ab] on: PS3RECOMP_DRAWFAST %d | %d, blocks of %u frames\n", s_dfab.m[0], s_dfab.m[1], s_dfab.nfr);
}
static void dfab_frame(void)
{
    if (++s_dfab.cnt == 10u) {                 /* the settle part is over: the block's measurement starts */
        s_dfab.t0 = __rdtsc(); s_dfab.i0 = s_sp_bt[0] + s_sp_bt[1]; s_dfab.d0 = s_dfab.draws;
    }
    if (s_dfab.cnt < s_dfab.nfr) return;
    const int a = s_dfab.arm;
    if (__rdtsc() < s_dfab.start_tsc) { s_dfab.cnt = 0; s_dfab.arm ^= 1; g_ps3_lab[PS3_LAB_DRAWFAST] = s_dfab.m[s_dfab.arm]; return; }
    s_dfab.wall[a] += __rdtsc() - s_dfab.t0; s_dfab.idle[a] += s_sp_bt[0] + s_sp_bt[1] - s_dfab.i0;
    s_dfab.nd[a] += s_dfab.draws - s_dfab.d0; s_dfab.nf[a] += s_dfab.cnt - 10u;
    s_dfab.cnt = 0; s_dfab.arm ^= 1;
    g_ps3_lab[PS3_LAB_DRAWFAST] = s_dfab.m[s_dfab.arm];
    if (++s_dfab.blocks % 20u) return;
    const double tpu = s_sp.ticks_us ? (double)s_sp.ticks_us : 1.0;
    double ns[2], ms[2], fps[2];
    for (int k = 0; k < 2; k++) {
        const double busy = (double)(s_dfab.wall[k] - s_dfab.idle[k]) / tpu;   /* us */
        ns[k] = s_dfab.nd[k] ? busy * 1000.0 / (double)s_dfab.nd[k] : 0.0;
        ms[k] = s_dfab.nf[k] ? busy / 1000.0 / (double)s_dfab.nf[k] : 0.0;
        fps[k] = s_dfab.wall[k] ? (double)s_dfab.nf[k] / ((double)s_dfab.wall[k] / tpu / 1e6) : 0.0;
    }
    fprintf(stderr, "[drawfast-ab] %u blocks: A(%d) busy %.1f ns/draw %.3f ms/frame %.1f fps (%llu frames) | B(%d) busy %.1f ns/draw"
                    " %.3f ms/frame %.1f fps (%llu frames) | B-A %+.1f ns/draw %+.3f ms/frame %+.2f%% fps\n", s_dfab.blocks,
            s_dfab.m[0], ns[0], ms[0], fps[0], (unsigned long long)s_dfab.nf[0], s_dfab.m[1], ns[1], ms[1], fps[1],
            (unsigned long long)s_dfab.nf[1], ns[1] - ns[0], ms[1] - ms[0], fps[0] > 0 ? 100.0 * (fps[1] / fps[0] - 1.0) : 0.0);
}

static DWORD WINAPI sp_exec_thread(LPVOID arg)
{
    (void)arg;
    /* the draw engine's thread: the RSX role (PS3_CPU_PLACE / PS3_HIGHQOS / PS3_PLACE_PRIO) */
    ps3_host_place_self_once(PS3_PLACE_RSX);
    rsx_diag_thread_here(RSX_DIAG_EXEC);       /* (rsx-par2) PS3_STALL_MS sees this thread */
    ps3_hc_thread_begin(PS3_HC_RSX, 1, "rsx_exec", NULL);   /* (mainperf) the hitch catcher samples the draw engine too */
#ifndef _WIN32
    pthread_setname_np(pthread_self(), "rsx_exec");
    fprintf(stderr, "[rsx split] exec thread hosttid %ld\n", (long)syscall(SYS_gettid));
#endif
    rsx_dispatch* e = rsx_draw_engine_dsp();
    /* the walker writes s_sp all the time: what this thread needs of it, once */
    const u8* const ring = s_sp.ring;
    u64 r = (u64)s_sp_r;
    const u64 spin = s_sp.ticks_us * 30u;
    const u64 pcd_wait = s_sp.ticks_us * 10u;   /* (pc_draws) how long an open batch waits for the next record */
    g_pcd_hold = 1;
    s_sp_wake_tgt = rsx_tc(TC_SPWAKE);
    if (s_sp_bt_on < 0) s_sp_bt_on = getenv("PS3RECOMP_RSX_SPLIT_STATS") ? 1 : 0;
    dfab_init();
    const int bt = s_sp_bt_on;                  /* the per-record buckets (two rdtsc a record) */
    const int bti = bt || s_dfab.on;            /* (drawfast) the idle time only: the in-run A/B needs no more */
    int publite;
    { const char* pl = getenv("PS3RECOMP_RSX_PUB_LITE"); publite = !(pl && *pl == '0');
      fprintf(stderr, "[rsx split] per-draw publish: %s (PS3RECOMP_RSX_PUB_LITE)\n",
              publite ? "release store, full barrier only while the walker waits" : "full barrier every draw"); }
    for (;;) {
        u64 w = (u64)__atomic_load_n(&s_sp_w, __ATOMIC_ACQUIRE);
        if (w == r) {                             /* idle: spin a little, then sleep until published */
            const u64 t0 = __rdtsc();
            while (w == r && __rdtsc() - t0 < spin) {
                _mm_pause();
                w = (u64)__atomic_load_n(&s_sp_w, __ATOMIC_ACQUIRE);
            }
            if (bti) s_sp_bt[0] += __rdtsc() - t0;
            const uint64_t fi0 = PS3_FT_ON() ? ps3_ft_now() : 0;   /* (mainperf) idle on the timeline */
            if (w == r) {
                const u64 t1 = bti ? __rdtsc() : 0;
                rsx_diag_wait("idle: no records");
                InterlockedExchange(&s_sp_bsleep, 1);
                w = (u64)__atomic_load_n(&s_sp_w, __ATOMIC_ACQUIRE);
                if (w == r) {
                    LONG64 seen = (LONG64)r;
                    WaitOnAddress((volatile VOID*)&s_sp_w, &seen, sizeof seen, 100);
                }
                InterlockedExchange(&s_sp_bsleep, 0);
                rsx_diag_wait(NULL);
                if (bti) s_sp_bt[1] += __rdtsc() - t1;
                if (fi0) ps3_ft_span(PS3_FT_EXEC_IDLE, 0, 1, 0, fi0, ps3_ft_now());
                continue;
            }
        }
        while (r != w) {
            const u8* p = ring + (r & (SP_RING - 1u));
            const sp_hdr h = *(const sp_hdr*)p;
            const u64 tx = bt ? __rdtsc() : 0;
            /* (pc_draws) a walker action other than a label ends the batch (pc_draws_exec.inc: labels need no record) */
            if (__builtin_expect(g_pcd_n != 0, 0) && (h.type == SP_LIMIT || (h.type == SP_ACT && sp_act_ends_batch((const sp_act_rec*)p))))
                rsx_pcd_flush(PCD_WHY_ACT);
            sp_exec(p, e);
            if (bt) s_sp_bt[h.type == SP_STATE ? 2 : h.type == SP_EVENT ? (h.kind == EV_END ? 3 : 4) : h.type == SP_NATIVE ? 6 :
                             (h.type == SP_ACT && h.kind == RSX_SPLIT_ACT_FLIP) ? 7 : 5] += __rdtsc() - tx;
            r += h.size;
            if (__builtin_expect(s_dfab.on, 0)) {   /* (drawfast) PS3RECOMP_DRAWFAST_AB: draws, and frames by the engine's presents */
                extern volatile u32 g_eng_present_n;
                static u32 seen_present;
                if (h.type == SP_EVENT && h.kind == EV_END) s_dfab.draws++;
                const u32 pn = g_eng_present_n;
                if (pn != seen_present) { seen_present = pn; dfab_frame(); }
            }
            if (h.type == SP_EVENT && h.kind == EV_END) {   /* a draw done: the walker may be waiting on it */
                const int lab_ = g_ps3_lab[PS3_LAB_DRAWFAST];   /* (drawfast) PS3_LIVEAB's PS3RECOMP_DRAWFAST bit 1 */
                if (lab_ >= 0 ? (lab_ & 1) : publite) {
                    /* (drawfast) PS3RECOMP_RSX_PUB_LITE: a plain release store per draw; the full barrier
                     * and the wake only when the walker has said it waits. A flag raised while this store
                     * is still in flight is seen at the next END, or by the full barrier after the batch
                     * (below); the walker's sleep is bounded (4 ms) and re-checks the position. */
                    __atomic_store_n(&s_sp_r, (LONG64)r, __ATOMIC_RELEASE);
                    if (__atomic_load_n(&s_sp_await, __ATOMIC_RELAXED)) {
                        InterlockedExchange64(&s_sp_r, (LONG64)r);
                        if (s_sp_wake_tgt <= 0 || (u64)__atomic_load_n(&s_sp_await_tgt, __ATOMIC_ACQUIRE) <= r) {
                            rsx_tc_count(TCC_WAKES, 1);
                            WakeByAddressSingle((PVOID)&s_sp_r);
                        }
                    }
                } else if (s_sp_wake_tgt > 0) {
                    /* (track C) PS3_RSX_SPWAKE: a full barrier (the walker raises s_sp_await, then
                     * re-reads s_sp_r), and a wake only when its wait is over */
                    InterlockedExchange64(&s_sp_r, (LONG64)r);
                    if (s_sp_await && (u64)__atomic_load_n(&s_sp_await_tgt, __ATOMIC_ACQUIRE) <= r) {
                        rsx_tc_count(TCC_WAKES, 1);
                        WakeByAddressSingle((PVOID)&s_sp_r);
                    }
                } else {
                    __atomic_store_n(&s_sp_r, (LONG64)r, __ATOMIC_RELEASE);
                    if (s_sp_await) { rsx_tc_count(TCC_WAKES, 1); WakeByAddressSingle((PVOID)&s_sp_r); }
                }
            }
        }
        /* (pc_draws) native draws collected and not recorded: the position is not published before they are (the walker
         * may touch the backend once it has caught up). More records right behind: the batch goes on; none for a moment,
         * the walker waiting, or a quarter of the ring held back: recorded now */
        if (__builtin_expect(g_pcd_n != 0, 0)) {
            const u64 t0 = __rdtsc();
            u64 w2 = r;
            while (!__atomic_load_n(&s_sp_await, __ATOMIC_RELAXED) && __rdtsc() - t0 < pcd_wait) {
                w2 = (u64)__atomic_load_n(&s_sp_w, __ATOMIC_ACQUIRE);
                if (w2 != r) break;
                _mm_pause();
            }
            if (bti) s_sp_bt[0] += __rdtsc() - t0;
            if (w2 != r && r - (u64)s_sp_r < SP_RING / 4u) continue;
            rsx_pcd_flush(PCD_WHY_IDLE);
        }
        InterlockedExchange64(&s_sp_r, (LONG64)r);   /* full barrier: before the walker's flag is read */
        if (s_sp_await) { rsx_tc_count(TCC_WAKES, 1); WakeByAddressSingle((PVOID)&s_sp_r); }
    }
    return 0;
}

/* ---- ownership ---------------------------------------------------------- */

/* dst's whole dispatcher state from src, keeping dst's own sinks and hooks */
static void sp_copy_state(rsx_dispatch* dst, const rsx_dispatch* src)
{
    const rsx_dispatch_sink sk = dst->sink;
    u64* const d = dst->dirty;
    u32* const tg = dst->tgen;
    u32* const mg = dst->mgen;
    void (*const lh)(int, u32) = dst->limit_hook;
    memcpy(dst, src, sizeof *dst);
    dst->sink = sk; dst->dirty = d; dst->tgen = tg; dst->mgen = mg; dst->limit_hook = lh;
}

/* the engine's instance -> the walker's (the exec thread is idle) */
static void sp_take(void)
{
    const rsx_dispatch* e = rsx_draw_engine_dsp();
    sp_copy_state(s_sp.a, e);
    memcpy(s_sp.sent, e->regs, (size_t)RSX_DSP_BLK_COUNT * RSX_DSP_BLK_BYTES);
    memset(s_sp_dirty, 0, sizeof s_sp_dirty);
    /* past every value the engine has cached: its first split draw re-derives */
    s_sp.tgen = g_rsx_dsp_tex_gen + 1u;
    s_sp.mgen = g_rsx_dsp_misc_gen + 1u;
    s_sp.owner = 1;
}

/* the walker's instance -> the engine's (everything queued has run) */
static void sp_give(void)
{
    rsx_dispatch* e = rsx_draw_engine_dsp();
    sp_copy_state(e, s_sp.a);
    if (e->dirty) {   /* (rnd1) PS3RECOMP_ENG_DELTA: every block may have changed */
        for (u32 w = 0; w < RSX_DSP_DIRTY_WORDS; w++) e->dirty[w] = ~0ull;
        e->dirty[RSX_DSP_DIRTY_WORDS] = (1ull << RSX_DSP_DIRTY_WORDS) - 1u;
    }
    g_rsx_dsp_tex_gen = s_sp.tgen + 1u;
    g_rsx_dsp_misc_gen = s_sp.mgen + 1u;
    s_sp.owner = 0;
}

static int sp_init(void)
{
    s_sp.a = (rsx_dispatch*)calloc(1, sizeof(rsx_dispatch));
    s_sp.sent = (u8*)malloc((size_t)RSX_DSP_BLK_COUNT * RSX_DSP_BLK_BYTES);
    s_sp.ring = (u8*)VirtualAlloc(NULL, SP_RING, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!s_sp.a || !s_sp.sent || !s_sp.ring) goto fail;
    {   /* the walker's instance: the engine's sinks as events (only those the engine has) */
        const rsx_dispatch* e = rsx_draw_engine_dsp();
        rsx_dispatch_sink sk;
        memset(&sk, 0, sizeof sk);
        if (e->sink.clear)            sk.clear = rec_clear;
        if (e->sink.begin)            sk.begin = rec_begin;
        if (e->sink.end)              sk.end = rec_end;
        if (e->sink.draw_arrays)      sk.draw_arrays = rec_arrays;
        if (e->sink.draw_index_array) sk.draw_index_array = rec_index;
        if (e->sink.inline_array)     sk.inline_array = rec_inline;
        if (e->sink.flip)             sk.flip = rec_flip;
        rsx_dispatch_init(s_sp.a, &sk);
        s_sp.a->dirty = s_sp_dirty;
        s_sp.a->tgen = &s_sp.tgen;
        s_sp.a->mgen = &s_sp.mgen;
        s_sp.a->limit_hook = rec_limit;
    }
    {   /* rdtsc ticks per microsecond: (specs, 2026-12-07) from what the CPU / OS report (host_place.c), no longer
         * timed for 2 ms here -- a preemption in that window made the 20 / 30 us spins up to ~50% off */
        extern double ps3_host_tsc_per_us(void);
        s_sp.ticks_us = (u64)(ps3_host_tsc_per_us() + 0.5);
        if (!s_sp.ticks_us) s_sp.ticks_us = 3000;
    }
    s_sp_w = s_sp_r = 0;
    s_sp.wl = s_sp.rc = s_sp.pub = s_sp.label_pos = 0;
    s_sp.thread = CreateThread(NULL, 0, sp_exec_thread, NULL, 0, NULL);
    if (!s_sp.thread) goto fail;
#ifdef _WIN32
    SetThreadPriority(s_sp.thread, GetThreadPriority(GetCurrentThread()));
    { typedef HRESULT (WINAPI *set_desc_fn)(HANDLE, PCWSTR);
      set_desc_fn sd = (set_desc_fn)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadDescription");
      if (sd) sd(s_sp.thread, L"rsx_exec"); }
    const unsigned long exec_tid = (unsigned long)GetThreadId(s_sp.thread);
#else
    const unsigned long exec_tid = 0;   /* the exec thread logs its own (sp_exec_thread) */
#endif
    s_sp.inited = 1;
    fprintf(stderr, "[rsx split] draw engine on its own thread (hosttid %lu), FIFO walker + dispatch on hosttid %lu, %u MB ring "
                    "(PS3RECOMP_RSX_SPLIT=0 = one thread)\n",
            exec_tid, (unsigned long)GetCurrentThreadId(), SP_RING >> 20);
    return 1;
fail:
    fprintf(stderr, "[rsx split] could not start (memory or thread): one thread, as before\n");
    free(s_sp.a); free(s_sp.sent);
    if (s_sp.ring) VirtualFree(s_sp.ring, 0, MEM_RELEASE);
    s_sp.a = NULL; s_sp.sent = NULL; s_sp.ring = NULL;
    s_sp.failed = 1;
    return 0;
}

/* PS3RECOMP_RSX_SPLIT_STATS=1: every ~5 s, the walker's side of the ring. */
static void sp_stats(void)
{
    static int on = -1;
    if (on < 0) on = getenv("PS3RECOMP_RSX_SPLIT_STATS") ? 1 : 0;
    if (!on) return;
    const unsigned long long now = GetTickCount64();
    if (!s_sp.t_report) { s_sp.t_report = now; return; }
    if (now - s_sp.t_report < 5000) return;
    const double sec = (double)(now - s_sp.t_report) / 1000.0;
    static u64 wl0;
    fprintf(stderr, "[rsx split] per s: %.0f drains, %.0f records, %.1f MB, %.0f blocks sent (%.0f unchanged), "
                    "walker waits %.0f (%.2f ms), ring full %.0f, wakes %.0f\n",
            s_sp.n_drain / sec, s_sp.n_rec / sec, (double)(s_sp.wl - wl0) / 1e6 / sec, s_sp.n_blk / sec, s_sp.n_same / sec,
            s_sp.n_wait / sec, (double)s_sp.wait_ticks / (double)s_sp.ticks_us / 1000.0 / sec,
            s_sp.n_full / sec, s_sp.n_wake / sec);
    {   /* (mainperf) the exec thread's side, ms per s */
        double v[8];
        for (int i = 0; i < 8; i++) { const u64 x = s_sp_bt[i]; s_sp_bt[i] -= x; v[i] = (double)x / (double)s_sp.ticks_us / 1000.0 / sec; }
        fprintf(stderr, "[rsx split] exec ms per s: spin-idle %.1f, asleep %.1f, state blocks %.1f, draws (END) %.1f, "
                        "other events %.1f, actions %.1f (native lists %.1f, flips %.1f, other %.1f)\n", v[0], v[1], v[2], v[3], v[4],
                v[5] + v[6] + v[7], v[6], v[7], v[5]);
    }
    s_sp.n_drain = s_sp.n_rec = s_sp.n_blk = s_sp.n_same = s_sp.n_wait = s_sp.wait_ticks = s_sp.n_full = s_sp.n_wake = 0;
    s_sp.t_report = now;
    wl0 = s_sp.wl;
}

/* ---- the walker's API ---------------------------------------------------- */

int rsx_split_drain_begin(void)
{
    if (!sp_switch() || s_sp.failed || !rsx_draw_engine_ready()) { rsx_split_release(); return 0; }
    if (!s_sp.inited && !sp_init()) return 0;
    if (!s_sp.owner) sp_take();
    s_sp.n_drain++;
    sp_stats();
    return 1;
}

void rsx_split_release(void)
{
    if (!s_sp.owner) return;
    rsx_split_sync();
    sp_give();
}

void rsx_split_burst(u32 method, int incr, const u32* be_words, u32 count)
{
    rsx_dispatch_burst(s_sp.a, method & 0x1FFCu, incr, be_words, count);
}

void rsx_split_method(u32 method, u32 arg)
{
    /* as rsx_draw_engine_method masks it */
    const u32 m = (method >= 0xE000u) ? (method & 0xFFFCu) : (method & 0x1FFCu);
    rsx_dispatch_method(s_sp.a, m, arg);
}

/* (native/gfx) an inline native block (rsx_pcr_lists.c rsx_pcr_inline_run): after its SP_NATIVE record, the walker's own
 * instance takes the block's state too -- what a job-204 list's final-state words do -- so the PS3 words after the
 * block (and the next blocks' tokens) find the registers, constants and index array the block left. Draw methods are
 * not run here (the list draws them on the exec thread); the index array of a PCR_OP_DRAW is. */
static inline int sp_drawish(u32 m)
{
    return m == 0x1808u || m == 0x1814u || m == 0x1818u || m == 0x1824u || m == 0x1D94u || m == 0x1800u;
}
int rsx_pcr_vprog_apply(rsx_dispatch* e, const u32* w, u32 n);   /* rsx_pcr_lists.c */
const pcr_imm* rsx_pcr_imm_at(const u32* w, u32 n);
void rsx_split_apply_ops(const u32* w, u32 n)
{
    rsx_dispatch* a = s_sp.a;
    if (!a) return;
    const u32* end = w + n;
    while (w < end) {
        const u32 h = *w++, op = h >> 24, k = h & 0xFFFFFFu;
        if (w + k > end) break;
        if (op == 1u) {                                   /* PCR_OP_REGS */
            const u32 c = k ? w[0] : 0u;
            for (u32 i = 0; i < c && 2u + 2u * i < k; i++) {
                const u32 m = w[1 + 2 * i] & 0x1FFCu;
                if (!sp_drawish(m)) rsx_dispatch_method(a, m, w[2 + 2 * i]);
            }
        } else if (op == 2u) {                            /* PCR_OP_CONST */
            if (k >= 2u && 2u + 4u * w[1] <= k) {
                const u32 nw = 4u * w[1];
                for (u32 i = 0; i < nw; i++) {
                    if (!(i & 31u)) rsx_dispatch_method(a, 0x1EFCu, w[0] + i / 4u);
                    rsx_dispatch_method(a, 0x1F00u + 4u * (i & 31u), w[2 + i]);
                }
                rsx_dispatch_method(a, 0x1EFCu, w[0]);    /* the load id as one burst leaves it */
            }
        } else if (op == 3u) {                            /* PCR_OP_DRAW: its index array stays set */
            if (k >= 3u) { rsx_dispatch_method(a, 0x181Cu, w[0]); rsx_dispatch_method(a, 0x1820u, w[1]); }
        } else if (op == 6u) {                            /* PCR_OP_VPROG: the walker's program memory too */
            rsx_pcr_vprog_apply(a, w, k);
        } else if (op == 8u) {                            /* PCR_OP_IMM: its attribute words leave current values */
            const pcr_imm* p = rsx_pcr_imm_at(w, k);
            if (p) { const u32* pp = PCR_IMM_PAIRS(p);
                     for (u32 i = 0; i < p->npairs; i++) if (!sp_drawish(pp[2 * i])) rsx_dispatch_method(a, pp[2 * i], pp[2 * i + 1]); }
        } else if (op == 7u) {                            /* PCR_OP_DRAWX: its index array, or the cache invalidates */
            if (k >= 5u && w[2]) {
                if (w[4] != ~0u) { rsx_dispatch_method(a, 0x181Cu, w[3]); rsx_dispatch_method(a, 0x1820u, w[4]); }
                else for (int i = 0; i < 3; i++) rsx_dispatch_method(a, 0x1714u, 0u);
            }
        } else if (op == 0xFFu) break;
        w += k;
    }
}
/* the walker's instance is between a BEGIN and its END (a block met there is replayed as PS3 methods instead) */
int rsx_split_in_begin(void) { return s_sp.a && s_sp.a->in_begin_end; }
/* (native/gfx) the walker's instance: op blocks are applied to it (rsx_pcr_lists.c pcr_ops_walk) */
rsx_dispatch* rsx_split_instance(void) { return s_sp.a; }

/* (track C) PS3_RSX_LBLWAIT: which label an action writes (gcm_split_run's cases) */
static void sp_lbl_note(u32 kind, u32 a)
{
    const u64 end = s_sp.wl;
    const u32 base = gcm_label_base();
    u32 la;
    if (kind == RSX_SPLIT_ACT_SEMA) la = a;                         /* NV406E release: a = the label */
    else if (kind == RSX_SPLIT_ACT_WORD) {
        const u32 subch = a >> 13, m = a & 0x1FFCu;
        if (a == 0xEB00u || a == 0xEB04u || a == 0xE920u || a == 0xE924u || (subch == 7 && m == 0x0B00u)) return;
        if (subch > 1) { s_sp_lbl_any = end; return; }              /* the 2D / memory-copy engines: anywhere */
        if (m != 0x1D70u && m != 0x1D74u) return;                   /* SET_REFERENCE, reports, 0x1D6C: no label */
        /* the back-end / texture-read release (rsx_commands.c): base + (SEMAPHORE_OFFSET & 0xFFFFFF);
         * the walker's instance holds the offset the exec thread will have by then (same order) */
        la = base + (s_sp.a->regs[0x1D6Cu >> 2] & 0x00FFFFFFu);
    } else { s_sp_lbl_any = end; return; }                          /* a flip: say anything */
    const u32 off = la - base;
    if (off < 0x10000u) s_sp_lbl[off >> 2] = end;
    else s_sp_lbl_any = end;
}

void rsx_split_act(u32 kind, u32 a, u32 b, u32 c)
{
    sp_flush_state();                 /* the engine's state is the walker's when the action runs */
    sp_act_rec* r = (sp_act_rec*)sp_alloc((u32)sizeof(sp_act_rec));
    r->h.type = SP_ACT; r->h.kind = (u16)kind;
    r->a = a; r->b = b; r->c = c; r->pad = 0;
    sp_commit((const u8*)r);
    s_sp.label_pos = s_sp.wl;
    sp_lbl_note(kind, a);
}

/* (pcr) PS3_PC_RENDER bit 4: a native draw list's token: the draw thread runs the list where the walk met it */
void rsx_pcr_exec_list(rsx_dispatch* e, u32 id);   /* rsx_pcr_lists.c */
void rsx_split_native(u32 id)
{
    sp_flush_state();                 /* the list runs on the state the walk reached (the pass's) */
    /* with the scalars an event carries: the vertex program the pass just uploaded (vp_gen) above all -- no event
     * of the walker's ran between that upload and this token, so the draw thread still had the old generation and
     * its program memo answered with the old program (the first lists drew with the wrong vertex program) */
    if (__builtin_expect(s_sp_lchk < 0, 0)) { const char* v = getenv("PS3_PC_SPLIT_LISTCHK"); s_sp_lchk = v && *v ? atoi(v) : 0; }
    static u32 s_lchk_k;
    const int chk = s_sp_lchk > 0 && (++s_lchk_k % (u32)s_sp_lchk) == 0;
    const u32 extra = chk ? (u32)(RSX_DSP_BLK_COUNT * RSX_DSP_BLK_BYTES) : 0u;
    sp_event_rec* r = (sp_event_rec*)sp_alloc((u32)sizeof(sp_event_rec) + extra);
    r->h.type = SP_NATIVE; r->h.kind = chk ? 1 : 0;
    if (chk) memcpy(r + 1, s_sp.a->regs, extra);
    r->a = id; r->b = 0;
    const rsx_dispatch* a = s_sp.a;
    r->s.current_primitive = a->current_primitive; r->s.in_begin_end = (u32)a->in_begin_end;
    r->s.pair_packets = a->pair_packets; r->s.vp_gen = a->vp_gen; r->s.tgen = s_sp.tgen; r->s.mgen = s_sp.mgen;
    r->s.const_gen = a->const_gen; r->s.pad = g_rsx_tc_src; r->dg = 0;
    sp_commit((const u8*)r);
    sp_publish();
    if (sp_lsync_on()) s_sp_lforce = 1;   /* the list changes the engine's instance: s_sp.sent is not it until the next event */
}

void rsx_split_wait_labels(void)
{
    if (s_sp.rc >= s_sp.label_pos) return;
    sp_publish();
    sp_wait_r(s_sp.label_pos);
}

/* (track C) before the walker reads label `la` for a semaphore acquire */
void rsx_split_wait_label(u32 la)
{
    rsx_tc_count(TCC_ACQ, 1);
    if (!rsx_tc(TC_LBLWAIT)) {
        if (s_sp.rc >= s_sp.label_pos) return;
        rsx_tc_count(TCC_ACQ_WAIT, 1);
        sp_publish();
        sp_wait_r(s_sp.label_pos);
        return;
    }
    const u32 off = la - gcm_label_base();
    u64 need = s_sp_lbl_any;
    if (off < 0x10000u) { const u64 p = s_sp_lbl[off >> 2]; if (p > need) need = p; }
    else need = s_sp.label_pos;
    if (s_sp.rc < need) s_sp.rc = sp_load_r();
    if (s_sp.rc >= need) {
        if (s_sp.rc < s_sp.label_pos) rsx_tc_count(TCC_ACQ_SKIP, 1);   /* the old rule would have waited */
        return;
    }
    rsx_tc_count(TCC_ACQ_WAIT, 1);
    sp_publish();
    sp_wait_r(need);
}

/* (track C) PS3_RSX_WALKON: has the exec thread run everything queued? */
int rsx_split_idle(void)
{
    if (!s_sp.inited) return 1;
    if (s_sp.rc >= s_sp.wl) return 1;
    s_sp.rc = sp_load_r();
    return s_sp.rc >= s_sp.wl;
}
/* ...and publish what is queued, so it does (the walker is about to poll). */
void rsx_split_publish(void) { if (s_sp.inited) { sp_flush_state(); sp_publish(); } }

void rsx_split_sync(void)
{
    if (!s_sp.inited) return;
    rsx_tc_count(TCC_SYNC, 1);
    sp_flush_state();
    sp_publish();
    sp_wait_r(s_sp.wl);
}

#else   /* neither Windows nor Linux: one thread, as before */
int (*g_rsx_diag_backend)(char* buf, int size);
void rsx_diag_thread_here(int who) { (void)who; }
void rsx_diag_wait(const char* what) { (void)what; }
int  rsx_stall_snapshot(char* buf, int size) { (void)buf; (void)size; return 0; }
int  rsx_split_drain_begin(void) { return 0; }
void rsx_split_release(void) {}
void rsx_split_burst(u32 method, int incr, const u32* be_words, u32 count) { (void)method; (void)incr; (void)be_words; (void)count; }
void rsx_split_method(u32 method, u32 arg) { (void)method; (void)arg; }
void rsx_split_act(u32 kind, u32 a, u32 b, u32 c) { (void)kind; (void)a; (void)b; (void)c; }
void rsx_pcr_exec_list(rsx_dispatch* e, u32 id);
rsx_dispatch* rsx_draw_engine_dsp(void);
void rsx_pcr_exec_list_here(u32 id);
void rsx_split_native(u32 id) { rsx_pcr_exec_list_here(id); }
void rsx_split_apply_ops(const u32* w, u32 n) { (void)w; (void)n; }
int rsx_split_in_begin(void) { return 0; }
rsx_dispatch* rsx_split_instance(void) { return NULL; }
void rsx_split_wait_labels(void) {}
void rsx_split_wait_label(u32 la) { (void)la; }
int  rsx_split_idle(void) { return 1; }
void rsx_split_publish(void) {}
void rsx_split_sync(void) {}
#endif
