/* test_ps3_stopped.c -- the watchdog for a game that stands still, with stand-ins for the threads' places. About 8 s.
 * argv[1] = an empty folder. */
#include "ps3emu/pc_stats.h"
#include "ps3emu/ps3_stopped.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
static int s_bad, s_looks;
#define OK(c) do { if (!(c)) { s_bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)
int ps3_setting_setenv(const char* k, const char* v) { (void)k; (void)v; return 0; }
int ps3_stall_text(char* b, int n) { return snprintf(b, (size_t)n, "THREADS HERE"); }
int ppu_stall_main_where(char* b, int n, int depth) { return snprintf(b, (size_t)n, "main: rip=func_00%d depth %d", ++s_looks, depth); }
double ppu_stall_main_cpu_ms(void) { return s_looks * 160.0; }
void ps3_stopped_mkdir(const char* d) { CreateDirectoryA(d, NULL); }
static char t[70000];
static int rd(const char* dir, const char* name)
{
    char p[600]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE* f = fopen(p, "rb"); if (!f) return 0;
    t[fread(t, 1, sizeof t - 1, f)] = 0; fclose(f); return 1;
}
int main(int c, char** v)
{
    if (c < 2) return 2;
    char p[600]; snprintf(p, sizeof p, "%s/stopped.txt", v[1]);
    CreateDirectoryA(v[1], NULL);
    FILE* f = fopen(p, "wb"); fputs("the run before", f); fclose(f);
    _putenv("PS3_STOPPED=2");
    ps3_stopped_dir(v[1]);
    ps3_stopped_start(); ps3_stopped_start();
    Sleep(3500);
    OK(!ps3_stopped_seen() && s_looks == 0);            /* no frame yet: the game is still starting */
    for (int i = 0; i < 9; i++) pc_stats_frame();
    Sleep(5200);                                        /* 9 frames, then nothing */
    OK(ps3_stopped_seen() && s_looks == 6);
    OK(rd(v[1], "stopped.txt") && strstr(t, "after 9 frames") && strstr(t, "func_006 depth 12") && strstr(t, "round in a loop") && strstr(t, "THREADS HERE") && !strstr(t, "went on"));
    OK(rd(v[1], "stopped-before.txt") && !strcmp(t, "the run before"));
    pc_stats_frame(); Sleep(1300);
    OK(rd(v[1], "stopped.txt") && strstr(t, "went on again after about") && strstr(t, "func_006"));
    OK(s_looks == 6);                                   /* once a run */
    printf("stopped: %d wrong\n", s_bad);
    return s_bad != 0;
}
