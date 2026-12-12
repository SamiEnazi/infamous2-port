/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 3F68 4024): relocmod_008f7300's SPU code 0x3F68..0x4024, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[19] = spu_ai(ctx->gpr[19], -16);   /* 03F68 ai $r19, $r19, -16 */
    ctx->gpr[66] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + 0x0);   /* 03F6C lqd $r66, 0x0($r20) */
    ctx->gpr[70] = spu_a(ctx->gpr[25], ctx->gpr[17]);   /* 03F70 a $r70, $r25, $r17 */
    ctx->gpr[17] = spu_a(ctx->gpr[17], ctx->gpr[18]);   /* 03F78 a $r17, $r17, $r18 */
    ctx->gpr[53] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 03F7C lqd $r53, 0x0($r19) */
    ctx->gpr[55] = spu_ls_read128(ctx, ctx->gpr[22]._u32[0] + ctx->gpr[70]._u32[0]);   /* 03F80 lqx $r55, $r22, $r70 */
    ctx->gpr[59] = spu_ls_read128(ctx, ctx->gpr[56]._u32[0] + ctx->gpr[70]._u32[0]);   /* 03F84 lqx $r59, $r56, $r70 */
    ctx->gpr[15] = spu_shufb(ctx->gpr[66], ctx->gpr[66], ctx->gpr[28]);   /* 03F88 shufb $r15, $r66, $r66, $r28 */
    ctx->gpr[49] = spu_shufb(ctx->gpr[66], ctx->gpr[66], ctx->gpr[27]);   /* 03F8C shufb $r49, $r66, $r66, $r27 */
    ctx->gpr[8] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[46]);   /* 03F90 shufb $r8, $r66, $r53, $r46 */
    ctx->gpr[69] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[36]);   /* 03F94 shufb $r69, $r66, $r53, $r36 */
    ctx->gpr[68] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[38]);   /* 03F98 shufb $r68, $r66, $r53, $r38 */
    ctx->gpr[67] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[39]);   /* 03F9C shufb $r67, $r66, $r53, $r39 */
    ctx->gpr[62] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[43]);   /* 03FA4 shufb $r62, $r66, $r53, $r43 */
    ctx->gpr[60] = spu_fma_lean(ctx->gpr[69], ctx->gpr[21], ctx->gpr[8]);   /* 03FA8 fma $r60, $r69, $r21, $r8 */
    ctx->gpr[65] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[40]);   /* 03FAC shufb $r65, $r66, $r53, $r40 */
    ctx->gpr[64] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[41]);   /* 03FB4 shufb $r64, $r66, $r53, $r41 */
    ctx->gpr[5] = spu_fma_lean(ctx->gpr[67], ctx->gpr[26], ctx->gpr[68]);   /* 03FB8 fma $r5, $r67, $r26, $r68 */
    ctx->gpr[63] = spu_shufb(ctx->gpr[66], ctx->gpr[53], ctx->gpr[42]);   /* 03FBC shufb $r63, $r66, $r53, $r42 */
    ctx->gpr[61] = spu_shufb(ctx->gpr[59], ctx->gpr[55], ctx->gpr[33]);   /* 03FC0 shufb $r61, $r59, $r55, $r33 */
    ctx->gpr[54] = spu_shufb(ctx->gpr[59], ctx->gpr[55], ctx->gpr[31]);   /* 03FC4 shufb $r54, $r59, $r55, $r31 */
    ctx->gpr[50] = spu_fma_lean(ctx->gpr[64], ctx->gpr[21], ctx->gpr[65]);   /* 03FC8 fma $r50, $r64, $r21, $r65 */
    ctx->gpr[14] = spu_shufb(ctx->gpr[55], ctx->gpr[59], ctx->gpr[31]);   /* 03FCC shufb $r14, $r55, $r59, $r31 */
    ctx->gpr[4] = spu_fma_lean(ctx->gpr[62], ctx->gpr[26], ctx->gpr[63]);   /* 03FD0 fma $r4, $r62, $r26, $r63 */
    ctx->gpr[52] = spu_shufb(ctx->gpr[53], ctx->gpr[53], ctx->gpr[27]);   /* 03FD4 shufb $r52, $r53, $r53, $r27 */
    ctx->gpr[47] = spu_fm_lean(ctx->gpr[60], ctx->gpr[61]);   /* 03FD8 fm $r47, $r60, $r61 */
    ctx->gpr[51] = spu_shufb(ctx->gpr[55], ctx->gpr[59], ctx->gpr[33]);   /* 03FDC shufb $r51, $r55, $r59, $r33 */
    ctx->gpr[58] = spu_fm_lean(ctx->gpr[5], ctx->gpr[54]);   /* 03FE0 fm $r58, $r5, $r54 */
    ctx->gpr[48] = spu_shufb(ctx->gpr[53], ctx->gpr[53], ctx->gpr[28]);   /* 03FE4 shufb $r48, $r53, $r53, $r28 */
    ctx->gpr[57] = spu_fma_lean(ctx->gpr[52], ctx->gpr[21], ctx->gpr[15]);   /* 03FE8 fma $r57, $r52, $r21, $r15 */
    ctx->gpr[7] = spu_fm_lean(ctx->gpr[50], ctx->gpr[51]);   /* 03FEC fm $r7, $r50, $r51 */
    ctx->gpr[12] = spu_fm_lean(ctx->gpr[4], ctx->gpr[14]);   /* 03FF0 fm $r12, $r4, $r14 */
    ctx->gpr[2] = spu_fma_lean(ctx->gpr[48], ctx->gpr[21], ctx->gpr[49]);   /* 03FF4 fma $r2, $r48, $r21, $r49 */
    ctx->gpr[16] = spu_fma_lean(ctx->gpr[58], ctx->gpr[21], ctx->gpr[47]);   /* 03FF8 fma $r16, $r58, $r21, $r47 */
    ctx->gpr[6] = spu_fm_lean(ctx->gpr[57], ctx->gpr[21]);   /* 03FFC fm $r6, $r57, $r21 */
    ctx->gpr[3] = spu_fma_lean(ctx->gpr[12], ctx->gpr[21], ctx->gpr[7]);   /* 04000 fma $r3, $r12, $r21, $r7 */
    ctx->gpr[34] = spu_fa_lean(ctx->gpr[2], ctx->gpr[16]);   /* 04004 fa $r34, $r2, $r16 */
    ctx->gpr[30] = spu_fma_lean(ctx->gpr[3], ctx->gpr[26], ctx->gpr[6]);   /* 04008 fma $r30, $r3, $r26, $r6 */
    ctx->gpr[24] = spu_fm_lean(ctx->gpr[34], ctx->gpr[29]);   /* 0400C fm $r24, $r34, $r29 */
    ctx->gpr[23] = spu_fm_lean(ctx->gpr[30], ctx->gpr[29]);   /* 04010 fm $r23, $r30, $r29 */
    spu_ls_write128(ctx, ctx->gpr[20]._u32[0] + 0x0, ctx->gpr[24]);   /* 04014 stqd $r24, 0x0($r20) */
    ctx->gpr[20] = spu_ai(ctx->gpr[20], 16);   /* 04018 ai $r20, $r20, 16 */
    ctx->gpr[37] = spu_clgt(ctx->gpr[19], ctx->gpr[20]);   /* 0401C clgt $r37, $r19, $r20 */
    spu_ls_write128(ctx, ctx->gpr[19]._u32[0] + 0x0, ctx->gpr[23]);   /* 04020 stqd $r23, 0x0($r19) */
