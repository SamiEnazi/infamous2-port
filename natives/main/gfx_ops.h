/* The model draws' state straight to the PC renderer (native/main4, 2026-12-21): PS3_PC_SUBMIT_OPS.
 *
 * The PC code here computes the GPU state of a draw itself (constant rows, register values). Written as PS3 command
 * words (TRANSFORM_CONSTANT_LOAD packets at the GCM write head, or a setter called through the PPU call layer) the
 * walker had to read them back, swap them and dispatch them, and every packet ended the renderer's current op block.
 * Now they go as ops (ps3_pcr.h: PCR_OP_CONST, PCR_OP_REGS; host order) to the recorder the setters' own hooks use
 * (engine/libs/game/inf2_gfx.c inf2_gfx_ops), in the same order at the same place in the stream. Refused (another GCM
 * context, no room for a marker, PS3_PC_PPU_NATIVE without the bit): the caller writes the PS3 words as before.
 *
 * PS3_PC_SUBMIT_OPS=0: the PS3 words as before (the reference).
 * PS3_PC_SUBMIT_CHECK=1: every hand-over also builds the PS3 words the old way (a scratch copy, not the command
 * buffer), decodes them as the walker would and compares the (method, value) pairs with the ops ([submit] lines,
 * every ~10 s). The renderer applies PCR_OP_CONST / PCR_OP_REGS as it applies the [gfx] setters' own ops. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ps3_pcr.h"

namespace game {

extern int g_submitOps;                                         /* PS3_PC_SUBMIT_OPS (render_submit.cpp) */
extern int g_submitCheck;                                       /* PS3_PC_SUBMIT_CHECK */

/* what the walker would have taken from PS3 words: (method, value) pairs in order; constants as their 0x1EFC pairs */
void submitCheckOps(const uint32_t* ops, uint32_t nops, const uint32_t* ps3, uint32_t nps3);

/* rows (host order, 4 words each) for transform constant slot `slot`, on GCM context gcm. true = handed over */
PC_INLINE bool opsConst(Addr gcm, int32_t slot, const uint32_t* rows, uint32_t nvec)
{
    if (!g_submitOps || nvec == 0 || nvec > 8) return false;
    uint32_t o[3 + 32];
    o[0] = ((uint32_t)PCR_OP_CONST << 24) | (2u + 4u * nvec);
    o[1] = (uint32_t)slot;
    o[2] = nvec;
    memcpy(o + 3, rows, 16u * nvec);
    const uint32_t n = 3u + 4u * nvec;
    if (__builtin_expect(g_submitCheck != 0, 0)) {
        uint32_t p[2 + 32];
        p[0] = ((4u * nvec + 1u) << 18) | 0x1EFCu; p[1] = (uint32_t)slot;
        memcpy(p + 2, rows, 16u * nvec);
        submitCheckOps(o, n, p, 2u + 4u * nvec);
    }
    return inf2_gfx_ops(gcm, o, n, 2u, 2u + 4u * nvec) != 0;
}
/* npairs (method, value) register writes, as one-word setters would write them (header + value each) */
PC_INLINE bool opsRegs(Addr gcm, const uint32_t* pairs, uint32_t npairs)
{
    if (!g_submitOps || npairs == 0 || npairs > 8) return false;
    uint32_t o[2 + 16];
    o[0] = ((uint32_t)PCR_OP_REGS << 24) | (1u + 2u * npairs);
    o[1] = npairs;
    memcpy(o + 2, pairs, 8u * npairs);
    const uint32_t n = 2u + 2u * npairs;
    if (__builtin_expect(g_submitCheck != 0, 0)) {
        uint32_t p[16];
        for (uint32_t i = 0; i < npairs; i++) { p[2 * i] = (1u << 18) | (pairs[2 * i] & 0x1FFCu); p[2 * i + 1] = pairs[2 * i + 1]; }
        submitCheckOps(o, n, p, 2u * npairs);
    }
    return inf2_gfx_ops(gcm, o, n, 1u, 2u * npairs) != 0;
}

}   /* namespace game */
