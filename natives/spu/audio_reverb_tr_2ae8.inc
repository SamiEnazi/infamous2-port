/* GENERATED (agent se1, work/bench/se1/gen_tr.py 0090ce80 2AE8 2AF8): relocmod_0090ce80's SPU code 0x2AE8..0x2AF8, each
 * instruction as spu_lifter.py lifts it (no dead-store or speculative rewriting): the exact form audio_reverb_native.c runs. */
    ctx->gpr[42] = spu_ai(ctx->gpr[80], 8);   /* 02AE8 ai $r42, $r80, 8 */
    ctx->gpr[40] = spu_ls_read128(ctx, ctx->gpr[80]._u32[0] + ctx->gpr[36]._u32[0]);   /* 02AEC lqx $r40, $r80, $r36 */
    ctx->gpr[38] = spu_rotqby(ctx->gpr[40], ctx->gpr[42]);   /* 02AF4 rotqby $r38, $r40, $r42 */
