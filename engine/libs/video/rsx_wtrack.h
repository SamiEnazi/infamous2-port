/* rsx_wtrack -- page-protection write tracking of guest memory for the draw
 * engine's content caches (textures, resident vertex and index buffers).
 *
 * Each cache entry used to re-hash its guest bytes every frame to learn that
 * they had not changed: ~2 ms of the RSX thread a frame in New Marais, almost
 * all of it cache misses on bytes nobody wrote. Instead the pages under an
 * entry are write-protected when it is hashed; a write to one of them faults
 * once, the handler makes the page writable again and bumps its version, and
 * an entry whose pages are all still protected with the versions it saw is
 * unchanged without reading a byte.
 *
 * The protocol (any thread may write, only the RSX thread arms and queries):
 *   arm:     protect the pages (under s_lock), THEN read their versions, THEN
 *            hash -- a write after the protect faults and bumps a version.
 *   fault:   make the page writable, THEN bump its version, THEN clear its
 *            protected flag -- every unprotect is followed by a bump.
 *   query:   clean = every page still flagged protected and the version sum
 *            equal to the one stored at arm time.
 * Writes the kernel makes (ReadFile / recv into guest memory) do not fault --
 * they fail with ERROR_NOACCESS -- so those paths call rsx_wt_host_io_begin /
 * _end around the call (through g_vm_host_io_hook, set here).
 * Pages written in three frames running rest for 240 frames (not protected):
 * an entry over them is hashed every frame, as before.
 *
 * PS3RECOMP_WTRACK: 0 = off (hash as before), 1 = on (default), 2 = shadow:
 * track AND hash, and report every entry the tracker called clean whose bytes
 * had changed (a missed write) -- the gate for 1. */
#ifndef RSX_WTRACK_H
#define RSX_WTRACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 0 off, 1 on, 2 shadow. Installs the fault handler on first use. */
int  rsx_wt_mode(void);
/* (native/gfx textures) PS3_VRAMWATCH=all: flag + protect the page under p; its writers are logged ([vramwatch]) */
void rsx_wt_probe_page(const void* p);
/* (drawfast) the mode without a call once it is known (the per-draw cache checks ask several times a draw) */
extern int g_rsx_wt_mode;
static inline int rsx_wt_mode_fast(void)
{
    const int m = __atomic_load_n(&g_rsx_wt_mode, __ATOMIC_RELAXED);
    return m >= 0 ? m : rsx_wt_mode();
}
/* (gpuvtx) A generation per 64 KB block of the guest space (index: guest address >> RSX_WT_BLK_SHIFT), bumped
 * after every page version bump inside it (a fault, a kernel write). Still equal to a value read after the
 * block's pages were armed (rsx_wt_arm) = none of them changed since. */
#define RSX_WT_BLK_SHIFT 16u
extern volatile uint32_t g_rsx_wt_blkgen[1u << (32u - RSX_WT_BLK_SHIFT)];
/* (wtblk) The host address of guest 0 once tracking is on (0 before / off). */
extern uintptr_t g_rsx_wt_base;
/* (wtblk) 1 + the sum of the generations of the 64 KB blocks under [p, p+n); 0 = not in the guest space, tracking
 * off, or the sum wrapped. The generations only grow, so an equal sum later = no block changed in between. Read
 * BEFORE an rsx_wt_query that is clean: while the sum stays equal, that query would still be clean with the same
 * stamp (every unprotect and every version bump in a block is followed by its generation bump; until that bump the
 * faulting write has not happened yet). */
static inline uint32_t rsx_wt_blk_sum(const void* p, size_t n)
{
    const uintptr_t b = __atomic_load_n(&g_rsx_wt_base, __ATOMIC_RELAXED), a = (uintptr_t)p;
    if (!b || !n || a < b || (uint64_t)(a - b) + n > (1ull << 32)) return 0;
    uint32_t i = (uint32_t)((a - b) >> RSX_WT_BLK_SHIFT);
    const uint32_t last = (uint32_t)(((uint64_t)(a - b) + n - 1u) >> RSX_WT_BLK_SHIFT);
    uint32_t s = 1;
    for (; i <= last; i++) s += __atomic_load_n(&g_rsx_wt_blkgen[i], __ATOMIC_SEQ_CST);
    return s;
}
/* (M1, 2026-11-28) Renderer-owned pages: the draw engine marks the 4 KB pages of the geometry it owns
 * (g_rsx_wt_owned[page] = 1); every later version bump of such a page (a write fault, a kernel write) is pushed
 * into the dirty ring as page + 1 (any thread). The owner drains it on its own thread (index & (N - 1); more than N
 * behind = overflow: drop everything owned). The top 11 bits of a slot are the lap it was written in: a slot of another
 * lap is still being written. (Until 2026-12-23 a slot that was not 0 counted as written; after an overflow every slot
 * still held an old page, so a writer between its two steps was passed by and its page stayed owned for good.) */
#define RSX_WT_DIRTY_N 65536u
extern volatile uint8_t  g_rsx_wt_owned[1u << 20];
extern volatile uint32_t g_rsx_wt_dirty[RSX_WT_DIRTY_N];
extern volatile uint32_t g_rsx_wt_dirty_head;
#define RSX_WT_DIRTY_LAP(i) (((uint32_t)(i) / RSX_WT_DIRTY_N) << 21)   /* a page + 1 has 21 bits */
/* the owner's thread: entry i, which a writer has reserved: its page + 1; 0 = the writer stalled in the middle of it */
static inline uint32_t rsx_wt_dirty_take(uint32_t i)
{
    volatile uint32_t* slot = &g_rsx_wt_dirty[i & (RSX_WT_DIRTY_N - 1u)];
    for (int spin = 0; spin < 4096; spin++) {
        const uint32_t v = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        if (((v ^ RSX_WT_DIRTY_LAP(i)) >> 21) == 0u && (v & 0x1FFFFFu)) { __atomic_store_n(slot, 0u, __ATOMIC_RELAXED); return v & 0x1FFFFFu; }
#if defined(__x86_64__) || defined(_M_X64)
        __builtin_ia32_pause();
#endif
    }
    return 0;
}
/* Every page of [p, p+n) protected and unwritten: adds their version sum to
 * *stamp and returns 1. Otherwise returns 0. */
int  rsx_wt_query(const void* p, size_t n, uint64_t* stamp);
/* Protect every page of [p, p+n) that may be; adds the version sum read after
 * protecting to *stamp. 1 = every page is protected now. */
int  rsx_wt_arm(const void* p, size_t n, uint64_t* stamp);
/* The presented frame (heuristics: pages that keep faulting rest). */
void rsx_wt_frame(uint32_t frame);
/* Shadow mode found a changed entry the tracker called clean. */
void rsx_wt_report_miss(const char* what, const void* p, size_t n);
/* Shadow mode: an entry called clean whose bytes were indeed unchanged. */
void rsx_wt_note_verified(void);
/* Kernel-side writes into guest memory [ea, ea+len): unprotect and pin the
 * pages before, bump their versions and unpin after. */
void rsx_wt_host_io_begin(uint32_t ea, uint32_t len);
void rsx_wt_host_io_end(uint32_t ea, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif
