/* inf2_guns_page.h -- the Weapons tab in the game's powers menu, and the next gun / next bullet on the D-pad (inf2_guns_page.c). */
#ifndef INF2_GUNS_PAGE_H
#define INF2_GUNS_PAGE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct ppu_context;
void inf2_guns_page_install(void);                       /* after inf2_menu_install: it goes behind that one's hooks */
uint16_t pc_guns_page_pad(uint16_t buttons);             /* cellPad.c: the buttons to keep from the title */
void pc_guns_page_play(struct ppu_context* ctx);         /* cheats.cpp, after Cole's own update: the swap and its message */
#ifdef __cplusplus
}
#endif
#endif
