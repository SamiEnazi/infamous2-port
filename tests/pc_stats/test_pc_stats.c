/* The counters and switches (engine/libs/video/pc_stats.c): sums from several threads, windows, switches. No game.
 * clang -std=gnu17 -O1 tests/pc_stats/test_pc_stats.c -o t -lpthread && ./t */
#include "../../engine/libs/video/pc_stats.c"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
static int bad;
#define CHECK(c) do { if (!(c)) { bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)
static int s_set = -1;
static void set(int on) { s_set = on; }
static void* work(void* p) { uint64_t* s = pc_stat_slot("T", "sum", "", PC_STAT_COUNT); (void)p; for (int i = 0; i < 100000; i++) pc_stat_add(s, 1); return NULL; }
int main(void)
{
    struct pc_stat_view v; struct pc_switch_view w; pthread_t t[8];
    uint64_t *a = pc_stat_slot("G", "a", "x", PC_STAT_COUNT), *l = pc_stat_slot("G", "l", "y", PC_STAT_LEVEL);
    CHECK(a != l && pc_stat_slot("G", "a", "again", PC_STAT_COUNT) == a && pc_stats_count() == 2);
    CHECK(pc_stats_get(0, &v) && v.avg == 0.0 && v.last == 0.0);
    for (int f = 1; f <= 300; f++) { pc_stat_add(a, f == 299 ? 50u : 10u); pc_stat_set(l, 7); pc_stats_frame(); }
    CHECK(pc_stats_get(0, &v) && v.last == 10.0 && v.worst == 50.0 && v.avg > 10.2 && v.avg < 10.4 && v.total == 3040u);
    CHECK(pc_stats_get(1, &v) && v.last == 7.0 && v.avg == 7.0 && v.total == 7u);
    CHECK(!pc_stats_get(2, &v) && !pc_stats_get(-1, &v) && pc_stats_find("G", "l") == 1 && pc_stats_find("G", "z") == -1);
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, work, NULL);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    CHECK(pc_stats_get(pc_stats_find("T", "sum"), &v) && v.total == 800000u);
    pc_switch_add("PS3_PC_T1", "G", "live", 1, set); pc_switch_add("PS3_PC_T2", "G", "later", 0, NULL); pc_switch_add("PS3_PC_T1", "G", "again", 0, NULL);
    CHECK(pc_switches_count() == 2 && pc_switch_set(0, 0) == 1 && s_set == 0 && pc_switch_set(1, 1) == 0 && pc_switch_set(2, 1) == -1);
    CHECK(pc_switches_get(0, &w) && !w.on && w.was && w.live && pc_switches_get(1, &w) && w.on && !w.was && !w.live && !strcmp(getenv("PS3_PC_T2"), "1"));
    static char names[600][8];
    for (int i = 0; i < 600; i++) { snprintf(names[i], 8, "n%d", i); pc_stat_add(pc_stat_slot("F", names[i], "", PC_STAT_COUNT), 1); }
    CHECK(pc_stats_count() == PC_STATS_MAX && pc_stat_slot("F", "more", "", 0) == pc_stat_slot(NULL, NULL, NULL, 0));
    printf(bad ? "FAILED: %d\n" : "ok\n", bad);
    return bad != 0;
}
