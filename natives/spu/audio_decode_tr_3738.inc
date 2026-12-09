/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 3738 37A4): relocmod_008f7300's SPU code 0x3738..0x37A4, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[42] = spu_il(8);   /* 03738 il $r42, 8 */
    ctx->gpr[66] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + 0x0);   /* 0373C lqd $r66, 0x0($r15) */
    ctx->gpr[63] = spu_ai(ctx->gpr[14], 8);   /* 03740 ai $r63, $r14, 8 */
    ctx->gpr[65] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + 0x0);   /* 03744 lqd $r65, 0x0($r14) */
    ctx->gpr[64] = spu_il(4);   /* 03748 il $r64, 4 */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[42]._u32[0]);   /* 0374C lqx $r62, $r14, $r42 */
    ctx->gpr[60] = spu_ai(ctx->gpr[15], 4);   /* 03750 ai $r60, $r15, 4 */
    ctx->gpr[52] = spu_cwd(ctx->gpr[14], 0);   /* 03754 cwd $r52, $r14, 0 */
    ctx->gpr[59] = spu_ls_read128(ctx, ctx->gpr[15]._u32[0] + ctx->gpr[64]._u32[0]);   /* 03758 lqx $r59, $r15, $r64 */
    ctx->gpr[48] = spu_cwd(ctx->gpr[14], 8);   /* 0375C cwd $r48, $r14, 8 */
    ctx->gpr[61] = spu_rotqby(ctx->gpr[66], ctx->gpr[15]);   /* 03764 rotqby $r61, $r66, $r15 */
    ctx->gpr[15] = spu_a(ctx->gpr[15], ctx->gpr[56]);   /* 03768 a $r15, $r15, $r56 */
    ctx->gpr[53] = spu_rotqby(ctx->gpr[65], ctx->gpr[14]);   /* 0376C rotqby $r53, $r65, $r14 */
    ctx->gpr[57] = spu_rotqby(ctx->gpr[62], ctx->gpr[63]);   /* 03770 rotqby $r57, $r62, $r63 */
    ctx->gpr[55] = spu_rotqby(ctx->gpr[59], ctx->gpr[60]);   /* 03774 rotqby $r55, $r59, $r60 */
    ctx->gpr[58] = spu_fm_lean(ctx->gpr[53], ctx->gpr[61]);   /* 03778 fm $r58, $r53, $r61 */
    ctx->gpr[54] = spu_fm_lean(ctx->gpr[57], ctx->gpr[61]);   /* 0377C fm $r54, $r57, $r61 */
    ctx->gpr[47] = spu_fms_lean(ctx->gpr[57], ctx->gpr[55], ctx->gpr[58]);   /* 03780 fms $r47, $r57, $r55, $r58 */
    ctx->gpr[51] = spu_fma_lean(ctx->gpr[53], ctx->gpr[55], ctx->gpr[54]);   /* 03784 fma $r51, $r53, $r55, $r54 */
    ctx->gpr[49] = spu_shufb(ctx->gpr[51], ctx->gpr[65], ctx->gpr[52]);   /* 03788 shufb $r49, $r51, $r65, $r52 */
    spu_ls_write128(ctx, ctx->gpr[14]._u32[0] + 0x0, ctx->gpr[49]);   /* 0378C stqd $r49, 0x0($r14) */
    ctx->gpr[46] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[42]._u32[0]);   /* 03790 lqx $r46, $r14, $r42 */
    ctx->gpr[43] = spu_shufb(ctx->gpr[47], ctx->gpr[46], ctx->gpr[48]);   /* 03794 shufb $r43, $r47, $r46, $r48 */
    spu_ls_write128(ctx, ctx->gpr[14]._u32[0] + ctx->gpr[42]._u32[0], ctx->gpr[43]);   /* 03798 stqx $r43, $r14, $r42 */
    ctx->gpr[14] = spu_ai(ctx->gpr[14], -16);   /* 0379C ai $r14, $r14, -16 */
    ctx->gpr[41] = spu_clgt(ctx->gpr[32], ctx->gpr[14]);   /* 037A0 clgt $r41, $r32, $r14 */
