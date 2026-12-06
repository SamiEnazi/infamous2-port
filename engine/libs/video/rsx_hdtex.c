/* rsx_hdtex.c -- see rsx_hdtex.h (the HD texture pack: its loader, the maker's staging, the packer). */
#include "rsx_hdtex.h"
#include "../../include/ps3emu/ps3_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <direct.h>
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

#define HD_MAGIC 0x33544448u            /* "HDT3" (older test files are ignored) */
#define HD_QUEUE_MAX 512u               /* pending staging jobs (each holds its pixels) */
#define HD_MAX_SIDE 1024u               /* originals larger than this are not staged */

/* ---- locks ---------------------------------------------------------------- */
#ifdef _WIN32
static SRWLOCK s_lk = SRWLOCK_INIT;
static CONDITION_VARIABLE s_cv = CONDITION_VARIABLE_INIT;
static void hd_lock(void) { AcquireSRWLockExclusive(&s_lk); }
static void hd_unlock(void) { ReleaseSRWLockExclusive(&s_lk); }
static void hd_wait(void) { SleepConditionVariableSRW(&s_cv, &s_lk, INFINITE, 0); }
static void hd_wake(void) { WakeConditionVariable(&s_cv); }
#else
static pthread_mutex_t s_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static void hd_lock(void) { pthread_mutex_lock(&s_lk); }
static void hd_unlock(void) { pthread_mutex_unlock(&s_lk); }
static void hd_wait(void) { pthread_cond_wait(&s_cv, &s_lk); }
static void hd_wake(void) { pthread_cond_signal(&s_cv); }
#endif

/* ---- state ---------------------------------------------------------------- */
enum { ST_QUEUED = 1, ST_READY = 2, ST_FAILED = 3, ST_LOADING = 4, ST_LOADED = 5 };
typedef struct { uint64_t key; uint8_t st; uint32_t used; rsx_hdtex_img* img; } hd_slot;   /* img: ST_LOADED, in RAM */
typedef struct hd_job { struct hd_job* next; uint64_t key; uint32_t w, h; int mips; uint8_t* rgba; } hd_job;

static volatile int s_on = -1;          /* the setting; -1 = not read yet */
static int s_init;                      /* the folder scanned, workers started (under s_lk) */
static char s_dir[1024];
static hd_slot* s_tab; static uint32_t s_tab_size, s_tab_n;
static hd_job* s_head; static hd_job* s_tail; static uint32_t s_qn;
static uint64_t s_done[512]; static uint32_t s_done_n;   /* made since the last drain */
static unsigned s_made, s_files, s_skipped; static unsigned long long s_disk;
static int s_make = -1;                 /* PS3_HDTEX_MAKE: the maker stages originals (only on the pack maker's PC) */
static char s_stage[1024];             /* <port>/hdtex_make: src/ (originals + meta), ai_in/ (colour for the AI) */
static unsigned s_vram_mb; static int s_vram_igpu;   /* the card (vk_overlay_lowend_auto) */

static int hd_apply(const char* v) { __atomic_store_n(&s_on, (v && v[0] && v[0] != '0') ? 1 : 0, __ATOMIC_RELEASE); return 1; }

int rsx_hdtex_on(void)
{
    int on = __atomic_load_n(&s_on, __ATOMIC_ACQUIRE);
    if (on < 0) {
        const char* e = getenv("PS3_HDTEX");
        on = (e && e[0] && e[0] != '0') ? 1 : 0;
        __atomic_store_n(&s_on, on, __ATOMIC_RELEASE);
        ps3_setting_register("PS3_HDTEX", hd_apply);
    }
    return on;
}

static hd_slot* hd_find(uint64_t key, int add)   /* s_lk held */
{
    if (!key) key = 1;
    if (add && (s_tab_n + 1u) * 2u >= s_tab_size) {
        const uint32_t ns = s_tab_size ? s_tab_size * 2u : 4096u;
        hd_slot* nt = (hd_slot*)calloc(ns, sizeof *nt);
        if (!nt) return NULL;
        for (uint32_t i = 0; i < s_tab_size; i++)
            if (s_tab[i].key) {
                uint32_t p = (uint32_t)(s_tab[i].key ^ (s_tab[i].key >> 32)) & (ns - 1u);
                while (nt[p].key) p = (p + 1u) & (ns - 1u);
                nt[p] = s_tab[i];
            }
        free(s_tab); s_tab = nt; s_tab_size = ns;
    }
    if (!s_tab_size) return NULL;
    uint32_t p = (uint32_t)(key ^ (key >> 32)) & (s_tab_size - 1u);
    while (s_tab[p].key) {
        if (s_tab[p].key == key) return &s_tab[p];
        p = (p + 1u) & (s_tab_size - 1u);
    }
    if (!add) return NULL;
    s_tab[p].key = key; s_tab[p].st = 0; s_tab_n++;
    return &s_tab[p];
}

static int hd_hex(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static void hd_note_file(const char* name, unsigned long long bytes)   /* s_lk held */
{
    uint64_t k = 0;
    for (int i = 0; i < 16; i++) { const int v = hd_hex((unsigned char)name[i]); if (v < 0) return; k = (k << 4) | (uint64_t)v; }
    const int skip = strcmp(name + 16, ".skp") == 0;
    if (!skip && strcmp(name + 16, ".hd3") != 0) return;
    hd_slot* s = hd_find(k, 1);
    if (!s) return;
    if (skip) { s->st = ST_FAILED; return; }
    if (s->st != ST_READY) { s->st = ST_READY; s_files++; s_disk += bytes; }
}

static void hd_mkdir(const char* d)
{
#ifdef _WIN32
    _mkdir(d);
#else
    mkdir(d, 0755);
#endif
}

static void hd_path(char* out, size_t n, uint64_t key, const char* ext)
{
    snprintf(out, n, "%s/%016llx%s", s_dir, (unsigned long long)key, ext);
}

/* ---- resampling --------------------------------------------------------------------------------------------
 * Catmull-Rom by an integer factor s; textures repeat, so samples wrap. The packer uses it for alpha (the AI makes
 * the colour). */
static float hd_cr(float p0, float p1, float p2, float p3, float t)
{
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}
static void hd_upscale(const float* src, uint32_t w, uint32_t h, uint32_t s, float* out /* (sw x sh x 4) */)
{
    const uint32_t W = w * s, H = h * s;
    float* tmp = (float*)malloc((size_t)W * h * 4u * sizeof(float));   /* horizontal pass: W x h */
    if (!tmp) { memset(out, 0, (size_t)W * H * 4u * sizeof(float)); return; }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t X = 0; X < W; X++) {
            const float sx = ((float)X + 0.5f) / (float)s - 0.5f;
            const int x1 = (int)floorf(sx); const float t = sx - (float)x1;
            int xs[4]; for (int k = 0; k < 4; k++) xs[k] = (int)(((x1 - 1 + k) % (int)w + (int)w) % (int)w);
            for (int c = 0; c < 4; c++) {
                const float* r = src + (size_t)y * w * 4u + (size_t)c;
                tmp[((size_t)y * W + X) * 4u + c] = hd_cr(r[xs[0] * 4], r[xs[1] * 4], r[xs[2] * 4], r[xs[3] * 4], t);
            }
        }
    for (uint32_t Y = 0; Y < H; Y++) {
        const float sy = ((float)Y + 0.5f) / (float)s - 0.5f;
        const int y1 = (int)floorf(sy); const float t = sy - (float)y1;
        int ys[4]; for (int k = 0; k < 4; k++) ys[k] = (int)(((y1 - 1 + k) % (int)h + (int)h) % (int)h);
        for (uint32_t X = 0; X < W; X++)
            for (int c = 0; c < 4; c++) {
                float v = hd_cr(tmp[((size_t)ys[0] * W + X) * 4u + c], tmp[((size_t)ys[1] * W + X) * 4u + c],
                                tmp[((size_t)ys[2] * W + X) * 4u + c], tmp[((size_t)ys[3] * W + X) * 4u + c], t);
                out[((size_t)Y * W + X) * 4u + c] = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v;
            }
    }
    free(tmp);
}

/* ---- BC1 / BC3 encoding ---------------------------------------------------------------------------------------
 * Colour: the block's principal axis (power iteration on the covariance), the colours' extent along it, three
 * candidate end pairs (rounded, rounded apart, least squares) and the one with the least error. Alpha (BC3): its range, 8 steps. */
static uint16_t hd_565(const float* c)
{
    int r = (int)(c[0] * 31.0f / 255.0f + 0.5f), g = (int)(c[1] * 63.0f / 255.0f + 0.5f), b = (int)(c[2] * 31.0f / 255.0f + 0.5f);
    r = r < 0 ? 0 : r > 31 ? 31 : r; g = g < 0 ? 0 : g > 63 ? 63 : g; b = b < 0 ? 0 : b > 31 ? 31 : b;
    return (uint16_t)((r << 11) | (g << 5) | b);
}
static void hd_un565(uint16_t v, float* c)
{
    c[0] = (float)((v >> 11) & 31) * 255.0f / 31.0f; c[1] = (float)((v >> 5) & 63) * 255.0f / 63.0f; c[2] = (float)(v & 31) * 255.0f / 31.0f;
}
static void hd_bc1_color(const float px[16][4], uint8_t* out)
{
    float mean[3] = { 0, 0, 0 };
    for (int i = 0; i < 16; i++) for (int c = 0; c < 3; c++) mean[c] += px[i][c] / 16.0f;
    float cov[6] = { 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < 16; i++) {
        const float r = px[i][0] - mean[0], g = px[i][1] - mean[1], b = px[i][2] - mean[2];
        cov[0] += r * r; cov[1] += r * g; cov[2] += r * b; cov[3] += g * g; cov[4] += g * b; cov[5] += b * b;
    }
    float ax[3] = { 0.577f, 0.577f, 0.577f };
    for (int it = 0; it < 4; it++) {
        const float x = cov[0] * ax[0] + cov[1] * ax[1] + cov[2] * ax[2];
        const float y = cov[1] * ax[0] + cov[3] * ax[1] + cov[4] * ax[2];
        const float z = cov[2] * ax[0] + cov[4] * ax[1] + cov[5] * ax[2];
        const float l = sqrtf(x * x + y * y + z * z);
        if (l < 1e-6f) break;
        ax[0] = x / l; ax[1] = y / l; ax[2] = z / l;
    }
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 16; i++) {
        const float d = (px[i][0] - mean[0]) * ax[0] + (px[i][1] - mean[1]) * ax[1] + (px[i][2] - mean[2]) * ax[2];
        if (d < lo) lo = d; if (d > hi) hi = d;
    }
    /* a small inset only where the range is wide (it trims outliers there; in a soft dark block it collapsed both
     * ends onto one 565 colour: 32% flat 4x4 squares on dark cloth -- Nix's jacket) */
    if (hi - lo > 24.0f) { const float inset = (hi - lo) / 32.0f; lo += inset; hi -= inset; }
    float e0[3], e1[3];
    for (int c = 0; c < 3; c++) { e0[c] = mean[c] + ax[c] * hi; e1[c] = mean[c] + ax[c] * lo; }
    uint16_t best_c0 = 0, best_c1 = 0; uint32_t best_idx = 0; float best_err = 1e30f;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint16_t c0, c1;
        if (attempt == 0) { c0 = hd_565(e0); c1 = hd_565(e1); }
        else if (attempt == 1) {
            /* rounded apart: the brighter end up, the darker end down, per channel -- distinct ends keep the
             * block's shading where plain rounding made them one colour */
            float u[3], d[3];
            for (int c = 0; c < 3; c++) { u[c] = (e0[c] > e1[c] ? e0[c] : e1[c]); d[c] = (e0[c] < e1[c] ? e0[c] : e1[c]); }
            int r0 = (int)ceilf(u[0] * 31.0f / 255.0f), g0 = (int)ceilf(u[1] * 63.0f / 255.0f), b0 = (int)ceilf(u[2] * 31.0f / 255.0f);
            int r1 = (int)floorf(d[0] * 31.0f / 255.0f), g1 = (int)floorf(d[1] * 63.0f / 255.0f), b1 = (int)floorf(d[2] * 31.0f / 255.0f);
            r0 = r0 > 31 ? 31 : r0 < 0 ? 0 : r0; g0 = g0 > 63 ? 63 : g0 < 0 ? 0 : g0; b0 = b0 > 31 ? 31 : b0 < 0 ? 0 : b0;
            r1 = r1 > 31 ? 31 : r1 < 0 ? 0 : r1; g1 = g1 > 63 ? 63 : g1 < 0 ? 0 : g1; b1 = b1 > 31 ? 31 : b1 < 0 ? 0 : b1;
            c0 = (uint16_t)((r0 << 11) | (g0 << 5) | b0); c1 = (uint16_t)((r1 << 11) | (g1 << 5) | b1);
        } else {
            /* least squares from the best indices so far: the ends that fit the texels as assigned */
            if (best_c0 == best_c1) break;
            float aa = 0, bb = 0, ab = 0, ax_[3] = { 0, 0, 0 }, bx_[3] = { 0, 0, 0 };
            static const float wt[4] = { 1.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f };
            for (int i = 0; i < 16; i++) {
                const float al = wt[(best_idx >> (2 * i)) & 3u], be = 1.0f - al;
                aa += al * al; bb += be * be; ab += al * be;
                for (int c = 0; c < 3; c++) { ax_[c] += al * px[i][c]; bx_[c] += be * px[i][c]; }
            }
            const float det = aa * bb - ab * ab;
            if (fabsf(det) < 1e-6f) break;
            float n0[3], n1[3];
            for (int c = 0; c < 3; c++) { n0[c] = (ax_[c] * bb - bx_[c] * ab) / det; n1[c] = (bx_[c] * aa - ax_[c] * ab) / det; }
            c0 = hd_565(n0); c1 = hd_565(n1);
        }
        if (c0 < c1) { const uint16_t t = c0; c0 = c1; c1 = t; }
        float pal[4][3];
        hd_un565(c0, pal[0]); hd_un565(c1, pal[1]);
        for (int c = 0; c < 3; c++) { pal[2][c] = (2.0f * pal[0][c] + pal[1][c]) / 3.0f; pal[3][c] = (pal[0][c] + 2.0f * pal[1][c]) / 3.0f; }
        const int nk = c0 != c1 ? 4 : 1;
        uint32_t idx = 0; float err = 0;
        for (int i = 0; i < 16; i++) {
            int best = 0; float bd = 1e30f;
            for (int k = 0; k < nk; k++) {
                const float dr = px[i][0] - pal[k][0], dg = px[i][1] - pal[k][1], db = px[i][2] - pal[k][2];
                const float d = dr * dr + dg * dg + db * db;
                if (d < bd) { bd = d; best = k; }
            }
            idx |= (uint32_t)best << (2 * i); err += bd;
        }
        if (err < best_err) { best_err = err; best_c0 = c0; best_c1 = c1; best_idx = idx; }
    }
    out[0] = (uint8_t)best_c0; out[1] = (uint8_t)(best_c0 >> 8); out[2] = (uint8_t)best_c1; out[3] = (uint8_t)(best_c1 >> 8);
    for (int k = 0; k < 4; k++) out[4 + k] = (uint8_t)(best_idx >> (8 * k));
}
static void hd_bc3_alpha(const float px[16][4], uint8_t* out)
{
    float lo = 255.0f, hi = 0.0f;
    for (int i = 0; i < 16; i++) { if (px[i][3] < lo) lo = px[i][3]; if (px[i][3] > hi) hi = px[i][3]; }
    const int a0 = (int)(hi + 0.5f), a1 = (int)(lo + 0.5f);
    uint64_t bits = 0;
    if (a0 > a1) {
        for (int i = 0; i < 16; i++) {
            /* 8-step mode: code 0 = a0, 1 = a1, 2..7 = (6-k... ) interpolants; pick the nearest */
            int best = 0; float bd = 1e30f;
            for (int k = 0; k < 8; k++) {
                const float v = k == 0 ? (float)a0 : k == 1 ? (float)a1 : ((float)(8 - k) * a0 + (float)(k - 1) * a1) / 7.0f;
                const float d = fabsf(px[i][3] - v);
                if (d < bd) { bd = d; best = k; }
            }
            bits |= (uint64_t)best << (3 * i);
        }
    }
    out[0] = (uint8_t)a0; out[1] = (uint8_t)(a1 < a0 ? a1 : a0);
    for (int k = 0; k < 6; k++) out[2 + k] = (uint8_t)(bits >> (8 * k));
}
static void hd_encode(const float* img, uint32_t w, uint32_t h, int bc, uint8_t* out)
{
    const uint32_t bs = bc == 1 ? 8u : 16u;
    for (uint32_t by = 0; by < (h + 3u) / 4u; by++)
        for (uint32_t bx = 0; bx < (w + 3u) / 4u; bx++) {
            float px[16][4];
            for (int i = 0; i < 16; i++) {
                uint32_t x = bx * 4u + (uint32_t)(i & 3), y = by * 4u + (uint32_t)(i >> 2);
                if (x >= w) x = w - 1u; if (y >= h) y = h - 1u;
                memcpy(px[i], img + ((size_t)y * w + x) * 4u, 4u * sizeof(float));
            }
            uint8_t* b = out + ((size_t)by * ((w + 3u) / 4u) + bx) * bs;
            if (bc == 1) hd_bc1_color(px, b);
            else { hd_bc3_alpha(px, b); hd_bc1_color(px, b + 8); }
        }
}

/* ---- what is a picture ------------------------------------------------------------------------------------------
 * A quarter of what the game uploads is data: normal maps (blue-purple: x, y in red/green, z high in blue) and packed
 * maps whose colour is flat while the alpha carries the detail. Upscaled and recompressed as colour they light
 * surfaces in blocks (the maintainer 2026-11-30: "visible squares"), so they are never staged. 1 = data. */
static int hd_classify(const uint8_t* rgba, uint32_t w, uint32_t h, int* has_alpha, int* hard_alpha)
{
    const size_t n0 = (size_t)w * h;
    double mean[4] = { 0, 0, 0, 0 }, var[4] = { 0, 0, 0, 0 };
    size_t blue = 0, soft = 0, clear = 0;
    for (size_t i = 0; i < n0; i++) for (int c = 0; c < 4; c++) mean[c] += rgba[i * 4u + c];
    for (int c = 0; c < 4; c++) mean[c] /= (double)n0;
    for (size_t i = 0; i < n0; i++) {
        const uint8_t* q = rgba + i * 4u;
        for (int c = 0; c < 4; c++) { const double dv = q[c] - mean[c]; var[c] += dv * dv; }
        if (q[2] > 150 && q[2] >= q[0] && q[2] >= q[1]) blue++;
        if (q[3] > 8 && q[3] < 247) soft++;
        if (q[3] <= 8) clear++;
    }
    for (int c = 0; c < 4; c++) var[c] /= (double)n0;
    *has_alpha = clear || soft;
    *hard_alpha = *has_alpha && soft * 100u < n0;   /* cut-outs (foliage, fences): keep a hard edge */
    const int normal_map = mean[2] > 170.0 && mean[0] > 80.0 && mean[0] < 180.0 && mean[1] > 80.0 && mean[1] < 180.0 &&
                           blue * 10u >= n0 * 8u;
    const int alpha_data = var[0] < 9.0 && var[1] < 9.0 && var[2] < 9.0 && var[3] > 100.0;
    return normal_map || alpha_data;
}

/* Dark rims: a DXT1 cut-out's clear texels decode black, and any upscale smears that black into the visible edge.
 * Only those (clear AND black) take their visible neighbours' colour, a few texels deep. The colour under any other
 * alpha stays exactly as it is: in many textures alpha is not transparency (shininess, masks). */
static void hd_fill_clear(uint8_t* rgba, uint32_t w, uint32_t h)
{
    const size_t n0 = (size_t)w * h;
    uint8_t* fill = (uint8_t*)malloc(n0);
    if (!fill) return;
    size_t any0 = 0;
    for (size_t i = 0; i < n0; i++) { const uint8_t* q = rgba + i * 4u; fill[i] = q[3] <= 8 && q[0] + q[1] + q[2] < 12; any0 += fill[i]; }
    for (int pass = 0; pass < 4 && any0; pass++) {
        int any = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const size_t i = (size_t)y * w + x;
                if (fill[i] != 1) continue;
                unsigned sum[3] = { 0, 0, 0 }, k = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const size_t nn = (size_t)((y + h + (uint32_t)dy) % h) * w + (x + w + (uint32_t)dx) % w;
                        if (fill[nn] == 1) continue;
                        for (int c = 0; c < 3; c++) sum[c] += rgba[nn * 4u + c];
                        k++;
                    }
                if (!k) continue;
                for (int c = 0; c < 3; c++) rgba[i * 4u + c] = (uint8_t)(sum[c] / k);
                fill[i] = 2; any = 1;
            }
        if (!any) break;
    }
    free(fill);
}

/* ---- a PNG writer (stored deflate: no compression, the AI reads it once) --------------------------------------- */
static uint32_t hd_crc_tab[256];
static uint32_t hd_crc(uint32_t c, const uint8_t* b, size_t n)
{
    if (!hd_crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; hd_crc_tab[i] = v; }
    c = ~c; for (size_t i = 0; i < n; i++) c = hd_crc_tab[(c ^ b[i]) & 255u] ^ (c >> 8); return ~c;
}
static void hd_be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static int hd_png_write(const char* path, const uint8_t* px, uint32_t w, uint32_t h, int ch /* 3 or 4 */)
{
    const size_t row = (size_t)w * ch + 1u, raw = row * h;
    const size_t nblk = (raw + 65534u) / 65535u, zlen = 2u + raw + nblk * 5u + 4u;
    uint8_t* z = (uint8_t*)malloc(zlen + 12u);
    if (!z) return 0;
    uint8_t* q = z + 8;   /* "IDAT" chunk: length, type, data, crc */
    memcpy(z + 4, "IDAT", 4);
    q[0] = 0x78; q[1] = 0x01; q += 2;
    uint32_t a = 1, b = 0;
    size_t left = raw, pos = 0;
    while (left) {
        const size_t n = left > 65535u ? 65535u : left;
        q[0] = left == n ? 1 : 0; q[1] = (uint8_t)n; q[2] = (uint8_t)(n >> 8); q[3] = (uint8_t)~n; q[4] = (uint8_t)(~n >> 8); q += 5;
        for (size_t i = 0; i < n; i++, pos++) {
            const size_t y = pos / row, x = pos % row;
            const uint8_t v = x == 0 ? 0 : px[y * (size_t)w * ch + x - 1u];
            *q++ = v; a = (a + v) % 65521u; b = (b + a) % 65521u;
        }
        left -= n;
    }
    hd_be32(q, (b << 16) | a); q += 4;
    const uint32_t dlen = (uint32_t)(q - (z + 8));
    hd_be32(z, dlen);
    hd_be32(q, hd_crc(0, z + 4, dlen + 4u)); q += 4;
    uint8_t ih[25] = { 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
    hd_be32(ih + 8, w); hd_be32(ih + 12, h); ih[16] = 8; ih[17] = ch == 4 ? 6 : 2; ih[18] = ih[19] = ih[20] = 0;
    hd_be32(ih + 21, hd_crc(0, ih + 4, 17));
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    static const uint8_t iend[12] = { 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82 };
    FILE* f = fopen(path, "wb");
    int ok = 0;
    if (f) {
        ok = fwrite(sig, 8, 1, f) == 1 && fwrite(ih, 25, 1, f) == 1 && fwrite(z, (size_t)(q - z), 1, f) == 1 && fwrite(iend, 12, 1, f) == 1;
        ok = fclose(f) == 0 && ok;
    }
    free(z);
    return ok;
}

/* ---- the maker's staging (PS3_HDTEX_MAKE=1, the pack maker's PC only) --------------------------------------------
 * <stage>/src/<key>.png  the original (RGBA), <key>.txt  "w h mips has_alpha hard_alpha"
 * <stage>/ai_in/<key>.png  its colour (clear black texels filled) for the AI; <stage>/src/<key>.skp  data, never packed */
static int hd_stage_one(const hd_job* j)
{
    char p[1200];
    int has_alpha = 0, hard = 0;
    if (hd_classify(j->rgba, j->w, j->h, &has_alpha, &hard)) {
        snprintf(p, sizeof p, "%s/src/%016llx.skp", s_stage, (unsigned long long)j->key);
        FILE* f = fopen(p, "wb"); if (f) fclose(f);
        return -1;
    }
    snprintf(p, sizeof p, "%s/src/%016llx.png", s_stage, (unsigned long long)j->key);
    if (!hd_png_write(p, j->rgba, j->w, j->h, 4)) return 0;
    snprintf(p, sizeof p, "%s/src/%016llx.txt", s_stage, (unsigned long long)j->key);
    FILE* f = fopen(p, "w");
    if (!f) return 0;
    fprintf(f, "%u %u %d %d %d\n", j->w, j->h, j->mips, has_alpha, hard);
    fclose(f);
    const size_t n0 = (size_t)j->w * j->h;
    uint8_t* rgb = (uint8_t*)malloc(n0 * 3u);
    if (!rgb) return 0;
    if (has_alpha) hd_fill_clear(j->rgba, j->w, j->h);   /* the job's own copy */
    for (size_t i = 0; i < n0; i++) memcpy(rgb + i * 3u, j->rgba + i * 4u, 3);
    snprintf(p, sizeof p, "%s/ai_in/%016llx.png", s_stage, (unsigned long long)j->key);
    const int ok = hd_png_write(p, rgb, j->w, j->h, 3);
    free(rgb);
    return ok;
}

#ifdef _WIN32
static DWORD WINAPI hd_worker(LPVOID unused)
#else
static void* hd_worker(void* unused)
#endif
{
    (void)unused;
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
    for (;;) {
        hd_lock();
        while (!s_head) hd_wait();
        hd_job* j = s_head; s_head = j->next; if (!s_head) s_tail = NULL; s_qn--;
        hd_unlock();
        const int r = hd_stage_one(j);
        hd_lock();
        hd_slot* s = hd_find(j->key, 1);
        if (s) s->st = ST_FAILED;            /* staged (or data): never asked again this run */
        if (r > 0) s_made++; else if (r < 0) s_skipped++;
        hd_unlock();
        free(j->rgba); free(j);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* ---- the packer (tools: the maker's pack step; never in the game) ------------------------------------------------
 * One texture: the AI's colour (ai: aw x ah, RGB(A) 8-bit, 4x the original), the original (alpha, size), into
 * <dir>/<key>.hd3 at the chosen scale: 4x for originals up to 256 a side, else 2x, at most 2048 a side. */
static int hd_write(uint64_t key, float* img, uint32_t W, uint32_t H, int mips, int has_alpha, uint32_t ow, uint32_t oh, const char* dir)
{
    const int bc = has_alpha ? 3 : 1;
    const uint32_t bs = bc == 1 ? 8u : 16u;
    uint32_t levels = 1;
    if (mips) { uint32_t m = W > H ? W : H; while (m > 1u && levels < 16u) { m >>= 1; levels++; } }
    uint32_t off[16]; size_t total = 0;
    { uint32_t lw = W, lh = H;
      for (uint32_t l = 0; l < levels; l++) { off[l] = (uint32_t)total; total += (size_t)((lw + 3u) / 4u) * ((lh + 3u) / 4u) * bs;
                                               lw = lw > 1u ? lw / 2u : 1u; lh = lh > 1u ? lh / 2u : 1u; } }
    uint8_t* data = (uint8_t*)malloc(total);
    if (!data) return 0;
    uint32_t lw = W, lh = H;
    for (uint32_t l = 0; l < levels; l++) {
        hd_encode(img, lw, lh, bc, data + off[l]);
        if (l + 1u < levels) {                        /* box filter down */
            const uint32_t nw = lw > 1u ? lw / 2u : 1u, nh = lh > 1u ? lh / 2u : 1u;
            for (uint32_t y = 0; y < nh; y++)
                for (uint32_t x = 0; x < nw; x++)
                    for (int c = 0; c < 4; c++) {
                        const uint32_t x0 = x * 2u < lw ? x * 2u : lw - 1u, x1 = x * 2u + 1u < lw ? x * 2u + 1u : x0;
                        const uint32_t y0 = y * 2u < lh ? y * 2u : lh - 1u, y1 = y * 2u + 1u < lh ? y * 2u + 1u : y0;
                        img[((size_t)y * nw + x) * 4u + c] = 0.25f * (img[((size_t)y0 * lw + x0) * 4u + c] + img[((size_t)y0 * lw + x1) * 4u + c] +
                                                                      img[((size_t)y1 * lw + x0) * 4u + c] + img[((size_t)y1 * lw + x1) * 4u + c]);
                    }
            lw = nw; lh = nh;
        }
    }
    char tmp[1100], fin[1100];
    snprintf(tmp, sizeof tmp, "%s/%016llx.tmp", dir, (unsigned long long)key);
    snprintf(fin, sizeof fin, "%s/%016llx.hd3", dir, (unsigned long long)key);
    FILE* f = fopen(tmp, "wb");
    int ok = 0;
    if (f) {
        const uint32_t hd[8] = { HD_MAGIC, (uint32_t)bc, W, H, levels, (uint32_t)total, ow, oh };
        ok = fwrite(hd, sizeof hd, 1, f) == 1 && fwrite(data, 1, total, f) == total;
        ok = fclose(f) == 0 && ok;
    }
    free(data);
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(tmp, fin, MOVEFILE_REPLACE_EXISTING) != 0;
#else
        ok = rename(tmp, fin) == 0;
#endif
    }
    if (!ok) remove(tmp);
    return ok;
}

int rsx_hdtex_pack_one(uint64_t key, const uint8_t* ai, uint32_t aw, uint32_t ah, int ai_ch,
                       const uint8_t* orig, uint32_t w, uint32_t h, int mips, int has_alpha, int hard_alpha, const char* dir)
{
    if (!ai || !orig || !w || !h || aw % w || ah % h || aw / w != ah / h) return 0;
    const uint32_t f = aw / w;                                  /* the AI's factor (4) */
    uint32_t s = (w > h ? w : h) <= 256u ? 4u : 2u;             /* small textures are the ones seen magnified */
    while (s > 1u && ((w > h ? w : h) * s > 2048u)) s >>= 1;
    if (s > f) s = f;
    if (s < 2u) return 0;
    const uint32_t W = w * s, H = h * s, d = f / s;             /* AI pixels per output pixel (box) */
    float* img = (float*)malloc((size_t)W * H * 4u * sizeof(float));
    if (!img) return 0;
    for (uint32_t Y = 0; Y < H; Y++)
        for (uint32_t X = 0; X < W; X++)
            for (int c = 0; c < 3; c++) {
                float sum = 0.0f;
                for (uint32_t yy = 0; yy < d; yy++)
                    for (uint32_t xx = 0; xx < d; xx++)
                        sum += ai[((size_t)(Y * d + yy) * aw + (X * d + xx)) * (size_t)ai_ch + (size_t)c];
                img[((size_t)Y * W + X) * 4u + c] = sum / (float)(d * d);
            }
    /* the original at the same size (Catmull-Rom): its alpha, and the fine grain the AI took away */
    float* src = (float*)malloc((size_t)w * h * 4u * sizeof(float));
    float* up = (float*)malloc((size_t)W * H * 4u * sizeof(float));
    if (!src || !up) { free(src); free(up); free(img); return 0; }
    {   /* the original as the AI saw it: clear black texels filled (alpha unchanged) -- else the grain band and the
         * colour match below would carry the black of the clear parts into the visible ones (darker leaves) */
        uint8_t* fo = (uint8_t*)malloc((size_t)w * h * 4u);
        if (fo) { memcpy(fo, orig, (size_t)w * h * 4u); if (has_alpha) hd_fill_clear(fo, w, h); }
        for (size_t i = 0; i < (size_t)w * h * 4u; i++) src[i] = fo ? fo[i] : orig[i];
        free(fo);
    }
    hd_upscale(src, w, h, s, up);
    free(src);
    /* Colour: the AI shifts tints a little (ground came out bluer and lighter); its mean per channel goes back to
     * the original's. */
    {
        double mu[3] = { 0, 0, 0 }, ma[3] = { 0, 0, 0 };
        size_t nv = 0;   /* the visible texels only */
        for (size_t i = 0; i < (size_t)W * H; i++) {
            if (has_alpha && up[i * 4u + 3u] < 128.0f) continue;
            for (int c = 0; c < 3; c++) { mu[c] += up[i * 4u + c]; ma[c] += img[i * 4u + c]; }
            nv++;
        }
        for (int c = 0; c < 3 && nv; c++) {
            const float d = (float)((mu[c] - ma[c]) / (double)nv);
            for (size_t i = 0; i < (size_t)W * H; i++) { const float v = img[i * 4u + c] + d; img[i * 4u + c] = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v; }
        }
    }
    /* Detail restore: the AI (a photo model) removes what it takes for noise, and on gravel, concrete and cloth that
     * "noise" is the surface itself (it made ground plastic). The band one original texel wide -- each image minus
     * its box blur of radius s (the scale) -- is put back to 70% the original's: the grain returns, the AI's
     * coarser clean shapes stay. */
    {
        const int r = (int)s;
        const float kb = 0.7f, inv = 1.0f / (float)((2 * r + 1) * (2 * r + 1));
        float* bu = (float*)malloc((size_t)W * H * 3u * sizeof(float));
        float* ba = (float*)malloc((size_t)W * H * 3u * sizeof(float));
        float* t = (float*)malloc((size_t)W * H * 3u * sizeof(float));
        if (bu && ba && t) {
            for (int pass = 0; pass < 2; pass++) {             /* box blur, separable, wrapping */
                const float* in = pass ? img : up; float* out = pass ? ba : bu;
                for (uint32_t Y = 0; Y < H; Y++)
                    for (uint32_t X = 0; X < W; X++)
                        for (int c = 0; c < 3; c++) {
                            float sum = 0.0f;
                            for (int dx = -r; dx <= r; dx++) sum += in[((size_t)Y * W + (X + W + (uint32_t)dx) % W) * 4u + (size_t)c];
                            t[((size_t)Y * W + X) * 3u + (size_t)c] = sum;
                        }
                for (uint32_t Y = 0; Y < H; Y++)
                    for (uint32_t X = 0; X < W; X++)
                        for (int c = 0; c < 3; c++) {
                            float sum = 0.0f;
                            for (int dy = -r; dy <= r; dy++) sum += t[((size_t)((Y + H + (uint32_t)dy) % H) * W + X) * 3u + (size_t)c];
                            out[((size_t)Y * W + X) * 3u + (size_t)c] = sum * inv;
                        }
            }
            for (size_t i = 0; i < (size_t)W * H; i++)
                for (int c = 0; c < 3; c++) {
                    const float hu = up[i * 4u + c] - bu[i * 3u + c], ha = img[i * 4u + c] - ba[i * 3u + c];
                    const float v = img[i * 4u + c] + kb * (hu - ha);
                    img[i * 4u + c] = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v;
                }
        }
        free(bu); free(ba); free(t);
    }
    if (has_alpha)   /* alpha from the original, smooth; cut-outs keep a hard edge */
        for (size_t i = 0; i < (size_t)W * H; i++) {
            const float a = up[i * 4u + 3u];
            img[i * 4u + 3u] = hard_alpha ? (a >= 128.0f ? 255.0f : 0.0f) : a;
        }
    else for (size_t i = 0; i < (size_t)W * H; i++) img[i * 4u + 3u] = 255.0f;
    free(up);
    const int ok = hd_write(key, img, W, H, mips, has_alpha, w, h, dir);
    free(img);
    return ok;
}

static unsigned hd_cores(void)
{
#ifdef _WIN32
    const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (unsigned)n : 1u;
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
#endif
}

static void hd_port_dir(char* out, size_t n, const char* sub)
{
    /* the port's folder: the launcher's mods folder is <port>/mods; the working directory is the session's log
     * folder (play/<time>), so a relative folder would start empty every run */
    const char* m = getenv("PS3_GAME_MODS_DIR");
    if (m && *m) {
        snprintf(out, n, "%s", m);
        size_t k = strlen(out);
        while (k && (out[k - 1] == '/' || out[k - 1] == '\\')) out[--k] = 0;
        while (k && out[k - 1] != '/' && out[k - 1] != '\\') k--;
        snprintf(out + k, n - k, "%s", sub);
    } else snprintf(out, n, "%s", sub);
}

int rsx_hdtex_make(void)
{
    if (s_make < 0) { const char* e = getenv("PS3_HDTEX_MAKE"); s_make = e && e[0] && e[0] != '0'; }
    return s_make;
}

/* the *.hd3 files of one folder into the table (hd_note_file); returns how many the table holds after it */
static unsigned hd_scan_dir(const char* dir)
{
#ifdef _WIN32
    char pat[1100]; snprintf(pat, sizeof pat, "%s\\*.hd3", dir);
    struct __finddata64_t fd;
    const intptr_t h = _findfirst64(pat, &fd);
    if (h != -1) { do hd_note_file(fd.name, (unsigned long long)fd.size); while (_findnext64(h, &fd) == 0); _findclose(h); }
#else
    DIR* dd = opendir(dir);
    if (dd) {
        struct dirent* de;
        while ((de = readdir(dd)) != NULL) {
            char p[1300]; struct stat st;
            snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
            if (stat(p, &st) == 0) hd_note_file(de->d_name, (unsigned long long)st.st_size);
        }
        closedir(dd);
    }
#endif
    return s_files;
}

static void hd_init_locked(void)
{
    if (s_init) return;
    s_init = 1;
    const char* d = getenv("PS3_HDTEX_DIR");
    if (d && *d) snprintf(s_dir, sizeof s_dir, "%s", d); else hd_port_dir(s_dir, sizeof s_dir, "hdtex");
    hd_mkdir(s_dir);
#ifdef _WIN32
    char pat[1100];
    struct __finddata64_t fd;
#endif
    hd_scan_dir(s_dir);
    if (!s_files && !(d && *d)) {
        /* (GitHub #152) the pack's zip holds a hdtex folder: unzipped INTO <port>\hdtex it lands in hdtex\hdtex, and
         * Windows' "Extract All" puts it in a new folder named after the zip. Either is found here (the first that
         * has textures), so the pack works however it was unzipped. */
        char alt[4][1100], base[1000];
        snprintf(alt[0], sizeof alt[0], "%s/hdtex", s_dir);
        hd_port_dir(base, sizeof base, "inFAMOUS2-port-HD-textures");
        snprintf(alt[1], sizeof alt[1], "%s/hdtex", base);
        snprintf(alt[2], sizeof alt[2], "%s/inFAMOUS2-port-HD-textures/hdtex", s_dir);
        /* Setup.exe downloaded alone installs into a new inFAMOUS2-port folder beside itself: the pack unzipped
         * where Setup.exe is lands one folder above the port */
        hd_port_dir(alt[3], sizeof alt[3], "../hdtex");
        for (int i = 0; i < 4 && !s_files; i++)
            if (hd_scan_dir(alt[i])) {
                fprintf(stderr, "[hdtex] the pack is one folder deeper than %s: used from %s\n", s_dir, alt[i]);
                snprintf(s_dir, sizeof s_dir, "%s", alt[i]);
            }
    }
    {   /* the full path: the menu names the folder it reads, so a pack in another copy of the port is easy to see */
        char full[1024];
#ifdef _WIN32
        if (_fullpath(full, s_dir, sizeof full)) snprintf(s_dir, sizeof s_dir, "%s", full);
#else
        if (realpath(s_dir, full)) snprintf(s_dir, sizeof s_dir, "%s", full);
#endif
    }
    fprintf(stderr, "[hdtex] HD texture pack: %s, %u texture(s) (%.1f GB)\n", s_dir, s_files, s_disk / 1073741824.0);
    if (!rsx_hdtex_make()) return;
    /* the maker: what was staged before is not staged again (its .txt / .skp) */
    const char* sd = getenv("PS3_HDTEX_MAKE_DIR");
    if (sd && *sd) snprintf(s_stage, sizeof s_stage, "%s", sd); else hd_port_dir(s_stage, sizeof s_stage, "hdtex_make");
    char p[1200];
    hd_mkdir(s_stage);
    snprintf(p, sizeof p, "%s/src", s_stage); hd_mkdir(p);
    snprintf(p, sizeof p, "%s/ai_in", s_stage); hd_mkdir(p);
    unsigned before = 0;
#ifdef _WIN32
    snprintf(pat, sizeof pat, "%s\\src\\*.*", s_stage);
    const intptr_t h2 = _findfirst64(pat, &fd);
    if (h2 != -1) {
        do {
            uint64_t k = 0; int okk = 1;
            for (int i = 0; i < 16 && okk; i++) { const int v = hd_hex((unsigned char)fd.name[i]); if (v < 0) okk = 0; else k = (k << 4) | (uint64_t)v; }
            if (okk && (!strcmp(fd.name + 16, ".txt") || !strcmp(fd.name + 16, ".skp"))) { hd_slot* sl = hd_find(k, 1); if (sl && !sl->st) { sl->st = ST_FAILED; before++; } }
        } while (_findnext64(h2, &fd) == 0);
        _findclose(h2);
    }
#endif
    const unsigned n = 1;   /* staging is a copy and a file write: one low-priority thread is plenty */
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, hd_worker, NULL, 0, NULL);
    if (th) CloseHandle(th);
#else
    pthread_t th; if (pthread_create(&th, NULL, hd_worker, NULL) == 0) pthread_detach(th);
#endif
    fprintf(stderr, "[hdtex] MAKER: staging every picture texture into %s (%u staged before), %u thread\n", s_stage, before, n);
}

int rsx_hdtex_ready(uint64_t key)
{
    hd_lock();
    hd_init_locked();
    const hd_slot* s = hd_find(key, 0);
    const int r = s && s->st == ST_READY;
    hd_unlock();
    return r;
}

/* the maker only: a texture not staged yet (a player's PC never stages: nothing is made there) */
int rsx_hdtex_needs(uint64_t key)
{
    if (!rsx_hdtex_make()) return 0;
    hd_lock();
    hd_init_locked();
    const hd_slot* s = hd_find(key, 0);
    const int r = (!s || !s->st) && s_qn < HD_QUEUE_MAX;
    hd_unlock();
    return r;
}

void rsx_hdtex_request(uint64_t key, const uint8_t* rgba, uint32_t w, uint32_t h, int mips)
{
    if (!rsx_hdtex_make() || !rgba || w < 16u || h < 16u || w > HD_MAX_SIDE || h > HD_MAX_SIDE) return;
    hd_lock();
    hd_init_locked();
    hd_slot* s = hd_find(key, 1);
    if (!s || s->st || s_qn >= HD_QUEUE_MAX) { hd_unlock(); return; }
    hd_job* j = (hd_job*)malloc(sizeof *j);
    uint8_t* px = (uint8_t*)malloc((size_t)w * h * 4u);
    if (!j || !px) { free(j); free(px); hd_unlock(); return; }
    memcpy(px, rgba, (size_t)w * h * 4u);
    j->next = NULL; j->key = key; j->w = w; j->h = h; j->mips = mips; j->rgba = px;
    if (s_tail) s_tail->next = j; else s_head = j;
    s_tail = j; s_qn++;
    s->st = ST_QUEUED;
    hd_wake();
    hd_unlock();
}

void rsx_hdtex_later(uint64_t key)
{
    hd_lock();
    uint32_t i = 0;
    while (i < s_done_n && s_done[i] != key) i++;
    if (i == s_done_n && s_done_n < sizeof s_done / sizeof s_done[0]) s_done[s_done_n++] = key;
    hd_unlock();
}

/* PS3_HDTEX_FRAME_MB: the HD data a frame may upload (default 16 MB; 0 = no limit). Read once. */
uint32_t rsx_hdtex_frame_budget(void)
{
    static int64_t b = -1;
    if (b < 0) {
        const char* e = getenv("PS3_HDTEX_FRAME_MB");
        const long mb = e && *e ? strtol(e, NULL, 10) : 16;
        b = mb <= 0 ? 0 : (int64_t)(mb > 1024 ? 1024 : mb) << 20;
        fprintf(stderr, "[hdtex] HD upload budget: %s (PS3_HDTEX_FRAME_MB)\n", b ? "per frame" : "none");
        if (b) fprintf(stderr, "[hdtex]   %ld MB a frame; more waits a frame with the original texture showing\n", (long)(b >> 20));
    }
    return (uint32_t)b;
}

uint32_t rsx_hdtex_drain(uint64_t* keys, uint32_t max)
{
    hd_lock();
    const uint32_t n = s_done_n < max ? s_done_n : max;
    memcpy(keys, s_done, n * sizeof *keys);
    memmove(s_done, s_done + n, (s_done_n - n) * sizeof *s_done);
    s_done_n -= n;
    hd_unlock();
    return n;
}

void rsx_hdtex_stats(unsigned* made, unsigned* queued, unsigned* files, unsigned long long* disk_bytes)
{
    hd_lock();
    hd_init_locked();
    if (made) *made = s_made;
    if (queued) *queued = s_qn;
    if (files) *files = s_files;
    if (disk_bytes) *disk_bytes = s_disk;
    hd_unlock();
}

/* The card (vk_overlay_lowend_auto, at start) and the largest HD side it gets: one pack for every PC -- a smaller
 * card loads each HD texture from a lower level of its chain (a 4x one as 2x, ...). 8 GB+: 4096 (all of it),
 * 6 GB: 2048, 4 GB: 1024, integrated / smaller: 512. PS3_HDTEX_MAX_SIDE overrides. */
void rsx_hdtex_set_vram(unsigned vram_mb, int integrated) { s_vram_mb = vram_mb; s_vram_igpu = integrated; }
unsigned rsx_hdtex_max_side(void)
{
    const char* e = getenv("PS3_HDTEX_MAX_SIDE");
    if (e && *e) { const int v = atoi(e); if (v >= 64) return (unsigned)v; }
    if (s_vram_igpu) return 512u;
    if (!s_vram_mb) return 2048u;
    return s_vram_mb >= 7600u ? 4096u : s_vram_mb >= 5600u ? 2048u : s_vram_mb >= 3600u ? 1024u : 512u;
}

int rsx_hdtex_load(uint64_t key, rsx_hdtex_img* out)
{
    memset(out, 0, sizeof *out);
    hd_lock(); hd_init_locked(); hd_unlock();
    char p[1100]; hd_path(p, sizeof p, key, ".hd3");
    FILE* f = fopen(p, "rb");
    if (!f) return 0;
    uint32_t hd[8];
    int ok = fread(hd, sizeof hd, 1, f) == 1 && hd[0] == HD_MAGIC && (hd[1] == 1u || hd[1] == 3u) &&
             hd[2] && hd[3] && hd[2] <= 4096u && hd[3] <= 4096u && hd[4] >= 1u && hd[4] <= 16u && hd[5] <= (64u << 20);
    uint8_t* data = ok ? (uint8_t*)malloc(hd[5]) : NULL;
    ok = ok && data && fread(data, 1, hd[5], f) == hd[5];
    fclose(f);
    if (!ok) {
        free(data);
        hd_lock(); hd_slot* s = hd_find(key, 1); if (s) s->st = ST_FAILED; hd_unlock();
        return 0;
    }
    out->bc = (int)hd[1]; out->w = hd[2]; out->h = hd[3]; out->levels = hd[4]; out->data = data;
    const uint32_t bs = out->bc == 1 ? 8u : 16u;
    uint32_t lw = out->w, lh = out->h, o = 0;
    for (uint32_t l = 0; l < out->levels; l++) {
        out->off[l] = o; o += ((lw + 3u) / 4u) * ((lh + 3u) / 4u) * bs;
        lw = lw > 1u ? lw / 2u : 1u; lh = lh > 1u ? lh / 2u : 1u;
    }
    if (o != hd[5]) { rsx_hdtex_free(out); return 0; }
    return 1;
}

void rsx_hdtex_free(rsx_hdtex_img* img) { free(img->data); img->data = NULL; }

/* ---- loading off the render thread (the player's PC) ---------------------------------------------------------
 * The first pack: a 3 s upload and a 5 s frame (request: "the freezes came back") -- each HD file (up to ~5 MB) was
 * read from disk on the render thread when the texture was made, and again whenever it was made again. Now
 * rsx_hdtex_take never waits: a texture shows its original, one loader thread reads its file, the key comes back
 * through rsx_hdtex_drain and the texture is made again with the HD data, which stays in RAM (least recently used
 * dropped past PS3_HDTEX_RAM_MB, default 1024) so a texture made again never reads the disk. */
#define HD_LQ 1024u
static uint64_t s_lq[HD_LQ]; static uint32_t s_lq_h, s_lq_t;
static int s_loader;
static unsigned long long s_ram, s_ram_cap;
static uint32_t s_use_clock;
#ifdef _WIN32
static CONDITION_VARIABLE s_lcv = CONDITION_VARIABLE_INIT;
static void hd_lwait(void) { SleepConditionVariableSRW(&s_lcv, &s_lk, INFINITE, 0); }
static void hd_lwake(void) { WakeConditionVariable(&s_lcv); }
#else
static pthread_cond_t s_lcv = PTHREAD_COND_INITIALIZER;
static void hd_lwait(void) { pthread_cond_wait(&s_lcv, &s_lk); }
static void hd_lwake(void) { pthread_cond_signal(&s_lcv); }
#endif
static unsigned long long hd_img_bytes(const rsx_hdtex_img* im)
{
    const uint32_t bs = im->bc == 1 ? 8u : 16u, l = im->levels - 1u;
    uint32_t w = im->w, h = im->h;
    for (uint32_t k = 0; k < l; k++) { w = w > 1u ? w / 2u : 1u; h = h > 1u ? h / 2u : 1u; }
    return (unsigned long long)im->off[l] + ((w + 3u) / 4u) * ((h + 3u) / 4u) * bs;
}
#ifdef _WIN32
static DWORD WINAPI hd_loader(LPVOID unused)
#else
static void* hd_loader(void* unused)
#endif
{
    (void)unused;
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    for (;;) {
        hd_lock();
        while (s_lq_h == s_lq_t) hd_lwait();
        const uint64_t key = s_lq[s_lq_h++ % HD_LQ];
        hd_unlock();
        rsx_hdtex_img* im = (rsx_hdtex_img*)malloc(sizeof *im);
        const int ok = im && rsx_hdtex_load(key, im);
        hd_lock();
        hd_slot* sl = hd_find(key, 1);
        if (ok && sl) {
            sl->img = im; sl->st = ST_LOADED; sl->used = ++s_use_clock;
            s_ram += hd_img_bytes(im);
            if (s_done_n < sizeof s_done / sizeof s_done[0]) s_done[s_done_n++] = key;
        } else {
            if (im) { if (ok) rsx_hdtex_free(im); free(im); }
            if (sl) sl->st = ST_FAILED;
        }
        hd_unlock();
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

int rsx_hdtex_take(uint64_t key, rsx_hdtex_img* out)
{
    hd_lock();
    hd_init_locked();
    hd_slot* sl = hd_find(key, 0);
    int r = 0;
    if (sl && sl->st == ST_LOADED && sl->img) { *out = *sl->img; sl->used = ++s_use_clock; r = 1; }
    else if (sl && sl->st == ST_READY && s_lq_t - s_lq_h < HD_LQ) {
        sl->st = ST_LOADING;
        s_lq[s_lq_t++ % HD_LQ] = key;
        if (!s_loader) {
            s_loader = 1;
            const char* e = getenv("PS3_HDTEX_RAM_MB");
            s_ram_cap = (unsigned long long)(e && *e ? atoi(e) : 1024) << 20;
#ifdef _WIN32
            HANDLE th = CreateThread(NULL, 0, hd_loader, NULL, 0, NULL);
            if (th) CloseHandle(th);
#else
            pthread_t th; if (pthread_create(&th, NULL, hd_loader, NULL) == 0) pthread_detach(th);
#endif
        }
        hd_lwake();
    }
    hd_unlock();
    return r;
}

/* At a present (the render thread, between uploads: nothing uses a borrowed image then): past the RAM cap, the least
 * recently used loaded images go (their files stay; a later use loads them again). */
void rsx_hdtex_trim(void)
{
    hd_lock();
    if (!s_ram_cap || s_ram <= s_ram_cap) { hd_unlock(); return; }
    const unsigned long long goal = s_ram_cap - s_ram_cap / 8u;
    while (s_ram > goal) {
        hd_slot* old = NULL;
        for (uint32_t i = 0; i < s_tab_size; i++)
            if (s_tab[i].key && s_tab[i].st == ST_LOADED && s_tab[i].img && (!old || s_tab[i].used < old->used)) old = &s_tab[i];
        if (!old) break;
        s_ram -= hd_img_bytes(old->img);
        rsx_hdtex_free(old->img); free(old->img); old->img = NULL;
        old->st = ST_READY;
    }
    hd_unlock();
}

const char* rsx_hdtex_dir(void) { hd_lock(); hd_init_locked(); hd_unlock(); return s_dir; }

/* What this PC can do with HD textures: video memory (2x textures take 4x the originals' memory; the game's own
 * set is ~1-1.5 GB in big areas), free disk for the folder (~3 GB when the whole game is made), cores (the
 * workers). A sign only: the player may turn it on either way. */
int rsx_hdtex_verdict(unsigned vram_mb, int integrated, char* why, unsigned why_size)
{
    unsigned long long free_mb = 0;
    const char* dir = rsx_hdtex_dir();
#ifdef _WIN32
    ULARGE_INTEGER fa;
    if (GetDiskFreeSpaceExA(dir, &fa, NULL, NULL)) free_mb = fa.QuadPart >> 20;
#else
    struct statvfs sv;
    if (statvfs(dir, &sv) == 0) free_mb = ((unsigned long long)sv.f_bavail * sv.f_frsize) >> 20;
#endif
    const unsigned cores = hd_cores();
    int v = 2;
    char b[256];
    if (integrated || (vram_mb && vram_mb < 4096u)) {
        v = 0;
        snprintf(b, sizeof b, "Not recommended: %s%.1f GB of video memory (HD textures take about 4x more).",
                 integrated ? "shared graphics, " : "", vram_mb / 1024.0);
    } else if (vram_mb && vram_mb < 6144u) {
        v = 1;
        snprintf(b, sizeof b, "Yes, with limits: %.1f GB of video memory; big areas fall back to normal textures.", vram_mb / 1024.0);
    } else {
        snprintf(b, sizeof b, "Yes: %.1f GB of video memory.", vram_mb / 1024.0);
    }
    if (free_mb && free_mb < 3072u) {
        if (v > 1) v = 1;
        const size_t n = strlen(b);
        snprintf(b + n, sizeof b - n, " Only %.1f GB free on the disk (up to ~3 GB needed).", free_mb / 1024.0);
    }
    if (cores < 4u) {
        if (v > 1) v = 1;
        const size_t n = strlen(b);
        snprintf(b + n, sizeof b - n, " %u CPU cores: making them takes longer.", cores);
    }
    if (why && why_size) snprintf(why, why_size, "%s", b);
    return v;
}
