/* pc_fp_air.h -- first person: the air that rushes past his ears (pc_fp_air.c). Made by this file's own arithmetic, no recording and nothing of the game. */
#ifndef PC_FP_AIR_H
#define PC_FP_AIR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* the mixing thread, once a block: adds to `out` (left, right, ...; 48 kHz). He stands, or it is third person: one compare */
void pc_fp_air_mix(float* out, int frames);
/* the part without the game, for the test program: fast 0 .. 1.3, side -1 .. 1 (from where the air comes) */
void pc_fp_air_render(float* out, int frames, float fast, float side, float volume);
#ifdef __cplusplus
}
#endif
#endif
