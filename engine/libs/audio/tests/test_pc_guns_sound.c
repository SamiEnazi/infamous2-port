/* The sounds of Cole's guns without the game: every sound as it is made, and the made-up fight of pc_guns_fx_test.c as it is heard.
 *
 *   gcc -std=gnu17 -O2 -o t test_pc_guns_sound.c ../pc_guns_sound.c ../../game/pc_guns_fx.c ../../game/pc_guns_fx_test.c -lm [-lpthread]
 *   ./t <dir>        writes <dir>/<kind>.f32 (its variants, one behind the other), fight.f32 (stereo); 48 kHz floats. sheet_pc_guns_sound.py shows them */
#include "../pc_guns_sound.h"
#include "../../game/pc_guns_core.h"
#include "../../game/pc_guns_fx.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
unsigned char* vm_base;
unsigned long long ps3_ms_now(void) { return 0; }
int pc_guns_on(void) { return 1; }
int pc_guns_read(pc_guns_state* o) { (void)o; return 0; }
int pc_guns_shots_read(pc_shot* o, int m, uint32_t* f) { (void)o; (void)m; if (f) *f = 0; return 0; }
int pc_guns_muzzle(float p[3], float d[3], uint32_t* f) { (void)p; (void)d; (void)f; return 0; }
static void save(const char* dir, const char* name, const float* s, int n) { char p[600]; snprintf(p, sizeof p, "%s/%s.f32", dir, name); FILE* f = fopen(p, "wb"); if (f) { fwrite(s, 4, (size_t)n, f); fclose(f); } }
int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    int bad = 0;
    clock_t t0 = clock();
    if (!pc_guns_sound_make()) return 1;
    printf("all sounds made in %.0f ms\n", 1e3 * (double)(clock() - t0) / CLOCKS_PER_SEC);
    static float all[48000 * 40]; int bytes = 0;
    for (int k = 0;; k++) {
        const char* name = 0; int at = 0, n = 0; float worst = 0; const float* was = 0;
        for (int j = 0;; j++) {
            const float* s = pc_guns_sound_get(k, j, &n, &name); if (!s) break;
            float top = 0, sum = 0; for (int i = 0; i < n; i++) { if (!(fabsf(s[i]) <= 1.0f)) bad++; if (fabsf(s[i]) > top) top = fabsf(s[i]); sum += s[i] * s[i]; }
            if (was) { float c = 0, a = 0, b = 0; for (int i = 0; i < n; i++) { c += s[i] * was[i]; a += s[i] * s[i]; b += was[i] * was[i]; } c /= sqrtf(a * b); if (c > worst) worst = c; }
            if (!j) printf("%-15s %.2f s  top %.2f  rms %.3f", name, (double)n / 48000.0, (double)top, (double)sqrtf(sum / (float)n));
            memcpy(all + at, s, (size_t)n * 4); at += n; was = s; bytes += n * 4;
        }
        if (!name) break;
        printf("  alike %.2f\n", (double)worst); save(argv[1], name, all, at);
    }
    printf("%.1f MB\n", bytes / 1048576.0);
    /* the fight: 60 pictures a second, blocks of 256 */
    pc_gfx_view cam = { { 5000, 3000, 1175 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0.72f, 0.405f }, 1080 };
    static pc_guns_fx_play t; const char* steps = argc > 2 ? argv[2] : "zepdtZEPT";
    const double len = 3.0 * (double)strlen(steps); const int blocks = (int)(len * 48000.0 / 256.0);
    float* out = (float*)calloc((size_t)blocks * 512 + 48000 * 2, 4);
    double pic = 0; uint32_t frame = 0; float top = 0; double busy = 0, most = 0;
    for (int b = 0; b < blocks; b++) {
        const double now = b * 256.0 / 48000.0;
        const clock_t c0 = clock(); (void)c0;
        struct timespec a0, a1;
        while (pic <= now) { pc_guns_fx_test_play(&cam, 100.0 + pic, steps, &t); t.st.frame = ++frame; memcpy(t.st.cam_eye, cam.eye, 12); memcpy(t.st.cam_right, cam.right, 12); memcpy(t.st.cam_ahead, cam.ahead, 12); t.st.cam_tan[0] = cam.tan[0]; pic += 1.0 / 60.0;
            pc_guns_sound_feed(&t.st, t.shot, t.n); }
        clock_gettime(CLOCK_MONOTONIC, &a0);
        pc_guns_sound_render(out + 512 * b, 256, 0.42f);         /* (LEVEL in pc_guns_sound.c: as in the game) */
        clock_gettime(CLOCK_MONOTONIC, &a1);
        const double us = (double)(a1.tv_sec - a0.tv_sec) * 1e6 + (double)(a1.tv_nsec - a0.tv_nsec) / 1e3; busy += us; if (us > most) most = us;
    }
    for (int i = 0; i < blocks * 512; i++) { if (!(fabsf(out[i]) <= 1.0f)) bad++; if (fabsf(out[i]) > top) top = fabsf(out[i]); }
    save(argv[1], "fight", out, blocks * 512);
    printf("%s fight %.0f s, top %.2f, %.1f us a block of 5333 (most %.0f), %d bad numbers\n", bad ? "[FAIL]" : "[PASS]", len, (double)top, busy / blocks, most, bad);
    /* the world stands still: silence within a third of a second, and nothing is lost */
    float quiet[512 * 80]; memset(quiet, 0, sizeof quiet); pc_guns_sound_render(quiet, 256 * 80, 1.0f);
    float end = 0; for (int i = 512 * 70; i < 512 * 80; i++) end += fabsf(quiet[i]);
    printf("%s a pause is silent\n", end == 0.0f ? "[PASS]" : "[FAIL]");
    return bad || end != 0.0f;
}
