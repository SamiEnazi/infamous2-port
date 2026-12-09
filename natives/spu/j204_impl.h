/* (mg64, 2026-12-09) Which job 204 native a Linux module registers when it has both (tools/rebuild_win.py builds both on
 * Linux unless PORT_J204_DECK=1 / =0 picks one at build time):
 *   job204_native.c      the Steam Deck's job 204 (PR #119 + edge-gpu jw2 / jw3): exact (PS3RECOMP_NATIVE_J204=2: 0 jobs
 *                        differ), no native draw lists;
 *   job204_native_win.c  v0.6.4's (v0.6.3's job 204 + the PC renderer's native draw lists, PS3_PC_RENDER bit 4): in
 *                        v0.6.4's own build 4.6-5.6 % of the jobs' command blocks differ from the lifted job's
 *                        (PS3RECOMP_NATIVE_J204=2, with and without the PC renderer; agent mg64).
 * PS3_J204_IMPL=deck | lists picks one; unset: deck on a Steam Deck (DMI board vendor Valve, product Jupiter / Galileo;
 * PS3RECOMP_DECK=0|1 forces the check), lists elsewhere (v0.6.4's choice). Read once, at the module's load. */
#ifndef J204_IMPL_H
#define J204_IMPL_H
#include "deck_host.h"
static int j204_impl_deck(void)   /* 1 = the Deck's job 204, 0 = v0.6.4's lists */
{
    const char* e = getenv("PS3_J204_IMPL");
    if (e && !strcmp(e, "deck")) return 1;
    if (e && !strcmp(e, "lists")) return 0;
    return nat_is_steam_deck();
}
#endif
    return deck;
}
#endif
