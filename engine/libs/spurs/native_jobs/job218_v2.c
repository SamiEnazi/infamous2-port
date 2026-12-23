/* job218.c again for a processor without AVX (SSE4.1). Without the fused multiply-add a result may differ in its last digits */
#define NJ_V2 1
#define wws_nmod_218 wws_nmod_218_v2
#include "job218.c"
