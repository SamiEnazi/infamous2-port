/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 45F8 46AC): relocmod_008f7300's SPU code 0x45F8..0x46AC, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[15] = spu_ai(ctx->gpr[15], -16);   /* 045F8 ai $r15, $r15, -16 */
    ctx->gpr[65] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + -0x10);   /* 045FC lqd $r65, -0x10($r19) */
    ctx->gpr[24] = spu_ai(ctx->gpr[24], -16);   /* 04600 ai $r24, $r24, -16 */
    ctx->gpr[63] = spu_ls_read128(ctx, ctx->gpr[22]._u32[0] + 0x0);   /* 04604 lqd $r63, 0x0($r22) */
    ctx->gpr[19] = spu_ai(ctx->gpr[19], -32);   /* 04608 ai $r19, $r19, -32 */
    ctx->gpr[67] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + 0x0);   /* 0460C lqd $r67, 0x0($r15) */
    ctx->gpr[39] = spu_a(ctx->gpr[16], ctx->gpr[13]);   /* 04610 a $r39, $r16, $r13 */
    ctx->gpr[68] = spu_ls_read128(ctx, ctx->gpr[24]._u32[0] + 0x0);   /* 04614 lqd $r68, 0x0($r24) */
    ctx->gpr[37] = spu_clgt(ctx->gpr[15], ctx->gpr[28]);   /* 04618 clgt $r37, $r15, $r28 */
    ctx->gpr[66] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 0461C lqd $r66, 0x0($r19) */
    ctx->gpr[22] = spu_ai(ctx->gpr[22], 16);   /* 04620 ai $r22, $r22, 16 */
    ctx->gpr[54] = spu_ls_read128(ctx, ctx->gpr[13]._u32[0] + ctx->gpr[16]._u32[0]);   /* 04624 lqx $r54, $r13, $r16 */
    ctx->gpr[56] = spu_chx(ctx->gpr[13], ctx->gpr[16]);   /* 04628 chx $r56, $r13, $r16 */
    ctx->gpr[51] = spu_chx(ctx->gpr[17], ctx->gpr[39]);   /* 0462C chx $r51, $r17, $r39 */
    ctx->gpr[47] = spu_chx(ctx->gpr[21], ctx->gpr[39]);   /* 04630 chx $r47, $r21, $r39 */
    ctx->gpr[64] = spu_fm_lean(ctx->gpr[67], ctx->gpr[68]);   /* 04634 fm $r64, $r67, $r68 */
    ctx->gpr[62] = spu_shufb(ctx->gpr[65], ctx->gpr[66], ctx->gpr[30]);   /* 04638 shufb $r62, $r65, $r66, $r30 */
    ctx->gpr[43] = spu_chx(ctx->gpr[18], ctx->gpr[39]);   /* 0463C chx $r43, $r18, $r39 */
    ctx->gpr[61] = spu_shufb(ctx->gpr[64], ctx->gpr[32], ctx->gpr[31]);   /* 04640 shufb $r61, $r64, $r32, $r31 */
    ctx->gpr[60] = spu_fma_lean(ctx->gpr[63], ctx->gpr[62], ctx->gpr[61]);   /* 04644 fma $r60, $r63, $r62, $r61 */
    ctx->gpr[59] = spu_fm_lean(ctx->gpr[60], ctx->gpr[29]);   /* 04648 fm $r59, $r60, $r29 */
    ctx->gpr[12] = spu_fcgt_lean(ctx->gpr[59], ctx->gpr[27]);   /* 0464C fcgt $r12, $r59, $r27 */
    ctx->gpr[10] = spu_selb(ctx->gpr[27], ctx->gpr[59], ctx->gpr[12]);   /* 04650 selb $r10, $r27, $r59, $r12 */
    ctx->gpr[11] = spu_fcgt_lean(ctx->gpr[10], ctx->gpr[26]);   /* 04654 fcgt $r11, $r10, $r26 */
    ctx->gpr[8] = spu_selb(ctx->gpr[10], ctx->gpr[26], ctx->gpr[11]);   /* 04658 selb $r8, $r10, $r26, $r11 */
    ctx->gpr[7] = spu_cflts(ctx->gpr[8], 173);   /* 0465C cflts $r7, $r8, 173 */
    ctx->gpr[55] = spu_xshw(ctx->gpr[7]);   /* 04660 xshw $r55, $r7, $r0 */
    ctx->gpr[58] = spu_rotqbyi(ctx->gpr[7], 4);   /* 04664 rotqbyi $r58, $r7, 4 */
    ctx->gpr[57] = spu_rotqbyi(ctx->gpr[7], 8);   /* 04668 rotqbyi $r57, $r7, 8 */
    ctx->gpr[52] = spu_shufb(ctx->gpr[55], ctx->gpr[54], ctx->gpr[56]);   /* 0466C shufb $r52, $r55, $r54, $r56 */
    ctx->gpr[53] = spu_rotqbyi(ctx->gpr[7], 12);   /* 04670 rotqbyi $r53, $r7, 12 */
    ctx->gpr[50] = spu_xshw(ctx->gpr[58]);   /* 04674 xshw $r50, $r58, $r0 */
    ctx->gpr[46] = spu_xshw(ctx->gpr[57]);   /* 04678 xshw $r46, $r57, $r0 */
    spu_ls_write128(ctx, ctx->gpr[13]._u32[0] + ctx->gpr[16]._u32[0], ctx->gpr[52]);   /* 0467C stqx $r52, $r13, $r16 */
    ctx->gpr[42] = spu_xshw(ctx->gpr[53]);   /* 04680 xshw $r42, $r53, $r0 */
    ctx->gpr[49] = spu_ls_read128(ctx, ctx->gpr[17]._u32[0] + ctx->gpr[39]._u32[0]);   /* 04684 lqx $r49, $r17, $r39 */
    ctx->gpr[13] = spu_a(ctx->gpr[13], ctx->gpr[23]);   /* 04688 a $r13, $r13, $r23 */
    ctx->gpr[48] = spu_shufb(ctx->gpr[50], ctx->gpr[49], ctx->gpr[51]);   /* 0468C shufb $r48, $r50, $r49, $r51 */
    spu_ls_write128(ctx, ctx->gpr[17]._u32[0] + ctx->gpr[39]._u32[0], ctx->gpr[48]);   /* 04690 stqx $r48, $r17, $r39 */
    ctx->gpr[45] = spu_ls_read128(ctx, ctx->gpr[21]._u32[0] + ctx->gpr[39]._u32[0]);   /* 04694 lqx $r45, $r21, $r39 */
    ctx->gpr[44] = spu_shufb(ctx->gpr[46], ctx->gpr[45], ctx->gpr[47]);   /* 04698 shufb $r44, $r46, $r45, $r47 */
    spu_ls_write128(ctx, ctx->gpr[21]._u32[0] + ctx->gpr[39]._u32[0], ctx->gpr[44]);   /* 0469C stqx $r44, $r21, $r39 */
    ctx->gpr[41] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[39]._u32[0]);   /* 046A0 lqx $r41, $r18, $r39 */
    ctx->gpr[40] = spu_shufb(ctx->gpr[42], ctx->gpr[41], ctx->gpr[43]);   /* 046A4 shufb $r40, $r42, $r41, $r43 */
    spu_ls_write128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[39]._u32[0], ctx->gpr[40]);   /* 046A8 stqx $r40, $r18, $r39 */
