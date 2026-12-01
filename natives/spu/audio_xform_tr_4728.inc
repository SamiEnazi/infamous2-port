/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 4728 47E8): relocmod_008f7300's SPU code 0x4728..0x47E8, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[22] = spu_ai(ctx->gpr[22], -16);   /* 04728 ai $r22, $r22, -16 */
    ctx->gpr[57] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x10);   /* 0472C lqd $r57, 0x10($r19) */
    ctx->gpr[71] = spu_a(ctx->gpr[26], ctx->gpr[20]);   /* 04730 a $r71, $r26, $r20 */
    ctx->gpr[56] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + 0x0);   /* 04734 lqd $r56, 0x0($r19) */
    ctx->gpr[20] = spu_a(ctx->gpr[20], ctx->gpr[25]);   /* 04738 a $r20, $r20, $r25 */
    ctx->gpr[53] = spu_ls_read128(ctx, ctx->gpr[23]._u32[0] + 0x0);   /* 0473C lqd $r53, 0x0($r23) */
    ctx->gpr[19] = spu_ai(ctx->gpr[19], 32);   /* 04740 ai $r19, $r19, 32 */
    ctx->gpr[55] = spu_ls_read128(ctx, ctx->gpr[22]._u32[0] + 0x0);   /* 04744 lqd $r55, 0x0($r22) */
    ctx->gpr[23] = spu_ai(ctx->gpr[23], 16);   /* 04748 ai $r23, $r23, 16 */
    ctx->gpr[52] = spu_ls_read128(ctx, ctx->gpr[17]._u32[0] + 0x0);   /* 0474C lqd $r52, 0x0($r17) */
    ctx->gpr[17] = spu_ai(ctx->gpr[17], 16);   /* 04750 ai $r17, $r17, 16 */
    ctx->gpr[40] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + 0x0);   /* 04754 lqd $r40, 0x0($r15) */
    ctx->gpr[9] = spu_chd(ctx->gpr[15], 0);   /* 0475C chd $r9, $r15, 0 */
    ctx->gpr[70] = spu_clgt(ctx->gpr[28], ctx->gpr[17]);   /* 04760 clgt $r70, $r28, $r17 */
    ctx->gpr[54] = spu_shufb(ctx->gpr[56], ctx->gpr[57], ctx->gpr[32]);   /* 04764 shufb $r54, $r56, $r57, $r32 */
    ctx->gpr[39] = spu_chx(ctx->gpr[15], ctx->gpr[18]);   /* 04768 chx $r39, $r15, $r18 */
    ctx->gpr[51] = spu_shufb(ctx->gpr[55], ctx->gpr[34], ctx->gpr[33]);   /* 0476C shufb $r51, $r55, $r34, $r33 */
    ctx->gpr[79] = spu_chx(ctx->gpr[15], ctx->gpr[21]);   /* 04770 chx $r79, $r15, $r21 */
    ctx->gpr[50] = spu_fm_lean(ctx->gpr[53], ctx->gpr[54]);   /* 04774 fm $r50, $r53, $r54 */
    ctx->gpr[75] = spu_chx(ctx->gpr[16], ctx->gpr[71]);   /* 04778 chx $r75, $r16, $r71 */
    ctx->gpr[49] = spu_fms_lean(ctx->gpr[52], ctx->gpr[51], ctx->gpr[50]);   /* 0477C fms $r49, $r52, $r51, $r50 */
    ctx->gpr[48] = spu_fm_lean(ctx->gpr[49], ctx->gpr[31]);   /* 04780 fm $r48, $r49, $r31 */
    ctx->gpr[47] = spu_fcgt_lean(ctx->gpr[48], ctx->gpr[29]);   /* 04784 fcgt $r47, $r48, $r29 */
    ctx->gpr[45] = spu_selb(ctx->gpr[29], ctx->gpr[48], ctx->gpr[47]);   /* 04788 selb $r45, $r29, $r48, $r47 */
    ctx->gpr[46] = spu_fcgt_lean(ctx->gpr[45], ctx->gpr[27]);   /* 0478C fcgt $r46, $r45, $r27 */
    ctx->gpr[44] = spu_selb(ctx->gpr[45], ctx->gpr[27], ctx->gpr[46]);   /* 04790 selb $r44, $r45, $r27, $r46 */
    ctx->gpr[43] = spu_cflts(ctx->gpr[44], 173);   /* 04794 cflts $r43, $r44, 173 */
    ctx->gpr[41] = spu_xshw(ctx->gpr[43]);   /* 04798 xshw $r41, $r43, $r0 */
    ctx->gpr[42] = spu_rotqbyi(ctx->gpr[43], 4);   /* 0479C rotqbyi $r42, $r43, 4 */
    ctx->gpr[4] = spu_rotqbyi(ctx->gpr[43], 8);   /* 047A0 rotqbyi $r4, $r43, 8 */
    ctx->gpr[24] = spu_shufb(ctx->gpr[41], ctx->gpr[40], ctx->gpr[9]);   /* 047A4 shufb $r24, $r41, $r40, $r9 */
    ctx->gpr[5] = spu_rotqbyi(ctx->gpr[43], 12);   /* 047A8 rotqbyi $r5, $r43, 12 */
    ctx->gpr[3] = spu_xshw(ctx->gpr[42]);   /* 047AC xshw $r3, $r42, $r0 */
    ctx->gpr[78] = spu_xshw(ctx->gpr[4]);   /* 047B0 xshw $r78, $r4, $r0 */
    spu_ls_write128(ctx, ctx->gpr[15]._u32[0] + 0x0, ctx->gpr[24]);   /* 047B4 stqd $r24, 0x0($r15) */
    ctx->gpr[74] = spu_xshw(ctx->gpr[5]);   /* 047B8 xshw $r74, $r5, $r0 */
    ctx->gpr[6] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[18]._u32[0]);   /* 047BC lqx $r6, $r15, $r18 */
    ctx->gpr[2] = spu_shufb(ctx->gpr[3], ctx->gpr[6], ctx->gpr[39]);   /* 047C0 shufb $r2, $r3, $r6, $r39 */
    spu_ls_write128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[18]._u32[0], ctx->gpr[2]);   /* 047C4 stqx $r2, $r15, $r18 */
    ctx->gpr[77] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[21]._u32[0]);   /* 047C8 lqx $r77, $r15, $r21 */
    ctx->gpr[76] = spu_shufb(ctx->gpr[78], ctx->gpr[77], ctx->gpr[79]);   /* 047CC shufb $r76, $r78, $r77, $r79 */
    spu_ls_write128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[21]._u32[0], ctx->gpr[76]);   /* 047D4 stqx $r76, $r15, $r21 */
    ctx->gpr[15] = spu_a(ctx->gpr[15], ctx->gpr[25]);   /* 047D8 a $r15, $r15, $r25 */
    ctx->gpr[73] = spu_ls_read128(ctx, ctx->gpr[16]._u32[0] + ctx->gpr[71]._u32[0]);   /* 047DC lqx $r73, $r16, $r71 */
    ctx->gpr[72] = spu_shufb(ctx->gpr[74], ctx->gpr[73], ctx->gpr[75]);   /* 047E0 shufb $r72, $r74, $r73, $r75 */
    spu_ls_write128(ctx, ctx->gpr[16]._u32[0] + ctx->gpr[71]._u32[0], ctx->gpr[72]);   /* 047E4 stqx $r72, $r16, $r71 */
