/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f4300 C4 10C): relocmod_008f4300's SPU code 0xC4..0x10C, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_biquad_native.c runs. */
    ctx->gpr[38] = spu_ls_read128(ctx, ctx->gpr[14]._u32[0] + 0x0);   /* 000C4 lqd $r38, 0x0($r14) */
    ctx->gpr[32] = spu_cwd(ctx->gpr[14], 0);   /* 000C8 cwd $r32, $r14, 0 */
    ctx->gpr[35] = spu_rotqby(ctx->gpr[38], ctx->gpr[14]);   /* 000CC rotqby $r35, $r38, $r14 */
    ctx->gpr[37] = spu_fa_lean(ctx->gpr[35], ctx->gpr[10]);   /* 000D0 fa $r37, $r35, $r10 */
    ctx->gpr[10] = spu_shlqbyi(ctx->gpr[15], 0);   /* 000D4 shlqbyi $r10, $r15, 0 */
    ctx->gpr[36] = spu_fm_lean(ctx->gpr[18], ctx->gpr[37]);   /* 000D8 fm $r36, $r18, $r37 */
    ctx->gpr[34] = spu_fma_lean(ctx->gpr[13], ctx->gpr[15], ctx->gpr[36]);   /* 000E0 fma $r34, $r13, $r15, $r36 */
    ctx->gpr[15] = spu_shlqbyi(ctx->gpr[35], 0);   /* 000E4 shlqbyi $r15, $r35, 0 */
    ctx->gpr[33] = spu_fma_lean(ctx->gpr[7], ctx->gpr[9], ctx->gpr[34]);   /* 000E8 fma $r33, $r7, $r9, $r34 */
    ctx->gpr[9] = spu_shlqbyi(ctx->gpr[8], 0);   /* 000EC shlqbyi $r9, $r8, 0 */
    ctx->gpr[31] = spu_fma_lean(ctx->gpr[11], ctx->gpr[8], ctx->gpr[33]);   /* 000F0 fma $r31, $r11, $r8, $r33 */
    ctx->gpr[8] = spu_ori(ctx->gpr[31], 0);   /* 000F8 ori $r8, $r31, 0 */
    ctx->gpr[29] = spu_shufb(ctx->gpr[31], ctx->gpr[38], ctx->gpr[32]);   /* 000FC shufb $r29, $r31, $r38, $r32 */
    spu_ls_write128(ctx, ctx->gpr[14]._u32[0] + 0x0, ctx->gpr[29]);   /* 00100 stqd $r29, 0x0($r14) */
    ctx->gpr[14] = spu_ai(ctx->gpr[14], 4);   /* 00104 ai $r14, $r14, 4 */
    ctx->gpr[28] = spu_clgt(ctx->gpr[17], ctx->gpr[14]);   /* 00108 clgt $r28, $r17, $r14 */
