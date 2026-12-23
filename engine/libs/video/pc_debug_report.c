/* pc_debug_report.c -- the debug tool's report as text (pc_debug.h). Runs on the report's own thread; no game, no Vulkan. */
#include "../../include/ps3emu/pc_debug.h"
#include "../../include/ps3emu/pc_stats.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void pc_dbg_put(pc_dbg_text* t, const char* fmt, ...)
{
    if (!t->cap || t->n + 1u >= t->cap) return;
    va_list ap; va_start(ap, fmt);
    const int k = vsnprintf(t->p + t->n, t->cap - t->n, fmt, ap);
    va_end(ap);
    if (k > 0) t->n = t->n + (size_t)k < t->cap ? t->n + (size_t)k : t->cap - 1u;
    t->p[t->n] = 0;
}

void pc_dbg_report_limits(pc_dbg_text* t)
{
    pc_dbg_frame f[PC_DBG_WINDOW];
    const int n = pc_dbg_frames(f, PC_DBG_WINDOW);
    pc_dbg_limit l;
    pc_dbg_limits(f, n, &l);
    pc_dbg_put(t, "== What limits the frame (the last %d frames)\n%s. %s\n", n, pc_dbg_limit_name(l.what), pc_dbg_limit_help(l.what));
    if (n < 8) return;
    float worst = 0; double draws = 0;
    for (int i = 0; i < n; i++) { if (f[i].ms > worst) worst = f[i].ms; draws += f[i].draws; }
    pc_dbg_put(t, "frame %.2f ms (longest %.1f), %.0f fps, %.0f draws a frame\nmain thread %.2f ms, draw thread %.2f ms, graphics card ", l.ms, worst,
               l.ms > 0 ? 1000.0f / l.ms : 0.0f, draws / n, l.main_ms, l.draw_ms);
    if (l.gpu_ms > 0) pc_dbg_put(t, "%.2f ms\n", l.gpu_ms); else pc_dbg_put(t, "not measured (dynamic resolution is off)\n");
    pc_dbg_put(t, "waits: graphics card %.2f ms, frame cap %.2f ms, screen %.2f ms\n", l.gpu_wait_ms, l.cap_ms, l.screen_ms);
}

/* the rows by group, in the order the groups came */
void pc_dbg_report_stats(pc_dbg_text* t)
{
    const int n = pc_stats_count();
    pc_dbg_put(t, "\n== Work a frame (last frame, average and worst of the last %d; %llu frames so far)\n", PC_STATS_WINDOW, (unsigned long long)pc_stats_frames());
    if (!n) pc_dbg_put(t, "no system reports its work in this build\n");
    uint8_t done[PC_STATS_MAX];
    memset(done, 0, sizeof done);
    for (int i = 0; i < n; i++) {
        struct pc_stat_view g, v;
        if (done[i] || !pc_stats_get(i, &g)) continue;
        pc_dbg_put(t, "%s\n", g.group);
        for (int j = i; j < n; j++) {
            if (done[j] || !pc_stats_get(j, &v) || strcmp(v.group, g.group)) continue;
            done[j] = 1;
            if (v.kind == PC_STAT_US) pc_dbg_put(t, "  %-34s %9.3f ms %9.3f ms %9.3f ms   %s\n", v.name, v.last / 1e3, v.avg / 1e3, v.worst / 1e3, v.what);
            else pc_dbg_put(t, "  %-34s %9.0f    %9.1f    %9.0f    %s%s\n", v.name, v.last, v.avg, v.worst, v.what, v.kind == PC_STAT_LEVEL ? " (as it stands)" : "");
        }
    }
}

void pc_dbg_report_switches(pc_dbg_text* t)
{
    const int n = pc_switches_count();
    int k = 0;
    struct pc_switch_view s;
    pc_dbg_put(t, "\n== Switches that are off, changed now, or set by a variable (%d in all)\n", n);
    for (int i = 0; i < n; i++) {
        if (!pc_switches_get(i, &s)) continue;
        const char* e = getenv(s.env);
        if (s.on && s.on == s.was && !(e && *e)) continue;
        pc_dbg_put(t, "  %-30s %-3s  %s: %s%s%s\n", s.env, s.on ? "on" : "off", s.group, s.what, s.on != s.was ? " [changed in this tool]" : "",
                   e && *e && s.on == s.was ? " [set by the variable]" : "");
        k++;
    }
    if (!k) pc_dbg_put(t, "  none\n");
}

void pc_dbg_report_freezes(pc_dbg_text* t)
{
    pc_dbg_freeze z[PC_DBG_FREEZES];
    const int n = pc_dbg_freezes(z, PC_DBG_FREEZES);
    pc_dbg_put(t, "\n== Freezes (over %.0f ms and %.1f times the usual frame), newest first\n", PC_DBG_FREEZE_MS, PC_DBG_FREEZE_X);
    if (!n) pc_dbg_put(t, "  none while the tool was watching\n");
    for (int i = 0; i < n; i++) {
        char line[256], when[16] = "";
        const time_t c = (time_t)z[i].clock;
        struct tm tm;
#ifdef _WIN32
        if (localtime_s(&tm, &c) == 0) strftime(when, sizeof when, "%H:%M:%S", &tm);
#else
        if (localtime_r(&c, &tm)) strftime(when, sizeof when, "%H:%M:%S", &tm);
#endif
        pc_dbg_put(t, "  #%u at %s: %.0f ms (usually %.1f)\n", z[i].number, when, z[i].f.ms, z[i].usual_ms);
        for (int k = 0; pc_dbg_freeze_line(&z[i], k, line, sizeof line); k++) pc_dbg_put(t, "      %s\n", line);
    }
}

static int same(char a, char b)
{
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    if (a == '\\') a = '/';
    if (b == '\\') b = '/';
    return a == b;
}
int pc_dbg_scrub(char* text, const char* what, const char* with)
{
    const size_t w = what ? strlen(what) : 0, k = with ? strlen(with) : 0;
    if (w < 3) return 0;                                /* (`with` is cut to the length of `what`: it is done in place) */
    int n = 0;
    char* o = text;
    for (const char* p = text; *p;) {
        size_t i = 0;
        while (i < w && p[i] && same(p[i], what[i])) i++;
        if (i == w) { for (size_t c = 0; c < k && c < w; c++) *o++ = with[c]; p += w; n++; }
        else *o++ = *p++;
    }
    *o = 0;
    return n;
}
