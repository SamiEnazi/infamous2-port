/* job204.c again for a processor with AVX but without AVX2 / FMA3 (Sandy / Ivy Bridge): the same results bit for bit, the fused
 * multiply-add in its form (native/lists, 2026-12-14). */
#define J4_TWIN_AVX 1
#define wws_nmod_204 wws_nmod_204_avx
#define wws_204_run_at wws_204_run_at_avx
#define wws_204_check wws_204_check_avx
#include "job204.c"
