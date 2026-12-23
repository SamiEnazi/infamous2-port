/* pc_stats.h -- one place where every system says how much it did, and where it can be switched off.
 *
 * Read by the debug tool (F4), the benchmark and the logs. Counts, not times, wherever possible: a count is the same on
 * every PC.
 *
 * A counter:   static uint64_t* s_n;                                          once, at install:
 *              s_n = pc_stat_slot("World", "updates run", "objects updated this frame", PC_STAT_COUNT);
 *              pc_stat_add(s_n, 1);                                           any thread; add sums, not one by one in a hot loop
 * A level:     pc_stat_set(slot, value);                                      what is there now (objects, megabytes)
 * A switch:    pc_switch_add("PS3_PC_BLEND", "World", "smooth drawing between updates", on, pcb_set);
 *              set == NULL: takes effect at the next start only.
 *
 * Slots live for the whole run; the same group + name gives the same slot. Nothing here allocates or waits.
 */
#ifndef PC_STATS_H
#define PC_STATS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { PC_STAT_COUNT, PC_STAT_LEVEL, PC_STAT_US };          /* per frame; as it stands; microseconds per frame */
enum { PC_STATS_MAX = 512, PC_SWITCHES_MAX = 192, PC_STATS_WINDOW = 128 };

uint64_t* pc_stat_slot(const char* group, const char* name, const char* what, int kind);     /* never NULL (table full: a slot nobody reads) */
static inline void pc_stat_add(uint64_t* slot, uint64_t n) { __atomic_fetch_add(slot, n, __ATOMIC_RELAXED); }
static inline void pc_stat_set(uint64_t* slot, uint64_t v) { __atomic_store_n(slot, v, __ATOMIC_RELAXED); }

typedef void (*pc_switch_fn)(int on);
void pc_switch_add(const char* env, const char* group, const char* what, int on, pc_switch_fn set);

/* ---- the readers ---- */
struct pc_stat_view {
    const char *group, *name, *what;
    int kind;
    double last, avg, worst;                                /* the last frame; over the last PC_STATS_WINDOW frames */
    uint64_t total;                                         /* since the start (a level: now): two readings and the frames between give an average */
};
struct pc_switch_view { const char *env, *group, *what; int on, was, live; };   /* was: at the start; live: takes effect at once */

int      pc_stats_count(void);
int      pc_stats_get(int i, struct pc_stat_view* out);     /* 0 = no such row */
int      pc_stats_find(const char* group, const char* name);        /* -1 = none */
int      pc_stats_history(int i, float* out, int cap);  /* its last frames, oldest first (at most PC_STATS_WINDOW); returns how many */
int      pc_switches_count(void);
int      pc_switches_get(int i, struct pc_switch_view* out);
int      pc_switch_set(int i, int on);                      /* sets the variable too; 1 = at once, 0 = at the next start, -1 = no such row */
void     pc_stats_frame(void);                              /* once a presented frame, one thread */
uint64_t pc_stats_frames(void);
/* for a system without a frame function of its own: called by pc_stats_frame, on its thread, before the frame is taken */
void     pc_stats_on_frame(void (*fn)(void));

#ifdef __cplusplus
}
#endif
#endif
