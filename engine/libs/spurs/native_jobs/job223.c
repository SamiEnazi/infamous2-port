/* job223.c -- job 223 as a whole PC function: the world's skinned meshes (people, cars' parts, Cole) and the loose ones
 * the game draws with them.
 *
 * The PPU makes a queue of mesh segments (up to 1024 vertices each) and a place in its command buffer for each one's
 * draw, and starts this job on several threads. Each claims segments one after the other from the queue's counter until
 * the queue is empty, its time is spent or its piece of the vertex ring is nearly full (then it says so in the queue's
 * second counter and the game starts it again):
 *
 *   known segments     drawn from the port's own copy of the mesh, skinned by the GPU (ops->known: natives/spu/
 *                      edge223_lists_native.c): no vertex is touched here. In play nearly all of them.
 *   the others         vertices unpacked, skinned, hidden triangles dropped, packed for the GPU (ops->geometry:
 *                      natives/spu/edge223_native.c), indexes and vertices into the thread's ring in video memory, and
 *                      the draw's commands into the segment's place, as a native draw list when those are on (ops->list).
 *
 * Every claim is one update of the queue's line, so a segment of a kind that is not here (seg_open) simply stays in the
 * queue: the job declines at that point and its SPU form goes on with the rest of the queue. */
#include "job_io.h"
#include "ps3emu/ps3_edge223.h"

#include <emmintrin.h>
#if defined(_WIN32)
#include <windows.h>
#define NJ_TLS __declspec(thread)
static uint64_t now_us(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e6 / (double)f.QuadPart);
}
static void breathe(void) { SwitchToThread(); }
#else
#include <sched.h>
#include <time.h>
#define NJ_TLS __thread
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
static void breathe(void) { sched_yield(); }
#endif
#include <stdio.h>
#include <stdlib.h>

static const edge223_ops* volatile s_ops;
void edge223_register(const edge223_ops* ops) { s_ops = ops; }

enum { FB_PORT = 32, FB_VERIFY = 64, FB_KIND = 128, FB_RING = 256 };
static const char* const s_reasons[] = { IO_REASONS, "MESH_CODE", "VERIFY", "KIND", "RING", NULL };

#define TICKS_PER_US 79.8        /* the header's time is in the PS3's clock */
#define ROOM_LEAST   0xC000u     /* a segment may need this much of the ring */
#define PLACE_MAX    0xFF0u      /* a draw's place: a byte, in 16-byte units */
#define FULL_WAIT_US 500000u     /* a full ring: how long the GPU may take to empty it */

typedef struct {
    uint8_t desc[0x20], info[0x50], out[0x20], view[0x80];
    edge_seg g;
    uint32_t place, len;         /* the draw's place in the command buffer */
    uint32_t n_out;              /* vertex arrays: 1 position, 2 and normal, 3 and tangent */
} Seg;

/* ---- the segment ------------------------------------------------------------------------------------------------ */
/* one attribute of a vertex layout: offset, type, components, meaning (1 position, 2 normal, 3 tangent) */
static int attr_is(const uint8_t* a, uint32_t off, uint32_t type, uint32_t comps, uint32_t what)
{
    return a[0] == off && a[1] == type && a[2] == comps && a[3] == what;
}
/* size bytes at ea, at a multiple of 16 */
static const uint8_t* piece(wws_njob* nj, uint32_t ea, uint32_t size) { return ea & 15 ? NULL : nj->read(nj, ea, size); }

/* the queue's entry at ea: 1, or 0 = not a kind that is here (nj->bad_*: where) */
static int seg_open(wws_njob* nj, uint32_t ea, Seg* s)
{
    edge_seg* g = &s->g;
    const uint8_t* p = piece(nj, ea, 0x20);
    nj->bad_ea = ea; nj->bad_op = 1;
    if (!p) return 0;
    memcpy(s->desc, p, 0x20);
    if (!(p = piece(nj, R32(s->desc + 4), 0x50))) return 0;
    memcpy(s->info, p, 0x50);
    const uint8_t* in = s->info;
    memset(g, 0, sizeof *g);
    g->desc = s->desc; g->info = in;
    g->verts = R16(in + 8);
    const int skinned = (in[6] & 15) == 3;
    nj->bad_op = 2; nj->bad_size = R32(in);
    const uint32_t tables = in[0] & 15;                               /* the vertex tables it unpacks to, and one for the culling */
    if ((in[0] & 0x90) != 0x80 || tables < 2 || tables > 3 || R16(in + 4) != 0xFFFF || in[6] >> 4 != 3 || ((in[6] & 15) && !skinned) || in[7] ||
        R32(in + 12) != 0xFFFFFFFFu || !g->verts || g->verts > EDGE_VERTS || s->desc[27] > 16) return 0;
    /* the layouts */
    nj->bad_op = 3;
    const uint8_t* t = piece(nj, R32(s->desc + 16), 0x20);
    if (!t || R32(t) < 24 || R32(t) > 32 || R32(t + 16) < 16 || R32(t + 16) > 32) return 0;
    const uint32_t two = R32(t + 8), no = R32(t + 16);
    const uint8_t *f1 = piece(nj, R32(t + 4), 0x20), *f2 = two ? piece(nj, R32(t + 12), 0x10) : NULL, *fo = piece(nj, R32(t + 20), no);
    if (!f1 || !fo || (two && (two != 0x10 || !f2))) return 0;
    memset(s->out, 0, sizeof s->out);
    memcpy(s->out, fo, no);
    if (f1[0] != 2 || f1[1] != 9 || !attr_is(f1 + 8, 0, 8, 3, 1) || !attr_is(f1 + 16, 6, 9, 3, 2)) return 0;
    if (f2 && (tables < 3 || f2[0] != 1 || f2[1] != 3 || !attr_is(f2 + 8, 0, 9, 3, 3))) return 0;
    const uint8_t* o = s->out;
    s->n_out = o[0]; g->stride = o[1];
    if (s->n_out < 1 || s->n_out > 3 || g->stride != 8 + 4 * s->n_out || !attr_is(o + 8, 0, 2, 3, 1) ||
        (s->n_out > 1 && !attr_is(o + 16, 12, 6, 1, 2)) || (s->n_out > 2 && (!f2 || !attr_is(o + 24, 16, 6, 1, 3)))) return 0;
    for (uint32_t i = 0; i < s->n_out; i++) if (o[13 + 8 * i] > 15) return 0;
    /* the streams */
    nj->bad_op = 4;
    const uint32_t n = g->verts;
    g->index_n = R16(in + 36); g->pos_n = R16(in + 38); g->tan_n = f2 ? R16(in + 40) : 0;
    if (g->pos_n < 9 * n || (f2 && g->tan_n < 3 * n) || g->index_n < 8) return 0;
    g->index = piece(nj, R32(in + 16), g->index_n);
    g->pos = piece(nj, R32(in + 20), g->pos_n);
    g->tan = f2 ? piece(nj, R32(in + 24), g->tan_n) : NULL;
    if (!(p = piece(nj, R32(s->desc + 20), 0x80))) return 0;
    memcpy(s->view, p, 0x80);
    if (nj->fit_view) nj->fit_view(s->view);
    g->view = s->view;
    g->origin = in[58] == 16 ? piece(nj, R32(in + 60), 16) : NULL;
    if (!g->index || !g->pos || (f2 && !g->tan) || !g->origin || !edge_index_ok(g->index, g->index_n, R16(in + 10))) return 0;
    /* the matrices: two runs from the object's, or a loose mesh's own one */
    nj->bad_op = 5;
    const uint32_t own = R32(s->desc + 12), b0 = R16(in + 54), b1 = R16(in + 56), bones = R16(in + 48);
    if (skinned) {
        const uint32_t m = R32(s->desc + 8);
        g->mats[0] = b0 / 48; g->mats[1] = b1 / 48; g->bones_n = bones;
        if (own || b0 % 48 || b1 % 48 || !b0 || g->mats[0] + g->mats[1] > EDGE_BONES || bones < 8 * n) return 0;
        g->mat[0] = piece(nj, m + R16(in + 50), b0);
        g->mat[1] = b1 ? piece(nj, m + R16(in + 52), b1) : NULL;
        g->bones = piece(nj, R32(in + 32), bones);
        if (!g->mat[0] || (b1 && !g->mat[1]) || !g->bones) return 0;
    } else {
        if (b0 || b1) return 0;
        if (own && !(g->extra = piece(nj, own, 48))) return 0;
    }
    nj->bad_op = 6;
    s->place = R32(s->desc); s->len = 16u * in[1];
    if (!s->len || (s->place & 15) || (nj->job && !nj->read(nj, s->place, s->len))) return 0;   /* (a recording has no copy of it) */
    nj->bad_ea = nj->bad_size = nj->bad_op = 0;
    return 1;
}

/* the queue's line: halfword 1 the segments, halfword 2 the next one, word 3 their entries */
enum { CLAIM_NONE, CLAIM_GOT, CLAIM_KIND };
typedef struct { wws_njob* nj; Seg* s; int got; } Claim;
static void claim_fn(uint8_t* line, void* a)
{
    Claim* c = (Claim*)a;
    const uint32_t n = R16(line + 2), i = R16(line + 4);
    c->got = CLAIM_NONE;
    if (n <= i) return;
    if (!seg_open(c->nj, R32(line + 12) + 0x20 * i, c->s)) { c->got = CLAIM_KIND; return; }
    W16(line + 4, i + 1);
    c->got = CLAIM_GOT;
}

/* ---- the ring ---------------------------------------------------------------------------------------------------
 * A thread number's line: where the ring begins (address, and as the GPU counts), where it ends, the next free byte, the
 * memory it is in, the address of the label the GPU writes when it has drawn from it, and the label's value as last seen.
 * The line before all of them: one shared reserve for a ring that is full. */
typedef struct { uint32_t ea, off, loc, label, next; int wrapped, stuck; } Room;   /* stuck: the GPU did not empty it in time */
enum { RING_OK, RING_FULL, RING_NEVER };
typedef struct { wws_njob* nj; uint32_t size; Room* r; int res; } Take;

static uint32_t label_now(wws_njob* nj, uint32_t ea) { const uint8_t* p = nj->read(nj, ea, 4); return p ? R32(p) : 0; }
static void take_fn(uint8_t* l, void* a)
{
    Take* t = (Take*)a;
    const uint32_t begin = R32(l), end = R32(l + 8), put = R32(l + 12), size = t->size;
    t->res = RING_NEVER;
    if (((begin | put) & 15) || end <= begin || 2 * (uint64_t)size > end - begin || put < begin || put > end) return;
    const int wrap = put + size > end;
    uint32_t seen = R32(l + 24);
    for (int fresh = 0; ; fresh = 1) {
        if (fresh || !seen) { seen = label_now(t->nj, R32(l + 20)); fresh = 1; W32(l + 24, seen); }
        if (!((seen > put && seen <= put + size) || (wrap && seen <= begin + size))) break;
        if (fresh) { t->res = RING_FULL; return; }
    }
    Room* r = t->r;
    r->ea = wrap ? begin : put;
    r->off = R32(l + 4) + (r->ea - begin);
    r->loc = R32(l + 16); r->label = R32(l + 20); r->wrapped = wrap;
    r->next = r->ea + size;
    W32(l + 12, r->next);
    t->res = RING_OK;
}
static void reserve_fn(uint8_t* l, void* a)
{
    Take* t = (Take*)a;
    const uint32_t put = R32(l + 12), end = R32(l + 8);
    if ((put & 15) || put > end || t->size > end - put) { W32(l + 20, R32(l + 20) + t->size); return; }   /* (what was missing is counted) */
    Room* r = t->r;
    r->ea = put; r->off = R32(l + 4) + (put - R32(l)); r->loc = R32(l + 16); r->label = 0; r->wrapped = 0;
    r->next = put + t->size;
    W32(l + 12, r->next);
    t->res = RING_OK;
}
static int ring_take(wws_njob* nj, uint32_t rings, uint32_t size, Room* r)
{
    Take t = { nj, size, r, RING_NEVER };
    const uint32_t line = rings + 128 + 128 * nj->spu;
    nj->line_update(nj, line, take_fn, &t);
    if (t.res == RING_OK) return 1;
    const int full = t.res == RING_FULL;
    if (nj->read(nj, rings, 128)) nj->line_update(nj, rings, reserve_fn, &t);
    if (t.res == RING_OK) return 1;
    if (!full) return 0;
    for (const uint64_t t0 = now_us(); now_us() - t0 < FULL_WAIT_US; ) {
        for (int i = 0; i < 64; i++) _mm_pause();
        breathe();
        nj->line_update(nj, line, take_fn, &t);
        if (t.res != RING_FULL) return t.res == RING_OK;
    }
    static int said;
    r->stuck = 1;
    if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED)) fprintf(stderr, "[ncull] 223: the vertex ring %u stayed full for %u ms: a mesh is not drawn\n", nj->spu, FULL_WAIT_US / 1000);
    return 0;
}
/* the bytes free in one piece */
static uint32_t ring_room(wws_njob* nj, uint32_t rings)
{
    const uint8_t* l = nj->read(nj, rings + 128 + 128 * nj->spu, 128);
    if (!l) return 0;
    const uint32_t begin = R32(l), end = R32(l + 8), put = R32(l + 12), seen = label_now(nj, R32(l + 20));
    if (seen > put) return seen - put;
    const uint32_t a = end - put, b = seen - begin;
    return b > a ? b : a;
}

/* ---- the draw's commands ---------------------------------------------------------------------------------------- */
#define CMD(method, count) ((uint32_t)(count) << 18 | (method))
#define SAME 0x40000000u                          /* every word to the same method */
enum { NOP = 0x100, VTX_CACHE = 0x1710, VTX_CACHE_FILE = 0x1714, VTX_OFFSET = 0x1680, VTX_FORMAT = 0x1740, INDEX_ADDR = 0x181C,
       BEGIN_END = 0x1808, DRAW_INDEX = 0x1824, LABEL_OFFSET = 0x1D6C, LABEL_VALUE = 0x1D74 };
#define CMDS_MAX 0x1000u                          /* more than a place holds: 1024 vertices' triangles are 100 words */
typedef struct {
    uint8_t b[128 + PLACE_MAX + CMDS_MAX], skip[PLACE_MAX + 128];   /* b: the place's copy, its lines where they are */
    uint8_t tail[0x4000];                         /* zeros but for the moment of a put: which bytes mean nothing */
    uint32_t at, cur;
} Cmds;
static void w(Cmds* c, uint32_t v) { if (c->cur + 4 <= sizeof c->b) W32(c->b + c->cur, v); c->cur += 4; }

static void draw_cmds(Cmds* c, const Seg* s, const Room* r, uint32_t vtx_off, uint32_t n)
{
    if (r->wrapped) for (int i = 0; i < 4; i++) { w(c, CMD(i ? VTX_CACHE_FILE : VTX_CACHE, 1)); w(c, 0); }   /* old data where the new is */
    for (uint32_t i = 0; i < s->n_out; i++) {
        const uint8_t* a = s->out + 8 + 8 * i;
        w(c, CMD(VTX_FORMAT + 4 * a[5], 1)); w(c, s->g.stride << 8 | (uint32_t)a[2] << 4 | a[1]);
        w(c, CMD(VTX_OFFSET + 4 * a[5], 1)); w(c, (vtx_off + a[0]) | r->loc << 31);
    }
    w(c, CMD(VTX_CACHE_FILE, 1)); w(c, 0);
    const uint32_t off = r->off & 0x1FFFFFFF;
    w(c, CMD(INDEX_ADDR, 2)); w(c, off); w(c, (r->loc & 255) | 16);
    w(c, CMD(BEGIN_END, 1)); w(c, 5);
    uint32_t at = 0;
    const uint32_t first = (((off + 127) & ~127u) - off) >> 1;       /* up to the index data's next 128-byte line */
    if (first && first < n) { w(c, CMD(DRAW_INDEX, 1)); w(c, (first - 1) << 24); at = first; n -= first; }
    const uint32_t groups = (n + 255) >> 8;                           /* (n <= 24576: one command holds them) */
    w(c, SAME | CMD(DRAW_INDEX, groups));
    for (; n > 256; n -= 256, at += 256) w(c, 0xFF000000u | at);
    if (n) w(c, (n - 1) << 24 | at);
    w(c, CMD(BEGIN_END, 1)); w(c, 0);
}
/* no command may cross a 128-byte line: one that does becomes two. 0 = no room */
static int split_cmds(Cmds* c)
{
    for (uint32_t p = c->at; p < c->cur; ) {
        const uint32_t h = R32(c->b + p), n = (h >> 18) & 0x7FF, next = (p + 128) & ~127u;
        if (p + 4 * n < next) { p += 4 + 4 * n; continue; }
        if (c->cur + 4 > sizeof c->b || c->cur < next) return 0;
        const uint32_t here = (next - (p + 4)) >> 2;
        memmove(c->b + next + 4, c->b + next, c->cur - next);
        W32(c->b + p, here ? (h & ~0x1FFC0000u) | here << 18 : 0);
        W32(c->b + next, ((h & ~0x1FFC0000u) | (n - here) << 18) + (h & SAME ? 0 : 4 * here));
        c->cur += 4;
        p = next;
    }
    return 1;
}
/* the place filled with c's commands (drawn = 0: with none) */
static void place_put(wws_njob* nj, Cmds* c, const Seg* s, int drawn)
{
    const uint32_t end = c->at + s->len;
    if (!drawn || c->cur > end) c->cur = c->at;
    memset(c->skip, 0, s->len);
    if (c->cur < end) {
        W32(c->b + c->cur, SAME | CMD(NOP, (end - c->cur) / 4 - 1));
        memset(c->b + c->cur + 4, 0, end - c->cur - 4);
        memset(c->skip + (c->cur + 4 - c->at), 1, end - c->cur - 4);
    }
    nj->put(nj, s->place, c->b + c->at, s->len, c->skip);
}

/* size bytes of which the first `real` mean something */
static void data_put(wws_njob* nj, Cmds* c, uint32_t ea, const uint8_t* src, uint32_t size, uint32_t real)
{
    for (uint32_t o = 0; o < size; o += 0x4000) {
        const uint32_t n = size - o < 0x4000 ? size - o : 0x4000, k = real <= o ? 0 : real - o < n ? real - o : n;
        memset(c->tail + k, 1, n - k);
        nj->put(nj, ea + o, src + o, n, c->tail);
        memset(c->tail + k, 0, n - k);
    }
}

/* the claimed segment; returns what it took of the ring */
static uint32_t seg_draw(wws_njob* nj, const edge223_ops* ops, Cmds* c, const Seg* s, uint32_t rings, int* stuck)
{
    edge_geo geo;
    Room r;
    r.stuck = 0;
    uint32_t took = 0;
    int drawn = 0;
    c->at = c->cur = s->place & 127;
    if (!ops->geometry(&s->g, &geo)) {
        static int said;
        if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 4)
            fprintf(stderr, "[ncull] 223: a mesh's data make no sense (%u vertices, info 0x%08X): not drawn\n", s->g.verts, R32(s->desc + 4));
        geo.kept = 0;
    }
    if (geo.kept) {
        const uint32_t ni = ((geo.kept + 7) & ~7u) * 2, real = s->g.stride * s->g.verts, nv = (real + 15) & ~15u;
        took = (ni + nv + 127) & ~127u;
        if (ring_take(nj, rings, took, &r)) {
            data_put(nj, c, r.ea, geo.idx, ni, 2 * geo.kept);
            data_put(nj, c, r.ea + ni, geo.vtx, nv, real);
            draw_cmds(c, s, &r, r.off + ni, geo.kept);
            const uint32_t end = c->at + s->len;
            if (c->cur <= end && ops->list) c->cur = ops->list(s->desc, c->b, c->at, c->cur, s->len);
            if (r.label) { w(c, CMD(LABEL_OFFSET, 1)); w(c, r.label & 0xFF0); w(c, CMD(LABEL_VALUE, 1)); w(c, r.next); }
            drawn = c->cur <= sizeof c->b && split_cmds(c);
        }
    }
    place_put(nj, c, s, drawn);
    *stuck = r.stuck;
    return took;
}

static int run223(wws_njob* nj)
{
    const edge223_ops* ops = s_ops;
    if (!ops) return io_decline(nj, FB_PORT, 0, 0);
    if (nj->capture) return io_decline(nj, FB_VERIFY, 0, 0);
    const wws_nbuf* b = &nj->buf[1];
    const uint8_t* h = b->used && b->load && !b->list && b->size >= 16 ? nj->read(nj, b->ea, 16) : NULL;
    if (!h) return io_decline(nj, IO_PARAM, b->ea, b->size);
    const uint32_t rings = R32(h), queue = R32(h + 4), unfinished = R32(h + 8), ticks = R32(h + 12);
    if ((rings & 127) || (queue & 127) || nj->spu > 15 || !nj->read(nj, queue, 128) ||
        !nj->read(nj, rings + 128 + 128 * nj->spu, 128)) return io_decline(nj, FB_RING, rings, nj->spu);
    static NJ_TLS Cmds* c;
    if (!c && !(c = (Cmds*)calloc(1, sizeof(Cmds)))) return io_decline(nj, IO_MEM, 0, sizeof(Cmds));

    const uint64_t t0 = now_us(), limit = nj->job && ticks ? (uint64_t)(ticks / TICKS_PER_US) : ~0ull;   /* (a replay: no clock) */
    uint32_t room = 0;
    int stuck = 0;
    while (!stuck) {
        if (room < ROOM_LEAST && (room = ring_room(nj, rings)) < ROOM_LEAST) break;
        if (ops->known) ops->known(nj, nj->line_update, queue);
        Seg s;
        Claim cl = { nj, &s, CLAIM_NONE };
        nj->line_update(nj, queue, claim_fn, &cl);
        if (cl.got == CLAIM_NONE) return 1;
        if (cl.got == CLAIM_KIND) { nj->fallback |= FB_KIND; return 0; }       /* (see the top: the SPU form goes on from here) */
        const uint32_t took = seg_draw(nj, ops, c, &s, rings, &stuck);
        room = room > took ? room - took : 0;
        if (now_us() - t0 >= limit) break;
    }
    if (io_cursor(nj, unfinished)) nj->atomic_add(nj, unfinished, 1);
    return 1;
}

const wws_nmod wws_nmod_223 = { 223, "meshes", run223, NULL, s_reasons, 0, 0 };
