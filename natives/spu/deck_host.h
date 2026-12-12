/* (mg64, 2026-12-09) natives' own Steam Deck check (a native cannot import the engine's ps3_host_is_steam_deck): DMI
 * board vendor Valve, product Jupiter (LCD) or Galileo (OLED); PS3RECOMP_DECK=0|1 forces it (the engine's rule). */
#ifndef NAT_DECK_HOST_H
#define NAT_DECK_HOST_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int nat_is_steam_deck(void)
{
    const char* f = getenv("PS3RECOMP_DECK");
    if (f && (f[0] == '0' || f[0] == '1') && !f[1]) return f[0] == '1';
    int deck = 0;
#if defined(__linux__)
    char ven[32] = "", prod[32] = "";
    FILE* v = fopen("/sys/class/dmi/id/board_vendor", "r");
    if (v) { if (!fgets(ven, sizeof ven, v)) ven[0] = 0; fclose(v); }
    FILE* p = fopen("/sys/class/dmi/id/product_name", "r");
    if (p) { if (!fgets(prod, sizeof prod, p)) prod[0] = 0; fclose(p); }
    ven[strcspn(ven, "\r\n")] = 0; prod[strcspn(prod, "\r\n")] = 0;
    deck = !strcmp(ven, "Valve") && (!strcmp(prod, "Jupiter") || !strcmp(prod, "Galileo"));
#endif
    return deck;
}
#endif
