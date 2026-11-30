/* GENERATED (agent se1, work/bench/se1/gen_tr.py 0090ce80 2AF8 2D94): relocmod_0090ce80's SPU code 0x2AF8..0x2D94, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_reverb_native.c runs. */
    ctx->gpr[27] = spu_andi(ctx->gpr[35], 15);   /* 02AF8 andi $r27, $r35, 15 */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[35]._u32[0] + 0x10);   /* 02AFC lqd $r62, 0x10($r35) */
    ctx->gpr[25] = spu_andi(ctx->gpr[34], 15);   /* 02B00 andi $r25, $r34, 15 */
    ctx->gpr[9] = spu_ls_read128(ctx, ctx->gpr[35]._u32[0] + 0x0);   /* 02B04 lqd $r9, 0x0($r35) */
    ctx->gpr[42] = spu_andi(ctx->gpr[33], 15);   /* 02B08 andi $r42, $r33, 15 */
    ctx->gpr[61] = spu_ls_read128(ctx, ctx->gpr[34]._u32[0] + 0x10);   /* 02B0C lqd $r61, 0x10($r34) */
    ctx->gpr[40] = spu_andi(ctx->gpr[32], 15);   /* 02B10 andi $r40, $r32, 15 */
    ctx->gpr[2] = spu_ls_read128(ctx, ctx->gpr[34]._u32[0] + 0x0);   /* 02B14 lqd $r2, 0x0($r34) */
    ctx->gpr[64] = spu_ai(ctx->gpr[27], -16);   /* 02B18 ai $r64, $r27, -16 */
    ctx->gpr[26] = spu_ls_read128(ctx, ctx->gpr[33]._u32[0] + 0x10);   /* 02B1C lqd $r26, 0x10($r33) */
    ctx->gpr[7] = spu_ai(ctx->gpr[25], -16);   /* 02B20 ai $r7, $r25, -16 */
    ctx->gpr[3] = spu_ls_read128(ctx, ctx->gpr[33]._u32[0] + 0x0);   /* 02B24 lqd $r3, 0x0($r33) */
    ctx->gpr[24] = spu_ai(ctx->gpr[42], -16);   /* 02B28 ai $r24, $r42, -16 */
    ctx->gpr[29] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + 0x10);   /* 02B2C lqd $r29, 0x10($r32) */
    ctx->gpr[8] = spu_ai(ctx->gpr[40], -16);   /* 02B30 ai $r8, $r40, -16 */
    ctx->gpr[4] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + 0x0);   /* 02B34 lqd $r4, 0x0($r32) */
    ctx->gpr[75] = spu_fm_lean(ctx->gpr[88], ctx->gpr[86]);   /* 02B38 fm $r75, $r88, $r86 */
    ctx->gpr[73] = spu_shlqby(ctx->gpr[9], ctx->gpr[27]);   /* 02B3C shlqby $r73, $r9, $r27 */
    ctx->gpr[76] = spu_andi(ctx->gpr[37], 15);   /* 02B40 andi $r76, $r37, 15 */
    ctx->gpr[63] = spu_shlqby(ctx->gpr[2], ctx->gpr[25]);   /* 02B44 shlqby $r63, $r2, $r25 */
    ctx->gpr[10] = spu_andi(ctx->gpr[39], 15);   /* 02B48 andi $r10, $r39, 15 */
    ctx->gpr[28] = spu_rotqmby(ctx->gpr[62], ctx->gpr[64]);   /* 02B4C rotqmby $r28, $r62, $r64 */
    ctx->gpr[19] = spu_ai(ctx->gpr[76], -16);   /* 02B50 ai $r19, $r76, -16 */
    ctx->gpr[15] = spu_shlqby(ctx->gpr[3], ctx->gpr[42]);   /* 02B54 shlqby $r15, $r3, $r42 */
    ctx->gpr[20] = spu_ai(ctx->gpr[10], -16);   /* 02B58 ai $r20, $r10, -16 */
    ctx->gpr[12] = spu_rotqmby(ctx->gpr[61], ctx->gpr[7]);   /* 02B5C rotqmby $r12, $r61, $r7 */
    ctx->gpr[44] = spu_ai(ctx->gpr[44], 1);   /* 02B60 ai $r44, $r44, 1 */
    ctx->gpr[79] = spu_shlqby(ctx->gpr[4], ctx->gpr[40]);   /* 02B64 shlqby $r79, $r4, $r40 */
    ctx->gpr[23] = spu_or(ctx->gpr[73], ctx->gpr[28]);   /* 02B68 or $r23, $r73, $r28 */
    ctx->gpr[5] = spu_rotqmby(ctx->gpr[26], ctx->gpr[24]);   /* 02B6C rotqmby $r5, $r26, $r24 */
    ctx->gpr[17] = spu_rotqmby(ctx->gpr[29], ctx->gpr[8]);   /* 02B70 rotqmby $r17, $r29, $r8 */
    ctx->gpr[11] = spu_or(ctx->gpr[63], ctx->gpr[12]);   /* 02B74 or $r11, $r63, $r12 */
    ctx->gpr[18] = spu_ls_read128(ctx, ctx->gpr[37]._u32[0] + 0x10);   /* 02B7C lqd $r18, 0x10($r37) */
    ctx->gpr[69] = spu_or(ctx->gpr[15], ctx->gpr[5]);   /* 02B80 or $r69, $r15, $r5 */
    ctx->gpr[65] = spu_shufb(ctx->gpr[23], ctx->gpr[11], ctx->gpr[89]);   /* 02B84 shufb $r65, $r23, $r11, $r89 */
    ctx->gpr[6] = spu_or(ctx->gpr[79], ctx->gpr[17]);   /* 02B88 or $r6, $r79, $r17 */
    ctx->gpr[31] = spu_shufb(ctx->gpr[23], ctx->gpr[11], ctx->gpr[90]);   /* 02B8C shufb $r31, $r23, $r11, $r90 */
    ctx->gpr[15] = spu_sfi(ctx->gpr[76], 0);   /* 02B90 sfi $r15, $r76, 0 */
    ctx->gpr[21] = spu_ls_read128(ctx, ctx->gpr[37]._u32[0] + 0x0);   /* 02B94 lqd $r21, 0x0($r37) */
    ctx->gpr[14] = spu_shufb(ctx->gpr[69], ctx->gpr[6], ctx->gpr[89]);   /* 02B98 shufb $r14, $r69, $r6, $r89 */
    ctx->gpr[13] = spu_shufb(ctx->gpr[69], ctx->gpr[6], ctx->gpr[90]);   /* 02B9C shufb $r13, $r69, $r6, $r90 */
    ctx->gpr[69] = spu_sfi(ctx->gpr[27], 0);   /* 02BA0 sfi $r69, $r27, 0 */
    ctx->gpr[16] = spu_rotqmby(ctx->gpr[18], ctx->gpr[19]);   /* 02BA4 rotqmby $r16, $r18, $r19 */
    ctx->gpr[27] = spu_ai(ctx->gpr[38], 4);   /* 02BA8 ai $r27, $r38, 4 */
    ctx->gpr[74] = spu_ls_read128(ctx, ctx->gpr[39]._u32[0] + 0x10);   /* 02BAC lqd $r74, 0x10($r39) */
    ctx->gpr[19] = spu_sfi(ctx->gpr[25], 0);   /* 02BB0 sfi $r19, $r25, 0 */
    ctx->gpr[22] = spu_shufb(ctx->gpr[65], ctx->gpr[14], ctx->gpr[91]);   /* 02BB4 shufb $r22, $r65, $r14, $r91 */
    ctx->gpr[78] = spu_ori(ctx->gpr[21], 0);   /* 02BB8 ori $r78, $r21, 0 */
    ctx->gpr[43] = spu_shufb(ctx->gpr[65], ctx->gpr[14], ctx->gpr[92]);   /* 02BBC shufb $r43, $r65, $r14, $r92 */
    ctx->gpr[65] = spu_sfi(ctx->gpr[42], 0);   /* 02BC0 sfi $r65, $r42, 0 */
    ctx->gpr[68] = spu_shufb(ctx->gpr[31], ctx->gpr[13], ctx->gpr[91]);   /* 02BC4 shufb $r68, $r31, $r13, $r91 */
    ctx->gpr[25] = spu_sfi(ctx->gpr[40], 0);   /* 02BC8 sfi $r25, $r40, 0 */
    ctx->gpr[67] = spu_shufb(ctx->gpr[31], ctx->gpr[13], ctx->gpr[92]);   /* 02BCC shufb $r67, $r31, $r13, $r92 */
    ctx->gpr[71] = spu_fms_lean(ctx->gpr[87], ctx->gpr[22], ctx->gpr[75]);   /* 02BD0 fms $r71, $r87, $r22, $r75 */
    ctx->gpr[60] = spu_shlqby(ctx->gpr[21], ctx->gpr[76]);   /* 02BD4 shlqby $r60, $r21, $r76 */
    ctx->gpr[31] = spu_ai(ctx->gpr[83], 8);   /* 02BD8 ai $r31, $r83, 8 */
    ctx->gpr[36] = spu_ls_read128(ctx, ctx->gpr[39]._u32[0] + 0x0);   /* 02BDC lqd $r36, 0x0($r39) */
    ctx->gpr[42] = spu_ai(ctx->gpr[35], 16);   /* 02BE0 ai $r42, $r35, 16 */
    ctx->gpr[66] = spu_rotqmby(ctx->gpr[74], ctx->gpr[20]);   /* 02BE4 rotqmby $r66, $r74, $r20 */
    ctx->gpr[74] = spu_ai(ctx->gpr[82], 8);   /* 02BE8 ai $r74, $r82, 8 */
    ctx->gpr[11] = spu_rotqmby(ctx->gpr[85], ctx->gpr[15]);   /* 02BEC rotqmby $r11, $r85, $r15 */
    ctx->gpr[28] = spu_or(ctx->gpr[60], ctx->gpr[16]);   /* 02BF0 or $r28, $r60, $r16 */
    ctx->gpr[60] = spu_rotqmby(ctx->gpr[85], ctx->gpr[69]);   /* 02BF4 rotqmby $r60, $r85, $r69 */
    ctx->gpr[40] = spu_ai(ctx->gpr[32], 16);   /* 02BF8 ai $r40, $r32, 16 */
    ctx->gpr[58] = spu_cwd(ctx->gpr[80], 8);   /* 02BFC cwd $r58, $r80, 8 */
    ctx->gpr[41] = spu_fm_lean(ctx->gpr[88], ctx->gpr[71]);   /* 02C00 fm $r41, $r88, $r71 */
    ctx->gpr[77] = spu_cwd(ctx->gpr[83], 8);   /* 02C04 cwd $r77, $r83, 8 */
    ctx->gpr[39] = spu_ai(ctx->gpr[39], 16);   /* 02C08 ai $r39, $r39, 16 */
    ctx->gpr[59] = spu_shlqby(ctx->gpr[36], ctx->gpr[10]);   /* 02C0C shlqby $r59, $r36, $r10 */
    ctx->gpr[36] = spu_il(8);   /* 02C10 il $r36, 8 */
    ctx->gpr[13] = spu_rotqmby(ctx->gpr[85], ctx->gpr[19]);   /* 02C14 rotqmby $r13, $r85, $r19 */
    ctx->gpr[73] = spu_cwd(ctx->gpr[82], 8);   /* 02C18 cwd $r73, $r82, 8 */
    ctx->gpr[75] = spu_rotqmby(ctx->gpr[85], ctx->gpr[65]);   /* 02C1C rotqmby $r75, $r85, $r65 */
    ctx->gpr[14] = spu_or(ctx->gpr[59], ctx->gpr[66]);   /* 02C20 or $r14, $r59, $r66 */
    /* branch hint (ignored) */;   /* 02C24 hbrr 0x2D94, 0x2AE8 */
    ctx->gpr[72] = spu_fms_lean(ctx->gpr[87], ctx->gpr[43], ctx->gpr[41]);   /* 02C28 fms $r72, $r87, $r43, $r41 */
    ctx->gpr[63] = spu_cwd(ctx->gpr[81], 8);   /* 02C2C cwd $r63, $r81, 8 */
    ctx->gpr[66] = spu_ai(ctx->gpr[81], 8);   /* 02C30 ai $r66, $r81, 8 */
    ctx->gpr[16] = spu_rotqmby(ctx->gpr[85], ctx->gpr[25]);   /* 02C34 rotqmby $r16, $r85, $r25 */
    ctx->gpr[43] = spu_ai(ctx->gpr[34], 16);   /* 02C38 ai $r43, $r34, 16 */
    ctx->gpr[41] = spu_ai(ctx->gpr[33], 16);   /* 02C3C ai $r41, $r33, 16 */
    ctx->gpr[59] = spu_ceq(ctx->gpr[45], ctx->gpr[44]);   /* 02C40 ceq $r59, $r45, $r44 */
    ctx->gpr[70] = spu_fm_lean(ctx->gpr[88], ctx->gpr[72]);   /* 02C44 fm $r70, $r88, $r72 */
    ctx->gpr[7] = spu_shufb(ctx->gpr[71], ctx->gpr[72], ctx->gpr[89]);   /* 02C48 shufb $r7, $r71, $r72, $r89 */
    ctx->gpr[24] = spu_shufb(ctx->gpr[71], ctx->gpr[72], ctx->gpr[90]);   /* 02C4C shufb $r24, $r71, $r72, $r90 */
    ctx->gpr[64] = spu_fms_lean(ctx->gpr[87], ctx->gpr[68], ctx->gpr[70]);   /* 02C50 fms $r64, $r87, $r68, $r70 */
    ctx->gpr[86] = spu_fm_lean(ctx->gpr[88], ctx->gpr[64]);   /* 02C54 fm $r86, $r88, $r64 */
    ctx->gpr[86] = spu_fms_lean(ctx->gpr[87], ctx->gpr[67], ctx->gpr[86]);   /* 02C58 fms $r86, $r87, $r67, $r86 */
    ctx->gpr[62] = spu_shufb(ctx->gpr[64], ctx->gpr[86], ctx->gpr[89]);   /* 02C5C shufb $r62, $r64, $r86, $r89 */
    ctx->gpr[61] = spu_shufb(ctx->gpr[64], ctx->gpr[86], ctx->gpr[90]);   /* 02C60 shufb $r61, $r64, $r86, $r90 */
    ctx->gpr[4] = spu_shufb(ctx->gpr[7], ctx->gpr[62], ctx->gpr[92]);   /* 02C64 shufb $r4, $r7, $r62, $r92 */
    ctx->gpr[70] = spu_shufb(ctx->gpr[7], ctx->gpr[62], ctx->gpr[91]);   /* 02C68 shufb $r70, $r7, $r62, $r91 */
    ctx->gpr[5] = spu_shufb(ctx->gpr[24], ctx->gpr[61], ctx->gpr[91]);   /* 02C6C shufb $r5, $r24, $r61, $r91 */
    ctx->gpr[17] = spu_shufb(ctx->gpr[24], ctx->gpr[61], ctx->gpr[92]);   /* 02C70 shufb $r17, $r24, $r61, $r92 */
    ctx->gpr[3] = spu_fa_lean(ctx->gpr[70], ctx->gpr[4]);   /* 02C74 fa $r3, $r70, $r4 */
    ctx->gpr[26] = spu_fs_lean(ctx->gpr[70], ctx->gpr[4]);   /* 02C78 fs $r26, $r70, $r4 */
    ctx->gpr[29] = spu_fa_lean(ctx->gpr[5], ctx->gpr[3]);   /* 02C7C fa $r29, $r5, $r3 */
    ctx->gpr[2] = spu_fa_lean(ctx->gpr[5], ctx->gpr[26]);   /* 02C80 fa $r2, $r5, $r26 */
    ctx->gpr[8] = spu_fa_lean(ctx->gpr[17], ctx->gpr[29]);   /* 02C84 fa $r8, $r17, $r29 */
    ctx->gpr[9] = spu_fs_lean(ctx->gpr[2], ctx->gpr[17]);   /* 02C88 fs $r9, $r2, $r17 */
    ctx->gpr[71] = spu_fm_lean(ctx->gpr[8], ctx->gpr[98]);   /* 02C8C fm $r71, $r8, $r98 */
    ctx->gpr[12] = spu_fa_lean(ctx->gpr[9], ctx->gpr[28]);   /* 02C90 fa $r12, $r9, $r28 */
    ctx->gpr[21] = spu_fa_lean(ctx->gpr[4], ctx->gpr[71]);   /* 02C94 fa $r21, $r4, $r71 */
    ctx->gpr[72] = spu_fa_lean(ctx->gpr[5], ctx->gpr[71]);   /* 02C98 fa $r72, $r5, $r71 */
    ctx->gpr[79] = spu_rotqby(ctx->gpr[12], ctx->gpr[15]);   /* 02C9C rotqby $r79, $r12, $r15 */
    ctx->gpr[6] = spu_fa_lean(ctx->gpr[17], ctx->gpr[71]);   /* 02CA0 fa $r6, $r17, $r71 */
    ctx->gpr[7] = spu_fa_lean(ctx->gpr[70], ctx->gpr[71]);   /* 02CA4 fa $r7, $r70, $r71 */
    ctx->gpr[23] = spu_selb(ctx->gpr[79], ctx->gpr[18], ctx->gpr[11]);   /* 02CA8 selb $r23, $r79, $r18, $r11 */
    ctx->gpr[68] = spu_fa_lean(ctx->gpr[21], ctx->gpr[14]);   /* 02CAC fa $r68, $r21, $r14 */
    ctx->gpr[76] = spu_selb(ctx->gpr[78], ctx->gpr[79], ctx->gpr[11]);   /* 02CB0 selb $r76, $r78, $r79, $r11 */
    spu_ls_write128(ctx, ctx->gpr[37]._u32[0] + 0x10, ctx->gpr[23]);   /* 02CB4 stqd $r23, 0x10($r37) */
    ctx->gpr[67] = spu_fa_lean(ctx->gpr[72], ctx->gpr[14]);   /* 02CB8 fa $r67, $r72, $r14 */
    spu_ls_write128(ctx, ctx->gpr[37]._u32[0] + 0x0, ctx->gpr[76]);   /* 02CBC stqd $r76, 0x0($r37) */
    ctx->gpr[64] = spu_fa_lean(ctx->gpr[6], ctx->gpr[14]);   /* 02CC0 fa $r64, $r6, $r14 */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[35]._u32[0] + 0x10);   /* 02CC4 lqd $r62, 0x10($r35) */
    ctx->gpr[29] = spu_fa_lean(ctx->gpr[7], ctx->gpr[14]);   /* 02CC8 fa $r29, $r7, $r14 */
    ctx->gpr[24] = spu_ls_read128(ctx, ctx->gpr[35]._u32[0] + 0x0);   /* 02CCC lqd $r24, 0x0($r35) */
    ctx->gpr[37] = spu_ai(ctx->gpr[37], 16);   /* 02CD0 ai $r37, $r37, 16 */
    ctx->gpr[61] = spu_rotqby(ctx->gpr[68], ctx->gpr[69]);   /* 02CD4 rotqby $r61, $r68, $r69 */
    ctx->gpr[30] = spu_rotqby(ctx->gpr[67], ctx->gpr[19]);   /* 02CD8 rotqby $r30, $r67, $r19 */
    ctx->gpr[18] = spu_selb(ctx->gpr[61], ctx->gpr[62], ctx->gpr[60]);   /* 02CDC selb $r18, $r61, $r62, $r60 */
    ctx->gpr[3] = spu_selb(ctx->gpr[24], ctx->gpr[61], ctx->gpr[60]);   /* 02CE0 selb $r3, $r24, $r61, $r60 */
    ctx->gpr[23] = spu_rotqby(ctx->gpr[64], ctx->gpr[65]);   /* 02CE4 rotqby $r23, $r64, $r65 */
    spu_ls_write128(ctx, ctx->gpr[35]._u32[0] + 0x10, ctx->gpr[18]);   /* 02CE8 stqd $r18, 0x10($r35) */
    spu_ls_write128(ctx, ctx->gpr[35]._u32[0] + 0x0, ctx->gpr[3]);   /* 02CEC stqd $r3, 0x0($r35) */
    ctx->gpr[35] = spu_ori(ctx->gpr[42], 0);   /* 02CF0 ori $r35, $r42, 0 */
    ctx->gpr[26] = spu_ls_read128(ctx, ctx->gpr[80]._u32[0] + ctx->gpr[36]._u32[0]);   /* 02CF4 lqx $r26, $r80, $r36 */
    ctx->gpr[68] = spu_rotqby(ctx->gpr[29], ctx->gpr[25]);   /* 02CF8 rotqby $r68, $r29, $r25 */
    ctx->gpr[2] = spu_shufb(ctx->gpr[27], ctx->gpr[26], ctx->gpr[58]);   /* 02CFC shufb $r2, $r27, $r26, $r58 */
    spu_ls_write128(ctx, ctx->gpr[80]._u32[0] + ctx->gpr[36]._u32[0], ctx->gpr[2]);   /* 02D00 stqx $r2, $r80, $r36 */
    ctx->gpr[12] = spu_ls_read128(ctx, ctx->gpr[83]._u32[0] + ctx->gpr[36]._u32[0]);   /* 02D04 lqx $r12, $r83, $r36 */
    ctx->gpr[28] = spu_ls_read128(ctx, ctx->gpr[34]._u32[0] + 0x0);   /* 02D08 lqd $r28, 0x0($r34) */
    ctx->gpr[8] = spu_ls_read128(ctx, ctx->gpr[34]._u32[0] + 0x10);   /* 02D0C lqd $r8, 0x10($r34) */
    ctx->gpr[15] = spu_rotqby(ctx->gpr[12], ctx->gpr[31]);   /* 02D10 rotqby $r15, $r12, $r31 */
    ctx->gpr[10] = spu_selb(ctx->gpr[28], ctx->gpr[30], ctx->gpr[13]);   /* 02D14 selb $r10, $r28, $r30, $r13 */
    ctx->gpr[9] = spu_selb(ctx->gpr[30], ctx->gpr[8], ctx->gpr[13]);   /* 02D18 selb $r9, $r30, $r8, $r13 */
    spu_ls_write128(ctx, ctx->gpr[34]._u32[0] + 0x0, ctx->gpr[10]);   /* 02D1C stqd $r10, 0x0($r34) */
    ctx->gpr[17] = spu_ai(ctx->gpr[15], 4);   /* 02D20 ai $r17, $r15, 4 */
    spu_ls_write128(ctx, ctx->gpr[34]._u32[0] + 0x10, ctx->gpr[9]);   /* 02D24 stqd $r9, 0x10($r34) */
    ctx->gpr[34] = spu_ori(ctx->gpr[43], 0);   /* 02D28 ori $r34, $r43, 0 */
    ctx->gpr[78] = spu_shufb(ctx->gpr[17], ctx->gpr[12], ctx->gpr[77]);   /* 02D2C shufb $r78, $r17, $r12, $r77 */
    spu_ls_write128(ctx, ctx->gpr[83]._u32[0] + ctx->gpr[36]._u32[0], ctx->gpr[78]);   /* 02D30 stqx $r78, $r83, $r36 */
    ctx->gpr[21] = spu_ls_read128(ctx, ctx->gpr[82]._u32[0] + ctx->gpr[36]._u32[0]);   /* 02D34 lqx $r21, $r82, $r36 */
    ctx->gpr[76] = spu_ls_read128(ctx, ctx->gpr[33]._u32[0] + 0x0);   /* 02D38 lqd $r76, 0x0($r33) */
    ctx->gpr[4] = spu_ls_read128(ctx, ctx->gpr[33]._u32[0] + 0x10);   /* 02D3C lqd $r4, 0x10($r33) */
    ctx->gpr[5] = spu_rotqby(ctx->gpr[21], ctx->gpr[74]);   /* 02D40 rotqby $r5, $r21, $r74 */
    ctx->gpr[22] = spu_selb(ctx->gpr[76], ctx->gpr[23], ctx->gpr[75]);   /* 02D44 selb $r22, $r76, $r23, $r75 */
    ctx->gpr[20] = spu_selb(ctx->gpr[23], ctx->gpr[4], ctx->gpr[75]);   /* 02D48 selb $r20, $r23, $r4, $r75 */
    spu_ls_write128(ctx, ctx->gpr[33]._u32[0] + 0x0, ctx->gpr[22]);   /* 02D4C stqd $r22, 0x0($r33) */
    ctx->gpr[11] = spu_ai(ctx->gpr[5], 4);   /* 02D50 ai $r11, $r5, 4 */
    spu_ls_write128(ctx, ctx->gpr[33]._u32[0] + 0x10, ctx->gpr[20]);   /* 02D54 stqd $r20, 0x10($r33) */
    ctx->gpr[33] = spu_ori(ctx->gpr[41], 0);   /* 02D58 ori $r33, $r41, 0 */
    ctx->gpr[71] = spu_shufb(ctx->gpr[11], ctx->gpr[21], ctx->gpr[73]);   /* 02D5C shufb $r71, $r11, $r21, $r73 */
    spu_ls_write128(ctx, ctx->gpr[82]._u32[0] + ctx->gpr[36]._u32[0], ctx->gpr[71]);   /* 02D60 stqx $r71, $r82, $r36 */
    ctx->gpr[65] = spu_ls_read128(ctx, ctx->gpr[81]._u32[0] + ctx->gpr[36]._u32[0]);   /* 02D64 lqx $r65, $r81, $r36 */
    ctx->gpr[70] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + 0x0);   /* 02D68 lqd $r70, 0x0($r32) */
    ctx->gpr[69] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + 0x10);   /* 02D6C lqd $r69, 0x10($r32) */
    ctx->gpr[64] = spu_rotqby(ctx->gpr[65], ctx->gpr[66]);   /* 02D70 rotqby $r64, $r65, $r66 */
    ctx->gpr[6] = spu_selb(ctx->gpr[70], ctx->gpr[68], ctx->gpr[16]);   /* 02D74 selb $r6, $r70, $r68, $r16 */
    ctx->gpr[67] = spu_selb(ctx->gpr[68], ctx->gpr[69], ctx->gpr[16]);   /* 02D78 selb $r67, $r68, $r69, $r16 */
    spu_ls_write128(ctx, ctx->gpr[32]._u32[0] + 0x0, ctx->gpr[6]);   /* 02D7C stqd $r6, 0x0($r32) */
    ctx->gpr[62] = spu_ai(ctx->gpr[64], 4);   /* 02D80 ai $r62, $r64, 4 */
    spu_ls_write128(ctx, ctx->gpr[32]._u32[0] + 0x10, ctx->gpr[67]);   /* 02D84 stqd $r67, 0x10($r32) */
    ctx->gpr[32] = spu_ori(ctx->gpr[40], 0);   /* 02D88 ori $r32, $r40, 0 */
    ctx->gpr[60] = spu_shufb(ctx->gpr[62], ctx->gpr[65], ctx->gpr[63]);   /* 02D8C shufb $r60, $r62, $r65, $r63 */
    spu_ls_write128(ctx, ctx->gpr[81]._u32[0] + ctx->gpr[36]._u32[0], ctx->gpr[60]);   /* 02D90 stqx $r60, $r81, $r36 */
