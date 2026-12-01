/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 4068 40A4): relocmod_008f7300's SPU code 0x4068..0x40A4, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[22] = spu_a(ctx->gpr[7], ctx->gpr[8]);   /* 04068 a $r22, $r7, $r8 */
    ctx->gpr[43] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + 0x0);   /* 0406C lqd $r43, 0x0($r32) */
    ctx->gpr[41] = spu_ls_read128(ctx, ctx->gpr[7]._u32[0] + ctx->gpr[8]._u32[0]);   /* 04074 lqx $r41, $r7, $r8 */
    ctx->gpr[7] = spu_a(ctx->gpr[7], ctx->gpr[9]);   /* 04078 a $r7, $r7, $r9 */
    ctx->gpr[42] = spu_ls_read128(ctx, ctx->gpr[10]._u32[0] + ctx->gpr[22]._u32[0]);   /* 0407C lqx $r42, $r10, $r22 */
    ctx->gpr[29] = spu_fm_lean(ctx->gpr[43], ctx->gpr[21]);   /* 04080 fm $r29, $r43, $r21 */
    ctx->gpr[36] = spu_shufb(ctx->gpr[43], ctx->gpr[43], ctx->gpr[27]);   /* 04084 shufb $r36, $r43, $r43, $r27 */
    ctx->gpr[40] = spu_shufb(ctx->gpr[41], ctx->gpr[42], ctx->gpr[31]);   /* 04088 shufb $r40, $r41, $r42, $r31 */
    ctx->gpr[20] = spu_shufb(ctx->gpr[41], ctx->gpr[42], ctx->gpr[33]);   /* 0408C shufb $r20, $r41, $r42, $r33 */
    ctx->gpr[46] = spu_fm_lean(ctx->gpr[36], ctx->gpr[40]);   /* 04090 fm $r46, $r36, $r40 */
    ctx->gpr[28] = spu_fms_lean(ctx->gpr[29], ctx->gpr[20], ctx->gpr[46]);   /* 04094 fms $r28, $r29, $r20, $r46 */
    spu_ls_write128(ctx, ctx->gpr[32]._u32[0] + 0x0, ctx->gpr[28]);   /* 04098 stqd $r28, 0x0($r32) */
    ctx->gpr[32] = spu_ai(ctx->gpr[32], 16);   /* 0409C ai $r32, $r32, 16 */
    ctx->gpr[79] = spu_clgt(ctx->gpr[44], ctx->gpr[32]);   /* 040A0 clgt $r79, $r44, $r32 */
