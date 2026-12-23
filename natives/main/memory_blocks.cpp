/* Copying blocks of the game's memory. */
#include "game_functions.h"

namespace game {

/* 0x626900 copy(to, from, bytes) -> to. ~1,300 calls a frame, most of them of 16 to 200 bytes. false: blocks that
 * overlap, large ones and pages the engine watches stay with the game's version. */
bool memory_copy(ppu_context* c)
{
    const Addr to = argInt(c, 3), from = argInt(c, 4);
    const uint64_t bytes = c->gpr[5];
    if (bytes > 4096) return false;
    const uint32_t n = (uint32_t)bytes;
    if (__builtin_expect(to - from < n || from - to < n, 0)) return false;
    if (n) {
        const uint32_t first = to >> 12, last = (to + n - 1) >> 12;
        if (__builtin_expect(g_ppu_st_pmap[first] != 1 || g_ppu_st_pmap[last] != 1, 0)) return false;
        uint8_t* d = vm_base + to;
        const uint8_t* s = vm_base + from;
        if (n >= 16) {                                           /* the last block may lie over the one before it */
            const __m128i end = _mm_loadu_si128((const __m128i*)(s + n - 16));
            for (uint32_t k = 0; k + 16 < n; k += 16) _mm_storeu_si128((__m128i*)(d + k), _mm_loadu_si128((const __m128i*)(s + k)));
            _mm_storeu_si128((__m128i*)(d + n - 16), end);
        } else if (n >= 8) {
            uint64_t a, b;
            memcpy(&a, s, 8); memcpy(&b, s + n - 8, 8);
            memcpy(d, &a, 8); memcpy(d + n - 8, &b, 8);
        } else if (n >= 4) {
            uint32_t a, b;
            memcpy(&a, s, 4); memcpy(&b, s + n - 4, 4);
            memcpy(d, &a, 4); memcpy(d + n - 4, &b, 4);
        } else {
            for (uint32_t k = 0; k < n; k++) ((volatile uint8_t*)d)[k] = s[k];
        }
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[first], __ATOMIC_RELAXED) != 1 || __atomic_load_n(&g_ppu_st_pmap[last], __ATOMIC_RELAXED) != 1, 0))
            ppu_store_pm_recheck(to, n);
    }
    returnAddr(c, to);
    return true;
}

}   /* namespace game */
