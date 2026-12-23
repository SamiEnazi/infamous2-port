/* S4c: what its files share (world_managers.cpp, world_traffic.cpp, world_zones.cpp): calls into translated code with a
 * count, halfwords, the cells' list iterator, the check's tallies. */
#pragma once
#include <stdio.h>
#include "s4c.h"
#include "main3_stats.h"
#include "nan_check.h"

namespace game {
namespace {

const uint32_t kToc = 0x009DB730;

__thread uint32_t t_gameCalls;                                    /* calls made into translated code (PS3_PC_MAIN3_STATS) */
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { t_gameCalls++; call(c, Method{code, kToc}, returnAddress); }
PC_INLINE void callMethod(ppu_context* c, Method m, uint32_t returnAddress) { t_gameCalls++; call(c, m, returnAddress); }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void setInt(ppu_context* c, int r, uint32_t v) { c->gpr[r] = (uint64_t)(int64_t)(int32_t)v; }       /* a signed argument (extsw) */
PC_INLINE void setVec(ppu_context* c, int r, Vec v) { _mm_storeu_si128((__m128i*)&c->vr[r], swapWords(_mm_castps_si128(v))); }

/* the iterator of 0x4D9024 / 0x4D9070 over a list of nodes {slot, slot, slot, next}: it starts at the first slot in use */
struct Cursor {
    Addr node; uint32_t at;
    inline __attribute__((always_inline)) void start(Addr head)                              /* 0x4D9024 on the word at head */
    {
        node = load32(head);
        at = 0;
        if (node && !load32(node)) {
            const int32_t x = (int32_t)load32(node + 4);
            const uint32_t sign = (uint32_t)(x >> 31);
            at = 2u - ((sign - (sign ^ (uint32_t)x)) >> 31);        /* (x == 0 ? 2 : 1) */
        }
    }
    inline __attribute__((always_inline)) Addr next()                                        /* 0x4D9070 */
    {
        if (!node) return 0;
        const uint32_t i = at++;
        const Addr v = load32(node + 4 * i);
        if ((int32_t)at > 2) { node = load32(node + 0xC); at = 0; }
        return v;
    }
};

}   /* namespace */
}   /* namespace game */
