/* pc_stats.c -- the counters and switches of pc_stats.h. Rows are only ever added: a reader takes the count (acquire) and may
 * read every row below it. */
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ps3_settings.h"
#include <string.h>

struct row { const char *group, *name, *what; int kind; uint64_t seen; float ring[PC_STATS_WINDOW]; };
static struct row s_row[PC_STATS_MAX];
static uint64_t s_slot[PC_STATS_MAX + 1][8] __attribute__((aligned(64)));      /* a cache line each: threads count beside each other */
static struct { const char *env, *group, *what; pc_switch_fn set; volatile int on; int was; } s_sw[PC_SWITCHES_MAX];
static volatile int s_rows, s_switches, s_lock;
static volatile uint64_t s_frames;
static void (*s_fn[16])(void);
static volatile int s_fns;

static void lock(void)   { while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) { } }
static void unlock(void) { __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE); }

int pc_stats_count(void)      { return __atomic_load_n(&s_rows, __ATOMIC_ACQUIRE); }
int pc_switches_count(void)   { return __atomic_load_n(&s_switches, __ATOMIC_ACQUIRE); }
uint64_t pc_stats_frames(void) { return __atomic_load_n(&s_frames, __ATOMIC_ACQUIRE); }

int pc_stats_find(const char* group, const char* name)
{
    const int n = pc_stats_count();
    for (int i = 0; i < n; i++) if (!strcmp(s_row[i].group, group) && !strcmp(s_row[i].name, name)) return i;
    return -1;
}
uint64_t* pc_stat_slot(const char* group, const char* name, const char* what, int kind)
{
    if (!group || !name) return s_slot[PC_STATS_MAX];
    lock();
    int i = pc_stats_find(group, name);
    if (i < 0 && s_rows < PC_STATS_MAX) {
        i = s_rows;
        s_row[i].group = group; s_row[i].name = name; s_row[i].what = what ? what : ""; s_row[i].kind = kind;
        __atomic_store_n(&s_rows, i + 1, __ATOMIC_RELEASE);
    }
    unlock();
    return s_slot[i < 0 ? PC_STATS_MAX : i];
}
void pc_switch_add(const char* env, const char* group, const char* what, int on, pc_switch_fn set)
{
    if (!env) return;
    lock();
    int i = 0;
    while (i < s_switches && strcmp(s_sw[i].env, env)) i++;
    if (i == s_switches && i < PC_SWITCHES_MAX) {
        s_sw[i].env = env; s_sw[i].group = group ? group : ""; s_sw[i].what = what ? what : "";
        s_sw[i].set = set; s_sw[i].on = s_sw[i].was = on != 0;
        __atomic_store_n(&s_switches, i + 1, __ATOMIC_RELEASE);
    }
    unlock();
}
int pc_switches_get(int i, struct pc_switch_view* o)
{
    if (i < 0 || i >= pc_switches_count()) return 0;
    o->env = s_sw[i].env; o->group = s_sw[i].group; o->what = s_sw[i].what;
    o->on = s_sw[i].on; o->was = s_sw[i].was; o->live = s_sw[i].set != NULL;
    return 1;
}
int pc_switch_set(int i, int on)
{
    if (i < 0 || i >= pc_switches_count()) return -1;
    on = on != 0;
    ps3_setting_setenv(s_sw[i].env, on ? "1" : "0");
    s_sw[i].on = on;
    if (!s_sw[i].set) return 0;
    s_sw[i].set(on);
    return 1;
}

void pc_stats_on_frame(void (*fn)(void))
{
    lock();
    if (fn && s_fns < 16) { s_fn[s_fns] = fn; __atomic_store_n(&s_fns, s_fns + 1, __ATOMIC_RELEASE); }
    unlock();
}

void pc_stats_frame(void)
{
    const int fns = __atomic_load_n(&s_fns, __ATOMIC_ACQUIRE);
    for (int i = 0; i < fns; i++) s_fn[i]();
    const int n = pc_stats_count();
    const uint32_t at = (uint32_t)(s_frames % PC_STATS_WINDOW);
    for (int i = 0; i < n; i++) {
        struct row* r = &s_row[i];
        const uint64_t v = __atomic_load_n(&s_slot[i][0], __ATOMIC_RELAXED);
        r->ring[at] = r->kind == PC_STAT_LEVEL ? (float)v : (float)(v - r->seen);
        r->seen = v;
    }
    __atomic_store_n(&s_frames, s_frames + 1u, __ATOMIC_RELEASE);
}
int pc_stats_get(int i, struct pc_stat_view* o)
{
    if (i < 0 || i >= pc_stats_count()) return 0;
    const struct row* r = &s_row[i];
    const uint64_t f = pc_stats_frames();
    const uint32_t n = f < PC_STATS_WINDOW ? (uint32_t)f : PC_STATS_WINDOW;
    double sum = 0, worst = 0;
    for (uint32_t k = 0; k < n; k++) { const double v = r->ring[k]; sum += v; if (v > worst) worst = v; }
    o->group = r->group; o->name = r->name; o->what = r->what; o->kind = r->kind;
    o->last = f ? r->ring[(f - 1u) % PC_STATS_WINDOW] : 0.0; o->avg = n ? sum / n : 0.0; o->worst = worst;
    o->total = __atomic_load_n(&s_slot[i][0], __ATOMIC_RELAXED);
    return 1;
}
int pc_stats_history(int i, float* out, int cap)
{
    if (i < 0 || i >= pc_stats_count() || cap <= 0) return 0;
    const uint64_t f = pc_stats_frames();
    uint32_t n = f < PC_STATS_WINDOW ? (uint32_t)f : PC_STATS_WINDOW;
    if (n > (uint32_t)cap) n = (uint32_t)cap;
    for (uint32_t k = 0; k < n; k++) out[k] = s_row[i].ring[(f - n + k) % PC_STATS_WINDOW];
    return (int)n;
}
