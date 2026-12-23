/* pc_walk_views.h -- which views have a decision (pc_walk.c), kept by the view object's address.
 *
 * A death or a load makes the game build its views anew, about four at a time and mostly at new addresses. The table used
 * to keep every address it had ever seen: after four deaths its 16 places were taken for good and no view got a decision
 * any more, so the city went back to the game's path for the rest of the session (found by reading, seen in the log of
 * recordings/city-deaths-on, 2026-12-23). Now a new view takes the place of the one not asked for longest, once that is
 * older than PWV_OLD questions; a view that is still in use is never put out.
 *
 * The main thread writes, the culling jobs' threads read a view's key. A place that changes hands loses its key first, and
 * a reader looks at the address again behind the key: it gets the key of the view it asked about, or 0 (the game's). */
#ifndef PC_WALK_VIEWS_H
#define PC_WALK_VIEWS_H
#include <stdint.h>
#include <string.h>

#define PWV_MAX 16u
#ifndef PWV_OLD
#define PWV_OLD 1024u       /* questions, a handful in a frame: more than 100 frames ago. A frame's jobs and tokens are long done */
#endif

typedef struct { volatile uint32_t view, key; int armed; uint32_t asked; struct city_cull_view v; } decision_t;    /* key 0: the view is the game's */
typedef struct { decision_t dec[PWV_MAX]; volatile uint32_t n; uint32_t asks, reused, full; } pwv_table;

/* the game asks for a view's culling (main thread, once a view and frame). NULL: it has no place yet */
static decision_t* pwv_ask(pwv_table* t, uint32_t view)
{
    t->asks++;
    for (uint32_t i = 0; i < t->n; i++) if (t->dec[i].view == view) { t->dec[i].asked = t->asks; return &t->dec[i]; }
    return NULL;
}
static decision_t* pwv_find(pwv_table* t, uint32_t view)
{
    for (uint32_t i = 0; i < t->n; i++) if (t->dec[i].view == view) return &t->dec[i];
    return NULL;
}
/* a place for a view that has none (main thread). NULL: all 16 are in use */
static decision_t* pwv_add(pwv_table* t, uint32_t view)
{
    const uint32_t n = t->n;
    decision_t* d = &t->dec[n < PWV_MAX ? n : 0u];
    if (n == PWV_MAX) {
        for (uint32_t i = 1; i < n; i++) if (t->asks - t->dec[i].asked > t->asks - d->asked) d = &t->dec[i];
        if (t->asks - d->asked < PWV_OLD) { t->full++; return NULL; }
        t->reused++;
        __atomic_store_n(&d->key, 0u, __ATOMIC_SEQ_CST);
        __atomic_store_n(&d->view, 0u, __ATOMIC_SEQ_CST);
    }
    d->armed = 0; d->asked = t->asks;
    memset(&d->v, 0, sizeof d->v);
    __atomic_store_n(&d->view, view, __ATOMIC_SEQ_CST);
    if (n < PWV_MAX) __atomic_store_n(&t->n, n + 1u, __ATOMIC_RELEASE);
    return d;
}
/* any thread */
static uint32_t pwv_key(const pwv_table* t, uint32_t view)
{
    const uint32_t n = __atomic_load_n(&t->n, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        const decision_t* d = &t->dec[i];
        if (__atomic_load_n(&d->view, __ATOMIC_SEQ_CST) != view) continue;
        const uint32_t key = __atomic_load_n(&d->key, __ATOMIC_SEQ_CST);
        return __atomic_load_n(&d->view, __ATOMIC_SEQ_CST) == view ? key : 0u;
    }
    return 0;
}
static uint32_t pwv_in_use(const pwv_table* t)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < t->n; i++) k += t->asks - t->dec[i].asked < PWV_OLD;
    return k;
}
#endif
