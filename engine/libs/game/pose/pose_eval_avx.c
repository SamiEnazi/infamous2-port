/* pose_eval.c for processors with AVX but no AVX2 / FMA3 (Sandy and Ivy Bridge) */
#define NJ_V2 1
#define NJ_AVX1 1
#define PP_API pp_api_avx
#include "pose_eval.c"
