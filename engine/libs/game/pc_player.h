/* pc_player.h -- somebody plays by himself, for films and test runs (pc_player.c); nothing of it runs without PS3_PC_PLAYER */
#ifndef PC_PLAYER_H
#define PC_PLAYER_H
#include <stdint.h>
int  pc_player_on(void);
int  pc_player_frame(uint32_t cole);                     /* the game's thread, with the guns' own frame; 1 = he plays */
void pc_player_turn(float* yaw, float* pitch);           /* what he turns the view by in this picture */
#endif
