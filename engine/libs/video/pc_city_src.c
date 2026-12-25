/* pc_city_src.c -- the city registry's source side (pc_city.h): reads a static instance of the game ONCE, on a worker,
 * and turns it into registry records and PC geometry. No guest calls, no ppu_context; guest memory is read only.
 *
 * WHAT IS READ (big-endian, all of it made by the loader and constant afterwards)
 *   instance  +0x00 object header (hidden bits; +0x14 / +0x1C its transforms and sector matrices)  +0x30 model
 *             +0x50 entity (+0xF8 joint matrices)  +0x54 entry table  +0x58 mobility (1 = static)  +0x5C joint
 *             +0x60 the member of its group that draws for it  +0x64 + 4 slot: a group's own stream
 *   model     +0 draws, +4 their count, +0x28 + 8 slot: {stream, bytes}; slot 0 = the picture, 2 = shadow maps
 *   stream    the culling job's (210) byte code: boxes, distance switches, items {class bucket, entry index}
 *   entry     16 B {flags, variation, record, transform, sector, material block}; the game writes these when it hides or
 *             recolours something: the guard and pc_city_src_touch are for them
 *   record    0x50 B: box, uniform scale, offset, three vertex streams, indices, position format
 *   material  block -> object -> shader -> per pass a class (its constants, vertex attributes, per-object operations)
 *
 * A PLACED OBJECT QUALIFIES when every constant its programs read is made of its matrix, its material and its variation,
 * all its textures are the material's own, and its distance conditions are one range round one centre. Whatever does not
 * stays with the old path, object by object and pass by pass, and is counted by reason. */
#include "pc_city_core.h"
#include "pc_backing.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <smmintrin.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include "../../runtime/platform/win32_compat.h"        /* VirtualQuery */
#endif

extern uint8_t* vm_base;
extern uint8_t  g_vm_page_bitmap[65536 / 8];
extern uint32_t cellGcmResolveLocated(int local, uint32_t offset);
extern volatile uint32_t g_wws_draw_learn_scale;          /* libs/spurs/wws_njob.h */
/* rsx_draw_engine.c: a texture by its descriptor's words: its picture's content and shape in one number (0 = its memory is not
 * there; NULL sparse / id: not asked for), and a cheap one of a few of its bytes. Any thread; nothing is locked or kept */
extern int rsx_draw_engine_tex_identity(const uint32_t d[11], uint64_t* id, uint64_t* sparse);

/* ---- guest memory ------------------------------------------------------------------------------------------------------ */
/* The bitmap is a cache, not the answer: a page nobody asked about yet is not in it (nearly the whole scene, when only it was
 * asked). Then the system is asked once and a yes is kept, as the job runner does (spu_dma.h). Nothing is committed here. */
static int page_ask(uint32_t p)
{
    MEMORY_BASIC_INFORMATION mi;
    if (!vm_base || !VirtualQuery(vm_base + ((size_t)p << 16), &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    __atomic_fetch_or(&g_vm_page_bitmap[p >> 3], (uint8_t)(1u << (p & 7u)), __ATOMIC_RELEASE);
    return 1;
}
static int pages_ok(uint32_t ea, uint32_t n)
{
    if (ea < 0x10000u || !n || ea + (n - 1u) < ea) return 0;
    for (uint32_t p = ea >> 16, e = (ea + n - 1u) >> 16; p <= e; p++)
        if (!(__atomic_load_n(&g_vm_page_bitmap[p >> 3], __ATOMIC_RELAXED) >> (p & 7u) & 1u) && !page_ask(p)) return 0;
    return 1;
}
static const uint8_t* G(uint32_t ea, uint32_t n) { return pages_ok(ea, n) ? vm_base + ea : NULL; }
static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint16_t R16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline int16_t  S16(const uint8_t* p) { return (int16_t)R16(p); }
static inline float    RF(const uint8_t* p) { const uint32_t v = R32(p); float f; memcpy(&f, &v, 4); return f; }
static uint32_t g32(uint32_t ea) { const uint8_t* p = G(ea, 4); return p ? R32(p) : 0u; }
static inline int fin(float f) { return f >= -1e30f && f <= 1e30f; }    /* false for a NaN */
static uint64_t mix(uint64_t h, const void* d, size_t n)
{
    const uint8_t* p = (const uint8_t*)d;
    while (n >= 8) { uint64_t v; memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; p += 8; n -= 8; }
    if (n) { uint64_t v = 0; memcpy(&v, p, n); h = (h ^ v ^ (uint64_t)n << 56) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
    return h;
}

/* ---- a material class ---------------------------------------------------------------------------------------------------- */
enum { REF_OK = 0, REF_DYNAMIC, REF_FORMAT, REF_MATERIAL, REF_MEMORY, REF_DISTANCE };
#define MAXEL 12u
struct elem { uint8_t attr, stream, off, type, ncomp, fmt, dst; };
struct cls {
    uint32_t co, in1, why;
    uint32_t matsz, ntex, nrow, nel, stride[3], stmask, xmask;     /* stmask, xmask: the entry flag bits the pass uses */
    struct { uint16_t at; uint8_t type, srgb, row; } mc[20]; uint32_t nmc;
    int32_t op5, op11; uint32_t op5row, op11row;                   /* where the operation's numbers are in the block, -1 = none */
    float lit[8][4]; uint32_t nlit, litrow;                        /* the numbers written in the vertex program itself */
    struct elem el[MAXEL];
    struct city_shader s;
    struct { uint8_t unit, tex; } tu[14]; uint32_t ntu;            /* the texture units it binds, and which of the material's textures */
    uint8_t* fpt; uint32_t fpsz, fpmask;                           /* (AHEAD) the fragment program: its header, its code; the units it reads */
    struct { uint16_t at; int16_t slot; uint8_t type, srgb; } fc[17]; uint32_t nfc; int b0;        /* its constants from the material */
};
static const uint8_t k_oplen[15] = { 24, 32, 12, 24, 4, 8, 12, 16, 4, 32, 4, 40, 4, 4, 4 };
static const uint8_t k_fmtsize[9] = { 0, 8, 4, 8, 8, 12, 16, 4, 4 };

static int con_add(struct city_shader* s, int slot, uint32_t kind, uint32_t row)
{
    if (slot < 0 || slot > 511) return 0;
    uint32_t i;
    for (i = 0; i < s->ncon; i++) if (s->slot[i] == slot) break;
    if (i == 64u) return 0;
    if (i == s->ncon) s->ncon++;
    s->slot[i] = (uint16_t)slot; s->con[i].kind = (uint8_t)kind; s->con[i].row = (uint8_t)row;
    return 1;
}
static int con_has(const struct city_shader* s, uint32_t slot) { for (uint32_t i = 0; i < s->ncon; i++) if (s->slot[i] == slot) return 1; return 0; }
static void fp_read(struct cls* c, const uint8_t* I, uint32_t v);           /* pc_city_ahead.inc */
/* the id is in a {pointer, count} list of n-byte records */
static int list_has(uint32_t list_ea, uint32_t rec, uint32_t id)
{
    const uint8_t* h = G(list_ea, 8); if (!h) return 0;
    const uint32_t n = R32(h + 4); const uint8_t* p = n && n <= 64u ? G(R32(h), n * rec) : NULL;
    for (uint32_t i = 0; p && i < n; i++) if (R32(p + i * rec) == id) return 1;
    return 0;
}
static uint32_t fmt_of(uint32_t type, uint32_t n)
{
    switch (type) {
    case 1: return n >= 3 ? CITY_F_SNORM16X4 : 0;
    case 2: return n == 2 ? CITY_F_FLOAT32X2 : n == 3 ? CITY_F_FLOAT32X3 : n == 4 ? CITY_F_FLOAT32X4 : 0;
    case 3: return n == 2 ? CITY_F_FLOAT16X2 : n >= 3 ? CITY_F_FLOAT16X4 : 0;
    case 4: return n == 4 ? CITY_F_UNORM8X4 : 0;
    case 6: return CITY_F_CMP;
    }
    return 0;
}
/* The vertex program (header: +0 u16 instructions, +16 where they start, +20 its own numbers' count, +24 their registers, then
 * on the next 16 bytes their values). Its own numbers become rows of the material; 1 = every constant an instruction
 * reads has a source now (a constant taken by a computed index has none) */
static int vp_covered(struct cls* c, uint32_t ea)
{
    const uint8_t* h = G(ea, 64);
    if (!h) return 0;
    const uint32_t n = R16(h), at = R32(h + 16), nl = R32(h + 20), va = (24u + 4u * nl + 15u) & ~15u;
    if (!n || n > 512u || nl > 8u || at != va + 16u * nl || !(h = G(ea, at + 16u * n))) return 0;
    c->nlit = nl; c->litrow = c->nrow;
    for (uint32_t i = 0; i < nl; i++) {
        for (int k = 0; k < 4; k++) c->lit[i][k] = RF(h + va + 16u * i + 4 * k);
        if (con_has(&c->s, R32(h + 24 + 4 * i)) || !con_add(&c->s, (int)(R32(h + 24 + 4 * i) & 0xFFFFu), CITY_C_MATERIAL, c->nrow++)) return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* p = h + at + 16u * i;
        const uint32_t d1 = R32(p + 4), d2 = R32(p + 8), d3 = R32(p + 12);
        const int any = (d2 >> 23 & 3u) == 3u || (d2 >> 6 & 3u) == 3u || (d3 >> 21 & 3u) == 3u;       /* a source's kind: 3 = a constant */
        if (any && ((d3 & 2u) || !con_has(&c->s, d1 >> 12 & 0x3FFu))) return 0;
        if (d3 & 1u) return i + 1u == n;
    }
    return 0;
}
/* everything a class says; why = the reason it stays with the old path */
static void cls_read(struct cls* c, uint32_t co_ea, uint32_t pass)
{
    memset(c, 0, sizeof *c);
    c->co = co_ea; c->why = REF_DYNAMIC; c->op5 = c->op11 = -1;
    const uint8_t* co = G(co_ea, 0x3C);
    const uint8_t* I = co ? G(c->in1 = R32(co + 0x38), 0x180) : NULL;
    const uint32_t v = co ? R32(co + 8) : 0;
    if (!I || !G(v, 144)) return;
    struct city_shader* s = &c->s;
    s->class_ea = co_ea; s->job_ea = c->in1; s->pass = pass; s->flags = I[0x178] != 0;
    if (R32(I + 4) != (pass == CITY_PASS_SHADOW ? 2u : 0u) || I[9]) return;
    c->matsz = R32(I + 0xBC); c->ntex = R32(I + 0xB4);
    if (c->ntex > 16u || c->matsz < 8u + 44u * c->ntex || c->matsz > 0x300u) return;
    c->stmask = pass == CITY_PASS_SHADOW ? 0u : I[0x10F] & 0xE0u; c->xmask = pass == CITY_PASS_SHADOW ? I[0x10F] & 4u : 0u;
    /* per object: only what the matrix gives */
    static const uint8_t kind[4] = { CITY_C_WORLD, CITY_C_MVP, CITY_C_INVTRANS, CITY_C_NORMAL }, rows[4] = { 4, 4, 3, 3 };
    for (int k = 0; k < 52; k++) {
        const int slot = S16(I + 0x110 + 2 * k);
        if (slot < 0) continue;
        if (k > 3) return;
        for (uint32_t r = 0; r < rows[k]; r++) if (!con_add(s, slot + (int)r, kind[k], r)) return;
    }
    /* its textures (job 204's f_textures) */
    c->ntu = R32(I + 0x54) < 14u ? R32(I + 0x54) : 14u;
    for (uint32_t i = 0; i < c->ntu; i++) {
        c->tu[i].unit = (uint8_t)(S16(I + 0x1C + 4 * i) & 15); c->tu[i].tex = (uint8_t)(R16(I + 0x1E + 4 * i) < 255u ? R16(I + 0x1E + 4 * i) : 255u);
    }
    /* the material's constants (the fragment program's own are taken over with the textures) */
    const uint32_t nc = R32(I + 0x9C);
    if (nc > 17u) return;
    for (uint32_t i = 0; i < nc; i++) {
        const uint32_t e = R32(I + 0x58 + 4 * i), type = e >> 10 & 31u, at = 8u + 44u * c->ntex + 4u * (e & 1023u);
        if (type > 5u) continue;
        static const uint8_t len[6] = { 1, 2, 3, 4, 4, 9 };
        if (at + 4u * len[type] > c->matsz) return;
        c->mc[c->nmc].at = (uint16_t)at; c->mc[c->nmc].type = (uint8_t)type; c->mc[c->nmc].srgb = (e & 0x8000u) != 0; c->mc[c->nmc++].row = (uint8_t)c->nrow;
        const uint32_t nr = type == 4u ? 2u : type == 5u ? 3u : 1u;
        for (uint32_t r = 0; r < nr; r++) if (!con_add(s, (int16_t)(e >> 16) + (int)r, CITY_C_MATERIAL, c->nrow++)) return;
    }
    /* the per-object operations: the sheet cell and the material's own 3 x 3 matrix; one that writes nothing is none */
    const uint32_t nop = R32(I + 0xC0), skip = R32(I + 0xB8);
    const int A4 = S16(I + 0xA4), A6 = S16(I + 0xA6), A8 = S16(I + 0xA8), AA = S16(I + 0xAA), AC = S16(I + 0xAC), AE = S16(I + 0xAE), B0 = S16(I + 0xB0);
    if (nop > 20u || skip > 0x100u) return;
    uint32_t at = 8u + 44u * c->ntex + 4u * skip;
    for (uint32_t i = 0; i < nop; i++) {
        const uint32_t op = R32(I + 0xC4 + 4 * i);
        if (op > 14u) continue;
        if (at + k_oplen[op] > c->matsz) return;
        switch (op) {
        case 0: case 1: case 2: case 3: case 7: case 10: if (A4 >= 0) return; break;
        case 4: case 14: if (A6 >= 0) return; break;
        case 6: if (AA >= 0) return; break;
        case 8: case 12: if (AC >= 0) return; break;
        case 9: if (A8 >= 0) return; break;
        case 5: if (A8 >= 0) { c->op5 = (int32_t)at; c->op5row = c->nrow; if (!con_add(s, A8, CITY_C_CELL, c->nrow++)) return; } break;
        case 11:
            if (AE < 0 && B0 < 0) break;
            c->op11 = (int32_t)at; c->op11row = c->nrow; c->nrow += 3;
            if (AE >= 0) for (uint32_t r = 0; r < 3; r++) if (!con_add(s, AE + (int)r, CITY_C_MATERIAL, c->op11row + r)) return;
            break;
        default: break;
        }
        at += k_oplen[op];
    }
    /* nothing else may reach the programs: every constant and texture they name has its source here */
    const uint8_t* q = G(v + 40, 8); uint32_t n = q ? R32(q + 4) : 65u; const uint8_t* p = n && n <= 64u ? G(R32(q), 12u * n) : NULL;
    if (!q || (n && !p)) return;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t id = R32(p + 12 * i); const int reg = S16(p + 12 * i + 6);
        if (reg < 0 || con_has(s, (uint32_t)reg)) continue;
        if (id == 1627u) { for (uint32_t r = 0; r < 4; r++) if (!con_add(s, reg + (int)r, CITY_C_VIEWPROJ, r)) return; }
        else if (id == 1646u) continue;     /* the view's point: its value is not proven, so a program that reads it is refused below */
        else return;
    }
    if (!vp_covered(c, g32(v + 32))) return;
    s->nconst_rows = c->nrow;
    q = G(v + 48, 8); n = q ? R32(q + 4) : 65u; p = n && n <= 64u ? G(R32(q), 12u * n) : NULL;
    if (!q || (n && !p)) return;
    for (uint32_t i = 0; i < n; i++) { const uint32_t id = R32(p + 12 * i); if (!(id == 1603u && c->op11 >= 0) && !list_has(v + 104, 8, id)) return; }
    q = G(v + 56, 8); n = q ? R32(q + 4) : 65u; p = n && n <= 64u ? G(R32(q), 12u * n) : NULL;
    if (!q || (n && !p)) return;
    for (uint32_t i = 0; i < n; i++) if (!list_has(v + 112, 8, R32(p + 12 * i))) return;
    /* the vertex attributes: which stream, where, how packed */
    c->why = REF_FORMAT;
    q = G(v + 0x58, 8); n = q ? R32(q + 4) : 9u; p = n && n <= 3u ? G(R32(q), 4u * n) : NULL;
    if (!p) return;
    const uint8_t* L = I + 0xD8;
    for (uint32_t st = 0; st < n; st++) {
        const uint8_t* t = G(R32(p + 4 * st), 8);
        if (!t || !t[0]) continue;
        const uint8_t* e = G(R32(p + 4 * st) + 8u, 8u * t[0]);
        if (!e) return;
        c->stride[st] = t[1];
        for (uint32_t k = 0; k < t[0]; k++, e += 8) {
            if (c->nel == MAXEL) return;
            struct elem* x = &c->el[c->nel++];
            x->attr = e[5]; x->stream = (uint8_t)st; x->off = e[0]; x->type = e[1]; x->ncomp = e[2];
            if (x->attr > 15u || !(x->fmt = (uint8_t)fmt_of(x->type, x->ncomp)) || (x->attr != 0 && x->off + e[4] > t[1])) return;
            uint32_t have = 0;                              /* as the class binds them */
            for (uint32_t w = 0; w < L[0] && w < 16u; w++) have |= L[1 + w] == x->attr && (L[17 + w] & 3u) == st && L[33 + w] == x->off;
            if (!have) return;
        }
    }
    if (!c->nel || c->el[0].attr != 0 || c->el[0].stream != 0 || c->el[0].off != 0) return;
    for (uint32_t w = 1; w < c->nel; w++) if (c->el[w].attr == 0 || c->el[w].stream == 0) return;     /* stream 0: the position alone */
    if (L[0] != c->nel) return;
    if (pc_city_keep() > 1) fp_read(c, I, v);
    c->why = REF_OK;
}

/* ---- PC geometry ----------------------------------------------------------------------------------------------------------- */
struct vfmt { struct elem el[2u * MAXEL]; uint32_t n, stride, srcstride[3], layout[CITY_PASS_COUNT]; };
struct geom {
    uint64_t key, voff, ioff, ticket[2];
    uint32_t refs, next, vbytes, ibytes, nvert, nidx, posfmt;       /* posfmt: CITY_F_* the positions went up as */
    float mn[3], mx[3];
    uint8_t up;                                                     /* 1 = written, waiting for the ticket; 2 = drawable */
    uint8_t old;                                                    /* the game's bytes are others now (bytes_look): found by nobody */
    uint32_t at[4], len[4];                                         /* the game's memory it was made of: three streams, the indices */
    uint32_t older, newer, frame, dels;                             /* (KEEPING) without a user, still whole: its place in that list; since when */
};
struct meshrec { uint64_t key; struct city_mesh m; uint32_t refs, next, id, geom; };

static float h2f(uint16_t h)
{
    const uint32_t s = (uint32_t)(h & 0x8000u) << 16, e = h >> 10 & 31u, m = h & 1023u;
    uint32_t v;
    if (e == 31u) v = s | 0x7F800000u | m << 13;
    else if (e) v = s | (e + 112u) << 23 | m << 13;
    else { const float f = (float)m * 5.9604644775390625e-8f; memcpy(&v, &f, 4); v |= s; }
    float f; memcpy(&f, &v, 4); return f;
}
/* one attribute of n vertices into its place in the PC vertex: the same values the old path decodes, host-endian */
static void conv(uint8_t* d, uint32_t ds, const uint8_t* s, uint32_t ss, uint32_t n, uint32_t type, uint32_t nc, uint32_t fmt)
{
    const __m128i sw16 = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, -1, -1, -1, -1, -1, -1, -1, -1);
    for (uint32_t i = 0; i < n; i++, d += ds, s += ss) switch (type) {
    case 1: case 3: {
        uint8_t t[8] = { 0 };
        memcpy(t, s, 2u * nc);
        const __m128i v = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i*)t), sw16);
        uint16_t h[4]; _mm_storel_epi64((__m128i*)h, v);
        if (nc < 4u) h[3] = type == 1 ? 32767u : 0x3C00u;       /* w = 1 */
        memcpy(d, h, fmt == CITY_F_FLOAT16X2 ? 4u : 8u);
        break; }
    case 2: for (uint32_t k = 0; k < nc; k++) { const uint32_t v = R32(s + 4 * k); memcpy(d + 4 * k, &v, 4); } break;
    case 4: memcpy(d, s, 4); break;
    case 6: { const uint32_t v = R32(s); memcpy(d, &v, 4); break; }
    }
}
/* positions: the box, and whether every one can go up as 16-bit (-32768 is outside what a PC format decodes to: floats) */
static int positions(const uint8_t* s, uint32_t n, uint32_t type, float mn[3], float mx[3], int* wide)
{
    for (int k = 0; k < 3; k++) { mn[k] = 1e30f; mx[k] = -1e30f; }
    *wide = 0;
    for (uint32_t i = 0; i < n; i++, s += type == 2u ? 12u : 6u) for (int k = 0; k < 3; k++) {
        float f;
        if (type == 2u) f = RF(s + 4 * k);
        else if (type == 3u) f = h2f(R16(s + 2 * k));
        else { const int16_t v = S16(s + 2 * k); *wide |= v == -32768; f = (float)v / 32767.0f; }
        if (!fin(f)) return 0;
        if (f < mn[k]) mn[k] = f;
        if (f > mx[k]) mx[k] = f;
    }
    for (int k = 0; k < 3; k++) {                       /* outward: a decode or a multiply-add may round either way */
        const float e = 1e-6f * (fabsf(mn[k]) > fabsf(mx[k]) ? fabsf(mn[k]) : fabsf(mx[k])) + 1e-7f;
        mn[k] -= e; mx[k] += e;
    }
    return 1;
}

/* ---- sources ------------------------------------------------------------------------------------------------------------------ */
struct cond { uint32_t up; uint8_t far_, band, both; float c[3]; };  /* one distance condition; both: the switch has both sides */
struct span { float near_, far_, c[3]; uint8_t have, bad, bucket; }; /* have: 0 none, 1 = one item in this pass, 2 = several */
enum { E_NEW = 0, E_WAIT, E_LIVE, E_OUT };
struct ent {
    struct span sp[CITY_PASS_COUNT];
    uint64_t hash;                                      /* what the guard compares */
    uint32_t inst[CITY_PASS_COUNT], mesh[CITY_PASS_COUNT], mat;     /* registry ids; mesh: index in W.mesh */
    struct city_instance pend[CITY_PASS_COUNT];
    uint8_t state, why, strikes;
    uint32_t sframe;                                    /* (KEEPING) the frame of the last strike */
    uint32_t src, mb; struct ent *mnext, *mprev;        /* (KEEPING) its source, its material block's record, the others with that one */
};
/* ---- KEEPING (pc_city.h): what a material block of the game is, by content ---- */
struct tmemo { uint32_t d[5], refs, next; uint64_t id, sparse; uint32_t batch, changes, cframe; };          /* one texture's descriptor: offset, format, size, pitch, remap. id 0: not by content */
struct mblk {
    uint32_t ea, co[CITY_PASS_COUNT], refs, next, ntm, tm[16], batch, ntex;     /* batch: the look at the textures it was read in */
    uint64_t raw, content, unit[CITY_PASS_COUNT][PC_CITY_MAT_TEX], sig[CITY_PASS_COUNT];
    uint8_t keep, old;
    uint32_t aserial;                                   /* (AHEAD) nothing to do for it until this number is another */
    struct ent* first;
};
struct src {
    uint32_t ea, next, nent, etab, wait_until, cursor, sweep;
    volatile int gone, touched;
    uint32_t serial;                                    /* (KEEPING) of this reading of its memory: what is remembered by address counts in it only */
    uint8_t phase;                                      /* 0 = to be read, 1 = its entries are being registered, 2 = in place */
    struct ent* e;
};
#define SH_N 8192u
#define MAX_SRC 65536u
#define GH_N 16384u
static city_lock s_sl;                                  /* the table */
static int s_work;                                      /* something was attached, touched or detached */
static struct {
    struct src* s; uint32_t n, free, h[SH_N];
    uint32_t* zombie; uint32_t nz, capz;                /* detached: what they held is given back by the worker */
} T;
struct bytes { uint32_t ea, end; };                     /* the game's memory that was written over (pc_city_src_bytes; under s_sl) */
static struct { struct bytes* r; uint32_t n, cap; int all, ready; } B;
/* the worker's own */
static struct {
    struct pc_city_memory mem; int have_mem;
    struct city_alloc va, ia;
    struct geom* g; uint32_t ng, capg, gfree, gh[GH_N];
    struct meshrec* m; uint32_t nm, capm, mfree, mh[GH_N];
    struct { uint32_t geom, frame, dels; } *dead; uint32_t nd, capd;
    struct cls* cls; uint32_t ncls;
    uint8_t* tmp; uint32_t captmp;
    struct cond* cond; uint32_t ncond, capcond;
    struct { uint32_t ea, size, lod, cond; int bad; } *st; uint32_t nst, capst;
    struct src* at;                                     /* the source being read */
    float band[7]; int have_band;
    uint32_t cur, gsweep, pending; uint64_t backoff;
    /* KEEPING */
    uint32_t oldest, newest, serial, batch;             /* geometry without a user; readings; looks at the textures */
    struct { uint64_t addr, key; uint32_t serial; } gm[4096];       /* a record's streams by address -> its geometry's key */
    struct tmemo* t; uint32_t nt, capt, tfree, th[8192], tsweep, tlook, tfull;   /* .., the frames all of them were looked at */
    struct mblk* b; uint32_t nb, capb, bfree, bh[8192], asweep;
} W;
/* material blocks the game wrote to (pc_city_src_material), textures to look at (pc_city_src_textures: 1 a few bytes, 2 all) */
static struct { uint32_t* ea; uint32_t n, cap; volatile int blocks, tex; } N;       /* (ea, n: under s_sl) */

static uint64_t now_us(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart / (uint64_t)f.QuadPart * 1000000ull + (uint64_t)t.QuadPart % (uint64_t)f.QuadPart * 1000000ull / (uint64_t)f.QuadPart;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
#endif
}
#define GROW(p, n, cap, first) ((n) < (cap) ? 1 : grow((void**)&(p), &(cap), sizeof *(p), first))
static int grow(void** p, uint32_t* cap, size_t each, uint32_t first)
{
    const uint32_t nc = *cap ? 2u * *cap : first;
    void* q = realloc(*p, nc * each);
    if (!q) return 0;
    *p = q; *cap = nc;
    return 1;
}
void pc_city_set_memory(const struct pc_city_memory* m)
{
    if (!m || W.have_mem) return;
    if (!city_alloc_init(&W.va, m->vertex_bytes) || !city_alloc_init(&W.ia, m->index_bytes)) return;
    W.mem = *m;
    g_city_stats.budget_bytes = m->vertex_bytes + m->index_bytes;
    __atomic_store_n(&W.have_mem, 1, __ATOMIC_RELEASE);
}

/* the class of a material in a pass, read once and checked again when its block is not the one seen */
static struct cls* cls_get(uint32_t co, uint32_t pass)
{
    for (uint32_t i = 0; i < W.ncls; i++) if (W.cls[i].co == co && W.cls[i].s.pass == pass) return &W.cls[i];
    if (!W.cls) W.cls = (struct cls*)malloc(1024 * sizeof *W.cls);
    if (!W.cls) return NULL;
    if (W.ncls == 1024u) W.ncls = 0;                    /* (never seen: the game has 248) */
    struct cls* c = &W.cls[W.ncls++];
    cls_read(c, co, pass); c->co = co; c->s.pass = pass;
    return c;
}
/* the class a material block has in a pass (the game's own look-up: block -> object -> shader's table), 0 = none */
static uint32_t class_of(uint32_t mat_ea, uint32_t slot)
{
    const uint8_t* b = G(mat_ea, 8);
    const uint8_t* m = b ? G(R32(b + 4), 0x20) : NULL;
    const uint8_t* S = m ? G(R32(m + 0x18), 0x60) : NULL;
    if (!S) return 0;
    const uint32_t set = R32(m + 0x1C);
    const uint8_t* t = set < 4096u ? G(R32(S + 76) + 21u * set + slot, 1) : NULL;
    return t && *t != 255u ? g32(R32(S + 92) + 4u * *t) : 0u;
}

static void geom_kept_out(uint32_t i)
{
    struct geom* g = &W.g[i];
    if (g->older) W.g[g->older].newer = g->newer; else W.oldest = g->newer;
    if (g->newer) W.g[g->newer].older = g->older; else W.newest = g->older;
    g->older = g->newer = 0; g_city_stats.geoms_kept--;
}
static void geom_unref(uint32_t i)
{
    struct geom* g = &W.g[i];
    if (--g->refs) return;
    if (pc_city_keep()) {                               /* it stays in the buffers, the newest of those without a user */
        g->older = W.newest; g->newer = 0;
        if (W.newest) W.g[W.newest].newer = i; else W.oldest = i;
        W.newest = i; g_city_stats.geoms_kept++;
        g->frame = city_frame_now(); g->dels = city_mesh_dels();
        return;
    }
    for (uint32_t* q = &W.gh[g->key & (GH_N - 1)]; *q; q = &W.g[*q].next) if (*q == i) { *q = g->next; break; }
    if (GROW(W.dead, W.nd, W.capd, 1024)) { W.dead[W.nd].geom = i; W.dead[W.nd].dels = city_mesh_dels(); W.dead[W.nd++].frame = city_frame_now(); }
}
/* kept geometry goes, the oldest first, until so many bytes are free or on their way: 0 = there was none */
static int geoms_let_go(uint64_t bytes)
{
    uint64_t n = 0;
    while (n < bytes && W.oldest) {
        const uint32_t i = W.oldest; struct geom* g = &W.g[i];
        geom_kept_out(i);
        for (uint32_t* q = &W.gh[g->key & (GH_N - 1)]; *q; q = &W.g[*q].next) if (*q == i) { *q = g->next; break; }
        if (!GROW(W.dead, W.nd, W.capd, 1024)) break;   /* (no memory: its place is lost) */
        W.dead[W.nd].geom = i; W.dead[W.nd].dels = g->dels; W.dead[W.nd++].frame = g->frame;
        n += g->vbytes; g_city_stats.geoms_dropped++;
    }
    return n != 0;
}
static int geom_ready(struct geom* g)
{
    if (g->up == 1 && W.mem.done(W.mem.user, g->ticket[0]) && W.mem.done(W.mem.user, g->ticket[1])) g->up = 2;
    return g->up == 2;
}
static void geoms_free(void)
{
    if (W.oldest && W.va.used > W.va.size / 8u * 7u) (void)geoms_let_go(W.va.size / 64u);
    uint32_t w = 0; const uint32_t f = city_frame_now();
    for (uint32_t k = 0; k < W.nd; k++) {
        struct geom* g = &W.g[W.dead[k].geom];
        /* a frame may still draw it, or its copy is not made yet: another one to the same place would be in the same command */
        if (f - W.dead[k].frame < CITY_RETIRE || !city_mesh_free(W.dead[k].dels) || !geom_ready(g)) { W.dead[w++] = W.dead[k]; continue; }
        city_alloc_free(&W.va, g->voff, g->vbytes); city_alloc_free(&W.ia, g->ioff, g->ibytes);
        g->next = W.gfree; W.gfree = W.dead[k].geom;
    }
    W.nd = w;
    g_city_stats.vertex_bytes = W.va.used; g_city_stats.index_bytes = W.ia.used;
}
/* the record's geometry on the PC side: found, or converted and handed to the memory. 0 = *why says why; *why 0 = later */
static int src_left(void);
static void geom_ref(uint32_t i) { if (!W.g[i].refs++) { geom_kept_out(i); g_city_stats.geoms_back++; } }
static void geom_no_room(uint32_t bytes, uint32_t* why)          /* kept ones go first: this entry again when their frames are over */
{
    if (!geoms_let_go(8ull * bytes + W.va.size / 64u) && !W.nd) return;
    *why = 0; W.backoff = now_us() + 20000u;
}
/* four lanes: whole meshes and their indices, 10 GB/s */
static uint64_t hash_far(uint64_t h, const uint8_t* p, uint32_t n)
{
    uint64_t a[4] = { h ^ n, h + 0x9E3779B97F4A7C15ull, h ^ 0xBF58476D1CE4E5B9ull, h + 0x94D049BB133111EBull };
    for (; n >= 32u; n -= 32u, p += 32) for (int k = 0; k < 4; k++) { uint64_t v; memcpy(&v, p + 8 * k, 8); a[k] = (a[k] ^ v) * 0x9E3779B97F4A7C15ull; a[k] ^= a[k] >> 29; }
    return mix(mix(h, a, sizeof a), p, n);
}
static uint32_t geom_get(const uint8_t* rec, const struct vfmt* F, uint32_t* why)
{
    const uint32_t nv = R32(rec + 0x48), ni = 3u * R16(rec + 4), pf = R32(rec + 0x4C), ix = R32(rec + 0x44);
    *why = REF_FORMAT;
    if (!nv || nv > 65536u || !ni || pf > 5u || pf == 4u) return 0;
    const uint32_t ptype = pf == 0u || pf == 2u ? 2u : pf == 1u ? 1u : pf == 3u ? 3u : 0u;     /* (5: plain integers, not seen) */
    if (!ptype) return 0;
    uint32_t used = 0;
    for (uint32_t k = 0; k < F->n; k++) used |= 1u << F->el[k].stream;
    uint64_t key = mix(0x1234567u, F, sizeof *F);
    const uint32_t hk[8] = { R32(rec + 0x38), used & 2u ? R32(rec + 0x3C) : 0u, used & 4u ? R32(rec + 0x40) : 0u, ix, nv, ni, pf, 0 };
    key = mix(key, hk, sizeof hk);
    const int keep = pc_city_keep();
    const uint64_t addr = key; const uint32_t gm = (uint32_t)(addr >> 20) & 4095u;
    if (keep) key = W.at && W.gm[gm].addr == addr && W.gm[gm].serial == W.at->serial ? W.gm[gm].key : 0u;     /* (by content: below, once per reading) */
    for (uint32_t i = key || !keep ? W.gh[key & (GH_N - 1)] : 0u; i; i = W.g[i].next) if (W.g[i].key == key) { geom_ref(i); return i; }

    struct geom g; memset(&g, 0, sizeof g);
    const uint8_t* src[3] = { NULL, NULL, NULL };
    for (uint32_t s = 0; s < 3; s++) if (used >> s & 1u) {
        const uint32_t o = R32(rec + 0x38 + 4 * s), sz = s ? F->srcstride[s] : ptype == 2u ? 12u : 6u;
        if (!sz || !(src[s] = G(g.at[s] = cellGcmResolveLocated(!(o >> 31), o & 0x7FFFFFFFu), g.len[s] = nv * sz))) return 0;
    }
    const uint8_t* is = G(g.at[3] = cellGcmResolveLocated(!(ix >> 31), ix & 0x7FFFFFFFu), g.len[3] = 2u * ni);
    if (!is || !src[0]) return 0;
    if (keep && !key) {                                         /* what it is: its format and every byte of it */
        const uint32_t ck[4] = { nv, ni, pf, used };
        key = mix(mix(0x7654321u, F, sizeof *F), ck, sizeof ck);
        for (uint32_t s = 0; s < 3; s++) if (src[s]) key = hash_far(key, src[s], g.len[s]);
        key = hash_far(key, is, g.len[3]) | 1u;
        if (src_left()) { *why = 0; return 0; }
        if (W.at) { W.gm[gm].addr = addr; W.gm[gm].key = key; W.gm[gm].serial = W.at->serial; }
        for (uint32_t i = W.gh[key & (GH_N - 1)]; i; i = W.g[i].next) if (W.g[i].key == key) { geom_ref(i); return i; }
    }
    int wide;
    if (!positions(src[0], nv, ptype, g.mn, g.mx, &wide)) return 0;
    const uint32_t pfmt = ptype == 2u || wide ? CITY_F_FLOAT32X3 : ptype == 3u ? CITY_F_FLOAT16X4 : CITY_F_SNORM16X4;
    if (pfmt != F->el[0].fmt) { *why = 0x100u | pfmt; return 0; }       /* ask again with this position format */
    g.key = key; g.refs = 1; g.nvert = nv; g.nidx = ni; g.posfmt = pfmt;
    g.vbytes = nv * F->stride; g.ibytes = (2u * ni + 3u) & ~3u;
    if (W.captmp < g.vbytes + g.ibytes) { free(W.tmp); W.captmp = 0; W.tmp = (uint8_t*)malloc(g.vbytes + g.ibytes + 65536u); if (!W.tmp) { *why = REF_MEMORY; return 0; } W.captmp = g.vbytes + g.ibytes + 65536u; }
    memset(W.tmp, 0, g.vbytes);
    for (uint32_t k = 0; k < F->n; k++) {
        const struct elem* e = &F->el[k];
        if (k == 0 && wide) { for (uint32_t i = 0; i < nv; i++) for (int c = 0; c < 3; c++) { const float f = (float)S16(src[0] + 6 * i + 2 * c) / 32767.0f; memcpy(W.tmp + i * F->stride + 4 * c, &f, 4); } continue; }
        conv(W.tmp + e->dst, F->stride, src[e->stream] + e->off, k ? F->srcstride[e->stream] : ptype == 2u ? 12u : 6u, nv, k ? e->type : ptype, k ? e->ncomp : 3u, e->fmt);
    }
    uint16_t* id = (uint16_t*)(W.tmp + g.vbytes);
    uint32_t top = 0;
    for (uint32_t i = 0; i < ni; i++) { id[i] = R16(is + 2 * i); if (id[i] > top) top = id[i]; }
    if (ni & 1u) id[ni] = 0;
    if (top >= nv) return 0;                                    /* an index past the vertices: not a plain mesh */
    if (src_left()) { *why = 0; return 0; }                     /* (others would find it by its key) */
    if (!W.gfree && !GROW(W.g, W.ng + 1u, W.capg, 4096)) { *why = REF_MEMORY; return 0; }
    *why = REF_MEMORY;
    g.voff = city_alloc_take(&W.va, g.vbytes, F->stride);
    if (g.voff == ~0ull) { if (keep) geom_no_room(g.vbytes, why); return 0; }
    g.ioff = city_alloc_take(&W.ia, g.ibytes, 4);
    if (g.ioff == ~0ull) { city_alloc_free(&W.va, g.voff, g.vbytes); if (keep) geom_no_room(g.vbytes, why); return 0; }
    const int half = W.mem.write(W.mem.user, 0, g.voff, W.tmp, g.vbytes, &g.ticket[0]);
    const int up = half && W.mem.write(W.mem.user, 1, g.ioff, id, g.ibytes, &g.ticket[1]);
    if (!up) {
        city_alloc_free(&W.ia, g.ioff, g.ibytes);
        if (!half) city_alloc_free(&W.va, g.voff, g.vbytes);
        *why = 0; W.backoff = now_us() + 2000u;                 /* the upload is busy: this entry again in a moment */
        /* its vertices are on their way already: their place goes back with the dead (no memory for that: it is lost) */
        if (!half || !GROW(W.dead, W.nd, W.capd, 1024)) return 0;
        g.refs = 0; g.ibytes = 0; g.ticket[1] = g.ticket[0];
    }
    g.up = 1;
    uint32_t i = W.gfree;
    if (i) W.gfree = W.g[i].next; else { if (!W.ng) W.ng = 1; i = W.ng++; }
    if (!up) {
        W.g[i] = g; W.dead[W.nd].geom = i; W.dead[W.nd].dels = city_mesh_dels(); W.dead[W.nd++].frame = city_frame_now();
        return 0;
    }
    g_city_stats.geoms_new++;
    g.next = W.gh[key & (GH_N - 1)]; W.g[i] = g; W.gh[key & (GH_N - 1)] = i;
    g_city_stats.vertex_bytes = W.va.used; g_city_stats.index_bytes = W.ia.used;
    return i;
}
/* a mesh record; equal ones are one (takes over the caller's reference on the geometry) */
static uint32_t mesh_get(const struct city_mesh* m, uint32_t geom)
{
    const uint64_t key = mix(geom, m, sizeof *m);
    for (uint32_t i = W.mh[key & (GH_N - 1)]; i; i = W.m[i].next)
        if (W.m[i].key == key && !memcmp(&W.m[i].m, m, sizeof *m)) { W.m[i].refs++; geom_unref(geom); return i; }
    if (!W.mfree && !GROW(W.m, W.nm + 1u, W.capm, 8192)) return 0;
    const uint32_t id = city_mesh_add(m);
    if (id == PC_CITY_NONE) return 0;
    uint32_t i = W.mfree;
    if (i) W.mfree = W.m[i].next; else { if (!W.nm) W.nm = 1; i = W.nm++; }
    W.m[i] = (struct meshrec){ key, *m, 1, W.mh[key & (GH_N - 1)], id, geom };
    W.mh[key & (GH_N - 1)] = i;
    return i;
}
/* No memory to hand in a removal: nobody will know when the mesh's last frame is over. It keeps its place for good, and its
 * shape is not found any more by its address, where something else will stand (by its content it still is the right one) */
static void mesh_lost(uint32_t i)
{
    const uint32_t k = W.m[i].geom; const struct geom* g = &W.g[k];
    if (!pc_city_keep()) for (uint32_t* q = &W.gh[g->key & (GH_N - 1)]; *q; q = &W.g[*q].next) if (*q == k) { *q = g->next; break; }
}
static void mesh_unref(uint32_t i)
{
    struct meshrec* r = &W.m[i];
    if (!i || --r->refs) return;
    for (uint32_t* q = &W.mh[r->key & (GH_N - 1)]; *q; q = &W.m[*q].next) if (*q == i) { *q = r->next; break; }
    if (!city_mesh_del(r->id)) { mesh_lost(i); return; }
    geom_unref(r->geom);
    r->next = W.mfree; W.mfree = i;
}
/* the source being read has left: its memory may be another's already, nothing read of it counts any more */
static int src_left(void) { return W.at && __atomic_load_n(&W.at->gone, __ATOMIC_SEQ_CST); }

/* ---- a material block by content ------------------------------------------------------------------------------------------------ */
static void tmemo_unref(uint32_t i)
{
    struct tmemo* t = &W.t[i];
    if (--t->refs) return;
    for (uint32_t* q = &W.th[mix(5, t->d, sizeof t->d) >> 51]; *q; q = &W.t[*q].next) if (*q == i) { *q = t->next; break; }
    memset(t, 0, sizeof *t); t->next = W.tfree; W.tfree = i;
}
/* What a texture shows, by content; 0 = it is known by its address only: it cannot be read, or its picture changes all the
 * time (a screen). Looked at once per look (W.batch): a few of its bytes, all of them when those changed or on demand. */
enum { TEX_LIVELY = 8 };                /* so many changes, each within 10 s of the last one */
static int tmemo_look(struct tmemo* t, int full)                /* 1 = another picture than before */
{
    if (t->batch == W.batch || t->changes >= TEX_LIVELY) return 0;
    uint32_t w[11] = { t->d[0], t->d[1] }; w[6] = t->d[2]; w[8] = t->d[3]; w[4] = t->d[4];
    const uint64_t was = t->id; uint64_t sp = 0, id = 0;
    const int first = !t->batch;
    t->batch = W.batch;
    if (rsx_draw_engine_tex_identity(w, NULL, &sp)) {
        if (was && sp == t->sparse && !full) return 0;
        if (!rsx_draw_engine_tex_identity(w, &id, &sp)) id = 0;
    }
    t->sparse = sp;
    if (id == was) return 0;
    const uint32_t f = city_frame_now();
    if (f - t->cframe > 1800u) t->changes = 0;
    t->cframe = f;
    if (!first && ++t->changes >= TEX_LIVELY) id = 0;
    t->id = id;
    return 1;
}
static uint32_t tmemo_get(const uint32_t w[11])                 /* one more user of it; 0 = no memory */
{
    const uint32_t d[5] = { w[0], w[1], w[6], w[8], w[4] & 0x1FFFFu };
    const uint32_t h = (uint32_t)(mix(5, d, sizeof d) >> 51);
    uint32_t i;
    for (i = W.th[h]; i; i = W.t[i].next) if (!memcmp(W.t[i].d, d, sizeof d)) break;
    if (!i) {
        if (!W.tfree && !GROW(W.t, W.nt + 1u, W.capt, 4096)) return 0;
        if ((i = W.tfree) != 0) W.tfree = W.t[i].next; else { if (!W.nt) W.nt = 1; i = W.nt++; }
        memset(&W.t[i], 0, sizeof W.t[i]); memcpy(W.t[i].d, d, sizeof d);
        W.t[i].next = W.th[h]; W.th[h] = i;
        if (!W.batch) W.batch = 1;
        (void)tmemo_look(&W.t[i], 0);
    }
    W.t[i].refs++;
    return i;
}
static void mblk_out(uint32_t i)                        /* found by nobody any more */
{
    struct mblk* b = &W.b[i];
    if (b->old) return;
    for (uint32_t* q = &W.bh[(b->ea >> 4) * 0x9E3779B1u >> 19]; *q; q = &W.b[*q].next) if (*q == i) { *q = b->next; b->next = 0; break; }
    b->old = 1;
}
static void mblk_unref(uint32_t i)
{
    struct mblk* b = &W.b[i];
    if (--b->refs) return;
    mblk_out(i);
    for (uint32_t k = 0; k < b->ntm; k++) tmemo_unref(b->tm[k]);
    b->ntm = 0; b->next = W.bfree; W.bfree = i;
}
static void mblk_leave(struct ent* e)
{
    if (!e->mb) return;
    if (e->mprev) e->mprev->mnext = e->mnext; else if (W.b[e->mb].first == e) W.b[e->mb].first = e->mnext;
    if (e->mnext) e->mnext->mprev = e->mprev;
    e->mnext = e->mprev = NULL;
    mblk_unref(e->mb); e->mb = 0;
}
/* A texture that was just streamed in is faded in by the game (0x16616C, a region's update): its lowest mip level goes from 1.0 to
 * 0 in half a second, and every block that names it is written again in each of those frames. That number (bits 19-30 of the
 * descriptor's word 3, 1/256 levels) is no part of what the block is, and the city draws with its end state from the start. */
static void fade_off(uint8_t* m, uint32_t n, uint32_t ntex)
{
    for (uint32_t i = 0; i < ntex && 8u + 44u * (i + 1u) <= n; i++) {
        uint8_t* const q = m + 8 + 44 * i + 12;
        const uint32_t w = R32(q);
        if ((w >> 19 & 0xFFFu) > 256u) continue;
        q[0] = (uint8_t)(w >> 24 & 0x80u); q[1] = (uint8_t)(w >> 16 & 0x07u);
    }
}
/* The block's words as the programs see them, the same wherever it lies: without its two pointers, each texture the classes
 * bind with its content in place of its address, the others not at all. The object behind it by its own two numbers. */
static int mblk_read(struct mblk* b, struct cls* const c[CITY_PASS_COUNT], const uint8_t* m)
{
    const uint8_t* o = G(R32(m + 4), 0x20);
    if (!o) return 0;
    uint32_t of[16]; memset(of, 0, sizeof of);         /* texture of the block -> W.t */
    b->keep = 1; b->ntm = 0; memset(b->unit, 0, sizeof b->unit);
    const uint32_t obj[2] = { R32(o + 0x14), R32(o + 0x1C) };
    uint64_t h = mix(78, obj, sizeof obj);
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        if (!c[p]) continue;
        uint8_t t[0x300]; memcpy(t, m, c[p]->matsz); memset(t, 0, 8); fade_off(t, c[p]->matsz, c[p]->ntex);
        uint32_t used = 0;
        for (uint32_t k = 0; k < c[p]->ntu; k++) if (c[p]->tu[k].tex < c[p]->ntex) used |= 1u << c[p]->tu[k].tex;
        uint64_t id[16] = { 0 };
        uint32_t how[16][7]; memset(how, 0, sizeof how);
        for (uint32_t i = 0; i < c[p]->ntex; i++) {
            uint8_t* const d = t + 8 + 44 * i;
            if (!(used >> i & 1u)) { memset(d, 0, 44); continue; }
            uint32_t w[11]; for (int k = 0; k < 11; k++) w[k] = R32(d + 4 * k);
            if (!of[i]) { if (!(of[i] = tmemo_get(w))) { b->keep = 0; continue; } b->tm[b->ntm++] = of[i]; }
            id[i] = W.t[of[i]].id;
            how[i][0] = w[1] & 0xFFFCu; how[i][1] = w[2]; how[i][2] = w[3] & 0x80000007u; how[i][3] = w[4] & 0x1FFFFu; how[i][4] = w[5] & 0xF0000000u;    /* all a pipeline reads of a texture */
            if (!id[i]) { b->keep = 0; continue; }      /* (its address stays in the words) */
            memset(d, 0, 4); d[7] &= 0xFCu;
        }
        h = mix(h, t, c[p]->matsz); h = mix(h, id, sizeof id);
        for (uint32_t k = 0; k < c[p]->ntu; k++) if (c[p]->tu[k].tex < c[p]->ntex) b->unit[p][c[p]->tu[k].unit] = id[c[p]->tu[k].tex];
        uint32_t ways[16][7]; memset(ways, 0, sizeof ways);
        for (uint32_t k = 0; k < c[p]->ntu; k++) if (c[p]->tu[k].tex < c[p]->ntex) memcpy(ways[c[p]->tu[k].unit], how[c[p]->tu[k].tex], sizeof ways[0]);
        b->sig[p] = mix(5, ways, sizeof ways) | 1u;
    }
    b->content = h;
    return 1;
}
static uint64_t mblk_raw(const uint8_t* m, uint32_t n, uint32_t ntex)
{
    uint8_t t[0x300]; memcpy(t, m, n); fade_off(t, n, ntex);
    return mix(6, t, n);
}
/* the record of the block at this address as it is now, with e as one more user of it; 0 = why, or later (*why 0) */
static uint32_t mblk_get(uint32_t ea, struct cls* const c[CITY_PASS_COUNT], struct ent* e, uint32_t* why)
{
    const uint32_t co[2] = { c[0] ? c[0]->co : 0u, c[1] ? c[1]->co : 0u }, n = c[0] && (!c[1] || c[0]->matsz > c[1]->matsz) ? c[0]->matsz : c[1]->matsz;
    const uint8_t* m = G(ea, n);
    *why = REF_MATERIAL;
    if (!m) return 0;
    const uint32_t ntex = c[0] && (!c[1] || c[0]->ntex > c[1]->ntex) ? c[0]->ntex : c[1]->ntex;
    const uint64_t raw = mblk_raw(m, n, ntex); const uint32_t h = (ea >> 4) * 0x9E3779B1u >> 19;
    uint32_t i;
    for (i = W.bh[h]; i; i = W.b[i].next) if (W.b[i].ea == ea && W.b[i].co[0] == co[0] && W.b[i].co[1] == co[1] && W.b[i].raw == raw) break;
    if (!i) {
        *why = REF_MEMORY;
        if (!W.bfree && !GROW(W.b, W.nb + 1u, W.capb, 4096)) return 0;
        struct mblk b; memset(&b, 0, sizeof b);
        b.ea = ea; memcpy(b.co, co, sizeof co); b.raw = raw; b.ntex = ntex; b.batch = W.batch;
        *why = REF_MATERIAL;
        const int ok = mblk_read(&b, c, m);
        if (!ok || src_left() || mblk_raw(m, n, ntex) != raw) {       /* (written while it was read: again in a moment) */
            for (uint32_t k = 0; k < b.ntm; k++) tmemo_unref(b.tm[k]);
            if (ok) *why = 0;
            return 0;
        }
        if ((i = W.bfree) != 0) W.bfree = W.b[i].next; else { if (!W.nb) W.nb = 1; i = W.nb++; }
        b.next = W.bh[h]; W.b[i] = b; W.bh[h] = i;
    }
    struct mblk* b = &W.b[i];
    b->refs++; e->mb = i;
    return i;
}
/* e is in its place now (a source's table): on its block's list */
static void mblk_enter(struct ent* e)
{
    struct mblk* b = &W.b[e->mb];
    if (!e->mb || e->mprev || b->first == e) return;
    e->mnext = b->first;
    if (b->first) b->first->mprev = e;
    b->first = e;
}
static void ent_drop(struct ent* e)                     /* what an entry holds (its instances first) */
{
    int all = 1;
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        const int ok = !e->inst[p] || city_inst_del(e->inst[p] - 1u);
        if (e->mesh[p]) { if (ok) mesh_unref(e->mesh[p]); else mesh_lost(e->mesh[p]); }
        e->inst[p] = e->mesh[p] = 0; all &= ok;
    }
    if (e->mat && all) city_mat_unref(e->mat);
    e->mat = 0;
    mblk_leave(e);
}

/* ---- reading an instance: its streams into one distance range per entry and pass --------------------------------------------- */
static int bands(void)
{
    if (W.have_band) return 1;
    const uint8_t* t = G(g32(0x009AA4E0u), 32);         /* {0, 400, 750, 1500, 3500, 6000, 15000, max} */
    if (!t) return 0;
    for (int b = 0; b < 7; b++) { W.band[b] = RF(t + 4 + 4 * b); if (!(W.band[b] > 0.0f)) return 0; }
    W.have_band = 1;
    return 1;
}
/* The game draws every object 1.00005 times its size round its own origin (0x9DA390, handed to job 204 as the pass's scale at
 * IN+0x340): the city's matrices have it too, or its depths would not be the old path's. Read once, before the first matrix. */
static float pass_scale(void)
{
    static float s;
    if (!(s > 0.0f)) {
        const uint8_t* p = G(0x009DA390u, 4);
        const float f = p ? RF(p) : 1.0f;
        s = f > 0.9f && f < 1.1f ? f : 1.0f;
        uint32_t v; memcpy(&v, &s, 4);
        g_wws_draw_learn_scale = v;
    }
    return s;
}
static float dist3(const float* a, const float* b) { const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2]; return sqrtf(x * x + y * y + z * z); }
/* The chain of conditions above an item as one range round one centre. The centre is that of the outermost switch with
 * both sides (all levels below it share it), else the innermost condition's; when that leaves a condition over, any other
 * centre of the chain whose range implies the rest (a far-away group round its own centre, its objects' switches inside).
 * A condition round another centre is either implied by the rest, near enough to be the same (the game rounds inner centres
 * to 4 units), or the item is refused. */
static int reduce_round(uint32_t ci, const struct cond* a, struct span* s)   /* 1: done, 0: a condition is left over */
{
    float n = 0.0f, f = 3.4e38f;
    int never = 0;
    for (int step = 0; step < 2; step++) for (uint32_t i = ci; i; i = W.cond[i].up) {
        const struct cond* k = &W.cond[i];
        const float r = W.band[k->band], d = dist3(k->c, a->c);
        const int same = d <= (r * 0.02f > 8.0f ? r * 0.02f : 8.0f);
        if (r > 1e30f) { if (k->far_) never = 1; continue; }   /* (the last band has no end) */
        if (step == 0) { if (same) { if (k->far_) { if (r > n) n = r; } else if (r < f) f = r; } continue; }
        if (same) continue;
        if (k->far_ ? r >= f + d : n >= r + d) never = 1;      /* the two exclude each other */
        else if (!(k->far_ ? n >= r + d : r >= f + d)) return 0;
    }
    s->near_ = n; s->far_ = f;
    memcpy(s->c, a->c, sizeof s->c);
    if (never || !(n < f)) s->have = 0x80u;             /* never shown */
    return 1;
}
static void reduce(uint32_t ci, struct span* s)
{
    s->near_ = 0.0f; s->far_ = 3.4e38f;
    if (!ci) return;                                    /* none: always; the centre is the box's */
    const struct cond* a = &W.cond[ci];
    for (uint32_t i = ci; i; i = W.cond[i].up) if (W.cond[i].both) a = &W.cond[i];
    s->have |= 4u;                                      /* a centre of its own */
    if (reduce_round(ci, a, s)) return;
    for (uint32_t i = ci; i; i = W.cond[i].up) if (reduce_round(ci, &W.cond[i], s)) return;
    memcpy(s->c, a->c, sizeof s->c);
    s->bad = REF_DISTANCE;
}
static uint32_t cond_new(uint32_t up, int far_, uint32_t band, int both, const float c[3], const float X[4][3])
{
    if (!W.ncond) W.ncond = 1;
    if (!GROW(W.cond, W.ncond, W.capcond, 4096)) return PC_CITY_NONE;
    struct cond* k = &W.cond[W.ncond];
    k->up = up; k->far_ = (uint8_t)far_; k->band = (uint8_t)band; k->both = (uint8_t)both;
    for (int i = 0; i < 3; i++) { k->c[i] = X[0][i] * c[0] + X[1][i] * c[1] + X[2][i] * c[2] + X[3][i]; if (!fin(k->c[i])) return PC_CITY_NONE; }
    return W.ncond++;
}
static int push(uint32_t ea, uint32_t size, uint32_t lod, uint32_t cond, int bad)
{
    if (!ea || !size) return 1;
    if (!GROW(W.st, W.nst, W.capst, 256)) return 0;
    W.st[W.nst].ea = ea; W.st[W.nst].size = size; W.st[W.nst].lod = lod; W.st[W.nst].cond = cond; W.st[W.nst++].bad = bad;
    return 1;
}
/* job 210's byte code. bad: below something this reader does not follow; its items stay with the old path. 0 = give up */
static int walk(struct src* s, uint32_t pass, uint32_t ea, uint32_t size, const float X[4][3])
{
    static const uint8_t len[21] = { 0, 12, 16, 12, 16, 24, 24, 8, 8, 4, 24, 72, 20, 28, 28, 12, 8, 16, 8, 24, 8 };
    uint32_t guard = 0;
    W.nst = 0; W.ncond = 1;
    if (!push(ea, size, 7, 0, 0)) return 0;
    while (W.nst) {
        const uint32_t base = W.st[W.nst - 1].ea, n = W.st[W.nst - 1].size, lod = W.st[W.nst - 1].lod, cond0 = W.st[W.nst - 1].cond;
        const int bad = W.st[--W.nst].bad;
        const uint8_t* r = G(base, n);
        if (!r || ++guard > 200000u) return 0;
        struct { uint32_t end, cond; } skip[16]; uint32_t ns = 0, cond = cond0;
        for (uint32_t at = 0; at + 4u <= n; ) {
            while (ns && at >= skip[ns - 1].end) cond = skip[--ns].cond;
            const uint8_t* q = r + at; const uint32_t op = q[0], b = q[1];
            if (op > 20u) return 0;
            if (op == 0) { const uint32_t h = R16(q + 2); if (!h) return 0; at += h; continue; }
            if (at + len[op] > n) return 0;
            float c[3] = { 0 }; int have = 0;
            if (op == 3 || op == 4 || op == 5) { for (int i = 0; i < 3; i++) c[i] = 4.0f * (float)S16(q + 2 + 2 * i); have = 1; }
            else if (op == 12 || op == 13) { for (int i = 0; i < 3; i++) c[i] = RF(q + 8 + 4 * i); have = 1; }
            else if (op == 17) { for (int i = 0; i < 3; i++) c[i] = RF(q + 4 + 4 * i); have = 1; }
            if (have && b > 6u) return 0;
            const int on = have && lod > b;             /* else the condition always holds */
            const uint32_t in = lod > b ? b : lod;
            switch (op) {
            case 2: if (!push(R32(q + 12), R16(q + 2), lod, cond, bad)) return 0; break;
            case 3: case 17: if (on) {
                if (ns == 16u) return 0;
                skip[ns].end = at + len[op] + R16(q + (op == 3 ? 8 : 2)); skip[ns++].cond = cond;
                if ((cond = cond_new(cond, 0, b, 0, c, X)) == PC_CITY_NONE) return 0; } break;
            case 4: case 12: {
                const uint32_t k = on ? cond_new(cond, 0, b, 0, c, X) : cond;
                if (k == PC_CITY_NONE || !push(R32(q + (op == 4 ? 12 : 4)), R16(q + (op == 4 ? 8 : 2)), in, k, bad)) return 0;
                break; }
            case 5: case 13: {
                const uint32_t ne = R32(q + (op == 5 ? 12 : 4)), nz = R16(q + (op == 5 ? 8 : 2)), fe = R32(q + (op == 5 ? 16 : 20)), fz = R16(q + (op == 5 ? 20 : 24));
                const int both = ne && nz && fe && fz;
                const uint32_t k = on ? cond_new(cond, 0, b, both, c, X) : cond;
                if (k == PC_CITY_NONE || !push(ne, nz, in, k, bad)) return 0;
                if (on) { const uint32_t f = cond_new(cond, 1, b, both, c, X); if (f == PC_CITY_NONE || !push(fe, fz, lod, f, bad)) return 0; }
                break; }
            case 6: case 14:                            /* a switch behind a run-time bit */
                if (!push(R32(q + (op == 6 ? 12 : 4)), R16(q + (op == 6 ? 8 : 2)), lod, cond, 1) || !push(R32(q + (op == 6 ? 16 : 20)), R16(q + (op == 6 ? 20 : 24)), lod, cond, 1)) return 0;
                break;
            case 7: {
                const uint32_t di = R16(q + 2);
                if (di >= s->nent) return 0;
                struct span* sp = &s->e[di].sp[pass];
                if (sp->have & 3u) { sp->have |= 2u; sp->bad = REF_DYNAMIC; break; }
                struct span t; memset(&t, 0, sizeof t);
                t.have = 1; t.bucket = (uint8_t)b; t.bad = bad ? REF_DYNAMIC : 0;
                reduce(cond, &t);
                if (t.have == 0x80u) break;
                *sp = t;
                break; }
            case 10: if (!push(R32(q + 4), R16(q + 2), lod, cond, bad)) return 0; break;       /* (hides back faces only) */
            case 15: if (!push(R32(q + 8), 512, 7, cond, 1)) return 0; break;
            case 16: if (!push(R32(q + 4), R16(q + 2), 7, cond, bad)) return 0; break;
            case 18: if (!push(R32(q + 4), (uint32_t)b * q[3] + 8u, 7, cond, 1)) return 0; break;
            case 19: if (!push(R32(q + 12), R16(q + 20), lod, cond, 1) || !push(R32(q + 16), R16(q + 22), lod, cond, 1)) return 0; break;
            default: break;                             /* 1: a box in front of what follows; 11: another object's, not this one's */
            }
            at += len[op];
        }
        if (__atomic_load_n(&s->gone, __ATOMIC_ACQUIRE)) return 0;
    }
    return 1;
}
/* 1 = read (perhaps nothing in it for the city), 0 = not yet, try again later */
/* what became of the instances handed in, for the log: without it an empty city says nothing about why */
enum { N_READ, N_GONE, N_MOVES, N_GROUP, N_LATE, N_BANDS, N_ENTRIES, N_PLACE, N_COUNT };
static uint32_t s_no[N_COUNT], s_attach, s_detach;
static int no(int k) { city_count(&s_no[k], 1); return 1; }
void city_src_say(void)
{
    uint32_t v[N_COUNT];
    for (int k = 0; k < N_COUNT; k++) v[k] = __atomic_load_n(&s_no[k], __ATOMIC_RELAXED);
    fprintf(stderr, "[city] nothing of the city is registered. The game handed in %u instances (%u here now) | read %u; not readable %u, not static %u, drawn by its group's first %u, model not there yet %u, "
            "no distance table %u, no entries %u, no matrix %u | entries %u, left to the old path: class %u, distance %u, format %u, material %u, memory %u | video memory %s\n",
            __atomic_load_n(&s_attach, __ATOMIC_RELAXED), g_city_stats.sources, v[N_READ], v[N_GONE], v[N_MOVES], v[N_GROUP], v[N_LATE], v[N_BANDS], v[N_ENTRIES], v[N_PLACE], g_city_stats.entries,
            g_city_stats.refused_dynamic, g_city_stats.refused_distance, g_city_stats.refused_format, g_city_stats.refused_material, g_city_stats.refused_memory,
            __atomic_load_n(&W.have_mem, __ATOMIC_ACQUIRE) ? "ready" : "not there");
}
static int src_read(struct src* s)
{
    s->nent = 0;
    const uint8_t* I = G(s->ea, 0xA0);
    if (!I) return no(N_GONE);
    const uint32_t lead = R32(I + 0x60);
    if (I[0x58] != 1u) return no(N_MOVES);
    if (lead && lead != s->ea) return no(N_GROUP);     /* moves, or another member of its group draws for it */
    const uint8_t* M = G(R32(I + 0x30), 0x58);
    const uint8_t* ent = G(R32(I + 0x50), 0x100);
    if (!M || !ent) { no(N_LATE); return 0; }
    if (!bands()) { no(N_BANDS); return 0; }
    const uint32_t nd = R32(M + 4), et = R32(I + 0x54);
    if (!nd || nd > 65535u || !G(et, 16u * nd)) return no(N_ENTRIES);
    const uint8_t* jm = G(R32(ent + 0xF8) + (uint32_t)(((int32_t)S16(I + 0x5C) + 1) * 64), 64);
    if (!jm) { no(N_PLACE); return 0; }
    float X[4][3];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 3; c++) { X[r][c] = RF(jm + 16 * r + 4 * c); if (!fin(X[r][c])) return no(N_PLACE); }
    struct ent* e = (struct ent*)calloc(nd, sizeof *e);
    if (!e) return 1;
    s->serial = ++W.serial;
    s->e = e; s->etab = et; CITY_AT(3); __atomic_store_n(&s->nent, nd, __ATOMIC_RELEASE);
    for (uint32_t pass = 0; pass < CITY_PASS_COUNT; pass++) {
        const uint32_t slot = pass == CITY_PASS_SHADOW ? 2u : 0u, own = R32(I + 0x64 + 4 * slot);
        uint32_t ea = R32(M + 0x28 + 8 * slot), n = R32(M + 0x2C + 8 * slot);
        if (own) { const uint8_t* o = G(own, 0x28); if (!o) { ea = 0; } else { ea = R32(o + 0x24); n = R32(o + 0x20); } }
        if (!ea || !n) continue;
        if (n > 0x100000u || !walk(s, pass, ea, n, X)) {        /* not a stream this reader knows: nothing of the pass */
            for (uint32_t i = 0; i < nd; i++) memset(&e[i].sp[pass], 0, sizeof e[i].sp[pass]);
            city_count(&g_city_stats.refused_dynamic, 1);
        }
    }
    s->cursor = 0;
    return no(N_READ);
}

/* ---- one entry -------------------------------------------------------------------------------------------------------------------- */
/* everything an entry's records are made of, in one number (0 = its memory is not there) */
static uint64_t ent_hash(const struct src* s, uint32_t i)
{
    const uint8_t* H = G(s->ea, 0x30); const uint8_t* E = G(s->etab + 16u * i, 16);
    if (!H || !E) return 0;
    const uint8_t* rec = G(R32(E + 4) & ~15u, 0x50);
    const uint8_t* T0 = G(R32(H + 0x14) + 48u * R16(E + 8), 48); const uint8_t* S0 = G(R32(H + 0x1C) + 64u * R16(E + 10), 64);
    const uint8_t* mat = G(R32(E + 12), 8);
    if (!rec || !T0 || !S0 || !mat) return 0;
    uint8_t k[16]; memcpy(k, E, 16); k[2] = k[3] = 0; k[7] &= 0xF0u;    /* (+2 fade, +7 low: what no class here reads) */
    uint64_t h = mix(1, k, 16);
    h = mix(h, H, 4); h = mix(h, T0, 48); h = mix(h, S0, 64); h = mix(h, rec, 0x50);
    const uint8_t* m = G(R32(mat + 4), 0x20);
    if (m) h = mix(h, m + 0x14, 12);
    const uint32_t co = class_of(R32(E + 12), 0), in1 = co ? g32(co + 0x38) : 0, sz = in1 ? g32(in1 + 0xBC) : 0;
    const uint8_t* all = sz >= 8u && sz <= 0x300u ? G(R32(E + 12), sz) : NULL;
    if (all && pc_city_keep()) h = mix(h, (const uint64_t[1]){ mblk_raw(all, sz, g32(in1 + 0xB4)) }, 8);
    else if (all) h = mix(h, all, sz);
    const uint32_t vo = R32(rec + 0x38), io = R32(rec + 0x44);          /* the geometry's first bytes: memory used again shows here */
    const uint8_t* v = G(cellGcmResolveLocated(!(vo >> 31), vo & 0x7FFFFFFFu), 16); const uint8_t* x = G(cellGcmResolveLocated(!(io >> 31), io & 0x7FFFFFFFu), 16);
    if (v) h = mix(h, v, 16);
    if (x) h = mix(h, x, 16);
    return h | 1u;
}
static float lin(float c) { return !(c > 0.0f) ? 0.0f : c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
/* a class's constant rows out of a material block; 0 = the material uses a matrix of the object's own */
static int mat_rows(const struct cls* c, const uint8_t* b, float (*row)[4])
{
    memset(row, 0, 16u * c->nrow);
    for (uint32_t i = 0; i < c->nmc; i++) {
        const uint8_t* q = b + c->mc[i].at; float* r = row[c->mc[i].row]; const uint32_t t = c->mc[i].type;
        if (t <= 3u) {                                  /* as job 204's f_consts: four words from there, past the block 0 */
            for (uint32_t k = 0; k < 4; k++) r[k] = c->mc[i].at + 4u * k + 4u <= c->matsz ? RF(q + 4 * k) : 0.0f;
            if (c->mc[i].srgb && (t == 0 || t == 2)) { if (t == 0) r[0] = r[1] = r[2] = lin(r[0]); else for (int k = 0; k < 3; k++) r[k] = lin(r[k]); }
        } else if (t == 4u) { r[0] = RF(q); r[1] = RF(q + 4); r[3] = 1.0f; r[4] = RF(q + 8); r[5] = RF(q + 12); r[7] = 1.0f; }
        else for (int k = 0; k < 3; k++) { r[4 * k] = RF(q + 12 * k); r[4 * k + 1] = RF(q + 12 * k + 4); r[4 * k + 2] = RF(q + 12 * k + 8); r[4 * k + 3] = 1.0f; }
    }
    if (c->op5 >= 0) {
        uint32_t a = R32(b + c->op5), h = R32(b + c->op5 + 4);
        if (!a || !h || a > 256u || h > 256u) a = h = 1;
        row[c->op5row][0] = (float)a; row[c->op5row][1] = (float)h;
    }
    if (c->op11 >= 0) {
        if (R32(b + c->op11)) return 0;
        for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) row[c->op11row + r][k] = RF(b + c->op11 + 4 + 12 * r + 4 * k);
    }
    memcpy(row + c->litrow, c->lit, 16u * c->nlit);
    for (uint32_t r = 0; r < c->nrow; r++) for (int k = 0; k < 4; k++) if (!fin(row[r][k])) row[r][k] = 0.0f;
    return 1;
}
/* one PC vertex for both passes: the attributes either of them reads, each once */
static int vfmt_make(struct vfmt* F, struct cls* const c[CITY_PASS_COUNT], uint32_t posfmt)
{
    memset(F, 0, sizeof *F);
    struct city_layout L[CITY_PASS_COUNT]; memset(L, 0, sizeof L);
    for (int p = 0; p < CITY_PASS_COUNT; p++) for (uint32_t k = 0; c[p] && k < c[p]->nel; k++) {
        const struct elem* x = &c[p]->el[k];
        if (k && F->srcstride[x->stream] && F->srcstride[x->stream] != c[p]->stride[x->stream]) return 0;
        if (k) F->srcstride[x->stream] = c[p]->stride[x->stream];
        uint32_t i;
        for (i = 0; i < F->n; i++) if (F->el[i].stream == x->stream && F->el[i].off == x->off && (!k || (F->el[i].type == x->type && F->el[i].ncomp == x->ncomp))) break;
        if (i == F->n) {
            F->el[i] = *x; F->el[i].attr = 0;
            if (!k) { F->el[i].fmt = (uint8_t)posfmt; F->el[i].type = 0; F->el[i].ncomp = 3; }
            F->el[i].dst = (uint8_t)F->stride; F->stride += k_fmtsize[F->el[i].fmt]; F->n++;
        }
        struct city_attr* a = &L[p].a[L[p].nattr++];
        a->attr = x->attr; a->fmt = F->el[i].fmt; a->offset = F->el[i].dst;
    }
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        F->layout[p] = PC_CITY_NONE;
        if (!c[p]) continue;
        L[p].stride = F->stride;
        if ((F->layout[p] = city_layout_id(&L[p])) == PC_CITY_NONE) return 0;
    }
    return 1;
}
static void refuse(struct ent* e, uint32_t why)
{
    e->state = E_OUT; e->why = (uint8_t)why;
    city_count(why == REF_FORMAT ? &g_city_stats.refused_format : why == REF_MATERIAL ? &g_city_stats.refused_material :
               why == REF_MEMORY ? &g_city_stats.refused_memory : why == REF_DISTANCE ? &g_city_stats.refused_distance : &g_city_stats.refused_dynamic, 1);
}
static int inverse_point(const float w[3][4], const float p[3], float o[3])     /* the point the matrix takes to p */
{
    const double a = w[0][0], b = w[0][1], c = w[0][2], d = w[1][0], e = w[1][1], f = w[1][2], g = w[2][0], h = w[2][1], i = w[2][2];
    const double A = e * i - f * h, B = f * g - d * i, C = d * h - e * g, det = a * A + b * B + c * C;
    if (!(det > 1e-12 || det < -1e-12)) return 0;
    const double x = p[0] - w[0][3], y = p[1] - w[1][3], z = p[2] - w[2][3];
    o[0] = (float)((A * x + (c * h - b * i) * y + (b * f - c * e) * z) / det);
    o[1] = (float)((B * x + (a * i - c * g) * y + (c * d - a * f) * z) / det);
    o[2] = (float)((C * x + (b * g - a * h) * y + (a * e - b * d) * z) / det);
    return fin(o[0]) && fin(o[1]) && fin(o[2]);
}
static const uint8_t* back_get(void* user, uint32_t ea, uint32_t size) { (void)user; return G(ea, size); }
static int is_backing(const struct src* s, uint32_t i, const uint8_t* rec, int mirrored)
{
    static int s_on = -1;
    if (s_on < 0) { const char* e = getenv("PS3_PC_BACKING"); s_on = !(e && *e == '0'); }
    if (!s_on || R16(rec + 4) > PC_BACKING_TRIS) return 0;
    const uint32_t b = pc_backing_of(back_get, NULL, s->ea, s->etab + 16u * i);
    const int front = !(b & PC_BACKING_TURN) == !!mirrored;     /* its triangles show their front to the plus side */
    return b && front == ((b & PC_BACKING_PLUS) != 0);
}
static void ent_make(struct src* s, uint32_t i, struct ent* e)      /* into e: s->e[i], or a new one that will take its place */
{
    static struct { float r[CITY_PASS_COUNT][64][4]; } R;       /* (the worker's) */
    if (!(e->sp[0].have & 3u) && !(e->sp[1].have & 3u)) { e->state = E_OUT; return; }       /* in neither list */
    /* the records as they are now: the object may leave while it is read (src_left), and an address is checked once */
    uint8_t H[0x30], E[16], rec[0x50];
    const uint8_t *Hm = G(s->ea, sizeof H), *Em = G(s->etab + 16u * i, sizeof E);
    e->hash = ent_hash(s, i);
    if (!Hm || !Em || !e->hash) { refuse(e, REF_DYNAMIC); return; }
    memcpy(H, Hm, sizeof H); memcpy(E, Em, sizeof E);
    const uint8_t* const rm = G(R32(E + 4) & ~15u, sizeof rec);
    if (!rm) { refuse(e, REF_DYNAMIC); return; }
    memcpy(rec, rm, sizeof rec);
    if (src_left()) { e->state = E_NEW; return; }
    if ((E[0] & 8u) || (R32(H) & 0xC0000000u)) { e->state = E_OUT; return; }                /* hidden now: the guard sees it come back */
    const uint32_t mat = R32(E + 12);
    if (!R16(rec + 4)) { e->state = E_OUT; return; }
    struct cls* c[CITY_PASS_COUNT] = { NULL, NULL };
    uint32_t why = REF_OK, n = 0;
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        if (!(e->sp[p].have & 3u)) continue;
        if (e->sp[p].bad) { why = e->sp[p].bad; continue; }
        const uint32_t co = class_of(mat, p == CITY_PASS_SHADOW ? 16u : 0u);
        struct cls* k = co ? cls_get(co, (uint32_t)p) : NULL;
        if (!k || k->why || (g32(k->in1) & 0xFFu) != e->sp[p].bucket) { why = k && k->why ? k->why : REF_DYNAMIC; continue; }
        if (k->nrow > 60u || !G(mat, k->matsz) || !mat_rows(k, vm_base + mat, R.r[p])) { why = REF_MATERIAL; continue; }
        c[p] = k; n++;
    }
    if (!n) { refuse(e, why); return; }
    const uint32_t part = why;                                  /* one pass stays with the old path, the other goes in */
    /* the place: job 204's object_matrix, in world space */
    const uint8_t* T0 = G((uint32_t)(R32(H + 0x14) + 48u * R16(E + 8)), 48); const uint8_t* S0 = G((uint32_t)(R32(H + 0x1C) + 64u * R16(E + 10)), 64);
    if (!T0 || !S0) { refuse(e, REF_DYNAMIC); return; }
    float A[4][3], w[3][4]; const float sc = RF(rec + 0x34) * pass_scale();
    for (int k = 0; k < 3; k++) {
        const float s0 = RF(S0 + 4 * k), s1 = RF(S0 + 16 + 4 * k), s2 = RF(S0 + 32 + 4 * k), s3 = RF(S0 + 48 + 4 * k);
        for (int q = 0; q < 4; q++) A[q][k] = s0 * RF(T0 + 4 * q) + s1 * RF(T0 + 16 + 4 * q) + s2 * RF(T0 + 32 + 4 * q);
        A[3][k] += s3;
        for (int q = 0; q < 3; q++) w[k][q] = A[q][k] * sc;
        w[k][3] = A[3][k] + (A[0][k] * RF(rec + 0x28) + A[1][k] * RF(rec + 0x2C) + A[2][k] * RF(rec + 0x30));
        for (int q = 0; q < 4; q++) if (!fin(w[k][q])) { refuse(e, REF_FORMAT); return; }
    }
    const float det = w[0][0] * (w[1][1] * w[2][2] - w[1][2] * w[2][1]) - w[0][1] * (w[1][0] * w[2][2] - w[1][2] * w[2][0]) + w[0][2] * (w[1][0] * w[2][1] - w[1][1] * w[2][0]);
    /* the vertex, then the geometry (once more when its positions want another format) */
    struct vfmt F; uint32_t pf = R32(rec + 0x4C) & 1u ? CITY_F_SNORM16X4 : CITY_F_FLOAT32X3, g = 0;
    for (int k = 0; k < 2 && !g; k++) {
        if (!vfmt_make(&F, c, pf)) { refuse(e, REF_FORMAT); return; }
        g = geom_get(rec, &F, &why);
        if (g || !(why & 0x100u)) break;
        pf = why & 0xFFu;
    }
    if (!g) { if (why) refuse(e, why & 0x100u ? REF_FORMAT : why); else e->state = E_NEW; return; }
    const struct mblk* mb = NULL;
    if (pc_city_keep()) {
        if (!mblk_get(mat, c, e, &why)) { geom_unref(g); if (why) refuse(e, why); else e->state = E_NEW; return; }
        mb = &W.b[e->mb];
    }
    /* the material: its block's bytes, with a drawing kind per pass */
    struct city_mat_desc d; memset(&d, 0, sizeof d);
    d.content = 77;
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        d.shader[p] = PC_CITY_NONE;
        if (!c[p]) continue;
        struct city_shader sh = c[p]->s;
        sh.layout = F.layout[p];
        d.shader[p] = city_shader_id(&sh); d.nrow[p] = c[p]->nrow; d.row[p] = (const float (*)[4])R.r[p];
        if (mb) { d.unit[p] = mb->unit[p]; d.sig[p] = mb->sig[p]; }
        else d.content = mix(d.content, vm_base + mat, c[p]->matsz);
        if (d.shader[p] == PC_CITY_NONE) { geom_unref(g); mblk_leave(e); refuse(e, REF_MEMORY); return; }
    }
    if (mb) { d.content = mb->content; d.keep = mb->keep; }
    if (src_left()) { geom_unref(g); mblk_leave(e); e->state = E_NEW; return; }
    e->mat = city_mat_ref(&d);
    if (e->mat == PC_CITY_NONE) { e->mat = 0; geom_unref(g); mblk_leave(e); refuse(e, REF_MEMORY); return; }
    /* a mesh and an instance per distance range: one pair when both passes have the same */
    const struct span *a = &e->sp[0], *b = &e->sp[1];
    const int one = c[0] && c[1] && a->near_ == b->near_ && a->far_ == b->far_ && (a->have & 4u) == (b->have & 4u) && !memcmp(a->c, b->c, sizeof a->c);
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        if (!c[p] || (p == 1 && one)) continue;
        const struct geom* q = &W.g[g];
        const struct span* sp = &e->sp[p];
        struct city_mesh m; memset(&m, 0, sizeof m);
        m.first_index = (uint32_t)(q->ioff / 2u); m.index_count = q->nidx; m.vertex_offset = (int32_t)(q->voff / F.stride); m.material = e->mat;
        memcpy(m.box_min, q->mn, 12); memcpy(m.box_max, q->mx, 12);
        for (int k = 0; k < 3; k++) m.sphere[k] = 0.5f * (q->mn[k] + q->mx[k]);
        if ((sp->have & 4u) && !inverse_point((const float (*)[4])w, sp->c, m.sphere)) { refuse(e, REF_FORMAT); break; }
        float r2 = 0;
        for (int k = 0; k < 3; k++) { const float lo = m.sphere[k] - q->mn[k], hi = q->mx[k] - m.sphere[k], x = lo > hi ? lo : hi; r2 += x * x; }
        m.sphere[3] = sqrtf(r2) * 1.00001f;
        m.flags = CITY_MESH_LIVE | (c[1] ? 0u : CITY_MESH_NOSHADOW) | (F.stride / 4u) << CITY_MESH_STRIDE_SHIFT |
                  q->posfmt << CITY_MESH_POSFMT_SHIFT | (c[0] && c[0]->s.flags & 1u ? CITY_MESH_RELATIVE : 0u);
        W.g[g].refs++;
        e->mesh[p] = mesh_get(&m, g);
        if (!e->mesh[p]) { geom_unref(g); refuse(e, REF_MEMORY); break; }
        struct city_instance* o = &e->pend[p];
        memset(o, 0, sizeof *o);
        memcpy(o->world, w, sizeof w);
        o->mesh = W.m[e->mesh[p]].id; o->fade_near = sp->near_; o->fade_far = sp->far_;
        o->flags = CITY_INST_LIVE | (det < 0.0f ? CITY_INST_MIRRORED : 0u) | (uint32_t)E[1] << CITY_INST_VARIANT_SHIFT |
                   ((one ? 3u : 1u << p) << CITY_INST_PASS_SHIFT) | (p == CITY_PASS_MAIN && is_backing(s, i, rec, det < 0.0f) ? CITY_INST_BACKING : 0u) |
                   ((uint32_t)E[0] & ((c[0] ? c[0]->stmask : 0u) | (c[1] ? c[1]->xmask : 0u))) << CITY_INST_STENCIL_SHIFT;
        e->state = E_WAIT;
    }
    if (part && e->state == E_WAIT) { refuse(e, part); e->state = E_WAIT; }     /* (counted) */
    geom_unref(g);                                              /* (the meshes hold it now) */
    if (e->state != E_WAIT) { ent_drop(e); e->state = E_OUT; }
}
/* An entry in place is not what it was made of any more: made again, and the new one takes over in one generation (city_inst_swap),
 * so nothing falls back to the old path in between, when the shape is on the card already (it is: only its material changed, or
 * its place). Else the old one goes and the new one comes as if it had just been loaded. 1 = settled */
static int ent_again(struct src* s, uint32_t i)
{
    struct ent* e = &s->e[i];
    if (e->state != E_LIVE) { ent_drop(e); e->hash = 0; e->state = E_NEW; return 0; }
    struct ent n = *e;
    for (int p = 0; p < CITY_PASS_COUNT; p++) n.inst[p] = n.mesh[p] = 0;
    n.mat = n.mb = 0; n.mnext = NULL; n.mprev = NULL; n.hash = 0; n.state = E_NEW;
    ent_make(s, i, &n);
    int ready = n.state == E_WAIT;
    for (int p = 0; p < CITY_PASS_COUNT && ready; p++) ready = !n.mesh[p] || geom_ready(&W.g[W.m[n.mesh[p]].geom]);
    const struct city_instance* in[CITY_PASS_COUNT] = { n.mesh[0] ? &n.pend[0] : NULL, n.mesh[1] ? &n.pend[1] : NULL };
    if (!ready || !city_inst_swap(in, s->etab + 16u * i, n.mat, &s->gone, e->inst)) {
        ent_drop(e);
        n.inst[0] = n.inst[1] = 0;
        for (int p = 0; p < CITY_PASS_COUNT; p++) { e->mesh[p] = n.mesh[p]; e->pend[p] = n.pend[p]; }
        e->mat = n.mat; e->mb = n.mb; e->hash = n.hash; e->state = n.state; e->why = n.why;
        mblk_enter(e);
        return e->state >= E_LIVE;
    }
    struct ent o = *e;                                  /* (the instances have changed hands: only what the old one held is left) */
    o.inst[0] = o.inst[1] = 0;
    mblk_leave(e); o.mb = 0; o.mnext = NULL; o.mprev = NULL;
    for (int p = 0; p < CITY_PASS_COUNT; p++) { e->mesh[p] = n.mesh[p]; e->pend[p] = n.pend[p]; }
    e->mat = n.mat; e->mb = n.mb; e->hash = n.hash; e->why = n.why;
    mblk_enter(e);
    ent_drop(&o);
    g_city_stats.mats_moved++;
    return 1;
}
static int ent_step(struct src* s, uint32_t i)          /* 1 = settled */
{
    struct ent* e = &s->e[i];
    if (e->state == E_NEW) { e->src = (uint32_t)(s - T.s); ent_make(s, i, e); mblk_enter(e); }
    if (e->state == E_WAIT) {
        for (int p = 0; p < CITY_PASS_COUNT; p++) if (e->mesh[p] && !geom_ready(&W.g[W.m[e->mesh[p]].geom])) return 0;
        e->state = E_LIVE;
        for (int p = 0; p < CITY_PASS_COUNT; p++) if (e->mesh[p]) {
            if (city_inst_add_of(&e->pend[p], s->etab + 16u * i, e->mat, &s->gone, &e->inst[p]) == PC_CITY_NONE) { ent_drop(e); refuse(e, REF_MEMORY); break; }
        }
    }
    return e->state >= E_LIVE;
}

/* ---- the worker ---------------------------------------------------------------------------------------------------------------------- */
/* Nobody waits for the worker: a source that leaves while it is being read is marked (gone), its entries are the old path's
 * from that moment, and what the worker still makes of it is dropped (src_left). Its record goes back in zombies(), here. */
static struct src* src_take(uint32_t i)
{
    struct src* s = NULL;
    city_lock_take(&s_sl);
    if (i < T.n && T.s[i].ea && !T.s[i].gone) s = &T.s[i];
    city_lock_give(&s_sl);
    return W.at = s;
}
static void src_give(void) { W.at = NULL; }

static void zombies(void)
{
    for (;;) {
        city_lock_take(&s_sl);
        const uint32_t i = T.nz ? T.zombie[--T.nz] : PC_CITY_NONE;
        city_lock_give(&s_sl);
        if (i == PC_CITY_NONE) return;
        struct src* s = &T.s[i];
        for (uint32_t k = 0; k < s->nent; k++) ent_drop(&s->e[k]);
        g_city_stats.entries -= s->nent;
        free(s->e);
        city_lock_take(&s_sl);
        memset(s, 0, sizeof *s); s->next = T.free; T.free = i + 1u;
        city_lock_give(&s_sl);
    }
}
/* n entries of a source against what they were made of. once: something was put in place of something else, on purpose
 * (bytes_look): no sign that they keep changing */
static void guard(struct src* s, uint32_t n, int once)
{
    for (uint32_t k = 0; k < n && s->nent && !s->gone; k++) {
        const uint32_t i = s->sweep++ % s->nent;
        struct ent* e = &s->e[i];
        if (e->state < E_LIVE || (e->state == E_OUT && !e->hash)) continue;
        if (e->state == E_OUT && e->why == REF_MEMORY && W.va.used < W.va.size / 10u * 9u) { e->hash = 0; goto again; }
        g_city_stats.guard_checked++;
        if (ent_hash(s, i) == e->hash) continue;
        g_city_stats.guard_changed++;
        if (e->state == E_LIVE) g_city_stats.thrown_out++;
        if (pc_city_keep()) {
            s->serial = ++W.serial;                      /* (its memory is not what was read: nothing remembered by address counts) */
            const uint32_t f = city_frame_now();
            if (f - e->sframe > 600u) e->strikes = 0;    /* (now and then is no sign either) */
            e->sframe = f;
            if (once || ++e->strikes <= 8u) {
                if (!ent_again(s, i)) { if (s->phase == 2) { s->phase = 1; s->cursor = i; } W.pending = 1; }
                city_urgent();
                continue;
            }
        }
        ent_drop(e); e->hash = 0;
        if (!once && ++e->strikes > 8u) { refuse(e, REF_DYNAMIC); if (pc_city_keep()) e->hash = ent_hash(s, i); continue; }    /* keeps changing: not static, whatever the game calls it */
    again:
        e->state = E_NEW;
        if (s->phase == 2) { s->phase = 1; s->cursor = i; W.pending = 1; }
        city_urgent();
    }
}
/* ---- KEEPING: material blocks and textures whose content is another one now ---- */
/* everybody made of this block's record is made again; the new one takes over without a gap when it has been drawn before */
static void mblk_again(uint32_t i)
{
    mblk_out(i);
    W.b[i].refs++;                                      /* (it stays while its users leave it) */
    while (W.b[i].first) {
        struct ent* e = W.b[i].first;
        struct src* s = src_take(e->src);
        if (!s) { mblk_leave(e); continue; }            /* (it has left: zombies() takes what it holds) */
        const uint32_t k = (uint32_t)(e - s->e);
        if (!ent_again(s, k)) { if (s->phase == 2) { s->phase = 1; s->cursor = k; } W.pending = 1; }
        src_give();
        if (W.b[i].first == e) { ent_drop(e); e->hash = 0; e->state = E_NEW; }      /* (never: it has another record now) */
    }
    mblk_unref(i);
    city_urgent();
}
static void blocks_look(void)                           /* those the game wrote to */
{
    city_lock_take(&s_sl);
    uint32_t* const ea = N.ea; const uint32_t n = N.n;
    N.ea = NULL; N.n = N.cap = 0; __atomic_store_n(&N.blocks, 0, __ATOMIC_RELEASE);
    city_lock_give(&s_sl);
    for (uint32_t k = 0; k < n; k++) for (uint32_t i = W.bh[(ea[k] >> 4) * 0x9E3779B1u >> 19], nx; i; i = nx) {
        struct mblk* b = &W.b[i]; nx = b->next;
        if (b->ea != ea[k]) continue;
        uint32_t sz = 0;
        for (uint32_t c = 0; c < W.ncls; c++) for (int p = 0; p < CITY_PASS_COUNT; p++) if (W.cls[c].co == b->co[p] && W.cls[c].s.pass == (uint32_t)p && W.cls[c].matsz > sz) sz = W.cls[c].matsz;
        const uint8_t* m = sz ? G(b->ea, sz) : NULL;
        if (m && mblk_raw(m, sz, b->ntex) == b->raw) continue;       /* (only the fade moved, mostly) */
        mblk_again(i);
        nx = W.bh[(ea[k] >> 4) * 0x9E3779B1u >> 19];    /* (the chain is another one now; a new record is what the block is, so this ends) */
    }
    free(ea);
}
static void textures_look(uint32_t n, int full)         /* the next n of them, or all */
{
    if (W.nt < 2u) return;
    int hit = 0;
    if (!++W.batch) W.batch = 1;
    if (n >= W.nt) { n = W.nt - 1u; W.tsweep = 0; }
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t i = 1u + W.tsweep++ % (W.nt - 1u);
        if (W.t[i].refs && tmemo_look(&W.t[i], full)) { W.t[i].batch = ~0u; hit = 1; }
    }
    if (!hit) return;
    const uint32_t nb = W.nb;
    for (uint32_t i = 1; i < nb; i++) {
        const struct mblk* b = &W.b[i];
        if (!b->refs || b->old || b->batch == W.batch) continue;       /* (read just now) */
        for (uint32_t k = 0; k < b->ntm; k++) if (W.t[b->tm[k]].batch == ~0u) { mblk_again(i); break; }
    }
    for (uint32_t i = 1; i < W.nt; i++) if (W.t[i].batch == ~0u) W.t[i].batch = W.batch;
}
static int bytes_order(const void* a, const void* b) { const uint32_t x = ((const struct bytes*)a)->ea, y = ((const struct bytes*)b)->ea; return (x > y) - (x < y); }
/* A mod put other bytes in the place of a loaded model's (ppu_fs_mods_place.h). The records' guard sees its first vertices
 * only, and a geometry is found again by its address: so every geometry made of memory that was written over is old from
 * here on, whoever draws one is made again, and all the others are looked at once. */
static void bytes_look(void)
{
    city_lock_take(&s_sl);
    struct bytes* const r = B.r; const uint32_t n = B.n, ns = T.n; const int all = B.all;
    B.r = NULL; B.n = B.cap = 0; B.all = 0; __atomic_store_n(&B.ready, 0, __ATOMIC_RELEASE);
    city_lock_give(&s_sl);
    if (n) qsort(r, n, sizeof *r, bytes_order);
    uint32_t m = 0, olds = 0, again = 0;                /* the ranges that touch are one: then the ends are in order too */
    for (uint32_t i = 0; i < n; i++) {
        if (m && r[i].ea <= r[m - 1u].end) { if (r[i].end > r[m - 1u].end) r[m - 1u].end = r[i].end; }
        else r[m++] = r[i];
    }
    const int keep = pc_city_keep();
    for (uint32_t i = 1; i < W.ng && !keep; i++) {
        struct geom* g = &W.g[i];
        if (!g->refs || g->old) continue;
        int hit = all;
        for (int k = 0; k < 4 && !hit; k++) {
            if (!g->len[k]) continue;
            uint32_t lo = 0, hi = m;                    /* the first range that ends behind its first byte */
            while (lo < hi) { const uint32_t q = (lo + hi) / 2u; if (r[q].end > g->at[k]) hi = q; else lo = q + 1u; }
            hit = lo < m && r[lo].ea < g->at[k] + g->len[k];
        }
        if (!hit) continue;
        g->old = 1; olds++;
        for (uint32_t* q = &W.gh[g->key & (GH_N - 1)]; *q; q = &W.g[*q].next) if (*q == i) { *q = g->next; g->next = 0; break; }
    }
    if (keep) { blocks_look(); textures_look(~0u, 1); }
    for (uint32_t i = 0; i < ns; i++) {
        struct src* s = src_take(i);
        if (!s) continue;
        s->serial = ++W.serial;
        for (uint32_t k = 0; k < s->nent && !s->gone && keep; k++) {        /* (a geometry by content has no address: each entry's own) */
            struct ent* e = &s->e[k];
            int hit = e->state == E_OUT && e->hash && e->why == REF_FORMAT;
            const uint32_t me = e->mesh[0] ? e->mesh[0] : e->mesh[1];
            if (me && !hit) {
                const struct geom* g = &W.g[W.m[me].geom];
                const uint8_t* E = G(s->etab + 16u * k, 16); const uint8_t* rec = E ? G(R32(E + 4) & ~15u, 0x50) : NULL;
                hit = all || !rec;
                for (int q = 0; q < 4 && !hit; q++) {
                    if (!g->len[q]) continue;
                    const uint32_t o = R32(rec + 0x38 + 4 * q), a = cellGcmResolveLocated(!(o >> 31), o & 0x7FFFFFFFu);
                    uint32_t lo = 0, hi = m;
                    while (lo < hi) { const uint32_t x = (lo + hi) / 2u; if (r[x].end > a) hi = x; else lo = x + 1u; }
                    hit = lo < m && r[lo].ea < a + g->len[q];
                }
            }
            if (!hit) continue;
            again++; olds += me != 0;
            if (!ent_again(s, k)) { if (s->phase == 2) s->phase = 1; s->cursor = k; W.pending = 1; }
        }
        for (uint32_t k = 0; k < s->nent && !s->gone && !keep; k++) {
            struct ent* e = &s->e[k];
            int hit = e->state == E_OUT && e->hash && e->why == REF_FORMAT;     /* (it was refused for its bytes) */
            for (int p = 0; p < CITY_PASS_COUNT; p++) hit |= e->mesh[p] && W.g[W.m[e->mesh[p]].geom].old;
            if (!hit) continue;
            ent_drop(e); e->hash = 0; e->state = E_NEW; again++;
            if (s->phase == 2) s->phase = 1;
            s->cursor = k; W.pending = 1;
        }
        guard(s, s->nent, 1);
        src_give();
    }
    free(r);
    city_urgent();
    fprintf(stderr, "[city] other bytes in the place of a model's: %u range(s), %u of the city's meshes made of them, %u object(s) made again\n", m, olds, again);
}
#include "pc_city_ahead.inc"

void pc_city_src_step(uint32_t max_us)
{
    if (!pc_city_on() || !__atomic_load_n(&W.have_mem, __ATOMIC_ACQUIRE)) return;
    const uint64_t t0 = now_us(), end = t0 + max_us;
    zombies(); geoms_free();
    const int keep = pc_city_keep();
    if (keep) {
        const uint32_t now = city_frame_now();
        if (__atomic_load_n(&N.blocks, __ATOMIC_ACQUIRE)) blocks_look();
        const int want = __atomic_load_n(&N.tex, __ATOMIC_ACQUIRE);
        if (want > 1 && now - W.tfull >= 60u) { __atomic_store_n(&N.tex, 0, __ATOMIC_RELEASE); W.tfull = W.tlook = now; textures_look(~0u, 1); }
        else if (want == 1 && now - W.tlook >= 12u) { int one = 1; (void)__atomic_compare_exchange_n(&N.tex, &one, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); W.tlook = now; textures_look(~0u, 0); }
        else textures_look(W.nt / 400u + 1u, 0);
        if (keep > 1) ahead_look(t0 + max_us / 2u);
    }
    if (__builtin_expect(__atomic_load_n(&B.ready, __ATOMIC_ACQUIRE), 0)) bytes_look();
    /* what is new or was touched */
    const uint32_t f = city_frame_now();
    uint32_t open_src = 0;
    const int work = __atomic_exchange_n(&s_work, 0, __ATOMIC_ACQ_REL);
    CITY_AT(4);
    const uint32_t n = __atomic_load_n(&T.n, __ATOMIC_ACQUIRE);        /* (behind the word: what it was set for is among them) */
    if (!work && !W.pending) goto idle;
    uint32_t q0 = 0;
    for (; q0 < n && now_us() < end; q0++) {
        const uint32_t q = q0;
        const uint32_t i = (W.cur + q) % n;
        struct src* s = src_take(i);
        if (s && s->phase == 0 && (int32_t)(f - s->wait_until) >= 0) {
            /* What stood at this address before is let go first. Nothing may be held then: this one may have left as well by
             * now, and its slot is cleared and another object's while it would be read */
            src_give(); CITY_AT(1);
            zombies(); CITY_AT(2);
            s = src_take(i);
        }
        if (!s) continue;
        if (s->phase == 0 && (int32_t)(f - s->wait_until) >= 0) {
            if (src_read(s)) { s->phase = s->nent ? 1 : 2; g_city_stats.entries += s->nent; }
            else s->wait_until = f + 30u;
        }
        if (__atomic_exchange_n(&s->touched, 0, __ATOMIC_ACQ_REL)) guard(s, s->nent, 0);
        if (s->phase == 1 && now_us() >= W.backoff) {
            uint32_t open = 0, k = 0;
            for (; k < s->nent && !s->gone; k++) {
                if (s->cursor >= s->nent) s->cursor = 0;
                if (s->e[s->cursor].state < E_LIVE) { open += !ent_step(s, s->cursor); if ((k & 7u) == 0 && now_us() >= end) break; }
                if (now_us() < W.backoff) break;
                s->cursor++;
            }
            if (k == s->nent && !open) { s->phase = 2; if (keep) city_urgent(); }      /* (all of it at once, now) */
            else W.cur = i;
        }
        open_src += s->phase != 2;
        src_give();
    }
    W.pending = open_src || q0 < n;
idle:;
    /* the guard: every entry about once in two seconds (a step is made every ~5 ms while something is in place) */
    uint32_t quota = g_city_stats.entries / 400u + 4u;
    for (uint32_t q = 0; q < 8u && quota && n; q++) {
        struct src* s = src_take(W.gsweep % n);
        if (s) {
            uint32_t k = 0;
            if (s->phase == 2 && s->nent) { k = s->nent - s->sweep % s->nent; if (k > quota) k = quota; guard(s, k, 0); quota -= k; }
            if (!s->nent || !(s->sweep % s->nent)) W.gsweep++;
            src_give();
        } else W.gsweep++;
    }
}

/* ---- the hooks' side ------------------------------------------------------------------------------------------------------------------- */
static uint32_t src_find(uint32_t ea) { for (uint32_t i = T.h[(ea >> 4) * 0x9E3779B1u >> 19]; i; i = T.s[i - 1].next) if (T.s[i - 1].ea == ea) return i; return 0; }
void pc_city_src_moves(uint32_t n[2]) { n[0] = __atomic_load_n(&s_attach, __ATOMIC_RELAXED); n[1] = __atomic_load_n(&s_detach, __ATOMIC_RELAXED); }
void pc_city_src_attach(uint32_t ea)
{
    if (!pc_city_on() || !ea) return;
    city_count(&s_attach, 1);
    city_lock_take(&s_sl);
    if (!T.s) T.s = (struct src*)calloc(MAX_SRC, sizeof *T.s);
    uint32_t i = T.s ? src_find(ea) : 0;
    if (T.s && !i && (T.free || T.n < MAX_SRC)) {
        if (T.free) { i = T.free; T.free = T.s[i - 1].next; } else { i = T.n + 1u; }
        struct src* s = &T.s[i - 1];
        memset(s, 0, sizeof *s);
        s->ea = ea; s->wait_until = city_frame_now() + 2u;      /* its maker is done with it by then */
        const uint32_t h = (ea >> 4) * 0x9E3779B1u >> 19;
        s->next = T.h[h]; T.h[h] = i;
        if (i == T.n + 1u) __atomic_store_n(&T.n, i, __ATOMIC_RELEASE);
        g_city_stats.sources++;
        __atomic_store_n(&s_work, 1, __ATOMIC_RELEASE);
    }
    city_lock_give(&s_sl);
}
void pc_city_src_detach(uint32_t ea)
{
    if (!__atomic_load_n(&T.n, __ATOMIC_ACQUIRE)) return;
    city_lock_take(&s_sl);
    const uint32_t i = src_find(ea);
    if (!i) { city_lock_give(&s_sl); return; }
    struct src* s = &T.s[i - 1];
    city_count(&s_detach, 1);
    __atomic_store_n(&s->gone, 1, __ATOMIC_SEQ_CST);
    for (uint32_t* q = &T.h[(ea >> 4) * 0x9E3779B1u >> 19]; *q; q = &T.s[*q - 1].next) if (*q == i) { *q = s->next; break; }
    s->next = 0;
    city_lock_give(&s_sl);
    /* the entries are the old path's again before the game reuses their memory; the rest is the worker's */
    city_added();                                       /* (what the worker adds from here on sees `gone`) */
    const uint32_t ne = __atomic_load_n(&s->nent, __ATOMIC_ACQUIRE);
    uint32_t id[256], n = 0;
    for (uint32_t k = 0; k < ne; k++) for (int p = 0; p < CITY_PASS_COUNT; p++) {
        const uint32_t i1 = __atomic_load_n(&s->e[k].inst[p], __ATOMIC_SEQ_CST);
        if (!i1) continue;
        id[n++] = i1 - 1u;
        if (n == 256u) { city_inst_gone(id, n); n = 0; }
    }
    if (n) city_inst_gone(id, n);
    if (ne) { city_entry_gone(s->etab, 16u, ne); city_urgent(); }
    city_lock_take(&s_sl);
    if (GROW(T.zombie, T.nz, T.capz, 1024)) T.zombie[T.nz++] = i - 1u;
    g_city_stats.sources--;
    city_lock_give(&s_sl);
}
void pc_city_src_touch(uint32_t ea)
{
    if (!__atomic_load_n(&T.n, __ATOMIC_ACQUIRE)) return;
    city_lock_take(&s_sl);
    const uint32_t i = src_find(ea);
    if (i) { __atomic_store_n(&T.s[i - 1].touched, 1, __ATOMIC_RELEASE); __atomic_store_n(&s_work, 1, __ATOMIC_RELEASE); }
    city_lock_give(&s_sl);
}

void pc_city_src_material(uint32_t ea)
{
    if (!ea || !__atomic_load_n(&T.n, __ATOMIC_ACQUIRE) || !pc_city_keep()) return;
    city_lock_take(&s_sl);
    if (GROW(N.ea, N.n, N.cap, 256)) { N.ea[N.n++] = ea; __atomic_store_n(&N.blocks, 1, __ATOMIC_RELEASE); }     /* (no memory: the guard finds it) */
    city_lock_give(&s_sl);
}
void pc_city_src_textures(int all)
{
    int was = 0;
    if (all) __atomic_store_n(&N.tex, 2, __ATOMIC_RELEASE);
    else if (!__atomic_load_n(&N.tex, __ATOMIC_RELAXED)) (void)__atomic_compare_exchange_n(&N.tex, &was, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void pc_city_src_bytes(uint32_t ea, uint32_t n)
{
    if (!__atomic_load_n(&T.n, __ATOMIC_ACQUIRE)) return;
    city_lock_take(&s_sl);
    if (!n) { if (B.n || B.all) __atomic_store_n(&B.ready, 1, __ATOMIC_RELEASE); }
    else if (GROW(B.r, B.n, B.cap, 256)) B.r[B.n++] = (struct bytes){ ea, ea + n };
    else B.all = 1;
    city_lock_give(&s_sl);
}

#ifdef _WIN32
static DWORD WINAPI worker(LPVOID a)
{
    (void)a;
    city_thread_is_low();
    for (;;) { pc_city_src_step(2000); Sleep(pc_city_keep() && W.pending ? 1 : 5); }
    return 0;
}
int pc_city_src_start(void)
{
    static int st;
    if (!st && pc_city_on()) { HANDLE h = CreateThread(NULL, 0, worker, NULL, 0, NULL); st = h ? 1 : -1; if (h) CloseHandle(h); }
    return st > 0;
}
#else
static void* worker(void* a)
{
    (void)a;
    for (;;) { pc_city_src_step(2000); struct timespec t = { 0, pc_city_keep() && W.pending ? 1000000 : 5000000 }; nanosleep(&t, NULL); }
    return NULL;
}
int pc_city_src_start(void)
{
    static int st;
    if (!st && pc_city_on()) { pthread_t t; st = pthread_create(&t, NULL, worker, NULL) == 0 ? 1 : -1; if (st > 0) pthread_detach(t); }
    return st > 0;
}
#endif
