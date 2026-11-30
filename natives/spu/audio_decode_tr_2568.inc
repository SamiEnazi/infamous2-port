/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 2568 25CC): relocmod_008f7300's SPU code 0x2568..0x25CC, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[11] = spu_a(ctx->gpr[11], ctx->gpr[12]);   /* 02568 a $r11, $r11, $r12 */
    ctx->gpr[38] = spu_ls_read128(ctx, ctx->gpr[8]._u32[0] + 0x0);   /* 0256C lqd $r38, 0x0($r8) */
    ctx->gpr[35] = spu_a(ctx->gpr[16], ctx->gpr[13]);   /* 02570 a $r35, $r16, $r13 */
    ctx->gpr[7] = spu_cwd(ctx->gpr[8], 0);   /* 02574 cwd $r7, $r8, 0 */
    ctx->gpr[34] = spu_cgt(ctx->gpr[15], ctx->gpr[11]);   /* 02578 cgt $r34, $r15, $r11 */
    ctx->gpr[36] = spu_a(ctx->gpr[16], ctx->gpr[18]);   /* 0257C a $r36, $r16, $r18 */
    ctx->gpr[16] = spu_ceqi(ctx->gpr[34], 0);   /* 02580 ceqi $r16, $r34, 0 */
    ctx->gpr[17] = spu_ai(ctx->gpr[17], 1);   /* 02584 ai $r17, $r17, 1 */
    ctx->gpr[16] = spu_selb(ctx->gpr[36], ctx->gpr[35], ctx->gpr[16]);   /* 02588 selb $r16, $r36, $r35, $r16 */
    ctx->gpr[37] = spu_rotqby(ctx->gpr[38], ctx->gpr[8]);   /* 0258C rotqby $r37, $r38, $r8 */
    ctx->gpr[10] = spu_sf(ctx->gpr[15], ctx->gpr[11]);   /* 02590 sf $r10, $r15, $r11 */
    ctx->gpr[33] = spu_shli(ctx->gpr[16], 2);   /* 02594 shli $r33, $r16, 2 */
    ctx->gpr[9] = spu_ceqi(ctx->gpr[34], 0);   /* 02598 ceqi $r9, $r34, 0 */
    ctx->gpr[14] = spu_csflt(ctx->gpr[37], 155);   /* 0259C csflt $r14, $r37, 155 */
    ctx->gpr[6] = spu_cgt(ctx->gpr[19], ctx->gpr[17]);   /* 025A0 cgt $r6, $r19, $r17 */
    ctx->gpr[32] = spu_a(ctx->gpr[33], ctx->gpr[20]);   /* 025A8 a $r32, $r33, $r20 */
    ctx->gpr[26] = spu_ls_read128(ctx, ctx->gpr[33]._u32[0] + ctx->gpr[20]._u32[0]);   /* 025AC lqx $r26, $r33, $r20 */
    ctx->gpr[11] = spu_selb(ctx->gpr[11], ctx->gpr[10], ctx->gpr[9]);   /* 025B0 selb $r11, $r11, $r10, $r9 */
    ctx->gpr[2] = spu_rotqby(ctx->gpr[26], ctx->gpr[32]);   /* 025B4 rotqby $r2, $r26, $r32 */
    ctx->gpr[4] = spu_fm_lean(ctx->gpr[14], ctx->gpr[2]);   /* 025B8 fm $r4, $r14, $r2 */
    ctx->gpr[3] = spu_shufb(ctx->gpr[4], ctx->gpr[38], ctx->gpr[7]);   /* 025BC shufb $r3, $r4, $r38, $r7 */
    spu_ls_write128(ctx, ctx->gpr[8]._u32[0] + 0x0, ctx->gpr[3]);   /* 025C4 stqd $r3, 0x0($r8) */
    ctx->gpr[8] = spu_ai(ctx->gpr[8], 4);   /* 025C8 ai $r8, $r8, 4 */
