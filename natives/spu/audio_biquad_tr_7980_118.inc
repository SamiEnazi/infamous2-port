/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 00907980 118 154): relocmod_00907980's SPU code 0x118..0x154, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_biquad_native.c runs. */
    ctx->gpr[47] = spu_fm_lean(ctx->gpr[17], ctx->gpr[15]);   /* 00118 fm $r47, $r17, $r15 */
    ctx->gpr[48] = spu_ls_read128(ctx, ctx->gpr[8]._u32[0] + 0x0);   /* 0011C lqd $r48, 0x0($r8) */
    ctx->gpr[15] = spu_ori(ctx->gpr[12], 0);   /* 00120 ori $r15, $r12, 0 */
    ctx->gpr[43] = spu_cwd(ctx->gpr[8], 0);   /* 00124 cwd $r43, $r8, 0 */
    ctx->gpr[6] = spu_rotqby(ctx->gpr[48], ctx->gpr[8]);   /* 00128 rotqby $r6, $r48, $r8 */
    ctx->gpr[46] = spu_fma_lean(ctx->gpr[20], ctx->gpr[6], ctx->gpr[47]);   /* 0012C fma $r46, $r20, $r6, $r47 */
    ctx->gpr[45] = spu_fma_lean(ctx->gpr[18], ctx->gpr[12], ctx->gpr[46]);   /* 00130 fma $r45, $r18, $r12, $r46 */
    ctx->gpr[44] = spu_fma_lean(ctx->gpr[19], ctx->gpr[14], ctx->gpr[45]);   /* 00138 fma $r44, $r19, $r14, $r45 */
    ctx->gpr[14] = spu_shlqbyi(ctx->gpr[11], 0);   /* 0013C shlqbyi $r14, $r11, 0 */
    ctx->gpr[3] = spu_fma_lean(ctx->gpr[16], ctx->gpr[11], ctx->gpr[44]);   /* 00140 fma $r3, $r16, $r11, $r44 */
    ctx->gpr[41] = spu_shufb(ctx->gpr[3], ctx->gpr[48], ctx->gpr[43]);   /* 00144 shufb $r41, $r3, $r48, $r43 */
    spu_ls_write128(ctx, ctx->gpr[8]._u32[0] + 0x0, ctx->gpr[41]);   /* 00148 stqd $r41, 0x0($r8) */
    ctx->gpr[8] = spu_ai(ctx->gpr[8], 4);   /* 0014C ai $r8, $r8, 4 */
    ctx->gpr[40] = spu_clgt(ctx->gpr[9], ctx->gpr[8]);   /* 00150 clgt $r40, $r9, $r8 */
