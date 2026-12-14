/* spu_dm1_diag.h -- (dm1, 2026-11-25; diag builds only, -DDM1_DIAG) counts of the SPU runtime's DMA / channel
 * commands by job module, thread group and kind, and the callers of the out-of-line channel functions by return
 * address. PS3_DM1_COUNT=1 turns the counting on (else one load of a cached flag per hook). Printed by the job
 * runner's stats thread (wws_runner.c, PS3_NATIVE_JOBS_STATS) every period as cumulative counts:
 *   [dm1] <group> <module> k=v ...       (group pool / main / other; module = the job the thread runs, 0 = none)
 *   [dm1ra] <fn> <dso>+0x<off> <count>   (the 48 most frequent return addresses of each hooked function)
 * Analysis: work/bench/dm1/dm1cnt.py. Not part of any release build. */
#ifndef SPU_DM1_DIAG_H
#define SPU_DM1_DIAG_H
#ifdef DM1_DIAG
#include <stdint.h>
enum {
    DK_CMDF_GET, DK_CMDF_PUT, DK_CMDF_SLOW,          /* spu_wrch_cmd_fast: plain GET / PUT done fast; else the generic chain */
    DK_SYNC_GET,                                      /* spu_native_get_sync done */
    DK_W_CMD_FAST, DK_W_PARAM, DK_W_TAGUPD, DK_W_ATOMIC, DK_W_CMD_OTHER, DK_W_OTHERCH,   /* spu_wrch by what it did */
    DK_TAGUPD_FAST,                                   /* spu_wrch_tagupd_fast */
    DK_RDCH,                                          /* spu_rdch (out of line) */
    DK_GETLLAR, DK_PUTLLC_OK, DK_PUTLLC_FAIL, DK_PUTLLUC,
    DK_LIST,                                          /* list commands submitted (mfc_channel_write's MFC_Cmd with bit 2) */
    DK_GETS, DK_GET_BYTES,                            /* every GET that reaches the overlay note (all paths) */
    DK_PUTS, DK_PUT_BYTES,                            /* every PUT through the put hook (all lean paths) */
    DK_COH_TEST,                                      /* spu_coh_is_reserved calls */
    DK_NOTIFY_EXC, DK_NOTIFY, DK_NOTIFY_PPU,          /* coherence notifies (DMA PUT, lock-line, PPU store) */
    DK_LL_LOCK,                                       /* spu_lockline_lock_mask calls */
    DK_OVL_FULL,                                      /* GETs that went to spu_overlay_note_get_full */
    DK_PRC_SLOTS, DK_PRC_VALID,                       /* ppu_resv_clear: PPU slots walked, of them holding a valid reservation */
    DK_NS_CTX, DK_NS_NONNULL, DK_NS_VALID,            /* notify_spus / _except: contexts walked, registered, holding a valid reservation */
    DK_IB, DK_IB_GETPC,                               /* spu_indirect_branch calls; of them the target after a get-PC window (brsl .+4; ai; bi*) */
    DK_N
};
enum { DMF_WRCH, DMF_RDCH, DMF_CMDF, DMF_TAGF, DMF_NOTIFY_PPU, DMF_LLOCK, DMF_IB, DMF_N };   /* DMF_IB: key = module << 20 | target pc */
extern int g_dm1_on;
extern SPU_THREAD_LOCAL int t_dm1_mod;
void dm1_count_slow(int k, uint32_t n);
void dm1_ra_slow(int fn, void* ra);
#define DM1_COUNT(k, n) do { if (__builtin_expect(g_dm1_on > 0, 0)) dm1_count_slow((k), (uint32_t)(n)); } while (0)
#define DM1_RA(fn) do { if (__builtin_expect(g_dm1_on > 0, 0)) dm1_ra_slow((fn), __builtin_return_address(0)); } while (0)
void dm1_print(void);
#else
#define DM1_COUNT(k, n) do { } while (0)
#define DM1_RA(fn) do { } while (0)
#endif
#endif
