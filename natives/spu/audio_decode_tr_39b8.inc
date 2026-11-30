/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 39B8 3A1C): relocmod_008f7300's SPU code 0x39B8..0x3A1C, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[10] = spu_a(ctx->gpr[10], ctx->gpr[13]);   /* 039B8 a $r10, $r10, $r13 */
    ctx->gpr[43] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x0);   /* 039BC lqd $r43, 0x0($r9) */
    ctx->gpr[3] = spu_ls_read128(ctx, ctx->gpr[8]._u32[0] + 0x0);   /* 039C0 lqd $r3, 0x0($r8) */
    ctx->gpr[7] = spu_a(ctx->gpr[10], ctx->gpr[11]);   /* 039C4 a $r7, $r10, $r11 */
    ctx->gpr[72] = spu_clgt(ctx->gpr[7], ctx->gpr[35]);   /* 039C8 clgt $r72, $r7, $r35 */
    ctx->gpr[42] = spu_shufb(ctx->gpr[43], ctx->gpr[3], ctx->gpr[20]);   /* 039CC shufb $r42, $r43, $r3, $r20 */
    ctx->gpr[41] = spu_shufb(ctx->gpr[43], ctx->gpr[3], ctx->gpr[21]);   /* 039D0 shufb $r41, $r43, $r3, $r21 */
    ctx->gpr[36] = spu_shufb(ctx->gpr[43], ctx->gpr[3], ctx->gpr[27]);   /* 039D4 shufb $r36, $r43, $r3, $r27 */
    ctx->gpr[40] = spu_shufb(ctx->gpr[43], ctx->gpr[3], ctx->gpr[24]);   /* 039D8 shufb $r40, $r43, $r3, $r24 */
    ctx->gpr[4] = spu_fa_lean(ctx->gpr[41], ctx->gpr[42]);   /* 039DC fa $r4, $r41, $r42 */
    ctx->gpr[2] = spu_fs_lean(ctx->gpr[36], ctx->gpr[40]);   /* 039E0 fs $r2, $r36, $r40 */
    spu_ls_write128(ctx, ctx->gpr[9]._u32[0] + 0x0, ctx->gpr[4]);   /* 039E4 stqd $r4, 0x0($r9) */
    ctx->gpr[9] = spu_ai(ctx->gpr[9], -16);   /* 039E8 ai $r9, $r9, -16 */
    ctx->gpr[6] = spu_ls_read128(ctx, ctx->gpr[12]._u32[0] + 0x0);   /* 039EC lqd $r6, 0x0($r12) */
    ctx->gpr[12] = spu_a(ctx->gpr[12], ctx->gpr[13]);   /* 039F0 a $r12, $r12, $r13 */
    ctx->gpr[78] = spu_shufb(ctx->gpr[2], ctx->gpr[2], ctx->gpr[15]);   /* 039F4 shufb $r78, $r2, $r2, $r15 */
    ctx->gpr[76] = spu_shufb(ctx->gpr[2], ctx->gpr[2], ctx->gpr[14]);   /* 039F8 shufb $r76, $r2, $r2, $r14 */
    ctx->gpr[5] = spu_shufb(ctx->gpr[6], ctx->gpr[6], ctx->gpr[17]);   /* 039FC shufb $r5, $r6, $r6, $r17 */
    ctx->gpr[77] = spu_shufb(ctx->gpr[6], ctx->gpr[6], ctx->gpr[18]);   /* 03A00 shufb $r77, $r6, $r6, $r18 */
    ctx->gpr[74] = spu_fm_lean(ctx->gpr[78], ctx->gpr[5]);   /* 03A04 fm $r74, $r78, $r5 */
    ctx->gpr[75] = spu_fm_lean(ctx->gpr[76], ctx->gpr[77]);   /* 03A08 fm $r75, $r76, $r77 */
    ctx->gpr[73] = spu_fma_lean(ctx->gpr[74], ctx->gpr[25], ctx->gpr[75]);   /* 03A0C fma $r73, $r74, $r25, $r75 */
    spu_ls_write128(ctx, ctx->gpr[8]._u32[0] + 0x0, ctx->gpr[73]);   /* 03A14 stqd $r73, 0x0($r8) */
    ctx->gpr[8] = spu_ai(ctx->gpr[8], -16);   /* 03A18 ai $r8, $r8, -16 */
