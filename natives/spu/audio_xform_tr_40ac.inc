/* GENERATED (agent se3, work/bench/se3/gen_tr3.py 008f7300 40AC 4114): relocmod_008f7300's SPU code 0x40AC..0x4114, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_xform_native.c runs. */
    ctx->gpr[78] = spu_ls_read128(ctx, ctx->gpr[10]._u32[0] + 0x10);   /* 040AC lqd $r78, 0x10($r10) */
    ctx->gpr[77] = spu_ls_read128(ctx, ctx->gpr[32]._u32[0] + ctx->gpr[12]._u32[0]);   /* 040B0 lqx $r77, $r32, $r12 */
    ctx->gpr[76] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x10);   /* 040B4 lqd $r76, 0x10($r9) */
    ctx->gpr[75] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x0);   /* 040B8 lqd $r75, 0x0($r9) */
    ctx->gpr[66] = spu_rotqmby(ctx->gpr[21], ctx->gpr[15]);   /* 040C0 rotqmby $r66, $r21, $r15 */
    ctx->gpr[74] = spu_rotqmby(ctx->gpr[78], ctx->gpr[13]);   /* 040C4 rotqmby $r74, $r78, $r13 */
    ctx->gpr[73] = spu_shlqby(ctx->gpr[77], ctx->gpr[5]);   /* 040C8 shlqby $r73, $r77, $r5 */
    ctx->gpr[72] = spu_rotqmby(ctx->gpr[76], ctx->gpr[20]);   /* 040CC rotqmby $r72, $r76, $r20 */
    ctx->gpr[71] = spu_shlqby(ctx->gpr[75], ctx->gpr[11]);   /* 040D0 shlqby $r71, $r75, $r11 */
    ctx->gpr[11] = spu_or(ctx->gpr[73], ctx->gpr[74]);   /* 040D4 or $r11, $r73, $r74 */
    ctx->gpr[70] = spu_or(ctx->gpr[71], ctx->gpr[72]);   /* 040D8 or $r70, $r71, $r72 */
    ctx->gpr[69] = spu_shufb(ctx->gpr[11], ctx->gpr[70], ctx->gpr[22]);   /* 040DC shufb $r69, $r11, $r70, $r22 */
    ctx->gpr[8] = spu_shufb(ctx->gpr[70], ctx->gpr[11], ctx->gpr[22]);   /* 040E0 shufb $r8, $r70, $r11, $r22 */
    ctx->gpr[65] = spu_rotqby(ctx->gpr[69], ctx->gpr[15]);   /* 040E4 rotqby $r65, $r69, $r15 */
    ctx->gpr[61] = spu_rotqby(ctx->gpr[8], ctx->gpr[17]);   /* 040E8 rotqby $r61, $r8, $r17 */
    ctx->gpr[64] = spu_selb(ctx->gpr[77], ctx->gpr[65], ctx->gpr[66]);   /* 040EC selb $r64, $r77, $r65, $r66 */
    ctx->gpr[13] = spu_selb(ctx->gpr[65], ctx->gpr[78], ctx->gpr[66]);   /* 040F0 selb $r13, $r65, $r78, $r66 */
    spu_ls_write128(ctx, ctx->gpr[32]._u32[0] + ctx->gpr[12]._u32[0], ctx->gpr[64]);   /* 040F4 stqx $r64, $r32, $r12 */
    spu_ls_write128(ctx, ctx->gpr[10]._u32[0] + 0x10, ctx->gpr[13]);   /* 040F8 stqd $r13, 0x10($r10) */
    ctx->gpr[63] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x0);   /* 040FC lqd $r63, 0x0($r9) */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x10);   /* 04100 lqd $r62, 0x10($r9) */
    ctx->gpr[60] = spu_selb(ctx->gpr[63], ctx->gpr[61], ctx->gpr[19]);   /* 04104 selb $r60, $r63, $r61, $r19 */
    ctx->gpr[59] = spu_selb(ctx->gpr[61], ctx->gpr[62], ctx->gpr[19]);   /* 04108 selb $r59, $r61, $r62, $r19 */
    spu_ls_write128(ctx, ctx->gpr[9]._u32[0] + 0x0, ctx->gpr[60]);   /* 0410C stqd $r60, 0x0($r9) */
    spu_ls_write128(ctx, ctx->gpr[9]._u32[0] + 0x10, ctx->gpr[59]);   /* 04110 stqd $r59, 0x10($r9) */
