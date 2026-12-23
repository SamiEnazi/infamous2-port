/* Committed-page bitmap: one bit per 64 KB page across the 4 GB guest space
 * (8 KB total). The MFC DMA guard (mfc_ea_range_committed in spu_dma.h) tests
 * these bits instead of calling VirtualQuery per transfer -- the syscall version
 * measured 94 CPU-s in a 50 s run.
 *
 * Storage lives here, in the runtime, because spu_dma.h is a header inlined into
 * whichever TU handles MFC (the runtime's spu_channels.c, or a per-game override
 * of it). It used to be defined in lbp/main.cpp, which made every other port fail
 * to link. Titles whose demand-commit fault handler seeds the bitmap just declare
 * `extern uint8_t g_vm_page_bitmap[65536/8]` and set bits; the guard treats it as
 * a self-healing cache (miss -> one VirtualQuery -> remember), so a port that
 * never seeds it is correct, just slower on first touch per page. */

#include <stdint.h>
#include <stdlib.h>

PS3_MV_DEF(unsigned char, g_vm_page_bitmap, [65536 / 8], )   /* (slim split) the game module's copy once bound: ps3_module_vars.h */

/* Memory the host itself just committed (all of it readable and writable): said here once, when it is handed out, so no
 * job has to ask the system about it in the middle of a frame. VirtualQuery walks the rest of the region to give its size:
 * ~0.6 ms for 256 MB and more once the memory is in use, with the address space locked, a call a 64 KB page -- the freezes
 * of a fast flight (30-85 ms) were the job threads standing in it, page after page of the 121 MB streaming block. Only
 * whole pages count; nothing in the engine takes guest memory back. PS3_VM_PAGES_KNOWN=0: as before. */
void spu_vm_pages_committed(uint32_t ea, uint32_t size)
{
    static int s_on = -1;
    int on = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (on < 0) { const char* e = getenv("PS3_VM_PAGES_KNOWN"); on = !(e && e[0] == '0'); __atomic_store_n(&s_on, on, __ATOMIC_RELAXED); }
    if (!on) return;
    const uint64_t end = (uint64_t)ea + size;
    for (uint64_t p = ((uint64_t)ea + 0xFFFFu) >> 16; ((p + 1) << 16) <= end && p < 65536u; p++)
        __atomic_fetch_or(&g_vm_page_bitmap[p >> 3], (unsigned char)(1u << (p & 7u)), __ATOMIC_RELEASE);
}
