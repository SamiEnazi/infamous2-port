/* GENERATED (agent se1, work/bench/se1/gen_tr.py 0090ce80 22C0 2334): relocmod_0090ce80's SPU code 0x22C0..0x2334, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_reverb_native.c runs. */
    ctx->gpr[50] = spu_il(4);   /* 022C0 il $r50, 4 */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + 0x0);   /* 022C4 lqd $r62, 0x0($r20) */
    ctx->gpr[17] = spu_ai(ctx->gpr[18], 4);   /* 022C8 ai $r17, $r18, 4 */
    ctx->gpr[60] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + 0x0);   /* 022CC lqd $r60, 0x0($r18) */
    ctx->gpr[16] = spu_il(12);   /* 022D0 il $r16, 12 */
    ctx->gpr[61] = spu_cwd(ctx->gpr[18], 0);   /* 022D4 cwd $r61, $r18, 0 */
    ctx->gpr[10] = spu_ai(ctx->gpr[19], 12);   /* 022D8 ai $r10, $r19, 12 */
    ctx->gpr[53] = spu_cwd(ctx->gpr[18], 4);   /* 022DC cwd $r53, $r18, 4 */
    ctx->gpr[14] = spu_ai(ctx->gpr[14], 1);   /* 022E0 ai $r14, $r14, 1 */
    ctx->gpr[49] = spu_cwd(ctx->gpr[20], 0);   /* 022E4 cwd $r49, $r20, 0 */
    ctx->gpr[45] = spu_ceq(ctx->gpr[101], ctx->gpr[14]);   /* 022E8 ceq $r45, $r101, $r14 */
    ctx->gpr[11] = spu_rotqby(ctx->gpr[62], ctx->gpr[20]);   /* 022EC rotqby $r11, $r62, $r20 */
    ctx->gpr[55] = spu_rotqby(ctx->gpr[60], ctx->gpr[18]);   /* 022F0 rotqby $r55, $r60, $r18 */
    ctx->gpr[58] = spu_shufb(ctx->gpr[11], ctx->gpr[60], ctx->gpr[61]);   /* 022F4 shufb $r58, $r11, $r60, $r61 */
    spu_ls_write128(ctx, ctx->gpr[18]._u32[0] + 0x0, ctx->gpr[58]);   /* 022F8 stqd $r58, 0x0($r18) */
    ctx->gpr[13] = spu_ls_read128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[50]._u32[0]);   /* 022FC lqx $r13, $r18, $r50 */
    ctx->gpr[57] = spu_ls_read128(ctx, ctx->gpr[19]._u32[0] + ctx->gpr[16]._u32[0]);   /* 02300 lqx $r57, $r19, $r16 */
    ctx->gpr[15] = spu_rotqby(ctx->gpr[13], ctx->gpr[17]);   /* 02304 rotqby $r15, $r13, $r17 */
    ctx->gpr[56] = spu_rotqby(ctx->gpr[57], ctx->gpr[10]);   /* 02308 rotqby $r56, $r57, $r10 */
    ctx->gpr[54] = spu_fs_lean(ctx->gpr[11], ctx->gpr[15]);   /* 0230C fs $r54, $r11, $r15 */
    ctx->gpr[48] = spu_fma_lean(ctx->gpr[54], ctx->gpr[56], ctx->gpr[55]);   /* 02310 fma $r48, $r54, $r56, $r55 */
    ctx->gpr[51] = spu_shufb(ctx->gpr[48], ctx->gpr[13], ctx->gpr[53]);   /* 02314 shufb $r51, $r48, $r13, $r53 */
    spu_ls_write128(ctx, ctx->gpr[18]._u32[0] + ctx->gpr[50]._u32[0], ctx->gpr[51]);   /* 0231C stqx $r51, $r18, $r50 */
    ctx->gpr[18] = spu_ai(ctx->gpr[18], 8);   /* 02320 ai $r18, $r18, 8 */
    ctx->gpr[47] = spu_ls_read128(ctx, ctx->gpr[20]._u32[0] + 0x0);   /* 02324 lqd $r47, 0x0($r20) */
    ctx->gpr[46] = spu_shufb(ctx->gpr[48], ctx->gpr[47], ctx->gpr[49]);   /* 02328 shufb $r46, $r48, $r47, $r49 */
    spu_ls_write128(ctx, ctx->gpr[20]._u32[0] + 0x0, ctx->gpr[46]);   /* 0232C stqd $r46, 0x0($r20) */
    ctx->gpr[20] = spu_ai(ctx->gpr[20], 4);   /* 02330 ai $r20, $r20, 4 */
