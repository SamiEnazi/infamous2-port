/* pc_debug.c -- the debug tool's own records: frames, freezes, what limits the frame, the projection (pc_debug.h).
 * No game, no Vulkan: tests/pc_debug/test_pc_debug.c runs it alone. */
#include "../../include/ps3emu/pc_debug.h"
#include "../../include/ps3emu/pc_stats.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

volatile int g_pc_debug_on;
volatile int g_pc_debug_time, g_pc_debug_time_steps, g_pc_debug_time_now;

/* ---- the frames -------------------------------------------------------------------------------------------------------- */
static pc_dbg_frame s_ring[PC_DBG_RING];
static volatile uint32_t s_n;                           /* frames written */
static volatile uint32_t s_from;                        /* the first one that counts (pc_dbg_reset) */
static pc_dbg_freeze s_z[2 * PC_DBG_FREEZES];
static volatile uint32_t s_zn, s_zfrom;

static float num(float v, float most) { return v > 0.0f ? v < most ? v : most : 0.0f; }        /* not a number, below 0: 0 */

void pc_dbg_reset(void) { __atomic_store_n(&s_from, __atomic_load_n(&s_n, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE); }

int pc_dbg_frames(pc_dbg_frame* out, int cap)
{
    for (int tries = 0; tries < 4; tries++) {
        const uint32_t n = __atomic_load_n(&s_n, __ATOMIC_ACQUIRE), have = n - __atomic_load_n(&s_from, __ATOMIC_ACQUIRE);
        uint32_t k = have < PC_DBG_WINDOW ? have : PC_DBG_WINDOW;
        if (cap < 0) cap = 0;
        if (k > (uint32_t)cap) k = (uint32_t)cap;
        for (uint32_t i = 0; i < k; i++) out[i] = s_ring[(n - k + i) % PC_DBG_RING];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_n, __ATOMIC_RELAXED) - n < PC_DBG_RING - PC_DBG_WINDOW) return (int)k;
    }
    return 0;
}

/* the median of the last frames before this one (at most 63): only worked out for a long frame */
static float usual(uint32_t n, uint32_t have)
{
    float v[63];
    uint32_t k = have < 63u ? have : 63u;
    for (uint32_t i = 0; i < k; i++) {
        const float x = s_ring[(n - 1u - i) % PC_DBG_RING].ms;
        uint32_t j = i;
        while (j > 0 && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
        v[j] = x;
    }
    return k ? v[k / 2u] : 0.0f;
}
/* the counters far above their own average in the last frame, the farthest first */
static int jumps(pc_dbg_freeze* z)
{
    float score[PC_DBG_JUMPS];
    int n = 0;
    const int rows = pc_stats_count();
    for (int i = 0; i < rows; i++) {
        struct pc_stat_view v;
        if (!pc_stats_get(i, &v) || v.kind == PC_STAT_LEVEL) continue;
        const uint64_t f = pc_stats_frames();
        const double w = f < PC_STATS_WINDOW ? (double)f : (double)PC_STATS_WINDOW;
        const double rest = w > 1.0 ? (v.avg * w - v.last) / (w - 1.0) : v.avg, was = rest > 0.0 ? rest : 0.0;
        const double least = v.kind == PC_STAT_US ? 2000.0 : 8.0;                   /* 2 ms, or 8 of something */
        if (!(v.last > 3.0 * was) || !(v.last - was >= least)) continue;
        /* times first, by how long; then counts, by how many times the usual */
        const float s = v.kind == PC_STAT_US ? (float)(1.0e6 + v.last) : (float)(v.last / (was + 1.0));
        int j = n < PC_DBG_JUMPS ? n++ : PC_DBG_JUMPS;
        if (j == PC_DBG_JUMPS) { if (s <= score[PC_DBG_JUMPS - 1]) continue; j--; }
        while (j > 0 && score[j - 1] < s) { score[j] = score[j - 1]; z->jump[j] = z->jump[j - 1]; j--; }
        score[j] = s; z->jump[j].row = i; z->jump[j].now = (float)v.last; z->jump[j].usual = (float)was;
    }
    return n;
}

void pc_dbg_frame_done(const pc_dbg_frame* in)
{
    const uint32_t n = s_n, have = n - __atomic_load_n(&s_from, __ATOMIC_ACQUIRE);
    pc_dbg_frame f = *in;
    f.ms = num(f.ms, 60000.0f);
    float* const v[] = { &f.main_ms, &f.draw_ms, &f.gpu_ms, &f.gpu_wait_ms, &f.cap_ms, &f.screen_ms, &f.pipe_ms, &f.shader_ms, &f.pipe_wait_ms,
                         &f.tex_ms, &f.read_ms, &f.slice_ms };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) *v[i] = num(*v[i], 60000.0f);
    f.tex_mb = num(f.tex_mb, 1.0e6f); f.read_mb = num(f.read_mb, 1.0e6f);
    if (__builtin_expect(f.ms > PC_DBG_FREEZE_MS, 0) && have >= 16u) {
        const float med = usual(n, have);
        if (med > 0.0f && f.ms > PC_DBG_FREEZE_X * med) {
            pc_dbg_freeze* z = &s_z[s_zn % (2u * PC_DBG_FREEZES)];
            memset(z, 0, sizeof *z);
            z->number = s_zn + 1u; z->usual_ms = med; z->clock = (int64_t)time(NULL); z->f = f;
            z->njumps = jumps(z);
            __atomic_store_n(&s_zn, s_zn + 1u, __ATOMIC_RELEASE);
        }
    }
    s_ring[n % PC_DBG_RING] = f;
    __atomic_store_n(&s_n, n + 1u, __ATOMIC_RELEASE);
}

int pc_dbg_freezes(pc_dbg_freeze* out, int cap)
{
    for (int tries = 0; tries < 4; tries++) {
        const uint32_t n = __atomic_load_n(&s_zn, __ATOMIC_ACQUIRE), have = n - __atomic_load_n(&s_zfrom, __ATOMIC_ACQUIRE);
        uint32_t k = have < PC_DBG_FREEZES ? have : PC_DBG_FREEZES;
        if (cap < 0) cap = 0;
        if (k > (uint32_t)cap) k = (uint32_t)cap;
        for (uint32_t i = 0; i < k; i++) out[i] = s_z[(n - 1u - i) % (2u * PC_DBG_FREEZES)];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_zn, __ATOMIC_RELAXED) - n < PC_DBG_FREEZES) return (int)k;
    }
    return 0;
}
void pc_dbg_freezes_clear(void) { __atomic_store_n(&s_zfrom, __atomic_load_n(&s_zn, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE); }

int pc_dbg_freeze_line(const pc_dbg_freeze* z, int line, char* out, size_t cap)
{
    const pc_dbg_frame* f = &z->f;
    struct { float ms; char text[160]; } r[10];
    int n = 0;
#define SAY(t, ...) do { r[n].ms = (t); snprintf(r[n].text, sizeof r[n].text, __VA_ARGS__); n++; } while (0)
    if (f->pipe_waits && f->pipe_wait_ms >= 1.0f)
        SAY(f->pipe_wait_ms, "Waited %.0f ms for %u shader%s that had to be made first", f->pipe_wait_ms, f->pipe_waits, f->pipe_waits == 1 ? "" : "s");
    else if (f->pipes && f->pipe_ms >= 1.0f) SAY(f->pipe_ms, "Made %u shader pipeline%s (%.0f ms)", f->pipes, f->pipes == 1 ? "" : "s", f->pipe_ms);
    if (f->shaders && f->shader_ms >= 1.0f) SAY(f->shader_ms, "Translated %u shader%s (%.0f ms)", f->shaders, f->shaders == 1 ? "" : "s", f->shader_ms);
    if (f->tex && (f->tex_ms >= 1.0f || f->tex_mb >= 4.0f)) SAY(f->tex_ms, "Loaded %u texture%s, %.1f MB (%.0f ms)", f->tex, f->tex == 1 ? "" : "s", f->tex_mb, f->tex_ms);
    if (f->reads && (f->read_ms >= 5.0f || f->read_mb >= 4.0f))
        SAY(f->read_ms, "Read %.1f MB of the game's files (%.0f ms, not always in the way)", f->read_mb, f->read_ms);
    if (f->slice_ms >= 5.0f) SAY(f->slice_ms, "The game's loader worked for %.0f ms on the main thread", f->slice_ms);
    if (f->main_ms >= 0.5f * f->ms) SAY(f->main_ms, "The main thread was busy for %.0f ms", f->main_ms);
    if (f->gpu_wait_ms >= 0.3f * f->ms) SAY(f->gpu_wait_ms, "Waited %.0f ms for the graphics card", f->gpu_wait_ms);
    if (f->screen_ms >= 0.3f * f->ms) SAY(f->screen_ms, "Waited %.0f ms to show the picture (the screen, or another program)", f->screen_ms);
    if (f->allocs >= 4u) SAY(0.5f, "Took new video memory %u times", f->allocs);
#undef SAY
    for (int i = 1; i < n; i++)                         /* the longest first */
        for (int j = i; j > 0 && r[j].ms > r[j - 1].ms; j--) { __typeof__(r[0]) x = r[j]; r[j] = r[j - 1]; r[j - 1] = x; }
    if (cap) out[0] = 0;
    if (line < 0) return 0;
    if (line < n) { snprintf(out, cap, "%s", r[line].text); return 1; }
    line -= n;
    if (!n && !z->njumps) {
        if (line) return 0;
        snprintf(out, cap, "Nothing that is counted stood out: another program, or a part of the game without counters");
        return 1;
    }
    if (line < z->njumps) {
        struct pc_stat_view v;
        if (!pc_stats_get(z->jump[line].row, &v)) return 0;
        if (v.kind == PC_STAT_US) snprintf(out, cap, "%s, %s: %.1f ms, usually %.1f ms", v.group, v.name, z->jump[line].now / 1000.0f, z->jump[line].usual / 1000.0f);
        else snprintf(out, cap, "%s, %s: %.0f, usually %.0f", v.group, v.name, z->jump[line].now, z->jump[line].usual);
        return 1;
    }
    return 0;
}

/* ---- what limits the frame ---------------------------------------------------------------------------------------------- */
void pc_dbg_limits(const pc_dbg_frame* f, int n, pc_dbg_limit* o)
{
    memset(o, 0, sizeof *o);
    if (n < 8) return;
    for (int i = 0; i < n; i++) {
        o->ms += f[i].ms; o->main_ms += f[i].main_ms; o->draw_ms += f[i].draw_ms; o->gpu_ms += f[i].gpu_ms;
        o->gpu_wait_ms += f[i].gpu_wait_ms; o->cap_ms += f[i].cap_ms; o->screen_ms += f[i].screen_ms;
    }
    const float k = 1.0f / (float)n;
    o->ms *= k; o->main_ms *= k; o->draw_ms *= k; o->gpu_ms *= k; o->gpu_wait_ms *= k; o->cap_ms *= k; o->screen_ms *= k;
    if (!(o->ms > 0.1f)) return;
    /* a wait on purpose says that there is time left; then whoever is busy for (nearly) all of the frame */
    if (o->cap_ms >= 0.12f * o->ms) o->what = PC_LIM_CAP;
    else if (o->gpu_ms >= 0.9f * o->ms || o->gpu_wait_ms >= 0.15f * o->ms) o->what = PC_LIM_GPU;
    else if (o->screen_ms >= 0.15f * o->ms) o->what = PC_LIM_SCREEN;
    else if (o->main_ms >= 0.8f * o->ms && o->main_ms >= o->draw_ms) o->what = PC_LIM_MAIN;
    else if (o->draw_ms >= 0.8f * o->ms) o->what = PC_LIM_DRAW;
    else o->what = PC_LIM_NONE;
}
const char* pc_dbg_limit_name(int w)
{
    static const char* const k[] = { "Measuring", "The main thread", "The draw thread", "The graphics card", "The screen", "The frame cap", "Nothing alone" };
    return k[w >= 0 && w <= PC_LIM_NONE ? w : 0];
}
const char* pc_dbg_limit_help(int w)
{
    static const char* const k[] = {
        "A moment, please.",
        "The game's own work fills the frame: people, physics, missions.",
        "Handing the picture to the graphics card fills the frame: many separate things to draw.",
        "The picture is too much work for the graphics card: resolution, shadows, effects.",
        "The picture is ready early and waits for the screen (V-sync).",
        "The frame rate limit from the settings: there is time to spare.",
        "No single part is full. They wait for each other." };
    return k[w >= 0 && w <= PC_LIM_NONE ? w : 0];
}

/* ---- the projection -------------------------------------------------------------------------------------------------------- */
static float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static int fine(const float* v, int n, float most) { for (int i = 0; i < n; i++) if (!(fabsf(v[i]) <= most)) return 0; return 1; }
#define NEAR_CM 10.0f

int pc_dbg_camera_ok(const pc_dbg_camera* c)
{
    if (!c->ok || !fine(c->eye, 3, 1.0e8f) || !fine(c->right, 3, 1.1f) || !fine(c->up, 3, 1.1f) || !fine(c->ahead, 3, 1.1f)) return 0;
    const float r = dot3(c->right, c->right), u = dot3(c->up, c->up), a = dot3(c->ahead, c->ahead);
    return r > 0.8f && r < 1.2f && u > 0.8f && u < 1.2f && a > 0.8f && a < 1.2f && c->tan_x > 0.01f && c->tan_x < 20.0f && c->tan_y > 0.01f && c->tan_y < 20.0f;
}
int pc_dbg_point(const pc_dbg_camera* c, const float p[3], float* x, float* y, float* depth)
{
    if (!pc_dbg_camera_ok(c) || !fine(p, 3, 1.0e8f)) return 0;
    const float d[3] = { p[0] - c->eye[0], p[1] - c->eye[1], p[2] - c->eye[2] };
    const float z = dot3(d, c->ahead);
    if (!(z > NEAR_CM)) return 0;
    const float sx = 0.5f + 0.5f * dot3(d, c->right) / (z * c->tan_x), sy = 0.5f - 0.5f * dot3(d, c->up) / (z * c->tan_y);
    if (!fine(&sx, 1, 1.0e6f) || !fine(&sy, 1, 1.0e6f)) return 0;
    *x = sx; *y = sy; *depth = z;
    return 1;
}
int pc_dbg_box(const pc_dbg_camera* c, const float p[3], float half, float below, float above, float r[4], float* depth)
{
    float x, y, z;
    if (!pc_dbg_point(c, p, &x, &y, &z) || !(half >= 0.0f && half < 1.0e6f) || !(fabsf(below) < 1.0e6f) || !(fabsf(above) < 1.0e6f) || above + below < 0.0f) return 0;
    const float w = 0.5f * half / (z * c->tan_x), k = 0.5f / (z * c->tan_y);
    r[0] = x - w; r[1] = y - above * k; r[2] = x + w; r[3] = y + below * k;
    if (!(r[2] > 0.0f && r[0] < 1.0f && r[3] > 0.0f && r[1] < 1.0f)) return 0;
    for (int i = 0; i < 4; i++) r[i] = r[i] < -0.5f ? -0.5f : r[i] > 1.5f ? 1.5f : r[i];
    *depth = z;
    return 1;
}
