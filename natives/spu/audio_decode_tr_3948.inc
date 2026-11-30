/* GENERATED (agent se2, work/bench/se2/gen_tr2.py 008f7300 3948 39AC): relocmod_008f7300's SPU code 0x3948..0x39AC, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_decode_native.c runs. */
    ctx->gpr[10] = spu_a(ctx->gpr[10], ctx->gpr[11]);   /* 03948 a $r10, $r10, $r11 */
    ctx->gpr[69] = spu_ls_read128(ctx, ctx->gpr[9]._u32[0] + 0x0);   /* 0394C lqd $r69, 0x0($r9) */
    ctx->gpr[70] = spu_ls_read128(ctx, ctx->gpr[8]._u32[0] + 0x0);   /* 03950 lqd $r70, 0x0($r8) */
    ctx->gpr[71] = spu_sf(ctx->gpr[11], ctx->gpr[10]);   /* 03954 sf $r71, $r11, $r10 */
    ctx->gpr[53] = spu_clgt(ctx->gpr[23], ctx->gpr[71]);   /* 03958 clgt $r53, $r23, $r71 */
    ctx->gpr[68] = spu_shufb(ctx->gpr[69], ctx->gpr[70], ctx->gpr[20]);   /* 0395C shufb $r68, $r69, $r70, $r20 */
    ctx->gpr[67] = spu_shufb(ctx->gpr[69], ctx->gpr[70], ctx->gpr[21]);   /* 03960 shufb $r67, $r69, $r70, $r21 */
    ctx->gpr[65] = spu_shufb(ctx->gpr[69], ctx->gpr[70], ctx->gpr[29]);   /* 03964 shufb $r65, $r69, $r70, $r29 */
    ctx->gpr[66] = spu_shufb(ctx->gpr[69], ctx->gpr[70], ctx->gpr[28]);   /* 03968 shufb $r66, $r69, $r70, $r28 */
    ctx->gpr[64] = spu_fa_lean(ctx->gpr[67], ctx->gpr[68]);   /* 0396C fa $r64, $r67, $r68 */
    ctx->gpr[63] = spu_fs_lean(ctx->gpr[65], ctx->gpr[66]);   /* 03970 fs $r63, $r65, $r66 */
    spu_ls_write128(ctx, ctx->gpr[9]._u32[0] + 0x0, ctx->gpr[64]);   /* 03974 stqd $r64, 0x0($r9) */
    ctx->gpr[9] = spu_ai(ctx->gpr[9], -16);   /* 03978 ai $r9, $r9, -16 */
    ctx->gpr[62] = spu_ls_read128(ctx, ctx->gpr[12]._u32[0] + 0x0);   /* 0397C lqd $r62, 0x0($r12) */
    ctx->gpr[12] = spu_a(ctx->gpr[12], ctx->gpr[11]);   /* 03980 a $r12, $r12, $r11 */
    ctx->gpr[60] = spu_shufb(ctx->gpr[63], ctx->gpr[63], ctx->gpr[14]);   /* 03984 shufb $r60, $r63, $r63, $r14 */
    ctx->gpr[58] = spu_shufb(ctx->gpr[63], ctx->gpr[63], ctx->gpr[15]);   /* 03988 shufb $r58, $r63, $r63, $r15 */
    ctx->gpr[61] = spu_shufb(ctx->gpr[62], ctx->gpr[62], ctx->gpr[17]);   /* 0398C shufb $r61, $r62, $r62, $r17 */
    ctx->gpr[59] = spu_shufb(ctx->gpr[62], ctx->gpr[62], ctx->gpr[18]);   /* 03990 shufb $r59, $r62, $r62, $r18 */
    ctx->gpr[55] = spu_fm_lean(ctx->gpr[60], ctx->gpr[61]);   /* 03994 fm $r55, $r60, $r61 */
    ctx->gpr[57] = spu_fm_lean(ctx->gpr[58], ctx->gpr[59]);   /* 03998 fm $r57, $r58, $r59 */
    ctx->gpr[54] = spu_fma_lean(ctx->gpr[55], ctx->gpr[26], ctx->gpr[57]);   /* 0399C fma $r54, $r55, $r26, $r57 */
    spu_ls_write128(ctx, ctx->gpr[8]._u32[0] + 0x0, ctx->gpr[54]);   /* 039A4 stqd $r54, 0x0($r8) */
    ctx->gpr[8] = spu_ai(ctx->gpr[8], -16);   /* 039A8 ai $r8, $r8, -16 */
