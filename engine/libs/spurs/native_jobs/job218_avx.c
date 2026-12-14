/* job218.c again for a processor with AVX but without AVX2 / FMA3 (Sandy / Ivy Bridge, as the #15 player's i7-3770):
 * the SSE4.1 twin's formulas (job218_v2.c), VEX-encoded, the fused multiply-add's doubles four lanes at a time. The
 * same results as job218_v2.c, bit for bit. wws_njob.c takes it in the v2 table when the CPU has AVX
 * (PS3_NATIVE_J218_AVX=0: the plain SSE4.1 twin). */
#define NJ_V2 1
#define NJ_AVX1 1
#define wws_nmod_218 wws_nmod_218_avx
#include "job218.c"
