/* pc_guns_sound.h -- the sounds of Cole's guns: made by this file's own arithmetic (no recording, nothing of the game), once at the
 * start on a thread of its own, and mixed into the port's sound behind the game's own ports (cellAudio.c).
 *
 * What is heard is read from pc_guns.h; nobody has to call anything. PS3_PC_GUNS_SOUND=0 turns it off, 1..200 = its volume in percent. */
#ifndef PC_GUNS_SOUND_H
#define PC_GUNS_SOUND_H
#include "../game/pc_guns.h"
#ifdef __cplusplus
extern "C" {
#endif
/* the mixing thread, once a block: adds to `out` (left, right, ...; 48 kHz). The guns off: one compare */
void pc_guns_sound_mix(float* out, int frames);
float pc_effects_volume(void);           /* the player's own choice in the game's menu: effects, 0 .. 1 */

/* the parts, for the test program */
int  pc_guns_sound_make(void);                                                          /* all sounds, at once; 1 = done */
void pc_guns_sound_feed(const pc_guns_state* st, const pc_shot* shot, int n);           /* what is new becomes voices */
void pc_guns_sound_render(float* out, int frames, float volume);
const float* pc_guns_sound_get(int kind, int which, int* samples, const char** name);   /* 0 = no more */
#ifdef __cplusplus
}
#endif
#endif
