/* job218.c again for a processor with AVX but without AVX2 / FMA3 (Sandy / Ivy Bridge, as an i7-3770): the output loop works on
 * eight joints at once. wws_njob.c takes it in the v2 table when the CPU has AVX (PS3_NATIVE_J218_AVX=0: job218_v2.c). */
#define NJ_V2 1
#define NJ_AVX1 1
#define wws_nmod_218 wws_nmod_218_avx
#include "job218.c"
