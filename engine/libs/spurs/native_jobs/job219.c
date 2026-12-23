/* job219.c -- job modules 219 (jobmod_c6e7383dc013_e5400, the light tiles) and 226 (jobmod_e6fe749031f8_e2060, the
 * ambient occlusion), as PC functions (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * On the PS3 these two jobs computed the frame's light and its ambient occlusion, tile by tile, several SPUs on one
 * picture. Here the GPU does that work (rsx_draw_engine.c's light and SSAO passes). What the game still needs of the
 * jobs is their bookkeeping, and the GPU passes need the numbers the jobs were given:
 *   - the shared work counter, 8 bytes in guest memory: the pass, the next tile to hand out, the tiles finished, the
 *     pass's tiles (four big-endian 16-bit words; the pass 0xFFFF = all done), then the passes' count (+8) and
 *     their table (+12, 128 bytes a pass: +0 tiles across x down, +3 bit 0: it has a label, +4 the label's
 *     address, +8 its value);
 *   - the labels the RSX waits on (219: 135; 226: 136 and 137), written when their pass ends;
 *   - the lights and the frame's matrix (219), the passes' constants (226), handed to the draw engine.
 * The first job of a frame to come does all of it in one go. The game starts several jobs for the tiles; the others
 * find the counter at its end and are done at once (the SPU jobs went round and round until the last tile was finished;
 * here the counter goes from its start to its end in one step, so nobody ever waits on it).
 *
 * With the GPU passes off (a test switch: play.ps1 -SpuLighting, or PS3RECOMP_ENG_GPU_LIGHT / _SSAO empty) the light is
 * the SPU job's own work again and these decline (GPU_OFF). PS3_NATIVE_J219=0, PS3_NATIVE_J226=0: off. */
#include "../wws_njob.h"
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define NJ_TLS __declspec(thread)
#else
#define NJ_TLS __thread
#endif
#define LIGHT_BYTES 0x40000          /* more than a SPU's memory holds */

/* set by the port when it moves the job's pixel work to the GPU (gpu_light.c, gpu_ssao.c) */
void (*volatile g_wws_219_lights)(const void* frame_be, const void* lights_be, uint32_t count);
void (*volatile g_wws_226_passes)(const uint8_t* table_be, int npass);

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline void P16(uint8_t* p, uint32_t v) { const uint16_t b = __builtin_bswap16((uint16_t)v); memcpy(p, &b, 2); }

enum { FB_GPU = 1, FB_EA = 2, FB_LIST = 4, FB_TABLE = 8, FB_VERIFY = 16 };
static const char* const s_reasons[] = { "GPU_OFF", "EA", "LIST", "TABLE", "VERIFY", NULL };

static int no(wws_njob* nj, uint32_t why, uint32_t ea, uint32_t size) { nj->fallback = why; nj->bad_ea = ea; nj->bad_size = size; return 0; }

/* the work counter's four words */
typedef struct { uint32_t off, pass, next, done, tiles, last; int end; } Counter;
static void look(const uint8_t* p, Counter* c) { c->pass = R16(p); c->next = R16(p + 2); c->done = R16(p + 4); c->tiles = R16(p + 6); }
static void take_fn(uint8_t* line, void* a)          /* every tile nobody has yet is this job's, and finished */
{
    Counter* c = (Counter*)a;
    uint8_t* p = line + c->off;
    look(p, c);
    c->end = 0;
    if (c->pass == 0xFFFFu || c->next >= c->tiles) { c->next = c->tiles; return; }
    const uint32_t done = c->done + c->tiles - c->next;
    if (done >= c->tiles) {                           /* the pass ends here, and the passes after it with it */
        c->end = 1;
        P16(p, 0xFFFF); P16(p + 2, c->last); P16(p + 4, c->last); P16(p + 6, c->last);
    } else { P16(p + 2, c->tiles); P16(p + 4, done); }/* a SPU-form job still has tiles of it: that one ends it and goes on */
}

#define MAX_PASS 8
typedef struct { const uint8_t* table; uint32_t npass, first; int fresh, end; } Passes;   /* first: the pass it found */

/* 1 = t filled: fresh = the frame's first tile was this job's, end = the labels from `first` on are. 0 = nothing left to
 * do, -1 = declined */
static int take(wws_njob* nj, uint32_t ea, Passes* t)
{
    Counter c = { 0 };
    if (ea & 7u) { no(nj, FB_LIST, ea, 8); return -1; }
    const uint8_t* h = nj->read(nj, ea, 16);
    if (!h) { no(nj, FB_EA, ea, 16); return -1; }
    look(h, &c);
    c.off = ea & 127u;
    if (c.pass == 0xFFFFu || c.next >= c.tiles) return 0;
    const uint32_t tab = R32(h + 12);
    t->npass = R16(h + 8);
    if (!t->npass || t->npass > MAX_PASS || c.pass >= t->npass) { no(nj, FB_TABLE, ea, t->npass); return -1; }
    t->table = nj->read(nj, tab, t->npass * 128u);
    if (!t->table) { no(nj, FB_EA, tab, t->npass * 128u); return -1; }
    for (uint32_t k = 0; k < t->npass; k++)           /* a label nj->put would not write: the RSX would wait for it for good */
        if ((t->table[128u * k + 3] & 1) && (R32(t->table + 128u * k + 4) & 15u)) { no(nj, FB_TABLE, tab, k); return -1; }
    const uint8_t* last = t->table + 128u * (t->npass - 1u);
    c.last = (uint32_t)last[0] * last[1];
    nj->line_update(nj, ea, take_fn, &c);
    if (c.next >= c.tiles) return 0;
    t->first = c.pass; t->fresh = !c.pass && !c.next; t->end = c.end;
    return 1;
}
/* the labels, as each pass's last tile wrote them: after the counter, like the SPU job */
static void labels(wws_njob* nj, const Passes* t)
{
    for (uint32_t k = t->end ? t->first : t->npass; k < t->npass; k++) {
        const uint8_t* p = t->table + 128u * k;
        if (p[3] & 1) nj->put(nj, R32(p + 4), p + 8, 4, NULL);
    }
}

/* 219: buffer set 1 is a list: the frame's block (0x100 bytes: +0 the counter's address, +0x10 a matrix, +0x90 the
 * lights' count, +0x98 a scale), then the lights, 0x30 bytes each */
static int run219(wws_njob* nj)
{
    void (*const lights_to)(const void*, const void*, uint32_t) = g_wws_219_lights;
    if (!lights_to) return no(nj, FB_GPU, 0, 0);
    if (nj->capture) return no(nj, FB_VERIFY, 0, 0);
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || !b->list || b->size < 8 || (b->size & 7u)) return no(nj, FB_LIST, b->ea, b->size);
    const uint8_t* l = nj->read(nj, b->ea, b->size);
    if (!l) return no(nj, FB_EA, b->ea, b->size);
    const uint32_t fsz = R32(l) & 0x7FFFu, fea = R32(l + 4);
    if (fsz < 0x100u) return no(nj, FB_LIST, fea, fsz);
    const uint8_t* f = nj->read(nj, fea, 0x100);
    if (!f) return no(nj, FB_EA, fea, 0x100);
    const uint32_t state = R32(f);
    /* the lights: one list element up to 341 of them, then more elements, as a rule one behind the other in memory */
    static NJ_TLS uint8_t* t_copy;
    uint32_t n = R32(f + 0x90), have = 0;
    const uint8_t* lights = NULL;
    for (uint32_t o = 8; o + 8 <= b->size && n; o += 8) {
        const uint32_t sz = R32(l + o) & 0x7FFFu, ea = R32(l + o + 4);
        if (!sz) continue;
        const uint8_t* p = nj->read(nj, ea, sz);
        if (!p) return no(nj, FB_EA, ea, sz);
        if (!have) lights = p;
        else if (p != lights + have) {
            if (!t_copy && !(t_copy = (uint8_t*)malloc(LIGHT_BYTES))) return no(nj, FB_EA, ea, sz);
            if (have + sz > LIGHT_BYTES) return no(nj, FB_LIST, ea, have + sz);
            if (lights != t_copy) { memcpy(t_copy, lights, have); lights = t_copy; }
            memcpy(t_copy + have, p, sz);
        }
        have += sz;
    }
    if ((uint64_t)n * 0x30u > have) n = have / 0x30u;
    Passes t;
    const int r = take(nj, state, &t);
    if (r <= 0) return r == 0;
    if (t.fresh) lights_to(f, lights, n);                          /* before the label: the RSX draws the light after it */
    labels(nj, &t);
    return 1;
}

/* 226: buffer set 1's first word is the counter's address */
static int run226(wws_njob* nj)
{
    void (*const passes_to)(const uint8_t*, int) = g_wws_226_passes;
    if (!passes_to) return no(nj, FB_GPU, 0, 0);
    if (nj->capture) return no(nj, FB_VERIFY, 0, 0);
    const wws_nbuf* b = &nj->buf[1];
    if (!b->used || !b->load || b->list || b->size < 16) return no(nj, FB_LIST, b->ea, b->size);
    const uint8_t* p = nj->read(nj, b->ea, 16);
    if (!p) return no(nj, FB_EA, b->ea, 16);
    const uint32_t state = R32(p);
    Passes t;
    const int r = take(nj, state, &t);
    if (r <= 0) return r == 0;
    if (t.fresh) passes_to(t.table, (int)t.npass);
    labels(nj, &t);
    return 1;
}

const wws_nmod wws_nmod_219 = { 219, "light tiles (GPU)", run219, NULL, s_reasons, 0x2u, 1 };
const wws_nmod wws_nmod_226 = { 226, "ambient occlusion (GPU)", run226, NULL, s_reasons, 0u, 1 };
