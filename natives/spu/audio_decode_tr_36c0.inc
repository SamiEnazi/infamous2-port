/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 36C0 372C): relocmod_008f7300's SPU code 0x36C0..0x372C, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[12] = spu_il(8);   /* 036C0 il $r12, 8 */
    ctx->gpr[36] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + 0x0);   /* 036C4 lqd $r36, 0x0($r14) */
    ctx->gpr[40] = spu_il(4);   /* 036C8 il $r40, 4 */
    ctx->gpr[34] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + 0x0);   /* 036CC lqd $r34, 0x0($r15) */
    ctx->gpr[33] = spu_ai(ctx->gpr[14], 8);   /* 036D0 ai $r33, $r14, 8 */
    ctx->gpr[31] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[12]._u32[0]);   /* 036D4 lqx $r31, $r14, $r12 */
    ctx->gpr[30] = spu_ai(ctx->gpr[15], 4);   /* 036D8 ai $r30, $r15, 4 */
    ctx->gpr[29] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[40]._u32[0]);   /* 036DC lqx $r29, $r15, $r40 */
    ctx->gpr[21] = spu_cwd(ctx->gpr[14], 0);   /* 036E0 cwd $r21, $r14, 0 */
    ctx->gpr[11] = spu_cwd(ctx->gpr[14], 8);   /* 036E4 cwd $r11, $r14, 8 */
    ctx->gpr[26] = spu_rotqby(ctx->gpr[36], ctx->gpr[14]);   /* 036E8 rotqby $r26, $r36, $r14 */
    ctx->gpr[25] = spu_rotqby(ctx->gpr[34], ctx->gpr[15]);   /* 036EC rotqby $r25, $r34, $r15 */
    ctx->gpr[15] = spu_a(ctx->gpr[15], ctx->gpr[37]);   /* 036F0 a $r15, $r15, $r37 */
    ctx->gpr[23] = spu_rotqby(ctx->gpr[31], ctx->gpr[33]);   /* 036F4 rotqby $r23, $r31, $r33 */
    ctx->gpr[28] = spu_rotqby(ctx->gpr[29], ctx->gpr[30]);   /* 036F8 rotqby $r28, $r29, $r30 */
    ctx->gpr[27] = spu_fm_lean(ctx->gpr[23], ctx->gpr[28]);   /* 036FC fm $r27, $r23, $r28 */
    ctx->gpr[24] = spu_fm_lean(ctx->gpr[26], ctx->gpr[28]);   /* 03700 fm $r24, $r26, $r28 */
    ctx->gpr[20] = spu_fma_lean(ctx->gpr[26], ctx->gpr[25], ctx->gpr[27]);   /* 03704 fma $r20, $r26, $r25, $r27 */
    ctx->gpr[17] = spu_fms_lean(ctx->gpr[23], ctx->gpr[25], ctx->gpr[24]);   /* 03708 fms $r17, $r23, $r25, $r24 */
    ctx->gpr[18] = spu_shufb(ctx->gpr[20], ctx->gpr[36], ctx->gpr[21]);   /* 0370C shufb $r18, $r20, $r36, $r21 */
    spu_ls_write128(ctx, ctx->gpr[14]._u32[0] + 0x0, ctx->gpr[18]);   /* 03710 stqd $r18, 0x0($r14) */
    ctx->gpr[16] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[12]._u32[0]);   /* 03714 lqx $r16, $r14, $r12 */
    ctx->gpr[13] = spu_shufb(ctx->gpr[17], ctx->gpr[16], ctx->gpr[11]);   /* 03718 shufb $r13, $r17, $r16, $r11 */
    spu_ls_write128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[12]._u32[0], ctx->gpr[13]);   /* 0371C stqx $r13, $r14, $r12 */
    ctx->gpr[14] = spu_ai(ctx->gpr[14], -16);   /* 03720 ai $r14, $r14, -16 */
    ctx->gpr[10] = spu_clgt(ctx->gpr[22], ctx->gpr[14]);   /* 03724 clgt $r10, $r22, $r14 */
