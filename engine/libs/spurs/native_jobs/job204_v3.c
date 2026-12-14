/* job204.c again for a processor with AVX2 and FMA3: the same results bit for bit, the fused
 * multiply-add in its form (native/lists, 2026-12-14). */
#define J4_TWIN_V3 1
#define wws_nmod_204 wws_nmod_204_v3
#define wws_204_run_at wws_204_run_at_v3
#define wws_204_check wws_204_check_v3
#include "job204.c"
