/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 1B10 1B6C): relocmod_008f7300's SPU code 0x1B10..0x1B6C, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_unpack_native.c runs. */
    ctx->gpr[38] = spu_shli(ctx->gpr[81], 2);   /* 01B10 shli $r38, $r81, 2 */
    ctx->gpr[37] = spu_ls_read128(ctx, ctx->gpr[10]._u32[0] + 0x0);   /* 01B14 lqd $r37, 0x0($r10) */
    ctx->gpr[25] = spu_shli(ctx->gpr[80], 2);   /* 01B18 shli $r25, $r80, 2 */
    ctx->gpr[11] = spu_ai(ctx->gpr[11], 1);   /* 01B1C ai $r11, $r11, 1 */
    ctx->gpr[36] = spu_ai(ctx->gpr[81], 1);   /* 01B20 ai $r36, $r81, 1 */
    ctx->gpr[35] = spu_a(ctx->gpr[38], ctx->gpr[82]);   /* 01B28 a $r35, $r38, $r82 */
    ctx->gpr[34] = spu_ls_read128(ctx, ctx->gpr[38]._u32[0] + ctx->gpr[82]._u32[0]);   /* 01B2C lqx $r34, $r38, $r82 */
    ctx->gpr[23] = spu_cgt(ctx->gpr[12], ctx->gpr[11]);   /* 01B30 cgt $r23, $r12, $r11 */
    ctx->gpr[80] = spu_a(ctx->gpr[80], ctx->gpr[81]);   /* 01B38 a $r80, $r80, $r81 */
    ctx->gpr[31] = spu_rotqby(ctx->gpr[37], ctx->gpr[10]);   /* 01B3C rotqby $r31, $r37, $r10 */
    ctx->gpr[81] = spu_andi(ctx->gpr[36], 1);   /* 01B40 andi $r81, $r36, 1 */
    ctx->gpr[10] = spu_ai(ctx->gpr[10], 4);   /* 01B44 ai $r10, $r10, 4 */
    ctx->gpr[24] = spu_rotqby(ctx->gpr[34], ctx->gpr[35]);   /* 01B4C rotqby $r24, $r34, $r35 */
    ctx->gpr[33] = spu_a(ctx->gpr[25], ctx->gpr[24]);   /* 01B50 a $r33, $r25, $r24 */
    ctx->gpr[32] = spu_ls_read128(ctx, ctx->gpr[25]._u32[0] + ctx->gpr[24]._u32[0]);   /* 01B54 lqx $r32, $r25, $r24 */
    ctx->gpr[29] = spu_cwx(ctx->gpr[25], ctx->gpr[24]);   /* 01B58 cwx $r29, $r25, $r24 */
    ctx->gpr[30] = spu_rotqby(ctx->gpr[32], ctx->gpr[33]);   /* 01B5C rotqby $r30, $r32, $r33 */
    ctx->gpr[28] = spu_a(ctx->gpr[30], ctx->gpr[31]);   /* 01B60 a $r28, $r30, $r31 */
    ctx->gpr[26] = spu_shufb(ctx->gpr[28], ctx->gpr[32], ctx->gpr[29]);   /* 01B64 shufb $r26, $r28, $r32, $r29 */
    spu_ls_write128(ctx, ctx->gpr[25]._u32[0] + ctx->gpr[24]._u32[0], ctx->gpr[26]);   /* 01B68 stqx $r26, $r25, $r24 */
