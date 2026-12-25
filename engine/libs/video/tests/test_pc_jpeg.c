/*
 * pc_jpeg.h: a picture written and read back looks the same, and any other bytes are refused without a read past their end
 * (each file is handed over in a block of exactly its size: AddressSanitizer sees one byte too far).
 *
 *   cc -std=gnu17 -Wall -Wextra -fsanitize=address,undefined -I libs/codec -I libs/video \
 *      -o /tmp/test_pc_jpeg libs/video/tests/test_pc_jpeg.c -lm && /tmp/test_pc_jpeg
 *   (Windows: test_pc_jpeg_win.py)
 */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#include "stb_image.h"            /* as cellPngDec.c compiles it */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"      /* as cellPngEnc.c */
#include "pc_jpeg.h"
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static unsigned rnd(void) { static unsigned s = 12345u; s = s * 1664525u + 1013904223u; return s >> 8; }
/* a picture like a game's: soft areas, edges, a little noise */
static void picture(unsigned char* p, unsigned w, unsigned h)
{
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++, p += 3) {
            const int box = (x / 40u + y / 30u) & 1u;
            p[0] = (unsigned char)(40u + 150u * x / w + rnd() % 4u);
            p[1] = (unsigned char)((box ? 60u : 110u) + 80u * y / h + rnd() % 4u);
            p[2] = (unsigned char)(200u - 120u * y / h + rnd() % 4u);
        }
}
static int load(const unsigned char* p, unsigned n)   /* in a block of its own size */
{
    unsigned char* q = (unsigned char*)malloc(n ? n : 1u), *px = (unsigned char*)1;
    unsigned w = 0, h = 0;
    if (n) memcpy(q, p, n);
    const int ok = pc_jpeg_load_mem(q, n, &px, &w, &h);
    CHECK(ok ? px && w >= 8u && h >= 8u && w <= 4096u && h <= 4096u : !px);
    if (ok) { volatile unsigned s = 0; for (size_t i = 0; i < (size_t)w * h * 4u; i += 97u) s += px[i]; free(px); }
    free(q);
    return ok;
}
static void to_mem(void* c, void* d, int n) { pc_jpeg_put(c, d, n); }

int main(void)
{
    static const unsigned size[][2] = { { 640, 360 }, { 8, 8 }, { 17, 33 }, { 1280, 720 }, { 9, 4096 } };
    unsigned char *jpg = NULL, *px = NULL; unsigned n = 0, w = 0, h = 0;
    for (unsigned i = 0; i < sizeof size / sizeof size[0]; i++) {
        const unsigned sw = size[i][0], sh = size[i][1];
        unsigned char* src = (unsigned char*)malloc((size_t)sw * sh * 3u);
        picture(src, sw, sh);
        CHECK(pc_jpeg_save_mem(src, sw, sh, 3, 85, &jpg, &n) && jpg && n > 100u);
        CHECK(pc_jpeg_look(jpg, n, &w, &h) && w == sw && h == sh);
        CHECK(pc_jpeg_load_mem(jpg, n, &px, &w, &h) && w == sw && h == sh);
        double e = 0;
        if (px) for (size_t k = 0; k < (size_t)sw * sh; k++) {
            for (int c = 0; c < 3; c++) { const double d = (double)px[4u * k + (size_t)c] - src[3u * k + (size_t)c]; e += d * d; }
            if (px[4u * k + 3u] != 255) { CHECK(!"alpha"); break; }
        }
        e /= 3.0 * sw * sh;
        printf("%ux%u: %u bytes, mean square error %.1f\n", sw, sh, n, e);
        CHECK(sw < 64u || e < 60.0);
        free(px); px = NULL; free(src);
        if (i) { free(jpg); jpg = NULL; }
        else {
            /* cut off anywhere: refused, but for the last bytes behind the end mark */
            for (unsigned k = 0; k < n; k += k < 700u ? 1u : 211u) CHECK(!load(jpg, k));
            CHECK(!load(jpg, n - 1u) && !load(jpg, n - 2u));
            /* anything flipped: refused or a picture, never a crash */
            int ok = 0;
            unsigned char* m = (unsigned char*)malloc(n);
            for (int r = 0; r < 4000; r++) {
                memcpy(m, jpg, n);
                for (int c = 0; c < 1 + r % 6; c++) m[rnd() % (r & 1 ? 700u : n)] = (unsigned char)rnd();
                ok += load(m, n);
            }
            printf("4000 damaged files: %d still opened, the rest refused\n", ok);
            /* says it is huge, or nothing: refused before anything is allocated */
            for (unsigned k = 2; k + 9u < n; k++) if (jpg[k] == 0xFF && jpg[k + 1] == 0xC0) {
                memcpy(m, jpg, n); m[k + 5] = m[k + 6] = m[k + 7] = m[k + 8] = 0xFF; CHECK(!load(m, n));
                memcpy(m, jpg, n); m[k + 5] = m[k + 6] = 0; CHECK(!load(m, n));
                memcpy(m, jpg, n); m[k + 1] = 0xC2; CHECK(!load(m, n));                   /* progressive */
                break;
            }
            free(m); free(jpg); jpg = NULL;
        }
    }
    /* other files */
    { unsigned char src[32 * 32 * 3]; picture(src, 32, 32);
      pc_jpeg_out o; memset(&o, 0, sizeof o);
      CHECK(stbi_write_png_to_func(to_mem, &o, 32, 32, 3, src, 96) && o.n);
      CHECK(!load(o.p, (unsigned)o.n)); free(o.p);
      for (int r = 0; r < 2000; r++) {
          unsigned char junk[600]; for (unsigned k = 0; k < sizeof junk; k++) junk[k] = (unsigned char)rnd();
          if (r & 1) { junk[0] = 0xFF; junk[1] = 0xD8; junk[2] = 0xFF; }
          CHECK(!load(junk, rnd() % (unsigned)sizeof junk));
      }
      CHECK(!pc_jpeg_load_mem(NULL, 100, &px, &w, &h) && !px);
      CHECK(!pc_jpeg_save_mem(src, 0, 32, 3, 85, &jpg, &n) && !jpg && !pc_jpeg_save_mem(src, 32, 32, 2, 85, &jpg, &n)); }
    printf(fails ? "%d FAILED\n" : "test_pc_jpeg: all right\n", fails);
    return fails != 0;
}
