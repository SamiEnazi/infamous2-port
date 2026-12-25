/* pc_jpeg.h -- small JPEG pictures in memory (the saves' PC.JPG): written from RGB rows, read back as RGBA rows.
 *
 * The codec is the engine's own copy of stb_image 2.30 / stb_image_write 1.16 (libs/codec, public domain or MIT), which
 * cellPngDec.c and cellPngEnc.c already compile with JPEG in it: nothing new is linked. rsx_image_load_png_mem has a private
 * copy that knows PNG only, so it does NOT open a JPEG; pc_jpeg_load_mem does.
 *
 * A player may put any file in a save's folder, so the reader looks before it decodes: it walks the file's segments inside
 * the bytes it was given and takes only what the writer below makes and most programs write -- a baseline JPEG (8 bits, grey
 * or three colours, each side 8 .. 4096) that is there to its end. Anything else (progressive, CMYK, cut off, another kind
 * of file) is refused, never guessed at. Any thread.
 */
#ifndef PC_JPEG_H
#define PC_JPEG_H
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
/* libs/codec/stb_image.h and stb_image_write.h, compiled by cellPngDec.c / cellPngEnc.c */
extern unsigned char* stbi_load_from_memory(unsigned char const* buffer, int len, int* x, int* y, int* channels_in_file, int desired_channels);
extern int stbi_write_jpg_to_func(void (*func)(void* context, void* data, int size), void* context, int x, int y, int comp,
                                  const void* data, int quality);
#ifdef __cplusplus
}
#endif

enum { PC_JPEG_SIDE_MIN = 8, PC_JPEG_SIDE_MAX = 4096, PC_JPEG_BYTES_MAX = 32 << 20 };

typedef struct { unsigned char* p; size_t n, cap; int bad; } pc_jpeg_out;
static inline void pc_jpeg_put(void* context, void* data, int size)
{
    pc_jpeg_out* o = (pc_jpeg_out*)context;
    if (o->bad || size <= 0) return;
    if (o->n + (size_t)size > o->cap) {
        size_t c = o->cap ? o->cap : 65536u;
        while (c < o->n + (size_t)size) c *= 2u;
        unsigned char* q = (unsigned char*)realloc(o->p, c);
        if (!q) { o->bad = 1; return; }
        o->p = q; o->cap = c;
    }
    memcpy(o->p + o->n, data, (size_t)size);
    o->n += (size_t)size;
}
/* `comp` bytes a pixel (3 = R,G,B; 4 = R,G,B,x), rows without a gap; quality 1 .. 100 (up to 90: the colours at half size,
 * 4:2:0). malloc'd, the caller frees it. 1 = done. */
static inline int pc_jpeg_save_mem(const unsigned char* px, unsigned w, unsigned h, int comp, int quality,
                                   unsigned char** jpg, unsigned* size)
{
    pc_jpeg_out o;
    memset(&o, 0, sizeof o);
    if (jpg) *jpg = NULL;
    if (size) *size = 0;
    if (!px || !jpg || !size || (comp != 3 && comp != 4) || !w || !h || w > PC_JPEG_SIDE_MAX || h > PC_JPEG_SIDE_MAX) return 0;
    if (!stbi_write_jpg_to_func(pc_jpeg_put, &o, (int)w, (int)h, comp, px, quality) || o.bad || !o.n) { free(o.p); return 0; }
    *jpg = o.p; *size = (unsigned)o.n;
    return 1;
}

/* Is it a JPEG that pc_jpeg_load_mem takes? Its size without decoding it. */
static inline int pc_jpeg_look(const unsigned char* p, unsigned n, unsigned* w, unsigned* h)
{
    if (!p || n < 64u || n > (unsigned)PC_JPEG_BYTES_MAX || p[0] != 0xFF || p[1] != 0xD8) return 0;
    unsigned at = 2, fw = 0, fh = 0, comps = 0, scans = 0;
    while (!scans) {                                    /* the segments up to the picture's data */
        if (at + 4u > n || p[at] != 0xFF) return 0;
        const unsigned m = p[at + 1];
        if (m == 0xFF) { at++; continue; }              /* a fill byte */
        const unsigned len = ((unsigned)p[at + 2] << 8) | p[at + 3];
        if (m < 0xC0 || (m >= 0xD0 && m <= 0xD9) || len < 2u || len > n - at - 2u) return 0;   /* (n - at >= 4) */
        const unsigned char* const s = p + at + 4;
        if (m == 0xC0) {                                /* baseline: the size, the colours */
            if (fw || len < 8u + 3u || s[0] != 8) return 0;
            fh = ((unsigned)s[1] << 8) | s[2]; fw = ((unsigned)s[3] << 8) | s[4]; comps = s[5];
            if ((comps != 1u && comps != 3u) || len != 8u + 3u * comps) return 0;
            if (fw < PC_JPEG_SIDE_MIN || fh < PC_JPEG_SIDE_MIN || fw > PC_JPEG_SIDE_MAX || fh > PC_JPEG_SIDE_MAX) return 0;
        } else if (m >= 0xC1 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            return 0;                                   /* progressive, lossless, arithmetic: not ours */
        } else if (m == 0xDA) {
            if (!fw || len < 3u || s[0] != comps) return 0;   /* every colour in the one scan */
            scans = 1;
        }
        at += 2u + len;
    }
    unsigned e = n;                                     /* the end mark: a file cut off is not shown half */
    const unsigned low = n - at > 64u ? n - 64u : at;
    while (e >= low + 2u && !(p[e - 2] == 0xFF && p[e - 1] == 0xD9)) e--;
    if (e < low + 2u) return 0;
    if (w) *w = fw;
    if (h) *h = fh;
    return 1;
}
/* A JPEG's bytes as tightly packed R,G,B,A rows (A = 255; malloc'd, the caller frees them). 1 = loaded; else 0 and *rgba = NULL. */
static inline int pc_jpeg_load_mem(const unsigned char* p, unsigned n, unsigned char** rgba, unsigned* w, unsigned* h)
{
    unsigned lw = 0, lh = 0;
    int x = 0, y = 0, c = 0;
    if (rgba) *rgba = NULL;
    if (!rgba || !w || !h || !pc_jpeg_look(p, n, &lw, &lh)) return 0;
    unsigned char* px = stbi_load_from_memory(p, (int)n, &x, &y, &c, 4);
    if (!px) return 0;
    if (x != (int)lw || y != (int)lh) { free(px); return 0; }   /* (stb allocates with malloc) */
    *rgba = px; *w = lw; *h = lh;
    return 1;
}
#endif
