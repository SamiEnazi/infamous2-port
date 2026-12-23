/* pc_shadow.h -- the sun shadow's refresh schedule, for code that draws into the shadow maps itself (pc/gpu, R2b).
 *
 * `view` is the guest address of a cascade's view object (what a cull job's header names as its view). All of these
 * answer for the frame being built, on the thread that builds it, after the game's 0x2F4A8C has run for the view. */
#ifndef PC_SHADOW_H
#define PC_SHADOW_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

int  pc_shadow_install(void);                   /* 1 = its hooks are in; 0 = off or not possible: inf2_shadowcache.c */
int  pc_shadow_filters(uint32_t view);          /* 1 = of what passes the view's culling only a part is drawn in this frame, or
                                                 * nothing: the cull jobs ask for every draw (pc_shadow_filter.h). Code that
                                                 * culls by itself leaves such a view to them, or asks the same way */
void pc_shadow_city_changed(void);              /* something of the city changed: the kept maps are redrawn (any thread) */

#ifdef __cplusplus
}
#endif
#endif
