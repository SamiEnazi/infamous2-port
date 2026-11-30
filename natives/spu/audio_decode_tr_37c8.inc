/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 37C8 3894): relocmod_008f7300's SPU code 0x37C8..0x3894, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[67] = spu_il(8);   /* 037C8 il $r67, 8 */
    ctx->gpr[43] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 037CC lqd $r43, 0x0($r19) */
    ctx->gpr[13] = spu_il(4);   /* 037D0 il $r13, 4 */
    ctx->gpr[42] = spu_ls_read128(ctx, ctx->gpr[21]._u32[0] + 0x0);   /* 037D4 lqd $r42, 0x0($r21) */
    ctx->gpr[41] = spu_ai(ctx->gpr[19], 8);   /* 037D8 ai $r41, $r19, 8 */
    ctx->gpr[40] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + ctx->gpr[67]._u32[0]);   /* 037DC lqx $r40, $r19, $r67 */
    ctx->gpr[34] = spu_ai(ctx->gpr[21], 4);   /* 037E0 ai $r34, $r21, 4 */
    ctx->gpr[33] = spu_ls_read128(ctx, ctx->gpr[21]._u32[0] + ctx->gpr[13]._u32[0]);   /* 037E4 lqx $r33, $r21, $r13 */
    ctx->gpr[9] = spu_ai(ctx->gpr[20], 4);   /* 037E8 ai $r9, $r20, 4 */
    ctx->gpr[23] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + 0x0);   /* 037EC lqd $r23, 0x0($r18) */
    ctx->gpr[31] = spu_ai(ctx->gpr[18], 8);   /* 037F0 ai $r31, $r18, 8 */
    ctx->gpr[24] = spu_cwd(ctx->gpr[18], 0);   /* 037F4 cwd $r24, $r18, 0 */
    ctx->gpr[25] = spu_rotqby(ctx->gpr[43], ctx->gpr[19]);   /* 037F8 rotqby $r25, $r43, $r19 */
    ctx->gpr[36] = spu_rotqby(ctx->gpr[42], ctx->gpr[21]);   /* 037FC rotqby $r36, $r42, $r21 */
    ctx->gpr[21] = spu_a(ctx->gpr[21], ctx->gpr[37]);   /* 03800 a $r21, $r21, $r37 */
    ctx->gpr[28] = spu_rotqby(ctx->gpr[40], ctx->gpr[41]);   /* 03804 rotqby $r28, $r40, $r41 */
    ctx->gpr[27] = spu_rotqby(ctx->gpr[33], ctx->gpr[34]);   /* 03808 rotqby $r27, $r33, $r34 */
    ctx->gpr[30] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[67]._u32[0]);   /* 0380C lqx $r30, $r18, $r67 */
    ctx->gpr[29] = spu_fm_lean(ctx->gpr[25], ctx->gpr[36]);   /* 03810 fm $r29, $r25, $r36 */
    ctx->gpr[16] = spu_cwd(ctx->gpr[18], 8);   /* 03814 cwd $r16, $r18, 8 */
    ctx->gpr[26] = spu_fm_lean(ctx->gpr[28], ctx->gpr[36]);   /* 03818 fm $r26, $r28, $r36 */
    ctx->gpr[76] = spu_rotqby(ctx->gpr[23], ctx->gpr[18]);   /* 0381C rotqby $r76, $r23, $r18 */
    ctx->gpr[75] = spu_cwd(ctx->gpr[19], 0);   /* 03820 cwd $r75, $r19, 0 */
    ctx->gpr[71] = spu_cwd(ctx->gpr[19], 8);   /* 03824 cwd $r71, $r19, 8 */
    ctx->gpr[5] = spu_rotqby(ctx->gpr[30], ctx->gpr[31]);   /* 03828 rotqby $r5, $r30, $r31 */
    ctx->gpr[11] = spu_fms_lean(ctx->gpr[28], ctx->gpr[27], ctx->gpr[29]);   /* 0382C fms $r11, $r28, $r27, $r29 */
    ctx->gpr[12] = spu_fma_lean(ctx->gpr[25], ctx->gpr[27], ctx->gpr[26]);   /* 03830 fma $r12, $r25, $r27, $r26 */
    ctx->gpr[17] = spu_shufb(ctx->gpr[11], ctx->gpr[23], ctx->gpr[24]);   /* 03834 shufb $r17, $r11, $r23, $r24 */
    spu_ls_write128(ctx, ctx->gpr[18]._u32[0] + 0x0, ctx->gpr[17]);   /* 03838 stqd $r17, 0x0($r18) */
    ctx->gpr[10] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[67]._u32[0]);   /* 0383C lqx $r10, $r18, $r67 */
    ctx->gpr[3] = spu_shufb(ctx->gpr[12], ctx->gpr[10], ctx->gpr[16]);   /* 03840 shufb $r3, $r12, $r10, $r16 */
    spu_ls_write128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[67]._u32[0], ctx->gpr[3]);   /* 03844 stqx $r3, $r18, $r67 */
    ctx->gpr[18] = spu_ai(ctx->gpr[18], -16);   /* 03848 ai $r18, $r18, -16 */
    ctx->gpr[4] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + ctx->gpr[13]._u32[0]);   /* 0384C lqx $r4, $r20, $r13 */
    ctx->gpr[2] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + 0x0);   /* 03850 lqd $r2, 0x0($r20) */
    ctx->gpr[73] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 03854 lqd $r73, 0x0($r19) */
    ctx->gpr[15] = spu_clgt(ctx->gpr[22], ctx->gpr[18]);   /* 03858 clgt $r15, $r22, $r18 */
    ctx->gpr[8] = spu_rotqby(ctx->gpr[4], ctx->gpr[9]);   /* 0385C rotqby $r8, $r4, $r9 */
    ctx->gpr[78] = spu_rotqby(ctx->gpr[2], ctx->gpr[20]);   /* 03860 rotqby $r78, $r2, $r20 */
    ctx->gpr[20] = spu_a(ctx->gpr[20], ctx->gpr[37]);   /* 03864 a $r20, $r20, $r37 */
    ctx->gpr[6] = spu_fm_lean(ctx->gpr[76], ctx->gpr[8]);   /* 03868 fm $r6, $r76, $r8 */
    ctx->gpr[77] = spu_fm_lean(ctx->gpr[5], ctx->gpr[8]);   /* 0386C fm $r77, $r5, $r8 */
    ctx->gpr[74] = spu_fms_lean(ctx->gpr[5], ctx->gpr[78], ctx->gpr[6]);   /* 03870 fms $r74, $r5, $r78, $r6 */
    ctx->gpr[70] = spu_fma_lean(ctx->gpr[76], ctx->gpr[78], ctx->gpr[77]);   /* 03874 fma $r70, $r76, $r78, $r77 */
    ctx->gpr[72] = spu_shufb(ctx->gpr[74], ctx->gpr[73], ctx->gpr[75]);   /* 03878 shufb $r72, $r74, $r73, $r75 */
    spu_ls_write128(ctx, ctx->gpr[19]._u32[0] + 0x0, ctx->gpr[72]);   /* 0387C stqd $r72, 0x0($r19) */
    ctx->gpr[69] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + ctx->gpr[67]._u32[0]);   /* 03880 lqx $r69, $r19, $r67 */
    ctx->gpr[68] = spu_shufb(ctx->gpr[70], ctx->gpr[69], ctx->gpr[71]);   /* 03884 shufb $r68, $r70, $r69, $r71 */
    spu_ls_write128(ctx, ctx->gpr[19]._u32[0] + ctx->gpr[67]._u32[0], ctx->gpr[68]);   /* 0388C stqx $r68, $r19, $r67 */
    ctx->gpr[19] = spu_ai(ctx->gpr[19], 16);   /* 03890 ai $r19, $r19, 16 */
