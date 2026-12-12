/* inFAMOUS 2: job 220 (jobmod_cbb4b5c85d75_e59f8), the candidate filter 0x9670 natively (agent cq1, 2026-11-25;
 * docs/JOB220_NATIVE.md).
 *
 * 0x9670 (called by the candidate callback 0x41B8, ~12 times a job) runs a small filter program: a list of 32-bit
 * opcodes (0..14) with their operands at r4 for r3 bytes (the operand length of each opcode from the table at LS
 * 0xA160), over a bit stack in r8 (push = r8 * 2 | bit; and / or / not of the top bits; tests of the candidate's flag
 * words, ids, ranges); the result is r3 = (stack != 0) per lane. Its dispatch is `bi $r3` through the jump table at
 * 0x96DC: in the lift every opcode is an indirect branch back to the drain loop and spu_indirect_branch, then the
 * handler fragment, then 0x9730 / 0x96B4 by direct tail calls.
 *
 * Here the same instructions, one for one with the lift's own helpers on full quads (every lane as the SPU computes
 * it), in a C loop; the jump table's entry is read from the local store as the SPU reads it and must be one of the
 * fifteen handlers, else the native declines. The function writes no local store and no channel: the native keeps its
 * registers in locals and commits r3 only (r2, r4..r79 are the ABI's volatile registers; the replay compares the rest).
 * It declines (before anything is written) with an event mask set, an interrupt state saved or a stop request (the
 * lifted dispatch could take an interrupt or stop at each indirect branch), while the job recorder records, and at a
 * program longer than 4096 opcodes.
 *
 * J220_FILTER (default 1; 0 = the lifted 0x9670). J220F_CHECK=1: the native's r3, then the lifted function, r3
 * compared (the lifted result is kept). J220F_STATS=N: a line every N calls. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
void jobmod_cbb4b5c85d75_e59f8_spu_func_00009670(spu_context* ctx);

static int s_mode = -1, s_check;
static unsigned long long s_every = 200000, s_calls, s_ops, s_decl, s_chk, s_bad;
static _Thread_local int t_bypass;

#define LQ(a) spu_ls_read128(ctx, (a))

/* 1 = done (*out = r3), 0 = declined */
static int f9670(spu_context* ctx, u128* out, unsigned* nops)
{
    const u128 R3 = ctx->gpr[3], R4 = ctx->gpr[4], R5 = ctx->gpr[5], R6 = ctx->gpr[6], R7 = ctx->gpr[7], R8 = ctx->gpr[8], r9 = ctx->gpr[9];
    const u128 r16 = spu_ori(R6, 0), r19 = spu_shlqbyi(R5, 0), r13 = spu_shlqbyi(R7, 0), r14 = spu_ori(R8, 0);
    u128 r6 = spu_ori(R3, 0);
    (void)r14;
    const u128 r2a = LQ(r16._u32[0] + 0x0);
    const u128 r15 = spu_rotqbyi(r2a, 4);
    if (r15._u32[0] == 0) { *out = spu_il(0); return 1; }
    if (r6._u32[0] == 0) { *out = spu_il(1); return 1; }
    const u128 r17 = spu_a(R4, r6);
    const u128 r5a = spu_clgt(r17, R4);
    if (r5a._u32[0] == 0) { *out = spu_fsmbi(0x0); return 1; }
    u128 r10 = spu_ori(R4, 0), r8 = spu_fsmbi(0x0);
    const u128 r18 = spu_ila(0x96DC);
    unsigned n = 0;
    for (;;) {
        if (++n > 4096) return 0;
        const u128 L11 = LQ(r10._u32[0] + 0x0);
        const u128 r7 = spu_rotqby(L11, r10);
        const u128 r11 = spu_shli(r7, 2);
        r6 = spu_clgti(r7, 14);
        const u128 r4 = spu_a(r18, r11);
        const u128 L3 = LQ(r18._u32[0] + r11._u32[0]);
        const u128 r3 = spu_rotqby(L3, r4);
        if (r6._u32[0] != 0) { *out = spu_il(0); *nops = n; return 1; }
        u128 r2, r5, r12;
        switch (r3._u32[0] & SPU_LS_MASK & ~3u) {
        case 0x9720: {
            const u128 r21 = spu_rotmi(r8, -1), r22 = spu_ori(r8, -2);
            r8 = spu_and(r22, r21);
            break; }
        case 0x9760: {
            const u128 a = spu_rotmi(r8, -1), b = spu_andi(r8, 1);
            r8 = spu_or(b, a);
            break; }
        case 0x9770: {
            const u128 r24 = spu_nor(r8, r8), r23 = spu_andi(r8, -2), l = spu_andi(r24, 1);
            r8 = spu_or(l, r23);
            break; }
        case 0x9784:
            r8 = spu_a(r8, r8);
            break;
        case 0x9790: {
            const u128 r28 = LQ(r9._u32[0] + 0x30), r27 = spu_ai(r10, 4);
            r5 = spu_a(r8, r8);
            const u128 r26 = LQ(r10._u32[0] + 4u);
            const u128 r25 = spu_rotqbyi(r28, 12);
            r12 = spu_rotqby(r26, r27);
            r2 = spu_andi(r25, 255);
            goto t97B4; }
        case 0x97CC: {
            const u128 r35 = spu_ai(r10, 4), r30 = spu_a(r8, r8);
            const u128 r34 = LQ(r10._u32[0] + 4u);
            const u128 r33 = spu_rotqby(r34, r35), r32 = spu_ceq(r33, r19), r31 = spu_sfi(r32, 0);
            r8 = spu_or(r31, r30);
            break; }
        case 0x97F8: {
            const u128 r72 = LQ(r9._u32[0] + 0x40), r70 = spu_ai(r10, 4), r73 = LQ(r13._u32[0] + 0x10);
            const u128 r62 = spu_a(r8, r8), r69 = LQ(r10._u32[0] + 4u);
            const u128 r71 = spu_and(r72, r73), r68 = spu_rotqby(r69, r70), r67 = spu_rotmi(r71, -8);
            const u128 r66 = spu_and(r67, r68), r65 = spu_ceqi(r66, 0), r64 = spu_nor(r65, r65), r63 = spu_sfi(r64, 0);
            r8 = spu_or(r63, r62);
            break; }
        case 0x9838: {
            const u128 r42 = spu_ai(r10, 4), r37 = spu_a(r8, r8), r41 = LQ(r10._u32[0] + 4u);
            const u128 r40 = spu_rotqby(r41, r42), r39 = spu_ceq(r15, r40), r38 = spu_sfi(r39, 0);
            r8 = spu_or(r38, r37);
            break; }
        case 0x9868: {
            const u128 r50 = spu_ai(r10, 4), r51 = LQ(r16._u32[0] + 0x0), r44 = spu_a(r8, r8), r49 = LQ(r10._u32[0] + 4u);
            const u128 r47 = spu_rotqbyi(r51, 8), r48 = spu_rotqby(r49, r50), r46 = spu_ceq(r47, r48), r45 = spu_sfi(r46, 0);
            r8 = spu_or(r45, r44);
            break; }
        case 0x9898: {
            const u128 r55 = LQ(r13._u32[0] + 0x10), r54 = spu_ai(r10, 4);
            r5 = spu_a(r8, r8);
            const u128 r53 = LQ(r10._u32[0] + 4u);
            r2 = spu_andi(r55, 255);
            r12 = spu_rotqby(r53, r54);
            goto t97B4; }
        case 0x98C8: {
            const u128 r29 = LQ(r14._u32[0] + 0x0), r28 = spu_ai(r10, 4), r27 = LQ(r10._u32[0] + 4u), r25 = spu_ai(r10, 8);
            const u128 r24 = LQ(r10._u32[0] + 8u), r77 = spu_il(0), r75 = spu_a(r8, r8), r26 = spu_shlqbyi(r29, 10);
            const u128 rr12 = spu_rotqby(r27, r28), rr7 = spu_rotqby(r24, r25), r23 = spu_rotmai(r26, -31);
            const u128 r22 = spu_rotqmbii(r26, -2), r21 = spu_fsm(r23), r20 = spu_rotqmbyi(r22, -15), rr3 = spu_shlqbii(r21, 6);
            const u128 rr4 = spu_or(r20, rr3), rr2 = spu_shlqbyi(rr4, 12), rr5 = spu_cgt(rr7, rr2), rr6 = spu_cgt(rr12, rr2);
            const u128 r79 = spu_sfi(rr5, 0), r78 = spu_ceqi(rr6, 0), r76 = spu_selb(r77, r79, r78);
            r8 = spu_or(r76, r75);
            break; }
        case 0x9938: {
            const u128 r47 = LQ(r14._u32[0] + 0x0), r46 = spu_ai(r10, 8), r45 = LQ(r10._u32[0] + 8u), r44 = spu_ai(r10, 4);
            const u128 r43 = LQ(r10._u32[0] + 4u), r33 = spu_il(0), r32 = spu_a(r8, r8), r42 = spu_rotqbyi(r47, 6);
            const u128 r41 = spu_rotqby(r45, r46), r39 = spu_rotqby(r43, r44), r40 = spu_xshw(r42);
            const u128 r38 = spu_cgt(r40, r41), r37 = spu_cgt(r39, r40), r36 = spu_nor(r38, r38), r34 = spu_ceqi(r37, 0);
            const u128 r35 = spu_sfi(r36, 0), l = spu_selb(r33, r35, r34);
            r8 = spu_or(l, r32);
            break; }
        case 0x9990: {
            const u128 r50 = spu_a(r8, r8), r53 = LQ(r13._u32[0] + 0x20), r52 = spu_rotqbyi(r53, 13), r51 = spu_andi(r52, 255);
            r8 = spu_or(r51, r50);
            break; }
        case 0x99A8: {
            const u128 r54 = spu_a(r8, r8), r57 = LQ(r13._u32[0] + 0x20), r56 = spu_rotqbyi(r57, 14), r55 = spu_andi(r56, 255);
            r8 = spu_or(r55, r54);
            break; }
        case 0x99C0: {
            const u128 r66 = LQ(r14._u32[0] + 0x0), r65 = spu_ai(r10, 4), r58 = spu_a(r8, r8), r64 = LQ(r10._u32[0] + 4u);
            const u128 r63 = spu_rotqbyi(r66, 4), r62 = spu_rotqby(r64, r65), r61 = spu_sfi(r63, 0), r60 = spu_rotma(r62, r61);
            const u128 r59 = spu_andi(r60, 1);
            r8 = spu_or(r59, r58);
            break; }
        default:
            return 0;   /* not a handler of the image: let the lifted dispatch go there */
        }
        if (0) {
        t97B4: {
            const u128 r60 = spu_and(r2, r12), r59 = spu_ceqi(r60, 0), r58 = spu_nor(r59, r59), r57 = spu_sfi(r58, 0);
            r8 = spu_or(r57, r5); }
        }
        /* 0x9730: the next opcode */
        const u128 r71 = spu_ila(0xA160), r70 = spu_a(r11, r71);
        const u128 r69 = LQ(r11._u32[0] + r71._u32[0]);
        const u128 r68 = spu_rotqby(r69, r70);
        r10 = spu_a(r10, r68);
        const u128 c = spu_clgt(r17, r10);
        if (c._u32[0] != 0) continue;
        const u128 e = spu_ceqi(r8, 0), r9n = spu_nor(e, e);
        *out = spu_sfi(r9n, 0);
        *nops = n;
        return 1;
    }
}

static int j220f_entry(spu_context* ctx)
{
    if (__builtin_expect(s_mode < 0, 0)) {
        const char* e = getenv("J220_FILTER"); s_mode = !(e && e[0] == '0');
        s_check = getenv("J220F_CHECK") != 0;
        e = getenv("J220F_STATS"); if (e && atoll(e) > 1) s_every = (unsigned long long)atoll(e);
        fprintf(stderr, "[j220f] the candidate filter 0x9670 natively: %s%s\n", s_mode ? "on" : "off (J220_FILTER=0)",
                s_mode && s_check ? ", CHECK mode (the lifted result is kept)" : "");
    }
    if (!s_mode || t_bypass || (g_spu_jobrec_mode & SPU_JOBREC_RECORD)) return 0;
    if (ctx->event_mask || ctx->irq_saved || __atomic_load_n(&ctx->stop_request, __ATOMIC_RELAXED)) {
        __atomic_add_fetch(&s_decl, 1, __ATOMIC_RELAXED); return 0;
    }
    u128 r3; unsigned n = 0;
    if (!f9670(ctx, &r3, &n)) { __atomic_add_fetch(&s_decl, 1, __ATOMIC_RELAXED); return 0; }
    const unsigned long long c = __atomic_add_fetch(&s_calls, 1, __ATOMIC_RELAXED);
    if (s_check && !(g_spu_jobrec_mode & SPU_JOBREC_REPLAY)) {
        const u128 r0 = ctx->gpr[0]; const int32_t si = (int32_t)ctx->image_id;
        t_bypass = 1; ctx->host_depth++;
        jobmod_cbb4b5c85d75_e59f8_spu_func_00009670(ctx); spu_drain_call(ctx, r0._u32[0]);
        ctx->host_depth--; spu_img_restore(ctx, si); t_bypass = 0;
        __atomic_add_fetch(&s_chk, 1, __ATOMIC_RELAXED);
        if (memcmp(&r3, &ctx->gpr[3], 16) && __atomic_add_fetch(&s_bad, 1, __ATOMIC_RELAXED) <= 8)
            fprintf(stderr, "[j220f] CHECK: native r3 %08X %08X %08X %08X, lifted %08X %08X %08X %08X\n",
                    r3._u32[0], r3._u32[1], r3._u32[2], r3._u32[3], ctx->gpr[3]._u32[0], ctx->gpr[3]._u32[1],
                    ctx->gpr[3]._u32[2], ctx->gpr[3]._u32[3]);
        if (c % s_every == 0) fprintf(stderr, "[j220f] check: %llu calls, %llu/%llu differ, %llu declined\n", c, s_bad, s_chk, s_decl);
        return 1;   /* the lifted function ran: its r3 and pc stand */
    }
    __atomic_add_fetch(&s_ops, n, __ATOMIC_RELAXED);
    if (c % s_every == 0) fprintf(stderr, "[j220f] %llu calls, %llu opcodes, %llu declined\n", c, s_ops, s_decl);
    ctx->gpr[3] = r3;
    return 1;
}

__attribute__((constructor)) static void j220f_register(void)
{
    spu_native_register(220, 0x9670u, j220f_entry);
}
