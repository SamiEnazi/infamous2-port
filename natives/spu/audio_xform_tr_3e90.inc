/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 3E90 3F54): relocmod_008f7300's SPU code 0x3E90..0x3F54, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[19] = spu_ai(ctx->gpr[19], -16);   /* 03E90 ai $r19, $r19, -16 */
    ctx->gpr[77] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + 0x0);   /* 03E94 lqd $r77, 0x0($r20) */
    ctx->gpr[22] = spu_a(ctx->gpr[22], ctx->gpr[24]);   /* 03E98 a $r22, $r22, $r24 */
    ctx->gpr[76] = spu_ls_read128(ctx, ctx->gpr[25]._u32[0] + 0x0);   /* 03E9C lqd $r76, 0x0($r25) */
    ctx->gpr[25] = spu_a(ctx->gpr[25], ctx->gpr[24]);   /* 03EA0 a $r25, $r25, $r24 */
    ctx->gpr[72] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 03EA4 lqd $r72, 0x0($r19) */
    ctx->gpr[13] = spu_a(ctx->gpr[22], ctx->gpr[34]);   /* 03EA8 a $r13, $r22, $r34 */
    ctx->gpr[75] = spu_ls_read128(ctx, ctx->gpr[23]._u32[0] + 0x0);   /* 03EAC lqd $r75, 0x0($r23) */
    ctx->gpr[23] = spu_a(ctx->gpr[23], ctx->gpr[24]);   /* 03EB0 a $r23, $r23, $r24 */
    ctx->gpr[58] = spu_clgt(ctx->gpr[30], ctx->gpr[13]);   /* 03EB4 clgt $r58, $r30, $r13 */
    ctx->gpr[67] = spu_shufb(ctx->gpr[77], ctx->gpr[77], ctx->gpr[28]);   /* 03EB8 shufb $r67, $r77, $r77, $r28 */
    ctx->gpr[65] = spu_shufb(ctx->gpr[77], ctx->gpr[77], ctx->gpr[27]);   /* 03EBC shufb $r65, $r77, $r77, $r27 */
    ctx->gpr[18] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[46]);   /* 03EC0 shufb $r18, $r77, $r72, $r46 */
    ctx->gpr[10] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[36]);   /* 03EC4 shufb $r10, $r77, $r72, $r36 */
    ctx->gpr[9] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[38]);   /* 03EC8 shufb $r9, $r77, $r72, $r38 */
    ctx->gpr[78] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[39]);   /* 03ECC shufb $r78, $r77, $r72, $r39 */
    ctx->gpr[71] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[43]);   /* 03ED4 shufb $r71, $r77, $r72, $r43 */
    ctx->gpr[8] = spu_fma_lean(ctx->gpr[10], ctx->gpr[21], ctx->gpr[18]);   /* 03ED8 fma $r8, $r10, $r21, $r18 */
    ctx->gpr[74] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[40]);   /* 03EDC shufb $r74, $r77, $r72, $r40 */
    ctx->gpr[73] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[41]);   /* 03EE4 shufb $r73, $r77, $r72, $r41 */
    ctx->gpr[68] = spu_fma_lean(ctx->gpr[78], ctx->gpr[26], ctx->gpr[9]);   /* 03EE8 fma $r68, $r78, $r26, $r9 */
    ctx->gpr[11] = spu_shufb(ctx->gpr[77], ctx->gpr[72], ctx->gpr[42]);   /* 03EEC shufb $r11, $r77, $r72, $r42 */
    ctx->gpr[70] = spu_shufb(ctx->gpr[76], ctx->gpr[75], ctx->gpr[31]);   /* 03EF0 shufb $r70, $r76, $r75, $r31 */
    ctx->gpr[69] = spu_shufb(ctx->gpr[76], ctx->gpr[75], ctx->gpr[33]);   /* 03EF4 shufb $r69, $r76, $r75, $r33 */
    ctx->gpr[62] = spu_fma_lean(ctx->gpr[73], ctx->gpr[21], ctx->gpr[74]);   /* 03EF8 fma $r62, $r73, $r21, $r74 */
    ctx->gpr[61] = spu_shufb(ctx->gpr[75], ctx->gpr[76], ctx->gpr[33]);   /* 03EFC shufb $r61, $r75, $r76, $r33 */
    ctx->gpr[60] = spu_fma_lean(ctx->gpr[71], ctx->gpr[26], ctx->gpr[11]);   /* 03F00 fma $r60, $r71, $r26, $r11 */
    ctx->gpr[66] = spu_shufb(ctx->gpr[72], ctx->gpr[72], ctx->gpr[27]);   /* 03F04 shufb $r66, $r72, $r72, $r27 */
    ctx->gpr[59] = spu_fm_lean(ctx->gpr[8], ctx->gpr[70]);   /* 03F08 fm $r59, $r8, $r70 */
    ctx->gpr[63] = spu_shufb(ctx->gpr[75], ctx->gpr[76], ctx->gpr[31]);   /* 03F0C shufb $r63, $r75, $r76, $r31 */
    ctx->gpr[55] = spu_fm_lean(ctx->gpr[68], ctx->gpr[69]);   /* 03F10 fm $r55, $r68, $r69 */
    ctx->gpr[64] = spu_shufb(ctx->gpr[72], ctx->gpr[72], ctx->gpr[28]);   /* 03F14 shufb $r64, $r72, $r72, $r28 */
    ctx->gpr[54] = spu_fma_lean(ctx->gpr[66], ctx->gpr[21], ctx->gpr[67]);   /* 03F18 fma $r54, $r66, $r21, $r67 */
    ctx->gpr[53] = spu_fm_lean(ctx->gpr[62], ctx->gpr[63]);   /* 03F1C fm $r53, $r62, $r63 */
    ctx->gpr[52] = spu_fm_lean(ctx->gpr[60], ctx->gpr[61]);   /* 03F20 fm $r52, $r60, $r61 */
    ctx->gpr[50] = spu_fma_lean(ctx->gpr[64], ctx->gpr[21], ctx->gpr[65]);   /* 03F24 fma $r50, $r64, $r21, $r65 */
    ctx->gpr[51] = spu_fma_lean(ctx->gpr[55], ctx->gpr[21], ctx->gpr[59]);   /* 03F28 fma $r51, $r55, $r21, $r59 */
    ctx->gpr[49] = spu_fm_lean(ctx->gpr[54], ctx->gpr[21]);   /* 03F2C fm $r49, $r54, $r21 */
    ctx->gpr[48] = spu_fma_lean(ctx->gpr[52], ctx->gpr[21], ctx->gpr[53]);   /* 03F30 fma $r48, $r52, $r21, $r53 */
    ctx->gpr[47] = spu_fa_lean(ctx->gpr[50], ctx->gpr[51]);   /* 03F34 fa $r47, $r50, $r51 */
    ctx->gpr[15] = spu_fma_lean(ctx->gpr[48], ctx->gpr[26], ctx->gpr[49]);   /* 03F38 fma $r15, $r48, $r26, $r49 */
    ctx->gpr[14] = spu_fm_lean(ctx->gpr[47], ctx->gpr[29]);   /* 03F3C fm $r14, $r47, $r29 */
    ctx->gpr[5] = spu_fm_lean(ctx->gpr[15], ctx->gpr[29]);   /* 03F40 fm $r5, $r15, $r29 */
    spu_ls_write128(ctx, ctx->gpr[20]._u32[0] + 0x0, ctx->gpr[14]);   /* 03F44 stqd $r14, 0x0($r20) */
    ctx->gpr[20] = spu_ai(ctx->gpr[20], 16);   /* 03F48 ai $r20, $r20, 16 */
    spu_ls_write128(ctx, ctx->gpr[19]._u32[0] + 0x0, ctx->gpr[5]);   /* 03F4C stqd $r5, 0x0($r19) */
